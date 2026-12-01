/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/core.h"
#include "vfs/vfs.h"
#include "fmt/fmt_img.h"
#include "fmt/fmt_anim2.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

enum format { LP2, CHR, PRO, PRJ, MVE, FORMAT_COUNT };

struct format_counts {
    size_t ok, fail;
};

static bool eq_ci(const char *a, const char *b)
{
    while (*a && tolower((unsigned char)*a) == tolower((unsigned char)*b)) {
        ++a;
        ++b;
    }
    return *a == *b;
}

static bool is_fmt2_archive(const char *path)
{
    static const char *const archives[] = {
        "01_anims.dat", "01_frames.dat", "01_frames_pal.dat",
        "01_frames_pri.dat", "01_frames_thi.dat", "02_patch.dat"
    };
    const char *basename = path;
    for (const char *p = path; *p; ++p) {
        if (*p == '/' || *p == '\\')
            basename = p + 1;
    }
    for (size_t i = 0; i < sizeof archives / sizeof archives[0]; ++i) {
        if (eq_ci(basename, archives[i]))
            return true;
    }
    return false;
}

static enum format extension(const char *path)
{
    static const char *const extensions[] = {".lp2", ".chr", ".pro", ".prj", ".mve"};
    const char *ext = strrchr(path, '.');
    for (enum format type = LP2; ext && type < FORMAT_COUNT; ++type) {
        if (eq_ci(ext, extensions[type]))
            return type;
    }
    return FORMAT_COUNT;
}

static enum inq_fmt_err hash_all_frames(struct inq_hash64 *h, const uint8_t *buf,
                                       size_t len, const struct inq_lp2 *lp2)
{
    size_t total_decoded = 0;
    uint8_t *rgba = NULL, *z = NULL;
    size_t rgba_cap = 0, z_cap = 0;
    enum inq_fmt_err err = INQ_FMT_OK;
    for (uint32_t f = 0; f < lp2->frame_count; ++f) {
        const struct inq_lp2_frame_desc *frame = &lp2->frames[f];
        inq_hash64_u32_le(h, (uint32_t)frame->x1);
        inq_hash64_u32_le(h, (uint32_t)frame->y1);
        inq_hash64_u32_le(h, (uint32_t)frame->x2);
        inq_hash64_u32_le(h, (uint32_t)frame->y2);
        inq_hash64_u32_le(h, frame->w);
        inq_hash64_u32_le(h, frame->h);
        inq_hash64_u32_le(h, frame->z_pixel_count);
        inq_hash64_u32_le(h, frame->empty | (frame->implicit_to_tail << 1) |
                             (frame->eof_sentinel << 2) | (frame->z_area_mismatch << 3));
        if (frame->empty)
            continue;

        if (frame->w > INQ_LP2_MAX_DIM || frame->h > INQ_LP2_MAX_DIM) {
            err = INQ_FMT_ERR_OVERFLOW;
            break;
        }
        size_t area = (size_t)frame->w * frame->h;
        size_t z_len = frame->z_pixel_count > area ? frame->z_pixel_count : area;
        if (area > INQ_LP2_MAX_PIXELS || z_len > INQ_LP2_MAX_PIXELS) {
            err = INQ_FMT_ERR_OVERFLOW;
            break;
        }
        size_t frame_bytes = area * 4u + z_len;
        if (frame_bytes > INQ_LP2_MAX_DECODED_BYTES - total_decoded) {
            err = INQ_FMT_ERR_OVERFLOW;
            break;
        }
        total_decoded += frame_bytes;
        if (rgba_cap < area * 4) {
            uint8_t *grown = realloc(rgba, area * 4);
            if (!grown) {
                err = INQ_FMT_ERR_OOM;
                break;
            }
            rgba = grown;
            rgba_cap = area * 4;
        }
        if (z_cap < z_len) {
            uint8_t *grown = realloc(z, z_len);
            if (!grown) {
                err = INQ_FMT_ERR_OOM;
                break;
            }
            z = grown;
            z_cap = z_len;
        }
        err = inq_lp2_decode_frame_rgba(buf, len, lp2, f, rgba, rgba_cap, z, z_cap);
        if (err != INQ_FMT_OK)
            break;
        inq_hash64_bytes(h, rgba, area * 4);
        inq_hash64_bytes(h, z, z_len);
    }
    free(z);
    free(rgba);
    return err;
}

static const char base_prefix[] = "base_char-";

