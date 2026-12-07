/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ui/world_render.h"

#include "render/render.h"
#include "sim/world.h"
#include "vfs/vfs.h"
#include "video/video.h"

#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const struct inq_rgba8 white = { 255u, 255u, 255u, 255u };

static int32_t clamp_i32(int64_t v)
{
    if (v < INT32_MIN)
        return INT32_MIN;
    if (v > INT32_MAX)
        return INT32_MAX;
    return (int32_t)v;
}

static bool load_sprite(struct inq_world *world, const char *path, bool luma_alpha,
                        struct inq_surface_view *sv)
{
    return path && path[0] &&
           inq_render_cache_load_vfs(world->img_cache, world->vfs, path,
                                     luma_alpha, sv) == INQ_FMT_OK;
}

static void push_full_sprite(struct inq_scene *scene, uint8_t layer, int32_t y_sort,
                             struct inq_surface_view sv, struct inq_rect_i32 dst)
{
    inq_scene_push_sprite(scene, layer, y_sort, sv,
                          (struct inq_rect_i32){ 0, 0, sv.w, sv.h }, dst, white, false);
}

static enum inq_blend_mode map_ani_blend(uint8_t mode)
{
    switch (mode) {
    case 0x41u: return INQ_BLEND_SHADOW_MUL;
    case 0x62u:
        /* D3DBLEND_ONE / D3DBLEND_INVSRCALPHA: 0x62 TGAs are authored premultiplied (including a=0 additive specular/glow texels). */
        return INQ_BLEND_PREMUL;
    case 0x22u: return INQ_BLEND_ADD_ONE;
    case 0x23u: return INQ_BLEND_ADD_SRCCOLOR;
    case 0x25u: return INQ_BLEND_ADDITIVE;
    case 0x29u: return INQ_BLEND_LIGHT_MUL;
    case 0x65u: return INQ_BLEND_COLORKEY;
    case 0x19u: return INQ_BLEND_MODULATE;
    default: return INQ_BLEND_ALPHA;
    }
}

static bool quad_visible(const int64_t corners[8], uint32_t vw, uint32_t vh)
{
    int64_t min_x = INT64_MAX, max_x = INT64_MIN;
    int64_t min_y = INT64_MAX, max_y = INT64_MIN;
    for (size_t k = 0; k < 8u; k += 2u) {
        if (corners[k] < min_x) min_x = corners[k];
        if (corners[k] > max_x) max_x = corners[k];
        if (corners[k + 1u] < min_y) min_y = corners[k + 1u];
        if (corners[k + 1u] > max_y) max_y = corners[k + 1u];
    }
    return max_x >= 0 && min_x < (int64_t)vw && max_y >= 0 && min_y < (int64_t)vh &&
           min_x >= INT32_MIN && max_x <= INT32_MAX &&
           min_y >= INT32_MIN && max_y <= INT32_MAX;
}

static void push_ani_frame(struct inq_scene *scene, struct inq_world *world,
                           uint8_t layer, int32_t y_sort, const struct inq_ani *ani,
                           size_t fidx, size_t fx_idx, int64_t off_x, int64_t off_y,
                           uint32_t vw, uint32_t vh)
{
    if (!ani->enabled || ani->frame_count == 0u)
        return;

    if (fidx >= ani->frame_count)
        fidx = ani->frame_count - 1u;
    const struct inq_ani_frame *frame = &ani->frames[fidx];
    int64_t bx = (int64_t)ani->box[0] + off_x;
    int64_t by = (int64_t)ani->box[1] + off_y;
    int64_t bw = ani->box[2];
    int64_t bh = ani->box[3];
    int64_t corners[8];
    if (frame->has_quad) {
        for (size_t k = 0; k < 8u; k += 2u) {
            corners[k] = bx + frame->quad[k];
            corners[k + 1u] = by + frame->quad[k + 1u];
        }
        if (!quad_visible(corners, vw, vh))
            return;
    } else if (bw > 0 && bh > 0 &&
               (bx + bw <= 0 || bx >= vw || by + bh <= 0 || by >= vh)) {
        return;
    }

    struct inq_surface_view sv;
    if (!load_sprite(world, frame->path, false, &sv))
        return;

    int64_t w = bw > 0 ? bw : sv.w;
    int64_t h = bh > 0 ? bh : sv.h;
    struct inq_rgba8 cc[4] = { white, white, white, white };
    bool cc_uniform = true;
    if (ani->has_fx_color) {
        const struct inq_ani_fx_keyframe *keyframe =
            ani->fx_keyframes && fx_idx < ani->fx_keyframe_count
                ? &ani->fx_keyframes[fx_idx] : NULL;
        for (size_t k = 0; k < 4u; ++k) {
            const uint8_t *rgba = keyframe ? keyframe->corner_rgba[k] : ani->fx_corner_rgba[k];
            cc[k] = (struct inq_rgba8){ rgba[0], rgba[1], rgba[2], rgba[3] };
            if (cc[k].r != cc[0].r || cc[k].g != cc[0].g ||
                cc[k].b != cc[0].b || cc[k].a != cc[0].a)
                cc_uniform = false;
        }
    }

    size_t prev = scene->count;
    if (!frame->has_quad && (!ani->has_fx_color || cc_uniform || w == 1 || h == 1)) {
        struct inq_rgba8 tint = cc[0];
        if (!cc_uniform) {
            tint = (struct inq_rgba8){
                (cc[0].r + cc[1].r + cc[2].r + cc[3].r + 2u) / 4u,
                (cc[0].g + cc[1].g + cc[2].g + cc[3].g + 2u) / 4u,
                (cc[0].b + cc[1].b + cc[2].b + cc[3].b + 2u) / 4u,
                (cc[0].a + cc[1].a + cc[2].a + cc[3].a + 2u) / 4u
            };
        }
        if (bx + w <= 0 || bx >= vw || by + h <= 0 || by >= vh ||
            bx < INT32_MIN || bx > INT32_MAX || by < INT32_MIN || by > INT32_MAX)
            return;
        inq_scene_push_sprite(scene, layer, y_sort, sv,
                              (struct inq_rect_i32){ 0, 0, sv.w, sv.h },
                              (struct inq_rect_i32){ (int32_t)bx, (int32_t)by,
                                                     (uint32_t)w, (uint32_t)h },
                              tint, false);
    } else {
        if (!frame->has_quad) {
            int64_t right = bx + w - 1;
            int64_t bottom = by + h - 1;
            corners[0] = corners[4] = bx;
            corners[1] = corners[3] = by;
            corners[2] = corners[6] = right;
            corners[5] = corners[7] = bottom;
            if (!quad_visible(corners, vw, vh))
                return;
        }

        int32_t quad_xy[8];
        for (size_t k = 0; k < 4u; ++k) {
            quad_xy[2u * k] = (int32_t)corners[2u * k];
            quad_xy[2u * k + 1u] = (int32_t)corners[2u * k + 1u];
        }
        inq_scene_push_quad(scene, layer, y_sort, sv, quad_xy, cc);
    }
    if (scene->count > prev)
        inq_scene_set_last_blend(scene, map_ani_blend(ani->blend_mode));
}

static size_t select_fx_keyframe(const struct inq_ani *ani, uint64_t tick)
{
    if (!ani->fx_keyframes || ani->fx_keyframe_count <= 1u)
        return 0u;

    uint64_t total_ms = 0u;
    for (size_t k = 0; k < ani->fx_keyframe_count; ++k) {
        uint64_t d = ani->fx_keyframes[k].delay_ms > 0u ? ani->fx_keyframes[k].delay_ms : 132u;
        if (d > UINT64_MAX - total_ms) {
            total_ms = UINT64_MAX;
            break;
        }
        total_ms += d;
    }

    uint64_t wrapped = tick % total_ms;
    uint64_t elapsed = wrapped <= UINT64_MAX / 33u ? (wrapped * 33u) % total_ms : wrapped;
    for (size_t k = 0; k < ani->fx_keyframe_count; ++k) {
        uint64_t d = ani->fx_keyframes[k].delay_ms > 0u ? ani->fx_keyframes[k].delay_ms : 132u;
        if (elapsed < d)
            return k;
        elapsed -= d;
    }
    return 0u;
}

static void push_ani(struct inq_scene *scene, struct inq_world *world,
                     uint8_t layer, int32_t y_sort, const struct inq_ani *ani,
                     int64_t off_x, int64_t off_y, uint32_t vw, uint32_t vh)
{
    size_t fidx = ani->frame_count > 1u
        ? (size_t)((world->tick / 4u) % ani->frame_count) : 0u;
    size_t fx_idx = select_fx_keyframe(ani, world->tick);
    push_ani_frame(scene, world, layer, y_sort, ani, fidx, fx_idx, off_x, off_y, vw, vh);
}

static void push_ui_ani(struct inq_scene *scene, struct inq_world *world,
                        uint8_t layer, int32_t y_sort, const struct inq_ani *ani,
                        int64_t off_x, int64_t off_y, uint32_t vw, uint32_t vh)
{
    size_t fidx = 0u;
    if (ani->enabled && ani->frame_count > 1u) {
        for (size_t f = 0; f < ani->frame_count; ++f) {
            if (strstr(ani->frames[f].path, "normal") != NULL) {
                fidx = f;
                break;
            }
        }
    }
    push_ani_frame(scene, world, layer, y_sort, ani, fidx, 0u, off_x, off_y, vw, vh);
}

static bool player_inside(const struct inq_world *world, const int32_t rect[4],
                          int64_t right, int64_t bottom)
{
    return world->player_x >= rect[0] && world->player_x <= right &&
           world->player_y >= rect[1] && world->player_y <= bottom;
}

static bool overlaps_view(const struct inq_world *world, const int32_t rect[4],
                          int64_t right, int64_t bottom, uint32_t vw, uint32_t vh)
{
    return right >= world->cam_x && rect[0] <= (int64_t)world->cam_x + vw &&
           bottom >= world->cam_y && rect[1] <= (int64_t)world->cam_y + vh;
}

static unsigned char ascii_lower(unsigned char c)
{
    return c >= 'A' && c <= 'Z' ? (unsigned char)(c + ('a' - 'A')) : c;
}

static bool prefix_eq_ci(const char *s, const char *prefix, size_t len)
{
    for (size_t i = 0; i < len; ++i) {
        if (s[i] == '\0' || prefix[i] == '\0' ||
            ascii_lower((unsigned char)s[i]) != ascii_lower((unsigned char)prefix[i]))
            return false;
    }
    return true;
}

static bool str_eq_ci(const char *a, const char *b)
{
    size_t len = strlen(a);
    return prefix_eq_ci(b, a, len) && b[len] == '\0';
}

static bool is_bg_child_name(const char *name)
{
    return str_eq_ci(name, "bg") || prefix_eq_ci(name, "bg_", 3u) ||
           str_eq_ci(name, "background") || str_eq_ci(name, "base");
}

static bool ends_with_ci(const char *s, const char *suffix)
{
    size_t len = strlen(s);
    size_t suffix_len = strlen(suffix);
    if (len < suffix_len)
        return false;
    s += len - suffix_len;
    for (size_t i = 0; i < suffix_len; ++i) {
        if (ascii_lower((unsigned char)s[i]) != ascii_lower((unsigned char)suffix[i]))
            return false;
    }
    return true;
}

static bool classify_muc_lgfx_node(const char *name, uint8_t *out_group, uint8_t *out_dev)
{
    static const struct {
        const char *name;
        uint8_t group;
        uint8_t dev;
    } variants[] = {
        { "klada_nic", 1u, INQ_MUC_NONE },
        { "klada_muz", 1u, INQ_MUC_KLADA_MALE },
        { "klada_zena", 1u, INQ_MUC_KLADA_FEMALE },
        { "stul_nic", 2u, INQ_MUC_NONE },
        { "stul_muz", 2u, INQ_MUC_STUL_MALE },
        { "stul_zena", 2u, INQ_MUC_STUL_FEMALE },
        { "skripec_nic", 3u, INQ_MUC_NONE },
        { "skripec_muz", 3u, INQ_MUC_SKRIPEC_MALE },
        { "skripec_zena", 3u, INQ_MUC_SKRIPEC_FEMALE },
        { "panna_nic", 4u, INQ_MUC_NONE },
        { "panna_muz", 4u, INQ_MUC_PANNA_MALE },
        { "panna_zena", 4u, INQ_MUC_PANNA_FEMALE },
        { "hranice_nic", 5u, INQ_MUC_NONE },
        { "hranice_muz", 5u, INQ_MUC_PYRE_MALE },
        { "hranice_zena", 5u, INQ_MUC_PYRE_FEMALE },
    };

    *out_group = 0u;
    *out_dev = 0u;
    size_t nlen = strlen(name);
    for (size_t i = 0; i < sizeof variants / sizeof variants[0]; ++i) {
        const char *suffix = variants[i].name;
        if (variants[i].group == 5u) {
            size_t slen = strlen(suffix);
            if (!ends_with_ci(name, suffix) ||
                (nlen != slen && name[nlen - slen - 1u] != '_'))
                continue;
        } else if (!str_eq_ci(name, suffix)) {
            continue;
        }
        *out_group = variants[i].group;
        *out_dev = variants[i].dev;
        return true;
    }
    return false;
}

static uint8_t muc_device_group(uint8_t dev)
{
    if (dev < 1u || dev > 10u)
        return 0u;
    return (uint8_t)((dev + 1u) / 2u);
}

static void select_level_children(const struct inq_world *world, size_t count,
                                  uint32_t vw, uint32_t vh, bool *active)
{
    const struct inq_lgfx *gfx = &world->level_gfx;
    if (count > 0u && (gfx->anim_count == 0u || is_bg_child_name(gfx->children[0].name)))
        active[0] = true;

    for (size_t z = 0; z < gfx->zone_count; ++z) {
        const struct inq_lgfx_zone *zone = &gfx->zones[z];
        const int32_t *rect = zone->rect;
        if (!player_inside(world, rect, rect[2], rect[3]) &&
            !overlaps_view(world, rect, rect[2], rect[3], vw, vh))
            continue;
        for (size_t i = 0; i < zone->layer_id_count; ++i) {
            uint32_t lid = zone->layer_ids[i];
            if (lid >= 1u && (size_t)(lid - 1u) < count)
                active[lid - 1u] = true;
        }
    }
    if (gfx->zone_count == 0u) {
        for (size_t c = 1u; c < count; ++c) {
            const int32_t *rect = gfx->children[c].rect;
            active[c] = overlaps_view(world, rect, (int64_t)rect[0] + rect[2],
                                      (int64_t)rect[1] + rect[3], vw, vh);
        }
    }

    for (size_t c = 0; c < count; ++c) {
        const struct inq_lgfx_node *node = &gfx->children[c];
        size_t len = strlen(node->name);
        if (len < 3u || strcmp(node->name + len - 3u, " in") != 0)
            continue;
        size_t prefix = len - 3u;
        const int32_t *rect = node->rect;
        bool inside = player_inside(world, rect, (int64_t)rect[0] + rect[2],
                                    (int64_t)rect[1] + rect[3]);
        for (size_t other = 0; other < count; ++other) {
            const char *name = gfx->children[other].name;
            if (strncmp(node->name, name, prefix) != 0 ||
                strcmp(name + prefix, " ex") != 0)
                continue;
            if (!active[c] && !active[other])
                continue;
            active[c] = inside;
            active[other] = !inside;
        }
    }

    const uint8_t active_dev = inq_world_muc_level_device(world, world->level_name);
    const uint8_t active_group = muc_device_group(active_dev);
    for (size_t c = 0; c < count; ++c) {
        uint8_t grp = 0u, dev = 0u;
        if (!classify_muc_lgfx_node(gfx->children[c].name, &grp, &dev))
            continue;
        if (dev == 0u)
            active[c] = active[c] && (grp != active_group);
        else
            active[c] = active[c] && (dev == active_dev);
    }
}

static const struct inq_world_object *find_object_for_widget(const struct inq_world *world,
                                                             const char *node_name,
                                                             const char *widget_name)
{
    for (size_t i = 0; i < world->object_count; ++i) {
        const struct inq_world_object *obj = &world->objects[i];
        if (obj->kind != INQ_OBJ_DOOR && obj->kind != INQ_OBJ_CONTAINER &&
            !(obj->kind == INQ_OBJ_SCRIPT && obj->is_switch))
            continue;
        if (str_eq_ci(obj->name, widget_name))
            return obj;

        const char *slash = strchr(obj->name, '\\');
        if (slash && str_eq_ci(slash + 1, widget_name)) {
            size_t len = (size_t)(slash - obj->name);
            if (prefix_eq_ci(node_name, obj->name, len) &&
                (node_name[len] == ' ' || node_name[len] == '\0'))
                return obj;
        }
    }
    return NULL;
}

static void object_anim_state(const struct inq_world *world, const char *node_name,
                              const struct inq_lgfx_widget *widgets, size_t widget_count,
                              size_t anim_idx, bool *out_hide, bool *out_use_last_frame)
{
    *out_hide = false;
    *out_use_last_frame = false;
    for (size_t i = 0; i < widget_count; ++i) {
        const struct inq_lgfx_widget *widget = &widgets[i];
        const struct inq_world_object *obj = find_object_for_widget(world, node_name, widget->name);
        if (!obj || !widget->anim_indices || widget->anim_index_count == 0u)
            continue;

        const uint32_t *indices = widget->anim_indices;
        if (obj->kind == INQ_OBJ_DOOR || (obj->kind == INQ_OBJ_SCRIPT && obj->is_switch)) {
            if (widget->anim_index_count == 5u) {
                size_t closed = indices[0];
                size_t open = indices[1];
                *out_hide = open != closed && anim_idx == (obj->opened ? closed : open);
            } else if (widget->anim_index_count == 10u) {
                bool closed = anim_idx == indices[0] || anim_idx == indices[1];
                bool open = anim_idx == indices[2] || anim_idx == indices[4];
                *out_hide = obj->opened ? closed && !open : open && !closed;
            } else if (obj->opened && anim_idx == indices[0]) {
                *out_use_last_frame = true;
            }
        } else if (obj->kind == INQ_OBJ_CONTAINER && obj->looted && anim_idx == indices[0]) {
            *out_use_last_frame = true;
        }
        if (*out_hide || *out_use_last_frame)
            break;
    }
}

static void push_level_anim_entry(struct inq_scene *scene, struct inq_world *world,
                                  const char *node_name, const struct inq_lgfx_widget *widgets,
                                  size_t widget_count, size_t anim_idx, const struct inq_ani *ani,
                                  uint8_t layer, int32_t y_sort, int64_t off_x, int64_t off_y,
                                  uint32_t vw, uint32_t vh)
{
    bool hide, use_last_frame;
    object_anim_state(world, node_name, widgets, widget_count, anim_idx, &hide, &use_last_frame);
    if (hide)
        return;
    if (use_last_frame && ani->frame_count > 1u) {
        size_t fx_idx = select_fx_keyframe(ani, world->tick);
        push_ani_frame(scene, world, layer, y_sort, ani, ani->frame_count - 1u, fx_idx,
                       off_x, off_y, vw, vh);
    } else {
        push_ani(scene, world, layer, y_sort, ani, off_x, off_y, vw, vh);
    }
}

static void push_level_anims(struct inq_scene *scene, struct inq_world *world,
                             const char *node_name, const struct inq_lgfx_widget *widgets,
                             size_t widget_count,
                             const struct inq_ani *anims, size_t anim_count, size_t vis_count,
                             uint8_t muc_filter, size_t muc_primary_idx,
                             int64_t bg_base, int64_t off_x, int64_t off_y,
                             uint32_t vw, uint32_t vh)
{
    size_t vis_end = vis_count <= anim_count ? vis_count : anim_count;
    for (size_t i = 0; i < vis_end; ++i) {
        if (muc_filter == 1u && anims[i].frame_count > 1u)
            continue;
        if (muc_filter == 2u && anims[i].frame_count > 1u && i != muc_primary_idx)
            continue;
        push_level_anim_entry(scene, world, node_name, widgets, widget_count, i, &anims[i],
                              0u, clamp_i32(bg_base + (int64_t)i), off_x, off_y, vw, vh);
    }
    for (size_t i = vis_end; i < anim_count; ++i) {
        if (muc_filter == 1u && anims[i].frame_count > 1u)
            continue;
        if (muc_filter == 2u && anims[i].frame_count > 1u && i != muc_primary_idx)
            continue;
        const struct inq_ani *ani = &anims[i];
        push_level_anim_entry(scene, world, node_name, widgets, widget_count, i, ani,
                              1u, clamp_i32((int64_t)ani->box[1] + ani->box[3]),
                              off_x, off_y, vw, vh);
    }
}

static void push_level(struct inq_scene *scene, struct inq_world *world,
                       uint32_t vw, uint32_t vh)
{
    int64_t off_x = -(int64_t)world->cam_x;
    int64_t off_y = -(int64_t)world->cam_y;
    const struct inq_lgfx *gfx = &world->level_gfx;
    if (gfx->anim_count > 0u) {
        uint32_t root_vis = (uint32_t)gfx->root_layout[17] |
                            ((uint32_t)gfx->root_layout[18] << 8) |
                            ((uint32_t)gfx->root_layout[19] << 16) |
                            ((uint32_t)gfx->root_layout[20] << 24);
        push_level_anims(scene, world, gfx->root_name, gfx->widgets, gfx->widget_count,
                         gfx->anims, gfx->anim_count, (size_t)root_vis,
                         0u, SIZE_MAX, 0, off_x, off_y, vw, vh);
    }
    size_t count = gfx->child_count;
    if (count == 0u)
        return;
    bool stack_active[256] = { false };
    bool *heap_active = count > 256u ? calloc(count, sizeof *heap_active) : NULL;
    if (count > 256u && !heap_active)
        return;
    bool *active = heap_active ? heap_active : stack_active;
    select_level_children(world, count, vw, vh, active);
    for (size_t c = 0; c < count; ++c) {
        if (!active[c])
            continue;
        const struct inq_lgfx_node *node = &gfx->children[c];
        uint8_t muc_grp = 0u, muc_dev = 0u;
        uint8_t muc_filter = 0u;
        size_t muc_primary_idx = SIZE_MAX;
        if (classify_muc_lgfx_node(node->name, &muc_grp, &muc_dev) && muc_dev != 0u) {
            if (node->widget_count > 0u && node->widgets[0].primary_anim_idx >= 0 &&
                (size_t)node->widgets[0].primary_anim_idx < node->anim_count)
                muc_primary_idx = (size_t)node->widgets[0].primary_anim_idx;
            bool playing = world->muc_anim_ticks > 0u &&
                           world->muc_anim_device == muc_dev &&
                           muc_primary_idx != SIZE_MAX;
            muc_filter = playing ? 2u : 1u;
        }
        push_level_anims(scene, world, node->name, node->widgets, node->widget_count,
                         node->anims, node->anim_count, node->visible_anim_count,
                         muc_filter, muc_primary_idx,
                         (int64_t)c * 10000, off_x, off_y, vw, vh);
    }
    free(heap_active);
}

static bool slot_has_frames(const struct inq_chr_slot *slot)
{
    return slot->present && ((slot->ani.frames && slot->ani.frame_count > 0u) ||
                             (slot->paths && slot->path_count > 0u));
}

static size_t npc_slot_length(const struct inq_chr_slot *slot)
{
    if (!slot || !slot_has_frames(slot))
        return 0u;
    return slot->ani.frames && slot->ani.frame_count > 0u
        ? slot->ani.frame_count : slot->path_count;
}

static const char *npc_slot_frame(const struct inq_chr_slot *slot, size_t fidx, bool *flip_x)
{
    *flip_x = false;
    if (slot->ani.frames && fidx < slot->ani.frame_count) {
        const struct inq_ani_frame *frame = &slot->ani.frames[fidx];
        if (frame->path[0]) {
            /* A mirrored quad reverses the X coordinates of both UV rows. */
            *flip_x = frame->has_quad && frame->quad[0] > frame->quad[2] &&
                      frame->quad[4] > frame->quad[6];
            return frame->path;
        }
    }
    if (slot->paths && slot->path_count > 0u) {
        const char *path = slot->paths[fidx % slot->path_count];
        if (path && path[0])
            return path;
    }
    return NULL;
}

static const char *npc_frame_path(const struct inq_chr *chr, uint8_t dir, bool moving,
                                  uint64_t tick, bool *flip_x)
{
    size_t d = (size_t)(dir & 7u);
    const struct inq_chr_slot *idle = d < chr->slot_count ? &chr->slots[d] : NULL;
    if (moving) {
        const struct inq_chr_slot *s8 = 8u + d < chr->slot_count ? &chr->slots[8u + d] : NULL;
        const struct inq_chr_slot *s16 = 16u + d < chr->slot_count ? &chr->slots[16u + d] : NULL;
        size_t s8_len = npc_slot_length(s8);
        size_t s16_len = npc_slot_length(s16);
        if (s8_len + s16_len > 0u) {
            size_t fidx = (size_t)((tick / 4u) % (s8_len + s16_len));
            const char *path = fidx < s8_len ? npc_slot_frame(s8, fidx, flip_x)
                : npc_slot_frame(s16, fidx - s8_len, flip_x);
            if (path)
                return path;
        }
    } else {
        for (size_t s = d; s < chr->slot_count; s += 8u) {
            const struct inq_chr_slot *slot = &chr->slots[s];
            size_t len = npc_slot_length(slot);
            for (size_t f = 0; f < len; ++f) {
                bool loiter_flip = false;
                const char *path = npc_slot_frame(slot, f, &loiter_flip);
                if (path && strstr(path, "loiter")) {
                    bool cur_flip = false;
                    const char *cur = npc_slot_frame(slot, (size_t)((tick / 8u) % len),
                                                     &cur_flip);
                    if (cur != NULL) {
                        *flip_x = cur_flip;
                        return cur;
                    }
                    *flip_x = loiter_flip;
                    return path;
                }
            }
        }
    }

    size_t len = npc_slot_length(idle);
    if (len > 0u) {
        const char *path = npc_slot_frame(idle, moving ? (size_t)((tick / 4u) % len) : 0u,
                                          flip_x);
        if (path)
            return path;
    }
    for (size_t s = 0; s < chr->slot_count; ++s) {
        if (slot_has_frames(&chr->slots[s])) {
            const char *path = npc_slot_frame(&chr->slots[s], 0u, flip_x);
            if (path)
                return path;
        }
    }
    return NULL;
}

static const char *npc_combat_frame_path(const struct inq_chr *chr,
                                         const struct inq_world_npc *npc,
                                         uint64_t tick, bool *flip_x)
{
    if (npc->dead || npc->combat_state == INQ_NPC_DEAD) {
        for (size_t d = 0; d < 8u; ++d) {
            size_t slot_idx = 32u + ((npc->dir + d) & 7u);
            if (slot_idx >= chr->slot_count)
                continue;
            const struct inq_chr_slot *slot = &chr->slots[slot_idx];
            size_t len = npc_slot_length(slot);
            if (len > 0u) {
                const char *path = npc_slot_frame(slot, len - 1u, flip_x);
                if (path)
                    return path;
            }
        }
        return NULL;
    }

    if (npc->combat_state != INQ_NPC_ATTACK &&
        npc->combat_state != INQ_NPC_HIT)
        return npc_frame_path(chr, npc->dir, npc->moving, tick, flip_x);

    size_t base = npc->combat_state == INQ_NPC_HIT ? 24u : 16u;
    size_t slot_idx = base + (npc->dir & 7u);
    if (slot_idx < chr->slot_count) {
        const struct inq_chr_slot *slot = &chr->slots[slot_idx];
        size_t len = npc_slot_length(slot);
        if (len > 0u) {
            size_t frame = (size_t)((tick / 3u) % len);
            const char *path = npc_slot_frame(slot, frame, flip_x);
            if (path)
                return path;
        }
    }
    return npc_frame_path(chr, npc->dir, npc->moving, tick, flip_x);
}

enum { SHADOW_DX = 38, SHADOW_DY = 44 };

static int64_t actor_shadow_dy(uint32_t h)
{
    /* Full-height characters (h >= 90, e.g. Paladin) keep SHADOW_DY=44;
     * shorter sprites scale proportionally so shadow_top < bottom whenever h >= 2. */
    int64_t max_dy = h > 1u ? (int64_t)h - 2 : 0;
    if (h < 90u) {
        int64_t scaled = ((int64_t)h * SHADOW_DY) / 90;
        return scaled < max_dy ? scaled : max_dy;
    }
    return SHADOW_DY < max_dy ? SHADOW_DY : max_dy;
}

static bool actor_visible(int64_t sx, int64_t sy, uint32_t w, uint32_t h,
                          uint32_t vw, uint32_t vh)
{
    if (w == 0u || h == 0u)
        return false;
    int64_t right = sx + (int64_t)w - 1;
    int64_t bottom = sy + (int64_t)h - 1;
    int64_t shadow_right = right + SHADOW_DX;
    int64_t shadow_top = sy + actor_shadow_dy(h);
    return !(shadow_right < 0 || sx >= (int64_t)vw ||
             bottom < 0 || sy >= (int64_t)vh ||
             sx < INT32_MIN || sy < INT32_MIN ||
             shadow_right > INT32_MAX || bottom > INT32_MAX ||
             shadow_top > INT32_MAX);
}

