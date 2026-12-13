#!/usr/bin/env python3
"""On-demand SSD health & AI Agent write-amplification auditor for agy-tune.

Zero background overhead, zero prompt-cache/context impact.
Checks:
  1. SSD SMART wear & TBW (via smartctl when available)
  2. Running AI agent process physical/logical disk writes (macOS libproc / Linux /proc)
  3. Antigravity task-*.log sizes & active write-amplification risk
  4. Codex logs_2.sqlite cumulative sqlite_sequence churn (read-only)
  5. Optional safe cleanup of stale oversized task-*.log files (dry-run by default)
"""
from __future__ import annotations

import argparse
import ctypes
import json
import os
import platform
import re
import shutil
import sqlite3
import subprocess
import sys
import time
from pathlib import Path
from typing import Any

AGENT_KEYWORDS = (
    "agy",
    "antigravity",
    "claude",
    "codex",
    "grok",
    "kimi",
    "opencode",
    "dimagent",
    "doubaowork",
    "mimo",
)

MB = 1024 * 1024


def read_smart(device: str = "disk0") -> dict[str, Any]:
    """Read NVMe/SSD SMART counters via smartctl if installed."""
    smartctl = shutil.which("smartctl")
    if not smartctl:
        return {"available": False, "reason": "smartctl not found"}
    proc = subprocess.run(
        [smartctl, "-a", device],
        capture_output=True,
        text=True,
        timeout=10,
    )
    out = proc.stdout or ""
    if not out.strip():
        return {"available": False, "reason": (proc.stderr or "empty smartctl output").strip()}

    def _match(pat: str) -> str | None:
        m = re.search(pat, out, re.I)
        return m.group(1).strip() if m else None

    pct_raw = _match(r"Percentage Used:\s*([0-9]+)%")
    hours_raw = _match(r"Power On Hours:\s*([0-9,]+)")
    err_raw = _match(r"Media and Data Integrity Errors:\s*([0-9,]+)")
    tb_raw = _match(r"Data Units Written:.*\[([^\]]+)\]")
    model = _match(r"Model Number:\s*(.+)")

    return {
        "available": True,
        "device": device,
        "model": model,
        "percentage_used": int(pct_raw) if pct_raw is not None else None,
        "data_written_human": tb_raw,
        "power_on_hours": int(hours_raw.replace(",", "")) if hours_raw else None,
        "integrity_errors": int(err_raw.replace(",", "")) if err_raw else None,
    }


def _read_macos_rusage(pid: int) -> tuple[int, int, int] | None:
    """Return (phys_write_bytes, logical_write_bytes, read_bytes) via proc_pid_rusage."""
    class _RUsageV4(ctypes.Structure):
        _fields_ = [
            ("ri_uuid", ctypes.c_uint8 * 16),
            ("ri_user_time", ctypes.c_uint64),
            ("ri_system_time", ctypes.c_uint64),
            ("ri_pkg_idle_wkups", ctypes.c_uint64),
            ("ri_interrupt_wkups", ctypes.c_uint64),
            ("ri_pageins", ctypes.c_uint64),
            ("ri_wired_size", ctypes.c_uint64),
            ("ri_resident_size", ctypes.c_uint64),
            ("ri_phys_footprint", ctypes.c_uint64),
            ("ri_proc_start_abstime", ctypes.c_uint64),
            ("ri_proc_exit_abstime", ctypes.c_uint64),
            ("ri_child_user_time", ctypes.c_uint64),
            ("ri_child_system_time", ctypes.c_uint64),
            ("ri_child_pkg_idle_wkups", ctypes.c_uint64),
            ("ri_child_interrupt_wkups", ctypes.c_uint64),
            ("ri_child_pageins", ctypes.c_uint64),
            ("ri_child_elapsed_abstime", ctypes.c_uint64),
            ("ri_diskio_bytesread", ctypes.c_uint64),
            ("ri_diskio_byteswritten", ctypes.c_uint64),
            ("ri_cpu_time_qos_default", ctypes.c_uint64),
            ("ri_cpu_time_qos_maintenance", ctypes.c_uint64),
            ("ri_cpu_time_qos_background", ctypes.c_uint64),
            ("ri_cpu_time_qos_utility", ctypes.c_uint64),
            ("ri_cpu_time_qos_legacy", ctypes.c_uint64),
            ("ri_cpu_time_qos_user_initiated", ctypes.c_uint64),
            ("ri_cpu_time_qos_user_interactive", ctypes.c_uint64),
            ("ri_billed_system_time", ctypes.c_uint64),
            ("ri_serviced_system_time", ctypes.c_uint64),
            ("ri_logical_writes", ctypes.c_uint64),
            ("ri_lifetime_max_phys_footprint", ctypes.c_uint64),
            ("ri_instructions", ctypes.c_uint64),
            ("ri_cycles", ctypes.c_uint64),
            ("ri_billed_energy", ctypes.c_uint64),
            ("ri_serviced_energy", ctypes.c_uint64),
            ("ri_interval_max_phys_footprint", ctypes.c_uint64),
            ("ri_runnable_time", ctypes.c_uint64),
        ]

    lib = ctypes.CDLL("/usr/lib/libSystem.B.dylib")
    ru = _RUsageV4()
    if lib.proc_pid_rusage(pid, 4, ctypes.byref(ru)) != 0:
        return None
    return int(ru.ri_diskio_byteswritten), int(ru.ri_logical_writes), int(ru.ri_diskio_bytesread)


