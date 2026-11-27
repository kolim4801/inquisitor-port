/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "platform.h"

#include <SDL.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

const char *inq_platform_name(void)
{
    return "platform";
}

unsigned int inq_platform_api_version(void)
{
    return 1u;
}

static bool clean_abs_dir(const char *raw, char *dst, size_t cap)
{
    if (!raw || raw[0] != '/')
        return false;
    size_t len = strlen(raw);
    if (len == 0u || len >= cap)
        return false;
    while (len > 1u && raw[len - 1u] == '/')
        --len;
    for (size_t i = 0u; i < len; ) {
        while (i < len && raw[i] == '/') ++i;
        size_t s = i;
        while (i < len && raw[i] != '/') ++i;
        if (i - s == 2u && raw[s] == '.' && raw[s + 1u] == '.')
            return false;
    }
    memcpy(dst, raw, len);
    dst[len] = '\0';
    return true;
}

static bool join_path(const char *base, const char *sub, char *out, size_t cap)
{
    const char *sep = (strcmp(base, "/") == 0) ? "" : "/";
    int n = snprintf(out, cap, "%s%s%s", base, sep, sub);
    return n > 0 && (size_t)n < cap;
}

bool inq_platform_resolve_paths(struct inq_platform_paths *out)
{
    if (!out) return false;
    memset(out, 0, sizeof *out);

    char home[512];
    bool have_home = clean_abs_dir(getenv("HOME"), home, sizeof home);

    char cfg_base[512];
    if (clean_abs_dir(getenv("XDG_CONFIG_HOME"), cfg_base, sizeof cfg_base)) {
        if (!join_path(cfg_base, "inquisitorport", out->config_dir, sizeof out->config_dir))
            return false;
    } else if (!have_home ||
               !join_path(home, ".config/inquisitorport", out->config_dir, sizeof out->config_dir)) {
        return false;
    }

    char data_base[512];
    if (clean_abs_dir(getenv("XDG_DATA_HOME"), data_base, sizeof data_base)) {
        if (!join_path(data_base, "inquisitorport", out->data_dir, sizeof out->data_dir))
            return false;
    } else if (!have_home ||
               !join_path(home, ".local/share/inquisitorport", out->data_dir, sizeof out->data_dir)) {
        return false;
    }

    if (!join_path(out->data_dir, "saves", out->save_dir, sizeof out->save_dir)) {
        memset(out, 0, sizeof *out);
        return false;
    }
    return true;
}

uint64_t inq_monotonic_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0 || ts.tv_sec < 0 || ts.tv_nsec < 0)
        return 0u;
    return (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
}

void inq_sleep_ms(uint32_t ms)
{
    if (ms == 0u) return;
    struct timespec req;
    req.tv_sec = (time_t)(ms / 1000u);
    req.tv_nsec = (long)(ms % 1000u) * 1000000L;
    while (nanosleep(&req, &req) != 0 && errno == EINTR) {}
}

static bool g_plat_init = false;
static bool g_sdl_init = false;
static bool g_app_quit = false;
static struct inq_window *g_win_head = NULL;

struct inq_window {
    SDL_Window *sdl_win;
    Uint32 sdl_id;
    bool close_requested;
    bool linked;
    struct inq_window *prev;
    struct inq_window *next;
};

static void unlink_window(struct inq_window *win)
{
    if (!win || !win->linked) return;
    if (win->prev) win->prev->next = win->next;
    else if (g_win_head == win) g_win_head = win->next;
    if (win->next) win->next->prev = win->prev;
    win->prev = NULL;
    win->next = NULL;
    win->linked = false;
}

bool inq_platform_init(bool headless)
{
    if (g_plat_init) {
        if (!headless && !g_sdl_init) {
            if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_GAMECONTROLLER) != 0)
                return false;
            g_sdl_init = true;
            g_app_quit = false;
        }
        return true;
    }
    if (!headless) {
        if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_GAMECONTROLLER) != 0)
            return false;
        g_sdl_init = true;
        g_app_quit = false;
    }
    g_plat_init = true;
    return true;
}

void inq_platform_shutdown(void)
{
    struct inq_window *w = g_win_head;
    while (w) {
        struct inq_window *next = w->next;
        if (w->sdl_win) {
            SDL_DestroyWindow(w->sdl_win);
            w->sdl_win = NULL;
        }
        w->sdl_id = 0u;
        w->prev = NULL;
        w->next = NULL;
        w->linked = false;
        w = next;
    }
    g_win_head = NULL;
    g_app_quit = false;
    if (g_sdl_init) {
        SDL_Quit();
        g_sdl_init = false;
    }
    g_plat_init = false;
}

