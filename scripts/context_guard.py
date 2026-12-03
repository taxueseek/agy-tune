#!/usr/bin/env python3
"""agy-tune PreToolUse context-guard hook for read_file (stdlib Python fallback).

Blocks unbounded, oversized (>MAX_LINES), invalid-range (start > end),
huge/minified (>MAX_BYTES), or unchanged duplicate-range text reads so
<work_efficiently> cannot trigger whole-file or read-loop context bloat.
Fails open on errors or binary/media files.
"""

from __future__ import annotations

import json
import os
import shutil
import subprocess
import sys
import tempfile
import time

try:
    import fcntl
except ImportError:  # pragma: no cover - Windows fallback
    fcntl = None  # type: ignore[assignment]

def _env_int(name: str, default: int, min_val: int = 0) -> int:
    raw = os.environ.get(name)
    if raw is None or not raw.strip():
        return default
    try:
        val = int(raw.strip())
    except ValueError:
        return default
    return val if val >= min_val else default


MAX_LINES = _env_int("AGY_CONTEXT_GUARD_MAX_LINES", 250, min_val=1)
CLAMP_LINES = min(MAX_LINES, 200)
MAX_BYTES = _env_int("AGY_CONTEXT_GUARD_MAX_BYTES", 32768, min_val=1)
DEDUP_SEC = _env_int("AGY_CONTEXT_GUARD_DEDUP_SEC", 60, min_val=0)
IMAGE_KB = _env_int("AGY_CONTEXT_GUARD_IMAGE_KB", 400, min_val=0)
CLAMP_MODE = os.environ.get("AGY_CONTEXT_GUARD_MODE", "clamp").strip().lower() != "deny"
OUTLINE_ENABLED = os.environ.get("AGY_CONTEXT_GUARD_OUTLINE", "0").strip().lower() in {"1", "true", "yes", "on"}
OUTLINE_MAX_BYTES = 1600
OUTLINE_TIMEOUT_SEC = 0.2
MAX_CACHE_ENTRIES = 64
EVENT_LOG_MAX_BYTES = 262144
IMAGE_EXTS = {".png", ".jpg", ".jpeg", ".webp", ".gif", ".bmp"}
CODE_EXTS = {
    ".py", ".js", ".jsx", ".ts", ".tsx", ".mjs", ".cjs",
    ".go", ".rs", ".c", ".h", ".cc", ".cpp", ".hpp",
    ".java", ".kt", ".swift", ".rb", ".php", ".cs", ".scala", ".lua",
}
BINARY_EXTS = {
    ".png", ".jpg", ".jpeg", ".gif", ".webp", ".bmp", ".ico", ".svg",
    ".pdf", ".mp4", ".mov", ".mp3", ".wav", ".m4a",
    ".zip", ".tar", ".gz", ".7z", ".db", ".sqlite", ".pb", ".woff", ".woff2",
}


def _to_int(val: object) -> int | None:
    if val is None or isinstance(val, bool):
        return None
    try:
        return int(str(val).strip().strip('"'))
    except (ValueError, TypeError):
        return None


def _scan_lines_and_bytes(
    path: str, start_line: int, line_limit: int, byte_end_line: int, max_bytes: int
) -> tuple[int, int]:
    """Single-pass scan counting lines up to line_limit and bytes in [start_line, byte_end_line]."""
    count = 0
    total_bytes = 0
    with open(path, "rb") as fh:
        for chunk in fh:
            count += 1
            if start_line <= count <= byte_end_line and total_bytes <= max_bytes:
                total_bytes += len(chunk)
            if count > line_limit and (count > byte_end_line or total_bytes > max_bytes):
                return count, total_bytes
    return count, total_bytes


def _range_bytes_up_to(path: str, start_line: int, end_line: int, max_bytes: int) -> int:
    total = 0
    with open(path, "rb") as fh:
        for idx, chunk in enumerate(fh, 1):
            if idx < start_line:
                continue
            if idx > end_line:
                break
            total += len(chunk)
            if total > max_bytes:
                return total
    return total


def _sanitize_session_key(val: object) -> str:
    if not val or not isinstance(val, str):
        return "default"
    cleaned = "".join(ch for ch in val if ord(ch) >= 0x20 and ch not in "\t\n\r").strip()
    return cleaned[:127] if cleaned else "default"


def _extract_session_key(payload: dict) -> str:
    for key in ("conversationId", "sessionId", "conversation_id", "session_id"):
        val = payload.get(key)
        if isinstance(val, str) and val.strip():
            return _sanitize_session_key(val)
    env_v = (
        os.environ.get("AGY_CONTEXT_GUARD_SESSION_ID")
        or os.environ.get("ANTIGRAVITY_CONVERSATION_ID")
        or os.environ.get("AGY_SESSION_ID")
    )
    return _sanitize_session_key(env_v)


