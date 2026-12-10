#!/usr/bin/env python3
"""Runtime control plane for agy-tune: status, pause, resume, and tuning ledger."""
from __future__ import annotations
import argparse, json, os, sys, tempfile, time
from pathlib import Path

PLUGIN_ROOT = Path(__file__).resolve().parent.parent
NATIVE_BIN = PLUGIN_ROOT / "bin" / "context-guard"
VALID_VERDICTS = ("keep", "reject", "baseline")
PLATEAU_WINDOW = 3

def state_dir(create: bool = False) -> Path:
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

def ledger_path(create: bool = False) -> Path:
    ov = os.environ.get("AGY_TUNE_LEDGER_FILE", "").strip()
    if ov:
        p = Path(ov).expanduser()
        if create: p.parent.mkdir(parents=True, exist_ok=True)
        return p
    return state_dir(create) / "tuning-ledger.jsonl"

def read_ledger(path: Path) -> list[dict]:
    if not path.is_file(): return []
    out = []
    for ln in path.read_text(encoding="utf-8", errors="replace").splitlines():
        if ln.strip():
            try:
                d = json.loads(ln)
                if isinstance(d, dict): out.append(d)
            except ValueError: pass
    return out

def append_ledger_entry(lever: str, verdict: str, reason: str, metrics: dict | None = None,
                        delta_tokens: int | None = None, delta_ms: float | None = None, source: str = "manual") -> tuple[Path, dict]:
    if verdict not in VALID_VERDICTS: raise ValueError(f"Invalid verdict '{verdict}'")
    lv, rsn = lever.strip(), reason.strip()
    if not lv or not rsn: raise ValueError("Lever and reason must not be empty.")
    ent: dict[str, object] = {"ts": int(time.time()), "iso": time.strftime("%Y-%m-%dT%H:%M:%S%z", time.localtime()), "lever": lv, "verdict": verdict, "reason": rsn, "source": source}
    if delta_tokens is not None: ent["delta_tokens"] = delta_tokens
    if delta_ms is not None: ent["delta_ms"] = round(delta_ms, 3)
    if metrics: ent["metrics"] = metrics
    p = ledger_path(True)
    with p.open("a", encoding="utf-8") as fh:
        fh.write(json.dumps(ent, ensure_ascii=False, separators=(",", ":")) + "\n")
    return p, ent

def detect_plateau(entries: list[dict], window: int = PLATEAU_WINDOW) -> dict:
    exps = [e for e in entries if e.get("verdict") in ("keep", "reject")]
    crej = 0
    for e in reversed(exps):
        if e.get("verdict") == "reject": crej += 1
        else: break
    rec = exps[-window:] if window > 0 else []
    return {"plateau": len(rec) >= window and all(e.get("verdict") == "reject" for e in rec),
            "window": window, "consecutive_rejects": crej, "total_experiments": len(exps),
            "kept": sum(1 for e in exps if e.get("verdict") == "keep"),
            "rejected": sum(1 for e in exps if e.get("verdict") == "reject")}

def _parse_kv(items: list[str] | None) -> dict[str, object]:
    out: dict[str, object] = {}
    for raw in items or []:
        if "=" not in raw: raise ValueError(f"Invalid --metric '{raw}'")
        k, v = (x.strip() for x in raw.split("=", 1))
        if not k: raise ValueError(f"Empty key in '{raw}'")
        try: out[k] = int(v)
        except ValueError:
            try: out[k] = float(v)
            except ValueError: out[k] = v
    return out

