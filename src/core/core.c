/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *inq_core_name(void)
{
    return "core";
}

unsigned int inq_core_api_version(void)
{
    return 1u;
}

bool inq_add_i64(int64_t a, int64_t b, int64_t *out)
{
    if (!out) return false;
    if ((b > 0 && a > INT64_MAX - b) || (b < 0 && a < INT64_MIN - b))
        return false;
    *out = a + b;
    return true;
}

bool inq_sub_i64(int64_t a, int64_t b, int64_t *out)
{
    if (!out) return false;
    if ((b < 0 && a > INT64_MAX + b) || (b > 0 && a < INT64_MIN + b))
        return false;
    *out = a - b;
    return true;
}

bool inq_mul_i64(int64_t a, int64_t b, int64_t *out)
{
    if (!out) return false;
    if (a == 0 || b == 0) { *out = 0; return true; }
    if (a > 0) {
        if (b > 0) { if (a > INT64_MAX / b) return false; }
        else { if (b < INT64_MIN / a) return false; }
    } else {
        if (b > 0) { if (a < INT64_MIN / b) return false; }
        else { if (a < INT64_MAX / b) return false; }
    }
    *out = a * b;
    return true;
}

bool inq_add_u64(uint64_t a, uint64_t b, uint64_t *out)
{
    if (!out || a > UINT64_MAX - b) return false;
    *out = a + b;
    return true;
}

bool inq_mul_size(size_t a, size_t b, size_t *out)
{
    if (!out || (a != 0 && b > SIZE_MAX / a)) return false;
    *out = a * b;
    return true;
}

static _Atomic int g_log_level = (int)INQ_LOG_WARN;

void inq_log_set_level(enum inq_log_level level)
{
    int v = (int)level;
    if (v < (int)INQ_LOG_ERROR) v = (int)INQ_LOG_ERROR;
    else if (v > (int)INQ_LOG_DEBUG) v = (int)INQ_LOG_DEBUG;
    atomic_store_explicit(&g_log_level, v, memory_order_relaxed);
}

enum inq_log_level inq_log_get_level(void)
{
    return (enum inq_log_level)atomic_load_explicit(&g_log_level, memory_order_relaxed);
}

