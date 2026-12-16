# AGY Tune Architecture (v1.5.0)

## 1. First-Principles Cost Model

```text
Total Token Cost = Turns * StaticPrefix + Sum(ToolOutputs) + CompactionPenalty
Total Latency    = ColdStart + Sum(ModelInference + HookLatency + ToolExecution) + OutputLatency
```

On macOS arm64, Antigravity executes command hooks via `/bin/sh -c` (~2.0 ms) plus Mach-O binary startup (~1.8–2.2 ms), setting a ~3.8–4.2 ms physical floor per active hook. The highest-leverage wins therefore come from:
1. **Eliminating dead/idle hook runs** (`Stop` hook disabled by default until opted in via `compact --enable`; `PreInvocation` `post-compact` shortcuts via `stat` size + step marker with zero 64 KB transcript reads on unchanged turns).
2. **Fixing broken startup context** (`SessionStart` emits Antigravity's strict protojson `injectSteps` contract so cold sessions skip exploratory `ls`/`git status` turns).
3. **Collapsing multi-process Python diagnostics into one native C99 engine** (`bin/agy-tune` handles all hooks + `doctor`/`audit`/`status`/`ledger`/`check` in a single binary; `run.sh` dispatches zero-fork, zero-Python).
4. **Trimming static prefix bloat** (deduplicating skill symlinks and cleaning ghost plugin entries).

## 2. Single-Engine Native Core + Thin Fallback

- **Unified Native C99 Engine (`scripts/context_guard.c` -> `bin/agy-tune`, symlinked as `bin/context-guard`)**:
  - `guard`: 250-line / 8.8 KiB (9,011 B) budgets aligned under Antigravity's ~10 KB tool-output spill cliff; byte-fit clamp trims the EndLine so dense files still get a useful slice instead of a denial; single-pass `scan_file_lb`, hashed 56-byte dedup ring (`read-cache-<uid>.bin`, 7 KB max), session-scoped dedup with partial-overlap trimming (cleared per-session on compaction), minified guard, and `>120k` long-context image read guard (`IMG_EXTS` checked against latest transcript context tokens).
  - `cmd-guard`: deterministic `run_command` guardrail (`deny` for recursive `rm` on critical paths and secret printing including `.env`, SSH keys, cloud/npm/git credentials; `force_ask` for workspace-root `rm -r`, parent traversal, recursive rm outside workspace/tmp, all `git push` and `git tag` creation, `git reset --hard`/`clean -f`, docker prune, destructive SQL, remote download piped to a shell, and agy-tune self-disable; strips wrappers such as `sudo`/`env`/`command`, inspects `sh -c`/`bash -c`, `$()` and backticks up to depth 3, and tracks in-command `mktemp`/`brain/.../scratch` safe temp vars to avoid false-positive prompts).
  - `session-start`: emits strict `{"injectSteps":[{"systemMessage":{"systemMessage":"..."}}]}` (<=800 B, direct `.git/HEAD` read, full directory scan before sorting with `BIN_EXTS` media filtering).
  - `post-compact` & `stop-compact`: prefer stdin `transcriptPath` (CLI / Antigravity 2.0 / IDE compatible); `post-compact` stores per-session `<step, fsize>` in a single 64-slot ring (`restore-state.bin`), scans only incremental transcript growth on normal turns, and clears only the compacted session's dedup cache entries; `compact --enable` writes an `auto-compact.enabled` sentinel so the Stop hook works without process environment variables.
  - `doctor` / `audit` / `status` / `pause` / `resume` / `ledger` / `check`: native C99 diagnostics including unhobble prompt audit, ghost plugin detection, full hook-budget accounting (global lifecycle hooks, wildcard matchers, stacked `run_command` hooks), Top-10 heavy skill path reporting, `--skill-roi` (2D token cost × 30d actual `read_file` usage matrix), `--clean-safe` (0-byte crash logs, old CLI logs, legacy `restore-*.step` / `read-cache-*.tsv`), incremental transcript-full audit (`transcript_full.jsonl` with fallback), per-event saved-byte accounting (clamp/deny/dedup), and 1-shot `check`.
- **Minimal Python Layer**:
  - `scripts/fallback.py` (~300L): fail-open fallback only when no C compiler is available (parity for guard/cmd-guard/session-start/status/pause/resume).
  - `scripts/auto_compact.py` (~218L): opt-in ACP background compaction worker + `--enable`/`--disable` hook toggle.
  - `scripts/bench.py` (~131L): interleaved A/B benchmark harness recording verdicts via `bin/agy-tune ledger add`.
- **Zero-Fork Entrypoint (`skills/agy-tune/scripts/run.sh`)**: pure POSIX parameter expansion + `exec` to `bin/agy-tune`.

## 3. Ecosystem Coexistence (`argo` + `agy-tune` + `rtk`)

- `agy-tune` (`read_file` guard + `run_command` safety guardrail + `SessionStart` + diagnostics) and `rtk` (`run_command` output compression) both attach to `PreToolUse` (`run_command`) with orthogonal responsibilities (safety gating vs stdout compression). `doctor` explicitly surfaces stacked `run_command` hooks for visibility.
