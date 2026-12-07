#!/usr/bin/env python3
"""agy-tune PreToolUse read_file guard (stdlib Python 3 fallback, fail-open)."""
from __future__ import annotations
import fcntl, json, os, subprocess, sys, tempfile, time
from pathlib import Path

DEF_MAX_LINES, DEF_CLAMP, DEF_MAX_BYTES, DEF_DEDUP, DEF_IMG_KB = 250, 200, 32768, 60, 400
IMG_EXTS = {".png", ".jpg", ".jpeg", ".webp", ".gif", ".bmp"}
BIN_EXTS = IMG_EXTS | {".ico",".svg",".pdf",".mp4",".mov",".mp3",".wav",".m4a",".zip",".tar",".gz",".7z",".db",".sqlite",".pb",".woff",".woff2"}
CODE_EXTS = {".py",".js",".jsx",".ts",".tsx",".mjs",".cjs",".go",".rs",".c",".h",".cc",".cpp",".hpp",".java",".kt",".swift",".rb",".php",".cs",".scala",".lua"}

def _eint(k: str, d: int, mn: int = 0) -> int:
    try:
        v = int(os.environ.get(k, "").strip())
        return v if v >= mn else d
    except ValueError:
        return d

def _tint(v) -> int | None:
    if isinstance(v, bool) or v is None: return None
    try: return int(v)
    except (TypeError, ValueError): return None

def _state_dir(create: bool = False) -> Path:
    for k in ("AGY_CONTEXT_GUARD_DATA_DIR", "PLUGIN_DATA"):
        v = os.environ.get(k, "").strip()
        if v:
            p = Path(v).expanduser()
            if create: p.mkdir(parents=True, exist_ok=True)
            return p
    gh = Path(os.environ.get("AGY_HOME") or (Path.home() / ".gemini")).expanduser()
    inst = gh / "antigravity-cli" / "plugin_data" / "agy-tune"
    p = inst if (inst.is_dir() or inst.parent.is_dir()) else Path(tempfile.gettempdir()) / f"agy-tune-data-{os.getuid()}"
    if create: p.mkdir(parents=True, exist_ok=True)
    return p

def _log_event(act: str, bn: str, s: int, e: int, rsn: str) -> None:
    try:
        sd = _state_dir(True)
        lp = sd / "events.jsonl"
        if lp.is_file() and lp.stat().st_size >= 262144:
            lp.replace(sd / "events.previous.jsonl")
        with lp.open("a", encoding="utf-8") as fh:
            fh.write(json.dumps({"ts": int(time.time()), "action": act, "file": bn[:256], "start": s, "end": e, "reason": rsn[:200]}, ensure_ascii=False, separators=(",", ":")) + "\n")
    except OSError:
        pass

def _deny(act: str, bn: str, s: int, e: int, rsn: str) -> dict:
    _log_event(act, bn, s, e, rsn)
    return {"decision": "deny", "reason": rsn}

def _clamp(bn: str, s: int, e: int, rsn: str) -> dict:
    _log_event("clamp", bn, s, e, rsn)
    return {"decision": "allow", "overwrite": {"StartLine": s, "EndLine": e}}

def _scan_lb(path: str, sl: int, sb: int) -> tuple[int, int]:
    lines = total = 0
    with open(path, "rb") as fh:
        for ln in fh:
            lines += 1; total += len(ln)
            if lines > sl and total > sb: break
    return lines, total

def _range_bytes(path: str, s: int, e: int, cap: int) -> int:
    acc = 0
    with open(path, "rb") as fh:
        for idx, ln in enumerate(fh, 1):
            if idx < s: continue
            if idx > e: break
            acc += len(ln)
            if acc > cap: return acc
    return acc

def _check_dedup(sess: str, path: str, s: int, e: int, mt: int, sz: int, win: int) -> tuple[int, int, int] | None:
    if win <= 0: return None
    ov = os.environ.get("AGY_CONTEXT_GUARD_CACHE_FILE", "").strip()
    cp = Path(ov) if ov else _state_dir(True) / f"read-cache-{os.getuid()}.tsv"
    now = int(time.time())
    try:
        fd = os.open(cp, os.O_RDWR | os.O_CREAT, 0o600)
    except OSError:
        return None
    try:
        try: fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError: return None
        with os.fdopen(os.dup(fd), "r", encoding="utf-8", errors="ignore") as rf:
            rows = []
            for ln in rf:
                ps = ln.rstrip("\n").split("\t")
                if len(ps) == 7:
                    ts = int(ps[0])
                    if now - ts <= win and now >= ts - 5:
                        rows.append((ts, ps[1], int(ps[2]), int(ps[3]), int(ps[4]), int(ps[5]), ps[6]))
        for ts, ss, cs, ce, cmt, csz, cpath in reversed(rows):
            if ss == sess and cpath == path and cmt == mt and csz == sz and cs <= s and ce >= e:
                return cs, ce, max(0, now - ts)
        rows.append((now, sess, s, e, mt, sz, path))
        rows = rows[-64:]
        os.lseek(fd, 0, os.SEEK_SET); os.ftruncate(fd, 0)
        with os.fdopen(os.dup(fd), "w", encoding="utf-8") as wf:
            for r in rows: wf.write("\t".join(map(str, r)) + "\n")
    except Exception:
        return None
    finally:
        try: fcntl.flock(fd, fcntl.LOCK_UN)
        except OSError: pass
        os.close(fd)
    return None

