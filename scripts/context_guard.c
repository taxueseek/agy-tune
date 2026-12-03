/*
 * agy-tune PreToolUse context-guard hook for read_file (native C99).
 *
 * Blocks unbounded, oversized (>MAX_LINES), invalid-range (start > end),
 * or huge/minified (>MAX_BYTES) text reads so <work_efficiently> cannot
 * trigger context bloat. Fails open on parse/IO errors or binary/media files.
 */

#define _DEFAULT_SOURCE
#define _DARWIN_C_SOURCE

#include <ctype.h>
#include <errno.h>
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

#define DEFAULT_MAX_LINES 250
#define DEFAULT_CLAMP_LINES 200
#define DEFAULT_MAX_BYTES 32768
#define DEFAULT_DEDUP_SEC 60
#define DEFAULT_IMAGE_KB 400
#define OUTLINE_MAX_BYTES 1600
#define OUTLINE_TIMEOUT_MS 200
#define MAX_CACHE_ENTRIES 64
#define EVENT_LOG_MAX_BYTES 262144
#define MAX_STDIN_BYTES   (2 * 1024 * 1024)

static const char *const IMAGE_EXTS[] = {
    ".png", ".jpg", ".jpeg", ".webp", ".gif", ".bmp", NULL
};

static const char *const CODE_EXTS[] = {
    ".py", ".js", ".jsx", ".ts", ".tsx", ".mjs", ".cjs",
    ".go", ".rs", ".c", ".h", ".cc", ".cpp", ".hpp",
    ".java", ".kt", ".swift", ".rb", ".php", ".cs", ".scala", ".lua",
    NULL
};

static const char *const BINARY_EXTS[] = {
    ".png", ".jpg", ".jpeg", ".gif", ".webp", ".bmp", ".ico", ".svg",
    ".pdf", ".mp4", ".mov", ".mp3", ".wav", ".m4a",
    ".zip", ".tar", ".gz", ".7z", ".db", ".sqlite", ".pb", ".woff", ".woff2",
    NULL
};

static long env_positive_long(const char *name, long fallback) {
    const char *v = getenv(name);
    if (!v || !*v) return fallback;
    char *end = NULL;
    long val = strtol(v, &end, 10);
    if (end == v || *end != '\0' || val <= 0) return fallback;
    return val;
}

static long env_nonneg_long(const char *name, long fallback) {
    const char *v = getenv(name);
    if (!v || !*v) return fallback;
    char *end = NULL;
    long val = strtol(v, &end, 10);
    if (end == v || *end != '\0' || val < 0) return fallback;
    return val;
}

typedef struct {
    long long ts;
    char session[128];
    long start;
    long end;
    long long mtime;
    long long size;
    char path[4096];
} ReadCacheEntry;

static void get_state_dir(char *out, size_t out_cap, bool create) {
    const char *override = getenv("AGY_CONTEXT_GUARD_DATA_DIR");
    if (override && *override) {
        snprintf(out, out_cap, "%s", override);
    } else {
        const char *plugin_data = getenv("PLUGIN_DATA");
        if (plugin_data && *plugin_data) {
            snprintf(out, out_cap, "%s", plugin_data);
        } else {
            const char *tmpdir = getenv("TMPDIR");
            if (!tmpdir || !*tmpdir) tmpdir = "/tmp";
            size_t tlen = strlen(tmpdir);
            const char *sep = (tlen > 0 && tmpdir[tlen - 1] == '/') ? "" : "/";
            snprintf(out, out_cap, "%s%sagy-tune-data-%lu", tmpdir, sep, (unsigned long)getuid());
        }
    }
    if (create) {
        mkdir(out, 0700);
    }
}

static bool is_paused(void) {
    char sdir[4096];
    char ppath[4128];
    get_state_dir(sdir, sizeof(sdir), false);
    size_t slen = strlen(sdir);
    const char *sep = (slen > 0 && sdir[slen - 1] == '/') ? "" : "/";
    snprintf(ppath, sizeof(ppath), "%s%spaused", sdir, sep);
    return access(ppath, F_OK) == 0;
}

static void fprint_json_escaped_n(FILE *fp, const char *s, size_t max_chars) {
    size_t n = 0;
    for (; *s && n < max_chars; s++, n++) {
        unsigned char c = (unsigned char)*s;
        switch (c) {
            case '"':  fputs("\\\"", fp); break;
            case '\\': fputs("\\\\", fp); break;
            case '\n': fputs("\\n", fp);  break;
            case '\r': fputs("\\r", fp);  break;
            case '\t': fputs("\\t", fp);  break;
            default:
                if (c < 0x20) {
                    fprintf(fp, "\\u%04x", c);
                } else {
                    fputc(c, fp);
                }
        }
    }
}

