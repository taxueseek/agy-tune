#!/usr/bin/env python3
"""Minimal stdlib Python 3 fallback when native bin/agy-tune is unavailable."""
from __future__ import annotations
import json, os, re, shlex, sys, tempfile, time
from pathlib import Path

DEF_UNBOUNDED_MAX_LINES = 300
DEF_UNBOUNDED_MAX_BYTES = 12288
DEF_RANGED_MAX_LINES = 400
DEF_RANGED_MAX_BYTES = 18432
DEF_CLAMP_LINES = 200
BIN_EXTS = {
    ".png",".jpg",".jpeg",".gif",".webp",".bmp",".ico",".svg",".heic",".heif",
    ".pdf",".docx",".doc",".pptx",".ppt",".odt",".odp",".xlsx",".xls",".ods",
    ".mp4",".webm",".mov",".mp3",".wav",".m4a",".aac",".ogg",".opus",".flac",
    ".zip",".tar",".gz",".7z",".db",".sqlite",".pb",".woff",".woff2"
}
MEDIA_OPT_KEYS = ("ImageOptions","DocumentOptions","SpreadsheetOptions","AudioOptions","VideoOptions")
CAT_RM = {"/","/*","~","~/","$HOME","${HOME}","/home","/etc","/usr","/var","/boot","/root","/System","/Applications","/Library"}
SECRET_CMD_RE = re.compile(r"^(?:cat|head|tail|less|more|nl|bat|sed|awk|strings)\b")
SECRET_PATH_RE = re.compile(
    r"(?:^|[\s/\"'=])(\.env(?:\.(?:local|prod|production|staging|dev|development))?(?=[\s\"';|&]|$)"
    r"|\.modal\.toml|antigravity-oauth-token|oauth_creds\.json"
    r"|\.aws/credentials|\.npmrc|\.netrc|\.pypirc|\.git-credentials|\.kube/config"
    r"|application_default_credentials\.json|\.docker/config\.json"
    r"|id_(?:ed25519|rsa)(?=[\s\"';|&]|$))", re.I)
SAFE_ENV_RE = re.compile(r"\.env\.(?:example|sample|template|schema)\b", re.I)
SQL_DESTRUCTIVE_RE = re.compile(r"\b(?:DROP\s+(?:DATABASE|SCHEMA|TABLE)|TRUNCATE\s+TABLE)\b", re.I)
ASK_RES = [
    (re.compile(r"\bgit\b[^;&|]*\breset\s+--hard\b|\bgit\b[^;&|]*\bclean\s+-[a-zA-Z]*f"), "cmd-guard: git reset --hard or git clean -f requires confirmation"),
    (re.compile(r"\bdocker\b[^;&|]*\b(?:system\s+prune|volume\s+(?:prune|rm))\b"), "cmd-guard: docker prune/volume rm requires confirmation"),
]

def _env2(primary: str, legacy: str | None = None) -> str:
    if primary and (v := os.environ.get(primary, "").strip()): return v
    if legacy and (v := os.environ.get(legacy, "").strip()): return v
    return ""

def _app_dir(gh: Path) -> str:
    app = _env2("AGY_TUNE_APP_DATA_DIR", "AGY_APP_DATA_DIR")
    if app: return app
    if (gh / "antigravity-cli").is_dir(): return "antigravity-cli"
    if (gh / "antigravity").is_dir(): return "antigravity"
    return "antigravity-cli"

def state_dir(create: bool = False) -> Path:
    for k in ("AGY_TUNE_DATA_DIR", "AGY_CONTEXT_GUARD_DATA_DIR", "PLUGIN_DATA"):
        if v := os.environ.get(k, "").strip():
            p = Path(v).expanduser()
            if create: p.mkdir(parents=True, exist_ok=True)
            return p
    gh = Path(_env2("AGY_TUNE_HOME", "AGY_HOME") or (Path.home() / ".gemini")).expanduser()
    inst = gh / _app_dir(gh) / "plugin_data" / "agy-tune"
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

