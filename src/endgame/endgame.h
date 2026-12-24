/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef INQ_ENDGAME_H
#define INQ_ENDGAME_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "core/core.h"

/** Return the endgame module name. */
const char *inq_endgame_name(void);

/** Return the endgame API version. */
unsigned int inq_endgame_api_version(void);

/* F-041: Three NG+ tiers, 7-school resistances, Exceptional/Sacred item tiers */
enum inq_eternal_tier {
    INQ_ETERNAL_PENITENT = 0,
    INQ_ETERNAL_HERETIC = 1,
    INQ_ETERNAL_APOCALYPTIC = 2,
    INQ_ETERNAL_TIER_COUNT = 3
};

enum inq_eternal_school {
    INQ_SCHOOL_DIVINE = 0,
    INQ_SCHOOL_TRUE_FAITH = 1,
    INQ_SCHOOL_MIRACLES = 2,
    INQ_SCHOOL_INQUISITORIAL = 3,
    INQ_SCHOOL_HERETICAL = 4,
    INQ_SCHOOL_PAGAN = 5,
    INQ_SCHOOL_INFERNAL = 6,
    INQ_SCHOOL_COUNT = 7
};

enum inq_item_tier {
    INQ_ITEM_TIER_NORMAL = 0,
    INQ_ITEM_TIER_EXCEPTIONAL = 1,
    INQ_ITEM_TIER_SACRED = 2,
    INQ_ITEM_TIER_COUNT = 3
};

enum inq_eternal_rarity {
    INQ_RARITY_NORMAL = 0,
    INQ_RARITY_MAGIC = 1,
    INQ_RARITY_RARE = 2,
    INQ_RARITY_SET = 3,
    INQ_RARITY_RELIC = 4,
    INQ_RARITY_COUNT = 5
};

enum inq_heresy_mutator {
    INQ_MUT_BLOOD_MOON    = 1u << 0,
    INQ_MUT_UNHOLY_AURA   = 1u << 1,
    INQ_MUT_CURSED_GROUND = 1u << 2,
    INQ_MUT_HERETIC_SWARM = 1u << 3,
    INQ_MUT_ARCANE_SURGE  = 1u << 4
};

/* F-042: Rotating Heresy Zones */
enum { INQ_HERESY_ZONE_POOL_SIZE = 12u };

/** Active rotating Heresy Zone descriptor derived deterministically from seed and epoch. */
struct inq_heresy_zone {
    char level_name[32];
    uint8_t act;
    uint8_t bonus_mlvl;
    uint16_t bonus_xp_pct;
    uint16_t bonus_mf_pct;
    uint8_t mutator_mask;
    uint64_t epoch;
};

/* F-043: Inquisition Warrants & Abyssal Catacombs */
/** Bounty contract targeting a zone, boss, and pack quota. */
struct inq_warrant {
    uint32_t serial;
    enum inq_eternal_tier tier;
    char zone[32];
    char boss_name[48];
    uint32_t affix_mask;
    uint16_t kills_required;
    uint16_t kills_done;
    bool completed;
    bool claimed;
    uint32_t reward_gold;
    uint32_t reward_prestige_xp;
    uint8_t uber_key_index; /* 0..2 if key awarded on claim, 0xFF otherwise */
};

/** Procedurally derived floor of the infinite Abyssal Catacombs. */
struct inq_catacomb_floor {
    uint32_t depth;
    uint64_t floor_seed;
    uint8_t archetype;
    uint16_t room_count;
    uint16_t monster_count;
    uint32_t hp_pct;
    uint32_t dmg_pct;
    bool has_boss;
};

/* F-044: Consecration Seals (Runewords), Relics, Class Sets, Cube */
enum inq_seal_id {
    INQ_SEAL_LUX = 0,
    INQ_SEAL_FIDES,
    INQ_SEAL_IGNOR,
    INQ_SEAL_ORDO,
    INQ_SEAL_LEX,
    INQ_SEAL_VITA,
    INQ_SEAL_MOR,
    INQ_SEAL_SPES,
    INQ_SEAL_IRA,
    INQ_SEAL_COR,
    INQ_SEAL_SOL,
    INQ_SEAL_REX,
    INQ_SEAL_COUNT = 12
};

