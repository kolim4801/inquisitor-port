/* SPDX-License-Identifier: GPL-3.0-or-later */

#ifndef GOGSETUP_CORE_H
#define GOGSETUP_CORE_H

#include <stdbool.h>
#include <stddef.h>

#define GOG_MAX_PATH 1024
#define GOG_MAX_DETECTED 16
#define GOG_MAX_OPTS 16
#define GOG_MAX_CHOICES 10

typedef struct {
    char key[32];
    char value[128];
} GogOptValue;

typedef struct {
    char data_dir[GOG_MAX_PATH];
    char secondary_dir[GOG_MAX_PATH];
    bool copy_data;
    GogOptValue opts[GOG_MAX_OPTS];
    size_t opt_count;
} GogLauncherConfig;

typedef struct {
    char paths[GOG_MAX_DETECTED][GOG_MAX_PATH];
    size_t count;
    char secondary_paths[GOG_MAX_DETECTED][GOG_MAX_PATH];
    size_t secondary_count;
    char gog_exes[GOG_MAX_DETECTED][GOG_MAX_PATH];
    size_t gog_exe_count;
} GogDetected;

struct GogPortSpec;

typedef bool (*GogResolveDirFn)(const char *cand, char *out_dir, size_t out_cap);
typedef enum { GOG_OPT_BOOL = 0, GOG_OPT_CHOICE = 1 } GogOptKind;

typedef struct {
    const char *key;
    const char *label;
    GogOptKind kind;
    const char *default_val;
    const char *choice_labels[GOG_MAX_CHOICES];
    const char *choice_vals[GOG_MAX_CHOICES];
    size_t choice_count;
} GogOptionSpec;

typedef bool (*GogWriteConfigFn)(const char *prefix, const char *data_dir,
                                const char *secondary_dir,
                                const GogLauncherConfig *cfg, char *err, size_t err_cap);
typedef size_t (*GogBuildLaunchArgvFn)(const char *prefix, const char *engine_exe,
                                     const char *data_dir, const char *secondary_dir,
                                     const GogLauncherConfig *cfg, char *argv_buf,
                                     size_t argv_buf_cap, const char **argv_out,
                                     size_t argv_max);
typedef void (*GogProgressFn)(int pct, const char *msg, void *ud);

typedef struct GogPortSpec {
    const char *port_id;
    const char *display_name;
    const char *version;
    const char *engine_exe_name;
    const char *setup_exe_name;
    const char *website_url;
    const char *repo_url;
    const char *disclaimer;
    const char *credits_fallback;
    const char *default_win_dir;
    const char *default_unix_dir;
    const char *source_label;
    const char *source_hint;
    const char *const *gog_ids;
    const char *const *folder_hints;
    const char *const *gog_exe_prefixes;
    bool has_secondary_source;
    const char *secondary_label;
    bool secondary_optional;
    const char *const *secondary_folder_hints;
    const GogOptionSpec *options;
    size_t option_count;
    GogResolveDirFn resolve_data_dir;
    GogResolveDirFn resolve_secondary_dir;
    GogWriteConfigFn write_native_config;
    GogBuildLaunchArgvFn build_launch_argv;
} GogPortSpec;

int gog_strcasecmp(const char *a, const char *b);
int gog_strncasecmp(const char *a, const char *b, size_t n);
char *gog_strcasestr(const char *haystack, const char *needle);

/* Paths are UTF-8. Bounded outputs fail rather than truncating. */
bool gog_path_join(char *out, size_t cap, const char *base, const char *child);
bool gog_parent_dir(char *out, size_t cap, const char *path);
const char *gog_basename(const char *path);
bool gog_canonical_dir(const char *path, char *out, size_t cap);
bool gog_is_dir(const char *path);
bool gog_is_file(const char *path);
bool gog_is_symlink(const char *path);
bool gog_dir_writable(const char *path);
bool gog_mkdir_p(const char *path);
bool gog_write_file_atomic(const char *path, const void *data, size_t len);
bool gog_copy_file_atomic(const char *src, const char *dst);
bool gog_chmod_exec(const char *path);
bool gog_copy_tree(const char *src, const char *dst, GogProgressFn prog, void *ud);
bool gog_remove_tree(const char *path);
bool gog_home_dir(char *out, size_t cap);
bool gog_exe_dir(char *out, size_t cap);
/* Relative defaults are based on the user's home directory. */
bool gog_default_prefix(const GogPortSpec *spec, char *out, size_t cap);
bool gog_ci_find(const char *dir, const char *relative, char *out, size_t cap);
/* Caller owns the result. max_bytes excludes its terminating NUL. */
char *gog_read_file_text(const char *path, size_t max_bytes, size_t *out_len);

const char *gog_cfg_get(const GogLauncherConfig *cfg, const char *key);
bool gog_cfg_set(GogLauncherConfig *cfg, const char *key, const char *value);
bool gog_cfg_get_bool(const GogLauncherConfig *cfg, const char *key, bool fallback);
void gog_cfg_defaults(const GogPortSpec *spec, GogLauncherConfig *cfg);
bool gog_save_launcher_config(const char *prefix, const GogLauncherConfig *cfg);
bool gog_load_launcher_config(const char *prefix, GogLauncherConfig *cfg);

/* String lists in GogPortSpec are NULL-terminated. */
void gog_auto_detect(const GogPortSpec *spec, GogDetected *out);
bool gog_extract_gog_exe(const GogPortSpec *spec, const char *exe_path,
                         const char *prefix, bool is_secondary,
                         char *out_data_dir, size_t out_cap, GogProgressFn prog,
                         void *ud, char *err, size_t err_cap);
bool gog_write_shortcuts(const GogPortSpec *spec, const char *prefix, char *err, size_t err_cap);
/* argv includes argv[0] and ends with NULL. NULL workdir inherits the current directory. */
bool gog_launch_process(const char *exe, const char *const *argv, const char *workdir,
                        bool no_window, char *err, size_t err_cap);

#endif /* GOGSETUP_CORE_H */