def _eint2(primary: str, legacy: str, d: int, mn: int = 0) -> int:
    raw = _env2(primary, legacy)
    if not raw: return d
    try:
        v = int(raw)
        return v if v >= mn else d
    except ValueError:
        return d

def _fit_end(path: str, start: int, max_lines: int, max_bytes: int) -> int:
    cur, total, end, limit = 1, 0, 0, start + max_lines - 1
    try:
        with open(path, "rb") as fh:
            for ln in fh:
                if cur < start: cur += 1; continue
                if cur > limit: break
                total += len(ln)
                if total <= max_bytes: end = cur
                else: break
                cur += 1
    except OSError:
        return 0
    return end

def _scan_caps(path: str, max_lines: int, max_bytes: int, clamp_lines: int) -> tuple[int, int, int]:
    lines = total = first = 0
    last = b""
    try:
        with open(path, "rb") as fh:
            while chunk := fh.read(32768):
                last = chunk[-1:]
                for b in chunk:
                    total += 1
                    if lines < clamp_lines: first += 1
                    if b == 10: lines += 1
                if first > max_bytes and (lines == 0 or lines > max_lines): break
                if lines > max_lines and total > max_bytes and lines >= clamp_lines: break
        if total > 0 and last != b"\n": lines += 1
    except OSError:
        pass
    return lines, total, first

def cmd_guard() -> int:
    if (state_dir(False) / "paused").exists():
        print('{"decision":"allow"}'); return 0
    p = _read_json_stdin()
    tc = p.get("toolCall") if isinstance(p.get("toolCall"), dict) else None
    tname = (tc.get("name") if tc else p.get("tool_name")) or ""
    args = (tc.get("args") if tc else p.get("tool_input")) or {}
    path = str(args.get("Path") or args.get("path") or "").strip() if isinstance(args, dict) else ""
    if tname != "read_file" or not path or not os.path.isfile(path) or os.path.splitext(path)[1].lower() in BIN_EXTS or any(k in args for k in MEDIA_OPT_KEYS):
        print('{"decision":"allow"}'); return 0
    sl, el, bo = args.get("StartLine"), args.get("EndLine"), args.get("ByteOffset")
    def_ml = DEF_RANGED_MAX_LINES if el is not None else DEF_UNBOUNDED_MAX_LINES
    def_mb = DEF_RANGED_MAX_BYTES if el is not None else DEF_UNBOUNDED_MAX_BYTES
    ml = _eint2("AGY_TUNE_READ_MAX_LINES", "AGY_CONTEXT_GUARD_MAX_LINES", def_ml, 1)
    mb = _eint2("AGY_TUNE_READ_MAX_BYTES", "AGY_CONTEXT_GUARD_MAX_BYTES", def_mb, 1)
    clamp = (_env2("AGY_TUNE_READ_MODE", "AGY_CONTEXT_GUARD_MODE") or "clamp").lower() != "deny"
    unb_clamp = min(DEF_CLAMP_LINES, ml)
    if (sl is not None and int(sl) <= 0) or (el is not None and int(el) <= 0) or (sl is not None and el is not None and int(sl) > int(el)):
        print(json.dumps({"decision": "deny", "reason": f"context-guard: invalid range {sl}-{el} for {os.path.basename(path)}."})); return 0
    if bo is not None:
        print('{"decision":"allow"}'); return 0
    bn = os.path.basename(path)
    if sl is None and el is None:
        lines, total, _ = _scan_caps(path, ml, mb, unb_clamp)
        if lines > ml or total > mb:
            fe = _fit_end(path, 1, unb_clamp, mb) if clamp else 0
            if fe >= 1:
                print(json.dumps({"decision": "allow", "overwrite": {"StartLine": 1, "EndLine": fe}})); return 0
            if lines <= ml and total > mb:
                print(json.dumps({"decision": "deny", "reason": f"context-guard: {bn} is {total}B (>{mb}B, dense/minified). Next: use rg/jq/head -c."})); return 0
            print(json.dumps({"decision": "deny", "reason": f"context-guard: {bn} >{ml}L or >{mb}B. Next: rg -n then read a <={unb_clamp}L slice within {mb}B."})); return 0
        print('{"decision":"allow"}'); return 0
    s = int(sl) if sl is not None else 1
    e = int(el) if el is not None else 10**9
    if el is not None and (e - s + 1) > ml:
        fe = _fit_end(path, s, ml, mb) if clamp else 0
        if fe >= s:
            print(json.dumps({"decision": "allow", "overwrite": {"StartLine": s, "EndLine": fe}})); return 0
        print(json.dumps({"decision": "deny", "reason": f"context-guard: span {s}-{e} >{ml}L or >{mb}B. Next: read <={ml}L and <={mb}B."})); return 0
    if sl is not None and el is None:
        fe = _fit_end(path, s, unb_clamp, mb) if clamp else 0
        if fe >= s:
            print(json.dumps({"decision": "allow", "overwrite": {"StartLine": s, "EndLine": fe}})); return 0
        print(json.dumps({"decision": "deny", "reason": f"context-guard: open-ended StartLine={s} on {bn}. Next: set EndLine within {unb_clamp} lines and {mb} bytes."})); return 0
    if sl is not None and el is not None:
        try:
            span = sum(len(ln) for ln in open(path, "rb").readlines()[s - 1:e])
        except OSError:
            span = 0
        if span > mb:
            fe = _fit_end(path, s, e - s + 1, mb) if clamp else 0
            if fe >= s:
                print(json.dumps({"decision": "allow", "overwrite": {"StartLine": s, "EndLine": fe}})); return 0
            print(json.dumps({"decision": "deny", "reason": f"context-guard: slice {s}-{e} of {bn} >{mb}B. Next: narrow range or use rg."})); return 0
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

