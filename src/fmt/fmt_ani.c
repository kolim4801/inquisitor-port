/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "fmt/fmt_img_internal.h"
#include "core/core.h"

#include <stdlib.h>
#include <string.h>

bool inq_fmt_norm_path(const char *src, size_t src_len, char *dst, size_t dst_cap)
{
    if (!src || !dst || !src_len || !dst_cap ||
        src_len >= INQ_FMT_PATH_MAX || src_len >= dst_cap ||
        memchr(src, '\0', src_len))
        return false;
    for (size_t i = 0; i < src_len; ++i) {
        char c = src[i];
        if (c == '\\')
            c = '/';
        else if (c >= 'A' && c <= 'Z')
            c = (char)(c + ('a' - 'A'));
        dst[i] = c;
    }
    dst[src_len] = '\0';
    return true;
}

void inq_ani_free(struct inq_ani *ani)
{
    if (ani) {
        free(ani->frames);
        free(ani->fx_keyframes);
        *ani = (struct inq_ani){0};
    }
}

enum pdc_mode { PDC_STANDALONE = 0, PDC_CONTAINER, PDC_LGFX };

static enum inq_fmt_err parse_pdc(const uint8_t *buf, size_t len, size_t *pos,
                                   enum pdc_mode mode, bool has_more_siblings,
                                   struct inq_ani *out)
{
    size_t p = *pos;
    if (len - p < 24)
        return INQ_FMT_ERR_TRUNCATED;
    uint32_t pdc_ver = inq_u32le(buf + p);
    uint32_t cnt = inq_u32le(buf + p + 20);
    if (cnt > INQ_FMT_ANI_MAX_FRAMES)
        return INQ_FMT_ERR_OVERFLOW;
    out->pdc_count = cnt;
    p += 24;
    for (uint32_t i = 0; i < cnt; ++i) {
        if (len - p < 17)
            return INQ_FMT_ERR_TRUNCATED;
        uint32_t slen = inq_u32le(buf + p + 13);
        if (slen > len - p - 17)
            return INQ_FMT_ERR_TRUNCATED;
        if (!slen || slen >= INQ_FMT_PATH_MAX || memchr(buf + p + 17, '\0', slen))
            return INQ_FMT_ERR_BAD_DATA;
        p += 17 + slen;
    }
    if (mode == PDC_STANDALONE) {
        if (len - p < 6u)
            return INQ_FMT_ERR_TRUNCATED;
        if (len - p == 6u || len - p == 14u) {
            *pos = len;
            return INQ_FMT_OK;
        }
        return INQ_FMT_ERR_BAD_DATA;
    }
    if (mode == PDC_CONTAINER) {
        size_t suffix = has_more_siblings ? 5u : 9u;
        if (len - p < 6u + suffix)
            return INQ_FMT_ERR_TRUNCATED;
        for (size_t tail = 6u; tail <= 14u; tail += 8u) {
            if (tail > len - p || len - (p + tail) < suffix)
                continue;
            size_t end = p + tail;
            if (has_more_siblings ? (buf[end] <= 1u && !memcmp(buf + end + 1u, "ANIM", 4u))
                                  : (buf[end] == 0u)) {
                *pos = end;
                return INQ_FMT_OK;
            }
        }
        return INQ_FMT_ERR_BAD_DATA;
    }
    if (pdc_ver > 1u)
        return INQ_FMT_ERR_UNSUPPORTED;
    size_t tail = (pdc_ver == 1u) ? 14u : 6u;
    if (has_more_siblings) {
        if (len - p < tail + 5u)
            return INQ_FMT_ERR_TRUNCATED;
        size_t end = p + tail;
        if (buf[end] <= 1u && !memcmp(buf + end + 1u, "ANIM", 4u)) {
            *pos = end;
            return INQ_FMT_OK;
        }
        return INQ_FMT_ERR_BAD_DATA;
    }
    if (len - p < tail)
        return INQ_FMT_ERR_TRUNCATED;
    *pos = p + tail;
    return INQ_FMT_OK;
}

static enum inq_fmt_err alloc_frames(struct inq_ani *out, uint32_t cnt)
{
    if (cnt > INQ_FMT_ANI_MAX_FRAMES)
        return INQ_FMT_ERR_OVERFLOW;
    if (cnt) {
        out->frames = calloc(cnt, sizeof *out->frames);
        if (!out->frames)
            return INQ_FMT_ERR_OOM;
    }
    out->frame_count = cnt;
    return INQ_FMT_OK;
}

