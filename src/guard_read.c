/* agy-tune PreToolUse read_file guard: tiered budgets (ranged vs unbounded), dedup v2, >120k image guard */
#include "agy_tune.h"

typedef struct { uint64_t sess, path; long long ts, mtime, size, s, e; } CacheEnt;
typedef struct { uint32_t magic, count; CacheEnt ents[MAX_CACHE_ENTRIES]; } DedupFile;

static void emit_deny(const char *act, const char *bn, long s, long e, const char *rsn, long saved_bytes, long saved_lines) {
    append_event_saved(act, bn, s, e, rsn, saved_bytes, saved_lines);
    fputs("{\"decision\":\"deny\",\"reason\":\"", stdout); fprint_jstr(stdout, rsn, 2048); puts("\"}");
}

static void emit_clamp(const char *bn, long s, long e, const char *rsn, long saved_bytes, long saved_lines) {
    append_event_saved("clamp", bn, s, e, rsn, saved_bytes, saved_lines);
    printf("{\"decision\":\"allow\",\"overwrite\":{\"StartLine\":%ld,\"EndLine\":%ld}}\n", s, e);
}

static bool dedup_cache_path(char *cp, size_t cap) {
    const char *ov = env_str2("AGY_TUNE_CACHE_FILE", "AGY_CONTEXT_GUARD_CACHE_FILE");
    if (ov && *ov) { snprintf(cp, cap, "%s", ov); return true; }
    char sd[4096], fn[64]; get_state_dir(sd, sizeof(sd), true);
    snprintf(fn, sizeof(fn), "read-cache-%lu.bin", (unsigned long)getuid());
    join_path(cp, cap, sd, fn);
    return true;
}

void clear_dedup_cache_for_session(const char *sess) {
    char cp[4160]; if (!dedup_cache_path(cp, sizeof(cp))) return;
    if (!sess || !*sess) { unlink(cp); return; }
    int fd = open(cp, O_RDWR); if (fd < 0) return;
    flock(fd, LOCK_EX);
    DedupFile df; memset(&df, 0, sizeof(df));
    ssize_t rd = pread(fd, &df, sizeof(df), 0);
    if (rd >= (ssize_t)(2 * sizeof(uint32_t)) && df.magic == DEDUP_BIN_MAGIC) {
        uint64_t sh = hash64(sess);
        int raw_n = (int)(df.count < MAX_CACHE_ENTRIES ? df.count : MAX_CACHE_ENTRIES), n = 0;
        for (int i = 0; i < raw_n; i++) {
            if (df.ents[i].sess != sh) {
                if (n != i) df.ents[n] = df.ents[i];
                n++;
            }
        }
        df.count = (uint32_t)n;
        size_t wl = 2 * sizeof(uint32_t) + (size_t)n * sizeof(CacheEnt);
        ssize_t wr = pwrite(fd, &df, wl, 0); (void)wr;
        if (ftruncate(fd, (off_t)wl) != 0) { /* best-effort shrink */ }
    }
    flock(fd, LOCK_UN); close(fd);
}

static CacheEnt *dedup_find_cover(DedupFile *df, int n, uint64_t sh, uint64_t ph, long long mt, long long sz, long p) {
    for (int i = n - 1; i >= 0; i--) {
        CacheEnt *c = &df->ents[i];
        if (c->sess == sh && c->path == ph && c->mtime == mt && c->size == sz && c->s <= p && c->e >= p) return c;
    }
    return NULL;
}

