#!/usr/bin/env python3
"""Native high-context / idle auto-compaction for Antigravity via `agy acp --stdio`.

Reads Antigravity's native local store (zero HTTP proxy, never touches OAuth traffic):
  - <gemini_dir>/<app_data_dir>/conversation_summaries.db
  - <gemini_dir>/<app_data_dir>/brain/<cid>/.system_generated/logs/transcript.jsonl
  - <gemini_dir>/<app_data_dir>/annotations/<cid>.pbtxt

Modes:
  - Stop hook (`--stop-hook`): opt-in via AGY_AUTO_COMPACT=1; when context >= immediate threshold
    (default 220k), schedules a 3-second debounced `/compact` in background.
  - CLI (`agy-tune compact [--dry-run] [--verbose] [--conversation <id>]`): scans idle eligible
    sessions (>= min_tokens and >= min_idle_sec) or a specific session and triggers native `/compact`.
"""
from __future__ import annotations

import argparse
import datetime
import fcntl
import json
import os
import re
import shutil
import sqlite3
import subprocess
import sys
import time
from pathlib import Path

HOME = Path.home()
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
PRE_CKPT_SCAN_BYTES = 262144
MAX_RESTORE_FILES = 5
EDIT_TOOLS = frozenset({"edit_file", "write_file", "replace_file_content", "multi_replace_file_content", "write_to_file"})
READ_TOOLS = frozenset({"read_file", "view_file"})
SAFE_STOP_REASONS = frozenset({"NO_TOOL_CALL", "TERMINAL_STEP_TYPE"})


def _state_dir() -> Path:
    env_dir = os.environ.get("AGY_CONTEXT_GUARD_DATA_DIR") or os.environ.get("PLUGIN_DATA")
    if env_dir:
        return Path(env_dir)
    plugin_data = DEFAULT_GEMINI_DIR / DEFAULT_APP_DATA_DIR / "plugin_data" / "agy-tune"
    if plugin_data.exists() or plugin_data.parent.exists():
        return plugin_data
    return Path(os.environ.get("TMPDIR") or "/tmp") / f"agy-tune-data-{os.getuid()}"


def _log(msg: str) -> None:
    ts = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    print(f"[{ts}] {msg}", flush=True)


def parse_timestamp(value: str | None) -> float | None:
    if not value:
        return None
    s = value.strip()
    if not s or s.startswith("0001-"):
        return None
    s = re.sub(r"(\.\d{6})\d+", r"\1", s)
    s = s.replace(" ", "T", 1).replace("Z", "+00:00")
    try:
        dt = datetime.datetime.fromisoformat(s)
        if dt.tzinfo is None:
            dt = dt.replace(tzinfo=datetime.timezone.utc)
        return dt.timestamp()
    except ValueError:
        return None


def inspect_transcript(transcript_path: Path) -> dict:
    """Read tail of transcript.jsonl to extract latest context tokens and checkpoint state."""
    info = {"usedTokens": 0, "alreadyCompacted": False}
    if not transcript_path.is_file():
        return info
    try:
        with transcript_path.open("rb") as fh:
            fh.seek(0, os.SEEK_END)
            size = fh.tell()
            fh.seek(max(0, size - TAIL_BYTES))
            chunk = fh.read().decode("utf-8", errors="replace")
    except OSError:
        return info

    lines = chunk.splitlines()
    if size > TAIL_BYTES and lines:
        lines = lines[1:]

    last_meaningful_type: str | None = None
    last_user_text = ""
    for line in reversed(lines):
        line = line.strip()
        if not line:
            continue
        try:
            obj = json.loads(line)
        except json.JSONDecodeError:
            continue
        if not isinstance(obj, dict):
            continue
        typ = str(obj.get("type") or "")
        if info["usedTokens"] == 0 and typ == "PLANNER_RESPONSE":
            inp = int(obj.get("input_tokens") or 0)
            cache = int(obj.get("cache_read_tokens") or 0)
            if inp + cache > 0:
                info["usedTokens"] = inp + cache
        if last_meaningful_type is None and typ in ("CHECKPOINT", "USER_INPUT", "PLANNER_RESPONSE"):
            last_meaningful_type = typ
        if not last_user_text and typ == "USER_INPUT":
            txt = obj.get("content") or obj.get("text") or ""
            if isinstance(txt, str):
                last_user_text = txt.strip().lower()
        if info["usedTokens"] > 0 and last_meaningful_type is not None and last_user_text:
            break

    if last_meaningful_type == "CHECKPOINT" or last_user_text == "/compact" or last_user_text.startswith("/compact "):
        info["alreadyCompacted"] = True
    return info


