# agy-tune

**English** | [中文](README.zh.md) | [日本語](README.ja.md)

**Performance, token-saving, hot-control guard, and environment diagnostics plugin for Google Antigravity (`agy` CLI & Desktop).**

*Stop context bloat, keep `read_file` guard hooks at ~4.5–7 ms with instant pause/status, avoid desktop cloud-review traps, and audit your Antigravity setup — zero external dependencies.*

---

## How It Works

```mermaid
flowchart LR
  Agent["Agent Session\n(CLI / Desktop)"] --> Rules["rules/AGENTS.md\n(CLI rg / Desktop Allowlist + Short Replies)"]
  Agent --> Hook["PreToolUse: run-guard.sh\n(Zero-Fork Router)"]
  Hook --> Pause{"paused sentinel?\n(<0.05ms stat)"}
  Pause -- Yes --> Allow["allow"]
  Pause -- No --> Guard["bin/context-guard (C99 ~7ms)\nfallback: context_guard.py"]
  Guard -- "allow fast-path" --> Allow
  Guard -- "clamp / deny / dedup" --> Log["PLUGIN_DATA/events.jsonl\n(256KB rotate)"]
  User["User / Skill run.py"] --> Control["status / pause / resume\ndoctor / audit"]
  Log --> Control
```

1. **Anti-Bloat Rules (`rules/AGENTS.md`)**: Locate exact lines first, then read in 150–200 line slices; prefer `rg -n` on CLI and built-in read-only allowlist commands (`grep -rn`, `git ls-files` with `|`) on Antigravity Desktop to skip 2–3 s cloud review delays; keep final replies conclusion-first without dumping large code blocks.
2. **Millisecond Guard Hooks (`PreToolUse` + `SessionStart`)**: Dual cap at 250 lines and 32 KB, native `overwrite` auto-clamp to 200 lines by default, non-blocking `flock` 60 s duplicate-read dedup cache, long-context image read circuit breaker, `<0.05 ms` restart-free `pause` sentinel, and zero-write `allow` fast path with 256 KB rotating `events.jsonl` for instant `status` verification.
3. **Offline Diagnostics & Trend Audit (`doctor.py` + `audit_context_bloat.py`)**: Detect fake-disabled zombie MCP processes, static prefix token bloat, duplicate skills, and before/after session bloat trends.

---

## Measured Impact

Benchmarked on macOS (arm64) + `agy 1.5.14` with controlled A/B tasks (see [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)):

| Metric | Before | After | Delta |
| :--- | :--- | :--- | :--- |
| Peak context on broad multi-file investigation | 79.9k tokens | **44.2k tokens** | **-44.8%** |
| New input / cache read tokens on multi-file task | 82.0k / 277.0k | **44.2k / 102.8k** | **-46.1% / -62.9%** |
| 50 KB single-line minified file guard latency (20-run median) | 288.1 ms (Python) | **7.2 ms (Native C)** | **-97.5% (39.8x faster)** |
| `run-guard.sh` zero-fork router pass-through (median / p95) | 9.39 ms / 15.46 ms | **4.55 ms / 5.04 ms** | **-51.5% / -67.4%** |
| Fake-disabled MCP zombie subprocesses per session | 1 / session | **0** | **Eliminated** |

---

## Quick Install (1 Minute)

### Option 1: One-command npm / npx install (Recommended)

Installs the full Antigravity plugin (`rules`, `PreToolUse`/`SessionStart` hooks, built-in `agy-tune` skill), compiles the native C99 guard, and enables it automatically:

```bash
npx -y agy-tune install
```

### Option 2: Let Antigravity install it for you

Send this message directly in Antigravity:

```text
Please install the full agy-tune Antigravity plugin (rules, PreToolUse hook, and diagnostics skill) by running `npx -y agy-tune install`, then run `status` and `doctor` to verify the native C guard is active.
```

### Option 3: Install via `agy plugin install`

```bash
agy plugin install https://github.com/taxueseek/agy-tune
# Optional: compile the native C99 guard in ~0.2s (falls back to stdlib Python 3 automatically)
~/.gemini/config/plugins/agy-tune/scripts/build-native.sh
```

### Option 4: Try the diagnostics skill via `skills.sh`

```bash
npx skills add taxueseek/agy-tune
```

> Note: Installing only the standalone skill via `skills.sh` enables `doctor`, `audit`, and guard control; run `npx -y agy-tune install` to activate the full `PreToolUse` native C guard and `rules/AGENTS.md`.

---

## Control & Diagnostics

```bash
# 1. Check guard mode (Native C / Python), pause state, and recent clamp/deny events
npx -y agy-tune status

# 2. Pause or resume the read_file guard without restarting your session
npx -y agy-tune pause
npx -y agy-tune resume

# 3. Audit environment hygiene & practical floor headroom (zombie MCPs, prefix tokens, skills, hooks)
npx -y agy-tune doctor --workspace "$PWD"

# 4. Audit historical session context bloat, cache hit ratio, and period trends
npx -y agy-tune audit --since 2026-11-01

# 5. Run interleaved A/B benchmark with correctness gates (local guard or end-to-end `agy -p`)
npx -y agy-tune bench guard --samples 7
npx -y agy-tune bench agy --samples 3 --control-args "--effort low" --candidate-args "--effort medium"

# 6. Record or inspect tuning experiments, negative results, and plateau detection
npx -y agy-tune ledger show
npx -y agy-tune ledger add --lever "trim-heavy-desc" --verdict keep --delta-tokens -420 --reason "Trimmed 4 verbose SKILL.md descriptions"
```

Inside Antigravity, you can also click the suggested prompts in the plugin panel or ask directly: *"Check agy-tune status"*, *"Pause agy-tune guard temporarily"*, or *"Audit and optimize my Antigravity setup with agy-tune"*.