static bool has_base_prefix(const char *base)
{
    char prefix[sizeof base_prefix] = {0};
    if (strlen(base) < sizeof prefix - 1)
        return false;
    memcpy(prefix, base, sizeof prefix - 1);
    return eq_ci(prefix, base_prefix);
}

static enum inq_fmt_err validate_base_lp2_refs(const struct inq_vfs *vfs, const char *path,
                                               const struct inq_lp2 *lp2)
{
    if (!lp2->is_base_char)
        return INQ_FMT_OK;

    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    if (strlen(path) >= INQ_VFS_PATH_MAX || !has_base_prefix(base))
        return INQ_FMT_ERR_BAD_DATA;
    const char *stance = base + sizeof base_prefix - 1;
    const char *ext = strrchr(stance, '.');
    const char *sep = strrchr(stance, '-');
    if (!ext || !eq_ci(ext, ".lp2") || !sep || sep == stance || sep + 1 >= ext)
        return INQ_FMT_ERR_BAD_DATA;
    char action[INQ_VFS_PATH_MAX];
    size_t action_len = (size_t)(ext - (sep + 1));
    memcpy(action, sep + 1, action_len);
    action[action_len] = '\0';

    static const char *const ref_actions[7] = {
        "walk", "fight", "sattack1", "sattack2", "lattack", "spell1", "spell2"
    };
    unsigned own_kind = 0;
    while (own_kind < 7u && !eq_ci(action, ref_actions[own_kind]))
        ++own_kind;
    if (own_kind == 7u)
        return INQ_FMT_ERR_BAD_DATA;

    unsigned used_kinds = 0;
    for (size_t s = 0; s < lp2->base_slot_count; ++s) {
        const struct inq_lp2_base_slot *slot = &lp2->base_slots[s];
        if (!slot->present)
            continue;
        for (uint32_t f = 0; f < slot->frame_count; ++f) {
            const struct inq_lp2_base_frame *bf = &slot->frames[f];
            if (bf->ref_kind >= 7u)
                return INQ_FMT_ERR_BAD_DATA;
            used_kinds |= 1u << bf->ref_kind;
        }
    }

    uint32_t counts[7] = {0};
    counts[own_kind] = lp2->frame_count;
    for (unsigned k = 0; k < 7u; ++k) {
        if (!(used_kinds & (1u << k)) || k == own_kind)
            continue;
        char sibling[INQ_VFS_PATH_MAX];
        int n = snprintf(sibling, sizeof sibling, "%.*s-%s.lp2",
                         (int)(sep - path), path, ref_actions[k]);
        if (n < 0 || (size_t)n >= sizeof sibling)
            return INQ_FMT_ERR_BAD_DATA;
        uint8_t *sbuf = NULL;
        size_t slen = 0;
        enum inq_vfs_error read_err = inq_vfs_read_alloc(vfs, sibling, &sbuf, &slen);
        if (read_err == INQ_VFS_ERR_NOT_FOUND) {
            n = snprintf(sibling, sizeof sibling, "%.*sbase_char-noweap-%s.lp2",
                         (int)(base - path), path, ref_actions[k]);
            if (n < 0 || (size_t)n >= sizeof sibling)
                return INQ_FMT_ERR_BAD_DATA;
            read_err = inq_vfs_read_alloc(vfs, sibling, &sbuf, &slen);
        }
        if (read_err != INQ_VFS_OK)
            return INQ_FMT_ERR_BAD_DATA;
        struct inq_lp2 sib;
        enum inq_fmt_err err = inq_lp2_parse(sbuf, slen, true, &sib);
        free(sbuf);
        if (err != INQ_FMT_OK)
            return err;
        counts[k] = sib.frame_count;
        inq_lp2_free(&sib);
    }
    return inq_lp2_validate_base_refs(lp2, counts);
}