def _read_linux_proc_io(pid: int) -> tuple[int, int, int] | None:
    io_path = Path(f"/proc/{pid}/io")
    if not io_path.is_file():
        return None
    kv: dict[str, int] = {}
    for line in io_path.read_text(encoding="utf-8", errors="replace").splitlines():
        if ":" in line:
            k, v = line.split(":", 1)
            if v.strip().isdigit():
                kv[k.strip()] = int(v.strip())
    return kv.get("write_bytes", 0), kv.get("wchar", 0), kv.get("read_bytes", 0)


def scan_agent_processes() -> list[dict[str, Any]]:
    """Collect physical/logical disk write stats for running AI agent processes."""
    sys_name = platform.system()
    if sys_name not in ("Darwin", "Linux"):
        return []
    proc = subprocess.run(
        ["ps", "-eo", "pid,etime,comm,args"],
        capture_output=True,
        text=True,
        timeout=5,
    )
    results: list[dict[str, Any]] = []
    my_pid = os.getpid()
    for line in (proc.stdout or "").splitlines()[1:]:
        parts = line.strip().split(None, 3)
        if len(parts) < 3:
            continue
        if not parts[0].isdigit():
            continue
        pid = int(parts[0])
        if pid == my_pid:
            continue
        etime = parts[1]
        comm = parts[2]
        cmd = parts[3] if len(parts) > 3 else comm
        low = f"{comm} {cmd}".lower()
        if "ssd_audit.py" in low:
            continue
        if not any(k in low for k in AGENT_KEYWORDS):
            continue
        io = _read_macos_rusage(pid) if sys_name == "Darwin" else _read_linux_proc_io(pid)
        if io is None:
            continue
        phys_w, log_w, rd = io
        results.append({
            "pid": pid,
            "elapsed": etime,
            "phys_write_mb": round(phys_w / MB, 2),
            "logical_write_mb": round(log_w / MB, 2),
            "read_mb": round(rd / MB, 2),
            "cmd": cmd[:80],
        })
    results.sort(key=lambda r: r["phys_write_mb"], reverse=True)
    return results


def scan_agy_task_logs(
    gemini_dir: Path,
    min_mb: float = 10.0,
    active_window_sec: int = 3600,
    now_ts: float | None = None,
) -> dict[str, Any]:
    """Scan Antigravity task-*.log files for oversized or actively growing logs."""
    now = time.time() if now_ts is None else now_ts
    min_bytes = int(min_mb * MB)
    total_count = 0
    total_bytes = 0
    max_bytes = 0
    max_path: str | None = None
    large_logs: list[dict[str, Any]] = []
    active_large_logs: list[dict[str, Any]] = []

    roots = [
        gemini_dir / "antigravity-cli" / "brain",
        gemini_dir / "antigravity" / "brain",
    ]
    for brain_root in roots:
        if not brain_root.is_dir():
            continue
        for conv in brain_root.iterdir():
            tdir = conv / ".system_generated" / "tasks"
            if not tdir.is_dir():
                continue
            for entry in tdir.iterdir():
                if not (entry.name.startswith("task-") and entry.name.endswith(".log")):
                    continue
                if not entry.is_file():
                    continue
                st = entry.stat()
                sz = st.st_size
                total_count += 1
                total_bytes += sz
                if sz > max_bytes:
                    max_bytes = sz
                    max_path = str(entry)
                if sz >= min_bytes:
                    age_sec = max(0.0, now - st.st_mtime)
                    item = {
                        "path": str(entry),
                        "size_mb": round(sz / MB, 2),
                        "size_bytes": sz,
                        "mtime": int(st.st_mtime),
                        "age_hours": round(age_sec / 3600.0, 2),
                        "active": age_sec <= active_window_sec,
                    }
                    large_logs.append(item)
                    if item["active"]:
                        active_large_logs.append(item)

    large_logs.sort(key=lambda x: x["size_bytes"], reverse=True)
    active_large_logs.sort(key=lambda x: x["size_bytes"], reverse=True)
    return {
        "count": total_count,
        "total_mb": round(total_bytes / MB, 2),
        "max_mb": round(max_bytes / MB, 2),
        "max_bytes": max_bytes,
        "max_path": max_path,
        "large_threshold_mb": min_mb,
        "large_logs": large_logs,
        "active_large_logs": active_large_logs,
    }