enum inq_eternal_slot {
    INQ_ESLOT_WEAPON = 0,
    INQ_ESLOT_ARMOR  = 1,
    INQ_ESLOT_HELM   = 2,
    INQ_ESLOT_SHIELD = 3,
    INQ_ESLOT_CHARM  = 4,
    INQ_ESLOT_COUNT  = 5
};

enum {
    INQ_ETERNAL_RELIC_COUNT = 12u,
    INQ_ETERNAL_RELIC_CHARTER = 13u,
    INQ_ETERNAL_SET_COUNT = 3u,
    INQ_ETERNAL_CLASS_COUNT = 3u,
    INQ_ETERNAL_SET_PIECES = 4u,
    INQ_ETERNAL_RUNEWORD_COUNT = 6u,
    INQ_ETERNAL_GRAIL_TOTAL = 31u, /* 12 relics + 12 set pieces + 6 runewords + charter */
    INQ_ETERNAL_STASH_PAGES = 4u,
    INQ_ETERNAL_STASH_PAGE_SLOTS = 32u,
    INQ_ETERNAL_STASH_CAP = INQ_ETERNAL_STASH_PAGES * INQ_ETERNAL_STASH_PAGE_SLOTS,
    INQ_ETERNAL_MARTYR_CAP = 32u,
    INQ_ETERNAL_FALLEN_CAP = 256u,
    INQ_ETERNAL_WATERMARK_CAP = 64u
};

/** Endgame item record supporting Exceptional/Sacred tiers, Seals, Sets, and Relics. */
struct inq_eternal_item {
    char base_id[32];
    char display_name[64];
    uint8_t item_slot; /* enum inq_eternal_slot */
    enum inq_item_tier tier;
    enum inq_eternal_rarity rarity;
    uint16_t power;
    uint16_t req_level;
    uint16_t mf_bonus;
    int16_t resist_bonus[INQ_SCHOOL_COUNT];
    uint8_t socket_cap;
    uint8_t socket_count;
    uint8_t sockets[4]; /* enum inq_seal_id values */
    uint8_t runeword_id; /* 1..6 when active, 0 otherwise */
    uint8_t relic_id;    /* 1..12 ordinary Relics, 13 Charter, 0 otherwise */
    uint8_t set_id;      /* 1..3 when Set piece, 0 otherwise */
    uint8_t set_piece;   /* 0..3 within set */
    uint32_t affix_seed;
};

/** Aggregate active set bonuses evaluated across equipped items. */
struct inq_set_bonus_summary {
    uint8_t pieces_worn[INQ_ETERNAL_SET_COUNT];
    int32_t bonus_power;
    int32_t bonus_mf_pct;
    int32_t bonus_all_resist;
};

enum inq_cube_recipe {
    INQ_CUBE_UPGRADE_SEAL = 0,        /* 3 equal seals -> next seal */
    INQ_CUBE_UPGRADE_EXCEPTIONAL = 1, /* Normal item -> Exceptional tier */
    INQ_CUBE_UPGRADE_SACRED = 2,      /* Exceptional item -> Sacred tier */
    INQ_CUBE_REROLL_RARE = 3,         /* Reroll rare item affixes deterministically */
    INQ_CUBE_ADD_SOCKET = 4,          /* Add 1 socket up to slot max cap */
    INQ_CUBE_OPEN_UBER_TRIAL = 5      /* Consume 1 each of 3 Uber Keys -> unlock Uber Trial */
};

/* F-045: Uber Inquisition Trials */
enum inq_uber_trial_id {
    INQ_UBER_ARCH_JUDGE = 0,
    INQ_UBER_SEVEN_SCOURGES = 1,
    INQ_UBER_ASHEN_THRONE = 2,
    INQ_UBER_TRIAL_COUNT = 3
};

enum inq_prestige_stat {
    INQ_PRESTIGE_MIGHT = 0,
    INQ_PRESTIGE_WARDING = 1,
    INQ_PRESTIGE_FORTUNE = 2,
    INQ_PRESTIGE_VITALITY = 3,
    INQ_PRESTIGE_COUNT = 4
};

/* F-046: State, Shared Stash, Grail Codex, Hall of Martyrs */
/** Per-character Eternal Inquisition Mode state (isolated from Classic Mode via D-013). */
struct inq_bestiary_entry {
    char name[40];
    uint32_t kills;
    bool is_boss;
};

