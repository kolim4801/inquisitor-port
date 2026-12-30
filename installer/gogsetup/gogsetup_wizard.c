/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "gogsetup_wizard.h"
#include "gogsetup_ui.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#ifdef GOGSETUP_SDL3
typedef SDL_Mutex GogMutex;
#define EV_QUIT SDL_EVENT_QUIT
#define EV_MOUSE SDL_EVENT_MOUSE_BUTTON_DOWN
#define EV_KEY SDL_EVENT_KEY_DOWN
#define EV_TEXT SDL_EVENT_TEXT_INPUT
#define EV_DROP SDL_EVENT_DROP_FILE
#define KEY(e) ((e).key.key)
#define CTRL_MOD SDL_KMOD_CTRL
#define KEY_V SDLK_V
#else
typedef SDL_mutex GogMutex;
#define EV_QUIT SDL_QUIT
#define EV_MOUSE SDL_MOUSEBUTTONDOWN
#define EV_KEY SDL_KEYDOWN
#define EV_TEXT SDL_TEXTINPUT
#define EV_DROP SDL_DROPFILE
#define KEY(e) ((e).key.keysym.sym)
#define CTRL_MOD KMOD_CTRL
#define KEY_V SDLK_v
#endif

typedef struct {
    const GogPortSpec *spec;
    GogLauncherConfig cfg;
    GogDetected det;
    char prefix[GOG_MAX_PATH], exe_dir[GOG_MAX_PATH], pkg_root[GOG_MAX_PATH], error[512];
    char log[10][160];
    int progress, log_count, step, field, page;
    size_t detected;
    bool shortcuts, settings, notice, done, success, launch_after;
    GogMutex *mutex;
    SDL_Thread *thread;
    GogFileBrowser browser;
    GogCreditsModal credits;
    char *credits_text;
    char **credits_lines;
    size_t credits_line_count;
} Wizard;

