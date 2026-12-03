#!/usr/bin/env python3
"""Noise-controlled interleaved A/B benchmark harness with correctness gates for agy-tune.

Implements:
  - Interleaved `control -> candidate -> control` trials with median/p95 statistics
  - Mandatory correctness gates (a faster candidate that breaks outputs is rejected)
  - Secondary regression guard (rejects if secondary metrics regress > max_regress_pct)
  - Optional automatic recording into the agy-tune experiment ledger (`tuning-ledger.jsonl`)

Modes:
  1. `guard`: Local zero-API benchmark for context-guard implementations/configs
              (default: Python fallback vs native C binary across 4 correctness fixtures).
  2. `agy`:   End-to-end `agy -p ... --output-format json` interleaved A/B benchmark
              measuring latency, input/cache/total tokens, turns, and regex output gate.
"""

from __future__ import annotations

import argparse
import json
import math
import os
from pathlib import Path
import re
import shlex
import shutil
import statistics
import subprocess
import sys
import tempfile
import time

SCRIPT_DIR = Path(__file__).resolve().parent
PLUGIN_ROOT = SCRIPT_DIR.parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))

import control  # noqa: E402


def percentile(values: list[float], p: float) -> float:
    if not values:
        raise ValueError("Cannot compute percentile of empty list.")
    ordered = sorted(values)
    if len(ordered) == 1:
        return ordered[0]
    idx = (p / 100.0) * (len(ordered) - 1)
    lo = int(math.floor(idx))
    hi = int(math.ceil(idx))
    if lo == hi:
        return ordered[lo]
    return ordered[lo] + (ordered[hi] - ordered[lo]) * (idx - lo)


def parse_env_pairs(pairs: list[str] | None) -> dict[str, str]:
    out: dict[str, str] = {}
    for raw in pairs or []:
        if "=" not in raw:
            raise ValueError(f"Invalid env pair '{raw}': expected KEY=VALUE")
        k, v = raw.split("=", 1)
        k = k.strip()
        if not k:
            raise ValueError(f"Invalid env pair '{raw}': empty key")
        out[k] = v
    return out


def evaluate_interleaved(
    ctl1: float,
    cand: float,
    ctl2: float,
    *,
    lower_is_better: bool = True,
    min_gain_pct: float = 3.0,
    gates_ok: bool = True,
    gate_failures: list[str] | None = None,
    max_regress_pct: float = 3.0,
    secondary_regressions: dict[str, float] | None = None,
) -> dict:
    """Decide keep/reject using interleaved neighbor controls and hard gates."""
    ctl_avg = (ctl1 + ctl2) / 2.0
    if ctl_avg == 0:
        gain_pct = 0.0
    elif lower_is_better:
        gain_pct = ((ctl_avg - cand) / ctl_avg) * 100.0
    else:
        gain_pct = ((cand - ctl_avg) / ctl_avg) * 100.0

    beats_both = (
        (cand < ctl1 and cand < ctl2)
        if lower_is_better
        else (cand > ctl1 and cand > ctl2)
    )
    drift_pct = (abs(ctl2 - ctl1) / ctl_avg * 100.0) if ctl_avg else 0.0

    regressions = {
        k: round(v, 2)
        for k, v in (secondary_regressions or {}).items()
        if v > max_regress_pct
    }

    if not gates_ok:
        verdict = "reject"
        detail = "; ".join((gate_failures or ["gate failed"])[:3])
        reason = f"Correctness gate failed: {detail}"
    elif regressions:
        verdict = "reject"
        reg_str = ", ".join(f"{k} +{v}%" for k, v in regressions.items())
        reason = f"Secondary metric regressed > {max_regress_pct}%: {reg_str}"
    elif not beats_both:
        verdict = "reject"
        reason = (
            f"Candidate ({cand:.2f}) did not beat both neighboring controls "
            f"({ctl1:.2f}, {ctl2:.2f})"
        )
    elif gain_pct < min_gain_pct:
        verdict = "reject"
        reason = (
            f"Gain {gain_pct:.2f}% is below {min_gain_pct:.1f}% noise threshold "
            f"(control drift {drift_pct:.1f}%)"
        )
    elif drift_pct > min_gain_pct and gain_pct <= drift_pct:
        verdict = "reject"
        reason = (
            f"Gain {gain_pct:.2f}% does not exceed control drift {drift_pct:.1f}% "
            f"(environment too noisy; re-run with more samples)"
        )
    else:
        verdict = "keep"
        reason = (
            f"Beats both controls ({ctl1:.2f}, {ctl2:.2f} -> {cand:.2f}, "
            f"gain {gain_pct:+.2f}%, drift {drift_pct:.1f}%) with all gates passing"
        )

    return {
        "verdict": verdict,
        "reason": reason,
        "beats_both_controls": beats_both,
        "control_avg": round(ctl_avg, 3),
        "control_drift_pct": round(drift_pct, 2),
        "gain_pct": round(gain_pct, 2),
        "gates_ok": gates_ok,
        "gate_failures": list(gate_failures or []),
        "secondary_regressions": regressions,
    }


