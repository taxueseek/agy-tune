/* agy-tune PreToolUse run_command deterministic safety & SSD write-amplification guard */
#include "agy_tune.h"

static const char *const SECRET_CMDS[] = {"cat","head","tail","less","more","nl","bat","sed","awk","strings",NULL};
static const char *const CAT_RM_PATHS[] = {
    "/","/*","~","~/","$HOME","${HOME}","/home","/etc","/usr","/var","/boot","/root","/System","/Applications","/Library",NULL
};

static bool ci_has_phrase(const char *s, const char *w1, const char *w2) {
    size_t l1 = strlen(w1), l2 = strlen(w2);
    for (const char *p = s; *p; p++) {
        if (p > s && is_wch(p[-1])) continue;
        size_t i = 0;
        while (i < l1 && p[i] && tolower((unsigned char)p[i]) == tolower((unsigned char)w1[i])) i++;
        if (i != l1 || is_wch(p[l1])) continue;
        const char *q = p + l1;
        if (!isspace((unsigned char)*q)) continue;
        while (*q && isspace((unsigned char)*q)) q++;
        size_t j = 0;
        while (j < l2 && q[j] && tolower((unsigned char)q[j]) == tolower((unsigned char)w2[j])) j++;
        if (j == l2 && !is_wch(q[l2])) return true;
    }
    return false;
}

static void emit_cmd_dec(const char *dec, const char *cmd, const char *rsn) {
    char short_cmd[128]; snprintf(short_cmd, sizeof(short_cmd), "%.120s", cmd);
    append_event(!strcmp(dec, "deny") ? "cmd_deny" : "cmd_ask", short_cmd, 0, 0, rsn);
    fputs("{\"decision\":\"", stdout); fprint_jstr(stdout, dec, 32);
    fputs("\",\"reason\":\"", stdout); fprint_jstr(stdout, rsn, 512); puts("\"}");
}

static int tokenize_seg(const char *seg, char toks[][512], int max_t) {
    int n = 0; const char *p = seg;
    while (*p && n < max_t) {
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p) break;
        size_t k = 0; char q = 0;
        while (*p && (q || !isspace((unsigned char)*p))) {
            if (!q && (*p == '\'' || *p == '"')) { q = *p++; continue; }
            if (q && *p == q) { q = 0; p++; continue; }
            if (*p == '\\' && q != '\'' && p[1]) p++;
            if (k + 1 < 512) toks[n][k++] = *p;
            p++;
        }
        toks[n][k] = '\0'; n++;
    }
    return n;
}

static bool path_under_root(const char *path, const char *root) {
    if (!root || !*root) return false;
    size_t rl = strlen(root);
    while (rl > 1 && root[rl-1] == '/') rl--;
    if (strncmp(path, root, rl) != 0) return false;
    return path[rl] == '\0' || path[rl] == '/';
}

static void expand_target(const char *raw, char *out, size_t cap) {
    const char *hm = getenv("HOME"), *td = getenv("TMPDIR");
    if (raw[0] == '~' && (raw[1] == '\0' || raw[1] == '/') && hm && *hm)
        snprintf(out, cap, "%s%s", hm, raw + 1);
    else if (!strncmp(raw, "$HOME", 5) && (raw[5] == '\0' || raw[5] == '/') && hm && *hm)
        snprintf(out, cap, "%s%s", hm, raw + 5);
    else if (!strncmp(raw, "${HOME}", 7) && (raw[7] == '\0' || raw[7] == '/') && hm && *hm)
        snprintf(out, cap, "%s%s", hm, raw + 7);
    else if (!strncmp(raw, "$TMPDIR", 7) && (raw[7] == '\0' || raw[7] == '/') && td && *td)
        snprintf(out, cap, "%s%s", td, raw + 7);
    else if (!strncmp(raw, "${TMPDIR}", 9) && (raw[9] == '\0' || raw[9] == '/') && td && *td)
        snprintf(out, cap, "%s%s", td, raw + 9);
    else snprintf(out, cap, "%s", raw);
}

static bool has_parent_trav(const char *p) {
    const char *s = p;
    while (*s) {
        const char *sl = strchr(s, '/');
        size_t len = sl ? (size_t)(sl - s) : strlen(s);
        if (len == 2 && s[0] == '.' && s[1] == '.') return true;
        if (!sl) break;
        s = sl + 1;
    }
    return false;
}

