/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "fmt/fmt_anim2.h"
#include "fmt/fmt_img_internal.h"

#include <stdlib.h>
#include <string.h>

static const uint8_t lut5to8[32] = {
    0, 8, 16, 25, 33, 41, 49, 58, 66, 74, 82, 90, 99, 107, 115, 123,
    132, 140, 148, 156, 165, 173, 181, 189, 197, 206, 214, 222, 230, 239, 247, 255
};

void inq_lp2_free(struct inq_lp2 *lp2)
{
    if (!lp2)
        return;
    free(lp2->frames);
    for (size_t i = 0; i < lp2->base_slot_count; ++i)
        free(lp2->base_slots[i].frames);
    free(lp2->base_slots);
    free(lp2->equip.list_a);
    free(lp2->equip.list_b);
    free(lp2->equip.list_c);
    *lp2 = (struct inq_lp2){0};
}

static enum inq_fmt_err walk_rle(const uint8_t *buf, size_t len, size_t unit,
                                 size_t limit, size_t dst_cap, size_t *pixels, uint8_t *dst)
{
    size_t count = 0;
    for (size_t pos = 0; pos < len;) {
        uint8_t cmd = buf[pos++];
        size_t run = (cmd & 0x7fu) + 1u;
        if (run > limit - count)
            return INQ_FMT_ERR_OVERFLOW;
        if (!(cmd & 0x80u)) {
            size_t bytes = run * unit;
            if (bytes > len - pos)
                return INQ_FMT_ERR_TRUNCATED;
            if (dst && unit == 1) {
                if (count > dst_cap || run > dst_cap - count)
                    return INQ_FMT_ERR_OVERFLOW;
                memcpy(dst + count, buf + pos, bytes);
            }
            if (dst && unit == 2) {
                if (count > dst_cap || run > dst_cap - count)
                    return INQ_FMT_ERR_OVERFLOW;
                for (size_t i = 0; i < run; ++i) {
                    uint16_t px = inq_u16le(buf + pos + i * 2);
                    uint8_t *rgba = dst + (count + i) * 4;
                    rgba[0] = lut5to8[(px >> 10) & 31u];
                    rgba[1] = lut5to8[(px >> 5) & 31u];
                    rgba[2] = lut5to8[px & 31u];
                    rgba[3] = (uint8_t)((px & 0x8000u) ? 255u : 0u);
                }
            }
            pos += bytes;
        }
        count += run;
    }
    *pixels = count;
    return INQ_FMT_OK;
}