static void push_actor_tinted(struct inq_scene *scene, int32_t y_sort, struct inq_surface_view sv,
                              int64_t sx, int64_t sy, bool flip_x, uint32_t vw, uint32_t vh,
                              struct inq_rgba8 tint)
{
    if (!actor_visible(sx, sy, sv.w, sv.h, vw, vh))
        return;
    int64_t right = sx + sv.w - 1;
    int64_t bottom = sy + sv.h - 1;
    int64_t shadow_top = sy + actor_shadow_dy(sv.h);

    static const struct inq_rgba8 shadow[4] = {
        { 0u, 0u, 0u, 76u }, { 0u, 0u, 0u, 76u },
        { 0u, 0u, 0u, 76u }, { 0u, 0u, 0u, 76u }
    };
    struct inq_rect_i32 src = { 0, 0, sv.w, sv.h };
    if (sv.w > 1u && sv.h > 1u) {
        int32_t left_x = (int32_t)(flip_x ? right : sx);
        int32_t right_x = (int32_t)(flip_x ? sx : right);
        const int32_t quad[8] = {
            left_x + SHADOW_DX, (int32_t)shadow_top, right_x + SHADOW_DX, (int32_t)shadow_top,
            left_x, (int32_t)bottom, right_x, (int32_t)bottom
        };
        if (inq_scene_push_quad(scene, 0u, INT32_MAX, sv, quad, shadow))
            scene->cmds[scene->count - 1u].src = src;
    } else {
        inq_scene_push_sprite(scene, 0u, INT32_MAX, sv, src,
                              (struct inq_rect_i32){ (int32_t)sx, (int32_t)sy, sv.w, sv.h },
                              shadow[0], flip_x);
    }
    inq_scene_push_sprite(scene, 1u, y_sort, sv, src,
                          (struct inq_rect_i32){ (int32_t)sx, (int32_t)sy, sv.w, sv.h },
                          tint, flip_x);
}

static void push_actor(struct inq_scene *scene, int32_t y_sort, struct inq_surface_view sv,
                       int64_t sx, int64_t sy, bool flip_x, uint32_t vw, uint32_t vh)
{
    push_actor_tinted(scene, y_sort, sv, sx, sy, flip_x, vw, vh, white);
}

static bool probe_sprite_dims(struct inq_world *world, const char *path,
                              uint32_t *out_w, uint32_t *out_h)
{
    char norm[INQ_FMT_PATH_MAX];
    size_t len = 0u;
    uint64_t key = 0u;
    if (!world || !world->vfs || !inq_render_cache_key(path, false, norm, &len, &key))
        return false;

    struct inq_img_info info;
    if (inq_img_cache_peek_info(world->img_cache, key, &info)) {
        if (info.w == 0u || info.h == 0u ||
            info.w > INQ_RENDER_MAX_DIM || info.h > INQ_RENDER_MAX_DIM)
            return false;
        *out_w = info.w;
        *out_h = info.h;
        return true;
    }
    struct inq_world_dim_entry *entry = &world->dim_cache[key & (INQ_WORLD_DIM_CACHE_SIZE - 1u)];
    if (entry->w > 0u && entry->h > 0u && entry->key == key) {
        *out_w = entry->w;
        *out_h = entry->h;
        return true;
    }

    uint8_t *raw = NULL;
    size_t raw_len = 0u;
    if (inq_vfs_read_alloc(world->vfs, norm, &raw, &raw_len) != INQ_VFS_OK) {
        free(raw);
        return false;
    }
    bool bmp = (raw_len >= 2u && raw[0] == 'B' && raw[1] == 'M') ||
               (len >= 4u && strcmp(norm + len - 4u, ".bmp") == 0);
    enum inq_fmt_err err = bmp ? inq_bmp_probe(raw, raw_len, &info)
                               : inq_tga_probe(raw, raw_len, &info);
    free(raw);
    if (err != INQ_FMT_OK || info.w == 0u || info.h == 0u ||
        info.w > INQ_RENDER_MAX_DIM || info.h > INQ_RENDER_MAX_DIM)
        return false;
    *entry = (struct inq_world_dim_entry){ key, info.w, info.h };
    *out_w = info.w;
    *out_h = info.h;
    return true;
}

static void push_projectiles(struct inq_scene *scene, struct inq_world *world)
{
    for (size_t i = 0; i < INQ_WORLD_MAX_PROJS; ++i) {
        const struct inq_world_projectile *proj = &world->projs[i];
        if (!proj->active)
            continue;
        const struct inq_pro *pro = inq_world_load_pro(world, proj->proj_name, proj->dir);
        int64_t px = (int64_t)proj->x - world->cam_x;
        int64_t py = (int64_t)proj->y - world->cam_y;
        bool drew_sprite = false;
        if (pro && pro->phase_count > 0u) {
            size_t ph_idx = proj->impacted && pro->phase_count > 1u ? 1u : 0u;
            const struct inq_pro_phase *phase = &pro->phases[ph_idx];
            for (size_t e = 0; e < phase->entry_count; ++e) {
                const struct inq_ani *ani = &phase->entries[e].ani;
                if (ani->frame_count == 0u)
                    continue;
                size_t frame_idx = proj->impacted ?
                    (size_t)proj->anim_tick % ani->frame_count :
                    (size_t)(proj->anim_tick / 2u) % ani->frame_count;
                const struct inq_ani_frame *frame = &ani->frames[frame_idx];
                struct inq_surface_view sv;
                if (!load_sprite(world, frame->path, false, &sv) || sv.w == 0u || sv.h == 0u)
                    continue;
                struct inq_rect_i32 dst = {
                    clamp_i32(px - sv.w / 2u + frame->dx),
                    clamp_i32(py - sv.h / 2u + frame->dy), sv.w, sv.h
                };
                if (inq_scene_push_sprite(scene, 2u, 0, sv,
                        (struct inq_rect_i32){ 0, 0, sv.w, sv.h }, dst, white, false))
                    drew_sprite = true;
            }
        }
        if (!drew_sprite) {
            uint32_t size = proj->impacted ? 18u : 12u;
            (void)inq_scene_push_rect(scene, 2u, 0,
                (struct inq_rect_i32){ clamp_i32(px - size / 2u),
                                       clamp_i32(py - size / 2u), size, size },
                (struct inq_rgba8){ 255u, 190u, 60u, 235u });
        }
    }
}

static void push_actors(struct inq_scene *scene, struct inq_world *world,
                        uint32_t vw, uint32_t vh)
{
    for (size_t n = 0; n < world->npc_count; ++n) {
        const struct inq_world_npc *npc = &world->npcs[n];
        if (npc->chr_index < 0 || (size_t)npc->chr_index >= world->chr_count)
            continue;
        int64_t sx = (int64_t)npc->x - world->cam_x;
        int64_t sy = (int64_t)npc->y - world->cam_y;
        if (sx < -(int64_t)(INQ_RENDER_MAX_DIM / 2u) - SHADOW_DX ||
            sx >= (int64_t)vw + (int64_t)(INQ_RENDER_MAX_DIM / 2u) ||
            sy <= -8 || sy >= (int64_t)vh + (int64_t)INQ_RENDER_MAX_DIM)
            continue;
        bool flip_x = false;
        const char *path = npc_combat_frame_path(&world->chrs[npc->chr_index].chr, npc,
                                                 world->tick, &flip_x);
        uint32_t w = 0u, h = 0u;
        if (!path || !probe_sprite_dims(world, path, &w, &h) ||
            !actor_visible(sx - (int64_t)(w / 2u), sy - (int64_t)h + 8, w, h, vw, vh))
            continue;
        struct inq_surface_view sv;
        if (!load_sprite(world, path, false, &sv))
            continue;
        push_actor(scene, npc->y, sv, sx - (int64_t)(sv.w / 2u),
                   sy - (int64_t)sv.h + 8, flip_x, vw, vh);
        bool is_party = inq_world_is_party_member(world, n);
        if ((is_party || npc->hostile) && !npc->dead && npc->max_hp > 0) {
            struct inq_rgba8 color = npc->hostile
                ? (struct inq_rgba8){ 200u, 40u, 42u, 255u }
                : (npc->is_summon ? (struct inq_rgba8){ 70u, 170u, 235u, 255u }
                                  : (struct inq_rgba8){ 55u, 195u, 75u, 255u });
            int32_t hp = npc->hp > npc->max_hp ? npc->max_hp : npc->hp;
            int64_t y = sy - h + 2;
            (void)inq_scene_push_rect(scene, 2u, 0,
                (struct inq_rect_i32){ clamp_i32(sx - 18), clamp_i32(y), 36u, 4u },
                (struct inq_rgba8){ 35u, 18u, 20u, 255u });
            uint32_t fill_w = hp > 0 ? (uint32_t)((int64_t)hp * 34 / npc->max_hp) : 0u;
            if (fill_w > 0u)
                (void)inq_scene_push_rect(scene, 2u, 0,
                    (struct inq_rect_i32){ clamp_i32(sx - 17), clamp_i32(y + 1), fill_w, 2u },
                    color);
        }
    }

    for (size_t i = 0; i < world->ground_item_count; ++i) {
        const struct inq_world_item *item = &world->ground_items[i];
        if (item->collected || item->kind != 0u)
            continue;
        int64_t x = (int64_t)item->x - world->cam_x;
        int64_t y = (int64_t)item->y - world->cam_y;
        if (x < -16 || y < -16 || x > (int64_t)vw + 16 || y > (int64_t)vh + 16)
            continue;
        (void)inq_scene_push_rect(scene, 1u, item->y,
                                  (struct inq_rect_i32){ clamp_i32(x - 3), clamp_i32(y - 3), 6u, 6u },
                                  (struct inq_rgba8){ 80u, 55u, 20u, 220u });
        (void)inq_scene_push_rect(scene, 1u, item->y,
                                  (struct inq_rect_i32){ clamp_i32(x - 2), clamp_i32(y - 2), 4u, 4u },
                                  (struct inq_rgba8){ 235u, 195u, 70u, 245u });
    }

    for (size_t i = 0; i < world->object_count; ++i) {
        const struct inq_world_object *obj = &world->objects[i];
        if (obj->kind != INQ_OBJ_PORTAL || obj->x < 0)
            continue;
        int64_t x = (int64_t)obj->x - world->cam_x;
        int64_t y = (int64_t)obj->y - world->cam_y;
        if (x < 0 || y < 0 || x >= (int64_t)vw || y >= (int64_t)vh)
            continue;
        (void)inq_scene_push_rect(scene, 0u, obj->y,
                                  (struct inq_rect_i32){ clamp_i32(x - 5), clamp_i32(y - 2), 10u, 4u },
                                  (struct inq_rgba8){ 180u, 120u, 40u, 180u });
    }

    if (inq_world_ensure_player_sprite(world) && world->player_rgba &&
        world->player_w > 0u && world->player_h > 0u) {
        struct inq_surface_view sv = {
            world->player_rgba, world->player_w, world->player_h, world->player_w * 4u
        };
        int64_t sx = (int64_t)world->player_x - world->cam_x + world->player_off_x;
        int64_t sy = (int64_t)world->player_y - world->cam_y + world->player_off_y;
        push_actor_tinted(scene, world->player_y, sv, sx, sy, false, vw, vh,
                          world->stealth_active ? (struct inq_rgba8){ 145u, 165u, 200u, 140u } : white);
    }
    push_projectiles(scene, world);
}

static bool is_background(const char *name)
{
    return strstr(name, "bg") || strstr(name, "_0") ||
           strstr(name, "text-area") || strstr(name, "shaft");
}

static bool is_bottompart_anim(const struct inq_lgfx_node *node, size_t idx)
{
    for (size_t i = 0; i < node->widget_count; ++i) {
        const struct inq_lgfx_widget *widget = &node->widgets[i];
        if (strncmp(widget->name, "bottompart_", 11u) != 0)
            continue;
        for (size_t a = 0; a < widget->anim_index_count; ++a) {
            if (widget->anim_indices[a] == idx)
                return true;
        }
    }
    return false;
}

static int32_t hud_sort(const struct inq_lgfx_node *node, size_t idx)
{
    const struct inq_ani *ani = &node->anims[idx];
    const char *path = ani->frame_count > 0u ? ani->frames[0].path : "";
    bool bg = is_background(path);
    for (size_t i = 0; !bg && i < node->widget_count; ++i) {
        const struct inq_lgfx_widget *widget = &node->widgets[i];
        if (!is_background(widget->name))
            continue;
        for (size_t a = 0; a < widget->anim_index_count; ++a) {
            if (widget->anim_indices[a] == idx) {
                bg = true;
                break;
            }
        }
    }
    bool bottompart = is_bottompart_anim(node, idx);
    return bottompart ? (bg ? 8 : 12) : (bg ? 18 : 22);
}

static void push_bar(struct inq_scene *scene, struct inq_world *world,
                     const struct inq_ani *ani, struct inq_world_hud_offset off,
                     int32_t value, int32_t max_value)
{
    if (!ani->enabled || ani->frame_count == 0u || value <= 0 || max_value <= 0 ||
        ani->box[2] <= 0 || ani->box[3] <= 0)
        return;
    if (value > max_value)
        value = max_value;

    uint32_t bh = (uint32_t)ani->box[3];
    uint32_t fill_h = (uint32_t)((uint64_t)bh * (uint32_t)value / (uint32_t)max_value);
    if (fill_h == 0u)
        return;
    struct inq_surface_view sv;
    if (!load_sprite(world, ani->frames[0].path, false, &sv))
        return;
    uint32_t src_h = (uint32_t)((uint64_t)sv.h * fill_h / bh);
    if (src_h == 0u)
        src_h = 1u;
    struct inq_rect_i32 src = { 0, (int32_t)(sv.h - src_h), sv.w, src_h };
    int64_t x = (int64_t)ani->box[0] + off.x;
    int64_t y = (int64_t)ani->box[1] + off.y + (bh - fill_h);
    if (x < INT32_MIN || x > INT32_MAX || y < INT32_MIN || y > INT32_MAX)
        return;
    struct inq_rect_i32 dst = { (int32_t)x, (int32_t)y,
                                (uint32_t)ani->box[2], fill_h };
    inq_scene_push_sprite(scene, 2u, 20, sv, src, dst, white, false);
}

static void push_log(struct inq_scene *scene, struct inq_world *world,
                     const struct inq_ani *box, struct inq_world_hud_offset off)
{
    size_t scroll = world->log_scroll > 0 ? (size_t)world->log_scroll : 0u;
    const struct inq_bfi_font *font = world->has_font_small ? &world->font_small : &world->font_main;
    const char *atlas_path = world->has_font_small
        ? "local/fnt/nosferatus.bmp" : "local/fnt/nosferatu.bmp";
    struct inq_surface_view atlas;
    if ((!world->has_font_small && !world->has_font_main) || scroll >= world->log_count ||
        !load_sprite(world, atlas_path, true, &atlas))
        return;

    size_t end = world->log_count - scroll;
    int64_t x = (int64_t)box->box[0] + off.x + 1;
    int32_t y = clamp_i32((int64_t)box->box[1] + off.y + 14);
    int32_t box_bottom = clamp_i32((int64_t)box->box[1] + off.y + box->box[3] - 4);
    if (x < INT32_MIN || x > INT32_MAX)
        return;
    int32_t max_w = box->box[2] > 12 ? box->box[2] - 12 : 1;
    int64_t avail_h = (int64_t)box_bottom - y;
    if (avail_h <= 0)
        return;

    size_t start = end - 1u;
    int64_t used = inq_render_measure_bfi_height(font, max_w, world->log_lines[start]);
    while (start > 0u) {
        int32_t h = inq_render_measure_bfi_height(font, max_w, world->log_lines[start - 1u]);
        if (used + h > avail_h)
            break;
        used += h;
        --start;
    }

    for (size_t i = start; i < end; ++i) {
        int32_t next_y = inq_render_draw_bfi_text_clipped(
            scene, 2u, 10, font, atlas, (int32_t)x, y, max_w, box_bottom,
            world->log_lines[i], (struct inq_rgba8){ 255u, 235u, 162u, 255u });
        if (next_y <= y || next_y >= box_bottom)
            break;
        y = next_y;
    }
}

static size_t find_widget_anim_idx(const struct inq_lgfx_node *node,
                                  const char *widget_name)
{
    if (node && node->anims && node->widgets) {
        for (size_t i = 0; i < node->widget_count; ++i) {
            const struct inq_lgfx_widget *widget = &node->widgets[i];
            int32_t idx = widget->anim_index_count > 0u && widget->anim_indices
                ? (int32_t)widget->anim_indices[0] : widget->primary_anim_idx;
            if (strcmp(widget->name, widget_name) == 0 &&
                idx >= 0 && (size_t)idx < node->anim_count)
                return (size_t)idx;
        }
    }
    return SIZE_MAX;
}

static void push_hud(struct inq_scene *scene, struct inq_world *world,
                     const struct inq_lgfx_node *node, uint32_t vw, uint32_t vh)
{
    struct inq_world_hud_offset offsets[INQ_WORLD_MAX_HUD_OFFSETS];
    inq_world_compute_hud_offsets(node, vw, vh, offsets);

    char portrait_path[INQ_VFS_PATH_MAX];
    inq_player_class_portrait_path(world->player_class, world->portrait_index, false,
                                  portrait_path, sizeof portrait_path);
    struct inq_surface_view portrait;
    if (world->has_portrait && load_sprite(world, portrait_path, false, &portrait))
        push_full_sprite(scene, 2u, 18, portrait,
                         (struct inq_rect_i32){ 1, 7, portrait.w, portrait.h });

    size_t hp_idx = find_widget_anim_idx(node, "health_vpb");
    size_t sta_idx = find_widget_anim_idx(node, "stamina_vpb");
    size_t mana_idx = find_widget_anim_idx(node, "mana_vpb");
    size_t log_idx = find_widget_anim_idx(node, "consoleinfobox_ca_sb");
    for (size_t a = 0; a < node->anim_count; ++a) {
        const struct inq_ani *ani = &node->anims[a];
        struct inq_world_hud_offset off = a < INQ_WORLD_MAX_HUD_OFFSETS
            ? offsets[a] : (struct inq_world_hud_offset){ 0, 0 };
        if (a == hp_idx)
            push_bar(scene, world, ani, off, world->hp, world->max_hp);
        else if (a == sta_idx)
            push_bar(scene, world, ani, off, world->stamina, world->max_stamina);
        else if (a == mana_idx)
            push_bar(scene, world, ani, off, world->mana, world->max_mana);
        else
            push_ui_ani(scene, world, 2u, hud_sort(node, a), ani, off.x, off.y, vw, vh);
    }
    if (log_idx < node->anim_count)
        push_log(scene, world, &node->anims[log_idx], log_idx < INQ_WORLD_MAX_HUD_OFFSETS
                 ? offsets[log_idx] : (struct inq_world_hud_offset){ 0, 0 });
}

static struct inq_rect_i32 scale_ui_rect_from(const int32_t box[4], int32_t ref_w,
                                             int32_t ref_h, uint32_t vw, uint32_t vh)
{
    if (ref_w <= 0)
        ref_w = 1024;
    if (ref_h <= 0)
        ref_h = 768;
    int64_t w = (box[2] * (int64_t)vw + ref_w / 2) / ref_w;
    int64_t h = (box[3] * (int64_t)vh + ref_h / 2) / ref_h;
    return (struct inq_rect_i32){
        clamp_i32(box[0] * (int64_t)vw / ref_w),
        clamp_i32(box[1] * (int64_t)vh / ref_h),
        box[2] > 0 ? (w > 0 ? (uint32_t)w : 1u) : 0u,
        box[3] > 0 ? (h > 0 ? (uint32_t)h : 1u) : 0u
    };
}

static struct inq_rect_i32 scale_ui_rect(const int32_t box[4], uint32_t vw, uint32_t vh)
{
    return scale_ui_rect_from(box, 1024, 768, vw, vh);
}

static struct inq_rect_i32 panel_ui_rect(const int32_t box[4], uint32_t vw, uint32_t vh)
{
    if (vw >= 800u && vh >= 600u)
        return (struct inq_rect_i32){
            clamp_i32((int64_t)box[0] + ((int64_t)vw - 1024) / 2),
            clamp_i32((int64_t)box[1] + ((int64_t)vh - 768) / 2),
            box[2] > 0 ? (uint32_t)box[2] : 0u,
            box[3] > 0 ? (uint32_t)box[3] : 0u
        };
    return scale_ui_rect(box, vw, vh);
}

static void unescape_text_newlines(const char *src, char *dst, size_t cap)
{
    if (cap == 0u)
        return;
    while (*src && cap > 1u) {
        char ch = *src++;
        if (ch == '\r')
            continue;
        if (ch == '\\' && *src == 'n') {
            ch = '\n';
            ++src;
        }
        *dst++ = ch;
        --cap;
    }
    *dst = '\0';
}

static const char *act_roman_label(uint8_t act)
{
    switch (act) {
    case 2u: return "Act II";
    case 3u: return "Act III";
    default: return "Act I";
    }
}

static size_t find_ani_frame_ci(const struct inq_ani *ani, const char *part)
{
    size_t len = strlen(part);
    for (size_t i = 0u; i < ani->frame_count; ++i) {
        for (const char *p = ani->frames[i].path; *p; ++p) {
            if (prefix_eq_ci(p, part, len))
                return i;
        }
    }
    return SIZE_MAX;
}

static bool push_ui_ani_frame(struct inq_scene *scene, struct inq_world *world,
                              const struct inq_ani *ani, size_t frame, uint8_t layer,
                              int32_t y_sort, struct inq_rect_i32 dst)
{
    if (!ani->enabled || frame >= ani->frame_count || dst.w == 0u || dst.h == 0u)
        return false;

    struct inq_surface_view sv;
    if (!load_sprite(world, ani->frames[frame].path, false, &sv))
        return false;
    if (inq_scene_push_sprite(scene, layer, y_sort, sv,
                              (struct inq_rect_i32){ 0, 0, sv.w, sv.h }, dst, white, false))
        inq_scene_set_last_blend(scene, map_ani_blend(ani->blend_mode));
    return true;
}

static bool push_scaled_ui_ani(struct inq_scene *scene, struct inq_world *world,
                               const struct inq_ani *ani, uint8_t layer, int32_t y_sort,
                               struct inq_rect_i32 dst)
{
    size_t frame = find_ani_frame_ci(ani, "normal");
    return push_ui_ani_frame(scene, world, ani, frame == SIZE_MAX ? 0u : frame, layer, y_sort, dst);
}

static void push_scaled_lgfx_node(struct inq_scene *scene, struct inq_world *world,
                                  const struct inq_lgfx_node *node, uint8_t layer,
                                  int32_t y_sort, uint32_t vw, uint32_t vh,
                                  size_t skip_anim_idx)
{
    if (!node)
        return;
    for (size_t a = 0; a < node->anim_count; ++a) {
        if (a != skip_anim_idx) {
            const struct inq_ani *ani = &node->anims[a];
            push_scaled_ui_ani(scene, world, ani, layer, y_sort, scale_ui_rect(ani->box, vw, vh));
        }
    }
}

static void push_panel_lgfx_node(struct inq_scene *scene, struct inq_world *world,
                                 const struct inq_lgfx_node *node, uint8_t layer,
                                 int32_t y_sort, uint32_t vw, uint32_t vh, size_t skip_anim_idx)
{
    if (!node)
        return;
    for (size_t i = 0u; i < node->anim_count; ++i) {
        if (i != skip_anim_idx) {
            const struct inq_ani *ani = &node->anims[i];
            push_scaled_ui_ani(scene, world, ani, layer, y_sort, panel_ui_rect(ani->box, vw, vh));
        }
    }
}

static const struct inq_lgfx_node *find_panel_node(const struct inq_world *world,
                                                   const char *name)
{
    if (!world || !world->has_ui_gfx)
        return NULL;
    return inq_world_find_ui_child(world->ui_gfx.children, world->ui_gfx.child_count, name);
}

static const struct inq_ani *find_widget_anim(const struct inq_lgfx_node *node,
                                              const char *widget_name)
{
    size_t idx = find_widget_anim_idx(node, widget_name);
    return node && idx < node->anim_count ? &node->anims[idx] : NULL;
}

static bool ui_node_has_widget(const struct inq_lgfx_node *node, const char *name)
{
    return find_widget_anim(node, name) != NULL;
}

static const struct inq_lgfx_node *find_stats_node(const struct inq_world *world)
{
    const struct inq_lgfx_node *unislots = find_panel_node(world, "unislots_uic");
    const struct inq_lgfx_node *node = unislots
        ? inq_world_find_ui_child(unislots->children, unislots->child_count, "stats_uic") : NULL;
    return node ? node : find_panel_node(world, "stats_uic");
}

/* Widget order follows the stat indices in inq_world_spend_stat. */
static const char *const stat_up_widgets[5] = {
    "stats-up-strength_btr", "stats-up-dex_btr", "stats-up-const_btr",
    "stats-up-int_btr", "stats-up-speed_btr"
};

static bool has_stats_layout(const struct inq_lgfx_node *stats_node)
{
    if (stats_node == NULL)
        return false;
    for (size_t i = 0; i < sizeof stat_up_widgets / sizeof stat_up_widgets[0]; ++i) {
        if (!ui_node_has_widget(stats_node, stat_up_widgets[i]))
            return false;
    }
    return true;
}

static struct inq_rect_i32 ui_widget_rect(const struct inq_lgfx_node *node,
                                         const char *widget_name, const int32_t fallback[4],
                                         uint32_t vw, uint32_t vh)
{
    const struct inq_ani *anim = find_widget_anim(node, widget_name);
    return scale_ui_rect(anim ? anim->box : fallback, vw, vh);
}

static struct inq_rect_i32 panel_widget_rect(const struct inq_lgfx_node *node,
                                            const char *widget_name, const int32_t fallback[4],
                                            uint32_t vw, uint32_t vh)
{
    const struct inq_ani *anim = find_widget_anim(node, widget_name);
    return panel_ui_rect(anim ? anim->box : fallback, vw, vh);
}

static void push_stats_lgfx_node(struct inq_scene *scene, struct inq_world *world,
                                 const struct inq_lgfx_node *node, uint32_t vw, uint32_t vh)
{
    static const char *const down_widgets[] = {
        "stats-down-strength_btr", "stats-down-dex_btr", "stats-down-const_btr",
        "stats-down-int_btr", "stats-down-speed_btr"
    };
    static const char *const scroll_widgets[] = {
        "skillstable_btnup_sb", "skillstable_btndn_sb",
        "skillstable_shaft_sb", "skillstable_rider_sb"
    };
    static const char *const scroll_sprites[] = {
        "stats-float-box-ram-up", "stats-float-box-ram-down",
        "stats-float-box-ram-left", "stats-float-box-ram-right",
        "stats-float-box-butt-up", "stats-float-box-butt-down"
    };
    const char *shaft_widget = "stats-goodevil-shaft_lct";
    size_t shaft_idx = find_widget_anim_idx(node, shaft_widget);
    size_t rider_idx = find_widget_anim_idx(node, "stats-goodevil-rider_lct");
    for (size_t i = 0u; i < node->anim_count; ++i) {
        const struct inq_ani *ani = &node->anims[i];
        if (ani->frame_count == 0u)
            continue;
        struct inq_rect_i32 dst = panel_ui_rect(ani->box, vw, vh);
        const char *state = "normal";
        int32_t y_sort = 5;
        for (size_t k = 0u; k < sizeof stat_up_widgets / sizeof stat_up_widgets[0]; ++k) {
            if (i == find_widget_anim_idx(node, stat_up_widgets[k])) {
                state = world->stat_points > 0 ? "-normal." : "-unuse.";
                y_sort = 6;
            } else if (i == find_widget_anim_idx(node, down_widgets[k])) {
                state = "-unuse.";
                y_sort = 6;
            }
        }
        if (i == shaft_idx)
            y_sort = 6;
        if (i == rider_idx) {
            struct inq_rect_i32 shaft = panel_widget_rect(node, shaft_widget,
                                                         (const int32_t[4]){ 0 }, vw, vh);
            int32_t align = inq_world_player_alignment(world);
            if (align < 0)
                align = 0;
            if (align > 100)
                align = 100;
            if (shaft_idx != SIZE_MAX)
                dst.x = clamp_i32(shaft.x + (100 - align) * ((int64_t)shaft.w - dst.w) / 100);
            y_sort = 7;
        }
        for (size_t k = 0u; k < sizeof scroll_widgets / sizeof scroll_widgets[0]; ++k) {
            if (i == find_widget_anim_idx(node, scroll_widgets[k]))
                y_sort = k == 3u ? 23 : 22;
        }
        const char *base = ani->frames[0].path;
        for (const char *p = base; *p; ++p) {
            if (*p == '/' || *p == '\\')
                base = p + 1;
        }
        for (size_t k = 0u; k < sizeof scroll_sprites / sizeof scroll_sprites[0]; ++k) {
            if (prefix_eq_ci(base, scroll_sprites[k], strlen(scroll_sprites[k])))
                y_sort = 22;
        }
        if (prefix_eq_ci(base, "dialogbox-slider", strlen("dialogbox-slider")))
            y_sort = 23;
        size_t frame = find_ani_frame_ci(ani, state);
        push_ui_ani_frame(scene, world, ani, frame == SIZE_MAX ? 0u : frame, 3u, y_sort, dst);
    }
}

