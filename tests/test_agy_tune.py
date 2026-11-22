"""End-to-end tests for agy-tune: C/Python context-guard parity, router, doctor, and bloat audit."""

from __future__ import annotations

import json
import os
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
    env.pop("AGY_CONTEXT_GUARD_MAX_LINES", None)
    env.pop("AGY_CONTEXT_GUARD_MAX_BYTES", None)
    if env_extra:
        env.update(env_extra)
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

    def assertAllImpls(self, payload: dict | str, expected: str, env_extra: dict[str, str] | None = None) -> None:
        raw = payload if isinstance(payload, str) else json.dumps(payload, ensure_ascii=False)
        for label, cmd in self.targets:
            with self.subTest(impl=label):
                res = call_hook(cmd, raw, env_extra=env_extra)
                self.assertEqual(res.get("decision"), expected, msg=f"{label}: {res}")

    def test_small_and_large_unbounded(self) -> None:
        self.assertAllImpls({"toolCall": {"name": "read_file", "args": {"Path": str(self.small)}}}, "allow")
        self.assertAllImpls({"toolCall": {"name": "read_file", "args": {"Path": str(self.large)}}}, "deny")

    def test_span_and_invalid_ranges(self) -> None:
        self.assertAllImpls({"toolCall": {"name": "read_file", "args": {"Path": str(self.large), "StartLine": 1, "EndLine": 200}}}, "allow")
        self.assertAllImpls({"toolCall": {"name": "read_file", "args": {"Path": str(self.large), "StartLine": 1, "EndLine": 400}}}, "deny")
        self.assertAllImpls({"toolCall": {"name": "read_file", "args": {"Path": str(self.small), "StartLine": 50, "EndLine": 10}}}, "deny")
        self.assertAllImpls({"toolCall": {"name": "read_file", "args": {"Path": str(self.small), "StartLine": 0, "EndLine": 10}}}, "deny")

    def test_minified_and_binary(self) -> None:
        self.assertAllImpls({"toolCall": {"name": "read_file", "args": {"Path": str(self.minified)}}}, "deny")
        self.assertAllImpls({"toolCall": {"name": "read_file", "args": {"Path": str(self.image)}}}, "allow")

    def test_cjk_env_and_fail_open(self) -> None:
        self.assertAllImpls({"toolCall": {"name": "read_file", "args": {"Path": str(self.cjk)}}}, "deny")
        self.assertAllImpls({"toolCall": {"name": "read_file", "args": {"Path": str(self.cjk), "StartLine": 1, "EndLine": 100}}}, "allow")
        self.assertAllImpls({"toolCall": {"name": "read_file", "args": {"Path": str(self.small)}}}, "deny", env_extra={"AGY_CONTEXT_GUARD_MAX_LINES": "50"})
        self.assertAllImpls("", "allow")
        self.assertAllImpls("{broken json", "allow")


class DoctorAndAuditTests(unittest.TestCase):
    def test_doctor_detects_fake_disabled_mcp_and_dups(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            ghome = root / ".gemini"
            ws = root / "workspace"
            (ghome / "config").mkdir(parents=True)
            (ghome / "skills" / "demo").mkdir(parents=True)
            (ghome / "config" / "skills" / "demo").mkdir(parents=True)
            (ghome / "antigravity-cli" / "crashes").mkdir(parents=True)

            (ghome / "config" / "mcp_config.json").write_text(
                json.dumps({"mcpServers": {"idle-mcp": {"command": "python3", "disabled": True}}}),
                encoding="utf-8",
            )
            (ghome / "config" / "hooks.json").write_text(
                '{"x":{"PreToolUse":[{"hooks":[{"command":"if false; then true; else printf \'{\\"decision\\":\\"ask\\"}\'; fi"}]}]}}',
                encoding="utf-8",
            )
            skill_md = "---\nname: demo\ndescription: demo skill\n---\nbody\n"
            (ghome / "skills" / "demo" / "SKILL.md").write_text(skill_md, encoding="utf-8")
            (ghome / "config" / "skills" / "demo" / "SKILL.md").write_text(skill_md, encoding="utf-8")
            for i in range(6):
                (ghome / "antigravity-cli" / "crashes" / f"crash_{i}.log").write_bytes(b"")

            env = os.environ.copy()
            env["AGY_HOME"] = str(ghome)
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
                    "input_tokens": 20000,
                    "cache_read_tokens": 60000,
                    "tool_calls": [
                        {"name": "read_file", "args": {"Path": "/tmp/x.py", "StartLine": 1, "EndLine": 400}},
                        {"name": "edit_file", "args": {"Path": "/tmp/x.py"}},
                    ],
                },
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
            self.assertEqual(summary["first_edit_ctx_median"], 80000)
            self.assertEqual(summary["oversized_gt250_slices"], 1)
            self.assertEqual(summary["work_efficiently_reminders"], 1)


if __name__ == "__main__":
    unittest.main()
