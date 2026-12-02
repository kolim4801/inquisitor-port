/* SPDX-License-Identifier: GPL-3.0-or-later */

#include "core/core.h"
#include "fmt/fmt_img.h"
#include "fmt/fmt_map.h"
#include "fmt/fmt_mps.h"
#include "vfs/vfs.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum fmt5_kind {
    FMT5_MAP,
    FMT5_MPS,
    FMT5_GFX,
    FMT5_OTHER
};

struct fmt5_counts {
    size_t total;
    size_t ok;
};

static void print_safe(const char *path)
{
    for (; *path != '\0'; ++path) {
        unsigned char ch = (unsigned char)*path;

        if (ch >= 0x20u && ch <= 0x7eu && ch != '\\')
            fputc(ch, stderr);
        else
            fprintf(stderr, "\\x%02x", (unsigned int)ch);
    }
}

static enum fmt5_kind path_kind(const char *path)
{
    char suffix[5];
    size_t len = strlen(path);

    if (len < 4u)
        return FMT5_OTHER;
    for (size_t i = 0; i < 4u; ++i) {
        char ch = path[len - 4u + i];

        suffix[i] = ch >= 'A' && ch <= 'Z' ? (char)(ch - 'A' + 'a') : ch;
    }
    suffix[4] = '\0';
    if (strcmp(suffix, ".map") == 0)
        return FMT5_MAP;
    if (strcmp(suffix, ".mps") == 0)
        return FMT5_MPS;
    if (strcmp(suffix, ".gfx") == 0)
        return FMT5_GFX;
    return FMT5_OTHER;
}

static void hash_str(struct inq_hash64 *hash, const char *s)
{
    size_t len = strlen(s);
    inq_hash64_u64_le(hash, len);
    if (len != 0u)
        inq_hash64_bytes(hash, s, len);
}

static void hash_map_point(struct inq_hash64 *hash, const struct inq_map_point *p)
{
    inq_hash64_i64_le(hash, p->x);
    inq_hash64_i64_le(hash, p->y);
}