def _under_root(path: str, root: str) -> bool:
    root = root.rstrip("/") or "/"
    return path == root or path.startswith(root + "/") if root != "/" else path.startswith("/")

def _is_agy_scratch(path: str) -> bool:
    if not path or ".." in Path(path).parts: return False
    gh = Path(_env2("AGY_TUNE_HOME", "AGY_HOME") or os.environ.get("AGY_GEMINI_DIR") or (Path.home() / ".gemini")).expanduser()
    bases = {str(gh), os.path.realpath(str(gh))}
    for b in bases:
        for surf in ("antigravity-cli", "antigravity", "antigravity-ide"):
            pref = f"{b}/{surf}/brain/"
            if path.startswith(pref):
                rest = path[len(pref):]
                if "/scratch" in rest:
                    idx = rest.index("/scratch") + 8
                    if idx == len(rest) or rest[idx] == "/":
                        return True
    return False

def _git_subcmd(tokens: list[str]) -> tuple[int, str]:
    i = 1
    while i < len(tokens):
        t = tokens[i]
        if t in ("-C", "-c", "--git-dir", "--work-tree"):
            i += 2; continue
        if t.startswith("-"):
            i += 1; continue
        return i, t
    return -1, ""

def _is_git_tag_readonly(tokens: list[str], sub_i: int) -> bool:
    query = False; has_pos = False; i = sub_i + 1
    while i < len(tokens):
        a = tokens[i]
        if a == "--":
            if i + 1 < len(tokens): has_pos = True
            break
        if a.startswith("-") and len(a) > 1:
            if a in ("-a","--annotate","-s","--sign","-u","--local-user","-f","--force","-d","--delete","-m","--message","-F","--file","-e","--edit") or a.startswith(("--local-user=","--message=","--file=")):
                return False
            if a in ("-l","--list","-v","--verify","-i","--ignore-case","--merged","--no-merged","--contains","--no-contains","--points-at","--column","--no-column","--color") or a.startswith(("-n","--sort=","--format=","--contains=","--no-contains=","--merged=","--no-merged=","--points-at=","--column=","--color=")):
                query = True
                if a in ("--sort","--format","--contains","--no-contains","--merged","--no-merged","--points-at") and i + 1 < len(tokens) and not tokens[i + 1].startswith("-"):
                    i += 1
            elif a in ("--sort","--format"):
                query = True; i += 1
            elif not a.startswith("--"):
                if any(c in "asufdmFe" for c in a[1:]): return False
                if any(c in "lvni" for c in a[1:]): query = True
        else:
            has_pos = True
        i += 1
    return query or not has_pos

