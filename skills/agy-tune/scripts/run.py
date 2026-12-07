#!/usr/bin/env python3
"""Self-locating skill entrypoint: prefers native C binary for zero-overhead commands."""
from __future__ import annotations
import os, runpy, sys
from pathlib import Path

NATIVE_CMDS = {"status", "pause", "resume", "audit"}
PY_DISPATCH = {
    "doctor": ("doctor.py", False),
    "audit": ("audit_context_bloat.py", False),
    "bench": ("bench.py", False),
    "compact": ("auto_compact.py", False),
    "status": ("control.py", True),
    "pause": ("control.py", True),
    "resume": ("control.py", True),
    "ledger": ("control.py", True),
}

def main() -> int:
    if len(sys.argv) < 2 or sys.argv[1] in ("-h", "--help"):
        sys.stderr.write(f"Usage: run.py <{', '.join(PY_DISPATCH)}> [args...]\n")
        return 0 if len(sys.argv) >= 2 else 2
    cmd = sys.argv[1]
    if cmd not in PY_DISPATCH:
        sys.stderr.write(f"agy-tune: unknown command '{cmd}'. Available: {', '.join(PY_DISPATCH)}\n")
        return 2
    plugin_root = Path(__file__).resolve().parents[3]
    if not (plugin_root / "scripts").is_dir():
        agy_home = Path(os.environ.get("AGY_HOME") or (Path.home() / ".gemini")).expanduser()
        plugin_root = agy_home / "config" / "plugins" / "agy-tune"
    native = plugin_root / "bin" / "context-guard"
    if cmd in NATIVE_CMDS and native.is_file() and os.access(native, os.X_OK):
        os.execv(str(native), [str(native), cmd, *sys.argv[2:]])
    script_name, pass_cmd = PY_DISPATCH[cmd]
    target = plugin_root / "scripts" / script_name
    if not target.is_file():
        sys.stderr.write(f"agy-tune: script not found at {target}. Run: npx -y agy-tune install\n")
        return 1
    sys.path.insert(0, str(target.parent))
    sys.argv = [str(target), *([cmd] if pass_cmd else []), *sys.argv[2:]]
    runpy.run_path(str(target), run_name="__main__")
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