static bool is_secret_path_seg(const char *seg) {
    if (ci_find(seg, ".env.example") || ci_find(seg, ".env.sample") || ci_find(seg, ".env.template") || ci_find(seg, ".env.schema"))
        return false;
    if (ci_find(seg, ".modal.toml") || ci_find(seg, "antigravity-oauth-token") || ci_find(seg, "oauth_creds.json"))
        return true;
    static const char *const SECRET_FILES[] = {
        ".aws/credentials", ".npmrc", ".netrc", ".pypirc", ".git-credentials",
        ".kube/config", "application_default_credentials.json", ".docker/config.json", NULL
    };
    for (int i = 0; SECRET_FILES[i]; i++) if (ci_find(seg, SECRET_FILES[i])) return true;
    const char *id = ci_find(seg, "id_rsa");
    if (!id) id = ci_find(seg, "id_ed25519");
    if (id) {
        size_t l = (id[3] == 'r' || id[3] == 'R') ? 6 : 10;
        char nx = id[l];
        if ((id == seg || strchr(" \t/\"'=", id[-1])) && (!nx || strchr(" \t\"';|&", nx))) return true;
    }
    const char *p = seg;
    while ((p = ci_find(p, ".env")) != NULL) {
        if (p == seg || strchr(" \t/\"'=", p[-1])) {
            const char *e = p + 4;
            if (!*e || strchr(" \t\"';|&", *e)) return true;
            static const char *const ENV_SUF[] = {".local",".prod",".production",".staging",".dev",".development",NULL};
            for (int i = 0; ENV_SUF[i]; i++) {
                size_t sl = strlen(ENV_SUF[i]);
                if (!strncasecmp(e, ENV_SUF[i], sl) && (!e[sl] || strchr(" \t\"';|&", e[sl]))) return true;
            }
        }
        p += 4;
    }
    return false;
}

typedef struct { char names[16][64]; int count; } SafeVarSet;

static bool is_valid_vname(const char *s, size_t len) {
    if (!len || len >= 64 || !(isalpha((unsigned char)s[0]) || s[0] == '_')) return false;
    for (size_t i = 1; i < len; i++) if (!(isalnum((unsigned char)s[i]) || s[i] == '_')) return false;
    return true;
}

static void safe_var_add(SafeVarSet *sv, const char *name) {
    if (!sv || !name || !*name) return;
    for (int i = 0; i < sv->count; i++) if (!strcmp(sv->names[i], name)) return;
    if (sv->count < 16) snprintf(sv->names[sv->count++], 64, "%s", name);
}

static void safe_var_remove(SafeVarSet *sv, const char *name) {
    if (!sv || !name || !*name) return;
    for (int i = 0; i < sv->count; i++) {
        if (!strcmp(sv->names[i], name)) {
            sv->names[i][0] = '\0';
            if (i + 1 < sv->count) memmove(sv->names[i], sv->names[i + 1], (size_t)(sv->count - i - 1) * 64);
            sv->count--;
            return;
        }
    }
}

static bool safe_var_has(const SafeVarSet *sv, const char *name) {
    if (!sv || !name || !*name) return false;
    for (int i = 0; i < sv->count; i++) if (!strcmp(sv->names[i], name)) return true;
    return false;
}

static bool is_agy_scratch_path(const char *p, const char *hm) {
    (void)hm;
    if (!p || !*p || has_parent_trav(p)) return false;
    char gdir[4096], gdir_rp[4096];
    get_gemini_home(gdir, sizeof(gdir));
    if (!gdir[0]) return false;
    const char *bases[2] = { gdir, realpath(gdir, gdir_rp) ? gdir_rp : NULL };
    static const char *const SURFS[] = {"antigravity-cli", "antigravity", "antigravity-ide", NULL};
    for (int bi = 0; bi < 2; bi++) {
        if (!bases[bi] || (bi == 1 && !strcmp(bases[0], bases[1]))) continue;
        for (int si = 0; SURFS[si]; si++) {
            char pref[4224];
            snprintf(pref, sizeof(pref), "%s/%s/brain/", bases[bi], SURFS[si]);
            size_t pl = strlen(pref);
            if (strncmp(p, pref, pl) == 0) {
                const char *sc = strstr(p + pl, "/scratch");
                if (sc && (sc[8] == '\0' || sc[8] == '/')) return true;
            }
        }
    }
    return false;
}

