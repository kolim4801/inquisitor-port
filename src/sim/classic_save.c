/* SPDX-License-Identifier: GPL-3.0-or-later */
#if defined(__linux__)
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#endif

#include "sim/classic_save.h"
#include "sim/sim.h"
#include "vfs/vfs.h"
#include "core/core.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__linux__)
#include <dirent.h>
#include <fcntl.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#ifndef RENAME_NOREPLACE
#define RENAME_NOREPLACE (1u << 0)
#endif
#ifndef RENAME_EXCHANGE
#define RENAME_EXCHANGE (1u << 1)
#endif
#endif

enum {
    DRPK_HEADER = 6, DRPK_ENTRY = 24, DRPK_FOOTER = 16, DRPK_MASK = 0x4a,
    RAW_CHUNK = 32750, PROFILE_SIZE = 0x550, PROFILE_NAME = 0x500,
    QUICKBAR_SIZE = 62, BACKPACK_MAX = 256
};
static const uint8_t drpk_magic[DRPK_HEADER] = {'D', 'R', 'P', 'K', 0, 0};

static uint32_t read_le(const uint8_t *p, size_t width, uint8_t mask)
{
    uint32_t value = 0u;
    for (size_t i = 0u; i < width; ++i)
        value |= (uint32_t)(p[i] ^ mask) << (8u * i);
    return value;
}

static uint32_t u32le(const uint8_t *p)
{
    return read_le(p, 4u, 0u);
}

static uint64_t u64le(const uint8_t *p)
{
    return (uint64_t)u32le(p) | ((uint64_t)u32le(p + 4u) << 32u);
}

static uint64_t sat_add(uint64_t a, uint64_t b)
{
    return b > UINT64_MAX - a ? UINT64_MAX : a + b;
}

static uint64_t classic_elapsed_ms(uint64_t tick)
{
    uint64_t seconds = tick / INQ_SIM_HZ;
    if (seconds > UINT64_MAX / 1000u)
        return UINT64_MAX;
    return sat_add(seconds * 1000u, (tick % INQ_SIM_HZ) * 1000u / INQ_SIM_HZ);
}

static int32_t i32le(const uint8_t *p)
{
    uint32_t value = u32le(p);
    if (value <= INT32_MAX)
        return (int32_t)value;
    return -1 - (int32_t)(UINT32_MAX - value);
}

static void put_le(uint8_t *p, uint32_t value, size_t width)
{
    for (size_t i = 0u; i < width; ++i)
        p[i] = (uint8_t)(value >> (8u * i));
}

static unsigned char ascii_lower(unsigned char c)
{
    return c >= 'A' && c <= 'Z' ? (unsigned char)(c + ('a' - 'A')) : c;
}

static bool ascii_ieq(const char *a, const char *b)
{
    while (ascii_lower((unsigned char)*a) == ascii_lower((unsigned char)*b)) {
        if (*a == '\0')
            return true;
        ++a;
        ++b;
    }
    return false;
}

static bool lower_level(char *out, size_t cap, const char *src, size_t len)
{
    if (len >= cap)
        return false;
    for (size_t i = 0; i < len; ++i) {
        if ((unsigned char)src[i] >= 0x80u)
            return false;
        out[i] = (char)ascii_lower((unsigned char)src[i]);
    }
    out[len] = '\0';
    return len == 0u || inq_world_valid_level_name(out, cap);
}

/* Both civil conversions are restricted to dates on or after the Unix epoch. */
static int64_t days_from_civil(int64_t year, int64_t month, int64_t day)
{
    year -= month <= 2;
    int64_t era = year / 400;
    int64_t yoe = year - era * 400;
    int64_t mp = month + 9 - 12 * (month > 2);
    int64_t doy = (153 * mp + 2) / 5 + day - 1;
    return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}

static void civil_from_days(int64_t days, uint16_t *year, uint16_t *month, uint16_t *day)
{
    days += 719468;
    int64_t era = days / 146097;
    int64_t doe = days - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    int64_t m = mp + 3 - 12 * (mp >= 10);
    *day = (uint16_t)(doy - (153 * mp + 2) / 5 + 1);
    *month = (uint16_t)m;
    *year = (uint16_t)(yoe + era * 400 + (m <= 2));
}

bool inq_classic_info_decode(const uint8_t *buf, size_t len, struct inq_classic_info *out)
{
    static const uint8_t month_days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (!buf || !out || len != INQ_CLASSIC_INFO_SIZE || buf[0] != 0u)
        return false;

    uint32_t t[8];
    for (size_t i = 0u; i < 8u; ++i)
        t[i] = read_le(buf + 1u + 2u * i, 2u, 0u);
    uint32_t year = t[0], month = t[1];
    if (year < 1970u || year > 9999u || month < 1u || month > 12u ||
        t[2] > 6u || t[3] < 1u || t[4] > 23u || t[5] > 59u || t[6] > 59u ||
        t[7] > 999u)
        return false;
    bool leap = year % 4u == 0u && (year % 100u != 0u || year % 400u == 0u);
    if (t[3] > (uint32_t)month_days[month - 1u] + (month == 2u && leap))
        return false;

    struct inq_classic_info info = {0};
    const char *name = (const char *)buf + 17u;
    const char *end = memchr(name, 0, sizeof info.level_name);
    if (!end || !lower_level(info.level_name, sizeof info.level_name, name,
                             (size_t)(end - name)))
        return false;
    info.saved_unix_sec = days_from_civil(year, month, t[3]) * 86400 +
                          t[4] * 3600 + t[5] * 60 + t[6];
    *out = info;
    return true;
}

bool inq_classic_info_encode(const struct inq_classic_info *info,
                             uint8_t out[INQ_CLASSIC_INFO_SIZE])
{
    if (!info || !out || info->game_type != 0u || info->saved_unix_sec < 0 ||
        info->saved_unix_sec / 86400 > days_from_civil(9999, 12, 31))
        return false;

    uint8_t buf[INQ_CLASSIC_INFO_SIZE] = {0};
    const char *end = memchr(info->level_name, 0, sizeof info->level_name);
    if (!end || !lower_level((char *)buf + 17u, sizeof info->level_name,
                             info->level_name, (size_t)(end - info->level_name)))
        return false;
    int64_t days = info->saved_unix_sec / 86400;
    uint32_t secs = (uint32_t)(info->saved_unix_sec % 86400);
    uint16_t t[8] = {0};
    civil_from_days(days, &t[0], &t[1], &t[3]);
    t[2] = (uint16_t)(((days + 4) % 7 + 7) % 7);
    t[4] = (uint16_t)(secs / 3600u);
    t[5] = (uint16_t)(secs / 60u % 60u);
    t[6] = (uint16_t)(secs % 60u);
    for (size_t i = 0u; i < 8u; ++i)
        put_le(buf + 1u + 2u * i, t[i], 2u);
    memcpy(out, buf, sizeof buf);
    return true;
}

struct bytes {
    uint8_t *data;
    size_t len, cap;
    bool failed;
};

static uint8_t *bytes_extend(struct bytes *b, size_t n)
{
    if (b->failed || n > INQ_CLASSIC_SAVE_MAX_BYTES - b->len) {
        b->failed = true;
        return NULL;
    }
    size_t need = b->len + n;
    if (need > b->cap) {
        size_t cap = b->cap ? b->cap : 256u;
        while (cap < need)
            cap *= 2u;
        uint8_t *data = realloc(b->data, cap);
        if (!data) {
            b->failed = true;
            return NULL;
        }
        b->data = data;
        b->cap = cap;
    }
    uint8_t *dst = b->data + b->len;
    b->len = need;
    return dst;
}

/* A NULL source appends zero-filled bytes. */
static void bytes_add(struct bytes *b, const void *src, size_t n)
{
    if (n == 0u)
        return;
    uint8_t *dst = bytes_extend(b, n);
    if (dst) {
        if (src)
            memcpy(dst, src, n);
        else
            memset(dst, 0, n);
    }
}

static void bytes_le(struct bytes *b, uint32_t value, size_t width)
{
    uint8_t *dst = bytes_extend(b, width);
    if (dst)
        put_le(dst, value, width);
}

static void bytes_u64(struct bytes *b, uint64_t value)
{
    bytes_le(b, (uint32_t)value, 4u);
    bytes_le(b, (uint32_t)(value >> 32u), 4u);
}

struct drpk_record {
    size_t offset, packed, unpacked;
};

static bool masked_name_is(const uint8_t *p, size_t len, const char *name)
{
    size_t n = strlen(name);
    if (n >= len || p[n] != DRPK_MASK)
        return false;
    for (size_t i = 0u; i < n; ++i) {
        if (ascii_lower((unsigned char)(p[i] ^ DRPK_MASK)) != (unsigned char)name[i])
            return false;
    }
    return true;
}

static bool drpk_lookup(const uint8_t *buf, size_t len, const char *const *targets,
                        size_t target_count, struct drpk_record *found)
{
    for (size_t i = 0u; i < target_count; ++i)
        found[i] = (struct drpk_record){0};
    if (!buf || len < DRPK_HEADER + DRPK_FOOTER || len > INQ_CLASSIC_SAVE_MAX_BYTES ||
        memcmp(buf, drpk_magic, sizeof drpk_magic) != 0)
        return false;
    size_t footer = len - DRPK_FOOTER;
    size_t count = read_le(buf + footer, 4u, DRPK_MASK);
    size_t dirs = read_le(buf + footer + 4u, 4u, DRPK_MASK);
    size_t names = read_le(buf + footer + 8u, 4u, DRPK_MASK);
    size_t max_size = read_le(buf + footer + 12u, 4u, DRPK_MASK);
    if (count > 4096u || max_size > INQ_CLASSIC_SAVE_MAX_BYTES ||
        names > footer - DRPK_HEADER)
        return false;
    size_t name_off = footer - names;
    if (dirs > name_off - DRPK_HEADER || count * DRPK_ENTRY > name_off - DRPK_HEADER - dirs)
        return false;
    size_t dir_off = name_off - dirs;
    size_t entry_off = dir_off - count * DRPK_ENTRY;
    if ((names && buf[footer - 1u] != DRPK_MASK) ||
        (dirs && buf[name_off - 1u] != DRPK_MASK))
        return false;

    size_t packed_total = 0u;
    for (size_t i = 0u; i < count; ++i) {
        const uint8_t *p = buf + entry_off + i * DRPK_ENTRY;
        uint32_t dir = read_le(p, 4u, DRPK_MASK);
        size_t name = read_le(p + 4u, 4u, DRPK_MASK);
        size_t unpacked = read_le(p + 8u, 4u, DRPK_MASK);
        size_t packed = read_le(p + 12u, 4u, DRPK_MASK);
        size_t data = read_le(p + 16u, 4u, DRPK_MASK);
        size_t first = read_le(p + 20u, 2u, DRPK_MASK);
        if ((dirs ? dir >= dirs : (dir != 0u && dir != UINT32_MAX)) ||
            name >= names || buf[name_off + name] == DRPK_MASK || unpacked > max_size ||
            data < DRPK_HEADER || data > entry_off || packed > entry_off - data ||
            packed > entry_off - DRPK_HEADER - packed_total)
            return false;
        if (packed == 0u) {
            if (first != 0u || unpacked != 0u)
                return false;
        } else if (packed < 2u || read_le(buf + data, 2u, DRPK_MASK) != first ||
                   (first == 0u ? (packed != 2u || unpacked != 0u) :
                    (first < 2u || first > packed - 2u || unpacked == 0u))) {
            return false;
        }
        packed_total += packed;

        if (dirs && buf[dir_off + dir] != DRPK_MASK)
            continue;
        const uint8_t *file = buf + name_off + name;
        for (size_t slot = 0u; slot < target_count; ++slot) {
            if (!masked_name_is(file, names - name, targets[slot]))
                continue;
            if (found[slot].offset != 0u || unpacked == 0u)
                return false;
            found[slot] = (struct drpk_record){data, packed, unpacked};
        }
    }
    return true;
}

static uint8_t *drpk_unpack(const uint8_t *buf, const struct drpk_record *entry)
{
    uint8_t *packed = malloc(entry->packed);
    uint8_t *out = malloc(entry->unpacked);
    if (!packed || !out) {
        free(packed);
        free(out);
        return NULL;
    }
    for (size_t i = 0u; i < entry->packed; ++i)
        packed[i] = buf[entry->offset + i] ^ DRPK_MASK;
    enum inq_vfs_error err = inq_drpk_decompress_stream(packed, entry->packed,
                                                       out, entry->unpacked, NULL);
    free(packed);
    if (err != INQ_VFS_OK) {
        free(out);
        return NULL;
    }
    return out;
}

static bool valid_classic_sta_entry(const uint8_t *dpk_buf, size_t dpk_len,
                                    const char *entry_name)
{
    struct drpk_record rec;
    if (!drpk_lookup(dpk_buf, dpk_len, &entry_name, 1u, &rec))
        return false;
    if (rec.offset == 0u)
        return true;

    uint8_t *sta = drpk_unpack(dpk_buf, &rec);
    bool ok = sta && rec.unpacked >= 6u && read_le(sta, 2u, 0u) == 1u;
    free(sta);
    return ok;
}

static void drpk_write(struct bytes *dpk, const struct bytes *xml, const struct bytes *being,
                       const struct bytes *played)
{
    uint8_t state[274] = {0};
    put_le(state, 1u, 2u);
    put_le(state + 0x22u, 216u, 4u);
    const char *names[] = {"being_0.stt", "inq_played.dat", "level_.sta", "main_save_data.dat"};
    const uint8_t *data[] = {being->data, played->data, state, xml->data};
    size_t sizes[] = {being->len, played->len, sizeof state, xml->len};
    uint8_t entries[4][DRPK_ENTRY] = {{0}};
    size_t count = 0u, name_size = 0u, max_size = 0u;
    bytes_add(dpk, drpk_magic, sizeof drpk_magic);
    for (size_t i = 0u; i < sizeof sizes / sizeof sizes[0]; ++i) {
        if (sizes[i] == 0u)
            continue;
        size_t start = dpk->len;
        for (size_t pos = 0u; pos < sizes[i];) {
            size_t chunk = sizes[i] - pos;
            if (chunk > RAW_CHUNK)
                chunk = RAW_CHUNK;
            bytes_le(dpk, (uint32_t)chunk + 1u, 2u);
            bytes_le(dpk, 0x80u, 1u);
            bytes_add(dpk, data[i] + pos, chunk);
            pos += chunk;
        }
        bytes_le(dpk, 0u, 2u);
        if (dpk->failed)
            return;
        uint8_t *entry = entries[count++];
        put_le(entry, UINT32_MAX, 4u);
        put_le(entry + 4u, (uint32_t)name_size, 4u);
        put_le(entry + 8u, (uint32_t)sizes[i], 4u);
        put_le(entry + 12u, (uint32_t)(dpk->len - start), 4u);
        put_le(entry + 16u, (uint32_t)start, 4u);
        put_le(entry + 20u, read_le(dpk->data + start, 2u, 0u), 2u);
        name_size += strlen(names[i]) + 1u;
        if (sizes[i] > max_size)
            max_size = sizes[i];
    }
    bytes_add(dpk, entries, count * DRPK_ENTRY);
    for (size_t i = 0u; i < sizeof sizes / sizeof sizes[0]; ++i) {
        if (sizes[i] != 0u)
            bytes_add(dpk, names[i], strlen(names[i]) + 1u);
    }
    bytes_le(dpk, (uint32_t)count, 4u);
    bytes_le(dpk, 0u, 4u);
    bytes_le(dpk, (uint32_t)name_size, 4u);
    bytes_le(dpk, (uint32_t)max_size, 4u);
    if (!dpk->failed) {
        for (size_t i = DRPK_HEADER; i < dpk->len; ++i)
            dpk->data[i] ^= DRPK_MASK;
    }
}

struct classic_xml_data {
    uint8_t player_class, difficulty;
    int32_t reputation, pos_x, pos_y, dir;
    bool has_pos;
    uint64_t mis_game_time;
    uint64_t ai_act_time;
    char level_name[64];
    char levelfile[80];
    struct inq_world_quest *quests;
    size_t quest_count, quest_cap;
    struct inq_world_note *notes;
    size_t note_count, note_cap;
    struct inq_world_script_var *flags;
    size_t flag_count, flag_cap;
};

static void classic_xml_free(struct classic_xml_data *x)
{
    free(x->quests);
    free(x->notes);
    free(x->flags);
    *x = (struct classic_xml_data){0};
}

static bool unicode_scalar(uint32_t cp)
{
    return cp != 0u && cp <= 0x10ffffu && (cp < 0xd800u || cp > 0xdfffu);
}

