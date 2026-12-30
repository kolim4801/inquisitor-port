/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "core/core.h"
#include "input/input.h"
#include "sim/sim.h"
#include "sim/world.h"
#include "sim/world_save_io.h"
#include "vfs/vfs.h"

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
static int test_world_dialogue_quests_and_local_vars(void);
static int test_synthetic_regressions(void);
static int test_world_dialogue_long_utf8(void);
static int test_world_dialogue_edge_cases(void);
static int test_world_gamedata_hillbrandt_and_transition(void);
static int test_world_save_and_dialogue_close(void);
static int test_world_combat_and_spells(void);
static int test_world_gamedata_combat_and_lp2(void);

static int test_world_script_engine_and_inquisition(void);
static int test_world_round7_mounted_scripts(void);
static int test_world_7b1_merchants(void);
static int test_world_7b2_containers(void);
static int test_world_7b3_durability_skills_alchemy(void);
static int test_world_7b4_stealth_ambush_pickpocket(void);
static int test_world_7b5_party_companions_summons(void);
static int test_combat_stances_resistances_skills(void);
static int test_magic_schools_70_spells_and_seals(void);
static int test_enemy_and_companion_ai_and_loot(void);
static int test_inquisition_torture_and_trials(void);
static int test_three_class_acts_and_endings(void);
static int test_map_scripts_switches_hazards_and_minecart(void);
static int test_l309_books_maps_ini(void);
static int test_l310_controller_touch_gameplay(void);
static int test_player_compass_and_shift_attack(void);
static int test_inventory_qol(void);
static int test_player_gamedata_animations(void);
static int test_player_anim_timing_and_walk_start(void);

static int test_player_anim_triggers(void)
{
    struct inq_world *w = calloc(1u, sizeof *w);
    CHECK(w != NULL);
    w->hp = w->max_hp = 100;
    w->mana = w->max_mana = 1000;
    w->world_max_x = w->world_max_y = 512;
    w->anim_frame = 9u;
    w->anim_elapsed_ms = 80u;
    w->player_idle_wait_ms = 200u;
    CHECK(inq_world_combat_attack_in_place(w, 40, 0));
    CHECK(w->player_anim_mode == INQ_PANIM_ATTACK1 && w->player_anim_next_atk == 1u);
    CHECK(w->player_dir == 4u && w->anim_frame == 0u &&
          w->anim_elapsed_ms == 0u && w->player_idle_wait_ms == 0u);
    w->anim_frame = 3u;
    CHECK(inq_world_combat_damage_player(w, 1, INQ_DMG_PHYSICAL, false, 0u) > 0);
    CHECK(w->player_anim_mode == INQ_PANIM_ATTACK1 && w->anim_frame == 3u);
    w->attack_cd = 0;
    CHECK(inq_world_combat_attack_in_place(w, -40, 0));
    CHECK(w->player_anim_mode == INQ_PANIM_ATTACK2 && w->player_anim_next_atk == 0u);
    w->player_ranged_weapon = true;
    w->attack_cd = 0;
    CHECK(inq_world_combat_attack_in_place(w, 0, -40));
    CHECK(w->player_anim_mode == INQ_PANIM_LATTACK && w->player_anim_next_atk == 1u);
    CHECK(inq_world_cast_spell(w, 0u, 0, 0));
    CHECK(w->player_anim_mode == INQ_PANIM_SPELL1 && w->player_dir == 2u);
    inq_world_trigger_player_anim(w, INQ_PANIM_HIT);
    CHECK(w->player_anim_mode == INQ_PANIM_SPELL1);
    CHECK(inq_world_cast_spell(w, 5u, 40, 40));
    CHECK(w->player_anim_mode == INQ_PANIM_SPELL2 && w->player_dir == 5u);
    inq_world_trigger_player_anim(w, INQ_PANIM_HIT);
    CHECK(w->player_anim_mode == INQ_PANIM_SPELL2);
    inq_world_trigger_player_anim(w, INQ_PANIM_IDLE);
    CHECK(inq_world_combat_damage_player(w, 1, INQ_DMG_PHYSICAL, false, 0u) > 0);
    CHECK(w->player_anim_mode == INQ_PANIM_HIT);
    CHECK(inq_world_combat_damage_player(w, 1000, INQ_DMG_PHYSICAL, false, 0u) > 0);
    CHECK(w->player_anim_mode == INQ_PANIM_DEATH);
    w->anim_frame = 7u;
    inq_world_trigger_player_anim(w, INQ_PANIM_IDLE);
    CHECK(w->player_anim_mode == INQ_PANIM_DEATH && w->anim_frame == 7u);
    inq_world_trigger_player_anim(w, INQ_PANIM_HIT);
    CHECK(w->player_anim_mode == INQ_PANIM_DEATH && w->anim_frame == 7u);
    w->hp = 100;
    inq_world_trigger_player_anim(w, INQ_PANIM_HIT);
    CHECK(w->player_anim_mode == INQ_PANIM_HIT && w->anim_frame == 0u);

    CHECK(inq_world_combat_ensure_lp2_action(w, 0u) == NULL);
    CHECK(inq_world_combat_ensure_lp2_action(w, INQ_LP2_REF_COUNT) == NULL);
    CHECK(inq_world_combat_ensure_lp2_action(w, 1u) == NULL);
    CHECK(w->lp2_actions[1].attempted && !w->lp2_actions[1].loaded);
    CHECK(inq_world_combat_ensure_lp2_action(w, 1u) == NULL);
    inq_world_combat_reload_extra_lp2(w);
    CHECK(!w->lp2_actions[1].attempted && !w->player_ranged_weapon);
    inq_world_destroy(w);
    free(w);
    return 0;
}

static int test_presentation_motion_and_lru(void)
{
    struct inq_world *w = calloc(1u, sizeof *w);
    CHECK(w != NULL);
    CHECK(!inq_world_has_interpolated_motion(w));

    w->world_max_x = w->world_max_y = 2000;
    w->prev_player_x = 400;
    w->player_x = 408;
    w->prev_cam_x = 0;
    w->cam_x = 8;
    w->interp_valid = true;
    CHECK(inq_world_has_interpolated_motion(w));
    w->smooth_camera_enabled = true;
    w->smooth_cam_valid = true;
    w->smooth_cam_x = 0.0;
    inq_world_update_presentation(w, UINT32_MAX, 0.0, 800u, 600u);
    CHECK(w->render_alpha_q16 == 65536u);
    inq_world_update_presentation(w, 32768u, 0.016, 800u, 600u);
    CHECK(w->render_alpha_q16 == 32768u && w->smooth_cam_valid);
    CHECK(w->smooth_cam_x > 0.0 && w->smooth_cam_x < 4.0);
    const uint64_t digest = inq_world_digest(w);
    inq_world_update_presentation(w, 65536u, 0.0, 800u, 600u);
    inq_world_reset_presentation_motion(w);
    CHECK(inq_world_digest(w) == digest);
    CHECK(!inq_world_has_interpolated_motion(w));

    w->cam_x = 0;
    inq_world_reset_presentation_motion(w);
    inq_world_update_presentation(w, 65536u, 0.016, 800u, 600u);
    CHECK(w->smooth_cam_x == 0.0 && w->smooth_cam_vx == 0.0);
    w->prev_cam_x = w->cam_x = 100;
    w->interp_valid = true;
    w->smooth_camera_enabled = true;
    inq_world_update_presentation(w, 65536u, 0.016, 800u, 600u);
    CHECK(w->smooth_cam_x > 0.0 && w->smooth_cam_x < 100.0 &&
          w->smooth_cam_vx > 0.0);
    CHECK(inq_world_has_interpolated_motion(w));
    CHECK(w->smooth_cam_x <= 100.0 + 1e-6);
    const uint64_t moving_digest = inq_world_digest(w);
    for (unsigned int i = 1u; i < 60u; ++i) {
        inq_world_update_presentation(w, 65536u, 0.016, 800u, 600u);
        CHECK(w->smooth_cam_x <= 100.0 + 1e-6);
    }
    CHECK(w->smooth_cam_x == 100.0 && w->smooth_cam_vx == 0.0);
    CHECK(!inq_world_has_interpolated_motion(w));
    CHECK(inq_world_digest(w) == moving_digest);

    w->smooth_cam_vx = 10.0;
    w->smooth_cam_vy = 10.0;
    w->prev_cam_x = w->cam_x = 400;
    inq_world_update_presentation(w, 65536u, 0.016, 800u, 600u);
    CHECK(w->smooth_cam_vx == 0.0 && w->smooth_cam_vy == 0.0);

    w->smooth_cam_valid = true;
    w->smooth_cam_x = 7.0;
    inq_world_update_presentation(w, 65536u, 0.5, 800u, 600u);
    CHECK(w->smooth_cam_x == (double)w->cam_x);
    CHECK(!inq_world_has_interpolated_motion(w));

    w->smooth_camera_enabled = false;
    w->prev_player_x = 100;
    w->player_x = 500;
    w->prev_cam_x = 0;
    w->cam_x = 400;
    w->interp_valid = true;
    inq_world_update_presentation(w, 16384u, 0.016, 800u, 600u);
    CHECK(!w->interp_valid && w->render_alpha_q16 == 65536u);
    CHECK(!w->smooth_cam_valid && w->prev_player_x == 500);

    w->player_lru[0].rgba = malloc(4u);
    CHECK(w->player_lru[0].rgba != NULL);
    w->player_lru[0].valid = true;
    w->player_lru[0].cache_id = (UINT64_C(1) << 62) | 1u;
    w->player_rgba = w->player_lru[0].rgba;
    w->player_cache_id = w->player_lru[0].cache_id;
    inq_world_invalidate_player_sprite_cache(w);
    CHECK(!w->player_lru[0].valid && w->player_rgba == NULL && w->player_cache_id == 0u);
    inq_world_destroy(w);
    free(w);
    return 0;
}

static int test_wave3_cam_f_and_sleep_until(void)
{
    double fx = -1.0, fy = -1.0;
    inq_world_render_cam_f(NULL, &fx, &fy);
    CHECK(fx == 0.0 && fy == 0.0);
    struct inq_world *w = calloc(1u, sizeof *w);
    CHECK(w != NULL);
    w->prev_cam_x = 10; w->cam_x = 13;
    w->prev_cam_y = 20; w->cam_y = 21;
    w->interp_valid = true;
    w->smooth_camera_enabled = false;
    w->render_alpha_q16 = 32768u;
    inq_world_render_cam_f(w, &fx, &fy);
    CHECK(fabs(fx - 11.5) < 1e-6 && fabs(fy - 20.5) < 1e-6);
    w->render_alpha_q16 = 65536u;
    inq_world_render_cam_f(w, &fx, &fy);
    CHECK(fx == 13.0 && fy == 21.0);
    w->interp_valid = false;
    w->smooth_camera_enabled = true;
    w->smooth_cam_valid = true;
    w->cam_x = 10; w->cam_y = 20;
    w->smooth_cam_x = 10.10; w->smooth_cam_y = 20.0;
    w->smooth_cam_vx = 0.0; w->smooth_cam_vy = 0.0;
    CHECK(inq_world_has_interpolated_motion(w));
    w->smooth_cam_x = 10.02;
    CHECK(!inq_world_has_interpolated_motion(w));
    free(w);
    return 0;
}

int main(void)
{
    CHECK(test_synthetic_regressions() == 0);
    CHECK(test_wave3_cam_f_and_sleep_until() == 0);
    CHECK(test_presentation_motion_and_lru() == 0);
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
    CHECK(test_world_dialogue_quests_and_local_vars() == 0);
    CHECK(test_world_dialogue_long_utf8() == 0);
    CHECK(test_world_dialogue_edge_cases() == 0);
    CHECK(test_world_gamedata_hillbrandt_and_transition() == 0);
    CHECK(test_world_save_and_dialogue_close() == 0);
    CHECK(test_world_combat_and_spells() == 0);
    CHECK(test_player_anim_triggers() == 0);
    CHECK(test_world_gamedata_combat_and_lp2() == 0);
    CHECK(test_world_script_engine_and_inquisition() == 0);
    CHECK(test_world_round7_mounted_scripts() == 0);
    CHECK(test_world_7b1_merchants() == 0);
    CHECK(test_world_7b2_containers() == 0);
    CHECK(test_world_7b3_durability_skills_alchemy() == 0);
    CHECK(test_world_7b4_stealth_ambush_pickpocket() == 0);
    CHECK(test_world_7b5_party_companions_summons() == 0);
    CHECK(test_combat_stances_resistances_skills() == 0);
    CHECK(test_magic_schools_70_spells_and_seals() == 0);
    CHECK(test_enemy_and_companion_ai_and_loot() == 0);
    CHECK(test_inquisition_torture_and_trials() == 0);
    CHECK(test_three_class_acts_and_endings() == 0);
    CHECK(test_map_scripts_switches_hazards_and_minecart() == 0);
    CHECK(test_l309_books_maps_ini() == 0);
    CHECK(test_l310_controller_touch_gameplay() == 0);
    CHECK(test_inventory_qol() == 0);
    CHECK(test_player_compass_and_shift_attack() == 0);
    CHECK(test_player_anim_timing_and_walk_start() == 0);
    CHECK(test_player_gamedata_animations() == 0);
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
    CHECK(w->player_dir == 4u && w->npcs[0].dir == 0u);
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
    w->container_obj_index = -1;
    w->trade_npc_index = -1;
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
    CHECK_OBJECTS(inq_world_take_ui_action(w) == INQ_WORLD_UI_CONTAINER);
    CHECK_OBJECTS(inq_world_container_is_open(w));
    CHECK_OBJECTS(!w->objects[0].looted && !w->ground_items[2].collected &&
                  w->inventory_count == 1u);
    CHECK_OBJECTS(inq_world_container_take_all(w));
    inq_world_container_close(w);
    CHECK_OBJECTS(!inq_world_container_is_open(w));
    CHECK_OBJECTS(w->objects[0].looted && w->ground_items[2].collected && w->inventory_count == 2u);
    CHECK_OBJECTS(!w->ground_items[4].collected && !w->objects[6].looted);
    CHECK_OBJECTS(click_world_and_step(w, 200, 160));
    CHECK_OBJECTS(inq_world_take_ui_action(w) == INQ_WORLD_UI_CONTAINER);
    CHECK_OBJECTS(inq_world_container_is_open(w) && !w->ground_items[4].collected);
    CHECK_OBJECTS(inq_world_container_take_all(w));
    inq_world_container_close(w);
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

static void put_u32_le(uint8_t *p, uint32_t value)
{
    for (unsigned i = 0u; i < 4u; ++i)
        p[i] = (uint8_t)(value >> (8u * i));
}


enum dialogue_archive_dir {
    DIALOGUE_LOCAL,
    DIALOGUE_DLG,
    DIALOGUE_GRAPHICS,
    DIALOGUE_DATA,
};

struct dialogue_archive_file {
    const char *name;
    const char *data;
    uint32_t len;
    enum dialogue_archive_dir dir;
};

static bool write_dialogue_archive(const char *path, const struct dialogue_archive_file *files,
                                   size_t file_count)
{
    static const char dirs[] = "local\0local/dlg\0graphics\0data";
    static const uint32_t dir_offsets[] = {
        [DIALOGUE_LOCAL] = 0u,
        [DIALOGUE_DLG] = sizeof "local",
        [DIALOGUE_GRAPHICS] = sizeof "local" + sizeof "local/dlg",
        [DIALOGUE_DATA] = sizeof "local" + sizeof "local/dlg" + sizeof "graphics",
    };
    size_t records = 6u, names_size = 0u;
    for (size_t i = 0u; i < file_count; ++i) {
        records += files[i].len + 5u;
        names_size += strlen(files[i].name) + 1u;
    }
    size_t archive_size = records + file_count * 24u + sizeof dirs + names_size + 16u;
    uint8_t *archive = calloc(1u, archive_size);
    if (!archive)
        return false;
    memcpy(archive, "DRPK", 4u);
    uint8_t *tables = archive + records + file_count * 24u;
    uint8_t *names = tables + sizeof dirs;
    uint32_t offset = 6u, name_offset = 0u, max_raw = 0u;
    for (size_t i = 0u; i < file_count; ++i) {
        uint32_t len = files[i].len;
        uint32_t chunk_size = len + 1u;
        uint8_t *chunk = archive + offset;
        uint8_t *record = archive + records + i * 24u;
        chunk[0] = (uint8_t)chunk_size;
        chunk[1] = (uint8_t)(chunk_size >> 8);
        chunk[2] = INQ_DRPK_CHUNK_RAW;
        memcpy(chunk + 3u, files[i].data, len);
        put_u32_le(record, dir_offsets[files[i].dir]);
        put_u32_le(record + 4u, name_offset);
        put_u32_le(record + 8u, len);
        put_u32_le(record + 12u, len + 5u);
        put_u32_le(record + 16u, offset);
        put_u32_le(record + 20u, UINT32_C(0xBEEF0000) | chunk_size);
        offset += len + 5u;
        size_t name_len = strlen(files[i].name) + 1u;
        memcpy(names + name_offset, files[i].name, name_len);
        name_offset += (uint32_t)name_len;
        if (len > max_raw)
            max_raw = len;
    }
    memcpy(tables, dirs, sizeof dirs);
    uint8_t *footer = names + names_size;
    put_u32_le(footer, (uint32_t)file_count);
    put_u32_le(footer + 4u, sizeof dirs);
    put_u32_le(footer + 8u, (uint32_t)names_size);
    put_u32_le(footer + 12u, max_raw);
    for (size_t i = 6u; i < archive_size; ++i)
        archive[i] ^= INQ_DRPK_XOR_KEY;

    FILE *fp = fopen(path, "wb");
    bool ok = false;
    if (fp) {
        ok = fwrite(archive, 1u, archive_size, fp) == archive_size;
        ok = fclose(fp) == 0 && ok;
    }
    free(archive);
    return ok;
}

enum { DIALOGUE_DIR_CAPACITY = 4000 };

struct dialogue_archive_paths {
    char dir[DIALOGUE_DIR_CAPACITY];
    char archive[DIALOGUE_DIR_CAPACITY + sizeof "/01_local.dat"];
};

static bool mount_dialogue_archive(struct inq_world *w, struct dialogue_archive_paths *paths,
                                   const struct dialogue_archive_file *files, size_t file_count)
{
    const char *roots[] = { getenv("TMPDIR"), "/srv/storage/tmp", "." };
    for (size_t i = 0u; i < sizeof roots / sizeof roots[0]; ++i) {
        const char *root = roots[i];
        if (!root || !*root || strcmp(root, "/tmp") == 0 || strncmp(root, "/tmp/", 5u) == 0)
            continue;
        int len = snprintf(paths->dir, sizeof paths->dir, "%s/inq_world_dialogue_XXXXXX", root);
        if (len >= 0 && (size_t)len < sizeof paths->dir && mkdtemp(paths->dir)) {
            snprintf(paths->archive, sizeof paths->archive, "%s/01_local.dat", paths->dir);
            if (!write_dialogue_archive(paths->archive, files, file_count))
                return false;
            w->vfs = inq_vfs_create();
            return w->vfs && inq_vfs_mount_gamedata(w->vfs, paths->dir, NULL) == INQ_VFS_OK;
        }
    }
    return false;
}

static int cleanup_dialogue_archive(struct inq_world *w, const struct dialogue_archive_paths *paths,
                                    int result)
{
    inq_world_destroy(w);
    free(w);
    if (paths->archive[0]) {
        if (unlink(paths->archive) != 0 && errno != ENOENT) {
            perror("unlink synthetic dialogue archive");
            result = 1;
        }
        if (rmdir(paths->dir) != 0) {
            perror("rmdir synthetic dialogue directory");
            result = 1;
        }
    }
    return result;
}

static int test_synthetic_regressions(void)
{
    int result = 1;
    uint8_t gfx[88] = {0}, map[374] = {0}, mps[8 + 3 * 68] = {0};
    static const char levels[] =
        "<level name=\"testlev\"><firstScript>_synth_fs = 7</firstScript></level>";
    static const char dlg[] = "<N><text id=\"000\"/><P><text id=\"001\"/><action>eod;</action></P></N>";
    static const char dlt[] = "<strings><string id=\"000\">Hello.</string>"
                              "<string id=\"001\">Bye.</string></strings>";
    memcpy(gfx, "LGFX", 4u);
    put_u32_le(gfx + 4u, 1u);
    memcpy(map, "MAP&", 4u);
    for (size_t i = 4u; i <= 16u; i += 4u)
        put_u32_le(map + i, 1u);
    put_u32_le(map + 32u, 1u); /* one object, after tile, regions and NPCs */
    put_u32_le(map + 40u, 1u); /* f4: script lock */
    put_u32_le(map + 172u, 50u);
    put_u32_le(map + 176u, 50u);
    memcpy(map + 180u, "synth_door", 10u);
    put_u32_le(map + 348u, UINT32_MAX); /* no trap */
    memcpy(mps, "MPSC", 4u);
    put_u32_le(mps + 4u, 3u);
    for (size_t i = 0u; i < 3u; ++i) {
        uint8_t *p = mps + 8u + i * 68u;
        const uint32_t lo = (uint32_t)i * 40u, hi = lo + 40u;
        const uint32_t xs[] = { lo, hi, hi, lo }, ys[] = { 0u, 0u, 100u, 100u };
        p[0] = 68u;
        p[2] = i == 1u ? 1u : 0u;
        p[3] = i == 2u ? 0x80u : 0u;
        if (i == 2u) p[2] = 1u; /* Quad flag, not door map index zero. */
        for (size_t j = 0u; j < 4u; ++j) {
            put_u32_le(p + 4u + j * 4u, (uint32_t)j + 1u);
            put_u32_le(p + 20u + j * 12u, xs[j]);
            put_u32_le(p + 24u + j * 12u, ys[j]);
        }
    }
    const struct dialogue_archive_file files[] = {
        { "testlev.gfx", (const char *)gfx, sizeof gfx, DIALOGUE_GRAPHICS },
        { "testlev.map", (const char *)map, sizeof map, DIALOGUE_GRAPHICS },
        { "testlev.mps", (const char *)mps, sizeof mps, DIALOGUE_GRAPHICS },
        { "levelsinfo.txt", levels, sizeof levels - 1u, DIALOGUE_DATA },
        { "synth_pal.dlg", dlg, sizeof dlg - 1u, DIALOGUE_DLG },
        { "synth_pal.dlt", dlt, sizeof dlt - 1u, DIALOGUE_DLG },
    };
    struct inq_world *w = calloc(1u, sizeof *w);
    struct dialogue_archive_paths paths = {0};
    CHECK(w != NULL);
    CHECK(mount_dialogue_archive(w, &paths, files, sizeof files / sizeof files[0]));
    inq_vfs_destroy(w->vfs);
    w->vfs = NULL;
    CHECK(inq_world_init(w, paths.dir, "testlev", true, 20, 50, 800u, 600u));
    CHECK(w->object_count == 1u && w->objects[0].kind == INQ_OBJ_DOOR);
    struct inq_world_object *obj = &w->objects[0];
    CHECK(obj->locked && obj->script_locked && obj->lock_f4 == 1u);
    CHECK(obj->has_mps_polys && w->mps_door_poly_count == 1u &&
          w->mps_door_polys[0] == 1u);
    CHECK(!inq_world_segment_walkable(w, 20, 50, 100, 50));
    w->pending_kind = INQ_INTERACT_OBJECT;
    w->pending_index = 0;
    inq_world_step(w, 800u, 600u);
    CHECK(obj->locked && !obj->opened);
    CHECK(inq_world_unlock_object(w, 0u, false));
    CHECK(inq_mps_point_in_poly(&w->level_mps, 1u, obj->x, obj->y));
    w->pending_kind = INQ_INTERACT_OBJECT;
    w->pending_index = 0;
    inq_world_step(w, 800u, 600u);
    CHECK(obj->opened && inq_world_segment_walkable(w, 20, 50, 100, 50));
    CHECK(inq_world_script_var_get(w, "", "_synth_fs") == 7);
    CHECK(inq_world_script_var_get(w, "", "_vislevel_testlev") == 1);
    CHECK(inq_world_script_var_set(w, "", "_synth_fs", 3));
    CHECK(inq_world_change_level(w, "testlev", true, 20, 50, 800u, 600u));
    CHECK(inq_world_script_var_get(w, "", "_synth_fs") == 3);
    w->npc_count = 1u;
    w->npcs[0] = (struct inq_world_npc){ .id = "synth", .dialogue = "synth",
                                       .x = 20, .y = 50, .ai_flags = 4u };
    inq_world_step(w, 800u, 600u);
    CHECK(w->npcs[0].auto_talk_done && w->dlg.active);
    CHECK(inq_world_dialogue_choose(w, 0u, 800u, 600u));
    CHECK(!w->dlg.active);
    inq_world_step(w, 800u, 600u);
    CHECK(!w->dlg.active && w->npcs[0].auto_talk_done);
    result = 0;
cleanup:
    return cleanup_dialogue_archive(w, &paths, result);
}

static int test_world_dialogue_quests_and_local_vars(void)
{
    static const char quests[] =
        "<quest><id>Q1</id><align>neutral</align><size>minor</size>"
        "<title>Test Quest</title><desc>Details</desc></quest>";
    static const char notes[] = "<note><id>N1</id><text>A clue.</text></note>";
    static const char dlg_a[] =
        "<vars><var><name>PrvniDialog</name><value>0</value></var>"
        "<var><name>Asked01</name><value>0</value></var></vars>"
        "<P cond=\"PrvniDialog == 0\"><action>PrvniDialog = 1</action>"
        "<N><text id=\"000\"></text>"
        "<P cond=\"Asked01 == 0\"><text id=\"001\"/>"
        "<N><text id=\"002\"/><action>Asked01 = 1; addexp 50; givemoney 25; "
        "setquest Q1; note N1; givenewitem Relikvie; back 1</action></N></P>"
        "<P><text id=\"003\"/><N><text id=\"004\"/>"
        "<action>getmoney 10; destroyitem Relikvie; donequest Q1; addrep 15; eod</action>"
        "</N></P></N></P>"
        "<P cond=\"PrvniDialog == 1\"><N><text id=\"005\"></text>"
        "<P><text id=\"003\"></text><action>eod</action></P></N></P>";
    static const char dlt_a[] =
        "<strings><string id=\"000\">Welcome.</string>"
        "<string id=\"001\">Any work?</string><string id=\"002\">Take this relic.</string>"
        "<string id=\"003\">I am finished.</string><string id=\"004\">Well done.</string>"
        "<string id=\"005\">Welcome back.</string></strings>";
    static const char dlg_b[] =
        "<vars><var><name>PrvniDialog</name><value>0</value></var></vars>"
        "<P cond=\"PrvniDialog == 0\"><N><text id=\"000\"></text>"
        "<P><text id=\"001\"></text><action>eod</action></P></N></P>";
    static const char dlt_b[] =
        "<strings><string id=\"000\">We have just met.</string>"
        "<string id=\"001\">Goodbye.</string></strings>";
    const struct dialogue_archive_file files[] = {
        { "quests.txt", quests, sizeof quests - 1u, DIALOGUE_LOCAL },
        { "notes.txt", notes, sizeof notes - 1u, DIALOGUE_LOCAL },
        { "npc_a_pal.dlg", dlg_a, sizeof dlg_a - 1u, DIALOGUE_DLG },
        { "npc_a_pal.dlt", dlt_a, sizeof dlt_a - 1u, DIALOGUE_DLG },
        { "npc_b_pal.dlg", dlg_b, sizeof dlg_b - 1u, DIALOGUE_DLG },
        { "npc_b_pal.dlt", dlt_b, sizeof dlt_b - 1u, DIALOGUE_DLG },
    };
    int result = 1;
    struct inq_world *w = calloc(1u, sizeof *w);
    struct dialogue_archive_paths paths = {0};
    uint8_t *raw = NULL;
    size_t raw_len;

    CHECK(w != NULL);
    CHECK(mount_dialogue_archive(w, &paths, files, sizeof files / sizeof files[0]));
    CHECK(inq_vfs_read_alloc(w->vfs, "local/quests.txt", &raw, &raw_len) == INQ_VFS_OK);
    w->has_quest_db = inq_quests_parse(raw, raw_len, &w->quest_db) == INQ_FMT_OK;
    CHECK(w->has_quest_db && w->quest_db.count == 1u);
    free(raw);
    raw = NULL;
    CHECK(inq_vfs_read_alloc(w->vfs, "local/notes.txt", &raw, &raw_len) == INQ_VFS_OK);
    w->has_note_db = inq_notes_parse(raw, raw_len, &w->note_db) == INQ_FMT_OK;
    CHECK(w->has_note_db && w->note_db.count == 1u);
    w->npc_count = 2u;
    w->npcs[0] = (struct inq_world_npc){ .id = "npc_a", .dialogue = "npc_a" };
    w->npcs[1] = (struct inq_world_npc){ .id = "npc_b", .dialogue = "npc_b" };
    const uint64_t before = inq_world_digest(w);

    CHECK(inq_world_start_dialogue(w, 0u, 800u, 600u));
    CHECK(w->dlg.active && w->dlg.history_count == 1u && w->dlg.choice_count == 2u);
    CHECK(strcmp(w->dlg.history[0].text, "Welcome.") == 0);
    CHECK(strcmp(w->dlg.choices[0].text, "Any work?") == 0);
    CHECK(inq_world_dialogue_choose(w, 0u, 800u, 600u));
    CHECK(w->dlg.history_count == 3u && strcmp(w->dlg.history[2].text, "Take this relic.") == 0);
    CHECK(w->dlg.choice_count == 1u && strcmp(w->dlg.choices[0].text, "I am finished.") == 0);
    CHECK(w->gold == 25 && w->exp == 50);
    CHECK(w->quest_count == 1u && w->quests[0].state == 1u);
    CHECK(w->inventory_count == 1u && strcmp(w->inventory[0].item_id, "Relikvie") == 0);
    CHECK(inq_world_dialogue_choose(w, 0u, 800u, 600u));
    CHECK(w->dlg.active && w->dlg.history_count == 5u);
    CHECK(strcmp(w->dlg.history[4].text, "Well done.") == 0);
    CHECK(w->dlg.choice_count == 1u && w->dlg.choices[0].synthetic_close);
    CHECK(inq_world_dialogue_choose(w, 0u, 800u, 600u) && !w->dlg.active);

    CHECK(inq_world_start_dialogue(w, 0u, 800u, 600u));
    CHECK(w->dlg.active && w->dlg.history_count == 1u && w->dlg.choice_count == 1u);
    CHECK(strcmp(w->dlg.history[0].text, "Welcome back.") == 0);
    CHECK(inq_world_dialogue_choose(w, 0u, 800u, 600u) && !w->dlg.active);
    CHECK(inq_world_start_dialogue(w, 1u, 800u, 600u));
    CHECK(w->dlg.active && w->dlg.history_count == 1u && w->dlg.choice_count == 1u);
    CHECK(strcmp(w->dlg.history[0].text, "We have just met.") == 0);
    CHECK(inq_world_dialogue_choose(w, 0u, 800u, 600u) && !w->dlg.active);

    CHECK(w->gold == 15 && w->exp == 50 && w->reputation == 15);
    CHECK(w->quest_count == 1u && strcmp(w->quests[0].id, "Q1") == 0 && w->quests[0].state == 2u);
    CHECK(w->note_count == 1u && strcmp(w->notes[0].id, "N1") == 0);
    CHECK(w->inventory_count == 0u && inq_world_digest(w) != before);
    result = 0;
cleanup:
    free(raw);
    return cleanup_dialogue_archive(w, &paths, result);
}

static int test_world_dialogue_long_utf8(void)
{
    static const char dlg[] =
        "<N><text id=\"000\"/><P><text id=\"001\"/></P></N>";
    static const char utf8_boundary[] = "\xc5\x99\xc4\x8d\xc4\x9b";
    char speech[1665];
    char choice[337];
    char xml[sizeof speech + sizeof choice + 80u];
    uint8_t dlt[2u + 2u * sizeof xml];
    int result = 1;
    struct inq_world *w = calloc(1u, sizeof *w);
    struct dialogue_archive_paths paths = {0};

    CHECK(w != NULL);
    memset(speech, 'n', sizeof speech - 1u);
    speech[sizeof speech - 1u] = '\0';
    memset(choice, 'p', sizeof choice - 1u);
    choice[sizeof choice - 1u] = '\0';
    memcpy(speech + 1534u, utf8_boundary, sizeof utf8_boundary - 1u);
    memcpy(choice + 254u, utf8_boundary, sizeof utf8_boundary - 1u);
    int xml_len = snprintf(xml, sizeof xml,
                           "<strings><string id=\"000\">%s</string>"
                           "<string id=\"001\">%s</string></strings>", speech, choice);
    CHECK(xml_len > 0 && (size_t)xml_len < sizeof xml);

    /* Encode this fixture's ASCII and two-byte UTF-8 characters as UTF-16LE. */
    memcpy(dlt, "\xff\xfe", 2u);
    size_t dlt_len = 2u;
    for (size_t i = 0u; i < (size_t)xml_len; ++i) {
        unsigned int cp = (unsigned char)xml[i];
        if (cp >= 0xc0u) {
            ++i;
            cp = ((cp & 0x1fu) << 6) | ((unsigned char)xml[i] & 0x3fu);
        }
        dlt[dlt_len++] = (uint8_t)(cp & 0xffu);
        dlt[dlt_len++] = (uint8_t)(cp >> 8);
    }

    const struct dialogue_archive_file files[] = {
        { "long_pal.dlg", dlg, sizeof dlg - 1u, DIALOGUE_DLG },
        { "long_pal.dlt", (const char *)dlt, (uint32_t)dlt_len, DIALOGUE_DLG },
    };
    CHECK(mount_dialogue_archive(w, &paths, files, sizeof files / sizeof files[0]));
    w->npc_count = 1u;
    w->npcs[0] = (struct inq_world_npc){ .id = "long", .dialogue = "long" };

    CHECK(inq_world_start_dialogue(w, 0u, 800u, 600u));
    const struct inq_world_dialogue *d = &w->dlg;
    CHECK(d->active && d->history_count == 1u && d->choice_count == 1u);
    CHECK(!d->history[0].is_player && d->history[0].text && d->choices[0].text);
    CHECK(strlen(d->history[0].text) == strlen(speech) && strcmp(d->history[0].text, speech) == 0);
    CHECK(strlen(d->choices[0].text) == strlen(choice) && strcmp(d->choices[0].text, choice) == 0);

    CHECK(inq_world_dialogue_choose(w, 0u, 800u, 600u));
    CHECK(d->active && d->history_count == 2u && d->history[1].is_player);
    CHECK(d->history[0].text && d->history[1].text);
    CHECK(strlen(d->history[0].text) == strlen(speech) && strcmp(d->history[0].text, speech) == 0);
    CHECK(strlen(d->history[1].text) == strlen(choice) && strcmp(d->history[1].text, choice) == 0);
    result = 0;
cleanup:
    return cleanup_dialogue_archive(w, &paths, result);
}

static int test_world_dialogue_edge_cases(void)
{
    static const char edge_dlg[] =
        "<def name=\"da\"><inc name=\"db\"/><P><text id=\"001\"/></P></def>"
        "<def name=\"db\"><inc name=\"da\"/></def>"
        "<def name=\"left\"><inc name=\"da\"/></def>"
        "<def name=\"right\"><inc name=\"da\"/></def>"
        "<def name=\"deep1\"><inc name=\"deep2\"/></def>"
        "<def name=\"deep2\"><inc name=\"deep3\"/></def>"
        "<def name=\"deep3\"><inc name=\"deep4\"/></def>"
        "<def name=\"deep4\"><inc name=\"deep5\"/></def>"
        "<def name=\"deep5\"><inc name=\"deep6\"/></def>"
        "<def name=\"deep6\"><inc name=\"deep7\"/></def>"
        "<def name=\"deep7\"><inc name=\"deep8\"/></def>"
        "<def name=\"deep8\"><inc name=\"deep9\"/></def>"
        "<def name=\"deep9\"><inc name=\"deep10\"/></def>"
        "<def name=\"deep10\"><inc name=\"deep11\"/></def>"
        "<def name=\"deep11\"><inc name=\"deep12\"/></def>"
        "<def name=\"deep12\"><inc name=\"deep13\"/></def>"
        "<def name=\"deep13\"><inc name=\"deep14\"/></def>"
        "<def name=\"deep14\"><inc name=\"deep15\"/></def>"
        "<def name=\"deep15\"><inc name=\"deep16\"/><inc name=\"target\"/></def>"
        "<def name=\"deep16\"><inc name=\"target\"/></def>"
        "<def name=\"target\"><P><text id=\"001\"/></P></def>"
        "<N><text id=\"000\"/><inc name=\"deep1\"/><inc name=\"left\"/><inc name=\"right\"/>"
        "<P><text id=\"003\"/><action>random 1</action>"
        "<N cond=\"random == 0\"><text id=\"004\"/>"
        "<P><text id=\"005\"/><action>back 1</action><N><text id=\"002\"/></N></P>"
        "</N></P>"
        "<P><text id=\"006\"/>"
        "<action>givemoney 50; transferplayer no_such_level_xyz 10 20</action>"
        "</P>"
        "<P><text id=\"007\"/><action>if (0) then (givemoney 100;) "
        "else (if ((1)) then (givemoney 3;) else (givemoney 200;)) "
        "if (0) then (transferplayer no_such_level 0 0;) givemoney 4</action></P>"
        "<P><text id=\"008\"/><action>givemoney 50; transferplayer corruptlvl 10 20</action></P>"
        "<P><text id=\"009\"/><action>givemoney 7; random 8</action>"
        "<N><action>note rollback; givemoney 50; transferplayer corruptlvl 10 20</action></N></P>"
        "<P><text id=\"010\"/><action>givemoney 5; eod</action>"
        "<N><action>transferplayer no_such_level 0 0</action></N>"
        "</P>"
        /* Revisit deep15 so its two paths to target fit within the depth limit. */
        "<inc name=\"deep15\"/>"
        "<P><text id=\"013\"/><action>setquest QFail; givenewitem SomeReward</action></P>"
        "<P><text id=\"011\"/><action>givemoney 50; typo_unknown_verb 1</action></P>"
        "<P><text id=\"014\"/><action>givemoney 50; unimplemented_verb; eod</action></P>"
        "<P><text id=\"012\"/>"
        "<action>givemoney 3; heal; eod; givemoney 999; bogus_after_eod</action></P>"
        "<P><text id=\"015\"/><action>givemoney 5; addexp 10; destroyitem Keepsake; "
        "getmoney 100; setquest QAfterPayment</action></P>"
        "<P><text id=\"016\"/><action>setquest QBeforeRemoval; addexp 20; "
        "destroyitem MissingItem; givemoney 50</action></P>"
        "</N>";
    static const char edge_dlt[] =
        "<strings><string id=\"000\">Welcome.</string>"
        "<string id=\"001\">Included choice.</string><string id=\"002\">Back reply.</string>"
        "<string id=\"003\">Roll.</string><string id=\"004\">Rolled zero.</string>"
        "<string id=\"005\">Go back.</string><string id=\"006\">Fail transfer.</string>"
        "<string id=\"007\">Conditional reward.</string><string id=\"008\">Corrupt transfer.</string>"
        "<string id=\"009\">Fail in reply.</string><string id=\"010\">Leave.</string>"
        "<string id=\"011\">Unknown action.</string><string id=\"012\">Heal.</string>"
        "<string id=\"013\">Claim reward.</string><string id=\"014\">Attack.</string>"
        "<string id=\"015\">Pay fee.</string><string id=\"016\">Hand over item.</string>"
        "</strings>";
    static const char other_dlg[] =
        "<vars><var><name>random</name><value>7</value></var></vars>"
        "<N cond=\"random == 7\"><text id=\"000\"/></N>";
    static const char other_dlt[] =
        "<strings><string id=\"000\">Other dialogue.</string></strings>";
    static const char many_dlg[] =
        "<N><text id=\"000\"/>"
        "<P><text id=\"001\"/></P><P><text id=\"002\"/></P><P><text id=\"003\"/></P>"
        "<P><text id=\"004\"/></P><P><text id=\"005\"/></P><P><text id=\"006\"/></P>"
        "<P><text id=\"007\"/></P><P><text id=\"008\"/></P><P><text id=\"009\"/></P>"
        "<P><text id=\"010\"/></P><P><text id=\"011\"/></P><P><text id=\"012\"/></P>"
        "<P><text id=\"013\"/></P><P><text id=\"014\"/></P><P><text id=\"015\"/></P>"
        "<P><text id=\"016\"/></P><P><text id=\"017\"/></P><P><text id=\"018\"/></P>"
        "<P><text id=\"019\"/></P>"
        "<P><text id=\"020\"/><action>givemoney 9; eod</action></P></N>";
    static const char many_dlt[] =
        "<strings><string id=\"000\">Choose a response.</string>"
        "<string id=\"001\">1</string><string id=\"002\">2</string><string id=\"003\">3</string>"
        "<string id=\"004\">4</string><string id=\"005\">5</string><string id=\"006\">6</string>"
        "<string id=\"007\">7</string><string id=\"008\">8</string><string id=\"009\">9</string>"
        "<string id=\"010\">10</string><string id=\"011\">11</string><string id=\"012\">12</string>"
        "<string id=\"013\">13</string><string id=\"014\">14</string><string id=\"015\">15</string>"
        "<string id=\"016\">16</string><string id=\"017\">17</string><string id=\"018\">18</string>"
        "<string id=\"019\">19</string><string id=\"020\">20</string></strings>";
    static const char backroot_dlg[] =
        "<P cond=\"1\"><action>back 1</action>"
        "<N><text id=\"000\"/><P><text id=\"001\"/></P></N></P>"
        "<P><text id=\"002\"/></P>";
    static const char backroot_dlt[] =
        "<strings><string id=\"000\">Entry reply.</string>"
        "<string id=\"001\">Nested choice.</string><string id=\"002\">Root choice.</string></strings>";
    static const char pfollow_dlg[] =
        "<N><text id=\"000\"/><P><text id=\"001\"/><action>givemoney 5</action>"
        "<P><text id=\"002\"/><action>givemoney 2</action></P></P></N>";
    static const char pfollow_dlt[] =
        "<strings><string id=\"000\">Hello.</string><string id=\"001\">First reward.</string>"
        "<string id=\"002\">Second reward.</string></strings>";
    static const char failentry_dlg[] =
        "<P cond=\"1\"><action>transferplayer corruptlvl 1 1</action></P>";
    static const char failentry_dlt[] =
        "<strings><string id=\"000\">Failed entry.</string></strings>";
    static const char branch_dlg[] =
        "<N><text id=\"000\"/><P><text id=\"001\"/>"
        "<action>if (0) then (attack; bogus_unreachable 1;) else (givemoney 6;)</action></P></N>";
    static const char branch_dlt[] =
        "<strings><string id=\"000\">Hello.</string>"
        "<string id=\"001\">Collect reward.</string></strings>";
    const struct dialogue_archive_file files[] = {
        { "edge_pal.dlg", edge_dlg, sizeof edge_dlg - 1u, DIALOGUE_DLG },
        { "edge_pal.dlt", edge_dlt, sizeof edge_dlt - 1u, DIALOGUE_DLG },
        { "other_pal.dlg", other_dlg, sizeof other_dlg - 1u, DIALOGUE_DLG },
        { "other_pal.dlt", other_dlt, sizeof other_dlt - 1u, DIALOGUE_DLG },
        { "many_pal.dlg", many_dlg, sizeof many_dlg - 1u, DIALOGUE_DLG },
        { "many_pal.dlt", many_dlt, sizeof many_dlt - 1u, DIALOGUE_DLG },
        { "backroot_pal.dlg", backroot_dlg, sizeof backroot_dlg - 1u, DIALOGUE_DLG },
        { "backroot_pal.dlt", backroot_dlt, sizeof backroot_dlt - 1u, DIALOGUE_DLG },
        { "pfollow_pal.dlg", pfollow_dlg, sizeof pfollow_dlg - 1u, DIALOGUE_DLG },
        { "pfollow_pal.dlt", pfollow_dlt, sizeof pfollow_dlt - 1u, DIALOGUE_DLG },
        { "failentry_pal.dlg", failentry_dlg, sizeof failentry_dlg - 1u, DIALOGUE_DLG },
        { "failentry_pal.dlt", failentry_dlt, sizeof failentry_dlt - 1u, DIALOGUE_DLG },
        { "branch_pal.dlg", branch_dlg, sizeof branch_dlg - 1u, DIALOGUE_DLG },
        { "branch_pal.dlt", branch_dlt, sizeof branch_dlt - 1u, DIALOGUE_DLG },
        { "corruptlvl.gfx", "BAD!", 4u, DIALOGUE_GRAPHICS },
    };
    struct inq_world_dlg_choice menu[14] = {0};
    int result = 1;
    struct inq_world *w = calloc(1u, sizeof *w);
    struct dialogue_archive_paths paths = {0};

    CHECK(w != NULL);
    CHECK(mount_dialogue_archive(w, &paths, files, sizeof files / sizeof files[0]));
    w->npc_count = 7u;
    w->npcs[0] = (struct inq_world_npc){ .id = "edge", .dialogue = "edge" };
    w->npcs[1] = (struct inq_world_npc){ .id = "other", .dialogue = "other" };
    w->npcs[2] = (struct inq_world_npc){ .id = "many", .dialogue = "many" };
    w->npcs[3] = (struct inq_world_npc){ .id = "backroot", .dialogue = "backroot" };
    w->npcs[4] = (struct inq_world_npc){ .id = "pfollow", .dialogue = "pfollow" };
    w->npcs[5] = (struct inq_world_npc){ .id = "failentry", .dialogue = "failentry" };
    w->npcs[6] = (struct inq_world_npc){ .id = "branch", .dialogue = "branch" };
    w->gold = 10;

    CHECK(inq_world_start_dialogue(w, 0u, 800u, 600u));
    struct inq_world_dialogue *d = &w->dlg;
    CHECK(d->active && d->history_count == 1u && d->choice_count == 14u);
    CHECK(d->tree.var_count == 0u && w->script_flag_count == 0u);
    CHECK(strcmp(d->choices[0].text, "Included choice.") == 0);
    CHECK(strcmp(d->choices[1].text, "Roll.") == 0);
    CHECK(strcmp(d->choices[2].text, "Fail transfer.") == 0);
    CHECK(strcmp(d->choices[7].text, "Included choice.") == 0);
    CHECK(d->choices[7].node_idx != d->choices[0].node_idx);
    const size_t menu_depth = d->stack_depth;
    for (size_t i = 0u; i < d->choice_count; ++i) {
        const size_t len = strlen(d->choices[i].text) + 1u;
        menu[i].node_idx = d->choices[i].node_idx;
        menu[i].text = malloc(len);
        CHECK(menu[i].text != NULL);
        memcpy(menu[i].text, d->choices[i].text, len);
    }

    CHECK(inq_world_dialogue_choose(w, 1u, 800u, 600u));
    CHECK(d->history_count == 3u && strcmp(d->history[2].text, "Rolled zero.") == 0);
    CHECK(w->script_flag_count == 1u && strcmp(w->script_flags[0].scope, "edge") == 0);
    CHECK(strcmp(w->script_flags[0].name, "random") == 0 && w->script_flags[0].value == 0);
    CHECK(d->stack_depth == menu_depth + 1u && d->choice_count == 1u);
    CHECK(strcmp(d->choices[0].text, "Go back.") == 0);

    CHECK(inq_world_dialogue_choose(w, 0u, 800u, 600u));
    CHECK(d->active && d->history_count == 5u && !d->history[4].is_player);
    CHECK(strcmp(d->history[4].text, "Back reply.") == 0);
    CHECK(d->stack_depth == menu_depth && d->choice_count == 14u);
    for (size_t i = 0u; i < d->choice_count; ++i) {
        CHECK(d->choices[i].node_idx == menu[i].node_idx);
        CHECK(strcmp(d->choices[i].text, menu[i].text) == 0);
    }

    const uint32_t menu_node = d->stack[menu_depth - 1u];
    d->selected_choice = 2;
    CHECK(!inq_world_dialogue_choose(w, 2u, 800u, 600u));
    CHECK(w->gold == 10 && d->active && d->history_count == 5u);
    CHECK(strcmp(d->history[4].text, "Back reply.") == 0);
    CHECK(d->stack_depth == menu_depth && d->stack[menu_depth - 1u] == menu_node);
    CHECK(d->choice_count == 14u && d->selected_choice == 2);
    for (size_t i = 0u; i < d->choice_count; ++i) {
        CHECK(d->choices[i].node_idx == menu[i].node_idx && !d->choices[i].synthetic_close);
        CHECK(strcmp(d->choices[i].text, menu[i].text) == 0);
    }

    CHECK(inq_vfs_exists(w->vfs, "graphics/corruptlvl.gfx"));
    const uint64_t menu_hash = inq_world_dialogue_hash(w);
    const uint32_t rng_state = d->rng_state;
    const uint32_t log_seq = w->log_seq;
    for (size_t i = 0u; i < 2u; ++i) {
        CHECK(!inq_world_dialogue_choose(w, 4u, 800u, 600u));
        CHECK(w->gold == 10 && inq_world_dialogue_hash(w) == menu_hash);
    }
    CHECK(!inq_world_dialogue_choose(w, 5u, 800u, 600u));
    CHECK(w->gold == 10 && inq_world_dialogue_hash(w) == menu_hash);
    CHECK(d->rng_state == rng_state && w->script_flag_count == 1u && w->script_flags[0].value == 0);
    CHECK(w->note_count == 0u && w->log_seq == log_seq + 3u);
    CHECK(strcmp(w->log_lines[w->log_count - 1u], "Cannot apply dialogue action") == 0);

    CHECK(d->choice_count == 14u && strcmp(d->choices[6].text, "Leave.") == 0);
    const size_t inventory_count = w->inventory_count;
    for (size_t i = inventory_count; i < INQ_WORLD_MAX_INVENTORY; ++i) {
        struct inq_world_inv_item *item = &w->inventory[i];
        snprintf(item->item_id, sizeof item->item_id, "Filler%zu", i);
        item->count = 1u;
    }
    w->inventory_count = INQ_WORLD_MAX_INVENTORY;
    const bool reward_granted = inq_world_dialogue_choose(w, 8u, 800u, 600u);
    w->inventory_count = inventory_count;
    CHECK(!reward_granted && w->quest_count == 0u && d->choice_count == 14u);

    CHECK(inq_world_dialogue_choose(w, 6u, 800u, 600u));
    CHECK(w->gold == 15 && !d->active);

    CHECK(inq_world_start_dialogue(w, 0u, 800u, 600u));
    CHECK(d->choice_count == 14u);
    const uint64_t strict_menu_hash = inq_world_dialogue_hash(w);
    CHECK(strcmp(d->choices[9].text, "Unknown action.") == 0);
    CHECK(!inq_world_dialogue_choose(w, 9u, 800u, 600u));
    CHECK(w->gold == 15 && d->active && inq_world_dialogue_hash(w) == strict_menu_hash);
    CHECK(strcmp(d->choices[10].text, "Attack.") == 0);
    CHECK(!inq_world_dialogue_choose(w, 10u, 800u, 600u));
    CHECK(w->gold == 15 && d->active && inq_world_dialogue_hash(w) == strict_menu_hash);

    CHECK(w->inventory_count == 0u && w->quest_count == 0u);
    CHECK(inq_world_add_inventory(w, "Keepsake", NULL, 1u));
    const int32_t exp_before = w->exp;
    for (size_t i = 12u; i < 14u; ++i) {
        CHECK(!inq_world_dialogue_choose(w, i, 800u, 600u));
        CHECK(w->gold == 15 && w->exp == exp_before && w->quest_count == 0u);
        CHECK(w->inventory_count == 1u && w->inventory[0].count == 1u);
        CHECK(strcmp(w->inventory[0].item_id, "Keepsake") == 0);
        CHECK(d->active && inq_world_dialogue_hash(w) == strict_menu_hash);
    }

    CHECK(strcmp(d->choices[3].text, "Conditional reward.") == 0);
    const uint32_t reward_node = d->choices[3].node_idx;
    CHECK(inq_world_dialogue_choose(w, 3u, 800u, 600u));
    CHECK(w->gold == 22 && d->active);
    CHECK(d->stack_depth == menu_depth + 1u && d->stack[menu_depth] == reward_node);
    CHECK(d->choice_count == 1u && d->choices[0].synthetic_close);
    CHECK(strcmp(d->choices[0].text, "Farewell.") == 0);
    CHECK(inq_world_dialogue_choose(w, 0u, 800u, 600u));
    CHECK(w->gold == 22 && !d->active);

    CHECK(inq_world_start_dialogue(w, 0u, 800u, 600u));
    CHECK(d->choice_count == 14u);
    w->max_hp = 10;
    w->max_stamina = 20;
    w->max_mana = 30;
    w->hp = 1;
    w->mana = 1;
    w->stamina = 1;
    CHECK(strcmp(d->choices[11].text, "Heal.") == 0);
    CHECK(inq_world_dialogue_choose(w, 11u, 800u, 600u));
    CHECK(w->hp == w->max_hp && w->stamina == w->max_stamina && w->mana == w->max_mana);
    CHECK(w->gold == 25 && !d->active);

    CHECK(inq_world_start_dialogue(w, 1u, 800u, 600u));
    CHECK(d->active && d->history_count == 1u);
    CHECK(strcmp(d->history[0].text, "Other dialogue.") == 0);

    CHECK(inq_world_start_dialogue(w, 2u, 800u, 600u));
    CHECK(d->active && d->stack_depth > 0u && d->choice_count == 20u);
    const uint64_t many_hash = inq_world_dialogue_hash(w);
    d->rng_state ^= 1u;
    CHECK(inq_world_dialogue_hash(w) != many_hash);
    d->rng_state ^= 1u;
    d->stack[0] ^= 1u;
    CHECK(inq_world_dialogue_hash(w) != many_hash);
    d->stack[0] ^= 1u;
    d->choices[0].node_idx ^= 1u;
    CHECK(inq_world_dialogue_hash(w) != many_hash);
    d->choices[0].node_idx ^= 1u;
    CHECK(inq_world_dialogue_hash(w) == many_hash);
    CHECK(inq_world_dialogue_choose(w, 19u, 800u, 600u));
    CHECK(w->gold == 34 && !d->active);

    CHECK(inq_world_start_dialogue(w, 3u, 800u, 600u));
    CHECK(d->active && d->stack_depth == 1u && d->history_count == 1u);
    CHECK(strcmp(d->history[0].text, "Entry reply.") == 0);
    CHECK(d->choice_count == 2u && strcmp(d->choices[1].text, "Root choice.") == 0);

    CHECK(inq_world_start_dialogue(w, 4u, 800u, 600u));
    CHECK(w->pending_ui_action == INQ_WORLD_UI_DIALOGUE && w->active_npc_index == 4);
    CHECK(!inq_world_start_dialogue(w, 5u, 800u, 600u));
    CHECK(w->dlg.active && strcmp(w->dlg.dlg_id, "pfollow") == 0 &&
          w->active_npc_index == 4 && w->pending_ui_action == INQ_WORLD_UI_DIALOGUE);
    CHECK(d->active && d->stack_depth == 2u && d->choice_count == 1u);
    CHECK(!d->choices[0].synthetic_close && strcmp(d->choices[0].text, "First reward.") == 0);
    const uint32_t first_reward_node = d->choices[0].node_idx;
    CHECK(inq_world_dialogue_choose(w, 0u, 800u, 600u));
    CHECK(w->gold == 39 && d->active);
    CHECK(d->stack_depth == 3u && d->stack[2] == first_reward_node);
    CHECK(d->choice_count == 1u);
    CHECK(!d->choices[0].synthetic_close && strcmp(d->choices[0].text, "Second reward.") == 0);
    CHECK(inq_world_dialogue_choose(w, 0u, 800u, 600u));
    CHECK(w->gold == 41 && d->active && d->choice_count == 1u);
    CHECK(d->choices[0].synthetic_close && strcmp(d->choices[0].text, "Farewell.") == 0);

    int32_t g_before = w->gold;
    CHECK(inq_world_start_dialogue(w, 6u, 800u, 600u));
    CHECK(inq_world_dialogue_choose(w, 0u, 800u, 600u));
    CHECK(w->gold == g_before + 6);
    result = 0;
cleanup:
    for (size_t i = 0u; i < sizeof menu / sizeof menu[0]; ++i)
        free(menu[i].text);
    return cleanup_dialogue_archive(w, &paths, result);
}

static int probe_gamedata(const char *archive, const char **gamedata_dir)
{
    const char *env_dir = getenv("INQ_GAMEDATA");
    const bool configured = env_dir && env_dir[0];
    const char *candidate = configured ? env_dir :
        "/srv/storage/games/inquisitor-port/installed/app/GameData";
    const int len = snprintf(NULL, 0, "%s/%s", candidate, archive);
    const size_t path_size = len < 0 ? 0u : (size_t)len + 1u;
    char *path = path_size ? malloc(path_size) : NULL;

    *gamedata_dir = NULL;
    if (!path) {
        fprintf(stderr, "ERROR: cannot allocate GameData probe path\n");
        return 1;
    }
    snprintf(path, path_size, "%s/%s", candidate, archive);
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        fprintf(stderr, "%s cannot open %s\n", configured ? "ERROR:" : "SKIP", path);
        free(path);
        return configured ? 1 : 0;
    }
    free(path);
    fclose(fp);
    *gamedata_dir = candidate;
    return 0;
}

static int test_world_gamedata_hillbrandt_and_transition(void)
{
    const char *gamedata_dir;
    const int probe_result = probe_gamedata("01_levels.dat", &gamedata_dir);
    if (!gamedata_dir)
        return probe_result;

    int result = 1;
    struct inq_world_save hill_save = {0};
    struct inq_world *w = calloc(1u, sizeof *w);
    CHECK(w != NULL);
    CHECK(inq_world_init(w, gamedata_dir,
                         "hillbrandt", false, 0, 0, 800u, 600u));
    CHECK(w->npc_count == 102u && w->chr_count >= 25u);
    CHECK(w->has_automap_gfx && w->npcs[0].vis_name[0] != '\0');
    CHECK(has_portal_to(w, "muc1", 385, 285));

    CHECK(inq_world_start_dialogue(w, 0u, 800u, 600u));
    CHECK(w->dlg.active && w->dlg.history_count >= 1u && w->dlg.choice_count >= 2u);
    CHECK(inq_world_take_ui_action(w) == INQ_WORLD_UI_DIALOGUE);
    CHECK(inq_world_dialogue_choose(w, 0u, 800u, 600u));
    CHECK(w->dlg.history_count >= 2u);
    inq_world_dialogue_close(w);
    CHECK(!w->dlg.active);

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

    for (int t = 0; t < 30; ++t)
        inq_world_step(w, 800u, 600u);
    size_t patrol_idx = 0u;
    for (; patrol_idx < w->npc_count; ++patrol_idx) {
        const struct inq_world_npc *npc = &w->npcs[patrol_idx];
        if (npc->chr_index >= 0 && (npc->moving || npc->wp_index != 0u ||
                                    npc->wait_ticks != 0u || npc->anim_tick != 0u))
            break;
    }
    CHECK(patrol_idx < w->npc_count);
    const struct inq_world_npc saved_patrol = w->npcs[patrol_idx];
    CHECK(inq_world_save_capture(w, &hill_save));
    CHECK(inq_world_change_level(w, "muc1", true, 385, 285, 800u, 600u));
    CHECK(strcmp(w->level_name, "muc1") == 0);
    w->gold = 9999;
    CHECK(inq_world_save_restore(w, &hill_save, 800u, 600u));
    CHECK(patrol_idx < w->npc_count);
    const struct inq_world_npc *patrol = &w->npcs[patrol_idx];
    CHECK(patrol->x == saved_patrol.x && patrol->y == saved_patrol.y &&
          patrol->x_q16 == saved_patrol.x_q16 && patrol->y_q16 == saved_patrol.y_q16 &&
          patrol->dir == saved_patrol.dir && patrol->moving == saved_patrol.moving &&
          patrol->wp_index == saved_patrol.wp_index &&
          patrol->wait_ticks == saved_patrol.wait_ticks && patrol->chr_index >= 0);
    CHECK(strcmp(w->level_name, "hillbrandt") == 0);
    CHECK(w->gold == gold_before_travel && w->inventory_count == inventory_before_travel);
    CHECK(door_idx < w->object_count && w->objects[door_idx].opened);
    CHECK(item_idx < w->ground_item_count && w->ground_items[item_idx].collected);
    result = 0;
cleanup:
    inq_world_save_free(&hill_save);
    inq_world_destroy(w);
    free(w);
    return result;
}

static int test_world_save_and_dialogue_close(void)
{
    int result = 1;
    struct inq_world_save save = {0};
    struct inq_world *w = calloc(1u, sizeof *w);
    CHECK(w != NULL);

    w->active_npc_index = -1;
    w->pending_index = -1;
    strcpy(w->level_name, "testarea");
    w->player_x = 120;
    w->player_y = 240;
    w->player_x_q16 = 120 * INT64_C(65536);
    w->player_y_q16 = 240 * INT64_C(65536);
    w->player_dir = 3u;
    w->hp = 77;
    w->max_hp = 100;
    w->stamina = 65;
    w->max_stamina = 100;
    w->mana = 42;
    w->max_mana = 100;
    inq_world_combat_reset_player(w);
    w->gold = 44;
    w->exp = 150;
    w->reputation = 12;
    w->journal_tab = 1u;
    w->hotbar_slot = 4u;
    w->tick = 99u;

    CHECK(inq_world_add_inventory(w, "Relic01", "Ancient Relic", 2u));
    inq_world_push_log(w, "Saved entry");
    w->pending_ui_action = INQ_WORLD_UI_DIALOGUE;
    inq_world_dialogue_close(w);
    CHECK(w->pending_ui_action == INQ_WORLD_UI_NONE);

    w->script_flags = calloc(1u, sizeof *w->script_flags);
    w->quests = calloc(1u, sizeof *w->quests);
    w->notes = calloc(1u, sizeof *w->notes);
    w->level_deltas = calloc(1u, sizeof *w->level_deltas);
    CHECK(w->script_flags && w->quests && w->notes && w->level_deltas);
    w->script_flag_count = w->script_flag_cap = 1u;
    w->quest_count = w->quest_cap = 1u;
    w->note_count = w->note_cap = 1u;
    w->level_delta_count = w->level_delta_cap = 1u;
    w->level_deltas[0] = (struct inq_world_level_delta){
        .level_name = "testarea", .kind = 0u, .val = 1u,
    };
    w->npc_count = 1u;
    w->npcs[0] = (struct inq_world_npc){
        .id = "guard", .x = 310, .y = 420,
        .x_q16 = 310 * INT64_C(65536), .y_q16 = 420 * INT64_C(65536),
        .dir = 5u, .moving = true, .wp_index = 2u, .wait_ticks = 7u, .anim_tick = 11u,
    };
    strcpy(w->quests[0].id, "Q1");
    w->player_moving = true;
    w->has_target = true;
    w->target_x = 400;
    w->target_y = 500;
    w->path_count = 2u;
    w->path_index = 1u;
    w->path[0] = (struct inq_world_point){200, 300};
    w->path[1] = (struct inq_world_point){400, 500};
    w->move_dir_x = 1;
    w->move_dir_y = -1;
    w->pending_kind = INQ_INTERACT_NPC;
    w->pending_index = 0;
    w->journal_detail_scroll = 3;
    w->active_npc_index = 0;
    CHECK(inq_world_save_capture(w, &save));
    w->gold = 88;
    CHECK(inq_world_save_capture(w, &save));

    w->dlg.active = true;
    CHECK(!inq_world_save_capture(w, &save));
    w->dlg.active = false;

    w->npcs[0].x = 0;
    w->npcs[0].wp_index = 0u;
    w->npcs[0].moving = false;
    w->player_x = 999;
    w->gold = 0;
    w->exp = 0;
    w->reputation = -50;
    w->hp = 1;
    w->inventory_count = 0;
    w->quest_count = 0;
    w->note_count = 0;
    w->script_flag_count = 0;
    w->level_delta_count = 0;
    w->dlg.active = true;
    w->pending_ui_action = INQ_WORLD_UI_JOURNAL;
    w->player_moving = false;
    w->has_target = false;
    w->target_x = 0;
    w->target_y = 0;
    w->path_count = 0u;
    w->path_index = 0u;
    w->path[0] = (struct inq_world_point){0, 0};
    w->path[1] = (struct inq_world_point){0, 0};
    w->move_dir_x = 0;
    w->move_dir_y = 0;
    w->pending_kind = INQ_INTERACT_NONE;
    w->pending_index = -1;
    w->journal_detail_scroll = 0;
    w->active_npc_index = -1;

    CHECK(inq_world_save_restore(w, &save, 800u, 600u));
    CHECK(w->active_npc_index == 0);
    CHECK(w->pending_kind == INQ_INTERACT_NPC && w->pending_index == 0);
    const int32_t restored_gold = w->gold;
    struct inq_world_save bad = save;
    bad.script_flag_count = 1u;
    bad.script_flags = NULL;
    CHECK(!inq_world_save_restore(w, &bad, 800u, 600u));
    CHECK(w->gold == restored_gold);

    bad = save;
    bad.level_delta_count = SIZE_MAX;
    CHECK(!inq_world_save_restore(w, &bad, 800u, 600u));

    bad = save;
    bad.npc_count = INQ_WORLD_MAX_NPCS + 1u;
    CHECK(!inq_world_save_restore(w, &bad, 800u, 600u));

    bad = save;
    memset(bad.level_name, 'x', sizeof bad.level_name);
    CHECK(!inq_world_save_restore(w, &bad, 800u, 600u));

    bad = save;
    bad.path_count = INQ_WORLD_PATH_MAX + 1u;
    CHECK(!inq_world_save_restore(w, &bad, 800u, 600u));
    CHECK(w->path_count == 2u);

    bad = save;
    bad.pending_kind = INQ_INTERACT_NPC;
    bad.pending_index = -1;
    CHECK(!inq_world_save_restore(w, &bad, 800u, 600u));
    CHECK(w->pending_kind == INQ_INTERACT_NPC && w->pending_index == 0);

    bad = save;
    bad.pending_kind = INQ_INTERACT_NPC;
    bad.pending_index = 5;
    bad.player_x = 999;
    CHECK(!inq_world_save_restore(w, &bad, 800u, 600u));
    CHECK(w->pending_kind == INQ_INTERACT_NPC && w->pending_index == 0);
    CHECK(w->player_x == save.player_x);

    const uint64_t restored_digest = inq_world_digest(w);
    struct inq_world_npc bad_npc = save.npcs[0];
    bad = save;
    bad.npcs = &bad_npc;
    memset(bad_npc.id, 'n', sizeof bad_npc.id);
    CHECK(!inq_world_save_restore(w, &bad, 800u, 600u));
    CHECK(w->npc_count == 1u && memcmp(w->npcs[0].id, "guard", sizeof "guard") == 0);
    CHECK(w->quest_count == 1u && memcmp(w->quests[0].id, "Q1", sizeof "Q1") == 0);
    CHECK(w->gold == restored_gold && inq_world_digest(w) == restored_digest);

    struct inq_world_quest bad_quest = save.quests[0];
    bad = save;
    bad.quests = &bad_quest;
    memset(bad.quests[0].id, 'q', sizeof bad.quests[0].id);
    CHECK(!inq_world_save_restore(w, &bad, 800u, 600u));
    CHECK(w->npc_count == 1u && memcmp(w->npcs[0].id, "guard", sizeof "guard") == 0);
    CHECK(w->quest_count == 1u && memcmp(w->quests[0].id, "Q1", sizeof "Q1") == 0);
    CHECK(w->gold == restored_gold && inq_world_digest(w) == restored_digest);

    bad = save;
    bad.active_npc_index = 5;
    CHECK(!inq_world_save_restore(w, &bad, 800u, 600u));
    CHECK(w->active_npc_index == 0 && inq_world_digest(w) == restored_digest);

    bad = save;
    bad.active_npc_index = -2;
    CHECK(!inq_world_save_restore(w, &bad, 800u, 600u));
    CHECK(w->active_npc_index == 0 && inq_world_digest(w) == restored_digest);

    bad = save;
    bad.level = -5;
    CHECK(!inq_world_save_restore(w, &bad, 800u, 600u));
    bad = save;
    bad.level = 0;
    CHECK(!inq_world_save_restore(w, &bad, 800u, 600u));
    bad = save;
    bad.level = 100;
    CHECK(!inq_world_save_restore(w, &bad, 800u, 600u));
    CHECK(w->level == save.level && inq_world_digest(w) == restored_digest);

    bad = save;
    bad.intel = -50;
    CHECK(!inq_world_save_restore(w, &bad, 800u, 600u));
    CHECK(inq_world_digest(w) == restored_digest);
    bad = save;
    bad.str = -1;
    CHECK(!inq_world_save_restore(w, &bad, 800u, 600u));
    CHECK(inq_world_digest(w) == restored_digest);
    bad = save;
    bad.dex = -1;
    CHECK(!inq_world_save_restore(w, &bad, 800u, 600u));
    CHECK(inq_world_digest(w) == restored_digest);
    bad = save;
    bad.con = -1;
    CHECK(!inq_world_save_restore(w, &bad, 800u, 600u));
    CHECK(inq_world_digest(w) == restored_digest);
    bad = save;
    bad.cha = -1;
    CHECK(!inq_world_save_restore(w, &bad, 800u, 600u));
    CHECK(inq_world_digest(w) == restored_digest);
    bad = save;
    bad.hp = -1;
    CHECK(!inq_world_save_restore(w, &bad, 800u, 600u));
    CHECK(inq_world_digest(w) == restored_digest);
    bad = save;
    bad.stamina = -1;
    CHECK(!inq_world_save_restore(w, &bad, 800u, 600u));
    CHECK(inq_world_digest(w) == restored_digest);
    bad = save;
    bad.mana = -1;
    CHECK(!inq_world_save_restore(w, &bad, 800u, 600u));
    CHECK(inq_world_digest(w) == restored_digest);

    bad = save;
    bad.hp = save.max_hp + 1;
    CHECK(!inq_world_save_restore(w, &bad, 800u, 600u));
    CHECK(inq_world_digest(w) == restored_digest);
    bad = save;
    bad.stamina = save.max_stamina + 1;
    CHECK(!inq_world_save_restore(w, &bad, 800u, 600u));
    CHECK(inq_world_digest(w) == restored_digest);
    bad = save;
    bad.mana = save.max_mana + 1;
    CHECK(!inq_world_save_restore(w, &bad, 800u, 600u));
    CHECK(inq_world_digest(w) == restored_digest);

    bad_npc = save.npcs[0];
    bad_npc.hp = bad_npc.max_hp + 1;
    bad = save;
    bad.npcs = &bad_npc;
    CHECK(!inq_world_save_restore(w, &bad, 800u, 600u));
    CHECK(inq_world_digest(w) == restored_digest);

    bad_npc = save.npcs[0];
    bad_npc.dead = true;
    bad_npc.max_hp = 20;
    bad_npc.hp = 5;
    bad_npc.combat_state = INQ_NPC_DEAD;
    bad_npc.moving = false;
    CHECK(!inq_world_save_restore(w, &bad, 800u, 600u));
    CHECK(inq_world_digest(w) == restored_digest);

    bad_npc = save.npcs[0];
    bad_npc.dead = true;
    bad_npc.hp = 0;
    bad_npc.combat_state = INQ_NPC_CHASE;
    bad_npc.moving = false;
    CHECK(!inq_world_save_restore(w, &bad, 800u, 600u));
    CHECK(inq_world_digest(w) == restored_digest);

    bad_npc = save.npcs[0];
    bad_npc.dead = true;
    bad_npc.hp = 0;
    bad_npc.combat_state = INQ_NPC_DEAD;
    bad_npc.moving = true;
    CHECK(!inq_world_save_restore(w, &bad, 800u, 600u));
    CHECK(inq_world_digest(w) == restored_digest);

    bad_npc = save.npcs[0];
    bad_npc.dead = false;
    bad_npc.combat_state = INQ_NPC_DEAD;
    CHECK(!inq_world_save_restore(w, &bad, 800u, 600u));
    CHECK(inq_world_digest(w) == restored_digest);

    bad_npc = save.npcs[0];
    bad_npc.dead = false;
    bad_npc.max_hp = 20;
    bad_npc.hp = 0;
    CHECK(!inq_world_save_restore(w, &bad, 800u, 600u));
    CHECK(inq_world_digest(w) == restored_digest);

    CHECK(w->npc_count == 1u && w->npcs[0].x == 310 && w->npcs[0].y == 420 &&
          w->npcs[0].dir == 5u && w->npcs[0].moving && w->npcs[0].wp_index == 2u &&
          w->npcs[0].wait_ticks == 7u && w->npcs[0].anim_tick == 11u);
    CHECK(strcmp(w->level_name, "testarea") == 0);
    CHECK(w->player_x == 120 && w->player_y == 240 && w->player_dir == 3u);
    CHECK(w->player_x_q16 == 120 * INT64_C(65536));
    CHECK(w->player_y_q16 == 240 * INT64_C(65536));
    CHECK(w->player_moving && w->has_target && w->target_x == 400 && w->target_y == 500);
    CHECK(w->path_count == 2u && w->path_index == 1u);
    CHECK(w->path[0].x == 200 && w->path[0].y == 300);
    CHECK(w->path[1].x == 400 && w->path[1].y == 500);
    CHECK(w->move_dir_x == 1 && w->move_dir_y == -1);
    CHECK(w->hp == 77 && w->max_hp == 100);
    CHECK(w->stamina == 65 && w->max_stamina == 100);
    CHECK(w->mana == 42 && w->max_mana == 100);
    CHECK(w->gold == 88 && w->exp == 150 && w->reputation == 12);
    CHECK(w->journal_tab == 1u && w->hotbar_slot == 4u && w->tick == 99u);
    CHECK(w->journal_detail_scroll == 3);
    CHECK(w->inventory_count == 1u);
    CHECK(w->log_count == 1u && strcmp(w->log_lines[0], "Saved entry") == 0);
    CHECK(w->script_flag_count == 1u && w->quest_count == 1u);
    CHECK(w->note_count == 1u && w->level_delta_count == 1u);
    CHECK(!w->dlg.active && w->pending_ui_action == INQ_WORLD_UI_NONE);
    result = 0;
cleanup:
    inq_world_save_free(&save);
    inq_world_destroy(w);
    free(w);
    return result;
}

static size_t combat_inventory_index(const struct inq_world *w, const char *id)
{
    size_t i = 0u;
    while (i < w->inventory_count && strcmp(w->inventory[i].item_id, id) != 0)
        ++i;
    return i;
}

static int test_world_combat_and_spells(void)
{
    static const struct inq_item_def items[] = {
        { .name = "KozenaZbroj", .type = 0, .quality = 12 },
        { .name = "PlatovaZbroj", .type = 0, .quality = 30, .req_level = 1 },
        { .name = "Tesak", .type = 2, .hit_min = 8, .hit_max = 14 },
        { .name = "Obourucak", .type = 2, .hit_min = 12, .hit_max = 20, .two_handed = true },
        { .name = "PestniStit", .type = 1, .quality = 5 },
        { .name = "Lektvar", .type = 3, .potion_type = 0 },
        { .name = "ManaPot", .type = 3, .potion_type = 1 },
        { .name = "RingOne", .type = 11 },
        { .name = "RingTwo", .type = 11 },
        { .name = "../evil", .type = 0, .quality = 1 },
    };
    static const char dlg[] =
        "<P><N><text id=\"000\"/>"
        "<P><text id=\"001\"/><action>attack; eod</action></P>"
        "<P><text id=\"002\"/><action>grpattack; eod</action></P>"
        "</N></P>";
    static const char dlt[] =
        "<strings><string id=\"000\">Halt.</string>"
        "<string id=\"001\">Challenge this guard.</string>"
        "<string id=\"002\">Challenge both guards.</string></strings>";
    static const char xp_dlg[] =
        "<P><N><text id=\"000\"/>"
        "<P><text id=\"001\"/><action>addexp 600; eod</action></P>"
        "<P><text id=\"002\"/><action>addexp 600; getmoney 999999; eod</action></P>"
        "</N></P>";
    static const char xp_dlt[] =
        "<strings><string id=\"000\">Claim experience.</string>"
        "<string id=\"001\">Accept the reward.</string>"
        "<string id=\"002\">Accept the reward and pay the fee.</string></strings>";
    static const struct dialogue_archive_file files[] = {
        { "combat_pal.dlg", dlg, sizeof dlg - 1u, DIALOGUE_DLG },
        { "combat_pal.dlt", dlt, sizeof dlt - 1u, DIALOGUE_DLG },
        { "xp_pal.dlg", xp_dlg, sizeof xp_dlg - 1u, DIALOGUE_DLG },
        { "xp_pal.dlt", xp_dlt, sizeof xp_dlt - 1u, DIALOGUE_DLG },
    };
    int result = 1;
    struct dialogue_archive_paths paths = {0};
    struct inq_world_save save = {0};
    struct inq_world_save big = {0};
    struct inq_world *tmp = NULL;
    struct inq_world *w = calloc(1, sizeof *w);
    CHECK(w != NULL);
    inq_world_combat_default_vitals(INQ_CLASS_PALADIN, &w->max_hp, &w->max_stamina, &w->max_mana);
    w->hp = w->max_hp;
    w->stamina = w->max_stamina;
    w->mana = w->max_mana;
    strcpy(w->level_name, "combat_test");
    w->active_npc_index = w->pending_index = -1;
    w->itm_db.items = malloc(sizeof items);
    CHECK(w->itm_db.items != NULL);
    w->itm_db.count = 2u;
    memcpy(w->itm_db.items, items, w->itm_db.count * sizeof items[0]);
    w->has_itm_db = true;
    inq_world_combat_reset_player(w);
    CHECK(w->equip[INQ_EQUIP_WEAPON][0] == '\0');
    CHECK(w->equip[INQ_EQUIP_SHIELD][0] == '\0');
    CHECK(!inq_world_combat_has_nondefault_state(w));
    CHECK(inq_world_save_capture(w, &save));
    CHECK(inq_world_save_restore(w, &save, 800u, 600u));
    CHECK(w->equip[INQ_EQUIP_WEAPON][0] == '\0' && w->equip[INQ_EQUIP_SHIELD][0] == '\0');
    CHECK(!inq_world_combat_has_nondefault_state(w));

    char long_id[56];
    memset(long_id, 'a', sizeof long_id - 1u);
    long_id[sizeof long_id - 1u] = '\0';
    w->itm_db.items[2] = items[0];
    strcpy(w->itm_db.items[2].name, long_id);
    w->itm_db.count = 3u;
    CHECK(inq_itm_find(&w->itm_db, long_id) == &w->itm_db.items[2]);
    CHECK(!inq_world_combat_valid_equip_slot(w, INQ_EQUIP_ARMOR, long_id));

    memcpy(w->itm_db.items, items, sizeof items);
    w->itm_db.count = sizeof items / sizeof items[0];
    inq_world_combat_reset_player(w);
    w->hp = w->max_hp = 100;
    w->stamina = w->max_stamina = 100;
    w->mana = w->max_mana = 100;

    CHECK(inq_world_add_inventory(w, "RingOne", "Ring one", 1u));
    CHECK(inq_world_add_inventory(w, "RingTwo", "Ring two", 1u));
    CHECK(inq_world_use_or_equip_inv(w, combat_inventory_index(w, "RingOne")));
    CHECK(inq_world_use_or_equip_inv(w, combat_inventory_index(w, "RingTwo")));
    CHECK(strcmp(w->equip[INQ_EQUIP_RING], "RingOne") == 0 &&
          strcmp(w->equip[INQ_EQUIP_RING2], "RingTwo") == 0);
    CHECK(inq_world_unequip_slot(w, INQ_EQUIP_RING2));
    CHECK(w->equip[INQ_EQUIP_RING2][0] == '\0' &&
          combat_inventory_index(w, "RingTwo") < w->inventory_count);
    CHECK(inq_world_equip_inv_to_slot(w, combat_inventory_index(w, "RingTwo"), INQ_EQUIP_RING2));
    CHECK(strcmp(w->equip[INQ_EQUIP_RING2], "RingTwo") == 0);
    CHECK(inq_world_add_inventory(w, "KozenaZbroj", "Leather armor", 1u));
    CHECK(!inq_world_equip_inv_to_slot(w, combat_inventory_index(w, "KozenaZbroj"), INQ_EQUIP_RING2));
    CHECK(strcmp(w->equip[INQ_EQUIP_RING2], "RingTwo") == 0);
    CHECK(inq_world_unequip_slot(w, INQ_EQUIP_RING2));
    CHECK(w->equip[INQ_EQUIP_RING2][0] == '\0' &&
          combat_inventory_index(w, "RingTwo") < w->inventory_count);
    CHECK(inq_world_unequip_slot(w, INQ_EQUIP_RING));
    memset(w->inventory, 0, sizeof w->inventory);
    w->inventory_count = 0u;

    CHECK(inq_world_add_inventory(w, "../evil", "Evil", 1u));
    CHECK(!inq_world_use_or_equip_inv(w, combat_inventory_index(w, "../evil")));
    CHECK(w->inventory_count == 1u && w->equip[INQ_EQUIP_ARMOR][0] == '\0');
    w->inventory[0] = (struct inq_world_inv_item){ 0 };
    w->inventory_count = 0u;

    const int32_t base_armor = inq_world_player_armor(w);
    CHECK(inq_world_add_inventory(w, "KozenaZbroj", "Leather armor", 1u));
    CHECK(inq_world_add_inventory(w, "PlatovaZbroj", "Plate armor", 1u));
    CHECK(inq_world_add_inventory(w, "Lektvar", "Health potion", 2u));
    CHECK(inq_world_add_inventory(w, "ManaPot", "Mana potion", 1u));
    CHECK(inq_world_use_or_equip_inv(w, combat_inventory_index(w, "KozenaZbroj")));
    CHECK(inq_world_player_armor(w) == base_armor + 12);
    CHECK(inq_world_use_or_equip_inv(w, combat_inventory_index(w, "PlatovaZbroj")));
    CHECK(strcmp(w->equip[INQ_EQUIP_ARMOR], "PlatovaZbroj") == 0);
    CHECK(inq_world_player_armor(w) == base_armor + 30);
    CHECK(combat_inventory_index(w, "KozenaZbroj") < w->inventory_count);
    CHECK(combat_inventory_index(w, "PlatovaZbroj") == w->inventory_count);
    CHECK(inq_world_unequip_slot(w, INQ_EQUIP_ARMOR));
    CHECK(w->equip[INQ_EQUIP_ARMOR][0] == '\0');
    CHECK(inq_world_player_armor(w) == base_armor);
    size_t item = combat_inventory_index(w, "PlatovaZbroj");
    CHECK(item < w->inventory_count && w->inventory[item].count == 1u);

    w->hp = 0;
    CHECK(!inq_world_use_or_equip_inv(w, item));
    CHECK(!inq_world_unequip_slot(w, INQ_EQUIP_WEAPON));
    CHECK(w->equip[INQ_EQUIP_ARMOR][0] == '\0');
    CHECK(strcmp(w->equip[INQ_EQUIP_WEAPON], "Tesak") == 0);

    w->hp = 50;
    w->mana = 40;
    CHECK(inq_world_use_or_equip_inv(w, combat_inventory_index(w, "Lektvar")));
    item = combat_inventory_index(w, "Lektvar");
    CHECK(w->hp == 85 && item < w->inventory_count && w->inventory[item].count == 1u);
    const size_t bag_count = w->inventory_count;
    CHECK(inq_world_use_or_equip_inv(w, combat_inventory_index(w, "ManaPot")));
    CHECK(w->mana == 75 && w->inventory_count == bag_count - 1u);
    CHECK(combat_inventory_index(w, "ManaPot") == w->inventory_count);

    CHECK(strcmp(w->equip[INQ_EQUIP_WEAPON], "Tesak") == 0);
    CHECK(strcmp(w->equip[INQ_EQUIP_SHIELD], "PestniStit") == 0);
    CHECK(inq_world_add_inventory(w, "Obourucak", "Two-hander", 1u));
    CHECK(inq_world_use_or_equip_inv(w, combat_inventory_index(w, "Obourucak")));
    CHECK(strcmp(w->equip[INQ_EQUIP_WEAPON], "Obourucak") == 0);
    CHECK(w->equip[INQ_EQUIP_SHIELD][0] == '\0');
    CHECK(combat_inventory_index(w, "Tesak") < w->inventory_count);
    CHECK(combat_inventory_index(w, "PestniStit") < w->inventory_count);
    CHECK(inq_world_use_or_equip_inv(w, combat_inventory_index(w, "PestniStit")));
    CHECK(strcmp(w->equip[INQ_EQUIP_SHIELD], "PestniStit") == 0);
    CHECK(w->equip[INQ_EQUIP_WEAPON][0] == '\0');
    CHECK(combat_inventory_index(w, "Obourucak") < w->inventory_count);
    CHECK(inq_world_use_or_equip_inv(w, combat_inventory_index(w, "Tesak")));

    const size_t clean_count = w->inventory_count;
    struct inq_world_inv_item clean_inventory[INQ_WORLD_MAX_INVENTORY];
    memcpy(clean_inventory, w->inventory, sizeof clean_inventory);
    for (size_t i = 0u; i < INQ_WORLD_MAX_INVENTORY - clean_count; ++i) {
        char id[sizeof w->inventory[0].item_id];
        snprintf(id, sizeof id, "Fill_%zu", i);
        CHECK(inq_world_add_inventory(w, id, NULL, 1u));
    }
    item = combat_inventory_index(w, "Obourucak");
    CHECK(item < w->inventory_count && w->inventory[item].count == 1u);
    CHECK(w->inventory_count == INQ_WORLD_MAX_INVENTORY);
    CHECK(!inq_world_use_or_equip_inv(w, item));
    CHECK(strcmp(w->equip[INQ_EQUIP_WEAPON], "Tesak") == 0);
    CHECK(strcmp(w->equip[INQ_EQUIP_SHIELD], "PestniStit") == 0);
    CHECK(w->inventory_count == INQ_WORLD_MAX_INVENTORY);
    CHECK(strcmp(w->inventory[item].item_id, "Obourucak") == 0 &&
          w->inventory[item].count == 1u);
    w->inventory[clean_count] = (struct inq_world_inv_item){
        .item_id = "Tesak", .vis_name = "Sword", .count = 1u,
    };
    CHECK(inq_world_use_or_equip_inv(w, item));
    CHECK(strcmp(w->equip[INQ_EQUIP_WEAPON], "Obourucak") == 0);
    CHECK(w->equip[INQ_EQUIP_SHIELD][0] == '\0');
    const size_t t_idx = combat_inventory_index(w, "Tesak");
    CHECK(t_idx < w->inventory_count && w->inventory[t_idx].count == 2u);
    CHECK(combat_inventory_index(w, "PestniStit") < w->inventory_count);
    CHECK(w->inventory_count == INQ_WORLD_MAX_INVENTORY);

    memcpy(w->inventory, clean_inventory, sizeof clean_inventory);
    w->inventory_count = clean_count;
    strcpy(w->equip[INQ_EQUIP_WEAPON], "Tesak");
    strcpy(w->equip[INQ_EQUIP_SHIELD], "PestniStit");

    w->player_x = w->player_y = 200;
    w->player_x_q16 = w->player_y_q16 = 200 * INT64_C(65536);
    w->npc_count = 2u;
    w->npcs[0] = (struct inq_world_npc){
        .id = "melee", .chr_index = -1, .x = 340, .y = 200,
        .x_q16 = 340 * INT64_C(65536), .y_q16 = 200 * INT64_C(65536),
        .hostile = true, .hp = 30, .max_hp = 30, .attack_min = 6, .attack_max = 8,
        .exp_gain = 260, .min_money = 12, .max_money = 12, .vis_range = 320,
        .combat_state = INQ_NPC_IDLE,
    };
    w->npcs[1] = (struct inq_world_npc){
        .id = "ranged", .chr_index = -1, .map_index = 1u, .x = 320, .y = 200,
        .x_q16 = 320 * INT64_C(65536), .y_q16 = 200 * INT64_C(65536),
        .hostile = true, .hp = 200, .max_hp = 200, .vis_range = 50,
        .combat_state = INQ_NPC_IDLE,
    };
    struct inq_world_npc *melee = &w->npcs[0];
    const struct inq_world_npc initial_melee = *melee;
    const uint64_t ch0 = inq_world_combat_hash(w);
    ++melee->armor;
    CHECK(inq_world_combat_hash(w) != ch0);
    melee->armor = initial_melee.armor;
    ++melee->attack_min;
    CHECK(inq_world_combat_hash(w) != ch0);
    melee->attack_min = initial_melee.attack_min;
    ++melee->attack_max;
    CHECK(inq_world_combat_hash(w) != ch0);
    melee->attack_max = initial_melee.attack_max;
    ++melee->vis_range;
    CHECK(inq_world_combat_hash(w) != ch0);
    melee->vis_range = initial_melee.vis_range;
    melee->map_index = 2u;
    CHECK(inq_world_combat_hash(w) != ch0);
    melee->map_index = initial_melee.map_index;
    CHECK(inq_world_combat_hash(w) == ch0);

    w->objects = calloc(1u, sizeof *w->objects);
    CHECK(w->objects != NULL);
    w->objects[0] = (struct inq_world_object){
        .kind = INQ_OBJ_DOOR, .x = 240, .y = 200, .opened = false,
    };
    w->object_count = 1u;
    w->object_cap = 1u;
    /* A three-unit chase step from x = 277 reaches the door's radius. */
    melee->x = 277;
    melee->x_q16 = 277 * INT64_C(65536);
    inq_world_step(w, 800u, 600u);
    CHECK(melee->x == 277 && melee->y == 200 && !melee->moving);

    melee->x = 280;
    melee->x_q16 = 280 * INT64_C(65536);
    w->player_x = 225;
    w->player_x_q16 = 225 * INT64_C(65536);
    const int32_t door_hp = w->hp;
    inq_world_step(w, 800u, 600u);
    CHECK(w->hp == door_hp && melee->x > 276 && melee->x <= 280 && melee->y == 200);
    melee->x = 280;
    melee->x_q16 = 280 * INT64_C(65536);
    w->attack_cd = 0;
    CHECK(!inq_world_combat_attack_npc(w, 0u));
    CHECK(w->attack_cd == 0);
    w->objects[0].opened = true;
    inq_world_step(w, 800u, 600u);
    CHECK(w->hp < door_hp && melee->combat_state == INQ_NPC_ATTACK);
    CHECK(inq_world_combat_attack_npc(w, 0u));

    w->player_x = 200;
    w->player_x_q16 = 200 * INT64_C(65536);
    w->hp = door_hp;
    *melee = initial_melee;
    w->attack_cd = 0;
    w->objects[0].opened = false;
    struct inq_world_npc *ranged = &w->npcs[1];
    const struct inq_world_npc initial_ranged = *ranged;
    ranged->x = 280;
    ranged->x_q16 = 280 * INT64_C(65536);
    w->mana = w->max_mana;
    CHECK(inq_world_cast_spell(w, 8u, 280, 200));
    for (unsigned tick = 0u; tick < 32u && !w->projs[0].impacted; ++tick)
        inq_world_step(w, 800u, 600u);
    CHECK(w->projs[0].active && w->projs[0].impacted);
    CHECK(w->projs[0].x < 240 && w->projs[0].anim_tick == 0u);
    CHECK(ranged->hp == initial_ranged.hp);
    inq_world_step(w, 800u, 600u);
    CHECK(w->projs[0].active && w->projs[0].anim_tick == 1u);
    inq_world_step(w, 800u, 600u);
    CHECK(w->projs[0].active && w->projs[0].anim_tick == 2u);
    w->projs[0] = (struct inq_world_projectile){ 0 };
    w->object_count = 0u;
    *ranged = initial_ranged;
    *melee = initial_melee;

    {
        struct inq_mps_vert verts[] = {
            { .x = 1000, .y = 1000 },
            { .x = 1020, .y = 1000 },
            { .x = 1020, .y = 1020 },
        };
        struct inq_mps_poly poly = {
            .vert_count = 3u, .min_x = 1000, .min_y = 1000, .max_x = 1020, .max_y = 1020,
        };
        const struct inq_mps saved_mps = w->level_mps;
        w->level_mps = (struct inq_mps){
            .polys = &poly, .poly_count = 1u, .verts = verts, .vert_count = 3u,
        };
        w->has_level_mps = true;
        melee->x = melee->y = 200;
        melee->x_q16 = melee->y_q16 = 200 * INT64_C(65536);
        melee->moving = true;
        inq_world_step(w, 800u, 600u);
        w->has_level_mps = false;
        w->level_mps = saved_mps;
        CHECK(!melee->moving && melee->x == 200 && melee->y == 200);
        *melee = initial_melee;
    }

    inq_world_step(w, 800u, 600u);
    CHECK(w->npcs[0].x < 340 && w->npcs[0].combat_state == INQ_NPC_CHASE);
    for (unsigned tick = 0u; tick < 120u && w->hp >= 85; ++tick)
        inq_world_step(w, 800u, 600u);
    CHECK(w->npcs[0].y == w->player_y && abs(w->npcs[0].x - w->player_x) <= 56);
    CHECK(w->hp < 85 && w->npcs[0].combat_state == INQ_NPC_ATTACK);

    melee->hp = melee->max_hp = 80;
    melee->attack_cd = 0u;
    w->attack_cd = 0;
    w->tick = 0u;
    CHECK(inq_world_combat_attack_npc(w, 0u));
    CHECK(melee->combat_state == INQ_NPC_HIT && melee->state_ticks == 8u && !melee->moving);
    const int32_t hit_x = melee->x, hit_y = melee->y, hit_hp = w->hp;
    inq_world_step(w, 800u, 600u);
    CHECK(melee->combat_state == INQ_NPC_HIT && melee->state_ticks == 7u && !melee->moving);
    CHECK(melee->x == hit_x && melee->y == hit_y && w->hp == hit_hp);
    melee->attack_cd = 28u;
    for (unsigned tick = 0u; tick < 7u; ++tick)
        inq_world_step(w, 800u, 600u);
    CHECK(melee->state_ticks == 0u && melee->combat_state != INQ_NPC_HIT);
    melee->hp = melee->max_hp = 30;

    w->attack_cd = 0;
    for (unsigned hit = 0u; hit < 10u && !w->npcs[0].dead; ++hit) {
        CHECK(inq_world_combat_attack_npc(w, 0u));
        CHECK(w->attack_cd > 0 && !inq_world_combat_attack_npc(w, 0u));
        for (unsigned tick = 0u; tick < 32u && w->attack_cd > 0; ++tick)
            inq_world_step(w, 800u, 600u);
        CHECK(w->attack_cd == 0);
    }
    CHECK(w->npcs[0].dead && w->npcs[0].hp == 0 &&
          w->npcs[0].combat_state == INQ_NPC_DEAD);
    CHECK(w->exp >= 260 && w->level >= 2 && w->stat_points >= 3 && w->gold >= 12);

    const int32_t points = w->stat_points;
    const int32_t str = w->str, dex = w->dex, con = w->con;
    const int32_t max_hp = w->max_hp, max_sta = w->max_stamina;
    CHECK(inq_world_spend_stat(w, 0u) && w->str == str + 1);
    CHECK(w->max_hp == max_hp + 2 && w->max_stamina == max_sta + 1);
    CHECK(inq_world_spend_stat(w, 1u) && w->dex == dex + 1);
    CHECK(w->max_hp == max_hp + 2 && w->max_stamina == max_sta + 2);
    CHECK(inq_world_spend_stat(w, 2u) && w->con == con + 1);
    CHECK(w->max_hp == max_hp + 5 && w->max_stamina == max_sta + 4);
    CHECK(w->stat_points == points - 3);

    w->hp = w->stamina = 30;
    for (uint8_t slot = 0u; slot < 5u; ++slot) {
        int32_t low, high, buffed_low, buffed_high;
        const int32_t armor = inq_world_player_armor(w);
        inq_world_player_dmg_range(w, &low, &high);
        w->mana = w->max_mana;
        inq_world_select_spell(w, slot);
        CHECK(w->selected_spell == slot);
        CHECK(inq_world_cast_spell(w, slot, w->player_x, w->player_y));
        CHECK(w->mana == w->max_mana - inq_world_spell_mana_cost(slot));
        inq_world_player_dmg_range(w, &buffed_low, &buffed_high);
        switch (slot) {
        case 0: CHECK(w->hp > 30 && w->hp <= w->max_hp); break;
        case 1: CHECK(w->stamina > 30 && w->stamina <= w->max_stamina); break;
        case 2:
            CHECK(w->buff_bless_ticks > 0u && buffed_low > low && buffed_high > high);
            break;
        case 3: CHECK(w->buff_shield_ticks > 0u && inq_world_player_armor(w) > armor); break;
        case 4:
            CHECK(w->buff_fire_ticks > 0u && buffed_low > low && buffed_high > high);
            break;
        }
    }

    CHECK(w->npcs[1].x == 320 && w->npcs[1].y == 200 && w->npcs[1].hp == 200);
    for (uint8_t slot = 5u; slot <= 8u; ++slot) {
        const int32_t hp = w->npcs[1].hp;
        w->mana = w->max_mana;
        inq_world_select_spell(w, slot);
        CHECK(w->selected_spell == slot);
        if (slot == 8u) {
            const struct inq_input_cmd cmd = {
                .kind = INQ_CMD_SECONDARY_ACTION, .param = 1u,
                .x = 320 - w->cam_x, .y = 200 - w->cam_y,
            };
            CHECK(inq_world_apply_cmd(w, &cmd, 800u, 600u));
        } else {
            CHECK(inq_world_cast_spell(w, slot, 320, 200));
        }
        CHECK(w->mana == w->max_mana - inq_world_spell_mana_cost(slot));
        const struct inq_world_projectile *proj = &w->projs[0];
        CHECK(proj->active && proj->spell_slot == slot && !proj->impacted);
        inq_world_step(w, 800u, 600u);
        CHECK(proj->active && !proj->impacted && proj->dist_traveled > 0u);
        CHECK(w->npcs[1].hp == hp);
        for (unsigned tick = 0u; tick < 32u && !proj->impacted; ++tick)
            inq_world_step(w, 800u, 600u);
        CHECK(proj->active && proj->impacted && w->npcs[1].hp < hp);
        for (unsigned tick = 0u; tick < 16u && proj->active; ++tick)
            inq_world_step(w, 800u, 600u);
        CHECK(!proj->active);
    }

    item = combat_inventory_index(w, "Lektvar");
    CHECK(item < w->inventory_count);
    w->hp = 0;
    w->tick = 29u;
    inq_world_step(w, 800u, 600u);
    CHECK(w->tick == 30u && w->hp == 0);
    CHECK(!inq_world_use_or_equip_inv(w, item) && w->hp == 0);
    w->stat_points = 1;
    CHECK(!inq_world_spend_stat(w, 2u));
    CHECK(w->hp == 0 && w->stat_points == 1);

    w->hp = w->max_hp = 100;
    w->mana = w->max_mana;
    CHECK(w->player_x == 200 && w->player_y == 200);
    CHECK(w->npcs[1].x == 320 && w->npcs[1].y == 200 &&
          !w->npcs[1].dead && w->npcs[1].hostile && w->npcs[1].vis_range == 50);
    w->npcs[1].hp = w->npcs[1].max_hp = 200;
    const int32_t pre_hp = w->npcs[1].hp;
    CHECK(inq_world_cast_spell(w, 8u, 320, 200));
    inq_world_step(w, 800u, 600u);
    CHECK(w->projs[0].active && !w->projs[0].impacted);
    const struct inq_world_projectile flying = w->projs[0];
    const int32_t player_hp = w->hp;
    /* Put the player within melee range of the hostile NPC. */
    w->player_x = 270;
    w->player_x_q16 = 270 * INT64_C(65536);
    ranged->attack_cd = 0u;
    CHECK(inq_world_segment_walkable(w, ranged->x, ranged->y, w->player_x, w->player_y));
    w->dlg.active = true;
    inq_world_step(w, 800u, 600u);
    CHECK(w->dlg.active && w->hp == player_hp && ranged->attack_cd == 0u);
    CHECK(w->projs[0].active && !w->projs[0].impacted);
    CHECK(w->projs[0].x == flying.x && w->projs[0].y == flying.y &&
          w->projs[0].dist_traveled == flying.dist_traveled);
    w->dlg.active = false;
    w->player_x = 200;
    w->player_x_q16 = 200 * INT64_C(65536);
    CHECK(inq_world_save_capture(w, &save));
    CHECK(save.projs[0].active && !save.projs[0].impacted && save.projs[0].spell_slot == 8u &&
          strcmp(save.projs[0].proj_name, "goraphiel") == 0);
    {
        struct inq_world_save bad = save;
        bad.projs[0].dir = 8u;
        CHECK(!inq_world_save_restore(w, &bad, 800u, 600u));
        bad.projs[0] = save.projs[0];
        bad.projs[0].spell_slot = 7u;
        strcpy(bad.projs[0].proj_name, "bogus_missing");
        CHECK(!inq_world_save_restore(w, &bad, 800u, 600u));
        bad.projs[0].spell_slot = 0u;
        strcpy(bad.projs[0].proj_name, "fireball");
        CHECK(!inq_world_save_restore(w, &bad, 800u, 600u));

        bad.projs[0] = save.projs[0];
        bad.projs[0].vx = 0;
        bad.projs[0].vy = 0;
        bad.projs[0].vx_q16 = 1;
        bad.projs[0].vy_q16 = 0;
        CHECK(!inq_world_save_restore(w, &bad, 800u, 600u));
        bad.projs[0].vx = 10;
        CHECK(!inq_world_save_restore(w, &bad, 800u, 600u));
        bad.projs[0].vx = 0;
        bad.projs[0].vx_q16 = 1000 * INT64_C(65536);
        CHECK(!inq_world_save_restore(w, &bad, 800u, 600u));
    }
    {
        CHECK(save.npc_count == 2u && save.npcs[0].dead && save.npcs[0].max_hp > 0);
        CHECK(save.level_delta_count == 1u && save.level_deltas[0].kind == 4u &&
              save.level_deltas[0].val == 1u &&
              save.level_deltas[0].map_index == save.npcs[0].map_index &&
              strcmp(save.level_deltas[0].level_name, save.level_name) == 0);
        struct inq_world_npc revived_npcs[] = { save.npcs[0], save.npcs[1] };
        struct inq_world_save bad = save;
        revived_npcs[0].dead = false;
        revived_npcs[0].hp = revived_npcs[0].max_hp;
        revived_npcs[0].combat_state = INQ_NPC_IDLE;
        bad.npcs = revived_npcs;
        CHECK(!inq_world_save_restore(w, &bad, 800u, 600u));

        bad = save;
        bad.level_delta_count = 0u;
        CHECK(!inq_world_save_restore(w, &bad, 800u, 600u));
    }
    {
        struct inq_world_save bad_2h = save;
        strcpy(bad_2h.equip[INQ_EQUIP_WEAPON], "Obourucak");
        strcpy(bad_2h.equip[INQ_EQUIP_SHIELD], "PestniStit");
        CHECK(!inq_world_save_restore(w, &bad_2h, 800u, 600u));
    }
    memset(w->projs, 0, sizeof w->projs);
    CHECK(inq_world_save_restore(w, &save, 800u, 600u));
    CHECK(w->projs[0].active && w->projs[0].spell_slot == 8u && !w->projs[0].impacted);
    for (unsigned tick = 0u; tick < 32u && !w->projs[0].impacted; ++tick)
        inq_world_step(w, 800u, 600u);
    CHECK(w->projs[0].impacted && w->npcs[1].hp < pre_hp);

    w->npc_count = 4u;
    w->npcs[2] = (struct inq_world_npc){
        .id = "guard_a", .dialogue = "combat", .chr_index = -1, .map_index = 2u,
        .x = 210, .y = 200, .alignment = 10, .hp = 20, .max_hp = 20,
    };
    w->npcs[3] = (struct inq_world_npc){
        .id = "guard_b", .dialogue = "combat", .chr_index = -1, .map_index = 3u,
        .x = 380, .y = 200, .alignment = 10, .hp = 20, .max_hp = 20,
    };
    CHECK(mount_dialogue_archive(w, &paths, files, sizeof files / sizeof files[0]));
    CHECK(inq_world_start_dialogue(w, 2u, 800u, 600u));
    CHECK(w->dlg.active && w->dlg.choice_count == 2u);
    CHECK(inq_world_dialogue_choose(w, 0u, 800u, 600u));
    CHECK(!w->dlg.active && w->npcs[2].hostile && !w->npcs[3].hostile);
    w->npcs[2].hostile = false;
    CHECK(inq_world_start_dialogue(w, 2u, 800u, 600u));
    CHECK(inq_world_dialogue_choose(w, 1u, 800u, 600u));
    CHECK(!w->dlg.active && w->npcs[2].hostile && w->npcs[3].hostile);

    CHECK(inq_world_save_capture(w, &save));
    w->level = w->stat_points = w->str = w->dex = w->con = w->intel = w->cha = -1;
    memset(w->equip, 0, sizeof w->equip);
    for (size_t i = 0u; i < w->npc_count; ++i) {
        w->npcs[i].dead = !save.npcs[i].dead;
        w->npcs[i].hostile = !save.npcs[i].hostile;
        w->npcs[i].hp = -1;
    }
    CHECK(inq_world_save_restore(w, &save, 800u, 600u));
    CHECK(w->level == save.level && w->stat_points == save.stat_points);
    CHECK(w->str == save.str && w->dex == save.dex && w->con == save.con &&
          w->intel == save.intel && w->cha == save.cha);
    CHECK(memcmp(w->equip, save.equip, sizeof w->equip) == 0);
    CHECK(w->npc_count == save.npc_count);
    for (size_t i = 0u; i < w->npc_count; ++i) {
        CHECK(w->npcs[i].dead == save.npcs[i].dead && w->npcs[i].hp == save.npcs[i].hp &&
              w->npcs[i].hostile == save.npcs[i].hostile &&
              w->npcs[i].combat_state == save.npcs[i].combat_state);
    }

    w->projs[0] = (struct inq_world_projectile){ 0 };
    w->npc_count = 2u;
    w->active_npc_index = -1;
    w->hp = w->max_hp = 100;
    w->mana = w->max_mana;
    ranged = &w->npcs[1];
    CHECK(w->player_x == 200 && w->player_y == 200);
    CHECK(!ranged->dead && ranged->hostile && ranged->x == 320 && ranged->y == 200);
    ranged->hp = ranged->max_hp = 5;
    ranged->exp_gain = 1000;
    CHECK(inq_world_cast_spell(w, 8u, 320, 200));
    CHECK(w->projs[0].active && !w->projs[0].impacted);
    const int32_t prev_level = w->level;
    w->hp = 0;
    for (unsigned tick = 0u; tick < 32u && !ranged->dead; ++tick)
        inq_world_step(w, 800u, 600u);
    CHECK(ranged->dead && w->level > prev_level && w->hp == 0);

    w->hp = w->max_hp;
    w->npc_count = 3u;
    strcpy(w->npcs[2].dialogue, "xp");
    w->npcs[2].hostile = false;
    w->gold = 0;
    const int32_t pre_level = w->level;
    const int32_t pre_stat = w->stat_points;
    const int32_t pre_max_hp = w->max_hp;
    const int32_t pre_exp = w->exp;
    CHECK(inq_world_start_dialogue(w, 2u, 800u, 600u));
    CHECK(w->dlg.choice_count == 2u);
    CHECK(!inq_world_dialogue_choose(w, 1u, 800u, 600u));
    CHECK(w->level == pre_level && w->stat_points == pre_stat &&
          w->max_hp == pre_max_hp && w->exp == pre_exp);
    inq_world_dialogue_close(w);

    CHECK(inq_world_start_dialogue(w, 2u, 800u, 600u));
    CHECK(inq_world_dialogue_choose(w, 0u, 800u, 600u));
    CHECK(w->level > pre_level && w->stat_points >= pre_stat + 3 && !w->dlg.active);

    w->player_x = w->player_y = 200;
    w->player_x_q16 = w->player_y_q16 = 200 * INT64_C(65536);
    w->hp = w->max_hp = 100;
    w->mana = w->max_mana;
    w->npc_count = 2u;
    *ranged = (struct inq_world_npc){
        .id = "ranged", .chr_index = -1, .map_index = 1u, .x = 268, .y = 200,
        .x_q16 = 268 * INT64_C(65536), .y_q16 = 200 * INT64_C(65536),
        .hostile = true, .hp = 100, .max_hp = 100, .vis_range = 50,
    };
    memset(w->projs, 0, sizeof w->projs);
    CHECK(inq_world_cast_spell(w, 8u, 268, 200));
    CHECK(w->projs[0].vx == 16 && w->projs[0].vy == 0);
    w->projs[0].max_range = 35u;
    /* Isolate direct collision from slot 8's splash damage. */
    w->projs[0].aoe_radius = 0;
    for (unsigned tick = 0u; tick < 3u && !w->projs[0].impacted; ++tick)
        inq_world_step(w, 800u, 600u);
    CHECK(w->projs[0].x <= 235 && w->projs[0].dist_traveled == 35u &&
          w->projs[0].impacted && ranged->hp == 100);

    const struct inq_world_npc ranged_before = *ranged;
    CHECK(w->npcs[0].dead && w->npcs[0].hp == 0 &&
          w->npcs[0].combat_state == INQ_NPC_DEAD);
    w->player_x = w->player_y = 200;
    w->player_x_q16 = w->player_y_q16 = 200 * INT64_C(65536);
    w->mana = w->max_mana;
    *ranged = (struct inq_world_npc){
        .id = "ranged", .chr_index = -1, .map_index = 1u, .x = 180, .y = 200,
        .x_q16 = 180 * INT64_C(65536), .y_q16 = 200 * INT64_C(65536),
        .hostile = true, .hp = 100, .max_hp = 100, .vis_range = 10,
    };
    w->projs[0] = (struct inq_world_projectile){0};
    CHECK(inq_world_cast_spell(w, 8u, 320, 200));
    w->projs[0].aoe_radius = 0;
    inq_world_step(w, 800u, 600u);
    inq_world_step(w, 800u, 600u);
    CHECK(ranged->hp == 100 && w->projs[0].active &&
          !w->projs[0].impacted && w->projs[0].x > 210);
    w->projs[0] = (struct inq_world_projectile){0};

    w->player_x = w->player_y = 200;
    w->player_x_q16 = w->player_y_q16 = 200 * INT64_C(65536);
    w->hp = w->max_hp = 100;
    w->mana = w->max_mana;
    w->npc_count = 2u;
    memset(w->projs, 0, sizeof w->projs);
    *ranged = (struct inq_world_npc){
        .id = "swept", .chr_index = -1, .map_index = 1u, .x = 224, .y = 227,
        .x_q16 = 224 * INT64_C(65536), .y_q16 = 227 * INT64_C(65536),
        .hostile = true, .hp = 100, .max_hp = 100, .vis_range = 10,
    };
    CHECK(inq_world_cast_spell(w, 8u, 320, 200));
    CHECK(w->projs[0].vx == 16 && w->projs[0].vy == 0);
    w->projs[0].aoe_radius = 0;
    /* At y = 200, x = 216 and 232 are sqrt(793) pixels away.
       Their midpoint is 27 pixels away, inside the 28-pixel hit radius. */
    inq_world_step(w, 800u, 600u);
    CHECK(!w->projs[0].impacted && w->projs[0].x == 216);
    inq_world_step(w, 800u, 600u);
    CHECK(w->projs[0].impacted && w->projs[0].x == 217 && ranged->hp < 100);

    memset(w->projs, 0, sizeof w->projs);
    w->mana = w->max_mana;
    *ranged = (struct inq_world_npc){
        .id = "ranged", .chr_index = -1, .map_index = 1u, .x = 353, .y = 200,
        .x_q16 = 353 * INT64_C(65536), .y_q16 = 200 * INT64_C(65536),
        .hostile = true, .hp = 100, .max_hp = 100, .vis_range = 10,
    };
    /* The target is between projectile steps, exactly 80 pixels from the NPC. */
    CHECK(inq_world_cast_spell(w, 8u, 273, 200));
    CHECK(w->projs[0].aoe_radius == 80);
    for (unsigned tick = 0u; tick < 16u && !w->projs[0].impacted; ++tick)
        inq_world_step(w, 800u, 600u);
    CHECK(w->projs[0].impacted && w->projs[0].x == 273 && w->projs[0].y == 200 &&
          ranged->hp < 100);

    const struct inq_world_npc melee_saved = w->npcs[0];
    w->npcs[0] = (struct inq_world_npc){
        .id = "melee", .chr_index = -1, .map_index = 0u, .x = 232, .y = 200,
        .x_q16 = 232 * INT64_C(65536), .y_q16 = 200 * INT64_C(65536),
        .hostile = true, .hp = 100, .max_hp = 100, .vis_range = 10,
    };
    *ranged = (struct inq_world_npc){
        .id = "ranged", .chr_index = -1, .map_index = 1u, .x = 212, .y = 227,
        .x_q16 = 212 * INT64_C(65536), .y_q16 = 227 * INT64_C(65536),
        .hostile = true, .hp = 100, .max_hp = 100, .vis_range = 10,
    };
    CHECK(w->player_x == 200 && w->player_y == 200);
    w->projs[0] = (struct inq_world_projectile){ 0 };
    w->mana = w->max_mana;
    /* The on-axis NPC's hit circle is entered first. */
    CHECK(inq_world_cast_spell(w, 8u, 320, 200));
    w->projs[0].aoe_radius = 0;
    inq_world_step(w, 800u, 600u);
    CHECK(w->projs[0].impacted && w->npcs[0].hp < 100 && ranged->hp == 100);
    w->npcs[0] = melee_saved;

    w->object_count = 1u;
    w->player_x = 195;
    w->player_x_q16 = 195 * INT64_C(65536);
    ranged->x = 202;
    ranged->y = 200;
    ranged->x_q16 = 202 * INT64_C(65536);
    ranged->y_q16 = 200 * INT64_C(65536);
    w->projs[0] = (struct inq_world_projectile){ 0 };
    w->mana = w->max_mana;
    /* The NPC is in front of the door, whose blocking radius begins at x = 204. */
    CHECK(inq_world_cast_spell(w, 8u, 280, 200));
    w->projs[0].aoe_radius = 0;
    inq_world_step(w, 800u, 600u);
    CHECK(w->projs[0].impacted && w->projs[0].x < 204 && ranged->hp < 100);
    w->object_count = 0u;

    w->player_x = 200;
    w->player_x_q16 = 200 * INT64_C(65536);
    *ranged = (struct inq_world_npc){
        .id = "ranged", .chr_index = -1, .map_index = 1u, .x = 280, .y = 200,
        .x_q16 = 280 * INT64_C(65536), .y_q16 = 200 * INT64_C(65536),
        .hostile = true, .hp = 100, .max_hp = 100, .vis_range = 10,
    };
    w->projs[0] = (struct inq_world_projectile){ 0 };
    w->mana = w->max_mana;
    CHECK(inq_world_cast_spell(w, 8u, 200, 200));
    CHECK(w->projs[0].aoe_radius == 80);
    inq_world_step(w, 800u, 600u);
    CHECK(w->projs[0].impacted && w->projs[0].x == 200 && w->projs[0].y == 200 &&
          w->projs[0].dist_traveled == 0u && ranged->hp < 100);
    w->projs[0] = (struct inq_world_projectile){ 0 };

    *ranged = (struct inq_world_npc){
        .id = "ranged", .chr_index = -1, .map_index = 1u, .x = 400, .y = 284,
        .x_q16 = 400 * INT64_C(65536), .y_q16 = 284 * INT64_C(65536),
        .hostile = true, .hp = 100, .max_hp = 100, .vis_range = 10,
    };
    w->mana = w->max_mana;
    /* The NPC sits exactly 80 pixels from the shallow-angle aim point. */
    CHECK(inq_world_cast_spell(w, 8u, 400, 204));
    CHECK(w->projs[0].aoe_radius == 80);
    for (unsigned tick = 0u; tick < 32u && !w->projs[0].impacted; ++tick)
        inq_world_step(w, 800u, 600u);
    CHECK(w->projs[0].impacted && w->projs[0].x == 400 && w->projs[0].y == 204 &&
          ranged->hp < 100);

    w->npc_count = 1u;
    w->projs[0] = (struct inq_world_projectile){
        .active = true, .x = 200, .y = 200, .vx = 16, .vy = 3,
        .max_range = 16u, .dist_traveled = 0u, .aoe_radius = 0,
        .spell_slot = 8u, .proj_name = "goraphiel",
    };
    inq_world_step(w, 800u, 600u);
    const int64_t pdx = (int64_t)w->projs[0].x - 200;
    const int64_t pdy = (int64_t)w->projs[0].y - 200;
    CHECK(w->projs[0].impacted && pdx * pdx + pdy * pdy <= 16 * 16);

    w->npc_count = 0u;
    struct inq_world_projectile *shot = &w->projs[0];
    CHECK(inq_world_segment_walkable(w, 200, 200, 216, 200));
    *shot = (struct inq_world_projectile){
        .active = true, .spell_slot = 7u, .proj_name = "fireball",
        .x = 200, .y = 200, .dir = 4u,
        .x_q16 = 200 * INT64_C(65536), .y_q16 = 200 * INT64_C(65536),
        .vx = 16, .vx_q16 = 16 * INT64_C(65536),
        .target_x = 195, .target_y = 200, .max_range = 240u, .aoe_radius = 64,
    };
    inq_world_step(w, 800u, 600u);
    CHECK(shot->active && !shot->impacted && shot->x == 216 && shot->y == 200);

    *shot = (struct inq_world_projectile){
        .active = true, .spell_slot = 7u, .proj_name = "fireball",
        .x = INT32_MAX - 2, .y = 200, .dir = 4u,
        .x_q16 = (INT32_MAX - 2) * INT64_C(65536), .y_q16 = 200 * INT64_C(65536),
        .vx = 10, .vx_q16 = 10 * INT64_C(65536),
        .target_x = INT32_MAX, .target_y = 300, .max_range = 240u, .aoe_radius = 64,
    };
    for (unsigned tick = 0u; tick < 2u && shot->active && !shot->impacted; ++tick)
        inq_world_step(w, 800u, 600u);
    CHECK(shot->impacted || !shot->active);

    /* A (7, 7) step is just under 10 px. Charging 10 px per tick expires early. */
    CHECK(inq_world_segment_walkable(w, 200, 200, 500, 500));
    *shot = (struct inq_world_projectile){
        .active = true, .spell_slot = 7u, .proj_name = "fireball",
        .x = 200, .y = 200, .dir = 5u,
        .x_q16 = 200 * INT64_C(65536), .y_q16 = 200 * INT64_C(65536),
        .vx = 7, .vy = 7, .vx_q16 = 7 * INT64_C(65536), .vy_q16 = 7 * INT64_C(65536),
        .target_x = 500, .target_y = 500, .max_range = 240u, .aoe_radius = 64,
    };
    for (unsigned tick = 0u; tick < 32u && shot->active && !shot->impacted; ++tick)
        inq_world_step(w, 800u, 600u);
    CHECK(shot->impacted || !shot->active);
    const double diag_x = (double)shot->x - 200.0, diag_y = (double)shot->y - 200.0;
    const double diag_dist_sq = diag_x * diag_x + diag_y * diag_y;
    CHECK(diag_dist_sq >= 238.0 * 238.0 && diag_dist_sq <= 240.0 * 240.0);

    {
        CHECK(!w->has_proj_db && w->proj_db.items == NULL && w->proj_db.count == 0u);
        struct inq_proj_detail detail = { .name = "fireball", .speed = 640, .range = 60 };
        w->proj_db = (struct inq_proj_db){ .items = &detail, .count = 1u };
        w->has_proj_db = true;
        w->projs[0] = (struct inq_world_projectile){0};
        w->mana = w->max_mana;
        const bool cast = inq_world_cast_spell(w, 7u, 500, 200);
        w->has_proj_db = false;
        w->proj_db = (struct inq_proj_db){0};
        CHECK(cast && shot->max_range == 60u);
        for (unsigned tick = 0u; tick < 32u && shot->active && !shot->impacted; ++tick)
            inq_world_step(w, 800u, 600u);
        CHECK(shot->impacted || !shot->active);
        CHECK(shot->dist_traveled_q16 <= (UINT64_C(60) << 16));
        const double dx = (double)shot->x - 200.0, dy = (double)shot->y - 200.0;
        CHECK(dx * dx + dy * dy <= 60.0 * 60.0);
        w->projs[0] = (struct inq_world_projectile){0};
    }

    w->npc_count = 2u;
    w->object_count = 1u;
    w->player_x = 190;
    w->player_x_q16 = 190 * INT64_C(65536);
    *ranged = (struct inq_world_npc){
        .id = "ranged", .chr_index = -1, .map_index = 1u, .x = 203, .y = 263,
        .x_q16 = 203 * INT64_C(65536), .y_q16 = 263 * INT64_C(65536),
        .hostile = true, .hp = 100, .max_hp = 100, .vis_range = 10,
    };
    w->projs[0] = (struct inq_world_projectile){ 0 };
    w->mana = w->max_mana;
    /* The NPC is within splash range of the door impact at x = 203. */
    CHECK(inq_world_cast_spell(w, 7u, 280, 200));
    CHECK(w->projs[0].aoe_radius == 64);
    inq_world_step(w, 800u, 600u);
    CHECK(w->projs[0].impacted && w->projs[0].x > 190 && w->projs[0].x < 204 &&
          ranged->hp < 100);
    w->projs[0] = (struct inq_world_projectile){ 0 };
    w->object_count = 0u;
    w->player_x = 200;
    w->player_x_q16 = 200 * INT64_C(65536);

    *ranged = (struct inq_world_npc){
        .id = "ranged", .chr_index = -1, .map_index = 1u, .x = 240, .y = 200,
        .x_q16 = 240 * INT64_C(65536), .y_q16 = 200 * INT64_C(65536),
        .hostile = true, .hp = 1, .max_hp = 10, .vis_range = 10,
        .exp_gain = 10, .min_money = -100, .max_money = 5,
    };
    w->attack_cd = 0u;
    const int32_t loot_gold_before = w->gold;
    CHECK(inq_world_combat_attack_npc(w, 1u));
    CHECK(ranged->dead && w->gold >= loot_gold_before);

    CHECK(!inq_world_combat_valid_equip_slot(w, INQ_EQUIP_COUNT, ""));
    const int32_t saved_str = w->str;
    const int32_t saved_sp = w->stat_points;
    w->str = INT32_MAX;
    w->stat_points = 1;
    CHECK(!inq_world_spend_stat(w, 0u) && w->stat_points == 1 && w->str == INT32_MAX);
    w->str = saved_str;
    w->stat_points = saved_sp;

    w->level_delta_count = 0u;
    *ranged = ranged_before;
    ranged->hp = ranged->max_hp = 1;
    ranged->exp_gain = 500;
    ranged->min_money = ranged->max_money = 10;
    w->attack_cd = 0u;
    const int32_t exp_before = w->exp;
    const int32_t gold_before = w->gold;
    struct inq_world_level_delta *orig_deltas = w->level_deltas;
    const size_t orig_cnt = w->level_delta_count;
    const size_t orig_cap = w->level_delta_cap;
    /* The record limit rejects the write before inspecting the array. */
    w->level_deltas = NULL;
    w->level_delta_count = w->level_delta_cap = INQ_WORLD_SAVE_MAX_RECORDS;
    const uint32_t log_seq_before = w->log_seq;
    const bool attacked = inq_world_combat_attack_npc(w, 1u);
    w->level_deltas = orig_deltas;
    w->level_delta_count = orig_cnt;
    w->level_delta_cap = orig_cap;
    CHECK(attacked && !ranged->dead && ranged->hp == 1 &&
          ranged->combat_state == INQ_NPC_HIT && w->log_seq == log_seq_before);
    CHECK(w->exp == exp_before && w->gold == gold_before);

    {
        const bool prev_has_itm = w->has_itm_db;
        w->has_itm_db = false;
        w->hp = w->max_hp = 100;
        strcpy(w->equip[INQ_EQUIP_WEAPON], "Tesak");
        strcpy(w->equip[INQ_EQUIP_SHIELD], "PestniStit");
        CHECK(inq_world_unequip_slot(w, INQ_EQUIP_WEAPON));
        CHECK(inq_world_unequip_slot(w, INQ_EQUIP_SHIELD));
        CHECK(w->equip[INQ_EQUIP_WEAPON][0] == '\0' &&
              w->equip[INQ_EQUIP_SHIELD][0] == '\0');
        CHECK(combat_inventory_index(w, "Tesak") < w->inventory_count);
        CHECK(combat_inventory_index(w, "PestniStit") < w->inventory_count);
        CHECK(inq_world_use_or_equip_inv(w, combat_inventory_index(w, "Tesak")));
        CHECK(inq_world_use_or_equip_inv(w, combat_inventory_index(w, "PestniStit")));
        CHECK(strcmp(w->equip[INQ_EQUIP_WEAPON], "Tesak") == 0 &&
              strcmp(w->equip[INQ_EQUIP_SHIELD], "PestniStit") == 0);

        CHECK(!inq_world_combat_valid_equip_slot(w, INQ_EQUIP_ARMOR, "CustomArmor"));
        struct inq_world_save bad_armor = save;
        strcpy(bad_armor.equip[INQ_EQUIP_ARMOR], "CustomArmor");
        CHECK(!inq_world_save_restore(w, &bad_armor, 800u, 600u));

        char saved_armor[sizeof w->equip[INQ_EQUIP_ARMOR]];
        memcpy(saved_armor, w->equip[INQ_EQUIP_ARMOR], sizeof saved_armor);
        strcpy(w->equip[INQ_EQUIP_ARMOR], "CustomArmor");
        const bool unequipped = inq_world_unequip_slot(w, INQ_EQUIP_ARMOR);
        memcpy(w->equip[INQ_EQUIP_ARMOR], saved_armor, sizeof saved_armor);
        w->has_itm_db = prev_has_itm;
        CHECK(!unequipped);
    }

    {
        const size_t slot = w->inventory_count;
        CHECK(w->hp > 0 && slot < INQ_WORLD_MAX_INVENTORY);
        const struct inq_world_inv_item saved_item = w->inventory[slot];
        w->inventory[slot] = (struct inq_world_inv_item){ .count = 1u };
        memset(w->inventory[slot].item_id, 'A', sizeof w->inventory[slot].item_id);
        w->inventory_count = slot + 1u;
        const bool used = inq_world_use_or_equip_inv(w, slot);
        w->inventory[slot] = saved_item;
        w->inventory_count = slot;
        CHECK(!used);
    }

    tmp = calloc(1u, sizeof *tmp);
    CHECK(tmp != NULL);
    {
        struct inq_world_save legacy = {0};
        struct inq_world_npc legacy_npc = {0};
        strcpy(legacy.level_name, w->level_name);
        legacy.hp = 77;
        legacy.max_hp = 100;
        legacy.stamina = 65;
        legacy.max_stamina = 100;
        legacy.mana = 42;
        legacy.max_mana = 100;
        legacy.gold = 55;
        legacy.active_npc_index = -1;
        legacy.npcs = &legacy_npc;
        legacy.npc_count = 1u;
        strcpy(tmp->level_name, "combat_test");

        for (unsigned pass = 0u; pass < 2u; ++pass) {
            if (pass == 1u) {
                tmp->has_itm_db = true;
                tmp->itm_db = w->itm_db;
                tmp->npcs[0].hp = tmp->npcs[0].max_hp = 40;
            }
            const bool restored = inq_world_save_restore(tmp, &legacy, 800u, 600u);
            tmp->itm_db = (struct inq_itm_db){0};
            tmp->has_itm_db = false;
            CHECK(restored);
            CHECK(tmp->hp == 77 && tmp->max_hp == 100 &&
                  tmp->stamina == 65 && tmp->max_stamina == 100 &&
                  tmp->mana == 42 && tmp->max_mana == 100 &&
                  tmp->gold == 55 && tmp->active_npc_index == -1);
            CHECK(tmp->level == 1 && tmp->str == 14 && tmp->dex == 12 &&
                  tmp->con == 14 && tmp->intel == 10 && tmp->cha == 10 &&
                  tmp->combat_rng == 1u);
            CHECK(strcmp(tmp->equip[INQ_EQUIP_WEAPON], "Tesak") == 0 &&
                  strcmp(tmp->equip[INQ_EQUIP_SHIELD], "PestniStit") == 0);
            CHECK(tmp->npc_count == 1u && tmp->npcs[0].hp == 0 && tmp->npcs[0].max_hp == 0);
        }
        struct inq_world_save normalized = {0};
        const bool captured = inq_world_save_capture(tmp, &normalized);
        inq_world_save_free(&normalized);
        CHECK(captured);
    }
    inq_world_destroy(tmp);
    free(tmp);

    tmp = calloc(1u, sizeof *tmp);
    CHECK(tmp != NULL);
    strcpy(tmp->level_name, "scale_test");
    strcpy(big.level_name, tmp->level_name);
    big.level = 1;
    big.active_npc_index = -1;
    big.pending_index = -1;
    big.npc_count = 64u;
    big.level_delta_count = big.npc_count / 2u + 2000u;
    big.npcs = calloc(big.npc_count, sizeof *big.npcs);
    big.level_deltas = calloc(big.level_delta_count, sizeof *big.level_deltas);
    CHECK(big.npcs != NULL && big.level_deltas != NULL);

    for (size_t i = 0u; i < big.npc_count; ++i) {
        const bool dead = i % 2u != 0u;
        big.npcs[i] = (struct inq_world_npc){
            .map_index = i, .chr_index = -1, .dead = dead,
            .hp = dead ? 0 : 100, .max_hp = 100,
            .combat_state = dead ? INQ_NPC_DEAD : INQ_NPC_IDLE,
        };
    }
    for (size_t i = 0u; i < big.level_delta_count; ++i) {
        struct inq_world_level_delta *delta = &big.level_deltas[i];
        strcpy(delta->level_name, big.level_name);
        if (i < big.npc_count / 2u) {
            delta->map_index = 2u * i + 1u;
            delta->kind = 4u;
            delta->val = 1u;
        } else {
            delta->map_index = big.npc_count + i;
        }
    }
    CHECK(inq_world_save_restore(tmp, &big, 800u, 600u));
    big.npcs[1].map_index = 0u;
    CHECK(!inq_world_save_restore(tmp, &big, 800u, 600u));
    big.npcs[1].map_index = 1u;
    big.level_deltas[0].kind = 0u;
    CHECK(!inq_world_save_restore(tmp, &big, 800u, 600u));

    result = 0;
cleanup:
    inq_world_destroy(tmp);
    free(tmp);
    inq_world_save_free(&big);
    inq_world_save_free(&save);
    return cleanup_dialogue_archive(w, &paths, result);
}

static uint64_t combat_player_rgba_digest(const struct inq_world *w)
{
    struct inq_hash64 hash;
    inq_hash64_init(&hash);
    inq_hash64_bytes(&hash, w->player_rgba, (size_t)w->player_w * w->player_h * 4u);
    return inq_hash64_finish(&hash);
}

static void combat_break_lp2_slot(const struct inq_lp2 *base,
                                  const struct inq_lp2_base_slot *slot)
{
    for (uint32_t i = 0u; i < slot->frame_count; ++i) {
        const uint32_t index = slot->frames[i].frame_idx;
        if (index < base->frame_count && !base->frames[index].empty)
            base->frames[index].x2 = base->frames[index].x1;
    }
}

static const struct inq_world_npc *combat_npc_by_map_index(const struct inq_world *w,
                                                           size_t map_index)
{
    for (size_t i = 0u; i < w->npc_count; ++i) {
        if (w->npcs[i].map_index == map_index)
            return &w->npcs[i];
    }
    return NULL;
}

static int test_world_gamedata_combat_and_lp2(void)
{
    const char *gamedata_dir;
    const int probe_result = probe_gamedata("01_local.dat", &gamedata_dir);
    if (!gamedata_dir)
        return probe_result;

    int result = 1;
    struct inq_world_save save = {0};
    struct inq_world_save cached_save = {0};
    struct inq_lp2_frame_desc *saved_frames = NULL;
    struct inq_world *w = calloc(1, sizeof *w);
    CHECK(w != NULL);
    CHECK(inq_world_init(w, gamedata_dir, "hillbrandt", false, 0, 0, 800u, 600u));
    for (unsigned i = 0u; i < INQ_WORLD_MAX_PROS; ++i) {
        char name[32];
        snprintf(name, sizeof name, "missing_round9_%u", i);
        CHECK(inq_world_load_pro(w, name, 4u) == NULL);
    }
    CHECK(w->pro_count == INQ_WORLD_MAX_PROS);
    CHECK(inq_world_load_pro(w, "fireball", 4u) != NULL);
    CHECK(w->pro_count == INQ_WORLD_MAX_PROS);
    CHECK(inq_world_ensure_player_sprite(w));
    const uint64_t initial_digest = combat_player_rgba_digest(w);
    CHECK(w->level == 1);
    CHECK(inq_world_add_inventory(w, "PlatovaZbroj", "Plate armor", 1u));
    CHECK(!inq_world_use_or_equip_inv(w, combat_inventory_index(w, "PlatovaZbroj")));
    w->level = 2;
    CHECK(inq_world_use_or_equip_inv(w, combat_inventory_index(w, "PlatovaZbroj")));
    CHECK(strcmp(w->equip[INQ_EQUIP_ARMOR], "PlatovaZbroj") == 0);
    CHECK(w->lp2_layers[1].loaded && inq_world_ensure_player_sprite(w));
    CHECK(combat_player_rgba_digest(w) != initial_digest);
    CHECK(inq_world_unequip_slot(w, INQ_EQUIP_ARMOR));
    CHECK(w->equip[INQ_EQUIP_ARMOR][0] == '\0');
    CHECK(inq_world_ensure_player_sprite(w));
    CHECK(combat_player_rgba_digest(w) == initial_digest);

    CHECK(inq_world_use_or_equip_inv(w, combat_inventory_index(w, "PlatovaZbroj")));
    CHECK(inq_world_change_level(w, "kes1a", false, 0, 0, 800u, 600u));
    size_t index = 0u;
    for (; index < w->npc_count; ++index) {
        const struct inq_world_npc *npc = &w->npcs[index];
        if (npc->hostile && !npc->dead && npc->max_hp > 0 && npc->hp > 0)
            break;
    }
    CHECK(index < w->npc_count);
    const struct inq_world_npc *npc = &w->npcs[index];
    const size_t map_index = npc->map_index;
    const int32_t loaded_max_hp = npc->max_hp;
    const int32_t loaded_hp = npc->hp;
    struct inq_world_npc legacy_npc = {
        .map_index = map_index, .level = 3,
        .x = npc->x, .y = npc->y, .x_q16 = npc->x_q16, .y_q16 = npc->y_q16,
    };
    memcpy(legacy_npc.id, npc->id, sizeof legacy_npc.id);
    struct inq_world_save legacy_kes = {0};
    strcpy(legacy_kes.level_name, "kes1a");
    legacy_kes.active_npc_index = -1;
    legacy_kes.npcs = &legacy_npc;
    legacy_kes.npc_count = 1u;
    legacy_kes.player_x = w->player_x;
    legacy_kes.player_y = w->player_y;
    legacy_kes.player_x_q16 = w->player_x_q16;
    legacy_kes.player_y_q16 = w->player_y_q16;
    const int32_t initial_exp = w->exp;
    w->hp = w->max_hp = 2000;
    w->str = 800;
    w->dex = 80;
    w->intel = 120;
    w->mana = w->max_mana = 600;
    w->stamina = w->max_stamina = 600;
    static const int32_t spawn_offsets[][2] = { {-32, 0}, {32, 0}, {0, -32}, {0, 32} };
    bool found_spawn = false;
    for (size_t i = 0u; i < sizeof spawn_offsets / sizeof spawn_offsets[0]; ++i) {
        w->player_x = npc->x + spawn_offsets[i][0];
        w->player_y = npc->y + spawn_offsets[i][1];
        if (inq_world_segment_walkable(w, w->player_x, w->player_y, npc->x, npc->y)) {
            found_spawn = true;
            break;
        }
    }
    CHECK(found_spawn);
    w->player_x_q16 = (int64_t)w->player_x * 65536;
    w->player_y_q16 = (int64_t)w->player_y * 65536;
    inq_world_select_spell(w, 8u);
    CHECK(inq_world_cast_spell(w, 8u, npc->x, npc->y));
    CHECK(inq_world_combat_attack_npc(w, index));
    for (unsigned tick = 0u; tick < 600u && !npc->dead && w->hp > 0; ++tick) {
        inq_world_step(w, 800u, 600u);
        if (!npc->dead && w->hp > 0 && w->attack_cd == 0)
            CHECK(inq_world_combat_attack_npc(w, index));
    }
    CHECK(npc->dead && npc->hp == 0 && npc->combat_state == INQ_NPC_DEAD && w->exp > initial_exp);
    CHECK(inq_world_save_capture(w, &save));
    /* The killing cast can still occupy the first slot in the saved state. */
    w->projs[0].active = false;
    w->mana = w->max_mana;
    CHECK(inq_world_cast_spell(w, 8u, w->player_x + 120, w->player_y));
    CHECK(w->projs[0].active);
    CHECK(inq_world_change_level(w, "hillbrandt", false, 0, 0, 800u, 600u));
    CHECK(!w->projs[0].active);
    CHECK(inq_world_change_level(w, "kes1a", false, 0, 0, 800u, 600u));
    npc = combat_npc_by_map_index(w, map_index);
    CHECK(npc && npc->dead && npc->hp == 0 && npc->combat_state == INQ_NPC_DEAD);
    CHECK(w->exp == save.exp);

    CHECK(inq_world_unequip_slot(w, INQ_EQUIP_ARMOR));
    w->exp = 0;
    w->level = 0;
    CHECK(inq_world_save_restore(w, &save, 800u, 600u));
    npc = combat_npc_by_map_index(w, map_index);
    CHECK(npc && npc->dead && npc->hp == 0 && npc->combat_state == INQ_NPC_DEAD);
    CHECK(strcmp(w->level_name, "kes1a") == 0 && w->exp == save.exp && w->level == save.level);
    CHECK(strcmp(w->equip[INQ_EQUIP_ARMOR], "PlatovaZbroj") == 0);
    CHECK(memcmp(w->equip, save.equip, sizeof w->equip) == 0 && w->lp2_layers[1].loaded);
    struct inq_world_save bad_lp2 = save;
    snprintf(bad_lp2.equip[INQ_EQUIP_ARMOR], sizeof bad_lp2.equip[0], "NoSuchArmor999");
    CHECK(inq_world_ensure_player_sprite(w));
    const uint64_t prev_digest = combat_player_rgba_digest(w);
    char prev_armor[sizeof w->equip[0]];
    memcpy(prev_armor, w->equip[INQ_EQUIP_ARMOR], sizeof prev_armor);
    CHECK(!inq_world_save_restore(w, &bad_lp2, 800u, 600u));
    CHECK(strcmp(w->equip[INQ_EQUIP_ARMOR], prev_armor) == 0);
    CHECK(combat_player_rgba_digest(w) == prev_digest);

    struct inq_world_save bad_path = save;
    snprintf(bad_path.equip[INQ_EQUIP_ARMOR], sizeof bad_path.equip[0], "../bad");
    CHECK(!inq_world_save_restore(w, &bad_path, 800u, 600u));
    CHECK(inq_world_load_pro(w, "../bad", 0u) == NULL);

    const struct inq_item_def *relic = inq_itm_find(&w->itm_db, "relikvie_MichaeluvStit");
    CHECK(relic != NULL);
    if (w->level < relic->req_level)
        w->level = relic->req_level;
    CHECK(inq_world_add_inventory(w, "relikvie_MichaeluvStit", "Michael's Shield", 1u));
    CHECK(inq_world_use_or_equip_inv(w, combat_inventory_index(w, "relikvie_MichaeluvStit")));
    CHECK(strcmp(w->equip[INQ_EQUIP_SHIELD], "relikvie_MichaeluvStit") == 0 &&
          w->lp2_layers[3].loaded);
    CHECK(inq_world_unequip_slot(w, INQ_EQUIP_ARMOR));
    CHECK(inq_world_use_or_equip_inv(w, combat_inventory_index(w, "PlatovaZbroj")));
    CHECK(w->lp2_layers[1].loaded);

    {
        CHECK(inq_world_ensure_player_sprite(w) && w->cached_valid);
        const struct inq_lp2 *base = &w->lp2_layers[0].lp2;
        CHECK(w->cached_slot < base->base_slot_count);
        const struct inq_lp2_base_slot *slot = &base->base_slots[w->cached_slot];
        CHECK(slot->present && w->cached_frame < slot->frame_count);
        const uint32_t frame_index = slot->frames[w->cached_frame].frame_idx;
        CHECK(frame_index < base->frame_count && !base->frames[frame_index].empty);
        struct inq_lp2_frame_desc *frame = &base->frames[frame_index];
        const struct inq_lp2_frame_desc saved_frame = *frame;
        struct inq_world_save bad = save;
        bad.player_moving = w->player_moving;
        bad.player_dir = w->player_dir;
        bad.anim_frame = w->cached_frame;
        if (slot->frame_count > 1u) {
            struct inq_world_save fallback = bad;
            memcpy(fallback.equip, w->equip, sizeof fallback.equip);
            frame->x2 = frame->x1;
            const bool restored = inq_world_save_restore(w, &fallback, 800u, 600u);
            *frame = saved_frame;
            CHECK(restored && w->cached_frame != bad.anim_frame);
        }

        const size_t frame_bytes = base->frame_count * sizeof *saved_frames;
        saved_frames = malloc(frame_bytes);
        CHECK(saved_frames != NULL);
        memcpy(saved_frames, base->frames, frame_bytes);
        const int32_t pre_gold = w->gold;
        const uint64_t pre_digest = combat_player_rgba_digest(w);
        char pre_equip[sizeof w->equip];
        memcpy(pre_equip, w->equip, sizeof pre_equip);
        CHECK(pre_gold <= INT32_MAX - 123);
        bad.gold = pre_gold + 123;

        combat_break_lp2_slot(base, slot);
        const bool restored = inq_world_save_restore(w, &bad, 800u, 600u);
        memcpy(base->frames, saved_frames, frame_bytes);
        CHECK(!restored);
        CHECK(w->gold == pre_gold && memcmp(w->equip, pre_equip, sizeof pre_equip) == 0);
        CHECK(combat_player_rgba_digest(w) == pre_digest);

        w->player_moving = false;
        w->player_dir = 0u;
        CHECK(inq_world_ensure_player_sprite(w) && w->cached_valid && w->cached_slot == 80u);
        const uint32_t cached_slot = w->cached_slot;
        const uint32_t cached_frame = w->cached_frame;
        const uint64_t cached_digest = combat_player_rgba_digest(w);
        w->player_moving = true;
        w->player_anim_mode = INQ_PANIM_WALK_A;
        w->player_dir = 4u;
        const uint32_t moving_slot = 8u + w->player_dir;
        CHECK(moving_slot < base->base_slot_count && moving_slot != cached_slot);
        const struct inq_lp2_base_slot *moving = &base->base_slots[moving_slot];
        CHECK(moving->present && moving->frame_count > 0u);
        combat_break_lp2_slot(base, moving);
        CHECK(inq_world_ensure_player_sprite(w));
        CHECK(w->cached_slot == cached_slot && w->cached_frame == cached_frame &&
              combat_player_rgba_digest(w) == cached_digest);
        CHECK(inq_world_save_capture(w, &cached_save));
        CHECK(!cached_save.player_moving && cached_save.player_dir == 0u &&
              cached_save.anim_frame == cached_frame);
        CHECK(inq_world_save_restore(w, &cached_save, 800u, 600u));
        memcpy(base->frames, saved_frames, frame_bytes);
        inq_world_save_free(&cached_save);
    }

    CHECK(inq_world_change_level(w, "hillbrandt", false, 0, 0, 800u, 600u));
    CHECK(inq_world_save_restore(w, &legacy_kes, 800u, 600u));
    CHECK(strcmp(w->level_name, "kes1a") == 0);
    npc = combat_npc_by_map_index(w, map_index);
    CHECK(npc && strcmp(npc->id, legacy_npc.id) == 0);
    CHECK(npc->max_hp == loaded_max_hp && npc->hp == loaded_hp && npc->hostile &&
          !npc->dead && npc->level == 3);
    result = 0;
cleanup:
    free(saved_frames);
    inq_world_save_free(&cached_save);
    inq_world_save_free(&save);
    inq_world_destroy(w);
    free(w);
    return result;
}

static bool step_test_map_script(struct inq_world *w, const char *name, const char *text)
{
    const size_t index = w->object_count;
    struct inq_world_object *objects = realloc(w->objects, (index + 1u) * sizeof *objects);
    if (!objects)
        return false;
    w->objects = objects;
    w->object_cap = index + 1u;

    const size_t count = w->level_map.script_count;
    struct inq_map_script *scripts = realloc(w->level_map.scripts, (count + 1u) * sizeof *scripts);
    if (!scripts)
        return false;
    w->level_map.scripts = scripts;
    struct inq_map_script *script = &scripts[count];
    script->utf8_len = strlen(text);
    script->utf8 = malloc(script->utf8_len + 1u);
    if (!script->utf8)
        return false;
    memcpy(script->utf8, text, script->utf8_len + 1u);
    snprintf(script->name, sizeof script->name, "%s", name);
    ++w->level_map.script_count;

    objects[index] = (struct inq_world_object){
        .kind = INQ_OBJ_SCRIPT, .x = w->player_x, .y = w->player_y,
        .interact_x = w->player_x, .interact_y = w->player_y,
        .map_index = SIZE_MAX - index,
    };
    snprintf(objects[index].name, sizeof objects[index].name, "%s", name);
    ++w->object_count;
    w->pending_kind = INQ_INTERACT_OBJECT;
    w->pending_index = (int32_t)index;
    inq_world_step(w, 800u, 600u);
    return true;
}

static bool eq_ci(const char *left, const char *right)
{
    while (*left && *right) {
        unsigned char a = (unsigned char)*left++;
        unsigned char b = (unsigned char)*right++;
        if (a >= 0x41u && a <= 0x5au)
            a += 0x20u;
        if (b >= 0x41u && b <= 0x5au)
            b += 0x20u;
        if (a != b)
            return false;
    }
    return *left == *right;
}

static int test_world_7b1_merchants(void)
{
    int result = 1;
    struct inq_world_save save = {0};
    struct inq_world_save pool_baseline = {0};
    struct inq_world *w = calloc(1u, sizeof *w);
    struct inq_world *pool_w = NULL;
    struct dialogue_archive_paths *paths = NULL;
    CHECK(w != NULL);

    w->active_npc_index = -1;
    w->pending_index = -1;
    strcpy(w->level_name, "testarea");
    w->itm_db.items = calloc(4u, sizeof *w->itm_db.items);
    CHECK(w->itm_db.items != NULL);
    w->itm_db.count = 4u;
    w->has_itm_db = true;
    w->itm_db.items[0] = (struct inq_item_def){
        .name = "SwordA", .type = 2u, .price = 100, .max_durability = 40,
        .dif_of_repair = 1, .dif_of_ident = 2,
    };
    w->itm_db.items[1] = (struct inq_item_def){
        .name = "PotionA", .type = 3u, .price = 20,
    };
    w->itm_db.items[2] = (struct inq_item_def){
        .name = "Relikvie_Foo", .type = 2u, .price = 500,
    };
    w->itm_db.items[3] = (struct inq_item_def){
        .name = "SpecialRing", .type = 11u, .price = 200, .dif_of_ident = 3,
    };
    inq_world_combat_reset_player(w);
    w->npc_count = 1u;
    w->npcs[0] = (struct inq_world_npc){
        .id = "SmithNpc", .shop_type_mask = 1u << 2,
        .skill_smith = 30u, .skill_identify = 25u,
        .shop_items = { "SpecialRing" }, .shop_item_count = 1u,
    };
    w->trade_npc_index = 0;
    w->gold = 500;
    w->cha = 15;

    CHECK(inq_world_trade_can_repair(w));
    CHECK(inq_world_trade_can_identify(w));
    CHECK(inq_world_trade_stock_count(w) == 2u);
    CHECK(inq_world_trade_stock_item(w, 0u, NULL) == &w->itm_db.items[3]);
    CHECK(inq_world_trade_stock_qty(w, 0u) == 1u);
    CHECK(inq_world_trade_stock_item(w, 1u, NULL) == &w->itm_db.items[0]);
    CHECK(inq_world_trade_stock_qty(w, 1u) == 2u);

    CHECK(inq_world_trade_buy(w, 0u));
    CHECK(w->gold < 500);
    CHECK(inq_world_trade_stock_count(w) == 1u);
    CHECK(inq_world_trade_stock_item(w, 0u, NULL) == &w->itm_db.items[0]);
    CHECK(inq_world_trade_stock_qty(w, 0u) == 2u);
    CHECK(inq_world_trade_buy(w, 0u));
    CHECK(inq_world_trade_stock_count(w) == 1u);
    CHECK(inq_world_trade_stock_item(w, 0u, NULL) == &w->itm_db.items[0]);
    CHECK(inq_world_trade_stock_qty(w, 0u) == 1u);

    const size_t ring_idx = 0u;
    const size_t sword_idx = 1u;
    CHECK(w->inventory_count == 2u);
    CHECK(eq_ci(w->inventory[ring_idx].item_id, "SpecialRing"));
    CHECK(eq_ci(w->inventory[sword_idx].item_id, "SwordA"));
    const size_t potion_idx = w->inventory_count;
    CHECK(inq_world_add_inventory(w, "PotionA", NULL, 1u));
    CHECK(inq_world_trade_sell(w, potion_idx));
    CHECK(inq_world_trade_stock_count(w) == 2u);
    const struct inq_item_def *entry = inq_world_trade_stock_item(w, 0u, NULL);
    CHECK(entry && eq_ci(entry->name, "SwordA") && !eq_ci(entry->name, "PotionA"));
    CHECK(inq_world_trade_stock_qty(w, 0u) == 1u);
    CHECK(inq_world_trade_stock_item(w, 1u, NULL) == &w->itm_db.items[1]);
    CHECK(inq_world_trade_stock_qty(w, 1u) == 1u);

    CHECK(inq_world_set_inv_unidentified(w, ring_idx, true));
    CHECK(inq_world_trade_sell_price(w, ring_idx) == 0);
    CHECK(!inq_world_trade_sell(w, ring_idx));
    const int64_t identify_cost = inq_world_trade_identify_cost(w, ring_idx);
    const int32_t gold_before_identify = w->gold;
    CHECK(identify_cost > 0);
    CHECK(inq_world_trade_identify(w, ring_idx));
    CHECK(w->gold == gold_before_identify - identify_cost);
    CHECK(!w->inventory[ring_idx].unidentified);
    CHECK(inq_world_trade_sell_price(w, ring_idx) > 0);

    const int32_t full_sell_price = inq_world_trade_sell_price(w, sword_idx);
    CHECK(inq_world_set_inv_durability(w, sword_idx, 10));
    CHECK(inq_world_trade_sell_price(w, sword_idx) < full_sell_price);
    const int64_t repair_cost = inq_world_trade_repair_cost(w, sword_idx);
    const int32_t gold_before_repair = w->gold;
    CHECK(repair_cost > 0);
    CHECK(inq_world_trade_repair(w, sword_idx));
    CHECK(w->gold == gold_before_repair - repair_cost);
    CHECK(w->inventory[sword_idx].durability == 40);

    int32_t pristine_price;
    CHECK(inq_world_trade_stock_item(w, 0u, &pristine_price) == &w->itm_db.items[0]);
    CHECK(inq_world_set_inv_durability(w, sword_idx, 10));
    const int32_t sell_price = inq_world_trade_sell_price(w, sword_idx);
    CHECK(inq_world_trade_sell(w, sword_idx));
    CHECK(w->inventory_count == sword_idx);
    CHECK(eq_ci(w->inventory[ring_idx].item_id, "SpecialRing"));
    CHECK(inq_world_trade_stock_item(w, 0u, NULL) == &w->itm_db.items[0]);
    int32_t dur, max_dur, buyback_price;
    uint32_t worn_qty = 0u;
    CHECK(inq_world_trade_stock_qty(w, 0u) == 2u);
    CHECK(inq_world_trade_stock_condition(w, 0u, &dur, &max_dur, &worn_qty));
    CHECK(dur == 10 && max_dur == 40);
    CHECK(worn_qty == 1u);
    CHECK(inq_world_trade_stock_item(w, 0u, &buyback_price) == &w->itm_db.items[0]);
    CHECK(buyback_price > sell_price && buyback_price < pristine_price);
    CHECK(inq_world_trade_buy(w, 0u));
    CHECK(w->inventory_count == potion_idx);
    CHECK(eq_ci(w->inventory[sword_idx].item_id, "SwordA"));
    CHECK(w->inventory[sword_idx].durability == 10);
    CHECK(inq_world_trade_stock_qty(w, 0u) == 1u);
    CHECK(!inq_world_trade_stock_condition(w, 0u, &dur, &max_dur, &worn_qty));
    CHECK(worn_qty == 0u);
    CHECK(inq_world_trade_stock_item(w, 1u, NULL) == &w->itm_db.items[1]);
    CHECK(inq_world_set_inv_unidentified(w, ring_idx, true));
    CHECK(inq_world_trade_buy(w, 1u));
    CHECK(inq_world_trade_stock_count(w) == 1u);
    CHECK(inq_world_save_capture(w, &save));
    CHECK(inq_world_set_inv_durability(w, sword_idx, 40));
    CHECK(inq_world_set_inv_unidentified(w, ring_idx, false));
    CHECK(inq_world_trade_sell(w, potion_idx));
    CHECK(inq_world_trade_stock_count(w) == 2u);
    CHECK(inq_world_save_restore(w, &save, 800u, 600u));
    w->trade_npc_index = 0;
    CHECK(inq_world_trade_stock_count(w) == 1u);
    CHECK(inq_world_trade_stock_item(w, 0u, NULL) == &w->itm_db.items[0]);
    CHECK(inq_world_trade_stock_qty(w, 0u) == 1u);
    CHECK(w->inventory_count == 3u);
    CHECK(eq_ci(w->inventory[sword_idx].item_id, "SwordA"));
    CHECK(w->inventory[sword_idx].durability == 10);
    CHECK(eq_ci(w->inventory[ring_idx].item_id, "SpecialRing"));
    CHECK(w->inventory[ring_idx].unidentified);

    {
        pool_w = calloc(1u, sizeof *pool_w);
        CHECK(pool_w != NULL);
        pool_w->container_obj_index = -1;
        pool_w->itm_db.items = calloc(2u, sizeof *pool_w->itm_db.items);
        CHECK(pool_w->itm_db.items != NULL);
        pool_w->itm_db.count = 2u;
        pool_w->has_itm_db = true;
        pool_w->itm_db.items[0] = w->itm_db.items[0];
        pool_w->itm_db.items[1] = w->itm_db.items[3];
        inq_world_combat_reset_player(pool_w);
        strcpy(pool_w->level_name, "testarea");
        pool_w->npc_count = 1u;
        pool_w->npcs[0] = (struct inq_world_npc){
            .id = "SmithNpc", .skill_smith = 30u, .skill_identify = 25u,
            .shop_items = { "SwordA" }, .shop_item_count = 1u,
        };
        pool_w->trade_npc_index = 0;
        pool_w->gold = 1000;
        pool_w->cha = 15;

        const size_t pool_sword = 0u;
        const size_t pool_ring = 1u;
        const struct inq_item_def *sword = &pool_w->itm_db.items[0];

        CHECK(inq_world_add_inventory(pool_w, "SwordA", NULL, 1u));
        CHECK(pool_w->inventory[pool_sword].count == 1u);
        CHECK(inq_world_set_inv_durability(pool_w, pool_sword, 10));
        const int64_t single_repair = inq_world_trade_repair_cost(pool_w, pool_sword);
        CHECK(single_repair > 0);
        CHECK(inq_world_add_inventory(pool_w, "SwordA", NULL, 1u));
        CHECK(pool_w->inventory[pool_sword].count == 2u);
        CHECK(inq_world_inv_worn_count(&pool_w->inventory[pool_sword]) == 1u);
        CHECK(pool_w->inventory[pool_sword].durability == 10);
        CHECK(inq_world_trade_repair_cost(pool_w, pool_sword) == single_repair);
        CHECK(inq_world_set_inv_durability(pool_w, pool_sword, 10));
        CHECK(inq_world_inv_worn_count(&pool_w->inventory[pool_sword]) == 2u);
        CHECK(inq_world_trade_repair_cost(pool_w, pool_sword) == (int64_t)single_repair * 2);

        CHECK(inq_world_add_inventory(pool_w, "SpecialRing", NULL, 1u));
        CHECK(pool_w->inventory[pool_ring].count == 1u);
        CHECK(inq_world_set_inv_unidentified(pool_w, pool_ring, true));
        const int64_t single_ident = inq_world_trade_identify_cost(pool_w, pool_ring);
        CHECK(single_ident > 0);
        CHECK(inq_world_add_inventory(pool_w, "SpecialRing", NULL, 1u));
        CHECK(pool_w->inventory[pool_ring].count == 2u);
        CHECK(inq_world_set_inv_unidentified(pool_w, pool_ring, true));
        CHECK(inq_world_trade_identify_cost(pool_w, pool_ring) == (int64_t)single_ident * 2);

        /* Discard the fee fixtures and clear their inventory metadata. */
        CHECK(inq_world_set_inv_durability(pool_w, pool_sword, 40));
        CHECK(inq_world_set_inv_unidentified(pool_w, pool_ring, false));
        pool_w->inventory_count = 0u;

        /* Buy the shop's pristine copy so the catalog contains only the two sales. */
        CHECK(inq_world_trade_stock_item(pool_w, 0u, NULL) == sword);
        CHECK(inq_world_trade_stock_qty(pool_w, 0u) == 1u);
        CHECK(inq_world_trade_buy(pool_w, 0u));
        CHECK(inq_world_trade_stock_count(pool_w) == 0u);

        /* Preserve the pristine single-copy fixture and empty shop stock. */
        CHECK(pool_w->inventory[pool_sword].count == 1u);
        const int32_t pristine_price = inq_world_trade_sell_price(pool_w, pool_sword);
        CHECK(inq_world_save_capture(pool_w, &pool_baseline));
        CHECK(inq_world_set_inv_durability(pool_w, pool_sword, 39));
        const int64_t repair_39 = inq_world_trade_repair_cost(pool_w, pool_sword);
        const int32_t worn_price = inq_world_trade_sell_price(pool_w, pool_sword);
        CHECK(repair_39 > 0);
        CHECK(worn_price > 0 && pristine_price > worn_price);
        for (size_t j = 0u; j < 10u; ++j)
            CHECK(inq_world_add_inventory(pool_w, "SwordA", NULL, 1u));
        CHECK(pool_w->inventory[pool_sword].count == 11u);
        CHECK(inq_world_inv_worn_count(&pool_w->inventory[pool_sword]) == 1u);
        CHECK(pool_w->inventory[pool_sword].durability == 39);
        CHECK(inq_world_trade_repair_cost(pool_w, pool_sword) == repair_39);

        CHECK(inq_world_save_capture(pool_w, &save));
        CHECK(inq_world_set_inv_durability(pool_w, pool_sword, 40));
        CHECK(inq_world_save_restore(pool_w, &save, 800u, 600u));
        pool_w->trade_npc_index = 0;
        CHECK(pool_w->inventory[pool_sword].count == 11u);
        CHECK(inq_world_inv_worn_count(&pool_w->inventory[pool_sword]) == 1u);
        CHECK(pool_w->inventory[pool_sword].durability == 39);
        CHECK(inq_world_trade_repair_cost(pool_w, pool_sword) == repair_39);
        CHECK(inq_world_trade_sell_price(pool_w, pool_sword) == worn_price);
        const int32_t gold_before_worn_sale = pool_w->gold;
        CHECK(inq_world_trade_sell(pool_w, pool_sword));
        CHECK(pool_w->gold == gold_before_worn_sale + worn_price);
        CHECK(pool_w->inventory[pool_sword].count == 10u);
        CHECK(inq_world_inv_worn_count(&pool_w->inventory[pool_sword]) == 0u);
        CHECK(pool_w->inventory[pool_sword].durability == 40);
        CHECK(inq_world_trade_repair_cost(pool_w, pool_sword) == 0);
        CHECK(inq_world_trade_sell_price(pool_w, pool_sword) == pristine_price);

        CHECK(inq_world_save_restore(pool_w, &pool_baseline, 800u, 600u));
        inq_world_save_free(&pool_baseline);
        pool_w->trade_npc_index = 0;
        CHECK(pool_w->inventory[pool_sword].count == 1u);
        CHECK(pool_w->inventory[pool_sword].durability == 40);
        CHECK(inq_world_trade_stock_count(pool_w) == 0u);

        CHECK(inq_world_set_inv_durability(pool_w, pool_sword, 10));
        CHECK(inq_world_trade_sell(pool_w, pool_sword));
        CHECK(inq_world_add_inventory(pool_w, "SwordA", NULL, 1u));
        CHECK(inq_world_set_inv_durability(pool_w, pool_sword, 20));
        CHECK(inq_world_trade_sell(pool_w, pool_sword));
        CHECK(pool_w->inventory_count == 0u);
        CHECK(inq_world_trade_stock_count(pool_w) == 1u);
        CHECK(inq_world_trade_stock_item(pool_w, 0u, NULL) == sword);
        CHECK(inq_world_trade_stock_qty(pool_w, 0u) == 2u);
        CHECK(inq_world_trade_stock_condition(pool_w, 0u, &dur, &max_dur, &worn_qty));
        CHECK(dur == 15 && max_dur == 40 && worn_qty == 2u);
        int32_t worn_buy_price;
        CHECK(inq_world_trade_stock_item(pool_w, 0u, &worn_buy_price) == sword);
        struct inq_world_trade_row worn_row;
        CHECK(inq_world_trade_list_stock(pool_w, &worn_row, 1u) == 1u);
        CHECK(worn_row.item == sword && worn_row.qty == 2u);
        CHECK(worn_row.buy_price == worn_buy_price && worn_row.worn);
        CHECK(worn_row.durability == dur && worn_row.max_durability == max_dur);
        CHECK(worn_row.worn_qty == worn_qty);

        CHECK(inq_world_trade_buy(pool_w, 0u));
        CHECK(pool_w->inventory_count == 1u);
        CHECK(pool_w->inventory[pool_sword].count == 1u);
        CHECK(pool_w->inventory[pool_sword].durability == 15);
        CHECK(inq_world_trade_stock_qty(pool_w, 0u) == 1u);

        /* Discard the first copy so the second buy measures durability directly. */
        CHECK(inq_world_set_inv_durability(pool_w, pool_sword, 40));
        pool_w->inventory_count = 0u;
        CHECK(inq_world_trade_buy(pool_w, 0u));
        CHECK(pool_w->inventory_count == 1u);
        CHECK(pool_w->inventory[pool_sword].count == 1u);
        CHECK(pool_w->inventory[pool_sword].durability == 15);
        CHECK(inq_world_trade_stock_count(pool_w) == 0u);

        /* Sell a worn copy, then add a pristine copy before buying it back. */
        CHECK(inq_world_set_inv_durability(pool_w, pool_sword, 10));
        CHECK(inq_world_trade_sell(pool_w, pool_sword));
        CHECK(inq_world_trade_stock_item(pool_w, 0u, NULL) == sword);
        CHECK(inq_world_trade_stock_qty(pool_w, 0u) == 1u);
        CHECK(inq_world_trade_stock_condition(pool_w, 0u, &dur, &max_dur, &worn_qty));
        CHECK(dur == 10 && max_dur == 40 && worn_qty == 1u);
        CHECK(inq_world_add_inventory(pool_w, "SwordA", NULL, 1u));
        CHECK(pool_w->inventory[pool_sword].count == 1u);
        CHECK(pool_w->inventory[pool_sword].durability == 40);
        CHECK(inq_world_trade_buy(pool_w, 0u));
        CHECK(pool_w->inventory[pool_sword].count == 2u);
        CHECK(inq_world_inv_worn_count(&pool_w->inventory[pool_sword]) == 1u);
        CHECK(pool_w->inventory[pool_sword].durability == 10);
        CHECK(inq_world_trade_repair_cost(pool_w, pool_sword) == single_repair);
    }

    {
        static const char merchant_xml[] =
            "<CharType>"
            "<CharAttribs><name>CommentSmith</name><Abilities>"
            "0 0 0 0 0 0 0 0 "
            "0 0 0 0 0 0 0 0 "
            "0 0 0 0 0 0 0 0 "
            "3<!-- mid -->0 0 0 0 0 0 0 0 "
            "2<!-- mid -->5"
            "</Abilities></CharAttribs>"
            "<ShopItems>0 0 0 0<!-- mid -->1 0 0 0 0 <!-- remaining types -->"
            "0 0 0 1 0 0 0 0 0</ShopItems>"
            "<items><item><name>Sw<!-- mid -->ordA</name></item></items>"
            "</CharType>"
            "<CharType><CharAttribs><name>LargeSmith</name></CharAttribs><items>"
            "<item><name>LargeItem01</name></item>"
            "<item><name>LargeItem02</name></item>"
            "<item><name>LargeItem03</name></item>"
            "<item><name>LargeItem04</name></item>"
            "<item><name>LargeItem05</name></item>"
            "<item><name>LargeItem06</name></item>"
            "<item><name>LargeItem07</name></item>"
            "<item><name>LargeItem08</name></item>"
            "<item><name>LargeItem09</name></item>"
            "<item><name>LargeItem10</name></item>"
            "<item><name>LargeItem11</name></item>"
            "<item><name>LargeItem12</name></item>"
            "<item><name>LargeItem13</name></item>"
            "<item><name>LargeItem14</name></item>"
            "<item><name>LargeItem15</name></item>"
            "<item><name>LargeItem16</name></item>"
            "<item><name>LargeItem17</name></item>"
            "<item><name>LargeItem18</name></item>"
            "<item><name>LargeItem19</name></item>"
            "<item><name>LargeItem20</name></item>"
            "<item><name>LargeItem21</name></item>"
            "<item><name>LargeItem22</name></item>"
            "<item><name>LargeItem23</name></item>"
            "<item><name>LargeItem24</name></item>"
            "<item><name>LargeItem25</name></item>"
            "</items></CharType>"
            "<CharType><CharAttribs><name>OverflowSmith</name></CharAttribs><items>"
            "<item><name>OvItem01</name></item>"
            "<item><name>OvItem02</name></item>"
            "<item><name>OvItem03</name></item>"
            "<item><name>OvItem04</name></item>"
            "<item><name>OvItem05</name></item>"
            "<item><name>OvItem06</name></item>"
            "<item><name>OvItem07</name></item>"
            "<item><name>OvItem08</name></item>"
            "<item><name>OvItem09</name></item>"
            "<item><name>OvItem10</name></item>"
            "<item><name>OvItem11</name></item>"
            "<item><name>OvItem12</name></item>"
            "<item><name>OvItem13</name></item>"
            "<item><name>OvItem14</name></item>"
            "<item><name>OvItem15</name></item>"
            "<item><name>OvItem16</name></item>"
            "<item><name>OvItem17</name></item>"
            "<item><name>OvItem18</name></item>"
            "<item><name>OvItem19</name></item>"
            "<item><name>OvItem20</name></item>"
            "<item><name>OvItem21</name></item>"
            "<item><name>OvItem22</name></item>"
            "<item><name>OvItem23</name></item>"
            "<item><name>OvItem24</name></item>"
            "<item><name>OvItem25</name></item>"
            "<item><name>OvItem26</name></item>"
            "<item><name>OvItem27</name></item>"
            "<item><name>OvItem28</name></item>"
            "<item><name>OvItem29</name></item>"
            "<item><name>OvItem30</name></item>"
            "<item><name>OvItem31</name></item>"
            "<item><name>OvItem32</name></item>"
            "<item><name>OvItem33</name></item>"
            "</items></CharType>";
        static const char padded_smith_xml[] =
            "<CharType><CharAttribs><name>PaddedSmith</name><Abilities>"
            "00000000000000000000000000000000 00000000000000000000000000000000 00000000000000000000000000000000 "
            "00000000000000000000000000000000 00000000000000000000000000000000 00000000000000000000000000000000 "
            "00000000000000000000000000000000 00000000000000000000000000000000 00000000000000000000000000000000 "
            "00000000000000000000000000000000 00000000000000000000000000000000 00000000000000000000000000000000 "
            "00000000000000000000000000000000 00000000000000000000000000000000 00000000000000000000000000000000 "
            "00000000000000000000000000000000 00000000000000000000000000000000 00000000000000000000000000000000 "
            "00000000000000000000000000000000 00000000000000000000000000000000 00000000000000000000000000000000 "
            "00000000000000000000000000000000 00000000000000000000000000000000 00000000000000000000000000000000 "
            "00000000000000000000000000000030 00000000000000000000000000000000 00000000000000000000000000000000 "
            "00000000000000000000000000000000 00000000000000000000000000000000 00000000000000000000000000000000 "
            "00000000000000000000000000000000 00000000000000000000000000000000 00000000000000000000000000000025"
            "</Abilities></CharAttribs><ShopItems>"
            "00000000000000000000000000000000 00000000000000000000000000000000 00000000000000000000000000000000 "
            "00000000000000000000000000000001 00000000000000000000000000000000 00000000000000000000000000000000 "
            "00000000000000000000000000000000 00000000000000000000000000000000 00000000000000000000000000000000 "
            "00000000000000000000000000000000 00000000000000000000000000000000 00000000000000000000000000000001 "
            "00000000000000000000000000000000 00000000000000000000000000000000 00000000000000000000000000000000 "
            "00000000000000000000000000000000 00000000000000000000000000000000"
            "</ShopItems></CharType>";
        static const char bad_shop_smith_xml[] =
            "<CharType><CharAttribs><name>BadShopSmith</name><Abilities>"
            "0 0 0 0 0 0 0 0 "
            "0 0 0 0 0 0 0 0 "
            "0 0 0 0 0 0 0 0 "
            "30 bad</Abilities></CharAttribs>"
            "<ShopItems>0 0 0 1 bad</ShopItems></CharType>";
        char main_cht_buf[8192];
        _Static_assert(sizeof merchant_xml - 1u + sizeof padded_smith_xml - 1u +
                       sizeof bad_shop_smith_xml <= sizeof main_cht_buf,
                       "main.cht fixture must fit in main_cht_buf");
        memcpy(main_cht_buf, merchant_xml, sizeof merchant_xml - 1u);
        memcpy(main_cht_buf + sizeof merchant_xml - 1u, padded_smith_xml,
               sizeof padded_smith_xml - 1u);
        memcpy(main_cht_buf + sizeof merchant_xml - 1u + sizeof padded_smith_xml - 1u,
               bad_shop_smith_xml, sizeof bad_shop_smith_xml);
        static const char dlt[] =
            "<strings><string id=\"001\">Hi</string><string id=\"002\">Do</string></strings>";
        static const char destroy_one_dlg[] =
            "<P><N><text id=\"001\"/><P><text id=\"002\"/>"
            "<action>destroyitem SwordA; eod</action></P></N></P>";
        static const char destroy_all_dlg[] =
            "<P><N><text id=\"001\"/><P><text id=\"002\"/>"
            "<action>destroyallplayeritems; eod</action></P></N></P>";
        static const char random_item_dlg[] =
            "<P><N><text id=\"001\"/><P><text id=\"002\"/>"
            "<action>giverandomitem 1; eod</action></P></N></P>";
        const struct dialogue_archive_file files[] = {
            { "main.cht", main_cht_buf, strlen(main_cht_buf), DIALOGUE_DATA },
            { "destroy_one_pal.dlg", destroy_one_dlg, sizeof destroy_one_dlg - 1u, DIALOGUE_DLG },
            { "destroy_one_pal.dlt", dlt, sizeof dlt - 1u, DIALOGUE_DLG },
            { "destroy_all_pal.dlg", destroy_all_dlg, sizeof destroy_all_dlg - 1u, DIALOGUE_DLG },
            { "destroy_all_pal.dlt", dlt, sizeof dlt - 1u, DIALOGUE_DLG },
            { "random_item_pal.dlg", random_item_dlg, sizeof random_item_dlg - 1u, DIALOGUE_DLG },
            { "random_item_pal.dlt", dlt, sizeof dlt - 1u, DIALOGUE_DLG },
        };
        paths = calloc(1u, sizeof *paths);
        CHECK(paths != NULL);
        strcpy(pool_w->level_name, "testarea");
        CHECK(mount_dialogue_archive(pool_w, paths, files, sizeof files / sizeof files[0]));
        CHECK(step_test_map_script(pool_w, "SpawnCommentSmith",
                                   "addbeing_afriend CommentSmith 0 0;"));
        CHECK(pool_w->npc_count == 2u);
        const struct inq_world_npc *npc = &pool_w->npcs[1];
        CHECK(strcmp(npc->id, "CommentSmith") == 0);
        CHECK(npc->shop_item_count == 1u);
        CHECK(strcmp(npc->shop_items[0], "SwordA") == 0);
        CHECK(npc->shop_type_mask == ((1u << 3) | (1u << 11)));
        CHECK(npc->skill_smith == 30u && npc->skill_identify == 25u);
        pool_w->trade_npc_index = 1;
        CHECK(inq_world_trade_can_repair(pool_w));
        CHECK(inq_world_trade_can_identify(pool_w));
        CHECK(step_test_map_script(pool_w, "SpawnOverflowSmith",
                                   "addbeing_afriend OverflowSmith 0 0;"));
        CHECK(pool_w->npc_count == 2u);
        CHECK(step_test_map_script(pool_w, "SpawnLargeSmith",
                                   "addbeing_afriend LargeSmith 0 0;"));
        CHECK(pool_w->npc_count == 3u && strcmp(pool_w->npcs[2].id, "LargeSmith") == 0 &&
              pool_w->npcs[2].shop_item_count == 25u);
        CHECK(strcmp(pool_w->npcs[2].shop_items[0], "LargeItem01") == 0);
        CHECK(strcmp(pool_w->npcs[2].shop_items[24], "LargeItem25") == 0);
        pool_w->npc_count = 2u;
        CHECK(step_test_map_script(pool_w, "SpawnPaddedSmith",
                                   "addbeing_afriend PaddedSmith 0 0;"));
        CHECK(pool_w->npc_count == 3u && strcmp(pool_w->npcs[2].id, "PaddedSmith") == 0);
        CHECK(pool_w->npcs[2].shop_type_mask == ((1u << 3) | (1u << 11)));
        CHECK(pool_w->npcs[2].skill_smith == 30u && pool_w->npcs[2].skill_identify == 25u);
        pool_w->npc_count = 2u;
        CHECK(step_test_map_script(pool_w, "SpawnBadShopSmith",
                                   "addbeing_afriend BadShopSmith 0 0;"));
        CHECK(pool_w->npc_count == 3u && strcmp(pool_w->npcs[2].id, "BadShopSmith") == 0);
        CHECK(pool_w->npcs[2].shop_type_mask == 0u && pool_w->npcs[2].skill_smith == 0u &&
              pool_w->npcs[2].skill_identify == 0u);
        pool_w->npc_count = 2u;
    }

    {
        const size_t sword_index = 0u;
        /* Remove the two buyback copies before testing a single fresh sword. */
        pool_w->trade_npc_index = 0;
        CHECK(inq_world_trade_sell(pool_w, sword_index));
        CHECK(inq_world_trade_sell(pool_w, sword_index));
        inq_world_trade_close(pool_w);
        CHECK(pool_w->inventory_count == 0u);
        pool_w->hp = pool_w->max_hp = 1;
        CHECK(inq_world_add_inventory(pool_w, "SwordA", NULL, 1u));
        CHECK(inq_world_set_inv_durability(pool_w, sword_index, 10));
        CHECK(inq_world_set_inv_unidentified(pool_w, sword_index, true));
        CHECK(!inq_world_use_or_equip_inv(pool_w, sword_index));

        char original_dialogue[sizeof pool_w->npcs[0].dialogue];
        memcpy(original_dialogue, pool_w->npcs[0].dialogue, sizeof original_dialogue);
        strcpy(pool_w->npcs[0].dialogue, "destroy_one");
        CHECK(inq_world_start_dialogue(pool_w, 0u, 800u, 600u) &&
              inq_world_dialogue_choose(pool_w, 0u, 800u, 600u));
        CHECK(pool_w->inventory_count == 0u);
        CHECK(inq_world_add_inventory(pool_w, "SwordA", NULL, 1u));
        CHECK(pool_w->inventory[sword_index].durability == 40);
        CHECK(!pool_w->inventory[sword_index].unidentified);

        CHECK(inq_world_set_inv_durability(pool_w, sword_index, 10));
        CHECK(inq_world_set_inv_unidentified(pool_w, sword_index, true));
        CHECK(inq_world_add_inventory(pool_w, "SpecialRing", NULL, 1u));
        strcpy(pool_w->npcs[0].dialogue, "destroy_all");
        CHECK(inq_world_start_dialogue(pool_w, 0u, 800u, 600u) &&
              inq_world_dialogue_choose(pool_w, 0u, 800u, 600u));
        memcpy(pool_w->npcs[0].dialogue, original_dialogue, sizeof original_dialogue);
        CHECK(pool_w->inventory_count == 0u);
        CHECK(inq_world_add_inventory(pool_w, "SwordA", NULL, 1u));
        CHECK(pool_w->inventory[sword_index].durability == 40);
        CHECK(!pool_w->inventory[sword_index].unidentified);

        CHECK(inq_world_save_capture(pool_w, &save));
        CHECK(inq_world_set_inv_durability(pool_w, sword_index, 10));
        CHECK(inq_world_set_inv_unidentified(pool_w, sword_index, true));
        CHECK(inq_world_save_restore(pool_w, &save, 800u, 600u));
        CHECK(pool_w->inventory_count == 1u);
        CHECK(strcmp(pool_w->inventory[sword_index].item_id, "SwordA") == 0);
        CHECK(pool_w->inventory[sword_index].durability == 40);
        CHECK(!pool_w->inventory[sword_index].unidentified);

        CHECK(inq_world_set_inv_durability(pool_w, sword_index, 10));
        CHECK(inq_world_use_or_equip_inv(pool_w, sword_index));
        CHECK(strcmp(pool_w->equip[INQ_EQUIP_WEAPON], "SwordA") == 0);
        CHECK(pool_w->inventory_count == 0u);
        CHECK(inq_world_save_capture(pool_w, &save));
        CHECK(inq_world_save_restore(pool_w, &save, 800u, 600u));
        CHECK(inq_world_unequip_slot(pool_w, INQ_EQUIP_WEAPON));
        CHECK(pool_w->inventory_count == 1u);
        CHECK(strcmp(pool_w->inventory[0].item_id, "SwordA") == 0);
        CHECK(pool_w->inventory[0].durability == 10);
        pool_w->trade_npc_index = 0;
        CHECK(inq_world_trade_repair_cost(pool_w, 0u) > 0);

        CHECK(inq_world_set_inv_unidentified(pool_w, 0u, true));
        const size_t logs_before_repair = pool_w->log_count;
        const uint32_t log_seq_before_repair = pool_w->log_seq;
        CHECK(inq_world_trade_repair_cost(pool_w, 0u) == 0);
        CHECK(!inq_world_trade_repair(pool_w, 0u));
        CHECK(pool_w->log_count == logs_before_repair &&
              pool_w->log_seq == log_seq_before_repair);
        CHECK(inq_world_trade_identify(pool_w, 0u));
        CHECK(!pool_w->inventory[0].unidentified);
        CHECK(inq_world_trade_repair_cost(pool_w, 0u) > 0);
        CHECK(inq_world_trade_repair(pool_w, 0u));
        CHECK(pool_w->inventory[0].durability == 40);

        strcpy(pool_w->npcs[0].dialogue, "destroy_all");
        pool_w->trade_npc_index = -1;
        CHECK(inq_world_start_dialogue(pool_w, 0u, 800u, 600u) &&
              inq_world_dialogue_choose(pool_w, 0u, 800u, 600u));
        CHECK(pool_w->inventory_count == 0u);
        const size_t loot_object_index = pool_w->object_count;
        CHECK(step_test_map_script(pool_w, "RandomLoot", "giverandomitem 1;"));
        CHECK(pool_w->inventory_count == 1u);
        CHECK(pool_w->inventory[0].unidentified);
        CHECK(pool_w->log_count > 0u);
        CHECK(strcmp(pool_w->log_lines[pool_w->log_count - 1u], "RandomLoot") == 0);

        CHECK(inq_world_start_dialogue(pool_w, 0u, 800u, 600u) &&
              inq_world_dialogue_choose(pool_w, 0u, 800u, 600u));
        CHECK(pool_w->inventory_count == 0u);
        pool_w->ground_items = calloc(1u, sizeof *pool_w->ground_items);
        CHECK(pool_w->ground_items != NULL);
        pool_w->ground_item_count = 1u;
        pool_w->ground_items[0] = (struct inq_world_item){
            .kind = 0u, .x = pool_w->player_x, .y = pool_w->player_y,
            .count = 1u, .item_id = "SwordA", .vis_name = "Sword A",
        };
        pool_w->pending_kind = INQ_INTERACT_ITEM;
        pool_w->pending_index = 0;
        inq_world_step(pool_w, 800u, 600u);
        CHECK(pool_w->ground_items[0].collected);
        CHECK(pool_w->inventory_count == 1u);
        CHECK(pool_w->inventory[0].unidentified);
        CHECK(pool_w->log_count > 0u);
        CHECK(strcmp(pool_w->log_lines[pool_w->log_count - 1u],
                     "Picked up Unidentified Weapon") == 0);
        pool_w->trade_npc_index = 0;
        CHECK(inq_world_trade_identify(pool_w, 0u));
        CHECK(!pool_w->inventory[0].unidentified);

        pool_w->trade_npc_index = -1;
        CHECK(inq_world_start_dialogue(pool_w, 0u, 800u, 600u) &&
              inq_world_dialogue_choose(pool_w, 0u, 800u, 600u));
        CHECK(pool_w->inventory_count == 0u);
        memcpy(pool_w->npcs[0].dialogue, original_dialogue, sizeof original_dialogue);

        /* Reuse the spent script object and ground item for container loot. */
        struct inq_world_object *container = &pool_w->objects[loot_object_index];
        *container = (struct inq_world_object){
            .kind = INQ_OBJ_CONTAINER, .x = pool_w->player_x, .y = pool_w->player_y,
            .interact_x = pool_w->player_x, .interact_y = pool_w->player_y,
            .map_index = SIZE_MAX - loot_object_index,
        };
        struct inq_world_item *loot = &pool_w->ground_items[0];
        loot->kind = 1u;
        loot->collected = false;
        loot->map_index = 1u;
        pool_w->pending_kind = INQ_INTERACT_OBJECT;
        pool_w->pending_index = (int32_t)loot_object_index;
        inq_world_step(pool_w, 800u, 600u);
        CHECK(inq_world_take_ui_action(pool_w) == INQ_WORLD_UI_CONTAINER);
        CHECK(inq_world_container_is_open(pool_w));
        CHECK(!container->looted && !loot->collected && pool_w->inventory_count == 0u);
        CHECK(inq_world_container_take_all(pool_w));
        CHECK(container->looted);
        CHECK(loot->collected);
        CHECK(pool_w->inventory_count == 1u);
        CHECK(pool_w->inventory[0].unidentified);
        CHECK(pool_w->log_count > 0u);
        CHECK(strcmp(pool_w->log_lines[pool_w->log_count - 1u],
                     "Picked up Unidentified Weapon") == 0);
        inq_world_container_close(pool_w);
        CHECK(!inq_world_container_is_open(pool_w));

        /* Picking up unidentified loot leaves only the known copy repairable and sellable. */
        CHECK(strcmp(pool_w->inventory[0].item_id, "SwordA") == 0);
        CHECK(pool_w->inventory[0].count == 1u);
        CHECK(pool_w->equip[INQ_EQUIP_WEAPON][0] == '\0');
        CHECK(inq_world_set_inv_unidentified(pool_w, 0u, false));
        pool_w->gold = 1000;
        pool_w->trade_npc_index = 0;
        CHECK(inq_world_set_inv_durability(pool_w, 0u, 10));
        const int64_t single_rep = inq_world_trade_repair_cost(pool_w, 0u);
        CHECK(single_rep > 0);
        pool_w->trade_npc_index = -1;
        *loot = (struct inq_world_item){
            .collected = false, .kind = 0u, .x = pool_w->player_x, .y = pool_w->player_y,
            .count = 1u, .item_id = "SwordA", .vis_name = "Sword A",
        };
        pool_w->pending_kind = INQ_INTERACT_ITEM;
        pool_w->pending_index = 0;
        inq_world_step(pool_w, 800u, 600u);
        CHECK(loot->collected);
        CHECK(pool_w->inventory[0].count == 2u);
        CHECK(inq_world_inv_unidentified_count(&pool_w->inventory[0]) == 1u);
        CHECK(pool_w->log_count > 0u);
        CHECK(strcmp(pool_w->log_lines[pool_w->log_count - 1u],
                     "Picked up Unidentified Weapon") == 0);

        pool_w->trade_npc_index = 0;
        CHECK(inq_world_inv_worn_count(&pool_w->inventory[0]) == 1u);
        CHECK(inq_world_trade_repair_cost(pool_w, 0u) == single_rep);
        CHECK(inq_world_trade_repair(pool_w, 0u));
        CHECK(pool_w->inventory[0].count == 2u);
        CHECK(inq_world_inv_worn_count(&pool_w->inventory[0]) == 0u);
        CHECK(pool_w->inventory[0].durability == 40);
        CHECK(inq_world_inv_unidentified_count(&pool_w->inventory[0]) == 1u);
        CHECK(inq_world_trade_sell_price(pool_w, 0u) > 0);
        CHECK(inq_world_trade_sell(pool_w, 0u));
        CHECK(pool_w->inventory[0].count == 1u);
        CHECK(inq_world_inv_unidentified_count(&pool_w->inventory[0]) == 1u);
        CHECK(inq_world_trade_sell_price(pool_w, 0u) == 0);
        CHECK(!inq_world_trade_sell(pool_w, 0u));
        CHECK(!inq_world_use_or_equip_inv(pool_w, 0u));
        CHECK(inq_world_trade_identify(pool_w, 0u));
        CHECK(inq_world_inv_unidentified_count(&pool_w->inventory[0]) == 0u);

        /* A merchant purchase adds a usable copy without increasing the identify fee. */
        CHECK(inq_world_set_inv_unidentified(pool_w, 0u, true));
        CHECK(inq_world_trade_stock_item(pool_w, 0u, NULL) == &pool_w->itm_db.items[0]);
        CHECK(inq_world_trade_stock_qty(pool_w, 0u) >= 1u);
        const int64_t ident_before = inq_world_trade_identify_cost(pool_w, 0u);
        CHECK(ident_before > 0);
        CHECK(inq_world_trade_buy(pool_w, 0u));
        CHECK(pool_w->inventory[0].count == 2u);
        CHECK(inq_world_inv_unidentified_count(&pool_w->inventory[0]) == 1u);
        CHECK(inq_world_trade_identify_cost(pool_w, 0u) == ident_before);
        CHECK(inq_world_save_capture(pool_w, &save));
        CHECK(inq_world_save_restore(pool_w, &save, 800u, 600u));
        pool_w->trade_npc_index = 0;
        CHECK(pool_w->inventory[0].count == 2u);
        CHECK(inq_world_inv_unidentified_count(&pool_w->inventory[0]) == 1u);
        CHECK(inq_world_trade_identify_cost(pool_w, 0u) == ident_before);
        CHECK(inq_world_use_or_equip_inv(pool_w, 0u));
        CHECK(strcmp(pool_w->equip[INQ_EQUIP_WEAPON], "SwordA") == 0);
        CHECK(pool_w->inventory[0].count == 1u);
        CHECK(inq_world_inv_unidentified_count(&pool_w->inventory[0]) == 1u);
        CHECK(!inq_world_use_or_equip_inv(pool_w, 0u));

        /* A sale at the gold cap preserves both inventory and stock. */
        CHECK(inq_world_trade_identify(pool_w, 0u));
        CHECK(inq_world_trade_sell_price(pool_w, 0u) > 0);
        pool_w->gold = INT32_MAX;
        const uint32_t stock_before = inq_world_trade_stock_qty(pool_w, 0u);
        CHECK(!inq_world_trade_sell(pool_w, 0u));
        CHECK(pool_w->gold == INT32_MAX);
        CHECK(pool_w->inventory_count == 1u);
        CHECK(pool_w->inventory[0].count == 1u);
        CHECK(inq_world_trade_stock_qty(pool_w, 0u) == stock_before);

        /* A sale at the stock cap preserves gold, inventory, and stock. */
        char sh_scope[48];
        CHECK(inq_world_trade_npc_scope(pool_w, &pool_w->npcs[0], "$sh:", sh_scope, sizeof sh_scope));
        size_t stock_flag = 0u;
        while (stock_flag < pool_w->script_flag_count &&
               (!eq_ci(pool_w->script_flags[stock_flag].scope, sh_scope) ||
                !eq_ci(pool_w->script_flags[stock_flag].name, "sworda")))
            ++stock_flag;
        CHECK(stock_flag < pool_w->script_flag_count);
        const int32_t saved_stock = pool_w->script_flags[stock_flag].value;
        pool_w->script_flags[stock_flag].value = INT32_MAX;
        pool_w->gold = 100;
        CHECK(inq_world_trade_stock_qty(pool_w, 0u) == (uint32_t)INT32_MAX);
        CHECK(!inq_world_trade_sell(pool_w, 0u));
        CHECK(pool_w->gold == 100);
        CHECK(pool_w->inventory_count == 1u);
        CHECK(pool_w->inventory[0].count == 1u);
        CHECK(inq_world_trade_stock_qty(pool_w, 0u) == (uint32_t)INT32_MAX);
        pool_w->script_flags[stock_flag].value = saved_stock;
        pool_w->gold = INT32_MAX;

        CHECK(!pool_w->inventory[0].unidentified && pool_w->inventory[0].unidentified_count == 0u);
        pool_w->inventory[0].count = (uint32_t)INT32_MAX + 1u;
        CHECK(!inq_world_set_inv_unidentified(pool_w, 0u, true));
        CHECK(!pool_w->inventory[0].unidentified && pool_w->inventory[0].unidentified_count == 0u);
        pool_w->inventory[0].count = 1u;
    }

    /* Consuming the worn potion leaves the pristine copy at full value. */
    {
        const struct inq_item_def orig_item1 = pool_w->itm_db.items[1];
        const int32_t orig_hp = pool_w->hp;
        const int32_t orig_max_hp = pool_w->max_hp;
        pool_w->itm_db.items[1] = (struct inq_item_def){
            .name = "PotionD", .type = 3u,
            .price = 60, .max_durability = 10, .potion_type = 0,
        };
        pool_w->inventory_count = 0u;
        pool_w->max_hp = 50;
        pool_w->hp = 10;
        CHECK(inq_world_add_inventory(pool_w, "PotionD", "Durable Flask", 1u));
        CHECK(inq_world_set_inv_worn(pool_w, 0u, 1u, 4));
        const int32_t worn_sell = inq_world_trade_sell_price(pool_w, 0u);
        CHECK(worn_sell > 0);
        CHECK(inq_world_add_inventory(pool_w, "PotionD", "Durable Flask", 1u));
        CHECK(pool_w->inventory[0].count == 2u);
        CHECK(inq_world_inv_worn_count(&pool_w->inventory[0]) == 1u);
        CHECK(inq_world_use_or_equip_inv(pool_w, 0u));
        CHECK(pool_w->inventory_count == 1u);
        CHECK(pool_w->inventory[0].count == 1u);
        CHECK(inq_world_inv_worn_count(&pool_w->inventory[0]) == 0u);
        CHECK(pool_w->inventory[0].durability == 10);
        CHECK(inq_world_trade_sell_price(pool_w, 0u) > worn_sell);
        pool_w->itm_db.items[1] = orig_item1;
        pool_w->hp = orig_hp;
        pool_w->max_hp = orig_max_hp;
    }

    {
        if (pool_w->equip[INQ_EQUIP_WEAPON][0])
            CHECK(inq_world_unequip_slot(pool_w, INQ_EQUIP_WEAPON));
        pool_w->inventory_count = 0u;
        inq_world_clear_inv_item_meta(pool_w, "SwordA");
        inq_world_clear_inv_item_meta(pool_w, "PotionD");
        pool_w->trade_npc_index = 0;
        pool_w->gold = 10000;

        /* Make the duplicate eligible for CommentSmith's catalog fallback. */
        const struct inq_item_def orig_item1 = pool_w->itm_db.items[1];
        const uint32_t orig_shop_mask = pool_w->npcs[1].shop_type_mask;
        pool_w->itm_db.items[1] = pool_w->itm_db.items[0];
        memcpy(pool_w->itm_db.items[1].name, "sworda", 7u);
        pool_w->npcs[1].shop_type_mask |= 1u << pool_w->itm_db.items[1].type;
        pool_w->trade_npc_index = 1;
        struct inq_world_trade_row rows[INQ_WORLD_TRADE_MAX_STOCK];
        const size_t row_count = inq_world_trade_list_stock(pool_w, rows,
                                                            INQ_WORLD_TRADE_MAX_STOCK);
        size_t count = 0u;
        for (size_t r = 0u; r < row_count; ++r) {
            if (eq_ci(rows[r].item->name, "SwordA"))
                ++count;
        }
        pool_w->npcs[1].shop_type_mask = orig_shop_mask;
        pool_w->itm_db.items[1] = orig_item1;
        pool_w->trade_npc_index = 0;
        CHECK(count == 1u);

        /* Only the pristine, identified copy can be equipped or sold. */
        while (inq_world_trade_stock_count(pool_w) > 0u)
            CHECK(inq_world_trade_buy(pool_w, 0u));
        pool_w->inventory_count = 0u;
        inq_world_clear_inv_item_meta(pool_w, "SwordA");

        CHECK(inq_world_add_inventory(pool_w, "SwordA", NULL, 1u));
        const int32_t pristine_sell = inq_world_trade_sell_price(pool_w, 0u);
        CHECK(pristine_sell > 0);
        pool_w->inventory_count = 0u;

        CHECK(inq_world_add_inventory(pool_w, "SwordA", NULL, 1u));
        CHECK(inq_world_set_inv_durability(pool_w, 0u, 10));
        CHECK(inq_world_set_inv_unidentified(pool_w, 0u, true));
        CHECK(inq_world_add_inventory(pool_w, "SwordA", NULL, 1u));
        const struct inq_world_inv_item *sword = &pool_w->inventory[0];
        CHECK(sword->count == 2u);
        CHECK(inq_world_inv_worn_count(sword) == 1u);
        CHECK(inq_world_inv_unidentified_count(sword) == 1u);
        CHECK(inq_world_inv_worn_unid_count(sword) == 1u);
        CHECK(inq_world_inv_worn_id_count(sword) == 0u);
        CHECK(inq_world_trade_repair_cost(pool_w, 0u) == 0);
        CHECK(!inq_world_trade_repair(pool_w, 0u));
        CHECK(inq_world_trade_sell_price(pool_w, 0u) == pristine_sell);

        CHECK(inq_world_save_capture(pool_w, &save));
        CHECK(inq_world_save_restore(pool_w, &save, 800u, 600u));
        pool_w->trade_npc_index = 0;
        CHECK(inq_world_inv_worn_unid_count(sword) == 1u);
        CHECK(inq_world_inv_worn_id_count(sword) == 0u);
        CHECK(inq_world_trade_repair_cost(pool_w, 0u) == 0);
        CHECK(inq_world_trade_sell_price(pool_w, 0u) == pristine_sell);

        CHECK(inq_world_use_or_equip_inv(pool_w, 0u));
        CHECK(strcmp(pool_w->equip[INQ_EQUIP_WEAPON], "SwordA") == 0);
        int32_t eq_dur = 0, eq_max = 0;
        CHECK(!inq_world_get_equip_durability(pool_w, INQ_EQUIP_WEAPON, &eq_dur, &eq_max) &&
              eq_dur == eq_max);
        CHECK(sword->count == 1u && sword->durability == 10);
        CHECK(inq_world_inv_worn_count(sword) == 1u);
        CHECK(inq_world_inv_unidentified_count(sword) == 1u);
        CHECK(inq_world_inv_worn_unid_count(sword) == 1u);

        CHECK(inq_world_unequip_slot(pool_w, INQ_EQUIP_WEAPON));
        CHECK(sword->count == 2u);
        CHECK(inq_world_inv_worn_unid_count(sword) == 1u);
        CHECK(inq_world_inv_worn_id_count(sword) == 0u);

        const int32_t gold_before = pool_w->gold;
        CHECK(inq_world_trade_sell(pool_w, 0u));
        CHECK(pool_w->gold == gold_before + pristine_sell);
        CHECK(sword->count == 1u && sword->durability == 10);
        CHECK(inq_world_inv_worn_unid_count(sword) == 1u);
        uint32_t wq = 0u;
        CHECK(!inq_world_trade_stock_condition(pool_w, 0u, NULL, NULL, &wq) && wq == 0u);
        CHECK(inq_world_trade_buy(pool_w, 0u));
        CHECK(inq_world_trade_identify(pool_w, 0u));
        pool_w->inventory_count = 0u;
        inq_world_clear_inv_item_meta(pool_w, "SwordA");
        CHECK(inq_world_trade_stock_count(pool_w) == 0u);

        /* Unequal worn copies retain their exact combined durability. */
        CHECK(inq_world_add_inventory(pool_w, "SwordA", NULL, 1u));
        CHECK(inq_world_set_inv_durability(pool_w, 0u, 10));
        const int64_t c10 = inq_world_trade_repair_cost(pool_w, 0u);
        CHECK(inq_world_set_inv_durability(pool_w, 0u, 11));
        const int64_t c11 = inq_world_trade_repair_cost(pool_w, 0u);
        CHECK(c10 > 0 && c11 > 0);
        pool_w->inventory_count = 0u;
        inq_world_clear_inv_item_meta(pool_w, "SwordA");

        CHECK(inq_world_add_inventory(pool_w, "SwordA", NULL, 1u));
        CHECK(inq_world_set_inv_durability(pool_w, 0u, 10));
        CHECK(inq_world_trade_sell(pool_w, 0u));
        CHECK(inq_world_add_inventory(pool_w, "SwordA", NULL, 1u));
        CHECK(inq_world_set_inv_durability(pool_w, 0u, 11));
        CHECK(inq_world_trade_sell(pool_w, 0u));
        int32_t d = 0, md = 0;
        CHECK(inq_world_trade_stock_condition(pool_w, 0u, &d, &md, &wq));
        CHECK(d == 11 && md == 40 && wq == 2u);

        CHECK(inq_world_trade_buy(pool_w, 0u));
        CHECK(sword->durability == 11);
        CHECK(inq_world_trade_stock_condition(pool_w, 0u, &d, &md, &wq));
        CHECK(d == 10 && wq == 1u && inq_world_trade_stock_qty(pool_w, 0u) == 1u);
        CHECK(inq_world_trade_buy(pool_w, 0u));
        CHECK(sword->count == 2u && inq_world_inv_worn_count(sword) == 2u);
        CHECK(sword->durability == 10 && sword->durability_rem == 1u);
        CHECK(inq_world_inv_next_worn_durability(sword) == 11);
        CHECK(inq_world_trade_repair_cost(pool_w, 0u) == c10 + c11);

        CHECK(inq_world_save_capture(pool_w, &save));
        CHECK(inq_world_save_restore(pool_w, &save, 800u, 600u));
        pool_w->trade_npc_index = 0;
        CHECK(sword->durability == 10 && sword->durability_rem == 1u);
        CHECK(inq_world_inv_next_worn_durability(sword) == 11);
        CHECK(inq_world_trade_repair_cost(pool_w, 0u) == c10 + c11);

        CHECK(inq_world_use_or_equip_inv(pool_w, 0u));
        CHECK(inq_world_get_equip_durability(pool_w, INQ_EQUIP_WEAPON, &eq_dur, &eq_max));
        CHECK(eq_dur == 11);
        CHECK(sword->count == 1u && sword->durability == 10 && sword->durability_rem == 0u);
        CHECK(inq_world_inv_next_worn_durability(sword) == 10);

        CHECK(inq_world_unequip_slot(pool_w, INQ_EQUIP_WEAPON));
        CHECK(sword->count == 2u && sword->durability == 10 && sword->durability_rem == 1u);
        CHECK(inq_world_inv_next_worn_durability(sword) == 11);
        CHECK(inq_world_trade_sell(pool_w, 0u));
        CHECK(sword->durability == 10);
        CHECK(inq_world_trade_stock_condition(pool_w, 0u, &d, &md, &wq));
        CHECK(d == 11 && wq == 1u);
        struct inq_world_trade_row single_row;
        CHECK(inq_world_trade_list_stock(pool_w, &single_row, 1u) == 1u &&
              single_row.durability == 11 && single_row.min_durability == 11 &&
              single_row.worn_qty == 1u);
        CHECK(inq_world_trade_sell(pool_w, 0u));
        CHECK(pool_w->inventory_count == 0u);
        CHECK(inq_world_trade_stock_condition(pool_w, 0u, &d, &md, &wq));
        CHECK(d == 11 && wq == 2u);
        struct inq_world_trade_row mixed_row;
        CHECK(inq_world_trade_list_stock(pool_w, &mixed_row, 1u) == 1u &&
              mixed_row.durability == 11 && mixed_row.min_durability == 10 &&
              mixed_row.worn_qty == 2u);
        pool_w->inventory_count = 0u;
        inq_world_clear_inv_item_meta(pool_w, "SwordA");

        /* Failed equipment swaps preserve the unidentified worn copy. */
        inq_world_trade_close(pool_w);
        CHECK(inq_world_add_inventory(pool_w, "SwordA", NULL, 1u));
        CHECK(inq_world_set_inv_durability(pool_w, 0u, 10));
        CHECK(inq_world_set_inv_unidentified(pool_w, 0u, true));
        CHECK(inq_world_add_inventory(pool_w, "SwordA", NULL, 1u));
        for (size_t i = 1u; i < INQ_WORLD_MAX_INVENTORY; ++i) {
            char id[sizeof pool_w->inventory[0].item_id];
            snprintf(id, sizeof id, "RbFill%02zu", i);
            CHECK(inq_world_add_inventory(pool_w, id, NULL, 1u));
        }
        CHECK(pool_w->inventory_count == INQ_WORLD_MAX_INVENTORY);
        if (pool_w->hp <= 0)
            pool_w->hp = pool_w->max_hp = 50;
        const struct inq_item_def orig_rb_item1 = pool_w->itm_db.items[1];
        pool_w->itm_db.items[1] = pool_w->itm_db.items[0];
        strcpy(pool_w->itm_db.items[1].name, "OtherSword");
        strcpy(pool_w->equip[INQ_EQUIP_WEAPON], "OtherSword");
        CHECK(!inq_world_use_or_equip_inv(pool_w, 0u));
        CHECK(strcmp(pool_w->equip[INQ_EQUIP_WEAPON], "OtherSword") == 0);
        CHECK(sword->count == 2u && sword->durability == 10);
        CHECK(inq_world_inv_worn_count(sword) == 1u);
        CHECK(inq_world_inv_unidentified_count(sword) == 1u);
        CHECK(inq_world_inv_worn_unid_count(sword) == 1u);
        CHECK(inq_world_inv_worn_id_count(sword) == 0u);

        CHECK(inq_world_save_capture(pool_w, &save));
        CHECK(inq_world_save_restore(pool_w, &save, 800u, 600u));
        CHECK(sword->durability == 10);
        CHECK(inq_world_inv_worn_unid_count(sword) == 1u);
        CHECK(inq_world_inv_worn_id_count(sword) == 0u);
        memset(pool_w->equip[INQ_EQUIP_WEAPON], 0, sizeof pool_w->equip[INQ_EQUIP_WEAPON]);
        pool_w->itm_db.items[1] = orig_rb_item1;
        pool_w->inventory_count = 0u;
        inq_world_clear_inv_item_meta(pool_w, "SwordA");

        /* Consuming the worn copy leaves the pristine unidentified copy. */
        CHECK(inq_world_add_inventory(pool_w, "SwordA", NULL, 1u));
        CHECK(inq_world_set_inv_durability(pool_w, 0u, 10));
        CHECK(pool_w->ground_item_count >= 1u && pool_w->ground_items != NULL);
        pool_w->ground_items[0] = (struct inq_world_item){
            .kind = 0u, .x = pool_w->player_x, .y = pool_w->player_y,
            .count = 1u, .item_id = "SwordA", .vis_name = "Sword A",
        };
        pool_w->pending_kind = INQ_INTERACT_ITEM;
        pool_w->pending_index = 0;
        inq_world_step(pool_w, 800u, 600u);
        CHECK(sword->count == 2u && sword->durability == 10);
        CHECK(inq_world_inv_worn_count(sword) == 1u);
        CHECK(inq_world_inv_unidentified_count(sword) == 1u);
        CHECK(inq_world_inv_worn_unid_count(sword) == 0u);
        CHECK(inq_world_inv_worn_id_count(sword) == 1u);

        char orig_dlg[sizeof pool_w->npcs[0].dialogue];
        memcpy(orig_dlg, pool_w->npcs[0].dialogue, sizeof orig_dlg);
        strcpy(pool_w->npcs[0].dialogue, "destroy_one");
        CHECK(inq_world_start_dialogue(pool_w, 0u, 800u, 600u) &&
              inq_world_dialogue_choose(pool_w, 0u, 800u, 600u));
        memcpy(pool_w->npcs[0].dialogue, orig_dlg, sizeof orig_dlg);
        CHECK(pool_w->inventory_count == 1u && sword->count == 1u && sword->durability == 40);
        CHECK(inq_world_inv_worn_count(sword) == 0u);
        CHECK(inq_world_inv_unidentified_count(sword) == 1u);
        CHECK(inq_world_inv_worn_unid_count(sword) == 0u);

        CHECK(inq_world_save_capture(pool_w, &save));
        CHECK(inq_world_save_restore(pool_w, &save, 800u, 600u));
        CHECK(pool_w->inventory_count == 1u && sword->count == 1u && sword->durability == 40);
        CHECK(inq_world_inv_worn_count(sword) == 0u);
        CHECK(inq_world_inv_unidentified_count(sword) == 1u);
        CHECK(inq_world_inv_worn_unid_count(sword) == 0u);
        pool_w->inventory_count = 0u;
        inq_world_clear_inv_item_meta(pool_w, "SwordA");

        /* Buyback stock belongs to a single merchant on a single map. */
        CHECK(pool_w->npc_count == 2u);
        pool_w->npcs[2] = pool_w->npcs[0];
        pool_w->npcs[2].map_index = 1u;
        pool_w->npc_count = 3u;
        pool_w->trade_npc_index = 0;
        uint32_t wq0 = 0u;
        CHECK(inq_world_trade_stock_condition(pool_w, 0u, NULL, NULL, &wq0) && wq0 > 0u);

        pool_w->trade_npc_index = 2;
        CHECK(inq_world_trade_stock_count(pool_w) == 1u && inq_world_trade_stock_qty(pool_w, 0u) == 1u);
        CHECK(!inq_world_trade_stock_condition(pool_w, 0u, NULL, NULL, &wq0) && wq0 == 0u);

        pool_w->trade_npc_index = 0;
        strcpy(pool_w->level_name, "otherarea");
        CHECK(inq_world_trade_stock_count(pool_w) == 1u && inq_world_trade_stock_qty(pool_w, 0u) == 1u);
        CHECK(!inq_world_trade_stock_condition(pool_w, 0u, NULL, NULL, &wq0) && wq0 == 0u);

        strcpy(pool_w->level_name, "testarea");
        pool_w->npc_count = 2u;
        CHECK(inq_world_trade_stock_condition(pool_w, 0u, NULL, NULL, &wq0) && wq0 > 0u);

        /* Reject batch fees above the maximum gold balance. */
        pool_w->trade_npc_index = 0;
        CHECK(inq_world_add_inventory(pool_w, "SwordA", NULL, 1u));
        pool_w->inventory[0].count = (uint32_t)INT32_MAX;
        pool_w->inventory[0].worn_count = (uint32_t)INT32_MAX;
        pool_w->inventory[0].durability = 10;
        pool_w->inventory[0].unidentified = false;
        pool_w->inventory[0].unidentified_count = 0u;
        pool_w->inventory[0].worn_unid_count = 0u;
        pool_w->gold = INT32_MAX;
        CHECK(inq_world_trade_repair_cost(pool_w, 0u) > (int64_t)INT32_MAX);
        CHECK(!inq_world_trade_repair(pool_w, 0u));
        CHECK(pool_w->gold == INT32_MAX);
        CHECK(inq_world_inv_worn_count(&pool_w->inventory[0]) == (uint32_t)INT32_MAX);

        pool_w->inventory[0].unidentified = true;
        pool_w->inventory[0].unidentified_count = (uint32_t)INT32_MAX;
        CHECK(inq_world_trade_identify_cost(pool_w, 0u) > (int64_t)INT32_MAX);
        CHECK(!inq_world_trade_identify(pool_w, 0u));
        CHECK(pool_w->gold == INT32_MAX);
        CHECK(inq_world_inv_unidentified_count(&pool_w->inventory[0]) == (uint32_t)INT32_MAX);

        /* Identified and unidentified copies maintain independent worn pools. */
        pool_w->inventory_count = 0u;
        inq_world_clear_inv_item_meta(pool_w, "SwordA");
        if (pool_w->hp <= 0)
            pool_w->hp = pool_w->max_hp = 50;
        pool_w->trade_npc_index = 0;
        pool_w->gold = 10000;
        CHECK(inq_world_add_inventory(pool_w, "SwordA", NULL, 1u));
        CHECK(inq_world_set_inv_durability(pool_w, 0u, 30));
        const int64_t rep30 = inq_world_trade_repair_cost(pool_w, 0u);
        const int32_t sell30 = inq_world_trade_sell_price(pool_w, 0u);
        CHECK(rep30 > 0 && sell30 > 0);
        pool_w->inventory_count = 0u;
        inq_world_clear_inv_item_meta(pool_w, "SwordA");

        CHECK(inq_world_add_inventory(pool_w, "SwordA", NULL, 1u));
        CHECK(inq_world_set_inv_durability(pool_w, 0u, 10));
        CHECK(inq_world_set_inv_unidentified(pool_w, 0u, true));
        CHECK(inq_world_add_inventory(pool_w, "SwordA", NULL, 1u));
        CHECK(inq_world_push_inv_worn(pool_w, 0u, 30));
        CHECK(inq_world_inv_worn_count(sword) == 2u);
        CHECK(inq_world_inv_worn_unid_count(sword) == 1u);
        CHECK(inq_world_inv_worn_id_count(sword) == 1u);
        CHECK(inq_world_inv_next_worn_durability(sword) == 30);
        CHECK(inq_world_trade_repair_cost(pool_w, 0u) == rep30);
        CHECK(inq_world_trade_sell_price(pool_w, 0u) == sell30);

        CHECK(inq_world_save_capture(pool_w, &save));
        CHECK(inq_world_save_restore(pool_w, &save, 800u, 600u));
        pool_w->trade_npc_index = 0;
        CHECK(inq_world_inv_worn_unid_count(sword) == 1u);
        CHECK(inq_world_inv_worn_id_count(sword) == 1u);
        CHECK(inq_world_inv_next_worn_durability(sword) == 30);
        CHECK(inq_world_trade_repair_cost(pool_w, 0u) == rep30);
        CHECK(inq_world_trade_sell_price(pool_w, 0u) == sell30);

        CHECK(inq_world_use_or_equip_inv(pool_w, 0u));
        int32_t d_eq = 0, d_max = 0;
        CHECK(inq_world_get_equip_durability(pool_w, INQ_EQUIP_WEAPON, &d_eq, &d_max) &&
              d_eq == 30);
        CHECK(sword->count == 1u && sword->durability == 10);
        CHECK(inq_world_inv_worn_unid_count(sword) == 1u);
        CHECK(inq_world_inv_worn_id_count(sword) == 0u);

        CHECK(inq_world_unequip_slot(pool_w, INQ_EQUIP_WEAPON));
        CHECK(inq_world_inv_worn_unid_count(sword) == 1u);
        CHECK(inq_world_inv_worn_id_count(sword) == 1u);
        CHECK(inq_world_inv_next_worn_durability(sword) == 30);
        CHECK(inq_world_trade_repair_cost(pool_w, 0u) == rep30);

        CHECK(inq_world_trade_repair(pool_w, 0u));
        CHECK(inq_world_inv_worn_id_count(sword) == 0u);
        CHECK(inq_world_inv_worn_unid_count(sword) == 1u);
        CHECK(inq_world_trade_repair_cost(pool_w, 0u) == 0);

        CHECK(inq_world_trade_identify(pool_w, 0u));
        CHECK(inq_world_inv_worn_unid_count(sword) == 0u);
        CHECK(inq_world_inv_worn_id_count(sword) == 1u);
        CHECK(inq_world_inv_next_worn_durability(sword) == 10);
        pool_w->inventory_count = 0u;
        inq_world_clear_inv_item_meta(pool_w, "SwordA");
    }

    {
        CHECK(inq_world_add_inventory(pool_w, "SwordA", NULL, 1u));
        CHECK(inq_world_set_inv_durability(pool_w, 0u, 10));
        CHECK(inq_world_set_inv_unidentified(pool_w, 0u, true));
        CHECK(inq_world_add_inventory(pool_w, "SwordA", NULL, 2u));
        CHECK(inq_world_push_inv_worn(pool_w, 0u, 10));
        CHECK(inq_world_push_inv_worn(pool_w, 0u, 11));
        CHECK(inq_world_save_capture(pool_w, &save));

        /* Legacy metadata stores both worn pools under the same quotient and remainder. */
        enum { UID, DUR, W, DR, WU, WUD, WUR, KEY_COUNT };
        static const char *const keys[KEY_COUNT] = {
            [UID] = "$inv_uid", [DUR] = "$inv_dur", [W] = "$inv_w", [DR] = "$inv_dr",
            [WU] = "$inv_wu", [WUD] = "$inv_wud", [WUR] = "$inv_wur",
        };
        static const int32_t mixed_values[KEY_COUNT] = {
            [UID] = 1, [DUR] = 11, [W] = 2, [DR] = 1, [WU] = 1, [WUD] = 0, [WUR] = 0,
        };
        struct inq_world_script_var *flags[KEY_COUNT] = {0};
        for (size_t i = 0u; i < save.script_flag_count; ++i) {
            struct inq_world_script_var *flag = &save.script_flags[i];
            if (strcmp(flag->name, "sworda") != 0)
                continue;
            for (size_t k = 0u; k < KEY_COUNT; ++k) {
                if (strcmp(flag->scope, keys[k]) == 0) {
                    flags[k] = flag;
                    break;
                }
            }
        }
        for (size_t k = 0u; k < KEY_COUNT; ++k) {
            CHECK(k == WUR || flags[k] != NULL);
            if (flags[k])
                flags[k]->value = mixed_values[k];
        }

        save.inventory[0].count = 2u;
        CHECK(inq_world_save_restore(pool_w, &save, 800u, 600u));
        const struct inq_world_inv_item *sword = &pool_w->inventory[0];
        CHECK(sword->count == 2u);
        CHECK(inq_world_inv_worn_id_count(sword) == 1u);
        CHECK(inq_world_inv_next_worn_durability(sword) == 11);
        CHECK(sword->durability_rem == 0u);
        CHECK(inq_world_inv_worn_unid_count(sword) == 1u);
        CHECK(sword->worn_unid_durability == 10 && sword->worn_unid_rem == 0u);

        pool_w->trade_npc_index = 0;
        pool_w->gold = 10000;
        CHECK(inq_world_trade_identify(pool_w, 0u));
        CHECK(inq_world_inv_worn_id_count(sword) == 2u);
        CHECK(sword->durability == 10 && sword->durability_rem == 1u);

        flags[UID]->value = 2;
        flags[WU]->value = 2;
        CHECK(inq_world_save_restore(pool_w, &save, 800u, 600u));
        CHECK(sword->count == 2u);
        CHECK(inq_world_inv_worn_id_count(sword) == 0u);
        CHECK(inq_world_inv_worn_unid_count(sword) == 2u);
        CHECK(sword->worn_unid_durability == 10 && sword->worn_unid_rem == 1u);

        inq_world_trade_close(pool_w);
        pool_w->inventory_count = 0u;
        inq_world_clear_inv_item_meta(pool_w, "SwordA");
    }

    {
        pool_w->inventory_count = 0u;
        inq_world_clear_inv_item_meta(pool_w, "SwordA");
        CHECK(inq_world_add_inventory(pool_w, "SwordA", NULL, 1u));
        CHECK(inq_world_set_inv_durability(pool_w, 0u, 10));
        pool_w->trade_npc_index = 0;
        pool_w->gold = 10000;
        const int64_t rep_one = inq_world_trade_repair_cost(pool_w, 0u);
        CHECK(rep_one > 0);
        inq_world_trade_close(pool_w);
        CHECK(inq_world_save_capture(pool_w, &save));

        bool found_worn = false;
        bool found_durability = false;
        for (size_t i = 0u; i < save.script_flag_count; ++i) {
            struct inq_world_script_var *flag = &save.script_flags[i];
            if (strcmp(flag->name, "sworda") != 0)
                continue;
            if (strcmp(flag->scope, "$inv_dur") == 0) {
                CHECK(flag->value == 11);
                found_durability = true;
            } else if (strcmp(flag->scope, "$inv_w") == 0) {
                found_worn = true;
                flag->value = 0;
            } else if (strcmp(flag->scope, "$inv_dr") == 0 ||
                       strcmp(flag->scope, "$inv_wu") == 0 ||
                       strcmp(flag->scope, "$inv_uid") == 0 ||
                       strcmp(flag->scope, "$inv_wud") == 0 ||
                       strcmp(flag->scope, "$inv_wur") == 0) {
                flag->value = 0;
            }
        }
        CHECK(found_worn && found_durability);

        CHECK(inq_world_save_restore(pool_w, &save, 800u, 600u));
        const struct inq_world_inv_item *sword = &pool_w->inventory[0];
        CHECK(sword->count == 1u && inq_world_inv_worn_id_count(sword) == 1u &&
              sword->durability == 10);
        CHECK(inq_world_add_inventory(pool_w, "SwordA", NULL, 1u));
        CHECK(inq_world_save_capture(pool_w, &save));
        CHECK(inq_world_save_restore(pool_w, &save, 800u, 600u));
        CHECK(sword->count == 2u);
        CHECK(inq_world_inv_worn_id_count(sword) == 1u);
        CHECK(inq_world_inv_worn_count(sword) == 1u);
        CHECK(inq_world_inv_next_worn_durability(sword) == 10);
        pool_w->trade_npc_index = 0;
        CHECK(inq_world_trade_repair_cost(pool_w, 0u) == rep_one);

        inq_world_trade_close(pool_w);
        pool_w->inventory_count = 0u;
        inq_world_clear_inv_item_meta(pool_w, "SwordA");
    }

    {
        CHECK(inq_world_add_inventory(pool_w, "SwordA", NULL, 1u));
        CHECK(inq_world_set_inv_durability(pool_w, 0u, 10));
        CHECK(inq_world_set_inv_unidentified(pool_w, 0u, true));
        CHECK(inq_world_add_inventory(pool_w, "SwordA", NULL, 2u));
        CHECK(inq_world_push_inv_worn(pool_w, 0u, 10));
        CHECK(inq_world_push_inv_worn(pool_w, 0u, 11));
        CHECK(inq_world_save_capture(pool_w, &save));

        save.inventory[0].count = 2u;
        for (size_t i = 0u; i < save.script_flag_count; ++i) {
            struct inq_world_script_var *flag = &save.script_flags[i];
            if (strcmp(flag->name, "sworda") != 0)
                continue;
            if (strcmp(flag->scope, "$inv_uid") == 0 ||
                strcmp(flag->scope, "$inv_dr") == 0 ||
                strcmp(flag->scope, "$inv_wu") == 0)
                flag->value = 1;
            else if (strcmp(flag->scope, "$inv_dur") == 0)
                flag->value = 11;
            else if (strcmp(flag->scope, "$inv_w") == 0)
                flag->value = 2;
            else if (strcmp(flag->scope, "$inv_wud") == 0 ||
                     strcmp(flag->scope, "$inv_wur") == 0)
                flag->value = 0;
        }
        CHECK(inq_world_save_restore(pool_w, &save, 800u, 600u));

        char orig_dlg[sizeof pool_w->npcs[0].dialogue];
        strcpy(orig_dlg, pool_w->npcs[0].dialogue);
        strcpy(pool_w->npcs[0].dialogue, "destroy_one");
        CHECK(inq_world_start_dialogue(pool_w, 0u, 800u, 600u) &&
              inq_world_dialogue_choose(pool_w, 0u, 800u, 600u));
        strcpy(pool_w->npcs[0].dialogue, orig_dlg);
        CHECK(inq_world_save_capture(pool_w, &save) &&
              inq_world_save_restore(pool_w, &save, 800u, 600u));

        const struct inq_world_inv_item *sword = &pool_w->inventory[0];
        CHECK(sword->count == 1u);
        CHECK(inq_world_inv_unidentified_count(sword) == 1u);
        CHECK(inq_world_inv_worn_unid_count(sword) == 1u);
        CHECK(sword->worn_unid_durability == 10);

        inq_world_trade_close(pool_w);
        pool_w->inventory_count = 0u;
        inq_world_clear_inv_item_meta(pool_w, "SwordA");
    }

    /* Leave no stacks that could absorb either random reward. */
    pool_w->inventory_count = 0u;
    for (size_t i = 0u; i < INQ_WORLD_MAX_INVENTORY; ++i) {
        char id[sizeof pool_w->inventory[0].item_id];
        snprintf(id, sizeof id, "Filler%02zu", i);
        CHECK(inq_world_add_inventory(pool_w, id, NULL, 1u));
    }
    CHECK(pool_w->inventory_count == INQ_WORLD_MAX_INVENTORY);
    inq_world_trade_close(pool_w);
    /* The failure diagnostic replaces the oldest entry in a full log. */
    while (pool_w->log_count < INQ_WORLD_LOG_MAX)
        inq_world_push_log(pool_w, "Inventory fixture");
    const size_t logs_before_rand = pool_w->log_count;
    strcpy(pool_w->npcs[0].dialogue, "random_item");
    CHECK(inq_world_start_dialogue(pool_w, 0u, 800u, 600u));
    const uint32_t log_seq_before_rand = pool_w->log_seq;
    const uint32_t dlg_rng_before = pool_w->dlg.rng_state;
    CHECK(!inq_world_dialogue_choose(pool_w, 0u, 800u, 600u));
    CHECK(pool_w->dlg.rng_state == dlg_rng_before);
    CHECK(pool_w->log_count == logs_before_rand);
    CHECK(pool_w->log_seq == log_seq_before_rand + 1u);
    CHECK(strcmp(pool_w->log_lines[logs_before_rand - 1u], "Cannot apply dialogue action") == 0);

    CHECK(pool_w->inventory_count == INQ_WORLD_MAX_INVENTORY);
    const uint64_t combat_rng_before = pool_w->combat_rng;
    CHECK(step_test_map_script(pool_w, "FullRandomLoot", "giverandomitem 1;"));
    CHECK(pool_w->combat_rng == combat_rng_before);
    CHECK(pool_w->inventory_count == INQ_WORLD_MAX_INVENTORY);

    const char *gamedata = getenv("INQ_GAMEDATA");
    if (gamedata && *gamedata) {
        inq_world_destroy(w);
        CHECK(inq_world_init(w, gamedata, "hillbrandt", false, 0, 0, 800u, 600u));
        const char *const merchant_ids[] = { "VictorHammerhand", "Wurtenrodt" };
        for (size_t m = 0u; m < sizeof merchant_ids / sizeof merchant_ids[0]; ++m) {
            size_t i = 0u;
            while (i < w->npc_count && !eq_ci(w->npcs[i].id, merchant_ids[m]))
                ++i;
            CHECK(i < w->npc_count);
            w->trade_npc_index = (int32_t)i;
            const struct inq_world_npc *npc = &w->npcs[i];
            const bool smith = m == 0u;
            if (smith) {
                CHECK(npc->shop_type_mask != 0u);
                for (size_t j = 0u; j < npc->shop_item_count; ++j) {
                    entry = inq_itm_find(&w->itm_db, npc->shop_items[j]);
                    CHECK(entry && entry->type != 3u);
                }
            } else {
                CHECK(npc->shop_type_mask == (1u << 3));
            }
            CHECK(inq_world_trade_can_repair(w) == smith);
            CHECK(inq_world_trade_can_identify(w));
            const size_t count = inq_world_trade_stock_count(w);
            CHECK(count > 0u);
            for (size_t j = 0u; j < count; ++j) {
                entry = inq_world_trade_stock_item(w, j, NULL);
                CHECK(entry != NULL);
                size_t k = 0u;
                while (k < npc->shop_item_count && !eq_ci(npc->shop_items[k], entry->name))
                    ++k;
                if (smith)
                    CHECK(entry->type != 3u);
                if (k == npc->shop_item_count)
                    CHECK(entry->type < 17u && ((npc->shop_type_mask >> entry->type) & 1u) != 0u);
            }
            if (smith) {
                CHECK((npc->shop_type_mask & (1u << 14)) == 0u);
                const struct inq_item_def *untouched_fnv = NULL;
                for (size_t j = count; j > 0u; --j) {
                    entry = inq_world_trade_stock_item(w, j - 1u, NULL);
                    size_t k = 0u;
                    while (k < npc->shop_item_count && !eq_ci(npc->shop_items[k], entry->name))
                        ++k;
                    if (k == npc->shop_item_count) {
                        untouched_fnv = entry;
                        break;
                    }
                }
                CHECK(untouched_fnv != NULL);
                const struct inq_item_def *sold_gems[32];
                size_t sold_count = 0u;
                bool sale_refused = false;
                for (size_t k = 0u; k < w->itm_db.count; ++k) {
                    const struct inq_item_def *gem = &w->itm_db.items[k];
                    if (gem->type >= 17u ||
                        ((npc->shop_type_mask >> gem->type) & 1u) != 0u ||
                        gem->price <= 0 ||
                        inq_itm_find(&w->itm_db, gem->name) != gem)
                        continue;

                    size_t shop_idx = 0u;
                    while (shop_idx < npc->shop_item_count &&
                           !eq_ci(npc->shop_items[shop_idx], gem->name))
                        ++shop_idx;
                    if (shop_idx < npc->shop_item_count)
                        continue;

                    size_t inv_idx = 0u;
                    while (inv_idx < w->inventory_count &&
                           !eq_ci(w->inventory[inv_idx].item_id, gem->name))
                        ++inv_idx;
                    if (inv_idx == w->inventory_count) {
                        CHECK(w->inventory_count < INQ_WORLD_MAX_INVENTORY);
                        CHECK(inq_world_add_inventory(w, gem->name, NULL, 1u));
                    }
                    CHECK(inv_idx < w->inventory_count);
                    CHECK(eq_ci(w->inventory[inv_idx].item_id, gem->name));
                    const size_t inventory_count = w->inventory_count;
                    const uint32_t quantity = w->inventory[inv_idx].count;
                    sale_refused = !inq_world_trade_sell(w, inv_idx);
                    if (sale_refused) {
                        CHECK(w->inventory_count == inventory_count);
                        CHECK(eq_ci(w->inventory[inv_idx].item_id, gem->name));
                        CHECK(w->inventory[inv_idx].count == quantity);
                    } else {
                        CHECK(sold_count < sizeof sold_gems / sizeof sold_gems[0]);
                        sold_gems[sold_count++] = gem;
                    }

                    if (sold_count == 10u || sale_refused) {
                        CHECK(inq_world_trade_stock_count(w) == 32u);
                        for (size_t n = 0u; n < sold_count; ++n) {
                            size_t j = 0u;
                            while (j < 32u &&
                                   inq_world_trade_stock_item(w, j, NULL) != sold_gems[n])
                                ++j;
                            CHECK(j < 32u);
                            CHECK(inq_world_trade_stock_qty(w, j) > 0u);
                        }
                    }
                    if (sale_refused)
                        break;
                }
                CHECK(sold_count >= 10u);
                CHECK(sale_refused);
                /* Retain the sale candidates across world reinitialization. */
                size_t displacement_sales[INQ_WORLD_TRADE_MAX_STOCK];
                for (size_t j = 0u; j < sold_count; ++j)
                    displacement_sales[j] = (size_t)(sold_gems[j] - w->itm_db.items);

                const struct inq_item_def *committed[32];
                uint32_t committed_qty[32];
                CHECK(inq_world_trade_stock_count(w) == 32u);
                for (size_t j = 0u; j < 32u; ++j) {
                    committed[j] = inq_world_trade_stock_item(w, j, NULL);
                    CHECK(committed[j] != NULL && committed[j] != untouched_fnv);
                    committed_qty[j] = inq_world_trade_stock_qty(w, j);
                    CHECK(committed_qty[j] > 0u);
                    size_t k = 0u;
                    while (k < npc->shop_item_count &&
                           !eq_ci(npc->shop_items[k], committed[j]->name))
                        ++k;
                    if (k == npc->shop_item_count) {
                        size_t n = 0u;
                        while (n < sold_count && sold_gems[n] != committed[j])
                            ++n;
                        CHECK(n < sold_count);
                    }
                }
                char victor_sh_scope[48];
                CHECK(inq_world_trade_npc_scope(w, npc, "$sh:", victor_sh_scope, sizeof victor_sh_scope));
                for (size_t j = 0u; j < w->script_flag_count; ++j) {
                    const struct inq_world_script_var *var = &w->script_flags[j];
                    CHECK(!eq_ci(var->scope, victor_sh_scope) ||
                          !eq_ci(var->name, untouched_fnv->name));
                }
                CHECK(inq_world_add_inventory(w, untouched_fnv->name, NULL, 1u));
                const size_t inv_idx = combat_inventory_index(w, untouched_fnv->name);
                CHECK(inv_idx < w->inventory_count);
                const size_t inventory_count = w->inventory_count;
                const uint32_t quantity = w->inventory[inv_idx].count;
                const int32_t sell_price = inq_world_trade_sell_price(w, inv_idx);
                CHECK(sell_price > 0 && w->gold <= INT32_MAX - sell_price);
                CHECK(!inq_world_trade_sell(w, inv_idx));
                CHECK(w->inventory_count == inventory_count);
                CHECK(eq_ci(w->inventory[inv_idx].item_id, untouched_fnv->name));
                CHECK(w->inventory[inv_idx].count == quantity);
                CHECK(inq_world_trade_stock_count(w) == 32u);
                for (size_t j = 0u; j < 32u; ++j) {
                    CHECK(inq_world_trade_stock_item(w, j, NULL) == committed[j]);
                    CHECK(inq_world_trade_stock_qty(w, j) == committed_qty[j]);
                }

                /* Start from fresh stock after the buyback capacity checks. */
                inq_world_destroy(w);
                CHECK(inq_world_init(w, gamedata, "hillbrandt", false, 0, 0, 800u, 600u));
                CHECK(i < w->npc_count && eq_ci(w->npcs[i].id, merchant_ids[m]));
                w->trade_npc_index = (int32_t)i;

                /* Depleting a generated row must not add another catalog item. */
                const size_t fresh_count = inq_world_trade_stock_count(w);
                const struct inq_item_def *fresh_items[INQ_WORLD_TRADE_MAX_STOCK];
                size_t fnv_row = fresh_count;
                uint32_t row_qty = 0u;
                CHECK(fresh_count <= INQ_WORLD_TRADE_MAX_STOCK);
                for (size_t j = 0u; j < fresh_count; ++j) {
                    fresh_items[j] = inq_world_trade_stock_item(w, j, NULL);
                    CHECK(fresh_items[j] != NULL);
                    if (fnv_row != fresh_count)
                        continue;
                    size_t k = 0u;
                    while (k < npc->shop_item_count &&
                           !eq_ci(npc->shop_items[k], fresh_items[j]->name))
                        ++k;
                    const uint32_t qty = inq_world_trade_stock_qty(w, j);
                    if (k == npc->shop_item_count && qty > 0u) {
                        fnv_row = j;
                        row_qty = qty;
                    }
                }
                CHECK(fnv_row < fresh_count);
                const struct inq_item_def *dropped_item = fresh_items[fnv_row];
                w->gold = 1000000;
                CHECK(row_qty == inq_world_trade_stock_qty(w, fnv_row));
                for (uint32_t q = 0u; q < row_qty; ++q) {
                    CHECK(inq_world_trade_stock_item(w, fnv_row, NULL) == dropped_item);
                    CHECK(inq_world_trade_buy(w, fnv_row));
                }
                CHECK(inq_world_trade_stock_count(w) == fresh_count - 1u);
                for (size_t k = 0u; k < fresh_count - 1u; ++k) {
                    entry = inq_world_trade_stock_item(w, k, NULL);
                    CHECK(entry != dropped_item);
                    size_t j = 0u;
                    while (j < fresh_count && fresh_items[j] != entry)
                        ++j;
                    CHECK(j < fresh_count);
                }

                inq_world_destroy(w);
                CHECK(inq_world_init(w, gamedata, "hillbrandt", false, 0, 0, 800u, 600u));
                CHECK(i < w->npc_count && eq_ci(w->npcs[i].id, merchant_ids[m]));
                w->trade_npc_index = (int32_t)i;
                const size_t initial_count = inq_world_trade_stock_count(w);
                const struct inq_item_def *initial_items[INQ_WORLD_TRADE_MAX_STOCK];
                size_t buy_rows[10];
                size_t buy_count = 0u;
                CHECK(initial_count <= INQ_WORLD_TRADE_MAX_STOCK);
                for (size_t j = 0u; j < initial_count; ++j) {
                    entry = inq_world_trade_stock_item(w, j, NULL);
                    CHECK(entry != NULL);
                    initial_items[j] = entry;
                    size_t k = 0u;
                    while (k < npc->shop_item_count && !eq_ci(npc->shop_items[k], entry->name))
                        ++k;
                    if (k == npc->shop_item_count &&
                        buy_count < sizeof buy_rows / sizeof buy_rows[0] &&
                        inq_world_trade_stock_qty(w, j) >= 2u)
                        buy_rows[buy_count++] = j;
                }
                CHECK(buy_count == sizeof buy_rows / sizeof buy_rows[0]);
                CHECK(buy_rows[buy_count - 1u] + 1u < initial_count);
                w->gold = INT32_MAX;
                for (size_t j = 0u; j < buy_count; ++j) {
                    const size_t idx = buy_rows[j];
                    CHECK(inq_world_trade_stock_item(w, idx, NULL) == initial_items[idx]);
                    const uint32_t qty = inq_world_trade_stock_qty(w, idx);
                    CHECK(qty >= 2u);
                    CHECK(inq_world_trade_buy(w, idx));
                    CHECK(inq_world_trade_stock_qty(w, idx) == qty - 1u);
                }
                CHECK(inq_world_trade_stock_count(w) == initial_count);
                for (size_t j = 0u; j < initial_count; ++j)
                    CHECK(inq_world_trade_stock_item(w, j, NULL) == initial_items[j]);

                /* Replay ten sales against fresh stock to displace the last FNV row. */
                inq_world_destroy(w);
                CHECK(inq_world_init(w, gamedata, "hillbrandt", false, 0, 0, 800u, 600u));
                CHECK(i < w->npc_count && eq_ci(w->npcs[i].id, merchant_ids[m]));
                w->trade_npc_index = (int32_t)i;
                struct inq_world_trade_row list_rows[INQ_WORLD_TRADE_MAX_STOCK];
                const size_t list_count = inq_world_trade_list_stock(
                    w, list_rows, INQ_WORLD_TRADE_MAX_STOCK);
                CHECK(list_count == inq_world_trade_stock_count(w));
                CHECK(list_count == 24u);
                size_t shop_count = 0u;
                size_t tail_row = list_count;
                for (size_t j = 0u; j < list_count; ++j) {
                    int32_t buy_price;
                    entry = inq_world_trade_stock_item(w, j, &buy_price);
                    CHECK(entry && list_rows[j].item == entry);
                    CHECK(list_rows[j].qty == inq_world_trade_stock_qty(w, j));
                    CHECK(list_rows[j].buy_price == buy_price);
                    dur = max_dur = entry->max_durability;
                    const bool worn = inq_world_trade_stock_condition(
                        w, j, &dur, &max_dur, &worn_qty);
                    CHECK(!worn && list_rows[j].worn == worn);
                    CHECK(list_rows[j].durability == dur);
                    CHECK(list_rows[j].max_durability == max_dur);
                    CHECK(list_rows[j].worn_qty == worn_qty);

                    size_t k = 0u;
                    while (k < npc->shop_item_count && !eq_ci(npc->shop_items[k], entry->name))
                        ++k;
                    if (k == npc->shop_item_count)
                        tail_row = j;
                    else
                        ++shop_count;
                }
                CHECK(tail_row < list_count);
                const struct inq_item_def *tail_item = list_rows[tail_row].item;
                const uint32_t tail_qty = list_rows[tail_row].qty;
                CHECK(tail_qty > 0u);

                const size_t sale_count = 10u;
                CHECK(shop_count + sale_count < INQ_WORLD_TRADE_MAX_STOCK);
                CHECK(list_count + sale_count > INQ_WORLD_TRADE_MAX_STOCK);
                for (size_t j = 0u; j < sale_count; ++j) {
                    CHECK(displacement_sales[j] < w->itm_db.count);
                    const struct inq_item_def *item = &w->itm_db.items[displacement_sales[j]];
                    CHECK(inq_world_add_inventory(w, item->name, NULL, 1u));
                    const size_t idx = combat_inventory_index(w, item->name);
                    CHECK(idx < w->inventory_count);
                    CHECK(inq_world_trade_sell_price(w, idx) > 0);
                    CHECK(inq_world_trade_sell(w, idx));
                }
                size_t visible_count = inq_world_trade_list_stock(
                    w, list_rows, INQ_WORLD_TRADE_MAX_STOCK);
                CHECK(visible_count == INQ_WORLD_TRADE_MAX_STOCK);
                for (size_t j = 0u; j < visible_count; ++j)
                    CHECK(list_rows[j].item != tail_item);

                CHECK(inq_world_add_inventory(w, tail_item->name, NULL, 1u));
                const size_t idx = combat_inventory_index(w, tail_item->name);
                CHECK(idx < w->inventory_count);
                CHECK(inq_world_trade_sell(w, idx));
                visible_count = inq_world_trade_list_stock(w, list_rows, INQ_WORLD_TRADE_MAX_STOCK);
                CHECK(visible_count == INQ_WORLD_TRADE_MAX_STOCK);
                tail_row = 0u;
                while (tail_row < visible_count && list_rows[tail_row].item != tail_item)
                    ++tail_row;
                CHECK(tail_row < visible_count);
                CHECK(list_rows[tail_row].qty == tail_qty + 1u);

                /* Fill the remaining slots with buybacks while retaining the recorded FNV row. */
                const size_t max_extras = INQ_WORLD_TRADE_MAX_STOCK - shop_count - 1u;
                CHECK(max_extras > sale_count && max_extras <= sold_count);
                CHECK(list_count + max_extras > INQ_WORLD_TRADE_MAX_STOCK);
                for (size_t j = sale_count; j < max_extras; ++j) {
                    CHECK(displacement_sales[j] < w->itm_db.count);
                    const struct inq_item_def *item = &w->itm_db.items[displacement_sales[j]];
                    CHECK(inq_world_add_inventory(w, item->name, NULL, 1u));
                    const size_t extra_idx = combat_inventory_index(w, item->name);
                    CHECK(extra_idx < w->inventory_count);
                    CHECK(inq_world_trade_sell(w, extra_idx));
                    visible_count = inq_world_trade_list_stock(
                        w, list_rows, INQ_WORLD_TRADE_MAX_STOCK);
                    CHECK(visible_count == INQ_WORLD_TRADE_MAX_STOCK);
                    tail_row = 0u;
                    while (tail_row < visible_count && list_rows[tail_row].item != tail_item)
                        ++tail_row;
                    CHECK(tail_row < visible_count);
                    CHECK(list_rows[tail_row].qty == tail_qty + 1u);
                }

                inq_world_destroy(w);
                CHECK(inq_world_init(w, gamedata, "hillbrandt", false, 0, 0, 800u, 600u));
            }
        }
    }

    result = 0;
cleanup:
    if (paths) {
        result = cleanup_dialogue_archive(pool_w, paths, result);
        free(paths);
    } else {
        inq_world_destroy(pool_w);
        free(pool_w);
    }
    inq_world_save_free(&pool_baseline);
    inq_world_save_free(&save);
    inq_world_destroy(w);
    free(w);
    return result;
}

static int test_world_round7_mounted_scripts(void)
{
    const char *gamedata = getenv("INQ_GAMEDATA");
    if (!gamedata || !*gamedata)
        return 0;
    int result = 1;
    struct inq_world *w = calloc(1u, sizeof *w);
    CHECK(w != NULL);

    /* A real character from the destination level supplies a spawn type. */
    CHECK(inq_world_init(w, gamedata, "gatzburg_vychod", false, 0, 0, 800u, 600u));
    char spawn_id[sizeof w->npcs[0].id] = "";
    for (size_t i = 0u; i < w->npc_count; ++i) {
        if (w->npcs[i].chr_index >= 0 && w->npcs[i].hostile) {
            memcpy(spawn_id, w->npcs[i].id, sizeof spawn_id);
            break;
        }
    }
    CHECK(spawn_id[0]);
    CHECK(inq_world_change_level(w, "hillbrandt", false, 0, 0, 800u, 600u));
    CHECK(w->has_level_mps);

    struct inq_world_npc *patrol = NULL;
    int32_t x = 0, y = 0;
    for (size_t i = 0u; i < w->npc_count && !patrol; ++i) {
        struct inq_world_npc *npc = &w->npcs[i];
        if (!npc->id[0] || npc->dead || npc->hostile ||
            npc->map_index >= w->level_map.npc_count)
            continue;
        const struct inq_map_npc *src = &w->level_map.npcs[npc->map_index];
        if (src->waypoint_count < 2u)
            continue;
        size_t k;
        for (k = 0u; k < w->npc_count; ++k) {
            const struct inq_world_npc *other = &w->npcs[k];
            if (k != i && (eq_ci(other->id, npc->id) ||
                           (other->dialogue[0] && eq_ci(other->dialogue, npc->id))))
                break;
        }
        if (k < w->npc_count)
            continue;
        const int32_t offsets[][2] = { { 32, 0 }, { -32, 0 }, { 0, 32 }, { 0, -32 } };
        for (size_t j = 0u; j < sizeof offsets / sizeof offsets[0]; ++j) {
            x = src->waypoints[0].x + offsets[j][0];
            y = src->waypoints[0].y + offsets[j][1];
            if ((npc->x != x || npc->y != y) &&
                inq_world_segment_walkable(w, x, y, src->waypoints[0].x, src->waypoints[0].y)) {
                patrol = npc;
                break;
            }
        }
    }
    CHECK(patrol != NULL && inq_mps_point_walkable(&w->level_mps, x, y, NULL));
    patrol->moving = true;
    patrol->wp_index = 1u;
    patrol->wait_ticks = 60u;
    patrol->combat_state = INQ_NPC_PATROL;
    char script[160];
    int len = snprintf(script, sizeof script, "transfer - \"%s\" hillbrandt %ld %ld;",
                       patrol->id, (long)x, (long)y);
    CHECK(len > 0 && (size_t)len < sizeof script);
    CHECK(step_test_map_script(w, "RelocatedPatrolStaysPut", script));
    CHECK(w->objects[w->object_count - 1u].triggered);
    CHECK(patrol->x == x && patrol->y == y);
    CHECK(!patrol->moving && patrol->wp_index == 0u && patrol->wait_ticks == 0u &&
          patrol->combat_state == INQ_NPC_IDLE);
    for (unsigned int i = 0u; i < 30u; ++i)
        inq_world_step(w, 800u, 600u);
    CHECK(patrol->x == x && patrol->y == y);

    for (size_t i = 0u; i < w->npc_count; ++i)
        CHECK(strcmp(w->npcs[i].id, spawn_id) != 0);
    len = snprintf(script, sizeof script, "addbeing_afriend \"%s\" %ld %ld;",
                   spawn_id, (long)w->player_x, (long)w->player_y);
    CHECK(len > 0 && (size_t)len < sizeof script);
    const size_t spawn_index = w->npc_count;
    CHECK(step_test_map_script(w, "PersistentFriendTrigger", script));
    CHECK(w->objects[w->object_count - 1u].triggered && w->npc_count == spawn_index + 1u);
    const struct inq_world_npc spawned = w->npcs[spawn_index];
    CHECK(strcmp(spawned.id, spawn_id) == 0 && spawned.chr_index >= 0 &&
          !spawned.dead && spawned.hp > 0 && !spawned.hostile);
    CHECK(step_test_map_script(w, "LeaveHillbrandt", "transferplayer gatzburg_vychod 0 0;"));
    CHECK(strcmp(w->level_name, "gatzburg_vychod") == 0);
    CHECK(step_test_map_script(w, "ReturnToHillbrandt", "transferplayer hillbrandt 0 0;"));
    CHECK(strcmp(w->level_name, "hillbrandt") == 0);
    size_t restored = 0u;
    for (size_t i = 0u; i < w->npc_count; ++i) {
        const struct inq_world_npc *npc = &w->npcs[i];
        if (npc->map_index == SIZE_MAX && npc->x == spawned.x && npc->y == spawned.y) {
            CHECK(npc->chr_index >= 0 && !npc->dead && npc->hp > 0 && !npc->hostile);
            ++restored;
        }
    }
    CHECK(restored == 1u);
    result = 0;
cleanup:
    if (w) {
        inq_world_destroy(w);
        free(w);
    }
    return result;
}

static int test_world_script_engine_and_inquisition(void)
{
    static const char dlg[] =
        "<P cond=\"ScriptStage == 0\"><N><text id=\"000\"/>"
        "<P cond=\"$$TargetPop$$ == 70\"><text id=\"001\"/>"
        "<action>player_getnpc prisoner; open Dvere\\ N; addskillpts 9; "
        "RollbackFlag = 1; playmovie wrong.wmv; notavalidaction;</action></P>"
        "<P cond=\"$$moneypopTargetPop$$ == 100\"><text id=\"002\"/>"
        "<action>pers_money $$moneypopTargetPop$$; "
        "player_getnpc prisoner; muc_init 1 skripec_muz; muc_torture; "
        "muc_inittimer 5 testlvl pyre1; addskillpts 3; addattribpts 2; "
        "ScriptStage = 1; eod</action></P></N></P>"
        "<P cond=\"ScriptStage == 1\"><N><text id=\"003\"/>"
        "<P cond=\"playerhasnpc prisoner\"><text id=\"004\"/>"
        "<action>muc_execute; player_putnpcto prisoner testlvl 120 130; "
        "pers_threat; pers_fair; pers_flatter; join; ScriptStage = 2; eod</action></P></N></P>"
        "<P cond=\"ScriptStage == 2\"><N><text id=\"003\"/>"
        "<P cond=\"joinedbeing witness\"><text id=\"005\"/>"
        "<action>unjoin witness; ScriptStage = 3; trade</action></P></N></P>"
        "<P cond=\"ScriptStage == 3\"><N><text id=\"003\"/>"
        "<P><text id=\"006\"/><action>ScriptStage = 4; playmovie intro.wmv; eod</action></P>"
        "</N></P>"
        "<P cond=\"ScriptStage == 4\"><N><text id=\"003\"/>"
        "<P cond=\"$$getmoney150$$ == 150\"><text id=\"007\"/>"
        "<action>ScriptStage = 5; quitgame; eod</action></P></N></P>"
        "<P cond=\"ScriptStage == 5\"><N><text id=\"003\"/>"
        "<P><text id=\"008\"/><action>givemoney $$givemoney250$$; heal 10; "
        "random RollVal 1 3; ScriptStage = 6; eod</action></P></N></P>"
        "<P cond=\"ScriptStage == 6\"><N><text id=\"009\"/>"
        "<P><text id=\"006\"/><action>ScriptStage = 7; playmovie ending.wmv; "
        "quitgame; eod; ShouldNotRun = 1</action></P></N></P>"
        "<P cond=\"ScriptStage == 7\"><N><text id=\"003\"/>"
        "<P><text id=\"010\"/><action>attack; PostAttackFlag = 1; "
        "eod; PostAttackFlag = 99</action></P></N></P>";
    static const char dlt[] =
        "<strings><string id=\"000\">$$TargetPop$$ / $$moneypopTargetPop$$ / $$getmoney150$$</string>"
        "<string id=\"001\">Rollback</string><string id=\"002\">Persuade</string>"
        "<string id=\"003\">Cost: $$moneypopTargetPop$$</string><string id=\"004\">Sentence</string>"
        "<string id=\"005\">Trade</string><string id=\"006\">Movie</string>"
        "<string id=\"007\">Quit</string><string id=\"008\">Heal</string>"
        "<string id=\"009\">Roll: $$var:RollVal$$</string>"
        "<string id=\"010\">Attack</string></strings>";
    static const char travel_dlg[] =
        "<P><N><text id=\"003\"/><P><text id=\"004\"/>"
        "<action>_vislevel_dcs = 1; eod</action></P></N></P>";
    static const char timer_dlg[] =
        "<P><N><text id=\"003\"/><P><text id=\"006\"/>"
        "<action>transferplayertimervideo movie02.wmv 1 testlvl 210 220; eod</action></P></N></P>";
    static const char quit_only_dlg[] =
        "<P><N><text id=\"003\"/><P><text id=\"007\"/>"
        "<action>quitgame; eod</action></P></N></P>";
    static const char moveout_dlg[] =
        "<P><N><text id=\"003\"/><P><text id=\"004\"/>"
        "<action>transfer - Riemann hillbrandt 3500 3500; "
        "transfer - VictorHammerhand hillbrandt 3600 3600; "
        "transfer - Riemann alvaron_sz 3000 3000; "
        "player_getnpc VictorHammerhand; eod</action></P></N></P>";
    static const char alias_dlg[] =
        "<P><N><text id=\"003\"/><P><text id=\"004\"/>"
        "<action>player_getnpc alias_guard; transfer - alias_scout hillbrandt 100 100; "
        "eod</action></P>"
        "<P><text id=\"005\"/><action>join; if (1) (givemoney 5;); eod</action></P></N></P>";
    static const char tkill_dlg[] =
        "<P><N><text id=\"003\"/><P><text id=\"004\"/>"
        "<action>transferkill - Truthorn gatzburg_vychod 3500 3500; eod</action></P></N></P>";
    static const char tkill_temp_dlg[] =
        "<P><N><text id=\"003\"/><P><text id=\"004\"/>"
        "<action>transferkill - Montesque temp 0 0; eod</action></P></N></P>";
    static const char release_dlg[] =
        "<P><N><text id=\"003\"/><P><text id=\"004\"/>"
        "<action>player_putnpcto alias_guard testlvl 150 150; eod</action></P></N></P>";
    static const char delay_dlg[] =
        "<P><N><text id=\"003\"/><P><text id=\"004\"/>"
        "<action>transferplayertimervideo movie02.wmv 1 hillbrandt 4600 3900; eod</action></P></N></P>";
    static const char rearrest_dlg[] =
        "<P><N><text id=\"003\"/><P><text id=\"004\"/>"
        "<action>player_getnpc alias_guard; eod</action></P></N></P>";
    static const char putnpc1_dlg[] =
        "<P><N><text id=\"003\"/><P><text id=\"004\"/>"
        "<action>player_putnpc alias_guard; eod</action></P></N></P>";
    static const char unjoin_alias_dlg[] =
        "<P><N><text id=\"003\"/><P cond=\"joinedbeing alias_guard\"><text id=\"005\"/>"
        "<action>unjoin alias_guard; eod</action></P></N></P>";
    const struct dialogue_archive_file files[] = {
        { "witness_pal.dlg", dlg, sizeof dlg - 1u, DIALOGUE_DLG },
        { "witness_pal.dlt", dlt, sizeof dlt - 1u, DIALOGUE_DLG },
        { "travel_pal.dlg", travel_dlg, sizeof travel_dlg - 1u, DIALOGUE_DLG },
        { "travel_pal.dlt", dlt, sizeof dlt - 1u, DIALOGUE_DLG },
        { "timer_pal.dlg", timer_dlg, sizeof timer_dlg - 1u, DIALOGUE_DLG },
        { "timer_pal.dlt", dlt, sizeof dlt - 1u, DIALOGUE_DLG },
        { "quit_only_pal.dlg", quit_only_dlg, sizeof quit_only_dlg - 1u, DIALOGUE_DLG },
        { "quit_only_pal.dlt", dlt, sizeof dlt - 1u, DIALOGUE_DLG },
        { "moveout_pal.dlg", moveout_dlg, sizeof moveout_dlg - 1u, DIALOGUE_DLG },
        { "moveout_pal.dlt", dlt, sizeof dlt - 1u, DIALOGUE_DLG },
        { "alias_guard_pal.dlg", alias_dlg, sizeof alias_dlg - 1u, DIALOGUE_DLG },
        { "alias_guard_pal.dlt", dlt, sizeof dlt - 1u, DIALOGUE_DLG },
        { "tkill_pal.dlg", tkill_dlg, sizeof tkill_dlg - 1u, DIALOGUE_DLG },
        { "tkill_pal.dlt", dlt, sizeof dlt - 1u, DIALOGUE_DLG },
        { "tkill_temp_pal.dlg", tkill_temp_dlg, sizeof tkill_temp_dlg - 1u, DIALOGUE_DLG },
        { "tkill_temp_pal.dlt", dlt, sizeof dlt - 1u, DIALOGUE_DLG },
        { "release_pal.dlg", release_dlg, sizeof release_dlg - 1u, DIALOGUE_DLG },
        { "release_pal.dlt", dlt, sizeof dlt - 1u, DIALOGUE_DLG },
        { "delay_pal.dlg", delay_dlg, sizeof delay_dlg - 1u, DIALOGUE_DLG },
        { "delay_pal.dlt", dlt, sizeof dlt - 1u, DIALOGUE_DLG },
        { "rearrest_pal.dlg", rearrest_dlg, sizeof rearrest_dlg - 1u, DIALOGUE_DLG },
        { "rearrest_pal.dlt", dlt, sizeof dlt - 1u, DIALOGUE_DLG },
        { "putnpc1_pal.dlg", putnpc1_dlg, sizeof putnpc1_dlg - 1u, DIALOGUE_DLG },
        { "putnpc1_pal.dlt", dlt, sizeof dlt - 1u, DIALOGUE_DLG },
        { "unjoin_alias_pal.dlg", unjoin_alias_dlg, sizeof unjoin_alias_dlg - 1u, DIALOGUE_DLG },
        { "unjoin_alias_pal.dlt", dlt, sizeof dlt - 1u, DIALOGUE_DLG },
    };
    int result = 1;
    struct inq_world *w = calloc(1u, sizeof *w);
    struct inq_world *travel = NULL;
    struct dialogue_archive_paths paths = {0};
    struct inq_world_save save = {0};
    struct inq_world_save act_save = {0};
    struct inq_world_save timer_save = {0};
    struct inq_world_save timer_quit_save = {0};

    CHECK(w != NULL);
    CHECK(mount_dialogue_archive(w, &paths, files, sizeof files / sizeof files[0]));
    strcpy(w->level_name, "testlvl");
    w->gold = 500;
    w->level = 1;
    w->npc_count = 2u;
    w->npcs[0] = (struct inq_world_npc){
        .id = "witness", .dialogue = "witness", .level = 10, .hp = 50, .max_hp = 50,
    };
    w->npcs[1] = (struct inq_world_npc){ .id = "prisoner", .map_index = 1u };

    CHECK(inq_world_start_dialogue(w, 0u, 800u, 600u));
    CHECK(w->dlg.history_count == 1u && w->dlg.choice_count == 2u);
    CHECK(strcmp(w->dlg.history[0].text, "70 / 100 / 150") == 0);
    const uint64_t dlg_before = inq_world_dialogue_hash(w);
    const uint64_t objects_before = inq_world_object_state_hash(w);
    const int32_t skill_before = inq_world_skill_points(w);
    const int trade_before = w->trade_npc_index;
    const int active_before = w->active_npc_index;
    const size_t flags_before = w->script_flag_count;
    const size_t deltas_before = w->level_delta_count;
    const uint32_t log_seq_before = w->log_seq;
    CHECK(!inq_world_dialogue_choose(w, 0u, 800u, 600u));
    CHECK(w->npc_count == 2u && strcmp(w->npcs[1].id, "prisoner") == 0);
    CHECK(inq_world_object_state_hash(w) == objects_before);
    CHECK(inq_world_skill_points(w) == skill_before);
    CHECK(w->trade_npc_index == trade_before && w->active_npc_index == active_before);
    CHECK(w->pending_movie[0] == '\0' && !inq_world_npc_in_custody(w, "prisoner"));
    CHECK(inq_world_dialogue_hash(w) == dlg_before);
    CHECK(w->script_flag_count == flags_before && w->level_delta_count == deltas_before);
    CHECK(w->log_seq == log_seq_before + 1u);

    const int stats_before = w->stat_points;
    CHECK(inq_world_dialogue_choose(w, 1u, 800u, 600u));
    CHECK(w->gold == 400 && inq_world_npc_in_custody(w, "prisoner"));
    CHECK(w->npc_count == 1u);
    CHECK(inq_world_skill_points(w) == skill_before + 3 && w->stat_points == stats_before + 2);
    CHECK(inq_world_save_capture(w, &save));

    CHECK(inq_world_start_dialogue(w, 0u, 800u, 600u));
    CHECK(w->dlg.history_count == 1u && strcmp(w->dlg.history[0].text, "Cost: 10") == 0);
    CHECK(w->dlg.choice_count == 1u && strcmp(w->dlg.choices[0].text, "Sentence") == 0);
    CHECK(inq_world_dialogue_choose(w, 0u, 800u, 600u));
    CHECK(!inq_world_npc_in_custody(w, "prisoner"));
    CHECK(inq_world_companion_joined(w, "witness"));
    CHECK(inq_world_start_dialogue(w, 0u, 800u, 600u));
    CHECK(w->dlg.choice_count == 1u && strcmp(w->dlg.choices[0].text, "Trade") == 0);
    CHECK(inq_world_dialogue_choose(w, 0u, 800u, 600u));
    CHECK(!inq_world_companion_joined(w, "witness"));
    CHECK(!w->dlg.active && w->pending_ui_action == INQ_WORLD_UI_TRADE && w->trade_npc_index == 0);
    CHECK(inq_world_take_ui_action(w) == INQ_WORLD_UI_TRADE);
    CHECK(w->npc_count >= 1u && !w->has_itm_db && w->itm_db.items == NULL);
    w->itm_db.items = calloc(1u, sizeof *w->itm_db.items);
    CHECK(w->itm_db.items != NULL);
    w->itm_db.count = 1u;
    w->has_itm_db = true;
    strcpy(w->itm_db.items[0].name, "TestSword");
    w->itm_db.items[0].price = 100;
    w->itm_db.items[0].type = 1u;
    w->gold = 500;
    w->cha = 15;
    const size_t inv_before = w->inventory_count;
    CHECK(inq_world_trade_stock_count(w) == 1u);
    int32_t buy_price = 0;
    const struct inq_item_def *entry = inq_world_trade_stock_item(w, 0u, &buy_price);
    CHECK(entry != NULL && strcmp(entry->name, "TestSword") == 0 && buy_price == 100);
    CHECK(inq_world_trade_buy(w, 0u));
    CHECK(w->gold == 400 && w->inventory_count == inv_before + 1u);
    CHECK(inq_world_trade_sell_price(w, inv_before) == 55);
    CHECK(inq_world_trade_sell(w, inv_before));
    CHECK(w->gold == 455 && w->inventory_count == inv_before);
    inq_world_trade_close(w);
    CHECK(w->trade_npc_index == -1);

    CHECK(inq_world_start_dialogue(w, 0u, 800u, 600u));
    CHECK(inq_world_dialogue_choose(w, 0u, 800u, 600u));
    CHECK(inq_world_take_ui_action(w) == INQ_WORLD_UI_PLAY_MOVIE);
    char movie[64];
    uint32_t movie_timer = 0u;
    CHECK(inq_world_take_pending_movie(w, movie, sizeof movie, &movie_timer));
    CHECK(strcmp(movie, "intro.wmv") == 0);
    CHECK(inq_world_start_dialogue(w, 0u, 800u, 600u));
    CHECK(inq_world_dialogue_choose(w, 0u, 800u, 600u));
    CHECK(inq_world_take_ui_action(w) == INQ_WORLD_UI_QUIT_GAME);

    w->hp = 10;
    w->max_hp = 50;
    w->stamina = 45;
    w->max_stamina = 50;
    w->mana = 15;
    w->max_mana = 50;
    const int32_t gold_before_heal = w->gold;
    CHECK(!w->npcs[0].hostile);
    CHECK(inq_world_start_dialogue(w, 0u, 800u, 600u));
    CHECK(inq_world_dialogue_choose(w, 0u, 800u, 600u));
    CHECK(w->gold == gold_before_heal + 250);
    CHECK(w->hp == 20 && w->stamina == 50 && w->mana == 25);

    CHECK(!w->npcs[0].hostile);
    CHECK(inq_world_start_dialogue(w, 0u, 800u, 600u));
    CHECK(w->dlg.history_count == 1u);
    const char *roll_text = w->dlg.history[0].text;
    CHECK(strncmp(roll_text, "Roll: ", sizeof "Roll: " - 1u) == 0);
    const char *roll_digit = roll_text + sizeof "Roll: " - 1u;
    const int v = roll_digit[0] - '0';
    CHECK(1 <= v && v <= 3 && roll_digit[1] == '\0');
    bool roll_matches = false;
    for (size_t i = 0u; i < w->script_flag_count; ++i) {
        const struct inq_world_script_var *flag = &w->script_flags[i];
        if (strcmp(flag->name, "RollVal") == 0 && flag->value == v)
            roll_matches = true;
    }
    CHECK(roll_matches);
    CHECK(inq_world_dialogue_choose(w, 0u, 800u, 600u));
    CHECK(inq_world_take_ui_action(w) == INQ_WORLD_UI_QUIT_GAME);
    CHECK(inq_world_take_pending_movie(w, w->active_movie, sizeof w->active_movie, &movie_timer));
    CHECK(strcmp(w->active_movie, "ending.wmv") == 0 && w->pending_movie[0] == '\0');
    for (size_t i = 0u; i < w->script_flag_count; ++i)
        CHECK(strcmp(w->script_flags[i].name, "ShouldNotRun") != 0);

    CHECK(!w->npcs[0].hostile);
    CHECK(inq_world_start_dialogue(w, 0u, 800u, 600u));
    CHECK(inq_world_dialogue_choose(w, 0u, 800u, 600u));
    CHECK(w->npcs[0].hostile);
    bool post_attack_set = false;
    for (size_t i = 0u; i < w->script_flag_count; ++i) {
        const struct inq_world_script_var *flag = &w->script_flags[i];
        if (strcmp(flag->name, "PostAttackFlag") == 0) {
            CHECK(flag->value == 1);
            post_attack_set = true;
        }
    }
    CHECK(post_attack_set);

    CHECK(inq_world_save_restore(w, &save, 800u, 600u));
    CHECK(inq_world_npc_in_custody(w, "prisoner"));
    CHECK(inq_world_skill_points(w) == skill_before + 3);

    {
        w->has_target = false;
        w->move_dir_x = 0;
        w->move_dir_y = 0;
        w->player_x = 300;
        w->player_y = 100;
        w->world_max_x = 800;
        w->world_max_y = 600;
        const struct inq_world_npc npc = w->npcs[0];
        w->npcs[0] = (struct inq_world_npc){ .id = "timer", .dialogue = "timer" };
        const bool scheduled = inq_world_start_dialogue(w, 0u, 800u, 600u) &&
                               inq_world_dialogue_choose(w, 0u, 800u, 600u);
        w->npcs[0] = npc;
        CHECK(scheduled);
        CHECK(w->player_x == 300 && w->player_y == 100);
        CHECK(w->pending_movie_delay_ticks == 30u);
        CHECK(inq_world_take_ui_action(w) != INQ_WORLD_UI_PLAY_MOVIE);
        CHECK(!inq_world_take_pending_movie(w, movie, sizeof movie, &movie_timer));
        for (unsigned i = 0u; i < 15u; ++i)
            inq_world_step(w, 800u, 600u);
        CHECK(w->pending_movie_delay_ticks == 15u && w->player_x == 300);
        CHECK(inq_world_save_capture(w, &timer_save));
        for (unsigned i = 0u; i < 14u; ++i)
            inq_world_step(w, 800u, 600u);
        CHECK(w->pending_movie_delay_ticks == 1u && w->player_x == 300);
        inq_world_step(w, 800u, 600u);
        CHECK(w->player_x == 210 && w->player_y == 220);
        CHECK(w->pending_movie_delay_ticks == 0u);
        CHECK(inq_world_take_ui_action(w) == INQ_WORLD_UI_PLAY_MOVIE);
        CHECK(inq_world_take_pending_movie(w, movie, sizeof movie, &movie_timer));
        CHECK(strcmp(movie, "movie02.wmv") == 0);

        w->player_x = 300;
        w->player_y = 100;
        CHECK(inq_world_save_restore(w, &timer_save, 800u, 600u));
        inq_world_save_free(&timer_save);
        CHECK(w->pending_movie_delay_ticks == 15u && w->pending_movie_has_transfer);
        CHECK(strcmp(w->pending_movie, "movie02.wmv") == 0);
        for (size_t i = 0u; i < w->script_flag_count; ++i) {
            const struct inq_world_script_var *flag = &w->script_flags[i];
            CHECK(strcmp(flag->scope, "$mv") != 0 && strcmp(flag->name, "$mv") != 0 &&
                  strcmp(flag->name, "$mv_file") != 0 && strcmp(flag->name, "$mv_lvl") != 0);
        }
        for (unsigned i = 0u; i < 15u; ++i)
            inq_world_step(w, 800u, 600u);
        CHECK(w->player_x == 210 && w->player_y == 220);
        CHECK(inq_world_take_ui_action(w) == INQ_WORLD_UI_PLAY_MOVIE);
        CHECK(inq_world_take_pending_movie(w, movie, sizeof movie, &movie_timer));
        CHECK(strcmp(movie, "movie02.wmv") == 0);

        w->player_x = 300;
        w->player_y = 100;
        w->npcs[0] = (struct inq_world_npc){ .id = "timer", .dialogue = "timer" };
        const bool rescheduled = inq_world_start_dialogue(w, 0u, 800u, 600u) &&
                                 inq_world_dialogue_choose(w, 0u, 800u, 600u);
        w->npcs[0] = npc;
        CHECK(rescheduled);
        CHECK(w->pending_movie_delay_ticks == 30u && !w->pending_movie_quit_after);

        w->npcs[0] = (struct inq_world_npc){ .id = "quit_only", .dialogue = "quit_only" };
        const bool quit_queued = inq_world_start_dialogue(w, 0u, 800u, 600u) &&
                                 inq_world_dialogue_choose(w, 0u, 800u, 600u);
        w->npcs[0] = npc;
        CHECK(quit_queued);
        CHECK(inq_world_take_ui_action(w) == INQ_WORLD_UI_NONE && w->pending_movie_quit_after);
        CHECK(inq_world_save_capture(w, &timer_quit_save));
        for (unsigned i = 0u; i < 15u; ++i)
            inq_world_step(w, 800u, 600u);
        CHECK(w->pending_movie_delay_ticks == 15u && w->pending_movie_quit_after &&
              inq_world_take_ui_action(w) == INQ_WORLD_UI_NONE && w->player_x == 300);
        for (unsigned i = 0u; i < 15u; ++i)
            inq_world_step(w, 800u, 600u);
        CHECK(w->player_x == 210 && w->player_y == 220 && w->pending_movie_delay_ticks == 0u &&
              inq_world_take_ui_action(w) == INQ_WORLD_UI_QUIT_GAME &&
              inq_world_take_pending_movie(w, movie, sizeof movie, &movie_timer) &&
              strcmp(movie, "movie02.wmv") == 0);

        w->player_x = 300;
        w->player_y = 100;
        CHECK(inq_world_save_restore(w, &timer_quit_save, 800u, 600u));
        inq_world_save_free(&timer_quit_save);
        timer_quit_save = (struct inq_world_save){0};
        CHECK(w->pending_movie_delay_ticks == 30u && w->pending_movie_quit_after);
        for (unsigned i = 0u; i < 30u; ++i)
            inq_world_step(w, 800u, 600u);
        CHECK(w->player_x == 210 && inq_world_take_ui_action(w) == INQ_WORLD_UI_QUIT_GAME &&
              inq_world_take_pending_movie(w, movie, sizeof movie, &movie_timer) &&
              strcmp(movie, "movie02.wmv") == 0);
        w->has_target = false;
    }

    {
        static const struct {
            const char *name;
            const char *text;
        } scripts[] = {
            { "OpenTrigger", "if (!isopen Dvere\\ N & !istrapped Dvere\\ N & istrapped Truhla\\ 0) then "
                             "(open Dvere\\ N; addbeing_afriend companion1 140 140; "
                             "addbeing cultist 180 180; kill - cultist; "
                             "transfer - companion1 hillbrandt 10 20;)" },
            { "CloseTrigger", "addbeing ghost 160 160; transferkill - ghost temp 0 0; "
                              "if (isopen Dvere\\ N) then (close Dvere\\ N;)" },
            { "AttackTrigger", "open \"Dvere N\"; grpattack witness;" },
            { "FailTrigger", "givemoney 100; addexp 50; open Dvere\\ N; getmoney 999999;" },
            { "BadXferTrigger", "givemoney 75; transferplayer nonexistent_level_xyz 100 100;" },
            { "SpawnCapTrigger", "givemoney 50; addbeing extra_mob 120 120;" },
            { "NoThenTrigger", "if (isopen Dvere\\ N) (givemoney 25;)" },
            { "MoveAgainTrigger", "transfer - companion1 alvaron_sz 30 40;" },
            { "ShadowBuiltinTrigger", "pmoney = 42; if (pmoney == 42) (givemoney 13;)" },
        };
        free(w->objects);
        w->objects = calloc(11u, sizeof *w->objects);
        CHECK(w->objects != NULL);
        w->object_count = w->object_cap = 11u;
        w->objects[0] = (struct inq_world_object){
            .kind = INQ_OBJ_DOOR, .name = "Dvere N", .opened = false,
        };
        w->objects[1] = (struct inq_world_object){
            .kind = INQ_OBJ_CONTAINER, .name = "Truhla 0", .locked = true, .trapped = true, .map_index = 1u,
        };
        w->objects[2] = (struct inq_world_object){
            .kind = INQ_OBJ_SCRIPT, .x = 300, .y = 100,
            .interact_x = 300, .interact_y = 100, .name = "OpenTrigger", .map_index = 2u,
        };
        w->objects[3] = (struct inq_world_object){
            .kind = INQ_OBJ_SCRIPT, .x = 340, .y = 100,
            .interact_x = 340, .interact_y = 100, .name = "CloseTrigger", .map_index = 3u,
        };
        w->objects[4] = (struct inq_world_object){
            .kind = INQ_OBJ_SCRIPT, .x = 380, .y = 100,
            .interact_x = 380, .interact_y = 100, .name = "AttackTrigger", .map_index = 4u,
        };
        w->objects[5] = (struct inq_world_object){
            .kind = INQ_OBJ_SCRIPT, .x = 260, .y = 100,
            .interact_x = 260, .interact_y = 100, .name = "FailTrigger", .map_index = 5u,
        };
        w->objects[6] = (struct inq_world_object){
            .kind = INQ_OBJ_SCRIPT, .x = 220, .y = 100,
            .interact_x = 220, .interact_y = 100, .name = "BadXferTrigger", .map_index = 6u,
        };
        w->objects[7] = (struct inq_world_object){
            .kind = INQ_OBJ_SCRIPT, .x = 420, .y = 100,
            .interact_x = 420, .interact_y = 100, .name = "SpawnCapTrigger", .map_index = 7u,
        };
        w->objects[8] = (struct inq_world_object){
            .kind = INQ_OBJ_SCRIPT, .x = 460, .y = 100,
            .interact_x = 460, .interact_y = 100, .name = "NoThenTrigger", .map_index = 8u,
        };
        w->objects[9] = (struct inq_world_object){
            .kind = INQ_OBJ_SCRIPT, .x = 455, .y = 100,
            .interact_x = 455, .interact_y = 100, .name = "MoveAgainTrigger", .map_index = 9u,
        };
        w->objects[10] = (struct inq_world_object){
            .kind = INQ_OBJ_SCRIPT, .x = 450, .y = 100,
            .interact_x = 450, .interact_y = 100, .name = "ShadowBuiltinTrigger", .map_index = 10u,
        };
        w->has_level_map = true;
        w->level_map.scripts = calloc(sizeof scripts / sizeof scripts[0],
                                      sizeof *w->level_map.scripts);
        CHECK(w->level_map.scripts != NULL);
        w->level_map.script_count = sizeof scripts / sizeof scripts[0];
        for (size_t i = 0u; i < w->level_map.script_count; ++i) {
            struct inq_map_script *script = &w->level_map.scripts[i];
            strcpy(script->name, scripts[i].name);
            script->utf8_len = strlen(scripts[i].text);
            script->utf8 = malloc(script->utf8_len + 1u);
            CHECK(script->utf8 != NULL);
            memcpy(script->utf8, scripts[i].text, script->utf8_len + 1u);
        }

        w->player_x = 300;
        w->player_y = 100;
        w->world_max_x = 800;
        w->world_max_y = 600;
        const int32_t gold_before_fail = w->gold;
        const int64_t exp_before_fail = w->exp;
        CHECK(click_world_and_step(w, 260, 100));
        CHECK(!w->objects[5].triggered && !w->objects[0].opened);
        CHECK(w->gold == gold_before_fail && w->exp == exp_before_fail);

        w->player_x = 260;
        w->player_y = 100;
        CHECK(click_world_and_step(w, 220, 100));
        CHECK(strcmp(w->level_name, "testlvl") == 0);
        CHECK(!w->objects[6].triggered && w->gold == gold_before_fail);
        w->player_x = 300;
        w->player_y = 100;

        CHECK(click_world_and_step(w, 300, 100));
        CHECK(w->objects[2].triggered && w->objects[0].opened);
        bool cultist_dead = false;
        for (size_t i = 0u; i < w->npc_count; ++i) {
            CHECK(strcmp(w->npcs[i].id, "companion1") != 0);
            if (strcmp(w->npcs[i].id, "cultist") == 0)
                cultist_dead = w->npcs[i].dead;
        }
        CHECK(cultist_dead);

        const size_t deltas_before_close = w->level_delta_count;
        CHECK(click_world_and_step(w, 340, 100));
        CHECK(w->objects[3].triggered && !w->objects[0].opened);
        for (size_t i = deltas_before_close; i < w->level_delta_count; ++i)
            CHECK(w->level_deltas[i].kind != 4u);
        for (size_t i = 0u; i < w->npc_count; ++i)
            CHECK(strcmp(w->npcs[i].id, "ghost") != 0);
        bool companion_transferred = false;
        bool ghost_hidden = false;
        for (size_t i = 0u; i < w->script_flag_count; ++i) {
            const struct inq_world_script_var *flag = &w->script_flags[i];
            if (strcmp(flag->scope, "$nx:hillbrandt") == 0 &&
                strcmp(flag->name, "companion1") == 0 && flag->value == 11)
                companion_transferred = true;
            if (strcmp(flag->scope, "$nh:testlvl") == 0 &&
                strcmp(flag->name, "ghost") == 0 && flag->value == 1)
                ghost_hidden = true;
        }
        CHECK(companion_transferred && ghost_hidden);

        w->npcs[0].hostile = false;
        CHECK(click_world_and_step(w, 380, 100));
        CHECK(w->objects[4].triggered && w->objects[0].opened);
        CHECK(w->npcs[0].hostile);
        w->player_x = 380;
        w->player_y = 100;
        const size_t saved_npc_count = w->npc_count;
        const int32_t saved_gold = w->gold;
        if (saved_npc_count < INQ_WORLD_MAX_NPCS) {
            memset(&w->npcs[saved_npc_count], 0,
                   (INQ_WORLD_MAX_NPCS - saved_npc_count) * sizeof w->npcs[0]);
        }
        w->npc_count = INQ_WORLD_MAX_NPCS;
        CHECK(click_world_and_step(w, 420, 100));
        CHECK(!w->objects[7].triggered && w->gold == saved_gold);
        w->npc_count = saved_npc_count;
        const int32_t gold_before_nothen = w->gold;
        CHECK(click_world_and_step(w, 460, 100));
        CHECK(w->objects[8].triggered && w->gold == gold_before_nothen + 25);

        w->player_x = 380;
        w->player_y = 100;
        CHECK(click_world_and_step(w, 455, 100));
        CHECK(w->objects[9].triggered);
        struct {
            const char *scope;
            int32_t value;
            bool found;
        } companion_flags[] = {
            { "$nx:hillbrandt", 0, false },
            { "$ny:hillbrandt", 0, false },
            { "$nh:hillbrandt", 1, false },
            { "$nx:alvaron_sz", 31, false },
            { "$ny:alvaron_sz", 41, false },
            { "$nh:alvaron_sz", 0, false },
        };
        for (size_t i = 0u; i < w->script_flag_count; ++i) {
            const struct inq_world_script_var *flag = &w->script_flags[i];
            if (strcmp(flag->name, "companion1") != 0)
                continue;
            for (size_t j = 0u; j < sizeof companion_flags / sizeof companion_flags[0]; ++j) {
                if (strcmp(flag->scope, companion_flags[j].scope) == 0) {
                    CHECK(flag->value == companion_flags[j].value);
                    companion_flags[j].found = true;
                }
            }
        }
        for (size_t i = 0u; i < sizeof companion_flags / sizeof companion_flags[0]; ++i)
            CHECK(companion_flags[i].found);

        w->gold = 500;
        CHECK(click_world_and_step(w, 450, 100));
        CHECK(w->objects[10].triggered && w->gold == 513);
    }

    {
        const size_t guard = w->npc_count;
        w->npcs[w->npc_count++] = (struct inq_world_npc){
            .id = "guard_type", .dialogue = "alias_guard", .hp = 40, .max_hp = 40,
        };
        w->npcs[w->npc_count++] = (struct inq_world_npc){
            .id = "scout_type", .dialogue = "alias_scout", .hp = 40, .max_hp = 40,
        };
        CHECK(inq_world_start_dialogue(w, guard, 800u, 600u));
        CHECK(inq_world_dialogue_choose(w, 0u, 800u, 600u));
        CHECK(inq_world_npc_in_custody(w, "guard_type"));
        CHECK(inq_world_npc_in_custody(w, "alias_guard"));
        bool guard_in_custody = false;
        bool scout_removed = false;
        bool scout_transferred = false;
        for (size_t i = 0u; i < w->script_flag_count; ++i) {
            const struct inq_world_script_var *flag = &w->script_flags[i];
            if (strcmp(flag->scope, "$custody") == 0) {
                CHECK(strcmp(flag->name, "alias_guard") != 0);
                if (strcmp(flag->name, "guard_type") == 0)
                    guard_in_custody = true;
            }
            if (strcmp(flag->name, "scout_type") == 0) {
                if (strcmp(flag->scope, "$nh:testlvl") == 0 && flag->value == 1)
                    scout_removed = true;
                if (strcmp(flag->scope, "$nx:hillbrandt") == 0 && flag->value == 101)
                    scout_transferred = true;
            }
        }
        CHECK(guard_in_custody && scout_removed && scout_transferred);

        char saved_dialogue[sizeof w->npcs[0].dialogue];
        memcpy(saved_dialogue, w->npcs[0].dialogue, sizeof saved_dialogue);
        const bool saved_hostile = w->npcs[0].hostile;
        memcpy(w->npcs[0].dialogue, "release", sizeof "release");
        w->npcs[0].hostile = false;
        const bool released = inq_world_start_dialogue(w, 0u, 800u, 600u) &&
                              inq_world_dialogue_choose(w, 0u, 800u, 600u);
        memcpy(w->npcs[0].dialogue, saved_dialogue, sizeof saved_dialogue);
        w->npcs[0].hostile = saved_hostile;
        CHECK(released);
        CHECK(!inq_world_npc_in_custody(w, "guard_type"));
        CHECK(!inq_world_npc_in_custody(w, "alias_guard"));

        bool custody_cleared = false;
        bool hidden_cleared = false;
        for (size_t i = 0u; i < w->script_flag_count; ++i) {
            const struct inq_world_script_var *flag = &w->script_flags[i];
            if (strcmp(flag->name, "guard_type") == 0) {
                if (strcmp(flag->scope, "$custody") == 0)
                    custody_cleared = flag->value == 0;
                if (strcmp(flag->scope, "$nh:testlvl") == 0)
                    hidden_cleared = flag->value == 0;
            }
        }
        CHECK(custody_cleared && hidden_cleared);
        bool guard_restored = false;
        for (size_t i = 0u; i < w->npc_count; ++i) {
            if (strcmp(w->npcs[i].id, "guard_type") == 0) {
                CHECK(w->npcs[i].x == 150 && w->npcs[i].y == 150);
                guard_restored = true;
            }
        }
        CHECK(guard_restored);

        w->npcs[0].hostile = false;
        memcpy(w->npcs[0].dialogue, "rearrest", sizeof "rearrest");
        CHECK(inq_world_start_dialogue(w, 0u, 800u, 600u) &&
              inq_world_dialogue_choose(w, 0u, 800u, 600u));
        CHECK(inq_world_npc_in_custody(w, "guard_type") &&
              inq_world_npc_in_custody(w, "alias_guard"));
        for (size_t i = 0u; i < w->npc_count; ++i)
            CHECK(strcmp(w->npcs[i].id, "guard_type") != 0);

        w->player_x = 300;
        w->player_y = 220;
        memcpy(w->npcs[0].dialogue, "putnpc1", sizeof "putnpc1");
        const bool released_near_player = inq_world_start_dialogue(w, 0u, 800u, 600u) &&
                                          inq_world_dialogue_choose(w, 0u, 800u, 600u);
        memcpy(w->npcs[0].dialogue, saved_dialogue, sizeof saved_dialogue);
        w->npcs[0].hostile = saved_hostile;
        CHECK(released_near_player);
        CHECK(!inq_world_npc_in_custody(w, "guard_type") &&
              !inq_world_npc_in_custody(w, "alias_guard"));

        size_t restored_guard = 0u;
        while (restored_guard < w->npc_count &&
               strcmp(w->npcs[restored_guard].id, "guard_type") != 0)
            ++restored_guard;
        CHECK(restored_guard < w->npc_count);
        CHECK(w->npcs[restored_guard].x == 348 && w->npcs[restored_guard].y == 220);
        bool guard_x_updated = false;
        bool guard_y_updated = false;
        for (size_t i = 0u; i < w->script_flag_count; ++i) {
            const struct inq_world_script_var *flag = &w->script_flags[i];
            if (strcmp(flag->name, "guard_type") == 0) {
                if (strcmp(flag->scope, "$nx:testlvl") == 0)
                    guard_x_updated = flag->value == 349;
                if (strcmp(flag->scope, "$ny:testlvl") == 0)
                    guard_y_updated = flag->value == 221;
            }
        }
        CHECK(guard_x_updated && guard_y_updated);

        memcpy(w->npcs[restored_guard].dialogue, "alias_guard", sizeof "alias_guard");
        w->npcs[restored_guard].hostile = false;
        const int32_t gold_before_join = w->gold;
        CHECK(inq_world_start_dialogue(w, restored_guard, 800u, 600u));
        CHECK(w->dlg.choice_count == 2u);
        CHECK(inq_world_dialogue_choose(w, 1u, 800u, 600u));
        CHECK(w->gold == gold_before_join + 5);
        CHECK(inq_world_companion_joined(w, "guard_type") &&
              inq_world_companion_joined(w, "alias_guard"));

        memmove(&w->npcs[restored_guard], &w->npcs[restored_guard + 1u],
                (w->npc_count - restored_guard - 1u) * sizeof w->npcs[0]);
        --w->npc_count;
        CHECK(inq_world_companion_joined(w, "guard_type") &&
              inq_world_companion_joined(w, "alias_guard"));

        memcpy(w->npcs[0].dialogue, "unjoin_alias", sizeof "unjoin_alias");
        w->npcs[0].hostile = false;
        CHECK(inq_world_start_dialogue(w, 0u, 800u, 600u));
        CHECK(w->dlg.choice_count == 1u);
        const bool unjoined = inq_world_dialogue_choose(w, 0u, 800u, 600u);
        memcpy(w->npcs[0].dialogue, saved_dialogue, sizeof saved_dialogue);
        w->npcs[0].hostile = saved_hostile;
        CHECK(unjoined);
        CHECK(!inq_world_companion_joined(w, "guard_type") &&
              !inq_world_companion_joined(w, "alias_guard"));
    }

    {
        CHECK(w->vfs != NULL);
        CHECK(!inq_vfs_exists(w->vfs, "graphics/no_such_level_xyz_pri.gfx"));
        CHECK(!inq_vfs_exists(w->vfs, "graphics/no_such_level_xyz.gfx"));
        const bool had_level_gfx = w->has_level_gfx;
        w->has_level_gfx = true;
        const int32_t gold = w->gold;
        CHECK(step_test_map_script(w, "InactiveXferTrigger",
              "if (0) then (transferplayer no_such_level_xyz 0 0;) givemoney 17;"));
        CHECK(w->objects[w->object_count - 1u].triggered && w->gold == gold + 17);
        CHECK(strcmp(w->level_name, "testlvl") == 0);
        CHECK(step_test_map_script(w, "ActiveXferTrigger",
              "if (1) then (transferplayer no_such_level_xyz 0 0;) givemoney 17;"));
        CHECK(!w->objects[w->object_count - 1u].triggered && w->gold == gold + 17);
        CHECK(strcmp(w->level_name, "testlvl") == 0);
        w->has_level_gfx = had_level_gfx;
    }

    const char *gamedata = getenv("INQ_GAMEDATA");
    if (gamedata) {
        travel = calloc(1u, sizeof *travel);
        CHECK(travel != NULL);
        CHECK(inq_world_init(travel, gamedata, "hillbrandt", false, 0, 0, 800u, 600u));
        CHECK(inq_world_current_act(travel) == 1u);
        struct inq_world_travel_target targets[256];
        size_t count = inq_world_list_travel_targets(travel, targets, sizeof targets / sizeof targets[0]);
        CHECK(count > 0u && count <= sizeof targets / sizeof targets[0]);
        size_t dcs = 0u;
        while (dcs < count && strcmp(targets[dcs].level_name, "dcs") != 0)
            ++dcs;
        CHECK(dcs < count && !targets[dcs].unlocked);

        CHECK(travel->npc_count > 0u && travel->vfs != NULL);
        const struct inq_world_npc npc = travel->npcs[0];
        struct inq_vfs *const vfs = travel->vfs;
        travel->npcs[0] = (struct inq_world_npc){ .id = "travel", .dialogue = "travel" };
        travel->vfs = w->vfs;
        const bool unlocked = inq_world_start_dialogue(travel, 0u, 800u, 600u) &&
                              inq_world_dialogue_choose(travel, 0u, 800u, 600u);
        travel->vfs = vfs;
        travel->npcs[0] = npc;
        CHECK(unlocked);
        count = inq_world_list_travel_targets(travel, targets, sizeof targets / sizeof targets[0]);
        CHECK(dcs < count && strcmp(targets[dcs].level_name, "dcs") == 0 && targets[dcs].unlocked);

        CHECK(strcmp(npc.id, "Riemann") != 0 && strcmp(npc.id, "VictorHammerhand") != 0);
        travel->npcs[0] = (struct inq_world_npc){ .id = "moveout", .dialogue = "moveout" };
        travel->vfs = w->vfs;
        const bool moved_out = inq_world_start_dialogue(travel, 0u, 800u, 600u) &&
                               inq_world_dialogue_choose(travel, 0u, 800u, 600u);
        travel->vfs = vfs;
        travel->npcs[0] = npc;
        CHECK(moved_out);
        CHECK(inq_world_change_level(travel, "hillbrandt", false, 0, 0, 800u, 600u));
        for (size_t i = 0u; i < travel->npc_count; ++i) {
            CHECK(strcmp(travel->npcs[i].id, "Riemann") != 0);
            CHECK(strcmp(travel->npcs[i].id, "VictorHammerhand") != 0);
        }

        CHECK(travel->npc_count > 0u);
        const size_t speaker = strcmp(travel->npcs[0].id, "Truthorn") == 0 ? 1u : 0u;
        CHECK(speaker < travel->npc_count);
        const struct inq_world_npc tkill_npc = travel->npcs[speaker];
        travel->npcs[speaker] = (struct inq_world_npc){ .id = "tkill", .dialogue = "tkill" };
        travel->vfs = w->vfs;
        const bool killed = inq_world_start_dialogue(travel, speaker, 800u, 600u) &&
                            inq_world_dialogue_choose(travel, 0u, 800u, 600u);
        travel->vfs = vfs;
        travel->npcs[speaker] = tkill_npc;
        CHECK(killed);
        CHECK(inq_world_change_level(travel, "hillbrandt", false, 0, 0, 800u, 600u));
        for (size_t i = 0u; i < travel->npc_count; ++i)
            CHECK(strcmp(travel->npcs[i].id, "Truthorn") != 0);
        CHECK(inq_world_change_level(travel, "gatzburg_vychod", false, 0, 0, 800u, 600u));
        bool truthorn_dead = false;
        for (size_t i = 0u; i < travel->npc_count; ++i) {
            const struct inq_world_npc *dest_npc = &travel->npcs[i];
            if (strcmp(dest_npc->id, "Truthorn") == 0) {
                CHECK(dest_npc->dead && dest_npc->hp == 0);
                truthorn_dead = true;
            }
        }
        CHECK(truthorn_dead);

        CHECK(inq_world_change_level(travel, "arc1", false, 0, 0, 800u, 600u));
        bool chest_found = false;
        bool door_found = false;
        for (size_t i = 0u; i < travel->object_count; ++i) {
            const struct inq_world_object *object = &travel->objects[i];
            if (strcmp(object->name, "Truhla 3") == 0) {
                CHECK(object->trapped);
                chest_found = true;
            }
            if (strcmp(object->name, "Dvere F") == 0) {
                CHECK(!object->trapped);
                door_found = true;
            }
        }
        CHECK(chest_found && door_found);

        CHECK(travel->npc_count > 0u);
        const struct inq_world_npc delay_npc = travel->npcs[0];
        struct inq_vfs *const delay_vfs = travel->vfs;
        const bool delay_has_gfx = travel->has_level_gfx;
        travel->npcs[0] = (struct inq_world_npc){ .id = "delay", .dialogue = "delay" };
        travel->vfs = w->vfs;
        travel->has_level_gfx = false;
        const bool scheduled = inq_world_start_dialogue(travel, 0u, 800u, 600u) &&
                               inq_world_dialogue_choose(travel, 0u, 800u, 600u);
        travel->has_level_gfx = delay_has_gfx;
        travel->vfs = delay_vfs;
        travel->npcs[0] = delay_npc;
        CHECK(scheduled);
        CHECK(travel->pending_movie_delay_ticks == 30u);
        CHECK(inq_world_change_level(travel, "gatzburg_vychod", false, 0, 0, 800u, 600u));
        CHECK(travel->pending_movie_delay_ticks == 30u &&
              strcmp(travel->pending_movie, "movie02.wmv") == 0);
        for (unsigned i = 0u; i < 30u; ++i)
            inq_world_step(travel, 800u, 600u);
        CHECK(strcmp(travel->level_name, "hillbrandt") == 0);
        CHECK(inq_world_take_ui_action(travel) == INQ_WORLD_UI_PLAY_MOVIE);
        char movie[sizeof travel->pending_movie];
        CHECK(inq_world_take_pending_movie(travel, movie, sizeof movie, NULL));
        CHECK(strcmp(movie, "movie02.wmv") == 0);

        CHECK(inq_world_change_level(travel, "alvaron_sz", false, 0, 0, 800u, 600u));
        CHECK(inq_world_current_act(travel) == 3u);
        CHECK(inq_world_change_level(travel, "gatzburg_vychod", false, 0, 0, 800u, 600u));
        CHECK(inq_world_current_act(travel) == 3u);
        CHECK(inq_world_save_capture(travel, &act_save));
        CHECK(inq_world_change_level(travel, "hillbrandt", false, 0, 0, 800u, 600u));
        CHECK(inq_world_save_restore(travel, &act_save, 800u, 600u));
        CHECK(strcmp(travel->level_name, "gatzburg_vychod") == 0 &&
              inq_world_current_act(travel) == 3u);
        inq_world_save_free(&act_save);

        CHECK(inq_world_change_level(travel, "hillbrandt", false, 0, 0, 800u, 600u));
        bool montesque_alive = false;
        size_t temp_speaker = travel->npc_count;
        for (size_t i = 0u; i < travel->npc_count; ++i) {
            const struct inq_world_npc *dest_npc = &travel->npcs[i];
            if (strcmp(dest_npc->id, "Montesque") == 0) {
                CHECK(!dest_npc->dead && dest_npc->hp > 0);
                montesque_alive = true;
            } else if (temp_speaker == travel->npc_count) {
                temp_speaker = i;
            }
        }
        CHECK(montesque_alive && temp_speaker < travel->npc_count);
        const struct inq_world_npc temp_npc = travel->npcs[temp_speaker];
        travel->npcs[temp_speaker] = (struct inq_world_npc){ .id = "tkill_temp", .dialogue = "tkill_temp" };
        travel->vfs = w->vfs;
        const bool removed = inq_world_start_dialogue(travel, temp_speaker, 800u, 600u) &&
                             inq_world_dialogue_choose(travel, 0u, 800u, 600u);
        travel->vfs = vfs;
        /* Removing Montesque can shift the speaker's array index. */
        for (temp_speaker = 0u; temp_speaker < travel->npc_count; ++temp_speaker) {
            if (strcmp(travel->npcs[temp_speaker].id, "tkill_temp") == 0)
                break;
        }
        CHECK(temp_speaker < travel->npc_count);
        travel->npcs[temp_speaker] = temp_npc;
        CHECK(removed);
        for (size_t i = 0u; i < travel->npc_count; ++i)
            CHECK(strcmp(travel->npcs[i].id, "Montesque") != 0);
        CHECK(inq_world_change_level(travel, "hillbrandt", false, 0, 0, 800u, 600u));
        for (size_t i = 0u; i < travel->npc_count; ++i)
            CHECK(strcmp(travel->npcs[i].id, "Montesque") != 0);
    }
    result = 0;
cleanup:
    if (travel) {
        inq_world_destroy(travel);
        free(travel);
    }
    inq_world_save_free(&act_save);
    inq_world_save_free(&timer_save);
    inq_world_save_free(&timer_quit_save);
    inq_world_save_free(&save);
    return cleanup_dialogue_archive(w, &paths, result);
}

static int test_world_7b2_containers(void)
{
    int result = 1;
    struct inq_world *w = calloc(1u, sizeof *w);
    struct inq_world *gw = NULL;
    struct inq_world_save save = {0};
    struct inq_world_container_row rows[INQ_WORLD_CONTAINER_MAX_ROWS] = {0};
    CHECK(w != NULL);
    w->active_npc_index = -1;
    w->trade_npc_index = -1;
    w->container_obj_index = -1;
    w->pending_index = -1;
    strcpy(w->level_name, "testarea");
    w->player_x = w->player_y = 200;
    w->player_x_q16 = w->player_y_q16 = 200LL << 16;
    w->world_max_x = w->world_max_y = 1600;
    w->hp = w->max_hp = 100;
    w->level = 1;
    w->combat_rng = UINT64_C(0x12345678);
    w->objects = calloc(2u, sizeof *w->objects);
    w->ground_items = calloc(3u, sizeof *w->ground_items);
    CHECK(w->objects != NULL && w->ground_items != NULL);
    w->object_count = w->object_cap = 2u;
    w->ground_item_count = w->ground_item_cap = 3u;
    w->objects[0] = (struct inq_world_object){
        .kind = INQ_OBJ_CONTAINER, .map_index = 5u, .name = "A",
        .x = 200, .y = 200, .interact_x = 200, .interact_y = 200,
    };
    w->objects[1] = w->objects[0];
    w->objects[1].map_index = 2u;
    strcpy(w->objects[1].name, "B");
    w->ground_items[0] = (struct inq_world_item){
        .x = 584, .y = 200, .kind = 1u, .count = 1u, .item_id = "Edge", .map_index = 0u,
    };
    w->ground_items[1] = (struct inq_world_item){
        .x = 460, .y = 380, .kind = 1u, .count = 1u, .item_id = "Diagonal", .map_index = 1u,
    };
    w->ground_items[2] = (struct inq_world_item){
        .x = 700, .y = 200, .kind = 1u, .count = 1u, .item_id = "Outside", .map_index = 2u,
    };
    w->container_obj_index = 0;
    CHECK(inq_world_container_list(w, rows, INQ_WORLD_CONTAINER_MAX_ROWS) == 0u);
    inq_world_container_close(w);
    w->container_obj_index = 1;
    CHECK(inq_world_container_list(w, rows, INQ_WORLD_CONTAINER_MAX_ROWS) == 2u);
    CHECK(rows[0].is_map_item && rows[1].is_map_item);
    CHECK((rows[0].map_item_idx == 0u && rows[1].map_item_idx == 1u) ||
          (rows[0].map_item_idx == 1u && rows[1].map_item_idx == 0u));
    inq_world_container_close(w);

    w->player_class = INQ_CLASS_PALADIN;
    const int32_t paladin_lockpick = inq_world_lockpick_skill(w);
    const int32_t paladin_trap = inq_world_trap_skill(w);
    w->player_class = INQ_CLASS_THIEF;
    CHECK(inq_world_lockpick_skill(w) > paladin_lockpick);
    CHECK(inq_world_trap_skill(w) > paladin_trap);
    w->player_class = INQ_CLASS_PALADIN;
    CHECK(paladin_lockpick < 12);

    for (size_t lock = 0u; lock < 3u; ++lock) {
        struct inq_world_object *obj = &w->objects[1];
        w->level_delta_count = 0u;
        obj->script_locked = lock == 0u;
        obj->key_id = lock == 1u ? 48u : 0u;
        obj->lock_difficulty = lock == 2u ? 12u : 0u;
        obj->lock_f4 = lock == 0u ? 0x4000u : lock == 1u ? 48u : (12u << 16) | 666u;
        obj->locked = true;
        w->pending_kind = INQ_INTERACT_OBJECT;
        w->pending_index = 1;
        inq_world_step(w, 800u, 600u);
        CHECK(!inq_world_container_is_open(w) && obj->locked);
        if (obj->script_locked)
            continue;

        if (lock == 1u) {
            CHECK(inq_world_add_inventory(w, "klic048", NULL, 1u));
        } else {
            w->player_class = INQ_CLASS_THIEF;
            w->level = w->dex = w->intel = 40;
            CHECK(inq_world_lockpick_skill(w) >= 12);
        }
        w->pending_kind = INQ_INTERACT_OBJECT;
        w->pending_index = 1;
        inq_world_step(w, 800u, 600u);
        CHECK(inq_world_container_is_open(w) && !obj->locked);
        if (lock == 1u) {
            CHECK(w->inventory_count == 1u && w->inventory[0].count >= 1u);
            CHECK(strcmp(w->inventory[0].item_id, "klic048") == 0);
        }
        inq_world_container_close(w);
        CHECK(inq_world_save_capture(w, &save));
        obj->locked = true;
        CHECK(inq_world_save_restore(w, &save, 800u, 600u));
        CHECK(!w->objects[1].locked);
        inq_world_save_free(&save);
    }

    /* Exercise automatic, triggered, fatal, and explicit trap resolution. */
    w->objects[1].lock_f4 = 0u;
    w->objects[1].lock_difficulty = 0u;
    w->inventory_count = 0u;
    for (size_t trap = 0u; trap < 5u; ++trap) {
        const bool disarmed = trap == 0u || trap == 4u;
        const bool explicit_disarm = trap >= 3u;
        const bool fatal = trap == 2u;
        w->level_delta_count = 0u;
        w->player_class = trap == 0u ? INQ_CLASS_THIEF : INQ_CLASS_PALADIN;
        w->level = w->dex = w->intel = trap == 0u ? 40 : 1;
        w->hp = fatal ? 10 : 100;
        w->npc_count = trap == 1u ? 2u : 0u;
        w->npcs[0] = (struct inq_world_npc){
            .x = 300, .y = 200, .id = "near", .hp = 50, .max_hp = 50, .chr_index = -1,
        };
        w->npcs[1] = (struct inq_world_npc){
            .x = 900, .y = 200, .id = "far", .hp = 50, .max_hp = 50, .chr_index = -1,
            .map_index = 1u,
        };
        struct inq_world_object *obj = &w->objects[1];
        const int32_t skill = inq_world_trap_skill(w);
        const int32_t difficulty = trap == 0u ? 7 : skill + (trap == 4u ? 4 : 5);
        CHECK(difficulty > 0 && difficulty <= UINT8_MAX);
        CHECK(trap != 0u || skill >= difficulty);
        obj->trap_id = 7;
        obj->trapped = true;
        obj->trap_difficulty = (uint8_t)difficulty;
        obj->trap_damage = fatal ? 60 : trap == 3u ? 1 : 24;
        obj->trap_alarm = trap == 1u;
        const int32_t hp_before = w->hp;
        const int32_t exp_before = w->exp;
        const int32_t damage = obj->trap_damage - inq_world_player_armor(w) / 4;

        if (explicit_disarm) {
            CHECK(inq_world_disarm_object_trap(w, 1u) == disarmed);
        } else {
            w->pending_kind = INQ_INTERACT_OBJECT;
            w->pending_index = 1;
            inq_world_step(w, 800u, 600u);
            CHECK(inq_world_container_is_open(w) == !fatal);
        }
        CHECK(!obj->trapped);
        CHECK(w->hp == (fatal ? 0 : disarmed ? hp_before : hp_before - (damage > 1 ? damage : 1)));
        if (disarmed)
            CHECK(w->exp == exp_before + difficulty * 5);
        if (trap == 1u)
            CHECK(w->npcs[0].hostile && !w->npcs[1].hostile);

        inq_world_container_close(w);
        if (!fatal) {
            CHECK(inq_world_save_capture(w, &save));
            obj->trapped = true;
            CHECK(inq_world_save_restore(w, &save, 800u, 600u));
            CHECK(!w->objects[1].trapped);
            inq_world_save_free(&save);
        }
    }

    /* Combine map loot with a stored item, then exhaust inventory capacity. */
    w->npc_count = 0u;
    w->container_obj_index = 1;
    CHECK(inq_world_add_inventory(w, "Stored", NULL, 1u));
    CHECK(inq_world_container_store(w, 0u));
    CHECK(inq_world_container_list(w, rows, INQ_WORLD_CONTAINER_MAX_ROWS) == 3u);
    size_t map_row = 0u;
    while (map_row < 3u && !rows[map_row].is_map_item)
        ++map_row;
    CHECK(map_row < 3u);
    const size_t taken_map_item = rows[map_row].map_item_idx;
    CHECK(taken_map_item < w->ground_item_count);
    CHECK(inq_world_container_take(w, map_row));
    CHECK(w->ground_items[taken_map_item].collected);
    CHECK(inq_world_container_item_count(w) == 2u);
    while (w->inventory_count < INQ_WORLD_MAX_INVENTORY - 1u) {
        char id[32];
        snprintf(id, sizeof id, "Filler%zu", w->inventory_count);
        CHECK(inq_world_add_inventory(w, id, NULL, 1u));
    }
    inq_world_container_take_all(w);
    CHECK(w->inventory_count == INQ_WORLD_MAX_INVENTORY);
    CHECK(inq_world_container_item_count(w) == 1u && !w->objects[1].looted);
    w->inventory[1] = w->inventory[--w->inventory_count];
    CHECK(inq_world_container_take_all(w));
    CHECK(inq_world_container_item_count(w) == 0u && w->objects[1].looted);

    w->itm_db.items = calloc(3u, sizeof *w->itm_db.items);
    CHECK(w->itm_db.items != NULL);
    w->has_itm_db = true;
    w->itm_db.count = 3u;
    w->itm_db.items[0] = (struct inq_item_def){
        .name = "SwordA", .type = 1u, .price = 100, .max_durability = 40,
    };
    w->itm_db.items[1] = w->itm_db.items[0];
    strcpy(w->itm_db.items[1].name, "SwordB");
    w->itm_db.items[2] = (struct inq_item_def){
        .name = "Potion", .type = 7u, .price = 10, .potion_type = 0,
    };
    w->inventory_count = 0u;
    CHECK(inq_world_add_inventory(w, "SwordA", NULL, 2u));
    CHECK(inq_world_push_inv_worn(w, 0u, 10));
    CHECK(inq_world_push_inv_worn(w, 0u, 11));
    CHECK(inq_world_container_store(w, 0u));
    CHECK(inq_world_container_store(w, 0u));
    CHECK(!w->objects[1].looted);
    CHECK(inq_world_add_inventory(w, "SwordB", NULL, 1u));
    CHECK(inq_world_set_inv_durability(w, 0u, 12));
    CHECK(inq_world_set_inv_unidentified(w, 0u, true));
    CHECK(inq_world_container_store(w, 0u));
    CHECK(w->inventory_count == 0u);
    inq_world_container_close(w);
    CHECK(inq_world_save_capture(w, &save));
    CHECK(inq_world_save_restore(w, &save, 800u, 600u));
    inq_world_save_free(&save);
    CHECK(!w->objects[1].looted);
    w->container_obj_index = 1;
    CHECK(inq_world_container_list(w, rows, INQ_WORLD_CONTAINER_MAX_ROWS) == 2u);
    bool identified_found = false, unidentified_found = false;
    for (size_t i = 0u; i < 2u; ++i) {
        const struct inq_world_container_row *row = &rows[i];
        CHECK(!row->is_map_item && row->max_durability == 40);
        if (strcmp(row->item_id, "SwordA") == 0) {
            CHECK(row->count == 2u && row->unidentified_count == 0u);
            CHECK(row->worn_id_count == 2u && row->durability == 11 && row->min_durability == 10);
            identified_found = true;
        } else if (strcmp(row->item_id, "SwordB") == 0) {
            CHECK(row->count == 1u && row->unidentified_count == 1u && row->worn_id_count == 0u);
            CHECK(row->durability == 40 && row->min_durability == 40);
            unidentified_found = true;
        }
    }
    CHECK(identified_found && unidentified_found);
    CHECK(inq_world_container_take_all(w));
    CHECK(w->inventory_count == 2u && w->objects[1].looted);
    CHECK(inq_world_container_item_count(w) == 0u);
    for (size_t i = 0u; i < w->inventory_count; ++i) {
        const struct inq_world_inv_item *item = &w->inventory[i];
        if (strcmp(item->item_id, "SwordA") == 0) {
            CHECK(item->count == 2u && inq_world_inv_worn_id_count(item) == 2u);
            CHECK(inq_world_inv_unidentified_count(item) == 0u);
            CHECK(item->durability * 2 + (int32_t)item->durability_rem == 21);
        } else {
            CHECK(strcmp(item->item_id, "SwordB") == 0 && item->count == 1u);
            CHECK(inq_world_inv_unidentified_count(item) == 1u);
            CHECK(inq_world_inv_worn_unid_count(item) == 1u && item->worn_unid_durability == 12);
        }
    }
    inq_world_container_close(w);

    /* Seed stored stacks directly so setup does not scale with item count. */
    const struct {
        const char *prefix;
        const char *name;
        int32_t value;
    } batch_flags[] = {
        {"$ci:", "sworda", 1000000},
        {"$cw:", "sworda", 500000},
        {"$cd:", "sworda", 11}, /* Encoded durability is durability plus one. */
        {"$cr:", "sworda", 123456},
        {"$ci:", "zlato", 1000000},
    };
    const size_t batch_flag_count = sizeof(batch_flags) / sizeof(batch_flags[0]);
    w->inventory_count = 0u;
    w->gold = 0;
    w->script_flag_count = 0u;
    if (w->script_flag_cap < batch_flag_count) {
        struct inq_world_script_var *flags =
            realloc(w->script_flags, batch_flag_count * sizeof(*flags));
        CHECK(flags != NULL);
        w->script_flags = flags;
        w->script_flag_cap = batch_flag_count;
    }
    for (size_t i = 0u; i < batch_flag_count; ++i) {
        struct inq_world_script_var *flag = &w->script_flags[i];
        *flag = (struct inq_world_script_var){.value = batch_flags[i].value};
        CHECK(inq_world_container_scope(w, &w->objects[1], batch_flags[i].prefix,
                                        flag->scope, sizeof(flag->scope)));
        strcpy(flag->name, batch_flags[i].name);
    }
    w->script_flag_count = batch_flag_count;
    w->objects[1].looted = false;
    w->container_obj_index = 1;
    CHECK(inq_world_container_take_all(w));
    CHECK(w->gold == 10000000);
    CHECK(w->inventory_count == 1u);
    CHECK(strcmp(w->inventory[0].item_id, "SwordA") == 0);
    CHECK(w->inventory[0].count == 1000000u);
    CHECK(inq_world_inv_worn_id_count(&w->inventory[0]) == 500000u);
    CHECK(w->inventory[0].durability == 10 && w->inventory[0].durability_rem == 123456u);
    CHECK(inq_world_container_item_count(w) == 0u && w->objects[1].looted);

    w->inventory_count = 0u;
    w->gold = INT32_MAX - 25;
    w->script_flags[0] = (struct inq_world_script_var){.name = "zlato", .value = 5};
    CHECK(inq_world_container_scope(w, &w->objects[1], "$ci:",
                                    w->script_flags[0].scope, sizeof(w->script_flags[0].scope)));
    w->script_flag_count = 1u;
    w->objects[1].looted = false;
    w->container_obj_index = 1;
    CHECK(inq_world_container_take_all(w));
    CHECK(w->gold == INT32_MAX - 5);
    CHECK(inq_world_container_list(w, rows, INQ_WORLD_CONTAINER_MAX_ROWS) == 1u);
    CHECK(strcmp(rows[0].item_id, "zlato") == 0 && rows[0].count == 3u && !w->objects[1].looted);
    CHECK(!inq_world_container_take_all(w));
    CHECK(w->gold == INT32_MAX - 5);
    CHECK(inq_world_container_list(w, rows, INQ_WORLD_CONTAINER_MAX_ROWS) == 1u);
    CHECK(strcmp(rows[0].item_id, "zlato") == 0 && rows[0].count == 3u);

    w->gold = 0;
    w->inventory_count = 0u;
    w->script_flag_count = 0u;
    inq_world_container_close(w);

    /* A fresh container owns two unresolved map slots from different subtypes. */
    w->objects[1].map_index = 3u;
    w->objects[1].looted = false;
    w->objects[1].trap_id = -1;
    w->objects[1].trapped = false;
    w->ground_item_count = 2u;
    w->level_delta_count = 0u;
    w->level_map.items = calloc(2u, sizeof *w->level_map.items);
    CHECK(w->level_map.items != NULL);
    w->has_level_map = true;
    w->level_map.item_count = 2u;
    for (size_t i = 0u; i < 2u; ++i) {
        w->level_map.items[i].x = 210;
        w->level_map.items[i].y = 200;
        w->level_map.items[i].kind = 1u;
        w->level_map.items[i].sub = i == 0u ? 1u : 4u;
        w->level_map.items[i].count = 1u;
        w->ground_items[i] = (struct inq_world_item){
            .x = 210, .y = 200, .kind = 1u, .count = 1u, .map_index = i,
        };
    }
    const uint64_t rng_before = w->combat_rng;
    struct inq_world_container_row materialized[INQ_WORLD_CONTAINER_MAX_ROWS] = {0};
    size_t materialized_count = 0u;
    for (size_t opening = 0u; opening < 3u; ++opening) {
        w->pending_kind = INQ_INTERACT_OBJECT;
        w->pending_index = 1;
        inq_world_step(w, 800u, 600u);
        CHECK(inq_world_container_is_open(w) && w->combat_rng == rng_before);
        const size_t count = inq_world_container_list(w, rows, INQ_WORLD_CONTAINER_MAX_ROWS);
        CHECK(count > 0u && count <= INQ_WORLD_CONTAINER_MAX_ROWS);
        CHECK(inq_world_container_item_count(w) == count);
        if (opening == 0u) {
            materialized_count = count;
            memcpy(materialized, rows, count * sizeof rows[0]);
        }
        CHECK(count == materialized_count);
        for (size_t i = 0u; i < count; ++i) {
            const struct inq_world_container_row *row = &rows[i];
            const struct inq_world_container_row *expected = &materialized[i];
            CHECK(row->item_id[0] != '\0' && strcmp(row->item_id, expected->item_id) == 0);
            CHECK(strcmp(row->vis_name, expected->vis_name) == 0);
            CHECK(row->count == expected->count && row->is_map_item == expected->is_map_item);
            CHECK(!row->is_map_item || row->map_item_idx == expected->map_item_idx);
            CHECK(row->unidentified_count == expected->unidentified_count &&
                  row->worn_id_count == expected->worn_id_count);
            CHECK(row->durability == expected->durability &&
                  row->min_durability == expected->min_durability &&
                  row->max_durability == expected->max_durability);
        }
        inq_world_container_close(w);
        if (opening == 1u) {
            CHECK(inq_world_save_capture(w, &save));
            CHECK(inq_world_save_restore(w, &save, 800u, 600u));
            CHECK(w->combat_rng == rng_before);
            inq_world_save_free(&save);
            inq_world_container_close(w);
        }
    }

    /* A trapped door unlocks before the trap resolves, and opens only on survival. */
    {
        const struct inq_world_object original = w->objects[1];
        const struct inq_world_inv_item first_item = w->inventory[0];
        const size_t inventory_count = w->inventory_count;
        w->inventory_count = 0u;
        w->hp = w->max_hp;
        CHECK(inq_world_trap_skill(w) < 20);
        struct inq_world_object *obj = &w->objects[1];
        *obj = (struct inq_world_object){
            .kind = INQ_OBJ_DOOR, .name = "Trapped door", .map_index = 48u,
            .x = w->player_x, .y = w->player_y,
            .interact_x = w->player_x, .interact_y = w->player_y,
            .locked = true, .lock_f4 = 48u, .key_id = 48u,
            .trap_id = 9, .trapped = true, .trap_difficulty = 20u, .trap_damage = 24,
        };
        w->pending_kind = INQ_INTERACT_OBJECT;
        w->pending_index = 1;
        inq_world_step(w, 800u, 600u);
        CHECK(obj->locked && !obj->opened && obj->trapped);

        CHECK(inq_world_add_inventory(w, "klic048", NULL, 1u));
        const int32_t hp_before = w->hp;
        w->pending_kind = INQ_INTERACT_OBJECT;
        w->pending_index = 1;
        inq_world_step(w, 800u, 600u);
        CHECK(w->hp > 0 && w->hp < hp_before);
        CHECK(!obj->locked && obj->opened && !obj->trapped);
        CHECK(inq_world_save_capture(w, &save));
        obj->locked = true;
        obj->opened = false;
        obj->trapped = true;
        CHECK(inq_world_save_restore(w, &save, 800u, 600u));
        inq_world_save_free(&save);
        obj = &w->objects[1];
        CHECK(!obj->locked && obj->opened && !obj->trapped);

        w->pending_kind = INQ_INTERACT_OBJECT;
        w->pending_index = 1;
        inq_world_step(w, 800u, 600u);
        CHECK(!obj->opened);
        obj->map_index = 49u;
        obj->trap_id = 10;
        obj->trapped = true;
        obj->trap_difficulty = 20u;
        obj->trap_damage = 60;
        w->hp = 10;
        w->pending_kind = INQ_INTERACT_OBJECT;
        w->pending_index = 1;
        inq_world_step(w, 800u, 600u);
        CHECK(w->hp == 0 && !obj->trapped && !obj->opened);
        w->hp = w->max_hp;
        *obj = original;
        w->inventory[0] = first_item;
        w->inventory_count = inventory_count;
        inq_world_container_close(w);
    }

    const char *gd = getenv("INQ_GAMEDATA");
    if (gd && gd[0]) {
        gw = calloc(1u, sizeof *gw);
        CHECK(gw != NULL);
        CHECK(inq_world_init(gw, gd, "arc1", false, 0, 0, 800u, 600u));
        bool chest0_found = false, chest2_found = false;
        for (size_t i = 0u; i < gw->object_count; ++i) {
            const struct inq_world_object *obj = &gw->objects[i];
            if (strcmp(obj->name, "Truhla 0") == 0) {
                CHECK(obj->kind == INQ_OBJ_CONTAINER && obj->locked);
                CHECK(obj->trapped && obj->trap_difficulty == 15u);
                chest0_found = true;
            } else if (strcmp(obj->name, "Truhla 2") == 0) {
                CHECK(obj->kind == INQ_OBJ_CONTAINER && obj->locked);
                chest2_found = true;
            }
        }
        CHECK(chest0_found && chest2_found);
        CHECK(inq_world_change_level(gw, "hillbrandt", false, 0, 0, 800u, 600u));
        size_t chest = 0u;
        while (chest < gw->object_count && strcmp(gw->objects[chest].name, "TruhlaA") != 0)
            ++chest;
        CHECK(chest < gw->object_count && gw->objects[chest].kind == INQ_OBJ_CONTAINER);
        gw->container_obj_index = (int32_t)chest;
        CHECK(inq_world_container_is_open(gw));
        const size_t count = inq_world_container_list(gw, rows, INQ_WORLD_CONTAINER_MAX_ROWS);
        CHECK(count >= 10u && count <= INQ_WORLD_CONTAINER_MAX_ROWS);
        for (unsigned item = 0u; item <= 9u; ++item) {
            char id[16] = "Sipy";
            if (item != 0u)
                snprintf(id, sizeof id, "Pecet%u", item);
            bool found = false;
            for (size_t i = 0u; i < count; ++i) {
                if (rows[i].is_map_item && eq_ci(rows[i].item_id, id))
                    found = true;
            }
            CHECK(found);
        }
    }
    result = 0;

cleanup:
    inq_world_save_free(&save);
    if (gw) {
        inq_world_destroy(gw);
        free(gw);
    }
    if (w) {
        inq_world_destroy(w);
        free(w);
    }
    return result;
}

static int test_world_7b3_durability_skills_alchemy(void)
{
    static const int32_t ranks[] = {0, 1, 5, 6, 10, 11, 15, 16};
    static const uint8_t mastery[] = {0, 1, 1, 2, 2, 3, 3, 4};
    static const struct {
        const char *a, *b, *output;
        int32_t rank;
    } mixes[] = {
        {"Pot_Str_k1", "Pot_Dex_k1", "Pot_StrDex_k1", 1},
        {"Pot_StrDex_k1", "Pot_Con_k1", "Pot_StrDexCon_k1", 6},
        {"Pot_StrDexCon_k1", "Pot_Int_k1", "Pot_StrDexConInt_k1", 11},
    };
    const char *gd = getenv("INQ_GAMEDATA");
    struct inq_world *w = calloc(1u, sizeof *w);
    struct inq_world *gw = NULL;
    struct inq_world_save save = {0};
    struct inq_alchemy_potion_info potion;
    int32_t dur, max_dur, low, high, before, armor;
    size_t body = 0u;
    int result = 1;

#define CHECK_LOG(message)                                             \
    do {                                                               \
        bool found = false;                                            \
        for (size_t line = 0u; line < w->log_count; ++line)              \
            found |= strstr(w->log_lines[line], (message)) != NULL;    \
        CHECK(found);                                                  \
    } while (0)

    CHECK(w);
    w->active_npc_index = w->trade_npc_index = w->container_obj_index = w->pending_index = -1;
    strcpy(w->level_name, "testarea");
    for (size_t i = 0u; i < sizeof ranks / sizeof ranks[0]; ++i)
        CHECK(inq_world_skill_mastery(ranks[i]) == mastery[i]);

    w->player_class = INQ_CLASS_PALADIN;
    CHECK(inq_world_smithing_skill(w) > 0 && inq_world_identify_skill(w) >= 1);
    CHECK(inq_world_alchemy_skill(w) == 0 && inq_world_lockpick_skill(w) == 0);
    w->player_class = INQ_CLASS_PRIEST;
    CHECK(inq_world_smithing_skill(w) == 0 && inq_world_identify_skill(w) >= 1);
    CHECK(inq_world_alchemy_skill(w) > 0 && inq_world_lockpick_skill(w) == 0);
    w->player_class = INQ_CLASS_THIEF;
    CHECK(inq_world_smithing_skill(w) == 0 && inq_world_identify_skill(w) >= 1);
    CHECK(inq_world_alchemy_skill(w) == 0 && inq_world_lockpick_skill(w) > 0);
    CHECK(inq_world_set_skill(w, "smithing", 15) && inq_world_smithing_skill(w) == 15);
    CHECK(inq_world_set_skill(w, "smithing", -1) && inq_world_smithing_skill(w) == 0);
    CHECK(inq_world_set_skill(w, "Alchemy", 12) && inq_world_alchemy_skill(w) == 12);
    CHECK(inq_world_set_skill(w, "Alchemy", 51) && inq_world_alchemy_skill(w) == 50);

    w->player_class = INQ_CLASS_PALADIN;
    w->itm_db.items = calloc(4u, sizeof *w->itm_db.items);
    CHECK(w->itm_db.items);
    w->itm_db.count = 4u;
    w->has_itm_db = true;
    w->itm_db.items[0] = (struct inq_item_def){
        .name = "Sword", .type = 2, .hit_min = 10, .hit_max = 14,
        .max_durability = 3, .dif_of_repair = 1,
    };
    w->itm_db.items[1] = (struct inq_item_def){
        .name = "Armor", .type = 0, .quality = 12, .max_durability = 2, .dif_of_repair = 1,
    };
    w->itm_db.items[2] = (struct inq_item_def){
        .name = "Shield", .type = 1, .quality = 8, .max_durability = 4, .dif_of_repair = 1,
    };
    w->itm_db.items[3] = (struct inq_item_def){
        .name = "Pecet1", .type = 4, .max_durability = 50, .dif_of_ident = 6,
    };
    w->hp = w->max_hp = 100;
    w->stamina = w->max_stamina = 100;
    w->level = 5;
    CHECK(inq_world_add_inventory(w, "Sword", "Sword", 1u));
    CHECK(inq_world_use_or_equip_inv(w, 0u));
    CHECK(inq_world_add_inventory(w, "Armor", "Armor", 1u));
    CHECK(inq_world_use_or_equip_inv(w, 0u));
    while (body < INQ_EQUIP_COUNT && strcmp(w->equip[body], "Armor") != 0)
        ++body;
    CHECK(body < INQ_EQUIP_COUNT);
    inq_world_player_dmg_range(w, &low, &high);
    armor = inq_world_player_armor(w);
    CHECK(low > 3 && high >= low && armor >= 12);

    w->world_max_x = w->world_max_y = 800;
    w->npc_count = 1u;
    w->npcs[0] = (struct inq_world_npc){
        .x = 40, .x_q16 = 40 * INT64_C(65536), .id = "Target", .chr_index = -1,
        .level = 5, .hp = 500, .max_hp = 500, .attack_min = 20, .attack_max = 20,
        .vis_range = 200, .hostile = true,
    };
    for (int32_t hit = 1; hit <= 3; ++hit) {
        w->attack_cd = 0;
        CHECK(inq_world_combat_attack_npc(w, 0u));
        CHECK(inq_world_get_equip_durability(w, INQ_EQUIP_WEAPON, &dur, &max_dur));
        CHECK(dur == 3 - hit && max_dur == 3 && w->npcs[0].hp > 0);
    }
    CHECK_LOG("Broken:");
    inq_world_player_dmg_range(w, &low, &high);
    CHECK(low == 1 + (w->str > 10 ? (w->str - 10) / 5 : 0) &&
          high == 3 + (w->str > 10 ? (w->str - 10) / 5 : 0));

    for (unsigned step = 0u; step < 120u && inq_world_player_armor(w) == armor; ++step) {
        w->hp = w->max_hp;
        w->npcs[0].attack_cd = 0;
        inq_world_step(w, 800u, 600u);
    }
    CHECK(inq_world_get_equip_durability(w, (enum inq_equip_slot)body, &dur, &max_dur));
    CHECK(dur == 0 && max_dur == 2 && inq_world_player_armor(w) == armor - 12);
    w->npc_count = 0u;
    CHECK(inq_world_save_capture(w, &save));
    CHECK(inq_world_set_equip_durability(w, INQ_EQUIP_WEAPON, 2, 3));
    CHECK(inq_world_save_restore(w, &save, 800u, 600u));
    CHECK(inq_world_get_equip_durability(w, INQ_EQUIP_WEAPON, &dur, &max_dur));
    CHECK(dur == 0 && max_dur == 3);
    inq_world_player_dmg_range(w, &low, &high);
    CHECK(low == 1 + (w->str > 10 ? (w->str - 10) / 5 : 0) &&
          high == 3 + (w->str > 10 ? (w->str - 10) / 5 : 0));

    w->player_class = INQ_CLASS_PRIEST;
    w->stamina = 100;
    CHECK(inq_world_add_inventory(w, "Armor", "Armor", 2u));
    CHECK(inq_world_set_inv_worn(w, 0u, 2u, 1));
    CHECK(inq_world_inv_worn_id_count(&w->inventory[0]) == 2u);
    CHECK(!inq_world_self_can_repair_equip(w, INQ_EQUIP_WEAPON));
    w->log_count = 0u;
    CHECK(!inq_world_self_repair_equip(w, INQ_EQUIP_WEAPON));
    CHECK_LOG("Repair skill too low");
    CHECK(!inq_world_self_can_repair_inv(w, 0u));
    w->log_count = 0u;
    CHECK(!inq_world_self_repair_inv(w, 0u));
    CHECK_LOG("Repair skill too low");

    w->player_class = INQ_CLASS_PALADIN;
    CHECK(inq_world_set_skill(w, "smithing", 1));
    CHECK(inq_world_add_inventory(w, "Pecet1", "Pecet1", 1u));
    CHECK(inq_world_set_inv_durability(w, 1u, 10));
    w->log_count = 0u;
    CHECK(!inq_world_self_repair_inv(w, 1u));
    CHECK_LOG("Cannot be repaired");
    CHECK(inq_world_inv_next_worn_durability(&w->inventory[1]) == 10);

    w->stamina = 1;
    CHECK(!inq_world_self_repair_equip(w, INQ_EQUIP_WEAPON));
    CHECK(inq_world_get_equip_durability(w, INQ_EQUIP_WEAPON, &dur, &max_dur));
    CHECK(dur == 0 && max_dur == 3 && w->stamina == 1);
    w->stamina = 100;
    CHECK(inq_world_self_repair_equip(w, INQ_EQUIP_WEAPON));
    CHECK(w->stamina < 100);
    CHECK(!inq_world_get_equip_durability(w, INQ_EQUIP_WEAPON, &dur, &max_dur) ||
          (dur == 3 && max_dur == 3));
    inq_world_player_dmg_range(w, &low, &high);
    CHECK(low >= 10 && high >= 14);
    before = w->stamina;
    CHECK(inq_world_self_repair_inv(w, 0u));
    CHECK(inq_world_inv_worn_id_count(&w->inventory[0]) == 1u && w->stamina < before);

    CHECK(inq_world_add_inventory(w, "Sword", "Sword", 1u));
    CHECK(inq_world_set_inv_unidentified(w, 2u, true));
    CHECK(inq_world_set_inv_durability(w, 2u, 1));
    CHECK(w->inventory[2].worn_unid_durability == 1);
    CHECK(inq_world_set_skill(w, "identification", 0));
    w->log_count = 0u;
    CHECK(!inq_world_self_identify_inv(w, 2u));
    CHECK_LOG("Identification skill too low");
    CHECK(inq_world_set_skill(w, "identification", 6));
    w->stamina = 0;
    w->log_count = 0u;
    CHECK(!inq_world_self_identify_inv(w, 2u));
    CHECK_LOG("Not enough Stamina");
    CHECK(inq_world_inv_unidentified_count(&w->inventory[2]) == 1u);
    CHECK(w->inventory[2].worn_unid_durability == 1);
    w->stamina = 100;
    CHECK(inq_world_self_identify_inv(w, 2u));
    CHECK(w->inventory[2].unidentified_count == 0u && w->stamina < 100);
    CHECK(inq_world_inv_next_worn_durability(&w->inventory[2]) == 1);
    CHECK(inq_world_unequip_slot(w, INQ_EQUIP_WEAPON));
    CHECK(inq_world_use_or_equip_inv(w, 2u));
    CHECK(inq_world_get_equip_durability(w, INQ_EQUIP_WEAPON, &dur, &max_dur));
    CHECK(dur == 1 && max_dur == 3);

    w->inventory_count = 0u;
    w->has_itm_db = false;
    w->stamina = w->max_stamina = 100;
    w->con = 30;
    w->hp = 100;
    w->max_hp = 500;
    CHECK(inq_world_set_skill(w, "alchemy", 1));
    CHECK(inq_world_add_inventory(w, "LektvarZivota", "Health", 2u));
    CHECK(inq_world_add_inventory(w, "LektvarMany", "Mana", 1u));
    w->log_count = 0u;
    CHECK(!inq_world_alchemy_can_mix(w, 0u, 1u, &potion));
    CHECK(!inq_world_alchemy_mix(w, 0u, 1u));
    CHECK_LOG("Cannot mix these potions");
    CHECK(w->inventory[0].count == 2u && w->inventory[1].count == 1u && w->stamina == 100);

    w->inventory_count = 1u;
    CHECK(inq_world_alchemy_can_mix(w, 0u, 0u, &potion));
    CHECK(potion.mask == INQ_ALCH_HEA && potion.quality == 2);
    CHECK(inq_world_alchemy_mix(w, 0u, 0u));
    CHECK(w->inventory_count == 1u && w->inventory[0].count == 1u && w->stamina == 90);
    CHECK(strcmp(w->inventory[0].item_id, "Pot_Hea_k2") == 0);
    CHECK(inq_world_add_inventory(w, "Pot_Hea_k2", "Health", 1u));
    w->log_count = 0u;
    CHECK(!inq_world_alchemy_mix(w, 0u, 0u));
    CHECK_LOG("Alchemy skill too low");
    CHECK(w->inventory[0].count == 2u && w->stamina == 90);
    CHECK(inq_world_set_skill(w, "alchemy", 6));
    CHECK(inq_world_alchemy_mix(w, 0u, 0u));
    CHECK(w->inventory_count == 1u && w->inventory[0].count == 1u);
    CHECK(strcmp(w->inventory[0].item_id, "Pot_Hea_k3") == 0);

    w->inventory_count = 0u;
    CHECK(inq_world_add_inventory(w, mixes[0].a, mixes[0].a, 1u));
    for (size_t i = 0u; i < sizeof mixes / sizeof mixes[0]; ++i) {
        CHECK(w->inventory_count == 1u && strcmp(w->inventory[0].item_id, mixes[i].a) == 0);
        CHECK(inq_world_add_inventory(w, mixes[i].b, mixes[i].b, 1u));
        w->stamina = 100;
        if (i > 0u) {
            CHECK(inq_world_set_skill(w, "alchemy", mixes[i].rank - 1));
            w->log_count = 0u;
            CHECK(!inq_world_alchemy_mix(w, 0u, 1u));
            CHECK_LOG("Alchemy skill too low");
            CHECK(w->inventory_count == 2u && w->inventory[0].count == 1u &&
                  w->inventory[1].count == 1u && w->stamina == 100);
        }
        CHECK(inq_world_set_skill(w, "alchemy", mixes[i].rank));
        CHECK(inq_world_alchemy_mix(w, 0u, 1u));
        CHECK(w->inventory_count == 1u && w->inventory[0].count == 1u);
        CHECK(strcmp(w->inventory[0].item_id, mixes[i].output) == 0);
    }

    w->con = 5;
    w->log_count = 0u;
    CHECK(!inq_world_use_or_equip_inv(w, 0u));
    CHECK_LOG("Constitution is too low.");
    CHECK(w->inventory_count == 1u && w->inventory[0].count == 1u);
    CHECK(strcmp(w->inventory[0].item_id, "Pot_StrDexConInt_k1") == 0);
    w->con = 30;
    before = w->str;
    CHECK(inq_world_use_or_equip_inv(w, 0u));
    CHECK(w->str == before + 1 && w->inventory_count == 0u);
    CHECK(inq_world_add_inventory(w, "Pot_StrDexConSpd_k1", "Elixir", 1u));
    before = w->max_hp;
    CHECK(inq_world_use_or_equip_inv(w, 0u));
    CHECK(w->con == 31 && w->max_hp == before + 10 && w->inventory_count == 0u);

    CHECK(inq_world_add_inventory(w, "Pot_Str_k1", "Strength", 2u));
    CHECK(inq_world_add_inventory(w, "Pot_Dex_k1", "Dexterity", 2u));
    for (size_t i = 2u; i < INQ_WORLD_MAX_INVENTORY; ++i) {
        char id[32];
        snprintf(id, sizeof id, "Filler%zu", i);
        CHECK(inq_world_add_inventory(w, id, id, 1u));
    }
    CHECK(w->inventory_count == INQ_WORLD_MAX_INVENTORY);
    w->stamina = 100;
    w->log_count = 0u;
    CHECK(!inq_world_alchemy_mix(w, 0u, 1u));
    CHECK_LOG("Inventory full");
    CHECK(w->inventory_count == INQ_WORLD_MAX_INVENTORY && w->stamina == 100);
    CHECK(w->inventory[0].count == 2u && w->inventory[1].count == 2u);
    w->inventory[0].count = 1u;
    CHECK(inq_world_alchemy_mix(w, 0u, 1u));
    CHECK(w->inventory_count == INQ_WORLD_MAX_INVENTORY);
    CHECK(strcmp(w->inventory[0].item_id, "Pot_Dex_k1") == 0 && w->inventory[0].count == 1u);
    for (size_t i = 1u; i < INQ_WORLD_MAX_INVENTORY - 1u; ++i) {
        char id[32];
        snprintf(id, sizeof id, "Filler%zu", i + 1u);
        CHECK(strcmp(w->inventory[i].item_id, id) == 0 && w->inventory[i].count == 1u);
    }
    const size_t mixed = INQ_WORLD_MAX_INVENTORY - 1u;
    CHECK(strcmp(w->inventory[mixed].item_id, "Pot_StrDex_k1") == 0 &&
          w->inventory[mixed].count == 1u);

    int32_t buffed_low, buffed_high;
    w->con = 30;
    inq_world_player_dmg_range(w, &low, &high);
    CHECK(inq_world_use_or_equip_inv(w, mixed));
    before = inq_world_potion_buff_ticks(w, "strdex");
    CHECK(before > 0);
    inq_world_player_dmg_range(w, &buffed_low, &buffed_high);
    CHECK(buffed_low == low + 4 && buffed_high == high + 4);
    inq_world_combat_tick(w);
    CHECK(inq_world_potion_buff_ticks(w, "strdex") == before - 1);

    w->tick = 30u;
    w->hp = 100;
    inq_world_combat_tick(w);
    before = w->hp;
    CHECK(inq_world_add_inventory(w, "Pot_StrConSpd_k1", "Potion", 1u));
    CHECK(inq_world_use_or_equip_inv(w, w->inventory_count - 1u));
    w->tick = 30u;
    w->hp = 100;
    inq_world_combat_tick(w);
    CHECK(w->hp == before + 4);

    if (gd && gd[0]) {
        gw = calloc(1u, sizeof *gw);
        CHECK(gw);
        CHECK(inq_world_init(gw, gd, "hillbrandt", false, 0, 0, 800u, 600u));
        CHECK(inq_world_alchemy_parse_potion(gw, "Pot_StrDex_k3", &potion));
        CHECK(potion.mask == (INQ_ALCH_STR | INQ_ALCH_DEX) && potion.quality == 3);
        CHECK(strcmp(potion.title, "Efficient Potion of Accuracy") == 0);
        CHECK(inq_world_alchemy_parse_potion(gw, "Pot_StrDexConInt_k5", &potion));
        CHECK(potion.quality == 5 && strcmp(potion.title, "Miraculous Elixir of Strength") == 0);
        const struct inq_item_def *seal = inq_itm_find(&gw->itm_db, "Pecet1");
        const struct inq_item_def *leather = inq_itm_find(&gw->itm_db, "KozenaZbroj");
        CHECK(seal && seal->type == 4 && seal->dif_of_ident == 6 && seal->dif_of_repair == 0);
        CHECK(leather && leather->dif_of_repair == 2 && leather->max_durability == 70);
    }
    result = 0;

cleanup:
    inq_world_save_free(&save);
    if (gw) {
        inq_world_destroy(gw);
        free(gw);
    }
    if (w) {
        w->has_itm_db = w->itm_db.items != NULL;
        inq_world_destroy(w);
        free(w);
    }
#undef CHECK_LOG
    return result;
}

static int test_world_7b4_stealth_ambush_pickpocket(void)
{
    static const struct {
        const char *name;
        int32_t (*rank)(const struct inq_world *);
    } skills[] = {
        {"ambush", inq_world_ambush_skill},
        {"stealth", inq_world_stealth_skill},
        {"stealing", inq_world_stealing_skill},
        {"perception", inq_world_perception_skill},
    };
    static const char *const ui_keys[] = {
        "Discreet_Discovered", "Steal_Nothing", "Steal_Fail_Good",
        "Steal_Fail_Bad", "ButtonDesc_Steal",
    };
    const char *gd = getenv("INQ_GAMEDATA");
    struct inq_world *w = calloc(1u, sizeof *w);
    struct inq_world *gw = NULL;
    struct inq_world_save save = {0};
    int result = 1;

#define CHECK_LOG(message)                                                       \
    do {                                                                         \
        bool found = false;                                                      \
        for (size_t line = 0u; line < w->log_count; ++line)                        \
            found |= strcmp(w->log_lines[line], (message)) == 0;                  \
        if (!found) {                                                            \
            fprintf(stderr, "%s:%d: missing log message: %s\n",                  \
                    __FILE__, __LINE__, (message));                               \
            goto cleanup;                                                        \
        }                                                                        \
    } while (0)

    CHECK(w);
    strcpy(w->level_name, "testarea");
    strcpy(w->player_name, "Test Thief");
    w->active_npc_index = w->trade_npc_index = w->container_obj_index = w->pending_index = -1;
    w->world_max_x = w->world_max_y = 512;
    w->hp = w->max_hp = 200;
    w->stamina = w->max_stamina = 100;
    w->mana = w->max_mana = 200;
    w->str = 20;
    w->dex = w->intel = 12;
    w->level = 1;

    /* Class defaults and script overrides. */
    for (int cls = 0; cls < INQ_CLASS_COUNT; ++cls) {
        w->player_class = (enum inq_player_class)cls;
        for (size_t i = 0u; i < 3u; ++i)
            CHECK(skills[i].rank(w) == (cls == INQ_CLASS_THIEF ? 3 : 0));
        CHECK(inq_world_perception_skill(w) == 3);
    }
    w->player_class = INQ_CLASS_PALADIN;
    CHECK(!inq_world_toggle_stealth(w));
    CHECK_LOG("Stealth skill too low");
    for (size_t i = 0u; i < sizeof skills / sizeof skills[0]; ++i) {
        CHECK(inq_world_set_skill(w, skills[i].name, 12) && skills[i].rank(w) == 12);
        CHECK(inq_world_set_skill(w, skills[i].name, 51) && skills[i].rank(w) == 50);
        CHECK(inq_world_set_skill(w, skills[i].name, -1) && skills[i].rank(w) == 0);
    }

    /* Stealth entry, movement speed, stamina drain and timeout. */
    w->player_class = INQ_CLASS_THIEF;
    CHECK(inq_world_set_skill(w, "stealth", 1));
    w->stamina = 1;
    w->log_count = 0u;
    CHECK(!inq_world_toggle_stealth(w));
    CHECK_LOG("Not enough Stamina");

    const struct inq_world_npc target = {
        .id = "Target", .map_index = 1u, .x = 40, .dir = 0u,
        .level = 1, .hp = 300, .max_hp = 300, .vis_range = 320,
        .alignment = 1,
    };
    struct inq_world_npc *npc = &w->npcs[0];
    w->npc_count = 1u;
    *npc = target;
    npc->hostile = true;
    npc->combat_state = INQ_NPC_CHASE;
    w->stamina = 100;
    w->log_count = 0u;
    CHECK(!inq_world_toggle_stealth(w));
    CHECK_LOG("You were detected!");
    CHECK(!w->stealth_active && w->stamina == 100);

    w->npc_count = 0u;
    const uint64_t digest = inq_world_digest(w);
    CHECK(inq_world_toggle_stealth(w));
    CHECK(w->stealth_active && w->stealth_ticks > 0u && w->stamina < 100);
    CHECK(inq_world_digest(w) != digest);
    const uint64_t pre_steal_digest = inq_world_digest(w);
    w->steal_mode = true;
    CHECK(inq_world_digest(w) != pre_steal_digest);
    w->steal_mode = false;
    CHECK(inq_world_digest(w) == pre_steal_digest);
    w->target_x = 100;
    w->has_target = true;
    inq_world_step(w, 800u, 600u);
    CHECK(w->player_x == 3 && w->player_y == 0);

    w->log_count = 0u;
    CHECK(inq_world_toggle_stealth(w));
    CHECK(!w->stealth_active && w->stealth_ticks == 0u);
    CHECK_LOG("Left stealth");
    inq_world_step(w, 800u, 600u);
    CHECK(w->player_x == 8 && w->player_y == 0);

    w->has_target = false;
    w->path_count = w->path_index = 0u;
    CHECK(inq_world_toggle_stealth(w));
    const int32_t sneak_stamina = w->stamina;
    const uint16_t duration = w->stealth_ticks;
    CHECK(duration > 30u);
    for (uint16_t i = 0u; i < duration; ++i) {
        inq_world_step(w, 800u, 600u);
        if (i == 29u)
            CHECK(w->stealth_active && w->stamina < sneak_stamina);
    }
    CHECK(!w->stealth_active && w->stealth_ticks == 0u && w->stamina > 0);

    /* Facing and hostile detection inside and outside the reduced radius. */
    w->npc_count = 1u;
    *npc = target;
    CHECK(!inq_world_is_behind_npc(w, npc));
    npc->dir = 4u;
    CHECK(inq_world_is_behind_npc(w, npc));
    npc->x = w->player_x - 8;
    CHECK(!inq_world_is_behind_npc(w, npc));
    npc->dir = 0u;
    CHECK(inq_world_is_behind_npc(w, npc));

    CHECK(inq_world_set_skill(w, "stealth", 16));
    npc->x = w->player_x + 160;
    npc->hostile = true;
    npc->combat_state = INQ_NPC_CHASE;
    CHECK(inq_world_npc_can_detect_player(w, npc));
    CHECK(inq_world_toggle_stealth(w));
    CHECK(!inq_world_npc_can_detect_player(w, npc));
    inq_world_combat_tick(w);
    CHECK(w->stealth_active && npc->combat_state == INQ_NPC_IDLE);

    {
        const int32_t saved_px = w->player_x, saved_py = w->player_y;
        w->player_x = w->player_y = 200;
        w->player_x_q16 = w->player_y_q16 = 200 * INT64_C(65536);
        npc->dir = 0u;
        npc->skill_perception = 50u;

        npc->vis_angle = 90;
        npc->x = 215; npc->y = 170; /* dx = -15, dy = +30: ~63 deg off West axis */
        CHECK(!inq_world_npc_can_detect_player(w, npc));
        npc->x = 232; npc->y = 200; /* directly in front */
        CHECK(inq_world_npc_can_detect_player(w, npc));

        npc->vis_angle = 270;
        npc->x = 185; npc->y = 170; /* dx = +15, dy = +30: ~117 deg off West axis */
        CHECK(inq_world_npc_can_detect_player(w, npc));
        npc->x = 168; npc->y = 200; /* directly behind */
        CHECK(!inq_world_npc_can_detect_player(w, npc));

        npc->vis_angle = 0;
        npc->y = saved_py;
        w->player_x = saved_px;
        w->player_y = saved_py;
        w->player_x_q16 = (int64_t)saved_px * INT64_C(65536);
        w->player_y_q16 = (int64_t)saved_py * INT64_C(65536);
    }

    npc->x = w->player_x + 32;
    npc->skill_perception = 50u;
    CHECK(!inq_world_is_behind_npc(w, npc));
    CHECK(inq_world_npc_can_detect_player(w, npc));
    w->log_count = 0u;
    for (uint64_t seed = 1u; seed <= 64u && w->stealth_active; ++seed) {
        w->combat_rng = seed;
        inq_world_combat_tick(w);
    }
    CHECK(!w->stealth_active && w->stealth_ticks == 0u);
    CHECK_LOG("You were detected!");

    /* Compare the same damage roll, then sweep for critical and instant kills. */
    *npc = target;
    CHECK(inq_world_set_skill(w, "ambush", 1));
    w->combat_rng = 1u;
    CHECK(inq_world_combat_attack_npc(w, 0u));
    const int32_t baseline_damage = target.hp - npc->hp;
    CHECK(baseline_damage > 0);
    *npc = target;
    w->attack_cd = 0;
    w->combat_rng = 1u;
    CHECK(inq_world_set_skill(w, "stealth", 1));
    CHECK(inq_world_toggle_stealth(w));
    CHECK(inq_world_combat_attack_npc(w, 0u));
    CHECK(target.hp - npc->hp > baseline_damage);
    CHECK(!w->stealth_active && w->stealth_ticks == 0u);

    CHECK(inq_world_set_skill(w, "ambush", 16));
    CHECK(inq_world_set_skill(w, "stealth", 16));
    bool critical = false, instant_kill = false, melee_hidden = false, spell_hidden = false;
    for (uint64_t seed = 1u; seed <= 64u &&
         !(critical && instant_kill && melee_hidden && spell_hidden); ++seed) {
        *npc = target;
        w->attack_cd = 0;
        w->stamina = 100;
        w->combat_rng = seed;
        inq_world_break_stealth(w, false);
        CHECK(inq_world_toggle_stealth(w));
        w->log_count = 0u;
        CHECK(inq_world_combat_attack_npc(w, 0u));
        for (size_t line = 0u; line < w->log_count; ++line) {
            if (strcmp(w->log_lines[line], "Ambush critical hit!") == 0)
                critical = true;
            if (strcmp(w->log_lines[line], "Ambush! Instant kill!") == 0) {
                CHECK(npc->dead && npc->hp == 0);
                instant_kill = true;
            }
        }
        if (w->stealth_active) {
            CHECK_LOG("Remained hidden");
            melee_hidden = true;
        }

        inq_world_break_stealth(w, false);
        CHECK(inq_world_toggle_stealth(w));
        w->combat_rng = seed;
        w->mana = 200;
        w->log_count = 0u;
        CHECK(inq_world_cast_spell(w, 0u, npc->x, npc->y));
        if (w->stealth_active) {
            CHECK_LOG("Remained hidden");
            spell_hidden = true;
        }
    }
    CHECK(critical && instant_kill && melee_hidden && spell_hidden);
    inq_world_break_stealth(w, false);
    w->level_delta_count = 0u;

    /* Street theft, both kinds of loot, and the saved robbed marker. */
    w->npc_count = 2u;
    *npc = target;
    strcpy(npc->shop_items[0], "PocketItem");
    npc->shop_item_count = 1u;
    w->npcs[1] = (struct inq_world_npc){
        .id = "Neighbor", .map_index = 2u, .x = 56, .dir = 0u,
        .level = 1, .hp = 100, .max_hp = 100, .alignment = 1,
        .min_money = 7, .max_money = 13,
    };
    CHECK(!inq_world_can_pickpocket_npc(w, 0u));
    CHECK(inq_world_set_skill(w, "stealing", 50));
    for (size_t index = 0u; index < w->npc_count; ++index) {
        bool stolen = false;
        for (uint64_t seed = 1u; seed <= 64u && !stolen; ++seed) {
            w->stamina = 100;
            w->combat_rng = seed;
            w->reputation = 20;
            w->npcs[0].hostile = w->npcs[1].hostile = false;
            CHECK(inq_world_can_pickpocket_npc(w, index));
            stolen = inq_world_pickpocket_npc(w, index);
        }
        CHECK(stolen);
    }
    CHECK(w->inventory_count == 1u && w->inventory[0].count == 1u);
    CHECK(strcmp(w->inventory[0].item_id, "PocketItem") == 0);
    CHECK(w->gold >= w->npcs[1].min_money && w->gold <= w->npcs[1].max_money);
    w->log_count = 0u;
    CHECK(!inq_world_pickpocket_npc(w, 0u));
    CHECK_LOG("Nothing to steal");
    CHECK(inq_world_save_capture(w, &save));
    bool robbed_marker = false;
    for (size_t i = 0u; i < w->script_flag_count; ++i) {
        struct inq_world_script_var *flag = &w->script_flags[i];
        if (strcmp(flag->scope, "$pk:testarea") == 0 && strcmp(flag->name, "n1") == 0) {
            CHECK(flag->value == 1);
            flag->value = 0;
            robbed_marker = true;
        }
    }
    CHECK(robbed_marker);
    CHECK(inq_world_save_restore(w, &save, 800u, 600u));
    w->log_count = 0u;
    CHECK(!inq_world_pickpocket_npc(w, 0u));
    CHECK_LOG("Nothing to steal");
    inq_world_save_free(&save);

    npc->map_index = 3u;
    npc->skill_perception = 50u;
    CHECK(inq_world_set_skill(w, "stealing", 1));
    CHECK(inq_world_save_capture(w, &save));
    bool unnoticed = false, discovered = false;
    for (uint64_t seed = 1u; seed <= 64u && !(unnoticed && discovered); ++seed) {
        CHECK(inq_world_save_restore(w, &save, 800u, 600u));
        w->stamina = 100;
        w->combat_rng = seed;
        w->reputation = 20;
        CHECK(inq_world_toggle_stealth(w));
        w->log_count = 0u;
        if (inq_world_pickpocket_npc(w, 0u))
            continue;
        if (npc->hostile) {
            CHECK_LOG("Theft discovered");
            CHECK(!w->stealth_active && w->stealth_ticks == 0u);
            CHECK(w->reputation == 15 && w->npcs[1].hostile);
            discovered = true;
        } else {
            CHECK_LOG("Theft unsuccessful but not discovered");
            CHECK(w->reputation == 20 && !w->npcs[1].hostile);
            unnoticed = true;
        }
    }
    CHECK(unnoticed && discovered);
    inq_world_save_free(&save);
    inq_world_break_stealth(w, false);

    /* Shop theft preserves the condition of a worn copy sold to the merchant. */
    w->itm_db.items = calloc(1u, sizeof *w->itm_db.items);
    CHECK(w->itm_db.items);
    w->itm_db.count = 1u;
    w->has_itm_db = true;
    w->itm_db.items[0] = (struct inq_item_def){
        .name = "ShopSword", .type = 2u, .price = 100, .max_durability = 40,
    };
    w->npc_count = 1u;
    *npc = target;
    npc->shop_type_mask = 1u << 2;
    w->trade_npc_index = 0;
    CHECK(inq_world_add_inventory(w, "ShopSword", "ShopSword", 1u));
    const size_t sword_index = w->inventory_count - 1u;
    CHECK(inq_world_set_inv_durability(w, sword_index, 10));
    CHECK(inq_world_trade_sell(w, sword_index));
    const uint32_t stock = inq_world_trade_stock_qty(w, 0u);
    const int32_t shop_gold = w->gold;
    int32_t worn_durability = 0;
    CHECK(stock > 1u);
    CHECK(inq_world_trade_stock_condition(w, 0u, &worn_durability, NULL, NULL));
    CHECK(worn_durability == 10);

    CHECK(inq_world_set_skill(w, "stealing", 5));
    CHECK(!inq_world_trade_can_steal(w));
    w->log_count = 0u;
    CHECK(!inq_world_trade_steal(w, 0u));
    CHECK_LOG("Stealing skill too low");
    CHECK(inq_world_set_skill(w, "stealing", 50));
    CHECK(inq_world_trade_can_steal(w));
    CHECK(inq_world_save_capture(w, &save));
    bool shop_stolen = false;
    for (uint64_t seed = 1u; seed <= 64u && !shop_stolen; ++seed) {
        CHECK(inq_world_save_restore(w, &save, 800u, 600u));
        w->trade_npc_index = 0;
        w->stamina = 100;
        w->combat_rng = seed;
        shop_stolen = inq_world_trade_steal(w, 0u);
    }
    CHECK(shop_stolen);
    CHECK(w->inventory_count == sword_index + 1u);
    CHECK(strcmp(w->inventory[sword_index].item_id, "ShopSword") == 0);
    CHECK(inq_world_inv_next_worn_durability(&w->inventory[sword_index]) == 10);
    CHECK(inq_world_trade_stock_qty(w, 0u) == stock - 1u && w->gold == shop_gold);
    inq_world_save_free(&save);

    npc->skill_perception = 50u;
    CHECK(inq_world_set_skill(w, "stealing", 6));
    CHECK(inq_world_trade_can_steal(w));
    CHECK(inq_world_save_capture(w, &save));
    discovered = false;
    for (uint64_t seed = 1u; seed <= 64u && !discovered; ++seed) {
        CHECK(inq_world_save_restore(w, &save, 800u, 600u));
        w->trade_npc_index = 0;
        w->stamina = 100;
        w->combat_rng = seed;
        w->reputation = 20;
        w->log_count = 0u;
        CHECK(inq_world_trade_can_steal(w));
        if (!inq_world_trade_steal(w, 0u) && npc->hostile) {
            CHECK_LOG("Theft discovered");
            CHECK(w->trade_npc_index == -1 && w->reputation == 10);
            discovered = true;
        }
    }
    CHECK(discovered);

    if (gd && gd[0]) {
        gw = calloc(1u, sizeof *gw);
        CHECK(gw);
        CHECK(inq_world_init(gw, gd, "hillbrandt", false, 0, 0, 800u, 600u));
        CHECK(gw->npc_count > 0u);
        for (size_t i = 0u; i < gw->npc_count; ++i)
            CHECK(gw->npcs[i].vis_angle > 0);
        for (size_t i = 0u; i < sizeof ui_keys / sizeof ui_keys[0]; ++i) {
            const char *value = inq_world_ui_text(gw, ui_keys[i], NULL);
            CHECK(value && value[0]);
        }
    }

    result = 0;
cleanup:
    inq_world_save_free(&save);
    inq_world_destroy(gw);
    free(gw);
    inq_world_destroy(w);
    free(w);
#undef CHECK_LOG
    return result;
}

static int test_world_7b5_party_companions_summons(void)
{
    const char *gd = getenv("INQ_GAMEDATA");
    struct inq_world *w = calloc(1u, sizeof *w);
    struct inq_world *w2 = NULL;
    struct inq_world *gw = NULL;
    struct inq_world_save save = {0};
    struct inq_world_save decoded = {0};
    uint8_t *buf = NULL;
    size_t buf_len = 0u;
    int result = 1;

#define CHECK_LOG(message)                                                       \
    do {                                                                         \
        bool found = false;                                                      \
        for (size_t line = 0u; line < w->log_count; ++line)                        \
            found |= strstr(w->log_lines[line], (message)) != NULL;               \
        if (!found) {                                                            \
            fprintf(stderr, "%s:%d: missing log message: %s\n",                  \
                    __FILE__, __LINE__, (message));                               \
            goto cleanup;                                                        \
        }                                                                        \
    } while (0)

    CHECK(w);
    strcpy(w->level_name, "testarea");
    strcpy(w->player_name, "Test Paladin");
    w->active_npc_index = w->trade_npc_index = w->container_obj_index = w->pending_index = -1;
    w->world_max_x = w->world_max_y = 512;
    w->hp = w->max_hp = 200;
    w->stamina = w->max_stamina = 100;
    w->mana = w->max_mana = 200;
    w->level = 1;
    w->difficulty = 1u;
    w->combat_rng = 1u;

    const size_t idx_a = 2u, idx_b = 3u;
    w->npc_count = 4u;
    struct inq_world_npc *ally = &w->npcs[0];
    struct inq_world_npc *enemy_a = &w->npcs[idx_a];
    struct inq_world_npc *enemy_b = &w->npcs[idx_b];
    *ally = (struct inq_world_npc){
        .id = "Ally", .map_index = 1u, .chr_index = -1,
        .level = 1, .hp = 100, .max_hp = 100,
        .attack_min = 6, .attack_max = 10, .vis_range = 320,
    };
    w->npcs[1] = (struct inq_world_npc){
        .id = "TempAlly", .map_index = 2u, .chr_index = -1, .hp = 100, .max_hp = 100,
    };
    CHECK(inq_world_party_join_npc(w, 0u));
    CHECK(inq_world_is_party_member(w, 0u));
    CHECK(inq_world_npc_is_companion(w, 0u));
    CHECK(inq_world_party_count(w) == 1u);
    CHECK(inq_world_party_is_gathered(w, 320));
    CHECK_LOG("Ally has joined your party.");
    CHECK(inq_world_party_join_npc(w, 1u));
    CHECK(inq_world_companion_joined(w, "TempAlly"));
    CHECK(inq_world_party_unjoin_npc(w, "TempAlly"));
    CHECK(!inq_world_companion_joined(w, "TempAlly"));

    *enemy_a = (struct inq_world_npc){
        .id = "EnemyA", .map_index = 3u, .chr_index = -1, .x = 20,
        .hostile = true, .hp = 200, .max_hp = 200, .attack_cd = 100u,
    };
    *enemy_b = (struct inq_world_npc){
        .id = "EnemyB", .map_index = 4u, .chr_index = -1, .x = 450,
        .hostile = true, .hp = 200, .max_hp = 200, .attack_cd = 100u,
    };
    ally->x = 120;
    struct inq_input_cmd cmd = {.kind = INQ_CMD_PARTY_FOLLOW};
    CHECK(inq_world_apply_cmd(w, &cmd, 800u, 600u));
    CHECK(w->party_stance == INQ_PARTY_STANCE_HOLD_WEAPONS);
    for (unsigned tick = 0u; tick < 6u; ++tick)
        inq_world_combat_tick(w);
    CHECK(ally->x >= w->player_x && ally->x < 120);
    CHECK(enemy_a->hp == 200);

    cmd.kind = INQ_CMD_PARTY_GUARD;
    CHECK(inq_world_apply_cmd(w, &cmd, 800u, 600u));
    CHECK(w->party_stance == INQ_PARTY_STANCE_STAY_HERE);
    CHECK(ally->has_stay_anchor);
    const int32_t stay_x = ally->stay_x, stay_y = ally->stay_y;
    enemy_a->x = stay_x + 200;
    for (unsigned tick = 0u; tick < 6u; ++tick)
        inq_world_combat_tick(w);
    CHECK(ally->x == stay_x && ally->y == stay_y && enemy_a->hp == 200);

    enemy_a->x = ally->x + 12;
    enemy_b->x = ally->x + 48;
    cmd.kind = INQ_CMD_PARTY_HOLD;
    cmd.x = enemy_b->x - w->cam_x;
    cmd.y = enemy_b->y - w->cam_y;
    CHECK(inq_world_apply_cmd(w, &cmd, 800u, 600u));
    CHECK(w->party_stance == INQ_PARTY_STANCE_ATTACK_TARGET);
    CHECK(w->has_party_target && w->party_target_npc == (int32_t)idx_b);
    inq_world_combat_tick(w);
    CHECK(enemy_b->hp < 200 && enemy_a->hp == 200);

    enemy_a->x = 20;
    enemy_a->x_q16 = (int64_t)enemy_a->x * 65536;
    enemy_b->x = ally->x + 12;
    const int32_t enemy_b_hp = enemy_b->hp;
    cmd.kind = INQ_CMD_PARTY_HELP;
    CHECK(inq_world_apply_cmd(w, &cmd, 800u, 600u));
    CHECK(w->party_stance == INQ_PARTY_STANCE_HELP_ME);
    for (unsigned tick = 0u; tick < 30u && enemy_a->hp == 200; ++tick)
        inq_world_combat_tick(w);
    CHECK(enemy_a->hp < 200 && enemy_b->hp == enemy_b_hp);

    enemy_a->hp = 1;
    enemy_b->x = 450;
    cmd.kind = INQ_CMD_PARTY_ATTACK;
    CHECK(inq_world_apply_cmd(w, &cmd, 800u, 600u));
    CHECK(w->party_stance == INQ_PARTY_STANCE_CHARGE);
    for (unsigned tick = 0u; tick < 30u && !enemy_a->dead; ++tick)
        inq_world_combat_tick(w);
    CHECK(enemy_a->dead && enemy_a->hp == 0);
    CHECK(inq_world_combat_npc_is_dead_delta(w, enemy_a->map_index));

    enemy_b->hostile = false;
    CHECK(inq_world_add_inventory(w, "LektvarZivota", "LektvarZivota", 1u));
    CHECK(inq_world_set_inv_unidentified(w, 0u, true));
    ally->hp = 20;
    cmd.kind = INQ_CMD_IDENTIFY;
    CHECK(inq_world_apply_cmd(w, &cmd, 800u, 600u));
    CHECK(!inq_world_party_auto_potion(w));
    CHECK(inq_world_apply_cmd(w, &cmd, 800u, 600u));
    CHECK(inq_world_party_auto_potion(w));
    inq_world_combat_tick(w);
    CHECK(ally->hp == 20 && w->inventory_count == 1u && w->inventory[0].count == 1u);
    CHECK(inq_world_inv_unidentified_count(&w->inventory[0]) == 1u);

    CHECK(inq_world_add_inventory(w, "Pot_Hea_k1", "Pot_Hea_k1", 2u));
    CHECK(inq_world_apply_cmd(w, &cmd, 800u, 600u));
    CHECK(w->party_forbid_potion);
    inq_world_combat_tick(w);
    CHECK(ally->hp == 20 && w->inventory_count == 2u && w->inventory[1].count == 2u);
    CHECK(inq_world_apply_cmd(w, &cmd, 800u, 600u));
    CHECK(inq_world_party_auto_potion(w));
    inq_world_combat_tick(w);
    CHECK(ally->hp > 20 && ally->potion_cd == 60u);
    CHECK(w->inventory_count == 2u && w->inventory[0].count == 1u);
    CHECK(strcmp(w->inventory[1].item_id, "Pot_Hea_k1") == 0 && w->inventory[1].count == 1u);
    ally->hp = 20;
    inq_world_combat_tick(w);
    CHECK(ally->hp == 20 && ally->potion_cd == 59u && w->inventory[1].count == 1u);
    CHECK(inq_world_apply_cmd(w, &cmd, 800u, 600u));
    CHECK(w->party_forbid_potion);
    for (unsigned tick = 0u; tick < 59u; ++tick)
        inq_world_combat_tick(w);
    CHECK(ally->potion_cd == 0u);

    /* Place the hounds in range while Ally guards a distant anchor. */
    ally->x = 240;
    ally->x_q16 = (int64_t)ally->x * 65536;
    cmd.kind = INQ_CMD_PARTY_GUARD;
    CHECK(inq_world_apply_cmd(w, &cmd, 800u, 600u));
    w->mana = 200;
    w->intel = 20;
    CHECK(!inq_world_spell_is_available(w, 17u));
    CHECK(!inq_world_spell_is_available(w, 49u));
    CHECK(inq_world_spell_is_available(w, 43u));
    cmd = (struct inq_input_cmd){.kind = INQ_CMD_HOTBAR_SLOT, .param = 9u};
    CHECK(inq_world_apply_cmd(w, &cmd, 800u, 600u));
    CHECK(w->hotbar_slot == 9u);
    cmd = (struct inq_input_cmd){
        .kind = INQ_CMD_SECONDARY_ACTION, .param = 1u,
        .x = 60 - w->cam_x, .y = -w->cam_y,
    };
    CHECK(!inq_world_apply_cmd(w, &cmd, 800u, 600u));
    CHECK(inq_world_summon_count(w) == 0u && w->mana == 200);
    CHECK(!inq_world_cast_spell_by_id(w, 17u, 60, 0) && w->mana == 200);
    CHECK(!inq_world_cast_spell_by_id(w, 49u, 60, 0) && w->mana == 200);

    w->player_class = INQ_CLASS_THIEF;
    CHECK(inq_world_spell_is_available(w, 17u));
    CHECK(!inq_world_spell_is_available(w, 49u));
    CHECK(!inq_world_cast_spell_by_id(w, 49u, 60, 0));
    struct inq_world_object blocker = { .kind = INQ_OBJ_DOOR, .x = 30, .y = 0, .opened = false };
    w->objects = &blocker;
    w->object_count = 1u;
    const bool blocked_cast = inq_world_cast_spell_by_id(w, 17u, 60, 0);
    w->objects = NULL;
    w->object_count = 0u;
    CHECK(!blocked_cast && inq_world_summon_count(w) == 0u &&
          w->mana == 200 && w->party_spell_cd == 0u);
    const size_t first_summon = w->npc_count;
    CHECK(inq_world_apply_cmd(w, &cmd, 800u, 600u));
    CHECK(w->party_spell_cd == 30u);
    CHECK(!inq_world_cast_spell_by_id(w, 17u, 60, 0) && inq_world_summon_count(w) == 2u);
    CHECK(inq_world_summon_count(w) == 2u);
    CHECK(w->npc_count == first_summon + 2u);
    CHECK(strcmp(w->npcs[first_summon].id, "PekelnyPes") == 0);
    CHECK(strcmp(w->npcs[first_summon + 1u].id, "PekelnyPes") == 0);
    w->selected_spell = 0u;
    w->hotbar_slot = 0u;
    for (unsigned t = 0u; t < 30u; ++t) inq_world_combat_tick(w);
    CHECK(w->party_spell_cd == 0u);
    CHECK(inq_world_cast_spell_by_id(w, 17u, 60, 0));
    CHECK(w->party_spell_cd == 30u);
    CHECK(inq_world_summon_count(w) == INQ_WORLD_MAX_SUMMONS);
    for (unsigned t = 0u; t < 30u; ++t) inq_world_combat_tick(w);
    CHECK(w->party_spell_cd == 0u);
    for (unsigned cast = 3u; cast <= 5u; ++cast)
        CHECK(!inq_world_cast_spell_by_id(w, 17u, 60, 0));
    CHECK(inq_world_summon_count(w) == INQ_WORLD_MAX_SUMMONS);
    for (size_t i = first_summon; i < w->npc_count; ++i) {
        CHECK(w->npcs[i].is_summon && !w->npcs[i].hostile && w->npcs[i].summon_ticks > 0u);
        CHECK(strcmp(w->npcs[i].id, "PekelnyPes") == 0);
    }
    enemy_b->x = 100;
    enemy_b->hostile = true;
    enemy_b->attack_cd = 10u;
    inq_world_combat_tick(w);
    CHECK(enemy_b->hp < enemy_b_hp);
    CHECK(ally->attack_cd == 0u);

    const size_t death_delta_count = w->level_delta_count;
    for (size_t i = first_summon; i < w->npc_count; ++i)
        w->npcs[i].summon_ticks = 1u;
    w->log_count = 0u;
    inq_world_combat_tick(w);
    CHECK(inq_world_summon_count(w) == 0u && w->npc_count == first_summon);
    CHECK(w->level_delta_count == death_delta_count);
    CHECK_LOG("vanished.");

    cmd.kind = INQ_CMD_PARTY_FOLLOW;
    CHECK(inq_world_apply_cmd(w, &cmd, 800u, 600u));
    ally->hp = 1;
    enemy_b->x = ally->x + 10;
    enemy_b->x_q16 = (int64_t)enemy_b->x * 65536;
    enemy_b->combat_state = INQ_NPC_IDLE;
    enemy_b->state_ticks = enemy_b->attack_cd = 0u;
    enemy_b->attack_min = enemy_b->attack_max = 6;
    w->log_count = 0u;
    inq_world_combat_tick(w);
    CHECK(ally->dead && ally->hp == 0);
    CHECK(inq_world_combat_npc_is_dead_delta(w, ally->map_index));
    CHECK_LOG("has been killed.");
    CHECK(!inq_world_cast_spell_by_id(w, 49u, ally->x, ally->y));
    CHECK(ally->dead);

    w->player_class = INQ_CLASS_PRIEST;
    CHECK(inq_world_spell_is_available(w, 17u) && inq_world_spell_is_available(w, 49u));
    const int32_t mana_before = w->mana;
    CHECK(!inq_world_cast_spell_by_id(w, 49u, ally->x, ally->y));
    CHECK(ally->dead && w->mana == mana_before && w->party_spell_cd == 0u &&
          inq_world_summon_count(w) == 0u);

    ally->x = 60;
    ally->x_q16 = 60 * 65536;
    ally->y = 0;
    ally->y_q16 = 0;
    struct inq_world_object rev_door = {.kind = INQ_OBJ_DOOR, .x = 30, .y = 0, .opened = false};
    w->objects = &rev_door;
    w->object_count = 1u;
    const bool rev_blocked = inq_world_cast_spell_by_id(w, 49u, ally->x, ally->y);
    w->objects = NULL;
    w->object_count = 0u;
    CHECK(!rev_blocked && ally->dead && w->mana == mana_before && w->party_spell_cd == 0u &&
          inq_world_summon_count(w) == 0u);

    CHECK(!w->npcs[1].dead && w->npcs[1].hp > 0);
    CHECK(inq_world_party_join_npc(w, 1u));
    w->npcs[1].x = 120;
    w->npcs[1].x_q16 = 120 * 65536;
    w->npcs[1].y = 0;
    w->npcs[1].y_q16 = 0;
    w->npcs[1].dead = true;
    w->npcs[1].hp = 0;
    w->npcs[1].combat_state = INQ_NPC_DEAD;
    w->npcs[1].moving = false;
    w->npcs[1].state_ticks = 0u;
    CHECK(inq_world_combat_record_death_delta(w, w->npcs[1].map_index));
    enemy_b->hostile = false;
    CHECK(inq_world_cast_spell_by_id(w, 49u, 120, 0));
    CHECK(!w->npcs[1].dead && !inq_world_combat_npc_is_dead_delta(w, w->npcs[1].map_index) &&
          ally->dead);
    CHECK(inq_world_party_unjoin_npc(w, "TempAlly"));
    w->mana = 200;
    for (unsigned t = 0u; t < 30u; ++t) inq_world_combat_tick(w);
    CHECK(w->party_spell_cd == 0u);

    cmd = (struct inq_input_cmd){.kind = INQ_CMD_HOTBAR_SLOT, .param = 9u};
    CHECK(inq_world_apply_cmd(w, &cmd, 800u, 600u));
    CHECK(w->hotbar_slot == 9u);
    cmd = (struct inq_input_cmd){
        .kind = INQ_CMD_SECONDARY_ACTION, .param = 1u,
        .x = ally->x - w->cam_x, .y = ally->y - w->cam_y,
    };
    CHECK(w->mana >= 32 && inq_world_apply_cmd(w, &cmd, 800u, 600u));
    CHECK(w->party_spell_cd == 30u);
    CHECK(!inq_world_cast_spell_by_id(w, 49u, 80, 0));
    CHECK(!ally->dead && ally->hp == ally->max_hp / 2);
    CHECK(!inq_world_combat_npc_is_dead_delta(w, ally->map_index));
    CHECK(w->hotbar_slot == 9u);
    inq_world_select_spell(w, 0u);
    CHECK(w->hotbar_slot == 0u && w->selected_spell == 0u);
    CHECK(inq_world_cast_spell(w, 0u, 60, 0));
    for (unsigned t = 0u; t < 30u; ++t) inq_world_combat_tick(w);
    CHECK(w->party_spell_cd == 0u);
    CHECK(inq_world_cast_spell_by_id(w, 49u, 160, 0));
    CHECK(w->party_spell_cd == 30u);
    CHECK(inq_world_summon_count(w) == 1u && w->npc_count == first_summon + 1u);
    const struct inq_world_npc *skeleton = &w->npcs[first_summon];
    CHECK(strcmp(skeleton->id, "skeleton") == 0);
    CHECK(skeleton->is_summon && !skeleton->hostile && skeleton->summon_ticks > 0u);

    cmd.kind = INQ_CMD_PARTY_GUARD;
    CHECK(inq_world_apply_cmd(w, &cmd, 800u, 600u));
    CHECK(ally->has_stay_anchor && w->party_forbid_potion);
    w2 = calloc(1u, sizeof *w2);
    CHECK(w2);
    strcpy(w2->level_name, w->level_name);
    w2->world_max_x = w->world_max_x;
    w2->world_max_y = w->world_max_y;
    ally->potion_cd = 17u;
    CHECK(inq_world_save_capture(w, &save));
    CHECK(inq_world_save_encode(&save, NULL, &buf, &buf_len));
    CHECK(buf && inq_world_save_decode(buf, buf_len, INQ_SAVE_MODE_CLASSIC, &decoded, NULL));
    CHECK(inq_world_save_restore(w2, &decoded, 800u, 600u));
    CHECK(w2->party_stance == INQ_PARTY_STANCE_STAY_HERE && w2->party_forbid_potion);
    CHECK(w2->party_spell_cd == 30u);
    CHECK(inq_world_party_count(w2) == 2u && inq_world_summon_count(w2) == 1u);
    CHECK(w2->npc_count == w->npc_count && inq_world_npc_is_companion(w2, 0u));
    CHECK(strcmp(w2->npcs[0].id, "Ally") == 0 && !w2->npcs[0].dead);
    CHECK(w2->npcs[0].potion_cd == 17u);
    CHECK(w2->npcs[0].has_stay_anchor && w2->npcs[0].stay_x == ally->stay_x);
    CHECK(w2->npcs[0].stay_y == ally->stay_y);
    CHECK(w2->npcs[first_summon].is_summon);
    CHECK(w2->npcs[first_summon].summon_ticks == skeleton->summon_ticks);
    CHECK(inq_world_combat_hash(w2) == inq_world_combat_hash(w));

    cmd.kind = INQ_CMD_PARTY_FOLLOW;
    CHECK(inq_world_apply_cmd(w, &cmd, 800u, 600u));
    CHECK(!ally->has_stay_anchor && ally->stay_x == 0 && ally->stay_y == 0);
    inq_world_save_free(&save);
    inq_world_save_free(&decoded);
    free(buf);
    buf = NULL;
    CHECK(inq_world_save_capture(w, &save));
    CHECK(inq_world_save_encode(&save, NULL, &buf, &buf_len));
    CHECK(buf && inq_world_save_decode(buf, buf_len, INQ_SAVE_MODE_CLASSIC, &decoded, NULL));
    CHECK(inq_world_save_restore(w2, &decoded, 800u, 600u));
    CHECK(inq_world_combat_hash(w2) == inq_world_combat_hash(w));

    const size_t script_idx = w->npc_count++;
    CHECK(script_idx < INQ_WORLD_MAX_NPCS);
    w->npcs[script_idx] = (struct inq_world_npc){
        .id = "ScriptAlly", .map_index = SIZE_MAX, .chr_index = -1,
        .x = 250, .y = 0, .x_q16 = 250 * INT64_C(65536), .y_q16 = 0,
        .level = 1, .hp = 1, .max_hp = 20, .attack_min = 2, .attack_max = 4,
        .vis_range = 320, .combat_state = INQ_NPC_IDLE,
    };
    CHECK(inq_world_party_join_npc(w, script_idx));
    CHECK(w->npcs[script_idx].map_index >= INQ_WORLD_COMPANION_MAP_INDEX_BASE &&
          w->npcs[script_idx].map_index < INQ_FMT_MAP_MAX_RECORDS);
    enemy_b->dead = false;
    enemy_b->hp = enemy_b->max_hp = 200;
    enemy_b->x = 260;
    enemy_b->y = 0;
    enemy_b->x_q16 = 260 * INT64_C(65536);
    enemy_b->y_q16 = 0;
    enemy_b->vis_range = 320;
    enemy_b->attack_cd = 0u;
    enemy_b->state_ticks = 0u;
    enemy_b->combat_state = INQ_NPC_IDLE;
    enemy_b->attack_min = enemy_b->attack_max = 6;
    enemy_b->hostile = true;
    inq_world_combat_tick(w);
    CHECK(w->npcs[script_idx].dead && w->npcs[script_idx].hp == 0 &&
          inq_world_combat_npc_is_dead_delta(w, w->npcs[script_idx].map_index));
    inq_world_save_free(&save);
    inq_world_save_free(&decoded);
    free(buf);
    buf = NULL;
    CHECK(inq_world_save_capture(w, &save));
    CHECK(inq_world_save_encode(&save, NULL, &buf, &buf_len));
    CHECK(buf && inq_world_save_decode(buf, buf_len, INQ_SAVE_MODE_CLASSIC, &decoded, NULL));
    CHECK(inq_world_save_restore(w2, &decoded, 800u, 600u));
    CHECK(w2->npcs[script_idx].dead &&
          w2->npcs[script_idx].map_index == w->npcs[script_idx].map_index);

    w->npcs[script_idx].dead = false;
    w->npcs[script_idx].hp = 1;
    w->npcs[script_idx].combat_state = INQ_NPC_IDLE;
    w->npcs[script_idx].state_ticks = 0u;
    w->npcs[script_idx].map_index = SIZE_MAX;
    enemy_b->attack_cd = 0u;
    enemy_b->state_ticks = 0u;
    enemy_b->combat_state = INQ_NPC_IDLE;
    const size_t prev_deltas = w->level_delta_count;
    inq_world_combat_tick(w);
    CHECK(w->npcs[script_idx].dead && w->npcs[script_idx].hp == 0 &&
          w->level_delta_count == prev_deltas);

    CHECK(!w->npcs[0].is_synthetic && w->npcs[first_summon].is_synthetic);
    w->level_map.npc_count = INQ_WORLD_COMPANION_MAP_INDEX_BASE + 2u;
    const size_t nb_idx = w->npc_count++;
    CHECK(nb_idx < INQ_WORLD_MAX_NPCS);
    w->npcs[nb_idx] = (struct inq_world_npc){
        .id = "NativeBoundAlly", .map_index = SIZE_MAX, .chr_index = -1,
        .level = 1, .hp = 20, .max_hp = 20, .combat_state = INQ_NPC_IDLE,
    };
    const bool nb_joined = inq_world_party_join_npc(w, nb_idx);
    w->level_map.npc_count = 0u;
    CHECK(nb_joined &&
          w->npcs[nb_idx].map_index >= INQ_WORLD_COMPANION_MAP_INDEX_BASE + 2u &&
          w->npcs[nb_idx].map_index < INQ_WORLD_SUMMON_MAP_INDEX_BASE);

    if (gd && gd[0]) {
        inq_world_save_free(&save);
        inq_world_save_free(&decoded);
        free(buf);
        buf = NULL;
        gw = calloc(1u, sizeof *gw);
        CHECK(gw);
        CHECK(inq_world_init_ex(gw, gd, &(struct inq_world_create_opts){
            .level_name = "hillbrandt", .player_class = INQ_CLASS_PRIEST,
        }, 800u, 600u));
        size_t companions[9];
        char companion_ids[9][sizeof gw->npcs[0].id];
        char companion_lower[9][sizeof gw->npcs[0].id];
        size_t count = 0u;
        for (size_t i = 0u; i < gw->npc_count && count < 9u; ++i) {
            const struct inq_world_npc *npc = &gw->npcs[i];
            if (npc->dead || npc->chr_index < 0 || npc->map_index == SIZE_MAX || !npc->id[0])
                continue;
            strcpy(companion_lower[count], npc->id);
            for (char *c = companion_lower[count]; *c; ++c) {
                if (*c >= 'A' && *c <= 'Z')
                    *c = (char)(*c + ('a' - 'A'));
            }
            size_t j = 0u;
            while (j < count && strcmp(companion_lower[j], companion_lower[count]) != 0)
                ++j;
            if (j == count) {
                strcpy(companion_ids[count], npc->id);
                companions[count++] = i;
            }
        }
        CHECK(count == 9u);
        for (size_t i = 0u; i < count; ++i)
            CHECK(inq_world_party_join_npc(gw, companions[i]));
        gw->npcs[companions[0]].hp = 19;
        gw->npcs[companions[0]].potion_cd = 42u;
        gw->npcs[companions[8]].hp = 17;
        gw->npcs[companions[8]].potion_cd = 42u;

        gw->mana = 200;
        const size_t hill_hound = gw->npc_count;
        CHECK(inq_world_cast_spell_by_id(gw, 17u, gw->player_x + 40, gw->player_y));
        CHECK(gw->party_spell_cd == 30u);
        CHECK(hill_hound < gw->npc_count && gw->npcs[hill_hound].is_summon);
        CHECK(strcmp(gw->npcs[hill_hound].id, "PekelnyPes") == 0);
        CHECK(gw->npcs[hill_hound].chr_index >= 0);
        gw->npcs[hill_hound].hp = 7;
        int32_t second_hound = inq_world_summon_ally(gw, "PekelnyPes", gw->player_x + 64, gw->player_y, 600u);
        CHECK(second_hound > (int32_t)hill_hound);
        CHECK(gw->npcs[hill_hound].hp == 7 && !gw->npcs[hill_hound].hostile);
        CHECK(gw->npcs[hill_hound].exp_gain == 0 && gw->npcs[hill_hound].min_money == 0 && gw->npcs[hill_hound].max_money == 0);
        CHECK(gw->npcs[second_hound].is_summon && !gw->npcs[second_hound].hostile && gw->npcs[second_hound].chr_index >= 0);
        CHECK(gw->npcs[second_hound].hp == gw->npcs[second_hound].max_hp && gw->npcs[second_hound].hp > 7);
        CHECK(inq_world_change_level(gw, "muc1", true, 385, 285, 800u, 600u));
        CHECK(inq_world_summon_count(gw) == 0u);
        const size_t carried_party_count = inq_world_party_count(gw);
        CHECK(carried_party_count >= 9u);
        size_t ci = SIZE_MAX, ninth = SIZE_MAX;
        for (size_t i = 0u; i < gw->npc_count; ++i) {
            if (!inq_world_npc_is_companion(gw, i))
                continue;
            if (strcmp(gw->npcs[i].id, companion_ids[0]) == 0)
                ci = i;
            if (strcmp(gw->npcs[i].id, companion_ids[8]) == 0)
                ninth = i;
        }
        CHECK(ci < gw->npc_count && gw->npcs[ci].chr_index >= 0 &&
              gw->npcs[ci].hp == 19 && gw->npcs[ci].potion_cd == 42u);
        CHECK(gw->party_spell_cd == 30u);
        CHECK(!inq_world_cast_spell_by_id(gw, 17u, gw->player_x + 40, gw->player_y));
        for (unsigned t = 0u; t < 30u; ++t) inq_world_combat_tick(gw);
        CHECK(gw->party_spell_cd == 0u);
        const uint16_t saved_pcd = gw->npcs[ci].potion_cd;
        CHECK(saved_pcd == 12u);
        CHECK(ninth < gw->npc_count && gw->npcs[ninth].chr_index >= 0 && gw->npcs[ninth].hp == 17);
        const size_t companion_map_index = gw->npcs[ci].map_index;
        CHECK(companion_map_index >= INQ_WORLD_COMPANION_MAP_INDEX_BASE);
        char companion_id[sizeof gw->npcs[0].id];
        strcpy(companion_id, gw->npcs[ci].id);

        gw->mana = 200;
        const size_t muc_hound = gw->npc_count;
        CHECK(inq_world_cast_spell_by_id(gw, 17u, gw->player_x + 40, gw->player_y));
        CHECK(gw->party_spell_cd == 30u);
        CHECK(muc_hound < gw->npc_count && gw->npcs[muc_hound].is_summon);
        const size_t summon_count = inq_world_summon_count(gw);
        const uint16_t summon_ticks = gw->npcs[muc_hound].summon_ticks;
        const size_t summon_map_index = gw->npcs[muc_hound].map_index;
        CHECK(summon_count > 0u && summon_ticks > 0u);
        if (gw->mana > gw->max_mana)
            gw->mana = gw->max_mana;
        CHECK(inq_world_save_capture(gw, &save));
        CHECK(inq_world_save_encode(&save, NULL, &buf, &buf_len));
        CHECK(buf && inq_world_save_decode(buf, buf_len, INQ_SAVE_MODE_CLASSIC, &decoded, NULL));
        CHECK(inq_world_save_restore(gw, &decoded, 800u, 600u));
        CHECK(gw->party_spell_cd == 30u);
        CHECK(strcmp(gw->level_name, "muc1") == 0);
        CHECK(inq_world_summon_count(gw) == summon_count);
        CHECK(inq_world_party_count(gw) == carried_party_count + summon_count);
        bool companion_restored = false, summon_restored = false;
        for (size_t i = 0u; i < gw->npc_count; ++i) {
            const struct inq_world_npc *npc = &gw->npcs[i];
            if (npc->map_index == companion_map_index) {
                companion_restored = inq_world_npc_is_companion(gw, i) &&
                    strcmp(npc->id, companion_id) == 0 && npc->chr_index >= 0 && !npc->dead &&
                    npc->hp == 19 && npc->potion_cd == saved_pcd;
            }
            if (npc->map_index == summon_map_index) {
                summon_restored = npc->is_summon && !npc->hostile && !npc->dead &&
                    strcmp(npc->id, "PekelnyPes") == 0 && npc->chr_index >= 0 &&
                    npc->summon_ticks == summon_ticks;
            }
        }
        CHECK(companion_restored && summon_restored);

        ci = 0u;
        while (ci < gw->npc_count && gw->npcs[ci].map_index != companion_map_index)
            ++ci;
        CHECK(ci < gw->npc_count);
        gw->npcs[ci].dead = true;
        gw->npcs[ci].hp = 0;
        gw->npcs[ci].combat_state = INQ_NPC_DEAD;
        gw->npcs[ci].moving = false;
        gw->npcs[ci].state_ticks = 0u;
        CHECK(inq_world_combat_record_death_delta(gw, companion_map_index));

        CHECK(inq_world_change_level(gw, "hillbrandt", false, 0, 0, 800u, 600u));
        size_t native_ci = 0u;
        while (native_ci < gw->npc_count && strcmp(gw->npcs[native_ci].id, companion_id) != 0)
            ++native_ci;
        CHECK(native_ci < gw->npc_count);
        CHECK(gw->npcs[native_ci].dead);
        CHECK(!inq_world_companion_joined(gw, companion_id));
        CHECK(!inq_world_npc_is_companion(gw, native_ci));
        CHECK(inq_world_npc_is_fallen_companion(gw, native_ci));
        CHECK(inq_world_combat_npc_is_dead_delta(gw, gw->npcs[native_ci].map_index));

        ninth = 0u;
        while (ninth < gw->npc_count && strcmp(gw->npcs[ninth].id, companion_ids[8]) != 0)
            ++ninth;
        CHECK(ninth < gw->npc_count);
        CHECK(!gw->npcs[ninth].dead && inq_world_npc_is_companion(gw, ninth));

        if (gw->mana > gw->max_mana)
            gw->mana = gw->max_mana;
        inq_world_save_free(&save);
        inq_world_save_free(&decoded);
        free(buf);
        buf = NULL;
        CHECK(inq_world_save_capture(gw, &save));
        CHECK(inq_world_save_encode(&save, NULL, &buf, &buf_len));
        CHECK(buf && inq_world_save_decode(buf, buf_len, INQ_SAVE_MODE_CLASSIC, &decoded, NULL));
        CHECK(inq_world_save_restore(gw, &decoded, 800u, 600u));

        CHECK(inq_world_change_level(gw, "muc1", true, 385, 285, 800u, 600u));
        CHECK(!inq_world_combat_npc_is_dead_delta(gw, companion_map_index));
        size_t recreated_ci = SIZE_MAX;
        ninth = SIZE_MAX;
        for (size_t i = 0u; i < gw->npc_count; ++i) {
            const struct inq_world_npc *npc = &gw->npcs[i];
            CHECK(!(strcmp(npc->id, companion_id) == 0 && !npc->dead));
            if (strcmp(npc->id, companion_id) == 0)
                recreated_ci = i;
            if (inq_world_npc_is_companion(gw, i) && strcmp(npc->id, companion_ids[8]) == 0)
                ninth = i;
        }
        CHECK(recreated_ci < gw->npc_count);
        CHECK(gw->npcs[recreated_ci].dead);
        CHECK(inq_world_npc_is_fallen_companion(gw, recreated_ci));
        CHECK(inq_world_combat_npc_is_dead_delta(gw, gw->npcs[recreated_ci].map_index));
        CHECK(ninth < gw->npc_count && !gw->npcs[ninth].dead && gw->npcs[ninth].hp == 17);

        CHECK(inq_world_change_level(gw, "hillbrandt", false, 0, 0, 800u, 600u));
        CHECK(inq_world_combat_record_death_delta(gw, INQ_WORLD_COMPANION_MAP_INDEX_BASE));
        CHECK(gw->level_delta_count > 0u);
        struct inq_world_level_delta *delta = &gw->level_deltas[gw->level_delta_count - 1u];
        CHECK(delta->kind == 4u && delta->map_index == INQ_WORLD_COMPANION_MAP_INDEX_BASE);
        strcpy(delta->level_name, "muc1");
        CHECK(inq_world_change_level(gw, "muc1", true, 385, 285, 800u, 600u));
        CHECK(inq_world_combat_npc_is_dead_delta(gw, INQ_WORLD_COMPANION_MAP_INDEX_BASE));
        ninth = SIZE_MAX;
        for (size_t i = 0u; i < gw->npc_count; ++i) {
            if (!inq_world_npc_is_companion(gw, i))
                continue;
            CHECK(gw->npcs[i].map_index != INQ_WORLD_COMPANION_MAP_INDEX_BASE);
            if (strcmp(gw->npcs[i].id, companion_ids[8]) == 0)
                ninth = i;
        }
        CHECK(ninth < gw->npc_count && !gw->npcs[ninth].dead);

        inq_world_save_free(&save);
        inq_world_save_free(&decoded);
        free(buf);
        buf = NULL;
        CHECK(inq_world_save_capture(gw, &save));
        CHECK(inq_world_save_encode(&save, NULL, &buf, &buf_len));
        CHECK(buf && inq_world_save_decode(buf, buf_len, INQ_SAVE_MODE_CLASSIC, &decoded, NULL));
        CHECK(inq_world_save_restore(gw, &decoded, 800u, 600u));

        CHECK(inq_world_change_level(gw, "hillbrandt", false, 0, 0, 800u, 600u));
        native_ci = 0u;
        while (native_ci < gw->npc_count && strcmp(gw->npcs[native_ci].id, companion_id) != 0)
            ++native_ci;
        CHECK(native_ci < gw->npc_count);
        CHECK(gw->npcs[native_ci].dead);
        const size_t native_mi = gw->npcs[native_ci].map_index;
        const int32_t expected_hp = gw->npcs[native_ci].max_hp > 1 ? gw->npcs[native_ci].max_hp / 2 : 1;
        gw->mana = 200;
        for (unsigned t = 0u; t < 30u; ++t) inq_world_combat_tick(gw);
        CHECK(gw->party_spell_cd == 0u);
        gw->player_x = gw->npcs[native_ci].x;
        gw->player_y = gw->npcs[native_ci].y;
        gw->player_x_q16 = gw->npcs[native_ci].x_q16;
        gw->player_y_q16 = gw->npcs[native_ci].y_q16;
        CHECK(inq_world_cast_spell_by_id(gw, 49u, gw->npcs[native_ci].x, gw->npcs[native_ci].y));
        CHECK(gw->party_spell_cd == 30u);
        CHECK(!gw->npcs[native_ci].dead && gw->npcs[native_ci].hp == expected_hp);
        CHECK(!inq_world_combat_npc_is_dead_delta(gw, native_mi));
        CHECK(inq_world_companion_joined(gw, companion_id));

        CHECK(inq_world_change_level(gw, "muc1", true, 385, 285, 800u, 600u));
        CHECK(gw->npc_count < INQ_WORLD_MAX_NPCS);
        const size_t synth_idx = gw->npc_count++;
        gw->npcs[synth_idx] = (struct inq_world_npc){
            .id = "PekelnyPes",
            .vis_name = "PekelnyPes",
            .x = gw->player_x,
            .y = gw->player_y,
            .x_q16 = (int64_t)gw->player_x * 65536,
            .y_q16 = (int64_t)gw->player_y * 65536,
            .dir = 6u,
            .chr_index = -1,
            .map_index = SIZE_MAX,
            .is_synthetic = true,
            .level = 1,
            .max_hp = 40,
            .hp = 1,
            .vis_range = 320,
            .combat_state = INQ_NPC_IDLE,
        };
        CHECK(inq_world_party_join_npc(gw, synth_idx));
        const size_t synth_mi = gw->npcs[synth_idx].map_index;
        const int32_t synth_x = gw->npcs[synth_idx].x;
        const int32_t synth_y = gw->npcs[synth_idx].y;
        CHECK(synth_mi >= INQ_WORLD_COMPANION_MAP_INDEX_BASE && synth_mi < INQ_FMT_MAP_MAX_RECORDS);
        CHECK(gw->npcs[synth_idx].is_synthetic);
        CHECK(inq_world_companion_joined(gw, "PekelnyPes"));

        gw->npcs[synth_idx].dead = true;
        gw->npcs[synth_idx].hp = 0;
        gw->npcs[synth_idx].combat_state = INQ_NPC_DEAD;
        gw->npcs[synth_idx].moving = false;
        CHECK(inq_world_combat_record_death_delta(gw, synth_mi));

        CHECK(inq_world_change_level(gw, "hillbrandt", false, 0, 0, 800u, 600u));
        CHECK(!inq_world_companion_joined(gw, "PekelnyPes"));
        for (size_t i = 0u; i < gw->npc_count; ++i) {
            if (strcmp(gw->npcs[i].id, "PekelnyPes") == 0) {
                CHECK(!inq_world_npc_is_companion(gw, i));
                CHECK(!inq_world_npc_is_fallen_companion(gw, i));
            }
        }

        CHECK(inq_world_change_level(gw, "muc1", true, 385, 285, 800u, 600u));
        size_t corp = 0u;
        while (corp < gw->npc_count &&
               (gw->npcs[corp].is_summon || strcmp(gw->npcs[corp].id, "PekelnyPes") != 0))
            ++corp;
        CHECK(corp < gw->npc_count);
        CHECK(gw->npcs[corp].dead && gw->npcs[corp].is_synthetic);
        CHECK(gw->npcs[corp].x == synth_x && gw->npcs[corp].y == synth_y);
        CHECK(inq_world_npc_is_fallen_companion(gw, corp));
        CHECK(inq_world_combat_npc_is_dead_delta(gw, gw->npcs[corp].map_index));

        if (gw->mana > gw->max_mana)
            gw->mana = gw->max_mana;
        inq_world_save_free(&save);
        inq_world_save_free(&decoded);
        free(buf);
        buf = NULL;
        CHECK(inq_world_save_capture(gw, &save));
        CHECK(inq_world_save_encode(&save, NULL, &buf, &buf_len));
        CHECK(buf && inq_world_save_decode(buf, buf_len, INQ_SAVE_MODE_CLASSIC, &decoded, NULL));
        CHECK(inq_world_save_restore(gw, &decoded, 800u, 600u));
        CHECK(strcmp(gw->level_name, "muc1") == 0);
        corp = 0u;
        while (corp < gw->npc_count &&
               (gw->npcs[corp].is_summon || strcmp(gw->npcs[corp].id, "PekelnyPes") != 0))
            ++corp;
        CHECK(corp < gw->npc_count);
        CHECK(gw->npcs[corp].dead && gw->npcs[corp].is_synthetic);
        CHECK(inq_world_npc_is_fallen_companion(gw, corp));
        const size_t corp_mi = gw->npcs[corp].map_index;

        for (unsigned t = 0u; t < 30u; ++t) inq_world_combat_tick(gw);
        CHECK(gw->party_spell_cd == 0u);
        gw->player_x = gw->npcs[corp].x;
        gw->player_y = gw->npcs[corp].y;
        gw->player_x_q16 = gw->npcs[corp].x_q16;
        gw->player_y_q16 = gw->npcs[corp].y_q16;
        gw->mana = 200;
        CHECK(inq_world_cast_spell_by_id(gw, 49u, gw->npcs[corp].x, gw->npcs[corp].y));
        CHECK(!gw->npcs[corp].dead && !gw->npcs[corp].is_summon);
        CHECK(!inq_world_combat_npc_is_dead_delta(gw, corp_mi));
        CHECK(inq_world_companion_joined(gw, "PekelnyPes"));
        CHECK(inq_world_npc_is_companion(gw, corp));

        CHECK(inq_world_change_level(gw, "hillbrandt", false, 0, 0, 800u, 600u));
        size_t carried_synth = 0u;
        while (carried_synth < gw->npc_count &&
               (strcmp(gw->npcs[carried_synth].id, "PekelnyPes") != 0 ||
                !inq_world_npc_is_companion(gw, carried_synth)))
            ++carried_synth;
        CHECK(carried_synth < gw->npc_count);
        CHECK(!gw->npcs[carried_synth].dead && gw->npcs[carried_synth].chr_index >= 0);
    }

    result = 0;
cleanup:
    free(buf);
    inq_world_save_free(&decoded);
    inq_world_save_free(&save);
    inq_world_destroy(gw);
    free(gw);
    inq_world_destroy(w2);
    free(w2);
    inq_world_destroy(w);
    free(w);
#undef CHECK_LOG
    return result;
}

static int test_combat_stances_resistances_skills(void)
{
    const char *gd = NULL;
    struct inq_world *w = calloc(1u, sizeof *w);
    struct inq_world *w2 = NULL;
    struct inq_world *gw = NULL;
    struct inq_world_save save = {0};
    struct inq_world_save decoded = {0};
    uint8_t *buf = NULL;
    size_t buf_len = 0u;
    int result = 1;

#define CHECK_LOG(message)                                                       \
    do {                                                                         \
        bool found = false;                                                      \
        for (size_t line = 0u; line < w->log_count; ++line)                        \
            found |= strcmp(w->log_lines[line], (message)) == 0;                  \
        CHECK(found && (message));                                               \
    } while (0)

    CHECK(w);
    strcpy(w->level_name, "testarea");
    strcpy(w->player_name, "Test Paladin");
    w->active_npc_index = w->trade_npc_index = w->container_obj_index = w->pending_index = -1;
    w->world_max_x = w->world_max_y = 512;
    w->hp = w->max_hp = 200;
    w->mana = w->max_mana = 200;
    w->stamina = w->max_stamina = 100;
    w->str = 80;
    w->level = 1;
    w->difficulty = 1u;

    struct inq_input_cmd cmd = {.kind = INQ_CMD_COMBAT_STANCE};
    CHECK(inq_world_combat_stance(w) == INQ_COMBAT_STANCE_BALANCED);
    CHECK(inq_world_apply_cmd(w, &cmd, 800u, 600u));
    CHECK(inq_world_combat_stance(w) == INQ_COMBAT_STANCE_AGGRESSIVE);
    CHECK(inq_world_apply_cmd(w, &cmd, 800u, 600u));
    CHECK(inq_world_combat_stance(w) == INQ_COMBAT_STANCE_DEFENSIVE);
    CHECK(inq_world_apply_cmd(w, &cmd, 800u, 600u));
    CHECK(inq_world_combat_stance(w) == INQ_COMBAT_STANCE_BALANCED);

    cmd.kind = INQ_CMD_REPAIR;
    CHECK(!w->run_mode);
    w->move_dir_x = 1;
    inq_world_step(w, 800u, 600u);
    CHECK(w->player_x == 5 && w->stamina == 100);
    CHECK(inq_world_apply_cmd(w, &cmd, 800u, 600u));
    CHECK(w->run_mode);
    w->tick = 9u;
    inq_world_step(w, 800u, 600u);
    CHECK(w->player_x == 12 && w->stamina == 99);
    CHECK(inq_world_apply_cmd(w, &cmd, 800u, 600u));
    CHECK(!w->run_mode);
    CHECK(inq_world_toggle_run_mode(w));
    w->cha = 25;
    w->itm_db.items = calloc(2u, sizeof *w->itm_db.items);
    CHECK(w->itm_db.items);
    w->itm_db.count = 2u;
    w->has_itm_db = true;
    w->itm_db.items[0] = (struct inq_item_def){
        .name = "TestArmor", .rzo_milli = 1000,
    };
    w->itm_db.items[1] = (struct inq_item_def){
        .name = "TestSword", .type = 2u, .max_durability = 10, .hit_min = 4, .hit_max = 8,
    };
    strcpy(w->equip[INQ_EQUIP_ARMOR], "TestArmor");
    w->tick = 19u;
    inq_world_step(w, 800u, 600u);
    CHECK(w->player_x == 20 && w->stamina == 96);
    w->tick = 39u;
    w->stamina = 3;
    inq_world_step(w, 800u, 600u);
    CHECK(w->player_x == 28 && w->stamina == 0 && w->exhausted && !w->run_mode);
    CHECK(!inq_world_apply_cmd(w, &cmd, 800u, 600u));
    inq_world_step(w, 800u, 600u);
    CHECK(w->player_x == 31);
    w->move_dir_x = 0;
    w->equip[INQ_EQUIP_ARMOR][0] = '\0';
    w->stamina = 19;
    w->tick = 59u;
    inq_world_step(w, 800u, 600u);
    CHECK(w->stamina == 22 && w->exhausted);
    w->tick = 89u;
    inq_world_step(w, 800u, 600u);
    CHECK(w->stamina == 25 && !w->exhausted && !w->run_mode);
    CHECK_LOG("Recovered from exhaustion");

    cmd.kind = INQ_CMD_ATTACK_MODE;
    CHECK(inq_world_apply_cmd(w, &cmd, 800u, 600u));
    CHECK(w->attack_mode);
    w->objects = calloc(1u, sizeof *w->objects);
    CHECK(w->objects);
    w->object_cap = 1u;
    w->object_count = 1u;
    w->objects[0] = (struct inq_world_object){
        .kind = INQ_OBJ_DOOR, .name = "Test door", .map_index = 1u,
        .x = w->player_x + 16, .interact_x = w->player_x + 16,
        .locked = true, .lock_difficulty = 3u,
    };
    w->pending_kind = INQ_INTERACT_OBJECT;
    w->pending_index = 0;
    inq_world_step(w, 800u, 600u);
    CHECK(!w->objects[0].locked && w->objects[0].opened && w->stamina == 21);
    CHECK_LOG("Shattered lock!");
    w->object_count = 0u;

    const uint8_t run_test_stance = w->combat_stance;
    w->combat_stance = INQ_COMBAT_STANCE_BALANCED;
    w->run_mode = true;
    w->stealth_active = false;
    w->exhausted = false;
    w->stamina = 50;
    w->player_moving = false;
    w->move_dir_x = 0;
    w->move_dir_y = 0;
    w->tick = 29u;
    inq_world_step(w, 800u, 600u);
    CHECK(w->tick == 30u && w->run_mode && !w->player_moving && w->stamina == 51);
    /* Keep tick 30 and isolate passive recovery from movement drain. */
    w->player_moving = true;
    w->stamina = 50;
    inq_world_combat_tick(w);
    CHECK(w->stamina <= 50);
    w->run_mode = false;
    w->player_moving = false;
    w->combat_stance = run_test_stance;

    w->npc_count = 1u;
    struct inq_world_npc *npc = &w->npcs[0];
    const struct inq_world_npc target = {
        .id = "Target", .map_index = 2u, .chr_index = -1,
        .x = w->player_x + 40, .x_q16 = (int64_t)(w->player_x + 40) * 65536, .level = 1, .hp = 500, .max_hp = 500, .attack_cd = 100u,
    };
    *npc = target;
    w->pending_kind = INQ_INTERACT_NPC;
    w->pending_index = 0;
    inq_world_step(w, 800u, 600u);
    CHECK(npc->hostile && npc->hp < npc->max_hp);
    CHECK(inq_world_apply_cmd(w, &cmd, 800u, 600u));
    CHECK(!w->attack_mode);

    *npc = target;
    npc->armor = 1000;
    strcpy(w->equip[INQ_EQUIP_WEAPON], "TestSword");
    int32_t dur_before = 0, dur_after = 0;
    (void)inq_world_get_equip_durability(w, INQ_EQUIP_WEAPON, &dur_before, NULL);
    CHECK(dur_before == 10);
    w->attack_cd = 0;
    w->combat_rng = 1u; /* First percentile roll is 65, above the 15% hit floor. */
    w->log_count = 0u;
    CHECK(inq_world_player_attack_rating(w) < npc->armor);
    CHECK(inq_world_combat_attack_npc(w, 0u));
    CHECK(npc->hp == npc->max_hp);
    CHECK_LOG("Missed!");
    CHECK(inq_world_get_equip_durability(w, INQ_EQUIP_WEAPON, &dur_after, NULL));
    CHECK(dur_after == dur_before - 1);
    CHECK(inq_world_set_equip_durability(w, INQ_EQUIP_WEAPON, dur_before, dur_before));
    w->equip[INQ_EQUIP_WEAPON][0] = '\0';
    npc->armor = 0;
    w->attack_cd = 0;
    w->combat_rng = 1u;
    CHECK(inq_world_combat_attack_npc(w, 0u));
    CHECK(npc->hp < npc->max_hp);

    static const struct {
        enum inq_player_class player_class;
        uint32_t spell_id;
    } attacks[INQ_DMG_TYPE_COUNT] = {
        [INQ_DMG_PHYSICAL] = {INQ_CLASS_PALADIN, 0u},
        [INQ_DMG_FIRE] = {INQ_CLASS_PALADIN, 59u},
        [INQ_DMG_FROST] = {INQ_CLASS_PRIEST, 15u},
        [INQ_DMG_LIGHTNING] = {INQ_CLASS_PALADIN, 36u},
        [INQ_DMG_POISON] = {INQ_CLASS_THIEF, 12u},
        [INQ_DMG_MAGIC] = {INQ_CLASS_PALADIN, 69u},
    };
    w->tick = 1u;
    w->intel = 20;
    for (size_t type = 0u; type < INQ_DMG_TYPE_COUNT; ++type) {
        int32_t damage[2];
        w->player_class = attacks[type].player_class;
        for (size_t pass = 0u; pass < 2u; ++pass) {
            *npc = target;
            npc->hostile = true;
            npc->combat_state = INQ_NPC_CHASE;
            npc->resists[type] = pass == 0u ? 0 : 50;
            w->attack_cd = 0;
            w->combat_rng = 1u; /* Passes the separate Magic Resist roll at 50 resistance. */
            if (type == INQ_DMG_PHYSICAL) {
                CHECK(inq_world_combat_attack_npc(w, 0u));
            } else {
                w->mana = w->max_mana;
                CHECK(inq_world_cast_spell_by_id(w, attacks[type].spell_id, npc->x, npc->y));
                for (unsigned tick = 0u; tick < 12u; ++tick)
                    inq_world_combat_tick(w);
            }
            damage[pass] = npc->max_hp - npc->hp;
        }
        CHECK(damage[0] >= 2 && damage[1] == damage[0] / 2);
    }

    *npc = target;
    npc->hostile = true;
    npc->resists[INQ_DMG_MAGIC] = 100;
    w->mana = w->max_mana;
    w->combat_rng = 2u; /* First percentile roll is 10, below the 50% spell evade rate. */
    w->log_count = 0u;
    CHECK(inq_world_cast_spell_by_id(w, 36u, npc->x, npc->y));
    for (unsigned tick = 0u; tick < 12u; ++tick)
        inq_world_combat_tick(w);
    CHECK(npc->hp == npc->max_hp);
    CHECK_LOG("Resisted!");

    CHECK(inq_world_exp_for_next_level(1) == 110);
    inq_world_combat_gain_exp(w, 250);
    CHECK(w->level == 2 && inq_world_skill_points(w) == 2 && w->max_stamina == 104);
    CHECK(inq_world_add_skill_points(w, 100));
    const int32_t base_hp = w->max_hp;
    const int32_t base_stamina = w->max_stamina;
    for (int32_t rank = 0; rank < 20; ++rank) {
        const int32_t points = inq_world_skill_points(w);
        CHECK(inq_world_spend_skill(w, "sturdiness"));
        CHECK(inq_world_sturdiness_skill(w) == rank + 1);
        CHECK(inq_world_skill_points(w) == points - (1 + rank / 5));
        CHECK(w->max_hp == base_hp + (rank + 1) * 8);
        CHECK(w->max_stamina == base_stamina + (rank >= 10 ? 5 : 0));
    }
    CHECK(!inq_world_spend_skill(w, "sturdiness"));
    CHECK(!inq_world_spend_skill(w, "wisdom"));
    CHECK(!inq_world_spend_skill(w, "agility"));
    CHECK(inq_world_spend_skill(w, "defense"));
    CHECK(inq_world_spend_skill(w, "divine_strike"));

    struct inq_world_npc attacker = target;
    attacker.hostile = true;
    attacker.attack_min = attacker.attack_max = 100;
    attacker.attack_cd = 0u;
    attacker.weapon_accuracy = 100;
    *npc = attacker;
    w->hp = 2;
    w->combat_rng = 1u;
    CHECK(inq_world_activate_combat_skill(w, 0u));
    const int32_t defense_stamina = w->stamina;
    w->log_count = 0u;
    inq_world_combat_tick(w);
    CHECK(w->hp == 1 && w->stamina == defense_stamina - 8);
    CHECK_LOG("Deflected fatal blow!");
    w->defense_skill_ticks = 0u;
    w->hp = w->max_hp;

    *npc = target;
    w->attack_cd = 0;
    w->combat_rng = 1u; /* Second percentile roll is 19, within the 25% critical chance. */
    CHECK(inq_world_activate_combat_skill(w, 1u));
    w->log_count = 0u;
    CHECK(inq_world_combat_attack_npc(w, 0u));
    CHECK(npc->hp < npc->max_hp && npc->state_ticks == 18u);
    CHECK_LOG("Critical hit!");

    *npc = target;
    w->divine_strike_ticks = 100u;
    npc->resists[INQ_DMG_PHYSICAL] = 100;
    npc->state_ticks = 5u;
    w->attack_cd = 0;
    w->combat_rng = 1u; /* Repeat the strike's critical roll against the immune target. */
    w->log_count = 0u;
    CHECK(inq_world_combat_attack_npc(w, 0u));
    CHECK(npc->hp == npc->max_hp);
    CHECK_LOG("Immune!");
    CHECK(npc->state_ticks == 5u);
    w->divine_strike_ticks = 0u;

    w->player_class = INQ_CLASS_PRIEST;
    CHECK(!inq_world_spend_skill(w, "defense"));
    CHECK(!inq_world_spend_skill(w, "agility"));
    w->mana = w->max_mana;
    CHECK(inq_world_cast_spell(w, 0u, w->player_x, w->player_y));
    const int32_t base_cost = w->max_mana - w->mana;
    CHECK(inq_world_spend_skill(w, "wisdom"));
    w->mana = w->max_mana;
    CHECK(inq_world_cast_spell(w, 0u, w->player_x, w->player_y));
    CHECK(base_cost == 10 && w->max_mana - w->mana == 9);

    *npc = attacker;
    inq_world_combat_tick(w);
    CHECK(w->hp == w->max_hp - 100);
    CHECK(inq_world_spend_skill(w, "flagellantism"));
    *npc = attacker;
    w->hp = w->max_hp;
    inq_world_combat_tick(w);
    CHECK(w->hp == w->max_hp - 99 && npc->hp == npc->max_hp);

    CHECK(inq_world_set_combat_stance(w, INQ_COMBAT_STANCE_DEFENSIVE));
    attacker.weapon_accuracy = 32;
    *npc = attacker;
    w->hp = w->max_hp;
    w->combat_rng = 2u; /* A roll of 10 falls between the 8% and 12% parry chances. */
    inq_world_combat_tick(w);
    CHECK(w->hp < w->max_hp);
    CHECK(inq_world_spend_skill(w, "holy_aura"));
    CHECK(inq_world_spend_skill(w, "holy_aura"));
    *npc = attacker;
    w->hp = w->max_hp;
    w->combat_rng = 2u;
    w->log_count = 0u;
    inq_world_combat_tick(w);
    CHECK(w->hp == w->max_hp);
    CHECK_LOG("Parried!");

    w->player_class = INQ_CLASS_THIEF;
    CHECK(!inq_world_spend_skill(w, "wisdom"));
    CHECK(!inq_world_spend_skill(w, "divine_strike"));
    CHECK(inq_world_spend_skill(w, "agility"));
    CHECK(inq_world_set_combat_stance(w, INQ_COMBAT_STANCE_BALANCED));
    attacker.weapon_accuracy = 0;
    *npc = attacker;
    w->combat_rng = 2u;
    w->log_count = 0u;
    inq_world_combat_tick(w);
    CHECK(w->hp == w->max_hp && npc->hp == npc->max_hp - 25);
    CHECK_LOG("Dodged!");

    static const struct {
        enum inq_player_class player_class;
        size_t count;
        const char *key;
    } class_skills[] = {
        {INQ_CLASS_PALADIN, 14u, "defense"},
        {INQ_CLASS_PRIEST, 14u, "wisdom"},
        {INQ_CLASS_THIEF, 13u, "agility"},
    };
    CHECK(inq_world_add_skill_points(w, 3));
    for (size_t cls = 0u; cls < sizeof class_skills / sizeof class_skills[0]; ++cls) {
        w->player_class = class_skills[cls].player_class;
        const size_t count = inq_world_class_skill_count(w);
        CHECK(count == class_skills[cls].count);
        size_t skill_index = count;
        for (size_t i = 0u; i < count; ++i) {
            const char *key = inq_world_class_skill_key(w, i);
            CHECK(key && inq_world_class_skill_label(w, i));
            if (strcmp(key, class_skills[cls].key) == 0)
                skill_index = i;
        }
        CHECK(inq_world_class_skill_key(w, count) == NULL);
        CHECK(!inq_world_spend_class_skill(w, count));
        CHECK(skill_index < count);
        const int32_t rank = inq_world_skill_rank(w, class_skills[cls].key);
        const int32_t points = inq_world_skill_points(w);
        CHECK(inq_world_spend_class_skill(w, skill_index));
        CHECK(inq_world_skill_rank(w, class_skills[cls].key) == rank + 1);
        CHECK(inq_world_skill_points(w) == points - inq_world_skill_upgrade_cost(rank));
    }

    w->player_class = INQ_CLASS_PALADIN;
    CHECK(inq_world_set_combat_stance(w, INQ_COMBAT_STANCE_DEFENSIVE));
    CHECK(inq_world_toggle_attack_mode(w));
    CHECK(inq_world_defense_skill(w) >= 1 && inq_world_divine_strike_skill(w) >= 1);
    w->stamina = w->max_stamina;
    cmd = (struct inq_input_cmd){.kind = INQ_CMD_SKILL_DEFENSE};
    CHECK(inq_world_apply_cmd(w, &cmd, 800u, 600u));
    CHECK(w->defense_skill_ticks > 0u);
    cmd = (struct inq_input_cmd){.kind = INQ_CMD_SKILL_STRIKE};
    CHECK(inq_world_apply_cmd(w, &cmd, 800u, 600u));
    CHECK(w->divine_strike_ticks > 0u);
    CHECK(inq_world_toggle_run_mode(w));
    if (w->mana > w->max_mana)
        w->mana = w->max_mana;
    if (w->stamina > w->max_stamina)
        w->stamina = w->max_stamina;
    w2 = calloc(1u, sizeof *w2);
    CHECK(w2);
    strcpy(w2->level_name, w->level_name);
    w2->world_max_x = w->world_max_x;
    w2->world_max_y = w->world_max_y;
    for (size_t pass = 0u; pass < 2u; ++pass) {
        if (pass == 1u) {
            CHECK(inq_world_toggle_run_mode(w));
            w->exhausted = true;
            w->stamina = 1;
        }
        CHECK(inq_world_save_capture(w, &save));
        CHECK(inq_world_save_encode(&save, NULL, &buf, &buf_len));
        CHECK(buf && inq_world_save_decode(buf, buf_len, INQ_SAVE_MODE_CLASSIC, &decoded, NULL));
        CHECK(inq_world_save_restore(w2, &decoded, 800u, 600u));
        CHECK(w2->combat_stance == INQ_COMBAT_STANCE_DEFENSIVE && w2->attack_mode);
        CHECK(w2->run_mode == w->run_mode && w2->exhausted == w->exhausted);
        CHECK(w2->defense_skill_ticks == w->defense_skill_ticks &&
              w2->divine_strike_ticks == w->divine_strike_ticks);
        CHECK(w2->stamina == w->stamina && w2->max_stamina == w->max_stamina);
        free(buf);
        buf = NULL;
        inq_world_save_free(&decoded);
        inq_world_save_free(&save);
    }

    CHECK(inq_world_set_combat_stance(w, INQ_COMBAT_STANCE_BALANCED));
    w->defense_skill_ticks = 0u;
    w->divine_strike_ticks = 0u;
    w->buff_shield_ticks = 0u;
    w->exhausted = false;
    w->dex = 0;
    CHECK(inq_world_set_skill(w, "flagellant", 0));
    w->itm_db.items[0].quality = 40;
    w->itm_db.items[0].max_durability = 10;

    struct inq_world_npc fire_attacker = attacker;
    fire_attacker.attack_dmg_type = INQ_DMG_FIRE;
    fire_attacker.weapon_accuracy = 1000;
    const struct inq_world_object fire_trap = {
        .kind = INQ_OBJ_CONTAINER, .name = "Fire trap", .map_index = 3u,
        .trapped = true, .trap_kind = INQ_DMG_FIRE, .trap_damage = 100, .trap_difficulty = 200u,
    };
    for (size_t pass = 0u; pass < 2u; ++pass) {
        const int32_t skill_rank = pass == 0u ? 0 : 5;
        const int32_t bonus_rank = pass == 0u ? 0 : 4;
        w->con = pass == 0u ? 0 : 40;
        w->intel = pass == 0u ? 0 : 30;
        CHECK(inq_world_set_skill(w, "armor", skill_rank));
        CHECK(inq_world_set_skill(w, "holy_protection", skill_rank));
        const int32_t resist[INQ_DMG_TYPE_COUNT] = {
            [INQ_DMG_PHYSICAL] = 2 * bonus_rank,
            [INQ_DMG_FIRE] = 3 * bonus_rank,
            [INQ_DMG_FROST] = 3 * bonus_rank,
            [INQ_DMG_LIGHTNING] = 3 * bonus_rank,
            [INQ_DMG_POISON] = 25, /* Rank 20 Sturdiness. */
            [INQ_DMG_MAGIC] = 3 * bonus_rank,
        };
        for (size_t armored = 0u; armored < 2u; ++armored) {
            if (armored == 0u)
                w->equip[INQ_EQUIP_ARMOR][0] = '\0';
            else
                strcpy(w->equip[INQ_EQUIP_ARMOR], "TestArmor");
            for (enum inq_damage_type dt = INQ_DMG_PHYSICAL; dt <= INQ_DMG_MAGIC; ++dt) {
                int32_t raw = 100;
                if (armored != 0u && dt == INQ_DMG_PHYSICAL)
                    raw -= (40 + bonus_rank) / 4;
                const int32_t expected = raw * (100 - resist[dt]) / 100;
                w->hp = w->max_hp;
                CHECK(inq_world_combat_damage_player(w, 100, dt, false, 0u) == expected);
                CHECK(w->hp == w->max_hp - expected);
            }
        }

        const int32_t fire_damage = 100 * (100 - resist[INQ_DMG_FIRE]) / 100;
        (void)inq_world_get_equip_durability(w, INQ_EQUIP_ARMOR, &dur_before, NULL);
        CHECK(dur_before == 10);
        *npc = fire_attacker;
        w->hp = w->max_hp;
        w->combat_rng = 1u;
        w->object_count = 0u;
        inq_world_combat_tick(w);
        CHECK(w->hp == w->max_hp - fire_damage);
        (void)inq_world_get_equip_durability(w, INQ_EQUIP_ARMOR, &dur_after, NULL);
        CHECK(dur_after == dur_before);

        w->object_count = 1u;
        w->objects[0] = fire_trap;
        w->hp = w->max_hp;
        CHECK(!inq_world_disarm_object_trap(w, 0u));
        CHECK(!w->objects[0].trapped && w->hp == w->max_hp - fire_damage);
    }
    w->equip[INQ_EQUIP_ARMOR][0] = '\0';
    w->object_count = 0u;
    w->hp = w->max_hp;

    CHECK(probe_gamedata("01_levels.dat", &gd) == 0);
    if (gd) {
        gw = calloc(1u, sizeof *gw);
        CHECK(gw);
        CHECK(inq_world_init(gw, gd, "hillbrandt", false, 0, 0, 800u, 600u));
        CHECK(gw->has_itm_db);
        bool has_rzo = false;
        bool has_rza = false;
        for (size_t i = 0u; i < gw->itm_db.count; ++i) {
            has_rzo |= gw->itm_db.items[i].rzo_milli != 0;
            has_rza |= gw->itm_db.items[i].rza_milli != 0;
        }
        CHECK(has_rzo && has_rza);
        static const char *const other_levels[] = {"gatzburg_vychod", "arc1", "kes1a"};
        bool has_resists = false;
        for (size_t level = 0u; ; ++level) {
            for (size_t i = 0u; i < gw->npc_count; ++i) {
                for (size_t type = 0u; type < INQ_DMG_TYPE_COUNT; ++type)
                    has_resists |= gw->npcs[i].resists[type] != 0;
            }
            if (has_resists || level == sizeof other_levels / sizeof other_levels[0])
                break;
            CHECK(inq_world_change_level(gw, other_levels[level], false, 0, 0, 800u, 600u));
        }
        CHECK(has_resists);
    }

    result = 0;
cleanup:
    free(buf);
    inq_world_save_free(&decoded);
    inq_world_save_free(&save);
    inq_world_destroy(gw);
    free(gw);
    inq_world_destroy(w2);
    free(w2);
    inq_world_destroy(w);
    free(w);
#undef CHECK_LOG
    return result;
}

static int test_magic_schools_70_spells_and_seals(void)
{
    struct inq_world *w = NULL, *w2 = NULL, *gw = NULL;
    struct inq_world_save save = {0}, decoded = {0};
    uint8_t *buf = NULL;
    unsigned school_counts[INQ_MAGIC_SCHOOL_COUNT] = {0};
    unsigned school_tiers[INQ_MAGIC_SCHOOL_COUNT] = {0};
    int result = 1;

    CHECK(INQ_MAGIC_SCHOOL_COUNT == 7u);
    for (uint32_t id = 0u; id < 70u; ++id) {
        const struct inq_spell_info *info = inq_world_spell_catalog_info(id);
        CHECK(info != NULL);
        CHECK(info->id == id);
        CHECK((unsigned)info->school < INQ_MAGIC_SCHOOL_COUNT);
        CHECK(info->tier >= 1u && info->tier <= 4u);
        CHECK(info->name != NULL && info->name[0] != '\0');
        CHECK(info->desc != NULL && info->desc[0] != '\0');
        CHECK(info->audio_wav != NULL && info->audio_wav[0] != '\0');
        ++school_counts[info->school];
        school_tiers[info->school] |= 1u << (info->tier - 1u);
    }
    for (size_t school = 0u; school < INQ_MAGIC_SCHOOL_COUNT; ++school) {
        CHECK(school_counts[school] == 10u);
        CHECK(school_tiers[school] == 0x0fu);
    }

    w = calloc(1u, sizeof *w);
    CHECK(w != NULL);
    strcpy(w->level_name, "testarea");
    strcpy(w->player_name, "Mage");
    w->world_max_x = w->world_max_y = 512;
    w->active_npc_index = w->trade_npc_index = w->container_obj_index = w->pending_index = -1;
    w->hp = w->max_hp = 500;
    w->mana = w->max_mana = 500;
    w->stamina = w->max_stamina = 200;
    w->level = 1;
    w->intel = 10;
    w->difficulty = 1u;
    w->combat_rng = 1u;
    w->objects = calloc(2u, sizeof *w->objects);
    CHECK(w->objects != NULL);
    w->object_cap = 2u;

    w->player_class = INQ_CLASS_PALADIN;
    for (unsigned i = 0u; i < INQ_MAGIC_SCHOOL_COUNT; ++i) {
        const enum inq_magic_school school = (enum inq_magic_school)i;
        (void)snprintf(w->inventory[0].item_id, sizeof w->inventory[0].item_id,
                       "MagickaKniha%u", i + 1u);
        w->inventory[0].count = 2u;
        w->inventory_count = 1u;
        CHECK(inq_world_use_or_equip_inv(w, 0u));
        CHECK(inq_world_magic_school_unlocked(w, school));
        CHECK(w->inventory_count == 1u && w->inventory[0].count == 1u);
        CHECK(!inq_world_use_or_equip_inv(w, 0u));
        CHECK(w->inventory_count == 1u && w->inventory[0].count == 1u);
    }

    strcpy(w->inventory[0].item_id, "MagickySvitek");
    CHECK(inq_world_use_or_equip_inv(w, 0u));
    CHECK(w->inventory_count == 0u);
    CHECK(inq_world_spell_is_learned(w, 0u));

    static const struct {
        enum inq_player_class player_class;
        uint8_t tier;
        int32_t rank;
    } caps[] = {
        { INQ_CLASS_PALADIN, 2u, 10 },
        { INQ_CLASS_THIEF, 3u, 15 },
        { INQ_CLASS_PRIEST, 4u, 20 }
    };
    static const struct {
        int32_t rank, level, intel;
    } gates[] = {
        { 1, 1, 1 }, { 6, 15, 18 }, { 11, 35, 38 }, { 16, 45, 60 }
    };
    for (size_t i = 0u; i < sizeof caps / sizeof caps[0]; ++i) {
        const enum inq_magic_school school = (enum inq_magic_school)i;
        w->player_class = caps[i].player_class;
        CHECK(inq_world_class_max_magic_tier(w->player_class) == caps[i].tier);
        CHECK(inq_world_class_max_magic_rank(w->player_class) == caps[i].rank);
        CHECK(inq_world_magic_school_rank(w, school) == 1);
        for (int32_t rank = 1; rank <= caps[i].rank; ++rank) {
            if (rank > 1) {
                CHECK(inq_world_add_skill_points(w, inq_world_skill_upgrade_cost(rank - 1)));
                CHECK(inq_world_spend_magic_school(w, school));
            }
            CHECK(inq_world_magic_school_rank(w, school) == rank);
            if (w->player_class != INQ_CLASS_PRIEST)
                continue;
            for (uint8_t tier = 0u; tier < caps[i].tier; ++tier) {
                if (rank == gates[tier].rank - 1) {
                    w->level = gates[tier].level;
                    w->intel = gates[tier].intel;
                    CHECK(inq_world_magic_school_tier(w, school) == tier);
                }
                if (rank != gates[tier].rank)
                    continue;
                w->level = gates[tier].level - 1;
                w->intel = gates[tier].intel;
                CHECK(inq_world_magic_school_tier(w, school) == tier);
                w->level = gates[tier].level;
                w->intel = gates[tier].intel - 1;
                CHECK(inq_world_magic_school_tier(w, school) == tier);
                w->intel = gates[tier].intel;
                CHECK(inq_world_magic_school_tier(w, school) == tier + 1u);
            }
        }
        w->level = 50;
        w->intel = 80;
        CHECK(inq_world_add_skill_points(w, 100));
        CHECK(!inq_world_spend_magic_school(w, school));
        CHECK(inq_world_magic_school_rank(w, school) == caps[i].rank);
        CHECK(inq_world_magic_school_tier(w, school) == caps[i].tier);
    }

    for (unsigned i = 0u; i < INQ_MAGIC_SCHOOL_COUNT; ++i) {
        const enum inq_magic_school school = (enum inq_magic_school)i;
        while (inq_world_magic_school_rank(w, school) < 20) {
            const int32_t rank = inq_world_magic_school_rank(w, school);
            CHECK(inq_world_add_skill_points(w, inq_world_skill_upgrade_cost(rank)));
            CHECK(inq_world_spend_magic_school(w, school));
        }
        CHECK(inq_world_magic_school_tier(w, school) == 4u);
    }
    for (uint32_t id = 0u; id < 70u; ++id) {
        if (!inq_world_spell_is_learned(w, id))
            CHECK(inq_world_learn_spell(w, id));
        CHECK(inq_world_spell_is_available(w, id));
    }

    memset(w->npcs, 0, sizeof w->npcs);
    w->npc_count = 1u;
    const struct inq_world_npc hostile = {
        .id = "skeleton", .x = 40, .x_q16 = 40 * 65536,
        .hp = 10000, .max_hp = 10000,
        .level = 1, .hostile = true, .attack_min = 10, .attack_max = 10
    };
    w->reputation = -50;
    w->npcs[0] = hostile;
    w->mana = w->max_mana;
    CHECK(inq_world_cast_spell_by_id(w, 61u, 40, 0));
    const int32_t low_rep_npc_hp = w->npcs[0].hp;
    w->reputation = 100;
    w->npcs[0] = hostile;
    w->mana = w->max_mana;
    CHECK(inq_world_cast_spell_by_id(w, 61u, 40, 0));
    CHECK(w->npcs[0].hp < low_rep_npc_hp);

    w->npcs[0] = hostile;
    w->reputation = 50;
    w->mana = w->max_mana;
    CHECK(inq_world_cast_spell_by_id(w, 3u, 40, 0));
    CHECK(w->reputation == 49);
    const int32_t high_reputation_npc_hp = w->npcs[0].hp;
    w->npcs[0] = hostile;
    w->reputation = -100;
    w->mana = w->max_mana;
    CHECK(inq_world_cast_spell_by_id(w, 3u, 40, 0));
    CHECK(w->reputation == -101);
    CHECK(w->npcs[0].hp < high_reputation_npc_hp);

    w->reputation = 0;
    w->hp = w->max_hp;
    w->mana = w->max_mana;
    CHECK(!inq_world_cast_spell_by_id(w, 46u, 0, 0));
    CHECK(w->mana == w->max_mana);
    w->player_x = 20;
    w->player_y = 30;
    CHECK(inq_world_cast_spell_by_id(w, 47u, 0, 0));
    CHECK(strcmp(w->holy_ground_level, w->level_name) == 0);
    CHECK(w->holy_ground_x == 20 && w->holy_ground_y == 30);
    w->player_x = 60;
    w->player_y = 70;
    w->mana = w->max_mana;
    CHECK(inq_world_cast_spell_by_id(w, 46u, 0, 0));
    CHECK(w->player_x == 20 && w->player_y == 30);
    w->player_x = w->player_y = 0;
    w->player_x_q16 = w->player_y_q16 = 0;

    w->stamina = 0;
    w->mana = w->max_mana;
    CHECK(!inq_world_cast_spell_by_id(w, 66u, 0, 0));
    CHECK(w->mana == w->max_mana);
    w->stamina = w->max_stamina;
    w->hp = 1;
    CHECK(inq_world_cast_spell_by_id(w, 66u, 0, 0));
    CHECK(w->stamina < w->max_stamina && w->hp > 1);

    strcpy(w->inventory[0].item_id, "test_item");
    w->inventory_count = 1u;
    w->inventory[0].count = 1u;
    w->inventory[0].unidentified = true;
    w->inventory[0].unidentified_count = 1u;
    w->object_count = 1u;
    w->objects[0].kind = INQ_OBJ_CONTAINER;
    w->objects[0].x = 40;
    w->objects[0].locked = true;
    w->objects[0].lock_difficulty = 1u;
    for (uint32_t id = 0u; id < 70u; ++id) {
        w->mana = w->max_mana;
        w->hp = id == 5u ? 1 : w->max_hp;
        w->stamina = w->max_stamina;
        w->npc_count = 1u;
        w->npcs[0] = hostile;
        w->party_spell_cd = 0u;
        if (id == 31u || id == 32u)
            w->debuff_disease_ticks = w->debuff_poison_ticks =
                w->debuff_curse_ticks = w->debuff_slow_ticks = 30u;
        CHECK(inq_world_cast_spell_by_id(w, id, w->player_x + 40, 0));
        switch (id) {
        case 1u: CHECK(w->npcs[0].debuff_fear_ticks > 0u); break;
        case 5u: CHECK(w->hp > 1); break;
        case 16u:
        case 28u: CHECK(w->npcs[0].debuff_frenzy_ticks > 0u); break;
        case 63u:
            CHECK(w->npcs[0].dot_ticks >= 30u && w->npcs[0].dot_dmg > 0);
            break;
        case 20u:
            CHECK(!w->inventory[0].unidentified && w->inventory[0].unidentified_count == 0u);
            break;
        case 23u: {
            const int32_t lt = inq_world_script_var_get(w, "$magic", "light_ticks");
            CHECK(lt > 1);
            inq_world_magic_tick(w);
            CHECK(inq_world_script_var_get(w, "$magic", "light_ticks") == lt - 1);
            break;
        }
        case 31u:
            CHECK(w->debuff_disease_ticks == 0u && w->debuff_poison_ticks == 30u);
            break;
        case 32u:
            CHECK(w->debuff_disease_ticks == 0u && w->debuff_poison_ticks == 0u);
            CHECK(w->debuff_curse_ticks == 0u && w->debuff_slow_ticks == 0u);
            break;
        case 38u: CHECK(w->buff_spiritual_shield_ticks > 0u); break;
        case 45u: CHECK(w->buff_reflect_ticks > 0u); break;
        case 53u: CHECK(w->buff_stone_skin_ticks > 0u); break;
        case 54u: CHECK(w->buff_berserk_ticks > 0u); break;
        case 55u: CHECK(!w->objects[0].locked); break;
        case 64u: CHECK(w->buff_levitation_ticks > 0u); break;
        case 65u: CHECK(w->buff_salvation_ticks > 0u); break;
        case 67u: CHECK(w->buff_halo_ticks > 0u); break;
        case 68u: CHECK(w->buff_archangel_ticks > 0u); break;
        default: break;
        }
    }

    w->buff_bless_ticks = w->buff_shield_ticks = w->buff_fire_ticks = 0u;
    w->buff_endurance_ticks = w->buff_solid_faith_ticks = w->buff_protection_ticks = 0u;
    w->buff_spiritual_shield_ticks = w->buff_res_fire_ticks = w->buff_res_frost_ticks = 0u;
    w->buff_res_lightning_ticks = w->buff_res_poison_ticks = w->buff_reflect_ticks = 0u;
    w->buff_insight_ticks = w->buff_levitation_ticks = w->buff_salvation_ticks = 0u;
    w->buff_halo_ticks = w->buff_archangel_ticks = w->buff_keen_ticks = 0u;
    w->buff_stone_skin_ticks = w->buff_berserk_ticks = w->buff_regen_ticks = 0u;
    w->debuff_poison_ticks = w->debuff_disease_ticks = w->debuff_curse_ticks = 0u;
    w->debuff_slow_ticks = 0u;
    w->hp = 1;
    w->mana = w->max_mana;
    w->party_spell_cd = 0u;
    CHECK(inq_world_cast_spell_by_id(w, 65u, 0, 0));
    const int32_t salvation_mana = w->mana;
    (void)inq_world_combat_damage_player(w, 10, INQ_DMG_PHYSICAL, false, 0u);
    CHECK(w->hp == 1 && w->mana == salvation_mana - 20);
    w->mana = 1;
    (void)inq_world_combat_damage_player(w, 10, INQ_DMG_PHYSICAL, false, 0u);
    CHECK(w->buff_salvation_ticks == 0u && w->mana == 0);

    w->player_x = w->player_y = 200;
    w->player_x_q16 = w->player_y_q16 = 200 * 65536;
    const struct inq_world_npc nearby = {
        .id = "skeleton", .x = 208, .y = 200,
        .x_q16 = (int64_t)208 * 65536, .y_q16 = (int64_t)200 * 65536,
        .hp = 10000, .max_hp = 10000,
        .level = 1, .hostile = true, .attack_min = 10, .attack_max = 10
    };
    const uint32_t retaliation_spells[] = {45u, 67u};
    for (size_t i = 0; i < sizeof retaliation_spells / sizeof retaliation_spells[0]; ++i) {
        w->npcs[0] = nearby;
        w->hp = w->max_hp;
        w->mana = w->max_mana;
        w->stamina = w->max_stamina;
        w->party_spell_cd = 0u;
        w->buff_reflect_ticks = w->buff_halo_ticks = 0u;
        CHECK(inq_world_cast_spell_by_id(w, retaliation_spells[i], 0, 0));
        for (unsigned j = 0; j < 120u && w->npcs[0].hp == nearby.hp && w->hp > 0; ++j) {
            ++w->tick;
            inq_world_combat_tick(w);
        }
        CHECK(w->hp > 0 && w->hp < w->max_hp);
        CHECK(w->npcs[0].hp > 0 && w->npcs[0].hp < nearby.hp);
    }
    w->buff_reflect_ticks = w->buff_halo_ticks = 0u;
    w->hp = w->max_hp;
    w->mana = w->max_mana;
    w->party_spell_cd = 0u;
    w->buff_levitation_ticks = 0u;
    CHECK(inq_world_cast_spell_by_id(w, 64u, 0, 0));
    w->objects[0].x = w->player_x;
    w->objects[0].y = w->player_y;
    w->objects[0].trapped = true;
    const int32_t before_trap_hp = w->hp;
    (void)inq_world_disarm_object_trap(w, 0u);
    CHECK(!w->objects[0].trapped && w->hp == before_trap_hp);

    w->npcs[0] = nearby;
    w->mana = w->max_mana;
    w->party_spell_cd = 0u;
    CHECK(inq_world_cast_spell_by_id(w, 1u, nearby.x, nearby.y));
    for (unsigned j = 0; j < 8u; ++j) {
        ++w->tick;
        inq_world_combat_tick(w);
    }
    const int32_t fear_dx = w->npcs[0].x - w->player_x;
    const int32_t fear_dy = w->npcs[0].y - w->player_y;
    CHECK((int64_t)fear_dx * fear_dx + (int64_t)fear_dy * fear_dy > 8 * 8);

    const uint32_t frenzy_spells[] = {28u, 16u};
    for (size_t i = 0; i < sizeof frenzy_spells / sizeof frenzy_spells[0]; ++i) {
        w->npc_count = 2u;
        w->npcs[0] = w->npcs[1] = nearby;
        strcpy(w->npcs[1].id, "neighbor");
        w->npcs[1].x += 8;
        w->npcs[1].x_q16 = (int64_t)w->npcs[1].x * 65536;
        w->npcs[1].map_index = 1u;
        w->hp = w->max_hp;
        w->mana = w->max_mana;
        w->party_spell_cd = 0u;
        CHECK(inq_world_cast_spell_by_id(w, frenzy_spells[i], nearby.x, nearby.y));
        for (unsigned j = 0; j < 120u && w->npcs[1].hp == nearby.hp && w->hp > 0; ++j) {
            ++w->tick;
            inq_world_combat_tick(w);
        }
        CHECK(w->npcs[1].hp < nearby.hp);
    }

    w->npc_count = 1u;
    w->npcs[0] = nearby;
    w->hp = w->max_hp;
    w->mana = w->max_mana;
    w->party_spell_cd = 0u;
    CHECK(inq_world_cast_spell_by_id(w, 38u, 0, 0));
    const int32_t shield_hp = w->hp;
    for (unsigned j = 0; j < 30u; ++j) {
        ++w->tick;
        inq_world_combat_tick(w);
    }
    CHECK(w->buff_spiritual_shield_ticks > 0u && w->hp == shield_hp);
    CHECK(w->npcs[0].x == nearby.x && w->npcs[0].y == nearby.y);
    w->mana = w->max_mana;
    w->party_spell_cd = 0u;
    CHECK(inq_world_cast_spell_by_id(w, 63u, nearby.x, nearby.y));
    CHECK(w->buff_spiritual_shield_ticks == 0u);
    const int32_t dot_hp = w->npcs[0].hp;
    for (unsigned j = 0; j < 31u; ++j) {
        ++w->tick;
        inq_world_combat_tick(w);
    }
    CHECK(w->npcs[0].hp < dot_hp);

    w->hp = w->max_hp;
    w->stamina = w->max_stamina;
    const int32_t base_armor = inq_world_player_armor(w);
    const int32_t base_attack = inq_world_player_attack_rating(w);
    const int32_t base_defense = inq_world_player_defense_rating(w);
    const int32_t base_resist = inq_world_player_resist(w, INQ_DMG_FIRE);
    w->mana = w->max_mana;
    w->party_spell_cd = 0u;
    CHECK(inq_world_cast_spell_by_id(w, 68u, 0, 0));
    CHECK(inq_world_player_resist(w, INQ_DMG_FIRE) > base_resist);
    w->mana = w->max_mana;
    w->party_spell_cd = 0u;
    CHECK(inq_world_cast_spell_by_id(w, 53u, 0, 0));
    CHECK(inq_world_player_armor(w) > base_armor);
    w->mana = w->max_mana;
    w->party_spell_cd = 0u;
    CHECK(inq_world_cast_spell_by_id(w, 54u, 0, 0));
    CHECK(inq_world_player_attack_rating(w) > base_attack);
    CHECK(inq_world_player_defense_rating(w) != base_defense);

    w->level_delta_count = 0u;
    memset(w->npcs, 0, sizeof w->npcs);
    w->npc_count = 4u;
    const int32_t seal_target_x[] = {nearby.x, 250, 280, 500};
    const int32_t seal_costs[] = {16, 24, 32, 18, 24, 34, 16, 24, 28};
    for (unsigned seal = 1u; seal <= 9u; ++seal) {
        char item_id[] = "Pecet1";
        item_id[5] = (char)('0' + seal);
        w->inventory[0] = (struct inq_world_inv_item){.count = 2u};
        strcpy(w->inventory[0].item_id, item_id);
        w->inventory_count = 1u;
        for (size_t i = 0; i < w->npc_count; ++i) {
            w->npcs[i] = nearby;
            w->npcs[i].x = seal_target_x[i];
            w->npcs[i].x_q16 = (int64_t)w->npcs[i].x * 65536;
            w->npcs[i].map_index = i;
        }
        w->seal_cd = 0u;
        w->mana = w->max_mana;
        const int32_t before_seal_mana = w->mana;
        const int32_t seal_cost = inq_world_combat_effective_spell_cost(w, seal_costs[seal - 1u]);
        const bool around_caster = seal == 6u || seal == 8u;
        const int32_t target_x = around_caster ? w->npcs[3].x : nearby.x;
        CHECK(inq_world_cast_seal(w, 0u, target_x, nearby.y));
        CHECK(w->mana == before_seal_mana - seal_cost && w->seal_cd == 15u);
        CHECK(inq_world_script_var_get(w, "$seal_ch", item_id) == 19);
        CHECK(w->inventory[0].count == 2u && w->npcs[0].hp < nearby.hp);
        const int32_t after_seal_mana = w->mana;
        const int32_t after_seal_hp = w->npcs[0].hp;
        CHECK(!inq_world_cast_seal(w, 0u, target_x, nearby.y));
        CHECK(w->seal_cd == 15u && w->mana == after_seal_mana);
        CHECK(w->npcs[0].hp == after_seal_hp);
        CHECK(inq_world_script_var_get(w, "$seal_ch", item_id) == 19);
        if (seal == 5u || around_caster) {
            CHECK(w->npcs[1].hp < nearby.hp && w->npcs[2].hp < nearby.hp);
            CHECK(w->npcs[3].hp == nearby.hp);
        }
        if (seal == 9u)
            CHECK(w->npcs[0].debuff_slow_ticks > 0u);
        CHECK(inq_world_script_var_set(w, "$seal_ch", item_id, 1));
        w->seal_cd = 0u;
        w->mana = w->max_mana;
        CHECK(inq_world_cast_seal(w, 0u, target_x, nearby.y));
        CHECK(w->inventory_count == 1u && w->inventory[0].count == 1u);
        CHECK(inq_world_script_var_get(w, "$seal_ch", item_id) == 20);
        CHECK(inq_world_script_var_set(w, "$seal_ch", item_id, 1));
        w->seal_cd = 0u;
        w->mana = w->max_mana;
        CHECK(inq_world_cast_seal(w, 0u, target_x, nearby.y));
        CHECK(w->inventory_count == 0u);
        CHECK(inq_world_script_var_get(w, "$seal_ch", item_id) == 0);
    }

    w->spellbook_tab = 2u;
    inq_world_select_catalog_spell(w, 68u);
    CHECK(w->selected_catalog_spell == 69u);
    w->buff_archangel_ticks = 120u;
    w->buff_salvation_ticks = 90u;
    w->buff_levitation_ticks = 60u;
    w->seal_cd = 5u;
    CHECK(strcmp(w->holy_ground_level, w->level_name) == 0);
    CHECK(w->holy_ground_x == 20 && w->holy_ground_y == 30);
    w->mana = w->max_mana;
    w->stamina = w->max_stamina;
    CHECK(inq_world_save_capture(w, &save));
    size_t save_size = 0u;
    CHECK(inq_world_save_encode(&save, NULL, &buf, &save_size));
    CHECK(inq_world_save_decode(buf, save_size, INQ_SAVE_MODE_CLASSIC, &decoded, NULL));
    w2 = calloc(1u, sizeof *w2);
    CHECK(w2 != NULL);
    strcpy(w2->level_name, w->level_name);
    w2->world_max_x = w->world_max_x;
    w2->world_max_y = w->world_max_y;
    CHECK(inq_world_save_restore(w2, &decoded, 800u, 600u));
    CHECK(w2->mana == w->mana && w2->mana <= w2->max_mana);
    CHECK(w2->stamina == w->stamina && w2->stamina <= w2->max_stamina);
    for (unsigned school = 0u; school < 7u; ++school) {
        CHECK(inq_world_magic_school_rank(w2, school) == 20);
        CHECK(inq_world_magic_school_tier(w2, school) == 4u);
    }
    for (uint32_t id = 0u; id < 70u; ++id) {
        CHECK(inq_world_spell_is_learned(w2, id));
        CHECK(inq_world_spell_is_available(w2, id));
    }
    CHECK(w2->spellbook_tab == 2u && w2->selected_catalog_spell == 69u);
    CHECK(w2->buff_archangel_ticks == 120u && w2->buff_salvation_ticks == 90u);
    CHECK(w2->buff_levitation_ticks == 60u && w2->seal_cd == 5u);
    CHECK(strcmp(w2->holy_ground_level, w->holy_ground_level) == 0);
    CHECK(w2->holy_ground_x == 20 && w2->holy_ground_y == 30);

    const char *gd = NULL;
    CHECK(probe_gamedata("01_levels.dat", &gd) == 0);
    if (gd) {
        gw = calloc(1u, sizeof *gw);
        CHECK(gw != NULL);
        CHECK(inq_world_init(gw, gd, "hillbrandt", false, 0, 0, 800u, 600u));
        CHECK(gw->has_itm_db && gw->has_spell_names);
        for (unsigned school = 1u; school <= 7u; ++school) {
            char book_id[] = "MagickaKniha1";
            book_id[sizeof book_id - 2u] = (char)('0' + school);
            const struct inq_item_def *book = inq_itm_find(&gw->itm_db, book_id);
            CHECK(book != NULL && book->type == 15u);
        }
        const struct inq_item_def *scroll = inq_itm_find(&gw->itm_db, "MagickySvitek");
        CHECK(scroll != NULL && scroll->type == 16u);
        for (unsigned seal = 1u; seal <= 9u; ++seal) {
            char item_id[] = "Pecet1";
            item_id[5] = (char)('0' + seal);
            const struct inq_item_def *seal_def = inq_itm_find(&gw->itm_db, item_id);
            CHECK(seal_def != NULL && seal_def->type == 4u);
        }
        for (size_t id = 0; id < 70u; ++id)
            CHECK(gw->spell_names.names[id] != NULL && gw->spell_names.names[id][0] != '\0');
    }

    char desc[32] = "unchanged";
    CHECK(inq_world_format_desc("Text", 0, NULL, sizeof desc) == 0u);
    CHECK(inq_world_format_desc("Text", 0, desc, 0u) == 0u);
    CHECK(strcmp(desc, "unchanged") == 0);
    CHECK(inq_world_format_desc(NULL, 0, desc, sizeof desc) == 0u);
    CHECK(desc[0] == '\0');
    const char expected_desc[] = "Value -42\nNext\nLast";
    CHECK(inq_world_format_desc("Value $$X$$\\\\nNext\\n\rLast", -42,
                                desc, sizeof desc) == sizeof expected_desc - 1u);
    CHECK(strcmp(desc, expected_desc) == 0);
    char short_desc[] = "xxxxx";
    CHECK(inq_world_format_desc("A$$X$$", 123, short_desc, 4u) == 3u);
    CHECK(memcmp(short_desc, "A12", 4u) == 0 && short_desc[4] == 'x');

    char icon_path[32] = "sentinel";
    CHECK(!inq_world_item_icon_path(NULL, "TestItem", icon_path, sizeof icon_path));
    CHECK(icon_path[0] == '\0');
    CHECK(!inq_world_item_icon_path(w, "TestItem", NULL, sizeof icon_path));
    CHECK(!inq_world_item_icon_path(w, "TestItem", icon_path, 0u));
    CHECK(icon_path[0] == '\0');

    struct inq_vfs *icon_vfs = inq_vfs_create();
    CHECK(icon_vfs != NULL);
    struct inq_vfs *saved_vfs = w2->vfs;
    struct inq_itm_db saved_db = w2->itm_db;
    bool saved_has_db = w2->has_itm_db;
    struct inq_item_def icon_item = { .name = "TestItem" };
    w2->vfs = icon_vfs;
    w2->itm_db = (struct inq_itm_db){ .items = &icon_item, .count = 1u };
    w2->has_itm_db = true;
    char empty_id_path[32] = "sentinel";
    char unknown_id_path[32] = "sentinel";
    bool empty_id_found = inq_world_item_icon_path(w2, "", empty_id_path, sizeof empty_id_path);
    bool unknown_id_found = inq_world_item_icon_path(w2, "UnknownItem", unknown_id_path,
                                                     sizeof unknown_id_path);
    w2->vfs = saved_vfs;
    w2->itm_db = saved_db;
    w2->has_itm_db = saved_has_db;
    inq_vfs_destroy(icon_vfs);
    CHECK(!empty_id_found && empty_id_path[0] == '\0');
    CHECK(!unknown_id_found && unknown_id_path[0] == '\0');
    CHECK(strcmp(inq_world_skill_localized_desc(w, -1, "Fallback"), "Fallback") == 0);
    CHECK(strcmp(inq_world_spell_localized_desc(w, 999u), "") == 0);

    result = 0;
cleanup:
    free(buf);
    inq_world_save_free(&decoded);
    inq_world_save_free(&save);
    if (gw != NULL)
        inq_world_destroy(gw);
    free(gw);
    if (w2 != NULL)
        inq_world_destroy(w2);
    free(w2);
    if (w != NULL)
        inq_world_destroy(w);
    free(w);
    return result;
}

static bool heard_script_sound(struct inq_world *w, const char *name)
{
    struct inq_world_audio_cue cue;
    bool heard = false;
    while (inq_world_pop_audio_cue(w, &cue)) {
        if (cue.kind == INQ_SFX_SCRIPT_SOUND && strcmp(cue.name, name) == 0)
            heard = true;
    }
    return heard;
}

static const struct inq_world_object *find_inquisition_object(const struct inq_world *w,
                                                              const char *name)
{
    for (size_t i = 0u; i < w->object_count; ++i) {
        const struct inq_world_object *obj = &w->objects[i];
        const char *leaf = strrchr(obj->name, '\\');
        if (strcmp(obj->name, name) == 0 || (leaf && strcmp(leaf + 1, name) == 0))
            return obj;
    }
    return NULL;
}

static int test_enemy_and_companion_ai_and_loot(void)
{
    int result = 1;
    struct inq_world *w = calloc(1u, sizeof *w);
    struct inq_world *gw = NULL;
    CHECK(w != NULL);

    w->player_class = INQ_CLASS_PALADIN;
    strcpy(w->level_name, "testarea");
    strcpy(w->player_name, "Hero");
    w->world_max_x = w->world_max_y = 512;
    w->active_npc_index = w->trade_npc_index = w->container_obj_index = w->pending_index = -1;
    w->hp = w->max_hp = 500;
    w->mana = w->max_mana = 200;
    w->stamina = w->max_stamina = 200;
    w->level = 5;
    w->difficulty = 1u;
    w->combat_rng = 1u;
    w->player_x = w->player_y = 100;
    w->player_x_q16 = w->player_y_q16 = 100 * 65536;

    w->npc_count = 1u;
    struct inq_world_npc *npc = &w->npcs[0];
    *npc = (struct inq_world_npc){
        .id = "caster", .hostile = true, .x = 200, .y = 100,
        .x_q16 = 200 * 65536, .y_q16 = 100 * 65536, .hp = 300, .max_hp = 300,
        .level = 4, .npc_intel = 20, .vis_range = 320, .vis_speed_pct = 100u,
        .attack_min = 10, .attack_max = 10, .spell_flags_lo = UINT64_C(1) << 45
    };
    inq_world_combat_tick(w);
    CHECK(npc->buff_reflect_ticks > 0u && npc->spell_cd > 0u);
    w->player_x = 176;
    w->player_x_q16 = 176 * 65536;
    CHECK(inq_world_combat_attack_npc(w, 0u));
    CHECK(w->hp < 500);

    w->hp = 500;
    w->attack_cd = 0;
    npc->buff_reflect_ticks = 0u;
    npc->spell_cd = 0u;
    npc->spell_flags_lo = UINT64_C(1) << 6;
    /* Clear the hit recovery so the next tick can choose a spell. */
    npc->state_ticks = 0u;
    npc->combat_state = INQ_NPC_IDLE;
    inq_world_combat_tick(w);
    CHECK(w->hp < 500 && w->debuff_disease_ticks > 0u && w->debuff_curse_ticks > 0u);
    CHECK(npc->spell_cd > 0u);
    w->debuff_disease_ticks = w->debuff_curse_ticks = 0u;

    npc->spell_flags_lo = UINT64_C(1) << 9;
    for (size_t s = 0u; s < 5u; ++s) {
        npc->spell_cd = 0u;
        npc->state_ticks = 0u;
        npc->combat_state = INQ_NPC_IDLE;
        inq_world_combat_tick(w);
        CHECK(w->npc_count == (s < 4u ? s + 2u : 5u));
    }
    for (size_t i = 1u; i < w->npc_count; ++i)
        CHECK(w->npcs[i].hostile && w->npcs[i].is_synthetic && !w->npcs[i].dead);

    w->npc_count = 1u;
    *npc = (struct inq_world_npc){
        .id = "skret", .x = 140, .y = 100, .x_q16 = 140 * 65536, .y_q16 = 100 * 65536,
        .hp = 25, .max_hp = 100, .cowardice = 30, .vis_range = 320,
        .vis_speed_pct = 100u, .hostile = true
    };
    w->player_x = 100;
    w->player_x_q16 = 100 * 65536;
    CHECK(inq_world_npc_is_fleeing(npc));
    for (unsigned i = 0u; i < 6u; ++i)
        inq_world_combat_tick(w);
    CHECK(npc->x > 140);
    npc->hp = 80;
    CHECK(!inq_world_npc_is_fleeing(npc));

    *npc = (struct inq_world_npc){
        .id = "skret", .x = 140, .y = 100, .x_q16 = 140 * 65536, .y_q16 = 100 * 65536,
        .hp = 25, .max_hp = 100, .cowardice = 50, .vis_range = 320,
        .vis_speed_pct = 100u, .hostile = true
    };
    const uint64_t saved_tick = w->tick;
    w->tick = 1u;
    w->stealth_active = true;
    w->stealth_ticks = 60u;
    w->player_x = 20;
    w->player_y = 100;
    w->player_x_q16 = 20 * 65536;
    w->player_y_q16 = 100 * 65536;
    inq_world_combat_tick(w);
    CHECK(npc->x == 140 && !npc->moving);
    w->stealth_active = false;
    w->stealth_ticks = 0u;
    w->tick = saved_tick;

    CHECK(inq_world_script_var_set(w, "$party", "far_ally", 1));
    w->npc_count = 2u;
    w->npcs[1] = (struct inq_world_npc){
        .id = "far_ally", .x = 500, .y = 500,
        .x_q16 = 500 * 65536, .y_q16 = 500 * 65536,
        .hp = 100, .max_hp = 100
    };
    w->hp = 0;
    w->player_x = 100;
    w->player_y = 100;
    w->player_x_q16 = 100 * 65536;
    w->player_y_q16 = 100 * 65536;
    inq_world_combat_tick(w);
    CHECK(npc->x == 140 && !npc->moving);
    CHECK(inq_world_script_var_set(w, "$party", "far_ally", 0));
    w->hp = 500;
    w->npc_count = 1u;

    struct inq_world_audio_cue cue;
    while (inq_world_pop_audio_cue(w, &cue)) {
    }
    w->npc_count = 3u;
    *npc = (struct inq_world_npc){
        .x = 160, .y = 100, .hostile = true, .ai_flags = 0x45u, .hear_range = 120,
        .hp = 200, .max_hp = 200, .sfx_call_help = "skret/help"
    };
    w->npcs[1] = (struct inq_world_npc){.x = 220, .y = 100, .ai_flags = 0x40u};
    w->npcs[2] = (struct inq_world_npc){
        .x = 210, .y = 100, .ai_flags = 0x40u, .shop_type_mask = 1u
    };
    w->player_x = 128;
    w->player_x_q16 = 128 * 65536;
    CHECK(inq_world_combat_attack_npc(w, 0u));
    CHECK(npc->alerted && w->npcs[1].hostile && w->npcs[1].alerted && !w->npcs[2].hostile);
    bool heard_alert = false;
    while (inq_world_pop_audio_cue(w, &cue)) {
        if (cue.kind == INQ_SFX_NPC_ALERT)
            heard_alert = true;
    }
    CHECK(heard_alert);

    w->npc_count = 3u;
    w->attack_cd = 0;
    w->player_x = 128;
    w->player_y = 100;
    w->player_x_q16 = 128 * 65536;
    w->player_y_q16 = 100 * 65536;
    w->npcs[0] = (struct inq_world_npc){
        .x = 160, .y = 100, .hostile = true, .ai_flags = 0x45u, .hear_range = 600,
        .hp = 200, .max_hp = 200
    };
    w->npcs[1] = (struct inq_world_npc){.x = 600, .y = 100, .ai_flags = 0x40u};
    w->npcs[2] = (struct inq_world_npc){.x = 900, .y = 100, .ai_flags = 0x40u};
    CHECK(inq_world_combat_attack_npc(w, 0u));
    CHECK(w->npcs[0].alerted && w->npcs[1].hostile && w->npcs[1].alerted &&
          !w->npcs[2].hostile && !w->npcs[2].alerted);

    w->npc_count = 2u;
    w->ground_item_count = w->inventory_count = w->level_delta_count = 0u;
    w->hp = 500;
    w->player_x = w->player_y = 100;
    w->player_x_q16 = w->player_y_q16 = 100 * 65536;
    *npc = (struct inq_world_npc){
        .x = 130, .y = 100, .x_q16 = 130 * 65536, .y_q16 = 100 * 65536,
        .hostile = true, .hp = 30, .max_hp = 100, .shop_item_count = 2u,
        .shop_items = {"LektvarZivota", "HlavaGubringa"}
    };
    w->npcs[1] = (struct inq_world_npc){
        .x = 150, .y = 100, .x_q16 = 150 * 65536, .y_q16 = 100 * 65536,
        .map_index = 1u, .hp = 1, .max_hp = 100, .shop_type_mask = 1u,
        .shop_item_count = 1u, .shop_items = {"TestSword"}
    };
    inq_world_combat_tick(w);
    CHECK(npc->hp > 30 && npc->potion_cd > 0u && npc->shop_item_count == 1u);
    CHECK(strcmp(npc->shop_items[0], "HlavaGubringa") == 0);

    npc->hp = 1;
    w->str = 200;
    w->attack_cd = 0;
    CHECK(inq_world_combat_attack_npc(w, 0u));
    CHECK(npc->dead && w->ground_item_count == 1u);
    CHECK(w->ground_items[0].map_index == SIZE_MAX);
    CHECK(strcmp(w->ground_items[0].item_id, "HlavaGubringa") == 0);
    CHECK(click_at(w, w->ground_items[0].x - w->cam_x, w->ground_items[0].y - w->cam_y));
    inq_world_step(w, 800u, 600u);
    CHECK(w->ground_items[0].collected && w->inventory_count == 1u);
    CHECK(strcmp(w->inventory[0].item_id, "HlavaGubringa") == 0);
    for (size_t i = 0u; i < w->level_delta_count; ++i)
        CHECK(w->level_deltas[i].kind != 0u);

    w->attack_cd = 0;
    CHECK(inq_world_combat_attack_npc(w, 1u));
    CHECK(w->npcs[1].dead && w->ground_item_count == 1u);

    w->npc_count = 1u;
    CHECK(inq_world_script_var_set(w, "$party", "companion_test", 1));
    *npc = (struct inq_world_npc){
        .id = "companion_test", .hp = 100, .max_hp = 100,
        .spell_flags_lo = UINT64_C(1) << 43
    };
    w->hp = 100;
    w->max_hp = 500;
    inq_world_combat_tick(w);
    CHECK(w->hp > 100 && npc->spell_cd > 0u);

    w->player_x = w->player_y = 400;
    w->player_x_q16 = w->player_y_q16 = 400 * 65536;
    w->hp = 500;
    w->max_hp = 500;
    w->npc_count = 2u;
    w->npcs[0] = (struct inq_world_npc){
        .x = 120, .y = 100, .x_q16 = 120 * 65536, .y_q16 = 100 * 65536,
        .hp = 300, .max_hp = 300, .hostile = true, .vis_range = 320,
        .buff_reflect_ticks = 120u, .attack_cd = 200u
    };
    w->npcs[1] = (struct inq_world_npc){
        .id = "companion_test", .x = 100, .y = 100,
        .x_q16 = 100 * 65536, .y_q16 = 100 * 65536,
        .hp = 100, .max_hp = 100, .attack_min = 30, .attack_max = 30
    };
    inq_world_combat_tick(w);
    CHECK(w->npcs[0].hp < 300 && w->npcs[1].hp < 100 && w->hp == 500);

    w->npcs[0].hp = 300;
    w->npcs[0].buff_reflect_ticks = 120u;
    w->npcs[0].attack_cd = 200u;
    w->npcs[0].state_ticks = 0u;
    w->npcs[0].combat_state = INQ_NPC_IDLE;
    w->npc_count = 3u;
    w->npcs[1] = (struct inq_world_npc){
        .id = "companion_test", .is_summon = true, .summon_ticks = 60u,
        .x = 100, .y = 100, .x_q16 = 100 * 65536, .y_q16 = 100 * 65536,
        .hp = 1, .max_hp = 50, .attack_min = 30, .attack_max = 30
    };
    w->npcs[2] = (struct inq_world_npc){
        .id = "companion_test", .x = 100, .y = 120,
        .x_q16 = 100 * 65536, .y_q16 = 120 * 65536,
        .hp = 100, .max_hp = 100, .spell_cd = 5u, .attack_cd = 200u
    };
    inq_world_combat_tick(w);
    CHECK(w->npc_count == 2u && w->hp == 500 && w->npcs[1].spell_cd == 4u);

    w->player_x = w->player_y = 100;
    w->player_x_q16 = w->player_y_q16 = 100 * 65536;
    CHECK(inq_world_script_var_set(w, "$party", "companion_test", 0));
    w->npc_count = 2u;
    *npc = (struct inq_world_npc){
        .x = 300, .y = 200, .x_q16 = 300 * 65536, .y_q16 = 200 * 65536,
        .hp = 100, .max_hp = 100, .hostile = true, .vis_range = 400, .vis_speed_pct = 75u
    };
    w->npcs[1] = *npc;
    w->npcs[1].y = 300;
    w->npcs[1].y_q16 = 300 * 65536;
    w->npcs[1].vis_speed_pct = 150u;
    for (unsigned i = 0u; i < 4u; ++i)
        inq_world_combat_tick(w);
    CHECK(w->npcs[1].x < npc->x && npc->x < 300);

    const struct inq_mps_vert los_verts[] = {
        { 0, 0, 0u }, { 100, 0, 0u }, { 100, 100, 0u }, { 0, 100, 0u },
        { 110, 0, 0u }, { 210, 0, 0u }, { 210, 100, 0u }, { 110, 100, 0u }
    };
    const struct inq_mps_poly los_polys[] = {
        { .vert_start = 0u, .vert_count = 4u, .min_x = 0, .min_y = 0, .max_x = 100, .max_y = 100 },
        { .vert_start = 4u, .vert_count = 4u, .min_x = 110, .min_y = 0, .max_x = 210, .max_y = 100 }
    };
    w->level_mps.verts = malloc(sizeof los_verts);
    w->level_mps.polys = malloc(sizeof los_polys);
    CHECK(w->level_mps.verts != NULL && w->level_mps.polys != NULL);
    memcpy(w->level_mps.verts, los_verts, sizeof los_verts);
    memcpy(w->level_mps.polys, los_polys, sizeof los_polys);
    w->level_mps.vert_count = sizeof los_verts / sizeof los_verts[0];
    w->level_mps.poly_count = sizeof los_polys / sizeof los_polys[0];
    w->has_level_mps = true;
    while (inq_world_pop_audio_cue(w, &cue)) {
    }
    w->player_x = 50;
    w->player_y = 50;
    w->player_x_q16 = 50 * 65536;
    w->player_y_q16 = 50 * 65536;
    w->hp = 500;
    w->max_hp = 500;
    w->npc_count = 2u;
    w->npcs[0] = (struct inq_world_npc){
        .x = 150, .y = 50, .x_q16 = 150 * 65536, .y_q16 = 50 * 65536,
        .hp = 100, .max_hp = 100, .hostile = true, .ai_flags = 0x45u,
        .vis_range = 320, .hear_range = 200, .sfx_enemy_seen = "skret/seen"
    };
    w->npcs[1] = (struct inq_world_npc){
        .x = 180, .y = 50, .x_q16 = 180 * 65536, .y_q16 = 50 * 65536,
        .hp = 100, .max_hp = 100, .ai_flags = 0x40u
    };
    inq_world_combat_tick(w);
    CHECK(!w->npcs[0].alerted && !w->npcs[1].hostile && !w->npcs[1].alerted);
    while (inq_world_pop_audio_cue(w, &cue))
        CHECK(cue.kind != INQ_SFX_NPC_ALERT);

    w->player_x = 130;
    w->player_y = 50;
    w->player_x_q16 = 130 * 65536;
    w->player_y_q16 = 50 * 65536;
    inq_world_combat_tick(w);
    CHECK(w->npcs[0].alerted && w->npcs[1].hostile && w->npcs[1].alerted);
    heard_alert = false;
    while (inq_world_pop_audio_cue(w, &cue)) {
        if (cue.kind == INQ_SFX_NPC_ALERT)
            heard_alert = true;
    }
    CHECK(heard_alert);

    const char *gd = NULL;
    CHECK(probe_gamedata("01_levels.dat", &gd) == 0);
    if (gd) {
        gw = calloc(1u, sizeof *gw);
        CHECK(gw != NULL);
        CHECK(inq_world_init(gw, gd, "hillbrandt", false, 0, 0, 800u, 600u));

        const char *const ids[] = {"Vallarian", "Bafomet", "Gabriel", "skret_kopac"};
        const uint32_t spells[] = {18u, 9u, 69u};
        for (size_t i = 0u; i < sizeof ids / sizeof ids[0]; ++i) {
            const int32_t index = inq_world_spawn_hostile_summon(
                gw, ids[i], gw->player_x, gw->player_y);
            CHECK(index >= 0 && (size_t)index < gw->npc_count);
            const struct inq_world_npc *spawned = &gw->npcs[index];
            if (i < sizeof spells / sizeof spells[0]) {
                CHECK(inq_world_npc_has_spell(spawned, spells[i]));
            } else {
                CHECK(spawned->cowardice == 25);
                CHECK(spawned->sfx_call_help[0] != '\0' && spawned->sfx_enemy_seen[0] != '\0');
            }
        }
    }

    result = 0;
cleanup:
    inq_world_destroy(gw);
    free(gw);
    inq_world_destroy(w);
    free(w);
    return result;
}

static int test_inquisition_torture_and_trials(void)
{
    static const char inquisitor_dlg[] =
        "<P><N><text id=\"000\"/>"
        "<P><text id=\"001\"/><action>muc_init 1 klada_muz; muc_torture; eod</action></P>"
        "<P><text id=\"002\"/><action>muc_init 1 klada_zena; muc_torture; eod</action></P>"
        "<P><text id=\"003\"/><action>muc_init 1 stul_muz; muc_torture; eod</action></P>"
        "<P><text id=\"004\"/><action>muc_init 1 stul_zena; muc_torture; eod</action></P>"
        "<P><text id=\"005\"/><action>muc_init 1 skripec_muz; muc_torture; eod</action></P>"
        "<P><text id=\"006\"/><action>muc_init 1 skripec_zena; muc_torture; eod</action></P>"
        "<P><text id=\"007\"/><action>muc_init 1 panna_muz; muc_torture; eod</action></P>"
        "<P><text id=\"008\"/><action>muc_init 1 panna_zena; muc_torture; eod</action></P>"
        "<P><text id=\"009\"/><action>note Evidence01; muc_init hex hranice_muz; "
        "muc_execute; eod</action></P>"
        "<P><text id=\"010\"/><action>muc_init hex hranice_zena; muc_execute; "
        "muc_inittimer 2 hex hranice_nic; eod</action></P>"
        "<P><text id=\"011\"/><action>muc_init 1 nic; eod</action></P>"
        "<P><text id=\"012\"/><action>eod</action></P>"
        "</N></P>";
    static const char inquisitor_dlt[] =
        "<strings><string id=\"000\">Select an action.</string>"
        "<string id=\"001\">Stocks (male)</string><string id=\"002\">Stocks (female)</string>"
        "<string id=\"003\">Table (male)</string><string id=\"004\">Table (female)</string>"
        "<string id=\"005\">Rack (male)</string><string id=\"006\">Rack (female)</string>"
        "<string id=\"007\">Maiden (male)</string><string id=\"008\">Maiden (female)</string>"
        "<string id=\"009\">Record evidence and execute</string>"
        "<string id=\"010\">Execute and schedule pyre removal</string>"
        "<string id=\"011\">Release</string><string id=\"012\">Leave</string></strings>";
    static const char timerpyre_dlg[] =
        "<P><N><text id=\"000\"/><P><text id=\"001\"/><action>eod</action></P></N></P>";
    static const char timerpyre_dlt[] =
        "<strings><string id=\"000\">Awaiting pyre removal.</string>"
        "<string id=\"001\">Leave</string></strings>";
    const struct dialogue_archive_file files[] = {
        { "inquisitor_pri.dlg", inquisitor_dlg, sizeof inquisitor_dlg - 1u, DIALOGUE_DLG },
        { "inquisitor_pri.dlt", inquisitor_dlt, sizeof inquisitor_dlt - 1u, DIALOGUE_DLG },
        { "timerpyre_pri.dlg", timerpyre_dlg, sizeof timerpyre_dlg - 1u, DIALOGUE_DLG },
        { "timerpyre_pri.dlt", timerpyre_dlt, sizeof timerpyre_dlt - 1u, DIALOGUE_DLG },
    };
    int result = 1;
    struct inq_world *w = calloc(1u, sizeof *w);
    struct inq_world *gw = NULL;
    struct dialogue_archive_paths paths = {0};
    struct inq_world_save timer_sv = {0};

    CHECK(w != NULL);
    CHECK(mount_dialogue_archive(w, &paths, files, sizeof files / sizeof files[0]));
    strcpy(w->level_name, "muc1");
    strcpy(w->player_name, "Hero");
    w->level = 1;
    w->hp = w->max_hp = 100;
    w->player_class = INQ_CLASS_PRIEST;
    CHECK(inq_world_player_rank_tier(w) == 1u);
    CHECK(inq_world_set_player_rank_tier(w, 3u));
    CHECK(inq_world_player_rank_tier(w) == 3u);
    CHECK(strcmp(inq_world_player_rank_title(w), "Judge") == 0);
    CHECK(inq_world_set_player_rank_tier(w, 9u));
    CHECK(inq_world_player_rank_tier(w) == 4u);
    CHECK(strcmp(inq_world_player_rank_title(w), "Curial Inquisitor") == 0);
    CHECK(inq_world_set_player_rank_tier(w, 0u));
    CHECK(inq_world_player_rank_tier(w) == 1u);
    w->player_class = INQ_CLASS_PALADIN;
    CHECK(strcmp(inq_world_player_rank_title(w), "Knight") == 0);
    w->player_class = INQ_CLASS_THIEF;
    CHECK(strcmp(inq_world_player_rank_title(w), "Squire") == 0);
    w->player_class = INQ_CLASS_PRIEST;

    w->npc_count = 1u;
    w->npcs[0] = (struct inq_world_npc){ .id = "inquisitor", .dialogue = "inquisitor" };
    CHECK(inq_world_script_var_set(w, "$muc", "chamber_2", 1));
    CHECK(inq_world_muc_level_device(w, "muc2") == INQ_MUC_SKRIPEC_MALE);
    CHECK(inq_world_script_var_set(w, "$muc", "chamber_2", 2));
    CHECK(inq_world_muc_level_device(w, "muc2") == INQ_MUC_KLADA_MALE);
    CHECK(inq_world_script_var_set(w, "$muc", "chamber_2", 3));
    CHECK(inq_world_muc_level_device(w, "muc2") == INQ_MUC_PANNA_MALE);
    CHECK(inq_world_script_var_set(w, "$muc", "chamber_2", 4));
    CHECK(inq_world_muc_level_device(w, "muc2") == INQ_MUC_STUL_MALE);
    CHECK(inq_world_script_var_set(w, "$muc", "muc2", INQ_MUC_NONE));
    CHECK(inq_world_muc_level_device(w, "muc2") == INQ_MUC_NONE);

    for (unsigned i = 0u; i < 8u; ++i) {
        const uint8_t device = (uint8_t)(i + 1u);
        CHECK(inq_world_start_dialogue(w, 0u, 800u, 600u));
        CHECK(w->dlg.choice_count == 12u);
        CHECK(inq_world_dialogue_choose(w, i, 800u, 600u));
        CHECK(inq_world_muc_level_device(w, "muc1") == device);
        CHECK(w->muc_anim_kind == 1u && w->muc_anim_ticks == 90u &&
              w->muc_anim_device == device);
        char sound[16];
        snprintf(sound, sizeof sound, "muc_%u", i + 1u);
        CHECK(heard_script_sound(w, sound));
        CHECK(inq_world_inquisition_torture_count(w) == (int32_t)(i + 1u));
    }

    CHECK(inq_world_start_dialogue(w, 0u, 800u, 600u));
    CHECK(inq_world_dialogue_choose(w, 10u, 800u, 600u));
    CHECK(inq_world_muc_level_device(w, "muc1") == INQ_MUC_NONE);
    CHECK(w->muc_anim_kind == 0u && w->muc_anim_ticks == 0u);

    strcpy(w->level_name, "hex");
    CHECK(inq_world_start_dialogue(w, 0u, 800u, 600u));
    CHECK(inq_world_dialogue_choose(w, 8u, 800u, 600u));
    CHECK(inq_world_has_note(w, "Evidence01"));
    CHECK(inq_world_inquisition_evidence_count(w) == 1);
    CHECK(inq_world_muc_level_device(w, "hex") == INQ_MUC_PYRE_MALE);
    CHECK(heard_script_sound(w, "poprava_muz"));
    CHECK(w->muc_anim_kind == 2u && w->muc_anim_ticks == 450u);
    CHECK(inq_world_inquisition_execution_count(w) == 1);

    CHECK(inq_world_start_dialogue(w, 0u, 800u, 600u));
    CHECK(inq_world_dialogue_choose(w, 9u, 800u, 600u));
    CHECK(inq_world_muc_level_device(w, "hex") == INQ_MUC_PYRE_FEMALE);
    CHECK(heard_script_sound(w, "poprava_zena"));
    CHECK(w->muc_timer_ticks == 60u && w->muc_timer_device == INQ_MUC_NONE);
    CHECK(strcmp(w->muc_timer_level, "hex") == 0);

    w->npcs[0] = (struct inq_world_npc){ .id = "timerpyre", .dialogue = "timerpyre" };
    CHECK(inq_world_start_dialogue(w, 0u, 800u, 600u));
    CHECK(inq_world_dialogue_choose(w, 0u, 800u, 600u));
    for (unsigned i = 0u; i < 30u; ++i)
        inq_world_step(w, 800u, 600u);
    CHECK(w->muc_timer_ticks == 30u);
    const uint64_t timer_digest = inq_world_digest(w);
    w->muc_timer_ticks = 29u;
    CHECK(inq_world_digest(w) != timer_digest);
    w->muc_timer_ticks = 30u;
    w->muc_timer_device = INQ_MUC_PYRE_MALE;
    CHECK(inq_world_digest(w) != timer_digest);
    w->muc_timer_device = INQ_MUC_NONE;
    CHECK(inq_world_digest(w) == timer_digest);
    CHECK(inq_world_save_capture(w, &timer_sv));
    for (unsigned i = 0u; i < 30u; ++i)
        inq_world_step(w, 800u, 600u);
    CHECK(w->muc_timer_ticks == 0u);
    CHECK(inq_world_muc_level_device(w, "hex") == INQ_MUC_NONE);
    CHECK(inq_world_save_restore(w, &timer_sv, 800u, 600u));
    CHECK(inq_world_digest(w) == timer_digest);
    for (size_t i = 0u; i < w->script_flag_count; ++i) {
        CHECK(strcmp(w->script_flags[i].scope, "$muc_tm") != 0);
        CHECK(strcmp(w->script_flags[i].scope, "$muc_tl") != 0);
    }
    CHECK(w->muc_timer_ticks == 30u);
    CHECK(inq_world_muc_level_device(w, "hex") == INQ_MUC_PYRE_FEMALE);
    for (unsigned i = 0u; i < 30u; ++i)
        inq_world_step(w, 800u, 600u);
    CHECK(w->muc_timer_ticks == 0u);
    CHECK(inq_world_muc_level_device(w, "hex") == INQ_MUC_NONE);

    const char *gd = NULL;
    CHECK(probe_gamedata("01_levels.dat", &gd) == 0);
    if (gd) {
        const struct inq_world_create_opts opts = {
            .level_name = "muc1", .player_class = INQ_CLASS_PRIEST
        };
        gw = calloc(1u, sizeof *gw);
        CHECK(gw != NULL);
        CHECK(inq_world_init_ex(gw, gd, &opts, 800u, 600u));

        const char *const cells[] = { "cela 1", "cela 2", "cela 3" };
        for (size_t i = 0u; i < sizeof cells / sizeof cells[0]; ++i) {
            const struct inq_world_object *cell = find_inquisition_object(gw, cells[i]);
            CHECK(cell && cell->kind == INQ_OBJ_DOOR);
        }
        const struct inq_world_object *exit = find_inquisition_object(gw, "vstup");
        CHECK(exit && exit->kind == INQ_OBJ_PORTAL && strcmp(exit->script_tag, "Muceni") == 0);
        const struct inq_world_object *rack =
            find_inquisition_object(gw, "skripec_muz\\skripec_muz");
        CHECK(rack && rack->kind == INQ_OBJ_DIALOGUE && rack->muc_device == INQ_MUC_SKRIPEC_MALE);
        CHECK(!inq_world_object_is_active(gw, rack));

        CHECK(inq_world_script_var_set(gw, "", "_PraveSeMuci", 1));
        CHECK(inq_world_script_var_set(gw, "", "_MucitRiemanna", 1));
        CHECK(inq_world_script_var_set(gw, "$muc", "muc1", INQ_MUC_SKRIPEC_MALE));
        CHECK(inq_world_inquisition_session_active(gw));
        CHECK(inq_world_object_is_active(gw, rack));
        const struct inq_world_object *stocks = find_inquisition_object(gw, "klada_muz");
        CHECK(stocks && !inq_world_object_is_active(gw, stocks));

        gw->player_x = 387;
        gw->player_y = 288;
        gw->player_x_q16 = 387 * 65536;
        gw->player_y_q16 = 288 * 65536;
        inq_world_update_camera(gw, 800u, 600u);
        CHECK(click_at(gw, 387 - gw->cam_x, 288 - gw->cam_y));
        CHECK(gw->pending_kind == INQ_INTERACT_OBJECT &&
              gw->pending_index == exit - gw->objects);
        inq_world_step(gw, 800u, 600u);
        CHECK(gw->pending_kind == INQ_INTERACT_NONE);
        CHECK(strcmp(gw->level_name, "muc1") == 0);

        struct inq_world_audio_cue cue;
        while (inq_world_pop_audio_cue(gw, &cue)) {
        }
        gw->player_x = 398;
        gw->player_y = 468;
        gw->player_x_q16 = 398 * 65536;
        gw->player_y_q16 = 468 * 65536;
        inq_world_update_camera(gw, 800u, 600u);
        CHECK(click_at(gw, rack->x - gw->cam_x, rack->y - gw->cam_y));
        inq_world_step(gw, 800u, 600u);
        CHECK(gw->dlg.active && strcmp(gw->dlg.dlg_id, "muceni") == 0);
        CHECK(inq_world_dialogue_choose(gw, 0u, 800u, 600u));
        CHECK(gw->dlg.active && gw->dlg.choice_count == 2u);
        CHECK(inq_world_dialogue_choose(gw, 0u, 800u, 600u));
        CHECK(!gw->dlg.active && inq_world_inquisition_torture_count(gw) == 1);
        CHECK(gw->muc_anim_kind == 1u && gw->muc_anim_ticks == 90u);
        CHECK(heard_script_sound(gw, "muc_5"));

        CHECK(click_at(gw, rack->x - gw->cam_x, rack->y - gw->cam_y));
        inq_world_step(gw, 800u, 600u);
        CHECK(gw->dlg.active && strcmp(gw->dlg.dlg_id, "muceni") == 0);
        CHECK(inq_world_dialogue_choose(gw, 0u, 800u, 600u));
        CHECK(gw->dlg.active && gw->dlg.choice_count == 2u);
        CHECK(inq_world_dialogue_choose(gw, 1u, 800u, 600u));
        CHECK(!inq_world_inquisition_session_active(gw));
        CHECK(inq_world_muc_level_device(gw, "muc1") == INQ_MUC_NONE);
        CHECK(strcmp(gw->level_name, "hillbrandt") == 0);

        CHECK(inq_world_change_level(gw, "muc2", false, 0, 0, 800u, 600u));
        const struct inq_world_object *table = find_inquisition_object(gw, "stul_muz\\stul_muz");
        CHECK(table && table->kind == INQ_OBJ_DIALOGUE && table->muc_device == INQ_MUC_STUL_MALE);
        CHECK(inq_world_change_level(gw, "muc3", false, 0, 0, 800u, 600u));
        const struct inq_world_object *maiden = find_inquisition_object(gw, "panna_muz\\panna_muz");
        CHECK(maiden && maiden->kind == INQ_OBJ_DIALOGUE &&
              maiden->muc_device == INQ_MUC_PANNA_MALE);

        CHECK(inq_world_change_level(gw, "hex", false, 0, 0, 800u, 600u));
        CHECK(inq_world_script_var_set(gw, "$muc", "hex", INQ_MUC_PYRE_MALE));
        CHECK(inq_world_script_var_set(gw, "", "_PopravujeHrac", 0));
        CHECK(inq_world_script_var_set(gw, "", "_PopravujevHill", 1));
        const struct inq_world_object *pyre =
            find_inquisition_object(gw, "hex_hranice_muz\\hranice_muz");
        CHECK(pyre && pyre->kind == INQ_OBJ_DIALOGUE && inq_world_object_is_active(gw, pyre));
        const struct inq_world_object *stone = find_inquisition_object(gw, "UmrlciKamen");
        CHECK(stone && stone->kind == INQ_OBJ_DIALOGUE &&
              stone->muc_device == INQ_MUC_NONE && inq_world_object_is_active(gw, stone));
        gw->player_x = 1943;
        gw->player_y = 3034;
        gw->player_x_q16 = 1943 * 65536;
        gw->player_y_q16 = 3034 * 65536;
        inq_world_update_camera(gw, 800u, 600u);
        while (inq_world_pop_audio_cue(gw, &cue)) {
        }
        CHECK(click_at(gw, pyre->x - gw->cam_x, pyre->y - gw->cam_y));
        inq_world_step(gw, 800u, 600u);
        CHECK(gw->dlg.active && strcmp(gw->dlg.dlg_id, "popravy") == 0);
        CHECK(inq_world_dialogue_choose(gw, 0u, 800u, 600u));
        CHECK(!gw->dlg.active);
        CHECK(inq_world_inquisition_execution_count(gw) >= 1);
        CHECK(heard_script_sound(gw, "poprava_muz"));
        CHECK(gw->muc_anim_kind == 2u && gw->muc_timer_ticks == 450u);
        CHECK(gw->pending_movie_delay_ticks == 450u);
        for (unsigned i = 0u; i < 450u; ++i)
            inq_world_step(gw, 800u, 600u);
        CHECK(strcmp(gw->level_name, "hillbrandt") == 0);
        CHECK(inq_world_take_ui_action(gw) == INQ_WORLD_UI_PLAY_MOVIE);
        char movie[64];
        CHECK(inq_world_take_pending_movie(gw, movie, sizeof movie, NULL));
        CHECK(strcmp(movie, "movie02.wmv") == 0);
        CHECK(inq_world_muc_level_device(gw, "hex") == INQ_MUC_NONE);
    }

    result = 0;
cleanup:
    inq_world_save_free(&timer_sv);
    inq_world_destroy(gw);
    free(gw);
    return cleanup_dialogue_archive(w, &paths, result);
}

static const struct inq_world_travel_target *find_travel_target(
    const struct inq_world_travel_target *targets, size_t count, const char *level_name)
{
    for (size_t i = 0u; i < count; ++i) {
        if (strcmp(targets[i].level_name, level_name) == 0)
            return &targets[i];
    }
    return NULL;
}

static int test_three_class_acts_and_endings(void)
{
    int result = 1;
    struct inq_world *w = NULL;
    struct inq_world *w2 = NULL;
    const enum inq_player_class classes[3] = { INQ_CLASS_PALADIN, INQ_CLASS_PRIEST, INQ_CLASS_THIEF };
    const unsigned magic_tiers[3] = { 2u, 4u, 3u };
    const char *const shared_dialogues[] = {
        "arthamon", "azrael", "bafomet", "arviasovoutociste",
        "bartholomeus", "blutenreich", "decard"
    };
    const struct {
        const char *level_name;
        unsigned act;
    } travel_acts[] = {
        { "hex", 1u }, { "dcs", 1u }, { "mc_dol", 1u },
        { "gpc", 2u }, { "gln_temple", 2u }, { "lf_keep", 2u }, { "gos1", 2u },
        { "aex", 3u }, { "rc", 3u }, { "cs_citadel", 3u }, { "sch_were", 3u }
    };
    const char *const unlock_levels[] = { "gatzburg_vychod", "gln_temple", "alvaron_sz", "rc" };

    const char *gd = NULL;
    CHECK(probe_gamedata("01_levels.dat", &gd) == 0);
    if (gd) {
        for (size_t i = 0u; i < sizeof classes / sizeof classes[0]; ++i) {
            const enum inq_player_class cls = classes[i];
            const struct inq_world_create_opts opts = {
                .level_name = "hillbrandt", .player_class = cls
            };
            w = calloc(1u, sizeof *w);
            CHECK(w != NULL);
            CHECK(inq_world_init_ex(w, gd, &opts, 800u, 600u));
            CHECK(inq_world_current_act(w) == 1u);
            CHECK(w->log_count > 0u && w->str_quest_written[0] != '\0' &&
                  strcmp(w->log_lines[0], w->str_quest_written) == 0);
            CHECK(inq_world_class_max_magic_tier(cls) == magic_tiers[i]);

            for (size_t j = 0u; j < sizeof shared_dialogues / sizeof shared_dialogues[0]; ++j) {
                const char *stem = shared_dialogues[j];
                CHECK(inq_world_start_object_dialogue(w, stem, stem, 800u, 600u));
                inq_world_dialogue_close(w);
            }
            const bool thief_dialogue = inq_world_start_object_dialogue(
                w, "vojak_vedlejsi", "vojak_vedlejsi", 800u, 600u);
            CHECK(thief_dialogue == (cls == INQ_CLASS_THIEF));
            if (thief_dialogue)
                inq_world_dialogue_close(w);

            struct inq_world_travel_target targets[64];
            size_t count = inq_world_list_travel_targets(w, targets, 64u);
            CHECK(count == 34u);
            unsigned act_counts[4] = { 0u };
            for (size_t j = 0u; j < count; ++j) {
                CHECK(targets[j].act >= 1u && targets[j].act <= 3u);
                ++act_counts[targets[j].act];
            }
            CHECK(act_counts[1] == 10u && act_counts[2] == 13u && act_counts[3] == 11u);
            for (size_t j = 0u; j < sizeof travel_acts / sizeof travel_acts[0]; ++j) {
                const struct inq_world_travel_target *target =
                    find_travel_target(targets, count, travel_acts[j].level_name);
                CHECK(target && target->act == travel_acts[j].act);
            }

            CHECK(inq_world_script_var_set(w, "", "_vislevel_gatzburg_vychod", 1));
            CHECK(inq_world_script_var_set(w, "", "_vislevel_gln_temple", 1));
            CHECK(inq_world_script_var_set(w, "", "_vislevel_alvaron_sz", 1));
            CHECK(inq_world_script_var_set(w, "", "_vislevel_rc", 1));
            count = inq_world_list_travel_targets(w, targets, 64u);
            CHECK(count == 34u);
            for (size_t j = 0u; j < sizeof unlock_levels / sizeof unlock_levels[0]; ++j) {
                const struct inq_world_travel_target *target =
                    find_travel_target(targets, count, unlock_levels[j]);
                CHECK(target && target->unlocked);
            }

            CHECK(inq_world_change_level(w, "gatzburg_vychod", false, 0, 0, 800u, 600u));
            CHECK(inq_world_current_act(w) == 2u);
            CHECK(inq_world_change_level(w, "alvaron_sz", false, 0, 0, 800u, 600u));
            CHECK(inq_world_current_act(w) == 3u);
            CHECK(inq_world_change_level(w, "rt4", false, 0, 0, 800u, 600u));
            CHECK(inq_world_current_act(w) == 3u);

            char movie[sizeof w->pending_movie];
            CHECK(inq_world_script_var_set(w, "", "_FinalniRozhodnuti", 1));
            CHECK(inq_world_script_var_set(w, "", "_AzraelMrtev", 1));
            CHECK(inq_world_script_var_set(w, "", "PrvniDialog", 0));
            (void)inq_world_take_ui_action(w);
            (void)inq_world_take_pending_movie(w, movie, sizeof movie, NULL);
            CHECK(inq_world_start_object_dialogue(w, "ludvik", "ludvik", 800u, 600u));
            for (unsigned s = 0u; s < 16u && w->dlg.active; ++s)
                CHECK(inq_world_dialogue_choose(w, 0u, 800u, 600u));
            CHECK(!w->dlg.active);
            CHECK(inq_world_take_ui_action(w) == INQ_WORLD_UI_QUIT_GAME);
            CHECK(inq_world_take_pending_movie(w, movie, sizeof movie, NULL));
            CHECK(strcmp(movie, "movie03.wmv") == 0);

            const struct inq_world_create_opts ending_opts = {
                .level_name = "rt4", .player_class = cls
            };
            w2 = calloc(1u, sizeof *w2);
            CHECK(w2 != NULL);
            CHECK(inq_world_init_ex(w2, gd, &ending_opts, 800u, 600u));
            CHECK(inq_world_script_var_set(w2, "", "_FinalniRozhodnuti", 2));
            CHECK(inq_world_script_var_set(w2, "", "_GabrielMrtev", 1));
            CHECK(inq_world_script_var_set(w2, "", "PrvniDialog", 0));
            CHECK(inq_world_start_object_dialogue(w2, "ludvik", "ludvik", 800u, 600u));
            for (unsigned s = 0u; s < 16u && w2->dlg.active; ++s)
                CHECK(inq_world_dialogue_choose(w2, 0u, 800u, 600u));
            CHECK(!w2->dlg.active);
            CHECK(inq_world_take_ui_action(w2) == INQ_WORLD_UI_QUIT_GAME);
            CHECK(inq_world_take_pending_movie(w2, movie, sizeof movie, NULL));
            CHECK(strcmp(movie, "movie03.wmv") == 0);

            inq_world_destroy(w2);
            free(w2);
            w2 = NULL;
            inq_world_destroy(w);
            free(w);
            w = NULL;
        }
    }

    result = 0;
cleanup:
    inq_world_destroy(w2);
    free(w2);
    inq_world_destroy(w);
    free(w);
    return result;
}

static int test_map_scripts_switches_hazards_and_minecart(void)
{
    int result = 1;
    struct inq_world *w = NULL;
    struct inq_world *gw = NULL;
    struct inq_world_save haz_sv = {0};
    const struct inq_world_object objects[] = {
        { .kind = INQ_OBJ_SCRIPT, .name = "LeverDual", .target_name = "Brana I,J",
          .is_switch = true, .x = 110, .y = 100, .interact_x = 110, .interact_y = 100,
          .map_index = 0u },
        { .kind = INQ_OBJ_DOOR, .name = "Brana I",
          .x = 300, .y = 300, .interact_x = 300, .interact_y = 300, .map_index = 1u },
        { .kind = INQ_OBJ_DOOR, .name = "Brana J",
          .x = 340, .y = 300, .interact_x = 340, .interact_y = 300, .map_index = 2u },
        { .kind = INQ_OBJ_SCRIPT, .name = "ShrineTest",
          .x = 120, .y = 100, .interact_x = 120, .interact_y = 100, .map_index = 3u },
        { .kind = INQ_OBJ_CONTAINER, .name = "Truhla 0", .script_tag = "AmbushTag",
          .trapped = true, .trap_difficulty = 20u, .trap_damage = 10,
          .x = 130, .y = 100, .interact_x = 130, .interact_y = 100, .map_index = 4u },
        { .kind = INQ_OBJ_CONTAINER, .name = "Truhla 1", .script_tag = "AmbushTag1",
          .trapped = true, .trap_difficulty = 5u, .trap_damage = 10,
          .x = 140, .y = 100, .interact_x = 140, .interact_y = 100, .map_index = 5u },
        { .kind = INQ_OBJ_HAZARD, .trap_damage = 40, .trap_kind = INQ_DMG_FIRE,
          .x = 500, .y = 500, .interact_x = 500, .interact_y = 500, .map_index = 6u },
        { .kind = INQ_OBJ_HAZARD, .is_falling_bridge = true, .trap_damage = 60,
          .x = 700, .y = 700, .interact_x = 700, .interact_y = 700, .map_index = 7u },
        { .kind = INQ_OBJ_SCRIPT, .name = "LeverFail", .target_name = "Brana I",
          .is_switch = true, .x = 150, .y = 100, .interact_x = 150, .interact_y = 100,
          .map_index = 8u }
    };
    const struct {
        const char *name;
        const char *text;
    } scripts[] = {
        { "ShrineTest", "if (_shrine_cnt < 2) then (addskillpts 1; _shrine_cnt = _shrine_cnt +1;) else (heal -50;)" },
        { "AmbushTag", "if (isopen Truhla\\ 0 & istrapped Truhla\\ 0) then (addbeing ambusher 200 200;)" },
        { "AmbushTag1", "if (isopen Truhla\\ 1 & istrapped Truhla\\ 1) then (addbeing ambusher2 220 220;)" },
        { "LeverFail", "if (isopen LeverFail) then (addexp 10; getmoney 999999;)" }
    };

    w = calloc(1u, sizeof *w);
    CHECK(w != NULL);
    strcpy(w->level_name, "syn");
    w->world_max_x = w->world_max_y = 1000;
    w->player_x = w->player_y = 100;
    w->player_x_q16 = w->player_y_q16 = 100 * INT64_C(65536);
    w->hp = w->max_hp = 300;
    w->container_obj_index = -1;
    w->objects = malloc(sizeof objects);
    CHECK(w->objects != NULL);
    memcpy(w->objects, objects, sizeof objects);
    w->object_count = w->object_cap = sizeof objects / sizeof objects[0];

    w->has_level_map = true;
    const size_t script_count = sizeof scripts / sizeof scripts[0];
    w->level_map.scripts = calloc(script_count, sizeof *w->level_map.scripts);
    CHECK(w->level_map.scripts != NULL);
    w->level_map.script_count = script_count;
    for (size_t i = 0u; i < script_count; ++i) {
        struct inq_map_script *script = &w->level_map.scripts[i];
        strcpy(script->name, scripts[i].name);
        script->utf8_len = strlen(scripts[i].text);
        script->utf8 = malloc(script->utf8_len + 1u);
        CHECK(script->utf8 != NULL);
        memcpy(script->utf8, scripts[i].text, script->utf8_len + 1u);
    }

    CHECK(click_at(w, 110, 100));
    inq_world_step(w, 800u, 600u);
    CHECK(w->objects[0].opened && w->objects[1].opened && w->objects[2].opened);
    CHECK(click_at(w, 110, 100));
    inq_world_step(w, 800u, 600u);
    CHECK(!w->objects[0].opened && !w->objects[1].opened && !w->objects[2].opened);
    const size_t pre_deltas = w->level_delta_count;
    CHECK(click_at(w, 150, 100));
    inq_world_step(w, 800u, 600u);
    CHECK(w->exp == 0 && !w->objects[8].opened && !w->objects[1].opened &&
          w->level_delta_count == pre_deltas &&
          inq_world_script_var_get(w, "$obj:syn", "leverfail") == 0);

    w->hp = 200;
    const int32_t points = inq_world_skill_points(w);
    for (int32_t gain = 1; gain <= 2; ++gain) {
        CHECK(click_at(w, 120, 100));
        inq_world_step(w, 800u, 600u);
        CHECK(inq_world_skill_points(w) == points + gain && w->hp == 200);
    }
    CHECK(click_at(w, 120, 100));
    inq_world_step(w, 800u, 600u);
    CHECK(inq_world_skill_points(w) == points + 2 && w->hp == 150);

    CHECK(inq_world_script_var_set(w, "$skill", "traps", 1));
    int32_t hp = w->hp;
    CHECK(click_at(w, 130, 100));
    inq_world_step(w, 800u, 600u);
    CHECK(w->objects[4].opened && w->hp == hp - 10);
    CHECK(w->npc_count == 1u && strcmp(w->npcs[0].id, "ambusher") == 0);
    inq_world_container_close(w);
    (void)inq_world_take_ui_action(w);

    CHECK(inq_world_script_var_set(w, "$skill", "traps", 20));
    hp = w->hp;
    CHECK(click_at(w, 140, 100));
    inq_world_step(w, 800u, 600u);
    CHECK(w->objects[5].opened && !w->objects[5].trapped && w->hp == hp);
    CHECK(w->npc_count == 1u);
    inq_world_container_close(w);
    (void)inq_world_take_ui_action(w);

    w->player_x = w->player_y = 500;
    w->player_x_q16 = w->player_y_q16 = 500 * INT64_C(65536);
    inq_world_step(w, 800u, 600u);
    CHECK(w->hp == hp - 40 && w->hazard_tick_cd == 30u);
    const uint64_t hazard_digest = inq_world_digest(w);
    w->hazard_tick_cd = 0u;
    CHECK(inq_world_digest(w) != hazard_digest);
    w->hazard_tick_cd = 30u;
    CHECK(w->objects[4].triggered && !w->objects[7].triggered && !w->objects[0].opened);
    CHECK(inq_world_save_capture(w, &haz_sv));
    w->hazard_tick_cd = 0u;
    w->objects[4].triggered = false;
    w->objects[7].triggered = true;
    w->objects[0].opened = true;
    CHECK(inq_world_save_restore(w, &haz_sv, 800u, 600u));
    CHECK(w->objects[4].triggered && !w->objects[7].triggered && !w->objects[0].opened);
    for (size_t i = 0u; i < w->script_flag_count; ++i)
        CHECK(strcmp(w->script_flags[i].scope, "$haz") != 0);
    CHECK(w->hazard_tick_cd == 30u && inq_world_digest(w) == hazard_digest);

    hp = w->hp;
    w->buff_levitation_ticks = 60u;
    w->hazard_tick_cd = 0u;
    inq_world_step(w, 800u, 600u);
    CHECK(w->hp == hp && w->hazard_tick_cd == 30u);

    w->player_x = w->player_y = 700;
    w->player_x_q16 = w->player_y_q16 = 700 * INT64_C(65536);
    w->buff_levitation_ticks = 0u;
    w->hazard_tick_cd = 0u;
    inq_world_step(w, 800u, 600u);
    CHECK(w->hp == hp - 60 && w->objects[7].triggered);
    hp = w->hp;
    w->hazard_tick_cd = 0u;
    inq_world_step(w, 800u, 600u);
    CHECK(w->hp == hp);

    const char *gd = NULL;
    CHECK(probe_gamedata("01_levels.dat", &gd) == 0);
    if (!gd) {
        result = 0;
        goto cleanup;
    }

    const struct inq_world_create_opts opts = {
        .level_name = "im1", .player_class = INQ_CLASS_PRIEST
    };
    gw = calloc(1u, sizeof *gw);
    CHECK(gw != NULL);
    CHECK(inq_world_init_ex(gw, gd, &opts, 800u, 600u));

    const struct inq_world_object *web = find_inquisition_object(gw, "pavucina 1");
    const struct inq_world_object *vozik = find_inquisition_object(gw, "vozik");
    CHECK(web && web->kind == INQ_OBJ_DOOR);
    CHECK(vozik && vozik->kind == INQ_OBJ_SCRIPT && vozik->is_switch);
    gw->player_x = vozik->interact_x;
    gw->player_y = vozik->interact_y;
    gw->player_x_q16 = (int64_t)gw->player_x * INT64_C(65536);
    gw->player_y_q16 = (int64_t)gw->player_y * INT64_C(65536);
    inq_world_update_camera(gw, 800u, 600u);
    CHECK(click_at(gw, vozik->x - gw->cam_x, vozik->y - gw->cam_y));
    inq_world_step(gw, 800u, 600u);
    CHECK(vozik->opened);
    CHECK(inq_world_script_var_get(gw, "$obj:im1", "pruraz voziku") == 1);

    CHECK(inq_world_change_level(gw, "im2", false, 0, 0, 800u, 600u));
    const struct inq_world_object *secret = find_inquisition_object(gw, "TajneDvereC");
    const struct inq_world_object *pole = find_inquisition_object(gw, "Pole01");
    const struct inq_world_object *bridge = find_inquisition_object(gw, "Padajici most");
    CHECK(secret && secret->kind == INQ_OBJ_DOOR);
    CHECK(pole && pole->kind == INQ_OBJ_HAZARD && pole->trap_damage == 50);
    CHECK(bridge && bridge->kind == INQ_OBJ_HAZARD && bridge->is_falling_bridge);
    gw->npc_count = 0u;
    gw->hp = gw->max_hp = 500;
    gw->player_x = bridge->x;
    gw->player_y = bridge->y;
    gw->player_x_q16 = (int64_t)gw->player_x * INT64_C(65536);
    gw->player_y_q16 = (int64_t)gw->player_y * INT64_C(65536);
    inq_world_step(gw, 800u, 600u);
    CHECK(gw->hp < 500 && bridge->triggered);
    hp = gw->hp;
    for (unsigned tick = 0u; tick < 35u; ++tick) {
        inq_world_step(gw, 800u, 600u);
        CHECK(gw->hp >= hp);
    }
    CHECK(gw->hazard_tick_cd == 0u);

    CHECK(inq_world_change_level(gw, "dc1", false, 0, 0, 800u, 600u));
    const struct inq_world_object *lava = find_inquisition_object(gw, "Lavove pole");
    const struct inq_world_object *paka = find_inquisition_object(gw, "PakaA");
    CHECK(lava && lava->kind == INQ_OBJ_HAZARD && lava->trap_damage == 200 &&
          lava->trap_kind == INQ_DMG_FIRE);
    CHECK(paka && paka->kind == INQ_OBJ_SCRIPT && paka->is_switch &&
          strcmp(paka->script_tag, "Paky") == 0);
    gw->npc_count = 0u;
    gw->player_x = lava->x;
    gw->player_y = lava->y;
    gw->player_x_q16 = (int64_t)gw->player_x * INT64_C(65536);
    gw->player_y_q16 = (int64_t)gw->player_y * INT64_C(65536);
    gw->hp = gw->max_hp = 1000;
    gw->hazard_tick_cd = 0u;
    inq_world_step(gw, 800u, 600u);
    CHECK(gw->hp < 1000);
    gw->buff_levitation_ticks = 60u;
    gw->hazard_tick_cd = 0u;
    const int32_t hp_lev = gw->hp;
    inq_world_step(gw, 800u, 600u);
    CHECK(gw->hp == hp_lev);
    gw->buff_levitation_ticks = 0u;

    CHECK(inq_world_change_level(gw, "cd3", false, 0, 0, 800u, 600u));
    gw->npc_count = 0u;
    paka = find_inquisition_object(gw, "PakaA");
    CHECK(paka != NULL);
    gw->player_x = paka->x;
    gw->player_y = paka->y;
    gw->player_x_q16 = (int64_t)gw->player_x * INT64_C(65536);
    gw->player_y_q16 = (int64_t)gw->player_y * INT64_C(65536);
    inq_world_update_camera(gw, 800u, 600u);
    CHECK(click_at(gw, paka->x - gw->cam_x, paka->y - gw->cam_y));
    inq_world_step(gw, 800u, 600u);
    const struct inq_world_object *gate_a = find_inquisition_object(gw, "Brana A");
    CHECK(paka->opened && gate_a && gate_a->opened);

    const struct inq_world_object *portal = find_inquisition_object(gw, "cd3 tel");
    CHECK(portal != NULL);
    gw->player_x = portal->x;
    gw->player_y = portal->y;
    gw->player_x_q16 = (int64_t)gw->player_x * INT64_C(65536);
    gw->player_y_q16 = (int64_t)gw->player_y * INT64_C(65536);
    inq_world_update_camera(gw, 800u, 600u);
    CHECK(click_at(gw, portal->x - gw->cam_x, portal->y - gw->cam_y));
    inq_world_step(gw, 800u, 600u);
    CHECK(strcmp(gw->level_name, "cd3") == 0);
    CHECK(inq_world_script_var_set(gw, "", "_TruncquilliusZatcen", 1));
    CHECK(click_at(gw, portal->x - gw->cam_x, portal->y - gw->cam_y));
    inq_world_step(gw, 800u, 600u);
    CHECK(strcmp(gw->level_name, "cd1") == 0);

    CHECK(inq_world_change_level(gw, "col3a", false, 0, 0, 800u, 600u));
    const struct inq_world_object *krystal = find_inquisition_object(gw, "Krystal");
    CHECK(krystal != NULL);
    gw->hp = 50;
    gw->max_hp = 300;
    gw->player_x = krystal->interact_x;
    gw->player_y = krystal->interact_y;
    gw->player_x_q16 = (int64_t)gw->player_x * INT64_C(65536);
    gw->player_y_q16 = (int64_t)gw->player_y * INT64_C(65536);
    inq_world_update_camera(gw, 800u, 600u);
    CHECK(click_at(gw, krystal->x - gw->cam_x, krystal->y - gw->cam_y));
    inq_world_step(gw, 800u, 600u);
    CHECK(gw->hp == 300 && !krystal->triggered);
    CHECK(inq_world_script_var_set(gw, "", "_YrrmaxiusMrtev", 1));
    CHECK(click_at(gw, krystal->x - gw->cam_x, krystal->y - gw->cam_y));
    inq_world_step(gw, 800u, 600u);
    CHECK(strcmp(gw->level_name, "gln_coll") == 0);

    CHECK(inq_world_change_level(gw, "rcst2", false, 0, 0, 800u, 600u));
    const struct inq_world_object *pg = find_inquisition_object(gw, "PakaG");
    const struct inq_world_object *gate = find_inquisition_object(gw, "Brana I,J");
    CHECK(pg && gate);
    gw->player_x = pg->interact_x;
    gw->player_y = pg->interact_y;
    gw->player_x_q16 = (int64_t)gw->player_x * INT64_C(65536);
    gw->player_y_q16 = (int64_t)gw->player_y * INT64_C(65536);
    inq_world_update_camera(gw, 800u, 600u);
    CHECK(click_at(gw, pg->x - gw->cam_x, pg->y - gw->cam_y));
    inq_world_step(gw, 800u, 600u);
    CHECK(pg->opened && gate->opened);

    CHECK(inq_world_change_level(gw, "sew", false, 0, 0, 800u, 600u));
    const struct inq_world_object *d1 = find_inquisition_object(gw, "Dvere1");
    CHECK(d1 && d1->kind == INQ_OBJ_DOOR);

    result = 0;
cleanup:
    inq_world_save_free(&haz_sv);
    inq_world_destroy(gw);
    free(gw);
    inq_world_destroy(w);
    free(w);
    return result;
}

static int test_l309_books_maps_ini(void)
{
    int result = 1;
    struct inq_world *w = NULL;
    struct inq_world *w2 = NULL;
    struct inq_world_save sv = {0};

    w = calloc(1u, sizeof *w);
    CHECK(w != NULL);
    CHECK(!inq_world_load_gfx_ini(NULL, NULL));
    CHECK(!inq_world_load_gfx_ini(w, "missing-l309-test/GFX.ini"));
    const int32_t default_sway = inq_world_tree_sway_px(NULL, 1u, 50u);
    CHECK(inq_world_tree_sway_px(NULL, 1u, 50u) == default_sway);
    CHECK(!inq_world_automap_cell_revealed(w, INQ_AUTOMAP_FOG_W, 0u));
    CHECK(!inq_world_open_act_banner(w, 0u));
    CHECK(!inq_world_open_act_banner(w, 4u));
    CHECK(inq_world_open_act_banner(w, 2u));
    CHECK(inq_world_take_act_banner(w) == 2u);
    CHECK(inq_world_take_act_banner(w) == 0u);
    CHECK(w->act_banner == 2u);
    inq_world_close_act_banner(w);
    CHECK(w->act_banner == 0u);
    CHECK(strcmp(inq_world_level_display_name(w, NULL), "") == 0);

    w->has_map_mapping = true;
    w->map_w1x = 100;
    w->map_w1y = 200;
    w->map_m1x = 10;
    w->map_m1y = 20;
    w->map_w2x = 500;
    w->map_w2y = 600;
    w->map_m2x = 410;
    w->map_m2y = 420;
    int32_t mx = 0;
    int32_t my = 0;
    inq_world_automap_world_to_uv(w, 100, 200, &mx, &my);
    CHECK(mx == 10 && my == 20);
    inq_world_automap_world_to_uv(w, 500, 600, &mx, &my);
    CHECK(mx == 410 && my == 420);

    inq_world_destroy(w);
    free(w);
    w = NULL;

    const char *gd = NULL;
    CHECK(probe_gamedata("01_levels.dat", &gd) == 0);
    if (!gd) {
        result = 0;
        goto cleanup;
    }

    w = calloc(1u, sizeof *w);
    CHECK(w != NULL);
    CHECK(inq_world_init(w, gd, "hillbrandt", false, 0, 0, 800u, 600u));
    CHECK(w->has_gfx_ini && w->gfx_ini.tree_anim_basic_swing == 14000 &&
          w->gfx_ini.create_log_file == 0);
    const int32_t sway = inq_world_tree_sway_px(w, 7u, 1000u);
    CHECK(inq_world_tree_sway_px(w, 7u, 1000u) == sway);
    CHECK(inq_world_level_display_name(w, "hillbrandt")[0] != '\0');

    size_t c0 = 0u;
    for (uint32_t y = 0u; y < INQ_AUTOMAP_FOG_H; ++y) {
        for (uint32_t x = 0u; x < INQ_AUTOMAP_FOG_W; ++x)
            c0 += inq_world_automap_cell_revealed(w, x, y);
    }
    CHECK(c0 > 0u);
    inq_world_reveal_automap(w, 200, 200);
    size_t c1 = 0u;
    for (uint32_t y = 0u; y < INQ_AUTOMAP_FOG_H; ++y) {
        for (uint32_t x = 0u; x < INQ_AUTOMAP_FOG_W; ++x)
            c1 += inq_world_automap_cell_revealed(w, x, y);
    }
    CHECK(c1 > c0);

    /* F-010: Lore Book Reader. */
    CHECK(inq_world_add_inventory(w, "KronikaKillian", NULL, 1u));
    const size_t idx = w->inventory_count - 1u;
    CHECK(inq_world_item_is_readable(w, idx));
    CHECK(inq_world_use_or_equip_inv(w, idx));
    CHECK(idx < w->inventory_count && w->inventory[idx].count == 1u);
    CHECK(w->book_open);
    CHECK(inq_world_take_ui_action(w) == INQ_WORLD_UI_BOOK);
    CHECK(inq_world_book_title(w)[0] != '\0');
    CHECK(inq_world_book_body(w)[0] != '\0');
    inq_world_close_book(w);
    CHECK(!w->book_open);
    CHECK(inq_world_set_inv_unidentified(w, idx, true));
    CHECK(!inq_world_item_is_readable(w, idx) && !inq_world_open_book(w, idx));
    CHECK(inq_world_set_inv_unidentified(w, idx, false));

    CHECK(inq_world_add_inventory(w, "MagickaKniha1", NULL, 1u));
    const size_t m_idx = w->inventory_count - 1u;
    CHECK(inq_world_item_is_readable(w, m_idx));
    CHECK(inq_world_open_book(w, m_idx));
    CHECK(w->book_open && m_idx < w->inventory_count && w->inventory[m_idx].count == 1u);
    inq_world_close_book(w);
    (void)inq_world_take_ui_action(w);
    CHECK(!inq_world_magic_school_unlocked(w, INQ_MAGIC_DIVINE));
    CHECK(inq_world_use_or_equip_inv(w, m_idx));
    CHECK(inq_world_magic_school_unlocked(w, INQ_MAGIC_DIVINE));
    CHECK(w->inventory_count == m_idx);

    /* F-025: World map travel, calibration and act banners. */
    CHECK(!inq_world_travel_to_target(w, "gatzburg_vychod", 800u, 600u));
    CHECK(inq_world_script_var_set(w, "", "_vislevel_gatzburg_vychod", 1));
    CHECK(inq_world_travel_to_target(w, "gatzburg_vychod", 800u, 600u));
    CHECK(strcmp(w->level_name, "gatzburg_vychod") == 0);
    CHECK(inq_world_current_act(w) == 2u);
    CHECK(w->pending_ui_action == INQ_WORLD_UI_NONE);
    CHECK(inq_world_take_act_banner(w) == 2u);
    CHECK(inq_world_take_act_banner(w) == 0u);

    inq_world_reveal_automap(w, 200, 200);
    inq_world_reveal_automap(w, 99999, 99999);
    const uint64_t d2 = inq_world_digest(w);
    CHECK(inq_world_save_capture(w, &sv));
    bool has_fog_flag = false;
    for (size_t i = 0u; i < sv.script_flag_count; ++i)
        has_fog_flag |= (strcmp(sv.script_flags[i].scope, "$fog") == 0);
    CHECK(has_fog_flag);

    w2 = calloc(1u, sizeof *w2);
    CHECK(w2 != NULL);
    CHECK(inq_world_init_from_save(w2, gd, &sv, 800u, 600u));
    CHECK(inq_world_digest(w2) == d2 && !w2->act_banner_pending && !w2->book_open);
    CHECK(memcmp(w2->automap_fog, w->automap_fog, sizeof w->automap_fog) == 0);
    CHECK(inq_world_automap_cell_revealed(w2, INQ_AUTOMAP_FOG_W - 1u, INQ_AUTOMAP_FOG_H - 1u));
    for (size_t i = 0u; i < w2->script_flag_count; ++i)
        CHECK(strcmp(w2->script_flags[i].scope, "$fog") != 0);

    inq_world_destroy(w2);
    memset(w2, 0, sizeof *w2);
    CHECK(inq_world_init(w2, gd, "hillbrandt", false, 0, 0, 800u, 600u));
    memset(w2->automap_fog, 0xffu, sizeof w2->automap_fog);
    CHECK(inq_world_save_restore(w2, &sv, 800u, 600u));
    CHECK(inq_world_digest(w2) == d2 && !w2->act_banner_pending && !w2->book_open);
    CHECK(memcmp(w2->automap_fog, w->automap_fog, sizeof w->automap_fog) == 0);
    CHECK(inq_world_automap_cell_revealed(w2, INQ_AUTOMAP_FOG_W - 1u, INQ_AUTOMAP_FOG_H - 1u));
    for (size_t i = 0u; i < w2->script_flag_count; ++i)
        CHECK(strcmp(w2->script_flags[i].scope, "$fog") != 0);

    inq_world_destroy(w2);
    free(w2);
    w2 = NULL;
    inq_world_save_free(&sv);
    sv = (struct inq_world_save){0};

    CHECK(inq_world_change_level(w, "gatzburg_zapad", false, 0, 0, 800u, 600u));
    CHECK(w->has_map_mapping);
    inq_world_automap_world_to_uv(w, 5192, 1295, &mx, &my);
    CHECK(mx == 523 && my == 168);
    inq_world_automap_world_to_uv(w, 9617, 6285, &mx, &my);
    CHECK(mx == 925 && my == 627);

    CHECK(inq_world_script_var_set(w, "", "_vislevel_alvaron_sz", 1));
    CHECK(inq_world_travel_to_target(w, "alvaron_sz", 800u, 600u));
    CHECK(inq_world_current_act(w) == 3u);
    CHECK(inq_world_take_act_banner(w) == 3u);
    CHECK(inq_world_take_act_banner(w) == 0u);

    result = 0;
cleanup:
    inq_world_save_free(&sv);
    inq_world_destroy(w2);
    free(w2);
    inq_world_destroy(w);
    free(w);
    return result;
}

static int test_l310_controller_touch_gameplay(void)
{
    int result = 1;
    struct inq_ani anim = { .enabled = true, .box = { 20, 520, 40, 40 } };
    uint32_t anim_index = 0u;
    struct inq_lgfx_widget widget = {
        .name = "unislot1_ia", .anim_indices = &anim_index, .anim_index_count = 1u
    };
    struct inq_lgfx_node main_uic = {
        .name = "main_uic", .anims = &anim, .anim_count = 1u,
        .widgets = &widget, .widget_count = 1u
    };
    struct inq_lgfx_node unislots_uic = {
        .name = "unislots_uic", .children = &main_uic, .child_count = 1u
    };
    struct inq_world_item ground_item = {
        .x = 255, .y = 200, .kind = 0u, .count = 1u, .item_id = "GroundItem"
    };
    struct inq_world *w = calloc(1u, sizeof *w);
    CHECK(w != NULL);
    w->world_max_x = w->world_max_y = 8000;
    w->player_class = INQ_CLASS_PALADIN;
    w->level = 10;
    w->hp = 40;
    w->max_hp = 100;
    w->mana = w->max_mana = 120;
    w->player_x = w->player_y = 200;
    w->player_x_q16 = w->player_y_q16 = 200 * INT64_C(65536);
    w->cam_x = -200;
    w->cam_y = -100;
    w->active_npc_index = -1;
    w->has_ui_gfx = true;
    w->ui_gfx.children = &unislots_uic;
    w->ui_gfx.child_count = 1u;
    w->ground_items = &ground_item;
    w->ground_item_count = w->ground_item_cap = 1u;
    w->npc_count = 1u;
    w->npcs[0] = (struct inq_world_npc){
        .x = 360, .y = 200, .hp = 50, .max_hp = 50, .hostile = true,
        .x_q16 = 360 * INT64_C(65536), .y_q16 = 200 * INT64_C(65536)
    };
    inq_world_select_spell(w, 0u);

    struct inq_input_router router;
    inq_input_init(&router, 800u, 600u);
    struct inq_input_cmd cmd;
    struct inq_raw_event event = {
        .kind = INQ_RAW_MOUSE_DOWN, .code = INQ_MOUSE_LEFT, .x = 100, .y = 100
    };
    CHECK(inq_input_push_raw(&router, &event));
    event.kind = INQ_RAW_MOUSE_UP;
    CHECK(inq_input_push_raw(&router, &event));
    CHECK(inq_input_pop(&router, &cmd));
    CHECK(cmd.kind == INQ_CMD_PRIMARY_ACTION && cmd.param == 0u);
    CHECK(inq_world_apply_cmd(w, &cmd, 800u, 600u) && w->has_target);

    event.kind = INQ_RAW_MOUSE_DOWN;
    event.code = INQ_MOUSE_RIGHT;
    CHECK(inq_input_push_raw(&router, &event));
    event.kind = INQ_RAW_MOUSE_UP;
    CHECK(inq_input_push_raw(&router, &event));
    CHECK(inq_input_pop(&router, &cmd));
    CHECK(cmd.kind == INQ_CMD_SECONDARY_ACTION && cmd.param == 0u);
    CHECK(inq_world_apply_cmd(w, &cmd, 800u, 600u));
    CHECK(w->hp > 40 && w->mana < 120);

    event.kind = INQ_RAW_MOUSE_DOWN;
    event.code = INQ_MOUSE_LEFT;
    event.is_synthetic_touch_mouse = true;
    const uint64_t dropped_before = router.dedup_dropped_count;
    CHECK(!inq_input_push_raw(&router, &event));
    CHECK(router.dedup_dropped_count == dropped_before + 1u);

    event = (struct inq_raw_event){
        .kind = INQ_RAW_TOUCH_DOWN, .x = 100, .y = 100, .now_ms = 100u,
        .is_synthetic_touch_mouse = false
    };
    CHECK(inq_input_push_raw(&router, &event));
    event.kind = INQ_RAW_TOUCH_UP;
    event.now_ms = 150u;
    CHECK(inq_input_push_raw(&router, &event));
    CHECK(inq_input_pop(&router, &cmd));
    CHECK(cmd.kind == INQ_CMD_PRIMARY_ACTION && cmd.param == 0u);
    w->has_target = false;
    CHECK(inq_world_apply_cmd(w, &cmd, 800u, 600u) && w->has_target);

    event.kind = INQ_RAW_TOUCH_DOWN;
    event.now_ms = 200u;
    CHECK(inq_input_push_raw(&router, &event));
    event.kind = INQ_RAW_TOUCH_UP;
    event.now_ms = 700u;
    CHECK(inq_input_push_raw(&router, &event));
    CHECK(inq_input_pop(&router, &cmd));
    CHECK(cmd.kind == INQ_CMD_SECONDARY_ACTION && cmd.param == 0u);
    w->hp = 40;
    CHECK(inq_world_apply_cmd(w, &cmd, 800u, 600u));

    event = (struct inq_raw_event){
        .kind = INQ_RAW_TOUCH_DOWN, .now_ms = 800u,
        .x = 100, .y = 100, .finger_id = 0
    };
    CHECK(inq_input_push_raw(&router, &event));
    event.finger_id = 1;
    event.now_ms = 810u;
    CHECK(inq_input_push_raw(&router, &event));
    event.kind = INQ_RAW_TOUCH_UP;
    event.now_ms = 830u;
    CHECK(inq_input_push_raw(&router, &event));
    event.finger_id = 0;
    event.now_ms = 840u;
    CHECK(inq_input_push_raw(&router, &event));
    CHECK(inq_input_pop(&router, &cmd));
    CHECK(cmd.kind == INQ_CMD_SECONDARY_ACTION && cmd.param == 0u);
    w->hp = 40;
    CHECK(inq_world_apply_cmd(w, &cmd, 800u, 600u));

    w->hotbar_slot = 2u;
    w->hp = 40;
    w->mana = 120;
    for (uint32_t tap = 0u; tap < 2u; ++tap) {
        event = (struct inq_raw_event){
            .kind = INQ_RAW_TOUCH_DOWN, .x = 40, .y = 540,
            .now_ms = 1000u + tap * 100u
        };
        CHECK(inq_input_push_raw(&router, &event));
        event.kind = INQ_RAW_TOUCH_UP;
        event.now_ms += 50u;
        CHECK(inq_input_push_raw(&router, &event));
        CHECK(inq_input_pop(&router, &cmd));
        CHECK(cmd.kind == INQ_CMD_PRIMARY_ACTION);
        CHECK(inq_world_apply_cmd(w, &cmd, 800u, 600u));
        CHECK(w->hotbar_slot == 0u);
        CHECK(tap == 0u ? (w->hp == 40 && w->mana == 120)
                        : (w->hp > 40 && w->mana < 120));
        while (inq_input_pop(&router, &cmd))
            CHECK(cmd.kind == INQ_CMD_CURSOR_MOVE);
        CHECK(!inq_input_pop(&router, &cmd));
    }

    inq_input_init(&router, 800u, 600u);
    CHECK(router.cursor_x == 400 && router.cursor_y == 300);
    event = (struct inq_raw_event){ .kind = INQ_RAW_PAD_BUTTON_DOWN, .code = INQ_PAD_BTN_A };
    CHECK(inq_input_push_raw(&router, &event));
    CHECK(inq_input_pop(&router, &cmd));
    CHECK(cmd.kind == INQ_CMD_PRIMARY_ACTION);
    CHECK(inq_world_apply_cmd(w, &cmd, 800u, 600u));
    CHECK(w->pending_kind == INQ_INTERACT_ITEM && w->target_x == 255);
    event.kind = INQ_RAW_PAD_BUTTON_UP;
    CHECK(inq_input_push_raw(&router, &event));
    CHECK(!inq_input_pop(&router, &cmd));

    event = (struct inq_raw_event){
        .kind = INQ_RAW_PAD_AXIS, .code = INQ_PAD_AXIS_RX, .axis_val = 32767
    };
    CHECK(inq_input_push_raw(&router, &event));
    for (uint32_t step = 1u; step <= 16u; ++step)
        inq_input_update(&router, (uint64_t)step, (uint64_t)step * 40u);
    CHECK(router.cursor_x > 448);
    while (inq_input_pop(&router, &cmd))
        CHECK(cmd.kind == INQ_CMD_CURSOR_MOVE);
    event = (struct inq_raw_event){ .kind = INQ_RAW_PAD_BUTTON_DOWN, .code = INQ_PAD_BTN_A };
    CHECK(inq_input_push_raw(&router, &event));
    CHECK(inq_input_pop(&router, &cmd));
    CHECK(cmd.kind == INQ_CMD_PRIMARY_ACTION && cmd.x > 448);
    CHECK(inq_world_apply_cmd(w, &cmd, 800u, 600u));
    CHECK(w->has_target && w->pending_kind == INQ_INTERACT_NONE);
    CHECK(!inq_input_pop(&router, &cmd));

    inq_input_init(&router, 800u, 600u);
    CHECK(router.cursor_x == 400 && router.cursor_y == 300);
    inq_world_select_spell(w, 5u);
    event = (struct inq_raw_event){ .kind = INQ_RAW_PAD_BUTTON_DOWN, .code = INQ_PAD_BTN_B };
    CHECK(inq_input_push_raw(&router, &event));
    CHECK(inq_input_pop(&router, &cmd));
    CHECK(cmd.kind == INQ_CMD_SECONDARY_ACTION);
    CHECK(inq_world_apply_cmd(w, &cmd, 800u, 600u));
    CHECK(w->projs[0].active && w->projs[0].vx_q16 > 0);
    CHECK(!inq_input_pop(&router, &cmd));

    w->inventory_count = 2u;
    w->inventory[0] = (struct inq_world_inv_item){ .item_id = "ItemA", .count = 1u };
    w->inventory[1] = (struct inq_world_inv_item){ .item_id = "ItemB", .count = 1u };
    w->alchemy_slot_a = 0;
    CHECK(inq_world_swap_inventory(w, 0u, 1u));
    CHECK(strcmp(w->inventory[0].item_id, "ItemB") == 0);
    CHECK(strcmp(w->inventory[1].item_id, "ItemA") == 0);
    CHECK(w->alchemy_slot_a == 1);
    CHECK(inq_world_swap_inventory(w, 0u, 1u));
    CHECK(strcmp(w->inventory[0].item_id, "ItemA") == 0);
    CHECK(strcmp(w->inventory[1].item_id, "ItemB") == 0);
    CHECK(w->alchemy_slot_a == 0);
    CHECK(!inq_world_swap_inventory(NULL, 0u, 1u));
    CHECK(!inq_world_swap_inventory(w, 0u, 0u));
    CHECK(!inq_world_swap_inventory(w, 0u, w->inventory_count));

    result = 0;
cleanup:
    free(w);
    return result;
}

static int test_inventory_qol(void)
{
    int result = 1;
    struct inq_world *w = calloc(1u, sizeof *w);
    int32_t dur, max_dur;
    CHECK(w != NULL);
    w->hp = 10;
    w->max_hp = 200;
    for (uint8_t set = 0u; set < 3u; ++set) {
        CHECK(inq_world_set_weapon_set(w, set));
        strcpy(w->equip[INQ_EQUIP_WEAPON], "Sword");
        strcpy(w->equip[INQ_EQUIP_SHIELD], "Shield");
        CHECK(inq_world_set_equip_durability(w, INQ_EQUIP_WEAPON, 2 + set, 20));
        CHECK(inq_world_set_equip_durability(w, INQ_EQUIP_SHIELD, 5 + set, 20));
        CHECK(inq_world_get_equip_durability(w, INQ_EQUIP_WEAPON, &dur, &max_dur));
        CHECK(dur == 2 + set && max_dur == 20);
        CHECK(inq_world_get_equip_durability(w, INQ_EQUIP_SHIELD, &dur, &max_dur));
        CHECK(dur == 5 + set && max_dur == 20);
    }
    for (uint8_t set = 0u; set < 3u; ++set) {
        CHECK(inq_world_cycle_weapon_set(w) && w->active_weapon_set == set);
        CHECK(inq_world_get_equip_durability(w, INQ_EQUIP_WEAPON, &dur, &max_dur));
        CHECK(dur == 2 + set && max_dur == 20);
        CHECK(inq_world_get_equip_durability(w, INQ_EQUIP_SHIELD, &dur, &max_dur));
        CHECK(dur == 5 + set && max_dur == 20);
    }
    w->inventory_count = 2u;
    w->inventory[0] = (struct inq_world_inv_item){ .item_id = "ItemA", .count = 1u, .bag_x = -1, .bag_y = -1 };
    w->inventory[1] = (struct inq_world_inv_item){ .item_id = "ItemB", .count = 1u, .bag_x = -1, .bag_y = -1 };
    CHECK(inq_world_move_inventory_cell(w, 0u, 5));
    CHECK(inq_world_inv_cell_of(w, 0u) == 5 && inq_world_inv_cell_of(w, 1u) == 1);
    CHECK(inq_world_move_inventory_cell(w, 0u, 1));
    CHECK(inq_world_inv_cell_of(w, 0u) == 1 && inq_world_inv_cell_of(w, 1u) == 5);
    CHECK(inq_world_sort_inventory(w));
    for (size_t i = 0u; i < w->inventory_count; ++i) {
        CHECK(w->inventory[i].bag_x == -1 && w->inventory[i].bag_y == -1);
        CHECK(inq_world_inv_cell_of(w, i) == (int32_t)i);
    }
    w->inventory_count = 0u;
    CHECK(inq_world_add_inventory(w, "LektvarZivota", "Health", 2u));
    CHECK(inq_world_quick_belt_assign(w, 1u, 0u));
    CHECK(inq_world_quick_belt_use(w, 1u));
    CHECK(w->hp > 10 && w->inventory[0].count == 1u);
    w->hp = 10;
    CHECK(inq_world_quick_belt_use(w, 0u));
    CHECK(w->hp > 10 && w->inventory_count == 0u);
    result = 0;
cleanup:
    if (w) inq_world_destroy(w);
    free(w);
    return result;
}

static int test_player_compass_and_shift_attack(void)
{
    static const int32_t offsets[8][2] = {
        {-120, 0}, {-120, -120}, {0, -120}, {120, -120},
        {120, 0}, {120, 120}, {0, 120}, {-120, 120}
    };
    int result = 1;
    struct inq_world *w = calloc(1u, sizeof *w);
    struct inq_world *direct = calloc(1u, sizeof *direct);
    CHECK(w != NULL && direct != NULL);
    for (unsigned dir = 0u; dir < 8u; ++dir) {
        memset(w, 0, sizeof *w);
        w->hp = w->max_hp = 100;
        w->world_max_x = w->world_max_y = 1000;
        w->player_x = w->player_y = 400;
        w->player_x_q16 = w->player_y_q16 = 400 * INT64_C(65536);
        w->active_npc_index = w->pending_index = -1;
        struct inq_input_cmd cmd = {
            .kind = INQ_CMD_PRIMARY_ACTION, .param = 1u,
            .x = 400 + offsets[dir][0], .y = 400 + offsets[dir][1]
        };
        CHECK(inq_world_apply_cmd(w, &cmd, 1000u, 1000u));
        inq_world_step(w, 1000u, 1000u);
        CHECK(w->player_moving && w->player_dir == dir);
        CHECK((w->player_x - 400) * offsets[dir][0] +
              (w->player_y - 400) * offsets[dir][1] > 0);

        /* Shift-click must cancel an existing path exactly as the combat API does. */
        w->player_x = w->player_y = 400;
        w->player_x_q16 = w->player_y_q16 = 400 * INT64_C(65536);
        w->cam_x = w->cam_y = 0;
        *direct = *w;
        cmd.param = 2u;
        CHECK(inq_world_combat_attack_in_place(direct, cmd.x, cmd.y));
        CHECK(inq_world_apply_cmd(w, &cmd, 1000u, 1000u));
        CHECK(w->player_dir == dir && w->player_dir == direct->player_dir);
        CHECK(w->player_anim_mode == INQ_PANIM_ATTACK1 &&
              w->player_anim_mode == direct->player_anim_mode &&
              w->attack_cd == direct->attack_cd && w->attack_cd > 0);
        CHECK(!w->player_moving && !w->has_target && w->path_count == 0u &&
              w->pending_kind == INQ_INTERACT_NONE);
        for (unsigned tick = 0u; tick < 8u; ++tick)
            inq_world_step(w, 1000u, 1000u);
        CHECK(w->player_x == 400 && w->player_y == 400 &&
              w->player_x_q16 == 400 * INT64_C(65536) &&
              w->player_y_q16 == 400 * INT64_C(65536));

        w->attack_cd = 0;
        w->npc_count = 1u;
        w->npcs[0] = (struct inq_world_npc){
            .x = 400 + offsets[dir][0] / 4, .y = 400 + offsets[dir][1] / 4,
            .hp = 1000, .max_hp = 1000, .hostile = true, .chr_index = -1
        };
        cmd.x = w->npcs[0].x;
        cmd.y = w->npcs[0].y;
        w->cam_x = w->cam_y = 0;
        CHECK(inq_world_apply_cmd(w, &cmd, 1000u, 1000u));
        CHECK(w->npcs[0].hp < 1000 && w->player_dir == dir);
        CHECK(w->player_x == 400 && w->player_y == 400 && !w->player_moving);
    }
    /* A cursor-hovered hostile must beat an earlier, nearer directional fallback. */
    memset(w, 0, sizeof *w);
    w->hp = w->max_hp = 100;
    w->world_max_x = w->world_max_y = 1000;
    w->active_npc_index = w->pending_index = -1;
    w->npc_count = 2u;
    w->npcs[0] = (struct inq_world_npc){
        .x = 10, .y = 0, .hp = 1000, .max_hp = 1000, .hostile = true, .chr_index = -1
    };
    w->npcs[1] = (struct inq_world_npc){
        .x = 60, .y = 0, .hp = 1000, .max_hp = 1000, .hostile = true, .chr_index = -1
    };
    CHECK(inq_world_combat_attack_in_place(w, 80, 0));
    CHECK(w->npcs[0].hp == 1000 && w->npcs[1].hp < 1000);
    result = 0;
cleanup:
    free(direct);
    free(w);
    return result;
}

/* Compare decoded archive bytes without embedding any original assets in the test. */
static bool player_layer_matches(const struct inq_world *w,
                                 const struct inq_world_lp2_layer *layer,
                                 const char *stem, const char *suffix)
{
    char path[INQ_VFS_PATH_MAX];
    snprintf(path, sizeof path, "animations/hlavni_postavy/%s/%s-%s.lp2",
             inq_player_class_lp2_dir(w->player_class), stem, suffix);
    uint8_t *raw = NULL;
    size_t len = 0u;
    const bool matches = layer->loaded &&
        inq_vfs_read_alloc(w->vfs, path, &raw, &len) == INQ_VFS_OK &&
        len == layer->raw_len && memcmp(raw, layer->raw, len) == 0;
    free(raw);
    return matches;
}

static bool player_anim_sprite(struct inq_world *w, enum inq_player_anim_mode mode,
                               uint8_t source, uint32_t group)
{
    return w->player_anim_mode == mode && inq_world_ensure_player_sprite(w) &&
        w->cached_valid && w->cached_anim_src == source &&
        w->cached_slot == group * 8u + w->player_dir;
}

static bool player_anim_wait(struct inq_world *w, enum inq_player_anim_mode mode)
{
    for (unsigned tick = 0u; tick < 512u && w->player_anim_mode != mode; ++tick)
        inq_world_step(w, 800u, 600u);
    return w->player_anim_mode == mode;
}

static int test_player_anim_timing_and_walk_start(void)
{
    int result = 1;
    struct inq_world *w = calloc(1u, sizeof *w);
    CHECK(w != NULL);
    w->hp = w->max_hp = 100;
    w->active_npc_index = w->pending_index = -1;

    /* One opaque RGB555 pixel and two transparent runs fill a 16x16 frame. */
    static const uint8_t color[] = { 0x00, 0x00, 0x80, 0xff, 0xfe };
    struct inq_world_lp2_layer *base = &w->lp2_layers[0];
    base->raw = malloc(sizeof color);
    base->lp2.frames = calloc(1u, sizeof *base->lp2.frames);
    base->lp2.base_slots = calloc(96u, sizeof *base->lp2.base_slots);
    CHECK(base->raw && base->lp2.frames && base->lp2.base_slots);
    memcpy(base->raw, color, sizeof color);
    base->raw_len = sizeof color;
    base->lp2.frame_count = 1u;
    base->lp2.base_slot_count = 96u;
    base->lp2.frames[0] = (struct inq_lp2_frame_desc){
        .x2 = 16, .y2 = 16, .w = 16u, .h = 16u, .color_len = sizeof color,
    };
    base->loaded = true;

    const unsigned slots[] = { 0u, 8u, 24u };
    for (size_t i = 0u; i < sizeof slots / sizeof slots[0]; ++i) {
        struct inq_lp2_base_slot *slot = &base->lp2.base_slots[slots[i]];
        slot->frames = calloc(2u, sizeof *slot->frames);
        CHECK(slot->frames != NULL);
        slot->present = true;
        slot->frame_count = 2u;
    }

    static const struct { uint32_t delay_ms; unsigned ticks; } timing[] = {
        { 39u, 2u }, { 161u, 5u }, { 0u, 3u }, { 666u, 8u },
    };
    for (size_t i = 0u; i < sizeof timing / sizeof timing[0]; ++i) {
        base->lp2.base_slots[24].frames[0].delay_ms = timing[i].delay_ms;
        w->player_anim_mode = INQ_PANIM_WALK_STOP_A;
        w->anim_frame = w->anim_elapsed_ms = 0u;
        for (unsigned tick = 1u; tick <= timing[i].ticks; ++tick) {
            inq_world_step(w, 800u, 600u);
            CHECK(w->player_anim_mode == INQ_PANIM_WALK_STOP_A);
            CHECK(w->anim_frame == (tick == timing[i].ticks ? 1u : 0u));
        }
    }

    base->lp2.base_slots[0].box_y = -81;
    base->lp2.base_slots[0].box_h = 91;
    base->lp2.base_slots[8].box_y = -75;
    base->lp2.base_slots[8].box_h = 83;
    static const enum inq_player_anim_mode start_modes[] = {
        INQ_PANIM_IDLE, INQ_PANIM_FIGHT_IDLE, INQ_PANIM_FIGHT_DRAW,
    };
    w->player_moving = true;
    w->anim_frame = 0u;
    for (size_t i = 0u; i < sizeof start_modes / sizeof start_modes[0]; ++i) {
        w->player_anim_mode = start_modes[i];
        inq_world_invalidate_player_sprite_cache(w);
        CHECK(player_anim_sprite(w, start_modes[i], 0u, 0u));
        CHECK(w->player_h == 16u && w->player_off_y + (int32_t)w->player_h == 10);
    }
    w->player_anim_mode = INQ_PANIM_WALK_A;
    CHECK(player_anim_sprite(w, INQ_PANIM_WALK_A, 0u, 1u));
    CHECK(w->player_h == 16u && w->player_off_y + (int32_t)w->player_h == 8);

    result = 0;
cleanup:
    inq_world_destroy(w);
    free(w);
    return result;
}

static int test_player_gamedata_animations(void)
{
    const char *gd = getenv("INQ_GAMEDATA");
    if (!gd || !*gd)
        gd = getenv("INQUISITOR_GAMEDATA");
    if (!gd || !*gd)
        return 0;
    int result = 1;
    struct inq_world *w = NULL;
    for (unsigned cls = 0u; cls < INQ_CLASS_COUNT; ++cls) {
        w = calloc(1u, sizeof *w);
        CHECK(w != NULL);
        w->player_class = (enum inq_player_class)cls;
        w->vfs = inq_vfs_create();
        CHECK(w->vfs != NULL);
        struct inq_vfs_mount_opts opts;
        inq_vfs_mount_opts_default(&opts);
        opts.include_audio = opts.include_video = false;
        CHECK(inq_vfs_mount_gamedata(w->vfs, gd, &opts) == INQ_VFS_OK);
        inq_world_combat_init_data(w);
        CHECK(w->has_itm_db);
        inq_world_combat_reset_player(w);
        w->hp = w->max_hp = 1000;
        w->mana = w->max_mana = 10000;
        w->world_max_x = w->world_max_y = 1000000;
        w->player_x = w->player_y = 400;
        w->player_x_q16 = w->player_y_q16 = 400 * INT64_C(65536);
        w->active_npc_index = w->pending_index = -1;
        char path[INQ_VFS_PATH_MAX];
        snprintf(path, sizeof path, "animations/hlavni_postavy/%s/base_char-noweap-walk.lp2",
                 inq_player_class_lp2_dir(w->player_class));
        struct inq_world_lp2_layer *base = &w->lp2_layers[0];
        CHECK(inq_vfs_read_alloc(w->vfs, path, &base->raw, &base->raw_len) == INQ_VFS_OK);
        CHECK(inq_lp2_parse(base->raw, base->raw_len, true, &base->lp2) == INQ_FMT_OK);
        base->loaded = true;
        CHECK(inq_world_combat_reload_player_lp2(w));
        for (unsigned dir = 0u; dir < 8u; ++dir) {
            w->player_dir = (uint8_t)dir;
            CHECK(player_anim_sprite(w, INQ_PANIM_IDLE, 0u, 10u));
        }
        if (cls == INQ_CLASS_PRIEST) {
            CHECK(player_layer_matches(w, &w->lp2_layers[1], "suknenormal", "noweap-walk"));
            CHECK(player_layer_matches(w, &w->lp2_extra[3], "rukavynormalni", "noweap-walk"));
            CHECK(player_layer_matches(w, &w->lp2_extra[4], "kapucenandana", "noweap-walk"));
        }
        w->attack_mode = true;
        inq_world_step(w, 800u, 600u);
        CHECK(player_anim_sprite(w, INQ_PANIM_FIGHT_DRAW, 1u, 5u));
        CHECK(player_anim_wait(w, INQ_PANIM_FIGHT_IDLE));
        CHECK(player_anim_sprite(w, INQ_PANIM_FIGHT_IDLE, 1u, 11u));
        w->attack_mode = false;
        inq_world_step(w, 800u, 600u);
        CHECK(player_anim_sprite(w, INQ_PANIM_IDLE, 0u, 10u));

        const struct inq_input_cmd move = { .kind = INQ_CMD_MOVE_DIR, .dx = 1 };
        const struct inq_input_cmd stop = { .kind = INQ_CMD_STOP_HOLD };
        /* Stop once on each walk leg, exercising both stop groups. */
        for (unsigned leg = 0u; leg < 2u; ++leg) {
            CHECK(inq_world_apply_cmd(w, &move, 800u, 600u));
            inq_world_step(w, 800u, 600u);
            CHECK(player_anim_sprite(w, INQ_PANIM_WALK_START, 0u, 0u));
            CHECK(player_anim_wait(w, INQ_PANIM_WALK_A));
            CHECK(player_anim_sprite(w, INQ_PANIM_WALK_A, 0u, 1u));
            CHECK(player_anim_wait(w, INQ_PANIM_WALK_B));
            CHECK(player_anim_sprite(w, INQ_PANIM_WALK_B, 0u, 2u));
            if (leg == 0u)
                CHECK(player_anim_wait(w, INQ_PANIM_WALK_A));
            CHECK(inq_world_apply_cmd(w, &stop, 800u, 600u));
            inq_world_step(w, 800u, 600u);
            CHECK(player_anim_sprite(w, leg ? INQ_PANIM_WALK_STOP_B : INQ_PANIM_WALK_STOP_A,
                                     0u, leg ? 4u : 3u));
            CHECK(player_anim_wait(w, INQ_PANIM_IDLE));
            CHECK(player_anim_sprite(w, INQ_PANIM_IDLE, 0u, 10u));
        }
        for (unsigned attack = 0u; attack < 2u; ++attack) {
            w->attack_cd = 0;
            CHECK(inq_world_combat_attack_in_place(w, w->player_x + 40, w->player_y));
            CHECK(player_anim_sprite(w, attack ? INQ_PANIM_ATTACK2 : INQ_PANIM_ATTACK1,
                                     attack ? 3u : 2u, attack ? 7u : 6u));
            CHECK(player_anim_wait(w, INQ_PANIM_IDLE));
        }
        CHECK(inq_world_cast_spell(w, 0u, w->player_x, w->player_y));
        CHECK(player_anim_sprite(w, INQ_PANIM_SPELL1, 5u, 6u));
        CHECK(player_anim_wait(w, INQ_PANIM_IDLE));
        CHECK(inq_world_cast_spell(w, 5u, w->player_x + 120, w->player_y));
        CHECK(player_anim_sprite(w, INQ_PANIM_SPELL2, 6u, 7u));
        CHECK(player_anim_wait(w, INQ_PANIM_IDLE));
        CHECK(inq_world_combat_damage_player(w, 1, INQ_DMG_PHYSICAL, false, 0u) > 0);
        CHECK(player_anim_sprite(w, INQ_PANIM_HIT, 1u, 8u));
        CHECK(player_anim_wait(w, INQ_PANIM_IDLE));

        static const struct {
            const char *id, *stem, *fight, *attack;
            bool ranged;
            const char *priest_stem;
        } weapons[] = {
            {"", "", "noweap-fight", "noweap-sattack1", false, NULL},
            {"Tesak", "tesak_v1_k1", "noweap-fight", "weapon1-sattack1", false, NULL},
            {"Palcat", "palcat_v1_k1", "noweap-fight", "weapon3-sattack1", false, NULL},
            {"Remdih", "remdih_v1_k1", "noweap-fight", "weapon3-sattack1", false,
             "remdich_v1_k1"},
            {"BojovaHul", "bojovahul_v1_k1", "weapon4-fight", "weapon4-sattack1", false, NULL},
            {"ObourucniMec", "obourucnimec_v1_k1", "weapon7-fight", "weapon7-sattack1", false, NULL},
            {"ObourucniRemdih", "obourucniremdih_v1_k1", "weapon7-fight", "weapon7-sattack1",
             false, "obourucniremdich_v1_k1"},
            {"DlouhyLuk", "dlouhyluk_v1_k1", "weapon4-fight", "weapon6-lattack", true, NULL},
            {"VrhaciDyka", "vrhacidyka_v1_k1", "noweap-fight", "weapon8-lattack", true, NULL}
        };
        w->level = 100;
        w->str = w->dex = w->con = w->intel = 1000;
        for (size_t i = 0u; i < sizeof weapons / sizeof weapons[0]; ++i) {
            if (w->equip[INQ_EQUIP_WEAPON][0])
                CHECK(inq_world_unequip_slot(w, INQ_EQUIP_WEAPON));
            if (weapons[i].id[0]) {
                CHECK(inq_world_add_inventory(w, weapons[i].id, weapons[i].id, 1u));
                CHECK(inq_world_use_or_equip_inv(w, combat_inventory_index(w, weapons[i].id)));
            }
            CHECK(w->player_ranged_weapon == weapons[i].ranged);
            const uint8_t refs[] = { 1u, weapons[i].ranged ? 4u : 2u };
            const char *suffixes[] = { weapons[i].fight, weapons[i].attack };
            for (unsigned j = 0u; j < 2u; ++j) {
                const struct inq_world_lp2_action *action =
                    inq_world_combat_ensure_lp2_action(w, refs[j]);
                CHECK(action != NULL && action->layers[0].loaded);
                CHECK(player_layer_matches(w, &action->layers[0], "base_char", suffixes[j]));
                if (weapons[i].id[0] &&
                    !player_layer_matches(w, &action->layers[2], weapons[i].stem, suffixes[j])) {
                    if (cls == INQ_CLASS_PRIEST && weapons[i].priest_stem &&
                        player_layer_matches(w, &action->layers[2], weapons[i].priest_stem,
                                             suffixes[j]))
                        continue;
                    fprintf(stderr, "Class %u: weapon layer mismatch for %s-%s\n",
                            cls, weapons[i].stem, suffixes[j]);
                    goto cleanup;
                }
            }
            w->attack_cd = 0;
            w->player_anim_next_atk = 0u;
            CHECK(inq_world_combat_attack_in_place(w, w->player_x + 40, w->player_y));
            CHECK(player_anim_sprite(w, weapons[i].ranged ? INQ_PANIM_LATTACK : INQ_PANIM_ATTACK1,
                                     refs[1], 6u));
            CHECK(player_anim_wait(w, INQ_PANIM_IDLE));
        }
        CHECK(strcmp(w->equip[INQ_EQUIP_WEAPON], "VrhaciDyka") == 0);
        CHECK(inq_world_add_inventory(w, "PestniStit", "PestniStit", 1u));
        CHECK(inq_world_use_or_equip_inv(w, combat_inventory_index(w, "PestniStit")));
        const uint8_t shield_refs[] = { 1u, 4u };
        for (size_t i = 0u; i < sizeof shield_refs / sizeof shield_refs[0]; ++i) {
            const struct inq_world_lp2_action *action =
                inq_world_combat_ensure_lp2_action(w, shield_refs[i]);
            CHECK(action != NULL && action->layers[INQ_EQUIP_SHIELD + 1u].loaded);
        }
        CHECK(inq_world_use_or_equip_inv(w, combat_inventory_index(w, "DlouhyLuk")));
        CHECK(strcmp(w->equip[INQ_EQUIP_WEAPON], "DlouhyLuk") == 0);
        const bool shield_stowed = !w->equip[INQ_EQUIP_SHIELD][0];
        /* Restore the shield ID if equipping the bow stowed it. */
        if (shield_stowed)
            strcpy(w->equip[INQ_EQUIP_SHIELD], "PestniStit");
        inq_world_combat_reload_extra_lp2(w);
        for (size_t i = 0u; i < sizeof shield_refs / sizeof shield_refs[0]; ++i) {
            const struct inq_world_lp2_action *action =
                inq_world_combat_ensure_lp2_action(w, shield_refs[i]);
            CHECK(action != NULL && !action->layers[INQ_EQUIP_SHIELD + 1u].loaded);
        }
        if (shield_stowed)
            w->equip[INQ_EQUIP_SHIELD][0] = '\0';
        CHECK(inq_world_unequip_slot(w, INQ_EQUIP_WEAPON));
        if (shield_stowed)
            CHECK(inq_world_use_or_equip_inv(w, combat_inventory_index(w, "PestniStit")));
        CHECK(!w->player_ranged_weapon && !w->equip[INQ_EQUIP_WEAPON][0]);
        CHECK(inq_world_unequip_slot(w, INQ_EQUIP_SHIELD));
        if (cls == INQ_CLASS_PRIEST) {
            CHECK(inq_world_add_inventory(w, "KozenaZbroj", "KozenaZbroj", 1u));
            CHECK(inq_world_use_or_equip_inv(w, combat_inventory_index(w, "KozenaZbroj")));
            CHECK(player_layer_matches(w, &w->lp2_layers[1], "kozenazbroj_v1_k1", "noweap-walk"));
            CHECK(!w->lp2_extra[3].loaded);
            CHECK(inq_world_unequip_slot(w, INQ_EQUIP_ARMOR));
            CHECK(player_layer_matches(w, &w->lp2_layers[1], "suknenormal", "noweap-walk"));
            CHECK(player_layer_matches(w, &w->lp2_extra[3], "rukavynormalni", "noweap-walk"));
        }
        static const char *const extras[] = { "Prilba", "Boty", "Rukavice" };
        for (unsigned i = 0u; i < 3u; ++i) {
            CHECK(!w->lp2_extra[i].loaded && inq_world_ensure_player_sprite(w));
            const uint64_t digest = combat_player_rgba_digest(w);
            CHECK(inq_world_add_inventory(w, extras[i], extras[i], 1u));
            CHECK(inq_world_use_or_equip_inv(w, combat_inventory_index(w, extras[i])));
            CHECK(w->lp2_extra[i].loaded && inq_world_ensure_player_sprite(w));
            if (cls == INQ_CLASS_PRIEST && i == 0u)
                CHECK(!w->lp2_extra[4].loaded);
            CHECK(combat_player_rgba_digest(w) != digest);
            CHECK(inq_world_unequip_slot(w, (enum inq_equip_slot)(INQ_EQUIP_HELM + i)));
            CHECK(!w->lp2_extra[i].loaded && inq_world_ensure_player_sprite(w));
            if (cls == INQ_CLASS_PRIEST && i == 0u)
                CHECK(player_layer_matches(w, &w->lp2_extra[4], "kapucenandana", "noweap-walk"));
            CHECK(combat_player_rgba_digest(w) == digest);
        }
        CHECK(inq_world_add_inventory(w, "relikvie_AhalaarovaVule", "relikvie_AhalaarovaVule", 1u));
        CHECK(inq_world_use_or_equip_inv(w, combat_inventory_index(w, "relikvie_AhalaarovaVule")));
        CHECK(w->player_ranged_weapon);
        const struct inq_world_lp2_action *relic_action =
            inq_world_combat_ensure_lp2_action(w, 1u);
        CHECK(relic_action != NULL && relic_action->layers[2].loaded);
        CHECK(inq_world_unequip_slot(w, INQ_EQUIP_WEAPON));
        w->hp = 0;
        inq_world_step(w, 800u, 600u);
        CHECK(player_anim_sprite(w, INQ_PANIM_DEATH, 1u, 9u));
        const struct inq_lp2 *fight = &w->lp2_actions[1].layers[0].lp2;
        const uint32_t frames = fight->base_slots[72u + w->player_dir].frame_count;
        CHECK(frames > 0u);
        for (uint32_t tick = 0u; tick < frames * 8u + 16u; ++tick)
            inq_world_step(w, 800u, 600u);
        CHECK(player_anim_sprite(w, INQ_PANIM_DEATH, 1u, 9u));
        CHECK(w->anim_frame == frames - 1u && w->cached_frame == frames - 1u);
        w->attack_mode = false;
        w->hp = 20;
        inq_world_step(w, 800u, 600u);
        CHECK(w->player_anim_mode == INQ_PANIM_IDLE && w->anim_frame == 0u);
        inq_world_destroy(w);
        free(w);
        w = NULL;
    }
    result = 0;
cleanup:
    inq_world_destroy(w);
    free(w);
    return result;
}
