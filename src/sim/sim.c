/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "sim.h"

#include <string.h>

#define INQ_Q16_ONE INT64_C(65536)
#define INQ_ARENA_BOUND (INT64_C(1024) * INQ_Q16_ONE)
#define INQ_VEL_MAX (INT64_C(8) * INQ_Q16_ONE)
#define INQ_ATTACK_RANGE (INT64_C(192) * INQ_Q16_ONE)

const char *inq_sim_name(void)
{
    return "sim";
}

unsigned int inq_sim_api_version(void)
{
    return 2u;
}

void inq_tick_clock_init(struct inq_tick_clock *clk)
{
    if (!clk) return;
    clk->accum_sub_ns = 0u;
    clk->total_steps = 0u;
}

uint32_t inq_tick_clock_advance(struct inq_tick_clock *clk, uint64_t delta_ns)
{
    if (!clk) return 0u;
    uint64_t clamped = (delta_ns > INQ_SIM_MAX_FRAME_NS)
                     ? INQ_SIM_MAX_FRAME_NS : delta_ns;
    uint64_t add_sub = clamped * (uint64_t)INQ_SIM_HZ;
    if (!inq_add_u64(clk->accum_sub_ns, add_sub, &clk->accum_sub_ns))
        clk->accum_sub_ns = UINT64_MAX;
    uint32_t steps = 0u;
    while (clk->accum_sub_ns >= INQ_SIM_SUBNS_PER_STEP &&
           steps < INQ_SIM_MAX_STEPS_PER_FRAME) {
        clk->accum_sub_ns -= INQ_SIM_SUBNS_PER_STEP;
        ++steps;
    }
    if (steps == INQ_SIM_MAX_STEPS_PER_FRAME &&
        clk->accum_sub_ns >= INQ_SIM_SUBNS_PER_STEP) {
        clk->accum_sub_ns = INQ_SIM_SUBNS_PER_STEP - 1u;
    }
    clk->total_steps += (uint64_t)steps;
    return steps;
}

void inq_sim_init(struct inq_sim_state *st, uint64_t seed)
{
    if (!st) return;
    memset(st, 0, sizeof *st);
    st->master_seed = seed;
    st->world_checksum_accum = UINT64_C(14695981039346656037);
    for (uint32_t s = 0u; s < (uint32_t)INQ_RNG_STREAM_COUNT; ++s)
        inq_rng_seed_stream(&st->streams[s], seed, (enum inq_rng_stream)s);
    for (uint32_t i = 0u; i < INQ_SIM_ACTOR_COUNT; ++i) {
        int32_t px = (int32_t)inq_rng_range_u32(&st->streams[INQ_RNG_WORLD], 1024u) - 512;
        int32_t py = (int32_t)inq_rng_range_u32(&st->streams[INQ_RNG_WORLD], 1024u) - 512;
        int32_t vx = (int32_t)inq_rng_range_u32(&st->streams[INQ_RNG_WORLD], 9u) - 4;
        int32_t vy = (int32_t)inq_rng_range_u32(&st->streams[INQ_RNG_WORLD], 9u) - 4;
        st->actors[i].pos_x = (int64_t)px * INQ_Q16_ONE;
        st->actors[i].pos_y = (int64_t)py * INQ_Q16_ONE;
        st->actors[i].vel_x = (int64_t)vx * INQ_Q16_ONE + INT64_C(0x4000);
        st->actors[i].vel_y = (int64_t)vy * INQ_Q16_ONE - INT64_C(0x4000);
        st->actors[i].hp = 100 + (int32_t)inq_rng_range_u32(&st->streams[INQ_RNG_WORLD], 101u);
        st->actors[i].flags = (i == 0u) ? 1u : 2u;
    }
}

static void step_axis(int64_t *pos, int64_t *vel, int64_t accel)
{
    int64_t nv = *vel;
    if (!inq_add_i64(nv, accel, &nv))
        nv = (accel < 0) ? -INQ_VEL_MAX : INQ_VEL_MAX;
    if (nv > INQ_VEL_MAX) nv = INQ_VEL_MAX;
    if (nv < -INQ_VEL_MAX) nv = -INQ_VEL_MAX;
    int64_t np = *pos;
    if (!inq_add_i64(np, nv, &np))
        np = (nv < 0) ? -INQ_ARENA_BOUND : INQ_ARENA_BOUND;
    if (np > INQ_ARENA_BOUND) {
        np = (2 * INQ_ARENA_BOUND) - np;
        nv = -nv;
    } else if (np < -INQ_ARENA_BOUND) {
        np = (-2 * INQ_ARENA_BOUND) - np;
        nv = -nv;
    }
    *pos = np;
    *vel = nv;
}