def is_archived(app_root: Path, cid: str) -> bool:
    pbtxt = app_root / "annotations" / f"{cid}.pbtxt"
    if not pbtxt.is_file():
        return False
    try:
        return bool(ARCHIVED_PBTXT_RE.search(pbtxt.read_text(encoding="utf-8", errors="replace")))
    except OSError:
        return False


def workspace_from_uris(raw: str | None) -> str:
    if not raw:
        return str(HOME)
    try:
        uris = json.loads(raw)
        if isinstance(uris, list) and uris:
            first = str(uris[0])
            if first.startswith("file://"):
                p = first[len("file://"):]
                if os.path.isdir(p):
                    return p
    except Exception:
        pass
    return str(HOME)


def fetch_candidates(
    con: sqlite3.Connection,
    app_root: Path,
    min_tokens: int,
    immediate_tokens: int,
    min_idle_sec: int,
    max_idle_sec: int,
    now_ts: float,
    only_conv: str | None,
    verbose: bool,
) -> list[dict]:
    query = """
        SELECT conversation_id, title, step_count, last_modified_time,
               workspace_uris, status, parent_conversation_id, nesting_depth,
               not_fully_idle, killed
        FROM conversation_summaries
        WHERE parent_conversation_id = ''
          AND nesting_depth = 0
          AND killed = 0
        ORDER BY last_modified_time DESC
        LIMIT 100
    """
    candidates = []
    for row in con.execute(query):
        cid, title, step_count, last_mod, ws_uris, status, parent_id, depth, not_idle, killed = row
        if only_conv and cid != only_conv:
            continue
        if parent_id or depth or killed:
            continue
        mod_ts = parse_timestamp(last_mod)
        if mod_ts is None:
            continue
        idle_sec = now_ts - mod_ts
        if not only_conv and max_idle_sec > 0 and idle_sec > max_idle_sec:
            continue

        transcript_path = app_root / "brain" / cid / ".system_generated" / "logs" / "transcript.jsonl"
        tinfo = inspect_transcript(transcript_path)
        used_tokens = tinfo["usedTokens"]
        if used_tokens < min_tokens:
            continue

        is_immediate = immediate_tokens > 0 and used_tokens >= immediate_tokens
        reason = None
        if status != "CASCADE_RUN_STATUS_IDLE" or not_idle:
            reason = f"status={status} not_fully_idle={not_idle}"
        elif tinfo["alreadyCompacted"]:
            reason = "already compacted"
        elif is_archived(app_root, cid):
            reason = "archived"
        elif not only_conv and not is_immediate and idle_sec < min_idle_sec:
            reason = f"idle {idle_sec/60:.1f}m < {min_idle_sec/60:.1f}m"

        if reason:
            if verbose:
                _log(f"skip {cid[:12]} ({title!r}, {used_tokens:,} tok): {reason}")
            continue

        candidates.append({
            "conversationId": cid,
            "title": title,
            "stepCount": int(step_count or 0),
            "usedTokens": used_tokens,
            "idleSec": idle_sec,
            "cwd": workspace_from_uris(ws_uris),
            "transcriptPath": transcript_path,
        })
    return candidates