static int build_safe_rm_roots(const char *cwd, char roots[16][4096]) {
    const char *hm = getenv("HOME"), *td = getenv("TMPDIR");
    int nr = 0;
    snprintf(roots[nr++], 4096, "/tmp");
    snprintf(roots[nr++], 4096, "/private/tmp");
    if (td && *td && nr < 16) { snprintf(roots[nr++], 4096, "%s", td); char rp[4096]; if (realpath(td, rp) && nr < 16) snprintf(roots[nr++], 4096, "%s", rp); }
    if (hm && *hm) {
        if (nr < 16) snprintf(roots[nr++], 4096, "%s/tmp", hm);
        if (nr < 16) snprintf(roots[nr++], 4096, "%s/scratch", hm);
    }
    if (cwd && *cwd && nr < 16) {
        snprintf(roots[nr++], 4096, "%s", cwd);
        char rp[4096]; if (realpath(cwd, rp) && nr < 16) snprintf(roots[nr++], 4096, "%s", rp);
    }
    const char *extra = env_str2("AGY_TUNE_SAFE_RM_ROOTS", "AGY_SAFE_RM_ROOTS");
    if (extra && *extra) {
        const char *p = extra;
        while (*p && nr < 16) {
            const char *col = strchr(p, ':');
            size_t len = col ? (size_t)(col - p) : strlen(p);
            if (len > 0 && len < 4096) {
                char rawr[4096], ex[4096], rp[4096];
                memcpy(rawr, p, len); rawr[len] = '\0';
                expand_target(rawr, ex, sizeof(ex));
                if (ex[0] == '/' && !has_parent_trav(ex)) {
                    snprintf(roots[nr++], 4096, "%s", ex);
                    if (realpath(ex, rp) && strcmp(rp, ex) && nr < 16) snprintf(roots[nr++], 4096, "%s", rp);
                }
            }
            if (!col) break;
            p = col + 1;
        }
    }
    return nr;
}

static bool is_safe_var_ref(const char *rt, const SafeVarSet *sv) {
    if (!rt || rt[0] != '$' || !sv || !sv->count || has_parent_trav(rt)) return false;
    char vn[64] = ""; size_t k = 0;
    const char *p = rt + 1;
    if (*p == '{') {
        p++;
        while (*p && *p != '}' && k + 1 < sizeof(vn)) vn[k++] = *p++;
        if (*p != '}') return false;
        p++;
    } else {
        while (*p && (isalnum((unsigned char)*p) || *p == '_') && k + 1 < sizeof(vn)) vn[k++] = *p++;
    }
    vn[k] = '\0';
    if (!is_valid_vname(vn, k)) return false;
    if (*p != '\0' && *p != '/') return false;
    return safe_var_has(sv, vn);
}

static void track_safe_assignment(const char *seg, const char *cwd, SafeVarSet *sv) {
    if (!seg || !sv) return;
    const char *p = skip_ws(seg);
    if (!strncmp(p, "export ", 7) || !strncmp(p, "export\t", 7)) p = skip_ws(p + 7);
    else if (!strncmp(p, "local ", 6) || !strncmp(p, "local\t", 6)) p = skip_ws(p + 6);
    const char *eq = strchr(p, '=');
    if (!eq || eq == p) return;
    for (const char *c = p; c < eq; c++) if (*c == ' ' || *c == '\t') return;
    size_t vlen = (size_t)(eq - p);
    if (!is_valid_vname(p, vlen)) return;
    char vn[64]; memcpy(vn, p, vlen); vn[vlen] = '\0';
    const char *val = eq + 1;
    while (*val == ' ' || *val == '\t') val++;
    char rawv[1024]; snprintf(rawv, sizeof(rawv), "%s", val);
    size_t rl = strlen(rawv);
    while (rl > 0 && (rawv[rl-1] == ' ' || rawv[rl-1] == '\t' || rawv[rl-1] == '\r' || rawv[rl-1] == '\n')) rawv[--rl] = '\0';
    if (rl >= 2 && ((rawv[0] == '"' && rawv[rl-1] == '"') || (rawv[0] == '\'' && rawv[rl-1] == '\''))) {
        memmove(rawv, rawv + 1, rl - 2); rawv[rl - 2] = '\0';
    }
    bool is_safe = false;
    if (strstr(rawv, "$(mktemp") || strstr(rawv, "`mktemp")) {
        is_safe = true;
    } else if (rawv[0] && !has_parent_trav(rawv)) {
        const char *hm = getenv("HOME");
        char roots[16][4096]; int nr = build_safe_rm_roots(cwd, roots);
        char ex[4096], rp[4096], crp[4096]; expand_target(rawv, ex, sizeof(ex));
        const char *chk = realpath(ex, rp) ? rp : ex;
        const char *cwd_rp = realpath(cwd, crp) ? crp : cwd;
        if (strcmp(chk, cwd) && strcmp(chk, cwd_rp)) {
            if (is_agy_scratch_path(chk, hm)) is_safe = true;
            else {
                for (int r = 0; r < nr; r++) if (path_under_root(chk, roots[r])) { is_safe = true; break; }
            }
        }
    }
    if (is_safe) safe_var_add(sv, vn);
    else safe_var_remove(sv, vn);
}