static void hash_actor_base(struct inq_hash64 *h, const struct inq_sim_actor *a)
{
    inq_hash64_i64_le(h, a->pos_x);
    inq_hash64_i64_le(h, a->pos_y);
    inq_hash64_i64_le(h, a->vel_x);
    inq_hash64_i64_le(h, a->vel_y);
    inq_hash64_u32_le(h, (uint32_t)a->hp);
    inq_hash64_u32_le(h, a->flags);
}

static bool sim_has_control_state(const struct inq_sim_state *st)
{
    if (st->commanded_mask != 0u || st->hotbar_slot != 0u ||
        st->party_stance != 0u || st->party_target != 0u) {
        return true;
    }
    for (uint32_t i = 0u; i < INQ_SIM_ACTOR_COUNT; ++i) {
        const struct inq_sim_actor *a = &st->actors[i];
        if (a->has_target || a->manual_control || a->attack_target != 0u)
            return true;
    }
    return false;
}

static void hash_sim_control_tail(struct inq_hash64 *h, const struct inq_sim_state *st)
{
    if (!sim_has_control_state(st)) return;
    inq_hash64_u32_le(h, 0x4354524Cu); /* "CTRL" fixed-layout control tail tag */
    inq_hash64_u32_le(h, st->commanded_mask);
    inq_hash64_u32_le(h, st->hotbar_slot);
    inq_hash64_u32_le(h, st->party_stance);
    inq_hash64_u32_le(h, st->party_target);
    for (uint32_t i = 0u; i < INQ_SIM_ACTOR_COUNT; ++i) {
        const struct inq_sim_actor *a = &st->actors[i];
        uint32_t ctrl = (a->has_target ? 1u : 0u) |
                        (a->manual_control ? 2u : 0u) |
                        (a->attack_target != 0u ? 4u : 0u);
        inq_hash64_u32_le(h, ctrl);
        inq_hash64_i64_le(h, a->has_target ? a->target_x : 0);
        inq_hash64_i64_le(h, a->has_target ? a->target_y : 0);
        inq_hash64_u32_le(h, a->attack_target);
    }
}

