/* agy-tune main CLI & hook dispatcher */
#include "agy_tune.h"

static void print_usage(FILE *fp) {
    fprintf(fp,
        "agy-tune v%s — unified native C99 guard, snapshot & diagnostics engine\n"
        "\n"
        "Hook commands (stdin JSON):\n"
        "  guard          PreToolUse(read_file) tiered clamp/dedup/multimodal-safe/>120k image guard\n"
        "  cmd-guard      PreToolUse(run_command) safety, dual-surface scratch & daemon write-amp guard\n"
        "  session-start  SessionStart workspace snapshot (auto-yields in subagents & with agy-fast)\n"
        "  post-compact   PreInvocation one-shot post-compact workspace restore\n"
        "  stop-compact   Stop opt-in high-context ACP auto-compact trigger\n"
        "\n"
        "Diagnostic & control commands:\n"
        "  check          One-shot baseline (doctor + audit + status + ledger)\n"
        "  doctor         Prefix, conflict, stale MCP, multi-surface --storage & --skill-roi (--surface cli|app|ide|all)\n"
        "  audit          Incremental transcript token + latency/turn attribution ledger (--since 7d)\n"
        "  status         Active guard config, counts & deprecated env notices (--json, --agent)\n"
        "  pause|resume   Toggle runtime guards without restarting Antigravity\n"
        "  ledger         Experiment verdict log (show | add)\n"
        "\n"
        "Unified env vars (AGY_TUNE_*; legacy AGY_CONTEXT_GUARD_* aliases kept):\n"
        "  AGY_TUNE_READ_MAX_LINES / AGY_TUNE_READ_MAX_BYTES / AGY_TUNE_READ_MODE=clamp|deny\n"
        "  AGY_TUNE_DEDUP_SEC=-1 | AGY_TUNE_IMG_CTX_TOKENS=120000 | AGY_TUNE_ALLOW_LONG_IMG=1\n"
        "  AGY_TUNE_CMD_GUARD=0 | AGY_TUNE_SSD_GUARD=0 | AGY_TUNE_SAFE_RM_ROOTS=...\n"
        "  AGY_TUNE_SNAPSHOT=auto|force|off | AGY_TUNE_POST_COMPACT=0 | AGY_TUNE_DATA_DIR=...\n",
        AGY_TUNE_VERSION);
}

int main(int argc, char **argv) {
    if (argc < 2) return cmd_guard();
    const char *sub = argv[1];
    if (!strcmp(sub, "-h") || !strcmp(sub, "--help") || !strcmp(sub, "help")) { print_usage(stdout); return 0; }
    if (!strcmp(sub, "-v") || !strcmp(sub, "--version") || !strcmp(sub, "version")) { puts(AGY_TUNE_VERSION); return 0; }
    if (!strcmp(sub, "guard")) return cmd_guard();
    if (!strcmp(sub, "cmd-guard")) return cmd_shell_guard();
    if (!strcmp(sub, "stop-compact")) return cmd_stop_compact(argv[0]);
    if (!strcmp(sub, "post-compact")) return cmd_post_compact();
    if (!strcmp(sub, "session-start")) return cmd_session_start();
    if (!strcmp(sub, "audit")) return cmd_audit(argc - 2, argv + 2);
    if (!strcmp(sub, "doctor")) return cmd_doctor(argc - 2, argv + 2, argv[0]);
    if (!strcmp(sub, "ledger")) return cmd_ledger(argc - 2, argv + 2);
    if (!strcmp(sub, "check")) return cmd_check(argc - 2, argv + 2, argv[0]);
    if (!strcmp(sub, "pause") || !strcmp(sub, "resume")) {
        return cmd_pause_resume(!strcmp(sub, "pause"), argc >= 3 && !strcmp(argv[2], "--json"));
    }
    if (!strcmp(sub, "status")) {
        int tail = 10; bool aj = false, aa = false;
        for (int i = 2; i < argc; i++) {
            if (!strcmp(argv[i], "--tail") && i + 1 < argc) tail = atoi(argv[++i]);
            else if (!strcmp(argv[i], "--json")) aj = true;
            else if (!strcmp(argv[i], "--agent")) aa = true;
        }
        return cmd_status(tail, aj, aa);
    }
    fprintf(stderr, "agy-tune: unknown command '%s' (run 'agy-tune --help')\n", sub);
    return 2;
}
