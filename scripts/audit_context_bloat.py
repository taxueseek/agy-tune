#!/usr/bin/env python3
"""Audit Antigravity CLI transcripts for context bloat (native C fast-path + Python fallback)."""
from __future__ import annotations
import argparse, glob, json, os, re, sys
from datetime import datetime, timedelta
from pathlib import Path

NATIVE_BIN = Path(__file__).resolve().parent.parent / "bin" / "context-guard"
BIN_EXTS = {".png",".jpg",".jpeg",".gif",".webp",".bmp",".ico",".svg",".pdf",".mp4",".mov",".mp3",".wav",".m4a",".zip",".tar",".gz",".7z",".db",".sqlite",".pb",".woff",".woff2"}
IMG_EXTS = {".png",".jpg",".jpeg",".webp",".gif",".bmp"}
TRACKED = ("read_file", "run_command", "edit_file", "write_file", "grep_search")

def resolve_since(raw: str) -> str:
    s = (raw or "2026-01-01").strip()
    low = s.lower()
    if low == "today": return datetime.now().strftime("%Y-%m-%d")
    if low == "yesterday": return (datetime.now() - timedelta(days=1)).strftime("%Y-%m-%d")
    m = re.fullmatch(r"(\d+)([dw])", low)
    if m:
        days = int(m.group(1)) * (7 if m.group(2) == "w" else 1)
        return (datetime.now() - timedelta(days=days)).strftime("%Y-%m-%d")
    return s

def _to_int(v) -> int | None:
    if isinstance(v, bool) or v is None: return None
    try: return int(v)
    except (TypeError, ValueError): return None

def analyze_transcript(fp: str, since: str | None = None) -> dict | None:
    parts = Path(fp).parts
    cid = parts[parts.index("brain") + 1][:8] if "brain" in parts else Path(fp).parent.name[:8]
    first_ts, ft_ctx, has_edit, fe_ctx, fe_reads, peak, max_par = "", 0, False, 0, 0, 0, 0
    unb = sp250 = rem = ucmd = tcmd = denies = clamps = retries = turns = imgs = spills = stalls = 0
    s_in = s_ca = s_out = 0
    prev_ts: datetime | None = None
    tchars = {k: 0 for k in (*TRACKED, "other")}
    pending: list[tuple[str, str]] = []
    denied_p: set[str] = set()
    try:
        fh = open(fp, encoding="utf-8", errors="replace")
    except OSError:
        return None
    with fh:
        for ln in fh:
            if not ln.strip(): continue
            try: obj = json.loads(ln)
            except ValueError: continue
            if not isinstance(obj, dict): continue
            if not first_ts and obj.get("created_at"):
                first_ts = str(obj["created_at"])
                if since and first_ts[:10] < since: return None
            t = obj.get("type")
            if t == "SYSTEM_MESSAGE":
                if "work efficiently" in str(obj.get("content") or "").lower(): rem += 1
            elif t == "PLANNER_RESPONSE":
                turns += 1
                it, ct, ot = obj.get("input_tokens") or 0, obj.get("cache_read_tokens") or 0, obj.get("output_tokens") or 0
                s_in += it; s_ca += ct; s_out += ot; ctx = it + ct
                if ctx > 0 and not ft_ctx: ft_ctx = ctx
                if ctx > peak: peak = ctx
                ts_s = obj.get("created_at")
                if isinstance(ts_s, str) and ts_s:
                    try:
                        dt = datetime.fromisoformat(ts_s.replace("Z", "+00:00"))
                        if prev_ts and (dt - prev_ts).total_seconds() > 60: stalls += 1
                        prev_ts = dt
                    except ValueError: pass
                treads, tedit, pending = 0, False, []
                for tc in obj.get("tool_calls") or []:
                    nm, ag = tc.get("name") or "", tc.get("args") or {}
                    p = str(ag.get("Path") or "").strip().strip('"') if nm in ("read_file", "edit_file", "write_file") else ""
                    pending.append((nm, p))
                    if nm in ("edit_file", "write_file"): tedit = True
                    elif nm == "read_file":
                        treads += 1
                        if not has_edit: fe_reads += 1
                        if p:
                            if ctx >= 120000 and os.path.splitext(p)[1].lower() in IMG_EXTS: imgs += 1
                            if p in denied_p: retries += 1
                        sl, el = _to_int(ag.get("StartLine")), _to_int(ag.get("EndLine"))
                        if sl is not None and el is not None:
                            if el - sl + 1 > 250: sp250 += 1
                        elif p and os.path.isfile(p) and os.path.splitext(p)[1].lower() not in BIN_EXTS:
                            try:
                                if sum(1 for _ in open(p, "rb")) > 200: unb += 1
                            except OSError: pass
                    elif nm == "run_command":
                        tcmd += 1
                        cmd = str(ag.get("CommandLine") or "")
                        if re.search(r"\b(rg|find|git\s+diff|ls)\b", cmd) and not re.search(r"(\|\s*(head|tail|wc)|-l\b|--count\b|--max-depth|-maxdepth)", cmd):
                            ucmd += 1
                denied_p.clear()
                max_par = max(max_par, treads)
                if tedit and not has_edit: has_edit, fe_ctx = True, ctx
            elif t == "GENERIC":
                tn, tp = pending.pop(0) if pending else ("other", "")
                c = str(obj.get("content") or "")
                tchars[tn if tn in TRACKED else "other"] += len(c)
                if "context-guard:" in c:
                    denies += 1
                    if tp: denied_p.add(tp)
                elif tn == "read_file" and "A pre-tool hook changed the arguments" in c: clamps += 1
                if "output was truncated due to being too long" in c or ".system_generated/steps/" in c: spills += 1
    if not first_ts: return None
    return {"conv_id": cid, "date": first_ts[:10], "first_turn_ctx": ft_ctx, "has_edit": has_edit, "first_edit_ctx": fe_ctx,
            "first_edit_reads": fe_reads, "peak_ctx": peak, "max_par_reads": max_par, "unb_text_gt200": unb,
            "oversized_span_gt250": sp250, "reminders": rem, "unthrottled_cmds": ucmd, "total_cmds": tcmd,
            "guard_denies": denies, "guard_clamps": clamps, "guard_retries": retries, "turns": turns,
            "input_tokens": s_in, "cache_read_tokens": s_ca, "output_tokens": s_out,
            "long_ctx_image_reads": imgs, "output_spills": spills, "stall_gt60s": stalls, "tool_output_chars": tchars}

