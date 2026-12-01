/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "fmt/fmt_img_internal.h"

#include <stdlib.h>
#include <string.h>

void inq_lgfx_free(struct inq_lgfx *lgfx)
{
    if (!lgfx)
        return;
    for (size_t i = 0; i < lgfx->anim_count; ++i)
        inq_ani_free(&lgfx->anims[i]);
    free(lgfx->anims);
    memset(lgfx, 0, sizeof(*lgfx));
}

enum inq_fmt_err inq_lgfx_parse(const uint8_t *buf, size_t len,
                               struct inq_lgfx *out)
{
    if (!buf || !out)
        return INQ_FMT_ERR_INVALID_ARG;
    memset(out, 0, sizeof(*out));
    if (len < 59u)
        return INQ_FMT_ERR_TRUNCATED;
    if (memcmp(buf, "LGFX", 4u) != 0)
        return INQ_FMT_ERR_BAD_MAGIC;
    uint32_t version = inq_u32le(buf + 4u);
    if (version != 1u)
        return INQ_FMT_ERR_UNSUPPORTED;

    uint32_t nlen = inq_u32le(buf + 30u);
    if (nlen == 0u || nlen >= INQ_FMT_PATH_MAX)
        return INQ_FMT_ERR_BAD_DATA;
    if ((size_t)nlen > len - 59u)
        return INQ_FMT_ERR_TRUNCATED;
    if (memchr(buf + 34u, '\0', nlen))
        return INQ_FMT_ERR_BAD_DATA;

    size_t p = 55u + (size_t)nlen;
    uint32_t anim_cnt = inq_u32le(buf + p);
    p += 4u;
    if (anim_cnt > INQ_FMT_LGFX_MAX_ANIMS)
        return INQ_FMT_ERR_OVERFLOW;

    out->version = version;
    out->root_tag = buf[8];
    for (size_t i = 0; i < 4u; ++i)
        out->root_rect[i] = inq_i32le(buf + 9u + i * 4u);
    out->root_id = inq_u32le(buf + 25u);
    out->root_flag = buf[29];
    memcpy(out->root_name, buf + 34u, nlen);
    out->root_name[nlen] = '\0';

    if (anim_cnt > 0u) {
        out->anims = calloc(anim_cnt, sizeof(*out->anims));
        if (!out->anims) {
            inq_lgfx_free(out);
            return INQ_FMT_ERR_OOM;
        }
        for (uint32_t i = 0; i < anim_cnt; ++i) {
            enum inq_fmt_err status = INQ_FMT_ERR_TRUNCATED;
            if (p < len) {
                uint8_t en = buf[p++];
                status = INQ_FMT_ERR_BAD_DATA;
                if (en <= 1u)
                    status = inq_ani_parse_lgfx_cursor(buf, len, &p,
                                                       i + 1u < anim_cnt, &out->anims[i]);
            }
            if (status != INQ_FMT_OK) {
                inq_ani_free(&out->anims[i]);
                inq_lgfx_free(out);
                return status;
            }
            out->anim_count = i + 1u;
        }
    }

    out->tail_offset = p;
    out->tail_bytes = len - p;
    enum inq_fmt_err tail_err = inq_lgfx_validate_root_tail(buf, len, p, out);
    if (tail_err != INQ_FMT_OK) {
        inq_lgfx_free(out);
        return tail_err;
    }
    return INQ_FMT_OK;
}

enum inq_fmt_err inq_lgfx_validate_root_tail(const uint8_t *buf, size_t len,
                                             size_t pos, struct inq_lgfx *out)
{
    if (!buf || pos >= len)
        return INQ_FMT_ERR_TRUNCATED;

    size_t counts_offset;
    uint32_t mw = 0u, mh = 0u, cw = 0u, ch = 0u;
    if (buf[pos] == 1u) {
        if (len - pos < 29u)
            return INQ_FMT_ERR_TRUNCATED;
        mw = inq_u32le(buf + pos + 13u);
        mh = inq_u32le(buf + pos + 17u);
        cw = inq_u32le(buf + pos + 21u);
        ch = inq_u32le(buf + pos + 25u);
        if (mw > INQ_FMT_ZGRID_MAX_DIM || mh > INQ_FMT_ZGRID_MAX_DIM)
            return INQ_FMT_ERR_OVERFLOW;
        if ((uint64_t)mw * mh > (len - pos - 29u) / 2u)
            return INQ_FMT_ERR_TRUNCATED;
        counts_offset = pos + 29u + (size_t)mw * (size_t)mh * 2u;
    } else if (buf[pos] == 0u) {
        counts_offset = pos + 1u;
    } else {
        return INQ_FMT_ERR_BAD_DATA;
    }

    /* Root ends with sequential [u32 count][items] lists List 0..List 6 (28B when empty). */
    if (len - counts_offset < 28u)
        return INQ_FMT_ERR_TRUNCATED;
    size_t avail = len - counts_offset - 28u;
    uint32_t root_grp = inq_u32le(buf + counts_offset);
    uint32_t root_widget = inq_u32le(buf + counts_offset + 4u);
    if (root_grp > 0u)
        return INQ_FMT_ERR_UNSUPPORTED;
    if (root_widget > 0u) {
        if (root_widget > INQ_FMT_LGFX_MAX_ANIMS)
            return INQ_FMT_ERR_OVERFLOW;
        if ((uint64_t)root_widget * 25u > (uint64_t)avail)
            return INQ_FMT_ERR_TRUNCATED;
    } else {
        uint32_t c2 = inq_u32le(buf + counts_offset + 8u);
        uint32_t c3 = inq_u32le(buf + counts_offset + 12u);
        uint32_t c4 = inq_u32le(buf + counts_offset + 16u);
        uint32_t c5 = inq_u32le(buf + counts_offset + 20u);
        uint32_t c6 = inq_u32le(buf + counts_offset + 24u);
        if (c2 > 0u)
            return INQ_FMT_ERR_UNSUPPORTED;
        if (c3 > 0u) {
            if (c3 > INQ_FMT_LGFX_MAX_ANIMS)
                return INQ_FMT_ERR_OVERFLOW;
            if ((uint64_t)c3 * 18u > (uint64_t)avail)
                return INQ_FMT_ERR_TRUNCATED;
        } else if (c4 > 0u) {
            if (c4 > INQ_FMT_LGFX_MAX_ANIMS)
                return INQ_FMT_ERR_OVERFLOW;
            if ((uint64_t)c4 * 56u > (uint64_t)avail)
                return INQ_FMT_ERR_TRUNCATED;
        } else if (c5 > 0u) {
            return INQ_FMT_ERR_UNSUPPORTED;
        } else if (c6 > 0u) {
            if (c6 > INQ_FMT_LGFX_MAX_ANIMS)
                return INQ_FMT_ERR_OVERFLOW;
            if ((uint64_t)c6 * 37u > (uint64_t)avail)
                return INQ_FMT_ERR_TRUNCATED;
            if ((uint64_t)c6 * 37u < (uint64_t)avail)
                return INQ_FMT_ERR_BAD_DATA;
        } else if (avail != 0u) {
            return INQ_FMT_ERR_BAD_DATA;
        }
    }

    if (out) {
        if (buf[pos] == 1u) {
            out->has_zgrid = 1u;
            out->zgrid_mw = mw;
            out->zgrid_mh = mh;
            out->zgrid_cw = cw;
            out->zgrid_ch = ch;
        }
        out->has_tail_counts = 1u;
        out->root_grp_count = root_grp;
        out->root_widget_count = root_widget;
    }
    return INQ_FMT_OK;
}