static bool is_shell_name(const char *b) {
    return !strcmp(b, "sh") || !strcmp(b, "bash") || !strcmp(b, "zsh") || !strcmp(b, "dash") || !strcmp(b, "ksh");
}

static void strip_wrappers(char toks[][512], int nt, int *start_out) {
    int i = 0;
    for (int guard = 0; guard < 8 && i < nt; guard++) {
        const char *w = base_name(toks[i]);
        if (!strcmp(w, "sudo") || !strcmp(w, "doas")) {
            i++;
            while (i < nt && toks[i][0] == '-') {
                bool takes = (strlen(toks[i]) == 2 && strchr("ugpCDhrtT", toks[i][1])) ||
                             !strcmp(toks[i], "--user") || !strcmp(toks[i], "--group");
                i += takes ? 2 : 1;
            }
            continue;
        }
        if (!strcmp(w, "env")) {
            i++;
            while (i < nt && (toks[i][0] == '-' || strchr(toks[i], '='))) {
                bool takes = (strlen(toks[i]) == 2 && strchr("uSC", toks[i][1])) ||
                             !strcmp(toks[i], "--unset") || !strcmp(toks[i], "--chdir");
                i += takes ? 2 : 1;
            }
            continue;
        }
        if (!strcmp(w, "command") || !strcmp(w, "builtin") || !strcmp(w, "nohup") || !strcmp(w, "time") || !strcmp(w, "exec")) {
            i++;
            while (i < nt && toks[i][0] == '-') i++;
            continue;
        }
        break;
    }
    if (i > nt) i = nt;
    *start_out = i;
}

static int extract_subs(const char *seg, char subs[][1024], int max_subs) {
    int n = 0;
    for (int pass = 0; pass < 2 && n < max_subs; pass++) {
        char q = 0;
        for (const char *p = seg; *p && n < max_subs; p++) {
            if (q == '\'') { if (*p == '\'') q = 0; continue; }
            if (*p == '\\' && q != '\'' && p[1]) { p++; continue; }
            if (!q && (*p == '\'' || *p == '"')) { q = *p; continue; }
            if (q == '"' && *p == '"') { q = 0; continue; }
            if (pass == 0 && p[0] == '$' && p[1] == '(') {
                const char *s = p + 2, *e = s; int d = 1; char iq = 0;
                for (; *e; e++) {
                    if (iq == '\'') { if (*e == '\'') iq = 0; continue; }
                    if (*e == '\\' && iq != '\'' && e[1]) { e++; continue; }
                    if (!iq && (*e == '\'' || *e == '"')) { iq = *e; continue; }
                    if (iq == '"' && *e == '"') { iq = 0; continue; }
                    if (!iq && *e == '(') d++;
                    else if (!iq && *e == ')') { if (--d == 0) break; }
                }
                if (d == 0 && *e == ')' && e > s) {
                    size_t len = (size_t)(e - s); if (len >= 1024) len = 1023;
                    memcpy(subs[n], s, len); subs[n][len] = '\0'; n++;
                    p = e;
                }
            } else if (pass == 1 && *p == '`') {
                const char *s = p + 1, *e = s;
                while (*e && *e != '`') { if (*e == '\\' && e[1]) e++; e++; }
                if (*e == '`' && e > s) {
                    size_t len = (size_t)(e - s); if (len >= 1024) len = 1023;
                    memcpy(subs[n], s, len); subs[n][len] = '\0'; n++;
                    p = e;
                }
            }
        }
    }
    return n;
}