static bool utf8_read(const char **p, const char *end, uint32_t *cp)
{
    if (*p == end)
        return false;
    uint32_t lead = (unsigned char)*(*p)++;
    size_t extra = 0u;
    uint32_t min = 0u;
    if (lead < 0x80u) {
        *cp = lead;
    } else if (lead >= 0xc2u && lead <= 0xdfu) {
        *cp = lead & 0x1fu;
        extra = 1u;
        min = 0x80u;
    } else if (lead >= 0xe0u && lead <= 0xefu) {
        *cp = lead & 0x0fu;
        extra = 2u;
        min = 0x800u;
    } else if (lead >= 0xf0u && lead <= 0xf4u) {
        *cp = lead & 0x07u;
        extra = 3u;
        min = 0x10000u;
    } else {
        return false;
    }
    if ((size_t)(end - *p) < extra)
        return false;
    for (size_t i = 0u; i < extra; ++i) {
        uint32_t byte = (unsigned char)*(*p)++;
        if ((byte & 0xc0u) != 0x80u)
            return false;
        *cp = (*cp << 6u) | (byte & 0x3fu);
    }
    return *cp >= min && unicode_scalar(*cp);
}

static size_t utf8_write(char *dst, uint32_t cp)
{
    if (cp < 0x80u) {
        dst[0] = (char)cp;
        return 1u;
    }
    size_t width = cp < 0x800u ? 2u : cp < 0x10000u ? 3u : 4u;
    for (size_t i = width - 1u; i > 0u; --i) {
        dst[i] = (char)(0x80u | (cp & 0x3fu));
        cp >>= 6u;
    }
    static const uint8_t prefixes[] = {0, 0, 0xc0, 0xe0, 0xf0};
    dst[0] = (char)(prefixes[width] | cp);
    return width;
}

static bool utf16le_read(const uint8_t **p, const uint8_t *end, uint32_t *cp)
{
    if (end - *p < 2)
        return false;
    *cp = read_le(*p, 2u, 0u);
    *p += 2u;
    if (*cp >= 0xd800u && *cp <= 0xdbffu) {
        if (end - *p < 2)
            return false;
        uint32_t low = read_le(*p, 2u, 0u);
        if (low < 0xdc00u || low > 0xdfffu)
            return false;
        *p += 2u;
        *cp = 0x10000u + ((*cp - 0xd800u) << 10u) + low - 0xdc00u;
    }
    return unicode_scalar(*cp);
}

static bool utf16le_to_utf8(const uint8_t *buf, size_t len, char **out, size_t *out_len)
{
    bool utf16 = len >= 2u && buf[0] == 0xffu && buf[1] == 0xfeu;
    size_t cap = len;
    if (utf16) {
        if ((len - 2u) % 2u != 0u || (len - 2u) / 2u > (SIZE_MAX - 1u) / 3u)
            return false;
        cap = (len - 2u) / 2u * 3u;
    }
    if (cap == SIZE_MAX)
        return false;
    char *dst = malloc(cap + 1u);
    if (!dst)
        return false;

    size_t n = 0u;
    uint32_t cp;
    if (utf16) {
        const uint8_t *p = buf + 2u;
        while (p < buf + len) {
            if (!utf16le_read(&p, buf + len, &cp))
                goto invalid;
            n += utf8_write(dst + n, cp);
        }
    } else {
        const char *p = (const char *)buf;
        const char *end = p + len;
        while (p < end) {
            if (!utf8_read(&p, end, &cp))
                goto invalid;
        }
        memcpy(dst, buf, len);
        n = len;
    }
    dst[n] = '\0';
    *out = dst;
    *out_len = n;
    return true;

invalid:
    free(dst);
    return false;
}