static bool copystr(char *dst, size_t cap, const char *src)
{
    size_t n = strlen(src);
    if (n >= cap) return false;
    memcpy(dst, src, n + 1);
    return true;
}
static bool is_exe(const char *s)
{
    size_t n = strlen(s);
    return n >= 4 && !gog_strcasecmp(s + n - 4, ".exe");
}
static bool step1_valid(const Wizard *w)
{
    char resolved[GOG_MAX_PATH];
    if (!w->prefix[0] ||
        !((w->spec->resolve_data_dir && w->spec->resolve_data_dir(w->cfg.data_dir, resolved, sizeof(resolved))) ||
          (is_exe(w->cfg.data_dir) && gog_is_file(w->cfg.data_dir)))) return false;
    if (w->spec->has_secondary_source && !w->spec->secondary_optional &&
        !((w->spec->resolve_secondary_dir && w->spec->resolve_secondary_dir(w->cfg.secondary_dir, resolved, sizeof(resolved))) ||
          (is_exe(w->cfg.secondary_dir) && gog_is_file(w->cfg.secondary_dir)))) return false;
    return true;
}
static void free_credits_lines(Wizard *w)
{
    for (size_t i = 0; i < w->credits_line_count; i++) free(w->credits_lines[i]);
    free(w->credits_lines);
    free(w->credits_text);
    w->credits_lines = NULL;
    w->credits_text = NULL;
    w->credits_line_count = 0;
}
static void open_credits(Wizard *w)
{
    char path[GOG_MAX_PATH];
    const char *fallback, *p;
    size_t capacity = 0;
    free_credits_lines(w);
    if (w->prefix[0] && gog_path_join(path, sizeof(path), w->prefix, "CREDITS.md"))
        w->credits_text = gog_read_file_text(path, 65536, NULL);
    if (!w->credits_text && gog_path_join(path, sizeof(path), w->pkg_root, "CREDITS.md"))
        w->credits_text = gog_read_file_text(path, 65536, NULL);
    fallback = w->spec->credits_fallback ? w->spec->credits_fallback :
               w->spec->disclaimer ? w->spec->disclaimer : "No credits available.";
    if (!w->credits_text) {
        size_t n = strlen(fallback) + 1;
        w->credits_text = malloc(n);
        if (w->credits_text) memcpy(w->credits_text, fallback, n);
    }
    p = w->credits_text;
    while (p) {
        const char *end = strchr(p, '\n');
        size_t n = end ? (size_t)(end - p) : strlen(p);
        size_t take = n;
        char *line;
        if (take > 82) {
            take = 82;
            while (take && p[take] != ' ' && p[take] != '\t') take--;
            if (!take) take = 82;
        }
        if (w->credits_line_count == capacity) {
            size_t next = capacity ? capacity * 2 : 16;
            char **lines = realloc(w->credits_lines, next * sizeof(*lines));
            if (!lines) break;
            w->credits_lines = lines;
            capacity = next;
        }
        line = malloc(take + 1);
        if (!line) break;
        memcpy(line, p, take);
        line[take] = '\0';
        w->credits_lines[w->credits_line_count++] = line;
        if (take < n) {
            p += take;
            while (*p == ' ' || *p == '\t') p++;
        } else p = end ? end + 1 : NULL;
    }
    gogui_credits_open(&w->credits, "Credits", (const char *const *)w->credits_lines, w->credits_line_count);
}
static bool find_executable(const char *dir, const char *name, char out[GOG_MAX_PATH])
{
    char extended[GOG_MAX_PATH];
    if (!gog_path_join(out, GOG_MAX_PATH, dir, name)) return false;
    if (gog_is_file(out)) return true;
    if (is_exe(name) || snprintf(extended, sizeof(extended), "%s.exe", name) >= (int)sizeof(extended)) return false;
    return gog_path_join(out, GOG_MAX_PATH, dir, extended) && gog_is_file(out);
}
static bool package_engine(const Wizard *w, const char *root)
{
    char bin[GOG_MAX_PATH], path[GOG_MAX_PATH];
    return gog_path_join(bin, sizeof(bin), root, "bin") && find_executable(bin, w->spec->engine_exe_name, path);
}
static bool resolve_pkg_root(const Wizard *w, char out[GOG_MAX_PATH])
{
    const char *env = getenv("GOGSETUP_PKG_DIR"), *root = w->exe_dir;
    char parent[GOG_MAX_PATH], resources[GOG_MAX_PATH];
    if (env && *env && gog_is_dir(env)) root = env;
    else if (gog_parent_dir(parent, sizeof(parent), w->exe_dir)) {
        if (gog_path_join(resources, sizeof(resources), parent, "Resources") && package_engine(w, resources)) root = resources;
        else if (!gog_strcasecmp(gog_basename(w->exe_dir), "bin") && package_engine(w, parent)) root = parent;
    }
    return gog_canonical_dir(root, out, GOG_MAX_PATH);
}
static bool is_temp_or_readonly_pkg(const char *pkg_root)
{
    const char *env = getenv("GOGSETUP_PKG_DIR");
    if (env && *env) return true;
#ifndef _WIN32
    if (!strncmp(pkg_root, "/Volumes/", 9) || !strncmp(pkg_root, "/tmp/", 5) || strstr(pkg_root, ".app/Contents")) return true;
#endif
    return !gog_dir_writable(pkg_root);
}
static bool copy_to_dir(const char *src, const char *dir, bool executable)
{
    char dst[GOG_MAX_PATH];
    return gog_path_join(dst, sizeof(dst), dir, gog_basename(src)) && gog_copy_file_atomic(src, dst) &&
           (!executable || gog_chmod_exec(dst));
}
#ifdef _WIN32
static bool stage_platform_files(const Wizard *w, const char *pkg_bin, const char *bin)
{
    char glob[GOG_MAX_PATH], name[GOG_MAX_PATH], src[GOG_MAX_PATH];
    wchar_t pattern[GOG_MAX_PATH * 2]; WIN32_FIND_DATAW data; HANDLE find; bool ok = true;
    (void)w;
    if (!gog_path_join(glob, sizeof(glob), pkg_bin, "*") ||
        !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, glob, -1, pattern, (int)(sizeof(pattern) / sizeof(pattern[0])))) return false;
    find = FindFirstFileW(pattern, &data);
    if (find == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND;
    do {
        size_t n;
        if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, data.cFileName, -1, name, (int)sizeof(name), NULL, NULL)) { ok = false; break; }
        n = strlen(name);
        if ((n >= 4 && !gog_strcasecmp(name + n - 4, ".dll")) || !gog_strcasecmp(name, "innoextract.exe")) {
            if (!gog_path_join(src, sizeof(src), pkg_bin, name) || !copy_to_dir(src, bin, false)) { ok = false; break; }
        }
    } while (FindNextFileW(find, &data));
    if (ok && GetLastError() != ERROR_NO_MORE_FILES) ok = false;
    FindClose(find); return ok;
}
#else
static bool stage_platform_files(const Wizard *w, const char *pkg_bin, const char *bin)
{
    char lib[GOG_MAX_PATH], dest[GOG_MAX_PATH], src[GOG_MAX_PATH], dst[GOG_MAX_PATH], target[GOG_MAX_PATH];
    DIR *dir; struct dirent *entry; bool ok = true;
    (void)pkg_bin; (void)bin;
    if (!gog_path_join(lib, sizeof(lib), w->pkg_root, "lib")) return false;
#ifdef __APPLE__
    if (!gog_is_dir(lib) && (!gog_path_join(lib, sizeof(lib), w->exe_dir, "../lib"))) return false;
#endif
    if (!gog_is_dir(lib)) return true;
    if (!gog_path_join(dest, sizeof(dest), w->prefix, "lib") || !gog_mkdir_p(dest)) return false;
    dir = opendir(lib); if (!dir) return false;
    for (;;) {
        struct stat st; ssize_t n;
        errno = 0; entry = readdir(dir);
        if (!entry) { if (errno) ok = false; break; }
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
        if (!gog_path_join(src, sizeof(src), lib, entry->d_name) || !gog_path_join(dst, sizeof(dst), dest, entry->d_name) || lstat(src, &st)) { ok = false; break; }
        if (S_ISLNK(st.st_mode)) {
            n = readlink(src, target, sizeof(target) - 1);
            if (n < 0 || (size_t)n >= sizeof(target) - 1) { ok = false; break; }
            target[n] = '\0';
            if (!*target || strchr(target, '/') || strstr(target, "..")) { ok = false; break; }
            if (unlink(dst) && errno != ENOENT) { ok = false; break; }
            if (symlink(target, dst)) { ok = false; break; }
        } else if (S_ISREG(st.st_mode) && (!gog_copy_file_atomic(src, dst) || !gog_chmod_exec(dst))) { ok = false; break; }
    }
    if (closedir(dir)) ok = false;
    return ok;
}
#endif
static bool engine_path(const Wizard *w, char *out, size_t cap)
{
    char bin[GOG_MAX_PATH], name[GOG_MAX_PATH];
    if (!gog_path_join(bin, sizeof(bin), w->prefix, "bin") ||
        !gog_path_join(out, cap, bin, w->spec->engine_exe_name)) return false;
    if (gog_is_file(out)) return true;
    if (!is_exe(w->spec->engine_exe_name) &&
        snprintf(name, sizeof(name), "%s.exe", w->spec->engine_exe_name) < (int)sizeof(name) &&
        gog_path_join(out, cap, bin, name) && gog_is_file(out)) return true;
    return false;
}
static bool resolve_sources(Wizard *w)
{
    char primary[GOG_MAX_PATH], secondary[GOG_MAX_PATH] = "";
    const GogPortSpec *s = w->spec;
    if (!s->resolve_data_dir || !s->resolve_data_dir(w->cfg.data_dir, primary, sizeof(primary))) return false;
    if (s->has_secondary_source && *w->cfg.secondary_dir &&
        (!s->resolve_secondary_dir || !s->resolve_secondary_dir(w->cfg.secondary_dir, secondary, sizeof(secondary)))) return false;
    if (s->has_secondary_source && !s->secondary_optional && !*secondary) return false;
    return copystr(w->cfg.data_dir, sizeof(w->cfg.data_dir), primary) &&
           copystr(w->cfg.secondary_dir, sizeof(w->cfg.secondary_dir), secondary);
}
static bool launch(Wizard *w)
{
    char exe[GOG_MAX_PATH], buf[8192];
    const char *argv[128];
    size_t n;
    if (!engine_path(w, exe, sizeof(exe)) || !resolve_sources(w) || !w->spec->build_launch_argv) {
        snprintf(w->error, sizeof(w->error), "Engine or game data is missing or invalid."); return false;
    }
    n = w->spec->build_launch_argv(w->prefix, exe, w->cfg.data_dir, w->cfg.secondary_dir,
                                   &w->cfg, buf, sizeof(buf), argv, 127);
    if (!n || n >= 128) { snprintf(w->error, sizeof(w->error), "Could not build launch arguments."); return false; }
    argv[n] = NULL;
    return gog_launch_process(exe, argv, w->prefix, true, w->error, sizeof(w->error));
}
static void progress(int pct, const char *msg, void *ud)
{
    Wizard *w = ud;
    if (w->mutex) SDL_LockMutex(w->mutex);
    w->progress = pct < 0 ? 0 : pct > 100 ? 100 : pct;
    if (msg && *msg) {
        if (w->log_count == 10) { memmove(w->log, w->log + 1, 9 * sizeof(w->log[0])); w->log_count--; }
        snprintf(w->log[w->log_count++], sizeof(w->log[0]), "%s", msg);
    }
    if (w->mutex) SDL_UnlockMutex(w->mutex);
    else if (msg) printf("%s\n", msg);
}
static bool prepare_source(Wizard *w, bool secondary)
{
    char *source = secondary ? w->cfg.secondary_dir : w->cfg.data_dir;
    char resolved[GOG_MAX_PATH], dest[GOG_MAX_PATH], original[GOG_MAX_PATH];
    GogResolveDirFn resolve = secondary ? w->spec->resolve_secondary_dir : w->spec->resolve_data_dir;
    if (!*source && secondary && w->spec->secondary_optional) return true;
    if (is_exe(source)) {
        if (!copystr(original, sizeof(original), source) ||
            !gog_extract_gog_exe(w->spec, original, w->prefix, secondary, resolved, sizeof(resolved), progress, w, w->error, sizeof(w->error))) return false;
    } else {
        if (!resolve || !resolve(source, resolved, sizeof(resolved))) {
            snprintf(w->error, sizeof(w->error), "Invalid %s game data folder.", secondary ? "secondary" : "primary"); return false;
        }
        if (w->cfg.copy_data) {
            char check[GOG_MAX_PATH];
            if (!gog_path_join(dest, sizeof(dest), w->prefix, secondary ? "gamedata_secondary" : "gamedata")) return false;
            if (strcmp(resolved, dest) && !gog_copy_tree(resolved, dest, progress, w)) {
                snprintf(w->error, sizeof(w->error), "Could not copy game data."); return false;
            }
            if (!resolve(dest, check, sizeof(check))) {
                snprintf(w->error, sizeof(w->error), "Copied game data is incomplete (symlinked archives are skipped). Uncheck Copy game data to use it in place."); return false;
            }
            if (!copystr(resolved, sizeof(resolved), dest)) return false;
        }
    }
    return copystr(source, GOG_MAX_PATH, resolved);
}
static bool install_pipeline(Wizard *w)
{
    char bin[GOG_MAX_PATH], pkg_bin[GOG_MAX_PATH], src[GOG_MAX_PATH], dst[GOG_MAX_PATH], a[GOG_MAX_PATH], b[GOG_MAX_PATH];
    static const char *const docs[] = { "README.md", "CREDITS.md", "LICENSE", "LICENSE-docs", "LEGAL.md", "THIRD_PARTY.md" };
    progress(5, "Preparing installation folder", w);
    if (!gog_mkdir_p(w->prefix) || !gog_path_join(bin, sizeof(bin), w->prefix, "bin") || !gog_mkdir_p(bin)) goto fail;
    if (!gog_path_join(pkg_bin, sizeof(pkg_bin), w->pkg_root, "bin")) goto fail;
    if (!gog_is_dir(pkg_bin) && !copystr(pkg_bin, sizeof(pkg_bin), w->pkg_root)) goto fail;
    if (!gog_canonical_dir(pkg_bin, a, sizeof(a)) || !gog_canonical_dir(bin, b, sizeof(b))) goto fail;
#ifdef _WIN32
    if (gog_strcasecmp(a, b)) {
#else
    if (strcmp(a, b)) {
#endif
        if (!find_executable(pkg_bin, w->spec->engine_exe_name, src) || !copy_to_dir(src, bin, true)) goto fail;
        if (!find_executable(pkg_bin, w->spec->setup_exe_name, src) && !find_executable(w->exe_dir, w->spec->setup_exe_name, src)) goto fail;
        if (!copy_to_dir(src, bin, true) || !stage_platform_files(w, pkg_bin, bin)) goto fail;
        if (!gog_path_join(src, sizeof(src), w->pkg_root, "manifests") || !gog_path_join(dst, sizeof(dst), w->prefix, "manifests")) goto fail;
        if (gog_is_dir(src) && !gog_copy_tree(src, dst, progress, w)) goto fail;
        for (size_t i = 0; i < sizeof(docs) / sizeof(docs[0]); i++) {
            if (!gog_path_join(src, sizeof(src), w->pkg_root, docs[i])) goto fail;
            if (gog_is_file(src) && !copy_to_dir(src, w->prefix, false)) goto fail;
        }
    } else if (!engine_path(w, dst, sizeof(dst))) goto fail;
    progress(20, "Preparing game files", w);
    if (!prepare_source(w, false) || (w->spec->has_secondary_source && !prepare_source(w, true))) goto fail;
    progress(80, "Writing configuration", w);
    if (!w->spec->write_native_config || !w->spec->write_native_config(w->prefix, w->cfg.data_dir, w->cfg.secondary_dir, &w->cfg, w->error, sizeof(w->error)) ||
        !gog_save_launcher_config(w->prefix, &w->cfg)) goto fail;
    if (w->shortcuts && !gog_write_shortcuts(w->spec, w->prefix, w->error, sizeof(w->error))) goto fail;
    progress(100, "Installation complete", w);
    return true;
fail:
    if (!*w->error) snprintf(w->error, sizeof(w->error), "Installation failed. Check paths and permissions.");
    progress(w->progress, w->error, w);
    return false;
}
static int worker(void *arg)
{
    Wizard *w = arg;
    bool ok = install_pipeline(w);
    SDL_LockMutex(w->mutex); w->success = ok; w->done = true; SDL_UnlockMutex(w->mutex);
    return 0;
}
static void start_install(Wizard *w)
{
    w->step = 3; w->done = false; w->success = false; w->error[0] = 0;
    w->thread = SDL_CreateThread(worker, "gogsetup-install", w);
    if (!w->thread) { snprintf(w->error, sizeof(w->error), "Could not start installation worker."); w->step = 4; }
}
static void button(SDL_Renderer *r, int x, int y, int width, const char *s, bool primary)
{ gogui_draw_button(r, x, y, width, 34, s, primary, true, false); }
static bool hit(int x, int y, int bx, int by, int bw, int bh)
{ return gogui_hit_box(x, y, bx, by, bw, bh); }
static void text(SDL_Renderer *r, int x, int y, const char *s, SDL_Color c)
{ gogui_draw_text_clip(r, x, y, s ? s : "", 1, c, (900-x-20)/8); }
static void wrapped(SDL_Renderer *r, int x, int y, const char *s, int width, int lines, SDL_Color c)
{
    char line[128]; int row = 0;
    if (!s) return;
    while (*s && row < lines) {
        size_t n = 0, last = 0;
        while (s[n] && s[n] != '\n' && n < (size_t)width && n < sizeof(line)-1) { if (s[n] == ' ') last = n; n++; }
        if (s[n] && s[n] != '\n' && n == (size_t)width && last) n = last;
        memcpy(line, s, n); line[n] = 0; text(r, x, y + row++ * 16, line, c);
        s += n; while (*s == ' ' || *s == '\n') s++;
    }
}
static int option_height(const GogOptionSpec *o)
{
    int x = 0, rows = 1;
    if (o->kind == GOG_OPT_BOOL) return 28;
    for (size_t j = 0; j < o->choice_count && j < GOG_MAX_CHOICES; j++) {
        int width = (int)strlen(o->choice_labels[j] ? o->choice_labels[j] : "") * 9 + 24;
        if (width > 800) width = 800;
        if (x && x + width > 800) { rows++; x = 0; }
        x += width + 6;
    }
    return 18 + rows * 28 + 6;
}
static size_t page_end(Wizard *w, size_t start)
{
    int h = 0; size_t i = start;
    while (i < w->spec->option_count && i < GOG_MAX_OPTS) {
        int next = option_height(&w->spec->options[i]);
        if (h && h + next > 375) break;
        h += next; i++;
    }
    return i;
}
static size_t page_start(Wizard *w, int page)
{
    size_t i = 0;
    while (page-- > 0 && i < w->spec->option_count && i < GOG_MAX_OPTS) i = page_end(w, i);
    return i;
}
static void draw_path(SDL_Renderer *r, int x, int y, const char *path, SDL_Color color)
{
    size_t len = strlen(path);
    if (len > 59) {
        char tail[63];
        memcpy(tail, "...", 3);
        memcpy(tail + 3, path + len - 59, 60);
        gogui_draw_text_clip(r, x, y, tail, 1, color, 62);
    } else gogui_draw_text_clip(r, x, y, path, 1, color, 59);
}
static void draw(Wizard *w, SDL_Renderer *r)
{
    SDL_Color dim = GOGUI_DIM, bg = GOGUI_BG, ink = GOGUI_INK, muted = GOGUI_MUTED, gold = GOGUI_GOLD, card = GOGUI_CARD, green = GOGUI_GREEN, red = GOGUI_RED;
    static const char *steps[] = {"1 Welcome", "2 Game Files", "3 Settings", "4 Install", "5 Launch"};
    gogui_fill_rect(r, 0, 0, 900, 600, bg);
    gogui_fill_rect(r, 0, 0, 900, 50, card);
    gogui_fill_rect(r, 0, 50, 900, 1, gold);
    for (int i = 0; i < 5; i++) text(r, 20 + i*176, 20, steps[i], i == w->step ? gold : muted);
    if (w->step == 0) {
        char title[256];
        snprintf(title, sizeof(title), "%s v%s", w->spec->display_name, w->spec->version);
        gogui_draw_text_clip(r, 32, 72, title, 2, gold, 52);
        gogui_fill_rect(r, 30, 108, 840, 26, card); gogui_draw_rect(r, 30, 108, 840, 26, green);
        text(r, 40, 117, "1-CLICK SETUP: Auto-detects GOG/Steam installs, configures settings & creates shortcuts", green);
        gogui_fill_rect(r, 30, 140, 840, 170, card); gogui_draw_rect(r, 30, 140, 840, 170, dim); wrapped(r, 45, 158, w->spec->disclaimer, 100, 9, ink);
        text(r, 32, 335, w->spec->website_url, muted); text(r, 32, 360, w->spec->repo_url, muted);
    } else if (w->step == 1) {
        int y = 110; char line[256];
        if (w->notice) { snprintf(line, sizeof(line), "Select your %s folder to finish 1-click setup", w->spec->source_label ? w->spec->source_label : "game"); text(r, 32, 64, line, gold); }
        snprintf(line, sizeof(line), "Detected: %lu", (unsigned long)(w->det.count + w->det.gog_exe_count)); text(r, 32, 85, line, muted);
        if (w->det.count + w->det.gog_exe_count > 1) button(r, 720, 72, 140, "Cycle", false);
        gogui_fill_rect(r, 30, y+17, 550, 24, card); gogui_draw_rect(r, 30, y+17, 550, 24, w->field == 0 ? gold : dim); draw_path(r, 35, y+24, w->cfg.data_dir, muted);
        { char resolved[GOG_MAX_PATH]; bool found = w->spec->resolve_data_dir && w->spec->resolve_data_dir(w->cfg.data_dir, resolved, sizeof(resolved));
          bool ready = found || (is_exe(w->cfg.data_dir) && gog_is_file(w->cfg.data_dir));
          const char *status = ready ? "[FOUND - Ready!]" : "[MISSING]";
          int sx = 580 - (int)strlen(status) * 9;
          gogui_draw_text_clip(r, 32, y, w->spec->source_label ? w->spec->source_label : "", 1, ink, (sx - 40) / 9);
          text(r, sx, y, status, ready ? green : gold); }
        button(r, 600, y+12, 115, "Folder", false); button(r, 725, y+12, 135, "GOG .exe", false);
        y += 85;
        if (w->spec->has_secondary_source) { text(r, 32, y, w->spec->secondary_label, ink); gogui_fill_rect(r, 30, y+17, 550, 24, card); gogui_draw_rect(r, 30, y+17, 550, 24, w->field == 1 ? gold : dim); draw_path(r, 35, y+24, w->cfg.secondary_dir, muted); button(r, 600, y+10, 115, "Folder", false); button(r, 725, y+10, 135, "GOG .exe", false); y += 75; }
        text(r, 32, y, "Install Folder:", ink); gogui_fill_rect(r, 30, y+17, 550, 24, card); gogui_draw_rect(r, 30, y+17, 550, 24, w->field == 2 ? gold : dim); draw_path(r, 35, y+24, w->prefix, muted); button(r, 690, y+10, 170, "Browse Folder", false);
        gogui_draw_checkbox(r, 32, y+75, "Copy game data into port folder (off = keep original untouched, instant)", w->cfg.copy_data, false);
        text(r, 32, y+115, "Click a path to edit; paste with Ctrl+V or drop a file.", muted);
    } else if (w->step == 2) {
        size_t start = page_start(w, w->page), end = page_end(w, start); int y = 66;
        for (size_t i = start; i < end; i++) {
            const GogOptionSpec *o = &w->spec->options[i]; const char *v = gog_cfg_get(&w->cfg, o->key);
            if (o->kind == GOG_OPT_BOOL) { gogui_draw_checkbox(r, 32, y, o->label, gog_cfg_get_bool(&w->cfg, o->key, false), false); y += 28; }
            else { int x = 32; text(r, x, y, o->label, ink); y += 18;
                for (size_t j = 0; j < o->choice_count && j < GOG_MAX_CHOICES; j++) { const char *label = o->choice_labels[j] ? o->choice_labels[j] : ""; int width = (int)strlen(label)*9+24; if (width > 800) width = 800; if (x > 32 && x+width > 832) { x = 32; y += 28; } gogui_draw_button(r, x, y, width, 26, label, v && o->choice_vals[j] && !strcmp(v,o->choice_vals[j]), true, false); x += width+6; } y += 34; }
        }
        if (w->page) button(r, 32, 426, 100, "Prev", false);
        if (end < w->spec->option_count && end < GOG_MAX_OPTS) button(r, 145, 426, 100, "Next", false);
        gogui_draw_checkbox(r, 32, 468, "Create Desktop & Start Menu / Applications Shortcuts", w->shortcuts, false);
    } else if (w->step == 3) {
        SDL_LockMutex(w->mutex); text(r, 32, 75, "Installing...", gold); gogui_draw_progress_bar(r, 32, 110, 836, 24, w->progress);
        gogui_fill_rect(r, 32, 155, 836, 250, card); for (int i = 0; i < w->log_count; i++) text(r, 45, 170+i*21, w->log[i], ink); SDL_UnlockMutex(w->mutex);
    } else {
        gogui_fill_rect(r, 30, 90, 840, 180, card);
        text(r, 45, 110, w->success ? "Installation complete" : "Installation failed", w->success ? green : red);
        if (w->success) { text(r, 45, 150, w->prefix, ink); text(r, 45, 180, w->cfg.data_dir, ink); if (*w->error) wrapped(r, 45, 215, w->error, 95, 2, red); }
        else wrapped(r, 45, 150, w->error, 95, 5, ink);
    }
    if (w->step < 3) button(r, 30, 540, 140, "View Credits", false);
    if (w->step == 0) { button(r, 590, 540, 120, "Cancel", false); button(r, 730, 540, 140, "Next ->", true); }
    if (w->step == 1) { button(r, 420, 540, 120, "<- Back", false); button(r, 555, 540, 120, "Cancel", false); gogui_draw_button(r, 690, 540, 180, 34, "Next ->", true, step1_valid(w), false); }
    if (w->step == 2) { button(r, 400, 540, 170, w->settings ? "<- Change Folder" : "<- Back", false); if (w->settings) button(r, 580, 540, 110, "Save", false); button(r, 700, 540, 170, w->settings ? "Save & Launch" : "Install Now", true); }
    if (w->step == 4) { if (!w->success) button(r, 420, 540, 130, "<- Back", false); button(r, 570, 540, 110, "Close", false); if (w->success) button(r, 690, 540, 180, "Finish & Launch", true); }
    if (w->credits.active) gogui_credits_render(r, &w->credits, 900, 600);
    if (w->browser.active) gogui_browser_render(r, &w->browser, 900, 600);
}

static char *field_ptr(Wizard *w, int field)
{
    return field == 0 ? w->cfg.data_dir : field == 1 ? w->cfg.secondary_dir : w->prefix;
}
static void open_browser(Wizard *w, int field, bool dir)
{
    char start[GOG_MAX_PATH];
    const char *path = field_ptr(w, field);
    if (!gog_is_dir(path) && !gog_parent_dir(start, sizeof(start), path)) start[0] = 0;
    else if (gog_is_dir(path)) (void)copystr(start, sizeof(start), path);
    if (!gog_is_dir(start) && !gog_home_dir(start, sizeof(start))) return;
    w->field = field;
    (void)gogui_browser_open(&w->browser, start, dir, field);
}
static void handle_click(Wizard *w, int x, int y, bool *running)
{
    if (w->step < 3 && hit(x,y,30,540,140,34)) {
        open_credits(w); return;
    }
    if (w->step == 0) {
        if (hit(x,y,590,540,120,34)) *running = false;
        else if (hit(x,y,730,540,140,34)) w->step = 1;
    } else if (w->step == 1) {
        int sy = 195, py = w->spec->has_secondary_source ? 270 : 195;
        if (hit(x,y,720,72,140,34) && w->det.count + w->det.gog_exe_count > 1) {
            size_t total = w->det.count + w->det.gog_exe_count;
            w->detected = (w->detected + 1) % total;
            (void)copystr(w->cfg.data_dir, sizeof(w->cfg.data_dir), w->detected < w->det.count ? w->det.paths[w->detected] : w->det.gog_exes[w->detected-w->det.count]);
        } else if (hit(x,y,30,127,550,24)) w->field = 0;
        else if (hit(x,y,600,122,115,34)) open_browser(w,0,true);
        else if (hit(x,y,725,122,135,34)) open_browser(w,0,false);
        else if (w->spec->has_secondary_source && hit(x,y,30,sy+17,550,24)) w->field = 1;
        else if (w->spec->has_secondary_source && hit(x,y,600,sy+10,115,34)) open_browser(w,1,true);
        else if (w->spec->has_secondary_source && hit(x,y,725,sy+10,135,34)) open_browser(w,1,false);
        else if (hit(x,y,30,py+17,550,24)) w->field = 2;
        else if (hit(x,y,690,py+10,170,34)) open_browser(w,2,true);
        else if (hit(x,y,32,py+75,800,24)) w->cfg.copy_data = !w->cfg.copy_data;
        else if (hit(x,y,420,540,120,34)) w->step = 0;
        else if (hit(x,y,555,540,120,34)) *running = false;
        else if (hit(x,y,690,540,180,34) && step1_valid(w)) w->step = 2;
    } else if (w->step == 2) {
        size_t start = page_start(w,w->page), end = page_end(w,start); int yy = 66;
        for (size_t i = start; i < end; i++) {
            const GogOptionSpec *o = &w->spec->options[i];
            if (o->kind == GOG_OPT_BOOL) {
                if (hit(x,y,32,yy,800,24)) (void)gog_cfg_set(&w->cfg,o->key,gog_cfg_get_bool(&w->cfg,o->key,false) ? "false" : "true");
                yy += 28;
            } else {
                int xx = 32; yy += 18;
                for (size_t j = 0; j < o->choice_count && j < GOG_MAX_CHOICES; j++) {
                    const char *label = o->choice_labels[j] ? o->choice_labels[j] : "";
                    int width = (int)strlen(label)*9+24; if (width > 800) width = 800;
                    if (xx > 32 && xx+width > 832) { xx = 32; yy += 28; }
                    if (hit(x,y,xx,yy,width,26) && o->choice_vals[j]) (void)gog_cfg_set(&w->cfg,o->key,o->choice_vals[j]);
                    xx += width+6;
                } yy += 34;
            }
        }
        if (w->page && hit(x,y,32,426,100,34)) w->page--;
        else if (end < w->spec->option_count && end < GOG_MAX_OPTS && hit(x,y,145,426,100,34)) w->page++;
        else if (hit(x,y,32,468,800,24)) w->shortcuts = !w->shortcuts;
        else if (hit(x,y,400,540,170,34)) w->step = 1;
        else if (w->settings && hit(x,y,580,540,110,34)) { w->launch_after = false; start_install(w); }
        else if (hit(x,y,700,540,170,34)) { w->launch_after = w->settings; start_install(w); }
    } else if (w->step == 4) {
        if (!w->success && hit(x,y,420,540,130,34)) w->step = 1;
        else if (hit(x,y,570,540,110,34)) *running = false;
        else if (w->success && hit(x,y,690,540,180,34)) { w->error[0] = 0; if (launch(w)) *running = false; }
    }
}
static void handle_event(Wizard *w, const SDL_Event *ev, bool *running)
{
    if (ev->type == EV_QUIT) { *running = false; return; }
#ifndef GOGSETUP_SDL3
    if (ev->type == EV_DROP && (w->browser.active || w->credits.active)) { SDL_free(ev->drop.file); return; }
#endif
    if (w->browser.active) {
        gogui_browser_event(&w->browser,ev,900,600);
        if (w->browser.confirmed) { (void)copystr(field_ptr(w,w->browser.target_field),GOG_MAX_PATH,w->browser.chosen); w->browser.confirmed = false; }
    } else if (w->credits.active) gogui_credits_event(&w->credits,ev,900,600);
    else if (ev->type == EV_MOUSE && ev->button.button == SDL_BUTTON_LEFT) handle_click(w,(int)ev->button.x,(int)ev->button.y,running);
    else if (ev->type == EV_TEXT && w->step == 1) {
        char *p = field_ptr(w,w->field); size_t n = strlen(p), m = strlen(ev->text.text);
        if (n+m < GOG_MAX_PATH) memcpy(p+n,ev->text.text,m+1);
    } else if (ev->type == EV_KEY) {
        if (KEY(*ev) == SDLK_ESCAPE) { if (w->step != 3) *running = false; }
        else if (w->step == 1 && KEY(*ev) == SDLK_BACKSPACE) {
            char *p = field_ptr(w,w->field); size_t n = strlen(p);
            if (n) { do { n--; } while (n && ((unsigned char)p[n] & 0xc0) == 0x80); p[n] = 0; }
        } else if (w->step == 1 && KEY(*ev) == KEY_V && (SDL_GetModState() & CTRL_MOD)) {
            char *clip = SDL_GetClipboardText();
            if (clip) { char *p = field_ptr(w,w->field); size_t n = strlen(p), m = strlen(clip); if (n+m < GOG_MAX_PATH) memcpy(p+n,clip,m+1); SDL_free(clip); }
        } else if (KEY(*ev) == SDLK_RETURN || KEY(*ev) == SDLK_KP_ENTER) {
            if (w->step == 0) w->step = 1; else if (w->step == 1 && step1_valid(w)) w->step = 2;
            else if (w->step == 2) { w->launch_after = w->settings; start_install(w); }
            else if (w->step == 4 && w->success) { w->error[0] = 0; if (launch(w)) *running = false; }
        }
    } else if (ev->type == EV_DROP) {
#ifdef GOGSETUP_SDL3
        const char *path = ev->drop.data;
#else
        char *path = ev->drop.file;
#endif
        if (path && w->step == 1) (void)copystr(field_ptr(w,w->field),GOG_MAX_PATH,path);
#ifndef GOGSETUP_SDL3
        SDL_free(path);
#endif
    }
}

int gogsetup_run_main(const GogPortSpec *spec, int argc, char **argv)
{
    Wizard w = {0}; bool cli = false, auto_launch = false, running = true, shot = false;
    const char *prefix = NULL, *source = NULL, *secondary = NULL, *screenshot = NULL;
    int initial_step = 0; unsigned long exit_ms = 0; SDL_Window *window; SDL_Renderer *renderer;
#ifdef _WIN32
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i],"--help") || !strcmp(argv[i],"--version") || !strcmp(argv[i],"--cli") || !strcmp(argv[i],"--auto-install")) {
            HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
            if (!h || h == INVALID_HANDLE_VALUE) { if (AttachConsole(ATTACH_PARENT_PROCESS)) (void)freopen("CONOUT$", "w", stdout); }
            break;
        }
    }