def _outline(path: str) -> str:
    if os.environ.get("AGY_CONTEXT_GUARD_OUTLINE", "").strip().lower() not in {"1", "true", "yes", "on"}: return ""
    if os.path.splitext(path)[1].lower() not in CODE_EXTS: return ""
    for ag in ("/opt/homebrew/bin/ast-grep", "/usr/local/bin/ast-grep", "/usr/bin/ast-grep"):
        if os.access(ag, os.X_OK):
            try:
                p = subprocess.run([ag, "outline", path], capture_output=True, text=True, timeout=0.2)
                if p.returncode == 0 and p.stdout.strip(): return "\nOutline:\n" + p.stdout[:1200]
            except Exception: pass
            break
    return ""

def evaluate(payload: dict) -> dict:
    if (_state_dir(False) / "paused").exists(): return {"decision": "allow"}
    tc = payload.get("toolCall") if isinstance(payload.get("toolCall"), dict) else None
    tname = (tc.get("name") if tc else payload.get("tool_name")) or ""
    args = (tc.get("args") if tc else payload.get("tool_input")) or {}
    if tname != "read_file" or not isinstance(args, dict): return {"decision": "allow"}
    path = str(args.get("Path") or args.get("path") or "").strip()
    if not path or not os.path.isfile(path): return {"decision": "allow"}

    st = os.stat(path)
    bn, ext = os.path.basename(path), os.path.splitext(path)[1].lower()
    ml, mb, ds, ik = _eint("AGY_CONTEXT_GUARD_MAX_LINES", DEF_MAX_LINES, 1), _eint("AGY_CONTEXT_GUARD_MAX_BYTES", DEF_MAX_BYTES, 1), _eint("AGY_CONTEXT_GUARD_DEDUP_SEC", DEF_DEDUP, 0), _eint("AGY_CONTEXT_GUARD_IMAGE_KB", DEF_IMG_KB, 0)
    clamp = os.environ.get("AGY_CONTEXT_GUARD_MODE", "clamp").strip().lower() != "deny"
    ctx_t = _tint(payload.get("contextTokens") or payload.get("context_tokens")) or 0
    if ext in IMG_EXTS:
        if ik > 0 and ctx_t >= 120000 and st.st_size > ik * 1024:
            return _deny("deny", bn, 0, 0, f"context-guard: blocked {st.st_size//1024}KB image {bn} at {ctx_t//1000}k ctx (>{ik}KB). Next: delegate to subagent.")
        return {"decision": "allow"}
    if ext in BIN_EXTS: return {"decision": "allow"}

    s_l = _tint(args.get("StartLine") if "StartLine" in args else args.get("start_line"))
    e_l = _tint(args.get("EndLine") if "EndLine" in args else args.get("end_line"))
    b_off = _tint(args.get("ByteOffset") if "ByteOffset" in args else args.get("byte_offset"))
    if (s_l is not None and s_l <= 0) or (e_l is not None and e_l <= 0) or (s_l is not None and e_l is not None and s_l > e_l):
        return _deny("deny", bn, s_l or 0, e_l or 0, f"context-guard: invalid range {s_l}-{e_l} for {bn}. Next: use 1-based StartLine<=EndLine.")

    cl_span = min(DEF_CLAMP, ml)
    eff_s, eff_e = s_l or 1, e_l or 0
    if b_off is None:
        if s_l is None and e_l is None:
            fl, fb = _scan_lb(path, ml, mb)
            if fl > ml:
                if clamp and _range_bytes(path, 1, cl_span, mb) <= mb: return _clamp(bn, 1, cl_span, "clamped unbounded read")
                return _deny("deny", bn, 1, fl, f"context-guard: {bn} >{ml}L. Next: rg -n then read <=200L slice.{_outline(path)}")
            if fb > mb: return _deny("deny", bn, 1, fl, f"context-guard: {bn} is {fb}B (>{mb}B, minified). Next: use rg/jq/head -c.")
            eff_e = max(1, fl)
        elif e_l is not None:
            sp = eff_e - eff_s + 1
            if sp > ml:
                ce = eff_s + cl_span - 1
                if clamp and _range_bytes(path, eff_s, ce, mb) <= mb: return _clamp(bn, eff_s, ce, "clamped oversized span")
                return _deny("deny", bn, eff_s, eff_e, f"context-guard: span {eff_s}-{eff_e} ({sp}L) >{ml}L on {bn}. Next: read <=200L.")
            if _range_bytes(path, eff_s, eff_e, mb) > mb:
                return _deny("deny", bn, eff_s, eff_e, f"context-guard: slice {eff_s}-{eff_e} of {bn} >{mb}B. Next: narrow range or use rg.")
        else:
            ce = eff_s + cl_span - 1
            if clamp and _range_bytes(path, eff_s, ce, mb) <= mb: return _clamp(bn, eff_s, ce, "clamped open-ended read")
            return _deny("deny", bn, eff_s, 0, f"context-guard: open-ended StartLine={eff_s} on {bn}. Next: set EndLine<={ce}.")

        sess = str(payload.get("conversationId") or payload.get("sessionId") or payload.get("session_id") or os.environ.get("AGY_CONTEXT_GUARD_SESSION_ID") or os.environ.get("AGY_SESSION_ID") or "default").replace("\t", "_").replace("\n", "_").strip() or "default"
        hit = _check_dedup(sess, path, eff_s, eff_e, int(st.st_mtime), int(st.st_size), ds)
        if hit:
            return _deny("dedup", bn, eff_s, eff_e, f"context-guard: duplicate read of {bn} lines {eff_s}-{eff_e} (covered by {hit[0]}-{hit[1]} {hit[2]}s ago). Next: reuse context.")
    return {"decision": "allow"}

def main() -> int:
    try:
        raw = sys.stdin.read()
        data = json.loads(raw) if raw.strip() else {}
        res = evaluate(data) if isinstance(data, dict) else {"decision": "allow"}
    except Exception:
        res = {"decision": "allow"}
    sys.stdout.write(json.dumps(res, ensure_ascii=False, separators=(",", ":")) + "\n")
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