def _state_dir(create: bool = False) -> str:
    override = os.environ.get("AGY_CONTEXT_GUARD_DATA_DIR", "").strip()
    if override:
        base = override
    else:
        plugin_data = os.environ.get("PLUGIN_DATA", "").strip()
        if plugin_data:
            base = plugin_data
        else:
            uid = os.getuid() if hasattr(os, "getuid") else 0
            base = os.path.join(tempfile.gettempdir(), f"agy-tune-data-{uid}")
    if create:
        try:
            os.makedirs(base, exist_ok=True)
        except OSError:
            pass
    return base


def _is_paused() -> bool:
    return os.path.exists(os.path.join(_state_dir(create=False), "paused"))


def _record_event(action: str, bname: str, start: int, end: int, reason: str) -> None:
    try:
        sdir = _state_dir(create=True)
        log_path = os.path.join(sdir, "events.jsonl")
        if os.path.isfile(log_path) and os.path.getsize(log_path) >= EVENT_LOG_MAX_BYTES:
            prev_path = os.path.join(sdir, "events.previous.jsonl")
            os.replace(log_path, prev_path)
        entry = {
            "ts": int(time.time()),
            "action": action,
            "file": bname,
            "start": start,
            "end": end,
            "reason": reason[:240],
        }
        with open(log_path, "a", encoding="utf-8") as fh:
            fh.write(json.dumps(entry, ensure_ascii=False, separators=(",", ":")) + "\n")
    except OSError:
        pass


def _cache_path() -> str:
    override = os.environ.get("AGY_CONTEXT_GUARD_CACHE_FILE", "").strip()
    if override:
        return override
    uid = os.getuid() if hasattr(os, "getuid") else 0
    return os.path.join(_state_dir(create=True), f"read-cache-{uid}.tsv")