static enum inq_fmt_err parse_frames(const uint8_t *buf, struct inq_lp2 *lp2)
{
    size_t total_decoded = 0;
    size_t pos = 14;
    size_t tail = lp2->tail_off;
    for (size_t i = 0; i < lp2->frame_count; ++i) {
        struct inq_lp2_frame_desc *frame = &lp2->frames[i];
        if (tail - pos < 4)
            return INQ_FMT_ERR_TRUNCATED;
        size_t bytes = inq_u32le(buf + pos);
        pos += 4;
        if (bytes == 0) {
            frame->empty = true;
            continue;
        }
        if (bytes == UINT32_MAX - 1u) {
            if (i + 1 != lp2->frame_count || pos != tail)
                return INQ_FMT_ERR_BAD_DATA;
            frame->empty = true;
            frame->eof_sentinel = true;
            continue;
        }
        if (bytes == UINT32_MAX) {
            if (i + 1 != lp2->frame_count)
                return INQ_FMT_ERR_BAD_DATA;
            frame->implicit_to_tail = true;
            bytes = tail - pos;
        }
        if (bytes > tail - pos)
            return INQ_FMT_ERR_TRUNCATED;
        if (bytes < 20)
            return INQ_FMT_ERR_BAD_DATA;

        const uint8_t *f = buf + pos;
        frame->x1 = inq_i32le(f);
        frame->y1 = inq_i32le(f + 4);
        frame->x2 = inq_i32le(f + 8);
        frame->y2 = inq_i32le(f + 12);
        int64_t w = (int64_t)frame->x2 - frame->x1;
        int64_t h = (int64_t)frame->y2 - frame->y1;
        if (w <= 0 || h <= 0)
            return INQ_FMT_ERR_BAD_DATA;
        if (w > INQ_LP2_MAX_DIM || h > INQ_LP2_MAX_DIM || w * h > INQ_LP2_MAX_PIXELS)
            return INQ_FMT_ERR_OVERFLOW;
        frame->w = (uint32_t)w;
        frame->h = (uint32_t)h;
        size_t area = (size_t)(w * h);

        frame->color_len = inq_u32le(f + 16);
        if (frame->color_len > bytes - 20)
            return INQ_FMT_ERR_BAD_DATA;
        frame->z_len = (uint32_t)(bytes - 20 - frame->color_len);
        if (!frame->z_len)
            return INQ_FMT_ERR_BAD_DATA;
        frame->color_offset = (uint32_t)(pos + 20);
        frame->z_offset = frame->color_offset + frame->color_len;
        size_t pixels;
        enum inq_fmt_err err = walk_rle(buf + frame->color_offset, frame->color_len,
                                        2, area, 0, &pixels, NULL);
        if (err != INQ_FMT_OK)
            return err;
        if (pixels != area)
            return INQ_FMT_ERR_BAD_DATA;
        err = walk_rle(buf + frame->z_offset, frame->z_len, 1,
                       INQ_LP2_MAX_PIXELS, 0, &pixels, NULL);
        if (err != INQ_FMT_OK)
            return err;
        if (!pixels)
            return INQ_FMT_ERR_BAD_DATA;
        frame->z_pixel_count = (uint32_t)pixels;
        size_t z_needed = frame->z_pixel_count > area ? frame->z_pixel_count : area;
        size_t frame_bytes = area * 4u + z_needed;
        if (frame_bytes > INQ_LP2_MAX_DECODED_BYTES - total_decoded)
            return INQ_FMT_ERR_OVERFLOW;
        total_decoded += frame_bytes;
        frame->z_area_mismatch = pixels != area;
        pos += bytes;
    }
    return pos == tail ? INQ_FMT_OK : INQ_FMT_ERR_BAD_DATA;
}

static enum inq_fmt_err read_list8(const uint8_t *buf, size_t len, size_t *pos,
                                   uint32_t *out_count, struct inq_lp2_pair **out_items)
{
    if (len - *pos < 4)
        return INQ_FMT_ERR_TRUNCATED;
    uint32_t count = inq_u32le(buf + *pos);
    *pos += 4;
    if (count > INQ_LP2_MAX_TAIL_PAIRS)
        return INQ_FMT_ERR_OVERFLOW;
    if (count > (len - *pos) / 8)
        return INQ_FMT_ERR_TRUNCATED;
    if (out_items && count) {
        struct inq_lp2_pair *items = calloc(count, sizeof *items);
        if (!items)
            return INQ_FMT_ERR_OOM;
        for (size_t i = 0; i < count; ++i) {
            items[i].a = inq_u32le(buf + *pos + i * 8u);
            items[i].b = inq_u32le(buf + *pos + i * 8u + 4u);
        }
        *out_items = items;
    }
    *pos += (size_t)count * 8u;
    if (out_count)
        *out_count = count;
    return INQ_FMT_OK;
}

