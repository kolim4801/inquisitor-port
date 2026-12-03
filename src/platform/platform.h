/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef INQ_PLATFORM_H
#define INQ_PLATFORM_H

#include <stdbool.h>
#include <stdint.h>

/** Return the platform name. */
const char *inq_platform_name(void);

/** Return the platform API version. */
unsigned int inq_platform_api_version(void);

/** Resolved per-user XDG directories. */
struct inq_platform_paths {
    char config_dir[512];
    char data_dir[512];
    char save_dir[512];
};

/** Resolve config, data, and save paths using XDG base vars or $HOME. */
bool inq_platform_resolve_paths(struct inq_platform_paths *out);

/** Return monotonic clock time in nanoseconds. */
uint64_t inq_monotonic_ns(void);

/** Sleep for at least ms milliseconds, retrying across EINTR. */
void inq_sleep_ms(uint32_t ms);

/** Initialize platform state (skips SDL initialization when headless). */
bool inq_platform_init(bool headless);

/** Shut down initialized platform subsystems. Destroys SDL window handles without freeing caller-owned struct inq_window handles (call inq_window_destroy to free them). */
void inq_platform_shutdown(void);

struct inq_window;

/** Create a non-headless SDL window; returns NULL in headless mode. */
struct inq_window *inq_window_create(const char *title, uint32_t width,
                                     uint32_t height, bool fullscreen);

/** Destroy a window created by inq_window_create. */
void inq_window_destroy(struct inq_window *win);

uint32_t inq_window_id(const struct inq_window *win);

void *inq_window_native_handle(struct inq_window *win);

/** Drain SDL's shared event queue without a callback and report quit requests (preserves per-window damage flags). */
bool inq_window_pump_events(struct inq_window *win, bool *quit_requested);

struct inq_event_wait_result {
    bool received_event;
    bool window_damaged;
    bool quit_requested;
};

/* Callback receives a borrowed SDL_Event*; caller must not free event payloads such as drop.file. */
typedef void (*inq_platform_event_fn)(const void *sdl_event_ptr, void *ctx);

/** Wait up to timeout_ms (-1 = indefinite, 0 = poll) on SDL's shared event queue and deliver every event to on_event.
 *  When win is non-NULL, out->window_damaged and out->quit_requested reflect win's damage/close state (plus global SDL_QUIT)
 *  and consume win->damaged; multi-window callers distinguish event targets via event windowID and inq_window_id().
 *  In headless mode (no SDL event backend), timeout_ms == 0 polls immediately, timeout_ms > 0 sleeps via inq_sleep_ms,
 *  and timeout_ms < 0 returns false because no OS event source exists to wake an indefinite wait. */
bool inq_window_wait_events(struct inq_window *win, int32_t timeout_ms,
                            inq_platform_event_fn on_event, void *event_ctx,
                            struct inq_event_wait_result *out);

/** Convert an opaque SDL_Event*'s original timestamp into monotonic nanoseconds (clamped <= fallback_now_ns). */
uint64_t inq_platform_event_time_ns(const void *sdl_event_ptr, uint64_t fallback_now_ns);

/** Toggle OS text input events when SDL video is active. */
void inq_platform_set_text_input(bool enabled);

/** Read current RSS (VmRSS) and peak RSS (VmHWM) in bytes from /proc/self/status. */
bool inq_platform_rss_bytes(uint64_t *out_current_bytes, uint64_t *out_peak_bytes);

#endif /* INQ_PLATFORM_H */
