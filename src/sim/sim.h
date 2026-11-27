/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef INQ_SIM_H
#define INQ_SIM_H

#include <stdbool.h>
#include <stdint.h>

#include "core/core.h"

/** Return the simulation module name. */
const char *inq_sim_name(void);

/** Return the simulation API version. */
unsigned int inq_sim_api_version(void);

#define INQ_SIM_HZ 30u
#define INQ_SIM_SUBNS_PER_STEP UINT64_C(1000000000)
#define INQ_SIM_MAX_FRAME_NS UINT64_C(250000000)
#define INQ_SIM_MAX_STEPS_PER_FRAME 8u
#define INQ_SIM_ACTOR_COUNT 8u

/** Exact rational 30 Hz fixed-step tick accumulator. */
struct inq_tick_clock {
    uint64_t accum_sub_ns;
    uint64_t total_steps;
};

/** Reset clock state to zero. */
void inq_tick_clock_init(struct inq_tick_clock *clk);

/** Clamp delta_ns to 250ms, advance at 30 Hz (max 8 steps), drop excess backlog. */
uint32_t inq_tick_clock_advance(struct inq_tick_clock *clk, uint64_t delta_ns);

/** Deterministic Q16.16 fixed-point simulation actor. */
struct inq_sim_actor {
    int64_t pos_x;
    int64_t pos_y;
    int64_t vel_x;
    int64_t vel_y;
    int32_t hp;
    uint32_t flags;
};

/** Full deterministic simulation state (zero floating-point). */
struct inq_sim_state {
    uint64_t master_seed;
    uint64_t tick;
    uint64_t world_checksum_accum;
    struct inq_rng streams[INQ_RNG_STREAM_COUNT];
    struct inq_sim_actor actors[INQ_SIM_ACTOR_COUNT];
};

/** Initialize a deterministic world from seed. */
void inq_sim_init(struct inq_sim_state *st, uint64_t seed);

/** Advance simulation state by one fixed 30 Hz step. */
void inq_sim_step(struct inq_sim_state *st);

/** Return canonical little-endian FNV-1a/64 digest of the current state. */
uint64_t inq_sim_digest(const struct inq_sim_state *st);

/** Run a fresh deterministic replay for ticks steps and write its digest. */
bool inq_sim_run_replay(uint64_t seed, uint64_t ticks, uint64_t *out_digest);

#endif /* INQ_SIM_H */
