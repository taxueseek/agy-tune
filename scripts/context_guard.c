/* agy-tune unified native C99 engine: guard | cmd-guard | stop-compact | post-compact | session-start | audit | doctor | ledger | check | status | pause | resume */
#define _DEFAULT_SOURCE
#define _DARWIN_C_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define DEF_MAX_LINES 250
#define DEF_CLAMP_LINES 200
#define DEF_MAX_BYTES 9011 /* 8.8 KiB: stay under Antigravity's ~10 KB tool-output spill cliff */
#define DEF_DEDUP_SEC -1
#define DEF_IMG_CTX_TOKENS 120000
#define EVENT_ROTATE_BYTES 262144
#define MAX_CACHE_ENTRIES 128
#define MAX_RESTORE_ENTRIES 64
#define SNAP_MAX_BYTES 800
#define AUDIT_CACHE_MAGIC 0x41475932u
#define DEDUP_BIN_MAGIC 0x41474433u
#define RESTORE_BIN_MAGIC 0x41475231u

static const char *const BIN_EXTS[] = {".png",".jpg",".jpeg",".gif",".webp",".bmp",".ico",".svg",".pdf",".mp4",".mov",".mp3",".wav",".m4a",".zip",".tar",".gz",".7z",".db",".sqlite",".pb",".woff",".woff2",NULL};
static const char *const IMG_EXTS[] = {".png",".jpg",".jpeg",".webp",".gif",".bmp",NULL};
static const char *const SKIP_DIRS[] = {".git",".hg",".svn","node_modules","dist","build","__pycache__",".venv","venv",".next",".nuxt","target",".cache","coverage",".trash",".pytest_cache",".mypy_cache",".ruff_cache",NULL};

static long env_long(const char *k, long def, long minv) {
    const char *v = getenv(k);
    if (!v || !*v) return def;
    char *e = NULL; long n = strtol(v, &e, 10);
    return (e != v && !*e && n >= minv) ? n : def;
}
static bool env_truthy(const char *k) {
    const char *v = getenv(k);
    return v && (!strcasecmp(v,"1") || !strcasecmp(v,"true") || !strcasecmp(v,"yes") || !strcasecmp(v,"on"));
}
static bool has_ext(const char *p, const char *const *exts) {
    const char *d = strrchr(p, '.');
    if (!d) return false;
    for (int i = 0; exts[i]; i++) if (!strcasecmp(d, exts[i])) return true;
    return false;
}
static bool in_list(const char *s, const char *const *lst) {
    for (int i = 0; lst[i]; i++) if (!strcmp(s, lst[i])) return true;
    return false;
}
static const char *base_name(const char *p) { const char *s = strrchr(p, '/'); return s ? s + 1 : p; }
static void join_path(char *o, size_t c, const char *a, const char *b) {
    size_t l = strlen(a); snprintf(o, c, "%s%s%s", a, (l && a[l-1]=='/')?"":"/", b);
}

static void get_gemini_home(char *out, size_t cap) {
    const char *gh = getenv("AGY_HOME");
    if (!gh || !*gh) gh = getenv("AGY_GEMINI_DIR");
    if (gh && *gh) { snprintf(out, cap, "%s", gh); return; }
    const char *hm = getenv("HOME");
    snprintf(out, cap, "%s/.gemini", hm ? hm : "");
}

static const char *get_app_data_dir(const char *gh) {
    const char *app = getenv("AGY_APP_DATA_DIR");
    if (app && *app) return app;
    if (gh && *gh) {
        char p1[4200], p2[4200]; struct stat st;
        join_path(p1, sizeof(p1), gh, "antigravity-cli");
        if (stat(p1, &st) == 0 && S_ISDIR(st.st_mode)) return "antigravity-cli";
        join_path(p2, sizeof(p2), gh, "antigravity");
        if (stat(p2, &st) == 0 && S_ISDIR(st.st_mode)) return "antigravity";
    }
    return "antigravity-cli";
}

static void get_state_dir(char *out, size_t cap, bool create) {
    const char *v = getenv("AGY_CONTEXT_GUARD_DATA_DIR");
    if (v && *v) snprintf(out, cap, "%s", v);
    else if ((v = getenv("PLUGIN_DATA")) && *v) snprintf(out, cap, "%s", v);
    else {
        char gh[4096], pd[4200] = "", par[4200]; struct stat st;
        get_gemini_home(gh, sizeof(gh));
        const char *app = get_app_data_dir(gh);
        if (gh[0]) snprintf(pd, sizeof(pd), "%s/%s/plugin_data/agy-tune", gh, app);
        snprintf(par, sizeof(par), "%s", pd);
        char *sl = strrchr(par, '/'); if (sl) *sl = '\0';
        if (pd[0] && (stat(pd, &st) == 0 || stat(par, &st) == 0)) snprintf(out, cap, "%s", pd);
        else {
            const char *t = getenv("TMPDIR"); if (!t || !*t) t = "/tmp";
            size_t l = strlen(t);
            snprintf(out, cap, "%s%sagy-tune-data-%lu", t, (l && t[l-1]=='/')?"":"/", (unsigned long)getuid());
        }
    }
    if (create) mkdir(out, 0700);
}

static bool auto_compact_enabled(const char *sd) {
    if (env_truthy("AGY_AUTO_COMPACT_DISABLE") || env_truthy("AGY_COMPACT_DISABLE")) return false;
    if (env_truthy("AGY_AUTO_COMPACT")) return true;
    if (!sd || !*sd) return false;
    char sent[4160]; join_path(sent, sizeof(sent), sd, "auto-compact.enabled");
    return access(sent, F_OK) == 0;
}

static void fprint_jstr(FILE *fp, const char *s, size_t maxc) {
    for (size_t n = 0; s && *s && n < maxc; s++, n++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"') fputs("\\\"", fp); else if (c == '\\') fputs("\\\\", fp);
        else if (c == '\n') fputs("\\n", fp); else if (c == '\r') fputs("\\r", fp);
        else if (c == '\t') fputs("\\t", fp); else if (c < 0x20) fprintf(fp, "\\u%04x", c);
        else fputc(c, fp);
    }
}

static void append_fmt(char *buf, size_t cap, size_t *pos, const char *fmt, ...) {
    if (!buf || !cap || !pos || *pos >= cap - 1) return;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf + *pos, cap - *pos, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    size_t remain = cap - 1 - *pos;
    *pos = ((size_t)n >= remain) ? cap - 1 : (*pos + (size_t)n);
}

static const char *path_tail(const char *p, size_t keep, char *out, size_t cap) {
    size_t l = strlen(p ? p : "");
    if (l <= keep) { snprintf(out, cap, "%s", p ? p : ""); return out; }
    const char *s = p + (l - keep);
    while (*s && ((unsigned char)*s & 0xC0) == 0x80) s++;
    snprintf(out, cap, "...%s", s);
    return out;
}

static char *read_stdin_all(char *sbuf, size_t scap, size_t *out_len) {
    size_t len = 0, cap = scap; char *buf = sbuf;
    for (;;) {
        if (len + 4096 >= cap) {
            if (cap >= 2*1024*1024) break;
            size_t nc = cap * 2; char *nb = (buf == sbuf) ? malloc(nc) : realloc(buf, nc);
            if (!nb) break;
            if (buf == sbuf) memcpy(nb, sbuf, len);
            buf = nb; cap = nc;
        }
        ssize_t r = read(STDIN_FILENO, buf + len, cap - len - 1);
        if (r <= 0) break;
        len += (size_t)r;
    }
    buf[len] = '\0'; if (out_len) *out_len = len; return buf;
}

/* ---- Minimal JSON scanner ---- */
static const char *skip_ws(const char *p) { while (*p && isspace((unsigned char)*p)) p++; return p; }
static const char *parse_jstr(const char *p, char *out, size_t cap) {
    if (*p != '"') return NULL;
    p++; size_t n = 0;
    while (*p && *p != '"') {
        if (*p == '\\' && p[1]) {
            p++; char c = *p;
            if (c == 'n') c = '\n'; else if (c == 'r') c = '\r'; else if (c == 't') c = '\t';
            else if (c == 'u' && isxdigit((unsigned char)p[1]) && isxdigit((unsigned char)p[2])
                     && isxdigit((unsigned char)p[3]) && isxdigit((unsigned char)p[4])) {
                unsigned u = 0;
                for (int i = 1; i <= 4; i++) u = (u<<4) | (unsigned)(isdigit((unsigned char)p[i])?p[i]-'0':tolower((unsigned char)p[i])-'a'+10);
                p += 5;
                if (out && cap) {
                    if (u < 0x80 && n+1 < cap) out[n++] = (char)u;
                    else if (u < 0x800 && n+2 < cap) { out[n++]=(char)(0xC0|(u>>6)); out[n++]=(char)(0x80|(u&63)); }
                    else if (n+3 < cap) { out[n++]=(char)(0xE0|(u>>12)); out[n++]=(char)(0x80|((u>>6)&63)); out[n++]=(char)(0x80|(u&63)); }
                }
                continue;
            }
            if (out && n+1 < cap) out[n++] = c;
            p++;
        } else { if (out && n+1 < cap) out[n++] = *p; p++; }
    }
    if (out && cap) out[n] = '\0';
    return (*p == '"') ? p + 1 : NULL;
}
static const char *skip_jval(const char *p) {
    p = skip_ws(p);
    if (*p == '"') return parse_jstr(p, NULL, 0);
    if (*p == '{' || *p == '[') {
        char op = *p, cl = (op == '{') ? '}' : ']'; int d = 1;
        for (p++; *p && d > 0;) {
            if (*p == '"') { p = parse_jstr(p, NULL, 0); if (!p) return NULL; }
            else { if (*p == op) d++; else if (*p == cl) d--; p++; }
        }
        return d == 0 ? p : NULL;
    }
    while (*p && !strchr(",}] \t\r\n", *p)) p++;
    return p;
}
static const char *jobj_get(const char *obj, const char *key) {
    if (!obj) return NULL;
    const char *p = skip_ws(obj); if (*p != '{') return NULL;
    p = skip_ws(p + 1);
    while (*p && *p != '}') {
        char k[96]; p = parse_jstr(p, k, sizeof(k)); if (!p) return NULL;
        p = skip_ws(p); if (*p != ':') return NULL;
        p = skip_ws(p + 1);
        if (!strcmp(k, key)) return p;
        p = skip_jval(p); if (!p) return NULL;
        p = skip_ws(p); if (*p == ',') p = skip_ws(p + 1);
    }
    return NULL;
}
static bool jval_str(const char *v, char *o, size_t c) { return v && *v == '"' && parse_jstr(v, o, c); }
static bool jval_long(const char *v, long *o) {
    if (!v) return false;
    v = skip_ws(v);
    if (*v == '"') { char t[48]; if (!parse_jstr(v, t, sizeof(t))) return false; char *e=NULL; long n=strtol(t,&e,10); if (e==t||*e) return false; *o=n; return true; }
    if (*v != '-' && !isdigit((unsigned char)*v)) return false;
    char *e = NULL; long n = strtol(v, &e, 10); if (e == v) return false; *o = n; return true;
}
static bool jval_bool(const char *v, bool *o) {
    if (!v) return false;
    v = skip_ws(v);
    if (!strncmp(v, "true", 4) && (!v[4] || strchr(",}] \t\r\n", v[4]))) { *o = true; return true; }
    if (!strncmp(v, "false", 5) && (!v[5] || strchr(",}] \t\r\n", v[5]))) { *o = false; return true; }
    return false;
}