def _host_context() -> dict:
    load1 = None
    if hasattr(os, "getloadavg"):
        try:
            load1 = round(os.getloadavg()[0], 2)
        except OSError:
            load1 = None
    return {
        "load1": load1,
        "platform": sys.platform,
        "ts": int(time.time()),
    }


def _run_guard_once(cmd: list[str], payload: str, env: dict[str, str]) -> tuple[float, dict | None, str | None]:
    t0 = time.perf_counter()
    try:
        proc = subprocess.run(
            cmd,
            input=payload.encode("utf-8"),
            capture_output=True,
            env=env,
        )
    except OSError as exc:
        return (time.perf_counter() - t0) * 1000.0, None, f"exec error: {exc}"
    elapsed_ms = (time.perf_counter() - t0) * 1000.0
    if proc.returncode != 0:
        err = proc.stderr.decode("utf-8", errors="replace").strip()[:120]
        return elapsed_ms, None, f"exit={proc.returncode}: {err}"
    try:
        parsed = json.loads(proc.stdout.decode("utf-8"))
    except (UnicodeDecodeError, ValueError) as exc:
        return elapsed_ms, None, f"invalid JSON: {exc}"
    if not isinstance(parsed, dict):
        return elapsed_ms, None, f"non-object JSON: {type(parsed).__name__}"
    return elapsed_ms, parsed, None


def _build_guard_fixtures(tmp_dir: Path) -> list[dict]:
    small = tmp_dir / "small.py"
    small.write_text("\n".join(f"line {i}" for i in range(1, 81)) + "\n", encoding="utf-8")

    large = tmp_dir / "large.py"
    large.write_text("\n".join(f"line {i}" for i in range(1, 401)) + "\n", encoding="utf-8")

    minified = tmp_dir / "bundle.min.json"
    minified.write_text('{"blob":"' + ("x" * 45000) + '"}', encoding="utf-8")

    dedup_target = tmp_dir / "dedup.py"
    dedup_target.write_text("\n".join(f"row {i}" for i in range(1, 121)) + "\n", encoding="utf-8")

    return [
        {
            "name": "small_allow",
            "payload": json.dumps({"toolCall": {"name": "read_file", "args": {"Path": str(small)}}}),
            "expect_decision": "allow",
            "expect_overwrite": None,
            "dedup_sec": "0",
        },
        {
            "name": "large_clamp",
            "payload": json.dumps({"toolCall": {"name": "read_file", "args": {"Path": str(large)}}}),
            "expect_decision": "allow",
            "expect_overwrite": {"StartLine": 1, "EndLine": 200},
            "dedup_sec": "0",
        },
        {
            "name": "minified_deny",
            "payload": json.dumps({"toolCall": {"name": "read_file", "args": {"Path": str(minified)}}}),
            "expect_decision": "deny",
            "expect_reason_substr": "Next:",
            "dedup_sec": "0",
        },
        {
            "name": "dedup_hit",
            "payload": json.dumps({
                "conversationId": "bench-dedup",
                "toolCall": {"name": "read_file", "args": {"Path": str(dedup_target), "StartLine": 1, "EndLine": 60}},
            }),
            "expect_second_decision": "deny",
            "expect_reason_substr": "duplicate read",
            "dedup_sec": "60",
        },
    ]


