# AGY Tune Architecture (v1.6.0)

## 1. First-Principles Cost & Latency Model

```text
Total Latency    = Turns * TTFT(~6-8s) + CloudReviews * (~1.4s) + Decode + HookLatency + LocalExec
Total Token Cost = Turns * StaticPrefix + Sum(UncachedToolOutputs) + CompactionPenalty
```

On macOS arm64, Antigravity executes command hooks via `/bin/sh -c` (~2.0 ms) plus Mach-O binary startup (~1.5–2.2 ms), setting a ~3.5–4.2 ms physical floor per active hook. Built-in `read_file` is Tier-1 local allowlisted (~7 ms, 46 KB / 800 lines, 0 cloud review). Therefore:
1. **Monotonic byte-fit tiered read budgets & multimodal safety**: Unbounded reads clamp smoothly to byte-fit lines within `200L / 12 KiB` (only denying truly single-line minified blobs where line 1 alone exceeds the byte cap), while explicit ranged reads (`StartLine`/`EndLine`) allow `400L / 18 KiB` and clamp monotonically to `400L / 18 KiB` without a `400→200` cliff. Antigravity CLI 1.6.4 multimodal options (`DocumentOptions`/`SpreadsheetOptions`/`AudioOptions`/`VideoOptions`/`ImageOptions`) and non-text formats (`.docx`/`.xlsx`/`.pptx`/`.heic`/`.webm`/etc.) never receive `StartLine`/`EndLine` overwrites.
2. **Rich zero-fork startup context with subagent & `agy-fast` auto-yield**: `SessionStart` reads `.git/HEAD`, `.git/logs/HEAD` (last 3 commits), and `Makefile` targets in pure C (~2.6 ms, UTF-8 safe truncation), and auto-yields `{}` both in subagents/swarm workers (`rootConversationId != conversationId`) and when `agy-fast` is enabled.
3. **MECE modular single-binary C99 core & dual-surface runtime detection**: `src/` splits Guard, Session, Doctor, Audit, and Ledger into 8 self-evident modules compiled into one ~166 KB `bin/agy-tune` binary with zero runtime dependencies. Runtime hooks derive active surface (`antigravity-cli`, `antigravity`, `antigravity-ide`) from `transcriptPath`/`artifactDirectoryPath`, and `cmd-guard` recognizes scratch paths across all three surfaces.
4. **Dual-ledger observability & multi-surface storage hygiene**: `audit` reports both the Token Ledger (aligned to `300L`/`400L` tiered budgets) and the Latency/Turn Attribution Ledger; `doctor` audits prefix bloat, workspace `.agents/hooks.json`, `agy-fast` coexistence, CLI 1.6+ disabled MCPs, Skill ROI, and multi-surface storage (`--storage --surface cli|app|ide|all`, including `conversations/` with `agy conversations compact|clean` hints).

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
