#!/usr/bin/env python3
"""agy-tune PreToolUse context-guard hook for read_file (stdlib Python fallback).

Blocks unbounded, oversized (>MAX_LINES), invalid-range (start > end), or
huge/minified (>MAX_BYTES) text reads so <work_efficiently> cannot trigger
whole-file context bloat. Fails open on errors or binary/media files.
"""

from __future__ import annotations

import json
import os
import sys

MAX_LINES = int(os.environ.get("AGY_CONTEXT_GUARD_MAX_LINES", "250"))
MAX_BYTES = int(os.environ.get("AGY_CONTEXT_GUARD_MAX_BYTES", "32768"))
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


def _count_lines(path: str, limit: int) -> int:
    count = 0
    with open(path, "rb") as fh:
        for _ in fh:
            count += 1
            if count > limit:
                return count
    return count


def evaluate(payload: dict) -> dict:
    tool_call = payload.get("toolCall") or {}
    if tool_call.get("name") != "read_file":
        return {"decision": "allow"}

    args = tool_call.get("args") or {}
    path = str(args.get("Path") or "").strip().strip('"')
    if not path or not os.path.isfile(path):
        return {"decision": "allow"}

    ext = os.path.splitext(path)[1].lower()
    if ext in BINARY_EXTS:
        return {"decision": "allow"}

    start = _to_int(args.get("StartLine"))
    end = _to_int(args.get("EndLine"))
    bname = os.path.basename(path)

    if start is not None and end is not None:
        if start < 1 or end < start:
            return {
                "decision": "deny",
                "reason": (
                    f"context-guard: invalid line range ({start}-{end}) for {bname}. "
                    "Provide 1-based StartLine <= EndLine (<=200 lines per slice)."
                ),
            }
        span = end - start + 1
        if span > MAX_LINES:
            return {
                "decision": "deny",
                "reason": (
                    f"context-guard: requested {span} lines ({start}-{end}) of "
                    f"{bname}, exceeding {MAX_LINES}-line cap. "
                    "Use rg -n first, then read <=200 lines per slice."
                ),
            }
        return {"decision": "allow"}

    if start is not None and start < 1:
        return {
            "decision": "deny",
            "reason": (
                f"context-guard: invalid StartLine ({start}) for {bname}. "
                "Use 1-based line numbers."
            ),
        }

    effective_start = start if (start is not None and start > 1) else 1
    try:
        size = os.path.getsize(path)
        if effective_start == 1 and size > MAX_BYTES:
            return {
                "decision": "deny",
                "reason": (
                    f"context-guard: {bname} is {size} bytes "
                    f"(>{MAX_BYTES}-byte cap for unbounded read). "
                    "Use rg -n first, then read_file with StartLine/EndLine (<=200 lines)."
                ),
            }
        need_limit = effective_start - 1 + MAX_LINES
        lines = _count_lines(path, need_limit)
    except OSError:
        return {"decision": "allow"}

    remaining = lines - (effective_start - 1)
    if remaining > MAX_LINES:
        return {
            "decision": "deny",
            "reason": (
                f"context-guard: {bname} has >{need_limit} lines "
                f"(>{MAX_LINES} lines from line {effective_start}). "
                "Do not read whole large files; run rg -n first, "
                "then call read_file with StartLine/EndLine (<=200 lines)."
            ),
        }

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
