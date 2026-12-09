# AGY Tune Architecture

## 1. First-Principles Cost Model

For any Antigravity CLI (`agy`) coding session:

```text
Total Token Cost  = Turns * StaticPrefix + Sum(ToolOutputs) + CompactionPenalty
Total Latency     = ColdStart
                  + Sum(ModelInference + CloudReviewLatency + HookLatency + ToolExecution)
                  + OutputGenerationLatency
```

In real-world `agy` CLI and Antigravity Desktop sessions, five compounding bottlenecks dominate waste:

1. **Unbounded Pre-Read Spiral (`<work_efficiently>` amplification)**:
   Built-in parallel-read reminders frequently push models into speculative whole-file reads (`read_file` with no line bounds or spans like `1-719`). This pushes context rapidly toward the backend auto-compaction ceiling (~140k–150k tokens).
2. **Minified / Single-Line File Blowups**:
   Line-only guards allow a 1-line, 50–500 KB minified JSON/JS/log file straight into context.
3. **Static Prefix Compounding Tax**:
   Every enabled plugin, duplicate skill symlink, and flattened sub-skill of a router skill is injected into every single turn's prompt prefix.
4. **Fake-Disabled MCP Servers & Heavy Hooks**:
   Setting `"disabled": true` in `mcp_config.json` hides tools from the model, yet `agy` may still spawn idle stdio MCP child processes per session and log termination errors on exit. Meanwhile, Python-based `PreToolUse` hooks pay interpreter cold-start overhead on every `read_file` call.
5. **Desktop Cloud-Review Queueing & Verbose Final Replies**:
   Antigravity Desktop sends non-allowlisted shell lookups (`rg`, `&&`, `||`, `2>/dev/null`) to a remote safety review (~2–3s each), and verbose multi-thousand-word replies dominate final-turn wall time. `rules/AGENTS.md` keeps CLI `rg` efficiency while guiding Desktop lookups toward allowlisted `grep` / `git ls-files` pipelines and concise conclusion-first output.

## 2. MECE Component Design

`agy-tune` separates concerns cleanly across four native Antigravity plugin primitives:

```mermaid
flowchart LR
  User["User / Agent Session"] --> Rules["rules/AGENTS.md\n(Soft Prevention)"]
  User --> Hook["hooks.json -> direct exec\n(Hard PreToolUse Guard)"]
  Hook --> Native["bin/context-guard\n(Unified Native C99, ~2ms)"]
  Hook -. fallback .-> Py["scripts/run-guard.sh -> context_guard.py\n(Stdlib Python 3)"]
  User --> Start["hooks.json -> bin/context-guard session-start\n(Native C Snapshot <=800 B, ~2.6ms)"]
  User --> Skill["skills/agy-tune/SKILL.md\n(Audit, Bench & Ledger Workflow)"]
  Skill --> Doctor["scripts/doctor.py\n(MCP / Prefix / Floors / Hooks)"]
  Skill --> Audit["bin/context-guard audit\n(Incremental Native Audit, ~2.7ms)"]
  Skill --> Bench["scripts/bench.py + control.py\n(Interleaved A/B + Ledger)"]
```