static int64_t clamp_i64(int64_t v, int64_t lo, int64_t hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static uint32_t normalize_viewport_dim(uint32_t dim, uint32_t fallback)
{
    uint32_t d = dim ? dim : fallback;
    uint32_t max_dim = (uint32_t)INT32_MAX + 1u;
    return (d > max_dim) ? max_dim : d;
}

void inq_sim_viewport_to_world(int32_t vx, int32_t vy,
                               uint32_t viewport_w, uint32_t viewport_h,
                               int64_t *out_x, int64_t *out_y)
{
    uint32_t vw = normalize_viewport_dim(viewport_w, 800u);
    uint32_t vh = normalize_viewport_dim(viewport_h, 600u);
    int64_t max_x = (int64_t)(vw - 1u);
    int64_t max_y = (int64_t)(vh - 1u);
    int64_t cx = clamp_i64((int64_t)vx, 0, max_x);
    int64_t cy = clamp_i64((int64_t)vy, 0, max_y);
    int64_t wx = (max_x > 0) ? (((cx * 2 * INQ_ARENA_BOUND) / max_x) - INQ_ARENA_BOUND) : 0;
    int64_t wy = (max_y > 0) ? (((cy * 2 * INQ_ARENA_BOUND) / max_y) - INQ_ARENA_BOUND) : 0;
    if (out_x) *out_x = wx;
    if (out_y) *out_y = wy;
}

void inq_sim_world_to_viewport(int64_t wx, int64_t wy,
                               uint32_t viewport_w, uint32_t viewport_h,
                               int32_t *out_x, int32_t *out_y)
{
    uint32_t vw = normalize_viewport_dim(viewport_w, 800u);
    uint32_t vh = normalize_viewport_dim(viewport_h, 600u);
    int64_t max_x = (int64_t)(vw - 1u);
    int64_t max_y = (int64_t)(vh - 1u);
    int64_t cw_x = clamp_i64(wx, -INQ_ARENA_BOUND, INQ_ARENA_BOUND) + INQ_ARENA_BOUND;
    int64_t cw_y = clamp_i64(wy, -INQ_ARENA_BOUND, INQ_ARENA_BOUND) + INQ_ARENA_BOUND;
    int32_t sx = (int32_t)((cw_x * max_x + INQ_ARENA_BOUND) / (2 * INQ_ARENA_BOUND));
    int32_t sy = (int32_t)((cw_y * max_y + INQ_ARENA_BOUND) / (2 * INQ_ARENA_BOUND));
    if (out_x) *out_x = sx;
    if (out_y) *out_y = sy;
}

static void steer_actor_to(struct inq_sim_actor *a, int64_t tx, int64_t ty)
{
    a->target_x = tx;
    a->target_y = ty;
    a->has_target = true;
    a->manual_control = true;
    a->vel_x = clamp_i64(tx - a->pos_x, -INQ_VEL_MAX, INQ_VEL_MAX);
    a->vel_y = clamp_i64(ty - a->pos_y, -INQ_VEL_MAX, INQ_VEL_MAX);
}

static int64_t manhattan_dist_i64(int64_t ax, int64_t ay, int64_t bx, int64_t by)
{
    int64_t dx = ax - bx;
    int64_t dy = ay - by;
    if (dx < 0) dx = -dx;
    if (dy < 0) dy = -dy;
    return dx + dy;
}

static bool viewport_point_in_bounds(int32_t vx, int32_t vy,
                                     uint32_t viewport_w, uint32_t viewport_h)
{
    uint32_t vw = normalize_viewport_dim(viewport_w, 800u);
    uint32_t vh = normalize_viewport_dim(viewport_h, 600u);
    if (vw < INQ_SIM_MIN_POINTER_VIEWPORT || vh < INQ_SIM_MIN_POINTER_VIEWPORT)
        return false;
    return vx >= 0 && vy >= 0 && (int64_t)vx < (int64_t)vw && (int64_t)vy < (int64_t)vh;
}

static uint32_t pick_actor_at_viewport(const struct inq_sim_state *st,
                                       int32_t vx, int32_t vy,
                                       uint32_t viewport_w, uint32_t viewport_h)
{
    if (!viewport_point_in_bounds(vx, vy, viewport_w, viewport_h))
        return 0u;
    uint32_t vw = normalize_viewport_dim(viewport_w, 800u);
    uint32_t vh = normalize_viewport_dim(viewport_h, 600u);
    const int64_t sz_x = (vw >= 128u) ? 32 : (int64_t)(vw / 4u);
    const int64_t sz_y = (vh >= 128u) ? 32 : (int64_t)(vh / 4u);
    const int64_t half_x = sz_x / 2;
    const int64_t half_y = sz_y / 2;
    int64_t max_x = (int64_t)vw - sz_x;
    int64_t max_y = (int64_t)vh - sz_y;
    uint32_t best = 0u;
    int64_t best_by = INT64_MIN;
    int64_t best_d = INT64_MAX;
    for (uint32_t i = 1u; i < INQ_SIM_ACTOR_COUNT; ++i) {
        int32_t cx = 0, cy = 0;
        inq_sim_world_to_viewport(st->actors[i].pos_x, st->actors[i].pos_y, vw, vh, &cx, &cy);
        int64_t bx = clamp_i64((int64_t)cx - half_x, 0, max_x);
        int64_t by = clamp_i64((int64_t)cy - half_y, 0, max_y);
        if ((int64_t)vx >= bx && (int64_t)vx < bx + sz_x &&
            (int64_t)vy >= by && (int64_t)vy < by + sz_y) {
            int64_t dx = (int64_t)vx - (int64_t)cx;
            int64_t dy = (int64_t)vy - (int64_t)cy;
            if (dx < 0) dx = -dx;
            if (dy < 0) dy = -dy;
            int64_t d = dx + dy;
            /* Prefer actor closest to click center; break ties by foreground Y, keeping earlier index (allies before enemies) on exact ties. */
            if (best == 0u || d < best_d || (d == best_d && by > best_by)) {
                best = i;
                best_by = by;
                best_d = d;
            }
        }
    }
    return best;
}

static void apply_party_stance_targets(struct inq_sim_state *st, bool allow_attack)
{
    uint32_t stance = st->party_stance;
    if (stance == 0u || stance > 4u) return;
    const struct inq_sim_actor *player = &st->actors[0];
    uint32_t foe_idx = (st->party_target >= 4u &&
                        st->party_target < INQ_SIM_ACTOR_COUNT)
                     ? st->party_target : 4u;
    struct inq_sim_actor *foe = &st->actors[foe_idx];
    for (uint32_t i = 1u; i <= 3u && i < INQ_SIM_ACTOR_COUNT; ++i) {
        struct inq_sim_actor *ally = &st->actors[i];
        if (stance == 4u) {
            ally->has_target = false;
            ally->manual_control = true;
            ally->vel_x = 0;
            ally->vel_y = 0;
        } else if (stance == 2u) {
            steer_actor_to(ally, player->pos_x, player->pos_y);
        } else if (stance == 3u) {
            int64_t ox = ((int64_t)i - 2) * INT64_C(64) * INQ_Q16_ONE;
            int64_t gx = clamp_i64(player->pos_x + ox, -INQ_ARENA_BOUND, INQ_ARENA_BOUND);
            steer_actor_to(ally, gx, player->pos_y);
        } else {
            if (allow_attack &&
                manhattan_dist_i64(ally->pos_x, ally->pos_y, foe->pos_x, foe->pos_y) <= INQ_ATTACK_RANGE) {
                foe->hp -= 4;
                if (foe->hp <= 0) foe->hp = 100;
                ally->flags |= 4u;
            }
            steer_actor_to(ally, foe->pos_x, foe->pos_y);
        }
    }
}

bool inq_sim_apply_cmd(struct inq_sim_state *st, const struct inq_input_cmd *cmd,
                       uint32_t viewport_w, uint32_t viewport_h)
{
    if (!st || !cmd) return false;
    struct inq_sim_actor *player = &st->actors[0];
    switch (cmd->kind) {
    case INQ_CMD_MOVE_TO: {
        if (!viewport_point_in_bounds(cmd->x, cmd->y, viewport_w, viewport_h)) return false;
        int64_t tx = 0, ty = 0;
        inq_sim_viewport_to_world(cmd->x, cmd->y, viewport_w, viewport_h, &tx, &ty);
        player->attack_target = 0u;
        steer_actor_to(player, tx, ty);
        break;
    }
    case INQ_CMD_MOVE_DIR: {
        int64_t vx = ((int64_t)cmd->dx * INQ_VEL_MAX) / 32767;
        int64_t vy = ((int64_t)cmd->dy * INQ_VEL_MAX) / 32767;
        if (cmd->dx != 0 && vx == 0) vx = (cmd->dx > 0) ? 1 : -1;
        if (cmd->dy != 0 && vy == 0) vy = (cmd->dy > 0) ? 1 : -1;
        player->attack_target = 0u;
        player->has_target = false;
        player->manual_control = true;
        player->vel_x = clamp_i64(vx, -INQ_VEL_MAX, INQ_VEL_MAX);
        player->vel_y = clamp_i64(vy, -INQ_VEL_MAX, INQ_VEL_MAX);
        break;
    }
    case INQ_CMD_STOP_HOLD:
        player->attack_target = 0u;
        player->has_target = false;
        player->manual_control = true;
        player->vel_x = 0;
        player->vel_y = 0;
        break;
    case INQ_CMD_PRIMARY_ACTION: {
        if (!viewport_point_in_bounds(cmd->x, cmd->y, viewport_w, viewport_h)) return false;
        int64_t tx = 0, ty = 0;
        inq_sim_viewport_to_world(cmd->x, cmd->y, viewport_w, viewport_h, &tx, &ty);
        uint32_t target = pick_actor_at_viewport(st, cmd->x, cmd->y, viewport_w, viewport_h);
        if (target >= 4u) {
            st->party_target = target;
            int64_t reach = manhattan_dist_i64(player->pos_x, player->pos_y,
                                               st->actors[target].pos_x, st->actors[target].pos_y);
            if (reach <= INQ_ATTACK_RANGE) {
                st->actors[target].hp -= 10;
                if (st->actors[target].hp <= 0) st->actors[target].hp = 100;
                player->flags |= 4u;
                player->attack_target = 0u;
                player->has_target = false;
                player->manual_control = true;
                player->vel_x = 0;
                player->vel_y = 0;
            } else {
                player->attack_target = target;
                steer_actor_to(player, st->actors[target].pos_x, st->actors[target].pos_y);
            }
        } else {
            player->attack_target = 0u;
            steer_actor_to(player, tx, ty);
        }
        st->commanded_mask |= 1u;
        break;
    }
    case INQ_CMD_SECONDARY_ACTION: {
        if (!viewport_point_in_bounds(cmd->x, cmd->y, viewport_w, viewport_h)) return false;
        uint32_t target = pick_actor_at_viewport(st, cmd->x, cmd->y, viewport_w, viewport_h);
        if (target >= 4u &&
            manhattan_dist_i64(player->pos_x, player->pos_y,
                               st->actors[target].pos_x, st->actors[target].pos_y) <= INQ_ATTACK_RANGE) {
            st->party_target = target;
            struct inq_sim_actor *enemy = &st->actors[target];
            int64_t dx = enemy->pos_x - player->pos_x;
            int64_t dy = enemy->pos_y - player->pos_y;
            int64_t nx = (dx > 0) ? INQ_Q16_ONE : ((dx < 0) ? -INQ_Q16_ONE : 0);
            int64_t ny = (dy > 0) ? INQ_Q16_ONE : ((dy < 0) ? -INQ_Q16_ONE : 0);
            if (nx == 0 && ny == 0) nx = INQ_Q16_ONE;
            enemy->hp -= 5;
            if (enemy->hp <= 0) enemy->hp = 100;
            enemy->vel_x = clamp_i64(enemy->vel_x + nx, -INQ_VEL_MAX, INQ_VEL_MAX);
            enemy->vel_y = clamp_i64(enemy->vel_y + ny, -INQ_VEL_MAX, INQ_VEL_MAX);
            enemy->flags |= 8u;
            player->flags &= ~INQ_ACTOR_FLAG_SECONDARY_MISS;
        } else {
            player->flags |= INQ_ACTOR_FLAG_SECONDARY_MISS;
        }
        st->commanded_mask |= 2u;
        break;
    }
    case INQ_CMD_HOTBAR_SLOT:
        st->hotbar_slot = cmd->param % 10u;
        player->flags = (player->flags & ~0xF0u) | ((st->hotbar_slot & 0xFu) << 4);
        st->commanded_mask |= 4u;
        break;
    case INQ_CMD_PARTY_ATTACK:
    case INQ_CMD_PARTY_FOLLOW:
    case INQ_CMD_PARTY_GUARD:
    case INQ_CMD_PARTY_HOLD: {
        uint32_t stance = 1u;
        if (cmd->kind == INQ_CMD_PARTY_FOLLOW) stance = 2u;
        else if (cmd->kind == INQ_CMD_PARTY_GUARD) stance = 3u;
        else if (cmd->kind == INQ_CMD_PARTY_HOLD) stance = 4u;
        if (stance == 1u &&
            (st->party_target < 4u || st->party_target >= INQ_SIM_ACTOR_COUNT)) {
            st->party_target = (player->attack_target >= 4u &&
                                player->attack_target < INQ_SIM_ACTOR_COUNT)
                             ? player->attack_target : 4u;
        }
        st->party_stance = stance;
        st->commanded_mask |= 8u;
        apply_party_stance_targets(st, false);
        break;
    }
    default:
        return false;
    }
    struct inq_hash64 h;
    h.state = st->world_checksum_accum;
    inq_hash64_u32_le(&h, (uint32_t)cmd->kind);
    inq_hash64_u32_le(&h, (uint32_t)cmd->x);
    inq_hash64_u32_le(&h, (uint32_t)cmd->y);
    inq_hash64_u32_le(&h, (uint32_t)cmd->dx);
    inq_hash64_u32_le(&h, (uint32_t)cmd->dy);
    inq_hash64_u32_le(&h, cmd->param);
    st->world_checksum_accum = inq_hash64_finish(&h);
    return true;
}

void inq_sim_step(struct inq_sim_state *st)
{
    if (!st) return;
    ++st->tick;
    if (st->actors[0].attack_target >= 4u &&
        st->actors[0].attack_target < INQ_SIM_ACTOR_COUNT) {
        struct inq_sim_actor *player = &st->actors[0];
        struct inq_sim_actor *enemy = &st->actors[player->attack_target];
        if (manhattan_dist_i64(player->pos_x, player->pos_y,
                               enemy->pos_x, enemy->pos_y) <= INQ_ATTACK_RANGE) {
            enemy->hp -= 10;
            if (enemy->hp <= 0) enemy->hp = 100;
            player->flags |= 4u;
            player->attack_target = 0u;
            player->has_target = false;
            player->vel_x = 0;
            player->vel_y = 0;
        } else {
            steer_actor_to(player, enemy->pos_x, enemy->pos_y);
        }
    }
    apply_party_stance_targets(st, true);
    struct inq_hash64 h;
    h.state = st->world_checksum_accum;
    inq_hash64_u64_le(&h, st->tick);
    for (uint32_t i = 0u; i < INQ_SIM_ACTOR_COUNT; ++i) {
        int64_t ax = 0, ay = 0;
        if ((st->tick & 3u) == 0u) {
            ax = ((int64_t)inq_rng_range_u32(&st->streams[INQ_RNG_AI], 3u) - 1) * INT64_C(4096);
            ay = ((int64_t)inq_rng_range_u32(&st->streams[INQ_RNG_AI], 3u) - 1) * INT64_C(4096);
        }
        struct inq_sim_actor *a = &st->actors[i];
        if (a->has_target) {
            int64_t dx = a->target_x - a->pos_x;
            int64_t dy = a->target_y - a->pos_y;
            int64_t sx = clamp_i64(dx, -INQ_VEL_MAX, INQ_VEL_MAX);
            int64_t sy = clamp_i64(dy, -INQ_VEL_MAX, INQ_VEL_MAX);
            a->pos_x = clamp_i64(a->pos_x + sx, -INQ_ARENA_BOUND, INQ_ARENA_BOUND);
            a->pos_y = clamp_i64(a->pos_y + sy, -INQ_ARENA_BOUND, INQ_ARENA_BOUND);
            if (a->pos_x == a->target_x && a->pos_y == a->target_y) {
                a->vel_x = 0;
                a->vel_y = 0;
                a->has_target = false;
            } else {
                a->vel_x = clamp_i64(a->target_x - a->pos_x, -INQ_VEL_MAX, INQ_VEL_MAX);
                a->vel_y = clamp_i64(a->target_y - a->pos_y, -INQ_VEL_MAX, INQ_VEL_MAX);
            }
        } else if (a->manual_control) {
            step_axis(&a->pos_x, &a->vel_x, 0);
            step_axis(&a->pos_y, &a->vel_y, 0);
        } else {
            step_axis(&a->pos_x, &a->vel_x, ax);
            step_axis(&a->pos_y, &a->vel_y, ay);
        }
        if (inq_rng_range_u32(&st->streams[INQ_RNG_COMBAT], 16u) == 0u) {
            int32_t dmg = 1 + (int32_t)inq_rng_range_u32(&st->streams[INQ_RNG_COMBAT], 5u);
            st->actors[i].hp -= dmg;
            if (st->actors[i].hp <= 0)
                st->actors[i].hp = ((st->actors[i].flags & 1u) != 0u) ? 1 : 100;
        }
        hash_actor_base(&h, &st->actors[i]);
    }
    hash_sim_control_tail(&h, st);
    st->world_checksum_accum = inq_hash64_finish(&h);
}

uint64_t inq_sim_digest(const struct inq_sim_state *st)
{
    if (!st) return 0u;
    struct inq_hash64 h;
    inq_hash64_init(&h);
    inq_hash64_u64_le(&h, st->master_seed);
    inq_hash64_u64_le(&h, st->tick);
    inq_hash64_u64_le(&h, st->world_checksum_accum);
    for (uint32_t s = 0u; s < (uint32_t)INQ_RNG_STREAM_COUNT; ++s)
        inq_hash64_u64_le(&h, st->streams[s].state);
    for (uint32_t i = 0u; i < INQ_SIM_ACTOR_COUNT; ++i)
        hash_actor_base(&h, &st->actors[i]);
    hash_sim_control_tail(&h, st);
    return inq_hash64_finish(&h);
}

bool inq_sim_run_replay(uint64_t seed, uint64_t ticks, uint64_t *out_digest)
{
    if (!out_digest) return false;
    struct inq_sim_state st;
    inq_sim_init(&st, seed);
    for (uint64_t t = 0u; t < ticks; ++t)
        inq_sim_step(&st);
    *out_digest = inq_sim_digest(&st);
    return true;
}
