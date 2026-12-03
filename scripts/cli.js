#!/usr/bin/env node
"use strict";

const fs = require("fs");
const os = require("os");
const path = require("path");
const { spawnSync } = require("child_process");

const PKG_ROOT = path.resolve(__dirname, "..");
const pkg = JSON.parse(fs.readFileSync(path.join(PKG_ROOT, "plugin.json"), "utf8"));

const COPY_ITEMS = [
  "plugin.json",
  "hooks.json",
  "README.md",
  "README.zh.md",
  "README.ja.md",
  "LICENSE",
  "assets",
  "docs",
  "rules",
  "skills",
  "scripts",
];

function getAgyHome() {
  return process.env.AGY_HOME || path.join(os.homedir(), ".gemini");
}

function getPluginDir() {
  return path.join(getAgyHome(), "config", "plugins", "agy-tune");
}

function copyRecursive(src, dst) {
  const stat = fs.statSync(src);
  if (stat.isDirectory()) {
    fs.mkdirSync(dst, { recursive: true });
    for (const entry of fs.readdirSync(src)) {
      if (entry === "__pycache__" || entry === ".DS_Store" || entry.endsWith(".pyc")) continue;
      copyRecursive(path.join(src, entry), path.join(dst, entry));
    }
  } else {
    fs.mkdirSync(path.dirname(dst), { recursive: true });
    fs.copyFileSync(src, dst);
    fs.chmodSync(dst, stat.mode);
  }
}

function run(cmd, args, opts = {}) {
  return spawnSync(cmd, args, { stdio: "inherit", ...opts });
}

function hasCommand(cmd) {
  const check = spawnSync("sh", ["-c", `command -v ${cmd} >/dev/null 2>&1`]);
  return check.status === 0;
}

function cmdInstall() {
  const targetDir = getPluginDir();
  console.log(`agy-tune v${pkg.version}: installing to ${targetDir}`);
  fs.mkdirSync(targetDir, { recursive: true });

  for (const item of COPY_ITEMS) {
    const src = path.join(PKG_ROOT, item);
    if (fs.existsSync(src)) {
      copyRecursive(src, path.join(targetDir, item));
    }
  }

  for (const sh of [
    "scripts/run-guard.sh",
    "scripts/build-native.sh",
    "scripts/cli.js",
    "scripts/smoke.sh",
    "skills/agy-tune/scripts/run.py",
  ]) {
    const p = path.join(targetDir, sh);
    if (fs.existsSync(p)) fs.chmodSync(p, 0o755);
  }

  const buildRes = run("sh", [path.join(targetDir, "scripts", "build-native.sh")], { cwd: targetDir });
  if (buildRes.status !== 0) {
    console.log("agy-tune: native C build skipped; stdlib Python 3 fallback will be used.");
  }

  if (hasCommand("agy")) {
    run("agy", ["plugin", "enable", "agy-tune"]);
  } else {
    console.log("agy-tune: `agy` CLI not found in PATH. Restart Antigravity or enable agy-tune in Plugins.");
  }

  console.log("agy-tune: installation complete.");
}

function cmdUninstall() {
  const targetDir = getPluginDir();
  if (hasCommand("agy")) {
    run("agy", ["plugin", "disable", "agy-tune"]);
  }
  if (fs.existsSync(targetDir)) {
    fs.rmSync(targetDir, { recursive: true, force: true });
    console.log(`agy-tune: removed ${targetDir}`);
  } else {
    console.log(`agy-tune: not installed at ${targetDir}`);
  }
}

function findPython3() {
  for (const cand of ["/opt/homebrew/bin/python3", "/usr/local/bin/python3", "python3"]) {
    if (cand.startsWith("/") ? fs.existsSync(cand) : hasCommand(cand)) {
      return cand;
    }
  }
  return null;
}

function cmdPythonScript(scriptName, extraArgs) {
  const py = findPython3();
  if (!py) {
    console.error("agy-tune: Python 3 not found in PATH. Install Python 3 to run diagnostics.");
    process.exit(1);
  }
  const scriptPath = path.join(PKG_ROOT, "scripts", scriptName);
  const res = run(py, [scriptPath, ...extraArgs]);
  process.exit(res.status == null ? 1 : res.status);
}

function printHelp() {
  console.log(`agy-tune v${pkg.version} — Antigravity performance & token optimizer

Usage:
  npx -y agy-tune install           Install/update plugin, build native C guard, and enable
  npx -y agy-tune uninstall         Disable and remove the plugin
  npx -y agy-tune status [args]     Show guard runtime mode, pause state, and recent events
  npx -y agy-tune pause             Temporarily pause context-guard without restarting
  npx -y agy-tune resume            Resume context-guard
  npx -y agy-tune doctor [args]     Run environment diagnostics & floor budgets (--json / --agent)
  npx -y agy-tune audit [args]      Audit historical session bloat (--json / --agent)
  npx -y agy-tune bench [args]      Run interleaved A/B benchmarks with correctness gates
  npx -y agy-tune ledger [args]     Record or view tuning experiments & plateau detection
  npx -y agy-tune --version         Print version
  npx -y agy-tune --help            Show this help
`);
}

const [, , subcmd, ...rest] = process.argv;

switch (subcmd) {
  case undefined:
  case "install":
    cmdInstall();
    break;
  case "uninstall":
    cmdUninstall();
    break;
  case "status":
  case "pause":
  case "resume":
  case "ledger":
    cmdPythonScript("control.py", [subcmd, ...rest]);
    break;
  case "doctor":
    cmdPythonScript("doctor.py", rest);
    break;
  case "audit":
    cmdPythonScript("audit_context_bloat.py", rest);
    break;
  case "bench":
    cmdPythonScript("bench.py", rest);
    break;
  case "-v":
  case "--version":
  case "version":
    console.log(pkg.version);
    break;
  case "-h":
  case "--help":
  case "help":
    printHelp();
    break;
  default:
    console.error(`agy-tune: unknown command "${subcmd}"`);
    printHelp();
    process.exit(1);
}
