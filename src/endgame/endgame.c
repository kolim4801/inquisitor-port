/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "endgame/endgame.h"
#include "sim/world.h"

#include <ctype.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    INQ_ENDGAME_STATE_MAGIC = 0x45514E49u, /* "INQE" little-endian */
    INQ_ENDGAME_VAULT_MAGIC = 0x56514E49u, /* "INQV" little-endian */
    INQ_ENDGAME_CODEC_VER = 1u
};

static const char *const s_tier_names[INQ_ETERNAL_TIER_COUNT] = {
    "Penitent",
    "Heretic",
    "Apocalyptic"
};

static const char *const s_school_names[INQ_SCHOOL_COUNT] = {
    "Divine",
    "True Faith",
    "Miracles",
    "Inquisitorial",
    "Heretical",
    "Pagan",
    "Infernal"
};

static const char *const s_seal_names[INQ_SEAL_COUNT] = {
    "Lux", "Fides", "Ignor", "Ordo",
    "Lex", "Vita",  "Mor",   "Spes",
    "Ira", "Cor",   "Sol",   "Rex"
};

struct heresy_zone_def {
    const char *level_name;
    uint8_t act;
    const char *boss_name;
};

static const struct heresy_zone_def s_heresy_zones[INQ_HERESY_ZONE_POOL_SIZE] = {
    { "hillbrandt",      1u, "Ash-Templar Varek" },
    { "mc_cem",          1u, "Warden Malakor" },
    { "im1",             1u, "Foreman Kragg" },
    { "gatzburg_vychod", 2u, "Countess Sabina" },
    { "gatzburg_zapad",  2u, "Prior Sammael" },
    { "gln_temple",      2u, "Confessor Orlin" },
    { "rcat1",           2u, "Ossuary Sovereign" },
    { "alvaron_jv",      3u, "Prefect Valen" },
    { "cs_citadel",      3u, "Arch-Marshal Drex" },
    { "muc1",            3u, "Executioner Nyr" },
    { "blut1",           3u, "Prelate Seraphim" },
    { "ctd1",            3u, "Avatar of Malice" }
};

struct relic_def {
    const char *base_id;
    const char *name;
    uint8_t slot;
    enum inq_item_tier tier;
    uint16_t power;
    uint16_t req_level;
    uint16_t mf;
    uint8_t school;
    int16_t resist;
};

static const struct relic_def s_relics[INQ_ETERNAL_RELIC_COUNT] = {
    { "RelicLuxBlade",    "Sanctified Edge of Lux",       INQ_ESLOT_WEAPON, INQ_ITEM_TIER_SACRED,      260u, 55u, 25u, INQ_SCHOOL_DIVINE,        20 },
    { "RelicPenitentMail","Hairshirt of Penance",          INQ_ESLOT_ARMOR,  INQ_ITEM_TIER_EXCEPTIONAL, 180u, 38u, 30u, INQ_SCHOOL_TRUE_FAITH,    25 },
    { "RelicWitchBane",   "Hammer of the Witchfinder",     INQ_ESLOT_WEAPON, INQ_ITEM_TIER_SACRED,      295u, 62u, 15u, INQ_SCHOOL_INQUISITORIAL, 20 },
    { "RelicAegisCrest",  "Vowkeeper's Bulwark",           INQ_ESLOT_SHIELD, INQ_ITEM_TIER_SACRED,      240u, 58u, 20u, INQ_SCHOOL_MIRACLES,      30 },
    { "RelicHereticCowl", "Miter of Severed Tongues",      INQ_ESLOT_HELM,   INQ_ITEM_TIER_EXCEPTIONAL, 175u, 42u, 45u, INQ_SCHOOL_HERETICAL,     25 },
    { "RelicPaganIdol",   "Shattered Oak Crown",           INQ_ESLOT_HELM,   INQ_ITEM_TIER_SACRED,      220u, 60u, 50u, INQ_SCHOOL_PAGAN,         30 },
    { "RelicInfernalEdge","Cinderfang Falchion",           INQ_ESLOT_WEAPON, INQ_ITEM_TIER_SACRED,      310u, 68u, 20u, INQ_SCHOOL_INFERNAL,      25 },
    { "RelicChaliceWard", "Chalice-Plate of Hillbrandt",   INQ_ESLOT_ARMOR,  INQ_ITEM_TIER_SACRED,      275u, 65u, 35u, INQ_SCHOOL_DIVINE,        25 },
    { "RelicGrailShield", "Silver Pavise of Alvaron",      INQ_ESLOT_SHIELD, INQ_ITEM_TIER_EXCEPTIONAL, 195u, 45u, 40u, INQ_SCHOOL_INQUISITORIAL, 25 },
    { "RelicPyreSignet",  "Torchbearer's War-Charm",       INQ_ESLOT_CHARM,  INQ_ITEM_TIER_EXCEPTIONAL, 140u, 40u, 60u, INQ_SCHOOL_INFERNAL,      18 },
    { "RelicCatacombKey", "Ossuary Reliquary",             INQ_ESLOT_CHARM,  INQ_ITEM_TIER_SACRED,      190u, 64u, 55u, INQ_SCHOOL_HERETICAL,     22 },
    { "RelicDawnStar",    "Morningstar of First Judgment", INQ_ESLOT_WEAPON, INQ_ITEM_TIER_SACRED,      330u, 72u, 35u, INQ_SCHOOL_MIRACLES,      30 }
};

struct set_piece_def {
    const char *base_id;
    const char *name;
    uint8_t slot;
    uint16_t power;
    uint16_t req_level;
    uint16_t mf;
    int16_t all_resist;
};

static const struct set_piece_def s_set_pieces[INQ_ETERNAL_SET_COUNT][INQ_ETERNAL_SET_PIECES] = {
    {
        { "SetPalWeapon", "Arch-Inquisitor's Judgment",     INQ_ESLOT_WEAPON, 245u, 54u, 15u, 12 },
        { "SetPalArmor",  "Arch-Inquisitor's Cuirass",      INQ_ESLOT_ARMOR,  260u, 56u, 15u, 18 },
        { "SetPalHelm",   "Arch-Inquisitor's Barbute",      INQ_ESLOT_HELM,   180u, 52u, 25u, 15 },
        { "SetPalShield", "Arch-Inquisitor's Kite Shield",  INQ_ESLOT_SHIELD, 230u, 55u, 20u, 22 }
    },
    {
        { "SetPriWeapon", "Miracle-Bearer's Crozier",       INQ_ESLOT_WEAPON, 235u, 54u, 25u, 15 },
        { "SetPriArmor",  "Miracle-Bearer's Vestments",     INQ_ESLOT_ARMOR,  240u, 56u, 30u, 20 },
        { "SetPriHelm",   "Miracle-Bearer's Tiara",         INQ_ESLOT_HELM,   175u, 52u, 35u, 18 },
        { "SetPriShield", "Miracle-Bearer's Censer Ward",   INQ_ESLOT_SHIELD, 215u, 55u, 25u, 24 }
    },
    {
        { "SetThiWeapon", "Silent Verdict Stiletto",        INQ_ESLOT_WEAPON, 255u, 54u, 30u, 10 },
        { "SetThiArmor",  "Silent Verdict Brigandine",      INQ_ESLOT_ARMOR,  225u, 56u, 35u, 15 },
        { "SetThiHelm",   "Silent Verdict Domina Mask",     INQ_ESLOT_HELM,   185u, 52u, 40u, 14 },
        { "SetThiShield", "Silent Verdict Buckler",         INQ_ESLOT_SHIELD, 205u, 55u, 30u, 18 }
    }
};

struct runeword_def {
    uint8_t id;
    const char *name;
    uint8_t slot;
    uint8_t seal_count;
    uint8_t seals[4];
    uint16_t bonus_power;
    uint16_t bonus_mf;
    int16_t all_resist;
};

static const struct runeword_def s_runewords[INQ_ETERNAL_RUNEWORD_COUNT] = {
    { 1u, "Light of the Ordo", INQ_ESLOT_WEAPON, 2u,
      { INQ_SEAL_LUX, INQ_SEAL_ORDO, 0u, 0u }, 40u, 15u, 10 },
    { 2u, "Bulwark of Faith",  INQ_ESLOT_SHIELD, 2u,
      { INQ_SEAL_FIDES, INQ_SEAL_VITA, 0u, 0u }, 45u, 10u, 15 },
    { 3u, "Crown of Dawn",     INQ_ESLOT_HELM,   2u,
      { INQ_SEAL_SPES, INQ_SEAL_SOL, 0u, 0u }, 35u, 35u, 12 },
    { 4u, "Vestment of Law",   INQ_ESLOT_ARMOR,  3u,
      { INQ_SEAL_ORDO, INQ_SEAL_LEX, INQ_SEAL_VITA, 0u }, 70u, 20u, 20 },
    { 5u, "Sovereign Wrath",   INQ_ESLOT_WEAPON, 4u,
      { INQ_SEAL_IRA, INQ_SEAL_MOR, INQ_SEAL_SOL, INQ_SEAL_REX }, 120u, 30u, 20 },
    { 6u, "Mantle of the Rex", INQ_ESLOT_ARMOR,  4u,
      { INQ_SEAL_FIDES, INQ_SEAL_COR, INQ_SEAL_SOL, INQ_SEAL_REX }, 110u, 40u, 30 }
};

static void copy_cstr(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0u)
        return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t n = strlen(src);
    if (n >= cap)
        n = cap - 1u;
    if (n > 0u)
        memcpy(dst, src, n);
    dst[n] = '\0';
}

static bool ascii_ci_eq(const char *a, const char *b)
{
    if (!a || !b)
        return false;
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b))
            return false;
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

static uint64_t mix_seed(uint64_t seed, uint64_t domain, uint64_t subkey)
{
    struct inq_hash64 h;
    inq_hash64_init(&h);
    inq_hash64_u64_le(&h, seed);
    inq_hash64_u64_le(&h, domain);
    inq_hash64_u64_le(&h, subkey);
    return inq_hash64_finish(&h);
}

static uint64_t eternal_hero_id(uint64_t seed, uint8_t player_class,
                                 const char *char_name, uint64_t serial)
{
    struct inq_hash64 h;
    inq_hash64_init(&h);
    inq_hash64_u64_le(&h, seed);
    inq_hash64_u32_le(&h, player_class);
    if (char_name)
        inq_hash64_bytes(&h, char_name, strlen(char_name));
    uint64_t id = mix_seed(inq_hash64_finish(&h), UINT64_C(0x4845524F), serial);
    return id != 0u ? id : UINT64_C(1);
}

static int32_t mul_pct_clamp_i32(int64_t val, uint64_t pct)
{
    if (val <= 0)
        return 0;
    if (pct == 0u)
        return 1;
    uint64_t uval = (uint64_t)val;
    if (pct > UINT64_MAX / uval)
        return INT32_MAX;
    uint64_t scaled = (uval * pct) / 100u;
    if (scaled == 0u)
        return 1;
    return scaled > (uint64_t)INT32_MAX ? INT32_MAX : (int32_t)scaled;
}

static uint16_t add_u16_clamp(uint16_t a, uint32_t b)
{
    uint32_t s = (uint32_t)a + b;
    return s > UINT16_MAX ? UINT16_MAX : (uint16_t)s;
}

static int16_t add_i16_clamp(int16_t a, int32_t b)
{
    int32_t s = (int32_t)a + b;
    if (s > INT16_MAX)
        return INT16_MAX;
    if (s < INT16_MIN)
        return INT16_MIN;
    return (int16_t)s;
}

static uint8_t slot_max_sockets(uint8_t slot)
{
    switch (slot) {
    case INQ_ESLOT_WEAPON:
    case INQ_ESLOT_ARMOR:
    case INQ_ESLOT_SHIELD:
        return 4u;
    case INQ_ESLOT_HELM:
        return 3u;
    default:
        return 0u;
    }
}

const char *inq_endgame_name(void)
{
    return "endgame";
}

unsigned int inq_endgame_api_version(void)
{
    return 1u;
}

const char *inq_eternal_tier_name(enum inq_eternal_tier tier)
{
    return (unsigned)tier < INQ_ETERNAL_TIER_COUNT ? s_tier_names[tier] : "Unknown";
}

bool inq_eternal_parse_tier(const char *s, enum inq_eternal_tier *out)
{
    if (!s || !out)
        return false;
    for (unsigned i = 0u; i < INQ_ETERNAL_TIER_COUNT; ++i) {
        if (ascii_ci_eq(s, s_tier_names[i])) {
            *out = (enum inq_eternal_tier)i;
            return true;
        }
    }
    return false;
}