static void append_event(const char *action, const char *bname, long start, long end, const char *reason) {
    char sdir[4096];
    char log_path[4160];
    get_state_dir(sdir, sizeof(sdir), true);
    size_t slen = strlen(sdir);
    const char *sep = (slen > 0 && sdir[slen - 1] == '/') ? "" : "/";
    snprintf(log_path, sizeof(log_path), "%s%sevents.jsonl", sdir, sep);

    struct stat lst;
    if (stat(log_path, &lst) == 0 && (long long)lst.st_size >= (long long)EVENT_LOG_MAX_BYTES) {
        char prev_path[4180];
        snprintf(prev_path, sizeof(prev_path), "%s%sevents.previous.jsonl", sdir, sep);
        rename(log_path, prev_path);
    }

    FILE *fp = fopen(log_path, "a");
    if (!fp) return;
    fprintf(fp, "{\"ts\":%lld,\"action\":\"", (long long)time(NULL));
    fprint_json_escaped_n(fp, action, 32);
    fputs("\",\"file\":\"", fp);
    fprint_json_escaped_n(fp, bname ? bname : "", 256);
    fprintf(fp, "\",\"start\":%ld,\"end\":%ld,\"reason\":\"", start, end);
    fprint_json_escaped_n(fp, reason ? reason : "", 240);
    fputs("\"}\n", fp);
    fclose(fp);
}

static void get_cache_path(char *out, size_t out_cap) {
    const char *override = getenv("AGY_CONTEXT_GUARD_CACHE_FILE");
    if (override && *override) {
        snprintf(out, out_cap, "%s", override);
        return;
    }
    char sdir[4096];
    get_state_dir(sdir, sizeof(sdir), true);
    size_t slen = strlen(sdir);
    const char *sep = (slen > 0 && sdir[slen - 1] == '/') ? "" : "/";
    snprintf(out, out_cap, "%s%sread-cache-%lu.tsv", sdir, sep, (unsigned long)getuid());
}

static void sanitize_session_key(const char *src, char *out, size_t out_cap) {
    if (!src || !*src || out_cap == 0) {
        if (out_cap > 0) snprintf(out, out_cap, "default");
        return;
    }
    size_t len = 0;
    for (; *src && len + 1 < out_cap; src++) {
        unsigned char c = (unsigned char)*src;
        if (c == '\t' || c == '\n' || c == '\r' || c < 0x20) continue;
        out[len++] = (char)c;
    }
    while (len > 0 && out[len - 1] == ' ') len--;
    size_t lead = 0;
    while (lead < len && out[lead] == ' ') lead++;
    if (lead > 0 && lead < len) {
        memmove(out, out + lead, len - lead);
        len -= lead;
    } else if (lead == len) {
        len = 0;
    }
    if (len == 0) {
        snprintf(out, out_cap, "default");
    } else {
        out[len] = '\0';
    }
}