static const char *const panel_tab_widgets[] = {
    "inv_btn", "journal_btn", "automap_btr", "stats_btn", "ssbook_btn"
};

static struct inq_rect_i32 panel_tab_rect(const struct inq_lgfx_node *node, int32_t tab,
                                         uint32_t vw, uint32_t vh)
{
    return panel_widget_rect(node, panel_tab_widgets[tab - 1], (const int32_t[4]){ 0 }, vw, vh);
}

enum { JOURNAL_BTN_COUNT = 5 };

static const char *journal_btn_name(size_t idx)
{
    static const char *const names[JOURNAL_BTN_COUNT] = {
        "questbook_btn", "notebook_btn", "provebook_btn", "prevpage_btr", "nextpage_btr"
    };
    return names[idx];
}

static struct inq_rect_i32 journal_btn_rect(const struct inq_lgfx_node *node, size_t idx,
                                           uint32_t vw, uint32_t vh)
{
    static const int32_t fallback[JOURNAL_BTN_COUNT][4] = {
        { 212, 126, 41, 21 }, { 253, 126, 46, 21 }, { 299, 126, 55, 21 },
        { 457, 554, 30, 24 }, { 531, 555, 29, 24 }
    };
    return panel_widget_rect(node, journal_btn_name(idx), fallback[idx], vw, vh);
}

static bool ui_rect_contains(struct inq_rect_i32 rect, int32_t x, int32_t y)
{
    return x >= rect.x && (int64_t)x < (int64_t)rect.x + rect.w &&
           y >= rect.y && (int64_t)y < (int64_t)rect.y + rect.h;
}

int32_t inq_world_panel_tab_at(const struct inq_world *world,
                               uint32_t vw, uint32_t vh, int32_t x, int32_t y)
{
    if (!world)
        return 0;
    vw = vw ? vw : INQ_RENDER_DEFAULT_W;
    vh = vh ? vh : INQ_RENDER_DEFAULT_H;
    const struct inq_lgfx_node *tabs = find_panel_node(world, "framebtns_uic");
    for (int32_t tab = 1; tab <= 5; ++tab) {
        struct inq_rect_i32 rect = panel_tab_rect(tabs, tab, vw, vh);
        if (ui_rect_contains(rect, x, y))
            return tab;
    }
    return 0;
}

int32_t inq_world_journal_btn_at(const struct inq_world *world,
                                uint32_t vw, uint32_t vh, int32_t x, int32_t y)
{
    if (!world)
        return -1;
    const struct inq_lgfx_node *unislots = find_panel_node(world, "unislots_uic");
    const struct inq_lgfx_node *node = unislots
        ? inq_world_find_ui_child(unislots->children, unislots->child_count, "journal_uic") : NULL;
    if (!node)
        node = find_panel_node(world, "journal_uic");

    vw = vw ? vw : INQ_RENDER_DEFAULT_W;
    vh = vh ? vh : INQ_RENDER_DEFAULT_H;
    for (size_t i = 0; i < JOURNAL_BTN_COUNT; ++i) {
        struct inq_rect_i32 rect = journal_btn_rect(node, i, vw, vh);
        if (ui_rect_contains(rect, x, y))
            return (int32_t)i;
    }
    return -1;
}

static struct inq_rect_i32 dialogue_area_rect(const struct inq_world *world,
                                             uint32_t vw, uint32_t vh)
{
    const struct inq_lgfx_node *node = find_panel_node(world, "dialogbox_uic");
    return ui_widget_rect(node, "dialogbox_ca_sb", (const int32_t[4]){ 258, 114, 510, 418 },
                          vw, vh);
}

enum { DIALOGUE_PAGE_CHOICE_MAX = 16 };

static char *prefix_dialogue_text(const char *prefix, const char *text)
{
    size_t prefix_len = strlen(prefix);
    size_t text_size = strlen(text) + 1u;
    if (text_size > SIZE_MAX - prefix_len)
        return NULL;
    char *label = malloc(prefix_len + text_size);
    if (label) {
        memcpy(label, prefix, prefix_len);
        memcpy(label + prefix_len, text, text_size);
    }
    return label;
}

static char *dialogue_choice_label(size_t i, const char *text)
{
    char prefix[sizeof(size_t) * CHAR_BIT + sizeof(". ")];
    snprintf(prefix, sizeof(prefix), "%zu. ", i + 1u);
    return prefix_dialogue_text(prefix, text);
}

static size_t dialogue_choice_rects(const struct inq_world *world,
                                    struct inq_rect_i32 area,
                                    struct inq_rect_i32 out_rects[DIALOGUE_PAGE_CHOICE_MAX],
                                    int32_t *out_sep_y, size_t *out_start,
                                    int32_t *out_single_full_h)
{
    const struct inq_bfi_font *font = world->has_font_small ? &world->font_small :
                                      (world->has_font_main ? &world->font_main : NULL);
    const int32_t pad_x = 12;
    int32_t pad_y = area.h >= 40u ? 10 : (int32_t)(area.h / 8u);
    int32_t min_top = clamp_i32((int64_t)area.y + pad_y);
    int32_t x = clamp_i32((int64_t)area.x + pad_x);
    uint32_t w = area.w > 24u ? area.w - 24u : area.w;
    int32_t bottom = clamp_i32((int64_t)area.y + area.h - pad_y);
    size_t count = world->dlg.choice_count;
    int32_t row_heights[DIALOGUE_PAGE_CHOICE_MAX];
    int32_t min_y = clamp_i32((int64_t)area.y + pad_y + (int64_t)area.h * 40 / 100);
    int64_t avail_h = bottom > min_y ? (int64_t)bottom - min_y : 0;
    int64_t max_ch = (int64_t)area.h * 55 / 100;
    if (max_ch > avail_h)
        max_ch = avail_h;

    size_t sel = world->dlg.selected_choice > 0 ? (size_t)world->dlg.selected_choice : 0u;
    if (count > 0u && sel >= count)
        sel = count - 1u;
    size_t win_start = 0u, win_count = 0u;
    int64_t used_h = 0;
    for (size_t page_start = 0u; page_start < count;) {
        size_t i = page_start;
        int64_t sum = 0;
        while (i < count && i - page_start < DIALOGUE_PAGE_CHOICE_MAX) {
            const char *text = world->dlg.choices[i].text;
            if (!text)
                text = "";
            char *label = font ? dialogue_choice_label(i, text) : NULL;
            int32_t row_h = font ? inq_render_measure_bfi_height(font, (int32_t)w,
                                                                label ? label : text) : 16;
            free(label);
            int64_t next_h = sum + row_h + (i == page_start ? 0 : 2);
            if (i != page_start && next_h > max_ch)
                break;
            row_heights[i - page_start] = row_h;
            sum = next_h;
            ++i;
        }
        if (sel < i) {
            win_start = page_start;
            win_count = i - page_start;
            used_h = sum;
            break;
        }
        page_start = i;
    }

    int64_t min_ch = (int64_t)area.h * 22 / 100;
    if (min_ch > avail_h)
        min_ch = avail_h;
    int64_t layout_h = win_count > 0u ? (used_h < min_ch ? min_ch : used_h) : 0;
    int32_t cur_y = clamp_i32((int64_t)bottom - layout_h);
    if (win_count > 0u && cur_y < min_y)
        cur_y = min_y;

    int32_t min_line_h = font ? inq_render_measure_bfi_height(font, 0, "M") : 16;
    if (min_line_h <= 0)
        min_line_h = 16;
    int32_t choice_top_min = clamp_i32((int64_t)area.y + pad_y + min_line_h + 12);
    if (choice_top_min > bottom)
        choice_top_min = bottom;
    if (win_count == 1u && used_h > avail_h) {
        if (world->dlg.history_count > 0u &&
            (int64_t)bottom - choice_top_min >= (int64_t)min_line_h * 4)
            choice_top_min = clamp_i32((int64_t)choice_top_min + (int64_t)min_line_h * 2 + 8);
        cur_y = clamp_i32((int64_t)bottom - used_h);
        if (cur_y < choice_top_min)
            cur_y = choice_top_min;
    }
    if (win_count > 0u && (int64_t)bottom - cur_y < min_line_h) {
        int32_t fit_y = clamp_i32((int64_t)bottom - min_line_h);
        cur_y = fit_y < min_top ? min_top : fit_y;
    }
    *out_sep_y = clamp_i32((int64_t)cur_y - 4);
    *out_start = win_start;
    if (out_single_full_h)
        *out_single_full_h = win_count == 1u ? clamp_i32(used_h) : 0;

    size_t drawn = 0u;
    while (drawn < win_count && cur_y < bottom && (int64_t)bottom - cur_y >= min_line_h) {
        int32_t row_h = row_heights[drawn];
        int64_t end_y = (int64_t)cur_y + row_h;
        if (end_y > bottom)
            end_y = bottom;
        if (out_rects)
            out_rects[drawn] = (struct inq_rect_i32){ x, cur_y, w, (uint32_t)(end_y - cur_y) };
        ++drawn;
        cur_y = clamp_i32(end_y + 2);
    }
    return drawn;
}

size_t inq_world_dialogue_choice_window(const struct inq_world *world,
                                        uint32_t vw, uint32_t vh,
                                        size_t *out_start, size_t *out_count)
{
    size_t win_start = 0u, win_count = 0u;
    if (world && world->dlg.active) {
        vw = vw ? vw : INQ_RENDER_DEFAULT_W;
        vh = vh ? vh : INQ_RENDER_DEFAULT_H;
        int32_t sep_y;
        win_count = dialogue_choice_rects(world, dialogue_area_rect(world, vw, vh),
                                          NULL, &sep_y, &win_start, NULL);
    }
    if (out_start != NULL)
        *out_start = win_start;
    if (out_count != NULL)
        *out_count = win_count;
    return win_count;
}

struct dialogue_layout {
    struct inq_rect_i32 area;
    struct inq_rect_i32 choices[DIALOGUE_PAGE_CHOICE_MAX];
    size_t win_start, win_count;
    const struct inq_bfi_font *font;
    int32_t x, y, sep_y, line_h, history_y, history_bottom;
    int32_t single_choice_full_h;
    uint32_t w;
};

static void measure_dialogue_layout(const struct inq_world *world, uint32_t vw, uint32_t vh,
                                    struct dialogue_layout *layout)
{
    layout->area = dialogue_area_rect(world, vw, vh);
    layout->win_count = dialogue_choice_rects(world, layout->area, layout->choices,
                                              &layout->sep_y, &layout->win_start,
                                              &layout->single_choice_full_h);
    layout->x = clamp_i32((int64_t)layout->area.x + 12);
    layout->w = layout->area.w > 24u ? layout->area.w - 24u : layout->area.w;
    int32_t pad_y = layout->area.h >= 40u ? 10 : (int32_t)(layout->area.h / 8u);
    layout->y = clamp_i32((int64_t)layout->area.y + pad_y);
    layout->history_bottom = clamp_i32((int64_t)layout->sep_y - 4);
    layout->font = world->has_font_small ? &world->font_small :
                   (world->has_font_main ? &world->font_main : NULL);
    layout->line_h = layout->font ? inq_render_measure_bfi_height(layout->font, 0, "M") : 0;
    layout->history_y = clamp_i32((int64_t)layout->y + layout->line_h + 8);
}

static bool dialogue_page_btn_rects(const struct dialogue_layout *layout,
                                      struct inq_rect_i32 *out_prev,
                                      struct inq_rect_i32 *out_next)
{
    if (layout->w < 52u)
        return false;
    int32_t btn_w = 22;
    int32_t btn_h = layout->line_h > 16 ? layout->line_h : 16;
    int32_t next_x = clamp_i32((int64_t)layout->x + (int64_t)layout->w - btn_w);
    int32_t prev_x = clamp_i32((int64_t)next_x - 4 - btn_w);
    *out_prev = (struct inq_rect_i32){ prev_x, layout->y, 22u, (uint32_t)btn_h };
    *out_next = (struct inq_rect_i32){ next_x, layout->y, 22u, (uint32_t)btn_h };
    return true;
}

static const char *const dialogue_scroll_btn_names[2] = {
    "dialogbox_btnup_sb", "dialogbox_btndn_sb"
};

static void dialogue_scroll_btn_rects(const struct inq_lgfx_node *node, uint32_t vw,
                                      uint32_t vh, struct inq_rect_i32 out[2])
{
    out[0] =
        ui_widget_rect(node, dialogue_scroll_btn_names[0], (const int32_t[4]){ 768, 139, 33, 40 },
                       vw, vh);
    out[1] =
        ui_widget_rect(node, dialogue_scroll_btn_names[1], (const int32_t[4]){ 769, 477, 33, 40 },
                       vw, vh);
}

int32_t inq_world_dialogue_choice_at(const struct inq_world *world,
                                    uint32_t vw, uint32_t vh, int32_t x, int32_t y)
{
    if (!world || !world->dlg.active)
        return -1;
    vw = vw ? vw : INQ_RENDER_DEFAULT_W;
    vh = vh ? vh : INQ_RENDER_DEFAULT_H;
    const struct inq_lgfx_node *node = find_panel_node(world, "dialogbox_uic");
    struct inq_rect_i32 buttons[2];
    dialogue_scroll_btn_rects(node, vw, vh, buttons);
    if (ui_rect_contains(buttons[0], x, y))
        return -2;
    if (ui_rect_contains(buttons[1], x, y))
        return -3;

    struct dialogue_layout layout;
    measure_dialogue_layout(world, vw, vh, &layout);
    struct inq_rect_i32 prev, next;
    if (world->dlg.choice_count > layout.win_count &&
        dialogue_page_btn_rects(&layout, &prev, &next)) {
        if (ui_rect_contains(prev, x, y))
            return -4;
        if (ui_rect_contains(next, x, y))
            return -5;
    }
    for (size_t k = 0; k < layout.win_count; ++k) {
        if (ui_rect_contains(layout.choices[k], x, y))
            return (int32_t)(layout.win_start + k);
    }
    return -1;
}

struct panel_text {
    struct inq_scene *scene;
    const struct inq_bfi_font *font;
    struct inq_surface_view atlas;
    int32_t x, y, w, bottom;
};

static const struct inq_rgba8 panel_cream = { 235u, 220u, 175u, 255u };
static const struct inq_rgba8 panel_gold = { 230u, 195u, 95u, 255u };

static int32_t panel_row_bottom(int32_t row_y, int32_t row_step, int32_t bottom)
{
    int32_t row_bottom = clamp_i32((int64_t)row_y + row_step + 6);
    return row_bottom < bottom ? row_bottom : bottom;
}

static void push_panel_line_at(struct panel_text *col, const char *line,
                               struct inq_rgba8 color, int32_t z)
{
    if (col->y < col->bottom) {
        int32_t row_step = inq_render_measure_bfi_height(col->font, col->w, line);
        col->y = inq_render_draw_bfi_text_clipped(
            col->scene, 3u, z, col->font, col->atlas, col->x, col->y,
            col->w, panel_row_bottom(col->y, row_step, col->bottom), line, color);
    }
}

static void push_panel_line(struct panel_text *col, const char *line, struct inq_rgba8 color)
{
    push_panel_line_at(col, line, color, 30);
}

static void push_panel_fallback_button_at(struct inq_scene *scene, struct inq_rect_i32 rect,
                                          int32_t y_sort, bool active, const char *text,
                                          const struct inq_bfi_font *font,
                                          struct inq_surface_view atlas)
{
    (void)inq_scene_push_rect(scene, 3u, y_sort, rect,
                              active ? panel_gold : (struct inq_rgba8){ 145u, 118u, 65u, 255u });
    if (rect.w <= 2u || rect.h <= 2u)
        return;
    struct inq_rect_i32 inner = {
        clamp_i32((int64_t)rect.x + 1), clamp_i32((int64_t)rect.y + 1), rect.w - 2u, rect.h - 2u
    };
    (void)inq_scene_push_rect(scene, 3u, y_sort + 1, inner, active
                              ? (struct inq_rgba8){ 75u, 58u, 30u, 255u }
                              : (struct inq_rgba8){ 30u, 26u, 24u, 255u });
    if (font && text) {
        int32_t line_h = inq_render_measure_bfi_height(font, 0, text);
        int64_t spare_h = (int64_t)inner.h - line_h;
        uint32_t inset = strlen(text) <= 2u ? (inner.w / 3u) : (inner.w / 12u);
        struct panel_text label = {
            scene, font, atlas, clamp_i32((int64_t)inner.x + inset),
            clamp_i32((int64_t)inner.y + (spare_h > 0 ? spare_h / 2 : 0)),
            (int32_t)(inner.w - inset), clamp_i32((int64_t)inner.y + inner.h)
        };
        push_panel_line_at(&label, text, active ? panel_gold : panel_cream,
                           y_sort == 56 ? 58 : 30);
    }
}

static void push_panel_fallback_button(struct inq_scene *scene, struct inq_rect_i32 rect,
                                       bool active, const char *text,
                                       const struct inq_bfi_font *font, struct inq_surface_view atlas)
{
    push_panel_fallback_button_at(scene, rect, 27, active, text, font, atlas);
}

static void push_journal_fallback_buttons(struct inq_scene *scene, struct inq_world *world,
                                          const struct inq_lgfx_node *node,
                                          uint32_t vw, uint32_t vh)
{
    static const char *const labels[JOURNAL_BTN_COUNT] = { "Q", "N", "L", "<", ">" };
    const struct inq_bfi_font *font = world->has_font_small ? &world->font_small : &world->font_main;
    const char *atlas_path = world->has_font_small
        ? "local/fnt/nosferatus.bmp" : "local/fnt/nosferatu.bmp";
    struct inq_surface_view atlas = { 0 };
    bool has_label = (world->has_font_small || world->has_font_main) &&
                     load_sprite(world, atlas_path, true, &atlas);
    for (size_t i = 0; i < JOURNAL_BTN_COUNT; ++i) {
        if (ui_node_has_widget(node, journal_btn_name(i)))
            continue;
        struct inq_rect_i32 rect = journal_btn_rect(NULL, i, vw, vh);
        bool active = i < 3u && i == world->journal_tab;
        push_panel_fallback_button(scene, rect, active, labels[i], has_label ? font : NULL, atlas);
    }
}

struct journal_detail_layout {
    const struct inq_bfi_font *font;
    const char *title, *body;
    int32_t right_x, body_y, line_h, max_detail_scroll, page_lines;
};

static struct inq_rect_i32 panel_text_columns(uint32_t vw, uint32_t vh)
{
    return panel_ui_rect((const int32_t[4]){ 204, 152, 270, 0 }, vw, vh);
}

static int32_t panel_text_bottom(uint32_t vw, uint32_t vh)
{
    if (vw >= 800u && vh >= 600u)
        return clamp_i32(545 + ((int64_t)vh - 768) / 2);
    return clamp_i32((int64_t)vh * 545 / 768);
}

static int32_t panel_font_step(const struct inq_world *world)
{
    const struct inq_bfi_font *font = world->has_font_small ? &world->font_small :
                                    world->has_font_main ? &world->font_main : NULL;
    int32_t step = inq_render_measure_bfi_height(font, 0, "M");
    return step > 0 ? step : 16;
}

static struct inq_rect_i32 panel_text_column(uint32_t vw, uint32_t vh, bool right)
{
    struct inq_rect_i32 column = panel_text_columns(vw, vh);
    if (right)
        column.x = panel_ui_rect((const int32_t[4]){ 542, 0, 0, 0 }, vw, vh).x;
    return column;
}

static struct inq_rect_i32 panel_row_rect(struct inq_rect_i32 column, int32_t bottom,
                                          int32_t step, size_t row)
{
    column.y = clamp_i32((int64_t)column.y + (int64_t)row * step);
    int64_t height = (int64_t)bottom - column.y;
    column.h = height <= 0 ? 0u : (uint32_t)(height < step ? height : step);
    return column;
}

static size_t panel_visible_rows(struct inq_rect_i32 column, int32_t bottom,
                                 int32_t step, size_t first_row, size_t count)
{
    size_t i = 0u;
    while (i < count && panel_row_rect(column, bottom, step, first_row + i).h > 0u)
        ++i;
    return i;
}

static size_t panel_clamped_scroll(size_t scroll, size_t count, size_t visible)
{
    return (count == 0u || visible == 0u || visible >= count) ? 0u
        : (scroll < count - visible ? scroll : count - visible);
}

static struct inq_rect_i32 panel_stat_button(struct inq_rect_i32 row)
{
    uint32_t width = row.w < 28u ? row.w : 28u;
    row.x = clamp_i32((int64_t)row.x + row.w - width);
    row.w = width;
    return row;
}

static size_t panel_scroll_row(int32_t scroll_offset)
{
    return scroll_offset > 0 ? (size_t)(scroll_offset / 8) : 0u;
}

static bool panel_font_ready(const struct inq_world *world)
{
    if (!world || (!world->has_font_small && !world->has_font_main) || !world->vfs)
        return false;

    const char *atlas_path = world->has_font_small
        ? "local/fnt/nosferatus.bmp" : "local/fnt/nosferatu.bmp";
    char norm[INQ_FMT_PATH_MAX];
    size_t len;
    uint64_t key;
    if (!inq_render_cache_key(atlas_path, true, norm, &len, &key))
        return false;

    struct inq_img_info info;
    if (world->img_cache && inq_img_cache_peek_info(world->img_cache, key, &info))
        return info.w > 0u && info.h > 0u &&
               info.w <= INQ_RENDER_MAX_DIM && info.h <= INQ_RENDER_MAX_DIM;

    uint8_t *raw = NULL;
    size_t raw_len = 0u;
    /* The sprite loader always selects BMP for these .bmp paths. */
    bool ready = inq_vfs_read_alloc(world->vfs, norm, &raw, &raw_len) == INQ_VFS_OK &&
                 inq_bmp_probe(raw, raw_len, &info) == INQ_FMT_OK &&
                 info.w > 0u && info.h > 0u &&
                 info.w <= INQ_RENDER_MAX_DIM && info.h <= INQ_RENDER_MAX_DIM;
    free(raw);
    return ready;
}

static int32_t panel_hit_row(const struct inq_world *world, uint32_t vw, uint32_t vh,
                             bool right, bool stat_button, size_t first_row, size_t count,
                             int32_t x, int32_t y)
{
    if (!panel_font_ready(world))
        return -1;
    vw = vw ? vw : INQ_RENDER_DEFAULT_W;
    vh = vh ? vh : INQ_RENDER_DEFAULT_H;
    struct inq_rect_i32 column = panel_text_column(vw, vh, right);
    int32_t bottom = panel_text_bottom(vw, vh);
    int32_t step = panel_font_step(world);
    for (size_t i = 0; i < count; ++i) {
        struct inq_rect_i32 row = panel_row_rect(column, bottom, step, first_row + i);
        if (row.h == 0u)
            break;
        if (stat_button)
            row = panel_stat_button(row);
        if (ui_rect_contains(row, x, y))
            return (int32_t)i;
    }
    return -1;
}

static int32_t panel_scrolled_row_at(const struct inq_world *world, uint32_t vw, uint32_t vh,
                                    bool right, size_t first_row, size_t count,
                                    int32_t scroll_offset, int32_t x, int32_t y)
{
    if (!panel_font_ready(world) || count == 0u)
        return -1;
    vw = vw ? vw : INQ_RENDER_DEFAULT_W;
    vh = vh ? vh : INQ_RENDER_DEFAULT_H;
    size_t visible = panel_visible_rows(panel_text_column(vw, vh, right),
                                        panel_text_bottom(vw, vh), panel_font_step(world),
                                        first_row, count);
    size_t start = panel_clamped_scroll(panel_scroll_row(scroll_offset), count, visible);
    int32_t row = panel_hit_row(world, vw, vh, right, false, first_row, count - start, x, y);
    return row >= 0 ? (int32_t)(start + (size_t)row) : -1;
}

int32_t inq_world_inv_row_at(const struct inq_world *world, uint32_t vw, uint32_t vh,
                             int32_t scroll_offset, int32_t x, int32_t y)
{
    return panel_scrolled_row_at(world, vw, vh, false, 2u,
                                 world ? world->inventory_count : 0u, scroll_offset, x, y);
}

struct trade_layout {
    struct inq_rect_i32 columns[2];
    uint32_t row_height;
};

static struct trade_layout trade_layout(const struct inq_world *world, uint32_t vw, uint32_t vh)
{
    vw = vw ? vw : 800u;
    vh = vh ? vh : 600u;
    return (struct trade_layout){
        { scale_ui_rect((const int32_t[4]){ 118, 228, 382, 322 }, vw, vh),
          scale_ui_rect((const int32_t[4]){ 524, 228, 382, 322 }, vw, vh) },
        (uint32_t)clamp_i32((int64_t)panel_font_step(world) + 6)
    };
}

static struct inq_rect_i32 trade_action_rect(uint32_t vw, uint32_t vh, int btn)
{
    switch (btn) {
    case INQ_TRADE_BTN_REPAIR:
        return scale_ui_rect((const int32_t[4]){ 118, 564, 180, 38 }, vw, vh);
    case INQ_TRADE_BTN_IDENTIFY:
        return scale_ui_rect((const int32_t[4]){ 312, 564, 180, 38 }, vw, vh);
    case INQ_TRADE_BTN_STEAL:
        return scale_ui_rect((const int32_t[4]){ 506, 564, 180, 38 }, vw, vh);
    case INQ_TRADE_BTN_EXIT:
        return scale_ui_rect((const int32_t[4]){ 700, 564, 206, 38 }, vw, vh);
    default:
        return (struct inq_rect_i32){ 0 };
    }
}

int32_t inq_world_trade_action_btn_at(const struct inq_world *world,
                                      uint32_t vw, uint32_t vh,
                                      int32_t x, int32_t y)
{
    if (!world)
        return INQ_TRADE_BTN_NONE;
    for (int btn = INQ_TRADE_BTN_REPAIR; btn <= INQ_TRADE_BTN_EXIT; ++btn) {
        if (ui_rect_contains(trade_action_rect(vw ? vw : 800u, vh ? vh : 600u, btn), x, y))
            return (int32_t)btn;
    }
    return INQ_TRADE_BTN_NONE;
}

static struct inq_rect_i32 inv_action_rect(uint32_t vw, uint32_t vh, int btn)
{
    switch (btn) {
    case INQ_INV_BTN_REPAIR:
        return scale_ui_rect((const int32_t[4]){ 118, 564, 250, 38 }, vw, vh);
    case INQ_INV_BTN_IDENTIFY:
        return scale_ui_rect((const int32_t[4]){ 387, 564, 250, 38 }, vw, vh);
    case INQ_INV_BTN_ALCHEMY:
        return scale_ui_rect((const int32_t[4]){ 656, 564, 250, 38 }, vw, vh);
    default:
        return (struct inq_rect_i32){ 0 };
    }
}

int32_t inq_world_inv_action_btn_at(const struct inq_world *world,
                                    uint32_t vw, uint32_t vh,
                                    int32_t x, int32_t y)
{
    if (!world)
        return INQ_INV_BTN_NONE;
    for (int btn = INQ_INV_BTN_REPAIR; btn <= INQ_INV_BTN_ALCHEMY; ++btn) {
        if (ui_rect_contains(inv_action_rect(vw ? vw : 800u, vh ? vh : 600u, btn), x, y))
            return (int32_t)btn;
    }
    return INQ_INV_BTN_NONE;
}

static size_t trade_start(int32_t scroll_offset, size_t count)
{
    if (count == 0u || scroll_offset <= 0)
        return 0u;
    size_t start = (size_t)scroll_offset;
    return start < count ? start : count - 1u;
}

size_t inq_world_trade_buy_start(const struct inq_world *world, int32_t scroll_offset)
{
    return world ? trade_start(scroll_offset, inq_world_trade_stock_count(world)) : 0u;
}

static int32_t column_row_at(const struct inq_world *world, uint32_t vw, uint32_t vh,
                             bool sell, size_t count, int32_t scroll_offset, int32_t x, int32_t y)
{
    struct trade_layout layout = trade_layout(world, vw, vh);
    struct inq_rect_i32 column = layout.columns[sell];
    column.h -= column.h % layout.row_height;
    if (!ui_rect_contains(column, x, y))
        return -1;
    size_t index = trade_start(scroll_offset, count) + (size_t)((int64_t)y - column.y) / layout.row_height;
    return index < count && index <= INT32_MAX ? (int32_t)index : -1;
}

static int32_t trade_row_at(const struct inq_world *world, uint32_t vw, uint32_t vh,
                            bool sell, int32_t scroll_offset, int32_t x, int32_t y)
{
    if (!world)
        return -1;
    size_t count = sell ? world->inventory_count : inq_world_trade_stock_count(world);
    return column_row_at(world, vw, vh, sell, count, scroll_offset, x, y);
}

