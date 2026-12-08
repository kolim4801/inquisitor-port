/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "render.h"

#include <stdio.h>
#include "vfs/vfs.h"

#include <SDL.h>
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
    s->overflow_count = 0u;
    s->use_lightmap = false;
    s->lightmap_ambient = 0u;
    s->has_player_light = false;
    s->player_light_x = 0;
    s->player_light_y = 0;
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
    uint32_t n = s->count;
    for (uint32_t i = 0u; i < n; ++i) order[i] = (uint16_t)i;
    for (uint32_t width = 1u; width < n; width *= 2u) {
        for (uint32_t i = 0u; i < n; i += 2u * width) {
            uint32_t mid = (i + width < n) ? (i + width) : n;
            uint32_t end = (i + 2u * width < n) ? (i + 2u * width) : n;
            uint32_t l = i, r = mid, k = i;
            while (l < mid && r < end) {
                tmp[k++] = cmd_index_leq(s, order[l], order[r]) ? order[l++] : order[r++];
            }
            while (l < mid) tmp[k++] = order[l++];
            while (r < end) tmp[k++] = order[r++];
        }
        memcpy(order, tmp, (size_t)n * sizeof order[0]);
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

static void blend_pixel(uint8_t *dst, uint8_t sr, uint8_t sg, uint8_t sb, uint8_t sa)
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
    dst[0] = (uint8_t)(((uint32_t)sr * sa + (uint32_t)dst[0] * inv + 127u) / 255u);
    dst[1] = (uint8_t)(((uint32_t)sg * sa + (uint32_t)dst[1] * inv + 127u) / 255u);
    dst[2] = (uint8_t)(((uint32_t)sb * sa + (uint32_t)dst[2] * inv + 127u) / 255u);
    dst[3] = (uint8_t)((uint32_t)sa + ((uint32_t)dst[3] * inv + 127u) / 255u);
}

