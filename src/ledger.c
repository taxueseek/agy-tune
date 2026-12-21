/* agy-tune control plane, experiment ledger & one-shot unified check */
#include "agy_tune.h"

int cmd_pause_resume(bool p, bool aj) {
    char sd[4096], sent[4128]; get_state_dir(sd, sizeof(sd), p); join_path(sent, sizeof(sent), sd, "paused");
    if (p) {
        FILE *f = fopen(sent, "w"); if (f) { fprintf(f, "%lld\n", (long long)time(NULL)); fclose(f); }
        if (aj) { fputs("{\"status\":\"paused\",\"sentinel\":\"", stdout); fprint_jstr(stdout, sent, 4096); puts("\"}"); }
        else printf("agy-tune: context-guard paused (%s). Run 'resume' to re-enable.\n", sent);
    } else {
        bool ex = (access(sent, F_OK) == 0); if (ex) unlink(sent);
        if (aj) { printf("{\"status\":\"active\",\"was_paused\":%s,\"sentinel\":\"", ex?"true":"false"); fprint_jstr(stdout, sent, 4096); puts("\"}"); }
        else printf("agy-tune: context-guard %s.\n", ex ? "resumed" : "already active");
    }
    return 0;
}

typedef struct { long long ts; char act[16], file[128]; long s, e; } EvRec;

