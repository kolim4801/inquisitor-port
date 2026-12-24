/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "fmt/fmt_anim2.h"
#include "fmt/fmt_img_internal.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

static size_t chr_slot_len(const struct inq_chr_slot *slot)
{
    if (!slot->present || !((slot->ani.frames && slot->ani.frame_count > 0u) ||
                            (slot->paths && slot->path_count > 0u)))
        return 0u;
    return slot->ani.frames && slot->ani.frame_count > 0u
        ? slot->ani.frame_count : slot->path_count;
}

static const char *chr_slot_path(const struct inq_chr_slot *slot, size_t fidx)
{
    if (slot->ani.frames && fidx < slot->ani.frame_count &&
        slot->ani.frames[fidx].path[0])
        return slot->ani.frames[fidx].path;
    if (slot->paths && slot->path_count > 0u) {
        const char *path = slot->paths[fidx % slot->path_count];
        if (path && path[0])
            return path;
    }
    return NULL;
}

static int16_t find_slot_idx(const struct inq_chr *chr, size_t dir, bool all_dirs,
                             const char *a, const char *b, const char *c,
                             const char *exclude)
{
    for (size_t k = 0; k < (all_dirs ? 8u : 1u); ++k) {
        for (size_t s = (dir + k) & 7u; s < chr->slot_count; s += 8u) {
            const struct inq_chr_slot *slot = &chr->slots[s];
            size_t len = chr_slot_len(slot);
            for (size_t f = 0; f < len; ++f) {
                const char *path = chr_slot_path(slot, f);
                if (path && (!exclude || !strstr(path, exclude)) &&
                    (strstr(path, a) || (b && strstr(path, b)) ||
                     (c && strstr(path, c))))
                    return (int16_t)s;
            }
        }
    }
    return -1;
}

void inq_chr_build_slot_cache(struct inq_chr *chr)
{
    if (!chr)
        return;
    struct inq_chr_slot_cache *cache = &chr->slot_cache;
    cache->valid = false;
    cache->first_nonempty = -1;
    for (size_t dir = 0; dir < 8u; ++dir) {
        cache->death[dir] = -1;
        cache->hit[dir] = -1;
        cache->attack[dir] = -1;
        cache->combat_idle[dir] = -1;
        cache->idle[dir] = -1;
    }
    if (!chr->slots || chr->slot_count > INQ_CHR_MAX_SLOTS ||
        chr->slot_count > (uint32_t)INT16_MAX)
        return;
    for (size_t dir = 0; dir < 8u; ++dir) {
        cache->death[dir] = find_slot_idx(chr, dir, true, "smrt", NULL, NULL, NULL);
        cache->hit[dir] = find_slot_idx(chr, dir, false, "zasah", NULL, NULL, NULL);
        cache->attack[dir] = find_slot_idx(chr, dir, false, "butok", "utok", "strelba", NULL);
        cache->combat_idle[dir] = find_slot_idx(chr, dir, false, "loiterfp", NULL, NULL, NULL);
        cache->idle[dir] = find_slot_idx(chr, dir, false, "loiter", NULL, NULL, "loiterfp");
    }
    for (size_t s = 0; s < chr->slot_count; ++s) {
        if (chr_slot_len(&chr->slots[s]) > 0u) {
            cache->first_nonempty = (int16_t)s;
            break;
        }
    }
    cache->valid = true;
}

void inq_chr_free(struct inq_chr *chr)
{
    if (!chr)
        return;
    for (size_t i = 0; chr->slots && i < chr->slot_count; ++i) {
        struct inq_chr_slot *slot = &chr->slots[i];
        inq_ani_free(&slot->ani);
        for (size_t j = 0; j < slot->path_count; ++j)
            free(slot->paths[j]);
        free(slot->paths);
    }
    free(chr->slots);
    *chr = (struct inq_chr){0};
}

static enum inq_fmt_err alloc_slots(struct inq_chr *chr, size_t count)
{
    if (count > INQ_CHR_MAX_SLOTS)
        return INQ_FMT_ERR_OVERFLOW;
    if (count) {
        chr->slots = calloc(count, sizeof *chr->slots);
        if (!chr->slots)
            return INQ_FMT_ERR_OOM;
    }
    chr->slot_count = (uint32_t)count;
    return INQ_FMT_OK;
}

static enum inq_fmt_err parse_char_tail(const uint8_t *buf, size_t len)
{
    static const size_t fixed_bytes[] = {192, 0, 56, 0};
    if (len < 192)
        return INQ_FMT_ERR_TRUNCATED;
    for (size_t i = 64; i < 192; ++i)
        if (buf[i] != 0)
            return INQ_FMT_ERR_BAD_DATA;