def main() -> int:
    if NATIVE_BIN.is_file() and os.access(NATIVE_BIN, os.X_OK) and os.environ.get("AGY_FORCE_PYTHON") != "1":
        os.execv(str(NATIVE_BIN), [str(NATIVE_BIN), "audit", *sys.argv[1:]])
    ap = argparse.ArgumentParser(description="Audit Antigravity CLI transcripts.")
    ap.add_argument("--since", default="2026-01-01")
    ap.add_argument("--top", type=int, default=8)
    ap.add_argument("--json", action="store_true", dest="as_json")
    ap.add_argument("--agent", action="store_true", dest="as_agent")
    a = ap.parse_args()
    since = resolve_since(a.since)
    gh = Path(os.environ.get("AGY_HOME") or (Path.home() / ".gemini")).expanduser()
    rows = [r for fp in sorted(glob.glob(str(gh / "antigravity-cli/brain/*/.system_generated/logs/transcript.jsonl")))
            if (r := analyze_transcript(fp, since)) and r["date"] >= since]
    cod = [r for r in rows if r["has_edit"]]
    ctxs = sorted(r["first_edit_ctx"] for r in cod)
    ft = sorted(r["first_turn_ctx"] for r in rows if r["first_turn_ctx"] > 0)
    clm, den = sum(r["guard_clamps"] for r in rows), sum(r["guard_denies"] for r in rows)
    sin, sca, sout = sum(r["input_tokens"] for r in rows), sum(r["cache_read_tokens"] for r in rows), sum(r["output_tokens"] for r in rows)
    summary = {
        "since": since, "total_sessions": len(rows), "coding_sessions": len(cod),
        "first_turn_ctx_median": ft[len(ft)//2] if ft else 0,
        "first_edit_ctx_avg": int(sum(ctxs)/len(ctxs)) if ctxs else 0,
        "first_edit_ctx_median": ctxs[len(ctxs)//2] if ctxs else 0,
        "first_edit_ctx_p90": ctxs[min(len(ctxs)-1, int(len(ctxs)*0.9))] if ctxs else 0,
        "parallel_gt3_sessions": sum(1 for r in cod if r["max_par_reads"] > 3),
        "unbounded_gt200_reads": sum(r["unb_text_gt200"] for r in rows),
        "oversized_gt250_slices": sum(r["oversized_span_gt250"] for r in rows),
        "work_efficiently_reminders": sum(r["reminders"] for r in rows),
        "total_cmds": sum(r["total_cmds"] for r in rows), "unthrottled_cmds": sum(r["unthrottled_cmds"] for r in rows),
        "guard_denies": den, "guard_clamps": clm, "guard_retries": sum(r["guard_retries"] for r in rows),
        "est_guard_saved_tokens": (clm + den) * 2500,
        "cache_hit_pct": round(sca*100/(sin+sca), 1) if (sin+sca) else 0.0,
        "est_billable_quota": int(sin + 0.1*sca + 5.0*sout),
        "top_sessions": sorted(cod, key=lambda x: x["first_edit_ctx"], reverse=True)[:a.top],
    }
    if a.as_agent or a.as_json:
        print(json.dumps(summary, ensure_ascii=False, separators=(",", ":") if a.as_agent else None, indent=None if a.as_agent else 2))
    else:
        print(f"Since {since}: total={len(rows)}, coding={len(cod)}, first_edit_med={summary['first_edit_ctx_median']/1000:.1f}k, clamps={clm}, denies={den}")
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
