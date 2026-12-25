/* agy-tune session lifecycle hooks: session-start (zero-fork git commits + Makefile + UTF-8 safe + agy-fast yield), stop-compact, post-compact */
#include "agy_tune.h"

typedef struct { char name[128]; bool is_dir; } DirEnt;

static int cmp_de(const void *a, const void *b) {
    const DirEnt *x = a, *y = b;
    return x->is_dir != y->is_dir ? (y->is_dir - x->is_dir) : strcmp(x->name, y->name);
}

static bool is_dated(const char *n) {
    return strlen(n) > 11 && isdigit((unsigned char)n[0]) && isdigit((unsigned char)n[3])
           && n[4] == '-' && n[7] == '-' && n[10] == '_';
}

/* Zero-fork: read up to 3 most recent unique commits from <gitdir>/logs/HEAD */
static void read_recent_commits(const char *gd, char *out, size_t cap) {
    if (!out || !cap) return;
    out[0] = '\0';
    if (!gd || !*gd) return;
    char lp[4160]; join_path(lp, sizeof(lp), gd, "logs/HEAD");
    FILE *f = fopen(lp, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    if (sz <= 0) { fclose(f); return; }
    long off = sz > 8192 ? sz - 8192 : 0;
    fseek(f, off, SEEK_SET);
    size_t want = (size_t)(sz - off);
    char *buf = malloc(want + 1);
    if (!buf) { fclose(f); return; }
    size_t got = fread(buf, 1, want, f);
    buf[got] = '\0';
    fclose(f);

    char hashes[3][16]; int cnt = 0; size_t pos = 0;
    char *end = buf + got;
    while (end > buf && cnt < 3) {
        while (end > buf && (end[-1] == '\n' || end[-1] == '\r')) end--;
        if (end == buf) break;
        char *start = end;
        while (start > buf && start[-1] != '\n') start--;
        if (off > 0 && start == buf) break;
        char saved = *end; *end = '\0';
        /* Reflog format: <old_sha> <new_sha> <name> <email> <ts> <tz>\t<msg> */
        char *sp1 = strchr(start, ' ');
        char *tab = strchr(start, '\t');
        if (sp1 && tab && sp1 + 8 < tab) {
            const char *sha = sp1 + 1;
            char sh[8]; memcpy(sh, sha, 7); sh[7] = '\0';
            bool dup = false;
            for (int i = 0; i < cnt; i++) if (!strcmp(hashes[i], sh)) { dup = true; break; }
            if (!dup && strncmp(sh, "0000000", 7) != 0) {
                const char *msg = tab + 1;
                /* Strip common reflog prefixes like "commit: ", "commit (initial): ", "commit (amend): " */
                if (!strncmp(msg, "commit", 6)) {
                    const char *col = strchr(msg, ':');
                    if (col && col - msg < 24) { msg = col + 1; while (*msg == ' ') msg++; }
                }
                char subj[48]; snprintf(subj, sizeof(subj), "%s", msg);
                utf8_safe_trunc(subj, 40);
                snprintf(hashes[cnt], sizeof(hashes[cnt]), "%s", sh);
                append_fmt(out, cap, &pos, "%s%s %s", cnt ? "; " : "", sh, subj);
                cnt++;
            }
        }
        *end = saved;
        end = start;
    }
    free(buf);
}

/* Zero-fork: extract up to 6 top-level Makefile targets */
static void read_makefile_targets(const char *cwd, char *out, size_t cap) {
    if (!out || !cap) return;
    out[0] = '\0';
    char mp[4160]; join_path(mp, sizeof(mp), cwd, "Makefile");
    size_t flen = 0; char *txt = read_file_all(mp, 16384, &flen);
    if (!txt) return;
    size_t pos = 0; int cnt = 0;
    for (char *ln = txt; ln && *ln && cnt < 6; ) {
        char *nl = strchr(ln, '\n');
        if (nl) *nl = '\0';
        if (ln[0] && ln[0] != '#' && ln[0] != '\t' && ln[0] != ' ' && ln[0] != '.') {
            char *col = strchr(ln, ':');
            if (col && col > ln && col[1] != '=') {
                bool valid = true;
                for (char *q = ln; q < col; q++) {
                    unsigned char c = (unsigned char)*q;
                    if (!(isalnum(c) || c == '_' || c == '-' || c == '.')) { valid = false; break; }
                }
                if (valid && (size_t)(col - ln) < 40) {
                    *col = '\0';
                    append_fmt(out, cap, &pos, "%s%s", cnt ? "," : "", ln);
                    cnt++;
                }
            }
        }
        ln = nl ? nl + 1 : NULL;
    }
    free(txt);
}

int cmd_session_start(void) {
    const char *snap_mode = env_str2("AGY_TUNE_SNAPSHOT", NULL);
    if ((snap_mode && (!strcasecmp(snap_mode, "off") || !strcasecmp(snap_mode, "0") || !strcasecmp(snap_mode, "false")))
        || env_truthy("AGY_SESSION_START_DISABLED")) {
        puts("{}"); return 0;
    }
    /* Coexistence auto-yield: when agy-fast is installed & enabled, avoid injecting duplicate startup snapshots unless forced */
    bool force_snap = (snap_mode && !strcasecmp(snap_mode, "force"));
    if (!force_snap) {
        char gh[4096]; get_gemini_home(gh, sizeof(gh));
        if (agy_fast_is_enabled(gh)) { puts("{}"); return 0; }
    }

    char sbuf[16384], cwd[4096] = "", cid[128] = "", root_cid[128] = ""; size_t slen = 0; char *raw = read_stdin_all(sbuf, sizeof(sbuf), &slen);
    if (slen) {
        jval_str(jobj_get(raw, "conversationId"), cid, sizeof(cid));
        jval_str(jobj_get(raw, "rootConversationId"), root_cid, sizeof(root_cid));
        const char *ws = jobj_get(raw, "workspacePaths"); if (!ws) ws = jobj_get(raw, "workspace_paths");
        if (ws && *ws == '[') jval_str(skip_ws(ws + 1), cwd, sizeof(cwd));
        const char *ks[] = {"cwd","workspace","workspacePath","workspace_path","root",NULL};
        for (int i = 0; ks[i] && !cwd[0]; i++) jval_str(jobj_get(raw, ks[i]), cwd, sizeof(cwd));
    }
    if (raw != sbuf) free(raw);
    /* Subagent / swarm / workflow child auto-yield: rootConversationId != conversationId avoids injecting redundant top-level snapshots */
    if (!force_snap && root_cid[0] && cid[0] && strcmp(root_cid, cid) != 0) { puts("{}"); return 0; }
    if (!cwd[0] && !getcwd(cwd, sizeof(cwd))) { puts("{}"); return 0; }
    size_t cl = strlen(cwd); while (cl > 1 && cwd[cl-1] == '/') cwd[--cl] = '\0';
    struct stat cst; const char *hm = getenv("HOME");
    if (stat(cwd, &cst) != 0 || !S_ISDIR(cst.st_mode) || !strcmp(cwd,"/") || !strcmp(cwd,"/Users")
        || !strcmp(cwd,"/home") || !strcmp(cwd,"/System") || !strcmp(cwd,"/tmp") || !strcmp(cwd,"/private/tmp")
        || (hm && !strcmp(cwd, hm))) { puts("{}"); return 0; }

    char out[2048], br[128], gd[4120] = "", commits[256] = "", ml[512] = "";
    size_t pos = 0, mp = 0;
    append_fmt(out, sizeof(out), &pos, "[agy-tune snapshot] project=%s", base_name(cwd));
    if (read_git_dir(cwd, gd, sizeof(gd))) {
        if (read_git_branch(cwd, br, sizeof(br))) append_fmt(out, sizeof(out), &pos, "\ngit: %s", br);
        read_recent_commits(gd, commits, sizeof(commits));
        if (commits[0]) append_fmt(out, sizeof(out), &pos, "\ncommits: %s", commits);
    }

    char pkgp[4120]; join_path(pkgp, sizeof(pkgp), cwd, "package.json");
    FILE *pf = fopen(pkgp, "r");
    if (pf) {
        char pb[16384]; size_t pr = fread(pb, 1, sizeof(pb)-1, pf); fclose(pf); pb[pr] = '\0';
        const char *sc = jobj_get(pb, "scripts");
        if (sc && *sc == '{') {
            const char *p = skip_ws(sc + 1); int cnt = 0;
            while (*p && *p != '}' && cnt < 8) {
                char k[64]; p = parse_jstr(p, k, sizeof(k)); if (!p) break;
                p = skip_ws(p); if (*p != ':') break; p = skip_jval(p + 1); if (!p) break;
                append_fmt(ml, sizeof(ml), &mp, "%s%s", cnt++ ? "," : "npm: ", k);
                p = skip_ws(p); if (*p == ',') p = skip_ws(p + 1);
            }
        }
    }
    const char *mk[] = {"pyproject.toml","Makefile","Cargo.toml","go.mod",NULL};
    for (int i = 0; mk[i]; i++) {
        char fp[4120]; join_path(fp, sizeof(fp), cwd, mk[i]);
        if (access(fp, F_OK) == 0) {
            if (!strcmp(mk[i], "Makefile")) {
                char mt[160] = ""; read_makefile_targets(cwd, mt, sizeof(mt));
                if (mt[0]) append_fmt(ml, sizeof(ml), &mp, "%sMakefile(%s)", mp ? " | " : "", mt);
                else append_fmt(ml, sizeof(ml), &mp, "%sMakefile", mp ? " | " : "");
            } else {
                append_fmt(ml, sizeof(ml), &mp, "%s%s", mp ? " | " : "", mk[i]);
            }
        }
    }
    if (mp) append_fmt(out, sizeof(out), &pos, "\nmanifests: %s", ml);

    DIR *dp = opendir(cwd);
    if (dp) {
        size_t cap = 64, n = 0; int dated = 0, media = 0; struct dirent *de;
        DirEnt *ents = malloc(cap * sizeof(DirEnt));
        if (ents) {
            while ((de = readdir(dp))) {
                const char *nm = de->d_name;
                if (in_list(nm, SKIP_DIRS) || (nm[0]=='.' && strcmp(nm,".agents") && strcmp(nm,".github"))) continue;
                if (is_dated(nm)) { dated++; continue; }
                char fp[4120]; join_path(fp, sizeof(fp), cwd, nm); struct stat st;
                if (lstat(fp, &st) != 0) continue;
                bool is_dir = S_ISDIR(st.st_mode);
                if (!is_dir && has_ext(nm, BIN_EXTS)) { media++; continue; }
                if (n >= cap) {
                    if (cap >= 1024) continue;
                    cap *= 2;
                    DirEnt *ne = realloc(ents, cap * sizeof(DirEnt));
                    if (!ne) break;
                    ents = ne;
                }
                snprintf(ents[n].name, sizeof(ents[n].name), "%s", nm); ents[n++].is_dir = is_dir;
            }
            qsort(ents, n, sizeof(DirEnt), cmp_de);
            if (n > 0) {
                append_fmt(out, sizeof(out), &pos, "\ntree: ");
                for (size_t i = 0; i < n && i < 18 && pos < SNAP_MAX_BYTES - 48; i++) {
                    if (i) append_fmt(out, sizeof(out), &pos, ", ");
                    append_fmt(out, sizeof(out), &pos, "%s%s", ents[i].name, ents[i].is_dir ? "/" : "");
                    if (ents[i].is_dir) {
                        char sdp[4120]; join_path(sdp, sizeof(sdp), cwd, ents[i].name); DIR *sub = opendir(sdp);
                        if (sub) {
                            char sn[3][64]; int sc = 0; struct dirent *se;
                            while ((se = readdir(sub)) && sc < 3)
                                if (se->d_name[0]!='.' && !in_list(se->d_name, SKIP_DIRS)) snprintf(sn[sc++], 64, "%s", se->d_name);
                            closedir(sub);
                            if (sc) {
                                append_fmt(out, sizeof(out), &pos, "[");
                                for (int j = 0; j < sc; j++) append_fmt(out, sizeof(out), &pos, "%s%s", j ? "," : "", sn[j]);
                                append_fmt(out, sizeof(out), &pos, "]");
                            }
                        }
                    }
                }
                if (dated && pos < SNAP_MAX_BYTES - 24) append_fmt(out, sizeof(out), &pos, " (+%d dated)", dated);
                if (media && pos < SNAP_MAX_BYTES - 24) append_fmt(out, sizeof(out), &pos, " (+%d bin)", media);
            }
            free(ents);
        }
        closedir(dp);
    }
    if (pos > SNAP_MAX_BYTES) {
        utf8_safe_trunc(out, SNAP_MAX_BYTES - 16);
        strcat(out, "\n...(truncated)");
    }
    fputs("{\"injectSteps\":[{\"systemMessage\":{\"systemMessage\":\"", stdout);
    fprint_jstr(stdout, out, SNAP_MAX_BYTES);
    puts("\"}}]}");
    return 0;
}

/* ---- Opt-in Stop-Hook High-Context Auto-Compact (~2ms fast path) ---- */
int cmd_stop_compact(const char *argv0) {
    char sd[4096], sent[4128]; get_state_dir(sd, sizeof(sd), false);
    if (!auto_compact_enabled(sd)) { puts("{}"); return 0; }
    join_path(sent, sizeof(sent), sd, "paused");
    if (access(sent, F_OK) == 0) { puts("{}"); return 0; }

    long thresh = env_long2("AGY_TUNE_COMPACT_TOKENS", "AGY_COMPACT_IMMEDIATE_TOKENS", 220000, 0);
    if (thresh <= 0) { puts("{}"); return 0; }

    char sbuf[16384]; size_t rlen = 0; char *raw = read_stdin_all(sbuf, sizeof(sbuf), &rlen);
    if (!rlen) { puts("{}"); if (raw != sbuf) free(raw); return 0; }
    char cid[128] = "", last_in[256] = "", term_rsn[64] = "", tp[4200] = "";
    bool fully_idle = true, cont_active = false;
    jval_str(jobj_get(raw, "conversationId"), cid, sizeof(cid));
    jval_str(jobj_get(raw, "lastUserInput"), last_in, sizeof(last_in));
    jval_str(jobj_get(raw, "terminationReason"), term_rsn, sizeof(term_rsn));
    jval_str(jobj_get(raw, "transcriptPath"), tp, sizeof(tp));
    jval_bool(jobj_get(raw, "fullyIdle"), &fully_idle);
    jval_bool(jobj_get(raw, "continuationActive"), &cont_active);
    if (raw != sbuf) free(raw);
    if (!cid[0] || !fully_idle || cont_active) { puts("{}"); return 0; }
    if (term_rsn[0] && strcmp(term_rsn, "NO_TOOL_CALL") && strcmp(term_rsn, "TERMINAL_STEP_TYPE")) {
        puts("{}"); return 0;
    }

    const char *li = skip_ws(last_in);
    if (!strncasecmp(li, "/compact", 8) && (li[8] == '\0' || isspace((unsigned char)li[8]))) {
        puts("{}"); return 0;
    }

    char gdir[4096]; get_gemini_home(gdir, sizeof(gdir));
    const char *app = resolve_surface_dir(gdir, tp);
    if (!tp[0]) snprintf(tp, sizeof(tp), "%s/%s/brain/%s/.system_generated/logs/transcript.jsonl", gdir, app, cid);

    FILE *f = fopen(tp, "rb");
    if (!f) { puts("{}"); return 0; }
    fseek(f, 0, SEEK_END);
    long fsz = ftell(f);
    long off = fsz > 65536 ? fsz - 65536 : 0;
    fseek(f, off, SEEK_SET);
    size_t want = (size_t)(fsz - off);
    char *buf = malloc(want + 1);
    if (!buf) { fclose(f); puts("{}"); return 0; }
    size_t got = fread(buf, 1, want, f);
    buf[got] = '\0'; fclose(f);

    long used_tok = 0; bool already_compacted = false, seen_meaningful = false;
    char *end = buf + got;
    while (end > buf) {
        while (end > buf && (end[-1] == '\n' || end[-1] == '\r')) end--;
        if (end == buf) break;
        char *start = end;
        while (start > buf && start[-1] != '\n') start--;
        if (off > 0 && start == buf) break;
        char saved = *end; *end = '\0';
        if (!seen_meaningful) {
            if (strstr(start, "\"CHECKPOINT\"")) { already_compacted = true; seen_meaningful = true; }
            else if (strstr(start, "\"USER_INPUT\"")) {
                seen_meaningful = true;
                char ut[64] = "";
                const char *uv = jobj_get(start, "content"); if (!uv) uv = jobj_get(start, "text");
                if (jval_str(uv, ut, sizeof(ut))) {
                    const char *u = skip_ws(ut);
                    if (!strncasecmp(u, "/compact", 8) && (u[8] == '\0' || isspace((unsigned char)u[8]))) already_compacted = true;
                }
            } else if (strstr(start, "\"PLANNER_RESPONSE\"")) {
                seen_meaningful = true;
            }
        }
        if (used_tok == 0 && strstr(start, "\"PLANNER_RESPONSE\"")) {
            long it = 0, ct = 0;
            jval_long(jobj_get(start, "input_tokens"), &it);
            jval_long(jobj_get(start, "cache_read_tokens"), &ct);
            if (it + ct > 0) used_tok = it + ct;
        }
        *end = saved;
        end = start;
        if (used_tok > 0 && seen_meaningful) break;
    }
    free(buf);

    if (used_tok >= thresh && !already_compacted) {
        char cid12[16], rsn[96];
        snprintf(cid12, sizeof(cid12), "%.12s", cid);
        snprintf(rsn, sizeof(rsn), "auto-compact threshold %ld reached at %ld tok", thresh, used_tok);
        append_event("compact_trigger", cid12, used_tok, 0, rsn);
        char script[4096] = "./scripts/auto_compact.py";
        char self_rp[4096];
        if (argv0 && realpath(argv0, self_rp)) {
            char *s1 = strrchr(self_rp, '/');
            if (s1) { *s1 = '\0'; char *s2 = strrchr(self_rp, '/'); if (s2) *s2 = '\0'; snprintf(script, sizeof(script), "%s/scripts/auto_compact.py", self_rp); }
        }
        pid_t pid = fork();
        if (pid == 0) {
            setsid();
            int dn = open("/dev/null", O_RDWR);
            if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
            long delay = env_long2("AGY_TUNE_COMPACT_DELAY_SEC", "AGY_COMPACT_DELAY_SEC", 3, 0);
            if (delay > 0) sleep((unsigned int)delay);
            char th_s[32]; snprintf(th_s, sizeof(th_s), "%ld", thresh);
            static const char *const PYS[] = {"/opt/homebrew/bin/python3","/usr/local/bin/python3","/usr/bin/python3",NULL};
            for (int i = 0; PYS[i]; i++) {
                if (access(PYS[i], X_OK) == 0)
                    execl(PYS[i], PYS[i], script, "--conversation", cid, "--min-tokens", th_s, "--gemini-dir", gdir, "--app-data-dir", app, (char *)NULL);
            }
            execlp("python3", "python3", script, "--conversation", cid, "--min-tokens", th_s, "--gemini-dir", gdir, "--app-data-dir", app, (char *)NULL);
            _exit(127);
        }
    }
    puts("{}");
    return 0;
}

/* ---- One-Shot PreInvocation Post-Compact Workspace Restore (~1.5ms) ---- */
static void unquote_inplace(char *s) {
    size_t len = strlen(s);
    while (len >= 2 && s[0] == '"' && s[len - 1] == '"') {
        memmove(s, s + 1, len - 2);
        len -= 2;
        s[len] = '\0';
    }
}

typedef struct { uint64_t cid_h; long long step, fsize; } RestoreEnt;
typedef struct { uint32_t magic, count; RestoreEnt ents[MAX_RESTORE_ENTRIES]; } RestoreFile;

static bool restore_state_get(const char *sd, uint64_t cid_h, long *step_out, long long *sz_out) {
    char rp[4224]; join_path(rp, sizeof(rp), sd, "restore-state.bin");
    int fd = open(rp, O_RDONLY); if (fd < 0) return false;
    flock(fd, LOCK_SH);
    RestoreFile rf; memset(&rf, 0, sizeof(rf));
    ssize_t rd = pread(fd, &rf, sizeof(rf), 0);
    flock(fd, LOCK_UN); close(fd);
    if (rd < (ssize_t)(2 * sizeof(uint32_t)) || rf.magic != RESTORE_BIN_MAGIC) return false;
    int n = (int)(rf.count < MAX_RESTORE_ENTRIES ? rf.count : MAX_RESTORE_ENTRIES);
    for (int i = n - 1; i >= 0; i--) {
        if (rf.ents[i].cid_h == cid_h) { *step_out = (long)rf.ents[i].step; *sz_out = rf.ents[i].fsize; return true; }
    }
    return false;
}

static void restore_state_put(const char *sd, uint64_t cid_h, long step, long long fsize) {
    char rp[4224]; join_path(rp, sizeof(rp), sd, "restore-state.bin");
    int fd = open(rp, O_RDWR | O_CREAT, 0600); if (fd < 0) return;
    flock(fd, LOCK_EX);
    RestoreFile rf; memset(&rf, 0, sizeof(rf));
    ssize_t rd = pread(fd, &rf, sizeof(rf), 0);
    int n = 0;
    if (rd >= (ssize_t)(2 * sizeof(uint32_t)) && rf.magic == RESTORE_BIN_MAGIC) {
        int raw_n = (int)(rf.count < MAX_RESTORE_ENTRIES ? rf.count : MAX_RESTORE_ENTRIES);
        for (int i = 0; i < raw_n; i++) {
            if (rf.ents[i].cid_h != cid_h) {
                if (n != i) rf.ents[n] = rf.ents[i];
                n++;
            }
        }
    }
    if (n >= MAX_RESTORE_ENTRIES) { memmove(rf.ents, rf.ents + 1, (MAX_RESTORE_ENTRIES - 1) * sizeof(RestoreEnt)); n = MAX_RESTORE_ENTRIES - 1; }
    rf.ents[n].cid_h = cid_h; rf.ents[n].step = step; rf.ents[n].fsize = fsize; n++;
    rf.magic = RESTORE_BIN_MAGIC; rf.count = (uint32_t)n;
    size_t wl = 2 * sizeof(uint32_t) + (size_t)n * sizeof(RestoreEnt);
    ssize_t wr = pwrite(fd, &rf, wl, 0); (void)wr;
    if (ftruncate(fd, (off_t)wl) != 0) { /* best-effort shrink */ }
    flock(fd, LOCK_UN); close(fd);
}

int cmd_post_compact(void) {
    if (env_feature_disabled("AGY_TUNE_POST_COMPACT", "AGY_POST_COMPACT_DISABLE")) { puts("{}"); return 0; }
    char sd[4096], sent[4128]; get_state_dir(sd, sizeof(sd), false); join_path(sent, sizeof(sent), sd, "paused");
    if (access(sent, F_OK) == 0) { puts("{}"); return 0; }

    char sbuf[16384]; size_t rlen = 0; char *raw = read_stdin_all(sbuf, sizeof(sbuf), &rlen);
    if (!rlen) { puts("{}"); if (raw != sbuf) free(raw); return 0; }

    long inv_num = 0;
    if (jval_long(jobj_get(raw, "invocationNum"), &inv_num) && inv_num != 0) {
        if (raw != sbuf) free(raw);
        puts("{}"); return 0;
    }

    char cid[128] = "", cwd[4096] = "", tp[4200] = "", adir[4200] = "";
    const char *cv = jobj_get(raw, "conversationId"); if (!cv) cv = jobj_get(raw, "session_id");
    jval_str(cv, cid, sizeof(cid));
    jval_str(jobj_get(raw, "transcriptPath"), tp, sizeof(tp));
    jval_str(jobj_get(raw, "artifactDirectoryPath"), adir, sizeof(adir));
    const char *ws = jobj_get(raw, "workspacePaths"); if (!ws) ws = jobj_get(raw, "workspace_paths");
    if (ws && *ws == '[') jval_str(skip_ws(ws + 1), cwd, sizeof(cwd));
    if (!cwd[0]) jval_str(jobj_get(raw, "cwd"), cwd, sizeof(cwd));
    if (raw != sbuf) free(raw);
    if (!cid[0]) { puts("{}"); return 0; }

    if (!tp[0]) {
        char gdir[4096]; get_gemini_home(gdir, sizeof(gdir));
        const char *app = resolve_surface_dir(gdir, adir);
        snprintf(tp, sizeof(tp), "%s/%s/brain/%s/.system_generated/logs/transcript.jsonl", gdir, app, cid);
    }

    struct stat tpst;
    if (stat(tp, &tpst) != 0 || tpst.st_size <= 0) { puts("{}"); return 0; }
    long long fsz_ll = (long long)tpst.st_size;

    uint64_t cid_h = hash64(cid);
    long prev_step = 0; long long prev_sz = -1;
    if (restore_state_get(sd, cid_h, &prev_step, &prev_sz) && prev_sz == fsz_ll) {
        puts("{}"); return 0;
    }

    FILE *f = fopen(tp, "rb");
    if (!f) { puts("{}"); return 0; }
    long fsz = (long)fsz_ll;
    long off = fsz > 65536 ? fsz - 65536 : 0;
    if (prev_sz > 0 && fsz_ll > prev_sz && (fsz_ll - prev_sz) < 65000) {
        long inc_off = (long)(prev_sz > 256 ? prev_sz - 256 : 0);
        if (inc_off > off) off = inc_off;
    }
    fseek(f, off, SEEK_SET);
    size_t want = (size_t)(fsz - off);
    char *buf = malloc(want + 1);
    if (!buf) { fclose(f); puts("{}"); return 0; }
    size_t got = fread(buf, 1, want, f);
    buf[got] = '\0';

    long ckpt_step = 0, ckpt_byte_end = off;
    char *end = buf + got;
    while (end > buf) {
        while (end > buf && (end[-1] == '\n' || end[-1] == '\r')) end--;
        if (end == buf) break;
        char *start = end;
        while (start > buf && start[-1] != '\n') start--;
        if (off > 0 && start == buf) break;
        char saved = *end; *end = '\0';
        if (strstr(start, "\"CHECKPOINT\"")) {
            char tbuf[32] = "";
            if (jval_str(jobj_get(start, "type"), tbuf, sizeof(tbuf)) && !strcmp(tbuf, "CHECKPOINT")) {
                long sv = 0;
                if (jval_long(jobj_get(start, "step_index"), &sv) && sv > 0) ckpt_step = sv;
                else ckpt_step = off + (long)(start - buf) + 1;
                ckpt_byte_end = off + (long)(start - buf);
                *end = saved;
                break;
            }
        }
        *end = saved;
        end = start;
    }
    free(buf);
    if (ckpt_step <= 0 || (prev_step > 0 && prev_step >= ckpt_step)) {
        fclose(f);
        get_state_dir(sd, sizeof(sd), true);
        restore_state_put(sd, cid_h, prev_step, fsz_ll);
        puts("{}"); return 0;
    }
    clear_dedup_cache_for_session(cid);

    long scan_start = ckpt_byte_end > 262144 ? ckpt_byte_end - 262144 : 0;
    size_t scan_want = (size_t)(ckpt_byte_end - scan_start);
    char rpaths[5][512]; bool redit[5] = {false}; int rcnt = 0;
    if (scan_want > 0) {
        char *sdata = malloc(scan_want + 1);
        if (sdata) {
            fseek(f, scan_start, SEEK_SET);
            size_t sgot = fread(sdata, 1, scan_want, f);
            sdata[sgot] = '\0';
            char *se = sdata + sgot;
            while (se > sdata) {
                while (se > sdata && (se[-1] == '\n' || se[-1] == '\r')) se--;
                if (se == sdata) break;
                char *ss = se;
                while (ss > sdata && ss[-1] != '\n') ss--;
                if (scan_start > 0 && ss == sdata) break;
                char saved = *se; *se = '\0';
                if (strstr(ss, "\"PLANNER_RESPONSE\"") && strstr(ss, "\"tool_calls\"")) {
                    const char *tcs = strstr(ss, "\"tool_calls\":");
                    if (tcs) {
                        tcs = skip_ws(tcs + 13);
                        if (*tcs == '[') {
                            const char *items[32]; int nitems = 0;
                            const char *p = skip_ws(tcs + 1);
                            while (*p && *p != ']' && nitems < 32) {
                                if (*p == '{') items[nitems++] = p;
                                p = skip_jval(p); if (!p) break; p = skip_ws(p); if (*p == ',') p = skip_ws(p + 1);
                            }
                            for (int i = nitems - 1; i >= 0; i--) {
                                char tnm[48] = "", fp[512] = "";
                                jval_str(jobj_get(items[i], "name"), tnm, sizeof(tnm));
                                bool is_edit = (!strcmp(tnm,"edit_file") || !strcmp(tnm,"write_file") || !strcmp(tnm,"replace_file_content") || !strcmp(tnm,"multi_replace_file_content") || !strcmp(tnm,"write_to_file"));
                                bool is_read = (!strcmp(tnm,"read_file") || !strcmp(tnm,"view_file"));
                                if (!is_edit && !is_read) continue;
                                const char *ag = jobj_get(items[i], "args");
                                if (!ag || *ag != '{') continue;
                                const char *pks[] = {"Path","path","AbsolutePath","TargetFile",NULL};
                                for (int k = 0; pks[k] && !fp[0]; k++) jval_str(jobj_get(ag, pks[k]), fp, sizeof(fp));
                                unquote_inplace(fp);
                                if (fp[0] != '/') continue;
                                struct stat fst;
                                if (stat(fp, &fst) != 0 || !S_ISREG(fst.st_mode)) continue;
                                int idx = -1;
                                for (int j = 0; j < rcnt; j++) if (!strcmp(rpaths[j], fp)) { idx = j; break; }
                                if (idx >= 0) { if (is_edit) redit[idx] = true; }
                                else if (rcnt < 5) { snprintf(rpaths[rcnt], 512, "%s", fp); redit[rcnt] = is_edit; rcnt++; }
                            }
                        }
                    }
                }
                *se = saved;
                se = ss;
                if (rcnt >= 5) {
                    bool all_edit = true;
                    for (int j = 0; j < 5; j++) if (!redit[j]) { all_edit = false; break; }
                    if (all_edit) break;
                }
            }
            free(sdata);
        }
    }
    fclose(f);

    char br[128] = "";
    if (cwd[0]) read_git_branch(cwd, br, sizeof(br));

    get_state_dir(sd, sizeof(sd), true);
    restore_state_put(sd, cid_h, ckpt_step, fsz_ll);

    if (rcnt == 0 && !br[0]) { puts("{}"); return 0; }

    char msg[720], sp[104]; size_t pos = 0;
    append_fmt(msg, sizeof(msg), &pos, "[agy-tune post-compact]");
    if (br[0]) append_fmt(msg, sizeof(msg), &pos, " | branch=%.48s", br);
    if (rcnt > 0) {
        append_fmt(msg, sizeof(msg), &pos, " | pre-compact files: ");
        for (int i = 0; i < rcnt && pos < sizeof(msg) - 160; i++)
            append_fmt(msg, sizeof(msg), &pos, "%s[%s] %s", i ? ", " : "", redit[i] ? "edit" : "read", path_tail(rpaths[i], 56, sp, sizeof(sp)));
    }
    append_fmt(msg, sizeof(msg), &pos, " | Do not re-run completed side-effectful commands; read transcript.jsonl by line slice if earlier detail is needed.");

    char cid12[16], rsn[64];
    snprintf(cid12, sizeof(cid12), "%.12s", cid);
    snprintf(rsn, sizeof(rsn), "post_compact restored %d files", rcnt);
    append_event("post_compact", cid12, ckpt_step, 0, rsn);

    printf("{\"injectSteps\":[{\"systemMessage\":{\"systemMessage\":\"");
    fprint_jstr(stdout, msg, 700);
    puts("\"}}],\"terminationBehavior\":\"\"}");
    return 0;
}
