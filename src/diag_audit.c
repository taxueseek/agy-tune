/* agy-tune fast incremental transcript audit: Token Ledger + Latency/Turn Attribution Ledger */
#include "agy_tune.h"

enum { T_READ=0, T_CMD=1, T_EDIT=2, T_WRITE=3, T_GREP=4, T_OTHER=5, T_CNT=6 };
static const char *const T_NAMES[T_CNT] = {"read_file","run_command","edit_file","write_file","grep_search","other"};

typedef struct {
    char conv_id[40], date[12];
    long long mtime, fsize;
    long first_turn_ctx, first_edit_ctx, peak_ctx;
    int has_edit, first_edit_reads, max_par_reads, unb200, span250, reminders;
    int total_cmds, unthrot_cmds, readonly_cmds, denies, clamps, retries, turns, long_imgs, spills, stalls;
    int tool_turns, single_tool_turns, consec_same_tool, solo_ui_turns, cache_drops_gap, cache_drops_other;
    long long in_tok, cache_tok, out_tok, tool_chars[T_CNT];
} SessRow;

static int tool_bucket(const char *nm) {
    for (int i = 0; i < T_OTHER; i++) if (!strcmp(nm, T_NAMES[i])) return i;
    return T_OTHER;
}

static long parse_iso_sec(const char *s) {
    struct tm t; memset(&t, 0, sizeof(t));
    if (sscanf(s, "%d-%d-%dT%d:%d:%d", &t.tm_year, &t.tm_mon, &t.tm_mday, &t.tm_hour, &t.tm_min, &t.tm_sec) != 6) return -1;
    t.tm_year -= 1900; t.tm_mon -= 1; return (long)timegm(&t);
}

static bool has_unthrot(const char *c) {
    if (!(strstr(c,"rg ")||strstr(c,"find ")||strstr(c,"git diff")||strstr(c,"ls "))) return false;
    return !(strstr(c,"| head")||strstr(c,"| tail")||strstr(c,"| wc")||strstr(c," -l")||strstr(c,"--count")||strstr(c,"maxdepth"));
}

static bool is_readonly_shell(const char *c) {
    const char *p = skip_ws(c);
    if (!strncmp(p, "rtk ", 4)) p = skip_ws(p + 4);
    if (strstr(p, " >") || strstr(p, ">>") || strstr(p, " -i")) return false;
    static const char *const RO_PREFS[] = {
        "rg ","grep ","egrep ","fgrep ","find ","ls ","ls\t","cat ","head ","tail ","sed ","awk ","wc ","stat ","file ",
        "git status","git diff","git log","git show","git branch","git ls-files","git rev-parse",NULL
    };
    if (!strcmp(p, "ls")) return true;
    for (int i = 0; RO_PREFS[i]; i++) {
        size_t l = strlen(RO_PREFS[i]);
        if (!strncmp(p, RO_PREFS[i], l)) return true;
    }
    if (!strncmp(p, "git -C ", 7)) {
        const char *q = skip_ws(p + 7);
        while (*q && !isspace((unsigned char)*q)) q++;
        q = skip_ws(q);
        static const char *const GIT_RO[] = {"status","diff","log","show","branch","ls-files","rev-parse",NULL};
        for (int i = 0; GIT_RO[i]; i++) {
            size_t l = strlen(GIT_RO[i]);
            if (!strncmp(q, GIT_RO[i], l) && (!q[l] || isspace((unsigned char)q[l]))) return true;
        }
    }
    return false;
}

