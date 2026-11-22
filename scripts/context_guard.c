/*
 * agy-tune PreToolUse context-guard hook for read_file (native C99).
 *
 * Blocks unbounded, oversized (>MAX_LINES), invalid-range (start > end),
 * or huge/minified (>MAX_BYTES) text reads so <work_efficiently> cannot
 * trigger context bloat. Fails open on parse/IO errors or binary/media files.
 */

#include <ctype.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define DEFAULT_MAX_LINES 250
#define DEFAULT_MAX_BYTES 32768
#define MAX_STDIN_BYTES   (2 * 1024 * 1024)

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

static void print_allow(void) {
    fputs("{\"decision\":\"allow\"}\n", stdout);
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

static const char *base_name(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

static bool is_binary_ext(const char *path) {
    const char *name = base_name(path);
    const char *dot = strrchr(name, '.');
    if (!dot) return false;
    char ext[16];
    size_t n = strlen(dot);
    if (n >= sizeof(ext)) return false;
    for (size_t i = 0; i <= n; i++) {
        ext[i] = (char)tolower((unsigned char)dot[i]);
    }
    for (int i = 0; BINARY_EXTS[i]; i++) {
        if (strcmp(ext, BINARY_EXTS[i]) == 0) return true;
    }
    return false;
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

    if (is_binary_ext(path)) {
        free(raw);
        print_allow();
        return 0;
    }

    long max_lines = env_positive_long("AGY_CONTEXT_GUARD_MAX_LINES", DEFAULT_MAX_LINES);
    long max_bytes = env_positive_long("AGY_CONTEXT_GUARD_MAX_BYTES", DEFAULT_MAX_BYTES);

    long start = 0, end = 0;
    bool has_start = parse_opt_int(find_obj_key(args, "StartLine"), &start);
    bool has_end = parse_opt_int(find_obj_key(args, "EndLine"), &end);

    char reason[512];
    const char *bname = base_name(path);

    if (has_start && has_end) {
        if (start < 1 || end < start) {
            snprintf(reason, sizeof(reason),
                     "context-guard: invalid line range (%ld-%ld) for %s. "
                     "Provide 1-based StartLine <= EndLine (<=200 lines per slice).",
                     start, end, bname);
            print_deny(reason);
            free(raw);
            return 0;
        }
        long span = end - start + 1;
        if (span > max_lines) {
            snprintf(reason, sizeof(reason),
                     "context-guard: requested %ld lines (%ld-%ld) of %s, exceeding %ld-line cap. "
                     "Use rg -n first, then read <=200 lines per slice.",
                     span, start, end, bname, max_lines);
            print_deny(reason);
            free(raw);
            return 0;
        }
        free(raw);
        print_allow();
        return 0;
    }

    if (has_start && start < 1) {
        snprintf(reason, sizeof(reason),
                 "context-guard: invalid StartLine (%ld) for %s. Use 1-based line numbers.",
                 start, bname);
        print_deny(reason);
        free(raw);
        return 0;
    }

    long effective_start = (has_start && start > 1) ? start : 1;

    if (effective_start == 1 && (long long)st.st_size > (long long)max_bytes) {
        snprintf(reason, sizeof(reason),
                 "context-guard: %s is %lld bytes (>%ld-byte cap for unbounded read). "
                 "Use rg -n first, then read_file with StartLine/EndLine (<=200 lines).",
                 bname, (long long)st.st_size, max_bytes);
        print_deny(reason);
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
        snprintf(reason, sizeof(reason),
                 "context-guard: %s has >%ld lines (>%ld lines from line %ld). "
                 "Do not read whole large files; run rg -n first, "
                 "then call read_file with StartLine/EndLine (<=200 lines).",
                 bname, need_limit, max_lines, effective_start);
        print_deny(reason);
        free(raw);
        return 0;
    }

    free(raw);
    print_allow();
    return 0;
}