static bool check_and_record_dedup(const char *session, const char *path, const char *bname,
                                   long req_start, long req_end,
                                   long long mtime, long long size,
                                   long dedup_sec, char *reason_out, size_t reason_cap) {
    if (dedup_sec <= 0) return false;

    char cpath[4096];
    get_cache_path(cpath, sizeof(cpath));
    char lock_path[4120];
    snprintf(lock_path, sizeof(lock_path), "%s.lock", cpath);
    int lock_fd = open(lock_path, O_CREAT | O_RDWR, 0600);
    if (lock_fd >= 0) {
        if (flock(lock_fd, LOCK_EX | LOCK_NB) != 0) {
            close(lock_fd);
            return false;
        }
    }

    long long now = (long long)time(NULL);

    ReadCacheEntry *kept = calloc(MAX_CACHE_ENTRIES + 1, sizeof(ReadCacheEntry));
    if (!kept) {
        if (lock_fd >= 0) {
            flock(lock_fd, LOCK_UN);
            close(lock_fd);
        }
        return false;
    }
    size_t kept_n = 0;
    long long dup_age = -1;
    long dup_start = 0, dup_end = 0;

    FILE *fp = fopen(cpath, "r");
    if (fp) {
        char line[4800];
        while (fgets(line, sizeof(line), fp)) {
            size_t len = strlen(line);
            while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) {
                line[--len] = '\0';
            }
            char *p1 = strchr(line, '\t');
            if (!p1) continue;
            *p1++ = '\0';
            char *p2 = strchr(p1, '\t');
            if (!p2) continue;
            *p2++ = '\0';
            char *p3 = strchr(p2, '\t');
            if (!p3) continue;
            *p3++ = '\0';
            char *p4 = strchr(p3, '\t');
            if (!p4) continue;
            *p4++ = '\0';
            char *p5 = strchr(p4, '\t');
            if (!p5) continue;
            *p5++ = '\0';
            char *p6 = strchr(p5, '\t');
            if (!p6) continue;
            *p6++ = '\0';

            long long ts = strtoll(line, NULL, 10);
            const char *sess = p1;
            long s = strtol(p2, NULL, 10);
            long e = strtol(p3, NULL, 10);
            long long mt = strtoll(p4, NULL, 10);
            long long sz = strtoll(p5, NULL, 10);
            long long age = now - ts;
            if (age < 0 || age > dedup_sec) continue;

            if (strcmp(sess, session) == 0 && strcmp(p6, path) == 0 &&
                mt == mtime && sz == size && req_start >= s && req_end <= e) {
                if (dup_age < 0 || age < dup_age) {
                    dup_age = age;
                    dup_start = s;
                    dup_end = e;
                }
            }

            if (kept_n == MAX_CACHE_ENTRIES) {
                memmove(&kept[0], &kept[1], (MAX_CACHE_ENTRIES - 1) * sizeof(ReadCacheEntry));
                kept_n = MAX_CACHE_ENTRIES - 1;
            }
            kept[kept_n].ts = ts;
            snprintf(kept[kept_n].session, sizeof(kept[kept_n].session), "%s", sess);
            kept[kept_n].start = s;
            kept[kept_n].end = e;
            kept[kept_n].mtime = mt;
            kept[kept_n].size = sz;
            snprintf(kept[kept_n].path, sizeof(kept[kept_n].path), "%s", p6);
            kept_n++;
        }
        fclose(fp);
    }

    if (dup_age >= 0) {
        snprintf(reason_out, reason_cap,
                 "context-guard: duplicate read of %s lines %ld-%ld "
                 "(unchanged, already covered by lines %ld-%ld read %llds ago within %lds window). "
                 "Next: reuse content in context, edit the file, or read a different line range.",
                 bname, req_start, req_end, dup_start, dup_end, dup_age, dedup_sec);
        append_event("dedup", bname, req_start, req_end, reason_out);
        free(kept);
        if (lock_fd >= 0) {
            flock(lock_fd, LOCK_UN);
            close(lock_fd);
        }
        return true;
    }

    if (kept_n == MAX_CACHE_ENTRIES) {
        memmove(&kept[0], &kept[1], (MAX_CACHE_ENTRIES - 1) * sizeof(ReadCacheEntry));
        kept_n = MAX_CACHE_ENTRIES - 1;
    }
    kept[kept_n].ts = now;
    snprintf(kept[kept_n].session, sizeof(kept[kept_n].session), "%s", session);
    kept[kept_n].start = req_start;
    kept[kept_n].end = req_end;
    kept[kept_n].mtime = mtime;
    kept[kept_n].size = size;
    snprintf(kept[kept_n].path, sizeof(kept[kept_n].path), "%s", path);
    kept_n++;

    char tmp_path[4200];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp.%ld", cpath, (long)getpid());
    FILE *out = fopen(tmp_path, "w");
    if (out) {
        for (size_t i = 0; i < kept_n; i++) {
            fprintf(out, "%lld\t%s\t%ld\t%ld\t%lld\t%lld\t%s\n",
                    kept[i].ts, kept[i].session, kept[i].start, kept[i].end,
                    kept[i].mtime, kept[i].size, kept[i].path);
        }
        if (fclose(out) == 0) {
            rename(tmp_path, cpath);
        } else {
            remove(tmp_path);
        }
    }

    free(kept);
    if (lock_fd >= 0) {
        flock(lock_fd, LOCK_UN);
        close(lock_fd);
    }
    return false;
}

static void print_allow(void) {
    fputs("{\"decision\":\"allow\"}\n", stdout);
}

static void print_allow_overwrite_range(const char *bname, long start, long end, long orig_end) {
    char msg[128];
    snprintf(msg, sizeof(msg), "clamped to %ld-%ld (requested end=%ld)", start, end, orig_end);
    append_event("clamp", bname, start, end, msg);
    fprintf(stdout,
            "{\"decision\":\"allow\",\"overwrite\":{\"StartLine\":%ld,\"EndLine\":%ld}}\n",
            start, end);
}

static bool is_clamp_mode(void) {
    const char *m = getenv("AGY_CONTEXT_GUARD_MODE");
    if (!m || !*m) return true;
    return strcmp(m, "deny") != 0;
}

static void print_json_escaped(const char *s) {
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') {
            fputc('\\', stdout);
            fputc(c, stdout);
        } else if (c == '\n') {
            fputs("\\n", stdout);
        } else if (c == '\r') {
            fputs("\\r", stdout);
        } else if (c == '\t') {
            fputs("\\t", stdout);
        } else if (c < 0x20) {
            fprintf(stdout, "\\u%04x", c);
        } else {
            fputc(c, stdout);
        }
    }
}

static void print_deny(const char *reason) {
    fputs("{\"decision\":\"deny\",\"reason\":\"", stdout);
    print_json_escaped(reason);
    fputs("\"}\n", stdout);
}

static void deny_with_event(const char *bname, long start, long end, const char *reason) {
    append_event("deny", bname, start, end, reason);
    print_deny(reason);
}