int32_t inq_world_trade_buy_row_at(const struct inq_world *world, uint32_t vw, uint32_t vh,
                                    int32_t scroll_offset, int32_t x, int32_t y)
{
    return trade_row_at(world, vw, vh, false, scroll_offset, x, y);
}

size_t inq_world_trade_visible_rows(const struct inq_world *world, uint32_t vw, uint32_t vh)
{
    if (!world)
        return 0u;
    struct trade_layout layout = trade_layout(world, vw, vh);
    return layout.row_height > 0u ? (size_t)(layout.columns[0].h / layout.row_height) : 0u;
}

int32_t inq_world_trade_sell_row_at(const struct inq_world *world, uint32_t vw, uint32_t vh,
                                     int32_t scroll_offset, int32_t x, int32_t y)
{
    return trade_row_at(world, vw, vh, true, scroll_offset, x, y);
}

static struct inq_rect_i32 container_action_rect(uint32_t vw, uint32_t vh, int btn)
{
    switch (btn) {
    case INQ_CONTAINER_BTN_TAKE_ALL:
        return scale_ui_rect((const int32_t[4]){ 118, 564, 382, 38 }, vw, vh);
    case INQ_CONTAINER_BTN_CLOSE:
        return scale_ui_rect((const int32_t[4]){ 524, 564, 382, 38 }, vw, vh);
    default:
        return (struct inq_rect_i32){ 0 };
    }
}

int32_t inq_world_container_action_btn_at(const struct inq_world *world,
                                          uint32_t vw, uint32_t vh,
                                          int32_t x, int32_t y)
{
    if (!world)
        return INQ_CONTAINER_BTN_NONE;
    for (int btn = INQ_CONTAINER_BTN_TAKE_ALL; btn <= INQ_CONTAINER_BTN_CLOSE; ++btn) {
        if (ui_rect_contains(container_action_rect(vw ? vw : 800u, vh ? vh : 600u, btn), x, y))
            return (int32_t)btn;
    }
    return INQ_CONTAINER_BTN_NONE;
}

size_t inq_world_container_visible_rows(const struct inq_world *world, uint32_t vw, uint32_t vh)
{
    return inq_world_trade_visible_rows(world, vw, vh);
}

size_t inq_world_container_take_start(const struct inq_world *world, int32_t scroll_offset)
{
    return world ? trade_start(scroll_offset, inq_world_container_item_count(world)) : 0u;
}

int32_t inq_world_container_take_row_at(const struct inq_world *world, uint32_t vw, uint32_t vh,
                                       int32_t scroll_offset, int32_t x, int32_t y)
{
    if (!world)
        return -1;
    return column_row_at(world, vw, vh, false, inq_world_container_item_count(world),
                         scroll_offset, x, y);
}

int32_t inq_world_container_store_row_at(const struct inq_world *world, uint32_t vw, uint32_t vh,
                                        int32_t scroll_offset, int32_t x, int32_t y)
{
    if (!world)
        return -1;
    return column_row_at(world, vw, vh, true, world->inventory_count, scroll_offset, x, y);
}

int32_t inq_world_equip_slot_at(const struct inq_world *world, uint32_t vw, uint32_t vh,
                                int32_t scroll_offset, int32_t x, int32_t y)
{
    return panel_scrolled_row_at(world, vw, vh, true, 1u, INQ_EQUIP_COUNT, scroll_offset, x, y);
}

int32_t inq_world_stat_btn_at(const struct inq_world *world, uint32_t vw, uint32_t vh,
                              int32_t x, int32_t y)
{
    if (!panel_font_ready(world) || world->stat_points <= 0)
        return -1;
    const struct inq_lgfx_node *stats_node = find_stats_node(world);
    if (!has_stats_layout(stats_node))
        return panel_hit_row(world, vw, vh, true, true, 2u, 5u, x, y);

    vw = vw ? vw : INQ_RENDER_DEFAULT_W;
    vh = vh ? vh : INQ_RENDER_DEFAULT_H;
    for (size_t i = 0; i < sizeof stat_up_widgets / sizeof stat_up_widgets[0]; ++i) {
        struct inq_rect_i32 rect = panel_widget_rect(stats_node, stat_up_widgets[i],
                                                 (const int32_t[4]){ 0 }, vw, vh);
        if (ui_rect_contains(rect, x, y))
            return (int32_t)i;
    }
    return -1;
}

enum { CHAR_SKILL_MAX_ROWS = INQ_MAGIC_SCHOOL_COUNT + 5 + 7 + 2, CHAR_SKILL_PITCH = 27 };

struct char_skill_row {
    int32_t skill_id, rank;
    bool is_magic;
    uint8_t school;
    int32_t class_skill_idx;
    bool can_upgrade;
    const char *fallback_label;
};

static size_t collect_char_skills(const struct inq_world *world,
                                  struct char_skill_row *out_rows, size_t max_rows)
{
    static const struct {
        int32_t id;
        const char *key;
    } skills[] = {
        { 7, "melee" }, { 8, "ranged" }, { 9, "armor" },
        { 32, "identification" }, { 10, "perception" },
        { 18, "shield" }, { 19, "sturdiness" }, { 20, "holy_protection" },
        { 21, "enemy_estimation" }, { 22, "divine_strike" }, { 23, "defense" }, { 24, "smithing" },
        { 11, "holy_aura" }, { 12, "flagellant" }, { 13, "authority" }, { 14, "wisdom" },
        { 15, "alchemy" }, { 16, "mana_restore" }, { 17, "insight" },
        { 25, "eloquence" }, { 26, "agility" }, { 27, "ambush" }, { 28, "stealth" },
        { 29, "stealing" }, { 30, "lockpicking" }, { 31, "magical_attack" },
        { -1, "traps" }, { 30, "lockpicking" }
    };
    size_t count = 0u;
    int32_t points = inq_world_skill_points(world);
    int32_t max_magic_rank = inq_world_class_max_magic_rank(world->player_class);
    for (uint8_t s = 0u; s < INQ_MAGIC_SCHOOL_COUNT && count < max_rows; ++s) {
        enum inq_magic_school school = (enum inq_magic_school)s;
        bool unlocked = inq_world_magic_school_unlocked(world, school);
        int32_t rank = inq_world_magic_school_rank(world, school);
        if (!unlocked && rank <= 0)
            continue;
        int32_t cost = inq_world_skill_upgrade_cost(rank);
        out_rows[count++] = (struct char_skill_row){
            s, rank, true, s, -1, unlocked && rank < max_magic_rank && cost > 0 && points >= cost,
            inq_world_magic_school_name(school)
        };
    }

    size_t class_count = inq_world_class_skill_count(world);
    for (size_t i = 0u; i < sizeof skills / sizeof skills[0] && count < max_rows; ++i) {
        const char *key = skills[i].key;
        int32_t id = skills[i].id;
        bool optional = i >= sizeof skills / sizeof skills[0] - 2u;
        if (id == 30 && optional == (world->player_class == INQ_CLASS_THIEF))
            continue;
        size_t idx = 0u;
        while (idx < class_count && strcmp(key, inq_world_class_skill_key(world, idx)) != 0)
            ++idx;
        if (idx == class_count)
            continue;
        int32_t rank = inq_world_skill_rank(world, key);
        if (optional && rank <= 0)
            continue;
        int32_t cost = inq_world_skill_upgrade_cost(rank);
        out_rows[count++] = (struct char_skill_row){
            id, rank, false, 0u, (int32_t)idx, cost > 0 && points >= cost,
            inq_world_class_skill_label(world, idx)
        };
    }
    return count;
}

static int32_t char_skill_button(const struct char_skill_row *row)
{
    if (!row->can_upgrade)
        return -1;
    return row->is_magic ? INQ_SKILL_BTN_MAGIC_BASE + row->school : row->class_skill_idx;
}

size_t inq_world_char_skill_count(const struct inq_world *world)
{
    if (!has_stats_layout(find_stats_node(world)))
        return inq_world_class_skill_count(world);
    struct char_skill_row rows[CHAR_SKILL_MAX_ROWS];
    return collect_char_skills(world, rows, CHAR_SKILL_MAX_ROWS);
}

int32_t inq_world_skill_btn_for_row(const struct inq_world *world, size_t row)
{
    if (has_stats_layout(find_stats_node(world))) {
        struct char_skill_row rows[CHAR_SKILL_MAX_ROWS];
        size_t count = collect_char_skills(world, rows, CHAR_SKILL_MAX_ROWS);
        return row < count ? char_skill_button(&rows[row]) : -1;
    }
    const char *key = inq_world_class_skill_key(world, row);
    if (!key)
        return -1;
    int32_t cost = inq_world_skill_upgrade_cost(inq_world_skill_rank(world, key));
    return cost > 0 && inq_world_skill_points(world) >= cost ? (int32_t)row : -1;
}

static void skill_pane_raw(const struct inq_lgfx_node *stats_node, int32_t out_box[4])
{
    const struct inq_ani *ani = stats_node ? find_widget_anim(stats_node, "skillstable_ca_sb") : NULL;
    if (ani && ani->box[2] > 0 && ani->box[3] > 0) {
        memcpy(out_box, ani->box, 4u * sizeof out_box[0]);
    } else {
        static const int32_t fallback[4] = { 597, 148, 241, 445 };
        memcpy(out_box, fallback, sizeof fallback);
    }
}

static struct inq_rect_i32 skill_row_subrect(const struct inq_lgfx_node *stats_node, size_t row,
                                            int32_t dx, int32_t dy, int32_t w, int32_t h,
                                            uint32_t vw, uint32_t vh)
{
    int32_t raw[4];
    skill_pane_raw(stats_node, raw);
    const int32_t sub[4] = {
        clamp_i32((int64_t)raw[0] + 2 + dx),
        clamp_i32((int64_t)raw[1] + 23 + (int64_t)row * CHAR_SKILL_PITCH + dy),
        w, h
    };
    return panel_ui_rect(sub, vw, vh);
}

static struct inq_rect_i32 skill_list_box(const struct inq_lgfx_node *stats_node,
                                         uint32_t vw, uint32_t vh, int32_t step)
{
    struct inq_rect_i32 box;
    int32_t bottom;
    if (stats_node) {
        int32_t raw[4];
        skill_pane_raw(stats_node, raw);
        int32_t list_h = raw[3] > 65 ? raw[3] - 65 : 0;
        return panel_ui_rect((const int32_t[4]){
            clamp_i32((int64_t)raw[0] + 2), clamp_i32((int64_t)raw[1] + 23), 227, list_h
        }, vw, vh);
    } else {
        box = panel_text_column(vw, vh, true);
        box.y = clamp_i32((int64_t)box.y + 8 * (int64_t)step);
        bottom = panel_text_bottom(vw, vh);
    }
    box.h = bottom > box.y ? (uint32_t)((int64_t)bottom - box.y) : 0u;
    return box;
}

static size_t visible_char_skill_rows(const struct inq_lgfx_node *stats_node, size_t count)
{
    int32_t raw[4];
    skill_pane_raw(stats_node, raw);
    int32_t list_h = raw[3] > 65 ? raw[3] - 65 : 0;
    size_t visible = (size_t)(list_h / CHAR_SKILL_PITCH);
    return visible < count ? visible : count;
}

int32_t inq_world_skill_btn_at(const struct inq_world *world, uint32_t vw, uint32_t vh,
                               int32_t scroll_offset, int32_t x, int32_t y)
{
    if (!panel_font_ready(world) || inq_world_skill_points(world) <= 0)
        return -1;

    vw = vw ? vw : INQ_RENDER_DEFAULT_W;
    vh = vh ? vh : INQ_RENDER_DEFAULT_H;
    const struct inq_lgfx_node *stats_node = find_stats_node(world);
    int32_t step = panel_font_step(world);
    if (has_stats_layout(stats_node)) {
        struct char_skill_row rows[CHAR_SKILL_MAX_ROWS];
        size_t count = collect_char_skills(world, rows, CHAR_SKILL_MAX_ROWS);
        size_t visible = visible_char_skill_rows(stats_node, count);
        size_t start = panel_clamped_scroll(panel_scroll_row(scroll_offset), count, visible);
        for (size_t r = 0u; r < visible; ++r) {
            struct inq_rect_i32 inc_btn = skill_row_subrect(stats_node, r, 204, 2, 17, 19, vw, vh);
            if (ui_rect_contains(inc_btn, x, y))
                return char_skill_button(&rows[start + r]);
        }
        return -1;
    }

    struct inq_rect_i32 box = skill_list_box(NULL, vw, vh, step);
    int32_t bottom = (int32_t)((int64_t)box.y + box.h);
    size_t count = inq_world_class_skill_count(world);
    size_t visible = panel_visible_rows(box, bottom, step, 0u, count);
    size_t start = panel_clamped_scroll(panel_scroll_row(scroll_offset), count, visible);
    for (size_t r = 0; r < visible; ++r) {
        if (!ui_rect_contains(panel_row_rect(box, bottom, step, r), x, y))
            continue;
        return inq_world_skill_btn_for_row(world, start + r);
    }
    return -1;
}

static struct inq_rect_i32 spellbook_tab_rect(uint32_t vw, uint32_t vh, size_t tab)
{
    return scale_ui_rect((const int32_t[4]){ 118 + (int32_t)(793u * tab / 8u), 564, 95, 34 },
                         vw ? vw : INQ_RENDER_DEFAULT_W, vh ? vh : INQ_RENDER_DEFAULT_H);
}

int32_t inq_world_spellbook_tab_at(const struct inq_world *world, uint32_t vw, uint32_t vh,
                                  int32_t x, int32_t y)
{
    if (!world)
        return -1;
    for (size_t tab = 0u; tab < 8u; ++tab) {
        if (ui_rect_contains(spellbook_tab_rect(vw, vh, tab), x, y))
            return (int32_t)tab;
    }
    return -1;
}

static bool spellbook_can_train(const struct inq_world *world, enum inq_magic_school school)
{
    if (!world || world->hp <= 0 || !inq_world_magic_school_unlocked(world, school))
        return false;
    int32_t rank = inq_world_magic_school_rank(world, school);
    int32_t max_rank = inq_world_class_max_magic_rank(world->player_class);
    int32_t cost = inq_world_skill_upgrade_cost(rank);
    return rank < max_rank && cost > 0 && inq_world_skill_points(world) >= cost;
}

bool inq_world_spellbook_train_at(const struct inq_world *world, uint32_t vw, uint32_t vh,
                                  int32_t x, int32_t y)
{
    if (!panel_font_ready(world) || world->spellbook_tab < 1u ||
        world->spellbook_tab > INQ_MAGIC_SCHOOL_COUNT)
        return false;
    if (!spellbook_can_train(world, (enum inq_magic_school)(world->spellbook_tab - 1u)))
        return false;

    vw = vw ? vw : INQ_RENDER_DEFAULT_W;
    vh = vh ? vh : INQ_RENDER_DEFAULT_H;
    return ui_rect_contains(panel_stat_button(panel_row_rect(
        panel_text_column(vw, vh, false), panel_text_bottom(vw, vh), panel_font_step(world), 0u)),
        x, y);
}

int32_t inq_world_spell_row_at(const struct inq_world *world, uint32_t vw, uint32_t vh,
                               int32_t scroll_offset, int32_t x, int32_t y)
{
    size_t count = world && world->spellbook_tab >= 1u &&
        world->spellbook_tab <= INQ_MAGIC_SCHOOL_COUNT ? 10u : INQ_WORLD_CLASS_SPELLS;
    return panel_scrolled_row_at(world, vw, vh, false, 1u, count, scroll_offset, x, y);
}

static struct journal_detail_layout measure_journal_detail(
    const struct inq_world *world, uint32_t vw, uint32_t vh, size_t scroll)
{
    struct journal_detail_layout detail = { .page_lines = 1 };
    if (!world)
        return detail;

    vw = vw ? vw : INQ_RENDER_DEFAULT_W;
    vh = vh ? vh : INQ_RENDER_DEFAULT_H;
    struct inq_rect_i32 columns = panel_text_columns(vw, vh);
    int32_t bottom = panel_text_bottom(vw, vh);
    detail.right_x = panel_text_column(vw, vh, true).x;
    detail.body_y = columns.y;
    detail.font = world->has_font_small ? &world->font_small :
                  (world->has_font_main ? &world->font_main : NULL);
    if (!detail.font)
        return detail;

    detail.line_h = inq_render_measure_bfi_height(detail.font, 0, "M");
    if (world->journal_tab != 1u && world->journal_tab != 2u && world->quest_count > 0u) {
        size_t selected = scroll < world->quest_count ? scroll : world->quest_count - 1u;
        const char *id = world->quests[selected].id;
        const struct inq_quest_def *def = inq_quests_find(&world->quest_db, id);
        detail.title = def && def->title ? def->title : id;
        detail.body = def ? def->desc : NULL;
        detail.body_y = clamp_i32((int64_t)columns.y +
            inq_render_measure_bfi_height(detail.font, (int32_t)columns.w, detail.title));
    } else if (world->journal_tab == 1u && world->note_count > 0u) {
        size_t selected = scroll < world->note_count ? scroll : world->note_count - 1u;
        const struct inq_note_def *def = inq_notes_find(&world->note_db, world->notes[selected].id);
        detail.body = def && def->text ? def->text : "No journal notes yet.";
    }

    int64_t pane_h = (int64_t)bottom - detail.body_y;
    if (pane_h > 0 && detail.line_h > 0) {
        if (pane_h >= detail.line_h)
            detail.page_lines = (int32_t)(pane_h / detail.line_h);
        if (detail.body) {
            int64_t body_h = inq_render_measure_bfi_height(detail.font, (int32_t)columns.w,
                                                           detail.body);
            detail.max_detail_scroll = body_h <= pane_h ? 0 :
                (int32_t)((body_h - pane_h + detail.line_h - 1) / detail.line_h);
        }
    }
    return detail;
}

int32_t inq_world_journal_detail_max_scroll(const struct inq_world *world,
                                            uint32_t vw, uint32_t vh,
                                            int32_t scroll_offset)
{
    size_t scroll = scroll_offset > 0 ? (size_t)(scroll_offset / 8) : 0u;
    return measure_journal_detail(world, vw, vh, scroll).max_detail_scroll;
}

int32_t inq_world_journal_detail_page_lines(const struct inq_world *world,
                                            uint32_t vw, uint32_t vh,
                                            int32_t scroll_offset)
{
    size_t scroll = scroll_offset > 0 ? (size_t)(scroll_offset / 8) : 0u;
    return measure_journal_detail(world, vw, vh, scroll).page_lines;
}

static void push_journal(struct panel_text *left, struct panel_text *right,
                         const struct inq_world *world, size_t scroll,
                         const struct journal_detail_layout *detail)
{
    right->x = detail->right_x;
    char line[128];
    switch (world->journal_tab) {
    default:
    case 0: {
        push_panel_line(left, "JOURNAL: QUESTS", panel_gold);
        if (world->quest_count == 0u) {
            push_panel_line(right, "No active quests yet.", panel_cream);
            snprintf(line, sizeof line, "AREA: %s", world->level_name);
            push_panel_line(left, line, panel_cream);
            goto log_lines;
        }
        size_t selected = scroll < world->quest_count ? scroll : world->quest_count - 1u;
        for (size_t i = selected; i < world->quest_count && left->y < left->bottom; ++i) {
            const struct inq_world_quest *quest = &world->quests[i];
            const struct inq_quest_def *def = inq_quests_find(&world->quest_db, quest->id);
            const char *title = def && def->title ? def->title : quest->id;
            snprintf(line, sizeof line, "[%s] %s", quest->state == 2u ? "DONE" : "ACTIVE", title);
            push_panel_line(left, line, i == selected ? panel_gold : panel_cream);
        }
        push_panel_line(right, detail->title, panel_gold);
        break;
    }
    case 1: {
        push_panel_line(left, "JOURNAL: NOTES", panel_gold);
        if (world->note_count == 0u) {
            push_panel_line(right, "No journal notes yet.", panel_cream);
            return;
        }
        size_t selected = scroll < world->note_count ? scroll : world->note_count - 1u;
        for (size_t i = selected; i < world->note_count && left->y < left->bottom; ++i)
            push_panel_line(left, world->notes[i].id, i == selected ? panel_gold : panel_cream);
        break;
    }
    case 2:
        push_panel_line(left, "JOURNAL: LOG", panel_gold);
        snprintf(line, sizeof line, "AREA: %s", world->level_name);
        push_panel_line(left, line, panel_cream);
        snprintf(line, sizeof line, "EXP: %" PRId32, world->exp);
        push_panel_line(left, line, panel_cream);
        snprintf(line, sizeof line, "REP: %" PRId32, world->reputation);
        push_panel_line(left, line, panel_cream);
        goto log_lines;
    }
    right->y = detail->body_y;
    if (detail->body && right->y < right->bottom) {
        int32_t detail_scroll = world->journal_detail_scroll;
        if (detail_scroll < 0)
            detail_scroll = 0;
        if (detail_scroll > detail->max_detail_scroll)
            detail_scroll = detail->max_detail_scroll;
        inq_render_draw_bfi_text_window(right->scene, 3u, 30, right->font, right->atlas,
                                       right->x, clamp_i32((int64_t)right->y -
                                                           (int64_t)detail_scroll * detail->line_h),
                                       right->w, right->y, right->bottom, detail->body, panel_cream);
    }
    return;

log_lines:
    for (size_t i = scroll; i < world->log_count && right->y < right->bottom; ++i)
        push_panel_line(right, world->log_lines[world->log_count - 1u - i], panel_cream);
}

static void push_panel_row(struct panel_text *col, int32_t step,
                           const char *line, struct inq_rgba8 color)
{
    if (col->y >= col->bottom)
        return;
    if (col->w > 0) {
        int32_t row_bottom = panel_row_bottom(col->y, step, col->bottom);
        inq_render_draw_bfi_text_clipped(col->scene, 3u, 30, col->font, col->atlas,
                                         col->x, col->y, col->w, row_bottom, line, color);
    }
    col->y = clamp_i32((int64_t)col->y + step);
}

static struct inq_rect_i32 current_panel_row(const struct panel_text *col, int32_t step)
{
    struct inq_rect_i32 column = { col->x, col->y, (uint32_t)col->w, 0u };
    return panel_row_rect(column, col->bottom, step, 0u);
}

static const char *panel_item_name(const struct inq_world *world, const char *item_id)
{
    const struct inq_item_def *def = inq_itm_find(&world->itm_db, item_id);
    return def && def->vis_name && def->vis_name[0] ? def->vis_name : item_id;
}

static const char *panel_inv_item_label(const struct inq_world *world,
                                       const struct inq_world_inv_item *item)
{
    if (inq_world_inv_unidentified_count(item) >= item->count)
        return inq_world_item_unidentified_label(world, item->item_id);
    return item->vis_name[0] ? item->vis_name : panel_item_name(world, item->item_id);
}

static void push_combat_stats(struct panel_text *col, const struct inq_world *world,
                              int32_t step)
{
    char line[64];
    int32_t min_dmg, max_dmg;
    inq_world_player_dmg_range(world, &min_dmg, &max_dmg);
    snprintf(line, sizeof line, "DMG: %" PRId32 "-%" PRId32, min_dmg, max_dmg);
    push_panel_row(col, step, line, panel_cream);
    snprintf(line, sizeof line, "ARMOR: %" PRId32, inq_world_player_armor(world));
    push_panel_row(col, step, line, panel_cream);
}

static void format_dur_tag(char *buf, size_t cap,
                           int32_t min_dur, int32_t next_dur, int32_t max_dur);
static void push_modal_action_btn(struct inq_scene *scene, struct panel_text text,
                                  struct inq_rect_i32 rect, const char *label,
                                  bool active, bool available);

static void push_inventory_panel(struct panel_text *left, struct panel_text *right,
                                 const struct inq_world *world, size_t scroll, int32_t step,
                                 uint32_t vw, uint32_t vh)
{
    static const char *const slots[INQ_EQUIP_COUNT] = {
        "ARMOR", "WEAPON", "SHIELD", "HELM", "BOOTS", "GLOVES", "AMULET", "RING", "BELT"
    };
    char line[128];
    push_panel_row(left, step, "INVENTORY", panel_gold);
    snprintf(line, sizeof line, "GOLD: %" PRId32, world->gold);
    push_panel_row(left, step, line, panel_cream);
    size_t inv_visible = panel_visible_rows(
        (struct inq_rect_i32){ left->x, left->y, (uint32_t)left->w, 0u },
        left->bottom, step, 0u, world->inventory_count);
    size_t inv_start = panel_clamped_scroll(scroll, world->inventory_count, inv_visible);
    for (size_t i = inv_start; i < world->inventory_count && left->y < left->bottom; ++i) {
        const struct inq_world_inv_item *item = &world->inventory[i];
        const char *name = panel_inv_item_label(world, item);
        const uint32_t unid = inq_world_inv_unidentified_count(item);
        const uint32_t id_count = item->count - unid;
        const uint32_t worn_id = inq_world_inv_worn_id_count(item);
        if (unid < item->count && worn_id > 0u) {
            char tag[38];
            int32_t min_d = inq_world_inv_min_worn_durability(item, worn_id);
            int32_t next_d = inq_world_inv_next_worn_durability(item);
            if (min_d == 0)
                snprintf(tag, sizeof tag, "[BRK]");
            else
                format_dur_tag(tag, sizeof tag, min_d, next_d, item->max_durability);

            if (unid > 0u)
                snprintf(line, sizeof line, "%.62s %.37s x%" PRIu32 " (+%" PRIu32 "?)",
                         name, tag, id_count, unid);
            else if (item->count > 1u)
                snprintf(line, sizeof line, "%.77s %.37s x%" PRIu32, name, tag, item->count);
            else
                snprintf(line, sizeof line, "%.89s %.37s", name, tag);
            name = line;
        } else if (unid > 0u && id_count > 0u) {
            snprintf(line, sizeof line, "%.100s x%" PRIu32 " (+%" PRIu32 "?)", name, id_count, unid);
            name = line;
        } else if (item->count > 1u) {
            snprintf(line, sizeof line, "%.115s x%" PRIu32, name, item->count);
            name = line;
        }
        bool selected = world->inv_mode == 3u && (int32_t)i == world->alchemy_slot_a;
        if (selected)
            (void)inq_scene_push_rect(left->scene, 3u, 29, current_panel_row(left, step),
                                      (struct inq_rgba8){ 105u, 77u, 36u, 115u });
        push_panel_row(left, step, name, selected ? panel_gold : panel_cream);
    }

    push_panel_row(right, step, "EQUIPMENT", panel_gold);
    size_t visible = panel_visible_rows(
        (struct inq_rect_i32){ right->x, right->y, (uint32_t)right->w, 0u },
        right->bottom, step, 0u, INQ_EQUIP_COUNT);
    size_t eq_start = panel_clamped_scroll(scroll, INQ_EQUIP_COUNT, visible);
    for (size_t i = eq_start; i < INQ_EQUIP_COUNT && right->y < right->bottom; ++i) {
        const char *id = world->equip[i];
        const char *name = id[0] ? panel_item_name(world, id) : "-";
        int32_t dur = 0, max_dur = 0;
        (void)inq_world_get_equip_durability(world, (enum inq_equip_slot)i, &dur, &max_dur);
        if (id[0] && max_dur > 0 && dur < max_dur) {
            char tag[38];
            if (dur == 0)
                snprintf(tag, sizeof tag, "[BRK]");
            else
                format_dur_tag(tag, sizeof tag, dur, dur, max_dur);
            snprintf(line, sizeof line, "%s: %.93s %.25s", slots[i], name, tag);
            push_panel_row(right, step, line,
                           dur == 0 ? (struct inq_rgba8){ 220u, 85u, 85u, 255u } : panel_cream);
        } else {
            snprintf(line, sizeof line, "%s: %s", slots[i], name);
            push_panel_row(right, step, line, panel_cream);
        }
    }
    push_combat_stats(right, world, step);

    struct panel_text btn_text = *left;
    static const char *const labels[] = { "[R] Repair", "[D] Identify", "[A] Alchemy" };
    const bool active[] = { world->inv_mode == 1u, world->inv_mode == 2u, world->inv_mode == 3u };
    const bool available[] = {
        inq_world_smithing_skill(world) > 0,
        inq_world_identify_skill(world) > 0,
        inq_world_alchemy_skill(world) > 0
    };
    for (int btn = INQ_INV_BTN_REPAIR; btn <= INQ_INV_BTN_ALCHEMY; ++btn) {
        push_modal_action_btn(left->scene, btn_text, inv_action_rect(vw, vh, btn),
                              labels[btn], active[btn], available[btn]);
    }
}

