"""End-to-end tests for agy-tune: C/Python context-guard parity, router, doctor, and bloat audit."""

from __future__ import annotations

import json
import os
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SCRIPTS = ROOT / "scripts"
PY_GUARD = SCRIPTS / "context_guard.py"
RUN_GUARD = SCRIPTS / "run-guard.sh"
NATIVE_BIN = ROOT / "bin" / "context-guard"


def call_hook(cmd: list[str], payload: str, env_extra: dict[str, str] | None = None) -> dict:
    env = os.environ.copy()
    for var in (
        "PLUGIN_DATA",
        "AGY_CONTEXT_GUARD_MAX_LINES",
        "AGY_CONTEXT_GUARD_MAX_BYTES",
        "AGY_CONTEXT_GUARD_CACHE_FILE",
        "AGY_CONTEXT_GUARD_MODE",
        "AGY_CONTEXT_GUARD_IMAGE_KB",
        "AGY_CONTEXT_GUARD_OUTLINE",
    ):
        env.pop(var, None)
    env["AGY_CONTEXT_GUARD_DEDUP_SEC"] = "0"
    if env_extra:
        env.update(env_extra)
    if "AGY_CONTEXT_GUARD_DATA_DIR" not in env and "PLUGIN_DATA" not in env:
        with tempfile.TemporaryDirectory(prefix="agy-test-hook-") as td:
            env["AGY_CONTEXT_GUARD_DATA_DIR"] = td
            proc = subprocess.run(cmd, input=payload.encode("utf-8"), capture_output=True, check=True, env=env)
            return json.loads(proc.stdout.decode("utf-8"))
    proc = subprocess.run(cmd, input=payload.encode("utf-8"), capture_output=True, check=True, env=env)
    return json.loads(proc.stdout.decode("utf-8"))


class ContextGuardTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.targets: list[tuple[str, list[str]]] = [
            ("python", [sys.executable, str(PY_GUARD)]),
            ("router", [str(RUN_GUARD)]),
        ]
        if NATIVE_BIN.is_file() and os.access(NATIVE_BIN, os.X_OK):
            cls.targets.append(("c-binary", [str(NATIVE_BIN)]))

        cls._tmp = tempfile.TemporaryDirectory()
        cls.tmp = Path(cls._tmp.name)

        cls.small = cls.tmp / "small.py"
        cls.small.write_text("\n".join(f"line {i}" for i in range(1, 101)) + "\n", encoding="utf-8")

        cls.large = cls.tmp / "large.py"
        cls.large.write_text("\n".join(f"line {i}" for i in range(1, 501)) + "\n", encoding="utf-8")

        cls.minified = cls.tmp / "bundle.min.json"
        cls.minified.write_text('{"data":"' + ("x" * 45000) + '"}', encoding="utf-8")

        cls.cjk = cls.tmp / "中文 路径.md"
        cls.cjk.write_text("\n".join(f"第{i}行" for i in range(1, 301)) + "\n", encoding="utf-8")

        cls.image = cls.tmp / "pic.png"
        cls.image.write_bytes(b"\x89PNG\r\n\x1a\n" + b"0" * 50000)

    @classmethod
    def tearDownClass(cls) -> None:
        cls._tmp.cleanup()

    def assertAllImpls(
        self,
        payload: dict | str,
        expected: str,
        env_extra: dict[str, str] | None = None,
        expected_overwrite: dict | None = None,
    ) -> None:
        raw = payload if isinstance(payload, str) else json.dumps(payload, ensure_ascii=False)
        for label, cmd in self.targets:
            with self.subTest(impl=label):
                res = call_hook(cmd, raw, env_extra=env_extra)
                self.assertEqual(res.get("decision"), expected, msg=f"{label}: {res}")
                if expected_overwrite is not None:
                    self.assertEqual(res.get("overwrite"), expected_overwrite, msg=f"{label}: {res}")

    def test_small_and_large_unbounded(self) -> None:
        self.assertAllImpls({"toolCall": {"name": "read_file", "args": {"Path": str(self.small)}}}, "allow")
        # Default clamp mode rewrites unbounded large file to lines 1-200 in-place
        self.assertAllImpls(
            {"toolCall": {"name": "read_file", "args": {"Path": str(self.large)}}},
            "allow",
            expected_overwrite={"StartLine": 1, "EndLine": 200},
        )
        # Explicit deny mode preserves hard block
        self.assertAllImpls(
            {"toolCall": {"name": "read_file", "args": {"Path": str(self.large)}}},
            "deny",
            env_extra={"AGY_CONTEXT_GUARD_MODE": "deny"},
        )

    def test_span_and_invalid_ranges(self) -> None:
        self.assertAllImpls({"toolCall": {"name": "read_file", "args": {"Path": str(self.large), "StartLine": 1, "EndLine": 200}}}, "allow")
        # Default clamp mode rewrites oversized 1-400 span to 1-200
        self.assertAllImpls(
            {"toolCall": {"name": "read_file", "args": {"Path": str(self.large), "StartLine": 1, "EndLine": 400}}},
            "allow",
            expected_overwrite={"StartLine": 1, "EndLine": 200},
        )
        self.assertAllImpls(
            {"toolCall": {"name": "read_file", "args": {"Path": str(self.large), "StartLine": 1, "EndLine": 400}}},
            "deny",
            env_extra={"AGY_CONTEXT_GUARD_MODE": "deny"},
        )
        self.assertAllImpls({"toolCall": {"name": "read_file", "args": {"Path": str(self.small), "StartLine": 50, "EndLine": 10}}}, "deny")
        self.assertAllImpls({"toolCall": {"name": "read_file", "args": {"Path": str(self.small), "StartLine": 0, "EndLine": 10}}}, "deny")

    def test_minified_and_binary(self) -> None:
        # Minified single-line file must be hard denied even in default clamp mode
        self.assertAllImpls({"toolCall": {"name": "read_file", "args": {"Path": str(self.minified)}}}, "deny")
        # Ranged read on a minified single-line file must still enforce MAX_BYTES
        self.assertAllImpls(
            {"toolCall": {"name": "read_file", "args": {"Path": str(self.minified), "StartLine": 1, "EndLine": 1}}},
            "deny",
        )
        # StartLine-only read on a 2nd-line giant blob must also enforce MAX_BYTES
        giant_l2 = self.tmp / "giant_line2.log"
        giant_l2.write_text("header\n" + ("y" * 45000) + "\n", encoding="utf-8")
        self.assertAllImpls(
            {"toolCall": {"name": "read_file", "args": {"Path": str(giant_l2), "StartLine": 2}}},
            "deny",
        )
        # Normal >MAX_BYTES multi-line file: unbounded read clamps safely to 1-200; small slice allowed directly
        big_normal = self.tmp / "big_normal.txt"
        big_normal.write_text("\n".join(f"normal line {i:04d} " + ("a" * 80) for i in range(1, 501)) + "\n", encoding="utf-8")
        self.assertAllImpls(
            {"toolCall": {"name": "read_file", "args": {"Path": str(big_normal)}}},
            "allow",
            expected_overwrite={"StartLine": 1, "EndLine": 200},
        )
        self.assertAllImpls(
            {"toolCall": {"name": "read_file", "args": {"Path": str(big_normal), "StartLine": 1, "EndLine": 50}}},
            "allow",
        )
        self.assertAllImpls({"toolCall": {"name": "read_file", "args": {"Path": str(self.image)}}}, "allow")

    def test_deny_reasons_include_handoff_hint(self) -> None:
        cases = [
            ({"toolCall": {"name": "read_file", "args": {"Path": str(self.large)}}}, {"AGY_CONTEXT_GUARD_MODE": "deny"}),
            ({"toolCall": {"name": "read_file", "args": {"Path": str(self.large), "StartLine": 1, "EndLine": 400}}}, {"AGY_CONTEXT_GUARD_MODE": "deny"}),
            ({"toolCall": {"name": "read_file", "args": {"Path": str(self.minified), "StartLine": 1, "EndLine": 1}}}, None),
            ({"toolCall": {"name": "read_file", "args": {"Path": str(self.small), "StartLine": 50, "EndLine": 10}}}, None),
        ]
        for payload, env_extra in cases:
            raw = json.dumps(payload, ensure_ascii=False)
            for label, cmd in self.targets:
                with self.subTest(impl=label, args=payload["toolCall"]["args"]):
                    res = call_hook(cmd, raw, env_extra=env_extra)
                    self.assertEqual(res.get("decision"), "deny")
                    self.assertIn("Next:", res.get("reason", ""), msg=f"{label}: {res}")

    def test_cjk_env_and_fail_open(self) -> None:
        self.assertAllImpls(
            {"toolCall": {"name": "read_file", "args": {"Path": str(self.cjk)}}},
            "allow",
            expected_overwrite={"StartLine": 1, "EndLine": 200},
        )
        self.assertAllImpls({"toolCall": {"name": "read_file", "args": {"Path": str(self.cjk), "StartLine": 1, "EndLine": 100}}}, "allow")
        self.assertAllImpls(
            {"toolCall": {"name": "read_file", "args": {"Path": str(self.small)}}},
            "allow",
            env_extra={"AGY_CONTEXT_GUARD_MAX_LINES": "50"},
            expected_overwrite={"StartLine": 1, "EndLine": 50},
        )
        self.assertAllImpls(
            {"toolCall": {"name": "read_file", "args": {"Path": str(self.small)}}},
            "deny",
            env_extra={"AGY_CONTEXT_GUARD_MAX_LINES": "50", "AGY_CONTEXT_GUARD_MODE": "deny"},
        )
        self.assertAllImpls("", "allow")
        self.assertAllImpls("{broken json", "allow")

    def test_duplicate_read_guard_and_mtime_invalidation(self) -> None:
        for label, cmd in self.targets:
            with self.subTest(impl=label):
                target = self.tmp / f"dedup_{label}.py"
                target.write_text("\n".join(f"line {i}" for i in range(1, 121)) + "\n", encoding="utf-8")
                cache = self.tmp / f"cache_{label}.tsv"
                env_on = {
                    "AGY_CONTEXT_GUARD_DEDUP_SEC": "60",
                    "AGY_CONTEXT_GUARD_CACHE_FILE": str(cache),
                }
                p_slice = json.dumps({"conversationId": "sess-A", "toolCall": {"name": "read_file", "args": {"Path": str(target), "StartLine": 1, "EndLine": 80}}})
                p_sub = json.dumps({"conversationId": "sess-A", "toolCall": {"name": "read_file", "args": {"Path": str(target), "StartLine": 10, "EndLine": 40}}})
                p_other = json.dumps({"conversationId": "sess-A", "toolCall": {"name": "read_file", "args": {"Path": str(target), "StartLine": 81, "EndLine": 120}}})
                p_other_session = json.dumps({"conversationId": "sess-B", "toolCall": {"name": "read_file", "args": {"Path": str(target), "StartLine": 1, "EndLine": 80}}})

                # First read allowed; identical & sub-range immediately denied; disjoint range allowed
                self.assertEqual(call_hook(cmd, p_slice, env_extra=env_on)["decision"], "allow")
                dup_res = call_hook(cmd, p_slice, env_extra=env_on)
                self.assertEqual(dup_res["decision"], "deny")
                self.assertIn("duplicate read", dup_res.get("reason", ""))
                self.assertIn("lines 1-80", dup_res.get("reason", ""))
                self.assertIn("Next:", dup_res.get("reason", ""))
                self.assertEqual(call_hook(cmd, p_sub, env_extra=env_on)["decision"], "deny")
                self.assertEqual(call_hook(cmd, p_other, env_extra=env_on)["decision"], "allow")

                # Different session must NOT be blocked by sess-A's cache
                self.assertEqual(call_hook(cmd, p_other_session, env_extra=env_on)["decision"], "allow")

                # Editing the file (size/mtime change) immediately allows re-reading the same range
                target.write_text("\n".join(f"edited line {i}" for i in range(1, 125)) + "\n", encoding="utf-8")
                self.assertEqual(call_hook(cmd, p_slice, env_extra=env_on)["decision"], "allow")

                # Setting DEDUP_SEC=0 disables duplicate read guard
                env_off = {
                    "AGY_CONTEXT_GUARD_DEDUP_SEC": "0",
                    "AGY_CONTEXT_GUARD_CACHE_FILE": str(cache),
                }
                self.assertEqual(call_hook(cmd, p_slice, env_extra=env_off)["decision"], "allow")

    def test_plugin_data_cache_path(self) -> None:
        for label, cmd in self.targets:
            with self.subTest(impl=label):
                pdata = self.tmp / f"pdata_{label}"
                target = self.tmp / f"pdata_file_{label}.py"
                target.write_text("\n".join(f"line {i}" for i in range(1, 61)) + "\n", encoding="utf-8")
                env_pd = {
                    "AGY_CONTEXT_GUARD_DEDUP_SEC": "60",
                    "PLUGIN_DATA": str(pdata),
                }
                payload = json.dumps({"conversationId": "sess-pd", "toolCall": {"name": "read_file", "args": {"Path": str(target), "StartLine": 1, "EndLine": 40}}})
                self.assertEqual(call_hook(cmd, payload, env_extra=env_pd)["decision"], "allow")
                self.assertEqual(call_hook(cmd, payload, env_extra=env_pd)["decision"], "deny")
                cache_files = list(pdata.glob("read-cache-*.tsv"))
                self.assertEqual(len(cache_files), 1, msg=f"{label}: expected cache under PLUGIN_DATA")


