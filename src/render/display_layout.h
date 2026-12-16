/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef INQ_DISPLAY_LAYOUT_H
#define INQ_DISPLAY_LAYOUT_H

#include "core/core.h"
#include "render/render.h"

#define INQ_MONITOR_CURVE 0.031

enum inq_display_region {
    INQ_REGION_OUTSIDE = 0,
    INQ_REGION_GAME,
    INQ_REGION_LEFT,
    INQ_REGION_RIGHT
};

struct inq_display_layout {
    int32_t window_w, window_h, drawable_w, drawable_h, game_w, game_h;
    struct inq_rect_i32 game, left, right;
    double monitor_curve;
    bool borders_visible;
};

struct inq_display_point {
    enum inq_display_region region;
    double x, y;
    double game_x, game_y;
};

struct inq_display_layout inq_display_calc_layout(
    int32_t win_w, int32_t win_h, int32_t draw_w, int32_t draw_h,
    int32_t game_w, int32_t game_h, const struct inq_display_opts *opts);

struct inq_display_point inq_display_hit_window(
    const struct inq_display_layout *layout, double x, double y);
struct inq_display_point inq_display_hit_normalized(
    const struct inq_display_layout *layout, double nx, double ny);
bool inq_display_game_to_window(const struct inq_display_layout *layout,
                                double game_x, double game_y,
                                int32_t *out_x, int32_t *out_y);

struct inq_side_presses { uint32_t separate, game; };

bool inq_display_mouse_deliver(struct inq_side_presses *held, unsigned button,
                               bool down, bool restrict_to_game,
                               enum inq_display_region region);

#endif
