/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef INQ_CORE_H
#define INQ_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(__GNUC__) || defined(__clang__)
#define INQ_LIKELY(x)   (__builtin_expect(!!(x), 1))
#define INQ_UNLIKELY(x) (__builtin_expect(!!(x), 0))
#else
#define INQ_LIKELY(x)   (!!(x))
#define INQ_UNLIKELY(x) (!!(x))
#endif

/** Return the core name. */
const char *inq_core_name(void);

/** Return the core API version. */
unsigned int inq_core_api_version(void);

/** Checked arithmetic. Return true and write the result if representable. */
bool inq_add_i64(int64_t a, int64_t b, int64_t *out);
bool inq_sub_i64(int64_t a, int64_t b, int64_t *out);
bool inq_mul_i64(int64_t a, int64_t b, int64_t *out);
bool inq_add_u64(uint64_t a, uint64_t b, uint64_t *out);
bool inq_mul_size(size_t a, size_t b, size_t *out);

/** Stderr log levels, ordered from highest severity to most verbose. */
enum inq_log_level {
    INQ_LOG_ERROR = 0,
    INQ_LOG_WARN,
    INQ_LOG_INFO,
    INQ_LOG_DEBUG
};

/** Set or read the most verbose level emitted. */
void inq_log_set_level(enum inq_log_level level);
enum inq_log_level inq_log_get_level(void);

/** Write a tagged, printf-style message to stderr if its level is enabled. */
void inq_logf(enum inq_log_level level, const char *tag, const char *fmt, ...);

/** Identifiers for deterministic SplitMix64 streams. */
enum inq_rng_stream {
    INQ_RNG_WORLD,
    INQ_RNG_COMBAT,
    INQ_RNG_AI,
    INQ_RNG_LOOT,
    INQ_RNG_SPAWN,
    INQ_RNG_UI,
    INQ_RNG_STREAM_COUNT
};

struct inq_rng {
    uint64_t state;
};

/** Initialize a stream from the master seed and stream identifier. */
void inq_rng_seed_stream(struct inq_rng *rng, uint64_t master_seed,
                         enum inq_rng_stream stream);

/** Advance the stream and return its next 64-bit value. */
uint64_t inq_rng_next_u64(struct inq_rng *rng);

/** Draw a value in [0, bound) for a positive bound. */
uint32_t inq_rng_range_u32(struct inq_rng *rng, uint32_t bound);

/** Incremental FNV-1a/64 hash state. */
struct inq_hash64 {
    uint64_t state;
};

/** Initialize the hash to the FNV-1a/64 offset basis. */
void inq_hash64_init(struct inq_hash64 *h);

/** Hash len bytes in input order. */
void inq_hash64_bytes(struct inq_hash64 *h, const void *data, size_t len);

/** Hash fixed-width integers in canonical little-endian byte order. */
void inq_hash64_u32_le(struct inq_hash64 *h, uint32_t v);
void inq_hash64_u64_le(struct inq_hash64 *h, uint64_t v);
void inq_hash64_i64_le(struct inq_hash64 *h, int64_t v);

/** Return the current digest without modifying the hash state. */
uint64_t inq_hash64_finish(const struct inq_hash64 *h);

/** Maximum settings input size in bytes. */
#define INQ_SETTINGS_MAX_BYTES 262144u

enum inq_lang {
    INQ_LANG_EN = 0,
    INQ_LANG_CZ,
    INQ_LANG_FR,
    INQ_LANG_ES
};

/** Return the settings code for a language. */
const char *inq_lang_code(enum inq_lang lang);

enum inq_renderer_backend {
    INQ_RENDER_AUTO = 0,
    INQ_RENDER_GLES2,
    INQ_RENDER_SOFTWARE
};

enum inq_display_filter {
    INQ_FILTER_LINEAR = 0,
    INQ_FILTER_SHARP,
    INQ_FILTER_INTEGER,
    INQ_FILTER_XBR,
    INQ_FILTER_HD
};

enum inq_border_mode {
    INQ_BORDERS_TOUCH = 0,
    INQ_BORDERS_ART,
    INQ_BORDERS_OFF
};

struct inq_display_opts {
    enum inq_display_filter filter;
    bool crt_scanlines;
    bool curved_screen;
    bool stretch_fill;
    enum inq_border_mode borders;
    bool enhanced_gfx;
};

/** Display, language, and audio settings. */
struct inq_settings {
    uint32_t width;
    uint32_t height;
    uint8_t brightness;
    bool fullscreen;
    bool vsync;
    bool smooth_camera;
    bool camera_lookahead;
    bool floating_combat_text;
    bool combat_feedback_fx;
    bool loot_labels;
    bool corner_minimap;
    enum inq_display_filter display_filter;
    bool enhanced_gfx;
    bool readable_dialogue;
    bool crt_scanlines;
    bool curved_screen;
    bool stretch_fill;
    enum inq_border_mode borders;
    enum inq_lang lang;
    enum inq_renderer_backend renderer;
    uint32_t master_volume;
    uint32_t music_volume;
    uint32_t sfx_volume;
    uint32_t ambient_volume;
    uint32_t ambient_ogg_volume;
    uint32_t player_volume;
    uint32_t npc_volume;
    uint32_t other_volume;
    uint32_t ui_volume;
};

/** Fill out with the default settings. */
void inq_settings_defaults(struct inq_settings *out);