def _run_guard_arm(
    cmd: list[str],
    fixtures: list[dict],
    samples: int,
    tmp_dir: Path,
    extra_env: dict[str, str],
) -> dict:
    tmp_dir.mkdir(parents=True, exist_ok=True)
    per_call_ms: list[float] = []
    batch_ms: list[float] = []
    gate_failures: list[str] = []

    for i in range(samples):
        round_total = 0.0
        for fx in fixtures:
            env = os.environ.copy()
            for var in (
                "PLUGIN_DATA",
                "AGY_CONTEXT_GUARD_MAX_LINES",
                "AGY_CONTEXT_GUARD_MAX_BYTES",
                "AGY_CONTEXT_GUARD_MODE",
                "AGY_CONTEXT_GUARD_IMAGE_KB",
                "AGY_CONTEXT_GUARD_OUTLINE",
            ):
                env.pop(var, None)
            env["AGY_CONTEXT_GUARD_DATA_DIR"] = str(tmp_dir / f"state-{i}")
            env["AGY_CONTEXT_GUARD_CACHE_FILE"] = str(tmp_dir / f"cache-{i}-{fx['name']}.tsv")
            env["AGY_CONTEXT_GUARD_DEDUP_SEC"] = fx["dedup_sec"]
            env.update(extra_env)

            if fx["name"] == "dedup_hit":
                t1, r1, e1 = _run_guard_once(cmd, fx["payload"], env)
                t2, r2, e2 = _run_guard_once(cmd, fx["payload"], env)
                round_total += t1 + t2
                per_call_ms.extend([t1, t2])
                if e1 or r1 is None:
                    gate_failures.append(f"dedup_hit#1 failed: {e1}")
                elif r1.get("decision") != "allow":
                    gate_failures.append(f"dedup_hit#1 expected allow got {r1}")
                if e2 or r2 is None:
                    gate_failures.append(f"dedup_hit#2 failed: {e2}")
                elif r2.get("decision") != fx["expect_second_decision"] or fx["expect_reason_substr"] not in str(r2.get("reason", "")):
                    gate_failures.append(f"dedup_hit#2 gate failed: {r2}")
            else:
                dt, res, err = _run_guard_once(cmd, fx["payload"], env)
                round_total += dt
                per_call_ms.append(dt)
                if err or res is None:
                    gate_failures.append(f"{fx['name']} failed: {err}")
                    continue
                if res.get("decision") != fx["expect_decision"]:
                    gate_failures.append(f"{fx['name']} expected {fx['expect_decision']} got {res}")
                if "expect_overwrite" in fx and res.get("overwrite") != fx["expect_overwrite"]:
                    gate_failures.append(f"{fx['name']} overwrite mismatch: {res}")
                if "expect_reason_substr" in fx and fx["expect_reason_substr"] not in str(res.get("reason", "")):
                    gate_failures.append(f"{fx['name']} missing hint: {res}")
        batch_ms.append(round_total)

    return {
        "samples": samples,
        "calls_per_arm": len(per_call_ms),
        "call_median_ms": round(statistics.median(per_call_ms), 3),
        "call_p95_ms": round(percentile(per_call_ms, 95), 3),
        "batch_median_ms": round(statistics.median(batch_ms), 3),
        "gates_ok": len(gate_failures) == 0,
        "gate_failures": gate_failures[:5],
    }