def _safe_rm_roots(cwd: str) -> list[str]:
    roots = ["/tmp", "/private/tmp", os.environ.get("TMPDIR", "").rstrip("/"), str(Path.home() / "tmp"), str(Path.home() / "scratch"), cwd.rstrip("/")]
    extra = _env2("AGY_TUNE_SAFE_RM_ROOTS", "AGY_SAFE_RM_ROOTS")
    if extra: roots.extend(p.rstrip("/") for p in extra.split(":") if p)
    return [os.path.realpath(r) if os.path.exists(r) else r for r in roots if r]

def _extract_subs(seg: str) -> list[str]:
    out = re.findall(r"\$\(([^()]*)\)", seg) + re.findall(r"`([^`]*)`", seg)
    return [s for s in out if s.strip()]

def _strip_wrappers(tokens: list[str]) -> list[str]:
    i = 0
    while i < len(tokens):
        w = os.path.basename(tokens[i])
        if w in ("sudo", "doas"):
            i += 1
            while i < len(tokens) and tokens[i].startswith("-"):
                takes = len(tokens[i]) == 2 and tokens[i][1] in "ugpCDhrtT"
                i += 2 if takes else 1
        elif w == "env":
            i += 1
            while i < len(tokens) and (tokens[i].startswith("-") or "=" in tokens[i]): i += 1
        elif w in ("command", "builtin", "nohup", "time", "exec"):
            i += 1
            while i < len(tokens) and tokens[i].startswith("-"): i += 1
        else:
            break
    return tokens[i:]

def _check_command(cmd: str, cwd: str, depth: int = 0) -> tuple[str, str] | None:
    if depth > 3:
        return "force_ask", "cmd-guard: nested shell command exceeds inspection depth"
    for seg in (s.strip() for s in re.split(r"[;&|\n]+", cmd) if s.strip()):
        if depth < 3:
            for sub in _extract_subs(seg):
                hit = _check_command(sub, cwd, depth + 1)
                if hit: return hit
        try: tokens = _strip_wrappers(shlex.split(seg))
        except ValueError: tokens = _strip_wrappers(seg.split())
        if not tokens: continue
        b0 = os.path.basename(tokens[0])
        if b0 in ("sh", "bash", "zsh", "dash", "ksh") and "-c" in tokens:
            i = tokens.index("-c")
            if i + 1 < len(tokens):
                hit = _check_command(tokens[i + 1], cwd, depth + 1)
                if hit: return hit
        if b0 == "rm":
            recursive = any(t.startswith("--recursive") or (t.startswith("-") and not t.startswith("--") and ("r" in t or "R" in t)) for t in tokens[1:])
            if recursive:
                targets = [t for t in tokens[1:] if not t.startswith("-")]
                hm = str(Path.home())
                cwd_rp = os.path.realpath(cwd) if os.path.exists(cwd) else cwd.rstrip("/")
                for rt in targets:
                    norm = rt.rstrip("/") or "/"
                    if norm in (".", ".."):
                        return "force_ask", f"cmd-guard: recursive rm on workspace/parent path ({rt}) requires confirmation"
                    if rt in CAT_RM or norm in CAT_RM or norm == hm:
                        return "deny", f"cmd-guard: blocked recursive rm on critical path ({rt})"
                    if rt.startswith(("/", "~", "$")):
                        if rt.startswith("$"):
                            return "force_ask", f"cmd-guard: recursive rm outside workspace/tmp ({rt}) requires confirmation"
                        ex = os.path.expanduser(rt).rstrip("/") or "/"
                        chk = os.path.realpath(ex) if os.path.exists(ex) else ex
                        if chk in (cwd.rstrip("/"), cwd_rp):
                            return "force_ask", f"cmd-guard: recursive rm on workspace root ({rt}) requires confirmation"
                        if not (_is_agy_scratch(chk) or any(_under_root(chk, r) for r in _safe_rm_roots(cwd))):
                            return "force_ask", f"cmd-guard: recursive rm outside workspace/tmp ({rt}) requires confirmation"
                    elif ".." in Path(rt).parts:
                        return "force_ask", f"cmd-guard: recursive rm with parent traversal ({rt}) requires confirmation"
        if SECRET_CMD_RE.search(seg) and SECRET_PATH_RE.search(seg) and not SAFE_ENV_RE.search(seg):
            return "deny", "cmd-guard: blocked printing secret or .env file to stdout"
        sql_exempt = b0 in ("rg", "grep", "egrep", "fgrep")
        if b0 == "git":
            sub_i, sub = _git_subcmd(tokens)
            if sub in ("commit", "log", "diff", "show", "grep", "status", "tag", "branch"):
                sql_exempt = True
            if sub == "push":
                return "force_ask", "cmd-guard: git push requires explicit user confirmation"
            if sub == "tag" and not _is_git_tag_readonly(tokens, sub_i):
                return "force_ask", "cmd-guard: git tag creation/deletion requires explicit user confirmation"
        for rx, rsn in ASK_RES:
            if rx.search(seg):
                return "force_ask", rsn
        if not sql_exempt and SQL_DESTRUCTIVE_RE.search(seg):
            return "force_ask", "cmd-guard: destructive SQL (DROP/TRUNCATE) requires confirmation"
    return None