    size_t pos = 0;
    for (size_t i = 0; i < sizeof fixed_bytes / sizeof *fixed_bytes; ++i) {
        size_t fixed = fixed_bytes[i];
        if (len - pos < fixed + 4)
            return INQ_FMT_ERR_TRUNCATED;
        pos += fixed;
        uint32_t count = inq_u32le(buf + pos);
        pos += 4;
        if (count > INQ_LP2_MAX_TAIL_PAIRS)
            return INQ_FMT_ERR_OVERFLOW;
        if (count > (len - pos) / 8)
            return INQ_FMT_ERR_TRUNCATED;
        pos += (size_t)count * 8;
    }
    if (len - pos < 8)
        return INQ_FMT_ERR_TRUNCATED;
    return len - pos == 8 ? INQ_FMT_OK : INQ_FMT_ERR_BAD_DATA;
}

static enum inq_fmt_err parse_char(const uint8_t *buf, size_t len, struct inq_chr *chr)
{
    static const uint16_t slot_counts[] = {
        [5] = 24, [7] = 40, [8] = 360, [9] = 72, [10] = 64, [12] = 32,
        [13] = 48, [14] = 96, [16] = 88, [18] = 48, [19] = 88
    };
    if (len < 10)
        return INQ_FMT_ERR_TRUNCATED;
    chr->version_or_tag = inq_u32le(buf + 4);
    if (chr->version_or_tag != 0)
        return INQ_FMT_ERR_BAD_DATA;
    chr->arch = inq_u16le(buf + 8);
    if (chr->arch >= sizeof slot_counts / sizeof *slot_counts || !slot_counts[chr->arch])
        return INQ_FMT_ERR_UNSUPPORTED;

    enum inq_fmt_err err = alloc_slots(chr, slot_counts[chr->arch]);
    if (err != INQ_FMT_OK)
        return err;
    size_t pos = 10;
    size_t total_frames = 0;
    for (size_t i = 0; i < chr->slot_count; ++i) {
        if (pos == len)
            return INQ_FMT_ERR_TRUNCATED;
        uint8_t tag = buf[pos++];
        if (tag == 0)
            continue;
        if (tag != 1)
            return INQ_FMT_ERR_BAD_DATA;
        struct inq_chr_slot *slot = &chr->slots[i];
        bool more_slots = i + 1 < chr->slot_count;
        size_t start = pos;
        err = inq_ani_parse_cursor(buf, len, &pos, true, more_slots, &slot->ani);
        /* An empty following slot has no ANIM signature after its tag. */
        if (more_slots && err == INQ_FMT_ERR_BAD_DATA) {
            inq_ani_free(&slot->ani);
            pos = start;
            err = inq_ani_parse_cursor(buf, len, &pos, true, false, &slot->ani);
        }
        if (err != INQ_FMT_OK)
            return err;
        if (slot->ani.frame_count > INQ_CHR_MAX_TOTAL_FRAMES - total_frames)
            return INQ_FMT_ERR_OVERFLOW;
        total_frames += slot->ani.frame_count;
        slot->present = true;
        ++chr->active_count;
    }
    if (chr->arch != 8)
        return parse_char_tail(buf + pos, len - pos);

    if (len - pos < 32)
        return INQ_FMT_ERR_TRUNCATED;
    if (len - pos != 32)
        return INQ_FMT_ERR_BAD_DATA;
    chr->kind = INQ_CHR_PROJ_ARCH8;
    chr->has_proj_trailer = true;
    for (size_t i = 0; i < 8; ++i)
        chr->proj_trailer[i] = inq_i32le(buf + pos + i * 4);
    return INQ_FMT_OK;
}

static enum inq_fmt_err parse_indexed_slot(const uint8_t *buf, size_t start,
                                          size_t end, struct inq_chr_slot *slot,
                                          size_t *total_frames)
{
    if (end - start < 44)
        return INQ_FMT_ERR_TRUNCATED;
    if (memcmp(buf + start, "A006", 4))
        return INQ_FMT_ERR_BAD_MAGIC;
    uint32_t count = inq_u32le(buf + start + 40);
    if (count > INQ_FMT_ANI_MAX_FRAMES || count > INQ_CHR_MAX_TOTAL_FRAMES - *total_frames)
        return INQ_FMT_ERR_OVERFLOW;
    *total_frames += count;
    if (count > (end - start - 44) / 4)
        return INQ_FMT_ERR_TRUNCATED;

    slot->ani.kind = INQ_ANI_KIND_A006;
    slot->ani.version = inq_u32le(buf + start + 4);
    if (count) {
        slot->paths = calloc(count, sizeof *slot->paths);
        slot->ani.frames = calloc(count, sizeof *slot->ani.frames);
        if (!slot->paths || !slot->ani.frames)
            return INQ_FMT_ERR_OOM;
    }
    slot->ani.frame_count = count;
    size_t table = start + 44;
    size_t table_end = table + (size_t)count * 4;
    for (size_t i = 0; i < count; ++i) {
        size_t sub = inq_u32le(buf + table + i * 4);
        size_t next = i + 1 < count ? inq_u32le(buf + table + (i + 1) * 4) : end;
        if (sub < table_end || next > end || sub > next || next - sub < 7)
            return INQ_FMT_ERR_BAD_DATA;
        if (inq_u32le(buf + sub + 2) != sub + 6)
            return INQ_FMT_ERR_BAD_DATA;
        const char *path = (const char *)buf + sub + 6;
        const char *nul = memchr(path, '\0', next - sub - 6);
        struct inq_ani_frame *frame = &slot->ani.frames[i];
        if (!nul || !inq_fmt_norm_path(path, (size_t)(nul - path),
                                      frame->path, sizeof frame->path))
            return INQ_FMT_ERR_BAD_DATA;
        size_t plen = strlen(frame->path);
        frame->path_len = (uint16_t)plen;
        frame->cache_key = inq_img_cache_key_norm(frame->path, plen, false);
        frame->color_key = inq_u16le(buf + sub);
        size_t bytes = (size_t)(nul - path) + 1;
        slot->paths[i] = malloc(bytes);
        if (!slot->paths[i])
            return INQ_FMT_ERR_OOM;
        memcpy(slot->paths[i], path, bytes);
        ++slot->path_count;
    }
    slot->present = true;
    return INQ_FMT_OK;
}

