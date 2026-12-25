/* agy-tune native environment doctor: prefix, coexistence/conflict, stale disabled MCP, Antigravity storage, Skill ROI */
#include "agy_tune.h"

typedef struct { char sev[8], cat[16], risk[16], msg[256], fix[256]; int tok, ms; } Finding;
typedef struct { char name[96], src[64], real[512]; int tok, bytes; } SkillEnt;
typedef struct { char name[96], kind[24], kept[64], dup[64]; int tok; } DupSkill;
typedef struct { char path[512]; int boost, rit, scaf, sub, tok; } FlagRule;
typedef struct { char surface[16], server_dir[128], plugin_id[64], path[512]; long long bytes; int files; } StaleMcp;
typedef struct { char path[4160]; long long mtime, sz; } LogF;

static int count_word_ci(const char *s, const char *w, bool cs) {
    size_t wl = strlen(w); int cnt = 0;
    for (const char *p = s; *p; p++) {
        bool match = cs ? !strncmp(p, w, wl) : !strncasecmp(p, w, wl);
        if (match) {
            bool lb = (p == s) || !is_wch(p[-1]);
            bool rb = !p[wl] || !is_wch(p[wl]);
            if (lb && rb) { cnt++; p += wl - 1; }
        }
    }
    return cnt;
}

static int count_substr_ci(const char *s, const char *sub) {
    size_t sl = strlen(sub); int cnt = 0;
    for (const char *p = s; *p; p++) {
        if (!strncasecmp(p, sub, sl)) { cnt++; p += sl - 1; }
    }
    return cnt;
}

static void add_finding(Finding *fs, int *nf, int cap, const char *sev, const char *cat, const char *msg, const char *fix, int tok, int ms, const char *risk) {
    if (*nf >= cap) return;
    Finding *f = &fs[(*nf)++];
    snprintf(f->sev, sizeof(f->sev), "%s", sev); snprintf(f->cat, sizeof(f->cat), "%s", cat);
    snprintf(f->risk, sizeof(f->risk), "%s", risk); snprintf(f->msg, sizeof(f->msg), "%s", msg);
    snprintf(f->fix, sizeof(f->fix), "%s", fix); f->tok = tok; f->ms = ms;
}

static int sev_rank(const char *s) { return !strcmp(s,"HIGH")?0 : !strcmp(s,"MEDIUM")?1 : 2; }
static int cmp_finding(const void *a, const void *b) {
    const Finding *x = a, *y = b;
    int r = sev_rank(x->sev) - sev_rank(y->sev); if (r) return r;
    if (x->tok != y->tok) return y->tok - x->tok;
    return y->ms - x->ms;
}
static int cmp_skill_tok(const void *a, const void *b) { return ((const SkillEnt*)b)->tok - ((const SkillEnt*)a)->tok; }
static int cmp_logf(const void *a, const void *b) { long long d = ((const LogF*)b)->mtime - ((const LogF*)a)->mtime; return (d>0)-(d<0); }

static void sum_dir_bytes(const char *dir, int depth, long long *bytes, int *files) {
    if (depth > 4) return;
    DIR *dp = opendir(dir); if (!dp) return;
    struct dirent *de;
    while ((de = readdir(dp))) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        char fp[4480]; join_path(fp, sizeof(fp), dir, de->d_name);
        struct stat st;
        if (lstat(fp, &st) != 0) continue;
        if (S_ISREG(st.st_mode)) { (*bytes) += (long long)st.st_size; (*files)++; }
        else if (S_ISDIR(st.st_mode)) sum_dir_bytes(fp, depth + 1, bytes, files);
    }
    closedir(dp);
}

static time_t newest_src_mtime(const char *proot) {
    time_t best = 0;
    char sdir[4160]; join_path(sdir, sizeof(sdir), proot, "src");
    DIR *dp = opendir(sdir);
    if (dp) {
        struct dirent *de;
        while ((de = readdir(dp))) {
            size_t l = strlen(de->d_name);
            if (l > 2 && (!strcmp(de->d_name + l - 2, ".c") || !strcmp(de->d_name + l - 2, ".h"))) {
                char fp[4300]; join_path(fp, sizeof(fp), sdir, de->d_name);
                struct stat st;
                if (stat(fp, &st) == 0 && st.st_mtime > best) best = st.st_mtime;
            }
        }
        closedir(dp);
    }
    if (best == 0) {
        char leg[4160]; join_path(leg, sizeof(leg), proot, "scripts/context_guard.c");
        struct stat st; if (stat(leg, &st) == 0) best = st.st_mtime;
    }
    return best;
}

static void scan_skills_rec(const char *root, const char *lbl, int depth,
                            char seen_dirs[][512], int *nsd,
                            SkillEnt *items, int *ni, int max_i,
                            DupSkill *dups, int *nd, int max_d) {
    char rp[PATH_MAX]; if (!realpath(root, rp)) return;
    for (int i = 0; i < *nsd; i++) if (!strcmp(seen_dirs[i], rp)) return;
    if (*nsd < 512) snprintf(seen_dirs[(*nsd)++], 512, "%s", rp);
    char md[4160]; join_path(md, sizeof(md), root, "SKILL.md");
    struct stat st;
    if (stat(md, &st) == 0 && S_ISREG(st.st_mode)) {
        char *txt = read_file_all(md, 16384, NULL); if (!txt) return;
        char fm[4096] = "", name[96] = "", desc[1024] = "";
        if (!strncmp(txt, "---", 3)) {
            const char *s = strchr(txt + 3, '\n');
            const char *e = s ? strstr(s, "\n---") : NULL;
            if (s && e) { size_t l = (size_t)(e - s - 1); if (l >= sizeof(fm)) l = sizeof(fm)-1; memcpy(fm, s+1, l); fm[l] = '\0'; }
        }
        if (!fm[0]) snprintf(fm, sizeof(fm), "%.400s", txt);
        free(txt);
        for (char *ln = fm; ln && *ln; ) {
            char *nl = strchr(ln, '\n'); size_t ll = nl ? (size_t)(nl - ln) : strlen(ln);
            if (!strncmp(ln, "name:", 5) && !name[0]) {
                const char *v = ln + 5; while (v < ln + ll && (*v==' '||*v=='\t'||*v=='"'||*v=='\'')) v++;
                size_t k = 0; while (v < ln + ll && *v!='"' && *v!='\'' && *v!='\r' && k+1 < sizeof(name)) name[k++] = *v++;
                while (k > 0 && isspace((unsigned char)name[k-1])) k--; name[k] = '\0';
            } else if (!strncmp(ln, "description:", 12) && !desc[0]) {
                const char *v = ln + 12; while (v < ln + ll && (*v==' '||*v=='\t')) v++;
                size_t dp = 0;
                if (*v != '>' && *v != '|') { while (v < ln + ll && dp+1 < sizeof(desc)) desc[dp++] = *v++; }
                char *nx = nl ? nl + 1 : NULL;
                while (nx && *nx && (*nx == ' ' || *nx == '\t')) {
                    char *nnl = strchr(nx, '\n'); size_t nll = nnl ? (size_t)(nnl - nx) : strlen(nx);
                    const char *q = nx; while (q < nx + nll && (*q==' '||*q=='\t')) q++;
                    if (dp && dp+1 < sizeof(desc)) desc[dp++] = ' ';
                    while (q < nx + nll && *q!='\r' && dp+1 < sizeof(desc)) desc[dp++] = *q++;
                    nx = nnl ? nnl + 1 : NULL;
                }
                desc[dp] = '\0';
            }
            ln = nl ? nl + 1 : NULL;
        }
        if (!name[0]) snprintf(name, sizeof(name), "%s", base_name(root));
        char ent[2048]; snprintf(ent, sizeof(ent), "- %s (%s): %s", name, md, desc);
        int tok = est_tokens_str(ent);
        char mdrp[PATH_MAX]; if (!realpath(md, mdrp)) snprintf(mdrp, sizeof(mdrp), "%s", md);
        int dup_i = -1;
        for (int i = 0; i < *ni; i++) if (!strcmp(items[i].name, name)) { dup_i = i; break; }
        if (dup_i >= 0) {
            if (*nd < max_d) {
                DupSkill *d = &dups[(*nd)++];
                snprintf(d->name, sizeof(d->name), "%s", name);
                snprintf(d->kind, sizeof(d->kind), "%s", !strcmp(items[dup_i].real, mdrp) ? "symlink_same_target" : "name_collision");
                snprintf(d->kept, sizeof(d->kept), "%s", items[dup_i].src);
                snprintf(d->dup, sizeof(d->dup), "%s", lbl); d->tok = tok;
            }
        } else if (*ni < max_i) {
            SkillEnt *it = &items[(*ni)++];
            snprintf(it->name, sizeof(it->name), "%s", name); snprintf(it->src, sizeof(it->src), "%s", lbl);
            snprintf(it->real, sizeof(it->real), "%s", mdrp); it->tok = tok; it->bytes = (int)strlen(ent);
        }
        return;
    }
    if (depth >= 2) return;
    DIR *dp = opendir(root); if (!dp) return;
    char names[256][128]; int nc = 0; struct dirent *de;
    while ((de = readdir(dp)) && nc < 256) {
        if (de->d_name[0] == '.' || !strcmp(de->d_name, "node_modules")) continue;
        snprintf(names[nc++], 128, "%s", de->d_name);
    }
    closedir(dp);
    for (int i = 0; i < nc - 1; i++) for (int j = i + 1; j < nc; j++) if (strcmp(names[i], names[j]) > 0) { char t[128]; memcpy(t, names[i], 128); memcpy(names[i], names[j], 128); memcpy(names[j], t, 128); }
    for (int i = 0; i < nc; i++) {
        char sub[4160]; join_path(sub, sizeof(sub), root, names[i]);
        if (stat(sub, &st) == 0 && S_ISDIR(st.st_mode))
            scan_skills_rec(sub, lbl, depth + 1, seen_dirs, nsd, items, ni, max_i, dups, nd, max_d);
    }
}