def _py_status_pause_resume(cmd: str, tail: int, aj: bool, aa: bool) -> int:
    sd = state_dir(cmd == "pause")
    sent = sd / "paused"
    if cmd == "pause":
        sent.write_text(f"{int(time.time())}\n", encoding="utf-8")
        print(json.dumps({"status": "paused", "sentinel": str(sent)}) if aj else f"agy-tune: context-guard paused ({sent}).")
        return 0
    if cmd == "resume":
        ex = sent.exists()
        if ex: sent.unlink(missing_ok=True)
        print(json.dumps({"status": "active", "was_paused": ex, "sentinel": str(sent)}) if aj else f"agy-tune: context-guard {'resumed' if ex else 'already active'}.")
        return 0
    counts, evs = {"clamp": 0, "deny": 0, "dedup": 0, "cmd_deny": 0, "cmd_ask": 0, "compact": 0, "post_compact": 0}, []
    lp = sd / "events.jsonl"
    if lp.is_file():
        for ln in lp.read_text(encoding="utf-8", errors="replace").splitlines():
            try:
                it = json.loads(ln)
                if it.get("action") in counts: counts[it["action"]] += 1; evs.append(it)
            except ValueError: pass
    def _eint(k: str, d: int, mn: int = 0) -> int:
        try: return max(mn, int(os.environ.get(k, "")))
        except ValueError: return d
    def _etruthy(k: str) -> bool:
        return os.environ.get(k, "").strip().lower() in {"1", "true", "yes", "on"}
    mode = os.environ.get("AGY_CONTEXT_GUARD_MODE") or "clamp"
    cfg = {
        "mode": mode,
        "max_lines": _eint("AGY_CONTEXT_GUARD_MAX_LINES", 250, 1),
        "max_bytes": _eint("AGY_CONTEXT_GUARD_MAX_BYTES", 32768, 1),
        "dedup_sec": _eint("AGY_CONTEXT_GUARD_DEDUP_SEC", 60, 0),
        "image_kb": _eint("AGY_CONTEXT_GUARD_IMAGE_KB", 400, 0),
        "cmd_guard": not _etruthy("AGY_CMD_GUARD_DISABLE"),
        "auto_compact": _etruthy("AGY_AUTO_COMPACT"),
        "post_compact": not _etruthy("AGY_POST_COMPACT_DISABLE"),
    }
    rec = evs[-tail:] if tail > 0 else []
    st = "paused" if sent.exists() else "active"
    if aa:
        ag_rec = [{"action": r.get("action", ""), "file": r.get("file", ""), "range": f"{r.get('start', 0)}-{r.get('end', 0)}"} for r in rec[-5:]]
        print(json.dumps({"state": st, "runtime": "python-fallback", "mode": mode, "counts": counts, "recent": ag_rec}, separators=(",", ":")))
    elif aj:
        print(json.dumps({"state": st, "paused": sent.exists(), "runtime": "python-fallback", "state_dir": str(sd), "config": cfg, "event_counts": counts, "recent_events": rec}, indent=2))
    else:
        print(
            f"AGY Tune Guard Status: {st} (python-fallback, mode={mode})\n"
            f"  State dir : {sd}\n"
            f"  Limits    : max_lines={cfg['max_lines']}, max_bytes={cfg['max_bytes']}, dedup_sec={cfg['dedup_sec']}\n"
            f"  Events    : clamp={counts['clamp']}, deny={counts['deny']}, dedup={counts['dedup']}, cmd_deny={counts['cmd_deny']}, cmd_ask={counts['cmd_ask']}, compact={counts['compact']}, post_compact={counts['post_compact']}"
        )
        if rec:
            print(f"  Recent ({len(rec)}):")
            for r in rec:
                ts_s = time.strftime("%H:%M:%S", time.localtime(int(r.get("ts") or 0)))
                print(f"    [{ts_s}] {r.get('action', '')} {r.get('file', '')} ({r.get('start', 0)}-{r.get('end', 0)})")
        else:
            print("  Recent    : none recorded yet (allow fast-path writes zero logs)")
    return 0

def main() -> int:
    if len(sys.argv) >= 2 and sys.argv[1] in ("status", "pause", "resume") and NATIVE_BIN.is_file() and os.access(NATIVE_BIN, os.X_OK) and os.environ.get("AGY_FORCE_PYTHON") != "1":
        os.execv(str(NATIVE_BIN), [str(NATIVE_BIN), *sys.argv[1:]])
    ap = argparse.ArgumentParser(description="Control and inspect agy-tune.")
    sub = ap.add_subparsers(dest="command", required=True)
    ps = sub.add_parser("status"); ps.add_argument("--tail", type=int, default=10); ps.add_argument("--json", action="store_true", dest="aj"); ps.add_argument("--agent", action="store_true", dest="aa")
    for c in ("pause", "resume"):
        pc = sub.add_parser(c); pc.add_argument("--json", action="store_true", dest="aj")
    pl = sub.add_parser("ledger"); ls = pl.add_subparsers(dest="lcmd", required=True)
    pa = ls.add_parser("add"); pa.add_argument("--lever", required=True); pa.add_argument("--verdict", required=True, choices=VALID_VERDICTS); pa.add_argument("--reason", required=True)
    pa.add_argument("--delta-tokens", type=int); pa.add_argument("--delta-ms", type=float); pa.add_argument("--metric", action="append"); pa.add_argument("--source", default="manual"); pa.add_argument("--json", action="store_true", dest="aj")
    psh = ls.add_parser("show"); psh.add_argument("--tail", type=int, default=20); psh.add_argument("--json", action="store_true", dest="aj"); psh.add_argument("--agent", action="store_true", dest="aa")
    a = ap.parse_args()
    if a.command in ("status", "pause", "resume"):
        return _py_status_pause_resume(a.command, getattr(a, "tail", 10), a.aj, getattr(a, "aa", False))
    if a.lcmd == "add":
        try:
            p, ent = append_ledger_entry(a.lever, a.verdict, a.reason, _parse_kv(a.metric), a.delta_tokens, a.delta_ms, a.source)
        except ValueError as ex:
            sys.stderr.write(f"agy-tune ledger: {ex}\n"); return 2
        print(json.dumps({"path": str(p), "entry": ent}, ensure_ascii=False) if a.aj else f"agy-tune ledger: recorded [{ent['verdict']}] {ent['lever']} -> {p}")
        return 0
    p = ledger_path(False); ents = read_ledger(p); summ = detect_plateau(ents); shown = ents[-a.tail:] if a.tail > 0 else ents
    if a.aa:
        print(json.dumps({"path": str(p), "summary": summ, "recent": shown[-5:]}, ensure_ascii=False, separators=(",", ":")))
    elif a.aj:
        print(json.dumps({"path": str(p), "summary": summ, "entries": shown}, indent=2, ensure_ascii=False))
    else:
        print(f"AGY Tune Experiment Ledger ({p})\n  Experiments: {summ['total_experiments']} (keep={summ['kept']}, reject={summ['rejected']}, consecutive_rejects={summ['consecutive_rejects']})")
        if summ["plateau"]: print("  [PLATEAU] Last 3 levers rejected; pick a structural lever.")
        for e in shown: print(f"  [{str(e.get('iso',''))[:19]}] {str(e.get('verdict','')).upper():8s} {e.get('lever')} — {e.get('reason')}")
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
