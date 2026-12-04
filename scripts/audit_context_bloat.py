#!/usr/bin/env python3
"""Audit Antigravity CLI transcript.jsonl files for context bloat & tool output attribution.

Usage:
  python3 scripts/audit_context_bloat.py [--since YYYY-MM-DD] [--top 8] [--json | --agent]
"""

from __future__ import annotations

import argparse
import glob
import json
import os
import re
from datetime import datetime
from pathlib import Path

IMAGE_EXTS = {".png", ".jpg", ".jpeg", ".webp", ".gif", ".bmp"}
BIN_EXTS = {
    ".png", ".jpg", ".jpeg", ".gif", ".webp", ".bmp", ".ico", ".svg",
    ".pdf", ".mp4", ".mov", ".mp3", ".wav", ".m4a",
    ".zip", ".tar", ".gz", ".7z", ".db", ".sqlite", ".pb", ".woff", ".woff2",
}
TRACKED_TOOLS = ("run_command", "read_file", "edit_file", "write_file")
_UNTHROTTLED_CMD_RE = re.compile(r"\b(rg|find|git\s+diff|ls)\b")
_THROTTLED_FLAG_RE = re.compile(r"(\|\s*(head|tail|wc)|-l\b|--count\b|--max-depth|-maxdepth)")
_TRACKED_TYPE_MARKERS = ('"SYSTEM_MESSAGE"', '"PLANNER_RESPONSE"', '"GENERIC"')
_GT200_CACHE: dict[str, bool] = {}


def _is_gt200_lines(path: str) -> bool:
    cached = _GT200_CACHE.get(path)
    if cached is not None:
        return cached
    res = False
    if os.path.isfile(path) and os.path.splitext(path)[1].lower() not in BIN_EXTS:
        try:
            with open(path, "rb") as pf:
                newlines = 0
                has_nonempty_tail = False
                while True:
                    chunk = pf.read(65536)
                    if not chunk:
                        break
                    newlines += chunk.count(b"\n")
                    has_nonempty_tail = not chunk.endswith(b"\n")
                    if newlines > 200 or (newlines == 200 and has_nonempty_tail):
                        res = True
                        break
                if not res and newlines == 200 and has_nonempty_tail:
                    res = True
        except OSError:
            res = False
    _GT200_CACHE[path] = res
    return res


def _unq(val: object) -> str:
    s = str(val or "")
    if len(s) >= 2 and s[0] == '"' and s[-1] == '"':
        if "\\" not in s:
            return s[1:-1]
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


def _iter_jsonl(fp: str, *, filter_tracked: bool = False):
    try:
        fh = open(fp, "r", encoding="utf-8", errors="replace")
    except OSError:
        return
    with fh:
        need_first_ts = True
        for raw_line in fh:
            if not raw_line.strip():
                continue
            if filter_tracked and not need_first_ts:
                if not any(m in raw_line for m in _TRACKED_TYPE_MARKERS):
                    continue
            try:
                obj = json.loads(raw_line)
            except ValueError:
                continue
            if isinstance(obj, dict):
                if need_first_ts and obj.get("created_at"):
                    need_first_ts = False
                yield obj