void inq_logf(enum inq_log_level level, const char *tag, const char *fmt, ...)
{
    static const char *const names[4] = { "ERROR", "WARN", "INFO", "DEBUG" };
    int cur = atomic_load_explicit(&g_log_level, memory_order_relaxed);
    if (!fmt || (int)level < (int)INQ_LOG_ERROR || (int)level > cur)
        return;
    fprintf(stderr, "[%s] %s: ", names[(int)level], tag ? tag : "inq");
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

static uint64_t splitmix64_mix(uint64_t x)
{
    x = (x ^ (x >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    x = (x ^ (x >> 27)) * UINT64_C(0x94d049bb133111eb);
    return x ^ (x >> 31);
}

void inq_rng_seed_stream(struct inq_rng *rng, uint64_t master_seed,
                         enum inq_rng_stream stream)
{
    static const uint64_t salts[INQ_RNG_STREAM_COUNT] = {
        UINT64_C(0x9e3779b97f4a7c15), UINT64_C(0xbf58476d1ce4e5b9),
        UINT64_C(0x94d049bb133111eb), UINT64_C(0x517cc1b727220a95),
        UINT64_C(0xd6e8feb86659fd93), UINT64_C(0xa0761d6478bd642f)
    };
    if (!rng) return;
    uint32_t idx = ((uint32_t)stream < (uint32_t)INQ_RNG_STREAM_COUNT)
                 ? (uint32_t)stream : 0u;
    rng->state = splitmix64_mix(master_seed ^ salts[idx]);
}

uint64_t inq_rng_next_u64(struct inq_rng *rng)
{
    if (!rng) return 0u;
    rng->state += UINT64_C(0x9e3779b97f4a7c15);
    return splitmix64_mix(rng->state);
}

uint32_t inq_rng_range_u32(struct inq_rng *rng, uint32_t bound)
{
    if (!rng || bound == 0u) return 0u;
    uint64_t threshold = (UINT64_C(0x100000000) - (uint64_t)bound) % (uint64_t)bound;
    for (;;) {
        uint32_t r = (uint32_t)(inq_rng_next_u64(rng) >> 32);
        if ((uint64_t)r >= threshold) return r % bound;
    }
}

void inq_hash64_init(struct inq_hash64 *h)
{
    if (h) h->state = UINT64_C(14695981039346656037);
}

void inq_hash64_bytes(struct inq_hash64 *h, const void *data, size_t len)
{
    if (!h || (!data && len != 0u)) return;
    const unsigned char *p = (const unsigned char *)data;
    uint64_t s = h->state;
    for (size_t i = 0; i < len; ++i) {
        s ^= (uint64_t)p[i];
        s *= UINT64_C(1099511628211);
    }
    h->state = s;
}

void inq_hash64_u32_le(struct inq_hash64 *h, uint32_t v)
{
    uint8_t b[4] = {
        (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)
    };
    inq_hash64_bytes(h, b, sizeof b);
}

void inq_hash64_u64_le(struct inq_hash64 *h, uint64_t v)
{
    uint8_t b[8] = {
        (uint8_t)v,         (uint8_t)(v >> 8),  (uint8_t)(v >> 16), (uint8_t)(v >> 24),
        (uint8_t)(v >> 32), (uint8_t)(v >> 40), (uint8_t)(v >> 48), (uint8_t)(v >> 56)
    };
    inq_hash64_bytes(h, b, sizeof b);
}

void inq_hash64_i64_le(struct inq_hash64 *h, int64_t v)
{
    inq_hash64_u64_le(h, (uint64_t)v);
}

uint64_t inq_hash64_finish(const struct inq_hash64 *h)
{
    return h ? h->state : 0u;
}

static void set_err(char *err_buf, size_t err_cap, const char *msg)
{
    if (!err_buf || err_cap == 0u || !msg) return;
    snprintf(err_buf, err_cap, "%s", msg);
}

static bool ascii_ieq(const char *s, size_t n, const char *lit)
{
    size_t l = strlen(lit);
    if (n != l) return false;
    for (size_t i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c >= 'A' && c <= 'Z') c = (unsigned char)(c + ('a' - 'A'));
        if (c != (unsigned char)lit[i]) return false;
    }
    return true;
}

static void trim_span(const char *s, size_t *start, size_t *end)
{
    while (*start < *end && (s[*start] == ' ' || s[*start] == '\t')) ++(*start);
    while (*end > *start && (s[*end - 1u] == ' ' || s[*end - 1u] == '\t')) --(*end);
}

static bool parse_u32_range(const char *s, size_t n, uint32_t lo, uint32_t hi,
                            uint32_t *out)
{
    if (n == 0u) return false;
    uint64_t v = 0u;
    for (size_t i = 0; i < n; ++i) {
        if (s[i] < '0' || s[i] > '9') return false;
        v = v * 10u + (uint64_t)(s[i] - '0');
        if (v > (uint64_t)hi) return false;
    }
    if (v < (uint64_t)lo) return false;
    *out = (uint32_t)v;
    return true;
}

static bool parse_bool_val(const char *s, size_t n, bool *out)
{
    if (ascii_ieq(s, n, "true") || ascii_ieq(s, n, "1") || ascii_ieq(s, n, "yes")) {
        *out = true;
        return true;
    }
    if (ascii_ieq(s, n, "false") || ascii_ieq(s, n, "0") || ascii_ieq(s, n, "no")) {
        *out = false;
        return true;
    }
    return false;
}

static const char *const display_filter_names[] = {
    [INQ_FILTER_LINEAR] = "linear",
    [INQ_FILTER_SHARP] = "sharp",
    [INQ_FILTER_INTEGER] = "integer",
    [INQ_FILTER_XBR] = "xbr",
    [INQ_FILTER_HD] = "hd"
};

static const char *const border_mode_names[] = {
    [INQ_BORDERS_TOUCH] = "touch",
    [INQ_BORDERS_ART] = "art",
    [INQ_BORDERS_OFF] = "off"
};

static int parse_named_value(const char *s, size_t n, const char *const *names, int count)
{
    for (int i = 0; i < count; ++i) {
        if (ascii_ieq(s, n, names[i]))
            return i;
    }
    return -1;
}

const char *inq_lang_code(enum inq_lang lang)
{
    switch (lang) {
    case INQ_LANG_EN: return "en";
    case INQ_LANG_CZ: return "cz";
    case INQ_LANG_FR: return "fr";
    case INQ_LANG_ES: return "es";
    default: return "en";
    }
}

void inq_settings_defaults(struct inq_settings *out)
{
    if (!out) return;
    out->width = 800u;
    out->height = 600u;
    out->brightness = 100u;
    out->fullscreen = true;
    out->vsync = true;
    out->smooth_camera = true;
    out->camera_lookahead = false;
    out->floating_combat_text = true;
    out->combat_feedback_fx = true;
    out->loot_labels = false;
    out->corner_minimap = false;
    out->display_filter = INQ_FILTER_LINEAR;
    out->enhanced_gfx = true;
    out->readable_dialogue = true;
    out->crt_scanlines = false;
    out->curved_screen = false;
    out->stretch_fill = false;
    out->borders = INQ_BORDERS_TOUCH;
    out->lang = INQ_LANG_EN;
    out->renderer = INQ_RENDER_AUTO;
    out->master_volume = 80u;
    out->music_volume = 70u;
    out->sfx_volume = 80u;
    out->ambient_volume = 100u;
    out->ambient_ogg_volume = 100u;
    out->player_volume = 100u;
    out->npc_volume = 100u;
    out->other_volume = 100u;
    out->ui_volume = 100u;
}

bool inq_settings_validate(const struct inq_settings *cfg, char *err_buf, size_t err_cap)
{
    const char *msg = NULL;
    if (err_buf && err_cap > 0u) err_buf[0] = '\0';
    if (!cfg) msg = "missing settings";
    else if (cfg->width < 640u || cfg->width > 7680u) msg = "invalid video width";
    else if (cfg->height < 480u || cfg->height > 4320u) msg = "invalid video height";
    else if (cfg->brightness < 50u || cfg->brightness > 150u) msg = "invalid video brightness";
    else if ((unsigned int)cfg->display_filter > INQ_FILTER_HD) msg = "invalid display filter";
    else if ((unsigned int)cfg->borders > INQ_BORDERS_OFF) msg = "invalid border mode";
    else if ((unsigned int)cfg->lang > INQ_LANG_ES) msg = "invalid language code";
    else if ((unsigned int)cfg->renderer > INQ_RENDER_SOFTWARE) msg = "invalid renderer backend";
    else if (cfg->master_volume > 100u || cfg->music_volume > 100u ||
             cfg->sfx_volume > 100u || cfg->ambient_volume > 100u ||
             cfg->ambient_ogg_volume > 100u || cfg->player_volume > 100u ||
             cfg->npc_volume > 100u || cfg->other_volume > 100u ||
             cfg->ui_volume > 100u) msg = "invalid audio volume";
    if (!msg) return true;
    set_err(err_buf, err_cap, msg);
    return false;
}

bool inq_settings_format_buf(const struct inq_settings *cfg, char *buf, size_t cap,
                             size_t *out_len, char *err_buf, size_t err_cap)
{
    static const char *const renderer_names[] = {
        [INQ_RENDER_AUTO] = "auto",
        [INQ_RENDER_GLES2] = "gles2",
        [INQ_RENDER_SOFTWARE] = "software"
    };
    if (out_len) *out_len = 0u;
    if (!buf || cap == 0u) {
        set_err(err_buf, err_cap, "missing settings output buffer");
        return false;
    }
    buf[0] = '\0';
    if (!inq_settings_validate(cfg, err_buf, err_cap)) return false;
    int n = snprintf(buf, cap,
                     "[video]\nwidth=%" PRIu32 "\nheight=%" PRIu32 "\n"
                     "fullscreen=%s\nvsync=%s\nsmooth_camera=%s\nrenderer=%s\nbrightness=%u\n"
                     "display_filter=%s\nenhanced_gfx=%s\ncrt_scanlines=%s\ncurved_screen=%s\n"
                     "stretch_fill=%s\nborders=%s\nreadable_dialogue=%s\n"
                     "[qol]\ncamera_lookahead=%s\nfloating_combat_text=%s\n"
                     "combat_feedback_fx=%s\nloot_labels=%s\ncorner_minimap=%s\n"
                     "[locale]\nlanguage=%s\n"
                     "[audio]\nmaster_volume=%" PRIu32 "\nmusic_volume=%" PRIu32 "\n"
                     "sfx_volume=%" PRIu32 "\nambient_volume=%" PRIu32 "\n"
                     "ambient_ogg_volume=%" PRIu32 "\nplayer_volume=%" PRIu32 "\n"
                     "npc_volume=%" PRIu32 "\nother_volume=%" PRIu32 "\nui_volume=%" PRIu32 "\n",
                     cfg->width, cfg->height, cfg->fullscreen ? "true" : "false",
                     cfg->vsync ? "true" : "false", cfg->smooth_camera ? "true" : "false",
                     renderer_names[cfg->renderer], (unsigned int)cfg->brightness,
                     display_filter_names[cfg->display_filter],
                     cfg->enhanced_gfx ? "true" : "false",
                     cfg->crt_scanlines ? "true" : "false", cfg->curved_screen ? "true" : "false",
                     cfg->stretch_fill ? "true" : "false", border_mode_names[cfg->borders],
                     cfg->readable_dialogue ? "true" : "false",
                     cfg->camera_lookahead ? "true" : "false",
                     cfg->floating_combat_text ? "true" : "false",
                     cfg->combat_feedback_fx ? "true" : "false",
                     cfg->loot_labels ? "true" : "false", cfg->corner_minimap ? "true" : "false",
                     inq_lang_code(cfg->lang),
                     cfg->master_volume, cfg->music_volume, cfg->sfx_volume,
                     cfg->ambient_volume, cfg->ambient_ogg_volume, cfg->player_volume,
                     cfg->npc_volume, cfg->other_volume, cfg->ui_volume);
    if (n < 0 || (size_t)n >= cap) {
        buf[0] = '\0';
        set_err(err_buf, err_cap, "settings output buffer too small");
        return false;
    }
    if (out_len) *out_len = (size_t)n;
    return true;
}

void inq_settings_merge_fields(struct inq_settings *dst,
                               const struct inq_settings *src,
                               uint32_t field_mask)
{
    if (!dst || !src) return;
    if (field_mask & INQ_SETTINGS_FIELD_WIDTH) dst->width = src->width;
    if (field_mask & INQ_SETTINGS_FIELD_HEIGHT) dst->height = src->height;
    if (field_mask & INQ_SETTINGS_FIELD_BRIGHTNESS) dst->brightness = src->brightness;
    if (field_mask & INQ_SETTINGS_FIELD_FULLSCREEN) dst->fullscreen = src->fullscreen;
    if (field_mask & INQ_SETTINGS_FIELD_VSYNC) dst->vsync = src->vsync;
    if (field_mask & INQ_SETTINGS_FIELD_SMOOTH_CAMERA) dst->smooth_camera = src->smooth_camera;
    if (field_mask & INQ_SETTINGS_FIELD_CAMERA_LOOKAHEAD) dst->camera_lookahead = src->camera_lookahead;
    if (field_mask & INQ_SETTINGS_FIELD_FLOATING_COMBAT_TEXT) dst->floating_combat_text = src->floating_combat_text;
    if (field_mask & INQ_SETTINGS_FIELD_COMBAT_FEEDBACK_FX) dst->combat_feedback_fx = src->combat_feedback_fx;
    if (field_mask & INQ_SETTINGS_FIELD_LOOT_LABELS) dst->loot_labels = src->loot_labels;
    if (field_mask & INQ_SETTINGS_FIELD_CORNER_MINIMAP) dst->corner_minimap = src->corner_minimap;
    if (field_mask & INQ_SETTINGS_FIELD_DISPLAY_FILTER) dst->display_filter = src->display_filter;
    if (field_mask & INQ_SETTINGS_FIELD_ENHANCED_GFX) dst->enhanced_gfx = src->enhanced_gfx;
    if (field_mask & INQ_SETTINGS_FIELD_READABLE_DIALOGUE)
        dst->readable_dialogue = src->readable_dialogue;
    if (field_mask & INQ_SETTINGS_FIELD_CRT_SCANLINES) dst->crt_scanlines = src->crt_scanlines;
    if (field_mask & INQ_SETTINGS_FIELD_CURVED_SCREEN) dst->curved_screen = src->curved_screen;
    if (field_mask & INQ_SETTINGS_FIELD_STRETCH_FILL) dst->stretch_fill = src->stretch_fill;
    if (field_mask & INQ_SETTINGS_FIELD_BORDERS) dst->borders = src->borders;
    if (field_mask & INQ_SETTINGS_FIELD_MASTER_VOL) dst->master_volume = src->master_volume;
    if (field_mask & INQ_SETTINGS_FIELD_MUSIC_VOL) dst->music_volume = src->music_volume;
    if (field_mask & INQ_SETTINGS_FIELD_SFX_VOL) dst->sfx_volume = src->sfx_volume;
    if (field_mask & INQ_SETTINGS_FIELD_AMBIENT_VOL) dst->ambient_volume = src->ambient_volume;
    if (field_mask & INQ_SETTINGS_FIELD_AMB_OGG_VOL) dst->ambient_ogg_volume = src->ambient_ogg_volume;
    if (field_mask & INQ_SETTINGS_FIELD_PLAYER_VOL) dst->player_volume = src->player_volume;
    if (field_mask & INQ_SETTINGS_FIELD_NPC_VOL) dst->npc_volume = src->npc_volume;
    if (field_mask & INQ_SETTINGS_FIELD_OTHER_VOL) dst->other_volume = src->other_volume;
    if (field_mask & INQ_SETTINGS_FIELD_UI_VOL) dst->ui_volume = src->ui_volume;
}

enum ini_sec { SEC_NONE = 0, SEC_VIDEO, SEC_LOCALE, SEC_AUDIO, SEC_QOL };

static enum ini_sec settings_section(const char *buf, size_t start, size_t end)
{
    ++start;
    --end;
    trim_span(buf, &start, &end);
    if (ascii_ieq(buf + start, end - start, "video")) return SEC_VIDEO;
    if (ascii_ieq(buf + start, end - start, "locale")) return SEC_LOCALE;
    if (ascii_ieq(buf + start, end - start, "audio")) return SEC_AUDIO;
    if (ascii_ieq(buf + start, end - start, "qol")) return SEC_QOL;
    return SEC_NONE;
}

enum {
    INQ_SETTINGS_VIDEO_MASK = INQ_SETTINGS_FIELD_WIDTH | INQ_SETTINGS_FIELD_HEIGHT |
                              INQ_SETTINGS_FIELD_FULLSCREEN | INQ_SETTINGS_FIELD_DISPLAY_FILTER |
                              INQ_SETTINGS_FIELD_CRT_SCANLINES | INQ_SETTINGS_FIELD_CURVED_SCREEN |
                              INQ_SETTINGS_FIELD_STRETCH_FILL | INQ_SETTINGS_FIELD_BORDERS |
                              INQ_SETTINGS_FIELD_VSYNC | INQ_SETTINGS_FIELD_SMOOTH_CAMERA |
                              INQ_SETTINGS_FIELD_ENHANCED_GFX | INQ_SETTINGS_FIELD_BRIGHTNESS |
                              INQ_SETTINGS_FIELD_READABLE_DIALOGUE,
    INQ_SETTINGS_QOL_MASK = INQ_SETTINGS_FIELD_CAMERA_LOOKAHEAD | INQ_SETTINGS_FIELD_FLOATING_COMBAT_TEXT |
                            INQ_SETTINGS_FIELD_COMBAT_FEEDBACK_FX | INQ_SETTINGS_FIELD_LOOT_LABELS |
                            INQ_SETTINGS_FIELD_CORNER_MINIMAP,
    INQ_SETTINGS_AUDIO_MASK = INQ_SETTINGS_FIELD_MASTER_VOL | INQ_SETTINGS_FIELD_MUSIC_VOL |
                              INQ_SETTINGS_FIELD_SFX_VOL | INQ_SETTINGS_FIELD_AMBIENT_VOL |
                              INQ_SETTINGS_FIELD_AMB_OGG_VOL | INQ_SETTINGS_FIELD_PLAYER_VOL |
                              INQ_SETTINGS_FIELD_NPC_VOL | INQ_SETTINGS_FIELD_OTHER_VOL |
                              INQ_SETTINGS_FIELD_UI_VOL
};

static const struct settings_field {
    uint32_t bit;
    const char *key;
    size_t offset;
} settings_fields[] = {
    { INQ_SETTINGS_FIELD_WIDTH,       "width",              offsetof(struct inq_settings, width) },
    { INQ_SETTINGS_FIELD_HEIGHT,      "height",             offsetof(struct inq_settings, height) },
    { INQ_SETTINGS_FIELD_BRIGHTNESS,  "brightness",         offsetof(struct inq_settings, brightness) },
    { INQ_SETTINGS_FIELD_FULLSCREEN,  "fullscreen",         offsetof(struct inq_settings, fullscreen) },
    { INQ_SETTINGS_FIELD_VSYNC,        "vsync",              offsetof(struct inq_settings, vsync) },
    { INQ_SETTINGS_FIELD_SMOOTH_CAMERA, "smooth_camera",     offsetof(struct inq_settings, smooth_camera) },
    { INQ_SETTINGS_FIELD_CAMERA_LOOKAHEAD, "camera_lookahead", offsetof(struct inq_settings, camera_lookahead) },
    { INQ_SETTINGS_FIELD_FLOATING_COMBAT_TEXT, "floating_combat_text", offsetof(struct inq_settings, floating_combat_text) },
    { INQ_SETTINGS_FIELD_COMBAT_FEEDBACK_FX, "combat_feedback_fx", offsetof(struct inq_settings, combat_feedback_fx) },
    { INQ_SETTINGS_FIELD_LOOT_LABELS, "loot_labels", offsetof(struct inq_settings, loot_labels) },
    { INQ_SETTINGS_FIELD_CORNER_MINIMAP, "corner_minimap", offsetof(struct inq_settings, corner_minimap) },
    { INQ_SETTINGS_FIELD_DISPLAY_FILTER, "display_filter",   offsetof(struct inq_settings, display_filter) },
    { INQ_SETTINGS_FIELD_ENHANCED_GFX,   "enhanced_gfx",     offsetof(struct inq_settings, enhanced_gfx) },
    { INQ_SETTINGS_FIELD_READABLE_DIALOGUE, "readable_dialogue", offsetof(struct inq_settings, readable_dialogue) },
    { INQ_SETTINGS_FIELD_CRT_SCANLINES,   "crt_scanlines",    offsetof(struct inq_settings, crt_scanlines) },
    { INQ_SETTINGS_FIELD_CURVED_SCREEN,   "curved_screen",    offsetof(struct inq_settings, curved_screen) },
    { INQ_SETTINGS_FIELD_STRETCH_FILL,    "stretch_fill",     offsetof(struct inq_settings, stretch_fill) },
    { INQ_SETTINGS_FIELD_BORDERS,         "borders",          offsetof(struct inq_settings, borders) },
    { INQ_SETTINGS_FIELD_MASTER_VOL,  "master_volume",      offsetof(struct inq_settings, master_volume) },
    { INQ_SETTINGS_FIELD_MUSIC_VOL,   "music_volume",       offsetof(struct inq_settings, music_volume) },
    { INQ_SETTINGS_FIELD_SFX_VOL,     "sfx_volume",         offsetof(struct inq_settings, sfx_volume) },
    { INQ_SETTINGS_FIELD_AMBIENT_VOL, "ambient_volume",     offsetof(struct inq_settings, ambient_volume) },
    { INQ_SETTINGS_FIELD_AMB_OGG_VOL,  "ambient_ogg_volume", offsetof(struct inq_settings, ambient_ogg_volume) },
    { INQ_SETTINGS_FIELD_PLAYER_VOL,  "player_volume",      offsetof(struct inq_settings, player_volume) },
    { INQ_SETTINGS_FIELD_NPC_VOL,     "npc_volume",         offsetof(struct inq_settings, npc_volume) },
    { INQ_SETTINGS_FIELD_OTHER_VOL,   "other_volume",       offsetof(struct inq_settings, other_volume) },
    { INQ_SETTINGS_FIELD_UI_VOL,      "ui_volume",          offsetof(struct inq_settings, ui_volume) }
};

struct settings_output {
    char *buf;
    size_t cap;
    size_t used;
    char *err_buf;
    size_t err_cap;
};

static bool append_bytes(struct settings_output *out, const char *bytes, size_t n)
{
    if (n >= out->cap - out->used) {
        set_err(out->err_buf, out->err_cap, "settings output buffer too small");
        return false;
    }
    memcpy(out->buf + out->used, bytes, n);
    out->used += n;
    return true;
}

static bool append_str(struct settings_output *out, const char *str)
{
    return append_bytes(out, str, strlen(str));
}

static bool ensure_trailing_nl(struct settings_output *out, const char *eol)
{
    if (out->used == 0u || out->buf[out->used - 1u] == '\n') return true;
    /* A final bare CR already supplies the first byte of CRLF. */
    if (out->buf[out->used - 1u] == '\r') return append_str(out, "\n");
    return append_str(out, eol);
}

static const char *settings_field_value(const struct inq_settings *src,
                                        const struct settings_field *field,
                                        char *number, size_t number_cap)
{
    switch (field->bit) {
    case INQ_SETTINGS_FIELD_BRIGHTNESS: {
        snprintf(number, number_cap, "%u", (unsigned int)src->brightness);
        return number;
    }
    case INQ_SETTINGS_FIELD_FULLSCREEN:
    case INQ_SETTINGS_FIELD_VSYNC:
    case INQ_SETTINGS_FIELD_SMOOTH_CAMERA:
    case INQ_SETTINGS_FIELD_ENHANCED_GFX:
    case INQ_SETTINGS_FIELD_READABLE_DIALOGUE:
    case INQ_SETTINGS_FIELD_CAMERA_LOOKAHEAD:
    case INQ_SETTINGS_FIELD_FLOATING_COMBAT_TEXT:
    case INQ_SETTINGS_FIELD_COMBAT_FEEDBACK_FX:
    case INQ_SETTINGS_FIELD_LOOT_LABELS:
    case INQ_SETTINGS_FIELD_CORNER_MINIMAP:
    case INQ_SETTINGS_FIELD_CRT_SCANLINES:
    case INQ_SETTINGS_FIELD_CURVED_SCREEN:
    case INQ_SETTINGS_FIELD_STRETCH_FILL: {
        bool value;
        memcpy(&value, (const unsigned char *)src + field->offset, sizeof value);
        return value ? "true" : "false";
    }
    case INQ_SETTINGS_FIELD_DISPLAY_FILTER:
        return display_filter_names[src->display_filter];
    case INQ_SETTINGS_FIELD_BORDERS:
        return border_mode_names[src->borders];
    default:
        break;
    }
    uint32_t value;
    memcpy(&value, (const unsigned char *)src + field->offset, sizeof value);
    snprintf(number, number_cap, "%" PRIu32, value);
    return number;
}

static bool append_section_keys(const struct inq_settings *src, uint32_t pending_mask,
                                const char *eol, struct settings_output *out)
{
    for (size_t i = 0u; i < sizeof settings_fields / sizeof settings_fields[0]; ++i) {
        const struct settings_field *field = &settings_fields[i];
        if (!(pending_mask & field->bit)) continue;
        char number[sizeof "4294967295"];
        const char *value = settings_field_value(src, field, number, sizeof number);
        if (!append_str(out, field->key) || !append_str(out, "=") ||
            !append_str(out, value) || !append_str(out, eol)) return false;
    }
    return true;
}

static bool append_pending_section(const struct inq_settings *src, uint32_t selected_mask,
                                   const char *eol, const char *header,
                                   struct settings_output *out, uint32_t *written_mask)
{
    uint32_t pending_mask = selected_mask & ~*written_mask;
    if (pending_mask == 0u) return true;
    if (!ensure_trailing_nl(out, eol)) return false;
    if (header && (!append_str(out, header) || !append_str(out, eol))) return false;
    if (!append_section_keys(src, pending_mask, eol, out)) return false;
    *written_mask |= pending_mask;
    return true;
}

bool inq_settings_patch_buf(const char *existing, size_t existing_len,
                            const struct inq_settings *src, uint32_t field_mask,
                            char *out, size_t out_cap, size_t *out_len,
                            char *err_buf, size_t err_cap)
{
    if (out_len) *out_len = 0u;
    if (!out || out_cap == 0u) {
        set_err(err_buf, err_cap, "missing settings output buffer");
        return false;
    }
    out[0] = '\0';
    if (!src || (!existing && existing_len != 0u)) {
        set_err(err_buf, err_cap, "invalid arguments");
        return false;
    }
    struct inq_settings parsed;
    if (!inq_settings_validate(src, err_buf, err_cap) ||
        !inq_settings_parse_buf(existing, existing_len, &parsed, err_buf, err_cap))
        return false;

    size_t last_video_line = SIZE_MAX, last_audio_line = SIZE_MAX, last_qol_line = SIZE_MAX;
    bool use_crlf = false;
    for (size_t pos = 0u, line_idx = 0u; pos < existing_len; ++line_idx) {
        const char *nl = memchr(existing + pos, '\n', existing_len - pos);
        size_t end = nl ? (size_t)(nl - existing) : existing_len;
        size_t start = pos;
        pos = nl ? end + 1u : existing_len;
        if (end > start && existing[end - 1u] == '\r') {
            if (nl) use_crlf = true;
            --end;
        }
        trim_span(existing, &start, &end);
        if (start < end && existing[start] == '[') {
            enum ini_sec sec = settings_section(existing, start, end);
            if (sec == SEC_VIDEO) last_video_line = line_idx;
            if (sec == SEC_AUDIO) last_audio_line = line_idx;
            if (sec == SEC_QOL) last_qol_line = line_idx;
        }
    }

    const char *eol = use_crlf ? "\r\n" : "\n";
    const uint32_t video_mask = field_mask & INQ_SETTINGS_VIDEO_MASK;
    const uint32_t audio_mask = field_mask & INQ_SETTINGS_AUDIO_MASK;
    const uint32_t qol_mask = field_mask & INQ_SETTINGS_QOL_MASK;
    struct settings_output output = { out, out_cap, 0u, err_buf, err_cap };
    enum ini_sec sec = SEC_NONE;
    uint32_t written_mask = 0u;
    bool in_last_video = false, in_last_audio = false, in_last_qol = false;
    for (size_t pos = 0u, line_idx = 0u; pos < existing_len; ++line_idx) {
        const size_t line_start = pos;
        const char *nl = memchr(existing + pos, '\n', existing_len - pos);
        size_t line_content_end = nl ? (size_t)(nl - existing) : existing_len;
        const size_t eol_end = nl ? line_content_end + 1u : existing_len;
        pos = eol_end;
        if (line_content_end > line_start && existing[line_content_end - 1u] == '\r')
            --line_content_end;
        size_t start = line_start, end = line_content_end;
        trim_span(existing, &start, &end);

        const uint32_t section_mask = sec == SEC_VIDEO ? video_mask :
                                      sec == SEC_AUDIO ? audio_mask : sec == SEC_QOL ? qol_mask : 0u;
        if (start < end && existing[start] == '[') {
            const uint32_t last_mask = in_last_video ? video_mask : in_last_audio ? audio_mask : in_last_qol ? qol_mask : 0u;
            if (!append_pending_section(src, last_mask, eol, NULL, &output, &written_mask))
                goto overflow;
            sec = settings_section(existing, start, end);
            in_last_video = sec == SEC_VIDEO && line_idx == last_video_line;
            in_last_audio = sec == SEC_AUDIO && line_idx == last_audio_line;
            in_last_qol = sec == SEC_QOL && line_idx == last_qol_line;
        } else if (section_mask != 0u && start < end && existing[start] != '#' && existing[start] != ';') {
            /* Validation guarantees an equals sign on each setting line. */
            const char *eq = memchr(existing + start, '=', end - start);
            size_t key_end = (size_t)(eq - existing);
            size_t value_start = key_end + 1u;
            trim_span(existing, &start, &key_end);
            const struct settings_field *matched = NULL;
            for (size_t i = 0u; i < sizeof settings_fields / sizeof settings_fields[0]; ++i) {
                const struct settings_field *field = &settings_fields[i];
                if ((section_mask & field->bit) &&
                    ascii_ieq(existing + start, key_end - start, field->key)) {
                    matched = field;
                    break;
                }
            }
            if (matched) {
                while (value_start < line_content_end &&
                       (existing[value_start] == ' ' || existing[value_start] == '\t'))
                    ++value_start;
                size_t value_end = line_content_end;
                while (value_end > value_start &&
                       (existing[value_end - 1u] == ' ' || existing[value_end - 1u] == '\t'))
                    --value_end;
                char number[sizeof "4294967295"];
                const char *value = settings_field_value(src, matched, number, sizeof number);
                if (!append_bytes(&output, existing + line_start, value_start - line_start) ||
                    !append_str(&output, value) ||
                    !append_bytes(&output, existing + value_end, eol_end - value_end))
                    goto overflow;
                written_mask |= matched->bit;
                continue;
            }
        }
        if (!append_bytes(&output, existing + line_start, eol_end - line_start)) goto overflow;
    }

    const uint32_t last_mask = in_last_video ? video_mask : in_last_audio ? audio_mask : in_last_qol ? qol_mask : 0u;
    if (!append_pending_section(src, last_mask, eol, NULL, &output, &written_mask) ||
        !append_pending_section(src, video_mask, eol, "[video]", &output, &written_mask) ||
        !append_pending_section(src, qol_mask, eol, "[qol]", &output, &written_mask) ||
        !append_pending_section(src, audio_mask, eol, "[audio]", &output, &written_mask))
        goto overflow;

    out[output.used] = '\0';
    if (out_len) *out_len = output.used;
    return true;

overflow:
    out[0] = '\0';
    return false;
}

bool inq_settings_parse_buf(const char *buf, size_t len,
                            struct inq_settings *out, char *err_buf,
                            size_t err_cap)
{
    enum ini_sec sec = SEC_NONE;
    if (err_buf && err_cap > 0u) err_buf[0] = '\0';
    if (!out || (!buf && len != 0u)) {
        set_err(err_buf, err_cap, "invalid arguments");
        return false;
    }
    if (len > INQ_SETTINGS_MAX_BYTES) {
        set_err(err_buf, err_cap, "settings buffer exceeds 256 KiB limit");
        return false;
    }
    struct inq_settings tmp;
    inq_settings_defaults(&tmp);
    size_t pos = 0u;
    while (pos < len) {
        const char *nl = memchr(buf + pos, '\n', len - pos);
        size_t line_end = nl ? (size_t)(nl - buf) : len;
        size_t s = pos, e = line_end;
        if (e > s && buf[e - 1u] == '\r') --e;
        for (size_t i = s; i < e; ++i) {
            unsigned char c = (unsigned char)buf[i];
            if ((c < 0x20u && c != '\t') || c == 0x7fu) {
                set_err(err_buf, err_cap, "control byte in settings");
                return false;
            }
        }
        trim_span(buf, &s, &e);
        if (s < e && buf[s] != '#' && buf[s] != ';') {
            if (buf[s] == '[') {
                if (e - s < 3u || buf[e - 1u] != ']') {
                    set_err(err_buf, err_cap, "malformed section header");
                    return false;
                }
                sec = settings_section(buf, s, e);
                if (sec == SEC_NONE) { set_err(err_buf, err_cap, "unknown settings section"); return false; }
            } else {
                const char *eq = memchr(buf + s, '=', e - s);
                if (!eq || sec == SEC_NONE) {
                    set_err(err_buf, err_cap, "key outside section or missing '='");
                    return false;
                }
                size_t ks = s, ke = (size_t)(eq - buf);
                size_t vs = ke + 1u, ve = e;
                trim_span(buf, &ks, &ke);
                trim_span(buf, &vs, &ve);
                const char *key = buf + ks, *val = buf + vs;
                size_t kl = ke - ks, vl = ve - vs;
                if (kl == 0u || vl == 0u) {
                    set_err(err_buf, err_cap, "empty key or value");
                    return false;
                }
                if (sec == SEC_QOL) {
                    bool *value = NULL;
                    if (ascii_ieq(key, kl, "camera_lookahead")) value = &tmp.camera_lookahead;
                    else if (ascii_ieq(key, kl, "floating_combat_text")) value = &tmp.floating_combat_text;
                    else if (ascii_ieq(key, kl, "combat_feedback_fx")) value = &tmp.combat_feedback_fx;
                    else if (ascii_ieq(key, kl, "loot_labels")) value = &tmp.loot_labels;
                    else if (ascii_ieq(key, kl, "corner_minimap")) value = &tmp.corner_minimap;
                    if (value && !parse_bool_val(val, vl, value)) {
                        set_err(err_buf, err_cap, "invalid qol flag"); return false;
                    }
                } else if (sec == SEC_VIDEO) {
                    if (ascii_ieq(key, kl, "width")) {
                        if (!parse_u32_range(val, vl, 640u, 7680u, &tmp.width)) {
                            set_err(err_buf, err_cap, "invalid video width"); return false;
                        }
                    } else if (ascii_ieq(key, kl, "height")) {
                        if (!parse_u32_range(val, vl, 480u, 4320u, &tmp.height)) {
                            set_err(err_buf, err_cap, "invalid video height"); return false;
                        }
                    } else if (ascii_ieq(key, kl, "brightness")) {
                        uint32_t brightness;
                        if (!parse_u32_range(val, vl, 50u, 150u, &brightness)) {
                            set_err(err_buf, err_cap, "invalid video brightness"); return false;
                        }
                        tmp.brightness = (uint8_t)brightness;
                    } else if (ascii_ieq(key, kl, "fullscreen")) {
                        if (!parse_bool_val(val, vl, &tmp.fullscreen)) {
                            set_err(err_buf, err_cap, "invalid fullscreen flag"); return false;
                        }
                    } else if (ascii_ieq(key, kl, "vsync")) {
                        if (!parse_bool_val(val, vl, &tmp.vsync)) {
                            set_err(err_buf, err_cap, "invalid vsync flag"); return false;
                        }
                    } else if (ascii_ieq(key, kl, "smooth_camera")) {
                        if (!parse_bool_val(val, vl, &tmp.smooth_camera)) {
                            set_err(err_buf, err_cap, "invalid smooth camera flag"); return false;
                        }
                    } else if (ascii_ieq(key, kl, "renderer")) {
                        if (ascii_ieq(val, vl, "auto")) tmp.renderer = INQ_RENDER_AUTO;
                        else if (ascii_ieq(val, vl, "gles2")) tmp.renderer = INQ_RENDER_GLES2;
                        else if (ascii_ieq(val, vl, "software")) tmp.renderer = INQ_RENDER_SOFTWARE;
                        else { set_err(err_buf, err_cap, "invalid renderer backend"); return false; }
                    } else if (ascii_ieq(key, kl, "display_filter")) {
                        int filter = parse_named_value(val, vl, display_filter_names, INQ_FILTER_HD + 1);
                        if (filter < 0) {
                            set_err(err_buf, err_cap, "invalid display filter"); return false;
                        }
                        tmp.display_filter = (enum inq_display_filter)filter;
                    } else if (ascii_ieq(key, kl, "enhanced_gfx")) {
                        if (!parse_bool_val(val, vl, &tmp.enhanced_gfx)) {
                            set_err(err_buf, err_cap, "invalid enhanced graphics flag"); return false;
                        }
                    } else if (ascii_ieq(key, kl, "readable_dialogue")) {
                        if (!parse_bool_val(val, vl, &tmp.readable_dialogue)) {
                            set_err(err_buf, err_cap, "invalid readable dialogue flag"); return false;
                        }
                    } else if (ascii_ieq(key, kl, "crt_scanlines")) {
                        if (!parse_bool_val(val, vl, &tmp.crt_scanlines)) {
                            set_err(err_buf, err_cap, "invalid CRT scanlines flag"); return false;
                        }
                    } else if (ascii_ieq(key, kl, "curved_screen")) {
                        if (!parse_bool_val(val, vl, &tmp.curved_screen)) {
                            set_err(err_buf, err_cap, "invalid curved screen flag"); return false;
                        }
                    } else if (ascii_ieq(key, kl, "stretch_fill")) {
                        if (!parse_bool_val(val, vl, &tmp.stretch_fill)) {
                            set_err(err_buf, err_cap, "invalid stretch fill flag"); return false;
                        }
                    } else if (ascii_ieq(key, kl, "borders")) {
                        int borders = parse_named_value(val, vl, border_mode_names, INQ_BORDERS_OFF + 1);
                        if (borders < 0) {
                            set_err(err_buf, err_cap, "invalid border mode"); return false;
                        }
                        tmp.borders = (enum inq_border_mode)borders;
                    }
                } else if (sec == SEC_LOCALE) {
                    if (ascii_ieq(key, kl, "language")) {
                        if (ascii_ieq(val, vl, "en")) tmp.lang = INQ_LANG_EN;
                        else if (ascii_ieq(val, vl, "cz")) tmp.lang = INQ_LANG_CZ;
                        else if (ascii_ieq(val, vl, "fr")) tmp.lang = INQ_LANG_FR;
                        else if (ascii_ieq(val, vl, "es")) tmp.lang = INQ_LANG_ES;
                        else { set_err(err_buf, err_cap, "invalid language code"); return false; }
                    }
                } else {
                    uint32_t *dst = ascii_ieq(key, kl, "master_volume") ? &tmp.master_volume
                                  : ascii_ieq(key, kl, "music_volume")  ? &tmp.music_volume
                                  : ascii_ieq(key, kl, "sfx_volume") ? &tmp.sfx_volume
                                  : ascii_ieq(key, kl, "ambient_volume") ? &tmp.ambient_volume
                                  : ascii_ieq(key, kl, "ambient_ogg_volume") ? &tmp.ambient_ogg_volume
                                  : ascii_ieq(key, kl, "player_volume") ? &tmp.player_volume
                                  : ascii_ieq(key, kl, "npc_volume") ? &tmp.npc_volume
                                  : ascii_ieq(key, kl, "other_volume") ? &tmp.other_volume
                                  : ascii_ieq(key, kl, "ui_volume") ? &tmp.ui_volume
                                  : NULL;
                    if (dst && !parse_u32_range(val, vl, 0u, 100u, dst)) {
                        set_err(err_buf, err_cap, "invalid audio volume"); return false;
                    }
                }
            }
        }
        pos = nl ? (line_end + 1u) : len;
    }
    *out = tmp;
    return true;
}

bool inq_settings_load_file(const char *path, struct inq_settings *out,
                            char *err_buf, size_t err_cap)
{
    if (err_buf && err_cap > 0u) err_buf[0] = '\0';
    if (!path || !*path || !out) {
        set_err(err_buf, err_cap, "invalid settings path");
        return false;
    }
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        set_err(err_buf, err_cap, "cannot open settings file");
        return false;
    }
    char *buf = malloc((size_t)INQ_SETTINGS_MAX_BYTES + 1u);
    if (!buf) {
        fclose(fp);
        set_err(err_buf, err_cap, "settings allocation failed");
        return false;
    }
    size_t used = 0u;
    while (used <= INQ_SETTINGS_MAX_BYTES) {
        size_t n = fread(buf + used, 1u, (size_t)INQ_SETTINGS_MAX_BYTES + 1u - used, fp);
        if (n == 0u) break;
        used += n;
    }
    int io_err = ferror(fp);
    fclose(fp);
    if (io_err) {
        free(buf);
        set_err(err_buf, err_cap, "cannot read settings file");
        return false;
    }
    if (used > INQ_SETTINGS_MAX_BYTES) {
        free(buf);
        set_err(err_buf, err_cap, "settings file exceeds 256 KiB limit");
        return false;
    }
    bool ok = inq_settings_parse_buf(buf, used, out, err_buf, err_cap);
    free(buf);
    return ok;
}

static int cmp_u64(const void *a, const void *b)
{
    uint64_t va = *(const uint64_t *)a;
    uint64_t vb = *(const uint64_t *)b;
    if (va < vb) return -1;
    if (va > vb) return 1;
    return 0;
}

static size_t pct_index(size_t count, uint32_t pct)
{
    size_t q = (count / 100u) * (size_t)pct;
    size_t r = ((count % 100u) * (size_t)pct + 99u) / 100u;
    size_t rank = q + r;
    if (rank == 0u) return 0u;
    return (rank <= count) ? (rank - 1u) : (count - 1u);
}

bool inq_frame_stats_compute(const uint64_t *samples_ns, size_t count,
                             struct inq_frame_stats *out)
{
    if (!samples_ns || count == 0u || !out) return false;
    size_t bytes = 0u;
    if (!inq_mul_size(count, sizeof(uint64_t), &bytes)) return false;
    uint64_t *sorted = malloc(bytes);
    if (!sorted) return false;
    memcpy(sorted, samples_ns, bytes);
    qsort(sorted, count, sizeof sorted[0], cmp_u64);

    uint64_t q = 0u, rem = 0u;
    for (size_t i = 0u; i < count; ++i) {
        uint64_t v = sorted[i];
        q += v / (uint64_t)count;
        rem += v % (uint64_t)count;
        if (rem >= (uint64_t)count) {
            q += rem / (uint64_t)count;
            rem %= (uint64_t)count;
        }
    }

    struct inq_frame_stats res;
    res.p50_ns = sorted[pct_index(count, 50u)];
    res.p95_ns = sorted[pct_index(count, 95u)];
    res.p99_ns = sorted[pct_index(count, 99u)];
    res.max_ns = sorted[count - 1u];
    res.mean_ns = q;
    res.count = count;
    free(sorted);
    *out = res;
    return true;
}

void inq_pacer_init(struct inq_pacer *p, enum inq_pace_mode mode,
                    uint64_t tick_ns)
{
    if (!p) return;
    *p = (struct inq_pacer){
        .mode = mode,
        .tick_ns = tick_ns == 0u ? 16666667u : tick_ns,
        .dirty = true
    };
}

void inq_pacer_set_mode(struct inq_pacer *p, enum inq_pace_mode mode)
{
    if (!p || p->mode == mode) return;
    bool reset_tick = (p->mode == INQ_PACE_EVENT_ONLY || mode == INQ_PACE_EVENT_ONLY);
    p->mode = mode;
    p->dirty = true;
    if (reset_tick) p->have_tick = false;
}

void inq_pacer_mark_dirty(struct inq_pacer *p)
{
    if (!p) return;
    p->dirty = true;
}

void inq_pacer_note_rendered(struct inq_pacer *p)
{
    if (!p) return;
    p->dirty = false;
}

void inq_pacer_step_tick(struct inq_pacer *p, uint64_t now_ns)
{
    if (!p) return;
    uint64_t step = (p->tick_ns == 0u) ? UINT64_C(16666667) : p->tick_ns;
    p->tick_ns = step;
    uint64_t base = p->have_tick ? p->next_tick_ns : now_ns;
    uint64_t next = (base <= UINT64_MAX - step) ? (base + step) : UINT64_MAX;
    if (next <= now_ns) {
        uint64_t behind = now_ns - next;
        uint64_t q = behind / step;
        if (q == UINT64_MAX) {
            next = UINT64_MAX;
        } else {
            uint64_t extra = q + 1u;
            next = (extra > (UINT64_MAX - next) / step)
                ? UINT64_MAX : (next + extra * step);
        }
    }
    p->have_tick = true;
    p->next_tick_ns = next;
}

bool inq_pacer_should_render(const struct inq_pacer *p)
{
    return p && p->dirty;
}

int32_t inq_pacer_next_timeout_ms(struct inq_pacer *p, uint64_t now_ns,
                                  uint64_t next_timer_ns)
{
    if (!p || p->dirty) return 0;

    uint64_t deadline = next_timer_ns;
    if (p->mode == INQ_PACE_EVENT_ONLY) {
        if (deadline == UINT64_MAX) return -1;
    } else {
        if (!p->have_tick) inq_pacer_step_tick(p, now_ns);
        if (p->next_tick_ns < deadline) deadline = p->next_tick_ns;
    }

    if (deadline <= now_ns) return 0;
    uint64_t delta_ns = deadline - now_ns;
    uint64_t ms = delta_ns / 1000000u + (delta_ns % 1000000u != 0u);
    return ms > INT32_MAX ? INT32_MAX : (int32_t)ms;
}
