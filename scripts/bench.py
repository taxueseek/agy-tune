#!/usr/bin/env python3
"""Interleaved A/B benchmark harness (control -> candidate -> control) with correctness gates."""
from __future__ import annotations
import argparse, json, math, os, re, shlex, shutil, statistics, subprocess, sys, tempfile, time
from pathlib import Path

SCRIPT_DIR = Path(__file__).resolve().parent
PLUGIN_ROOT = SCRIPT_DIR.parent
if str(SCRIPT_DIR) not in sys.path: sys.path.insert(0, str(SCRIPT_DIR))
import control  # noqa: E402

def percentile(vals: list[float], p: float) -> float:
    if not vals: raise ValueError("empty")
    o = sorted(vals)
    if len(o) == 1: return o[0]
    idx = (p / 100.0) * (len(o) - 1)
    lo, hi = int(math.floor(idx)), int(math.ceil(idx))
    return o[lo] + (o[hi] - o[lo]) * (idx - lo)

def parse_env_pairs(pairs: list[str] | None) -> dict[str, str]:
    out: dict[str, str] = {}
    for raw in pairs or []:
        if "=" not in raw: raise ValueError(f"Invalid env pair '{raw}'")
        k, v = raw.split("=", 1)
        if not k.strip(): raise ValueError(f"Empty key in '{raw}'")
        out[k.strip()] = v
    return out

def evaluate_interleaved(ctl1: float, cand: float, ctl2: float, *, lower_is_better: bool = True,
                         min_gain_pct: float = 3.0, gates_ok: bool = True, gate_failures: list[str] | None = None,
                         max_regress_pct: float = 3.0, secondary_regressions: dict[str, float] | None = None) -> dict:
    avg = (ctl1 + ctl2) / 2.0
    gain = 0.0 if not avg else (((avg - cand) if lower_is_better else (cand - avg)) / avg * 100.0)
    beats = (cand < ctl1 and cand < ctl2) if lower_is_better else (cand > ctl1 and cand > ctl2)
    drift = (abs(ctl2 - ctl1) / avg * 100.0) if avg else 0.0
    regs = {k: round(v, 2) for k, v in (secondary_regressions or {}).items() if v > max_regress_pct}
    if not gates_ok: verdict, rsn = "reject", f"Gate failed: {'; '.join((gate_failures or ['failed'])[:3])}"
    elif regs: verdict, rsn = "reject", f"Secondary regression >{max_regress_pct}%: {regs}"
    elif not beats: verdict, rsn = "reject", f"Candidate ({cand:.2f}) did not beat both controls ({ctl1:.2f}, {ctl2:.2f})"
    elif gain < min_gain_pct: verdict, rsn = "reject", f"Gain {gain:.2f}% < {min_gain_pct:.1f}% threshold"
    elif drift > min_gain_pct and gain <= drift: verdict, rsn = "reject", f"Gain {gain:.2f}% <= control drift {drift:.1f}%"
    else: verdict, rsn = "keep", f"Beats both controls ({ctl1:.2f}, {ctl2:.2f} -> {cand:.2f}, gain {gain:+.2f}%, drift {drift:.1f}%)"
    return {"verdict": verdict, "reason": rsn, "beats_both_controls": beats, "control_avg": round(avg, 3),
            "control_drift_pct": round(drift, 2), "gain_pct": round(gain, 2), "gates_ok": gates_ok,
            "gate_failures": list(gate_failures or []), "secondary_regressions": regs}

def _run_guard_arm(cmd: list[str], env_extra: dict[str, str], samples: int, fixtures: list[tuple[str, bytes, str]]) -> dict:
    lat, fails = [], []
    with tempfile.TemporaryDirectory(prefix="agy-bench-") as td:
        env = {**os.environ, "AGY_CONTEXT_GUARD_DATA_DIR": td, "AGY_CONTEXT_GUARD_DEDUP_SEC": "0", **env_extra}
        for i in range(samples):
            nm, payload, exp = fixtures[i % len(fixtures)]
            t0 = time.perf_counter()
            p = subprocess.run(cmd, input=payload, capture_output=True, env=env)
            lat.append((time.perf_counter() - t0) * 1000.0)
            if p.returncode != 0: fails.append(f"{nm}: rc={p.returncode}"); continue
            try: d = json.loads(p.stdout.decode("utf-8"))
            except Exception as ex: fails.append(f"{nm}: bad json {ex}"); continue
            dec = d.get("decision")
            ok = (dec == "allow" and "overwrite" in d) if exp == "clamp" else (dec == exp and "overwrite" not in d)
            if not ok: fails.append(f"{nm}: exp={exp} got={d}")
    return {"median_ms": round(statistics.median(lat), 3), "p95_ms": round(percentile(lat, 95), 3), "gates_ok": not fails, "gate_failures": fails[:5]}

