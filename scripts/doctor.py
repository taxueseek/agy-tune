#!/usr/bin/env python3
"""Read-only Antigravity (agy) environment doctor & floor budget analyzer."""
from __future__ import annotations
import argparse, glob, json, os, re
from pathlib import Path

SEV_RANK = {"HIGH": 0, "MEDIUM": 1, "INFO": 2}
HEAVY_TOK, FLOOR_RULES, FLOOR_SKILLS, FLOOR_HOOK_MS, FLOOR_MCP = 120, 400, 1500, 5, 0

def est_tokens(text: str) -> int:
    cjk = sum(1 for c in text if "\u4e00" <= c <= "\u9fff")
    return int(cjk * 0.75 + (len(text) - cjk) * 0.28)

def _discover_skills(root: Path) -> list[Path]:
    if not root.is_dir(): return []
    found, seen = [], set()
    def _scan(cur: Path, depth: int) -> None:
        try: real = os.path.realpath(cur)
        except OSError: return
        if real in seen: return
        seen.add(real)
        md = cur / "SKILL.md"
        if md.is_file(): found.append(md); return
        if depth >= 2: return
        try:
            for e in sorted(cur.iterdir(), key=lambda p: p.name):
                if not e.name.startswith(".") and e.name != "node_modules" and e.is_dir(): _scan(e, depth + 1)
        except OSError: pass
    _scan(root, 0)
    return found

def _f(sev: str, cat: str, msg: str, fix: str, tok: int = 0, ms: int = 0, risk: str = "REVIEW") -> dict:
    return {"severity": sev, "category": cat, "message": msg, "fix": fix, "impact_tokens_est": tok, "impact_ms_est": ms, "risk": risk}

def check_mcp(ghome: Path) -> list[dict]:
    out = []
    for rel in ("config/mcp_config.json", "antigravity/mcp_config.json"):
        cfg = ghome / rel
        if not cfg.is_file(): continue
        try: servers = json.loads(cfg.read_text(encoding="utf-8")).get("mcpServers") or {}
        except Exception: continue
        for nm, spec in servers.items():
            if isinstance(spec, dict) and spec.get("disabled") is True:
                out.append(_f("HIGH", "mcp", f"Fake-disabled MCP '{nm}' in {rel} (agy still spawns disabled stdio servers).",
                              f"Move '{nm}' to mcp_config.disabled.json and remove from {rel}.", ms=300, risk="SAFE_REVERSIBLE"))
    return out

def _load_disabled_plugins(ghome: Path) -> tuple[set[str], list[str]]:
    cfg = ghome / "config/config.json"
    if not cfg.is_file(): return set(), []
    try: data = json.loads(cfg.read_text(encoding="utf-8", errors="ignore"))
    except Exception: return set(), []
    if not isinstance(data, dict): return set(), []
    plugins = data.get("plugins") if isinstance(data.get("plugins"), dict) else {}
    disabled = {k for k, v in plugins.items() if isinstance(v, dict) and v.get("enabled") is False}
    sidecars = data.get("sidecars") if isinstance(data.get("sidecars"), dict) else {}
    orphans = [k for k in sidecars if k.split("/", 1)[0] in disabled]
    return disabled, orphans

