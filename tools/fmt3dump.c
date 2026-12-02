/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "core/core.h"
#include "fmt/fmt_img.h"
#include "vfs/vfs.h"

#define BYTE_BUDGET (UINT64_C(8) * 1024u * 1024u * 1024u)
#define ENTRY_BUDGET 500000u

enum format { TGA, TGA_ANIM, BMP, BFI, FPF, ANI, UI_LGFX, FORMAT_COUNT };
static const char *const names[] = {"tga", "tga_anim", "bmp", "bfi", "fpf", "ani", "ui_lgfx"};

struct scan {
    struct inq_hash64 hash;
    uint8_t *pixels;
    size_t capacity;
    uint64_t remaining;
};

static void safe_string(FILE *stream, const char *s, size_t limit)
{
    for (size_t i = 0; i < limit && s[i]; ++i) {
        unsigned char c = (unsigned char)s[i];
        fputc(c >= 0x20u && c < 0x7fu ? c : '?', stream);
    }
}

static void report(const char *path, const char *error)
{
    fputs("fmt3dump: ", stderr);
    safe_string(stderr, path, SIZE_MAX);
    fputs(": ", stderr);
    safe_string(stderr, error, SIZE_MAX);
    fputc('\n', stderr);
}

static bool ends_with(const char *s, const char *suffix)
{
    size_t n = strlen(s), k = strlen(suffix);
    return n >= k && strcasecmp(s + n - k, suffix) == 0;
}

static enum format extension(const char *path)
{
    if (ends_with(path, ".tga")) return TGA;
    if (ends_with(path, ".bmp")) return BMP;
    if (ends_with(path, ".bfi")) return BFI;
    if (ends_with(path, ".fpf")) return FPF;
    if (ends_with(path, ".ani")) return ANI;
    if (ends_with(path, ".gfx")) return UI_LGFX;
    return FORMAT_COUNT;
}

static enum format identify(const char *path, const uint8_t *buf, size_t len)
{
    enum format ext = extension(path);
    if (len >= 4) {
        if (!memcmp(buf, "LGFX", 4)) return UI_LGFX;
        if (!memcmp(buf, "FPFB", 4)) return FPF;
        if (!memcmp(buf, "ANIM", 4)) return ext == TGA ? TGA : ANI;
        if (!memcmp(buf, "A00", 3) && buf[3] >= '2' && buf[3] <= '6') return ANI;
    }
    if (len >= 2 && !memcmp(buf, "BM", 2)) return BMP;
    return ext == FORMAT_COUNT ? TGA : ext;
}

static void hash_str(struct inq_hash64 *hash, const char *s)
{
    size_t n = strlen(s);
    inq_hash64_u64_le(hash, n);
    inq_hash64_bytes(hash, s, n);
}

static void hash_box(struct inq_hash64 *hash, const int32_t box[4])
{
    for (size_t i = 0; i < 4; ++i) inq_hash64_i64_le(hash, box[i]);
}

static void hash_ani(struct inq_hash64 *hash, const struct inq_ani *ani)
{
    inq_hash64_u32_le(hash, ani->kind);
    inq_hash64_u32_le(hash, ani->version);
    inq_hash64_u32_le(hash, ani->enabled);
    hash_box(hash, ani->box);
    inq_hash64_u32_le(hash, ani->has_fx);
    inq_hash64_u32_le(hash, ani->has_pdc);
    inq_hash64_u32_le(hash, ani->has_zgrid);
    inq_hash64_u32_le(hash, ani->zgrid_mw);
    inq_hash64_u32_le(hash, ani->zgrid_mh);
    inq_hash64_u32_le(hash, ani->zgrid_cw);
    inq_hash64_u32_le(hash, ani->zgrid_ch);
    inq_hash64_u32_le(hash, ani->fx_kind);
    inq_hash64_u32_le(hash, ani->fx_keyframe_count);
    inq_hash64_u32_le(hash, ani->pdc_count);
    inq_hash64_u64_le(hash, ani->footer_hash);
    inq_hash64_u64_le(hash, ani->frame_count);
    for (size_t i = 0; i < ani->frame_count; ++i) {
        const struct inq_ani_frame *f = &ani->frames[i];
        inq_hash64_i64_le(hash, f->dx);
        inq_hash64_i64_le(hash, f->dy);
        inq_hash64_u32_le(hash, f->delay_ms);
        inq_hash64_u32_le(hash, f->color_key);
        inq_hash64_u32_le(hash, f->has_quad);
        if (f->has_quad) {
            for (size_t q = 0; q < 8; ++q)
                inq_hash64_i64_le(hash, f->quad[q]);
        }
        const char *end = memchr(f->path, '\0', sizeof f->path);
        size_t n = end ? (size_t)(end - f->path) : sizeof f->path;
        inq_hash64_u64_le(hash, n);
        inq_hash64_bytes(hash, f->path, n);
    }
}

