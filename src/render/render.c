/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "render.h"
#include "vfs/vfs.h"

#include <SDL.h>
#include <stdlib.h>
#include <string.h>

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

    for (uint32_t k = 0u; k < scene->count; ++k) {
        const struct inq_draw_cmd *cmd = &scene->cmds[order[k]];
        if (cmd->dst.w == 0u || cmd->dst.h == 0u) continue;
        int64_t x0 = (int64_t)cmd->dst.x;
        int64_t y0 = (int64_t)cmd->dst.y;
        int64_t x1 = x0 + (int64_t)cmd->dst.w;
        int64_t y1 = y0 + (int64_t)cmd->dst.h;
        int64_t cx0 = (x0 < 0) ? 0 : x0;
        int64_t cy0 = (y0 < 0) ? 0 : y0;
        int64_t cx1 = (x1 > (int64_t)fb->w) ? (int64_t)fb->w : x1;
        int64_t cy1 = (y1 > (int64_t)fb->h) ? (int64_t)fb->h : y1;
        if (cx0 >= cx1 || cy0 >= cy1) continue;

        if (cmd->kind == INQ_DRAW_RECT) {
            if (cmd->color.a == 0u) continue;
            for (int64_t py = cy0; py < cy1; ++py) {
                uint8_t *row = fb->rgba + (size_t)py * fb_stride + (size_t)cx0 * 4u;
                for (int64_t px = cx0; px < cx1; ++px) {
                    blend_pixel(row, cmd->color.r, cmd->color.g, cmd->color.b, cmd->color.a);
                    row += 4u;
                }
            }
        } else if (cmd->kind == INQ_DRAW_SPRITE) {
            struct inq_rect_i32 src;
            if (!resolve_sprite_src(&cmd->sprite, &cmd->src, &src))
                return false;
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
                    uint8_t tr = (uint8_t)(((uint32_t)sp[0] * cmd->color.r + 127u) / 255u);
                    uint8_t tg = (uint8_t)(((uint32_t)sp[1] * cmd->color.g + 127u) / 255u);
                    uint8_t tb = (uint8_t)(((uint32_t)sp[2] * cmd->color.b + 127u) / 255u);
                    uint8_t ta = (uint8_t)(((uint32_t)sp[3] * cmd->color.a + 127u) / 255u);
                    blend_pixel(drow, tr, tg, tb, ta);
                    drow += 4u;
                }
            }
        } else {
            return false;
        }
    }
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
    uint64_t last_digest;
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

enum inq_renderer_backend inq_renderer_active_backend(const struct inq_renderer *ren)
{
    return ren ? ren->active : INQ_RENDER_SOFTWARE;
}

bool inq_renderer_present(struct inq_renderer *ren, const struct inq_scene *scene)
{
    if (!ren || !inq_sw_fb_render_scene(&ren->fb, scene))
        return false;
    ren->last_digest = inq_sw_fb_digest(&ren->fb);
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
    return ren ? ren->last_digest : 0u;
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
    size_t len = 0;
    for (; vfs_path[len] != '\0'; ++len) {
        if (len == sizeof norm - 1u)
            return INQ_FMT_ERR_INVALID_ARG;
        char ch = vfs_path[len];
        if (ch >= 'A' && ch <= 'Z')
            ch = (char)(ch + ('a' - 'A'));
        norm[len] = ch == '\\' ? '/' : ch;
    }
    if (len == 0)
        return INQ_FMT_ERR_INVALID_ARG;
    norm[len] = '\0';

    struct inq_hash64 hash;
    inq_hash64_init(&hash);
    inq_hash64_bytes(&hash, norm, len);
    inq_hash64_u32_le(&hash, luma_alpha ? 1u : 0u);
    uint64_t key = inq_hash64_finish(&hash);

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