static enum inq_fmt_err process_lp2(const struct inq_vfs *vfs, const char *path,
                                   const uint8_t *buf, size_t len, struct inq_hash64 *h)
{
    const char *base = strrchr(path, '/');
    bool is_base = has_base_prefix(base ? base + 1 : path);
    struct inq_lp2 lp2;
    enum inq_fmt_err err = inq_lp2_parse(buf, len, is_base, &lp2);
    if (err != INQ_FMT_OK)
        return err;
    err = validate_base_lp2_refs(vfs, path, &lp2);
    if (err != INQ_FMT_OK) {
        inq_lp2_free(&lp2);
        return err;
    }
    if (h) {
        inq_hash64_bytes(h, path, strlen(path) + 1);
        inq_hash64_bytes(h, buf, len);
        inq_hash64_u32_le(h, lp2.frame_count);
        inq_hash64_u32_le(h, lp2.version);
        inq_hash64_u32_le(h, lp2.tail_off);
        inq_hash64_u32_le(h, (uint32_t)lp2.is_base_char);
        if (lp2.is_base_char) {
            inq_hash64_u32_le(h, (uint32_t)lp2.base_slot_count);
            for (size_t s = 0; s < lp2.base_slot_count; ++s) {
                const struct inq_lp2_base_slot *slot = &lp2.base_slots[s];
                inq_hash64_u32_le(h, slot->present);
                inq_hash64_u32_le(h, slot->anim_ver);
                inq_hash64_u32_le(h, slot->frame_count);
                for (uint32_t f = 0; f < slot->frame_count; ++f) {
                    const struct inq_lp2_base_frame *frame = &slot->frames[f];
                    inq_hash64_u32_le(h, frame->delay_ms);
                    inq_hash64_u32_le(h, (uint32_t)frame->dx);
                    inq_hash64_u32_le(h, (uint32_t)frame->dy);
                    inq_hash64_u32_le(h, frame->frame_idx);
                    inq_hash64_u32_le(h, frame->ref_kind);
                    inq_hash64_u32_le(h, frame->w);
                    inq_hash64_u32_le(h, frame->h);
                }
            }
        } else {
            inq_hash64_u32_le(h, lp2.equip.layer_id);
            inq_hash64_u32_le(h, lp2.equip.kind);
            inq_hash64_u32_le(h, lp2.equip.tag);
            inq_hash64_u32_le(h, lp2.equip.cnt_a);
            inq_hash64_u32_le(h, lp2.equip.cnt_b);
            inq_hash64_u32_le(h, lp2.equip.cnt_c);
            const struct inq_lp2_pair *lists[] = {lp2.equip.list_a, lp2.equip.list_b,
                                                   lp2.equip.list_c};
            const uint32_t counts[] = {lp2.equip.cnt_a, lp2.equip.cnt_b, lp2.equip.cnt_c};
            for (size_t s = 0; s < sizeof lists / sizeof *lists; ++s) {
                for (uint32_t i = 0; i < counts[s]; ++i) {
                    inq_hash64_u32_le(h, lists[s][i].a);
                    inq_hash64_u32_le(h, lists[s][i].b);
                }
            }
        }
        if (lp2.frame_count > 0)
            err = hash_all_frames(h, buf, len, &lp2);
    } else {
        printf("LP2 version=%" PRIu32 " frame_count=%" PRIu32 " tail_off=%" PRIu32
               " is_base=%d\n", lp2.version, lp2.frame_count, lp2.tail_off, (int)is_base);
        if (lp2.frame_count) {
            const struct inq_lp2_frame_desc *frame = &lp2.frames[0];
            printf("  frame[0] w=%" PRIu32 " h=%" PRIu32 " empty=%d\n",
                   frame->w, frame->h, (int)frame->empty);
        }
    }
    inq_lp2_free(&lp2);
    return err;
}

static void hash_str(struct inq_hash64 *h, const char *s)
{
    inq_hash64_bytes(h, s, strlen(s) + 1);
}

static void hash_ani(struct inq_hash64 *h, const struct inq_ani *ani)
{
    inq_hash64_u32_le(h, ani->kind);
    inq_hash64_u32_le(h, ani->version);
    for (size_t i = 0; i < 4; ++i)
        inq_hash64_u32_le(h, (uint32_t)ani->box[i]);
    inq_hash64_u32_le(h, ani->has_fx);
    inq_hash64_u32_le(h, ani->has_pdc);
    inq_hash64_u32_le(h, ani->pdc_count);
    inq_hash64_u32_le(h, (uint32_t)ani->frame_count);
    for (size_t i = 0; i < ani->frame_count; ++i) {
        const struct inq_ani_frame *frame = &ani->frames[i];
        inq_hash64_u32_le(h, (uint32_t)frame->dx);
        inq_hash64_u32_le(h, (uint32_t)frame->dy);
        inq_hash64_u32_le(h, frame->delay_ms);
        inq_hash64_u32_le(h, frame->color_key);
        inq_hash64_u32_le(h, frame->has_quad);
        if (frame->has_quad) {
            for (size_t q = 0; q < 8; ++q)
                inq_hash64_u32_le(h, (uint32_t)frame->quad[q]);
        }
        hash_str(h, frame->path);
    }
}