static void hash_zgrid(struct inq_hash64 *hash, unsigned present,
                       const uint8_t hdr[12],
                       uint32_t mw, uint32_t mh, uint32_t cw, uint32_t ch,
                       const int16_t *cells)
{
    inq_hash64_u32_le(hash, present);
    if (!present) return;
    inq_hash64_bytes(hash, hdr, 12u);
    inq_hash64_u32_le(hash, mw);
    inq_hash64_u32_le(hash, mh);
    inq_hash64_u32_le(hash, cw);
    inq_hash64_u32_le(hash, ch);
    if (cells) {
        size_t count = (size_t)mw * mh;
        for (size_t i = 0; i < count; ++i)
            inq_hash64_i64_le(hash, cells[i]);
    }
}

static void hash_widgets(struct inq_hash64 *hash,
                         const struct inq_lgfx_widget *widgets, size_t count)
{
    inq_hash64_u64_le(hash, count);
    for (size_t i = 0; i < count; ++i) {
        const struct inq_lgfx_widget *widget = &widgets[i];
        hash_str(hash, widget->name);
        inq_hash64_u32_le(hash, widget->id);
        inq_hash64_u32_le(hash, widget->flag);
        inq_hash64_u32_le(hash, widget->sub_count);
        for (size_t s = 0; s < widget->sub_count; ++s) {
            inq_hash64_u32_le(hash, widget->subs[s].kind);
            inq_hash64_u64_le(hash, widget->subs[s].anim_start);
            inq_hash64_u64_le(hash, widget->subs[s].anim_count);
        }
        inq_hash64_i64_le(hash, widget->primary_anim_idx);
        inq_hash64_u64_le(hash, widget->anim_index_count);
        for (size_t j = 0; j < widget->anim_index_count; ++j)
            inq_hash64_u32_le(hash, widget->anim_indices[j]);
        inq_hash64_u64_le(hash, widget->payload_hash);
    }
}

static void hash_groups(struct inq_hash64 *hash,
                        const struct inq_lgfx_group *groups, size_t count)
{
    inq_hash64_u64_le(hash, count);
    for (size_t i = 0; i < count; ++i) {
        const struct inq_lgfx_group *group = &groups[i];
        hash_str(hash, group->name);
        inq_hash64_u32_le(hash, group->id);
        inq_hash64_u32_le(hash, group->flag);
        inq_hash64_u32_le(hash, group->tag);
        inq_hash64_u64_le(hash, group->id_count);
        for (size_t j = 0; j < group->id_count; ++j)
            inq_hash64_u32_le(hash, group->ids[j]);
    }
}

static void hash_lgfx_node(struct inq_hash64 *hash, const struct inq_lgfx_node *node)
{
    hash_str(hash, node->name);
    inq_hash64_u32_le(hash, node->id);
    inq_hash64_u32_le(hash, node->flag);
    inq_hash64_u32_le(hash, node->node_type);
    hash_box(hash, node->rect);
    inq_hash64_u64_le(hash, node->visible_anim_count);
    inq_hash64_u64_le(hash, node->anim_count);
    for (size_t i = 0; i < node->anim_count; ++i) hash_ani(hash, &node->anims[i]);
    hash_zgrid(hash, node->has_zgrid, node->zgrid_hdr, node->zgrid_mw, node->zgrid_mh,
               node->zgrid_cw, node->zgrid_ch, node->zgrid_cells);
    hash_widgets(hash, node->widgets, node->widget_count);
    hash_groups(hash, node->groups, node->group_count);
    inq_hash64_u64_le(hash, node->child_count);
    for (size_t i = 0; i < node->child_count; ++i)
        hash_lgfx_node(hash, &node->children[i]);
}

