# agy-tune

**English** | [中文](README.zh.md) | [日本語](README.ja.md)

**Unified native C99 (~2 ms) performance, token-saving, safety guardrail, and diagnostics plugin for Google Antigravity (`agy` CLI & Desktop).**

*Eliminate context bloat, fix cold-start exploration turns, guard `read_file` and `run_command` in ~2 ms, and run full environment + transcript diagnostics in ~8 ms — zero external dependencies.*

---

## What's New in v1.4.0

- **Single-Engine Native C99 Core (`bin/agy-tune`)**: Ported `doctor`, `ledger`, and a new 1-shot `check` (`doctor` + `audit` + `status` + `ledger`) into the unified C99 binary, cutting the 4-command diagnostic workflow from **111.4 ms -> 8.2 ms** (**13.6x faster**).
- **65% Smaller Script Layer**: Deleted 7 duplicated Python/shell mirror scripts (`context_guard.py`, `cmd_guard.py`, `session_start.py`, `audit_context_bloat.py`, `control.py`, `doctor.py`, `run-guard.sh`) and consolidated fallback into a single 130-line `scripts/fallback.py` + zero-fork `skills/agy-tune/scripts/run.sh`.
- **Fixed `SessionStart` Protojson Contract**: Now emits Antigravity's strict `{"injectSteps":[{"systemMessage":{"systemMessage":"..."}}]}` payload so cold sessions actually receive `[agy-tune snapshot]` instead of silently failing protojson deserialization.
- **Zero-Idle Hook Hygiene**: Merged 5 fragmented `hooks.json` entries into 1 active `agy-tune` group; disabled opt-in `Stop` auto-compact by default (`0 ms/turn` idle overhead until enabled via `compact --enable`); `post-compact` uses stdin `transcriptPath` (CLI / Antigravity 2.0 / IDE) and shortcuts via `stat` file size with zero 64 KB transcript reads on normal turns.
- **Hot-Path Micro-Optimizations**: Single-pass `scan_file_lb` (no double file open on clamp), fixed-size binary dedup ring (`read-cache-<uid>.bin`), and expanded `doctor` checks for ghost plugins and stacked `run_command` hooks.

---

## How It Works

```mermaid
flowchart LR
  Agent["Agent Session\n(CLI / Desktop)"] --> Rules["rules/AGENTS.md\n(CLI rg / Desktop Allowlist + Short Replies)"]
  Agent --> Hooks["hooks.json -> bin/agy-tune\n(Unified C99 ~2ms | fallback.py)"]
  Hooks --> SS["SessionStart\n(injectSteps snapshot <=800B)"]
  Hooks --> RG["PreToolUse: read_file\n(250L/32KB clamp, binary dedup)"]
  Hooks --> CG["PreToolUse: run_command\n(rm -rf / secrets / git / SQL)"]
  Hooks --> PC["PreInvocation: post-compact\n(stat shortcut -> 1-shot restore)"]
  User["User / run.sh"] --> Diag["check | doctor | audit\nstatus | pause | resume | ledger"]
```

1. **Anti-Bloat Rules (`rules/AGENTS.md`)**: Locate exact lines first (`rg -n` on CLI; allowlisted `grep -rn` / `git ls-files` on Desktop), read 150–200 line slices, batch commands, and reply conclusion-first.
2. **Unified Native C99 Engine (`bin/agy-tune`, symlinked as `bin/context-guard`)**:
   - `guard` (`read_file`): 250-line / 32 KB cap, single-pass scan, default `overwrite` 200-line auto-clamp, hashed session-scoped dedup cache (partial-overlap trimming, cleared on compaction), `<0.05 ms` `paused` sentinel.
   - `cmd-guard` (`run_command`): `deny` catastrophic `rm -rf` & secret printing (`.env`, SSH private keys, OAuth creds); `force_ask` force-push, push to `main`/`master`, `git reset --hard`/`clean -f`, `docker prune`, destructive SQL.
   - `session-start` & `post-compact`: strict `injectSteps` contract, `transcriptPath`-aware across CLI / Antigravity 2.0 / IDE.
3. **1-Shot Diagnostics & Control (`check`, `doctor`, `audit`, `ledger`, `bench`)**: Detect zombie MCPs, static prefix bloat, duplicate skills, unhobble prompt anti-patterns, ghost plugins, stacked hooks, and historical session bloat trends.

---

## Measured Impact (macOS arm64)

| Metric | Before | After (v1.4.0) | Delta |
| :--- | :--- | :--- | :--- |
| 4-command diagnostic workflow (`doctor`+`audit`+`status`+`ledger`) | 111.4 ms (`run.py`) | **8.2 ms** (`bin/agy-tune check`) / **10.9 ms** (`run.sh`) | **10.3x–13.6x faster** |
| Environment doctor (`doctor --workspace`) | 35.1 ms (`doctor.py`) | **8.6 ms** (`run.sh`) | **4.1x faster** |
| Guard status (`status`) | 15.6 ms (`run.py`) / 35.3 ms (`cli.js`) | **2.5 ms** (direct) / **5.7 ms** (`run.sh`) | **2.7x–14.0x faster** |
| `read_file` guard (interleaved A/B, 20 samples) | 27.6 ms (Python) | **2.3 ms** (Native C99) | **12.0x faster (-91.7%)** |
| Idle `Stop` hook (when `AGY_AUTO_COMPACT` is off) | 4.0 ms/turn | **0 ms/turn** (disabled until `compact --enable`) | **Eliminated** |
| Multi-file exploration peak context (A/B same prompt) | 79.9k tokens | **44.2k tokens** | **-44.8%** |
| Non-C script/test codebase (`scripts/*.py,js,sh` + `tests/`) | 2,942 lines | **1,024 lines** | **-65.2%** |