static enum inq_fmt_err parse_frame(const uint8_t *buf, size_t len, size_t *pos,
                                     uint32_t ver, struct inq_ani_frame *frame)
{
    size_t p = *pos;
    if (ver) {
        if (len - p < 5)
            return INQ_FMT_ERR_TRUNCATED;
        if (buf[p] > 1)
            return INQ_FMT_ERR_BAD_DATA;
        frame->has_quad = buf[p];
        frame->delay_ms = inq_u32le(buf + p + 1);
        p += 5;
        size_t coords = frame->has_quad ? 32u : 8u;
        if (len - p < coords)
            return INQ_FMT_ERR_TRUNCATED;
        frame->dx = inq_i32le(buf + p);
        frame->dy = inq_i32le(buf + p + 4);
        if (frame->has_quad) {
            for (size_t q = 0; q < 8; ++q)
                frame->quad[q] = inq_i32le(buf + p + q * 4u);
        }
        p += coords;
    }
    size_t trailing = ver ? 8u : 36u;
    if (len - p < 4 + trailing)
        return INQ_FMT_ERR_TRUNCATED;
    uint32_t slen = inq_u32le(buf + p);
    p += 4;
    if (slen > len - p - trailing)
        return INQ_FMT_ERR_TRUNCATED;
    if (slen == 0) {
        frame->path[0] = '\0';
    } else if (!inq_fmt_norm_path((const char *)buf + p, slen, frame->path, sizeof frame->path)) {
        return INQ_FMT_ERR_BAD_DATA;
    }
    size_t plen = strlen(frame->path);
    frame->path_len = (uint16_t)plen;
    frame->cache_key = inq_img_cache_key_norm(frame->path, plen, false);
    p += slen;
    if (!ver) {
        frame->dx = inq_i32le(buf + p);
        frame->dy = inq_i32le(buf + p + 4);
        frame->delay_ms = inq_u32le(buf + p + 32);
    }
    *pos = p + trailing;
    return INQ_FMT_OK;
}