static enum inq_fmt_err parse_indexed(const uint8_t *buf, size_t len,
                                     size_t table, struct inq_chr *chr)
{
    if (len < table)
        return INQ_FMT_ERR_TRUNCATED;
    size_t tail = inq_u32le(buf + table - 4);
    if (tail < table)
        return INQ_FMT_ERR_BAD_DATA;
    if (tail > len || len - tail < 256)
        return INQ_FMT_ERR_TRUNCATED;
    if (memcmp(buf + tail, "T004", 4))
        return INQ_FMT_ERR_BAD_MAGIC;
    uint32_t count = inq_u32le(buf + tail + 4);
    if (count > INQ_LP2_MAX_TAIL_PAIRS)
        return INQ_FMT_ERR_OVERFLOW;
    if (count > (len - tail - 256) / 8)
        return INQ_FMT_ERR_TRUNCATED;
    if ((size_t)count * 8 != len - tail - 256)
        return INQ_FMT_ERR_BAD_DATA;

    /* The first referenced slice starts immediately after the offset table. */
    size_t table_end = tail;
    for (size_t pos = table; pos < table_end; pos += 4) {
        if (table_end - pos < 4)
            return INQ_FMT_ERR_BAD_DATA;
        if ((pos - table) / 4 >= INQ_CHR_MAX_SLOTS)
            return INQ_FMT_ERR_OVERFLOW;
        size_t off = inq_u32le(buf + pos);
        if (off == 0)
            continue;
        if (off < pos + 4 || off >= tail || (off - table) % 4 != 0)
            return INQ_FMT_ERR_BAD_DATA;
        table_end = off;
        break;
    }
    enum inq_fmt_err err = alloc_slots(chr, (table_end - table) / 4);
    if (err != INQ_FMT_OK)
        return err;
    chr->kind = INQ_CHR_OFFSET_INDEX;
    chr->version_or_tag = inq_u32le(buf);
    chr->arch = inq_u16le(buf + table - 14);
    chr->t004_count = count;
    size_t end = tail;
    size_t total_frames = 0;
    for (size_t i = chr->slot_count; i > 0; --i) {
        size_t start = inq_u32le(buf + table + (i - 1) * 4);
        if (start == 0)
            continue;
        if (start < table_end || start >= end)
            return INQ_FMT_ERR_BAD_DATA;
        err = parse_indexed_slot(buf, start, end, &chr->slots[i - 1], &total_frames);
        if (err != INQ_FMT_OK)
            return err;
        ++chr->active_count;
        end = start;
    }
    return INQ_FMT_OK;
}

enum inq_fmt_err inq_chr_parse(const uint8_t *buf, size_t len, struct inq_chr *out)
{
    if (!out)
        return INQ_FMT_ERR_INVALID_ARG;
    *out = (struct inq_chr){0};
    if (!buf)
        return INQ_FMT_ERR_INVALID_ARG;
    if (len < 4)
        return INQ_FMT_ERR_TRUNCATED;

    enum inq_fmt_err err = INQ_FMT_ERR_BAD_MAGIC;
    if (!memcmp(buf, "CHAR", 4))
        err = parse_char(buf, len, out);
    else if (!memcmp(buf, "C002", 4))
        err = parse_indexed(buf, len, 18, out);
    else if (!memcmp(buf, "C003", 4))
        err = parse_indexed(buf, len, 22, out);
    if (err != INQ_FMT_OK)
        inq_chr_free(out);
    else
        inq_chr_build_slot_cache(out);
    return err;
}
