/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core.h"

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
    out->fullscreen = false;
    out->lang = INQ_LANG_EN;
    out->renderer = INQ_RENDER_AUTO;
    out->master_volume = 80u;
    out->music_volume = 70u;
    out->sfx_volume = 80u;
}

bool inq_settings_parse_buf(const char *buf, size_t len,
                            struct inq_settings *out, char *err_buf,
                            size_t err_cap)
{
    enum ini_sec { SEC_NONE = 0, SEC_VIDEO, SEC_LOCALE, SEC_AUDIO } sec = SEC_NONE;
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
                size_t ss = s + 1u, se = e - 1u;
                trim_span(buf, &ss, &se);
                if (ascii_ieq(buf + ss, se - ss, "video")) sec = SEC_VIDEO;
                else if (ascii_ieq(buf + ss, se - ss, "locale")) sec = SEC_LOCALE;
                else if (ascii_ieq(buf + ss, se - ss, "audio")) sec = SEC_AUDIO;
                else { set_err(err_buf, err_cap, "unknown settings section"); return false; }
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
                if (sec == SEC_VIDEO) {
                    if (ascii_ieq(key, kl, "width")) {
                        if (!parse_u32_range(val, vl, 640u, 7680u, &tmp.width)) {
                            set_err(err_buf, err_cap, "invalid video width"); return false;
                        }
                    } else if (ascii_ieq(key, kl, "height")) {
                        if (!parse_u32_range(val, vl, 480u, 4320u, &tmp.height)) {
                            set_err(err_buf, err_cap, "invalid video height"); return false;
                        }
                    } else if (ascii_ieq(key, kl, "fullscreen")) {
                        if (!parse_bool_val(val, vl, &tmp.fullscreen)) {
                            set_err(err_buf, err_cap, "invalid fullscreen flag"); return false;
                        }
                    } else if (ascii_ieq(key, kl, "renderer")) {
                        if (ascii_ieq(val, vl, "auto")) tmp.renderer = INQ_RENDER_AUTO;
                        else if (ascii_ieq(val, vl, "gles2")) tmp.renderer = INQ_RENDER_GLES2;
                        else if (ascii_ieq(val, vl, "software")) tmp.renderer = INQ_RENDER_SOFTWARE;
                        else { set_err(err_buf, err_cap, "invalid renderer backend"); return false; }
                    } else { set_err(err_buf, err_cap, "unknown video setting"); return false; }
                } else if (sec == SEC_LOCALE) {
                    if (ascii_ieq(key, kl, "language")) {
                        if (ascii_ieq(val, vl, "en")) tmp.lang = INQ_LANG_EN;
                        else if (ascii_ieq(val, vl, "cz")) tmp.lang = INQ_LANG_CZ;
                        else if (ascii_ieq(val, vl, "fr")) tmp.lang = INQ_LANG_FR;
                        else if (ascii_ieq(val, vl, "es")) tmp.lang = INQ_LANG_ES;
                        else { set_err(err_buf, err_cap, "invalid language code"); return false; }
                    } else { set_err(err_buf, err_cap, "unknown locale setting"); return false; }
                } else {
                    uint32_t *dst = ascii_ieq(key, kl, "master_volume") ? &tmp.master_volume
                                  : ascii_ieq(key, kl, "music_volume")  ? &tmp.music_volume
                                  : ascii_ieq(key, kl, "sfx_volume")    ? &tmp.sfx_volume : NULL;
                    if (!dst) { set_err(err_buf, err_cap, "unknown audio setting"); return false; }
                    if (!parse_u32_range(val, vl, 0u, 100u, dst)) {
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