#endif
    if (!spec) return 1;
    w.spec = spec; w.shortcuts = true; w.field = 0;
    if (!gog_exe_dir(w.exe_dir, sizeof(w.exe_dir)) || !gog_default_prefix(spec,w.prefix,sizeof(w.prefix)) || !resolve_pkg_root(&w, w.pkg_root)) {
        fprintf(stderr,"Could not determine installation paths.\n"); return 1;
    }
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a,"--version")) { printf("%s %s\n",spec->display_name,spec->version); return 0; }
        if (!strcmp(a,"--help")) {
            printf("Usage: %s [--prefix DIR] [--source PATH] [--secondary PATH] [--copy-data] [--no-shortcuts] [--opt key=val] [--auto-launch] [--settings] [--cli|--auto-install] [--step N] [--screenshot FILE] [--exit-after-ms MS] [--version] [--help]\n",argv[0]); return 0;
        }
        if (!strcmp(a,"--prefix") || !strcmp(a,"--source") || !strcmp(a,"--secondary") || !strcmp(a,"--opt") || !strcmp(a,"--step") || !strcmp(a,"--screenshot") || !strcmp(a,"--exit-after-ms")) {
            if (++i >= argc) { fprintf(stderr,"Missing value for %s\n",a); return 1; }
            if (!strcmp(a,"--prefix")) prefix = argv[i];
            else if (!strcmp(a,"--source")) source = argv[i];
            else if (!strcmp(a,"--secondary")) secondary = argv[i];
            else if (!strcmp(a,"--step")) { char *end; long n = strtol(argv[i],&end,10); if (!*argv[i] || *end || n < 0 || n > 4) { fprintf(stderr,"Invalid step.\n"); return 1; } initial_step = (int)n; }
            else if (!strcmp(a,"--screenshot")) screenshot = argv[i];
            else if (!strcmp(a,"--exit-after-ms")) { char *end; if (*argv[i] == '-') { fprintf(stderr,"Invalid timeout.\n"); return 1; } exit_ms = strtoul(argv[i],&end,10); if (!*argv[i] || *end) { fprintf(stderr,"Invalid timeout.\n"); return 1; } }
        } else if (!strcmp(a,"--cli") || !strcmp(a,"--auto-install")) cli = true;
        else if (!strcmp(a,"--auto-launch")) auto_launch = true;
        else if (!strcmp(a,"--settings")) w.settings = true;
        else if (strcmp(a,"--copy-data") && strcmp(a,"--no-shortcuts")) { fprintf(stderr,"Unknown option: %s\n",a); return 1; }
    }
    if (prefix && !copystr(w.prefix,sizeof(w.prefix),prefix)) { fprintf(stderr,"Prefix too long.\n"); return 1; }
    if (!prefix) {
        if (!is_temp_or_readonly_pkg(w.pkg_root) && !gog_strcasecmp(gog_basename(w.exe_dir), "bin") && package_engine(&w, w.pkg_root))
            (void)copystr(w.prefix, sizeof(w.prefix), w.pkg_root);
    }
    gog_cfg_defaults(spec,&w.cfg);
    if (!gog_load_launcher_config(w.prefix,&w.cfg)) {
        gog_auto_detect(spec,&w.det);
        if (w.det.count) (void)copystr(w.cfg.data_dir,sizeof(w.cfg.data_dir),w.det.paths[0]);
        else if (w.det.gog_exe_count) (void)copystr(w.cfg.data_dir,sizeof(w.cfg.data_dir),w.det.gog_exes[0]);
        if (w.det.secondary_count) (void)copystr(w.cfg.secondary_dir,sizeof(w.cfg.secondary_dir),w.det.secondary_paths[0]);
    } else gog_auto_detect(spec,&w.det);
    if ((source && !copystr(w.cfg.data_dir,sizeof(w.cfg.data_dir),source)) || (secondary && !copystr(w.cfg.secondary_dir,sizeof(w.cfg.secondary_dir),secondary))) { fprintf(stderr,"Source path too long.\n"); return 1; }
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i],"--copy-data")) w.cfg.copy_data = true;
        else if (!strcmp(argv[i],"--no-shortcuts")) w.shortcuts = false;
        else if (!strcmp(argv[i],"--opt")) {
            char key[32]; const char *v = argv[++i], *eq = strchr(v,'='); size_t n = eq ? (size_t)(eq-v) : 0;
            if (!n || n >= sizeof(key)) { fprintf(stderr,"Invalid option: %s\n",v); return 1; }
            memcpy(key,v,n); key[n] = 0;
            if (!gog_cfg_set(&w.cfg,key,eq+1)) { fprintf(stderr,"Invalid option: %s\n",v); return 1; }
        } else if (!strcmp(argv[i],"--prefix") || !strcmp(argv[i],"--source") || !strcmp(argv[i],"--secondary") || !strcmp(argv[i],"--step") || !strcmp(argv[i],"--screenshot") || !strcmp(argv[i],"--exit-after-ms")) i++;
    }
    if (auto_launch) { if (launch(&w)) return 0; w.notice = true; initial_step = 1; w.error[0] = 0; }
    if (cli) { bool ok = install_pipeline(&w); printf("%s: %s\n",ok ? "Installed" : "Installation failed",ok ? w.prefix : w.error); return ok ? 0 : 1; }
    w.step = w.settings && !initial_step ? 2 : initial_step;
