/* agy-tune unified native C99 engine: guard | cmd-guard | stop-compact | post-compact | session-start | audit | status | pause | resume */
#define _DEFAULT_SOURCE
#define _DARWIN_C_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define DEF_MAX_LINES 250
#define DEF_CLAMP_LINES 200
#define DEF_MAX_BYTES 32768
#define DEF_DEDUP_SEC 60
#define DEF_IMAGE_KB 400
#define EVENT_ROTATE_BYTES 262144
#define MAX_CACHE_ENTRIES 64
#define SNAP_MAX_BYTES 800
#define AUDIT_CACHE_MAGIC 0x41475931u

static const char *const IMG_EXTS[] = {".png",".jpg",".jpeg",".webp",".gif",".bmp",NULL};
static const char *const BIN_EXTS[] = {".png",".jpg",".jpeg",".gif",".webp",".bmp",".ico",".svg",".pdf",".mp4",".mov",".mp3",".wav",".m4a",".zip",".tar",".gz",".7z",".db",".sqlite",".pb",".woff",".woff2",NULL};
static const char *const CODE_EXTS[] = {".py",".js",".jsx",".ts",".tsx",".mjs",".cjs",".go",".rs",".c",".h",".cc",".cpp",".hpp",".java",".kt",".swift",".rb",".php",".cs",".scala",".lua",NULL};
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

