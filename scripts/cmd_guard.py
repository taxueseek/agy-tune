#!/usr/bin/env python3
"""Deterministic PreToolUse safety guardrail for run_command (stdlib fallback for bin/context-guard cmd-guard)."""
from __future__ import annotations

import json
import os
import re
import shlex
import sys
import time
from pathlib import Path

EVENT_ROTATE_BYTES = 262144
HOME = Path.home()

CATASTROPHIC_RM_TARGETS = {
    "/", "/*", "~", "~/", "$HOME", "${HOME}",
    str(HOME), str(HOME) + "/",
    "/home", "/etc", "/usr", "/var", "/boot", "/root",
    "/System", "/Applications", "/Library",
}

SECRET_READ_CMD_RE = re.compile(
    r"^(?:cat|head|tail|less|more|nl|bat|sed|awk|strings)\b"
)
SECRET_PATH_RE = re.compile(
    r"(?:^|[\s/\"'=])("
    r"\.env(?:\.(?:local|prod|production|staging|dev|development))?(?=[\s\"';|&]|$)"
    r"|\.modal\.toml"
    r"|antigravity-oauth-token"
    r"|oauth_creds\.json"
    r"|id_(?:ed25519|rsa)(?=[\s\"';|&]|$)"
    r")",
    re.IGNORECASE,
)
SAFE_ENV_EXAMPLE_RE = re.compile(r"\.env\.(?:example|sample|template|schema)\b", re.IGNORECASE)

GIT_FORCE_PUSH_RE = re.compile(
    r"\bgit\b[^;&|]*\bpush\b[^;&|]*(?:--force(?:-with-lease)?\b|\s-f\b|\s\+[^\s]+)"
)
GIT_PUSH_MAIN_RE = re.compile(
    r"\bgit\b[^;&|]*\bpush\b[^;&|]*(?:\s|:)(?:main|master)(?=[\s;&|]|$)"
)
GIT_DESTRUCTIVE_RE = re.compile(
    r"\bgit\b[^;&|]*(?:\breset\s+--hard\b|\bclean\s+-[a-zA-Z]*f)"
)
DOCKER_PRUNE_RE = re.compile(
    r"\bdocker\b[^;&|]*\b(?:system\s+prune|volume\s+(?:prune|rm))\b"
)
SQL_DESTRUCTIVE_RE = re.compile(
    r"\b(?:DROP\s+(?:DATABASE|SCHEMA|TABLE)|TRUNCATE\s+TABLE)\b",
    re.IGNORECASE,
)


def _state_dir() -> Path:
    env_dir = os.environ.get("AGY_CONTEXT_GUARD_DATA_DIR") or os.environ.get("PLUGIN_DATA")
    if env_dir:
        return Path(env_dir)
    agy_home = Path(os.environ.get("AGY_HOME") or (HOME / ".gemini")).expanduser()
    plugin_data = agy_home / "antigravity-cli" / "plugin_data" / "agy-tune"
    if plugin_data.exists() or plugin_data.parent.exists():
        return plugin_data
    return Path(os.environ.get("TMPDIR") or "/tmp") / f"agy-tune-data-{os.getuid()}"


def _append_event(action: str, cmd: str, reason: str) -> None:
    try:
        sdir = _state_dir()
        sdir.mkdir(parents=True, exist_ok=True)
        lp = sdir / "events.jsonl"
        if lp.is_file() and lp.stat().st_size >= EVENT_ROTATE_BYTES:
            lp.replace(sdir / "events.previous.jsonl")
        rec = {
            "ts": int(time.time()),
            "action": action,
            "file": cmd[:120],
            "start": 0,
            "end": 0,
            "reason": reason[:200],
        }
        with lp.open("a", encoding="utf-8") as fh:
            fh.write(json.dumps(rec, ensure_ascii=False) + "\n")
    except OSError:
        pass


def _env_truthy(key: str) -> bool:
    return os.environ.get(key, "").strip().lower() in {"1", "true", "yes", "on"}


def _split_segments(cmd: str) -> list[str]:
    return [seg.strip() for seg in re.split(r"[;&|\n]+", cmd) if seg.strip()]