static const char *base_name(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

static bool has_ext_in_list(const char *path, const char *const *list) {
    const char *name = base_name(path);
    const char *dot = strrchr(name, '.');
    if (!dot) return false;
    char ext[16];
    size_t n = strlen(dot);
    if (n >= sizeof(ext)) return false;
    for (size_t i = 0; i <= n; i++) {
        ext[i] = (char)tolower((unsigned char)dot[i]);
    }
    for (int i = 0; list[i]; i++) {
        if (strcmp(ext, list[i]) == 0) return true;
    }
    return false;
}

static bool is_binary_ext(const char *path) {
    return has_ext_in_list(path, BINARY_EXTS);
}

static bool is_image_ext(const char *path) {
    return has_ext_in_list(path, IMAGE_EXTS);
}

static bool is_code_ext(const char *path) {
    return has_ext_in_list(path, CODE_EXTS);
}

static bool is_outline_enabled(void) {
    const char *v = getenv("AGY_CONTEXT_GUARD_OUTLINE");
    if (!v || !*v) return false;
    while (*v && isspace((unsigned char)*v)) v++;
    return strcasecmp(v, "1") == 0 || strcasecmp(v, "true") == 0 ||
           strcasecmp(v, "yes") == 0 || strcasecmp(v, "on") == 0;
}

static bool find_ast_grep(char *out, size_t out_cap) {
    const char *path_env = getenv("PATH");
    if (path_env && *path_env) {
        const char *p = path_env;
        while (*p) {
            const char *colon = strchr(p, ':');
            size_t len = colon ? (size_t)(colon - p) : strlen(p);
            if (len > 0 && len + 10 < out_cap) {
                memcpy(out, p, len);
                snprintf(out + len, out_cap - len, "/ast-grep");
                if (access(out, X_OK) == 0) return true;
            }
            if (!colon) break;
            p = colon + 1;
        }
    }
    const char *fallbacks[] = {"/opt/homebrew/bin/ast-grep", "/usr/local/bin/ast-grep", NULL};
    for (size_t i = 0; fallbacks[i] != NULL; i++) {
        if (access(fallbacks[i], X_OK) == 0) {
            snprintf(out, out_cap, "%s", fallbacks[i]);
            return true;
        }
    }
    const char *home = getenv("HOME");
    if (home && *home) {
        snprintf(out, out_cap, "%s/.local/bin/ast-grep", home);
        if (access(out, X_OK) == 0) return true;
    }
    return false;
}

static long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000LL + (long long)(ts.tv_nsec / 1000000LL);
}

static bool run_ast_grep_outline(const char *file_path, char *out, size_t out_cap) {
    if (!is_outline_enabled() || out_cap < 32) return false;
    char bin_path[1024];
    if (!find_ast_grep(bin_path, sizeof(bin_path))) return false;

    int pipefd[2];
    if (pipe(pipefd) != 0) return false;

    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return false;
    }
    if (pid == 0) {
        close(pipefd[0]);
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[1]);
        char *argv[] = {bin_path, "outline", "--", (char *)file_path, NULL};
        execv(bin_path, argv);
        _exit(127);
    }

    close(pipefd[1]);
    int flags = fcntl(pipefd[0], F_GETFL, 0);
    if (flags >= 0) fcntl(pipefd[0], F_SETFL, flags | O_NONBLOCK);

    size_t limit = (OUTLINE_MAX_BYTES < out_cap - 16) ? OUTLINE_MAX_BYTES : (out_cap - 16);
    size_t got = 0;
    bool truncated = false;
    bool eof_seen = false;
    long long deadline = now_ms() + OUTLINE_TIMEOUT_MS;

    for (;;) {
        long long rem = deadline - now_ms();
        if (rem <= 0) {
            break;
        }
        struct pollfd pfd;
        pfd.fd = pipefd[0];
        pfd.events = POLLIN;
        pfd.revents = 0;
        int pr = poll(&pfd, 1, (int)rem);
        if (pr == 0) {
            break;
        }
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        char buf[512];
        ssize_t n = read(pipefd[0], buf, sizeof(buf));
        if (n > 0) {
            if (got < limit) {
                size_t take = ((size_t)n <= limit - got) ? (size_t)n : (limit - got);
                memcpy(out + got, buf, take);
                got += take;
                if ((size_t)n > take) truncated = true;
            } else {
                truncated = true;
            }
        } else if (n == 0) {
            eof_seen = true;
            break;
        } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            break;
        }
    }
    close(pipefd[0]);

    int status = 0;
    if (!eof_seen) {
        kill(pid, SIGKILL);
        waitpid(pid, &status, 0);
        return false;
    }
    if (waitpid(pid, &status, 0) < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        return false;
    }
    if (truncated && got > 0) {
        size_t back = 0;
        while (got > 0 && back < 4 && ((unsigned char)out[got - 1] & 0xC0) == 0x80) {
            got--;
            back++;
        }
        if (got > 0 && ((unsigned char)out[got - 1] & 0xC0) == 0xC0) {
            unsigned char lead = (unsigned char)out[got - 1];
            size_t expected = (lead >= 0xF0) ? 4 : (lead >= 0xE0) ? 3 : 2;
            if (back + 1 < expected) got--;
        }
    }
    while (got > 0 && isspace((unsigned char)out[got - 1])) got--;
    if (got == 0) return false;
    out[got] = '\0';
    if (truncated && got + 15 < out_cap) {
        memcpy(out + got, "\n...(truncated)", 16);
    }
    return true;
}