const char *inq_eternal_school_name(enum inq_eternal_school school)
{
    return (unsigned)school < INQ_SCHOOL_COUNT ? s_school_names[school] : "Unknown";
}

const char *inq_eternal_seal_name(enum inq_seal_id seal)
{
    return (unsigned)seal < INQ_SEAL_COUNT ? s_seal_names[seal] : "Unknown";
}

int32_t inq_eternal_tier_resist_penalty(enum inq_eternal_tier tier)
{
    static const int32_t pen[INQ_ETERNAL_TIER_COUNT] = { -25, -50, -75 };
    return (unsigned)tier < INQ_ETERNAL_TIER_COUNT ? pen[tier] : -25;
}

int32_t inq_eternal_effective_resist(int32_t base_resist, enum inq_eternal_tier tier)
{
    int64_t eff = (int64_t)base_resist + inq_eternal_tier_resist_penalty(tier);
    if (eff < -100)
        return -100;
    if (eff > 85)
        return 85;
    return (int32_t)eff;
}

int32_t inq_eternal_apply_school_resist(int32_t raw_dmg, int32_t eff_resist)
{
    if (raw_dmg <= 0)
        return 0;
    int32_t r = eff_resist;
    if (r < -100)
        r = -100;
    else if (r > 85)
        r = 85;
    int64_t scaled = ((int64_t)raw_dmg * (int64_t)(100 - r) + 50) / 100;
    if (scaled < 1)
        return 1;
    return scaled > INT32_MAX ? INT32_MAX : (int32_t)scaled;
}

void inq_eternal_scale_monster(int32_t base_hp, int32_t base_dmg, int32_t base_xp,
                               enum inq_eternal_tier tier, uint8_t players,
                               uint32_t catacomb_depth, bool is_heresy,
                               int32_t *out_hp, int32_t *out_dmg, int32_t *out_xp)
{
    static const uint64_t hp_tier_pct[INQ_ETERNAL_TIER_COUNT] = { 150u, 240u, 380u };
    static const uint64_t dmg_tier_pct[INQ_ETERNAL_TIER_COUNT] = { 125u, 165u, 220u };
    static const uint64_t xp_tier_pct[INQ_ETERNAL_TIER_COUNT] = { 160u, 260u, 420u };
    unsigned ti = (unsigned)tier < INQ_ETERNAL_TIER_COUNT ? (unsigned)tier : 0u;
    uint8_t pl = players < 1u ? 1u : (players > 8u ? 8u : players);

    int32_t hp = mul_pct_clamp_i32(base_hp, hp_tier_pct[ti]);
    int32_t dmg = mul_pct_clamp_i32(base_dmg, dmg_tier_pct[ti]);
    int32_t xp = mul_pct_clamp_i32(base_xp, xp_tier_pct[ti]);

    if (pl > 1u) {
        hp = mul_pct_clamp_i32(hp, 100u + (uint64_t)(pl - 1u) * 50u);
        xp = mul_pct_clamp_i32(xp, 100u + (uint64_t)(pl - 1u) * 35u);
    }
    if (catacomb_depth > 1u) {
        uint64_t d = (uint64_t)(catacomb_depth - 1u);
        uint64_t d_hp = d > 1000000u ? 1000000u * 18u : d * 18u;
        uint64_t d_dmg = d > 1000000u ? 1000000u * 9u : d * 9u;
        uint64_t d_xp = d > 1000000u ? 1000000u * 14u : d * 14u;
        hp = mul_pct_clamp_i32(hp, 100u + d_hp);
        dmg = mul_pct_clamp_i32(dmg, 100u + d_dmg);
        xp = mul_pct_clamp_i32(xp, 100u + d_xp);
    }
    if (is_heresy) {
        hp = mul_pct_clamp_i32(hp, 130u);
        dmg = mul_pct_clamp_i32(dmg, 115u);
        xp = mul_pct_clamp_i32(xp, 140u);
    }

    if (out_hp)
        *out_hp = hp;
    if (out_dmg)
        *out_dmg = dmg;
    if (out_xp)
        *out_xp = xp;
}

void inq_eternal_scale_item_tier(uint16_t base_power, uint16_t base_req_level,
                                 enum inq_item_tier tier,
                                 uint16_t *out_power, uint16_t *out_req_level)
{
    uint32_t pct = 100u;
    uint32_t lvl_add = 0u;
    if (tier == INQ_ITEM_TIER_EXCEPTIONAL) {
        pct = 135u;
        lvl_add = 15u;
    } else if (tier == INQ_ITEM_TIER_SACRED) {
        pct = 180u;
        lvl_add = 30u;
    }
    uint32_t scaled_p = ((uint32_t)base_power * pct) / 100u;
    if (base_power > 0u && scaled_p == 0u)
        scaled_p = 1u;
    if (scaled_p > UINT16_MAX)
        scaled_p = UINT16_MAX;
    if (out_power)
        *out_power = (uint16_t)scaled_p;
    if (out_req_level)
        *out_req_level = add_u16_clamp(base_req_level, lvl_add);
}

bool inq_eternal_active_heresy_zone(uint64_t seed, uint64_t rotation_epoch,
                                    enum inq_eternal_tier tier,
                                    struct inq_heresy_zone *out)
{
    if (!out || (unsigned)tier >= INQ_ETERNAL_TIER_COUNT)
        return false;
    struct inq_rng rng;
    inq_rng_seed_stream(&rng, mix_seed(seed, UINT64_C(0x484552455359), rotation_epoch),
                        INQ_RNG_WORLD);
    uint32_t idx = inq_rng_range_u32(&rng, INQ_HERESY_ZONE_POOL_SIZE);
    uint32_t m_bits = (inq_rng_range_u32(&rng, 31u) + 1u) & 31u;
    if (tier == INQ_ETERNAL_APOCALYPTIC)
        m_bits |= INQ_MUT_BLOOD_MOON;

    memset(out, 0, sizeof *out);
    copy_cstr(out->level_name, sizeof out->level_name, s_heresy_zones[idx].level_name);
    out->act = s_heresy_zones[idx].act;
    out->bonus_mlvl = (uint8_t)(2u + (unsigned)tier * 3u);
    out->bonus_xp_pct = (uint16_t)(25u + (unsigned)tier * 20u);
    out->bonus_mf_pct = (uint16_t)(30u + (unsigned)tier * 25u);
    out->mutator_mask = (uint8_t)m_bits;
    out->epoch = rotation_epoch;
    return true;
}

bool inq_eternal_generate_warrant(struct inq_eternal_state *st)
{
    if (!st || st->fallen || st->has_active_warrant ||
        (unsigned)st->tier >= INQ_ETERNAL_TIER_COUNT)
        return false;
    uint32_t next_serial = st->warrants_completed + 1u;
    struct inq_rng rng;
    inq_rng_seed_stream(&rng, mix_seed(st->seed, UINT64_C(0x57415252414E54), next_serial),
                        INQ_RNG_SPAWN);
    uint32_t z = inq_rng_range_u32(&rng, INQ_HERESY_ZONE_POOL_SIZE);
    uint32_t affixes = (inq_rng_range_u32(&rng, 31u) + 1u);
    uint16_t quota = (uint16_t)(12u + inq_rng_range_u32(&rng, 19u) + (unsigned)st->tier * 4u);
    uint8_t key_idx = (next_serial % 4u != 0u)
        ? (uint8_t)((next_serial - 1u) % INQ_UBER_TRIAL_COUNT)
        : UINT8_MAX;

    struct inq_warrant w = { 0 };
    w.serial = next_serial;
    w.tier = st->tier;
    copy_cstr(w.zone, sizeof w.zone, s_heresy_zones[z].level_name);
    copy_cstr(w.boss_name, sizeof w.boss_name, s_heresy_zones[z].boss_name);
    w.affix_mask = affixes;
    w.kills_required = quota;
    w.reward_gold = (uint32_t)(500u + (uint32_t)quota * 25u * ((uint32_t)st->tier + 1u));
    w.reward_prestige_xp = (uint32_t)(300u + (uint32_t)quota * 20u * ((uint32_t)st->tier + 1u));
    w.uber_key_index = key_idx;

    st->active_warrant = w;
    st->has_active_warrant = true;
    return true;
}

bool inq_eternal_warrant_record_kill(struct inq_eternal_state *st, uint32_t count)
{
    if (!st || st->fallen || !st->has_active_warrant || count == 0u)
        return false;
    uint32_t total = (uint32_t)st->active_warrant.kills_done + count;
    st->total_kills += count;
    if (total >= st->active_warrant.kills_required) {
        st->active_warrant.kills_done = st->active_warrant.kills_required;
        st->active_warrant.completed = true;
    } else {
        st->active_warrant.kills_done = (uint16_t)total;
    }
    return true;
}

bool inq_eternal_warrant_claim(struct inq_eternal_state *st)
{
    if (!st || st->fallen || !st->has_active_warrant ||
        !st->active_warrant.completed || st->active_warrant.claimed)
        return false;
    st->active_warrant.claimed = true;
    st->gold += st->active_warrant.reward_gold;
    inq_eternal_add_prestige_xp(st, st->active_warrant.reward_prestige_xp);
    if (st->active_warrant.uber_key_index < INQ_UBER_TRIAL_COUNT &&
        st->uber_keys[st->active_warrant.uber_key_index] < UINT8_MAX)
        ++st->uber_keys[st->active_warrant.uber_key_index];
    ++st->warrants_completed;
    st->has_active_warrant = false;
    return true;
}

bool inq_eternal_generate_catacomb_floor(uint64_t seed, uint32_t depth,
                                         enum inq_eternal_tier tier,
                                         struct inq_catacomb_floor *out)
{
    if (!out || depth == 0u || (unsigned)tier >= INQ_ETERNAL_TIER_COUNT)
        return false;
    uint64_t fseed = mix_seed(seed, UINT64_C(0x43415441434F4D42),
                              ((uint64_t)depth << 4) | (uint64_t)tier);
    struct inq_rng rng;
    inq_rng_seed_stream(&rng, fseed, INQ_RNG_SPAWN);

    uint64_t d = (uint64_t)(depth - 1u);
    uint64_t base_hp = 100u + (uint64_t)tier * 60u;
    uint64_t hp_add = d > (UINT32_MAX - base_hp) / 18u ? (UINT32_MAX - base_hp) : d * 18u;
    uint64_t base_dmg = 100u + (uint64_t)tier * 30u;
    uint64_t dmg_add = d > (UINT32_MAX - base_dmg) / 9u ? (UINT32_MAX - base_dmg) : d * 9u;

    memset(out, 0, sizeof *out);
    out->depth = depth;
    out->floor_seed = fseed;
    out->archetype = (uint8_t)inq_rng_range_u32(&rng, 4u);
    out->room_count = (uint16_t)(6u + (depth > 16u ? 16u : depth / 2u) + inq_rng_range_u32(&rng, 5u));
    out->monster_count = (uint16_t)(out->room_count * 4u + inq_rng_range_u32(&rng, 10u));
    out->hp_pct = (uint32_t)(base_hp + hp_add);
    out->dmg_pct = (uint32_t)(base_dmg + dmg_add);
    out->has_boss = (depth % 5u == 0u);
    return true;
}

bool inq_eternal_complete_catacomb_floor(struct inq_eternal_state *st, uint32_t depth)
{
    if (!st || st->fallen || depth == 0u)
        return false;
    if (depth > st->deepest_catacomb)
        st->deepest_catacomb = depth;
    uint64_t d = depth > 1000000u ? 1000000u : (uint64_t)depth;
    uint64_t bonus = 250u + d * 45u * ((uint64_t)st->tier + 1u);
    inq_eternal_add_prestige_xp(st, bonus);
    st->rotation_epoch += 1u;
    return true;
}

uint32_t inq_eternal_effective_mf(uint32_t raw_mf_pct)
{
    uint64_t mf = raw_mf_pct;
    return (uint32_t)((mf * UINT64_C(250)) / (mf + UINT64_C(250)));
}

static void init_relic_item(uint8_t relic_idx, struct inq_eternal_item *out)
{
    const struct relic_def *def = &s_relics[relic_idx];
    memset(out, 0, sizeof *out);
    copy_cstr(out->base_id, sizeof out->base_id, def->base_id);
    copy_cstr(out->display_name, sizeof out->display_name, def->name);
    out->item_slot = def->slot;
    out->tier = def->tier;
    out->rarity = INQ_RARITY_RELIC;
    out->power = def->power;
    out->req_level = def->req_level;
    out->mf_bonus = def->mf;
    out->resist_bonus[def->school] = def->resist;
    out->socket_cap = slot_max_sockets(def->slot) > 0u ? 1u : 0u;
    out->relic_id = (uint8_t)(relic_idx + 1u);
}