def check_prefix(ghome: Path, ahome: Path, ws: Path | None, disabled_plugins: set[str] | None = None) -> tuple[dict, list[dict]]:
    dis = disabled_plugins or set()
    findings, seen_r, rbytes, rtok = [], set(), 0, 0
    rpaths = [Path.home() / "AGENTS.md", ghome / "GEMINI.md"]
    if ws: rpaths += [ws / "AGENTS.md", ws / "GEMINI.md"]
    rpaths += [Path(p) for p in sorted(glob.glob(str(ghome / "config/plugins/*/rules/*.md"))) if Path(p).parent.parent.name not in dis]
    for rp in rpaths:
        if not rp.is_file(): continue
        real = os.path.realpath(rp)
        if real in seen_r: continue
        seen_r.add(real)
        txt = rp.read_text(encoding="utf-8", errors="ignore")
        rbytes += len(txt.encode("utf-8")); rtok += est_tokens(txt)

    sroots = ([("workspace:.agents/skills", ws / ".agents/skills")] if ws else []) + [
        ("global:~/.agents/skills", ahome / "skills"), ("global:~/.gemini/skills", ghome / "skills"),
        ("global:~/.gemini/config/skills", ghome / "config/skills"), ("cli:~/.gemini/antigravity-cli/skills", ghome / "antigravity-cli/skills"),
    ] + [(f"plugin:{Path(p).parent.name}", Path(p)) for p in sorted(glob.glob(str(ghome / "config/plugins/*/skills"))) if Path(p).parent.name not in dis]

    seen_n: dict[str, tuple[str, str]] = {}
    dups, items, rcounts = [], [], {}
    for lbl, root in sroots:
        mds = _discover_skills(root)
        if mds: rcounts[lbl] = len(mds)
        for md in mds:
            try: txt = md.read_text(encoding="utf-8", errors="ignore")
            except OSError: continue
            m = re.match(r"^---\s*\n(.*?)\n---", txt, re.S)
            fm = m.group(1) if m else txt[:400]
            nm = re.search(r"^name:\s*(.+)$", fm, re.M)
            name = nm.group(1).strip().strip("\"'") if nm else md.parent.name
            dm = re.search(r"^description:\s*(.*?)(?=^[a-zA-Z0-9_-]+:|\Z)", fm, re.M | re.S)
            entry = f"- {name} ({md}): {dm.group(1).strip() if dm else ''}"
            tok, real = est_tokens(entry), os.path.realpath(md)
            if name in seen_n:
                kl, kr = seen_n[name]
                dups.append({"name": name, "kind": "symlink_same_target" if kr == real else "name_collision", "kept": kl, "duplicate": lbl, "tokens": tok})
            else:
                seen_n[name] = (lbl, real)
                items.append({"name": name, "source": lbl, "tokens": tok, "bytes": len(entry.encode("utf-8"))})

    stok = sum(x["tokens"] for x in items)
    heavy = [x for x in items if x["tokens"] > HEAVY_TOK]
    sdups = [d for d in dups if d["kind"] == "symlink_same_target"]
    cdups = [d for d in dups if d["kind"] == "name_collision"]
    if sdups: findings.append(_f("MEDIUM", "skills", f"Found {len(sdups)} redundant symlink duplicate(s).", "Move redundant symlinks to .trash/.", tok=sum(d["tokens"] for d in sdups), risk="SAFE_REVERSIBLE"))
    if cdups: findings.append(_f("MEDIUM", "skills", f"Found {len(cdups)} skill name collision(s).", "Inspect colliding paths and archive unused copies.", tok=sum(d["tokens"] for d in cdups)))
    if stok > 15000 or len(items) > 80:
        trunc = " (exceeds typical context budget; Antigravity may silently drop skills)" if (stok > 25000 or len(items) > 150) else ""
        findings.append(_f("HIGH", "skills", f"Skill frontmatter totals ~{stok} tok/turn across {len(items)} skills{trunc}.", "Archive low-frequency skills or shorten descriptions.", tok=max(0, stok - 5000)))
    elif stok > 5000:
        findings.append(_f("MEDIUM", "skills", f"Skill frontmatter consumes ~{stok} tok/turn across {len(items)} skills.", "Disable unused plugins or archive low-frequency skills.", tok=stok - 3000))
    if heavy:
        findings.append(_f("INFO", "skills", f"{len(heavy)} skill(s) exceed {HEAVY_TOK} tok in description.", "Trim verbose SKILL.md descriptions.", tok=sum(x["tokens"] - 80 for x in heavy)))
    return {"rules_bytes": rbytes, "rules_tokens_est": rtok, "unique_skills": len(items), "skills_tokens_est": stok,
            "skill_roots": rcounts, "duplicate_skills": dups, "heavy_desc_count": len(heavy),
            "top_heavy_skills": sorted(items, key=lambda x: x["tokens"], reverse=True)[:5]}, findings

def check_hooks(ghome: Path, proot: Path, disabled_plugins: set[str] | None = None) -> list[dict]:
    dis = disabled_plugins or set()
    findings, nbin, csrc = [], proot / "bin/context-guard", proot / "scripts/context_guard.c"
    if not (nbin.is_file() and os.access(nbin, os.X_OK)):
        findings.append(_f("INFO", "hooks", "agy-tune running in Python fallback mode (~28ms).", f"Run '{proot}/scripts/build-native.sh'.", ms=50, risk="SAFE_REVERSIBLE"))
    elif csrc.is_file() and nbin.stat().st_mtime < csrc.stat().st_mtime:
        findings.append(_f("MEDIUM", "hooks", "bin/context-guard is older than scripts/context_guard.c.", f"Rebuild: '{proot}/scripts/build-native.sh'.", risk="SAFE_REVERSIBLE"))
    ask_fb, wilds = False, []
    hfiles = [ghome / "config/hooks.json"] + [Path(p) for p in sorted(glob.glob(str(ghome / "config/plugins/*/hooks.json"))) if Path(p).parent.name not in dis]
    for hf in hfiles:
        if not hf.is_file(): continue
        try: hd = json.loads(hf.read_text(encoding="utf-8", errors="ignore"))
        except Exception: continue
        if not isinstance(hd, dict): continue
        for gn, grp in hd.items():
            if not isinstance(grp, dict) or grp.get("enabled") is False: continue
            for ev in ("PreToolUse", "PostToolUse"):
                for ent in grp.get(ev) or []:
                    if not isinstance(ent, dict): continue
                    if str(ent.get("matcher") or "").strip() in ("", "*", ".*"): wilds.append(f"{hf.parent.name}/{gn}:{ev}")
                    for h in ent.get("hooks") or []:
                        cmd = str(h.get("command") or "") if isinstance(h, dict) else ""
                        if '{"decision":"ask"}' in cmd and "else" in cmd: ask_fb = True
    if ask_fb: findings.append(_f("MEDIUM", "hooks", 'Global hooks.json falls back to {"decision":"ask"}.', "Change fallback branch to '{}'.", risk="SAFE_REVERSIBLE"))
    if wilds: findings.append(_f("INFO", "hooks", f"Wildcard tool matcher in {', '.join(wilds)}.", "Narrow matcher to specific tool names.", ms=10 * len(wilds)))
    return findings

