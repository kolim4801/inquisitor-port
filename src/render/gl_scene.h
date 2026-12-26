/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef INQ_GL_SCENE_H
#define INQ_GL_SCENE_H
#include "render/render.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
struct inq_gl_scene;
struct inq_gl_scene *inq_gl_scene_create(void);
void inq_gl_scene_destroy(struct inq_gl_scene *gs);
size_t inq_gl_scene_preupload_sprites(struct inq_gl_scene *gs,
                                     const struct inq_surface_view *sprites, size_t count);
/* Renders scene into a top-down logical (gw x gh) FBO texture matching CPU fb.rgba layout.
 * Returns true and sets *out_tex to the GL texture handle on success; false triggers SW fallback. */
bool inq_gl_scene_render(struct inq_gl_scene *gs, const struct inq_scene *scene,
                         int32_t gw, int32_t gh, uint32_t *out_tex);
bool inq_gl_scene_world_reused(const struct inq_gl_scene *gs);
bool inq_gl_scene_render_world_and_hud(struct inq_gl_scene *gs, const struct inq_scene *scene,
                                      int32_t gw, int32_t gh, bool allow_subpan, uint32_t *out_world_tex,
                                      int32_t *out_world_w, int32_t *out_world_h,
                                      uint32_t *out_hud_tex, bool *out_has_hud);
#endif