static int hex_digit(unsigned char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    c = ascii_lower(c);
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

static const struct {
    const char *entity;
    char ch;
} xml_entities[] = {
    {"&amp;", '&'}, {"&lt;", '<'}, {"&gt;", '>'}, {"&quot;", '"'}, {"&apos;", '\''}
};

static bool xml_read_entity(const char **p, const char *end, uint32_t *cp)
{
    for (size_t i = 0u; i < sizeof xml_entities / sizeof xml_entities[0]; ++i) {
        size_t n = strlen(xml_entities[i].entity);
        if ((size_t)(end - *p) >= n && memcmp(*p, xml_entities[i].entity, n) == 0) {
            *p += n;
            *cp = (unsigned char)xml_entities[i].ch;
            return true;
        }
    }
    if (end - *p < 3 || (*p)[1] != '#')
        return false;
    *p += 2u;
    uint32_t base = 10u;
    if (**p == 'x') {
        base = 16u;
        ++*p;
    }
    const char *first = *p;
    *cp = 0u;
    while (*p < end && **p != ';') {
        int digit = hex_digit((unsigned char)**p);
        if (digit < 0 || (uint32_t)digit >= base || *cp > (0x10ffffu - (uint32_t)digit) / base)
            return false;
        *cp = *cp * base + (uint32_t)digit;
        ++*p;
    }
    if (*p == first || *p == end || !unicode_scalar(*cp))
        return false;
    ++*p;
    return true;
}

static bool xml_unescape(const char *s, size_t len, char *out, size_t cap)
{
    const char *end = s + len;
    size_t used = 0u;
    while (s < end) {
        uint32_t cp;
        if (!(*s == '&' ? xml_read_entity(&s, end, &cp) : utf8_read(&s, end, &cp)))
            return false;
        char encoded[4];
        size_t n = utf8_write(encoded, cp);
        if (n >= cap - used)
            return false;
        memcpy(out + used, encoded, n);
        used += n;
    }
    if (cap == 0u)
        return false;
    out[used] = '\0';
    return true;
}

static void utf16_append_scalar(struct bytes *out, uint32_t cp)
{
    if (cp >= 0x10000u) {
        cp -= 0x10000u;
        bytes_le(out, 0xd800u + (cp >> 10u), 2u);
        cp = 0xdc00u + (cp & 0x3ffu);
    }
    bytes_le(out, cp, 2u);
}

static void xml_append_utf16(struct bytes *utf16, const char *utf8)
{
    const char *end = utf8 + strlen(utf8);
    while (utf8 < end && !utf16->failed) {
        uint32_t cp;
        if (!utf8_read(&utf8, end, &cp)) {
            utf16->failed = true;
            return;
        }
        utf16_append_scalar(utf16, cp);
    }
}

static void xml_append_escaped(struct bytes *utf16, const char *utf8)
{
    const char *end = utf8 + strlen(utf8);
    while (utf8 < end && !utf16->failed) {
        uint32_t cp;
        if (!utf8_read(&utf8, end, &cp)) {
            utf16->failed = true;
            return;
        }
        const char *entity = NULL;
        for (size_t i = 0u; i < sizeof xml_entities / sizeof xml_entities[0]; ++i) {
            if (cp == (unsigned char)xml_entities[i].ch) {
                entity = xml_entities[i].entity;
                break;
            }
        }
        if (entity)
            xml_append_utf16(utf16, entity);
        else
            utf16_append_scalar(utf16, cp);
    }
}

struct xml_span {
    const char *start, *end;
};

struct xml_element {
    struct xml_span attrs, body;
    const char *next;
};

static bool xml_space(char ch)
{
    return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
}

static bool xml_find(struct xml_span parent, const char *name, struct xml_element *out)
{
    size_t len = strlen(name), depth = 0u;
    struct xml_element found = {0};
    for (const char *p = parent.start; p < parent.end;) {
        const char *tag = memchr(p, '<', (size_t)(parent.end - p));
        if (!tag)
            break;
        const char *start = tag + 1u;
        const char *terminator = NULL;
        size_t remaining = (size_t)(parent.end - start);
        if (remaining >= 3u && memcmp(start, "!--", 3u) == 0)
            terminator = "-->";
        else if (remaining >= 8u && memcmp(start, "![CDATA[", 8u) == 0)
            terminator = "]]>";
        else if (remaining && *start == '?')
            terminator = "?>";
        if (terminator) {
            const char *end = strstr(start, terminator);
            if (!end || end + strlen(terminator) > parent.end)
                break;
            p = end + strlen(terminator);
            continue;
        }

        char quote = 0;
        const char *end = start;
        for (; end < parent.end; ++end) {
            if (quote) {
                if (*end == quote)
                    quote = 0;
            } else if (*end == '"' || *end == '\'') {
                quote = *end;
            } else if (*end == '>') {
                break;
            }
        }
        if (end == parent.end)
            break;
        p = end + 1u;
        bool closing = start < end && *start == '/';
        start += closing;
        if ((size_t)(end - start) < len || memcmp(start, name, len) != 0)
            continue;
        const char *attrs = start + len;
        if (attrs < end && !xml_space(*attrs) && *attrs != '/')
            continue;
        if (closing) {
            if (depth && --depth == 0u) {
                found.body.end = tag;
                found.next = p;
                *out = found;
                return true;
            }
        } else {
            bool empty = end > start && end[-1] == '/';
            if (depth == 0u) {
                found.attrs = (struct xml_span){attrs, end - empty};
                found.body = (struct xml_span){p, p};
                if (empty) {
                    found.next = p;
                    *out = found;
                    return true;
                }
            }
            depth += !empty;
        }
    }
    return false;
}

static struct xml_span xml_attr(struct xml_span attrs, const char *name)
{
    size_t len = strlen(name);
    const char *p = attrs.start;
    while (p < attrs.end) {
        while (p < attrs.end && xml_space(*p))
            ++p;
        const char *key = p;
        while (p < attrs.end && !xml_space(*p) && *p != '=')
            ++p;
        bool match = (size_t)(p - key) == len && memcmp(key, name, len) == 0;
        while (p < attrs.end && xml_space(*p))
            ++p;
        if (p == attrs.end || *p++ != '=')
            break;
        while (p < attrs.end && xml_space(*p))
            ++p;
        if (p == attrs.end || (*p != '"' && *p != '\''))
            break;
        char quote = *p++;
        const char *end = memchr(p, quote, (size_t)(attrs.end - p));
        if (!end)
            break;
        if (match)
            return (struct xml_span){p, end};
        p = end + 1u;
    }
    return (struct xml_span){0};
}

static struct xml_span xml_trim(struct xml_span s)
{
    while (s.start < s.end && xml_space(*s.start))
        ++s.start;
    while (s.end > s.start && xml_space(s.end[-1]))
        --s.end;
    return s;
}

static bool xml_i32(struct xml_span s, int32_t *out)
{
    s = xml_trim(s);
    if (s.start == s.end)
        return false;
    const char *digits = s.start + (*s.start == '+' || *s.start == '-');
    if (digits == s.end || *digits < '0' || *digits > '9')
        return false;
    char *end;
    errno = 0;
    intmax_t value = strtoimax(s.start, &end, 10);
    if (end != s.end || errno == ERANGE || value < INT32_MIN || value > INT32_MAX)
        return false;
    *out = (int32_t)value;
    return true;
}

static bool xml_time_written(struct xml_span parent, const char *name)
{
    struct xml_element field;
    if (!xml_find(parent, name, &field))
        return false;
    for (const char *p = field.body.start; p < field.body.end; ++p) {
        if (hex_digit((unsigned char)*p) > 0)
            return true;
    }
    return false;
}

static void *xml_record_grow(void *records, size_t count, size_t *cap, size_t width)
{
    if (count >= INQ_WORLD_SAVE_MAX_RECORDS)
        return NULL;
    if (count < *cap)
        return records;
    size_t next = *cap ? *cap * 2u : 16u;
    if (next > INQ_WORLD_SAVE_MAX_RECORDS)
        next = INQ_WORLD_SAVE_MAX_RECORDS;
    void *grown = realloc(records, next * width);
    if (grown)
        *cap = next;
    return grown;
}

static bool xml_read_journal(struct xml_span main, struct classic_xml_data *x, bool quests)
{
    struct xml_element list, record;
    if (!xml_find(main, quests ? "quests" : "notes", &list))
        return true;
    struct xml_span rest = list.body;
    while (xml_find(rest, quests ? "quest" : "note", &record)) {
        rest.start = record.next;
        bool completed = quests && xml_time_written(record.body, "questTimeCompleted");
        bool failed = quests && xml_time_written(record.body, "questTimeFailed");
        if (!completed && !failed &&
            !xml_time_written(record.body, quests ? "questTimeWritten" : "noteTimeWritten"))
            continue;

        struct xml_span id = xml_attr(record.attrs, "id");
        struct inq_world_quest quest = {.state = completed ? 2u : failed ? 3u : 1u};
        struct inq_world_note note = {0};
        char *key = quests ? quest.id : note.id;
        size_t cap = quests ? sizeof quest.id : sizeof note.id;
        if (!id.start || !xml_unescape(id.start, (size_t)(id.end - id.start), key, cap) || !*key)
            return false;

        if (quests) {
            size_t i = 0u;
            while (i < x->quest_count && strcmp(x->quests[i].id, key) != 0)
                ++i;
            if (i < x->quest_count) {
                if (completed || failed)
                    x->quests[i].state = quest.state;
                continue;
            }
            struct inq_world_quest *grown = xml_record_grow(x->quests, x->quest_count,
                                                           &x->quest_cap, sizeof quest);
            if (!grown)
                return false;
            x->quests = grown;
            x->quests[x->quest_count++] = quest;
        } else {
            size_t i = 0u;
            while (i < x->note_count && strcmp(x->notes[i].id, key) != 0)
                ++i;
            if (i < x->note_count)
                continue;
            struct inq_world_note *grown = xml_record_grow(x->notes, x->note_count,
                                                          &x->note_cap, sizeof note);
            if (!grown)
                return false;
            x->notes = grown;
            x->notes[x->note_count++] = note;
        }
    }
    return true;
}

static const struct inq_world_script_var *find_classic_script_var(
    const struct inq_world_script_var *flags, size_t count, const char *scope, const char *name)
{
    for (size_t i = 0u; i < count; ++i) {
        if (strcmp(flags[i].scope, scope) == 0 && strcmp(flags[i].name, name) == 0)
            return &flags[i];
    }
    return NULL;
}

static bool append_classic_script_var(struct classic_xml_data *x, const char *scope,
                                      const char *name, int32_t value)
{
    size_t scope_len = strlen(scope);
    size_t name_len = strlen(name);
    if (scope_len >= sizeof x->flags[0].scope || name_len >= sizeof x->flags[0].name)
        return false;
    struct inq_world_script_var *grown = xml_record_grow(x->flags, x->flag_count,
                                                         &x->flag_cap, sizeof *x->flags);
    if (!grown)
        return false;
    x->flags = grown;
    struct inq_world_script_var flag = {0};
    memcpy(flag.scope, scope, scope_len + 1u);
    memcpy(flag.name, name, name_len + 1u);
    flag.value = value;
    x->flags[x->flag_count++] = flag;
    return true;
}

static bool xml_read_flags(struct xml_span main, struct classic_xml_data *x)
{
    struct xml_element list, record;
    if (!xml_find(main, "globalVars", &list))
        return true;
    struct xml_span rest = list.body;
    while (xml_find(rest, "gVar", &record)) {
        rest.start = record.next;
        struct xml_span name = xml_attr(record.attrs, "name");
        struct inq_world_script_var flag = {0};
        if (!name.start || !xml_unescape(name.start, (size_t)(name.end - name.start),
                                         flag.name, sizeof flag.name) || !flag.name[0])
            continue;
        if (!xml_i32(record.body, &flag.value) ||
            !append_classic_script_var(x, "", flag.name, flag.value))
            return false;
    }
    return true;
}

static bool xml_read_position(struct xml_span main, struct classic_xml_data *x)
{
    struct xml_element list, player, px, py, dir;
    if (!xml_find(main, "playerCharsInfo", &list) || !xml_find(list.body, "playerChar", &player))
        return true;
    struct xml_span level = xml_attr(player.attrs, "level");
    char name[sizeof x->levelfile];
    if (level.start &&
        (!xml_unescape(level.start, (size_t)(level.end - level.start), name, sizeof name) ||
         !lower_level(x->level_name, sizeof x->level_name, name, strlen(name))))
        return false;

    struct xml_span levelfile = xml_attr(player.attrs, "levelfile");
    if (levelfile.start &&
        (!xml_unescape(levelfile.start, (size_t)(levelfile.end - levelfile.start),
                       name, sizeof name) ||
         strstr(name, "..") ||
         !lower_level(x->levelfile, sizeof x->levelfile, name, strlen(name))))
        return false;

    bool has_x = xml_find(player.body, "pcPosX", &px);
    bool has_y = xml_find(player.body, "pcPosY", &py);
    bool has_dir = xml_find(player.body, "pcPosDir", &dir);
    if ((has_x && !xml_i32(px.body, &x->pos_x)) ||
        (has_y && !xml_i32(py.body, &x->pos_y)) ||
        (has_dir && !xml_i32(dir.body, &x->dir)))
        return false;
    x->dir = (int32_t)((uint32_t)x->dir & 7u);
    x->has_pos = has_x && has_y;
    return true;
}

static bool xml_read_u64_hex(struct xml_span span, uint64_t *out)
{
    struct xml_span trimmed = xml_trim(span);
    if (trimmed.end - trimmed.start != 16)
        return false;
    uint64_t value = 0u;
    for (size_t i = 0u; i < 8u; ++i) {
        int hi = hex_digit((unsigned char)trimmed.start[2u * i]);
        int lo = hex_digit((unsigned char)trimmed.start[2u * i + 1u]);
        if (hi < 0 || lo < 0)
            return false;
        value |= (uint64_t)(hi * 16 + lo) << (8u * i);
    }
    *out = value;
    return true;
}

static bool xml_read_unique_u64_hex(struct xml_span parent, const char *name,
                                    bool required, uint64_t *out)
{
    struct xml_element field, dup;
    if (!xml_find(parent, name, &field))
        return !required;
    if (required && xml_find((struct xml_span){field.next, parent.end}, name, &dup))
        return false;
    return xml_read_u64_hex(field.body, out);
}

static bool xml_decode(const uint8_t *raw, size_t raw_len, bool require_timers,
                       struct classic_xml_data *out)
{
    if (!raw || !out)
        return false;
    char *utf8;
    size_t len;
    if (!utf16le_to_utf8(raw, raw_len, &utf8, &len))
        return false;
    struct classic_xml_data x = {.player_class = INQ_CLASS_PALADIN, .difficulty = 1u};
    struct xml_element root, field;
    bool ok = false;
    int32_t value;
    if (!xml_find((struct xml_span){utf8, utf8 + len}, "main", &root))
        goto done;
    struct xml_span main = root.body;
    if (!xml_find(main, "gameType", &field) || !xml_i32(field.body, &value) || value != 0)
        goto done;
    if (xml_find(main, "playerType", &field)) {
        static const uint8_t classes[] = {
            INQ_CLASS_PRIEST, INQ_CLASS_PALADIN, INQ_CLASS_THIEF, INQ_CLASS_THIEF
        };
        if (!xml_i32(field.body, &value) || value < 0 || value > 3)
            goto done;
        x.player_class = classes[value];
    }
    if (xml_find(main, "gameDifficulty", &field)) {
        if (!xml_i32(field.body, &value) || value < 0 || value > 2)
            goto done;
        x.difficulty = (uint8_t)value;
    }
    if (xml_find(main, "gameShare_Fame", &field) && !xml_i32(field.body, &x.reputation))
        goto done;
    if (!xml_read_unique_u64_hex(main, "misGameTime", require_timers, &x.mis_game_time))
        goto done;
    if (!xml_read_unique_u64_hex(main, "aiActTime", require_timers, &x.ai_act_time))
        goto done;
    ok = xml_read_journal(main, &x, false) && xml_read_journal(main, &x, true) &&
         xml_read_flags(main, &x) && xml_read_position(main, &x);

done:
    free(utf8);
    if (ok)
        *out = x;
    else
        classic_xml_free(&x);
    return ok;
}

static void xml_append_i32(struct bytes *out, const char *name, int32_t value)
{
    char field[96];
    (void)snprintf(field, sizeof field, "<%s>%" PRId32 "</%s>\n", name, value, name);
    xml_append_utf16(out, field);
}

static void xml_append_u64_hex(struct bytes *out, uint64_t value)
{
    char time[17] = {0};
    static const char hex[] = "0123456789ABCDEF";
    for (size_t i = 0u; i < 8u; ++i) {
        uint8_t byte = (uint8_t)(value >> (8u * i));
        time[2u * i] = hex[byte >> 4u];
        time[2u * i + 1u] = hex[byte & 0x0fu];
    }
    xml_append_utf16(out, time);
}

static bool xml_encode(const struct inq_world_save *save, uint64_t mis_game_time,
                       uint64_t ai_act_time, struct bytes *out)
{
    int32_t player_type;
    switch (save->player_class) {
    case INQ_CLASS_PALADIN: player_type = 1; break;
    case INQ_CLASS_PRIEST: player_type = 0; break;
    case INQ_CLASS_THIEF: player_type = 2; break;
    default: return false;
    }

    bytes_le(out, 0xfeffu, 2u);
    xml_append_utf16(out, "<main>\n<Debug_TimerSave>0</Debug_TimerSave>\n");
    xml_append_i32(out, "playerType", player_type);
    xml_append_utf16(out, "<gameType>0</gameType>\n");
    xml_append_i32(out, "gameDifficulty", save->difficulty);
    xml_append_i32(out, "gameShare_Fame", save->reputation);
    xml_append_utf16(out, "<misGameTime>");
    xml_append_u64_hex(out, mis_game_time);
    xml_append_utf16(out, "</misGameTime>\n<aiActTime>");
    xml_append_u64_hex(out, ai_act_time);
    xml_append_utf16(out, "</aiActTime>\n"
                          "<gameActions>\n  </gameActions>\n<notes>\n");
    for (size_t i = 0u; i < save->note_count && !out->failed; ++i) {
        xml_append_utf16(out, "  <note id=\"");
        xml_append_escaped(out, save->notes[i].id);
        xml_append_utf16(out, "\"><noteTimeWritten>0100000000000000</noteTimeWritten></note>\n");
    }
    xml_append_utf16(out, "</notes>\n<quests>\n");
    for (size_t i = 0u; i < save->quest_count && !out->failed; ++i) {
        xml_append_utf16(out, "  <quest id=\"");
        xml_append_escaped(out, save->quests[i].id);
        xml_append_utf16(out, "\"><questTimeWritten>0100000000000000</questTimeWritten>"
                              "<questTimeCompleted>");
        xml_append_utf16(out, save->quests[i].state == 2u ? "0100000000000000" : "0000000000000000");
        xml_append_utf16(out, "</questTimeCompleted><questTimeFailed>");
        xml_append_utf16(out, save->quests[i].state == 3u ? "0100000000000000" :
                                                        "0000000000000000");
        xml_append_utf16(out, "</questTimeFailed></quest>\n");
    }
    xml_append_utf16(out, "</quests>\n<globalVars>\n");
    for (size_t i = 0u; i < save->script_flag_count && !out->failed; ++i) {
        const struct inq_world_script_var *flag = &save->script_flags[i];
        if (flag->scope[0])
            continue;
        xml_append_utf16(out, "  <gVar name=\"");
        xml_append_escaped(out, flag->name);
        char value[32];
        (void)snprintf(value, sizeof value, "\">%" PRId32 "</gVar>\n", flag->value);
        xml_append_utf16(out, value);
    }
    xml_append_utf16(out, "</globalVars>\n<playerCharsInfo>\n  <playerChar fileid=\"0\" level=\"");
    xml_append_escaped(out, save->level_name);
    xml_append_utf16(out, "\" levelfile=\"");
    xml_append_escaped(out, save->level_name);
    size_t level_len = strlen(save->level_name);
    if (level_len < 4u || strcmp(save->level_name + level_len - 4u, "_pri") != 0)
        xml_append_utf16(out, "_pri");
    xml_append_utf16(out, "\">\n");
    xml_append_i32(out, "pcPosX", save->player_x);
    xml_append_i32(out, "pcPosY", save->player_y);
    xml_append_i32(out, "pcPosDir", save->player_dir & 7u);
    xml_append_utf16(out, "  </playerChar>\n</playerCharsInfo>\n</main>\n");
    return !out->failed;
}

static const char *const being_archetypes[INQ_CLASS_COUNT] = {
    [INQ_CLASS_PALADIN] = "player_paladin",
    [INQ_CLASS_PRIEST] = "player_knez",
    [INQ_CLASS_THIEF] = "player_zlodej"
};

enum { CLASSIC_SKILL_COUNT = 33, CLASSIC_DEFAULT_ALIGNMENT = 50 };

static const struct {
    const char *skill_key;
    const char *school_key;
} classic_being_skills[CLASSIC_SKILL_COUNT] = {
    [0] = {"magic_divine", "divine"},
    [1] = {"magic_true_faith", "true_faith"},
    [2] = {"magic_miracles", "miracles"},
    [3] = {"magic_inquisitorial", "inquisitorial"},
    [4] = {"magic_heretical", "heretical"},
    [5] = {"magic_pagan", "pagan"},
    [6] = {"magic_infernal", "infernal"},
    [7] = {"melee", NULL},
    [8] = {"ranged", NULL},
    [9] = {"armor", NULL},
    [10] = {"perception", NULL},
    [11] = {"holy_aura", NULL},
    [12] = {"flagellant", NULL},
    [13] = {"authority", NULL},
    [14] = {"wisdom", NULL},
    [15] = {"alchemy", NULL},
    [16] = {"mana_restore", NULL},
    [17] = {"insight", NULL},
    [18] = {"shield", NULL},
    [19] = {"sturdiness", NULL},
    [20] = {"holy_protection", NULL},
    [21] = {"enemy_estimation", NULL},
    [22] = {"divine_strike", NULL},
    [23] = {"defense", NULL},
    [24] = {"smithing", NULL},
    [25] = {"eloquence", NULL},
    [26] = {"agility", NULL},
    [27] = {"ambush", NULL},
    [28] = {"stealth", NULL},
    [29] = {"stealing", NULL},
    [30] = {"lockpicking", NULL},
    [31] = {"magical_attack", NULL},
    [32] = {"identification", NULL}
};

struct classic_being_extra {
    int32_t skills[CLASSIC_SKILL_COUNT];
    int32_t alignment;
    bool has_alignment;
    uint8_t quickbar[QUICKBAR_SIZE], spell_flags[80];
    uint32_t stance;
    bool has_stance;
};

static bool is_valid_classic_being_flag(const struct inq_world_script_var *flag)
{
    if (flag->value < 0)
        return false;
    if (strcmp(flag->scope, "$player") == 0)
        return flag->value <= 100 && strcmp(flag->name, "alignment") == 0;
    bool school = strcmp(flag->scope, "$ms") == 0;
    if (!school && strcmp(flag->scope, "$skill") != 0)
        return false;
    if (flag->value > (school ? 1 : 99))
        return false;
    for (size_t s = 0u; s < CLASSIC_SKILL_COUNT; ++s) {
        const char *key = school ? classic_being_skills[s].school_key
                                 : classic_being_skills[s].skill_key;
        if (key && strcmp(flag->name, key) == 0)
            return true;
    }
    return false;
}

static const uint8_t equip_encode_slots[INQ_EQUIP_COUNT] = {7, 9, 10, 6, 3, 8, 4, 1, 5, 2};

static enum inq_equip_slot classic_equip_slot(size_t slot)
{
    static const enum inq_equip_slot slots[] = {
        INQ_EQUIP_COUNT, INQ_EQUIP_RING, INQ_EQUIP_RING2, INQ_EQUIP_BOOTS,
        INQ_EQUIP_AMULET, INQ_EQUIP_BELT, INQ_EQUIP_HELM, INQ_EQUIP_ARMOR,
        INQ_EQUIP_GLOVES, INQ_EQUIP_WEAPON, INQ_EQUIP_SHIELD
    };
    return slot < sizeof slots / sizeof slots[0] ? slots[slot] : INQ_EQUIP_COUNT;
}

static const struct {
    const char *id;
    uint8_t mod;
} classic_potions[] = {
    {"LektvarZivota", 0xf5u},
    {"LektvarMany", 0xf6u},
    {"LektvarStaminy", 0xf7u}
};

static const char *disambiguate_classic_item(const char *id, uint8_t mod0)
{
    if (ascii_ieq(id, "Lektvar")) {
        for (size_t i = 0u; i < sizeof classic_potions / sizeof classic_potions[0]; ++i) {
            if (mod0 == classic_potions[i].mod)
                return classic_potions[i].id;
        }
    } else {
        for (size_t i = 0u; i < sizeof classic_potions / sizeof classic_potions[0]; ++i) {
            if (ascii_ieq(id, classic_potions[i].id))
                return classic_potions[i].id;
        }
    }
    return id;
}

static const char *encode_classic_item(const char *id, uint8_t *out_mod0)
{
    for (size_t i = 0u; i < sizeof classic_potions / sizeof classic_potions[0]; ++i) {
        if (ascii_ieq(id, classic_potions[i].id)) {
            *out_mod0 = classic_potions[i].mod;
            return "Lektvar";
        }
    }
    *out_mod0 = 0xffu;
    return id;
}

enum { CLASSIC_MOD_COUNT = 5 };

struct classic_item_mods {
    uint8_t type[CLASSIC_MOD_COUNT];
    int32_t val[CLASSIC_MOD_COUNT];
};

static void classic_default_mods(const char *id, struct classic_item_mods *out)
{
    for (size_t m = 0u; m < CLASSIC_MOD_COUNT; ++m) {
        out->type[m] = 0xffu;
        out->val[m] = 0;
    }
    for (size_t i = 0u; i < sizeof classic_potions / sizeof classic_potions[0]; ++i) {
        if (ascii_ieq(id, classic_potions[i].id)) {
            out->type[0] = classic_potions[i].mod;
            out->val[0] = 1;
            break;
        }
    }
}

static bool classic_read_mods(const uint8_t *tail, struct classic_item_mods *out)
{
    for (size_t m = 0u; m < CLASSIC_MOD_COUNT; ++m) {
        out->type[m] = tail[9u + m * 5u];
        out->val[m] = i32le(tail + 10u + m * 5u);
        if (out->type[m] == 0xffu && out->val[m] != 0)
            return false;
    }
    return true;
}

static bool classic_mods_equal(const struct classic_item_mods *a,
                               const struct classic_item_mods *b)
{
    for (size_t m = 0u; m < CLASSIC_MOD_COUNT; ++m) {
        if (a->type[m] != b->type[m] || a->val[m] != b->val[m])
            return false;
    }
    return true;
}

/* Store r copies at q + 1 and n - r at q, with r < n for a nonempty pool. */
static bool classic_worn_pool_add_exact(uint32_t *n, int32_t *q, uint32_t *r,
                                        int32_t cur_dur)
{
    if (*n == 0u) {
        *n = 1u;
        *q = cur_dur;
        *r = 0u;
        return true;
    }
    if (*n == UINT32_MAX)
        return false;
    if (cur_dur == *q) {
        ++*n;
        return true;
    }
    if (*q < INT32_MAX && cur_dur == *q + 1) {
        ++*n;
        ++*r;
        return true;
    }
    if (*r == 0u && *q > INT32_MIN && cur_dur == *q - 1) {
        *r = *n;
        ++*n;
        --*q;
        return true;
    }
    return false;
}

static bool push_classic_inv(struct inq_world_save *save, const char *id,
                             int32_t cur_dur, int32_t max_dur, bool unid,
                             int8_t bag_x, int8_t bag_y,
                             const struct classic_item_mods *mods,
                             struct classic_item_mods inv_mods[INQ_WORLD_MAX_INVENTORY])
{
    size_t len = strlen(id);
    if (len == 0u || len >= sizeof save->inventory[0].item_id ||
        max_dur < 0 || cur_dur < 0 || cur_dur > max_dur)
        return false;

    size_t index = 0u;
    while (index < save->inventory_count &&
           !ascii_ieq(save->inventory[index].item_id, id))
        ++index;
    bool is_new = index == save->inventory_count;
    struct inq_world_inv_item next = {0};
    if (is_new) {
        if (index >= INQ_WORLD_MAX_INVENTORY)
            return false;
        memcpy(next.item_id, id, len + 1u);
        next.bag_x = bag_x;
        next.bag_y = bag_y;
        next.max_durability = max_dur;
        next.durability = max_dur;
        next.worn_unid_durability = max_dur;
    } else {
        if (!inv_mods || !mods || !classic_mods_equal(&inv_mods[index], mods))
            return false;
        next = save->inventory[index];
        if (next.max_durability != max_dur)
            return false;
    }
    if (next.count == UINT32_MAX)
        return false;

    uint32_t worn_id = next.worn_count - next.worn_unid_count;
    int32_t q_id = worn_id > 0u ? next.durability : max_dur;
    uint32_t r_id = worn_id > 0u ? next.durability_rem : 0u;
    uint32_t worn_unid = next.worn_unid_count;
    int32_t q_unid = worn_unid > 0u ? next.worn_unid_durability : max_dur;
    uint32_t r_unid = worn_unid > 0u ? next.worn_unid_rem : 0u;
    if (max_dur > 0 && cur_dur < max_dur) {
        bool added = unid ? classic_worn_pool_add_exact(&worn_unid, &q_unid, &r_unid, cur_dur)
                          : classic_worn_pool_add_exact(&worn_id, &q_id, &r_id, cur_dur);
        if (!added)
            return false;
    }

    next.worn_count = worn_id + worn_unid;
    next.durability = worn_id > 0u ? q_id : q_unid;
    next.durability_rem = r_id;
    next.worn_unid_count = worn_unid;
    next.worn_unid_durability = q_unid;
    next.worn_unid_rem = r_unid;
    ++next.count;
    next.unidentified_count += unid ? 1u : 0u;
    next.unidentified = next.unidentified_count > 0u;
    save->inventory[index] = next;
    if (is_new) {
        if (inv_mods && mods)
            inv_mods[index] = *mods;
        ++save->inventory_count;
    }
    return true;
}

struct classic_equip_meta {
    int32_t cur_dur;
    int32_t max_dur;
    bool occupied;
    struct classic_item_mods mods;
};

static bool add_classic_item(const uint8_t **pos, const uint8_t *end,
                             struct inq_world_save *save, bool equipped, size_t slot,
                             int8_t bag_x, int8_t bag_y,
                             struct classic_equip_meta equip_meta[INQ_EQUIP_COUNT],
                             struct classic_item_mods inv_mods[INQ_WORLD_MAX_INVENTORY])
{
    const uint8_t *nul = memchr(*pos, 0, (size_t)(end - *pos));
    if (!nul)
        return false;
    const char *id = (const char *)*pos;
    *pos = nul + 1u;
    if (equipped && !id[0])
        return true;
    const uint8_t *tail = *pos;
    if (end - tail < 34)
        return false;
    *pos += 34u;
    id = disambiguate_classic_item(id, tail[9]);
    int32_t cur_dur = i32le(tail);
    int32_t max_dur = i32le(tail + 4u);
    bool unid = (tail[8] & 0x10u) == 0u;
    if (max_dur < 0 || cur_dur < 0 ||
        (cur_dur > max_dur && (max_dur == 0 || cur_dur > 65535)))
        return false;
    if (cur_dur > max_dur)
        cur_dur = max_dur;
    struct classic_item_mods mods;
    if (!classic_read_mods(tail, &mods))
        return false;
    if (!equipped)
        return push_classic_inv(save, id, cur_dur, max_dur, unid, bag_x, bag_y, &mods, inv_mods);

    enum inq_equip_slot equip = classic_equip_slot(slot);
    if (equip == INQ_EQUIP_COUNT || save->equip[equip][0] != '\0' ||
        (slot == 2u && unid))
        return push_classic_inv(save, id, cur_dur, max_dur, unid, -1, -1, &mods, inv_mods);
    if (unid)
        return false;
    size_t len = strlen(id);
    if (len >= sizeof save->equip[equip])
        return false;
    memcpy(save->equip[equip], id, len + 1u);
    if (equip_meta)
        equip_meta[equip] = (struct classic_equip_meta){
            .cur_dur = cur_dur, .max_dur = max_dur, .occupied = true, .mods = mods
        };
    return true;
}

static bool being_inventory_decode(const uint8_t *pos, const uint8_t *end,
                                   struct inq_world_save *save,
                                   struct classic_equip_meta equip_meta[INQ_EQUIP_COUNT],
                                   struct classic_item_mods inv_mods[INQ_WORLD_MAX_INVENTORY],
                                   struct classic_being_extra *extra)
{
    memset(equip_meta, 0, INQ_EQUIP_COUNT * sizeof equip_meta[0]);
    memset(inv_mods, 0, INQ_WORLD_MAX_INVENTORY * sizeof inv_mods[0]);
    if (end - pos < 5)
        return false;
    uint32_t active_set = u32le(pos + 1u);
    save->active_weapon_set = active_set <= 2u ? (uint8_t)active_set : 0u;
    pos += 5u;
    save->inventory_count = 0u;
    memset(save->equip, 0, sizeof save->equip);
    for (size_t slot = 0u; slot < 16u; ++slot) {
        if (!add_classic_item(&pos, end, save, true, slot, -1, -1, equip_meta, inv_mods))
            return false;
    }
    for (size_t hand = 0; hand < 2u; ++hand) {
        size_t slot = INQ_EQUIP_WEAPON + hand;
        memcpy(save->weapon_set_equip[save->active_weapon_set][hand], save->equip[slot],
               sizeof save->equip[slot]);
        save->weapon_set_dur[save->active_weapon_set][hand] = equip_meta[slot].cur_dur;
        save->weapon_set_max_dur[save->active_weapon_set][hand] = equip_meta[slot].max_dur;
    }
    if (end - pos < QUICKBAR_SIZE + 4)
        return false;
    memcpy(extra->quickbar, pos, QUICKBAR_SIZE);
    pos += QUICKBAR_SIZE;
    uint32_t count = u32le(pos);
    pos += 4u;
    if (count > BACKPACK_MAX)
        return false;
    for (uint32_t i = 0u; i < count; ++i) {
        if (end - pos < 8)
            return false;
        uint32_t gx = u32le(pos), gy = u32le(pos + 4u);
        bool valid_cell = gx < 8u && gy < 11u;
        pos += 8u;
        if (!add_classic_item(&pos, end, save, false, 0u,
                              valid_cell ? (int8_t)gx : -1, valid_cell ? (int8_t)gy : -1,
                              NULL, inv_mods))
            return false;
    }
    return true;
}

static void being_name_decode(const uint8_t *pos, const uint8_t *end,
                              struct inq_world_save *save)
{
    size_t used = 0u;
    uint32_t cp;
    while (pos < end && utf16le_read(&pos, end, &cp) && cp != 0u) {
        char scalar[4];
        size_t width = utf8_write(scalar, cp);
        if (width >= sizeof save->player_name - used)
            break;
        memcpy(save->player_name + used, scalar, width);
        used += width;
    }
    save->player_name[used] = '\0';
    if (!used || !inq_world_valid_player_name(save->player_name, sizeof save->player_name))
        snprintf(save->player_name, sizeof save->player_name, "%s",
                 inq_player_class_name(save->player_class));
}

static bool being_decode(const uint8_t *buf, size_t len, struct inq_world_save *save,
                         bool xml_has_pos, struct classic_equip_meta equip_meta[INQ_EQUIP_COUNT],
                         struct classic_item_mods inv_mods[INQ_WORLD_MAX_INVENTORY],
                         struct classic_being_extra *extra)
{
    if (!buf || !save || len < 4u + PROFILE_SIZE || buf[0] != 0x02u || buf[1] != 0x01u)
        return false;
    const uint8_t *end = buf + len;
    const uint8_t *nul = memchr(buf + 2u, 0, len - 2u);
    if (!nul || end - nul < 2 + PROFILE_SIZE || nul[1] != 0x05u)
        return false;
    uint8_t cls = 0u;
    while (cls < INQ_CLASS_COUNT &&
           strcmp((const char *)buf + 2u, being_archetypes[cls]) != 0)
        ++cls;
    if (cls == INQ_CLASS_COUNT)
        return false;
    save->player_class = cls;
    save->gold = 0;
    save->portrait_index = 0u;
    *extra = (struct classic_being_extra){.alignment = CLASSIC_DEFAULT_ALIGNMENT};

    const uint8_t *prof = nul + 2u;
    const uint8_t *pos = prof + PROFILE_SIZE;
    memcpy(extra->spell_flags, prof + 0x90u, sizeof extra->spell_flags);
    int32_t *const stats[] = {&save->str, &save->dex, &save->con, &save->intel, &save->cha};
    for (size_t i = 0u; i < sizeof stats / sizeof stats[0]; ++i) {
        int32_t value = i32le(prof + 0x50u + i * 4u);
        *stats[i] = value < 0 ? 0 : value;
    }
    int32_t level = i32le(prof + 0x74u);
    save->level = level < 1 ? 1 : (level > 99 ? 99 : level);
    save->exp = i32le(prof + 0x78u);
    for (size_t s = 0u; s < CLASSIC_SKILL_COUNT; ++s) {
        uint32_t rank = u32le(prof + 0x0e0u + s * 0x20u);
        extra->skills[s] = rank > 99u ? 99 : (int32_t)rank;
    }
    being_name_decode(prof + PROFILE_NAME, pos, save);

    while (pos < end) {
        uint8_t tag = *pos++;
        size_t width;
        int32_t *value = NULL;
        switch (tag) {
        case 0xff: return true;
        case 0x07: value = &save->hp; width = 4u; break;
        case 0x23: value = &save->mana; width = 4u; break;
        case 0x24: value = &save->stamina; width = 4u; break;
        case 0x03: case 0x26: case 0x27:
        case 0x02: case 0x0a: case 0x0d: case 0x10: case 0x11: case 0x12:
        case 0x15: case 0x18: case 0x1a: case 0x1c: case 0x1d: case 0x1f:
        case 0x20: case 0x28: case 0x29: case 0x2f:
            width = 4u;
            break;
        case 0x04: case 0x09: case 0x0c: case 0x13: case 0x14: case 0x16:
        case 0x2a: case 0x2e:
            width = 1u;
            break;
        case 0x06: case 0x08: case 0x0b: case 0x0e: case 0x19: case 0x1b:
        case 0x1e: case 0x2b:
            width = 8u;
            break;
        case 0x2c: width = 20u; break;
        case 0x2d: width = 132u; break;
        case 0x17: {
            if (end - pos < 4)
                return false;
            uint32_t mode = u32le(pos);
            pos += 4u;
            if (mode != 1u && mode != 2u)
                return false;
            width = (size_t)mode * 8u;
            break;
        }
        case 0x0f:
        case 0x22: {
            if (end - pos < 4)
                return false;
            uint32_t count = u32le(pos);
            pos += 4u;
            if (tag == 0x0fu && count > 1024u)
                return false;
            width = tag == 0x0fu ? (size_t)count * 8u : count;
            break;
        }
        default:
            return false;
        }
        if (width > (size_t)(end - pos))
            return false;
        if (value)
            *value = i32le(pos);
        else if (tag == 0x03u) {
            extra->stance = u32le(pos);
            extra->has_stance = true;
        } else if (tag == 0x26u) {
            int32_t alignment = i32le(pos);
            extra->alignment = alignment < 0 ? 0 : (alignment > 100 ? 100 : alignment);
            extra->has_alignment = true;
        } else if (tag == 0x27u) {
            int32_t gold = i32le(pos);
            save->gold = gold < 0 ? 0 : gold;
        } else if (tag == 0x2eu)
            save->portrait_index = (uint8_t)(pos[0] & 3u);
        else if (tag == 0x17u && !xml_has_pos) {
            save->player_x = i32le(pos + width - 8u);
            save->player_y = i32le(pos + width - 4u);
        } else if (tag == 0x22u &&
                   !being_inventory_decode(pos, pos + width, save, equip_meta, inv_mods, extra))
            return false;
        pos += width;
    }
    return false;
}

static void write_classic_item_tail(struct bytes *b, int32_t cur_dur, int32_t max_dur,
                                    uint8_t flags, const struct classic_item_mods *mods)
{
    bytes_le(b, (uint32_t)cur_dur, 4u);
    bytes_le(b, (uint32_t)max_dur, 4u);
    bytes_le(b, flags, 1u);
    for (size_t m = 0u; m < CLASSIC_MOD_COUNT; ++m) {
        bytes_le(b, mods->type[m], 1u);
        bytes_le(b, (uint32_t)mods->val[m], 4u);
    }
}

static void write_classic_item(struct bytes *b, const char *id, int32_t cur_dur,
                               int32_t max_dur, uint8_t flags,
                               const struct classic_item_mods *mods)
{
    uint8_t unused_mod;
    id = encode_classic_item(id, &unused_mod);
    bytes_add(b, id, strlen(id) + 1u);
    if (id[0])
        write_classic_item_tail(b, cur_dur, max_dur, flags, mods);
}

static void being_inventory_encode(const struct inq_world_save *save,
                                   const struct classic_equip_meta eq[INQ_EQUIP_COUNT],
                                   const struct classic_item_mods inv_mods[INQ_WORLD_MAX_INVENTORY],
                                   const uint8_t quickbar[QUICKBAR_SIZE],
                                   struct bytes *out)
{
    bytes_le(out, 0x22u, 1u);
    size_t length_offset = out->len;
    bytes_le(out, 0u, 4u);
    size_t start = out->len;
    bytes_le(out, 0u, 1u);
    bytes_le(out, save->active_weapon_set, 4u);
    for (size_t slot = 0u; slot < 16u; ++slot) {
        enum inq_equip_slot equip = classic_equip_slot(slot);
        if (equip != INQ_EQUIP_COUNT && equip_encode_slots[equip] == slot &&
            save->equip[equip][0])
            write_classic_item(out, save->equip[equip], eq[equip].cur_dur,
                               eq[equip].max_dur, 0x18u, &eq[equip].mods);
        else
            write_classic_item(out, "", 0, 0, 0x18u, NULL);
    }

    bytes_add(out, quickbar, QUICKBAR_SIZE);
    size_t count_offset = out->len;
    bytes_le(out, 0u, 4u);
    uint32_t k = 0u;
    bool used[88] = {false};
    int32_t placed_cells[INQ_WORLD_MAX_INVENTORY];
    for (size_t i = 0u; i < save->inventory_count; ++i) {
        const struct inq_world_inv_item *item = &save->inventory[i];
        placed_cells[i] = -1;
        if (item->item_id[0] && item->bag_x >= 0 && item->bag_x < 8 &&
            item->bag_y >= 0 && item->bag_y < 11) {
            int32_t cell = item->bag_y * 8 + item->bag_x;
            if (!used[cell]) {
                used[cell] = true;
                placed_cells[i] = cell;
            }
        }
    }
    size_t cursor = 0u;
    for (size_t i = 0u; i < save->inventory_count; ++i) {
        const struct inq_world_inv_item *item = &save->inventory[i];
        if (!item->item_id[0])
            continue;
        uint32_t unid = inq_world_inv_unidentified_count(item);
        uint32_t worn_unid = inq_world_inv_worn_unid_count(item);
        uint32_t worn_id = inq_world_inv_worn_id_count(item);
        int32_t unid_dur = item->worn_unid_count ? item->worn_unid_durability : item->durability;
        uint32_t unid_rem = item->worn_unid_count ? item->worn_unid_rem : 0u;
        for (uint32_t j = 0u; j < item->count; ++j, ++k) {
            if (k == BACKPACK_MAX) {
                out->failed = true;
                return;
            }
            bool unidentified = j < unid;
            uint32_t index = unidentified ? j : j - unid;
            int32_t dur = item->max_durability;
            if (unidentified && index < worn_unid)
                dur = unid_dur + (index < unid_rem);
            else if (!unidentified && index < worn_id)
                dur = item->durability + (index < item->durability_rem);
            uint32_t cell;
            if (j == 0u && placed_cells[i] >= 0) {
                cell = (uint32_t)placed_cells[i];
            } else {
                while (cursor < 88u && used[cursor])
                    ++cursor;
                if (cursor >= 88u) {
                    out->failed = true;
                    return;
                }
                cell = (uint32_t)cursor;
                used[cursor++] = true;
            }
            bytes_le(out, cell % 8u, 4u);
            bytes_le(out, cell / 8u, 4u);
            write_classic_item(out, item->item_id, dur, item->max_durability,
                               unidentified ? 0x08u : 0x18u, &inv_mods[i]);
        }
    }
    bytes_le(out, 0u, 1u);
    if (!out->failed) {
        put_le(out->data + length_offset, (uint32_t)(out->len - start), 4u);
        put_le(out->data + count_offset, k, 4u);
    }
}

static bool being_encode(const struct inq_world_save *save,
                         const struct classic_equip_meta eq[INQ_EQUIP_COUNT],
                         const struct classic_item_mods inv_mods[INQ_WORLD_MAX_INVENTORY],
                         const uint8_t quickbar[QUICKBAR_SIZE],
                         const uint8_t spell_flags[80], uint32_t stance,
                         struct bytes *out)
{
    if (!save || !out || save->player_class >= INQ_CLASS_COUNT ||
        save->inventory_count > INQ_WORLD_MAX_INVENTORY)
        return false;
    const char *archetype = being_archetypes[save->player_class];
    bytes_le(out, 0x02u, 1u);
    bytes_le(out, 0x01u, 1u);
    bytes_add(out, archetype, strlen(archetype) + 1u);
    bytes_le(out, 0x05u, 1u);

    uint8_t *prof = bytes_extend(out, PROFILE_SIZE);
    if (!prof)
        return false;
    memset(prof, 0, PROFILE_SIZE);
    memcpy(prof, archetype, strlen(archetype) + 1u);
    const uint32_t stats[] = {
        (uint32_t)save->str, (uint32_t)save->dex, (uint32_t)save->con,
        (uint32_t)save->intel, (uint32_t)save->cha, 0x40000040u, 180u, 1000u,
        1000u, (uint32_t)save->level, (uint32_t)save->exp
    };
    for (size_t i = 0u; i < sizeof stats / sizeof stats[0]; ++i)
        put_le(prof + 0x50u + i * 4u, stats[i], 4u);
    put_le(prof + 0x8cu, 1000u, 4u);
    memcpy(prof + 0x90u, spell_flags, 80u);
    for (size_t s = 0u; s < CLASSIC_SKILL_COUNT; ++s) {
        const struct inq_world_script_var *skill = find_classic_script_var(
            save->script_flags, save->script_flag_count, "$skill", classic_being_skills[s].skill_key);
        int32_t rank = skill ? skill->value : 0;
        const char *school_key = classic_being_skills[s].school_key;
        if (rank == 0 && school_key) {
            const struct inq_world_script_var *school = find_classic_script_var(
                save->script_flags, save->script_flag_count, "$ms", school_key);
            if (school && school->value == 1)
                rank = 1;
        }
        rank = rank < 0 ? 0 : (rank > 99 ? 99 : rank);
        uint8_t *slot = prof + 0x0e0u + s * 0x20u;
        put_le(slot, (uint32_t)rank, 4u);
        put_le(slot + 0x18u, (s >= 21u && s <= 24u) ? 0u : 2u, 4u);
    }

    struct bytes name = {.data = prof + PROFILE_NAME, .cap = PROFILE_SIZE - PROFILE_NAME};
    const char *p = save->player_name;
    const char *end = memchr(p, 0, sizeof save->player_name);
    if (!end)
        end = p + sizeof save->player_name;
    uint32_t cp;
    while (p < end && utf8_read(&p, end, &cp)) {
        size_t width = cp >= 0x10000u ? 4u : 2u;
        if (name.len + width + 2u > name.cap)
            break;
        utf16_append_scalar(&name, cp);
    }

    bytes_le(out, 0x07u, 1u);
    bytes_le(out, (uint32_t)save->hp, 4u);
    bytes_le(out, 0x23u, 1u);
    bytes_le(out, (uint32_t)save->mana, 4u);
    bytes_le(out, 0x24u, 1u);
    bytes_le(out, (uint32_t)save->stamina, 4u);
    bytes_le(out, 0x17u, 1u);
    bytes_le(out, 1u, 4u);
    bytes_le(out, (uint32_t)save->player_x, 4u);
    bytes_le(out, (uint32_t)save->player_y, 4u);
    bytes_le(out, 0x03u, 1u);
    bytes_le(out, stance, 4u);
    being_inventory_encode(save, eq, inv_mods, quickbar, out);
    const struct inq_world_script_var *alignment = find_classic_script_var(
        save->script_flags, save->script_flag_count, "$player", "alignment");
    bytes_le(out, 0x26u, 1u);
    bytes_le(out, alignment ? (uint32_t)alignment->value : CLASSIC_DEFAULT_ALIGNMENT, 4u);
    bytes_le(out, 0x27u, 1u);
    bytes_le(out, (uint32_t)(save->gold < 0 ? 0 : save->gold), 4u);
    bytes_le(out, 0x2eu, 1u);
    bytes_le(out, (uint8_t)(save->portrait_index & 3u), 1u);
    bytes_le(out, 0xffu, 1u);
    return !out->failed;
}

static void classic_derived_max_vitals(enum inq_player_class cls, int32_t level,
                                       int32_t str, int32_t dex, int32_t con, int32_t intel,
                                       int32_t *out_hp, int32_t *out_sta, int32_t *out_mana)
{
    inq_world_combat_calc_max_vitals(cls, level, str, dex, con, intel,
                                     out_hp, out_sta, out_mana);
}

static bool append_classic_mod_flags(struct classic_xml_data *x, const char *prefix,
                                     const char *key, const char *id,
                                     const struct classic_item_mods *mods)
{
    struct classic_item_mods def;
    classic_default_mods(id, &def);
    for (size_t m = 0u; m < CLASSIC_MOD_COUNT; ++m) {
        if (mods->type[m] == def.type[m] && mods->val[m] == def.val[m])
            continue;
        char tscope[16], vscope[16];
        (void)snprintf(tscope, sizeof tscope, "%s_mt%zu", prefix, m);
        (void)snprintf(vscope, sizeof vscope, "%s_mv%zu", prefix, m);
        if (!append_classic_script_var(x, tscope, key, (int32_t)mods->type[m]) ||
            !append_classic_script_var(x, vscope, key, mods->val[m]))
            return false;
    }
    return true;
}

static bool append_classic_inv_meta_flags(struct classic_xml_data *x,
                                          const struct inq_world_save *save,
                                          const struct classic_equip_meta equip_meta[INQ_EQUIP_COUNT],
                                          const struct classic_item_mods inv_mods[INQ_WORLD_MAX_INVENTORY])
{
    for (size_t i = 0u; i < save->inventory_count; ++i) {
        const struct inq_world_inv_item *item = &save->inventory[i];
        uint32_t unid = inq_world_inv_unidentified_count(item);
        uint32_t worn_id = inq_world_inv_worn_id_count(item);
        uint32_t worn_unid = inq_world_inv_worn_unid_count(item);
        struct classic_item_mods def;
        classic_default_mods(item->item_id, &def);
        bool has_mod_diff = !classic_mods_equal(&inv_mods[i], &def);
        if (unid == 0u && worn_id == 0u && worn_unid == 0u && !has_mod_diff)
            continue;

        char lower[sizeof x->flags[0].name];
        if (!lower_level(lower, sizeof lower, item->item_id, strlen(item->item_id)))
            return false;
        if (unid > 0u &&
            (unid > (uint32_t)INT32_MAX ||
             !append_classic_script_var(x, "$inv_uid", lower, (int32_t)unid)))
            return false;
        if (worn_id > 0u &&
            (!append_classic_script_var(x, "$inv_w", lower, (int32_t)worn_id) ||
             !append_classic_script_var(x, "$inv_dur", lower, item->durability + 1) ||
             (item->durability_rem > 0u &&
              !append_classic_script_var(x, "$inv_dr", lower, (int32_t)item->durability_rem))))
            return false;
        if (worn_unid > 0u &&
            (!append_classic_script_var(x, "$inv_wu", lower, (int32_t)worn_unid) ||
             !append_classic_script_var(x, "$inv_wud", lower, item->worn_unid_durability + 1) ||
             (item->worn_unid_rem > 0u &&
              !append_classic_script_var(x, "$inv_wur", lower, (int32_t)item->worn_unid_rem))))
            return false;
        if (has_mod_diff &&
            !append_classic_mod_flags(x, "$inv", lower, item->item_id, &inv_mods[i]))
            return false;
    }
    for (size_t e = 0u; e < INQ_EQUIP_COUNT; ++e) {
        if (!equip_meta || !equip_meta[e].occupied)
            continue;
        char slot_key[2] = {(char)('0' + (int)e), '\0'};
        if (!append_classic_mod_flags(x, "$eq", slot_key, save->equip[e], &equip_meta[e].mods))
            return false;
        if (equip_meta[e].max_dur > 0 &&
            (!append_classic_script_var(x, "$eq_max", slot_key, equip_meta[e].max_dur) ||
             (equip_meta[e].cur_dur < equip_meta[e].max_dur &&
              !append_classic_script_var(x, "$eq_dur", slot_key, equip_meta[e].cur_dur + 1))))
            return false;
    }
    return true;
}

static bool append_classic_u64_flags(struct classic_xml_data *x, const char *prefix,
                                     uint64_t value)
{
    if (value == 0u)
        return true;
    for (size_t k = 0u; k < 4u; ++k) {
        char name[16];
        (void)snprintf(name, sizeof name, "%s%zu", prefix, k);
        if (!append_classic_script_var(x, "$cl_time", name,
                                       (int32_t)((value >> (16u * k)) & 0xffffu)))
            return false;
    }
    return true;
}

static bool append_classic_being_flag(struct classic_xml_data *x, const char *scope,
                                      const char *name, int32_t value)
{
    return find_classic_script_var(x->flags, x->flag_count, scope, name) ||
           append_classic_script_var(x, scope, name, value);
}

static bool append_classic_being_flags(struct classic_xml_data *x,
                                       const struct classic_being_extra *extra)
{
    const uint8_t *blocks[] = {extra->quickbar, extra->spell_flags};
    const size_t counts[] = {QUICKBAR_SIZE / 2u, 40u};
    const char *scopes[] = {"$cl_qb", "$cl_sp"};
    for (size_t b = 0u; b < 2u; ++b) {
        for (size_t i = 0u; i < counts[b]; ++i) {
            int32_t value = (int32_t)blocks[b][i * 2u] | (int32_t)blocks[b][i * 2u + 1u] << 8;
            char name[32];
            (void)snprintf(name, sizeof name, "%c%zu", b == 0u ? 'q' : 's', i);
            if (value && !append_classic_script_var(x, scopes[b], name, value))
                return false;
        }
    }
    if (extra->has_stance && extra->stance != 2u &&
        (extra->stance > INT32_MAX ||
         !append_classic_script_var(x, "$cl_meta", "stance", (int32_t)extra->stance)))
        return false;
    int32_t alignment = extra->has_alignment ? extra->alignment : CLASSIC_DEFAULT_ALIGNMENT;
    if (!append_classic_being_flag(x, "$player", "alignment", alignment))
        return false;
    for (size_t s = 0u; s < CLASSIC_SKILL_COUNT; ++s) {
        if (extra->skills[s] == 0)
            continue;
        const char *school_key = classic_being_skills[s].school_key;
        if ((school_key && !append_classic_being_flag(x, "$ms", school_key, 1)) ||
            !append_classic_being_flag(x, "$skill", classic_being_skills[s].skill_key,
                                       extra->skills[s]))
            return false;
    }
    return true;
}

enum {
    PLAYED_DELTA_MAX_BYTES = 1u + 63u + 6u,
    PLAYED_MAX_BYTES = 32u + 6u * (1u + 63u + 8u) + 5u * (1u + 63u) + 4u +
                       INQ_WORLD_SAVE_MAX_RECORDS * PLAYED_DELTA_MAX_BYTES + 4u +
                       INQ_WORLD_MAX_NPCS * (124u + 40u + 63u + 40u)
};

static bool valid_played_q16(int64_t q, int32_t px)
{
    if (q < INT64_MIN + 32768LL || q > INT64_MAX - 32768LL)
        return false;
    int64_t rounded = q >= 0 ? (q + 32768LL) / 65536LL : (q - 32768LL) / 65536LL;
    return rounded == (int64_t)px;
}

static bool valid_played_npc(const struct inq_world_npc *n)
{
    return memchr(n->id, 0, sizeof n->id) && memchr(n->vis_name, 0, sizeof n->vis_name) &&
           memchr(n->dialogue, 0, sizeof n->dialogue) && n->combat_state <= INQ_NPC_DEAD &&
           valid_played_q16(n->x_q16, n->x) && valid_played_q16(n->y_q16, n->y) &&
           n->dir < 8u && n->max_hp >= 0 && n->hp >= 0 && n->hp <= n->max_hp &&
           n->chr_index >= -1 && n->level >= 0 && n->level <= 99 &&
           n->attack_min >= 0 && n->attack_max >= n->attack_min &&
           n->min_money >= 0 && n->max_money >= n->min_money &&
           n->armor >= 0 && n->exp_gain >= 0 && n->vis_range >= 0 &&
           (n->map_index == SIZE_MAX || n->map_index < INQ_FMT_MAP_MAX_RECORDS) &&
           (n->dead ? (n->map_index != SIZE_MAX && n->hp == 0 &&
                       n->combat_state == INQ_NPC_DEAD && !n->moving && n->state_ticks == 0u) :
                      (n->combat_state != INQ_NPC_DEAD && !(n->max_hp > 0 && n->hp == 0)));
}

static bool played_npc_consistent(const struct inq_world_save *save, size_t count,
                                  const char *level)
{
    uint8_t deaths[(INQ_FMT_MAP_MAX_RECORDS + 7u) / 8u] = {0};
    uint8_t seen[(INQ_FMT_MAP_MAX_RECORDS + 7u) / 8u] = {0};
    for (size_t i = 0u; i < save->level_delta_count; ++i) {
        const struct inq_world_level_delta *d = &save->level_deltas[i];
        if (d->kind == 4u && strcmp(d->level_name, level) == 0)
            deaths[d->map_index / 8u] |= (uint8_t)(1u << (d->map_index % 8u));
    }
    for (size_t i = 0u; i < count; ++i) {
        const struct inq_world_npc *n = &save->npcs[i];
        if (!valid_played_npc(n))
            return false;
        if (n->map_index == SIZE_MAX)
            continue;
        size_t byte = n->map_index / 8u;
        uint8_t bit = (uint8_t)(1u << (n->map_index % 8u));
        if ((seen[byte] & bit) || ((deaths[byte] & bit) != 0u) != n->dead)
            return false;
        seen[byte] |= bit;
    }
    return true;
}

static bool valid_delta_fields(const struct inq_world_level_delta *d)
{
    return d->kind <= 4u && (d->kind != 4u || d->val != 0u) &&
           d->map_index < INQ_FMT_MAP_MAX_RECORDS;
}

/* Both codecs validate level names in lowercase before comparing keys. */
static int compare_delta(const struct inq_world_level_delta *a,
                         const struct inq_world_level_delta *b)
{
    int level = strcmp(a->level_name, b->level_name);
    if (level != 0)
        return level;
    if (a->kind != b->kind)
        return (int)a->kind - (int)b->kind;
    return (a->map_index > b->map_index) - (a->map_index < b->map_index);
}

static void sift_delta_indices(const struct inq_world_level_delta *deltas,
                               size_t *indices, size_t root, size_t end)
{
    size_t index = indices[root];
    while (root < end / 2u) {
        size_t child = 2u * root + 1u;
        if (child + 1u < end &&
            compare_delta(&deltas[indices[child]], &deltas[indices[child + 1u]]) < 0)
            ++child;
        if (compare_delta(&deltas[index], &deltas[indices[child]]) >= 0)
            break;
        indices[root] = indices[child];
        root = child;
    }
    indices[root] = index;
}

static bool unique_deltas(const struct inq_world_level_delta *deltas, size_t count)
{
    if (count < 2u)
        return true;
    size_t *indices = malloc(count * sizeof *indices);
    if (!indices)
        return false;
    for (size_t i = 0u; i < count; ++i)
        indices[i] = i;
    for (size_t i = count / 2u; i > 0u; --i)
        sift_delta_indices(deltas, indices, i - 1u, count);
    bool unique = true;
    for (size_t end = count - 1u; end > 0u; --end) {
        size_t largest = indices[0];
        indices[0] = indices[end];
        sift_delta_indices(deltas, indices, 0u, end);
        if (compare_delta(&deltas[largest], &deltas[indices[0]]) == 0) {
            unique = false;
            break;
        }
    }
    free(indices);
    return unique;
}

static bool valid_played_item_id(const char *id)
{
    for (size_t i = 0u; i < 64u; ++i) {
        unsigned char c = (unsigned char)id[i];
        if (c == 0u)
            return i == 0u || inq_world_combat_valid_asset_segment(id);
        if (c < 0x21u || c > 0x7eu)
            return false;
    }
    return false;
}

static bool valid_weapon_durability(const char *id, int32_t dur, int32_t max_dur)
{
    return dur >= 0 && dur <= max_dur && (id[0] || max_dur == 0);
}

static bool played_read_string(const uint8_t **pos, const uint8_t *end, char out[64])
{
    const uint8_t *p = *pos;
    if (p == end)
        return false;
    size_t len = *p++;
    if (len >= 64u || len > (size_t)(end - p) || memchr(p, 0, len))
        return false;
    memcpy(out, p, len);
    out[len] = '\0';
    *pos = p + len;
    return true;
}

static bool played_read_npc_string(const uint8_t **pos, const uint8_t *end,
                                   char *out, size_t capacity)
{
    if (*pos == end)
        return false;
    size_t len = *(*pos)++;
    if (len >= capacity || len > (size_t)(end - *pos) || memchr(*pos, 0, len))
        return false;
    memcpy(out, *pos, len);
    out[len] = '\0';
    *pos += len;
    return true;
}

static bool played_decode(const uint8_t *buf, size_t len, struct classic_xml_data *xml,
                          struct inq_world_save *save)
{
    if (len < 32u || memcmp(buf, "INQP", 4u) != 0 || u32le(buf + 4u) != 1u)
        return false;
    uint64_t tick = u64le(buf + 8u), elapsed_ms = classic_elapsed_ms(tick);
    uint64_t base_mis = u64le(buf + 16u), base_ai = u64le(buf + 24u);
    if (xml->mis_game_time != sat_add(base_mis, elapsed_ms) ||
        xml->ai_act_time != sat_add(base_ai, elapsed_ms))
        return false;

    /* Offline has no item.itm: check safe segments and durability; world restore checks
     * mounted item.itm membership and slot/two-handed compatibility. */
    const uint8_t *p = buf + 32u, *end = buf + len;
    for (size_t s = 0u; s < 3u; ++s) {
        for (size_t h = 0u; h < 2u; ++h) {
            char id[64] = {0};
            if (!played_read_string(&p, end, id) || end - p < 8)
                return false;
            int32_t dur = i32le(p), max_dur = i32le(p + 4u);
            p += 8u;
            if (!valid_played_item_id(id) || !valid_weapon_durability(id, dur, max_dur))
                return false;
            if (s == save->active_weapon_set) {
                if (id[0] || max_dur != 0)
                    return false;
                continue;
            }
            memcpy(save->weapon_set_equip[s][h], id, sizeof id);
            save->weapon_set_dur[s][h] = dur;
            save->weapon_set_max_dur[s][h] = max_dur;
        }
    }
    for (size_t i = 0u; i < 5u; ++i) {
        if (!played_read_string(&p, end, save->quick_belt[i]) ||
            !valid_played_item_id(save->quick_belt[i]))
            return false;
    }
    if (end - p < 4)
        return false;
    size_t count = u32le(p);
    p += 4u;
    if (count > INQ_WORLD_SAVE_MAX_RECORDS || count > (size_t)(end - p) / 8u)
        return false;
    if (count != 0u) {
        save->level_deltas = calloc(count, sizeof *save->level_deltas);
        if (!save->level_deltas)
            return false;
    }
    for (size_t i = 0u; i < count; ++i) {
        struct inq_world_level_delta *d = &save->level_deltas[i];
        char level[64];
        if (!played_read_string(&p, end, level) || !level[0] || end - p < 6 ||
            !lower_level(d->level_name, sizeof d->level_name, level, strlen(level)) ||
            strcmp(level, d->level_name) != 0)
            return false;
        d->kind = p[0];
        d->val = p[1];
        d->map_index = u32le(p + 2u);
        p += 6u;
        if (!valid_delta_fields(d))
            return false;
    }
    if (!unique_deltas(save->level_deltas, count) || end - p < 4)
        return false;
    save->level_delta_count = count;
    size_t npc_count = u32le(p);
    p += 4u;
    if (npc_count > INQ_WORLD_MAX_NPCS || npc_count > (size_t)(end - p) / 120u)
        return false;
    if (npc_count && !(save->npcs = calloc(npc_count, sizeof *save->npcs)))
        return false;
    for (size_t i = 0u; i < npc_count; ++i) {
        struct inq_world_npc *n = &save->npcs[i];
        if (end - p < 120)
            return false;
#define NPC_I32(field) do { n->field = i32le(p); p += 4u; } while (0)
#define NPC_U32(field) do { n->field = u32le(p); p += 4u; } while (0)
        NPC_I32(x); NPC_I32(y); NPC_I32(home_x); NPC_I32(home_y);
        n->dir = *p++;
        if (p[0] > 1u || p[2] > 1u || p[3] > 1u)
            return false;
        n->moving = *p++ != 0u; n->combat_state = *p++;
        n->hostile = *p++ != 0u; n->dead = *p++ != 0u;
        NPC_U32(anim_tick); NPC_U32(wait_ticks); NPC_U32(ai_flags);
        NPC_I32(chr_index); NPC_I32(level); NPC_I32(alignment); NPC_I32(hp);
        NPC_I32(max_hp); NPC_I32(attack_min); NPC_I32(attack_max); NPC_I32(armor);
        NPC_I32(exp_gain); NPC_I32(min_money); NPC_I32(max_money); NPC_I32(vis_range);
#undef NPC_I32
#undef NPC_U32
        n->state_ticks = (uint16_t)(p[0] | (uint16_t)p[1] << 8u);
        n->attack_cd = (uint16_t)(p[2] | (uint16_t)p[3] << 8u); p += 4u;
        uint64_t x = u64le(p), y = u64le(p + 8u);
        memcpy(&n->x_q16, &x, sizeof x); memcpy(&n->y_q16, &y, sizeof y); p += 16u;
        uint64_t wp = u64le(p), map = u64le(p + 8u); p += 16u;
        if ((wp != UINT64_MAX && wp >= (uint64_t)SIZE_MAX) ||
            (map != UINT64_MAX && map >= INQ_FMT_MAP_MAX_RECORDS))
            return false;
        n->wp_index = wp == UINT64_MAX ? SIZE_MAX : (size_t)wp;
        n->map_index = map == UINT64_MAX ? SIZE_MAX : (size_t)map;
        if (!played_read_npc_string(&p, end, n->id, sizeof n->id) ||
            !played_read_npc_string(&p, end, n->vis_name, sizeof n->vis_name) ||
            !played_read_npc_string(&p, end, n->dialogue, sizeof n->dialogue) ||
            !valid_played_npc(n))
            return false;
    }
    if (p != end)
        return false;
    save->npc_count = npc_count;
    save->tick = tick;
    xml->mis_game_time = base_mis;
    xml->ai_act_time = base_ai;
    return true;
}

bool inq_classic_save_import_buf(const uint8_t *dpk_buf, size_t dpk_len,
                                 const uint8_t *info_buf, size_t info_len,
                                 struct inq_world_save *out_save, struct inq_save_meta *out_meta)
{
    struct inq_classic_info info = {0};
    const char *const targets[] = {"main_save_data.dat", "being_0.stt", "inq_played.dat"};
    struct drpk_record rec[3];
    if (!dpk_buf || !out_save ||
        (info_buf ? !inq_classic_info_decode(info_buf, info_len, &info) : info_len != 0u) ||
        !drpk_lookup(dpk_buf, dpk_len, targets, 3u, rec) ||
        rec[0].offset == 0u || rec[0].unpacked == 0u ||
        rec[1].offset == 0u || rec[1].unpacked == 0u || rec[2].unpacked > PLAYED_MAX_BYTES)
        return false;

    struct classic_xml_data xml = {0};
    struct inq_world_save tmp = {0};
    struct classic_equip_meta equip_meta[INQ_EQUIP_COUNT] = {0};
    struct classic_item_mods inv_mods[INQ_WORLD_MAX_INVENTORY] = {0};
    struct classic_being_extra extra;
    uint8_t *xml_buf = drpk_unpack(dpk_buf, &rec[0]);
    uint8_t *being_buf = drpk_unpack(dpk_buf, &rec[1]);
    bool ok = xml_buf && being_buf &&
              xml_decode(xml_buf, rec[0].unpacked, rec[2].offset != 0u, &xml) &&
              being_decode(being_buf, rec[1].unpacked, &tmp, xml.has_pos, equip_meta, inv_mods,
                           &extra);
    free(xml_buf);
    free(being_buf);
    if (ok && rec[2].offset != 0u) {
        uint8_t *played = drpk_unpack(dpk_buf, &rec[2]);
        ok = played && played_decode(played, rec[2].unpacked, &xml, &tmp);
        free(played);
    }

    const char *level = xml.level_name[0] ? xml.level_name : info.level_name;
    ok = ok && level[0] &&
         lower_level(tmp.level_name, sizeof tmp.level_name, level, strlen(level)) &&
         inq_world_valid_level_name(tmp.level_name, sizeof tmp.level_name) &&
         played_npc_consistent(&tmp, tmp.npc_count, tmp.level_name);
    if (ok) {
        char level_sta[sizeof "level_.sta" + sizeof tmp.level_name];
        char primary_sta[sizeof "level__pri.sta" + sizeof tmp.level_name];
        char levelfile_sta[sizeof "level_.sta" + sizeof xml.levelfile];
        (void)snprintf(level_sta, sizeof level_sta, "level_%s.sta", tmp.level_name);
        (void)snprintf(primary_sta, sizeof primary_sta, "level_%s_pri.sta", tmp.level_name);
        (void)snprintf(levelfile_sta, sizeof levelfile_sta, "level_%s.sta", xml.levelfile);
        ok = valid_classic_sta_entry(dpk_buf, dpk_len, "level_.sta") &&
             valid_classic_sta_entry(dpk_buf, dpk_len, level_sta) &&
             valid_classic_sta_entry(dpk_buf, dpk_len, primary_sta) &&
             (strcmp(levelfile_sta, "level_.sta") == 0 ||
              strcmp(levelfile_sta, level_sta) == 0 ||
              strcmp(levelfile_sta, primary_sta) == 0 ||
              valid_classic_sta_entry(dpk_buf, dpk_len, levelfile_sta));
    }
    ok = ok && append_classic_being_flags(&xml, &extra) &&
         append_classic_inv_meta_flags(&xml, &tmp, equip_meta, inv_mods) &&
         append_classic_u64_flags(&xml, "mis", xml.mis_game_time) &&
         append_classic_u64_flags(&xml, "ai", xml.ai_act_time);
    if (!ok) {
        classic_xml_free(&xml);
        inq_world_save_free(&tmp);
        return false;
    }

    tmp.difficulty = xml.difficulty;
    tmp.reputation = xml.reputation;
    if (xml.has_pos) {
        tmp.player_x = xml.pos_x;
        tmp.player_y = xml.pos_y;
        tmp.player_dir = (uint8_t)xml.dir;
    }
    tmp.player_x_q16 = (int64_t)tmp.player_x * INT64_C(65536);
    tmp.player_y_q16 = (int64_t)tmp.player_y * INT64_C(65536);
    tmp.active_npc_index = -1;
    tmp.pending_kind = INQ_INTERACT_NONE;
    tmp.pending_index = -1;
    tmp.combat_rng = 1u;

    tmp.hp = tmp.hp < 0 ? 0 : tmp.hp;
    tmp.stamina = tmp.stamina < 0 ? 0 : tmp.stamina;
    tmp.mana = tmp.mana < 0 ? 0 : tmp.mana;
    int32_t drv_hp, drv_sta, drv_mana;
    classic_derived_max_vitals((enum inq_player_class)tmp.player_class, tmp.level,
                               tmp.str, tmp.dex, tmp.con, tmp.intel, &drv_hp, &drv_sta, &drv_mana);
    tmp.max_hp = tmp.hp > drv_hp ? tmp.hp : drv_hp;
    tmp.max_stamina = tmp.stamina > drv_sta ? tmp.stamina : drv_sta;
    tmp.max_mana = tmp.mana > drv_mana ? tmp.mana : drv_mana;

    tmp.quests = xml.quests;
    tmp.quest_count = xml.quest_count;
    tmp.notes = xml.notes;
    tmp.note_count = xml.note_count;
    tmp.script_flags = xml.flags;
    tmp.script_flag_count = xml.flag_count;
    xml.quests = NULL;
    xml.notes = NULL;
    xml.flags = NULL;

    inq_world_save_free(out_save);
    *out_save = tmp;
    if (out_meta) {
        *out_meta = (struct inq_save_meta){
            .mode = INQ_SAVE_MODE_CLASSIC,
            .saved_unix_sec = info.saved_unix_sec,
            .player_class = tmp.player_class,
            .lang = INQ_LANG_EN,
            .level = tmp.level,
            .hp = tmp.hp,
            .max_hp = tmp.max_hp,
            .gold = tmp.gold,
            .tick = tmp.tick,
        };
        memcpy(out_meta->label, tmp.player_name, sizeof tmp.player_name);
        memcpy(out_meta->level_name, tmp.level_name, sizeof tmp.level_name);
    }
    return true;
}

static bool classic_inv_meta_flag_matches(const struct inq_world_save *save,
                                          const struct inq_world_script_var *flag)
{
    static const char *const scopes[] = {
        "$inv_uid", "$inv_w", "$inv_dur", "$inv_dr", "$inv_wu", "$inv_wud", "$inv_wur"
    };
    size_t key = 0u;
    while (key < sizeof scopes / sizeof scopes[0] && strcmp(scopes[key], flag->scope) != 0)
        ++key;
    if (key == sizeof scopes / sizeof scopes[0] || flag->value < 0)
        return false;
    if (flag->value == 0)
        return true;

    size_t i = 0u;
    while (i < save->inventory_count && !ascii_ieq(save->inventory[i].item_id, flag->name))
        ++i;
    if (i == save->inventory_count)
        return false;

    const struct inq_world_inv_item *item = &save->inventory[i];
    uint32_t unid = inq_world_inv_unidentified_count(item);
    uint32_t worn_id = inq_world_inv_worn_id_count(item);
    uint32_t worn_unid = inq_world_inv_worn_unid_count(item);
    int32_t unid_dur = item->worn_unid_count ? item->worn_unid_durability : item->durability;
    uint32_t unid_rem = item->worn_unid_count ? item->worn_unid_rem : 0u;
    const int64_t values[] = {
        unid,
        worn_id,
        worn_id > 0u ? (int64_t)item->durability + 1 : 0,
        worn_id > 0u ? item->durability_rem : 0u,
        worn_unid,
        worn_unid > 0u ? (int64_t)unid_dur + 1 : 0,
        worn_unid > 0u ? unid_rem : 0u,
    };
    return flag->value == values[key];
}

static bool parse_classic_equip_meta(const struct inq_world_save *save,
                                     struct classic_equip_meta eq[INQ_EQUIP_COUNT])
{
    memset(eq, 0, INQ_EQUIP_COUNT * sizeof eq[0]);
    bool seen_dur[INQ_EQUIP_COUNT] = {0}, seen_max[INQ_EQUIP_COUNT] = {0};
    int32_t raw_dur[INQ_EQUIP_COUNT] = {0}, raw_max[INQ_EQUIP_COUNT] = {0};
    for (size_t i = 0u; i < save->script_flag_count; ++i) {
        const struct inq_world_script_var *flag = &save->script_flags[i];
        bool is_dur = strcmp(flag->scope, "$eq_dur") == 0;
        bool is_max = strcmp(flag->scope, "$eq_max") == 0;
        if (!is_dur && !is_max)
            continue;
        if (!memchr(flag->name, 0, sizeof flag->name) ||
            flag->name[0] < '0' || flag->name[0] >= '0' + (int)INQ_EQUIP_COUNT ||
            flag->name[1] != '\0' || flag->value < 0)
            return false;
        size_t slot = (size_t)(flag->name[0] - '0');
        if (is_dur) {
            if (seen_dur[slot])
                return false;
            seen_dur[slot] = true;
            raw_dur[slot] = flag->value;
        } else {
            if (seen_max[slot])
                return false;
            seen_max[slot] = true;
            raw_max[slot] = flag->value;
        }
    }

    size_t aset = save->active_weapon_set;
    for (size_t hand = 0u; hand < 2u; ++hand) {
        size_t slot = INQ_EQUIP_WEAPON + hand;
        int32_t ws_max = save->weapon_set_max_dur[aset][hand];
        int32_t ws_dur = save->weapon_set_dur[aset][hand];
        if (!save->equip[slot][0] || !save->weapon_set_equip[aset][hand][0] ||
            strcmp(save->equip[slot], save->weapon_set_equip[aset][hand]) != 0)
            continue;
        if (seen_max[slot]) {
            if (raw_max[slot] != ws_max)
                return false;
        } else {
            if (ws_max > 0)
                raw_max[slot] = ws_max;
            else if (seen_dur[slot] && raw_dur[slot] > 0)
                return false;
        }
        if (seen_dur[slot]) {
            if (ws_max == 0) {
                if (raw_dur[slot] != 0)
                    return false;
            } else if ((raw_dur[slot] > 0 ? raw_dur[slot] - 1 : ws_max) != ws_dur) {
                return false;
            }
        } else if (ws_max > 0 && ws_dur < ws_max) {
            raw_dur[slot] = ws_dur + 1;
        }
    }

    for (size_t slot = 0u; slot < INQ_EQUIP_COUNT; ++slot) {
        if (!save->equip[slot][0]) {
            if (raw_dur[slot] > 0 || raw_max[slot] > 0)
                return false;
        } else if (raw_dur[slot] > 0) {
            if (raw_max[slot] <= 0 || raw_dur[slot] - 1 >= raw_max[slot])
                return false;
            eq[slot] = (struct classic_equip_meta){
                .cur_dur = raw_dur[slot] - 1, .max_dur = raw_max[slot], .occupied = true
            };
        } else {
            eq[slot] = (struct classic_equip_meta){
                .cur_dur = raw_max[slot], .max_dur = raw_max[slot], .occupied = true
            };
        }
    }
    return true;
}

static bool parse_classic_mod_scope(const char *scope, bool *is_equip,
                                    bool *is_val, size_t *mod_idx)
{
    const char *rest;
    if (strncmp(scope, "$eq_", 4u) == 0) {
        *is_equip = true;
        rest = scope + 4u;
    } else if (strncmp(scope, "$inv_", 5u) == 0) {
        *is_equip = false;
        rest = scope + 5u;
    } else {
        return false;
    }

    if (rest[0] != 'm' || (rest[1] != 't' && rest[1] != 'v') ||
        rest[2] < '0' || rest[2] >= '0' + CLASSIC_MOD_COUNT || rest[3] != '\0')
        return false;
    *is_val = rest[1] == 'v';
    *mod_idx = (size_t)(rest[2] - '0');
    return true;
}

static bool valid_classic_item_mods(const char *id, const struct classic_item_mods *mods,
                                    const bool seen_mt[CLASSIC_MOD_COUNT],
                                    const bool seen_mv[CLASSIC_MOD_COUNT])
{
    for (size_t m = 0u; m < CLASSIC_MOD_COUNT; ++m) {
        if (seen_mt[m] != seen_mv[m] || (mods->type[m] == 0xffu && mods->val[m] != 0))
            return false;
    }
    uint8_t pot_mod;
    (void)encode_classic_item(id, &pot_mod);
    return pot_mod == 0xffu || mods->type[0] == pot_mod;
}

static bool parse_classic_item_mods(const struct inq_world_save *save,
                                    struct classic_equip_meta eq[INQ_EQUIP_COUNT],
                                    struct classic_item_mods inv_mods[INQ_WORLD_MAX_INVENTORY])
{
    for (size_t e = 0u; e < INQ_EQUIP_COUNT; ++e)
        classic_default_mods(save->equip[e], &eq[e].mods);
    for (size_t i = 0u; i < save->inventory_count; ++i)
        classic_default_mods(save->inventory[i].item_id, &inv_mods[i]);

    bool seen_eq_mt[INQ_EQUIP_COUNT][CLASSIC_MOD_COUNT] = {0};
    bool seen_eq_mv[INQ_EQUIP_COUNT][CLASSIC_MOD_COUNT] = {0};
    bool seen_inv_mt[INQ_WORLD_MAX_INVENTORY][CLASSIC_MOD_COUNT] = {0};
    bool seen_inv_mv[INQ_WORLD_MAX_INVENTORY][CLASSIC_MOD_COUNT] = {0};
    for (size_t i = 0u; i < save->script_flag_count; ++i) {
        const struct inq_world_script_var *flag = &save->script_flags[i];
        bool is_equip, is_val;
        size_t m;
        if (!parse_classic_mod_scope(flag->scope, &is_equip, &is_val, &m))
            continue;

        struct classic_item_mods *mods;
        bool *seen;
        if (is_equip) {
            if (flag->name[0] < '0' || flag->name[0] >= '0' + (int)INQ_EQUIP_COUNT ||
                flag->name[1] != '\0')
                return false;
            size_t slot = (size_t)(flag->name[0] - '0');
            if (!save->equip[slot][0])
                return false;
            mods = &eq[slot].mods;
            seen = is_val ? &seen_eq_mv[slot][m] : &seen_eq_mt[slot][m];
        } else {
            size_t idx = 0u;
            while (idx < save->inventory_count &&
                   !ascii_ieq(save->inventory[idx].item_id, flag->name))
                ++idx;
            if (idx == save->inventory_count)
                return false;
            mods = &inv_mods[idx];
            seen = is_val ? &seen_inv_mv[idx][m] : &seen_inv_mt[idx][m];
        }

        if (*seen || (!is_val && (flag->value < 0 || flag->value > 255)))
            return false;
        *seen = true;
        if (is_val)
            mods->val[m] = flag->value;
        else
            mods->type[m] = (uint8_t)flag->value;
    }

    for (size_t e = 0u; e < INQ_EQUIP_COUNT; ++e) {
        if (eq[e].occupied &&
            !valid_classic_item_mods(save->equip[e], &eq[e].mods, seen_eq_mt[e], seen_eq_mv[e]))
            return false;
    }
    for (size_t i = 0u; i < save->inventory_count; ++i) {
        if (!valid_classic_item_mods(save->inventory[i].item_id, &inv_mods[i],
                                     seen_inv_mt[i], seen_inv_mv[i]))
            return false;
    }
    return true;
}

static bool parse_classic_binary_flags(const struct inq_world_save *save,
                                       uint8_t quickbar[QUICKBAR_SIZE],
                                       uint8_t spells[80], uint32_t *stance)
{
    bool seen_q[31] = {0}, seen_s[40] = {0}, seen_stance = false;
    memset(quickbar, 0, QUICKBAR_SIZE);
    memset(spells, 0, 80u);
    *stance = 2u;
    for (size_t i = 0u; i < save->script_flag_count; ++i) {
        const struct inq_world_script_var *flag = &save->script_flags[i];
        if (strcmp(flag->scope, "$cl_meta") == 0) {
            if (seen_stance || strcmp(flag->name, "stance") != 0 || flag->value < 0)
                return false;
            seen_stance = true;
            *stance = (uint32_t)flag->value;
        } else if (strcmp(flag->scope, "$cl_qb") == 0 || strcmp(flag->scope, "$cl_sp") == 0) {
            bool qb = strcmp(flag->scope, "$cl_qb") == 0;
            size_t count = qb ? 31u : 40u;
            bool *seen = qb ? seen_q : seen_s;
            uint8_t *block = qb ? quickbar : spells;
            if (flag->value < 0 || flag->value > 0xffff)
                return false;
            size_t k;
            for (k = 0u; k < count; ++k) {
                char name[8];
                (void)snprintf(name, sizeof name, "%c%zu", qb ? 'q' : 's', k);
                if (strcmp(flag->name, name) == 0)
                    break;
            }
            if (k == count || seen[k])
                return false;
            seen[k] = true;
            put_le(block + k * 2u, (uint32_t)flag->value, 2u);
        }
    }
    return true;
}

static bool parse_classic_time_flags(const struct inq_world_save *save,
                                     uint64_t *out_mis, uint64_t *out_ai)
{
    *out_mis = 0u;
    *out_ai = 0u;
    bool seen_mis[4] = {0}, seen_ai[4] = {0};
    uint64_t mis = 0u, ai = 0u;
    for (size_t i = 0u; i < save->script_flag_count; ++i) {
        const struct inq_world_script_var *flag = &save->script_flags[i];
        if (strcmp(flag->scope, "$cl_time") != 0)
            continue;
        if (flag->value < 0 || flag->value > 0xffff)
            return false;
        if (strncmp(flag->name, "mis", 3u) == 0 &&
            flag->name[3] >= '0' && flag->name[3] <= '3' && flag->name[4] == '\0') {
            size_t k = (size_t)(flag->name[3] - '0');
            if (seen_mis[k])
                return false;
            seen_mis[k] = true;
            mis |= (uint64_t)(uint32_t)flag->value << (16u * k);
        } else if (strncmp(flag->name, "ai", 2u) == 0 &&
                   flag->name[2] >= '0' && flag->name[2] <= '3' && flag->name[3] == '\0') {
            size_t k = (size_t)(flag->name[2] - '0');
            if (seen_ai[k])
                return false;
            seen_ai[k] = true;
            ai |= (uint64_t)(uint32_t)flag->value << (16u * k);
        } else {
            return false;
        }
    }
    for (size_t k = 0u; k < 4u; ++k) {
        if (seen_mis[k] != seen_mis[0] || seen_ai[k] != seen_ai[0])
            return false;
    }
    *out_mis = mis;
    *out_ai = ai;
    return true;
}

static bool merge_played_deltas(const struct inq_world_save *save, const char *level,
                                struct inq_world_level_delta *deltas, size_t *out_count)
{
    uint8_t deaths[(INQ_FMT_MAP_MAX_RECORDS + 7u) / 8u] = {0};
    uint8_t seen_npcs[(INQ_FMT_MAP_MAX_RECORDS + 7u) / 8u] = {0};
    size_t count = save->level_delta_count;
    for (size_t i = 0u; i < count; ++i) {
        const struct inq_world_level_delta *src = &save->level_deltas[i];
        struct inq_world_level_delta *d = &deltas[i];
        const char *nul = memchr(src->level_name, 0, sizeof src->level_name);
        *d = *src;
        if (!nul || nul == src->level_name || !valid_delta_fields(d) ||
            !lower_level(d->level_name, sizeof d->level_name, src->level_name,
                         (size_t)(nul - src->level_name)))
            return false;
        if (d->kind == 4u && strcmp(d->level_name, level) == 0)
            deaths[d->map_index / 8u] |= (uint8_t)(1u << (d->map_index % 8u));
    }
    if (!unique_deltas(deltas, count))
        return false;

    for (size_t i = 0u; i < save->npc_count; ++i) {
        const struct inq_world_npc *npc = &save->npcs[i];
        size_t mi = npc->map_index;
        if (!valid_played_npc(npc))
            return false;
        if (mi == SIZE_MAX)
            continue;
        uint8_t bit = (uint8_t)(1u << (mi % 8u));
        if (seen_npcs[mi / 8u] & bit)
            return false;
        seen_npcs[mi / 8u] |= bit;
        if (!npc->dead)
            continue;
        if (deaths[mi / 8u] & bit)
            continue;
        if (count == INQ_WORLD_SAVE_MAX_RECORDS)
            return false;
        deaths[mi / 8u] |= bit;
        deltas[count] = (struct inq_world_level_delta){.kind = 4u, .map_index = mi, .val = 1u};
        memcpy(deltas[count].level_name, level, strlen(level) + 1u);
        ++count;
    }
    /* save->npcs is the active snapshot roster, not the full map table; death deltas
       are range-checked against INQ_FMT_MAP_MAX_RECORDS and matched on world restore. */
    for (size_t i = 0u; i < save->npc_count; ++i) {
        const struct inq_world_npc *npc = &save->npcs[i];
        size_t mi = npc->map_index;
        if (!npc->dead && mi < INQ_FMT_MAP_MAX_RECORDS &&
            (deaths[mi / 8u] & (1u << (mi % 8u))))
            return false;
    }
    *out_count = count;
    return true;
}

static void played_write_string(struct bytes *out, const char *id)
{
    size_t len = strlen(id);
    bytes_le(out, (uint32_t)len, 1u);
    bytes_add(out, id, len);
}

static bool played_encode(const struct inq_world_save *save, const char *level,
                          uint64_t base_mis, uint64_t base_ai, struct bytes *out)
{
    bool present = save->tick != 0u || save->npc_count != 0u;
    for (size_t s = 0u; s < 3u; ++s) {
        for (size_t h = 0u; h < 2u; ++h) {
            const char *id = save->weapon_set_equip[s][h];
            if (!valid_played_item_id(id) ||
                !valid_weapon_durability(id, save->weapon_set_dur[s][h],
                                         save->weapon_set_max_dur[s][h]))
                return false;
            if (!id[0])
                continue;
            if (s != save->active_weapon_set)
                present = true;
            else if (strcmp(id, save->equip[INQ_EQUIP_WEAPON + h]) != 0)
                return false;
        }
    }
    for (size_t i = 0u; i < 5u; ++i) {
        if (!valid_played_item_id(save->quick_belt[i]))
            return false;
        present = present || save->quick_belt[i][0];
    }

    size_t cap = save->level_delta_count + save->npc_count;
    if (cap > INQ_WORLD_SAVE_MAX_RECORDS)
        cap = INQ_WORLD_SAVE_MAX_RECORDS;
    struct inq_world_level_delta *deltas = cap ? malloc(cap * sizeof *deltas) : NULL;
    size_t count = 0u;
    if ((cap && !deltas) || !merge_played_deltas(save, level, deltas, &count)) {
        free(deltas);
        return false;
    }
    if (!present && count == 0u) {
        free(deltas);
        return true;
    }

    bytes_add(out, "INQP", 4u);
    bytes_le(out, 1u, 4u);
    bytes_u64(out, save->tick);
    bytes_u64(out, base_mis);
    bytes_u64(out, base_ai);
    for (size_t s = 0u; s < 3u; ++s) {
        for (size_t h = 0u; h < 2u; ++h) {
            if (s == save->active_weapon_set) {
                bytes_add(out, NULL, 9u);
                continue;
            }
            played_write_string(out, save->weapon_set_equip[s][h]);
            bytes_le(out, (uint32_t)save->weapon_set_dur[s][h], 4u);
            bytes_le(out, (uint32_t)save->weapon_set_max_dur[s][h], 4u);
        }
    }
    for (size_t i = 0u; i < 5u; ++i)
        played_write_string(out, save->quick_belt[i]);
    bytes_le(out, (uint32_t)count, 4u);
    for (size_t i = 0u; i < count; ++i) {
        const struct inq_world_level_delta *d = &deltas[i];
        played_write_string(out, d->level_name);
        bytes_le(out, d->kind, 1u);
        bytes_le(out, d->val, 1u);
        bytes_le(out, (uint32_t)d->map_index, 4u);
    }
    bytes_le(out, (uint32_t)save->npc_count, 4u);
    for (size_t i = 0u; i < save->npc_count; ++i) {
        const struct inq_world_npc *n = &save->npcs[i];
#define NPC_WRITE32(field) bytes_le(out, (uint32_t)n->field, 4u)
        NPC_WRITE32(x); NPC_WRITE32(y); NPC_WRITE32(home_x); NPC_WRITE32(home_y);
        bytes_le(out, n->dir, 1u); bytes_le(out, n->moving ? 1u : 0u, 1u);
        bytes_le(out, n->combat_state, 1u); bytes_le(out, n->hostile ? 1u : 0u, 1u);
        bytes_le(out, n->dead ? 1u : 0u, 1u);
        NPC_WRITE32(anim_tick); NPC_WRITE32(wait_ticks); NPC_WRITE32(ai_flags);
        NPC_WRITE32(chr_index); NPC_WRITE32(level); NPC_WRITE32(alignment); NPC_WRITE32(hp);
        NPC_WRITE32(max_hp); NPC_WRITE32(attack_min); NPC_WRITE32(attack_max); NPC_WRITE32(armor);
        NPC_WRITE32(exp_gain); NPC_WRITE32(min_money); NPC_WRITE32(max_money); NPC_WRITE32(vis_range);
#undef NPC_WRITE32
        bytes_le(out, n->state_ticks, 2u); bytes_le(out, n->attack_cd, 2u);
        bytes_u64(out, (uint64_t)n->x_q16); bytes_u64(out, (uint64_t)n->y_q16);
        bytes_u64(out, n->wp_index == SIZE_MAX ? UINT64_MAX : (uint64_t)n->wp_index);
        bytes_u64(out, n->map_index == SIZE_MAX ? UINT64_MAX : (uint64_t)n->map_index);
        played_write_string(out, n->id); played_write_string(out, n->vis_name);
        played_write_string(out, n->dialogue);
    }
    free(deltas);
    return !out->failed;
}

bool inq_classic_save_export_buf(const struct inq_world_save *save,
                                 const struct inq_save_meta *meta, uint8_t **out_dpk_buf,
                                 size_t *out_dpk_len, uint8_t out_info[INQ_CLASSIC_INFO_SIZE])
{
    if (!save || !out_dpk_buf || !out_dpk_len || !out_info ||
        (meta && (meta->mode != INQ_SAVE_MODE_CLASSIC || meta->player_class != save->player_class)) ||
        save->player_class >= INQ_CLASS_COUNT || save->difficulty > 2u ||
        save->level < 1 || save->level > 99 ||
        save->hp < 0 || save->stamina < 0 || save->mana < 0 ||
        save->max_hp < save->hp || save->max_stamina < save->stamina ||
        save->max_mana < save->mana ||
        save->active_weapon_set >= 3u ||
        save->level_delta_count > INQ_WORLD_SAVE_MAX_RECORDS ||
        (save->level_delta_count > 0u && !save->level_deltas) ||
        save->npc_count > INQ_WORLD_MAX_NPCS || (save->npc_count > 0u && !save->npcs) ||
        save->inventory_count > INQ_WORLD_MAX_INVENTORY ||
        (save->quest_count > 0u && !save->quests) ||
        save->quest_count > INQ_WORLD_SAVE_MAX_RECORDS ||
        (save->note_count > 0u && !save->notes) ||
        save->note_count > INQ_WORLD_SAVE_MAX_RECORDS ||
        (save->script_flag_count > 0u && !save->script_flags) ||
        save->script_flag_count > INQ_WORLD_SAVE_MAX_RECORDS ||
        !inq_world_valid_level_name(save->level_name, sizeof save->level_name) ||
        !inq_world_valid_player_name(save->player_name, sizeof save->player_name))
        return false;

    if (save->attack_cd != 0 || save->hit_ticks != 0 ||
        save->buff_bless_ticks != 0u || save->buff_shield_ticks != 0u ||
        save->buff_fire_ticks != 0u || save->player_moving || save->has_target ||
        save->path_count != 0u || save->pending_kind != INQ_INTERACT_NONE)
        return false;
    for (size_t i = 0u; i < INQ_WORLD_MAX_PROJS; ++i) {
        if (save->projs[i].active)
            return false;
    }

    int32_t drv_hp, drv_sta, drv_mana;
    classic_derived_max_vitals((enum inq_player_class)save->player_class, save->level,
                               save->str, save->dex, save->con, save->intel,
                               &drv_hp, &drv_sta, &drv_mana);
    if (save->max_hp != (save->hp > drv_hp ? save->hp : drv_hp) ||
        save->max_stamina != (save->stamina > drv_sta ? save->stamina : drv_sta) ||
        save->max_mana != (save->mana > drv_mana ? save->mana : drv_mana))
        return false;
    for (size_t i = 0u; i < INQ_EQUIP_COUNT; ++i) {
        if (!memchr(save->equip[i], 0, sizeof save->equip[i]))
            return false;
    }
    uint32_t total_bp = 0u;
    for (size_t i = 0u; i < save->inventory_count; ++i) {
        const struct inq_world_inv_item *item = &save->inventory[i];
        if (!item->item_id[0] || !memchr(item->item_id, 0, sizeof item->item_id) ||
            item->count == 0u || item->count > 88u - total_bp ||
            item->max_durability < 0 || item->unidentified_count > item->count ||
            item->worn_count > item->count || item->worn_unid_count > item->worn_count ||
            (item->max_durability == 0 && item->worn_count > 0u))
            return false;
        for (size_t j = 0u; j < i; ++j) {
            if (ascii_ieq(item->item_id, save->inventory[j].item_id))
                return false;
            if (item->bag_x >= 0 && item->bag_x < 8 &&
                item->bag_y >= 0 && item->bag_y < 11 &&
                item->bag_x == save->inventory[j].bag_x &&
                item->bag_y == save->inventory[j].bag_y)
                return false;
        }

        uint32_t worn_id = inq_world_inv_worn_id_count(item);
        uint32_t worn_unid = inq_world_inv_worn_unid_count(item);
        uint32_t unid = inq_world_inv_unidentified_count(item);
        int32_t unid_dur = item->worn_unid_count ? item->worn_unid_durability : item->durability;
        uint32_t unid_rem = item->worn_unid_count ? item->worn_unid_rem : 0u;
        /* Explicit pools must agree with the counts that the encoder will use. */
        if (item->worn_count > 0u &&
            (worn_unid != item->worn_unid_count ||
             worn_id != item->worn_count - item->worn_unid_count))
            return false;
        if (worn_id > 0u &&
            (worn_id > item->count - unid || item->durability < 0 ||
             item->durability >= item->max_durability || item->durability_rem >= worn_id ||
             (item->durability_rem > 0u && item->durability + 1 >= item->max_durability)))
            return false;
        if (worn_unid > 0u &&
            (worn_unid > unid || unid_dur < 0 || unid_dur >= item->max_durability ||
             unid_rem >= worn_unid || (unid_rem > 0u && unid_dur + 1 >= item->max_durability)))
            return false;
        if ((worn_id == 0u && item->durability_rem > 0u) ||
            (worn_unid == 0u && item->worn_unid_rem > 0u))
            return false;
        total_bp += item->count;
    }
    for (size_t i = 0u; i < save->quest_count; ++i) {
        if (!memchr(save->quests[i].id, 0, sizeof save->quests[i].id))
            return false;
    }
    for (size_t i = 0u; i < save->note_count; ++i) {
        if (!memchr(save->notes[i].id, 0, sizeof save->notes[i].id))
            return false;
    }
    for (size_t i = 0u; i < save->script_flag_count; ++i) {
        const struct inq_world_script_var *flag = &save->script_flags[i];
        if (!memchr(flag->scope, 0, sizeof flag->scope) ||
            !memchr(flag->name, 0, sizeof flag->name))
            return false;
        if (is_valid_classic_being_flag(flag)) {
            if (find_classic_script_var(save->script_flags, i, flag->scope, flag->name))
                return false;
            continue;
        }
        bool dummy_eq, dummy_val;
        size_t dummy_idx;
        if (flag->scope[0] && strcmp(flag->scope, "$eq_dur") != 0 &&
            strcmp(flag->scope, "$eq_max") != 0 && strcmp(flag->scope, "$cl_time") != 0 &&
            strcmp(flag->scope, "$cl_qb") != 0 && strcmp(flag->scope, "$cl_sp") != 0 &&
            strcmp(flag->scope, "$cl_meta") != 0 &&
            !parse_classic_mod_scope(flag->scope, &dummy_eq, &dummy_val, &dummy_idx) &&
            !classic_inv_meta_flag_matches(save, flag))
            return false;
    }
    struct classic_equip_meta eq[INQ_EQUIP_COUNT];
    struct classic_item_mods inv_mods[INQ_WORLD_MAX_INVENTORY];
    uint64_t mis_game_time, ai_act_time;
    uint8_t quickbar[QUICKBAR_SIZE], spells[80];
    uint32_t stance;
    if (!parse_classic_time_flags(save, &mis_game_time, &ai_act_time) ||
        !parse_classic_binary_flags(save, quickbar, spells, &stance))
        return false;

    struct inq_classic_info info = {0};
    info.saved_unix_sec = meta && meta->saved_unix_sec >= 0 ? meta->saved_unix_sec : 0;
    uint8_t encoded_info[INQ_CLASSIC_INFO_SIZE];
    if (!lower_level(info.level_name, sizeof info.level_name, save->level_name,
                     strlen(save->level_name)) ||
        !inq_classic_info_encode(&info, encoded_info))
        return false;

    struct bytes xml = {0}, being = {0}, dpk = {0}, played = {0};
    uint64_t elapsed_ms = classic_elapsed_ms(save->tick);
    bool ok = played_encode(save, info.level_name, mis_game_time, ai_act_time, &played) &&
              parse_classic_equip_meta(save, eq) && parse_classic_item_mods(save, eq, inv_mods) &&
              xml_encode(save, sat_add(mis_game_time, elapsed_ms),
                         sat_add(ai_act_time, elapsed_ms), &xml) &&
              being_encode(save, eq, inv_mods, quickbar, spells, stance, &being);
    if (ok)
        drpk_write(&dpk, &xml, &being, &played);
    free(played.data);
    free(xml.data);
    free(being.data);
    if (!ok || dpk.failed) {
        free(dpk.data);
        return false;
    }
    memcpy(out_info, encoded_info, sizeof encoded_info);
    *out_dpk_buf = dpk.data;
    *out_dpk_len = dpk.len;
    return true;
}

#if defined(__linux__)
static int open_pinned_component(int parent_fd, const char *name, int flags)
{
    return openat(parent_fd, name, O_PATH | O_NOFOLLOW | O_CLOEXEC | flags);
}

static bool classic_inqs_name(const char *name)
{
    size_t len = strlen(name);
    return len >= 5u && strcmp(name + len - 5u, ".inqs") == 0;
}

static int open_pinned_path(const char *path, int *out_parent, bool *out_inqs)
{
    if (!path || !path[0])
        return -1;
    char *parts = strdup(path);
    if (!parts)
        return -1;
    int dir = open_pinned_component(AT_FDCWD, path[0] == '/' ? "/" : ".", O_DIRECTORY);
    int leaf = -1;
    char *rest;
    char *name = strtok_r(parts, "/", &rest);
    if (dir >= 0 && !name)
        leaf = open_pinned_component(dir, ".", O_DIRECTORY);
    while (dir >= 0 && name) {
        if (strcmp(name, "..") == 0)
            break;
        char *next = strtok_r(NULL, "/", &rest);
        if (!next) {
            int flags = path[strlen(path) - 1u] == '/' ? O_DIRECTORY : 0;
            leaf = open_pinned_component(dir, name, flags);
            if (out_inqs)
                *out_inqs = classic_inqs_name(name);
            break;
        }
        int child = open_pinned_component(dir, name, O_DIRECTORY);
        close(dir);
        dir = child;
        name = next;
    }
    free(parts);
    if (leaf >= 0 && out_parent)
        *out_parent = dir;
    else if (dir >= 0)
        close(dir);
    return leaf;
}

static int reopen_pinned_file(int pinned_fd, int flags)
{
    char path[64];
    int len = snprintf(path, sizeof path, "/proc/self/fd/%d", pinned_fd);
    if (len < 0 || (size_t)len >= sizeof path)
        return -1;
    return open(path, O_RDONLY | O_CLOEXEC | flags);
}

static int open_classic_data(int leaf, const struct stat *st)
{
    if (S_ISREG(st->st_mode))
        return reopen_pinned_file(leaf, 0);
    if (!S_ISDIR(st->st_mode))
        return -1;

    int pinned = open_pinned_component(leaf, "save.dpk", 0);
    if (pinned < 0)
        return -1;
    struct stat child;
    int fd = fstat(pinned, &child) == 0 && S_ISREG(child.st_mode)
                 ? reopen_pinned_file(pinned, 0) : -1;
    close(pinned);
    return fd;
}

static ssize_t classic_read(int fd, void *buf, size_t len)
{
    ssize_t n;
    do {
        n = read(fd, buf, len);
    } while (n < 0 && errno == EINTR);
    return n;
}

static bool read_exact(int fd, uint8_t *buf, size_t len)
{
    while (len > 0u) {
        ssize_t n = classic_read(fd, buf, len);
        if (n <= 0)
            return false;
        buf += (size_t)n;
        len -= (size_t)n;
    }
    return true;
}

static bool read_fd_alloc(int fd, size_t max_bytes, uint8_t **out, size_t *out_len)
{
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0 ||
        (uintmax_t)st.st_size > max_bytes)
        return false;

    size_t len = (size_t)st.st_size;
    uint8_t *buf = malloc(len ? len : 1u);
    uint8_t extra;
    if (!buf || !read_exact(fd, buf, len) || classic_read(fd, &extra, 1u) != 0) {
        free(buf);
        return false;
    }
    *out = buf;
    *out_len = len;
    return true;
}

