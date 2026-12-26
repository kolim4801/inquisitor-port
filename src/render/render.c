/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "render.h"
#include "render/band_pool.h"
#include "render/display_layout.h"
#include "render/gl_present.h"
#include "render/xbr_cpu.h"

#include <stdio.h>
#include "vfs/vfs.h"

#if defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#elif defined(__x86_64__) && defined(__SSE2__)
#include <emmintrin.h>
#endif

#include <SDL.h>
#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

const char *inq_render_name(void)
{
    return "render";
}

unsigned int inq_render_api_version(void)
{
    return 1u;
}

bool inq_render_calc_aspect_fit(uint32_t logical_w, uint32_t logical_h,
                                uint32_t display_w, uint32_t display_h,
                                struct inq_rect_i32 *out)
{
    if (!out || logical_w == 0u || logical_h == 0u ||
        display_w == 0u || display_h == 0u ||
        logical_w > 65536u || logical_h > 65536u ||
        display_w > 65536u || display_h > 65536u) {
        return false;
    }
    uint32_t dst_w = 0u, dst_h = 0u;
    if ((uint64_t)display_w * (uint64_t)logical_h <= (uint64_t)display_h * (uint64_t)logical_w) {
        dst_w = display_w;
        dst_h = (uint32_t)(((uint64_t)display_w * (uint64_t)logical_h) / (uint64_t)logical_w);
    } else {
        dst_h = display_h;
        dst_w = (uint32_t)(((uint64_t)display_h * (uint64_t)logical_w) / (uint64_t)logical_h);
    }
    if (dst_w == 0u) dst_w = 1u;
    if (dst_h == 0u) dst_h = 1u;
    out->x = (int32_t)((display_w - dst_w) / 2u);
    out->y = (int32_t)((display_h - dst_h) / 2u);
    out->w = dst_w;
    out->h = dst_h;
    return true;
}

void inq_scene_init(struct inq_scene *s, struct inq_rgba8 clear_color)
{
    if (!s) return;
    memset(s, 0, sizeof *s);
    s->clear_color = clear_color;
}

void inq_scene_clear(struct inq_scene *s, struct inq_rgba8 clear_color)
{
    if (!s) return;
    s->clear_color = clear_color;
    s->count = 0u;
    s->world_subpan_active = false;
    s->world_subpan_x = 0.0f;
    s->world_subpan_y = 0.0f;
    s->overflow_count = 0u;
    s->use_lightmap = false;
    s->lightmap_warm_tint = false;
    s->gfx_biome = INQ_BIOME_NONE;
    s->gfx_time = 0.0f;
    s->lightmap_ambient = 0u;
    s->has_player_light = false;
    s->player_light_x = 0;
    s->player_light_y = 0;
    s->player_light_sub_x = 0.0f;
    s->player_light_sub_y = 0.0f;
    s->player_light_radius = 0;
    s->player_light_peak = 0u;
}

void inq_scene_set_last_blend(struct inq_scene *s, enum inq_blend_mode blend)
{
    if (s && s->count > 0u) s->cmds[s->count - 1u].blend = blend;
}

void inq_scene_set_lightmap(struct inq_scene *s, uint8_t ambient,
                            bool has_player_light, int32_t px, int32_t py,
                            int32_t radius, uint8_t peak)
{
    if (!s) return;
    s->use_lightmap = true;
    s->lightmap_ambient = ambient;
    s->has_player_light = has_player_light;
    s->player_light_x = px;
    s->player_light_y = py;
    s->player_light_radius = radius;
    s->player_light_peak = peak;
}

void inq_scene_apply_subpixel_range(struct inq_scene *s, uint32_t first, float dx, float dy)
{
    if (!s || (dx == 0.0f && dy == 0.0f)) return;
    for (uint32_t i = first; i < s->count; ++i) {
        s->cmds[i].sub_x += dx;
        s->cmds[i].sub_y += dy;
    }
}

void inq_scene_set_lightmap_subpixel(struct inq_scene *s, float dx, float dy)
{
    if (!s) return;
    s->player_light_sub_x = dx;
    s->player_light_sub_y = dy;
}

bool inq_scene_push_rect(struct inq_scene *s, uint8_t layer, int32_t y_sort_key,
                         struct inq_rect_i32 dst, struct inq_rgba8 color)
{
    if (!s || dst.w == 0u || dst.h == 0u) return false;
    if (s->count >= INQ_SCENE_MAX_CMDS) {
        s->overflow_count++;
        return false;
    }
    struct inq_draw_cmd *cmd = &s->cmds[s->count];
    memset(cmd, 0, sizeof *cmd);
    cmd->kind = INQ_DRAW_RECT;
    cmd->layer = layer;
    cmd->y_sort_key = y_sort_key;
    cmd->submit_order = s->count;
    cmd->dst = dst;
    cmd->color = color;
    s->count++;
    return true;
}

static bool resolve_sprite_src(const struct inq_surface_view *sp,
                               const struct inq_rect_i32 *src,
                               struct inq_rect_i32 *out)
{
    if (!sp || !sp->rgba || sp->w == 0u || sp->h == 0u ||
        sp->w > INQ_RENDER_MAX_DIM || sp->h > INQ_RENDER_MAX_DIM ||
        sp->stride_bytes < sp->w * 4u) {
        return false;
    }
    if (src->w == 0u && src->h == 0u && src->x == 0 && src->y == 0) {
        out->x = 0;
        out->y = 0;
        out->w = sp->w;
        out->h = sp->h;
        return true;
    }
    if (src->x < 0 || src->y < 0 || src->w == 0u || src->h == 0u ||
        (uint64_t)src->x + (uint64_t)src->w > (uint64_t)sp->w ||
        (uint64_t)src->y + (uint64_t)src->h > (uint64_t)sp->h) {
        return false;
    }
    *out = *src;
    return true;
}

bool inq_scene_push_sprite(struct inq_scene *s, uint8_t layer, int32_t y_sort_key,
                           struct inq_surface_view sprite, struct inq_rect_i32 src,
                           struct inq_rect_i32 dst, struct inq_rgba8 tint, bool flip_x)
{
    struct inq_rect_i32 resolved;
    if (!s || dst.w == 0u || dst.h == 0u || !resolve_sprite_src(&sprite, &src, &resolved))
        return false;
    if (s->count >= INQ_SCENE_MAX_CMDS) {
        s->overflow_count++;
        return false;
    }
    struct inq_draw_cmd *cmd = &s->cmds[s->count];
    memset(cmd, 0, sizeof *cmd);
    cmd->kind = INQ_DRAW_SPRITE;
    cmd->layer = layer;
    cmd->flip_x = flip_x;
    cmd->y_sort_key = y_sort_key;
    cmd->submit_order = s->count;
    cmd->dst = dst;
    cmd->src = resolved;
    cmd->color = tint;
    cmd->sprite = sprite;
    s->count++;
    return true;
}

static bool quad_sprite_valid(struct inq_surface_view sprite)
{
    return sprite.rgba && sprite.w > 0u && sprite.h > 0u &&
           sprite.w <= INQ_RENDER_MAX_DIM && sprite.h <= INQ_RENDER_MAX_DIM &&
           sprite.stride_bytes >= sprite.w * 4u;
}

static void quad_bounds(const int32_t xy[8], int64_t *min_x, int64_t *max_x,
                        int64_t *min_y, int64_t *max_y)
{
    *min_x = *max_x = xy[0];
    *min_y = *max_y = xy[1];
    for (unsigned i = 2u; i < 8u; i += 2u) {
        if (xy[i] < *min_x) *min_x = xy[i];
        if (xy[i] > *max_x) *max_x = xy[i];
        if (xy[i + 1u] < *min_y) *min_y = xy[i + 1u];
        if (xy[i + 1u] > *max_y) *max_y = xy[i + 1u];
    }
}

struct quad_edge_value {
    uint64_t mag_hi;
    uint64_t mag_lo;
    bool negative;
};

static uint64_t quad_abs(int64_t n)
{
    return (uint64_t)(n < 0 ? -n : n);
}

/* Each product fits in uint64_t. Track the carry when adding signed terms. */
static struct quad_edge_value quad_edge(const int32_t *a, const int32_t *b,
                                        int64_t x, int64_t y)
{
    int64_t dx = (int64_t)b[0] - a[0];
    int64_t dy = (int64_t)b[1] - a[1];
    int64_t rx = x - a[0];
    int64_t ry = y - a[1];
    uint64_t left = quad_abs(dx) * quad_abs(ry);
    uint64_t right = quad_abs(dy) * quad_abs(rx);
    bool left_negative = (dx < 0) != (ry < 0);
    bool right_negative = (dy < 0) == (rx < 0);
    if (left_negative == right_negative) {
        uint64_t lo = left + right;
        uint64_t hi = (lo < left) ? 1u : 0u;
        return (struct quad_edge_value){hi, lo, left_negative};
    }
    if (left >= right)
        return (struct quad_edge_value){0u, left - right, left_negative};
    return (struct quad_edge_value){0u, right - left, right_negative};
}

static bool quad_weights(const int32_t xy[8], const unsigned corners[3],
                         struct quad_edge_value area, int64_t x, int64_t y,
                         uint64_t weight[3], uint64_t *out_denom)
{
    if ((area.mag_hi | area.mag_lo) == 0u) return false;
    uint64_t w_hi[3];
    for (unsigned i = 0u; i < 3u; ++i) {
        const int32_t *a = &xy[2u * corners[(i + 1u) % 3u]];
        const int32_t *b = &xy[2u * corners[(i + 2u) % 3u]];
        struct quad_edge_value edge = quad_edge(a, b, x, y);
        if ((edge.mag_hi | edge.mag_lo) != 0u && edge.negative != area.negative)
            return false;
        w_hi[i] = edge.mag_hi;
        weight[i] = edge.mag_lo;
    }
    while ((area.mag_hi | w_hi[0] | w_hi[1] | w_hi[2]) != 0u) {
        area.mag_lo = (area.mag_hi << 63) | (area.mag_lo >> 1);
        area.mag_hi >>= 1;
        for (unsigned i = 0u; i < 3u; ++i) {
            weight[i] = (w_hi[i] << 63) | (weight[i] >> 1);
            w_hi[i] >>= 1;
        }
    }
    *out_denom = area.mag_lo;
    return *out_denom != 0u;
}

static void quad_add_fraction(uint64_t *residue, uint32_t *whole,
                              uint64_t term, uint64_t area)
{
    if (*residue >= area - term) {
        *residue -= area - term;
        ++*whole;
    } else {
        *residue += term;
    }
}

static uint32_t quad_interpolate(const uint64_t weight[3], uint64_t area,
                                uint32_t a, uint32_t b, uint32_t c)
{
    uint32_t max = a > b ? a : b;
    if (c > max) max = c;
    if (area <= UINT64_MAX / ((uint64_t)max + 1u))
        return (uint32_t)((weight[0] * a + weight[1] * b + weight[2] * c +
                           area / 2u) / area);

    /* Evaluate the weighted sum a bit at a time for very large triangles. */
    uint32_t whole = 0u;
    uint64_t residue = 0u;
    uint32_t bit = 1u;
    while (bit <= max / 2u) bit <<= 1;
    for (; bit != 0u; bit >>= 1) {
        whole *= 2u;
        quad_add_fraction(&residue, &whole, residue, area);
        if (a & bit) quad_add_fraction(&residue, &whole, weight[0], area);
        if (b & bit) quad_add_fraction(&residue, &whole, weight[1], area);
        if (c & bit) quad_add_fraction(&residue, &whole, weight[2], area);
    }
    quad_add_fraction(&residue, &whole, area / 2u, area);
    return whole;
}

bool inq_scene_push_quad(struct inq_scene *s, uint8_t layer, int32_t y_sort_key,
                         struct inq_surface_view sprite, const int32_t quad_xy[8],
                         const struct inq_rgba8 corner_colors[4])
{
    if (!s || !quad_xy || !quad_sprite_valid(sprite)) return false;
    if (s->count >= INQ_SCENE_MAX_CMDS) {
        s->overflow_count++;
        return false;
    }

    int64_t min_x, max_x, min_y, max_y;
    quad_bounds(quad_xy, &min_x, &max_x, &min_y, &max_y);
    int64_t w = max_x - min_x + 1;
    int64_t h = max_y - min_y + 1;
    struct inq_draw_cmd *cmd = &s->cmds[s->count];
    memset(cmd, 0, sizeof(*cmd));
    cmd->kind = INQ_DRAW_QUAD;
    cmd->layer = layer;
    cmd->y_sort_key = y_sort_key;
    cmd->submit_order = s->count;
    cmd->sprite = sprite;
    /* The minima are int32_t coordinates, and both extents are at least one. */
    cmd->dst.x = (int32_t)min_x;
    cmd->dst.y = (int32_t)min_y;
    cmd->dst.w = w > (int64_t)UINT32_MAX ? UINT32_MAX : (uint32_t)w;
    cmd->dst.h = h > (int64_t)UINT32_MAX ? UINT32_MAX : (uint32_t)h;
    for (unsigned i = 0u; i < 8u; ++i) cmd->quad[i] = quad_xy[i];
    for (unsigned i = 0u; i < 4u; ++i) {
        cmd->corner_color[i] = corner_colors ? corner_colors[i] :
                               (struct inq_rgba8){.r = 255u, .g = 255u, .b = 255u, .a = 255u};
    }
    s->count++;
    return true;
}

static bool cmd_index_leq(const struct inq_scene *s, uint16_t ia, uint16_t ib)
{
    const struct inq_draw_cmd *a = &s->cmds[ia];
    const struct inq_draw_cmd *b = &s->cmds[ib];
    if (a->layer != b->layer) return a->layer < b->layer;
    if (a->y_sort_key != b->y_sort_key) return a->y_sort_key < b->y_sort_key;
    if (a->submit_order != b->submit_order) return a->submit_order < b->submit_order;
    return ia <= ib;
}

static void build_sorted_order(const struct inq_scene *s, uint16_t *order)
{
    uint16_t tmp[INQ_SCENE_MAX_CMDS];
    uint32_t count[4] = {0u, 0u, 0u, 0u}, offset[5] = {0u}, next[4];
    bool sorted[4] = {true, true, true, true};
    for (uint32_t i = 0u; i < s->count; ++i) {
        uint32_t b = s->cmds[i].layer < 3u ? s->cmds[i].layer : 3u;
        ++count[b];
    }
    for (uint32_t b = 0u; b < 4u; ++b) {
        offset[b + 1u] = offset[b] + count[b];
        next[b] = offset[b];
    }
    for (uint32_t i = 0u; i < s->count; ++i) {
        uint32_t b = s->cmds[i].layer < 3u ? s->cmds[i].layer : 3u;
        if (next[b] > offset[b] &&
            !cmd_index_leq(s, order[next[b] - 1u], (uint16_t)i))
            sorted[b] = false;
        order[next[b]++] = (uint16_t)i;
    }
    for (uint32_t b = 0u; b < 4u; ++b) {
        if (sorted[b]) continue;
        uint32_t end = offset[b + 1u];
        for (uint32_t width = 1u; width < count[b]; width *= 2u) {
            for (uint32_t i = offset[b]; i < end; i += 2u * width) {
                uint32_t mid = (i + width < end) ? (i + width) : end;
                uint32_t stop = (i + 2u * width < end) ? (i + 2u * width) : end;
                uint32_t l = i, r = mid, k = i;
                while (l < mid && r < stop) {
                    tmp[k++] = cmd_index_leq(s, order[l], order[r]) ? order[l++] : order[r++];
                }
                while (l < mid) tmp[k++] = order[l++];
                while (r < stop) tmp[k++] = order[r++];
            }
            memcpy(order + offset[b], tmp + offset[b], (size_t)count[b] * sizeof order[0]);
        }
    }
}

void inq_scene_sort(struct inq_scene *s)
{
    if (!s || s->count <= 1u || s->count > INQ_SCENE_MAX_CMDS) return;
    uint16_t order[INQ_SCENE_MAX_CMDS];
    uint8_t seen[INQ_SCENE_MAX_CMDS];
    build_sorted_order(s, order);
    memset(seen, 0, s->count);
    for (uint32_t i = 0u; i < s->count; ++i) {
        if (seen[i] || order[i] == (uint16_t)i) {
            seen[i] = 1u;
            continue;
        }
        struct inq_draw_cmd save = s->cmds[i];
        uint32_t cur = i;
        for (;;) {
            seen[cur] = 1u;
            uint32_t nxt = order[cur];
            if (nxt == i || seen[nxt]) {
                s->cmds[cur] = save;
                break;
            }
            s->cmds[cur] = s->cmds[nxt];
            cur = nxt;
        }
    }
}

bool inq_sw_fb_create(struct inq_sw_fb *fb, uint32_t w, uint32_t h)
{
    if (!fb) return false;
    memset(fb, 0, sizeof *fb);
    if (w == 0u || h == 0u || w > INQ_RENDER_MAX_DIM || h > INQ_RENDER_MAX_DIM)
        return false;
    size_t px = 0u, bytes = 0u;
    if (!inq_mul_size((size_t)w, (size_t)h, &px) || !inq_mul_size(px, 4u, &bytes))
        return false;
    uint8_t *buf = calloc(1u, bytes);
    if (!buf) return false;
    fb->w = w;
    fb->h = h;
    fb->rgba = buf;
    fb->size_bytes = bytes;
    return true;
}

void inq_sw_fb_destroy(struct inq_sw_fb *fb)
{
    if (!fb) return;
    free(fb->rgba);
    memset(fb, 0, sizeof *fb);
}

static inline uint32_t div255_round(uint32_t t)
{
    uint32_t u = t + 128u;
    return (u + (u >> 8)) >> 8;
}

static inline void blend_pixel(uint8_t *dst, uint8_t sr, uint8_t sg, uint8_t sb, uint8_t sa)
{
    if (sa == 0u) return;
    if (sa == 255u) {
        dst[0] = sr;
        dst[1] = sg;
        dst[2] = sb;
        dst[3] = 255u;
        return;
    }
    uint32_t inv = 255u - (uint32_t)sa;
    dst[0] = (uint8_t)(div255_round((uint32_t)sr * sa + (uint32_t)dst[0] * inv));
    dst[1] = (uint8_t)(div255_round((uint32_t)sg * sa + (uint32_t)dst[1] * inv));
    dst[2] = (uint8_t)(div255_round((uint32_t)sb * sa + (uint32_t)dst[2] * inv));
    dst[3] = (uint8_t)((uint32_t)sa + div255_round((uint32_t)dst[3] * inv));
}