def cmd_bench_guard(args: argparse.Namespace) -> int:
    if args.samples < 1:
        sys.stderr.write("agy-tune bench guard: --samples must be >= 1\n")
        return 2

    py_guard = PLUGIN_ROOT / "scripts" / "context_guard.py"
    native_bin = PLUGIN_ROOT / "bin" / "context-guard"

    ctl_cmd = shlex.split(args.control_cmd) if args.control_cmd else [sys.executable, str(py_guard)]
    if args.candidate_cmd:
        cand_cmd = shlex.split(args.candidate_cmd)
    else:
        if not (native_bin.is_file() and os.access(native_bin, os.X_OK)):
            sys.stderr.write(
                f"agy-tune bench guard: native binary not found at {native_bin}. "
                "Run './scripts/build-native.sh' or pass --candidate-cmd explicitly.\n"
            )
            return 1
        cand_cmd = [str(native_bin)]

    try:
        ctl_env = parse_env_pairs(args.control_env)
        cand_env = parse_env_pairs(args.candidate_env)
    except ValueError as exc:
        sys.stderr.write(f"agy-tune bench guard: {exc}\n")
        return 2

    with tempfile.TemporaryDirectory(prefix="agy-bench-guard-") as td:
        tmp_dir = Path(td)
        fixtures = _build_guard_fixtures(tmp_dir)
        ctl1 = _run_guard_arm(ctl_cmd, fixtures, args.samples, tmp_dir / "ctl1", ctl_env)
        cand = _run_guard_arm(cand_cmd, fixtures, args.samples, tmp_dir / "cand", cand_env)
        ctl2 = _run_guard_arm(ctl_cmd, fixtures, args.samples, tmp_dir / "ctl2", ctl_env)

    all_gate_failures = ctl1["gate_failures"] + cand["gate_failures"] + ctl2["gate_failures"]
    evaluation = evaluate_interleaved(
        ctl1["call_median_ms"],
        cand["call_median_ms"],
        ctl2["call_median_ms"],
        lower_is_better=True,
        min_gain_pct=args.min_gain_pct,
        gates_ok=len(all_gate_failures) == 0,
        gate_failures=all_gate_failures,
    )

    lever_name = args.lever or "guard:python-vs-native-c"
    delta_ms = round(cand["call_median_ms"] - evaluation["control_avg"], 3)
    report = {
        "mode": "guard",
        "lever": lever_name,
        "host": _host_context(),
        "control_cmd": ctl_cmd,
        "candidate_cmd": cand_cmd,
        "arms": {"control_before": ctl1, "candidate": cand, "control_after": ctl2},
        "delta_ms": delta_ms,
        "evaluation": evaluation,
    }

    if not args.no_ledger:
        lpath, _ = control.append_ledger_entry(
            lever=lever_name,
            verdict=evaluation["verdict"],
            reason=evaluation["reason"],
            delta_ms=delta_ms,
            metrics={
                "ctl_before_ms": ctl1["call_median_ms"],
                "cand_ms": cand["call_median_ms"],
                "ctl_after_ms": ctl2["call_median_ms"],
                "cand_p95_ms": cand["call_p95_ms"],
                "gain_pct": evaluation["gain_pct"],
            },
            source="bench:guard",
        )
        report["ledger_path"] = str(lpath)

    return _emit_report(report, args)


