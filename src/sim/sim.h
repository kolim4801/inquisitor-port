/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef INQ_SIM_H
#define INQ_SIM_H

#include <stdbool.h>
#include <stdint.h>

#include "core/core.h"
#include "input/input.h"

/** Return the simulation module name. */
const char *inq_sim_name(void);

/** Return the simulation API version. */
unsigned int inq_sim_api_version(void);

#define INQ_SIM_HZ 30u
#define INQ_SIM_SUBNS_PER_STEP UINT64_C(1000000000)
#define INQ_SIM_MAX_FRAME_NS UINT64_C(250000000)
#define INQ_SIM_MAX_STEPS_PER_FRAME 8u
#define INQ_SIM_ACTOR_COUNT 8u
#define INQ_ACTOR_FLAG_SECONDARY_MISS 0x100u
#define INQ_SIM_MIN_POINTER_VIEWPORT 16u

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
    int64_t target_x;
    int64_t target_y;
    bool has_target;
    bool manual_control;
    uint32_t attack_target;
};

/** Full deterministic simulation state (zero floating-point). */
struct inq_sim_state {
    uint64_t master_seed;
    uint64_t tick;
    uint64_t world_checksum_accum;
    uint32_t hotbar_slot;
    uint32_t party_stance;
    uint32_t party_target;
    uint32_t commanded_mask;
    struct inq_rng streams[INQ_RNG_STREAM_COUNT];
    struct inq_sim_actor actors[INQ_SIM_ACTOR_COUNT];
};

/** Initialize a deterministic world from seed. */
void inq_sim_init(struct inq_sim_state *st, uint64_t seed);

/** Advance simulation state by one fixed 30 Hz step. */
void inq_sim_step(struct inq_sim_state *st);

/** Map logical viewport coordinates [0..viewport_w-1]x[0..viewport_h-1] into Q16.16 arena coordinates (clamping out-of-range inputs; 0 defaults to 800x600). */
void inq_sim_viewport_to_world(int32_t vx, int32_t vy,
                               uint32_t viewport_w, uint32_t viewport_h,
                               int64_t *out_x, int64_t *out_y);

/** Map Q16.16 arena coordinates into logical viewport coordinates [0..viewport_w-1]x[0..viewport_h-1] (0 defaults to 800x600). */
void inq_sim_world_to_viewport(int64_t wx, int64_t wy,
                               uint32_t viewport_w, uint32_t viewport_h,
                               int32_t *out_x, int32_t *out_y);

/** Apply one logical gameplay input command to deterministic sim state. Pointer commands require viewport dimensions >= INQ_SIM_MIN_POINTER_VIEWPORT (0 defaults to 800x600) and coordinates within [0..viewport_w-1]x[0..viewport_h-1]. Returns true if consumed. */
bool inq_sim_apply_cmd(struct inq_sim_state *st, const struct inq_input_cmd *cmd,
                       uint32_t viewport_w, uint32_t viewport_h);

/** Return canonical little-endian FNV-1a/64 digest of the current state. */
uint64_t inq_sim_digest(const struct inq_sim_state *st);

/** Run a fresh deterministic replay for ticks steps and write its digest. */
bool inq_sim_run_replay(uint64_t seed, uint64_t ticks, uint64_t *out_digest);

#endif /* INQ_SIM_H */