static enum inq_fmt_err parse_base_slot(const uint8_t *buf, size_t len, size_t *pos,
                                        struct inq_lp2_base_slot *slot)
{
    size_t p = *pos;
    if (p == len)
        return INQ_FMT_ERR_TRUNCATED;
    uint8_t tag = buf[p++];
    if (tag == 0) {
        *pos = p;
        return INQ_FMT_OK;
    }
    if (tag != 1)
        return INQ_FMT_ERR_BAD_DATA;
    if (len - p < 42 + 7)
        return INQ_FMT_ERR_TRUNCATED;
    if (memcmp(buf + p, "ANIM", 4))
        return INQ_FMT_ERR_BAD_MAGIC;
    slot->anim_ver = inq_u32le(buf + p + 4);
    if (slot->anim_ver != 1)
        return INQ_FMT_ERR_UNSUPPORTED;
    slot->box_x = inq_i32le(buf + p + 8);
    slot->box_y = inq_i32le(buf + p + 12);
    slot->box_w = inq_i32le(buf + p + 16);
    slot->box_h = inq_i32le(buf + p + 20);
    uint32_t count = inq_u32le(buf + p + 38);
    if (count > INQ_LP2_MAX_FRAMES)
        return INQ_FMT_ERR_OVERFLOW;
    if (count > (len - p - 42 - 7) / 25)
        return INQ_FMT_ERR_TRUNCATED;
    if (count) {
        slot->frames = calloc(count, sizeof *slot->frames);
        if (!slot->frames)
            return INQ_FMT_ERR_OOM;
    }
    slot->frame_count = count;
    p += 42;
    for (size_t i = 0; i < count; ++i, p += 25) {
        const uint8_t *f = buf + p;
        uint16_t frame_idx = inq_u16le(f + 13);
        if (f[0] != 2 || f[15] != 0 || f[16] > 6 || frame_idx >= INQ_LP2_MAX_FRAMES)
            return INQ_FMT_ERR_BAD_DATA;
        uint32_t w = inq_u32le(f + 17);
        uint32_t h = inq_u32le(f + 21);
        if (w > INQ_LP2_MAX_DIM || h > INQ_LP2_MAX_DIM ||
            (uint64_t)w * (uint64_t)h > INQ_LP2_MAX_PIXELS)
            return INQ_FMT_ERR_OVERFLOW;
        slot->frames[i] = (struct inq_lp2_base_frame){
            .delay_ms = inq_u32le(f + 1),
            .dx = inq_i32le(f + 5),
            .dy = inq_i32le(f + 9),
            .frame_idx = frame_idx,
            .ref_kind = f[16],
            .w = w,
            .h = h
        };
    }
    if (buf[p] != 0 || inq_u32le(buf + p + 1) != 0x04049f00u ||
        buf[p + 5] != 0 || buf[p + 6] != 0)
        return INQ_FMT_ERR_BAD_DATA;
    slot->present = true;
    *pos = p + 7;
    return INQ_FMT_OK;
}

static enum inq_fmt_err parse_base_tail(const uint8_t *buf, size_t len,
                                        struct inq_lp2 *lp2)
{
    size_t pos = lp2->tail_off;
    if (len - pos < 15)
        return INQ_FMT_ERR_TRUNCATED;
    const uint8_t *head = buf + pos;
    if (inq_u32le(head) != 0 || head[4] != 0xcf || memcmp(head + 5, "CHAR", 4) ||
        inq_u32le(head + 9) != 1 || inq_u16le(head + 13) != 14)
        return INQ_FMT_ERR_BAD_DATA;
    pos += 15;

    lp2->base_slots = calloc(96, sizeof *lp2->base_slots);
    if (!lp2->base_slots)
        return INQ_FMT_ERR_OOM;
    lp2->base_slot_count = 96;
    for (size_t i = 0; i < lp2->base_slot_count; ++i) {
        enum inq_fmt_err err = parse_base_slot(buf, len, &pos, &lp2->base_slots[i]);
        if (err != INQ_FMT_OK)
            return err;
    }