struct inq_eternal_state {
    uint64_t seed;
    uint64_t hero_id;
    enum inq_eternal_tier tier;
    uint8_t players; /* 1..8 */
    bool iron_inquisitor;
    bool fallen;
    uint8_t player_class; /* 0=Paladin, 1=Priest, 2=Thief */
    char char_name[32];
    int32_t char_level;
    uint32_t prestige_rank;
    uint64_t prestige_xp;
    uint32_t prestige_points;
    uint16_t prestige_alloc[INQ_PRESTIGE_COUNT];
    uint64_t rotation_epoch;
    uint32_t deepest_catacomb;
    uint32_t warrants_completed;
    uint32_t ng_plus_last_warrants;
    uint32_t ng_plus_last_catacomb;
    uint8_t uber_keys[INQ_UBER_TRIAL_COUNT];
    uint8_t uber_trials_unlocked; /* bitmask bits 0..2 */
    uint8_t uber_trials_cleared;  /* bitmask bits 0..2 */
    uint64_t total_kills;
    uint64_t loot_seq;
    uint64_t gold;
    uint32_t magic_find_pct;
    int16_t base_resist[INQ_SCHOOL_COUNT];
    struct inq_warrant active_warrant;
    bool has_active_warrant;
    struct inq_eternal_item equipped[INQ_ESLOT_COUNT];
    bool equipped_valid[INQ_ESLOT_COUNT];
    uint16_t seal_counts[INQ_SEAL_COUNT];
    bool catacomb_active;
    uint32_t catacomb_depth;
    uint16_t catacomb_kills_req, catacomb_kills_done;
    char catacomb_level[32];
    int32_t saved_bonus_hp;
    char return_level[32];
    int32_t return_x, return_y;
    bool uber_active;
    char uber_level[32];
    enum inq_uber_trial_id uber_trial_active;
    uint16_t uber_bosses_left;
    int16_t uber_boss_idx[3];
    bool crucible_active;
    uint32_t crucible_wave;
    uint32_t crucible_best_wave[INQ_ETERNAL_CLASS_COUNT];
    uint16_t crucible_wave_kills_left;
    uint8_t crucible_buff_mask;
    uint32_t ng_plus_cycle, respec_count;
    struct inq_bestiary_entry bestiary[64];
    uint32_t bestiary_count;
};

/** Fallen Iron Inquisitor memorial entry recorded in the Hall of Martyrs. */
struct inq_martyr_entry {
    uint64_t hero_id;
    char char_name[32];
    uint8_t player_class;
    enum inq_eternal_tier tier;
    int32_t char_level;
    uint32_t prestige_rank;
    uint32_t deepest_catacomb;
    uint64_t seed;
    char cause[48];
};

struct inq_eternal_hero_watermark {
    uint64_t hero_id;
    uint64_t loot_seq;
};

/** Shared Eternal Inquisition vault holding cross-character stash, Grail, and Martyrs. */
struct inq_eternal_vault {
    struct inq_eternal_item stash[INQ_ETERNAL_STASH_CAP];
    bool stash_occupied[INQ_ETERNAL_STASH_CAP];
    uint64_t shared_gold;
    uint64_t grail_mask; /* bits 0..11 relics, 12..23 sets, 24..29 runewords, 30 Charter */
    struct inq_martyr_entry martyrs[INQ_ETERNAL_MARTYR_CAP];
    uint32_t martyr_count;
    uint64_t hero_seq;
    uint64_t fallen_heroes[INQ_ETERNAL_FALLEN_CAP];
    uint32_t fallen_hero_count;
    struct inq_eternal_hero_watermark watermarks[INQ_ETERNAL_WATERMARK_CAP];
    uint32_t watermark_count;
};

struct inq_world;

bool inq_eternal_equip_from_stash(struct inq_eternal_state *st, struct inq_eternal_vault *vault, size_t stash_slot);
bool inq_eternal_unequip_to_stash(struct inq_eternal_state *st, struct inq_eternal_vault *vault, enum inq_eternal_slot slot);
void inq_eternal_calc_gear_bonuses(const struct inq_eternal_state *st, int32_t *out_power, int32_t *out_mf, int32_t *out_hp_bonus, int32_t out_resists[INQ_SCHOOL_COUNT], struct inq_set_bonus_summary *out_sets);
void inq_eternal_record_bestiary_kill(struct inq_eternal_state *st, const char *name, bool is_boss);
bool inq_eternal_grant_seal(struct inq_eternal_state *st, enum inq_seal_id seal, uint16_t count);

