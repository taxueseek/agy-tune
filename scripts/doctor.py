#!/usr/bin/env python3
"""Read-only Antigravity CLI (agy) environment doctor & optimization finder.

Checks:
  1. Fake-disabled MCP servers (`"disabled": true` still spawned by agy)
  2. Full static prefix token budget (rules + all skill roots incl. ~/.agents/skills & plugins)
  3. Hook health (native C binary compiled/freshness, ask-fallback, wildcard matcher="*")
  4. State hygiene (0-byte crash logs, log count, read-only disk summary)

Usage:
  python3 scripts/doctor.py [--workspace PATH] [--json | --agent]
"""

from __future__ import annotations

import argparse
import glob
import json
import os
import re
from pathlib import Path

SEVERITY_RANK = {"HIGH": 0, "MEDIUM": 1, "INFO": 2}
HEAVY_SKILL_TOKENS = 120
FLOOR_RULES_TOKENS = 400
FLOOR_SKILLS_TOKENS = 1500
FLOOR_HOOK_LATENCY_MS = 5
FLOOR_MCP_ZOMBIES = 0


def est_tokens(text: str) -> int:
    cjk = sum(1 for ch in text if "\u4e00" <= ch <= "\u9fff")
    other = len(text) - cjk
    return int(cjk * 0.75 + other * 0.28)


def gemini_home() -> Path:
    return Path(os.environ.get("AGY_HOME") or (Path.home() / ".gemini")).expanduser()


def agents_home() -> Path:
    return Path(os.environ.get("AGY_AGENTS_HOME") or (Path.home() / ".agents")).expanduser()


def _discover_skill_files(root: Path) -> list[Path]:
    """Discover SKILL.md files up to 2 levels deep, following directory symlinks safely."""
    if not root.is_dir():
        return []
    found: list[Path] = []
    seen_dirs: set[str] = set()

    def _scan(cur: Path, depth: int) -> None:
        try:
            real_dir = os.path.realpath(cur)
        except OSError:
            return
        if real_dir in seen_dirs:
            return
        seen_dirs.add(real_dir)
        direct = cur / "SKILL.md"
        if direct.is_file():
            found.append(direct)
            return
        if depth >= 2:
            return
        try:
            entries = sorted(cur.iterdir(), key=lambda p: p.name)
        except OSError:
            return
        for entry in entries:
            if entry.name.startswith(".") or entry.name == "node_modules":
                continue
            if entry.is_dir():
                _scan(entry, depth + 1)

    _scan(root, 0)
    return found


def check_mcp_configs(ghome: Path) -> list[dict]:
    findings: list[dict] = []
    for rel in ("config/mcp_config.json", "antigravity/mcp_config.json"):
        cfg = ghome / rel
        if not cfg.is_file():
            continue
        try:
            data = json.loads(cfg.read_text(encoding="utf-8"))
        except Exception:
            continue
        servers = data.get("mcpServers") or {}
        for name, spec in servers.items():
            if isinstance(spec, dict) and spec.get("disabled") is True:
                findings.append({
                    "severity": "HIGH",
                    "category": "mcp",
                    "message": f"Fake-disabled MCP '{name}' in {rel} (agy still spawns disabled stdio servers).",
                    "fix": f"Move '{name}' to mcp_config.disabled.json and remove it from {rel}.",
                    "impact_tokens_est": 0,
                    "impact_ms_est": 300,
                    "risk": "SAFE_REVERSIBLE",
                })
    return findings