def cmd_bench_guard(a: argparse.Namespace) -> dict:
    nbin = PLUGIN_ROOT / "bin" / "context-guard"
    ctl_cmd = shlex.split(a.control_cmd) if a.control_cmd else [sys.executable, str(SCRIPT_DIR / "context_guard.py")]
    cand_cmd = shlex.split(a.candidate_cmd) if a.candidate_cmd else ([str(nbin)] if nbin.is_file() else ctl_cmd)
    c_env, k_env = parse_env_pairs(a.control_env), parse_env_pairs(a.candidate_env)
    with tempfile.TemporaryDirectory(prefix="agy-fix-") as td:
        tp = Path(td)
        (tp / "small.py").write_text("\n".join(f"x={i}" for i in range(100)) + "\n")
        (tp / "large.py").write_text("\n".join(f"x={i}" for i in range(400)) + "\n")
        (tp / "min.json").write_text('{"k":"' + "a" * 45000 + '"}')
        fixtures = [
            ("small", json.dumps({"toolCall": {"name": "read_file", "args": {"Path": str(tp / "small.py")}}}).encode(), "allow"),
            ("large", json.dumps({"toolCall": {"name": "read_file", "args": {"Path": str(tp / "large.py")}}}).encode(), "clamp"),
            ("min", json.dumps({"toolCall": {"name": "read_file", "args": {"Path": str(tp / "min.json")}}}).encode(), "deny"),
            ("bad_rng", json.dumps({"toolCall": {"name": "read_file", "args": {"Path": str(tp / "small.py"), "StartLine": 50, "EndLine": 10}}}).encode(), "deny"),
        ]
        c1 = _run_guard_arm(ctl_cmd, c_env, a.samples, fixtures)
        ca = _run_guard_arm(cand_cmd, k_env, a.samples, fixtures)
        c2 = _run_guard_arm(ctl_cmd, c_env, a.samples, fixtures)
    ev = evaluate_interleaved(c1["median_ms"], ca["median_ms"], c2["median_ms"], min_gain_pct=a.min_gain_pct,
                              gates_ok=ca["gates_ok"], gate_failures=ca["gate_failures"], max_regress_pct=a.max_regress_pct)
    return {"mode": "guard", "lever": a.lever or "context-guard", "control_1": c1, "candidate": ca, "control_2": c2, "evaluation": ev}

def _run_agy_arm(agy: str, prompt: str, extra: list[str], env_extra: dict[str, str], samples: int, timeout: int, rx: str | None) -> dict:
    lats, toks, fails = [], [], []
    env = {**os.environ, **env_extra}
    for i in range(samples):
        t0 = time.perf_counter()
        p = subprocess.run([agy, "-p", prompt, "--output-format", "json", *extra], capture_output=True, text=True, timeout=timeout, env=env)
        lats.append((time.perf_counter() - t0) * 1000.0)
        if p.returncode != 0: fails.append(f"s{i}: rc={p.returncode}"); continue
        if rx and not re.search(rx, p.stdout): fails.append(f"s{i}: regex miss")
        try:
            d = json.loads(p.stdout)
            u = d.get("usage") or {}
            toks.append(int(u.get("input_tokens", 0)) + int(u.get("output_tokens", 0)))
        except Exception: toks.append(0)
    return {"median_ms": round(statistics.median(lats), 1), "median_tokens": int(statistics.median(toks)) if toks else 0, "gates_ok": not fails, "gate_failures": fails[:5]}

