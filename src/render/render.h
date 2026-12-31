/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef INQ_RENDER_H
#define INQ_RENDER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "core/core.h"
#include "fmt/fmt_img.h"

struct inq_vfs;

/** Return the render module name. */
const char *inq_render_name(void);

/** Return the render API version. */
unsigned int inq_render_api_version(void);

#define INQ_RENDER_DEFAULT_W 800u
#define INQ_RENDER_DEFAULT_H 600u
#define INQ_RENDER_MAX_DIM 4096u
#define INQ_SCENE_MAX_CMDS 4096u

struct inq_rect_i32 {
    int32_t x;
    int32_t y;
    uint32_t w;
    uint32_t h;
};

struct inq_rgba8 {
    uint8_t r;
    uint8_t g;
    uint8_t b;
    uint8_t a;
};

struct inq_surface_view {
    const uint8_t *rgba;
    uint32_t w;
    uint32_t h;
    uint32_t stride_bytes;
    uint64_t cache_id; /* Zero for pixels without a cache identity. */
};

enum inq_draw_kind {
    INQ_DRAW_RECT = 0,
    INQ_DRAW_SPRITE = 1,
    INQ_DRAW_QUAD = 2
};

enum inq_blend_mode {
    INQ_BLEND_ALPHA = 0,
    INQ_BLEND_SHADOW_MUL = 1,
    INQ_BLEND_PREMUL = 2,
    INQ_BLEND_ADDITIVE = 3,
    INQ_BLEND_ADD_ONE = 4,
    INQ_BLEND_LIGHT_MUL = 5,
    INQ_BLEND_ADD_SRCCOLOR = 6,
    INQ_BLEND_COLORKEY = 7,
    INQ_BLEND_MODULATE = 8,
    INQ_BLEND_SCREEN = 9,
    INQ_BLEND_LIGHTMAP_ADD = 10
};

enum inq_gfx_biome {
    INQ_BIOME_NONE = 0,
    INQ_BIOME_DUNGEON = 1,
    INQ_BIOME_FOREST = 2,
    INQ_BIOME_RAIN = 3,
    INQ_BIOME_ASH = 4
};

struct inq_draw_cmd {
    enum inq_draw_kind kind;
    enum inq_blend_mode blend;
    uint8_t layer;
    bool flip_x;
    int32_t y_sort_key;
    uint32_t submit_order;
    struct inq_rect_i32 dst;
    float sub_x, sub_y;
    struct inq_rect_i32 src;
    bool has_clip;
    struct inq_rect_i32 clip;
    struct inq_rgba8 color;
    struct inq_surface_view sprite;
    int32_t quad[8];
    struct inq_rgba8 corner_color[4];
};

struct inq_scene {
    struct inq_rgba8 clear_color;
    bool world_subpan_active;
    float world_subpan_x;
    float world_subpan_y;
    struct inq_draw_cmd cmds[INQ_SCENE_MAX_CMDS];
    uint32_t count;
    uint32_t overflow_count;
    bool use_lightmap;
    bool lightmap_warm_tint;
    uint8_t gfx_biome;
    float gfx_time;
    uint8_t lightmap_ambient;
    bool has_player_light;
    int32_t player_light_x;
    int32_t player_light_y;
    float player_light_sub_x, player_light_sub_y;
    int32_t player_light_radius;
    uint8_t player_light_peak;
};

struct inq_sw_fb {
    uint32_t w;
    uint32_t h;
    uint8_t *rgba;
    size_t size_bytes;
};

struct inq_renderer;
struct inq_display_layout;

/** Compute centered aspect-fit rectangle for logical_w x logical_h in display_w x display_h. */
bool inq_render_calc_aspect_fit(uint32_t logical_w, uint32_t logical_h,
                                uint32_t display_w, uint32_t display_h,
                                struct inq_rect_i32 *out);

