#!/usr/bin/env python3
"""Minimal stdlib Python 3 fallback when native bin/agy-tune is unavailable."""
from __future__ import annotations
import json, os, re, sys, tempfile, time
from pathlib import Path

BIN_EXTS = {".png",".jpg",".jpeg",".gif",".webp",".bmp",".ico",".svg",".pdf",".mp4",".mov",".mp3",".wav",".m4a",".zip",".tar",".gz",".7z",".db",".sqlite",".pb",".woff",".woff2"}
CAT_RM = {"/","/*","~","~/","$HOME","${HOME}","/home","/etc","/usr","/var","/boot","/root","/System","/Applications","/Library"}
SECRET_CMD_RE = re.compile(r"^(?:cat|head|tail|less|more|nl|bat|sed|awk|strings)\b")
SECRET_PATH_RE = re.compile(r"(?:^|[\s/\"'=])(\.env(?:\.(?:local|prod|production|staging|dev|development))?(?=[\s\"';|&]|$)|\.modal\.toml|antigravity-oauth-token|oauth_creds\.json|id_(?:ed25519|rsa)(?=[\s\"';|&]|$))", re.I)
SAFE_ENV_RE = re.compile(r"\.env\.(?:example|sample|template|schema)\b", re.I)
ASK_RES = [
    (re.compile(r"\bgit\b[^;&|]*\bpush\b[^;&|]*(?:--force(?:-with-lease)?\b|\s-f\b|\s\+[^\s]+)"), "cmd-guard: git push --force/-f requires confirmation"),
    (re.compile(r"\bgit\b[^;&|]*\bpush\b[^;&|]*(?:\s|:)(?:main|master)(?=[\s;&|]|$)"), "cmd-guard: direct git push to main/master requires confirmation"),
    (re.compile(r"\bgit\b[^;&|]*(?:\breset\s+--hard\b|\bclean\s+-[a-zA-Z]*f)"), "cmd-guard: git reset --hard or git clean -f requires confirmation"),
    (re.compile(r"\bdocker\b[^;&|]*\b(?:system\s+prune|volume\s+(?:prune|rm))\b"), "cmd-guard: docker prune/volume rm requires confirmation"),
    (re.compile(r"\b(?:DROP\s+(?:DATABASE|SCHEMA|TABLE)|TRUNCATE\s+TABLE)\b", re.I), "cmd-guard: destructive SQL (DROP/TRUNCATE) requires confirmation"),
]

def state_dir(create: bool = False) -> Path:
    for k in ("AGY_CONTEXT_GUARD_DATA_DIR", "PLUGIN_DATA"):
        if v := os.environ.get(k, "").strip():
            p = Path(v).expanduser()
            if create: p.mkdir(parents=True, exist_ok=True)
            return p
    gh = Path(os.environ.get("AGY_HOME") or (Path.home() / ".gemini")).expanduser()
    inst = gh / "antigravity-cli" / "plugin_data" / "agy-tune"
    p = inst if (inst.is_dir() or inst.parent.is_dir()) else Path(tempfile.gettempdir()) / f"agy-tune-data-{os.getuid()}"
    if create: p.mkdir(parents=True, exist_ok=True)
    return p

def _read_json_stdin() -> dict:
    try:
        raw = sys.stdin.read()
        d = json.loads(raw) if raw.strip() else {}
        return d if isinstance(d, dict) else {}
    except Exception:
        return {}

def _eint(k: str, d: int, mn: int = 0) -> int:
    try:
        v = int(os.environ.get(k, "").strip())
        return v if v >= mn else d
    except ValueError:
        return d

def cmd_guard() -> int:
    if (state_dir(False) / "paused").exists():
        print('{"decision":"allow"}'); return 0
    p = _read_json_stdin()
    tc = p.get("toolCall") if isinstance(p.get("toolCall"), dict) else None
    tname = (tc.get("name") if tc else p.get("tool_name")) or ""
    args = (tc.get("args") if tc else p.get("tool_input")) or {}
    path = str(args.get("Path") or args.get("path") or "").strip() if isinstance(args, dict) else ""
    if tname != "read_file" or not path or not os.path.isfile(path) or os.path.splitext(path)[1].lower() in BIN_EXTS:
        print('{"decision":"allow"}'); return 0
    ml, mb = _eint("AGY_CONTEXT_GUARD_MAX_LINES", 250, 1), _eint("AGY_CONTEXT_GUARD_MAX_BYTES", 32768, 1)
    clamp = os.environ.get("AGY_CONTEXT_GUARD_MODE", "clamp").strip().lower() != "deny"
    cl_span = min(200, ml)
    sl, el, bo = args.get("StartLine"), args.get("EndLine"), args.get("ByteOffset")
    if (sl is not None and int(sl) <= 0) or (el is not None and int(el) <= 0) or (sl is not None and el is not None and int(sl) > int(el)):
        print(json.dumps({"decision": "deny", "reason": f"context-guard: invalid range {sl}-{el} for {os.path.basename(path)}."})); return 0
    if bo is None:
        if sl is None and el is None:
            lines = total = cl_b = 0
            with open(path, "rb") as fh:
                for ln in fh:
                    lines += 1; total += len(ln)
                    if lines <= cl_span: cl_b += len(ln)
                    if lines > ml and total > mb and lines >= cl_span: break
            if lines > ml:
                if clamp and cl_b <= mb:
                    print(json.dumps({"decision": "allow", "overwrite": {"StartLine": 1, "EndLine": cl_span}})); return 0
                print(json.dumps({"decision": "deny", "reason": f"context-guard: {os.path.basename(path)} >{ml}L. Next: rg -n then read <=200L slice."})); return 0
            if total > mb:
                print(json.dumps({"decision": "deny", "reason": f"context-guard: {os.path.basename(path)} >{mb}B (minified). Next: use rg/jq."})); return 0
        elif el is not None and (int(el) - (int(sl) if sl else 1) + 1) > ml:
            s = int(sl) if sl else 1
            if clamp:
                print(json.dumps({"decision": "allow", "overwrite": {"StartLine": s, "EndLine": s + cl_span - 1}})); return 0
            print(json.dumps({"decision": "deny", "reason": f"context-guard: span >{ml}L. Next: read <=200L."})); return 0
    print('{"decision":"allow"}'); return 0

