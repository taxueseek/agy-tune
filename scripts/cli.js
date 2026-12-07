#!/usr/bin/env node
"use strict";
const fs = require("fs"), os = require("os"), path = require("path"), { spawnSync } = require("child_process");
const PKG_ROOT = path.resolve(__dirname, "..");
const pkg = JSON.parse(fs.readFileSync(path.join(PKG_ROOT, "plugin.json"), "utf8"));
const COPY = ["plugin.json","hooks.json","README.md","README.zh.md","README.ja.md","LICENSE","assets","docs","rules","skills","scripts"];
const pluginDir = () => path.join(process.env.AGY_HOME || path.join(os.homedir(), ".gemini"), "config", "plugins", "agy-tune");
const run = (c, a, o = {}) => spawnSync(c, a, { stdio: "inherit", ...o });
const has = (c) => spawnSync("sh", ["-c", `command -v ${c} >/dev/null 2>&1`]).status === 0;

function copyRec(s, d) {
  const st = fs.statSync(s);
  if (st.isDirectory()) {
    fs.mkdirSync(d, { recursive: true });
    for (const e of fs.readdirSync(s))
      if (e !== "__pycache__" && e !== ".DS_Store" && !e.endsWith(".pyc")) copyRec(path.join(s, e), path.join(d, e));
  } else {
    fs.mkdirSync(path.dirname(d), { recursive: true });
    fs.copyFileSync(s, d); fs.chmodSync(d, st.mode);
  }
}

function install() {
  const dst = pluginDir();
  console.log(`agy-tune v${pkg.version}: installing to ${dst}`);
  fs.mkdirSync(dst, { recursive: true });
  for (const it of COPY) { const s = path.join(PKG_ROOT, it); if (fs.existsSync(s)) copyRec(s, path.join(dst, it)); }
  for (const f of ["scripts/run-guard.sh","scripts/build-native.sh","scripts/cli.js","scripts/smoke.sh","scripts/cmd_guard.py","scripts/auto_compact.py","skills/agy-tune/scripts/run.py"]) {
    const p = path.join(dst, f); if (fs.existsSync(p)) fs.chmodSync(p, 0o755);
  }
  if (run("sh", [path.join(dst, "scripts/build-native.sh")], { cwd: dst }).status !== 0)
    console.log("agy-tune: native C build skipped; Python fallback active.");
  if (has("agy")) run("agy", ["plugin", "enable", "agy-tune"]);
  console.log("agy-tune: installation complete.");
}

function execNativeOrPy(nativeSub, pyScript, args) {
  const nbin = path.join(PKG_ROOT, "bin/context-guard");
  if (nativeSub && fs.existsSync(nbin)) process.exit(run(nbin, [nativeSub, ...args]).status ?? 1);
  const py = ["/opt/homebrew/bin/python3", "/usr/local/bin/python3", "python3"].find((c) => c.startsWith("/") ? fs.existsSync(c) : has(c));
  if (!py) { console.error("agy-tune: Python 3 not found."); process.exit(1); }
  process.exit(run(py, [path.join(PKG_ROOT, "scripts", pyScript), ...args]).status ?? 1);
}

const [, , cmd, ...rest] = process.argv;
if (!cmd || cmd === "install") install();
else if (cmd === "uninstall") { if (has("agy")) run("agy", ["plugin", "disable", "agy-tune"]); fs.rmSync(pluginDir(), { recursive: true, force: true }); console.log("agy-tune: uninstalled."); }
else if (["status", "pause", "resume"].includes(cmd)) execNativeOrPy(cmd, "control.py", [cmd, ...rest]);
else if (cmd === "audit") execNativeOrPy("audit", "audit_context_bloat.py", rest);
else if (cmd === "ledger") execNativeOrPy(null, "control.py", [cmd, ...rest]);
else if (cmd === "doctor") execNativeOrPy(null, "doctor.py", rest);
else if (cmd === "bench") execNativeOrPy(null, "bench.py", rest);
else if (cmd === "compact") execNativeOrPy(null, "auto_compact.py", rest);
else if (["-v", "--version", "version"].includes(cmd)) console.log(pkg.version);
else { console.log(`agy-tune v${pkg.version}: install | uninstall | status | pause | resume | doctor | audit | bench | compact | ledger`); process.exit(["-h","--help","help"].includes(cmd) ? 0 : 1); }