    static const size_t fixed_bytes[] = {192, 0, 56, 0};
    for (size_t i = 0; i < sizeof fixed_bytes / sizeof *fixed_bytes; ++i) {
        if (fixed_bytes[i] > len - pos)
            return INQ_FMT_ERR_TRUNCATED;
        if (i == 0u) {
            for (size_t d = 0u; d < 8u; ++d) {
                lp2->step_dx[d] = inq_i32le(buf + pos + d * 4u);
                lp2->step_dy[d] = inq_i32le(buf + pos + 32u + d * 4u);
            }
            lp2->has_step_deltas = true;
        }
        pos += fixed_bytes[i];
        enum inq_fmt_err err = read_list8(buf, len, &pos, NULL, NULL);
        if (err != INQ_FMT_OK)
            return err;
    }
    if (len - pos < 9)
        return INQ_FMT_ERR_TRUNCATED;
    return len - pos == 9 && buf[pos + 8] == 0 ? INQ_FMT_OK : INQ_FMT_ERR_BAD_DATA;
}

static enum inq_fmt_err parse_equip_tail(const uint8_t *buf, size_t len,
                                         struct inq_lp2 *lp2)
{
    size_t pos = lp2->tail_off;
    struct inq_lp2_equip_tail *equip = &lp2->equip;
    if (len - pos < 9)
        return INQ_FMT_ERR_TRUNCATED;
    equip->layer_id = inq_u32le(buf + pos);
    equip->kind = inq_u32le(buf + pos + 4);
    if (equip->kind != 11 || buf[pos + 8] != 0)
        return INQ_FMT_ERR_BAD_DATA;
    pos += 9;

    enum inq_fmt_err err = read_list8(buf, len, &pos, &equip->cnt_a, &equip->list_a);
    if (err != INQ_FMT_OK)
        return err;
    err = read_list8(buf, len, &pos, &equip->cnt_b, &equip->list_b);
    if (err != INQ_FMT_OK)
        return err;
    if (len - pos < 5)
        return INQ_FMT_ERR_TRUNCATED;
    equip->tag = inq_u32le(buf + pos);
    if (equip->tag != 93 || buf[pos + 4] != 0)
        return INQ_FMT_ERR_BAD_DATA;
    pos += 5;

    err = read_list8(buf, len, &pos, &equip->cnt_c, &equip->list_c);
    if (err != INQ_FMT_OK)
        return err;
    return pos == len ? INQ_FMT_OK : INQ_FMT_ERR_BAD_DATA;
}

enum inq_fmt_err inq_lp2_parse(const uint8_t *buf, size_t len, bool is_base_char,
                              struct inq_lp2 *out)
{
    if (!out)
        return INQ_FMT_ERR_INVALID_ARG;
    *out = (struct inq_lp2){0};
    if (!buf)
        return INQ_FMT_ERR_INVALID_ARG;
    if (len < 14)
        return INQ_FMT_ERR_TRUNCATED;
    if (buf[0] != 0x12)
        return INQ_FMT_ERR_BAD_MAGIC;
    uint32_t tail_size = inq_u32le(buf + 1);
    if (tail_size > len - 5)
        return INQ_FMT_ERR_TRUNCATED;
    if (tail_size > UINT32_MAX - 5u)
        return INQ_FMT_ERR_OVERFLOW;
    uint32_t tail_off = tail_size + 5u;
    if (tail_off < 14 || buf[9] != 0)
        return INQ_FMT_ERR_BAD_DATA;
    uint32_t version = inq_u32le(buf + 5);
    if (version != 6645)
        return INQ_FMT_ERR_UNSUPPORTED;
    uint32_t count = inq_u32le(buf + 10);
    if (count > INQ_LP2_MAX_FRAMES)
        return INQ_FMT_ERR_OVERFLOW;
    if (count > (tail_off - 14) / 4)
        return INQ_FMT_ERR_TRUNCATED;

    if (count) {
        out->frames = calloc(count, sizeof *out->frames);
        if (!out->frames)
            return INQ_FMT_ERR_OOM;
    }
    out->is_base_char = is_base_char;
    out->version = version;
    out->tail_off = tail_off;
    out->frame_count = count;