static enum inq_fmt_err hash_map(struct inq_hash64 *hash,
                                 const uint8_t *buf, size_t len)
{
    struct inq_map map = {0};
    enum inq_fmt_err err = inq_map_parse(buf, len, &map);

    if (err == INQ_FMT_OK) {
        inq_hash64_u64_le(hash, len);
        inq_hash64_bytes(hash, buf, len);
        inq_hash64_u32_le(hash, map.w);
        inq_hash64_u32_le(hash, map.h);
        inq_hash64_u32_le(hash, map.tile_w);
        inq_hash64_u32_le(hash, map.tile_h);
        inq_hash64_u64_le(hash, map.tile_count);
        inq_hash64_u64_le(hash, map.region_count);
        inq_hash64_u64_le(hash, map.npc_count);
        inq_hash64_u64_le(hash, map.object_count);
        inq_hash64_u64_le(hash, map.item_count);
        inq_hash64_u64_le(hash, map.trap_count);
        inq_hash64_u64_le(hash, map.script_count);
        for (size_t i = 0; i < map.tile_count; ++i)
            inq_hash64_u32_le(hash, map.tiles[i]);
        for (size_t i = 0; i < map.region_count; ++i) {
            const struct inq_map_region *r = &map.regions[i];
            hash_str(hash, r->name);
            hash_str(hash, r->dst);
            hash_str(hash, r->tag);
            hash_str(hash, r->extra);
            inq_hash64_u32_le(hash, r->flags);
            inq_hash64_u64_le(hash, r->rect_count);
            for (size_t j = 0; j < r->rect_count; ++j) {
                const struct inq_map_rect *rect = &r->rects[j];
                inq_hash64_i64_le(hash, rect->x1);
                inq_hash64_i64_le(hash, rect->y1);
                inq_hash64_i64_le(hash, rect->x2);
                inq_hash64_i64_le(hash, rect->y2);
            }
            inq_hash64_u64_le(hash, r->list_b_count);
            for (size_t j = 0; j < r->list_b_count; ++j)
                inq_hash64_bytes(hash, r->list_b[j].raw, sizeof r->list_b[j].raw);
        }
        for (size_t i = 0; i < map.npc_count; ++i) {
            const struct inq_map_npc *npc = &map.npcs[i];
            inq_hash64_i64_le(hash, npc->x);
            inq_hash64_i64_le(hash, npc->y);
            inq_hash64_u32_le(hash, npc->f8);
            inq_hash64_u32_le(hash, npc->f12);
            inq_hash64_u32_le(hash, npc->f98);
            inq_hash64_u32_le(hash, npc->f102);
            inq_hash64_u32_le(hash, npc->b96);
            inq_hash64_u32_le(hash, npc->b97);
            hash_str(hash, npc->id);
            hash_str(hash, npc->script);
            inq_hash64_u64_le(hash, npc->waypoint_count);
            for (size_t j = 0; j < npc->waypoint_count; ++j)
                hash_map_point(hash, &npc->waypoints[j]);
        }
        for (size_t i = 0; i < map.object_count; ++i) {
            const struct inq_map_object *obj = &map.objects[i];
            inq_hash64_u32_le(hash, obj->f0);
            inq_hash64_u32_le(hash, obj->f4);
            inq_hash64_u32_le(hash, obj->f8);
            inq_hash64_u32_le(hash, obj->tail_u0);
            inq_hash64_u32_le(hash, obj->tail_u1);
            inq_hash64_i64_le(hash, obj->tail_i2);
            inq_hash64_u32_le(hash, obj->tail_u3);
            hash_str(hash, obj->name);
            hash_str(hash, obj->tag);
            hash_str(hash, obj->extra);
            hash_map_point(hash, &obj->pos);
            inq_hash64_u64_le(hash, obj->sub_count);
            for (size_t j = 0; j < obj->sub_count; ++j)
                hash_map_point(hash, &obj->sub_points[j]);
            hash_str(hash, obj->anim_open);
            hash_str(hash, obj->anim_close);
            hash_str(hash, obj->anim_closed);
            hash_str(hash, obj->anim_lock);
        }
        for (size_t i = 0; i < map.item_count; ++i) {
            const struct inq_map_item *item = &map.items[i];
            inq_hash64_u32_le(hash, item->kind);
            inq_hash64_i64_le(hash, item->x);
            inq_hash64_i64_le(hash, item->y);
            inq_hash64_u32_le(hash, item->count);
            inq_hash64_u32_le(hash, item->sub);
            hash_str(hash, item->item_id);
        }
        for (size_t i = 0; i < map.trap_count; ++i) {
            const struct inq_map_trap *trap = &map.traps[i];
            inq_hash64_u32_le(hash, trap->flags);
            inq_hash64_u32_le(hash, trap->kind);
            inq_hash64_i64_le(hash, trap->x1);
            inq_hash64_i64_le(hash, trap->y1);
            inq_hash64_i64_le(hash, trap->x2);
            inq_hash64_i64_le(hash, trap->y2);
            inq_hash64_bytes(hash, trap->raw, sizeof trap->raw);
        }
        for (size_t i = 0; i < map.script_count; ++i) {
            hash_str(hash, map.scripts[i].name);
            inq_hash64_u64_le(hash, map.scripts[i].utf8_len);
            if (map.scripts[i].utf8_len != 0u)
                inq_hash64_bytes(hash, map.scripts[i].utf8,
                                 map.scripts[i].utf8_len);
        }
    }
    inq_map_free(&map);
    return err;
}