def check_prefix_budget(ghome: Path, workspace: Path | None) -> tuple[dict, list[dict]]:
    findings: list[dict] = []
    rule_paths = [
        Path.home() / "AGENTS.md",
        ghome / "GEMINI.md",
    ]
    if workspace:
        rule_paths.extend([workspace / "AGENTS.md", workspace / "GEMINI.md"])
    for p in sorted(glob.glob(str(ghome / "config/plugins/*/rules/*.md"))):
        rule_paths.append(Path(p))

    seen_real: set[str] = set()
    rules_bytes = rules_tokens = 0
    for rp in rule_paths:
        if not rp.is_file():
            continue
        real = os.path.realpath(rp)
        if real in seen_real:
            continue
        seen_real.add(real)
        txt = rp.read_text(encoding="utf-8", errors="ignore")
        rules_bytes += len(txt.encode("utf-8"))
        rules_tokens += est_tokens(txt)

    skill_roots: list[tuple[str, Path]] = []
    if workspace:
        skill_roots.append(("workspace:.agents/skills", workspace / ".agents/skills"))
    skill_roots.extend([
        ("global:~/.agents/skills", agents_home() / "skills"),
        ("global:~/.gemini/skills", ghome / "skills"),
        ("global:~/.gemini/config/skills", ghome / "config/skills"),
        ("cli:~/.gemini/antigravity-cli/skills", ghome / "antigravity-cli/skills"),
    ])
    for p in sorted(glob.glob(str(ghome / "config/plugins/*/skills"))):
        p_path = Path(p)
        skill_roots.append((f"plugin:{p_path.parent.name}", p_path))

    seen_names: dict[str, tuple[str, str]] = {}
    duplicates: list[dict] = []
    skill_items: list[dict] = []
    root_counts: dict[str, int] = {}

    for label, root in skill_roots:
        mds = _discover_skill_files(root)
        if mds:
            root_counts[label] = len(mds)
        for md in mds:
            try:
                txt = md.read_text(encoding="utf-8", errors="ignore")
            except OSError:
                continue
            m = re.match(r"^---\s*\n(.*?)\n---", txt, re.S)
            fm = m.group(1) if m else txt[:400]
            nm = re.search(r"^name:\s*(.+)$", fm, re.M)
            name = nm.group(1).strip().strip("\"'") if nm else md.parent.name
            dm = re.search(r"^description:\s*(.*?)(?=^[a-zA-Z0-9_-]+:|\Z)", fm, re.M | re.S)
            desc = dm.group(1).strip() if dm else ""
            entry = f"- {name} ({md}): {desc}"
            tok = est_tokens(entry)
            real_md = os.path.realpath(md)
            if name in seen_names:
                kept_label, kept_real = seen_names[name]
                dup_kind = "symlink_same_target" if kept_real == real_md else "name_collision"
                duplicates.append({
                    "name": name,
                    "kind": dup_kind,
                    "kept": kept_label,
                    "duplicate": label,
                    "tokens": tok,
                })
            else:
                seen_names[name] = (label, real_md)
                skill_items.append({
                    "name": name,
                    "source": label,
                    "tokens": tok,
                    "bytes": len(entry.encode("utf-8")),
                })

    skills_tokens = sum(x["tokens"] for x in skill_items)
    heavy_desc = [x for x in skill_items if x["tokens"] > HEAVY_SKILL_TOKENS]
    same_target_dups = [d for d in duplicates if d["kind"] == "symlink_same_target"]
    collision_dups = [d for d in duplicates if d["kind"] == "name_collision"]

    if same_target_dups:
        dup_tok = sum(d["tokens"] for d in same_target_dups)
        findings.append({
            "severity": "MEDIUM",
            "category": "skills",
            "message": f"Found {len(same_target_dups)} redundant symlink duplicate(s) pointing to the same SKILL.md target.",
            "fix": "Move redundant skill symlinks to .trash/ and keep a single discovery root per skill.",
            "impact_tokens_est": dup_tok,
            "impact_ms_est": 0,
            "risk": "SAFE_REVERSIBLE",
        })
    if collision_dups:
        findings.append({
            "severity": "MEDIUM",
            "category": "skills",
            "message": f"Found {len(collision_dups)} skill name collision(s) across different SKILL.md files.",
            "fix": "Inspect colliding skill paths and archive unused copies to .trash/.",
            "impact_tokens_est": sum(d["tokens"] for d in collision_dups),
            "impact_ms_est": 0,
            "risk": "REVIEW",
        })
    if skills_tokens > 15000 or len(skill_items) > 80:
        findings.append({
            "severity": "HIGH",
            "category": "skills",
            "message": (
                f"Skill frontmatter totals ~{skills_tokens} tokens/turn across {len(skill_items)} unique skills "
                f"(high risk of hitting agy context budget limits and paying compounding prefix tax)."
            ),
            "fix": "Archive low-frequency skills out of active roots (~/.agents/skills) or shorten verbose descriptions.",
            "impact_tokens_est": max(0, skills_tokens - 5000),
            "impact_ms_est": 0,
            "risk": "REVIEW",
        })
    elif skills_tokens > 5000:
        findings.append({
            "severity": "MEDIUM",
            "category": "skills",
            "message": f"Skill frontmatter consumes ~{skills_tokens} tokens/turn across {len(skill_items)} skills.",
            "fix": "Disable unused plugins, collapse flattened router sub-skills, or archive low-frequency skills.",
            "impact_tokens_est": skills_tokens - 3000,
            "impact_ms_est": 0,
            "risk": "REVIEW",
        })
    if heavy_desc:
        findings.append({
            "severity": "INFO",
            "category": "skills",
            "message": f"{len(heavy_desc)} skill(s) exceed {HEAVY_SKILL_TOKENS} tokens in frontmatter description alone.",
            "fix": "Trim verbose SKILL.md descriptions (keep trigger criteria concise, move details into body).",
            "impact_tokens_est": sum(x["tokens"] - 80 for x in heavy_desc),
            "impact_ms_est": 0,
            "risk": "REVIEW",
        })

    summary = {
        "rules_bytes": rules_bytes,
        "rules_tokens_est": rules_tokens,
        "unique_skills": len(skill_items),
        "skills_tokens_est": skills_tokens,
        "skill_roots": root_counts,
        "duplicate_skills": duplicates,
        "heavy_desc_count": len(heavy_desc),
        "top_heavy_skills": sorted(skill_items, key=lambda x: x["tokens"], reverse=True)[:5],
    }
    return summary, findings