- **Soft Layer (`rules/AGENTS.md`)**: Guides the model to locate symbols with `rg -n` / `git ls-files` first and read 150–200 line slices. In A/B testing, the rule layer alone eliminates nearly all violations proactively.
- **Hard Guard (`hooks.json` + `bin/context-guard` / `run-guard.sh`)**: `hooks.json` directly `exec`s `./bin/context-guard` inside Antigravity's outer `sh -c` (saving an extra `/bin/sh` fork; falling back seamlessly to `run-guard.sh` -> stdlib Python 3). Enforces a 250-line cap, a 32 KB byte cap on both unbounded and ranged reads (honoring `EndLine`-only slices and `ByteOffset` pagination), `StartLine <= EndLine` validation, structured `Next:` handoff hints (with opt-in `AGY_CONTEXT_GUARD_OUTLINE=1` UTF-8-safe `ast-grep outline` on deny), a session-isolated 60-second unchanged duplicate-range read guard protected by non-blocking `flock`, a `<0.05 ms` `paused` sentinel, long-context image read circuit-breaking (`AGY_CONTEXT_GUARD_IMAGE_KB=400`), and exception-only 256 KB rotating `events.jsonl` telemetry. In default `clamp` mode (`AGY_CONTEXT_GUARD_MODE=clamp`), safe oversized line requests are rewritten in-place to 200-line slices via Antigravity's native `overwrite` contract.
- **Deterministic Shell Safety Guard (`bin/context-guard cmd-guard` / `scripts/cmd_guard.py`)**: Native C99 `PreToolUse` (`run_command`) guardrail (~2 ms, zero external deps). Emits `deny` for catastrophic `rm -rf` paths (`/`, `~`, `$HOME`, `/etc`, etc.) and direct secret/credential printing (`.env`, SSH private keys, OAuth creds; `.env.example` and `.pub` allowed), and `force_ask` for `git push --force`/`-f`, direct push to `main`/`master`, `git reset --hard`/`clean -f`, out-of-workspace `rm -rf`, `docker system/volume prune`, and SQL `DROP`/`TRUNCATE`. Shares the `paused` sentinel and `events.jsonl` telemetry (`AGY_CMD_GUARD_DISABLE=1` to bypass).
- **Opt-In Native High-Context Auto-Compact (`bin/context-guard stop-compact` / `scripts/auto_compact.py`)**: Two-stage `Stop` hook + `agy-tune compact` CLI. The C99 `stop-compact` fast path (~2 ms) stays silent unless `AGY_AUTO_COMPACT=1` is enabled, gates on `fullyIdle != false`, `continuationActive != true`, and normal termination (`NO_TOOL_CALL` / `TERMINAL_STEP_TYPE`), and tail-scans `transcript.jsonl` (64 KB) for context `>= 220k` tokens (`AGY_COMPACT_IMMEDIATE_TOKENS`, ahead of Antigravity's ~255k backend checkpoint while preserving 100k–200k 96%+ cache hits). Only when breached does it spawn a 3-second debounced background worker (`scripts/auto_compact.py`, idle default `160k` / `15m`, 300s retry cooldown after error) that verifies idle status in `conversation_summaries.db` (read-only), skips subagents/archived/already-compacted threads, and triggers a native `SYSTEM CHECKPOINT` via `agy acp --stdio` with zero HTTP proxy.
- **One-Shot Post-Compact Workspace Restore (`bin/context-guard post-compact` / `scripts/auto_compact.py --post-compact`)**: Native C99 `PreInvocation` hook (`~2 ms` no-op skip on `invocationNum != 0` or normal turns, zero KV-cache churn; `AGY_POST_COMPACT_DISABLE=1` to bypass). On the first turn after a new `CHECKPOINT` (idempotent per checkpoint `step_index` via `restore-<cid>.step`), scans up to 256 KB before the checkpoint in `transcript.jsonl` to re-anchor the top 5 existing pre-compact `[edit]`/`[read]` files, current `.git/HEAD` branch, and a 1-line side-effect guard (`<= 700 B`, ~6 ms native C99).
- **SessionStart Snapshot (`bin/context-guard session-start` / `scripts/session_start.py`)**: Resolves `workspacePaths` per Antigravity's `SessionStart` hook contract, reads `.git/HEAD` directly (`<0.1 ms`, zero fork) and scans manifests + top-level tree natively in `~2.6 ms` (folding dated `YYYY-MM-DD_*` archive directories), staying under `800 B` with fail-open `{}` semantics under restricted Desktop `PATH`s.
- **Zero-Dependency Portability & Control Plane**: `skills/agy-tune/scripts/run.py` and `scripts/cli.js` dispatch `status`/`pause`/`resume`/`audit` directly to `bin/context-guard` (`os.execv`, zero Python startup) and fall back seamlessly to stdlib Python 3 when no C compiler is present.
- **Self-Audit, Unhobble Prompt Audit, Floors & Interleaved A/B (`doctor.py` + `bin/context-guard audit` + `bench.py`)**: Computes practical floor headroom (per-dimension, no cross-offsetting), scans active rule files zero-LLM for frontier-model harness anti-patterns (dense effort boosters, verification rituals, reasoning scaffolds, mandatory sub-agent delegation, and bloated fixed-rule files, ignoring fenced code blocks), audits transcripts in `~2.7 ms` via binary `mtime/size` incremental caching (`.agy-tune-audit-cache.bin`), and runs `control -> candidate -> control` interleaved A/B benchmarks with mandatory correctness gates and experiment ledger plateau detection.

## 3. Sanitized Benchmark Summary (macOS arm64)

| Metric | Before (v1.1.1) | After (v1.2.0) | Delta |
| :--- | :--- | :--- | :--- |
| Multi-file exploration peak context (A/B same prompt) | 79.9k tokens | **44.2k tokens** | **-44.8%** |
| End-to-end local workflow (`session-start` + `status` + `audit`, 99 MB logs) | 749.3 ms | **7.5 ms** | **99.7x faster** |
| Transcript bloat audit (408 sessions / 98.7 MB, warm) | 613.1 ms (Python) | **2.7 ms (Native C)** | **228.7x faster** |
| SessionStart hook snapshot | 109.3 ms (Python) | **2.6 ms (Native C)** | **42.0x faster** |
| PreToolUse guard (Python fallback vs Native C) | 27.5 ms | **2.1 ms** | **13.2x faster** |
| `rules/AGENTS.md` / `SKILL.md` static prefix | 1,674 B / 3,059 B | **1,075 B / 1,620 B** | **-35.8% / -47.0%** |
| Total codebase size (`scripts/` + `skills/` + `rules/` + `tests/`) | 4,480 lines | **2,143 lines** | **-52.2%** |

## 4. MECE Ecosystem Synergy (`argo-search` / `local-seek` + `agy-tune` + `rtk`)

`agy-tune` has zero external dependencies by design, and composes cleanly across three orthogonal layers:

- **Upstream Local Retrieval ([`argo-search`](https://github.com/taxueseek/argo) -> `local-seek` sub-skill)**: Provides `argo seek --outline`, `--dot`, `--count`, `--structural`, and BM25F-ranked local search to pinpoint exact files and line numbers before reading.
- **Midstream Read Guard & Governance (`agy-tune`)**: Enforces `read_file` line/byte caps via a zero-fork router (`~4.5 ms` median) and audits static prefix bloat, zombie MCP servers, and session transcripts.
- **Side-Channel Command Compression ([`rtk`](https://github.com/rtk-ai/rtk))**: Compresses `run_command` stdout/stderr noise.

Each layer operates on disjoint responsibilities and tool matchers with zero overlap.