typedef struct {
    int zc, lc, tl_cnt, tl_large, tl_stale, brain_dirs, stale_60d, conv_files;
    long long lbytes, tl_bytes, tl_max, conv_db_bytes, transcript_bytes, conv_bytes, precompact_bytes;
} StorageStats;

static void sum_flat_dir(const char *dir, long long *bytes, int *files) {
    DIR *dp = opendir(dir); if (!dp) return;
    struct dirent *de;
    while ((de = readdir(dp))) {
        if (de->d_name[0] == '.') continue;
        char fp[4480]; join_path(fp, sizeof(fp), dir, de->d_name);
        struct stat st;
        if (stat(fp, &st) == 0 && S_ISREG(st.st_mode)) {
            if (bytes) (*bytes) += (long long)st.st_size;
            if (files) (*files)++;
        }
    }
    closedir(dp);
}

static void scan_storage_stats(const char *gh, const char *appdir, StorageStats *s) {
    memset(s, 0, sizeof(*s));
    time_t now = time(NULL);
    time_t stale_7d = now - 7 * 86400;
    time_t stale_60d = now - 60 * 86400;
    char cdir[4224], ldir[4224], bdir[4224], dbp[4224], convd[4224], precd[4224];
    snprintf(cdir, sizeof(cdir), "%s/%s/crashes", gh, appdir);
    snprintf(ldir, sizeof(ldir), "%s/%s/log", gh, appdir);
    snprintf(bdir, sizeof(bdir), "%s/%s/brain", gh, appdir);
    snprintf(dbp, sizeof(dbp), "%s/%s/conversation_summaries.db", gh, appdir);
    snprintf(convd, sizeof(convd), "%s/%s/conversations", gh, appdir);
    snprintf(precd, sizeof(precd), "%s/%s/conversations_precompact", gh, appdir);
    struct stat dbst;
    if (stat(dbp, &dbst) == 0 && S_ISREG(dbst.st_mode)) s->conv_db_bytes = (long long)dbst.st_size;
    sum_flat_dir(convd, &s->conv_bytes, &s->conv_files);
    sum_flat_dir(precd, &s->precompact_bytes, NULL);

    DIR *dp = opendir(cdir);
    if (dp) {
        struct dirent *de;
        while ((de = readdir(dp))) {
            size_t l = strlen(de->d_name);
            if (l > 4 && !strcmp(de->d_name + l - 4, ".log")) {
                char fp[4224]; join_path(fp, sizeof(fp), cdir, de->d_name); struct stat st;
                if (stat(fp, &st) == 0 && S_ISREG(st.st_mode) && st.st_size == 0) s->zc++;
            }
        }
        closedir(dp);
    }
    dp = opendir(ldir);
    if (dp) {
        struct dirent *de;
        while ((de = readdir(dp))) {
            size_t l = strlen(de->d_name);
            if (!strncmp(de->d_name, "cli-", 4) && l > 4 && !strcmp(de->d_name + l - 4, ".log")) {
                char fp[4224]; join_path(fp, sizeof(fp), ldir, de->d_name); struct stat st;
                if (stat(fp, &st) == 0 && S_ISREG(st.st_mode)) { s->lc++; s->lbytes += (long long)st.st_size; }
            }
        }
        closedir(dp);
    }
    dp = opendir(bdir);
    if (dp) {
        struct dirent *de;
        while ((de = readdir(dp))) {
            if (de->d_name[0] == '.') continue;
            char sdir[4352]; snprintf(sdir, sizeof(sdir), "%s/%s", bdir, de->d_name);
            struct stat dst;
            if (stat(sdir, &dst) != 0 || !S_ISDIR(dst.st_mode)) continue;
            s->brain_dirs++;
            time_t latest_mt = dst.st_mtime;
            char tp1[4480], tp2[4480];
            snprintf(tp1, sizeof(tp1), "%s/.system_generated/logs/transcript.jsonl", sdir);
            snprintf(tp2, sizeof(tp2), "%s/.system_generated/logs/transcript_full.jsonl", sdir);
            struct stat tst;
            if (stat(tp1, &tst) == 0 && S_ISREG(tst.st_mode)) { s->transcript_bytes += (long long)tst.st_size; if (tst.st_mtime > latest_mt) latest_mt = tst.st_mtime; }
            if (stat(tp2, &tst) == 0 && S_ISREG(tst.st_mode)) { s->transcript_bytes += (long long)tst.st_size; if (tst.st_mtime > latest_mt) latest_mt = tst.st_mtime; }
            if (latest_mt < stale_60d) s->stale_60d++;

            char tdir[4352]; snprintf(tdir, sizeof(tdir), "%s/.system_generated/tasks", sdir);
            DIR *tdp = opendir(tdir);
            if (!tdp) continue;
            struct dirent *tde;
            while ((tde = readdir(tdp))) {
                size_t l = strlen(tde->d_name);
                if (!strncmp(tde->d_name, "task-", 5) && l > 9 && !strcmp(tde->d_name + l - 4, ".log")) {
                    char fp[4480]; snprintf(fp, sizeof(fp), "%s/%s", tdir, tde->d_name); struct stat st;
                    if (stat(fp, &st) == 0 && S_ISREG(st.st_mode)) {
                        long long sz = (long long)st.st_size;
                        s->tl_cnt++; s->tl_bytes += sz;
                        if (sz > s->tl_max) s->tl_max = sz;
                        if (sz >= 10LL * 1024 * 1024) {
                            s->tl_large++;
                            if (st.st_mtime < stale_7d) s->tl_stale++;
                        }
                    }
                }
            }
            closedir(tdp);
        }
        closedir(dp);
    }
}

static void print_storage_json_obj(const char *appdir, const StorageStats *ss) {
    printf("{\"app_dir\":\"%s\",\"conversations_files\":%d,\"conversations_bytes\":%lld,\"precompact_bytes\":%lld,"
           "\"conversation_db_bytes\":%lld,\"brain_sessions\":%d,\"stale_sessions_60d\":%d,\"transcript_bytes\":%lld,"
           "\"task_log_files\":%d,\"task_log_bytes\":%lld,\"max_task_log_bytes\":%lld,\"large_task_logs\":%d,\"stale_large_task_logs_7d\":%d,"
           "\"cli_log_files\":%d,\"cli_log_bytes\":%lld,\"zero_byte_crashes\":%d}",
           appdir, ss->conv_files, ss->conv_bytes, ss->precompact_bytes,
           ss->conv_db_bytes, ss->brain_dirs, ss->stale_60d, ss->transcript_bytes,
           ss->tl_cnt, ss->tl_bytes, ss->tl_max, ss->tl_large, ss->tl_stale, ss->lc, ss->lbytes, ss->zc);
}

static void print_storage_human(const char *appdir, const StorageStats *ss) {
    printf("AGY Tune Storage Report (%s)\n"
           "============================================================\n"
           "Conversations   : %d files (%.1f MB; precompact backups %.1f MB), DB %.1f MB\n"
           "Brain sessions  : %d dirs (%d stale >60d), transcripts %.1f MB\n"
           "Task logs       : %d files (%.1f MB, max %.1f MB, >=10MB: %d, stale >7d: %d)\n"
           "CLI & crashes   : %d logs (%.1f MB), %d empty crash logs\n",
           appdir, ss->conv_files, (double)ss->conv_bytes/(1024.0*1024.0), (double)ss->precompact_bytes/(1024.0*1024.0),
           (double)ss->conv_db_bytes/(1024.0*1024.0),
           ss->brain_dirs, ss->stale_60d, (double)ss->transcript_bytes/(1024.0*1024.0),
           ss->tl_cnt, (double)ss->tl_bytes/(1024.0*1024.0), (double)ss->tl_max/(1024.0*1024.0), ss->tl_large, ss->tl_stale,
           ss->lc, (double)ss->lbytes/(1024.0*1024.0), ss->zc);
    if (ss->conv_bytes >= 500LL * 1024 * 1024 || ss->stale_60d >= 50)
        puts("Next (CLI 1.6+) : run 'agy conversations compact --dry-run' or 'agy conversations clean --older-than 60d --dry-run'.");
    if (ss->tl_stale > 0 || ss->zc >= 5 || ss->lc > 30)
        puts("Next (safe log) : run 'agy-tune doctor --clean-safe' to reclaim safe stale logs.");
}