static void blend_pixel_mode(uint8_t *dst, uint8_t sr, uint8_t sg, uint8_t sb,
                             uint8_t sa, enum inq_blend_mode mode)
{
    const uint8_t src[4] = {sr, sg, sb, sa};
    switch (mode) {
    case INQ_BLEND_SHADOW_MUL:
        for (unsigned c = 0u; c < 3u; ++c) {
            uint32_t eff = div255_round((uint32_t)src[c] * sa);
            dst[c] = (uint8_t)(div255_round((uint32_t)dst[c] * (255u - eff)));
        }
        break;
    case INQ_BLEND_PREMUL:
        /* 0x62 assets are authored premultiplied-alpha (including a == 0 additive glow texels); modulate_and_blend scales by tint_a when < 255. */
        for (unsigned c = 0u; c < 4u; ++c) {
            uint32_t value = src[c] + div255_round((uint32_t)dst[c] * (255u - sa));
            dst[c] = (uint8_t)(value > 255u ? 255u : value);
        }
        break;
    case INQ_BLEND_ADDITIVE:
        for (unsigned c = 0u; c < 3u; ++c) {
            uint32_t value = dst[c] + div255_round((uint32_t)src[c] * sa);
            dst[c] = (uint8_t)(value > 255u ? 255u : value);
        }
        break;
    case INQ_BLEND_ADD_ONE:
        for (unsigned c = 0u; c < 3u; ++c) {
            uint32_t value = (uint32_t)dst[c] + src[c];
            dst[c] = (uint8_t)(value > 255u ? 255u : value);
        }
        break;
    case INQ_BLEND_LIGHT_MUL:
        for (unsigned c = 0u; c < 3u; ++c) {
            uint32_t value = (uint32_t)dst[c] + div255_round((uint32_t)src[c] * dst[c]);
            dst[c] = (uint8_t)(value > 255u ? 255u : value);
        }
        break;
    case INQ_BLEND_ADD_SRCCOLOR:
        for (unsigned c = 0u; c < 3u; ++c) {
            uint32_t value = (uint32_t)dst[c] + div255_round((uint32_t)src[c] * src[c]);
            dst[c] = (uint8_t)(value > 255u ? 255u : value);
        }
        break;
    case INQ_BLEND_MODULATE:
        for (unsigned c = 0u; c < 3u; ++c)
            dst[c] = (uint8_t)(div255_round((uint32_t)src[c] * dst[c]));
        break;
    case INQ_BLEND_SCREEN:
        for (unsigned c = 0u; c < 3u; ++c) {
            uint32_t inv = 255u - src[c];
            uint32_t value = (uint32_t)src[c] + div255_round((uint32_t)dst[c] * inv);
            dst[c] = (uint8_t)(value > 255u ? 255u : value);
        }
        break;
    case INQ_BLEND_LIGHTMAP_ADD:
        break;
    case INQ_BLEND_COLORKEY:
    default:
        blend_pixel(dst, sr, sg, sb, sa);
        break;
    }
}

static void modulate_and_blend(uint8_t *dst, const uint8_t sp[4],
                               uint32_t r, uint32_t g, uint32_t b, uint32_t a,
                               enum inq_blend_mode mode)
{
    if (mode == INQ_BLEND_COLORKEY && sp[0] >= 248u && sp[1] <= 8u && sp[2] >= 248u)
        return;
    if (mode == INQ_BLEND_PREMUL && a < 255u) {
        r = div255_round(r * a);
        g = div255_round(g * a);
        b = div255_round(b * a);
    }
    uint8_t tr = (uint8_t)(div255_round((uint32_t)sp[0] * r));
    uint8_t tg = (uint8_t)(div255_round((uint32_t)sp[1] * g));
    uint8_t tb = (uint8_t)(div255_round((uint32_t)sp[2] * b));
    uint8_t ta = (uint8_t)(div255_round((uint32_t)sp[3] * a));
    blend_pixel_mode(dst, tr, tg, tb, ta, mode);
}

static inline void blend_white_texel(uint8_t *drow, const uint8_t *sp, enum inq_blend_mode blend)
{
    switch (blend) {
    case INQ_BLEND_COLORKEY:
        if (sp[0] >= 248u && sp[1] <= 8u && sp[2] >= 248u)
            break;
        /* fallthrough */
    case INQ_BLEND_ALPHA:
        if (sp[3] == 255u) {
            memcpy(drow, sp, 4u);
        } else if (sp[3] != 0u) {
            blend_pixel(drow, sp[0], sp[1], sp[2], sp[3]);
        }
        break;
    case INQ_BLEND_PREMUL:
        if (sp[3] == 255u) {
            memcpy(drow, sp, 4u);
        } else if ((sp[0] | sp[1] | sp[2] | sp[3]) != 0u) {
            blend_pixel_mode(drow, sp[0], sp[1], sp[2], sp[3], INQ_BLEND_PREMUL);
        }
        break;
    case INQ_BLEND_SHADOW_MUL:
    case INQ_BLEND_ADDITIVE:
        if (sp[3] != 0u) {
            blend_pixel_mode(drow, sp[0], sp[1], sp[2], sp[3], blend);
        }
        break;
    case INQ_BLEND_ADD_ONE:
    case INQ_BLEND_LIGHT_MUL:
    case INQ_BLEND_ADD_SRCCOLOR:
    case INQ_BLEND_SCREEN:
        if ((sp[0] | sp[1] | sp[2]) != 0u) {
            blend_pixel_mode(drow, sp[0], sp[1], sp[2], sp[3], blend);
        }
        break;
    case INQ_BLEND_LIGHTMAP_ADD:
        break;
    case INQ_BLEND_MODULATE:
    default:
        blend_pixel_mode(drow, sp[0], sp[1], sp[2], sp[3], blend);
        break;
    }
}

#if defined(__aarch64__) && defined(__ARM_NEON)
static inline uint8x8_t neon_div255(uint16x8_t t)
{
    uint16x8_t u = vaddq_u16(t, vdupq_n_u16(128u));
    return vshrn_n_u16(vaddq_u16(u, vshrq_n_u16(u, 8)), 8);
}

static inline void neon_alpha_pixels(uint8_t *drow, uint8x8x4_t s, uint8x8_t sa)
{
    uint8x8x4_t d = vld4_u8(drow);
    uint8x8_t inv = vsub_u8(vdup_n_u8(255u), sa);
    for (unsigned c = 0u; c < 3u; ++c)
        d.val[c] = neon_div255(vmlal_u8(vmull_u8(s.val[c], sa), d.val[c], inv));
    d.val[3] = vadd_u8(sa, neon_div255(vmull_u8(d.val[3], inv)));
    vst4_u8(drow, d);
}

static void blit_row_alpha_neon(uint8_t *drow, const uint8_t *srow, size_t px_count)
{
    for (; px_count >= 8u; px_count -= 8u, drow += 32u, srow += 32u) {
        uint8x8x4_t s = vld4_u8(srow);
        uint8x8_t sa = s.val[3];
        if (vmaxv_u8(sa) == 0u) continue;
        if (vminv_u8(sa) == 255u) memcpy(drow, srow, 32u);
        else neon_alpha_pixels(drow, s, sa);
    }
    for (; px_count > 0u; --px_count, drow += 4u, srow += 4u)
        blend_pixel(drow, srow[0], srow[1], srow[2], srow[3]);
}

static void blit_row_colorkey_neon(uint8_t *drow, const uint8_t *srow, size_t px_count)
{
    for (; px_count >= 8u; px_count -= 8u, drow += 32u, srow += 32u) {
        uint8x8x4_t s = vld4_u8(srow);
        uint8x8_t ck = vand_u8(vand_u8(vcge_u8(s.val[0], vdup_n_u8(248u)),
                                        vcle_u8(s.val[1], vdup_n_u8(8u))),
                                vcge_u8(s.val[2], vdup_n_u8(248u)));
        uint8x8_t sa = vbic_u8(s.val[3], ck);
        if (vmaxv_u8(sa) == 0u) continue;
        if (vminv_u8(sa) == 255u) memcpy(drow, srow, 32u);
        else neon_alpha_pixels(drow, s, sa);
    }
    for (; px_count > 0u; --px_count, drow += 4u, srow += 4u)
        blend_white_texel(drow, srow, INQ_BLEND_COLORKEY);
}

static void blit_row_shadow_mul_neon(uint8_t *drow, const uint8_t *srow, size_t px_count)
{
    for (; px_count >= 8u; px_count -= 8u, drow += 32u, srow += 32u) {
        uint8x8x4_t s = vld4_u8(srow);
        uint8x8_t sa = s.val[3];
        if (vmaxv_u8(sa) == 0u) continue;
        uint8x8x4_t d = vld4_u8(drow);
        for (unsigned c = 0u; c < 3u; ++c) {
            uint8x8_t eff = neon_div255(vmull_u8(s.val[c], sa));
            d.val[c] = neon_div255(vmull_u8(d.val[c], vsub_u8(vdup_n_u8(255u), eff)));
        }
        vst4_u8(drow, d);
    }
    for (; px_count > 0u; --px_count, drow += 4u, srow += 4u)
        blend_white_texel(drow, srow, INQ_BLEND_SHADOW_MUL);
}

static void blit_row_premul_neon(uint8_t *drow, const uint8_t *srow, size_t px_count)
{
    for (; px_count >= 8u; px_count -= 8u, drow += 32u, srow += 32u) {
        uint8x8x4_t s = vld4_u8(srow);
        if (vmaxv_u8(vorr_u8(vorr_u8(s.val[0], s.val[1]),
                              vorr_u8(s.val[2], s.val[3]))) == 0u) continue;
        if (vminv_u8(s.val[3]) == 255u) {
            memcpy(drow, srow, 32u);
        } else {
            uint8x8x4_t d = vld4_u8(drow);
            uint8x8_t inv = vsub_u8(vdup_n_u8(255u), s.val[3]);
            for (unsigned c = 0u; c < 4u; ++c)
                d.val[c] = vqadd_u8(s.val[c], neon_div255(vmull_u8(d.val[c], inv)));
            vst4_u8(drow, d);
        }
    }
    for (; px_count > 0u; --px_count, drow += 4u, srow += 4u)
        blend_white_texel(drow, srow, INQ_BLEND_PREMUL);
}
#elif defined(__x86_64__) && defined(__SSE2__)
static inline __m128i sse2_div255_epu16(__m128i t)
{
    __m128i u = _mm_add_epi16(t, _mm_set1_epi16(128));
    return _mm_srli_epi16(_mm_add_epi16(u, _mm_srli_epi16(u, 8)), 8);
}

static inline __m128i sse2_splat_alpha_epu16(__m128i rgba)
{
    rgba = _mm_shufflelo_epi16(rgba, _MM_SHUFFLE(3, 3, 3, 3));
    return _mm_shufflehi_epi16(rgba, _MM_SHUFFLE(3, 3, 3, 3));
}

static inline __m128i sse2_scale_rgba(__m128i rgba, __m128i factor_lo, __m128i factor_hi)
{
    const __m128i zero = _mm_setzero_si128();
    __m128i lo = _mm_mullo_epi16(_mm_unpacklo_epi8(rgba, zero), factor_lo);
    __m128i hi = _mm_mullo_epi16(_mm_unpackhi_epi8(rgba, zero), factor_hi);
    return _mm_packus_epi16(sse2_div255_epu16(lo), sse2_div255_epu16(hi));
}

static inline __m128i sse2_alpha_pair(__m128i s, __m128i d, __m128i a)
{
    __m128i inv = _mm_sub_epi16(_mm_set1_epi16(255), a);
    return sse2_div255_epu16(_mm_add_epi16(_mm_mullo_epi16(s, a), _mm_mullo_epi16(d, inv)));
}

static inline void blit_row_alpha_or_colorkey_sse2(uint8_t *drow, const uint8_t *srow,
                                                   size_t px_count, bool colorkey)
{
    const __m128i zero = _mm_setzero_si128();
    const __m128i alpha_mask = _mm_slli_epi32(_mm_set1_epi32(255), 24);
    for (; px_count >= 4u; px_count -= 4u, drow += 16u, srow += 16u) {
        __m128i s = _mm_loadu_si128((const __m128i *)srow);
        __m128i a = _mm_and_si128(s, alpha_mask);
        if (colorkey) {
            const __m128i rb_mask = _mm_set1_epi32(0x00f800f8);
            __m128i rb = _mm_cmpeq_epi32(_mm_and_si128(s, rb_mask), rb_mask);
            __m128i g = _mm_and_si128(s, _mm_set1_epi32(0x0000ff00));
            __m128i key = _mm_and_si128(rb, _mm_cmpgt_epi32(_mm_set1_epi32(9 << 8), g));
            a = _mm_andnot_si128(key, a);
        }
        if (_mm_movemask_epi8(_mm_cmpeq_epi32(a, zero)) == 0xffff) continue;
        if (_mm_movemask_epi8(_mm_cmpeq_epi32(a, alpha_mask)) == 0xffff) {
            _mm_storeu_si128((__m128i *)drow, s);
            continue;
        }
        __m128i d = _mm_loadu_si128((const __m128i *)drow);
        /* An input of 255 in the source alpha lane adds a exactly after rounding. */
        s = _mm_or_si128(s, alpha_mask);
        __m128i lo = sse2_alpha_pair(_mm_unpacklo_epi8(s, zero), _mm_unpacklo_epi8(d, zero),
                                     sse2_splat_alpha_epu16(_mm_unpacklo_epi8(a, zero)));
        __m128i hi = sse2_alpha_pair(_mm_unpackhi_epi8(s, zero), _mm_unpackhi_epi8(d, zero),
                                     sse2_splat_alpha_epu16(_mm_unpackhi_epi8(a, zero)));
        _mm_storeu_si128((__m128i *)drow, _mm_packus_epi16(lo, hi));
    }
    enum inq_blend_mode blend = colorkey ? INQ_BLEND_COLORKEY : INQ_BLEND_ALPHA;
    for (; px_count > 0u; --px_count, drow += 4u, srow += 4u)
        blend_white_texel(drow, srow, blend);
}

static void blit_row_alpha_sse2(uint8_t *drow, const uint8_t *srow, size_t px_count)
{
    blit_row_alpha_or_colorkey_sse2(drow, srow, px_count, false);
}

static void blit_row_colorkey_sse2(uint8_t *drow, const uint8_t *srow, size_t px_count)
{
    blit_row_alpha_or_colorkey_sse2(drow, srow, px_count, true);
}

static void blit_row_shadow_mul_sse2(uint8_t *drow, const uint8_t *srow, size_t px_count)
{
    const __m128i zero = _mm_setzero_si128();
    const __m128i full = _mm_set1_epi16(255);
    const __m128i alpha_mask = _mm_slli_epi32(_mm_set1_epi32(255), 24);
    for (; px_count >= 4u; px_count -= 4u, drow += 16u, srow += 16u) {
        __m128i s = _mm_loadu_si128((const __m128i *)srow);
        __m128i a = _mm_and_si128(s, alpha_mask);
        if (_mm_movemask_epi8(_mm_cmpeq_epi32(a, zero)) == 0xffff) continue;
        __m128i eff = sse2_scale_rgba(s, sse2_splat_alpha_epu16(_mm_unpacklo_epi8(a, zero)),
                                        sse2_splat_alpha_epu16(_mm_unpackhi_epi8(a, zero)));
        eff = _mm_andnot_si128(alpha_mask, eff);
        __m128i d = _mm_loadu_si128((const __m128i *)drow);
        __m128i out = sse2_scale_rgba(d, _mm_sub_epi16(full, _mm_unpacklo_epi8(eff, zero)),
                                        _mm_sub_epi16(full, _mm_unpackhi_epi8(eff, zero)));
        _mm_storeu_si128((__m128i *)drow, out);
    }
    for (; px_count > 0u; --px_count, drow += 4u, srow += 4u)
        blend_white_texel(drow, srow, INQ_BLEND_SHADOW_MUL);
}

static void blit_row_premul_sse2(uint8_t *drow, const uint8_t *srow, size_t px_count)
{
    const __m128i zero = _mm_setzero_si128();
    const __m128i full = _mm_set1_epi16(255);
    const __m128i alpha_mask = _mm_slli_epi32(_mm_set1_epi32(255), 24);
    for (; px_count >= 4u; px_count -= 4u, drow += 16u, srow += 16u) {
        __m128i s = _mm_loadu_si128((const __m128i *)srow);
        /* Zero-alpha texels can still have additive RGB. */
        if (_mm_movemask_epi8(_mm_cmpeq_epi32(s, zero)) == 0xffff) continue;
        __m128i a = _mm_and_si128(s, alpha_mask);
        if (_mm_movemask_epi8(_mm_cmpeq_epi32(a, alpha_mask)) == 0xffff) {
            _mm_storeu_si128((__m128i *)drow, s);
            continue;
        }
        __m128i d = _mm_loadu_si128((const __m128i *)drow);
        __m128i lo = _mm_sub_epi16(full, sse2_splat_alpha_epu16(_mm_unpacklo_epi8(a, zero)));
        __m128i hi = _mm_sub_epi16(full, sse2_splat_alpha_epu16(_mm_unpackhi_epi8(a, zero)));
        _mm_storeu_si128((__m128i *)drow, _mm_adds_epu8(s, sse2_scale_rgba(d, lo, hi)));
    }
    for (; px_count > 0u; --px_count, drow += 4u, srow += 4u)
        blend_white_texel(drow, srow, INQ_BLEND_PREMUL);
}
#endif

