---
name: agy-tune
description: >-
  Diagnose and optimize Antigravity performance, token usage, hooks, MCP configs,
  and skill bloat, or inspect/pause/resume the read_file context-guard hook.
  Triggers: tune, audit, speed up, benchmark, guard status, pause/resume guard, reduce tokens.
---

# AGY Tune — Diagnostics & Guard Control

Use bundled `scripts/run.sh` beside this file (`<RUN>`; zero-Python native C entrypoint, ~2.5–5 ms).

## Quick Commands
- One-shot baseline: `sh <RUN> check --workspace "$PWD" --since 7d --agent`
- Guard control: `sh <RUN> status|pause|resume [--json|--agent]`
- Ledger / bench / compact / SSD: `sh <RUN> ledger show|add` | `bench guard|agy` | `compact --dry-run|--enable|--disable` | `ssd-audit [--clean-stale-logs]`

## Workflow
1. **Baseline (Read-Only)**: Run `sh <RUN> check --workspace "$PWD" --since 7d --agent`. Stop if `at_practical_floor` with no HIGH/MEDIUM findings or `[PLATEAU]`.
2. **Classify (MECE)**: Static prefix bloat (`AGENTS.md`, duplicate/heavy `SKILL.md`), prompt anti-patterns, zombie MCPs (`"disabled": true`), hook latency/overlap/wildcards, state hygiene (0-byte crashes, old logs, ghost plugins).
3. **Propose Reversible Plans**: Present Plan A (Surgical: quarantine fake-disabled MCPs, rebuild native C, clean ghost configs) and Plan B (+ Prefix: archive duplicate/heavy skills to `.trash/`) with rollback commands; confirm before mutating outside scope.
4. **Apply One Lever & Log**: Back up `~/.gemini/` edits to `*.bak-<YYYYMMDD>`, verify via `check`/`bench`, then log `sh <RUN> ledger add --lever <name> --verdict <keep|reject> --delta-tokens <n> --reason "<evidence>"`.