static bool analyze_transcript(const char *fp, const char *cid, long long mt, long long sz, SessRow *r) {
    FILE *f = fopen(fp, "r"); if (!f) return false;
    static char io_buf[131072]; setvbuf(f, io_buf, _IOFBF, sizeof(io_buf));
    memset(r, 0, sizeof(*r)); snprintf(r->conv_id, sizeof(r->conv_id), "%.39s", cid); r->mtime = mt; r->fsize = sz;
    size_t lcap = 65536; char *ln = malloc(lcap); if (!ln) { fclose(f); return false; }
    int pend_b[64], ph = 0, pt = 0, nden = 0;
    char pend_p[64][256], den_p[16][256];
    long prev_s = -1, prev_ctx = 0;
    double prev_hit = -1.0;
    char prev_single_tool[48] = "";
    bool saw_checkpoint = false;
    ssize_t llen;
    while ((llen = getline(&ln, &lcap, f)) > 0) {
        if (!r->date[0]) {
            char ts[32] = "";
            if (fast_str(ln, "\"created_at\":", ts, sizeof(ts)) && strlen(ts) >= 10) { memcpy(r->date, ts, 10); r->date[10] = '\0'; }
        }
        if (strstr(ln, "\"CHECKPOINT\"")) {
            saw_checkpoint = true;
            prev_hit = -1.0;
            continue;
        }
        if (strstr(ln, "\"GENERIC\"")) {
            int b = T_OTHER; const char *tp = "";
            if (ph < pt) { b = pend_b[ph]; tp = pend_p[ph]; ph++; }
            const char *cp = strstr(ln, "\"content\":");
            if (cp) { long est = (long)(llen - (cp - ln) - 14); if (est > 0) r->tool_chars[b] += est; }
            if (strstr(ln, "context-guard:")) { r->denies++; if (tp[0] && nden < 16) snprintf(den_p[nden++], 256, "%s", tp); }
            else if (b == T_READ && strstr(ln, "A pre-tool hook changed the arguments")) r->clamps++;
            if (strstr(ln, "output was truncated due to being too long") || strstr(ln, ".system_generated/steps/")) r->spills++;
        } else if (strstr(ln, "\"PLANNER_RESPONSE\"")) {
            r->turns++;
            long it = 0, ct = 0, ot = 0;
            fast_long(ln, "\"input_tokens\":", &it); fast_long(ln, "\"cache_read_tokens\":", &ct); fast_long(ln, "\"output_tokens\":", &ot);
            r->in_tok += it; r->cache_tok += ct; r->out_tok += ot;
            long ctx = it + ct;
            if (ctx > 0 && !r->first_turn_ctx) r->first_turn_ctx = ctx;
            if (ctx > r->peak_ctx) r->peak_ctx = ctx;

            long gap = -1;
            char ts[32] = "";
            if (fast_str(ln, "\"created_at\":", ts, sizeof(ts))) {
                long s = parse_iso_sec(ts);
                if (s >= 0) {
                    if (prev_s >= 0) { gap = s - prev_s; if (gap > 60) r->stalls++; }
                    prev_s = s;
                }
            }
            if (ctx > 0) {
                double hit = (double)ct / (double)ctx;
                if (!saw_checkpoint && prev_ctx >= 25000 && prev_hit >= 0.0 && (prev_hit - hit) > 0.50) {
                    if (gap > 60) r->cache_drops_gap++;
                    else r->cache_drops_other++;
                }
                prev_ctx = ctx; prev_hit = hit;
            }
            saw_checkpoint = false;

            int treads = 0, tcnt = 0; bool tedit = false;
            char first_tool[48] = "";
            ph = pt = 0;
            const char *tcs = strstr(ln, "\"tool_calls\":");
            if (tcs) {
                tcs = skip_ws(tcs + 13);
                if (*tcs == '[') {
                    const char *p = skip_ws(tcs + 1);
                    while (*p && *p != ']') {
                        if (*p == '{') {
                            char tnm[48] = "", path[256] = ""; jval_str(jobj_get(p, "name"), tnm, sizeof(tnm));
                            if (tnm[0]) {
                                tcnt++;
                                if (tcnt == 1) snprintf(first_tool, sizeof(first_tool), "%s", tnm);
                            }
                            const char *ag = jobj_get(p, "args");
                            if (ag && *ag == '{' && (!strcmp(tnm,"read_file")||!strcmp(tnm,"edit_file")||!strcmp(tnm,"write_file")))
                                jval_str(jobj_get(ag, "Path"), path, sizeof(path));
                            if (pt < 64) { pend_b[pt] = tool_bucket(tnm); snprintf(pend_p[pt++], 256, "%s", path); }
                            if (!strcmp(tnm,"edit_file") || !strcmp(tnm,"write_file")) tedit = true;
                            else if (!strcmp(tnm,"read_file")) {
                                treads++; if (!r->has_edit) r->first_edit_reads++;
                                if (path[0]) {
                                    if (ctx >= 120000 && has_ext(path, IMG_EXTS)) r->long_imgs++;
                                    for (int k = 0; k < nden; k++) if (!strcmp(den_p[k], path)) { r->retries++; break; }
                                }
                                long sl = 0, el = 0; bool hs = ag && jval_long(jobj_get(ag,"StartLine"),&sl), he = ag && jval_long(jobj_get(ag,"EndLine"),&el);
                                if (hs && he) { if (el - sl + 1 > DEF_RANGED_MAX_LINES) r->span250++; }
                                else if (path[0] && !has_ext(path, BIN_EXTS)) {
                                    struct stat fst;
                                    if (stat(path, &fst) == 0 && S_ISREG(fst.st_mode) && fst.st_size > 300) {
                                        long fl = 0, fb = 0, clb = 0; scan_file_lb(path, DEF_UNBOUNDED_MAX_LINES, 1000000, 0, &fl, &fb, &clb); if (fl > DEF_UNBOUNDED_MAX_LINES) r->unb200++;
                                    }
                                }
                            } else if (!strcmp(tnm,"run_command")) {
                                r->total_cmds++; char cmd[512] = "";
                                if (ag && jval_str(jobj_get(ag,"CommandLine"), cmd, sizeof(cmd))) {
                                    if (has_unthrot(cmd)) r->unthrot_cmds++;
                                    if (is_readonly_shell(cmd)) r->readonly_cmds++;
                                }
                            }
                        }
                        p = skip_jval(p); if (!p) break; p = skip_ws(p); if (*p == ',') p = skip_ws(p + 1);
                    }
                }
            }
            if (tcnt > 0) {
                r->tool_turns++;
                if (tcnt == 1) {
                    r->single_tool_turns++;
                    if (!strcmp(first_tool, "update_steps") || !strcmp(first_tool, "update_focus")) r->solo_ui_turns++;
                    if (prev_single_tool[0] && !strcmp(prev_single_tool, first_tool)) r->consec_same_tool++;
                    snprintf(prev_single_tool, sizeof(prev_single_tool), "%s", first_tool);
                } else {
                    prev_single_tool[0] = '\0';
                }
            } else {
                prev_single_tool[0] = '\0';
            }
            nden = 0; if (treads > r->max_par_reads) r->max_par_reads = treads;
            if (tedit && !r->has_edit) { r->has_edit = 1; r->first_edit_ctx = ctx; }
        } else if (strstr(ln, "\"SYSTEM_MESSAGE\"")) {
            if (strstr(ln, "work efficiently") || strstr(ln, "Work efficiently")) r->reminders++;
        }
    }
    free(ln); fclose(f); return r->date[0] != '\0';
}