def audit_codex_sqlite(codex_dir: Path) -> dict[str, Any]:
    """Read-only inspection of ~/.codex/logs_2.sqlite cumulative churn."""
    db_path = codex_dir / "logs_2.sqlite"
    if not db_path.is_file():
        return {"present": False}
    size_bytes = db_path.stat().st_size
    uri = f"file:{db_path}?mode=ro"
    con = sqlite3.connect(uri, uri=True, timeout=2.0)
    try:
        cur = con.cursor()
        tables = {r[0] for r in cur.execute("SELECT name FROM sqlite_master WHERE type='table'").fetchall()}
        row_count = None
        seq = None
        if "logs" in tables:
            row_count = cur.execute("SELECT COUNT(*) FROM logs").fetchone()[0]
        if "sqlite_sequence" in tables:
            r = cur.execute("SELECT seq FROM sqlite_sequence WHERE name='logs'").fetchone()
            seq = int(r[0]) if r else 0
    finally:
        con.close()
    risk = "OK"
    if seq is not None and seq >= 100_000_000:
        risk = "HIGH"
    elif seq is not None and seq >= 10_000_000:
        risk = "MEDIUM"
    return {
        "present": True,
        "path": str(db_path),
        "size_mb": round(size_bytes / MB, 2),
        "row_count": row_count,
        "cumulative_seq": seq,
        "risk": risk,
    }


def clean_stale_task_logs(
    gemini_dir: Path,
    days: float = 7.0,
    min_mb: float = 10.0,
    apply: bool = False,
    now_ts: float | None = None,
) -> dict[str, Any]:
    """Safely find (and optionally remove) stale oversized task-*.log files."""
    now = time.time() if now_ts is None else now_ts
    min_age_sec = days * 86400.0
    scan = scan_agy_task_logs(gemini_dir, min_mb=min_mb, now_ts=now)
    candidates = [
        item for item in scan["large_logs"]
        if (now - item["mtime"]) >= min_age_sec
    ]
    removed: list[str] = []
    freed_bytes = 0
    for item in candidates:
        p = Path(item["path"])
        if apply and p.is_file():
            p.unlink()
            removed.append(item["path"])
            freed_bytes += item["size_bytes"]
    return {
        "apply": apply,
        "days": days,
        "min_mb": min_mb,
        "candidates": candidates,
        "removed_count": len(removed),
        "freed_mb": round(freed_bytes / MB, 2),
    }


