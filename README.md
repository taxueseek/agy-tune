# agy-tune

**English** | [中文](README.zh.md) | [日本語](README.ja.md)

**Unified native C99 (~2 ms) performance, token-saving, safety guardrail, and diagnostics plugin for Google Antigravity (`agy` CLI & Desktop).**

*Eliminate context bloat, fix cold-start exploration turns, guard `read_file` and `run_command` in ~2 ms, and run full environment + transcript diagnostics in ~8 ms — zero external dependencies.*

---

## What's New in v1.6.0

- **First-Principles Tiered Read Budget**: Separates unbounded blind reads (`300L / 12 KiB`, auto-clamping to `<=200L`) from targeted ranged reads (`400L / 18 KiB`), preventing unnecessary extra ~6–8s TTFT round-trips on located mid-sized files.
- **Modular C99 Core (`src/`) & Occam Pruning**: Splits the 2,868-line monolith into 8 self-evident C99 modules (`src/common.c`, `guard_read.c`, `guard_cmd.c`, `session.c`, `diag_doctor.c`, `diag_audit.c`, `ledger.c`, `main.c`) compiling to a single ~166 KB zero-dependency binary; removes redundant `run.py`, `bin/context-guard`, and `ssd_audit.py` (-45% non-C scripts).
- **Rich Zero-Fork `SessionStart` & `agy-fast` Coexistence**: Reads `.git/logs/HEAD` (last 3 commits) and top-level `Makefile` targets in ~2.4 ms with UTF-8 safe truncation, and auto-yields when `agy-fast` is enabled (`-99.7%` duplicate startup bytes; override via `AGY_TUNE_SNAPSHOT=force`).
- **Dual-Ledger `audit` & Full-Stack `doctor`**: `audit` adds Latency & Turn Attribution (`single_tool_turn_pct`, `consecutive_same_tool_turns`, `readonly_shell_pct`, `solo_ui_turns`, cache drop causes); `doctor` adds CLI/Desktop stale disabled MCP cache scanning, coexistence checks, native `--storage`, and stale `>7d >=10MB` `task-*.log` cleanup in `--clean-safe`.
- **Self-Evident `AGY_TUNE_*` Config**: Converges env vars under `AGY_TUNE_*` (legacy `AGY_CONTEXT_GUARD_*` aliases preserved and surfaced in `status`), with self-explanatory guard messages including trigger limits and override keys.

---

## What's New in v1.5.0

- **Session-Scoped Dedup v2 & Real Savings Accounting**: Full-session deduplication (`TTL=-1`), partial-overlap range trimming via native `overwrite`, per-session cache invalidation on compaction (no cross-session clobbering), and exact `saved_bytes` / `saved_lines` accounting in `events.jsonl` + `audit`.
- **Long-Context Image Guard (`>=120k`)**: Hard-blocks direct image reads (`PNG`/`JPG`/`WEBP`/`GIF`/`BMP`) once transcript context reaches 120k tokens, guiding delegation to a text-only subagent with zero overhead on normal code reads.
- **Hardened `SessionStart` & Single-File `post-compact` Ring**: `SessionStart` now scans full directories before sorting and filters out media/binary noise (`BIN_EXTS`); `post-compact` consolidates per-session markers into a fixed 64-slot binary ring (`restore-state.bin`) with incremental tail scans.
- **Smarter `cmd-guard` & SSD Write-Amplification Protection**: Tracks in-command `mktemp` and `brain/.../scratch` safe temp variables (plus `AGY_SAFE_RM_ROOTS`) to eliminate false-positive `rm -rf` prompts; guards unredirected daemons against `O(T^2)` task-log SSD write amplification; adds `ssd-audit` (SMART + task logs + Codex SQLite + active writer I/O).
- **Skill ROI 2D Matrix & Cross-Install Auto-Detection**: New `doctor --skill-roi [--days 30]` cross-references skill frontmatter tokens against actual 30-day `read_file` invocations to pinpoint zero-use archive candidates; `get_app_data_dir()` auto-detects both `antigravity-cli` and Desktop (`antigravity`).

---

## How It Works