static bool remote_pipe_exec(const char *cmd) {
    if (!ci_find(cmd, "curl") && !ci_find(cmd, "wget")) return false;
    char q = 0;
    for (const char *p = cmd; *p; p++) {
        if (q == '\'') { if (*p == '\'') q = 0; continue; }
        if (*p == '\\' && q != '\'' && p[1]) { p++; continue; }
        if (!q && (*p == '\'' || *p == '"')) { q = *p; continue; }
        if (q == '"' && *p == '"') { q = 0; continue; }
        if (q) continue;
        if (*p == '|') {
            const char *n = p + 1;
            if (*n == '|' || *n == '&') { p++; continue; }
            while (*n == ' ' || *n == '\t') n++;
            if (!strncmp(n, "sh", 2) || !strncmp(n, "bash", 4) || !strncmp(n, "zsh", 3) ||
                !strncmp(n, "dash", 4) || !strncmp(n, "ksh", 3) || !strncmp(n, "/bin/sh", 7) || !strncmp(n, "/bin/bash", 9))
                return true;
        }
    }
    if ((ci_find(cmd, "<(") || ci_find(cmd, "< (")) && (ci_find(cmd, "sh ") || ci_find(cmd, "bash ") || ci_find(cmd, "zsh "))) return true;
    return false;
}

static bool guard_command_depth(const char *cmd, const char *cwd, SafeVarSet *sv, int depth,
                                const char **dec_out, char *rsn, size_t rcap);

static bool is_git_tag_readonly(char (*T)[512], int sub_i, int N) {
    bool query_flag = false, has_pos = false;
    for (int i = sub_i + 1; i < N; i++) {
        const char *a = T[i];
        if (!strcmp(a, "--")) { if (i + 1 < N) has_pos = true; break; }
        if (a[0] == '-' && a[1]) {
            if (!strcmp(a, "-a") || !strcmp(a, "--annotate") || !strcmp(a, "-s") || !strcmp(a, "--sign") ||
                !strcmp(a, "-u") || !strcmp(a, "--local-user") || !strcmp(a, "-f") || !strcmp(a, "--force") ||
                !strcmp(a, "-d") || !strcmp(a, "--delete") || !strcmp(a, "-m") || !strcmp(a, "--message") ||
                !strcmp(a, "-F") || !strcmp(a, "--file") || !strcmp(a, "-e") || !strcmp(a, "--edit") ||
                !strncmp(a, "--local-user=", 13) || !strncmp(a, "--message=", 10) || !strncmp(a, "--file=", 7))
                return false;
            if (!strcmp(a, "-l") || !strcmp(a, "--list") || !strcmp(a, "-v") || !strcmp(a, "--verify") ||
                !strcmp(a, "-i") || !strcmp(a, "--ignore-case") || !strcmp(a, "--merged") || !strcmp(a, "--no-merged") ||
                !strcmp(a, "--contains") || !strcmp(a, "--no-contains") || !strcmp(a, "--points-at") ||
                !strcmp(a, "--column") || !strcmp(a, "--no-column") || !strcmp(a, "--color") ||
                !strncmp(a, "-n", 2) || !strncmp(a, "--sort=", 7) || !strncmp(a, "--format=", 9) ||
                !strncmp(a, "--contains=", 11) || !strncmp(a, "--no-contains=", 14) ||
                !strncmp(a, "--merged=", 9) || !strncmp(a, "--no-merged=", 12) ||
                !strncmp(a, "--points-at=", 12) || !strncmp(a, "--column=", 9) || !strncmp(a, "--color=", 8)) {
                query_flag = true;
                if (!strcmp(a, "--sort") || !strcmp(a, "--format") || !strcmp(a, "--contains") ||
                    !strcmp(a, "--no-contains") || !strcmp(a, "--merged") || !strcmp(a, "--no-merged") ||
                    !strcmp(a, "--points-at")) {
                    if (i + 1 < N && T[i + 1][0] != '-') i++;
                }
                continue;
            }
            if (!strcmp(a, "--sort") || !strcmp(a, "--format")) {
                query_flag = true;
                if (i + 1 < N) i++;
                continue;
            }
            /* Short bundled flags: check for any mutating letter */
            if (a[1] != '-') {
                for (const char *c = a + 1; *c; c++) {
                    if (strchr("asufdmFe", *c)) return false;
                    if (strchr("lvni", *c)) query_flag = true;
                }
            }
        } else {
            has_pos = true;
        }
    }
    return query_flag || !has_pos;
}