static void append_locate_hint(char *reason, size_t cap, const char *path, const char *bname) {
    size_t len = strlen(reason);
    if (len >= cap - 1) return;
    if (is_code_ext(path)) {
        snprintf(reason + len, cap - len,
                 " Next: run ast-grep outline %s (or rg -n \"<pattern>\" %s) "
                 "to locate target lines, then read_file with StartLine/EndLine (<=200 lines).",
                 bname, bname);
        char outline[OUTLINE_MAX_BYTES + 32];
        if (run_ast_grep_outline(path, outline, sizeof(outline))) {
            len = strlen(reason);
            if (len < cap - 16) {
                snprintf(reason + len, cap - len, "\nOutline:\n%s", outline);
            }
        }
    } else {
        snprintf(reason + len, cap - len,
                 " Next: locate target lines with rg -n \"<pattern>\" %s, "
                 "then read_file with StartLine/EndLine (<=200 lines).",
                 bname);
    }
}

/* Minimal JSON navigation helpers (fail-open safe). */
static const char *skip_ws(const char *p) {
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
    return p;
}

static const char *parse_json_string(const char *p, char *out, size_t out_cap) {
    if (*p != '"') return NULL;
    p++;
    size_t len = 0;
    while (*p && *p != '"') {
        if (*p == '\\') {
            p++;
            if (!*p) return NULL;
            char ch = *p;
            if (ch == 'n') ch = '\n';
            else if (ch == 'r') ch = '\r';
            else if (ch == 't') ch = '\t';
            else if (ch == 'b') ch = '\b';
            else if (ch == 'f') ch = '\f';
            else if (ch == 'u') {
                if (isxdigit((unsigned char)p[1]) && isxdigit((unsigned char)p[2]) &&
                    isxdigit((unsigned char)p[3]) && isxdigit((unsigned char)p[4])) {
                    char hex[5] = {p[1], p[2], p[3], p[4], '\0'};
                    unsigned long cp = strtoul(hex, NULL, 16);
                    p += 4;
                    if (cp < 0x80) ch = (char)cp;
                    else ch = '?';
                }
            }
            if (out && len + 1 < out_cap) out[len++] = ch;
            p++;
        } else {
            if (out && len + 1 < out_cap) out[len++] = *p;
            p++;
        }
    }
    if (*p != '"') return NULL;
    if (out && out_cap > 0) out[len] = '\0';
    return p + 1;
}

static const char *skip_json_value(const char *p) {
    p = skip_ws(p);
    if (!*p) return NULL;
    if (*p == '"') return parse_json_string(p, NULL, 0);
    if (*p == '{' || *p == '[') {
        char open = *p, close = (open == '{') ? '}' : ']';
        int depth = 1;
        p++;
        while (*p && depth > 0) {
            if (*p == '"') {
                p = parse_json_string(p, NULL, 0);
                if (!p) return NULL;
            } else {
                if (*p == open) depth++;
                else if (*p == close) depth--;
                p++;
            }
        }
        return depth == 0 ? p : NULL;
    }
    while (*p && *p != ',' && *p != '}' && *p != ']' &&
           *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r') {
        p++;
    }
    return p;
}

static const char *find_obj_key(const char *obj, const char *target) {
    const char *p = skip_ws(obj);
    if (*p != '{') return NULL;
    p = skip_ws(p + 1);
    if (*p == '}') return NULL;
    char key[128];
    while (*p) {
        p = skip_ws(p);
        if (*p != '"') return NULL;
        p = parse_json_string(p, key, sizeof(key));
        if (!p) return NULL;
        p = skip_ws(p);
        if (*p != ':') return NULL;
        p = skip_ws(p + 1);
        if (strcmp(key, target) == 0) return p;
        p = skip_json_value(p);
        if (!p) return NULL;
        p = skip_ws(p);
        if (*p == ',') {
            p++;
            continue;
        }
        if (*p == '}') return NULL;
        return NULL;
    }
    return NULL;
}

static bool parse_opt_int(const char *val, long *out) {
    if (!val) return false;
    val = skip_ws(val);
    if (strncmp(val, "null", 4) == 0 || strncmp(val, "true", 4) == 0 ||
        strncmp(val, "false", 5) == 0) {
        return false;
    }
    char buf[64];
    if (*val == '"') {
        if (!parse_json_string(val, buf, sizeof(buf))) return false;
        const char *s = skip_ws(buf);
        char *end = NULL;
        long n = strtol(s, &end, 10);
        if (end == s) return false;
        while (*end == ' ' || *end == '\t') end++;
        if (*end != '\0') return false;
        *out = n;
        return true;
    }
    char *end = NULL;
    long n = strtol(val, &end, 10);
    if (end == val) return false;
    if (*end == '.' || *end == 'e' || *end == 'E') return false;
    *out = n;
    return true;
}

