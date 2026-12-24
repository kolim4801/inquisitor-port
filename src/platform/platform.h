/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef INQ_PLATFORM_H
#define INQ_PLATFORM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum inq_file_write_status {
    INQ_FILE_WRITE_OK = 0,
    INQ_FILE_WRITE_UNSYNCED,
    INQ_FILE_WRITE_FAILED
};

bool inq_platform_read_private_file_optional(const char *path, char *buf, size_t cap,
                                             size_t *out_len, bool *out_found,
                                             char *err_buf, size_t err_cap);
enum inq_file_write_status inq_platform_write_private_file_atomic(
    const char *path, const void *data, size_t len, bool create_parent_dirs,
    char *err_buf, size_t err_cap);

typedef bool (*inq_private_file_transform_fn)(const char *existing, size_t existing_len,
                                             bool found, char *out_buf, size_t out_cap,
                                             size_t *out_len, char *err_buf, size_t err_cap,
                                             void *opaque);

/** Atomically read, transform, and replace a private file while holding an
 *  exclusive lock (bounded by lock_timeout_ms) on a sibling private lockfile. */
enum inq_file_write_status inq_platform_update_private_file_atomic(
    const char *path, size_t max_read_bytes, size_t max_write_bytes,
    bool create_parent_dirs, uint32_t lock_timeout_ms,
    inq_private_file_transform_fn transform, void *opaque,
    char *err_buf, size_t err_cap);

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

/** Resolve trusted symlinks in the existing prefix of an absolute directory path
 *  while preserving any uncreated tail components (rejects relative paths, "..",
 *  untrusted symlinks/ancestors, dangling symlinks, and non-directory targets). */
bool inq_platform_canonicalize_existing_dir(const char *dir, char *out, size_t cap);

/** Return monotonic clock time in nanoseconds. */
uint64_t inq_monotonic_ns(void);

/** Sleep for at least ms milliseconds, retrying across EINTR. */
void inq_sleep_ms(uint32_t ms);
void inq_sleep_ns(uint64_t ns);
void inq_sleep_until_ns(uint64_t deadline_ns);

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
uint32_t inq_window_refresh_hz(const struct inq_window *win);
bool inq_window_set_mode(struct inq_window *win, uint32_t width, uint32_t height, bool fullscreen);
bool inq_window_get_size(const struct inq_window *win, uint32_t *out_w, uint32_t *out_h);
bool inq_window_has_gl(const struct inq_window *win);
bool inq_window_get_drawable_size(const struct inq_window *win, uint32_t *out_w, uint32_t *out_h);

enum inq_display_hotkey {
    INQ_HOTKEY_NONE = 0,
    INQ_HOTKEY_CYCLE_STYLE,
    INQ_HOTKEY_TOGGLE_STRETCH,
    INQ_HOTKEY_CYCLE_BORDERS,
    INQ_HOTKEY_TOGGLE_FULLSCREEN,
    INQ_HOTKEY_SCREENSHOT
};
enum inq_display_hotkey inq_platform_display_hotkey(const void *sdl_event_ptr);

enum inq_pointer_ev_kind {
    INQ_PTR_NONE = 0,
    INQ_PTR_MOUSE_MOVE,
    INQ_PTR_MOUSE_DOWN,
    INQ_PTR_MOUSE_UP,
    INQ_PTR_TOUCH_DOWN,
    INQ_PTR_TOUCH_MOVE,
    INQ_PTR_TOUCH_UP,
    INQ_PTR_FOCUS_LOST
};
struct inq_pointer_ev {
    enum inq_pointer_ev_kind kind;
    bool is_synthetic;
    bool shift;
    uint8_t button; /* 1=L, 2=M, 3=R */
    int32_t x, y;
    double nx, ny;
    int64_t touch_id, finger_id;
};
bool inq_platform_extract_pointer_event(const void *sdl_event_ptr,
                                        struct inq_pointer_ev *out);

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

/** Return 1..12 for non-repeat SDL_KEYDOWN F1..F12 events, or 0 otherwise. */
int inq_platform_keydown_fkey(const void *sdl_event_ptr);

/** Toggle OS text input events when SDL video is active. */
void inq_platform_set_text_input(bool enabled);

/** Read current RSS (VmRSS) and peak RSS (VmHWM) in bytes from /proc/self/status. */
bool inq_platform_rss_bytes(uint64_t *out_current_bytes, uint64_t *out_peak_bytes);

#endif /* INQ_PLATFORM_H */