def check_state(ghome: Path, orphaned_sidecars: list[str] | None = None) -> tuple[dict, list[dict]]:
    cdir, ldir = ghome / "antigravity-cli/crashes", ghome / "antigravity-cli/log"
    zc = sum(1 for p in (cdir.glob("*.log") if cdir.is_dir() else []) if p.is_file() and p.stat().st_size == 0)
    lfiles = sorted((p for p in (ldir.glob("cli-*.log") if ldir.is_dir() else []) if p.is_file()), key=lambda p: p.stat().st_mtime, reverse=True)
    lc, lbytes = len(lfiles), sum(p.stat().st_size for p in lfiles)
    fs = []
    if zc >= 5:
        fs.append(_f("INFO", "state", f"{zc} empty (0-byte) crash logs.", "Run 'agy-tune doctor --clean-safe' or delete 0-byte crash logs.", risk="SAFE_REVERSIBLE"))
    if lc >= 100 or lbytes >= 10 * 1024 * 1024:
        fs.append(_f("INFO", "state", f"{lc} CLI logs ({lbytes / (1024 * 1024):.1f} MB) in antigravity-cli/log.", "Run 'agy-tune doctor --clean-safe' to keep latest 30 logs.", risk="SAFE_REVERSIBLE"))
    if orphaned_sidecars:
        fs.append(_f("INFO", "state", f"{len(orphaned_sidecars)} orphaned sidecar entry(ies) for disabled plugin(s): {', '.join(orphaned_sidecars)}.", "Remove disabled plugin entries from config/config.json sidecars.", risk="SAFE_REVERSIBLE"))
    return {"zero_byte_crashes": zc, "log_files": lc, "log_bytes": lbytes, "orphaned_sidecars": orphaned_sidecars or []}, fs

def clean_safe_state(ghome: Path, keep_logs: int = 30) -> dict:
    cdir, ldir = ghome / "antigravity-cli/crashes", ghome / "antigravity-cli/log"
    rm_crashes = rm_logs = freed_bytes = 0
    if cdir.is_dir():
        for p in list(cdir.glob("*.log")):
            try:
                if p.is_file() and p.stat().st_size == 0:
                    p.unlink(); rm_crashes += 1
            except OSError: pass
    if ldir.is_dir():
        lfiles = sorted((p for p in ldir.glob("cli-*.log") if p.is_file()), key=lambda p: p.stat().st_mtime, reverse=True)
        for p in lfiles[keep_logs:]:
            try:
                sz = p.stat().st_size; p.unlink(); rm_logs += 1; freed_bytes += sz
            except OSError: pass
    return {"removed_empty_crashes": rm_crashes, "removed_old_logs": rm_logs, "freed_bytes": freed_bytes}

def compute_floors(ps: dict, mf: list[dict], hf: list[dict]) -> dict:
    def _e(c: int, fl: int) -> dict:
        rec = max(0, c - fl)
        return {"current": c, "floor": fl, "reclaimable": rec, "headroom_pct": round(rec * 100.0 / c, 1) if c else 0.0}
    rc, sc = int(ps["rules_tokens_est"]), int(ps["skills_tokens_est"])
    rb, sb, tb = _e(rc, FLOOR_RULES), _e(sc, FLOOR_SKILLS), _e(rc + sc, FLOOR_RULES + FLOOR_SKILLS)
    hb = _e(FLOOR_HOOK_MS + sum(int(f.get("impact_ms_est") or 0) for f in hf), FLOOR_HOOK_MS)
    mb = _e(len(mf), FLOOR_MCP)
    return {"rules_tokens": rb, "skills_tokens": sb, "total_prefix_tokens": tb, "hook_latency_ms": hb, "mcp_zombies": mb,
            "at_practical_floor": rb["reclaimable"] == sb["reclaimable"] == hb["reclaimable"] == mb["reclaimable"] == 0}