int cmd_status(int tail, bool aj, bool aa) {
    char sd[4096], sent[4128], lp[4160], gh[4096];
    get_state_dir(sd, sizeof(sd), false);
    get_gemini_home(gh, sizeof(gh));
    join_path(sent, sizeof(sent), sd, "paused");
    join_path(lp, sizeof(lp), sd, "events.jsonl");
    bool paused = (access(sent, F_OK) == 0);
    bool af_coexist = agy_fast_is_enabled(gh);
    char dep_envs[512] = "";
    int ndep = deprecated_envs_used(dep_envs, sizeof(dep_envs));

    int cc = 0, cd = 0, cu = 0, ccd = 0, cca = 0, ccp = 0, cpc = 0;
    int rcap = (tail > 0) ? (tail <= 64 ? tail : 64) : 1, rcnt = 0; EvRec ring[64];
    FILE *f = fopen(lp, "r");
    if (f) {
        char ln[2048];
        while (fgets(ln, sizeof(ln), f)) {
            char act[16] = "", fn[128] = ""; long s = 0, e = 0, ts = 0;
            jval_str(jobj_get(ln, "action"), act, sizeof(act));
            if (!strcmp(act,"clamp")) cc++; else if (!strcmp(act,"deny")) cd++; else if (!strcmp(act,"dedup")) cu++;
            else if (!strcmp(act,"cmd_deny")) ccd++; else if (!strcmp(act,"cmd_ask")) cca++; else if (!strcmp(act,"compact")) ccp++;
            else if (!strcmp(act,"post_compact")) cpc++;
            else continue;
            jval_str(jobj_get(ln, "file"), fn, sizeof(fn)); jval_long(jobj_get(ln, "start"), &s); jval_long(jobj_get(ln, "end"), &e); jval_long(jobj_get(ln, "ts"), &ts);
            EvRec *r = &ring[rcnt++ % rcap]; r->ts = ts; r->s = s; r->e = e; snprintf(r->act, 16, "%s", act); snprintf(r->file, 128, "%s", fn);
        }
        fclose(f);
    }
    int shown = (tail <= 0) ? 0 : (rcnt < rcap ? rcnt : rcap), si = rcnt > rcap ? rcnt - rcap : 0;
    const char *mode = env_str2("AGY_TUNE_READ_MODE", "AGY_CONTEXT_GUARD_MODE"); if (!mode || !*mode) mode = "clamp";
    long uml = env_long2("AGY_TUNE_READ_MAX_LINES", "AGY_CONTEXT_GUARD_MAX_LINES", DEF_UNBOUNDED_MAX_LINES, 1);
    long umb = env_long2("AGY_TUNE_READ_MAX_BYTES", "AGY_CONTEXT_GUARD_MAX_BYTES", DEF_UNBOUNDED_MAX_BYTES, 1);
    long rml = env_long2("AGY_TUNE_READ_MAX_LINES", "AGY_CONTEXT_GUARD_MAX_LINES", DEF_RANGED_MAX_LINES, 1);
    long rmb = env_long2("AGY_TUNE_READ_MAX_BYTES", "AGY_CONTEXT_GUARD_MAX_BYTES", DEF_RANGED_MAX_BYTES, 1);
    long ds = env_long2("AGY_TUNE_DEDUP_SEC", "AGY_CONTEXT_GUARD_DEDUP_SEC", DEF_DEDUP_SEC, -1);
    bool cmd_on = !env_feature_disabled("AGY_TUNE_CMD_GUARD", "AGY_CMD_GUARD_DISABLE");
    bool ac_on = auto_compact_enabled(sd);
    bool pc_on = !env_feature_disabled("AGY_TUNE_POST_COMPACT", "AGY_POST_COMPACT_DISABLE");

    if (aa) {
        printf("{\"state\":\"%s\",\"version\":\"%s\",\"runtime\":\"native-c\",\"mode\":\"", paused?"paused":"active", AGY_TUNE_VERSION);
        fprint_jstr(stdout, mode, 64);
        printf("\",\"agy_fast_coexist\":%s,\"deprecated_envs\":%d,\"counts\":{\"clamp\":%d,\"deny\":%d,\"dedup\":%d,\"cmd_deny\":%d,\"cmd_ask\":%d,\"compact\":%d,\"post_compact\":%d},\"recent\":[",
               af_coexist?"true":"false", ndep, cc, cd, cu, ccd, cca, ccp, cpc);
        int st = shown > 5 ? shown - 5 : 0;
        for (int i = st; i < shown; i++) {
            EvRec *r = &ring[(si + i) % rcap];
            printf("%s{\"action\":\"%s\",\"file\":\"", i > st ? "," : "", r->act);
            fprint_jstr(stdout, r->file, 128);
            printf("\",\"range\":\"%ld-%ld\"}", r->s, r->e);
        }
        puts("]}"); return 0;
    }
    if (aj) {
        printf("{\"state\":\"%s\",\"paused\":%s,\"version\":\"%s\",\"runtime\":\"native-c\",\"agy_fast_coexist\":%s,\"state_dir\":\"",
               paused?"paused":"active", paused?"true":"false", AGY_TUNE_VERSION, af_coexist?"true":"false");
        fprint_jstr(stdout, sd, 4096);
        printf("\",\"config\":{\"mode\":\"");
        fprint_jstr(stdout, mode, 64);
        printf("\",\"max_lines\":%ld,\"max_bytes\":%ld,\"ranged_max_lines\":%ld,\"ranged_max_bytes\":%ld,\"dedup_sec\":%ld,\"cmd_guard\":%s,\"auto_compact\":%s,\"post_compact\":%s,\"deprecated_envs\":\"",
               uml, umb, rml, rmb, ds, cmd_on?"true":"false", ac_on?"true":"false", pc_on?"true":"false");
        fprint_jstr(stdout, dep_envs, 512);
        printf("\"},\"event_counts\":{\"clamp\": %d, \"deny\": %d, \"dedup\": %d, \"cmd_deny\": %d, \"cmd_ask\": %d, \"compact\": %d, \"post_compact\": %d},\"recent_events\":[",
               cc, cd, cu, ccd, cca, ccp, cpc);
        for (int i = 0; i < shown; i++) {
            EvRec *r = &ring[(si + i) % rcap];
            printf("%s{\"ts\":%lld,\"action\":\"%s\",\"file\":\"", i?",":"", r->ts, r->act);
            fprint_jstr(stdout, r->file, 128);
            printf("\",\"start\":%ld,\"end\":%ld}", r->s, r->e);
        }
        puts("]}"); return 0;
    }
    printf("AGY Tune Guard Status: %s (v%s native-c, mode=%s)\n"
           "  State dir  : %s\n"
           "  Read limits: unbounded=%ldL/%ldB, ranged=%ldL/%ldB, dedup_sec=%ld\n"
           "  Coexistence: agy-fast=%s%s\n"
           "  Events     : clamp=%d, deny=%d, dedup=%d, cmd_deny=%d, cmd_ask=%d, compact=%d, post_compact=%d\n"
           "  AutoCompact: %s\n",
           paused?"paused":"active", AGY_TUNE_VERSION, mode, sd, uml, umb, rml, rmb, ds,
           af_coexist ? "detected (session-start auto-yields)" : "none",
           ndep ? "" : "",
           cc, cd, cu, ccd, cca, ccp, cpc, ac_on ? "enabled" : "disabled");
    if (ndep) printf("  Deprecated : %s\n", dep_envs);
    if (shown) {
        printf("  Recent (%d):\n", shown);
        for (int i = 0; i < shown; i++) {
            EvRec *r = &ring[(si + i) % rcap];
            time_t tt = (time_t)r->ts; struct tm t; localtime_r(&tt, &t);
            printf("    [%02d:%02d:%02d] %s %s (%ld-%ld)\n", t.tm_hour, t.tm_min, t.tm_sec, r->act, r->file, r->s, r->e);
        }
    } else puts("  Recent     : none recorded yet (allow fast-path writes zero logs)");
    return 0;
}