static inline void blit_white_row(uint8_t *d, const uint8_t *sp, size_t px_count,
                                  enum inq_blend_mode blend)
{
#if defined(__aarch64__) && defined(__ARM_NEON)
    switch (blend) {
    case INQ_BLEND_ALPHA: blit_row_alpha_neon(d, sp, px_count); break;
    case INQ_BLEND_COLORKEY: blit_row_colorkey_neon(d, sp, px_count); break;
    case INQ_BLEND_SHADOW_MUL: blit_row_shadow_mul_neon(d, sp, px_count); break;
    case INQ_BLEND_PREMUL: blit_row_premul_neon(d, sp, px_count); break;
    default: break;
    }
#elif defined(__x86_64__) && defined(__SSE2__)
    switch (blend) {
    case INQ_BLEND_ALPHA: blit_row_alpha_sse2(d, sp, px_count); break;
    case INQ_BLEND_COLORKEY: blit_row_colorkey_sse2(d, sp, px_count); break;
    case INQ_BLEND_SHADOW_MUL: blit_row_shadow_mul_sse2(d, sp, px_count); break;
    case INQ_BLEND_PREMUL: blit_row_premul_sse2(d, sp, px_count); break;
    default: break;
    }
#else
    switch (blend) {
    case INQ_BLEND_ALPHA:
        for (size_t i = 0u; i < px_count; ++i, sp += 4u, d += 4u)
            blend_pixel(d, sp[0], sp[1], sp[2], sp[3]);
        break;
    case INQ_BLEND_COLORKEY:
        for (size_t i = 0u; i < px_count; ++i, sp += 4u, d += 4u)
            if (!(sp[0] >= 248u && sp[1] <= 8u && sp[2] >= 248u))
                blend_pixel(d, sp[0], sp[1], sp[2], sp[3]);
        break;
    case INQ_BLEND_SHADOW_MUL:
        for (size_t i = 0u; i < px_count; ++i, sp += 4u, d += 4u)
            if (sp[3] != 0u)
                for (unsigned c = 0u; c < 3u; ++c) {
                    uint32_t eff = div255_round((uint32_t)sp[c] * sp[3]);
                    d[c] = (uint8_t)div255_round((uint32_t)d[c] * (255u - eff));
                }
        break;
    case INQ_BLEND_PREMUL:
        for (size_t i = 0u; i < px_count; ++i, sp += 4u, d += 4u)
            for (unsigned c = 0u; c < 4u; ++c) {
                uint32_t v = sp[c] + div255_round((uint32_t)d[c] * (255u - sp[3]));
                d[c] = (uint8_t)(v > 255u ? 255u : v);
            }
        break;
    default: break;
    }
#endif
}

static const unsigned quad_tri_corners[2][3] = {{0u, 1u, 2u}, {1u, 2u, 3u}};

struct quad_chan_step {
    int64_t step_q;
    uint64_t step_r;
    uint64_t cur_q;
    uint64_t cur_r;
};

struct quad_tri_linear {
    bool active;
    uint64_t denom;
    uint64_t half_d;
    int64_t dx[3];
    int64_t dy[3];
    int64_t row_e[3];
    struct quad_chan_step tx;
    struct quad_chan_step ty;
    struct quad_chan_step col[4];
};

static void split_euclid(int64_t step, uint64_t denom, int64_t *out_q, uint64_t *out_r)
{
    int64_t d = (int64_t)denom;
    int64_t q = step / d;
    int64_t r = step % d;
    if (r < 0) {
        r += d;
        --q;
    }
    *out_q = q;
    *out_r = (uint64_t)r;
}

static inline void chan_step_init(struct quad_chan_step *st, int64_t step, uint64_t denom)
{
    split_euclid(step, denom, &st->step_q, &st->step_r);
    st->cur_q = 0u;
    st->cur_r = 0u;
}

static inline uint32_t chan_step_next(struct quad_chan_step *st, uint64_t denom)
{
    int64_t q = (int64_t)st->cur_q + st->step_q;
    uint64_t r = st->cur_r + st->step_r;
    if (r >= denom) {
        r -= denom;
        ++q;
    }
    st->cur_q = (uint64_t)q;
    st->cur_r = r;
    return (uint32_t)q;
}

static void apply_cmd_clip(const struct inq_draw_cmd *cmd,
                           int64_t *cx0, int64_t *cy0,
                           int64_t *cx1, int64_t *cy1)
{
    if (!cmd->has_clip) return;
    int64_t cl0 = (int64_t)cmd->clip.x;
    int64_t ct0 = (int64_t)cmd->clip.y;
    int64_t cl1 = cl0 + (int64_t)cmd->clip.w;
    int64_t ct1 = ct0 + (int64_t)cmd->clip.h;
    if (cl0 > *cx0) *cx0 = cl0;
    if (ct0 > *cy0) *cy0 = ct0;
    if (cl1 < *cx1) *cx1 = cl1;
    if (ct1 < *cy1) *cy1 = ct1;
}

static inline void add_lightmap_texel(uint8_t *cell, uint8_t sp_a, uint32_t tint_a)
{
    uint32_t add = 255u - (uint32_t)sp_a;
    if (add == 0u) return;
    if (tint_a < 255u) add = div255_round(add * tint_a);
    uint32_t v = (uint32_t)*cell + add;
    *cell = (uint8_t)(v > 255u ? 255u : v);
}

static void tri_row_span(const int64_t e[3], const int64_t dy[3],
                         int64_t cx0, int64_t cx1, int64_t *out_s0, int64_t *out_s1)
{
    /* Work in offsets from the framebuffer-clipped left edge. */
    int64_t lo = 0, hi = cx1 - cx0;
    *out_s0 = *out_s1 = cx0;
    for (unsigned i = 0u; i < 3u; ++i) {
        if (dy[i] >= 0) {
            if (e[i] < 0) return;
            if (dy[i] != 0) {
                int64_t last = e[i] / dy[i];
                if (last < hi - 1) hi = last + 1;
            }
        } else if (e[i] < 0) {
            /* Unsigned magnitudes also handle INT64_MIN. */
            uint64_t n = 0u - (uint64_t)e[i];
            uint64_t d = 0u - (uint64_t)dy[i];
            uint64_t first = (n - 1u) / d + 1u;
            if (first >= (uint64_t)hi) return;
            if (first > (uint64_t)lo) lo = (int64_t)first;
        }
        if (lo >= hi) return;
    }
    *out_s0 = cx0 + lo;
    *out_s1 = cx0 + hi;
}

static inline void chan_step_start(struct quad_chan_step *st, uint64_t num, uint64_t denom)
{
    st->cur_q = num / denom;
    st->cur_r = num % denom;
}

static inline uint32_t chan_step_take(struct quad_chan_step *st, uint64_t denom)
{
    uint32_t value = (uint32_t)st->cur_q;
    chan_step_next(st, denom);
    return value;
}

static inline const uint8_t *quad_span_texel(const struct inq_surface_view *sprite,
                                             struct quad_chan_step *tx,
                                             struct quad_chan_step *ty, uint64_t denom)
{
    /* Covered pixels have nonnegative weights summing to denom. */
    uint32_t x = chan_step_take(tx, denom);
    uint32_t y = chan_step_take(ty, denom);
    return sprite->rgba + (size_t)y * sprite->stride_bytes + (size_t)x * 4u;
}

static void raster_quad_tri_span(const struct inq_draw_cmd *cmd,
                                 const struct quad_tri_linear *tl, unsigned tri,
                                 int64_t cx0, int64_t sx0, int64_t sx1,
                                 uint8_t *row, uint8_t *light_row,
                                 bool uniform_color, bool white_uniform)
{
    const uint64_t denom = tl->denom, half_d = tl->half_d;
    const int64_t offset = sx0 - cx0;
    const uint64_t w0 = (uint64_t)(tl->row_e[0] - offset * tl->dy[0]);
    const uint64_t w1 = (uint64_t)(tl->row_e[1] - offset * tl->dy[1]);
    const uint64_t w2 = (uint64_t)(tl->row_e[2] - offset * tl->dy[2]);
    const struct inq_surface_view *sprite = &cmd->sprite;
    struct quad_chan_step tx = tl->tx, ty = tl->ty;
    chan_step_start(&tx, (tri == 0u ? w1 : w0 + w2) * (sprite->w - 1u) + half_d, denom);
    chan_step_start(&ty, (tri == 0u ? w2 : w1 + w2) * (sprite->h - 1u) + half_d, denom);
    uint8_t *dst = row + (size_t)sx0 * 4u;
    const enum inq_blend_mode blend = cmd->blend;
    const struct inq_rgba8 tint = cmd->corner_color[0];
    if (white_uniform && blend != INQ_BLEND_LIGHTMAP_ADD) {
        switch (blend) {
        case INQ_BLEND_COLORKEY:
            for (int64_t px = sx0; px < sx1; ++px, dst += 4u) {
                const uint8_t *sp = quad_span_texel(sprite, &tx, &ty, denom);
                blend_white_texel(dst, sp, INQ_BLEND_COLORKEY);
            }
            break;
        case INQ_BLEND_ALPHA:
            for (int64_t px = sx0; px < sx1; ++px, dst += 4u) {
                const uint8_t *sp = quad_span_texel(sprite, &tx, &ty, denom);
                blend_white_texel(dst, sp, INQ_BLEND_ALPHA);
            }
            break;
        case INQ_BLEND_SHADOW_MUL:
            for (int64_t px = sx0; px < sx1; ++px, dst += 4u) {
                const uint8_t *sp = quad_span_texel(sprite, &tx, &ty, denom);
                blend_white_texel(dst, sp, INQ_BLEND_SHADOW_MUL);
            }
            break;
        default:
            for (int64_t px = sx0; px < sx1; ++px, dst += 4u) {
                const uint8_t *sp = quad_span_texel(sprite, &tx, &ty, denom);
                blend_white_texel(dst, sp, blend);
            }
            break;
        }
    } else if (uniform_color) {
        if (tint.r == 255u && tint.g == 255u && tint.b == 255u &&
            (blend == INQ_BLEND_COLORKEY || blend == INQ_BLEND_ALPHA)) {
            for (int64_t px = sx0; px < sx1; ++px, dst += 4u) {
                const uint8_t *sp = quad_span_texel(sprite, &tx, &ty, denom);
                if (sp[3] == 0u || (blend == INQ_BLEND_COLORKEY &&
                    sp[0] >= 248u && sp[1] <= 8u && sp[2] >= 248u)) continue;
                uint8_t ta = (uint8_t)div255_round((uint32_t)sp[3] * tint.a);
                if (ta) blend_pixel(dst, sp[0], sp[1], sp[2], ta);
            }
        } else {
        switch (blend) {
        case INQ_BLEND_COLORKEY:
            for (int64_t px = sx0; px < sx1; ++px, dst += 4u) {
                const uint8_t *sp = quad_span_texel(sprite, &tx, &ty, denom);
                if (sp[3] != 0u && !(sp[0] >= 248u && sp[1] <= 8u && sp[2] >= 248u))
                    modulate_and_blend(dst, sp, tint.r, tint.g, tint.b, tint.a, INQ_BLEND_COLORKEY);
            }
            break;
        case INQ_BLEND_ALPHA:
            for (int64_t px = sx0; px < sx1; ++px, dst += 4u) {
                const uint8_t *sp = quad_span_texel(sprite, &tx, &ty, denom);
                if (sp[3] != 0u)
                    modulate_and_blend(dst, sp, tint.r, tint.g, tint.b, tint.a, INQ_BLEND_ALPHA);
            }
            break;
        case INQ_BLEND_SHADOW_MUL:
        case INQ_BLEND_ADDITIVE:
            for (int64_t px = sx0; px < sx1; ++px, dst += 4u) {
                const uint8_t *sp = quad_span_texel(sprite, &tx, &ty, denom);
                if (sp[3] != 0u)
                    modulate_and_blend(dst, sp, tint.r, tint.g, tint.b, tint.a, blend);
            }
            break;
        case INQ_BLEND_LIGHTMAP_ADD:
            for (int64_t px = sx0; px < sx1; ++px) {
                const uint8_t *sp = quad_span_texel(sprite, &tx, &ty, denom);
                add_lightmap_texel(&light_row[px], sp[3], tint.a);
            }
            break;
        default:
            for (int64_t px = sx0; px < sx1; ++px, dst += 4u) {
                const uint8_t *sp = quad_span_texel(sprite, &tx, &ty, denom);
                modulate_and_blend(dst, sp, tint.r, tint.g, tint.b, tint.a, blend);
            }
            break;
        }
        }
    } else {
        const unsigned *corners = quad_tri_corners[tri];
        const struct inq_rgba8 ca = cmd->corner_color[corners[0]];
        const struct inq_rgba8 cb = cmd->corner_color[corners[1]];
        const struct inq_rgba8 cc = cmd->corner_color[corners[2]];
        bool white_rgb = ca.r == 255u && ca.g == 255u && ca.b == 255u &&
                         cb.r == 255u && cb.g == 255u && cb.b == 255u &&
                         cc.r == 255u && cc.g == 255u && cc.b == 255u;
        struct quad_chan_step a = tl->col[3];
        chan_step_start(&a, w0 * ca.a + w1 * cb.a + w2 * cc.a + half_d, denom);
        if (blend == INQ_BLEND_LIGHTMAP_ADD) {
            for (int64_t px = sx0; px < sx1; ++px) {
                const uint8_t *sp = quad_span_texel(sprite, &tx, &ty, denom);
                add_lightmap_texel(&light_row[px], sp[3], chan_step_take(&a, denom));
            }
        } else if (white_rgb && (blend == INQ_BLEND_COLORKEY || blend == INQ_BLEND_ALPHA)) {
            for (int64_t px = sx0; px < sx1; ++px, dst += 4u) {
                const uint8_t *sp = quad_span_texel(sprite, &tx, &ty, denom);
                uint32_t alpha = chan_step_take(&a, denom);
                if (sp[3] == 0u || (blend == INQ_BLEND_COLORKEY &&
                    sp[0] >= 248u && sp[1] <= 8u && sp[2] >= 248u)) continue;
                uint8_t ta = (uint8_t)div255_round((uint32_t)sp[3] * alpha);
                if (ta) blend_pixel(dst, sp[0], sp[1], sp[2], ta);
            }
        } else {
            struct quad_chan_step r = tl->col[0], g = tl->col[1], b = tl->col[2];
            chan_step_start(&r, w0 * ca.r + w1 * cb.r + w2 * cc.r + half_d, denom);
            chan_step_start(&g, w0 * ca.g + w1 * cb.g + w2 * cc.g + half_d, denom);
            chan_step_start(&b, w0 * ca.b + w1 * cb.b + w2 * cc.b + half_d, denom);
            for (int64_t px = sx0; px < sx1; ++px, dst += 4u) {
                const uint8_t *sp = quad_span_texel(sprite, &tx, &ty, denom);
                uint32_t red = chan_step_take(&r, denom);
                uint32_t green = chan_step_take(&g, denom);
                uint32_t blue = chan_step_take(&b, denom);
                uint32_t alpha = chan_step_take(&a, denom);
                if (sp[3] != 0u || (blend != INQ_BLEND_ALPHA && blend != INQ_BLEND_COLORKEY &&
                    blend != INQ_BLEND_SHADOW_MUL && blend != INQ_BLEND_ADDITIVE))
                    modulate_and_blend(dst, sp, red, green, blue, alpha, blend);
            }
        }
    }
}

static pthread_mutex_t g_light_lut_mutex = PTHREAD_MUTEX_INITIALIZER;
static uint8_t g_light_lut[65536];
static int32_t g_light_lut_radius = 0;
static uint8_t g_light_lut_peak = 0u;

/* The caller holds g_light_lut_mutex while building and using the table. */
static const uint8_t *scene_light_lut(const struct inq_scene *scene)
{
    int32_t radius = scene->player_light_radius;
    uint8_t peak = scene->player_light_peak;
    if (!scene->has_player_light || radius <= 0 || radius > 255 || peak == 0u)
        return NULL;
    if (radius != g_light_lut_radius || peak != g_light_lut_peak) {
        uint64_t r2 = (uint64_t)radius * (uint64_t)radius;
        uint64_t r4 = r2 * r2;
        uint64_t half = r4 / 2u;
        for (uint64_t d2 = 0u; d2 < r2; ++d2) {
            uint64_t t = r2 - d2;
            g_light_lut[d2] = (uint8_t)((t * t * (uint64_t)peak + half) / r4);
        }
        g_light_lut_radius = radius;
        g_light_lut_peak = peak;
    }
    return g_light_lut;
}

static void init_scene_lightmap_band(uint8_t *lm, const struct inq_sw_fb *fb,
                                     const struct inq_scene *scene, const uint8_t *light_lut,
                                     int32_t by0, int32_t by1)
{
    memset(lm + (size_t)by0 * fb->w, scene->lightmap_ambient,
           (size_t)(by1 - by0) * fb->w);
    if (scene->has_player_light && scene->player_light_radius > 0 && scene->player_light_peak > 0u) {
        int64_t r = scene->player_light_radius > 2048 ? 2048 : scene->player_light_radius;
        uint64_t r2 = (uint64_t)r * (uint64_t)r;
        uint64_t r4 = r2 * r2;
        uint64_t half = r4 / 2u;
        int64_t px = scene->player_light_x;
        int64_t py = scene->player_light_y;
        int64_t x0 = px - r + 1; if (x0 < 0) x0 = 0;
        int64_t y0 = py - r + 1; if (y0 < by0) y0 = by0;
        int64_t x1 = px + r; if (x1 > (int64_t)fb->w) x1 = (int64_t)fb->w;
        int64_t y1 = py + r; if (y1 > by1) y1 = by1;
        for (int64_t y = y0; y < y1; ++y) {
            int64_t dy = y - py;
            uint64_t dy2 = (uint64_t)(dy * dy);
            size_t row = (size_t)y * (size_t)fb->w;
            for (int64_t x = x0; x < x1; ++x) {
                int64_t dx = x - px;
                uint64_t d2 = (uint64_t)(dx * dx) + dy2;
                if (d2 < r2) {
                    uint64_t t = r2 - d2;
                    uint64_t add = light_lut ? light_lut[d2] :
                        (t * t * (uint64_t)scene->player_light_peak + half) / r4;
                    uint32_t v = (uint32_t)lm[row + (size_t)x] + (uint32_t)add;
                    lm[row + (size_t)x] = (uint8_t)(v > 255u ? 255u : v);
                }
            }
        }
    }
}