static long count_lines_up_to(const char *path, long limit, bool *io_err) {
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        *io_err = true;
        return 0;
    }
    unsigned char buf[16384];
    long lines = 0;
    size_t nread = 0;
    int last_byte = -1;
    while ((nread = fread(buf, 1, sizeof(buf), fp)) > 0) {
        last_byte = buf[nread - 1];
        for (size_t i = 0; i < nread; i++) {
            if (buf[i] == '\n') {
                lines++;
                if (lines > limit) {
                    fclose(fp);
                    return lines;
                }
            }
        }
    }
    if (ferror(fp)) {
        *io_err = true;
        fclose(fp);
        return 0;
    }
    if (last_byte != -1 && last_byte != '\n') {
        lines++;
    }
    fclose(fp);
    return lines;
}

static long range_bytes_up_to(const char *path, long start_line, long end_line,
                              long max_bytes, bool *io_err) {
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        *io_err = true;
        return 0;
    }
    unsigned char buf[16384];
    long cur_line = 1;
    long total = 0;
    size_t nread = 0;
    while ((nread = fread(buf, 1, sizeof(buf), fp)) > 0) {
        for (size_t i = 0; i < nread; i++) {
            if (cur_line >= start_line && cur_line <= end_line) {
                total++;
                if (total > max_bytes) {
                    fclose(fp);
                    return total;
                }
            }
            if (buf[i] == '\n') {
                cur_line++;
                if (cur_line > end_line) {
                    fclose(fp);
                    return total;
                }
            }
        }
    }
    if (ferror(fp)) {
        *io_err = true;
        fclose(fp);
        return 0;
    }
    fclose(fp);
    return total;
}

static void extract_session_key(const char *raw, char *out, size_t out_cap) {
    static const char *const KEYS[] = {
        "conversationId", "sessionId", "conversation_id", "session_id", NULL
    };
    char buf[128] = {0};
    for (int i = 0; KEYS[i]; i++) {
        const char *v = find_obj_key(raw, KEYS[i]);
        if (v && parse_json_string(v, buf, sizeof(buf)) && *buf) {
            sanitize_session_key(buf, out, out_cap);
            return;
        }
    }
    const char *env_v = getenv("AGY_CONTEXT_GUARD_SESSION_ID");
    if (!env_v || !*env_v) env_v = getenv("ANTIGRAVITY_CONVERSATION_ID");
    if (!env_v || !*env_v) env_v = getenv("AGY_SESSION_ID");
    sanitize_session_key(env_v, out, out_cap);
}

static char *read_all_stdin(void) {
    size_t cap = 4096, len = 0;
    char *buf = malloc(cap);
    if (!buf) return NULL;
    for (;;) {
        if (len + 4096 > cap) {
            if (cap >= MAX_STDIN_BYTES) {
                free(buf);
                return NULL;
            }
            cap *= 2;
            char *nb = realloc(buf, cap);
            if (!nb) {
                free(buf);
                return NULL;
            }
            buf = nb;
        }
        size_t n = fread(buf + len, 1, cap - len - 1, stdin);
        len += n;
        if (n == 0) break;
    }
    buf[len] = '\0';
    return buf;
}