/* Keep glyph resolution and advances in sync with render.c's BFI layout. */
static uint32_t bfi_decode_utf8(const char **text)
{
    const unsigned char *p = (const unsigned char *)*text;
    uint32_t cp = p[0];
    ++*text;
    if (cp < 0x80u) return cp;

    unsigned length;
    uint32_t minimum;
    if (cp >= 0xc2u && cp <= 0xdfu) {
        length = 2u;
        minimum = 0x80u;
        cp &= 0x1fu;
    } else if (cp >= 0xe0u && cp <= 0xefu) {
        length = 3u;
        minimum = 0x800u;
        cp &= 0x0fu;
    } else if (cp >= 0xf0u && cp <= 0xf4u) {
        length = 4u;
        minimum = 0x10000u;
        cp &= 0x07u;
    } else {
        return '?';
    }

    for (unsigned i = 1u; i < length; ++i) {
        if ((p[i] & 0xc0u) != 0x80u) return '?';
        cp = (cp << 6) | (p[i] & 0x3fu);
    }
    if (cp < minimum || cp > 0x10ffffu || (cp >= 0xd800u && cp <= 0xdfffu))
        return '?';
    *text += length - 1u;
    return cp;
}

static bool bfi_whitespace(uint32_t cp)
{
    return cp == 0x20u || (cp >= 0x09u && cp <= 0x0du) || cp == 0x85u ||
           cp == 0xa0u || cp == 0x1680u || (cp >= 0x2000u && cp <= 0x200au) ||
           cp == 0x2028u || cp == 0x2029u || cp == 0x202fu ||
           cp == 0x205fu || cp == 0x3000u;
}

static int64_t bfi_advance(const struct inq_bfi_glyph *glyph, int64_t fallback)
{
    int64_t advance = glyph ? (int64_t)glyph->width_a + glyph->width_b + glyph->width_c : 0;
    return advance > 0 ? advance : fallback;
}

static const struct inq_bfi_glyph *bfi_resolve_glyph(const struct inq_bfi_font *font,
                                                   uint32_t cp)
{
    const struct inq_bfi_glyph *g = inq_bfi_find_glyph(font, cp);
    if (g && g->codepoint == cp)
        return g;

    uint32_t fallback;
    switch (cp) {
    case 0x00C0u: case 0x00C1u: case 0x00C2u: case 0x00C3u:
    case 0x00C4u: case 0x00C5u: case 0x0102u: case 0x0104u:
    case 0x00C6u: fallback = 'A'; break;
    case 0x00E0u: case 0x00E1u: case 0x00E2u: case 0x00E3u:
    case 0x00E4u: case 0x00E5u: case 0x0103u: case 0x0105u:
    case 0x00E6u: fallback = 'a'; break;
    case 0x00C7u: case 0x0106u: case 0x010Cu: fallback = 'C'; break;
    case 0x00E7u: case 0x0107u: case 0x010Du: fallback = 'c'; break;
    case 0x010Eu: case 0x0110u: fallback = 'D'; break;
    case 0x010Fu: case 0x0111u: fallback = 'd'; break;
    case 0x00C8u: case 0x00C9u: case 0x00CAu: case 0x00CBu:
    case 0x0118u: case 0x011Au: case 0x20ACu: fallback = 'E'; break;
    case 0x00E8u: case 0x00E9u: case 0x00EAu: case 0x00EBu:
    case 0x0119u: case 0x011Bu: fallback = 'e'; break;
    case 0x00CCu: case 0x00CDu: case 0x00CEu: case 0x00CFu: fallback = 'I'; break;
    case 0x00ECu: case 0x00EDu: case 0x00EEu: case 0x00EFu: fallback = 'i'; break;
    case 0x0139u: case 0x013Du: case 0x0141u: fallback = 'L'; break;
    case 0x013Au: case 0x013Eu: case 0x0142u: fallback = 'l'; break;
    case 0x00D1u: case 0x0143u: case 0x0147u: fallback = 'N'; break;
    case 0x00F1u: case 0x0144u: case 0x0148u: fallback = 'n'; break;
    case 0x00D2u: case 0x00D3u: case 0x00D4u: case 0x00D5u:
    case 0x00D6u: case 0x00D8u: case 0x0150u: case 0x0152u: fallback = 'O'; break;
    case 0x00F2u: case 0x00F3u: case 0x00F4u: case 0x00F5u:
    case 0x00F6u: case 0x00F8u: case 0x0151u: case 0x0153u: fallback = 'o'; break;
    case 0x0154u: case 0x0158u: fallback = 'R'; break;
    case 0x0155u: case 0x0159u: fallback = 'r'; break;
    case 0x015Au: case 0x015Eu: case 0x0160u: fallback = 'S'; break;
    case 0x00DFu: case 0x015Bu: case 0x015Fu: case 0x0161u: fallback = 's'; break;
    case 0x0162u: case 0x0164u: fallback = 'T'; break;
    case 0x0163u: case 0x0165u: fallback = 't'; break;
    case 0x00D9u: case 0x00DAu: case 0x00DBu: case 0x00DCu:
    case 0x016Eu: case 0x0170u: fallback = 'U'; break;
    case 0x00F9u: case 0x00FAu: case 0x00FBu: case 0x00FCu:
    case 0x016Fu: case 0x0171u: fallback = 'u'; break;
    case 0x00DDu: case 0x0178u: fallback = 'Y'; break;
    case 0x00FDu: case 0x00FFu: fallback = 'y'; break;
    case 0x0179u: case 0x017Bu: case 0x017Du: fallback = 'Z'; break;
    case 0x017Au: case 0x017Cu: case 0x017Eu: fallback = 'z'; break;
    case 0x00A1u: fallback = '!'; break;
    case 0x00BFu: fallback = '?'; break;
    case 0x00ABu: case 0x00BBu: case 0x201Cu: case 0x201Du:
    case 0x201Eu: fallback = '"'; break;
    case 0x2018u: case 0x2019u: case 0x2039u: case 0x203Au: fallback = '\''; break;
    case 0x2013u: case 0x2014u: fallback = '-'; break;
    case 0x2026u: fallback = '.'; break;
    default: return g;
    }
    return inq_bfi_find_glyph(font, fallback);
}

static int32_t bfi_text_width(const struct inq_bfi_font *font, const char *utf8_text)
{
    if (!font || !utf8_text)
        return 0;
    int64_t fallback = font->font_size > 0u ? (int64_t)(font->font_size / 3u + 2u) : 6;
    int64_t width = 0, widest = 0;
    while (*utf8_text) {
        uint32_t cp = bfi_decode_utf8(&utf8_text);
        if (cp == '\n') {
            if (width > widest)
                widest = width;
            width = 0;
            continue;
        }
        const struct inq_bfi_glyph *glyph = bfi_resolve_glyph(font, cp);
        if (bfi_whitespace(cp) && (!glyph || glyph->codepoint != cp)) {
            const struct inq_bfi_glyph *space = inq_bfi_find_glyph(font, ' ');
            glyph = space && space->codepoint == ' ' ? space : NULL;
        }
        width += bfi_advance(glyph, fallback);
        if (width >= INT32_MAX)
            return INT32_MAX;
    }
    return (int32_t)(width > widest ? width : widest);
}

static void push_stats_box(const struct panel_text *text, struct inq_rect_i32 rect,
                           int32_t step, int align, const char *line, struct inq_rgba8 color)
{
    if (rect.w == 0u || rect.h == 0u)
        return;
    int32_t line_h = inq_render_measure_bfi_height(text->font, 0, "M");
    if (line_h <= 0)
        line_h = step > 0 ? step : 16;
    int64_t spare_w = (int64_t)rect.w - bfi_text_width(text->font, line);
    if (spare_w < 0)
        spare_w = 0;
    int64_t offset = align == 1 ? spare_w / 2 : align == 2 ? spare_w : 0;
    int32_t x = clamp_i32((int64_t)rect.x + offset);
    int32_t max_w = clamp_i32((int64_t)rect.x + rect.w - x);
    if (max_w <= 0)
        return;
    int32_t y = clamp_i32((int64_t)rect.y + ((int64_t)rect.h - line_h) / 2);
    int32_t max_y = clamp_i32((int64_t)y + line_h);
    inq_render_draw_bfi_text_clipped(text->scene, 3u, 30, text->font, text->atlas,
                                     x, y, max_w, max_y, line, color);
}

static void push_upgrade_row(struct panel_text *col, int32_t step, const char *line, bool can_upgrade)
{
    struct panel_text label = *col;
    if (can_upgrade) {
        struct inq_rect_i32 button = panel_stat_button(current_panel_row(col, step));
        push_panel_fallback_button(col->scene, button, true, NULL, NULL, col->atlas);
        struct panel_text plus = *col;
        plus.x = clamp_i32((int64_t)button.x + 2);
        plus.w = button.w > 4u ? (int32_t)button.w - 4 : 0;
        push_panel_row(&plus, step, "[+]", panel_gold);
        label.w -= (int32_t)button.w;
    }
    push_panel_row(&label, step, line, panel_cream);
    col->y = label.y;
}

static void push_skill_rows(struct panel_text *col, const struct inq_world *world,
                            struct inq_rect_i32 box, size_t scroll, int32_t step)
{
    col->x = box.x;
    col->y = box.y;
    col->w = clamp_i32(box.w);
    col->bottom = (int32_t)((int64_t)box.y + box.h);
    size_t count = inq_world_class_skill_count(world);
    size_t visible = panel_visible_rows(box, col->bottom, step, 0u, count);
    size_t start = panel_clamped_scroll(scroll, count, visible);
    int32_t points = inq_world_skill_points(world);
    for (size_t i = start; i < count && col->y < col->bottom; ++i) {
        const char *key = inq_world_class_skill_key(world, i);
        const char *label = inq_world_class_skill_label(world, i);
        int32_t rank = inq_world_skill_rank(world, key);
        int32_t cost = inq_world_skill_upgrade_cost(rank);
        char line[128];
        if (cost == 0)
            snprintf(line, sizeof line, "%s: %" PRId32 " (MAX)", label, rank);
        else
            snprintf(line, sizeof line, "%s: %" PRId32 " (c%" PRId32 ")", label, rank, cost);
        push_upgrade_row(col, step, line, cost > 0 && points >= cost);
    }
}

static void push_character_stance(struct panel_text *col, const struct inq_world *world,
                                  int32_t step)
{
    char line[128];
    snprintf(line, sizeof line, "STANCE: %s%s%s%s",
             inq_world_combat_stance_label(world->combat_stance),
             world->run_mode ? " [RUN]" : "",
             world->attack_mode ? " [ATK]" : "",
             world->exhausted ? " [EXH]" : "");
    push_panel_row(col, step, line, panel_cream);
}

static bool push_skill_row_sprite(struct inq_scene *scene, struct inq_world *world,
                                  const char *folder, const char *name,
                                  struct inq_rect_i32 dst, int32_t y_sort)
{
    if (dst.w == 0u || dst.h == 0u)
        return false;
    const char *common = "graphics/ui/";
    char path[INQ_FMT_PATH_MAX];
    struct inq_surface_view sv;
    snprintf(path, sizeof path, "%s%s", folder, name);
    if (!load_sprite(world, path, false, &sv)) {
        if (strcmp(folder, common) == 0)
            return false;
        snprintf(path, sizeof path, "%s%s", common, name);
        if (!load_sprite(world, path, false, &sv))
            return false;
    }
    push_full_sprite(scene, 3u, y_sort, sv, dst);
    return true;
}

static void push_widget_character_panel(struct panel_text summary, struct inq_world *world,
                                        const struct inq_lgfx_node *node, size_t scroll,
                                        int32_t step, uint32_t vw, uint32_t vh)
{
    const int32_t empty_box[4] = { 0 };
    const struct inq_rgba8 ivory = { 235u, 224u, 200u, 255u };
    const char *name = world->player_name[0] ? world->player_name :
                       inq_player_class_name(world->player_class);
    push_stats_box(&summary, panel_widget_rect(node, "stats-name_dw", empty_box, vw, vh),
                   step, 1, name, ivory);
    push_stats_box(&summary, panel_widget_rect(node, "stats-rank_dw", empty_box, vw, vh),
                   step, 1, inq_world_player_rank_title(world), ivory);

    static const struct {
        const char *widget, *key, *fallback;
        int align;
    } labels[] = {
        { "stats-exp-title_dw", "Experience", "XP", 0 },
        { "stats-level-title_dw", "Level", "Level", 0 },
        { "stats-health-title_dw", "Health", "Health", 0 },
        { "stats-stamina-title_dw", "Stamina", "Stamina", 0 },
        { "stats-mana-title_dw", "Mana", "Mana", 0 },
        { "stats-strength-title_dw", "BaseAttrib_1", "Strength", 0 },
        { "stats-dex-title_dw", "BaseAttrib_2", "Dexterity", 0 },
        { "stats-const-title_dw", "BaseAttrib_3", "Constitution", 0 },
        { "stats-int-title_dw", "BaseAttrib_4", "Intelligence", 0 },
        { "stats-speed-title_dw", "BaseAttrib_5", "Speed", 0 },
        { "stats-resfire-title_dw", "ResForce_1", "Fire Resistance", 0 },
        { "stats-resfreeze-title_dw", "ResForce_2", "Cold Resistance", 0 },
        { "stats-reslightning-title_dw", "ResForce_3", "Lightning Resistance", 0 },
        { "stats-respoison-title_dw", "ResForce_4", "Poison Resistance", 0 },
        { "stats-resmagic-title_dw", "ResForce_0", "Physical Resistance", 0 },
        { "stats-attack-title_dw", "Stats_Attack", "Attack", 0 },
        { "stats-demage-title_dw", "Damage", "Damage", 0 },
        { "stats-defense-title_dw", "Defence", "Defence", 0 },
        { "stats-attrpoints-title_dw", "AttribPoints", "Attribute Points", 0 },
        { "stats-skillpoints-title_dw", "AbilPoints", "Skill Points", 0 },
        { "stats-skillstable-title_dw", "Abilities", "Skills", 1 }
    };
    for (size_t i = 0; i < sizeof labels / sizeof labels[0]; ++i) {
        struct inq_rect_i32 rect = panel_widget_rect(node, labels[i].widget, empty_box, vw, vh);
        const char *label = inq_world_ui_text(world, labels[i].key, labels[i].fallback);
        push_stats_box(&summary, rect, step, labels[i].align, label, ivory);
    }

    const struct {
        const char *widget;
        int64_t value;
    } values[] = {
        { "stats-exp_dw", world->exp },
        { "stats-exp-next_dw", inq_world_exp_for_next_level(world->level) },
        { "stats-level_dw", world->level },
        { "stats-health_dw", world->hp },
        { "stats-health-max_dw", world->max_hp },
        { "stats-stamina_dw", world->stamina },
        { "stats-stamina-max_dw", world->max_stamina },
        { "stats-mana_dw", world->mana },
        { "stats-mana-max_dw", world->max_mana },
        { "stats-strength_dw", world->str },
        { "stats-dex_dw", world->dex },
        { "stats-int_dw", world->intel },
        { "stats-const_dw", world->con },
        { "stats-speed_dw", world->cha },
        { "stats-attack_dw", inq_world_player_attack_rating(world) },
        { "stats-defense_dw", inq_world_player_defense_rating(world) },
        { "stats-attrpoints_dw", world->stat_points },
        { "stats-skillpoints_dw", inq_world_skill_points(world) }
    };
    char line[128];
    for (size_t i = 0; i < sizeof values / sizeof values[0]; ++i) {
        struct inq_rect_i32 rect = panel_widget_rect(node, values[i].widget, empty_box, vw, vh);
        snprintf(line, sizeof line, "%" PRId64, values[i].value);
        push_stats_box(&summary, rect, step, 2, line, ivory);
    }

    static const struct {
        const char *widget;
        enum inq_damage_type type;
    } resistances[] = {
        { "stats-resfire_dw", INQ_DMG_FIRE },
        { "stats-resfreeze_dw", INQ_DMG_FROST },
        { "stats-reslightning_dw", INQ_DMG_LIGHTNING },
        { "stats-respoison_dw", INQ_DMG_POISON },
        { "stats-resmagic_dw", INQ_DMG_PHYSICAL }
    };
    for (size_t i = 0; i < sizeof resistances / sizeof resistances[0]; ++i) {
        struct inq_rect_i32 rect = panel_widget_rect(node, resistances[i].widget, empty_box, vw, vh);
        snprintf(line, sizeof line, "%d", (int)inq_world_player_resist(world, resistances[i].type));
        push_stats_box(&summary, rect, step, 2, line, ivory);
    }

    int32_t min_dmg, max_dmg;
    inq_world_player_dmg_range(world, &min_dmg, &max_dmg);
    snprintf(line, sizeof line, "%" PRId32 " - %" PRId32, min_dmg, max_dmg);
    push_stats_box(&summary, panel_widget_rect(node, "stats-demage_dw", empty_box, vw, vh),
                   step, 2, line, ivory);

    struct char_skill_row rows[CHAR_SKILL_MAX_ROWS];
    size_t count = collect_char_skills(world, rows, CHAR_SKILL_MAX_ROWS);
    size_t visible = visible_char_skill_rows(node, count);
    size_t start = panel_clamped_scroll(scroll, count, visible);
    const char *folder = world->player_class == INQ_CLASS_PALADIN ? "graphics/ui/paladin/" :
                         world->player_class == INQ_CLASS_THIEF ? "graphics/ui/thief/" :
                         "graphics/ui/";
    for (size_t r = 0u; r < visible; ++r) {
        const struct char_skill_row *row = &rows[start + r];
        bool has_ram_sprite = push_skill_row_sprite(summary.scene, world, folder,
            "stats-float-box-label-ram.tga", skill_row_subrect(node, r, 0, 0, 227, 29, vw, vh), 6);
        push_skill_row_sprite(summary.scene, world, folder,
            "stats-float-box-label-number-area.tga", skill_row_subrect(node, r, 155, 6, 29, 12, vw, vh), 7);
        push_skill_row_sprite(summary.scene, world, folder,
            "stats-float-box-label-butt-decrease-unuse.tga", skill_row_subrect(node, r, 186, 2, 18, 19, vw, vh), 7);
        push_skill_row_sprite(summary.scene, world, folder,
            row->can_upgrade ? "stats-float-box-label-butt-increase-normal.tga" :
                               "stats-float-box-label-butt-increase-unuse.tga",
            skill_row_subrect(node, r, 204, 2, 17, 19, vw, vh), 7);
        const char *label = inq_world_skill_localized_name(world, row->skill_id,
                                                           row->fallback_label);
        push_stats_box(&summary, skill_row_subrect(node, r, 12, 5, 138, 16, vw, vh),
                       step, 0, label, ivory);
        snprintf(line, sizeof line, "%" PRId32, row->rank);
        push_stats_box(&summary, skill_row_subrect(node, r, 155, 6, 24, 13, vw, vh),
                       step, 2, line, ivory);
        if (!has_ram_sprite && row->can_upgrade)
            push_stats_box(&summary, skill_row_subrect(node, r, 200, 7, 27, 15, vw, vh),
                           step, 0, "[+]", ivory);
    }
}

static void push_character_panel(struct panel_text *left, struct panel_text *right,
                                 struct inq_world *world, size_t scroll, int32_t step,
                                 uint32_t vw, uint32_t vh)
{
    const struct inq_lgfx_node *stats_node = find_stats_node(world);
    if (has_stats_layout(stats_node)) {
        push_widget_character_panel(*right, world, stats_node, scroll, step, vw, vh);
        return;
    }

    char line[128];
    const char *char_name = world->player_name[0] ? world->player_name
                                                : inq_player_class_name(world->player_class);
    snprintf(line, sizeof line, "CHARACTER: %s", char_name);
    push_panel_row(left, step, line, panel_gold);
    snprintf(line, sizeof line, "RANK: %s", inq_world_player_rank_title(world));
    push_panel_row(left, step, line, panel_cream);
    snprintf(line, sizeof line, "LEVEL: %" PRId32, world->level);
    push_panel_row(left, step, line, panel_cream);
    snprintf(line, sizeof line, "EXP: %" PRId32 " / %" PRId64,
             world->exp, inq_world_exp_for_next_level(world->level));
    push_panel_row(left, step, line, panel_cream);
    snprintf(line, sizeof line, "GOLD: %" PRId32, world->gold);
    push_panel_row(left, step, line, panel_cream);
    snprintf(line, sizeof line, "HP: %" PRId32 "/%" PRId32, world->hp, world->max_hp);
    push_panel_row(left, step, line, panel_cream);
    snprintf(line, sizeof line, "STAMINA: %" PRId32 "/%" PRId32, world->stamina, world->max_stamina);
    push_panel_row(left, step, line, panel_cream);
    snprintf(line, sizeof line, "MANA: %" PRId32 "/%" PRId32, world->mana, world->max_mana);
    push_panel_row(left, step, line, panel_cream);
    snprintf(line, sizeof line, "ATK: %" PRId32 "  DEF: %" PRId32,
             inq_world_player_attack_rating(world), inq_world_player_defense_rating(world));
    push_panel_row(left, step, line, panel_cream);
    push_character_stance(left, world, step);
    push_combat_stats(left, world, step);
    snprintf(line, sizeof line, "SKILLS: SM:%" PRId32 " ID:%" PRId32 " AL:%" PRId32 " TH:%" PRId32,
             inq_world_smithing_skill(world), inq_world_identify_skill(world),
             inq_world_alchemy_skill(world), inq_world_lockpick_skill(world));
    push_panel_row(left, step, line, panel_cream);
    snprintf(line, sizeof line, "STEALTH: ST:%" PRId32 " AM:%" PRId32 " SL:%" PRId32 " PR:%" PRId32,
             inq_world_stealth_skill(world), inq_world_ambush_skill(world),
             inq_world_stealing_skill(world), inq_world_perception_skill(world));
    push_panel_row(left, step, line, panel_cream);

    static const char *const attrs[] = { "STR", "DEX", "CON", "INT", "SPD" };
    const int32_t values[] = { world->str, world->dex, world->con, world->intel, world->cha };
    push_panel_row(right, step, "ATTRIBUTES", panel_gold);
    snprintf(line, sizeof line, "STAT POINTS: %" PRId32, world->stat_points);
    push_panel_row(right, step, line, panel_cream);
    for (size_t i = 0; i < sizeof attrs / sizeof attrs[0] && right->y < right->bottom; ++i) {
        snprintf(line, sizeof line, "%s: %" PRId32, attrs[i], values[i]);
        push_upgrade_row(right, step, line, world->stat_points > 0);
    }

    snprintf(line, sizeof line, "SKILL PTS: %" PRId32, inq_world_skill_points(world));
    push_panel_row(right, step, line, panel_cream);
    push_skill_rows(right, world, skill_list_box(NULL, vw, vh, step), scroll, step);
}

static void push_quick_spells(struct panel_text *left, struct panel_text *right,
                             const struct inq_world *world, size_t scroll, int32_t step)
{
    char line[128];
    uint8_t selected = world->selected_spell < INQ_WORLD_CLASS_SPELLS
        ? world->selected_spell : 0u;
    const char *heading = "PALADIN PRAYERS";
    if (world->player_class == INQ_CLASS_PRIEST)
        heading = "PRIEST SPELLS";
    else if (world->player_class == INQ_CLASS_THIEF)
        heading = "THIEF ARTS";
    push_panel_row(left, step, heading, panel_gold);
    size_t visible = panel_visible_rows(
        (struct inq_rect_i32){ left->x, left->y, (uint32_t)left->w, 0u },
        left->bottom, step, 0u, INQ_WORLD_CLASS_SPELLS);
    size_t sp_start = panel_clamped_scroll(scroll, INQ_WORLD_CLASS_SPELLS, visible);
    for (size_t i = sp_start; i < INQ_WORLD_CLASS_SPELLS && left->y < left->bottom; ++i) {
        if (i == selected)
            (void)inq_scene_push_rect(left->scene, 3u, 29, current_panel_row(left, step),
                                      (struct inq_rgba8){ 105u, 77u, 36u, 115u });
        snprintf(line, sizeof line, "%zu. %s (%" PRId32 " MP)", i + 1u,
                 inq_world_spell_name(world, (uint8_t)i),
                 inq_world_spell_mana_cost_for_world(world, (uint8_t)i));
        push_panel_row(left, step, line, i == selected ? panel_gold : panel_cream);
    }

    push_panel_row(right, step, inq_world_spell_name(world, selected), panel_gold);
    snprintf(line, sizeof line, "MANA COST: %" PRId32,
             inq_world_spell_mana_cost_for_world(world, selected));
    push_panel_row(right, step, line, panel_cream);
    push_panel_row(right, step, inq_world_spell_desc(world, selected), panel_cream);
    push_panel_row(right, step, "Left-click: cast / select", panel_cream);
    push_panel_row(right, step, "Right-click world: cast", panel_cream);
}

static void push_school_spells(struct panel_text *left, struct panel_text *right,
                               const struct inq_world *world, size_t scroll, int32_t step,
                               enum inq_magic_school school)
{
    static const char *const tiers[] = { "T1 Novice", "T2 Student", "T3 Initiate", "T4 Magister" };
    const struct inq_rgba8 muted = { 140u, 132u, 118u, 255u };
    const char *school_name = inq_world_magic_school_name(school);
    uint8_t tier = inq_world_magic_school_tier(world, school);
    char line[128];
    snprintf(line, sizeof line, "%s (T%u, R%" PRId32 "/%" PRId32 ")", school_name,
             (unsigned)tier, inq_world_magic_school_rank(world, school),
             inq_world_class_max_magic_rank(world->player_class));
    if (spellbook_can_train(world, school))
        push_upgrade_row(left, step, line, true);
    else
        push_panel_row(left, step, line, panel_gold);

    const struct inq_spell_info *selected = world->selected_catalog_spell >= 1u
        ? inq_world_spell_catalog_info(world->selected_catalog_spell - 1u) : NULL;
    if (!selected || selected->school != school)
        selected = inq_world_spell_catalog_info(inq_world_magic_school_spell_id(school, 0u));
    size_t visible = panel_visible_rows(
        (struct inq_rect_i32){ left->x, left->y, (uint32_t)left->w, 0u },
        left->bottom, step, 0u, 10u);
    size_t sp_start = panel_clamped_scroll(scroll, 10u, visible);
    for (size_t i = sp_start; i < 10u && left->y < left->bottom; ++i) {
        uint32_t id = inq_world_magic_school_spell_id(school, i);
        const struct inq_spell_info *info = inq_world_spell_catalog_info(id);
        bool active = info == selected;
        if (active)
            (void)inq_scene_push_rect(left->scene, 3u, 29, current_panel_row(left, step),
                                      (struct inq_rgba8){ 105u, 77u, 36u, 115u });
        snprintf(line, sizeof line, "[T%u] %s (%" PRId32 ")", (unsigned)info->tier,
                 inq_world_spell_catalog_name(world, id), inq_world_spell_catalog_cost(world, id));
        push_panel_row(left, step, line, active ? panel_gold :
                       (inq_world_spell_is_available(world, id) ? panel_cream : muted));
    }

    push_panel_row(right, step, inq_world_spell_catalog_name(world, selected->id), panel_gold);
    snprintf(line, sizeof line, "%s (%s)", school_name,
             selected->forbidden ? "Forbidden" : "Permitted");
    push_panel_row(right, step, line, panel_cream);
    snprintf(line, sizeof line, "REQUIRED TIER: %s", tiers[selected->tier - 1u]);
    push_panel_row(right, step, line, panel_cream);
    snprintf(line, sizeof line, "MANA COST: %" PRId32,
             inq_world_spell_catalog_cost(world, selected->id));
    push_panel_row(right, step, line, panel_cream);
    snprintf(line, sizeof line, "STATUS: %s",
             inq_world_spell_is_available(world, selected->id) ? "Ready" :
             (tier < selected->tier ? "Need tier" : "Unlearned"));
    push_panel_row(right, step, line, panel_cream);
    push_panel_row(right, step, selected->desc, panel_cream);
    push_panel_row(right, step, "Left-click: select/cast", panel_cream);
    push_panel_row(right, step, "Right-click: cast", panel_cream);
}

static void push_prayer_panel(struct panel_text *left, struct panel_text *right,
                              const struct inq_world *world, size_t scroll, int32_t step,
                              uint32_t vw, uint32_t vh)
{
    static const char *const labels[] = { "Quick", "Div", "TF", "Mir", "Inq", "Her", "Pag", "Inf" };
    struct panel_text tab_text = *left;
    if (world->spellbook_tab >= 1u && world->spellbook_tab <= INQ_MAGIC_SCHOOL_COUNT)
        push_school_spells(left, right, world, scroll, step,
                           (enum inq_magic_school)(world->spellbook_tab - 1u));
    else
        push_quick_spells(left, right, world, scroll, step);

    for (size_t i = 0u; i < sizeof labels / sizeof labels[0]; ++i) {
        bool available = i == 0u ||
            inq_world_magic_school_unlocked(world, (enum inq_magic_school)(i - 1u));
        push_modal_action_btn(left->scene, tab_text, spellbook_tab_rect(vw, vh, i),
                              labels[i], i == world->spellbook_tab, available);
    }
}

