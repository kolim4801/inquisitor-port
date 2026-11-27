/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "fmt/fmt_img_internal.h"

#include <stdlib.h>
#include <string.h>

static enum inq_fmt_err walk_chunk(const uint8_t *b, size_t end, size_t *pos,
                                  unsigned depth, uint32_t *chunks, uint32_t *pts)
{
    static const struct { uint8_t tag, hdr, stride; } layouts[] = {
        {0x0eu, 1u, 6u}, {0x2eu, 1u, 9u},
        {0x28u, 7u, 4u}, {0x08u, 4u, 7u},
    };

    if (depth > 8u || *chunks >= INQ_FMT_FPF_MAX_CHUNKS)
        return INQ_FMT_ERR_OVERFLOW;
    if (*pos >= end)
        return INQ_FMT_ERR_TRUNCATED;
    ++*chunks;
    uint8_t tag = b[*pos];
    if (tag == 0x20u) {
        if (end - *pos < 4u)
            return INQ_FMT_ERR_TRUNCATED;
        *pos += 4u;
        return walk_chunk(b, end, pos, depth + 1u, chunks, pts);
    }

    size_t i = 0;
    while (i < sizeof layouts / sizeof layouts[0] && layouts[i].tag != tag)
        ++i;
    if (i == sizeof layouts / sizeof layouts[0])
        return INQ_FMT_ERR_UNSUPPORTED;
    size_t hdr = layouts[i].hdr;
    if (end - *pos < hdr + 4u)
        return INQ_FMT_ERR_TRUNCATED;
    uint32_t cnt = inq_u32le(b + *pos + hdr);
    size_t span;
    if (cnt > INQ_FMT_FPF_MAX_POINTS - *pts ||
        !inq_mul_size(cnt, layouts[i].stride, &span))
        return INQ_FMT_ERR_OVERFLOW;
    if (end - *pos - hdr - 4u < span)
        return INQ_FMT_ERR_BAD_DATA;
    *pos += hdr + 4u + span;
    *pts += cnt;
    return INQ_FMT_OK;
}

enum inq_fmt_err inq_fpf_parse(const uint8_t *buf, size_t len, struct inq_fpf *out)
{
    if (!buf || !out)
        return INQ_FMT_ERR_INVALID_ARG;
    *out = (struct inq_fpf){0};
    if (len < 12u)
        return INQ_FMT_ERR_TRUNCATED;
    if (memcmp(buf, "FPFB", 4u) != 0)
        return INQ_FMT_ERR_BAD_MAGIC;
    if (inq_u32le(buf + 4u) != 0u)
        return INQ_FMT_ERR_UNSUPPORTED;
    uint32_t psz = inq_u32le(buf + 8u);
    if (psz > len - 12u)
        return INQ_FMT_ERR_TRUNCATED;

    out->version = 0u;
    out->payload_size = psz;
    out->primary_flags = psz > 0u ? buf[12] : 0u;
    size_t pos = 12u;
    size_t end = pos + psz;
    while (pos < end) {
        enum inq_fmt_err rc = walk_chunk(buf, end, &pos, 0u, &out->chunk_count,
                                         &out->point_count);
        if (rc != INQ_FMT_OK)
            return rc;
    }
    if (len - pos < 25u)
        return INQ_FMT_ERR_TRUNCATED;
    for (size_t i = 0; i < 4u; ++i)
        out->bbox[i] = inq_i32le(buf + pos + 4u * i);
    out->tail_u32 = inq_u32le(buf + pos + 16u);
    out->tail_u8 = buf[pos + 20u];
    uint32_t rec_count = inq_u32le(buf + pos + 21u);
    pos += 25u;

    size_t rbytes;
    if (rec_count > INQ_FMT_FPF_MAX_RECS ||
        !inq_mul_size(rec_count, 41u, &rbytes))
        return INQ_FMT_ERR_OVERFLOW;
    if (len - pos != rbytes)
        return len - pos < rbytes ? INQ_FMT_ERR_TRUNCATED : INQ_FMT_ERR_BAD_DATA;
    if (rec_count > 0u) {
        out->recs = calloc(rec_count, sizeof *out->recs);
        if (!out->recs)
            return INQ_FMT_ERR_OOM;
        for (size_t i = 0; i < rec_count; ++i)
            memcpy(out->recs[i].raw, buf + pos + 41u * i, 41u);
    }
    out->rec_count = rec_count;
    return INQ_FMT_OK;
}

void inq_fpf_free(struct inq_fpf *fpf)
{
    if (fpf) {
        free(fpf->recs);
        *fpf = (struct inq_fpf){0};
    }
}