static int cmp_long(const void *a, const void *b) { long x=*(const long*)a, y=*(const long*)b; return (x>y)-(x<y); }
static int cmp_rctx(const void *a, const void *b) { long x=((const SessRow*)a)->first_edit_ctx, y=((const SessRow*)b)->first_edit_ctx; return (y>x)-(y<x); }
static int cmp_rdat(const void *a, const void *b) { int c=strcmp(((const SessRow*)a)->date,((const SessRow*)b)->date); return c?c:strcmp(((const SessRow*)a)->conv_id,((const SessRow*)b)->conv_id); }
static int cmp_rcid(const void *a, const void *b) { return strcmp(((const SessRow*)a)->conv_id, ((const SessRow*)b)->conv_id); }

static void resolve_since_date(const char *raw, char *out, size_t cap) {
    if (!raw || !*raw) { snprintf(out, cap, "2026-01-01"); return; }
    time_t now = time(NULL);
    long days = -1;
    if (!strcasecmp(raw, "today")) days = 0;
    else if (!strcasecmp(raw, "yesterday")) days = 1;
    else {
        char *ep = NULL;
        long n = strtol(raw, &ep, 10);
        if (ep > raw && n >= 0 && ep[0] && !ep[1]) {
            if (ep[0] == 'd' || ep[0] == 'D') days = n;
            else if (ep[0] == 'w' || ep[0] == 'W') days = n * 7;
        }
    }
    if (days >= 0) {
        time_t t = now - (time_t)days * 86400;
        struct tm tm_v;
        if (localtime_r(&t, &tm_v)) {
            strftime(out, cap, "%Y-%m-%d", &tm_v);
            return;
        }
    }
    snprintf(out, cap, "%s", raw);
}

