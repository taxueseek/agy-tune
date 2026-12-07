# AGY Tune — Fast I/O & Low-Token Rules

1. **Snapshot & locate first**: Read `[agy-tune snapshot]` before `ls`/`git status`. Locate exact lines first (CLI: `rg -n` / `git ls-files` / `ast-grep outline`; Desktop: allowlisted `grep -rn` / `git ls-files` with `|` only, avoid `&&`/`||`/`2>/dev/null` on lookups to skip cloud review). Cap unlocated parallel reads at `<=3`/turn.
2. **200-line slices & image isolation**: Read files `<=200` lines directly; slice larger files in `150-200`L windows (`StartLine`/`EndLine`); never re-read unchanged lines. In `>120k` sessions, delegate image reads to a subagent returning text only.
3. **Batch commands & bound output**: Chain build/test commands with `&&` (or `;`) in one turn; bound verbose output (`-l`, `--count`, `| head -n 60`, `| tail -n 20`).
4. **Minimal edits**: Edit directly when search uniquely identifies the line; merge adjacent edits into one `edit_file`; script mechanical edits across 5+ files.
5. **Conclusion-first**: Stop once verified. Lead with conclusion + file/line evidence; skip filler and code dumps.