/* ==== 1. PRETOOLUSE CONTEXT-GUARD ==== */
typedef struct { uint64_t sess, path; long long ts, mtime, size, s, e; } CacheEnt;

static uint64_t hash64(const char *s) {
    uint64_t h = 14695981039346656037ULL;
    for (const unsigned char *p = (const unsigned char *)s; p && *p; p++) { h ^= *p; h *= 1099511628211ULL; }
    return h ? h : 1;
}

static void append_event_saved(const char *act, const char *bn, long s, long e, const char *rsn, long saved_bytes, long saved_lines) {
    char sdir[4096], lp[4160]; get_state_dir(sdir, sizeof(sdir), true); join_path(lp, sizeof(lp), sdir, "events.jsonl");
    struct stat st;
    if (stat(lp, &st) == 0 && (long long)st.st_size >= EVENT_ROTATE_BYTES) {
        char prev[4180]; join_path(prev, sizeof(prev), sdir, "events.previous.jsonl"); rename(lp, prev);
    }
    FILE *fp = fopen(lp, "a"); if (!fp) return;
    fprintf(fp, "{\"ts\":%lld,\"action\":\"", (long long)time(NULL)); fprint_jstr(fp, act, 32);
    fputs("\",\"file\":\"", fp); fprint_jstr(fp, bn?bn:"", 256);
    fprintf(fp, "\",\"start\":%ld,\"end\":%ld,\"reason\":\"", s, e); fprint_jstr(fp, rsn?rsn:"", 200);
    if (saved_bytes > 0 || saved_lines > 0) fprintf(fp, "\",\"bytes\":%ld,\"lines\":%ld", saved_bytes, saved_lines);
    else fputs("\"", fp);
    fputs("}\n", fp); fclose(fp);
}
static void append_event(const char *act, const char *bn, long s, long e, const char *rsn) {
    append_event_saved(act, bn, s, e, rsn, 0, 0);
}
static void emit_deny(const char *act, const char *bn, long s, long e, const char *rsn, long saved_bytes, long saved_lines) {
    append_event_saved(act, bn, s, e, rsn, saved_bytes, saved_lines);
    fputs("{\"decision\":\"deny\",\"reason\":\"", stdout); fprint_jstr(stdout, rsn, 2048); puts("\"}");
}
static void emit_clamp(const char *bn, long s, long e, const char *rsn, long saved_bytes, long saved_lines) {
    append_event_saved("clamp", bn, s, e, rsn, saved_bytes, saved_lines);
    printf("{\"decision\":\"allow\",\"overwrite\":{\"StartLine\":%ld,\"EndLine\":%ld}}\n", s, e);
}

typedef struct { uint32_t magic, count; CacheEnt ents[MAX_CACHE_ENTRIES]; } DedupFile;

static bool dedup_cache_path(char *cp, size_t cap) {
    const char *ov = getenv("AGY_CONTEXT_GUARD_CACHE_FILE");
    if (ov && *ov) { snprintf(cp, cap, "%s", ov); return true; }
    char sd[4096], fn[64]; get_state_dir(sd, sizeof(sd), true);
    snprintf(fn, sizeof(fn), "read-cache-%lu.bin", (unsigned long)getuid());
    join_path(cp, cap, sd, fn);
    return true;
}

static void clear_dedup_cache_for_session(const char *sess) {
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

static void scan_file_lb(const char *path, long stop_l, long stop_b, long cl_span, long *ol, long *ob, long *ocl_b) {
    *ol = *ob = *ocl_b = 0; int fd = open(path, O_RDONLY); if (fd < 0) return;
    char b[32768]; long l = 0, by = 0, cb = 0; int lnl = 1; ssize_t r;
    while ((r = read(fd, b, sizeof(b))) > 0) {
        for (ssize_t i = 0; i < r; i++) {
            by++;
            if (l < cl_span) cb++;
            if (b[i] == '\n') l++;
        }
        lnl = (b[r - 1] == '\n');
        /* Single-line minified giant: abort as soon as its first chunk exceeds the byte cap.
           Multi-line dense files keep scanning until >stop_l lines so byte-fit clamping can still run. */
        if (cl_span > 0 && cb > stop_b && (l == 0 || l > stop_l)) break;
        if (l > stop_l && by > stop_b && l >= cl_span) break;
    }
    if (by > 0 && !lnl) l++;
    close(fd); *ol = l; *ob = by; *ocl_b = cb;
}

/* Largest inclusive EndLine in [start, start+max_lines-1] whose byte span stays <= max_bytes.
   Returns 0 when even the first line exceeds max_bytes (e.g. minified single-line file). */
static long clamp_fit_end(const char *path, long start, long max_lines, long max_bytes) {
    int fd = open(path, O_RDONLY); if (fd < 0) return 0;
    char b[32768]; long cur = 1, total = 0, end = 0, limit = start + max_lines - 1; ssize_t r;
    while ((r = read(fd, b, sizeof(b))) > 0) {
        for (ssize_t i = 0; i < r; i++) {
            if (cur < start) { if (b[i] == '\n') cur++; continue; }
            if (cur > limit) { close(fd); return end; }
            total++;
            if (b[i] == '\n') {
                if (total <= max_bytes) end = cur; else { close(fd); return end; }
                cur++;
                if (cur > limit) { close(fd); return end; }
            } else if (total > max_bytes) { close(fd); return end; }
        }
    }
    close(fd);
    if (total > 0 && total <= max_bytes && cur >= start && cur <= limit) end = cur;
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
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return 0; }
    long fsz = ftell(f);
    if (fsz <= 0) { fclose(f); return 0; }
    long off = fsz > 32768 ? fsz - 32768 : 0;
    fseek(f, off, SEEK_SET);
    size_t want = (size_t)(fsz - off);
    char *buf = malloc(want + 1);
    if (!buf) { fclose(f); return 0; }
    size_t got = fread(buf, 1, want, f); fclose(f);
    buf[got] = '\0';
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
            bool hi = jval_long(jobj_get(start, "input_tokens"), &it);
            bool hc = jval_long(jobj_get(start, "cache_read_tokens"), &ct);
            if (hi || hc) { ctx = it + ct; *end = saved; break; }
        }
        *end = saved;
        end = start;
    }
    free(buf);
    return ctx;
}

