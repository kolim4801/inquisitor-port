/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "ui/world_render.h"
#include "ui/hud_qol.h"

#include "core/core.h"
#include "endgame/endgame.h"
#include "render/render.h"
#include "sim/world.h"
#include "vfs/vfs.h"

#include <inttypes.h>
#include <limits.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static uint64_t prewarm_now_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0u;
    return (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
}

static const struct inq_rgba8 white = { 255u, 255u, 255u, 255u };

static int32_t clamp_i32(int64_t v)
{
    if (v < INT32_MIN)
        return INT32_MIN;
    if (v > INT32_MAX)
        return INT32_MAX;
    return (int32_t)v;
}

static inline int32_t render_lerp_i32(int32_t prev, int32_t cur, uint32_t alpha_q16)
{
    if (alpha_q16 >= 65536u || prev == cur)
        return cur;

    int64_t delta = (int64_t)cur - (int64_t)prev;
    return (int32_t)((int64_t)prev + (delta * (int64_t)alpha_q16) / 65536);
}

static double render_lerp_f(int32_t prev, int32_t cur, uint32_t alpha_q16)
{
    return alpha_q16 >= 65536u ? (double)cur :
        (double)prev + ((double)cur - (double)prev) * ((double)alpha_q16 / 65536.0);
}

static double world_render_tick_f(const struct inq_world *w)
{
    double t = (double)w->tick;
    if (w->interp_valid && w->render_alpha_q16 < 65536u && w->tick > 0u)
        t += (double)w->render_alpha_q16 / 65536.0 - 1.0;
    return t;
}

static int32_t shake_offset(const struct inq_world *w, unsigned shift)
{
    if (!w->combat_feedback_enabled || w->cam_shake_s <= 0.0f) return 0;
    float magnitude = fminf(fmaxf(w->cam_shake_mag, 0.0f), 8.0f);
    float decay = fminf(w->cam_shake_s / 0.12f, 1.0f);
    float env = decay * decay;
    float phase = w->cam_shake_s * 75.0f + (float)w->cam_shake_seq * 1.618f +
                  (float)shift * 1.570796327f;
    return (int32_t)(sinf(phase) * magnitude * env);
}

static void world_render_cam_f(const struct inq_world *w, double *x, double *y)
{
    inq_world_render_cam_f(w, x, y);
    *x += shake_offset(w, 0);
    *y += shake_offset(w, 3);
}

static inline int32_t world_render_cam_x(const struct inq_world *w)
{
    if (w->world_subpan_enabled && w->smooth_camera_enabled && w->smooth_cam_valid)
        return (int32_t)floor(w->smooth_cam_x) + shake_offset(w, 0);
    int32_t cx, cy;
    inq_world_render_cam(w, &cx, &cy);
    return cx + shake_offset(w, 0);
}

static inline int32_t world_render_cam_y(const struct inq_world *w)
{
    if (w->world_subpan_enabled && w->smooth_camera_enabled && w->smooth_cam_valid)
        return (int32_t)floor(w->smooth_cam_y) + shake_offset(w, 3);
    int32_t cx, cy;
    inq_world_render_cam(w, &cx, &cy);
    return cy + shake_offset(w, 3);
}

static inline int32_t world_render_player_x(const struct inq_world *w)
{
    if (!w->interp_valid || w->render_alpha_q16 >= 65536u)
        return w->player_x;
    return render_lerp_i32(w->prev_player_x, w->player_x, w->render_alpha_q16);
}

static inline int32_t world_render_player_y(const struct inq_world *w)
{
    if (!w->interp_valid || w->render_alpha_q16 >= 65536u)
        return w->player_y;
    return render_lerp_i32(w->prev_player_y, w->player_y, w->render_alpha_q16);
}

static inline int32_t world_render_npc_x(const struct inq_world *w, size_t idx)
{
    if (idx >= INQ_WORLD_MAX_NPCS)
        return 0;
    if (!w->interp_valid || w->render_alpha_q16 >= 65536u)
        return w->npcs[idx].x;
    return render_lerp_i32(w->prev_npc_x[idx], w->npcs[idx].x, w->render_alpha_q16);
}

static inline int32_t world_render_npc_y(const struct inq_world *w, size_t idx)
{
    if (idx >= INQ_WORLD_MAX_NPCS)
        return 0;
    if (!w->interp_valid || w->render_alpha_q16 >= 65536u)
        return w->npcs[idx].y;
    return render_lerp_i32(w->prev_npc_y[idx], w->npcs[idx].y, w->render_alpha_q16);
}

static inline int32_t world_render_proj_x(const struct inq_world *w, size_t idx)
{
    if (idx >= INQ_WORLD_MAX_PROJS)
        return 0;
    if (!w->interp_valid || w->render_alpha_q16 >= 65536u || !w->prev_proj_active[idx])
        return w->projs[idx].x;
    return render_lerp_i32(w->prev_proj_x[idx], w->projs[idx].x, w->render_alpha_q16);
}

static inline int32_t world_render_proj_y(const struct inq_world *w, size_t idx)
{
    if (idx >= INQ_WORLD_MAX_PROJS)
        return 0;
    if (!w->interp_valid || w->render_alpha_q16 >= 65536u || !w->prev_proj_active[idx])
        return w->projs[idx].y;
    return render_lerp_i32(w->prev_proj_y[idx], w->projs[idx].y, w->render_alpha_q16);
}

static bool load_sprite(struct inq_world *world, const char *path, bool luma_alpha,
                        struct inq_surface_view *sv)
{
    return path && path[0] &&
           inq_render_cache_load_vfs(world->img_cache, world->vfs, path,
                                     luma_alpha, sv) == INQ_FMT_OK;
}

static bool load_ani_frame_sprite(struct inq_world *world, const struct inq_ani_frame *frame,
                                  struct inq_surface_view *out)
{
    if (!world || !frame || !out)
        return false;
    if (frame->cache_key != 0u && frame->path_len > 0u)
        return inq_render_cache_load_vfs_keyed(world->img_cache, world->vfs, frame->path,
                                               frame->path_len, frame->cache_key, false,
                                               out) == INQ_FMT_OK;
    return load_sprite(world, frame->path, false, out);
}

static void push_full_sprite(struct inq_scene *scene, uint8_t layer, int32_t y_sort,
                             struct inq_surface_view sv, struct inq_rect_i32 dst)
{
    inq_scene_push_sprite(scene, layer, y_sort, sv,
                          (struct inq_rect_i32){ 0, 0, sv.w, sv.h }, dst, white, false);
}

