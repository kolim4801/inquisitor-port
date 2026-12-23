/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "fmt/fmt_img_internal.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

static enum inq_fmt_err bmp_layout(const uint8_t *buf, size_t len,
                              struct inq_img_info *info, size_t *off,
                              size_t *stride)
{
    if (!buf || !info) return INQ_FMT_ERR_INVALID_ARG;
    if (len < 54u) return INQ_FMT_ERR_TRUNCATED;
    if (buf[0] != 'B' || buf[1] != 'M') return INQ_FMT_ERR_BAD_MAGIC;
    uint32_t offset = inq_u32le(buf + 10), hdr_sz = inq_u32le(buf + 14);
    if (hdr_sz < 40u || hdr_sz > len - 14u || offset < 14u + (size_t)hdr_sz)
        return INQ_FMT_ERR_BAD_DATA;
    if (offset > len) return INQ_FMT_ERR_TRUNCATED;
    uint16_t bpp = inq_u16le(buf + 28);
    if (inq_u16le(buf + 26) != 1u || inq_u32le(buf + 30) ||
        (bpp != 24u && bpp != 32u)) return INQ_FMT_ERR_UNSUPPORTED;
    int32_t raw_w = inq_i32le(buf + 18), raw_h = inq_i32le(buf + 22);
    if (raw_w <= 0 || raw_h == 0 || raw_h == INT32_MIN) return INQ_FMT_ERR_BAD_DATA;
    uint32_t w = (uint32_t)raw_w;
    uint32_t h = raw_h < 0 ? (uint32_t)(-(int64_t)raw_h) : (uint32_t)raw_h;
    size_t npx, row, bytes;
    if (w > INQ_FMT_IMG_MAX_DIM || h > INQ_FMT_IMG_MAX_DIM)
        return INQ_FMT_ERR_BAD_DATA;
    if (!inq_mul_size(w, h, &npx) || npx > INQ_FMT_IMG_MAX_PIXELS ||
        !inq_mul_size(w, bpp / 8u, &row) || row > SIZE_MAX - 3u)
        return INQ_FMT_ERR_OVERFLOW;
    row = (row + 3u) & ~(size_t)3u;
    if (!inq_mul_size(row, h, &bytes) || bytes > len - offset)
        return INQ_FMT_ERR_TRUNCATED;
    *info = (struct inq_img_info){w, h, (uint8_t)bpp, bpp == 32u, raw_h < 0, 0};
    *off = offset;
    *stride = row;
    return INQ_FMT_OK;
}

enum inq_fmt_err inq_bmp_probe(const uint8_t *buf, size_t len, struct inq_img_info *info)
{
    size_t off, stride;
    return bmp_layout(buf, len, info, &off, &stride);
}

enum inq_fmt_err inq_bmp_decode_into(const uint8_t *buf, size_t len,
                                    uint8_t *dst_rgba, size_t dst_cap,
                                    struct inq_img_info *info)
{
    struct inq_img_info info_tmp;
    size_t off, stride, bytes;
    if (!dst_rgba) return INQ_FMT_ERR_INVALID_ARG;
    enum inq_fmt_err err = bmp_layout(buf, len, &info_tmp, &off, &stride);
    if (err != INQ_FMT_OK) return err;
    if (!inq_mul_size((size_t)info_tmp.w * info_tmp.h, 4u, &bytes) ||
        bytes > INQ_FMT_IMG_MAX_BYTES || bytes > dst_cap) return INQ_FMT_ERR_OVERFLOW;
    size_t step = info_tmp.bpp / 8u;
    uint8_t *rgba = dst_rgba;
    for (uint32_t y = 0; y < info_tmp.h; ++y) {
        uint32_t src_y = info_tmp.top_down ? y : info_tmp.h - 1u - y;
        const uint8_t *src = buf + off + src_y * stride;
        for (uint32_t x = 0; x < info_tmp.w; ++x, src += step, rgba += 4) {
            rgba[0] = src[2];
            rgba[1] = src[1];
            rgba[2] = src[0];
            rgba[3] = step == 4u ? src[3] : 255u;
        }
    }
    if (info) *info = info_tmp;
    return INQ_FMT_OK;
}