static int cmd_guard(void) {
    char sd[4096], pp[4128]; get_state_dir(sd, sizeof(sd), false); join_path(pp, sizeof(pp), sd, "paused");
    if (access(pp, F_OK) == 0) { puts("{\"decision\":\"allow\"}"); return 0; }
    char sbuf[65536]; size_t slen = 0; char *raw = read_stdin_all(sbuf, sizeof(sbuf), &slen);
    if (!slen) { puts("{\"decision\":\"allow\"}"); if (raw != sbuf) free(raw); return 0; }

    char tname[64] = "", path[4096] = "", sess[96] = "default", tp[4200] = "";
    const char *args = NULL, *tc = jobj_get(raw, "toolCall");
    if (tc && *tc == '{') { jval_str(jobj_get(tc, "name"), tname, sizeof(tname)); args = jobj_get(tc, "args"); }
    else { jval_str(jobj_get(raw, "tool_name"), tname, sizeof(tname)); args = jobj_get(raw, "tool_input"); }
    if (strcmp(tname, "read_file") || !args || *args != '{') { puts("{\"decision\":\"allow\"}"); if (raw != sbuf) free(raw); return 0; }

    const char *sv = jobj_get(raw, "conversationId"); if (!sv) sv = jobj_get(raw, "sessionId"); if (!sv) sv = jobj_get(raw, "session_id");
    if (!jval_str(sv, sess, sizeof(sess)) || !sess[0]) {
        const char *es = getenv("AGY_CONTEXT_GUARD_SESSION_ID"); if (!es || !*es) es = getenv("AGY_SESSION_ID");
        snprintf(sess, sizeof(sess), "%s", (es && *es) ? es : "default");
    }
    for (char *q = sess; *q; q++) if (*q == '\t' || *q == '\n' || *q == '\r') *q = '_';
    jval_str(jobj_get(raw, "transcriptPath"), tp, sizeof(tp));
    if (!tp[0]) jval_str(jobj_get(raw, "transcript_path"), tp, sizeof(tp));
    const char *pv = jobj_get(args, "Path"); if (!pv) pv = jobj_get(args, "path");
    if (!jval_str(pv, path, sizeof(path)) || !path[0]) { puts("{\"decision\":\"allow\"}"); if (raw != sbuf) free(raw); return 0; }

    long s_l = 0, e_l = 0, b_off = 0;
    bool hs = jval_long(jobj_get(args, "StartLine"), &s_l) || jval_long(jobj_get(args, "start_line"), &s_l);
    bool he = jval_long(jobj_get(args, "EndLine"), &e_l) || jval_long(jobj_get(args, "end_line"), &e_l);
    bool hb = jval_long(jobj_get(args, "ByteOffset"), &b_off) || jval_long(jobj_get(args, "byte_offset"), &b_off);
    if (raw != sbuf) free(raw);

    struct stat st; if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) { puts("{\"decision\":\"allow\"}"); return 0; }
    long ml = env_long("AGY_CONTEXT_GUARD_MAX_LINES", DEF_MAX_LINES, 1);
    long mb = env_long("AGY_CONTEXT_GUARD_MAX_BYTES", DEF_MAX_BYTES, 1);
    long ds = env_long("AGY_CONTEXT_GUARD_DEDUP_SEC", DEF_DEDUP_SEC, -1);
    long img_ctx = env_long("AGY_CONTEXT_GUARD_IMG_CTX_TOKENS", DEF_IMG_CTX_TOKENS, 1);
    const char *me = getenv("AGY_CONTEXT_GUARD_MODE"); bool clamp = !(me && !strcasecmp(me, "deny"));
    const char *bn = base_name(path); char msg[1600];

    if (has_ext(path, IMG_EXTS) && !env_truthy("AGY_CONTEXT_GUARD_ALLOW_LONG_IMG")) {
        if (!tp[0] && strcmp(sess, "default")) {
            char gdir[4096]; get_gemini_home(gdir, sizeof(gdir));
            const char *app = get_app_data_dir(gdir);
            snprintf(tp, sizeof(tp), "%s/%s/brain/%s/.system_generated/logs/transcript.jsonl", gdir, app, sess);
        }
        long cur_ctx = latest_transcript_ctx_tokens(tp);
        if (cur_ctx >= img_ctx) {
            snprintf(msg, sizeof(msg), "context-guard: image read of %s blocked in ~%ldk ctx (>=%ldk). Next: delegate image inspection to a subagent returning text only (or set AGY_CONTEXT_GUARD_ALLOW_LONG_IMG=1).", bn, cur_ctx / 1000, img_ctx / 1000);
            emit_deny("deny", bn, 0, 0, msg, (long)st.st_size, 0); return 0;
        }
    }
    if (has_ext(path, BIN_EXTS)) { puts("{\"decision\":\"allow\"}"); return 0; }
    if ((hs && s_l <= 0) || (he && e_l <= 0) || (hs && he && s_l > e_l)) {
        snprintf(msg, sizeof(msg), "context-guard: invalid range %ld-%ld for %s. Next: use 1-based StartLine<=EndLine.", s_l, e_l, bn);
        emit_deny("deny", bn, s_l, e_l, msg, 0, 0); return 0;
    }
    if (hb) { puts("{\"decision\":\"allow\"}"); return 0; }

    long eff_s = hs ? s_l : 1, eff_e = e_l, cl_span = DEF_CLAMP_LINES < ml ? DEF_CLAMP_LINES : ml;
    bool need_clamp = false;
    long saved_clamp_bytes = 0, saved_clamp_lines = 0;
    const char *clamp_reason = NULL;

    if (!hs && !he) {
        long fl = 0, fb = 0, cl_b = 0; scan_file_lb(path, ml, mb, cl_span, &fl, &fb, &cl_b);
        if (fl > ml) {
            long fe = clamp ? clamp_fit_end(path, 1, cl_span, mb) : 0;
            if (fe >= 1) {
                long fit_b = range_bytes_cap(path, 1, fe, 1024 * 1024);
                eff_s = 1; eff_e = fe; need_clamp = true;
                clamp_reason = fe < cl_span ? "clamped unbounded read to byte budget" : "clamped unbounded read";
                saved_clamp_bytes = (long)st.st_size > fit_b ? (long)st.st_size - fit_b : 0;
            } else {
                snprintf(msg, sizeof(msg), "context-guard: %s >%ldL or >%ldB. Next: rg -n then read a <=%ldL slice within %ldB.", bn, ml, mb, cl_span, mb);
                emit_deny("deny", bn, 1, fl, msg, (long)st.st_size, 0); return 0;
            }
        } else if (fb > mb) {
            snprintf(msg, sizeof(msg), "context-guard: %s is %ldB (>%ldB, minified). Next: use rg/jq/head -c.", bn, (long)st.st_size, mb);
            emit_deny("deny", bn, 1, fl, msg, (long)st.st_size, 0); return 0;
        } else {
            eff_e = fl > 0 ? fl : 1;
        }
    } else if (he) {
        long sp = eff_e - eff_s + 1;
        if (sp > ml) {
            long req_b = range_bytes_cap(path, eff_s, eff_e, 1024 * 1024);
            long fe = clamp ? clamp_fit_end(path, eff_s, cl_span, mb) : 0;
            if (fe >= eff_s) {
                long cl_b = range_bytes_cap(path, eff_s, fe, 1024 * 1024);
                eff_e = fe; need_clamp = true;
                clamp_reason = fe < eff_s + cl_span - 1 ? "clamped oversized span to byte budget" : "clamped oversized span";
                saved_clamp_bytes = req_b > cl_b ? req_b - cl_b : 0;
                saved_clamp_lines = sp > (fe - eff_s + 1) ? sp - (fe - eff_s + 1) : 0;
            } else {
                snprintf(msg, sizeof(msg), "context-guard: span %ld-%ld (%ldL) >%ldL or >%ldB on %s. Next: read <=%ldL and <=%ldB.", eff_s, eff_e, sp, ml, mb, bn, cl_span, mb);
                emit_deny("deny", bn, eff_s, eff_e, msg, req_b, sp); return 0;
            }
        } else if (range_bytes_cap(path, eff_s, eff_e, mb) > mb) {
            long req_b = range_bytes_cap(path, eff_s, eff_e, 1024 * 1024);
            long fe = clamp ? clamp_fit_end(path, eff_s, sp, mb) : 0;
            if (fe >= eff_s) {
                long cl_b = range_bytes_cap(path, eff_s, fe, 1024 * 1024);
                eff_e = fe; need_clamp = true; clamp_reason = "clamped slice to byte budget";
                saved_clamp_bytes = req_b > cl_b ? req_b - cl_b : 0;
                saved_clamp_lines = sp > (fe - eff_s + 1) ? sp - (fe - eff_s + 1) : 0;
            } else {
                snprintf(msg, sizeof(msg), "context-guard: slice %ld-%ld of %s >%ldB. Next: narrow range or use rg.", eff_s, eff_e, bn, mb);
                emit_deny("deny", bn, eff_s, eff_e, msg, req_b, sp); return 0;
            }
        }
    } else {
        long req_b = range_bytes_cap(path, eff_s, 2000000000L, 1024 * 1024);
        long fe = clamp ? clamp_fit_end(path, eff_s, cl_span, mb) : 0;
        if (fe >= eff_s) {
            long cl_b = range_bytes_cap(path, eff_s, fe, 1024 * 1024);
            eff_e = fe; need_clamp = true;
            clamp_reason = fe < eff_s + cl_span - 1 ? "clamped open-ended read to byte budget" : "clamped open-ended read";
            saved_clamp_bytes = req_b > cl_b ? req_b - cl_b : 0;
        } else {
            snprintf(msg, sizeof(msg), "context-guard: open-ended StartLine=%ld on %s. Next: set EndLine within %ld lines and %ld bytes.", eff_s, bn, cl_span, mb);
            emit_deny("deny", bn, eff_s, 0, msg, req_b, 0); return 0;
        }
    }

    long req_bytes = range_bytes_cap(path, eff_s, eff_e, mb + 1);
    if (req_bytes > mb) req_bytes = mb + 1;
    DedupHit dh = check_dedup_record(sess, path, eff_s, eff_e, (long long)st.st_mtime, (long long)st.st_size, ds);
    if (dh.mode == 1) {
        snprintf(msg, sizeof(msg), "context-guard: duplicate read of %s lines %ld-%ld (covered by %ld-%ld %llds ago). Next: reuse context.", bn, eff_s, eff_e, dh.cover_s, dh.cover_e, dh.age);
        emit_deny("dedup", bn, eff_s, eff_e, msg, req_bytes, eff_e - eff_s + 1); return 0;
    }
    if (dh.mode == 2) {
        long new_b = range_bytes_cap(path, dh.trim_s, dh.trim_e, mb + 1);
        long saved_b = req_bytes > new_b ? req_bytes - new_b : 0;
        long saved_l = (eff_e - eff_s + 1) - (dh.trim_e - dh.trim_s + 1);
        snprintf(msg, sizeof(msg), "context-guard: trimmed duplicate lines %ld-%ld of %s; reading %ld-%ld. Next: reuse context.", eff_s, eff_e, bn, dh.trim_s, dh.trim_e);
        append_event_saved("dedup", bn, dh.trim_s, dh.trim_e, msg, saved_b, saved_l > 0 ? saved_l : 0);
        printf("{\"decision\":\"allow\",\"overwrite\":{\"StartLine\":%ld,\"EndLine\":%ld}}\n", dh.trim_s, dh.trim_e);
        return 0;
    }
    if (need_clamp) { emit_clamp(bn, eff_s, eff_e, clamp_reason, saved_clamp_bytes, saved_clamp_lines); return 0; }
    puts("{\"decision\":\"allow\"}"); return 0;
}