def analyze_transcript(fp: str, since: str | None = None) -> dict | None:
    parts = Path(fp).parts
    conv_id = parts[parts.index("brain") + 1] if "brain" in parts else Path(fp).parent.name
    first_ts = ""

    first_turn_ctx = 0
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
    guard_denies = 0
    guard_clamps = 0
    guard_retries = 0
    turns = 0
    total_input_tokens = 0
    total_cache_read_tokens = 0
    total_output_tokens = 0
    long_ctx_image_reads = 0
    output_spills = 0
    stall_gt60s = 0
    prev_ts: datetime | None = None
    tool_output_chars: dict[str, int] = {k: 0 for k in (*TRACKED_TOOLS, "other")}

    pending_tools: list[tuple[str, str]] = []
    last_denied_paths: set[str] = set()

    for obj in _iter_jsonl(fp, filter_tracked=True):
        if not first_ts and obj.get("created_at"):
            first_ts = str(obj.get("created_at"))
            if since and first_ts[:10] < since:
                return None
        t = obj.get("type")
        if t == "SYSTEM_MESSAGE":
            if "work efficiently" in (obj.get("content") or "").lower():
                reminders += 1
        elif t == "PLANNER_RESPONSE":
            turns += 1
            in_tok = obj.get("input_tokens") or 0
            cache_tok = obj.get("cache_read_tokens") or 0
            out_tok = obj.get("output_tokens") or 0
            total_input_tokens += in_tok
            total_cache_read_tokens += cache_tok
            total_output_tokens += out_tok
            ctx = in_tok + cache_tok
            ts_str = obj.get("created_at")
            if isinstance(ts_str, str) and ts_str:
                try:
                    cur_dt = datetime.fromisoformat(ts_str.replace("Z", "+00:00"))
                    if prev_ts is not None and (cur_dt - prev_ts).total_seconds() > 60:
                        stall_gt60s += 1
                    prev_ts = cur_dt
                except ValueError:
                    pass
            if ctx > 0 and first_turn_ctx == 0:
                first_turn_ctx = ctx
            if ctx > peak_ctx:
                peak_ctx = ctx

            turn_reads = 0
            turn_has_edit = False
            pending_tools = []
            turn_read_paths: set[str] = set()
            for tc in obj.get("tool_calls") or []:
                name = tc.get("name") or ""
                args = tc.get("args") or {}
                path = _unq(args.get("Path")) if name in ("read_file", "edit_file", "write_file") else ""
                pending_tools.append((name, path))
                if name in ("edit_file", "write_file"):
                    turn_has_edit = True
                elif name == "read_file":
                    turn_reads += 1
                    if path and ctx >= 120000 and os.path.splitext(path)[1].lower() in IMAGE_EXTS:
                        long_ctx_image_reads += 1
                    if path:
                        turn_read_paths.add(path)
                        if path in last_denied_paths:
                            guard_retries += 1
                    if not has_edit:
                        first_edit_reads += 1
                    s_line = _to_int(args.get("StartLine"))
                    e_line = _to_int(args.get("EndLine"))
                    if s_line is not None and e_line is not None:
                        if e_line - s_line + 1 > 250:
                            oversized_span_gt250 += 1
                    elif path and _is_gt200_lines(path):
                        unb_text_gt200 += 1
                elif name == "run_command":
                    total_cmds += 1
                    cmd = _unq(args.get("CommandLine"))
                    if _UNTHROTTLED_CMD_RE.search(cmd) and not _THROTTLED_FLAG_RE.search(cmd):
                        unthrottled_cmds += 1

            last_denied_paths.clear()
            if turn_reads > max_par_reads:
                max_par_reads = turn_reads
            if turn_has_edit and not has_edit:
                has_edit = True
                first_edit_ctx = ctx
        elif t == "GENERIC":
            tool_name, tool_path = pending_tools.pop(0) if pending_tools else ("other", "")
            content = str(obj.get("content") or "")
            bucket = tool_name if tool_name in TRACKED_TOOLS else "other"
            tool_output_chars[bucket] += len(content)
            if "context-guard:" in content:
                guard_denies += 1
                if tool_path:
                    last_denied_paths.add(tool_path)
            elif tool_name == "read_file" and "A pre-tool hook changed the arguments" in content:
                guard_clamps += 1
            if "output was truncated due to being too long" in content or ".system_generated/steps/" in content:
                output_spills += 1

    if not first_ts:
        return None
    return {
        "conv_id": conv_id[:8],
        "date": first_ts[:10],
        "first_turn_ctx": first_turn_ctx,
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
        "guard_denies": guard_denies,
        "guard_clamps": guard_clamps,
        "guard_retries": guard_retries,
        "turns": turns,
        "input_tokens": total_input_tokens,
        "cache_read_tokens": total_cache_read_tokens,
        "output_tokens": total_output_tokens,
        "long_ctx_image_reads": long_ctx_image_reads,
        "output_spills": output_spills,
        "stall_gt60s": stall_gt60s,
        "tool_output_chars": tool_output_chars,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description="Audit Antigravity CLI transcripts for context bloat.")
    parser.add_argument("--since", default="2026-01-01", help="Filter sessions on/after YYYY-MM-DD")
    parser.add_argument("--top", type=int, default=8, help="Show top N coding sessions by first-edit ctx")
    parser.add_argument("--json", action="store_true", dest="as_json", help="Emit full JSON summary")
    parser.add_argument("--agent", action="store_true", dest="as_agent", help="Emit compact JSON for agent consumption")
    args = parser.parse_args()

    ghome = Path(os.environ.get("AGY_HOME") or (Path.home() / ".gemini")).expanduser()
    pattern = str(ghome / "antigravity-cli/brain/*/.system_generated/logs/transcript.jsonl")
    since_mtime_cutoff: float | None = None
    try:
        since_mtime_cutoff = datetime.strptime(args.since, "%Y-%m-%d").timestamp() - 86400.0
    except ValueError:
        since_mtime_cutoff = None

    rows = []
    for fp in sorted(glob.glob(pattern)):
        if since_mtime_cutoff is not None:
            try:
                if os.path.getmtime(fp) < since_mtime_cutoff:
                    continue
            except OSError:
                continue
        item = analyze_transcript(fp, since=args.since)
        if item and item["date"] >= args.since:
            rows.append(item)

    coding = [r for r in rows if r["has_edit"]]
    ctxs = sorted(r["first_edit_ctx"] for r in coding)
    first_turns = sorted(r["first_turn_ctx"] for r in rows if r["first_turn_ctx"] > 0)

    # Trend comparison: split chronologically ordered coding sessions into earlier vs recent half
    coding_chrono = sorted(coding, key=lambda x: (x["date"], x["conv_id"]))
    trend: dict[str, object] | None = None
    if len(coding_chrono) >= 2:
        mid = len(coding_chrono) // 2
        early_ctxs = sorted(r["first_edit_ctx"] for r in coding_chrono[:mid])
        recent_ctxs = sorted(r["first_edit_ctx"] for r in coding_chrono[mid:])
        early_med = early_ctxs[len(early_ctxs) // 2]
        recent_med = recent_ctxs[len(recent_ctxs) // 2]
        delta_pct = round((recent_med - early_med) * 100.0 / early_med, 1) if early_med else 0.0
        trend = {
            "earlier_sessions": len(early_ctxs),
            "recent_sessions": len(recent_ctxs),
            "earlier_first_edit_median": early_med,
            "recent_first_edit_median": recent_med,
            "delta_pct": delta_pct,
        }

    agg_tool_chars: dict[str, int] = {k: 0 for k in (*TRACKED_TOOLS, "other")}
    for r in rows:
        for k, v in r["tool_output_chars"].items():
            agg_tool_chars[k] = agg_tool_chars.get(k, 0) + v
    total_out_chars = sum(agg_tool_chars.values())
    tool_share_pct = {
        k: round(v * 100.0 / total_out_chars, 1) if total_out_chars else 0.0
        for k, v in agg_tool_chars.items()
    }

    guard_clamps = sum(r["guard_clamps"] for r in rows)
    guard_denies = sum(r["guard_denies"] for r in rows)
    # Conservative savings estimate: ~2.5k tokens per clamped/denied oversized or duplicate read
    est_guard_saved_tokens = (guard_clamps + guard_denies) * 2500

    sum_in = sum(r["input_tokens"] for r in rows)
    sum_cache = sum(r["cache_read_tokens"] for r in rows)
    sum_out = sum(r["output_tokens"] for r in rows)
    cache_hit_pct = round(sum_cache * 100.0 / (sum_in + sum_cache), 1) if (sum_in + sum_cache) else 0.0
    est_billable_quota = int(sum_in + 0.1 * sum_cache + 5.0 * sum_out)
    long_ctx_images = sum(r["long_ctx_image_reads"] for r in rows)
    output_spills = sum(r["output_spills"] for r in rows)
    stalls_gt60s = sum(r["stall_gt60s"] for r in rows)

    summary = {
        "since": args.since,
        "total_sessions": len(rows),
        "coding_sessions": len(coding),
        "first_turn_ctx_median": first_turns[len(first_turns) // 2] if first_turns else 0,
        "first_edit_ctx_avg": int(sum(ctxs) / len(ctxs)) if ctxs else 0,
        "first_edit_ctx_median": ctxs[len(ctxs) // 2] if ctxs else 0,
        "first_edit_ctx_p90": ctxs[min(len(ctxs) - 1, int(len(ctxs) * 0.9))] if ctxs else 0,
        "trend": trend,
        "parallel_gt3_sessions": sum(1 for r in coding if r["max_par_reads"] > 3),
        "unbounded_gt200_reads": sum(r["unb_text_gt200"] for r in rows),
        "oversized_gt250_slices": sum(r["oversized_span_gt250"] for r in rows),
        "work_efficiently_reminders": sum(r["reminders"] for r in rows),
        "total_cmds": sum(r["total_cmds"] for r in rows),
        "unthrottled_cmds": sum(r["unthrottled_cmds"] for r in rows),
        "guard_denies": guard_denies,
        "guard_clamps": guard_clamps,
        "guard_retries": sum(r["guard_retries"] for r in rows),
        "est_guard_saved_tokens": est_guard_saved_tokens,
        "cache_hit_pct": cache_hit_pct,
        "est_billable_quota": est_billable_quota,
        "long_ctx_image_reads": long_ctx_images,
        "output_spills": output_spills,
        "stalls_gt60s": stalls_gt60s,
        "tool_output_chars": agg_tool_chars,
        "tool_output_share_pct": tool_share_pct,
        "top_sessions": sorted(coding, key=lambda x: x["first_edit_ctx"], reverse=True)[: args.top],
    }

    if args.as_agent:
        compact = {
            "since": summary["since"],
            "metrics": {
                "sessions": summary["total_sessions"],
                "coding": summary["coding_sessions"],
                "first_turn_ctx_median": summary["first_turn_ctx_median"],
                "first_edit_ctx_median": summary["first_edit_ctx_median"],
                "first_edit_ctx_p90": summary["first_edit_ctx_p90"],
                "unb200": summary["unbounded_gt200_reads"],
                "span250": summary["oversized_gt250_slices"],
                "unthrottled_cmds": summary["unthrottled_cmds"],
                "total_cmds": summary["total_cmds"],
                "guard_denies": summary["guard_denies"],
                "guard_clamps": summary["guard_clamps"],
                "guard_retries": summary["guard_retries"],
                "est_guard_saved_tokens": summary["est_guard_saved_tokens"],
                "cache_hit_pct": summary["cache_hit_pct"],
                "est_billable_quota": summary["est_billable_quota"],
                "long_ctx_image_reads": summary["long_ctx_image_reads"],
                "output_spills": summary["output_spills"],
                "stalls_gt60s": summary["stalls_gt60s"],
            },
            "trend": summary["trend"],
            "tool_output_share_pct": tool_share_pct,
            "top_sessions": [
                {
                    "date": r["date"],
                    "id": r["conv_id"],
                    "first_turn_k": round(r["first_turn_ctx"] / 1000, 1),
                    "first_edit_k": round(r["first_edit_ctx"] / 1000, 1),
                    "peak_k": round(r["peak_ctx"] / 1000, 1),
                    "unthrottled_cmds": r["unthrottled_cmds"],
                }
                for r in summary["top_sessions"][:5]
            ],
        }
        print(json.dumps(compact, ensure_ascii=False, separators=(",", ":")))
        return 0

    if args.as_json:
        print(json.dumps(summary, indent=2, ensure_ascii=False))
        return 0

    print(f"Since {args.since}: total={len(rows)}, coding={len(coding)}")
    if not rows:
        return 0
    print(f"  First-turn base ctx (StaticPrefix est): median={summary['first_turn_ctx_median']/1000:.1f}k")
    if coding:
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
    print(
        f"  Commands: {summary['total_cmds']} total, {summary['unthrottled_cmds']} unthrottled; "
        f"work_efficiently reminders: {summary['work_efficiently_reminders']}"
    )
    print(
        f"  context-guard hits: clamps={summary['guard_clamps']}, "
        f"denies={summary['guard_denies']}, same-file retries={summary['guard_retries']}, "
        f"est saved≈{summary['est_guard_saved_tokens']/1000:.1f}k tokens"
    )
    print(
        f"  Cache & Quota: cache_hit={summary['cache_hit_pct']}%, stalls(>60s)={summary['stalls_gt60s']}, "
        f"long_ctx_imgs={summary['long_ctx_image_reads']}, spills={summary['output_spills']}, "
        f"est_quota≈{summary['est_billable_quota']/1_000_000:.2f}M eq"
    )
    if summary["trend"]:
        t = summary["trend"]
        print(
            f"  Period trend (first-edit median): earlier({t['earlier_sessions']})="
            f"{t['earlier_first_edit_median']/1000:.1f}k -> recent({t['recent_sessions']})="
            f"{t['recent_first_edit_median']/1000:.1f}k ({t['delta_pct']:+.1f}%)"
        )
    if total_out_chars:
        share_str = ", ".join(
            f"{k}={tool_share_pct[k]}%"
            for k in sorted(tool_share_pct, key=lambda x: tool_share_pct[x], reverse=True)
            if agg_tool_chars[k] > 0
        )
        print(f"  Tool output share ({total_out_chars/1000:.1f}k chars): {share_str}")

    if coding:
        print(f"\nTop {args.top} coding sessions by first-edit ctx:")
        for r in summary["top_sessions"]:
            print(
                f"  {r['date']} {r['conv_id']} base={r['first_turn_ctx']/1000:.1f}k "
                f"ctx={r['first_edit_ctx']/1000:.1f}k peak={r['peak_ctx']/1000:.1f}k "
                f"reads={r['first_edit_reads']} parMax={r['max_par_reads']} "
                f"unthrotCmd={r['unthrottled_cmds']} unb200={r['unb_text_gt200']} span250={r['oversized_span_gt250']}"
            )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
