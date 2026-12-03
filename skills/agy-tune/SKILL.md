---
name: agy-tune
description: >-
  Diagnose and optimize Antigravity (CLI & Desktop) performance, token usage,
  hooks, MCP configs, and skill bloat, or inspect/pause/resume the read_file
  context-guard hook. Use when asked to tune, audit, speed up, benchmark, check
  guard status, pause/resume context-guard, or reduce token consumption in Antigravity.
---

# AGY Tune — Environment Diagnostics & Guard Control

Use the bundled self-locating `scripts/run.py` beside this `SKILL.md` (`<RUN>` below; never hardcode `~/.gemini/config/plugins/...`).

> **Standalone Skill Mode (`skills.sh`)**: Without the full plugin under `~/.gemini/config/plugins/agy-tune`, suggest `npx -y agy-tune install` to activate the native C guard and `rules/AGENTS.md`.

## Quick Control & Evidence

- Guard status / pause / resume: `python3 <RUN> status` (`--json` / `--agent`), `pause`, `resume`
- Experiment ledger (check before tuning): `python3 <RUN> ledger show` (`--json` / `--agent`)
- Interleaved A/B benchmark with gates: `python3 <RUN> bench guard` or `bench agy`

## Diagnostic & Optimization Workflow

### Step 1: Floors & Baseline First (Read-Only)

```bash
python3 <RUN> doctor --workspace "$PWD"
python3 <RUN> audit --since "$(date -v-7d +%Y-%m-%d 2>/dev/null || date -d '7 days ago' +%Y-%m-%d)" --top 10
python3 <RUN> ledger show
```

Check `doctor` **Floors/headroom** first: if `at_practical_floor` is true with no HIGH/MEDIUM findings (or `ledger show` flags `[PLATEAU]` after 3 consecutive rejects), stop micro-tuning.

### Step 2: Classify Findings (MECE)

1. **Static Prefix Bloat**: `AGENTS.md` rules, global + workspace `SKILL.md` frontmatter, duplicate symlinks, flattened router sub-skills, unused plugins.
2. **Zombie MCP Servers**: `"disabled": true` entries in `mcp_config.json` still spawned by `agy`.
3. **Hook Latency & Guard Health**: Native C vs Python fallback (`status` / `build-native.sh`), wildcard `matcher: "*"` hooks, clamp/deny counts.
4. **Session Bloat & State Hygiene**: First-edit median/p90, trend delta, parallel `read_file > 3` rate, unbounded reads, 0-byte `crashes/*.log` (never auto-delete user sessions).

### Step 3: Propose 2–3 Reversible Plans Before Mutating

Present quantified gains, risks, and rollback commands:
- **Plan A (Surgical)**: Move fake-disabled MCPs to `mcp_config.disabled.json`, disable unused plugins, build native C guard.
- **Plan B (Surgical + Prefix)**: Plan A + move duplicate skill symlinks and redundant sub-skills to `.trash/`.

Wait for user confirmation before mutating files outside the current task scope.

### Step 4: Apply One Lever, Gate & Log to Ledger

- Back up edited `~/.gemini/` files to `*.bak-<YYYYMMDD>`; move removed items to `.trash/`.
- **One lever at a time**: verify with `doctor`, `audit` (check retry/reread regressions), or `bench guard` / `bench agy` (`control -> candidate -> control` with correctness gates).
- **Log every result (including rejects)**:
  `python3 <RUN> ledger add --lever "<name>" --verdict <keep|reject> --delta-tokens <n> --reason "<evidence>"`
