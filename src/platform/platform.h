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

/** Shut down initialized platform subsystems. */
void inq_platform_shutdown(void);

struct inq_window;

/** Create a non-headless SDL window; returns NULL in headless mode. */
struct inq_window *inq_window_create(const char *title, uint32_t width,
                                     uint32_t height, bool fullscreen);

/** Destroy a window created by inq_window_create. */
void inq_window_destroy(struct inq_window *win);

/** Pump OS/SDL events and report quit requests. */
bool inq_window_pump_events(struct inq_window *win, bool *quit_requested);

/** Read current RSS (VmRSS) and peak RSS (VmHWM) in bytes from /proc/self/status. */
bool inq_platform_rss_bytes(uint64_t *out_current_bytes, uint64_t *out_peak_bytes);

#endif /* INQ_PLATFORM_H */
