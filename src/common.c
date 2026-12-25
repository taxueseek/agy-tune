/* agy-tune common utilities: unified AGY_TUNE_* config, UTF-8 safe truncation, JSON scanner, paths, events */
#include "agy_tune.h"

const char *const BIN_EXTS[] = {
    ".png",".jpg",".jpeg",".gif",".webp",".bmp",".ico",".svg",".heic",".heif",
    ".pdf",".docx",".doc",".pptx",".ppt",".odt",".odp",".xlsx",".xls",".ods",
    ".mp4",".webm",".mov",".mp3",".wav",".m4a",".aac",".ogg",".opus",".flac",
    ".zip",".tar",".gz",".7z",".db",".sqlite",".pb",".woff",".woff2",NULL
};
const char *const IMG_EXTS[] = {".png",".jpg",".jpeg",".webp",".gif",".bmp",".heic",".heif",NULL};
const char *const SKIP_DIRS[] = {
    ".git",".hg",".svn","node_modules","dist","build","__pycache__",".venv","venv",
    ".next",".nuxt","target",".cache","coverage",".trash",".pytest_cache",".mypy_cache",".ruff_cache",NULL
};

static bool str_is_truthy(const char *v) {
    return v && (!strcasecmp(v,"1") || !strcasecmp(v,"true") || !strcasecmp(v,"yes") || !strcasecmp(v,"on"));
}
static bool str_is_falsy(const char *v) {
    return v && (!strcasecmp(v,"0") || !strcasecmp(v,"false") || !strcasecmp(v,"no") || !strcasecmp(v,"off"));
}

const char *env_str2(const char *primary, const char *legacy) {
    if (primary) {
        const char *v = getenv(primary);
        if (v && *v) return v;
    }
    if (legacy) {
        const char *v = getenv(legacy);
        if (v && *v) return v;
    }
    return NULL;
}

long env_long2(const char *primary, const char *legacy, long def, long minv) {
    const char *v = env_str2(primary, legacy);
    if (!v || !*v) return def;
    char *e = NULL;
    long n = strtol(v, &e, 10);
    return (e != v && !*e && n >= minv) ? n : def;
}

bool env_truthy(const char *k) {
    return str_is_truthy(k ? getenv(k) : NULL);
}

bool env_truthy2(const char *primary, const char *legacy) {
    if (primary) {
        const char *v = getenv(primary);
        if (v && *v) return str_is_truthy(v);
    }
    if (legacy) {
        const char *v = getenv(legacy);
        if (v && *v) return str_is_truthy(v);
    }
    return false;
}

bool env_feature_disabled(const char *primary_toggle, const char *legacy_disable) {
    if (primary_toggle) {
        const char *v = getenv(primary_toggle);
        if (v && *v) {
            if (str_is_falsy(v)) return true;
            if (str_is_truthy(v)) return false;
        }
    }
    return legacy_disable ? env_truthy(legacy_disable) : false;
}

