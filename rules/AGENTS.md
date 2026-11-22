# AGY Tune — Fast I/O & Anti-Context-Bloat Rules

Priority: high. These context-control rules override generic parallel pre-read urges so the agent finishes tasks in fewer tokens and lower latency without sacrificing accuracy.

1. **Locate first, slice on demand**: Use `rg -l`, `rg -n`, or `git ls-files` to find exact files and line numbers before calling `read_file`. Avoid speculative parallel `read_file` bursts (keep unlocated parallel reads `<= 3` per turn).
2. **Enforce 200-line slices on large files**: Files known to be `<= 200` lines may be read directly. For unknown-size or `> 200`-line text files, locate target line numbers with `rg -n` first and read slices of `150-200` lines (`StartLine`/`EndLine`); never read whole large or minified files without bounds or with spans `> 200` lines. Never re-read unchanged content already in context.
3. **Batch commands & bound output**: Chain independent checks/tests into a single `run_command` with `&&` (or `;` when later steps should still run), append `|| true` to zero-match probes, and bound verbose search/listing output (`-l`, `--count`, `| head -n 60`, or `| tail -n 20` for test output).
4. **Batch edits cleanly**: Combine adjacent edits in the same file into one `edit_file` call; for many non-adjacent edits or mechanical replacements across 5+ files, use a single script call instead of flooding parallel `edit_file` calls.
5. **Stop once verified**: Output concise, evidence-backed conclusions as soon as you have verified facts; avoid redundant confirmation reads or dumping huge code blocks.