def check_hooks(ghome: Path, plugin_root: Path) -> list[dict]:
    findings: list[dict] = []
    native_bin = plugin_root / "bin/context-guard"
    c_src = plugin_root / "scripts/context_guard.c"
    if not (native_bin.is_file() and os.access(native_bin, os.X_OK)):
        findings.append({
            "severity": "INFO",
            "category": "hooks",
            "message": "agy-tune context-guard is running in Python fallback mode (~25-80ms).",
            "fix": f"Run '{plugin_root}/scripts/build-native.sh' to compile the ~4.5ms native C binary.",
            "impact_tokens_est": 0,
            "impact_ms_est": 50,
            "risk": "SAFE_REVERSIBLE",
        })
    elif c_src.is_file() and native_bin.stat().st_mtime < c_src.stat().st_mtime:
        findings.append({
            "severity": "MEDIUM",
            "category": "hooks",
            "message": "bin/context-guard is older than scripts/context_guard.c (running stale hook logic).",
            "fix": f"Rebuild native guard: '{plugin_root}/scripts/build-native.sh'",
            "impact_tokens_est": 0,
            "impact_ms_est": 0,
            "risk": "SAFE_REVERSIBLE",
        })

    hook_files = [ghome / "config/hooks.json"]
    for p in sorted(glob.glob(str(ghome / "config/plugins/*/hooks.json"))):
        hook_files.append(Path(p))

    found_ask_fallback = False
    wildcard_hooks: list[str] = []
    for hf in hook_files:
        if not hf.is_file():
            continue
        try:
            hdata = json.loads(hf.read_text(encoding="utf-8", errors="ignore"))
        except Exception:
            continue
        if not isinstance(hdata, dict):
            continue
        for group_name, group in hdata.items():
            if not isinstance(group, dict) or group.get("enabled") is False:
                continue
            for entry in group.get("PreToolUse") or []:
                if not isinstance(entry, dict):
                    continue
                matcher = str(entry.get("matcher") or "").strip()
                if matcher in ("", "*", ".*"):
                    wildcard_hooks.append(f"{hf.parent.name}/{group_name}")
                for h in entry.get("hooks") or []:
                    cmd = str(h.get("command") or "") if isinstance(h, dict) else ""
                    if '{"decision":"ask"}' in cmd and "else" in cmd:
                        found_ask_fallback = True

    if found_ask_fallback:
        findings.append({
            "severity": "MEDIUM",
            "category": "hooks",
            "message": "Global hooks.json falls back to {\"decision\":\"ask\"} in an else branch, which can interfere with non-turbo permissions.",
            "fix": "Change the fallback branch in ~/.gemini/config/hooks.json to return '{}'.",
            "impact_tokens_est": 0,
            "impact_ms_est": 0,
            "risk": "SAFE_REVERSIBLE",
        })
    if wildcard_hooks:
        findings.append({
            "severity": "INFO",
            "category": "hooks",
            "message": f"Wildcard PreToolUse matcher ('*'/'') active in {', '.join(wildcard_hooks)} (fires on every tool call).",
            "fix": "Narrow the hook matcher to specific tool names (e.g. 'read_file' or 'run_command').",
            "impact_tokens_est": 0,
            "impact_ms_est": 20 * len(wildcard_hooks),
            "risk": "REVIEW",
        })
    return findings


