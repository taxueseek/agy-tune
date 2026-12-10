"""End-to-end tests for agy-tune: C/Python parity, clamp/deny/dedup, session-start, control, doctor, audit, bench."""
from __future__ import annotations
import json, os, subprocess, sys, tempfile, unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SCRIPTS = ROOT / "scripts"
PY_GUARD = SCRIPTS / "context_guard.py"
RUN_GUARD = SCRIPTS / "run-guard.sh"
NATIVE_BIN = ROOT / "bin" / "context-guard"

def call_hook(cmd: list[str], payload: str, env_extra: dict[str, str] | None = None) -> dict:
    env = os.environ.copy()
    for k in ("AGY_CONTEXT_GUARD_MAX_LINES", "AGY_CONTEXT_GUARD_MAX_BYTES", "AGY_CONTEXT_GUARD_MODE", "AGY_CONTEXT_GUARD_DEDUP_SEC"):
        env.pop(k, None)
    if env_extra: env.update(env_extra)
    p = subprocess.run(cmd, input=payload.encode("utf-8"), capture_output=True, check=True, env=env)
    return json.loads(p.stdout.decode("utf-8"))

class ContextGuardTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.targets = [("python", [sys.executable, str(PY_GUARD)]), ("router", [str(RUN_GUARD)])]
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

    def assertAllImpls(self, payload: dict | str, expected: str, env_extra: dict[str, str] | None = None, expect_overwrite: bool = False) -> None:
        raw = payload if isinstance(payload, str) else json.dumps(payload, ensure_ascii=False)
        for label, cmd in self.targets:
            with self.subTest(impl=label), tempfile.TemporaryDirectory() as sdir:
                env = {"AGY_CONTEXT_GUARD_DATA_DIR": sdir, **(env_extra or {})}
                res = call_hook(cmd, raw, env_extra=env)
                self.assertEqual(res.get("decision"), expected, msg=f"{label}: {res}")
                if expect_overwrite:
                    self.assertIn("overwrite", res, msg=f"{label}: {res}")

    def test_clamp_and_deny_modes(self) -> None:
        self.assertAllImpls({"toolCall": {"name": "read_file", "args": {"Path": str(self.small)}}}, "allow")
        self.assertAllImpls({"toolCall": {"name": "read_file", "args": {"Path": str(self.large)}}}, "allow", expect_overwrite=True)
        self.assertAllImpls({"toolCall": {"name": "read_file", "args": {"Path": str(self.large)}}}, "deny", env_extra={"AGY_CONTEXT_GUARD_MODE": "deny"})

    def test_span_and_invalid_ranges(self) -> None:
        self.assertAllImpls({"toolCall": {"name": "read_file", "args": {"Path": str(self.large), "StartLine": 1, "EndLine": 200}}}, "allow")
        self.assertAllImpls({"toolCall": {"name": "read_file", "args": {"Path": str(self.large), "StartLine": 1, "EndLine": 400}}}, "allow", expect_overwrite=True)
        self.assertAllImpls({"toolCall": {"name": "read_file", "args": {"Path": str(self.large), "StartLine": 1, "EndLine": 400}}}, "deny", env_extra={"AGY_CONTEXT_GUARD_MODE": "deny"})
        self.assertAllImpls({"toolCall": {"name": "read_file", "args": {"Path": str(self.small), "StartLine": 50, "EndLine": 10}}}, "deny")
        self.assertAllImpls({"toolCall": {"name": "read_file", "args": {"Path": str(self.small), "StartLine": 0, "EndLine": 10}}}, "deny")

    def test_minified_binary_and_dedup(self) -> None:
        self.assertAllImpls({"toolCall": {"name": "read_file", "args": {"Path": str(self.minified)}}}, "deny")
        self.assertAllImpls({"toolCall": {"name": "read_file", "args": {"Path": str(self.image)}}}, "allow")
        for label, cmd in self.targets:
            with self.subTest(dedup=label), tempfile.TemporaryDirectory() as sdir:
                p = json.dumps({"conversationId": "s1", "toolCall": {"name": "read_file", "args": {"Path": str(self.small), "StartLine": 1, "EndLine": 50}}})
                self.assertEqual(call_hook(cmd, p, {"AGY_CONTEXT_GUARD_DATA_DIR": sdir})["decision"], "allow")
                r2 = call_hook(cmd, p, {"AGY_CONTEXT_GUARD_DATA_DIR": sdir})
                self.assertEqual(r2["decision"], "deny")
                self.assertIn("duplicate read", r2["reason"])

    def test_cjk_env_and_fail_open(self) -> None:
        self.assertAllImpls({"toolCall": {"name": "read_file", "args": {"Path": str(self.cjk)}}}, "deny", env_extra={"AGY_CONTEXT_GUARD_MODE": "deny"})
        self.assertAllImpls({"toolCall": {"name": "read_file", "args": {"Path": str(self.cjk), "StartLine": 1, "EndLine": 100}}}, "allow")
        self.assertAllImpls({"toolCall": {"name": "read_file", "args": {"Path": str(self.small)}}}, "deny", env_extra={"AGY_CONTEXT_GUARD_MAX_LINES": "50", "AGY_CONTEXT_GUARD_MODE": "deny"})
        self.assertAllImpls("", "allow")
        self.assertAllImpls("{broken json", "allow")

