#!/usr/bin/env python3
"""Audit Antigravity CLI transcript.jsonl files for context bloat metrics.

Usage:
  python3 scripts/audit_context_bloat.py [--since YYYY-MM-DD] [--top 8] [--json]
"""

from __future__ import annotations

import argparse
import glob
import json
import os
import re
from pathlib import Path

BIN_EXTS = {
    ".png", ".jpg", ".jpeg", ".gif", ".webp", ".bmp", ".ico", ".svg",
    ".pdf", ".mp4", ".mov", ".mp3", ".wav", ".m4a",
    ".zip", ".tar", ".gz", ".7z", ".db", ".sqlite", ".pb", ".woff", ".woff2",
}


def _unq(val: object) -> str:
    s = str(val or "")
    if len(s) >= 2 and s[0] == '"' and s[-1] == '"':
        try:
            return str(json.loads(s))
        except Exception:
            return s.strip('"')
    return s


def _to_int(val: object) -> int | None:
    if val is None or isinstance(val, bool):
        return None
    try:
        return int(_unq(val))
    except (ValueError, TypeError):
        return None


def analyze_transcript(fp: str) -> dict | None:
    try:
        with open(fp, "r", encoding="utf-8") as fh:
            objs = [json.loads(line) for line in fh if line.strip()]
    except Exception:
        return None
    if not objs:
        return None

    parts = Path(fp).parts
    conv_id = parts[parts.index("brain") + 1] if "brain" in parts else Path(fp).parent.name
    first_ts = next((o.get("created_at") for o in objs if o.get("created_at")), "")
    if not first_ts:
        return None

    has_edit = False
    first_edit_ctx = 0
    first_edit_reads = 0
    peak_ctx = 0
    max_par_reads = 0
    unb_text_gt200 = 0
    oversized_span_gt250 = 0
    reminders = 0
    unthrottled_cmds = 0
    total_cmds = 0

    for obj in objs:
        t = obj.get("type")
        if t == "SYSTEM_MESSAGE":
            if "work efficiently" in (obj.get("content") or "").lower():
                reminders += 1
        elif t == "PLANNER_RESPONSE":
            ctx = (obj.get("input_tokens") or 0) + (obj.get("cache_read_tokens") or 0)
            if ctx > peak_ctx:
                peak_ctx = ctx

            turn_reads = 0
            turn_has_edit = False
            for tc in obj.get("tool_calls") or []:
                name = tc.get("name") or ""
                args = tc.get("args") or {}
                if name in ("edit_file", "write_file"):
                    turn_has_edit = True
                elif name == "read_file":
                    turn_reads += 1
                    if not has_edit:
                        first_edit_reads += 1
                    path = _unq(args.get("Path"))
                    s_line = _to_int(args.get("StartLine"))
                    e_line = _to_int(args.get("EndLine"))
                    if s_line is not None and e_line is not None:
                        if e_line - s_line + 1 > 250:
                            oversized_span_gt250 += 1
                    elif path and os.path.isfile(path):
                        if os.path.splitext(path)[1].lower() not in BIN_EXTS:
                            try:
                                with open(path, "rb") as pf:
                                    lc = sum(1 for _ in pf)
                                if lc > 200:
                                    unb_text_gt200 += 1
                            except OSError:
                                pass
                elif name == "run_command":
                    total_cmds += 1
                    cmd = _unq(args.get("CommandLine"))
                    if re.search(r"\b(rg|find|git\s+diff|ls)\b", cmd) and not re.search(
                        r"(\|\s*(head|tail|wc)|-l\b|--count\b|--max-depth|-maxdepth)", cmd
                    ):
                        unthrottled_cmds += 1

            if turn_reads > max_par_reads:
                max_par_reads = turn_reads
            if turn_has_edit and not has_edit:
                has_edit = True
                first_edit_ctx = ctx

    return {
        "conv_id": conv_id[:8],
        "date": first_ts[:10],
        "has_edit": has_edit,
        "first_edit_ctx": first_edit_ctx,
        "first_edit_reads": first_edit_reads,
        "peak_ctx": peak_ctx,
        "max_par_reads": max_par_reads,
        "unb_text_gt200": unb_text_gt200,
        "oversized_span_gt250": oversized_span_gt250,
        "reminders": reminders,
        "unthrottled_cmds": unthrottled_cmds,
        "total_cmds": total_cmds,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description="Audit Antigravity CLI transcripts for context bloat.")
    parser.add_argument("--since", default="2026-01-01", help="Filter sessions on/after YYYY-MM-DD")
    parser.add_argument("--top", type=int, default=8, help="Show top N coding sessions by first-edit ctx")
    parser.add_argument("--json", action="store_true", dest="as_json", help="Emit JSON summary")
    args = parser.parse_args()

    ghome = Path(os.environ.get("AGY_HOME") or (Path.home() / ".gemini")).expanduser()
    pattern = str(ghome / "antigravity-cli/brain/*/.system_generated/logs/transcript.jsonl")
    rows = []
    for fp in sorted(glob.glob(pattern)):
        item = analyze_transcript(fp)
        if item and item["date"] >= args.since:
            rows.append(item)

    coding = [r for r in rows if r["has_edit"]]
    ctxs = sorted(r["first_edit_ctx"] for r in coding)
    summary = {
        "since": args.since,
        "total_sessions": len(rows),
        "coding_sessions": len(coding),
        "first_edit_ctx_avg": int(sum(ctxs) / len(ctxs)) if ctxs else 0,
        "first_edit_ctx_median": ctxs[len(ctxs) // 2] if ctxs else 0,
        "first_edit_ctx_p90": ctxs[min(len(ctxs) - 1, int(len(ctxs) * 0.9))] if ctxs else 0,
        "parallel_gt3_sessions": sum(1 for r in coding if r["max_par_reads"] > 3),
        "unbounded_gt200_reads": sum(r["unb_text_gt200"] for r in rows),
        "oversized_gt250_slices": sum(r["oversized_span_gt250"] for r in rows),
        "work_efficiently_reminders": sum(r["reminders"] for r in rows),
        "top_sessions": sorted(coding, key=lambda x: x["first_edit_ctx"], reverse=True)[: args.top],
    }

    if args.as_json:
        print(json.dumps(summary, indent=2, ensure_ascii=False))
        return 0

    print(f"Since {args.since}: total={len(rows)}, coding={len(coding)}")
    if not coding:
        return 0

    print(
        f"  First-edit ctx: avg={summary['first_edit_ctx_avg']/1000:.1f}k, "
        f"median={summary['first_edit_ctx_median']/1000:.1f}k, "
        f"p90={summary['first_edit_ctx_p90']/1000:.1f}k, max={max(ctxs)/1000:.1f}k"
    )
    print(
        f"  Sessions >3 parallel read_file: {summary['parallel_gt3_sessions']}/{len(coding)} "
        f"({summary['parallel_gt3_sessions']*100/len(coding):.1f}%)"
    )
    print(
        f"  Unbounded >200L text reads: {summary['unbounded_gt200_reads']}, "
        f"Oversized >250L slices: {summary['oversized_gt250_slices']}"
    )
    print(f"  work_efficiently reminders: {summary['work_efficiently_reminders']}")
    print(f"\nTop {args.top} coding sessions by first-edit ctx:")
    for r in summary["top_sessions"]:
        print(
            f"  {r['date']} {r['conv_id']} ctx={r['first_edit_ctx']/1000:.1f}k peak={r['peak_ctx']/1000:.1f}k "
            f"reads={r['first_edit_reads']} parMax={r['max_par_reads']} unb200={r['unb_text_gt200']} span250={r['oversized_span_gt250']}"
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
