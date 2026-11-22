#!/usr/bin/env python3
"""Read-only Antigravity CLI (agy) environment doctor & optimization finder.

Checks:
  1. Fake-disabled MCP servers (`"disabled": true` still spawned by agy)
  2. Static prefix token budget (rules + skills frontmatter + duplicates)
  3. Hook health (native C binary compiled vs Python fallback, bad fallback)
  4. State hygiene (0-byte crash logs, log count, read-only disk summary)

Usage:
  python3 scripts/doctor.py [--workspace PATH] [--json]
"""

from __future__ import annotations

import argparse
import glob
import json
import os
import re
from pathlib import Path


def est_tokens(text: str) -> int:
    cjk = sum(1 for ch in text if "\u4e00" <= ch <= "\u9fff")
    other = len(text) - cjk
    return int(cjk * 0.75 + other * 0.28)


def gemini_home() -> Path:
    return Path(os.environ.get("AGY_HOME") or (Path.home() / ".gemini")).expanduser()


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
        ("global:~/.gemini/skills", ghome / "skills"),
        ("global:~/.gemini/config/skills", ghome / "config/skills"),
        ("cli:~/.gemini/antigravity-cli/skills", ghome / "antigravity-cli/skills"),
    ])

    seen_names: dict[str, str] = {}
    duplicates: list[dict] = []
    skill_items: list[dict] = []
    for label, root in skill_roots:
        if not root.is_dir():
            continue
        for md in sorted(root.glob("**/SKILL.md")):
            txt = md.read_text(encoding="utf-8", errors="ignore")
            m = re.match(r"^---\s*\n(.*?)\n---", txt, re.S)
            fm = m.group(1) if m else txt[:400]
            nm = re.search(r"^name:\s*(.+)$", fm, re.M)
            name = nm.group(1).strip().strip("\"'") if nm else md.parent.name
            dm = re.search(r"^description:\s*(.*?)(?=^[a-zA-Z0-9_-]+:|\Z)", fm, re.M | re.S)
            desc = dm.group(1).strip() if dm else ""
            entry = f"- {name} ({md}): {desc}"
            tok = est_tokens(entry)
            if name in seen_names:
                duplicates.append({"name": name, "kept": seen_names[name], "duplicate": label})
            else:
                seen_names[name] = label
                skill_items.append({"name": name, "source": label, "tokens": tok, "bytes": len(entry.encode("utf-8"))})

    skills_tokens = sum(x["tokens"] for x in skill_items)
    if duplicates:
        findings.append({
            "severity": "MEDIUM",
            "category": "skills",
            "message": f"Found {len(duplicates)} duplicate skill name(s) across discovery roots.",
            "fix": "Move duplicate symlinks/copies to .trash/ and keep a single source of truth.",
        })
    if skills_tokens > 5000:
        findings.append({
            "severity": "MEDIUM",
            "category": "skills",
            "message": f"Skill frontmatter consumes ~{skills_tokens} tokens/turn across {len(skill_items)} skills.",
            "fix": "Disable unused plugins, collapse flattened router sub-skills, or archive low-frequency workspace skills.",
        })

    summary = {
        "rules_bytes": rules_bytes,
        "rules_tokens_est": rules_tokens,
        "unique_skills": len(skill_items),
        "skills_tokens_est": skills_tokens,
        "duplicate_skills": duplicates,
        "top_heavy_skills": sorted(skill_items, key=lambda x: x["tokens"], reverse=True)[:5],
    }
    return summary, findings


def check_hooks(ghome: Path, plugin_root: Path) -> list[dict]:
    findings: list[dict] = []
    native_bin = plugin_root / "bin/context-guard"
    if not (native_bin.is_file() and os.access(native_bin, os.X_OK)):
        findings.append({
            "severity": "INFO",
            "category": "hooks",
            "message": "agy-tune context-guard is running in Python fallback mode (~25-80ms).",
            "fix": f"Run '{plugin_root}/scripts/build-native.sh' to compile the ~7ms native C binary.",
        })

    hooks_file = ghome / "config/hooks.json"
    if hooks_file.is_file():
        try:
            hdata = json.loads(hooks_file.read_text(encoding="utf-8", errors="ignore"))
        except Exception:
            hdata = {}
        found_ask_fallback = False
        for group in hdata.values() if isinstance(hdata, dict) else []:
            if not isinstance(group, dict):
                continue
            for entry in group.get("PreToolUse") or []:
                for h in (entry.get("hooks") or []) if isinstance(entry, dict) else []:
                    cmd = str(h.get("command") or "") if isinstance(h, dict) else ""
                    if '{"decision":"ask"}' in cmd and "else" in cmd:
                        found_ask_fallback = True
        if found_ask_fallback:
            findings.append({
                "severity": "MEDIUM",
                "category": "hooks",
                "message": "Global hooks.json falls back to {\"decision\":\"ask\"} in an else branch, which can interfere with non-turbo permissions.",
                "fix": "Change the fallback branch in ~/.gemini/config/hooks.json to return '{}'.",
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
        })

    log_dir = cli_dir / "log"
    log_count = len(list(log_dir.glob("cli-*.log"))) if log_dir.is_dir() else 0
    return {"zero_byte_crashes": zero_crashes, "log_files": log_count}, findings


def main() -> int:
    parser = argparse.ArgumentParser(description="Diagnose Antigravity CLI performance & token bloat.")
    parser.add_argument("--workspace", default=os.getcwd(), help="Workspace directory to inspect")
    parser.add_argument("--json", action="store_true", dest="as_json", help="Emit JSON output")
    args = parser.parse_args()

    ghome = gemini_home()
    workspace = Path(args.workspace).resolve() if args.workspace else None
    plugin_root = Path(__file__).resolve().parent.parent

    findings: list[dict] = []
    findings.extend(check_mcp_configs(ghome))
    prefix_summary, prefix_findings = check_prefix_budget(ghome, workspace)
    findings.extend(prefix_findings)
    findings.extend(check_hooks(ghome, plugin_root))
    state_summary, state_findings = check_state_hygiene(ghome)
    findings.extend(state_findings)

    report = {
        "gemini_home": str(ghome),
        "workspace": str(workspace) if workspace else None,
        "prefix": prefix_summary,
        "state": state_summary,
        "findings": findings,
    }

    if args.as_json:
        print(json.dumps(report, indent=2, ensure_ascii=False))
        return 0

    print("AGY Tune Doctor Report")
    print("=" * 60)
    print(f"Rules prefix   : ~{prefix_summary['rules_tokens_est']} tok ({prefix_summary['rules_bytes']} B)")
    print(f"Skills prefix  : ~{prefix_summary['skills_tokens_est']} tok ({prefix_summary['unique_skills']} unique, {len(prefix_summary['duplicate_skills'])} duplicates)")
    print(f"State hygiene  : {state_summary['log_files']} cli logs, {state_summary['zero_byte_crashes']} empty crash logs")
    print(f"\nFindings ({len(findings)}):")
    if not findings:
        print("  [OK] No actionable issues detected.")
    for f in findings:
        print(f"  [{f['severity']}] ({f['category']}) {f['message']}")
        print(f"         Fix: {f['fix']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
