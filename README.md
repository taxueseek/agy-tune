<div align="center">

<img src="assets/logo.svg" alt="agy-tune logo" width="76" />

# agy-tune

**Zero-Dependency Native C99 (~2 ms) Guardrails, Anti-Bloat & Diagnostics Plugin for Google Antigravity**

[![Version](https://img.shields.io/github/v/tag/taxueseek/agy-tune?label=version&sort=semver&style=flat-square&color=38BDF8&labelColor=0F172A)](#changelog)
[![npm](https://img.shields.io/npm/v/agy-tune?style=flat-square&logo=npm&logoColor=white&color=CB3837&labelColor=0F172A)](https://www.npmjs.com/package/agy-tune)
[![Native C99](https://img.shields.io/badge/engine-C99%20~2ms-22C55E?style=flat-square&labelColor=0F172A)](#measured-benchmarks)
[![Runtime Dependencies: 0](https://img.shields.io/badge/runtime%20deps-0-38BDF8?style=flat-square&labelColor=0F172A)](#how-it-works)
[![Platforms](https://img.shields.io/badge/platform-macOS%20%7C%20Linux%20%7C%20WSL-64748B?style=flat-square&labelColor=0F172A)](#quick-start)
[![MIT License](https://img.shields.io/badge/license-MIT-22C55E?style=flat-square&labelColor=0F172A)](LICENSE)

**English** · [中文](README.zh.md) · [日本語](README.ja.md) · [Quick Start](#quick-start) · [Why agy-tune](#why-agy-tune) · [Benchmarks](#measured-benchmarks) · [How It Works](#how-it-works) · [Coexistence](#orthogonal-by-design) · [Architecture](docs/ARCHITECTURE.md)

</div>

<br />

**`agy-tune`** is a single-binary (`~166 KB`), zero-dependency C99 plugin for **Google Antigravity** (`agy` CLI & Desktop). It enforces hard runtime guardrails on `read_file` and `run_command` in `~2 ms`, eliminates cold-start exploration and post-compaction amnesia, and runs full environment + transcript diagnostics in `~10–17 ms` — with **zero background daemon**, **zero Node.js/Python runtime requirement**, and **zero MCP tool-schema prefix tax**.

| Per-Hook Latency | Peak Context (A/B) | Full Diagnostics (`check`) | Runtime Overhead |
| :---: | :---: | :---: | :---: |
| **`~2.2 ms`**<br><sub>`12×` faster than Python · `~22×` faster than Node `SessionStart` · `0 ms` idle `Stop`</sub> | **`-44.8%`**<br><sub>`79.9k → 44.2k` tokens · Tiered clamp + session dedup + `≥120k` image guard</sub> | **`~8–17 ms`**<br><sub>`doctor` + `audit` + `status` + `ledger` in 1 process · `10.3×–13.6×` faster</sub> | **`0 Deps / 0 MCP`**<br><sub>Single `~166 KB` C99 binary · Zero daemon · Zero MCP schema tax</sub> |

---

## Quick Start

> **Supported Platforms**: **macOS, Linux, and WSL**. Native Windows (cmd / PowerShell) is not currently supported.
>
> **Zero-Dependency Native Speed**: Compiling the bundled C99 engine (`scripts/build-native.sh`, run automatically during `npx -y agy-tune install`) drops per-hook latency from `~26 ms` (Python fallback) to **`~2.2 ms` (`10×+` faster)**. If no C compiler is present, hooks fail-open automatically to `scripts/fallback.py`.

### One-Command Install (Recommended)

```bash
npx -y agy-tune install
```

### Verify Immediately (`~10 ms`)

```bash
npx -y agy-tune status
sh ~/.gemini/config/plugins/agy-tune/skills/agy-tune/scripts/run.sh check --workspace "$PWD" --since 7d --agent
```

<details>
<summary>More installation, live pause/resume, and uninstall options</summary>

#### Install via Antigravity CLI
```bash
agy plugin install https://github.com/taxueseek/agy-tune
sh ~/.gemini/config/plugins/agy-tune/scripts/build-native.sh
```

#### Instant Pause / Resume Without Restarting Sessions
```bash
npx -y agy-tune pause    # writes sentinel; guard exits in <0.05 ms
npx -y agy-tune resume   # re-enables guard immediately
```

#### Rebuild Native Binary After Source Edits
```bash
sh ~/.gemini/config/plugins/agy-tune/scripts/build-native.sh
```

</details>

---

## Why `agy-tune`?

Antigravity sessions degrade along two axes: **context/token bloat** and **hidden runtime/environment drag**. `agy-tune` attacks both directly at the hook and diagnostic layers with zero external runtime overhead:

| Pain Point | Real Cost in Antigravity | How `agy-tune` Fixes It (First Principles) |
| :--- | :--- | :--- |
| **Blind & repeated `read_file` calls** | Whole-file reads and minified blobs blow up context; overly tight clamps split intentional reads into extra `~6–8 s` TTFT round-trips | **Tiered read budget**: unbounded blind reads clamp at `300L / 12 KiB` (`overwrite` to `<=200L`), while explicit ranged reads allow `400L / 18 KiB` + **session-scoped dedup v2** (partial-overlap trimming, auto-invalidated on compaction) |
| **Long-context image reads (`>=120k`)** | Loading screenshots inside `>=120k`-token main sessions causes sharp throughput drops and cache instability | Hard-blocks direct image reads (`PNG`/`JPG`/`WEBP`/`GIF`/`BMP`) once transcript context hits `120k`, guiding delegation to a text-only subagent (`0 ms` overhead on code reads) |
| **Destructive commands & SSD write amplification** | Accidental `rm -rf`, leaking `.env`/SSH keys, unasked `git push`/`tag`, and unredirected daemon logs causing `O(T^2)` SSD writes | **`~1.9 ms` deterministic `cmd-guard`**: unwraps `sudo`/`env`/`sh -c`/`$()` up to depth 3, tracks safe `mktemp`/scratch variables to prevent false prompts, and guards unredirected daemons |
| **Cold-start exploration & post-compact amnesia** | First turns waste cycles running `ls` / `git status`; after compaction, agents lose track of active edited files | **Zero-fork `~2.4 ms` `SessionStart`** (reads `.git/HEAD`, `.git/logs/HEAD` last 3 commits, `Makefile` targets, UTF-8 safe tree) + **single-ring `post-compact`** 1-shot file anchor restore |
| **Blind spots across prefix, MCPs, skills & turns** | Zombie MCPs, stale disabled MCP caches, unused heavy skills, or serial single-tool turns silently burn quota and time | **Dual-ledger `audit`** (Token Ledger + Latency/Turn Attribution) & **full-stack `doctor`** (prefix bloat, coexistence check, CLI/Desktop stale disabled MCP scan, Skill ROI 2D matrix, native `--storage` & `--clean-safe`) |

---

## Measured Benchmarks

All measurements recorded on **macOS arm64** with real local workspaces and Antigravity transcripts (no synthetic estimates).

### Core Engine Performance

| Metric | Baseline | `agy-tune` (Native C99) | Improvement |
| :--- | :--- | :--- | :--- |
| `read_file` guard (`guard`, 20-sample interleaved A/B) | 27.6 ms (Python) | **2.2 ms** (P50) | **12.0× faster (-91.7%)** |
| `run_command` safety guard (`cmd-guard`, P50) | — | **1.9 ms** | Deterministic local guard |
| `SessionStart` snapshot (`session-start`, P50) | 52.9 ms (Node.js hook) | **2.4 ms** (zero-fork C99) | **22.5× faster** |
| 4-command diagnostic workflow (`doctor`+`audit`+`status`+`ledger`) | 111.4 ms (`run.py` × 4) | **8.2 ms** (light) / **16.6 ms** (545-session env) | **10.3×–13.6× faster** |
| `audit --since 7d` warm cache (Token + Latency ledgers) | — | **4.0 ms** (P50) | Binary-cached incremental scan |
| `doctor --storage` (DB + 545 `brain/` sessions + 1,484 task logs) | — | **10.9 ms** (native C99) | Replaces external Python script |
| Idle `Stop` hook (when auto-compact is off) | 4.0 ms/turn | **0 ms/turn** (disabled by default) | **Eliminated** |
| Multi-file exploration peak context (same-prompt A/B) | 79.9k tokens | **44.2k tokens** | **-44.8%** |

### v1.5.0 → v1.5.1 Upgrade Delta (Same-Machine A/B)

| Check | `v1.5.0` | `v1.5.1` | Result |
| :--- | :--- | :--- | :--- |
| Targeted ranged read (`StartLine=1, EndLine=350`, 14.3 KB) | Clamped `1–200` (extra `~6–8 s` TTFT turn) | **Allowed cleanly** (`400L / 18 KiB` ranged tier) | Eliminates forced split round-trip |
| `guard` latency (P50 / mean, 20 samples) | `2.41 ms / 6.02 ms` | **`2.22 ms / 3.04 ms`** | Lower median & tail |
| `SessionStart` standalone (real multi-repo workspace) | `2.37 ms` (UTF-8 mid-char cut, no commits/targets) | **`2.35 ms`** (+3 commits, `Makefile` targets, valid UTF-8) | Richer snapshot at identical cost |
| `SessionStart` coexisting with `agy-fast` | `2.29 ms` / `860 B` duplicate | **`1.58 ms` / `3 B`** (auto-yield) | **-99.7% duplicate startup bytes** |
| `doctor` stale disabled MCP & coexistence detection | Not detected (`0`) | **Detected** (CLI/Desktop disabled MCP caches + dual hooks) | Actionable cleanup guidance |
| `audit --since 7d` latency attribution | Token ledger only | **Token + Latency/Turn Ledger** (`single_tool_turn_pct`, `readonly_shell_pct`, `solo_ui_turns`, cache-drop causes) | Pinpoints turn waste, not just bytes |

---

## Orthogonal by Design

`agy-tune` and MCP batching accelerators (such as [`agy-fast`](https://github.com/INK-Q/agy-fast)) solve **orthogonal bottlenecks** — they do not fight each other, and `agy-tune` is built to work cleanly either standalone or alongside them:

| Dimension | `agy-tune` (Native C99 Governance & Guardrails) | MCP Batch Accelerators (e.g. `agy-fast`) |
| :--- | :--- | :--- |
| **Primary Target** | Hard runtime guardrails (`read_file`, `run_command`, `>=120k` images), anti-bloat, post-compact restore, environment & dual-ledger diagnostics | Reducing LLM round-trips and serial cloud reviews via batched local MCP tools |
| **Runtime & Footprint** | Single `~166 KB` C99 binary, **0 external dependencies**, **0 background daemon** | Persistent Node.js >= 20 stdio MCP server |
| **Prompt Prefix Overhead** | **`0` MCP tool schemas** (`rules/AGENTS.md` is `<1.1 KB`) | Injects eager MCP tool schemas + routing rules into session prefix |
| **Short-Lived Hook Speed** | **`~1.9–2.4 ms`** (zero-fork C99) | `~48–53 ms` (Node.js cold process spawn) |
| **Diagnostic Scope** | Full-stack (`doctor` + `audit` + `status` + `ledger` + `--skill-roi` + `--storage` + `--clean-safe`) in `~10–17 ms` | Plugin health check (`~297 ms`) & offline transcript benchmark |
| **Coexistence Behavior** | Auto-detects enabled `agy-fast` and yields `SessionStart` (`AGY_TUNE_SNAPSHOT=auto`, `-99.7%` duplicate bytes); warns if stacked rules bloat prefix | Works best with `--rules-profile compact` when paired with `agy-tune` |

---

## How It Works

```mermaid
flowchart LR
  Agent["Agent Session\n(CLI / Desktop)"] --> Rules["rules/AGENTS.md\n(Low-Token Hygiene <1.1 KB)"]
  Agent --> Hooks["hooks.json -> bin/agy-tune\n(Modular C99 ~166 KB, ~2 ms | fallback.py)"]
  Hooks --> SS["SessionStart\n(Zero-fork commits/Makefile/tree | auto-yields to agy-fast)"]
  Hooks --> RG["PreToolUse: read_file\n(300L/12KiB blind · 400L/18KiB ranged · dedup v2 · >=120k img)"]
  Hooks --> CG["PreToolUse: run_command\n(rm / secrets / git / SQL / remote-pipe / daemon SSD guard)"]
  Hooks --> PC["PreInvocation: post-compact\n(64-slot binary ring -> 1-shot file anchor restore)"]
  User["User / run.sh"] --> Diag["check | doctor (--storage --skill-roi --clean-safe)\naudit (Token + Latency) | status | pause | resume | ledger"]
```

1. **Low-Token Hygiene Rules (`rules/AGENTS.md`)**: Under `1.1 KB` — locate lines before reading (`rg -n` / `git ls-files`), read tiered slices, batch commands, redirect daemon stdout, and reply conclusion-first.
2. **Modular Zero-Dependency C99 Engine (`src/` → `bin/agy-tune`)**:
   - **`src/guard_read.c`**: Tiered `read_file` budget (`300L / 12 KiB` unbounded, `400L / 18 KiB` ranged), byte-fit `overwrite` clamp (`<=200L`), session-scoped dedup v2 (`read-cache-<uid>.bin`), `>=120k` long-context image block, `<0.05 ms` paused sentinel, self-evident reasons with trigger thresholds & override keys.
   - **`src/guard_cmd.c`**: Deterministic `run_command` guardrail (`deny` critical `rm` & secret printing; `force_ask` workspace-root `rm`, remote pipe-to-shell, `git push`/`tag`/`reset --hard`/`clean -f`, `docker prune`, destructive SQL; unwraps `sudo`/`env`/`sh -c`/`$()` up to depth 3; tracks safe `mktemp`/scratch variables; guards unredirected daemon SSD write amplification).
   - **`src/session.c`**: Zero-fork `session-start` (git branch, `.git/logs/HEAD` last 3 commits, `Makefile` targets, UTF-8 safe tree, `agy-fast` auto-yield) & single-ring `post-compact` (`restore-state.bin`).
   - **`src/diag_doctor.c` & `src/diag_audit.c`**: Native full-stack `doctor` (prefix bloat, unhobble prompt anti-patterns, ghost/stale disabled MCP caches across CLI & Desktop, multi-plugin coexistence, Skill ROI 2D matrix, `--storage`, `--clean-safe`) and binary-cached dual-ledger `audit` (Token Ledger + Latency/Turn Attribution Ledger).
3. **Opt-In ACP Auto-Compact**: Disabled by default for `0 ms` idle `Stop` overhead; toggle anytime with `npx -y agy-tune compact --enable|--disable`.

---

## Control & Diagnostics

```bash
# 1. One-shot baseline (doctor + audit + status + ledger in ~10–17 ms)
sh ~/.gemini/config/plugins/agy-tune/skills/agy-tune/scripts/run.sh check --workspace "$PWD" --since 7d --agent

# 2. Guard status, instant pause/resume, Skill ROI 2D matrix, storage audit & safe cleanup
npx -y agy-tune status
npx -y agy-tune pause && npx -y agy-tune resume
npx -y agy-tune doctor --workspace "$PWD" --skill-roi --days 30
npx -y agy-tune doctor --workspace "$PWD" --storage
npx -y agy-tune doctor --workspace "$PWD" --clean-safe

# 3. Opt-in ACP auto-compact (disabled by default for 0 ms Stop overhead)
npx -y agy-tune compact --dry-run
npx -y agy-tune compact --enable    # writes sentinel + enables Stop hook; --disable removes both

# 4. Interleaved A/B benchmark & experiment ledger
npx -y agy-tune bench guard --samples 20
npx -y agy-tune ledger show
```

---

## Environment Variables

All settings converge under `AGY_TUNE_*` (legacy `AGY_CONTEXT_GUARD_*` and `AGY_*` aliases remain supported and are surfaced in `agy-tune status`).

| Variable | Default | Description |
| :--- | :--- | :--- |
| `AGY_TUNE_READ_MAX_LINES` | `300` blind / `400` ranged | Max lines / slice span per `read_file` call |
| `AGY_TUNE_READ_MAX_BYTES` | `12288` blind / `18432` ranged | Max bytes per `read_file` call (`12 KiB` / `18 KiB`) |
| `AGY_TUNE_READ_MODE` | `clamp` | `clamp` (native `overwrite` to `<=200L` within byte budget) or `deny` (hard block) |
| `AGY_TUNE_DEDUP_SEC` | `-1` | `-1` keeps session-scoped dedup until compaction; `0` disables; positive sets seconds window |
| `AGY_TUNE_IMG_CTX_TOKENS` | `120000` | Context token threshold for hard-blocking direct image reads (`AGY_TUNE_ALLOW_LONG_IMG=1` bypasses) |
| `AGY_TUNE_CMD_GUARD` | `1` | Set `0` to disable `run_command` safety guard (legacy: `AGY_CMD_GUARD_DISABLE=1`) |
| `AGY_TUNE_SSD_GUARD` | `1` | Set `0` to disable unredirected daemon SSD write-amplification guard (legacy: `AGY_SSD_GUARD_DISABLE=1`) |
| `AGY_TUNE_SAFE_RM_ROOTS` | *(empty)* | Colon-separated extra roots where `rm -rf` is allowed without confirmation |
| `AGY_TUNE_SNAPSHOT` | `auto` | `auto` (yields when `agy-fast` is enabled), `force` (always emit), or `off` |
| `AGY_TUNE_POST_COMPACT` | `1` | Set `0` to disable one-shot post-compact anchor restore (legacy: `AGY_POST_COMPACT_DISABLE=1`) |
| `AGY_TUNE_DATA_DIR` | `PLUGIN_DATA` | Override directory for `paused`, binary rings, `events.jsonl`, and `tuning-ledger.jsonl` |
| `AGY_TUNE_HOME` | `~/.gemini` | Override Antigravity config root for `doctor` and `audit` (legacy: `AGY_HOME`) |
| `AGY_TUNE_APP_DATA_DIR` | *(auto)* | Override app subdir under `AGY_TUNE_HOME` (auto-detects `antigravity-cli` or Desktop `antigravity`) |

---

## Optional Ecosystem Stack

| Layer | Tool | Role |
| :--- | :--- | :--- |
| **Upstream Search** | [`argo-search`](https://github.com/taxueseek/argo) (`local-seek`) | Locate exact files and line ranges before reading (`--outline`, `--count`). |
| **Governance & Guardrails** | **`agy-tune`** (this plugin) | `~2 ms` tiered `read_file` guard, `cmd-guard`, zero-fork `SessionStart`, `post-compact` restore, `~10–17 ms` `doctor`/`audit`/`check`. |
| **Optional Batch MCP** | [`agy-fast`](https://github.com/INK-Q/agy-fast) | Persistent Node.js MCP for batched search/edit/checks. `agy-tune` auto-yields `SessionStart` when both are enabled. |
| **Sidecar Stdout Compression** | [`rtk`](https://github.com/rtk-ai/rtk) | Compresses noisy `run_command` stdout/stderr orthogonally beside `agy-tune` `cmd-guard`. |

---

## Project Layout

```text
agy-tune/
├── package.json                 # npm manifest (npx -y agy-tune install)
├── plugin.json                  # Antigravity native plugin manifest
├── hooks.json                   # Unified agy-tune hooks + opt-in Stop hook (disabled by default)
├── rules/AGENTS.md              # Low-token anti-bloat rules (<1.1 KB, CLI + Desktop)
├── src/                         # 8 modular C99 files -> single ~166 KB bin/agy-tune binary
│   ├── agy_tune.h               # Shared constants, tiered budgets & struct declarations
│   ├── common.c                 # Unified AGY_TUNE_* env, UTF-8 trunc, JSON scanner, coexistence
│   ├── guard_read.c             # Tiered read_file budget, dedup v2 & >=120k image guard
│   ├── guard_cmd.c              # Deterministic run_command safety & daemon SSD guard
│   ├── session.c                # Zero-fork SessionStart, post-compact ring & stop-compact
│   ├── diag_doctor.c            # Prefix, coexistence, stale MCP, Skill ROI, storage & clean-safe
│   ├── diag_audit.c             # Binary-cached Token + Latency/Turn attribution audit
│   ├── ledger.c                 # status, pause/resume, ledger & one-shot check
│   └── main.c                   # CLI dispatcher & self-evident --help
├── skills/agy-tune/
│   ├── SKILL.md                 # Built-in diagnostics & guard-control skill
│   └── scripts/run.sh           # Zero-Python POSIX entrypoint
├── scripts/
│   ├── build-native.sh          # One-time -O3 -flto C99 build script
│   ├── fallback.py              # Minimal fail-open Python fallback when no C compiler is present
│   ├── auto_compact.py          # Opt-in ACP background compaction worker & hook toggle
│   ├── bench.py                 # Interleaved A/B benchmark harness
│   ├── cli.js                   # Zero-dependency npm/npx installer & thin dispatcher
│   ├── pre-commit               # Fast deterministic verification gate (<1 s)
│   └── smoke.sh                 # Restricted-PATH (/usr/bin:/bin) end-to-end smoke test
├── tests/test_agy_tune.py       # 30 native + fallback + CLI 1.6.4/App dual-surface unit tests
└── docs/ARCHITECTURE.md         # First-principles cost & latency model
```

---

## Changelog

### v1.6.0
- **First-Principles `read_file` Accuracy & CLI 1.6.4 Multimodal Safety**: Unbounded multi-line UTF-8 files (`<=300L`, `>12 KiB`) now clamp smoothly to byte-fit lines instead of false-denying as "dense/minified" (eliminating 10/11 real production retry denies); oversized ranged reads clamp monotonically to `400L / 18 KiB` instead of dropping to `200L` (`+9.0%` faster via single-pass byte fitting); Antigravity CLI 1.6.4 multimodal options (`DocumentOptions`/`SpreadsheetOptions`/`AudioOptions`/`VideoOptions`/`ImageOptions`) and non-text formats (`.docx`/`.xlsx`/`.pptx`/`.heic`/`.webm`/etc.) never get `StartLine`/`EndLine` overwrites (`.heic`/`.heif` honored by the `>=120k` image guard).
- **Subagent `SessionStart` Auto-Yield**: Detects `rootConversationId != conversationId` on Antigravity CLI 1.6+ and App 2.42+ and emits `{}` (`-99.8%` bytes, `+24.1%` faster), stopping redundant top-level workspace snapshots from multiplying across subagents and `/swarm` workers (`AGY_TUNE_SNAPSHOT=force` to override).
- **Dual-Surface CLI + App Adaptation & `cmd-guard` Precision**: Derives active surface (`antigravity-cli`, `antigravity`, `antigravity-ide`) from `transcriptPath`/`artifactDirectoryPath`, recognizes `brain/*/scratch` across all three surfaces, allows read-only `git tag` queries (`--sort`, `--contains`, `-v`, etc.), and exempts read-only text/git search (`rg`/`grep`/`git commit`) from SQL `DROP`/`TRUNCATE` false prompts.
- **Multi-Surface Storage Visibility & Aligned Diagnostics**: `doctor --storage --surface cli|app|ide|all` now audits `conversations/` and `conversations_precompact/` with CLI 1.6.4 `agy conversations compact|clean` hints, scans workspace `.agents/hooks.json`, updates CLI 1.6+ `disabled: true` MCP messaging, and aligns `audit` over-budget thresholds to `300L`/`400L` (`+8 B` binary delta).

### v1.5.1
- **Tiered `read_file` Budget (First-Principles)**: Separates unbounded blind reads (`300L / 12 KiB`, auto-clamp `<=200L`) from explicit ranged reads (`400L / 18 KiB`) so targeted slices are not split into extra `~6–8 s` TTFT turns.
- **Modular C99 Core (`src/`) & Occam Pruning**: Splits the 2,868-line monolith into 8 self-evident C99 modules compiling to a single `~166 KB` binary; removes redundant `run.py`, `bin/context-guard`, and `ssd_audit.py` (`-45%` non-C scripts).
- **Rich Zero-Fork `SessionStart` & `agy-fast` Coexistence**: Reads `.git/logs/HEAD` (last 3 commits) and `Makefile` top-level targets in `~2.4 ms` with UTF-8 safe truncation, and auto-yields when `agy-fast` is enabled (`-99.7%` duplicate startup bytes; override via `AGY_TUNE_SNAPSHOT=force`).
- **Dual-Ledger `audit` & Full-Stack `doctor`**: `audit` adds Latency & Turn Attribution (`single_tool_turn_pct`, `consecutive_same_tool_turns`, `readonly_shell_pct`, `solo_ui_turns`, cache-drop causes); `doctor` adds CLI/Desktop stale disabled MCP scanning, coexistence checks, native `--storage`, and stale `>7d >=10MB` `task-*.log` cleanup in `--clean-safe`.
- **Self-Evident `AGY_TUNE_*` Config**: Converges env vars under `AGY_TUNE_*` (legacy aliases preserved & surfaced in `status`) with self-explanatory guard messages including limits and override keys.

<details>
<summary>Previous release: v1.5.0</summary>

- **Session-Scoped Dedup v2 & Real Savings Accounting**: Full-session deduplication (`TTL=-1`), partial-overlap trimming via native `overwrite`, per-session cache invalidation on compaction, and exact `saved_bytes` / `saved_lines` accounting.
- **Long-Context Image Guard (`>=120k`)**: Hard-blocks direct image reads once transcript context reaches 120k tokens.
- **Hardened `SessionStart` & Single-File `post-compact` Ring**: Full directory scans with binary noise filtering and a fixed 64-slot `restore-state.bin` ring.
- **Smarter `cmd-guard` & SSD Protection**: Tracks `mktemp` / `brain/.../scratch` temp variables and guards unredirected daemons against `O(T^2)` task-log SSD write amplification.
- **Skill ROI 2D Matrix & Cross-Install Auto-Detection**: `doctor --skill-roi` and automatic CLI / Desktop detection.

</details>

## License

[MIT](LICENSE) © 2026 [taxueseek](https://github.com/taxueseek)