def check_state_hygiene(ghome: Path) -> tuple[dict, list[dict]]:
    findings: list[dict] = []
    cli_dir = ghome / "antigravity-cli"
    crashes_dir = cli_dir / "crashes"
    zero_crashes = 0
    if crashes_dir.is_dir():
        for p in crashes_dir.glob("*.log"):
            try:
                if p.stat().st_size == 0:
                    zero_crashes += 1
            except OSError:
                pass
    if zero_crashes >= 5:
        findings.append({
            "severity": "INFO",
            "category": "state",
            "message": f"{zero_crashes} empty (0-byte) crash placeholder logs in antigravity-cli/crashes/.",
            "fix": "Clean empty placeholders: find ~/.gemini/antigravity-cli/crashes -name '*.log' -size 0 -delete",
            "impact_tokens_est": 0,
            "impact_ms_est": 0,
            "risk": "SAFE_REVERSIBLE",
        })

    log_dir = cli_dir / "log"
    log_count = len(list(log_dir.glob("cli-*.log"))) if log_dir.is_dir() else 0
    return {"zero_byte_crashes": zero_crashes, "log_files": log_count}, findings


def compute_floors(
    prefix_summary: dict,
    mcp_findings: list[dict],
    hook_findings: list[dict],
) -> dict:
    """Compute practical lower bounds (floors) and reclaimable headroom before tuning."""
    rules_cur = int(prefix_summary.get("rules_tokens_est") or 0)
    skills_cur = int(prefix_summary.get("skills_tokens_est") or 0)
    total_cur = rules_cur + skills_cur
    total_floor = FLOOR_RULES_TOKENS + FLOOR_SKILLS_TOKENS

    def _entry(current: int, floor: int) -> dict:
        reclaimable = max(0, current - floor)
        headroom_pct = round((reclaimable / current) * 100.0, 1) if current > 0 else 0.0
        return {
            "current": current,
            "floor": floor,
            "reclaimable": reclaimable,
            "headroom_pct": headroom_pct,
        }

    hook_extra_ms = sum(int(f.get("impact_ms_est") or 0) for f in hook_findings)
    hook_cur_ms = FLOOR_HOOK_LATENCY_MS + hook_extra_ms
    mcp_zombies = len(mcp_findings)

    rules_b = _entry(rules_cur, FLOOR_RULES_TOKENS)
    skills_b = _entry(skills_cur, FLOOR_SKILLS_TOKENS)
    total_b = _entry(total_cur, total_floor)
    hook_b = _entry(hook_cur_ms, FLOOR_HOOK_LATENCY_MS)
    mcp_b = _entry(mcp_zombies, FLOOR_MCP_ZOMBIES)

    at_floor = (
        rules_b["reclaimable"] == 0
        and skills_b["reclaimable"] == 0
        and hook_b["reclaimable"] == 0
        and mcp_b["reclaimable"] == 0
    )
    return {
        "rules_tokens": rules_b,
        "skills_tokens": skills_b,
        "total_prefix_tokens": total_b,
        "hook_latency_ms": hook_b,
        "mcp_zombies": mcp_b,
        "at_practical_floor": at_floor,
    }


def sort_findings(findings: list[dict]) -> list[dict]:
    return sorted(
        findings,
        key=lambda f: (
            SEVERITY_RANK.get(f.get("severity", "INFO"), 9),
            -(f.get("impact_tokens_est") or 0),
            -(f.get("impact_ms_est") or 0),
        ),
    )