typedef struct { int clamp, deny, dedup, legacy; long long bytes, lines; } GuardEventStats;

static void audit_events_since(const char *since, GuardEventStats *st) {
    memset(st, 0, sizeof(*st));
    char sd[4096]; get_state_dir(sd, sizeof(sd), false); if (!sd[0]) return;
    const char *names[] = {"events.jsonl", "events.previous.jsonl", NULL};
    for (int i = 0; names[i]; i++) {
        char ep[4200]; join_path(ep, sizeof(ep), sd, names[i]);
        FILE *f = fopen(ep, "r"); if (!f) continue;
        char *ln = NULL; size_t cap = 0; ssize_t nr;
        while ((nr = getline(&ln, &cap, f)) > 0) {
            (void)nr;
            char act[24] = "";
            if (!fast_str(ln, "\"action\":", act, sizeof(act))) continue;
            int kind = !strcmp(act, "clamp") ? 0 : !strcmp(act, "deny") ? 1 : !strcmp(act, "dedup") ? 2 : -1;
            if (kind < 0) continue;
            long ts = 0;
            if (!fast_long(ln, "\"ts\":", &ts)) continue;
            time_t tt = (time_t)ts; struct tm tv;
            if (!localtime_r(&tt, &tv)) continue;
            char d[16]; strftime(d, sizeof(d), "%Y-%m-%d", &tv);
            if (strcmp(d, since) < 0) continue;
            long b = 0, l = 0; bool hb = fast_long(ln, "\"bytes\":", &b);
            fast_long(ln, "\"lines\":", &l);
            if (kind == 0) st->clamp++; else if (kind == 1) st->deny++; else st->dedup++;
            if (hb) { st->bytes += b; st->lines += l; } else st->legacy++;
        }
        free(ln); fclose(f);
    }
}