struct inq_window *inq_window_create(const char *title, uint32_t width,
                                     uint32_t height, bool fullscreen)
{
    if (!g_plat_init || !g_sdl_init || width == 0u || height == 0u ||
        width > (uint32_t)INT_MAX || height > (uint32_t)INT_MAX)
        return NULL;
    Uint32 flags = SDL_WINDOW_SHOWN | (fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0u);
    SDL_Window *sw = SDL_CreateWindow(title ? title : "Inquisitor",
                                      SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                      (int)width, (int)height, flags);
    if (!sw) return NULL;
    struct inq_window *win = malloc(sizeof *win);
    if (!win) {
        SDL_DestroyWindow(sw);
        return NULL;
    }
    win->sdl_win = sw;
    win->sdl_id = SDL_GetWindowID(sw);
    win->close_requested = false;
    win->prev = NULL;
    win->next = g_win_head;
    win->linked = true;
    if (g_win_head) g_win_head->prev = win;
    g_win_head = win;
    return win;
}

void inq_window_destroy(struct inq_window *win)
{
    if (!win) return;
    unlink_window(win);
    if (win->sdl_win) {
        SDL_DestroyWindow(win->sdl_win);
        win->sdl_win = NULL;
    }
    free(win);
}

bool inq_window_pump_events(struct inq_window *win, bool *quit_requested)
{
    if (quit_requested) *quit_requested = false;
    if (!g_plat_init) return false;
    if (win && !win->sdl_win) return false;
    if (!g_sdl_init) return true;
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        if (ev.type == SDL_QUIT) {
            g_app_quit = true;
        } else if (ev.type == SDL_WINDOWEVENT && ev.window.event == SDL_WINDOWEVENT_CLOSE) {
            for (struct inq_window *w = g_win_head; w; w = w->next) {
                if (w->sdl_win && w->sdl_id != 0u && w->sdl_id == ev.window.windowID) {
                    w->close_requested = true;
                    break;
                }
            }
        }
    }
    if (quit_requested)
        *quit_requested = g_app_quit || (win && win->close_requested);
    return true;
}

static bool parse_proc_kb_line(const char *line, const char *prefix, uint64_t *out_bytes)
{
    size_t plen = strlen(prefix);
    if (strncmp(line, prefix, plen) != 0) return false;
    const char *p = line + plen;
    while (*p == ' ' || *p == '\t') ++p;
    if (*p < '0' || *p > '9') return false;
    uint64_t kib = 0u;
    while (*p >= '0' && *p <= '9') {
        uint64_t d = (uint64_t)(*p - '0');
        if (kib > (UINT64_MAX / 1024u - d) / 10u) return false;
        kib = kib * 10u + d;
        ++p;
    }
    while (*p == ' ' || *p == '\t') ++p;
    if (*p != '\0' && *p != '\n' && *p != 'k' && *p != 'K')
        return false;
    *out_bytes = kib * UINT64_C(1024);
    return true;
}

bool inq_platform_rss_bytes(uint64_t *out_current_bytes, uint64_t *out_peak_bytes)
{
    if (out_current_bytes) *out_current_bytes = 0u;
    if (out_peak_bytes) *out_peak_bytes = 0u;
    if (!out_current_bytes && !out_peak_bytes) return false;

    FILE *fp = fopen("/proc/self/status", "rb");
    if (!fp) return false;

    bool have_cur = false, have_peak = false;
    uint64_t cur = 0u, peak = 0u;
    char line[256];
    while (fgets(line, sizeof line, fp)) {
        if (!strchr(line, '\n')) {
            int ch;
            while ((ch = fgetc(fp)) != '\n' && ch != EOF) {}
        }
        uint64_t v = 0u;
        if (parse_proc_kb_line(line, "VmRSS:", &v)) {
            cur = v;
            have_cur = true;
        } else if (parse_proc_kb_line(line, "VmHWM:", &v)) {
            peak = v;
            have_peak = true;
        }
    }
    fclose(fp);

    if ((out_current_bytes && !have_cur) || (out_peak_bytes && !have_peak))
        return false;
    if (out_current_bytes) *out_current_bytes = cur;
    if (out_peak_bytes) *out_peak_bytes = peak;
    return true;
}