/* ==== 2. SESSION-START SNAPSHOT (~1.5ms, zero Python/git fork) ==== */
static bool read_git_branch(const char *cwd, char *out, size_t cap) {
    char cur[4096]; snprintf(cur, sizeof(cur), "%s", cwd);
    for (int d = 0; d < 6; d++) {
        char dg[4120], gd[4120] = ""; join_path(dg, sizeof(dg), cur, ".git"); struct stat st;
        if (stat(dg, &st) == 0) {
            if (S_ISDIR(st.st_mode)) snprintf(gd, sizeof(gd), "%s", dg);
            else if (S_ISREG(st.st_mode)) {
                FILE *f = fopen(dg, "r");
                if (f) {
                    char ln[1024];
                    if (fgets(ln, sizeof(ln), f) && !strncmp(ln, "gitdir:", 7)) {
                        char *p = ln + 7; while (*p == ' ' || *p == '\t') p++; p[strcspn(p, "\r\n")] = '\0';
                        if (*p == '/') snprintf(gd, sizeof(gd), "%s", p); else join_path(gd, sizeof(gd), cur, p);
                    }
                    fclose(f);
                }
            }
        }
        if (gd[0]) {
            char hp[4160], hd[256] = ""; join_path(hp, sizeof(hp), gd, "HEAD");
            FILE *f = fopen(hp, "r"); if (!f) return false;
            if (fgets(hd, sizeof(hd), f)) hd[strcspn(hd, "\r\n")] = '\0'; fclose(f);
            if (!strncmp(hd, "ref: refs/heads/", 16)) snprintf(out, cap, "%s", hd + 16);
            else if (!strncmp(hd, "ref: ", 5)) snprintf(out, cap, "%s", hd + 5);
            else snprintf(out, cap, "%.12s", hd[0] ? hd : "HEAD");
            return true;
        }
        char *sl = strrchr(cur, '/'); if (!sl || sl == cur) break; *sl = '\0';
    }
    return false;
}
typedef struct { char name[128]; bool is_dir; } DirEnt;
static int cmp_de(const void *a, const void *b) {
    const DirEnt *x = a, *y = b; return x->is_dir != y->is_dir ? (y->is_dir - x->is_dir) : strcmp(x->name, y->name);
}
static bool is_dated(const char *n) {
    return strlen(n)>11 && isdigit((unsigned char)n[0]) && isdigit((unsigned char)n[3]) && n[4]=='-' && n[7]=='-' && n[10]=='_';
}

static int cmd_session_start(void) {
    if (env_truthy("AGY_SESSION_START_DISABLED")) { puts("{}"); return 0; }
    char sbuf[16384], cwd[4096] = ""; size_t slen = 0; char *raw = read_stdin_all(sbuf, sizeof(sbuf), &slen);
    if (slen) {
        const char *ws = jobj_get(raw, "workspacePaths"); if (!ws) ws = jobj_get(raw, "workspace_paths");
        if (ws && *ws == '[') jval_str(skip_ws(ws + 1), cwd, sizeof(cwd));
        const char *ks[] = {"cwd","workspace","workspacePath","workspace_path","root",NULL};
        for (int i = 0; ks[i] && !cwd[0]; i++) jval_str(jobj_get(raw, ks[i]), cwd, sizeof(cwd));
    }
    if (raw != sbuf) free(raw);
    if (!cwd[0] && !getcwd(cwd, sizeof(cwd))) { puts("{}"); return 0; }
    size_t cl = strlen(cwd); while (cl > 1 && cwd[cl-1] == '/') cwd[--cl] = '\0';
    struct stat cst; const char *hm = getenv("HOME");
    if (stat(cwd, &cst) != 0 || !S_ISDIR(cst.st_mode) || !strcmp(cwd,"/") || !strcmp(cwd,"/Users")
        || !strcmp(cwd,"/home") || !strcmp(cwd,"/System") || !strcmp(cwd,"/tmp") || !strcmp(cwd,"/private/tmp")
        || (hm && !strcmp(cwd, hm))) { puts("{}"); return 0; }

    char out[2048], br[128], ml[512] = ""; size_t pos = 0, mp = 0;
    append_fmt(out, sizeof(out), &pos, "[agy-tune snapshot] project=%s", base_name(cwd));
    if (read_git_branch(cwd, br, sizeof(br))) append_fmt(out, sizeof(out), &pos, "\ngit: %s", br);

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
    for (int i = 0; mk[i]; i++) { char fp[4120]; join_path(fp, sizeof(fp), cwd, mk[i]); if (access(fp, F_OK) == 0) append_fmt(ml, sizeof(ml), &mp, "%s%s", mp ? " | " : "", mk[i]); }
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
                            while ((se = readdir(sub)) && sc < 3) if (se->d_name[0]!='.' && !in_list(se->d_name, SKIP_DIRS)) snprintf(sn[sc++], 64, "%s", se->d_name);
                            closedir(sub);
                            if (sc) { append_fmt(out, sizeof(out), &pos, "["); for (int j=0;j<sc;j++) append_fmt(out, sizeof(out), &pos, "%s%s", j?",":"", sn[j]); append_fmt(out, sizeof(out), &pos, "]"); }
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
    if (pos > SNAP_MAX_BYTES) { pos = SNAP_MAX_BYTES - 16; while (pos > 0 && ((unsigned char)out[pos] & 0xC0) == 0x80) pos--; strcpy(out + pos, "\n...(truncated)"); }
    fputs("{\"injectSteps\":[{\"systemMessage\":{\"systemMessage\":\"", stdout); fprint_jstr(stdout, out, SNAP_MAX_BYTES); puts("\"}}]}");
    return 0;
}

