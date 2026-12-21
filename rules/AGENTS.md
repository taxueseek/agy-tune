# AGY Tune — Fast I/O & Low-Token Rules

1. **Snapshot & locate first**: Reuse startup snapshot before `ls`/`git status`. Locate exact lines first (`rg -n` / `git ls-files`; avoid unquoted `&&`/`||` on Desktop read-only lookups). Cap unlocated parallel reads at `<=3`/turn.
2. **Tiered reads & image isolation**: Read small files (`<=300`L / `<=12` KB) directly; use targeted `StartLine`/`EndLine` (`<=400`L / `<=18` KB) for larger files; never re-read unchanged lines. In `>120k` sessions, delegate image reads to a subagent returning text only.
3. **Batch & byte-bound output**: Chain build/test with `&&` (or `;`) in one turn; bound stdout (`rg --max-columns 300`, `| head -c 65536`). Redirect daemon output (`> /tmp/job.log 2>&1`) to prevent `task-*.log` SSD write amplification.
4. **Minimal edits**: Edit directly when search uniquely identifies the line; merge adjacent edits into one `edit_file`; script mechanical edits across 5+ files.
5. **Conclusion-first**: Stop once verified. Lead with conclusion + file/line evidence; skip filler and code dumps.
