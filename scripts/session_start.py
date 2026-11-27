#!/usr/bin/env python3
"""agy-tune SessionStart snapshot hook (zero-dependency, fail-open, <=1.2 KB).

Emits a compact workspace snapshot once per session so the agent skips
cold-start `ls` / `git status` / manifest-discovery turns.
"""

from __future__ import annotations

import json
import os
import subprocess
import sys
import time

MAX_BYTES = 1200
DEADLINE_SEC = 0.20
SKIP_DIRS = {
    ".git", ".hg", ".svn", "node_modules", "dist", "build", "__pycache__",
    ".venv", "venv", ".next", ".nuxt", "target", ".cache", "coverage",
    ".trash", ".pytest_cache", ".mypy_cache", ".ruff_cache",
}


def _fail_open() -> int:
    sys.stdout.write("{}\n")
    return 0


def _resolve_cwd(payload: dict) -> str:
    for key in ("cwd", "workspace", "workspacePath", "workspace_path", "root"):
        val = payload.get(key)
        if isinstance(val, str) and val.strip():
            return os.path.abspath(val.strip())
    return os.path.abspath(os.getcwd())


def _is_unsafe_root(cwd: str) -> bool:
    if not cwd or not os.path.isdir(cwd):
        return True
    norm = os.path.normpath(cwd)
    home = os.path.normpath(os.path.expanduser("~"))
    if norm in ("/", "/Users", "/home", "/System", "/tmp", "/private/tmp", home):
        return True
    return False


def _git_summary(cwd: str, deadline: float) -> str:
    rem = max(0.05, deadline - time.monotonic())
    try:
        br = subprocess.run(
            ["git", "rev-parse", "--abbrev-ref", "HEAD"],
            cwd=cwd,
            capture_output=True,
            text=True,
            timeout=min(0.08, rem),
        )
        if br.returncode != 0:
            return ""
        branch = br.stdout.strip() or "HEAD"
        rem = max(0.04, deadline - time.monotonic())
        st = subprocess.run(
            ["git", "status", "--short", "--untracked-files=normal"],
            cwd=cwd,
            capture_output=True,
            text=True,
            timeout=min(0.10, rem),
        )
        if st.returncode != 0:
            return f"git: {branch}"
        lines = [ln.rstrip() for ln in st.stdout.splitlines() if ln.strip()]
        if not lines:
            return f"git: {branch} (clean)"
        sample = ", ".join(ln.strip() for ln in lines[:5])
        extra = f" (+{len(lines) - 5} more)" if len(lines) > 5 else ""
        return f"git: {branch} (dirty={len(lines)}: {sample}{extra})"
    except (OSError, subprocess.TimeoutExpired):
        return ""


def _tree_summary(cwd: str, deadline: float) -> str:
    items: list[str] = []
    try:
        entries = sorted(os.scandir(cwd), key=lambda e: (not e.is_dir(follow_symlinks=False), e.name))
    except OSError:
        return ""
    for ent in entries:
        if time.monotonic() > deadline or len(items) >= 24:
            break
        name = ent.name
        if name in SKIP_DIRS or name.startswith(".") and name not in (".agents", ".github"):
            continue
        if ent.is_dir(follow_symlinks=False):
            sub_items: list[str] = []
            try:
                subs = sorted(os.scandir(ent.path), key=lambda s: s.name)
                for sub in subs:
                    if sub.name in SKIP_DIRS or sub.name.startswith("."):
                        continue
                    sub_items.append(f"{sub.name}/" if sub.is_dir(follow_symlinks=False) else sub.name)
                    if len(sub_items) >= 4:
                        break
            except OSError:
                pass
            items.append(f"{name}/[{','.join(sub_items)}]" if sub_items else f"{name}/")
        else:
            items.append(name)
    return "tree: " + ", ".join(items) if items else ""


def _scripts_summary(cwd: str) -> str:
    hints: list[str] = []
    pkg_path = os.path.join(cwd, "package.json")
    if os.path.isfile(pkg_path):
        try:
            with open(pkg_path, "r", encoding="utf-8") as fh:
                pkg = json.load(fh)
            scripts = pkg.get("scripts")
            if isinstance(scripts, dict) and scripts:
                keys = list(scripts.keys())[:8]
                hints.append("npm: " + ",".join(keys))
        except (OSError, json.JSONDecodeError):
            pass
    for marker in ("pyproject.toml", "Makefile", "Cargo.toml", "go.mod"):
        if os.path.isfile(os.path.join(cwd, marker)):
            hints.append(marker)
    return "manifests: " + " | ".join(hints) if hints else ""


def build_snapshot(cwd: str) -> str:
    deadline = time.monotonic() + DEADLINE_SEC
    parts = [f"[agy-tune snapshot] project={os.path.basename(cwd) or cwd}"]
    git_line = _git_summary(cwd, deadline)
    if git_line:
        parts.append(git_line)
    if time.monotonic() < deadline:
        tree_line = _tree_summary(cwd, deadline)
        if tree_line:
            parts.append(tree_line)
    scripts_line = _scripts_summary(cwd)
    if scripts_line:
        parts.append(scripts_line)

    text = "\n".join(parts)
    encoded = text.encode("utf-8")
    if len(encoded) > MAX_BYTES:
        text = encoded[: MAX_BYTES - 16].decode("utf-8", errors="ignore").rstrip() + "\n...(truncated)"
    return text


def main() -> int:
    if os.environ.get("AGY_SESSION_START_DISABLED", "").strip() == "1":
        return _fail_open()
    try:
        raw = sys.stdin.read()
        payload = json.loads(raw) if raw.strip() else {}
        if not isinstance(payload, dict):
            payload = {}
    except Exception:
        payload = {}

    cwd = _resolve_cwd(payload)
    if _is_unsafe_root(cwd):
        return _fail_open()

    try:
        snapshot = build_snapshot(cwd)
        resp = {
            "injectSteps": [
                {
                    "systemMessage": {
                        "systemMessage": snapshot,
                    }
                }
            ]
        }
        sys.stdout.write(json.dumps(resp, ensure_ascii=False) + "\n")
        return 0
    except Exception:
        return _fail_open()


if __name__ == "__main__":
    raise SystemExit(main())