static void blend_pixel_mode(uint8_t *dst, uint8_t sr, uint8_t sg, uint8_t sb,
                             uint8_t sa, enum inq_blend_mode mode)
{
    const uint8_t src[4] = {sr, sg, sb, sa};
    switch (mode) {
    case INQ_BLEND_SHADOW_MUL:
        for (unsigned c = 0u; c < 3u; ++c) {
            uint32_t eff = ((uint32_t)src[c] * sa + 127u) / 255u;
            dst[c] = (uint8_t)(((uint32_t)dst[c] * (255u - eff) + 127u) / 255u);
        }
        break;
    case INQ_BLEND_PREMUL:
        /* 0x62 assets are authored premultiplied-alpha (including a == 0 additive glow texels); modulate_and_blend scales by tint_a when < 255. */
        for (unsigned c = 0u; c < 4u; ++c) {
            uint32_t value = src[c] + ((uint32_t)dst[c] * (255u - sa) + 127u) / 255u;
            dst[c] = (uint8_t)(value > 255u ? 255u : value);
        }
        break;
    case INQ_BLEND_ADDITIVE:
        for (unsigned c = 0u; c < 3u; ++c) {
            uint32_t value = dst[c] + ((uint32_t)src[c] * sa + 127u) / 255u;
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
            uint32_t value = (uint32_t)dst[c] + ((uint32_t)src[c] * dst[c] + 127u) / 255u;
            dst[c] = (uint8_t)(value > 255u ? 255u : value);
        }
        break;
    case INQ_BLEND_ADD_SRCCOLOR:
        for (unsigned c = 0u; c < 3u; ++c) {
            uint32_t value = (uint32_t)dst[c] + ((uint32_t)src[c] * src[c] + 127u) / 255u;
            dst[c] = (uint8_t)(value > 255u ? 255u : value);
        }
        break;
    case INQ_BLEND_MODULATE:
        for (unsigned c = 0u; c < 3u; ++c)
            dst[c] = (uint8_t)(((uint32_t)src[c] * dst[c] + 127u) / 255u);
        break;
    case INQ_BLEND_SCREEN:
        for (unsigned c = 0u; c < 3u; ++c) {
            uint32_t inv = 255u - src[c];
            uint32_t value = (uint32_t)src[c] + ((uint32_t)dst[c] * inv + 127u) / 255u;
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
        r = (r * a + 127u) / 255u;
        g = (g * a + 127u) / 255u;
        b = (b * a + 127u) / 255u;
    }
    uint8_t tr = (uint8_t)(((uint32_t)sp[0] * r + 127u) / 255u);
    uint8_t tg = (uint8_t)(((uint32_t)sp[1] * g + 127u) / 255u);
    uint8_t tb = (uint8_t)(((uint32_t)sp[2] * b + 127u) / 255u);
    uint8_t ta = (uint8_t)(((uint32_t)sp[3] * a + 127u) / 255u);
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

struct quad_chan_step {
    int64_t step_q;
    uint64_t step_r;
    uint64_t cur_q;
    uint64_t cur_r;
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
    if (tint_a < 255u) add = (add * tint_a + 127u) / 255u;
    uint32_t v = (uint32_t)*cell + add;
    *cell = (uint8_t)(v > 255u ? 255u : v);
}

static uint8_t *create_scene_lightmap(const struct inq_sw_fb *fb, const struct inq_scene *scene)
{
    size_t lm_sz = (size_t)fb->w * (size_t)fb->h;
    uint8_t *lm = malloc(lm_sz);
    if (!lm) return NULL;
    memset(lm, scene->lightmap_ambient, lm_sz);
    if (scene->has_player_light && scene->player_light_radius > 0 && scene->player_light_peak > 0u) {
        int64_t r = scene->player_light_radius > 2048 ? 2048 : scene->player_light_radius;
        uint64_t r2 = (uint64_t)r * (uint64_t)r;
        uint64_t r4 = r2 * r2;
        uint64_t half = r4 / 2u;
        int64_t px = scene->player_light_x;
        int64_t py = scene->player_light_y;
        int64_t x0 = px - r + 1; if (x0 < 0) x0 = 0;
        int64_t y0 = py - r + 1; if (y0 < 0) y0 = 0;
        int64_t x1 = px + r; if (x1 > (int64_t)fb->w) x1 = (int64_t)fb->w;
        int64_t y1 = py + r; if (y1 > (int64_t)fb->h) y1 = (int64_t)fb->h;
        for (int64_t y = y0; y < y1; ++y) {
            int64_t dy = y - py;
            uint64_t dy2 = (uint64_t)(dy * dy);
            size_t row = (size_t)y * (size_t)fb->w;
            for (int64_t x = x0; x < x1; ++x) {
                int64_t dx = x - px;
                uint64_t d2 = (uint64_t)(dx * dx) + dy2;
                if (d2 < r2) {
                    uint64_t t = r2 - d2;
                    uint64_t add = (t * t * (uint64_t)scene->player_light_peak + half) / r4;
                    uint32_t v = (uint32_t)lm[row + (size_t)x] + (uint32_t)add;
                    lm[row + (size_t)x] = (uint8_t)(v > 255u ? 255u : v);
                }
            }
        }
    }
    return lm;
}

static void apply_scene_lightmap(struct inq_sw_fb *fb, const uint8_t *lm)
{
    size_t count = (size_t)fb->w * (size_t)fb->h;
    for (size_t i = 0u; i < count; ++i) {
        uint32_t l = lm[i];
        if (l < 255u) {
            uint8_t *px = fb->rgba + i * 4u;
            px[0] = (uint8_t)(((uint32_t)px[0] * l + 127u) / 255u);
            px[1] = (uint8_t)(((uint32_t)px[1] * l + 127u) / 255u);
            px[2] = (uint8_t)(((uint32_t)px[2] * l + 127u) / 255u);
        }
    }
}

bool inq_sw_fb_render_scene(struct inq_sw_fb *fb, const struct inq_scene *scene)
{
    if (!fb || !fb->rgba || fb->w == 0u || fb->h == 0u ||
        fb->w > INQ_RENDER_MAX_DIM || fb->h > INQ_RENDER_MAX_DIM || !scene ||
        scene->count > INQ_SCENE_MAX_CMDS) {
        return false;
    }
    size_t req = (size_t)fb->w * (size_t)fb->h * 4u;
    if (fb->size_bytes < req) return false;

    const struct inq_rgba8 cc = scene->clear_color;
    for (size_t i = 0u; i < req; i += 4u) {
        fb->rgba[i + 0u] = cc.r;
        fb->rgba[i + 1u] = cc.g;
        fb->rgba[i + 2u] = cc.b;
        fb->rgba[i + 3u] = cc.a;
    }

    uint16_t order[INQ_SCENE_MAX_CMDS];
    build_sorted_order(scene, order);
    size_t fb_stride = (size_t)fb->w * 4u;

    uint8_t *lightmap = scene->use_lightmap ? create_scene_lightmap(fb, scene) : NULL;
    if (scene->use_lightmap && !lightmap) return false;
    bool lightmap_applied = false;

    for (uint32_t k = 0u; k < scene->count; ++k) {
        const struct inq_draw_cmd *cmd = &scene->cmds[order[k]];
        if (lightmap && !lightmap_applied && cmd->layer >= 2u) {
            apply_scene_lightmap(fb, lightmap);
            lightmap_applied = true;
        }
        if (cmd->blend == INQ_BLEND_LIGHTMAP_ADD && (!lightmap || lightmap_applied)) continue;
        if (cmd->kind == INQ_DRAW_QUAD) {
            static const unsigned corners[2][3] = {{0u, 1u, 2u}, {1u, 2u, 3u}};
            if (!quad_sprite_valid(cmd->sprite)) { free(lightmap); return false; }
            int64_t qmin_x, qmax_x, qmin_y, qmax_y;
            quad_bounds(cmd->quad, &qmin_x, &qmax_x, &qmin_y, &qmax_y);
            int64_t cx0 = qmin_x < 0 ? 0 : qmin_x;
            int64_t cy0 = qmin_y < 0 ? 0 : qmin_y;
            int64_t cx1 = qmax_x + 1 > (int64_t)fb->w ? (int64_t)fb->w : qmax_x + 1;
            int64_t cy1 = qmax_y + 1 > (int64_t)fb->h ? (int64_t)fb->h : qmax_y + 1;
            apply_cmd_clip(cmd, &cx0, &cy0, &cx1, &cy1);
            if (cx0 >= cx1 || cy0 >= cy1) continue;

            uint32_t tex_w = cmd->sprite.w - 1u;
            uint32_t tex_h = cmd->sprite.h - 1u;
            if (qmax_x - qmin_x <= 65536 && qmax_y - qmin_y <= 65536) {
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
                const bool white_uniform = uniform_color &&
                    cmd->corner_color[0].r == 255u && cmd->corner_color[0].g == 255u &&
                    cmd->corner_color[0].b == 255u && cmd->corner_color[0].a == 255u;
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
                } tri_lin[2];
                for (unsigned t = 0u; t < 2u; ++t) {
                    const int32_t *p0 = &cmd->quad[2u * corners[t][0]];
                    const int32_t *p1 = &cmd->quad[2u * corners[t][1]];
                    const int32_t *p2 = &cmd->quad[2u * corners[t][2]];
                    int64_t area = ((int64_t)p1[0] - p0[0]) * ((int64_t)p2[1] - p0[1]) -
                                   ((int64_t)p1[1] - p0[1]) * ((int64_t)p2[0] - p0[0]);
                    tri_lin[t].active = (area != 0);
                    if (!tri_lin[t].active) continue;
                    int64_t sign = (area < 0) ? -1 : 1;
                    uint64_t denom = (uint64_t)(area * sign);
                    tri_lin[t].denom = denom;
                    tri_lin[t].half_d = denom / 2u;
                    for (unsigned i = 0u; i < 3u; ++i) {
                        const int32_t *a = &cmd->quad[2u * corners[t][(i + 1u) % 3u]];
                        const int32_t *b = &cmd->quad[2u * corners[t][(i + 2u) % 3u]];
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
                        const struct inq_rgba8 *ca = &cmd->corner_color[corners[t][0]];
                        const struct inq_rgba8 *cb = &cmd->corner_color[corners[t][1]];
                        const struct inq_rgba8 *cc = &cmd->corner_color[corners[t][2]];
                        const int64_t dw0 = -tri_lin[t].dy[0];
                        const int64_t dw1 = -tri_lin[t].dy[1];
                        const int64_t dw2 = -tri_lin[t].dy[2];
                        chan_step_init(&tri_lin[t].col[0], dw0 * ca->r + dw1 * cb->r + dw2 * cc->r, denom);
                        chan_step_init(&tri_lin[t].col[1], dw0 * ca->g + dw1 * cb->g + dw2 * cc->g, denom);
                        chan_step_init(&tri_lin[t].col[2], dw0 * ca->b + dw1 * cb->b + dw2 * cc->b, denom);
                        chan_step_init(&tri_lin[t].col[3], dw0 * ca->a + dw1 * cb->a + dw2 * cc->a, denom);
                    }
                }
                if (!tri_lin[0].active && !tri_lin[1].active) continue;
                for (int64_t py = cy0; py < cy1; ++py) {
                    uint8_t *row = fb->rgba + (size_t)py * fb_stride;
                    int64_t e0[3] = {tri_lin[0].row_e[0], tri_lin[0].row_e[1], tri_lin[0].row_e[2]};
                    int64_t e1[3] = {tri_lin[1].row_e[0], tri_lin[1].row_e[1], tri_lin[1].row_e[2]};
                    int64_t last_px[2] = {-2, -2};
                    for (int64_t px = cx0; px < cx1; ++px) {
                        unsigned tri;
                        if (tri_lin[0].active && e0[0] >= 0 && e0[1] >= 0 && e0[2] >= 0) {
                            tri = 0u;
                        } else if (tri_lin[1].active && e1[0] >= 0 && e1[1] >= 0 && e1[2] >= 0) {
                            tri = 1u;
                        } else {
                            for (unsigned i = 0u; i < 3u; ++i) {
                                e0[i] -= tri_lin[0].dy[i];
                                e1[i] -= tri_lin[1].dy[i];
                            }
                            continue;
                        }
                        struct quad_tri_linear *tl = &tri_lin[tri];
                        uint64_t denom = tl->denom;
                        uint32_t tx, ty, r, g, b, a;
                        if (px == last_px[tri] + 1) {
                            tx = chan_step_next(&tl->tx, denom);
                            ty = chan_step_next(&tl->ty, denom);
                            if (uniform_color) {
                                r = cmd->corner_color[0].r;
                                g = cmd->corner_color[0].g;
                                b = cmd->corner_color[0].b;
                                a = cmd->corner_color[0].a;
                            } else {
                                r = chan_step_next(&tl->col[0], denom);
                                g = chan_step_next(&tl->col[1], denom);
                                b = chan_step_next(&tl->col[2], denom);
                                a = chan_step_next(&tl->col[3], denom);
                            }
                        } else {
                            uint64_t half_d = tl->half_d;
                            uint64_t w0 = (uint64_t)(tri == 0u ? e0[0] : e1[0]);
                            uint64_t w1 = (uint64_t)(tri == 0u ? e0[1] : e1[1]);
                            uint64_t w2 = (uint64_t)(tri == 0u ? e0[2] : e1[2]);
                            uint64_t num_tx = (tri == 0u ? w1 : (w0 + w2)) * tex_w + half_d;
                            uint64_t num_ty = (tri == 0u ? w2 : (w1 + w2)) * tex_h + half_d;
                            tl->tx.cur_q = num_tx / denom;
                            tl->tx.cur_r = num_tx % denom;
                            tl->ty.cur_q = num_ty / denom;
                            tl->ty.cur_r = num_ty % denom;
                            tx = (uint32_t)tl->tx.cur_q;
                            ty = (uint32_t)tl->ty.cur_q;
                            if (uniform_color) {
                                r = cmd->corner_color[0].r;
                                g = cmd->corner_color[0].g;
                                b = cmd->corner_color[0].b;
                                a = cmd->corner_color[0].a;
                            } else {
                                const struct inq_rgba8 *ca = &cmd->corner_color[corners[tri][0]];
                                const struct inq_rgba8 *cb = &cmd->corner_color[corners[tri][1]];
                                const struct inq_rgba8 *cc = &cmd->corner_color[corners[tri][2]];
                                const uint64_t num_c[4] = {
                                    w0 * ca->r + w1 * cb->r + w2 * cc->r + half_d,
                                    w0 * ca->g + w1 * cb->g + w2 * cc->g + half_d,
                                    w0 * ca->b + w1 * cb->b + w2 * cc->b + half_d,
                                    w0 * ca->a + w1 * cb->a + w2 * cc->a + half_d
                                };
                                for (unsigned c = 0u; c < 4u; ++c) {
                                    tl->col[c].cur_q = num_c[c] / denom;
                                    tl->col[c].cur_r = num_c[c] % denom;
                                }
                                r = (uint32_t)tl->col[0].cur_q;
                                g = (uint32_t)tl->col[1].cur_q;
                                b = (uint32_t)tl->col[2].cur_q;
                                a = (uint32_t)tl->col[3].cur_q;
                            }
                        }
                        last_px[tri] = px;
                        if (tx > tex_w) tx = tex_w;
                        if (ty > tex_h) ty = tex_h;
                        const uint8_t *sp = cmd->sprite.rgba +
                            (size_t)ty * cmd->sprite.stride_bytes + (size_t)tx * 4u;
                        uint8_t *drow = row + (size_t)px * 4u;
                        if (cmd->blend == INQ_BLEND_LIGHTMAP_ADD) {
                            add_lightmap_texel(&lightmap[(size_t)py * fb->w + (size_t)px], sp[3], uniform_color ? (uint32_t)cmd->corner_color[0].a : a);
                        } else if (white_uniform) {
                            blend_white_texel(drow, sp, cmd->blend);
                        } else if (!(uniform_color && sp[3] == 0u &&
                                     (cmd->blend == INQ_BLEND_ALPHA ||
                                      cmd->blend == INQ_BLEND_COLORKEY ||
                                      cmd->blend == INQ_BLEND_SHADOW_MUL ||
                                      cmd->blend == INQ_BLEND_ADDITIVE))) {
                            modulate_and_blend(drow, sp, r, g, b, a, cmd->blend);
                        }
                        for (unsigned i = 0u; i < 3u; ++i) {
                            e0[i] -= tri_lin[0].dy[i];
                            e1[i] -= tri_lin[1].dy[i];
                        }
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
                    if (quad_weights(cmd->quad, corners[0], area[0], px, py, weight, &denom))
                        tri = 0u;
                    else if (quad_weights(cmd->quad, corners[1], area[1], px, py, weight, &denom))
                        tri = 1u;
                    else
                        continue;

                    uint32_t tx = quad_interpolate(weight, denom, tri == 0u ? 0u : tex_w, tri == 0u ? tex_w : 0u, tri == 0u ? 0u : tex_w);
                    uint32_t ty = quad_interpolate(weight, denom, 0u, tri == 0u ? 0u : tex_h, tex_h);
                    if (tx > tex_w) tx = tex_w;
                    if (ty > tex_h) ty = tex_h;
                    const uint8_t *sp = cmd->sprite.rgba +
                        (size_t)ty * cmd->sprite.stride_bytes + (size_t)tx * 4u;
                    const struct inq_rgba8 *ca = &cmd->corner_color[corners[tri][0]];
                    const struct inq_rgba8 *cb = &cmd->corner_color[corners[tri][1]];
                    const struct inq_rgba8 *cc = &cmd->corner_color[corners[tri][2]];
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
        if (cmd->dst.w == 0u || cmd->dst.h == 0u) continue;
        int64_t x0 = (int64_t)cmd->dst.x;
        int64_t y0 = (int64_t)cmd->dst.y;
        int64_t x1 = x0 + (int64_t)cmd->dst.w;
        int64_t y1 = y0 + (int64_t)cmd->dst.h;
        int64_t cx0 = (x0 < 0) ? 0 : x0;
        int64_t cy0 = (y0 < 0) ? 0 : y0;
        int64_t cx1 = (x1 > (int64_t)fb->w) ? (int64_t)fb->w : x1;
        int64_t cy1 = (y1 > (int64_t)fb->h) ? (int64_t)fb->h : y1;
        apply_cmd_clip(cmd, &cx0, &cy0, &cx1, &cy1);
        if (cx0 >= cx1 || cy0 >= cy1) continue;

        if (cmd->kind == INQ_DRAW_RECT) {
            static const uint8_t white_px[4] = {255u, 255u, 255u, 255u};
            for (int64_t py = cy0; py < cy1; ++py) {
                uint8_t *row = fb->rgba + (size_t)py * fb_stride + (size_t)cx0 * 4u;
                for (int64_t px = cx0; px < cx1; ++px) {
                    modulate_and_blend(row, white_px, cmd->color.r, cmd->color.g,
                                       cmd->color.b, cmd->color.a, cmd->blend);
                    row += 4u;
                }
            }
        } else if (cmd->kind == INQ_DRAW_SPRITE) {
            struct inq_rect_i32 src;
            if (!resolve_sprite_src(&cmd->sprite, &cmd->src, &src))
                { free(lightmap); return false; }
            if (src.w == cmd->dst.w && src.h == cmd->dst.h) {
                const bool white_tint = cmd->color.r == 255u && cmd->color.g == 255u &&
                                        cmd->color.b == 255u && cmd->color.a == 255u;
                const size_t rx0 = (size_t)(cx0 - x0);
                const size_t px_count = (size_t)(cx1 - cx0);
                const size_t start_sx = cmd->flip_x
                    ? ((size_t)src.x + (size_t)(src.w - 1u) - rx0)
                    : ((size_t)src.x + rx0);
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
                for (int64_t py = cy0; py < cy1; ++py) {
                    uint64_t ry = (uint64_t)(py - y0);
                    uint32_t ty = (uint32_t)src.y +
                                  (uint32_t)((ry * (uint64_t)src.h) / (uint64_t)cmd->dst.h);
                    const uint8_t *srow = cmd->sprite.rgba +
                                          (size_t)ty * (size_t)cmd->sprite.stride_bytes;
                    uint8_t *drow = fb->rgba + (size_t)py * fb_stride + (size_t)cx0 * 4u;
                    for (int64_t px = cx0; px < cx1; ++px) {
                        uint64_t rx = (uint64_t)(px - x0);
                        uint64_t sx_off = (rx * (uint64_t)src.w) / (uint64_t)cmd->dst.w;
                        if (cmd->flip_x) sx_off = (uint64_t)(src.w - 1u) - sx_off;
                        const uint8_t *sp = srow + (size_t)((uint32_t)src.x + (uint32_t)sx_off) * 4u;
                        if (cmd->blend == INQ_BLEND_LIGHTMAP_ADD) {
                            add_lightmap_texel(&lightmap[(size_t)py * (size_t)fb->w + (size_t)px], sp[3], cmd->color.a);
                        } else {
                            modulate_and_blend(drow, sp, cmd->color.r, cmd->color.g, cmd->color.b, cmd->color.a, cmd->blend);
                        }
                        drow += 4u;
                    }
                }
            }
        } else {
            { free(lightmap); return false; }
        }
    }
    if (lightmap && !lightmap_applied) apply_scene_lightmap(fb, lightmap);
    free(lightmap);
    return true;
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
    SDL_Renderer *sdl_ren;
    SDL_Texture *sdl_tex;
    bool has_presented;
};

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
    if (!inq_sw_fb_create(&ren->fb, lw, lh)) {
        free(ren);
        return NULL;
    }

    SDL_Window *win = (SDL_Window *)native_sdl_window;
    if (requested == INQ_RENDER_GLES2) {
        int gles_idx = find_render_driver_index("opengles2");
        if (!win || gles_idx < 0 ||
            !create_sdl_presenter(win, gles_idx, SDL_RENDERER_ACCELERATED,
                                  "opengles2", lw, lh, &ren->sdl_ren, &ren->sdl_tex)) {
            inq_sw_fb_destroy(&ren->fb);
            free(ren);
            return NULL;
        }
        ren->active = INQ_RENDER_GLES2;
        return ren;
    }

    if (requested == INQ_RENDER_AUTO && win) {
        int gles_idx = find_render_driver_index("opengles2");
        if (gles_idx >= 0 &&
            create_sdl_presenter(win, gles_idx, SDL_RENDERER_ACCELERATED,
                                 "opengles2", lw, lh, &ren->sdl_ren, &ren->sdl_tex)) {
            ren->active = INQ_RENDER_GLES2;
            return ren;
        }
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
    ren->sdl_tex = tex;
    if (old_tex) SDL_DestroyTexture(old_tex);
    inq_sw_fb_destroy(&old_fb);
    ren->has_presented = false;
    return true;
}

enum inq_renderer_backend inq_renderer_active_backend(const struct inq_renderer *ren)
{
    return ren ? ren->active : INQ_RENDER_SOFTWARE;
}

bool inq_renderer_present(struct inq_renderer *ren, const struct inq_scene *scene)
{
    if (!ren || !inq_sw_fb_render_scene(&ren->fb, scene))
        return false;
    ren->has_presented = true;
    if (ren->sdl_ren && ren->sdl_tex) {
        int out_w = 0, out_h = 0;
        if (SDL_GetRendererOutputSize(ren->sdl_ren, &out_w, &out_h) != 0 ||
            out_w <= 0 || out_h <= 0) {
            return false;
        }
        struct inq_rect_i32 dst;
        if (!inq_render_calc_aspect_fit(ren->fb.w, ren->fb.h,
                                        (uint32_t)out_w, (uint32_t)out_h, &dst)) {
            return false;
        }
        if (SDL_UpdateTexture(ren->sdl_tex, NULL, ren->fb.rgba, (int)(ren->fb.w * 4u)) != 0)
            return false;
        SDL_Rect sr = { dst.x, dst.y, (int)dst.w, (int)dst.h };
        SDL_SetRenderDrawColor(ren->sdl_ren, 0, 0, 0, 255);
        if (SDL_RenderClear(ren->sdl_ren) != 0) return false;
        if (SDL_RenderCopy(ren->sdl_ren, ren->sdl_tex, NULL, &sr) != 0) return false;
        SDL_RenderPresent(ren->sdl_ren);
    }
    return true;
}

uint64_t inq_renderer_last_digest(const struct inq_renderer *ren)
{
    return (ren && ren->has_presented) ? inq_sw_fb_digest(&ren->fb) : 0u;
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

    struct inq_hash64 hash;
    inq_hash64_init(&hash);
    inq_hash64_bytes(&hash, norm, len);
    inq_hash64_u32_le(&hash, luma_alpha ? 1u : 0u);
    *key_out = inq_hash64_finish(&hash);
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

    struct inq_img_info info;
    const uint8_t *px = inq_img_cache_get(cache, key, &info);
    if (!px) {
        uint8_t *raw = NULL;
        size_t raw_len = 0;
        if (inq_vfs_read_alloc(vfs, norm, &raw, &raw_len) != INQ_VFS_OK) {
            free(raw);
            return INQ_FMT_ERR_BAD_DATA;
        }

        bool bmp = (raw_len >= 2u && raw[0] == 'B' && raw[1] == 'M') ||
                   (len >= 4u && strcmp(norm + len - 4u, ".bmp") == 0);
        enum inq_fmt_err err = bmp
            ? inq_img_cache_put_bmp(cache, key, raw, raw_len, luma_alpha)
            : inq_img_cache_put_tga(cache, key, raw, raw_len);
        free(raw);
        if (err != INQ_FMT_OK)
            return err;

        px = inq_img_cache_get(cache, key, &info);
        if (!px)
            return INQ_FMT_ERR_OOM;
    }

    out_view->rgba = px;
    out_view->w = info.w;
    out_view->h = info.h;
    out_view->stride_bytes = info.w * 4u;
    return INQ_FMT_OK;
}

bool inq_sw_fb_write_ppm(const struct inq_sw_fb *fb, const char *path)
{
    if (!fb || !fb->rgba || !fb->w || !fb->h || !path || !path[0] ||
        fb->w > SIZE_MAX / 4u / fb->h ||
        fb->size_bytes < (size_t)fb->w * fb->h * 4u)
        return false;

    size_t path_len = strlen(path);
    if (path_len > SIZE_MAX - 8u) return false;
    size_t tmp_size = path_len + 8u;
    char *tmp_path = malloc(tmp_size);
    if (!tmp_path) return false;

    size_t row_size = (size_t)fb->w * 3u;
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
                      (unsigned)fb->w, (unsigned)fb->h) >= 0;
    const uint8_t *pixel = fb->rgba;
    for (uint32_t y = 0u; ok && y < fb->h; ++y) {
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

bool inq_renderer_dump_ppm(const struct inq_renderer *ren, const char *path)
{
    return ren && path ? inq_sw_fb_write_ppm(&ren->fb, path) : false;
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