def _run_agy_arm(
    agy_bin: str,
    prompt: str,
    extra_args: list[str],
    extra_env: dict[str, str],
    samples: int,
    timeout_s: int,
    expect_re: re.Pattern[str] | None,
) -> dict:
    latencies_ms: list[float] = []
    input_tokens: list[int] = []
    cache_tokens: list[int] = []
    total_tokens: list[int] = []
    turns: list[int] = []
    gate_failures: list[str] = []

    for i in range(samples):
        env = os.environ.copy()
        env.update(extra_env)
        cmd = [agy_bin, "-p", prompt, "--output-format", "json", *extra_args]
        t0 = time.perf_counter()
        try:
            proc = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout_s, env=env)
        except subprocess.TimeoutExpired:
            gate_failures.append(f"sample#{i + 1} timed out after {timeout_s}s")
            continue
        except OSError as exc:
            gate_failures.append(f"sample#{i + 1} exec error: {exc}")
            continue
        wall_ms = (time.perf_counter() - t0) * 1000.0
        if proc.returncode != 0:
            gate_failures.append(f"sample#{i + 1} exit={proc.returncode}: {proc.stderr.strip()[:120]}")
            continue
        raw = proc.stdout.strip()
        try:
            payload = json.loads(raw)
        except ValueError as exc:
            gate_failures.append(f"sample#{i + 1} invalid JSON: {exc}")
            continue
        status = str(payload.get("status") or "")
        response = str(payload.get("response") or "")
        if status and status.upper() != "SUCCESS":
            gate_failures.append(f"sample#{i + 1} status={status}")
        if expect_re is not None and not expect_re.search(response):
            gate_failures.append(f"sample#{i + 1} output failed regex '{expect_re.pattern}': {response[:80]!r}")

        dur_s = payload.get("duration_seconds")
        latencies_ms.append(float(dur_s) * 1000.0 if dur_s is not None else wall_ms)
        usage = payload.get("usage") or {}
        input_tokens.append(int(usage.get("input_tokens") or 0))
        cache_tokens.append(int(usage.get("cache_read_tokens") or 0))
        total_tokens.append(int(usage.get("total_tokens") or 0))
        turns.append(int(payload.get("num_turns") or 1))

    if not latencies_ms:
        raise RuntimeError(f"All {samples} agy samples failed: {'; '.join(gate_failures[:3])}")

    return {
        "samples": samples,
        "valid_samples": len(latencies_ms),
        "latency_median_ms": round(statistics.median(latencies_ms), 1),
        "latency_p95_ms": round(percentile(latencies_ms, 95), 1),
        "input_tokens_median": int(statistics.median(input_tokens)),
        "cache_read_tokens_median": int(statistics.median(cache_tokens)),
        "total_tokens_median": int(statistics.median(total_tokens)),
        "turns_median": round(statistics.median(turns), 2),
        "gates_ok": len(gate_failures) == 0,
        "gate_failures": gate_failures[:5],
    }


def cmd_bench_agy(args: argparse.Namespace) -> int:
    if args.samples < 1:
        sys.stderr.write("agy-tune bench agy: --samples must be >= 1\n")
        return 2
    agy_bin = args.agy_bin or shutil.which("agy")
    if not agy_bin:
        sys.stderr.write("agy-tune bench agy: `agy` CLI not found in PATH.\n")
        return 1

    try:
        ctl_env = parse_env_pairs(args.control_env)
        cand_env = parse_env_pairs(args.candidate_env)
    except ValueError as exc:
        sys.stderr.write(f"agy-tune bench agy: {exc}\n")
        return 2

    ctl_args = shlex.split(args.control_args) if args.control_args else []
    cand_args = shlex.split(args.candidate_args) if args.candidate_args else []
    try:
        expect_re = re.compile(args.expect_regex) if args.expect_regex else None
    except re.error as exc:
        sys.stderr.write(f"agy-tune bench agy: invalid --expect-regex: {exc}\n")
        return 2

    ctl1 = _run_agy_arm(agy_bin, args.prompt, ctl_args, ctl_env, args.samples, args.timeout, expect_re)
    cand = _run_agy_arm(agy_bin, args.prompt, cand_args, cand_env, args.samples, args.timeout, expect_re)
    ctl2 = _run_agy_arm(agy_bin, args.prompt, ctl_args, ctl_env, args.samples, args.timeout, expect_re)

    primary_key = {
        "latency_ms": "latency_median_ms",
        "input_tokens": "input_tokens_median",
        "total_tokens": "total_tokens_median",
    }[args.primary]

    def _regress_pct(key: str) -> float:
        base = (float(ctl1[key]) + float(ctl2[key])) / 2.0
        if base <= 0:
            return 0.0
        return ((float(cand[key]) - base) / base) * 100.0

    secondary_keys = [k for k in ("latency_median_ms", "total_tokens_median", "turns_median") if k != primary_key]
    secondary_regressions = {k: _regress_pct(k) for k in secondary_keys}

    all_gate_failures = ctl1["gate_failures"] + cand["gate_failures"] + ctl2["gate_failures"]
    evaluation = evaluate_interleaved(
        float(ctl1[primary_key]),
        float(cand[primary_key]),
        float(ctl2[primary_key]),
        lower_is_better=True,
        min_gain_pct=args.min_gain_pct,
        gates_ok=len(all_gate_failures) == 0,
        gate_failures=all_gate_failures,
        max_regress_pct=args.max_regress_pct,
        secondary_regressions=secondary_regressions,
    )

    lever_name = args.lever or f"agy:{args.primary}"
    ctl_tok_avg = (ctl1["total_tokens_median"] + ctl2["total_tokens_median"]) / 2.0
    ctl_ms_avg = (ctl1["latency_median_ms"] + ctl2["latency_median_ms"]) / 2.0
    delta_tokens = int(round(cand["total_tokens_median"] - ctl_tok_avg))
    delta_ms = round(cand["latency_median_ms"] - ctl_ms_avg, 1)

    report = {
        "mode": "agy",
        "lever": lever_name,
        "primary": args.primary,
        "host": _host_context(),
        "arms": {"control_before": ctl1, "candidate": cand, "control_after": ctl2},
        "delta_tokens": delta_tokens,
        "delta_ms": delta_ms,
        "evaluation": evaluation,
    }

    if not args.no_ledger:
        lpath, _ = control.append_ledger_entry(
            lever=lever_name,
            verdict=evaluation["verdict"],
            reason=evaluation["reason"],
            delta_tokens=delta_tokens,
            delta_ms=delta_ms,
            metrics={
                "primary": args.primary,
                "gain_pct": evaluation["gain_pct"],
                "ctl_before": ctl1[primary_key],
                "cand": cand[primary_key],
                "ctl_after": ctl2[primary_key],
                "turns_med": cand["turns_median"],
            },
            source="bench:agy",
        )
        report["ledger_path"] = str(lpath)

    return _emit_report(report, args)


