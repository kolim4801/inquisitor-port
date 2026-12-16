/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "render/display_layout.h"

#include <math.h>

struct inq_display_layout inq_display_calc_layout(
    int32_t win_w, int32_t win_h, int32_t draw_w, int32_t draw_h,
    int32_t game_w, int32_t game_h, const struct inq_display_opts *opts)
{
    struct inq_display_layout layout = {0};
    if (win_w <= 0 || win_h <= 0 || draw_w <= 0 || draw_h <= 0 ||
        game_w <= 0 || game_h <= 0)
        return layout;

    layout.window_w = win_w;
    layout.window_h = win_h;
    layout.drawable_w = draw_w;
    layout.drawable_h = draw_h;
    layout.game_w = game_w;
    layout.game_h = game_h;
    layout.monitor_curve = opts && opts->curved_screen ? INQ_MONITOR_CURVE : 0.0;

    const bool stretch = opts && opts->stretch_fill;
    int32_t gw = draw_w, gh = draw_h;
    if (!stretch) {
        const int32_t scale_x = draw_w / game_w, scale_y = draw_h / game_h;
        const int32_t k = scale_x < scale_y ? scale_x : scale_y;
        if (opts && opts->filter == INQ_FILTER_INTEGER && k >= 1) {
            gw = game_w * k;
            gh = game_h * k;
        } else if ((int64_t)draw_w * game_h > (int64_t)draw_h * game_w) {
            gw = (int32_t)(((int64_t)draw_h * game_w + game_h / 2) / game_h);
        } else {
            gh = (int32_t)(((int64_t)draw_w * game_h + game_w / 2) / game_w);
        }
        if (gw == 0)
            gw = 1;
        if (gh == 0)
            gh = 1;
    }

    const int32_t gx = (draw_w - gw) / 2, gy = (draw_h - gh) / 2;
    layout.game = (struct inq_rect_i32){gx, gy, (uint32_t)gw, (uint32_t)gh};
    const int32_t min_border = gh / 10 > 64 ? gh / 10 : 64;
    if ((!opts || opts->borders != INQ_BORDERS_OFF) && !stretch &&
        (int64_t)game_w * 3 == (int64_t)game_h * 4 && gx >= min_border) {
        const int32_t right_x = gx + gw;
        layout.borders_visible = true;
        layout.left = (struct inq_rect_i32){0, gy, (uint32_t)gx, (uint32_t)gh};
        layout.right = (struct inq_rect_i32){
            right_x, gy, (uint32_t)(draw_w - right_x), (uint32_t)gh
        };
    }
    return layout;
}

static bool contains(struct inq_rect_i32 rect, double x, double y)
{
    return x >= rect.x && x < (double)rect.x + rect.w &&
           y >= rect.y && y < (double)rect.y + rect.h;
}

static double clamp_game(double coord, int32_t extent)
{
    return fmin(fmax(coord, 0.0), extent - 1);
}

static void curve_to_source(const struct inq_display_layout *layout,
                            double *x, double *y)
{
    const double px = 2 * *x / layout->drawable_w - 1;
    const double py = 2 * *y / layout->drawable_h - 1;
    const double k = layout->monitor_curve;
    *x = (1 + px * (1 + k * py * py)) * layout->drawable_w / 2;
    *y = (1 + py * (1 + k * px * px)) * layout->drawable_h / 2;
}

static void source_to_curve(const struct inq_display_layout *layout,
                            double *x, double *y)
{
    const double sx = 2 * *x / layout->drawable_w - 1;
    const double sy = 2 * *y / layout->drawable_h - 1;
    const double k = layout->monitor_curve;
    double px = sx, py = sy;
    for (int step = 0; step < 6; ++step) {
        px = sx / (1 + k * py * py);
        py = sy / (1 + k * px * px);
    }
    *x = (1 + px) * layout->drawable_w / 2;
    *y = (1 + py) * layout->drawable_h / 2;
}

static bool valid_game(const struct inq_display_layout *layout)
{
    return layout && layout->drawable_w > 0 && layout->drawable_h > 0 &&
           layout->game_w > 0 && layout->game_h > 0 &&
           layout->game.w && layout->game.h;
}