/** Initialize or reset a scene command list with clear_color. */
void inq_scene_init(struct inq_scene *s, struct inq_rgba8 clear_color);
void inq_scene_clear(struct inq_scene *s, struct inq_rgba8 clear_color);
void inq_scene_set_last_blend(struct inq_scene *s, enum inq_blend_mode blend);
void inq_scene_set_lightmap(struct inq_scene *s, uint8_t ambient,
                            bool has_player_light, int32_t px, int32_t py,
                            int32_t radius, uint8_t peak);
void inq_scene_apply_subpixel_range(struct inq_scene *s, uint32_t first, float dx, float dy);
void inq_scene_set_lightmap_subpixel(struct inq_scene *s, float dx, float dy);

/** Push a filled/alpha-blended rectangle command into the scene. */
bool inq_scene_push_rect(struct inq_scene *s, uint8_t layer, int32_t y_sort_key,
                         struct inq_rect_i32 dst, struct inq_rgba8 color);

/** Push an RGBA8888 sprite command (src w/h == 0 uses full surface). */
bool inq_scene_push_sprite(struct inq_scene *s, uint8_t layer, int32_t y_sort_key,
                           struct inq_surface_view sprite, struct inq_rect_i32 src,
                           struct inq_rect_i32 dst, struct inq_rgba8 tint, bool flip_x);

/** Deterministically stable-sort commands in place by (layer, y_sort_key, submit_order). */
void inq_scene_sort(struct inq_scene *s);

/** Allocate and zero-clear a bounded RGBA8888 software framebuffer. */
bool inq_sw_fb_create(struct inq_sw_fb *fb, uint32_t w, uint32_t h);
void inq_sw_fb_destroy(struct inq_sw_fb *fb);

/** Render scene into fb without mutating scene, using bit-exact C11 integer blending. */
bool inq_sw_fb_render_scene(struct inq_sw_fb *fb, const struct inq_scene *scene);

/** Compute canonical little-endian FNV-1a/64 digest of fb dimensions and pixels. */
uint64_t inq_sw_fb_digest(const struct inq_sw_fb *fb);

/** Hint SDL render vsync policy before creating a renderer (from d3dparams.ini). */
void inq_renderer_set_vsync_hint(bool enable);

/** Create GLES2 or software renderer with D-014 800x600 defaults and AUTO fallback. */
struct inq_renderer *inq_renderer_create(void *native_sdl_window,
                                         enum inq_renderer_backend requested,
                                         uint32_t logical_w, uint32_t logical_h);
void inq_renderer_destroy(struct inq_renderer *ren);
bool inq_renderer_resize(struct inq_renderer *ren, uint32_t logical_w, uint32_t logical_h);
enum inq_renderer_backend inq_renderer_active_backend(const struct inq_renderer *ren);
bool inq_renderer_present(struct inq_renderer *ren, const struct inq_scene *scene);
void inq_renderer_set_gpu_scene(struct inq_renderer *ren, bool enable);
bool inq_renderer_is_gpu_scene_active(const struct inq_renderer *ren);
size_t inq_renderer_preupload_sprites(struct inq_renderer *ren,
                                      const struct inq_surface_view *sprites, size_t count);
/* Update the software framebuffer so its digest is available after a GPU-scene present. */
bool inq_renderer_sync_sw(struct inq_renderer *ren, const struct inq_scene *scene);
void inq_renderer_set_cursor_overlay(struct inq_renderer *ren, struct inq_surface_view sprite,
                                     int32_t x, int32_t y, bool visible);
bool inq_renderer_present_cursor_only(struct inq_renderer *ren);
/* Returns 0 after a GPU-scene present until inq_renderer_sync_sw updates the framebuffer. */
uint64_t inq_renderer_last_digest(const struct inq_renderer *ren);
void inq_renderer_set_display_opts(struct inq_renderer *ren, const struct inq_display_opts *opts);
void inq_renderer_get_display_opts(const struct inq_renderer *ren, struct inq_display_opts *out);
bool inq_renderer_get_layout(const struct inq_renderer *ren, struct inq_display_layout *out);
void inq_renderer_set_side_borders(struct inq_renderer *ren, const uint8_t *left_rgba,
                                   int32_t lw, int32_t lh, const uint8_t *right_rgba,
                                   int32_t rw, int32_t rh, uint32_t gen, bool visible);
