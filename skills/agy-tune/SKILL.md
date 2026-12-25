---
name: agy-tune
description: >-
  Diagnose and optimize Antigravity performance, token usage, hooks, MCP configs,
  storage hygiene, and skill bloat, or inspect/pause/resume the runtime guard hooks.
  Triggers: tune, audit, speed up, benchmark, guard status, pause/resume guard, reduce tokens.
---

# AGY Tune — Diagnostics & Guard Control

Use bundled `scripts/run.sh` beside this file (`<RUN>`; zero-Python native C entrypoint, ~2–5 ms).

## Quick Commands
- One-shot baseline: `sh <RUN> check --workspace "$PWD" --since 7d --agent`
- Guard control: `sh <RUN> status|pause|resume [--json|--agent]`
- Doctor extras: `sh <RUN> doctor --workspace "$PWD" --storage [--surface cli|app|ide|all]|--skill-roi|--clean-safe [--json]`
- Ledger / bench / compact: `sh <RUN> ledger show|add` | `bench guard|agy` | `compact --dry-run|--enable|--disable`

## Workflow
1. **Baseline (Read-Only)**: Run `sh <RUN> check --workspace "$PWD" --since 7d --agent`. Stop if `at_practical_floor` with no HIGH/MEDIUM findings or `[PLATEAU]`.
2. **Classify (MECE)**: Static prefix bloat (`AGENTS.md`, duplicate/heavy `SKILL.md`), prompt anti-patterns, zombie or stale-disabled MCPs, hook latency/coexistence (`agy-fast`/`rtk`), latency/turn waste (single-tool/readonly-shell/solo-UI), and Antigravity storage hygiene.
3. **Propose Reversible Plans**: Present Plan A (Surgical: quarantine fake-disabled MCPs, remove stale disabled MCP caches, rebuild native C, clean stale logs) and Plan B (+ Prefix: switch `agy-fast` to compact rules, archive low-ROI skills to `.trash/`) with rollback commands; confirm before mutating outside scope.
4. **Apply One Lever & Log**: Back up `~/.gemini/` edits to `*.bak-<YYYYMMDD>`, verify via `check`/`bench`, then log `sh <RUN> ledger add --lever <name> --verdict <keep|reject> --delta-tokens <n> --reason "<evidence>"`.
