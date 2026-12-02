/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "input/input.h"
#include "sim/sim.h"
#include "sim/world.h"

#define CHECK(cond)                                             \
    do {                                                        \
        if (!(cond)) {                                          \
            fprintf(stderr, "%s:%d: check failed: %s\n",        \
                    __FILE__, __LINE__, #cond);                 \
            return 1;                                           \
        }                                                       \
    } while (0)

static int test_world_portal_path(void)
{
    static const struct inq_mps_vert verts[] = {
        { 0, 0, 0u }, { 100, 0, 0u },
        { 100, 100, UINT32_C(0x80000001) }, { 0, 100, 0u },
        { 0, 100, UINT32_C(0x80000000) }, { 100, 100, 0u },
        { 200, 100, UINT32_C(0x80000002) }, { 300, 100, 0u },
        { 300, 200, 0u }, { 0, 200, 0u },
        { 200, 0, 0u }, { 300, 0, 0u },
        { 300, 100, UINT32_C(0x80000001) }, { 200, 100, 0u },
    };
    static const struct inq_mps_poly polys[] = {
        { .vert_start = 0u, .vert_count = 4u,
          .min_x = 0, .min_y = 0, .max_x = 100, .max_y = 100 },
        { .vert_start = 4u, .vert_count = 6u,
          .min_x = 0, .min_y = 100, .max_x = 300, .max_y = 200 },
        { .vert_start = 10u, .vert_count = 4u,
          .min_x = 200, .min_y = 0, .max_x = 300, .max_y = 100 },
    };
    struct inq_world *w = calloc(1u, sizeof *w);
    CHECK(w != NULL);
    struct inq_mps *mps = &w->level_mps;
    mps->poly_count = sizeof polys / sizeof polys[0];
    mps->vert_count = sizeof verts / sizeof verts[0];
    mps->polys = calloc(mps->poly_count, sizeof *mps->polys);
    mps->verts = calloc(mps->vert_count, sizeof *mps->verts);
    CHECK(mps->polys != NULL && mps->verts != NULL);
    memcpy(mps->polys, polys, sizeof polys);
    memcpy(mps->verts, verts, sizeof verts);

    w->has_level_mps = true;
    w->mps_has_portals = true;
    w->player_x = 50;
    w->player_y = 50;
    w->player_x_q16 = 50 * INT64_C(65536);
    w->player_y_q16 = 50 * INT64_C(65536);
    w->world_max_x = 400;
    w->world_max_y = 300;
    const struct inq_input_cmd move = { .kind = INQ_CMD_MOVE_TO, .x = 250, .y = 50 };
    CHECK(inq_world_apply_cmd(w, &move, 800u, 600u));
    CHECK(w->has_target && w->path_count >= 2u);
    for (unsigned tick = 0u; tick < 200u && w->has_target; ++tick) {
        inq_world_step(w, 800u, 600u);
        CHECK(inq_mps_point_walkable(mps, w->player_x, w->player_y, NULL));
    }
    CHECK(!w->has_target);
    CHECK(abs(w->player_x - 250) <= 6 && abs(w->player_y - 50) <= 6);
    inq_mps_free(mps);
    free(w);
    return 0;
}

static int check_world_mps_path(struct inq_mps mps,
                                int32_t sx, int32_t sy, int32_t gx, int32_t gy,
                                size_t min_waypoints, unsigned max_ticks, bool has_portals)
{
    struct inq_world *w = calloc(1u, sizeof *w);
    CHECK(w != NULL);
    w->level_mps = mps;
    w->has_level_mps = true;
    w->mps_has_portals = has_portals;
    w->player_x = sx;
    w->player_y = sy;
    w->player_x_q16 = (int64_t)sx * INT64_C(65536);
    w->player_y_q16 = (int64_t)sy * INT64_C(65536);
    w->world_max_x = 600;
    w->world_max_y = 600;
    const struct inq_input_cmd move = { .kind = INQ_CMD_MOVE_TO, .x = gx, .y = gy };
    CHECK(inq_world_apply_cmd(w, &move, 800u, 600u));
    CHECK(w->has_target && w->path_count >= min_waypoints);
    for (unsigned tick = 0u; tick < max_ticks && w->has_target; ++tick) {
        inq_world_step(w, 800u, 600u);
        CHECK(inq_mps_point_walkable(&mps, w->player_x, w->player_y, NULL));
    }
    CHECK(!w->has_target);
    CHECK(abs(w->player_x - gx) <= 6 && abs(w->player_y - gy) <= 6);
    free(w);
    return 0;
}

static int test_world_sloped_portal_path(void)
{
    struct inq_mps_vert verts[] = {
        { 0, 0, 0u }, { 10, 0, UINT32_C(0x80000001) },
        { 13, 1, 0u }, { 0, 10, 0u },
        { 10, 0, 0u }, { 20, 0, 0u }, { 20, 10, 0u },
        { 13, 1, UINT32_C(0x80000000) },
    };
    struct inq_mps_poly polys[] = {
        { .vert_start = 0u, .vert_count = 4u,
          .min_x = 0, .min_y = 0, .max_x = 13, .max_y = 10 },
        { .vert_start = 4u, .vert_count = 4u,
          .min_x = 10, .min_y = 0, .max_x = 20, .max_y = 10 },
    };
    struct inq_mps mps = {
        .verts = verts, .vert_count = sizeof verts / sizeof verts[0],
        .polys = polys, .poly_count = sizeof polys / sizeof polys[0],
    };
    return check_world_mps_path(mps, 5, 5, 17, 5, 1u, 40u, true);
}

static int test_world_large_concave_poly_path(void)
{
    static const struct inq_mps_vert corners[] = {
        { 0, 0, 0u }, { 100, 0, 0u }, { 100, 100, 0u },
        { 200, 100, 0u }, { 200, 200, 0u }, { 0, 200, 0u },
    };
    enum { EDGE_STEPS = 100, VERT_COUNT = 600 };
    struct inq_mps_vert *verts = malloc(VERT_COUNT * sizeof *verts);
    CHECK(verts != NULL);
    for (size_t i = 0u; i < sizeof corners / sizeof corners[0]; ++i) {
        const struct inq_mps_vert *a = &corners[i];
        const struct inq_mps_vert *b = &corners[(i + 1u) % (sizeof corners / sizeof corners[0])];
        for (int j = 0; j < EDGE_STEPS; ++j) {
            verts[i * EDGE_STEPS + (size_t)j] = (struct inq_mps_vert){
                a->x + (b->x - a->x) * j / EDGE_STEPS,
                a->y + (b->y - a->y) * j / EDGE_STEPS,
                0u,
            };
        }
    }
    struct inq_mps_poly poly = {
        .vert_start = 0u, .vert_count = VERT_COUNT,
        .min_x = 0, .min_y = 0, .max_x = 200, .max_y = 200,
    };
    struct inq_mps mps = {
        .verts = verts, .vert_count = VERT_COUNT,
        .polys = &poly, .poly_count = 1u,
    };
    int result = check_world_mps_path(mps, 50, 40, 150, 150, 2u, 200u, false);
    free(verts);
    return result;
}

static int test_world_concave_poly_path(void)
{
    struct inq_mps_vert verts[] = {
        { 0, 0, 0u }, { 100, 0, 0u }, { 100, 100, 0u },
        { 200, 100, 0u }, { 200, 200, 0u }, { 0, 200, 0u },
    };
    struct inq_mps_poly poly = {
        .vert_start = 0u, .vert_count = 6u,
        .min_x = 0, .min_y = 0, .max_x = 200, .max_y = 200,
    };
    struct inq_mps mps = {
        .verts = verts, .vert_count = sizeof verts / sizeof verts[0],
        .polys = &poly, .poly_count = 1u,
    };
    /* The (50, 50) diagonal is walkable through the corner at (100, 100). */
    CHECK(check_world_mps_path(mps, 50, 50, 150, 150, 1u, 200u, false) == 0);
    return check_world_mps_path(mps, 50, 40, 150, 150, 2u, 200u, false);
}

static int test_world_crossing_overlap_path(void)
{
    struct inq_mps_vert verts[] = {
        { 100, 0, 0u }, { 200, 0, 0u }, { 200, 600, 0u }, { 100, 600, 0u },
        { 0, 100, 0u }, { 600, 100, 0u }, { 600, 200, 0u }, { 0, 200, 0u },
    };
    struct inq_mps_poly polys[] = {
        { .vert_start = 0u, .vert_count = 4u,
          .min_x = 100, .min_y = 0, .max_x = 200, .max_y = 600 },
        { .vert_start = 4u, .vert_count = 4u,
          .min_x = 0, .min_y = 100, .max_x = 600, .max_y = 200 },
    };
    struct inq_mps mps = {
        .verts = verts, .vert_count = sizeof verts / sizeof verts[0],
        .polys = polys, .poly_count = sizeof polys / sizeof polys[0],
    };
    return check_world_mps_path(mps, 150, 500, 500, 150, 2u, 300u, false);
}

static int test_world_narrow_gap_path(void)
{
    struct inq_mps_vert verts[] = {
        { 0, 0, 0u }, { 10000, 0, 0u }, { 10000, 100, 0u }, { 0, 100, 0u },
        { 10001, 0, 0u }, { 20000, 0, 0u }, { 20000, 100, 0u }, { 10001, 100, 0u },
        { 9000, 100, 0u }, { 11000, 100, 0u }, { 11000, 200, 0u }, { 9000, 200, 0u },
    };
    struct inq_mps_poly polys[] = {
        { .vert_start = 0u, .vert_count = 4u,
          .min_x = 0, .min_y = 0, .max_x = 10000, .max_y = 100 },
        { .vert_start = 4u, .vert_count = 4u,
          .min_x = 10001, .min_y = 0, .max_x = 20000, .max_y = 100 },
        { .vert_start = 8u, .vert_count = 4u,
          .min_x = 9000, .min_y = 100, .max_x = 11000, .max_y = 200 },
    };
    struct inq_world *w = calloc(1u, sizeof *w);
    CHECK(w != NULL);
    w->level_mps = (struct inq_mps){
        .verts = verts, .vert_count = sizeof verts / sizeof verts[0],
        .polys = polys, .poly_count = sizeof polys / sizeof polys[0],
    };
    w->has_level_mps = true;
    w->mps_has_portals = false;
    w->player_x = 50;
    w->player_y = 50;
    w->world_max_x = 20000;
    w->world_max_y = 200;
    const struct inq_input_cmd move = { .kind = INQ_CMD_MOVE_TO, .x = 19950, .y = 50 };
    CHECK(inq_world_apply_cmd(w, &move, 800u, 600u));
    CHECK(w->has_target && w->path_count >= 2u && w->path[0].y >= 100);
    free(w);
    return 0;
}

static int test_world_shorter_step(void)
{
    struct inq_mps_vert verts[] = {
        { 0, 0, 0u }, { 1, 0, 0u }, { 11, 7, 0u }, { 10, 7, 0u },
    };
    struct inq_mps_poly poly = {
        .vert_start = 0u, .vert_count = 4u,
        .min_x = 0, .min_y = 0, .max_x = 11, .max_y = 7,
    };
    struct inq_world *w = calloc(1u, sizeof *w);
    CHECK(w != NULL);
    w->level_mps = (struct inq_mps){
        .verts = verts, .vert_count = sizeof verts / sizeof verts[0],
        .polys = &poly, .poly_count = 1u,
    };
    w->has_level_mps = true;
    w->world_max_x = 11;
    w->world_max_y = 7;

    CHECK(!inq_mps_point_walkable(&w->level_mps, 4, 3, NULL));
    CHECK(!inq_mps_point_walkable(&w->level_mps, 4, 0, NULL));
    CHECK(!inq_mps_point_walkable(&w->level_mps, 0, 3, NULL));
    const struct inq_input_cmd move = { .kind = INQ_CMD_MOVE_TO, .x = 11, .y = 7 };
    CHECK(inq_world_apply_cmd(w, &move, 800u, 600u));
    CHECK(w->has_target && w->path_count == 1u);
    inq_world_step(w, 800u, 600u);
    CHECK(w->player_x == 3 && w->player_y == 2 && w->has_target);
    for (unsigned tick = 0u; tick < 4u && w->has_target; ++tick) {
        inq_world_step(w, 800u, 600u);
        CHECK(inq_mps_point_walkable(&w->level_mps, w->player_x, w->player_y, NULL));
    }
    int32_t dx = move.x - w->player_x, dy = move.y - w->player_y;
    CHECK(!w->has_target && dx * dx + dy * dy <= 36);
    free(w);
    return 0;
}

static int test_world_closest_edge_snap(void)
{
    struct inq_mps_vert verts[] = {
        { 0, 0, 0u }, { 1000, 0, 0u }, { 1000, 1000, 0u }, { 0, 1000, 0u },
    };
    struct inq_mps_poly poly = {
        .vert_start = 0u, .vert_count = 4u,
        .min_x = 0, .min_y = 0, .max_x = 1000, .max_y = 1000,
    };
    struct inq_world *w = calloc(1u, sizeof *w);
    CHECK(w != NULL);
    w->level_mps = (struct inq_mps){
        .verts = verts, .vert_count = sizeof verts / sizeof verts[0],
        .polys = &poly, .poly_count = 1u,
    };
    w->has_level_mps = true;
    w->world_max_x = 1100;
    w->world_max_y = 1000;
    const struct inq_input_cmd move = { .kind = INQ_CMD_MOVE_TO, .x = 1005, .y = 200 };
    CHECK(inq_world_apply_cmd(w, &move, 800u, 600u));
    CHECK(w->has_target && w->target_x == 1000 && w->target_y == 200);
    free(w);
    return 0;
}

static int test_world_concave_portal_path(void)
{
    struct inq_mps_vert verts[] = {
        { 0, 0, 0u }, { 100, 0, 0u }, { 100, 100, 0u },
        { 200, 100, UINT32_C(0x80000001) }, { 200, 200, 0u }, { 0, 200, 0u },
        { 200, 100, 0u }, { 300, 100, 0u }, { 300, 200, 0u },
        { 200, 200, UINT32_C(0x80000000) },
    };
    struct inq_mps_poly polys[] = {
        { .vert_start = 0u, .vert_count = 6u,
          .min_x = 0, .min_y = 0, .max_x = 200, .max_y = 200 },
        { .vert_start = 6u, .vert_count = 4u,
          .min_x = 200, .min_y = 100, .max_x = 300, .max_y = 200 },
    };
    struct inq_mps mps = {
        .verts = verts, .vert_count = sizeof verts / sizeof verts[0],
        .polys = polys, .poly_count = sizeof polys / sizeof polys[0],
    };
    return check_world_mps_path(mps, 50, 40, 250, 150, 2u, 200u, true);
}

static int test_world_clamped_target_digest(void)
{
    struct inq_world *w = calloc(1u, sizeof *w);
    CHECK(w != NULL);
    w->world_max_x = 100;
    w->world_max_y = 100;
    const struct inq_input_cmd move = { .kind = INQ_CMD_MOVE_TO, .x = 500, .y = 500 };
    CHECK(inq_world_apply_cmd(w, &move, 800u, 600u));
    CHECK(w->has_target && w->target_x == 100 && w->target_y == 100);
    CHECK(w->path_count == 1u && w->path[0].x == 100 && w->path[0].y == 100);
    uint64_t digest = inq_world_digest(w);
    --w->path[0].x;
    CHECK(inq_world_digest(w) != digest);
    digest = inq_world_digest(w);
    ++w->anim_elapsed_ms;
    CHECK(inq_world_digest(w) != digest);
    free(w);
    return 0;
}

static int test_world_speed_isotropy(void)
{
    struct inq_world *iso = calloc(1u, sizeof *iso);
    CHECK(iso != NULL);
    iso->world_min_x = -1000;
    iso->world_min_y = -1000;
    iso->world_max_x = 1000;
    iso->world_max_y = 1000;
    struct inq_input_cmd move = { .kind = INQ_CMD_MOVE_DIR, .dx = 1, .dy = 0 };
    CHECK(inq_world_apply_cmd(iso, &move, 800u, 600u));
    for (unsigned tick = 0u; tick < 50u; ++tick)
        inq_world_step(iso, 800u, 600u);
    CHECK(iso->player_x == 250 && iso->player_y == 0);

    iso->player_x = 0;
    iso->player_y = 0;
    iso->player_x_q16 = 0;
    iso->player_y_q16 = 0;
    move.dy = 1;
    CHECK(inq_world_apply_cmd(iso, &move, 800u, 600u));
    for (unsigned tick = 0u; tick < 50u; ++tick)
        inq_world_step(iso, 800u, 600u);
    int64_t dist_sq = (int64_t)iso->player_x * iso->player_x +
                      (int64_t)iso->player_y * iso->player_y;
    CHECK(dist_sq >= 248 * 248 && dist_sq <= 252 * 252);
    free(iso);
    return 0;
}

static int test_world_npc_patrol_and_interact(void);
static int test_world_objects_items_and_scripts(void);
static int test_world_wall_blocks_interaction(void);
static int test_world_door_blocking_and_npc_pursuit(void);
static int test_world_hud_ui_actions_and_recursive_lookup(void);
static int test_world_gamedata_hillbrandt_and_transition(void);

int main(void)
{
    struct inq_tick_clock clk;
    inq_tick_clock_init(&clk);
    CHECK(clk.accum_sub_ns == 0u && clk.total_steps == 0u);
    CHECK(inq_tick_clock_advance(&clk, 0u) == 0u);

    /* 10 frames of 100 ms (1.000 s total) must advance exactly 30 steps. */
    uint32_t sum_steps = 0u;
    for (int i = 0; i < 10; ++i)
        sum_steps += inq_tick_clock_advance(&clk, UINT64_C(100000000));
    CHECK(sum_steps == 30u && clk.total_steps == 30u && clk.accum_sub_ns == 0u);

    /* A multi-second stall must clamp at 250 ms (7.5 steps -> 7 steps). */
    inq_tick_clock_init(&clk);
    CHECK(inq_tick_clock_advance(&clk, UINT64_C(5000000000)) == 7u);
    CHECK(clk.accum_sub_ns == INQ_SIM_SUBNS_PER_STEP / 2u);

    /* Exceeding 8 steps per frame must cap at 8 and drop excess backlog. */
    clk.accum_sub_ns = INQ_SIM_SUBNS_PER_STEP * 3u;
    CHECK(inq_tick_clock_advance(&clk, UINT64_C(250000000)) == INQ_SIM_MAX_STEPS_PER_FRAME);
    CHECK(clk.accum_sub_ns < INQ_SIM_SUBNS_PER_STEP);

    struct inq_sim_state st;
    inq_sim_init(&st, 42u);
    for (uint64_t t = 0u; t < 64u; ++t)
        inq_sim_step(&st);
    uint64_t d_loop = inq_sim_digest(&st);
    uint64_t d_replay = 0u, d_other = 0u, d_zero = 0u;
#define INQ_GOLDEN_SEED42_TICKS64 UINT64_C(0xaff922815d681503)
    CHECK(inq_sim_run_replay(42u, 64u, &d_replay) && d_loop == d_replay);
    CHECK(d_loop == INQ_GOLDEN_SEED42_TICKS64);
    CHECK(inq_sim_run_replay(43u, 64u, &d_other) && d_other != d_loop);
    CHECK(inq_sim_run_replay(42u, 0u, &d_zero) && d_zero != d_loop);
    struct inq_sim_state uncommanded;
    inq_sim_init(&uncommanded, 42);
    for (unsigned int tick = 0; tick < 64u; ++tick) {
        inq_sim_step(&uncommanded);
    }
    struct inq_sim_state commanded = uncommanded;
    int64_t wx = 0, wy = 0;
    int32_t vx = 0, vy = 0;
    inq_sim_viewport_to_world(0, 0, 800u, 600u, &wx, &wy);
    CHECK(wx == -INT64_C(1024) * INT64_C(65536) && wy == -INT64_C(1024) * INT64_C(65536));
    inq_sim_viewport_to_world(799, 599, 800u, 600u, &wx, &wy);
    CHECK(wx == INT64_C(1024) * INT64_C(65536) && wy == INT64_C(1024) * INT64_C(65536));
    inq_sim_world_to_viewport(wx, wy, 800u, 600u, &vx, &vy);
    CHECK(vx == 799 && vy == 599);
    inq_sim_viewport_to_world(600, 300, 800u, 600u, &wx, &wy);
    inq_sim_world_to_viewport(wx, wy, 800u, 600u, &vx, &vy);
    CHECK(vx == 600 && vy == 300);
    inq_sim_viewport_to_world(600, 300, 801u, 601u, &wx, &wy);
    CHECK(wx == INT64_C(512) * INT64_C(65536) && wy == 0);
    inq_sim_viewport_to_world(320, 240, 641u, 481u, &wx, &wy);
    CHECK(wx == 0 && wy == 0);
    inq_sim_world_to_viewport(wx, wy, 641u, 481u, &vx, &vy);
    CHECK(vx == 320 && vy == 240);
    inq_sim_viewport_to_world(0, 0, 1u, 1u, &wx, &wy);
    CHECK(wx == 0 && wy == 0);
    inq_sim_world_to_viewport(0, 0, 1u, 1u, &vx, &vy);
    CHECK(vx == 0 && vy == 0);
    inq_sim_world_to_viewport(INT64_C(1024) * INT64_C(65536),
                              INT64_C(1024) * INT64_C(65536),
                              UINT32_MAX, UINT32_MAX, &vx, &vy);
    CHECK(vx == INT32_MAX && vy == INT32_MAX);
    inq_sim_world_to_viewport(INT64_C(1024) * INT64_C(65536),
                              INT64_C(1024) * INT64_C(65536),
                              (uint32_t)INT32_MAX + 1u,
                              (uint32_t)INT32_MAX + 1u, &vx, &vy);
    CHECK(vx == INT32_MAX && vy == INT32_MAX);
    int64_t rtx = 0, rty = 0;
    inq_sim_viewport_to_world(INT32_MAX, INT32_MAX,
                              (uint32_t)INT32_MAX + 1u,
                              (uint32_t)INT32_MAX + 1u, &rtx, &rty);
    CHECK(rtx == INT64_C(1024) * INT64_C(65536) &&
          rty == INT64_C(1024) * INT64_C(65536));

    struct inq_input_cmd cmd = { .kind = INQ_CMD_NONE };
    CHECK(!inq_sim_apply_cmd(NULL, &cmd, 800u, 600u));
    CHECK(!inq_sim_apply_cmd(&commanded, NULL, 800u, 600u));

    uint64_t baseline = inq_sim_digest(&uncommanded);
    CHECK(!inq_sim_apply_cmd(&commanded, &cmd, 800u, 600u) && inq_sim_digest(&commanded) == baseline);
    cmd.kind = INQ_CMD_PAUSE_TOGGLE;
    CHECK(!inq_sim_apply_cmd(&commanded, &cmd, 800u, 600u) && inq_sim_digest(&commanded) == baseline);

    const struct inq_input_cmd commands[] = {
        { .kind = INQ_CMD_MOVE_TO, .x = 600, .y = 350 },
        { .kind = INQ_CMD_MOVE_DIR, .dx = 16384, .dy = -16384 },
        { .kind = INQ_CMD_STOP_HOLD },
        { .kind = INQ_CMD_PRIMARY_ACTION },
    };
    struct inq_sim_state replay = uncommanded;
    for (unsigned int i = 0; i < sizeof(commands) / sizeof(commands[0]); ++i) {
        uint64_t before = inq_sim_digest(&commanded);
        CHECK(inq_sim_apply_cmd(&commanded, &commands[i], 800u, 600u));
        CHECK(inq_sim_apply_cmd(&replay, &commands[i], 800u, 600u));
        uint64_t after = inq_sim_digest(&commanded);
        CHECK(after != baseline && after != before && after == inq_sim_digest(&replay));
        if (commands[i].kind == INQ_CMD_STOP_HOLD)
            CHECK(commanded.actors[0].vel_x == 0 && commanded.actors[0].vel_y == 0);
    }

    struct inq_sim_state homing = uncommanded;
    struct inq_input_cmd move_cmd = { .kind = INQ_CMD_MOVE_TO, .x = 799, .y = 599 };
    CHECK(inq_sim_apply_cmd(&homing, &move_cmd, 800u, 600u));
    CHECK(homing.actors[0].has_target &&
          homing.actors[0].target_x == INT64_C(1024) * INT64_C(65536) &&
          homing.actors[0].target_y == INT64_C(1024) * INT64_C(65536));
    for (unsigned int t = 0; t < 300u; ++t) inq_sim_step(&homing);
    CHECK(!homing.actors[0].has_target &&
          homing.actors[0].pos_x == INT64_C(1024) * INT64_C(65536) &&
          homing.actors[0].pos_y == INT64_C(1024) * INT64_C(65536) &&
          homing.actors[0].vel_x == 0 && homing.actors[0].vel_y == 0);
    for (unsigned int t = 0; t < 10u; ++t) inq_sim_step(&homing);
    CHECK(homing.actors[0].pos_x == INT64_C(1024) * INT64_C(65536) &&
          homing.actors[0].pos_y == INT64_C(1024) * INT64_C(65536));
    struct inq_sim_state manual = uncommanded;
    manual.actors[0].manual_control = true;
    CHECK(inq_sim_digest(&manual) != baseline);
    struct inq_sim_state manual_next = uncommanded;
    manual_next.actors[1].manual_control = true;
    CHECK(inq_sim_digest(&manual_next) != baseline &&
          inq_sim_digest(&manual_next) != inq_sim_digest(&manual));

    /* In-range enemy attack clears stale destination/velocity and triggers secondary knockback. */
    struct inq_sim_state fx = uncommanded;
    fx.actors[0].pos_x = fx.actors[4].pos_x - INT64_C(32) * INT64_C(65536);
    fx.actors[0].pos_y = fx.actors[4].pos_y;
    fx.actors[0].has_target = true;
    fx.actors[0].target_x = 0;
    fx.actors[0].target_y = 0;
    fx.actors[0].vel_x = INT64_C(65536);
    fx.actors[0].vel_y = INT64_C(65536);
    int32_t foe_vx = 0, foe_vy = 0;
    inq_sim_world_to_viewport(fx.actors[4].pos_x, fx.actors[4].pos_y, 800u, 600u, &foe_vx, &foe_vy);
    int32_t hp_before = fx.actors[4].hp;
    struct inq_input_cmd pa_cmd = { .kind = INQ_CMD_PRIMARY_ACTION, .x = foe_vx, .y = foe_vy };
    CHECK(inq_sim_apply_cmd(&fx, &pa_cmd, 800u, 600u));
    CHECK((fx.commanded_mask & 1u) != 0u && fx.actors[4].hp != hp_before && (fx.actors[0].flags & 4u) != 0u);
    CHECK(!fx.actors[0].has_target && fx.actors[0].vel_x == 0 && fx.actors[0].vel_y == 0);

    fx.actors[0].flags |= INQ_ACTOR_FLAG_SECONDARY_MISS;
    int32_t hp_sec_before = fx.actors[4].hp;
    struct inq_input_cmd sa_cmd = { .kind = INQ_CMD_SECONDARY_ACTION, .x = foe_vx, .y = foe_vy };
    CHECK(inq_sim_apply_cmd(&fx, &sa_cmd, 800u, 600u));
    CHECK((fx.commanded_mask & 2u) != 0u && fx.actors[4].hp != hp_sec_before &&
          (fx.actors[4].flags & 8u) != 0u &&
          (fx.actors[0].flags & INQ_ACTOR_FLAG_SECONDARY_MISS) == 0u);

    /* Out-of-reach enemy click must steer player on primary and no-op damage on secondary. */
    struct inq_sim_state far_foe = uncommanded;
    far_foe.actors[0].pos_x = -INT64_C(800) * INT64_C(65536);
    far_foe.actors[0].pos_y = 0;
    far_foe.actors[4].pos_x = INT64_C(800) * INT64_C(65536);
    far_foe.actors[4].pos_y = 0;
    for (uint32_t i = 5u; i < INQ_SIM_ACTOR_COUNT; ++i) {
        far_foe.actors[i].pos_x = INT64_C(900) * INT64_C(65536);
        far_foe.actors[i].pos_y = INT64_C(900) * INT64_C(65536);
    }
    int32_t ff_vx = 0, ff_vy = 0;
    inq_sim_world_to_viewport(far_foe.actors[4].pos_x, far_foe.actors[4].pos_y, 800u, 600u, &ff_vx, &ff_vy);
    int32_t ff_hp0 = far_foe.actors[4].hp;
    int64_t ff_vx0 = far_foe.actors[4].vel_x;
    int64_t ff_vy0 = far_foe.actors[4].vel_y;
    uint32_t ff_flags0 = far_foe.actors[4].flags;
    struct inq_input_cmd pa_far = { .kind = INQ_CMD_PRIMARY_ACTION, .x = ff_vx, .y = ff_vy };
    CHECK(inq_sim_apply_cmd(&far_foe, &pa_far, 800u, 600u));
    CHECK(far_foe.actors[4].hp == ff_hp0 && (far_foe.actors[0].flags & 4u) == 0u);
    CHECK(far_foe.actors[0].has_target &&
          far_foe.actors[0].target_x == far_foe.actors[4].pos_x &&
          far_foe.actors[0].target_y == far_foe.actors[4].pos_y);
    CHECK(far_foe.actors[0].attack_target == 4u);
    struct inq_input_cmd sa_foe_far = { .kind = INQ_CMD_SECONDARY_ACTION, .x = ff_vx, .y = ff_vy };
    CHECK(inq_sim_apply_cmd(&far_foe, &sa_foe_far, 800u, 600u));
    CHECK(far_foe.actors[4].hp == ff_hp0 && far_foe.actors[4].vel_x == ff_vx0 &&
          far_foe.actors[4].vel_y == ff_vy0 && far_foe.actors[4].flags == ff_flags0);
    CHECK((far_foe.actors[0].flags & INQ_ACTOR_FLAG_SECONDARY_MISS) != 0u);

    /* Pursuit of out-of-reach enemy keeps tracking and strikes once in reach. */
    struct inq_sim_state pursuit = far_foe;
    bool struck = false;
    for (unsigned int t = 0; t < 400u; ++t) {
        inq_sim_step(&pursuit);
        if ((pursuit.actors[0].flags & 4u) != 0u && pursuit.actors[0].attack_target == 0u) {
            struck = true;
            break;
        }
    }
    CHECK(struck);

    /* Allies (actors[1..3]) and empty ground near an enemy must never trigger enemy harm/knockback. */
    struct inq_sim_state iso = uncommanded;
    iso.actors[0].pos_x = -INT64_C(380) * INT64_C(65536);
    iso.actors[0].pos_y = 0;
    iso.actors[1].pos_x = -INT64_C(400) * INT64_C(65536);
    iso.actors[1].pos_y = INT64_C(10) * INT64_C(65536);
    for (uint32_t i = 2u; i <= 3u; ++i) {
        iso.actors[i].pos_x = -INT64_C(900) * INT64_C(65536);
        iso.actors[i].pos_y = -INT64_C(900) * INT64_C(65536);
    }
    iso.actors[4].pos_x = -INT64_C(350) * INT64_C(65536);
    iso.actors[4].pos_y = 0;
    for (uint32_t i = 5u; i < INQ_SIM_ACTOR_COUNT; ++i) {
        iso.actors[i].pos_x = INT64_C(900) * INT64_C(65536);
        iso.actors[i].pos_y = INT64_C(900) * INT64_C(65536);
    }
    int32_t ally_vx = 0, ally_vy = 0, near_vx = 0, near_vy = 0;
    inq_sim_world_to_viewport(iso.actors[1].pos_x, iso.actors[1].pos_y, 800u, 600u, &ally_vx, &ally_vy);
    inq_sim_world_to_viewport(iso.actors[4].pos_x, iso.actors[4].pos_y, 800u, 600u, &near_vx, &near_vy);
    int32_t ally_hp = iso.actors[1].hp;
    int64_t ally_vx0 = iso.actors[1].vel_x;
    int64_t ally_vy0 = iso.actors[1].vel_y;
    uint32_t ally_flags0 = iso.actors[1].flags;
    int32_t near_hp0 = iso.actors[4].hp;
    uint32_t near_flags0 = iso.actors[4].flags;
    struct inq_input_cmd pa_ally = { .kind = INQ_CMD_PRIMARY_ACTION, .x = ally_vx, .y = ally_vy };
    struct inq_input_cmd sa_ally = { .kind = INQ_CMD_SECONDARY_ACTION, .x = ally_vx, .y = ally_vy };
    CHECK(inq_sim_apply_cmd(&iso, &pa_ally, 800u, 600u));
    CHECK(iso.actors[1].hp == ally_hp && iso.actors[4].hp == near_hp0 && (iso.actors[0].flags & 4u) == 0u);
    CHECK(inq_sim_apply_cmd(&iso, &sa_ally, 800u, 600u));
    CHECK(iso.actors[1].hp == ally_hp && iso.actors[1].vel_x == ally_vx0 &&
          iso.actors[1].vel_y == ally_vy0 && iso.actors[1].flags == ally_flags0);
    CHECK(iso.actors[4].hp == near_hp0 && iso.actors[4].flags == near_flags0);
    CHECK((iso.actors[0].flags & INQ_ACTOR_FLAG_SECONDARY_MISS) != 0u);

    /* An overlapping enemy slightly south of an ally must not steal clicks on the ally's exact center. */
    struct inq_sim_state overlap = uncommanded;
    overlap.actors[0].pos_x = -INT64_C(380) * INT64_C(65536);
    overlap.actors[0].pos_y = 0;
    overlap.actors[1].pos_x = -INT64_C(400) * INT64_C(65536);
    overlap.actors[1].pos_y = 0;
    for (uint32_t i = 2u; i <= 3u; ++i) {
        overlap.actors[i].pos_x = -INT64_C(900) * INT64_C(65536);
        overlap.actors[i].pos_y = -INT64_C(900) * INT64_C(65536);
    }
    overlap.actors[4].pos_x = -INT64_C(365) * INT64_C(65536);
    overlap.actors[4].pos_y = INT64_C(10) * INT64_C(65536);
    for (uint32_t i = 5u; i < INQ_SIM_ACTOR_COUNT; ++i) {
        overlap.actors[i].pos_x = INT64_C(900) * INT64_C(65536);
        overlap.actors[i].pos_y = INT64_C(900) * INT64_C(65536);
    }
    int32_t ov_ax = 0, ov_ay = 0, ov_fx = 0, ov_fy = 0;
    inq_sim_world_to_viewport(overlap.actors[1].pos_x, overlap.actors[1].pos_y, 800u, 600u, &ov_ax, &ov_ay);
    inq_sim_world_to_viewport(overlap.actors[4].pos_x, overlap.actors[4].pos_y, 800u, 600u, &ov_fx, &ov_fy);
    int32_t ov_foe_hp0 = overlap.actors[4].hp;
    struct inq_input_cmd ov_pa_ally = { .kind = INQ_CMD_PRIMARY_ACTION, .x = ov_ax, .y = ov_ay };
    CHECK(inq_sim_apply_cmd(&overlap, &ov_pa_ally, 800u, 600u));
    CHECK(overlap.actors[4].hp == ov_foe_hp0 && (overlap.actors[0].flags & 4u) == 0u);
    struct inq_input_cmd ov_pa_foe = { .kind = INQ_CMD_PRIMARY_ACTION, .x = ov_fx, .y = ov_fy };
    CHECK(inq_sim_apply_cmd(&overlap, &ov_pa_foe, 800u, 600u));
    CHECK(overlap.actors[4].hp < ov_foe_hp0 && (overlap.actors[0].flags & 4u) != 0u);

    /* When an ally and enemy project to the exact same pixel, clicking the ally's center keeps the ally safe. */
    struct inq_sim_state same_px = overlap;
    same_px.actors[0].flags &= ~(4u | INQ_ACTOR_FLAG_SECONDARY_MISS);
    same_px.actors[4].pos_x = same_px.actors[1].pos_x;
    same_px.actors[4].pos_y = same_px.actors[1].pos_y;
    int32_t sp_hp0 = same_px.actors[4].hp;
    struct inq_input_cmd sp_pa = { .kind = INQ_CMD_PRIMARY_ACTION, .x = ov_ax, .y = ov_ay };
    struct inq_input_cmd sp_sa = { .kind = INQ_CMD_SECONDARY_ACTION, .x = ov_ax, .y = ov_ay };
    CHECK(inq_sim_apply_cmd(&same_px, &sp_pa, 800u, 600u));
    CHECK(same_px.actors[4].hp == sp_hp0 && (same_px.actors[0].flags & 4u) == 0u);
    CHECK(inq_sim_apply_cmd(&same_px, &sp_sa, 800u, 600u));
    CHECK(same_px.actors[4].hp == sp_hp0 &&
          (same_px.actors[0].flags & INQ_ACTOR_FLAG_SECONDARY_MISS) != 0u);

    struct inq_sim_state iso_ground = iso;
    iso_ground.actors[0].flags &= ~INQ_ACTOR_FLAG_SECONDARY_MISS;
    struct inq_input_cmd pa_near_ground = { .kind = INQ_CMD_PRIMARY_ACTION, .x = near_vx + 35, .y = near_vy };
    struct inq_input_cmd sa_near_ground = { .kind = INQ_CMD_SECONDARY_ACTION, .x = near_vx + 35, .y = near_vy };
    CHECK(inq_sim_apply_cmd(&iso_ground, &pa_near_ground, 800u, 600u));
    CHECK(iso_ground.actors[4].hp == near_hp0 && (iso_ground.actors[0].flags & 4u) == 0u);
    CHECK(inq_sim_apply_cmd(&iso_ground, &sa_near_ground, 800u, 600u));
    CHECK(iso_ground.actors[4].hp == near_hp0 &&
          (iso_ground.actors[0].flags & INQ_ACTOR_FLAG_SECONDARY_MISS) != 0u);

    /* Secondary miss flag must not collide with hotbar slot nibble (bits 4..7). */
    struct inq_sim_state far_s = uncommanded;
    int32_t enemy_hps[4];
    for (uint32_t i = 0u; i < 4u; ++i) enemy_hps[i] = far_s.actors[4u + i].hp;
    struct inq_input_cmd sa_ground = { .kind = INQ_CMD_SECONDARY_ACTION, .x = 0, .y = 0 };
    CHECK(inq_sim_apply_cmd(&far_s, &sa_ground, 800u, 600u));
    for (uint32_t i = 0u; i < 4u; ++i) CHECK(far_s.actors[4u + i].hp == enemy_hps[i]);
    CHECK((far_s.actors[0].flags & INQ_ACTOR_FLAG_SECONDARY_MISS) != 0u);
    struct inq_input_cmd hb5 = { .kind = INQ_CMD_HOTBAR_SLOT, .param = 5u };
    CHECK(inq_sim_apply_cmd(&far_s, &hb5, 800u, 600u));
    CHECK(((far_s.actors[0].flags >> 4) & 0xFu) == 5u);
    CHECK((far_s.actors[0].flags & INQ_ACTOR_FLAG_SECONDARY_MISS) != 0u);
    CHECK(inq_sim_apply_cmd(&far_s, &sa_ground, 800u, 600u));
    CHECK(((far_s.actors[0].flags >> 4) & 0xFu) == 5u);

    /* Party Attack steers allies toward target and deals damage once in reach. */
    struct inq_sim_state patk = uncommanded;
    patk.actors[1].pos_x = patk.actors[4].pos_x - INT64_C(220) * INT64_C(65536);
    patk.actors[1].pos_y = patk.actors[4].pos_y;
    struct inq_input_cmd atk_cmd = { .kind = INQ_CMD_PARTY_ATTACK };
    CHECK(inq_sim_apply_cmd(&patk, &atk_cmd, 800u, 600u));
    CHECK(patk.party_stance == 1u);
    bool ally_hit = false;
    for (unsigned int t = 0; t < 120u; ++t) {
        inq_sim_step(&patk);
        if ((patk.actors[1].flags & 4u) != 0u) {
            ally_hit = true;
            break;
        }
    }
    CHECK(ally_hit);

    /* Party Attack keeps targeting last struck enemy even after player's strike clears attack_target. */
    struct inq_sim_state patk5 = uncommanded;
    patk5.actors[4].pos_x = INT64_C(900) * INT64_C(65536);
    patk5.actors[4].pos_y = INT64_C(900) * INT64_C(65536);
    patk5.actors[6].pos_x = INT64_C(900) * INT64_C(65536);
    patk5.actors[6].pos_y = INT64_C(900) * INT64_C(65536);
    patk5.actors[7].pos_x = INT64_C(900) * INT64_C(65536);
    patk5.actors[7].pos_y = INT64_C(900) * INT64_C(65536);
    patk5.actors[5].pos_x = -INT64_C(400) * INT64_C(65536);
    patk5.actors[5].pos_y = 0;
    patk5.actors[0].pos_x = patk5.actors[5].pos_x - INT64_C(32) * INT64_C(65536);
    patk5.actors[0].pos_y = 0;
    int32_t p5_vx = 0, p5_vy = 0;
    inq_sim_world_to_viewport(patk5.actors[5].pos_x, patk5.actors[5].pos_y, 800u, 600u, &p5_vx, &p5_vy);
    struct inq_input_cmd pa5 = { .kind = INQ_CMD_PRIMARY_ACTION, .x = p5_vx, .y = p5_vy };
    CHECK(inq_sim_apply_cmd(&patk5, &pa5, 800u, 600u));
    CHECK(patk5.actors[0].attack_target == 0u && patk5.party_target == 5u &&
          (patk5.actors[0].flags & 4u) != 0u);
    patk5.actors[1].pos_x = patk5.actors[5].pos_x - INT64_C(220) * INT64_C(65536);
    patk5.actors[1].pos_y = patk5.actors[5].pos_y;
    CHECK(inq_sim_apply_cmd(&patk5, &atk_cmd, 800u, 600u));
    CHECK(patk5.actors[1].target_x == patk5.actors[5].pos_x &&
          patk5.actors[1].target_y == patk5.actors[5].pos_y);
    bool ally_hit5 = false;
    for (unsigned int t = 0; t < 120u; ++t) {
        inq_sim_step(&patk5);
        if ((patk5.actors[1].flags & 4u) != 0u) {
            ally_hit5 = true;
            break;
        }
    }
    CHECK(ally_hit5);

    struct inq_input_cmd hb_cmd = { .kind = INQ_CMD_HOTBAR_SLOT, .param = 3u };
    CHECK(inq_sim_apply_cmd(&fx, &hb_cmd, 800u, 600u));
    CHECK(fx.hotbar_slot == 3u && ((fx.actors[0].flags >> 4) & 0xFu) == 3u && (fx.commanded_mask & 4u) != 0u);

    struct inq_input_cmd hold_cmd = { .kind = INQ_CMD_PARTY_HOLD };
    CHECK(inq_sim_apply_cmd(&fx, &hold_cmd, 800u, 600u));
    CHECK(fx.party_stance == 4u && fx.actors[1].vel_x == 0 && fx.actors[1].vel_y == 0);

    struct inq_input_cmd follow_cmd = { .kind = INQ_CMD_PARTY_FOLLOW };
    CHECK(inq_sim_apply_cmd(&fx, &follow_cmd, 800u, 600u));
    CHECK(fx.party_stance == 2u && fx.actors[1].has_target &&
          fx.actors[1].target_x == fx.actors[0].pos_x &&
          fx.actors[1].target_y == fx.actors[0].pos_y);

    struct inq_input_cmd follow_move = { .kind = INQ_CMD_MOVE_TO, .x = 100, .y = 100 };
    CHECK(inq_sim_apply_cmd(&fx, &follow_move, 800u, 600u));
    for (unsigned int t = 0; t < 300u; ++t) inq_sim_step(&fx);
    CHECK(fx.actors[1].pos_x == fx.actors[0].pos_x &&
          fx.actors[1].pos_y == fx.actors[0].pos_y);

    uint64_t before_scroll = inq_sim_digest(&fx);
    struct inq_input_cmd scroll_cmd = { .kind = INQ_CMD_SCROLL, .dy = 3 };
    CHECK(!inq_sim_apply_cmd(&fx, &scroll_cmd, 800u, 600u));
    CHECK(inq_sim_digest(&fx) == before_scroll);

    CHECK(inq_sim_api_version() == 2u);
    struct inq_sim_state edge_sim;
    inq_sim_init(&edge_sim, 42u);
    edge_sim.actors[0].pos_x = INT64_C(1000) * INT64_C(65536);
    edge_sim.actors[0].pos_y = INT64_C(1000) * INT64_C(65536);
    edge_sim.actors[4].pos_x = INT64_C(1024) * INT64_C(65536);
    edge_sim.actors[4].pos_y = INT64_C(1024) * INT64_C(65536);
    int32_t edge_hp0 = edge_sim.actors[4].hp;
    struct inq_sim_state edge_sim2 = edge_sim;
    struct inq_input_cmd edge_pa = {
        .kind = INQ_CMD_PRIMARY_ACTION,
        .x = INT32_MAX,
        .y = INT32_MAX
    };
    CHECK(inq_sim_apply_cmd(&edge_sim, &edge_pa, (uint32_t)INT32_MAX + 1u, (uint32_t)INT32_MAX + 1u));
    CHECK(edge_sim.actors[4].hp < edge_hp0);
    CHECK(inq_sim_apply_cmd(&edge_sim2, &edge_pa, UINT32_MAX, UINT32_MAX));
    CHECK(edge_sim2.actors[4].hp < edge_hp0);

    struct inq_sim_state tiny = uncommanded;
    tiny.actors[0].pos_x = 0;
    tiny.actors[0].pos_y = 0;
    for (uint32_t i = 1u; i < INQ_SIM_ACTOR_COUNT; ++i) {
        tiny.actors[i].pos_x = INT64_C(900) * INT64_C(65536);
        tiny.actors[i].pos_y = INT64_C(900) * INT64_C(65536);
    }
    tiny.actors[0].attack_target = 4u;
    tiny.actors[4].pos_x = 0;
    tiny.actors[4].pos_y = 0;
    tiny.actors[4].hp = 100;
    int32_t tiny_hp0 = tiny.actors[4].hp;
    uint64_t tiny_before = inq_sim_digest(&tiny);
    struct inq_input_cmd tiny_out = { .kind = INQ_CMD_PRIMARY_ACTION, .x = 20, .y = 8 };
    CHECK(!inq_sim_apply_cmd(&tiny, &tiny_out, 16u, 16u));
    CHECK(inq_sim_digest(&tiny) == tiny_before &&
          tiny.actors[0].attack_target == 4u && tiny.actors[4].hp == tiny_hp0);
    tiny_out.x = -1;
    CHECK(!inq_sim_apply_cmd(&tiny, &tiny_out, 16u, 16u));
    CHECK(inq_sim_digest(&tiny) == tiny_before &&
          tiny.actors[0].attack_target == 4u && tiny.actors[4].hp == tiny_hp0);
    struct inq_input_cmd tiny_move_out = { .kind = INQ_CMD_MOVE_TO, .x = 20, .y = 8 };
    CHECK(!inq_sim_apply_cmd(&tiny, &tiny_move_out, 16u, 16u));
    CHECK(inq_sim_digest(&tiny) == tiny_before);
    struct inq_input_cmd tiny_sec_out = { .kind = INQ_CMD_SECONDARY_ACTION, .x = 20, .y = 8 };
    CHECK(!inq_sim_apply_cmd(&tiny, &tiny_sec_out, 16u, 16u));
    CHECK(inq_sim_digest(&tiny) == tiny_before);

    /* Ground click on small viewports (<= 32 px) steers instead of hitting distant enemies. */
    struct inq_sim_state tiny_g16 = tiny;
    struct inq_input_cmd tiny_ground = { .kind = INQ_CMD_PRIMARY_ACTION, .x = 0, .y = 0 };
    CHECK(inq_sim_apply_cmd(&tiny_g16, &tiny_ground, 16u, 16u));
    CHECK(tiny_g16.actors[4].hp == tiny_hp0 &&
          (tiny_g16.actors[0].flags & 4u) == 0u &&
          tiny_g16.actors[0].attack_target == 0u &&
          tiny_g16.actors[0].has_target);
    struct inq_sim_state tiny_g32 = tiny;
    CHECK(inq_sim_apply_cmd(&tiny_g32, &tiny_ground, 32u, 32u));
    CHECK(tiny_g32.actors[4].hp == tiny_hp0 &&
          (tiny_g32.actors[0].flags & 4u) == 0u &&
          tiny_g32.actors[0].attack_target == 0u &&
          tiny_g32.actors[0].has_target);

    struct inq_input_cmd tiny_in = { .kind = INQ_CMD_PRIMARY_ACTION, .x = 8, .y = 8 };
    CHECK(inq_sim_apply_cmd(&tiny, &tiny_in, 16u, 16u));
    CHECK(tiny.actors[4].hp < tiny_hp0 && (tiny.actors[0].flags & 4u) != 0u);

    /* Degenerate viewports (< INQ_SIM_MIN_POINTER_VIEWPORT) reject pointer commands cleanly. */
    struct inq_sim_state degen = uncommanded;
    uint64_t degen_before = inq_sim_digest(&degen);
    struct inq_input_cmd d_pa = { .kind = INQ_CMD_PRIMARY_ACTION, .x = 0, .y = 0 };
    struct inq_input_cmd d_sa = { .kind = INQ_CMD_SECONDARY_ACTION, .x = 0, .y = 0 };
    struct inq_input_cmd d_mv = { .kind = INQ_CMD_MOVE_TO, .x = 0, .y = 0 };
    const uint32_t bad_dims[3][2] = { { 1u, 1u }, { 15u, 16u }, { 16u, 15u } };
    for (size_t i = 0u; i < 3u; ++i) {
        CHECK(!inq_sim_apply_cmd(&degen, &d_pa, bad_dims[i][0], bad_dims[i][1]));
        CHECK(!inq_sim_apply_cmd(&degen, &d_sa, bad_dims[i][0], bad_dims[i][1]));
        CHECK(!inq_sim_apply_cmd(&degen, &d_mv, bad_dims[i][0], bad_dims[i][1]));
        CHECK(inq_sim_digest(&degen) == degen_before);
    }
    struct inq_input_cmd d_dir = { .kind = INQ_CMD_MOVE_DIR, .dx = 16384, .dy = 0 };
    struct inq_input_cmd d_stop = { .kind = INQ_CMD_STOP_HOLD };
    CHECK(inq_sim_apply_cmd(&degen, &d_dir, 1u, 1u));
    CHECK(inq_sim_apply_cmd(&degen, &d_stop, 1u, 1u));
    CHECK(test_world_portal_path() == 0);
    CHECK(test_world_sloped_portal_path() == 0);
    CHECK(test_world_large_concave_poly_path() == 0);
    CHECK(test_world_concave_poly_path() == 0);
    CHECK(test_world_crossing_overlap_path() == 0);
    CHECK(test_world_narrow_gap_path() == 0);
    CHECK(test_world_shorter_step() == 0);
    CHECK(test_world_closest_edge_snap() == 0);
    CHECK(test_world_concave_portal_path() == 0);
    CHECK(test_world_clamped_target_digest() == 0);
    CHECK(test_world_speed_isotropy() == 0);
    CHECK(test_world_npc_patrol_and_interact() == 0);
    CHECK(test_world_objects_items_and_scripts() == 0);
    CHECK(test_world_wall_blocks_interaction() == 0);
    CHECK(test_world_door_blocking_and_npc_pursuit() == 0);
    CHECK(test_world_hud_ui_actions_and_recursive_lookup() == 0);
    CHECK(test_world_gamedata_hillbrandt_and_transition() == 0);
    return 0;
}

#undef CHECK
#define CHECK(cond)                                             \
    do {                                                        \
        if (!(cond)) {                                          \
            fprintf(stderr, "%s:%d: check failed: %s\n",        \
                    __FILE__, __LINE__, #cond);                 \
            goto cleanup;                                       \
        }                                                       \
    } while (0)

static bool click_at(struct inq_world *w, int32_t x, int32_t y)
{
    const struct inq_input_cmd cmd = {
        .kind = INQ_CMD_PRIMARY_ACTION, .param = 1u, .x = x, .y = y
    };
    return inq_world_apply_cmd(w, &cmd, 800u, 600u);
}

static bool click_world_and_step(struct inq_world *w, int32_t x, int32_t y)
{
    if (!click_at(w, x - w->cam_x, y - w->cam_y))
        return false;
    for (unsigned int i = 0u; i < 40u && w->pending_kind != INQ_INTERACT_NONE; ++i)
        inq_world_step(w, 800u, 600u);
    return w->pending_kind == INQ_INTERACT_NONE;
}

static int test_world_npc_patrol_and_interact(void)
{
    int result = 1;
    struct inq_world *w = calloc(1u, sizeof *w);
    CHECK(w != NULL);
    w->active_npc_index = -1;
    w->pending_index = -1;
    w->world_max_x = 8000;
    w->world_max_y = 8000;
    w->has_level_map = true;
    w->level_map.npc_count = 2u;
    w->level_map.npcs = calloc(2u, sizeof *w->level_map.npcs);
    CHECK(w->level_map.npcs != NULL);
    for (size_t i = 0u; i < 2u; ++i) {
        const int32_t start = i == 0u ? 100 : 4000;
        struct inq_map_npc *npc = &w->level_map.npcs[i];
        npc->x = start;
        npc->y = start;
        npc->waypoints = calloc(2u, sizeof *npc->waypoints);
        CHECK(npc->waypoints != NULL);
        npc->waypoint_count = 2u;
        npc->waypoints[0] = (struct inq_map_point){ start, start };
        npc->waypoints[1] = (struct inq_map_point){ start + 40, start };
        w->npcs[i] = (struct inq_world_npc){
            .x = start, .y = start,
            .x_q16 = start * INT64_C(65536), .y_q16 = start * INT64_C(65536),
            .map_index = i, .wp_index = 1u
        };
    }
    strcpy(w->npcs[0].vis_name, "Merchant Test");
    w->npc_count = 2u;
    uint64_t vis0 = inq_world_visible_npc_hash(w, 800u, 600u);
    w->npcs[1].x += 5;
    CHECK(inq_world_visible_npc_hash(w, 800u, 600u) == vis0);
    w->npcs[1].x -= 5;

    w->player_x = 60;
    w->player_y = 100;
    w->player_x_q16 = 60 * INT64_C(65536);
    w->player_y_q16 = 100 * INT64_C(65536);
    for (unsigned int i = 0u; i < 25u && w->npcs[0].wait_ticks == 0u; ++i) {
        inq_world_step(w, 800u, 600u);
        CHECK(w->npcs[1].x - 4000 == w->npcs[0].x - 100);
        CHECK(w->npcs[1].y == 4000);
    }
    CHECK(w->npcs[0].x == 140 && w->npcs[0].y == 100);
    CHECK(w->npcs[0].wait_ticks > 0u && !w->npcs[0].moving);
    CHECK(w->npcs[1].x == 4040);
    CHECK(inq_world_visible_npc_hash(w, 800u, 600u) != vis0);
    CHECK(click_world_and_step(w, w->npcs[0].x, w->npcs[0].y));
    CHECK(w->active_npc_index == 0);
    CHECK(w->player_dir == 6u && w->npcs[0].dir == 0u);
    CHECK(w->log_count > 0u &&
          strcmp(w->log_lines[w->log_count - 1u], "Merchant Test") == 0);
    const int32_t paused_x = w->npcs[0].x;
    CHECK(click_at(w, 300 - w->cam_x, 100 - w->cam_y));
    for (unsigned int i = 0u; i < 80u; ++i)
        inq_world_step(w, 800u, 600u);
    CHECK(w->active_npc_index == -1 && w->npcs[0].x < paused_x);
    result = 0;
cleanup:
    if (w != NULL)
        inq_map_free(&w->level_map);
    free(w);
    return result;
}

static int test_world_objects_items_and_scripts(void)
{
#define CHECK_OBJECTS(cond)                                            \
    do {                                                               \
        if (!(cond)) {                                                 \
            fprintf(stderr, "%s:%d: check failed: %s\n",                \
                    __FILE__, __LINE__, #cond);                         \
            goto cleanup;                                              \
        }                                                              \
    } while (0)
    static const struct {
        const char *name;
        const char *text;
    } scripts[] = {
        { "KasnaA", "if (_KasnaA == 0) then (givemoney 50;)" },
        { "BadScript", "if (_Unset == 1) then (givemoney 99;) else (notgivemoney 77;)" },
        { "IntVarScript",
          "_IntVar = 2; if (_IntVar == 1) then (givemoney 99;) "
          "else (if (_IntVar == 2) then (givemoney 15;);); "
          "_IntVar = 0; if (_IntVar == 0) then (givemoney 5;);" },
        { "LevelScoped", "givemoney 11;" },
        { "MalformedScript", "givemoney 50; if (broken" },
        { "GarbageScript", "givemoney 50 trailing_junk;" }
    };
    static const char many_vars_tail[] = "if (v79 == 80) then (givemoney 7;);";
    const size_t script_count = sizeof scripts / sizeof scripts[0];
    const size_t many_vars_capacity = 80u * (sizeof "v79 = 80; " - 1u) + sizeof many_vars_tail;
    int result = 1;
    struct inq_world *w = calloc(1u, sizeof *w);
    CHECK_OBJECTS(w != NULL);
    strcpy(w->level_name, "levelA");
    w->active_npc_index = -1;
    w->pending_index = -1;
    w->world_max_x = 1000;
    w->world_max_y = 1000;
    w->player_x = 100;
    w->player_y = 100;
    w->player_x_q16 = 100 * INT64_C(65536);
    w->player_y_q16 = 100 * INT64_C(65536);
    w->ground_items = calloc(6u, sizeof *w->ground_items);
    CHECK_OBJECTS(w->ground_items != NULL);
    w->ground_item_cap = 6u;
    w->ground_item_count = 6u;
    w->ground_items[0] = (struct inq_world_item){
        .x = 120, .y = 100, .kind = 0u, .count = 1u, .item_id = "Dyka", .vis_name = "Dagger"
    };
    w->ground_items[1] = (struct inq_world_item){
        .x = 140, .y = 100, .kind = 0u, .count = 2u, .item_id = "Zlato", .vis_name = "Gold"
    };
    w->ground_items[2] = (struct inq_world_item){
        .x = 180, .y = 110, .kind = 1u, .count = 1u,
        .item_id = "LektvarZivota", .vis_name = "Health Potion"
    };
    w->ground_items[4] = (struct inq_world_item){
        .x = 205, .y = 165, .kind = 1u, .count = 1u,
        .item_id = "ManaPotion", .vis_name = "Mana Potion"
    };
    w->ground_items[5] = (struct inq_world_item){
        .x = 740, .y = 100, .kind = 0u, .count = 1u, .item_id = "Dyka", .vis_name = "Dagger"
    };
    for (size_t i = 0u; i < w->ground_item_count; ++i)
        w->ground_items[i].map_index = i;
    w->objects = calloc(13u, sizeof *w->objects);
    CHECK_OBJECTS(w->objects != NULL);
    w->object_cap = 13u;
    w->object_count = 13u;
    w->objects[0] = (struct inq_world_object){
        .kind = INQ_OBJ_CONTAINER, .x = 170, .y = 100,
        .interact_x = 170, .interact_y = 100, .name = "Chest1"
    };
    w->objects[1] = (struct inq_world_object){
        .kind = INQ_OBJ_DOOR, .x = 180, .y = 340,
        .interact_x = 171, .interact_y = 340, .name = "Door1", .locked = false
    };
    w->objects[2] = (struct inq_world_object){
        .kind = INQ_OBJ_DOOR, .x = 300, .y = 240,
        .interact_x = 291, .interact_y = 240, .name = "Door2", .locked = true
    };
    w->objects[3] = (struct inq_world_object){
        .kind = INQ_OBJ_SCRIPT, .x = 300, .y = 100,
        .interact_x = 300, .interact_y = 100, .name = "KasnaA"
    };
    w->objects[4] = (struct inq_world_object){
        .kind = INQ_OBJ_WORLDMAP, .x = 340, .y = 100,
        .interact_x = 340, .interact_y = 100, .map_index = 4u
    };
    w->objects[5] = (struct inq_world_object){
        .kind = INQ_OBJ_SCRIPT, .x = 400, .y = 100,
        .interact_x = 400, .interact_y = 100, .name = "BadScript", .map_index = 5u
    };
    w->objects[6] = (struct inq_world_object){
        .kind = INQ_OBJ_CONTAINER, .x = 200, .y = 160,
        .interact_x = 200, .interact_y = 160, .name = "Chest2", .map_index = 6u
    };
    w->objects[7] = (struct inq_world_object){
        .kind = INQ_OBJ_SCRIPT, .x = 460, .y = 100,
        .interact_x = 460, .interact_y = 100, .name = "IntVarScript", .map_index = 7u
    };
    w->objects[8] = (struct inq_world_object){
        .kind = INQ_OBJ_SCRIPT, .x = 520, .y = 100,
        .interact_x = 520, .interact_y = 100, .name = "LevelScoped", .map_index = 8u
    };
    w->objects[9] = (struct inq_world_object){
        .kind = INQ_OBJ_SCRIPT, .x = 580, .y = 100,
        .interact_x = 580, .interact_y = 100, .name = "ManyVars", .map_index = 9u
    };
    w->objects[10] = (struct inq_world_object){
        .kind = INQ_OBJ_SCRIPT, .x = 640, .y = 100,
        .interact_x = 640, .interact_y = 100, .name = "MalformedScript", .map_index = 10u
    };
    w->objects[11] = (struct inq_world_object){
        .kind = INQ_OBJ_SCRIPT, .x = 700, .y = 100,
        .interact_x = 700, .interact_y = 100, .name = "GarbageScript", .map_index = 11u
    };
    w->objects[12] = (struct inq_world_object){
        .kind = INQ_OBJ_DOOR, .x = 755, .y = 100,
        .interact_x = 755, .interact_y = 100,
        .name = "NearItemDoor", .opened = false, .map_index = 12u
    };
    w->has_level_map = true;
    w->level_map.script_count = script_count + 1u;
    w->level_map.scripts = calloc(w->level_map.script_count, sizeof *w->level_map.scripts);
    CHECK_OBJECTS(w->level_map.scripts != NULL);
    for (size_t i = 0u; i < script_count; ++i) {
        struct inq_map_script *script = &w->level_map.scripts[i];
        strcpy(script->name, scripts[i].name);
        script->utf8_len = strlen(scripts[i].text);
        script->utf8 = malloc(script->utf8_len + 1u);
        CHECK_OBJECTS(script->utf8 != NULL);
        memcpy(script->utf8, scripts[i].text, script->utf8_len + 1u);
    }
    struct inq_map_script *script = &w->level_map.scripts[script_count];
    strcpy(script->name, "ManyVars");
    script->utf8 = malloc(many_vars_capacity);
    CHECK_OBJECTS(script->utf8 != NULL);
    size_t used = 0u;
    for (unsigned int i = 0u; i < 80u; ++i) {
        const size_t remaining = many_vars_capacity - used;
        const int written = snprintf(script->utf8 + used, remaining, "v%u = %u; ", i, i + 1u);
        CHECK_OBJECTS(written >= 0 && (size_t)written < remaining);
        used += (size_t)written;
    }
    CHECK_OBJECTS(sizeof many_vars_tail <= many_vars_capacity - used);
    memcpy(script->utf8 + used, many_vars_tail, sizeof many_vars_tail);
    script->utf8_len = used + sizeof many_vars_tail - 1u;

    uint64_t digest = inq_world_digest(w);
    uint64_t object_hash = inq_world_object_state_hash(w);
    CHECK_OBJECTS(click_world_and_step(w, 120, 100));
    CHECK_OBJECTS(w->ground_items[0].collected && w->inventory_count == 1u);
    CHECK_OBJECTS(w->inventory[0].count == 1u);
    CHECK_OBJECTS(inq_world_add_inventory(w, "Dyka", "Dagger", 2u));
    CHECK_OBJECTS(w->inventory_count == 1u && w->inventory[0].count == 3u);
    CHECK_OBJECTS(click_world_and_step(w, 140, 100));
    CHECK_OBJECTS(w->ground_items[1].collected && w->gold == 20);
    CHECK_OBJECTS(click_world_and_step(w, 170, 100));
    CHECK_OBJECTS(w->objects[0].looted && w->ground_items[2].collected && w->inventory_count == 2u);
    CHECK_OBJECTS(!w->ground_items[4].collected && !w->objects[6].looted);
    CHECK_OBJECTS(click_world_and_step(w, 200, 160));
    CHECK_OBJECTS(w->ground_items[4].collected && w->objects[6].looted && w->inventory_count == 3u);

    /* Click each door at its interaction point. */
    CHECK_OBJECTS(click_world_and_step(w, 171, 340));
    CHECK_OBJECTS(w->objects[1].opened);
    CHECK_OBJECTS(click_world_and_step(w, 171, 340));
    CHECK_OBJECTS(!w->objects[1].opened);
    CHECK_OBJECTS(click_world_and_step(w, 291, 240));
    CHECK_OBJECTS(!w->objects[2].opened && w->log_count > 0u &&
                  strcmp(w->log_lines[w->log_count - 1u], "Locked") == 0);

    const size_t deltas_before_doors = w->level_delta_count;
    for (size_t k = 0u; k < 540u; ++k) {
        const bool was_open = w->objects[1].opened;
        w->objects[1].map_index = 1000u + k;
        CHECK_OBJECTS(click_world_and_step(w, 171, 340));
        CHECK_OBJECTS(w->objects[1].opened != was_open);
    }
    CHECK_OBJECTS(w->level_delta_count == deltas_before_doors + 540u);

    const size_t deltas_before_kasna = w->level_delta_count;
    CHECK_OBJECTS(click_world_and_step(w, 300, 100));
    CHECK_OBJECTS(w->objects[3].triggered && w->gold == 70);
    CHECK_OBJECTS(w->level_delta_count == deltas_before_kasna + 1u);
    CHECK_OBJECTS(click_world_and_step(w, 300, 100));
    CHECK_OBJECTS(w->gold == 70 && w->level_delta_count == deltas_before_kasna + 1u);
    CHECK_OBJECTS(click_world_and_step(w, 340, 100));
    CHECK_OBJECTS(inq_world_take_ui_action(w) == INQ_WORLD_UI_MAP);

    const size_t saved_inventory_count = w->inventory_count;
    for (size_t i = saved_inventory_count; i < INQ_WORLD_MAX_INVENTORY; ++i) {
        char item_id[sizeof w->inventory[0].item_id];
        snprintf(item_id, sizeof item_id, "Filler%zu", i);
        CHECK_OBJECTS(inq_world_add_inventory(w, item_id, item_id, 1u));
    }
    /* Spawn this after the world-map click, which is within its pickup radius. */
    w->ground_items[3] = (struct inq_world_item){
        .x = 360, .y = 100, .kind = 0u, .count = 1u,
        .item_id = "PotionFull", .vis_name = "PotionFull", .map_index = 3u
    };
    CHECK_OBJECTS(click_world_and_step(w, 360, 100));
    CHECK_OBJECTS(!w->ground_items[3].collected);
    CHECK_OBJECTS(w->log_count > 0u &&
                  strcmp(w->log_lines[w->log_count - 1u], "Inventory full") == 0);
    w->inventory_count = saved_inventory_count;

    const int32_t gold_before_bad_script = w->gold;
    CHECK_OBJECTS(click_world_and_step(w, 400, 100));
    CHECK_OBJECTS(w->objects[5].triggered && w->gold == gold_before_bad_script);

    CHECK_OBJECTS(click_world_and_step(w, 460, 100));
    CHECK_OBJECTS(w->objects[7].triggered && w->gold == gold_before_bad_script + 20);

    const int32_t gold_before_level_script = w->gold;
    CHECK_OBJECTS(click_world_and_step(w, 520, 100));
    CHECK_OBJECTS(w->objects[8].triggered && w->gold == gold_before_level_script + 11);
    CHECK_OBJECTS(click_world_and_step(w, 520, 100));
    CHECK_OBJECTS(w->gold == gold_before_level_script + 11);
    const size_t deltas_before_level_b = w->level_delta_count;
    strcpy(w->level_name, "levelB");
    w->objects[8].triggered = false;
    CHECK_OBJECTS(click_world_and_step(w, 520, 100));
    CHECK_OBJECTS(w->objects[8].triggered && w->gold == gold_before_level_script + 22);
    CHECK_OBJECTS(w->level_delta_count == deltas_before_level_b + 1u);

    const int32_t gold_before_many_vars = w->gold;
    const size_t flags_before_many_vars = w->script_flag_count;
    CHECK_OBJECTS(click_world_and_step(w, 580, 100));
    CHECK_OBJECTS(w->objects[9].triggered && w->gold == gold_before_many_vars + 7);
    CHECK_OBJECTS(w->script_flag_count >= flags_before_many_vars + 80u);

    const int32_t gold_before_malformed = w->gold;
    CHECK_OBJECTS(click_world_and_step(w, 640, 100));
    CHECK_OBJECTS(!w->objects[10].triggered && w->gold == gold_before_malformed);

    const int32_t gold_before_garbage = w->gold;
    CHECK_OBJECTS(click_world_and_step(w, 700, 100));
    CHECK_OBJECTS(!w->objects[11].triggered && w->gold == gold_before_garbage);

    CHECK_OBJECTS(click_world_and_step(w, 755, 100));
    CHECK_OBJECTS(w->objects[12].opened && !w->ground_items[5].collected);

    CHECK_OBJECTS(inq_world_digest(w) != digest);
    CHECK_OBJECTS(inq_world_object_state_hash(w) != object_hash);
    result = 0;
cleanup:
    inq_world_destroy(w);
    free(w);
#undef CHECK_OBJECTS
    return result;
}

static int test_world_wall_blocks_interaction(void)
{
    const struct inq_mps_vert verts[] = {
        { 0, 0, 0u }, { 100, 0, 0u }, { 100, 100, 0u }, { 0, 100, 0u },
        { 110, 0, 0u }, { 210, 0, 0u }, { 210, 100, 0u }, { 110, 100, 0u },
    };
    const struct inq_mps_poly polys[] = {
        { .vert_start = 0u, .vert_count = 4u,
          .min_x = 0, .min_y = 0, .max_x = 100, .max_y = 100 },
        { .vert_start = 4u, .vert_count = 4u,
          .min_x = 110, .min_y = 0, .max_x = 210, .max_y = 100 },
    };
    int result = 1;
    struct inq_world *w = calloc(1u, sizeof *w);
    CHECK(w != NULL);
    w->level_mps.verts = malloc(sizeof verts);
    w->level_mps.polys = malloc(sizeof polys);
    CHECK(w->level_mps.verts != NULL && w->level_mps.polys != NULL);
    memcpy(w->level_mps.verts, verts, sizeof verts);
    memcpy(w->level_mps.polys, polys, sizeof polys);
    w->level_mps.vert_count = sizeof verts / sizeof verts[0];
    w->level_mps.poly_count = sizeof polys / sizeof polys[0];
    w->has_level_mps = true;
    w->active_npc_index = -1;
    w->pending_index = -1;
    w->world_max_x = 400;
    w->world_max_y = 400;
    w->player_x = 90;
    w->player_y = 50;
    w->player_x_q16 = 90 * INT64_C(65536);
    w->player_y_q16 = 50 * INT64_C(65536);
    w->ground_items = calloc(1u, sizeof *w->ground_items);
    CHECK(w->ground_items != NULL);
    w->ground_item_cap = 1u;
    w->ground_item_count = 1u;
    w->ground_items[0] = (struct inq_world_item){
        .x = 130, .y = 50, .kind = 0u, .count = 1u,
        .item_id = "Dyka", .vis_name = "Dagger", .map_index = 0u
    };

    CHECK(click_at(w, 130 - w->cam_x, 50 - w->cam_y));
    for (unsigned int i = 0u; i < 20u; ++i)
        inq_world_step(w, 800u, 600u);
    CHECK(!w->ground_items[0].collected);
    result = 0;
cleanup:
    inq_world_destroy(w);
    free(w);
    return result;
}

static int test_world_door_blocking_and_npc_pursuit(void)
{
    const struct inq_mps_vert verts[] = {
        { 0, 0, 0u }, { 100, 0, 0u }, { 100, 100, 0u }, { 0, 100, 0u },
        { 102, 0, 0u }, { 200, 0, 0u }, { 200, 100, 0u }, { 102, 100, 0u },
    };
    const struct inq_mps_poly polys[] = {
        { .vert_start = 0u, .vert_count = 4u,
          .min_x = 0, .min_y = 0, .max_x = 100, .max_y = 100 },
        { .vert_start = 4u, .vert_count = 4u,
          .min_x = 102, .min_y = 0, .max_x = 200, .max_y = 100 },
    };
    int result = 1;
    struct inq_world *w = calloc(1u, sizeof *w);
    CHECK(w != NULL);
    w->active_npc_index = -1;
    w->pending_index = -1;
    w->world_max_x = 1000;
    w->world_max_y = 1000;
    w->player_x = 100;
    w->player_y = 100;
    w->player_x_q16 = 100 * INT64_C(65536);
    w->player_y_q16 = 100 * INT64_C(65536);
    w->objects = calloc(1u, sizeof *w->objects);
    CHECK(w->objects != NULL);
    w->object_cap = 1u;
    w->object_count = 1u;
    w->objects[0] = (struct inq_world_object){
        .kind = INQ_OBJ_DOOR, .x = 160, .y = 100,
        .interact_x = 115, .interact_y = 100,
        .name = "TestDoor", .opened = false, .map_index = 0u
    };

    CHECK(click_at(w, 240 - w->cam_x, 100 - w->cam_y));
    for (unsigned int i = 0u; i < 40u; ++i)
        inq_world_step(w, 800u, 600u);
    CHECK(w->player_x < 160);
    CHECK(click_world_and_step(w, 115, 100));
    CHECK(w->objects[0].opened);
    CHECK(click_at(w, 240 - w->cam_x, 100 - w->cam_y));
    for (unsigned int i = 0u; i < 40u; ++i)
        inq_world_step(w, 800u, 600u);
    CHECK(w->player_x >= 230);
    inq_world_destroy(w);
    free(w);
    w = NULL;

    w = calloc(1u, sizeof *w);
    CHECK(w != NULL);
    w->active_npc_index = -1;
    w->pending_index = -1;
    w->world_max_x = 1000;
    w->world_max_y = 1000;
    w->player_x = 40;
    w->player_y = 100;
    w->player_x_q16 = 40 * INT64_C(65536);
    w->player_y_q16 = 100 * INT64_C(65536);
    w->has_level_map = true;
    w->level_map.npcs = calloc(1u, sizeof *w->level_map.npcs);
    CHECK(w->level_map.npcs != NULL);
    w->level_map.npc_count = 1u;
    struct inq_map_npc *npc = &w->level_map.npcs[0];
    npc->waypoints = calloc(2u, sizeof *npc->waypoints);
    CHECK(npc->waypoints != NULL);
    npc->waypoint_count = 2u;
    npc->waypoints[0] = (struct inq_map_point){ 140, 100 };
    npc->waypoints[1] = (struct inq_map_point){ 320, 100 };
    w->npc_count = 1u;
    w->npcs[0] = (struct inq_world_npc){
        .x = 140, .y = 100,
        .x_q16 = 140 * INT64_C(65536), .y_q16 = 100 * INT64_C(65536),
        .map_index = 0u, .wp_index = 1u
    };

    CHECK(click_at(w, 140 - w->cam_x, 100 - w->cam_y));
    for (unsigned int i = 0u; i < 80u; ++i)
        inq_world_step(w, 800u, 600u);
    CHECK(w->active_npc_index == 0);
    inq_world_destroy(w);
    free(w);
    w = NULL;

    w = calloc(1u, sizeof *w);
    CHECK(w != NULL);
    w->active_npc_index = -1;
    w->pending_index = -1;
    w->world_max_x = 300;
    w->world_max_y = 300;
    w->has_level_mps = true;
    w->level_mps.verts = malloc(sizeof verts);
    w->level_mps.polys = malloc(sizeof polys);
    CHECK(w->level_mps.verts != NULL && w->level_mps.polys != NULL);
    memcpy(w->level_mps.verts, verts, sizeof verts);
    memcpy(w->level_mps.polys, polys, sizeof polys);
    w->level_mps.vert_count = sizeof verts / sizeof verts[0];
    w->level_mps.poly_count = sizeof polys / sizeof polys[0];
    w->has_level_map = true;
    w->level_map.npcs = calloc(1u, sizeof *w->level_map.npcs);
    CHECK(w->level_map.npcs != NULL);
    w->level_map.npc_count = 1u;
    npc = &w->level_map.npcs[0];
    npc->waypoints = calloc(2u, sizeof *npc->waypoints);
    CHECK(npc->waypoints != NULL);
    npc->waypoint_count = 2u;
    npc->waypoints[0] = (struct inq_map_point){ 100, 50 };
    npc->waypoints[1] = (struct inq_map_point){ 103, 50 };
    w->npc_count = 1u;
    w->npcs[0] = (struct inq_world_npc){
        .x = 100, .y = 50,
        .x_q16 = 100 * INT64_C(65536), .y_q16 = 50 * INT64_C(65536),
        .map_index = 0u, .wp_index = 1u, .wait_ticks = 0u
    };

    for (unsigned int i = 0u; i < 5u; ++i)
        inq_world_step(w, 800u, 600u);
    CHECK(w->npcs[0].x <= 100);
    inq_world_destroy(w);
    free(w);
    w = NULL;

    const struct inq_mps_vert detour_verts[] = {
        { 0, 0, 0u }, { 81, 0, 0u }, { 81, 200, 0u }, { 0, 200, 0u },
        { 79, 0, 0u }, { 161, 0, 0u }, { 161, 60, 0u }, { 79, 60, 0u },
        { 79, 140, 0u }, { 161, 140, 0u }, { 161, 200, 0u }, { 79, 200, 0u },
        { 159, 0, 0u }, { 240, 0, 0u }, { 240, 200, 0u }, { 159, 200, 0u },
    };
    const struct inq_mps_poly detour_polys[] = {
        { .vert_start = 0u, .vert_count = 4u,
          .min_x = 0, .min_y = 0, .max_x = 81, .max_y = 200 },
        { .vert_start = 4u, .vert_count = 4u,
          .min_x = 79, .min_y = 0, .max_x = 161, .max_y = 60 },
        { .vert_start = 8u, .vert_count = 4u,
          .min_x = 79, .min_y = 140, .max_x = 161, .max_y = 200 },
        { .vert_start = 12u, .vert_count = 4u,
          .min_x = 159, .min_y = 0, .max_x = 240, .max_y = 200 },
    };
    w = calloc(1u, sizeof *w);
    CHECK(w != NULL);
    w->active_npc_index = -1;
    w->pending_index = -1;
    w->world_max_x = 300;
    w->world_max_y = 300;
    w->player_x = 40;
    w->player_y = 30;
    w->player_x_q16 = 40 * INT64_C(65536);
    w->player_y_q16 = 30 * INT64_C(65536);
    w->has_level_mps = true;
    w->mps_has_portals = false;
    w->level_mps.verts = malloc(sizeof detour_verts);
    w->level_mps.polys = malloc(sizeof detour_polys);
    CHECK(w->level_mps.verts != NULL && w->level_mps.polys != NULL);
    memcpy(w->level_mps.verts, detour_verts, sizeof detour_verts);
    memcpy(w->level_mps.polys, detour_polys, sizeof detour_polys);
    w->level_mps.vert_count = sizeof detour_verts / sizeof detour_verts[0];
    w->level_mps.poly_count = sizeof detour_polys / sizeof detour_polys[0];
    w->objects = calloc(1u, sizeof *w->objects);
    CHECK(w->objects != NULL);
    w->object_cap = 1u;
    w->object_count = 1u;
    w->objects[0] = (struct inq_world_object){
        .kind = INQ_OBJ_DOOR, .x = 120, .y = 30,
        .interact_x = 120, .interact_y = 30, .name = "TopCorridorDoor", .opened = false
    };

    bool crossed_bottom_corridor = false;
    CHECK(click_at(w, 200 - w->cam_x, 30 - w->cam_y));
    for (unsigned int i = 0u; i < 120u; ++i) {
        inq_world_step(w, 800u, 600u);
        if (w->player_x > 81 && w->player_x < 159 && w->player_y >= 140)
            crossed_bottom_corridor = true;
    }
    CHECK(crossed_bottom_corridor && w->player_x >= 180);
    result = 0;
cleanup:
    inq_world_destroy(w);
    free(w);
    return result;
}

static int test_world_hud_ui_actions_and_recursive_lookup(void)
{
    struct inq_ani anims[] = {
        { .enabled = true, .box = { 1, 7, 76, 92 } },
        { .enabled = true, .box = { 200, 200, 20, 20 } },
        { .enabled = true, .box = { 200, 230, 20, 20 } },
        { .enabled = true, .box = { 200, 260, 30, 30 } }
    };
    uint32_t anim_indices[] = { 0u, 1u, 2u, 3u };
    struct inq_lgfx_widget widgets[] = {
        { .name = "portrait_lct", .anim_indices = &anim_indices[0], .anim_index_count = 1u },
        { .name = "maintop_bt2", .anim_indices = &anim_indices[1], .anim_index_count = 1u },
        { .name = "mainbottom_bt2", .anim_indices = &anim_indices[2], .anim_index_count = 1u },
        { .name = "unislot3_ia", .anim_indices = &anim_indices[3], .anim_index_count = 1u }
    };
    struct inq_lgfx_node journal_uic = { .name = "journal_uic" };
    struct inq_lgfx_node frame_uic = {
        .name = "frame_uic", .children = &journal_uic, .child_count = 1u
    };
    struct inq_lgfx_node main_uic = {
        .name = "main_uic", .children = &frame_uic, .child_count = 1u,
        .anims = anims, .anim_count = 4u, .widgets = widgets, .widget_count = 4u
    };
    struct inq_lgfx_node unislots_uic = {
        .name = "unislots_uic", .children = &main_uic, .child_count = 1u
    };
    int result = 1;
    struct inq_world *w = calloc(1u, sizeof *w);
    CHECK(w != NULL);
    w->has_ui_gfx = true;
    w->ui_gfx.children = &unislots_uic;
    w->ui_gfx.child_count = 1u;
    CHECK(inq_world_find_ui_child(w->ui_gfx.children, w->ui_gfx.child_count,
                                 "journal_uic") == &journal_uic);
    CHECK(click_at(w, 20, 20));
    CHECK(inq_world_take_ui_action(w) == INQ_WORLD_UI_CHARACTER);
    CHECK(inq_world_take_ui_action(w) == INQ_WORLD_UI_NONE);
    CHECK(click_at(w, 210, 210));
    CHECK(inq_world_take_ui_action(w) == INQ_WORLD_UI_JOURNAL);
    CHECK(click_at(w, 210, 240));
    CHECK(inq_world_take_ui_action(w) == INQ_WORLD_UI_INVENTORY);
    CHECK(click_at(w, 210, 270));
    CHECK(w->hotbar_slot == 2u);
    result = 0;
cleanup:
    free(w);
    return result;
}

static bool has_portal_to(const struct inq_world *w, const char *level, int32_t x, int32_t y)
{
    for (size_t i = 0u; i < w->object_count; ++i) {
        const struct inq_world_object *obj = &w->objects[i];
        if (obj->kind == INQ_OBJ_PORTAL && strcmp(obj->dst_level, level) == 0 &&
            obj->dst_x == x && obj->dst_y == y)
            return true;
    }
    return false;
}

static int test_world_gamedata_hillbrandt_and_transition(void)
{
    FILE *fp = fopen("/srv/storage/games/inquisitor-port/installed/app/GameData/01_levels.dat", "rb");
    if (!fp)
        return 0;
    fclose(fp);

    int result = 1;
    struct inq_world *w = calloc(1u, sizeof *w);
    CHECK(w != NULL);
    CHECK(inq_world_init(w, "/srv/storage/games/inquisitor-port/installed/app/GameData",
                         "hillbrandt", false, 0, 0, 800u, 600u));
    CHECK(w->npc_count == 102u && w->chr_count >= 25u);
    CHECK(w->has_automap_gfx && w->npcs[0].vis_name[0] != '\0');
    CHECK(has_portal_to(w, "muc1", 385, 285));

    w->gold = 77;
    CHECK(inq_world_add_inventory(w, "TestRelic", "Test Relic", 1u));

    size_t door_idx = 0u;
    for (; door_idx < w->object_count; ++door_idx) {
        const struct inq_world_object *door = &w->objects[door_idx];
        if (door->kind == INQ_OBJ_DOOR && !door->locked && !door->opened)
            break;
    }
    CHECK(door_idx < w->object_count);
    size_t item_idx = 0u;
    for (; item_idx < w->ground_item_count; ++item_idx) {
        const struct inq_world_item *item = &w->ground_items[item_idx];
        if (item->kind == 0u && !item->collected)
            break;
    }
    CHECK(item_idx < w->ground_item_count);

    /* Queue the interactions in reach to isolate persistence from hit testing. */
    w->player_x = w->objects[door_idx].interact_x;
    w->player_y = w->objects[door_idx].interact_y;
    w->pending_kind = INQ_INTERACT_OBJECT;
    w->pending_index = (int32_t)door_idx;
    inq_world_step(w, 800u, 600u);
    CHECK(w->objects[door_idx].opened);

    w->player_x = w->ground_items[item_idx].x;
    w->player_y = w->ground_items[item_idx].y;
    w->pending_kind = INQ_INTERACT_ITEM;
    w->pending_index = (int32_t)item_idx;
    inq_world_step(w, 800u, 600u);
    CHECK(w->ground_items[item_idx].collected);

    const int32_t gold_before_travel = w->gold;
    const size_t inventory_before_travel = w->inventory_count;
    CHECK(!inq_world_change_level(w, "nonexistent_level_xyz", true, 10, 10, 800u, 600u));
    CHECK(strcmp(w->level_name, "hillbrandt") == 0);
    CHECK(inq_world_change_level(w, "muc1", true, 385, 285, 800u, 600u));
    CHECK(w->world_min_x == 0 && w->world_min_y == 0 && w->world_max_x == 1222 && w->world_max_y == 810);
    CHECK(strcmp(w->level_name, "muc1") == 0 && w->level_gen == 1u);
    CHECK(w->gold == gold_before_travel && w->inventory_count == inventory_before_travel);
    CHECK(has_portal_to(w, "hillbrandt", 6440, 4300));
    CHECK(inq_world_change_level(w, "Hillbrandt", true, 6440, 4300, 800u, 600u));
    CHECK(strcmp(w->level_name, "hillbrandt") == 0 && w->level_gen == 2u);
    CHECK(w->gold == gold_before_travel && w->inventory_count == inventory_before_travel);
    CHECK(door_idx < w->object_count && w->objects[door_idx].opened);
    CHECK(item_idx < w->ground_item_count && w->ground_items[item_idx].collected);
    result = 0;
cleanup:
    inq_world_destroy(w);
    free(w);
    return result;
}