/* ==== 3. CONTROL PLANE (status / pause / resume) ==== */
static int cmd_pause_resume(bool p, bool aj) {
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
static int cmd_status(int tail, bool aj, bool aa) {
    char sd[4096], sent[4128], lp[4160]; get_state_dir(sd, sizeof(sd), false);
    join_path(sent, sizeof(sent), sd, "paused"); join_path(lp, sizeof(lp), sd, "events.jsonl");
    bool paused = (access(sent, F_OK) == 0);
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
    const char *mode = getenv("AGY_CONTEXT_GUARD_MODE"); if (!mode || !*mode) mode = "clamp";
    long ml = env_long("AGY_CONTEXT_GUARD_MAX_LINES", DEF_MAX_LINES, 1), mb = env_long("AGY_CONTEXT_GUARD_MAX_BYTES", DEF_MAX_BYTES, 1);
    long ds = env_long("AGY_CONTEXT_GUARD_DEDUP_SEC", DEF_DEDUP_SEC, -1);
    if (aa) {
        printf("{\"state\":\"%s\",\"runtime\":\"native-c\",\"mode\":\"", paused?"paused":"active");
        fprint_jstr(stdout, mode, 64);
        printf("\",\"counts\":{\"clamp\":%d,\"deny\":%d,\"dedup\":%d,\"cmd_deny\":%d,\"cmd_ask\":%d,\"compact\":%d,\"post_compact\":%d},\"recent\":[", cc, cd, cu, ccd, cca, ccp, cpc);
        int st = shown > 5 ? shown - 5 : 0;
        for (int i = st; i < shown; i++) { EvRec *r=&ring[(si+i)%rcap]; printf("%s{\"action\":\"%s\",\"file\":\"", i>st?",":"", r->act); fprint_jstr(stdout, r->file, 128); printf("\",\"range\":\"%ld-%ld\"}", r->s, r->e); }
        puts("]}"); return 0;
    }
    if (aj) {
        printf("{\"state\":\"%s\",\"paused\":%s,\"runtime\":\"native-c\",\"state_dir\":\"", paused?"paused":"active", paused?"true":"false");
        fprint_jstr(stdout, sd, 4096);
        printf("\",\"config\":{\"mode\":\"");
        fprint_jstr(stdout, mode, 64);
        printf("\",\"max_lines\":%ld,\"max_bytes\":%ld,\"dedup_sec\":%ld,\"cmd_guard\":%s,\"auto_compact\":%s,\"post_compact\":%s},\"event_counts\":{\"clamp\": %d, \"deny\": %d, \"dedup\": %d, \"cmd_deny\": %d, \"cmd_ask\": %d, \"compact\": %d, \"post_compact\": %d},\"recent_events\":[",
               ml, mb, ds,
               env_truthy("AGY_CMD_GUARD_DISABLE")?"false":"true", auto_compact_enabled(sd)?"true":"false",
               env_truthy("AGY_POST_COMPACT_DISABLE")?"false":"true",
               cc, cd, cu, ccd, cca, ccp, cpc);
        for (int i = 0; i < shown; i++) { EvRec *r=&ring[(si+i)%rcap]; printf("%s{\"ts\":%lld,\"action\":\"%s\",\"file\":\"", i?",":"", r->ts, r->act); fprint_jstr(stdout, r->file, 128); printf("\",\"start\":%ld,\"end\":%ld}", r->s, r->e); }
        puts("]}"); return 0;
    }
    printf("AGY Tune Guard Status: %s (native-c, mode=%s)\n  State dir : %s\n  Limits    : max_lines=%ld, max_bytes=%ld, dedup_sec=%ld\n  Events    : clamp=%d, deny=%d, dedup=%d, cmd_deny=%d, cmd_ask=%d, compact=%d, post_compact=%d\n",
           paused?"paused":"active", mode, sd, ml, mb, ds, cc, cd, cu, ccd, cca, ccp, cpc);
    printf("  AutoCompact: %s\n", auto_compact_enabled(sd) ? "enabled" : "disabled");
    if (shown) {
        printf("  Recent (%d):\n", shown);
        for (int i = 0; i < shown; i++) { EvRec *r=&ring[(si+i)%rcap]; time_t tt=(time_t)r->ts; struct tm t; localtime_r(&tt,&t); printf("    [%02d:%02d:%02d] %s %s (%ld-%ld)\n", t.tm_hour, t.tm_min, t.tm_sec, r->act, r->file, r->s, r->e); }
    } else puts("  Recent    : none recorded yet (allow fast-path writes zero logs)");
    return 0;
}

/* ==== 4. FAST INCREMENTAL TRANSCRIPT AUDIT (~3ms hot / ~35ms cold) ==== */
enum { T_READ=0, T_CMD=1, T_EDIT=2, T_WRITE=3, T_GREP=4, T_OTHER=5, T_CNT=6 };
static const char *const T_NAMES[T_CNT] = {"read_file","run_command","edit_file","write_file","grep_search","other"};
typedef struct {
    char conv_id[40], date[12];
    long long mtime, fsize;
    long first_turn_ctx, first_edit_ctx, peak_ctx;
    int has_edit, first_edit_reads, max_par_reads, unb200, span250, reminders;
    int total_cmds, unthrot_cmds, denies, clamps, retries, turns, long_imgs, spills, stalls;
    long long in_tok, cache_tok, out_tok, tool_chars[T_CNT];
} SessRow;

static int tool_bucket(const char *nm) { for (int i = 0; i < T_OTHER; i++) if (!strcmp(nm, T_NAMES[i])) return i; return T_OTHER; }
static long parse_iso_sec(const char *s) {
    struct tm t; memset(&t, 0, sizeof(t));
    if (sscanf(s, "%d-%d-%dT%d:%d:%d", &t.tm_year, &t.tm_mon, &t.tm_mday, &t.tm_hour, &t.tm_min, &t.tm_sec) != 6) return -1;
    t.tm_year -= 1900; t.tm_mon -= 1; return (long)timegm(&t);
}
static bool has_unthrot(const char *c) {
    if (!(strstr(c,"rg ")||strstr(c,"find ")||strstr(c,"git diff")||strstr(c,"ls "))) return false;
    return !(strstr(c,"| head")||strstr(c,"| tail")||strstr(c,"| wc")||strstr(c," -l")||strstr(c,"--count")||strstr(c,"maxdepth"));
}
/* Fast single-field extraction by key literal (avoids re-scanning 100KB content) */
static bool fast_long(const char *ln, const char *needle, long *out) {
    const char *p = strstr(ln, needle);
    if (!p) return false;
    p = skip_ws(p + strlen(needle));
    return jval_long(p, out);
}
static bool fast_str(const char *ln, const char *needle, char *out, size_t cap) {
    const char *p = strstr(ln, needle);
    if (!p) return false;
    p = skip_ws(p + strlen(needle));
    return jval_str(p, out, cap);
}

static bool analyze_transcript(const char *fp, const char *cid, long long mt, long long sz, SessRow *r) {
    FILE *f = fopen(fp, "r"); if (!f) return false;
    static char io_buf[131072]; setvbuf(f, io_buf, _IOFBF, sizeof(io_buf));
    memset(r, 0, sizeof(*r)); snprintf(r->conv_id, sizeof(r->conv_id), "%.39s", cid); r->mtime = mt; r->fsize = sz;
    size_t lcap = 65536; char *ln = malloc(lcap); if (!ln) { fclose(f); return false; }
    int pend_b[64], ph = 0, pt = 0, nden = 0; char pend_p[64][256], den_p[16][256]; long prev_s = -1;
    ssize_t llen;
    while ((llen = getline(&ln, &lcap, f)) > 0) {
        if (!r->date[0]) {
            char ts[32] = "";
            if (fast_str(ln, "\"created_at\":", ts, sizeof(ts)) && strlen(ts) >= 10) { memcpy(r->date, ts, 10); r->date[10] = '\0'; }
        }
        if (strstr(ln, "\"GENERIC\"")) {
            int b = T_OTHER; const char *tp = "";
            if (ph < pt) { b = pend_b[ph]; tp = pend_p[ph]; ph++; }
            /* Fast content length estimate without O(N) unescaping */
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
            char ts[32] = "";
            if (fast_str(ln, "\"created_at\":", ts, sizeof(ts))) { long s = parse_iso_sec(ts); if (s >= 0) { if (prev_s >= 0 && s - prev_s > 60) r->stalls++; prev_s = s; } }
            int treads = 0; bool tedit = false; ph = pt = 0;
            const char *tcs = strstr(ln, "\"tool_calls\":");
            if (tcs) {
                tcs = skip_ws(tcs + 13);
                if (*tcs == '[') {
                    const char *p = skip_ws(tcs + 1);
                    while (*p && *p != ']') {
                        if (*p == '{') {
                            char tnm[48] = "", path[256] = ""; jval_str(jobj_get(p, "name"), tnm, sizeof(tnm));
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
                                if (hs && he) { if (el - sl + 1 > 250) r->span250++; }
                                else if (path[0] && !has_ext(path, BIN_EXTS)) {
                                    struct stat fst;
                                    if (stat(path, &fst) == 0 && S_ISREG(fst.st_mode) && fst.st_size > 200) {
                                        long fl = 0, fb = 0, clb = 0; scan_file_lb(path, 200, 1000000, 0, &fl, &fb, &clb); if (fl > 200) r->unb200++;
                                    }
                                }
                            } else if (!strcmp(tnm,"run_command")) {
                                r->total_cmds++; char cmd[512] = "";
                                if (ag && jval_str(jobj_get(ag,"CommandLine"), cmd, sizeof(cmd)) && has_unthrot(cmd)) r->unthrot_cmds++;
                            }
                        }
                        p = skip_jval(p); if (!p) break; p = skip_ws(p); if (*p == ',') p = skip_ws(p + 1);
                    }
                }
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

static int cmd_audit(int argc, char **argv) {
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

    /* Load binary incremental cache (validated by conv_id + mtime + fsize) */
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
    int par3=0, unb=0, sp250=0, rem=0, tcmd=0, ucmd=0, gden=0, gclm=0, gret=0, limg=0, spl=0, stl=0;
    for (size_t i = 0; i < rcnt; i++) {
        SessRow *r = &rows[i];
        if (r->first_turn_ctx > 0) ft[nft++] = r->first_turn_ctx;
        if (r->has_edit) { coding[ncod] = *r; ctxs[ncod++] = r->first_edit_ctx; if (r->max_par_reads > 3) par3++; }
        unb+=r->unb200; sp250+=r->span250; rem+=r->reminders; tcmd+=r->total_cmds; ucmd+=r->unthrot_cmds;
        gden+=r->denies; gclm+=r->clamps; gret+=r->retries; limg+=r->long_imgs; spl+=r->spills; stl+=r->stalls;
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
    GuardEventStats evs; audit_events_since(since, &evs);
    long long saved = evs.bytes / 4, quota = (long long)((double)s_in+0.1*(double)s_ca+5.0*(double)s_out);

    if (aa || aj) {
        printf("{\"since\":\"%s\",\"total_sessions\":%zu,\"coding_sessions\":%zu,\"first_turn_ctx_median\":%ld,\"first_edit_ctx_avg\":%ld,\"first_edit_ctx_median\":%ld,\"first_edit_ctx_p90\":%ld,", since, rcnt, ncod, ft_med, fe_avg, fe_med, fe_p90);
        if (ht) printf("\"trend\":{\"earlier_sessions\":%zu,\"recent_sessions\":%zu,\"earlier_first_edit_median\":%ld,\"recent_first_edit_median\":%ld,\"delta_pct\":%.1f},", en, rn, em, rm, dpct);
        else fputs("\"trend\":null,", stdout);
        printf("\"parallel_gt3_sessions\":%d,\"unbounded_gt200_reads\":%d,\"oversized_gt250_slices\":%d,\"work_efficiently_reminders\":%d,\"total_cmds\":%d,\"unthrottled_cmds\":%d,\"guard_denies\":%d,\"guard_clamps\":%d,\"guard_retries\":%d,\"est_guard_saved_tokens\":%lld,\"guard_events\":{\"clamp\":%d,\"deny\":%d,\"dedup\":%d,\"saved_bytes\":%lld,\"saved_lines\":%lld,\"saved_tokens_est\":%lld,\"legacy\":%d},\"cache_hit_pct\":%.1f,\"est_billable_quota\":%lld,\"long_ctx_image_reads\":%d,\"output_spills\":%d,\"stalls_gt60s\":%d,\"tool_output_share_pct\":{",
               par3, unb, sp250, rem, tcmd, ucmd, gden, gclm, gret, saved, evs.clamp, evs.deny, evs.dedup, evs.bytes, evs.lines, saved, evs.legacy, cpct, quota, limg, spl, stl);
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
            printf("  Unbounded >200L text reads: %d, Oversized >250L slices: %d\n", unb, sp250);
            printf("  Commands: %d total, %d unthrottled; work_efficiently reminders: %d\n", tcmd, ucmd, rem);
            printf("  context-guard transcript hits: clamps=%d, denies=%d, same-file retries=%d\n", gclm, gden, gret);
            printf("  context-guard events (since %s): clamp=%d, deny=%d, dedup=%d, saved~%.1fk tokens (%.1f KB, %lld lines; %d legacy without byte accounting)\n", since, evs.clamp, evs.deny, evs.dedup, saved/1000.0, evs.bytes/1024.0, evs.lines, evs.legacy);
            printf("  Cache & Quota: cache_hit=%.1f%%, stalls(>60s)=%d, long_ctx_imgs=%d, spills=%d, est_quota~%.2fM eq\n", cpct, stl, limg, spl, (double)quota/1e6);
            if (ht) printf("  Period trend (first-edit median): earlier(%zu)=%.1fk -> recent(%zu)=%.1fk (%+.1f%%)\n", en, em/1000.0, rn, rm/1000.0, dpct);
            if (ncod && top > 0) {
                printf("\nTop %d coding sessions by first-edit ctx:\n", top);
                int lim = (int)ncod < top ? (int)ncod : top;
                for (int i=0;i<lim;i++) { SessRow *r=&coding[i]; printf("  %s %.8s base=%.1fk ctx=%.1fk peak=%.1fk reads=%d parMax=%d unthrotCmd=%d unb200=%d span250=%d\n", r->date, r->conv_id, r->first_turn_ctx/1000.0, r->first_edit_ctx/1000.0, r->peak_ctx/1000.0, r->first_edit_reads, r->max_par_reads, r->unthrot_cmds, r->unb200, r->span250); }
            }
        }
    }
    free(rows); free(coding); free(ctxs); free(ft); return 0;
}

/* ==== 5. DETERMINISTIC SHELL SAFETY GUARD (cmd-guard, ~2ms) ==== */
static const char *const SECRET_CMDS[] = {"cat","head","tail","less","more","nl","bat","sed","awk","strings",NULL};
static const char *const CAT_RM_PATHS[] = {"/","/*","~","~/","$HOME","${HOME}","/home","/etc","/usr","/var","/boot","/root","/System","/Applications","/Library",NULL};

static bool is_wch(char c) { return isalnum((unsigned char)c) || c == '_'; }
static const char *ci_find(const char *hay, const char *ndl) {
    size_t nl = strlen(ndl);
    if (!nl) return hay;
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < nl && p[i] && tolower((unsigned char)p[i]) == tolower((unsigned char)ndl[i])) i++;
        if (i == nl) return p;
    }
    return NULL;
}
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
    char gdir[4096], pref[4224];
    get_gemini_home(gdir, sizeof(gdir));
    if (!gdir[0]) return false;
    snprintf(pref, sizeof(pref), "%s/%s/brain/", gdir, get_app_data_dir(gdir));
    size_t pl = strlen(pref);
    if (strncmp(p, pref, pl) != 0) return false;
    const char *sc = strstr(p + pl, "/scratch");
    return sc && (sc[8] == '\0' || sc[8] == '/');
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
    const char *extra = getenv("AGY_SAFE_RM_ROOTS");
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

    /* 0. Nested shell: sh -c / bash -c / zsh -c */
    if (is_shell_name(b0)) {
        for (int i = 1; i < N; i++) if (!strcmp(T[i], "-c") && i + 1 < N) {
            if (depth >= 3) {
                *dec_out = "force_ask"; snprintf(rsn, rcap, "cmd-guard: nested shell command exceeds inspection depth"); return true;
            }
            return guard_command_depth(T[i + 1], cwd, sv, depth + 1, dec_out, rsn, rcap);
        }
    }

    /* 1. Recursive rm guardrail (with or without -f) */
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
                        *dec_out = "force_ask"; snprintf(rsn, rcap, "cmd-guard: recursive rm outside workspace/tmp (%s) requires confirmation", rt); return true;
                    }
                } else if (has_parent_trav(rt)) {
                    *dec_out = "force_ask"; snprintf(rsn, rcap, "cmd-guard: recursive rm with parent traversal (%s) requires confirmation", rt); return true;
                }
            }
        }
    }

    /* 2. Secret file printing guardrail */
    if (in_list(b0, SECRET_CMDS) && is_secret_path_seg(seg)) {
        *dec_out = "deny"; snprintf(rsn, rcap, "cmd-guard: blocked printing secret or .env file to stdout"); return true;
    }

    /* 3. Destructive git guardrails */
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
                bool list_mode = (N == sub_i + 1);
                for (int i = sub_i + 1; i < N; i++) if (!strcmp(T[i], "-l") || !strcmp(T[i], "--list")) list_mode = true;
                if (!list_mode) {
                    *dec_out = "force_ask"; snprintf(rsn, rcap, "cmd-guard: git tag creation requires explicit user confirmation"); return true;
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

    /* 4. Destructive docker guardrails */
    if (!strcmp(b0, "docker") && N >= 3) {
        if ((!strcmp(T[1], "system") && !strcmp(T[2], "prune")) ||
            (!strcmp(T[1], "volume") && (!strcmp(T[2], "prune") || !strcmp(T[2], "rm")))) {
            *dec_out = "force_ask"; snprintf(rsn, rcap, "cmd-guard: docker prune/volume rm requires confirmation"); return true;
        }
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

static int cmd_shell_guard(void) {
    if (env_truthy("AGY_CMD_GUARD_DISABLE")) { puts("{\"decision\":\"allow\"}"); return 0; }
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

    /* 4b. Remote download piped into a shell */
    if (remote_pipe_exec(cmd)) {
        emit_cmd_dec("force_ask", cmd, "cmd-guard: remote download piped into a shell requires confirmation");
        return 0;
    }

    /* 4c. Guard self-protection */
    if ((ci_find(cmd, "agy plugin disable") || ci_find(cmd, "agy plugin uninstall")) && ci_find(cmd, "agy-tune")) {
        emit_cmd_dec("force_ask", cmd, "cmd-guard: disabling or removing agy-tune requires confirmation");
        return 0;
    }

    /* 5. Destructive SQL (full command scan) */
    if (ci_has_phrase(cmd, "drop", "database") || ci_has_phrase(cmd, "drop", "schema") ||
        ci_has_phrase(cmd, "drop", "table") || ci_has_phrase(cmd, "truncate", "table")) {
        emit_cmd_dec("force_ask", cmd, "cmd-guard: destructive SQL (DROP/TRUNCATE) requires confirmation");
        return 0;
    }

    /* 6. SSD write-amplification guard: daemon without output redirection */
    if (is_daemon && !env_truthy("AGY_SSD_GUARD_DISABLE") && !has_unquoted_redirect(cmd)) {
        emit_cmd_dec("force_ask", cmd, "cmd-guard: daemon without output redirection may trigger agy O(T^2) task-*.log SSD write amplification; add '> /tmp/daemon.log 2>&1' or confirm");
        return 0;
    }

    puts("{\"decision\":\"allow\"}");
    return 0;
}

/* ==== 6. OPT-IN STOP-HOOK HIGH-CONTEXT AUTO-COMPACT (~2ms fast path) ==== */
static int cmd_stop_compact(const char *argv0) {
    char sd[4096], sent[4128]; get_state_dir(sd, sizeof(sd), false);
    if (!auto_compact_enabled(sd)) { puts("{}"); return 0; }
    join_path(sent, sizeof(sent), sd, "paused");
    if (access(sent, F_OK) == 0) { puts("{}"); return 0; }

    long thresh = env_long("AGY_COMPACT_IMMEDIATE_TOKENS", 220000, 0);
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

    const char *gh = getenv("AGY_HOME");
    if (!gh || !*gh) gh = getenv("AGY_GEMINI_DIR");
    const char *hm = getenv("HOME");
    char gdir[4096];
    if (gh && *gh) snprintf(gdir, sizeof(gdir), "%s", gh);
    else snprintf(gdir, sizeof(gdir), "%s/.gemini", hm ? hm : "");
    const char *app = get_app_data_dir(gdir);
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

    /* Scan lines from tail */
    long used_tok = 0; bool already_compacted = false, seen_meaningful = false;
    char *end = buf + got;
    while (end > buf) {
        while (end > buf && (end[-1] == '\n' || end[-1] == '\r')) end--;
        if (end == buf) break;
        char *start = end;
        while (start > buf && start[-1] != '\n') start--;
        if (off > 0 && start == buf) break; /* skip partial first line */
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
            long delay = env_long("AGY_COMPACT_DELAY_SEC", 3, 0);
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

/* ==== 7. ONE-SHOT PREINVOCATION POST-COMPACT WORKSPACE RESTORE (~1.5ms) ==== */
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

static int cmd_post_compact(void) {
    if (env_truthy("AGY_POST_COMPACT_DISABLE")) { puts("{}"); return 0; }
    char sd[4096], sent[4128]; get_state_dir(sd, sizeof(sd), false); join_path(sent, sizeof(sent), sd, "paused");
    if (access(sent, F_OK) == 0) { puts("{}"); return 0; }

    char sbuf[16384]; size_t rlen = 0; char *raw = read_stdin_all(sbuf, sizeof(sbuf), &rlen);
    if (!rlen) { puts("{}"); if (raw != sbuf) free(raw); return 0; }

    long inv_num = 0;
    if (jval_long(jobj_get(raw, "invocationNum"), &inv_num) && inv_num != 0) {
        if (raw != sbuf) free(raw);
        puts("{}"); return 0;
    }

    char cid[128] = "", cwd[4096] = "", tp[4200] = "";
    const char *cv = jobj_get(raw, "conversationId"); if (!cv) cv = jobj_get(raw, "session_id");
    jval_str(cv, cid, sizeof(cid));
    jval_str(jobj_get(raw, "transcriptPath"), tp, sizeof(tp));
    const char *ws = jobj_get(raw, "workspacePaths"); if (!ws) ws = jobj_get(raw, "workspace_paths");
    if (ws && *ws == '[') jval_str(skip_ws(ws + 1), cwd, sizeof(cwd));
    if (!cwd[0]) jval_str(jobj_get(raw, "cwd"), cwd, sizeof(cwd));
    if (raw != sbuf) free(raw);
    if (!cid[0]) { puts("{}"); return 0; }

    if (!tp[0]) {
        const char *gh = getenv("AGY_HOME");
        if (!gh || !*gh) gh = getenv("AGY_GEMINI_DIR");
        const char *hm = getenv("HOME");
        char gdir[4096];
        if (gh && *gh) snprintf(gdir, sizeof(gdir), "%s", gh);
        else snprintf(gdir, sizeof(gdir), "%s/.gemini", hm ? hm : "");
        const char *app = get_app_data_dir(gdir);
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
    clear_dedup_cache_for_session(cid); /* context was compacted: clear only this session's read-cache entries */

    /* Scan up to 256 KB before CHECKPOINT for recent existing edited/read files */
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
                            /* Collect this turn's tool calls in forward order then iterate reversed */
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

    /* Persist one-shot step + transcript size marker in ring state file */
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

/* ==== 8. NATIVE EXPERIMENT LEDGER (ledger show | add) ==== */
static void get_ledger_path(char *out, size_t cap, bool create) {
    const char *ov = getenv("AGY_TUNE_LEDGER_FILE");
    if (ov && *ov) { snprintf(out, cap, "%s", ov); return; }
    char sd[4096]; get_state_dir(sd, sizeof(sd), create);
    join_path(out, cap, sd, "tuning-ledger.jsonl");
}

static int cmd_ledger(int argc, char **argv) {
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
        char rec[2048]; int pos = snprintf(rec, sizeof(rec), "{\"ts\":%lld,\"iso\":\"%s\",\"lever\":\"", (long long)now, iso);
        FILE *f = fopen(lp, "a");
        if (!f) { fprintf(stderr, "agy-tune ledger: cannot write %s\n", lp); return 1; }
        fputs(rec, f); fprint_jstr(f, lever, 128); fputs("\",\"verdict\":\"", f); fputs(verdict, f);
        fputs("\",\"reason\":\"", f); fprint_jstr(f, reason, 512); fputs("\",\"source\":\"", f); fprint_jstr(f, src, 64); fputc('"', f);
        if (has_dt) fprintf(f, ",\"delta_tokens\":%ld", dt);
        if (has_dm) fprintf(f, ",\"delta_ms\":%.3f", dm);
        fputs("}\n", f); fclose(f); (void)pos;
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

/* ==== 9. NATIVE ENVIRONMENT DOCTOR & FLOORS ANALYZER (~3ms) ==== */
typedef struct { char sev[8], cat[16], risk[16], msg[256], fix[256]; int tok, ms; } Finding;
typedef struct { char name[96], src[64], real[512]; int tok, bytes; } SkillEnt;
typedef struct { char name[96], kind[24], kept[64], dup[64]; int tok; } DupSkill;
typedef struct { char path[512]; int boost, rit, scaf, sub, tok; } FlagRule;

static int est_tokens_str(const char *s) {
    long cjk = 0, other = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; ) {
        if (*p < 0x80) { other++; p++; }
        else if ((*p & 0xE0) == 0xC0 && p[1]) { other++; p += 2; }
        else if ((*p & 0xF0) == 0xE0 && p[1] && p[2]) {
            unsigned cp = ((*p & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F);
            if (cp >= 0x4E00 && cp <= 0x9FFF) cjk++; else other++;
            p += 3;
        } else if ((*p & 0xF8) == 0xF0 && p[1] && p[2] && p[3]) { other++; p += 4; }
        else { other++; p++; }
    }
    return (int)(cjk * 0.75 + other * 0.28);
}

static char *read_file_all(const char *path, size_t max_b, size_t *olen) {
    FILE *f = fopen(path, "rb"); if (!f) return NULL;
    fseek(f, 0, SEEK_END); long sz = ftell(f);
    if (sz < 0) { fclose(f); return NULL; }
    if ((size_t)sz > max_b) sz = (long)max_b;
    fseek(f, 0, SEEK_SET);
    char *b = malloc((size_t)sz + 1); if (!b) { fclose(f); return NULL; }
    size_t g = fread(b, 1, (size_t)sz, f); b[g] = '\0'; fclose(f);
    if (olen) *olen = g;
    return b;
}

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
        /* Extract name: and description: */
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

typedef struct { char path[4160]; long long mtime, sz; } LogF;
static int cmp_logf(const void *a, const void *b) { long long d = ((const LogF*)b)->mtime - ((const LogF*)a)->mtime; return (d>0)-(d<0); }

static int cmd_doctor(int argc, char **argv, const char *argv0) {
    char ws[4096] = ""; bool clean_safe = false, skill_roi = false, aj = false, aa = false; int roi_days = 30;
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--workspace") && i+1 < argc) snprintf(ws, sizeof(ws), "%s", argv[++i]);
        else if (!strcmp(argv[i], "--clean-safe")) clean_safe = true;
        else if (!strcmp(argv[i], "--skill-roi")) skill_roi = true;
        else if (!strcmp(argv[i], "--days") && i+1 < argc) { int d = atoi(argv[++i]); if (d > 0) roi_days = d; }
        else if (!strcmp(argv[i], "--json")) aj = true;
        else if (!strcmp(argv[i], "--agent")) aa = true;
    }
    if (!ws[0]) { if (!getcwd(ws, sizeof(ws))) ws[0] = '\0'; }
    const char *hm = getenv("HOME"); if (!hm) hm = "";
    const char *ahe = getenv("AGY_AGENTS_HOME");
    char gh[4096], ah[4096], proot[4096] = ".";
    get_gemini_home(gh, sizeof(gh));
    const char *appdir = get_app_data_dir(gh);
    if (ahe && *ahe) snprintf(ah, sizeof(ah), "%s", ahe); else snprintf(ah, sizeof(ah), "%s/.agents", hm);
    if (argv0 && realpath(argv0, proot)) {
        char *s1 = strrchr(proot, '/'); if (s1) { *s1 = '\0'; char *s2 = strrchr(proot, '/'); if (s2) *s2 = '\0'; }
    }

    if (clean_safe) {
        int rm_c = 0, rm_l = 0; long long freed = 0;
        char cdir[4224], ldir[4224];
        snprintf(cdir, sizeof(cdir), "%s/%s/crashes", gh, appdir);
        snprintf(ldir, sizeof(ldir), "%s/%s/log", gh, appdir);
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
        int rm_st = 0;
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
        if (aj || aa) printf("{\"removed_empty_crashes\":%d,\"removed_old_logs\":%d,\"removed_legacy_state\":%d,\"freed_bytes\":%lld}\n", rm_c, rm_l, rm_st, freed);
        else printf("AGY Tune Safe Clean: removed %d empty crash logs, %d old CLI logs, %d legacy state files (freed %.2f MB).\n", rm_c, rm_l, rm_st, (double)freed / (1024.0 * 1024.0));
        return 0;
    }

    Finding findings[128]; int nf = 0;
    /* 1. Load disabled plugins, orphaned sidecars & ghost plugins from config/config.json */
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

    /* 2. Check MCP fake-disabled servers */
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
                    snprintf(msg, sizeof(msg), "Fake-disabled MCP '%s' in %s (agy still spawns disabled stdio servers).", nm, mcp_rels[i]);
                    snprintf(fix, sizeof(fix), "Move '%s' to mcp_config.disabled.json and remove from %s.", nm, mcp_rels[i]);
                    add_finding(findings, &nf, 128, "HIGH", "mcp", msg, fix, 0, 300, "SAFE_REVERSIBLE");
                }
                p = skip_jval(v); if (!p) break; p = skip_ws(p); if (*p == ',') p = skip_ws(p + 1);
            }
        }
        free(mt);
    }

    /* 3. Check rules prefix & unhobble prompt anti-patterns */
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
    int t_boost = 0, t_rit = 0, t_scaf = 0, t_sub = 0, t_bloat = 0;
    FlagRule flagged[32]; int nflag = 0;
    for (int i = 0; i < nrp; i++) {
        struct stat st; if (stat(rpaths[i], &st) != 0 || !S_ISREG(st.st_mode)) continue;
        char rp[PATH_MAX]; if (!realpath(rpaths[i], rp)) snprintf(rp, sizeof(rp), "%s", rpaths[i]);
        bool dup = false; for (int j = 0; j < nsr; j++) if (!strcmp(seen_r[j], rp)) dup = true;
        if (dup) continue;
        if (nsr < 64) snprintf(seen_r[nsr++], 512, "%s", rp);
        size_t flen = 0; char *raw = read_file_all(rpaths[i], 262144, &flen); if (!raw) continue;
        rscanned++; rbytes += (int)flen; int tok = est_tokens_str(raw); rtok += tok;
        /* Strip fenced ```...``` blocks */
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
        if (tok > 1500) { any_f = true; t_bloat++; snprintf(msg, sizeof(msg), "Rule '%s' is ~%d tok (>1500 tok); dense fixed rules hobble frontier models.", bn, tok); snprintf(fix, sizeof(fix), "Trim outdated process rules in %s.", rpaths[i]); add_finding(findings, &nf, 128, "MEDIUM", "prompt", msg, fix, tok - 1500, 0, "REVIEW"); }
        if (any_f && nflag < 32) {
            FlagRule *fr = &flagged[nflag++]; snprintf(fr->path, sizeof(fr->path), "%s", rpaths[i]);
            fr->boost = bh >= 6 ? bh : 0; fr->rit = rh; fr->scaf = sh; fr->sub = dh; fr->tok = tok > 1500 ? tok : 0;
        }
    }

    /* 4. Check skills prefix & duplicates */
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
                struct stat st;
                if (stat(tp, &st) != 0 || !S_ISREG(st.st_mode) || st.st_mtime < cutoff) continue;
                FILE *f = fopen(tp, "r"); if (!f) continue;
                sess_scanned++;
                memset(hit, 0, (size_t)nsk * sizeof(bool));
                char *ln = NULL; size_t lcap = 0; ssize_t nr;
                while ((nr = getline(&ln, &lcap, f)) > 0) {
                    (void)nr;
                    if (!strstr(ln, "\"PLANNER_RESPONSE\"") || !strstr(ln, "SKILL.md") || (!strstr(ln, "\"read_file\"") && !strstr(ln, "\"view_file\""))) continue;
                    for (int i = 0; i < nsk; i++) {
                        if (hit[i]) continue;
                        if (strstr(ln, needles[i]) || (skills[i].real[0] && strstr(ln, skills[i].real))) hit[i] = true;
                    }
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

    /* 5. Check hooks (wildcards, ask fallback, overlapping PreToolUse matchers, native freshness) */
    int hook_ms = 0;
    char nbin[4160], csrc[4160]; join_path(nbin, sizeof(nbin), proot, "bin/context-guard"); join_path(csrc, sizeof(csrc), proot, "scripts/context_guard.c");
    struct stat nst, cst;
    if (stat(nbin, &nst) != 0) { hook_ms += 50; add_finding(findings, &nf, 128, "INFO", "hooks", "agy-tune running in Python fallback mode (~25ms).", "Run scripts/build-native.sh.", 0, 50, "SAFE_REVERSIBLE"); }
    else if (stat(csrc, &cst) == 0 && nst.st_mtime < cst.st_mtime) add_finding(findings, &nf, 128, "MEDIUM", "hooks", "bin/context-guard is older than scripts/context_guard.c.", "Rebuild via scripts/build-native.sh.", 0, 0, "SAFE_REVERSIBLE");
    char hfiles[32][4160]; int nhf = 0;
    join_path(hfiles[nhf++], 4160, gh, "config/hooks.json");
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
    bool ask_fb = false; char wilds[256] = "", life_names[256] = ""; int nwild = 0, run_cmd_hooks = 0, nlife_global = 0;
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
    if (ask_fb) add_finding(findings, &nf, 128, "MEDIUM", "hooks", "Global hooks.json falls back to {\"decision\":\"ask\"}.", "Change fallback branch to '{}'.", 0, 0, "SAFE_REVERSIBLE");
    if (nwild) { char m[256]; snprintf(m, sizeof(m), "Wildcard tool matcher in %s.", wilds); hook_ms += 10 * nwild; add_finding(findings, &nf, 128, "INFO", "hooks", m, "Narrow matcher to specific tool names.", 0, 10 * nwild, "REVIEW"); }
    if (nlife_global) { char m[256]; snprintf(m, sizeof(m), "%d global lifecycle hook(s) in hooks.json run every turn: %s.", nlife_global, life_names); hook_ms += 10 * nlife_global; add_finding(findings, &nf, 128, "INFO", "hooks", m, "Remove optional global hooks, narrow matchers, or early-exit before spawning interpreters.", 0, 10 * nlife_global, "REVIEW"); }
    if (run_cmd_hooks > 1) { int stack_ms = 4 * (run_cmd_hooks - 1); char m[256]; snprintf(m, sizeof(m), "%d PreToolUse hooks stack synchronously on run_command.", run_cmd_hooks); hook_ms += stack_ms; add_finding(findings, &nf, 128, "INFO", "hooks", m, "Review overlapping run_command hooks (e.g. agy-tune + rtk).", 0, stack_ms, "REVIEW"); }

    /* 6. Check state hygiene */
    int zc = 0, lc = 0, tl_cnt = 0, tl_large = 0; long long lbytes = 0, tl_bytes = 0, tl_max = 0;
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
                if (stat(fp, &st) == 0 && S_ISREG(st.st_mode) && st.st_size == 0) zc++;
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
                if (stat(fp, &st) == 0 && S_ISREG(st.st_mode)) { lc++; lbytes += (long long)st.st_size; }
            }
        }
        closedir(dp);
    }
    dp = opendir(bdir);
    if (dp) {
        struct dirent *de;
        while ((de = readdir(dp))) {
            if (de->d_name[0] == '.') continue;
            char tdir[4352]; snprintf(tdir, sizeof(tdir), "%s/%s/.system_generated/tasks", bdir, de->d_name);
            DIR *tdp = opendir(tdir);
            if (!tdp) continue;
            struct dirent *tde;
            while ((tde = readdir(tdp))) {
                size_t l = strlen(tde->d_name);
                if (!strncmp(tde->d_name, "task-", 5) && l > 9 && !strcmp(tde->d_name + l - 4, ".log")) {
                    char fp[4480]; snprintf(fp, sizeof(fp), "%s/%s", tdir, tde->d_name); struct stat st;
                    if (stat(fp, &st) == 0 && S_ISREG(st.st_mode)) {
                        long long sz = (long long)st.st_size;
                        tl_cnt++; tl_bytes += sz;
                        if (sz > tl_max) tl_max = sz;
                        if (sz >= 10LL * 1024 * 1024) tl_large++;
                    }
                }
            }
            closedir(tdp);
        }
        closedir(dp);
    }
    if (zc >= 5) { char m[256]; snprintf(m, sizeof(m), "%d empty (0-byte) crash logs.", zc); add_finding(findings, &nf, 128, "INFO", "state", m, "Run 'agy-tune doctor --clean-safe'.", 0, 0, "SAFE_REVERSIBLE"); }
    if (lc >= 100 || lbytes >= 10 * 1024 * 1024) { char m[256]; snprintf(m, sizeof(m), "%d CLI logs (%.1f MB) in antigravity-cli/log.", lc, (double)lbytes/(1024.0*1024.0)); add_finding(findings, &nf, 128, "INFO", "state", m, "Run 'agy-tune doctor --clean-safe' to keep latest 30 logs.", 0, 0, "SAFE_REVERSIBLE"); }
    if (tl_large > 0) {
        char m[256]; snprintf(m, sizeof(m), "%d task-*.log file(s) >= 10 MB (max %.1f MB; total %.1f MB).", tl_large, (double)tl_max/(1024.0*1024.0), (double)tl_bytes/(1024.0*1024.0));
        add_finding(findings, &nf, 128, tl_max >= 50LL * 1024 * 1024 ? "MEDIUM" : "INFO", "state", m, "Run 'run.sh ssd-audit' to verify active write amplification or clean stale task logs.", 0, 0, "SAFE_REVERSIBLE");
    }
    if (norph) { char m[256]; snprintf(m, sizeof(m), "%d orphaned sidecar entry(ies) for disabled plugin(s): %s.", norph, orphans[0]); add_finding(findings, &nf, 128, "INFO", "state", m, "Remove disabled plugin entries from config/config.json sidecars.", 0, 0, "SAFE_REVERSIBLE"); }
    if (nghost) { char m[256]; snprintf(m, sizeof(m), "%d ghost plugin entry(ies) in config/config.json not found on disk: %s.", nghost, ghosts[0]); add_finding(findings, &nf, 128, "INFO", "state", m, "Remove stale plugin entries from config/config.json.", 0, 0, "SAFE_REVERSIBLE"); }

    qsort(findings, (size_t)nf, sizeof(Finding), cmp_finding);
    int r_rec = rtok > 400 ? rtok - 400 : 0, s_rec = stok > 1500 ? stok - 1500 : 0;
    int t_cur = rtok + stok, t_rec = t_cur > 1900 ? t_cur - 1900 : 0;
    double t_pct = t_cur ? (double)t_rec * 100.0 / (double)t_cur : 0.0;
    bool at_floor = (r_rec == 0 && s_rec == 0 && hook_ms == 0 && mcp_zombies == 0);

    if (aa) {
        printf("{\"metrics\":{\"rules_tokens_est\":%d,\"skills_tokens_est\":%d,\"unique_skills\":%d,\"duplicate_skills\":%d,\"heavy_desc_count\":%d,\"zero_byte_crashes\":%d,\"prompt_anti_patterns\":%d},"
               "\"floors\":{\"total_prefix_reclaimable_tok\":%d,\"total_prefix_headroom_pct\":%.1f,\"hook_reclaimable_ms\":%d,\"hook_lifecycle_global\":%d,\"run_command_stack\":%d,\"mcp_zombies\":%d,\"at_practical_floor\":%s},"
               "\"unhobble\":{\"files_scanned\":%d,\"totals\":{\"boosters\":%d,\"verification_rituals\":%d,\"reasoning_scaffolds\":%d,\"mandatory_delegation\":%d,\"bloated_rules\":%d}},"
               "\"top_proposals\":[",
               rtok, stok, nsk, ndup, heavy_cnt, zc, t_boost + t_rit + t_scaf + t_sub + t_bloat,
               t_rec, t_pct, hook_ms, nlife_global, run_cmd_hooks, mcp_zombies, at_floor?"true":"false",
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
        printf("\",\"prefix\":{\"rules_bytes\":%d,\"rules_tokens_est\":%d,\"unique_skills\":%d,\"skills_tokens_est\":%d,\"heavy_desc_count\":%d,\"duplicate_skills\":[",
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
        printf("]},\"floors\":{\"total_prefix_tokens\":{\"current\":%d,\"floor\":1900,\"reclaimable\":%d,\"headroom_pct\":%.1f},\"hook_latency_ms\":{\"current\":%d,\"floor\":5,\"reclaimable\":%d},\"hook_lifecycle_global\":%d,\"run_command_stack\":%d,\"mcp_zombies\":{\"current\":%d,\"floor\":0,\"reclaimable\":%d},\"at_practical_floor\":%s},"
               "\"state\":{\"zero_byte_crashes\":%d,\"log_files\":%d,\"log_bytes\":%lld,\"task_log_files\":%d,\"task_log_bytes\":%lld,\"max_task_log_bytes\":%lld,\"large_task_logs\":%d,\"orphaned_sidecars\":[",
               t_cur, t_rec, t_pct, 5 + hook_ms, hook_ms, nlife_global, run_cmd_hooks, mcp_zombies, mcp_zombies, at_floor?"true":"false", zc, lc, lbytes, tl_cnt, tl_bytes, tl_max, tl_large);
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
        printf("AGY Tune Doctor Report\n============================================================\n"
               "Rules prefix   : ~%d tok (%d B)\n"
               "Skills prefix  : ~%d tok (%d unique, %d dup, %d heavy >120tok)\n"
               "Prompt audit   : %d rule(s), %d flagged (boosters=%d, rituals=%d, scaffolds=%d, mandate_sub=%d, bloated=%d)\n"
               "State hygiene  : %d cli logs, %d empty crash logs\n"
               "Floors/headroom: prefix ~%d/1900 tok (reclaimable ~%d, %.1f%%), hook ~%d/5 ms, zombie MCP %d/0\n",
               rtok, rbytes, stok, nsk, ndup, heavy_cnt, rscanned, nflag, t_boost, t_rit, t_scaf, t_sub, t_bloat,
               lc, zc, t_cur, t_rec, t_pct, 5 + hook_ms, mcp_zombies);
        if (at_floor && (nf == 0 || sev_rank(findings[0].sev) > 1)) puts("Tuning status  : [AT PRACTICAL FLOOR]");
        printf("\nProposals (%d):\n", nf);
        for (int i = 0; i < nf; i++) printf("  [%s] (%s, %s) %s\n         Fix: %s\n", findings[i].sev, findings[i].cat, findings[i].risk, findings[i].msg, findings[i].fix);
        if (!nf) puts("  [OK] No actionable issues detected.");
    }
    free(seen_dirs); free(skills); free(dups);
    return 0;
}

/* ==== 10. ONE-SHOT UNIFIED DIAGNOSTIC WORKFLOW (check, ~5ms) ==== */
static int cmd_check(int argc, char **argv, const char *argv0) {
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

int main(int argc, char **argv) {
    if (argc < 2 || !strcmp(argv[1],"guard")) return cmd_guard();
    if (!strcmp(argv[1],"cmd-guard")) return cmd_shell_guard();
    if (!strcmp(argv[1],"stop-compact")) return cmd_stop_compact(argv[0]);
    if (!strcmp(argv[1],"post-compact")) return cmd_post_compact();
    if (!strcmp(argv[1],"session-start")) return cmd_session_start();
    if (!strcmp(argv[1],"audit")) return cmd_audit(argc-2, argv+2);
    if (!strcmp(argv[1],"doctor")) return cmd_doctor(argc-2, argv+2, argv[0]);
    if (!strcmp(argv[1],"ledger")) return cmd_ledger(argc-2, argv+2);
    if (!strcmp(argv[1],"check")) return cmd_check(argc-2, argv+2, argv[0]);
    if (!strcmp(argv[1],"pause") || !strcmp(argv[1],"resume")) return cmd_pause_resume(!strcmp(argv[1],"pause"), argc>=3 && !strcmp(argv[2],"--json"));
    if (!strcmp(argv[1],"status")) {
        int tail = 10; bool aj = false, aa = false;
        for (int i = 2; i < argc; i++) {
            if (!strcmp(argv[i],"--tail") && i+1<argc) tail = atoi(argv[++i]);
            else if (!strcmp(argv[i],"--json")) aj = true;
            else if (!strcmp(argv[i],"--agent")) aa = true;
        }
        return cmd_status(tail, aj, aa);
    }
    fprintf(stderr, "agy-tune: unknown subcommand '%s'\n", argv[1]);
    return 2;
}