static enum inq_fmt_err image(struct scan *s, enum format type, const uint8_t *buf,
                              size_t len, bool info)
{
    struct inq_img_info img = {0};
    enum inq_fmt_err err = type == TGA ? inq_tga_probe(buf, len, &img)
                                       : inq_bmp_probe(buf, len, &img);
    if (err != INQ_FMT_OK) return err;
    uint64_t count = (uint64_t)img.w * img.h;
    if (count > SIZE_MAX / 4 || count > INQ_FMT_IMG_MAX_PIXELS)
        return INQ_FMT_ERR_OVERFLOW;
    size_t bytes = (size_t)count * 4;
    if (bytes > s->remaining) return INQ_FMT_ERR_OVERFLOW;
    if (bytes > s->capacity) {
        uint8_t *pixels = realloc(s->pixels, bytes);
        if (!pixels) return INQ_FMT_ERR_OOM;
        s->pixels = pixels;
        s->capacity = bytes;
    }
    err = type == TGA ? inq_tga_decode_into(buf, len, s->pixels, bytes, &img)
                      : inq_bmp_decode_into(buf, len, s->pixels, bytes, &img);
    if (err != INQ_FMT_OK) return err;
    s->remaining -= bytes;
    inq_hash64_u32_le(&s->hash, type);
    inq_hash64_u32_le(&s->hash, img.w);
    inq_hash64_u32_le(&s->hash, img.h);
    inq_hash64_u32_le(&s->hash, img.bpp);
    if (info) printf("format=%s width=%u height=%u bpp=%u", names[type],
                     img.w, img.h, (unsigned)img.bpp);
    inq_hash64_bytes(&s->hash, s->pixels, bytes);
    return INQ_FMT_OK;
}