static void get_ledger_path(char *out, size_t cap, bool create) {
    const char *ov = getenv("AGY_TUNE_LEDGER_FILE");
    if (ov && *ov) { snprintf(out, cap, "%s", ov); return; }
    char sd[4096]; get_state_dir(sd, sizeof(sd), create);
    join_path(out, cap, sd, "tuning-ledger.jsonl");
}

int cmd_ledger(int argc, char **argv) {
    if (argc < 1) { fprintf(stderr, "Usage: agy-tune ledger <show|add> [args...]\n"); return 2; }
    if (!strcmp(argv[0], "add")) {
        const char *lever = NULL, *verdict = NULL, *reason = NULL, *src = "manual";
        bool has_dt = false, has_dm = false, aj = false; long dt = 0; double dm = 0.0;
        for (int i = 1; i < argc; i++) {
            if (!strcmp(argv[i], "--lever") && i+1 < argc) lever = argv[++i];
            else if (!strcmp(argv[i], "--verdict") && i+1 < argc) verdict = argv[++i];
            else if (!strcmp(argv[i], "--reason") && i+1 < argc) reason = argv[++i];
            else if (!strcmp(argv[i], "--source") && i+1 < argc) src = argv[++i];
            else if (!strcmp(argv[i], "--delta-tokens") && i+1 < argc) { has_dt = true; dt = atol(argv[++i]); }
            else if (!strcmp(argv[i], "--delta-ms") && i+1 < argc) { has_dm = true; dm = atof(argv[++i]); }
            else if (!strcmp(argv[i], "--metric") && i+1 < argc) { i++; }
            else if (!strcmp(argv[i], "--json")) aj = true;
        }
        if (!lever || !*lever || !reason || !*reason || !verdict ||
            (strcmp(verdict,"keep") && strcmp(verdict,"reject") && strcmp(verdict,"baseline"))) {
            fprintf(stderr, "agy-tune ledger: invalid --lever/--verdict/--reason\n"); return 2;
        }
        char lp[4160]; get_ledger_path(lp, sizeof(lp), true);
        time_t now = time(NULL); struct tm tm_l; localtime_r(&now, &tm_l);
        char iso[40]; strftime(iso, sizeof(iso), "%Y-%m-%dT%H:%M:%S%z", &tm_l);
        char rec[2048]; snprintf(rec, sizeof(rec), "{\"ts\":%lld,\"iso\":\"%s\",\"lever\":\"", (long long)now, iso);
        FILE *f = fopen(lp, "a");
        if (!f) { fprintf(stderr, "agy-tune ledger: cannot write %s\n", lp); return 1; }
        fputs(rec, f); fprint_jstr(f, lever, 128); fputs("\",\"verdict\":\"", f); fputs(verdict, f);
        fputs("\",\"reason\":\"", f); fprint_jstr(f, reason, 512); fputs("\",\"source\":\"", f); fprint_jstr(f, src, 64); fputc('"', f);
        if (has_dt) fprintf(f, ",\"delta_tokens\":%ld", dt);
        if (has_dm) fprintf(f, ",\"delta_ms\":%.3f", dm);
        fputs("}\n", f); fclose(f);
        if (aj) {
            fputs("{\"path\":\"", stdout); fprint_jstr(stdout, lp, 4096);
            fputs("\",\"entry\":{\"verdict\":\"", stdout); fputs(verdict, stdout);
            fputs("\",\"lever\":\"", stdout); fprint_jstr(stdout, lever, 128); puts("\"}}");
        } else printf("agy-tune ledger: recorded [%s] %s -> %s\n", verdict, lever, lp);
        return 0;
    }
    if (!strcmp(argv[0], "show")) {
        int tail = 20; bool aj = false, aa = false;
        for (int i = 1; i < argc; i++) {
            if (!strcmp(argv[i], "--tail") && i+1 < argc) tail = atoi(argv[++i]);
            else if (!strcmp(argv[i], "--json")) aj = true;
            else if (!strcmp(argv[i], "--agent")) aa = true;
        }
        char lp[4160]; get_ledger_path(lp, sizeof(lp), false);
        typedef struct { char raw[1024], iso[32], verd[16], lev[128], rsn[256]; } LEnt;
        LEnt *ents = NULL; size_t n = 0, cap = 0;
        FILE *f = fopen(lp, "r");
        if (f) {
            char ln[2048];
            while (fgets(ln, sizeof(ln), f)) {
                char *p = ln; while (*p && isspace((unsigned char)*p)) p++;
                if (*p != '{') continue;
                size_t l = strlen(p); while (l && (p[l-1]=='\n' || p[l-1]=='\r')) p[--l] = '\0';
                if (n >= cap) { cap = cap ? cap * 2 : 32; ents = realloc(ents, cap * sizeof(LEnt)); }
                LEnt *e = &ents[n++]; memset(e, 0, sizeof(*e));
                snprintf(e->raw, sizeof(e->raw), "%s", p);
                jval_str(jobj_get(p, "iso"), e->iso, sizeof(e->iso));
                jval_str(jobj_get(p, "verdict"), e->verd, sizeof(e->verd));
                jval_str(jobj_get(p, "lever"), e->lev, sizeof(e->lev));
                jval_str(jobj_get(p, "reason"), e->rsn, sizeof(e->rsn));
            }
            fclose(f);
        }
        int kept = 0, rej = 0, crej = 0, tot = 0;
        for (size_t i = 0; i < n; i++) {
            if (!strcmp(ents[i].verd, "keep")) { kept++; tot++; crej = 0; }
            else if (!strcmp(ents[i].verd, "reject")) { rej++; tot++; crej++; }
        }
        bool plateau = (crej >= 3);
        size_t start = (tail > 0 && n > (size_t)tail) ? n - (size_t)tail : 0;
        if (aa) {
            size_t as = (n - start > 5) ? n - 5 : start;
            fputs("{\"path\":\"", stdout); fprint_jstr(stdout, lp, 4096);
            printf("\",\"summary\":{\"plateau\":%s,\"window\":3,\"consecutive_rejects\":%d,\"total_experiments\":%d,\"kept\":%d,\"rejected\":%d},\"recent\":[",
                   plateau?"true":"false", crej, tot, kept, rej);
            for (size_t i = as; i < n; i++) printf("%s%s", i>as?",":"", ents[i].raw);
            puts("]}");
        } else if (aj) {
            fputs("{\"path\":\"", stdout); fprint_jstr(stdout, lp, 4096);
            printf("\",\"summary\":{\"plateau\":%s,\"window\":3,\"consecutive_rejects\":%d,\"total_experiments\":%d,\"kept\":%d,\"rejected\":%d},\"entries\":[",
                   plateau?"true":"false", crej, tot, kept, rej);
            for (size_t i = start; i < n; i++) printf("%s%s", i>start?",":"", ents[i].raw);
            puts("]}");
        } else {
            printf("AGY Tune Experiment Ledger (%s)\n  Experiments: %d (keep=%d, reject=%d, consecutive_rejects=%d)\n", lp, tot, kept, rej, crej);
            if (plateau) puts("  [PLATEAU] Last 3 levers rejected; pick a structural lever.");
            for (size_t i = start; i < n; i++) printf("  [%.19s] %-8s %s — %s\n", ents[i].iso, ents[i].verd, ents[i].lev, ents[i].rsn);
        }
        free(ents); return 0;
    }
    fprintf(stderr, "agy-tune ledger: unknown subcommand '%s'\n", argv[0]); return 2;
}

