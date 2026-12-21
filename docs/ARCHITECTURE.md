# AGY Tune Architecture (v1.5.1)

## 1. First-Principles Cost & Latency Model

```text
Total Latency    = Turns * TTFT(~6-8s) + CloudReviews * (~1.4s) + Decode + HookLatency + LocalExec
Total Token Cost = Turns * StaticPrefix + Sum(UncachedToolOutputs) + CompactionPenalty
```

On macOS arm64, Antigravity executes command hooks via `/bin/sh -c` (~2.0 ms) plus Mach-O binary startup (~1.5–2.2 ms), setting a ~3.5–4.2 ms physical floor per active hook. Built-in `read_file` is Tier-1 local allowlisted (~7 ms, 46 KB / 800 lines, 0 cloud review). Therefore:
1. **Tiered read budgets protect context without adding extra TTFT turns**: Unbounded reads clamp at `300L / 12 KiB`, while explicit ranged reads (`StartLine`/`EndLine`) allow up to `400L / 18 KiB` so targeted reads are not split into extra ~6–8s round-trips.
2. **Rich zero-fork startup context with explicit coexistence**: `SessionStart` reads `.git/HEAD`, `.git/logs/HEAD` (last 3 commits), and `Makefile` targets in pure C (~2.5 ms, UTF-8 safe truncation), and auto-yields when `agy-fast` is enabled to eliminate duplicate snapshots.
3. **MECE modular single-binary C99 core**: `src/` splits Guard, Session, Doctor, Audit, and Ledger into self-evident files compiled into one ~160 KB `bin/agy-tune` binary with zero runtime dependencies.
4. **Dual-ledger observability**: `audit` reports both the Token Ledger and the Latency/Turn Attribution Ledger (single-tool turn ratio, consecutive same-tool turns, read-only shell share, solo UI turns, cache drop causes); `doctor` natively audits prefix bloat, `agy-fast` coexistence, stale disabled MCP caches, Skill ROI, and Antigravity storage (`--storage`, `--clean-safe`).

## 2. Modular C99 Core (`src/` -> `bin/agy-tune`) + Minimal Python Support

- **`src/agy_tune.h` & `src/common.c`**: Unified `AGY_TUNE_*` env resolution (with backward-compatible `AGY_CONTEXT_GUARD_*` aliases & deprecation reporting), UTF-8 safe truncation, minimal JSON scanner, `agy-fast` coexistence detection, state/event helpers.
- **`src/guard_read.c`**: Tiered `read_file` budget (`300L/12 KiB` unbounded, `400L/18 KiB` ranged), byte-fit clamping, session-scoped dedup v2 (`read-cache-<uid>.bin`), and `>=120k` long-context image read hard guard.
- **`src/guard_cmd.c`**: Deterministic `run_command` safety guardrail (critical `rm`, secret stdout, `git push`/`tag`/`reset --hard`, remote pipe-to-shell, destructive SQL, unredirected daemon SSD write-amplification guard, safe `mktemp`/scratch var tracking).
- **`src/session.c`**: Zero-fork `session-start` (git branch + recent 3 commits + `Makefile` targets + UTF-8 safe tree + `agy-fast` auto-yield), `post-compact` single-ring incremental restore (`restore-state.bin`), opt-in `stop-compact`.
- **`src/diag_doctor.c`**: Prefix & unhobble prompt audit, multi-plugin coexistence/conflict checks, CLI & Desktop stale disabled MCP cache scanner, `--skill-roi` 2D matrix, `--storage` Antigravity storage audit (`conversation_summaries.db`, `brain/`, `task-*.log`), and `--clean-safe` (including stale `>7d >=10MB` task logs).
- **`src/diag_audit.c`**: Incremental binary-cached (`AUDIT_CACHE_MAGIC = 0x41475933`) Token + Latency/Turn attribution audit (~9 ms warm).
- **`src/ledger.c` & `src/main.c`**: `status`, `pause`/`resume`, `ledger`, one-shot `check`, and self-evident `--help`.
- **Minimal Python Support**: `scripts/fallback.py` (fail-open when no C compiler is present), `scripts/auto_compact.py` (opt-in ACP compaction), `scripts/bench.py` (interleaved A/B harness). Redundant `run.py`, `ssd_audit.py`, and `bin/context-guard` removed.

## 3. MECE Ecosystem Coexistence (`agy-fast` + `agy-tune` + `rtk`)

- **`agy-fast` (optional batching MCP)**: Cuts `Turns` and serial `sir_flash_lite` cloud reviews via batched search/edit/checks. Recommended with `--rules-profile compact`.
- **`agy-tune` (zero-dependency C99 governance & guardrails)**: Enforces hard runtime guardrails (`read_file`, `run_command`, `post-compact`), auto-yields `SessionStart` when `agy-fast` is enabled, and delivers ~17 ms full-environment & dual-ledger diagnostics.
- **`rtk` (optional stdout compressor)**: Compresses verbose `run_command` output orthogonally beside `cmd-guard`.