def build_findings(
    smart: dict[str, Any],
    procs: list[dict[str, Any]],
    task_logs: dict[str, Any],
    codex: dict[str, Any],
) -> list[dict[str, str]]:
    findings: list[dict[str, str]] = []
    if task_logs["active_large_logs"]:
        top = task_logs["active_large_logs"][0]
        findings.append({
            "severity": "HIGH",
            "category": "agy-task-log",
            "message": f"Active oversized task log ({top['size_mb']} MB, age {top['age_hours']}h): {top['path']}",
            "fix": "Stop the noisy background task or redirect daemon stdout/stderr to a file ('> /tmp/run.log 2>&1').",
        })
    elif task_logs["large_logs"]:
        findings.append({
            "severity": "INFO",
            "category": "agy-task-log",
            "message": f"{len(task_logs['large_logs'])} historical task-*.log >= {task_logs['large_threshold_mb']} MB (max {task_logs['max_mb']} MB).",
            "fix": "Run 'run.sh ssd-audit --clean-stale-logs --apply' if you want to reclaim space.",
        })

    if codex.get("present") and codex.get("risk") in ("HIGH", "MEDIUM"):
        findings.append({
            "severity": codex["risk"],
            "category": "codex-sqlite",
            "message": f"Codex logs_2.sqlite cumulative seq={codex['cumulative_seq']:,} ({codex['size_mb']} MB).",
            "fix": "Upgrade codex-cli to >= 0.142.0 to stop TRACE log write amplification.",
        })

    heavy_procs = [p for p in procs if p["phys_write_mb"] >= 2048.0]
    for hp in heavy_procs[:3]:
        findings.append({
            "severity": "MEDIUM",
            "category": "process-io",
            "message": f"PID {hp['pid']} ({hp['elapsed']}) wrote {hp['phys_write_mb']} MB physically: {hp['cmd']}",
            "fix": "Inspect whether a background task or watcher is continuously rewriting logs.",
        })

    pct = smart.get("percentage_used")
    if isinstance(pct, int) and pct >= 50:
        findings.append({
            "severity": "MEDIUM",
            "category": "ssd-smart",
            "message": f"SSD SMART Percentage Used is {pct}% ({smart.get('data_written_human')}).",
            "fix": "Monitor monthly TBW growth via 'run.sh ssd-audit'.",
        })

    return findings


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="agy-tune on-demand SSD & write-amplification audit")
    ap.add_argument("--gemini-dir", default=os.environ.get("AGY_HOME") or str(Path.home() / ".gemini"))
    ap.add_argument("--codex-dir", default=str(Path.home() / ".codex"))
    ap.add_argument("--device", default="disk0")
    ap.add_argument("--min-mb", type=float, default=10.0)
    ap.add_argument("--clean-stale-logs", action="store_true", help="List stale oversized task-*.log files (add --apply to delete)")
    ap.add_argument("--days", type=float, default=7.0, help="Age threshold in days for --clean-stale-logs")
    ap.add_argument("--apply", action="store_true", help="Actually delete candidates in --clean-stale-logs mode")
    ap.add_argument("--skip-smart", action="store_true", help="Skip smartctl probe (for isolated tests)")
    ap.add_argument("--skip-procs", action="store_true", help="Skip live process I/O scan (for isolated tests)")
    ap.add_argument("--json", action="store_true", help="Emit JSON output")
    args = ap.parse_args(argv)

    gemini_dir = Path(args.gemini_dir).expanduser()
    codex_dir = Path(args.codex_dir).expanduser()

    if args.clean_stale_logs:
        res = clean_stale_task_logs(gemini_dir, days=args.days, min_mb=args.min_mb, apply=args.apply)
        if args.json:
            print(json.dumps(res, ensure_ascii=False, indent=2))
        else:
            mode = "APPLIED" if args.apply else "DRY-RUN"
            print(f"AGY Tune SSD Audit — Stale Task Log Cleanup ({mode})")
            print(f"Criteria : age >= {args.days}d, size >= {args.min_mb} MB")
            print(f"Matched  : {len(res['candidates'])} file(s)")
            for c in res["candidates"][:10]:
                print(f"  - {c['size_mb']:6.2f} MB ({c['age_hours']:.1f}h old) {c['path']}")
            if args.apply:
                print(f"Removed  : {res['removed_count']} file(s), freed {res['freed_mb']} MB")
            elif res["candidates"]:
                print("Hint     : re-run with --apply to delete listed stale logs.")
        return 0

    smart = {"available": False, "reason": "skipped"} if args.skip_smart else read_smart(args.device)
    procs = [] if args.skip_procs else scan_agent_processes()
    task_logs = scan_agy_task_logs(gemini_dir, min_mb=args.min_mb)
    codex = audit_codex_sqlite(codex_dir)
    findings = build_findings(smart, procs, task_logs, codex)

    report = {
        "smart": smart,
        "processes": procs[:15],
        "agy_task_logs": task_logs,
        "codex_sqlite": codex,
        "findings": findings,
    }
    if args.json:
        print(json.dumps(report, ensure_ascii=False, indent=2))
        return 0

    print("AGY Tune SSD & Write-Amplification Audit")
    print("=" * 60)
    if smart.get("available"):
        print(
            f"SSD SMART      : {smart.get('model')} | used={smart.get('percentage_used')}% | "
            f"written={smart.get('data_written_human')} | hours={smart.get('power_on_hours')} | "
            f"errors={smart.get('integrity_errors')}"
        )
    else:
        print(f"SSD SMART      : unavailable ({smart.get('reason')})")
    print(
        f"AGY task logs  : {task_logs['count']} files, {task_logs['total_mb']} MB total, "
        f"max={task_logs['max_mb']} MB, active>={args.min_mb}MB={len(task_logs['active_large_logs'])}"
    )
    if codex.get("present"):
        print(
            f"Codex SQLite   : {codex['size_mb']} MB, rows={codex['row_count']}, "
            f"cumulative_seq={codex['cumulative_seq']:,} [{codex['risk']}]"
        )
    else:
        print("Codex SQLite   : not present")
    if procs:
        print(f"Active Agents  : {len(procs)} process(es), top writer={procs[0]['phys_write_mb']} MB (PID {procs[0]['pid']})")
    print(f"\nFindings ({len(findings)}):")
    if not findings:
        print("  [OK] No active SSD write-amplification risk detected.")
    for f in findings:
        print(f"  [{f['severity']}] ({f['category']}) {f['message']}\n         Fix: {f['fix']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