#ifdef GOGSETUP_SDL3
    if (!SDL_Init(SDL_INIT_VIDEO)) { fprintf(stderr,"SDL initialization failed: %s\n",SDL_GetError()); return 1; }
    window = SDL_CreateWindow(spec->display_name,900,600,0);
    renderer = window ? SDL_CreateRenderer(window,NULL) : NULL;
#else
    if (SDL_Init(SDL_INIT_VIDEO) != 0) { fprintf(stderr,"SDL initialization failed: %s\n",SDL_GetError()); return 1; }
    window = SDL_CreateWindow(spec->display_name,SDL_WINDOWPOS_CENTERED,SDL_WINDOWPOS_CENTERED,900,600,0);
    renderer = window ? SDL_CreateRenderer(window,-1,SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC) : NULL;
    if (window && !renderer) renderer = SDL_CreateRenderer(window,-1,SDL_RENDERER_SOFTWARE);
#endif
    w.mutex = SDL_CreateMutex();
    if (!window || !renderer || !w.mutex) { fprintf(stderr,"SDL setup failed: %s\n",SDL_GetError()); if (w.mutex) SDL_DestroyMutex(w.mutex); if (renderer) SDL_DestroyRenderer(renderer); if (window) SDL_DestroyWindow(window); SDL_Quit(); return 1; }