static bool is_sql_exempt_cmd(const char *b0, char (*T)[512], int N) {
    if (!strcmp(b0, "rg") || !strcmp(b0, "grep") || !strcmp(b0, "egrep") || !strcmp(b0, "fgrep")) return true;
    if (!strcmp(b0, "git")) {
        for (int i = 1; i < N; i++) {
            if (!strcmp(T[i], "-C") || !strcmp(T[i], "-c") || !strcmp(T[i], "--git-dir") || !strcmp(T[i], "--work-tree")) { i++; continue; }
            if (T[i][0] == '-') continue;
            return !strcmp(T[i], "commit") || !strcmp(T[i], "log") || !strcmp(T[i], "diff") ||
                   !strcmp(T[i], "show") || !strcmp(T[i], "grep") || !strcmp(T[i], "status") ||
                   !strcmp(T[i], "tag") || !strcmp(T[i], "branch");
        }
    }
    return false;
}

static bool check_segment_guard(const char *seg, const char *cwd, SafeVarSet *sv, int depth,
                                const char **dec_out, char *rsn, size_t rcap) {
    if (depth < 3) {
        char subs[8][1024]; int ns = extract_subs(seg, subs, 8);
        for (int i = 0; i < ns; i++)
            if (guard_command_depth(subs[i], cwd, sv, depth + 1, dec_out, rsn, rcap)) return true;
    }
    char toks[32][512]; int nt = tokenize_seg(seg, toks, 32);
    if (nt <= 0) return false;
    int off = 0; strip_wrappers(toks, nt, &off);
    if (off >= nt) return false;
    char (*T)[512] = toks + off; int N = nt - off;
    const char *b0 = base_name(T[0]);

    if (is_shell_name(b0)) {
        for (int i = 1; i < N; i++) if (!strcmp(T[i], "-c") && i + 1 < N) {
            if (depth >= 3) {
                *dec_out = "force_ask"; snprintf(rsn, rcap, "cmd-guard: nested shell command exceeds inspection depth"); return true;
            }
            return guard_command_depth(T[i + 1], cwd, sv, depth + 1, dec_out, rsn, rcap);
        }
    }

    if (!strcmp(b0, "rm")) {
        bool hr = false, eo = false;
        const char *targs[32]; int nta = 0;
        for (int i = 1; i < N; i++) {
            if (!eo && !strcmp(T[i], "--")) { eo = true; continue; }
            if (!eo && T[i][0] == '-' && T[i][1]) {
                if (T[i][1] == '-') {
                    if (!strcmp(T[i], "--recursive")) hr = true;
                } else {
                    for (const char *c = T[i] + 1; *c; c++) if (*c == 'r' || *c == 'R') { hr = true; break; }
                }
            } else if (nta < 32) targs[nta++] = T[i];
        }
        if (hr) {
            const char *hm = getenv("HOME");
            char roots[16][4096]; int nr = build_safe_rm_roots(cwd, roots);
            char crp[4096]; const char *cwd_rp = realpath(cwd, crp) ? crp : cwd;
            for (int i = 0; i < nta; i++) {
                const char *rt = targs[i];
                char norm[512]; snprintf(norm, sizeof(norm), "%s", rt);
                size_t nl = strlen(norm); while (nl > 1 && norm[nl-1] == '/') norm[--nl] = '\0';
                if (!strcmp(norm, ".") || !strcmp(norm, "..")) {
                    *dec_out = "force_ask"; snprintf(rsn, rcap, "cmd-guard: recursive rm on workspace/parent path (%s) requires confirmation", rt); return true;
                }
                if (in_list(rt, CAT_RM_PATHS) || in_list(norm, CAT_RM_PATHS) || (hm && *hm && (!strcmp(norm, hm) || !strcmp(norm, "~") || !strcmp(norm, "~/")))) {
                    *dec_out = "deny"; snprintf(rsn, rcap, "cmd-guard: blocked recursive rm on critical path (%s)", rt); return true;
                }
                if (rt[0] == '/' || rt[0] == '~' || rt[0] == '$') {
                    bool safe = is_safe_var_ref(rt, sv);
                    if (!safe) {
                        char ex[4096], rp[4096]; expand_target(rt, ex, sizeof(ex));
                        size_t el = strlen(ex); while (el > 1 && ex[el-1] == '/') ex[--el] = '\0';
                        const char *chk = realpath(ex, rp) ? rp : ex;
                        if (!strcmp(chk, cwd) || !strcmp(chk, cwd_rp)) {
                            *dec_out = "force_ask"; snprintf(rsn, rcap, "cmd-guard: recursive rm on workspace root (%s) requires confirmation", rt); return true;
                        }
                        if (is_agy_scratch_path(chk, hm)) safe = true;
                        else {
                            for (int r = 0; r < nr; r++) if (path_under_root(chk, roots[r])) { safe = true; break; }
                        }
                    }
                    if (!safe) {
                        *dec_out = "force_ask";
                        snprintf(rsn, rcap, "cmd-guard: recursive rm outside workspace/tmp (%s) requires confirmation | override: AGY_TUNE_SAFE_RM_ROOTS", rt);
                        return true;
                    }
                } else if (has_parent_trav(rt)) {
                    *dec_out = "force_ask"; snprintf(rsn, rcap, "cmd-guard: recursive rm with parent traversal (%s) requires confirmation", rt); return true;
                }
            }
        }
    }

    if (in_list(b0, SECRET_CMDS) && is_secret_path_seg(seg)) {
        *dec_out = "deny"; snprintf(rsn, rcap, "cmd-guard: blocked printing secret or .env file to stdout | override: AGY_TUNE_CMD_GUARD=0"); return true;
    }

    if (!strcmp(b0, "git")) {
        int sub_i = -1;
        for (int i = 1; i < N; i++) {
            if (!strcmp(T[i], "-C") || !strcmp(T[i], "-c") || !strcmp(T[i], "--git-dir") || !strcmp(T[i], "--work-tree")) { i++; continue; }
            if (T[i][0] == '-') continue;
            sub_i = i; break;
        }
        if (sub_i > 0) {
            const char *sub = T[sub_i];
            if (!strcmp(sub, "push")) {
                *dec_out = "force_ask"; snprintf(rsn, rcap, "cmd-guard: git push requires explicit user confirmation"); return true;
            } else if (!strcmp(sub, "tag")) {
                if (!is_git_tag_readonly(T, sub_i, N)) {
                    *dec_out = "force_ask"; snprintf(rsn, rcap, "cmd-guard: git tag creation/deletion requires explicit user confirmation"); return true;
                }
            } else if (!strcmp(sub, "reset")) {
                for (int i = sub_i + 1; i < N; i++) if (!strcmp(T[i], "--hard")) {
                    *dec_out = "force_ask"; snprintf(rsn, rcap, "cmd-guard: git reset --hard or git clean -f requires confirmation"); return true;
                }
            } else if (!strcmp(sub, "clean")) {
                for (int i = sub_i + 1; i < N; i++) if (T[i][0] == '-' && T[i][1] != '-' && strchr(T[i] + 1, 'f')) {
                    *dec_out = "force_ask"; snprintf(rsn, rcap, "cmd-guard: git reset --hard or git clean -f requires confirmation"); return true;
                }
            }
        }
    }

    if (!strcmp(b0, "docker") && N >= 3) {
        if ((!strcmp(T[1], "system") && !strcmp(T[2], "prune")) ||
            (!strcmp(T[1], "volume") && (!strcmp(T[2], "prune") || !strcmp(T[2], "rm")))) {
            *dec_out = "force_ask"; snprintf(rsn, rcap, "cmd-guard: docker prune/volume rm requires confirmation"); return true;
        }
    }

    if (!is_sql_exempt_cmd(b0, T, N) &&
        (ci_has_phrase(seg, "drop", "database") || ci_has_phrase(seg, "drop", "schema") ||
         ci_has_phrase(seg, "drop", "table") || ci_has_phrase(seg, "truncate", "table"))) {
        *dec_out = "force_ask"; snprintf(rsn, rcap, "cmd-guard: destructive SQL (DROP/TRUNCATE) requires confirmation"); return true;
    }
    return false;
}