def run_acp_compact(cid: str, cwd: str, gemini_dir: Path, app_data_dir: str) -> tuple[bool, str]:
    """Trigger native `/compact` CHECKPOINT through `agy acp --stdio`."""
    cmd = [
        AGY_BIN, "acp", "--stdio",
        "--gemini-dir", str(gemini_dir),
        "--app-data-dir", app_data_dir,
    ]
    proc = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    deadline = time.time() + COMPACT_TIMEOUT_SEC

    def send(msg: dict) -> None:
        assert proc.stdin is not None
        proc.stdin.write(json.dumps(msg) + "\n")
        proc.stdin.flush()

    def recv_until(req_id: int) -> dict:
        assert proc.stdout is not None
        while time.time() < deadline:
            line = proc.stdout.readline()
            if not line:
                err = (proc.stderr.read() if proc.stderr else "")[:300]
                raise RuntimeError(f"EOF from agy acp: {err}")
            try:
                obj = json.loads(line)
            except json.JSONDecodeError:
                continue
            if obj.get("id") == req_id:
                if "error" in obj:
                    raise RuntimeError(f"ACP error on id={req_id}: {obj['error']}")
                return obj
        raise TimeoutError(f"timeout after {COMPACT_TIMEOUT_SEC}s waiting for id={req_id}")

    try:
        send({"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"protocolVersion": 1, "clientCapabilities": {}}})
        recv_until(1)
        send({"jsonrpc": "2.0", "id": 2, "method": "session/load", "params": {"sessionId": cid, "cwd": cwd, "mcpServers": []}})
        recv_until(2)
        send({"jsonrpc": "2.0", "id": 3, "method": "session/prompt", "params": {"sessionId": cid, "prompt": [{"type": "text", "text": "/compact"}]}})
        res = recv_until(3)
        return True, json.dumps(res.get("result") or {})[:200]
    except Exception as exc:
        return False, str(exc)[:300]
    finally:
        try:
            if proc.stdin:
                proc.stdin.close()
        except Exception:
            pass
        try:
            proc.terminate()
            proc.wait(timeout=5)
        except Exception:
            try:
                proc.kill()
            except Exception:
                pass


def _load_state(state_file: Path) -> dict:
    if not state_file.exists():
        return {"version": 1, "compacted": {}}
    try:
        data = json.loads(state_file.read_text(encoding="utf-8"))
        if isinstance(data, dict) and isinstance(data.get("compacted"), dict):
            return data
    except Exception:
        pass
    return {"version": 1, "compacted": {}}


def _save_state(state_file: Path, state: dict) -> None:
    state_file.parent.mkdir(parents=True, exist_ok=True)
    compacted = state.get("compacted", {})
    if len(compacted) > 200:
        items = sorted(compacted.items(), key=lambda kv: kv[1].get("attemptedAt", 0), reverse=True)[:200]
        state["compacted"] = dict(items)
    tmp = state_file.with_suffix(".json.tmp")
    tmp.write_text(json.dumps(state, indent=2) + "\n", encoding="utf-8")
    tmp.replace(state_file)


def _append_compact_event(sdir: Path, cid: str, tokens: int, status: str, action: str = "compact") -> None:
    try:
        sdir.mkdir(parents=True, exist_ok=True)
        rec = {
            "ts": int(time.time()),
            "action": action,
            "file": cid[:12],
            "start": tokens,
            "end": 0,
            "reason": f"{action} {status}" if action != "compact" else f"auto-compact {status} ({tokens // 1000}k tok)",
        }
        with (sdir / "events.jsonl").open("a", encoding="utf-8") as fh:
            fh.write(json.dumps(rec, ensure_ascii=False) + "\n")
    except OSError:
        pass


def _safe_cid(cid: str) -> str:
    return re.sub(r"[^A-Za-z0-9_.-]", "_", cid)[:64]


def _unquote_path(raw: object) -> str:
    if not isinstance(raw, str):
        return ""
    s = raw.strip()
    while len(s) >= 2 and s[0] == '"' and s[-1] == '"':
        s = s[1:-1].strip()
    return s


def _read_git_branch(cwd: str) -> str:
    if not cwd:
        return ""
    cur = Path(cwd)
    for _ in range(4):
        head = cur / ".git" / "HEAD"
        if head.is_file():
            try:
                txt = head.read_text(encoding="utf-8", errors="replace").strip()
            except OSError:
                return ""
            if txt.startswith("ref: refs/heads/"):
                return txt[len("ref: refs/heads/"):]
            if txt.startswith("ref: "):
                return txt[5:]
            return txt[:7] if len(txt) >= 7 else txt
        if cur.parent == cur:
            break
        cur = cur.parent
    return ""


def _extract_pre_compact_files(transcript_path: Path, ckpt_byte_end: int, limit: int = MAX_RESTORE_FILES) -> list[tuple[str, str]]:
    """Scan up to PRE_CKPT_SCAN_BYTES before a CHECKPOINT and return recent existing (kind, path) pairs."""
    start_off = max(0, ckpt_byte_end - PRE_CKPT_SCAN_BYTES)
    try:
        with transcript_path.open("rb") as fh:
            fh.seek(start_off)
            chunk = fh.read(ckpt_byte_end - start_off).decode("utf-8", errors="replace")
    except OSError:
        return []
    lines = chunk.splitlines()
    if start_off > 0 and lines:
        lines = lines[1:]

    order: list[str] = []
    kinds: dict[str, str] = {}
    for line in reversed(lines):
        if "\"PLANNER_RESPONSE\"" not in line or "\"tool_calls\"" not in line:
            continue
        try:
            obj = json.loads(line)
        except json.JSONDecodeError:
            continue
        if not isinstance(obj, dict) or obj.get("type") != "PLANNER_RESPONSE":
            continue
        tcs = obj.get("tool_calls")
        if not isinstance(tcs, list):
            continue
        for tc in reversed(tcs):
            if not isinstance(tc, dict):
                continue
            name = str(tc.get("name") or "")
            if name in EDIT_TOOLS:
                kind = "edit"
            elif name in READ_TOOLS:
                kind = "read"
            else:
                continue
            args = tc.get("args")
            if not isinstance(args, dict):
                continue
            path = ""
            for key in ("Path", "path", "AbsolutePath", "TargetFile"):
                if key in args:
                    path = _unquote_path(args[key])
                    if path:
                        break
            if not path or not path.startswith("/") or not os.path.isfile(path):
                continue
            if path in kinds:
                if kind == "edit":
                    kinds[path] = "edit"
                continue
            if len(order) < limit:
                order.append(path)
                kinds[path] = kind
        if len(order) >= limit and all(kinds[p] == "edit" for p in order):
            break
    return [(kinds[p], p) for p in order]


def handle_post_compact(gemini_dir: Path, app_data_dir: str) -> int:
    """One-shot PreInvocation workspace restore after a CHECKPOINT (zero cost on normal turns)."""
    if os.environ.get("AGY_POST_COMPACT_DISABLE") == "1" or (_state_dir() / "paused").exists():
        print("{}")
        return 0
    try:
        raw = sys.stdin.read()
        payload = json.loads(raw) if raw.strip() else {}
    except Exception:
        print("{}")
        return 0

    inv = payload.get("invocationNum")
    if inv is not None and int(inv) != 0:
        print("{}")
        return 0

    cid = str(payload.get("conversationId") or payload.get("session_id") or "")
    if not cid:
        print("{}")
        return 0

    tp = gemini_dir / app_data_dir / "brain" / cid / ".system_generated" / "logs" / "transcript.jsonl"
    if not tp.is_file():
        print("{}")
        return 0

    try:
        with tp.open("rb") as fh:
            fh.seek(0, os.SEEK_END)
            size = fh.tell()
            off = max(0, size - TAIL_BYTES)
            fh.seek(off)
            raw_tail = fh.read()
    except OSError:
        print("{}")
        return 0

    ckpt_step = 0
    ckpt_byte_end = off
    pos = len(raw_tail)
    while pos > 0:
        while pos > 0 and raw_tail[pos - 1] in (10, 13):
            pos -= 1
        if pos == 0:
            break
        nl = raw_tail.rfind(b"\n", 0, pos)
        start = nl + 1 if nl >= 0 else 0
        if off > 0 and start == 0:
            break
        line_bytes = raw_tail[start:pos]
        if b"\"CHECKPOINT\"" in line_bytes:
            try:
                obj = json.loads(line_bytes.decode("utf-8", errors="replace"))
            except json.JSONDecodeError:
                obj = None
            if isinstance(obj, dict) and obj.get("type") == "CHECKPOINT":
                step_val = int(obj.get("step_index") or 0)
                ckpt_step = step_val if step_val > 0 else (off + start + 1)
                ckpt_byte_end = off + start
                break
        pos = start

    if ckpt_step <= 0:
        print("{}")
        return 0

    sdir = _state_dir()
    step_file = sdir / f"restore-{_safe_cid(cid)}.step"
    try:
        if step_file.is_file() and int(step_file.read_text(encoding="utf-8").strip() or "0") >= ckpt_step:
            print("{}")
            return 0
    except (OSError, ValueError):
        pass

    files = _extract_pre_compact_files(tp, ckpt_byte_end)
    ws_paths = payload.get("workspacePaths") or payload.get("workspace_paths") or []
    cwd = str(ws_paths[0]) if isinstance(ws_paths, list) and ws_paths else str(payload.get("cwd") or "")
    branch = _read_git_branch(cwd)

    try:
        sdir.mkdir(parents=True, exist_ok=True)
        step_file.write_text(f"{ckpt_step}\n", encoding="utf-8")
    except OSError:
        pass

    if not files and not branch:
        print("{}")
        return 0

    parts = ["[agy-tune post-compact]"]
    if branch:
        parts.append(f"branch={branch}")
    if files:
        parts.append("pre-compact files: " + ", ".join(f"[{k}] {p}" for k, p in files))
    parts.append("Do not re-run completed side-effectful commands; read transcript.jsonl by line slice if earlier detail is needed.")
    msg = " | ".join(parts)
    if len(msg) > 700:
        msg = msg[:697] + "..."

    _append_compact_event(sdir, cid, ckpt_step, f"restored {len(files)} files", action="post_compact")
    print(json.dumps({"injectSteps": [{"systemMessage": {"systemMessage": msg}}], "terminationBehavior": ""}, ensure_ascii=False))
    return 0


def handle_stop_hook(immediate_tokens: int, gemini_dir: Path, app_data_dir: str) -> int:
    """Opt-in Stop hook fallback: schedules 3s debounced compact when context >= immediate_tokens."""
    if os.environ.get("AGY_AUTO_COMPACT") != "1" or (_state_dir() / "paused").exists():
        print("{}")
        return 0
    try:
        raw = sys.stdin.read()
        payload = json.loads(raw) if raw.strip() else {}
    except Exception:
        print("{}")
        return 0

    if payload.get("fullyIdle") is False or payload.get("continuationActive") is True:
        print("{}")
        return 0
    term_reason = str(payload.get("terminationReason") or "").strip()
    if term_reason and term_reason not in SAFE_STOP_REASONS:
        print("{}")
        return 0

    cid = payload.get("conversationId") or ""
    last_input = (payload.get("lastUserInput") or "").strip().lower()
    if not cid or immediate_tokens <= 0 or last_input == "/compact" or last_input.startswith("/compact "):
        print("{}")
        return 0

    tp = gemini_dir / app_data_dir / "brain" / cid / ".system_generated" / "logs" / "transcript.jsonl"
    info = inspect_transcript(tp)
    if info["usedTokens"] >= immediate_tokens and not info["alreadyCompacted"]:
        script = str(Path(__file__).resolve())
        args = [
            sys.executable, script,
            "--conversation", cid,
            "--min-tokens", str(immediate_tokens),
            "--gemini-dir", str(gemini_dir),
            "--app-data-dir", app_data_dir,
        ]
        subprocess.Popen(
            [sys.executable, "-c", "import subprocess, sys, time; time.sleep(3); subprocess.run(sys.argv[1:], check=False)", *args],
            stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
            start_new_session=True, close_fds=True,
        )
    print("{}")
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Antigravity native high-context / idle auto-compaction")
    parser.add_argument("--stop-hook", action="store_true", help="Run as Antigravity Stop hook")
    parser.add_argument("--post-compact", action="store_true", help="Run as Antigravity PreInvocation post-compact workspace restore hook")
    parser.add_argument("--conversation", help="Target a specific conversation ID")
    parser.add_argument("--dry-run", action="store_true", help="Report eligible conversations without compacting")
    parser.add_argument("--verbose", action="store_true", help="Log skip reasons")
    parser.add_argument("--json", action="store_true", dest="as_json", help="Output JSON summary")
    parser.add_argument("--gemini-dir", type=Path, default=DEFAULT_GEMINI_DIR)
    parser.add_argument("--app-data-dir", default=DEFAULT_APP_DATA_DIR)
    parser.add_argument("--min-tokens", type=int, default=DEFAULT_MIN_TOKENS)
    parser.add_argument("--immediate-tokens", type=int, default=DEFAULT_IMMEDIATE_TOKENS)
    parser.add_argument("--min-idle", type=int, default=DEFAULT_MIN_IDLE_SEC)
    parser.add_argument("--max-idle", type=int, default=DEFAULT_MAX_IDLE_SEC)
    args = parser.parse_args(argv)

    gemini_dir = args.gemini_dir.expanduser()
    if args.stop_hook:
        return handle_stop_hook(args.immediate_tokens, gemini_dir, args.app_data_dir)
    if args.post_compact:
        return handle_post_compact(gemini_dir, args.app_data_dir)

    app_root = gemini_dir / args.app_data_dir
    summary_db = app_root / "conversation_summaries.db"
    if not summary_db.exists():
        if args.as_json:
            print(json.dumps({"eligible": [], "compacted": [], "error": f"summary db not found: {summary_db}"}))
        elif args.verbose:
            _log(f"summary db not found: {summary_db}")
        return 0

    sdir = _state_dir()
    sdir.mkdir(parents=True, exist_ok=True)
    lock_fd = (sdir / "compact.lock").open("w")
    try:
        fcntl.flock(lock_fd.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
    except BlockingIOError:
        if args.as_json:
            print(json.dumps({"eligible": [], "compacted": [], "skipped": "locked"}))
        elif args.verbose:
            _log("another compact instance is already running, exiting")
        return 0

    try:
        state_file = sdir / "compact_state.json"
        state = _load_state(state_file)
        compacted_map = state.setdefault("compacted", {})

        con = sqlite3.connect(f"file:{summary_db}?mode=ro", uri=True, timeout=5.0)
        try:
            candidates = fetch_candidates(
                con, app_root=app_root, min_tokens=args.min_tokens,
                immediate_tokens=args.immediate_tokens, min_idle_sec=args.min_idle,
                max_idle_sec=args.max_idle, now_ts=time.time(),
                only_conv=args.conversation, verbose=args.verbose and not args.as_json,
            )
        finally:
            con.close()

        results = []
        for cand in candidates:
            cid = cand["conversationId"]
            prev = compacted_map.get(cid)
            if prev:
                prev_status = prev.get("status")
                if prev_status == "ok" and prev.get("stepCount") == cand["stepCount"]:
                    if args.verbose and not args.as_json:
                        _log(f"skip {cid[:12]} ({cand['title']!r}): already compacted at step {cand['stepCount']}")
                    continue
                if prev_status != "ok" and (time.time() - float(prev.get("attemptedAt") or 0)) < RETRY_COOLDOWN_SEC:
                    if args.verbose and not args.as_json:
                        _log(f"skip {cid[:12]} ({cand['title']!r}): retry cooldown after {prev_status}")
                    continue

            if args.dry_run:
                results.append({"conversationId": cid, "title": cand["title"], "usedTokens": cand["usedTokens"], "idleSec": round(cand["idleSec"], 1), "stepCount": cand["stepCount"], "status": "dry_run"})
                if not args.as_json:
                    _log(f"[dry-run] would compact {cid} ({cand['title']!r}): {cand['usedTokens']:,} tok, idle {cand['idleSec']/60:.1f}m, steps={cand['stepCount']}")
                continue

            compacted_map[cid] = {"stepCount": cand["stepCount"], "attemptedAt": int(time.time()), "tokensBefore": cand["usedTokens"], "status": "started"}
            _save_state(state_file, state)
            if not args.as_json:
                _log(f"compacting {cid} ({cand['title']!r}): {cand['usedTokens']:,} tok, idle {cand['idleSec']/60:.1f}m")

            ok, detail = run_acp_compact(cid, cand["cwd"], gemini_dir, args.app_data_dir)
            post_info = inspect_transcript(cand["transcriptPath"])
            verified = ok and post_info["alreadyCompacted"]
            status = "ok" if verified else ("warn_no_checkpoint" if ok else "error")

            compacted_map[cid].update({"status": status, "detail": detail, "finishedAt": int(time.time())})
            _save_state(state_file, state)
            _append_compact_event(sdir, cid, cand["usedTokens"], status)
            results.append({"conversationId": cid, "title": cand["title"], "usedTokens": cand["usedTokens"], "status": status, "detail": detail})
            if not args.as_json:
                _log(f"compact {status} on {cid} ({cand['title']!r}): {detail}")

        if args.as_json:
            print(json.dumps({"eligible": len(candidates), "results": results}, ensure_ascii=False))
        elif not results and args.verbose:
            _log("no eligible Antigravity conversations to compact")
        return 0
    finally:
        fcntl.flock(lock_fd.fileno(), fcntl.LOCK_UN)
        lock_fd.close()


if __name__ == "__main__":
    raise SystemExit(main())