typedef struct { int mode; long cover_s, cover_e, trim_s, trim_e; long long age; } DedupHit;
/* mode: 0 = no overlap (range recorded), 1 = fully covered, 2 = partially covered (read trim_s..trim_e) */
static DedupHit check_dedup_record(const char *sess, const char *path, long s, long e, long long mt, long long sz, long ttl) {
    DedupHit out; memset(&out, 0, sizeof(out)); out.trim_s = s; out.trim_e = e;
    if (ttl == 0) return out;
    char cp[4160]; dedup_cache_path(cp, sizeof(cp));
    int fd = open(cp, O_RDWR | O_CREAT, 0600); if (fd < 0) return out;
    flock(fd, LOCK_EX);
    DedupFile df; memset(&df, 0, sizeof(df));
    ssize_t rd = pread(fd, &df, sizeof(df), 0);
    int n = 0; long long now = (long long)time(NULL);
    if (rd >= (ssize_t)(2 * sizeof(uint32_t)) && df.magic == DEDUP_BIN_MAGIC) {
        int raw_n = (int)(df.count < MAX_CACHE_ENTRIES ? df.count : MAX_CACHE_ENTRIES);
        for (int i = 0; i < raw_n; i++) {
            CacheEnt *ce = &df.ents[i];
            if (now >= ce->ts - 5 && (ttl < 0 || now - ce->ts <= ttl)) {
                if (n != i) df.ents[n] = *ce;
                n++;
            }
        }
    }
    uint64_t sh = hash64(sess ? sess : ""), ph = hash64(path ? path : "");
    long p = s; CacheEnt *first_cover = NULL;
    while (p <= e) {
        CacheEnt *ce = dedup_find_cover(&df, n, sh, ph, mt, sz, p);
        if (!ce) break;
        if (!first_cover) first_cover = ce;
        if (ce->e >= e) { p = e + 1; break; }
        p = (long)ce->e + 1;
    }
    if (p > e) {
        out.mode = 1;
        if (first_cover) { out.cover_s = (long)first_cover->s; out.cover_e = (long)first_cover->e; out.age = now >= first_cover->ts ? now - first_cover->ts : 0; }
        flock(fd, LOCK_UN); close(fd); return out;
    }
    long us = p, ue = p;
    while (ue < e) {
        CacheEnt *ce = dedup_find_cover(&df, n, sh, ph, mt, sz, ue + 1);
        if (ce) break;
        ue++;
    }
    long rs = s, re_ = e;
    if (!(us == s && ue == e)) { out.mode = 2; out.trim_s = us; out.trim_e = ue; rs = us; re_ = ue; }
    if (n >= MAX_CACHE_ENTRIES) { memmove(df.ents, df.ents + 1, (MAX_CACHE_ENTRIES - 1) * sizeof(CacheEnt)); n = MAX_CACHE_ENTRIES - 1; }
    CacheEnt *ne = &df.ents[n++]; memset(ne, 0, sizeof(*ne));
    ne->sess = sh; ne->path = ph; ne->ts = now; ne->mtime = mt; ne->size = sz; ne->s = rs; ne->e = re_;
    df.magic = DEDUP_BIN_MAGIC; df.count = (uint32_t)n;
    size_t wl = 2 * sizeof(uint32_t) + (size_t)n * sizeof(CacheEnt);
    ssize_t wr = pwrite(fd, &df, wl, 0); (void)wr;
    if (ftruncate(fd, (off_t)wl) != 0) { /* best-effort shrink */ }
    flock(fd, LOCK_UN); close(fd);
    return out;
}

static long clamp_fit_end(const char *path, long start, long max_lines, long max_bytes, long *fit_bytes_out) {
    if (fit_bytes_out) *fit_bytes_out = 0;
    int fd = open(path, O_RDONLY); if (fd < 0) return 0;
    char b[32768]; long cur = 1, total = 0, end = 0, fit_b = 0, limit = start + max_lines - 1; ssize_t r;
    while ((r = read(fd, b, sizeof(b))) > 0) {
        for (ssize_t i = 0; i < r; i++) {
            if (cur < start) { if (b[i] == '\n') cur++; continue; }
            if (cur > limit) { close(fd); if (fit_bytes_out) *fit_bytes_out = fit_b; return end; }
            total++;
            if (b[i] == '\n') {
                if (total <= max_bytes) { end = cur; fit_b = total; }
                else { close(fd); if (fit_bytes_out) *fit_bytes_out = fit_b; return end; }
                cur++;
                if (cur > limit) { close(fd); if (fit_bytes_out) *fit_bytes_out = fit_b; return end; }
            } else if (total > max_bytes) { close(fd); if (fit_bytes_out) *fit_bytes_out = fit_b; return end; }
        }
    }
    close(fd);
    if (total > 0 && total <= max_bytes && cur >= start && cur <= limit) { end = cur; fit_b = total; }
    if (fit_bytes_out) *fit_bytes_out = fit_b;
    return end;
}