static uint16_t warm_light_lut[256][3];
static pthread_once_t warm_light_once = PTHREAD_ONCE_INIT;

/* Quantize the scene_special_fs warm light curve to Q15 before rendering bands. */
static void init_warm_light_lut(void)
{
    const double cool[3] = {0.54, 0.70, 1.16};
    const double warm[3] = {1.48, 1.08, 0.60};
    for (unsigned i = 0u; i < 256u; ++i) {
        double light = i / 255.0;
        double shaped = fmax(pow(light, 0.96), 0.14);
        double w = fmin(1.0, fmax(0.0, (light - 0.20) / (0.82 - 0.20)));
        w = w * w * (3.0 - 2.0 * w);
        for (unsigned c = 0u; c < 3u; ++c) {
            double tint = (cool[c] * (1.0 - w) + warm[c] * w) * shaped;
            tint /= 1.0 + 0.18 * fmax(tint - 0.85, 0.0);
            warm_light_lut[i][c] = (uint16_t)(fmin(tint, 1.0) * 32768.0 + 0.5);
        }
    }
}

static void apply_scene_lightmap_band(struct inq_sw_fb *fb, const uint8_t *lm,
                                      int32_t by0, int32_t by1, bool warm_tint)
{
    size_t count = (size_t)(by1 - by0) * fb->w;
    const uint8_t *lptr = lm + (size_t)by0 * fb->w;
    uint8_t *dst = fb->rgba + (size_t)by0 * fb->w * 4u;
    if (warm_tint) {
        pthread_once(&warm_light_once, init_warm_light_lut);
        for (size_t i = 0u; i < count; ++i) {
            const uint16_t *factors = warm_light_lut[lptr[i]];
            uint8_t *px = dst + i * 4u;
            for (unsigned c = 0u; c < 3u; ++c)
                px[c] = (uint8_t)(((uint32_t)px[c] * factors[c] + 16384u) >> 15);
        }
        return;
    }
    size_t i = 0u;
#if defined(__aarch64__) && defined(__ARM_NEON)
    for (; count - i >= 8u; i += 8u) {
        uint64_t all;
        memcpy(&all, lptr + i, sizeof all);
        if (all == UINT64_C(0xffffffffffffffff)) continue;
        uint8x8x4_t px = vld4_u8(dst + i * 4u);
        uint8x8_t lv = vld1_u8(lptr + i);
        for (unsigned c = 0u; c < 3u; ++c) {
            uint16x8_t u = vmlal_u8(vdupq_n_u16(128u), px.val[c], lv);
            px.val[c] = vshrn_n_u16(vaddq_u16(u, vshrq_n_u16(u, 8)), 8);
        }
        vst4_u8(dst + i * 4u, px);
    }
#elif defined(__x86_64__) && defined(__SSE2__)
    const __m128i zero = _mm_setzero_si128();
    const __m128i alpha_mask = _mm_slli_epi32(_mm_set1_epi32(255), 24);
    for (; count - i >= 4u; i += 4u) {
        int32_t lights;
        memcpy(&lights, lptr + i, sizeof lights);
        if (lights == -1) continue;
        __m128i factors = _mm_cvtsi32_si128(lights);
        factors = _mm_unpacklo_epi8(factors, factors);
        factors = _mm_or_si128(_mm_unpacklo_epi16(factors, factors), alpha_mask);
        uint8_t *px = dst + i * 4u;
        __m128i d = _mm_loadu_si128((const __m128i *)px);
        __m128i out = sse2_scale_rgba(d, _mm_unpacklo_epi8(factors, zero),
                                        _mm_unpackhi_epi8(factors, zero));
        _mm_storeu_si128((__m128i *)px, out);
    }
#endif
    for (; i < count; ++i) {
        uint32_t l = lptr[i];
        if (l < 255u) {
            uint8_t *px = dst + i * 4u;
            for (unsigned c = 0u; c < 3u; ++c)
                px[c] = (uint8_t)div255_round((uint32_t)px[c] * l);
        }
    }
}

static inline bool sw_cmd_is_world(const struct inq_draw_cmd *cmd)
{
    return cmd->layer < 2u || (cmd->layer == 2u && cmd->y_sort_key <= 0);
}

static void apply_world_biome_grade_band(struct inq_sw_fb *fb, int32_t by0, int32_t by1,
                                        uint8_t gfx_biome, float gfx_time)
{
    if (!fb || !fb->rgba || !fb->w || !fb->h ||
        gfx_biome == INQ_BIOME_NONE || gfx_biome > INQ_BIOME_ASH) return;
    static const struct {
        float tint[3], vignette;
    } grades[] = {
        [INQ_BIOME_DUNGEON] = {{-0.09f, -0.04f,  0.14f}, 0.22f},
        [INQ_BIOME_FOREST]  = {{ 0.14f,  0.06f, -0.10f}, 0.18f},
        [INQ_BIOME_RAIN]    = {{-0.13f,  0.04f,  0.09f}, 0.20f},
        [INQ_BIOME_ASH]     = {{ 0.16f, -0.09f, -0.07f}, 0.22f}
    };
    bool forest = gfx_biome == INQ_BIOME_FOREST;
    float beam_drift = forest && isfinite(gfx_time) ? 0.035f * sinf(0.45f * gfx_time) : 0.0f;
    const float beam_color[3] = {1.0f, 0.72f, 0.36f};
    for (int32_t y = by0; y < by1; ++y) {
        float v = ((float)y + 0.5f) / (float)fb->h;
        uint8_t *p = fb->rgba + (size_t)y * fb->w * 4u;
        for (uint32_t x = 0u; x < fb->w; ++x, p += 4u) {
            float u = ((float)x + 0.5f) / (float)fb->w;
            float rgb[3];
            for (int c = 0; c < 3; ++c) {
                rgb[c] = (float)p[c] / 255.0f;
                rgb[c] += 0.22f * (rgb[c] * rgb[c] * (3.0f - 2.0f * rgb[c]) - rgb[c]);
            }
            float luma = 0.2126f * rgb[0] + 0.7152f * rgb[1] + 0.0722f * rgb[2];
            float chroma = fmaxf(rgb[0], fmaxf(rgb[1], rgb[2])) - fminf(rgb[0], fminf(rgb[1], rgb[2]));
            float vibrance = 0.16f * (1.0f - chroma);
            float tint_weight = forest ? luma : 1.0f - luma;
            float beam = 0.0f;
            if (forest) {
                float across = u - 0.55f * v - beam_drift;
                float distance = fminf(fabsf(across - 0.12f), fabsf(across - 0.47f));
                float shaft = fmaxf(0.0f, 1.0f - distance / 0.13f);
                beam = 0.12f * shaft * shaft * (1.0f - v);
            }
            float ex = fabsf(2.0f * u - 1.0f), ey = fabsf(2.0f * v - 1.0f);
            float d = sqrtf(ex * ex + ey * ey);
            float t = fminf(1.0f, fmaxf(0.0f, (d - 0.45f) / 0.55f));
            t = t * t * (3.0f - 2.0f * t);
            float vig = 1.0f - grades[gfx_biome].vignette * t;
            for (int c = 0; c < 3; ++c) {
                float value = rgb[c] + vibrance * (rgb[c] - luma);
                value *= 1.0f + grades[gfx_biome].tint[c] * tint_weight;
                value = (value + beam * beam_color[c]) * vig;
                p[c] = (uint8_t)(fminf(1.0f, fmaxf(0.0f, value)) * 255.0f + 0.5f);
            }
        }
    }
}

struct cmd_bounds {
    int32_t cx0, cy0, cx1, cy1;
    struct inq_rect_i32 src;
    bool valid;
    bool small_quad;
};

struct scene_band_job {
    struct inq_sw_fb *fb;
    const struct inq_scene *scene;
    const uint16_t *order;
    const struct cmd_bounds *bounds;
    uint8_t *lightmap;
    const uint8_t *light_lut;
    uint32_t layer0_count;
    const uint8_t *bg_cache_rgba;
    uint8_t *bg_save_rgba;
};