static struct inq_display_point hit_drawable(const struct inq_display_layout *layout,
                                             double x, double y)
{
    struct inq_display_point point = {0};
    if (!valid_game(layout) || !isfinite(x) || !isfinite(y))
        return point;

    if (layout->monitor_curve > 0)
        curve_to_source(layout, &x, &y);
    const struct inq_rect_i32 game = layout->game;
    point.game_x = clamp_game((x - game.x) * layout->game_w / game.w, layout->game_w);
    point.game_y = clamp_game((y - game.y) * layout->game_h / game.h, layout->game_h);
    if (contains(game, x, y)) {
        point.region = INQ_REGION_GAME;
        point.x = point.game_x;
        point.y = point.game_y;
    } else if (layout->borders_visible && contains(layout->left, x, y)) {
        point.region = INQ_REGION_LEFT;
        point.x = x - layout->left.x;
        point.y = y - layout->left.y;
    } else if (layout->borders_visible && contains(layout->right, x, y)) {
        point.region = INQ_REGION_RIGHT;
        point.x = x - layout->right.x;
        point.y = y - layout->right.y;
    }
    return point;
}

struct inq_display_point inq_display_hit_window(
    const struct inq_display_layout *layout, double x, double y)
{
    if (!layout || layout->window_w <= 0 || layout->window_h <= 0)
        return (struct inq_display_point){0};
    return hit_drawable(layout, x * layout->drawable_w / layout->window_w,
                        y * layout->drawable_h / layout->window_h);
}

struct inq_display_point inq_display_hit_normalized(
    const struct inq_display_layout *layout, double nx, double ny)
{
    if (!layout)
        return (struct inq_display_point){0};
    return hit_drawable(layout, nx * layout->drawable_w, ny * layout->drawable_h);
}

static int32_t source_axis_to_window(double coord, int32_t origin, uint32_t extent,
                                     int32_t logical, int32_t window, int32_t drawable)
{
    const double pixel = (double)extent / logical;
    const double scale = (double)drawable / window;
    int32_t pos = (int32_t)((origin + coord * extent / logical) * window / drawable);
    const double start = origin + (double)(int32_t)coord * extent / logical;
    if (pos * scale < start && ((double)pos + 1) * scale < start + pixel)
        ++pos;
    return pos;
}

bool inq_display_game_to_window(const struct inq_display_layout *layout,
                                double game_x, double game_y,
                                int32_t *out_x, int32_t *out_y)
{
    if (!valid_game(layout) || layout->window_w <= 0 || layout->window_h <= 0 ||
        !out_x || !out_y || !(game_x >= 0 && game_x < layout->game_w &&
                             game_y >= 0 && game_y < layout->game_h))
        return false;

    const struct inq_rect_i32 game = layout->game;
    if (layout->monitor_curve > 0) {
        double x = game.x + game_x * game.w / layout->game_w;
        double y = game.y + game_y * game.h / layout->game_h;
        source_to_curve(layout, &x, &y);
        *out_x = (int32_t)(x * layout->window_w / layout->drawable_w + 0.5);
        *out_y = (int32_t)(y * layout->window_h / layout->drawable_h + 0.5);
    } else {
        *out_x = source_axis_to_window(game_x, game.x, game.w, layout->game_w,
                                       layout->window_w, layout->drawable_w);
        *out_y = source_axis_to_window(game_y, game.y, game.h, layout->game_h,
                                       layout->window_h, layout->drawable_h);
    }
    return true;
}

bool inq_display_mouse_deliver(struct inq_side_presses *held, unsigned button,
                               bool down, bool restrict_to_game,
                               enum inq_display_region region)
{
    const bool deliver = !restrict_to_game || region == INQ_REGION_GAME;
    if (!held || button >= 32)
        return deliver;

    const uint32_t mask = UINT32_C(1) << button;
    const bool game = (held->game & mask) != 0;
    const bool separate = (held->separate & mask) != 0;
    if (down) {
        if (game || separate)
            return game;
        if (deliver)
            held->game |= mask;
        else
            held->separate |= mask;
        return deliver;
    }
    held->game &= ~mask;
    held->separate &= ~mask;
    return !separate && (game || deliver);
}
