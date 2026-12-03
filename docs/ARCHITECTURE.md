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
  Hook --> Native["bin/context-guard\n(Native C99, ~2.2ms)"]
  Hook -. fallback .-> Py["scripts/run-guard.sh -> context_guard.py\n(Stdlib Python 3)"]
  User --> Start["hooks.json -> session_start.py\n(SessionStart Snapshot <=1.2 KB)"]
  User --> Skill["skills/agy-tune/SKILL.md\n(Audit, Bench & Ledger Workflow)"]
  Skill --> Doctor["scripts/doctor.py\n(MCP / Prefix / Floors / Hooks)"]
  Skill --> Audit["scripts/audit_context_bloat.py\n(Streaming Transcript Audit)"]
  Skill --> Bench["scripts/bench.py + control.py\n(Interleaved A/B + Ledger)"]
```

- **Soft Layer (`rules/AGENTS.md`)**: Guides the model to locate symbols with `rg -n` / `git ls-files` first and read 150–200 line slices. In A/B testing, the rule layer alone eliminates nearly all violations proactively.
- **Hard Guard (`hooks.json` + `bin/context-guard` / `run-guard.sh`)**: `hooks.json` directly `exec`s `./bin/context-guard` inside Antigravity's outer `sh -c` (saving an extra `/bin/sh` fork; falling back seamlessly to `run-guard.sh` -> stdlib Python 3). Enforces a 250-line cap, a 32 KB byte cap on both unbounded and ranged reads (honoring `EndLine`-only slices and `ByteOffset` pagination), `StartLine <= EndLine` validation, structured `Next:` handoff hints (with opt-in `AGY_CONTEXT_GUARD_OUTLINE=1` UTF-8-safe `ast-grep outline` on deny), a session-isolated 60-second unchanged duplicate-range read guard protected by non-blocking `flock`, a `<0.05 ms` `paused` sentinel, long-context image read circuit-breaking (`AGY_CONTEXT_GUARD_IMAGE_KB=400`), and exception-only 256 KB rotating `events.jsonl` telemetry. In default `clamp` mode (`AGY_CONTEXT_GUARD_MODE=clamp`), safe oversized line requests are rewritten in-place to 200-line slices via Antigravity's native `overwrite` contract.
- **SessionStart Snapshot (`scripts/session_start.py`)**: Resolves `workspacePaths` per Antigravity's `SessionStart` hook contract, reads `.git/HEAD` directly (`<0.1 ms`, zero fork) plus bounded tracked-only `git status`, prioritizes `manifests:` before `tree:`, and stays under 1.2 KB with fail-open `{}` semantics under restricted Desktop `PATH`s.
- **Zero-Dependency Portability & Control Plane**: `skills/agy-tune/scripts/run.py` self-locates plugin scripts (and falls back to `$AGY_HOME/config/plugins/agy-tune` in standalone skill mode). `scripts/control.py` resolves `$AGY_CONTEXT_GUARD_DATA_DIR` -> `$PLUGIN_DATA` -> `$AGY_HOME/antigravity-cli/plugin_data/agy-tune` -> `$TMPDIR/agy-tune-data-<uid>` so CLI/Skill `status`/`pause`/`resume`/`ledger` stay synchronized with live hooks.
- **Self-Audit, Floors & Interleaved A/B (`doctor.py` + `audit_context_bloat.py` + `bench.py`)**: Computes practical floor headroom (per-dimension, no cross-offsetting), streams `transcript.jsonl` with `mtime` pre-filtering and corrupted-line tolerance, and runs `control -> candidate -> control` interleaved A/B benchmarks with mandatory correctness gates and experiment ledger plateau detection.

## 3. Sanitized Benchmark Summary (macOS arm64, `agy 1.5.14`)

| Metric | Before | After `agy-tune` | Delta |
| :--- | :--- | :--- | :--- |
| Multi-file exploration peak context (A/B same prompt) | 79.9k tokens | **44.2k tokens** | **-44.8%** |
| Multi-file exploration new input / cache read | 82.0k / 277.0k | **44.2k / 102.8k** | **-46.1% / -62.9%** |
| Hook latency on 50 KB minified file (20 runs) | 288.1 ms (Python) | **7.2 ms (Native C)** | **-97.5% (39.8x faster)** |
| Hook latency on small slice p95 (20 runs) | 333.7 ms (Python) | **99.1 ms (Native C)** | **-70.3%** |
| Idle fake-disabled MCP child processes per session | 1 per `agy` process | **0** | **-100%** |

## 4. MECE Ecosystem Synergy (`argo-search` / `local-seek` + `agy-tune` + `rtk`)

`agy-tune` has zero external dependencies by design, and composes cleanly across three orthogonal layers:

- **Upstream Local Retrieval ([`argo-search`](https://github.com/taxueseek/argo) -> `local-seek` sub-skill)**: Provides `argo seek --outline`, `--dot`, `--count`, `--structural`, and BM25F-ranked local search to pinpoint exact files and line numbers before reading.
- **Midstream Read Guard & Governance (`agy-tune`)**: Enforces `read_file` line/byte caps via a zero-fork router (`~4.5 ms` median) and audits static prefix bloat, zombie MCP servers, and session transcripts.
- **Side-Channel Command Compression ([`rtk`](https://github.com/rtk-ai/rtk))**: Compresses `run_command` stdout/stderr noise.

Each layer operates on disjoint responsibilities and tool matchers with zero overlap.