static void render_scene_band(int32_t by0, int32_t by1, void *opaque)
{
    struct scene_band_job *job = opaque;
    struct inq_sw_fb *fb = job->fb;
    const struct inq_scene *scene = job->scene;
    const uint16_t *order = job->order;
    uint8_t *lightmap = job->lightmap;
    size_t fb_stride = (size_t)fb->w * 4u;
    size_t band_offset = (size_t)by0 * fb_stride;
    uint8_t *start = fb->rgba + band_offset;
    size_t bytes = (size_t)(by1 - by0) * fb_stride;
    const struct inq_rgba8 cc = scene->clear_color;
    bool bg_hit = job->bg_cache_rgba != NULL;
    if (bg_hit) {
        memcpy(start, job->bg_cache_rgba + band_offset, bytes);
    } else if (cc.r == cc.g && cc.g == cc.b && cc.b == cc.a) {
        memset(start, cc.r, bytes);
    } else {
        for (size_t i = 0u; i < bytes; i += 4u) {
            start[i] = cc.r; start[i + 1u] = cc.g;
            start[i + 2u] = cc.b; start[i + 3u] = cc.a;
        }
    }
    if (lightmap) init_scene_lightmap_band(lightmap, fb, scene, job->light_lut, by0, by1);
    bool lightmap_applied = false;
    bool world_grade_applied = false;
    bool grade_world = fb->w && fb->h && scene->gfx_biome != INQ_BIOME_NONE;

    for (uint32_t k = bg_hit ? job->layer0_count : 0u; k < scene->count; ++k) {
        if (job->bg_save_rgba && k == job->layer0_count)
            memcpy(job->bg_save_rgba + band_offset, start, bytes);
        const struct inq_draw_cmd *cmd = &scene->cmds[order[k]];
        if (lightmap && !lightmap_applied && cmd->layer >= 2u) {
            apply_scene_lightmap_band(fb, lightmap, by0, by1, scene->lightmap_warm_tint);
            lightmap_applied = true;
        }
        if (cmd->blend == INQ_BLEND_LIGHTMAP_ADD && (!lightmap || lightmap_applied)) continue;
        if (grade_world && !world_grade_applied && !sw_cmd_is_world(cmd)) {
            if (lightmap && !lightmap_applied) {
                apply_scene_lightmap_band(fb, lightmap, by0, by1, scene->lightmap_warm_tint);
                lightmap_applied = true;
            }
            apply_world_biome_grade_band(fb, by0, by1, scene->gfx_biome, scene->gfx_time);
            world_grade_applied = true;
        }
        const struct cmd_bounds *cb = &job->bounds[k];
        if (!cb->valid || cb->cy1 <= by0 || cb->cy0 >= by1) continue;
        int64_t cx0 = cb->cx0, cx1 = cb->cx1;
        int64_t cy0 = cb->cy0 < by0 ? by0 : cb->cy0;
        int64_t cy1 = cb->cy1 > by1 ? by1 : cb->cy1;
        if (cmd->kind == INQ_DRAW_QUAD) {
            uint32_t tex_w = cmd->sprite.w - 1u;
            uint32_t tex_h = cmd->sprite.h - 1u;
            if (cb->small_quad) {
                bool uniform_color = true;
                for (unsigned c = 1u; c < 4u; ++c) {
                    if (cmd->corner_color[c].r != cmd->corner_color[0].r ||
                        cmd->corner_color[c].g != cmd->corner_color[0].g ||
                        cmd->corner_color[c].b != cmd->corner_color[0].b ||
                        cmd->corner_color[c].a != cmd->corner_color[0].a) {
                        uniform_color = false;
                        break;
                    }
                }
                if (cmd->corner_color[0].a == 0u && cmd->corner_color[1].a == 0u &&
                    cmd->corner_color[2].a == 0u && cmd->corner_color[3].a == 0u &&
                    (cmd->blend == INQ_BLEND_ALPHA || cmd->blend == INQ_BLEND_COLORKEY ||
                     cmd->blend == INQ_BLEND_SHADOW_MUL || cmd->blend == INQ_BLEND_ADDITIVE ||
                     cmd->blend == INQ_BLEND_LIGHTMAP_ADD)) continue;
                const bool white_uniform = uniform_color &&
                    cmd->corner_color[0].r == 255u && cmd->corner_color[0].g == 255u &&
                    cmd->corner_color[0].b == 255u && cmd->corner_color[0].a == 255u;
                const int32_t *q = cmd->quad;
                if (white_uniform && q[1] == q[3] && q[5] == q[7] &&
                    q[0] == q[4] && q[2] == q[6] &&
                    (int64_t)q[2] - q[0] == (int64_t)tex_w &&
                    (int64_t)q[5] - q[1] == (int64_t)tex_h && tex_w > 0u && tex_h > 0u &&
                    (cmd->blend == INQ_BLEND_ALPHA || cmd->blend == INQ_BLEND_COLORKEY ||
                     cmd->blend == INQ_BLEND_SHADOW_MUL || cmd->blend == INQ_BLEND_PREMUL)) {
                    size_t src_x = (size_t)(cx0 - q[0]) * 4u;
                    size_t px_count = (size_t)(cx1 - cx0);
                    for (int64_t py = cy0; py < cy1; ++py) {
                        const uint8_t *sp = cmd->sprite.rgba +
                            (size_t)(py - q[1]) * cmd->sprite.stride_bytes + src_x;
                        uint8_t *d = fb->rgba + (size_t)py * fb_stride + (size_t)cx0 * 4u;
                        blit_white_row(d, sp, px_count, cmd->blend);
                    }
                    continue;
                }
                struct quad_tri_linear tri_lin[2] = {0};
                for (unsigned t = 0u; t < 2u; ++t) {
                    const int32_t *p0 = &cmd->quad[2u * quad_tri_corners[t][0]];
                    const int32_t *p1 = &cmd->quad[2u * quad_tri_corners[t][1]];
                    const int32_t *p2 = &cmd->quad[2u * quad_tri_corners[t][2]];
                    int64_t area = ((int64_t)p1[0] - p0[0]) * ((int64_t)p2[1] - p0[1]) -
                                   ((int64_t)p1[1] - p0[1]) * ((int64_t)p2[0] - p0[0]);
                    tri_lin[t].active = (area != 0);
                    if (!tri_lin[t].active) continue;
                    int64_t sign = (area < 0) ? -1 : 1;
                    uint64_t denom = (uint64_t)(area * sign);
                    tri_lin[t].denom = denom;
                    tri_lin[t].half_d = denom / 2u;
                    for (unsigned i = 0u; i < 3u; ++i) {
                        const int32_t *a = &cmd->quad[2u * quad_tri_corners[t][(i + 1u) % 3u]];
                        const int32_t *b = &cmd->quad[2u * quad_tri_corners[t][(i + 2u) % 3u]];
                        int64_t dxi = ((int64_t)b[0] - a[0]) * sign;
                        int64_t dyi = ((int64_t)b[1] - a[1]) * sign;
                        tri_lin[t].dx[i] = dxi;
                        tri_lin[t].dy[i] = dyi;
                        tri_lin[t].row_e[i] = dxi * (cy0 - a[1]) - dyi * (cx0 - a[0]);
                    }
                    int64_t step_tx = (t == 0u ? (-tri_lin[t].dy[1]) : (-tri_lin[t].dy[0] - tri_lin[t].dy[2])) * (int64_t)tex_w;
                    int64_t step_ty = (t == 0u ? (-tri_lin[t].dy[2]) : (-tri_lin[t].dy[1] - tri_lin[t].dy[2])) * (int64_t)tex_h;
                    chan_step_init(&tri_lin[t].tx, step_tx, denom);
                    chan_step_init(&tri_lin[t].ty, step_ty, denom);
                    if (!uniform_color) {
                        const struct inq_rgba8 *ca = &cmd->corner_color[quad_tri_corners[t][0]];
                        const struct inq_rgba8 *cb = &cmd->corner_color[quad_tri_corners[t][1]];
                        const struct inq_rgba8 *cc = &cmd->corner_color[quad_tri_corners[t][2]];
                        const int64_t dw0 = -tri_lin[t].dy[0];
                        const int64_t dw1 = -tri_lin[t].dy[1];
                        const int64_t dw2 = -tri_lin[t].dy[2];
                        if (!((cmd->blend == INQ_BLEND_COLORKEY || cmd->blend == INQ_BLEND_ALPHA) &&
                              ca->r == 255u && ca->g == 255u && ca->b == 255u &&
                              cb->r == 255u && cb->g == 255u && cb->b == 255u &&
                              cc->r == 255u && cc->g == 255u && cc->b == 255u)) {
                            chan_step_init(&tri_lin[t].col[0], dw0 * ca->r + dw1 * cb->r + dw2 * cc->r, denom);
                            chan_step_init(&tri_lin[t].col[1], dw0 * ca->g + dw1 * cb->g + dw2 * cc->g, denom);
                            chan_step_init(&tri_lin[t].col[2], dw0 * ca->b + dw1 * cb->b + dw2 * cc->b, denom);
                        }
                        chan_step_init(&tri_lin[t].col[3], dw0 * ca->a + dw1 * cb->a + dw2 * cc->a, denom);
                    }
                }
                if (!tri_lin[0].active && !tri_lin[1].active) continue;
                for (int64_t py = cy0; py < cy1; ++py) {
                    uint8_t *row = fb->rgba + (size_t)py * fb_stride;
                    uint8_t *light_row = lightmap ? lightmap + (size_t)py * fb->w : NULL;
                    int64_t a0 = cx0, a1 = cx0, b0 = cx0, b1 = cx0;
                    if (tri_lin[0].active)
                        tri_row_span(tri_lin[0].row_e, tri_lin[0].dy, cx0, cx1, &a0, &a1);
                    if (tri_lin[1].active)
                        tri_row_span(tri_lin[1].row_e, tri_lin[1].dy, cx0, cx1, &b0, &b1);
                    if (a0 < a1)
                        raster_quad_tri_span(cmd, &tri_lin[0], 0u, cx0, a0, a1, row,
                                             light_row, uniform_color, white_uniform);
                    if (b0 < b1) {
                        /* Triangle 0 owns every pixel in the overlap. */
                        if (a0 < a1 && b0 < a1 && a0 < b1) {
                            if (b0 < a0)
                                raster_quad_tri_span(cmd, &tri_lin[1], 1u, cx0, b0, a0, row,
                                                     light_row, uniform_color, white_uniform);
                            b0 = a1;
                        }
                        if (b0 < b1)
                            raster_quad_tri_span(cmd, &tri_lin[1], 1u, cx0, b0, b1, row,
                                                 light_row, uniform_color, white_uniform);
                    }
                    for (unsigned i = 0u; i < 3u; ++i) {
                        tri_lin[0].row_e[i] += tri_lin[0].dx[i];
                        tri_lin[1].row_e[i] += tri_lin[1].dx[i];
                    }
                }
                continue;
            }

            struct quad_edge_value area[2] = {
                quad_edge(&cmd->quad[0], &cmd->quad[2], cmd->quad[4], cmd->quad[5]),
                quad_edge(&cmd->quad[2], &cmd->quad[4], cmd->quad[6], cmd->quad[7])
            };
            if ((area[0].mag_hi | area[0].mag_lo) == 0u &&
                (area[1].mag_hi | area[1].mag_lo) == 0u) continue;
            for (int64_t py = cy0; py < cy1; ++py) {
                uint8_t *row = fb->rgba + (size_t)py * fb_stride;
                for (int64_t px = cx0; px < cx1; ++px) {
                    uint64_t weight[3];
                    uint64_t denom;
                    unsigned tri;
                    if (quad_weights(cmd->quad, quad_tri_corners[0], area[0], px, py, weight, &denom))
                        tri = 0u;
                    else if (quad_weights(cmd->quad, quad_tri_corners[1], area[1], px, py, weight, &denom))
                        tri = 1u;
                    else
                        continue;

                    uint32_t tx = quad_interpolate(weight, denom, tri == 0u ? 0u : tex_w, tri == 0u ? tex_w : 0u, tri == 0u ? 0u : tex_w);
                    uint32_t ty = quad_interpolate(weight, denom, 0u, tri == 0u ? 0u : tex_h, tex_h);
                    if (tx > tex_w) tx = tex_w;
                    if (ty > tex_h) ty = tex_h;
                    const uint8_t *sp = cmd->sprite.rgba +
                        (size_t)ty * cmd->sprite.stride_bytes + (size_t)tx * 4u;
                    const struct inq_rgba8 *ca = &cmd->corner_color[quad_tri_corners[tri][0]];
                    const struct inq_rgba8 *cb = &cmd->corner_color[quad_tri_corners[tri][1]];
                    const struct inq_rgba8 *cc = &cmd->corner_color[quad_tri_corners[tri][2]];
                    uint32_t r = quad_interpolate(weight, denom, ca->r, cb->r, cc->r);
                    uint32_t g = quad_interpolate(weight, denom, ca->g, cb->g, cc->g);
                    uint32_t b = quad_interpolate(weight, denom, ca->b, cb->b, cc->b);
                    uint32_t a = quad_interpolate(weight, denom, ca->a, cb->a, cc->a);
                    if (cmd->blend == INQ_BLEND_LIGHTMAP_ADD) {
                        add_lightmap_texel(&lightmap[(size_t)py * fb->w + (size_t)px], sp[3], a);
                    } else {
                        modulate_and_blend(row + (size_t)px * 4u, sp, r, g, b, a,
                                           cmd->blend);
                    }
                }
            }
            continue;
        }
        int64_t x0 = (int64_t)cmd->dst.x;
        int64_t y0 = (int64_t)cmd->dst.y;

        if (cmd->kind == INQ_DRAW_RECT) {
            uint8_t *row = fb->rgba + (size_t)cy0 * fb_stride + (size_t)cx0 * 4u;
            size_t pixels = (size_t)(cx1 - cx0);
            if (cmd->blend == INQ_BLEND_ALPHA && cmd->color.a == 255u) {
                const uint8_t px[4] = { cmd->color.r, cmd->color.g, cmd->color.b, 255u };
                uint32_t word = 0u;
                memcpy(&word, px, 4u);
                for (int64_t py = cy0; py < cy1; ++py) {
                    for (size_t x = 0u; x < pixels; ++x)
                        memcpy(row + x * 4u, &word, 4u);
                    row += fb_stride;
                }
            } else if (cmd->blend == INQ_BLEND_ALPHA && cmd->color.a > 0u) {
                uint32_t sa = cmd->color.a, inv = 255u - sa;
                uint32_t sr = (uint32_t)cmd->color.r * sa;
                uint32_t sg = (uint32_t)cmd->color.g * sa;
                uint32_t sb = (uint32_t)cmd->color.b * sa;
                for (int64_t py = cy0; py < cy1; ++py) {
                    uint8_t *dst = row;
                    for (size_t px = 0u; px < pixels; ++px, dst += 4u) {
                        dst[0] = (uint8_t)div255_round(sr + (uint32_t)dst[0] * inv);
                        dst[1] = (uint8_t)div255_round(sg + (uint32_t)dst[1] * inv);
                        dst[2] = (uint8_t)div255_round(sb + (uint32_t)dst[2] * inv);
                        dst[3] = (uint8_t)(sa + div255_round((uint32_t)dst[3] * inv));
                    }
                    row += fb_stride;
                }
            } else {
                static const uint8_t white_px[4] = {255u, 255u, 255u, 255u};
                for (int64_t py = cy0; py < cy1; ++py) {
                    uint8_t *dst = row;
                    for (size_t px = 0u; px < pixels; ++px, dst += 4u)
                        modulate_and_blend(dst, white_px, cmd->color.r, cmd->color.g,
                                           cmd->color.b, cmd->color.a, cmd->blend);
                    row += fb_stride;
                }
            }
        } else if (cmd->kind == INQ_DRAW_SPRITE) {
            struct inq_rect_i32 src = cb->src;
            if (src.w == cmd->dst.w && src.h == cmd->dst.h) {
                const bool white_tint = cmd->color.r == 255u && cmd->color.g == 255u &&
                                        cmd->color.b == 255u && cmd->color.a == 255u;
                const size_t rx0 = (size_t)(cx0 - x0);
                const size_t px_count = (size_t)(cx1 - cx0);
                const size_t start_sx = cmd->flip_x
                    ? ((size_t)src.x + (size_t)(src.w - 1u) - rx0)
                    : ((size_t)src.x + rx0);
                if (!cmd->flip_x && white_tint &&
                    (cmd->blend == INQ_BLEND_ALPHA || cmd->blend == INQ_BLEND_COLORKEY ||
                     cmd->blend == INQ_BLEND_SHADOW_MUL || cmd->blend == INQ_BLEND_PREMUL)) {
                    for (int64_t py = cy0; py < cy1; ++py) {
                        const uint8_t *sp = cmd->sprite.rgba +
                            ((size_t)src.y + (size_t)(py - y0)) * cmd->sprite.stride_bytes + start_sx * 4u;
                        uint8_t *d = fb->rgba + (size_t)py * fb_stride + (size_t)cx0 * 4u;
                        blit_white_row(d, sp, px_count, cmd->blend);
                    }
                    continue;
                }
                for (int64_t py = cy0; py < cy1; ++py) {
                    uint32_t ty = (uint32_t)src.y + (uint32_t)(py - y0);
                    const uint8_t *srow = cmd->sprite.rgba +
                                          (size_t)ty * (size_t)cmd->sprite.stride_bytes;
                    size_t soff = start_sx * 4u;
                    uint8_t *drow = fb->rgba + (size_t)py * fb_stride + (size_t)cx0 * 4u;
                    size_t lm_idx = (size_t)py * (size_t)fb->w + (size_t)cx0;
                    for (size_t rem = px_count; rem > 0u; --rem) {
                        const uint8_t *sp = srow + soff;
                        if (cmd->blend == INQ_BLEND_LIGHTMAP_ADD) {
                            add_lightmap_texel(&lightmap[lm_idx], sp[3], cmd->color.a);
                        } else if (white_tint) {
                            blend_white_texel(drow, sp, cmd->blend);
                        } else {
                            modulate_and_blend(drow, sp, cmd->color.r, cmd->color.g, cmd->color.b, cmd->color.a, cmd->blend);
                        }
                        lm_idx++;
                        drow += 4u;
                        if (cmd->flip_x) {
                            if (rem > 1u) soff -= 4u;
                        } else {
                            soff += 4u;
                        }
                    }
                }
            } else {
                uint64_t dw = cmd->dst.w;
                uint64_t step_q = (uint64_t)src.w / dw;
                uint64_t step_r = (uint64_t)src.w % dw;
                uint64_t start_num = (uint64_t)(cx0 - x0) * (uint64_t)src.w;
                uint64_t start_q = start_num / dw;
                uint64_t start_r = start_num % dw;
                for (int64_t py = cy0; py < cy1; ++py) {
                    uint64_t ry = (uint64_t)(py - y0);
                    uint32_t ty = (uint32_t)src.y +
                                  (uint32_t)((ry * (uint64_t)src.h) / (uint64_t)cmd->dst.h);
                    const uint8_t *srow = cmd->sprite.rgba +
                                          (size_t)ty * (size_t)cmd->sprite.stride_bytes;
                    uint8_t *drow = fb->rgba + (size_t)py * fb_stride + (size_t)cx0 * 4u;
                    uint64_t cur_q = start_q;
                    uint64_t cur_r = start_r;
                    for (int64_t px = cx0; px < cx1; ++px) {
                        uint64_t sx_off = cmd->flip_x ? (uint64_t)(src.w - 1u) - cur_q : cur_q;
                        const uint8_t *sp = srow + (size_t)((uint32_t)src.x + (uint32_t)sx_off) * 4u;
                        if (cmd->blend == INQ_BLEND_LIGHTMAP_ADD) {
                            add_lightmap_texel(&lightmap[(size_t)py * (size_t)fb->w + (size_t)px], sp[3], cmd->color.a);
                        } else {
                            modulate_and_blend(drow, sp, cmd->color.r, cmd->color.g, cmd->color.b, cmd->color.a, cmd->blend);
                        }
                        drow += 4u;
                        cur_q += step_q;
                        cur_r += step_r;
                        if (cur_r >= dw) {
                            cur_r -= dw;
                            ++cur_q;
                        }
                    }
                }
            }
        }
    }
    if (job->bg_save_rgba && job->layer0_count == scene->count)
        memcpy(job->bg_save_rgba + band_offset, start, bytes);
    if (lightmap && !lightmap_applied)
        apply_scene_lightmap_band(fb, lightmap, by0, by1, scene->lightmap_warm_tint);
    if (grade_world && !world_grade_applied)
        apply_world_biome_grade_band(fb, by0, by1, scene->gfx_biome, scene->gfx_time);
}

struct inq_bg_cache {
    uint8_t *rgba;
    size_t cap;
    uint32_t w, h;
    uint64_t sig;
    uint64_t prev_sig;
    uint8_t sig_streak;
    bool valid;
};

static bool reserve_pixels(uint8_t **buf, size_t *cap, int32_t w, int32_t h);

static void hash_rect(struct inq_hash64 *h, struct inq_rect_i32 r)
{
    inq_hash64_u32_le(h, (uint32_t)r.x);
    inq_hash64_u32_le(h, (uint32_t)r.y);
    inq_hash64_u32_le(h, r.w);
    inq_hash64_u32_le(h, r.h);
}

static void hash_color(struct inq_hash64 *h, struct inq_rgba8 c)
{
    const uint8_t rgba[] = {c.r, c.g, c.b, c.a};
    inq_hash64_bytes(h, rgba, sizeof rgba);
}

static bool sw_fb_render_scene_cached(struct inq_sw_fb *fb, const struct inq_scene *scene,
                                      struct inq_bg_cache *cache)
{
    if (!fb || !fb->rgba || fb->w == 0u || fb->h == 0u ||
        fb->w > INQ_RENDER_MAX_DIM || fb->h > INQ_RENDER_MAX_DIM || !scene ||
        scene->count > INQ_SCENE_MAX_CMDS) return false;
    size_t req = (size_t)fb->w * (size_t)fb->h * 4u;
    if (fb->size_bytes < req) return false;
    uint16_t order[INQ_SCENE_MAX_CMDS];
    build_sorted_order(scene, order);
    struct cmd_bounds bounds[INQ_SCENE_MAX_CMDS];
    for (uint32_t k = 0u; k < scene->count; ++k) {
        const struct inq_draw_cmd *cmd = &scene->cmds[order[k]];
        struct cmd_bounds *cb = &bounds[k];
        int64_t x0, y0, x1, y1;
        if (cmd->kind == INQ_DRAW_QUAD) {
            if (!quad_sprite_valid(cmd->sprite)) return false;
            quad_bounds(cmd->quad, &x0, &x1, &y0, &y1);
            cb->small_quad = x1 - x0 <= 65536 && y1 - y0 <= 65536;
            ++x1;
            ++y1;
        } else if (cmd->kind == INQ_DRAW_RECT || cmd->kind == INQ_DRAW_SPRITE) {
            if (cmd->kind == INQ_DRAW_SPRITE &&
                !resolve_sprite_src(&cmd->sprite, &cmd->src, &cb->src)) return false;
            x0 = cmd->dst.x;
            y0 = cmd->dst.y;
            x1 = x0 + (int64_t)cmd->dst.w;
            y1 = y0 + (int64_t)cmd->dst.h;
        } else {
            return false;
        }
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (x1 > (int64_t)fb->w) x1 = fb->w;
        if (y1 > (int64_t)fb->h) y1 = fb->h;
        apply_cmd_clip(cmd, &x0, &y0, &x1, &y1);
        cb->valid = (cmd->kind == INQ_DRAW_QUAD || (cmd->dst.w > 0u && cmd->dst.h > 0u)) &&
                    x0 < x1 && y0 < y1;
        if (cb->valid) {
            cb->cx0 = (int32_t)x0; cb->cy0 = (int32_t)y0;
            cb->cx1 = (int32_t)x1; cb->cy1 = (int32_t)y1;
        }
    }
    uint8_t *lightmap = scene->use_lightmap
        ? inq_band_pool_scratch((size_t)fb->w * fb->h) : NULL;
    if (scene->use_lightmap && !lightmap) return false;
    struct scene_band_job job = {0};
    job.fb = fb;
    job.scene = scene;
    job.order = order;
    job.bounds = bounds;
    job.lightmap = lightmap;
    uint64_t sig = 0u;
    if (cache) {
        bool eligible = true;
        while (job.layer0_count < scene->count &&
               scene->cmds[order[job.layer0_count]].layer == 0u)
            ++job.layer0_count;
        struct inq_hash64 hash;
        inq_hash64_init(&hash);
        inq_hash64_u32_le(&hash, fb->w);
        inq_hash64_u32_le(&hash, fb->h);
        hash_color(&hash, scene->clear_color);
        inq_hash64_u32_le(&hash, job.layer0_count);
        for (uint32_t k = 0u; k < job.layer0_count; ++k) {
            const struct inq_draw_cmd *cmd = &scene->cmds[order[k]];
            if (cmd->blend == INQ_BLEND_LIGHTMAP_ADD ||
                ((cmd->kind == INQ_DRAW_SPRITE || cmd->kind == INQ_DRAW_QUAD) &&
                 cmd->sprite.cache_id == 0u)) eligible = false;
            inq_hash64_u32_le(&hash, (uint32_t)cmd->kind);
            inq_hash64_u32_le(&hash, (uint32_t)cmd->blend);
            inq_hash64_u32_le(&hash, (uint32_t)cmd->flip_x);
            hash_rect(&hash, cmd->dst);
            hash_rect(&hash, cmd->src);
            inq_hash64_u32_le(&hash, (uint32_t)cmd->has_clip);
            hash_rect(&hash, cmd->clip);
            hash_color(&hash, cmd->color);
            inq_hash64_u64_le(&hash, cmd->sprite.cache_id);
            inq_hash64_u32_le(&hash, cmd->sprite.w);
            inq_hash64_u32_le(&hash, cmd->sprite.h);
            inq_hash64_u32_le(&hash, cmd->sprite.stride_bytes);
            for (unsigned i = 0u; i < 8u; ++i)
                inq_hash64_u32_le(&hash, (uint32_t)cmd->quad[i]);
            for (unsigned i = 0u; i < 4u; ++i)
                hash_color(&hash, cmd->corner_color[i]);
        }
        sig = inq_hash64_finish(&hash);
        if (sig == cache->prev_sig) {
            if (cache->sig_streak < 2u) ++cache->sig_streak;
        } else {
            cache->prev_sig = sig;
            cache->sig_streak = 1u;
        }
        if (eligible && cache->valid && cache->w == fb->w && cache->h == fb->h &&
            cache->sig == sig) {
            job.bg_cache_rgba = cache->rgba;
        } else if (eligible && cache->sig_streak >= 2u && reserve_pixels(&cache->rgba, &cache->cap,
                                               (int32_t)fb->w, (int32_t)fb->h)) {
            cache->valid = false;
            job.bg_save_rgba = cache->rgba;
        } else {
            cache->valid = false;
        }
    }
    bool lut_locked = scene->use_lightmap && scene->has_player_light &&
        scene->player_light_radius > 0 && scene->player_light_radius <= 255 &&
        scene->player_light_peak > 0u;
    if (lut_locked) {
        pthread_mutex_lock(&g_light_lut_mutex);
        job.light_lut = scene_light_lut(scene);
    }
    if (fb->h >= 128u && (scene->count >= 8u || scene->use_lightmap))
        inq_band_pool_run((int32_t)fb->h, 64, render_scene_band, &job);
    else
        render_scene_band(0, (int32_t)fb->h, &job);
    if (lut_locked) pthread_mutex_unlock(&g_light_lut_mutex);
    if (job.bg_save_rgba) {
        cache->w = fb->w;
        cache->h = fb->h;
        cache->sig = sig;
        cache->valid = true;
    }
    return true;
}

bool inq_sw_fb_render_scene(struct inq_sw_fb *fb, const struct inq_scene *scene)
{
    return sw_fb_render_scene_cached(fb, scene, NULL);
}

