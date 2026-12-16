#!/usr/bin/env python3
"""Opt-in ACP background auto-compact worker for agy-tune (zero HTTP proxy)."""
from __future__ import annotations
import argparse, fcntl, json, os, re, shutil, sqlite3, subprocess, sys, time
from datetime import datetime, timezone
from pathlib import Path
from urllib.parse import unquote, urlparse

HOME = Path.home()
PLUGIN_ROOT = Path(__file__).resolve().parent.parent
DEFAULT_GEMINI_DIR = Path(os.environ.get("AGY_HOME") or os.environ.get("AGY_GEMINI_DIR") or (HOME / ".gemini")).expanduser()
DEFAULT_APP_DATA_DIR = os.environ.get("AGY_APP_DATA_DIR", "antigravity-cli")
AGY_BIN = os.environ.get("AGY_BIN") or shutil.which("agy") or str(HOME / ".local/bin/agy")
DEFAULT_MIN_TOKENS = int(os.environ.get("AGY_COMPACT_MIN_TOKENS", "160000"))
DEFAULT_IMMEDIATE_TOKENS = int(os.environ.get("AGY_COMPACT_IMMEDIATE_TOKENS", "220000"))
DEFAULT_MIN_IDLE_SEC = int(os.environ.get("AGY_COMPACT_MIN_IDLE_SEC", "900"))
DEFAULT_MAX_IDLE_SEC = int(os.environ.get("AGY_COMPACT_MAX_IDLE_SEC", "3600"))
COMPACT_TIMEOUT_SEC = int(os.environ.get("AGY_COMPACT_TIMEOUT_SEC", "240"))
RETRY_COOLDOWN_SEC = int(os.environ.get("AGY_COMPACT_RETRY_COOLDOWN_SEC", "300"))
ARCHIVED_PBTXT_RE = re.compile(r"\barchived\s*:\s*true\b", re.IGNORECASE)
TAIL_BYTES = 65536

def _state_dir() -> Path:
    for k in ("AGY_CONTEXT_GUARD_DATA_DIR", "PLUGIN_DATA"):
        if v := os.environ.get(k, "").strip(): return Path(v).expanduser()
    pd = DEFAULT_GEMINI_DIR / DEFAULT_APP_DATA_DIR / "plugin_data" / "agy-tune"
    return pd if (pd.exists() or pd.parent.exists()) else Path(os.environ.get("TMPDIR") or "/tmp") / f"agy-tune-data-{os.getuid()}"

def _log(msg: str) -> None:
    print(f"[{datetime.now().strftime('%H:%M:%S')}] {msg}", file=sys.stderr, flush=True)

def parse_timestamp(val: str | None) -> float | None:
    if not val: return None
    s = str(val).strip()
    if s.isdigit(): return float(s) / (1000.0 if len(s) > 12 else 1.0)
    try:
        dt = datetime.fromisoformat(s.replace("Z", "+00:00"))
        if dt.tzinfo is None: dt = dt.replace(tzinfo=timezone.utc)
        return dt.timestamp()
    except ValueError:
        return None

def inspect_transcript(tp: Path) -> dict:
    info = {"usedTokens": 0, "alreadyCompacted": False}
    if not tp.is_file(): return info
    try:
        with tp.open("rb") as fh:
            fh.seek(0, os.SEEK_END); sz = fh.tell(); off = max(0, sz - TAIL_BYTES)
            fh.seek(off); lines = fh.read().decode("utf-8", errors="ignore").splitlines()
    except OSError:
        return info
    if off > 0 and lines: lines = lines[1:]
    seen_meaningful = False
    for raw in reversed(lines):
        if not raw.strip(): continue
        try: obj = json.loads(raw)
        except ValueError: continue
        t = obj.get("type")
        if not seen_meaningful:
            if t == "CHECKPOINT": info["alreadyCompacted"] = True; seen_meaningful = True
            elif t == "USER_INPUT":
                seen_meaningful = True
                if str(obj.get("content") or obj.get("text") or "").strip().lower().startswith("/compact"):
                    info["alreadyCompacted"] = True
            elif t == "PLANNER_RESPONSE": seen_meaningful = True
        if info["usedTokens"] == 0 and t == "PLANNER_RESPONSE":
            tot = int(obj.get("input_tokens") or 0) + int(obj.get("cache_read_tokens") or 0)
            if tot > 0: info["usedTokens"] = tot
        if info["usedTokens"] > 0 and seen_meaningful: break
    return info

def is_archived(app_root: Path, cid: str) -> bool:
    p = app_root / "annotations" / f"{cid}.pbtxt"
    try: return p.is_file() and bool(ARCHIVED_PBTXT_RE.search(p.read_text(encoding="utf-8", errors="ignore")))
    except OSError: return False