def main() -> int:
    ap = argparse.ArgumentParser(description="Diagnose Antigravity performance & token bloat.")
    ap.add_argument("--workspace", default=os.getcwd())
    ap.add_argument("--clean-safe", action="store_true", help="Safely delete 0-byte crash logs and old CLI logs (keep latest 30).")
    ap.add_argument("--json", action="store_true", dest="aj")
    ap.add_argument("--agent", action="store_true", dest="aa")
    a = ap.parse_args()
    gh = Path(os.environ.get("AGY_HOME") or (Path.home() / ".gemini")).expanduser()
    ah = Path(os.environ.get("AGY_AGENTS_HOME") or (Path.home() / ".agents")).expanduser()
    ws = Path(a.workspace).resolve() if a.workspace else None
    proot = Path(__file__).resolve().parent.parent

    if a.clean_safe:
        res = clean_safe_state(gh)
        if a.aj or a.aa: print(json.dumps(res, ensure_ascii=False))
        else: print(f"AGY Tune Safe Clean: removed {res['removed_empty_crashes']} empty crash logs, {res['removed_old_logs']} old CLI logs (freed {res['freed_bytes'] / (1024 * 1024):.2f} MB).")
        return 0

    dis, orphans = _load_disabled_plugins(gh)
    mf = check_mcp(gh)
    ps, pf = check_prefix(gh, ah, ws, dis)
    hf = check_hooks(gh, proot, dis)
    ss, sf = check_state(gh, orphans)
    findings = sorted(mf + pf + hf + sf, key=lambda f: (SEV_RANK.get(f["severity"], 9), -f["impact_tokens_est"], -f["impact_ms_est"]))
    floors = compute_floors(ps, mf, hf)

    if a.aa:
        print(json.dumps({"metrics": {"rules_tokens_est": ps["rules_tokens_est"], "skills_tokens_est": ps["skills_tokens_est"],
            "unique_skills": ps["unique_skills"], "duplicate_skills": len(ps["duplicate_skills"]),
            "heavy_desc_count": ps["heavy_desc_count"], "zero_byte_crashes": ss["zero_byte_crashes"]},
            "floors": {"total_prefix_reclaimable_tok": floors["total_prefix_tokens"]["reclaimable"],
            "total_prefix_headroom_pct": floors["total_prefix_tokens"]["headroom_pct"],
            "hook_reclaimable_ms": floors["hook_latency_ms"]["reclaimable"], "mcp_zombies": floors["mcp_zombies"]["current"],
            "at_practical_floor": floors["at_practical_floor"]}, "top_proposals": findings[:6],
            "top_heavy_skills": ps["top_heavy_skills"]}, ensure_ascii=False, separators=(",", ":")))
        return 0
    if a.aj:
        print(json.dumps({"gemini_home": str(gh), "workspace": str(ws) if ws else None, "prefix": ps, "floors": floors, "state": ss, "findings": findings}, indent=2, ensure_ascii=False))
        return 0
    tp, hl, mz = floors["total_prefix_tokens"], floors["hook_latency_ms"], floors["mcp_zombies"]
    print(f"AGY Tune Doctor Report\n{'='*60}\nRules prefix   : ~{ps['rules_tokens_est']} tok ({ps['rules_bytes']} B)\n"
          f"Skills prefix  : ~{ps['skills_tokens_est']} tok ({ps['unique_skills']} unique, {len(ps['duplicate_skills'])} dup, {ps['heavy_desc_count']} heavy >{HEAVY_TOK}tok)\n"
          f"State hygiene  : {ss['log_files']} cli logs, {ss['zero_byte_crashes']} empty crash logs\n"
          f"Floors/headroom: prefix ~{tp['current']}/{tp['floor']} tok (reclaimable ~{tp['reclaimable']}, {tp['headroom_pct']}%), hook ~{hl['current']}/{hl['floor']} ms, zombie MCP {mz['current']}/{mz['floor']}")
    if floors["at_practical_floor"] and not any(f["severity"] in ("HIGH", "MEDIUM") for f in findings):
        print("Tuning status  : [AT PRACTICAL FLOOR]")
    print(f"\nProposals ({len(findings)}):")
    for f in findings: print(f"  [{f['severity']}] ({f['category']}, {f['risk']}) {f['message']}\n         Fix: {f['fix']}")
    if not findings: print("  [OK] No actionable issues detected.")
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