def _emit_report(report: dict, args: argparse.Namespace) -> int:
    ev = report["evaluation"]
    if args.as_agent:
        compact = {
            "mode": report["mode"],
            "lever": report["lever"],
            "verdict": ev["verdict"],
            "gain_pct": ev["gain_pct"],
            "gates_ok": ev["gates_ok"],
            "delta_ms": report.get("delta_ms"),
            "delta_tokens": report.get("delta_tokens"),
            "reason": ev["reason"],
        }
        print(json.dumps(compact, ensure_ascii=False, separators=(",", ":")))
        return 0

    if args.as_json:
        print(json.dumps(report, indent=2, ensure_ascii=False))
        return 0

    arms = report["arms"]
    c1, cd, c2 = arms["control_before"], arms["candidate"], arms["control_after"]

    if args.as_markdown:
        print("| Arm | Median Latency (ms) | p95 (ms) | Tokens (med) | Gates |")
        print("| :--- | ---: | ---: | ---: | :---: |")
        if report["mode"] == "guard":
            for lbl, a in (("Control (before)", c1), ("Candidate", cd), ("Control (after)", c2)):
                print(f"| {lbl} | {a['call_median_ms']:.3f} | {a['call_p95_ms']:.3f} | — | {'PASS' if a['gates_ok'] else 'FAIL'} |")
        else:
            for lbl, a in (("Control (before)", c1), ("Candidate", cd), ("Control (after)", c2)):
                print(f"| {lbl} | {a['latency_median_ms']:.1f} | {a['latency_p95_ms']:.1f} | {a['total_tokens_median']} | {'PASS' if a['gates_ok'] else 'FAIL'} |")
        print(f"\nVerdict: **{ev['verdict'].upper()}** ({ev['reason']})")
        return 0

    print(f"AGY Tune Interleaved Benchmark [{report['mode']}] — {report['lever']}")
    print("=" * 64)
    if report["mode"] == "guard":
        print(f"  Control (before): median {c1['call_median_ms']:.3f} ms, p95 {c1['call_p95_ms']:.3f} ms, gates={'PASS' if c1['gates_ok'] else 'FAIL'}")
        print(f"  Candidate       : median {cd['call_median_ms']:.3f} ms, p95 {cd['call_p95_ms']:.3f} ms, gates={'PASS' if cd['gates_ok'] else 'FAIL'}")
        print(f"  Control (after) : median {c2['call_median_ms']:.3f} ms, p95 {c2['call_p95_ms']:.3f} ms, gates={'PASS' if c2['gates_ok'] else 'FAIL'}")
    else:
        print(f"  Control (before): {c1['latency_median_ms']:.1f} ms, tok={c1['total_tokens_median']} (cache={c1['cache_read_tokens_median']}), turns={c1['turns_median']}, gates={'PASS' if c1['gates_ok'] else 'FAIL'}")
        print(f"  Candidate       : {cd['latency_median_ms']:.1f} ms, tok={cd['total_tokens_median']} (cache={cd['cache_read_tokens_median']}), turns={cd['turns_median']}, gates={'PASS' if cd['gates_ok'] else 'FAIL'}")
        print(f"  Control (after) : {c2['latency_median_ms']:.1f} ms, tok={c2['total_tokens_median']} (cache={c2['cache_read_tokens_median']}), turns={c2['turns_median']}, gates={'PASS' if c2['gates_ok'] else 'FAIL'}")
    print(f"  Verdict         : {ev['verdict'].upper()} — {ev['reason']}")
    if cd.get("samples", 0) < 3:
        print("  Warning         : samples < 3 lacks median noise smoothing; use --samples >= 3 for reliable verdicts.")
    if report.get("ledger_path"):
        print(f"  Ledger          : {report['ledger_path']}")
    return 0


