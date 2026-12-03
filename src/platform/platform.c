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
static uint64_t g_sdl_anchor_ns = 0u;
static uint64_t g_sdl_anchor_ms = 0u;
static uint64_t g_sdl_epoch = 0u;

struct inq_window {
    SDL_Window *sdl_win;
    Uint32 sdl_id;
    bool close_requested;
    bool damaged;
    bool destroy_pending;
    bool linked;
    uint32_t busy;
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

static void free_event_payload(SDL_Event *ev)
{
    if (!ev) return;
    if ((ev->type == SDL_DROPFILE || ev->type == SDL_DROPTEXT) && ev->drop.file) {
        SDL_free(ev->drop.file);
        ev->drop.file = NULL;
    }
#if SDL_VERSION_ATLEAST(2, 0, 22)
    if (ev->type == SDL_TEXTEDITING_EXT && ev->editExt.text) {
        SDL_free(ev->editExt.text);
        ev->editExt.text = NULL;
    }
#endif
}

static bool init_sdl_once(void)
{
#if SDL_VERSION_ATLEAST(2, 0, 22) && defined(SDL_HINT_IME_SUPPORT_EXTENDED_TEXT)
    (void)SDL_SetHint(SDL_HINT_IME_SUPPORT_EXTENDED_TEXT, "1");
#endif
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_GAMECONTROLLER) != 0)
        return false;
    uint64_t ns0 = inq_monotonic_ns();
    uint64_t ms0 = (uint64_t)SDL_GetTicks();
    uint64_t ns1 = inq_monotonic_ns();
    g_sdl_anchor_ns = (ns1 >= ns0) ? (ns0 + (ns1 - ns0) / 2u) : ns0;
    g_sdl_anchor_ms = ms0;
    g_sdl_init = true;
    SDL_StopTextInput();
    g_app_quit = false;
    g_sdl_epoch++;
    return true;
}

bool inq_platform_init(bool headless)
{
    if (g_plat_init) {
        if (!headless && !g_sdl_init)
            return init_sdl_once();
        return true;
    }
    if (!headless) {
        if (!init_sdl_once())
            return false;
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
        /* Do not free(w) here (even if w->busy > 0u); callers own struct inq_window until inq_window_destroy(). */
        w = next;
    }
    g_win_head = NULL;
    g_app_quit = false;
    g_sdl_anchor_ns = 0u;
    g_sdl_anchor_ms = 0u;
    inq_platform_set_text_input(false);
    if (g_sdl_init) {
        SDL_Quit();
        g_sdl_init = false;
    }
    g_sdl_epoch++;
    g_plat_init = false;
}

void inq_platform_set_text_input(bool enabled)
{
    if (!g_sdl_init)
        return;
    bool active = SDL_IsTextInputActive() != SDL_FALSE;
    if (enabled == active)
        return;
    if (enabled)
        SDL_StartTextInput();
    else
        SDL_StopTextInput();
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
    struct inq_window *win = calloc(1u, sizeof *win);
    if (!win) {
        SDL_DestroyWindow(sw);
        return NULL;
    }
    win->sdl_win = sw;
    win->sdl_id = SDL_GetWindowID(sw);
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
    win->sdl_id = 0u;
    if (win->busy > 0u) {
        win->destroy_pending = true;
        return;
    }
    free(win);
}

uint32_t inq_window_id(const struct inq_window *win)
{
    return (win && !win->destroy_pending && win->sdl_win) ? (uint32_t)win->sdl_id : 0u;
}

void *inq_window_native_handle(struct inq_window *win)
{
    return (win && !win->destroy_pending) ? win->sdl_win : NULL;
}

static void handle_sdl_event(const SDL_Event *ev, bool *any_damaged)
{
    if (ev->type == SDL_QUIT) {
        g_app_quit = true;
    }
    if (ev->type != SDL_WINDOWEVENT) return;

    switch (ev->window.event) {
    case SDL_WINDOWEVENT_CLOSE:
        for (struct inq_window *w = g_win_head; w; w = w->next) {
            if (w->sdl_win && w->sdl_id != 0u && w->sdl_id == ev->window.windowID) {
                w->close_requested = true;
                break;
            }
        }
        break;
    case SDL_WINDOWEVENT_EXPOSED:
    case SDL_WINDOWEVENT_RESIZED:
    case SDL_WINDOWEVENT_SIZE_CHANGED:
    case SDL_WINDOWEVENT_RESTORED:
    case SDL_WINDOWEVENT_SHOWN:
        for (struct inq_window *w = g_win_head; w; w = w->next) {
            if (w->sdl_win && w->sdl_id != 0u && w->sdl_id == ev->window.windowID) {
                w->damaged = true;
                *any_damaged = true;
                break;
            }
        }
        break;
    default:
        break;
    }
}

