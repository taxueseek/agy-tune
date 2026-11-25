#!/usr/bin/env python3
"""Runtime control plane for agy-tune: status, pause, and resume."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import tempfile
import time

PLUGIN_ROOT = Path(__file__).resolve().parent.parent


def state_dir(create: bool = False) -> Path:
    override = os.environ.get("AGY_CONTEXT_GUARD_DATA_DIR", "").strip()
    if override:
        base = Path(override).expanduser()
    else:
        plugin_data = os.environ.get("PLUGIN_DATA", "").strip()
        if plugin_data:
            base = Path(plugin_data).expanduser()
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
            "mode": os.environ.get("AGY_CONTEXT_GUARD_MODE", "clamp").strip().lower(),
            "max_lines": int(os.environ.get("AGY_CONTEXT_GUARD_MAX_LINES", "250")),
            "max_bytes": int(os.environ.get("AGY_CONTEXT_GUARD_MAX_BYTES", "32768")),
            "dedup_sec": int(os.environ.get("AGY_CONTEXT_GUARD_DEDUP_SEC", "60")),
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

    args = parser.parse_args()
    if args.command == "pause":
        return cmd_pause(args.as_json)
    if args.command == "resume":
        return cmd_resume(args.as_json)
    return cmd_status(args.tail, args.as_json, args.as_agent)


if __name__ == "__main__":
    raise SystemExit(main())