static enum inq_fmt_err parse_anim(const uint8_t *buf, size_t len, size_t *pos,
                                    enum pdc_mode mode, bool has_more_siblings,
                                    size_t max_frames, struct inq_ani *out)
{
    size_t p = *pos;
    if (len - p < 42)
        return INQ_FMT_ERR_TRUNCATED;
    out->version = inq_u32le(buf + p + 4);
    if (out->version > 1)
        return INQ_FMT_ERR_UNSUPPORTED;
    uint32_t fcnt = inq_u32le(buf + p + 38);
    if (fcnt > INQ_FMT_ANI_MAX_FRAMES || (size_t)fcnt > max_frames)
        return INQ_FMT_ERR_OVERFLOW;
    size_t min_frame = out->version ? 25u : 40u;
    if (len - p < 49u || (size_t)fcnt > (len - p - 49u) / min_frame)
        return INQ_FMT_ERR_TRUNCATED;
    enum inq_fmt_err status = alloc_frames(out, fcnt);
    if (status != INQ_FMT_OK)
        return status;
    for (size_t i = 0; i < 4; ++i)
        out->box[i] = inq_i32le(buf + p + 8u + i * 4u);
    p += 42;
    for (size_t i = 0; i < out->frame_count; ++i) {
        status = parse_frame(buf, len, &p, out->version, &out->frames[i]);
        if (status != INQ_FMT_OK)
            return status;
    }
    size_t footer_start = p;
    if (p >= len)
        return INQ_FMT_ERR_TRUNCATED;
    if (buf[p] > 1u)
        return INQ_FMT_ERR_BAD_DATA;
    out->has_zgrid = buf[p++];
    if (out->has_zgrid) {
        if (len - p < 28u)
            return INQ_FMT_ERR_TRUNCATED;
        uint32_t mw = inq_u32le(buf + p + 12u);
        uint32_t mh = inq_u32le(buf + p + 16u);
        uint32_t cw = inq_u32le(buf + p + 20u);
        uint32_t ch = inq_u32le(buf + p + 24u);
        if (mw > INQ_FMT_ZGRID_MAX_DIM || mh > INQ_FMT_ZGRID_MAX_DIM)
            return INQ_FMT_ERR_OVERFLOW;
        if ((uint64_t)mw * mh > (len - p - 28u) / 2u)
            return INQ_FMT_ERR_TRUNCATED;
        out->zgrid_mw = mw;
        out->zgrid_mh = mh;
        out->zgrid_cw = cw;
        out->zgrid_ch = ch;
        p += 28u + (size_t)mw * (size_t)mh * 2u;
    }
    if (len - p < 5u)
        return INQ_FMT_ERR_TRUNCATED;
    out->blend_mode = buf[p];
    out->blend_flags = buf[p + 1u];
    p += 4u;
    if (buf[p] > 1u)
        return INQ_FMT_ERR_BAD_DATA;
    out->has_fx = buf[p++];
    if (out->has_fx) {
        if (len - p < 8u)
            return INQ_FMT_ERR_TRUNCATED;
        uint32_t kind = inq_u32le(buf + p + 4u);
        if (kind == 1u) {
            if (len - p < 21u)
                return INQ_FMT_ERR_TRUNCATED;
            uint32_t kf_cnt = inq_u32le(buf + p + 17u);
            if (kf_cnt > INQ_FMT_FX_MAX_KEYFRAMES)
                return INQ_FMT_ERR_OVERFLOW;
            size_t fx_size = 25u + (size_t)kf_cnt * 20u;
            if (len - p < fx_size)
                return INQ_FMT_ERR_TRUNCATED;
            out->fx_kind = 1u;
            out->fx_keyframe_count = kf_cnt;
            if (kf_cnt > 0u) {
                out->fx_keyframes = calloc(kf_cnt, sizeof(*out->fx_keyframes));
                if (!out->fx_keyframes)
                    return INQ_FMT_ERR_OOM;
                for (size_t k = 0u; k < kf_cnt; ++k) {
                    const uint8_t *rec = buf + p + 21u + k * 20u;
                    struct inq_ani_fx_keyframe *keyframe = &out->fx_keyframes[k];
                    for (size_t c = 0u; c < 4u; ++c) {
                        const uint8_t *bgra = rec + c * 4u;
                        keyframe->corner_rgba[c][0] = bgra[2];
                        keyframe->corner_rgba[c][1] = bgra[1];
                        keyframe->corner_rgba[c][2] = bgra[0];
                        keyframe->corner_rgba[c][3] = bgra[3];
                    }
                    keyframe->delay_ms = inq_u32le(rec + 16u);
                }
                memcpy(out->fx_corner_rgba, out->fx_keyframes[0].corner_rgba,
                       sizeof(out->fx_corner_rgba));
                out->has_fx_color = 1u;
            }
            p += fx_size;
        } else if (kind == 2u) {
            if (len - p < 23u)
                return INQ_FMT_ERR_TRUNCATED;
            out->fx_kind = 2u;
            out->fx_keyframe_count = 0u;
            p += 23u;
        } else {
            return INQ_FMT_ERR_UNSUPPORTED;
        }
    }
    if (p == len)
        return INQ_FMT_ERR_TRUNCATED;
    if (buf[p] > 1)
        return INQ_FMT_ERR_BAD_DATA;
    out->has_pdc = buf[p++];
    if (out->has_pdc) {
        status = parse_pdc(buf, len, &p, mode, has_more_siblings, out);
        if (status != INQ_FMT_OK)
            return status;
    }
    struct inq_hash64 fh;
    inq_hash64_init(&fh);
    inq_hash64_bytes(&fh, buf + footer_start, p - footer_start);
    out->footer_hash = inq_hash64_finish(&fh);
    *pos = p;
    return INQ_FMT_OK;
}