/** Zero-initialize for each world; base NPC stats are never compounded on rescale. */
struct inq_eternal_runtime {
    bool active;
    uint32_t scaled_level_gen;
    uint32_t scaled_depth;
    int8_t scaled_tier;
    uint8_t scaled_players;
    bool scaled_heresy;
    bool base_valid[256];
    int32_t base_hp[256];
    int32_t base_max_hp[256];
    int32_t base_attack_min[256];
    int32_t base_attack_max[256];
    int32_t base_exp_gain[256];
    bool was_dead[256];
    bool was_fallen;
};

struct inq_eternal_save_guard {
    int32_t player_hp, player_max_hp;
    bool has_player_hp;
    int32_t hp[256];
    int32_t max_hp[256];
    int32_t attack_min[256];
    int32_t attack_max[256];
    int32_t exp_gain[256];
    uint8_t affix_mask[256];
    bool saved[256];
    bool active;
};

/** Atomically replace the reserved $eternal script flags with encoded state. */
bool inq_eternal_world_store(struct inq_world *w, const struct inq_eternal_state *st);
/** Store state and temporarily expose base NPC stats for save capture. */
bool inq_eternal_world_begin_save(struct inq_world *w, struct inq_eternal_state *st,
                                   const struct inq_eternal_runtime *rt,
                                   struct inq_eternal_save_guard *out_guard);
/** Restore the exact live NPC stats after save capture. */
void inq_eternal_world_end_save(struct inq_world *w,
                                const struct inq_eternal_save_guard *guard);
/** Decode reserved flags; absence succeeds only when out_found is supplied. */
bool inq_eternal_world_load(const struct inq_world *w, struct inq_eternal_state *out_st,
                            bool *out_found);
bool inq_eternal_world_apply_scaling(struct inq_world *w, struct inq_eternal_state *st,
                                     struct inq_eternal_runtime *rt);
/** Track deaths once per NPC and grant loot into vault when supplied. */
bool inq_eternal_world_sync_tick(struct inq_world *w, struct inq_eternal_state *st,
                                 struct inq_eternal_vault *vault, struct inq_eternal_runtime *rt,
                                 bool *out_just_fell, bool *out_vault_dirty);
bool inq_eternal_enter_catacomb(struct inq_world *, struct inq_eternal_state *, struct inq_eternal_runtime *, uint32_t);
bool inq_eternal_exit_catacomb(struct inq_world *, struct inq_eternal_state *, struct inq_eternal_runtime *);
bool inq_eternal_enter_uber_trial(struct inq_world *, struct inq_eternal_state *, struct inq_eternal_runtime *, enum inq_uber_trial_id);
bool inq_eternal_start_crucible(struct inq_world *, struct inq_eternal_state *, struct inq_eternal_runtime *);
bool inq_eternal_crucible_next_wave(struct inq_world *, struct inq_eternal_state *, struct inq_eternal_runtime *, uint8_t);
bool inq_eternal_start_ng_plus(struct inq_world *, struct inq_eternal_state *, struct inq_eternal_runtime *);
bool inq_world_respec_player(struct inq_world *, struct inq_eternal_state *);
/** Accept exactly /players N or /seed; persist before applying world changes. */
bool inq_eternal_world_exec_command(struct inq_world *w, struct inq_eternal_state *st,
                                    struct inq_eternal_runtime *rt, const char *cmd);

/** Return canonical display name for an Eternal difficulty tier. */
const char *inq_eternal_tier_name(enum inq_eternal_tier tier);

/** Parse case-insensitive tier name ("penitent", "heretic", "apocalyptic"). */
bool inq_eternal_parse_tier(const char *s, enum inq_eternal_tier *out);

/** Return canonical name for one of the seven magic schools. */
const char *inq_eternal_school_name(enum inq_eternal_school school);

/** Return canonical Latin name for a Consecration Seal. */
const char *inq_eternal_seal_name(enum inq_seal_id seal);