int main(void) {
    if (is_paused()) {
        print_allow();
        return 0;
    }

    char *raw = read_all_stdin();
    if (!raw || !*raw) {
        free(raw);
        print_allow();
        return 0;
    }

    const char *tc = find_obj_key(raw, "toolCall");
    if (!tc) {
        free(raw);
        print_allow();
        return 0;
    }

    const char *name_val = find_obj_key(tc, "name");
    char tool_name[64] = {0};
    if (!name_val || !parse_json_string(name_val, tool_name, sizeof(tool_name)) ||
        strcmp(tool_name, "read_file") != 0) {
        free(raw);
        print_allow();
        return 0;
    }

    const char *args = find_obj_key(tc, "args");
    if (!args) {
        free(raw);
        print_allow();
        return 0;
    }

    const char *path_val = find_obj_key(args, "Path");
    char path[4096] = {0};
    if (!path_val || !parse_json_string(path_val, path, sizeof(path)) || !*path) {
        free(raw);
        print_allow();
        return 0;
    }

    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
        free(raw);
        print_allow();
        return 0;
    }

    if (is_image_ext(path)) {
        long img_kb = env_nonneg_long("AGY_CONTEXT_GUARD_IMAGE_KB", DEFAULT_IMAGE_KB);
        if (img_kb > 0) {
            static const char *const TKEYS[] = {"transcriptPath", "transcript_path", NULL};
            char tpath[4096] = {0};
            for (int i = 0; TKEYS[i]; i++) {
                const char *tv = find_obj_key(raw, TKEYS[i]);
                if (tv && parse_json_string(tv, tpath, sizeof(tpath)) && *tpath) break;
                tpath[0] = '\0';
            }
            if (*tpath) {
                struct stat tst;
                if (stat(tpath, &tst) == 0 && (long long)tst.st_size >= (long long)img_kb * 1024LL) {
                    char ireason[1024];
                    const char *ibname = base_name(path);
                    snprintf(ireason, sizeof(ireason),
                             "context-guard: reading image %s in a long session (transcript %lldKB >= %ldKB) "
                             "risks prompt-cache invalidation and TTFT spikes. "
                             "Next: delegate image inspection to a read-only subagent and return text findings.",
                             ibname, (long long)(tst.st_size / 1024), img_kb);
                    deny_with_event(ibname, 0, 0, ireason);
                    free(raw);
                    return 0;
                }
            }
        }
    }

    if (is_binary_ext(path)) {
        free(raw);
        print_allow();
        return 0;
    }

    long max_lines = env_positive_long("AGY_CONTEXT_GUARD_MAX_LINES", DEFAULT_MAX_LINES);
    long max_bytes = env_positive_long("AGY_CONTEXT_GUARD_MAX_BYTES", DEFAULT_MAX_BYTES);
    long dedup_sec = env_nonneg_long("AGY_CONTEXT_GUARD_DEDUP_SEC", DEFAULT_DEDUP_SEC);
    long clamp_lines = (max_lines < DEFAULT_CLAMP_LINES) ? max_lines : DEFAULT_CLAMP_LINES;
    bool clamp_mode = is_clamp_mode();

    long start = 0, end = 0, byte_offset = 0;
    bool has_start = parse_opt_int(find_obj_key(args, "StartLine"), &start);
    bool has_end = parse_opt_int(find_obj_key(args, "EndLine"), &end);
    bool has_bo = parse_opt_int(find_obj_key(args, "ByteOffset"), &byte_offset);
    bool has_byte_offset = has_bo && byte_offset > 0;
    if (!has_start && has_end) {
        start = 1;
        has_start = true;
    }

    char session[128];
    extract_session_key(raw, session, sizeof(session));
    if (has_byte_offset) {
        char suffix[32];
        snprintf(suffix, sizeof(suffix), "#bo=%ld", byte_offset);
        size_t slen = strlen(suffix);
        size_t max_base = (sizeof(session) - 1 > slen) ? (sizeof(session) - 1 - slen) : 0;
        size_t base_len = strlen(session);
        if (base_len > max_base) base_len = max_base;
        memcpy(session + base_len, suffix, slen + 1);
    }

    char reason[3072];
    const char *bname = base_name(path);

    if (has_start && has_end) {
        if (start < 1 || end < start) {
            snprintf(reason, sizeof(reason),
                     "context-guard: invalid line range (%ld-%ld) for %s. "
                     "Next: provide 1-based StartLine <= EndLine (<=200 lines per slice).",
                     start, end, bname);
            deny_with_event(bname, start, end, reason);
            free(raw);
            return 0;
        }
        long span = end - start + 1;
        bool was_clamped = false;
        long eff_end = end;
        if (span > max_lines) {
            if (!clamp_mode) {
                snprintf(reason, sizeof(reason),
                         "context-guard: requested %ld lines (%ld-%ld) of %s (%lld bytes), exceeding %ld-line cap.",
                         span, start, end, bname, (long long)st.st_size, max_lines);
                append_locate_hint(reason, sizeof(reason), path, bname);
                deny_with_event(bname, start, end, reason);
                free(raw);
                return 0;
            }
            eff_end = start + clamp_lines - 1;
            was_clamped = true;
        }
        if (!has_byte_offset && (long long)st.st_size > (long long)max_bytes) {
            bool bio_err = false;
            long slice_bytes = range_bytes_up_to(path, start, eff_end, max_bytes, &bio_err);
            if (!bio_err && slice_bytes > max_bytes) {
                snprintf(reason, sizeof(reason),
                         "context-guard: lines %ld-%ld of %s exceed %ld-byte cap (%ld+ bytes, file %lld bytes). "
                         "Next: read a narrower slice or inspect with rg / ByteOffset.",
                         start, eff_end, bname, max_bytes, slice_bytes, (long long)st.st_size);
                deny_with_event(bname, start, eff_end, reason);
                free(raw);
                return 0;
            }
        }
        if (check_and_record_dedup(session, path, bname, start, eff_end,
                                   (long long)st.st_mtime, (long long)st.st_size,
                                   dedup_sec, reason, sizeof(reason))) {
            print_deny(reason);
            free(raw);
            return 0;
        }
        if (was_clamped) {
            print_allow_overwrite_range(bname, start, eff_end, end);
        } else {
            print_allow();
        }
        free(raw);
        return 0;
    }

    if (has_start && start < 1) {
        snprintf(reason, sizeof(reason),
                 "context-guard: invalid StartLine (%ld) for %s. Next: use 1-based line numbers.",
                 start, bname);
        deny_with_event(bname, start, 0, reason);
        free(raw);
        return 0;
    }

    long effective_start = (has_start && start > 1) ? start : 1;

    if (!has_byte_offset && effective_start == 1 && (long long)st.st_size > (long long)max_bytes) {
        if (!clamp_mode) {
            snprintf(reason, sizeof(reason),
                     "context-guard: %s is %lld bytes (>%ld-byte cap for unbounded read).",
                     bname, (long long)st.st_size, max_bytes);
            append_locate_hint(reason, sizeof(reason), path, bname);
            deny_with_event(bname, 1, 0, reason);
            free(raw);
            return 0;
        }
        long clamped_end = clamp_lines;
        bool bio_err = false;
        long slice_bytes = range_bytes_up_to(path, 1, clamped_end, max_bytes, &bio_err);
        if (!bio_err && slice_bytes > max_bytes) {
            snprintf(reason, sizeof(reason),
                     "context-guard: lines 1-%ld of %s exceed %ld-byte cap (%ld+ bytes, file %lld bytes). "
                     "Next: read a narrower slice or inspect with rg / ByteOffset.",
                     clamped_end, bname, max_bytes, slice_bytes, (long long)st.st_size);
            deny_with_event(bname, 1, clamped_end, reason);
            free(raw);
            return 0;
        }
        if (check_and_record_dedup(session, path, bname, 1, clamped_end,
                                   (long long)st.st_mtime, (long long)st.st_size,
                                   dedup_sec, reason, sizeof(reason))) {
            print_deny(reason);
            free(raw);
            return 0;
        }
        print_allow_overwrite_range(bname, 1, clamped_end, 0);
        free(raw);
        return 0;
    }

    long need_limit = effective_start - 1 + max_lines;
    bool io_err = false;
    long lines = count_lines_up_to(path, need_limit, &io_err);
    if (io_err) {
        free(raw);
        print_allow();
        return 0;
    }

    long remaining = lines - (effective_start - 1);
    if (remaining > max_lines) {
        if (!clamp_mode) {
            snprintf(reason, sizeof(reason),
                     "context-guard: %s has >%ld lines (%lld bytes, >%ld lines from line %ld).",
                     bname, need_limit, (long long)st.st_size, max_lines, effective_start);
            append_locate_hint(reason, sizeof(reason), path, bname);
            deny_with_event(bname, effective_start, 0, reason);
            free(raw);
            return 0;
        }
        long clamped_end = effective_start + clamp_lines - 1;
        if (!has_byte_offset && (long long)st.st_size > (long long)max_bytes) {
            bool bio_err = false;
            long slice_bytes = range_bytes_up_to(path, effective_start, clamped_end, max_bytes, &bio_err);
            if (!bio_err && slice_bytes > max_bytes) {
                snprintf(reason, sizeof(reason),
                         "context-guard: lines %ld-%ld of %s exceed %ld-byte cap (%ld+ bytes, file %lld bytes). "
                         "Next: read a narrower slice or inspect with rg / ByteOffset.",
                         effective_start, clamped_end, bname, max_bytes, slice_bytes, (long long)st.st_size);
                deny_with_event(bname, effective_start, clamped_end, reason);
                free(raw);
                return 0;
            }
        }
        if (check_and_record_dedup(session, path, bname, effective_start, clamped_end,
                                   (long long)st.st_mtime, (long long)st.st_size,
                                   dedup_sec, reason, sizeof(reason))) {
            print_deny(reason);
            free(raw);
            return 0;
        }
        print_allow_overwrite_range(bname, effective_start, clamped_end, lines);
        free(raw);
        return 0;
    }

    long effective_end = (lines > effective_start) ? lines : effective_start;
    if (!has_byte_offset && effective_start > 1 && (long long)st.st_size > (long long)max_bytes) {
        bool bio_err = false;
        long slice_bytes = range_bytes_up_to(path, effective_start, effective_end, max_bytes, &bio_err);
        if (!bio_err && slice_bytes > max_bytes) {
            snprintf(reason, sizeof(reason),
                     "context-guard: lines %ld-%ld of %s exceed %ld-byte cap (%ld+ bytes, file %lld bytes). "
                     "Next: read a narrower slice or inspect with rg / ByteOffset.",
                     effective_start, effective_end, bname, max_bytes, slice_bytes, (long long)st.st_size);
            deny_with_event(bname, effective_start, effective_end, reason);
            free(raw);
            return 0;
        }
    }

    if (check_and_record_dedup(session, path, bname, effective_start, effective_end,
                               (long long)st.st_mtime, (long long)st.st_size,
                               dedup_sec, reason, sizeof(reason))) {
        print_deny(reason);
        free(raw);
        return 0;
    }

    free(raw);
    print_allow();
    return 0;
}
