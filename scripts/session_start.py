#!/usr/bin/env python3
"""agy-tune SessionStart snapshot hook (Python fallback when native C binary absent)."""
from __future__ import annotations
import json, os, re, sys

MAX_BYTES = 800
SKIP = {".git",".hg",".svn","node_modules","dist","build","__pycache__",".venv","venv",".next",".nuxt","target",".cache","coverage",".trash",".pytest_cache",".mypy_cache",".ruff_cache"}
DATED_RE = re.compile(r"^\d{4}-\d{2}-\d{2}_")

def _read_branch(cwd: str) -> str:
    cur = cwd
    for _ in range(6):
        dg = os.path.join(cur, ".git")
        gd = dg if os.path.isdir(dg) else ""
        if not gd and os.path.isfile(dg):
            try:
                ln = open(dg, encoding="utf-8", errors="ignore").readline().strip()
                if ln.startswith("gitdir:"):
                    rel = ln[7:].strip()
                    gd = rel if os.path.isabs(rel) else os.path.normpath(os.path.join(cur, rel))
            except OSError: return ""
        if gd:
            try:
                hd = open(os.path.join(gd, "HEAD"), encoding="utf-8", errors="ignore").readline().strip()
                if hd.startswith("ref: refs/heads/"): return hd[16:] or "HEAD"
                return hd[5:] if hd.startswith("ref: ") else (hd[:12] or "HEAD")
            except OSError: return ""
        par = os.path.dirname(cur)
        if par == cur: break
        cur = par
    return ""

def build_snapshot(cwd: str) -> str:
    parts = [f"[agy-tune snapshot] project={os.path.basename(cwd) or cwd}"]
    br = _read_branch(cwd)
    if br: parts.append(f"git: {br}")
    hints = []
    pkg = os.path.join(cwd, "package.json")
    if os.path.isfile(pkg):
        try:
            sc = json.load(open(pkg, encoding="utf-8")).get("scripts")
            if isinstance(sc, dict) and sc: hints.append("npm: " + ",".join(list(sc)[:8]))
        except Exception: pass
    for mk in ("pyproject.toml", "Makefile", "Cargo.toml", "go.mod"):
        if os.path.isfile(os.path.join(cwd, mk)): hints.append(mk)
    if hints: parts.append("manifests: " + " | ".join(hints))
    try:
        ents = sorted(os.scandir(cwd), key=lambda e: (not e.is_dir(follow_symlinks=False), e.name))
        items, dated = [], 0
        for e in ents:
            if e.name in SKIP or (e.name.startswith(".") and e.name not in (".agents", ".github")): continue
            if DATED_RE.match(e.name): dated += 1; continue
            if len(items) >= 18: break
            if e.is_dir(follow_symlinks=False):
                subs = []
                try:
                    for s in sorted(os.scandir(e.path), key=lambda x: x.name):
                        if s.name not in SKIP and not s.name.startswith("."):
                            subs.append(s.name + ("/" if s.is_dir(follow_symlinks=False) else ""))
                            if len(subs) >= 3: break
                except OSError: pass
                items.append(f"{e.name}/[{','.join(subs)}]" if subs else f"{e.name}/")
            else:
                items.append(e.name)
        if items: parts.append("tree: " + ", ".join(items) + (f" (+{dated} dated)" if dated else ""))
    except OSError: pass
    txt = "\n".join(parts)
    enc = txt.encode("utf-8")
    return (enc[:MAX_BYTES - 16].decode("utf-8", errors="ignore").rstrip() + "\n...(truncated)") if len(enc) > MAX_BYTES else txt

def main() -> int:
    if os.environ.get("AGY_SESSION_START_DISABLED", "").strip() == "1":
        sys.stdout.write("{}\n"); return 0
    try:
        raw = sys.stdin.read()
        p = json.loads(raw) if raw.strip() else {}
        if not isinstance(p, dict): p = {}
    except Exception: p = {}
    ws = p.get("workspacePaths") or p.get("workspace_paths")
    cwd = next((os.path.abspath(x.strip()) for x in ws if isinstance(x, str) and x.strip()), "") if isinstance(ws, list) else ""
    if not cwd:
        for k in ("cwd", "workspace", "workspacePath", "workspace_path", "root"):
            v = p.get(k)
            if isinstance(v, str) and v.strip(): cwd = os.path.abspath(v.strip()); break
    cwd = os.path.normpath(cwd or os.getcwd())
    home = os.path.normpath(os.path.expanduser("~"))
    if not os.path.isdir(cwd) or cwd in ("/", "/Users", "/home", "/System", "/tmp", "/private/tmp", home):
        sys.stdout.write("{}\n"); return 0
    sys.stdout.write(json.dumps({"systemMessage": build_snapshot(cwd)}, ensure_ascii=False, separators=(",", ":")) + "\n")
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