int deprecated_envs_used(char *out, size_t cap) {
    static const char *const PAIRS[][2] = {
        {"AGY_CONTEXT_GUARD_MAX_LINES", "AGY_TUNE_READ_MAX_LINES"},
        {"AGY_CONTEXT_GUARD_MAX_BYTES", "AGY_TUNE_READ_MAX_BYTES"},
        {"AGY_CONTEXT_GUARD_MODE", "AGY_TUNE_READ_MODE"},
        {"AGY_CONTEXT_GUARD_DEDUP_SEC", "AGY_TUNE_DEDUP_SEC"},
        {"AGY_CONTEXT_GUARD_IMG_CTX_TOKENS", "AGY_TUNE_IMG_CTX_TOKENS"},
        {"AGY_CONTEXT_GUARD_ALLOW_LONG_IMG", "AGY_TUNE_ALLOW_LONG_IMG"},
        {"AGY_CONTEXT_GUARD_DATA_DIR", "AGY_TUNE_DATA_DIR"},
        {"AGY_CMD_GUARD_DISABLE", "AGY_TUNE_CMD_GUARD=0"},
        {"AGY_SSD_GUARD_DISABLE", "AGY_TUNE_SSD_GUARD=0"},
        {"AGY_POST_COMPACT_DISABLE", "AGY_TUNE_POST_COMPACT=0"},
        {"AGY_SESSION_START_DISABLED", "AGY_TUNE_SNAPSHOT=off"},
        {"AGY_SAFE_RM_ROOTS", "AGY_TUNE_SAFE_RM_ROOTS"},
        {NULL, NULL}
    };
    if (out && cap) out[0] = '\0';
    size_t pos = 0; int cnt = 0;
    for (int i = 0; PAIRS[i][0]; i++) {
        const char *lv = getenv(PAIRS[i][0]);
        if (lv && *lv) {
            cnt++;
            if (out && cap) append_fmt(out, cap, &pos, "%s%s->%s", cnt > 1 ? ", " : "", PAIRS[i][0], PAIRS[i][1]);
        }
    }
    return cnt;
}

bool has_ext(const char *p, const char *const *exts) {
    const char *d = strrchr(p, '.');
    if (!d) return false;
    for (int i = 0; exts[i]; i++) if (!strcasecmp(d, exts[i])) return true;
    return false;
}

bool in_list(const char *s, const char *const *lst) {
    for (int i = 0; lst[i]; i++) if (!strcmp(s, lst[i])) return true;
    return false;
}

bool is_wch(char c) { return isalnum((unsigned char)c) || c == '_'; }

const char *ci_find(const char *hay, const char *ndl) {
    size_t nl = strlen(ndl);
    if (!nl) return hay;
    for (const char *p = hay; *p; p++) if (!strncasecmp(p, ndl, nl)) return p;
    return NULL;
}

const char *base_name(const char *p) { const char *s = strrchr(p, '/'); return s ? s + 1 : p; }

void join_path(char *o, size_t c, const char *a, const char *b) {
    size_t l = strlen(a);
    snprintf(o, c, "%s%s%s", a, (l && a[l-1] == '/') ? "" : "/", b);
}

void get_gemini_home(char *out, size_t cap) {
    const char *gh = env_str2("AGY_TUNE_HOME", "AGY_HOME");
    if (!gh || !*gh) gh = getenv("AGY_GEMINI_DIR");
    if (gh && *gh) { snprintf(out, cap, "%s", gh); return; }
    const char *hm = getenv("HOME");
    snprintf(out, cap, "%s/.gemini", hm ? hm : "");
}

const char *detect_surface_from_path(const char *path) {
    if (!path || !*path) return NULL;
    if (strstr(path, "/antigravity-cli/") || strstr(path, "\\antigravity-cli\\")) return "antigravity-cli";
    if (strstr(path, "/antigravity-ide/") || strstr(path, "\\antigravity-ide\\")) return "antigravity-ide";
    if (strstr(path, "/antigravity/") || strstr(path, "\\antigravity\\")) return "antigravity";
    return NULL;
}