static enum inq_fmt_err hash_mps(struct inq_hash64 *hash,
                                 const uint8_t *buf, size_t len)
{
    struct inq_mps mps = {0};
    enum inq_fmt_err err = inq_mps_parse(buf, len, &mps);

    if (err == INQ_FMT_OK) {
        inq_hash64_u64_le(hash, len);
        inq_hash64_bytes(hash, buf, len);
        inq_hash64_u64_le(hash, mps.poly_count);
        inq_hash64_u64_le(hash, mps.vert_count);
        for (size_t i = 0; i < mps.poly_count; ++i) {
            inq_hash64_u32_le(hash, mps.polys[i].flags);
            inq_hash64_u32_le(hash, mps.polys[i].vert_start);
            inq_hash64_u32_le(hash, mps.polys[i].vert_count);
            inq_hash64_u32_le(hash, mps.polys[i].c0);
            inq_hash64_u32_le(hash, mps.polys[i].c1);
            inq_hash64_u32_le(hash, mps.polys[i].c2);
            inq_hash64_i64_le(hash, mps.polys[i].min_x);
            inq_hash64_i64_le(hash, mps.polys[i].min_y);
            inq_hash64_i64_le(hash, mps.polys[i].max_x);
            inq_hash64_i64_le(hash, mps.polys[i].max_y);
        }
        for (size_t i = 0; i < mps.vert_count; ++i) {
            inq_hash64_i64_le(hash, mps.verts[i].x);
            inq_hash64_i64_le(hash, mps.verts[i].y);
            inq_hash64_u32_le(hash, mps.verts[i].edge);
        }
    }
    inq_mps_free(&mps);
    return err;
}

static void hash_ani(struct inq_hash64 *hash, const struct inq_ani *ani)
{
    inq_hash64_u32_le(hash, (uint32_t)ani->kind);
    inq_hash64_u32_le(hash, ani->version);
    inq_hash64_u32_le(hash, ani->enabled);
    for (size_t i = 0; i < 4u; ++i)
        inq_hash64_i64_le(hash, ani->box[i]);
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
        const struct inq_ani_frame *frame = &ani->frames[i];
        inq_hash64_i64_le(hash, frame->dx);
        inq_hash64_i64_le(hash, frame->dy);
        for (size_t j = 0; j < 8u; ++j)
            inq_hash64_i64_le(hash, frame->quad[j]);
        inq_hash64_u32_le(hash, frame->delay_ms);
        inq_hash64_u32_le(hash, frame->color_key);
        inq_hash64_u32_le(hash, frame->has_quad);
        hash_str(hash, frame->path);
    }
}