static void push_panel_text(struct inq_scene *scene, struct inq_world *world,
                            uint32_t vw, uint32_t vh, int32_t ui_screen, int32_t scroll_offset)
{
    const struct inq_bfi_font *font = world->has_font_small ? &world->font_small : &world->font_main;
    const char *atlas_path = world->has_font_small
        ? "local/fnt/nosferatus.bmp" : "local/fnt/nosferatu.bmp";
    struct inq_surface_view atlas = { 0 };
    bool has_text = (world->has_font_small || world->has_font_main) &&
                    load_sprite(world, atlas_path, true, &atlas);
    if (!has_text)
        return;

    struct inq_rect_i32 columns = panel_text_column(vw, vh, false);
    int32_t bottom = panel_text_bottom(vw, vh);
    struct panel_text left = { scene, font, atlas, columns.x, columns.y, (int32_t)columns.w, bottom };
    struct panel_text right = left;
    right.x = panel_text_column(vw, vh, true).x;
    size_t scroll = panel_scroll_row(scroll_offset);

    switch (ui_screen) {
    case 1:
        push_inventory_panel(&left, &right, world, scroll, panel_font_step(world), vw, vh);
        break;
    case 2: {
        struct journal_detail_layout detail = measure_journal_detail(world, vw, vh, scroll);
        push_journal(&left, &right, world, scroll, &detail);
        break;
    }
    case 4:
        push_character_panel(&left, &right, world, scroll, panel_font_step(world), vw, vh);
        break;
    case 5:
        push_prayer_panel(&left, &right, world, scroll, panel_font_step(world), vw, vh);
        break;
    }
}

static size_t measure_dialogue_history(const struct inq_world *world,
                                       const struct dialogue_layout *layout,
                                       int32_t heights[INQ_WORLD_DLG_HISTORY_MAX])
{
    size_t count = world->dlg.history_count <= INQ_WORLD_DLG_HISTORY_MAX
        ? world->dlg.history_count : INQ_WORLD_DLG_HISTORY_MAX;
    if (count == 0u || !layout->font || layout->history_bottom <= layout->history_y ||
        layout->w == 0u)
        return 0u;
    for (size_t i = 0u; i < count; ++i) {
        const struct inq_world_dlg_line *entry = &world->dlg.history[i];
        const char *text = entry->text ? entry->text : "";
        char *label = entry->is_player ? prefix_dialogue_text("> ", text) : NULL;
        heights[i] = inq_render_measure_bfi_height(layout->font, (int32_t)layout->w,
                                                   label ? label : text);
        free(label);
    }
    return count;
}

struct dialogue_scroll_metrics {
    int64_t line_h, choice_overflow_px, hist_overflow_px;
    int32_t choice_max_scroll, hist_max_scroll, max_scroll;
};

static struct dialogue_scroll_metrics dialogue_scroll_metrics(
    const struct dialogue_layout *layout,
    const int32_t heights[INQ_WORLD_DLG_HISTORY_MAX], size_t count)
{
    int64_t line_h = layout->line_h > 0 ? layout->line_h : 16;
    struct dialogue_scroll_metrics metrics = { .line_h = line_h };
    if (layout->win_count == 1u &&
        (int64_t)layout->single_choice_full_h > layout->choices[0].h) {
        metrics.choice_overflow_px = (int64_t)layout->single_choice_full_h - layout->choices[0].h;
        metrics.choice_max_scroll = clamp_i32((metrics.choice_overflow_px + line_h - 1) / line_h);
    }
    int64_t pane_h = (int64_t)layout->history_bottom - layout->history_y;
    int64_t total_h = 0;
    for (size_t i = 0u; i < count; ++i)
        total_h += heights[i];
    if (count > 0u && pane_h >= line_h && total_h > pane_h) {
        metrics.hist_overflow_px = total_h - pane_h;
        metrics.hist_max_scroll = clamp_i32((metrics.hist_overflow_px + line_h - 1) / line_h);
    }
    metrics.max_scroll = clamp_i32((int64_t)metrics.choice_max_scroll + metrics.hist_max_scroll);
    return metrics;
}

static int64_t dialogue_hidden_top(int64_t overflow_px, int64_t line_h, int32_t scroll)
{
    int64_t hidden_top = overflow_px - (int64_t)scroll * line_h;
    return hidden_top > 0 ? hidden_top : 0;
}

int32_t inq_world_dialogue_max_scroll(const struct inq_world *world,
                                      uint32_t vw, uint32_t vh)
{
    vw = vw ? vw : INQ_RENDER_DEFAULT_W;
    vh = vh ? vh : INQ_RENDER_DEFAULT_H;
    if (!world || !world->dlg.active)
        return 0;

    struct dialogue_layout layout;
    measure_dialogue_layout(world, vw, vh, &layout);
    int32_t heights[INQ_WORLD_DLG_HISTORY_MAX];
    size_t count = measure_dialogue_history(world, &layout, heights);
    return dialogue_scroll_metrics(&layout, heights, count).max_scroll;
}

static void push_dialogue_panel(struct inq_scene *scene, struct inq_world *world,
                                uint32_t vw, uint32_t vh)
{
    const struct inq_lgfx_node *node = find_panel_node(world, "dialogbox_uic");
    struct dialogue_layout layout;
    measure_dialogue_layout(world, vw, vh, &layout);
    struct inq_rect_i32 area = layout.area;
    struct inq_rect_i32 backdrop = node ? area :
        scale_ui_rect((const int32_t[4]){ 196, 94, 669, 462 }, vw, vh);
    (void)inq_scene_push_rect(scene, 3u, 4, backdrop, (struct inq_rgba8){ 20u, 18u, 24u, 235u });
    push_scaled_lgfx_node(scene, world, node, 3u, 5, vw, vh, SIZE_MAX);

    int32_t x = layout.x, y = layout.y, sep_y = layout.sep_y;
    uint32_t w = layout.w;
    size_t win_start = layout.win_start, win_count = layout.win_count;
    int32_t history_bottom = layout.history_bottom;
    if (sep_y >= y)
        (void)inq_scene_push_rect(scene, 3u, 29, (struct inq_rect_i32){ x, sep_y, w, 1u },
                                  (struct inq_rgba8){ 145u, 118u, 65u, 220u });
    int32_t selected = world->dlg.selected_choice;
    if (selected >= (int32_t)win_start && (size_t)selected - win_start < win_count)
        (void)inq_scene_push_rect(scene, 3u, 28, layout.choices[(size_t)selected - win_start],
                                  (struct inq_rgba8){ 75u, 58u, 30u, 180u });

    const struct inq_bfi_font *font = layout.font;
    struct inq_surface_view atlas = { 0 };
    const char *atlas_path = world->has_font_small
        ? "local/fnt/nosferatus.bmp" : "local/fnt/nosferatu.bmp";
    bool has_label = font && load_sprite(world, atlas_path, true, &atlas);
    int32_t header_w = (int32_t)w;
    struct inq_rect_i32 prev, next;
    if (world->dlg.choice_count > win_count && dialogue_page_btn_rects(&layout, &prev, &next)) {
        header_w = prev.x > (int64_t)x + 6 ? clamp_i32((int64_t)prev.x - x - 6) : 0;
        const struct inq_rect_i32 buttons[] = { prev, next };
        const bool available[] = { win_start > 0u, win_start + win_count < world->dlg.choice_count };
        const char *const labels[] = { "<", ">" };
        for (size_t i = 0; i < 2u; ++i) {
            struct inq_rect_i32 rect = buttons[i];
            (void)inq_scene_push_rect(scene, 3u, 28, rect, available[i]
                                      ? (struct inq_rgba8){ 75u, 58u, 30u, 255u }
                                      : (struct inq_rgba8){ 30u, 26u, 24u, 255u });
            if (has_label) {
                struct panel_text label = {
                    scene, font, atlas, clamp_i32((int64_t)rect.x + 7), rect.y,
                    (int32_t)rect.w - 7, clamp_i32((int64_t)rect.y + rect.h)
                };
                push_panel_line(&label, labels[i], available[i]
                                ? panel_gold : (struct inq_rgba8){ 145u, 118u, 65u, 255u });
            }
        }
    }
    struct inq_rect_i32 scroll_buttons[2];
    dialogue_scroll_btn_rects(node, vw, vh, scroll_buttons);
    const char *const scroll_labels[] = { "^", "v" };
    for (size_t i = 0u; i < 2u; ++i) {
        if (!ui_node_has_widget(node, dialogue_scroll_btn_names[i]))
            push_panel_fallback_button(scene, scroll_buttons[i], false, scroll_labels[i],
                                       has_label ? font : NULL, atlas);
    }
    if (!has_label)
        return;

    /* Nosferatus glyphs can extend below the font's line advance. */
    int32_t header_bottom = clamp_i32((int64_t)y + layout.line_h + 6);
    if (header_bottom > history_bottom)
        header_bottom = history_bottom;
    struct panel_text header = { scene, font, atlas, x, y, header_w, header_bottom };
    if (header_w > 0)
        push_panel_line(&header, world->dlg.npc_name, panel_gold);

    int32_t heights[INQ_WORLD_DLG_HISTORY_MAX];
    size_t count = measure_dialogue_history(world, &layout, heights);
    struct dialogue_scroll_metrics metrics = dialogue_scroll_metrics(&layout, heights, count);
    int32_t scroll = world->dlg.scroll_offset;
    if (scroll < 0)
        scroll = 0;
    if (scroll > metrics.max_scroll)
        scroll = metrics.max_scroll;
    int32_t choice_scroll = scroll < metrics.choice_max_scroll ? scroll : metrics.choice_max_scroll;
    int32_t hist_scroll = scroll > metrics.choice_max_scroll ? scroll - metrics.choice_max_scroll : 0;
    int64_t hidden_top = dialogue_hidden_top(metrics.hist_overflow_px, metrics.line_h, hist_scroll);
    int64_t draw_y = (int64_t)layout.history_y - hidden_top;
    for (size_t i = 0u; i < count; ++i) {
        int64_t entry_h = heights[i];
        if (draw_y + entry_h > layout.history_y && draw_y < layout.history_bottom) {
            const struct inq_world_dlg_line *entry = &world->dlg.history[i];
            const char *text = entry->text ? entry->text : "";
            char *label = entry->is_player ? prefix_dialogue_text("> ", text) : NULL;
            inq_render_draw_bfi_text_window(scene, 3u, 30, font, atlas, x, clamp_i32(draw_y),
                                            (int32_t)w, layout.history_y, layout.history_bottom,
                                            label ? label : text, entry->is_player
                                            ? (struct inq_rgba8){ 195u, 178u, 140u, 255u }
                                            : panel_cream);
            free(label);
        }
        draw_y += entry_h;
    }
    int32_t choice_bottom = clamp_i32((int64_t)area.y + area.h - 2);
    for (size_t k = 0; k < win_count; ++k) {
        const char *text = world->dlg.choices[win_start + k].text;
        if (!text)
            text = "";
        char *label = dialogue_choice_label(win_start + k, text);
        const char *choice = label ? label : text;
        struct inq_rect_i32 rect = layout.choices[k];
        bool oversized = metrics.choice_max_scroll > 0 && k == 0u;
        int32_t row_bottom = clamp_i32((int64_t)rect.y + rect.h + (oversized ? 0 : 6));
        if (row_bottom > choice_bottom)
            row_bottom = choice_bottom;
        struct inq_rgba8 color = (int32_t)(win_start + k) == selected ? panel_gold : panel_cream;
        if (oversized) {
            int64_t c_hidden = (int64_t)choice_scroll * metrics.line_h;
            if (c_hidden < 0) c_hidden = 0;
            else if (c_hidden > metrics.choice_overflow_px) c_hidden = metrics.choice_overflow_px;
            inq_render_draw_bfi_text_window(scene, 3u, 30, font, atlas, rect.x,
                                            clamp_i32((int64_t)rect.y - c_hidden),
                                            (int32_t)rect.w, rect.y, row_bottom, choice, color);
        } else {
            struct panel_text row = { scene, font, atlas, rect.x, rect.y, (int32_t)rect.w, row_bottom };
            push_panel_line(&row, choice, color);
        }
        free(label);
    }
}

static bool load_modal_text(struct panel_text *text, struct inq_scene *scene,
                            struct inq_world *world)
{
    text->scene = scene;
    text->font = world->has_font_small ? &world->font_small : &world->font_main;
    const char *path = world->has_font_small
        ? "local/fnt/nosferatus.bmp" : "local/fnt/nosferatu.bmp";
    return (world->has_font_small || world->has_font_main) &&
           load_sprite(world, path, true, &text->atlas);
}

static void push_modal_line(struct panel_text text, struct inq_rect_i32 rect,
                            const char *line, struct inq_rgba8 color)
{
    text.x = rect.x;
    text.y = rect.y;
    text.w = clamp_i32(rect.w);
    text.bottom = clamp_i32((int64_t)rect.y + rect.h);
    push_panel_line(&text, line, color);
}

static void format_dur_tag(char *buf, size_t cap,
                           int32_t min_dur, int32_t next_dur, int32_t max_dur)
{
    if (min_dur < next_dur)
        snprintf(buf, cap, "[%" PRId32 "-%" PRId32 "/%" PRId32 "]",
                 min_dur, next_dur, max_dur);
    else
        snprintf(buf, cap, "[%" PRId32 "/%" PRId32 "]", next_dur, max_dur);
}

static void push_modal_action_btn(struct inq_scene *scene, struct panel_text text,
                                  struct inq_rect_i32 rect, const char *label,
                                  bool active, bool available)
{
    const struct inq_rgba8 muted = { 136u, 132u, 128u, 255u };
    (void)inq_scene_push_rect(scene, 3u, 28, rect, active
                              ? (struct inq_rgba8){ 75u, 58u, 30u, 255u }
                              : (struct inq_rgba8){ 30u, 26u, 24u, 255u });
    uint32_t inset = rect.w / 12u;
    int64_t spare_h = (int64_t)rect.h - inq_render_measure_bfi_height(text.font, 0, label);
    uint32_t top = spare_h > 0 ? (uint32_t)(spare_h / 2) : 0u;
    rect.x = clamp_i32((int64_t)rect.x + inset);
    rect.y = clamp_i32((int64_t)rect.y + top);
    rect.w -= 2u * inset;
    rect.h -= top;
    push_modal_line(text, rect, label, active ? panel_gold : (available ? panel_cream : muted));
}

static void push_column_panel_backdrop(struct inq_scene *scene, struct inq_world *world,
                                       uint32_t vw, uint32_t vh, struct trade_layout layout,
                                       const char *background, const char *right_background)
{
    struct inq_rect_i32 backdrop = scale_ui_rect((const int32_t[4]){ 96, 128, 832, 496 }, vw, vh);
    const struct inq_rgba8 dark = { 20u, 18u, 24u, 255u };
    (void)inq_scene_push_rect(scene, 3u, 4, backdrop, dark);
    push_scaled_lgfx_node(scene, world, find_panel_node(world, background),
                          3u, 5, vw, vh, SIZE_MAX);
    if (right_background)
        push_scaled_lgfx_node(scene, world, find_panel_node(world, right_background),
                              3u, 6, vw, vh, SIZE_MAX);
    for (size_t side = 0u; side < 2u; ++side)
        (void)inq_scene_push_rect(scene, 3u, 28, layout.columns[side], dark);
}

static void push_column_panel_headers(struct panel_text text, uint32_t vw, uint32_t vh,
                                      int32_t gold, const char *title,
                                      const char *left_header, const char *right_header)
{
    char balance[32];
    snprintf(balance, sizeof balance, "Gold: %" PRId32, gold);
    push_modal_line(text, scale_ui_rect((const int32_t[4]){ 118, 148, 382, 40 }, vw, vh),
                    title, panel_gold);
    push_modal_line(text, scale_ui_rect((const int32_t[4]){ 524, 148, 382, 40 }, vw, vh),
                    balance, panel_gold);
    push_modal_line(text, scale_ui_rect((const int32_t[4]){ 118, 192, 382, 36 }, vw, vh),
                    left_header, panel_gold);
    push_modal_line(text, scale_ui_rect((const int32_t[4]){ 524, 192, 382, 36 }, vw, vh),
                    right_header, panel_gold);
}

static void push_trade_panel(struct inq_scene *scene, struct inq_world *world,
                             uint32_t vw, uint32_t vh, int32_t scroll_offset)
{
    struct inq_world_trade_row stock_rows[INQ_WORLD_TRADE_MAX_STOCK];
    const size_t stock_count =
        inq_world_trade_list_stock(world, stock_rows, INQ_WORLD_TRADE_MAX_STOCK);
    struct trade_layout layout = trade_layout(world, vw, vh);
    push_column_panel_backdrop(scene, world, vw, vh, layout, "shoppingbg_uic", NULL);

    struct panel_text text = { 0 };
    if (!load_modal_text(&text, scene, world))
        return;

    const char *merchant = "Merchant";
    if (world->trade_npc_index >= 0 && (size_t)world->trade_npc_index < world->npc_count) {
        const struct inq_world_npc *npc = &world->npcs[world->trade_npc_index];
        merchant = npc->vis_name[0] ? npc->vis_name : npc->id;
    }
    char line[256];
    const char *inventory_header = "INVENTORY (Sell)";
    if (world->trade_mode == 1u)
        inventory_header = "INVENTORY (Click to Repair)";
    else if (world->trade_mode == 2u)
        inventory_header = "INVENTORY (Click to Identify)";
    const char *merchant_header = (world->trade_mode == 3u)
        ? "MERCHANT (Click to Steal)" : "MERCHANT (Buy)";
    push_column_panel_headers(text, vw, vh, world->gold, merchant, merchant_header,
                              inventory_header);

    size_t counts[] = { stock_count, world->inventory_count };
    for (size_t side = 0u; side < 2u; ++side) {
        size_t start = trade_start(scroll_offset, counts[side]);
        struct inq_rect_i32 column = layout.columns[side];
        size_t visible = column.h / layout.row_height;
        struct inq_rect_i32 row = column;
        row.h = layout.row_height;
        for (size_t i = start; i < counts[side] && i - start < visible; ++i) {
            char dur_tag[40] = "";
            if (side == 0u) {
                const struct inq_world_trade_row *row_info = &stock_rows[i];
                const struct inq_item_def *entry = row_info->item;
                if (!entry)
                    continue;
                const char *name = (entry->vis_name && entry->vis_name[0])
                    ? entry->vis_name : entry->name;
                const uint32_t qty = row_info->qty;
                const int32_t price = row_info->buy_price;
                size_t rel = i - start;
                const int32_t dur = row_info->durability;
                const int32_t max_dur = row_info->max_durability;
                const uint32_t worn_qty = row_info->worn_qty;
                if (row_info->worn)
                    format_dur_tag(dur_tag, sizeof dur_tag, row_info->min_durability, dur, max_dur);
                if (row_info->worn && worn_qty < qty) {
                    if (rel < 8u)
                        snprintf(line, sizeof line, "%zu. %.32s %s x%" PRIu32 " (+%" PRIu32 ")  %" PRId32 "g",
                                 rel + 1u, name, dur_tag, worn_qty, qty - worn_qty, price);
                    else
                        snprintf(line, sizeof line, "%.32s %s x%" PRIu32 " (+%" PRIu32 ")  %" PRId32 "g",
                                 name, dur_tag, worn_qty, qty - worn_qty, price);
                } else if (row_info->worn) {
                    if (rel < 8u)
                        snprintf(line, sizeof line, "%zu. %.38s %s x%" PRIu32 "  %" PRId32 "g",
                                 rel + 1u, name, dur_tag, qty, price);
                    else
                        snprintf(line, sizeof line, "%.38s %s x%" PRIu32 "  %" PRId32 "g",
                                 name, dur_tag, qty, price);
                } else if (rel < 8u)
                    snprintf(line, sizeof line, "%zu. %.48s x%" PRIu32 "  %" PRId32 "g",
                             rel + 1u, name, qty, price);
                else
                    snprintf(line, sizeof line, "%.48s x%" PRIu32 "  %" PRId32 "g",
                             name, qty, price);
            } else {
                const struct inq_world_inv_item *item = &world->inventory[i];
                const char *name = panel_inv_item_label(world, item);
                const uint32_t unid = inq_world_inv_unidentified_count(item);
                const uint32_t id_count = item->count - unid;
                const uint32_t worn_id = inq_world_inv_worn_id_count(item);
                const int32_t next_dur = inq_world_inv_next_worn_durability(item);
                const char *prefix = (id_count == 0u) ? "[?] " : "";
                if (worn_id > 0u) {
                    const int32_t min_dur = inq_world_inv_min_worn_durability(item, worn_id);
                    format_dur_tag(dur_tag, sizeof dur_tag, min_dur, next_dur, item->max_durability);
                }
                if (world->trade_mode == 1u) {
                    int64_t repair_cost = inq_world_trade_repair_cost(world, i);
                    const uint32_t repair_n = worn_id;
                    if (repair_cost > 0 && repair_n < item->count)
                        snprintf(line, sizeof line, "%.34s %s x%" PRIu32 " (+%" PRIu32 ")  %" PRId64 "g",
                                 name, dur_tag, repair_n,
                                 item->count - repair_n, repair_cost);
                    else if (repair_cost > 0)
                        snprintf(line, sizeof line, "%s%.44s %s  %" PRId64 "g",
                                 prefix, name, dur_tag, repair_cost);
                    else
                        snprintf(line, sizeof line, "%s%.48s  x%" PRIu32 "  -",
                                 prefix, name, item->count);
                } else if (world->trade_mode == 2u) {
                    int64_t ident_cost = inq_world_trade_identify_cost(world, i);
                    if (unid > 0u && ident_cost > 0)
                        snprintf(line, sizeof line, "[?] %.48s  x%" PRIu32 "  %" PRId64 "g",
                                 name, unid, ident_cost);
                    else
                        snprintf(line, sizeof line, "%s%.48s  x%" PRIu32 "  -",
                                 prefix, name, item->count);
                } else if (id_count == 0u) {
                    snprintf(line, sizeof line, "[?] %.48s  x%" PRIu32 "  Unid",
                             name, item->count);
                } else if (unid > 0u) {
                    snprintf(line, sizeof line, "%.40s x%" PRIu32 " (+%" PRIu32 "?)  %" PRId32 "g",
                             name, id_count, unid, inq_world_trade_sell_price(world, i));
                } else if (world->trade_mode == 0u && worn_id > 0u) {
                    if (worn_id < item->count)
                        snprintf(line, sizeof line, "%.34s %s x%" PRIu32 " (+%" PRIu32 ")  %" PRId32 "g",
                                 name, dur_tag, worn_id,
                                 item->count - worn_id, inq_world_trade_sell_price(world, i));
                    else
                        snprintf(line, sizeof line, "%.44s %s  %" PRId32 "g",
                                 name, dur_tag,
                                 inq_world_trade_sell_price(world, i));
                } else {
                    snprintf(line, sizeof line, "%.48s  x%" PRIu32 "  %" PRId32 "g",
                             name, item->count, inq_world_trade_sell_price(world, i));
                }
            }
            row.y = clamp_i32((int64_t)column.y + (int64_t)(i - start) * layout.row_height);
            push_modal_line(text, row, line, panel_cream);
        }
    }
    const char *labels[] = { "[R] Repair", "[D] Identify", "[E] Steal", "[Esc] Close" };
    const bool active[] = {
        world->trade_mode == 1u, world->trade_mode == 2u, world->trade_mode == 3u, false
    };
    const bool available[] = {
        inq_world_trade_can_repair(world), inq_world_trade_can_identify(world),
        inq_world_trade_can_steal(world), true
    };
    for (int btn = INQ_TRADE_BTN_REPAIR; btn <= INQ_TRADE_BTN_EXIT; ++btn)
        push_modal_action_btn(scene, text, trade_action_rect(vw, vh, btn),
                              labels[btn], active[btn], available[btn]);
}

static void push_container_panel(struct inq_scene *scene, struct inq_world *world,
                                 uint32_t vw, uint32_t vh, int32_t scroll_offset)
{
    struct inq_world_container_row rows[INQ_WORLD_CONTAINER_MAX_ROWS];
    size_t item_count = inq_world_container_list(world, rows, INQ_WORLD_CONTAINER_MAX_ROWS);
    struct trade_layout layout = trade_layout(world, vw, vh);
    push_column_panel_backdrop(scene, world, vw, vh, layout, "chestbg_uic", "bagbg-right_uic");

    struct panel_text text = { 0 };
    if (!load_modal_text(&text, scene, world))
        return;

    const char *title = "Container";
    int32_t obj_index = world->container_obj_index;
    if (obj_index >= 0 && (size_t)obj_index < world->object_count &&
        world->objects[obj_index].name[0])
        title = world->objects[obj_index].name;
    push_column_panel_headers(text, vw, vh, world->gold, title,
                              "CHEST (Take)", "INVENTORY (Store)");

    const size_t counts[] = { item_count, world->inventory_count };
    for (size_t side = 0u; side < 2u; ++side) {
        size_t start = trade_start(scroll_offset, counts[side]);
        struct inq_rect_i32 column = layout.columns[side];
        size_t visible = column.h / layout.row_height;
        struct inq_rect_i32 row = column;
        row.h = layout.row_height;
        for (size_t i = start; i < counts[side] && i - start < visible; ++i) {
            size_t rel = i - start;
            char number[4] = "";
            char dur_tag[40] = "";
            const char *name;
            uint32_t count;
            uint32_t unid;
            uint32_t worn_id = 0u;
            if (side == 0u) {
                const struct inq_world_container_row *r = &rows[i];
                count = r->count;
                unid = r->unidentified_count;
                name = count == unid ? inq_world_item_unidentified_label(world, r->item_id)
                                     : r->vis_name;
                if (rel < 8u)
                    snprintf(number, sizeof number, "%zu. ", rel + 1u);
                if (count > unid && r->worn_id_count > 0u)
                    format_dur_tag(dur_tag, sizeof dur_tag,
                                   r->min_durability, r->durability, r->max_durability);
            } else {
                const struct inq_world_inv_item *item = &world->inventory[i];
                name = panel_inv_item_label(world, item);
                count = item->count;
                unid = inq_world_inv_unidentified_count(item);
                worn_id = inq_world_inv_worn_id_count(item);
                if (unid == 0u && worn_id > 0u)
                    format_dur_tag(dur_tag, sizeof dur_tag,
                                   inq_world_inv_min_worn_durability(item, worn_id),
                                   inq_world_inv_next_worn_durability(item), item->max_durability);
            }

            char extra[24] = "";
            uint32_t id_count = count - unid;
            uint32_t shown_count = id_count > 0u ? id_count : count;
            if (id_count > 0u && unid > 0u)
                snprintf(extra, sizeof extra, " (+%" PRIu32 "u?)", unid);
            else if (worn_id > 0u && worn_id < count) {
                shown_count = worn_id;
                snprintf(extra, sizeof extra, " (+%" PRIu32 ")", count - worn_id);
            }
            char line[256];
            snprintf(line, sizeof line, "%s%s%.48s%s%s x%" PRIu32 "%s",
                     number, id_count == 0u ? "[?] " : "", name,
                     dur_tag[0] ? " " : "", dur_tag, shown_count, extra);
            row.y = clamp_i32((int64_t)column.y + (int64_t)rel * layout.row_height);
            push_modal_line(text, row, line, panel_cream);
        }
    }

    push_modal_action_btn(scene, text, container_action_rect(vw, vh, INQ_CONTAINER_BTN_TAKE_ALL),
                          "[Enter] Take All", false, item_count > 0u);
    push_modal_action_btn(scene, text, container_action_rect(vw, vh, INQ_CONTAINER_BTN_CLOSE),
                          "[Esc] Close", false, true);
}

static void push_cutscene_panel(struct inq_scene *scene, struct inq_world *world,
                                uint32_t vw, uint32_t vh)
{
    (void)inq_scene_push_rect(scene, 3u, 0, (struct inq_rect_i32){ 0, 0, vw, vh },
                              (struct inq_rgba8){ 10u, 9u, 14u, 255u });
    struct inq_rect_i32 card = scale_ui_rect((const int32_t[4]){ 192, 260, 640, 248 }, vw, vh);
    (void)inq_scene_push_rect(scene, 3u, 4, card, panel_gold);
    if (card.w > 4u && card.h > 4u) {
        card.x = clamp_i32((int64_t)card.x + 2);
        card.y = clamp_i32((int64_t)card.y + 2);
        card.w -= 4u;
        card.h -= 4u;
        (void)inq_scene_push_rect(scene, 3u, 5, card,
                                  (struct inq_rgba8){ 24u, 21u, 30u, 255u });
    }

    struct panel_text text = { 0 };
    if (!load_modal_text(&text, scene, world))
        return;

    const char *movie = world->active_movie[0] ? world->active_movie : "(none)";
    const char *status = inq_video_decoder_supported()
        ? "Cutscene asset unavailable"
        : "Cutscene decoder unavailable in static build";
    push_modal_line(text, scale_ui_rect((const int32_t[4]){ 224, 288, 576, 38 }, vw, vh),
                    "CUTSCENE", panel_gold);
    push_modal_line(text, scale_ui_rect((const int32_t[4]){ 224, 332, 576, 44 }, vw, vh),
                    movie, panel_cream);
    push_modal_line(text, scale_ui_rect((const int32_t[4]){ 224, 380, 576, 38 }, vw, vh),
                    status, panel_cream);
    push_modal_line(text, scale_ui_rect((const int32_t[4]){ 224, 438, 576, 42 }, vw, vh),
                    "Press Enter, Space, Esc, or Click to continue", panel_cream);
}