def cmd_bench_agy(a: argparse.Namespace) -> dict:
    agy = a.agy_bin or shutil.which("agy") or "agy"
    c1 = _run_agy_arm(agy, a.prompt, shlex.split(a.control_args or ""), parse_env_pairs(a.control_env), a.samples, a.timeout, a.expect_regex)
    ca = _run_agy_arm(agy, a.prompt, shlex.split(a.candidate_args or ""), parse_env_pairs(a.candidate_env), a.samples, a.timeout, a.expect_regex)
    c2 = _run_agy_arm(agy, a.prompt, shlex.split(a.control_args or ""), parse_env_pairs(a.control_env), a.samples, a.timeout, a.expect_regex)
    k = "median_ms" if a.primary == "latency" else "median_tokens"
    ev = evaluate_interleaved(float(c1[k]), float(ca[k]), float(c2[k]), min_gain_pct=a.min_gain_pct,
                              gates_ok=ca["gates_ok"], gate_failures=ca["gate_failures"], max_regress_pct=a.max_regress_pct)
    return {"mode": "agy", "lever": a.lever or "agy-ab", "control_1": c1, "candidate": ca, "control_2": c2, "evaluation": ev}

def main() -> int:
    ap = argparse.ArgumentParser(description="Interleaved A/B benchmark for agy-tune.")
    sub = ap.add_subparsers(dest="mode", required=True)
    def _common(p: argparse.ArgumentParser) -> None:
        p.add_argument("--lever"); p.add_argument("--min-gain-pct", type=float, default=3.0)
        p.add_argument("--max-regress-pct", type=float, default=3.0); p.add_argument("--no-ledger", action="store_true")
        p.add_argument("--control-env", action="append"); p.add_argument("--candidate-env", action="append")
        p.add_argument("--json", action="store_true", dest="aj"); p.add_argument("--agent", action="store_true", dest="aa")
        p.add_argument("--markdown", action="store_true")
    pg = sub.add_parser("guard"); _common(pg)
    pg.add_argument("--samples", type=int, default=20); pg.add_argument("--control-cmd"); pg.add_argument("--candidate-cmd")
    pa = sub.add_parser("agy"); _common(pa)
    pa.add_argument("--prompt", required=True); pa.add_argument("--samples", type=int, default=3); pa.add_argument("--timeout", type=int, default=180)
    pa.add_argument("--agy-bin"); pa.add_argument("--control-args"); pa.add_argument("--candidate-args")
    pa.add_argument("--expect-regex"); pa.add_argument("--primary", choices=("tokens", "latency"), default="tokens")
    a = ap.parse_args()
    rep = cmd_bench_guard(a) if a.mode == "guard" else cmd_bench_agy(a)
    ev = rep["evaluation"]
    if not a.no_ledger:
        dm = round(rep["candidate"]["median_ms"] - (rep["control_1"]["median_ms"] + rep["control_2"]["median_ms"]) / 2.0, 3)
        control.append_ledger_entry(rep["lever"], ev["verdict"], ev["reason"], delta_ms=dm, source=f"bench:{a.mode}")
    if a.aa: print(json.dumps({"lever": rep["lever"], "verdict": ev["verdict"], "gain_pct": ev["gain_pct"], "reason": ev["reason"]}, separators=(",", ":")))
    elif a.aj: print(json.dumps(rep, indent=2, ensure_ascii=False))
    elif a.markdown:
        print(f"| Arm | Median ms | Gates |\n|---|---:|:---:|\n| control_1 | {rep['control_1']['median_ms']} | {rep['control_1']['gates_ok']} |\n| candidate | {rep['candidate']['median_ms']} | {rep['candidate']['gates_ok']} |\n| control_2 | {rep['control_2']['median_ms']} | {rep['control_2']['gates_ok']} |\n\nVerdict: **{ev['verdict'].upper()}** — {ev['reason']}")
    else:
        print(f"AGY Tune Bench ({a.mode}): [{ev['verdict'].upper()}] {ev['reason']}")
        print(f"  control_1={rep['control_1']['median_ms']}ms | candidate={rep['candidate']['median_ms']}ms | control_2={rep['control_2']['median_ms']}ms")
    return 0 if ev["verdict"] == "keep" else 1

if __name__ == "__main__":
    raise SystemExit(main())
