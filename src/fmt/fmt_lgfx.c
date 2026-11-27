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
                    status = inq_ani_parse_cursor(buf, len, &p, true,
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
    if (out->tail_bytes >= 9u) {
        out->has_tail_counts = 1;
        out->root_grp_count = inq_u32le(buf + p + 1u);
        out->root_widget_count = inq_u32le(buf + p + 5u);
    }
    return INQ_FMT_OK;
}