static enum inq_fmt_err inspect(struct scan *s, enum format *type, const uint8_t *buf,
                                size_t len, bool info)
{
    if (*type == TGA || *type == BMP) {
        enum inq_fmt_err err = image(s, *type, buf, len, info);
        if (*type != TGA || err != INQ_FMT_ERR_IS_ANIM) return err;
        *type = TGA_ANIM;
    }
    if (len > s->remaining) return INQ_FMT_ERR_OVERFLOW;
    s->remaining -= len;
    inq_hash64_u32_le(&s->hash, *type);
    inq_hash64_u64_le(&s->hash, len);
    inq_hash64_bytes(&s->hash, buf, len);
    enum inq_fmt_err err;
    switch (*type) {
    case BFI: {
        struct inq_bfi_font font = {0};
        err = inq_bfi_parse(buf, len, &font);
        if (err == INQ_FMT_OK) {
            inq_hash64_u64_le(&s->hash, font.glyph_count);
            for (size_t i = 0; i < font.glyph_count; ++i)
                inq_hash64_u32_le(&s->hash, font.glyphs[i].codepoint);
            if (info) {
                printf("format=bfi size=%u glyphs=%zu name=", font.font_size, font.glyph_count);
                safe_string(stdout, font.font_name, sizeof font.font_name);
            }
        }
        inq_bfi_free(&font);
        return err;
    }
    case FPF: {
        struct inq_fpf fpf = {0};
        err = inq_fpf_parse(buf, len, &fpf);
        if (err == INQ_FMT_OK) {
            inq_hash64_u64_le(&s->hash, fpf.rec_count);
            hash_box(&s->hash, fpf.bbox);
            if (info) printf("format=fpf version=%u chunks=%u points=%u records=%zu",
                             fpf.version, fpf.chunk_count, fpf.point_count, fpf.rec_count);
        }
        inq_fpf_free(&fpf);
        return err;
    }
    case ANI:
    case TGA_ANIM: {
        struct inq_ani ani = {0};
        err = inq_ani_parse(buf, len, &ani);
        if (err == INQ_FMT_OK) {
            hash_ani(&s->hash, &ani);
            if (info) printf("format=ani kind=%u version=%u frames=%zu is_anim=%d",
                             (unsigned)ani.kind, ani.version, ani.frame_count, *type == TGA_ANIM);
        }
        inq_ani_free(&ani);
        return err;
    }
    case UI_LGFX: {
        struct inq_lgfx gfx = {0};
        err = inq_lgfx_parse(buf, len, &gfx);
        if (err == INQ_FMT_OK) {
            inq_hash64_u32_le(&s->hash, gfx.version);
            inq_hash64_u32_le(&s->hash, gfx.root_tag);
            hash_box(&s->hash, gfx.root_rect);
            inq_hash64_u32_le(&s->hash, gfx.root_id);
            inq_hash64_u32_le(&s->hash, gfx.root_flag);
            hash_str(&s->hash, gfx.root_name);
            inq_hash64_bytes(&s->hash, gfx.root_layout, sizeof gfx.root_layout);
            inq_hash64_u32_le(&s->hash, gfx.has_tail_counts);
            inq_hash64_u32_le(&s->hash, gfx.root_grp_count);
            inq_hash64_u32_le(&s->hash, gfx.root_widget_count);
            inq_hash64_u64_le(&s->hash, gfx.total_nodes);
            inq_hash64_u64_le(&s->hash, gfx.total_anims);
            inq_hash64_u64_le(&s->hash, gfx.anim_count);
            for (size_t i = 0; i < gfx.anim_count; ++i) hash_ani(&s->hash, &gfx.anims[i]);
            hash_zgrid(&s->hash, gfx.has_zgrid, gfx.zgrid_hdr, gfx.zgrid_mw,
                       gfx.zgrid_mh, gfx.zgrid_cw, gfx.zgrid_ch, gfx.zgrid_cells);
            hash_widgets(&s->hash, gfx.widgets, gfx.widget_count);
            hash_groups(&s->hash, gfx.groups, gfx.group_count);
            inq_hash64_u64_le(&s->hash, gfx.child_count);
            for (size_t i = 0; i < gfx.child_count; ++i)
                hash_lgfx_node(&s->hash, &gfx.children[i]);
            inq_hash64_u64_le(&s->hash, gfx.zone_count);
            for (size_t i = 0; i < gfx.zone_count; ++i) {
                const struct inq_lgfx_zone *zone = &gfx.zones[i];
                inq_hash64_u32_le(&s->hash, zone->flags);
                hash_box(&s->hash, zone->rect);
                inq_hash64_u32_le(&s->hash, zone->tag);
                inq_hash64_u32_le(&s->hash, zone->sub_flag);
                inq_hash64_u64_le(&s->hash, zone->layer_id_count);
                for (size_t j = 0; j < zone->layer_id_count; ++j)
                    inq_hash64_u32_le(&s->hash, zone->layer_ids[j]);
                inq_hash64_u64_le(&s->hash, zone->extra_id_count);
                for (size_t j = 0; j < zone->extra_id_count; ++j)
                    inq_hash64_u32_le(&s->hash, zone->extra_ids[j]);
            }
            if (info) printf("format=lgfx version=%u animations=%zu tail_bytes=%zu nodes=%zu total_anims=%zu",
                             gfx.version, gfx.anim_count, gfx.tail_bytes, gfx.total_nodes, gfx.total_anims);
        }
        inq_lgfx_free(&gfx);
        return err;
    }
    default:
        return INQ_FMT_ERR_INVALID_ARG;
    }
}

static const char *read_asset(const struct inq_vfs *vfs, struct scan *s,
                              const char *path, enum format *type, bool info)
{
    uint8_t *buf = NULL;
    size_t len = 0;
    enum inq_vfs_error err = inq_vfs_read_alloc(vfs, path, &buf, &len);
    if (err != INQ_VFS_OK) { free(buf); return inq_vfs_strerror(err); }
    if (info) *type = identify(path, buf, len);
    struct inq_hash64 previous = s->hash;
    enum inq_fmt_err fmt_err = inspect(s, type, buf, len, info);
    free(buf);
    if (fmt_err != INQ_FMT_OK) s->hash = previous;
    return fmt_err == INQ_FMT_OK ? NULL : inq_fmt_err_str(fmt_err);
}