static void init_set_item(uint8_t set_idx, uint8_t piece_idx, struct inq_eternal_item *out)
{
    const struct set_piece_def *def = &s_set_pieces[set_idx][piece_idx];
    memset(out, 0, sizeof *out);
    copy_cstr(out->base_id, sizeof out->base_id, def->base_id);
    copy_cstr(out->display_name, sizeof out->display_name, def->name);
    out->item_slot = def->slot;
    out->tier = INQ_ITEM_TIER_SACRED;
    out->rarity = INQ_RARITY_SET;
    out->power = def->power;
    out->req_level = def->req_level;
    out->mf_bonus = def->mf;
    for (unsigned s = 0u; s < INQ_SCHOOL_COUNT; ++s)
        out->resist_bonus[s] = def->all_resist;
    out->socket_cap = 1u;
    out->set_id = (uint8_t)(set_idx + 1u);
    out->set_piece = piece_idx;
}

static void format_tiered_name(const char *prefix, const char *base, char *dst, size_t cap)
{
    char tmp[128];
    if (prefix && prefix[0])
        (void)snprintf(tmp, sizeof tmp, "%s %.48s", prefix, base);
    else
        (void)snprintf(tmp, sizeof tmp, "%.63s", base);
    copy_cstr(dst, cap, tmp);
}

bool inq_eternal_roll_loot(struct inq_eternal_state *st, int32_t mlvl, bool is_boss,
                           struct inq_eternal_item *out)
{
    if (!st || st->fallen || !out || (unsigned)st->tier >= INQ_ETERNAL_TIER_COUNT)
        return false;
    ++st->loot_seq;
    uint64_t lseed = mix_seed(st->seed, UINT64_C(0x4C4F4F54),
                              st->loot_seq ^ ((uint64_t)(uint32_t)mlvl << 24));
    struct inq_rng rng;
    inq_rng_seed_stream(&rng, lseed, INQ_RNG_LOOT);

    uint32_t eff_mf = inq_eternal_effective_mf(st->magic_find_pct);
    uint32_t roll = inq_rng_range_u32(&rng, 1000u);
    uint32_t relic_chance = (is_boss ? 110u : 25u) + eff_mf / 2u;
    uint32_t set_chance = (is_boss ? 140u : 45u) + eff_mf / 2u;
    uint32_t rare_chance = (is_boss ? 340u : 220u) + eff_mf;

    if (roll < relic_chance) {
        uint8_t ri = (uint8_t)inq_rng_range_u32(&rng, INQ_ETERNAL_RELIC_COUNT);
        init_relic_item(ri, out);
        out->affix_seed = (uint32_t)inq_rng_next_u64(&rng);
        return true;
    }
    if (roll < relic_chance + set_chance) {
        uint8_t si = (uint8_t)inq_rng_range_u32(&rng, INQ_ETERNAL_SET_COUNT);
        uint8_t pi = (uint8_t)inq_rng_range_u32(&rng, INQ_ETERNAL_SET_PIECES);
        init_set_item(si, pi, out);
        out->affix_seed = (uint32_t)inq_rng_next_u64(&rng);
        return true;
    }

    static const char *const slot_ids[4] = { "Blade", "Mail", "Helm", "Pavise" };
    static const char *const slot_names[4] = { "Longsword", "Cuirass", "Greathelm", "Pavise" };
    uint8_t slot = (uint8_t)inq_rng_range_u32(&rng, 4u);
    enum inq_item_tier itier = INQ_ITEM_TIER_NORMAL;
    uint32_t tr = inq_rng_range_u32(&rng, 100u);
    if (st->tier == INQ_ETERNAL_APOCALYPTIC || mlvl >= 55) {
        itier = tr < 45u ? INQ_ITEM_TIER_SACRED : INQ_ITEM_TIER_EXCEPTIONAL;
    } else if (st->tier == INQ_ETERNAL_HERETIC || mlvl >= 35) {
        itier = tr < 20u ? INQ_ITEM_TIER_SACRED
              : (tr < 75u ? INQ_ITEM_TIER_EXCEPTIONAL : INQ_ITEM_TIER_NORMAL);
    } else if (tr < 30u) {
        itier = INQ_ITEM_TIER_EXCEPTIONAL;
    }

    enum inq_eternal_rarity rarity = INQ_RARITY_NORMAL;
    if (roll < relic_chance + set_chance + rare_chance)
        rarity = INQ_RARITY_RARE;
    else if (inq_rng_range_u32(&rng, 100u) < 55u + eff_mf / 4u)
        rarity = INQ_RARITY_MAGIC;

    memset(out, 0, sizeof *out);
    copy_cstr(out->base_id, sizeof out->base_id, slot_ids[slot]);
    out->item_slot = slot;
    out->tier = itier;
    out->rarity = rarity;
    uint16_t base_p = (uint16_t)(60u + inq_rng_range_u32(&rng, 45u) +
                                 (mlvl > 0 ? (uint32_t)(mlvl < 80 ? mlvl : 80) : 0u));
    inq_eternal_scale_item_tier(base_p, (uint16_t)(mlvl > 5 ? mlvl : 5), itier,
                                &out->power, &out->req_level);
    out->affix_seed = (uint32_t)inq_rng_next_u64(&rng);
    if (rarity == INQ_RARITY_MAGIC) {
        out->power = add_u16_clamp(out->power, 20u);
        out->mf_bonus = (uint16_t)(10u + inq_rng_range_u32(&rng, 16u));
        format_tiered_name(itier == INQ_ITEM_TIER_SACRED ? "Sacred Blessed"
                           : (itier == INQ_ITEM_TIER_EXCEPTIONAL ? "Exceptional Blessed" : "Blessed"),
                           slot_names[slot], out->display_name, sizeof out->display_name);
    } else if (rarity == INQ_RARITY_RARE) {
        out->power = add_u16_clamp(out->power, 45u);
        out->mf_bonus = (uint16_t)(15u + inq_rng_range_u32(&rng, 26u));
        uint8_t s1 = (uint8_t)inq_rng_range_u32(&rng, INQ_SCHOOL_COUNT);
        uint8_t s2 = (uint8_t)((s1 + 1u + inq_rng_range_u32(&rng, INQ_SCHOOL_COUNT - 1u)) %
                               INQ_SCHOOL_COUNT);
        out->resist_bonus[s1] = (int16_t)(12 + inq_rng_range_u32(&rng, 18u));
        out->resist_bonus[s2] = (int16_t)(8 + inq_rng_range_u32(&rng, 14u));
        format_tiered_name(itier == INQ_ITEM_TIER_SACRED ? "Sacred Inquisitor"
                           : (itier == INQ_ITEM_TIER_EXCEPTIONAL ? "Exceptional Inquisitor" : "Inquisitor"),
                           slot_names[slot], out->display_name, sizeof out->display_name);
    } else {
        uint8_t max_sock = slot_max_sockets(slot);
        out->socket_cap = max_sock > 0u
            ? (uint8_t)(2u + inq_rng_range_u32(&rng, max_sock - 1u))
            : 0u;
        format_tiered_name(itier == INQ_ITEM_TIER_SACRED ? "Sacred"
                           : (itier == INQ_ITEM_TIER_EXCEPTIONAL ? "Exceptional" : ""),
                           slot_names[slot], out->display_name, sizeof out->display_name);
    }
    return true;
}

void inq_eternal_eval_set_bonuses(const struct inq_eternal_item *items, size_t count,
                                  struct inq_set_bonus_summary *out)
{
    if (!out)
        return;
    memset(out, 0, sizeof *out);
    if (!items || count == 0u)
        return;

    uint8_t seen_mask[INQ_ETERNAL_SET_COUNT] = { 0u };
    for (size_t i = 0u; i < count; ++i) {
        const struct inq_eternal_item *it = &items[i];
        if (it->rarity != INQ_RARITY_SET || it->set_id == 0u ||
            it->set_id > INQ_ETERNAL_SET_COUNT || it->set_piece >= INQ_ETERNAL_SET_PIECES)
            continue;
        seen_mask[it->set_id - 1u] |= (uint8_t)(1u << it->set_piece);
    }

    for (size_t s = 0u; s < INQ_ETERNAL_SET_COUNT; ++s) {
        uint8_t n = 0u;
        for (uint8_t b = 0u; b < INQ_ETERNAL_SET_PIECES; ++b)
            n += (uint8_t)((seen_mask[s] >> b) & 1u);
        out->pieces_worn[s] = n;
        if (n >= 2u) {
            out->bonus_power += 50;
            out->bonus_mf_pct += 30;
            out->bonus_all_resist += 15;
        }
        if (n >= 4u) {
            out->bonus_power += 120;
            out->bonus_mf_pct += 50;
            out->bonus_all_resist += 25;
        }
    }
}

static void apply_seal_bonus(struct inq_eternal_item *item, enum inq_seal_id seal)
{
    uint8_t school = (uint8_t)((unsigned)seal % INQ_SCHOOL_COUNT);
    item->power = add_u16_clamp(item->power, 8u + (uint32_t)seal);
    item->mf_bonus = add_u16_clamp(item->mf_bonus, 3u + (seal == INQ_SEAL_SPES ? 9u : 0u));
    item->resist_bonus[school] = add_i16_clamp(item->resist_bonus[school], 5);
}

bool inq_eternal_socket_seal(struct inq_eternal_item *item, enum inq_seal_id seal)
{
    if (!item || (unsigned)seal >= INQ_SEAL_COUNT || item->socket_cap > 4u ||
        item->socket_count >= item->socket_cap || item->runeword_id != 0u)
        return false;

    item->sockets[item->socket_count++] = (uint8_t)seal;
    apply_seal_bonus(item, seal);

    if (item->socket_count == item->socket_cap &&
        item->rarity != INQ_RARITY_SET && item->rarity != INQ_RARITY_RELIC) {
        for (size_t r = 0u; r < INQ_ETERNAL_RUNEWORD_COUNT; ++r) {
            const struct runeword_def *rw = &s_runewords[r];
            if (rw->slot != item->item_slot || rw->seal_count != item->socket_count)
                continue;
            bool match = true;
            for (uint8_t k = 0u; k < rw->seal_count; ++k) {
                if (item->sockets[k] != rw->seals[k]) {
                    match = false;
                    break;
                }
            }
            if (match) {
                item->runeword_id = rw->id;
                copy_cstr(item->display_name, sizeof item->display_name, rw->name);
                item->power = add_u16_clamp(item->power, rw->bonus_power);
                item->mf_bonus = add_u16_clamp(item->mf_bonus, rw->bonus_mf);
                for (unsigned s = 0u; s < INQ_SCHOOL_COUNT; ++s)
                    item->resist_bonus[s] = add_i16_clamp(item->resist_bonus[s], rw->all_resist);
                break;
            }
        }
    }
    return true;
}

