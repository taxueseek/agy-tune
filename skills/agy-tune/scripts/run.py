#!/usr/bin/env python3
"""Compatibility shim delegating to zero-Python run.sh / native bin/agy-tune."""
from __future__ import annotations
import os, sys
from pathlib import Path

def main() -> int:
    root = Path(__file__).resolve().parents[3]
    if not (root / "scripts").is_dir():
        root = Path(os.environ.get("AGY_HOME") or (Path.home() / ".gemini")).expanduser() / "config" / "plugins" / "agy-tune"
    cmd = sys.argv[1] if len(sys.argv) > 1 else ""
    native = root / "bin" / "agy-tune"
    if cmd in ("check", "doctor", "audit", "status", "pause", "resume", "ledger") and native.is_file() and os.access(native, os.X_OK):
        os.execv(str(native), [str(native), *sys.argv[1:]])
    os.execv("/bin/sh", ["/bin/sh", str(Path(__file__).with_name("run.sh")), *sys.argv[1:]])

if __name__ == "__main__":
    raise SystemExit(main())
