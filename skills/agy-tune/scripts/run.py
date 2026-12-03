#!/usr/bin/env python3
"""Self-locating skill entrypoint that dispatches to plugin root scripts."""
from __future__ import annotations

import os
from pathlib import Path
import runpy
import sys

DISPATCH = {
    "doctor": ("doctor.py", False),
    "audit": ("audit_context_bloat.py", False),
    "bench": ("bench.py", False),
    "status": ("control.py", True),
    "pause": ("control.py", True),
    "resume": ("control.py", True),
    "ledger": ("control.py", True),
}


def main() -> int:
    if len(sys.argv) < 2 or sys.argv[1] in ("-h", "--help"):
        cmds = ", ".join(DISPATCH)
        sys.stderr.write(f"Usage: run.py <{cmds}> [args...]\n")
        return 0 if len(sys.argv) >= 2 else 2

    cmd = sys.argv[1]
    entry = DISPATCH.get(cmd)
    if entry is None:
        sys.stderr.write(f"agy-tune: unknown command '{cmd}'. Available: {', '.join(DISPATCH)}\n")
        return 2

    script_name, pass_cmd = entry
    plugin_root = Path(__file__).resolve().parents[3]
    target = plugin_root / "scripts" / script_name
    if not target.is_file():
        agy_home = Path(os.environ.get("AGY_HOME") or (Path.home() / ".gemini")).expanduser()
        fallback = agy_home / "config" / "plugins" / "agy-tune" / "scripts" / script_name
        if fallback.is_file():
            target = fallback
        else:
            sys.stderr.write(
                f"agy-tune: script not found at {target} (standalone skill mode). "
                "Install the full plugin with: npx -y agy-tune install\n"
            )
            return 1

    sys.path.insert(0, str(target.parent))
    sys.argv = [str(target), *([cmd] if pass_cmd else []), *sys.argv[2:]]
    runpy.run_path(str(target), run_name="__main__")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