static enum inq_blend_mode map_ani_blend(uint8_t mode, uint8_t flags)
{
    if (flags == 0xc8u) return INQ_BLEND_LIGHTMAP_ADD;
    switch (mode) {
    case 0x41u: return INQ_BLEND_SHADOW_MUL;
    case 0x42u: return INQ_BLEND_SCREEN;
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

static bool quad_visible(const int64_t corners[8], int64_t vw, int64_t vh)
{
    int64_t min_x = INT64_MAX, max_x = INT64_MIN;
    int64_t min_y = INT64_MAX, max_y = INT64_MIN;
    for (size_t k = 0; k < 8u; k += 2u) {
        if (corners[k] < min_x) min_x = corners[k];
        if (corners[k] > max_x) max_x = corners[k];
        if (corners[k + 1u] < min_y) min_y = corners[k + 1u];
        if (corners[k + 1u] > max_y) max_y = corners[k + 1u];
    }
    return max_x >= 0 && min_x < vw && max_y >= 0 && min_y < vh &&
           min_x >= INT32_MIN && max_x <= INT32_MAX &&
           min_y >= INT32_MIN && max_y <= INT32_MAX;
}

static void eval_fx_corner_colors(const struct inq_ani *ani, const struct inq_world *world,
                                  size_t fx_idx, bool interp_fx, struct inq_rgba8 cc[4])
{
    const uint8_t (*colors)[4] = ani->fx_corner_rgba;
    if (ani->fx_keyframes && ani->fx_keyframe_count > 0u) {
        if (fx_idx >= ani->fx_keyframe_count)
            fx_idx = 0u;
        colors = (const uint8_t (*)[4])ani->fx_keyframes[fx_idx].corner_rgba;
        if (interp_fx && ani->fx_keyframe_count > 1u && world &&
            world->fx_interp_enabled && world->interp_valid && world->tick > 0u) {
            uint64_t total_ms = 0u;
            for (size_t k = 0; k < ani->fx_keyframe_count; ++k) {
                uint64_t d = ani->fx_keyframes[k].delay_ms > 0u ? ani->fx_keyframes[k].delay_ms : 132u;
                if (d > UINT64_MAX - total_ms) {
                    total_ms = UINT64_MAX;
                    break;
                }
                total_ms += d;
            }
            uint64_t prev_tick = world->tick - 1u;
            uint64_t wrapped = prev_tick % total_ms;
            uint64_t base_ms = wrapped <= UINT64_MAX / 33u ? (wrapped * 33u) % total_ms : wrapped;
            uint32_t alpha_q16 = world->render_alpha_q16 > 65536u ? 65536u : world->render_alpha_q16;
            double elapsed_f = fmod((double)base_ms + (double)alpha_q16 / 65536.0 * 33.0,
                                    (double)total_ms);
            size_t k0 = 0u;
            for (; k0 + 1u < ani->fx_keyframe_count; ++k0) {
                double d = ani->fx_keyframes[k0].delay_ms > 0u ? ani->fx_keyframes[k0].delay_ms : 132u;
                if (elapsed_f < d)
                    break;
                elapsed_f -= d;
            }
            size_t k1 = (k0 + 1u) % ani->fx_keyframe_count;
            double d0 = ani->fx_keyframes[k0].delay_ms > 0u ? ani->fx_keyframes[k0].delay_ms : 132u;
            double frac = elapsed_f / d0;
            if (frac < 0.0) frac = 0.0;
            if (frac > 1.0) frac = 1.0;
            for (size_t k = 0; k < 4u; ++k) {
                uint8_t rgba[4];
                for (size_t c = 0; c < 4u; ++c) {
                    double c0 = ani->fx_keyframes[k0].corner_rgba[k][c];
                    double c1 = ani->fx_keyframes[k1].corner_rgba[k][c];
                    rgba[c] = (uint8_t)lround(c0 + (c1 - c0) * frac);
                }
                cc[k] = (struct inq_rgba8){ rgba[0], rgba[1], rgba[2], rgba[3] };
            }
            return;
        }
    }
    for (size_t k = 0; k < 4u; ++k)
        cc[k] = (struct inq_rgba8){ colors[k][0], colors[k][1], colors[k][2], colors[k][3] };
}

static void push_ani_frame(struct inq_scene *scene, struct inq_world *world,
                           uint8_t layer, int32_t y_sort, const struct inq_ani *ani,
                           size_t fidx, size_t fx_idx, bool interp_fx, int64_t off_x, int64_t off_y,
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
    if (!load_ani_frame_sprite(world, frame, &sv))
        return;

    int64_t w = bw > 0 ? bw : sv.w;
    int64_t h = bh > 0 ? bh : sv.h;
    struct inq_rgba8 cc[4] = { white, white, white, white };
    bool cc_uniform = true;
    if (ani->has_fx_color) {
        eval_fx_corner_colors(ani, world, fx_idx, interp_fx, cc);
        for (size_t k = 0; k < 4u; ++k) {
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
        inq_scene_set_last_blend(scene, map_ani_blend(ani->blend_mode, ani->blend_flags));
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
    push_ani_frame(scene, world, layer, y_sort, ani, fidx, 0u, false, off_x, off_y, vw, vh);
}

static bool player_inside(const struct inq_world *world, const int32_t rect[4],
                          int64_t right, int64_t bottom)
{
    return world->player_x >= rect[0] && world->player_x <= right &&
           world->player_y >= rect[1] && world->player_y <= bottom;
}

struct world_view_bounds {
    int64_t min_x, min_y, max_x, max_y;
};

static bool overlaps_view(struct world_view_bounds view, const int32_t rect[4],
                          int64_t right, int64_t bottom)
{
    return right >= view.min_x && rect[0] <= view.max_x &&
           bottom >= view.min_y && rect[1] <= view.max_y;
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

static void select_level_children_in_view(const struct inq_world *world,
                                          const struct inq_lgfx_node *children, size_t count,
                                          bool is_root_level, struct world_view_bounds view,
                                          bool *active)
{
    if (is_root_level) {
        const struct inq_lgfx *gfx = &world->level_gfx;
        if (count > 0u && (gfx->anim_count == 0u || is_bg_child_name(children[0].name)))
            active[0] = true;

        for (size_t z = 0; z < gfx->zone_count; ++z) {
            const struct inq_lgfx_zone *zone = &gfx->zones[z];
            const int32_t *rect = zone->rect;
            if (!player_inside(world, rect, rect[2], rect[3]) &&
                !overlaps_view(view, rect, rect[2], rect[3]))
                continue;
            for (size_t i = 0; i < zone->layer_id_count; ++i) {
                uint32_t lid = zone->layer_ids[i];
                if (lid >= 1u && (size_t)(lid - 1u) < count)
                    active[lid - 1u] = true;
            }
        }
        if (gfx->zone_count == 0u) {
            for (size_t c = 1u; c < count; ++c) {
                const int32_t *rect = children[c].rect;
                active[c] = overlaps_view(view, rect, (int64_t)rect[0] + rect[2],
                                          (int64_t)rect[1] + rect[3]);
            }
        }
    } else {
        for (size_t c = 0; c < count; ++c) {
            const int32_t *rect = children[c].rect;
            active[c] = overlaps_view(view, rect, (int64_t)rect[0] + rect[2],
                                      (int64_t)rect[1] + rect[3]);
        }
    }

    for (size_t c = 0; c < count; ++c) {
        const struct inq_lgfx_node *node = &children[c];
        size_t len = strlen(node->name);
        if (len < 3u || strcmp(node->name + len - 3u, " in") != 0)
            continue;
        size_t prefix = len - 3u;
        const int32_t *rect = node->rect;
        bool inside = player_inside(world, rect, (int64_t)rect[0] + rect[2],
                                    (int64_t)rect[1] + rect[3]);
        for (size_t other = 0; other < count; ++other) {
            const char *name = children[other].name;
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
        if (!classify_muc_lgfx_node(children[c].name, &grp, &dev))
            continue;
        if (dev == 0u)
            active[c] = active[c] && (grp != active_group);
        else
            active[c] = active[c] && (dev == active_dev);
    }
}

static void select_level_children(const struct inq_world *world,
                                  const struct inq_lgfx_node *children, size_t count,
                                  bool is_root_level, uint32_t vw, uint32_t vh, bool *active)
{
    int64_t cam_x = world_render_cam_x(world);
    int64_t cam_y = world_render_cam_y(world);
    struct world_view_bounds view = { cam_x, cam_y, cam_x + vw, cam_y + vh };
    select_level_children_in_view(world, children, count, is_root_level, view, active);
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

static bool widget_references_anim(const struct inq_lgfx_widget *widget, size_t anim_idx)
{
    if (!widget->anim_indices || widget->anim_index_count == 0u)
        return false;
    const uint32_t *indices = widget->anim_indices;
    if (widget->anim_index_count == 5u)
        return anim_idx == indices[0] || anim_idx == indices[1];
    if (widget->anim_index_count == 10u)
        return anim_idx == indices[0] || anim_idx == indices[1] ||
               anim_idx == indices[2] || anim_idx == indices[4];
    return anim_idx == indices[0];
}

static void object_anim_state(const struct inq_world *world, const char *node_name,
                              const struct inq_lgfx_widget *widgets, size_t widget_count,
                              size_t anim_idx, bool *out_hide, int *out_fixed_frame)
{
    *out_hide = false;
    *out_fixed_frame = -1;
    for (size_t i = 0; i < widget_count; ++i) {
        const struct inq_lgfx_widget *widget = &widgets[i];
        if (!widget_references_anim(widget, anim_idx))
            continue;
        const struct inq_world_object *obj = find_object_for_widget(world, node_name, widget->name);
        if (!obj)
            continue;

        const uint32_t *indices = widget->anim_indices;
        if (obj->kind == INQ_OBJ_DOOR || (obj->kind == INQ_OBJ_SCRIPT && obj->is_switch)) {
            if (widget->anim_index_count == 5u) {
                size_t closed = indices[0];
                size_t open = indices[1];
                *out_hide = open != closed && anim_idx == (obj->opened ? closed : open);
                if (!*out_hide)
                    *out_fixed_frame = obj->opened ? 1 : 0;
            } else if (widget->anim_index_count == 10u) {
                bool closed = anim_idx == indices[0] || anim_idx == indices[1];
                bool open = anim_idx == indices[2] || anim_idx == indices[4];
                *out_hide = obj->opened ? closed && !open : open && !closed;
                if (!*out_hide)
                    *out_fixed_frame = obj->opened ? 1 : 0;
            } else if (anim_idx == indices[0]) {
                *out_fixed_frame = obj->opened ? 1 : 0;
            }
        } else if (obj->kind == INQ_OBJ_CONTAINER && anim_idx == indices[0]) {
            *out_fixed_frame = obj->looted ? 1 : 0;
        }
        if (*out_hide || *out_fixed_frame >= 0)
            break;
    }
}

static uint8_t level_node_muc_filter(const struct inq_world *world, const struct inq_lgfx_node *node,
                                     size_t *out_primary_idx)
{
    uint8_t muc_grp = 0u, muc_dev = 0u;
    size_t primary_idx = SIZE_MAX;
    uint8_t filter = 0u;
    if (classify_muc_lgfx_node(node->name, &muc_grp, &muc_dev) && muc_dev != 0u) {
        if (node->widget_count > 0u && node->widgets[0].primary_anim_idx >= 0 &&
            (size_t)node->widgets[0].primary_anim_idx < node->anim_count)
            primary_idx = (size_t)node->widgets[0].primary_anim_idx;
        bool playing = world->muc_anim_ticks > 0u &&
                       world->muc_anim_device == muc_dev &&
                       primary_idx != SIZE_MAX;
        filter = playing ? 2u : 1u;
    }
    *out_primary_idx = primary_idx;
    return filter;
}

static bool level_anim_visible(const struct inq_ani *ani, size_t fidx,
                               int64_t off_x, int64_t off_y, int64_t vw, int64_t vh)
{
    const struct inq_ani_frame *frame = &ani->frames[fidx];
    int64_t bx = (int64_t)ani->box[0] + off_x;
    int64_t by = (int64_t)ani->box[1] + off_y;
    int64_t bw = ani->box[2];
    int64_t bh = ani->box[3];
    if (frame->has_quad) {
        int64_t corners[8];
        for (size_t k = 0; k < 8u; k += 2u) {
            corners[k] = bx + frame->quad[k];
            corners[k + 1u] = by + frame->quad[k + 1u];
        }
        return quad_visible(corners, vw, vh);
    }
    if (bw > 0 && bh > 0)
        return !(bx + bw <= 0 || bx >= vw || by + bh <= 0 || by >= vh);
    return !(bx >= vw || by >= vh || bx + 1024 <= 0 || by + 1024 <= 0);
}

static size_t resolve_node_anim_frame(int fixed_frame, size_t frame_count, uint64_t tick)
{
    if (frame_count <= 1u || fixed_frame == 0)
        return 0u;
    if (fixed_frame > 0)
        return frame_count - 1u;
    return (size_t)((tick / 4u) % frame_count);
}

static void hash_level_anims(struct inq_hash64 *h, const struct inq_world *world,
                             uint32_t node_tag, const char *node_name,
                             const struct inq_lgfx_widget *widgets, size_t widget_count,
                             const struct inq_ani *anims, size_t anim_count,
                             uint8_t muc_filter, size_t muc_primary_idx,
                             int64_t off_x, int64_t off_y, uint32_t vw, uint32_t vh)
{
    for (size_t i = 0; i < anim_count; ++i) {
        if (muc_filter == 1u && anims[i].frame_count > 1u)
            continue;
        if (muc_filter == 2u && anims[i].frame_count > 1u && i != muc_primary_idx)
            continue;
        const struct inq_ani *ani = &anims[i];
        bool multi_fx = ani->has_fx_color && ani->fx_keyframes && ani->fx_keyframe_count > 1u;
        if (!ani->enabled || ani->frame_count == 0u || (ani->frame_count <= 1u && !multi_fx))
            continue;
        bool hide;
        int fixed_frame = -1;
        object_anim_state(world, node_name, widgets, widget_count, i, &hide, &fixed_frame);
        if (hide)
            continue;
        size_t fidx = resolve_node_anim_frame(fixed_frame, ani->frame_count, world->tick);
        if (!level_anim_visible(ani, fidx, off_x, off_y, vw, vh))
            continue;
        size_t fx_idx = select_fx_keyframe(ani, world->tick);
        inq_hash64_u32_le(h, node_tag);
        inq_hash64_u32_le(h, (uint32_t)i);
        inq_hash64_u32_le(h, (uint32_t)fidx);
        inq_hash64_u32_le(h, (uint32_t)fx_idx);
    }
}

static void push_world_layer0_and_layer1(struct inq_scene *scene, struct inq_world *world,
                                         uint32_t vw, uint32_t vh);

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

static const struct inq_chr_slot *npc_find_slot(const struct inq_chr *chr, size_t dir,
                                               bool all_dirs, const char *a,
                                               const char *b, const char *c,
                                               const char *exclude)
{
    for (size_t k = 0; k < (all_dirs ? 8u : 1u); ++k) {
        for (size_t s = (dir + k) & 7u; s < chr->slot_count; s += 8u) {
            const struct inq_chr_slot *slot = &chr->slots[s];
            size_t len = npc_slot_length(slot);
            for (size_t f = 0; f < len; ++f) {
                bool flip;
                const char *path = npc_slot_frame(slot, f, &flip);
                if (path && (!exclude || !strstr(path, exclude)) &&
                    (strstr(path, a) || (b && strstr(path, b)) ||
                     (c && strstr(path, c))))
                    return slot;
            }
        }
    }
    return NULL;
}

static const struct inq_chr_slot *npc_slot_at(const struct inq_chr *chr, size_t idx)
{
    return idx < chr->slot_count ? &chr->slots[idx] : NULL;
}

/* Rendering and redraw hashes must select the same slot and animation phase. */
static const struct inq_chr_slot *npc_select_frame(const struct inq_chr *chr,
                                                   const struct inq_world_npc *npc,
                                                   uint64_t tick, size_t *fidx,
                                                   bool *use_box, uint32_t *mode,
                                                   uint32_t *step)
{
    const size_t d = npc->dir & 7u;
    const struct inq_chr_slot *slot = NULL;
    size_t len;
    uint64_t rate = 8u;
    *fidx = 0u;
    *use_box = false;
    *mode = 0u;
    *step = 0u;
    if (npc->dead || npc->combat_state == INQ_NPC_DEAD) {
        *mode = 5u;
        *use_box = true;
        slot = (chr->slot_cache.valid ? (chr->slot_cache.death[d] >= 0 ? &chr->slots[chr->slot_cache.death[d]] : NULL) : npc_find_slot(chr, d, true, "smrt", NULL, NULL, NULL));
        if (!slot) {
            size_t base = chr->slot_count >= 80u ? 72u : 32u;
            for (size_t k = 0; k < 8u; ++k) {
                slot = npc_slot_at(chr, base + ((d + k) & 7u));
                if (npc_slot_length(slot) > 0u)
                    break;
            }
        }
        len = npc_slot_length(slot);
        if (len == 0u)
            return NULL;
        *fidx = len - 1u;
        *step = (uint32_t)*fidx;
        return slot;
    }

    if (npc->combat_state == INQ_NPC_ATTACK || npc->combat_state == INQ_NPC_HIT) {
        bool hit = npc->combat_state == INQ_NPC_HIT;
        slot = hit ? (chr->slot_cache.valid ? (chr->slot_cache.hit[d] >= 0 ? &chr->slots[chr->slot_cache.hit[d]] : NULL) : npc_find_slot(chr, d, false, "zasah", NULL, NULL, NULL))
            : (chr->slot_cache.valid ? (chr->slot_cache.attack[d] >= 0 ? &chr->slots[chr->slot_cache.attack[d]] : NULL) : npc_find_slot(chr, d, false, "butok", "utok", "strelba", NULL));
        if (!slot) {
            size_t base = hit ? (chr->slot_count >= 72u ? 64u : 24u)
                              : (chr->slot_count >= 56u ? 48u : 16u);
            slot = npc_slot_at(chr, base + d);
        }
        if (npc_slot_length(slot) > 0u) {
            *mode = hit ? 4u : 3u;
            *use_box = true;
            rate = 3u;
            goto selected;
        }
    }

    if (npc->moving) {
        *mode = 1u;
        rate = 4u;
        if (chr->slot_count >= 64u) {
            const struct inq_chr_slot *s8 = npc_slot_at(chr, 8u + d);
            const struct inq_chr_slot *s16 = npc_slot_at(chr, 16u + d);
            size_t s8_len = npc_slot_length(s8), s16_len = npc_slot_length(s16);
            if (s8_len + s16_len > 0u) {
                size_t phase = (size_t)((tick / 4u) % (s8_len + s16_len));
                *step = (uint32_t)phase;
                *fidx = phase < s8_len ? phase : phase - s8_len;
                return phase < s8_len ? s8 : s16;
            }
        }
        slot = npc_slot_at(chr, d);
    } else {
        if (npc->hostile || npc->combat_state == INQ_NPC_CHASE) {
            slot = (chr->slot_cache.valid ? (chr->slot_cache.combat_idle[d] >= 0 ? &chr->slots[chr->slot_cache.combat_idle[d]] : NULL) : npc_find_slot(chr, d, false, "loiterfp", NULL, NULL, NULL));
            if (!slot && chr->slot_count >= 96u)
                slot = npc_slot_at(chr, 88u + d);
            if (npc_slot_length(slot) > 0u) {
                *mode = 2u;
                *use_box = true;
                rate = 6u;
                goto selected;
            }
        }
        slot = (chr->slot_cache.valid ? (chr->slot_cache.idle[d] >= 0 ? &chr->slots[chr->slot_cache.idle[d]] : NULL) : npc_find_slot(chr, d, false, "loiter", NULL, NULL, "loiterfp"));
        if (!slot && chr->slot_count >= 88u)
            slot = npc_slot_at(chr, 80u + d);
        if (npc_slot_length(slot) > 0u) {
            *mode = 2u;
            goto selected;
        }
        slot = npc_slot_at(chr, d);
        rate = 0u; /* Compact CHRs have a static standing frame. */
    }
    if (npc_slot_length(slot) == 0u) {
        if (chr->slot_cache.valid) {
            slot = chr->slot_cache.first_nonempty >= 0 ? &chr->slots[chr->slot_cache.first_nonempty] : NULL;
        } else {
            for (size_t s = 0; s < chr->slot_count; ++s) {
                slot = &chr->slots[s];
                if (npc_slot_length(slot) > 0u)
                    break;
            }
        }
        rate = 0u;
    }
selected:
    len = npc_slot_length(slot);
    if (len == 0u)
        return NULL;
    *fidx = rate ? (size_t)((tick / rate) % len) : 0u;
    bool flip;
    if (!npc_slot_frame(slot, *fidx, &flip)) {
        /* Sparse idle fixtures (and incomplete assets) keep a usable frame. */
        for (size_t f = 0; f < len; ++f) {
            if (npc_slot_frame(slot, f, &flip)) {
                *fidx = f;
                break;
            }
        }
    }
    *step = (uint32_t)*fidx;
    return slot;
}

static const char *npc_combat_frame_path(const struct inq_chr *chr,
                                         const struct inq_world_npc *npc,
                                         uint64_t tick, bool *flip_x,
                                         const struct inq_chr_slot **out_slot,
                                         size_t *out_fidx, bool *out_use_box)
{
    size_t fidx;
    bool use_box, flip = false;
    uint32_t mode, step;
    const struct inq_chr_slot *slot = npc_select_frame(chr, npc, tick, &fidx,
                                                      &use_box, &mode, &step);
    const char *path = slot ? npc_slot_frame(slot, fidx, &flip) : NULL;
    if (flip_x) *flip_x = flip;
    if (out_slot) *out_slot = slot;
    if (out_fidx) *out_fidx = fidx;
    if (out_use_box) *out_use_box = use_box;
    return path;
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

static struct inq_rgba8 hit_tint(struct inq_rgba8 base, bool enabled, float flash)
{
    if (enabled && flash > 0.0f) {
        float u = fminf(flash / 0.16f, 1.0f);
        float t = 0.52f * u * u;
        base.r = (uint8_t)(base.r + (255 - base.r) * t);
        base.g = (uint8_t)(base.g * (1.0f - t * 0.35f));
        base.b = (uint8_t)(base.b * (1.0f - t * 0.35f));
    }
    return base;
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

static bool probe_ani_frame_dims(struct inq_world *world, const struct inq_ani_frame *frame,
                                 uint32_t *out_w, uint32_t *out_h)
{
    if (!world || !frame || !out_w || !out_h)
        return false;
    struct inq_img_info info;
    if (frame->cache_key != 0u &&
        inq_img_cache_peek_info(world->img_cache, frame->cache_key, &info)) {
        if (info.w == 0u || info.h == 0u ||
            info.w > INQ_RENDER_MAX_DIM || info.h > INQ_RENDER_MAX_DIM)
            return false;
        *out_w = info.w;
        *out_h = info.h;
        return true;
    }
    return probe_sprite_dims(world, frame->path, out_w, out_h);
}

static void push_contact_shadow(struct inq_scene *scene, int32_t sort, int64_t x, int64_t y)
{
    static uint8_t rgba[32u * 16u * 4u];
    static bool ready;
    if (!ready) {
        for (unsigned py = 0; py < 16u; ++py) for (unsigned px = 0; px < 32u; ++px) {
            double dx = ((double)px + 0.5 - 16.0) / 16.0;
            double dy = ((double)py + 0.5 - 8.0) / 8.0;
            double r = sqrt(dx * dx + dy * dy);
            double t = fmax(0.0, 1.0 - r);
            double a = t * t * (3.0 - 2.0 * t) * 70.0;
            size_t o = ((size_t)py * 32u + px) * 4u;
            rgba[o] = 8u; rgba[o + 1u] = 6u; rgba[o + 2u] = 10u;
            rgba[o + 3u] = (uint8_t)a;
        }
        ready = true;
    }
    struct inq_surface_view sv = { rgba, 32u, 16u, 32u * 4u, UINT64_C(0x7f00000000000001) };
    if (inq_scene_push_sprite(scene, 1u, sort, sv, (struct inq_rect_i32){0, 0, 32u, 16u},
            (struct inq_rect_i32){clamp_i32(x - 16), clamp_i32(y + 1), 32u, 16u}, white, false))
        inq_scene_set_last_blend(scene, INQ_BLEND_ALPHA);
}

static struct inq_rgba8 projectile_glow_color(const char *name)
{
    static const struct {
        struct inq_rgba8 color;
        const char *words[5];
    } families[] = {
        {{ 255u, 140u, 45u, 0u }, { "fire", "flame", "meteor" }},
        {{ 110u, 195u, 255u, 0u }, { "lightning", "shock", "ice", "frost", "blesk" }},
        {{ 255u, 225u, 120u, 0u }, { "divine", "holy", "heal", "bless", "goraphiel" }},
        {{ 70u, 220u, 105u, 0u }, { "poison", "acid", "plague" }}
    };
    for (size_t i = 0; i < sizeof families / sizeof families[0]; ++i) {
        for (size_t j = 0; j < 5u && families[i].words[j]; ++j) {
            const char *word = families[i].words[j];
            size_t len = strlen(word);
            for (const char *p = name; *p; ++p) {
                if (prefix_eq_ci(p, word, len))
                    return families[i].color;
            }
        }
    }
    return (struct inq_rgba8){ 240u, 185u, 95u, 0u };
}

static void push_glow(struct inq_scene *scene, int64_t x, int64_t y, int rx, int ry,
                      struct inq_rgba8 color)
{
    static uint8_t rgba[32u * 32u * 4u];
    static bool ready;
    if (!ready) {
        for (unsigned py = 0; py < 32u; ++py) for (unsigned px = 0; px < 32u; ++px) {
            double dx = ((double)px + 0.5 - 16.0) / 16.0;
            double dy = ((double)py + 0.5 - 16.0) / 16.0;
            double r = sqrt(dx * dx + dy * dy);
            double t = fmax(0.0, 1.0 - r);
            size_t o = ((size_t)py * 32u + px) * 4u;
            rgba[o] = rgba[o + 1u] = rgba[o + 2u] = 255u;
            rgba[o + 3u] = (uint8_t)(t * t * (3.0 - 2.0 * t) * 255.0);
        }
        ready = true;
    }
    struct inq_surface_view sv = { rgba, 32u, 32u, 32u * 4u, UINT64_C(0x7f00000000000002) };
    if (inq_scene_push_sprite(scene, 2u, -1, sv, (struct inq_rect_i32){0, 0, 32u, 32u},
            (struct inq_rect_i32){clamp_i32(x - rx), clamp_i32(y - ry), (uint32_t)(2 * rx), (uint32_t)(2 * ry)}, color, false))
        inq_scene_set_last_blend(scene, INQ_BLEND_ADDITIVE);
}

static void push_projectiles(struct inq_scene *scene, struct inq_world *world)
{
    int32_t cam_x = world_render_cam_x(world);
    int32_t cam_y = world_render_cam_y(world);
    double cam_xf = 0.0, cam_yf = 0.0;
    world_render_cam_f(world, &cam_xf, &cam_yf);
    float cam_sub_x = (float)((double)cam_x - cam_xf);
    float cam_sub_y = (float)((double)cam_y - cam_yf);
    if (scene->world_subpan_active) cam_sub_x = cam_sub_y = 0.0f;
    for (size_t i = 0; i < INQ_WORLD_MAX_PROJS; ++i) {
        const struct inq_world_projectile *proj = &world->projs[i];
        if (!proj->active)
            continue;
        const struct inq_pro *pro = inq_world_load_pro(world, proj->proj_name, proj->dir);
        int64_t px = (int64_t)world_render_proj_x(world, i) - cam_x;
        int64_t py = (int64_t)world_render_proj_y(world, i) - cam_y;
        float sub_x = cam_sub_x, sub_y = cam_sub_y;
        if (world->interp_valid && world->render_alpha_q16 < 65536u && world->prev_proj_active[i]) {
            sub_x += (float)(render_lerp_f(world->prev_proj_x[i], proj->x, world->render_alpha_q16) - world_render_proj_x(world, i));
            sub_y += (float)(render_lerp_f(world->prev_proj_y[i], proj->y, world->render_alpha_q16) - world_render_proj_y(world, i));
        }
        uint32_t cmd0 = scene->count;
        if (world->enhanced_gfx) {
            struct inq_rgba8 color = projectile_glow_color(proj->proj_name);
            color.a = proj->impacted ? 29u : 22u;
            push_glow(scene, px, py, proj->impacted ? 30 : 20,
                      proj->impacted ? 24 : 16, color);
            if (!proj->impacted) {
                double vx = (double)proj->vx_q16 / 65536.0;
                double vy = (double)proj->vy_q16 / 65536.0;
                double speed = hypot(vx, vy);
                if (speed > 0.001) {
                    for (int trail = 1; trail <= 3; ++trail) {
                        float scale = (float)trail * 5.0f;
                        struct inq_rgba8 trail_color = color;
                        trail_color.a = (uint8_t)(color.a * (4 - trail) / 5);
                        int64_t tx = px - (int64_t)llround(vx / speed * scale);
                        int64_t ty = py - (int64_t)llround(vy / speed * scale);
                        push_glow(scene, tx, ty, 12 - trail * 2, 10 - trail,
                                  trail_color);
                    }
                }
            }
        }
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
                if (!load_ani_frame_sprite(world, frame, &sv) || sv.w == 0u || sv.h == 0u)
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
        inq_scene_apply_subpixel_range(scene, cmd0, sub_x, sub_y);
    }
}

enum { FG_SORT_MAX = 512u, LEVEL_RECUR_MAX = 8u };

enum {
    PREWARM_PENDING_CAP = 128u,
    PREWARM_DONE_CAP = 32u
};

struct prewarm_job {
    char norm[INQ_FMT_PATH_MAX];
    size_t norm_len;
    uint64_t key;
    uint32_t gen;
};

struct prewarm_done {
    uint64_t key;
    struct inq_img_info info;
    uint8_t *rgba;
    size_t rgba_bytes;
    uint32_t gen;
};

struct prewarm_worker {
    const struct inq_vfs *vfs;
    pthread_t thread;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    bool stop;
    uint32_t active_gen;
    struct prewarm_job pending[PREWARM_PENDING_CAP];
    size_t p_head, p_count;
    struct prewarm_done done[PREWARM_DONE_CAP];
    size_t d_head, d_count;
    bool has_inflight;
    uint64_t inflight_key;
    uint32_t inflight_gen;
};

static void prewarm_worker_destroy(void *ptr)
{
    struct prewarm_worker *w = ptr;
    pthread_mutex_lock(&w->mu);
    w->stop = true;
    pthread_cond_signal(&w->cv);
    pthread_mutex_unlock(&w->mu);
    pthread_join(w->thread, NULL);

    for (size_t i = 0u; i < w->d_count; ++i)
        free(w->done[(w->d_head + i) % PREWARM_DONE_CAP].rgba);
    pthread_cond_destroy(&w->cv);
    pthread_mutex_destroy(&w->mu);
    free(w);
}

static uint8_t *decode_prewarm_job(const struct inq_vfs *vfs,
                                   const struct prewarm_job *job,
                                   struct inq_img_info *out_info,
                                   size_t *out_bytes)
{
    uint8_t *raw = NULL;
    uint8_t *rgba = NULL;
    size_t raw_len = 0u;
    if (inq_vfs_read_alloc(vfs, job->norm, &raw, &raw_len) != INQ_VFS_OK)
        goto fail;
    bool bmp = (raw_len >= 2u && raw[0] == 'B' && raw[1] == 'M') ||
               (job->norm_len >= 4u && strcmp(job->norm + job->norm_len - 4u, ".bmp") == 0);
    enum inq_fmt_err err = bmp ? inq_bmp_probe(raw, raw_len, out_info)
                               : inq_tga_probe(raw, raw_len, out_info);
    if (err != INQ_FMT_OK || out_info->w == 0u || out_info->h == 0u ||
        out_info->w > INQ_RENDER_MAX_DIM || out_info->h > INQ_RENDER_MAX_DIM ||
        (size_t)out_info->w > SIZE_MAX / 4u / (size_t)out_info->h)
        goto fail;
    size_t rgba_bytes = (size_t)out_info->w * (size_t)out_info->h * 4u;
    if (rgba_bytes > INQ_FMT_IMG_MAX_BYTES)
        goto fail;
    rgba = malloc(rgba_bytes);
    if (!rgba)
        goto fail;
    err = bmp ? inq_bmp_decode_into(raw, raw_len, rgba, rgba_bytes, out_info)
              : inq_tga_decode_into(raw, raw_len, rgba, rgba_bytes, out_info);
    if (err != INQ_FMT_OK)
        goto fail;
    free(raw);
    *out_bytes = rgba_bytes;
    return rgba;

fail:
    free(raw);
    free(rgba);
    return NULL;
}

static void *prewarm_worker_main(void *arg)
{
    struct prewarm_worker *w = arg;
    for (;;) {
        pthread_mutex_lock(&w->mu);
        while (!w->stop && (w->p_count == 0u || w->d_count >= PREWARM_DONE_CAP))
            pthread_cond_wait(&w->cv, &w->mu);
        if (w->stop) {
            pthread_mutex_unlock(&w->mu);
            break;
        }
        struct prewarm_job job = w->pending[w->p_head];
        w->p_head = (w->p_head + 1u) % PREWARM_PENDING_CAP;
        --w->p_count;
        bool current = job.gen == w->active_gen;
        if (current) {
            w->has_inflight = true;
            w->inflight_key = job.key;
            w->inflight_gen = job.gen;
        }
        pthread_mutex_unlock(&w->mu);
        if (!current)
            continue;

        struct inq_img_info info = {0};
        size_t rgba_bytes = 0u;
        uint8_t *rgba = decode_prewarm_job(w->vfs, &job, &info, &rgba_bytes);

        pthread_mutex_lock(&w->mu);
        w->has_inflight = false;
        if (rgba && !w->stop && job.gen == w->active_gen && w->d_count < PREWARM_DONE_CAP) {
            size_t tail = (w->d_head + w->d_count) % PREWARM_DONE_CAP;
            w->done[tail] = (struct prewarm_done){
                job.key, info, rgba, rgba_bytes, job.gen
            };
            ++w->d_count;
        } else {
            free(rgba);
        }
        pthread_mutex_unlock(&w->mu);
    }
    return NULL;
}

static struct prewarm_worker *prewarm_worker_ensure(struct inq_world *world)
{
    if (world->prewarm_worker)
        return world->prewarm_worker;

    struct prewarm_worker *w = calloc(1u, sizeof *w);
    if (!w)
        return NULL;
    w->vfs = world->vfs;
    w->active_gen = world->level_gen;
    if (pthread_mutex_init(&w->mu, NULL) != 0)
        goto fail_alloc;
    if (pthread_cond_init(&w->cv, NULL) != 0)
        goto fail_mutex;
    if (pthread_create(&w->thread, NULL, prewarm_worker_main, w) != 0)
        goto fail_cond;

    world->prewarm_worker = w;
    world->prewarm_worker_free = prewarm_worker_destroy;
    return w;

fail_cond:
    pthread_cond_destroy(&w->cv);
fail_mutex:
    pthread_mutex_destroy(&w->mu);
fail_alloc:
    free(w);
    return NULL;
}

struct prewarm_ctx {
    struct inq_world *world;
    struct prewarm_worker *worker;
    int64_t min_x, max_x, min_y, max_y;
    uint64_t start_ns, budget_ns;
    uint32_t count, max_count;
};

static bool prewarm_stopped(const struct prewarm_ctx *ctx)
{
    return ctx->count >= ctx->max_count ||
           (ctx->budget_ns > 0u && prewarm_now_ns() - ctx->start_ns >= ctx->budget_ns);
}

static void prewarm_enqueue_path(struct prewarm_ctx *ctx, const char *path,
                                 size_t len, uint64_t key)
{
    char norm[INQ_FMT_PATH_MAX];
    if (key == 0u || len == 0u) {
        if (!inq_render_cache_key(path, false, norm, &len, &key))
            return;
        path = norm;
    }
    struct inq_img_info info;
    if (len >= sizeof norm || inq_img_cache_peek_info(ctx->world->img_cache, key, &info))
        return;

    struct prewarm_worker *w = ctx->worker;
    uint32_t gen = ctx->world->level_gen;
    pthread_mutex_lock(&w->mu);
    if (w->p_count < PREWARM_PENDING_CAP) {
        if (w->has_inflight && w->inflight_key == key && w->inflight_gen == gen) {
            pthread_mutex_unlock(&w->mu);
            return;
        }
        for (size_t i = 0u; i < w->p_count; ++i) {
            const struct prewarm_job *pending = &w->pending[(w->p_head + i) % PREWARM_PENDING_CAP];
            if (pending->key == key && pending->gen == gen) {
                pthread_mutex_unlock(&w->mu);
                return;
            }
        }
        for (size_t i = 0u; i < w->d_count; ++i) {
            const struct prewarm_done *done = &w->done[(w->d_head + i) % PREWARM_DONE_CAP];
            if (done->key == key && done->gen == gen) {
                pthread_mutex_unlock(&w->mu);
                return;
            }
        }
        size_t tail = (w->p_head + w->p_count) % PREWARM_PENDING_CAP;
        struct prewarm_job *job = &w->pending[tail];
        memcpy(job->norm, path, len);
        job->norm[len] = '\0';
        job->norm_len = len;
        job->key = key;
        job->gen = gen;
        ++w->p_count;
        ++ctx->count;
    }
    pthread_mutex_unlock(&w->mu);
}

static void prewarm_path(struct prewarm_ctx *ctx, const char *path)
{
    if (ctx->worker) {
        prewarm_enqueue_path(ctx, path, 0u, 0u);
        return;
    }
    char norm[INQ_FMT_PATH_MAX];
    uint64_t key;
    struct inq_img_info info;
    struct inq_surface_view view;
    if (prewarm_stopped(ctx) ||
        !inq_render_cache_key(path, false, norm, NULL, &key) ||
        inq_img_cache_peek_info(ctx->world->img_cache, key, &info))
        return;
    (void)inq_render_cache_load_vfs(ctx->world->img_cache, ctx->world->vfs,
                                    path, false, &view);
    ++ctx->count;
}

static void prewarm_frame(struct prewarm_ctx *ctx, const struct inq_ani_frame *frame)
{
    if (ctx->worker)
        prewarm_enqueue_path(ctx, frame->path, frame->path_len, frame->cache_key);
    else
        prewarm_path(ctx, frame->path);
}

static void prewarm_anims(struct prewarm_ctx *ctx, const struct inq_ani *anims, size_t count)
{
    for (size_t i = 0u; i < count && !prewarm_stopped(ctx); ++i) {
        for (size_t f = 0u; f < anims[i].frame_count && !prewarm_stopped(ctx); ++f)
            prewarm_frame(ctx, &anims[i].frames[f]);
    }
}

static void prewarm_nodes(struct prewarm_ctx *ctx, const struct inq_lgfx_node *nodes,
                          size_t count, uint32_t depth)
{
    for (size_t i = 0u; i < count && !prewarm_stopped(ctx); ++i) {
        const struct inq_lgfx_node *node = &nodes[i];
        const int32_t *r = node->rect;
        if ((int64_t)r[0] > ctx->max_x || (int64_t)r[1] > ctx->max_y ||
            (int64_t)r[0] + r[2] < ctx->min_x ||
            (int64_t)r[1] + r[3] < ctx->min_y)
            continue;
        prewarm_anims(ctx, node->anims, node->anim_count);
        if (depth + 1u < LEVEL_RECUR_MAX)
            prewarm_nodes(ctx, node->children, node->child_count, depth + 1u);
    }
}

static void prewarm_sprites(struct prewarm_ctx *ctx, uint32_t vw, uint32_t vh)
{
    struct inq_world *world = ctx->world;
    ctx->min_x = (int64_t)world->cam_x - vw / 2u;
    ctx->max_x = (int64_t)world->cam_x + vw + vw / 2u;
    ctx->min_y = (int64_t)world->cam_y - vh / 2u;
    ctx->max_y = (int64_t)world->cam_y + vh + vh / 2u;
    const struct inq_lgfx *gfx = &world->level_gfx;
    prewarm_anims(ctx, gfx->anims, gfx->anim_count);
    prewarm_nodes(ctx, gfx->children, gfx->child_count, 0u);
    for (size_t i = 0u; i < world->npc_count && !prewarm_stopped(ctx); ++i) {
        const struct inq_world_npc *npc = &world->npcs[i];
        if (npc->x < ctx->min_x || npc->x > ctx->max_x ||
            npc->y < ctx->min_y || npc->y > ctx->max_y ||
            npc->chr_index < 0 || (size_t)npc->chr_index >= world->chr_count)
            continue;
        const struct inq_chr_slot *slot = NULL;
        size_t fidx = 0u;
        const char *path = npc_combat_frame_path(&world->chrs[npc->chr_index].chr, npc,
                                                 world->tick, NULL, &slot, &fidx, NULL);
        if (slot && slot->ani.frames && fidx < slot->ani.frame_count &&
            path == slot->ani.frames[fidx].path)
            prewarm_frame(ctx, &slot->ani.frames[fidx]);
        else
            prewarm_path(ctx, path);
    }
    world->prewarm_cam_x = world->cam_x;
    world->prewarm_cam_y = world->cam_y;
    world->prewarm_level_gen = world->level_gen;
    world->prewarm_done = true;
}

void inq_world_prewarm_sprites(struct inq_world *world, uint32_t vw, uint32_t vh,
                               uint32_t max_decodes, uint64_t budget_ns)
{
    if (!world || !world->vfs || !world->img_cache || max_decodes == 0u)
        return;
    struct prewarm_ctx ctx = {
        .world = world, .start_ns = prewarm_now_ns(), .budget_ns = budget_ns,
        .max_count = max_decodes
    };
    prewarm_sprites(&ctx, vw, vh);
}

void inq_world_prewarm_sprites_async(struct inq_world *world, uint32_t vw, uint32_t vh,
                                    uint32_t max_enqueue)
{
    if (!world || !world->vfs || !world->img_cache || max_enqueue == 0u)
        return;
    struct prewarm_worker *w = prewarm_worker_ensure(world);
    if (!w)
        return;

    pthread_mutex_lock(&w->mu);
    if (w->active_gen != world->level_gen) {
        w->active_gen = world->level_gen;
        w->p_count = 0u;
    }
    pthread_mutex_unlock(&w->mu);

    struct prewarm_ctx ctx = { .world = world, .worker = w, .max_count = max_enqueue };
    prewarm_sprites(&ctx, vw, vh);
    if (ctx.count > 0u)
        pthread_cond_signal(&w->cv);
}

size_t inq_world_pump_prewarm(struct inq_world *world, size_t max_commits,
                             struct inq_surface_view *out_views, size_t max_views)
{
    if (!world || !world->prewarm_worker || !world->img_cache || max_commits == 0u)
        return 0u;
    if (max_commits > PREWARM_DONE_CAP)
        max_commits = PREWARM_DONE_CAP;

    struct prewarm_worker *w = world->prewarm_worker;
    struct prewarm_done popped[PREWARM_DONE_CAP];
    pthread_mutex_lock(&w->mu);
    size_t count = w->d_count < max_commits ? w->d_count : max_commits;
    for (size_t i = 0u; i < count; ++i)
        popped[i] = w->done[(w->d_head + i) % PREWARM_DONE_CAP];
    w->d_head = (w->d_head + count) % PREWARM_DONE_CAP;
    w->d_count -= count;
    if (w->p_count > 0u && w->d_count < PREWARM_DONE_CAP)
        pthread_cond_signal(&w->cv);
    pthread_mutex_unlock(&w->mu);

    uint64_t committed_keys[PREWARM_DONE_CAP];
    size_t committed_count = 0u;
    for (size_t i = 0u; i < count; ++i) {
        const struct prewarm_done *done = &popped[i];
        struct inq_img_info info;
        if (done->gen == world->level_gen &&
            !inq_img_cache_peek_info(world->img_cache, done->key, &info) &&
            inq_img_cache_put_rgba(world->img_cache, done->key, &done->info,
                                   done->rgba, done->rgba_bytes) == INQ_FMT_OK)
            committed_keys[committed_count++] = done->key;
        free(done->rgba);
    }

    if (!out_views || max_views == 0u)
        return committed_count;
    /* A later commit in the batch can evict an earlier one. */
    size_t view_count = 0u;
    for (size_t i = 0u; i < committed_count && view_count < max_views; ++i) {
        struct inq_img_info info;
        uint64_t cache_id;
        const uint8_t *rgba = inq_img_cache_get_id(world->img_cache, committed_keys[i],
                                                  &info, &cache_id);
        if (rgba && cache_id != 0u) {
            out_views[view_count++] = (struct inq_surface_view){
                rgba, info.w, info.h, info.w * 4u, cache_id
            };
        }
    }
    return view_count;
}

bool inq_world_has_prewarm_work(const struct inq_world *world)
{
    if (!world || !world->prewarm_worker)
        return false;
    struct prewarm_worker *w = world->prewarm_worker;
    pthread_mutex_lock(&w->mu);
    bool busy = w->p_count > 0u || w->has_inflight || w->d_count > 0u;
    pthread_mutex_unlock(&w->mu);
    return busy;
}

enum fg_kind { FG_ANIM = 0, FG_NPC = 1, FG_ITEM = 2, FG_PLAYER = 3 };

struct world_zgrid_ref {
    const int16_t *cells;
    uint32_t mw, mh, cw, ch;
    int64_t ox, oy;
};

struct fg_item {
    enum fg_kind kind;
    int64_t x0, y0, x1, y1;
    int64_t world_x, world_y, fallback_y;
    uint32_t node_id;
    size_t anim_idx;
    size_t npc_idx;
    struct world_zgrid_ref zgrid;
    const struct inq_ani *ani;
    size_t fidx, fx_idx;
    const char *path;
    struct inq_surface_view sv;
    bool flip_x;
    int64_t draw_x, draw_y;
    float sub_x, sub_y;
};

struct fg_sort_scratch {
    struct fg_item fg[FG_SORT_MAX];
    uint64_t adj[FG_SORT_MAX * ((FG_SORT_MAX + 63u) / 64u)];
    uint32_t indeg[FG_SORT_MAX];
    bool emitted[FG_SORT_MAX];
    uint32_t heap[FG_SORT_MAX];
    size_t heap_len;
    bool anim_cache_valid;
    uint32_t cached_level_gen;
    size_t cached_anim_count, cached_words;
    uint64_t cached_anim_hash;
    uint64_t cached_anim_adj[FG_SORT_MAX * ((FG_SORT_MAX + 63u) / 64u)];
    uint32_t cached_anim_indeg[FG_SORT_MAX];
    bool active_scratch[1024];
};

struct fg_collect {
    struct inq_scene *scene;
    struct inq_world *world;
    int64_t off_x, off_y;
    float cam_sub_x, cam_sub_y;
    uint32_t vw, vh;
    int32_t bg_seq, pl_seq, lm_seq;
    uint32_t node_seq;
    bool has_lightmap_masks;
    int32_t light_pos_x[32];
    int32_t light_pos_y[32];
    size_t light_pos_count;
    struct fg_item *fg;
    size_t fg_count;
    size_t anim_count;
    struct fg_sort_scratch *scratch;
    size_t active_used;
};

static struct world_zgrid_ref compute_zgrid_ref(bool is_root, const int32_t rect[4],
                                                const int16_t *cells, uint32_t mw, uint32_t mh,
                                                uint32_t cw, uint32_t ch)
{
    struct world_zgrid_ref zg;
    memset(&zg, 0, sizeof(zg));
    if (!cells || mw == 0u || mh == 0u || cw == 0u || ch == 0u) {
        return zg;
    }
    zg.cells = cells;
    zg.mw = mw;
    zg.mh = mh;
    zg.cw = cw;
    zg.ch = ch;
    if (is_root) {
        zg.ox = 0;
        zg.oy = 0;
    } else {
        int64_t gw = (int64_t)mw * cw;
        int64_t gh = (int64_t)mh * ch;
        bool global_origin = (gw >= (int64_t)rect[0] + rect[2] - (int64_t)cw * 2) &&
                             (gh >= (int64_t)rect[1] + rect[3] - (int64_t)ch * 2) &&
                             (gw > (int64_t)rect[2] + (int64_t)cw * 4 || gh > (int64_t)rect[3] + (int64_t)ch * 4);
        zg.ox = global_origin ? 0 : (int64_t)rect[0];
        zg.oy = global_origin ? 0 : (int64_t)rect[1];
    }
    return zg;
}

static int32_t zgrid_lookup_k(const struct world_zgrid_ref *zg, int64_t wx, int64_t wy)
{
    if (!zg || !zg->cells || wx < zg->ox || wy < zg->oy)
        return -1;
    uint64_t gx = (uint64_t)(wx - zg->ox) / zg->cw;
    uint64_t gy = (uint64_t)(wy - zg->oy) / zg->ch;
    if (gx >= zg->mw || gy >= zg->mh)
        return -1;
    return (int32_t)zg->cells[gy * (size_t)zg->mw + gx];
}

static bool compute_anim_screen_box(struct inq_world *world, const struct inq_ani *ani,
                                    size_t fidx, int64_t off_x, int64_t off_y,
                                    uint32_t vw, uint32_t vh,
                                    int64_t *x0, int64_t *y0, int64_t *x1, int64_t *y1)
{
    int64_t bx = (int64_t)ani->box[0] + off_x;
    int64_t by = (int64_t)ani->box[1] + off_y;
    const struct inq_ani_frame *frame = &ani->frames[fidx];
    if (frame->has_quad) {
        int64_t min_x = frame->quad[0];
        int64_t max_x = frame->quad[0];
        int64_t min_y = frame->quad[1];
        int64_t max_y = frame->quad[1];
        for (size_t k = 1; k < 4; ++k) {
            int64_t qx = frame->quad[k * 2];
            int64_t qy = frame->quad[k * 2 + 1];
            if (qx < min_x) min_x = qx;
            if (qx > max_x) max_x = qx;
            if (qy < min_y) min_y = qy;
            if (qy > max_y) max_y = qy;
        }
        *x0 = min_x + bx;
        *y0 = min_y + by;
        *x1 = max_x + bx + 1;
        *y1 = max_y + by + 1;
    } else if (ani->box[2] > 0 && ani->box[3] > 0) {
        *x0 = bx;
        *y0 = by;
        *x1 = bx + ani->box[2];
        *y1 = by + ani->box[3];
    } else {
        uint32_t sw = 0u, sh = 0u;
        if (!probe_ani_frame_dims(world, frame, &sw, &sh))
            return false;
        *x0 = bx;
        *y0 = by;
        *x1 = bx + (int64_t)sw;
        *y1 = by + (int64_t)sh;
    }
    return (*x1 > 0 && *x0 < (int64_t)vw && *y1 > 0 && *y0 < (int64_t)vh);
}

static void collect_node_anims(struct fg_collect *ctx, const char *node_name,
                               const struct inq_lgfx_widget *widgets, size_t widget_count,
                               const struct inq_ani *anims, size_t anim_count, size_t vis_count,
                               uint8_t muc_filter, size_t muc_primary_idx,
                               const int32_t rect[4], const int16_t *zgrid_cells,
                               uint32_t zmw, uint32_t zmh, uint32_t zcw, uint32_t zch,
                               bool is_root)
{
    bool foliage = ctx->world->enhanced_gfx &&
        (strstr(node_name, "tree") || strstr(node_name, "Tree") ||
         strstr(node_name, "foliage") || strstr(node_name, "Foliage"));
    struct world_zgrid_ref node_zgrid = compute_zgrid_ref(is_root, rect, zgrid_cells,
                                                           zmw, zmh, zcw, zch);
    size_t vis_end = vis_count <= anim_count ? vis_count : anim_count;
    for (size_t i = 0; i < anim_count; ++i) {
        if (muc_filter == 1u && anims[i].frame_count > 1u)
            continue;
        if (muc_filter == 2u && anims[i].frame_count > 1u && i != muc_primary_idx)
            continue;
        bool hide = false;
        int fixed_frame = -1;
        object_anim_state(ctx->world, node_name, widgets, widget_count, i, &hide, &fixed_frame);
        if (hide)
            continue;
        const struct inq_ani *ani = &anims[i];
        if (!ani->enabled || !ani->frames || ani->frame_count == 0u)
            continue;
        size_t fidx = resolve_node_anim_frame(fixed_frame, ani->frame_count, ctx->world->tick);
        size_t fx_idx = select_fx_keyframe(ani, ctx->world->tick);

        uint32_t cmd0 = ctx->scene->count;
        if (i < vis_end) {
            if (ani->blend_flags == 0xc8u) {
                if (level_anim_visible(ani, fidx, ctx->off_x, ctx->off_y, ctx->vw, ctx->vh)) {
                    ctx->has_lightmap_masks = true;
                    push_ani_frame(ctx->scene, ctx->world, 1u, 2000000 + ctx->lm_seq++, ani, fidx, fx_idx, true, ctx->off_x, ctx->off_y, ctx->vw, ctx->vh);
                }
            } else {
                push_ani_frame(ctx->scene, ctx->world, 0u, ctx->bg_seq++, ani, fidx, fx_idx, true, ctx->off_x, ctx->off_y, ctx->vw, ctx->vh);
            }
        } else {
            if (ani->blend_flags == 0xc8u) {
                if (level_anim_visible(ani, fidx, ctx->off_x, ctx->off_y, ctx->vw, ctx->vh)) {
                    ctx->has_lightmap_masks = true;
                    push_ani_frame(ctx->scene, ctx->world, 1u, 2000000 + ctx->lm_seq++, ani, fidx, fx_idx, true, ctx->off_x, ctx->off_y, ctx->vw, ctx->vh);
                }
            } else if (!ani->has_zgrid && (ani->blend_mode == 0x29u || ani->blend_mode == 0x23u || ani->blend_mode == 0x25u || (ani->blend_mode == 0x22u && ani->blend_flags != 0xc8u))) {
                push_ani_frame(ctx->scene, ctx->world, 1u, 1000000 + ctx->pl_seq++, ani, fidx, fx_idx, true, ctx->off_x, ctx->off_y, ctx->vw, ctx->vh);
            } else {
                int64_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
                if (compute_anim_screen_box(ctx->world, ani, fidx, ctx->off_x, ctx->off_y, ctx->vw, ctx->vh, &x0, &y0, &x1, &y1)) {
                    int64_t fallback_y = (int64_t)ani->box[1] + ani->box[3];
                    if (ctx->fg && ctx->fg_count < FG_SORT_MAX) {
                        struct fg_item *item = &ctx->fg[ctx->fg_count++];
                        memset(item, 0, sizeof(*item));
                        item->kind = FG_ANIM;
                        item->x0 = x0; item->y0 = y0; item->x1 = x1; item->y1 = y1;
                        item->world_x = 0; item->world_y = 0;
                        item->fallback_y = fallback_y;
                        item->node_id = ctx->node_seq;
                        item->anim_idx = i;
                        item->zgrid = node_zgrid;
                        item->ani = ani;
                        item->fidx = fidx;
                        item->fx_idx = fx_idx;
                        if (foliage) {
                            uint64_t seed = ((uint64_t)ctx->node_seq << 32) ^ (uint64_t)i;
                            int32_t sway = inq_world_tree_sway_px(ctx->world, seed,
                                ctx->world->tick * UINT64_C(33));
                            item->x0 += sway;
                            item->x1 += sway;
                        }
                    } else {
                        push_ani_frame(ctx->scene, ctx->world, 1u, clamp_i32(500000 + fallback_y), ani, fidx, fx_idx, true, ctx->off_x, ctx->off_y, ctx->vw, ctx->vh);
                    }
                }
            }
        }
        if (ctx->world->enhanced_gfx && ctx->light_pos_count < 32u) {
            for (uint32_t c = cmd0; c < ctx->scene->count; ++c) {
                if (ctx->scene->cmds[c].blend != INQ_BLEND_LIGHTMAP_ADD)
                    continue;
                int64_t x0, y0, x1, y1;
                if (!compute_anim_screen_box(ctx->world, ani, fidx, ctx->off_x, ctx->off_y,
                                             ctx->vw, ctx->vh, &x0, &y0, &x1, &y1))
                    continue;
                int32_t cx = clamp_i32(x0 + (x1 - x0) / 2);
                int32_t cy = clamp_i32(y0 + (y1 - y0) / 2);
                bool duplicate = false;
                for (size_t j = 0; j < ctx->light_pos_count; ++j) {
                    int64_t dx = (int64_t)cx - ctx->light_pos_x[j];
                    int64_t dy = (int64_t)cy - ctx->light_pos_y[j];
                    if (llabs(dx) + llabs(dy) < 28) { duplicate = true; break; }
                }
                if (!duplicate) {
                    size_t j = ctx->light_pos_count++;
                    ctx->light_pos_x[j] = cx;
                    ctx->light_pos_y[j] = cy;
                }
                break;
            }
        }
        inq_scene_apply_subpixel_range(ctx->scene, cmd0, ctx->cam_sub_x, ctx->cam_sub_y);
    }
}

static void collect_level_node(struct fg_collect *ctx, const struct inq_lgfx_node *node,
                               bool is_root, uint32_t depth)
{
    ctx->node_seq++;
    size_t muc_primary_idx = SIZE_MAX;
    uint8_t muc_filter = level_node_muc_filter(ctx->world, node, &muc_primary_idx);
    collect_node_anims(ctx, node->name, node->widgets, node->widget_count,
                       node->anims, node->anim_count, node->visible_anim_count,
                       muc_filter, muc_primary_idx, node->rect, node->zgrid_cells,
                       node->zgrid_mw, node->zgrid_mh, node->zgrid_cw, node->zgrid_ch, is_root);

    if (depth + 1u < LEVEL_RECUR_MAX && node->child_count > 0u) {
        size_t count = node->child_count;
        size_t active_at = ctx->active_used;
        size_t needed = active_at + count;
        bool *overflow_active = needed > 1024u ? malloc(count * sizeof(bool)) : NULL;
        if (ctx->scratch && (needed <= 1024u || overflow_active)) {
            bool *child_active = overflow_active ? overflow_active : ctx->scratch->active_scratch + active_at;
            ctx->active_used = needed;
            select_level_children(ctx->world, node->children, count, false, ctx->vw, ctx->vh, child_active);
            for (size_t c = 0; c < count; ++c) {
                if (child_active[c]) {
                    collect_level_node(ctx, &node->children[c], false, depth + 1u);
                }
            }
            ctx->active_used = active_at;
        }
        free(overflow_active);
    }
}

static void collect_actors_into_fg(struct fg_collect *ctx)
{
    struct inq_world *world = ctx->world;
    struct inq_scene *scene = ctx->scene;
    uint32_t vw = ctx->vw;
    uint32_t vh = ctx->vh;

    for (size_t n = 0; n < world->npc_count; ++n) {
        const struct inq_world_npc *npc = &world->npcs[n];
        if (npc->chr_index < 0 || (size_t)npc->chr_index >= world->chr_count)
            continue;
        int32_t nx = world_render_npc_x(world, n);
        int32_t ny = world_render_npc_y(world, n);
        float sub_x = ctx->cam_sub_x, sub_y = ctx->cam_sub_y;
        if (world->interp_valid && world->render_alpha_q16 < 65536u) {
            sub_x += (float)(render_lerp_f(world->prev_npc_x[n], npc->x, world->render_alpha_q16) - nx);
            sub_y += (float)(render_lerp_f(world->prev_npc_y[n], npc->y, world->render_alpha_q16) - ny);
        }
        int64_t sx = nx + ctx->off_x;
        int64_t sy = ny + ctx->off_y;
        if (sx < -200 || sx >= (int64_t)vw + 200 ||
            sy < -160 || sy >= (int64_t)vh + 260)
            continue;
        bool flip_x = false;
        bool use_box = false;
        const struct inq_chr_slot *slot = NULL;
        size_t fidx = 0u;
        const char *path = npc_combat_frame_path(&world->chrs[npc->chr_index].chr, npc,
                                                 world->tick, &flip_x, &slot, &fidx,
                                                 &use_box);
        struct inq_surface_view sv;
        const struct inq_ani_frame *frame =
            slot && slot->ani.frame_count > fidx && slot->ani.frames[fidx].cache_key != 0u &&
            path == slot->ani.frames[fidx].path ? &slot->ani.frames[fidx] : NULL;
        if (!path || !(frame ? probe_ani_frame_dims(world, frame, &sv.w, &sv.h)
                             : probe_sprite_dims(world, path, &sv.w, &sv.h)))
            continue;
        int64_t draw_x = sx - (int64_t)(sv.w / 2u);
        int64_t draw_y = sy - (int64_t)sv.h + 8;
        if (slot && slot->ani.frame_count > fidx &&
            (slot->ani.box[2] > 0 || slot->ani.box[3] > 0)) {
            bool flying = (int64_t)slot->ani.box[1] + slot->ani.box[3] <= -5;
            if (use_box || flying) {
                draw_y = sy + (int64_t)slot->ani.box[1] + slot->ani.frames[fidx].dy;
                int64_t offset_x = (int64_t)slot->ani.box[0] + slot->ani.frames[fidx].dx;
                draw_x = flip_x ? sx - (offset_x + (int64_t)sv.w) : sx + offset_x;
            }
        }
        if (!actor_visible(draw_x, draw_y, sv.w, sv.h, vw, vh))
            continue;
        if (!(frame ? load_ani_frame_sprite(world, frame, &sv)
                    : load_sprite(world, path, false, &sv)))
            continue;

        uint32_t cmd0 = scene->count;
        bool is_party = inq_world_is_party_member(world, n);
        if ((is_party || (npc->hostile && npc->hp < npc->max_hp)) && !npc->dead && npc->max_hp > 0) {
            struct inq_rgba8 color = npc->hostile
                ? (struct inq_rgba8){ 200u, 40u, 42u, 255u }
                : (npc->is_summon ? (struct inq_rgba8){ 70u, 170u, 235u, 255u }
                                  : (struct inq_rgba8){ 55u, 195u, 75u, 255u });
            int32_t hp = npc->hp > npc->max_hp ? npc->max_hp : npc->hp;
            int64_t y = draw_y - 6;
            (void)inq_scene_push_rect(scene, 2u, 0,
                (struct inq_rect_i32){ clamp_i32(sx - 18), clamp_i32(y), 36u, 4u },
                (struct inq_rgba8){ 35u, 18u, 20u, 255u });
            uint32_t fill_w = hp > 0 ? (uint32_t)((int64_t)hp * 34 / npc->max_hp) : 0u;
            if (fill_w > 0u)
                (void)inq_scene_push_rect(scene, 2u, 0,
                    (struct inq_rect_i32){ clamp_i32(sx - 17), clamp_i32(y + 1), fill_w, 2u },
                    color);
        }

        if (ctx->fg && ctx->fg_count < FG_SORT_MAX) {
            struct fg_item *item = &ctx->fg[ctx->fg_count++];
            memset(item, 0, sizeof(*item));
            item->sv = sv;
            item->kind = FG_NPC;
            item->npc_idx = n;
            item->x0 = draw_x; item->y0 = draw_y;
            item->x1 = draw_x + (int64_t)sv.w; item->y1 = draw_y + (int64_t)sv.h;
            item->world_x = nx; item->world_y = ny;
            item->fallback_y = ny;
            item->path = path; item->flip_x = flip_x;
            item->draw_x = draw_x; item->draw_y = draw_y;
            item->sub_x = sub_x; item->sub_y = sub_y;
        } else {
            int32_t sort = clamp_i32(INT64_C(500000) + ny);
            if (world->enhanced_gfx) {
                if (!npc->dead && npc->combat_state != INQ_NPC_DEAD)
                    push_contact_shadow(scene, sort, sx, sy);
            }
            push_actor_tinted(scene, sort, sv, draw_x, draw_y, flip_x, vw, vh, hit_tint(white, world->combat_feedback_enabled, world->npc_hit_flash_s[n]));
        }
        inq_scene_apply_subpixel_range(scene, cmd0, sub_x, sub_y);
    }

    for (size_t i = 0; i < world->ground_item_count; ++i) {
        const struct inq_world_item *item = &world->ground_items[i];
        if (item->collected || item->kind != 0u)
            continue;
        int64_t x = item->x + ctx->off_x;
        int64_t y = item->y + ctx->off_y;
        if (x < -16 || y < -16 || x > (int64_t)vw + 16 || y > (int64_t)vh + 16)
            continue;
        if (ctx->fg && ctx->fg_count < FG_SORT_MAX) {
            struct fg_item *it = &ctx->fg[ctx->fg_count++];
            memset(it, 0, sizeof(*it));
            it->kind = FG_ITEM;
            it->x0 = x - 3; it->y0 = y - 3;
            it->x1 = x + 3; it->y1 = y + 3;
            it->world_x = item->x; it->world_y = item->y;
            it->fallback_y = item->y;
            it->draw_x = x; it->draw_y = y;
            it->sub_x = ctx->cam_sub_x; it->sub_y = ctx->cam_sub_y;
        } else {
            uint32_t cmd0 = scene->count;
            (void)inq_scene_push_rect(scene, 1u, clamp_i32(500000 + item->y),
                                      (struct inq_rect_i32){ clamp_i32(x - 3), clamp_i32(y - 3), 6u, 6u },
                                      (struct inq_rgba8){ 80u, 55u, 20u, 220u });
            (void)inq_scene_push_rect(scene, 1u, clamp_i32(500000 + item->y),
                                      (struct inq_rect_i32){ clamp_i32(x - 2), clamp_i32(y - 2), 4u, 4u },
                                      (struct inq_rgba8){ 235u, 195u, 70u, 245u });
            inq_scene_apply_subpixel_range(scene, cmd0, ctx->cam_sub_x, ctx->cam_sub_y);
        }
    }

    if (inq_world_ensure_player_sprite(world) && world->player_rgba &&
        world->player_w > 0u && world->player_h > 0u) {
        int32_t px = world_render_player_x(world);
        int32_t py = world_render_player_y(world);
        float sub_x = ctx->cam_sub_x, sub_y = ctx->cam_sub_y;
        if (world->interp_valid && world->render_alpha_q16 < 65536u) {
            sub_x += (float)(render_lerp_f(world->prev_player_x, world->player_x, world->render_alpha_q16) - px);
            sub_y += (float)(render_lerp_f(world->prev_player_y, world->player_y, world->render_alpha_q16) - py);
        }
        int64_t sx = px + ctx->off_x + world->player_off_x;
        int64_t sy = py + ctx->off_y + world->player_off_y;
        if (actor_visible(sx, sy, world->player_w, world->player_h, vw, vh)) {
            if (ctx->fg && ctx->fg_count < FG_SORT_MAX) {
                struct fg_item *it = &ctx->fg[ctx->fg_count++];
                memset(it, 0, sizeof(*it));
                it->kind = FG_PLAYER;
                it->x0 = sx; it->y0 = sy;
                it->x1 = sx + (int64_t)world->player_w; it->y1 = sy + (int64_t)world->player_h;
                it->world_x = px; it->world_y = py;
                it->fallback_y = py;
                it->draw_x = sx; it->draw_y = sy;
                it->sub_x = sub_x; it->sub_y = sub_y;
            } else {
                struct inq_surface_view sv = {
                    world->player_rgba, world->player_w, world->player_h,
                    world->player_w * 4u, world->player_cache_id
                };
                uint32_t cmd0 = scene->count;
                int32_t sort = clamp_i32(INT64_C(500000) + py);
                if (world->enhanced_gfx) {
                    if (world->hp > 0)
                        push_contact_shadow(scene, sort, px + ctx->off_x, py + ctx->off_y);
                }
                push_actor_tinted(scene, sort, sv, sx, sy, false, vw, vh,
                                  hit_tint(world->stealth_active ? (struct inq_rgba8){ 145u, 165u, 200u, 140u } : white, world->combat_feedback_enabled, world->player_hit_flash_s));
                inq_scene_apply_subpixel_range(scene, cmd0, sub_x, sub_y);
            }
        }
    }
}

static bool fg_index_less(const struct fg_sort_scratch *sc, uint32_t a, uint32_t b)
{
    const struct fg_item *left = &sc->fg[a];
    const struct fg_item *right = &sc->fg[b];
    if (left->fallback_y != right->fallback_y)
        return left->fallback_y < right->fallback_y;
    if ((left->kind != FG_ANIM) != (right->kind != FG_ANIM))
        return (left->kind != FG_ANIM) < (right->kind != FG_ANIM);
    if (left->node_id != right->node_id)
        return left->node_id < right->node_id;
    if (left->anim_idx != right->anim_idx)
        return left->anim_idx < right->anim_idx;
    return a < b;
}

static void heap_push(struct fg_sort_scratch *sc, uint32_t index)
{
    size_t pos = sc->heap_len++;
    while (pos > 0u) {
        size_t parent = (pos - 1u) / 2u;
        if (!fg_index_less(sc, index, sc->heap[parent]))
            break;
        sc->heap[pos] = sc->heap[parent];
        pos = parent;
    }
    sc->heap[pos] = index;
}

static uint32_t heap_pop(struct fg_sort_scratch *sc)
{
    uint32_t best = sc->heap[0];
    uint32_t tail = sc->heap[--sc->heap_len];
    size_t pos = 0u;
    for (size_t child = 1u; child < sc->heap_len; child = pos * 2u + 1u) {
        size_t right = child + 1u;
        if (right < sc->heap_len && fg_index_less(sc, sc->heap[right], sc->heap[child]))
            child = right;
        if (!fg_index_less(sc, sc->heap[child], tail))
            break;
        sc->heap[pos] = sc->heap[child];
        pos = child;
    }
    sc->heap[pos] = tail;
    return best;
}

static void emit_fg_sorted(struct fg_collect *ctx, struct fg_sort_scratch *sc)
{
    size_t N = ctx->fg_count;
    if (N == 0u || !sc)
        return;
    struct fg_item *fg = sc->fg;
    struct inq_scene *scene = ctx->scene;
    struct inq_world *world = ctx->world;

    size_t words = (N + 63u) / 64u;
    uint64_t *adj = sc->adj;
    uint32_t *indeg = sc->indeg;
    bool *emitted = sc->emitted;
    memset(adj, 0, N * words * sizeof(*adj));
    memset(indeg, 0, N * sizeof(*indeg));
    memset(emitted, 0, N * sizeof(*emitted));
    sc->heap_len = 0u;

    size_t anim_n = ctx->anim_count <= N ? ctx->anim_count : 0u;
    struct inq_hash64 hash;
    inq_hash64_init(&hash);
    inq_hash64_u32_le(&hash, world->level_gen);
    inq_hash64_u64_le(&hash, (uint64_t)anim_n);
    for (size_t i = 0; i < anim_n; ++i) {
        inq_hash64_u32_le(&hash, fg[i].node_id);
        inq_hash64_u64_le(&hash, (uint64_t)fg[i].anim_idx);
        inq_hash64_i64_le(&hash, fg[i].fallback_y);
        inq_hash64_i64_le(&hash, fg[i].x0 - ctx->off_x);
        inq_hash64_i64_le(&hash, fg[i].y0 - ctx->off_y);
        inq_hash64_i64_le(&hash, fg[i].x1 - ctx->off_x);
        inq_hash64_i64_le(&hash, fg[i].y1 - ctx->off_y);
    }
    uint64_t anim_hash = inq_hash64_finish(&hash);
    bool cache_hit = sc->anim_cache_valid && sc->cached_level_gen == world->level_gen &&
                     sc->cached_anim_count == anim_n && sc->cached_words == words &&
                     sc->cached_anim_hash == anim_hash;
    if (cache_hit) {
        memcpy(adj, sc->cached_anim_adj, anim_n * words * sizeof(*adj));
        memcpy(indeg, sc->cached_anim_indeg, anim_n * sizeof(*indeg));
    }

    if (!cache_hit) {
        for (size_t i = 1; i < anim_n; ++i) {
            if (fg[i].kind == FG_ANIM && fg[i - 1].kind == FG_ANIM && fg[i].node_id == fg[i - 1].node_id) {
                size_t from = i - 1;
                size_t to = i;
                size_t w = to / 64u;
                uint64_t bit = 1ULL << (to % 64u);
                if (!(adj[from * words + w] & bit)) {
                    adj[from * words + w] |= bit;
                    indeg[to]++;
                }
            }
        }
    }

    for (unsigned phase = 0; phase < 2u; ++phase) {
        if (phase != 0u || !cache_hit) {
            size_t limit = phase == 0u ? anim_n : N;
            for (size_t i = 0; i < limit; ++i) {
                size_t first = phase == 0u ? i + 1u : (i < anim_n ? anim_n : i + 1u);
                for (size_t j = first; j < limit; ++j) {
                    const struct fg_item *a = &fg[i];
                    const struct fg_item *b = &fg[j];
                    if (a->x0 < b->x1 && b->x0 < a->x1 && a->y0 < b->y1 && b->y0 < a->y1) {
                        size_t from, to;
                        if (a->kind == FG_ANIM && b->kind != FG_ANIM) {
                            int32_t K = zgrid_lookup_k(&a->zgrid, b->world_x, b->world_y);
                            bool anim_first = (K >= 0) ? ((int32_t)a->anim_idx < K) : (a->fallback_y <= b->world_y);
                            from = anim_first ? i : j;
                            to = anim_first ? j : i;
                        } else if (a->kind != FG_ANIM && b->kind == FG_ANIM) {
                            int32_t K = zgrid_lookup_k(&b->zgrid, a->world_x, a->world_y);
                            bool anim_first = (K >= 0) ? ((int32_t)b->anim_idx < K) : (b->fallback_y <= a->world_y);
                            from = anim_first ? j : i;
                            to = anim_first ? i : j;
                        } else if (a->kind != FG_ANIM && b->kind != FG_ANIM) {
                            bool i_first = (a->world_y <= b->world_y);
                            from = i_first ? i : j;
                            to = i_first ? j : i;
                        } else {
                            bool i_first;
                            if (a->fallback_y != b->fallback_y)
                                i_first = a->fallback_y < b->fallback_y;
                            else if (a->node_id != b->node_id)
                                i_first = a->node_id < b->node_id;
                            else
                                i_first = a->anim_idx <= b->anim_idx;
                            from = i_first ? i : j;
                            to = i_first ? j : i;
                        }
                        size_t w = to / 64u;
                        uint64_t bit = 1ULL << (to % 64u);
                        if (!(adj[from * words + w] & bit)) {
                            adj[from * words + w] |= bit;
                            indeg[to]++;
                        }
                    }
                }
            }
        }
        if (phase == 0u && !cache_hit) {
            memcpy(sc->cached_anim_adj, adj, anim_n * words * sizeof(*adj));
            memcpy(sc->cached_anim_indeg, indeg, anim_n * sizeof(*indeg));
            sc->cached_level_gen = world->level_gen;
            sc->cached_anim_count = anim_n;
            sc->cached_words = words;
            sc->cached_anim_hash = anim_hash;
            sc->anim_cache_valid = true;
        }
    }

    for (size_t k = 0; k < N; ++k) {
        if (indeg[k] == 0u)
            heap_push(sc, (uint32_t)k);
    }

    for (size_t step = 0; step < N; ++step) {
        int best = -1;
        while (sc->heap_len > 0u) {
            uint32_t index = heap_pop(sc);
            if (!emitted[index]) {
                best = (int)index;
                break;
            }
        }

        if (best < 0) {
            for (size_t k = 0; k < N; ++k) {
                if (emitted[k])
                    continue;
                if (best < 0) {
                    best = (int)k;
                } else {
                    if (indeg[k] < indeg[best]) {
                        best = (int)k;
                    } else if (indeg[k] == indeg[best]) {
                        if (fg[k].fallback_y < fg[best].fallback_y) {
                            best = (int)k;
                        } else if (fg[k].fallback_y == fg[best].fallback_y && k < (size_t)best) {
                            best = (int)k;
                        }
                    }
                }
            }
        }

        emitted[best] = true;
        const struct fg_item *item = &fg[best];
        int32_t ys = (int32_t)step;

        uint32_t cmd0 = scene->count;
        if (item->kind == FG_ANIM) {
            push_ani_frame(scene, world, 1u, ys, item->ani, item->fidx, item->fx_idx, true, ctx->off_x, ctx->off_y, ctx->vw, ctx->vh);
        } else if (item->kind == FG_NPC) {
            struct inq_surface_view sv;
            if (world->enhanced_gfx) {
                const struct inq_world_npc *npc = &world->npcs[item->npc_idx];
                if (!npc->dead && npc->combat_state != INQ_NPC_DEAD)
                    push_contact_shadow(scene, ys, item->world_x + ctx->off_x,
                                        item->world_y + ctx->off_y);
            }
            if (item->sv.rgba != NULL) {
                push_actor_tinted(scene, ys, item->sv, item->draw_x, item->draw_y, item->flip_x, ctx->vw, ctx->vh, hit_tint(white, world->combat_feedback_enabled, world->npc_hit_flash_s[item->npc_idx]));
            } else if (load_sprite(world, item->path, false, &sv)) {
                push_actor_tinted(scene, ys, sv, item->draw_x, item->draw_y, item->flip_x, ctx->vw, ctx->vh, hit_tint(white, world->combat_feedback_enabled, world->npc_hit_flash_s[item->npc_idx]));
            }
        } else if (item->kind == FG_ITEM) {
            (void)inq_scene_push_rect(scene, 1u, ys,
                                      (struct inq_rect_i32){ clamp_i32(item->draw_x - 3), clamp_i32(item->draw_y - 3), 6u, 6u },
                                      (struct inq_rgba8){ 80u, 55u, 20u, 220u });
            (void)inq_scene_push_rect(scene, 1u, ys,
                                      (struct inq_rect_i32){ clamp_i32(item->draw_x - 2), clamp_i32(item->draw_y - 2), 4u, 4u },
                                      (struct inq_rgba8){ 235u, 195u, 70u, 245u });
        } else if (item->kind == FG_PLAYER) {
            if (world->enhanced_gfx) {
                if (world->hp > 0)
                    push_contact_shadow(scene, ys, item->world_x + ctx->off_x,
                                        item->world_y + ctx->off_y);
            }
            struct inq_surface_view sv = {
                world->player_rgba, world->player_w, world->player_h,
                world->player_w * 4u, world->player_cache_id
            };
            push_actor_tinted(scene, ys, sv, item->draw_x, item->draw_y, false, ctx->vw, ctx->vh,
                              hit_tint(world->stealth_active ? (struct inq_rgba8){ 145u, 165u, 200u, 140u } : white, world->combat_feedback_enabled, world->player_hit_flash_s));
        }

        inq_scene_apply_subpixel_range(scene, cmd0,
            item->kind == FG_ANIM || item->kind == FG_ITEM ? ctx->cam_sub_x : item->sub_x,
            item->kind == FG_ANIM || item->kind == FG_ITEM ? ctx->cam_sub_y : item->sub_y);

        for (size_t w = 0; w < words; ++w) {
            uint64_t mask = adj[best * words + w];
#if defined(__GNUC__) || defined(__clang__)
            while (mask != 0u) {
                unsigned b = (unsigned)__builtin_ctzll(mask);
                mask &= mask - 1u;
#else
            for (unsigned b = 0u; b < 64u && mask != 0u; ++b, mask >>= 1u) {
                if ((mask & 1u) == 0u) continue;
#endif
                size_t target = w * 64u + (size_t)b;
                if (target < N && indeg[target] > 0u && --indeg[target] == 0u &&
                    !emitted[target])
                    heap_push(sc, (uint32_t)target);
            }
        }
    }

}

static enum inq_gfx_biome classify_gfx_biome(const struct inq_world *world)
{
    if (!world || !world->enhanced_gfx) return INQ_BIOME_NONE;
    if (!world->level_outdoor) return INQ_BIOME_DUNGEON;
    if (prefix_eq_ci(world->level_name, "glat", 4u)) return INQ_BIOME_RAIN;
    if (prefix_eq_ci(world->level_name, "alvaron", 7u) ||
        prefix_eq_ci(world->level_name, "alv", 3u) ||
        prefix_eq_ci(world->level_name, "ctd", 3u)) return INQ_BIOME_ASH;
    return INQ_BIOME_FOREST;
}

static void push_ambient_effects(const struct fg_collect *ctx)
{
    const struct inq_world *world = ctx->world;
    struct inq_scene *scene = ctx->scene;
    enum inq_gfx_biome biome = classify_gfx_biome(world);
    double tick_f = world_render_tick_f(world);
    float phase = (float)fmod(tick_f, 128.0) * (6.283185307f / 128.0f);
    uint32_t first = scene->count;
    if (biome == INQ_BIOME_DUNGEON) {
        for (size_t i = 0; i < ctx->light_pos_count; ++i) {
            if (INQ_SCENE_MAX_CMDS - scene->count < 200u) break;
            float f = sinf(phase * 3.0f + (float)i * 1.3f) * 0.65f +
                      sinf(phase * 7.0f + (float)i * 2.1f) * 0.35f;
            push_glow(scene, ctx->light_pos_x[i], ctx->light_pos_y[i],
                      48 + (int)(5.0f * f), 40 + (int)(4.0f * f),
                      (struct inq_rgba8){255u, 162u, 56u, (uint8_t)(30.0f + 7.0f * f)});
        }
    }
    for (size_t i = 0; i < world->object_count; ++i) {
        if (INQ_SCENE_MAX_CMDS - scene->count < 200u) break;
        const struct inq_world_object *obj = &world->objects[i];
        int64_t x = obj->x + ctx->off_x, y = obj->y + ctx->off_y;
        if (obj->kind != INQ_OBJ_PORTAL || x < 0 || y < 0 ||
            x >= ctx->vw || y >= ctx->vh || !inq_world_object_is_active(world, obj))
            continue;
        float pulse = sinf(phase + (float)(i % 16u) * 0.39f);
        push_glow(scene, x, y - 10, 23 + (int)(3.0f * pulse), 19,
                  (struct inq_rgba8){155u, 177u, 255u, (uint8_t)(15.0f + 5.0f * pulse)});
    }
    inq_scene_apply_subpixel_range(scene, first, ctx->cam_sub_x, ctx->cam_sub_y);

    double span_x = (double)ctx->vw + 8.0, span_y = (double)ctx->vh + 8.0;
    double cam_xf = 0.0, cam_yf = 0.0;
    world_render_cam_f(world, &cam_xf, &cam_yf);
    uint32_t count = biome == INQ_BIOME_DUNGEON || biome == INQ_BIOME_RAIN ? 48u : 56u;
    for (uint32_t i = 0; i < count; ++i) {
        if (INQ_SCENE_MAX_CMDS - scene->count < 200u) break;
        uint32_t hash = (i + 1u) * UINT32_C(0x9e3779b9);
        hash ^= hash >> 16;
        hash *= UINT32_C(0x85ebca6b);
        hash ^= hash >> 13;
        double x_f = fmod((double)hash + tick_f * (1u + (hash & 3u)) / 24.0 - cam_xf * 0.85, span_x);
        double y_f = fmod((double)(hash >> 8) - tick_f * (1u + ((hash >> 2) & 1u)) / 8.0 - cam_yf * 0.85, span_y);
        if (x_f < 0.0) x_f += span_x;
        if (y_f < 0.0) y_f += span_y;
        struct inq_rgba8 color;
        uint32_t w = 2u, h = 2u;
        if (biome == INQ_BIOME_RAIN) {
            x_f = fmod((double)hash + tick_f * 2.0 - cam_xf * 0.85, span_x);
            y_f = fmod((double)(hash >> 8) + tick_f * 7.0 - cam_yf * 0.85, span_y);
            if (x_f < 0.0) x_f += span_x;
            if (y_f < 0.0) y_f += span_y;
        }
        int64_t x = (int64_t)floor(x_f) - 4;
        int64_t y = (int64_t)floor(y_f) - 4;
        uint32_t particle_first = scene->count;
        if (biome == INQ_BIOME_RAIN) {
            color = (struct inq_rgba8){205u, 226u, 250u, (uint8_t)(68u + hash % 51u)};
            for (int j = 0; j < 4; ++j)
                (void)inq_scene_push_rect(scene, 2u, -2,
                    (struct inq_rect_i32){clamp_i32(x - j * 2), clamp_i32(y + j * 4), 1u, 4u}, color);
        } else if (biome == INQ_BIOME_FOREST && i >= 48u) {
            w = 3u; color = (struct inq_rgba8){255u, 238u, 162u, (uint8_t)(68u + hash % 59u)};
        } else if (biome == INQ_BIOME_FOREST) {
            color = (struct inq_rgba8){255u, 238u, 162u, (uint8_t)(68u + hash % 59u)};
        } else if (biome == INQ_BIOME_ASH) {
            w = 2u + (i & 1u);
            color = (struct inq_rgba8){255u, 130u, 36u, (uint8_t)(125u + hash % 91u)};
        } else {
            color = (struct inq_rgba8){255u, 185u, 78u, (uint8_t)(86u + hash % 80u)};
        }
        if (biome != INQ_BIOME_RAIN)
            (void)inq_scene_push_rect(scene, 2u, -2,
                (struct inq_rect_i32){clamp_i32(x), clamp_i32(y), w, h}, color);
        inq_scene_apply_subpixel_range(scene, particle_first,
                                       (float)(x_f - floor(x_f)), (float)(y_f - floor(y_f)));
    }
}

static void push_world_layer0_and_layer1(struct inq_scene *scene, struct inq_world *world,
                                         uint32_t vw, uint32_t vh)
{
    struct fg_collect ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.scene = scene;
    ctx.world = world;
    int32_t cam_xi = world_render_cam_x(world), cam_yi = world_render_cam_y(world);
    double cam_xf = 0.0, cam_yf = 0.0;
    world_render_cam_f(world, &cam_xf, &cam_yf);
    ctx.cam_sub_x = (float)((double)cam_xi - cam_xf);
    ctx.cam_sub_y = (float)((double)cam_yi - cam_yf);
    if (scene->world_subpan_active)
        ctx.cam_sub_x = ctx.cam_sub_y = 0.0f;
    ctx.off_x = -(int64_t)cam_xi;
    ctx.off_y = -(int64_t)cam_yi;
    ctx.vw = vw;
    ctx.vh = vh;
    if (!world->fg_scratch) {
        world->fg_scratch = calloc(1, sizeof(struct fg_sort_scratch));
        world->fg_scratch_free = free;
    }
    struct fg_sort_scratch *sc = world->fg_scratch;
    ctx.scratch = sc;
    ctx.fg = sc ? sc->fg : NULL;

    const struct inq_lgfx *gfx = &world->level_gfx;
    if (gfx->anim_count > 0u) {
        uint32_t root_vis = (uint32_t)gfx->root_layout[17] |
                            ((uint32_t)gfx->root_layout[18] << 8) |
                            ((uint32_t)gfx->root_layout[19] << 16) |
                            ((uint32_t)gfx->root_layout[20] << 24);
        ctx.node_seq++;
        collect_node_anims(&ctx, gfx->root_name, gfx->widgets, gfx->widget_count,
                           gfx->anims, gfx->anim_count, (size_t)root_vis,
                           0u, SIZE_MAX, gfx->root_rect, gfx->zgrid_cells,
                           gfx->zgrid_mw, gfx->zgrid_mh, gfx->zgrid_cw, gfx->zgrid_ch, true);
    }

    size_t count = gfx->child_count;
    if (count > 0u) {
        bool *overflow_active = count > 1024u ? malloc(count * sizeof(bool)) : NULL;
        if (sc && (count <= 1024u || overflow_active)) {
            bool *active = overflow_active ? overflow_active : sc->active_scratch;
            select_level_children(world, gfx->children, count, true, vw, vh, active);
            for (size_t c = 0; c < count; ++c) {
                if (active[c]) {
                    collect_level_node(&ctx, &gfx->children[c], false, 0u);
                }
            }
        }
        free(overflow_active);
    }

    ctx.anim_count = ctx.fg_count;
    collect_actors_into_fg(&ctx);
    emit_fg_sorted(&ctx, sc);

    push_projectiles(scene, world);
    if (world->enhanced_gfx) {
        scene->gfx_biome = (uint8_t)classify_gfx_biome(world);
        scene->gfx_time = (float)fmod(world_render_tick_f(world) / 30.0, 17.951958);
        push_ambient_effects(&ctx);
    } else {
        scene->gfx_biome = INQ_BIOME_NONE;
        scene->gfx_time = 0.0f;
    }

    if (!world->level_outdoor && ctx.has_lightmap_masks) {
        uint8_t ambient = strcmp(world->level_loading_screen, "mucirna") == 0 ? 124u : 26u;
        int32_t radius = 195;
        uint8_t peak = 185u;
        if (world->enhanced_gfx) {
            scene->lightmap_warm_tint = true;
            float phase = (float)fmod(world_render_tick_f(world), 4096.0) * (6.283185307f / 4096.0f);
            float slow = sinf(46.0f * phase);
            float fast = sinf(103.0f * phase + 1.1f);
            radius = 250 + (int32_t)lroundf(9.0f * slow + 4.0f * fast);
            long warm_peak = 225 + lroundf(12.0f * slow + 6.0f * fast);
            if (warm_peak > 255) warm_peak = 255;
            if (warm_peak < 0) warm_peak = 0;
            peak = (uint8_t)warm_peak;
        }
        inq_scene_set_lightmap(scene, ambient, world->hp > 0,
                               clamp_i32(world_render_player_x(world) + ctx.off_x),
                               clamp_i32(world_render_player_y(world) + ctx.off_y - 32),
                               radius, peak);
        float psub_x = ctx.cam_sub_x, psub_y = ctx.cam_sub_y;
        if (world->interp_valid && world->render_alpha_q16 < 65536u) {
            psub_x += (float)(render_lerp_f(world->prev_player_x, world->player_x, world->render_alpha_q16) - world_render_player_x(world));
            psub_y += (float)(render_lerp_f(world->prev_player_y, world->player_y, world->render_alpha_q16) - world_render_player_y(world));
        }
        inq_scene_set_lightmap_subpixel(scene, psub_x, psub_y);
    }
}

static bool is_background(const char *name)
{
    return strstr(name, "bg") || strstr(name, "_0") ||
           strstr(name, "text-area");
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
    if (!bottompart)
        return bg ? 18 : 22;
    if (strstr(path, "shaft") != NULL)
        return 14;
    if (strstr(path, "slider") != NULL || strstr(path, "butt-up") != NULL ||
        strstr(path, "butt-down") != NULL)
        return 16;
    return bg ? 8 : 12;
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
        if (ch == '\\' && *src == '\\' && src[1] == 'n') {
            ch = '\n';
            src += 2;
        } else if (ch == '\\' && *src == 'n') {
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
        inq_scene_set_last_blend(scene, map_ani_blend(ani->blend_mode, ani->blend_flags));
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

static const char *path_basename(const char *path)
{
    const char *base = path;
    for (const char *p = path; *p; ++p) {
        if (*p == '/' || *p == '\\')
            base = p + 1;
    }
    return base;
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
        const char *base = path_basename(ani->frames[0].path);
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

static const struct inq_lgfx_node *find_journal_node(const struct inq_world *world)
{
    const struct inq_lgfx_node *unislots = find_panel_node(world, "unislots_uic");
    const struct inq_lgfx_node *node = unislots
        ? inq_world_find_ui_child(unislots->children, unislots->child_count, "journal_uic") : NULL;
    return node ? node : find_panel_node(world, "journal_uic");
}

static bool has_journal_layout(const struct inq_lgfx_node *node)
{
    return node != NULL && ui_node_has_widget(node, "journal-leftpage_dw") &&
           ui_node_has_widget(node, "journal-rightpage_dw");
}

static void push_journal_lgfx_node(struct inq_scene *scene, struct inq_world *world,
                                   const struct inq_lgfx_node *node, uint32_t vw, uint32_t vh)
{
    size_t button_anims[JOURNAL_BTN_COUNT];
    for (size_t k = 0u; k < JOURNAL_BTN_COUNT; ++k)
        button_anims[k] = find_widget_anim_idx(node, journal_btn_name(k));

    for (size_t i = 0u; i < node->anim_count; ++i) {
        const struct inq_ani *ani = &node->anims[i];
        int32_t y_sort = 5;
        size_t frame = 0u;
        size_t k = 0u;
        while (k < JOURNAL_BTN_COUNT && i != button_anims[k])
            ++k;
        if (k < JOURNAL_BTN_COUNT) {
            bool active = k < 3u && world->journal_tab == k;
            y_sort = 24;
            frame = find_ani_frame_ci(ani, active ? "-lock." : "-normal.");
        } else if (ani->frame_count > 0u &&
                   prefix_eq_ci(path_basename(ani->frames[0].path), "diary-left-side-upgrade03", 25u)) {
            y_sort = 22;
        }
        push_ui_ani_frame(scene, world, ani, frame == SIZE_MAX ? 0u : frame, 3u, y_sort,
                          panel_ui_rect(ani->box, vw, vh));
    }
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
    const struct inq_lgfx_node *node = find_journal_node(world);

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

static const struct inq_bfi_font *dialogue_font(const struct inq_world *world)
{
    if (world->readable_dialogue)
        return inq_render_readable_dialogue_font(NULL);
    if (world->has_font_small) return &world->font_small;
    return world->has_font_main ? &world->font_main : NULL;
}

static int32_t dialogue_header_width(uint32_t text_width)
{
    return (int32_t)(text_width >= 56u ? text_width - 54u : text_width);
}

static char *prefix_dialogue_text(const char *prefix, const char *text,
                                  char sbuf[512], bool *heap_owned)
{
    size_t prefix_len = strlen(prefix);
    size_t text_size = strlen(text) + 1u;
    if (text_size > SIZE_MAX - prefix_len)
        return NULL;
    size_t len = prefix_len + text_size;
    char *label = len < 512u ? sbuf : malloc(len);
    *heap_owned = label != NULL && label != sbuf;
    if (label) {
        memcpy(label, prefix, prefix_len);
        memcpy(label + prefix_len, text, text_size);
    }
    return label;
}

static char *dialogue_choice_label(size_t i, const char *text,
                                   char sbuf[512], bool *heap_owned)
{
    char prefix[sizeof(size_t) * CHAR_BIT + sizeof(". ")];
    snprintf(prefix, sizeof(prefix), "%zu. ", i + 1u);
    return prefix_dialogue_text(prefix, text, sbuf, heap_owned);
}

static size_t dialogue_choice_rects(const struct inq_world *world,
                                    struct inq_rect_i32 area,
                                    struct inq_rect_i32 out_rects[DIALOGUE_PAGE_CHOICE_MAX],
                                    int32_t *out_sep_y, size_t *out_start,
                                    int32_t *out_single_full_h)
{
    const struct inq_bfi_font *font = dialogue_font(world);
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
            char sbuf[512]; bool heap_owned = false;
            char *label = font ? dialogue_choice_label(i, text, sbuf, &heap_owned) : NULL;
            int32_t row_h = font ? inq_render_measure_bfi_height(font, (int32_t)w,
                                                                label ? label : text) : 16;
            if (heap_owned) free(label);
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
    int32_t title_h = world->readable_dialogue
        ? inq_render_measure_bfi_height(font, dialogue_header_width(w), world->dlg.npc_name)
        : min_line_h;
    if (title_h < min_line_h) title_h = min_line_h;
    int32_t choice_top_min = clamp_i32((int64_t)area.y + pad_y + title_h + 12);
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
    int32_t x, y, sep_y, line_h, title_h, history_y, history_bottom;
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
    layout->font = dialogue_font(world);
    layout->line_h = layout->font ? inq_render_measure_bfi_height(layout->font, 0, "M") : 0;
    layout->title_h = layout->line_h;
    if (world->readable_dialogue) {
        int32_t title_width = world->dlg.choice_count > layout->win_count
            ? dialogue_header_width(layout->w) : (int32_t)layout->w;
        int32_t height = inq_render_measure_bfi_height(layout->font, title_width, world->dlg.npc_name);
        if (height > layout->title_h) layout->title_h = height;
    }
    layout->history_y = clamp_i32((int64_t)layout->y + layout->title_h + 8);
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

static const struct inq_lgfx_node *find_inv_left_node(const struct inq_world *world)
{
    return find_panel_node(world, "mapcharbg-left_uic");
}

static const struct inq_lgfx_node *find_inv_right_node(const struct inq_world *world)
{
    return find_panel_node(world, "bagbg-right_uic");
}

static const char inv_bag_widget[] = "#x0_#y0_#r_#2_bag_ia";
static const char inv_cash_widget[] = "cashcounterbagright_dw";
static const char *const inv_weapon_set_widgets[] = {
    "lqweapon1_btn", "lqweapon2_btn", "lqweapon3_btn"
};

static bool has_inv_gfx_layout(const struct inq_world *world)
{
    const struct inq_lgfx_node *left = find_inv_left_node(world);
    const struct inq_lgfx_node *right = find_inv_right_node(world);
    return left != NULL && right != NULL &&
           ui_node_has_widget(left, "#l_#2_mapchar_body_ia") &&
           ui_node_has_widget(left, "#l_#2_mapchar_weapons_ia") &&
           ui_node_has_widget(right, inv_bag_widget) &&
           ui_node_has_widget(right, inv_cash_widget);
}

static const char *inv_equip_widget_for_slot(enum inq_equip_slot slot)
{
    static const char *const widgets[INQ_EQUIP_COUNT] = {
        [INQ_EQUIP_ARMOR] = "#l_#2_mapchar_body_ia",
        [INQ_EQUIP_WEAPON] = "#l_#2_mapchar_weapons_ia",
        [INQ_EQUIP_SHIELD] = "#l_#2_mapchar_shield_ia",
        [INQ_EQUIP_HELM] = "#l_#2_mapchar_head_ia",
        [INQ_EQUIP_BOOTS] = "#l_#2_mapchar_feet_ia",
        [INQ_EQUIP_GLOVES] = "#l_#2_mapchar_hands_ia",
        [INQ_EQUIP_AMULET] = "#l_#2_mapchar_neck_ia",
        [INQ_EQUIP_RING] = "#l_#2_mapchar_ring1_ia",
        [INQ_EQUIP_BELT] = "#l_#2_mapchar_belt_ia",
        [INQ_EQUIP_RING2] = "#l_#2_mapchar_ring2_ia"
    };
    return widgets[slot];
}

enum {
    INV_BAG_COLS = 8,
    INV_BAG_ROWS = 11,
    INV_BAG_CELLS = INV_BAG_COLS * INV_BAG_ROWS
};

_Static_assert(INQ_WORLD_MAX_INVENTORY <= INV_BAG_CELLS, "8x11 bag grid fits all inventory stacks");

static size_t inv_bag_item_count(const struct inq_world *world)
{
    /* The 88 bag cells fit all 64 inventory stacks on one page without scrolling or truncation. */
    return world->inventory_count < INQ_WORLD_MAX_INVENTORY
        ? world->inventory_count : INQ_WORLD_MAX_INVENTORY;
}

static void inv_bag_anchor(const struct inq_lgfx_node *right, int32_t box[4])
{
    const struct inq_ani *anim = find_widget_anim(right, inv_bag_widget);
    const int32_t *raw = anim ? anim->box : (const int32_t[4]){ 551, 154, 32, 32 };
    box[0] = raw[0];
    box[1] = raw[1];
    box[2] = raw[2];
    box[3] = raw[3];
    if (box[2] <= 0 || box[3] <= 0) {
        box[2] = 32;
        box[3] = 32;
    }
}

static struct inq_rect_i32 inv_bag_cell_rect(const struct inq_lgfx_node *right,
                                             size_t cell_idx, uint32_t vw, uint32_t vh)
{
    int32_t box[4];
    inv_bag_anchor(right, box);
    int64_t col = (int64_t)(cell_idx % INV_BAG_COLS);
    int64_t row = (int64_t)(cell_idx / INV_BAG_COLS);
    box[0] = clamp_i32(box[0] + col * box[2]);
    box[1] = clamp_i32(box[1] + row * box[3]);
    struct inq_rect_i32 rect = panel_ui_rect(box, vw, vh);
    /* Scale shared cell edges so adjacent cells meet at small viewports. */
    box[0] = clamp_i32((int64_t)box[0] + box[2]);
    box[1] = clamp_i32((int64_t)box[1] + box[3]);
    struct inq_rect_i32 end = panel_ui_rect(box, vw, vh);
    rect.w = (uint32_t)((int64_t)end.x - rect.x);
    rect.h = (uint32_t)((int64_t)end.y - rect.y);
    return rect;
}

static struct inq_rect_i32 inv_equip_slot_rect(const struct inq_lgfx_node *left,
                                               enum inq_equip_slot slot, uint32_t vw, uint32_t vh)
{
    return panel_widget_rect(left, inv_equip_widget_for_slot(slot),
                             (const int32_t[4]){ 0 }, vw, vh);
}

static struct inq_rect_i32 fit_item_sprite_rect(struct inq_rect_i32 slot, uint32_t sw,
                                                 uint32_t sh, uint32_t vw, uint32_t vh)
{
    if (slot.w == 0u || slot.h == 0u || sw == 0u || sh == 0u)
        return (struct inq_rect_i32){ 0 };

    uint32_t tw = sw, th = sh;
    if (vw < 800u || vh < 600u) {
        tw = (uint32_t)((uint64_t)sw * vw / 1024u);
        th = (uint32_t)((uint64_t)sh * vh / 768u);
        tw = tw > 0u ? tw : 1u;
        th = th > 0u ? th : 1u;
    }
    if (tw > slot.w) {
        th = (uint32_t)((uint64_t)th * slot.w / tw);
        tw = slot.w;
    }
    if (th > slot.h) {
        tw = (uint32_t)((uint64_t)tw * slot.h / th);
        th = slot.h;
    }
    tw = tw > 0u ? tw : 1u;
    th = th > 0u ? th : 1u;
    return (struct inq_rect_i32){
        clamp_i32((int64_t)slot.x + (int64_t)(slot.w - tw) / 2),
        clamp_i32((int64_t)slot.y + (int64_t)(slot.h - th) / 2),
        tw, th
    };
}

static bool push_inv_item_icon(struct inq_scene *scene, struct inq_world *world,
                                const char *item_id, uint8_t icon_tier, struct inq_rect_i32 slot,
                                uint32_t vw, uint32_t vh)
{
    char icon_path[INQ_VFS_PATH_MAX];
    struct inq_surface_view sv;
    if (!inq_world_item_icon_path_tier(world, item_id, icon_tier, icon_path, sizeof icon_path) ||
        !load_sprite(world, icon_path, false, &sv))
        return false;
    push_full_sprite(scene, 3u, 8, sv, fit_item_sprite_rect(slot, sv.w, sv.h, vw, vh));
    return true;
}

static void push_inv_tab_strip(struct inq_scene *scene, struct inq_world *world,
                                const char *node_name, const char *active_widget,
                                uint32_t vw, uint32_t vh)
{
    const struct inq_lgfx_node *node = find_panel_node(world, node_name);
    if (!node)
        return;
    size_t active = find_widget_anim_idx(node, active_widget);
    for (size_t i = 0u; i < node->anim_count; ++i) {
        const struct inq_ani *ani = &node->anims[i];
        size_t frame = find_ani_frame_ci(ani, i == active ? "-!lock." : "-normal.");
        push_ui_ani_frame(scene, world, ani, frame == SIZE_MAX ? 0u : frame, 3u, 25,
                          panel_ui_rect(ani->box, vw, vh));
    }
}

static bool is_inv_paperdoll_slot_anim(const struct inq_lgfx_node *left, size_t anim_idx)
{
    if (!left->widgets)
        return false;
    for (size_t i = 0u; i < left->widget_count; ++i) {
        const struct inq_lgfx_widget *widget = &left->widgets[i];
        int32_t idx = widget->anim_index_count > 0u && widget->anim_indices
            ? (int32_t)widget->anim_indices[0] : widget->primary_anim_idx;
        if (idx >= 0 && (size_t)idx == anim_idx) {
            size_t len = strlen(widget->name);
            if (len >= 3u && strcmp(widget->name + len - 3u, "_ia") == 0)
                return true;
        }
    }
    return false;
}

static bool load_modal_text(struct panel_text *text, struct inq_scene *scene,
                            struct inq_world *world);
static const char *panel_item_name(const struct inq_world *world, const char *item_id);
static void push_inv_item_fallback(struct inq_scene *scene, const struct panel_text *text,
                                   bool has_text, const char *label, struct inq_rect_i32 cell,
                                   uint32_t vw, uint32_t vh);

static void push_inv_left_lgfx_node(struct inq_scene *scene, struct inq_world *world,
                                     const struct inq_lgfx_node *left, uint32_t vw, uint32_t vh)
{
    size_t equip_anim[INQ_EQUIP_COUNT];
    for (size_t slot = 0u; slot < INQ_EQUIP_COUNT; ++slot)
        equip_anim[slot] = find_widget_anim_idx(left, inv_equip_widget_for_slot((enum inq_equip_slot)slot));
    size_t q1 = find_widget_anim_idx(left, inv_weapon_set_widgets[0]);
    size_t q2 = find_widget_anim_idx(left, inv_weapon_set_widgets[1]);
    size_t q3 = find_widget_anim_idx(left, inv_weapon_set_widgets[2]);
    struct panel_text text = { 0 };
    bool loaded_text = false, has_text = false;

    for (size_t i = 0u; i < left->anim_count; ++i) {
        const struct inq_ani *ani = &left->anims[i];
        struct inq_rect_i32 dst = panel_ui_rect(ani->box, vw, vh);
        size_t slot = 0u;
        while (slot < INQ_EQUIP_COUNT && (i != equip_anim[slot] || !world->equip[slot][0]))
            ++slot;
        if (i == q1 || i == q2 || i == q3) {
            uint8_t set = i == q1 ? 0u : i == q2 ? 1u : 2u;
            size_t frame = find_ani_frame_ci(ani,
                set == world->active_weapon_set ? "-!lock." : "-normal.");
            push_ui_ani_frame(scene, world, ani, frame == SIZE_MAX ? 0u : frame, 3u, 22, dst);
        } else if (slot < INQ_EQUIP_COUNT) {
            push_scaled_ui_ani(scene, world, ani, 3u, 6, dst);
            if (!push_inv_item_icon(scene, world, world->equip[slot],
                                    world->equip_icon_id[slot][0] &&
                                        str_eq_ci(world->equip_icon_id[slot], world->equip[slot])
                                        ? world->equip_icon_tier[slot] : 1u,
                                    dst, vw, vh)) {
                if (!loaded_text) {
                    has_text = load_modal_text(&text, scene, world);
                    loaded_text = true;
                }
                struct inq_rect_i32 box = fit_item_sprite_rect(dst, 32u, 32u, vw, vh);
                push_inv_item_fallback(scene, &text, has_text,
                                       panel_item_name(world, world->equip[slot]), box, vw, vh);
            }
        } else if (is_inv_paperdoll_slot_anim(left, i)) {
            continue;
        } else {
            push_scaled_ui_ani(scene, world, ani, 3u, i == 0u ? 5 : 6, dst);
        }
    }
}

static void push_inv_right_lgfx_node(struct inq_scene *scene, struct inq_world *world,
                                      const struct inq_lgfx_node *right, uint32_t vw, uint32_t vh)
{
    size_t drop_idx = find_widget_anim_idx(right, "rdropitem_bt2");
    for (size_t i = 0u; i < right->anim_count; ++i) {
        const struct inq_ani *ani = &right->anims[i];
        struct inq_rect_i32 dst = panel_ui_rect(ani->box, vw, vh);
        if (i == drop_idx) {
            size_t frame = find_ani_frame_ci(ani, "-normal.");
            push_ui_ani_frame(scene, world, ani, frame == SIZE_MAX ? 0u : frame, 3u, 7, dst);
        } else {
            push_scaled_ui_ani(scene, world, ani, 3u, 6, dst);
        }
    }
}

int32_t inq_world_inv_weapon_set_at(const struct inq_world *world, uint32_t vw, uint32_t vh,
                                    int32_t x, int32_t y)
{
    if (!has_inv_gfx_layout(world))
        return -1;
    vw = vw ? vw : INQ_RENDER_DEFAULT_W;
    vh = vh ? vh : INQ_RENDER_DEFAULT_H;
    const struct inq_lgfx_node *left = find_inv_left_node(world);
    for (size_t i = 0u; i < sizeof inv_weapon_set_widgets / sizeof inv_weapon_set_widgets[0]; ++i) {
        const struct inq_ani *anim = find_widget_anim(left, inv_weapon_set_widgets[i]);
        if (anim && ui_rect_contains(panel_ui_rect(anim->box, vw, vh), x, y))
            return (int32_t)i;
    }
    return -1;
}

int32_t inq_world_inv_cell_at(const struct inq_world *world, uint32_t vw, uint32_t vh,
                              int32_t x, int32_t y)
{
    if (!has_inv_gfx_layout(world))
        return -1;
    vw = vw ? vw : INQ_RENDER_DEFAULT_W;
    vh = vh ? vh : INQ_RENDER_DEFAULT_H;
    const struct inq_lgfx_node *right = find_inv_right_node(world);
    for (size_t cell = 0u; cell < INV_BAG_CELLS; ++cell) {
        if (ui_rect_contains(inv_bag_cell_rect(right, cell, vw, vh), x, y))
            return (int32_t)cell;
    }
    return -1;
}

int32_t inq_world_inv_row_at(const struct inq_world *world, uint32_t vw, uint32_t vh,
                             int32_t scroll_offset, int32_t x, int32_t y)
{
    if (has_inv_gfx_layout(world)) {
        vw = vw ? vw : INQ_RENDER_DEFAULT_W;
        vh = vh ? vh : INQ_RENDER_DEFAULT_H;
        const struct inq_lgfx_node *right = find_inv_right_node(world);
        size_t count = inv_bag_item_count(world);
        for (size_t i = 0u; i < count; ++i) {
            int32_t cell = inq_world_inv_cell_of(world, i);
            if (cell >= 0 && ui_rect_contains(inv_bag_cell_rect(right, (size_t)cell, vw, vh), x, y))
                return (int32_t)i;
        }
        return -1;
    }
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
    /* GFX Inventory omits [R]/[D]/[A] buttons for 1:1 bagbg-right_uic parity.
       Right-click or re-click the selected Skillbook row for Repair (24),
       Identification (32), or Alchemy (15). R/D/A and controller [X] also work. */
    if (!world || has_inv_gfx_layout(world))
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
    if (has_inv_gfx_layout(world)) {
        vw = vw ? vw : INQ_RENDER_DEFAULT_W;
        vh = vh ? vh : INQ_RENDER_DEFAULT_H;
        const struct inq_lgfx_node *left = find_inv_left_node(world);
        for (size_t i = 0u; i < INQ_EQUIP_COUNT; ++i) {
            if (ui_rect_contains(inv_equip_slot_rect(left, (enum inq_equip_slot)i, vw, vh), x, y))
                return (int32_t)i;
        }
        return -1;
    }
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

enum { CHAR_SKILL_MAX_ROWS = INQ_MAGIC_SCHOOL_COUNT + 5 + 7 + 2, CHAR_SKILL_PITCH = 24 };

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

/* texts.txt assigns SkillName_0..6 and SkillDesc_0..6 to the seven magic
 * schools (enum inq_magic_school values 0..6) and 7..32 to non-magic class skills.
 */
static const char *char_skill_row_name(const struct inq_world *world,
                                       const struct char_skill_row *row)
{
    if (row->is_magic)
        return row->school < INQ_MAGIC_SCHOOL_COUNT
            ? inq_world_skill_localized_name(world, (int32_t)row->school, row->fallback_label)
            : row->fallback_label;
    return inq_world_skill_localized_name(world, row->skill_id, row->fallback_label);
}

static const char *char_skill_row_desc(const struct inq_world *world,
                                       const struct char_skill_row *row)
{
    if (row->is_magic)
        return row->school < INQ_MAGIC_SCHOOL_COUNT
            ? inq_world_skill_localized_desc(world, (int32_t)row->school, "")
            : "";
    return inq_world_skill_localized_desc(world, row->skill_id, "");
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

int32_t inq_world_skillbook_skill_id(const struct inq_world *world, size_t row)
{
    struct char_skill_row rows[CHAR_SKILL_MAX_ROWS];
    size_t count = collect_char_skills(world, rows, CHAR_SKILL_MAX_ROWS);
    return (row < count && !rows[row].is_magic) ? rows[row].skill_id : -1;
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
        clamp_i32((int64_t)raw[1] + 10 + (int64_t)row * CHAR_SKILL_PITCH + dy),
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
            clamp_i32((int64_t)raw[0] + 2), clamp_i32((int64_t)raw[1] + 10), 227, list_h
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

static const struct inq_lgfx_node *find_ssbook_node(const struct inq_world *world)
{
    return find_panel_node(world, "ssbook_uic");
}

static bool has_ssbook_layout(const struct inq_lgfx_node *node)
{
    return node != NULL && ui_node_has_widget(node, "fire_btn") &&
           ui_node_has_widget(node, "human_btn") &&
           ui_node_has_widget(node, "skillbook_bt2") &&
           ui_node_has_widget(node, "ssbookleft_ca_sb") &&
           ui_node_has_widget(node, "ssbookright_ca_sb");
}

bool inq_world_has_ssbook_layout(const struct inq_world *world)
{
    return has_ssbook_layout(find_ssbook_node(world));
}

struct ssbook_school_meta {
    const char *widget;
    uint8_t k_idx;
};

static const struct ssbook_school_meta ssbook_schools[INQ_MAGIC_SCHOOL_COUNT] = {
    [INQ_MAGIC_DIVINE] = { "human_btn", 4u },
    [INQ_MAGIC_TRUE_FAITH] = { "water_btn", 5u },
    [INQ_MAGIC_MIRACLES] = { "body_btn", 7u },
    [INQ_MAGIC_INQUISITORIAL] = { "air_btn", 3u },
    [INQ_MAGIC_HERETICAL] = { "earth_btn", 2u },
    [INQ_MAGIC_PAGAN] = { "fire_btn", 6u },
    [INQ_MAGIC_INFERNAL] = { "magic_btn", 1u }
};

static void push_ssbook_lgfx_node(struct inq_scene *scene, struct inq_world *world,
                                  const struct inq_lgfx_node *node, uint32_t vw, uint32_t vh)
{
    size_t skill_idx = find_widget_anim_idx(node, "skillbook_bt2");
    size_t pg_anims[4] = {
        find_widget_anim_idx(node, "ssbookleft_btnup_sb"),
        find_widget_anim_idx(node, "ssbookleft_btndn_sb"),
        find_widget_anim_idx(node, "ssbookright_btnup_sb"),
        find_widget_anim_idx(node, "ssbookright_btndn_sb")
    };
    size_t school_anims[INQ_MAGIC_SCHOOL_COUNT];
    for (size_t s = 0u; s < INQ_MAGIC_SCHOOL_COUNT; ++s)
        school_anims[s] = find_widget_anim_idx(node, ssbook_schools[s].widget);

    for (size_t i = 0u; i < node->anim_count; ++i) {
        const struct inq_ani *ani = &node->anims[i];
        int32_t y_sort = 5;
        size_t frame = SIZE_MAX;
        if (ani->frame_count > 0u &&
            prefix_eq_ci(path_basename(ani->frames[0].path), "ssbook_bck_ico", 14u)) {
            y_sort = 22;
        } else if (i == skill_idx) {
            y_sort = 24;
            frame = find_ani_frame_ci(ani, world->spellbook_mode != 0u ? "-lock." : "-normal.");
        } else if (i == pg_anims[0] || i == pg_anims[1] ||
                   i == pg_anims[2] || i == pg_anims[3]) {
            y_sort = 24;
            frame = find_ani_frame_ci(ani, "-normal.");
        } else {
            for (size_t s = 0u; s < INQ_MAGIC_SCHOOL_COUNT; ++s) {
                if (i != school_anims[s])
                    continue;
                bool active = world->spellbook_mode == 0u &&
                              world->spellbook_tab == (uint8_t)(s + 1u);
                y_sort = 24;
                frame = find_ani_frame_ci(ani, active ? "-lock." : "-normal.");
                break;
            }
        }
        push_ui_ani_frame(scene, world, ani, frame == SIZE_MAX ? 0u : frame, 3u, y_sort,
                          panel_ui_rect(ani->box, vw, vh));
    }
}

static bool ssbook_skill_icon_path(int32_t skill_id, bool is_magic, char *out, size_t cap)
{
    if (is_magic) {
        if ((unsigned)skill_id >= INQ_MAGIC_SCHOOL_COUNT)
            return false;
        snprintf(out, cap, "graphics/icons/!k%u_a.tga", (unsigned)ssbook_schools[skill_id].k_idx);
        return true;
    }

    const char *icon;
    switch (skill_id) {
    case 7: icon = "d1"; break;
    case 8: icon = "d2"; break;
    case 9: icon = "d3"; break;
    case 32: icon = "d5"; break;
    case 10: icon = "d4"; break;
    case 11: icon = "ch1_d1"; break;
    case 12: icon = "ch1_d2"; break;
    case 13: icon = "ch1_d5"; break;
    case 14: icon = "ch1_d3"; break;
    case 15: icon = "ch1_d4"; break;
    case 16: icon = "ch1_d6"; break;
    case 17: icon = "ch1_d7"; break;
    case 18: icon = "ch2_d2"; break;
    case 19: icon = "ch2_d3"; break;
    case 20: icon = "ch2_d1"; break;
    case 21: icon = "ch2_d4"; break;
    case 22: icon = "ch2_d5"; break;
    case 23: icon = "ch2_d7"; break;
    case 24: icon = "ch2_d6"; break;
    case 25: icon = "ch3_d1"; break;
    case 26: icon = "ch3_d2"; break;
    case 27: icon = "ch3_d5"; break;
    case 28: icon = "ch3_d3"; break;
    case 29: icon = "ch3_d4"; break;
    case 30: icon = "ch3_d6"; break;
    case 31: icon = "ch3_d7"; break;
    default: return false;
    }
    snprintf(out, cap, "graphics/icons/%s_a.tga", icon);
    return true;
}

static void ssbook_left_box(const struct inq_lgfx_node *node, int32_t box[4])
{
    static const int32_t fallback[4] = { 183, 147, 304, 443 };
    const struct inq_ani *anim = find_widget_anim(node, "ssbookleft_ca_sb");
    memcpy(box, anim ? anim->box : fallback, sizeof fallback);
}

static void ssbook_right_box(const struct inq_lgfx_node *node, int32_t box[4])
{
    static const int32_t fallback[4] = { 531, 148, 302, 441 };
    const struct inq_ani *anim = find_widget_anim(node, "ssbookright_ca_sb");
    memcpy(box, anim ? anim->box : fallback, sizeof fallback);
}

enum { SSBOOK_VISIBLE_ROWS = 7, SSBOOK_ROW_PITCH = 65 };

static struct inq_rect_i32 ssbook_icon_rect(const struct inq_lgfx_node *node, size_t row,
                                           uint32_t vw, uint32_t vh)
{
    int32_t raw[4];
    ssbook_left_box(node, raw);
    return panel_ui_rect((const int32_t[4]){
        raw[0] + 16, raw[1] + 21 + (int32_t)row * SSBOOK_ROW_PITCH, 45, 45
    }, vw, vh);
}

static struct inq_rect_i32 ssbook_label_rect(const struct inq_lgfx_node *node, size_t row,
                                            uint32_t vw, uint32_t vh)
{
    int32_t raw[4];
    ssbook_left_box(node, raw);
    return panel_ui_rect((const int32_t[4]){
        raw[0] + 69, raw[1] + 21 + (int32_t)row * SSBOOK_ROW_PITCH + 14, 200, 20
    }, vw, vh);
}

static struct inq_rect_i32 ssbook_row_rect(const struct inq_lgfx_node *node, size_t row,
                                          uint32_t vw, uint32_t vh)
{
    int32_t raw[4];
    ssbook_left_box(node, raw);
    int32_t y0 = raw[1] + 21 + (int32_t)row * SSBOOK_ROW_PITCH;
    int32_t max_b = raw[1] + 443;
    if (y0 >= max_b)
        return (struct inq_rect_i32){ 0 };
    int32_t h = max_b - y0 < 45 ? max_b - y0 : 45;
    return panel_ui_rect((const int32_t[4]){ raw[0] + 14, y0, 260, h }, vw, vh);
}

int32_t inq_world_spellbook_tab_at(const struct inq_world *world, uint32_t vw, uint32_t vh,
                                  int32_t x, int32_t y)
{
    if (!world)
        return -1;
    const struct inq_lgfx_node *node = find_ssbook_node(world);
    if (has_ssbook_layout(node)) {
        vw = vw ? vw : INQ_RENDER_DEFAULT_W;
        vh = vh ? vh : INQ_RENDER_DEFAULT_H;
        const int32_t empty_box[4] = { 0 };
        if (ui_rect_contains(panel_widget_rect(node, "skillbook_bt2", empty_box, vw, vh), x, y))
            return INQ_SPELLBOOK_TAB_SKILLS;
        if (ui_rect_contains(panel_widget_rect(node, "ssbookleft_btnup_sb", empty_box, vw, vh), x, y))
            return INQ_SPELLBOOK_PAGE_UP;
        if (ui_rect_contains(panel_widget_rect(node, "ssbookleft_btndn_sb", empty_box, vw, vh), x, y))
            return INQ_SPELLBOOK_PAGE_DN;
        if (ui_rect_contains(panel_widget_rect(node, "ssbookright_btnup_sb", empty_box, vw, vh), x, y))
            return INQ_SPELLBOOK_DETAIL_UP;
        if (ui_rect_contains(panel_widget_rect(node, "ssbookright_btndn_sb", empty_box, vw, vh), x, y))
            return INQ_SPELLBOOK_DETAIL_DN;
        for (size_t s = 0u; s < INQ_MAGIC_SCHOOL_COUNT; ++s) {
            if (ui_rect_contains(panel_widget_rect(node, ssbook_schools[s].widget, empty_box, vw, vh), x, y))
                return (int32_t)(s + 1u);
        }
        return -1;
    }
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
    /* Original ssbook_uic has no training button. Train magic schools on the
       Character sheet (stats_uic / inq_world_skill_btn_at) or with controller [X]. */
    if (has_ssbook_layout(find_ssbook_node(world)))
        return false;
    if (!panel_font_ready(world) || world->spellbook_mode != 0u || world->spellbook_tab < 1u ||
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
    const struct inq_lgfx_node *node = find_ssbook_node(world);
    if (has_ssbook_layout(node)) {
        vw = vw ? vw : INQ_RENDER_DEFAULT_W;
        vh = vh ? vh : INQ_RENDER_DEFAULT_H;
        size_t count;
        if (world->spellbook_mode != 0u)
            count = inq_world_char_skill_count(world);
        else if (world->spellbook_tab >= 1u && world->spellbook_tab <= INQ_MAGIC_SCHOOL_COUNT)
            count = 10u;
        /* In ssbook_uic (paladin.gfx/knez.gfx/zlodej.gfx), spell mode with tab 0
           is the original blank spread. There is no Quick-spell tab. Select one
           of the seven school gems or Skillbook. */
        else
            return -1;
        size_t visible = count < SSBOOK_VISIBLE_ROWS ? count : SSBOOK_VISIBLE_ROWS;
        size_t start = panel_clamped_scroll(panel_scroll_row(scroll_offset), count, visible);
        for (size_t r = 0u; r < visible; ++r) {
            if (ui_rect_contains(ssbook_row_rect(node, r, vw, vh), x, y))
                return (int32_t)(start + r);
        }
        return -1;
    }
    size_t count = world && world->spellbook_tab >= 1u &&
        world->spellbook_tab <= INQ_MAGIC_SCHOOL_COUNT ? 10u : INQ_WORLD_CLASS_SPELLS;
    if (world && world->spellbook_mode != 0u)
        count = inq_world_char_skill_count(world);
    return panel_scrolled_row_at(world, vw, vh, false, 1u, count, scroll_offset, x, y);
}

static int32_t reader_line_height(const struct inq_bfi_font *font);

static struct inq_rect_i32 journal_page_rect(const struct inq_lgfx_node *node, bool right_page,
                                             uint32_t vw, uint32_t vh)
{
    static const int32_t left[4] = { 183, 147, 304, 443 };
    static const int32_t right[4] = { 531, 148, 302, 441 };
    const char *widget = right_page ? "journal-rightpage_dw" : "journal-leftpage_dw";
    const struct inq_ani *anim = find_widget_anim(node, widget);
    const int32_t *raw = anim ? anim->box : (right_page ? right : left);
    const int32_t inner[4] = {
        clamp_i32((int64_t)raw[0] + 21), clamp_i32((int64_t)raw[1] + (right_page ? 18 : 19)),
        raw[2] > 56 ? raw[2] - 56 : 1, raw[3] > 56 ? raw[3] - 56 : 1
    };
    return panel_ui_rect(inner, vw, vh);
}

static char *journal_gfx_body_alloc(const struct inq_world *world)
{
    bool is_log = world->journal_tab == 2u;
    bool is_notes = world->journal_tab == 1u;
    size_t count = is_log ? world->log_count : (is_notes ? world->note_count : world->quest_count);
    const char *separator = is_log ? "\n" : "\n\n";
    size_t len = 0u;
    size_t cap = 1u;
    char *buf = malloc(cap);
    if (!buf)
        return NULL;
    buf[0] = '\0';

    for (size_t i = 0u; i < count; ++i) {
        const char *raw;
        if (is_log) {
            raw = world->log_lines[count - 1u - i];
        } else if (is_notes) {
            const char *id = world->notes[i].id;
            const struct inq_note_def *def = inq_notes_find(&world->note_db, id);
            raw = def && def->text && def->text[0] ? def->text : id;
        } else {
            const char *id = world->quests[i].id;
            const struct inq_quest_def *def = inq_quests_find(&world->quest_db, id);
            raw = def && def->desc && def->desc[0] ? def->desc :
                  (def && def->title && def->title[0] ? def->title : id);
        }

        size_t sep_len = i == 0u ? 0u : (is_log ? 1u : 2u);
        size_t raw_len = strlen(raw);
        if (raw_len >= SIZE_MAX - sep_len || len > SIZE_MAX - raw_len - sep_len - 1u)
            goto fail;
        size_t needed = len + sep_len + raw_len + 1u;
        if (needed > cap) {
            size_t new_cap = cap <= SIZE_MAX / 2u ? cap * 2u : needed;
            if (new_cap < needed)
                new_cap = needed;
            char *grown = realloc(buf, new_cap);
            if (!grown)
                goto fail;
            buf = grown;
            cap = new_cap;
        }
        memcpy(buf + len, separator, sep_len);
        len += sep_len;
        if (is_log) {
            memcpy(buf + len, raw, raw_len + 1u);
            len += raw_len;
        } else {
            /* Formatting with a value of 1 can only preserve or reduce the byte length. */
            len += inq_world_format_desc(raw, 1, buf + len, raw_len + 1u);
        }
    }
    return buf;

fail:
    free(buf);
    return NULL;
}

static struct journal_detail_layout measure_journal_gfx_detail(const struct inq_bfi_font *font,
                                                               struct inq_rect_i32 left_rect,
                                                               const char *body)
{
    int32_t line_h = reader_line_height(font);
    int32_t page_lines = left_rect.h >= (uint32_t)line_h
        ? clamp_i32(left_rect.h / (uint32_t)line_h) : 1;
    int64_t body_h = inq_render_measure_bfi_height(font, clamp_i32(left_rect.w), body);
    int64_t two_page_h = (int64_t)page_lines * line_h * 2;
    return (struct journal_detail_layout){
        .font = font,
        .line_h = line_h,
        .page_lines = page_lines,
        .max_detail_scroll = body_h <= two_page_h ? 0 :
            (int32_t)((body_h - two_page_h + line_h - 1) / line_h)
    };
}

static struct journal_detail_layout measure_journal_detail(
    const struct inq_world *world, uint32_t vw, uint32_t vh, size_t scroll)
{
    struct journal_detail_layout detail = { .page_lines = 1 };
    if (!world)
        return detail;

    vw = vw ? vw : INQ_RENDER_DEFAULT_W;
    vh = vh ? vh : INQ_RENDER_DEFAULT_H;
    const struct inq_lgfx_node *jnode = find_journal_node(world);
    detail.font = world->has_font_small ? &world->font_small :
                  (world->has_font_main ? &world->font_main : NULL);
    if (has_journal_layout(jnode)) {
        struct inq_rect_i32 left_rect = journal_page_rect(jnode, false, vw, vh);
        char *body = detail.font ? journal_gfx_body_alloc(world) : NULL;
        detail = measure_journal_gfx_detail(detail.font, left_rect, body);
        free(body);
        return detail;
    }

    struct inq_rect_i32 columns = panel_text_columns(vw, vh);
    int32_t bottom = panel_text_bottom(vw, vh);
    detail.right_x = panel_text_column(vw, vh, true).x;
    detail.body_y = columns.y;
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
            const char *status = quest->state == 2u ? "DONE" :
                quest->state == 3u ? "FAILED" : "ACTIVE";
            snprintf(line, sizeof line, "[%s] %s", status, title);
            push_panel_line(left, line, quest->state == 3u ?
                (struct inq_rgba8){ 215u, 70u, 65u, 255u } :
                (i == selected ? panel_gold : panel_cream));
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

static void push_widget_journal(struct inq_scene *scene, struct inq_world *world,
                                const struct inq_lgfx_node *jnode, uint32_t vw, uint32_t vh)
{
    struct panel_text text = { 0 };
    if (!load_modal_text(&text, scene, world))
        return;
    char *body = journal_gfx_body_alloc(world);
    if (!body)
        return;

    struct inq_rect_i32 left_rect = journal_page_rect(jnode, false, vw, vh);
    struct inq_rect_i32 right_rect = journal_page_rect(jnode, true, vw, vh);
    struct journal_detail_layout detail = measure_journal_gfx_detail(text.font, left_rect, body);
    int32_t detail_scroll = world->journal_detail_scroll;
    if (detail_scroll < 0)
        detail_scroll = 0;
    if (detail_scroll > detail.max_detail_scroll)
        detail_scroll = detail.max_detail_scroll;
    int64_t page_px = (int64_t)detail.page_lines * detail.line_h;
    int64_t hidden_px = (int64_t)detail_scroll * detail.line_h;
    /* Both windows use the measured wrap width to preserve the same line breaks. */
    int32_t wrap_w = clamp_i32(left_rect.w);
    const struct inq_rgba8 ivory = { 235u, 224u, 200u, 255u };
    inq_render_draw_bfi_text_window(scene, 3u, 30, text.font, text.atlas,
                                    left_rect.x, clamp_i32((int64_t)left_rect.y - hidden_px),
                                    wrap_w, left_rect.y, clamp_i32((int64_t)left_rect.y + page_px),
                                    body, ivory);
    inq_render_draw_bfi_text_window(scene, 3u, 30, text.font, text.atlas,
                                    right_rect.x, clamp_i32((int64_t)right_rect.y - hidden_px - page_px),
                                    wrap_w, right_rect.y, clamp_i32((int64_t)right_rect.y + page_px),
                                    body, ivory);
    free(body);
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

static void format_inv_dur_tag(char *tag, size_t cap,
                               int32_t min_dur, int32_t next_dur, int32_t max_dur)
{
    if (min_dur == 0)
        snprintf(tag, cap, "[BRK]");
    else
        format_dur_tag(tag, cap, min_dur, next_dur, max_dur);
}

static bool format_equip_dur_tag(const struct inq_world *world, enum inq_equip_slot slot,
                                 char *tag, size_t cap, int32_t *dur)
{
    int32_t max_dur;
    if (!inq_world_get_equip_durability(world, slot, dur, &max_dur) ||
        max_dur <= 0 || *dur >= max_dur)
        return false;
    format_inv_dur_tag(tag, cap, *dur, *dur, max_dur);
    return true;
}

static const char *format_bag_item_label(const struct inq_world *world,
                                         const struct inq_world_inv_item *item,
                                         char *line, size_t cap)
{
    const char *name = panel_inv_item_label(world, item);
    const uint32_t unid = inq_world_inv_unidentified_count(item);
    const uint32_t id_count = item->count - unid;
    const uint32_t worn_id = inq_world_inv_worn_id_count(item);
    if (unid < item->count && worn_id > 0u) {
        char tag[38];
        int32_t min_d = inq_world_inv_min_worn_durability(item, worn_id);
        int32_t next_d = inq_world_inv_next_worn_durability(item);
        format_inv_dur_tag(tag, sizeof tag, min_d, next_d, item->max_durability);

        if (unid > 0u)
            snprintf(line, cap, "%.62s %.37s x%" PRIu32 " (+%" PRIu32 "?)",
                     name, tag, id_count, unid);
        else if (item->count > 1u)
            snprintf(line, cap, "%.77s %.37s x%" PRIu32, name, tag, item->count);
        else
            snprintf(line, cap, "%.89s %.37s", name, tag);
    } else if (unid > 0u && id_count > 0u) {
        snprintf(line, cap, "%.100s x%" PRIu32 " (+%" PRIu32 "?)", name, id_count, unid);
    } else if (item->count > 1u) {
        snprintf(line, cap, "%.115s x%" PRIu32, name, item->count);
    } else {
        return name;
    }
    return line;
}

static bool format_inv_tooltip_text(const struct inq_world *world, int32_t bag_idx,
                                    int32_t eq_slot, char *out, size_t cap)
{
    const char *item_id = NULL;
    if (bag_idx >= 0 && (size_t)bag_idx < inv_bag_item_count(world)) {
        const struct inq_world_inv_item *item = &world->inventory[bag_idx];
        item_id = item->item_id;
        const char *label = format_bag_item_label(world, item, out, cap);
        if (label != out)
            snprintf(out, cap, "%s", label);
    } else if (eq_slot >= 0 && eq_slot < INQ_EQUIP_COUNT && world->equip[eq_slot][0]) {
        item_id = world->equip[eq_slot];
        const char *name = panel_item_name(world, world->equip[eq_slot]);
        char tag[38];
        int32_t dur;
        if (format_equip_dur_tag(world, (enum inq_equip_slot)eq_slot, tag, sizeof tag, &dur))
            snprintf(out, cap, "%.89s %.37s", name, tag);
        else
            snprintf(out, cap, "%s", name);
    } else {
        return false;
    }
    if (cap == 0u || out[0] == '\0')
        return false;
    const struct inq_item_def *def = inq_itm_find(&world->itm_db, item_id);
    if (def) {
        size_t used = strlen(out);
        if (used < cap)
            (void)snprintf(out + used, cap - used,
                           " Dmg %" PRId32 "-%" PRId32 " Arm/Q %" PRId32
                           " Req Lvl %" PRId32 " Gold %" PRId32,
                           def->hit_min, def->hit_max, def->quality,
                           def->req_level, def->price);
    }
    return out[0] != '\0';
}

static void push_inventory_panel(struct panel_text *left, struct panel_text *right,
                                 const struct inq_world *world, size_t scroll, int32_t step,
                                 uint32_t vw, uint32_t vh)
{
    static const char *const slots[INQ_EQUIP_COUNT] = {
        "ARMOR", "WEAPON", "SHIELD", "HELM", "BOOTS", "GLOVES", "AMULET", "RING", "BELT",
        [INQ_EQUIP_RING2] = "Ring 2"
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
        const char *name = format_bag_item_label(world, &world->inventory[i], line, sizeof line);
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
        char tag[38];
        int32_t dur;
        if (format_equip_dur_tag(world, (enum inq_equip_slot)i, tag, sizeof tag, &dur)) {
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

static void push_box_text_at(const struct panel_text *text, struct inq_rect_i32 rect,
                             int32_t step, int align, int32_t y_sort, const char *line,
                             struct inq_rgba8 color)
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
    inq_render_draw_bfi_text_clipped(text->scene, 3u, y_sort, text->font, text->atlas,
                                     x, y, max_w, max_y, line, color);
}

static void push_stats_box(const struct panel_text *text, struct inq_rect_i32 rect,
                           int32_t step, int align, const char *line, struct inq_rgba8 color)
{
    push_box_text_at(text, rect, step, align, 30, line, color);
}

static int32_t inv_tooltip_axis(int64_t pos, uint32_t span, uint32_t size)
{
    int32_t margin = span > 16u ? 8 : 0;
    int64_t end = (int64_t)span - size - margin;
    if (pos < margin)
        pos = margin;
    return clamp_i32(pos > end ? end : pos);
}

static void push_inv_tooltip(struct inq_scene *scene, const struct panel_text *text,
                             const char *label, int32_t anchor_x, int32_t anchor_y,
                             uint32_t vw, uint32_t vh, int32_t y_sort)
{
    const struct inq_rgba8 ivory = { 235u, 224u, 200u, 255u };
    uint32_t tw = (uint32_t)bfi_text_width(text->font, label) + 12u;
    uint32_t th = (uint32_t)reader_line_height(text->font) + 8u;
    uint32_t max_w = vw > 16u ? vw - 16u : vw;
    uint32_t max_h = vh > 16u ? vh - 16u : vh;
    uint32_t w = tw < max_w ? tw : max_w;
    uint32_t h = th < max_h ? th : max_h;
    int64_t bx = (int64_t)anchor_x + 12;
    int64_t by = (int64_t)anchor_y - h - 6;
    if (bx + w > (int64_t)vw - 8) bx = (int64_t)anchor_x - w - 14;
    if (by < 8) by = (int64_t)anchor_y + 20;
    struct inq_rect_i32 box = { inv_tooltip_axis(bx, vw, w),
                                inv_tooltip_axis(by, vh, h), w, h };
    (void)inq_scene_push_rect(scene, 3u, y_sort, box, panel_gold);
    if (w > 2u && h > 2u) {
        struct inq_rect_i32 inner = {
            clamp_i32((int64_t)box.x + 1), clamp_i32((int64_t)box.y + 1), w - 2u, h - 2u
        };
        (void)inq_scene_push_rect(scene, 3u, y_sort + 1, inner,
                                  (struct inq_rgba8){ 20u, 18u, 24u, 238u });
        push_box_text_at(text, inner, 16, 1, y_sort + 2, label, ivory);
    }
}

static void push_inv_item_fallback(struct inq_scene *scene, const struct panel_text *text,
                                   bool has_text, const char *label, struct inq_rect_i32 cell,
                                   uint32_t vw, uint32_t vh)
{
    const struct inq_rgba8 ivory = { 235u, 224u, 200u, 255u };
    if (has_text) {
        const char *end = label;
        for (unsigned cp = 0u; cp < 3u && *end; ++cp)
            (void)bfi_decode_utf8(&end);
        char tag[3u * 4u + 1u];
        size_t len = (size_t)(end - label);
        memcpy(tag, label, len);
        tag[len] = '\0';

        struct inq_rect_i32 inset = cell;
        if (inset.w > 4u && inset.h > 4u) {
            inset.x = clamp_i32((int64_t)inset.x + 2);
            inset.y = clamp_i32((int64_t)inset.y + 2);
            inset.w -= 4u;
            inset.h -= 4u;
        }
        (void)inq_scene_push_rect(scene, 3u, 8, inset,
                                  (struct inq_rgba8){ 26u, 22u, 28u, 210u });
        push_box_text_at(text, cell, 16, 1, 9, tag, ivory);
    } else {
        struct inq_rect_i32 tag = fit_item_sprite_rect(cell, 10u, 6u, vw, vh);
        (void)inq_scene_push_rect(scene, 3u, 8, tag, ivory);
    }
}

static void push_widget_inventory_panel(struct inq_scene *scene, struct inq_world *world,
                                         const struct inq_lgfx_node *right, uint32_t vw, uint32_t vh,
                                         int32_t cursor_x, int32_t cursor_y)
{
    const struct inq_rgba8 ivory = { 235u, 224u, 200u, 255u };
    struct panel_text text = { 0 };
    bool has_text = load_modal_text(&text, scene, world);
    uint32_t line_h = has_text ? (uint32_t)reader_line_height(text.font) : 0u;
    size_t count = inv_bag_item_count(world);
    char line[16];
    for (size_t i = 0u; i < count; ++i) {
        const struct inq_world_inv_item *item = &world->inventory[i];
        int32_t cell_idx = inq_world_inv_cell_of(world, i);
        if (cell_idx < 0)
            continue;
        struct inq_rect_i32 cell = inv_bag_cell_rect(right, (size_t)cell_idx, vw, vh);
        if (world->inv_mode == 3u && (int32_t)i == world->alchemy_slot_a)
            (void)inq_scene_push_rect(scene, 3u, 7, cell,
                                      (struct inq_rgba8){ 105u, 77u, 36u, 115u });
        if (!push_inv_item_icon(scene, world, item->item_id,
                                item->icon_tier ? item->icon_tier : 1u, cell, vw, vh))
            push_inv_item_fallback(scene, &text, has_text, panel_inv_item_label(world, item),
                                   cell, vw, vh);
        if (has_text && item->count > 1u) {
            struct inq_rect_i32 band = cell;
            band.h = cell.h < line_h ? cell.h : line_h;
            band.y = clamp_i32((int64_t)cell.y + cell.h - band.h);
            snprintf(line, sizeof line, "%" PRIu32, item->count);
            uint32_t badge_w = (uint32_t)bfi_text_width(text.font, line) + 2u;
            if (badge_w < band.w) {
                band.x = clamp_i32((int64_t)cell.x + cell.w - badge_w);
                band.w = badge_w;
            }
            (void)inq_scene_push_rect(scene, 3u, 29, band,
                                      (struct inq_rgba8){ 20u, 18u, 24u, 225u });
            push_stats_box(&text, band, 16, 2, line, ivory);
        }
    }

    if (has_text) {
        struct inq_rect_i32 gold_rect = panel_widget_rect(
            right, inv_cash_widget, (const int32_t[4]){ 575, 533, 77, 15 }, vw, vh);
        gold_rect.w = gold_rect.w > 4u ? gold_rect.w - 3u : gold_rect.w;
        snprintf(line, sizeof line, "%" PRId32, world->gold);
        push_stats_box(&text, gold_rect, 16, 2, line, ivory);
    }

    if (has_text && world->inv_mode != 0u) {
        const char *mode_msg = world->inv_mode == 1u ? "REPAIR: click item" :
            (world->inv_mode == 2u ? "IDENTIFY: click item" : "ALCHEMY: click 2 potions");
        struct inq_rect_i32 banner = panel_ui_rect((const int32_t[4]){ 548, 507, 262, 18 }, vw, vh);
        (void)inq_scene_push_rect(scene, 3u, 28, banner,
                                  (struct inq_rgba8){ 20u, 18u, 24u, 225u });
        push_stats_box(&text, banner, 16, 1, mode_msg, panel_gold);
    }

    if (has_text) {
        int32_t h_bag = inq_world_inv_row_at(world, vw, vh, 0, cursor_x, cursor_y);
        int32_t h_eq = h_bag < 0 ? inq_world_equip_slot_at(world, vw, vh, 0, cursor_x, cursor_y) : -1;
        char tip[128];
        if (format_inv_tooltip_text(world, h_bag, h_eq, tip, sizeof tip))
            push_inv_tooltip(scene, &text, tip, cursor_x, cursor_y, vw, vh, 32);
    }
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
            "stats-float-box-label-ram.tga", skill_row_subrect(node, r, 0, 0, 227, 25, vw, vh), 6);
        push_skill_row_sprite(summary.scene, world, folder,
            "stats-float-box-label-number-area.tga", skill_row_subrect(node, r, 155, 6, 29, 12, vw, vh), 7);
        push_skill_row_sprite(summary.scene, world, folder,
            "stats-float-box-label-butt-decrease-unuse.tga", skill_row_subrect(node, r, 186, 2, 18, 19, vw, vh), 7);
        push_skill_row_sprite(summary.scene, world, folder,
            row->can_upgrade ? "stats-float-box-label-butt-increase-normal.tga" :
                               "stats-float-box-label-butt-increase-unuse.tga",
            skill_row_subrect(node, r, 204, 2, 17, 19, vw, vh), 7);
        const char *label = char_skill_row_name(world, row);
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

static void push_ssbook_icon(struct inq_scene *scene, struct inq_world *world,
                             const char *path, struct inq_rect_i32 slot, int32_t y_sort,
                             struct inq_rgba8 tint, uint32_t vw, uint32_t vh,
                             int32_t clip_bottom)
{
    struct inq_surface_view sprite;
    if (!load_sprite(world, path, false, &sprite))
        return;
    struct inq_rect_i32 src = { 0, 0, sprite.w, sprite.h };
    struct inq_rect_i32 dst = fit_item_sprite_rect(slot, sprite.w, sprite.h, vw, vh);
    if (dst.w == 0u || dst.h == 0u)
        return;
    if (clip_bottom > 0) {
        if (dst.y >= clip_bottom)
            return;
        if ((int64_t)dst.y + (int64_t)dst.h > (int64_t)clip_bottom) {
            uint32_t new_h = (uint32_t)((int64_t)clip_bottom - (int64_t)dst.y);
            uint32_t src_h =
                (uint32_t)(((uint64_t)new_h * (uint64_t)sprite.h + dst.h / 2u) / dst.h);
            if (src_h < 1u)
                src_h = 1u;
            if (src_h > sprite.h)
                src_h = sprite.h;
            src.h = src_h;
            dst.h = new_h;
        }
    }
    (void)inq_scene_push_sprite(scene, 3u, y_sort, sprite, src, dst, tint, false);
}

static size_t ssbook_selected_skill_index(const struct inq_world *world)
{
    return world->selected_skill_row >= 1u
        ? (size_t)(world->selected_skill_row - 1u) : SIZE_MAX;
}

static const struct inq_spell_info *ssbook_selected_spell(const struct inq_world *world,
                                                          enum inq_magic_school school)
{
    const struct inq_spell_info *selected = world->selected_catalog_spell >= 1u
        ? inq_world_spell_catalog_info(world->selected_catalog_spell - 1u) : NULL;
    if (!selected || selected->school != school)
        selected = inq_world_spell_catalog_info(inq_world_magic_school_spell_id(school, 0u));
    return selected;
}

static bool ssbook_selected_detail_desc(const struct inq_world *world, char *out, size_t cap)
{
    if (!world || !out || cap == 0u)
        return false;
    out[0] = '\0';

    const char *raw;
    int32_t rank;
    if (world->spellbook_mode != 0u) {
        size_t sel = ssbook_selected_skill_index(world);
        if (sel == SIZE_MAX)
            return false;
        struct char_skill_row rows[CHAR_SKILL_MAX_ROWS];
        size_t count = collect_char_skills(world, rows, CHAR_SKILL_MAX_ROWS);
        if (sel >= count)
            return false;
        raw = char_skill_row_desc(world, &rows[sel]);
        rank = rows[sel].rank;
    } else {
        if (world->spellbook_tab < 1u || world->spellbook_tab > INQ_MAGIC_SCHOOL_COUNT)
            return false;
        enum inq_magic_school school = (enum inq_magic_school)(world->spellbook_tab - 1u);
        const struct inq_spell_info *selected = ssbook_selected_spell(world, school);
        if (!selected)
            return false;
        raw = inq_world_spell_localized_desc(world, selected->id);
        rank = inq_world_magic_school_rank(world, school);
    }
    inq_world_format_desc(raw, rank > 0 ? rank : 1, out, cap);
    return true;
}

static void ssbook_detail_inner_box(const struct inq_lgfx_node *node, int32_t in[4])
{
    int32_t rb[4];
    ssbook_right_box(node, rb);
    in[0] = rb[0] + 21;
    in[1] = rb[1] + 20;
    in[2] = rb[2] > 38 ? rb[2] - 38 : 1;
    in[3] = rb[3] > 60 ? rb[3] - 60 : 1;
}

static void measure_text_window_scroll(const struct inq_bfi_font *font, int32_t width,
                                       int32_t body_y, int32_t body_bottom, const char *desc_buf,
                                       int32_t *out_line_h, int32_t *out_page_lines,
                                       int32_t *out_max_scroll)
{
    int32_t line_h = reader_line_height(font);
    int64_t pane_h = (int64_t)body_bottom - body_y;
    int32_t page_lines = font && pane_h >= line_h ? clamp_i32(pane_h / line_h) : 1;
    int32_t max_scroll = 0;
    if (font && desc_buf && desc_buf[0] && pane_h > 0 && width > 0) {
        int64_t body_h = inq_render_measure_bfi_height(font, width, desc_buf);
        if (body_h > pane_h)
            max_scroll = (int32_t)((body_h - pane_h + line_h - 1) / line_h);
    }
    if (out_line_h)
        *out_line_h = line_h;
    if (out_page_lines)
        *out_page_lines = page_lines;
    if (out_max_scroll)
        *out_max_scroll = max_scroll;
}

static void ssbook_measure_detail(const struct inq_lgfx_node *node, uint32_t vw, uint32_t vh,
                                  const struct inq_bfi_font *font, const char *desc_buf,
                                  struct inq_rect_i32 *out_right, int32_t *out_body_y,
                                  int32_t *out_body_bottom, int32_t *out_line_h,
                                  int32_t *out_page_lines, int32_t *out_max_scroll)
{
    int32_t in[4];
    ssbook_detail_inner_box(node, in);
    struct inq_rect_i32 right_rect = panel_ui_rect(in, vw, vh);
    int32_t body_y = panel_ui_rect((const int32_t[4]){ 0, in[1] + 55, 0, 0 }, vw, vh).y;
    int32_t body_bottom = clamp_i32((int64_t)right_rect.y + right_rect.h);
    if (out_right)
        *out_right = right_rect;
    if (out_body_y)
        *out_body_y = body_y;
    if (out_body_bottom)
        *out_body_bottom = body_bottom;
    measure_text_window_scroll(font, (int32_t)right_rect.w, body_y, body_bottom, desc_buf,
                               out_line_h, out_page_lines, out_max_scroll);
}

static void fallback_skillbook_measure_detail(const struct inq_world *world, uint32_t vw,
                                              uint32_t vh, const struct inq_bfi_font *font,
                                              const char *desc_buf, int32_t *out_line_h,
                                              int32_t *out_page_lines, int32_t *out_max_scroll)
{
    struct inq_rect_i32 col = panel_text_column(vw, vh, true);
    int32_t step = panel_font_step(world);
    int32_t body_y = clamp_i32((int64_t)col.y + 2 * (int64_t)step);
    int32_t bottom = panel_text_bottom(vw, vh);
    measure_text_window_scroll(font, (int32_t)col.w, body_y, bottom, desc_buf,
                               out_line_h, out_page_lines, out_max_scroll);
}

static const struct inq_bfi_font *ssbook_detail_font(const struct inq_world *world)
{
    return world->has_font_small ? &world->font_small :
           world->has_font_main ? &world->font_main : NULL;
}

int32_t inq_world_spellbook_detail_page_lines(const struct inq_world *world, uint32_t vw, uint32_t vh)
{
    if (!world)
        return 1;
    const struct inq_lgfx_node *node = find_ssbook_node(world);
    const struct inq_bfi_font *font = ssbook_detail_font(world);
    int32_t page_lines;
    if (has_ssbook_layout(node))
        ssbook_measure_detail(node, vw, vh, font, NULL,
                              NULL, NULL, NULL, NULL, &page_lines, NULL);
    else if (world->spellbook_mode != 0u)
        fallback_skillbook_measure_detail(world, vw, vh, font, NULL, NULL, &page_lines, NULL);
    else
        return 1;
    return page_lines;
}

int32_t inq_world_spellbook_detail_max_scroll(const struct inq_world *world, uint32_t vw, uint32_t vh)
{
    if (!world)
        return 0;
    const struct inq_lgfx_node *node = find_ssbook_node(world);
    bool ssbook = has_ssbook_layout(node);
    if (!ssbook && world->spellbook_mode == 0u)
        return 0;
    char desc_buf[2048];
    if (!ssbook_selected_detail_desc(world, desc_buf, sizeof desc_buf))
        return 0;
    int32_t max_scroll;
    const struct inq_bfi_font *font = ssbook_detail_font(world);
    if (ssbook)
        ssbook_measure_detail(node, vw, vh, font, desc_buf,
                              NULL, NULL, NULL, NULL, NULL, &max_scroll);
    else
        fallback_skillbook_measure_detail(world, vw, vh, font, desc_buf, NULL, NULL, &max_scroll);
    return max_scroll;
}

static void push_widget_ssbook(struct inq_scene *scene, struct inq_world *world,
                               const struct inq_lgfx_node *node, size_t scroll,
                               uint32_t vw, uint32_t vh)
{
    /* In ssbook_uic (paladin.gfx/knez.gfx/zlodej.gfx), spell mode with tab 0
       shows the original blank spread. There is no Quick-spell tab. Select one
       of the seven school gems or Skillbook. */
    if (world->spellbook_mode == 0u &&
        (world->spellbook_tab == 0u || world->spellbook_tab > INQ_MAGIC_SCHOOL_COUNT))
        return;

    int32_t lb[4];
    ssbook_left_box(node, lb);
    struct inq_rect_i32 left_clip = panel_ui_rect((const int32_t[4]){
        lb[0], lb[1], lb[2], lb[3] > 1 ? lb[3] - 1 : lb[3]
    }, vw, vh);
    int32_t left_bottom = clamp_i32((int64_t)left_clip.y + (int64_t)left_clip.h);

    const struct inq_rgba8 ivory = { 235u, 224u, 200u, 255u };
    const struct inq_rgba8 muted = { 145u, 138u, 126u, 255u };
    struct panel_text text = { 0 };
    bool has_text = load_modal_text(&text, scene, world);
    int32_t step = has_text ? reader_line_height(text.font) : 16;
    char icon_path[INQ_VFS_PATH_MAX];
    const char *title;
    char stat_line[128];

    if (world->spellbook_mode != 0u) {
        struct char_skill_row rows[CHAR_SKILL_MAX_ROWS];
        size_t count = collect_char_skills(world, rows, CHAR_SKILL_MAX_ROWS);
        size_t visible = count < SSBOOK_VISIBLE_ROWS ? count : SSBOOK_VISIBLE_ROWS;
        size_t start = panel_clamped_scroll(scroll, count, visible);
        size_t sel = ssbook_selected_skill_index(world);
        for (size_t r = 0u; r < visible; ++r) {
            const struct char_skill_row *row = &rows[start + r];
            if (ssbook_skill_icon_path(row->is_magic ? (int32_t)row->school : row->skill_id,
                                       row->is_magic, icon_path, sizeof icon_path))
                push_ssbook_icon(scene, world, icon_path, ssbook_icon_rect(node, r, vw, vh),
                                 10, white, vw, vh, left_bottom);
            if (has_text) {
                const char *label = char_skill_row_name(world, row);
                push_box_text_at(&text, ssbook_label_rect(node, r, vw, vh), step, 0, 15,
                                 label, start + r == sel ? panel_gold : ivory);
            }
        }
        if (sel >= count || !has_text)
            return;

        const struct char_skill_row *row = &rows[sel];
        if (!ssbook_skill_icon_path(row->is_magic ? (int32_t)row->school : row->skill_id,
                                   row->is_magic, icon_path, sizeof icon_path))
            icon_path[0] = '\0';
        title = char_skill_row_name(world, row);
        snprintf(stat_line, sizeof stat_line, "%s: %" PRId32,
                 inq_world_ui_text(world, "Level", "Rank"), row->rank);
    } else {
        enum inq_magic_school school = (enum inq_magic_school)(world->spellbook_tab - 1u);
        unsigned k_idx = ssbook_schools[school].k_idx;
        const struct inq_spell_info *selected = ssbook_selected_spell(world, school);
        size_t start = panel_clamped_scroll(scroll, 10u, SSBOOK_VISIBLE_ROWS);
        for (size_t r = 0u; r < SSBOOK_VISIBLE_ROWS; ++r) {
            size_t idx = start + r;
            uint32_t spell_id = inq_world_magic_school_spell_id(school, idx);
            bool avail = inq_world_spell_is_available(world, spell_id);
            snprintf(icon_path, sizeof icon_path, "graphics/icons/k%u_s%02u_a.tga",
                     k_idx, (unsigned)(idx + 1u));
            struct inq_rgba8 tint = avail ? white : (struct inq_rgba8){ 140u, 135u, 130u, 220u };
            push_ssbook_icon(scene, world, icon_path, ssbook_icon_rect(node, r, vw, vh),
                             10, tint, vw, vh, left_bottom);
            if (has_text) {
                struct inq_rgba8 color = selected && spell_id == selected->id
                    ? panel_gold : (avail ? ivory : muted);
                push_box_text_at(&text, ssbook_label_rect(node, r, vw, vh), step, 0, 15,
                                 inq_world_spell_catalog_name(world, spell_id), color);
            }
        }
        if (!selected || !has_text)
            return;

        snprintf(icon_path, sizeof icon_path, "graphics/icons/k%u_s%02u_a.tga",
                 k_idx, (unsigned)(selected->id % 10u + 1u));
        title = inq_world_spell_catalog_name(world, selected->id);
        snprintf(stat_line, sizeof stat_line, "%s: %" PRId32,
                 inq_world_ui_text(world, "Mana", "Mana"),
                 inq_world_spell_catalog_cost(world, selected->id));
    }

    int32_t in[4];
    ssbook_detail_inner_box(node, in);
    struct inq_rect_i32 icon_rect = panel_ui_rect((const int32_t[4]){ in[0], in[1], 45, 45 },
                                                 vw, vh);
    push_ssbook_icon(scene, world, icon_path, icon_rect, 15, white, vw, vh, 0);

    int32_t title_w = in[2] > 53 ? in[2] - 53 : 1;
    struct inq_rect_i32 title_rect = panel_ui_rect((const int32_t[4]){
        in[0] + 53, in[1], title_w, 20
    }, vw, vh);
    struct inq_rect_i32 stat_rect = panel_ui_rect((const int32_t[4]){
        in[0] + 53, in[1] + 22, title_w, 20
    }, vw, vh);
    push_box_text_at(&text, title_rect, step, 0, 15, title, panel_gold);
    push_box_text_at(&text, stat_rect, step, 0, 15, stat_line, ivory);

    char desc_buf[2048];
    if (!ssbook_selected_detail_desc(world, desc_buf, sizeof desc_buf))
        return;
    struct inq_rect_i32 right_rect;
    int32_t body_y, body_bottom, line_h, max_dscroll;
    ssbook_measure_detail(node, vw, vh, text.font, desc_buf, &right_rect, &body_y,
                          &body_bottom, &line_h, NULL, &max_dscroll);
    int32_t dscroll = world->spellbook_detail_scroll;
    if (dscroll < 0)
        dscroll = 0;
    else if (dscroll > max_dscroll)
        dscroll = max_dscroll;
    int32_t draw_y = clamp_i32((int64_t)body_y - (int64_t)dscroll * line_h);
    inq_render_draw_bfi_text_window(scene, 3u, 15, text.font, text.atlas,
                                    right_rect.x, draw_y, (int32_t)right_rect.w,
                                    body_y, body_bottom, desc_buf, ivory);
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

static void push_fallback_skillbook(struct panel_text *left, struct panel_text *right,
                                   const struct inq_world *world, size_t scroll, int32_t step)
{
    struct char_skill_row rows[CHAR_SKILL_MAX_ROWS];
    size_t count = collect_char_skills(world, rows, CHAR_SKILL_MAX_ROWS);
    char line[128];
    push_panel_row(left, step, "SKILLS", panel_gold);
    size_t visible = panel_visible_rows(
        (struct inq_rect_i32){ left->x, left->y, (uint32_t)left->w, 0u },
        left->bottom, step, 0u, count);
    size_t start = panel_clamped_scroll(scroll, count, visible);
    size_t sel = world->selected_skill_row >= 1u
        ? (size_t)(world->selected_skill_row - 1u) : SIZE_MAX;
    for (size_t i = start; i < count && left->y < left->bottom; ++i) {
        const struct char_skill_row *row = &rows[i];
        if (i == sel)
            (void)inq_scene_push_rect(left->scene, 3u, 29, current_panel_row(left, step),
                                      (struct inq_rgba8){ 105u, 77u, 36u, 115u });
        snprintf(line, sizeof line, "%s (%" PRId32 ")",
                 char_skill_row_name(world, row),
                 row->rank);
        push_panel_row(left, step, line, i == sel ? panel_gold : panel_cream);
    }

    if (sel < count) {
        const struct char_skill_row *row = &rows[sel];
        push_panel_row(right, step,
                       char_skill_row_name(world, row),
                       panel_gold);
        snprintf(line, sizeof line, "Level: %" PRId32, row->rank);
        push_panel_row(right, step, line, panel_cream);
        char desc_buf[2048];
        inq_world_format_desc(char_skill_row_desc(world, row),
                              row->rank > 0 ? row->rank : 1, desc_buf, sizeof desc_buf);
        int32_t line_h, max_dscroll;
        measure_text_window_scroll(right->font, right->w, right->y, right->bottom, desc_buf,
                                   &line_h, NULL, &max_dscroll);
        int32_t dscroll = world->spellbook_detail_scroll;
        if (dscroll < 0)
            dscroll = 0;
        if (dscroll > max_dscroll)
            dscroll = max_dscroll;
        int32_t draw_y = clamp_i32((int64_t)right->y - (int64_t)dscroll * line_h);
        inq_render_draw_bfi_text_window(right->scene, 3u, 30, right->font, right->atlas,
                                        right->x, draw_y, right->w, right->y, right->bottom,
                                        desc_buf, panel_cream);
    } else {
        push_panel_row(right, step, "Click a skill to inspect", panel_cream);
        push_panel_row(right, step, "[B] Spells  [K] Skills", panel_cream);
    }
}

static void push_prayer_panel(struct panel_text *left, struct panel_text *right,
                              const struct inq_world *world, size_t scroll, int32_t step,
                              uint32_t vw, uint32_t vh)
{
    static const char *const labels[] = { "Quick", "Div", "TF", "Mir", "Inq", "Her", "Pag", "Inf" };
    struct panel_text tab_text = *left;
    if (world->spellbook_mode != 0u)
        push_fallback_skillbook(left, right, world, scroll, step);
    else if (world->spellbook_tab >= 1u && world->spellbook_tab <= INQ_MAGIC_SCHOOL_COUNT)
        push_school_spells(left, right, world, scroll, step,
                           (enum inq_magic_school)(world->spellbook_tab - 1u));
    else
        push_quick_spells(left, right, world, scroll, step);

    for (size_t i = 0u; i < sizeof labels / sizeof labels[0]; ++i) {
        bool available = i == 0u ||
            inq_world_magic_school_unlocked(world, (enum inq_magic_school)(i - 1u));
        push_modal_action_btn(left->scene, tab_text, spellbook_tab_rect(vw, vh, i),
                              labels[i], i == world->spellbook_tab && world->spellbook_mode == 0u,
                              available);
    }
}

static void push_panel_text(struct inq_scene *scene, struct inq_world *world,
                            uint32_t vw, uint32_t vh, int32_t ui_screen, int32_t scroll_offset,
                            int32_t cursor_x, int32_t cursor_y)
{
    if (ui_screen == 1 && has_inv_gfx_layout(world)) {
        push_widget_inventory_panel(scene, world, find_inv_right_node(world), vw, vh,
                                    cursor_x, cursor_y);
        return;
    }
    if (ui_screen == 2) {
        const struct inq_lgfx_node *jnode = find_journal_node(world);
        if (has_journal_layout(jnode)) {
            push_widget_journal(scene, world, jnode, vw, vh);
            return;
        }
    }
    if (ui_screen == 5) {
        const struct inq_lgfx_node *snode = find_ssbook_node(world);
        if (has_ssbook_layout(snode)) {
            push_widget_ssbook(scene, world, snode, panel_scroll_row(scroll_offset), vw, vh);
            return;
        }
    }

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
        char sbuf[512]; bool heap_owned = false;
        char *label = entry->is_player ? prefix_dialogue_text("> ", text, sbuf, &heap_owned) : NULL;
        heights[i] = inq_render_measure_bfi_height(layout->font, (int32_t)layout->w,
                                                   label ? label : text);
        if (heap_owned) free(label);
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

static void push_dialogue_text_backing(struct inq_scene *scene, struct inq_rect_i32 line)
{
    enum { EDGE = 6, WIDTH = 2 * EDGE + 1, HEIGHT = 20 };
    /* Separable opacity ramps soften both the ends and the long edges. */
#define BACKING_PIXEL(a, x) 14u, 12u, 12u, ((a) * (x) / 255u)
#define BACKING_ROW(a) \
    BACKING_PIXEL(a, 9u), BACKING_PIXEL(a, 33u), BACKING_PIXEL(a, 72u), \
    BACKING_PIXEL(a, 128u), BACKING_PIXEL(a, 191u), BACKING_PIXEL(a, 236u), \
    BACKING_PIXEL(a, 255u), \
    BACKING_PIXEL(a, 236u), BACKING_PIXEL(a, 191u), BACKING_PIXEL(a, 128u), \
    BACKING_PIXEL(a, 72u), BACKING_PIXEL(a, 33u), BACKING_PIXEL(a, 9u)
    static const uint8_t pixels[HEIGHT * WIDTH * 4] = {
        BACKING_ROW(5u), BACKING_ROW(19u), BACKING_ROW(48u), BACKING_ROW(87u),
        BACKING_ROW(127u), BACKING_ROW(157u), BACKING_ROW(174u), BACKING_ROW(182u),
        BACKING_ROW(182u), BACKING_ROW(182u), BACKING_ROW(182u), BACKING_ROW(182u),
        BACKING_ROW(182u), BACKING_ROW(174u), BACKING_ROW(157u), BACKING_ROW(127u),
        BACKING_ROW(87u), BACKING_ROW(48u), BACKING_ROW(19u), BACKING_ROW(5u)
    };
#undef BACKING_ROW
#undef BACKING_PIXEL
    const struct inq_surface_view mask = { pixels, WIDTH, HEIGHT, WIDTH * 4, UINT64_C(0xbe8bf0708bde9165) };
    const struct inq_rgba8 white = { 255u, 255u, 255u, 255u };
    int32_t y = line.y - 2;
    (void)inq_scene_push_sprite(scene, 3u, 29, mask,
        (struct inq_rect_i32){0, 0, EDGE, HEIGHT},
        (struct inq_rect_i32){line.x - EDGE, y, EDGE, HEIGHT}, white, false);
    (void)inq_scene_push_sprite(scene, 3u, 29, mask,
        (struct inq_rect_i32){EDGE, 0, 1, HEIGHT},
        (struct inq_rect_i32){line.x, y, line.w, HEIGHT}, white, false);
    (void)inq_scene_push_sprite(scene, 3u, 29, mask,
        (struct inq_rect_i32){EDGE + 1, 0, EDGE, HEIGHT},
        (struct inq_rect_i32){line.x + (int32_t)line.w, y, EDGE, HEIGHT}, white, false);
}

static void push_readable_dialogue_text(const struct panel_text *text, int32_t top,
                                        const char *line, struct inq_rgba8 color)
{
    struct inq_scene *scene = text->scene;
    uint32_t first = scene->count;
    inq_render_draw_bfi_text_window(scene, 3u, 30, text->font, text->atlas,
                                    text->x, text->y, text->w, top, text->bottom,
                                    line, color);
    uint32_t end = scene->count;
    for (uint32_t i = first; i < end;) {
        struct inq_rect_i32 row = scene->cmds[i].dst;
        int32_t right = row.x + (int32_t)row.w;
        while (++i < end && scene->cmds[i].dst.y == row.y) {
            const struct inq_rect_i32 *glyph = &scene->cmds[i].dst;
            right = glyph->x + (int32_t)glyph->w;
        }
        row.w = (uint32_t)(right - row.x);
        push_dialogue_text_backing(scene, row);
    }
}

static void push_dialogue_panel(struct inq_scene *scene, struct inq_world *world,
                                uint32_t vw, uint32_t vh)
{
    bool readable = world->readable_dialogue;
    const struct inq_lgfx_node *node = find_panel_node(world, "dialogbox_uic");
    struct dialogue_layout layout;
    measure_dialogue_layout(world, vw, vh, &layout);
    struct inq_rect_i32 area = layout.area;
    struct inq_rect_i32 backdrop = node ? area :
        scale_ui_rect((const int32_t[4]){ 196, 94, 669, 462 }, vw, vh);
    (void)inq_scene_push_rect(scene, 3u, 4, backdrop, (struct inq_rgba8){20u, 18u, 24u, 235u});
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
    bool has_label = readable ? inq_render_readable_dialogue_font(&atlas) != NULL
                              : font && load_sprite(world, atlas_path, true, &atlas);
    struct inq_rgba8 body_color = readable ? (struct inq_rgba8){248u, 245u, 238u, 255u}
                                          : panel_cream;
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
    int32_t header_bottom = clamp_i32((int64_t)y + layout.title_h + (readable ? 0 : 6));
    if (header_bottom > history_bottom)
        header_bottom = history_bottom;
    struct panel_text header = { scene, font, atlas, x, y, header_w, header_bottom };
    if (header_w > 0) {
        if (readable)
            push_readable_dialogue_text(&header, y, world->dlg.npc_name, panel_gold);
        else
            push_panel_line(&header, world->dlg.npc_name, panel_gold);
    }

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
    int64_t hidden_top = readable
        ? (int64_t)(metrics.hist_max_scroll - hist_scroll) * metrics.line_h
        : dialogue_hidden_top(metrics.hist_overflow_px, metrics.line_h, hist_scroll);
    int64_t draw_y = (int64_t)layout.history_y - hidden_top;
    for (size_t i = 0u; i < count; ++i) {
        int64_t entry_h = heights[i];
        if (draw_y + entry_h > layout.history_y && draw_y < layout.history_bottom) {
            const struct inq_world_dlg_line *entry = &world->dlg.history[i];
            const char *text = entry->text ? entry->text : "";
            char sbuf[512];
            bool heap_owned = false;
            char *label = entry->is_player
                              ? prefix_dialogue_text("> ", text, sbuf, &heap_owned)
                              : NULL;
            struct inq_rgba8 color = entry->is_player
                ? (struct inq_rgba8){195u, 178u, 140u, 255u} : body_color;
            if (readable) {
                struct panel_text row = {scene, font, atlas, x, clamp_i32(draw_y),
                                         (int32_t)w, layout.history_bottom};
                push_readable_dialogue_text(&row, layout.history_y, label ? label : text, color);
            } else {
                inq_render_draw_bfi_text_window(scene, 3u, 30, font, atlas, x, clamp_i32(draw_y),
                                            (int32_t)w, layout.history_y, layout.history_bottom,
                                            label ? label : text, color);
            }
            if (label && label != sbuf)
                free(label);
        }
        draw_y += entry_h;
    }
    int32_t choice_bottom = clamp_i32((int64_t)area.y + area.h - 2);
    for (size_t k = 0; k < win_count; ++k) {
        const char *text = world->dlg.choices[win_start + k].text;
        if (!text)
            text = "";
        char sbuf[512]; bool heap_owned = false;
        char *label = dialogue_choice_label(win_start + k, text, sbuf, &heap_owned);
        const char *choice = label ? label : text;
        struct inq_rect_i32 rect = layout.choices[k];
        bool oversized = metrics.choice_max_scroll > 0 && k == 0u;
        int32_t row_bottom = clamp_i32((int64_t)rect.y + rect.h + (oversized || readable ? 0 : 6));
        if (row_bottom > choice_bottom)
            row_bottom = choice_bottom;
        struct inq_rgba8 color = (int32_t)(win_start + k) == selected ? panel_gold : body_color;
        if (readable) {
            int64_t hidden = oversized ? (int64_t)choice_scroll * metrics.line_h : 0;
            struct panel_text row = {scene, font, atlas, rect.x, clamp_i32((int64_t)rect.y - hidden),
                                     (int32_t)rect.w, row_bottom};
            push_readable_dialogue_text(&row, rect.y, choice, color);
        } else if (oversized) {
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
        if (heap_owned) free(label);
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

static void push_column_panel_backdrop(struct inq_scene *scene,
                                       uint32_t vw, uint32_t vh, struct trade_layout layout)
{
    struct inq_rect_i32 backdrop = scale_ui_rect((const int32_t[4]){ 96, 128, 832, 496 }, vw, vh);
    struct inq_rect_i32 frame = {
        clamp_i32((int64_t)backdrop.x - 2), clamp_i32((int64_t)backdrop.y - 2),
        backdrop.w + 4u, backdrop.h + 4u
    };
    const struct inq_rgba8 bronze = { 116u, 92u, 54u, 240u };
    const struct inq_rgba8 bronze_hdr = { 116u, 92u, 54u, 175u };
    const struct inq_rgba8 bronze_mid = { 116u, 92u, 54u, 150u };
    const struct inq_rgba8 fill = { 24u, 20u, 22u, 242u };
    const struct inq_rgba8 col_border = { 56u, 46u, 38u, 210u };
    const struct inq_rgba8 col_well = { 16u, 14u, 18u, 232u };
    (void)inq_scene_push_rect(scene, 3u, 3, frame, bronze);
    (void)inq_scene_push_rect(scene, 3u, 4, backdrop, fill);
    (void)inq_scene_push_rect(scene, 3u, 5,
                              scale_ui_rect((const int32_t[4]){ 112, 222, 800, 2 }, vw, vh),
                              bronze_hdr);
    (void)inq_scene_push_rect(scene, 3u, 5,
                              scale_ui_rect((const int32_t[4]){ 511, 142, 2, 404 }, vw, vh),
                              bronze_mid);
    for (size_t side = 0u; side < 2u; ++side) {
        struct inq_rect_i32 col = layout.columns[side];
        struct inq_rect_i32 border = {
            clamp_i32((int64_t)col.x - 1), clamp_i32((int64_t)col.y - 1),
            col.w + 2u, col.h + 2u
        };
        (void)inq_scene_push_rect(scene, 3u, 27, border, col_border);
        (void)inq_scene_push_rect(scene, 3u, 28, col, col_well);
    }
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
    push_column_panel_backdrop(scene, vw, vh, layout);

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
    push_column_panel_backdrop(scene, vw, vh, layout);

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
#if INQ_HAVE_FFMPEG
    const char *status = "Cutscene asset unavailable";
#elif defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__))
    const char *status = "Cutscene unavailable (asset / system ffmpeg / TMPDIR)";
#else
    const char *status = "Cutscene decoder unavailable in this build";
#endif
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

    struct inq_rect_i32 border = scale_ui_rect((const int32_t[4]){ 199, 705, 622, 58 }, vw, vh);
    struct inq_rect_i32 info = scale_ui_rect((const int32_t[4]){ 200, 706, 620, 56 }, vw, vh);
    (void)inq_scene_push_rect(scene, 3u, 24, border, (struct inq_rgba8){ 116u, 92u, 54u, 220u });
    (void)inq_scene_push_rect(scene, 3u, 25, info, (struct inq_rgba8){ 20u, 18u, 24u, 232u });
    if (has_text) {
        const char *act = act_roman_label(inq_world_current_act(world));
        const char *current = inq_world_level_display_name(world, world->level_name);
        char line[256];
        snprintf(line, sizeof line, "%s | %s", act, current);
        push_modal_line(text, scale_ui_rect((const int32_t[4]){ 210, 710, 600, 26 }, vw, vh),
                        line, panel_gold);
        if (hovered_level[0]) {
            snprintf(line, sizeof line, "%s | %s",
                     inq_world_level_display_name(world, hovered_level),
                     hovered_unlocked ? "Unlocked" : "Locked");
            push_modal_line(text, scale_ui_rect((const int32_t[4]){ 210, 736, 600, 26 }, vw, vh),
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
        size_t separator = count > 0u ? 1u : 0u;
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
    body[0] = '\0';
    char *out = body;
    for (size_t i = 0u; i < count; ++i) {
        if (i > 0u && out > body &&
            out[-1] != ' ' && out[-1] != '\n' && out[-1] != '\t' &&
            parts[i][0] != ' ' && parts[i][0] != '\n' && parts[i][0] != '\t')
            *out++ = ' ';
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
    return scale_ui_rect((const int32_t[4]){ 298, 142, 450, 466 }, vw, vh);
}

static struct inq_bfi_font act_banner_font(const struct inq_bfi_font *src)
{
    struct inq_bfi_font font = *src;
    if (src->line_gap > 13)
        font.line_gap = 13;
    return font;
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
    struct inq_bfi_font banner_font;
    if (font) {
        banner_font = act_banner_font(font);
        font = &banner_font;
    }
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
                                   (ani->box[2] > 0 && ani->box[3] > 0)
                                       ? scale_ui_rect(ani->box, vw, vh) : full);
        }
        struct inq_surface_view sv;
        struct inq_rect_i32 card = scale_ui_rect((const int32_t[4]){ 297, 124, 453, 484 }, vw, vh);
        if (load_sprite(world, "graphics/ui/act/text.tga", false, &sv))
            push_full_sprite(scene, 3u, 20, sv, card);
        else
            (void)inq_scene_push_rect(scene, 3u, 20, card, (struct inq_rgba8){ 241u, 224u, 186u, 255u });
    }
    if (!has_gfx) {
        struct inq_rect_i32 card = scale_ui_rect((const int32_t[4]){ 297, 124, 453, 484 }, vw, vh);
        (void)inq_scene_push_rect(scene, 3u, 20, card, (struct inq_rgba8){ 224u, 198u, 148u, 255u });
    }

    struct panel_text text = { 0 };
    struct inq_bfi_font banner_font;
    bool has_text = load_modal_text(&text, scene, world);
    if (has_text) {
        banner_font = act_banner_font(text.font);
        text.font = &banner_font;
        const struct inq_rgba8 ink = { 28u, 20u, 14u, 255u };
        if (!has_gfx)
            push_modal_line(text, scale_ui_rect((const int32_t[4]){ 314, 134, 420, 34 }, vw, vh),
                            act_roman_label(act), ink);
        char *allocated = act_banner_body_alloc(world, act);
        const char *body = allocated ? allocated : act_roman_label(act);
        struct inq_rect_i32 rect = act_text_rect(vw, vh);
        push_reader_body(text, rect, body, world->act_scroll, reader_line_height(text.font),
                         reader_overflow(text.font, rect, body), ink);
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
                        inq_scene_set_last_blend(scene, map_ani_blend(detail->blend_mode, detail->blend_flags));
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
            push_fullscreen_automap_marker(scene, world, vw, vh,
                                           world_render_npc_x(world, i), world_render_npc_y(world, i),
                                           16, 4u,
                                           npc->hostile ? (struct inq_rgba8){ 215u, 55u, 55u, 255u }
                                                        : (struct inq_rgba8){ 75u, 200u, 95u, 255u });
    }

    int32_t mx, my;
    inq_world_automap_world_to_uv(world, world_render_player_x(world), world_render_player_y(world),
                                  &mx, &my);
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
                inq_scene_set_last_blend(scene, map_ani_blend(ani->blend_mode, ani->blend_flags));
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
    bool widget_inventory = ui_screen == 1 && has_inv_gfx_layout(world);
    const struct inq_lgfx_node *node = NULL;
    if (widget_inventory)
        node = find_inv_left_node(world);
    else if (unislots)
        node = inq_world_find_ui_child(unislots->children, unislots->child_count, name);
    if (!node)
        node = find_panel_node(world, name);
    if (!node)
        (void)inq_scene_push_rect(scene, 3u, 0, panel, (struct inq_rgba8){ 20u, 18u, 24u, 240u });
    bool widget_journal = ui_screen == 2 && has_journal_layout(node);
    if (widget_inventory) {
        push_inv_left_lgfx_node(scene, world, node, vw, vh);
        push_inv_tab_strip(scene, world, "invbtns-left_uic", "lmapchar_btn", vw, vh);
        push_inv_right_lgfx_node(scene, world, find_inv_right_node(world), vw, vh);
        push_inv_tab_strip(scene, world, "invbtns-right_uic", "rbag1_btn", vw, vh);
    } else if (ui_screen == 4 && has_stats_layout(node))
        push_stats_lgfx_node(scene, world, node, vw, vh);
    else if (widget_journal)
        push_journal_lgfx_node(scene, world, node, vw, vh);
    else if (ui_screen == 5 && has_ssbook_layout(node))
        push_ssbook_lgfx_node(scene, world, node, vw, vh);
    else
        push_panel_lgfx_node(scene, world, node, 3u, 5, vw, vh, SIZE_MAX);
    if (ui_screen == 1 && !widget_inventory) {
        const struct inq_lgfx_node *right = find_inv_right_node(world);
        push_panel_lgfx_node(scene, world, right, 3u, 6, vw, vh, SIZE_MAX);
    }

    const struct inq_lgfx_node *frame = find_panel_node(world, "frame_uic");
    size_t skip = ui_screen == 4 ? 5u : SIZE_MAX;
    push_panel_lgfx_node(scene, world, frame, 3u, 4, vw, vh, skip);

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

    if (ui_screen == 2 && !widget_journal)
        push_journal_fallback_buttons(scene, world, node, vw, vh);
    push_panel_text(scene, world, vw, vh, ui_screen, scroll_offset, cursor_x, cursor_y);
}

static void push_stealth_status_pill(struct inq_scene *scene, struct inq_world *world)
{
    const bool both = world->stealth_active && world->steal_mode;
    const uint32_t pill_w = both ? 204u : 152u;
    const char *label = both ? "STEALTH + PICKPOCKET"
        : (world->stealth_active ? "STEALTH" : "[E] PICKPOCKET");

    (void)inq_scene_push_rect(scene, 3u, 28,
                              (struct inq_rect_i32){ 94, 11, pill_w + 2u, 24u },
                              (struct inq_rgba8){ 145u, 120u, 65u, 235u });
    (void)inq_scene_push_rect(scene, 3u, 29,
                              (struct inq_rect_i32){ 95, 12, pill_w, 22u },
                              (struct inq_rgba8){ 20u, 18u, 24u, 225u });

    struct panel_text text;
    if (load_modal_text(&text, scene, world))
        push_modal_line(text, (struct inq_rect_i32){ 101, 15, pill_w - 12u, 18u },
                        label, panel_gold);
}

static void push_combat_status_badge(struct inq_scene *scene, struct inq_world *world)
{
    const int32_t y = (world->stealth_active || world->steal_mode) ? 40 : 11;
    const struct inq_rgba8 border = world->exhausted
        ? (struct inq_rgba8){ 165u, 70u, 70u, 235u }
        : (struct inq_rgba8){ 145u, 120u, 65u, 235u };
    (void)inq_scene_push_rect(scene, 3u, 28,
                              (struct inq_rect_i32){ 94, y, 228u, 24u }, border);
    (void)inq_scene_push_rect(scene, 3u, 29,
                              (struct inq_rect_i32){ 95, y + 1, 226u, 22u },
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
    push_modal_line(text, (struct inq_rect_i32){ 101, y + 4, 212u, 18u }, line, panel_gold);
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
    int32_t card_x = vw > card_w + 124u ? (int32_t)(vw - card_w - 124u) : 12;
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

static void npc_anim_phase(const struct inq_chr *chr, const struct inq_world_npc *npc,
                           uint64_t tick, uint32_t *out_mode, uint32_t *out_step)
{
    size_t fidx;
    bool use_box;
    (void)npc_select_frame(chr, npc, tick, &fidx, &use_box, out_mode, out_step);
}

static void hash_level_nodes(struct inq_hash64 *h, const struct inq_world *world,
                             const struct inq_lgfx_node *children, size_t count,
                             bool is_root_level, uint32_t parent_tag, uint32_t depth,
                             int64_t off_x, int64_t off_y, uint32_t vw, uint32_t vh)
{
    if (count == 0u)
        return;
    bool stack_active[256] = { false };
    bool *heap_active = count > 256u ? calloc(count, sizeof *heap_active) : NULL;
    if (count > 256u && !heap_active)
        return;
    bool *active = heap_active ? heap_active : stack_active;
    struct world_view_bounds view = { -off_x, -off_y, -off_x + vw, -off_y + vh };
    select_level_children_in_view(world, children, count, is_root_level, view, active);
    for (size_t c = 0; c < count; ++c) {
        if (!active[c])
            continue;
        const struct inq_lgfx_node *node = &children[c];
        uint32_t tag = is_root_level ? (uint32_t)c : (parent_tag * 131u + (uint32_t)c + 1u);
        size_t muc_primary_idx = SIZE_MAX;
        uint8_t muc_filter = level_node_muc_filter(world, node, &muc_primary_idx);
        hash_level_anims(h, world, tag, node->name, node->widgets,
                         node->widget_count, node->anims, node->anim_count,
                         muc_filter, muc_primary_idx, off_x, off_y, vw, vh);
        if (depth + 1u < 8u && node->child_count > 0u) {
            hash_level_nodes(h, world, node->children, node->child_count,
                             false, tag, depth + 1u, off_x, off_y, vw, vh);
        }
    }
    free(heap_active);
}

uint64_t inq_world_visible_anim_hash(const struct inq_world *world, uint32_t vw, uint32_t vh)
{
    struct inq_hash64 h;
    inq_hash64_init(&h);
    if (!world)
        return inq_hash64_finish(&h);

    vw = vw ? vw : INQ_RENDER_DEFAULT_W;
    vh = vh ? vh : INQ_RENDER_DEFAULT_H;
    int64_t off_x = -(int64_t)world->cam_x;
    int64_t off_y = -(int64_t)world->cam_y;

    inq_hash64_u32_le(&h, world->muc_anim_ticks > 0u ? (uint32_t)world->muc_anim_device : 0u);

    const struct inq_lgfx *gfx = &world->level_gfx;
    if (gfx->anim_count > 0u) {
        hash_level_anims(&h, world, UINT32_MAX, gfx->root_name, gfx->widgets,
                         gfx->widget_count, gfx->anims, gfx->anim_count,
                         0u, SIZE_MAX, off_x, off_y, vw, vh);
    }
    hash_level_nodes(&h, world, gfx->children, gfx->child_count, true, 0u, 0u, off_x, off_y, vw, vh);

    for (size_t n = 0; n < world->npc_count; ++n) {
        const struct inq_world_npc *npc = &world->npcs[n];
        if (npc->chr_index < 0 || (size_t)npc->chr_index >= world->chr_count)
            continue;
        int64_t sx = (int64_t)npc->x - world->cam_x;
        int64_t sy = (int64_t)npc->y - world->cam_y;
        if (sx < -200 || sx >= (int64_t)vw + 200 ||
            sy < -160 || sy >= (int64_t)vh + 260)
            continue;
        uint32_t mode = 0u, step = 0u;
        npc_anim_phase(&world->chrs[npc->chr_index].chr, npc, world->tick, &mode, &step);
        inq_hash64_u32_le(&h, (uint32_t)n);
        inq_hash64_u32_le(&h, mode);
        inq_hash64_u32_le(&h, step);
    }

    return inq_hash64_finish(&h);
}

void inq_world_render_eternal_badge(struct inq_scene *scene, struct inq_world *world,
                                    uint32_t vw, uint32_t vh,
                                    const struct inq_eternal_state *eternal)
{
    if (!scene || !world || !eternal)
        return;
    vw = vw ? vw : 800u;
    (void)vh;

    struct inq_heresy_zone hz;
    const bool has_hz = inq_eternal_active_heresy_zone(eternal->seed, eternal->rotation_epoch,
                                                       eternal->tier, &hz);
    const size_t party = inq_world_party_count(world);
    const uint32_t card_w = 288u;
    const uint32_t card_h = 40u;
    const int32_t card_x = vw > card_w + 124u ? (int32_t)(vw - card_w - 124u) : 12;
    const int32_t card_y = party > 0u ? (int32_t)(12u + 16u + (party > 4u ? 4u : party) * 16u + 6u) : 12;

    const struct inq_rgba8 border = eternal->iron_inquisitor
        ? (struct inq_rgba8){ 185u, 85u, 65u, 235u }
        : (struct inq_rgba8){ 145u, 120u, 65u, 235u };
    (void)inq_scene_push_rect(scene, 3u, 28,
                              (struct inq_rect_i32){ card_x - 1, card_y - 1, card_w + 2u, card_h + 2u },
                              border);
    (void)inq_scene_push_rect(scene, 3u, 29,
                              (struct inq_rect_i32){ card_x, card_y, card_w, card_h },
                              (struct inq_rgba8){ 20u, 18u, 24u, 225u });

    struct panel_text text;
    if (!load_modal_text(&text, scene, world))
        return;

    char line1[96];
    snprintf(line1, sizeof line1, "Eternal:%s /P%u%s",
             inq_eternal_tier_name(eternal->tier), (unsigned)eternal->players,
             eternal->iron_inquisitor ? " [IRON]" : "");
    push_modal_line(text, (struct inq_rect_i32){ card_x + 6, card_y + 4, card_w - 12u, 18u },
                    line1, panel_gold);

    char line2[96];
    snprintf(line2, sizeof line2, "HZ:%.12s 0x%" PRIx64,
             has_hz ? hz.level_name : "-", eternal->seed);
    push_modal_line(text, (struct inq_rect_i32){ card_x + 6, card_y + 20, card_w - 12u, 18u },
                    line2, panel_cream);
}

enum world_cursor_kind {
    WORLD_CURSOR_DEFAULT, WORLD_CURSOR_STEAL, WORLD_CURSOR_FIGHT,
    WORLD_CURSOR_DIALOGUE, WORLD_CURSOR_PICK, WORLD_CURSOR_STAIRS,
    WORLD_CURSOR_OPEN, WORLD_CURSOR_COUNT
};

static bool cursor_within_radius(int64_t dx, int64_t dy, int64_t radius)
{
    return dx >= -radius && dx <= radius && dy >= -radius && dy <= radius &&
           dx * dx + dy * dy <= radius * radius;
}

static bool cursor_on_hud(const struct inq_world *world, uint32_t vw, uint32_t vh,
                           int32_t x, int32_t y)
{
    if (world->has_portrait && x >= 1 && x < 77 && y >= 7 && y < 99)
        return true;
    const struct inq_lgfx_node *hud = inq_world_main_hud(world);
    if (!hud)
        return false;
    struct inq_world_hud_offset offsets[INQ_WORLD_MAX_HUD_OFFSETS];
    inq_world_compute_hud_offsets(hud, vw, vh, offsets);
    for (size_t a = 0; a < hud->anim_count; ++a) {
        const struct inq_ani *ani = &hud->anims[a];
        struct inq_world_hud_offset off = a < INQ_WORLD_MAX_HUD_OFFSETS
            ? offsets[a] : (struct inq_world_hud_offset){ 0, 0 };
        int64_t left = (int64_t)ani->box[0] + off.x;
        int64_t top = (int64_t)ani->box[1] + off.y;
        if (ani->enabled && x >= left && x < left + ani->box[2] &&
            y >= top && y < top + ani->box[3])
            return true;
    }
    return false;
}

static enum world_cursor_kind world_cursor_at(const struct inq_world *world,
                                               int64_t wx, int64_t wy)
{
    if (world->steal_mode)
        return WORLD_CURSOR_STEAL;
    if (world->attack_mode)
        return WORLD_CURSOR_FIGHT;
    for (size_t n = 0; n < world->npc_count; ++n) {
        const struct inq_world_npc *npc = &world->npcs[n];
        if (npc->dead || npc->combat_state == INQ_NPC_DEAD)
            continue;
        int64_t dx = wx - npc->x, dy = wy - npc->y;
        if (cursor_within_radius(dx, dy, 36) ||
            (dx >= -22 && dx <= 22 && dy >= -84 && dy <= 8))
            return npc->hostile ? WORLD_CURSOR_FIGHT : WORLD_CURSOR_DIALOGUE;
    }
    for (size_t i = 0; i < world->ground_item_count; ++i) {
        const struct inq_world_item *item = &world->ground_items[i];
        if (!item->collected && item->kind == 0u &&
            cursor_within_radius(wx - item->x, wy - item->y, 24))
            return WORLD_CURSOR_PICK;
    }
    for (size_t i = 0; i < world->object_count; ++i) {
        const struct inq_world_object *obj = &world->objects[i];
        if (!inq_world_object_is_active(world, obj) ||
            !(cursor_within_radius(wx - obj->x, wy - obj->y, 36) ||
              cursor_within_radius(wx - obj->interact_x, wy - obj->interact_y, 36)))
            continue;
        switch (obj->kind) {
        case INQ_OBJ_PORTAL:
        case INQ_OBJ_WORLDMAP: return WORLD_CURSOR_STAIRS;
        case INQ_OBJ_DOOR:
        case INQ_OBJ_CONTAINER: return WORLD_CURSOR_OPEN;
        case INQ_OBJ_SCRIPT:
            if (obj->is_switch)
                return WORLD_CURSOR_OPEN;
            break;
        case INQ_OBJ_DIALOGUE: return WORLD_CURSOR_DIALOGUE;
        default: break;
        }
    }
    return WORLD_CURSOR_DEFAULT;
}

uint32_t inq_world_cursor_anim_phase(const struct inq_world *world,
                                     uint32_t vw, uint32_t vh,
                                     int32_t cursor_x, int32_t cursor_y,
                                     int32_t ui_screen, bool paused)
{
    if (!world || !world->vfs || ui_screen != 0 || paused ||
        cursor_on_hud(world, vw ? vw : 800u, vh ? vh : 600u, cursor_x, cursor_y))
        return 0u;
    enum world_cursor_kind kind = world_cursor_at(world, (int64_t)cursor_x + world_render_cam_x(world),
                                                 (int64_t)cursor_y + world_render_cam_y(world));
    return kind == WORLD_CURSOR_DEFAULT ? 0u :
           (((uint32_t)kind << 24) | (uint32_t)(world->tick / 4u));
}

bool inq_world_resolve_cursor_sprite(struct inq_world *world,
                                      uint32_t vw, uint32_t vh,
                                      int32_t cursor_x, int32_t cursor_y,
                                      int32_t ui_screen, bool paused,
                                      struct inq_surface_view *out_sv,
                                      int32_t *out_x, int32_t *out_y)
{
    if (!world || !out_sv || !out_x || !out_y)
        return false;

    vw = vw ? vw : 800u;
    vh = vh ? vh : 600u;

    enum world_cursor_kind cursor_kind = WORLD_CURSOR_DEFAULT;
    if (ui_screen == 0 && !paused && !cursor_on_hud(world, vw, vh, cursor_x, cursor_y))
        cursor_kind = world_cursor_at(world, (int64_t)cursor_x + world_render_cam_x(world),
                                      (int64_t)cursor_y + world_render_cam_y(world));
    if (cursor_kind != WORLD_CURSOR_DEFAULT && world->vfs) {
        static const char *const paths[WORLD_CURSOR_COUNT] = {
            NULL, "graphics/ui/cursor/kradeni.ani", "graphics/ui/cursor/fight_pri.ani",
            "graphics/ui/cursor/dialog_pri.ani", "graphics/ui/cursor/pick_pri.ani",
            "graphics/ui/cursor/stairs_pri.ani", "graphics/ui/cursor/open_pri.ani"
        };
        struct inq_ani *ani = &world->cursor_anis[cursor_kind];
        if (!world->cursor_ani_loaded[cursor_kind] && !world->cursor_ani_failed[cursor_kind]) {
            uint8_t *raw = NULL;
            size_t raw_len = 0u;
            if (inq_vfs_read_alloc(world->vfs, paths[cursor_kind], &raw, &raw_len) == INQ_VFS_OK &&
                inq_ani_parse(raw, raw_len, ani) == INQ_FMT_OK && ani->frame_count > 0u && ani->frames) {
                world->cursor_ani_loaded[cursor_kind] = true;
            } else {
                inq_ani_free(ani);
                world->cursor_ani_failed[cursor_kind] = true;
            }
            free(raw);
        }
        if (world->cursor_ani_loaded[cursor_kind]) {
            size_t fidx = (size_t)((world->tick / 4u) % ani->frame_count);
            const struct inq_ani_frame *frame = &ani->frames[fidx];
            if (load_ani_frame_sprite(world, frame, out_sv)) {
                *out_x = clamp_i32((int64_t)cursor_x + frame->dx);
                *out_y = clamp_i32((int64_t)cursor_y + frame->dy);
                return true;
            }
        }
    }

    if (!load_sprite(world, "graphics/ui/cursor/default/default_pri.tga", false, out_sv))
        return false;
    *out_x = cursor_x;
    *out_y = cursor_y;
    return true;
}

void inq_world_render_scene(struct inq_scene *scene, struct inq_world *world,
                            uint32_t vw, uint32_t vh, int32_t cursor_x, int32_t cursor_y,
                            int32_t ui_screen, bool paused, int32_t scroll_offset,
                            inq_world_overlay_fn overlay_fn, void *overlay_ctx)
{
    vw = vw ? vw : 800u;
    vh = vh ? vh : 600u;
    inq_scene_init(scene, (struct inq_rgba8){ 0u, 0u, 0u, 255u });
    if (!world)
        return;
    if (world->world_subpan_enabled && world->smooth_camera_enabled && world->smooth_cam_valid) {
        scene->world_subpan_active = true;
        scene->world_subpan_x = fminf((float)(world->smooth_cam_x - floor(world->smooth_cam_x)),
                                      nextafterf(1.0f, 0.0f));
        scene->world_subpan_y = fminf((float)(world->smooth_cam_y - floor(world->smooth_cam_y)),
                                      nextafterf(1.0f, 0.0f));
    }
    inq_img_cache_begin_frame(world->img_cache);

    if (!world->suppress_scene_cursor) {
        struct inq_surface_view cursor;
        int32_t x, y;
        if (inq_world_resolve_cursor_sprite(world, vw, vh, cursor_x, cursor_y, ui_screen, paused,
                                             &cursor, &x, &y)) {
            push_full_sprite(scene, 4u, 0, cursor,
                             (struct inq_rect_i32){ x, y, cursor.w, cursor.h });
        } else {
            (void)inq_scene_push_rect(scene, 4u, 0,
                                      (struct inq_rect_i32){ cursor_x, cursor_y, 10u, 10u },
                                      (struct inq_rgba8){ 240u, 240u, 250u, 255u });
        }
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

    uint32_t world_vw = vw, world_vh = vh;
    if (scene->world_subpan_active) {
        if (vw <= UINT32_MAX - 2u) world_vw = vw + 2u;
        if (vh <= UINT32_MAX - 2u) world_vh = vh + 2u;
    }
    push_world_layer0_and_layer1(scene, world, world_vw, world_vh);
    if (ui_screen == 0 && inq_world_player_is_dead(world)) {
        struct panel_text text = { 0 };
        if (load_modal_text(&text, scene, world)) {
            const char *title = "YOU HAVE FALLEN";
            const char *hint = "F9: QUICKLOAD   ESC: MENU";
            int32_t title_w = bfi_text_width(text.font, title);
            int32_t hint_w = bfi_text_width(text.font, hint);
            int32_t line_h = reader_line_height(text.font);
            uint32_t banner_w = (uint32_t)(title_w > hint_w ? title_w : hint_w) + 52u;
            uint32_t banner_h = (uint32_t)(line_h * 2 + 34);
            if (banner_w > vw) banner_w = vw;
            if (banner_h > vh) banner_h = vh;
            struct inq_rect_i32 banner = {
                clamp_i32(((int64_t)vw - banner_w) / 2),
                clamp_i32(((int64_t)vh - banner_h) / 2), banner_w, banner_h
            };
            (void)inq_scene_push_rect(scene, 3u, 70, banner,
                                      (struct inq_rgba8){ 48u, 10u, 16u, 238u });
            struct inq_rect_i32 inner = { banner.x + 2, banner.y + 2,
                banner.w > 4u ? banner.w - 4u : 0u,
                banner.h > 4u ? banner.h - 4u : 0u };
            (void)inq_scene_push_rect(scene, 3u, 71, inner,
                                      (struct inq_rgba8){ 18u, 12u, 18u, 245u });
            int32_t title_x = clamp_i32((int64_t)banner.x + ((int64_t)banner.w - title_w) / 2);
            int32_t hint_x = clamp_i32((int64_t)banner.x + ((int64_t)banner.w - hint_w) / 2);
            (void)inq_render_draw_bfi_text_clipped(scene, 3u, 72, text.font, text.atlas,
                title_x, banner.y + 8, banner.w, banner.y + banner.h - line_h,
                title, (struct inq_rgba8){ 185u, 48u, 54u, 255u });
            (void)inq_render_draw_bfi_text_clipped(scene, 3u, 73, text.font, text.atlas,
                hint_x, banner.y + 12 + line_h, banner.w, banner.y + banner.h - 4,
                hint, panel_cream);
        }
    }
    if (ui_screen == 0 && world->eternal_heresy_active && world->combat_feedback_enabled)
        (void)inq_scene_push_rect(scene, 1u, INT32_MAX,
                                  (struct inq_rect_i32){ 0, 0, world_vw, world_vh },
                                  (struct inq_rgba8){ 140u, 20u, 25u, 28u });
    if (inq_hud_qol_visible(world)) {
        const struct inq_hud_qol_opts opts = { world->floating_combat_text_enabled,
            world->combat_feedback_enabled, world->loot_labels_toggle, world->corner_minimap_open, world->eternal_heresy_active };
        inq_hud_qol_render(scene, world, vw, vh, ui_screen, cursor_x, cursor_y, &opts, NULL);
    }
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
    if (has_inv_gfx_layout(world)) {
        const struct inq_lgfx_node *left = find_inv_left_node(world);
        const int32_t *page = left->anim_count > 0u ? left->anims[0].box :
            (const int32_t[4]){ 183, 139, 304, 450 };
        if (ui_rect_contains(panel_ui_rect(page, vw, vh), x, y))
            return 2;

        int32_t grid[4];
        inv_bag_anchor(find_inv_right_node(world), grid);
        grid[2] = clamp_i32((int64_t)grid[2] * INV_BAG_COLS);
        grid[3] = clamp_i32((int64_t)grid[3] * INV_BAG_ROWS);
        return ui_rect_contains(panel_ui_rect(grid, vw, vh), x, y) ? 1 : 0;
    }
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
        if (has_inv_gfx_layout(world))
            return right ? INQ_EQUIP_COUNT : inv_bag_item_count(world);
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
        if (has_ssbook_layout(find_ssbook_node(world))) {
            size_t count = world->spellbook_mode != 0u ? inq_world_char_skill_count(world) :
                SSBOOK_VISIBLE_ROWS;
            return count < SSBOOK_VISIBLE_ROWS ? count : SSBOOK_VISIBLE_ROWS;
        }
        metrics->first_row = 1u;
        metrics->count = world->spellbook_mode != 0u ? inq_world_char_skill_count(world) :
            (world->spellbook_tab >= 1u && world->spellbook_tab <= INQ_MAGIC_SCHOOL_COUNT
             ? 10u : INQ_WORLD_CLASS_SPELLS);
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
    if (focus->ui_screen == 1 && has_inv_gfx_layout(world)) {
        if (right) {
            if (row >= INQ_EQUIP_COUNT)
                return empty;
            return inv_equip_slot_rect(find_inv_left_node(world), (enum inq_equip_slot)row, vw, vh);
        }
        if (row >= inv_bag_item_count(world))
            return empty;
        int32_t cell = inq_world_inv_cell_of(world, row);
        return cell >= 0 ? inv_bag_cell_rect(find_inv_right_node(world), (size_t)cell, vw, vh) : empty;
    }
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

    if (focus->ui_screen == 5) {
        const struct inq_lgfx_node *node = find_ssbook_node(world);
        if (has_ssbook_layout(node)) {
            if (right)
                return empty;
            size_t count = world->spellbook_mode != 0u ? inq_world_char_skill_count(world) :
                (world->spellbook_tab >= 1u && world->spellbook_tab <= INQ_MAGIC_SCHOOL_COUNT ? 10u : 0u);
            size_t visible = count < SSBOOK_VISIBLE_ROWS ? count : SSBOOK_VISIBLE_ROWS;
            size_t start = panel_clamped_scroll(panel_scroll_row(scroll), count, visible);
            if (row < start || row >= count || row - start >= visible)
                return empty;
            return ssbook_row_rect(node, row - start, vw, vh);
        }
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
    case 5:
        if (world->spellbook_mode != 0u)
            return "[A] Select skill  [B] Close";
        if (world->spellbook_tab == 0u && has_ssbook_layout(find_ssbook_node(world)))
            return "[Left/Right] School  [B] Close";
        return (world->spellbook_tab >= 1u && world->spellbook_tab <= INQ_MAGIC_SCHOOL_COUNT)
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
    bool show_touch = focus->touch_active && focus->ui_screen == 0 && !focus->side_borders_active;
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

    struct inq_rect_i32 focus_rect = { 0 };
    if (focus->controller_active) {
        focus_rect = input_focus_rect(world, vw, vh, focus);
        push_input_outline(scene, focus_rect, 57);
        if (has_text && focus->ui_screen == 1 && has_inv_gfx_layout(world) && focus_rect.w > 0u) {
            char tip[128];
            if (format_inv_tooltip_text(world, focus->focus_col == 0 ? focus->focus_row : -1,
                                        focus->focus_col == 1 ? focus->focus_row : -1,
                                        tip, sizeof tip))
                push_inv_tooltip(scene, &text, tip, focus_rect.x, focus_rect.y, vw, vh, 58);
        }
    }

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