bool inq_settings_validate(const struct inq_settings *cfg, char *err_buf, size_t err_cap);
bool inq_settings_format_buf(const struct inq_settings *cfg, char *buf, size_t cap,
                             size_t *out_len, char *err_buf, size_t err_cap);

enum {
    INQ_SETTINGS_FIELD_WIDTH       = 1u << 0,
    INQ_SETTINGS_FIELD_HEIGHT      = 1u << 1,
    INQ_SETTINGS_FIELD_FULLSCREEN  = 1u << 2,
    INQ_SETTINGS_FIELD_MASTER_VOL  = 1u << 3,
    INQ_SETTINGS_FIELD_MUSIC_VOL   = 1u << 4,
    INQ_SETTINGS_FIELD_SFX_VOL     = 1u << 5,
    INQ_SETTINGS_FIELD_AMBIENT_VOL = 1u << 6,
    INQ_SETTINGS_FIELD_AMB_OGG_VOL  = 1u << 7,
    INQ_SETTINGS_FIELD_PLAYER_VOL  = 1u << 8,
    INQ_SETTINGS_FIELD_NPC_VOL     = 1u << 9,
    INQ_SETTINGS_FIELD_OTHER_VOL   = 1u << 10,
    INQ_SETTINGS_FIELD_UI_VOL      = 1u << 11,
    INQ_SETTINGS_FIELD_DISPLAY_FILTER = 1u << 12,
    INQ_SETTINGS_FIELD_CRT_SCANLINES   = 1u << 13,
    INQ_SETTINGS_FIELD_CURVED_SCREEN   = 1u << 14,
    INQ_SETTINGS_FIELD_STRETCH_FILL    = 1u << 15,
    INQ_SETTINGS_FIELD_BORDERS         = 1u << 16,
    INQ_SETTINGS_FIELD_VSYNC           = 1u << 17,
    INQ_SETTINGS_FIELD_SMOOTH_CAMERA   = 1u << 18,
    INQ_SETTINGS_FIELD_CAMERA_LOOKAHEAD = 1u << 19,
    INQ_SETTINGS_FIELD_FLOATING_COMBAT_TEXT = 1u << 20,
    INQ_SETTINGS_FIELD_COMBAT_FEEDBACK_FX = 1u << 21,
    INQ_SETTINGS_FIELD_LOOT_LABELS = 1u << 22,
    INQ_SETTINGS_FIELD_CORNER_MINIMAP = 1u << 23,
    INQ_SETTINGS_FIELD_ENHANCED_GFX = 1u << 24,
    INQ_SETTINGS_FIELD_BRIGHTNESS = 1u << 25,
    INQ_SETTINGS_FIELD_READABLE_DIALOGUE = 1u << 26
};

void inq_settings_merge_fields(struct inq_settings *dst,
                               const struct inq_settings *src,
                               uint32_t field_mask);

/** Update only the fields selected by field_mask in an existing valid INI buffer,
 *  preserving comments, blank lines, formatting, and untouched keys. */
bool inq_settings_patch_buf(const char *existing, size_t existing_len,
                            const struct inq_settings *src, uint32_t field_mask,
                            char *out, size_t out_cap, size_t *out_len,
                            char *err_buf, size_t err_cap);

/** Parse a bounded buffer, returning success and reporting errors in err_buf. */
bool inq_settings_parse_buf(const char *buf, size_t len,
                            struct inq_settings *out, char *err_buf,
                            size_t err_cap);

/** Load bounded settings from a file, reporting errors in err_buf. */
bool inq_settings_load_file(const char *path, struct inq_settings *out,
                            char *err_buf, size_t err_cap);

/** Nearest-rank nanosecond frame-time summary percentiles. */
struct inq_frame_stats {
    uint64_t p50_ns;
    uint64_t p95_ns;
    uint64_t p99_ns;
    uint64_t max_ns;
    uint64_t mean_ns;
    size_t count;
};

/** Compute sorted p50/p95/p99/max/mean from samples_ns[0..count-1]. */
bool inq_frame_stats_compute(const uint64_t *samples_ns, size_t count,
                             struct inq_frame_stats *out);

enum inq_pace_mode {
    INQ_PACE_EVENT_ONLY = 0,
    INQ_PACE_ADAPTIVE,
    INQ_PACE_ACTIVE
};

struct inq_pacer {
    enum inq_pace_mode mode;
    uint64_t tick_ns;
    uint64_t next_tick_ns;
    bool have_tick;
    bool dirty;
};

void inq_pacer_init(struct inq_pacer *p, enum inq_pace_mode mode,
                    uint64_t tick_ns);
void inq_pacer_set_mode(struct inq_pacer *p, enum inq_pace_mode mode);
void inq_pacer_mark_dirty(struct inq_pacer *p);
void inq_pacer_note_rendered(struct inq_pacer *p);
/** Advance next_tick_ns by whole tick_ns intervals until strictly past now_ns (clamped to UINT64_MAX). */
void inq_pacer_step_tick(struct inq_pacer *p, uint64_t now_ns);
bool inq_pacer_should_render(const struct inq_pacer *p);
/** Return a wait in milliseconds, with -1 for an indefinite wait. */
int32_t inq_pacer_next_timeout_ms(struct inq_pacer *p, uint64_t now_ns,
                                  uint64_t next_timer_ns);

#endif /* INQ_CORE_H */