bool inq_eternal_cube_transmute(struct inq_eternal_state *st, enum inq_cube_recipe recipe,
                                struct inq_eternal_item *io_item,
                                const uint8_t in_seals[3], uint8_t *out_seal)
{
    if (st && st->fallen)
        return false;
    switch (recipe) {
    case INQ_CUBE_UPGRADE_SEAL:
        if (!in_seals || !out_seal)
            return false;
        if (in_seals[0] != in_seals[1] || in_seals[1] != in_seals[2] ||
            in_seals[0] + 1u >= INQ_SEAL_COUNT)
            return false;
        *out_seal = (uint8_t)(in_seals[0] + 1u);
        return true;

    case INQ_CUBE_UPGRADE_EXCEPTIONAL:
        if (!io_item || io_item->tier != INQ_ITEM_TIER_NORMAL)
            return false;
        io_item->tier = INQ_ITEM_TIER_EXCEPTIONAL;
        inq_eternal_scale_item_tier(io_item->power, io_item->req_level,
                                    INQ_ITEM_TIER_EXCEPTIONAL,
                                    &io_item->power, &io_item->req_level);
        return true;

    case INQ_CUBE_UPGRADE_SACRED: {
        if (!io_item || io_item->tier != INQ_ITEM_TIER_EXCEPTIONAL)
            return false;
        io_item->tier = INQ_ITEM_TIER_SACRED;
        uint32_t scaled_p = ((uint32_t)io_item->power * 4u + 1u) / 3u;
        if (scaled_p > UINT16_MAX)
            scaled_p = UINT16_MAX;
        io_item->power = (uint16_t)scaled_p;
        io_item->req_level = add_u16_clamp(io_item->req_level, 15u);
        return true;
    }

    case INQ_CUBE_REROLL_RARE: {
        if (!st || !io_item || io_item->rarity != INQ_RARITY_RARE)
            return false;
        ++st->loot_seq;
        struct inq_rng rng;
        inq_rng_seed_stream(&rng, mix_seed(st->seed, UINT64_C(0x5245524F4C4C), st->loot_seq),
                            INQ_RNG_LOOT);
        io_item->affix_seed = (uint32_t)inq_rng_next_u64(&rng);
        uint16_t base_p = (uint16_t)(95u + inq_rng_range_u32(&rng, 55u));
        uint16_t dummy_req = 0u;
        inq_eternal_scale_item_tier(base_p, io_item->req_level, io_item->tier,
                                    &io_item->power, &dummy_req);
        io_item->mf_bonus = (uint16_t)(15u + inq_rng_range_u32(&rng, 30u));
        memset(io_item->resist_bonus, 0, sizeof io_item->resist_bonus);
        uint8_t s1 = (uint8_t)inq_rng_range_u32(&rng, INQ_SCHOOL_COUNT);
        uint8_t s2 = (uint8_t)((s1 + 2u) % INQ_SCHOOL_COUNT);
        io_item->resist_bonus[s1] = (int16_t)(14 + inq_rng_range_u32(&rng, 16u));
        io_item->resist_bonus[s2] = (int16_t)(10 + inq_rng_range_u32(&rng, 14u));
        return true;
    }

    case INQ_CUBE_ADD_SOCKET: {
        if (!io_item || io_item->runeword_id != 0u)
            return false;
        uint8_t max_sock = slot_max_sockets(io_item->item_slot);
        if (io_item->socket_cap >= max_sock)
            return false;
        ++io_item->socket_cap;
        return true;
    }

    case INQ_CUBE_OPEN_UBER_TRIAL: {
        if (!st)
            return false;
        unsigned trial = INQ_UBER_TRIAL_COUNT;
        if (in_seals && in_seals[0] < INQ_UBER_TRIAL_COUNT) {
            trial = in_seals[0];
        } else {
            for (unsigned t = 0u; t < INQ_UBER_TRIAL_COUNT; ++t) {
                if (((st->uber_trials_cleared | st->uber_trials_unlocked) & (1u << t)) == 0u) {
                    trial = t;
                    break;
                }
            }
        }
        if (trial == INQ_UBER_TRIAL_COUNT)
            return false;
        return inq_eternal_open_uber_trial(st, (enum inq_uber_trial_id)trial);
    }

    default:
        return false;
    }
}

bool inq_eternal_open_uber_trial(struct inq_eternal_state *st, enum inq_uber_trial_id trial)
{
    if (!st || st->fallen || (unsigned)trial >= INQ_UBER_TRIAL_COUNT)
        return false;
    if (((st->uber_trials_unlocked | st->uber_trials_cleared) &
         (uint8_t)(1u << (unsigned)trial)) != 0u)
        return false;
    for (unsigned k = 0u; k < INQ_UBER_TRIAL_COUNT; ++k) {
        if (st->uber_keys[k] == 0u)
            return false;
    }
    for (unsigned k = 0u; k < INQ_UBER_TRIAL_COUNT; ++k)
        --st->uber_keys[k];
    st->uber_trials_unlocked |= (uint8_t)(1u << (unsigned)trial);
    return true;
}

bool inq_eternal_complete_uber_trial(struct inq_eternal_state *st, enum inq_uber_trial_id trial,
                                     struct inq_eternal_item *out_charter)
{
    if (!st || st->fallen || (unsigned)trial >= INQ_UBER_TRIAL_COUNT)
        return false;
    uint8_t bit = (uint8_t)(1u << (unsigned)trial);
    if ((st->uber_trials_unlocked & bit) == 0u || (st->uber_trials_cleared & bit) != 0u)
        return false;
    st->uber_trials_unlocked &= (uint8_t)~bit;
    st->uber_trials_cleared |= bit;
    inq_eternal_add_prestige_xp(st, 2500u + (uint64_t)trial * 750u);

    if (out_charter) {
        memset(out_charter, 0, sizeof *out_charter);
        copy_cstr(out_charter->base_id, sizeof out_charter->base_id, "InquisitorCharter");
        copy_cstr(out_charter->display_name, sizeof out_charter->display_name,
                  "Inquisitor's Charter");
        out_charter->item_slot = INQ_ESLOT_CHARM;
        out_charter->tier = INQ_ITEM_TIER_SACRED;
        out_charter->rarity = INQ_RARITY_RELIC;
        out_charter->power = (uint16_t)(150u + (uint16_t)trial * 50u);
        out_charter->req_level = 65u;
        out_charter->mf_bonus = 25u;
        int16_t all_res = (int16_t)(12 + (int32_t)trial * 4);
        for (unsigned s = 0u; s < INQ_SCHOOL_COUNT; ++s)
            out_charter->resist_bonus[s] = all_res;
        out_charter->relic_id = (uint8_t)INQ_ETERNAL_RELIC_CHARTER;
        out_charter->affix_seed = (uint32_t)(mix_seed(st->seed, UINT64_C(0x55424552), trial) &
                                             UINT32_MAX);
    }
    return true;
}

void inq_eternal_state_init(struct inq_eternal_state *st, uint64_t seed,
                            enum inq_eternal_tier tier, uint8_t players,
                            bool iron_inquisitor, uint8_t player_class,
                            const char *char_name)
{
    if (!st)
        return;
    memset(st, 0, sizeof *st);
    st->seed = seed;
    st->tier = (unsigned)tier < INQ_ETERNAL_TIER_COUNT ? tier : INQ_ETERNAL_PENITENT;
    st->players = (players >= 1u && players <= 8u) ? players : 1u;
    st->iron_inquisitor = iron_inquisitor;
    st->player_class = player_class < 3u ? player_class : 0u;
    copy_cstr(st->char_name, sizeof st->char_name,
              (char_name && char_name[0]) ? char_name : "Inquisitor");
    st->hero_id = eternal_hero_id(seed, st->player_class, st->char_name, 0u);
    st->char_level = 1;
}

bool inq_eternal_set_players(struct inq_eternal_state *st, uint8_t players)
{
    if (!st || players < 1u || players > 8u)
        return false;
    st->players = players;
    return true;
}

static bool parse_strict_u64(const char *s, int base, uint64_t *out)
{
    if (!s || !s[0] || !out)
        return false;
    uint64_t v = 0u;
    for (size_t i = 0u; s[i] != '\0'; ++i) {
        unsigned digit;
        unsigned char c = (unsigned char)s[i];
        if (c >= '0' && c <= '9')
            digit = (unsigned)(c - '0');
        else if (base == 16 && c >= 'a' && c <= 'f')
            digit = (unsigned)(c - 'a' + 10);
        else if (base == 16 && c >= 'A' && c <= 'F')
            digit = (unsigned)(c - 'A' + 10);
        else
            return false;
        if (v > (UINT64_MAX - digit) / (uint64_t)base)
            return false;
        v = v * (uint64_t)base + digit;
    }
    *out = v;
    return true;
}

bool inq_eternal_exec_command(struct inq_eternal_state *st, const char *cmd,
                              char *reply, size_t reply_cap)
{
    if (!st || !cmd) {
        copy_cstr(reply, reply_cap, "Invalid command");
        return false;
    }
    while (*cmd == ' ' || *cmd == '\t')
        ++cmd;
    if (strcmp(cmd, "/seed") == 0) {
        char buf[32];
        (void)inq_eternal_format_seed(st->seed, buf, sizeof buf);
        copy_cstr(reply, reply_cap, buf);
        return true;
    }
    if (strncmp(cmd, "/players", 8u) == 0 && (cmd[8] == ' ' || cmd[8] == '\t')) {
        const char *arg = cmd + 9;
        while (*arg == ' ' || *arg == '\t')
            ++arg;
        size_t len = strlen(arg);
        while (len > 0u && (arg[len - 1u] == ' ' || arg[len - 1u] == '\t'))
            --len;
        if (len == 1u && arg[0] >= '1' && arg[0] <= '8') {
            uint8_t n = (uint8_t)(arg[0] - '0');
            (void)inq_eternal_set_players(st, n);
            char msg[48];
            (void)snprintf(msg, sizeof msg, "Players set to %u", (unsigned)n);
            copy_cstr(reply, reply_cap, msg);
            return true;
        }
        copy_cstr(reply, reply_cap, "Usage: /players 1..8");
        return false;
    }
    copy_cstr(reply, reply_cap, "Unknown command");
    return false;
}

void inq_eternal_add_prestige_xp(struct inq_eternal_state *st, uint64_t xp)
{
    if (!st || st->fallen || xp == 0u)
        return;
    if (xp > UINT64_MAX - st->prestige_xp)
        st->prestige_xp = UINT64_MAX;
    else
        st->prestige_xp += xp;

    while (st->prestige_rank < 10000u) {
        uint64_t threshold = UINT64_C(1000) * ((uint64_t)st->prestige_rank + 1u);
        if (st->prestige_xp < threshold)
            break;
        st->prestige_xp -= threshold;
        ++st->prestige_rank;
        ++st->prestige_points;
    }
}

bool inq_eternal_spend_prestige_point(struct inq_eternal_state *st, enum inq_prestige_stat stat)
{
    if (!st || st->fallen || (unsigned)stat >= INQ_PRESTIGE_COUNT ||
        st->prestige_points == 0u || st->prestige_alloc[stat] == UINT16_MAX)
        return false;
    --st->prestige_points;
    ++st->prestige_alloc[stat];
    if (stat == INQ_PRESTIGE_FORTUNE)
        st->magic_find_pct += 5u;
    else if (stat == INQ_PRESTIGE_WARDING) {
        for (unsigned s = 0u; s < INQ_SCHOOL_COUNT; ++s)
            st->base_resist[s] = add_i16_clamp(st->base_resist[s], 1);
    }
    return true;
}

bool inq_eternal_record_death(struct inq_eternal_state *st, struct inq_eternal_vault *vault,
                              const char *cause)
{
    if (!st || st->fallen || !st->iron_inquisitor)
        return false;
    st->fallen = true;
    (void)inq_eternal_vault_record_martyr(vault, st, cause);
    return true;
}

bool inq_eternal_vault_is_hero_fallen(const struct inq_eternal_vault *vault, uint64_t hero_id)
{
    if (!vault || hero_id == 0u)
        return false;
    for (uint32_t i = 0u; i < vault->fallen_hero_count && i < INQ_ETERNAL_FALLEN_CAP; ++i) {
        if (vault->fallen_heroes[i] == hero_id)
            return true;
    }
    for (uint32_t i = 0u; i < vault->martyr_count && i < INQ_ETERNAL_MARTYR_CAP; ++i) {
        if (vault->martyrs[i].hero_id == hero_id)
            return true;
    }
    return false;
}

uint64_t inq_eternal_vault_allocate_hero_id(struct inq_eternal_vault *vault, uint64_t seed,
                                           uint8_t player_class, const char *char_name)
{
    uint64_t serial = vault ? ++vault->hero_seq : 0u;
    for (;;) {
        uint64_t id = eternal_hero_id(seed, player_class, char_name, serial);
        bool used = inq_eternal_vault_is_hero_fallen(vault, id);
        if (vault) {
            for (uint32_t i = 0u; i < vault->watermark_count &&
                                  i < INQ_ETERNAL_WATERMARK_CAP; ++i)
                used = used || vault->watermarks[i].hero_id == id;
        }
        if (!used)
            return id;
        serial = ++vault->hero_seq;
    }
}

uint64_t inq_eternal_vault_hero_loot_seq(const struct inq_eternal_vault *vault,
                                        uint64_t hero_id)
{
    if (!vault || hero_id == 0u)
        return 0u;
    uint64_t seq = 0u;
    for (uint32_t i = 0u; i < vault->watermark_count && i < INQ_ETERNAL_WATERMARK_CAP; ++i) {
        if (vault->watermarks[i].hero_id == hero_id && vault->watermarks[i].loot_seq > seq)
            seq = vault->watermarks[i].loot_seq;
    }
    return seq;
}

