/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "fmt/fmt_img_internal.h"

#include <stdlib.h>
#include <string.h>

static const uint8_t lut5to8[32] = {
    0, 8, 16, 25, 33, 41, 49, 58, 66, 74, 82, 90, 99, 107, 115, 123,
    132, 140, 148, 156, 165, 173, 181, 189, 197, 206, 214, 222, 230, 239, 247, 255
};

const char *inq_fmt_err_str(enum inq_fmt_err err)
{
    switch (err) {
    case INQ_FMT_OK: return "ok";
    case INQ_FMT_ERR_INVALID_ARG: return "invalid argument";
    case INQ_FMT_ERR_TRUNCATED: return "truncated input";
    case INQ_FMT_ERR_BAD_MAGIC: return "bad magic";
    case INQ_FMT_ERR_UNSUPPORTED: return "unsupported format";
    case INQ_FMT_ERR_BAD_DATA: return "invalid data";
    case INQ_FMT_ERR_OVERFLOW: return "size overflow";
    case INQ_FMT_ERR_OOM: return "out of memory";
    case INQ_FMT_ERR_IS_ANIM: return "animation";
    }
    return "unknown error";
}

void inq_img_rgba_free(struct inq_img_rgba *img)
{
    if (img) {
        free(img->rgba);
        *img = (struct inq_img_rgba){0};
    }
}

enum inq_fmt_err inq_tga_probe(const uint8_t *buf, size_t len, struct inq_img_info *info)
{
    size_t npx;
    if (!buf || !info) return INQ_FMT_ERR_INVALID_ARG;
    if (len >= 4u && memcmp(buf, "ANIM", 4u) == 0) return INQ_FMT_ERR_IS_ANIM;
    if (len < 18u) return INQ_FMT_ERR_TRUNCATED;
    uint8_t type = buf[2], bpp = buf[16];
    uint32_t w = inq_u16le(buf + 12), h = inq_u16le(buf + 14);
    if (buf[1] || (type != 2u && type != 10u) ||
        (bpp != 16u && bpp != 24u && bpp != 32u)) return INQ_FMT_ERR_UNSUPPORTED;
    if (!w || !h || w > INQ_FMT_IMG_MAX_DIM || h > INQ_FMT_IMG_MAX_DIM)
        return INQ_FMT_ERR_BAD_DATA;
    if (!inq_mul_size(w, h, &npx) || npx > INQ_FMT_IMG_MAX_PIXELS)
        return INQ_FMT_ERR_OVERFLOW;
    if (18u + (size_t)buf[0] > len) return INQ_FMT_ERR_TRUNCATED;
    *info = (struct inq_img_info){
        .w = w, .h = h, .bpp = bpp, .has_alpha = bpp != 24u,
        .top_down = (buf[17] & 0x20u) != 0, .rle = type == 10u,
    };
    return INQ_FMT_OK;
}

static void write_pixel(uint8_t *dst, const uint8_t *src, size_t bypp)
{
    if (bypp == 2u) {
        unsigned value = inq_u16le(src);
        dst[0] = lut5to8[(value >> 10) & 31u];
        dst[1] = lut5to8[(value >> 5) & 31u];
        dst[2] = lut5to8[value & 31u];
        dst[3] = (value & 0x8000u) ? 255u : 0u;
    } else {
        dst[0] = src[2];
        dst[1] = src[1];
        dst[2] = src[0];
        dst[3] = bypp == 4u ? src[3] : 255u;
    }
}

enum inq_fmt_err inq_tga_decode_into(const uint8_t *buf, size_t len, uint8_t *dst_rgba,
                                    size_t dst_cap, struct inq_img_info *info)
{
    struct inq_img_info tmp;
    enum inq_fmt_err err = inq_tga_probe(buf, len, &tmp);
    if (err != INQ_FMT_OK) return err;
    if (!dst_rgba) return INQ_FMT_ERR_INVALID_ARG;
    size_t npx = (size_t)tmp.w * tmp.h, req;
    if (!inq_mul_size(npx, 4u, &req) || req > dst_cap) return INQ_FMT_ERR_OVERFLOW;
    size_t off = 18u + (size_t)buf[0], bypp = tmp.bpp / 8u;
    bool right_to_left = (buf[17] & 0x10u) != 0;
    size_t row = 0u, col = 0u;
    for (size_t got = 0; got < npx;) {
        size_t run = npx - got;
        bool repeat = false;
        if (tmp.rle) {
            if (off == len) return INQ_FMT_ERR_TRUNCATED;
            uint8_t packet = buf[off++];
            run = (packet & 0x7fu) + 1u;
            repeat = (packet & 0x80u) != 0;
            if (run > npx - got) return INQ_FMT_ERR_BAD_DATA;
        }
        size_t payload = (repeat ? 1u : run) * bypp;
        if (payload > len - off) return INQ_FMT_ERR_TRUNCATED;
        for (size_t i = 0; i < run; ++i, ++got) {
            size_t dst_row = tmp.top_down ? row : tmp.h - 1u - row;
            size_t dst_col = right_to_left ? tmp.w - 1u - col : col;
            write_pixel(dst_rgba + (dst_row * tmp.w + dst_col) * 4u,
                        buf + off + (repeat ? 0u : i * bypp), bypp);
            if (++col == tmp.w) { col = 0u; ++row; }
        }
        off += payload;
    }
    if (info) *info = tmp;
    return INQ_FMT_OK;
}

enum inq_fmt_err inq_tga_decode(const uint8_t *buf, size_t len, struct inq_img_rgba *out)
{
    if (!out) return INQ_FMT_ERR_INVALID_ARG;
    *out = (struct inq_img_rgba){0};
    struct inq_img_info info;
    enum inq_fmt_err err = inq_tga_probe(buf, len, &info);
    if (err != INQ_FMT_OK) return err;
    size_t req;
    if (!inq_mul_size((size_t)info.w * info.h, 4u, &req) || req > INQ_FMT_IMG_MAX_BYTES)
        return INQ_FMT_ERR_OVERFLOW;
    uint8_t *rgba = malloc(req);
    if (!rgba) return INQ_FMT_ERR_OOM;
    err = inq_tga_decode_into(buf, len, rgba, req, NULL);
    if (err == INQ_FMT_OK)
        *out = (struct inq_img_rgba){.w = info.w, .h = info.h, .rgba = rgba, .size_bytes = req};
    else
        free(rgba);
    return err;
}