enum inq_fmt_err inq_bmp_decode(const uint8_t *buf, size_t len, struct inq_img_rgba *out)
{
    struct inq_img_info info;
    size_t bytes;
    if (!out) return INQ_FMT_ERR_INVALID_ARG;
    *out = (struct inq_img_rgba){0};
    enum inq_fmt_err err = inq_bmp_probe(buf, len, &info);
    if (err != INQ_FMT_OK) return err;
    if (!inq_mul_size((size_t)info.w * info.h, 4u, &bytes) ||
        bytes > INQ_FMT_IMG_MAX_BYTES) return INQ_FMT_ERR_OVERFLOW;
    uint8_t *rgba = malloc(bytes);
    if (!rgba) return INQ_FMT_ERR_OOM;
    err = inq_bmp_decode_into(buf, len, rgba, bytes, NULL);
    if (err != INQ_FMT_OK) free(rgba);
    else *out = (struct inq_img_rgba){info.w, info.h, rgba, bytes};
    return err;
}

void inq_img_apply_luma_alpha(uint8_t *rgba, uint32_t w, uint32_t h)
{
    if (!rgba || w > INQ_FMT_IMG_MAX_DIM || h > INQ_FMT_IMG_MAX_DIM) return;
    for (size_t i = 0; i < (size_t)w * h; ++i, rgba += 4)
        rgba[3] = (uint8_t)((77u * rgba[0] + 150u * rgba[1] + 29u * rgba[2]) >> 8);
}

struct inq_img_slot { struct inq_img_info info; uint64_t cache_id; };
struct inq_img_cache { struct inq_lru_cache *lru; };

static _Atomic uint_least64_t g_next_img_cache_id = 1u;

uint64_t inq_img_cache_key_norm(const char *norm_path, size_t len, bool luma_alpha)
{
    struct inq_hash64 hash;
    inq_hash64_init(&hash);
    inq_hash64_bytes(&hash, norm_path, len);
    inq_hash64_u32_le(&hash, luma_alpha ? 1u : 0u);
    return inq_hash64_finish(&hash);
}

struct inq_img_cache *inq_img_cache_create(size_t max_bytes, size_t bucket_hint)
{
    size_t cap = (max_bytes == 0u || max_bytes > INQ_SPRITE_CACHE_MAX_BYTES)
        ? INQ_SPRITE_CACHE_MAX_BYTES : max_bytes;
    struct inq_img_cache *c = malloc(sizeof *c);
    if (c && !(c->lru = inq_lru_create(cap, bucket_hint))) {
        free(c);
        return NULL;
    }
    return c;
}

void inq_img_cache_destroy(struct inq_img_cache *c)
{
    if (c) inq_lru_destroy(c->lru);
    free(c);
}

void inq_img_cache_clear(struct inq_img_cache *c)
{
    if (c) inq_lru_clear(c->lru);
}

void inq_img_cache_begin_frame(struct inq_img_cache *c)
{
    if (c) inq_lru_begin_pin(c->lru);
}

void inq_img_cache_end_frame(struct inq_img_cache *c)
{
    if (c) inq_lru_end_pin(c->lru);
}

void inq_img_cache_stats(const struct inq_img_cache *c, struct inq_lru_stats *out)
{
    inq_lru_get_stats(c ? c->lru : NULL, out);
}

struct img_fill {
    struct inq_img_slot slot;
    const uint8_t *buf;
    size_t len;
    bool bmp, luma_alpha;
    enum inq_fmt_err err;
};

struct rgba_fill {
    struct inq_img_slot slot;
    const uint8_t *rgba;
};

static void fill_rgba(uint8_t *dst, size_t len, void *opaque)
{
    const struct rgba_fill *ctx = opaque;
    memcpy(dst, &ctx->slot, sizeof ctx->slot);
    memcpy(dst + sizeof ctx->slot, ctx->rgba, len - sizeof ctx->slot);
}

enum inq_fmt_err inq_img_cache_put_rgba(struct inq_img_cache *c, uint64_t key,
                                       const struct inq_img_info *info,
                                       const uint8_t *rgba, size_t rgba_bytes)
{
    if (!c || !info || !rgba || info->w == 0u || info->h == 0u)
        return INQ_FMT_ERR_INVALID_ARG;
    size_t npx, bytes;
    if (!inq_mul_size(info->w, info->h, &npx) || !inq_mul_size(npx, 4u, &bytes) ||
        bytes != rgba_bytes || bytes > INQ_FMT_IMG_MAX_BYTES ||
        bytes > SIZE_MAX - sizeof(struct inq_img_slot))
        return INQ_FMT_ERR_OVERFLOW;
    struct rgba_fill ctx = {.slot = {.info = *info}, .rgba = rgba};
    do {
        ctx.slot.cache_id =
            (uint64_t)atomic_fetch_add_explicit(&g_next_img_cache_id, 1u, memory_order_relaxed)
            & ((UINT64_C(1) << 62) - 1u);
    } while (ctx.slot.cache_id == 0u);
    if (!inq_lru_put_fill(c->lru, key, sizeof ctx.slot + bytes, 0u, fill_rgba, &ctx))
        return INQ_FMT_ERR_OOM;
    return INQ_FMT_OK;
}