uint64_t inq_platform_event_time_ns(const void *sdl_event_ptr, uint64_t fallback_now_ns)
{
    if (!sdl_event_ptr || !g_sdl_init) return fallback_now_ns;
    const SDL_Event *ev = (const SDL_Event *)sdl_event_ptr;
    Uint32 ev_ts = ev->common.timestamp;
    uint64_t ref_ms = g_sdl_anchor_ms;
    if (fallback_now_ns >= g_sdl_anchor_ns) {
        uint64_t elapsed_ms = (fallback_now_ns - g_sdl_anchor_ns) / UINT64_C(1000000);
        ref_ms = (elapsed_ms <= UINT64_MAX - g_sdl_anchor_ms)
            ? (g_sdl_anchor_ms + elapsed_ms) : UINT64_MAX;
    }
    int32_t delta32 = (int32_t)(ev_ts - (Uint32)ref_ms);
    uint64_t ev_ms;
    if (delta32 >= 0) {
        ev_ms = (ref_ms <= UINT64_MAX - (uint64_t)delta32)
            ? (ref_ms + (uint64_t)delta32) : UINT64_MAX;
    } else {
        uint64_t back = (uint64_t)(-(int64_t)delta32);
        ev_ms = (ref_ms >= back) ? (ref_ms - back) : 0u;
    }
    uint64_t mapped_ns;
    if (ev_ms >= g_sdl_anchor_ms) {
        uint64_t diff_ms = ev_ms - g_sdl_anchor_ms;
        mapped_ns = (diff_ms > (UINT64_MAX - g_sdl_anchor_ns) / UINT64_C(1000000))
            ? UINT64_MAX : (g_sdl_anchor_ns + diff_ms * UINT64_C(1000000));
    } else {
        uint64_t diff_ms = g_sdl_anchor_ms - ev_ms;
        uint64_t diff_ns = (diff_ms <= g_sdl_anchor_ns / UINT64_C(1000000))
            ? (diff_ms * UINT64_C(1000000)) : g_sdl_anchor_ns;
        mapped_ns = g_sdl_anchor_ns - diff_ns;
    }
    return (mapped_ns <= fallback_now_ns) ? mapped_ns : fallback_now_ns;
}

static bool window_wait_events_impl(struct inq_window *win, int32_t timeout_ms,
                                    inq_platform_event_fn on_event, void *event_ctx,
                                    struct inq_event_wait_result *out,
                                    bool consume_damage)
{
    struct inq_event_wait_result result = {0};
    if (!g_plat_init || (win && (!win->sdl_win || win->destroy_pending))) return false;
    if (win) win->busy++;
    bool ok = true;
    bool any_damaged = false;
    if (g_sdl_init) {
        uint64_t start_epoch = g_sdl_epoch;
        SDL_Event ev;
        int received = 0;
        bool nonblocking = (timeout_ms == 0) || g_app_quit ||
                           (win && (win->close_requested || win->damaged));
        if (nonblocking) {
            received = SDL_PollEvent(&ev);
        } else if (timeout_ms < 0) {
            received = SDL_WaitEvent(&ev);
            if (!received) ok = false;
        } else {
#if INT_MAX < INT32_MAX
            if (timeout_ms > INT_MAX) timeout_ms = INT_MAX;
#endif
            SDL_ClearError();
            received = SDL_WaitEventTimeout(&ev, (int)timeout_ms);
            if (!received && SDL_GetError()[0] != '\0') ok = false;
        }
        if (ok && received) {
            do {
                handle_sdl_event(&ev, &any_damaged);
                result.received_event = true;
                if (on_event) on_event(&ev, event_ctx);
                free_event_payload(&ev);
                if (!g_plat_init || !g_sdl_init || g_sdl_epoch != start_epoch ||
                    (win && (!win->sdl_win || win->destroy_pending))) {
                    if (g_sdl_init && g_sdl_epoch == start_epoch) {
#if SDL_VERSION_ATLEAST(2, 0, 18)
                        /* Early break leaves SDL's poll sentinel ahead of events pushed during callback teardown. */
                        SDL_FlushEvent(SDL_POLLSENTINEL);
#endif
                    }
                    break;
                }
            } while (SDL_PollEvent(&ev));
        }
        if (ok) {
            bool session_ended = !g_plat_init || !g_sdl_init || g_sdl_epoch != start_epoch;
            result.quit_requested = g_app_quit || session_ended ||
                (win && (win->close_requested || win->destroy_pending || !win->sdl_win));
            if (win && !session_ended && consume_damage && win->sdl_win && !win->destroy_pending) {
                result.window_damaged = win->damaged;
                win->damaged = false;
            } else if (!win && !session_ended) {
                result.window_damaged = any_damaged;
            }
        }
    } else if (timeout_ms < 0) {
        ok = false;
    } else if (timeout_ms > 0) {
        inq_sleep_ms((uint32_t)timeout_ms);
    }
    if (win) {
        win->busy--;
        if (win->busy == 0u && win->destroy_pending) {
            free(win);
        }
    }
    if (ok && out) *out = result;
    return ok;
}

bool inq_window_wait_events(struct inq_window *win, int32_t timeout_ms,
                            inq_platform_event_fn on_event, void *event_ctx,
                            struct inq_event_wait_result *out)
{
    return window_wait_events_impl(win, timeout_ms, on_event, event_ctx, out, true);
}

bool inq_window_pump_events(struct inq_window *win, bool *quit_requested)
{
    if (quit_requested) *quit_requested = false;
    struct inq_event_wait_result res = {0};
    if (!window_wait_events_impl(win, 0, NULL, NULL, &res, false)) return false;
    if (quit_requested) *quit_requested = res.quit_requested;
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