---

## Quick Install

> **Supported Platforms**: **macOS, Linux, and WSL**. Native Windows (cmd / PowerShell) is not currently supported.
>
> **Install Speed-Up**: Compiling the bundled zero-dependency C99 engine (`scripts/build-native.sh`, run automatically by `npx -y agy-tune install`) drops per-hook latency from `~26 ms` (Python fallback) to **`~2.2 ms`** (**10x+ faster**). If no C compiler is available, hooks fail-open to `scripts/fallback.py` automatically.

```bash
# Recommended: install plugin, compile native C99 engine (~2.2 ms), and enable
npx -y agy-tune install

# Or via Antigravity CLI (run build-native.sh once to unlock ~2.2 ms native speed)
agy plugin install https://github.com/taxueseek/agy-tune
sh ~/.gemini/config/plugins/agy-tune/scripts/build-native.sh
```

---

## Control & Diagnostics

```bash
# 1. One-shot baseline (doctor + audit + status + ledger in ~8-11 ms)
sh ~/.gemini/config/plugins/agy-tune/skills/agy-tune/scripts/run.sh check --workspace "$PWD" --since 7d --agent

# 2. Guard status, instant pause/resume, and safe state cleanup
npx -y agy-tune status
npx -y agy-tune pause && npx -y agy-tune resume
npx -y agy-tune doctor --workspace "$PWD" --clean-safe

# 3. Opt-in ACP auto-compact (disabled by default for 0ms Stop overhead)
npx -y agy-tune compact --dry-run
npx -y agy-tune compact --enable   # writes sentinel + enables Stop hook (no env var needed); --disable removes both

# 4. Interleaved A/B benchmark & experiment ledger
npx -y agy-tune bench guard --samples 20
npx -y agy-tune ledger show
```

---

## Environment Variables

| Variable | Default | Description |
| :--- | :--- | :--- |
| `AGY_CONTEXT_GUARD_MAX_LINES` | `250` | Maximum allowed lines / slice span per `read_file` call |
| `AGY_CONTEXT_GUARD_MAX_BYTES` | `32768` | Maximum allowed bytes per `read_file` call (guards minified files) |
| `AGY_CONTEXT_GUARD_DEDUP_SEC` | `-1` | `-1` keeps dedup for the whole session until compaction; `0` disables; positive values set a seconds window |
| `AGY_CONTEXT_GUARD_MODE` | `clamp` | `clamp` (default, native `overwrite` to 200 lines) or `deny` (hard block) |
| `AGY_CMD_GUARD_DISABLE` | `0` | Set `1` to bypass `run_command` safety guard |
| `AGY_AUTO_COMPACT` | `0` | Optional legacy override; `compact --enable` writes the sentinel and activates opt-in ACP auto-compact without env vars |
| `AGY_POST_COMPACT_DISABLE` | `0` | Set `1` to disable one-shot post-compact workspace restore |
| `AGY_CONTEXT_GUARD_DATA_DIR` | `PLUGIN_DATA` | Override directory for `paused`, binary dedup cache, `events.jsonl`, and `tuning-ledger.jsonl` |
| `AGY_HOME` | `~/.gemini` | Override Antigravity config root for `doctor` and `audit` |

---

## Optional 3-Layer Stack

| Layer | Tool | Role |
| :--- | :--- | :--- |
| **Upstream Local Search** | [`argo-search`](https://github.com/taxueseek/argo) (`local-seek`) | Locate exact files and line numbers before reading (`--outline`, `--count`). |
| **Midstream Guard & Diagnostics** | **`agy-tune`** (this plugin) | `read_file` clamp/dedup, `run_command` safety guard, `SessionStart` snapshot, `post-compact` restore, native `doctor`/`audit`/`check`. |
| **Sidecar Shell Compression** | [`rtk`](https://github.com/rtk-ai/rtk) | Compresses noisy `run_command` stdout/stderr. Coexists orthogonally with `agy-tune` `cmd-guard` on `PreToolUse (run_command)`. |

---

## Project Layout

```text
agy-tune/
├── package.json                 # npm manifest (npx -y agy-tune install)
├── plugin.json                  # Antigravity native plugin manifest
├── hooks.json                   # Unified agy-tune hooks + opt-in Stop hook (disabled by default)
├── rules/AGENTS.md              # Anti-context-bloat rules (CLI + Desktop)
├── skills/agy-tune/
│   ├── SKILL.md                 # Built-in diagnostics & hot-control skill
│   └── scripts/run.sh           # Zero-fork POSIX entrypoint (+ run.py compat shim)
├── scripts/
│   ├── context_guard.c          # Unified native C99 engine -> bin/agy-tune (symlink: bin/context-guard)
│   ├── build-native.sh          # One-time -O3 -flto C99 build script
│   ├── fallback.py              # Minimal 130-line Python fallback when no C compiler is present
│   ├── auto_compact.py          # Opt-in ACP background compaction worker & hook toggle
│   ├── bench.py                 # Interleaved A/B benchmark harness
│   ├── cli.js                   # Zero-dependency npm/npx installer & thin dispatcher
│   ├── pre-commit               # Fast deterministic verification gate (<1s)
│   └── smoke.sh                 # Restricted-PATH (/usr/bin:/bin) end-to-end smoke test
├── tests/test_agy_tune.py       # Native + fallback + protojson contract unit tests
└── docs/ARCHITECTURE.md         # First-principles cost model & architecture
```

## License

[MIT](LICENSE) © 2026 [taxueseek](https://github.com/taxueseek)