static enum inq_fmt_err process_chr(const uint8_t *buf, size_t len, struct inq_hash64 *h)
{
    struct inq_chr chr;
    enum inq_fmt_err err = inq_chr_parse(buf, len, &chr);
    if (err != INQ_FMT_OK)
        return err;
    if (h) {
        inq_hash64_bytes(h, buf, len);
        inq_hash64_u32_le(h, chr.kind);
        inq_hash64_u32_le(h, chr.arch);
        inq_hash64_u32_le(h, chr.slot_count);
        inq_hash64_u32_le(h, chr.active_count);
        inq_hash64_u32_le(h, chr.t004_count);
        inq_hash64_u32_le(h, chr.version_or_tag);
        inq_hash64_u32_le(h, (uint32_t)chr.has_proj_trailer);
        if (chr.has_proj_trailer) {
            for (size_t i = 0; i < sizeof chr.proj_trailer / sizeof chr.proj_trailer[0]; ++i)
                inq_hash64_u32_le(h, (uint32_t)chr.proj_trailer[i]);
        }
        for (uint32_t i = 0; i < chr.slot_count; ++i) {
            const struct inq_chr_slot *slot = &chr.slots[i];
            inq_hash64_u32_le(h, slot->present);
            hash_ani(h, &slot->ani);
            inq_hash64_u32_le(h, (uint32_t)slot->path_count);
            for (size_t j = 0; j < slot->path_count; ++j)
                hash_str(h, slot->paths[j]);
        }
    } else {
        printf("CHR kind=%d arch=%u slot_count=%" PRIu32 " active_count=%" PRIu32
               " t004_count=%" PRIu32 "\n", (int)chr.kind, (unsigned)chr.arch,
               chr.slot_count, chr.active_count, chr.t004_count);
    }
    inq_chr_free(&chr);
    return INQ_FMT_OK;
}

static enum inq_fmt_err process_pro(const uint8_t *buf, size_t len, struct inq_hash64 *h)
{
    struct inq_pro pro;
    enum inq_fmt_err err = inq_pro_parse(buf, len, &pro);
    if (err != INQ_FMT_OK)
        return err;
    if (h) {
        inq_hash64_bytes(h, buf, len);
        inq_hash64_u32_le(h, pro.phase_count);
        inq_hash64_u32_le(h, pro.used_pdc14_fallback);
        inq_hash64_bytes(h, pro.header, sizeof pro.header);
    } else {
        printf("PRO phase_count=%" PRIu32 " used_pdc14_fallback=%d\n",
               pro.phase_count, (int)pro.used_pdc14_fallback);
    }
    for (uint32_t i = 0; i < pro.phase_count; ++i) {
        const struct inq_pro_phase *phase = &pro.phases[i];
        if (h) {
            inq_hash64_bytes(h, phase->hdr, sizeof phase->hdr);
            inq_hash64_u32_le(h, phase->entry_count);
            inq_hash64_u32_le(h, phase->tail_u32);
            for (uint32_t j = 0; j < phase->entry_count; ++j) {
                const struct inq_pro_entry *entry = &phase->entries[j];
                inq_hash64_u32_le(h, entry->flag);
                hash_ani(h, &entry->ani);
            }
        } else {
            printf("  phase[%" PRIu32 "] entry_count=%" PRIu32 " tail_u32=%" PRIu32 "\n",
                   i, phase->entry_count, phase->tail_u32);
        }
    }
    inq_pro_free(&pro);
    return INQ_FMT_OK;
}

static void hash_prj_nodes(struct inq_hash64 *h, const struct inq_prj_node *nodes, uint32_t count)
{
    for (uint32_t i = 0; i < count; ++i) {
        hash_str(h, nodes[i].name);
        inq_hash64_u32_le(h, nodes[i].parent_id);
        inq_hash64_u32_le(h, nodes[i].approx);
    }
}