bool inq_classic_save_probe_path(const char *path)
{
    bool inqs = false;
    int leaf = open_pinned_path(path, NULL, &inqs);
    if (leaf < 0)
        return false;
    struct stat st;
    int fd = fstat(leaf, &st) == 0 && !(inqs && S_ISREG(st.st_mode))
                 ? open_classic_data(leaf, &st) : -1;
    close(leaf);
    if (fd < 0)
        return false;

    uint8_t magic[DRPK_HEADER];
    bool ok = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) &&
              st.st_size >= DRPK_HEADER + DRPK_FOOTER &&
              (uintmax_t)st.st_size <= INQ_CLASSIC_SAVE_MAX_BYTES &&
              read_exact(fd, magic, sizeof magic) &&
              memcmp(magic, drpk_magic, sizeof magic) == 0;
    close(fd);
    return ok;
}

static bool read_optional_info(int dir_fd, uint8_t **out, size_t *out_len)
{
    int pinned = open_pinned_component(dir_fd, "info.dat", 0);
    if (pinned < 0)
        return errno == ENOENT;

    struct stat st;
    int fd = fstat(pinned, &st) == 0 && S_ISREG(st.st_mode)
                 ? reopen_pinned_file(pinned, 0) : -1;
    close(pinned);
    if (fd < 0)
        return false;
    bool ok = read_fd_alloc(fd, INQ_CLASSIC_INFO_SIZE, out, out_len);
    close(fd);
    return ok;
}

