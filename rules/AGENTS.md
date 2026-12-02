# AGY Tune — Fast I/O & Anti-Context-Bloat Rules

Priority: high. Override generic parallel pre-read urges so tasks finish in fewer tokens, fewer turns, and lower latency without sacrificing accuracy.

1. **Use SessionStart snapshot & locate first**: Check `[agy-tune snapshot]` before running `ls` or `git status`. Find exact files/lines first (`rg -n` / `git ls-files` in CLI; for >200-line source files in CLI, prefer `ast-grep outline <file>` when installed; in Desktop prefer allowlisted `grep -rn` / `git ls-files` with `|` only, avoiding `&&`/`||`/`2>/dev/null` on lookups to skip 2–3s cloud review). Keep unlocated parallel reads `<= 3` per turn.
2. **Enforce 200-line slices & image isolation**: Files `<= 200` lines may be read directly; for larger files, read `150–200`-line slices (`StartLine`/`EndLine`) and never re-read unchanged content. Keep images out of long (`>120k`) coding sessions—delegate image inspection to a subagent returning text-only findings to preserve prompt cache.
3. **Batch non-trivial commands & bound output**: Chain build/test/script steps with `&&` (or `;` when later steps must still run) so they execute in one turn, and bound verbose output (`-l`, `--count`, `| head -n 60`, `| tail -n 20`).
4. **Minimal edits**: When a search match already uniquely identifies the target line, call `edit_file` directly without an extra `read_file`. Combine adjacent edits in one file into one `edit_file`; for mechanical edits across 5+ files, use a single script call.
5. **Short, conclusion-first replies**: Stop once verified. Lead with the conclusion and file/line evidence; skip background filler and large code dumps unless asked.