class DoctorAndAuditTests(unittest.TestCase):
    def test_doctor_detects_fake_disabled_mcp_agents_skills_and_agent_mode(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            ghome = root / ".gemini"
            ahome = root / ".agents"
            ws = root / "workspace"
            (ghome / "config").mkdir(parents=True)
            (ahome / "skills" / "shared-skill").mkdir(parents=True)
            (ghome / "skills").mkdir(parents=True)
            (ghome / "config" / "skills" / "demo").mkdir(parents=True)
            (ghome / "antigravity-cli" / "crashes").mkdir(parents=True)

            (ghome / "config" / "mcp_config.json").write_text(
                json.dumps({"mcpServers": {"idle-mcp": {"command": "python3", "disabled": True}}}),
                encoding="utf-8",
            )
            (ghome / "config" / "hooks.json").write_text(
                '{"x":{"PreToolUse":[{"matcher":"*","hooks":[{"command":"if false; then true; else printf \'{\\"decision\\":\\"ask\\"}\'; fi"}]}]}}',
                encoding="utf-8",
            )
            shared_md = "---\nname: shared-skill\ndescription: " + ("very verbose detail " * 35) + "\n---\nbody\n"
            (ahome / "skills" / "shared-skill" / "SKILL.md").write_text(shared_md, encoding="utf-8")
            os.symlink(ahome / "skills" / "shared-skill", ghome / "skills" / "shared-skill")
            (ghome / "config" / "skills" / "demo" / "SKILL.md").write_text(
                "---\nname: demo\ndescription: demo skill\n---\nbody\n",
                encoding="utf-8",
            )
            for i in range(6):
                (ghome / "antigravity-cli" / "crashes" / f"crash_{i}.log").write_bytes(b"")

            env = os.environ.copy()
            env["AGY_HOME"] = str(ghome)
            env["AGY_AGENTS_HOME"] = str(ahome)
            proc = subprocess.run(
                [sys.executable, str(SCRIPTS / "doctor.py"), "--workspace", str(ws), "--json"],
                capture_output=True, text=True, check=True, env=env,
            )
            report = json.loads(proc.stdout)
            cats = {f["category"] for f in report["findings"]}
            self.assertIn("mcp", cats)
            self.assertIn("skills", cats)
            self.assertIn("hooks", cats)
            self.assertIn("state", cats)
            self.assertEqual(report["prefix"]["unique_skills"], 2)
            self.assertEqual(report["prefix"]["duplicate_skills"][0]["kind"], "symlink_same_target")
            self.assertGreaterEqual(report["prefix"]["heavy_desc_count"], 1)
            self.assertTrue(any("Wildcard PreToolUse matcher" in f["message"] for f in report["findings"]))

            agent_proc = subprocess.run(
                [sys.executable, str(SCRIPTS / "doctor.py"), "--workspace", str(ws), "--agent"],
                capture_output=True, text=True, check=True, env=env,
            )
            compact = json.loads(agent_proc.stdout)
            self.assertIn("metrics", compact)
            self.assertIn("top_proposals", compact)
            self.assertLess(len(agent_proc.stdout), len(proc.stdout))

    def test_audit_context_bloat_json(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            ghome = Path(td) / ".gemini"
            log_dir = ghome / "antigravity-cli/brain/abcd1234/.system_generated/logs"
            log_dir.mkdir(parents=True)
            lines = [
                {"type": "SYSTEM_MESSAGE", "created_at": "2026-11-20T10:00:00Z", "content": "Reminder: work efficiently."},
                {
                    "type": "PLANNER_RESPONSE",
                    "created_at": "2026-11-20T10:00:05Z",
                    "input_tokens": 10000,
                    "cache_read_tokens": 20000,
                    "tool_calls": [
                        {"name": "run_command", "args": {"CommandLine": "rg foo src/"}},
                        {"name": "read_file", "args": {"Path": "/tmp/x.py", "StartLine": 1, "EndLine": 400}},
                    ],
                },
                {"type": "GENERIC", "created_at": "2026-11-20T10:00:06Z", "content": "x" * 1000},
                {
                    "type": "GENERIC",
                    "created_at": "2026-11-20T10:00:06Z",
                    "content": "A pre-tool hook changed the arguments of this tool call before it ran. Changed: StartLine, EndLine.\n" + ("y" * 400),
                },
                {
                    "type": "PLANNER_RESPONSE",
                    "created_at": "2026-11-20T10:00:10Z",
                    "input_tokens": 20000,
                    "cache_read_tokens": 60000,
                    "tool_calls": [
                        {"name": "read_file", "args": {"Path": "/tmp/y.py", "StartLine": 1, "EndLine": 400}},
                        {"name": "edit_file", "args": {"Path": "/tmp/x.py"}},
                    ],
                },
                {"type": "GENERIC", "created_at": "2026-11-20T10:00:11Z", "content": "context-guard: duplicate read of y.py"},
                {"type": "GENERIC", "created_at": "2026-11-20T10:00:11Z", "content": "Made 1 replacement"},
            ]
            (log_dir / "transcript.jsonl").write_text("\n".join(json.dumps(x) for x in lines) + "\n", encoding="utf-8")

            env = os.environ.copy()
            env["AGY_HOME"] = str(ghome)
            proc = subprocess.run(
                [sys.executable, str(SCRIPTS / "audit_context_bloat.py"), "--since", "2026-11-01", "--json"],
                capture_output=True, text=True, check=True, env=env,
            )
            summary = json.loads(proc.stdout)
            self.assertEqual(summary["coding_sessions"], 1)
            self.assertEqual(summary["first_turn_ctx_median"], 30000)
            self.assertEqual(summary["first_edit_ctx_median"], 80000)
            self.assertEqual(summary["oversized_gt250_slices"], 2)
            self.assertEqual(summary["work_efficiently_reminders"], 1)
            self.assertEqual(summary["unthrottled_cmds"], 1)
            self.assertEqual(summary["guard_clamps"], 1)
            self.assertEqual(summary["guard_denies"], 1)
            self.assertEqual(summary["tool_output_chars"]["run_command"], 1000)
            self.assertGreater(summary["tool_output_share_pct"]["run_command"], 50.0)

            agent_proc = subprocess.run(
                [sys.executable, str(SCRIPTS / "audit_context_bloat.py"), "--since", "2026-11-01", "--agent"],
                capture_output=True, text=True, check=True, env=env,
            )
            compact = json.loads(agent_proc.stdout)
            self.assertEqual(compact["metrics"]["guard_clamps"], 1)
            self.assertLess(len(agent_proc.stdout), len(proc.stdout))


class ContractAndParityGateTests(unittest.TestCase):
    def test_c_and_python_constants_and_binary_exts_parity(self) -> None:
        c_src = (SCRIPTS / "context_guard.c").read_text(encoding="utf-8")
        py_src = PY_GUARD.read_text(encoding="utf-8")

        c_consts = {
            "MAX_LINES": int(re.search(r"#define\s+DEFAULT_MAX_LINES\s+(\d+)", c_src).group(1)),
            "CLAMP_LINES": int(re.search(r"#define\s+DEFAULT_CLAMP_LINES\s+(\d+)", c_src).group(1)),
            "MAX_BYTES": int(re.search(r"#define\s+DEFAULT_MAX_BYTES\s+(\d+)", c_src).group(1)),
            "DEDUP_SEC": int(re.search(r"#define\s+DEFAULT_DEDUP_SEC\s+(\d+)", c_src).group(1)),
            "MAX_CACHE_ENTRIES": int(re.search(r"#define\s+MAX_CACHE_ENTRIES\s+(\d+)", c_src).group(1)),
            "EVENT_LOG_MAX_BYTES": int(re.search(r"#define\s+EVENT_LOG_MAX_BYTES\s+(\d+)", c_src).group(1)),
        }
        py_consts = {
            "MAX_LINES": int(re.search(r'AGY_CONTEXT_GUARD_MAX_LINES",\s*"?(\d+)"?', py_src).group(1)),
            "CLAMP_LINES": int(re.search(r"CLAMP_LINES\s*=\s*min\(MAX_LINES,\s*(\d+)\)", py_src).group(1)),
            "MAX_BYTES": int(re.search(r'AGY_CONTEXT_GUARD_MAX_BYTES",\s*"?(\d+)"?', py_src).group(1)),
            "DEDUP_SEC": int(re.search(r'AGY_CONTEXT_GUARD_DEDUP_SEC",\s*"?(\d+)"?', py_src).group(1)),
            "MAX_CACHE_ENTRIES": int(re.search(r"MAX_CACHE_ENTRIES\s*=\s*(\d+)", py_src).group(1)),
            "EVENT_LOG_MAX_BYTES": int(re.search(r"EVENT_LOG_MAX_BYTES\s*=\s*(\d+)", py_src).group(1)),
        }
        self.assertEqual(c_consts, py_consts)

        c_exts_block = re.search(r"BINARY_EXTS\[\]\s*=\s*\{(.*?)\};", c_src, re.S).group(1)
        py_exts_block = re.search(r"BINARY_EXTS\s*=\s*\{(.*?)\}", py_src, re.S).group(1)
        c_exts = set(re.findall(r'"(\.[a-z0-9]+)"', c_exts_block))
        py_exts = set(re.findall(r'"(\.[a-z0-9]+)"', py_exts_block))
        self.assertEqual(c_exts, py_exts)

    def test_native_binary_freshness(self) -> None:
        if NATIVE_BIN.is_file():
            c_mtime = (SCRIPTS / "context_guard.c").stat().st_mtime
            bin_mtime = NATIVE_BIN.stat().st_mtime
            self.assertGreaterEqual(
                bin_mtime,
                c_mtime,
                msg="bin/context-guard is older than scripts/context_guard.c; run ./scripts/build-native.sh",
            )

    def test_version_and_manifest_ssot(self) -> None:
        plugin_meta = json.loads((ROOT / "plugin.json").read_text(encoding="utf-8"))
        pkg_meta = json.loads((ROOT / "package.json").read_text(encoding="utf-8"))
        self.assertEqual(plugin_meta["version"], pkg_meta["version"])
        self.assertTrue(plugin_meta.get("suggestedPrompts"), msg="plugin.json missing suggestedPrompts")

        cli_src = (SCRIPTS / "cli.js").read_text(encoding="utf-8")
        copy_block = re.search(r"const COPY_ITEMS\s*=\s*\[(.*?)\];", cli_src, re.S).group(1)
        copy_items = set(re.findall(r'"([^"]+)"', copy_block))
        for required in ("plugin.json", "hooks.json", "rules", "skills", "scripts"):
            self.assertIn(required, copy_items)

        pkg_files = set(pkg_meta.get("files") or [])
        for required in (
            "plugin.json",
            "hooks.json",
            "rules/",
            "skills/",
            "scripts/cli.js",
            "scripts/run-guard.sh",
            "scripts/build-native.sh",
            "scripts/context_guard.c",
            "scripts/context_guard.py",
            "scripts/control.py",
            "scripts/doctor.py",
            "scripts/audit_context_bloat.py",
            "scripts/bench.py",
            "scripts/smoke.sh",
        ):
            self.assertIn(required, pkg_files)

    def test_cli_help_covers_dispatch_and_readme_defaults(self) -> None:
        cli_src = (SCRIPTS / "cli.js").read_text(encoding="utf-8")
        help_text = re.search(r"function printHelp\(\)\s*\{(.*?)\n\}", cli_src, re.S).group(1)
        readme = (ROOT / "README.md").read_text(encoding="utf-8")

        for subcmd in ("install", "uninstall", "status", "pause", "resume", "doctor", "audit", "bench", "ledger", "--version", "--help"):
            self.assertIn(subcmd, help_text, msg=f"printHelp() missing subcmd {subcmd}")

        py_src = PY_GUARD.read_text(encoding="utf-8")
        expected_defaults = {
            "AGY_CONTEXT_GUARD_MAX_LINES": re.search(r'AGY_CONTEXT_GUARD_MAX_LINES",\s*"?(\d+)"?', py_src).group(1),
            "AGY_CONTEXT_GUARD_MAX_BYTES": re.search(r'AGY_CONTEXT_GUARD_MAX_BYTES",\s*"?(\d+)"?', py_src).group(1),
            "AGY_CONTEXT_GUARD_DEDUP_SEC": re.search(r'AGY_CONTEXT_GUARD_DEDUP_SEC",\s*"?(\d+)"?', py_src).group(1),
            "AGY_CONTEXT_GUARD_MODE": re.search(r'AGY_CONTEXT_GUARD_MODE",\s*"([a-z]+)"', py_src).group(1),
        }
        for env_name, val in expected_defaults.items():
            pattern = rf"\|\s*`{env_name}`\s*\|\s*`{val}`\s*\|"
            self.assertRegex(readme, pattern, msg=f"README default mismatch for {env_name}={val}")

    def test_prefix_budget_ratchet(self) -> None:
        rules_bytes = (ROOT / "rules" / "AGENTS.md").stat().st_size
        skill_bytes = (ROOT / "skills" / "agy-tune" / "SKILL.md").stat().st_size
        self.assertLessEqual(rules_bytes, 1800, msg=f"rules/AGENTS.md bloated to {rules_bytes}B (cap 1800B)")
        self.assertLessEqual(skill_bytes, 3600, msg=f"skills/agy-tune/SKILL.md bloated to {skill_bytes}B (cap 3600B)")


class ControlPlaneAndParityTests(unittest.TestCase):
    def _run_guard(self, cmd: list[str], payload: dict, env: dict[str, str]) -> dict:
        proc = subprocess.run(
            cmd, input=json.dumps(payload), capture_output=True, text=True, check=True, env=env
        )
        return json.loads(proc.stdout)

    def test_pause_resume_status_and_event_rotation_parity(self) -> None:
        run_py = ROOT / "skills" / "agy-tune" / "scripts" / "run.py"
        impls: list[tuple[str, list[str]]] = [("python", [sys.executable, str(PY_GUARD)])]
        if NATIVE_BIN.is_file():
            impls.append(("native", [str(NATIVE_BIN)]))

        for label, cmd in impls:
            with self.subTest(impl=label), tempfile.TemporaryDirectory() as tmp:
                tdir = Path(tmp)
                sdir = tdir / "state"
                big = tdir / "big.txt"
                big.write_text("".join(f"line {i}\n" for i in range(1, 320)), encoding="utf-8")
                small = tdir / "small.txt"
                small.write_text("hello\nworld\n", encoding="utf-8")

                env = os.environ.copy()
                env["AGY_CONTEXT_GUARD_DATA_DIR"] = str(sdir)
                env["ANTIGRAVITY_CONVERSATION_ID"] = "conv-antigravity-env"

                # 1. allow fast-path writes zero event logs
                res_allow = self._run_guard(
                    cmd, {"toolCall": {"name": "read_file", "args": {"Path": str(small)}}}, env
                )
                self.assertEqual(res_allow["decision"], "allow")
                self.assertFalse((sdir / "events.jsonl").exists())

                # 2. clamp records event and status reports it via self-locating run.py
                res_clamp = self._run_guard(
                    cmd, {"toolCall": {"name": "read_file", "args": {"Path": str(big)}}}, env
                )
                self.assertEqual(res_clamp.get("overwrite"), {"StartLine": 1, "EndLine": 200})

                st_proc = subprocess.run(
                    [sys.executable, str(run_py), "status", "--json"],
                    capture_output=True, text=True, check=True, env=env,
                )
                st_data = json.loads(st_proc.stdout)
                self.assertEqual(st_data["state"], "active")
                self.assertEqual(st_data["event_counts"]["clamp"], 1)

                # 3. duplicate read in same ANTIGRAVITY_CONVERSATION_ID is denied and logged
                res_dup = self._run_guard(
                    cmd, {"toolCall": {"name": "read_file", "args": {"Path": str(big)}}}, env
                )
                self.assertEqual(res_dup["decision"], "deny")
                self.assertIn("duplicate read", res_dup["reason"])

                # 4. pause bypasses guard instantly without writing new events
                subprocess.run([sys.executable, str(run_py), "pause"], capture_output=True, check=True, env=env)
                res_paused = self._run_guard(
                    cmd, {"toolCall": {"name": "read_file", "args": {"Path": str(big)}}}, env
                )
                self.assertEqual(res_paused, {"decision": "allow"})

                # 5. resume restores guard and >256KB events.jsonl rotates cleanly
                subprocess.run([sys.executable, str(run_py), "resume"], capture_output=True, check=True, env=env)
                (sdir / "events.jsonl").write_text("x" * 262200 + "\n", encoding="utf-8")
                res_after = self._run_guard(
                    cmd,
                    {"toolCall": {"name": "read_file", "args": {"Path": str(big), "StartLine": 5, "EndLine": 2}}},
                    env,
                )
                self.assertEqual(res_after["decision"], "deny")
                self.assertTrue((sdir / "events.previous.jsonl").is_file())
                self.assertLess((sdir / "events.jsonl").stat().st_size, 2048)

    def test_audit_trend_and_saved_tokens(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            ghome = Path(tmp)
            for idx, (day, ctx_tok) in enumerate((("2026-11-10", 100000), ("2026-11-20", 50000)), 1):
                log_dir = ghome / "antigravity-cli" / "brain" / f"sess-{idx}" / ".system_generated" / "logs"
                log_dir.mkdir(parents=True)
                lines = [
                    {
                        "type": "PLANNER_RESPONSE",
                        "created_at": f"{day}T10:00:00Z",
                        "input_tokens": ctx_tok,
                        "cache_read_tokens": 0,
                        "tool_calls": [{"name": "edit_file", "args": {"Path": "/tmp/a.py"}}],
                    },
                    {"type": "GENERIC", "created_at": f"{day}T10:00:01Z", "content": "ok"},
                ]
                (log_dir / "transcript.jsonl").write_text("\n".join(json.dumps(x) for x in lines) + "\n", encoding="utf-8")

            env = os.environ.copy()
            env["AGY_HOME"] = str(ghome)
            proc = subprocess.run(
                [sys.executable, str(SCRIPTS / "audit_context_bloat.py"), "--since", "2026-11-01", "--json"],
                capture_output=True, text=True, check=True, env=env,
            )
            summary = json.loads(proc.stdout)
            self.assertIsNotNone(summary["trend"])
            self.assertEqual(summary["trend"]["earlier_first_edit_median"], 100000)
            self.assertEqual(summary["trend"]["recent_first_edit_median"], 50000)
            self.assertEqual(summary["trend"]["delta_pct"], -50.0)
            self.assertIn("cache_hit_pct", summary)
            self.assertIn("est_billable_quota", summary)

    def test_long_context_image_guard_parity(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tdir = Path(tmp)
            img = tdir / "shot.png"
            img.write_bytes(b"\x89PNG\r\n\x1a\n" + b"0" * 128)
            short_tr = tdir / "short.jsonl"
            short_tr.write_bytes(b"{}\n" * 10)
            long_tr = tdir / "long.jsonl"
            long_tr.write_bytes(b"x" * (410 * 1024))

            impls: list[tuple[str, list[str]]] = [("python", [sys.executable, str(PY_GUARD)])]
            if NATIVE_BIN.is_file():
                impls.append(("native", [str(NATIVE_BIN)]))

            for label, cmd in impls:
                with self.subTest(impl=label):
                    env = os.environ.copy()
                    env["AGY_CONTEXT_GUARD_DATA_DIR"] = str(tdir / f"state-{label}")
                    res_short = self._run_guard(
                        cmd,
                        {"transcriptPath": str(short_tr), "toolCall": {"name": "read_file", "args": {"Path": str(img)}}},
                        env,
                    )
                    self.assertEqual(res_short["decision"], "allow")
                    res_long = self._run_guard(
                        cmd,
                        {"transcriptPath": str(long_tr), "toolCall": {"name": "read_file", "args": {"Path": str(img)}}},
                        env,
                    )
                    self.assertEqual(res_long["decision"], "deny")
                    self.assertIn("prompt-cache", res_long["reason"])

    def test_session_start_snapshot_and_fail_open(self) -> None:
        ss_script = SCRIPTS / "session_start.py"
        proc_ok = subprocess.run(
            [sys.executable, str(ss_script)],
            input=json.dumps({"cwd": str(ROOT)}),
            capture_output=True, text=True, check=True,
        )
        out_ok = json.loads(proc_ok.stdout)
        msg = out_ok["injectSteps"][0]["systemMessage"]["systemMessage"]
        self.assertIn("[agy-tune snapshot]", msg)
        self.assertLessEqual(len(msg.encode("utf-8")), 1200)

        proc_home = subprocess.run(
            [sys.executable, str(ss_script)],
            input=json.dumps({"cwd": str(Path.home())}),
            capture_output=True, text=True, check=True,
        )
        self.assertEqual(json.loads(proc_home.stdout), {})

    def test_ast_grep_hint_and_optional_inline_outline_parity(self) -> None:
        import shutil
        has_ast_grep = bool(
            shutil.which("ast-grep")
            or Path("/opt/homebrew/bin/ast-grep").is_file()
            or Path("/usr/local/bin/ast-grep").is_file()
        )
        impls: list[tuple[str, list[str]]] = [
            ("python", [sys.executable, str(PY_GUARD)]),
            ("router", [str(RUN_GUARD)]),
        ]
        if NATIVE_BIN.is_file():
            impls.append(("native", [str(NATIVE_BIN)]))

        with tempfile.TemporaryDirectory() as tmp:
            tdir = Path(tmp)
            code_f = tdir / "big_mod.py"
            code_f.write_text(
                "def alpha_target():\n    return 1\n"
                + "".join(f"# pad {i}\n" for i in range(1, 300))
                + "def omega_target():\n    return 2\n",
                encoding="utf-8",
            )
            txt_f = tdir / "big_notes.txt"
            txt_f.write_text("".join(f"note line {i}\n" for i in range(1, 320)), encoding="utf-8")

            for label, cmd in impls:
                with self.subTest(impl=label):
                    base_env = os.environ.copy()
                    base_env["AGY_CONTEXT_GUARD_DATA_DIR"] = str(tdir / f"state-{label}")
                    base_env["AGY_CONTEXT_GUARD_MODE"] = "deny"
                    base_env["AGY_CONTEXT_GUARD_OUTLINE"] = "0"

                    # Plan 1: source file gets ast-grep outline hint, no inline outline by default
                    res_code = self._run_guard(
                        cmd, {"toolCall": {"name": "read_file", "args": {"Path": str(code_f)}}}, base_env
                    )
                    self.assertEqual(res_code["decision"], "deny")
                    self.assertIn("ast-grep outline big_mod.py", res_code["reason"])
                    self.assertNotIn("\nOutline:\n", res_code["reason"])

                    # Plan 1: plain text file keeps rg -n hint only
                    res_txt = self._run_guard(
                        cmd, {"toolCall": {"name": "read_file", "args": {"Path": str(txt_f)}}}, base_env
                    )
                    self.assertEqual(res_txt["decision"], "deny")
                    self.assertNotIn("ast-grep outline", res_txt["reason"])

                    # Plan 2: opt-in AGY_CONTEXT_GUARD_OUTLINE=1 inlines symbol outline for source files only
                    opt_env = dict(base_env)
                    opt_env["AGY_CONTEXT_GUARD_OUTLINE"] = "1"
                    res_opt_txt = self._run_guard(
                        cmd, {"toolCall": {"name": "read_file", "args": {"Path": str(txt_f)}}}, opt_env
                    )
                    self.assertNotIn("\nOutline:\n", res_opt_txt["reason"])

                    res_opt_code = self._run_guard(
                        cmd, {"toolCall": {"name": "read_file", "args": {"Path": str(code_f)}}}, opt_env
                    )
                    self.assertEqual(res_opt_code["decision"], "deny")
                    if has_ast_grep:
                        self.assertIn("\nOutline:\n", res_opt_code["reason"])
                        self.assertIn("omega_target", res_opt_code["reason"])


class FloorsLedgerAndBenchTests(unittest.TestCase):
    def test_doctor_floors_and_practical_floor_flag(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            ghome = root / ".gemini"
            ahome = root / ".agents"
            ws = root / "ws"
            (ghome / "config").mkdir(parents=True)
            (ahome / "skills").mkdir(parents=True)
            ws.mkdir()

            env = os.environ.copy()
            env["AGY_HOME"] = str(ghome)
            env["AGY_AGENTS_HOME"] = str(ahome)
            env["HOME"] = str(root)

            # Clean environment: within practical floors
            proc_clean = subprocess.run(
                [sys.executable, str(SCRIPTS / "doctor.py"), "--workspace", str(ws), "--json"],
                capture_output=True, text=True, check=True, env=env,
            )
            clean_rep = json.loads(proc_clean.stdout)
            self.assertIn("floors", clean_rep)
            self.assertEqual(clean_rep["floors"]["total_prefix_tokens"]["reclaimable"], 0)
            self.assertEqual(clean_rep["floors"]["mcp_zombies"]["current"], 0)
            self.assertTrue(clean_rep["floors"]["at_practical_floor"])

            # Bloated environment: fake-disabled MCP + oversized rules -> at_practical_floor becomes False
            (ghome / "config" / "mcp_config.json").write_text(
                json.dumps({"mcpServers": {"zombie": {"command": "python3", "disabled": True}}}),
                encoding="utf-8",
            )
            (ws / "AGENTS.md").write_text("rule detail line\n" * 1000, encoding="utf-8")
            proc_bloat = subprocess.run(
                [sys.executable, str(SCRIPTS / "doctor.py"), "--workspace", str(ws), "--json"],
                capture_output=True, text=True, check=True, env=env,
            )
            bloat_rep = json.loads(proc_bloat.stdout)
            self.assertGreater(bloat_rep["floors"]["total_prefix_tokens"]["reclaimable"], 0)
            self.assertEqual(bloat_rep["floors"]["mcp_zombies"]["current"], 1)
            self.assertFalse(bloat_rep["floors"]["at_practical_floor"])

    def test_ledger_add_show_plateau_and_validation(self) -> None:
        run_py = ROOT / "skills" / "agy-tune" / "scripts" / "run.py"
        with tempfile.TemporaryDirectory() as td:
            ledger_file = Path(td) / "tuning-ledger.jsonl"
            env = os.environ.copy()
            env["AGY_TUNE_LEDGER_FILE"] = str(ledger_file)

            # Invalid metric format must fail fast with exit code 2
            bad = subprocess.run(
                [sys.executable, str(run_py), "ledger", "add", "--lever", "x", "--verdict", "keep", "--reason", "r", "--metric", "bad_no_eq"],
                capture_output=True, text=True, env=env,
            )
            self.assertEqual(bad.returncode, 2)

            # Baseline + 3 consecutive rejects -> plateau triggered
            entries = [
                ("init", "baseline", "initial snapshot", []),
                ("lever-1", "reject", "noise", ["--delta-tokens", "10"]),
                ("lever-2", "reject", "gate failed", ["--delta-ms", "1.5"]),
                ("lever-3", "reject", "no gain", ["--metric", "gain_pct=0.4"]),
            ]
            for lever, verdict, reason, extra in entries:
                subprocess.run(
                    [sys.executable, str(run_py), "ledger", "add", "--lever", lever, "--verdict", verdict, "--reason", reason, *extra],
                    capture_output=True, text=True, check=True, env=env,
                )

            show1 = subprocess.run(
                [sys.executable, str(run_py), "ledger", "show", "--json"],
                capture_output=True, text=True, check=True, env=env,
            )
            data1 = json.loads(show1.stdout)
            self.assertTrue(data1["summary"]["plateau"])
            self.assertEqual(data1["summary"]["consecutive_rejects"], 3)
            self.assertEqual(data1["summary"]["rejected"], 3)

            # Adding a keep resets consecutive_rejects and clears plateau
            subprocess.run(
                [sys.executable, str(run_py), "ledger", "add", "--lever", "lever-4", "--verdict", "keep", "--delta-tokens", "-500", "--reason", "clean win"],
                capture_output=True, text=True, check=True, env=env,
            )
            show2 = subprocess.run(
                [sys.executable, str(run_py), "ledger", "show", "--json"],
                capture_output=True, text=True, check=True, env=env,
            )
            data2 = json.loads(show2.stdout)
            self.assertFalse(data2["summary"]["plateau"])
            self.assertEqual(data2["summary"]["consecutive_rejects"], 0)
            self.assertEqual(data2["summary"]["kept"], 1)

    def test_bench_evaluate_interleaved_rules_and_gates(self) -> None:
        sys.path.insert(0, str(SCRIPTS))
        import bench

        # 1. Beats both neighboring controls by >3% with passing gates -> keep
        win = bench.evaluate_interleaved(100.0, 80.0, 96.0, min_gain_pct=3.0, gates_ok=True)
        self.assertEqual(win["verdict"], "keep")
        self.assertTrue(win["beats_both_controls"])

        # 2. Only beats one neighbor (environmental drift) -> reject
        drift = bench.evaluate_interleaved(100.0, 92.0, 90.0, min_gain_pct=3.0, gates_ok=True)
        self.assertEqual(drift["verdict"], "reject")
        self.assertFalse(drift["beats_both_controls"])

        # 3. Within noise threshold (<3% gain) -> reject
        noise = bench.evaluate_interleaved(100.0, 98.5, 100.0, min_gain_pct=3.0, gates_ok=True)
        self.assertEqual(noise["verdict"], "reject")

        # 4. Faster but broke correctness gate -> reject
        broken = bench.evaluate_interleaved(100.0, 40.0, 100.0, min_gain_pct=3.0, gates_ok=False, gate_failures=["large_clamp mismatch"])
        self.assertEqual(broken["verdict"], "reject")
        self.assertIn("Correctness gate failed", broken["reason"])

        # 5. Primary faster but secondary regressed >3% -> reject
        regress = bench.evaluate_interleaved(
            100.0, 80.0, 100.0, min_gain_pct=3.0, gates_ok=True, max_regress_pct=3.0,
            secondary_regressions={"turns_median": 25.0},
        )
        self.assertEqual(regress["verdict"], "reject")
        self.assertIn("turns_median", regress["secondary_regressions"])

        # 6. Gain does not exceed high control drift -> reject
        noisy_ctl = bench.evaluate_interleaved(120.0, 96.0, 100.0, min_gain_pct=3.0, gates_ok=True)
        self.assertEqual(noisy_ctl["verdict"], "reject")
        self.assertIn("control drift", noisy_ctl["reason"])

    def test_bench_guard_e2e_and_broken_gate_rejection(self) -> None:
        run_py = ROOT / "skills" / "agy-tune" / "scripts" / "run.py"
        with tempfile.TemporaryDirectory() as td:
            tdir = Path(td)
            ledger_file = tdir / "ledger.jsonl"
            env = os.environ.copy()
            env["AGY_TUNE_LEDGER_FILE"] = str(ledger_file)

            # Real interleaved Python vs Native C guard benchmark
            if NATIVE_BIN.is_file() and os.access(NATIVE_BIN, os.X_OK):
                proc = subprocess.run(
                    [sys.executable, str(run_py), "bench", "guard", "--samples", "2", "--json"],
                    capture_output=True, text=True, check=True, env=env,
                )
                rep = json.loads(proc.stdout)
                self.assertEqual(rep["mode"], "guard")
                self.assertTrue(rep["evaluation"]["gates_ok"])
                self.assertEqual(rep["evaluation"]["verdict"], "keep")
                self.assertTrue(ledger_file.is_file())
                entries = [json.loads(line) for line in ledger_file.read_text(encoding="utf-8").splitlines() if line.strip()]
                self.assertEqual(len(entries), 1)
                self.assertEqual(entries[0]["source"], "bench:guard")

            # Broken candidate that always returns {"decision":"allow"} must be rejected by gate even if faster
            fake_fast = tdir / "fake_fast.py"
            fake_fast.write_text('import sys; sys.stdin.read(); print(\'{"decision":"allow"}\')\n', encoding="utf-8")
            proc_bad = subprocess.run(
                [
                    sys.executable, str(run_py), "bench", "guard",
                    "--samples", "1",
                    "--candidate-cmd", f"{sys.executable} {fake_fast}",
                    "--no-ledger", "--json",
                ],
                capture_output=True, text=True, check=True, env=env,
            )
            rep_bad = json.loads(proc_bad.stdout)
            self.assertFalse(rep_bad["evaluation"]["gates_ok"])
            self.assertEqual(rep_bad["evaluation"]["verdict"], "reject")

            # Crashing / invalid-JSON candidate must also be rejected cleanly instead of raising traceback
            crash_cand = tdir / "crash_cand.py"
            crash_cand.write_text("import sys; sys.exit(2)\n", encoding="utf-8")
            proc_crash = subprocess.run(
                [
                    sys.executable, str(run_py), "bench", "guard",
                    "--samples", "1",
                    "--candidate-cmd", f"{sys.executable} {crash_cand}",
                    "--no-ledger", "--json",
                ],
                capture_output=True, text=True, check=True, env=env,
            )
            rep_crash = json.loads(proc_crash.stdout)
            self.assertFalse(rep_crash["evaluation"]["gates_ok"])
            self.assertEqual(rep_crash["evaluation"]["verdict"], "reject")


class HardeningAndContractRegressionTests(unittest.TestCase):
    def test_endline_only_and_byte_offset_pagination_parity(self) -> None:
        targets = [("python", [sys.executable, str(PY_GUARD)])]
        if NATIVE_BIN.is_file() and os.access(NATIVE_BIN, os.X_OK):
            targets.append(("c-binary", [str(NATIVE_BIN)]))

        with tempfile.TemporaryDirectory() as td:
            tdir = Path(td)
            big = tdir / "big.py"
            big.write_text("\n".join(f"line {i}" for i in range(1, 401)) + "\n", encoding="utf-8")
            minified = tdir / "huge.min.json"
            minified.write_text('{"blob":"' + ("x" * 50000) + '"}', encoding="utf-8")

            for label, cmd in targets:
                with self.subTest(impl=label):
                    sdir = tdir / f"state-{label}"
                    env = {"AGY_CONTEXT_GUARD_DATA_DIR": str(sdir), "AGY_CONTEXT_GUARD_DEDUP_SEC": "60"}
                    # EndLine-only <= 250 must be allowed as 1..50 without clamping to 1..200
                    res_end = call_hook(
                        cmd,
                        json.dumps({"conversationId": "s1", "toolCall": {"name": "read_file", "args": {"Path": str(big), "EndLine": 50}}}),
                        env_extra=env,
                    )
                    self.assertEqual(res_end.get("decision"), "allow", msg=f"{label}: {res_end}")
                    self.assertIsNone(res_end.get("overwrite"), msg=f"{label}: EndLine=50 should not expand to 1-200")

                    # Invalid EndLine-only (0) must be denied
                    res_bad_end = call_hook(
                        cmd,
                        json.dumps({"conversationId": "s1", "toolCall": {"name": "read_file", "args": {"Path": str(big), "EndLine": 0}}}),
                        env_extra=env,
                    )
                    self.assertEqual(res_bad_end.get("decision"), "deny", msg=f"{label}: {res_bad_end}")

                    # ByteOffset > 0 pagination on huge file must be allowed and deduplicated per offset
                    p_bo1 = json.dumps({"conversationId": "s1", "toolCall": {"name": "read_file", "args": {"Path": str(minified), "StartLine": 1, "EndLine": 1, "ByteOffset": 32768}}})
                    p_bo2 = json.dumps({"conversationId": "s1", "toolCall": {"name": "read_file", "args": {"Path": str(minified), "StartLine": 1, "EndLine": 1, "ByteOffset": 65536}}})
                    self.assertEqual(call_hook(cmd, p_bo1, env_extra=env).get("decision"), "allow")
                    self.assertEqual(call_hook(cmd, p_bo2, env_extra=env).get("decision"), "allow")
                    self.assertEqual(call_hook(cmd, p_bo1, env_extra=env).get("decision"), "deny")

    def test_invalid_env_vars_fail_open(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            small = Path(td) / "a.py"
            small.write_text("x = 1\n", encoding="utf-8")
            payload = json.dumps({"toolCall": {"name": "read_file", "args": {"Path": str(small)}}})
            bad_env = {
                "AGY_CONTEXT_GUARD_DATA_DIR": td,
                "AGY_CONTEXT_GUARD_MAX_LINES": "not-a-number",
                "AGY_CONTEXT_GUARD_MAX_BYTES": "",
                "AGY_CONTEXT_GUARD_DEDUP_SEC": "abc",
                "AGY_CONTEXT_GUARD_IMAGE_KB": "xyz",
            }
            res = call_hook([sys.executable, str(PY_GUARD)], payload, env_extra=bad_env)
            self.assertEqual(res.get("decision"), "allow")

            ctrl = subprocess.run(
                [sys.executable, str(SCRIPTS / "control.py"), "status", "--json"],
                capture_output=True, text=True, check=True, env={**os.environ, **bad_env},
            )
            data = json.loads(ctrl.stdout)
            self.assertEqual(data["config"]["max_lines"], 250)
            self.assertEqual(data["config"]["max_bytes"], 32768)

    def test_control_state_dir_discovers_installed_plugin_data_and_skips_corrupt_ledger(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            ghome = Path(td) / ".gemini"
            pdata = ghome / "antigravity-cli" / "plugin_data" / "agy-tune"
            pdata.mkdir(parents=True)
            (pdata / "events.jsonl").write_text('{"ts":1,"action":"clamp","file":"real.py","start":1,"end":200,"reason":"ok"}\n', encoding="utf-8")
            (pdata / "tuning-ledger.jsonl").write_text(
                'not-valid-json\n{"ts":1,"iso":"2026-12-04T00:00:00+0800","lever":"a","verdict":"keep","reason":"ok"}\n',
                encoding="utf-8",
            )
            env = os.environ.copy()
            env.pop("AGY_CONTEXT_GUARD_DATA_DIR", None)
            env.pop("PLUGIN_DATA", None)
            env.pop("AGY_TUNE_LEDGER_FILE", None)
            env["AGY_HOME"] = str(ghome)

            st = subprocess.run(
                [sys.executable, str(SCRIPTS / "control.py"), "status", "--json"],
                capture_output=True, text=True, check=True, env=env,
            )
            st_data = json.loads(st.stdout)
            self.assertEqual(Path(st_data["state_dir"]).resolve(), pdata.resolve())
            self.assertEqual(st_data["event_counts"]["clamp"], 1)

            lg = subprocess.run(
                [sys.executable, str(SCRIPTS / "control.py"), "ledger", "show", "--json"],
                capture_output=True, text=True, check=True, env=env,
            )
            lg_data = json.loads(lg.stdout)
            self.assertEqual(len(lg_data["entries"]), 1)
            self.assertEqual(lg_data["entries"][0]["lever"], "a")

    def test_session_start_workspace_paths_and_git_head_no_subprocess_for_branch(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            ws = Path(td) / "demo-proj"
            ws.mkdir()
            (ws / ".git").mkdir()
            (ws / ".git" / "HEAD").write_text("ref: refs/heads/feat/fast-start\n", encoding="utf-8")
            (ws / "package.json").write_text('{"scripts":{"build":"vite"}}\n', encoding="utf-8")
            for i in range(40):
                (ws / f"dir_{i:02d}_long_name_padding").mkdir()

            proc = subprocess.run(
                [sys.executable, str(SCRIPTS / "session_start.py")],
                input=json.dumps({"workspacePaths": [str(ws)]}).encode("utf-8"),
                capture_output=True, check=True,
            )
            data = json.loads(proc.stdout.decode("utf-8"))
            msg = data["injectSteps"][0]["systemMessage"]["systemMessage"]
            self.assertIn("project=demo-proj", msg)
            self.assertIn("git: feat/fast-start", msg)
            self.assertIn("manifests: npm: build", msg)
            self.assertLess(msg.index("manifests:"), msg.index("tree:"))

    def test_doctor_floor_does_not_cross_offset_bloated_rules(self) -> None:
        sys.path.insert(0, str(SCRIPTS))
        import doctor
        floors = doctor.compute_floors({"rules_tokens_est": 1800, "skills_tokens_est": 0}, [], [])
        self.assertFalse(floors["at_practical_floor"])
        self.assertEqual(floors["rules_tokens"]["reclaimable"], 1400)

    def test_audit_skips_corrupted_jsonl_lines_without_dropping_session(self) -> None:
        sys.path.insert(0, str(SCRIPTS))
        import audit_context_bloat as acb
        with tempfile.TemporaryDirectory() as td:
            fp = Path(td) / "transcript.jsonl"
            fp.write_text(
                '{"type":"PLANNER_RESPONSE","created_at":"2026-12-03T10:00:00Z","input_tokens":1000,"cache_read_tokens":2000,"output_tokens":100,"tool_calls":[]}\n'
                '{corrupted truncated line\n'
                '{"type":"PLANNER_RESPONSE","created_at":"2026-12-03T10:00:10Z","input_tokens":1200,"cache_read_tokens":2200,"output_tokens":150,"tool_calls":[]}\n',
                encoding="utf-8",
            )
            res = acb.analyze_transcript(str(fp), since="2026-12-01")
            self.assertIsNotNone(res)
            self.assertEqual(res["turns"], 2)
            self.assertEqual(res["input_tokens"], 2200)


if __name__ == "__main__":
    unittest.main()
