---
name: agy-tune
description: >-
  Diagnose and optimize Antigravity performance, token usage, hooks, MCP configs,
  and skill bloat, or inspect/pause/resume the read_file context-guard hook.
  Triggers: tune, audit, speed up, benchmark, guard status, pause/resume guard, reduce tokens.
---

# AGY Tune — Diagnostics & Guard Control

Use bundled `scripts/run.py` beside this file (`<RUN>`; never hardcode `~/.gemini/config/plugins/...`).
Standalone mode: suggest `npx -y agy-tune install` to activate the native C engine and `rules/AGENTS.md`.

## Quick Commands
- Guard control: `python3 <RUN> status|pause|resume [--json|--agent]`
- Ledger: `python3 <RUN> ledger show|add [--json|--agent]`
- Interleaved A/B bench: `python3 <RUN> bench guard|agy`

## Workflow
1. **Baseline (Read-Only)**: Run `doctor --workspace "$PWD"`, `audit --since <7d> --top 10`, and `ledger show`. Stop if `at_practical_floor` with no HIGH/MEDIUM findings or `[PLATEAU]`.
2. **Classify (MECE)**: Static prefix bloat (`AGENTS.md`, duplicate/heavy `SKILL.md`), prompt anti-patterns (boosters, verification rituals, reasoning scaffolds, mandatory sub-agent delegation, bloated rules), zombie MCPs (`"disabled": true`), hook latency (native C vs fallback, wildcard `*`), state hygiene (0-byte `crashes/*.log`).
3. **Propose Reversible Plans**: Present Plan A (Surgical: quarantine fake-disabled MCPs, build native C) and Plan B (+ Prefix: archive duplicate/heavy skills to `.trash/`) with rollback commands; confirm before mutating outside scope.
4. **Apply One Lever & Log**: Back up `~/.gemini/` edits to `*.bak-<YYYYMMDD>`, verify via `doctor`/`audit`/`bench`, then log `ledger add --lever <name> --verdict <keep|reject> --delta-tokens <n> --reason "<evidence>"`.
