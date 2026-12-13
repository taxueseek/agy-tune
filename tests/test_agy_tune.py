"""End-to-end tests for agy-tune v1.4: native C99 engine, fallback.py parity, hooks.json contracts, doctor, audit, ledger, check, auto_compact."""
from __future__ import annotations
import json, os, sqlite3, subprocess, sys, tempfile, time, unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SCRIPTS = ROOT / "scripts"
BIN = ROOT / "bin" / "agy-tune"
FALLBACK = SCRIPTS / "fallback.py"

def call_json(cmd: list[str], payload: str = "", env_extra: dict[str, str] | None = None) -> dict:
    env = os.environ.copy()
    for k in ("AGY_CONTEXT_GUARD_MAX_LINES", "AGY_CONTEXT_GUARD_MAX_BYTES", "AGY_CONTEXT_GUARD_MODE", "AGY_CONTEXT_GUARD_DEDUP_SEC", "AGY_CMD_GUARD_DISABLE", "AGY_AUTO_COMPACT", "AGY_POST_COMPACT_DISABLE"):
        env.pop(k, None)
    if env_extra: env.update(env_extra)
    p = subprocess.run(cmd, input=payload.encode("utf-8"), capture_output=True, check=True, env=env)
    return json.loads(p.stdout.decode("utf-8"))

class GuardAndHookTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls._tmp = tempfile.TemporaryDirectory()
        cls.tmp = Path(cls._tmp.name)
        cls.small = cls.tmp / "small.py"; cls.small.write_text("\n".join(f"line {i}" for i in range(1, 101)) + "\n")
        cls.large = cls.tmp / "large.py"; cls.large.write_text("\n".join(f"line {i}" for i in range(1, 501)) + "\n")
        cls.minified = cls.tmp / "bundle.min.json"; cls.minified.write_text('{"data":"' + ("x" * 45000) + '"}')
        cls.cjk = cls.tmp / "中文 路径.md"; cls.cjk.write_text("\n".join(f"第{i}行" for i in range(1, 301)) + "\n")
        cls.image = cls.tmp / "pic.png"; cls.image.write_bytes(b"\x89PNG\r\n\x1a\n" + b"0" * 50000)
        cls.guard_targets = [("c-binary", [str(BIN), "guard"]), ("fallback", [sys.executable, str(FALLBACK), "guard"])]
        cls.cmd_targets = [("c-binary", [str(BIN), "cmd-guard"]), ("fallback", [sys.executable, str(FALLBACK), "cmd-guard"])]

    @classmethod
    def tearDownClass(cls) -> None:
        cls._tmp.cleanup()

    def assertGuards(self, payload: dict | str, expected: str, env_extra: dict[str, str] | None = None, expect_overwrite: bool = False) -> None:
        raw = payload if isinstance(payload, str) else json.dumps(payload, ensure_ascii=False)
        for lbl, cmd in self.guard_targets:
            with self.subTest(impl=lbl), tempfile.TemporaryDirectory() as sdir:
                res = call_json(cmd, raw, {"AGY_CONTEXT_GUARD_DATA_DIR": sdir, **(env_extra or {})})
                self.assertEqual(res.get("decision"), expected, msg=f"{lbl}: {res}")
                if expect_overwrite: self.assertIn("overwrite", res, msg=f"{lbl}: {res}")

    def test_read_guard_clamp_deny_dedup_cjk(self) -> None:
        self.assertGuards({"toolCall": {"name": "read_file", "args": {"Path": str(self.small)}}}, "allow")
        self.assertGuards({"toolCall": {"name": "read_file", "args": {"Path": str(self.large)}}}, "allow", expect_overwrite=True)
        self.assertGuards({"toolCall": {"name": "read_file", "args": {"Path": str(self.large)}}}, "deny", {"AGY_CONTEXT_GUARD_MODE": "deny"})
        self.assertGuards({"toolCall": {"name": "read_file", "args": {"Path": str(self.large), "StartLine": 1, "EndLine": 400}}}, "allow", expect_overwrite=True)
        self.assertGuards({"toolCall": {"name": "read_file", "args": {"Path": str(self.small), "StartLine": 50, "EndLine": 10}}}, "deny")
        self.assertGuards({"toolCall": {"name": "read_file", "args": {"Path": str(self.minified)}}}, "deny")
        self.assertGuards({"toolCall": {"name": "read_file", "args": {"Path": str(self.image)}}}, "allow")
        self.assertGuards({"toolCall": {"name": "read_file", "args": {"Path": str(self.cjk)}}}, "deny", {"AGY_CONTEXT_GUARD_MODE": "deny"})
        self.assertGuards("", "allow")
        self.assertGuards("{broken json", "allow")
        with tempfile.TemporaryDirectory() as sdir:
            p = json.dumps({"conversationId": "s1", "toolCall": {"name": "read_file", "args": {"Path": str(self.small), "StartLine": 1, "EndLine": 50}}})
            self.assertEqual(call_json([str(BIN), "guard"], p, {"AGY_CONTEXT_GUARD_DATA_DIR": sdir})["decision"], "allow")
            r2 = call_json([str(BIN), "guard"], p, {"AGY_CONTEXT_GUARD_DATA_DIR": sdir})
            self.assertEqual(r2["decision"], "deny"); self.assertIn("duplicate read", r2["reason"])

    def test_session_start_protojson_contract(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            ws = Path(td) / "demo_proj"; ws.mkdir()
            (ws / "package.json").write_text('{"scripts":{"test":"echo ok"}}')
            (ws / "Makefile").write_text("all:\n")
            payload = json.dumps({"workspacePaths": [str(ws)]})
            for cmd in ([str(BIN), "session-start"], [sys.executable, str(FALLBACK), "session-start"]):
                out = call_json(cmd, payload)
                self.assertNotIn("systemMessage", out, "Top-level systemMessage breaks Antigravity protojson!")
                msg = out["injectSteps"][0]["systemMessage"]["systemMessage"]
                self.assertIn("[agy-tune snapshot] project=demo_proj", msg)
            native_out = call_json([str(BIN), "session-start"], payload)
            self.assertIn("manifests: npm: test | Makefile", native_out["injectSteps"][0]["systemMessage"]["systemMessage"])

    def test_cmd_guard_rules_and_bypass(self) -> None:
        cases = [
            ("rm -rf /", "deny"), ("cat .env", "deny"), ("cat .env.example", "allow"),
            ("git push --force origin feat", "force_ask"), ("git push origin main", "force_ask"),
            ("git reset --hard HEAD~1", "force_ask"), ("docker system prune -f", "force_ask"),
            ("psql -c 'DROP TABLE users;'", "force_ask"), ("git status -sb", "allow"),
        ]
        for lbl, cmd in self.cmd_targets:
            for cl, exp in cases:
                with self.subTest(impl=lbl, cl=cl), tempfile.TemporaryDirectory() as sdir:
                    p = json.dumps({"cwd": str(self.tmp), "toolCall": {"name": "run_command", "args": {"CommandLine": cl}}})
                    self.assertEqual(call_json(cmd, p, {"AGY_CONTEXT_GUARD_DATA_DIR": sdir})["decision"], exp)
        with tempfile.TemporaryDirectory() as sdir:
            p = json.dumps({"toolCall": {"name": "run_command", "args": {"CommandLine": "cat .env"}}})
            self.assertEqual(call_json([str(BIN), "cmd-guard"], p, {"AGY_CONTEXT_GUARD_DATA_DIR": sdir, "AGY_CMD_GUARD_DISABLE": "1"})["decision"], "allow")

    def test_stop_and_post_compact_with_transcript_path(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td); sdir = root / "state"; ws = root / "ws"; ws.mkdir()
            (ws / ".git").mkdir(); (ws / ".git/HEAD").write_text("ref: refs/heads/feat/v14\n")
            f1 = ws / "app.py"; f1.write_text("print(1)\n")
            tp = root / "custom_transcript.jsonl"
            lines = [
                {"type": "PLANNER_RESPONSE", "input_tokens": 50000, "cache_read_tokens": 180000,
                 "tool_calls": [{"name": "edit_file", "args": {"Path": str(f1)}}]},
                {"type": "CHECKPOINT", "step_index": 42},
            ]
            tp.write_text("\n".join(json.dumps(x) for x in lines) + "\n")
            # stop-compact default off -> {}
            self.assertEqual(call_json([str(BIN), "stop-compact"], json.dumps({"conversationId": "c1", "transcriptPath": str(tp)}), {"AGY_CONTEXT_GUARD_DATA_DIR": str(sdir)}), {})
            # post-compact uses transcriptPath directly, fires once, then shortcuts on same size
            pc_p = json.dumps({"conversationId": "c1", "invocationNum": 0, "transcriptPath": str(tp), "workspacePaths": [str(ws)]})
            out1 = call_json([str(BIN), "post-compact"], pc_p, {"AGY_CONTEXT_GUARD_DATA_DIR": str(sdir)})
            msg = out1["injectSteps"][0]["systemMessage"]["systemMessage"]
            self.assertIn("branch=feat/v14", msg); self.assertIn("[edit]", msg); self.assertIn("app.py", msg)
            out2 = call_json([str(BIN), "post-compact"], pc_p, {"AGY_CONTEXT_GUARD_DATA_DIR": str(sdir)})
            self.assertEqual(out2, {})

class NativeDiagnosticsTests(unittest.TestCase):
    def test_doctor_audit_ledger_check(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td); ghome = root / ".gemini"; ahome = root / ".agents"; ws = root / "workspace"; sdir = root / "state"
            (ghome / "config/plugins/off-plug/skills/hidden").mkdir(parents=True)
            (ghome / "config/plugins/off-plug/skills/hidden/SKILL.md").write_text("---\nname: hidden\ndescription: x\n---\n")
            (ghome / "skills/demo").mkdir(parents=True); (ghome / "config/skills/demo").mkdir(parents=True)
            (ghome / "antigravity-cli/crashes").mkdir(parents=True); (ghome / "antigravity-cli/log").mkdir(parents=True)
            ws.mkdir()
            (ws / "AGENTS.md").write_text("MUST IMPORTANT CRITICAL MANDATORY ALWAYS NEVER double-check your work\n```\nMUST ignored in fence\n```\n")
            (ghome / "config/config.json").write_text(json.dumps({"plugins": {"off-plug": {"enabled": False}, "ghost-plug": {"enabled": False}}, "sidecars": {"off-plug/zombie": {}}}))
            (ghome / "config/mcp_config.json").write_text(json.dumps({"mcpServers": {"idle": {"command": "python3", "disabled": True}}}))
            (ghome / "config/hooks.json").write_text('{"x":{"PreToolUse":[{"matcher":"*","hooks":[{"command":"if false; then true; else printf \'{\\"decision\\":\\"ask\\"}\'; fi"}]}],"PostToolUse":[{"matcher":"*","hooks":[{"command":"printf \'{}\'"}]}]}}')
            sm = "---\nname: demo\ndescription: demo skill\n---\nbody\n"
            (ghome / "skills/demo/SKILL.md").write_text(sm); (ghome / "config/skills/demo/SKILL.md").write_text(sm)
            for i in range(6): (ghome / "antigravity-cli/crashes" / f"c_{i}.log").write_bytes(b"")
            for i in range(35): (ghome / "antigravity-cli/log" / f"cli-{i:03d}.log").write_text("x\n")
            ldir = ghome / "antigravity-cli/brain/abcd1234/.system_generated/logs"; ldir.mkdir(parents=True)
            (ldir / "transcript.jsonl").write_text("\n".join(json.dumps(x) for x in [
                {"type": "SYSTEM_MESSAGE", "created_at": "2026-12-10T10:00:00Z", "content": "Reminder: work efficiently."},
                {"type": "PLANNER_RESPONSE", "created_at": "2026-12-10T10:00:05Z", "input_tokens": 20000, "cache_read_tokens": 60000,
                 "tool_calls": [{"name": "read_file", "args": {"Path": "/tmp/x.py", "StartLine": 1, "EndLine": 400}}, {"name": "edit_file", "args": {"Path": "/tmp/x.py"}}]},
            ]) + "\n")
            env = {"AGY_HOME": str(ghome), "AGY_AGENTS_HOME": str(ahome), "AGY_CONTEXT_GUARD_DATA_DIR": str(sdir)}
            doc = call_json([str(BIN), "doctor", "--workspace", str(ws), "--json"], env_extra=env)
            cats = {f["category"] for f in doc["findings"]}
            self.assertTrue({"mcp", "skills", "hooks", "state", "prompt"}.issubset(cats))
            self.assertEqual(doc["prefix"]["unique_skills"], 1)
            self.assertEqual(doc["state"]["orphaned_sidecars"], ["off-plug/zombie"])
            self.assertEqual(doc["state"]["ghost_plugins"], ["ghost-plug"])
            self.assertEqual(doc["unhobble"]["totals"]["boosters"], 6)
            self.assertEqual(doc["unhobble"]["totals"]["verification_rituals"], 1)
            cres = call_json([str(BIN), "doctor", "--clean-safe", "--json"], env_extra=env)
            self.assertEqual(cres["removed_empty_crashes"], 6); self.assertEqual(cres["removed_old_logs"], 5)

            # pause/status/resume + ledger + 1-shot check
            call_json([str(BIN), "pause", "--json"], env_extra=env)
            self.assertTrue(call_json([str(BIN), "status", "--json"], env_extra=env)["paused"])
            call_json([str(BIN), "resume", "--json"], env_extra=env)
            call_json([str(BIN), "ledger", "add", "--lever", "l1", "--verdict", "keep", "--reason", "fast", "--delta-ms", "-10", "--json"], env_extra=env)
            chk = call_json([str(BIN), "check", "--workspace", str(ws), "--since", "2026-12-01", "--agent"], env_extra=env)
            self.assertEqual(chk["audit"]["coding_sessions"], 1)
            self.assertEqual(chk["audit"]["first_edit_ctx_median"], 80000)
            self.assertEqual(chk["ledger"]["summary"]["kept"], 1)

    def test_auto_compact_dry_run_and_cooldown(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            gh = Path(td) / ".gemini"; app = gh / "antigravity-cli"; sdir = Path(td) / "state"
            app.mkdir(parents=True)
            db = app / "conversation_summaries.db"
            con = sqlite3.connect(db)
            con.execute("CREATE TABLE conversation_summaries (conversation_id TEXT, title TEXT, step_count INT, last_modified_time TEXT, workspace_uris TEXT, status TEXT, parent_conversation_id TEXT, nesting_depth INT, not_fully_idle INT, killed INT)")
            now_s = str(int(time.time() - 1200))
            con.execute("INSERT INTO conversation_summaries VALUES ('c-ok','t1',10,?, '[]','CASCADE_RUN_STATUS_IDLE','',0,0,0)", (now_s,))
            con.execute("INSERT INTO conversation_summaries VALUES ('c-run','t2',10,?, '[]','CASCADE_RUN_STATUS_RUNNING','',0,0,0)", (now_s,))
            con.commit(); con.close()
            for cid in ("c-ok", "c-run"):
                p = app / "brain" / cid / ".system_generated/logs"; p.mkdir(parents=True)
                (p / "transcript.jsonl").write_text(json.dumps({"type": "PLANNER_RESPONSE", "input_tokens": 50000, "cache_read_tokens": 130000}) + "\n")
            env = {**os.environ, "AGY_CONTEXT_GUARD_DATA_DIR": str(sdir)}
            out = json.loads(subprocess.run([sys.executable, str(SCRIPTS / "auto_compact.py"), "--gemini-dir", str(gh), "--dry-run", "--json"], capture_output=True, text=True, check=True, env=env).stdout)
            self.assertEqual([c["conversationId"] for c in out["candidates"]], ["c-ok"])
            sdir.mkdir(parents=True, exist_ok=True)
            (sdir / "compact-state.json").write_text(json.dumps({"version": 1, "compacted": {"c-ok": {"stepCount": 10, "status": "error", "attemptedAt": int(time.time())}}}))
            out2 = json.loads(subprocess.run([sys.executable, str(SCRIPTS / "auto_compact.py"), "--gemini-dir", str(gh), "--dry-run", "--json"], capture_output=True, text=True, check=True, env=env).stdout)
            self.assertEqual(out2["candidates"], [])

    def test_manifests_and_hooks_integrity(self) -> None:
        pkg = json.loads((ROOT / "package.json").read_text())
        for req in ("scripts/context_guard.c", "scripts/fallback.py", "scripts/auto_compact.py", "scripts/bench.py", "hooks.json"):
            self.assertIn(req, pkg["files"])
        hooks = json.loads((ROOT / "hooks.json").read_text())
        self.assertIn("agy-tune", hooks)
        self.assertFalse(hooks["agy-tune-auto-compact"]["enabled"])

if __name__ == "__main__":
    unittest.main()
