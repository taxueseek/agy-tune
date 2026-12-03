#!/usr/bin/env python3
"""Runtime control plane for agy-tune: status, pause, resume, and tuning ledger."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import sys
import tempfile
import time

PLUGIN_ROOT = Path(__file__).resolve().parent.parent
VALID_VERDICTS = ("keep", "reject", "baseline")
PLATEAU_WINDOW = 3


def _env_int(name: str, default: int, min_val: int = 0) -> int:
    raw = os.environ.get(name)
    if raw is None or not raw.strip():
        return default
    try:
        val = int(raw.strip())
    except ValueError:
        return default
    return val if val >= min_val else default


def state_dir(create: bool = False) -> Path:
    override = os.environ.get("AGY_CONTEXT_GUARD_DATA_DIR", "").strip()
    if override:
        base = Path(override).expanduser()
    else:
        plugin_data = os.environ.get("PLUGIN_DATA", "").strip()
        if plugin_data:
            base = Path(plugin_data).expanduser()
        else:
            agy_home = Path(os.environ.get("AGY_HOME") or (Path.home() / ".gemini")).expanduser()
            installed_data = agy_home / "antigravity-cli" / "plugin_data" / "agy-tune"
            if installed_data.is_dir() or installed_data.parent.is_dir():
                base = installed_data
            else:
                uid = os.getuid() if hasattr(os, "getuid") else 0
                base = Path(tempfile.gettempdir()) / f"agy-tune-data-{uid}"
    if create:
        base.mkdir(parents=True, exist_ok=True)
    return base


def read_recent_events(log_path: Path, limit: int = 10) -> tuple[dict[str, int], list[dict]]:
    counts = {"clamp": 0, "deny": 0, "dedup": 0}
    events: list[dict] = []
    if not log_path.is_file():
        return counts, events
    try:
        lines = log_path.read_text(encoding="utf-8", errors="replace").splitlines()
    except OSError:
        return counts, events
    for raw in lines:
        if not raw.strip():
            continue
        try:
            item = json.loads(raw)
        except ValueError:
            continue
        if not isinstance(item, dict):
            continue
        act = str(item.get("action") or "")
        if act in counts:
            counts[act] += 1
        events.append(item)
    return counts, events[-limit:] if limit > 0 else []


def cmd_pause(as_json: bool) -> int:
    sdir = state_dir(create=True)
    sentinel = sdir / "paused"
    sentinel.write_text(f"{int(time.time())}\n", encoding="utf-8")
    out = {"status": "paused", "sentinel": str(sentinel)}
    if as_json:
        print(json.dumps(out, ensure_ascii=False))
    else:
        print(f"agy-tune: context-guard paused ({sentinel}). Run 'resume' to re-enable.")
    return 0


def cmd_resume(as_json: bool) -> int:
    sdir = state_dir(create=False)
    sentinel = sdir / "paused"
    existed = sentinel.exists()
    if existed:
        sentinel.unlink(missing_ok=True)
    out = {"status": "active", "was_paused": existed, "sentinel": str(sentinel)}
    if as_json:
        print(json.dumps(out, ensure_ascii=False))
    else:
        msg = "resumed" if existed else "already active"
        print(f"agy-tune: context-guard {msg}.")
    return 0


def cmd_status(tail: int, as_json: bool, as_agent: bool) -> int:
    sdir = state_dir(create=False)
    sentinel = sdir / "paused"
    paused = sentinel.exists()
    native_bin = PLUGIN_ROOT / "bin" / "context-guard"
    native_ready = native_bin.is_file() and os.access(native_bin, os.X_OK)
    log_path = sdir / "events.jsonl"
    counts, recent = read_recent_events(log_path, limit=tail)

    data = {
        "state": "paused" if paused else "active",
        "paused": paused,
        "runtime": "native-c" if native_ready else "python-fallback",
        "native_binary": str(native_bin) if native_ready else None,
        "state_dir": str(sdir),
        "config": {
            "mode": os.environ.get("AGY_CONTEXT_GUARD_MODE", "clamp").strip().lower() or "clamp",
            "max_lines": _env_int("AGY_CONTEXT_GUARD_MAX_LINES", 250, min_val=1),
            "max_bytes": _env_int("AGY_CONTEXT_GUARD_MAX_BYTES", 32768, min_val=1),
            "dedup_sec": _env_int("AGY_CONTEXT_GUARD_DEDUP_SEC", 60, min_val=0),
            "image_kb": _env_int("AGY_CONTEXT_GUARD_IMAGE_KB", 400, min_val=0),
            "outline": os.environ.get("AGY_CONTEXT_GUARD_OUTLINE", "0").strip().lower() in {"1", "true", "yes", "on"},
        },
        "event_counts": counts,
        "recent_events": recent,
    }

    if as_agent:
        compact = {
            "state": data["state"],
            "runtime": data["runtime"],
            "mode": data["config"]["mode"],
            "counts": counts,
            "recent": [
                {"action": e.get("action"), "file": e.get("file"), "range": f"{e.get('start')}-{e.get('end')}"}
                for e in recent[-5:]
            ],
        }
        print(json.dumps(compact, ensure_ascii=False, separators=(",", ":")))
        return 0

    if as_json:
        print(json.dumps(data, indent=2, ensure_ascii=False))
        return 0

    print(f"AGY Tune Guard Status: {data['state']} ({data['runtime']}, mode={data['config']['mode']})")
    print(f"  State dir : {sdir}")
    print(
        f"  Limits    : max_lines={data['config']['max_lines']}, "
        f"max_bytes={data['config']['max_bytes']}, dedup_sec={data['config']['dedup_sec']}"
    )
    print(f"  Events    : clamp={counts['clamp']}, deny={counts['deny']}, dedup={counts['dedup']}")
    if recent:
        print(f"  Recent ({len(recent)}):")
        for ev in recent:
            ts = time.strftime("%H:%M:%S", time.localtime(ev.get("ts", 0)))
            print(f"    [{ts}] {ev.get('action')} {ev.get('file')} ({ev.get('start')}-{ev.get('end')})")
    else:
        print("  Recent    : none recorded yet (allow fast-path writes zero logs)")
    return 0


def ledger_path(create: bool = False) -> Path:
    override = os.environ.get("AGY_TUNE_LEDGER_FILE", "").strip()
    if override:
        path = Path(override).expanduser()
        if create:
            path.parent.mkdir(parents=True, exist_ok=True)
        return path
    return state_dir(create=create) / "tuning-ledger.jsonl"


def read_ledger(path: Path) -> list[dict]:
    if not path.is_file():
        return []
    entries: list[dict] = []
    for raw in path.read_text(encoding="utf-8", errors="replace").splitlines():
        if not raw.strip():
            continue
        try:
            item = json.loads(raw)
        except ValueError:
            continue
        if isinstance(item, dict):
            entries.append(item)
    return entries


def append_ledger_entry(
    lever: str,
    verdict: str,
    reason: str,
    metrics: dict[str, object] | None = None,
    delta_tokens: int | None = None,
    delta_ms: float | None = None,
    source: str = "manual",
) -> tuple[Path, dict]:
    if verdict not in VALID_VERDICTS:
        raise ValueError(f"Invalid verdict '{verdict}'. Must be one of: {', '.join(VALID_VERDICTS)}")
    lever_clean = lever.strip()
    reason_clean = reason.strip()
    if not lever_clean:
        raise ValueError("Lever name must not be empty.")
    if not reason_clean:
        raise ValueError("Reason must not be empty.")

    entry: dict[str, object] = {
        "ts": int(time.time()),
        "iso": time.strftime("%Y-%m-%dT%H:%M:%S%z", time.localtime()),
        "lever": lever_clean,
        "verdict": verdict,
        "reason": reason_clean,
        "source": source,
    }
    if delta_tokens is not None:
        entry["delta_tokens"] = delta_tokens
    if delta_ms is not None:
        entry["delta_ms"] = round(delta_ms, 3)
    if metrics:
        entry["metrics"] = metrics

    path = ledger_path(create=True)
    with path.open("a", encoding="utf-8") as fh:
        fh.write(json.dumps(entry, ensure_ascii=False, separators=(",", ":")) + "\n")
    return path, entry


def detect_plateau(entries: list[dict], window: int = PLATEAU_WINDOW) -> dict:
    experiments = [e for e in entries if e.get("verdict") in ("keep", "reject")]
    recent = experiments[-window:] if window > 0 else []
    consecutive_rejects = 0
    for item in reversed(experiments):
        if item.get("verdict") == "reject":
            consecutive_rejects += 1
        else:
            break
    plateau = len(recent) >= window and all(e.get("verdict") == "reject" for e in recent)
    return {
        "plateau": plateau,
        "window": window,
        "consecutive_rejects": consecutive_rejects,
        "total_experiments": len(experiments),
        "kept": sum(1 for e in experiments if e.get("verdict") == "keep"),
        "rejected": sum(1 for e in experiments if e.get("verdict") == "reject"),
    }


def _parse_kv_metrics(items: list[str] | None) -> dict[str, object]:
    out: dict[str, object] = {}
    for raw in items or []:
        if "=" not in raw:
            raise ValueError(f"Invalid --metric '{raw}': expected key=value")
        k, v = raw.split("=", 1)
        k = k.strip()
        v = v.strip()
        if not k:
            raise ValueError(f"Invalid --metric '{raw}': empty key")
        try:
            out[k] = int(v)
        except ValueError:
            try:
                out[k] = float(v)
            except ValueError:
                out[k] = v
    return out


def cmd_ledger_add(args: argparse.Namespace) -> int:
    try:
        metrics = _parse_kv_metrics(args.metric)
        path, entry = append_ledger_entry(
            lever=args.lever,
            verdict=args.verdict,
            reason=args.reason,
            metrics=metrics,
            delta_tokens=args.delta_tokens,
            delta_ms=args.delta_ms,
            source=args.source,
        )
    except ValueError as exc:
        sys.stderr.write(f"agy-tune ledger: {exc}\n")
        return 2
    if args.as_json:
        print(json.dumps({"path": str(path), "entry": entry}, ensure_ascii=False))
    else:
        print(f"agy-tune ledger: recorded [{entry['verdict']}] {entry['lever']} -> {path}")
    return 0


def cmd_ledger_show(tail: int, as_json: bool, as_agent: bool) -> int:
    path = ledger_path(create=False)
    entries = read_ledger(path)
    summary = detect_plateau(entries)
    shown = entries[-tail:] if tail > 0 else entries

    if as_agent:
        compact = {
            "path": str(path),
            "summary": summary,
            "recent": [
                {
                    "lever": e.get("lever"),
                    "verdict": e.get("verdict"),
                    "delta_tokens": e.get("delta_tokens"),
                    "delta_ms": e.get("delta_ms"),
                    "reason": e.get("reason"),
                }
                for e in shown[-5:]
            ],
        }
        print(json.dumps(compact, ensure_ascii=False, separators=(",", ":")))
        return 0

    if as_json:
        print(json.dumps({"path": str(path), "summary": summary, "entries": shown}, indent=2, ensure_ascii=False))
        return 0

    print(f"AGY Tune Experiment Ledger ({path})")
    print(
        f"  Experiments: {summary['total_experiments']} total "
        f"(keep={summary['kept']}, reject={summary['rejected']}, "
        f"consecutive_rejects={summary['consecutive_rejects']})"
    )
    if summary["plateau"]:
        print("  [PLATEAU] Last 3 levers were rejected; stop micro-tuning and pick a structural lever.")
    if not shown:
        print("  Entries    : none recorded yet")
        return 0
    for e in shown:
        ts = str(e.get("iso") or "")[:19].replace("T", " ")
        deltas = []
        if e.get("delta_tokens") is not None:
            deltas.append(f"{e['delta_tokens']:+d} tok")
        if e.get("delta_ms") is not None:
            deltas.append(f"{float(e['delta_ms']):+.2f} ms")
        dtag = f" [{' | '.join(deltas)}]" if deltas else ""
        print(f"  [{ts}] {str(e.get('verdict', '')).upper():8s} {e.get('lever')}{dtag} — {e.get('reason')}")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="Control and inspect agy-tune context-guard.")
    sub = parser.add_subparsers(dest="command", required=True)

    p_status = sub.add_parser("status", help="Show guard runtime mode, pause state, and recent events")
    p_status.add_argument("--tail", type=int, default=10, help="Number of recent events to display")
    p_status.add_argument("--json", action="store_true", dest="as_json", help="Emit JSON output")
    p_status.add_argument("--agent", action="store_true", dest="as_agent", help="Emit compact JSON for agents")

    p_pause = sub.add_parser("pause", help="Temporarily pause context-guard without restarting")
    p_pause.add_argument("--json", action="store_true", dest="as_json", help="Emit JSON output")

    p_resume = sub.add_parser("resume", help="Resume context-guard")
    p_resume.add_argument("--json", action="store_true", dest="as_json", help="Emit JSON output")

    p_ledger = sub.add_parser("ledger", help="Record or inspect tuning experiments and negative results")
    ledger_sub = p_ledger.add_subparsers(dest="ledger_cmd", required=True)

    p_ladd = ledger_sub.add_parser("add", help="Append a tuning experiment result (keep, reject, baseline)")
    p_ladd.add_argument("--lever", required=True, help="Short name of the single lever changed")
    p_ladd.add_argument("--verdict", required=True, choices=VALID_VERDICTS, help="Experiment outcome")
    p_ladd.add_argument("--reason", required=True, help="Evidence-backed reason for keeping or rejecting")
    p_ladd.add_argument("--delta-tokens", type=int, default=None, help="Measured token delta (negative = saved)")
    p_ladd.add_argument("--delta-ms", type=float, default=None, help="Measured latency delta in ms (negative = faster)")
    p_ladd.add_argument("--metric", action="append", help="Extra metric as key=value (repeatable)")
    p_ladd.add_argument("--source", default="manual", help="Origin of record (manual, bench, doctor)")
    p_ladd.add_argument("--json", action="store_true", dest="as_json", help="Emit JSON output")

    p_lshow = ledger_sub.add_parser("show", help="Show recent experiments and plateau detection")
    p_lshow.add_argument("--tail", type=int, default=20, help="Number of recent entries to show")
    p_lshow.add_argument("--json", action="store_true", dest="as_json", help="Emit JSON output")
    p_lshow.add_argument("--agent", action="store_true", dest="as_agent", help="Emit compact JSON for agents")

    args = parser.parse_args()
    if args.command == "pause":
        return cmd_pause(args.as_json)
    if args.command == "resume":
        return cmd_resume(args.as_json)
    if args.command == "ledger":
        if args.ledger_cmd == "add":
            return cmd_ledger_add(args)
        return cmd_ledger_show(args.tail, args.as_json, args.as_agent)
    return cmd_status(args.tail, args.as_json, args.as_agent)


if __name__ == "__main__":
    raise SystemExit(main())
