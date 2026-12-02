/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef INQ_UI_WORLD_RENDER_H
#define INQ_UI_WORLD_RENDER_H

#include <stdbool.h>
#include <stdint.h>

struct inq_scene;
struct inq_world;

typedef void (*inq_world_overlay_fn)(struct inq_scene *scene, void *ctx);

int32_t inq_world_panel_tab_at(const struct inq_world *world,
                               uint32_t vw, uint32_t vh,
                               int32_t x, int32_t y);

void inq_world_render_scene(struct inq_scene *scene,
                            struct inq_world *world,
                            uint32_t vw, uint32_t vh,
                            int32_t cursor_x, int32_t cursor_y,
                            int32_t ui_screen, bool paused,
                            int32_t scroll_offset,
                            inq_world_overlay_fn overlay_fn,
                            void *overlay_ctx);

#endif