```mermaid
flowchart LR
  Agent["Agent Session\n(CLI / Desktop)"] --> Rules["rules/AGENTS.md\n(CLI rg / Desktop Allowlist + Short Replies)"]
  Agent --> Hooks["hooks.json -> bin/agy-tune\n(Unified C99 ~2ms | fallback.py)"]
  Hooks --> SS["SessionStart\n(injectSteps snapshot <=800B)"]
  Hooks --> RG["PreToolUse: read_file\n(250L/8.8KB byte-fit clamp, binary dedup)"]
  Hooks --> CG["PreToolUse: run_command\n(rm / secrets / git / SQL / remote-pipe)"]
  Hooks --> PC["PreInvocation: post-compact\n(stat shortcut -> 1-shot restore)"]
  User["User / run.sh"] --> Diag["check | doctor | audit\nstatus | pause | resume | ledger"]
```

1. **Anti-Bloat Rules (`rules/AGENTS.md`)**: Locate exact lines first (`rg -n` on CLI; allowlisted `grep -rn` / `git ls-files` on Desktop), read 150–200 line slices, batch commands, and reply conclusion-first.
2. **Unified Native C99 Engine (`bin/agy-tune`, symlinked as `bin/context-guard`)**:
   - `guard` (`read_file`): 250-line / 8.8 KiB cap, byte-fit `overwrite` clamp (trims EndLine to stay within the byte budget instead of denying dense files), single-pass scan, hashed session-scoped dedup cache (partial-overlap trimming, cleared on compaction), `<0.05 ms` `paused` sentinel.
   - `cmd-guard` (`run_command`): `deny` recursive `rm` on critical paths & secret printing (`.env`, SSH keys, cloud/npm/git credentials); `force_ask` workspace-root `rm`, remote download piped to a shell, all `git push` / `git tag` creation, `git reset --hard`/`clean -f`, `docker prune`, destructive SQL; unwraps `sudo`/`env`/`command`, `sh -c`, `$()` and backticks up to depth 3.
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

# 2. Guard status, instant pause/resume, Skill ROI 2D matrix, SSD audit & safe cleanup
npx -y agy-tune status
npx -y agy-tune pause && npx -y agy-tune resume
npx -y agy-tune doctor --workspace "$PWD" --skill-roi --days 30
npx -y agy-tune doctor --workspace "$PWD" --clean-safe
npx -y agy-tune ssd-audit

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
| `AGY_CONTEXT_GUARD_MAX_BYTES` | `9011` | Maximum allowed bytes per `read_file` call (8.8 KiB, under Antigravity's ~10 KB spill cliff; guards minified files) |
| `AGY_CONTEXT_GUARD_DEDUP_SEC` | `-1` | `-1` keeps dedup for the whole session until compaction; `0` disables; positive values set a seconds window |
| `AGY_CONTEXT_GUARD_MODE` | `clamp` | `clamp` (default, native `overwrite` to <=200 lines and <=byte budget) or `deny` (hard block) |
| `AGY_CONTEXT_GUARD_IMG_CTX_TOKENS` | `120000` | Context token threshold above which direct image reads are blocked (set `AGY_CONTEXT_GUARD_ALLOW_LONG_IMG=1` to bypass) |
| `AGY_CMD_GUARD_DISABLE` | `0` | Set `1` to bypass `run_command` safety guard |
| `AGY_SAFE_RM_ROOTS` | *(empty)* | Colon-separated extra directories where `rm -rf` is allowed without confirmation |
| `AGY_AUTO_COMPACT` | `0` | Optional legacy override; `compact --enable` writes the sentinel and activates opt-in ACP auto-compact without env vars |
| `AGY_POST_COMPACT_DISABLE` | `0` | Set `1` to disable one-shot post-compact workspace restore |
| `AGY_CONTEXT_GUARD_DATA_DIR` | `PLUGIN_DATA` | Override directory for `paused`, binary dedup/restore rings, `events.jsonl`, and `tuning-ledger.jsonl` |
| `AGY_HOME` | `~/.gemini` | Override Antigravity config root for `doctor` and `audit` |
| `AGY_APP_DATA_DIR` | *(auto)* | Override app subdir under `AGY_HOME` (auto-detects `antigravity-cli` or Desktop `antigravity`) |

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
│   ├── ssd_audit.py             # SSD SMART, task-log, Codex SQLite & writer I/O auditor
│   ├── cli.js                   # Zero-dependency npm/npx installer & thin dispatcher
│   ├── pre-commit               # Fast deterministic verification gate (<1s)
│   └── smoke.sh                 # Restricted-PATH (/usr/bin:/bin) end-to-end smoke test
├── tests/test_agy_tune.py       # Native + fallback + protojson contract unit tests
└── docs/ARCHITECTURE.md         # First-principles cost model & architecture
```

## License

[MIT](LICENSE) © 2026 [taxueseek](https://github.com/taxueseek)
