/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdint.h>
#include <stdio.h>

#include "sim/sim.h"

#define CHECK(cond)                                             \
    do {                                                        \
        if (!(cond)) {                                          \
            fprintf(stderr, "%s:%d: check failed: %s\n",        \
                    __FILE__, __LINE__, #cond);                 \
            return 1;                                           \
        }                                                       \
    } while (0)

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
    return 0;
}
