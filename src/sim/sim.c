/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "sim.h"

#include <string.h>

#define INQ_Q16_ONE INT64_C(65536)
#define INQ_ARENA_BOUND (INT64_C(1024) * INQ_Q16_ONE)
#define INQ_VEL_MAX (INT64_C(8) * INQ_Q16_ONE)

const char *inq_sim_name(void)
{
    return "sim";
}

unsigned int inq_sim_api_version(void)
{
    return 1u;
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

static void hash_actor(struct inq_hash64 *h, const struct inq_sim_actor *a)
{
    inq_hash64_i64_le(h, a->pos_x);
    inq_hash64_i64_le(h, a->pos_y);
    inq_hash64_i64_le(h, a->vel_x);
    inq_hash64_i64_le(h, a->vel_y);
    inq_hash64_u32_le(h, (uint32_t)a->hp);
    inq_hash64_u32_le(h, a->flags);
}

void inq_sim_step(struct inq_sim_state *st)
{
    if (!st) return;
    ++st->tick;
    struct inq_hash64 h;
    h.state = st->world_checksum_accum;
    inq_hash64_u64_le(&h, st->tick);
    for (uint32_t i = 0u; i < INQ_SIM_ACTOR_COUNT; ++i) {
        int64_t ax = 0, ay = 0;
        if ((st->tick & 3u) == 0u) {
            ax = ((int64_t)inq_rng_range_u32(&st->streams[INQ_RNG_AI], 3u) - 1) * INT64_C(4096);
            ay = ((int64_t)inq_rng_range_u32(&st->streams[INQ_RNG_AI], 3u) - 1) * INT64_C(4096);
        }
        step_axis(&st->actors[i].pos_x, &st->actors[i].vel_x, ax);
        step_axis(&st->actors[i].pos_y, &st->actors[i].vel_y, ay);
        if (inq_rng_range_u32(&st->streams[INQ_RNG_COMBAT], 16u) == 0u) {
            int32_t dmg = 1 + (int32_t)inq_rng_range_u32(&st->streams[INQ_RNG_COMBAT], 5u);
            st->actors[i].hp -= dmg;
            if (st->actors[i].hp <= 0)
                st->actors[i].hp = (st->actors[i].flags == 1u) ? 1 : 100;
        }
        hash_actor(&h, &st->actors[i]);
    }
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
        hash_actor(&h, &st->actors[i]);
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