static int verify(const struct inq_vfs *vfs, struct scan *s, bool include_deferred)
{
    size_t ok[FORMAT_COUNT] = {0}, fail = 0, deferred = 0, visited = 0;
    for (size_t a = 0; a < inq_vfs_archive_count(vfs); ++a) {
        const struct inq_drpk *arc = inq_vfs_archive(vfs, a);
        const char *archive = inq_vfs_archive_path(vfs, a);
        bool ui = ends_with(archive, "_ui.dat");
        for (size_t i = 0; i < inq_drpk_entry_count(arc); ++i) {
            char path[INQ_VFS_PATH_MAX];
            if (visited++ >= ENTRY_BUDGET) { report(archive, "entry budget exceeded"); return 1; }
            enum inq_vfs_error err = inq_drpk_entry_path(arc, i, path, sizeof path);
            if (err != INQ_VFS_OK) { report(archive, inq_vfs_strerror(err)); return 1; }
            enum format type = extension(path);
            if (type == FORMAT_COUNT) continue;
            /* A physical entry participates only if it wins the overlay lookup. */
            struct inq_vfs_stat st;
            err = inq_vfs_stat(vfs, path, &st);
            if (err != INQ_VFS_OK) { report(path, inq_vfs_strerror(err)); return 1; }
            if (st.archive_index != a || st.entry_index != i) continue;
            if (type == UI_LGFX && !ui && !include_deferred) { ++deferred; continue; }
            const char *error = read_asset(vfs, s, path, &type, false);
            if (error) { report(path, error); ++fail; goto summary; }
            ++ok[type];
        }
    }
summary:
    fputs("FMT3_VERIFY_SUMMARY", stdout);
    size_t total = 0;
    for (size_t i = 0; i < FORMAT_COUNT; ++i) {
        printf(" %s=%zu", names[i], ok[i]);
        total += ok[i];
    }
    printf(" ok=%zu fail=%zu is_anim=%zu deferred_lgfx=%zu digest=0x%016llx\n",
           total, fail, ok[TGA_ANIM], deferred, (unsigned long long)inq_hash64_finish(&s->hash));
    return fail != 0;
}

int main(int argc, char **argv)
{
    bool info = argc == 4 && !strcmp(argv[1], "info");
    bool include_deferred = argc == 4 && !strcmp(argv[3], "--include-deferred-lgfx");
    if (!info && !((argc == 3 || include_deferred) && !strcmp(argv[1], "verify"))) {
        fputs("usage: fmt3dump info <gamedata_dir> <vfs_path>\n"
              "       fmt3dump verify <gamedata_dir> [--include-deferred-lgfx]\n", stderr);
        return 2;
    }
    struct inq_vfs *vfs = inq_vfs_create();
    if (!vfs) { report(argv[2], "out of memory"); return 1; }
    enum inq_vfs_error err = inq_vfs_mount_gamedata(vfs, argv[2], NULL);
    struct scan scan = {.remaining = BYTE_BUDGET};
    inq_hash64_init(&scan.hash);
    int status = 1;
    if (err != INQ_VFS_OK) report(argv[2], inq_vfs_strerror(err));
    else if (info) {
        enum format type;
        const char *error = read_asset(vfs, &scan, argv[3], &type, true);
        if (error) report(argv[3], error);
        else {
            printf(" digest=0x%016llx\n", (unsigned long long)inq_hash64_finish(&scan.hash));
            status = 0;
        }
    } else status = verify(vfs, &scan, include_deferred);
    free(scan.pixels);
    inq_vfs_destroy(vfs);
    if (fflush(stdout) != 0 || ferror(stdout) != 0) {
        report("stdout", "write error");
        return 1;
    }
    return status;
}