#ifdef GOGSETUP_SDL3
    SDL_StartTextInput(window);
#else
    SDL_StartTextInput();
#endif
    { Uint64 started = SDL_GetTicks();
      while (running) {
        SDL_Event ev; bool done;
        while (SDL_PollEvent(&ev)) handle_event(&w,&ev,&running);
        SDL_LockMutex(w.mutex); done = w.done; SDL_UnlockMutex(w.mutex);
        if (w.step == 3 && done) {
            SDL_WaitThread(w.thread,NULL); w.thread = NULL; w.step = 4;
            if (w.success && w.launch_after && launch(&w)) running = false;
        }
        draw(&w,renderer);
        if (screenshot && !shot) { if (!gogui_save_screenshot_bmp(renderer,900,600,screenshot)) fprintf(stderr,"Could not save screenshot: %s\n",screenshot); shot = true; }
        SDL_RenderPresent(renderer);
        if (exit_ms && SDL_GetTicks()-started >= exit_ms) running = false;
        SDL_Delay(16);
      }
    }
    if (w.thread) SDL_WaitThread(w.thread,NULL);
    gogui_browser_close(&w.browser);
    free_credits_lines(&w);
#ifdef GOGSETUP_SDL3
    SDL_StopTextInput(window);
#else
    SDL_StopTextInput();
#endif
    SDL_DestroyMutex(w.mutex); SDL_DestroyRenderer(renderer); SDL_DestroyWindow(window); SDL_Quit(); return 0;
}