void inq_eternal_vault_record_loot_seq(struct inq_eternal_vault *vault,
                                       uint64_t hero_id, uint64_t loot_seq)
{
    if (!vault || hero_id == 0u || vault->watermark_count > INQ_ETERNAL_WATERMARK_CAP)
        return;
    for (uint32_t i = 0u; i < vault->watermark_count; ++i) {
        if (vault->watermarks[i].hero_id == hero_id) {
            if (loot_seq > vault->watermarks[i].loot_seq)
                vault->watermarks[i].loot_seq = loot_seq;
            return;
        }
    }
    if (vault->watermark_count == INQ_ETERNAL_WATERMARK_CAP) {
        memmove(vault->watermarks, vault->watermarks + 1,
                (INQ_ETERNAL_WATERMARK_CAP - 1u) * sizeof vault->watermarks[0]);
        --vault->watermark_count;
    }
    struct inq_eternal_hero_watermark *wm = &vault->watermarks[vault->watermark_count++];
    wm->hero_id = hero_id;
    wm->loot_seq = loot_seq;
}

bool inq_eternal_vault_record_martyr(struct inq_eternal_vault *vault,
                                     const struct inq_eternal_state *st, const char *cause)
{
    if (!vault || !st || !st->iron_inquisitor || st->hero_id == 0u ||
        vault->martyr_count > INQ_ETERNAL_MARTYR_CAP ||
        vault->fallen_hero_count > INQ_ETERNAL_FALLEN_CAP)
        return false;
    bool recorded = false;
    for (uint32_t i = 0u; i < vault->martyr_count; ++i)
        recorded = recorded || vault->martyrs[i].hero_id == st->hero_id;
    if (!recorded) {
        if (vault->martyr_count == INQ_ETERNAL_MARTYR_CAP) {
            memmove(vault->martyrs, vault->martyrs + 1,
                    (INQ_ETERNAL_MARTYR_CAP - 1u) * sizeof vault->martyrs[0]);
            vault->martyr_count = INQ_ETERNAL_MARTYR_CAP - 1u;
        }
        struct inq_martyr_entry *m = &vault->martyrs[vault->martyr_count++];
        memset(m, 0, sizeof *m);
        m->hero_id = st->hero_id;
        copy_cstr(m->char_name, sizeof m->char_name, st->char_name);
        m->player_class = st->player_class;
        m->tier = st->tier;
        m->char_level = st->char_level;
        m->prestige_rank = st->prestige_rank;
        m->deepest_catacomb = st->deepest_catacomb;
        m->seed = st->seed;
        copy_cstr(m->cause, sizeof m->cause, (cause && cause[0]) ? cause : "Slain in combat");
    }
    for (uint32_t i = 0u; i < vault->fallen_hero_count; ++i) {
        if (vault->fallen_heroes[i] == st->hero_id)
            return true;
    }
    if (vault->fallen_hero_count == INQ_ETERNAL_FALLEN_CAP) {
        memmove(vault->fallen_heroes, vault->fallen_heroes + 1,
                (INQ_ETERNAL_FALLEN_CAP - 1u) * sizeof vault->fallen_heroes[0]);
        --vault->fallen_hero_count;
    }
    vault->fallen_heroes[vault->fallen_hero_count++] = st->hero_id;
    return true;
}

void inq_eternal_vault_init(struct inq_eternal_vault *vault)
{
    if (vault)
        memset(vault, 0, sizeof *vault);
}

static size_t stash_flat_index(uint8_t page, size_t slot)
{
    if (page >= INQ_ETERNAL_STASH_PAGES || slot >= INQ_ETERNAL_STASH_PAGE_SLOTS)
        return SIZE_MAX;
    return (size_t)page * INQ_ETERNAL_STASH_PAGE_SLOTS + slot;
}

bool inq_eternal_stash_deposit(struct inq_eternal_vault *vault, uint8_t page, size_t slot,
                               const struct inq_eternal_item *item)
{
    size_t idx = stash_flat_index(page, slot);
    if (!vault || !item || idx == SIZE_MAX || vault->stash_occupied[idx])
        return false;
    vault->stash[idx] = *item;
    vault->stash_occupied[idx] = true;
    return true;
}

bool inq_eternal_stash_withdraw(struct inq_eternal_vault *vault, uint8_t page, size_t slot,
                                struct inq_eternal_item *out_item)
{
    size_t idx = stash_flat_index(page, slot);
    if (!vault || !out_item || idx == SIZE_MAX || !vault->stash_occupied[idx])
        return false;
    *out_item = vault->stash[idx];
    memset(&vault->stash[idx], 0, sizeof vault->stash[idx]);
    vault->stash_occupied[idx] = false;
    return true;
}

bool inq_eternal_grail_record(struct inq_eternal_vault *vault,
                              const struct inq_eternal_item *item)
{
    if (!vault || !item)
        return false;
    uint32_t bit = UINT32_MAX;
    if (item->relic_id == INQ_ETERNAL_RELIC_CHARTER) {
        bit = 30u;
    } else if (item->relic_id >= 1u && item->relic_id <= INQ_ETERNAL_RELIC_COUNT) {
        bit = (uint32_t)(item->relic_id - 1u);
    } else if (item->set_id >= 1u && item->set_id <= INQ_ETERNAL_SET_COUNT &&
               item->set_piece < INQ_ETERNAL_SET_PIECES) {
        bit = INQ_ETERNAL_RELIC_COUNT + (uint32_t)(item->set_id - 1u) * INQ_ETERNAL_SET_PIECES +
              item->set_piece;
    } else if (item->runeword_id >= 1u && item->runeword_id <= INQ_ETERNAL_RUNEWORD_COUNT) {
        bit = INQ_ETERNAL_RELIC_COUNT + INQ_ETERNAL_SET_COUNT * INQ_ETERNAL_SET_PIECES +
              (uint32_t)(item->runeword_id - 1u);
    }
    if (bit >= INQ_ETERNAL_GRAIL_TOTAL)
        return false;
    vault->grail_mask |= (UINT64_C(1) << bit);
    return true;
}

uint32_t inq_eternal_grail_count(const struct inq_eternal_vault *vault)
{
    if (!vault)
        return 0u;
    uint32_t n = 0u;
    for (uint32_t i = 0u; i < INQ_ETERNAL_GRAIL_TOTAL; ++i)
        n += (uint32_t)((vault->grail_mask >> i) & 1u);
    return n;
}

bool inq_eternal_format_seed(uint64_t seed, char *out, size_t cap)
{
    if (!out || cap < 24u)
        return false;
    int n = snprintf(out, cap, "seed=0x%016" PRIx64, seed);
    return n >= 0 && (size_t)n < cap;
}

bool inq_eternal_parse_seed(const char *s, uint64_t *out_seed)
{
    if (!s || !out_seed)
        return false;
    if (strncmp(s, "seed=", 5u) == 0)
        s += 5;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
        return parse_strict_u64(s + 2, 16, out_seed);
    return parse_strict_u64(s, 10, out_seed);
}

static void hash_item(struct inq_hash64 *h, const struct inq_eternal_item *it)
{
    inq_hash64_bytes(h, it->base_id, sizeof it->base_id);
    inq_hash64_bytes(h, it->display_name, sizeof it->display_name);
    inq_hash64_u32_le(h, it->item_slot);
    inq_hash64_u32_le(h, (uint32_t)it->tier);
    inq_hash64_u32_le(h, (uint32_t)it->rarity);
    inq_hash64_u32_le(h, it->power);
    inq_hash64_u32_le(h, it->req_level);
    inq_hash64_u32_le(h, it->mf_bonus);
    for (unsigned s = 0u; s < INQ_SCHOOL_COUNT; ++s)
        inq_hash64_u32_le(h, (uint32_t)(int32_t)it->resist_bonus[s]);
    inq_hash64_u32_le(h, it->socket_cap);
    inq_hash64_u32_le(h, it->socket_count);
    for (unsigned k = 0u; k < 4u; ++k)
        inq_hash64_u32_le(h, it->sockets[k]);
    inq_hash64_u32_le(h, it->runeword_id);
    inq_hash64_u32_le(h, it->relic_id);
    inq_hash64_u32_le(h, it->set_id);
    inq_hash64_u32_le(h, it->set_piece);
    inq_hash64_u32_le(h, it->affix_seed);
}

uint64_t inq_eternal_digest(const struct inq_eternal_state *st)
{
    struct inq_hash64 h;
    inq_hash64_init(&h);
    if (!st)
        return inq_hash64_finish(&h);
    inq_hash64_u64_le(&h, st->seed);
    inq_hash64_u64_le(&h, st->hero_id);
    inq_hash64_u32_le(&h, (uint32_t)st->tier);
    inq_hash64_u32_le(&h, st->players);
    inq_hash64_u32_le(&h, st->iron_inquisitor ? 1u : 0u);
    inq_hash64_u32_le(&h, st->fallen ? 1u : 0u);
    inq_hash64_u32_le(&h, st->player_class);
    inq_hash64_bytes(&h, st->char_name, sizeof st->char_name);
    inq_hash64_u32_le(&h, (uint32_t)st->char_level);
    inq_hash64_u32_le(&h, st->prestige_rank);
    inq_hash64_u64_le(&h, st->prestige_xp);
    inq_hash64_u32_le(&h, st->prestige_points);
    for (unsigned i = 0u; i < INQ_PRESTIGE_COUNT; ++i)
        inq_hash64_u32_le(&h, st->prestige_alloc[i]);
    inq_hash64_u64_le(&h, st->rotation_epoch);
    inq_hash64_u32_le(&h, st->deepest_catacomb);
    inq_hash64_u32_le(&h, st->warrants_completed);
    for (unsigned i = 0u; i < INQ_UBER_TRIAL_COUNT; ++i)
        inq_hash64_u32_le(&h, st->uber_keys[i]);
    inq_hash64_u32_le(&h, st->uber_trials_unlocked);
    inq_hash64_u32_le(&h, st->uber_trials_cleared);
    inq_hash64_u64_le(&h, st->total_kills);
    inq_hash64_u64_le(&h, st->loot_seq);
    inq_hash64_u64_le(&h, st->gold);
    inq_hash64_u32_le(&h, st->magic_find_pct);
    for (unsigned s = 0u; s < INQ_SCHOOL_COUNT; ++s)
        inq_hash64_u32_le(&h, (uint32_t)(int32_t)st->base_resist[s]);
    inq_hash64_u32_le(&h, st->has_active_warrant ? 1u : 0u);
    if (st->has_active_warrant) {
        const struct inq_warrant *w = &st->active_warrant;
        inq_hash64_u32_le(&h, w->serial);
        inq_hash64_u32_le(&h, (uint32_t)w->tier);
        inq_hash64_bytes(&h, w->zone, sizeof w->zone);
        inq_hash64_bytes(&h, w->boss_name, sizeof w->boss_name);
        inq_hash64_u32_le(&h, w->affix_mask);
        inq_hash64_u32_le(&h, w->kills_required);
        inq_hash64_u32_le(&h, w->kills_done);
        inq_hash64_u32_le(&h, w->completed ? 1u : 0u);
        inq_hash64_u32_le(&h, w->claimed ? 1u : 0u);
        inq_hash64_u32_le(&h, w->reward_gold);
        inq_hash64_u32_le(&h, w->reward_prestige_xp);
        inq_hash64_u32_le(&h, w->uber_key_index);
    }
    return inq_hash64_finish(&h);
}

uint64_t inq_eternal_vault_digest(const struct inq_eternal_vault *vault)
{
    struct inq_hash64 h;
    inq_hash64_init(&h);
    if (!vault)
        return inq_hash64_finish(&h);
    inq_hash64_u64_le(&h, vault->shared_gold);
    inq_hash64_u64_le(&h, vault->grail_mask);
    for (size_t i = 0u; i < INQ_ETERNAL_STASH_CAP; ++i) {
        inq_hash64_u32_le(&h, vault->stash_occupied[i] ? 1u : 0u);
        if (vault->stash_occupied[i])
            hash_item(&h, &vault->stash[i]);
    }
    inq_hash64_u32_le(&h, vault->martyr_count);
    for (uint32_t i = 0u; i < vault->martyr_count && i < INQ_ETERNAL_MARTYR_CAP; ++i) {
        const struct inq_martyr_entry *m = &vault->martyrs[i];
        inq_hash64_u64_le(&h, m->hero_id);
        inq_hash64_bytes(&h, m->char_name, sizeof m->char_name);
        inq_hash64_u32_le(&h, m->player_class);
        inq_hash64_u32_le(&h, (uint32_t)m->tier);
        inq_hash64_u32_le(&h, (uint32_t)m->char_level);
        inq_hash64_u32_le(&h, m->prestige_rank);
        inq_hash64_u32_le(&h, m->deepest_catacomb);
        inq_hash64_u64_le(&h, m->seed);
        inq_hash64_bytes(&h, m->cause, sizeof m->cause);
    }
    inq_hash64_u64_le(&h, vault->hero_seq);
    inq_hash64_u32_le(&h, vault->fallen_hero_count);
    for (uint32_t i = 0u; i < vault->fallen_hero_count && i < INQ_ETERNAL_FALLEN_CAP; ++i)
        inq_hash64_u64_le(&h, vault->fallen_heroes[i]);
    inq_hash64_u32_le(&h, vault->watermark_count);
    for (uint32_t i = 0u; i < vault->watermark_count && i < INQ_ETERNAL_WATERMARK_CAP; ++i) {
        inq_hash64_u64_le(&h, vault->watermarks[i].hero_id);
        inq_hash64_u64_le(&h, vault->watermarks[i].loot_seq);
    }
    return inq_hash64_finish(&h);
}

