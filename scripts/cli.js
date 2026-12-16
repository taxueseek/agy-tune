#!/usr/bin/env node
"use strict";
const fs = require("fs"), os = require("os"), path = require("path"), { spawnSync } = require("child_process");
const PKG_ROOT = path.resolve(__dirname, "..");
const pkg = JSON.parse(fs.readFileSync(path.join(PKG_ROOT, "plugin.json"), "utf8"));
const COPY = ["plugin.json","hooks.json","README.md","README.zh.md","README.ja.md","LICENSE","assets","docs","rules","skills","scripts"];
const pluginDir = () => path.join(process.env.AGY_HOME || path.join(os.homedir(), ".gemini"), "config", "plugins", "agy-tune");
const run = (c, a, o = {}) => spawnSync(c, a, { stdio: "inherit", ...o });
const has = (c) => spawnSync("sh", ["-c", `command -v ${c} >/dev/null 2>&1`]).status === 0;
const copyRec = (s, d) => {
  const st = fs.statSync(s);
  if (st.isDirectory()) { fs.mkdirSync(d, { recursive: true }); for (const e of fs.readdirSync(s)) if (e !== "__pycache__" && e !== ".DS_Store" && !e.endsWith(".pyc")) copyRec(path.join(s, e), path.join(d, e)); }
  else { fs.mkdirSync(path.dirname(d), { recursive: true }); fs.copyFileSync(s, d); fs.chmodSync(d, st.mode); }
};
const [, , cmd, ...rest] = process.argv;
if (!cmd || cmd === "install") {
  const dst = pluginDir(); console.log(`agy-tune v${pkg.version}: installing to ${dst}`);
  fs.mkdirSync(dst, { recursive: true });
  for (const it of COPY) { const s = path.join(PKG_ROOT, it); if (fs.existsSync(s)) copyRec(s, path.join(dst, it)); }
  for (const f of ["scripts/build-native.sh","scripts/cli.js","scripts/smoke.sh","scripts/fallback.py","scripts/auto_compact.py","scripts/ssd_audit.py","skills/agy-tune/scripts/run.sh","skills/agy-tune/scripts/run.py"]) {
    const p = path.join(dst, f); if (fs.existsSync(p)) fs.chmodSync(p, 0o755);
  }
  if (run("sh", [path.join(dst, "scripts/build-native.sh")], { cwd: dst }).status !== 0) console.log("agy-tune: native C build skipped; fallback.py active.");
  if (has("agy")) run("agy", ["plugin", "enable", "agy-tune"]);
  console.log("agy-tune: installation complete.");
} else if (cmd === "uninstall") {
  if (has("agy")) run("agy", ["plugin", "disable", "agy-tune"]);
  fs.rmSync(pluginDir(), { recursive: true, force: true }); console.log("agy-tune: uninstalled.");
} else if (["status","pause","resume","audit","doctor","ledger","check"].includes(cmd)) {
  const candidates = [path.join(PKG_ROOT, "bin/agy-tune"), path.join(pluginDir(), "bin/agy-tune")];
  const nbin = candidates.find((p) => fs.existsSync(p));
  if (nbin) process.exit(run(nbin, [cmd, ...rest]).status ?? 1);
  process.exit(run("python3", [path.join(PKG_ROOT, "scripts/fallback.py"), cmd, ...rest]).status ?? 1);
} else if (cmd === "bench" || cmd === "compact" || cmd === "ssd-audit") {
  const map = { bench: "bench.py", compact: "auto_compact.py", "ssd-audit": "ssd_audit.py" };
  process.exit(run("python3", [path.join(PKG_ROOT, "scripts", map[cmd]), ...rest]).status ?? 1);
} else if (["-v","--version","version"].includes(cmd)) console.log(pkg.version);
else { console.log(`agy-tune v${pkg.version}: install | uninstall | check | doctor | audit | status | pause | resume | ledger | bench | compact | ssd-audit`); process.exit(["-h","--help","help"].includes(cmd) ? 0 : 1); }