def _check_and_record_dedup(session: str, path: str, start: int, end: int, mtime: int, size: int) -> dict | None:
    if DEDUP_SEC <= 0:
        return None
    cpath = _cache_path()
    lock_fh = None
    if fcntl is not None:
        try:
            lock_fh = open(f"{cpath}.lock", "a+b")
            fcntl.flock(lock_fh.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            if lock_fh is not None:
                lock_fh.close()
            return None
        except OSError:
            if lock_fh is not None:
                lock_fh.close()
                lock_fh = None

    try:
        now = int(time.time())
        kept: list[tuple[int, str, int, int, int, int, str]] = []
        dup_age: int | None = None
        dup_start = 0
        dup_end = 0

        try:
            if os.path.isfile(cpath):
                with open(cpath, "r", encoding="utf-8", errors="replace") as fh:
                    for raw in fh:
                        parts = raw.rstrip("\r\n").split("\t", 6)
                        if len(parts) != 7:
                            continue
                        try:
                            ts = int(parts[0])
                            sess = parts[1]
                            s, e, mt, sz = (int(parts[2]), int(parts[3]), int(parts[4]), int(parts[5]))
                        except ValueError:
                            continue
                        p = parts[6]
                        age = now - ts
                        if age < 0 or age > DEDUP_SEC:
                            continue
                        kept.append((ts, sess, s, e, mt, sz, p))
                        if sess == session and p == path and mt == mtime and sz == size and start >= s and end <= e:
                            if dup_age is None or age < dup_age:
                                dup_age = age
                                dup_start = s
                                dup_end = e
        except OSError:
            return None

        if dup_age is not None:
            bname = os.path.basename(path)
            reason = (
                f"context-guard: duplicate read of {bname} lines {start}-{end} "
                f"(unchanged, already covered by lines {dup_start}-{dup_end} read {dup_age}s ago within {DEDUP_SEC}s window). "
                "Next: reuse content in context, edit the file, or read a different line range."
            )
            _record_event("dedup", bname, start, end, reason)
            return {"decision": "deny", "reason": reason}

        kept.append((now, session, start, end, mtime, size, path))
        if len(kept) > MAX_CACHE_ENTRIES:
            kept = kept[-MAX_CACHE_ENTRIES:]

        try:
            tmp = f"{cpath}.tmp.{os.getpid()}"
            with open(tmp, "w", encoding="utf-8") as fh:
                for ts, sess, s, e, mt, sz, p in kept:
                    fh.write(f"{ts}\t{sess}\t{s}\t{e}\t{mt}\t{sz}\t{p}\n")
            os.replace(tmp, cpath)
        except OSError:
            pass
        return None
    finally:
        if lock_fh is not None:
            try:
                fcntl.flock(lock_fh.fileno(), fcntl.LOCK_UN)
            except OSError:
                pass
            lock_fh.close()


def _find_ast_grep() -> str | None:
    found = shutil.which("ast-grep")
    if found:
        return found
    candidates = [
        "/opt/homebrew/bin/ast-grep",
        "/usr/local/bin/ast-grep",
        os.path.join(os.path.expanduser("~"), ".local", "bin", "ast-grep"),
    ]
    for cand in candidates:
        if os.path.isfile(cand) and os.access(cand, os.X_OK):
            return cand
    return None


def _run_ast_grep_outline(path: str) -> str:
    if not OUTLINE_ENABLED:
        return ""
    binary = _find_ast_grep()
    if not binary:
        return ""
    try:
        proc = subprocess.run(
            [binary, "outline", "--", path],
            stdin=subprocess.DEVNULL,
            capture_output=True,
            timeout=OUTLINE_TIMEOUT_SEC,
        )
    except (OSError, subprocess.TimeoutExpired):
        return ""
    if proc.returncode != 0 or not proc.stdout:
        return ""
    raw = proc.stdout
    truncated = len(raw) > OUTLINE_MAX_BYTES
    snippet = raw[:OUTLINE_MAX_BYTES].decode("utf-8", errors="ignore").rstrip()
    if not snippet:
        return ""
    return f"{snippet}\n...(truncated)" if truncated else snippet


def _build_locate_hint(path: str, bname: str) -> str:
    ext = os.path.splitext(path)[1].lower()
    if ext in CODE_EXTS:
        hint = (
            f"Next: run ast-grep outline {bname} (or rg -n \"<pattern>\" {bname}) "
            "to locate target lines, then read_file with StartLine/EndLine (<=200 lines)."
        )
        outline = _run_ast_grep_outline(path)
        if outline:
            return f"{hint}\nOutline:\n{outline}"
        return hint
    return (
        f"Next: locate target lines with rg -n \"<pattern>\" {bname}, "
        "then read_file with StartLine/EndLine (<=200 lines)."
    )


def _deny(bname: str, start: int, end: int, reason: str) -> dict:
    _record_event("deny", bname, start, end, reason)
    return {"decision": "deny", "reason": reason}


def _clamp(bname: str, start: int, end: int, orig_end: int) -> dict:
    _record_event("clamp", bname, start, end, f"clamped to {start}-{end} (requested end={orig_end})")
    return {"decision": "allow", "overwrite": {"StartLine": start, "EndLine": end}}


def evaluate(payload: dict) -> dict:
    if _is_paused():
        return {"decision": "allow"}
    tool_call = payload.get("toolCall") or {}
    if tool_call.get("name") != "read_file":
        return {"decision": "allow"}

    args = tool_call.get("args") or {}
    path = str(args.get("Path") or "").strip().strip('"')
    if not path or not os.path.isfile(path):
        return {"decision": "allow"}

    ext = os.path.splitext(path)[1].lower()
    if ext in IMAGE_EXTS and IMAGE_KB > 0:
        tpath = str(payload.get("transcriptPath") or payload.get("transcript_path") or "").strip()
        if tpath and os.path.isfile(tpath):
            try:
                tsize = os.path.getsize(tpath)
                if tsize >= IMAGE_KB * 1024:
                    bname = os.path.basename(path)
                    return _deny(
                        bname, 0, 0,
                        f"context-guard: reading image {bname} in a long session (transcript {tsize // 1024}KB >= {IMAGE_KB}KB) "
                        "risks prompt-cache invalidation and TTFT spikes. "
                        "Next: delegate image inspection to a read-only subagent and return text findings.",
                    )
            except OSError:
                pass
    if ext in BINARY_EXTS:
        return {"decision": "allow"}

    try:
        st = os.stat(path)
    except OSError:
        return {"decision": "allow"}
    mtime = int(st.st_mtime)
    size = int(st.st_size)

    start = _to_int(args.get("StartLine"))
    end = _to_int(args.get("EndLine"))
    byte_offset = _to_int(args.get("ByteOffset"))
    has_byte_offset = byte_offset is not None and byte_offset > 0
    if start is None and end is not None:
        start = 1
    bname = os.path.basename(path)
    session = _extract_session_key(payload)
    if has_byte_offset:
        suffix = f"#bo={byte_offset}"
        session = f"{session[:127 - len(suffix)]}{suffix}"

    if start is not None and end is not None:
        if start < 1 or end < start:
            return _deny(
                bname, start, end,
                f"context-guard: invalid line range ({start}-{end}) for {bname}. "
                "Next: provide 1-based StartLine <= EndLine (<=200 lines per slice).",
            )
        span = end - start + 1
        was_clamped = False
        eff_end = end
        if span > MAX_LINES:
            if not CLAMP_MODE:
                return _deny(
                    bname, start, end,
                    f"context-guard: requested {span} lines ({start}-{end}) of {bname} ({size} bytes), "
                    f"exceeding {MAX_LINES}-line cap. {_build_locate_hint(path, bname)}",
                )
            eff_end = start + CLAMP_LINES - 1
            was_clamped = True
        if not has_byte_offset and size > MAX_BYTES:
            try:
                slice_bytes = _range_bytes_up_to(path, start, eff_end, MAX_BYTES)
            except OSError:
                slice_bytes = 0
            if slice_bytes > MAX_BYTES:
                return _deny(
                    bname, start, eff_end,
                    f"context-guard: lines {start}-{eff_end} of {bname} exceed {MAX_BYTES}-byte cap "
                    f"({slice_bytes}+ bytes, file {size} bytes). "
                    "Next: read a narrower slice or inspect with rg / ByteOffset.",
                )
        dup = _check_and_record_dedup(session, path, start, eff_end, mtime, size)
        if dup is not None:
            return dup
        if was_clamped:
            return _clamp(bname, start, eff_end, end)
        return {"decision": "allow"}

    if start is not None and start < 1:
        return _deny(
            bname, start, 0,
            f"context-guard: invalid StartLine ({start}) for {bname}. "
            "Next: use 1-based line numbers.",
        )

    effective_start = start if (start is not None and start > 1) else 1
    try:
        if not has_byte_offset and effective_start == 1 and size > MAX_BYTES:
            if not CLAMP_MODE:
                return _deny(
                    bname, 1, 0,
                    f"context-guard: {bname} is {size} bytes "
                    f"(>{MAX_BYTES}-byte cap for unbounded read). {_build_locate_hint(path, bname)}",
                )
            clamped_end = CLAMP_LINES
            slice_bytes = _range_bytes_up_to(path, 1, clamped_end, MAX_BYTES)
            if slice_bytes > MAX_BYTES:
                return _deny(
                    bname, 1, clamped_end,
                    f"context-guard: lines 1-{clamped_end} of {bname} exceed {MAX_BYTES}-byte cap "
                    f"({slice_bytes}+ bytes, file {size} bytes). "
                    "Next: read a narrower slice or inspect with rg / ByteOffset.",
                )
            dup = _check_and_record_dedup(session, path, 1, clamped_end, mtime, size)
            if dup is not None:
                return dup
            return _clamp(bname, 1, clamped_end, 0)
        need_limit = effective_start - 1 + MAX_LINES
        byte_end = effective_start + CLAMP_LINES - 1 if CLAMP_MODE else need_limit
        lines, scanned_bytes = _scan_lines_and_bytes(
            path, effective_start, need_limit, byte_end, MAX_BYTES
        )
    except OSError:
        return {"decision": "allow"}

    remaining = lines - (effective_start - 1)
    if remaining > MAX_LINES:
        if not CLAMP_MODE:
            return _deny(
                bname, effective_start, 0,
                f"context-guard: {bname} has >{need_limit} lines ({size} bytes, "
                f">{MAX_LINES} lines from line {effective_start}). {_build_locate_hint(path, bname)}",
            )
        clamped_end = effective_start + CLAMP_LINES - 1
        if not has_byte_offset and size > MAX_BYTES and scanned_bytes > MAX_BYTES:
            return _deny(
                bname, effective_start, clamped_end,
                f"context-guard: lines {effective_start}-{clamped_end} of {bname} exceed {MAX_BYTES}-byte cap "
                f"({scanned_bytes}+ bytes, file {size} bytes). "
                "Next: read a narrower slice or inspect with rg / ByteOffset.",
            )
        dup = _check_and_record_dedup(session, path, effective_start, clamped_end, mtime, size)
        if dup is not None:
            return dup
        return _clamp(bname, effective_start, clamped_end, lines)

    effective_end = max(effective_start, lines)
    if not has_byte_offset and effective_start > 1 and size > MAX_BYTES:
        if effective_end <= byte_end:
            slice_bytes = scanned_bytes
        else:
            try:
                slice_bytes = _range_bytes_up_to(path, effective_start, effective_end, MAX_BYTES)
            except OSError:
                slice_bytes = 0
        if slice_bytes > MAX_BYTES:
            return _deny(
                bname, effective_start, effective_end,
                f"context-guard: lines {effective_start}-{effective_end} of {bname} exceed {MAX_BYTES}-byte cap "
                f"({slice_bytes}+ bytes, file {size} bytes). "
                "Next: read a narrower slice or inspect with rg / ByteOffset.",
            )

    dup = _check_and_record_dedup(session, path, effective_start, effective_end, mtime, size)
    if dup is not None:
        return dup

    return {"decision": "allow"}


def main() -> int:
    try:
        raw = sys.stdin.read()
        payload = json.loads(raw) if raw.strip() else {}
    except Exception:
        print(json.dumps({"decision": "allow"}))
        return 0

    result = evaluate(payload)
    print(json.dumps(result, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