int cmd_check(int argc, char **argv, const char *argv0) {
    const char *ws = NULL, *since = "7d"; bool aj = false, aa = false;
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--workspace") && i+1 < argc) ws = argv[++i];
        else if (!strcmp(argv[i], "--since") && i+1 < argc) since = argv[++i];
        else if (!strcmp(argv[i], "--json")) aj = true;
        else if (!strcmp(argv[i], "--agent")) aa = true;
    }
    char *doc_av[6]; int doc_ac = 0;
    if (ws) { doc_av[doc_ac++] = "--workspace"; doc_av[doc_ac++] = (char *)ws; }
    if (aa) doc_av[doc_ac++] = "--agent"; else if (aj) doc_av[doc_ac++] = "--json";
    char *aud_av[6]; int aud_ac = 0;
    aud_av[aud_ac++] = "--since"; aud_av[aud_ac++] = (char *)since;
    if (aa) aud_av[aud_ac++] = "--agent"; else if (aj) aud_av[aud_ac++] = "--json";
    char *led_av[3]; int led_ac = 0;
    led_av[led_ac++] = "show";
    if (aa) led_av[led_ac++] = "--agent"; else if (aj) led_av[led_ac++] = "--json";
    if (aa || aj) {
        fputs("{\"doctor\":", stdout); cmd_doctor(doc_ac, doc_av, argv0);
        fputs(",\"audit\":", stdout); cmd_audit(aud_ac, aud_av);
        fputs(",\"status\":", stdout); cmd_status(5, aj, aa);
        fputs(",\"ledger\":", stdout); cmd_ledger(led_ac, led_av);
        puts("}");
    } else {
        cmd_doctor(doc_ac, doc_av, argv0); puts("");
        cmd_audit(aud_ac, aud_av); puts("");
        cmd_status(5, false, false); puts("");
        cmd_ledger(led_ac, led_av);
    }
    return 0;
}