uint64_t inq_sw_fb_digest(const struct inq_sw_fb *fb)
{
    if (!fb || !fb->rgba || fb->w == 0u || fb->h == 0u ||
        fb->w > INQ_RENDER_MAX_DIM || fb->h > INQ_RENDER_MAX_DIM) {
        return 0u;
    }
    size_t req = (size_t)fb->w * (size_t)fb->h * 4u;
    if (fb->size_bytes < req) return 0u;
    struct inq_hash64 h;
    inq_hash64_init(&h);
    inq_hash64_u32_le(&h, fb->w);
    inq_hash64_u32_le(&h, fb->h);
    inq_hash64_bytes(&h, fb->rgba, req);
    return inq_hash64_finish(&h);
}

struct inq_renderer {
    enum inq_renderer_backend active;
    struct inq_sw_fb fb;
    struct inq_bg_cache bg_cache;
    SDL_Renderer *sdl_ren;
    SDL_Texture *sdl_tex;
    SDL_Window *sdl_win;
    struct inq_gl_presenter *gl_pres;
    struct inq_display_opts display_opts;
    uint8_t last_gfx_biome;
    bool vsync_hint;
    const uint8_t *border_px[2];
    int32_t border_w[2], border_h[2];
    uint32_t border_gen;
    bool borders_visible;
    SDL_Texture *sdl_side_tex[2];
    int32_t sdl_side_w[2], sdl_side_h[2];
    uint32_t sdl_side_gen;
    SDL_Texture *sdl_xbr_tex, *sdl_out_tex;
    int32_t sdl_out_w, sdl_out_h;
    enum inq_display_filter sdl_tex_filter;
    uint8_t *cpu_xbr, *cpu_out;
    size_t cpu_xbr_cap, cpu_out_cap;
    bool has_presented;
    bool sw_fb_current;
    bool gpu_scene_enabled;
    bool last_scene_gpu;
    struct inq_surface_view cursor_sprite;
    int32_t cursor_x, cursor_y;
    bool cursor_visible;
};

static bool g_vsync_hint = true;

static void set_scale_hint(enum inq_display_filter filter)
{
    (void)SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY,
                      (filter == INQ_FILTER_SHARP || filter == INQ_FILTER_INTEGER) ? "0" : "linear");
}

static int find_render_driver_index(const char *driver_name)
{
    if (!driver_name) return -1;
    int n = SDL_GetNumRenderDrivers();
    SDL_RendererInfo info;
    for (int i = 0; i < n; ++i) {
        if (SDL_GetRenderDriverInfo(i, &info) == 0 &&
            info.name && strcmp(info.name, driver_name) == 0) {
            return i;
        }
    }
    return -1;
}

static bool create_sdl_presenter(SDL_Window *win, int drv_idx, Uint32 flags,
                                 const char *req_name, uint32_t lw, uint32_t lh,
                                 SDL_Renderer **out_ren, SDL_Texture **out_tex)
{
    set_scale_hint(INQ_FILTER_LINEAR);
    SDL_Renderer *sr = SDL_CreateRenderer(win, drv_idx, flags);
    if (!sr) return false;
    SDL_RendererInfo info;
    if (SDL_GetRendererInfo(sr, &info) != 0 ||
        (req_name && (!info.name || strcmp(info.name, req_name) != 0))) {
        SDL_DestroyRenderer(sr);
        return false;
    }
    SDL_Texture *st = SDL_CreateTexture(sr, SDL_PIXELFORMAT_RGBA32,
                                        SDL_TEXTUREACCESS_STREAMING,
                                        (int)lw, (int)lh);
    if (!st) {
        SDL_DestroyRenderer(sr);
        return false;
    }
    *out_ren = sr;
    *out_tex = st;
    return true;
}

void inq_renderer_set_vsync_hint(bool enable)
{
    g_vsync_hint = enable;
    (void)SDL_SetHint(SDL_HINT_RENDER_VSYNC, enable ? "1" : "0");
}

struct inq_renderer *inq_renderer_create(void *native_sdl_window,
                                         enum inq_renderer_backend requested,
                                         uint32_t logical_w, uint32_t logical_h)
{
    if (requested != INQ_RENDER_AUTO &&
        requested != INQ_RENDER_GLES2 &&
        requested != INQ_RENDER_SOFTWARE) {
        return NULL;
    }
    uint32_t lw = (logical_w == 0u) ? INQ_RENDER_DEFAULT_W : logical_w;
    uint32_t lh = (logical_h == 0u) ? INQ_RENDER_DEFAULT_H : logical_h;
    if (lw > INQ_RENDER_MAX_DIM || lh > INQ_RENDER_MAX_DIM)
        return NULL;

    struct inq_renderer *ren = calloc(1u, sizeof *ren);
    if (!ren) return NULL;
    ren->gpu_scene_enabled = false;
    if (!inq_sw_fb_create(&ren->fb, lw, lh)) {
        free(ren);
        return NULL;
    }

    SDL_Window *win = (SDL_Window *)native_sdl_window;
    ren->display_opts = (struct inq_display_opts){
        .filter = INQ_FILTER_LINEAR, .borders = INQ_BORDERS_TOUCH
    };
    ren->vsync_hint = g_vsync_hint;
    ren->sdl_win = win;
    ren->sdl_tex_filter = INQ_FILTER_LINEAR;
    if (!win && requested == INQ_RENDER_GLES2) {
        inq_renderer_destroy(ren);
        return NULL;
    }
    if (win && requested != INQ_RENDER_SOFTWARE &&
        (SDL_GetWindowFlags(win) & SDL_WINDOW_OPENGL) != 0u) {
        ren->gl_pres = inq_gl_present_create(win, &ren->display_opts, ren->vsync_hint);
        if (ren->gl_pres) {
            ren->active = INQ_RENDER_GLES2;
            return ren;
        }
    }

    if (requested != INQ_RENDER_SOFTWARE && win) {
        int gles_idx = find_render_driver_index("opengles2");
        if (gles_idx >= 0 &&
            create_sdl_presenter(win, gles_idx, SDL_RENDERER_ACCELERATED,
                                 "opengles2", lw, lh, &ren->sdl_ren, &ren->sdl_tex)) {
            ren->active = INQ_RENDER_GLES2;
            return ren;
        }
    }

    if (requested == INQ_RENDER_GLES2) {
        inq_renderer_destroy(ren);
        return NULL;
    }

    ren->active = INQ_RENDER_SOFTWARE;
    if (win) {
        int sw_idx = find_render_driver_index("software");
        if (!create_sdl_presenter(win, sw_idx, SDL_RENDERER_SOFTWARE,
                                  NULL, lw, lh, &ren->sdl_ren, &ren->sdl_tex)) {
            inq_sw_fb_destroy(&ren->fb);
            free(ren);
            return NULL;
        }
    }
    return ren;
}

void inq_renderer_destroy(struct inq_renderer *ren)
{
    if (!ren) return;
    if (ren->gl_pres) inq_gl_present_destroy(ren->gl_pres);
    for (int i = 0; i < 2; ++i) if (ren->sdl_side_tex[i]) SDL_DestroyTexture(ren->sdl_side_tex[i]);
    if (ren->sdl_xbr_tex) SDL_DestroyTexture(ren->sdl_xbr_tex);
    if (ren->sdl_out_tex) SDL_DestroyTexture(ren->sdl_out_tex);
    free(ren->cpu_xbr);
    free(ren->cpu_out);
    free(ren->bg_cache.rgba);
    if (ren->sdl_tex) SDL_DestroyTexture(ren->sdl_tex);
    if (ren->sdl_ren) SDL_DestroyRenderer(ren->sdl_ren);
    inq_sw_fb_destroy(&ren->fb);
    free(ren);
}

bool inq_renderer_resize(struct inq_renderer *ren, uint32_t logical_w, uint32_t logical_h)
{
    if (!ren || logical_w == 0u || logical_h == 0u ||
        logical_w > INQ_RENDER_MAX_DIM || logical_h > INQ_RENDER_MAX_DIM) return false;
    if (logical_w == ren->fb.w && logical_h == ren->fb.h) return true;

    struct inq_sw_fb fb;
    if (!inq_sw_fb_create(&fb, logical_w, logical_h)) return false;
    SDL_Texture *tex = NULL;
    if (ren->sdl_ren) {
        set_scale_hint(ren->display_opts.filter);
        tex = SDL_CreateTexture(ren->sdl_ren, SDL_PIXELFORMAT_RGBA32,
                                SDL_TEXTUREACCESS_STREAMING, (int)logical_w, (int)logical_h);
        if (!tex) {
            inq_sw_fb_destroy(&fb);
            return false;
        }
    }
    struct inq_sw_fb old_fb = ren->fb;
    SDL_Texture *old_tex = ren->sdl_tex;
    ren->fb = fb;
    ren->bg_cache.valid = false;
    ren->sdl_tex = tex;
    if (old_tex) SDL_DestroyTexture(old_tex);
    if (ren->sdl_xbr_tex) SDL_DestroyTexture(ren->sdl_xbr_tex);
    ren->sdl_xbr_tex = NULL;
    inq_sw_fb_destroy(&old_fb);
    ren->has_presented = false;
    ren->sw_fb_current = false;
    return true;
}

enum inq_renderer_backend inq_renderer_active_backend(const struct inq_renderer *ren)
{
    return ren ? ren->active : INQ_RENDER_SOFTWARE;
}

void inq_renderer_set_display_opts(struct inq_renderer *ren, const struct inq_display_opts *opts)
{
    if (!ren || !opts) return;
    ren->display_opts = *opts;
    if (ren->display_opts.filter < INQ_FILTER_LINEAR || ren->display_opts.filter > INQ_FILTER_HD)
        ren->display_opts.filter = INQ_FILTER_LINEAR;
    if (ren->display_opts.borders < INQ_BORDERS_TOUCH || ren->display_opts.borders > INQ_BORDERS_OFF)
        ren->display_opts.borders = INQ_BORDERS_TOUCH;
    if (ren->gl_pres) {
        inq_gl_present_set_opts(ren->gl_pres, &ren->display_opts);
        if (ren->display_opts.filter == INQ_FILTER_XBR) (void)inq_gl_present_prepare_xbr(ren->gl_pres);
    }
}

void inq_renderer_get_display_opts(const struct inq_renderer *ren, struct inq_display_opts *out)
{
    if (ren && out) *out = ren->display_opts;
}

bool inq_renderer_get_layout(const struct inq_renderer *ren, struct inq_display_layout *out)
{
    if (!ren || !out) return false;
    int ww = (int)ren->fb.w, wh = (int)ren->fb.h, dw, dh;
    if (ren->sdl_win) SDL_GetWindowSize(ren->sdl_win, &ww, &wh);
    if (ww <= 0 || wh <= 0) { ww = (int)ren->fb.w; wh = (int)ren->fb.h; }
    dw = ww; dh = wh;
    if (ren->gl_pres) SDL_GL_GetDrawableSize(ren->sdl_win, &dw, &dh);
    else if (ren->sdl_ren && SDL_GetRendererOutputSize(ren->sdl_ren, &dw, &dh) != 0) { dw = ww; dh = wh; }
    if (dw <= 0 || dh <= 0) { dw = ww; dh = wh; }
    *out = inq_display_calc_layout(ww, wh, dw, dh, (int32_t)ren->fb.w,
                                   (int32_t)ren->fb.h, &ren->display_opts);
    return true;
}

void inq_renderer_set_side_borders(struct inq_renderer *ren, const uint8_t *left_rgba,
                                   int32_t lw, int32_t lh, const uint8_t *right_rgba,
                                   int32_t rw, int32_t rh, uint32_t gen, bool visible)
{
    if (!ren) return;
    ren->border_px[0] = left_rgba; ren->border_px[1] = right_rgba;
    ren->border_w[0] = lw; ren->border_h[0] = lh;
    ren->border_w[1] = rw; ren->border_h[1] = rh;
    ren->border_gen = gen; ren->borders_visible = visible;
}

bool inq_renderer_is_curve_active(const struct inq_renderer *ren)
{
    return ren && ren->display_opts.curved_screen &&
           (!ren->gl_pres || inq_gl_present_is_curve_active(ren->gl_pres));
}

bool inq_renderer_is_xbr_gpu_active(const struct inq_renderer *ren)
{
    return ren && ren->gl_pres && inq_gl_present_is_xbr_gpu(ren->gl_pres);
}

void inq_renderer_set_gpu_scene(struct inq_renderer *ren, bool enable)
{
    if (!ren) return;
    ren->gpu_scene_enabled = enable;
    if (enable && ren->gl_pres) (void)inq_gl_present_prepare_scene(ren->gl_pres);
}

bool inq_renderer_is_gpu_scene_active(const struct inq_renderer *ren)
{
    return ren && ren->gl_pres && ren->last_scene_gpu;
}

size_t inq_renderer_preupload_sprites(struct inq_renderer *ren,
                                      const struct inq_surface_view *sprites, size_t count)
{
    if (!ren || !ren->gl_pres || !ren->gpu_scene_enabled || !ren->last_scene_gpu) return 0u;
    return inq_gl_present_preupload_sprites(ren->gl_pres, sprites, count);
}

bool inq_renderer_sync_sw(struct inq_renderer *ren, const struct inq_scene *scene)
{
    if (!ren || !sw_fb_render_scene_cached(&ren->fb, scene, &ren->bg_cache)) return false;
    ren->last_gfx_biome = scene->gfx_biome;
    ren->has_presented = true;
    ren->sw_fb_current = true;
    return true;
}

void inq_renderer_set_cursor_overlay(struct inq_renderer *ren, struct inq_surface_view sprite,
                                     int32_t x, int32_t y, bool visible)
{
    if (!ren) return;
    ren->cursor_sprite = sprite;
    ren->cursor_x = x; ren->cursor_y = y; ren->cursor_visible = visible;
    /* The GL presenter draws this overlay with alpha blending. */
    if (ren->gl_pres) {
        bool tight = sprite.w <= UINT32_MAX / 4u && sprite.w <= INT32_MAX &&
                     sprite.h <= INT32_MAX && sprite.stride_bytes == sprite.w * 4u;
        inq_gl_present_set_cursor(ren->gl_pres, tight ? sprite.rgba : NULL,
                                  tight ? (int32_t)sprite.w : 0, tight ? (int32_t)sprite.h : 0,
                                  sprite.cache_id, x, y, visible && tight);
    }
}

bool inq_renderer_present_cursor_only(struct inq_renderer *ren)
{
    if (!ren || !ren->has_presented || !ren->gl_pres) return false;
    struct inq_display_layout layout;
    if (!inq_renderer_get_layout(ren, &layout)) return false;
    inq_gl_present_set_borders(ren->gl_pres, ren->border_px[0], ren->border_w[0], ren->border_h[0],
                               ren->border_px[1], ren->border_w[1], ren->border_h[1], ren->border_gen,
                               layout.borders_visible && ren->borders_visible);
    return inq_gl_present_redraw_cached(ren->gl_pres, &layout);
}

static bool reserve_pixels(uint8_t **buf, size_t *cap, int32_t w, int32_t h)
{
    if (w <= 0 || h <= 0 || (size_t)w > SIZE_MAX / 4u / (size_t)h) return false;
    size_t n = (size_t)w * (size_t)h * 4u;
    if (*cap < n) {
        uint8_t *p = realloc(*buf, n);
        if (!p) return false;
        *buf = p; *cap = n;
    }
    return true;
}

static bool prepare_xbr(struct inq_renderer *ren)
{
    int32_t w = (int32_t)ren->fb.w, h = (int32_t)ren->fb.h;
    return reserve_pixels(&ren->cpu_xbr, &ren->cpu_xbr_cap, w * 2, h * 2) &&
           inq_xbr_scale_rgba(ren->fb.rgba, w, h, ren->cpu_xbr, 2);
}

/* Contrast-adaptive five-tap sharpening, kept separate from the scene buffer. */
static bool prepare_hd(struct inq_renderer *ren)
{
    int32_t w = (int32_t)ren->fb.w, h = (int32_t)ren->fb.h;
    if (!reserve_pixels(&ren->cpu_xbr, &ren->cpu_xbr_cap, w, h)) return false;
    const uint8_t *src = ren->fb.rgba;
    for (int32_t y = 0; y < h; ++y) for (int32_t x = 0; x < w; ++x) {
        size_t i = ((size_t)y * (size_t)w + (size_t)x) * 4u;
        size_t l = x > 0 ? i - 4u : i, r = x + 1 < w ? i + 4u : i;
        size_t u = y > 0 ? i - (size_t)w * 4u : i;
        size_t d = y + 1 < h ? i + (size_t)w * 4u : i;
        for (size_t c = 0; c < 3u; ++c) {
            int center = src[i + c], lo = center, hi = center;
            int taps[4] = {src[l + c], src[r + c], src[u + c], src[d + c]};
            int sum = 0;
            for (int k = 0; k < 4; ++k) {
                if (taps[k] < lo) lo = taps[k];
                if (taps[k] > hi) hi = taps[k];
                sum += taps[k];
            }
            int headroom = lo < 255 - hi ? lo : 255 - hi;
            int value = center + (4 * center - sum) * headroom / (8 * 255);
            if (value < 0) value = 0;
            if (value > 255) value = 255;
            ren->cpu_xbr[i + c] = (uint8_t)value;
        }
        ren->cpu_xbr[i + 3u] = src[i + 3u];
    }
    return true;
}

struct compose_rect_job {
    uint8_t *dst;
    int32_t dw, sw, sh, scan_height;
    struct inq_rect_i32 rect;
    const uint8_t *src;
    bool linear, curve, scanlines, sharp, enhanced_gfx;
    uint8_t gfx_biome;
    int64_t x0, x1, y0;
};