static bool guard_command_depth(const char *cmd, const char *cwd, SafeVarSet *sv, int depth,
                                const char **dec_out, char *rsn, size_t rcap) {
    const char *p = cmd;
    while (*p) {
        char seg[4096]; size_t k = 0; char q = 0;
        while (*p) {
            if (!q && (*p == ';' || *p == '&' || *p == '|' || *p == '\n')) {
                while (*p == ';' || *p == '&' || *p == '|' || *p == '\n') p++;
                break;
            }
            if (!q && (*p == '\'' || *p == '"')) q = *p;
            else if (q && *p == q) q = 0;
            else if (*p == '\\' && q != '\'' && p[1] && k + 2 < sizeof(seg)) { seg[k++] = *p++; seg[k++] = *p++; continue; }
            if (k + 1 < sizeof(seg)) seg[k++] = *p;
            p++;
        }
        seg[k] = '\0';
        track_safe_assignment(seg, cwd, sv);
        if (check_segment_guard(seg, cwd, sv, depth, dec_out, rsn, rcap)) return true;
    }
    return false;
}

static bool has_unquoted_redirect(const char *s) {
    char q = 0;
    for (const char *p = s; *p; p++) {
        if (!q && (*p == '\'' || *p == '"')) q = *p;
        else if (q && *p == q) q = 0;
        else if (*p == '\\' && q != '\'' && p[1]) { p++; continue; }
        else if (!q && *p == '>') return true;
    }
    return false;
}

