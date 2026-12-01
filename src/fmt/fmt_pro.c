/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "fmt/fmt_anim2.h"
#include "fmt/fmt_img_internal.h"

#include <stdlib.h>
#include <string.h>

static void free_phase(struct inq_pro_phase *phase)
{
    for (size_t i = 0; i < phase->entry_count; ++i)
        inq_ani_free(&phase->entries[i].ani);
    free(phase->entries);
    *phase = (struct inq_pro_phase){0};
}

void inq_pro_free(struct inq_pro *pro)
{
    if (!pro)
        return;
    for (size_t i = 0; i < pro->phase_count; ++i)
        free_phase(&pro->phases[i]);
    free(pro->phases);
    *pro = (struct inq_pro){0};
}

static enum inq_fmt_err parse_phase(const uint8_t *buf, size_t len, size_t *pos,
                                    bool has_next_phase, struct inq_pro_phase *phase,
                                    bool *last_has_pdc, size_t *total_frames)
{
    *last_has_pdc = false;
    if (len - *pos < sizeof phase->hdr)
        return INQ_FMT_ERR_TRUNCATED;
    memcpy(phase->hdr, buf + *pos, sizeof phase->hdr);
    *pos += sizeof phase->hdr;
    uint32_t count = inq_u32le(phase->hdr + 5);
    if (count > INQ_CHR_MAX_SLOTS)
        return INQ_FMT_ERR_OVERFLOW;
    if (count) {
        phase->entries = calloc(count, sizeof *phase->entries);
        if (!phase->entries)
            return INQ_FMT_ERR_OOM;
    }
    phase->entry_count = count;
    for (size_t i = 0; i < count; ++i) {
        if (len - *pos < 5)
            return INQ_FMT_ERR_TRUNCATED;
        struct inq_pro_entry *entry = &phase->entries[i];
        entry->flag = buf[(*pos)++];
        if (entry->flag > 1)
            return INQ_FMT_ERR_BAD_DATA;
        if (memcmp(buf + *pos, "ANIM", 4))
            return INQ_FMT_ERR_BAD_MAGIC;

        size_t start = *pos;
        bool more_entries = i + 1 < count;
        enum inq_fmt_err err = inq_ani_parse_cursor(buf, len, pos, true,
                                                    more_entries, &entry->ani);
        /* At EOF the last ANIM may have only the four-byte phase tail
         * after its PDC. Bound that ANIM by the known phase-tail position. */
        if (!has_next_phase && !more_entries && len - start >= 4 &&
            (err == INQ_FMT_ERR_BAD_DATA || err == INQ_FMT_ERR_TRUNCATED ||
             (err == INQ_FMT_OK && entry->ani.has_pdc && len - *pos != 4))) {
            inq_ani_free(&entry->ani);
            *pos = start;
            err = inq_ani_parse_cursor(buf, len - 4, pos, false, false, &entry->ani);
        }
        if (err != INQ_FMT_OK)
            return err;
        if (entry->ani.frame_count > INQ_CHR_MAX_TOTAL_FRAMES - *total_frames)
            return INQ_FMT_ERR_OVERFLOW;
        *total_frames += entry->ani.frame_count;
        *last_has_pdc = entry->ani.has_pdc != 0;
    }
    if (len - *pos < 4)
        return INQ_FMT_ERR_TRUNCATED;
    phase->tail_u32 = inq_u32le(buf + *pos);
    *pos += 4;
    return INQ_FMT_OK;
}

enum inq_fmt_err inq_pro_parse(const uint8_t *buf, size_t len, struct inq_pro *out)
{
    if (!out)
        return INQ_FMT_ERR_INVALID_ARG;
    *out = (struct inq_pro){0};
    if (!buf)
        return INQ_FMT_ERR_INVALID_ARG;
    if (len < sizeof out->header)
        return INQ_FMT_ERR_TRUNCATED;
    uint32_t count = inq_u32le(buf + 28);
    if (count > INQ_PRO_MAX_PHASES)
        return INQ_FMT_ERR_OVERFLOW;
    if (count != 2)
        return INQ_FMT_ERR_BAD_DATA;

    out->phases = calloc(count, sizeof *out->phases);
    if (!out->phases)
        return INQ_FMT_ERR_OOM;
    out->phase_count = count;
    memcpy(out->header, buf, sizeof out->header);
    size_t pos = sizeof out->header;
    size_t total_frames = 0;
    bool last_has_pdc = false;
    enum inq_fmt_err err = INQ_FMT_OK;
    for (size_t i = 0; i < count; ++i) {
        size_t start = pos;
        bool retry = count == 2 && i == 1 && last_has_pdc && len - start >= 8 &&
                     out->phases[0].tail_u32 == 0 && inq_u32le(buf + start) == 0;
        size_t saved_frames = total_frames;
        err = parse_phase(buf, len, &pos, i + 1 < count, &out->phases[i], &last_has_pdc,
                          &total_frames);
        if (err == INQ_FMT_OK && i + 1 == count && pos != len)
            err = INQ_FMT_ERR_BAD_DATA;
        if (retry && err != INQ_FMT_OK && err != INQ_FMT_ERR_OOM) {
            free_phase(&out->phases[i]);
            pos = start + 8;
            total_frames = saved_frames;
            err = parse_phase(buf, len, &pos, false, &out->phases[i], &last_has_pdc,
                              &total_frames);
            if (err == INQ_FMT_OK && pos != len)
                err = INQ_FMT_ERR_BAD_DATA;
            if (err == INQ_FMT_OK) {
                out->phases[0].tail_u32 = inq_u32le(buf + start + 4);
                out->used_pdc14_fallback = true;
            }
        }
        if (err != INQ_FMT_OK) {
            inq_pro_free(out);
            break;
        }
    }
    return err;
}