def check_rm_guardrail(cmd: str, cwd: str) -> tuple[str, str] | None:
    if not re.search(r"(?:^|[;&|\n]\s*)rm\b", cmd):
        return None
    safe_roots: list[Path] = []
    for raw_root in (
        "/tmp",
        os.environ.get("TMPDIR") or "",
        str(HOME / "tmp"),
        str(HOME / "scratch"),
        str(HOME / ".t3" / "scratch"),
        cwd,
    ):
        if not raw_root:
            continue
        try:
            safe_roots.append(Path(raw_root).resolve())
        except OSError:
            pass

    for seg in _split_segments(cmd):
        if not (seg == "rm" or seg.startswith("rm ")):
            continue
        try:
            parts = shlex.split(seg)
        except ValueError:
            parts = seg.split()
        if not parts or parts[0] != "rm":
            continue
        has_r = has_f = end_opts = False
        targets: list[str] = []
        for p in parts[1:]:
            if not end_opts and p == "--":
                end_opts = True
                continue
            if not end_opts and p.startswith("-"):
                if p.startswith("--"):
                    if p == "--recursive":
                        has_r = True
                    elif p == "--force":
                        has_f = True
                else:
                    if "r" in p or "R" in p:
                        has_r = True
                    if "f" in p:
                        has_f = True
            else:
                targets.append(p)
        if not (has_r and has_f):
            continue
        for raw_t in targets:
            norm = raw_t.rstrip("/") or "/"
            if raw_t in CATASTROPHIC_RM_TARGETS or norm in CATASTROPHIC_RM_TARGETS:
                return ("deny", f"cmd-guard: blocked rm -rf on critical path ({raw_t})")
            if raw_t.startswith(("~", "/", "$")):
                expanded = os.path.expandvars(os.path.expanduser(raw_t))
                try:
                    resolved = Path(expanded).resolve()
                except OSError:
                    return ("force_ask", f"cmd-guard: rm -rf on external path ({raw_t}) requires confirmation")
                if not any(
                    resolved == root or str(resolved).startswith(str(root) + os.sep)
                    for root in safe_roots
                ):
                    return ("force_ask", f"cmd-guard: rm -rf outside workspace/tmp ({raw_t}) requires confirmation")
            elif ".." in Path(raw_t).parts:
                return ("force_ask", f"cmd-guard: rm -rf with parent traversal ({raw_t}) requires confirmation")
    return None


def check_command(cmd: str, cwd: str) -> tuple[str, str] | None:
    rm_hit = check_rm_guardrail(cmd, cwd)
    if rm_hit:
        return rm_hit
    for seg in _split_segments(cmd):
        if SECRET_READ_CMD_RE.search(seg) and SECRET_PATH_RE.search(seg) and not SAFE_ENV_EXAMPLE_RE.search(seg):
            return ("deny", "cmd-guard: blocked printing secret or .env file to stdout")
        if GIT_FORCE_PUSH_RE.search(seg):
            return ("force_ask", "cmd-guard: git push --force/-f requires confirmation")
        if GIT_PUSH_MAIN_RE.search(seg):
            return ("force_ask", "cmd-guard: direct git push to main/master requires confirmation")
        if GIT_DESTRUCTIVE_RE.search(seg):
            return ("force_ask", "cmd-guard: git reset --hard or git clean -f requires confirmation")
        if DOCKER_PRUNE_RE.search(seg):
            return ("force_ask", "cmd-guard: docker prune/volume rm requires confirmation")
    if SQL_DESTRUCTIVE_RE.search(cmd):
        return ("force_ask", "cmd-guard: destructive SQL (DROP/TRUNCATE) requires confirmation")
    return None


def main() -> int:
    if _env_truthy("AGY_CMD_GUARD_DISABLE") or (_state_dir() / "paused").exists():
        print('{"decision":"allow"}')
        return 0
    try:
        raw = sys.stdin.read()
        evt = json.loads(raw) if raw.strip() else {}
    except Exception:
        print('{"decision":"allow"}')
        return 0

    tool = evt.get("toolCall") or {}
    if tool.get("name") != "run_command":
        print('{"decision":"allow"}')
        return 0

    args = tool.get("args") or {}
    cmd = args.get("CommandLine") or args.get("command") or ""
    if not isinstance(cmd, str) or not cmd.strip():
        print('{"decision":"allow"}')
        return 0

    cwd = evt.get("cwd") or ""
    hit = check_command(cmd, cwd)
    if hit:
        decision, reason = hit
        _append_event("cmd_deny" if decision == "deny" else "cmd_ask", cmd, reason)
        print(json.dumps({"decision": decision, "reason": reason}, ensure_ascii=False))
        return 0

    print('{"decision":"allow"}')
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