bool inq_classic_save_import_path(const char *path, struct inq_world_save *out_save,
                                  struct inq_save_meta *out_meta)
{
    if (!out_save)
        return false;
    int parent = -1;
    int leaf = open_pinned_path(path, &parent, NULL);
    if (leaf < 0)
        return false;
    struct stat st;
    int fd = fstat(leaf, &st) == 0 ? open_classic_data(leaf, &st) : -1;
    uint8_t *dpk = NULL, *info = NULL;
    size_t dpk_len = 0u, info_len = 0u;
    bool ok = fd >= 0 && read_fd_alloc(fd, INQ_CLASSIC_SAVE_MAX_BYTES, &dpk, &dpk_len) &&
              read_optional_info(S_ISDIR(st.st_mode) ? leaf : parent, &info, &info_len);
    if (fd >= 0)
        close(fd);
    close(leaf);
    close(parent);
    if (ok)
        ok = inq_classic_save_import_buf(dpk, dpk_len, info, info_len, out_save, out_meta);
    free(dpk);
    free(info);
    return ok;
}

#if defined(SYS_renameat2)
static bool open_pinned_parent_and_leaf(const char *path, int *out_parent_dir,
                                        char *out_leaf, size_t leaf_cap)
{
    if (!path || !path[0])
        return false;
    size_t end = strlen(path);
    while (end > 0u && path[end - 1u] == '/')
        --end;
    size_t start = end;
    while (start > 0u && path[start - 1u] != '/')
        --start;
    size_t len = end - start;
    if (len == 0u || len >= leaf_cap ||
        (len == 1u && path[start] == '.') ||
        (len == 2u && path[start] == '.' && path[start + 1u] == '.'))
        return false;
    memcpy(out_leaf, path + start, len);
    out_leaf[len] = '\0';

    int pinned_parent;
    if (start == 0u) {
        pinned_parent = open_pinned_component(AT_FDCWD, ".", O_DIRECTORY);
    } else {
        char *parent_path = strndup(path, start);
        if (!parent_path)
            return false;
        pinned_parent = open_pinned_path(parent_path, NULL, NULL);
        free(parent_path);
    }
    if (pinned_parent < 0)
        return false;
    int fd = openat(pinned_parent, ".", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    close(pinned_parent);
    if (fd < 0)
        return false;
    *out_parent_dir = fd;
    return true;
}

static bool slot_dir_is_replaceable_fd(int dir_fd)
{
    int scan_fd = fcntl(dir_fd, F_DUPFD_CLOEXEC, 0);
    if (scan_fd < 0)
        return false;
    DIR *d = fdopendir(scan_fd);
    if (!d) {
        close(scan_fd);
        return false;
    }

    bool ok = true;
    for (;;) {
        errno = 0;
        struct dirent *e = readdir(d);
        if (!e) {
            ok = errno == 0;
            break;
        }
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
            continue;
        struct stat st;
        if ((strcmp(e->d_name, "info.dat") != 0 && strcmp(e->d_name, "save.dpk") != 0) ||
            fstatat(dir_fd, e->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0 ||
            !S_ISREG(st.st_mode)) {
            ok = false;
            break;
        }
    }
    return closedir(d) == 0 && ok;
}

static bool slot_dir_is_replaceable(int parent_fd, const char *name)
{
    int fd = openat(parent_fd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return false;
    bool ok = slot_dir_is_replaceable_fd(fd);
    return close(fd) == 0 && ok;
}

static bool write_all(int fd, const uint8_t *buf, size_t len)
{
    while (len > 0u) {
        ssize_t n = write(fd, buf, len);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return false;
        buf += (size_t)n;
        len -= (size_t)n;
    }
    return true;
}

static bool write_classic_file_in_dir(int dir_fd, const char *name,
                                      const uint8_t *buf, size_t len)
{
    int fd = openat(dir_fd, name, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0)
        return false;
    bool ok = write_all(fd, buf, len) && fsync(fd) == 0;
    if (close(fd) != 0)
        ok = false;
    return ok;
}

static bool unlink_slot_contents_and_close(int dir_fd)
{
    bool ok = unlinkat(dir_fd, "info.dat", 0) == 0 || errno == ENOENT;
    if (unlinkat(dir_fd, "save.dpk", 0) != 0 && errno != ENOENT)
        ok = false;
    return close(dir_fd) == 0 && ok;
}

static bool remove_classic_slot_dir(int parent_fd, const char *name)
{
    int fd = openat(parent_fd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return false;
    bool ok = unlink_slot_contents_and_close(fd);
    if (unlinkat(parent_fd, name, AT_REMOVEDIR) != 0)
        ok = false;
    return ok;
}

static bool stage_classic_slot_dir(int parent_fd, char *stage_name, size_t cap,
                                   const uint8_t info[INQ_CLASSIC_INFO_SIZE],
                                   const uint8_t *dpk, size_t dpk_len)
{
    for (unsigned attempt = 0u; attempt < 16u; ++attempt) {
        uint64_t nonce;
        if (getrandom(&nonce, sizeof nonce, 0) != (ssize_t)sizeof nonce)
            return false;
        int n = snprintf(stage_name, cap, ".classic-slot-%016" PRIx64, nonce);
        if (n < 0 || (size_t)n >= cap)
            return false;
        if (mkdirat(parent_fd, stage_name, 0700) != 0) {
            if (errno == EEXIST)
                continue;
            return false;
        }
        int stage_fd = openat(parent_fd, stage_name,
                              O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        bool ok = stage_fd >= 0 &&
                  write_classic_file_in_dir(stage_fd, "info.dat", info, INQ_CLASSIC_INFO_SIZE) &&
                  write_classic_file_in_dir(stage_fd, "save.dpk", dpk, dpk_len) &&
                  fsync(stage_fd) == 0;
        if (stage_fd >= 0 && close(stage_fd) != 0)
            ok = false;
        if (!ok)
            (void)remove_classic_slot_dir(parent_fd, stage_name);
        return ok;
    }
    return false;
}
#endif

bool inq_classic_save_export_dir(const char *dir_path, const struct inq_world_save *save,
                                 const struct inq_save_meta *meta)
{
#if defined(SYS_renameat2)
    uint8_t *dpk = NULL;
    size_t dpk_len = 0u;
    uint8_t info[INQ_CLASSIC_INFO_SIZE];
    if (!inq_classic_save_export_buf(save, meta, &dpk, &dpk_len, info))
        return false;

    int parent_fd;
    char leaf_name[256];
    if (!open_pinned_parent_and_leaf(dir_path, &parent_fd, leaf_name, sizeof leaf_name)) {
        free(dpk);
        return false;
    }

    struct stat st;
    int leaf = open_pinned_component(parent_fd, leaf_name, 0);
    bool replaceable;
    if (leaf >= 0) {
        replaceable = fstat(leaf, &st) == 0 && S_ISDIR(st.st_mode) &&
                      slot_dir_is_replaceable(parent_fd, leaf_name);
        close(leaf);
    } else {
        replaceable = errno == ENOENT;
    }

    char stage_name[sizeof ".classic-slot-" + 16u];
    bool ok = false;
    if (replaceable &&
        stage_classic_slot_dir(parent_fd, stage_name, sizeof stage_name, info, dpk, dpk_len)) {
        bool remove_stage = true;
        if (syscall(SYS_renameat2, parent_fd, stage_name, parent_fd, leaf_name,
                    RENAME_NOREPLACE) == 0) {
            remove_stage = false;
            ok = fsync(parent_fd) == 0;
        } else if (errno == EEXIST && slot_dir_is_replaceable(parent_fd, leaf_name) &&
                   syscall(SYS_renameat2, parent_fd, stage_name, parent_fd, leaf_name,
                           RENAME_EXCHANGE) == 0) {
            int old_fd = openat(parent_fd, stage_name,
                                O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (old_fd < 0 || !slot_dir_is_replaceable_fd(old_fd)) {
                if (old_fd >= 0)
                    close(old_fd);
                remove_stage = syscall(SYS_renameat2, parent_fd, stage_name, parent_fd,
                                       leaf_name, RENAME_EXCHANGE) == 0;
            } else {
                ok = unlink_slot_contents_and_close(old_fd) &&
                     unlinkat(parent_fd, stage_name, AT_REMOVEDIR) == 0 &&
                     fsync(parent_fd) == 0;
                remove_stage = false;
            }
        }
        if (remove_stage)
            (void)remove_classic_slot_dir(parent_fd, stage_name);
    }
    free(dpk);
    close(parent_fd);
    return ok;
#else
    (void)dir_path;
    (void)save;
    (void)meta;
    return false;
#endif
}
#else
bool inq_classic_save_probe_path(const char *path)
{
    (void)path;
    return false;
}

bool inq_classic_save_import_path(const char *path, struct inq_world_save *out_save,
                                  struct inq_save_meta *out_meta)
{
    (void)path;
    (void)out_save;
    (void)out_meta;
    return false;
}

bool inq_classic_save_export_dir(const char *dir_path, const struct inq_world_save *save,
                                 const struct inq_save_meta *meta)
{
    (void)dir_path;
    (void)save;
    (void)meta;
    return false;
}
#endif