    enum inq_fmt_err err = parse_frames(buf, out);
    if (err == INQ_FMT_OK)
        err = is_base_char ? parse_base_tail(buf, len, out) : parse_equip_tail(buf, len, out);
    if (err != INQ_FMT_OK)
        inq_lp2_free(out);
    return err;
}

enum inq_fmt_err inq_lp2_validate_base_refs(const struct inq_lp2 *lp2,
                                            const uint32_t source_frame_counts[7])
{
    if (!lp2 || !source_frame_counts)
        return INQ_FMT_ERR_INVALID_ARG;
    if (!lp2->is_base_char)
        return INQ_FMT_OK;
    for (size_t s = 0; s < lp2->base_slot_count; ++s) {
        const struct inq_lp2_base_slot *slot = &lp2->base_slots[s];
        if (!slot->present)
            continue;
        for (size_t f = 0; f < slot->frame_count; ++f) {
            const struct inq_lp2_base_frame *bf = &slot->frames[f];
            if (bf->ref_kind >= 7u || bf->frame_idx >= source_frame_counts[bf->ref_kind])
                return INQ_FMT_ERR_BAD_DATA;
        }
    }
    return INQ_FMT_OK;
}

enum inq_fmt_err inq_lp2_decode_frame_rgba(const uint8_t *buf, size_t len,
                                         const struct inq_lp2 *lp2, uint32_t frame_idx,
                                         uint8_t *rgba_out, size_t rgba_cap,
                                         uint8_t *z_out_opt, size_t z_cap)
{
    if (!buf || !lp2 || !lp2->frames || frame_idx >= lp2->frame_count || !rgba_out)
        return INQ_FMT_ERR_INVALID_ARG;
    const struct inq_lp2_frame_desc *frame = &lp2->frames[frame_idx];
    if (frame->empty)
        return INQ_FMT_OK;
    if (!frame->w || !frame->h)
        return INQ_FMT_ERR_BAD_DATA;
    if (z_out_opt && (!frame->z_len || !frame->z_pixel_count))
        return INQ_FMT_ERR_BAD_DATA;
    if (frame->w > INQ_LP2_MAX_DIM || frame->h > INQ_LP2_MAX_DIM)
        return INQ_FMT_ERR_OVERFLOW;
    size_t area = (size_t)frame->w * frame->h;
    size_t z_needed = frame->z_pixel_count > area ? frame->z_pixel_count : area;
    if (z_needed > INQ_LP2_MAX_PIXELS)
        return INQ_FMT_ERR_OVERFLOW;
    if (rgba_cap < area * 4 || (z_out_opt && z_cap < z_needed))
        return INQ_FMT_ERR_INVALID_ARG;
    if (frame->color_offset > len || frame->color_len > len - frame->color_offset ||
        frame->z_offset > len || frame->z_len > len - frame->z_offset)
        return INQ_FMT_ERR_TRUNCATED;

    memset(rgba_out, 0, area * 4);
    if (z_out_opt)
        memset(z_out_opt, 0, z_needed);
    size_t pixels;
    enum inq_fmt_err err = walk_rle(buf + frame->color_offset, frame->color_len,
                                    2, area, area, &pixels, rgba_out);
    if (err != INQ_FMT_OK)
        return err;
    if (pixels != area)
        return INQ_FMT_ERR_BAD_DATA;
    if (z_out_opt) {
        if (!frame->z_len || !frame->z_pixel_count)
            return INQ_FMT_ERR_BAD_DATA;
        err = walk_rle(buf + frame->z_offset, frame->z_len, 1,
                       z_needed, z_needed, &pixels, z_out_opt);
        if (err != INQ_FMT_OK)
            return err;
        if (pixels != frame->z_pixel_count || (!frame->z_area_mismatch && pixels != area))
            return INQ_FMT_ERR_BAD_DATA;
    }
    return INQ_FMT_OK;
}