def workspace_from_uris(raw: str | None) -> str:
    if not raw: return str(HOME)
    try:
        items = json.loads(raw)
        if isinstance(items, list) and items:
            u = urlparse(str(items[0]))
            p = unquote(u.path) if u.scheme == "file" else str(items[0])
            if p and Path(p).exists(): return p
    except Exception:
        pass
    return str(HOME)

def fetch_candidates(con: sqlite3.Connection, app_root: Path, min_tokens: int, immediate_tokens: int,
                     min_idle_sec: int, max_idle_sec: int, now_ts: float, only_conv: str | None, verbose: bool) -> list[dict]:
    q = ("SELECT conversation_id, title, step_count, last_modified_time, workspace_uris, status, "
         "parent_conversation_id, nesting_depth, not_fully_idle, killed "
         "FROM conversation_summaries WHERE parent_conversation_id = '' AND nesting_depth = 0 AND killed = 0 "
         "ORDER BY last_modified_time DESC LIMIT 100")
    out = []
    for cid, title, step_count, last_mod, ws_uris, status, parent_id, depth, not_idle, killed in con.execute(q):
        if (only_conv and cid != only_conv) or parent_id or depth or killed: continue
        mod_ts = parse_timestamp(last_mod)
        if mod_ts is None: continue
        idle_sec = now_ts - mod_ts
        if not only_conv and max_idle_sec > 0 and idle_sec > max_idle_sec: continue
        tp = app_root / "brain" / cid / ".system_generated" / "logs" / "transcript.jsonl"
        tinfo = inspect_transcript(tp); used = tinfo["usedTokens"]
        if used < min_tokens: continue
        is_imm = immediate_tokens > 0 and used >= immediate_tokens
        rsn = None
        if status != "CASCADE_RUN_STATUS_IDLE" or not_idle: rsn = f"status={status} not_fully_idle={not_idle}"
        elif tinfo["alreadyCompacted"]: rsn = "already compacted"
        elif is_archived(app_root, cid): rsn = "archived"
        elif not only_conv and not is_imm and idle_sec < min_idle_sec: rsn = f"idle {idle_sec/60:.1f}m < {min_idle_sec/60:.1f}m"
        if rsn:
            if verbose: _log(f"skip {cid[:12]} ({used:,} tok): {rsn}")
            continue
        out.append({"conversationId": cid, "title": title, "stepCount": int(step_count or 0),
                    "usedTokens": used, "idleSec": idle_sec, "cwd": workspace_from_uris(ws_uris), "transcriptPath": tp})
    return out