int cmd_shell_guard(void) {
    if (env_feature_disabled("AGY_TUNE_CMD_GUARD", "AGY_CMD_GUARD_DISABLE")) { puts("{\"decision\":\"allow\"}"); return 0; }
    char sd[4096], sent[4128]; get_state_dir(sd, sizeof(sd), false); join_path(sent, sizeof(sent), sd, "paused");
    if (access(sent, F_OK) == 0) { puts("{\"decision\":\"allow\"}"); return 0; }

    char sbuf[16384]; size_t rlen = 0; char *raw = read_stdin_all(sbuf, sizeof(sbuf), &rlen);
    if (!rlen) { puts("{\"decision\":\"allow\"}"); if (raw != sbuf) free(raw); return 0; }
    const char *tc = jobj_get(raw, "toolCall");
    char tname[64] = "";
    if (!tc || !jval_str(jobj_get(tc, "name"), tname, sizeof(tname)) || strcmp(tname, "run_command") != 0) {
        puts("{\"decision\":\"allow\"}"); if (raw != sbuf) free(raw); return 0;
    }
    const char *args = jobj_get(tc, "args");
    char cmd[8192] = "", cwd[4096] = "";
    const char *cv = args ? jobj_get(args, "CommandLine") : NULL;
    if (!cv && args) cv = jobj_get(args, "command");
    if (!jval_str(cv, cmd, sizeof(cmd)) || !cmd[0]) {
        puts("{\"decision\":\"allow\"}"); if (raw != sbuf) free(raw); return 0;
    }
    bool is_daemon = false;
    if (args) jval_bool(jobj_get(args, "IsDaemon"), &is_daemon);
    jval_str(jobj_get(raw, "cwd"), cwd, sizeof(cwd));
    if (raw != sbuf) free(raw);

    const char *dec = NULL; char rsn[512] = "";
    SafeVarSet sv; memset(&sv, 0, sizeof(sv));
    if (guard_command_depth(cmd, cwd, &sv, 0, &dec, rsn, sizeof(rsn))) {
        emit_cmd_dec(dec, cmd, rsn); return 0;
    }

    if (remote_pipe_exec(cmd)) {
        emit_cmd_dec("force_ask", cmd, "cmd-guard: remote download piped into a shell requires confirmation");
        return 0;
    }

    if ((ci_find(cmd, "agy plugin disable") || ci_find(cmd, "agy plugin uninstall")) && ci_find(cmd, "agy-tune")) {
        emit_cmd_dec("force_ask", cmd, "cmd-guard: disabling or removing agy-tune requires confirmation");
        return 0;
    }

    if (is_daemon && !env_feature_disabled("AGY_TUNE_SSD_GUARD", "AGY_SSD_GUARD_DISABLE") && !has_unquoted_redirect(cmd)) {
        emit_cmd_dec("force_ask", cmd, "cmd-guard: daemon without output redirection may trigger agy O(T^2) task-*.log SSD write amplification | override: AGY_TUNE_SSD_GUARD=0 | next: add '> /tmp/daemon.log 2>&1'");
        return 0;
    }

    puts("{\"decision\":\"allow\"}");
    return 0;
}