static void get_state_dir(char *out, size_t cap, bool create) {
    const char *v = getenv("AGY_CONTEXT_GUARD_DATA_DIR");
    if (v && *v) snprintf(out, cap, "%s", v);
    else if ((v = getenv("PLUGIN_DATA")) && *v) snprintf(out, cap, "%s", v);
    else {
        const char *gh = getenv("AGY_HOME"), *hm = getenv("HOME");
        char pd[4096] = "", par[4096]; struct stat st;
        if (gh && *gh) snprintf(pd, sizeof(pd), "%s/antigravity-cli/plugin_data/agy-tune", gh);
        else if (hm && *hm) snprintf(pd, sizeof(pd), "%s/.gemini/antigravity-cli/plugin_data/agy-tune", hm);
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

static void fprint_jstr(FILE *fp, const char *s, size_t maxc) {
    for (size_t n = 0; s && *s && n < maxc; s++, n++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"') fputs("\\\"", fp); else if (c == '\\') fputs("\\\\", fp);
        else if (c == '\n') fputs("\\n", fp); else if (c == '\r') fputs("\\r", fp);
        else if (c == '\t') fputs("\\t", fp); else if (c < 0x20) fprintf(fp, "\\u%04x", c);
        else fputc(c, fp);
    }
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
typedef struct { long long ts, mtime, size; long s, e; char sess[96], path[1024]; } CacheEnt;

static void append_event(const char *act, const char *bn, long s, long e, const char *rsn) {
    char sdir[4096], lp[4160]; get_state_dir(sdir, sizeof(sdir), true); join_path(lp, sizeof(lp), sdir, "events.jsonl");
    struct stat st;
    if (stat(lp, &st) == 0 && (long long)st.st_size >= EVENT_ROTATE_BYTES) {
        char prev[4180]; join_path(prev, sizeof(prev), sdir, "events.previous.jsonl"); rename(lp, prev);
    }
    FILE *fp = fopen(lp, "a"); if (!fp) return;
    fprintf(fp, "{\"ts\":%lld,\"action\":\"", (long long)time(NULL)); fprint_jstr(fp, act, 32);
    fputs("\",\"file\":\"", fp); fprint_jstr(fp, bn?bn:"", 256);
    fprintf(fp, "\",\"start\":%ld,\"end\":%ld,\"reason\":\"", s, e); fprint_jstr(fp, rsn?rsn:"", 200);
    fputs("\"}\n", fp); fclose(fp);
}
static void emit_deny(const char *act, const char *bn, long s, long e, const char *rsn) {
    append_event(act, bn, s, e, rsn);
    fputs("{\"decision\":\"deny\",\"reason\":\"", stdout); fprint_jstr(stdout, rsn, 2048); puts("\"}");
}
static void emit_clamp(const char *bn, long s, long e, const char *rsn) {
    append_event("clamp", bn, s, e, rsn);
    printf("{\"decision\":\"allow\",\"overwrite\":{\"StartLine\":%ld,\"EndLine\":%ld}}\n", s, e);
}

static bool check_dedup(const char *sess, const char *path, long s, long e, long long mt, long long sz, long win, long *ds, long *de, long long *age) {
    if (win <= 0) return false;
    char cp[4160]; const char *ov = getenv("AGY_CONTEXT_GUARD_CACHE_FILE");
    if (ov && *ov) snprintf(cp, sizeof(cp), "%s", ov);
    else { char sd[4096], fn[64]; get_state_dir(sd, sizeof(sd), true); snprintf(fn, sizeof(fn), "read-cache-%lu.tsv", (unsigned long)getuid()); join_path(cp, sizeof(cp), sd, fn); }
    int fd = open(cp, O_RDWR | O_CREAT, 0600); if (fd < 0) return false;
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) { close(fd); return false; }
    CacheEnt ents[MAX_CACHE_ENTRIES + 1]; int n = 0; long long now = (long long)time(NULL);
    FILE *fp = fdopen(dup(fd), "r");
    if (fp) {
        char ln[2048];
        while (fgets(ln, sizeof(ln), fp) && n < MAX_CACHE_ENTRIES) {
            CacheEnt ce;
            if (sscanf(ln, "%lld\t%95[^\t]\t%ld\t%ld\t%lld\t%lld\t%1023[^\n]", &ce.ts, ce.sess, &ce.s, &ce.e, &ce.mtime, &ce.size, ce.path) == 7
                && now - ce.ts <= win && now >= ce.ts - 5) ents[n++] = ce;
        }
        fclose(fp);
    }
    bool hit = false;
    for (int i = n - 1; i >= 0; i--) {
        if (!strcmp(ents[i].sess, sess) && !strcmp(ents[i].path, path) && ents[i].mtime == mt && ents[i].size == sz && ents[i].s <= s && ents[i].e >= e) {
            *ds = ents[i].s; *de = ents[i].e; *age = now >= ents[i].ts ? now - ents[i].ts : 0; hit = true; break;
        }
    }
    if (!hit) {
        if (n >= MAX_CACHE_ENTRIES) { memmove(ents, ents + 1, (MAX_CACHE_ENTRIES - 1) * sizeof(CacheEnt)); n = MAX_CACHE_ENTRIES - 1; }
        CacheEnt *ce = &ents[n++]; ce->ts = now; ce->s = s; ce->e = e; ce->mtime = mt; ce->size = sz;
        snprintf(ce->sess, sizeof(ce->sess), "%s", sess); snprintf(ce->path, sizeof(ce->path), "%s", path);
        if (lseek(fd, 0, SEEK_SET) == 0 && ftruncate(fd, 0) == 0) {
            FILE *wfp = fdopen(dup(fd), "w");
            if (wfp) { for (int i = 0; i < n; i++) fprintf(wfp, "%lld\t%s\t%ld\t%ld\t%lld\t%lld\t%s\n", ents[i].ts, ents[i].sess, ents[i].s, ents[i].e, ents[i].mtime, ents[i].size, ents[i].path); fclose(wfp); }
        }
    }
    flock(fd, LOCK_UN); close(fd); return hit;
}

static void scan_file_lb(const char *path, long stop_l, long stop_b, long *ol, long *ob) {
    *ol = *ob = 0; int fd = open(path, O_RDONLY); if (fd < 0) return;
    char b[32768]; long l = 0, by = 0; int lnl = 1; ssize_t r;
    while ((r = read(fd, b, sizeof(b))) > 0) {
        by += (long)r;
        for (ssize_t i = 0; i < r; i++) if (b[i] == '\n') l++;
        lnl = (b[r - 1] == '\n');
        if (l > stop_l && by > stop_b) break;
    }
    if (by > 0 && !lnl) l++;
    close(fd); *ol = l; *ob = by;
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

static void try_outline(const char *path, char *out, size_t cap) {
    out[0] = '\0';
    if (!env_truthy("AGY_CONTEXT_GUARD_OUTLINE") || !has_ext(path, CODE_EXTS)) return;
    const char *bs[] = {"/opt/homebrew/bin/ast-grep","/usr/local/bin/ast-grep","/usr/bin/ast-grep",NULL}, *ag = NULL;
    for (int i = 0; bs[i]; i++) if (access(bs[i], X_OK) == 0) { ag = bs[i]; break; }
    if (!ag) return;
    int pfd[2]; if (pipe(pfd) != 0) return;
    pid_t pid = fork();
    if (pid == 0) { close(pfd[0]); dup2(pfd[1], 1); close(pfd[1]); int d=open("/dev/null",O_WRONLY); if(d>=0){dup2(d,2);close(d);} execl(ag,"ast-grep","outline",path,(char*)NULL); _exit(127); }
    close(pfd[1]); if (pid < 0) { close(pfd[0]); return; }
    size_t len = 0; struct pollfd pf = { .fd = pfd[0], .events = POLLIN };
    while (len + 1 < cap && poll(&pf, 1, 180) > 0) { ssize_t r = read(pfd[0], out + len, cap - 1 - len); if (r <= 0) break; len += (size_t)r; }
    close(pfd[0]); int st = 0; if (waitpid(pid, &st, WNOHANG) == 0) { kill(pid, SIGKILL); waitpid(pid, &st, 0); }
    while (len > 0 && ((unsigned char)out[len-1] & 0xC0) == 0x80) len--;
    out[len] = '\0';
}

static int cmd_guard(void) {
    char sd[4096], pp[4128]; get_state_dir(sd, sizeof(sd), false); join_path(pp, sizeof(pp), sd, "paused");
    if (access(pp, F_OK) == 0) { puts("{\"decision\":\"allow\"}"); return 0; }
    char sbuf[65536]; size_t slen = 0; char *raw = read_stdin_all(sbuf, sizeof(sbuf), &slen);
    if (!slen) { puts("{\"decision\":\"allow\"}"); if (raw != sbuf) free(raw); return 0; }

    char tname[64] = "", path[4096] = "", sess[96] = "default";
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
    const char *pv = jobj_get(args, "Path"); if (!pv) pv = jobj_get(args, "path");
    if (!jval_str(pv, path, sizeof(path)) || !path[0]) { puts("{\"decision\":\"allow\"}"); if (raw != sbuf) free(raw); return 0; }

    long s_l = 0, e_l = 0, b_off = 0, ctx_t = 0;
    bool hs = jval_long(jobj_get(args, "StartLine"), &s_l) || jval_long(jobj_get(args, "start_line"), &s_l);
    bool he = jval_long(jobj_get(args, "EndLine"), &e_l) || jval_long(jobj_get(args, "end_line"), &e_l);
    bool hb = jval_long(jobj_get(args, "ByteOffset"), &b_off) || jval_long(jobj_get(args, "byte_offset"), &b_off);
    if (!jval_long(jobj_get(raw, "contextTokens"), &ctx_t)) jval_long(jobj_get(raw, "context_tokens"), &ctx_t);
    if (raw != sbuf) free(raw);

    struct stat st; if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) { puts("{\"decision\":\"allow\"}"); return 0; }
    long ml = env_long("AGY_CONTEXT_GUARD_MAX_LINES", DEF_MAX_LINES, 1);
    long mb = env_long("AGY_CONTEXT_GUARD_MAX_BYTES", DEF_MAX_BYTES, 1);
    long ds = env_long("AGY_CONTEXT_GUARD_DEDUP_SEC", DEF_DEDUP_SEC, 0);
    long ik = env_long("AGY_CONTEXT_GUARD_IMAGE_KB", DEF_IMAGE_KB, 0);
    const char *me = getenv("AGY_CONTEXT_GUARD_MODE"); bool clamp = !(me && !strcasecmp(me, "deny"));
    const char *bn = base_name(path); char msg[1600];

    if (has_ext(path, IMG_EXTS)) {
        if (ik > 0 && ctx_t >= 120000 && (long long)st.st_size > (long long)ik * 1024) {
            snprintf(msg, sizeof(msg), "context-guard: blocked %lldKB image %s at %ldk ctx (>%ldKB). Next: delegate to subagent.", (long long)st.st_size/1024, bn, ctx_t/1000, ik);
            emit_deny("deny", bn, 0, 0, msg); return 0;
        }
        puts("{\"decision\":\"allow\"}"); return 0;
    }
    if (has_ext(path, BIN_EXTS)) { puts("{\"decision\":\"allow\"}"); return 0; }
    if ((hs && s_l <= 0) || (he && e_l <= 0) || (hs && he && s_l > e_l)) {
        snprintf(msg, sizeof(msg), "context-guard: invalid range %ld-%ld for %s. Next: use 1-based StartLine<=EndLine.", s_l, e_l, bn);
        emit_deny("deny", bn, s_l, e_l, msg); return 0;
    }

    long eff_s = hs ? s_l : 1, eff_e = e_l, cl_span = DEF_CLAMP_LINES < ml ? DEF_CLAMP_LINES : ml;
    if (!hb && !hs && !he) {
        long fl = 0, fb = 0; scan_file_lb(path, ml, mb, &fl, &fb);
        if (fl > ml) {
            if (clamp && range_bytes_cap(path, 1, cl_span, mb) <= mb) { emit_clamp(bn, 1, cl_span, "clamped unbounded read"); return 0; }
            char outl[1200]; try_outline(path, outl, sizeof(outl));
            snprintf(msg, sizeof(msg), "context-guard: %s >%ldL. Next: rg -n then read <=200L slice.%s%s", bn, ml, outl[0]?"\nOutline:\n":"", outl);
            emit_deny("deny", bn, 1, fl, msg); return 0;
        }
        if (fb > mb) {
            snprintf(msg, sizeof(msg), "context-guard: %s is %ldB (>%ldB, minified). Next: use rg/jq/head -c.", bn, fb, mb);
            emit_deny("deny", bn, 1, fl, msg); return 0;
        }
        eff_e = fl > 0 ? fl : 1;
    } else if (!hb && he) {
        long sp = eff_e - eff_s + 1;
        if (sp > ml) {
            long ce = eff_s + cl_span - 1;
            if (clamp && range_bytes_cap(path, eff_s, ce, mb) <= mb) { emit_clamp(bn, eff_s, ce, "clamped oversized span"); return 0; }
            snprintf(msg, sizeof(msg), "context-guard: span %ld-%ld (%ldL) >%ldL on %s. Next: read <=200L.", eff_s, eff_e, sp, ml, bn);
            emit_deny("deny", bn, eff_s, eff_e, msg); return 0;
        }
        if (range_bytes_cap(path, eff_s, eff_e, mb) > mb) {
            snprintf(msg, sizeof(msg), "context-guard: slice %ld-%ld of %s >%ldB. Next: narrow range or use rg.", eff_s, eff_e, bn, mb);
            emit_deny("deny", bn, eff_s, eff_e, msg); return 0;
        }
    } else if (!hb && hs && !he) {
        long ce = eff_s + cl_span - 1;
        if (clamp && range_bytes_cap(path, eff_s, ce, mb) <= mb) { emit_clamp(bn, eff_s, ce, "clamped open-ended read"); return 0; }
        snprintf(msg, sizeof(msg), "context-guard: open-ended StartLine=%ld on %s. Next: set EndLine<=%ld.", eff_s, bn, ce);
        emit_deny("deny", bn, eff_s, 0, msg); return 0;
    }
    if (!hb && eff_e > 0) {
        long d_s = 0, d_e = 0; long long age = 0;
        if (check_dedup(sess, path, eff_s, eff_e, (long long)st.st_mtime, (long long)st.st_size, ds, &d_s, &d_e, &age)) {
            snprintf(msg, sizeof(msg), "context-guard: duplicate read of %s lines %ld-%ld (covered by %ld-%ld %llds ago). Next: reuse context.", bn, eff_s, eff_e, d_s, d_e, age);
            emit_deny("dedup", bn, eff_s, eff_e, msg); return 0;
        }
    }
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

    char out[2048], br[128], ml[512] = ""; int pos = snprintf(out, sizeof(out), "[agy-tune snapshot] project=%s", base_name(cwd)), mp = 0;
    if (read_git_branch(cwd, br, sizeof(br))) pos += snprintf(out + pos, sizeof(out) - (size_t)pos, "\ngit: %s", br);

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
                mp += snprintf(ml + mp, sizeof(ml) - (size_t)mp, "%s%s", cnt++ ? "," : "npm: ", k);
                p = skip_ws(p); if (*p == ',') p = skip_ws(p + 1);
            }
        }
    }
    const char *mk[] = {"pyproject.toml","Makefile","Cargo.toml","go.mod",NULL};
    for (int i = 0; mk[i]; i++) { char fp[4120]; join_path(fp, sizeof(fp), cwd, mk[i]); if (access(fp, F_OK) == 0) mp += snprintf(ml + mp, sizeof(ml) - (size_t)mp, "%s%s", mp ? " | " : "", mk[i]); }
    if (mp) pos += snprintf(out + pos, sizeof(out) - (size_t)pos, "\nmanifests: %s", ml);

    DIR *dp = opendir(cwd);
    if (dp) {
        DirEnt ents[64]; int n = 0, dated = 0; struct dirent *de;
        while ((de = readdir(dp)) && n < 64) {
            const char *nm = de->d_name;
            if (in_list(nm, SKIP_DIRS) || (nm[0]=='.' && strcmp(nm,".agents") && strcmp(nm,".github"))) continue;
            if (is_dated(nm)) { dated++; continue; }
            char fp[4120]; join_path(fp, sizeof(fp), cwd, nm); struct stat st;
            if (lstat(fp, &st) != 0) continue;
            snprintf(ents[n].name, sizeof(ents[n].name), "%s", nm); ents[n++].is_dir = S_ISDIR(st.st_mode);
        }
        closedir(dp); qsort(ents, (size_t)n, sizeof(DirEnt), cmp_de);
        if (n > 0) {
            pos += snprintf(out + pos, sizeof(out) - (size_t)pos, "\ntree: ");
            for (int i = 0; i < n && i < 18 && pos < SNAP_MAX_BYTES - 48; i++) {
                if (i) pos += snprintf(out + pos, sizeof(out) - (size_t)pos, ", ");
                pos += snprintf(out + pos, sizeof(out) - (size_t)pos, "%s%s", ents[i].name, ents[i].is_dir ? "/" : "");
                if (ents[i].is_dir) {
                    char sdp[4120]; join_path(sdp, sizeof(sdp), cwd, ents[i].name); DIR *sub = opendir(sdp);
                    if (sub) {
                        char sn[3][64]; int sc = 0; struct dirent *se;
                        while ((se = readdir(sub)) && sc < 3) if (se->d_name[0]!='.' && !in_list(se->d_name, SKIP_DIRS)) snprintf(sn[sc++], 64, "%s", se->d_name);
                        closedir(sub);
                        if (sc) { pos += snprintf(out + pos, sizeof(out) - (size_t)pos, "["); for (int j=0;j<sc;j++) pos += snprintf(out+pos, sizeof(out)-(size_t)pos, "%s%s", j?",":"", sn[j]); pos += snprintf(out+pos, sizeof(out)-(size_t)pos, "]"); }
                    }
                }
            }
            if (dated && pos < SNAP_MAX_BYTES - 24) pos += snprintf(out + pos, sizeof(out) - (size_t)pos, " (+%d dated)", dated);
        }
    }
    if (pos > SNAP_MAX_BYTES) { pos = SNAP_MAX_BYTES - 16; while (pos > 0 && ((unsigned char)out[pos] & 0xC0) == 0x80) pos--; strcpy(out + pos, "\n...(truncated)"); }
    fputs("{\"systemMessage\":\"", stdout); fprint_jstr(stdout, out, SNAP_MAX_BYTES); puts("\"}");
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
    int cc = 0, cd = 0, cu = 0, ccd = 0, cca = 0, ccp = 0, cpc = 0, rcap = (tail>0 && tail<=64) ? tail : 10, rcnt = 0; EvRec ring[64];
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
    int shown = rcnt < rcap ? rcnt : rcap, si = rcnt > rcap ? rcnt - rcap : 0;
    const char *mode = getenv("AGY_CONTEXT_GUARD_MODE"); if (!mode || !*mode) mode = "clamp";
    long ml = env_long("AGY_CONTEXT_GUARD_MAX_LINES", DEF_MAX_LINES, 1), mb = env_long("AGY_CONTEXT_GUARD_MAX_BYTES", DEF_MAX_BYTES, 1);
    long ds = env_long("AGY_CONTEXT_GUARD_DEDUP_SEC", DEF_DEDUP_SEC, 0), ik = env_long("AGY_CONTEXT_GUARD_IMAGE_KB", DEF_IMAGE_KB, 0);
    if (aa) {
        printf("{\"state\":\"%s\",\"runtime\":\"native-c\",\"mode\":\"%s\",\"counts\":{\"clamp\":%d,\"deny\":%d,\"dedup\":%d,\"cmd_deny\":%d,\"cmd_ask\":%d,\"compact\":%d,\"post_compact\":%d},\"recent\":[", paused?"paused":"active", mode, cc, cd, cu, ccd, cca, ccp, cpc);
        int st = shown > 5 ? shown - 5 : 0;
        for (int i = st; i < shown; i++) { EvRec *r=&ring[(si+i)%rcap]; printf("%s{\"action\":\"%s\",\"file\":\"", i>st?",":"", r->act); fprint_jstr(stdout, r->file, 128); printf("\",\"range\":\"%ld-%ld\"}", r->s, r->e); }
        puts("]}"); return 0;
    }
    if (aj) {
        printf("{\"state\":\"%s\",\"paused\":%s,\"runtime\":\"native-c\",\"state_dir\":\"", paused?"paused":"active", paused?"true":"false");
        fprint_jstr(stdout, sd, 4096);
        printf("\",\"config\":{\"mode\":\"%s\",\"max_lines\":%ld,\"max_bytes\":%ld,\"dedup_sec\":%ld,\"image_kb\":%ld,\"outline\":%s,\"cmd_guard\":%s,\"auto_compact\":%s,\"post_compact\":%s},\"event_counts\":{\"clamp\": %d, \"deny\": %d, \"dedup\": %d, \"cmd_deny\": %d, \"cmd_ask\": %d, \"compact\": %d, \"post_compact\": %d},\"recent_events\":[",
               mode, ml, mb, ds, ik, env_truthy("AGY_CONTEXT_GUARD_OUTLINE")?"true":"false",
               env_truthy("AGY_CMD_GUARD_DISABLE")?"false":"true", env_truthy("AGY_AUTO_COMPACT")?"true":"false",
               env_truthy("AGY_POST_COMPACT_DISABLE")?"false":"true",
               cc, cd, cu, ccd, cca, ccp, cpc);
        for (int i = 0; i < shown; i++) { EvRec *r=&ring[(si+i)%rcap]; printf("%s{\"ts\":%lld,\"action\":\"%s\",\"file\":\"", i?",":"", r->ts, r->act); fprint_jstr(stdout, r->file, 128); printf("\",\"start\":%ld,\"end\":%ld}", r->s, r->e); }
        puts("]}"); return 0;
    }
    printf("AGY Tune Guard Status: %s (native-c, mode=%s)\n  State dir : %s\n  Limits    : max_lines=%ld, max_bytes=%ld, dedup_sec=%ld\n  Events    : clamp=%d, deny=%d, dedup=%d, cmd_deny=%d, cmd_ask=%d, compact=%d, post_compact=%d\n",
           paused?"paused":"active", mode, sd, ml, mb, ds, cc, cd, cu, ccd, cca, ccp, cpc);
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
                                        long fl = 0, fb = 0; scan_file_lb(path, 200, 1000000, &fl, &fb); if (fl > 200) r->unb200++;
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
    const char *gh = getenv("AGY_HOME"), *hm = getenv("HOME"); char bdir[4096], cfile[4160];
    if (gh && *gh) snprintf(bdir, sizeof(bdir), "%s/antigravity-cli/brain", gh);
    else snprintf(bdir, sizeof(bdir), "%s/.gemini/antigravity-cli/brain", hm ? hm : "");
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
            struct stat st; if (stat(tp, &st) != 0) continue;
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
    long long saved = (long long)(gclm+gden)*2500, quota = (long long)((double)s_in+0.1*(double)s_ca+5.0*(double)s_out);

    if (aa || aj) {
        printf("{\"since\":\"%s\",\"total_sessions\":%zu,\"coding_sessions\":%zu,\"first_turn_ctx_median\":%ld,\"first_edit_ctx_avg\":%ld,\"first_edit_ctx_median\":%ld,\"first_edit_ctx_p90\":%ld,", since, rcnt, ncod, ft_med, fe_avg, fe_med, fe_p90);
        if (ht) printf("\"trend\":{\"earlier_sessions\":%zu,\"recent_sessions\":%zu,\"earlier_first_edit_median\":%ld,\"recent_first_edit_median\":%ld,\"delta_pct\":%.1f},", en, rn, em, rm, dpct);
        else fputs("\"trend\":null,", stdout);
        printf("\"parallel_gt3_sessions\":%d,\"unbounded_gt200_reads\":%d,\"oversized_gt250_slices\":%d,\"work_efficiently_reminders\":%d,\"total_cmds\":%d,\"unthrottled_cmds\":%d,\"guard_denies\":%d,\"guard_clamps\":%d,\"guard_retries\":%d,\"est_guard_saved_tokens\":%lld,\"cache_hit_pct\":%.1f,\"est_billable_quota\":%lld,\"long_ctx_image_reads\":%d,\"output_spills\":%d,\"stalls_gt60s\":%d,\"tool_output_share_pct\":{",
               par3, unb, sp250, rem, tcmd, ucmd, gden, gclm, gret, saved, cpct, quota, limg, spl, stl);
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
            printf("  context-guard hits: clamps=%d, denies=%d, same-file retries=%d, est saved~%.1fk tokens\n", gclm, gden, gret, saved/1000.0);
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
static bool check_segment_guard(const char *seg, const char *cwd, const char **dec_out, char *rsn, size_t rcap) {
    char toks[32][512]; int nt = tokenize_seg(seg, toks, 32);
    if (nt <= 0) return false;
    const char *b0 = base_name(toks[0]);

    /* 1. rm -rf guardrail */
    if (!strcmp(b0, "rm")) {
        bool hr = false, hf = false, eo = false;
        const char *targs[32]; int nta = 0;
        for (int i = 1; i < nt; i++) {
            if (!eo && !strcmp(toks[i], "--")) { eo = true; continue; }
            if (!eo && toks[i][0] == '-' && toks[i][1]) {
                if (toks[i][1] == '-') {
                    if (!strcmp(toks[i], "--recursive")) hr = true;
                    else if (!strcmp(toks[i], "--force")) hf = true;
                } else {
                    for (const char *c = toks[i] + 1; *c; c++) { if (*c == 'r' || *c == 'R') hr = true; if (*c == 'f') hf = true; }
                }
            } else if (nta < 32) targs[nta++] = toks[i];
        }
        if (hr && hf) {
            const char *hm = getenv("HOME"), *td = getenv("TMPDIR");
            char roots[10][4096]; int nr = 0;
            snprintf(roots[nr++], 4096, "/tmp");
            snprintf(roots[nr++], 4096, "/private/tmp");
            if (td && *td && nr < 10) { snprintf(roots[nr++], 4096, "%s", td); char rp[4096]; if (realpath(td, rp) && nr < 10) snprintf(roots[nr++], 4096, "%s", rp); }
            if (hm && *hm) {
                if (nr < 10) snprintf(roots[nr++], 4096, "%s/tmp", hm);
                if (nr < 10) snprintf(roots[nr++], 4096, "%s/scratch", hm);
                if (nr < 10) snprintf(roots[nr++], 4096, "%s/.t3/scratch", hm);
            }
            if (cwd && *cwd && nr < 10) {
                snprintf(roots[nr++], 4096, "%s", cwd);
                char rp[4096]; if (realpath(cwd, rp) && nr < 10) snprintf(roots[nr++], 4096, "%s", rp);
            }
            for (int i = 0; i < nta; i++) {
                const char *rt = targs[i];
                char norm[512]; snprintf(norm, sizeof(norm), "%s", rt);
                size_t nl = strlen(norm); while (nl > 1 && norm[nl-1] == '/') norm[--nl] = '\0';
                if (in_list(rt, CAT_RM_PATHS) || in_list(norm, CAT_RM_PATHS) || (hm && *hm && !strcmp(norm, hm))) {
                    *dec_out = "deny"; snprintf(rsn, rcap, "cmd-guard: blocked rm -rf on critical path (%s)", rt); return true;
                }
                if (rt[0] == '/' || rt[0] == '~' || rt[0] == '$') {
                    char ex[4096], rp[4096]; expand_target(rt, ex, sizeof(ex));
                    const char *chk = realpath(ex, rp) ? rp : ex;
                    bool safe = false;
                    for (int r = 0; r < nr; r++) if (path_under_root(chk, roots[r])) { safe = true; break; }
                    if (!safe) {
                        *dec_out = "force_ask"; snprintf(rsn, rcap, "cmd-guard: rm -rf outside workspace/tmp (%s) requires confirmation", rt); return true;
                    }
                } else if (has_parent_trav(rt)) {
                    *dec_out = "force_ask"; snprintf(rsn, rcap, "cmd-guard: rm -rf with parent traversal (%s) requires confirmation", rt); return true;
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
        for (int i = 1; i < nt; i++) {
            if (!strcmp(toks[i], "-C") || !strcmp(toks[i], "-c") || !strcmp(toks[i], "--git-dir") || !strcmp(toks[i], "--work-tree")) { i++; continue; }
            if (toks[i][0] == '-') continue;
            sub_i = i; break;
        }
        if (sub_i > 0) {
            const char *sub = toks[sub_i];
            if (!strcmp(sub, "push")) {
                for (int i = sub_i + 1; i < nt; i++) {
                    if (!strcmp(toks[i], "--force") || !strcmp(toks[i], "--force-with-lease") || !strcmp(toks[i], "-f") || (toks[i][0] == '+' && toks[i][1])) {
                        *dec_out = "force_ask"; snprintf(rsn, rcap, "cmd-guard: git push --force/-f requires confirmation"); return true;
                    }
                }
                for (int i = sub_i + 1; i < nt; i++) {
                    const char *t = toks[i], *col = strrchr(t, ':');
                    const char *ref = col ? col + 1 : t;
                    if (!strcmp(ref, "main") || !strcmp(ref, "master")) {
                        *dec_out = "force_ask"; snprintf(rsn, rcap, "cmd-guard: direct git push to main/master requires confirmation"); return true;
                    }
                }
            } else if (!strcmp(sub, "reset")) {
                for (int i = sub_i + 1; i < nt; i++) if (!strcmp(toks[i], "--hard")) {
                    *dec_out = "force_ask"; snprintf(rsn, rcap, "cmd-guard: git reset --hard or git clean -f requires confirmation"); return true;
                }
            } else if (!strcmp(sub, "clean")) {
                for (int i = sub_i + 1; i < nt; i++) if (toks[i][0] == '-' && toks[i][1] != '-' && strchr(toks[i] + 1, 'f')) {
                    *dec_out = "force_ask"; snprintf(rsn, rcap, "cmd-guard: git reset --hard or git clean -f requires confirmation"); return true;
                }
            }
        }
    }

    /* 4. Destructive docker guardrails */
    if (!strcmp(b0, "docker") && nt >= 3) {
        if ((!strcmp(toks[1], "system") && !strcmp(toks[2], "prune")) ||
            (!strcmp(toks[1], "volume") && (!strcmp(toks[2], "prune") || !strcmp(toks[2], "rm")))) {
            *dec_out = "force_ask"; snprintf(rsn, rcap, "cmd-guard: docker prune/volume rm requires confirmation"); return true;
        }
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
    jval_str(jobj_get(raw, "cwd"), cwd, sizeof(cwd));
    if (raw != sbuf) free(raw);

    const char *dec = NULL; char rsn[512] = "";
    /* Split into segments by ; & | outside quotes */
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
        if (check_segment_guard(seg, cwd, &dec, rsn, sizeof(rsn))) {
            emit_cmd_dec(dec, cmd, rsn); return 0;
        }
    }

    /* 5. Destructive SQL (full command scan) */
    if (ci_has_phrase(cmd, "drop", "database") || ci_has_phrase(cmd, "drop", "schema") ||
        ci_has_phrase(cmd, "drop", "table") || ci_has_phrase(cmd, "truncate", "table")) {
        emit_cmd_dec("force_ask", cmd, "cmd-guard: destructive SQL (DROP/TRUNCATE) requires confirmation");
        return 0;
    }

    puts("{\"decision\":\"allow\"}");
    return 0;
}

/* ==== 6. OPT-IN STOP-HOOK HIGH-CONTEXT AUTO-COMPACT (~2ms fast path) ==== */
static int cmd_stop_compact(const char *argv0) {
    if (!env_truthy("AGY_AUTO_COMPACT")) { puts("{}"); return 0; }
    char sd[4096], sent[4128]; get_state_dir(sd, sizeof(sd), false); join_path(sent, sizeof(sent), sd, "paused");
    if (access(sent, F_OK) == 0) { puts("{}"); return 0; }

    long thresh = env_long("AGY_COMPACT_IMMEDIATE_TOKENS", 220000, 0);
    if (thresh <= 0) { puts("{}"); return 0; }

    char sbuf[16384]; size_t rlen = 0; char *raw = read_stdin_all(sbuf, sizeof(sbuf), &rlen);
    if (!rlen) { puts("{}"); if (raw != sbuf) free(raw); return 0; }
    char cid[128] = "", last_in[256] = "", term_rsn[64] = "";
    bool fully_idle = true, cont_active = false;
    jval_str(jobj_get(raw, "conversationId"), cid, sizeof(cid));
    jval_str(jobj_get(raw, "lastUserInput"), last_in, sizeof(last_in));
    jval_str(jobj_get(raw, "terminationReason"), term_rsn, sizeof(term_rsn));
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
    const char *hm = getenv("HOME"), *app = getenv("AGY_APP_DATA_DIR");
    if (!app || !*app) app = "antigravity-cli";
    char gdir[4096], tp[4200];
    if (gh && *gh) snprintf(gdir, sizeof(gdir), "%s", gh);
    else snprintf(gdir, sizeof(gdir), "%s/.gemini", hm ? hm : "");
    snprintf(tp, sizeof(tp), "%s/%s/brain/%s/.system_generated/logs/transcript.jsonl", gdir, app, cid);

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
            sleep(3);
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
static void sanitize_cid(const char *src, char *dst, size_t cap) {
    size_t j = 0;
    for (size_t i = 0; src[i] && j + 1 < cap && j < 64; i++) {
        unsigned char c = (unsigned char)src[i];
        dst[j++] = (isalnum(c) || c == '_' || c == '.' || c == '-') ? (char)c : '_';
    }
    dst[j] = '\0';
}

static void unquote_inplace(char *s) {
    size_t len = strlen(s);
    while (len >= 2 && s[0] == '"' && s[len - 1] == '"') {
        memmove(s, s + 1, len - 2);
        len -= 2;
        s[len] = '\0';
    }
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

    char cid[128] = "", cwd[4096] = "";
    const char *cv = jobj_get(raw, "conversationId"); if (!cv) cv = jobj_get(raw, "session_id");
    jval_str(cv, cid, sizeof(cid));
    const char *ws = jobj_get(raw, "workspacePaths"); if (!ws) ws = jobj_get(raw, "workspace_paths");
    if (ws && *ws == '[') jval_str(skip_ws(ws + 1), cwd, sizeof(cwd));
    if (!cwd[0]) jval_str(jobj_get(raw, "cwd"), cwd, sizeof(cwd));
    if (raw != sbuf) free(raw);
    if (!cid[0]) { puts("{}"); return 0; }

    const char *gh = getenv("AGY_HOME");
    if (!gh || !*gh) gh = getenv("AGY_GEMINI_DIR");
    const char *hm = getenv("HOME"), *app = getenv("AGY_APP_DATA_DIR");
    if (!app || !*app) app = "antigravity-cli";
    char gdir[4096], tp[4200];
    if (gh && *gh) snprintf(gdir, sizeof(gdir), "%s", gh);
    else snprintf(gdir, sizeof(gdir), "%s/.gemini", hm ? hm : "");
    snprintf(tp, sizeof(tp), "%s/%s/brain/%s/.system_generated/logs/transcript.jsonl", gdir, app, cid);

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
    if (ckpt_step <= 0) { fclose(f); puts("{}"); return 0; }

    char scid[80], sfile[4224];
    sanitize_cid(cid, scid, sizeof(scid));
    snprintf(sfile, sizeof(sfile), "%s/restore-%s.step", sd, scid);
    FILE *sf = fopen(sfile, "r");
    if (sf) {
        long prev_step = 0;
        if (fscanf(sf, "%ld", &prev_step) == 1 && prev_step >= ckpt_step) {
            fclose(sf); fclose(f); puts("{}"); return 0;
        }
        fclose(sf);
    }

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

    /* Persist one-shot step marker */
    get_state_dir(sd, sizeof(sd), true);
    sf = fopen(sfile, "w");
    if (sf) { fprintf(sf, "%ld\n", ckpt_step); fclose(sf); }

    if (rcnt == 0 && !br[0]) { puts("{}"); return 0; }

    char msg[720]; int pos = snprintf(msg, sizeof(msg), "[agy-tune post-compact]");
    if (br[0]) pos += snprintf(msg + pos, sizeof(msg) - (size_t)pos, " | branch=%s", br);
    if (rcnt > 0) {
        pos += snprintf(msg + pos, sizeof(msg) - (size_t)pos, " | pre-compact files: ");
        for (int i = 0; i < rcnt && pos < (int)sizeof(msg) - 160; i++) {
            pos += snprintf(msg + pos, sizeof(msg) - (size_t)pos, "%s[%s] %s", i ? ", " : "", redit[i] ? "edit" : "read", rpaths[i]);
        }
    }
    pos += snprintf(msg + pos, sizeof(msg) - (size_t)pos, " | Do not re-run completed side-effectful commands; read transcript.jsonl by line slice if earlier detail is needed.");
    if (pos > 700) { strcpy(msg + 697, "..."); }

    char cid12[16], rsn[64];
    snprintf(cid12, sizeof(cid12), "%.12s", cid);
    snprintf(rsn, sizeof(rsn), "post_compact restored %d files", rcnt);
    append_event("post_compact", cid12, ckpt_step, 0, rsn);

    printf("{\"injectSteps\":[{\"systemMessage\":{\"systemMessage\":\"");
    fprint_jstr(stdout, msg, 700);
    puts("\"}}],\"terminationBehavior\":\"\"}");
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2 || !strcmp(argv[1],"guard")) return cmd_guard();
    if (!strcmp(argv[1],"cmd-guard")) return cmd_shell_guard();
    if (!strcmp(argv[1],"stop-compact")) return cmd_stop_compact(argv[0]);
    if (!strcmp(argv[1],"post-compact")) return cmd_post_compact();
    if (!strcmp(argv[1],"session-start")) return cmd_session_start();
    if (!strcmp(argv[1],"audit")) return cmd_audit(argc-2, argv+2);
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
