/* agy-tune v1.6.0 shared internal header — unified native C99 engine */
#ifndef AGY_TUNE_H
#define AGY_TUNE_H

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

#define AGY_TUNE_VERSION "1.6.0"

/* Tiered read_file budgets (first-principles: avoid splitting targeted reads into extra ~6-8s TTFT turns) */
#define DEF_UNBOUNDED_MAX_LINES 300
#define DEF_UNBOUNDED_MAX_BYTES 12288 /* 12 KiB */
#define DEF_RANGED_MAX_LINES 400
#define DEF_RANGED_MAX_BYTES 18432    /* 18 KiB, safely under Antigravity's 46 KB local read_file cap */
#define DEF_CLAMP_LINES 200
#define DEF_DEDUP_SEC -1
#define DEF_IMG_CTX_TOKENS 120000

#define EVENT_ROTATE_BYTES 262144
#define MAX_CACHE_ENTRIES 128
#define MAX_RESTORE_ENTRIES 64
#define SNAP_MAX_BYTES 1024
#define AUDIT_CACHE_MAGIC 0x41475934u
#define DEDUP_BIN_MAGIC 0x41474433u
#define RESTORE_BIN_MAGIC 0x41475231u

extern const char *const BIN_EXTS[];
extern const char *const IMG_EXTS[];
extern const char *const SKIP_DIRS[];

/* Unified AGY_TUNE_* env helpers with backward-compatible legacy aliases */
const char *env_str2(const char *primary, const char *legacy);
long env_long2(const char *primary, const char *legacy, long def, long minv);
bool env_truthy(const char *k);
bool env_truthy2(const char *primary, const char *legacy);
bool env_feature_disabled(const char *primary_toggle, const char *legacy_disable);
int deprecated_envs_used(char *out, size_t cap);

/* Path, string, UTF-8 & file helpers */
bool has_ext(const char *p, const char *const *exts);
bool in_list(const char *s, const char *const *lst);
bool is_wch(char c);
const char *ci_find(const char *hay, const char *ndl);
const char *base_name(const char *p);
void join_path(char *o, size_t c, const char *a, const char *b);
void get_gemini_home(char *out, size_t cap);
const char *detect_surface_from_path(const char *path);
const char *get_app_data_dir(const char *gh);
const char *resolve_surface_dir(const char *gh, const char *hint_path);
void get_state_dir(char *out, size_t cap, bool create);
bool auto_compact_enabled(const char *sd);
bool agy_fast_is_enabled(const char *gh);
void utf8_safe_trunc(char *s, size_t max_bytes);
void fprint_jstr(FILE *fp, const char *s, size_t maxc);
void append_fmt(char *buf, size_t cap, size_t *pos, const char *fmt, ...);
const char *path_tail(const char *p, size_t keep, char *out, size_t cap);
char *read_stdin_all(char *sbuf, size_t scap, size_t *out_len);
char *read_file_all(const char *path, size_t max_b, size_t *olen);
uint64_t hash64(const char *s);
int est_tokens_str(const char *s);

/* Minimal JSON scanner */
const char *skip_ws(const char *p);
const char *parse_jstr(const char *p, char *out, size_t cap);
const char *skip_jval(const char *p);
const char *jobj_get(const char *obj, const char *key);
bool jval_str(const char *v, char *o, size_t c);
bool jval_long(const char *v, long *o);
bool jval_bool(const char *v, bool *o);
bool fast_long(const char *ln, const char *needle, long *out);
bool fast_str(const char *ln, const char *needle, char *out, size_t cap);

/* Cross-module runtime helpers */
void append_event_saved(const char *act, const char *bn, long s, long e, const char *rsn, long saved_bytes, long saved_lines);
void append_event(const char *act, const char *bn, long s, long e, const char *rsn);
void clear_dedup_cache_for_session(const char *sess);
void scan_file_lb(const char *path, long stop_l, long stop_b, long cl_span, long *ol, long *ob, long *ocl_b);
bool read_git_dir(const char *cwd, char *gd_out, size_t cap);
bool read_git_branch(const char *cwd, char *out, size_t cap);

/* Subcommand entrypoints */
int cmd_guard(void);
int cmd_shell_guard(void);
int cmd_session_start(void);
int cmd_stop_compact(const char *argv0);
int cmd_post_compact(void);
int cmd_pause_resume(bool pause_flag, bool as_json);
int cmd_status(int tail, bool as_json, bool as_agent);
int cmd_audit(int argc, char **argv);
int cmd_ledger(int argc, char **argv);
int cmd_doctor(int argc, char **argv, const char *argv0);
int cmd_check(int argc, char **argv, const char *argv0);

#endif /* AGY_TUNE_H */