def main() -> int:
    parser = argparse.ArgumentParser(description="Diagnose Antigravity CLI performance & token bloat.")
    parser.add_argument("--workspace", default=os.getcwd(), help="Workspace directory to inspect")
    parser.add_argument("--json", action="store_true", dest="as_json", help="Emit full JSON output")
    parser.add_argument("--agent", action="store_true", dest="as_agent", help="Emit compact JSON for agent consumption")
    args = parser.parse_args()

    ghome = gemini_home()
    workspace = Path(args.workspace).resolve() if args.workspace else None
    plugin_root = Path(__file__).resolve().parent.parent

    findings: list[dict] = []
    mcp_findings = check_mcp_configs(ghome)
    findings.extend(mcp_findings)
    prefix_summary, prefix_findings = check_prefix_budget(ghome, workspace)
    findings.extend(prefix_findings)
    hook_findings = check_hooks(ghome, plugin_root)
    findings.extend(hook_findings)
    state_summary, state_findings = check_state_hygiene(ghome)
    findings.extend(state_findings)
    findings = sort_findings(findings)
    floors = compute_floors(prefix_summary, mcp_findings, hook_findings)

    if args.as_agent:
        compact = {
            "metrics": {
                "rules_tokens_est": prefix_summary["rules_tokens_est"],
                "skills_tokens_est": prefix_summary["skills_tokens_est"],
                "unique_skills": prefix_summary["unique_skills"],
                "duplicate_skills": len(prefix_summary["duplicate_skills"]),
                "heavy_desc_count": prefix_summary["heavy_desc_count"],
                "zero_byte_crashes": state_summary["zero_byte_crashes"],
            },
            "floors": {
                "total_prefix_reclaimable_tok": floors["total_prefix_tokens"]["reclaimable"],
                "total_prefix_headroom_pct": floors["total_prefix_tokens"]["headroom_pct"],
                "hook_reclaimable_ms": floors["hook_latency_ms"]["reclaimable"],
                "mcp_zombies": floors["mcp_zombies"]["current"],
                "at_practical_floor": floors["at_practical_floor"],
            },
            "top_proposals": [
                {
                    "severity": f["severity"],
                    "category": f["category"],
                    "impact_tokens_est": f.get("impact_tokens_est", 0),
                    "impact_ms_est": f.get("impact_ms_est", 0),
                    "risk": f.get("risk", "REVIEW"),
                    "message": f["message"],
                    "fix": f["fix"],
                }
                for f in findings[:6]
            ],
            "top_heavy_skills": prefix_summary["top_heavy_skills"],
        }
        print(json.dumps(compact, ensure_ascii=False, separators=(",", ":")))
        return 0

    report = {
        "gemini_home": str(ghome),
        "workspace": str(workspace) if workspace else None,
        "prefix": prefix_summary,
        "floors": floors,
        "state": state_summary,
        "findings": findings,
    }

    if args.as_json:
        print(json.dumps(report, indent=2, ensure_ascii=False))
        return 0

    print("AGY Tune Doctor Report")
    print("=" * 60)
    print(f"Rules prefix   : ~{prefix_summary['rules_tokens_est']} tok ({prefix_summary['rules_bytes']} B)")
    print(
        f"Skills prefix  : ~{prefix_summary['skills_tokens_est']} tok "
        f"({prefix_summary['unique_skills']} unique, {len(prefix_summary['duplicate_skills'])} duplicates, "
        f"{prefix_summary['heavy_desc_count']} heavy >{HEAVY_SKILL_TOKENS}tok)"
    )
    if prefix_summary["skill_roots"]:
        roots_str = ", ".join(f"{k}={v}" for k, v in prefix_summary["skill_roots"].items())
        print(f"Skill roots    : {roots_str}")
    print(f"State hygiene  : {state_summary['log_files']} cli logs, {state_summary['zero_byte_crashes']} empty crash logs")
    tp = floors["total_prefix_tokens"]
    hl = floors["hook_latency_ms"]
    mz = floors["mcp_zombies"]
    print(
        f"Floors/headroom: prefix ~{tp['current']}/{tp['floor']} tok "
        f"(reclaimable ~{tp['reclaimable']} tok, {tp['headroom_pct']}%), "
        f"hook ~{hl['current']}/{hl['floor']} ms, zombie MCP {mz['current']}/{mz['floor']}"
    )
    if floors["at_practical_floor"] and not any(f.get("severity") in ("HIGH", "MEDIUM") for f in findings):
        print("Tuning status  : [AT PRACTICAL FLOOR] Further micro-tuning yields diminishing returns.")
    print(f"\nProposals ({len(findings)}, ranked by severity & impact):")
    if not findings:
        print("  [OK] No actionable issues detected.")
    for f in findings:
        impacts = []
        if f.get("impact_tokens_est"):
            impacts.append(f"~{f['impact_tokens_est']} tok/turn")
        if f.get("impact_ms_est"):
            impacts.append(f"~{f['impact_ms_est']} ms")
        tag = f" [{' | '.join(impacts)}]" if impacts else ""
        print(f"  [{f['severity']}] ({f['category']}, {f.get('risk', 'REVIEW')}){tag} {f['message']}")
        print(f"         Fix: {f['fix']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