static void compose_rect_band(int32_t by0, int32_t by1, void *opaque)
{
    const struct compose_rect_job *ctx = opaque;
    uint8_t *dst = ctx->dst;
    int32_t dw = ctx->dw, sw = ctx->sw, sh = ctx->sh;
    struct inq_rect_i32 rect = ctx->rect;
    const uint8_t *src = ctx->src;
    bool linear = ctx->linear, curve = ctx->curve, scanlines = ctx->scanlines;
    int64_t x0 = ctx->x0, x1 = ctx->x1;
    bool grade_menu = ctx->enhanced_gfx &&
        (ctx->gfx_biome == INQ_BIOME_NONE || ctx->gfx_biome > INQ_BIOME_ASH);
    for (int64_t y = ctx->y0 + by0; y < ctx->y0 + by1; ++y) for (int64_t x = x0; x < x1; ++x) {
        double u = ((double)(x - rect.x) + 0.5) / rect.w;
        double v = ((double)(y - rect.y) + 0.5) / rect.h;
        if (curve) {
            double nx = u - 0.5, ny = v - 0.5;
            double f = 1.0 + INQ_MONITOR_CURVE * (nx * nx + ny * ny);
            u = 0.5 + nx * f; v = 0.5 + ny * f;
        }
        if (u < 0.0 || u > 1.0 || v < 0.0 || v > 1.0) continue;
        double sx = u * sw - 0.5, sy = v * sh - 0.5;
        if (!linear) { sx = u * sw; sy = v * sh; }
        if (sx < 0.0) sx = 0.0;
        if (sy < 0.0) sy = 0.0;
        if (sx > sw - 1) sx = sw - 1;
        if (sy > sh - 1) sy = sh - 1;
        int32_t ix = (int32_t)sx, iy = (int32_t)sy;
        int32_t jx = ix + (ix + 1 < sw), jy = iy + (iy + 1 < sh);
        double fx = linear ? sx - ix : 0.0, fy = linear ? sy - iy : 0.0;
        if (ctx->sharp) {
            double scale_x = rect.w > (uint32_t)sw ? (double)rect.w / (double)sw : 1.0;
            double scale_y = rect.h > (uint32_t)sh ? (double)rect.h / (double)sh : 1.0;
            double edge_x = u * sw, edge_y = v * sh;
            double floor_x = floor(edge_x), floor_y = floor(edge_y);
            double frac_x = edge_x - floor_x, frac_y = edge_y - floor_y;
            double blend_x = fmin(frac_x * scale_x, 0.5) + fmax((frac_x - 1.0) * scale_x + 0.5, 0.0);
            double blend_y = fmin(frac_y * scale_y, 0.5) + fmax((frac_y - 1.0) * scale_y + 0.5, 0.0);
            double center_x = fmax(0.0, fmin((double)(sw - 1), floor_x + blend_x - 0.5));
            double center_y = fmax(0.0, fmin((double)(sh - 1), floor_y + blend_y - 0.5));
            ix = (int32_t)floor(center_x); iy = (int32_t)floor(center_y);
            jx = ix + (ix + 1 < sw); jy = iy + (iy + 1 < sh);
            fx = (double)(int32_t)((center_x - (double)ix) * 256.0 + 0.5) / 256.0;
            fy = (double)(int32_t)((center_y - (double)iy) * 256.0 + 0.5) / 256.0;
        }
        uint8_t *p = dst + ((size_t)y * (size_t)dw + (size_t)x) * 4u;
        float rgb[3];
        for (int c = 0; c < 3; ++c) {
            double a = src[((size_t)iy * (size_t)sw + (size_t)ix) * 4u + (size_t)c] * (1.0 - fx) +
                       src[((size_t)iy * (size_t)sw + (size_t)jx) * 4u + (size_t)c] * fx;
            double b = src[((size_t)jy * (size_t)sw + (size_t)ix) * 4u + (size_t)c] * (1.0 - fx) +
                       src[((size_t)jy * (size_t)sw + (size_t)jx) * 4u + (size_t)c] * fx;
            unsigned value = (unsigned)(a * (1.0 - fy) + b * fy + 0.5);
            rgb[c] = (float)((a * (1.0 - fy) + b * fy) / 255.0);
            p[c] = (uint8_t)(!ctx->enhanced_gfx && scanlines && (y & 1) ? value * 217u / 256u : value);
        }
        if (grade_menu) {
            for (int c = 0; c < 3; ++c)
                rgb[c] += 0.22f * (rgb[c] * rgb[c] * (3.0f - 2.0f * rgb[c]) - rgb[c]);
            float luma = 0.2126f * rgb[0] + 0.7152f * rgb[1] + 0.0722f * rgb[2];
            float chroma = fmaxf(rgb[0], fmaxf(rgb[1], rgb[2])) - fminf(rgb[0], fminf(rgb[1], rgb[2]));
            float vibrance = 0.16f * (1.0f - chroma);
            float ex = fabsf(2.0f * (float)u - 1.0f), ey = fabsf(2.0f * (float)v - 1.0f);
            float d = sqrtf(ex * ex + ey * ey);
            float t = fminf(1.0f, fmaxf(0.0f, (d - 0.45f) / 0.55f));
            t = t * t * (3.0f - 2.0f * t);
            float vig = 1.0f - 0.18f * t;
            for (int c = 0; c < 3; ++c)
                rgb[c] = (rgb[c] + vibrance * (rgb[c] - luma)) * vig;
        }
        if (grade_menu || (ctx->enhanced_gfx && scanlines)) {
            float scan = scanlines
                ? 1.0f - 0.16f * (0.5f - 0.5f * cosf((float)v * (float)ctx->scan_height * 6.2831853f))
                : 1.0f;
            int phase = (int)((x - rect.x) % 3);
            for (int c = 0; c < 3; ++c) {
                float value = rgb[c];
                if (scanlines) value *= 1.06f * scan * (phase == c ? 1.035f : 0.965f);
                p[c] = (uint8_t)(fminf(1.0f, fmaxf(0.0f, value)) * 255.0f + 0.5f);
            }
        }
        p[3] = 255u;
    }
}

static void compose_rect(uint8_t *dst, int32_t dw, int32_t dh, struct inq_rect_i32 rect,
                         const uint8_t *src, int32_t sw, int32_t sh, bool linear,
                         bool curve, bool scanlines, bool sharp, bool enhanced_gfx,
                         uint8_t gfx_biome, int32_t scan_height)
{
    if (!src || sw <= 0 || sh <= 0 || !rect.w || !rect.h) return;
    int64_t x0 = rect.x < 0 ? 0 : rect.x, y0 = rect.y < 0 ? 0 : rect.y;
    int64_t x1 = (int64_t)rect.x + rect.w, y1 = (int64_t)rect.y + rect.h;
    if (x1 > dw) x1 = dw;
    if (y1 > dh) y1 = dh;
    if (x0 >= x1 || y0 >= y1) return;
    struct compose_rect_job ctx = {
        dst, dw, sw, sh, scan_height, rect, src, linear, curve, scanlines, sharp,
        enhanced_gfx, gfx_biome, x0, x1, y0
    };
    if (y1 - y0 >= 128)
        inq_band_pool_run((int32_t)(y1 - y0), 64, compose_rect_band, &ctx);
    else
        compose_rect_band(0, (int32_t)(y1 - y0), &ctx);

}

static bool compose_presented_rgba(struct inq_renderer *ren, int32_t out_w, int32_t out_h,
                                   const struct inq_display_layout *layout, const uint8_t **out_buf)
{
    if (!reserve_pixels(&ren->cpu_out, &ren->cpu_out_cap, out_w, out_h)) return false;
    size_t pixels = (size_t)out_w * (size_t)out_h;
    memset(ren->cpu_out, 0, pixels * 4u);
    for (size_t i = 0; i < pixels; ++i) ren->cpu_out[i * 4u + 3u] = 255u;
    if (layout->borders_visible && ren->borders_visible) {
        compose_rect(ren->cpu_out, out_w, out_h, layout->left, ren->border_px[0],
                     ren->border_w[0], ren->border_h[0], true, false, false, false,
                     false, INQ_BIOME_NONE, 0);
        compose_rect(ren->cpu_out, out_w, out_h, layout->right, ren->border_px[1],
                     ren->border_w[1], ren->border_h[1], true, false, false, false,
                     false, INQ_BIOME_NONE, 0);
    }
    const uint8_t *src = ren->fb.rgba;
    int32_t w = (int32_t)ren->fb.w, h = (int32_t)ren->fb.h;
    if (ren->display_opts.filter == INQ_FILTER_XBR) {
        if (!prepare_xbr(ren)) return false;
        src = ren->cpu_xbr; w *= 2; h *= 2;
    } else if (ren->display_opts.filter == INQ_FILTER_HD) {
        if (!prepare_hd(ren)) return false;
        src = ren->cpu_xbr;
    }
    bool linear = ren->display_opts.filter == INQ_FILTER_LINEAR || ren->display_opts.filter == INQ_FILTER_XBR ||
                  ren->display_opts.filter == INQ_FILTER_HD;
    compose_rect(ren->cpu_out, out_w, out_h, layout->game, src, w, h, linear,
                 ren->display_opts.curved_screen, ren->display_opts.crt_scanlines,
                 ren->display_opts.filter == INQ_FILTER_HD, ren->display_opts.enhanced_gfx,
                 ren->last_gfx_biome, (int32_t)ren->fb.h);
    *out_buf = ren->cpu_out;
    return true;
}

static SDL_Rect sdl_rect(struct inq_rect_i32 r)
{
    SDL_Rect out = { r.x, r.y, (int)r.w, (int)r.h };
    return out;
}

bool inq_renderer_present(struct inq_renderer *ren, const struct inq_scene *scene)
{
    if (!ren) return false;
    struct inq_display_layout layout;
    if (!inq_renderer_get_layout(ren, &layout)) return false;
    if (ren->gl_pres) {
        inq_gl_present_set_borders(ren->gl_pres, ren->border_px[0], ren->border_w[0], ren->border_h[0],
                                   ren->border_px[1], ren->border_w[1], ren->border_h[1], ren->border_gen,
                                   layout.borders_visible && ren->borders_visible);
        inq_renderer_set_cursor_overlay(ren, ren->cursor_sprite, ren->cursor_x, ren->cursor_y,
                                        ren->cursor_visible);
        if (ren->gpu_scene_enabled &&
            inq_gl_present_draw_scene(ren->gl_pres, scene, (int32_t)ren->fb.w,
                                      (int32_t)ren->fb.h, &layout)) {
            ren->has_presented = true;
            ren->last_scene_gpu = true;
            ren->sw_fb_current = false;
            return true;
        }
    }
    ren->last_scene_gpu = false;
    if (!inq_renderer_sync_sw(ren, scene)) return false;
    if (ren->gl_pres) {
        return inq_gl_present_draw(ren->gl_pres, ren->fb.rgba, (int32_t)ren->fb.w, (int32_t)ren->fb.h, &layout);
    }
    if (ren->sdl_ren && ren->sdl_tex) {
        int out_w = 0, out_h = 0;
        if (SDL_GetRendererOutputSize(ren->sdl_ren, &out_w, &out_h) != 0 ||
            out_w <= 0 || out_h <= 0) {
            return false;
        }
        if (ren->display_opts.crt_scanlines || ren->display_opts.curved_screen ||
            ren->display_opts.filter == INQ_FILTER_HD || ren->display_opts.enhanced_gfx) {
            const uint8_t *pixels;
            if (!compose_presented_rgba(ren, out_w, out_h, &layout, &pixels) || out_w > INT32_MAX / 4) return false;
            if (!ren->sdl_out_tex || ren->sdl_out_w != out_w || ren->sdl_out_h != out_h) {
                if (ren->sdl_out_tex) SDL_DestroyTexture(ren->sdl_out_tex);
                set_scale_hint(INQ_FILTER_SHARP);
                ren->sdl_out_tex = SDL_CreateTexture(ren->sdl_ren, SDL_PIXELFORMAT_RGBA32,
                                                     SDL_TEXTUREACCESS_STREAMING, out_w, out_h);
                ren->sdl_out_w = out_w; ren->sdl_out_h = out_h;
            }
            if (!ren->sdl_out_tex || SDL_UpdateTexture(ren->sdl_out_tex, NULL, pixels, out_w * 4) != 0 ||
                SDL_RenderCopy(ren->sdl_ren, ren->sdl_out_tex, NULL, NULL) != 0) return false;
            SDL_RenderPresent(ren->sdl_ren);
            return true;
        }
        if (ren->sdl_tex_filter != ren->display_opts.filter) {
            set_scale_hint(ren->display_opts.filter);
            SDL_Texture *tex = SDL_CreateTexture(ren->sdl_ren, SDL_PIXELFORMAT_RGBA32,
                                                  SDL_TEXTUREACCESS_STREAMING, (int)ren->fb.w, (int)ren->fb.h);
            if (!tex) return false;
            SDL_DestroyTexture(ren->sdl_tex); ren->sdl_tex = tex;
            if (ren->sdl_xbr_tex) SDL_DestroyTexture(ren->sdl_xbr_tex);
            ren->sdl_xbr_tex = NULL;
            ren->sdl_tex_filter = ren->display_opts.filter;
        }
        SDL_Texture *game = ren->sdl_tex;
        const uint8_t *pixels = ren->fb.rgba;
        int pitch = (int)ren->fb.w * 4;
        if (ren->display_opts.filter == INQ_FILTER_XBR) {
            if (!prepare_xbr(ren)) return false;
            if (!ren->sdl_xbr_tex) {
                set_scale_hint(INQ_FILTER_XBR);
                ren->sdl_xbr_tex = SDL_CreateTexture(ren->sdl_ren, SDL_PIXELFORMAT_RGBA32,
                    SDL_TEXTUREACCESS_STREAMING, (int)ren->fb.w * 2, (int)ren->fb.h * 2);
            }
            game = ren->sdl_xbr_tex; pixels = ren->cpu_xbr; pitch *= 2;
        }
        if (!game || SDL_UpdateTexture(game, NULL, pixels, pitch) != 0) return false;
        SDL_SetRenderDrawColor(ren->sdl_ren, 0, 0, 0, 255);
        if (SDL_RenderClear(ren->sdl_ren) != 0) return false;
        if (layout.borders_visible && ren->borders_visible) {
            for (int i = 0; i < 2; ++i) {
                int32_t w = ren->border_w[i], h = ren->border_h[i];
                if (!ren->border_px[i] || w <= 0 || h <= 0 || w > INT32_MAX / 4) continue;
                if (!ren->sdl_side_tex[i] || ren->sdl_side_w[i] != w || ren->sdl_side_h[i] != h) {
                    if (ren->sdl_side_tex[i]) SDL_DestroyTexture(ren->sdl_side_tex[i]);
                    set_scale_hint(INQ_FILTER_LINEAR);
                    ren->sdl_side_tex[i] = SDL_CreateTexture(ren->sdl_ren, SDL_PIXELFORMAT_RGBA32,
                                                             SDL_TEXTUREACCESS_STREAMING, w, h);
                    ren->sdl_side_w[i] = w; ren->sdl_side_h[i] = h;
                }
                if (!ren->sdl_side_tex[i] || SDL_UpdateTexture(ren->sdl_side_tex[i], NULL, ren->border_px[i], w * 4) != 0) return false;
                SDL_Rect side = sdl_rect(i == 0 ? layout.left : layout.right);
                if (side.w > 0 && side.h > 0 && SDL_RenderCopy(ren->sdl_ren, ren->sdl_side_tex[i], NULL, &side) != 0) return false;
            }
            ren->sdl_side_gen = ren->border_gen;
        }
        SDL_Rect sr = sdl_rect(layout.game);
        if (SDL_RenderCopy(ren->sdl_ren, game, NULL, &sr) != 0) return false;
        SDL_RenderPresent(ren->sdl_ren);
    }
    return true;
}

uint64_t inq_renderer_last_digest(const struct inq_renderer *ren)
{
    return (ren && ren->has_presented && ren->sw_fb_current) ? inq_sw_fb_digest(&ren->fb) : 0u;
}

bool inq_render_cache_key(const char *vfs_path, bool luma_alpha,
                          char norm_out[INQ_FMT_PATH_MAX], size_t *len_out,
                          uint64_t *key_out)
{
    if (!vfs_path || !key_out)
        return false;

    char local_norm[INQ_FMT_PATH_MAX];
    char *norm = norm_out ? norm_out : local_norm;
    size_t len = 0u;
    for (; vfs_path[len] != '\0'; ++len) {
        if (len == INQ_FMT_PATH_MAX - 1u)
            return false;
        char ch = vfs_path[len];
        if (ch >= 'A' && ch <= 'Z')
            ch = (char)(ch + ('a' - 'A'));
        norm[len] = ch == '\\' ? '/' : ch;
    }
    if (len == 0u)
        return false;
    norm[len] = '\0';

    *key_out = inq_img_cache_key_norm(norm, len, luma_alpha);
    if (len_out)
        *len_out = len;
    return true;
}

enum inq_fmt_err inq_render_cache_load_vfs(struct inq_img_cache *cache,
                                           struct inq_vfs *vfs,
                                           const char *vfs_path,
                                           bool luma_alpha,
                                           struct inq_surface_view *out_view)
{
    if (!cache || !vfs || !vfs_path || !out_view)
        return INQ_FMT_ERR_INVALID_ARG;
    *out_view = (struct inq_surface_view){0};

    char norm[INQ_FMT_PATH_MAX];
    size_t len = 0u;
    uint64_t key = 0u;
    if (!inq_render_cache_key(vfs_path, luma_alpha, norm, &len, &key))
        return INQ_FMT_ERR_INVALID_ARG;

    return inq_render_cache_load_vfs_keyed(cache, vfs, norm, len, key, luma_alpha, out_view);
}

enum inq_fmt_err inq_render_cache_load_vfs_keyed(struct inq_img_cache *cache,
                                                 struct inq_vfs *vfs,
                                                 const char *norm_path, size_t norm_len,
                                                 uint64_t key, bool luma_alpha,
                                                 struct inq_surface_view *out_view)
{
    if (!cache || !vfs || !norm_path || !out_view)
        return INQ_FMT_ERR_INVALID_ARG;
    *out_view = (struct inq_surface_view){0};

    struct inq_img_info info;
    uint64_t cache_id = 0u;
    const uint8_t *px = inq_img_cache_get_id(cache, key, &info, &cache_id);
    if (!px) {
        uint8_t *raw = NULL;
        size_t raw_len = 0;
        if (inq_vfs_read_alloc(vfs, norm_path, &raw, &raw_len) != INQ_VFS_OK) {
            free(raw);
            return INQ_FMT_ERR_BAD_DATA;
        }

        bool bmp = (raw_len >= 2u && raw[0] == 'B' && raw[1] == 'M') ||
                   (norm_len >= 4u && strcmp(norm_path + norm_len - 4u, ".bmp") == 0);
        enum inq_fmt_err err = bmp
            ? inq_img_cache_put_bmp(cache, key, raw, raw_len, luma_alpha)
            : inq_img_cache_put_tga(cache, key, raw, raw_len);
        free(raw);
        if (err != INQ_FMT_OK)
            return err;

        px = inq_img_cache_get_id(cache, key, &info, &cache_id);
        if (!px)
            return INQ_FMT_ERR_OOM;
    }