bool inq_renderer_is_curve_active(const struct inq_renderer *ren);
bool inq_renderer_is_xbr_gpu_active(const struct inq_renderer *ren);
bool inq_renderer_dump_presented_ppm(struct inq_renderer *ren, int32_t out_w,
                                     int32_t out_h, const char *path);

/** Normalize a VFS path and compute the image-cache key used by inq_render_cache_load_vfs. */
bool inq_render_cache_key(const char *vfs_path, bool luma_alpha,
                          char norm_out[INQ_FMT_PATH_MAX], size_t *len_out,
                          uint64_t *key_out);

enum inq_fmt_err inq_render_cache_load_vfs_keyed(struct inq_img_cache *cache,
                                                 struct inq_vfs *vfs,
                                                 const char *norm_path, size_t norm_len,
                                                 uint64_t key, bool luma_alpha,
                                                 struct inq_surface_view *out_view);

/** Load and decode a VFS TGA/BMP sprite into cache, populating a borrowed surface view. */
enum inq_fmt_err inq_render_cache_load_vfs(struct inq_img_cache *cache,
                                           struct inq_vfs *vfs,
                                           const char *vfs_path,
                                           bool luma_alpha,
                                           struct inq_surface_view *out_view);

/** Push a 4-corner textured quad (TL, TR, BL, BR screen coords) with optional per-corner RGBA tint. */
bool inq_scene_push_quad(struct inq_scene *s, uint8_t layer, int32_t y_sort_key,
                         struct inq_surface_view sprite, const int32_t quad_xy[8],
                         const struct inq_rgba8 corner_colors[4]);

/** Write RGBA8888 software framebuffer as binary P6 PPM RGB image. */
bool inq_sw_fb_write_ppm(const struct inq_sw_fb *fb, const char *path);

/** Write current software framebuffer as P6 PPM; call inq_renderer_sync_sw after a GPU-scene present. */
bool inq_renderer_dump_ppm(const struct inq_renderer *ren, const char *path);

struct inq_bfi_font;
const struct inq_bfi_font *inq_render_readable_dialogue_font(struct inq_surface_view *atlas);

/** Draw UTF-8 text using a parsed BFI font and luma-alpha atlas into scene (max_w <= 0 disables wrap). */
int32_t inq_render_draw_bfi_text(struct inq_scene *scene, uint8_t layer, int32_t y_sort_key,
                              const struct inq_bfi_font *font,
                              struct inq_surface_view atlas,
                              int32_t x, int32_t y, int32_t max_w,
                              const char *utf8_text, struct inq_rgba8 color);

int32_t inq_render_draw_bfi_text_clipped(struct inq_scene *scene, uint8_t layer,
                                        int32_t y_sort_key,
                                        const struct inq_bfi_font *font,
                                        struct inq_surface_view atlas,
                                        int32_t x, int32_t y, int32_t max_w,
                                        int32_t max_y, const char *utf8_text,
                                        struct inq_rgba8 color);

int32_t inq_render_draw_bfi_text_window(struct inq_scene *scene, uint8_t layer,
                                        int32_t y_sort_key,
                                        const struct inq_bfi_font *font,
                                        struct inq_surface_view atlas,
                                        int32_t x, int32_t y, int32_t max_w,
                                        int32_t min_y, int32_t max_y,
                                        const char *utf8_text,
                                        struct inq_rgba8 color);

int32_t inq_render_measure_bfi_height(const struct inq_bfi_font *font,
                                      int32_t max_w, const char *utf8_text);

#endif /* INQ_RENDER_H */