static void hash_zgrid(struct inq_hash64 *hash, uint8_t has_zgrid,
                       const uint8_t hdr[12],
                       uint32_t mw, uint32_t mh, uint32_t cw, uint32_t ch,
                       const int16_t *cells)
{
    inq_hash64_u32_le(hash, has_zgrid);
    if (has_zgrid) inq_hash64_bytes(hash, hdr, 12u);
    inq_hash64_u32_le(hash, mw);
    inq_hash64_u32_le(hash, mh);
    inq_hash64_u32_le(hash, cw);
    inq_hash64_u32_le(hash, ch);
    if (has_zgrid) {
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

static void hash_lgfx_node(struct inq_hash64 *hash,
                           const struct inq_lgfx_node *node)
{
    hash_str(hash, node->name);
    inq_hash64_u32_le(hash, node->id);
    inq_hash64_u32_le(hash, node->flag);
    inq_hash64_u32_le(hash, node->node_type);
    for (size_t i = 0; i < 4u; ++i)
        inq_hash64_i64_le(hash, node->rect[i]);
    inq_hash64_u32_le(hash, node->visible_anim_count);
    inq_hash64_u64_le(hash, node->anim_count);
    for (size_t i = 0; i < node->anim_count; ++i)
        hash_ani(hash, &node->anims[i]);
    hash_zgrid(hash, node->has_zgrid, node->zgrid_hdr, node->zgrid_mw, node->zgrid_mh,
               node->zgrid_cw, node->zgrid_ch, node->zgrid_cells);
    hash_widgets(hash, node->widgets, node->widget_count);
    hash_groups(hash, node->groups, node->group_count);
    inq_hash64_u64_le(hash, node->child_count);
    for (size_t i = 0; i < node->child_count; ++i)
        hash_lgfx_node(hash, &node->children[i]);
}

static enum inq_fmt_err hash_gfx(struct inq_hash64 *hash,
                                 const uint8_t *buf, size_t len)
{
    struct inq_lgfx gfx = {0};
    enum inq_fmt_err err = inq_lgfx_parse(buf, len, &gfx);

    if (err == INQ_FMT_OK) {
        inq_hash64_u64_le(hash, len);
        inq_hash64_bytes(hash, buf, len);
        inq_hash64_u32_le(hash, gfx.version);
        inq_hash64_u32_le(hash, gfx.root_tag);
        for (size_t i = 0; i < 4u; ++i)
            inq_hash64_i64_le(hash, gfx.root_rect[i]);
        inq_hash64_u32_le(hash, gfx.root_id);
        inq_hash64_u32_le(hash, gfx.root_flag);
        hash_str(hash, gfx.root_name);
        inq_hash64_bytes(hash, gfx.root_layout, sizeof gfx.root_layout);
        inq_hash64_u32_le(hash, gfx.has_tail_counts);
        inq_hash64_u32_le(hash, gfx.root_grp_count);
        inq_hash64_u32_le(hash, gfx.root_widget_count);
        inq_hash64_u64_le(hash, gfx.total_nodes);
        inq_hash64_u64_le(hash, gfx.total_anims);
        inq_hash64_u64_le(hash, gfx.anim_count);
        for (size_t i = 0; i < gfx.anim_count; ++i)
            hash_ani(hash, &gfx.anims[i]);
        hash_zgrid(hash, gfx.has_zgrid, gfx.zgrid_hdr, gfx.zgrid_mw,
                   gfx.zgrid_mh, gfx.zgrid_cw, gfx.zgrid_ch, gfx.zgrid_cells);
        hash_widgets(hash, gfx.widgets, gfx.widget_count);
        hash_groups(hash, gfx.groups, gfx.group_count);
        inq_hash64_u64_le(hash, gfx.child_count);
        for (size_t i = 0; i < gfx.child_count; ++i)
            hash_lgfx_node(hash, &gfx.children[i]);
        inq_hash64_u64_le(hash, gfx.zone_count);
        for (size_t i = 0; i < gfx.zone_count; ++i) {
            const struct inq_lgfx_zone *zone = &gfx.zones[i];
            inq_hash64_u32_le(hash, zone->flags);
            for (size_t j = 0; j < 4u; ++j)
                inq_hash64_i64_le(hash, zone->rect[j]);
            inq_hash64_u32_le(hash, zone->tag);
            inq_hash64_u32_le(hash, zone->sub_flag);
            inq_hash64_u64_le(hash, zone->layer_id_count);
            for (size_t j = 0; j < zone->layer_id_count; ++j)
                inq_hash64_u32_le(hash, zone->layer_ids[j]);
            inq_hash64_u64_le(hash, zone->extra_id_count);
            for (size_t j = 0; j < zone->extra_id_count; ++j)
                inq_hash64_u32_le(hash, zone->extra_ids[j]);
        }
    }
    inq_lgfx_free(&gfx);
    return err;
}

int main(int argc, char **argv)
{
    struct inq_hash64 map_hash, mps_hash, gfx_hash;
    struct fmt5_counts counts[FMT5_OTHER] = {0};
    size_t fail = 0;
    struct inq_vfs *vfs;
    enum inq_vfs_error vfs_err;

    if (argc != 3 || strcmp(argv[1], "verify") != 0) {
        fputs("Usage: fmt5dump verify <gamedata_dir>\n", stderr);
        return 2;
    }

    inq_hash64_init(&map_hash);
    inq_hash64_init(&mps_hash);
    inq_hash64_init(&gfx_hash);
    vfs = inq_vfs_create();
    if (vfs == NULL) {
        fputs("create VFS failed\n", stderr);
        ++fail;
        goto summary;
    }
    vfs_err = inq_vfs_mount_gamedata(vfs, argv[2], NULL);
    if (vfs_err != INQ_VFS_OK) {
        fputs("mount ", stderr);
        print_safe(argv[2]);
        fprintf(stderr, ": %s\n", inq_vfs_strerror(vfs_err));
        ++fail;
        goto destroy;
    }

    for (size_t a = 0; a < inq_vfs_archive_count(vfs); ++a) {
        const struct inq_drpk *arc = inq_vfs_archive(vfs, a);

        for (size_t i = 0; i < inq_drpk_entry_count(arc); ++i) {
            char path[INQ_VFS_PATH_MAX];
            enum fmt5_kind kind;
            struct inq_drpk_entry info;
            size_t max_bytes;
            uint8_t *buf = NULL;
            size_t len = 0;
            enum inq_fmt_err err;

            vfs_err = inq_drpk_entry_path(arc, i, path, sizeof path);
            if (vfs_err != INQ_VFS_OK) {
                fprintf(stderr, "entry %zu in archive %zu: %s\n",
                        i, a, inq_vfs_strerror(vfs_err));
                ++fail;
                continue;
            }
            kind = path_kind(path);
            if (kind == FMT5_OTHER)
                continue;
            vfs_err = inq_drpk_entry_info(arc, i, &info);
            if (vfs_err != INQ_VFS_OK) {
                fputs("info ", stderr);
                print_safe(path);
                fprintf(stderr, ": %s\n", inq_vfs_strerror(vfs_err));
                ++fail;
                continue;
            }

            ++counts[kind].total;
            max_bytes = kind == FMT5_MPS
                ? (8u + (size_t)INQ_FMT_MPS_MAX_POLYS * 20u
                      + (size_t)INQ_FMT_MPS_MAX_VERTS * 12u)
                : INQ_VFS_MAX_SINGLE_READ;
            err = INQ_FMT_ERR_OVERFLOW;
            if ((size_t)info.uncompressed_size <= max_bytes) {
                vfs_err = inq_drpk_read_entry(arc, i, &buf, &len, NULL);
                if (vfs_err != INQ_VFS_OK) {
                    fputs("read ", stderr);
                    print_safe(path);
                    fprintf(stderr, ": %s\n", inq_vfs_strerror(vfs_err));
                    free(buf);
                    ++fail;
                    continue;
                }

                if (kind == FMT5_MAP)
                    err = hash_map(&map_hash, buf, len);
                else if (kind == FMT5_MPS)
                    err = hash_mps(&mps_hash, buf, len);
                else
                    err = hash_gfx(&gfx_hash, buf, len);
                free(buf);
            }
            if (err != INQ_FMT_OK) {
                fputs("decode ", stderr);
                print_safe(path);
                fprintf(stderr, ": %s\n", inq_fmt_err_str(err));
                ++fail;
                continue;
            }
            ++counts[kind].ok;
        }
    }

    if (counts[FMT5_MAP].total == 0u
        || counts[FMT5_MPS].total == 0u
        || counts[FMT5_GFX].total == 0u) {
        fputs("missing entries for one or more formats (.map, .mps, .gfx)\n",
              stderr);
        ++fail;
    }

destroy:
    inq_vfs_destroy(vfs);
summary:
    printf("FMT5_VERIFY_SUMMARY map=%zu/%zu mps=%zu/%zu gfx=%zu/%zu fail=%zu"
           " map_digest=0x%016" PRIx64 " mps_digest=0x%016" PRIx64
           " gfx_digest=0x%016" PRIx64 "\n",
           counts[FMT5_MAP].ok, counts[FMT5_MAP].total,
           counts[FMT5_MPS].ok, counts[FMT5_MPS].total,
           counts[FMT5_GFX].ok, counts[FMT5_GFX].total, fail,
           inq_hash64_finish(&map_hash), inq_hash64_finish(&mps_hash),
           inq_hash64_finish(&gfx_hash));
    if (fflush(stdout) == EOF || ferror(stdout))
        ++fail;
    return fail != 0u;
}
