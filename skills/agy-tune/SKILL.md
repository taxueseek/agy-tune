---
name: agy-tune
description: >-
  Diagnose and optimize Antigravity CLI (agy) performance, token usage, hooks,
  MCP configs, and skill bloat. Use when asked to tune, audit, speed up, or
  reduce token consumption in Antigravity / agy, or to check why agy is slow,
  bloated, or spawning idle MCP processes.
---

# AGY Tune — Antigravity Environment Diagnostics & Optimization

Use this skill to inspect the user's Antigravity CLI (`agy`) environment with
real data, pinpoint bottlenecks using MECE + Occam's Razor, and apply safe,
reversible optimizations without changing native UX or degrading capabilities.

## Workflow

### Step 1: Collect Baseline Metrics (Read-Only)

Run the bundled diagnostic scripts (paths are relative to this plugin root;
locate the plugin directory via `~/.gemini/config/plugins/agy-tune` or the path
of this `SKILL.md`):

```bash
python3 <plugin_dir>/scripts/doctor.py --workspace "$PWD"
python3 <plugin_dir>/scripts/audit_context_bloat.py --since "$(date -v-7d +%Y-%m-%d 2>/dev/null || date -d '7 days ago' +%Y-%m-%d)" --top 10
```

Optionally capture a minimal end-to-end token baseline:

```bash
agy -p "Reply OK only without calling tools." --effort low --output-format json
```

### Step 2: Classify Findings (MECE)

Group every finding with concrete numbers:

1. **Static Prefix Bloat**: Total bytes/tokens of `AGENTS.md` rules, global + workspace `SKILL.md` frontmatter, duplicate skill symlinks, flattened sub-skills duplicating a router skill, and unused enabled plugins.
2. **Zombie / Fake-Disabled MCP Servers**: Entries in `~/.gemini/config/mcp_config.json` with `"disabled": true` that `agy` still spawns as idle background processes (and logs `signal: terminated` on exit).
3. **Hook Latency & Blind Spots**: Whether `agy-tune` is running in Python fallback mode instead of the compiled native C binary (`./scripts/build-native.sh`), or whether third-party `PreToolUse` hooks use `matcher: "*"` / misconfigured fallback responses.
4. **Session Bloat & State Hygiene**: First-edit context median/p90, parallel `read_file > 3` rate, unbounded `> 200`-line reads, and 0-byte `crashes/*.log` placeholders (never auto-delete user session data in `conversations/` or `brain/`).

### Step 3: Propose 2–3 Concrete Plans Before Mutating

Present small, reversible options with quantified expected gains, risks, and rollback commands:
- **Plan A (Surgical Fixes)**: Move fake-disabled MCP entries out to `mcp_config.disabled.json`, disable unused plugins, build native C `context-guard` (`./scripts/build-native.sh`).
- **Plan B (Surgical + Prefix Hygiene)**: Plan A + remove duplicate skill symlinks and redundant flattened copies of router sub-skills (backup to `.trash/` first).

Wait for user confirmation before modifying files outside the current task scope.

### Step 4: Apply Safely & Verify Before/After

- Back up any edited file under `~/.gemini/` to `*.bak-<YYYYMMDD>` before editing.
- Move removed symlinks/directories to `.trash/` instead of deleting permanently.
- Re-run `doctor.py`, benchmark hook latency, and run an `agy -p --output-format json` check to report before/after numbers honestly (including anything not verified).