const char *get_app_data_dir(const char *gh) {
    const char *app = env_str2("AGY_TUNE_APP_DATA_DIR", "AGY_APP_DATA_DIR");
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

const char *resolve_surface_dir(const char *gh, const char *hint_path) {
    const char *app = env_str2("AGY_TUNE_APP_DATA_DIR", "AGY_APP_DATA_DIR");
    if (app && *app) return app;
    const char *det = detect_surface_from_path(hint_path);
    return det ? det : get_app_data_dir(gh);
}

void get_state_dir(char *out, size_t cap, bool create) {
    const char *v = env_str2("AGY_TUNE_DATA_DIR", "AGY_CONTEXT_GUARD_DATA_DIR");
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

bool auto_compact_enabled(const char *sd) {
    if (env_feature_disabled("AGY_TUNE_AUTO_COMPACT", "AGY_AUTO_COMPACT_DISABLE") || env_truthy("AGY_COMPACT_DISABLE")) return false;
    if (env_truthy2("AGY_TUNE_AUTO_COMPACT", "AGY_AUTO_COMPACT")) return true;
    if (!sd || !*sd) return false;
    char sent[4160]; join_path(sent, sizeof(sent), sd, "auto-compact.enabled");
    return access(sent, F_OK) == 0;
}

bool agy_fast_is_enabled(const char *gh) {
    if (!gh || !*gh) return false;
    char pj[4224]; snprintf(pj, sizeof(pj), "%s/config/plugins/agy-fast/plugin.json", gh);
    struct stat st;
    if (stat(pj, &st) != 0 || !S_ISREG(st.st_mode)) return false;
    char cfgp[4224]; join_path(cfgp, sizeof(cfgp), gh, "config/config.json");
    char *txt = read_file_all(cfgp, 131072, NULL);
    if (!txt) return true;
    bool enabled = true;
    const char *pl = jobj_get(txt, "plugins");
    if (pl && *pl == '{') {
        const char *af = jobj_get(pl, "agy-fast");
        if (af && *af == '{') jval_bool(jobj_get(af, "enabled"), &enabled);
    }
    free(txt);
    return enabled;
}

/* Safely truncate UTF-8 string to <= max_bytes without splitting multi-byte codepoints */
void utf8_safe_trunc(char *s, size_t max_bytes) {
    if (!s) return;
    size_t len = strlen(s);
    if (len <= max_bytes) return;
    size_t p = max_bytes;
    while (p > 0 && ((unsigned char)s[p] & 0xC0) == 0x80) p--;
    if (p > 0) {
        /* If byte at p-1 is a lead byte whose sequence extends past max_bytes, back up over it too */
        size_t i = p;
        while (i > 0 && ((unsigned char)s[i - 1] & 0xC0) == 0x80) i--;
        if (i > 0) {
            unsigned char lead = (unsigned char)s[i - 1];
            size_t seq = (lead < 0x80) ? 1 : (lead < 0xE0) ? 2 : (lead < 0xF0) ? 3 : 4;
            if ((i - 1) + seq > max_bytes) p = i - 1;
        }
    }
    s[p] = '\0';
}

void fprint_jstr(FILE *fp, const char *s, size_t maxc) {
    for (size_t n = 0; s && *s && n < maxc; s++, n++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"') fputs("\\\"", fp); else if (c == '\\') fputs("\\\\", fp);
        else if (c == '\n') fputs("\\n", fp); else if (c == '\r') fputs("\\r", fp);
        else if (c == '\t') fputs("\\t", fp); else if (c < 0x20) fprintf(fp, "\\u%04x", c);
        else fputc(c, fp);
    }
}

void append_fmt(char *buf, size_t cap, size_t *pos, const char *fmt, ...) {
    if (!buf || !cap || !pos || *pos >= cap - 1) return;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf + *pos, cap - *pos, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    size_t remain = cap - 1 - *pos;
    *pos = ((size_t)n >= remain) ? cap - 1 : (*pos + (size_t)n);
}

const char *path_tail(const char *p, size_t keep, char *out, size_t cap) {
    size_t l = strlen(p ? p : "");
    if (l <= keep) { snprintf(out, cap, "%s", p ? p : ""); return out; }
    const char *s = p + (l - keep);
    while (*s && ((unsigned char)*s & 0xC0) == 0x80) s++;
    snprintf(out, cap, "...%s", s);
    return out;
}

char *read_stdin_all(char *sbuf, size_t scap, size_t *out_len) {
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

char *read_file_all(const char *path, size_t max_b, size_t *olen) {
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

uint64_t hash64(const char *s) {
    uint64_t h = 14695981039346656037ULL;
    for (const unsigned char *p = (const unsigned char *)s; p && *p; p++) { h ^= *p; h *= 1099511628211ULL; }
    return h ? h : 1;
}

int est_tokens_str(const char *s) {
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

/* ---- Minimal JSON scanner ---- */
const char *skip_ws(const char *p) { while (*p && isspace((unsigned char)*p)) p++; return p; }

const char *parse_jstr(const char *p, char *out, size_t cap) {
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

const char *skip_jval(const char *p) {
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

const char *jobj_get(const char *obj, const char *key) {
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

bool jval_str(const char *v, char *o, size_t c) { return v && *v == '"' && parse_jstr(v, o, c) != NULL; }

bool jval_long(const char *v, long *o) {
    if (!v || (!isdigit((unsigned char)*v) && *v != '-')) return false;
    char *e = NULL; long x = strtol(v, &e, 10);
    if (e == v || *e == '.') return false;
    *o = x; return true;
}

bool jval_bool(const char *v, bool *o) {
    if (!v) return false;
    if (!strncmp(v, "true", 4)) { *o = true; return true; }
    if (!strncmp(v, "false", 5)) { *o = false; return true; }
    return false;
}

bool fast_long(const char *ln, const char *needle, long *out) {
    const char *p = strstr(ln, needle);
    if (!p) return false;
    p = skip_ws(p + strlen(needle));
    return jval_long(p, out);
}

bool fast_str(const char *ln, const char *needle, char *out, size_t cap) {
    const char *p = strstr(ln, needle);
    if (!p) return false;
    p = skip_ws(p + strlen(needle));
    return jval_str(p, out, cap);
}

void append_event_saved(const char *act, const char *bn, long s, long e, const char *rsn, long saved_bytes, long saved_lines) {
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

void append_event(const char *act, const char *bn, long s, long e, const char *rsn) {
    append_event_saved(act, bn, s, e, rsn, 0, 0);
}

void scan_file_lb(const char *path, long stop_l, long stop_b, long cl_span, long *ol, long *ob, long *ocl_b) {
    *ol = *ob = *ocl_b = 0; int fd = open(path, O_RDONLY); if (fd < 0) return;
    char b[32768]; long l = 0, by = 0, cb = 0; int lnl = 1; ssize_t r;
    while ((r = read(fd, b, sizeof(b))) > 0) {
        for (ssize_t i = 0; i < r; i++) {
            by++;
            if (l < cl_span) cb++;
            if (b[i] == '\n') l++;
        }
        lnl = (b[r - 1] == '\n');
        if (cl_span > 0 && cb > stop_b && (l == 0 || l > stop_l)) break;
        if (l > stop_l && by > stop_b && l >= cl_span) break;
    }
    if (by > 0 && !lnl) l++;
    close(fd); *ol = l; *ob = by; *ocl_b = cb;
}

bool read_git_dir(const char *cwd, char *gd_out, size_t cap) {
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
        if (gd[0]) { snprintf(gd_out, cap, "%s", gd); return true; }
        char *sl = strrchr(cur, '/'); if (!sl || sl == cur) break; *sl = '\0';
    }
    return false;
}

bool read_git_branch(const char *cwd, char *out, size_t cap) {
    char gd[4120];
    if (!read_git_dir(cwd, gd, sizeof(gd))) return false;
    char hp[4160], hd[256] = ""; join_path(hp, sizeof(hp), gd, "HEAD");
    FILE *f = fopen(hp, "r"); if (!f) return false;
    if (fgets(hd, sizeof(hd), f)) hd[strcspn(hd, "\r\n")] = '\0'; fclose(f);
    if (!strncmp(hd, "ref: refs/heads/", 16)) snprintf(out, cap, "%s", hd + 16);
    else if (!strncmp(hd, "ref: ", 5)) snprintf(out, cap, "%s", hd + 5);
    else snprintf(out, cap, "%.12s", hd[0] ? hd : "HEAD");
    return true;
}