int cmd_doctor(int argc, char **argv, const char *argv0) {
    char ws[4096] = ""; const char *surf_arg = NULL;
    bool clean_safe = false, skill_roi = false, storage_only = false, aj = false, aa = false; int roi_days = 30;
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--workspace") && i+1 < argc) snprintf(ws, sizeof(ws), "%s", argv[++i]);
        else if (!strcmp(argv[i], "--surface") && i+1 < argc) surf_arg = argv[++i];
        else if (!strcmp(argv[i], "--clean-safe")) clean_safe = true;
        else if (!strcmp(argv[i], "--skill-roi")) skill_roi = true;
        else if (!strcmp(argv[i], "--storage")) storage_only = true;
        else if (!strcmp(argv[i], "--days") && i+1 < argc) { int d = atoi(argv[++i]); if (d > 0) roi_days = d; }
        else if (!strcmp(argv[i], "--json")) aj = true;
        else if (!strcmp(argv[i], "--agent")) aa = true;
    }
    if (!ws[0]) { if (!getcwd(ws, sizeof(ws))) ws[0] = '\0'; }
    const char *hm = getenv("HOME"); if (!hm) hm = "";
    const char *ahe = getenv("AGY_AGENTS_HOME");
    char gh[4096], ah[4096], proot[4096] = ".";
    get_gemini_home(gh, sizeof(gh));
    bool all_surfaces = surf_arg && !strcasecmp(surf_arg, "all");
    const char *appdir = get_app_data_dir(gh);
    if (surf_arg && !all_surfaces) {
        if (!strcasecmp(surf_arg, "cli") || !strcmp(surf_arg, "antigravity-cli")) appdir = "antigravity-cli";
        else if (!strcasecmp(surf_arg, "app") || !strcasecmp(surf_arg, "desktop") || !strcmp(surf_arg, "antigravity")) appdir = "antigravity";
        else if (!strcasecmp(surf_arg, "ide") || !strcmp(surf_arg, "antigravity-ide")) appdir = "antigravity-ide";
        else appdir = surf_arg;
    }
    if (ahe && *ahe) snprintf(ah, sizeof(ah), "%s", ahe); else snprintf(ah, sizeof(ah), "%s/.agents", hm);
    if (argv0 && realpath(argv0, proot)) {
        char *s1 = strrchr(proot, '/'); if (s1) { *s1 = '\0'; char *s2 = strrchr(proot, '/'); if (s2) *s2 = '\0'; }
    }

    if (storage_only) {
        if (all_surfaces) {
            static const char *const ALL_SURFS[] = {"antigravity-cli", "antigravity", "antigravity-ide", NULL};
            if (aj || aa) fputs("{\"surfaces\":[", stdout);
            int printed = 0;
            for (int i = 0; ALL_SURFS[i]; i++) {
                char sp[4224]; join_path(sp, sizeof(sp), gh, ALL_SURFS[i]);
                struct stat st; if (stat(sp, &st) != 0 || !S_ISDIR(st.st_mode)) continue;
                StorageStats ss; scan_storage_stats(gh, ALL_SURFS[i], &ss);
                if (aj || aa) { if (printed++) putchar(','); print_storage_json_obj(ALL_SURFS[i], &ss); }
                else { if (printed++) puts(""); print_storage_human(ALL_SURFS[i], &ss); }
            }
            if (aj || aa) puts("]}");
            return 0;
        }
        StorageStats ss; scan_storage_stats(gh, appdir, &ss);
        if (aj || aa) { print_storage_json_obj(appdir, &ss); putchar('\n'); }
        else print_storage_human(appdir, &ss);
        return 0;
    }

    if (clean_safe) {
        int rm_c = 0, rm_l = 0, rm_st = 0, rm_tl = 0; long long freed = 0;
        time_t stale_7d = time(NULL) - 7 * 86400;
        char cdir[4224], ldir[4224], bdir[4224];
        snprintf(cdir, sizeof(cdir), "%s/%s/crashes", gh, appdir);
        snprintf(ldir, sizeof(ldir), "%s/%s/log", gh, appdir);
        snprintf(bdir, sizeof(bdir), "%s/%s/brain", gh, appdir);
        DIR *dp = opendir(cdir);
        if (dp) {
            struct dirent *de;
            while ((de = readdir(dp))) {
                size_t l = strlen(de->d_name);
                if (l > 4 && !strcmp(de->d_name + l - 4, ".log")) {
                    char fp[4224]; join_path(fp, sizeof(fp), cdir, de->d_name); struct stat st;
                    if (stat(fp, &st) == 0 && S_ISREG(st.st_mode) && st.st_size == 0 && unlink(fp) == 0) rm_c++;
                }
            }
            closedir(dp);
        }
        LogF *lfs = NULL; int nl = 0, cap = 0;
        dp = opendir(ldir);
        if (dp) {
            struct dirent *de;
            while ((de = readdir(dp))) {
                size_t l = strlen(de->d_name);
                if (!strncmp(de->d_name, "cli-", 4) && l > 4 && !strcmp(de->d_name + l - 4, ".log")) {
                    char fp[4224]; join_path(fp, sizeof(fp), ldir, de->d_name); struct stat st;
                    if (stat(fp, &st) == 0 && S_ISREG(st.st_mode)) {
                        if (nl >= cap) { cap = cap ? cap * 2 : 64; lfs = realloc(lfs, (size_t)cap * sizeof(LogF)); }
                        snprintf(lfs[nl].path, sizeof(lfs[nl].path), "%s", fp);
                        lfs[nl].mtime = (long long)st.st_mtime; lfs[nl].sz = (long long)st.st_size; nl++;
                    }
                }
            }
            closedir(dp);
        }
        if (nl > 30) {
            qsort(lfs, (size_t)nl, sizeof(LogF), cmp_logf);
            for (int i = 30; i < nl; i++) if (unlink(lfs[i].path) == 0) { rm_l++; freed += lfs[i].sz; }
        }
        free(lfs);
        /* Clean stale (>7d & >=10MB) task-*.log files; never touch active/recent task logs */
        dp = opendir(bdir);
        if (dp) {
            struct dirent *de;
            while ((de = readdir(dp))) {
                if (de->d_name[0] == '.') continue;
                char tdir[4352]; snprintf(tdir, sizeof(tdir), "%s/%s/.system_generated/tasks", bdir, de->d_name);
                DIR *tdp = opendir(tdir); if (!tdp) continue;
                struct dirent *tde;
                while ((tde = readdir(tdp))) {
                    size_t l = strlen(tde->d_name);
                    if (!strncmp(tde->d_name, "task-", 5) && l > 9 && !strcmp(tde->d_name + l - 4, ".log")) {
                        char fp[4480]; snprintf(fp, sizeof(fp), "%s/%s", tdir, tde->d_name); struct stat st;
                        if (stat(fp, &st) == 0 && S_ISREG(st.st_mode) && st.st_size >= 10LL * 1024 * 1024 && st.st_mtime < stale_7d) {
                            if (unlink(fp) == 0) { rm_tl++; freed += (long long)st.st_size; }
                        }
                    }
                }
                closedir(tdp);
            }
            closedir(dp);
        }
        char sdir[4096]; get_state_dir(sdir, sizeof(sdir), false);
        dp = sdir[0] ? opendir(sdir) : NULL;
        if (dp) {
            struct dirent *de;
            while ((de = readdir(dp))) {
                const char *nm = de->d_name; size_t l = strlen(nm);
                bool leg_step = (!strncmp(nm, "restore-", 8) && l > 13 && !strcmp(nm + l - 5, ".step"));
                bool leg_tsv = (!strncmp(nm, "read-cache-", 11) && l > 15 && !strcmp(nm + l - 4, ".tsv"));
                if (leg_step || leg_tsv) {
                    char fp[4224]; join_path(fp, sizeof(fp), sdir, nm); struct stat st;
                    if (stat(fp, &st) == 0 && S_ISREG(st.st_mode) && unlink(fp) == 0) { rm_st++; freed += (long long)st.st_size; }
                }
            }
            closedir(dp);
        }
        if (aj || aa) printf("{\"removed_empty_crashes\":%d,\"removed_old_logs\":%d,\"removed_stale_task_logs\":%d,\"removed_legacy_state\":%d,\"freed_bytes\":%lld}\n", rm_c, rm_l, rm_tl, rm_st, freed);
        else printf("AGY Tune Safe Clean: removed %d empty crash logs, %d old CLI logs, %d stale task logs (>7d,>=10MB), %d legacy state files (freed %.2f MB).\n", rm_c, rm_l, rm_tl, rm_st, (double)freed / (1024.0 * 1024.0));
        return 0;
    }

    Finding findings[128]; int nf = 0;
    /* 1. Disabled plugins, orphaned sidecars & ghost plugins */
    char dis_plugs[64][64], orphans[32][96], ghosts[32][64]; int ndis = 0, norph = 0, nghost = 0;
    char cfgp[4160]; join_path(cfgp, sizeof(cfgp), gh, "config/config.json");
    char *cfgtxt = read_file_all(cfgp, 131072, NULL);
    if (cfgtxt) {
        const char *pl = jobj_get(cfgtxt, "plugins");
        if (pl && *pl == '{') {
            const char *p = skip_ws(pl + 1);
            while (*p && *p != '}') {
                char k[64]; p = parse_jstr(p, k, sizeof(k)); if (!p) break;
                p = skip_ws(p); if (*p != ':') break;
                const char *v = skip_ws(p + 1);
                bool en = true;
                if (*v == '{' && jval_bool(jobj_get(v, "enabled"), &en) && !en && ndis < 64)
                    snprintf(dis_plugs[ndis++], 64, "%s", k);
                char pdir[4224]; snprintf(pdir, sizeof(pdir), "%s/config/plugins/%s", gh, k);
                struct stat pst; if (stat(pdir, &pst) != 0 && nghost < 32) snprintf(ghosts[nghost++], 64, "%s", k);
                p = skip_jval(v); if (!p) break; p = skip_ws(p); if (*p == ',') p = skip_ws(p + 1);
            }
        }
        const char *sc = jobj_get(cfgtxt, "sidecars");
        if (sc && *sc == '{') {
            const char *p = skip_ws(sc + 1);
            while (*p && *p != '}') {
                char k[96]; p = parse_jstr(p, k, sizeof(k)); if (!p) break;
                p = skip_ws(p); if (*p != ':') break;
                const char *v = skip_ws(p + 1);
                char pref[64]; snprintf(pref, sizeof(pref), "%s", k);
                char *sl = strchr(pref, '/'); if (sl) *sl = '\0';
                for (int i = 0; i < ndis; i++) if (!strcmp(dis_plugs[i], pref) && norph < 32) { snprintf(orphans[norph++], 96, "%s", k); break; }
                p = skip_jval(v); if (!p) break; p = skip_ws(p); if (*p == ',') p = skip_ws(p + 1);
            }
        }
        free(cfgtxt);
    }

    /* 2. Check MCP fake-disabled servers & stale disabled plugin MCP caches (CLI + Desktop) */
    int mcp_zombies = 0;
    const char *mcp_rels[] = {"config/mcp_config.json", "antigravity/mcp_config.json", NULL};
    for (int i = 0; mcp_rels[i]; i++) {
        char mp[4160]; join_path(mp, sizeof(mp), gh, mcp_rels[i]);
        char *mt = read_file_all(mp, 131072, NULL); if (!mt) continue;
        const char *ms = jobj_get(mt, "mcpServers");
        if (ms && *ms == '{') {
            const char *p = skip_ws(ms + 1);
            while (*p && *p != '}') {
                char nm[96]; p = parse_jstr(p, nm, sizeof(nm)); if (!p) break;
                p = skip_ws(p); if (*p != ':') break;
                const char *v = skip_ws(p + 1);
                bool dval = false;
                if (*v == '{' && jval_bool(jobj_get(v, "disabled"), &dval) && dval) {
                    mcp_zombies++;
                    char msg[256], fix[256];
                    snprintf(msg, sizeof(msg), "Disabled MCP '%s' in %s (honored by CLI 1.6+/App 2.42+; legacy builds may still spawn stdio).", nm, mcp_rels[i]);
                    snprintf(fix, sizeof(fix), "Verify with 'agy mcp list', or remove '%s' from %s if unused.", nm, mcp_rels[i]);
                    add_finding(findings, &nf, 128, "INFO", "mcp", msg, fix, 0, 0, "SAFE_REVERSIBLE");
                }
                p = skip_jval(v); if (!p) break; p = skip_ws(p); if (*p == ',') p = skip_ws(p + 1);
            }
        }
        free(mt);
    }

    StaleMcp stale_mcps[16]; int nstale_mcp = 0;
    const char *mcp_surfs[][2] = {{"CLI", "antigravity-cli/mcp"}, {"Desktop", "antigravity/mcp"}, {NULL, NULL}};
    for (int si = 0; mcp_surfs[si][0] && ndis > 0; si++) {
        char mroot[4224]; join_path(mroot, sizeof(mroot), gh, mcp_surfs[si][1]);
        DIR *mdp = opendir(mroot); if (!mdp) continue;
        struct dirent *de;
        while ((de = readdir(mdp)) && nstale_mcp < 16) {
            if (de->d_name[0] == '.') continue;
            char sdir[4400]; join_path(sdir, sizeof(sdir), mroot, de->d_name);
            struct stat st; if (stat(sdir, &st) != 0 || !S_ISDIR(st.st_mode)) continue;
            for (int d = 0; d < ndis; d++) {
                size_t pl = strlen(dis_plugs[d]);
                if (!strcmp(de->d_name, dis_plugs[d]) || (!strncmp(de->d_name, dis_plugs[d], pl) && de->d_name[pl] == '_')) {
                    long long bytes = 0; int files = 0;
                    sum_dir_bytes(sdir, 0, &bytes, &files);
                    StaleMcp *sm = &stale_mcps[nstale_mcp++];
                    snprintf(sm->surface, sizeof(sm->surface), "%s", mcp_surfs[si][0]);
                    snprintf(sm->server_dir, sizeof(sm->server_dir), "%s", de->d_name);
                    snprintf(sm->plugin_id, sizeof(sm->plugin_id), "%s", dis_plugs[d]);
                    snprintf(sm->path, sizeof(sm->path), "%s", sdir);
                    sm->bytes = bytes; sm->files = files;
                    char msg[256], fix[256];
                    snprintf(msg, sizeof(msg), "Stale MCP cache '%s' (%d files, %.1f KB) on %s for disabled plugin '%s'.",
                             de->d_name, files, (double)bytes/1024.0, mcp_surfs[si][0], dis_plugs[d]);
                    snprintf(fix, sizeof(fix), "Remove stale cache dir %s.", sdir);
                    add_finding(findings, &nf, 128, "INFO", "mcp", msg, fix, 0, 0, "SAFE_REVERSIBLE");
                    break;
                }
            }
        }
        closedir(mdp);
    }

    /* 3. Rules prefix & unhobble prompt anti-patterns */
    char rpaths[64][4160]; int nrp = 0;
    if (hm[0]) snprintf(rpaths[nrp++], 4160, "%s/AGENTS.md", hm);
    snprintf(rpaths[nrp++], 4160, "%s/GEMINI.md", gh);
    if (ws[0]) { snprintf(rpaths[nrp++], 4160, "%s/AGENTS.md", ws); snprintf(rpaths[nrp++], 4160, "%s/GEMINI.md", ws); }
    char pdir_root[4160]; join_path(pdir_root, sizeof(pdir_root), gh, "config/plugins");
    DIR *pdp = opendir(pdir_root);
    if (pdp) {
        struct dirent *de;
        while ((de = readdir(pdp))) {
            if (de->d_name[0] == '.') continue;
            bool is_dis = false; for (int i = 0; i < ndis; i++) if (!strcmp(dis_plugs[i], de->d_name)) is_dis = true;
            if (is_dis) continue;
            char rd[4224]; snprintf(rd, sizeof(rd), "%s/%s/rules", pdir_root, de->d_name);
            DIR *rdp = opendir(rd); if (!rdp) continue;
            struct dirent *rde;
            while ((rde = readdir(rdp)) && nrp < 64) {
                size_t l = strlen(rde->d_name);
                if (l > 3 && !strcmp(rde->d_name + l - 3, ".md")) snprintf(rpaths[nrp++], 4160, "%s/%s", rd, rde->d_name);
            }
            closedir(rdp);
        }
        closedir(pdp);
    }
    char seen_r[64][512]; int nsr = 0, rbytes = 0, rtok = 0, rscanned = 0;
    int t_boost = 0, t_rit = 0, t_scaf = 0, t_sub = 0, t_bloat = 0, af_rule_tok = 0;
    FlagRule flagged[32]; int nflag = 0;
    for (int i = 0; i < nrp; i++) {
        struct stat st; if (stat(rpaths[i], &st) != 0 || !S_ISREG(st.st_mode)) continue;
        char rp[PATH_MAX]; if (!realpath(rpaths[i], rp)) snprintf(rp, sizeof(rp), "%s", rpaths[i]);
        bool dup = false; for (int j = 0; j < nsr; j++) if (!strcmp(seen_r[j], rp)) dup = true;
        if (dup) continue;
        if (nsr < 64) snprintf(seen_r[nsr++], 512, "%s", rp);
        size_t flen = 0; char *raw = read_file_all(rpaths[i], 262144, &flen); if (!raw) continue;
        rscanned++; rbytes += (int)flen; int tok = est_tokens_str(raw); rtok += tok;
        if (strstr(rpaths[i], "/agy-fast/rules/")) af_rule_tok += tok;
        char *stripped = malloc(flen + 1); size_t sp = 0; bool in_f = false;
        for (size_t k = 0; k < flen; ) {
            if (!strncmp(raw + k, "```", 3)) { in_f = !in_f; k += 3; continue; }
            if (!in_f) stripped[sp++] = raw[k];
            k++;
        }
        stripped[sp] = '\0'; free(raw);
        int bh = count_word_ci(stripped, "IMPORTANT", true) + count_word_ci(stripped, "MUST", true) +
                 count_word_ci(stripped, "CRITICAL", true) + count_word_ci(stripped, "MANDATORY", true) +
                 count_word_ci(stripped, "ALWAYS", true) + count_word_ci(stripped, "NEVER", true) +
                 count_substr_ci(stripped, "绝对禁止") + count_substr_ci(stripped, "必须严格") +
                 count_substr_ci(stripped, "务必") + count_substr_ci(stripped, "切记");
        int rh = count_substr_ci(stripped, "double-check your work") + count_substr_ci(stripped, "double check your work") +
                 count_substr_ci(stripped, "always verify twice") + count_substr_ci(stripped, "re-read after every edit") +
                 count_substr_ci(stripped, "reread after every edit") + count_substr_ci(stripped, "check every tool call") +
                 count_substr_ci(stripped, "每次改完必须重新检查") + count_substr_ci(stripped, "务必再次核对") + count_substr_ci(stripped, "每步都必须复查");
        int sh = count_substr_ci(stripped, "<brainstorm>") + count_substr_ci(stripped, "<thinking>") + count_substr_ci(stripped, "<scratchpad>") +
                 count_substr_ci(stripped, "think step-by-step") + count_substr_ci(stripped, "think step by step") +
                 count_substr_ci(stripped, "write out your reasoning") + count_substr_ci(stripped, "先在标签里思考") + count_substr_ci(stripped, "输出你的思考过程");
        int dh = count_substr_ci(stripped, "must use a sub-agent") + count_substr_ci(stripped, "must use a subagent") +
                 count_substr_ci(stripped, "always delegate") + count_substr_ci(stripped, "必须派子代理") + count_substr_ci(stripped, "强制委派给子代理");
        free(stripped);
        t_boost += bh; t_rit += rh; t_scaf += sh; t_sub += dh;
        const char *bn = base_name(rpaths[i]); char msg[256], fix[256];
        bool any_f = false;
        if (bh >= 6) { any_f = true; snprintf(msg, sizeof(msg), "Rule '%s' has %d effort boosters (MUST/IMPORTANT/务必); uncalibrated signal (~11%% cost tax).", bn, bh); snprintf(fix, sizeof(fix), "Trim shouting in %s; rely on model effort setting.", rpaths[i]); add_finding(findings, &nf, 128, "INFO", "prompt", msg, fix, 0, 0, "REVIEW"); }
        if (rh > 0) { any_f = true; snprintf(msg, sizeof(msg), "Rule '%s' contains %d verification ritual(s) (~23%% cost tax).", bn, rh); snprintf(fix, sizeof(fix), "Remove ritual in %s; rely on explicit completion criteria.", rpaths[i]); add_finding(findings, &nf, 128, "MEDIUM", "prompt", msg, fix, 0, 0, "REVIEW"); }
        if (sh > 0) { any_f = true; snprintf(msg, sizeof(msg), "Rule '%s' contains %d reasoning scaffold(s) (<brainstorm>/step-by-step).", bn, sh); snprintf(fix, sizeof(fix), "Remove scripted reasoning in %s; frontier models use native thinking.", rpaths[i]); add_finding(findings, &nf, 128, "MEDIUM", "prompt", msg, fix, 0, 0, "REVIEW"); }
        if (dh > 0) { any_f = true; snprintf(msg, sizeof(msg), "Rule '%s' mandates sub-agent delegation (%d hit(s); ~55%% cost tax).", bn, dh); snprintf(fix, sizeof(fix), "In %s, offer sub-agents as optional rather than mandatory.", rpaths[i]); add_finding(findings, &nf, 128, "MEDIUM", "prompt", msg, fix, 0, 0, "REVIEW"); }
        if (tok > 1500) {
            any_f = true; t_bloat++;
            snprintf(msg, sizeof(msg), "Rule '%s' is ~%d tok (>1500 tok); dense fixed rules hobble frontier models.", bn, tok);
            if (strstr(rpaths[i], "/agy-fast/rules/"))
                snprintf(fix, sizeof(fix), "Switch agy-fast to compact rules: node ~/.gemini/config/plugins/agy-fast/scripts/install.mjs config --rules-profile compact");
            else
                snprintf(fix, sizeof(fix), "Trim outdated process rules in %s.", rpaths[i]);
            add_finding(findings, &nf, 128, "MEDIUM", "prompt", msg, fix, tok - 1500, 0, "REVIEW");
        }
        if (any_f && nflag < 32) {
            FlagRule *fr = &flagged[nflag++]; snprintf(fr->path, sizeof(fr->path), "%s", rpaths[i]);
            fr->boost = bh >= 6 ? bh : 0; fr->rit = rh; fr->scaf = sh; fr->sub = dh; fr->tok = tok > 1500 ? tok : 0;
        }
    }

    /* 4. Skills prefix, duplicates & optional --skill-roi */
    char (*seen_dirs)[512] = calloc(512, 512); int nsd = 0;
    SkillEnt *skills = calloc(512, sizeof(SkillEnt)); int nsk = 0;
    DupSkill *dups = calloc(128, sizeof(DupSkill)); int ndup = 0;
    if (ws[0]) { char wr[4160]; join_path(wr, sizeof(wr), ws, ".agents/skills"); scan_skills_rec(wr, "workspace:.agents/skills", 0, seen_dirs, &nsd, skills, &nsk, 512, dups, &ndup, 128); }
    char sr1[4160], sr2[4160], sr3[4160], sr4[4160];
    join_path(sr1, sizeof(sr1), ah, "skills"); join_path(sr2, sizeof(sr2), gh, "skills");
    join_path(sr3, sizeof(sr3), gh, "config/skills"); snprintf(sr4, sizeof(sr4), "%s/%s/skills", gh, appdir);
    scan_skills_rec(sr1, "global:~/.agents/skills", 0, seen_dirs, &nsd, skills, &nsk, 512, dups, &ndup, 128);
    scan_skills_rec(sr2, "global:~/.gemini/skills", 0, seen_dirs, &nsd, skills, &nsk, 512, dups, &ndup, 128);
    scan_skills_rec(sr3, "global:~/.gemini/config/skills", 0, seen_dirs, &nsd, skills, &nsk, 512, dups, &ndup, 128);
    char sr4_lbl[128]; snprintf(sr4_lbl, sizeof(sr4_lbl), "app:~/.gemini/%s/skills", appdir);
    scan_skills_rec(sr4, sr4_lbl, 0, seen_dirs, &nsd, skills, &nsk, 512, dups, &ndup, 128);
    pdp = opendir(pdir_root);
    if (pdp) {
        struct dirent *de;
        while ((de = readdir(pdp))) {
            if (de->d_name[0] == '.') continue;
            bool is_dis = false; for (int i = 0; i < ndis; i++) if (!strcmp(dis_plugs[i], de->d_name)) is_dis = true;
            if (is_dis) continue;
            char psr[4224], plbl[96]; snprintf(psr, sizeof(psr), "%s/%s/skills", pdir_root, de->d_name);
            snprintf(plbl, sizeof(plbl), "plugin:%s", de->d_name);
            scan_skills_rec(psr, plbl, 0, seen_dirs, &nsd, skills, &nsk, 512, dups, &ndup, 128);
        }
        closedir(pdp);
    }
    int stok = 0, heavy_cnt = 0, heavy_sav = 0, sdup_cnt = 0, sdup_tok = 0, cdup_cnt = 0, cdup_tok = 0;
    for (int i = 0; i < nsk; i++) { stok += skills[i].tok; if (skills[i].tok > 120) { heavy_cnt++; heavy_sav += skills[i].tok - 80; } }
    for (int i = 0; i < ndup; i++) { if (!strcmp(dups[i].kind, "symlink_same_target")) { sdup_cnt++; sdup_tok += dups[i].tok; } else { cdup_cnt++; cdup_tok += dups[i].tok; } }
    if (sdup_cnt) { char m[256]; snprintf(m, sizeof(m), "Found %d redundant symlink duplicate(s).", sdup_cnt); add_finding(findings, &nf, 128, "MEDIUM", "skills", m, "Move redundant symlinks to .trash/.", sdup_tok, 0, "SAFE_REVERSIBLE"); }
    if (cdup_cnt) { char m[256]; snprintf(m, sizeof(m), "Found %d skill name collision(s).", cdup_cnt); add_finding(findings, &nf, 128, "MEDIUM", "skills", m, "Inspect colliding paths and archive unused copies.", cdup_tok, 0, "REVIEW"); }
    if (stok > 15000 || nsk > 80) { char m[256]; snprintf(m, sizeof(m), "Skill frontmatter totals ~%d tok/turn across %d skills.", stok, nsk); add_finding(findings, &nf, 128, "HIGH", "skills", m, "Archive low-frequency skills or shorten descriptions.", stok > 5000 ? stok - 5000 : 0, 0, "REVIEW"); }
    else if (stok > 5000) { char m[256]; snprintf(m, sizeof(m), "Skill frontmatter consumes ~%d tok/turn across %d skills.", stok, nsk); add_finding(findings, &nf, 128, "MEDIUM", "skills", m, "Disable unused plugins or archive low-frequency skills.", stok - 3000, 0, "REVIEW"); }
    if (heavy_cnt) { char m[256]; snprintf(m, sizeof(m), "%d skill(s) exceed 120 tok in description.", heavy_cnt); add_finding(findings, &nf, 128, "INFO", "skills", m, "Trim verbose SKILL.md descriptions.", heavy_sav, 0, "REVIEW"); }
    qsort(skills, (size_t)nsk, sizeof(SkillEnt), cmp_skill_tok);

    if (skill_roi) {
        int *used = calloc((size_t)(nsk > 0 ? nsk : 1), sizeof(int));
        bool *hit = calloc((size_t)(nsk > 0 ? nsk : 1), sizeof(bool));
        char (*needles)[128] = calloc((size_t)(nsk > 0 ? nsk : 1), 128);
        for (int i = 0; i < nsk; i++) snprintf(needles[i], 128, "/%s/SKILL.md", skills[i].name);
        int sess_scanned = 0;
        time_t cutoff = time(NULL) - (time_t)roi_days * 86400;
        char bdir[4224]; snprintf(bdir, sizeof(bdir), "%s/%s/brain", gh, appdir);
        DIR *bdp = opendir(bdir);
        if (bdp) {
            struct dirent *de;
            while ((de = readdir(bdp))) {
                if (de->d_name[0] == '.') continue;
                char tp[4352]; snprintf(tp, sizeof(tp), "%s/%s/.system_generated/logs/transcript.jsonl", bdir, de->d_name);
                struct stat st; if (stat(tp, &st) != 0 || st.st_mtime < cutoff) continue;
                FILE *f = fopen(tp, "r"); if (!f) continue;
                sess_scanned++;
                memset(hit, 0, (size_t)(nsk > 0 ? nsk : 1) * sizeof(bool));
                char *ln = NULL; size_t lcap = 0; ssize_t nr;
                while ((nr = getline(&ln, &lcap, f)) > 0) {
                    (void)nr;
                    if (!strstr(ln, "SKILL.md")) continue;
                    for (int i = 0; i < nsk; i++) if (!hit[i] && strstr(ln, needles[i])) hit[i] = true;
                }
                free(ln); fclose(f);
                for (int i = 0; i < nsk; i++) if (hit[i]) used[i]++;
            }
            closedir(bdp);
        }
        int arch_cnt = 0, arch_tok = 0, trim_cnt = 0, trim_tok = 0;
        for (int i = 0; i < nsk; i++) {
            if (used[i] == 0 && skills[i].tok >= 100) { arch_cnt++; arch_tok += skills[i].tok; }
            else if (used[i] > 0 && skills[i].tok > 120) { trim_cnt++; trim_tok += skills[i].tok - 80; }
        }
        if (aj || aa) {
            printf("{\"days\":%d,\"sessions_scanned\":%d,\"summary\":{\"unique_skills\":%d,\"total_tokens\":%d,\"archive_candidate_count\":%d,\"archive_candidate_tokens\":%d,\"trim_candidate_count\":%d,\"trim_candidate_tokens\":%d},\"skills\":[",
                   roi_days, sess_scanned, nsk, stok, arch_cnt, arch_tok, trim_cnt, trim_tok);
            for (int i = 0; i < nsk; i++) {
                const char *vd = (used[i] == 0 && skills[i].tok >= 100) ? "ARCHIVE_CANDIDATE"
                               : (used[i] > 0 && skills[i].tok > 120) ? "TRIM_DESC"
                               : (used[i] == 0) ? "LOW_FREQ" : "OK";
                printf("%s{\"name\":\"", i ? "," : ""); fprint_jstr(stdout, skills[i].name, 96);
                printf("\",\"tokens\":%d,\"sessions_used\":%d,\"verdict\":\"%s\",\"source\":\"%s\",\"path\":\"", skills[i].tok, used[i], vd, skills[i].src);
                fprint_jstr(stdout, skills[i].real, 512);
                fputs("\"}", stdout);
            }
            puts("]}");
        } else {
            printf("AGY Tune Skill ROI Matrix (last %dd, %d sessions scanned)\n"
                   "========================================================================\n"
                   "Total: %d skills (~%d tok/turn) | Archive candidates (0 use, >=100 tok): %d (~%d tok) | Trim desc (>120 tok): %d (~%d tok savable)\n\n"
                   "%-26s %6s %7s %-18s %s\n",
                   roi_days, sess_scanned, nsk, stok, arch_cnt, arch_tok, trim_cnt, trim_tok,
                   "SKILL", "TOKENS", "SESS_30D", "VERDICT", "SOURCE");
            for (int i = 0; i < nsk; i++) {
                const char *vd = (used[i] == 0 && skills[i].tok >= 100) ? "ARCHIVE_CANDIDATE"
                               : (used[i] > 0 && skills[i].tok > 120) ? "TRIM_DESC"
                               : (used[i] == 0) ? "LOW_FREQ" : "OK";
                printf("%-26.26s %6d %7d %-18s %s\n", skills[i].name, skills[i].tok, used[i], vd, skills[i].src);
            }
        }
        free(used); free(hit); free(needles);
        free(seen_dirs); free(skills); free(dups);
        return 0;
    }

    /* 5. Hooks, native binary freshness & multi-plugin coexistence */
    int hook_ms = 0;
    char nbin[4160]; join_path(nbin, sizeof(nbin), proot, "bin/agy-tune");
    struct stat nst;
    time_t src_mt = newest_src_mtime(proot);
    if (stat(nbin, &nst) != 0) {
        hook_ms += 50;
        add_finding(findings, &nf, 128, "INFO", "hooks", "agy-tune running in Python fallback mode (~25ms).", "Run scripts/build-native.sh.", 0, 50, "SAFE_REVERSIBLE");
    } else if (src_mt > 0 && nst.st_mtime < src_mt) {
        add_finding(findings, &nf, 128, "MEDIUM", "hooks", "bin/agy-tune is older than C sources.", "Rebuild via scripts/build-native.sh.", 0, 0, "SAFE_REVERSIBLE");
    }
    char hfiles[32][4160]; int nhf = 0;
    join_path(hfiles[nhf++], 4160, gh, "config/hooks.json");
    if (ws[0]) {
        char wsh[4160]; join_path(wsh, sizeof(wsh), ws, ".agents/hooks.json");
        if (access(wsh, R_OK) == 0 && nhf < 32) snprintf(hfiles[nhf++], 4160, "%s", wsh);
    }
    pdp = opendir(pdir_root);
    if (pdp) {
        struct dirent *de;
        while ((de = readdir(pdp)) && nhf < 32) {
            if (de->d_name[0] == '.') continue;
            bool is_dis = false; for (int i = 0; i < ndis; i++) if (!strcmp(dis_plugs[i], de->d_name)) is_dis = true;
            if (is_dis) continue;
            char hf[4224]; snprintf(hf, sizeof(hf), "%s/%s/hooks.json", pdir_root, de->d_name);
            if (access(hf, R_OK) == 0) snprintf(hfiles[nhf++], 4160, "%s", hf);
        }
        closedir(pdp);
    }
    bool ask_fb = false; char wilds[256] = "", life_names[256] = "";
    int nwild = 0, run_cmd_hooks = 0, nlife_global = 0, ss_hooks = 0;
    for (int i = 0; i < nhf; i++) {
        char *ht = read_file_all(hfiles[i], 131072, NULL); if (!ht) continue;
        if (strstr(ht, "\"decision\":\"ask\"") && strstr(ht, "else")) ask_fb = true;
        const char *p = skip_ws(ht);
        if (*p == '{') {
            p = skip_ws(p + 1);
            while (*p && *p != '}') {
                char gn[64]; p = parse_jstr(p, gn, sizeof(gn)); if (!p) break;
                p = skip_ws(p); if (*p != ':') break;
                const char *grp = skip_ws(p + 1);
                bool en = true; jval_bool(jobj_get(grp, "enabled"), &en);
                if (en && *grp == '{') {
                    const char *evs[] = {"PreToolUse", "PostToolUse", NULL};
                    for (int e = 0; evs[e]; e++) {
                        const char *arr = jobj_get(grp, evs[e]);
                        if (arr && *arr == '[') {
                            const char *q = skip_ws(arr + 1);
                            while (*q && *q != ']') {
                                if (*q == '{') {
                                    char mt[64] = ""; jval_str(jobj_get(q, "matcher"), mt, sizeof(mt));
                                    if (!mt[0] || !strcmp(mt, "*") || !strcmp(mt, ".*")) {
                                        nwild++;
                                        if (strlen(wilds) < 200) { if (wilds[0]) strcat(wilds, ", "); strncat(wilds, gn, 40); strcat(wilds, ":"); strncat(wilds, evs[e], 16); }
                                    }
                                    if (e == 0 && !strcmp(mt, "run_command")) run_cmd_hooks++;
                                }
                                q = skip_jval(q); if (!q) break; q = skip_ws(q); if (*q == ',') q = skip_ws(q + 1);
                            }
                        }
                    }
                    const char *levs[] = {"PreInvocation", "PostInvocation", "Stop", "SessionStart", "UserPromptSubmit", "PreCompact", NULL};
                    for (int e = 0; levs[e]; e++) {
                        const char *arr = jobj_get(grp, levs[e]);
                        if (!arr || *arr != '[') continue;
                        const char *q = skip_ws(arr + 1); int cnt = 0;
                        while (*q && *q != ']') {
                            if (*q == '{') cnt++;
                            q = skip_jval(q); if (!q) break; q = skip_ws(q); if (*q == ',') q = skip_ws(q + 1);
                        }
                        if (!strcmp(levs[e], "SessionStart")) ss_hooks += cnt;
                        if (cnt > 0 && i == 0) {
                            nlife_global += cnt;
                            if (strlen(life_names) < 200) { if (life_names[0]) strcat(life_names, ", "); strncat(life_names, gn, 40); strcat(life_names, ":"); strncat(life_names, levs[e], 20); }
                        }
                    }
                }
                p = skip_jval(grp); if (!p) break; p = skip_ws(p); if (*p == ',') p = skip_ws(p + 1);
            }
        }
        free(ht);
    }
    bool af_coexist = agy_fast_is_enabled(gh);
    if (ask_fb) add_finding(findings, &nf, 128, "MEDIUM", "hooks", "Global hooks.json falls back to {\"decision\":\"ask\"}.", "Change fallback branch to '{}'.", 0, 0, "SAFE_REVERSIBLE");
    if (nwild) { char m[256]; snprintf(m, sizeof(m), "Wildcard tool matcher in %s.", wilds); hook_ms += 10 * nwild; add_finding(findings, &nf, 128, "INFO", "hooks", m, "Narrow matcher to specific tool names.", 0, 10 * nwild, "REVIEW"); }
    if (nlife_global) { char m[256]; snprintf(m, sizeof(m), "%d global lifecycle hook(s) in hooks.json run every turn: %s.", nlife_global, life_names); hook_ms += 10 * nlife_global; add_finding(findings, &nf, 128, "INFO", "hooks", m, "Remove optional global hooks, narrow matchers, or early-exit before spawning interpreters.", 0, 10 * nlife_global, "REVIEW"); }
    if (run_cmd_hooks > 1) { int stack_ms = 4 * (run_cmd_hooks - 1); char m[256]; snprintf(m, sizeof(m), "%d PreToolUse hooks stack synchronously on run_command.", run_cmd_hooks); hook_ms += stack_ms; add_finding(findings, &nf, 128, "INFO", "hooks", m, "Review overlapping run_command hooks (e.g. agy-tune + rtk).", 0, stack_ms, "REVIEW"); }
    if (af_coexist) {
        char m[256], fx[256];
        snprintf(m, sizeof(m), "Coexisting with agy-fast (%d SessionStart hooks; agy-tune auto-yields snapshot, rules=%d tok).", ss_hooks, af_rule_tok);
        snprintf(fx, sizeof(fx), "%s", af_rule_tok > 1500
                 ? "Run: node ~/.gemini/config/plugins/agy-fast/scripts/install.mjs config --rules-profile compact"
                 : "Coexistence optimal (set AGY_TUNE_SNAPSHOT=force to override snapshot yield).");
        add_finding(findings, &nf, 128, "INFO", "coexist", m, fx, 0, 0, "REVIEW");
    }

    /* 6. Native Antigravity storage hygiene */
    StorageStats ss; scan_storage_stats(gh, appdir, &ss);
    if (ss.zc >= 5) { char m[256]; snprintf(m, sizeof(m), "%d empty (0-byte) crash logs.", ss.zc); add_finding(findings, &nf, 128, "INFO", "state", m, "Run 'agy-tune doctor --clean-safe'.", 0, 0, "SAFE_REVERSIBLE"); }
    if (ss.lc >= 100 || ss.lbytes >= 10 * 1024 * 1024) { char m[256]; snprintf(m, sizeof(m), "%d CLI logs (%.1f MB) in %s/log.", ss.lc, (double)ss.lbytes/(1024.0*1024.0), appdir); add_finding(findings, &nf, 128, "INFO", "state", m, "Run 'agy-tune doctor --clean-safe' to keep latest 30 logs.", 0, 0, "SAFE_REVERSIBLE"); }
    if (ss.tl_large > 0) {
        char m[256]; snprintf(m, sizeof(m), "%d task-*.log file(s) >= 10 MB (stale >7d: %d, max %.1f MB, total %.1f MB).", ss.tl_large, ss.tl_stale, (double)ss.tl_max/(1024.0*1024.0), (double)ss.tl_bytes/(1024.0*1024.0));
        add_finding(findings, &nf, 128, ss.tl_max >= 50LL * 1024 * 1024 ? "MEDIUM" : "INFO", "state", m, "Run 'agy-tune doctor --storage' to inspect or '--clean-safe' to remove stale >7d task logs.", 0, 0, "SAFE_REVERSIBLE");
    }
    if (ss.conv_bytes >= 500LL * 1024 * 1024 || ss.conv_db_bytes >= 500LL * 1024 * 1024 || ss.stale_60d >= 100) {
        char m[256]; snprintf(m, sizeof(m), "Local Antigravity storage (%s): conversations %.1f MB (%d files), DB %.1f MB, %d/%d brain >60d (transcripts %.1f MB).",
                              appdir, (double)ss.conv_bytes/(1024.0*1024.0), ss.conv_files,
                              (double)ss.conv_db_bytes/(1024.0*1024.0), ss.stale_60d, ss.brain_dirs, (double)ss.transcript_bytes/(1024.0*1024.0));
        add_finding(findings, &nf, 128, "INFO", "state", m, "Run 'agy-tune doctor --storage --surface all', 'agy conversations compact --dry-run', or 'agy conversations clean --older-than 60d --dry-run'.", 0, 0, "REVIEW");
    }
    if (norph) { char m[256]; snprintf(m, sizeof(m), "%d orphaned sidecar entry(ies) for disabled plugin(s): %s.", norph, orphans[0]); add_finding(findings, &nf, 128, "INFO", "state", m, "Remove disabled plugin entries from config/config.json sidecars.", 0, 0, "SAFE_REVERSIBLE"); }
    if (nghost) { char m[256]; snprintf(m, sizeof(m), "%d ghost plugin entry(ies) in config/config.json not found on disk: %s.", nghost, ghosts[0]); add_finding(findings, &nf, 128, "INFO", "state", m, "Remove stale plugin entries from config/config.json.", 0, 0, "SAFE_REVERSIBLE"); }

    qsort(findings, (size_t)nf, sizeof(Finding), cmp_finding);
    int r_rec = rtok > 400 ? rtok - 400 : 0, s_rec = stok > 1500 ? stok - 1500 : 0;
    int t_cur = rtok + stok, t_rec = t_cur > 1900 ? t_cur - 1900 : 0;
    double t_pct = t_cur ? (double)t_rec * 100.0 / (double)t_cur : 0.0;
    bool at_floor = (r_rec == 0 && s_rec == 0 && hook_ms == 0 && mcp_zombies == 0);

    if (aa) {
        printf("{\"metrics\":{\"rules_tokens_est\":%d,\"skills_tokens_est\":%d,\"unique_skills\":%d,\"duplicate_skills\":%d,\"heavy_desc_count\":%d,\"zero_byte_crashes\":%d,\"prompt_anti_patterns\":%d,\"stale_disabled_mcp\":%d,\"agy_fast_coexist\":%s},"
               "\"floors\":{\"total_prefix_reclaimable_tok\":%d,\"total_prefix_headroom_pct\":%.1f,\"hook_reclaimable_ms\":%d,\"hook_lifecycle_global\":%d,\"run_command_stack\":%d,\"session_start_hooks\":%d,\"mcp_zombies\":%d,\"at_practical_floor\":%s},"
               "\"unhobble\":{\"files_scanned\":%d,\"totals\":{\"boosters\":%d,\"verification_rituals\":%d,\"reasoning_scaffolds\":%d,\"mandatory_delegation\":%d,\"bloated_rules\":%d}},"
               "\"top_proposals\":[",
               rtok, stok, nsk, ndup, heavy_cnt, ss.zc, t_boost + t_rit + t_scaf + t_sub + t_bloat, nstale_mcp, af_coexist?"true":"false",
               t_rec, t_pct, hook_ms, nlife_global, run_cmd_hooks, ss_hooks, mcp_zombies, at_floor?"true":"false",
               rscanned, t_boost, t_rit, t_scaf, t_sub, t_bloat);
        int lim = nf < 6 ? nf : 6;
        for (int i = 0; i < lim; i++) {
            printf("%s{\"severity\":\"%s\",\"category\":\"%s\",\"risk\":\"%s\",\"message\":\"", i?",":"", findings[i].sev, findings[i].cat, findings[i].risk);
            fprint_jstr(stdout, findings[i].msg, 256); fputs("\",\"fix\":\"", stdout); fprint_jstr(stdout, findings[i].fix, 256);
            printf("\",\"impact_tokens_est\":%d,\"impact_ms_est\":%d}", findings[i].tok, findings[i].ms);
        }
        puts("]}");
    } else if (aj) {
        fputs("{\"gemini_home\":\"", stdout); fprint_jstr(stdout, gh, 4096);
        fputs("\",\"workspace\":\"", stdout); fprint_jstr(stdout, ws, 4096);
        printf("\",\"coexistence\":{\"agy_fast_enabled\":%s,\"session_start_hooks\":%d,\"agy_fast_rules_tokens\":%d}",
               af_coexist?"true":"false", ss_hooks, af_rule_tok);
        printf(",\"prefix\":{\"rules_bytes\":%d,\"rules_tokens_est\":%d,\"unique_skills\":%d,\"skills_tokens_est\":%d,\"heavy_desc_count\":%d,\"duplicate_skills\":[",
               rbytes, rtok, nsk, stok, heavy_cnt);
        for (int i = 0; i < ndup; i++) {
            printf("%s{\"name\":\"", i?",":""); fprint_jstr(stdout, dups[i].name, 96);
            printf("\",\"kind\":\"%s\",\"kept\":\"%s\",\"duplicate\":\"%s\",\"tokens\":%d}", dups[i].kind, dups[i].kept, dups[i].dup, dups[i].tok);
        }
        fputs("],\"top_heavy_skills\":[", stdout);
        for (int i = 0; i < nsk && i < 10; i++) {
            printf("%s{\"name\":\"", i?",":""); fprint_jstr(stdout, skills[i].name, 96);
            printf("\",\"source\":\"%s\",\"path\":\"", skills[i].src); fprint_jstr(stdout, skills[i].real, 512);
            printf("\",\"tokens\":%d,\"bytes\":%d}", skills[i].tok, skills[i].bytes);
        }
        printf("]},\"unhobble\":{\"files_scanned\":%d,\"totals\":{\"boosters\":%d,\"verification_rituals\":%d,\"reasoning_scaffolds\":%d,\"mandatory_delegation\":%d,\"bloated_rules\":%d},\"flagged_files\":[",
               rscanned, t_boost, t_rit, t_scaf, t_sub, t_bloat);
        for (int i = 0; i < nflag; i++) {
            printf("%s{\"path\":\"", i?",":""); fprint_jstr(stdout, flagged[i].path, 512);
            printf("\",\"boosters\":%d,\"verification_rituals\":%d,\"reasoning_scaffolds\":%d,\"mandatory_delegation\":%d,\"tokens_est\":%d}",
                   flagged[i].boost, flagged[i].rit, flagged[i].scaf, flagged[i].sub, flagged[i].tok);
        }
        printf("]},\"floors\":{\"total_prefix_tokens\":{\"current\":%d,\"floor\":1900,\"reclaimable\":%d,\"headroom_pct\":%.1f},\"hook_latency_ms\":{\"current\":%d,\"floor\":5,\"reclaimable\":%d},\"hook_lifecycle_global\":%d,\"run_command_stack\":%d,\"session_start_hooks\":%d,\"mcp_zombies\":{\"current\":%d,\"floor\":0,\"reclaimable\":%d},\"at_practical_floor\":%s},"
               "\"stale_disabled_mcp\":[",
               t_cur, t_rec, t_pct, 5 + hook_ms, hook_ms, nlife_global, run_cmd_hooks, ss_hooks, mcp_zombies, mcp_zombies, at_floor?"true":"false");
        for (int i = 0; i < nstale_mcp; i++) {
            printf("%s{\"surface\":\"%s\",\"server_dir\":\"", i?",":"", stale_mcps[i].surface);
            fprint_jstr(stdout, stale_mcps[i].server_dir, 128);
            printf("\",\"plugin_id\":\"%s\",\"files\":%d,\"bytes\":%lld,\"path\":\"", stale_mcps[i].plugin_id, stale_mcps[i].files, stale_mcps[i].bytes);
            fprint_jstr(stdout, stale_mcps[i].path, 512); fputs("\"}", stdout);
        }
        printf("],\"state\":{\"zero_byte_crashes\":%d,\"log_files\":%d,\"log_bytes\":%lld,\"task_log_files\":%d,\"task_log_bytes\":%lld,\"max_task_log_bytes\":%lld,\"large_task_logs\":%d,\"stale_large_task_logs_7d\":%d,\"conversations_files\":%d,\"conversations_bytes\":%lld,\"precompact_bytes\":%lld,\"conversation_db_bytes\":%lld,\"brain_sessions\":%d,\"stale_sessions_60d\":%d,\"transcript_bytes\":%lld,\"orphaned_sidecars\":[",
               ss.zc, ss.lc, ss.lbytes, ss.tl_cnt, ss.tl_bytes, ss.tl_max, ss.tl_large, ss.tl_stale, ss.conv_files, ss.conv_bytes, ss.precompact_bytes, ss.conv_db_bytes, ss.brain_dirs, ss.stale_60d, ss.transcript_bytes);
        for (int i = 0; i < norph; i++) { printf("%s\"", i?",":""); fprint_jstr(stdout, orphans[i], 96); putchar('"'); }
        fputs("],\"ghost_plugins\":[", stdout);
        for (int i = 0; i < nghost; i++) { printf("%s\"", i?",":""); fprint_jstr(stdout, ghosts[i], 64); putchar('"'); }
        fputs("]},\"findings\":[", stdout);
        for (int i = 0; i < nf; i++) {
            printf("%s{\"severity\":\"%s\",\"category\":\"%s\",\"risk\":\"%s\",\"message\":\"", i?",":"", findings[i].sev, findings[i].cat, findings[i].risk);
            fprint_jstr(stdout, findings[i].msg, 256); fputs("\",\"fix\":\"", stdout); fprint_jstr(stdout, findings[i].fix, 256);
            printf("\",\"impact_tokens_est\":%d,\"impact_ms_est\":%d}", findings[i].tok, findings[i].ms);
        }
        puts("]}");
    } else {
        printf("AGY Tune Doctor Report (v%s)\n============================================================\n"
               "Rules prefix   : ~%d tok (%d B)\n"
               "Skills prefix  : ~%d tok (%d unique, %d dup, %d heavy >120tok)\n"
               "Prompt audit   : %d rule(s), %d flagged (boosters=%d, rituals=%d, scaffolds=%d, mandate_sub=%d, bloated=%d)\n"
               "Coexistence    : agy-fast=%s (SessionStart hooks=%d, stale disabled MCP=%d)\n"
               "Storage/state  : %d logs, %d empty crashes, %d large task logs (stale>7d=%d), conv %.1f MB, DB %.1f MB, %d/%d brain >60d\n"
               "Floors/headroom: prefix ~%d/1900 tok (reclaimable ~%d, %.1f%%), hook ~%d/5 ms, disabled MCP %d/0\n",
               AGY_TUNE_VERSION, rtok, rbytes, stok, nsk, ndup, heavy_cnt, rscanned, nflag, t_boost, t_rit, t_scaf, t_sub, t_bloat,
               af_coexist ? "enabled (auto-yield)" : "none", ss_hooks, nstale_mcp,
               ss.lc, ss.zc, ss.tl_large, ss.tl_stale, (double)ss.conv_bytes/(1024.0*1024.0), (double)ss.conv_db_bytes/(1024.0*1024.0), ss.stale_60d, ss.brain_dirs,
               t_cur, t_rec, t_pct, 5 + hook_ms, mcp_zombies);
        if (at_floor && (nf == 0 || sev_rank(findings[0].sev) > 1)) puts("Tuning status  : [AT PRACTICAL FLOOR]");
        printf("\nProposals (%d):\n", nf);
        for (int i = 0; i < nf; i++) printf("  [%s] (%s, %s) %s\n         Fix: %s\n", findings[i].sev, findings[i].cat, findings[i].risk, findings[i].msg, findings[i].fix);
        if (!nf) puts("  [OK] No actionable issues detected.");
    }
    free(seen_dirs); free(skills); free(dups);
    return 0;
}