/** Return tier-imposed resistance penalty (-25, -50, or -75). */
int32_t inq_eternal_tier_resist_penalty(enum inq_eternal_tier tier);

/** Return effective school resistance clamped to [-100, 85] after tier penalty. */
int32_t inq_eternal_effective_resist(int32_t base_resist, enum inq_eternal_tier tier);

/** Apply effective school resistance to raw damage using overflow-safe integer math. */
int32_t inq_eternal_apply_school_resist(int32_t raw_dmg, int32_t eff_resist);

/** Scale monster HP, damage, and XP deterministically for Eternal Mode parameters. */
void inq_eternal_scale_monster(int32_t base_hp, int32_t base_dmg, int32_t base_xp,
                               enum inq_eternal_tier tier, uint8_t players,
                               uint32_t catacomb_depth, bool is_heresy,
                               int32_t *out_hp, int32_t *out_dmg, int32_t *out_xp);

/** Scale item base power and level requirement by Normal/Exceptional/Sacred tier. */
void inq_eternal_scale_item_tier(uint16_t base_power, uint16_t base_req_level,
                                 enum inq_item_tier tier,
                                 uint16_t *out_power, uint16_t *out_req_level);

/** Compute the active Heresy Zone for seed, rotation epoch, and Eternal tier. */
bool inq_eternal_active_heresy_zone(uint64_t seed, uint64_t rotation_epoch,
                                    enum inq_eternal_tier tier,
                                    struct inq_heresy_zone *out);

/** Generate a new Inquisition Warrant on st (requires living state and none already active). */
bool inq_eternal_generate_warrant(struct inq_eternal_state *st);

/** Advance the active warrant kill counter and mark completed once quota is met. */
bool inq_eternal_warrant_record_kill(struct inq_eternal_state *st, uint32_t count);

/** Claim a completed warrant's gold, prestige XP, and optional Uber Key. */
bool inq_eternal_warrant_claim(struct inq_eternal_state *st);

/** Generate floor layout and scaling parameters for Abyssal Catacombs depth >= 1. */
bool inq_eternal_generate_catacomb_floor(uint64_t seed, uint32_t depth,
                                         enum inq_eternal_tier tier,
                                         struct inq_catacomb_floor *out);

/** Record completion of an Abyssal Catacombs floor and grant prestige progression. */
bool inq_eternal_complete_catacomb_floor(struct inq_eternal_state *st, uint32_t depth);

/** Apply diminishing returns to raw Magic Find percentage: (mf * 250) / (mf + 250). */
uint32_t inq_eternal_effective_mf(uint32_t raw_mf_pct);

/** Roll a deterministic Eternal loot drop from st's state and loot sequence counter. */
bool inq_eternal_roll_loot(struct inq_eternal_state *st, int32_t mlvl, bool is_boss,
                           struct inq_eternal_item *out);

/** Evaluate worn 2-piece and 4-piece Class Set bonuses across items[0..count). */
void inq_eternal_eval_set_bonuses(const struct inq_eternal_item *items, size_t count,
                                  struct inq_set_bonus_summary *out);

/** Socket a Consecration Seal into an item, activating any matching Runeword when full. */
bool inq_eternal_socket_seal(struct inq_eternal_item *item, enum inq_seal_id seal);

/** Execute one of the six Alchemical Cube recipes deterministically. */
bool inq_eternal_cube_transmute(struct inq_eternal_state *st, enum inq_cube_recipe recipe,
                                struct inq_eternal_item *io_item,
                                const uint8_t in_seals[3], uint8_t *out_seal);

/** Consume one of each Uber Key to unlock trial in st->uber_trials_unlocked. */
bool inq_eternal_open_uber_trial(struct inq_eternal_state *st, enum inq_uber_trial_id trial);

/** Mark an unlocked Uber Trial cleared and mint the Inquisitor's Charter Relic Charm. */
bool inq_eternal_complete_uber_trial(struct inq_eternal_state *st, enum inq_uber_trial_id trial,
                                     struct inq_eternal_item *out_charter);

/** Initialize a clean Eternal Inquisition state isolated from Classic worlds. */
void inq_eternal_state_init(struct inq_eternal_state *st, uint64_t seed,
                            enum inq_eternal_tier tier, uint8_t players,
                            bool iron_inquisitor, uint8_t player_class,
                            const char *char_name);