class FullPipelineTests(unittest.TestCase):
    def test_session_start_native_and_python(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            ws = Path(td) / "demo_proj"
            ws.mkdir()
            (ws / "package.json").write_text('{"scripts":{"test":"echo ok"}}', encoding="utf-8")
            (ws / "Makefile").write_text("all:\n", encoding="utf-8")
            payload = json.dumps({"workspacePaths": [str(ws)]})
            for cmd in ([str(NATIVE_BIN), "session-start"], [sys.executable, str(SCRIPTS / "session_start.py")]):
                out = call_hook(cmd, payload)
                msg = out["systemMessage"]
                self.assertIn("[agy-tune snapshot] project=demo_proj", msg)
                self.assertIn("manifests: npm: test | Makefile", msg)

    def test_doctor_detects_issues(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td); ghome = root / ".gemini"; ws = root / "workspace"
            (ghome / "config").mkdir(parents=True); (ghome / "skills/demo").mkdir(parents=True)
            (ghome / "config/skills/demo").mkdir(parents=True); (ghome / "antigravity-cli/crashes").mkdir(parents=True)
            (ghome / "antigravity-cli/log").mkdir(parents=True)
            (ghome / "config/plugins/off-plug/skills/hidden").mkdir(parents=True)
            (ghome / "config/plugins/off-plug/skills/hidden/SKILL.md").write_text("---\nname: hidden\ndescription: disabled plugin skill\n---\n")
            (ghome / "config/config.json").write_text(json.dumps({
                "plugins": {"off-plug": {"enabled": False}},
                "sidecars": {"off-plug/zombie": {"schemaVersion": 1}},
            }))
            (ghome / "config/mcp_config.json").write_text(json.dumps({"mcpServers": {"idle": {"command": "python3", "disabled": True}}}))
            (ghome / "config/hooks.json").write_text('{"x":{"PreToolUse":[{"hooks":[{"command":"if false; then true; else printf \'{\\"decision\\":\\"ask\\"}\'; fi"}]}],"PostToolUse":[{"matcher":"*","hooks":[{"command":"printf \'{}\'"}]}]}}')
            sm = "---\nname: demo\ndescription: demo skill\n---\nbody\n"
            (ghome / "skills/demo/SKILL.md").write_text(sm); (ghome / "config/skills/demo/SKILL.md").write_text(sm)
            for i in range(6): (ghome / "antigravity-cli/crashes" / f"c_{i}.log").write_bytes(b"")
            for i in range(35): (ghome / "antigravity-cli/log" / f"cli-{i:03d}.log").write_text("x\n")
            p = subprocess.run([sys.executable, str(SCRIPTS / "doctor.py"), "--workspace", str(ws), "--json"],
                               capture_output=True, text=True, check=True, env={**os.environ, "AGY_HOME": str(ghome), "AGY_AGENTS_HOME": str(root / ".agents")})
            doc = json.loads(p.stdout)
            cats = {f["category"] for f in doc["findings"]}
            self.assertTrue({"mcp", "skills", "hooks", "state"}.issubset(cats))
            # Disabled plugin skill must not be counted
            self.assertEqual(doc["prefix"]["unique_skills"], 1)
            self.assertEqual(doc["state"]["orphaned_sidecars"], ["off-plug/zombie"])
            self.assertTrue(any("PostToolUse" in f["message"] for f in doc["findings"]))
            # Safe clean removes 0-byte crashes and keeps latest 30 logs
            cp = subprocess.run([sys.executable, str(SCRIPTS / "doctor.py"), "--clean-safe", "--json"],
                                capture_output=True, text=True, check=True, env={**os.environ, "AGY_HOME": str(ghome)})
            cres = json.loads(cp.stdout)
            self.assertEqual(cres["removed_empty_crashes"], 6)
            self.assertEqual(cres["removed_old_logs"], 5)

    def test_doctor_unhobble_prompt_audit(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            ghome, ws = root / ".gemini", root / "ws"
            ghome.mkdir(parents=True); ws.mkdir(parents=True)
            # Rule with real anti-patterns outside code fences + noise inside code fences
            bad_rule = (
                "# Bad Harness Rules\n"
                "IMPORTANT: You MUST ALWAYS NEVER CRITICAL MANDATORY follow this.\n"
                "Please double-check your work and re-read after every edit.\n"
                "Use <brainstorm> tags and think step-by-step.\n"
                "Always delegate fact-finding to a sub-agent.\n"
                "```markdown\n"
                "IMPORTANT MUST CRITICAL double-check your work <brainstorm> always delegate to sub-agent\n"
                "```\n"
            )
            (ws / "AGENTS.md").write_text(bad_rule, encoding="utf-8")
            p = subprocess.run([sys.executable, str(SCRIPTS / "doctor.py"), "--workspace", str(ws), "--json"],
                               capture_output=True, text=True, check=True, env={**os.environ, "AGY_HOME": str(ghome), "AGY_AGENTS_HOME": str(root / ".agents")})
            doc = json.loads(p.stdout)
            u = doc["unhobble"]
            t = u["totals"]
            self.assertGreaterEqual(t["boosters"], 6)
            self.assertEqual(t["verification_rituals"], 2)  # fenced code block ignored
            self.assertEqual(t["reasoning_scaffolds"], 2)   # fenced code block ignored
            self.assertEqual(t["mandatory_delegation"], 1)  # fenced code block ignored
            prompt_msgs = [f["message"] for f in doc["findings"] if f["category"] == "prompt"]
            self.assertTrue(any("boosters" in m for m in prompt_msgs))
            self.assertTrue(any("verification ritual" in m for m in prompt_msgs))
            self.assertTrue(any("reasoning scaffold" in m for m in prompt_msgs))
            self.assertTrue(any("mandates sub-agent" in m for m in prompt_msgs))
            # Clean rule + anti-patterns ONLY inside fenced code block must NOT be flagged
            clean_ws = root / "clean_ws"
            clean_ws.mkdir()
            (clean_ws / "AGENTS.md").write_text(
                "# Clean Rules\nState the goal and completion criteria.\n"
                "```text\nIMPORTANT MUST CRITICAL double-check your work <brainstorm>\n```\n",
                encoding="utf-8",
            )
            p2 = subprocess.run([sys.executable, str(SCRIPTS / "doctor.py"), "--workspace", str(clean_ws), "--json"],
                                capture_output=True, text=True, check=True, env={**os.environ, "AGY_HOME": str(ghome), "AGY_AGENTS_HOME": str(root / ".agents")})
            doc2 = json.loads(p2.stdout)
            flagged_paths = [x["path"] for x in doc2["unhobble"]["flagged_files"]]
            self.assertNotIn(str(clean_ws / "AGENTS.md"), flagged_paths)

    def test_audit_native_and_python_parity(self) -> None:
        from datetime import datetime, timedelta
        with tempfile.TemporaryDirectory() as td:
            ghome = Path(td) / ".gemini"
            ldir = ghome / "antigravity-cli/brain/abcd1234/.system_generated/logs"
            ldir.mkdir(parents=True)
            today_iso = datetime.now().strftime("%Y-%m-%d")
            lines = [
                {"type": "SYSTEM_MESSAGE", "created_at": f"{today_iso}T10:00:00Z", "content": "Reminder: work efficiently."},
                {"type": "PLANNER_RESPONSE", "created_at": f"{today_iso}T10:00:05Z", "input_tokens": 20000, "cache_read_tokens": 60000,
                 "tool_calls": [{"name": "read_file", "args": {"Path": "/tmp/x.py", "StartLine": 1, "EndLine": 400}}, {"name": "edit_file", "args": {"Path": "/tmp/x.py"}}]},
            ]
            (ldir / "transcript.jsonl").write_text("\n".join(json.dumps(x) for x in lines) + "\n")
            expected_7d = (datetime.now() - timedelta(days=7)).strftime("%Y-%m-%d")
            for env_extra in ({}, {"AGY_FORCE_PYTHON": "1"}):
                for since_arg, exp_since in (("2026-01-01", "2026-01-01"), ("7d", expected_7d), ("today", today_iso)):
                    p = subprocess.run([sys.executable, str(SCRIPTS / "audit_context_bloat.py"), "--since", since_arg, "--json"],
                                       capture_output=True, text=True, check=True, env={**os.environ, "AGY_HOME": str(ghome), **env_extra})
                    s = json.loads(p.stdout)
                    self.assertEqual(s["since"], exp_since)
                    self.assertEqual(s["coding_sessions"], 1)
                    self.assertEqual(s["first_edit_ctx_median"], 80000)
                    self.assertEqual(s["oversized_gt250_slices"], 1)
                    self.assertEqual(s["work_efficiently_reminders"], 1)

    def test_control_and_ledger(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            env = {**os.environ, "AGY_CONTEXT_GUARD_DATA_DIR": td}
            (Path(td) / "events.jsonl").write_text(
                json.dumps({"ts": 1700000000, "action": "clamp", "file": "demo.py", "start": 1, "end": 200, "reason": "test"}) + "\n",
                encoding="utf-8",
            )
            subprocess.run([sys.executable, str(SCRIPTS / "control.py"), "pause"], check=True, capture_output=True, env=env)
            st_c = json.loads(subprocess.run([sys.executable, str(SCRIPTS / "control.py"), "status", "--json"], check=True, capture_output=True, text=True, env=env).stdout)
            st_py = json.loads(subprocess.run([sys.executable, str(SCRIPTS / "control.py"), "status", "--json"], check=True, capture_output=True, text=True, env={**env, "AGY_FORCE_PYTHON": "1"}).stdout)
            self.assertTrue(st_c["paused"])
            self.assertTrue(st_py["paused"])
            self.assertEqual(set(st_c["config"].keys()), set(st_py["config"].keys()))
            self.assertNotIn("outline", st_c["config"])
            self.assertEqual(st_c["event_counts"], st_py["event_counts"])
            # --tail 0 must suppress recent_events on both native C and Python fallback
            st_c0 = json.loads(subprocess.run([sys.executable, str(SCRIPTS / "control.py"), "status", "--tail", "0", "--json"], check=True, capture_output=True, text=True, env=env).stdout)
            st_py0 = json.loads(subprocess.run([sys.executable, str(SCRIPTS / "control.py"), "status", "--tail", "0", "--json"], check=True, capture_output=True, text=True, env={**env, "AGY_FORCE_PYTHON": "1"}).stdout)
            self.assertEqual(st_c0["recent_events"], [])
            self.assertEqual(st_py0["recent_events"], [])
            # --agent parity
            ag_c = json.loads(subprocess.run([sys.executable, str(SCRIPTS / "control.py"), "status", "--agent"], check=True, capture_output=True, text=True, env=env).stdout)
            ag_py = json.loads(subprocess.run([sys.executable, str(SCRIPTS / "control.py"), "status", "--agent"], check=True, capture_output=True, text=True, env={**env, "AGY_FORCE_PYTHON": "1"}).stdout)
            self.assertEqual(ag_c["mode"], ag_py["mode"])
            self.assertEqual(ag_c["recent"], ag_py["recent"])
            subprocess.run([sys.executable, str(SCRIPTS / "control.py"), "resume"], check=True, capture_output=True, env=env)
            subprocess.run([sys.executable, str(SCRIPTS / "control.py"), "ledger", "add", "--lever", "test-l", "--verdict", "keep", "--reason", "faster", "--delta-ms", "-10"], check=True, capture_output=True, env=env)
            lg = json.loads(subprocess.run([sys.executable, str(SCRIPTS / "control.py"), "ledger", "show", "--json"], check=True, capture_output=True, text=True, env=env).stdout)
            self.assertEqual(lg["summary"]["kept"], 1)

class CmdGuardTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.targets = [("python", [sys.executable, str(SCRIPTS / "cmd_guard.py")])]
        if NATIVE_BIN.is_file() and os.access(NATIVE_BIN, os.X_OK):
            cls.targets.append(("c-binary", [str(NATIVE_BIN), "cmd-guard"]))

    def assertCmdAll(self, cmdline: str, expected: str, cwd: str = "/tmp/demo-ws", env_extra: dict[str, str] | None = None) -> None:
        payload = json.dumps({"cwd": cwd, "toolCall": {"name": "run_command", "args": {"CommandLine": cmdline}}})
        for label, cmd in self.targets:
            with self.subTest(impl=label, cmdline=cmdline), tempfile.TemporaryDirectory() as sdir:
                env = {"AGY_CONTEXT_GUARD_DATA_DIR": sdir, **(env_extra or {})}
                res = call_hook(cmd, payload, env_extra=env)
                self.assertEqual(res.get("decision"), expected, msg=f"{label} ({cmdline}): {res}")

    def test_rm_guardrails(self) -> None:
        self.assertCmdAll("rm -rf /", "deny")
        self.assertCmdAll("rm -rf ~", "deny")
        self.assertCmdAll("rm -rf /etc", "deny")
        self.assertCmdAll("rm --recursive --force $HOME", "deny")
        self.assertCmdAll("rm -rf /opt/outside-dir", "force_ask")
        self.assertCmdAll("rm -rf ../escape", "force_ask")
        self.assertCmdAll("rm -rf /tmp/demo-ws/build", "allow")
        self.assertCmdAll("rm -rf ./dist", "allow")
        self.assertCmdAll("rm file.txt", "allow")

    def test_secret_and_destructive_ops(self) -> None:
        self.assertCmdAll("cat .env", "deny")
        self.assertCmdAll("head -n 5 .env.production", "deny")
        self.assertCmdAll("cat ~/.ssh/id_ed25519", "deny")
        self.assertCmdAll("cat .env.example", "allow")
        self.assertCmdAll("cat ~/.ssh/id_ed25519.pub", "allow")
        self.assertCmdAll("git push --force origin feat", "force_ask")
        self.assertCmdAll("git push -f origin feat", "force_ask")
        self.assertCmdAll("git push origin main", "force_ask")
        self.assertCmdAll("git push origin HEAD:master", "force_ask")
        self.assertCmdAll("git push origin feat-main-fix", "allow")
        self.assertCmdAll("git reset --hard HEAD~1", "force_ask")
        self.assertCmdAll("git clean -fd", "force_ask")
        self.assertCmdAll("docker system prune -af", "force_ask")
        self.assertCmdAll("docker volume rm data_vol", "force_ask")
        self.assertCmdAll("psql -c 'DROP TABLE users;'", "force_ask")
        self.assertCmdAll("psql -c 'TRUNCATE TABLE logs;'", "force_ask")
        self.assertCmdAll("git status && pytest -q", "allow")
        # Multiline commands and per-segment secret scoping parity (C & Python)
        self.assertCmdAll("cd /tmp\nrm -rf /", "deny")
        self.assertCmdAll("echo hi\ncat .env", "deny")
        self.assertCmdAll("cat README.md && echo .env", "allow")

    def test_disable_pause_and_fail_open(self) -> None:
        self.assertCmdAll("rm -rf /", "allow", env_extra={"AGY_CMD_GUARD_DISABLE": "1"})
        self.assertCmdAll("rm -rf /", "allow", env_extra={"AGY_CMD_GUARD_DISABLE": "true"})
        for label, cmd in self.targets:
            with self.subTest(paused=label), tempfile.TemporaryDirectory() as sdir:
                (Path(sdir) / "paused").write_text("1\n", encoding="utf-8")
                payload = json.dumps({"toolCall": {"name": "run_command", "args": {"CommandLine": "cat .env"}}})
                self.assertEqual(call_hook(cmd, payload, {"AGY_CONTEXT_GUARD_DATA_DIR": sdir})["decision"], "allow")
                self.assertEqual(call_hook(cmd, "{broken", {"AGY_CONTEXT_GUARD_DATA_DIR": sdir})["decision"], "allow")

class AutoCompactTests(unittest.TestCase):
    def _make_store(self, root: Path, convs: list[dict]) -> Path:
        import sqlite3
        app_root = root / "antigravity-cli"
        app_root.mkdir(parents=True)
        db = app_root / "conversation_summaries.db"
        con = sqlite3.connect(db)
        con.execute("""
            CREATE TABLE conversation_summaries (
                conversation_id text PRIMARY KEY,
                title text, step_count integer, last_modified_time text,
                workspace_uris text, status text, parent_conversation_id text,
                nesting_depth integer, not_fully_idle integer, killed integer
            )
        """)
        for c in convs:
            con.execute(
                "INSERT INTO conversation_summaries VALUES (?,?,?,?,?,?,?,?,?,?)",
                (c["id"], c.get("title", "t"), c.get("steps", 10), c["mod"],
                 json.dumps([f"file://{root}"]), c.get("status", "CASCADE_RUN_STATUS_IDLE"),
                 c.get("parent", ""), c.get("depth", 0), c.get("not_idle", 0), c.get("killed", 0)),
            )
            ldir = app_root / "brain" / c["id"] / ".system_generated" / "logs"
            ldir.mkdir(parents=True)
            lines = [json.dumps({"type": "PLANNER_RESPONSE", "input_tokens": c["tokens"], "cache_read_tokens": 0})]
            if c.get("checkpoint"):
                lines.append(json.dumps({"type": "CHECKPOINT"}))
            (ldir / "transcript.jsonl").write_text("\n".join(lines) + "\n", encoding="utf-8")
            if c.get("archived"):
                ann = app_root / "annotations"
                ann.mkdir(parents=True, exist_ok=True)
                (ann / f"{c['id']}.pbtxt").write_text("archived: true\n", encoding="utf-8")
        con.commit()
        con.close()
        return root

    def test_dry_run_filters_candidates(self) -> None:
        import datetime
        now = datetime.datetime.now(datetime.timezone.utc)
        idle_20m = (now - datetime.timedelta(minutes=20)).strftime("%Y-%m-%dT%H:%M:%SZ")
        idle_2m = (now - datetime.timedelta(minutes=2)).strftime("%Y-%m-%dT%H:%M:%SZ")
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            ghome = self._make_store(root / ".gemini", [
                {"id": "elig-idle", "tokens": 180000, "mod": idle_20m},
                {"id": "elig-imm", "tokens": 230000, "mod": idle_2m},
                {"id": "skip-small", "tokens": 155000, "mod": idle_20m},
                {"id": "skip-active", "tokens": 250000, "mod": idle_20m, "status": "CASCADE_RUN_STATUS_RUNNING"},
                {"id": "skip-ckpt", "tokens": 250000, "mod": idle_20m, "checkpoint": True},
                {"id": "skip-arch", "tokens": 250000, "mod": idle_20m, "archived": True},
                {"id": "skip-sub", "tokens": 250000, "mod": idle_20m, "parent": "p1", "depth": 1},
            ])
            env = {**os.environ, "AGY_CONTEXT_GUARD_DATA_DIR": str(root / "state")}
            p = subprocess.run(
                [sys.executable, str(SCRIPTS / "auto_compact.py"), "--gemini-dir", str(ghome), "--dry-run", "--json"],
                capture_output=True, text=True, check=True, env=env,
            )
            out = json.loads(p.stdout)
            ids = {r["conversationId"] for r in out["results"]}
            self.assertEqual(ids, {"elig-idle", "elig-imm"})

    def test_stop_hook_fast_path_native_and_python(self) -> None:
        payload = json.dumps({"conversationId": "c1", "lastUserInput": "done"})
        targets = [[sys.executable, str(SCRIPTS / "auto_compact.py"), "--stop-hook"]]
        if NATIVE_BIN.is_file() and os.access(NATIVE_BIN, os.X_OK):
            targets.append([str(NATIVE_BIN), "stop-compact"])
        for cmd in targets:
            with tempfile.TemporaryDirectory() as sdir:
                out = call_hook(cmd, payload, {"AGY_CONTEXT_GUARD_DATA_DIR": sdir, "AGY_AUTO_COMPACT": "0"})
                self.assertEqual(out, {})
                out2 = call_hook(cmd, json.dumps({"conversationId": "c1", "lastUserInput": "/compact"}), {"AGY_CONTEXT_GUARD_DATA_DIR": sdir, "AGY_AUTO_COMPACT": "1"})
                self.assertEqual(out2, {})
                for gated in (
                    {"conversationId": "c1", "lastUserInput": "done", "fullyIdle": False},
                    {"conversationId": "c1", "lastUserInput": "done", "continuationActive": True},
                    {"conversationId": "c1", "lastUserInput": "done", "terminationReason": "ERROR"},
                    {"conversationId": "c1", "lastUserInput": "done", "terminationReason": "USER_CANCELED"},
                ):
                    self.assertEqual(call_hook(cmd, json.dumps(gated), {"AGY_CONTEXT_GUARD_DATA_DIR": sdir, "AGY_AUTO_COMPACT": "1"}), {})

    def test_retry_cooldown_after_error(self) -> None:
        import datetime, time
        now = datetime.datetime.now(datetime.timezone.utc)
        idle_20m = (now - datetime.timedelta(minutes=20)).strftime("%Y-%m-%dT%H:%M:%SZ")
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            ghome = self._make_store(root / ".gemini", [
                {"id": "ok-done", "tokens": 190000, "mod": idle_20m, "steps": 10},
                {"id": "err-recent", "tokens": 190000, "mod": idle_20m, "steps": 10},
                {"id": "err-expired", "tokens": 190000, "mod": idle_20m, "steps": 10},
            ])
            sdir = root / "state"
            sdir.mkdir()
            now_ts = int(time.time())
            (sdir / "compact_state.json").write_text(json.dumps({
                "version": 1,
                "compacted": {
                    "ok-done": {"stepCount": 10, "attemptedAt": now_ts - 600, "status": "ok"},
                    "err-recent": {"stepCount": 10, "attemptedAt": now_ts - 30, "status": "error"},
                    "err-expired": {"stepCount": 10, "attemptedAt": now_ts - 400, "status": "error"},
                },
            }), encoding="utf-8")
            env = {**os.environ, "AGY_CONTEXT_GUARD_DATA_DIR": str(sdir)}
            p = subprocess.run(
                [sys.executable, str(SCRIPTS / "auto_compact.py"), "--gemini-dir", str(ghome), "--dry-run", "--json"],
                capture_output=True, text=True, check=True, env=env,
            )
            ids = {r["conversationId"] for r in json.loads(p.stdout)["results"]}
            self.assertEqual(ids, {"err-expired"})

    def test_post_compact_workspace_restore_parity(self) -> None:
        targets = [[sys.executable, str(SCRIPTS / "auto_compact.py"), "--post-compact"]]
        if NATIVE_BIN.is_file() and os.access(NATIVE_BIN, os.X_OK):
            targets.append([str(NATIVE_BIN), "post-compact"])
        for cmd in targets:
            with tempfile.TemporaryDirectory() as td:
                root = Path(td)
                ws = root / "repo"
                (ws / ".git").mkdir(parents=True)
                (ws / ".git" / "HEAD").write_text("ref: refs/heads/feat/compact-restore\n", encoding="utf-8")
                f_edit = ws / "app.py"
                f_read = ws / "readme.md"
                f_gone = ws / "deleted.tmp"
                f_edit.write_text("print(1)\n", encoding="utf-8")
                f_read.write_text("# hi\n", encoding="utf-8")

                ghome = root / ".gemini"
                ldir = ghome / "antigravity-cli" / "brain" / "sess-pc" / ".system_generated" / "logs"
                ldir.mkdir(parents=True)
                tp = ldir / "transcript.jsonl"
                entries = [
                    {"step_index": 1, "type": "PLANNER_RESPONSE", "tool_calls": [
                        {"name": "read_file", "args": {"Path": f'"{f_edit}"'}},
                        {"name": "read_file", "args": {"Path": str(f_gone)}},
                    ]},
                    {"step_index": 2, "type": "PLANNER_RESPONSE", "tool_calls": [
                        {"name": "edit_file", "args": {"Path": f'"{f_edit}"'}},
                        {"name": "read_file", "args": {"Path": str(f_read)}},
                    ]},
                ]
                tp.write_text("\n".join(json.dumps(e) for e in entries) + "\n", encoding="utf-8")

                sdir = root / "state"
                env = {"AGY_CONTEXT_GUARD_DATA_DIR": str(sdir), "AGY_HOME": str(ghome)}
                payload0 = json.dumps({"conversationId": "sess-pc", "invocationNum": 0, "workspacePaths": [str(ws)]})
                payload1 = json.dumps({"conversationId": "sess-pc", "invocationNum": 1, "workspacePaths": [str(ws)]})

                # No checkpoint yet -> zero injection
                self.assertEqual(call_hook(cmd, payload0, env), {})

                # Append CHECKPOINT at step 10
                with tp.open("a", encoding="utf-8") as fh:
                    fh.write(json.dumps({"step_index": 10, "type": "CHECKPOINT", "content": "summary"}) + "\n")

                # Mid-turn invocationNum != 0 -> zero injection
                self.assertEqual(call_hook(cmd, payload1, env), {})

                # Disable env var -> zero injection
                self.assertEqual(call_hook(cmd, payload0, {**env, "AGY_POST_COMPACT_DISABLE": "1"}), {})

                # First turn after CHECKPOINT -> one-shot workspace restore
                out = call_hook(cmd, payload0, env)
                self.assertIn("injectSteps", out)
                msg = out["injectSteps"][0]["systemMessage"]["systemMessage"]
                self.assertIn("[agy-tune post-compact]", msg)
                self.assertIn("branch=feat/compact-restore", msg)
                self.assertIn(f"[edit] {f_edit}", msg)
                self.assertIn(f"[read] {f_read}", msg)
                self.assertNotIn(str(f_gone), msg)

                # Same CHECKPOINT -> idempotent, zero injection
                self.assertEqual(call_hook(cmd, payload0, env), {})

                # New CHECKPOINT at step 25 -> restores again once
                with tp.open("a", encoding="utf-8") as fh:
                    fh.write(json.dumps({"step_index": 25, "type": "CHECKPOINT", "content": "summary 2"}) + "\n")
                out2 = call_hook(cmd, payload0, env)
                self.assertIn("injectSteps", out2)
                self.assertEqual(call_hook(cmd, payload0, env), {})

    def test_package_manifest_completeness(self) -> None:
        import re
        pkg = json.loads((ROOT / "package.json").read_text(encoding="utf-8"))
        plug = json.loads((ROOT / "plugin.json").read_text(encoding="utf-8"))
        self.assertEqual(pkg["version"], plug["version"])
        files = set(pkg["files"])
        hooks_txt = (ROOT / "hooks.json").read_text(encoding="utf-8")
        for rel in re.findall(r"\./(scripts/[A-Za-z0-9_.-]+)", hooks_txt):
            self.assertIn(rel, files, f"{rel} referenced in hooks.json is missing from package.json files")
        for required in ("scripts/cmd_guard.py", "scripts/auto_compact.py", "scripts/context_guard.c"):
            self.assertIn(required, files)
            self.assertTrue((ROOT / required).is_file())

if __name__ == "__main__":
    unittest.main()