def cmd_shell_guard() -> int:
    if _env2("AGY_TUNE_CMD_GUARD").lower() in {"0","false","no","off"} or os.environ.get("AGY_CMD_GUARD_DISABLE", "").lower() in {"1","true","yes","on"} or (state_dir(False) / "paused").exists():
        print('{"decision":"allow"}'); return 0
    p = _read_json_stdin()
    tc = p.get("toolCall") or {}
    args = tc.get("args") or {}
    cmd = str(args.get("CommandLine") or args.get("command") or "") if tc.get("name") == "run_command" else ""
    if not cmd: print('{"decision":"allow"}'); return 0
    cwd = str(p.get("cwd") or os.getcwd())
    hit = _check_command(cmd, cwd)
    if hit:
        print(json.dumps({"decision": hit[0], "reason": hit[1]})); return 0
    if re.search(r"\b(?:curl|wget)\b", cmd) and re.search(r"\|\s*(?:/bin/)?(?:sh|bash|zsh|dash|ksh)\b", cmd):
        print(json.dumps({"decision": "force_ask", "reason": "cmd-guard: remote download piped into a shell requires confirmation"})); return 0
    if re.search(r"\bagy\s+plugin\s+(?:disable|uninstall)\b[^;&|]*\bagy-tune\b", cmd):
        print(json.dumps({"decision": "force_ask", "reason": "cmd-guard: disabling or removing agy-tune requires confirmation"})); return 0
    ssd_off = _env2("AGY_TUNE_SSD_GUARD").lower() in {"0","false","no","off"} or os.environ.get("AGY_SSD_GUARD_DISABLE", "").lower() in {"1","true","yes","on"}
    if bool(args.get("IsDaemon")) and not ssd_off and not _has_unquoted_redirect(cmd):
        print(json.dumps({"decision": "force_ask", "reason": "cmd-guard: daemon without output redirection may trigger agy O(T^2) task-*.log SSD write amplification; add '> /tmp/daemon.log 2>&1' or confirm"})); return 0
    print('{"decision":"allow"}'); return 0

def cmd_session_start() -> int:
    sm = _env2("AGY_TUNE_SNAPSHOT").lower()
    if sm in {"off", "0", "false"} or os.environ.get("AGY_SESSION_START_DISABLED") == "1": print("{}"); return 0
    p = _read_json_stdin()
    cid = str(p.get("conversationId") or "")
    rcid = str(p.get("rootConversationId") or "")
    if sm != "force" and rcid and cid and rcid != cid:
        print("{}"); return 0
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