static long range_bytes_cap(const char *path, long s, long e, long cap) {
    int fd = open(path, O_RDONLY); if (fd < 0) return 0;
    char b[32768]; long cur = 1, acc = 0; ssize_t r;
    while ((r = read(fd, b, sizeof(b))) > 0) {
        for (ssize_t i = 0; i < r; i++) {
            if (cur >= s && cur <= e && ++acc > cap) { close(fd); return acc; }
            if (b[i] == '\n' && ++cur > e) { close(fd); return acc; }
        }
    }
    close(fd); return acc;
}

static long latest_transcript_ctx_tokens(const char *tp) {
    if (!tp || !*tp) return 0;
    FILE *f = fopen(tp, "rb"); if (!f) return 0;
    fseek(f, 0, SEEK_END);
    long fsz = ftell(f);
    if (fsz <= 0) { fclose(f); return 0; }
    long off = fsz > 65536 ? fsz - 65536 : 0;
    fseek(f, off, SEEK_SET);
    size_t want = (size_t)(fsz - off);
    char *buf = malloc(want + 1);
    if (!buf) { fclose(f); return 0; }
    size_t got = fread(buf, 1, want, f);
    buf[got] = '\0'; fclose(f);
    long ctx = 0;
    char *end = buf + got;
    while (end > buf) {
        while (end > buf && (end[-1] == '\n' || end[-1] == '\r')) end--;
        if (end == buf) break;
        char *start = end;
        while (start > buf && start[-1] != '\n') start--;
        if (off > 0 && start == buf) break;
        char saved = *end; *end = '\0';
        if (strstr(start, "\"PLANNER_RESPONSE\"")) {
            long it = 0, ct = 0;
            jval_long(jobj_get(start, "input_tokens"), &it);
            jval_long(jobj_get(start, "cache_read_tokens"), &ct);
            if (it + ct > 0) { ctx = it + ct; *end = saved; break; }
        }
        *end = saved; end = start;
    }
    free(buf);
    return ctx;
}

