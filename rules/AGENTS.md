# AGY Tune — Fast I/O & Low-Token Rules

1. **Snapshot & locate first**: Read `[agy-tune snapshot]` before `ls`/`git status`. Locate exact lines first (CLI: `rg -n` / `git ls-files`; Desktop: allowlisted `grep -rn` / `git ls-files` with `|` only, avoid `&&`/`||`/`2>/dev/null` on lookups to skip cloud review). Cap unlocated parallel reads at `<=3`/turn.
2. **200-line slices & image isolation**: Read files `<=200` lines directly; slice larger files in `150-200`L windows (`StartLine`/`EndLine`); never re-read unchanged lines. In `>120k` sessions, delegate image reads to a subagent returning text only.
3. **Batch & byte-bound output**: Chain build/test with `&&` (or `;`) in one turn; bound output by bytes (`rg --max-columns 300 --max-columns-preview`, `| head -c 65536`; avoid bare `| head -n` on single huge lines). Redirect long/background output to a file (`> /tmp/job.log 2>&1`) to avoid task-*.log quadratic SSD writes.
4. **Minimal edits**: Edit directly when search uniquely identifies the line; merge adjacent edits into one `edit_file`; script mechanical edits across 5+ files.
5. **Conclusion-first**: Stop once verified. Lead with conclusion + file/line evidence; skip filler and code dumps.