struct bin_writer {
    uint8_t *data;
    size_t len;
    size_t cap;
    bool err;
};

static void bw_reserve(struct bin_writer *bw, size_t add)
{
    if (bw->err || add <= bw->cap - bw->len)
        return;
    size_t need = bw->len + add;
    size_t ncap = bw->cap ? bw->cap * 2u : 512u;
    while (ncap < need)
        ncap *= 2u;
    uint8_t *p = realloc(bw->data, ncap);
    if (!p) {
        bw->err = true;
        return;
    }
    bw->data = p;
    bw->cap = ncap;
}

static void bw_u8(struct bin_writer *bw, uint8_t v)
{
    bw_reserve(bw, 1u);
    if (!bw->err)
        bw->data[bw->len++] = v;
}

static void bw_u16(struct bin_writer *bw, uint16_t v)
{
    bw_u8(bw, (uint8_t)v);
    bw_u8(bw, (uint8_t)(v >> 8));
}

static void bw_u32(struct bin_writer *bw, uint32_t v)
{
    bw_u16(bw, (uint16_t)v);
    bw_u16(bw, (uint16_t)(v >> 16));
}

static void bw_u64(struct bin_writer *bw, uint64_t v)
{
    bw_u32(bw, (uint32_t)v);
    bw_u32(bw, (uint32_t)(v >> 32));
}

static void bw_cstr(struct bin_writer *bw, const char *s, size_t cap)
{
    bw_reserve(bw, cap);
    if (bw->err)
        return;
    memset(bw->data + bw->len, 0, cap);
    const char *nul = memchr(s, '\0', cap);
    size_t n = nul ? (size_t)(nul - s) : (cap - 1u);
    if (n >= cap)
        n = cap - 1u;
    if (n > 0u)
        memcpy(bw->data + bw->len, s, n);
    bw->len += cap;
}

static void bw_item(struct bin_writer *bw, const struct inq_eternal_item *it)
{
    bw_cstr(bw, it->base_id, sizeof it->base_id);
    bw_cstr(bw, it->display_name, sizeof it->display_name);
    bw_u8(bw, it->item_slot);
    bw_u8(bw, (uint8_t)it->tier);
    bw_u8(bw, (uint8_t)it->rarity);
    bw_u16(bw, it->power);
    bw_u16(bw, it->req_level);
    bw_u16(bw, it->mf_bonus);
    for (unsigned s = 0u; s < INQ_SCHOOL_COUNT; ++s)
        bw_u16(bw, (uint16_t)it->resist_bonus[s]);
    bw_u8(bw, it->socket_cap);
    bw_u8(bw, it->socket_count);
    for (unsigned k = 0u; k < 4u; ++k)
        bw_u8(bw, it->sockets[k]);
    bw_u8(bw, it->runeword_id);
    bw_u8(bw, it->relic_id);
    bw_u8(bw, it->set_id);
    bw_u8(bw, it->set_piece);
    bw_u32(bw, it->affix_seed);
}

static bool bw_finish_checksum(struct bin_writer *bw, uint8_t **out_buf, size_t *out_len)
{
    if (bw->err) {
        free(bw->data);
        return false;
    }
    struct inq_hash64 h;
    inq_hash64_init(&h);
    inq_hash64_bytes(&h, bw->data, bw->len);
    bw_u64(bw, inq_hash64_finish(&h));
    if (bw->err) {
        free(bw->data);
        return false;
    }
    *out_buf = bw->data;
    *out_len = bw->len;
    return true;
}

struct bin_reader {
    const uint8_t *data;
    size_t len;
    size_t pos;
    bool err;
};

static uint8_t br_u8(struct bin_reader *br)
{
    if (br->err || br->pos >= br->len) {
        br->err = true;
        return 0u;
    }
    return br->data[br->pos++];
}

static uint16_t br_u16(struct bin_reader *br)
{
    uint16_t lo = br_u8(br);
    uint16_t hi = br_u8(br);
    return (uint16_t)(lo | (hi << 8));
}

static uint32_t br_u32(struct bin_reader *br)
{
    uint32_t lo = br_u16(br);
    uint32_t hi = br_u16(br);
    return lo | (hi << 16);
}

static uint64_t br_u64(struct bin_reader *br)
{
    uint64_t lo = br_u32(br);
    uint64_t hi = br_u32(br);
    return lo | (hi << 32);
}

static void br_cstr(struct bin_reader *br, char *dst, size_t cap)
{
    if (br->err || cap > br->len - br->pos) {
        br->err = true;
        return;
    }
    const uint8_t *src = br->data + br->pos;
    if (memchr(src, '\0', cap) == NULL) {
        br->err = true;
        return;
    }
    memcpy(dst, src, cap);
    br->pos += cap;
}

static bool br_item(struct bin_reader *br, struct inq_eternal_item *it)
{
    memset(it, 0, sizeof *it);
    br_cstr(br, it->base_id, sizeof it->base_id);
    br_cstr(br, it->display_name, sizeof it->display_name);
    it->item_slot = br_u8(br);
    it->tier = (enum inq_item_tier)br_u8(br);
    it->rarity = (enum inq_eternal_rarity)br_u8(br);
    it->power = br_u16(br);
    it->req_level = br_u16(br);
    it->mf_bonus = br_u16(br);
    for (unsigned s = 0u; s < INQ_SCHOOL_COUNT; ++s)
        it->resist_bonus[s] = (int16_t)br_u16(br);
    it->socket_cap = br_u8(br);
    it->socket_count = br_u8(br);
    for (unsigned k = 0u; k < 4u; ++k)
        it->sockets[k] = br_u8(br);
    it->runeword_id = br_u8(br);
    it->relic_id = br_u8(br);
    it->set_id = br_u8(br);
    it->set_piece = br_u8(br);
    it->affix_seed = br_u32(br);

    if (br->err || it->item_slot >= INQ_ESLOT_COUNT ||
        (unsigned)it->tier >= INQ_ITEM_TIER_COUNT ||
        (unsigned)it->rarity >= INQ_RARITY_COUNT ||
        it->socket_cap > 4u || it->socket_count > it->socket_cap ||
        it->runeword_id > INQ_ETERNAL_RUNEWORD_COUNT ||
        it->relic_id > INQ_ETERNAL_RELIC_CHARTER ||
        it->set_id > INQ_ETERNAL_SET_COUNT ||
        it->set_piece >= INQ_ETERNAL_SET_PIECES)
        return false;
    return true;
}

static bool verify_trailing_checksum(struct bin_reader *br)
{
    if (br->err || br->len - br->pos != 8u)
        return false;
    struct inq_hash64 h;
    inq_hash64_init(&h);
    inq_hash64_bytes(&h, br->data, br->pos);
    uint64_t expected = inq_hash64_finish(&h);
    uint64_t stored = br_u64(br);
    return !br->err && stored == expected;
}

bool inq_eternal_state_encode(const struct inq_eternal_state *st,
                              uint8_t **out_buf, size_t *out_len)
{
    if (!st || !out_buf || !out_len || (unsigned)st->tier >= INQ_ETERNAL_TIER_COUNT ||
        st->players < 1u || st->players > 8u || st->hero_id == 0u)
        return false;

    struct bin_writer bw = { 0 };
    bw_u32(&bw, INQ_ENDGAME_STATE_MAGIC);
    bw_u16(&bw, INQ_ENDGAME_CODEC_VER);
    bw_u64(&bw, st->seed);
    bw_u64(&bw, st->hero_id);
    bw_u8(&bw, (uint8_t)st->tier);
    bw_u8(&bw, st->players);
    bw_u8(&bw, st->iron_inquisitor ? 1u : 0u);
    bw_u8(&bw, st->fallen ? 1u : 0u);
    bw_u8(&bw, st->player_class);
    bw_cstr(&bw, st->char_name, sizeof st->char_name);
    bw_u32(&bw, (uint32_t)st->char_level);
    bw_u32(&bw, st->prestige_rank);
    bw_u64(&bw, st->prestige_xp);
    bw_u32(&bw, st->prestige_points);
    for (unsigned i = 0u; i < INQ_PRESTIGE_COUNT; ++i)
        bw_u16(&bw, st->prestige_alloc[i]);
    bw_u64(&bw, st->rotation_epoch);
    bw_u32(&bw, st->deepest_catacomb);
    bw_u32(&bw, st->warrants_completed);
    for (unsigned i = 0u; i < INQ_UBER_TRIAL_COUNT; ++i)
        bw_u8(&bw, st->uber_keys[i]);
    bw_u8(&bw, st->uber_trials_unlocked);
    bw_u8(&bw, st->uber_trials_cleared);
    bw_u64(&bw, st->total_kills);
    bw_u64(&bw, st->loot_seq);
    bw_u64(&bw, st->gold);
    bw_u32(&bw, st->magic_find_pct);
    for (unsigned s = 0u; s < INQ_SCHOOL_COUNT; ++s)
        bw_u16(&bw, (uint16_t)st->base_resist[s]);

    bw_u8(&bw, st->has_active_warrant ? 1u : 0u);
    bw_u32(&bw, st->active_warrant.serial);
    bw_u8(&bw, (uint8_t)st->active_warrant.tier);
    bw_cstr(&bw, st->active_warrant.zone, sizeof st->active_warrant.zone);
    bw_cstr(&bw, st->active_warrant.boss_name, sizeof st->active_warrant.boss_name);
    bw_u32(&bw, st->active_warrant.affix_mask);
    bw_u16(&bw, st->active_warrant.kills_required);
    bw_u16(&bw, st->active_warrant.kills_done);
    bw_u8(&bw, st->active_warrant.completed ? 1u : 0u);
    bw_u8(&bw, st->active_warrant.claimed ? 1u : 0u);
    bw_u32(&bw, st->active_warrant.reward_gold);
    bw_u32(&bw, st->active_warrant.reward_prestige_xp);
    bw_u8(&bw, st->active_warrant.uber_key_index);

    return bw_finish_checksum(&bw, out_buf, out_len);
}

bool inq_eternal_state_decode(const uint8_t *buf, size_t len,
                              struct inq_eternal_state *out_st)
{
    if (!buf || !out_st || len < 16u)
        return false;
    struct bin_reader br = { buf, len, 0u, false };
    if (br_u32(&br) != INQ_ENDGAME_STATE_MAGIC || br_u16(&br) != INQ_ENDGAME_CODEC_VER)
        return false;

    struct inq_eternal_state tmp;
    memset(&tmp, 0, sizeof tmp);
    tmp.seed = br_u64(&br);
    tmp.hero_id = br_u64(&br);
    tmp.tier = (enum inq_eternal_tier)br_u8(&br);
    tmp.players = br_u8(&br);
    tmp.iron_inquisitor = br_u8(&br) != 0u;
    tmp.fallen = br_u8(&br) != 0u;
    tmp.player_class = br_u8(&br);
    br_cstr(&br, tmp.char_name, sizeof tmp.char_name);
    tmp.char_level = (int32_t)br_u32(&br);
    tmp.prestige_rank = br_u32(&br);
    tmp.prestige_xp = br_u64(&br);
    tmp.prestige_points = br_u32(&br);
    for (unsigned i = 0u; i < INQ_PRESTIGE_COUNT; ++i)
        tmp.prestige_alloc[i] = br_u16(&br);
    tmp.rotation_epoch = br_u64(&br);
    tmp.deepest_catacomb = br_u32(&br);
    tmp.warrants_completed = br_u32(&br);
    for (unsigned i = 0u; i < INQ_UBER_TRIAL_COUNT; ++i)
        tmp.uber_keys[i] = br_u8(&br);
    tmp.uber_trials_unlocked = br_u8(&br);
    tmp.uber_trials_cleared = br_u8(&br);
    tmp.total_kills = br_u64(&br);
    tmp.loot_seq = br_u64(&br);
    tmp.gold = br_u64(&br);
    tmp.magic_find_pct = br_u32(&br);
    for (unsigned s = 0u; s < INQ_SCHOOL_COUNT; ++s)
        tmp.base_resist[s] = (int16_t)br_u16(&br);

