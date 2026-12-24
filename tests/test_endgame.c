/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/core.h"
#include "endgame/endgame.h"
#include "sim/classic_save.h"
#include "sim/world_save_io.h"

#define CHECK(cond)                                             \
    do {                                                        \
        if (!(cond)) {                                          \
            fprintf(stderr, "%s:%d: check failed: %s\n",        \
                    __FILE__, __LINE__, #cond);                 \
            return 1;                                           \
        }                                                       \
    } while (0)

static int test_tiers_resists_and_scaling(void)
{
    enum inq_eternal_tier t = INQ_ETERNAL_PENITENT;
    CHECK(strcmp(inq_endgame_name(), "endgame") == 0);
    CHECK(inq_endgame_api_version() == 1u);
    CHECK(inq_eternal_parse_tier("HERETIC", &t) && t == INQ_ETERNAL_HERETIC);
    CHECK(inq_eternal_parse_tier("Apocalyptic", &t) && t == INQ_ETERNAL_APOCALYPTIC);
    CHECK(!inq_eternal_parse_tier("nightmare", &t));
    CHECK(strcmp(inq_eternal_tier_name(INQ_ETERNAL_PENITENT), "Penitent") == 0);
    CHECK(strcmp(inq_eternal_school_name(INQ_SCHOOL_INQUISITORIAL), "Inquisitorial") == 0);

    /* Penalties -25 / -50 / -75 and clamp [-100, 85] across all 7 schools. */
    CHECK(inq_eternal_tier_resist_penalty(INQ_ETERNAL_PENITENT) == -25);
    CHECK(inq_eternal_tier_resist_penalty(INQ_ETERNAL_HERETIC) == -50);
    CHECK(inq_eternal_tier_resist_penalty(INQ_ETERNAL_APOCALYPTIC) == -75);
    CHECK(inq_eternal_effective_resist(150, INQ_ETERNAL_PENITENT) == 85);
    CHECK(inq_eternal_effective_resist(-50, INQ_ETERNAL_APOCALYPTIC) == -100);
    for (unsigned s = 0u; s < INQ_SCHOOL_COUNT; ++s) {
        int32_t eff = inq_eternal_effective_resist(25, INQ_ETERNAL_APOCALYPTIC);
        CHECK(eff == -50);
        CHECK(inq_eternal_apply_school_resist(100, eff) == 150);
        CHECK(inq_eternal_apply_school_resist(1, 85) == 1);
    }

    int32_t hp_p1 = 0, dmg_p1 = 0, xp_p1 = 0;
    int32_t hp_p8 = 0, dmg_p8 = 0, xp_p8 = 0;
    inq_eternal_scale_monster(1000, 100, 500, INQ_ETERNAL_APOCALYPTIC, 1u, 1u, false,
                              &hp_p1, &dmg_p1, &xp_p1);
    inq_eternal_scale_monster(1000, 100, 500, INQ_ETERNAL_APOCALYPTIC, 8u, 1u, false,
                              &hp_p8, &dmg_p8, &xp_p8);
    CHECK(hp_p1 == 3800 && dmg_p1 == 220 && xp_p1 == 2100);
    CHECK(hp_p8 > hp_p1 && xp_p8 > xp_p1 && dmg_p8 == dmg_p1);

    /* Overflow-safe clamping on extreme depth & base stats. */
    int32_t hp_max = 0, dmg_max = 0, xp_max = 0;
    inq_eternal_scale_monster(INT32_MAX, INT32_MAX, INT32_MAX,
                              INQ_ETERNAL_APOCALYPTIC, 8u, UINT32_MAX, true,
                              &hp_max, &dmg_max, &xp_max);
    CHECK(hp_max == INT32_MAX && dmg_max == INT32_MAX && xp_max == INT32_MAX);

    uint16_t p = 0u, req = 0u;
    inq_eternal_scale_item_tier(100u, 10u, INQ_ITEM_TIER_EXCEPTIONAL, &p, &req);
    CHECK(p == 135u && req == 25u);
    inq_eternal_scale_item_tier(100u, 10u, INQ_ITEM_TIER_SACRED, &p, &req);
    CHECK(p == 180u && req == 40u);
    return 0;
}

static int test_warrant_claim_once(void)
{
    struct inq_eternal_state st;
    inq_eternal_state_init(&st, 42u, INQ_ETERNAL_PENITENT, 1u, false, 0u, "Tester");
    CHECK(inq_eternal_generate_warrant(&st));
    CHECK(!inq_eternal_generate_warrant(&st));
    CHECK(!inq_eternal_warrant_claim(&st));
    CHECK(inq_eternal_warrant_record_kill(&st, st.active_warrant.kills_required));
    CHECK(st.active_warrant.completed && inq_eternal_warrant_claim(&st));
    CHECK(st.warrants_completed == 1u && !st.has_active_warrant);
    CHECK(!inq_eternal_warrant_claim(&st));
    return 0;
}

static int test_heresy_warrants_and_catacombs(void)
{
    static const char *const valid_maps[INQ_HERESY_ZONE_POOL_SIZE] = {
        "hillbrandt", "mc_cem", "im1",
        "gatzburg_vychod", "gatzburg_zapad", "gln_temple", "rcat1",
        "alvaron_jv", "cs_citadel", "muc1", "blut1", "ctd1"
    };
    struct inq_heresy_zone hz1 = { 0 }, hz2 = { 0 }, hz_next = { 0 };
    CHECK(inq_eternal_active_heresy_zone(UINT64_C(0x123456789ABCDEF0), 0u,
                                         INQ_ETERNAL_APOCALYPTIC, &hz1));
    CHECK(inq_eternal_active_heresy_zone(UINT64_C(0x123456789ABCDEF0), 0u,
                                         INQ_ETERNAL_APOCALYPTIC, &hz2));
    CHECK(memcmp(&hz1, &hz2, sizeof hz1) == 0);
    CHECK((hz1.mutator_mask & INQ_MUT_BLOOD_MOON) != 0u);

    bool diff_epoch = false;
    for (uint64_t ep = 0u; ep <= 16u; ++ep) {
        CHECK(inq_eternal_active_heresy_zone(UINT64_C(0x123456789ABCDEF0), ep,
                                             INQ_ETERNAL_APOCALYPTIC, &hz_next));
        bool known = false;
        for (size_t m = 0u; m < INQ_HERESY_ZONE_POOL_SIZE; ++m)
            known = known || strcmp(hz_next.level_name, valid_maps[m]) == 0;
        CHECK(known);
        if (ep > 0u && strcmp(hz1.level_name, hz_next.level_name) != 0)
            diff_epoch = true;
    }
    CHECK(diff_epoch);

    struct inq_world *hw = calloc(1u, sizeof *hw);
    CHECK(hw != NULL);
    struct inq_eternal_state hst;
    inq_eternal_state_init(&hst, UINT64_C(0x123456789ABCDEF0), INQ_ETERNAL_APOCALYPTIC,
                           1u, false, 0u, "Tester");
    struct inq_heresy_zone active_hz = { 0 };
    CHECK(inq_eternal_active_heresy_zone(hst.seed, hst.rotation_epoch, hst.tier, &active_hz));
    snprintf(hw->level_name, sizeof hw->level_name, "%s", active_hz.level_name);
    hw->npc_count = 1u;
    hw->npcs[0] = (struct inq_world_npc){
        .hostile = true, .level = 10, .map_index = SIZE_MAX,
        .hp = 1000, .max_hp = 1000, .attack_min = 40, .attack_max = 80, .exp_gain = 200
    };
    struct inq_eternal_runtime hrt = { 0 };
    CHECK(inq_eternal_world_apply_scaling(hw, &hst, &hrt));
    CHECK(hrt.scaled_heresy);
    int32_t non_heresy_hp = 0, non_heresy_dmg = 0, non_heresy_xp = 0;
    inq_eternal_scale_monster(1000, 40, 200, hst.tier, hst.players, 0u, false,
                              &non_heresy_hp, &non_heresy_dmg, &non_heresy_xp);
    CHECK(hw->npcs[0].max_hp > non_heresy_hp && hw->npcs[0].exp_gain > non_heresy_xp);
    free(hw);

    struct inq_eternal_state st;
    inq_eternal_state_init(&st, UINT64_C(0xCAFEBABE00000001), INQ_ETERNAL_HERETIC, 4u,
                           false, 0u, "Bonhart");
    CHECK(inq_eternal_generate_warrant(&st));
    CHECK(!inq_eternal_generate_warrant(&st));
    CHECK(st.has_active_warrant && st.active_warrant.kills_required >= 12u);
    CHECK(!inq_eternal_warrant_claim(&st));
    CHECK(inq_eternal_warrant_record_kill(&st, st.active_warrant.kills_required));
    CHECK(st.active_warrant.completed);
    CHECK(inq_eternal_warrant_claim(&st));
    CHECK(st.warrants_completed == 1u && !st.has_active_warrant && st.gold > 0u);
    CHECK(st.uber_keys[0] == 1u);

    /* Abyssal Catacombs including extreme UINT32_MAX depth */
    const uint32_t depths[] = { 1u, 5u, 50u, 100000u, UINT32_MAX };
    uint32_t prev_hp = 0u;
    for (size_t i = 0u; i < sizeof depths / sizeof *depths; ++i) {
        struct inq_catacomb_floor fl;
        CHECK(inq_eternal_generate_catacomb_floor(st.seed, depths[i], st.tier, &fl));
        CHECK(fl.depth == depths[i]);
        CHECK(fl.has_boss == (depths[i] % 5u == 0u));
        CHECK(fl.hp_pct >= prev_hp);
        prev_hp = fl.hp_pct;
    }
    struct inq_catacomb_floor zero_fl;
    CHECK(!inq_eternal_generate_catacomb_floor(st.seed, 0u, st.tier, &zero_fl));

    CHECK(inq_eternal_complete_catacomb_floor(&st, 25u));
    CHECK(st.deepest_catacomb == 25u && st.prestige_rank > 0u && st.prestige_points > 0u);
    CHECK(inq_eternal_spend_prestige_point(&st, INQ_PRESTIGE_FORTUNE));
    CHECK(st.magic_find_pct == 5u && st.prestige_alloc[INQ_PRESTIGE_FORTUNE] == 1u);
    return 0;
}

static int test_loot_sets_seals_cube_and_ubers(void)
{
    CHECK(inq_eternal_effective_mf(0u) == 0u);
    CHECK(inq_eternal_effective_mf(250u) == 125u);
    CHECK(inq_eternal_effective_mf(1000u) == 200u);

    struct inq_eternal_state st1, st2;
    inq_eternal_state_init(&st1, UINT64_C(0xABCD123400000077), INQ_ETERNAL_APOCALYPTIC, 8u,
                           false, 0u, "Tester");
    st2 = st1;
    st1.magic_find_pct = 300u;
    st2.magic_find_pct = 300u;

    for (unsigned i = 0u; i < 32u; ++i) {
        struct inq_eternal_item it1, it2;
        CHECK(inq_eternal_roll_loot(&st1, 65, (i % 4u) == 0u, &it1));
        CHECK(inq_eternal_roll_loot(&st2, 65, (i % 4u) == 0u, &it2));
        CHECK(memcmp(&it1, &it2, sizeof it1) == 0);
    }

    /* Duplicate piece 0 twice must NOT award 2-piece set bonus; pieces 0+1+2+3 must award 4-piece. */
    struct inq_eternal_item worn[4] = {
        { .rarity = INQ_RARITY_SET, .set_id = 1u, .set_piece = 0u },
        { .rarity = INQ_RARITY_SET, .set_id = 1u, .set_piece = 0u },
    };
    struct inq_set_bonus_summary sum;
    inq_eternal_eval_set_bonuses(worn, 2u, &sum);
    CHECK(sum.pieces_worn[0] == 1u && sum.bonus_power == 0);
    worn[1].set_piece = 1u;
    worn[2] = (struct inq_eternal_item){ .rarity = INQ_RARITY_SET, .set_id = 1u, .set_piece = 2u };
    worn[3] = (struct inq_eternal_item){ .rarity = INQ_RARITY_SET, .set_id = 1u, .set_piece = 3u };
    inq_eternal_eval_set_bonuses(worn, 4u, &sum);
    CHECK(sum.pieces_worn[0] == 4u && sum.bonus_power == 170 && sum.bonus_mf_pct == 80);

    /* Consecration Seal socketing & Runeword activation (Light of the Ordo: Lux + Ordo in Weapon) */
    struct inq_eternal_item rw_sword = {
        .base_id = "Blade", .display_name = "Sacred Longsword",
        .item_slot = INQ_ESLOT_WEAPON, .tier = INQ_ITEM_TIER_SACRED,
        .rarity = INQ_RARITY_NORMAL, .power = 120u, .socket_cap = 2u
    };
    CHECK(inq_eternal_socket_seal(&rw_sword, INQ_SEAL_LUX));
    CHECK(rw_sword.runeword_id == 0u);
    CHECK(inq_eternal_socket_seal(&rw_sword, INQ_SEAL_ORDO));
    CHECK(rw_sword.runeword_id == 1u);
    CHECK(strcmp(rw_sword.display_name, "Light of the Ordo") == 0);
    CHECK(!inq_eternal_socket_seal(&rw_sword, INQ_SEAL_REX));

    /* All 6 Alchemical Cube recipes */
    uint8_t upgraded_seal = 0u;
    const uint8_t seals_ok[3] = { INQ_SEAL_LUX, INQ_SEAL_LUX, INQ_SEAL_LUX };
    const uint8_t seals_bad[3] = { INQ_SEAL_LUX, INQ_SEAL_ORDO, INQ_SEAL_LUX };
    const uint8_t seals_max[3] = { INQ_SEAL_REX, INQ_SEAL_REX, INQ_SEAL_REX };
    CHECK(inq_eternal_cube_transmute(&st1, INQ_CUBE_UPGRADE_SEAL, NULL, seals_ok, &upgraded_seal));
    CHECK(upgraded_seal == INQ_SEAL_FIDES);
    CHECK(!inq_eternal_cube_transmute(&st1, INQ_CUBE_UPGRADE_SEAL, NULL, seals_bad, &upgraded_seal));
    CHECK(!inq_eternal_cube_transmute(&st1, INQ_CUBE_UPGRADE_SEAL, NULL, seals_max, &upgraded_seal));

    struct inq_eternal_item cube_item = {
        .base_id = "Blade", .display_name = "Inquisitor Longsword",
        .item_slot = INQ_ESLOT_WEAPON, .tier = INQ_ITEM_TIER_NORMAL,
        .rarity = INQ_RARITY_RARE, .power = 100u, .req_level = 10u, .socket_cap = 0u
    };
    CHECK(inq_eternal_cube_transmute(&st1, INQ_CUBE_UPGRADE_EXCEPTIONAL, &cube_item, NULL, NULL));
    CHECK(cube_item.tier == INQ_ITEM_TIER_EXCEPTIONAL && cube_item.power == 135u);
    CHECK(inq_eternal_cube_transmute(&st1, INQ_CUBE_UPGRADE_SACRED, &cube_item, NULL, NULL));
    CHECK(cube_item.tier == INQ_ITEM_TIER_SACRED && cube_item.power == 180u);
    uint32_t old_affix = cube_item.affix_seed;
    CHECK(inq_eternal_cube_transmute(&st1, INQ_CUBE_REROLL_RARE, &cube_item, NULL, NULL));
    CHECK(cube_item.affix_seed != old_affix);
    CHECK(inq_eternal_cube_transmute(&st1, INQ_CUBE_ADD_SOCKET, &cube_item, NULL, NULL));
    CHECK(cube_item.socket_cap == 1u);

    /* Uber Trial unlock (requires 1 of each 3 Uber Keys) -> completion -> Inquisitor's Charter */
    CHECK(!inq_eternal_open_uber_trial(&st1, INQ_UBER_ARCH_JUDGE));
    st1.uber_keys[0] = 1u;
    st1.uber_keys[1] = 1u;
    st1.uber_keys[2] = 1u;
    const uint8_t trial_arg[3] = { INQ_UBER_ASHEN_THRONE, 0u, 0u };
    CHECK(inq_eternal_cube_transmute(&st1, INQ_CUBE_OPEN_UBER_TRIAL, NULL, trial_arg, NULL));
    CHECK(st1.uber_keys[0] == 0u && st1.uber_keys[1] == 0u && st1.uber_keys[2] == 0u);
    struct inq_eternal_item charter;
    CHECK(inq_eternal_complete_uber_trial(&st1, INQ_UBER_ASHEN_THRONE, &charter));
    CHECK((st1.uber_trials_cleared & (1u << INQ_UBER_ASHEN_THRONE)) != 0u);
    CHECK(charter.rarity == INQ_RARITY_RELIC && charter.item_slot == INQ_ESLOT_CHARM);
    CHECK(INQ_ETERNAL_RELIC_CHARTER == 13u);
    CHECK(charter.relic_id == INQ_ETERNAL_RELIC_CHARTER);
    CHECK(charter.resist_bonus[0] == 20 && charter.resist_bonus[INQ_SCHOOL_INFERNAL] == 20);
    return 0;
}

static int test_vault_grail_commands_iron_and_codecs(void)
{
    struct inq_eternal_vault *vault = calloc(1u, sizeof *vault);
    struct inq_eternal_vault *decoded_v = calloc(1u, sizeof *decoded_v);
    CHECK(vault != NULL && decoded_v != NULL);
    inq_eternal_vault_init(vault);

    /* Charter and ordinary Relic #12 occupy independent Grail bits. */
    struct inq_eternal_item relic12 = { .relic_id = 12u };
    struct inq_eternal_state trial_st;
    struct inq_eternal_item charter;
    inq_eternal_state_init(&trial_st, 42u, INQ_ETERNAL_PENITENT, 1u,
                           false, 0u, "Tester");
    trial_st.uber_trials_unlocked = 1u;
    CHECK(inq_eternal_complete_uber_trial(&trial_st, INQ_UBER_ARCH_JUDGE, &charter));
    CHECK(charter.relic_id == 13u);
    CHECK(inq_eternal_grail_record(vault, &relic12));
    CHECK(inq_eternal_grail_record(vault, &charter));
    CHECK(inq_eternal_grail_count(vault) == 2u);
    CHECK(vault->grail_mask == ((UINT64_C(1) << 11u) | (UINT64_C(1) << 30u)));
    CHECK(inq_eternal_grail_record(vault, &charter));
    CHECK(inq_eternal_grail_count(vault) == 2u);
    CHECK(inq_eternal_stash_deposit(vault, 0u, 0u, &charter));

    /* Holy Grail: 12 ordinary relics + 12 set pieces + 6 runewords + Charter. */
    for (uint8_t r = 1u; r <= INQ_ETERNAL_RELIC_COUNT; ++r) {
        struct inq_eternal_item it = { .relic_id = r };
        CHECK(inq_eternal_grail_record(vault, &it));
    }
    for (uint8_t s = 1u; s <= INQ_ETERNAL_SET_COUNT; ++s) {
        for (uint8_t p = 0u; p < INQ_ETERNAL_SET_PIECES; ++p) {
            struct inq_eternal_item it = { .set_id = s, .set_piece = p };
            CHECK(inq_eternal_grail_record(vault, &it));
        }
    }
    for (uint8_t rw = 1u; rw <= INQ_ETERNAL_RUNEWORD_COUNT; ++rw) {
        struct inq_eternal_item it = { .runeword_id = rw };
        CHECK(inq_eternal_grail_record(vault, &it));
    }
    CHECK(inq_eternal_grail_count(vault) == INQ_ETERNAL_GRAIL_TOTAL);
    CHECK(INQ_ETERNAL_GRAIL_TOTAL == 31u);
    CHECK(vault->grail_mask == UINT64_C(0x7fffffff));
    CHECK(inq_eternal_grail_count(vault) == 31u);

    struct inq_eternal_item stashed = {
        .base_id = "Blade", .display_name = "Test Stashed Blade",
        .item_slot = INQ_ESLOT_WEAPON, .tier = INQ_ITEM_TIER_SACRED,
        .rarity = INQ_RARITY_RARE, .power = 210u, .req_level = 60u
    };
    CHECK(inq_eternal_stash_deposit(vault, 3u, 31u, &stashed));
    CHECK(!inq_eternal_stash_deposit(vault, 3u, 31u, &stashed));
    CHECK(!inq_eternal_stash_deposit(vault, 4u, 0u, &stashed));
    vault->shared_gold = 123456u;

    /* Shareable seed format/parse & /players 1..8 commands */
    struct inq_eternal_state st;
    inq_eternal_state_init(&st, UINT64_C(0x0123456789ABCDEF), INQ_ETERNAL_APOCALYPTIC, 1u,
                           true, 2u, "IronVarek");
    st.char_level = 47;
    st.deepest_catacomb = 19u;
    char sbuf[32], reply[64];
    uint64_t parsed_seed = 0u;
    CHECK(inq_eternal_format_seed(st.seed, sbuf, sizeof sbuf));
    CHECK(strcmp(sbuf, "seed=0x0123456789abcdef") == 0);
    CHECK(inq_eternal_parse_seed(sbuf, &parsed_seed) && parsed_seed == st.seed);
    CHECK(inq_eternal_exec_command(&st, "/players 7", reply, sizeof reply));
    CHECK(st.players == 7u && strcmp(reply, "Players set to 7") == 0);
    CHECK(!inq_eternal_exec_command(&st, "/players 9", reply, sizeof reply));
    CHECK(st.players == 7u);
    CHECK(inq_eternal_exec_command(&st, "/seed", reply, sizeof reply));
    CHECK(strcmp(reply, "seed=0x0123456789abcdef") == 0);

    /* Iron Inquisitor permadeath & Hall of Martyrs */
    CHECK(inq_eternal_record_death(&st, vault, "Uber Seven Scourges"));
    CHECK(st.fallen && vault->martyr_count == 1u);
    CHECK(strcmp(vault->martyrs[0].char_name, "IronVarek") == 0);
    CHECK(!inq_eternal_generate_warrant(&st));

    /* State & Vault INQE/INQV encode/decode round-trip + corruption/truncation fail-closed */
    uint8_t *ebuf = NULL, *vbuf = NULL;
    size_t elen = 0u, vlen = 0u;
    CHECK(inq_eternal_state_encode(&st, &ebuf, &elen));
    CHECK(inq_eternal_vault_encode(vault, &vbuf, &vlen));

    struct inq_eternal_state decoded_st = { 0 };
    CHECK(inq_eternal_state_decode(ebuf, elen, &decoded_st));
    CHECK(inq_eternal_digest(&decoded_st) == inq_eternal_digest(&st));
    CHECK(inq_eternal_vault_decode(vbuf, vlen, decoded_v));
    CHECK(inq_eternal_vault_digest(decoded_v) == inq_eternal_vault_digest(vault));
    CHECK(decoded_v->stash[0].relic_id == INQ_ETERNAL_RELIC_CHARTER);

    struct inq_eternal_item withdrawn = { 0 };
    CHECK(inq_eternal_stash_withdraw(decoded_v, 3u, 31u, &withdrawn));
    CHECK(strcmp(withdrawn.display_name, "Test Stashed Blade") == 0);

    ebuf[12] ^= 0x5Au;
    CHECK(!inq_eternal_state_decode(ebuf, elen, &decoded_st));
    CHECK(inq_eternal_digest(&decoded_st) == inq_eternal_digest(&st));
    CHECK(!inq_eternal_vault_decode(vbuf, vlen - 1u, decoded_v));

    free(ebuf);
    free(vbuf);
    free(vault);
    free(decoded_v);
    return 0;
}

static int test_d013_classic_save_isolation(void)
{
    struct inq_world_save *save = calloc(1u, sizeof *save);
    CHECK(save != NULL);
    strcpy(save->level_name, "hillbrandt");
    strcpy(save->player_name, "Bonhart");
    save->pending_index = -1;
    save->active_npc_index = -1;
    save->hp = save->max_hp = 100;
    save->stamina = save->max_stamina = 80;
    save->mana = save->max_mana = 40;
    save->level = 1;
    save->str = 10;
    save->dex = 10;
    save->con = 10;
    save->intel = 10;
    save->cha = 10;

    struct inq_save_meta eternal_meta = {
        .mode = INQ_SAVE_MODE_ETERNAL,
        .player_class = 0u,
        .lang = 0u,
        .level = 1,
        .hp = 100,
        .max_hp = 100
    };
    strcpy(eternal_meta.level_name, "hillbrandt");

    uint8_t *e_dpk = NULL;
    size_t e_len = 0u;
    uint8_t info[INQ_CLASSIC_INFO_SIZE];
    CHECK(!inq_classic_save_export_buf(save, &eternal_meta, &e_dpk, &e_len, info));

    uint8_t *et_buf = NULL, *cl_buf = NULL;
    size_t et_len = 0u, cl_len = 0u;
    CHECK(inq_world_save_encode(save, &eternal_meta, &et_buf, &et_len));
    struct inq_save_meta classic_meta = eternal_meta;
    classic_meta.mode = INQ_SAVE_MODE_CLASSIC;
    CHECK(inq_world_save_encode(save, &classic_meta, &cl_buf, &cl_len));

    struct inq_world_save *out_s = calloc(1u, sizeof *out_s);
    CHECK(out_s != NULL);
    struct inq_save_meta out_m = { 0 };
    CHECK(!inq_world_save_decode(et_buf, et_len, INQ_SAVE_MODE_CLASSIC, out_s, &out_m));
    CHECK(!inq_world_save_decode(cl_buf, cl_len, INQ_SAVE_MODE_ETERNAL, out_s, &out_m));
    CHECK(inq_world_save_decode(et_buf, et_len, INQ_SAVE_MODE_ETERNAL, out_s, &out_m));
    CHECK(out_m.mode == INQ_SAVE_MODE_ETERNAL);

    inq_world_save_free(out_s);
    free(out_s);
    free(et_buf);
    free(cl_buf);
    free(save);
    return 0;
}

static int test_uber_trial_bitmask_selection(void)
{
    struct inq_eternal_state st;
    inq_eternal_state_init(&st, 42u, INQ_ETERNAL_PENITENT, 1u, false, 0u, "Tester");
    st.uber_keys[0] = st.uber_keys[1] = st.uber_keys[2] = 1u;
    st.uber_trials_cleared = st.uber_trials_unlocked = 0x3u;
    CHECK(inq_eternal_cube_transmute(&st, INQ_CUBE_OPEN_UBER_TRIAL, NULL, NULL, NULL));
    CHECK((st.uber_trials_unlocked & 0x4u) != 0u);
    CHECK(st.uber_keys[0] == 0u && st.uber_keys[1] == 0u && st.uber_keys[2] == 0u);
    st.uber_trials_cleared = 0x7u;
    st.uber_keys[0] = st.uber_keys[1] = st.uber_keys[2] = 1u;
    uint64_t digest = inq_eternal_digest(&st);
    CHECK(!inq_eternal_cube_transmute(&st, INQ_CUBE_OPEN_UBER_TRIAL, NULL, NULL, NULL));
    CHECK(inq_eternal_digest(&st) == digest);

    /* Prefer a fresh trial over an already unlocked but uncleared one. */
    st.uber_trials_cleared = 0x1u;
    st.uber_trials_unlocked = 0x3u;
    CHECK(inq_eternal_cube_transmute(&st, INQ_CUBE_OPEN_UBER_TRIAL, NULL, NULL, NULL));
    CHECK(st.uber_trials_unlocked == 0x7u);
    /* No fresh trial: never spend keys reopening an unlocked trial. */
    st.uber_keys[0] = st.uber_keys[1] = st.uber_keys[2] = 1u;
    digest = inq_eternal_digest(&st);
    CHECK(!inq_eternal_cube_transmute(&st, INQ_CUBE_OPEN_UBER_TRIAL, NULL, NULL, NULL));
    CHECK(inq_eternal_digest(&st) == digest);
    CHECK(st.uber_trials_cleared == 0x1u && st.uber_trials_unlocked == 0x7u);
    CHECK(st.uber_keys[0] == 1u && st.uber_keys[1] == 1u && st.uber_keys[2] == 1u);

    for (unsigned cleared = 0u; cleared < 2u; ++cleared) {
        st.uber_trials_unlocked = cleared ? 0u : 0x7u;
        st.uber_trials_cleared = cleared ? 0x7u : 0u;
        digest = inq_eternal_digest(&st);
        for (unsigned t = 0u; t < INQ_UBER_TRIAL_COUNT; ++t) {
            const uint8_t trial_arg[3] = { (uint8_t)t, 0u, 0u };
            CHECK(!inq_eternal_open_uber_trial(&st, (enum inq_uber_trial_id)t));
            CHECK(inq_eternal_digest(&st) == digest);
            CHECK(!inq_eternal_cube_transmute(&st, INQ_CUBE_OPEN_UBER_TRIAL,
                                               NULL, trial_arg, NULL));
            CHECK(inq_eternal_digest(&st) == digest);
            if (cleared) {
                CHECK(!inq_eternal_complete_uber_trial(&st, (enum inq_uber_trial_id)t, NULL));
                CHECK(inq_eternal_digest(&st) == digest);
            }
        }
        CHECK(!inq_eternal_cube_transmute(&st, INQ_CUBE_OPEN_UBER_TRIAL, NULL, NULL, NULL));
        CHECK(inq_eternal_digest(&st) == digest);
        CHECK(st.uber_keys[0] == 1u && st.uber_keys[1] == 1u && st.uber_keys[2] == 1u);
    }
    st.uber_trials_unlocked = 1u;
    st.uber_trials_cleared = 0u;
    CHECK(inq_eternal_complete_uber_trial(&st, INQ_UBER_ARCH_JUDGE, NULL));
    digest = inq_eternal_digest(&st);
    CHECK(!inq_eternal_complete_uber_trial(&st, INQ_UBER_ARCH_JUDGE, NULL));
    CHECK(inq_eternal_digest(&st) == digest);
    return 0;
}

/* Minimal asset-free world suitable for real save capture and codec validation. */
static void init_eternal_test_world(struct inq_world *w)
{
    strcpy(w->level_name, "hillbrandt");
    strcpy(w->player_name, "Tester");
    w->level = 1;
    w->hp = w->max_hp = 100;
    w->stamina = w->max_stamina = 80;
    w->mana = w->max_mana = 40;
    w->pending_index = w->active_npc_index = -1;
}

static int test_world_state_save_roundtrip(void)
{
    struct inq_world *w = calloc(1u, sizeof *w);
    struct inq_world_save *save = calloc(1u, sizeof *save);
    struct inq_world_save *decoded = calloc(1u, sizeof *decoded);
    CHECK(w && save && decoded);
    init_eternal_test_world(w);
    w->script_flags = calloc(1u, sizeof *w->script_flags);
    CHECK(w->script_flags);
    w->script_flag_count = w->script_flag_cap = 1u;
    strcpy(w->script_flags[0].scope, "custom");
    strcpy(w->script_flags[0].name, "preserved");
    w->script_flags[0].value = 123;
    struct inq_world_script_var custom = w->script_flags[0];
    struct inq_eternal_state st, loaded = { 0 };
    bool found = true;
    CHECK(inq_eternal_world_load(w, &loaded, &found) && !found);
    CHECK(!inq_eternal_world_load(w, &loaded, NULL));
    inq_eternal_state_init(&st, UINT64_C(0xfedcba9876543210), INQ_ETERNAL_HERETIC,
                           6u, true, 0u, "Tester");
    CHECK(inq_eternal_generate_warrant(&st));
    CHECK(inq_eternal_warrant_record_kill(&st, 3u));
    st.fallen = true;
    st.ng_plus_last_warrants = 17u;
    st.ng_plus_last_catacomb = 23u;
    CHECK(inq_eternal_world_store(w, &st));
    size_t count = w->script_flag_count;
    CHECK(inq_eternal_world_store(w, &st));
    CHECK(w->script_flag_count == count);
    CHECK(memcmp(&w->script_flags[0], &custom, sizeof custom) == 0);
    CHECK(inq_world_save_capture(w, save));
    struct inq_save_meta meta = { .mode = INQ_SAVE_MODE_ETERNAL };
    struct inq_save_meta out_meta = { 0 };
    uint8_t *buf = NULL;
    size_t len = 0u;
    CHECK(inq_world_save_encode(save, &meta, &buf, &len));
    CHECK(inq_world_save_decode(buf, len, INQ_SAVE_MODE_ETERNAL, decoded, &out_meta));
    CHECK(out_meta.mode == INQ_SAVE_MODE_ETERNAL);
    CHECK(decoded->script_flag_count == count);
    CHECK(memcmp(&decoded->script_flags[0], &custom, sizeof custom) == 0);
    /* Transfer decoded flag ownership into the world to exercise bridge load. */
    free(w->script_flags);
    w->script_flags = decoded->script_flags;
    w->script_flag_count = w->script_flag_cap = decoded->script_flag_count;
    decoded->script_flags = NULL;
    decoded->script_flag_count = 0u;
    found = false;
    CHECK(inq_eternal_world_load(w, &loaded, &found) && found);
    CHECK(loaded.tier == st.tier && loaded.players == st.players);
    CHECK(loaded.seed == st.seed && loaded.fallen == st.fallen);
    CHECK(loaded.ng_plus_last_warrants == 17u && loaded.ng_plus_last_catacomb == 23u);
    CHECK(loaded.total_kills == 3u && loaded.has_active_warrant);
    CHECK(loaded.active_warrant.serial == st.active_warrant.serial);
    CHECK(loaded.active_warrant.kills_done == st.active_warrant.kills_done);
    CHECK(strcmp(loaded.active_warrant.zone, st.active_warrant.zone) == 0);
    CHECK(inq_eternal_digest(&loaded) == inq_eternal_digest(&st));
    CHECK(strcmp(w->script_flags[1].scope, "$eternal") == 0);
    w->script_flags[1].value = -1; /* Invalid encoded length. */
    found = false;
    CHECK(!inq_eternal_world_load(w, &loaded, &found) && found);
    CHECK(inq_eternal_digest(&loaded) == inq_eternal_digest(&st));
    free(buf);
    inq_world_save_free(save);
    inq_world_save_free(decoded);
    free(save);
    free(decoded);
    free(w->script_flags);
    free(w);
    return 0;
}

static int test_world_scaling_commands_save_and_permadeath(void)
{
    struct inq_world *w = calloc(1u, sizeof *w);
    struct inq_eternal_vault *vault = calloc(1u, sizeof *vault);
    struct inq_world_save *save = calloc(1u, sizeof *save);
    CHECK(w && vault && save);
    init_eternal_test_world(w);
    inq_eternal_vault_init(vault);
    /* A non-zone name avoids Heresy modifiers in these exact stat checks. */
    strcpy(w->level_name, "eternal_test");
    w->npc_count = 3u;
    w->npcs[0] = (struct inq_world_npc){
        .id = "hostile", .hostile = true, .level = 10, .map_index = SIZE_MAX,
        .hp = 1000, .max_hp = 1000, .attack_min = 40, .attack_max = 80, .exp_gain = 200
    };
    w->npcs[1] = w->npcs[0];
    strcpy(w->npcs[1].id, "friendly");
    w->npcs[1].hostile = false;
    w->npcs[2] = w->npcs[0];
    strcpy(w->npcs[2].id, "party");
    w->npcs[2].is_summon = true;
    CHECK(inq_world_is_party_member(w, 2u));
    struct inq_world_npc friendly = w->npcs[1], party = w->npcs[2];
    struct inq_eternal_state st;
    struct inq_eternal_runtime rt = { 0 };
    inq_eternal_state_init(&st, 42u, INQ_ETERNAL_PENITENT, 1u, true, 0u, "Tester");
    CHECK(inq_eternal_world_apply_scaling(w, &st, &rt));
    CHECK(w->npcs[0].hp == 1500 && w->npcs[0].max_hp == 1500);
    CHECK(w->npcs[0].attack_min == 50 && w->npcs[0].attack_max == 100);
    CHECK(w->npcs[0].exp_gain == 320);
    struct inq_world_npc one_player = w->npcs[0];
    CHECK(inq_eternal_world_exec_command(w, &st, &rt, "/players 8"));
    CHECK(st.players == 8u && w->npcs[0].max_hp > one_player.max_hp);
    struct inq_world_npc eight_players = w->npcs[0];
    CHECK(inq_eternal_world_exec_command(w, &st, &rt, "/players 8"));
    CHECK(memcmp(&w->npcs[0], &eight_players, sizeof eight_players) == 0);
    CHECK(inq_eternal_world_exec_command(w, &st, &rt, "/players 1"));
    CHECK(st.players == 1u);
    CHECK(memcmp(&w->npcs[0], &one_player, sizeof one_player) == 0);
    CHECK(memcmp(&w->npcs[1], &friendly, sizeof friendly) == 0);
    CHECK(memcmp(&w->npcs[2], &party, sizeof party) == 0);
    struct inq_world *before_invalid = malloc(sizeof *before_invalid);
    CHECK(before_invalid);
    memcpy(before_invalid, w, sizeof *w);
    struct inq_eternal_runtime rt_before = rt;
    uint64_t digest = inq_eternal_digest(&st);
    CHECK(!inq_eternal_world_exec_command(w, &st, &rt, " /seed"));
    CHECK(!inq_eternal_world_exec_command(w, &st, &rt, "/players 9"));
    CHECK(inq_eternal_digest(&st) == digest);
    CHECK(memcmp(w, before_invalid, sizeof *w) == 0);
    free(before_invalid);
    CHECK(memcmp(&rt, &rt_before, sizeof rt) == 0);
    CHECK(inq_eternal_world_exec_command(w, &st, &rt, "/seed"));
    CHECK(st.seed != 42u);
    struct inq_eternal_state stored;
    bool found = false;
    CHECK(inq_eternal_world_load(w, &stored, &found) && found);
    CHECK(inq_eternal_digest(&stored) == inq_eternal_digest(&st));

    /* Capture damaged monsters at base stats, then restore exact live HP. */
    w->npcs[0].hp = 750;
    struct inq_world_npc damaged = w->npcs[0];
    struct inq_eternal_save_guard guard;
    CHECK(inq_eternal_world_begin_save(w, &st, &rt, &guard));
    CHECK(guard.active && guard.saved[0] && !guard.saved[1] && !guard.saved[2]);
    CHECK(w->npcs[0].hp == 500 && w->npcs[0].max_hp == 1000);
    CHECK(w->npcs[0].attack_min == 40 && w->npcs[0].attack_max == 80);
    CHECK(w->npcs[0].exp_gain == 200);
    CHECK(inq_world_save_capture(w, save));
    inq_eternal_world_end_save(w, &guard);
    CHECK(save->npcs[0].hp == 500 && save->npcs[0].max_hp == 1000);
    CHECK(save->npcs[0].attack_min == 40 && save->npcs[0].attack_max == 80);
    CHECK(save->npcs[0].exp_gain == 200);
    CHECK(memcmp(&w->npcs[0], &damaged, sizeof damaged) == 0);

    st.active_warrant.kills_done = st.active_warrant.kills_required - 1u;
    uint32_t reward = st.active_warrant.reward_gold;
    uint32_t serial = st.active_warrant.serial;
    uint8_t key = st.active_warrant.uber_key_index;
    uint64_t kills = st.total_kills;
    bool just_fell = true, vdirty = false;
    w->npcs[0].dead = true;
    w->npcs[0].hp = 0;
    w->npcs[1].dead = w->npcs[2].dead = true;
    CHECK(inq_eternal_world_sync_tick(w, &st, vault, &rt, &just_fell, &vdirty));
    CHECK(!just_fell && vdirty);
    CHECK(st.total_kills == kills + 1u && st.warrants_completed == 1u);
    CHECK(st.gold == reward && w->gold == (int32_t)reward);
    CHECK(st.has_active_warrant && st.active_warrant.serial != serial);
    CHECK(st.active_warrant.kills_done == 0u);
    CHECK(key < INQ_UBER_TRIAL_COUNT && st.uber_keys[key] == 1u);
    digest = inq_eternal_digest(&st);
    uint64_t vdigest = inq_eternal_vault_digest(vault);
    CHECK(inq_eternal_world_sync_tick(w, &st, vault, &rt, &just_fell, &vdirty));
    CHECK(!just_fell && !vdirty && inq_eternal_digest(&st) == digest);
    CHECK(inq_eternal_vault_digest(vault) == vdigest);
    CHECK(w->gold == (int32_t)reward);

    w->hp = 0;
    w->player_moving = w->has_target = true;
    w->path_count = 1u;
    CHECK(inq_eternal_world_sync_tick(w, &st, vault, &rt, &just_fell, &vdirty));
    CHECK(just_fell && vdirty && st.fallen && vault->martyr_count == 1u);
    CHECK(!w->player_moving && !w->has_target && w->path_count == 0u);
    CHECK(strcmp(vault->martyrs[0].char_name, "Tester") == 0);
    digest = inq_eternal_digest(&st);
    vdigest = inq_eternal_vault_digest(vault);
    CHECK(!inq_eternal_world_exec_command(w, &st, &rt, "/players 8"));
    CHECK(!inq_eternal_world_exec_command(w, &st, &rt, "/seed"));
    w->hp = 100; /* A subsequent tick must enforce the death lock. */
    rt.was_dead[0] = false; /* Even an uncounted death cannot advance fallen state. */
    CHECK(inq_eternal_world_sync_tick(w, &st, vault, &rt, &just_fell, &vdirty));
    CHECK(w->hp == 0 && !just_fell && !vdirty && vault->martyr_count == 1u);
    CHECK(inq_eternal_digest(&st) == digest);
    CHECK(inq_eternal_vault_digest(vault) == vdigest);
    inq_world_save_free(save);
    free(save);
    free(w->script_flags);
    free(w);
    free(vault);
    return 0;
}

static int test_durable_iron_inquisitor_lock(void)
{
    struct inq_world *w = calloc(1u, sizeof *w);
    struct inq_eternal_vault vault, vault2;
    struct inq_eternal_state st, living;
    struct inq_eternal_runtime rt = { 0 }, rt2 = { 0 };
    uint8_t *buf = NULL;
    size_t len = 0u;
    CHECK(w);
    init_eternal_test_world(w);
    inq_eternal_vault_init(&vault);
    inq_eternal_state_init(&st, 42u, INQ_ETERNAL_PENITENT, 1u, true, 0u, "Tester");
    living = st;
    bool just_fell = false, vdirty = false;
    w->hp = 0;
    CHECK(inq_eternal_world_sync_tick(w, &st, &vault, &rt, &just_fell, &vdirty));
    CHECK(just_fell && vdirty && st.fallen && vault.martyr_count == 1u);
    CHECK(vault.martyrs[0].hero_id == st.hero_id);
    CHECK(inq_eternal_vault_encode(&vault, &buf, &len));
    CHECK(inq_eternal_vault_decode(buf, len, &vault2));
    CHECK(inq_eternal_vault_is_hero_fallen(&vault2, st.hero_id));
    st = living;
    CHECK(!st.fallen);
    w->hp = 100;
    CHECK(inq_eternal_world_sync_tick(w, &st, &vault2, &rt2, &just_fell, &vdirty));
    CHECK(st.fallen && w->hp == 0 && vault2.martyr_count == 1u);
    CHECK(!just_fell && !vdirty);
    uint64_t new_id = inq_eternal_vault_allocate_hero_id(&vault2, st.seed,
                                                         st.player_class, st.char_name);
    CHECK(new_id != 0u && new_id != st.hero_id);
    CHECK(!inq_eternal_vault_is_hero_fallen(&vault2, new_id));
    free(buf);
    free(w->script_flags);
    free(w);
    return 0;
}

static int test_loot_watermark_anti_duplication(void)
{
    struct inq_world *w = calloc(1u, sizeof *w);
    struct inq_eternal_vault vault;
    struct inq_eternal_state st;
    struct inq_eternal_runtime rt = { 0 };
    CHECK(w);
    init_eternal_test_world(w);
    inq_eternal_vault_init(&vault);
    inq_eternal_state_init(&st, 42u, INQ_ETERNAL_PENITENT, 1u, false, 0u, "Tester");
    inq_eternal_vault_record_loot_seq(&vault, st.hero_id, 2u);
    CHECK(inq_eternal_vault_hero_loot_seq(&vault, st.hero_id) == 2u);
    st.loot_seq = 0u;
    w->npc_count = 3u;
    for (size_t i = 0u; i < w->npc_count; ++i) {
        w->npcs[i] = (struct inq_world_npc){
            .hostile = true, .level = 10, .map_index = SIZE_MAX,
            .hp = 100, .max_hp = 100
        };
    }
    bool just_fell = false, vdirty = true;
    CHECK(inq_eternal_world_sync_tick(w, &st, &vault, &rt, &just_fell, &vdirty));
    for (size_t i = 0u; i < w->npc_count; ++i) {
        w->npcs[i].dead = true;
        w->npcs[i].hp = 0;
        CHECK(inq_eternal_world_sync_tick(w, &st, &vault, &rt, &just_fell, &vdirty));
        CHECK(st.loot_seq == i + 1u);
        size_t occupied = 0u;
        for (size_t slot = 0u; slot < INQ_ETERNAL_STASH_CAP; ++slot)
            occupied += vault.stash_occupied[slot] ? 1u : 0u;
        CHECK(occupied == (i == 2u ? 1u : 0u));
        CHECK(vdirty == (i == 2u));
    }
    free(w->script_flags);
    free(w);
    return 0;
}

static int test_full_stash_drop_skipping(void)
{
    struct inq_world *w = calloc(1u, sizeof *w);
    struct inq_eternal_vault vault;
    struct inq_eternal_state st;
    struct inq_eternal_runtime rt = { 0 };
    struct inq_eternal_item item = { .base_id = "Blade", .display_name = "Test blade" };
    CHECK(w);
    init_eternal_test_world(w);
    inq_eternal_vault_init(&vault);
    inq_eternal_state_init(&st, 42u, INQ_ETERNAL_PENITENT, 1u, false, 0u, "Tester");
    for (size_t slot = 0u; slot < INQ_ETERNAL_STASH_CAP; ++slot) {
        CHECK(inq_eternal_stash_deposit(&vault,
            (uint8_t)(slot / INQ_ETERNAL_STASH_PAGE_SLOTS),
            slot % INQ_ETERNAL_STASH_PAGE_SLOTS, &item));
    }
    vault.grail_mask = 0u;
    w->npc_count = 2u;
    for (size_t i = 0u; i < w->npc_count; ++i) {
        w->npcs[i] = (struct inq_world_npc){
            .hostile = true, .level = 10, .map_index = SIZE_MAX,
            .hp = 100, .max_hp = 100
        };
    }
    bool just_fell = false, vdirty = true;
    CHECK(inq_eternal_world_sync_tick(w, &st, &vault, &rt, &just_fell, &vdirty));
    uint64_t seq = st.loot_seq;
    w->npcs[0].dead = true;
    w->npcs[0].hp = 0;
    CHECK(inq_eternal_world_sync_tick(w, &st, &vault, &rt, &just_fell, &vdirty));
    CHECK(st.loot_seq == seq && vault.grail_mask == 0u && !vdirty);
    bool warned = false;
    for (size_t i = 0u; i < w->log_count; ++i)
        warned = warned || strstr(w->log_lines[i], "Eternal stash full") != NULL;
    CHECK(warned);
    CHECK(inq_eternal_stash_withdraw(&vault, 0u, 0u, &item));
    CHECK(!vault.stash_occupied[0]);
    w->npcs[1].dead = true;
    w->npcs[1].hp = 0;
    CHECK(inq_eternal_world_sync_tick(w, &st, &vault, &rt, &just_fell, &vdirty));
    CHECK(st.loot_seq == seq + 1u && vdirty && vault.stash_occupied[0]);
    for (size_t slot = 0u; slot < INQ_ETERNAL_STASH_CAP; ++slot)
        CHECK(vault.stash_occupied[slot]);
    free(w->script_flags);
    free(w);
    return 0;
}

int main(void)
{
    CHECK(test_tiers_resists_and_scaling() == 0);
    CHECK(test_warrant_claim_once() == 0);
    CHECK(test_heresy_warrants_and_catacombs() == 0);
    CHECK(test_loot_sets_seals_cube_and_ubers() == 0);
    CHECK(test_vault_grail_commands_iron_and_codecs() == 0);
    CHECK(test_d013_classic_save_isolation() == 0);
    CHECK(test_uber_trial_bitmask_selection() == 0);
    CHECK(test_world_state_save_roundtrip() == 0);
    CHECK(test_world_scaling_commands_save_and_permadeath() == 0);
    CHECK(test_durable_iron_inquisitor_lock() == 0);
    CHECK(test_loot_watermark_anti_duplication() == 0);
    CHECK(test_full_stash_drop_skipping() == 0);
    return 0;
}
