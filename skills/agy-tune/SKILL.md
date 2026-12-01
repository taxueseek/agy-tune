---
name: agy-tune
description: >-
  Diagnose and optimize Antigravity (CLI & Desktop) performance, token usage,
  hooks, MCP configs, and skill bloat, or inspect/pause/resume the read_file
  context-guard hook. Use when asked to tune, audit, speed up, check guard
  status, pause/resume context-guard, or reduce token consumption in Antigravity.
---

# AGY Tune — Environment Diagnostics & Guard Control

Use the bundled self-locating entrypoint `scripts/run.py` inside this skill directory (resolve relative to this `SKILL.md`, never hardcode `~/.gemini/config/plugins/...`). Below, `<RUN>` is that absolute path.

> **Standalone Skill Mode (`skills.sh`)**: If only this skill is installed (without the full plugin under `~/.gemini/config/plugins/agy-tune`), suggest running `npx -y agy-tune install` to activate the native C `read_file` guard hook and anti-bloat `rules/AGENTS.md`.

## Quick Guard Control

- Inspect guard binary mode, pause state, and recent clamp/deny events:
  `python3 <RUN> status` (supports `--json` / `--agent`)
- Temporarily pause / resume `context-guard` without restarting the session:
  `python3 <RUN> pause` / `python3 <RUN> resume`

## Diagnostic & Optimization Workflow

### Step 1: Collect Baseline Metrics (Read-Only)

```bash
python3 <RUN> doctor --workspace "$PWD"
python3 <RUN> audit --since "$(date -v-7d +%Y-%m-%d 2>/dev/null || date -d '7 days ago' +%Y-%m-%d)" --top 10
```

Optionally capture a minimal end-to-end token baseline:

```bash
agy -p "Reply OK only without calling tools." --effort low --output-format json
```

### Step 2: Classify Findings (MECE)

Group every finding with concrete numbers:

1. **Static Prefix Bloat**: Total bytes/tokens of `AGENTS.md` rules, global + workspace `SKILL.md` frontmatter, duplicate skill symlinks, flattened sub-skills duplicating a router skill, and unused enabled plugins.
2. **Zombie / Fake-Disabled MCP Servers**: Entries in `~/.gemini/config/mcp_config.json` with `"disabled": true` that `agy` still spawns as idle background processes.
3. **Hook Latency & Guard Health**: Native C binary vs Python fallback (`status` / `./scripts/build-native.sh`), third-party `matcher: "*"` hooks, and recent clamp/deny counts.
4. **Session Bloat & State Hygiene**: First-edit context median/p90, period trend delta, parallel `read_file > 3` rate, unbounded `> 200`-line reads, and 0-byte `crashes/*.log` placeholders (never auto-delete user sessions in `conversations/` or `brain/`).

### Step 3: Propose 2–3 Concrete Plans Before Mutating

Present small, reversible options with quantified gains, risks, and rollback commands:
- **Plan A (Surgical Fixes)**: Move fake-disabled MCP entries to `mcp_config.disabled.json`, disable unused plugins, compile native C guard.
- **Plan B (Surgical + Prefix Hygiene)**: Plan A + remove duplicate skill symlinks and redundant flattened copies of router sub-skills (move to `.trash/` first).

Wait for user confirmation before mutating files outside the current task scope.

### Step 4: Apply Safely & Verify Before/After

- Back up edited files under `~/.gemini/` to `*.bak-<YYYYMMDD>` before modifying.
- Move removed symlinks/directories to `.trash/` instead of deleting permanently.
- Re-run `doctor` and `status`, and report before/after numbers honestly.