    out_view->rgba = px;
    out_view->w = info.w;
    out_view->h = info.h;
    out_view->stride_bytes = info.w * 4u;
    out_view->cache_id = cache_id;
    return INQ_FMT_OK;
}

static bool write_rgba_ppm(const uint8_t *rgba, uint32_t w, uint32_t h, const char *path)
{
    if (!rgba || !w || !h || !path || !path[0] || w > SIZE_MAX / 4u / h)
        return false;

    size_t path_len = strlen(path);
    if (path_len > SIZE_MAX - 8u) return false;
    size_t tmp_size = path_len + 8u;
    char *tmp_path = malloc(tmp_size);
    if (!tmp_path) return false;

    size_t row_size = (size_t)w * 3u;
    uint8_t *row = malloc(row_size);
    if (!row) {
        free(tmp_path);
        return false;
    }
    snprintf(tmp_path, tmp_size, "%s.XXXXXX", path);
    int fd = mkstemp(tmp_path);
    if (fd < 0) {
        free(row);
        free(tmp_path);
        return false;
    }
    FILE *fp = fdopen(fd, "wb");
    if (!fp) {
        close(fd);
        unlink(tmp_path);
        free(row);
        free(tmp_path);
        return false;
    }

    bool ok = fprintf(fp, "P6\n%u %u\n255\n",
                      (unsigned)w, (unsigned)h) >= 0;
    const uint8_t *pixel = rgba;
    for (uint32_t y = 0u; ok && y < h; ++y) {
        for (size_t i = 0u; i < row_size; i += 3u, pixel += 4u) {
            row[i] = pixel[0];
            row[i + 1u] = pixel[1];
            row[i + 2u] = pixel[2];
        }
        ok = fwrite(row, 1u, row_size, fp) == row_size;
    }
    if (fflush(fp) != 0) ok = false;
    if (fclose(fp) != 0) ok = false;
    if (ok) ok = rename(tmp_path, path) == 0;
    if (!ok) unlink(tmp_path);
    free(row);
    free(tmp_path);
    return ok;
}

bool inq_sw_fb_write_ppm(const struct inq_sw_fb *fb, const char *path)
{
    if (!fb || !fb->h || fb->w > SIZE_MAX / 4u / fb->h ||
        fb->size_bytes < (size_t)fb->w * fb->h * 4u)
        return false;
    return write_rgba_ppm(fb->rgba, fb->w, fb->h, path);
}

bool inq_renderer_dump_ppm(const struct inq_renderer *ren, const char *path)
{
    return (ren && path && ren->has_presented && ren->sw_fb_current)
        ? inq_sw_fb_write_ppm(&ren->fb, path) : false;
}

static struct inq_rect_i32 scale_layout_rect(struct inq_rect_i32 r, int32_t src_w,
                                              int32_t src_h, int32_t dst_w,
                                              int32_t dst_h, bool min_one)
{
    if (r.w == 0u || r.h == 0u || src_w <= 0 || src_h <= 0 ||
        dst_w <= 0 || dst_h <= 0) return (struct inq_rect_i32){0};

    int64_t sx0 = r.x;
    int64_t sy0 = r.y;
    int64_t sx1 = (int64_t)r.x + (int64_t)r.w;
    int64_t sy1 = (int64_t)r.y + (int64_t)r.h;
    int64_t x0 = (sx0 * dst_w + src_w / 2) / src_w;
    int64_t x1 = (sx1 * dst_w + src_w / 2) / src_w;
    int64_t y0 = (sy0 * dst_h + src_h / 2) / src_h;
    int64_t y1 = (sy1 * dst_h + src_h / 2) / src_h;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > dst_w) x1 = dst_w;
    if (y1 > dst_h) y1 = dst_h;
    if (min_one) {
        if (x1 <= x0) {
            if (x0 >= dst_w) x0 = dst_w - 1;
            x1 = x0 + 1;
        }
        if (y1 <= y0) {
            if (y0 >= dst_h) y0 = dst_h - 1;
            y1 = y0 + 1;
        }
    }
    if (x1 <= x0 || y1 <= y0) return (struct inq_rect_i32){0};
    return (struct inq_rect_i32){(int32_t)x0, (int32_t)y0,
                                 (uint32_t)(x1 - x0), (uint32_t)(y1 - y0)};
}

static struct inq_display_layout scale_display_layout(const struct inq_display_layout *src,
                                                       int32_t dst_w, int32_t dst_h)
{
    struct inq_display_layout out = *src;
    out.window_w = out.drawable_w = dst_w;
    out.window_h = out.drawable_h = dst_h;
    out.game = scale_layout_rect(src->game, src->drawable_w, src->drawable_h, dst_w, dst_h, true);
    out.left = scale_layout_rect(src->left, src->drawable_w, src->drawable_h, dst_w, dst_h, false);
    out.right = scale_layout_rect(src->right, src->drawable_w, src->drawable_h, dst_w, dst_h, false);
    out.borders_visible = src->borders_visible &&
        ((out.left.w > 0u && out.left.h > 0u) || (out.right.w > 0u && out.right.h > 0u));
    return out;
}

bool inq_renderer_dump_presented_ppm(struct inq_renderer *ren, int32_t out_w,
                                     int32_t out_h, const char *path)
{
    if (!ren || !ren->has_presented || !path || !path[0]) return false;

    struct inq_display_layout layout = {0};
    inq_renderer_get_layout(ren, &layout);
    int32_t req_w = (out_w > 0) ? out_w : (layout.drawable_w > 0 ? layout.drawable_w : (int32_t)ren->fb.w);
    int32_t req_h = (out_h > 0) ? out_h : (layout.drawable_h > 0 ? layout.drawable_h : (int32_t)ren->fb.h);
    if (req_w <= 0 || req_h <= 0) return false;
    bool match_presented = (layout.drawable_w > 0 && layout.drawable_h > 0 &&
                            req_w == layout.drawable_w && req_h == layout.drawable_h);

    int32_t tw = req_w;
    int32_t th = req_h;
    if (tw > (int32_t)INQ_RENDER_MAX_DIM || th > (int32_t)INQ_RENDER_MAX_DIM) {
        int32_t max_dim = (tw > th) ? tw : th;
        tw = (int32_t)(((int64_t)tw * (int64_t)INQ_RENDER_MAX_DIM + max_dim / 2) / max_dim);
        th = (int32_t)(((int64_t)th * (int64_t)INQ_RENDER_MAX_DIM + max_dim / 2) / max_dim);
        if (tw < 1) tw = 1;
        if (th < 1) th = 1;
    }

    struct inq_display_layout dl =
        match_presented
            ? ((tw == layout.drawable_w && th == layout.drawable_h)
                   ? layout : scale_display_layout(&layout, tw, th))
            : inq_display_calc_layout(tw, th, tw, th,
                (int32_t)ren->fb.w, (int32_t)ren->fb.h, &ren->display_opts);
    /* GL readback uses capped dl directly so drawables above INQ_RENDER_MAX_DIM still dump via GPU. */
    if (ren->gl_pres && (match_presented || ren->last_scene_gpu)) {
        uint8_t *rgba = NULL;
        int32_t rw = 0, rh = 0;
        inq_gl_present_set_borders(ren->gl_pres, ren->border_px[0], ren->border_w[0],
                                   ren->border_h[0], ren->border_px[1], ren->border_w[1],
                                   ren->border_h[1], ren->border_gen,
                                   dl.borders_visible && ren->borders_visible);
        if (!ren->last_scene_gpu && !ren->sw_fb_current) return false;
        bool read_ok = ren->last_scene_gpu
            ? inq_gl_present_readback_last_rgba(ren->gl_pres, &dl, &rgba, &rw, &rh)
            : inq_gl_present_readback_rgba(ren->gl_pres, ren->fb.rgba, (int32_t)ren->fb.w,
                                           (int32_t)ren->fb.h, &dl, &rgba, &rw, &rh);
        if (read_ok && rw > 0 && rh > 0) {
            bool ok = write_rgba_ppm(rgba, (uint32_t)rw, (uint32_t)rh, path);
            free(rgba);
            return ok;
        }
        free(rgba);
        if (ren->last_scene_gpu) return false;
    }

    const uint8_t *buf = NULL;
    if (!ren->sw_fb_current) return false;
    if (!compose_presented_rgba(ren, tw, th, &dl, &buf)) return false;
    return write_rgba_ppm(buf, (uint32_t)tw, (uint32_t)th, path);
}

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

static int32_t bfi_atlas_coord(float uv, uint32_t extent)
{
    float coord = uv * (float)extent + 0.5f;
    return coord >= (float)extent ? (int32_t)extent : (int32_t)coord;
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

static int32_t bfi_layout_text(struct inq_scene *scene, uint8_t layer,
                               int32_t y_sort_key, const struct inq_bfi_font *font,
                               struct inq_surface_view atlas,
                               int32_t x, int32_t y, int32_t max_w,
                               int32_t min_y, int32_t max_y, const char *utf8_text,
                               struct inq_rgba8 color)
{
    if (!font || !utf8_text || utf8_text[0] == '\0') return y;
    int64_t line_h = font->line_gap > 0 ? font->line_gap :
                     (font->font_size > 0u ? (int64_t)font->font_size + 4 : 16);
    int64_t fallback = font->font_size > 0u ? (int64_t)(font->font_size / 3u + 2u) : 6;
    bool atlas_valid = scene && quad_sprite_valid(atlas);
    int64_t clip_l = (int64_t)x;
    int64_t clip_r = (int64_t)x + (int64_t)max_w;
    int64_t pen_x = x;
    int64_t pen_y = y;
    bool word_start = true;
    bool clipped = false;
    bool line_drawn = false;
    const char *p = utf8_text;
    while (*p) {
        uint32_t cp = bfi_decode_utf8(&p);
        if (cp == '\n') {
            pen_x = x;
            pen_y += line_h;
            line_drawn = false;
            word_start = true;
            if (pen_y > (int64_t)INT32_MAX - INT32_MIN) break;
            continue;
        }

        const struct inq_bfi_glyph *glyph = bfi_resolve_glyph(font, cp);
        bool whitespace = bfi_whitespace(cp);
        const struct inq_bfi_glyph *adv_glyph = glyph;
        if (whitespace && (!glyph || glyph->codepoint != cp)) {
            const struct inq_bfi_glyph *sp = inq_bfi_find_glyph(font, ' ');
            adv_glyph = (sp && sp->codepoint == ' ') ? sp : NULL;
        }
        int64_t advance = bfi_advance(adv_glyph, fallback);
        if (max_w > 0 && word_start && !whitespace && pen_x > x) {
            int64_t available = (int64_t)max_w - (pen_x - x);
            int64_t word_w = advance;
            const char *end = p;
            while (*end && word_w <= available) {
                uint32_t next = bfi_decode_utf8(&end);
                if (bfi_whitespace(next)) break;
                word_w += bfi_advance(bfi_resolve_glyph(font, next), fallback);
            }
            if (word_w > available) {
                pen_x = x;
                pen_y += line_h;
                line_drawn = false;
                if (pen_y > (int64_t)INT32_MAX - INT32_MIN) break;
            }
        }
        if (max_w > 0 && !whitespace && pen_x > x &&
            (pen_x - x) + advance > (int64_t)max_w) {
            pen_x = x;
            pen_y += line_h;
            line_drawn = false;
            if (pen_y > (int64_t)INT32_MAX - INT32_MIN) break;
        }
        if (max_y < INT32_MAX && !whitespace && pen_y + line_h > (int64_t)max_y) {
            clipped = true;
            break;
        }
        word_start = whitespace;

        if (!whitespace && atlas_valid && glyph && glyph->u1 >= 0.0f && glyph->v1 >= 0.0f &&
            glyph->u2 > glyph->u1 && glyph->v2 > glyph->v1) {
            int32_t sx = bfi_atlas_coord(glyph->u1, atlas.w);
            int32_t sy = bfi_atlas_coord(glyph->v1, atlas.h);
            int32_t sx2 = bfi_atlas_coord(glyph->u2, atlas.w);
            int32_t sy2 = bfi_atlas_coord(glyph->v2, atlas.h);
            int64_t dx = pen_x + glyph->width_a + glyph->rect_left;
            int64_t dy = pen_y + glyph->rect_top;
            if (sx2 > sx && sy2 > sy && dy >= INT32_MIN && dy <= INT32_MAX) {
                uint32_t sw = (uint32_t)(sx2 - sx);
                uint32_t sh = (uint32_t)(sy2 - sy);
                uint32_t dw = glyph->rect_right > glyph->rect_left ?
                    (uint32_t)((int64_t)glyph->rect_right - glyph->rect_left) : sw;
                uint32_t dh = glyph->rect_bottom > glyph->rect_top ?
                    (uint32_t)((int64_t)glyph->rect_bottom - glyph->rect_top) : sh;
                int64_t dx2 = dx + (int64_t)dw;
                int64_t cdx0 = max_w > 0 && dx < clip_l ? clip_l : dx;
                int64_t cdx1 = max_w > 0 && dx2 > clip_r ? clip_r : dx2;
                if (cdx1 <= cdx0 || cdx0 < INT32_MIN || cdx0 > INT32_MAX)
                    goto advance_glyph;
                int64_t dy2 = dy + (int64_t)dh;
                int64_t cdy0 = (min_y > INT32_MIN && dy < (int64_t)min_y) ? (int64_t)min_y : dy;
                int64_t cdy1 = (max_y < INT32_MAX && dy2 > (int64_t)max_y) ? (int64_t)max_y : dy2;
                if (cdy1 <= cdy0 || cdy0 < INT32_MIN || cdy0 > INT32_MAX) {
                    if (max_y < INT32_MAX && dy2 > (int64_t)max_y)
                        clipped = true;
                    goto advance_glyph;
                }
                uint32_t cdh = (uint32_t)(cdy1 - cdy0);
                bool clipped_y = (min_y > INT32_MIN && cdy0 > dy) ||
                                 (max_y < INT32_MAX && cdy1 < dy2);
                uint32_t cdw = (uint32_t)(cdx1 - cdx0);
                if (dx < INT32_MIN || dx > INT32_MAX) goto advance_glyph;
                bool clipped_x = max_w > 0 && (cdx0 > dx || cdx1 < dx2);
                if (scene->count >= INQ_SCENE_MAX_CMDS) {
                    scene->overflow_count++;
                } else {
                    scene->cmds[scene->count] = (struct inq_draw_cmd){
                        .kind = INQ_DRAW_SPRITE,
                        .blend = INQ_BLEND_ALPHA,
                        .layer = layer,
                        .y_sort_key = y_sort_key,
                        .submit_order = scene->count,
                        .dst = {.x = (int32_t)dx, .y = (int32_t)dy, .w = dw, .h = dh},
                        .src = {.x = sx, .y = sy, .w = sw, .h = sh},
                        .has_clip = (clipped_x || clipped_y),
                        .clip = (clipped_x || clipped_y)
                            ? (struct inq_rect_i32){.x = (int32_t)cdx0, .y = (int32_t)cdy0,
                                                    .w = cdw, .h = cdh}
                            : (struct inq_rect_i32){0},
                        .color = color,
                        .sprite = atlas
                    };
                    scene->count++;
                }
            }
        }
advance_glyph:
        line_drawn = true;
        /* Past this point even both minimum horizontal offsets cannot fit. */
        if (pen_x <= (int64_t)INT32_MAX - 2 * (int64_t)INT32_MIN)
            pen_x += advance;
    }
    int64_t next_y = (clipped && !line_drawn) ? pen_y : (pen_y + line_h);
    if (next_y < INT32_MIN) next_y = INT32_MIN;
    if (next_y > INT32_MAX) next_y = INT32_MAX;
    return (int32_t)next_y;
}

int32_t inq_render_draw_bfi_text_clipped(struct inq_scene *scene, uint8_t layer,
                                        int32_t y_sort_key,
                                        const struct inq_bfi_font *font,
                                        struct inq_surface_view atlas,
                                        int32_t x, int32_t y, int32_t max_w,
                                        int32_t max_y, const char *utf8_text,
                                        struct inq_rgba8 color)
{
    if (!scene) return y;
    return bfi_layout_text(scene, layer, y_sort_key, font, atlas, x, y,
                           max_w, INT32_MIN, max_y, utf8_text, color);
}

int32_t inq_render_draw_bfi_text_window(struct inq_scene *scene, uint8_t layer,
                                        int32_t y_sort_key,
                                        const struct inq_bfi_font *font,
                                        struct inq_surface_view atlas,
                                        int32_t x, int32_t y, int32_t max_w,
                                        int32_t min_y, int32_t max_y,
                                        const char *utf8_text,
                                        struct inq_rgba8 color)
{
    if (!scene) return y;
    return bfi_layout_text(scene, layer, y_sort_key, font, atlas, x, y,
                           max_w, min_y, max_y, utf8_text, color);
}

int32_t inq_render_measure_bfi_height(const struct inq_bfi_font *font,
                                      int32_t max_w, const char *utf8_text)
{
    return bfi_layout_text(NULL, 0u, 0, font, (struct inq_surface_view){0},
                           0, 0, max_w, INT32_MIN, INT32_MAX, utf8_text,
                           (struct inq_rgba8){0});
}

int32_t inq_render_draw_bfi_text(struct inq_scene *scene, uint8_t layer, int32_t y_sort_key,
                              const struct inq_bfi_font *font,
                              struct inq_surface_view atlas,
                              int32_t x, int32_t y, int32_t max_w,
                              const char *utf8_text, struct inq_rgba8 color)
{
    return inq_render_draw_bfi_text_clipped(scene, layer, y_sort_key, font, atlas, x, y, max_w, INT32_MAX, utf8_text, color);
}
