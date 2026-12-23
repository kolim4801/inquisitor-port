/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef INQ_GL_PRESENT_H
#define INQ_GL_PRESENT_H

#include "render/display_layout.h"

#include <SDL.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct inq_gl_presenter;
struct inq_scene;
struct inq_surface_view;

struct inq_gl_presenter *inq_gl_present_create(SDL_Window *win,
                                               const struct inq_display_opts *opts,
                                               bool vsync);
void inq_gl_present_destroy(struct inq_gl_presenter *gp);
void inq_gl_present_set_opts(struct inq_gl_presenter *gp,
                            const struct inq_display_opts *opts);
bool inq_gl_present_prepare_xbr(struct inq_gl_presenter *gp);
bool inq_gl_present_prepare_scene(struct inq_gl_presenter *gp);
size_t inq_gl_present_preupload_sprites(struct inq_gl_presenter *p,
                                        const struct inq_surface_view *sprites, size_t count);
bool inq_gl_present_is_xbr_gpu(const struct inq_gl_presenter *gp);
bool inq_gl_present_is_scene_gpu(const struct inq_gl_presenter *gp);
bool inq_gl_present_is_curve_active(const struct inq_gl_presenter *gp);
void inq_gl_present_set_borders(struct inq_gl_presenter *gp,
                               const uint8_t *left_rgba, int32_t lw, int32_t lh,
                               const uint8_t *right_rgba, int32_t rw, int32_t rh,
                               uint32_t gen, bool visible);
void inq_gl_present_set_cursor(struct inq_gl_presenter *gp,
                               const uint8_t *rgba, int32_t w, int32_t h,
                               uint64_t cache_id, int32_t x, int32_t y, bool visible);
bool inq_gl_present_draw(struct inq_gl_presenter *gp, const uint8_t *game_rgba,
                         int32_t gw, int32_t gh,
                         const struct inq_display_layout *layout);
bool inq_gl_present_draw_scene(struct inq_gl_presenter *gp, const struct inq_scene *scene,
                               int32_t gw, int32_t gh,
                               const struct inq_display_layout *layout);
bool inq_gl_present_redraw_cached(struct inq_gl_presenter *gp,
                                  const struct inq_display_layout *layout);
/* Returns a top-down, tightly packed RGBA8888 buffer for the caller to free. */
bool inq_gl_present_readback_rgba(struct inq_gl_presenter *gp,
                                  const uint8_t *game_rgba, int32_t gw, int32_t gh,
                                  const struct inq_display_layout *layout,
                                  uint8_t **out_rgba, int32_t *out_w, int32_t *out_h);
/* Returns a top-down, tightly packed RGBA8888 buffer for the caller to free. */
bool inq_gl_present_readback_last_rgba(struct inq_gl_presenter *gp,
                                       const struct inq_display_layout *layout,
                                       uint8_t **out_rgba, int32_t *out_w, int32_t *out_h);

#endif