def _has_unquoted_redirect(cmd: str) -> bool:
    q = ""
    i = 0
    n = len(cmd)
    while i < n:
        ch = cmd[i]
        if not q and ch in ("'", '"'):
            q = ch
        elif q and ch == q:
            q = ""
        elif ch == "\\" and q != "'" and i + 1 < n:
            i += 2
            continue
        elif not q and ch == ">":
            return True
        i += 1
    return False

def cmd_shell_guard() -> int:
    if os.environ.get("AGY_CMD_GUARD_DISABLE", "").lower() in {"1","true","yes","on"} or (state_dir(False) / "paused").exists():
        print('{"decision":"allow"}'); return 0
    p = _read_json_stdin()
    tc = p.get("toolCall") or {}
    args = tc.get("args") or {}
    cmd = str(args.get("CommandLine") or args.get("command") or "") if tc.get("name") == "run_command" else ""
    if not cmd: print('{"decision":"allow"}'); return 0
    for seg in (s.strip() for s in re.split(r"[;&|\n]+", cmd) if s.strip()):
        if seg.startswith("rm ") and re.search(r"\s-[a-zA-Z]*r[a-zA-Z]*f|\s-[a-zA-Z]*f[a-zA-Z]*r", seg):
            if any(tok.rstrip("/") or "/" in CAT_RM for tok in seg.split()[1:] if tok in CAT_RM or (tok.rstrip("/") or "/") in CAT_RM):
                print(json.dumps({"decision": "deny", "reason": "cmd-guard: blocked rm -rf on critical path"})); return 0
        if SECRET_CMD_RE.search(seg) and SECRET_PATH_RE.search(seg) and not SAFE_ENV_RE.search(seg):
            print(json.dumps({"decision": "deny", "reason": "cmd-guard: blocked printing secret or .env file"})); return 0
        for rx, rsn in ASK_RES:
            if rx.search(seg):
                print(json.dumps({"decision": "force_ask", "reason": rsn})); return 0
    if bool(args.get("IsDaemon")) and os.environ.get("AGY_SSD_GUARD_DISABLE", "").lower() not in {"1","true","yes","on"} and not _has_unquoted_redirect(cmd):
        print(json.dumps({"decision": "force_ask", "reason": "cmd-guard: daemon without output redirection may trigger agy O(T^2) task-*.log SSD write amplification; add '> /tmp/daemon.log 2>&1' or confirm"})); return 0
    print('{"decision":"allow"}'); return 0

def cmd_session_start() -> int:
    if os.environ.get("AGY_SESSION_START_DISABLED") == "1": print("{}"); return 0
    p = _read_json_stdin()
    ws = p.get("workspacePaths") or p.get("workspace_paths")
    cwd = ws[0] if isinstance(ws, list) and ws and isinstance(ws[0], str) else (p.get("cwd") or os.getcwd())
    cwd = os.path.normpath(cwd)
    if not os.path.isdir(cwd) or cwd in ("/", "/Users", "/home", "/System", "/tmp", "/private/tmp", os.path.expanduser("~")):
        print("{}"); return 0
    msg = f"[agy-tune snapshot] project={os.path.basename(cwd) or cwd}"
    print(json.dumps({"injectSteps": [{"systemMessage": {"systemMessage": msg}}]}, ensure_ascii=False, separators=(",", ":")))
    return 0

def cmd_control(sub: str) -> int:
    sd = state_dir(sub == "pause"); sent = sd / "paused"
    if sub == "pause": sent.write_text(f"{int(time.time())}\n"); print(json.dumps({"status": "paused", "sentinel": str(sent)})); return 0
    if sub == "resume": ex = sent.exists(); sent.unlink(missing_ok=True); print(json.dumps({"status": "active", "was_paused": ex})); return 0
    print(json.dumps({"state": "paused" if sent.exists() else "active", "paused": sent.exists(), "runtime": "python-fallback"})); return 0

def main() -> int:
    sub = sys.argv[1] if len(sys.argv) > 1 else "guard"
    if sub == "guard": return cmd_guard()
    if sub == "cmd-guard": return cmd_shell_guard()
    if sub == "session-start": return cmd_session_start()
    if sub in ("status", "pause", "resume"): return cmd_control(sub)
    if sub in ("stop-compact", "post-compact"): print("{}"); return 0
    sys.stderr.write(f"agy-tune fallback: run ./scripts/build-native.sh for '{sub}'.\n"); return 1

if __name__ == "__main__":
    raise SystemExit(main())