int cmd_audit(int argc, char **argv) {
    const char *since_raw = "2026-01-01"; int top = 8; bool aj = false, aa = false;
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i],"--since") && i+1<argc) since_raw = argv[++i];
        else if (!strcmp(argv[i],"--top") && i+1<argc) top = atoi(argv[++i]);
        else if (!strcmp(argv[i],"--json")) aj = true;
        else if (!strcmp(argv[i],"--agent")) aa = true;
    }
    char since[32];
    resolve_since_date(since_raw, since, sizeof(since));
    char gdir[4096], bdir[4200], cfile[4160];
    get_gemini_home(gdir, sizeof(gdir));
    snprintf(bdir, sizeof(bdir), "%s/%s/brain", gdir, get_app_data_dir(gdir));
    snprintf(cfile, sizeof(cfile), "%s/.agy-tune-audit-cache.bin", bdir);

    SessRow *cached = NULL; size_t ccnt = 0;
    FILE *cf = fopen(cfile, "rb");
    if (cf) {
        uint32_t mag = 0, cnt = 0;
        if (fread(&mag, 4, 1, cf) == 1 && mag == AUDIT_CACHE_MAGIC && fread(&cnt, 4, 1, cf) == 1 && cnt < 50000) {
            cached = malloc(cnt * sizeof(SessRow));
            if (cached && fread(cached, sizeof(SessRow), cnt, cf) == cnt) ccnt = cnt;
            else { free(cached); cached = NULL; }
        }
        fclose(cf);
    }

    size_t rcap = 128, rcnt = 0, acap = 128, acnt = 0;
    SessRow *rows = malloc(rcap * sizeof(SessRow)), *all_valid = malloc(acap * sizeof(SessRow));
    bool dirty_cache = false;
    DIR *dp = opendir(bdir);
    if (dp) {
        struct dirent *de;
        while ((de = readdir(dp))) {
            if (de->d_name[0] == '.') continue;
            char tp[4200]; snprintf(tp, sizeof(tp), "%s/%s/.system_generated/logs/transcript.jsonl", bdir, de->d_name);
            char tpf[4200]; snprintf(tpf, sizeof(tpf), "%s/%s/.system_generated/logs/transcript_full.jsonl", bdir, de->d_name);
            struct stat st;
            if (stat(tpf, &st) == 0) snprintf(tp, sizeof(tp), "%s", tpf);
            else if (stat(tp, &st) != 0) continue;
            SessRow cur, key; memset(&key, 0, sizeof(key)); snprintf(key.conv_id, sizeof(key.conv_id), "%.39s", de->d_name);
            SessRow *hit = cached ? bsearch(&key, cached, ccnt, sizeof(SessRow), cmp_rcid) : NULL;
            bool ok = false;
            if (hit && hit->mtime == (long long)st.st_mtime && hit->fsize == (long long)st.st_size) { cur = *hit; ok = true; }
            else { ok = analyze_transcript(tp, de->d_name, (long long)st.st_mtime, (long long)st.st_size, &cur); dirty_cache = true; }
            if (ok) {
                if (acnt == acap) { acap *= 2; all_valid = realloc(all_valid, acap * sizeof(SessRow)); }
                all_valid[acnt++] = cur;
                if (strcmp(cur.date, since) >= 0) {
                    if (rcnt == rcap) { rcap *= 2; rows = realloc(rows, rcap * sizeof(SessRow)); }
                    rows[rcnt++] = cur;
                }
            }
        }
        closedir(dp);
    }
    if (dirty_cache && acnt > 0) {
        qsort(all_valid, acnt, sizeof(SessRow), cmp_rcid);
        char tmpc[4180]; snprintf(tmpc, sizeof(tmpc), "%s.tmp.%d", cfile, (int)getpid());
        FILE *wf = fopen(tmpc, "wb");
        if (wf) { uint32_t mag = AUDIT_CACHE_MAGIC, cnt = (uint32_t)acnt; fwrite(&mag,4,1,wf); fwrite(&cnt,4,1,wf); fwrite(all_valid,sizeof(SessRow),acnt,wf); fclose(wf); rename(tmpc, cfile); }
    }
    free(cached); free(all_valid);

    SessRow *coding = malloc((rcnt+1)*sizeof(SessRow)); long *ctxs = malloc((rcnt+1)*sizeof(long)), *ft = malloc((rcnt+1)*sizeof(long));
    size_t ncod = 0, nft = 0; long long s_in=0, s_ca=0, s_out=0, tch[T_CNT]={0}, tot_c=0;
    int par3=0, unb=0, sp250=0, rem=0, tcmd=0, ucmd=0, rcmd=0, gden=0, gclm=0, gret=0, limg=0, spl=0, stl=0;
    int tturns=0, sturns=0, csame=0, sui=0, cd_gap=0, cd_oth=0;
    for (size_t i = 0; i < rcnt; i++) {
        SessRow *r = &rows[i];
        if (r->first_turn_ctx > 0) ft[nft++] = r->first_turn_ctx;
        if (r->has_edit) { coding[ncod] = *r; ctxs[ncod++] = r->first_edit_ctx; if (r->max_par_reads > 3) par3++; }
        unb+=r->unb200; sp250+=r->span250; rem+=r->reminders; tcmd+=r->total_cmds; ucmd+=r->unthrot_cmds; rcmd+=r->readonly_cmds;
        gden+=r->denies; gclm+=r->clamps; gret+=r->retries; limg+=r->long_imgs; spl+=r->spills; stl+=r->stalls;
        tturns+=r->tool_turns; sturns+=r->single_tool_turns; csame+=r->consec_same_tool; sui+=r->solo_ui_turns;
        cd_gap+=r->cache_drops_gap; cd_oth+=r->cache_drops_other;
        s_in+=r->in_tok; s_ca+=r->cache_tok; s_out+=r->out_tok;
        for (int b = 0; b < T_CNT; b++) { tch[b] += r->tool_chars[b]; tot_c += r->tool_chars[b]; }
    }
    qsort(ctxs, ncod, sizeof(long), cmp_long); qsort(ft, nft, sizeof(long), cmp_long);
    long ft_med = nft ? ft[nft/2] : 0, fe_med = ncod ? ctxs[ncod/2] : 0, fe_max = ncod ? ctxs[ncod-1] : 0;
    long long sc = 0; for (size_t i = 0; i < ncod; i++) sc += ctxs[i];
    long fe_avg = ncod ? (long)(sc / (long long)ncod) : 0;
    long fe_p90 = ncod ? ctxs[(size_t)(ncod*0.9) < ncod ? (size_t)(ncod*0.9) : ncod-1] : 0;
    bool ht = ncod >= 2; long em = 0, rm = 0; double dpct = 0.0; size_t en = 0, rn = 0;
    if (ht) {
        qsort(coding, ncod, sizeof(SessRow), cmp_rdat);
        size_t mid = ncod/2; en = mid; rn = ncod - mid;
        long *ec = malloc(en*sizeof(long)), *rc = malloc(rn*sizeof(long));
        for (size_t i=0;i<en;i++) ec[i]=coding[i].first_edit_ctx;
        for (size_t i=0;i<rn;i++) rc[i]=coding[mid+i].first_edit_ctx;
        qsort(ec,en,sizeof(long),cmp_long); qsort(rc,rn,sizeof(long),cmp_long);
        em = ec[en/2]; rm = rc[rn/2]; dpct = em ? (double)(rm-em)*100.0/(double)em : 0.0; free(ec); free(rc);
    }
    qsort(coding, ncod, sizeof(SessRow), cmp_rctx);
    double cpct = (s_in+s_ca) ? (double)s_ca*100.0/(double)(s_in+s_ca) : 0.0;
    double single_pct = tturns ? (double)sturns*100.0/(double)tturns : 0.0;
    double ro_pct = tcmd ? (double)rcmd*100.0/(double)tcmd : 0.0;
    GuardEventStats evs; audit_events_since(since, &evs);
    long long saved = evs.bytes / 4, quota = (long long)((double)s_in+0.1*(double)s_ca+5.0*(double)s_out);

    if (aa || aj) {
        printf("{\"since\":\"%s\",\"total_sessions\":%zu,\"coding_sessions\":%zu,\"first_turn_ctx_median\":%ld,\"first_edit_ctx_avg\":%ld,\"first_edit_ctx_median\":%ld,\"first_edit_ctx_p90\":%ld,", since, rcnt, ncod, ft_med, fe_avg, fe_med, fe_p90);
        if (ht) printf("\"trend\":{\"earlier_sessions\":%zu,\"recent_sessions\":%zu,\"earlier_first_edit_median\":%ld,\"recent_first_edit_median\":%ld,\"delta_pct\":%.1f},", en, rn, em, rm, dpct);
        else fputs("\"trend\":null,", stdout);
        printf("\"parallel_gt3_sessions\":%d,\"unbounded_gt200_reads\":%d,\"oversized_gt250_slices\":%d,\"work_efficiently_reminders\":%d,\"total_cmds\":%d,\"unthrottled_cmds\":%d,\"guard_denies\":%d,\"guard_clamps\":%d,\"guard_retries\":%d,\"est_guard_saved_tokens\":%lld,\"guard_events\":{\"clamp\":%d,\"deny\":%d,\"dedup\":%d,\"saved_bytes\":%lld,\"saved_lines\":%lld,\"saved_tokens_est\":%lld,\"legacy\":%d},\"cache_hit_pct\":%.1f,\"est_billable_quota\":%lld,\"long_ctx_image_reads\":%d,\"output_spills\":%d,\"stalls_gt60s\":%d,"
               "\"latency_ledger\":{\"tool_turns\":%d,\"single_tool_turns\":%d,\"single_tool_turn_pct\":%.1f,\"consecutive_same_tool_turns\":%d,\"readonly_cmds\":%d,\"readonly_shell_pct\":%.1f,\"solo_ui_turns\":%d,\"cache_drops_gap\":%d,\"cache_drops_other\":%d},"
               "\"tool_output_share_pct\":{",
               par3, unb, sp250, rem, tcmd, ucmd, gden, gclm, gret, saved, evs.clamp, evs.deny, evs.dedup, evs.bytes, evs.lines, saved, evs.legacy, cpct, quota, limg, spl, stl,
               tturns, sturns, single_pct, csame, rcmd, ro_pct, sui, cd_gap, cd_oth);
        for (int b=0;b<T_CNT;b++) printf("%s\"%s\":%.1f", b?",":"", T_NAMES[b], tot_c?(double)tch[b]*100.0/(double)tot_c:0.0);
        fputs("},\"top_sessions\":[", stdout);
        int lim = (int)ncod < (aa?5:top) ? (int)ncod : (aa?5:top);
        for (int i=0;i<lim;i++) { SessRow *r=&coding[i]; printf("%s{\"date\":\"%s\",\"conv_id\":\"%.8s\",\"first_turn_ctx\":%ld,\"first_edit_ctx\":%ld,\"peak_ctx\":%ld,\"unthrottled_cmds\":%d}", i?",":"", r->date, r->conv_id, r->first_turn_ctx, r->first_edit_ctx, r->peak_ctx, r->unthrot_cmds); }
        puts("]}");
    } else {
        printf("Since %s: total=%zu, coding=%zu\n", since, rcnt, ncod);
        if (rcnt) {
            printf("  First-turn base ctx (StaticPrefix est): median=%.1fk\n", ft_med/1000.0);
            if (ncod) {
                printf("  First-edit ctx: avg=%.1fk, median=%.1fk, p90=%.1fk, max=%.1fk\n", fe_avg/1000.0, fe_med/1000.0, fe_p90/1000.0, fe_max/1000.0);
                printf("  Sessions >3 parallel read_file: %d/%zu (%.1f%%)\n", par3, ncod, par3*100.0/(double)ncod);
            }
            printf("  Unbounded >%dL text reads: %d, Oversized >%dL slices: %d\n", DEF_UNBOUNDED_MAX_LINES, unb, DEF_RANGED_MAX_LINES, sp250);
            printf("  Commands: %d total, %d unthrottled, %d read-only (%.1f%%); work_efficiently reminders: %d\n", tcmd, ucmd, rcmd, ro_pct, rem);
            printf("  Latency & turns: single-tool=%.1f%% (%d/%d), consec-same-tool=%d, solo-UI=%d, cache-drops(gap>60s=%d, fast=%d)\n",
                   single_pct, sturns, tturns, csame, sui, cd_gap, cd_oth);
            printf("  context-guard transcript hits: clamps=%d, denies=%d, same-file retries=%d\n", gclm, gden, gret);
            printf("  context-guard events (since %s): clamp=%d, deny=%d, dedup=%d, saved~%.1fk tokens (%.1f KB, %lld lines; %d legacy without byte accounting)\n", since, evs.clamp, evs.deny, evs.dedup, saved/1000.0, evs.bytes/1024.0, evs.lines, evs.legacy);
            printf("  Cache & Quota: cache_hit=%.1f%%, stalls(>60s)=%d, long_ctx_imgs=%d, spills=%d, est_quota~%.2fM eq\n", cpct, stl, limg, spl, (double)quota/1e6);
            if (ht) printf("  Period trend (first-edit median): earlier(%zu)=%.1fk -> recent(%zu)=%.1fk (%+.1f%%)\n", en, em/1000.0, rn, rm/1000.0, dpct);
            if (ncod && top > 0) {
                printf("\nTop %d coding sessions by first-edit ctx:\n", top);
                int lim = (int)ncod < top ? (int)ncod : top;
                for (int i=0;i<lim;i++) { SessRow *r=&coding[i]; printf("  %s %.8s base=%.1fk ctx=%.1fk peak=%.1fk reads=%d parMax=%d unthrotCmd=%d unb300=%d span400=%d\n", r->date, r->conv_id, r->first_turn_ctx/1000.0, r->first_edit_ctx/1000.0, r->peak_ctx/1000.0, r->first_edit_reads, r->max_par_reads, r->unthrot_cmds, r->unb200, r->span250); }
            }
        }
    }
    free(rows); free(coding); free(ctxs); free(ft); return 0;
}