void inq_world_render_cutscene_paused(struct inq_scene *scene, struct inq_world *world,
                                      uint32_t vw, uint32_t vh)
{
    if (!scene || !world)
        return;

    struct inq_rect_i32 bar = scale_ui_rect((const int32_t[4]){ 192, 690, 640, 56 }, vw, vh);
    (void)inq_scene_push_rect(scene, 3u, 4, bar, panel_gold);
    if (bar.w > 4u && bar.h > 4u) {
        bar.x = clamp_i32((int64_t)bar.x + 2);
        bar.y = clamp_i32((int64_t)bar.y + 2);
        bar.w -= 4u;
        bar.h -= 4u;
        (void)inq_scene_push_rect(scene, 3u, 5, bar,
                                  (struct inq_rgba8){ 20u, 18u, 26u, 220u });
    }

    struct panel_text text = { 0 };
    if (!load_modal_text(&text, scene, world))
        return;
    push_modal_line(text, scale_ui_rect((const int32_t[4]){ 208, 698, 608, 40 }, vw, vh),
                    "PAUSED  |  Space: Resume  |  Esc / Click: Skip", panel_cream);
}

static void worldmap_pin_level_name(const char *path, char *out, size_t cap)
{
    const char *base = path;
    for (const char *p = path; *p; ++p) {
        if (*p == '/' || *p == '\\')
            base = p + 1;
    }

    size_t len = 0u;
    while (base[len] && base[len] != '.' &&
           !prefix_eq_ci(base + len, "_normal.", 8u) &&
           !prefix_eq_ci(base + len, "_lock.", 6u))
        ++len;
    if (cap == 0u)
        return;
    if (len == sizeof "glatzburg_vychod" - 1u && prefix_eq_ci(base, "glatzburg_vychod", len)) {
        snprintf(out, cap, "%s", "gatzburg_vychod");
        return;
    }
    if (len == sizeof "glatzburg_zapad" - 1u && prefix_eq_ci(base, "glatzburg_zapad", len)) {
        snprintf(out, cap, "%s", "gatzburg_zapad");
        return;
    }
    size_t i = 0u;
    for (; i < len && i < cap - 1u; ++i)
        out[i] = (char)ascii_lower((unsigned char)base[i]);
    out[i] = '\0';
}

static bool worldmap_lock_path(const char *normal_path, char *out, size_t cap)
{
    for (const char *p = normal_path; *p; ++p) {
        if (prefix_eq_ci(p, "_normal.", 8u)) {
            int n = snprintf(out, cap, "%.*s_lock.%s", (int)(p - normal_path),
                             normal_path, p + 8);
            return n >= 0 && (size_t)n < cap;
        }
    }
    return false;
}

static struct inq_rect_i32 worldmap_pin_rect(const struct inq_lgfx *gfx,
                                            const struct inq_ani *ani,
                                            uint32_t vw, uint32_t vh)
{
    int32_t ref_w = gfx && gfx->anim_count > 0u && gfx->anims[0].box[2] > 0
        ? gfx->anims[0].box[2] : 1027;
    int32_t ref_h = gfx && gfx->anim_count > 0u && gfx->anims[0].box[3] > 0
        ? gfx->anims[0].box[3] : 768;
    return scale_ui_rect_from(ani->box, ref_w, ref_h, vw, vh);
}

static struct inq_rect_i32 worldmap_back_btn_rect(const struct inq_world *world,
                                                 uint32_t vw, uint32_t vh)
{
    const struct inq_lgfx *gfx = &world->automap_back_gfx;
    const int32_t *box = world->has_automap_back_gfx && gfx->anim_count > 0u &&
        gfx->anims[0].box[2] > 0 && gfx->anims[0].box[3] > 0
        ? gfx->anims[0].box : (const int32_t[4]){ 0, 714, 184, 53 };
    return scale_ui_rect(box, vw, vh);
}

int32_t inq_world_map_btn_at(const struct inq_world *world, uint32_t vw, uint32_t vh,
                             int32_t x, int32_t y)
{
    vw = vw ? vw : 800u;
    vh = vh ? vh : 600u;
    if (world && ui_rect_contains(worldmap_back_btn_rect(world, vw, vh), x, y))
        return INQ_MAP_BTN_BACK;
    return INQ_MAP_BTN_NONE;
}

static const char *worldmap_pin_path(const struct inq_ani *ani)
{
    if (!ani->enabled || ani->frame_count == 0u)
        return NULL;
    for (size_t i = 0u; i < ani->frame_count; ++i)
        for (const char *p = ani->frames[i].path; *p; ++p)
            if (prefix_eq_ci(p, "_normal.", 8u))
                return ani->frames[i].path;
    return ani->frames[0].path;
}

static const struct inq_world_travel_target *worldmap_find_target(
    const struct inq_world_travel_target *targets, size_t count, const char *level)
{
    for (size_t i = 0u; i < count && i < 64u; ++i) {
        if (str_eq_ci(level, targets[i].level_name))
            return &targets[i];
    }
    return NULL;
}

bool inq_world_worldmap_target_at(struct inq_world *world, uint32_t vw, uint32_t vh,
                                  int32_t x, int32_t y, char *out_level, size_t out_cap)
{
    if (!world || world->map_mode != 1u || !out_level || out_cap == 0u ||
        !inq_world_ensure_worldmap_gfx(world))
        return false;
    vw = vw ? vw : 800u;
    vh = vh ? vh : 600u;

    struct inq_world_travel_target targets[64];
    size_t count = inq_world_list_travel_targets(world, targets, 64u);
    const struct inq_lgfx *gfx = &world->worldmap_gfx;
    for (size_t i = 1u; i < gfx->anim_count; ++i) {
        const struct inq_ani *ani = &gfx->anims[i];
        const char *path = worldmap_pin_path(ani);
        if (!path || !ui_rect_contains(worldmap_pin_rect(gfx, ani, vw, vh), x, y))
            continue;
        char level[64];
        worldmap_pin_level_name(path, level, sizeof level);
        const struct inq_world_travel_target *target = worldmap_find_target(targets, count, level);
        if (target && target->unlocked) {
            snprintf(out_level, out_cap, "%s", target->level_name);
            return true;
        }
    }
    return false;
}

static void push_worldmap_pin_border(struct inq_scene *scene, struct inq_rect_i32 rect)
{
    if (rect.w == 0u || rect.h == 0u)
        return;
    int32_t right = clamp_i32((int64_t)rect.x + rect.w - 1);
    int32_t bottom = clamp_i32((int64_t)rect.y + rect.h - 1);
    const struct inq_rect_i32 edges[] = {
        { rect.x, rect.y, rect.w, 1u }, { rect.x, bottom, rect.w, 1u },
        { rect.x, rect.y, 1u, rect.h }, { right, rect.y, 1u, rect.h }
    };
    for (size_t i = 0u; i < sizeof edges / sizeof edges[0]; ++i)
        (void)inq_scene_push_rect(scene, 3u, 11, edges[i], panel_gold);
}

static void push_worldmap_panel(struct inq_scene *scene, struct inq_world *world,
                                uint32_t vw, uint32_t vh, int32_t cursor_x, int32_t cursor_y)
{
    const struct inq_rgba8 dark = { 20u, 18u, 24u, 255u };
    struct inq_rect_i32 full = { 0, 0, vw, vh };
    (void)inq_scene_push_rect(scene, 3u, 0, full, dark);
    bool has_map = inq_world_ensure_worldmap_gfx(world);
    const struct inq_lgfx *gfx = &world->worldmap_gfx;
    struct inq_surface_view sprite;
    if ((!has_map || gfx->anim_count == 0u ||
         !push_scaled_ui_ani(scene, world, &gfx->anims[0], 3u, 5, full)) &&
        load_sprite(world, "graphics/ui/map/ultherst.tga", false, &sprite))
        push_full_sprite(scene, 3u, 5, sprite, full);

    char hovered_level[64] = "";
    bool hovered_unlocked = false;
    if (has_map) {
        struct inq_world_travel_target targets[64];
        size_t count = inq_world_list_travel_targets(world, targets, 64u);
        for (size_t i = 1u; i < gfx->anim_count; ++i) {
            const struct inq_ani *ani = &gfx->anims[i];
            const char *path = worldmap_pin_path(ani);
            if (!path)
                continue;
            char level[64];
            worldmap_pin_level_name(path, level, sizeof level);
            const struct inq_world_travel_target *target = worldmap_find_target(targets, count, level);
            bool unlocked = target && target->unlocked;
            struct inq_rect_i32 rect = worldmap_pin_rect(gfx, ani, vw, vh);
            bool hovered = ui_rect_contains(rect, cursor_x, cursor_y);
            if (hovered) {
                snprintf(hovered_level, sizeof hovered_level, "%s", target ? target->level_name : level);
                hovered_unlocked = unlocked;
            }

            char lock_path[512];
            bool has_lock = !unlocked && worldmap_lock_path(path, lock_path, sizeof lock_path) &&
                            load_sprite(world, lock_path, false, &sprite);
            if (has_lock || load_sprite(world, path, false, &sprite)) {
                struct inq_rgba8 tint = unlocked || has_lock
                    ? white : (struct inq_rgba8){ 115u, 105u, 95u, 165u };
                (void)inq_scene_push_sprite(scene, 3u, 10, sprite,
                                            (struct inq_rect_i32){ 0, 0, sprite.w, sprite.h }, rect,
                                            tint, false);
            }
            if (unlocked && (hovered || str_eq_ci(level, world->level_name)))
                push_worldmap_pin_border(scene, rect);
        }
    }

    struct panel_text text = { 0 };
    bool has_text = load_modal_text(&text, scene, world);
    struct inq_rect_i32 back = worldmap_back_btn_rect(world, vw, vh);
    if (!world->has_automap_back_gfx || world->automap_back_gfx.anim_count == 0u ||
        !push_scaled_ui_ani(scene, world, &world->automap_back_gfx.anims[0], 3u, 27, back))
        push_panel_fallback_button(scene, back, ui_rect_contains(back, cursor_x, cursor_y),
                                   "[BACK]", has_text ? text.font : NULL, text.atlas);

    struct inq_rect_i32 info = scale_ui_rect((const int32_t[4]){ 200, 718, 620, 42 }, vw, vh);
    (void)inq_scene_push_rect(scene, 3u, 25, info, dark);
    if (has_text) {
        const char *act = act_roman_label(inq_world_current_act(world));
        const char *current = inq_world_level_display_name(world, world->level_name);
        char line[256];
        snprintf(line, sizeof line, "%s | %s", act, current);
        push_modal_line(text, scale_ui_rect((const int32_t[4]){ 208, 720, 604, 18 }, vw, vh),
                        line, panel_gold);
        if (hovered_level[0]) {
            snprintf(line, sizeof line, "%s | %s",
                     inq_world_level_display_name(world, hovered_level),
                     hovered_unlocked ? "Unlocked" : "Locked");
            push_modal_line(text, scale_ui_rect((const int32_t[4]){ 208, 740, 604, 18 }, vw, vh),
                            line, panel_cream);
        }
    }
}

struct book_layout {
    struct inq_rect_i32 modal, title, divider, body;
    struct inq_rect_i32 buttons[3];
    const struct inq_bfi_font *font;
};

static struct book_layout book_layout(const struct inq_world *world, uint32_t vw, uint32_t vh)
{
    vw = vw ? vw : 800u;
    vh = vh ? vh : 600u;
    return (struct book_layout){
        .modal = scale_ui_rect((const int32_t[4]){ 160, 92, 704, 584 }, vw, vh),
        .title = scale_ui_rect((const int32_t[4]){ 192, 118, 640, 40 }, vw, vh),
        .divider = scale_ui_rect((const int32_t[4]){ 192, 162, 640, 1 }, vw, vh),
        .body = scale_ui_rect((const int32_t[4]){ 192, 174, 640, 424 }, vw, vh),
        .buttons = {
            scale_ui_rect((const int32_t[4]){ 192, 616, 132, 36 }, vw, vh),
            scale_ui_rect((const int32_t[4]){ 340, 616, 132, 36 }, vw, vh),
            scale_ui_rect((const int32_t[4]){ 692, 616, 140, 36 }, vw, vh)
        },
        .font = world->has_font_small ? &world->font_small :
                world->has_font_main ? &world->font_main : NULL
    };
}

static char *book_body_alloc(const struct inq_world *world)
{
    const char *body = inq_world_book_body(world);
    if (!body)
        return NULL;
    size_t cap = strlen(body) + 1u;
    char *text = malloc(cap);
    if (text)
        unescape_text_newlines(body, text, cap);
    return text;
}

static int32_t reader_line_height(const struct inq_bfi_font *font)
{
    int32_t height = font ? inq_render_measure_bfi_height(font, 0, "M") : 0;
    return height > 0 ? height : 16;
}

static int32_t reader_overflow(const struct inq_bfi_font *font, struct inq_rect_i32 rect,
                               const char *body)
{
    if (!font || !body || !*body)
        return 0;
    int64_t overflow = (int64_t)inq_render_measure_bfi_height(font, clamp_i32(rect.w), body) - rect.h;
    return overflow > 0 ? clamp_i32(overflow) : 0;
}

static int32_t reader_max_scroll(int32_t overflow, int32_t line_height)
{
    return (int32_t)(((int64_t)overflow + line_height - 1) / line_height);
}

static void push_reader_body(struct panel_text text, struct inq_rect_i32 rect, const char *body,
                             int32_t scroll, int32_t line_height, int32_t overflow,
                             struct inq_rgba8 color)
{
    if (!body)
        return;
    int64_t hidden = scroll > 0 ? (int64_t)scroll * line_height : 0;
    if (hidden > overflow)
        hidden = overflow;
    inq_render_draw_bfi_text_window(text.scene, 3u, 30, text.font, text.atlas,
                                    rect.x, clamp_i32((int64_t)rect.y - hidden), clamp_i32(rect.w),
                                    rect.y, clamp_i32((int64_t)rect.y + rect.h), body, color);
}

int32_t inq_world_book_btn_at(const struct inq_world *world, uint32_t vw, uint32_t vh,
                              int32_t x, int32_t y)
{
    if (!world || !world->book_open)
        return INQ_BOOK_BTN_NONE;
    struct book_layout layout = book_layout(world, vw, vh);
    for (int32_t i = INQ_BOOK_BTN_PREV; i <= INQ_BOOK_BTN_CLOSE; ++i) {
        if (ui_rect_contains(layout.buttons[i], x, y))
            return i;
    }
    return INQ_BOOK_BTN_NONE;
}

int32_t inq_world_book_page_lines(const struct inq_world *world, uint32_t vw, uint32_t vh)
{
    if (!world)
        return 1;
    struct book_layout layout = book_layout(world, vw, vh);
    int32_t lines = clamp_i32(layout.body.h / (uint32_t)reader_line_height(layout.font));
    return lines > 0 ? lines : 1;
}

int32_t inq_world_book_max_scroll(const struct inq_world *world, uint32_t vw, uint32_t vh)
{
    if (!world || !world->book_open)
        return 0;
    struct book_layout layout = book_layout(world, vw, vh);
    char *body = book_body_alloc(world);
    int32_t overflow = reader_overflow(layout.font, layout.body, body);
    free(body);
    return reader_max_scroll(overflow, reader_line_height(layout.font));
}

static void push_book_panel(struct inq_scene *scene, struct inq_world *world,
                            uint32_t vw, uint32_t vh)
{
    struct book_layout layout = book_layout(world, vw, vh);
    const struct inq_rgba8 ink = { 55u, 35u, 21u, 255u };
    const struct inq_rgba8 parchment = { 224u, 198u, 148u, 255u };
    (void)inq_scene_push_rect(scene, 3u, 20, layout.modal, ink);
    if (layout.modal.w > 4u && layout.modal.h > 4u) {
        struct inq_rect_i32 page = {
            clamp_i32((int64_t)layout.modal.x + 2), clamp_i32((int64_t)layout.modal.y + 2),
            layout.modal.w - 4u, layout.modal.h - 4u
        };
        (void)inq_scene_push_rect(scene, 3u, 21, page, parchment);
    }
    (void)inq_scene_push_rect(scene, 3u, 22, layout.divider, ink);

    struct panel_text text = { 0 };
    bool has_text = load_modal_text(&text, scene, world);
    int32_t scroll = world->book_scroll > 0 ? world->book_scroll : 0;
    int32_t max_scroll = 0;
    if (has_text) {
        const char *title = inq_world_book_title(world);
        if (title)
            push_modal_line(text, layout.title, title, ink);
        char *body = book_body_alloc(world);
        int32_t line_height = reader_line_height(layout.font);
        int32_t overflow = reader_overflow(layout.font, layout.body, body);
        max_scroll = reader_max_scroll(overflow, line_height);
        if (scroll > max_scroll)
            scroll = max_scroll;
        push_reader_body(text, layout.body, body, scroll, line_height, overflow, ink);
        free(body);

        int32_t page_lines = inq_world_book_page_lines(world, vw, vh);
        int64_t last_page = ((int64_t)max_scroll + page_lines - 1) / page_lines + 1;
        int64_t page = scroll == max_scroll ? last_page : (int64_t)scroll / page_lines + 1;
        char label[64];
        snprintf(label, sizeof label, "%" PRId64 " / %" PRId64, page, last_page);
        push_modal_line(text, scale_ui_rect((const int32_t[4]){ 500, 624, 172, 28 }, vw, vh),
                        label, ink);
    }
    push_panel_fallback_button(scene, layout.buttons[INQ_BOOK_BTN_PREV], scroll > 0,
                               "[PREV]", has_text ? text.font : NULL, text.atlas);
    push_panel_fallback_button(scene, layout.buttons[INQ_BOOK_BTN_NEXT], scroll < max_scroll,
                               "[NEXT]", has_text ? text.font : NULL, text.atlas);
    push_panel_fallback_button(scene, layout.buttons[INQ_BOOK_BTN_CLOSE], false,
                               "[CLOSE]", has_text ? text.font : NULL, text.atlas);
}

static char *act_banner_body_alloc(const struct inq_world *world, uint8_t act)
{
    const char *parts[3] = { 0 };
    size_t count = 0u;
    size_t cap = 1u;
    for (unsigned i = 1u; i <= 3u; ++i) {
        char key[24];
        snprintf(key, sizeof key, "Act%u_Intro_%02u", (unsigned)act, i);
        const char *part = inq_world_ui_text(world, key, NULL);
        if (!part || !*part)
            continue;
        size_t len = strlen(part);
        size_t separator = count > 0u ? 2u : 0u;
        if (cap > SIZE_MAX - separator || len > SIZE_MAX - separator - cap)
            return NULL;
        cap += separator + len;
        parts[count++] = part;
    }
    if (count == 0u) {
        parts[count++] = act_roman_label(act);
        cap += strlen(parts[0]);
    }
    char *body = malloc(cap);
    if (!body)
        return NULL;
    char *out = body;
    for (size_t i = 0u; i < count; ++i) {
        if (i > 0u) {
            *out++ = '\n';
            *out++ = '\n';
        }
        unescape_text_newlines(parts[i], out, cap - (size_t)(out - body));
        out += strlen(out);
    }
    return body;
}

static struct inq_rect_i32 act_ok_rect(const struct inq_world *world, uint32_t vw, uint32_t vh)
{
    const struct inq_lgfx *gfx = &world->act_gfx;
    const int32_t *box = world->has_act_gfx && gfx->anim_count >= 5u &&
        gfx->anims[4].box[2] > 0 && gfx->anims[4].box[3] > 0
        ? gfx->anims[4].box : (const int32_t[4]){ 830, 714, 179, 44 };
    return scale_ui_rect(box, vw, vh);
}

static struct inq_rect_i32 act_text_rect(uint32_t vw, uint32_t vh)
{
    return scale_ui_rect((const int32_t[4]){ 314, 176, 420, 412 }, vw, vh);
}

bool inq_world_act_banner_ok_at(const struct inq_world *world, uint32_t vw, uint32_t vh,
                                int32_t x, int32_t y)
{
    return world && world->act_banner != 0u &&
           ui_rect_contains(act_ok_rect(world, vw ? vw : 800u, vh ? vh : 600u), x, y);
}

int32_t inq_world_act_banner_max_scroll(const struct inq_world *world, uint32_t vw, uint32_t vh)
{
    if (!world || world->act_banner == 0u)
        return 0;
    const struct inq_bfi_font *font = world->has_font_small ? &world->font_small :
                                      world->has_font_main ? &world->font_main : NULL;
    char *body = act_banner_body_alloc(world, world->act_banner);
    struct inq_rect_i32 rect = act_text_rect(vw ? vw : 800u, vh ? vh : 600u);
    int32_t overflow = reader_overflow(font, rect, body);
    free(body);
    return reader_max_scroll(overflow, reader_line_height(font));
}

static void push_act_banner_panel(struct inq_scene *scene, struct inq_world *world,
                                  uint32_t vw, uint32_t vh)
{
    uint8_t act = world->act_banner;
    bool has_gfx = inq_world_ensure_act_gfx(world, act);
    struct inq_rect_i32 full = { 0, 0, vw, vh };
    (void)inq_scene_push_rect(scene, 3u, 0, full, (struct inq_rgba8){ 16u, 13u, 19u, 255u });
    bool has_ok = false;
    if (has_gfx) {
        const struct inq_lgfx *gfx = &world->act_gfx;
        for (size_t i = 0u; i < gfx->anim_count && i < 5u; ++i) {
            const struct inq_ani *ani = &gfx->anims[i];
            if (i == 4u)
                has_ok = push_scaled_ui_ani(scene, world, ani, 3u, 27, act_ok_rect(world, vw, vh));
            else
                push_scaled_ui_ani(scene, world, ani, 3u, 5 + (int32_t)i,
                                   i == 0u ? full : scale_ui_rect(ani->box, vw, vh));
        }
    }
    struct inq_rect_i32 card = scale_ui_rect((const int32_t[4]){ 297, 124, 453, 484 }, vw, vh);
    (void)inq_scene_push_rect(scene, 3u, 20, card, (struct inq_rgba8){ 21u, 17u, 23u, 230u });

    struct panel_text text = { 0 };
    bool has_text = load_modal_text(&text, scene, world);
    if (has_text) {
        push_modal_line(text, scale_ui_rect((const int32_t[4]){ 314, 134, 420, 34 }, vw, vh),
                        act_roman_label(act), panel_gold);
        char *allocated = act_banner_body_alloc(world, act);
        const char *body = allocated ? allocated : act_roman_label(act);
        struct inq_rect_i32 rect = act_text_rect(vw, vh);
        push_reader_body(text, rect, body, world->act_scroll, reader_line_height(text.font),
                         reader_overflow(text.font, rect, body), panel_cream);
        free(allocated);
    }
    if (!has_ok)
        push_panel_fallback_button(scene, act_ok_rect(world, vw, vh), false, "[OK]",
                                   has_text ? text.font : NULL, text.atlas);
}

static void push_fullscreen_automap_marker(struct inq_scene *scene, const struct inq_world *world,
                                           uint32_t vw, uint32_t vh, int32_t wx, int32_t wy,
                                           int32_t y_sort, uint32_t size, struct inq_rgba8 color)
{
    int32_t mx, my;
    inq_world_automap_world_to_uv(world, wx, wy, &mx, &my);
    if (mx < 0 || my < 0)
        return;

    uint32_t gx = (uint32_t)((int64_t)mx * INQ_AUTOMAP_FOG_W / 1024);
    uint32_t gy = (uint32_t)((int64_t)my * INQ_AUTOMAP_FOG_H / 768);
    if (gx >= INQ_AUTOMAP_FOG_W || gy >= INQ_AUTOMAP_FOG_H ||
        !inq_world_automap_cell_revealed(world, gx, gy))
        return;

    int32_t px = (int32_t)((int64_t)mx * vw / 1024);
    int32_t py = (int32_t)((int64_t)my * vh / 768);
    (void)inq_scene_push_rect(scene, 3u, y_sort, (struct inq_rect_i32){
        clamp_i32((int64_t)px - (int64_t)(size / 2u)),
        clamp_i32((int64_t)py - (int64_t)(size / 2u)), size, size
    }, color);
}

static void push_fullscreen_automap(struct inq_scene *scene, struct inq_world *world,
                                    uint32_t vw, uint32_t vh, int32_t cursor_x, int32_t cursor_y)
{
    inq_world_ensure_automap_ui_gfx(world);
    struct inq_rect_i32 full = { 0, 0, vw, vh };
    (void)inq_scene_push_rect(scene, 3u, 0, full, (struct inq_rgba8){ 16u, 14u, 18u, 255u });

    const struct inq_lgfx *gfx = &world->automap_gfx;
    bool has_map = world->has_automap_gfx && gfx->anim_count > 0u;
    const struct inq_ani *detail = NULL;
    struct inq_surface_view sv;
    struct inq_rect_i32 map_dst = full;
    if (has_map) {
        push_scaled_ui_ani(scene, world, &gfx->anims[0], 3u, 10, full);
        if (gfx->anim_count > 1u) {
            const struct inq_ani *ani = &gfx->anims[1];
            if (ani->enabled && ani->frame_count > 0u &&
                load_sprite(world, ani->frames[0].path, false, &sv) && sv.w > 0u && sv.h > 0u) {
                detail = ani;
                map_dst = scale_ui_rect(ani->box, vw, vh);
            }
        }
    } else {
        (void)inq_scene_push_rect(scene, 3u, 10, full,
                                  (struct inq_rgba8){ 188u, 158u, 114u, 255u });
    }

    if (detail || !has_map) {
        int64_t map_right = (int64_t)map_dst.x + map_dst.w;
        int64_t map_bottom = (int64_t)map_dst.y + map_dst.h;
        for (uint32_t gy = 0u; gy < INQ_AUTOMAP_FOG_H; ++gy) {
            int64_t top = (int64_t)gy * vh / INQ_AUTOMAP_FOG_H;
            int64_t bottom = (int64_t)(gy + 1u) * vh / INQ_AUTOMAP_FOG_H;
            if (top < map_dst.y)
                top = map_dst.y;
            if (bottom > map_bottom)
                bottom = map_bottom;
            if (top >= bottom)
                continue;

            uint32_t gx = 0u;
            while (gx < INQ_AUTOMAP_FOG_W) {
                if (!inq_world_automap_cell_revealed(world, gx, gy)) {
                    ++gx;
                    continue;
                }
                uint32_t first = gx++;
                while (gx < INQ_AUTOMAP_FOG_W && inq_world_automap_cell_revealed(world, gx, gy))
                    ++gx;

                int64_t left = (int64_t)first * vw / INQ_AUTOMAP_FOG_W;
                int64_t right = (int64_t)gx * vw / INQ_AUTOMAP_FOG_W;
                if (left < map_dst.x)
                    left = map_dst.x;
                if (right > map_right)
                    right = map_right;
                if (left >= right)
                    continue;

                struct inq_rect_i32 dst = {
                    clamp_i32(left), clamp_i32(top),
                    (uint32_t)(right - left), (uint32_t)(bottom - top)
                };
                if (detail) {
                    /* A nonempty clip keeps the source start strictly inside the sprite. */
                    uint32_t sx = (uint32_t)((uint64_t)(left - map_dst.x) * sv.w / map_dst.w);
                    uint32_t sy = (uint32_t)((uint64_t)(top - map_dst.y) * sv.h / map_dst.h);
                    uint32_t ex = (uint32_t)((uint64_t)(right - map_dst.x) * sv.w / map_dst.w);
                    uint32_t ey = (uint32_t)((uint64_t)(bottom - map_dst.y) * sv.h / map_dst.h);
                    struct inq_rect_i32 src = {
                        (int32_t)sx, (int32_t)sy, ex > sx ? ex - sx : 1u, ey > sy ? ey - sy : 1u
                    };
                    if (inq_scene_push_sprite(scene, 3u, 13, sv, src, dst, white, false))
                        inq_scene_set_last_blend(scene, map_ani_blend(detail->blend_mode));
                } else {
                    (void)inq_scene_push_rect(scene, 3u, 13, dst,
                                              (struct inq_rgba8){ 220u, 194u, 148u, 255u });
                }
            }
        }
    }

    for (size_t i = 0; i < world->object_count; ++i) {
        const struct inq_world_object *obj = &world->objects[i];
        if (obj->kind == INQ_OBJ_PORTAL || obj->kind == INQ_OBJ_WORLDMAP)
            push_fullscreen_automap_marker(scene, world, vw, vh, obj->x, obj->y, 15, 5u,
                                           (struct inq_rgba8){ 80u, 190u, 240u, 255u });
        else if (obj->kind == INQ_OBJ_CONTAINER || (obj->kind == INQ_OBJ_SCRIPT && obj->is_switch))
            push_fullscreen_automap_marker(scene, world, vw, vh, obj->x, obj->y, 15, 4u,
                                           (struct inq_rgba8){ 215u, 165u, 65u, 235u });
    }

    for (size_t i = 0; i < world->npc_count; ++i) {
        const struct inq_world_npc *npc = &world->npcs[i];
        if (!npc->dead && npc->chr_index >= 0)
            push_fullscreen_automap_marker(scene, world, vw, vh, npc->x, npc->y, 16, 4u,
                                           npc->hostile ? (struct inq_rgba8){ 215u, 55u, 55u, 255u }
                                                        : (struct inq_rgba8){ 75u, 200u, 95u, 255u });
    }

    int32_t mx, my;
    inq_world_automap_world_to_uv(world, world->player_x, world->player_y, &mx, &my);
    int32_t px = (int32_t)((int64_t)mx * vw / 1024);
    int32_t py = (int32_t)((int64_t)my * vh / 768);
    const struct inq_lgfx *player = &world->automap_player_gfx;
    bool has_marker = false;
    if (world->has_automap_player_gfx && player->anim_count > 0u && player->anims[0].frame_count > 0u) {
        const struct inq_ani *ani = &player->anims[0];
        size_t frame = (size_t)((world->tick / 15u) % ani->frame_count);
        has_marker = load_sprite(world, ani->frames[frame].path, false, &sv);
        if (has_marker) {
            struct inq_rect_i32 dst = {
                clamp_i32((int64_t)px - sv.w / 2u), clamp_i32((int64_t)py - sv.h / 2u), sv.w, sv.h
            };
            if (inq_scene_push_sprite(scene, 3u, 17, sv,
                                      (struct inq_rect_i32){ 0, 0, sv.w, sv.h }, dst, white, false))
                inq_scene_set_last_blend(scene, map_ani_blend(ani->blend_mode));
        }
    }
    if (!has_marker) {
        (void)inq_scene_push_rect(scene, 3u, 17,
                                  (struct inq_rect_i32){ clamp_i32((int64_t)px - 3),
                                                         clamp_i32((int64_t)py - 3), 6u, 6u },
                                  (struct inq_rgba8){ 235u, 195u, 70u, 255u });
        (void)inq_scene_push_rect(scene, 3u, 17,
                                  (struct inq_rect_i32){ clamp_i32((int64_t)px - 2),
                                                         clamp_i32((int64_t)py - 2), 4u, 4u },
                                  (struct inq_rgba8){ 155u, 32u, 46u, 255u });
    }

    struct inq_rect_i32 back = worldmap_back_btn_rect(world, vw, vh);
    bool hovered = ui_rect_contains(back, cursor_x, cursor_y);
    if (world->has_automap_back_gfx && world->automap_back_gfx.anim_count > 0u) {
        const struct inq_ani *ani = &world->automap_back_gfx.anims[0];
        size_t frame = find_ani_frame_ci(ani, hovered ? "lock" : "normal");
        if (push_ui_ani_frame(scene, world, ani, frame == SIZE_MAX ? 0u : frame, 3u, 20, back))
            return;
    }
    struct panel_text label = { 0 };
    bool has_text = load_modal_text(&label, scene, world);
    push_panel_fallback_button(scene, back, hovered, "[BACK]",
                               has_text ? label.font : NULL, label.atlas);
}