    tmp.has_active_warrant = br_u8(&br) != 0u;
    tmp.active_warrant.serial = br_u32(&br);
    tmp.active_warrant.tier = (enum inq_eternal_tier)br_u8(&br);
    br_cstr(&br, tmp.active_warrant.zone, sizeof tmp.active_warrant.zone);
    br_cstr(&br, tmp.active_warrant.boss_name, sizeof tmp.active_warrant.boss_name);
    tmp.active_warrant.affix_mask = br_u32(&br);
    tmp.active_warrant.kills_required = br_u16(&br);
    tmp.active_warrant.kills_done = br_u16(&br);
    tmp.active_warrant.completed = br_u8(&br) != 0u;
    tmp.active_warrant.claimed = br_u8(&br) != 0u;
    tmp.active_warrant.reward_gold = br_u32(&br);
    tmp.active_warrant.reward_prestige_xp = br_u32(&br);
    tmp.active_warrant.uber_key_index = br_u8(&br);

    if (!verify_trailing_checksum(&br))
        return false;
    if ((unsigned)tmp.tier >= INQ_ETERNAL_TIER_COUNT ||
        tmp.players < 1u || tmp.players > 8u || tmp.player_class >= 3u ||
        tmp.char_level <= 0 || tmp.hero_id == 0u ||
        (tmp.has_active_warrant && (unsigned)tmp.active_warrant.tier >= INQ_ETERNAL_TIER_COUNT))
        return false;
    *out_st = tmp;
    return true;
}

/* Three decimal digits bound the bridge to 1000 little-endian words. */
enum { INQ_ETERNAL_WORLD_BYTES = 4000u, INQ_ETERNAL_WORLD_WORDS = 1000u };

_Static_assert(INQ_WORLD_MAX_NPCS == 256u, "Eternal runtime must cover every world NPC");

static bool eternal_world_flags_valid(const struct inq_world *w)
{
    if (!w || w->script_flag_count > INQ_WORLD_SAVE_MAX_RECORDS ||
        (w->script_flag_count != 0u && !w->script_flags))
        return false;
    for (size_t i = 0u; i < w->script_flag_count; ++i) {
        if (!memchr(w->script_flags[i].scope, '\0', sizeof w->script_flags[i].scope) ||
            !memchr(w->script_flags[i].name, '\0', sizeof w->script_flags[i].name))
            return false;
    }
    return true;
}

bool inq_eternal_world_store(struct inq_world *w, const struct inq_eternal_state *st)
{
    if (!eternal_world_flags_valid(w) || !st)
        return false;
    uint8_t *buf = NULL;
    size_t len = 0u;
    if (!inq_eternal_state_encode(st, &buf, &len))
        return false;
    if (len == 0u || len > INQ_ETERNAL_WORLD_BYTES) {
        free(buf);
        return false;
    }
    size_t kept = 0u;
    for (size_t i = 0u; i < w->script_flag_count; ++i)
        kept += !ascii_ci_eq(w->script_flags[i].scope, "$eternal");
    size_t words = (len + 3u) / 4u;
    size_t needed = words + 1u;
    if (kept > INQ_WORLD_SAVE_MAX_RECORDS - needed) {
        free(buf);
        return false;
    }
    size_t count = kept + needed;
    struct inq_world_script_var *flags = calloc(count, sizeof *flags);
    if (!flags) {
        free(buf);
        return false;
    }
    size_t dst = 0u;
    for (size_t i = 0u; i < w->script_flag_count; ++i) {
        if (!ascii_ci_eq(w->script_flags[i].scope, "$eternal"))
            flags[dst++] = w->script_flags[i];
    }
    copy_cstr(flags[dst].scope, sizeof flags[dst].scope, "$eternal");
    copy_cstr(flags[dst].name, sizeof flags[dst].name, "len");
    flags[dst++].value = (int32_t)len;
    for (size_t i = 0u; i < words; ++i) {
        struct inq_world_script_var *flag = &flags[dst++];
        copy_cstr(flag->scope, sizeof flag->scope, "$eternal");
        (void)snprintf(flag->name, sizeof flag->name, "w%03u", (unsigned)i);
        uint32_t word = 0u;
        for (unsigned b = 0u; b < 4u && i * 4u + b < len; ++b)
            word |= (uint32_t)buf[i * 4u + b] << (b * 8u);
        /* Preserve all 32 bits without an out-of-range signed conversion. */
        memcpy(&flag->value, &word, sizeof word);
    }
    free(buf);
    free(w->script_flags);
    w->script_flags = flags;
    w->script_flag_count = count;
    w->script_flag_cap = count;
    return true;
}

bool inq_eternal_world_begin_save(struct inq_world *w, const struct inq_eternal_state *st,
                                   const struct inq_eternal_runtime *rt,
                                   struct inq_eternal_save_guard *out_guard)
{
    if (out_guard)
        memset(out_guard, 0, sizeof *out_guard);
    if (!w || !st || !out_guard || !inq_eternal_world_store(w, st))
        return false;
    if (rt && rt->active && rt->scaled_level_gen == w->level_gen) {
        for (size_t i = 0u; i < w->npc_count && i < INQ_WORLD_MAX_NPCS; ++i) {
            struct inq_world_npc *npc = &w->npcs[i];
            if (!rt->base_valid[i] || npc->dead)
                continue;
            out_guard->hp[i] = npc->hp;
            out_guard->max_hp[i] = npc->max_hp;
            out_guard->attack_min[i] = npc->attack_min;
            out_guard->attack_max[i] = npc->attack_max;
            out_guard->exp_gain[i] = npc->exp_gain;
            out_guard->saved[i] = true;
            int64_t hp = npc->max_hp > 0
                ? (int64_t)npc->hp * rt->base_max_hp[i] / npc->max_hp
                : rt->base_max_hp[i];
            npc->max_hp = rt->base_max_hp[i];
            npc->hp = out_guard->max_hp[i] > 0
                ? (hp < 1 ? 1 : (hp > npc->max_hp ? npc->max_hp : (int32_t)hp))
                : npc->max_hp;
            npc->attack_min = rt->base_attack_min[i];
            npc->attack_max = rt->base_attack_max[i];
            npc->exp_gain = rt->base_exp_gain[i];
            out_guard->active = true;
        }
    }
    return true;
}

void inq_eternal_world_end_save(struct inq_world *w,
                                const struct inq_eternal_save_guard *guard)
{
    if (!w || !guard || !guard->active)
        return;
    for (size_t i = 0u; i < w->npc_count && i < INQ_WORLD_MAX_NPCS; ++i) {
        if (!guard->saved[i])
            continue;
        struct inq_world_npc *npc = &w->npcs[i];
        npc->hp = guard->hp[i];
        npc->max_hp = guard->max_hp[i];
        npc->attack_min = guard->attack_min[i];
        npc->attack_max = guard->attack_max[i];
        npc->exp_gain = guard->exp_gain[i];
    }
}

bool inq_eternal_world_load(const struct inq_world *w, struct inq_eternal_state *out_st,
                            bool *out_found)
{
    if (out_found)
        *out_found = false;
    if (!w || w->script_flag_count > INQ_WORLD_SAVE_MAX_RECORDS ||
        (w->script_flag_count != 0u && !w->script_flags))
        return false;
    bool found = false;
    for (size_t i = 0u; i < w->script_flag_count; ++i) {
        const struct inq_world_script_var *flag = &w->script_flags[i];
        if (!memchr(flag->scope, '\0', sizeof flag->scope))
            return false;
        if (ascii_ci_eq(flag->scope, "$eternal"))
            found = true;
    }
    if (out_found)
        *out_found = found;
    if (!found)
        return out_found != NULL;
    if (!out_st || !eternal_world_flags_valid(w))
        return false;
    uint8_t buf[INQ_ETERNAL_WORLD_BYTES] = { 0 };
    bool seen[INQ_ETERNAL_WORLD_WORDS] = { false };
    size_t len = 0u, words = 0u;
    for (size_t i = 0u; i < w->script_flag_count; ++i) {
        const struct inq_world_script_var *flag = &w->script_flags[i];
        if (!ascii_ci_eq(flag->scope, "$eternal"))
            continue;
        if (ascii_ci_eq(flag->name, "len")) {
            if (len != 0u || flag->value <= 0 || flag->value > INQ_ETERNAL_WORLD_BYTES)
                return false;
            len = (size_t)flag->value;
            continue;
        }
        const char *name = flag->name;
        if (strlen(name) != 4u || (name[0] != 'w' && name[0] != 'W') ||
            name[1] < '0' || name[1] > '9' || name[2] < '0' || name[2] > '9' ||
            name[3] < '0' || name[3] > '9')
            return false;
        unsigned idx = (unsigned)(name[1] - '0') * 100u +
                       (unsigned)(name[2] - '0') * 10u + (unsigned)(name[3] - '0');
        if (seen[idx])
            return false;
        seen[idx] = true;
        ++words;
        uint32_t word;
        memcpy(&word, &flag->value, sizeof word);
        for (unsigned b = 0u; b < 4u; ++b)
            buf[idx * 4u + b] = (uint8_t)(word >> (b * 8u));
    }
    if (len == 0u || words != (len + 3u) / 4u)
        return false;
    for (size_t i = 0u; i < words; ++i) {
        if (!seen[i])
            return false;
    }
    /* Store always zero-pads the last word; reject hidden trailing data. */
    for (size_t i = len; i < words * 4u; ++i) {
        if (buf[i] != 0u)
            return false;
    }
    return inq_eternal_state_decode(buf, len, out_st);
}

static bool eternal_world_params_valid(const struct inq_world *w,
                                       const struct inq_eternal_state *st,
                                       const struct inq_eternal_runtime *rt)
{
    return w && st && rt && (unsigned)st->tier < INQ_ETERNAL_TIER_COUNT &&
           st->players >= 1u && st->players <= 8u &&
           memchr(w->level_name, '\0', sizeof w->level_name) != NULL;
}

static bool eternal_world_is_heresy(const struct inq_world *w,
                                    const struct inq_eternal_state *st)
{
    struct inq_heresy_zone zone;
    return inq_eternal_active_heresy_zone(st->seed, st->rotation_epoch, st->tier, &zone) &&
           ascii_ci_eq(zone.level_name, w->level_name);
}

bool inq_eternal_world_apply_scaling(struct inq_world *w, const struct inq_eternal_state *st,
                                     struct inq_eternal_runtime *rt)
{
    if (!eternal_world_params_valid(w, st, rt))
        return false;
    if (!rt->active || rt->scaled_level_gen != w->level_gen) {
        memset(rt->base_valid, 0, sizeof rt->base_valid);
        memset(rt->was_dead, 0, sizeof rt->was_dead);
    }
    bool heresy = eternal_world_is_heresy(w, st);
    for (size_t i = 0u; i < w->npc_count && i < INQ_WORLD_MAX_NPCS; ++i) {
        struct inq_world_npc *npc = &w->npcs[i];
        if (!npc->hostile || inq_world_is_party_member(w, i))
            continue;
        if (!rt->base_valid[i]) {
            rt->base_valid[i] = true;
            rt->base_hp[i] = npc->hp;
            rt->base_max_hp[i] = npc->max_hp;
            rt->base_attack_min[i] = npc->attack_min;
            rt->base_attack_max[i] = npc->attack_max;
            rt->base_exp_gain[i] = npc->exp_gain;
            rt->was_dead[i] = npc->dead;
        }
        if (npc->dead)
            continue;
        int32_t max_hp, attack_min, attack_max, xp;
        inq_eternal_scale_monster(rt->base_max_hp[i], rt->base_attack_min[i],
                                  rt->base_exp_gain[i], st->tier, st->players, 0u, heresy,
                                  &max_hp, &attack_min, &xp);
        inq_eternal_scale_monster(0, rt->base_attack_max[i], 0, st->tier, st->players,
                                  0u, heresy, NULL, &attack_max, NULL);
        if (max_hp < 1)
            max_hp = 1;
        int64_t hp = npc->max_hp > 0
            ? (int64_t)npc->hp * max_hp / npc->max_hp : max_hp;
        npc->hp = hp < 1 ? 1 : (hp > max_hp ? max_hp : (int32_t)hp);
        npc->max_hp = max_hp;
        npc->attack_min = attack_min;
        npc->attack_max = attack_max < attack_min ? attack_min : attack_max;
        npc->exp_gain = xp;
    }
    rt->active = true;
    rt->scaled_level_gen = w->level_gen;
    rt->scaled_tier = (int8_t)st->tier;
    rt->scaled_players = st->players;
    rt->scaled_heresy = heresy;
    return true;
}