static enum inq_fmt_err process_prj(const uint8_t *buf, size_t len, struct inq_hash64 *h)
{
    struct inq_prj prj;
    enum inq_fmt_err err = inq_prj_parse(buf, len, &prj);
    if (err != INQ_FMT_OK)
        return err;
    if (h) {
        inq_hash64_bytes(h, buf, len);
        inq_hash64_u32_le(h, prj.version);
        inq_hash64_u32_le(h, prj.version_minor);
        inq_hash64_u32_le(h, prj.char_count);
        inq_hash64_u32_le(h, prj.item_count);
        inq_hash64_u32_le(h, prj.proj_count);
        inq_hash64_u32_le(h, prj.move_count);
        hash_prj_nodes(h, prj.chars, prj.char_count);
        hash_prj_nodes(h, prj.items, prj.item_count);
        hash_prj_nodes(h, prj.projs, prj.proj_count);
        for (uint32_t i = 0; i < prj.move_count; ++i) {
            const struct inq_prj_move *move = &prj.moves[i];
            inq_hash64_u32_le(h, move->char_id);
            inq_hash64_u32_le(h, move->item_id);
            inq_hash64_u32_le(h, move->proj_id);
            inq_hash64_u32_le(h, move->approx);
            inq_hash64_u32_le(h, (uint32_t)move->move_idx);
            inq_hash64_u32_le(h, (uint32_t)move->dx);
            inq_hash64_u32_le(h, (uint32_t)move->dy);
            hash_str(h, move->name);
            hash_str(h, move->sprite);
        }
    } else {
        printf("PRJ version=%" PRIu32 ".%" PRIu32 " char_count=%" PRIu32 " item_count=%" PRIu32
               " proj_count=%" PRIu32 " move_count=%" PRIu32 "\n",
               prj.version, prj.version_minor, prj.char_count, prj.item_count,
               prj.proj_count, prj.move_count);
        if (prj.move_count)
            printf("  move[0] dx=%" PRId32 " dy=%" PRId32 "\n", prj.moves[0].dx, prj.moves[0].dy);
    }
    inq_prj_free(&prj);
    return INQ_FMT_OK;
}

static enum inq_fmt_err process_mve(const uint8_t *buf, size_t len, struct inq_hash64 *h)
{
    struct inq_mve mve;
    enum inq_fmt_err err = inq_mve_parse(buf, len, &mve);
    if (err != INQ_FMT_OK)
        return err;
    if (h) {
        inq_hash64_bytes(h, buf, len);
        inq_hash64_u32_le(h, mve.version);
        inq_hash64_u32_le(h, mve.version_minor);
        inq_hash64_u32_le(h, mve.weapon_count);
        inq_hash64_u32_le(h, mve.spell_count);
        inq_hash64_u32_le(h, mve.move_count);
        inq_hash64_u32_le(h, mve.abil_sound_count);
        for (uint32_t i = 0; i < mve.weapon_count; ++i)
            hash_str(h, mve.weapons[i].name);
        for (uint32_t i = 0; i < mve.spell_count; ++i)
            hash_str(h, mve.spells[i].name);
        for (uint32_t i = 0; i < mve.move_count; ++i) {
            const struct inq_mve_move *move = &mve.moves[i];
            inq_hash64_u32_le(h, move->weapon_id);
            inq_hash64_u32_le(h, move->spell_id);
            inq_hash64_u32_le(h, (uint32_t)move->index);
            hash_str(h, move->name);
            hash_str(h, move->sound);
            hash_str(h, move->effect_back);
        }
        for (uint32_t i = 0; i < mve.abil_sound_count; ++i) {
            hash_str(h, mve.abil_sounds[i].name);
            hash_str(h, mve.abil_sounds[i].sound);
        }
    } else {
        printf("MVE version=%" PRIu32 ".%" PRIu32 " weapon_count=%" PRIu32 " spell_count=%" PRIu32
               " move_count=%" PRIu32 " abil_sound_count=%" PRIu32 "\n",
               mve.version, mve.version_minor, mve.weapon_count, mve.spell_count, mve.move_count,
               mve.abil_sound_count);
    }
    inq_mve_free(&mve);
    return INQ_FMT_OK;
}

static int process_path(const struct inq_vfs *vfs, const char *path, enum format type,
                        struct inq_hash64 *h)
{
    if (type == FORMAT_COUNT)
        return INQ_FMT_ERR_UNSUPPORTED;

    uint8_t *buf = NULL;
    size_t len = 0;
    enum inq_vfs_error read_err = inq_vfs_read_alloc(vfs, path, &buf, &len);
    if (read_err != INQ_VFS_OK)
        return (int)read_err;