static void push_panel(struct inq_scene *scene, struct inq_world *world,
                       const struct inq_lgfx_node *unislots, uint32_t vw, uint32_t vh,
                       int32_t ui_screen, int32_t scroll_offset,
                       int32_t cursor_x, int32_t cursor_y)
{
    if (ui_screen == 6 && world->dlg.active) {
        push_dialogue_panel(scene, world, vw, vh);
        return;
    }
    if (ui_screen == 7) {
        push_trade_panel(scene, world, vw, vh, scroll_offset);
        return;
    }
    if (ui_screen == 8) {
        push_cutscene_panel(scene, world, vw, vh);
        return;
    }
    if (ui_screen == 9) {
        push_container_panel(scene, world, vw, vh, scroll_offset);
        return;
    }
    if (ui_screen == 10 && world->book_open) {
        push_book_panel(scene, world, vw, vh);
        return;
    }
    if (ui_screen == 11 && world->act_banner != 0u) {
        push_act_banner_panel(scene, world, vw, vh);
        return;
    }
    if (ui_screen == 3 && world->map_mode == 1u) {
        push_worldmap_panel(scene, world, vw, vh, cursor_x, cursor_y);
        return;
    }
    if (ui_screen == 3 && world->map_mode == 0u) {
        push_fullscreen_automap(scene, world, vw, vh, cursor_x, cursor_y);
        return;
    }
    static const char *const names[] = {
        "bagbg-left_uic", "journal_uic", "mapcharbg-left_uic", "stats_uic", "ssbook_uic"
    };
    struct inq_rect_i32 panel = panel_ui_rect((const int32_t[4]){ 180, 136, 656, 434 }, vw, vh);
    if (ui_screen < 1 || ui_screen > 5) {
        uint32_t w = vw > 440u ? 420u : (vw > 20u ? vw - 20u : 1u);
        uint32_t h = vh > 300u ? 280u : (vh > 20u ? vh - 20u : 1u);
        (void)inq_scene_push_rect(scene, 3u, 0,
                                  (struct inq_rect_i32){ (int32_t)((vw - w) / 2u),
                                                         (int32_t)((vh - h) / 2u), w, h },
                                  (struct inq_rgba8){ 22u, 20u, 30u, 230u });
        return;
    }

    const char *name = names[ui_screen - 1];
    const struct inq_lgfx_node *node = unislots
        ? inq_world_find_ui_child(unislots->children, unislots->child_count, name) : NULL;
    if (!node)
        node = find_panel_node(world, name);
    if (!node)
        (void)inq_scene_push_rect(scene, 3u, 0, panel, (struct inq_rgba8){ 20u, 18u, 24u, 240u });
    if (ui_screen == 4 && has_stats_layout(node))
        push_stats_lgfx_node(scene, world, node, vw, vh);
    else
        push_panel_lgfx_node(scene, world, node, 3u, 5, vw, vh, SIZE_MAX);
    if (ui_screen == 1) {
        const struct inq_lgfx_node *right = find_panel_node(world, "bagbg-right_uic");
        push_panel_lgfx_node(scene, world, right, 3u, 6, vw, vh, SIZE_MAX);
    }

    const struct inq_lgfx_node *frame = find_panel_node(world, "frame_uic");
    size_t skip = ui_screen == 4 ? 5u : SIZE_MAX;
    push_panel_lgfx_node(scene, world, frame, 3u, 20, vw, vh, skip);

    const struct inq_lgfx_node *tabs = find_panel_node(world, "framebtns_uic");
    if (tabs) {
        size_t active_anim = find_widget_anim_idx(tabs, panel_tab_widgets[ui_screen - 1]);
        for (size_t a = 0u; a < tabs->anim_count; ++a) {
            const struct inq_ani *ani = &tabs->anims[a];
            bool active = a == active_anim;
            size_t tab_frame = find_ani_frame_ci(ani, active ? "-!lock" : "-normal");
            if (tab_frame == SIZE_MAX)
                tab_frame = active ? 0u : 1u;
            push_ui_ani_frame(scene, world, ani, tab_frame, 3u, 25, panel_ui_rect(ani->box, vw, vh));
        }
    }

    if (ui_screen == 2)
        push_journal_fallback_buttons(scene, world, node, vw, vh);
    push_panel_text(scene, world, vw, vh, ui_screen, scroll_offset);
}

static void push_stealth_status_pill(struct inq_scene *scene, struct inq_world *world)
{
    const bool both = world->stealth_active && world->steal_mode;
    const uint32_t pill_w = both ? 204u : 152u;
    const char *label = both ? "STEALTH + PICKPOCKET"
        : (world->stealth_active ? "STEALTH" : "[E] PICKPOCKET");

    (void)inq_scene_push_rect(scene, 3u, 28,
                              (struct inq_rect_i32){ 11, 11, pill_w + 2u, 24u },
                              (struct inq_rgba8){ 145u, 120u, 65u, 235u });
    (void)inq_scene_push_rect(scene, 3u, 29,
                              (struct inq_rect_i32){ 12, 12, pill_w, 22u },
                              (struct inq_rgba8){ 20u, 18u, 24u, 225u });

    struct panel_text text;
    if (load_modal_text(&text, scene, world))
        push_modal_line(text, (struct inq_rect_i32){ 18, 15, pill_w - 12u, 18u },
                        label, panel_gold);
}

static void push_combat_status_badge(struct inq_scene *scene, struct inq_world *world)
{
    const int32_t y = (world->stealth_active || world->steal_mode) ? 40 : 11;
    const struct inq_rgba8 border = world->exhausted
        ? (struct inq_rgba8){ 165u, 70u, 70u, 235u }
        : (struct inq_rgba8){ 145u, 120u, 65u, 235u };
    (void)inq_scene_push_rect(scene, 3u, 28,
                              (struct inq_rect_i32){ 11, y, 228u, 24u }, border);
    (void)inq_scene_push_rect(scene, 3u, 29,
                              (struct inq_rect_i32){ 12, y + 1, 226u, 22u },
                              (struct inq_rgba8){ 20u, 18u, 24u, 225u });

    struct panel_text text;
    if (!load_modal_text(&text, scene, world))
        return;

    char line[64];
    snprintf(line, sizeof line, "%s%s%s%s%s%s",
             inq_world_combat_stance_label(world->combat_stance),
             world->run_mode ? " [RUN]" : "",
             world->attack_mode ? " [ATK]" : "",
             world->exhausted ? " [EXH]" : "",
             world->defense_skill_ticks > 0u ? " [DEF]" : "",
             world->divine_strike_ticks > 0u ? " [STR]" : "");
    push_modal_line(text, (struct inq_rect_i32){ 18, y + 4, 212u, 18u }, line, panel_gold);
}

static void push_party_status_panel(struct inq_scene *scene, struct inq_world *world,
                                    uint32_t vw)
{
    size_t members[4];
    size_t mcount = 0u;
    size_t total = inq_world_party_count(world);
    for (size_t i = 0u; i < world->npc_count && mcount < 4u && mcount < total; ++i) {
        if (inq_world_is_party_member(world, i))
            members[mcount++] = i;
    }

    size_t rows = 1u + mcount;
    uint32_t card_w = 228u, card_h = (uint32_t)(10u + rows * 16u);
    int32_t card_x = vw > card_w + 12u ? (int32_t)(vw - card_w - 12u) : 12;
    int32_t card_y = 12;
    (void)inq_scene_push_rect(scene, 3u, 28,
                              (struct inq_rect_i32){ card_x - 1, card_y - 1, card_w + 2u, card_h + 2u },
                              (struct inq_rgba8){ 145u, 120u, 65u, 235u });
    (void)inq_scene_push_rect(scene, 3u, 29,
                              (struct inq_rect_i32){ card_x, card_y, card_w, card_h },
                              (struct inq_rgba8){ 20u, 18u, 24u, 225u });

    struct panel_text text;
    if (!load_modal_text(&text, scene, world))
        return;

    static const char *const stances[] = { "Charge", "Hold", "Stay", "Attack", "Help" };
    const char *stance = world->party_stance <= INQ_PARTY_STANCE_HELP_ME
        ? stances[world->party_stance] : stances[INQ_PARTY_STANCE_CHARGE];
    char line[64];
    snprintf(line, sizeof line, "PARTY: %s [D:%s]", stance,
             world->party_forbid_potion ? "NoPot" : "Pot");
    push_modal_line(text, (struct inq_rect_i32){ card_x + 8, card_y + 4, card_w - 16u, 16u },
                    line, panel_gold);

    for (size_t k = 0u; k < mcount; ++k) {
        const struct inq_world_npc *npc = &world->npcs[members[k]];
        const char *name = npc->vis_name[0] ? npc->vis_name : npc->id;
        struct inq_rgba8 color = panel_cream;
        if (npc->dead) {
            snprintf(line, sizeof line, "%.14s [DEAD]", name);
            color = (struct inq_rgba8){ 205u, 95u, 95u, 255u };
        } else if (npc->is_summon) {
            snprintf(line, sizeof line, "%.14s %" PRId32 "/%" PRId32 " %us",
                     name, npc->hp, npc->max_hp, (unsigned)((npc->summon_ticks + 29u) / 30u));
            color = (struct inq_rgba8){ 145u, 205u, 245u, 255u };
        } else {
            snprintf(line, sizeof line, "%.14s %" PRId32 "/%" PRId32,
                     name, npc->hp, npc->max_hp);
        }
        int32_t y = card_y + 4 + (int32_t)(k + 1u) * 16;
        push_modal_line(text, (struct inq_rect_i32){ card_x + 8, y, card_w - 16u, 16u },
                        line, color);
    }
}

void inq_world_render_scene(struct inq_scene *scene, struct inq_world *world,
                            uint32_t vw, uint32_t vh, int32_t cursor_x, int32_t cursor_y,
                            int32_t ui_screen, bool paused, int32_t scroll_offset,
                            inq_world_overlay_fn overlay_fn, void *overlay_ctx)
{
    vw = vw ? vw : 800u;
    vh = vh ? vh : 600u;
    inq_scene_init(scene, (struct inq_rgba8){ 12u, 10u, 14u, 255u });
    if (!world)
        return;
    inq_img_cache_begin_frame(world->img_cache);

    struct inq_surface_view cursor;
    if (load_sprite(world, "graphics/ui/cursor/default/default_pri.tga", false, &cursor)) {
        push_full_sprite(scene, 4u, 0, cursor,
                         (struct inq_rect_i32){ cursor_x, cursor_y, cursor.w, cursor.h });
    } else {
        (void)inq_scene_push_rect(scene, 4u, 0,
                                  (struct inq_rect_i32){ cursor_x, cursor_y, 10u, 10u },
                                  (struct inq_rgba8){ 240u, 240u, 250u, 255u });
    }

    if (overlay_fn && ui_screen != 7 && ui_screen != 8 && ui_screen != 9 &&
        ui_screen != 10 && ui_screen != 11 &&
        !(ui_screen == 3 && world->map_mode == 1u))
        overlay_fn(scene, overlay_ctx);
    if (ui_screen == 0 && (world->stealth_active || world->steal_mode))
        push_stealth_status_pill(scene, world);
    if (ui_screen == 0 && (world->combat_stance != 0u || world->run_mode ||
                          world->attack_mode || world->exhausted ||
                          world->defense_skill_ticks > 0u || world->divine_strike_ticks > 0u))
        push_combat_status_badge(scene, world);
    if (ui_screen == 0 && (inq_world_party_count(world) > 0u ||
                          world->party_stance != INQ_PARTY_STANCE_CHARGE ||
                          world->party_forbid_potion))
        push_party_status_panel(scene, world, vw);
    if (ui_screen != 0 || (paused && !overlay_fn)) {
        const struct inq_lgfx_node *unislots =
            inq_world_find_ui_child(world->ui_gfx.children, world->ui_gfx.child_count, "unislots_uic");
        push_panel(scene, world, unislots, vw, vh, ui_screen, scroll_offset,
                   cursor_x, cursor_y);
    }

    if (ui_screen == 8 || (ui_screen == 11 && world->act_banner != 0u) ||
        (ui_screen == 3 && world->map_mode == 1u))
        return;
    if (ui_screen != 7 && ui_screen != 9 && !(ui_screen == 10 && world->book_open)) {
        const struct inq_lgfx_node *main = inq_world_main_hud(world);
        if (main)
            push_hud(scene, world, main, vw, vh);
    }

    push_actors(scene, world, vw, vh);
    push_level(scene, world, vw, vh);
}

static struct inq_rect_i32 touch_btn_rect(uint32_t vw, uint32_t vh, int btn)
{
    vw = vw ? vw : INQ_RENDER_DEFAULT_W;
    (void)vh;
    int32_t x0 = vw > 282u ? clamp_i32((int64_t)vw - 282) : 0;
    int32_t offset = (btn - INQ_TOUCH_BTN_CAST) * 46;
    return (struct inq_rect_i32){ clamp_i32((int64_t)x0 + offset), 6, 44u, 28u };
}

int32_t inq_world_touch_btn_at(uint32_t vw, uint32_t vh, int32_t x, int32_t y)
{
    vw = vw ? vw : INQ_RENDER_DEFAULT_W;
    vh = vh ? vh : INQ_RENDER_DEFAULT_H;
    for (int btn = INQ_TOUCH_BTN_CAST; btn <= INQ_TOUCH_BTN_MENU; ++btn)
        if (ui_rect_contains(touch_btn_rect(vw, vh, btn), x, y))
            return (int32_t)btn;
    return INQ_TOUCH_BTN_NONE;
}

int32_t inq_world_inv_drop_zone_at(const struct inq_world *world, uint32_t vw, uint32_t vh,
                                   int32_t x, int32_t y)
{
    if (!world)
        return 0;
    vw = vw ? vw : INQ_RENDER_DEFAULT_W;
    vh = vh ? vh : INQ_RENDER_DEFAULT_H;
    struct inq_rect_i32 left = panel_text_column(vw, vh, false);
    struct inq_rect_i32 right = panel_text_column(vw, vh, true);
    int32_t bottom = panel_text_bottom(vw, vh);
    left.h = bottom > left.y ? (uint32_t)(bottom - left.y) : 0u;
    right.h = bottom > right.y ? (uint32_t)(bottom - right.y) : 0u;
    if (ui_rect_contains(left, x, y))
        return 1;
    return ui_rect_contains(right, x, y) ? 2 : 0;
}

int32_t inq_world_modal_column_at(const struct inq_world *world, uint32_t vw, uint32_t vh,
                                  int32_t x, int32_t y)
{
    if (!world)
        return 0;
    struct trade_layout layout = trade_layout(world, vw, vh);
    if (ui_rect_contains(layout.columns[0], x, y))
        return 1;
    return ui_rect_contains(layout.columns[1], x, y) ? 2 : 0;
}

bool inq_world_worldmap_pin_center(struct inq_world *world, uint32_t vw, uint32_t vh,
                                  const char *level_name, int32_t *out_x, int32_t *out_y)
{
    if (!world || !level_name || !level_name[0] || !inq_world_ensure_worldmap_gfx(world))
        return false;
    vw = vw ? vw : INQ_RENDER_DEFAULT_W;
    vh = vh ? vh : INQ_RENDER_DEFAULT_H;

    const struct inq_lgfx *gfx = &world->worldmap_gfx;
    for (size_t i = 1u; i < gfx->anim_count; ++i) {
        const struct inq_ani *ani = &gfx->anims[i];
        const char *path = worldmap_pin_path(ani);
        if (!path)
            continue;
        char level[64];
        worldmap_pin_level_name(path, level, sizeof level);
        if (!str_eq_ci(level, level_name))
            continue;

        struct inq_rect_i32 rect = worldmap_pin_rect(gfx, ani, vw, vh);
        if (out_x)
            *out_x = clamp_i32((int64_t)rect.x + rect.w / 2u);
        if (out_y)
            *out_y = clamp_i32((int64_t)rect.y + rect.h / 2u);
        return true;
    }
    return false;
}

struct panel_focus_metrics {
    struct inq_rect_i32 column;
    int32_t bottom;
    int32_t step;
    size_t first_row;
    size_t count;
};

static size_t panel_focus_metrics(const struct inq_world *world, uint32_t vw, uint32_t vh,
                                  int32_t ui_screen, bool right,
                                  struct panel_focus_metrics *metrics)
{
    switch (ui_screen) {
    case 1:
        metrics->first_row = right ? 1u : 2u;
        metrics->count = right ? INQ_EQUIP_COUNT : world->inventory_count;
        break;
    case 4:
        if (!right)
            return 5u;
        metrics->first_row = 0u;
        metrics->count = inq_world_char_skill_count(world);
        break;
    case 5:
        if (right)
            return 0u;
        metrics->first_row = 1u;
        metrics->count = world->spellbook_tab >= 1u && world->spellbook_tab <= INQ_MAGIC_SCHOOL_COUNT
            ? 10u : INQ_WORLD_CLASS_SPELLS;
        break;
    default:
        return 0u;
    }

    metrics->step = panel_font_step(world);
    if (ui_screen == 4) {
        const struct inq_lgfx_node *stats_node = find_stats_node(world);
        if (!has_stats_layout(stats_node))
            stats_node = NULL;
        if (stats_node) {
            struct inq_rect_i32 row0 = skill_row_subrect(stats_node, 0u, 0, 0, 227, CHAR_SKILL_PITCH, vw, vh);
            metrics->step = row0.h > 0u ? (int32_t)row0.h : 1;
        }
        metrics->column = skill_list_box(stats_node, vw, vh, metrics->step);
        metrics->bottom = clamp_i32((int64_t)metrics->column.y + metrics->column.h);
        if (stats_node)
            return visible_char_skill_rows(stats_node, metrics->count);
    } else {
        metrics->column = panel_text_column(vw, vh, right);
        metrics->bottom = panel_text_bottom(vw, vh);
    }
    return panel_visible_rows(metrics->column, metrics->bottom, metrics->step,
                              metrics->first_row, metrics->count);
}

size_t inq_world_panel_visible_rows(const struct inq_world *world, uint32_t vw, uint32_t vh,
                                    int32_t ui_screen, int32_t focus_col)
{
    if (!world || (focus_col != 0 && focus_col != 1))
        return 0u;
    vw = vw ? vw : INQ_RENDER_DEFAULT_W;
    vh = vh ? vh : INQ_RENDER_DEFAULT_H;

    if (ui_screen == 7)
        return inq_world_trade_visible_rows(world, vw, vh);
    if (ui_screen == 9)
        return inq_world_container_visible_rows(world, vw, vh);

    struct panel_focus_metrics metrics;
    return panel_focus_metrics(world, vw, vh, ui_screen, focus_col == 1, &metrics);
}

static struct inq_rect_i32 input_focus_rect(const struct inq_world *world, uint32_t vw,
                                           uint32_t vh, const struct inq_world_ui_focus *focus)
{
    const struct inq_rect_i32 empty = { 0 };
    if (focus->focus_row < 0 || (focus->focus_col != 0 && focus->focus_col != 1))
        return empty;
    bool right = focus->focus_col == 1;
    size_t row = (size_t)focus->focus_row;
    int32_t scroll = focus->scroll_offset;
    if (focus->ui_screen == 7 || focus->ui_screen == 9) {
        struct trade_layout layout = trade_layout(world, vw, vh);
        struct inq_rect_i32 rect = layout.columns[right];
        size_t count = right ? world->inventory_count :
            focus->ui_screen == 7 ? inq_world_trade_stock_count(world) :
                                   inq_world_container_item_count(world);
        size_t start = trade_start(scroll, count);
        size_t visible = rect.h / layout.row_height;
        if (row < start || row >= count || row - start >= visible)
            return empty;
        rect.y = clamp_i32((int64_t)rect.y + (int64_t)(row - start) * layout.row_height);
        rect.h = layout.row_height;
        return rect;
    }

    if (focus->ui_screen == 4 && !right) {
        if (row >= 5u)
            return empty;
        const struct inq_lgfx_node *stats_node = find_stats_node(world);
        if (has_stats_layout(stats_node))
            return panel_widget_rect(stats_node, stat_up_widgets[row],
                                  (const int32_t[4]){ 0 }, vw, vh);
        return panel_row_rect(panel_text_column(vw, vh, true), panel_text_bottom(vw, vh),
                              panel_font_step(world), 2u + row);
    }

    struct panel_focus_metrics metrics;
    size_t visible = panel_focus_metrics(world, vw, vh, focus->ui_screen, right, &metrics);
    if (visible == 0u)
        return empty;
    size_t start = panel_clamped_scroll(panel_scroll_row(scroll), metrics.count, visible);
    if (row < start || row >= metrics.count || row - start >= visible)
        return empty;
    return panel_row_rect(metrics.column, metrics.bottom, metrics.step,
                          metrics.first_row + row - start);
}

static void push_input_outline(struct inq_scene *scene, struct inq_rect_i32 rect, int32_t z)
{
    if (rect.w == 0u || rect.h == 0u)
        return;
    uint32_t w = rect.w < 2u ? rect.w : 2u;
    uint32_t h = rect.h < 2u ? rect.h : 2u;
    int32_t right = clamp_i32((int64_t)rect.x + rect.w - w);
    int32_t bottom = clamp_i32((int64_t)rect.y + rect.h - h);
    const struct inq_rect_i32 edges[] = {
        { rect.x, rect.y, rect.w, h }, { rect.x, bottom, rect.w, h },
        { rect.x, rect.y, w, rect.h }, { right, rect.y, w, rect.h }
    };
    for (size_t i = 0u; i < sizeof edges / sizeof edges[0]; ++i)
        (void)inq_scene_push_rect(scene, 3u, z, edges[i], panel_gold);
}

static const char *input_prompt(const struct inq_world *world,
                                const struct inq_world_ui_focus *focus)
{
    switch (focus->ui_screen) {
    case 1: return "[A] Use / Equip  [B] Close  [X] Book / Mode";
    case 2: return "[A] Page down  [B] Close  [X] Page up";
    case 3: return world->map_mode == 1u
                       ? "[A] Travel  [B] Local map  [X] Next target"
                       : "[A] World map  [B] Close  [X] World map";
    case 4: return "[A] Upgrade  [B] Close  [X] Change column";
    case 5: return (world->spellbook_tab >= 1u &&
                    world->spellbook_tab <= INQ_MAGIC_SCHOOL_COUNT)
                       ? "[A] Select spell  [B] Close  [X] Train school"
                       : "[A] Select spell  [B] Close  [Left/Right] School";
    case 6: return "[A] Choose  [B] Close  [X] Choose";
    case 7: return "[A] Trade  [B] Close  [X] Change mode";
    case 8: return "[A] Skip  [B] Skip  [X] Pause / Play";
    case 9: return "[A] Take / Store  [B] Close  [X] Take all";
    case 10: return "[A] Close  [B] Close  [X] Next page";
    case 11: return "[A] Continue  [B] Close  [X] Continue";
    default: return "[A] Select  [B] Back  [X] Action";
    }
}

static int32_t input_drag_axis(int32_t pos, uint32_t limit)
{
    if (pos < 0)
        return 0;
    return (uint32_t)pos > limit ? (int32_t)limit : pos;
}

void inq_world_render_input_overlay(struct inq_scene *scene, struct inq_world *world,
                                     uint32_t vw, uint32_t vh,
                                     const struct inq_world_ui_focus *focus)
{
    if (!scene || !world || !focus ||
        (!focus->controller_active && !focus->touch_active && !focus->drag_active))
        return;

    vw = vw ? vw : INQ_RENDER_DEFAULT_W;
    vh = vh ? vh : INQ_RENDER_DEFAULT_H;
    bool show_touch = focus->touch_active && focus->ui_screen == 0;
    bool show_prompt = focus->controller_active && focus->ui_screen != 0;
    bool has_drag_label = focus->drag_active && focus->drag_label[0];
    struct panel_text text = { 0 };
    bool has_text = (show_touch || show_prompt || has_drag_label) &&
                    load_modal_text(&text, scene, world);

    if (show_touch) {
        static const char *const labels[] = { "CAST", "MAP", "SPEL", "RUN", "STNC", "MENU" };
        const bool active[] = { false, false, false, world->run_mode,
                                world->combat_stance != 0u, false };
        for (int btn = INQ_TOUCH_BTN_CAST; btn <= INQ_TOUCH_BTN_MENU; ++btn) {
            int i = btn - INQ_TOUCH_BTN_CAST;
            push_panel_fallback_button_at(scene, touch_btn_rect(vw, vh, btn), 56, active[i],
                                          labels[i], has_text ? text.font : NULL, text.atlas);
        }
    }

    if (focus->controller_active)
        push_input_outline(scene, input_focus_rect(world, vw, vh, focus), 57);

    const struct inq_rgba8 dark = { 20u, 18u, 24u, 220u };
    if (show_prompt) {
        struct inq_rect_i32 bar = { 8, vh > 24u ? clamp_i32((int64_t)vh - 24) : 0,
                                    vw > 16u ? vw - 16u : vw, 18u };
        (void)inq_scene_push_rect(scene, 3u, 58, bar, dark);
        if (has_text && bar.w > 8u)
            (void)inq_render_draw_bfi_text_clipped(
                scene, 3u, 59, text.font, text.atlas, bar.x + 4, bar.y,
                clamp_i32(bar.w - 8u), clamp_i32((int64_t)bar.y + bar.h),
                input_prompt(world, focus), panel_cream);
    }

    if (focus->drag_active) {
        struct inq_rect_i32 ghost = { 0, 0, has_drag_label ? 140u : 16u,
                                            has_drag_label ? 20u : 16u };
        if (ghost.w > vw)
            ghost.w = vw;
        if (ghost.h > vh)
            ghost.h = vh;
        ghost.x = input_drag_axis(focus->drag_x, vw - ghost.w);
        ghost.y = input_drag_axis(focus->drag_y, vh - ghost.h);
        (void)inq_scene_push_rect(scene, 3u, 60, ghost, dark);
        push_input_outline(scene, ghost, 60);
        if (has_drag_label && has_text && ghost.w > 8u && ghost.h > 4u)
            (void)inq_render_draw_bfi_text_clipped(
                scene, 3u, 60, text.font, text.atlas, clamp_i32((int64_t)ghost.x + 4),
                clamp_i32((int64_t)ghost.y + 2), clamp_i32(ghost.w - 8u),
                clamp_i32((int64_t)ghost.y + ghost.h - 2), focus->drag_label, panel_cream);
    }
}