static void fill_image(uint8_t *dst, size_t len, void *opaque)
{
    struct img_fill *ctx = opaque;
    uint8_t *rgba = dst + sizeof ctx->slot;
    size_t bytes = len - sizeof ctx->slot;
    memcpy(dst, &ctx->slot, sizeof ctx->slot);
    ctx->err = ctx->bmp ? inq_bmp_decode_into(ctx->buf, ctx->len, rgba, bytes, NULL)
                       : inq_tga_decode_into(ctx->buf, ctx->len, rgba, bytes, NULL);
    if (ctx->err == INQ_FMT_OK && ctx->luma_alpha)
        inq_img_apply_luma_alpha(rgba, ctx->slot.info.w, ctx->slot.info.h);
}

static enum inq_fmt_err put_image(struct inq_img_cache *c, uint64_t key,
                              const uint8_t *buf, size_t len, bool bmp, bool luma_alpha)
{
    if (!c) return INQ_FMT_ERR_INVALID_ARG;
    struct img_fill ctx = {.buf = buf, .len = len, .bmp = bmp, .luma_alpha = luma_alpha};
    struct inq_img_info *info = &ctx.slot.info;
    enum inq_fmt_err err = bmp ? inq_bmp_probe(buf, len, info) : inq_tga_probe(buf, len, info);
    if (err != INQ_FMT_OK) return err;
    size_t npx, bytes;
    if (!inq_mul_size(info->w, info->h, &npx) || !inq_mul_size(npx, 4u, &bytes) ||
        bytes > INQ_FMT_IMG_MAX_BYTES || bytes > SIZE_MAX - sizeof ctx.slot)
        return INQ_FMT_ERR_OVERFLOW;
    if (luma_alpha) info->has_alpha = 1u;
    do {
        ctx.slot.cache_id =
            (uint64_t)atomic_fetch_add_explicit(&g_next_img_cache_id, 1u, memory_order_relaxed)
            & ((UINT64_C(1) << 62) - 1u);
    } while (ctx.slot.cache_id == 0u);
    bool put_ok = inq_lru_put_fill(c->lru, key, sizeof ctx.slot + bytes, 0u, fill_image, &ctx);
    if (!put_ok) return INQ_FMT_ERR_OOM;
    if (ctx.err != INQ_FMT_OK) {
        inq_lru_remove(c->lru, key);
        return ctx.err;
    }
    return INQ_FMT_OK;
}

enum inq_fmt_err inq_img_cache_put_tga(struct inq_img_cache *c, uint64_t key,
                                  const uint8_t *buf, size_t len)
{
    return put_image(c, key, buf, len, false, false);
}

enum inq_fmt_err inq_img_cache_put_bmp(struct inq_img_cache *c, uint64_t key,
                                  const uint8_t *buf, size_t len, bool luma_alpha)
{
    return put_image(c, key, buf, len, true, luma_alpha);
}

const uint8_t *inq_img_cache_get(struct inq_img_cache *c, uint64_t key,
                                 struct inq_img_info *info)
{
    return inq_img_cache_get_id(c, key, info, NULL);
}

const uint8_t *inq_img_cache_get_id(struct inq_img_cache *c, uint64_t key,
                                    struct inq_img_info *info, uint64_t *out_id)
{
    size_t len;
    if (out_id) *out_id = 0u;
    if (!c) return NULL;
    const uint8_t *ptr = inq_lru_get(c->lru, key, &len, NULL);
    if (!ptr || len < sizeof(struct inq_img_slot)) return NULL;
    if (info) memcpy(info, ptr, sizeof *info);
    if (out_id) memcpy(out_id, ptr + offsetof(struct inq_img_slot, cache_id), sizeof *out_id);
    return ptr + sizeof(struct inq_img_slot);
}

bool inq_img_cache_peek_info(const struct inq_img_cache *c, uint64_t key,
                             struct inq_img_info *info)
{
    size_t len = 0u;
    if (!c || !info) return false;
    const uint8_t *ptr = inq_lru_peek(c->lru, key, &len, NULL);
    if (!ptr || len < sizeof(struct inq_img_slot)) return false;
    memcpy(info, ptr, sizeof *info);
    return true;
}