bool inq_eternal_world_sync_tick(struct inq_world *w, struct inq_eternal_state *st,
                                 struct inq_eternal_vault *vault, struct inq_eternal_runtime *rt,
                                 bool *out_just_fell, bool *out_vault_dirty)
{
    if (out_just_fell)
        *out_just_fell = false;
    if (out_vault_dirty)
        *out_vault_dirty = false;
    if (!eternal_world_params_valid(w, st, rt) ||
        (vault && (vault->martyr_count > INQ_ETERNAL_MARTYR_CAP ||
                   vault->fallen_hero_count > INQ_ETERNAL_FALLEN_CAP ||
                   vault->watermark_count > INQ_ETERNAL_WATERMARK_CAP)))
        return false;
    bool rescale = !rt->active || rt->scaled_level_gen != w->level_gen ||
                   rt->scaled_tier != (int8_t)st->tier || rt->scaled_players != st->players ||
                   rt->scaled_heresy != eternal_world_is_heresy(w, st);
    for (size_t i = 0u; !rescale && i < w->npc_count && i < INQ_WORLD_MAX_NPCS; ++i) {
        if (w->npcs[i].hostile && !inq_world_is_party_member(w, i) && !rt->base_valid[i])
            rescale = true;
    }
    if (rescale && !inq_eternal_world_apply_scaling(w, st, rt))
        return false;
    st->char_level = w->level;
    if (st->iron_inquisitor && (w->hp <= 0 || st->fallen ||
        (vault && inq_eternal_vault_is_hero_fallen(vault, st->hero_id)))) {
        w->hp = 0;
        w->player_moving = false;
        w->has_target = false;
        w->path_count = 0u;
        w->path_index = 0u;
        bool already_vault_fallen = vault && inq_eternal_vault_is_hero_fallen(vault, st->hero_id);
        if (!rt->was_fallen) {
            if (!st->fallen && !already_vault_fallen) {
                st->fallen = true;
                (void)inq_eternal_vault_record_martyr(vault, st, "Slain in combat");
                if (out_just_fell)
                    *out_just_fell = true;
                if (vault && out_vault_dirty)
                    *out_vault_dirty = true;
            } else {
                st->fallen = true;
            }
            rt->was_fallen = true;
            inq_world_push_log(w, "Iron Inquisitor fallen: permadeath enacted");
        }
        st->fallen = true;
    }
    if (st->fallen)
        return true;
    for (size_t i = 0u; i < w->npc_count && i < INQ_WORLD_MAX_NPCS; ++i) {
        const struct inq_world_npc *npc = &w->npcs[i];
        if (!npc->hostile || inq_world_is_party_member(w, i))
            continue;
        if (!npc->dead) {
            rt->was_dead[i] = false;
            continue;
        }
        if (rt->was_dead[i])
            continue;
        rt->was_dead[i] = true;
        /* record_kill also counts total kills; never count a transition twice. */
        if (!st->has_active_warrant)
            (void)inq_eternal_generate_warrant(st);
        if (!inq_eternal_warrant_record_kill(st, 1u))
            ++st->total_kills;
        if (st->has_active_warrant && st->active_warrant.completed) {
            uint32_t reward = st->active_warrant.reward_gold;
            if (inq_eternal_warrant_claim(st)) {
                int64_t gold = (int64_t)w->gold + reward;
                w->gold = gold > INT32_MAX ? INT32_MAX : (int32_t)gold;
                (void)inq_eternal_generate_warrant(st);
                inq_world_push_log(w, "Inquisition warrant completed");
            }
        }
        inq_eternal_add_prestige_xp(st, npc->exp_gain > 0 ? (uint64_t)npc->exp_gain : 0u);
        if (vault) {
            size_t free_slot = 0u;
            while (free_slot < INQ_ETERNAL_STASH_CAP && vault->stash_occupied[free_slot])
                ++free_slot;
            uint64_t committed = inq_eternal_vault_hero_loot_seq(vault, st->hero_id);
            if (st->loot_seq < committed) {
                ++st->loot_seq;
            } else if (free_slot == INQ_ETERNAL_STASH_CAP) {
                inq_world_push_log(w,
                    "Eternal stash full (128/128): drop skipped; free a slot to collect loot");
            } else {
                struct inq_eternal_item item;
                if (inq_eternal_roll_loot(st, npc->level, false, &item) &&
                    inq_eternal_stash_deposit(vault,
                        (uint8_t)(free_slot / INQ_ETERNAL_STASH_PAGE_SLOTS),
                        free_slot % INQ_ETERNAL_STASH_PAGE_SLOTS, &item)) {
                    (void)inq_eternal_grail_record(vault, &item);
                    inq_eternal_vault_record_loot_seq(vault, st->hero_id, st->loot_seq);
                    if (out_vault_dirty)
                        *out_vault_dirty = true;
                }
            }
        }
    }
    return true;
}

/* The bridge grammar intentionally rejects all leading/trailing whitespace. */
static bool inq_eternal_parse_chat_command(const char *cmd, uint8_t *out_players)
{
    if (!cmd || !out_players)
        return false;
    if (strcmp(cmd, "/seed") == 0) {
        *out_players = 0u;
        return true;
    }
    if (strlen(cmd) == 10u && memcmp(cmd, "/players ", 9u) == 0 &&
        cmd[9] >= '1' && cmd[9] <= '8') {
        *out_players = (uint8_t)(cmd[9] - '0');
        return true;
    }
    return false;
}

bool inq_eternal_world_exec_command(struct inq_world *w, struct inq_eternal_state *st,
                                    struct inq_eternal_runtime *rt, const char *cmd)
{
    uint8_t players;
    if (!st || st->fallen || !inq_eternal_parse_chat_command(cmd, &players) ||
        (w && !eternal_world_params_valid(w, st, rt)))
        return false;
    struct inq_eternal_state next = *st;
    char message[48];
    if (players != 0u) {
        (void)inq_eternal_set_players(&next, players);
        (void)snprintf(message, sizeof message, "Players set to %u", (unsigned)players);
    } else {
        next.seed = mix_seed(st->seed, UINT64_C(0x53454544), st->loot_seq);
        if (!next.has_active_warrant || next.active_warrant.kills_done == 0u) {
            next.has_active_warrant = false;
            if (!inq_eternal_generate_warrant(&next))
                return false;
        }
        (void)inq_eternal_format_seed(next.seed, message, sizeof message);
    }
    /* Store first so allocation/capacity failures leave state, runtime and NPCs intact. */
    if (w && !inq_eternal_world_store(w, &next))
        return false;
    *st = next;
    if (w) {
        (void)inq_eternal_world_apply_scaling(w, st, rt);
        inq_world_push_log(w, message);
    }
    return true;
}

bool inq_eternal_vault_encode(const struct inq_eternal_vault *vault,
                              uint8_t **out_buf, size_t *out_len)
{
    if (!vault || !out_buf || !out_len || vault->martyr_count > INQ_ETERNAL_MARTYR_CAP ||
        vault->fallen_hero_count > INQ_ETERNAL_FALLEN_CAP ||
        vault->watermark_count > INQ_ETERNAL_WATERMARK_CAP)
        return false;
    for (uint32_t i = 0u; i < vault->fallen_hero_count; ++i) {
        if (vault->fallen_heroes[i] == 0u)
            return false;
    }
    for (uint32_t i = 0u; i < vault->watermark_count; ++i) {
        if (vault->watermarks[i].hero_id == 0u)
            return false;
    }

    struct bin_writer bw = { 0 };
    bw_u32(&bw, INQ_ENDGAME_VAULT_MAGIC);
    bw_u16(&bw, INQ_ENDGAME_CODEC_VER);
    bw_u64(&bw, vault->shared_gold);
    bw_u64(&bw, vault->grail_mask);
    for (size_t i = 0u; i < INQ_ETERNAL_STASH_CAP; ++i) {
        bw_u8(&bw, vault->stash_occupied[i] ? 1u : 0u);
        if (vault->stash_occupied[i])
            bw_item(&bw, &vault->stash[i]);
    }
    bw_u32(&bw, vault->martyr_count);
    for (uint32_t i = 0u; i < vault->martyr_count; ++i) {
        const struct inq_martyr_entry *m = &vault->martyrs[i];
        bw_u64(&bw, m->hero_id);
        bw_cstr(&bw, m->char_name, sizeof m->char_name);
        bw_u8(&bw, m->player_class);
        bw_u8(&bw, (uint8_t)m->tier);
        bw_u32(&bw, (uint32_t)m->char_level);
        bw_u32(&bw, m->prestige_rank);
        bw_u32(&bw, m->deepest_catacomb);
        bw_u64(&bw, m->seed);
        bw_cstr(&bw, m->cause, sizeof m->cause);
    }
    bw_u64(&bw, vault->hero_seq);
    bw_u32(&bw, vault->fallen_hero_count);
    for (uint32_t i = 0u; i < vault->fallen_hero_count; ++i)
        bw_u64(&bw, vault->fallen_heroes[i]);
    bw_u32(&bw, vault->watermark_count);
    for (uint32_t i = 0u; i < vault->watermark_count; ++i) {
        bw_u64(&bw, vault->watermarks[i].hero_id);
        bw_u64(&bw, vault->watermarks[i].loot_seq);
    }
    return bw_finish_checksum(&bw, out_buf, out_len);
}

bool inq_eternal_vault_decode(const uint8_t *buf, size_t len,
                              struct inq_eternal_vault *out_vault)
{
    if (!buf || !out_vault || len < 30u)
        return false;
    struct bin_reader br = { buf, len, 0u, false };
    if (br_u32(&br) != INQ_ENDGAME_VAULT_MAGIC || br_u16(&br) != INQ_ENDGAME_CODEC_VER)
        return false;

    struct inq_eternal_vault *tmp = calloc(1u, sizeof *tmp);
    if (!tmp)
        return false;

    tmp->shared_gold = br_u64(&br);
    tmp->grail_mask = br_u64(&br);
    for (size_t i = 0u; i < INQ_ETERNAL_STASH_CAP; ++i) {
        uint8_t occ = br_u8(&br);
        if (occ > 1u) {
            free(tmp);
            return false;
        }
        tmp->stash_occupied[i] = (occ == 1u);
        if (tmp->stash_occupied[i] && !br_item(&br, &tmp->stash[i])) {
            free(tmp);
            return false;
        }
    }
    tmp->martyr_count = br_u32(&br);
    if (br.err || tmp->martyr_count > INQ_ETERNAL_MARTYR_CAP) {
        free(tmp);
        return false;
    }
    for (uint32_t i = 0u; i < tmp->martyr_count; ++i) {
        struct inq_martyr_entry *m = &tmp->martyrs[i];
        m->hero_id = br_u64(&br);
        br_cstr(&br, m->char_name, sizeof m->char_name);
        m->player_class = br_u8(&br);
        m->tier = (enum inq_eternal_tier)br_u8(&br);
        m->char_level = (int32_t)br_u32(&br);
        m->prestige_rank = br_u32(&br);
        m->deepest_catacomb = br_u32(&br);
        m->seed = br_u64(&br);
        br_cstr(&br, m->cause, sizeof m->cause);
        if (br.err || m->player_class >= 3u || (unsigned)m->tier >= INQ_ETERNAL_TIER_COUNT) {
            free(tmp);
            return false;
        }
    }

    tmp->hero_seq = br_u64(&br);
    tmp->fallen_hero_count = br_u32(&br);
    if (br.err || tmp->fallen_hero_count > INQ_ETERNAL_FALLEN_CAP) {
        free(tmp);
        return false;
    }
    for (uint32_t i = 0u; i < tmp->fallen_hero_count; ++i) {
        tmp->fallen_heroes[i] = br_u64(&br);
        if (br.err || tmp->fallen_heroes[i] == 0u) {
            free(tmp);
            return false;
        }
    }
    tmp->watermark_count = br_u32(&br);
    if (br.err || tmp->watermark_count > INQ_ETERNAL_WATERMARK_CAP) {
        free(tmp);
        return false;
    }
    for (uint32_t i = 0u; i < tmp->watermark_count; ++i) {
        tmp->watermarks[i].hero_id = br_u64(&br);
        tmp->watermarks[i].loot_seq = br_u64(&br);
        if (br.err || tmp->watermarks[i].hero_id == 0u) {
            free(tmp);
            return false;
        }
    }
    if (!verify_trailing_checksum(&br)) {
        free(tmp);
        return false;
    }
    *out_vault = *tmp;
    free(tmp);
    return true;
}