def run_acp_compact(cid: str, cwd: str, gemini_dir: Path, app_data_dir: str) -> tuple[bool, str]:
    proc = subprocess.Popen([AGY_BIN, "acp", "--stdio", "--gemini-dir", str(gemini_dir), "--app-data-dir", app_data_dir],
                            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    deadline = time.time() + COMPACT_TIMEOUT_SEC
    def send(m: dict) -> None:
        assert proc.stdin is not None; proc.stdin.write(json.dumps(m) + "\n"); proc.stdin.flush()
    def recv(rid: int) -> dict:
        assert proc.stdout is not None
        while time.time() < deadline:
            ln = proc.stdout.readline()
            if not ln: raise RuntimeError(f"EOF from agy acp: {(proc.stderr.read() if proc.stderr else '')[:300]}")
            try: obj = json.loads(ln)
            except ValueError: continue
            if obj.get("id") == rid:
                if "error" in obj: raise RuntimeError(f"ACP error id={rid}: {obj['error']}")
                return obj
        raise TimeoutError(f"timeout waiting for id={rid}")
    try:
        send({"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"protocolVersion": 1, "clientCapabilities": {}}}); recv(1)
        send({"jsonrpc": "2.0", "id": 2, "method": "session/load", "params": {"sessionId": cid, "cwd": cwd, "mcpServers": []}}); recv(2)
        send({"jsonrpc": "2.0", "id": 3, "method": "session/prompt", "params": {"sessionId": cid, "prompt": [{"type": "text", "text": "/compact"}]}})
        return True, json.dumps(recv(3).get("result") or {})[:200]
    except Exception as exc:
        return False, str(exc)[:300]
    finally:
        for fn in (lambda: proc.stdin and proc.stdin.close(), lambda: (proc.terminate(), proc.wait(timeout=5))):
            try: fn()
            except Exception:
                try: proc.kill()
                except Exception: pass

def compact_sentinel() -> Path:
    sdir = _state_dir()
    sdir.mkdir(parents=True, exist_ok=True)
    return sdir / "auto-compact.enabled"

def toggle_stop_hook(enable: bool) -> int:
    hp = PLUGIN_ROOT / "hooks.json"
    data = json.loads(hp.read_text(encoding="utf-8"))
    grp = data.setdefault("agy-tune-auto-compact", {
        "enabled": enable,
        "Stop": [{"type": "command", "command": "[ -x ./bin/agy-tune ] && exec ./bin/agy-tune stop-compact || exec python3 ./scripts/fallback.py stop-compact", "timeout": 5}],
    })
    grp["enabled"] = enable
    hp.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
    sent = compact_sentinel()
    if enable:
        sent.write_text(f"{int(time.time())}\n", encoding="utf-8")
    else:
        sent.unlink(missing_ok=True)
    print(f"agy-tune compact: Stop hook {'enabled' if enable else 'disabled'} in {hp}; sentinel {'written' if enable else 'removed'} at {sent}")
    return 0

def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Opt-in native ACP auto-compact worker for agy-tune.")
    ap.add_argument("--enable", action="store_true"); ap.add_argument("--disable", action="store_true")
    ap.add_argument("--dry-run", action="store_true"); ap.add_argument("--json", action="store_true")
    ap.add_argument("--verbose", "-v", action="store_true"); ap.add_argument("--conversation")
    ap.add_argument("--min-tokens", type=int, default=DEFAULT_MIN_TOKENS)
    ap.add_argument("--immediate-tokens", type=int, default=DEFAULT_IMMEDIATE_TOKENS)
    ap.add_argument("--min-idle-sec", type=int, default=DEFAULT_MIN_IDLE_SEC)
    ap.add_argument("--max-idle-sec", type=int, default=DEFAULT_MAX_IDLE_SEC)
    ap.add_argument("--max-per-run", type=int, default=2)
    ap.add_argument("--gemini-dir", default=str(DEFAULT_GEMINI_DIR))
    ap.add_argument("--app-data-dir", default=DEFAULT_APP_DATA_DIR)
    a = ap.parse_args(argv)
    if a.enable or a.disable: return toggle_stop_hook(a.enable)
    gemini_dir = Path(a.gemini_dir).expanduser(); app_root = gemini_dir / a.app_data_dir
    db_path = app_root / "conversation_summaries.db"
    if not db_path.is_file():
        if a.json: print(json.dumps({"ok": False, "error": f"db not found: {db_path}"}))
        return 1
    sdir = _state_dir(); sdir.mkdir(parents=True, exist_ok=True)
    lfd = os.open(sdir / "compact.lock", os.O_CREAT | os.O_RDWR, 0o644)
    try: fcntl.flock(lfd, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except OSError: os.close(lfd); return 0
    try:
        sf = sdir / "compact-state.json"
        state = json.loads(sf.read_text(encoding="utf-8")) if sf.is_file() else {"version": 1, "compacted": {}}
        comp = state.setdefault("compacted", {})
        now_ts = time.time()
        con = sqlite3.connect(f"file:{db_path}?mode=ro", uri=True, timeout=5.0)
        try: cands = fetch_candidates(con, app_root, a.min_tokens, a.immediate_tokens, a.min_idle_sec, a.max_idle_sec, now_ts, a.conversation, a.verbose)
        finally: con.close()
        todo = []
        for c in cands:
            prev = comp.get(c["conversationId"])
            if prev and prev.get("stepCount") == c["stepCount"]:
                if prev.get("status") == "ok" or (now_ts - float(prev.get("attemptedAt") or 0) < RETRY_COOLDOWN_SEC): continue
            todo.append(c)
        if a.dry_run:
            rep = [{"conversationId": c["conversationId"], "title": c["title"], "usedTokens": c["usedTokens"], "stepCount": c["stepCount"], "idleSec": round(c["idleSec"], 1)} for c in todo[:a.max_per_run]]
            print(json.dumps({"dryRun": True, "candidates": rep}, ensure_ascii=False, indent=2) if a.json else f"agy-tune compact: {len(rep)} candidate(s) eligible.")
            return 0
        results = []
        for c in todo[:a.max_per_run]:
            ok, detail = run_acp_compact(c["conversationId"], c["cwd"], gemini_dir, a.app_data_dir)
            st = "ok" if ok else "error"
            comp[c["conversationId"]] = {"stepCount": c["stepCount"], "usedTokens": c["usedTokens"], "status": st, "attemptedAt": int(time.time()), "detail": detail}
            if len(comp) > 200: state["compacted"] = dict(sorted(comp.items(), key=lambda kv: kv[1].get("attemptedAt", 0), reverse=True)[:200])
            tmp = sf.with_suffix(".json.tmp"); tmp.write_text(json.dumps(state, indent=2) + "\n"); tmp.replace(sf)
            with (sdir / "events.jsonl").open("a", encoding="utf-8") as ef:
                ef.write(json.dumps({"ts": int(time.time()), "action": "compact", "file": c["conversationId"][:12], "start": c["usedTokens"], "end": 0, "reason": f"auto-compact {st}"}, ensure_ascii=False) + "\n")
            results.append({"conversationId": c["conversationId"], "ok": ok, "detail": detail})
        if a.json: print(json.dumps({"ok": True, "results": results}, ensure_ascii=False, indent=2))
        return 0
    finally:
        fcntl.flock(lfd, fcntl.LOCK_UN); os.close(lfd)

if __name__ == "__main__":
    raise SystemExit(main())