static enum inq_fmt_err parse_ax(const uint8_t *buf, size_t len, size_t *pos,
                                  struct inq_ani *out)
{
    const uint8_t *base = buf + *pos;
    size_t size = len - *pos;
    if (memcmp(base, "A00", 3) || base[3] < '2' || base[3] > '6')
        return INQ_FMT_ERR_BAD_MAGIC;
    if (size < 8)
        return INQ_FMT_ERR_TRUNCATED;
    out->kind = (enum inq_ani_kind)(INQ_ANI_KIND_A002 + base[3] - '2');
    out->version = inq_u32le(base + 4);
    size_t count_at;
    switch (out->kind) {
    case INQ_ANI_KIND_A002: count_at = 57; break;
    case INQ_ANI_KIND_A004: count_at = out->version == 0 ? 45u : 65u; break;
    case INQ_ANI_KIND_A006: count_at = 40; break;
    default: count_at = 45; break;
    }
    size_t offs = count_at + 4;
    if (size < offs)
        return INQ_FMT_ERR_TRUNCATED;
    uint32_t cnt = inq_u32le(base + count_at);
    if (cnt > INQ_FMT_ANI_MAX_FRAMES)
        return INQ_FMT_ERR_OVERFLOW;
    if (cnt > (size - offs) / 4)
        return INQ_FMT_ERR_TRUNCATED;
    if (!cnt)
        return INQ_FMT_ERR_BAD_DATA;
    enum inq_fmt_err status = alloc_frames(out, cnt);
    if (status != INQ_FMT_OK)
        return status;
    size_t table_end = offs + (size_t)cnt * 4;
    for (size_t i = 0; i < cnt; ++i) {
        size_t off = inq_u32le(base + offs + i * 4);
        size_t next = i + 1 < cnt ? inq_u32le(base + offs + (i + 1) * 4) : size;
        if (off < table_end || next > size || off > next)
            return INQ_FMT_ERR_BAD_DATA;
        if (off > size - 6u || next - off < 7u)
            return INQ_FMT_ERR_TRUNCATED;
        if (off > UINT32_MAX - 6u)
            return INQ_FMT_ERR_OVERFLOW;
        if (inq_u32le(base + off + 2) != off + 6u)
            return INQ_FMT_ERR_BAD_DATA;
        struct inq_ani_frame *frame = &out->frames[i];
        frame->color_key = inq_u16le(base + off);
        const char *path = (const char *)base + off + 6;
        const char *end = memchr(path, '\0', next - off - 6);
        if (!end || !inq_fmt_norm_path(path, (size_t)(end - path),
                                      frame->path, sizeof frame->path))
            return INQ_FMT_ERR_BAD_DATA;
        size_t plen = strlen(frame->path);
        frame->path_len = (uint16_t)plen;
        frame->cache_key = inq_img_cache_key_norm(frame->path, plen, false);
    }
    *pos = len;
    return INQ_FMT_OK;
}

static enum inq_fmt_err parse_cursor_mode(const uint8_t *buf, size_t len, size_t *pos,
                                          enum pdc_mode mode, bool has_more_siblings,
                                          size_t max_frames, struct inq_ani *out)
{
    if (!out)
        return INQ_FMT_ERR_INVALID_ARG;
    *out = (struct inq_ani){0};
    if (!buf || !pos || *pos > len)
        return INQ_FMT_ERR_INVALID_ARG;
    if (len - *pos < 4)
        return INQ_FMT_ERR_TRUNCATED;
    enum inq_fmt_err status = INQ_FMT_ERR_BAD_MAGIC;
    if (!memcmp(buf + *pos, "ANIM", 4))
        status = parse_anim(buf, len, pos, mode, has_more_siblings, max_frames, out);
    else if (mode == PDC_STANDALONE)
        status = parse_ax(buf, len, pos, out);
    if (status != INQ_FMT_OK)
        inq_ani_free(out);
    return status;
}

enum inq_fmt_err inq_ani_parse_cursor(const uint8_t *buf, size_t len, size_t *pos,
                                     bool embedded, bool has_more_siblings,
                                     struct inq_ani *out)
{
    return parse_cursor_mode(buf, len, pos, embedded ? PDC_CONTAINER : PDC_STANDALONE,
                             has_more_siblings, INQ_FMT_ANI_MAX_FRAMES, out);
}

enum inq_fmt_err inq_ani_parse_lgfx_cursor(const uint8_t *buf, size_t len, size_t *pos,
                                          bool has_more_siblings, size_t max_frames,
                                          struct inq_ani *out)
{
    return parse_cursor_mode(buf, len, pos, PDC_LGFX, has_more_siblings, max_frames, out);
}

enum inq_fmt_err inq_ani_parse(const uint8_t *buf, size_t len, struct inq_ani *out)
{
    size_t pos = 0;
    enum inq_fmt_err status = inq_ani_parse_cursor(buf, len, &pos, false, false, out);
    if (status != INQ_FMT_OK)
        return status;
    if (pos == len) {
        out->enabled = 1u;
        return INQ_FMT_OK;
    }
    inq_ani_free(out);
    return INQ_FMT_ERR_BAD_DATA;
}