def _add_common_flags(p: argparse.ArgumentParser) -> None:
    p.add_argument("--lever", default="", help="Label for this experiment in the ledger")
    p.add_argument("--min-gain-pct", type=float, default=3.0, help="Minimum gain %% over neighbor controls to accept")
    p.add_argument("--no-ledger", action="store_true", help="Do not append result to tuning-ledger.jsonl")
    p.add_argument("--json", action="store_true", dest="as_json", help="Emit JSON output")
    p.add_argument("--agent", action="store_true", dest="as_agent", help="Emit compact JSON for agents")
    p.add_argument("--markdown", action="store_true", dest="as_markdown", help="Emit Markdown summary table")


def main() -> int:
    parser = argparse.ArgumentParser(description="Run interleaved A/B benchmarks with correctness gates.")
    sub = parser.add_subparsers(dest="mode", required=True)

    p_guard = sub.add_parser("guard", help="Interleaved A/B benchmark for context-guard (default: Python vs native C)")
    p_guard.add_argument("--samples", type=int, default=7, help="Rounds per arm (each round executes 5 guard calls)")
    p_guard.add_argument("--control-cmd", default="", help="Custom control guard command")
    p_guard.add_argument("--candidate-cmd", default="", help="Custom candidate guard command")
    p_guard.add_argument("--control-env", action="append", help="Extra KEY=VALUE env for control arm")
    p_guard.add_argument("--candidate-env", action="append", help="Extra KEY=VALUE env for candidate arm")
    _add_common_flags(p_guard)

    p_agy = sub.add_parser("agy", help="End-to-end interleaved A/B benchmark via `agy -p --output-format json`")
    p_agy.add_argument("--prompt", default="Reply AGY_BENCH_OK only without calling tools.", help="Fixed benchmark prompt")
    p_agy.add_argument("--expect-regex", default="AGY_BENCH_OK", help="Correctness gate regex matched against response")
    p_agy.add_argument("--samples", type=int, default=3, help="Runs per arm")
    p_agy.add_argument("--timeout", type=int, default=90, help="Per-run timeout in seconds")
    p_agy.add_argument("--primary", choices=("latency_ms", "input_tokens", "total_tokens"), default="latency_ms")
    p_agy.add_argument("--max-regress-pct", type=float, default=3.0, help="Max allowed secondary regression %%")
    p_agy.add_argument("--agy-bin", default="", help="Path to agy executable (defaults to PATH)")
    p_agy.add_argument("--control-args", default="", help="Extra CLI args for control arm (e.g. '--effort low')")
    p_agy.add_argument("--candidate-args", default="", help="Extra CLI args for candidate arm")
    p_agy.add_argument("--control-env", action="append", help="Extra KEY=VALUE env for control arm")
    p_agy.add_argument("--candidate-env", action="append", help="Extra KEY=VALUE env for candidate arm")
    _add_common_flags(p_agy)

    args = parser.parse_args()
    if args.mode == "guard":
        return cmd_bench_guard(args)
    return cmd_bench_agy(args)


if __name__ == "__main__":
    raise SystemExit(main())