int cmd_guard(void) {
    if (env_feature_disabled("AGY_TUNE_READ_GUARD", NULL)) { puts("{\"decision\":\"allow\"}"); return 0; }
    char sd[4096], pp[4128]; get_state_dir(sd, sizeof(sd), false); join_path(pp, sizeof(pp), sd, "paused");
    if (access(pp, F_OK) == 0) { puts("{\"decision\":\"allow\"}"); return 0; }
    char sbuf[65536]; size_t slen = 0; char *raw = read_stdin_all(sbuf, sizeof(sbuf), &slen);
    if (!slen) { puts("{\"decision\":\"allow\"}"); if (raw != sbuf) free(raw); return 0; }

    char tname[64] = "", path[4096] = "", sess[96] = "default", tp[4200] = "", adir[4200] = "";
    const char *args = NULL, *tc = jobj_get(raw, "toolCall");
    if (tc && *tc == '{') { jval_str(jobj_get(tc, "name"), tname, sizeof(tname)); args = jobj_get(tc, "args"); }
    else { jval_str(jobj_get(raw, "tool_name"), tname, sizeof(tname)); args = jobj_get(raw, "tool_input"); }
    if (strcmp(tname, "read_file") || !args || *args != '{') { puts("{\"decision\":\"allow\"}"); if (raw != sbuf) free(raw); return 0; }

    const char *sv = jobj_get(raw, "conversationId"); if (!sv) sv = jobj_get(raw, "sessionId"); if (!sv) sv = jobj_get(raw, "session_id");
    if (!jval_str(sv, sess, sizeof(sess)) || !sess[0]) {
        const char *es = env_str2("AGY_TUNE_SESSION_ID", "AGY_CONTEXT_GUARD_SESSION_ID");
        if (!es || !*es) es = getenv("AGY_SESSION_ID");
        snprintf(sess, sizeof(sess), "%s", (es && *es) ? es : "default");
    }
    for (char *q = sess; *q; q++) if (*q == '\t' || *q == '\n' || *q == '\r') *q = '_';
    jval_str(jobj_get(raw, "transcriptPath"), tp, sizeof(tp));
    if (!tp[0]) jval_str(jobj_get(raw, "transcript_path"), tp, sizeof(tp));
    jval_str(jobj_get(raw, "artifactDirectoryPath"), adir, sizeof(adir));
    const char *pv = jobj_get(args, "Path"); if (!pv) pv = jobj_get(args, "path");
    if (!jval_str(pv, path, sizeof(path)) || !path[0]) { puts("{\"decision\":\"allow\"}"); if (raw != sbuf) free(raw); return 0; }

    long s_l = 0, e_l = 0, b_off = 0;
    bool hs = jval_long(jobj_get(args, "StartLine"), &s_l) || jval_long(jobj_get(args, "start_line"), &s_l);
    bool he = jval_long(jobj_get(args, "EndLine"), &e_l) || jval_long(jobj_get(args, "end_line"), &e_l);
    bool hb = jval_long(jobj_get(args, "ByteOffset"), &b_off) || jval_long(jobj_get(args, "byte_offset"), &b_off);
    bool is_img_opt = jobj_get(args, "ImageOptions") != NULL;
    bool is_media_opt = jobj_get(args, "DocumentOptions") != NULL || jobj_get(args, "SpreadsheetOptions") != NULL ||
                        jobj_get(args, "AudioOptions") != NULL || jobj_get(args, "VideoOptions") != NULL;
    if (raw != sbuf) free(raw);

    struct stat st; if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) { puts("{\"decision\":\"allow\"}"); return 0; }

    /* Tiered budget resolution: ranged reads get wider ceiling unless user explicitly pins MAX_LINES / MAX_BYTES */
    bool explicit_ml = env_str2("AGY_TUNE_READ_MAX_LINES", "AGY_CONTEXT_GUARD_MAX_LINES") != NULL;
    bool explicit_mb = env_str2("AGY_TUNE_READ_MAX_BYTES", "AGY_CONTEXT_GUARD_MAX_BYTES") != NULL;
    long def_ml = he ? DEF_RANGED_MAX_LINES : DEF_UNBOUNDED_MAX_LINES;
    long def_mb = he ? DEF_RANGED_MAX_BYTES : DEF_UNBOUNDED_MAX_BYTES;
    long ml = explicit_ml ? env_long2("AGY_TUNE_READ_MAX_LINES", "AGY_CONTEXT_GUARD_MAX_LINES", def_ml, 1) : def_ml;
    long mb = explicit_mb ? env_long2("AGY_TUNE_READ_MAX_BYTES", "AGY_CONTEXT_GUARD_MAX_BYTES", def_mb, 1) : def_mb;
    long ds = env_long2("AGY_TUNE_DEDUP_SEC", "AGY_CONTEXT_GUARD_DEDUP_SEC", DEF_DEDUP_SEC, -1);
    long img_ctx = env_long2("AGY_TUNE_IMG_CTX_TOKENS", "AGY_CONTEXT_GUARD_IMG_CTX_TOKENS", DEF_IMG_CTX_TOKENS, 1);
    const char *me = env_str2("AGY_TUNE_READ_MODE", "AGY_CONTEXT_GUARD_MODE");
    bool clamp = !(me && !strcasecmp(me, "deny"));
    const char *bn = base_name(path); char msg[1600];

    if ((has_ext(path, IMG_EXTS) || is_img_opt) && !env_truthy2("AGY_TUNE_ALLOW_LONG_IMG", "AGY_CONTEXT_GUARD_ALLOW_LONG_IMG")) {
        if (!tp[0] && strcmp(sess, "default")) {
            char gdir[4096]; get_gemini_home(gdir, sizeof(gdir));
            const char *app = resolve_surface_dir(gdir, adir);
            snprintf(tp, sizeof(tp), "%s/%s/brain/%s/.system_generated/logs/transcript.jsonl", gdir, app, sess);
        }
        long cur_ctx = latest_transcript_ctx_tokens(tp);
        if (cur_ctx >= img_ctx) {
            snprintf(msg, sizeof(msg),
                     "context-guard: blocked image read of %s in ~%ldk ctx (>=%ldk) | override: AGY_TUNE_ALLOW_LONG_IMG=1 | next: delegate image inspection to a subagent returning text only.",
                     bn, cur_ctx / 1000, img_ctx / 1000);
            emit_deny("deny", bn, 0, 0, msg, (long)st.st_size, 0); return 0;
        }
    }
    if (is_img_opt || is_media_opt || has_ext(path, BIN_EXTS)) { puts("{\"decision\":\"allow\"}"); return 0; }
    if ((hs && s_l <= 0) || (he && e_l <= 0) || (hs && he && s_l > e_l)) {
        snprintf(msg, sizeof(msg), "context-guard: invalid range %ld-%ld for %s | next: pass 1-based StartLine<=EndLine.", s_l, e_l, bn);
        emit_deny("deny", bn, s_l, e_l, msg, 0, 0); return 0;
    }
    if (hb) { puts("{\"decision\":\"allow\"}"); return 0; }

    long eff_s = hs ? s_l : 1, eff_e = e_l;
    long unb_clamp = DEF_CLAMP_LINES < ml ? DEF_CLAMP_LINES : ml;
    bool need_clamp = false;
    long saved_clamp_bytes = 0, saved_clamp_lines = 0, known_bytes = -1;
    const char *clamp_reason = NULL;

    if (!hs && !he) {
        long fl = 0, fb = 0, cl_b = 0; scan_file_lb(path, ml, mb, unb_clamp, &fl, &fb, &cl_b);
        if (fl > ml || fb > mb) {
            long fit_b = 0;
            long fe = clamp ? clamp_fit_end(path, 1, unb_clamp, mb, &fit_b) : 0;
            if (fe >= 1) {
                eff_s = 1; eff_e = fe; need_clamp = true; known_bytes = fit_b;
                clamp_reason = fe < unb_clamp ? "clamped unbounded read to byte budget" : "clamped unbounded read";
                saved_clamp_bytes = (long)st.st_size > fit_b ? (long)st.st_size - fit_b : 0;
            } else if (fl <= ml && fb > mb) {
                snprintf(msg, sizeof(msg),
                         "context-guard: %s is %ldB (>%ldB, dense/minified) | override: AGY_TUNE_READ_MAX_BYTES | next: use rg/jq/head -c.",
                         bn, (long)st.st_size, mb);
                emit_deny("deny", bn, 1, fl, msg, (long)st.st_size, 0); return 0;
            } else {
                snprintf(msg, sizeof(msg),
                         "context-guard: %s exceeds unbounded budget (%ldL/%ldB) | override: AGY_TUNE_READ_MAX_LINES / AGY_TUNE_READ_MAX_BYTES | next: locate with rg -n then read <=%ldL slice.",
                         bn, ml, mb, unb_clamp);
                emit_deny("deny", bn, 1, fl, msg, (long)st.st_size, 0); return 0;
            }
        } else {
            eff_e = fl > 0 ? fl : 1;
            known_bytes = fb;
        }
    } else if (he) {
        long sp = eff_e - eff_s + 1;
        if (sp > ml) {
            /* Monotonic ranged clamp: clamp to ranged budget ml (400L) & mb (18 KiB), avoiding a 400->200 cliff */
            long req_b = range_bytes_cap(path, eff_s, eff_e, 1024 * 1024);
            long fit_b = 0;
            long fe = clamp ? clamp_fit_end(path, eff_s, ml, mb, &fit_b) : 0;
            if (fe >= eff_s) {
                eff_e = fe; need_clamp = true; known_bytes = fit_b;
                clamp_reason = fe < eff_s + ml - 1 ? "clamped oversized span to byte budget" : "clamped oversized span";
                saved_clamp_bytes = req_b > fit_b ? req_b - fit_b : 0;
                saved_clamp_lines = sp > (fe - eff_s + 1) ? sp - (fe - eff_s + 1) : 0;
            } else {
                snprintf(msg, sizeof(msg),
                         "context-guard: span %ld-%ld (%ldL) exceeds ranged budget (%ldL/%ldB) on %s | override: AGY_TUNE_READ_MAX_LINES | next: read <=%ldL within %ldB.",
                         eff_s, eff_e, sp, ml, mb, bn, ml, mb);
                emit_deny("deny", bn, eff_s, eff_e, msg, req_b, sp); return 0;
            }
        } else {
            long rb = range_bytes_cap(path, eff_s, eff_e, mb + 1);
            if (rb > mb) {
                long req_b = range_bytes_cap(path, eff_s, eff_e, 1024 * 1024);
                long fit_b = 0;
                long fe = clamp ? clamp_fit_end(path, eff_s, sp, mb, &fit_b) : 0;
                if (fe >= eff_s) {
                    eff_e = fe; need_clamp = true; known_bytes = fit_b;
                    clamp_reason = "clamped slice to byte budget";
                    saved_clamp_bytes = req_b > fit_b ? req_b - fit_b : 0;
                    saved_clamp_lines = sp > (fe - eff_s + 1) ? sp - (fe - eff_s + 1) : 0;
                } else {
                    snprintf(msg, sizeof(msg),
                             "context-guard: slice %ld-%ld of %s exceeds %ldB | override: AGY_TUNE_READ_MAX_BYTES | next: narrow range or use rg.",
                             eff_s, eff_e, bn, mb);
                    emit_deny("deny", bn, eff_s, eff_e, msg, req_b, sp); return 0;
                }
            } else {
                known_bytes = rb;
            }
        }
    } else {
        long req_b = range_bytes_cap(path, eff_s, 2000000000L, 1024 * 1024);
        long fit_b = 0;
        long fe = clamp ? clamp_fit_end(path, eff_s, unb_clamp, mb, &fit_b) : 0;
        if (fe >= eff_s) {
            eff_e = fe; need_clamp = true; known_bytes = fit_b;
            clamp_reason = fe < eff_s + unb_clamp - 1 ? "clamped open-ended read to byte budget" : "clamped open-ended read";
            saved_clamp_bytes = req_b > fit_b ? req_b - fit_b : 0;
        } else {
            snprintf(msg, sizeof(msg),
                     "context-guard: open-ended StartLine=%ld on %s | override: AGY_TUNE_READ_MAX_BYTES | next: set EndLine within %ldL and %ldB.",
                     eff_s, bn, unb_clamp, mb);
            emit_deny("deny", bn, eff_s, 0, msg, req_b, 0); return 0;
        }
    }

    long req_bytes = known_bytes >= 0 ? known_bytes : range_bytes_cap(path, eff_s, eff_e, mb + 1);
    if (req_bytes > mb) req_bytes = mb + 1;
    DedupHit dh = check_dedup_record(sess, path, eff_s, eff_e, (long long)st.st_mtime, (long long)st.st_size, ds);
    if (dh.mode == 1) {
        snprintf(msg, sizeof(msg),
                 "context-guard: duplicate read of %s lines %ld-%ld (covered by %ld-%ld %llds ago) | override: AGY_TUNE_DEDUP_SEC=0 | next: reuse context.",
                 bn, eff_s, eff_e, dh.cover_s, dh.cover_e, dh.age);
        emit_deny("dedup", bn, eff_s, eff_e, msg, req_bytes, eff_e - eff_s + 1); return 0;
    }
    if (dh.mode == 2) {
        long new_b = range_bytes_cap(path, dh.trim_s, dh.trim_e, mb + 1);
        long saved_b = req_bytes > new_b ? req_bytes - new_b : 0;
        long saved_l = (eff_e - eff_s + 1) - (dh.trim_e - dh.trim_s + 1);
        snprintf(msg, sizeof(msg),
                 "context-guard: trimmed duplicate lines %ld-%ld of %s; reading %ld-%ld | override: AGY_TUNE_DEDUP_SEC=0 | next: reuse context.",
                 eff_s, eff_e, bn, dh.trim_s, dh.trim_e);
        append_event_saved("dedup", bn, dh.trim_s, dh.trim_e, msg, saved_b, saved_l > 0 ? saved_l : 0);
        printf("{\"decision\":\"allow\",\"overwrite\":{\"StartLine\":%ld,\"EndLine\":%ld}}\n", dh.trim_s, dh.trim_e);
        return 0;
    }
    if (need_clamp) { emit_clamp(bn, eff_s, eff_e, clamp_reason, saved_clamp_bytes, saved_clamp_lines); return 0; }
    puts("{\"decision\":\"allow\"}"); return 0;
}