---

## Environment Variables

| Variable | Default | Description |
| :--- | :--- | :--- |
| `AGY_CONTEXT_GUARD_MAX_LINES` | `250` | Maximum allowed lines / slice span per `read_file` call |
| `AGY_CONTEXT_GUARD_MAX_BYTES` | `32768` | Maximum allowed bytes per `read_file` call (covers both unbounded and sliced single-line minified files) |
| `AGY_CONTEXT_GUARD_DEDUP_SEC` | `60` | Duplicate-read dedup window in seconds within the same session for unchanged files (`0` to disable; isolated by session ID and invalidated on `mtime`/`size` change) |
| `AGY_CONTEXT_GUARD_IMAGE_KB` | `400` | Long-context image read circuit-breaker threshold in KB of `transcript.jsonl` (blocks direct main-session image `read_file` to protect prompt cache; `0` to disable) |
| `AGY_CONTEXT_GUARD_MODE` | `clamp` | Oversized read handling: `clamp` (default, auto-clamps to 200 lines via Antigravity native `overwrite` and allows immediately, saving 1 retry turn) or `deny` (hard block) |
| `AGY_CONTEXT_GUARD_OUTLINE` | `0` | Optional slow-path enhancement (`1` to enable): when oversized source-code reads are denied and local `ast-grep` (>= 0.51) is installed, inlines a `<=1600 B` symbol outline (200 ms timeout, zero-dependency fail-open) directly into the deny reason |
| `AGY_CONTEXT_GUARD_DATA_DIR` | `PLUGIN_DATA` | Override directory for `paused` sentinel, dedup cache, `events.jsonl`, and `tuning-ledger.jsonl` (defaults to `PLUGIN_DATA`, then `$TMPDIR/agy-tune-data-<uid>`) |
| `AGY_TUNE_LEDGER_FILE` | `<DATA_DIR>/tuning-ledger.jsonl` | Optional explicit path for the tuning experiment ledger JSONL file |
| `AGY_HOME` | `~/.gemini` | Override diagnostics root directory for `doctor.py` and `audit_context_bloat.py` |

---

## Optional 3-Layer Stack

| Layer | Tool | Role & Install |
| :--- | :--- | :--- |
| **Upstream Local Search** | [`argo-search`](https://github.com/taxueseek/argo) (`local-seek`) | `argo seek --outline` for structure, `--dot` for hidden dirs/symlinks, `--count` before reading. Install: `npx -y argo-search` |
| **Midstream Read Guard & Audit** | **`agy-tune`** (this plugin) | `read_file` 250-line / 32 KB guard (~4.5 ms), instant pause/resume, anti-bloat rules, environment doctor & trend audit. Install: `npx -y agy-tune install` |
| **Sidecar Shell Compression** | [`rtk`](https://github.com/rtk-ai/rtk) | Compresses noisy `run_command` shell output; operates on a disjoint tool set with zero conflict. |

---

## Scope & Limitations

- **Verified Platforms**: macOS (arm64) verified with C/Python parity unit tests, restricted `PATH=/usr/bin:/bin` smoke tests (`scripts/smoke.sh`), and live sessions; Linux compatible with POSIX shell and `flock`; Windows does not yet support the POSIX `run-guard.sh` entrypoint and `flock`.
- **CLI vs Desktop**: `PreToolUse` guard and `rules/AGENTS.md` apply to both `agy` CLI and Antigravity Desktop. Desktop's built-in cloud-review allowlist may evolve across releases. `audit_context_bloat.py` scans `~/.gemini/antigravity-cli/brain/` session logs by default.
- **Privacy**: 100% local and offline — zero network calls, zero extra LLM calls. `events.jsonl` stores only timestamps, actions, file basenames, and line ranges (never file contents) and rotates automatically at 256 KB.

---

## Uninstall

```bash
npx -y agy-tune uninstall
# Or via native agy CLI
agy plugin disable agy-tune && agy plugin uninstall agy-tune
```

---

## Project Layout

```text
agy-tune/
├── package.json                 # npm manifest (npx -y agy-tune install)
├── plugin.json                  # Antigravity native plugin manifest (with suggestedPrompts)
├── hooks.json                   # PreToolUse & SessionStart hooks (relative paths)
├── rules/AGENTS.md              # Anti-context-bloat rules (CLI + Desktop allowlist-aware)
├── skills/agy-tune/
│   ├── SKILL.md                 # Built-in diagnostics & hot-control skill
│   └── scripts/run.py           # Self-locating entrypoint wrapper
├── scripts/
│   ├── cli.js                   # Zero-dependency Node CLI (install/uninstall/status/pause/resume/doctor/audit)
│   ├── run-guard.sh             # Zero-fork native C / Python router (restricted PATH safe)
│   ├── build-native.sh          # Optional local C99 build script
│   ├── context_guard.c          # Zero-dependency C99 guard (paused sentinel + flock + 256KB rotating log)
│   ├── context_guard.py         # Pure stdlib Python fallback (behavior parity with C99)
│   ├── control.py               # Runtime control plane (status / pause / resume)
│   ├── doctor.py                # Environment diagnostics
│   ├── audit_context_bloat.py   # Historical context bloat, cache hit & quota audit
│   ├── session_start.py         # SessionStart cold-start micro-snapshot hook (<=1.2KB, 200ms timeout)
│   └── smoke.sh                 # Restricted-PATH end-to-end smoke test
├── tests/test_agy_tune.py       # C/Python parity, SSOT & control-plane unit tests
└── docs/ARCHITECTURE.md         # First-principles architecture & benchmark report
```

## License

[MIT](LICENSE) © 2026 [taxueseek](https://github.com/taxueseek)