/** Set player difficulty scaling factor in [1, 8]. */
bool inq_eternal_set_players(struct inq_eternal_state *st, uint8_t players);

/** Execute `/players N` or `/seed` chat command cleanly. */
bool inq_eternal_exec_command(struct inq_eternal_state *st, const char *cmd,
                              char *reply, size_t reply_cap);

/** Award Prestige XP and grant rank + Prestige Points on rank-ups. */
void inq_eternal_add_prestige_xp(struct inq_eternal_state *st, uint64_t xp);

/** Spend one unallocated Prestige Point into stat. */
bool inq_eternal_spend_prestige_point(struct inq_eternal_state *st, enum inq_prestige_stat stat);

/** Record character death; enforces Iron Inquisitor permadeath and appends Hall of Martyrs. */
bool inq_eternal_record_death(struct inq_eternal_state *st, struct inq_eternal_vault *vault,
                              const char *cause);

/** Initialize an empty Shared Stash, Grail Codex, and Hall of Martyrs vault. */
void inq_eternal_vault_init(struct inq_eternal_vault *vault);

uint64_t inq_eternal_vault_allocate_hero_id(struct inq_eternal_vault *vault, uint64_t seed,
                                           uint8_t player_class, const char *char_name);
bool inq_eternal_vault_is_hero_fallen(const struct inq_eternal_vault *vault, uint64_t hero_id);
bool inq_eternal_vault_record_martyr(struct inq_eternal_vault *vault,
                                     const struct inq_eternal_state *st, const char *cause);
void inq_eternal_vault_record_loot_seq(struct inq_eternal_vault *vault,
                                       uint64_t hero_id, uint64_t loot_seq);
uint64_t inq_eternal_vault_hero_loot_seq(const struct inq_eternal_vault *vault,
                                        uint64_t hero_id);

/** Deposit an item into Shared Stash page [0..3], slot [0..31]. */
bool inq_eternal_stash_deposit(struct inq_eternal_vault *vault, uint8_t page, size_t slot,
                               const struct inq_eternal_item *item);

/** Withdraw and clear an item from Shared Stash page [0..3], slot [0..31]. */
bool inq_eternal_stash_withdraw(struct inq_eternal_vault *vault, uint8_t page, size_t slot,
                                struct inq_eternal_item *out_item);

/** Record any Relic, Class Set piece, or Runeword into the 31-entry Holy Grail Codex. */
bool inq_eternal_grail_record(struct inq_eternal_vault *vault,
                              const struct inq_eternal_item *item);

/** Count unique Grail entries unlocked in vault->grail_mask. */
uint32_t inq_eternal_grail_count(const struct inq_eternal_vault *vault);

/** Format seed as `seed=0x<16 lowercase hex digits>`. */
bool inq_eternal_format_seed(uint64_t seed, char *out, size_t cap);

/** Parse `seed=0x<hex>` or `0x<hex>` / decimal uint64 seed string. */
bool inq_eternal_parse_seed(const char *s, uint64_t *out_seed);

/** Compute canonical FNV-1a/64 digest of st. */
uint64_t inq_eternal_digest(const struct inq_eternal_state *st);

/** Compute canonical FNV-1a/64 digest of vault. */
uint64_t inq_eternal_vault_digest(const struct inq_eternal_vault *vault);

/** Encode Eternal state to portable INQE v2 binary buffer with FNV-1a/64 checksum. */
bool inq_eternal_state_encode(const struct inq_eternal_state *st,
                              uint8_t **out_buf, size_t *out_len);

/** Decode and strictly verify INQE v1 or v2 without mutating out_st on failure. */
bool inq_eternal_state_decode(const uint8_t *buf, size_t len,
                              struct inq_eternal_state *out_st);

/** Encode Shared Vault to portable INQV v1 binary buffer with FNV-1a/64 checksum. */
bool inq_eternal_vault_encode(const struct inq_eternal_vault *vault,
                              uint8_t **out_buf, size_t *out_len);

/** Decode and strictly verify INQV v1 binary buffer without mutating out_vault on failure. */
bool inq_eternal_vault_decode(const uint8_t *buf, size_t len,
                              struct inq_eternal_vault *out_vault);

#endif /* INQ_ENDGAME_H */