    if (h && type != LP2)
        inq_hash64_bytes(h, path, strlen(path) + 1);
    enum inq_fmt_err err = INQ_FMT_ERR_UNSUPPORTED;
    switch (type) {
    case LP2: err = process_lp2(vfs, path, buf, len, h); break;
    case CHR: err = process_chr(buf, len, h); break;
    case PRO: err = process_pro(buf, len, h); break;
    case PRJ: err = process_prj(buf, len, h); break;
    case MVE: err = process_mve(buf, len, h); break;
    case FORMAT_COUNT: break;
    }
    free(buf);
    return (int)err;
}

static void safe_string(FILE *stream, const char *s)
{
    for (; *s; ++s) {
        unsigned char c = (unsigned char)*s;
        fputc(c >= 0x20u && c < 0x7fu ? c : '?', stream);
    }
}

static void report_failure(const char *path, int err)
{
    fputs("FAIL ", stderr);
    safe_string(stderr, path);
    fprintf(stderr, " err=%d\n", err);
}

static int verify(const struct inq_vfs *vfs)
{
    struct format_counts counts[FORMAT_COUNT] = {0};
    size_t total = 0, fail = 0;
    struct inq_hash64 h;
    inq_hash64_init(&h);

    for (size_t a = 0; a < inq_vfs_archive_count(vfs); ++a) {
        const struct inq_drpk *arc = inq_vfs_archive(vfs, a);
        if (!is_fmt2_archive(inq_vfs_archive_path(vfs, a)))
            continue;
        for (size_t i = 0; i < inq_drpk_entry_count(arc); ++i) {
            char path[INQ_VFS_PATH_MAX];
            int err = inq_drpk_entry_path(arc, i, path, sizeof path);
            if (err != INQ_VFS_OK) {
                report_failure(inq_vfs_archive_path(vfs, a), err);
                ++fail;
                continue;
            }

            enum format type = extension(path);
            if (type == FORMAT_COUNT)
                continue;
            struct inq_vfs_stat st;
            err = inq_vfs_stat(vfs, path, &st);
            if (err == INQ_VFS_OK) {
                if (st.archive_index != a || st.entry_index != i)
                    continue;
                err = process_path(vfs, path, type, &h);
            }

            ++total;
            if (err) {
                report_failure(path, err);
                ++counts[type].fail;
                ++fail;
            } else {
                ++counts[type].ok;
            }
        }
    }

    static const char *const names[] = {"LP2", "CHR", "PRO", "PRJ", "MVE"};
    static const size_t expected[FORMAT_COUNT] = {4254, 203, 226, 187, 6};
    bool census_ok = true;
    for (enum format type = LP2; type < FORMAT_COUNT; ++type) {
        if (counts[type].ok != expected[type]) {
            fprintf(stderr, "FAIL %s census: expected %zu, got %zu\n",
                    names[type], expected[type], counts[type].ok);
            census_ok = false;
        }
        printf("%s=%zu/%zu ", names[type], counts[type].ok,
               counts[type].ok + counts[type].fail);
    }
    if (total != 4876) {
        fprintf(stderr, "FAIL total census: expected 4876, got %zu\n", total);
        census_ok = false;
    }
    printf("total=%zu fail=%zu digest=0x%016" PRIx64 "\n", total, fail, inq_hash64_finish(&h));
    return fail == 0 && census_ok ? 0 : 1;
}

int main(int argc, char **argv)
{
    bool inspect = argc == 4 && strcmp(argv[1], "inspect") == 0;
    if (!inspect && !(argc == 3 && strcmp(argv[1], "verify") == 0)) {
        fputs("usage: fmt2dump verify <GameDataDir>\n"
              "       fmt2dump inspect <GameDataDir> <vfs_path>\n", stderr);
        return 2;
    }

    struct inq_vfs *vfs = inq_vfs_create();
    if (!vfs) {
        report_failure(argv[2], INQ_VFS_ERR_NOMEM);
        return 1;
    }
    int status = 1;
    int err = inq_vfs_mount_gamedata(vfs, argv[2], NULL);
    if (err != INQ_VFS_OK) {
        report_failure(argv[2], err);
    } else if (inspect) {
        err = process_path(vfs, argv[3], extension(argv[3]), NULL);
        if (err)
            report_failure(argv[3], err);
        else
            status = 0;
    } else {
        status = verify(vfs);
    }
    inq_vfs_destroy(vfs);
    return status;
}
