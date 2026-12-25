/* SPDX-License-Identifier: GPL-3.0-or-later */
#if defined(__linux__)
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#endif

#include "sim/world_save_io.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__linux__)
#include <errno.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

#include "core/core.h"

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "%s:%d: %s failed\n", __FILE__, __LINE__, #expr); \
        goto cleanup; \
    } \
} while (0)

enum {
    VIEW_W = 800, VIEW_H = 600,
    PATH_COUNT = 2, INVENTORY_COUNT = 1, LOG_COUNT = 2,
    HEADER_BYTES = 32, VERSION_OFFSET = 4, MODE_OFFSET = 8, FLAGS_OFFSET = 12,
    PAYLOAD_OFFSET = 16, HASH_OFFSET = 24,
    PLAYER_CLASS_OFFSET = HEADER_BYTES + 8,
    PADDING_OFFSET = HEADER_BYTES + 10, LABEL_OFFSET = HEADER_BYTES + 12,
    PLAYER_X_Q16_OFFSET = HEADER_BYTES + 152,
    PLAYER_DIR_OFFSET = HEADER_BYTES + 168, MOVING_OFFSET = PLAYER_DIR_OFFSET + 1,
    MAX_HP_OFFSET = HEADER_BYTES + 204, LEVEL_OFFSET = HEADER_BYTES + 264,
    PORTRAIT_INDEX_OFFSET = HEADER_BYTES + 316,
    DIFFICULTY_OFFSET = HEADER_BYTES + 317,
    PLAYER_NAME_OFFSET = HEADER_BYTES + 320,
    PREFIX_BYTES_V1 = 320,
    PREFIX_BYTES = 352,
    PROJS_OFFSET = HEADER_BYTES + PREFIX_BYTES + INQ_EQUIP_COUNT * 64
        + 8 + PATH_COUNT * 8 + 4 + INVENTORY_COUNT * 119
        + 4 + LOG_COUNT * INQ_WORLD_LOG_LINE_MAX,
    PROJ_VX_Q16_OFFSET = PROJS_OFFSET + 1 + 48 + 4 + 8 * 4 + 2 * 8,
    /* The fixture has one active projectile in addition to the per-slot bools. */
    SCRIPT_COUNT_OFFSET = PROJS_OFFSET + INQ_WORLD_MAX_PROJS + 136,
    /* One script flag, one level delta, two quests, and one note. */
    NPC_COUNT_OFFSET = SCRIPT_COUNT_OFFSET + (4 + 100) + (4 + 76) + (4 + 2 * 65) + (4 + 64),
    NPC_ATTACK_MIN_OFFSET = NPC_COUNT_OFFSET + 4 + 226
};

static const struct inq_save_meta slot = {
    .mode = INQ_SAVE_MODE_CLASSIC, .saved_unix_sec = INT64_C(1796200000),
    .player_class = 1u, .lang = INQ_LANG_CZ, .label = "HillbrandtSlot"
};

static bool meta_matches_slot(const struct inq_save_meta *meta,
                              const struct inq_save_meta *expected, const struct inq_world *w)
{
    return meta->mode == expected->mode && meta->saved_unix_sec == expected->saved_unix_sec &&
           meta->player_class == expected->player_class && meta->lang == expected->lang &&
           strcmp(meta->label, expected->label) == 0 &&
           strcmp(meta->level_name, w->level_name) == 0 && meta->level == w->level &&
           meta->hp == w->hp && meta->max_hp == w->max_hp && meta->gold == w->gold &&
           meta->tick == w->tick;
}

static bool meta_matches(const struct inq_save_meta *meta, const struct inq_world *w)
{
    return meta_matches_slot(meta, &slot, w);
}

static bool populate_world(struct inq_world *w)
{
    strcpy(w->level_name, "testarea");
    w->player_class = (enum inq_player_class)slot.player_class;
    w->portrait_index = 2u;
    w->difficulty = 2u;
    strcpy(w->player_name, "Aldric");
    w->player_x = 120;
    w->player_y = 240;
    w->player_x_q16 = 120 * INT64_C(65536) + 32;
    w->player_y_q16 = 240 * INT64_C(65536) + 64;
    w->player_dir = 3u;
    w->player_moving = w->has_target = true;
    w->target_x = 400;
    w->target_y = 500;
    w->move_dir_x = 1;
    w->move_dir_y = -1;
    w->path_count = PATH_COUNT;
    w->path_index = 1u;
    w->path[0] = (struct inq_world_point){200, 300};
    w->path[1] = (struct inq_world_point){400, 500};
    w->pending_kind = INQ_INTERACT_NPC;
    w->pending_index = w->active_npc_index = 0;
    w->anim_frame = 2u;
    w->anim_elapsed_ms = 31u;

    w->npc_count = 2u;
    w->npcs[0] = (struct inq_world_npc){
        .id = "guard", .vis_name = "Guard", .map_index = 0u, .chr_index = -1,
        .x = 310, .y = 420, .x_q16 = 310 * INT64_C(65536),
        .y_q16 = 420 * INT64_C(65536), .dir = 5u, .moving = true,
        .wp_index = 2u, .wait_ticks = 7u, .level = 2, .hp = 16, .max_hp = 25,
        .attack_min = 3, .attack_max = 7, .min_money = 2, .max_money = 5
    };
    w->npcs[1] = (struct inq_world_npc){
        .id = "raider", .map_index = 1u, .chr_index = -1, .max_hp = 12,
        .dead = true, .combat_state = INQ_NPC_DEAD
    };

    w->script_flags = calloc(1u, sizeof *w->script_flags);
    w->level_deltas = calloc(1u, sizeof *w->level_deltas);
    w->quests = calloc(2u, sizeof *w->quests);
    w->notes = calloc(1u, sizeof *w->notes);
    if (!w->script_flags || !w->level_deltas || !w->quests || !w->notes)
        return false;

    w->script_flag_count = w->script_flag_cap = 1u;
    w->script_flags[0] = (struct inq_world_script_var){
        .scope = "testarea", .name = "gate_seen", .value = -3
    };
    w->level_delta_count = w->level_delta_cap = 1u;
    w->level_deltas[0] = (struct inq_world_level_delta){
        .level_name = "testarea", .kind = 4u, .map_index = 1u, .val = 1u
    };
    w->quest_count = w->quest_cap = 2u;
    w->quests[0] = (struct inq_world_quest){.id = "Q1", .state = 1u}; /* ACTIVE */
    w->quests[1] = (struct inq_world_quest){.id = "Q2", .state = 2u}; /* DONE */
    w->note_count = w->note_cap = 1u;
    strcpy(w->notes[0].id, "N1");

    inq_world_combat_reset_player(w);
    w->hp = 77;
    w->max_hp = 100;
    w->stamina = 65;
    w->max_stamina = 90;
    w->mana = 42;
    w->max_mana = 70;
    w->gold = 44;
    w->exp = 150;
    w->reputation = 12;
    w->level = 3;
    w->stat_points = 2;
    w->str = 16;
    w->intel = 15;
    w->journal_tab = 1u;
    w->journal_detail_scroll = 3;
    w->hotbar_slot = 4u;
    w->selected_spell = 7u;
    w->tick = 99u;
    struct inq_rng rng;
    inq_rng_seed_stream(&rng, 42u, INQ_RNG_COMBAT);
    (void)inq_rng_next_u64(&rng);
    w->combat_rng = rng.state;
    w->projs[0] = (struct inq_world_projectile){
        .active = true, .proj_name = "morath-megafireball", .spell_slot = 7u,
        .x = 136, .y = 240, .vx = 16, .target_x = 300, .target_y = 240,
        .x_q16 = 136 * INT64_C(65536), .y_q16 = 240 * INT64_C(65536),
        .vx_q16 = 16 * INT64_C(65536), .max_range = 240u, .damage = 40,
        .dist_traveled = 16u, .dist_traveled_q16 = 16 * UINT64_C(65536)
    };
    inq_world_push_log(w, "Gate reached");
    inq_world_push_log(w, "Relic found");
    inq_world_update_camera(w, VIEW_W, VIEW_H);
    return inq_world_add_inventory(w, "Relic01", "Ancient Relic", 2u);
}

static void put_le(uint8_t *dst, uint64_t value, size_t width)
{
    for (size_t i = 0; i < width; ++i) {
        dst[i] = (uint8_t)value;
        value >>= 8;
    }
}

static void refresh_hash(uint8_t *buf, size_t len)
{
    struct inq_hash64 hash;
    inq_hash64_init(&hash);
    inq_hash64_bytes(&hash, buf, HASH_OFFSET);
    inq_hash64_bytes(&hash, buf + HEADER_BYTES, len - HEADER_BYTES);
    put_le(buf + HASH_OFFSET, inq_hash64_finish(&hash), 8u);
}

static bool encodes_identically(const struct inq_world_save *save,
                                const struct inq_save_meta *meta,
                                const uint8_t *original, size_t len)
{
    uint8_t *encoded = NULL;
    size_t encoded_len = 0u;
    bool ok = inq_world_save_encode(save, meta, &encoded, &encoded_len) &&
              encoded_len == len && memcmp(encoded, original, len) == 0;
    free(encoded);
    return ok;
}

static bool rejects_corruption(const uint8_t *original, size_t len,
                               struct inq_world_save *save, struct inq_save_meta *meta)
{
    static const struct {
        const char *name;
        size_t offset, width;
        uint64_t value;
        bool rehash;
    } cases[] = {
        {"magic", 0u, 1u, 'X', false},
        {"version", VERSION_OFFSET, 4u, INQ_SAVE_FORMAT_VERSION + 1u, false},
        {"flags", FLAGS_OFFSET, 4u, 1u, false},
        {"padding", PADDING_OFFSET, 1u, 1u, true},
        {"wrong mode", 0u, 0u, 0u, false},
        {"mode bit flip", MODE_OFFSET, 1u, INQ_SAVE_MODE_ETERNAL, false},
        {"payload bit flip", HEADER_BYTES, 1u, 0u, false},
        {"truncation", 0u, 0u, 0u, false},
        {"trailing byte", 0u, 0u, 0u, false},
        {"record count", SCRIPT_COUNT_OFFSET, 4u, INQ_WORLD_SAVE_MAX_RECORDS + 1u, true},
        {"player_moving", MOVING_OFFSET, 1u, 2u, true},
        {"unterminated label", LABEL_OFFSET, 64u, 0u, true},
        {"player_dir", PLAYER_DIR_OFFSET, 1u, 8u, true},
        {"max_hp", MAX_HP_OFFSET, 4u, 0xffffffffu, true},
        {"level", LEVEL_OFFSET, 4u, 0u, true},
        {"player_x_q16", PLAYER_X_Q16_OFFSET, 8u, (uint64_t)INT64_MAX, true},
        {"projectile vx_q16", PROJ_VX_Q16_OFFSET, 8u, (uint64_t)(1024 * INT64_C(65536)), true},
        {"NPC attack range", NPC_ATTACK_MIN_OFFSET, 4u, 8u, true},
        {"portrait_index", PORTRAIT_INDEX_OFFSET, 1u, 4u, true},
        {"difficulty", DIFFICULTY_OFFSET, 1u, 3u, true},
        {"unterminated player_name", PLAYER_NAME_OFFSET, 32u, 0u, true},
        {"mismatched class projectile", PLAYER_CLASS_OFFSET, 1u, INQ_CLASS_PALADIN, true},
        {"malformed utf8 player_name", PLAYER_NAME_OFFSET, 3u, 0u, true}
    };
    enum {
        WRONG_MODE = 4, MODE_FLIP, BIT_FLIP, TRUNCATED, TRAILING,
        UNTERMINATED_LABEL = 11, UNTERMINATED_PLAYER_NAME = 20, MALFORMED_UTF8_PLAYER_NAME = 22
    };
    bool ok = false;
    uint8_t *buf = malloc(len + 1u);
    if (!buf)
        return false;
    /* Check the fixture bytes at the offsets used for field mutations. */
    uint8_t player_x_q16[8], proj_vx_q16[8];
    put_le(player_x_q16, 120 * UINT64_C(65536) + 32, sizeof player_x_q16);
    put_le(proj_vx_q16, 16 * UINT64_C(65536), sizeof proj_vx_q16);
    if (len < NPC_ATTACK_MIN_OFFSET + 8u ||
        memcmp(original + SCRIPT_COUNT_OFFSET, "\1\0\0\0", 4u) != 0 ||
        memcmp(original + NPC_COUNT_OFFSET, "\2\0\0\0", 4u) != 0 ||
        memcmp(original + NPC_ATTACK_MIN_OFFSET, "\3\0\0\0\7\0\0\0", 8u) != 0 ||
        original[PLAYER_DIR_OFFSET] != 3u || original[MOVING_OFFSET] != 1u ||
        memcmp(original + MAX_HP_OFFSET, "\x64\0\0\0", 4u) != 0 ||
        memcmp(original + LEVEL_OFFSET, "\3\0\0\0", 4u) != 0 ||
        memcmp(original + PLAYER_X_Q16_OFFSET, player_x_q16, sizeof player_x_q16) != 0 ||
        original[PROJS_OFFSET] != 1u ||
        memcmp(original + PROJ_VX_Q16_OFFSET, proj_vx_q16, sizeof proj_vx_q16) != 0) {
        fprintf(stderr, "Unexpected synthetic save wire layout\n");
        goto cleanup;
    }

    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        size_t input_len = len;
        enum inq_save_mode mode = (i == WRONG_MODE || i == MODE_FLIP)
            ? INQ_SAVE_MODE_ETERNAL : INQ_SAVE_MODE_CLASSIC;
        const struct inq_world_script_var *flags = save->script_flags;
        const struct inq_world_level_delta *deltas = save->level_deltas;
        const struct inq_world_quest *quests = save->quests;
        const struct inq_world_note *notes = save->notes;
        const struct inq_world_npc *npcs = save->npcs;
        memcpy(buf, original, len);
        switch (i) {
        case WRONG_MODE: break;
        case BIT_FLIP: buf[HEADER_BYTES] ^= 1u; break;
        case TRUNCATED: --input_len; break;
        case TRAILING: buf[input_len++] = 0u; break;
        case UNTERMINATED_LABEL: memset(buf + LABEL_OFFSET, 'X', cases[i].width); break;
        case UNTERMINATED_PLAYER_NAME: memset(buf + PLAYER_NAME_OFFSET, 'X', cases[i].width); break;
        case MALFORMED_UTF8_PLAYER_NAME:
            memcpy(buf + PLAYER_NAME_OFFSET, "\xc3\x28", 3u);
            memset(buf + PLAYER_NAME_OFFSET + 3u, 0, 29u);
            break;
        default: put_le(buf + cases[i].offset, cases[i].value, cases[i].width); break;
        }
        if (cases[i].rehash)
            refresh_hash(buf, input_len);
        if (inq_world_save_decode(buf, input_len, mode, save, meta)) {
            fprintf(stderr, "Accepted corrupt save (%s)\n", cases[i].name);
            goto cleanup;
        }
        if (save->script_flags != flags || save->level_deltas != deltas ||
            save->quests != quests || save->notes != notes || save->npcs != npcs ||
            !encodes_identically(save, meta, original, len)) {
            fprintf(stderr, "Failed decode modified the existing save (%s)\n", cases[i].name);
            goto cleanup;
        }
    }
    ok = true;

cleanup:
    free(buf);
    return ok;
}

static bool rejects_invalid_npc_ranges(const struct inq_world_save *save)
{
    struct inq_world_npc npcs[2];
    if (save->npc_count != sizeof npcs / sizeof npcs[0])
        return false;
    memcpy(npcs, save->npcs, sizeof npcs);
    struct inq_world_save invalid = *save;
    invalid.npcs = npcs;
    static const char *const cases[] = {
        "reversed attack range", "reversed money range", "excessive max_money"
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        npcs[0] = save->npcs[0];
        switch (i) {
        case 0: npcs[0].attack_min = npcs[0].attack_max + 1; break;
        case 1: npcs[0].min_money = npcs[0].max_money + 1; break;
        case 2: npcs[0].max_money = INT32_MAX; break;
        }
        uint8_t *buf = NULL;
        size_t len = 0u;
        bool encoded = inq_world_save_encode(&invalid, &slot, &buf, &len);
        free(buf);
        if (encoded) {
            fprintf(stderr, "Encoded invalid NPC (%s)\n", cases[i]);
            return false;
        }
    }
    return true;
}

static bool build_v1_from_v2(const uint8_t *v2_buf, size_t v2_len,
                             uint8_t **out_buf, size_t *out_len)
{
    if (!v2_buf || !out_buf || !out_len || v2_len < HEADER_BYTES + PREFIX_BYTES + 10u * 64u)
        return false;
    const size_t trailer = 1u + 3u * 2u * (64u + 4u + 4u) + 5u * 64u + INVENTORY_COUNT * 2u;
    if (v2_len < HEADER_BYTES + PREFIX_BYTES + 10u * 64u + trailer)
        return false;
    size_t tail_len = v2_len - (HEADER_BYTES + PREFIX_BYTES + 10u * 64u) - trailer;
    size_t v1_len = HEADER_BYTES + PREFIX_BYTES_V1 + 9u * 64u + tail_len;
    uint8_t *v1_buf = malloc(v1_len);
    if (!v1_buf)
        return false;
    memcpy(v1_buf, v2_buf, PORTRAIT_INDEX_OFFSET);
    memset(v1_buf + PORTRAIT_INDEX_OFFSET, 0, 4u);
    memcpy(v1_buf + HEADER_BYTES + PREFIX_BYTES_V1,
           v2_buf + HEADER_BYTES + PREFIX_BYTES, 9u * 64u);
    memcpy(v1_buf + HEADER_BYTES + PREFIX_BYTES_V1 + 9u * 64u,
           v2_buf + HEADER_BYTES + PREFIX_BYTES + 10u * 64u, tail_len);
    put_le(v1_buf + VERSION_OFFSET, 1u, 4u);
    put_le(v1_buf + PAYLOAD_OFFSET, v1_len - HEADER_BYTES, 8u);
    refresh_hash(v1_buf, v1_len);
    *out_buf = v1_buf;
    *out_len = v1_len;
    return true;
}

static int test_memory_codec(void)
{
    int result = 1;
    struct inq_world *source = calloc(1u, sizeof *source);
    struct inq_world *restored = calloc(1u, sizeof *restored);
    struct inq_world *step_w = calloc(1u, sizeof *step_w);
    struct inq_world_save save = {0}, decoded = {0}, v1_dec = {0};
    struct inq_world_save step_snap = {0};
    struct inq_save_meta meta = {0}, v1_meta = {0};
    uint8_t *buf = NULL, *v1_buf = NULL;
    uint8_t *pal_buf = NULL, *v2_migrated = NULL;
    size_t len = 0u, v1_len = 0u;
    size_t pal_len = 0u, v2_len = 0u;
    char err[96] = {0};

    CHECK(source && restored && step_w);
    CHECK(populate_world(source));
    const uint64_t digest = inq_world_digest(source);
    /* A world without a VFS must already have the snapshot's level name. */
    strcpy(restored->level_name, source->level_name);

    CHECK(inq_world_save_capture(source, &save));
    strcpy(save.equip[INQ_EQUIP_RING2], "SecondRing");
    strcpy(save.equip[INQ_EQUIP_WEAPON], "Sword");
    strcpy(save.equip[INQ_EQUIP_SHIELD], "Shield");
    save.active_weapon_set = 2u;
    for (size_t i = 0; i < 3u; ++i)
        for (size_t j = 0; j < 2u; ++j) {
            snprintf(save.weapon_set_equip[i][j], 64u, "set%zuhand%zu", i, j);
            save.weapon_set_dur[i][j] = (int32_t)(i * 2u + j + 1u);
            save.weapon_set_max_dur[i][j] = 20;
        }
    for (size_t i = 0; i < 5u; ++i)
        snprintf(save.quick_belt[i], 64u, "belt%zu", i);
    save.inventory[0].bag_x = 7;
    save.inventory[0].bag_y = 10;
    CHECK(inq_world_save_encode(&save, &slot, &buf, &len));
    CHECK(rejects_invalid_npc_ranges(&save));
    CHECK(inq_world_save_decode(buf, len, slot.mode, &decoded, &meta));
    CHECK(strcmp(decoded.equip[INQ_EQUIP_RING2], "SecondRing") == 0);
    CHECK(decoded.active_weapon_set == 2u &&
          memcmp(decoded.weapon_set_equip, save.weapon_set_equip, sizeof save.weapon_set_equip) == 0 &&
          memcmp(decoded.weapon_set_dur, save.weapon_set_dur, sizeof save.weapon_set_dur) == 0 &&
          memcmp(decoded.weapon_set_max_dur, save.weapon_set_max_dur, sizeof save.weapon_set_max_dur) == 0 &&
          memcmp(decoded.quick_belt, save.quick_belt, sizeof save.quick_belt) == 0 &&
          decoded.inventory[0].bag_x == 7 && decoded.inventory[0].bag_y == 10);
    {
        const size_t trailer = 1u + 3u * 2u * (64u + 4u + 4u) + 5u * 64u + save.inventory_count * 2u;
        size_t v3_len = len - trailer;
        uint8_t *v3 = malloc(v3_len);
        CHECK(v3);
        memcpy(v3, buf, v3_len);
        put_le(v3 + VERSION_OFFSET, 3u, 4u);
        put_le(v3 + PAYLOAD_OFFSET, v3_len - HEADER_BYTES, 8u);
        refresh_hash(v3, v3_len);
        bool ok = inq_world_save_decode(v3, v3_len, slot.mode, &v1_dec, &v1_meta);
        free(v3);
        CHECK(ok && v1_dec.active_weapon_set == 0u);
        CHECK(strcmp(v1_dec.weapon_set_equip[0][0], v1_dec.equip[INQ_EQUIP_WEAPON]) == 0 &&
              strcmp(v1_dec.weapon_set_equip[0][1], v1_dec.equip[INQ_EQUIP_SHIELD]) == 0);
        for (size_t i = 0; i < 5u; ++i)
            CHECK(v1_dec.quick_belt[i][0] == '\0');
        CHECK(v1_dec.inventory[0].bag_x == -1 && v1_dec.inventory[0].bag_y == -1);
        inq_world_save_free(&v1_dec);
        const size_t ring2_offset = HEADER_BYTES + PREFIX_BYTES + 9u * 64u;
        uint8_t *legacy = malloc(v3_len - 64u);
        CHECK(legacy);
        memcpy(legacy, buf, ring2_offset);
        memcpy(legacy + ring2_offset, buf + ring2_offset + 64u, v3_len - ring2_offset - 64u);
        put_le(legacy + VERSION_OFFSET, 2u, 4u);
        put_le(legacy + PAYLOAD_OFFSET, v3_len - 64u - HEADER_BYTES, 8u);
        refresh_hash(legacy, v3_len - 64u);
        ok = inq_world_save_decode(legacy, v3_len - 64u, slot.mode, &v1_dec, &v1_meta);
        free(legacy);
        CHECK(ok && v1_dec.equip[INQ_EQUIP_RING2][0] == '\0');
        inq_world_save_free(&v1_dec);
    }
    memcpy(save.equip, source->equip, sizeof save.equip);
    save.active_weapon_set = source->active_weapon_set;
    memcpy(save.weapon_set_equip, source->weapon_set_equip, sizeof save.weapon_set_equip);
    memcpy(save.weapon_set_dur, source->weapon_set_dur, sizeof save.weapon_set_dur);
    memcpy(save.weapon_set_max_dur, source->weapon_set_max_dur, sizeof save.weapon_set_max_dur);
    memcpy(save.quick_belt, source->quick_belt, sizeof save.quick_belt);
    save.inventory[0].bag_x = source->inventory[0].bag_x;
    save.inventory[0].bag_y = source->inventory[0].bag_y;
    save.equip[INQ_EQUIP_RING2][0] = '\0';
    free(buf);
    buf = NULL;
    CHECK(inq_world_save_encode(&save, &slot, &buf, &len));
    CHECK(inq_world_save_decode(buf, len, slot.mode, &decoded, &meta));
    CHECK(meta_matches(&meta, source));
    CHECK(inq_world_save_restore(restored, &decoded, VIEW_W, VIEW_H));
    CHECK(inq_world_digest(restored) == digest);
    CHECK(restored->player_class == source->player_class && restored->portrait_index == 2u &&
          restored->difficulty == 2u && strcmp(restored->player_name, "Aldric") == 0);
    CHECK(restored->log_count == source->log_count);
    for (size_t i = 0; i < source->log_count; ++i)
        CHECK(strcmp(restored->log_lines[i], source->log_lines[i]) == 0);
    CHECK(rejects_corruption(buf, len, &decoded, &meta));
    struct inq_world_save pal_save = save;
    pal_save.player_class = INQ_CLASS_PALADIN;
    strcpy(pal_save.projs[0].proj_name, "fireball");
    struct inq_save_meta pal_slot = slot;
    pal_slot.player_class = INQ_CLASS_PALADIN;
    CHECK(inq_world_save_encode(&pal_save, &pal_slot, &pal_buf, &pal_len));
    CHECK(build_v1_from_v2(pal_buf, pal_len, &v1_buf, &v1_len));
    v1_buf[PLAYER_CLASS_OFFSET] = INQ_CLASS_PRIEST;
    refresh_hash(v1_buf, v1_len);
    CHECK(inq_world_save_decode(v1_buf, v1_len, slot.mode, &v1_dec, &v1_meta));
    CHECK(meta_matches_slot(&v1_meta, &pal_slot, source));
    CHECK(v1_dec.player_class == INQ_CLASS_PALADIN && v1_meta.player_class == INQ_CLASS_PALADIN);
    CHECK(v1_dec.portrait_index == 0u && v1_dec.difficulty == 1u && v1_dec.player_name[0] == '\0');
    CHECK(inq_world_save_restore(restored, &v1_dec, VIEW_W, VIEW_H));
    CHECK(restored->player_class == INQ_CLASS_PALADIN && restored->portrait_index == 0u &&
          restored->difficulty == 1u && strcmp(restored->player_name, "Paladin") == 0);
    CHECK(inq_world_save_encode(&v1_dec, &v1_meta, &v2_migrated, &v2_len));
    v1_buf[PLAYER_CLASS_OFFSET] = 3u;
    refresh_hash(v1_buf, v1_len);
    CHECK(!inq_world_save_decode(v1_buf, v1_len, slot.mode, &v1_dec, &v1_meta));
    v1_buf[PLAYER_CLASS_OFFSET] = INQ_CLASS_PRIEST;
    v1_buf[PORTRAIT_INDEX_OFFSET] = 1u;
    refresh_hash(v1_buf, v1_len);
    CHECK(!inq_world_save_decode(v1_buf, v1_len, slot.mode, &v1_dec, &v1_meta));
    v1_buf[PORTRAIT_INDEX_OFFSET] = 0u;
    put_le(v1_buf + VERSION_OFFSET, 0u, 4u);
    refresh_hash(v1_buf, v1_len);
    CHECK(!inq_world_save_decode(v1_buf, v1_len, slot.mode, &v1_dec, &v1_meta));
#if defined(__linux__) && defined(O_PATH)
    CHECK(!inq_world_save_read_file("/dev/null", slot.mode, &decoded, &meta));
    CHECK(!inq_world_save_read_meta("/dev/null", &meta));
    CHECK(!inq_world_save_check_path(".inqs.lock", slot.mode, slot.player_class, err, sizeof err));
#else
    CHECK(!inq_world_save_disk_supported());
    const char *path = "unsupported.inqs";
    CHECK(inq_world_save_write_file(path, &save, &slot) == INQ_SAVE_WRITE_FAILED);
    CHECK(!inq_world_save_check_path(path, slot.mode, slot.player_class, err, sizeof err));
    CHECK(strcmp(err, "disk save I/O requires Linux with O_PATH") == 0);
    CHECK(!inq_world_save_read_file(path, slot.mode, &decoded, &meta));
    CHECK(!inq_world_save_read_private_file(path, slot.mode, &decoded, &meta));
    CHECK(!inq_world_save_read_meta(path, &meta));
#endif

    free(buf);
    buf = NULL;
    struct inq_save_meta eternal_slot = slot;
    eternal_slot.mode = INQ_SAVE_MODE_ETERNAL;
    CHECK(inq_world_save_encode(&save, &eternal_slot, &buf, &len));
    CHECK(inq_world_save_decode(buf, len, eternal_slot.mode, &decoded, &meta));
    CHECK(meta.mode == eternal_slot.mode);

    free(buf);
    buf = NULL;
    CHECK(inq_world_save_encode(&save, NULL, &buf, &len));
    CHECK(inq_world_save_decode(buf, len, INQ_SAVE_MODE_CLASSIC, &decoded, NULL));
    CHECK(inq_world_save_restore(restored, &decoded, VIEW_W, VIEW_H));
    CHECK(inq_world_digest(restored) == digest);

    free(buf);
    buf = NULL;
    inq_world_save_free(&save);
    source->move_dir_x = 32767;
    source->move_dir_y = -32768;
    source->exp = -250;
    source->gold = INT32_MAX;
    source->reputation = -2000000;
    source->tick = UINT64_MAX;
    CHECK(inq_world_save_capture(source, &save));
    CHECK(inq_world_save_encode(&save, &slot, &buf, &len));
    CHECK(inq_world_save_decode(buf, len, slot.mode, &decoded, NULL));
    CHECK(inq_world_save_restore(restored, &decoded, VIEW_W, VIEW_H));
    CHECK(restored->move_dir_x == 32767 && restored->move_dir_y == -32768);
    CHECK(restored->exp == -250 && restored->gold == INT32_MAX &&
          restored->reputation == -2000000);
    CHECK(restored->tick == UINT64_MAX);

    strcpy(step_w->level_name, "hillbrandt");
    step_w->player_class = (enum inq_player_class)slot.player_class;
    step_w->difficulty = 1u;
    step_w->level = 1;
    step_w->pending_index = -1;
    step_w->active_npc_index = -1;
    step_w->tick = UINT64_MAX;
    inq_world_step(step_w, VIEW_W, VIEW_H);
    CHECK(step_w->tick == 0u);
    const uint64_t wrapped_digest = inq_world_digest(step_w);
    CHECK(inq_world_save_capture(step_w, &step_snap));

    free(buf);
    buf = NULL;
    CHECK(inq_world_save_encode(&step_snap, &slot, &buf, &len));
    CHECK(inq_world_save_decode(buf, len, slot.mode, &decoded, &meta));
    CHECK(meta.tick == 0u);
    CHECK(inq_world_save_restore(step_w, &decoded, VIEW_W, VIEW_H));
    CHECK(step_w->tick == 0u);
    CHECK(inq_world_digest(step_w) == wrapped_digest);

    free(buf);
    buf = NULL;
    struct inq_save_meta wrong_cls = slot;
    wrong_cls.player_class = INQ_CLASS_PALADIN;
    CHECK(!inq_world_save_encode(&save, &wrong_cls, &buf, &len));
    struct inq_world_save invalid = save;
    invalid.player_class = INQ_CLASS_COUNT;
    CHECK(!inq_world_save_encode(&invalid, &slot, &buf, &len));
    invalid = save;
    invalid.portrait_index = 4u;
    CHECK(!inq_world_save_encode(&invalid, &slot, &buf, &len));
    invalid = save;
    invalid.difficulty = 3u;
    CHECK(!inq_world_save_encode(&invalid, &slot, &buf, &len));
    invalid = save;
    memset(invalid.player_name, 'X', sizeof invalid.player_name);
    CHECK(!inq_world_save_encode(&invalid, &slot, &buf, &len));
    strcpy(invalid.player_name, "bad\xc3\x28");
    CHECK(!inq_world_save_encode(&invalid, &slot, &buf, &len));
    strcpy(invalid.player_name, "bad\n");
    CHECK(!inq_world_save_encode(&invalid, &slot, &buf, &len));
    invalid = save;
    strcpy(invalid.projs[0].proj_name, "fireball");
    CHECK(!inq_world_save_encode(&invalid, &slot, &buf, &len));
    invalid = save;
    invalid.move_dir_x = 32768;
    CHECK(!inq_world_save_encode(&invalid, &slot, &buf, &len));
    invalid = save;
    invalid.move_dir_y = -32769;
    CHECK(!inq_world_save_encode(&invalid, &slot, &buf, &len));
    invalid = save;
    invalid.gold = -1;
    CHECK(!inq_world_save_encode(&invalid, &slot, &buf, &len));
    invalid = save;
    invalid.script_flags = NULL;
    CHECK(!inq_world_save_encode(&invalid, &slot, &buf, &len));
    invalid = save;
    invalid.pending_kind = INQ_INTERACT_OBJECT;
    invalid.pending_index = (int32_t)INQ_FMT_MAP_MAX_RECORDS;
    CHECK(!inq_world_save_encode(&invalid, &slot, &buf, &len));
    invalid.pending_kind = INQ_INTERACT_ITEM;
    CHECK(!inq_world_save_encode(&invalid, &slot, &buf, &len));
    invalid.pending_kind = INQ_INTERACT_NONE;
    invalid.pending_index = 0;
    CHECK(!inq_world_save_encode(&invalid, &slot, &buf, &len));

    CHECK(save.inventory_count > 0u);
    invalid = save;
    invalid.inventory[0].count = 0u;
    CHECK(!inq_world_save_encode(&invalid, &slot, &buf, &len));
    invalid = save;
    invalid.inventory[0].item_id[0] = '\0';
    CHECK(!inq_world_save_encode(&invalid, &slot, &buf, &len));

    struct inq_world_quest quests[] = {
        {.id = "Q1", .state = 1u},
        {.id = "q1", .state = 2u},
    };
    invalid = save;
    invalid.quests = quests;
    invalid.quest_count = 2u;
    CHECK(!inq_world_save_encode(&invalid, &slot, &buf, &len));
    quests[0].id[0] = '\0';
    invalid.quest_count = 1u;
    CHECK(!inq_world_save_encode(&invalid, &slot, &buf, &len));

    struct inq_world_note notes[] = {{.id = "N1"}, {.id = "n1"}};
    invalid = save;
    invalid.notes = notes;
    invalid.note_count = 2u;
    CHECK(!inq_world_save_encode(&invalid, &slot, &buf, &len));

    struct inq_world_script_var flags[] = {
        {.scope = "testarea", .name = "gate_seen", .value = 1},
        {.scope = "TESTAREA", .name = "GATE_SEEN", .value = 2},
    };
    invalid = save;
    invalid.script_flags = flags;
    invalid.script_flag_count = 2u;
    CHECK(!inq_world_save_encode(&invalid, &slot, &buf, &len));

    struct inq_world_level_delta duplicate_deltas[] = {
        {.level_name = "testarea", .kind = 4u, .map_index = 1u, .val = 1u},
        {.level_name = "TESTAREA", .kind = 4u, .map_index = 1u, .val = 2u},
    };
    invalid = save;
    invalid.level_deltas = duplicate_deltas;
    invalid.level_delta_count = 2u;
    CHECK(!inq_world_save_encode(&invalid, &slot, &buf, &len));

    invalid = save;
    invalid.inventory[0] = (struct inq_world_inv_item){.item_id = "Relic01", .count = 1u};
    invalid.inventory[1] = (struct inq_world_inv_item){.item_id = "relic01", .count = 1u};
    invalid.inventory_count = 2u;
    CHECK(!inq_world_save_encode(&invalid, &slot, &buf, &len));

    const char *const invalid_level_names[] = {
        "", ".", "..", "../hillbrandt", "sub/hillbrandt", "a\\b",
        "bad\nname", "bad\x7f"
    };
    invalid = save;
    for (size_t i = 0; i < sizeof invalid_level_names / sizeof invalid_level_names[0]; ++i) {
        strcpy(invalid.level_name, invalid_level_names[i]);
        CHECK(!inq_world_save_encode(&invalid, &slot, &buf, &len));
    }

    const char *const safe_level_names[] = {
        "hill.brandt", "hill brandt", "act1..2", "hrad_\xc4\x8d" "esk\xc3\xbd"
    };
    CHECK(save.level_delta_count == 1u);
    struct inq_world_save safe = save;
    struct inq_world_level_delta safe_delta = save.level_deltas[0];
    safe.level_deltas = &safe_delta;
    for (size_t i = 0; i < sizeof safe_level_names / sizeof safe_level_names[0]; ++i) {
        uint8_t *safe_buf = NULL;
        size_t safe_len = 0u;
        struct inq_world_save safe_dec = {0};
        struct inq_save_meta safe_meta = {0};
        strcpy(safe.level_name, safe_level_names[i]);
        strcpy(safe_delta.level_name, safe_level_names[i]);
        bool round_trip = inq_world_save_encode(&safe, &slot, &safe_buf, &safe_len) &&
                          inq_world_save_decode(safe_buf, safe_len, slot.mode, &safe_dec, &safe_meta) &&
                          strcmp(safe_dec.level_name, safe_level_names[i]) == 0 &&
                          strcmp(safe_meta.level_name, safe_level_names[i]) == 0 &&
                          safe_dec.level_delta_count == 1u &&
                          strcmp(safe_dec.level_deltas[0].level_name, safe_level_names[i]) == 0;
        free(safe_buf);
        inq_world_save_free(&safe_dec);
        CHECK(round_trip);
    }

    struct inq_world_npc npcs[2];
    CHECK(save.npc_count == sizeof npcs / sizeof npcs[0]);
    memcpy(npcs, save.npcs, sizeof npcs);
    npcs[0].map_index = INQ_FMT_MAP_MAX_RECORDS;
    invalid = save;
    invalid.npcs = npcs;
    CHECK(!inq_world_save_encode(&invalid, &slot, &buf, &len));
    npcs[0].map_index = save.npcs[0].map_index;
    npcs[0].wp_index = INQ_FMT_MAP_MAX_TOTAL_SUBRECORDS;
    CHECK(!inq_world_save_encode(&invalid, &slot, &buf, &len));
    npcs[0].wp_index = SIZE_MAX;
    CHECK(!inq_world_save_encode(&invalid, &slot, &buf, &len));
    npcs[0].wp_index = save.npcs[0].wp_index;
    npcs[1].map_index = npcs[0].map_index;
    CHECK(!inq_world_save_encode(&invalid, &slot, &buf, &len));
    npcs[1].map_index = save.npcs[1].map_index;
    npcs[1].dead = false;
    npcs[1].combat_state = npcs[0].combat_state;
    npcs[1].hp = npcs[1].max_hp;
    CHECK(!inq_world_save_encode(&invalid, &slot, &buf, &len));

    struct inq_world_level_delta level_deltas[1];
    CHECK(save.level_delta_count == sizeof level_deltas / sizeof level_deltas[0]);
    memcpy(level_deltas, save.level_deltas, sizeof level_deltas);
    level_deltas[0].map_index = INQ_FMT_MAP_MAX_RECORDS;
    invalid = save;
    invalid.level_deltas = level_deltas;
    CHECK(!inq_world_save_encode(&invalid, &slot, &buf, &len));
    level_deltas[0].map_index = save.level_deltas[0].map_index;
    strcpy(level_deltas[0].level_name, "../evil");
    CHECK(!inq_world_save_encode(&invalid, &slot, &buf, &len));
    level_deltas[0] = save.level_deltas[0];
    level_deltas[0].kind = 1u;
    CHECK(!inq_world_save_encode(&invalid, &slot, &buf, &len));
#if defined(__linux__) && defined(O_PATH)
    CHECK(!inq_world_save_check_path("", slot.mode, slot.player_class, err, sizeof err));
    CHECK(!inq_world_save_check_path("/", slot.mode, slot.player_class, err, sizeof err));
    CHECK(!inq_world_save_check_path(".", slot.mode, slot.player_class, err, sizeof err));
    CHECK(!inq_world_save_check_path("..", slot.mode, slot.player_class, err, sizeof err));
    CHECK(!inq_world_save_check_path(".inqs.tmp.deadbeef", slot.mode, slot.player_class, err, sizeof err));
    CHECK(!inq_world_save_check_path(".INQS.LOCK", slot.mode, slot.player_class, err, sizeof err));
    CHECK(!inq_world_save_check_path(".INQS.TMP.DEADBEEF", slot.mode, slot.player_class, err, sizeof err));
    CHECK(!inq_world_save_check_path(".inqs.tmp", slot.mode, slot.player_class, err, sizeof err));
    CHECK(!inq_world_save_check_path(".INQS.TMP", slot.mode, slot.player_class, err, sizeof err));
    CHECK(inq_world_save_write_file(".INQS.TMP", &save, &slot) == INQ_SAVE_WRITE_FAILED);
#endif
    result = 0;

cleanup:
    free(buf);
    free(v1_buf);
    free(pal_buf);
    free(v2_migrated);
    inq_world_save_free(&v1_dec);
    inq_world_save_free(&step_snap);
    inq_world_save_free(&decoded);
    inq_world_save_free(&save);
    inq_world_destroy(step_w);
    inq_world_destroy(restored);
    inq_world_destroy(source);
    free(step_w);
    free(restored);
    free(source);
    return result;
}

#if defined(__linux__) && defined(O_PATH)
static char *join_path(const char *dir, const char *name);

static bool procfs_fd_accessible(const char *dir)
{
    int dir_fd;
    do {
        dir_fd = open(dir, O_PATH | O_DIRECTORY | O_CLOEXEC);
    } while (dir_fd < 0 && errno == EINTR);
    if (dir_fd < 0)
        return false;

    bool accessible = false;
    struct stat dir_stat;
    char fd_path[64];
    if (fstat(dir_fd, &dir_stat) == 0) {
        int len = snprintf(fd_path, sizeof fd_path, "/proc/self/fd/%d", dir_fd);
        if (len > 0 && (size_t)len < sizeof fd_path) {
            int proc_fd;
            do {
                proc_fd = open(fd_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
            } while (proc_fd < 0 && errno == EINTR);
            if (proc_fd >= 0) {
                struct stat proc_stat;
                accessible = fstat(proc_fd, &proc_stat) == 0 &&
                             dir_stat.st_dev == proc_stat.st_dev &&
                             dir_stat.st_ino == proc_stat.st_ino;
                (void)close(proc_fd);
            }
        }
    }
    (void)close(dir_fd);
    return accessible;
}

static int test_synthetic(const char *dir, const char *path, const char *sym_path)
{
    int result = 1;
    int lock_fd = -1;
    int saved_cwd_fd = open(".", O_PATH | O_DIRECTORY | O_CLOEXEC);
    enum syn_clean { SYN_CLEAN_NONE, SYN_CLEAN_UNLINK, SYN_CLEAN_RMDIR };
    enum syn_id {
        SYN_SUB_DIR,
        SYN_PRIV_DIR,
        SYN_PRIV_SAVE,
        SYN_PRIV_LOCK,
        SYN_WORLD_DIR,
        SYN_WORLD_PRIV_DIR,
        SYN_WORLD_SAVE,
        SYN_WORLD_LOCK,
        SYN_SHARED_DIR,
        SYN_SHARED_SAVE,
        SYN_RO_DIR,
        SYN_RO_SAVE,
        SYN_RO_LOCK,
        SYN_UM_DIR,
        SYN_UM_SAVE,
        SYN_UM_LOCK,
        SYN_HARDLINK,
        SYN_STAGING,
        SYN_NEW_SAVE,
        SYN_LOCK,
        SYN_FIFO,
        SYN_PREFIX,
        SYN_OTHER,
        SYN_GARBAGE,
        SYN_ETERNAL,
        SYN_RESERVED_TMP,
        SYN_UPPER_LOCK,
        SYN_UPPER_TMP,
        SYN_UPPER_STAGING,
        SYN_SYM_PARENT,
        SYN_DIR_SLASH,
        SYN_SYM_SAVE,
        SYN_DOTDOT_SAVE,
        SYN_V1_COMPAT,
        SYN_CROSS_CLASS,
        SYN_COUNT
    };
    static const struct {
        const char *rel;
        enum syn_clean clean;
    } syn_spec[SYN_COUNT] = {
        [SYN_SUB_DIR] = { "sub", SYN_CLEAN_RMDIR },
        [SYN_PRIV_DIR] = { "sub/priv", SYN_CLEAN_RMDIR },
        [SYN_PRIV_SAVE] = { "sub/priv/ok.inqs", SYN_CLEAN_UNLINK },
        [SYN_PRIV_LOCK] = { "sub/priv/.inqs.lock", SYN_CLEAN_UNLINK },
        [SYN_WORLD_DIR] = { "world", SYN_CLEAN_RMDIR },
        [SYN_WORLD_PRIV_DIR] = { "world/priv", SYN_CLEAN_RMDIR },
        [SYN_WORLD_SAVE] = { "world/priv/out.inqs", SYN_CLEAN_UNLINK },
        [SYN_WORLD_LOCK] = { "world/priv/.inqs.lock", SYN_CLEAN_UNLINK },
        [SYN_SHARED_DIR] = { "shared", SYN_CLEAN_RMDIR },
        [SYN_SHARED_SAVE] = { "shared/out.inqs", SYN_CLEAN_UNLINK },
        [SYN_RO_DIR] = { "ro", SYN_CLEAN_RMDIR },
        [SYN_RO_SAVE] = { "ro/save.inqs", SYN_CLEAN_UNLINK },
        [SYN_RO_LOCK] = { "ro/.inqs.lock", SYN_CLEAN_UNLINK },
        [SYN_UM_DIR] = { "um", SYN_CLEAN_RMDIR },
        [SYN_UM_SAVE] = { "um/save.inqs", SYN_CLEAN_UNLINK },
        [SYN_UM_LOCK] = { "um/.inqs.lock", SYN_CLEAN_UNLINK },
        [SYN_HARDLINK] = { "hardlink.inqs", SYN_CLEAN_UNLINK },
        [SYN_STAGING] = { ".inqs.tmp", SYN_CLEAN_UNLINK },
        [SYN_NEW_SAVE] = { "fresh-blocked.inqs", SYN_CLEAN_UNLINK },
        [SYN_LOCK] = { ".inqs.lock", SYN_CLEAN_UNLINK },
        [SYN_FIFO] = { "synthetic.fifo", SYN_CLEAN_UNLINK },
        [SYN_PREFIX] = { "prefix-only.inqs", SYN_CLEAN_UNLINK },
        [SYN_OTHER] = { "other.txt", SYN_CLEAN_UNLINK },
        [SYN_GARBAGE] = { "garbage.inqs", SYN_CLEAN_UNLINK },
        [SYN_ETERNAL] = { "eternal.inqs", SYN_CLEAN_UNLINK },
        [SYN_RESERVED_TMP] = { ".inqs.tmp.deadbeef", SYN_CLEAN_UNLINK },
        [SYN_UPPER_LOCK] = { ".INQS.LOCK", SYN_CLEAN_UNLINK },
        [SYN_UPPER_TMP] = { ".INQS.TMP.DEADBEEF", SYN_CLEAN_UNLINK },
        [SYN_UPPER_STAGING] = { ".INQS.TMP", SYN_CLEAN_UNLINK },
        [SYN_SYM_PARENT] = { "sym_parent", SYN_CLEAN_UNLINK },
        [SYN_DIR_SLASH] = { "", SYN_CLEAN_NONE },
        [SYN_SYM_SAVE] = { "sym_parent/priv/ok.inqs", SYN_CLEAN_NONE },
        [SYN_DOTDOT_SAVE] = { "sub/../sub/priv/ok.inqs", SYN_CLEAN_NONE },
        [SYN_V1_COMPAT] = { "v1-compat.inqs", SYN_CLEAN_UNLINK },
        [SYN_CROSS_CLASS] = { "cross-class.inqs", SYN_CLEAN_UNLINK },
    };
    char *paths[SYN_COUNT] = {0};
    struct inq_world *source = calloc(1u, sizeof *source);
    struct inq_world *restored = calloc(1u, sizeof *restored);
    struct inq_world_save save = {0}, decoded = {0}, disk = {0};
    struct inq_save_meta meta = {0};
    uint8_t *buf = NULL, *v1_buf = NULL;
    uint8_t *pal_buf = NULL;
    size_t len = 0u, v1_len = 0u;
    size_t pal_len = 0u;
    char err[96] = {0};

    CHECK(saved_cwd_fd >= 0);
    for (size_t i = 0u; i < SYN_COUNT; ++i) {
        paths[i] = join_path(dir, syn_spec[i].rel);
        CHECK(paths[i]);
    }
    CHECK(source && restored);

    const char *sub_dir = paths[SYN_SUB_DIR];
    const char *priv_dir = paths[SYN_PRIV_DIR];
    const char *priv_save = paths[SYN_PRIV_SAVE];
    const char *world_dir = paths[SYN_WORLD_DIR];
    const char *world_priv_dir = paths[SYN_WORLD_PRIV_DIR];
    const char *world_save = paths[SYN_WORLD_SAVE];
    const char *shared_dir = paths[SYN_SHARED_DIR];
    const char *shared_save = paths[SYN_SHARED_SAVE];
    const char *ro_dir = paths[SYN_RO_DIR];
    const char *ro_save = paths[SYN_RO_SAVE];
    const char *um_dir = paths[SYN_UM_DIR];
    const char *um_save = paths[SYN_UM_SAVE];
    const char *um_lock = paths[SYN_UM_LOCK];
    const char *hardlink_path = paths[SYN_HARDLINK];
    const char *staging_path = paths[SYN_STAGING];
    const char *new_save_path = paths[SYN_NEW_SAVE];
    const char *lock_path = paths[SYN_LOCK];
    const char *fifo_path = paths[SYN_FIFO];
    const char *prefix_path = paths[SYN_PREFIX];
    const char *other_path = paths[SYN_OTHER];
    const char *garbage_path = paths[SYN_GARBAGE];
    const char *eternal_path = paths[SYN_ETERNAL];
    const char *reserved_tmp = paths[SYN_RESERVED_TMP];
    const char *upper_lock = paths[SYN_UPPER_LOCK];
    const char *upper_tmp = paths[SYN_UPPER_TMP];
    const char *upper_staging = paths[SYN_UPPER_STAGING];
    const char *sym_parent = paths[SYN_SYM_PARENT];
    const char *dir_slash = paths[SYN_DIR_SLASH];
    const char *sym_save = paths[SYN_SYM_SAVE];
    const char *dotdot_save = paths[SYN_DOTDOT_SAVE];

    CHECK(populate_world(source));
    const uint64_t digest = inq_world_digest(source);
    /* A world without a VFS must already have the snapshot's level name. */
    strcpy(restored->level_name, source->level_name);

    CHECK(inq_world_save_capture(source, &save));
    CHECK(inq_world_save_encode(&save, &slot, &buf, &len));

    CHECK(mkdir(sub_dir, 0700) == 0);
    CHECK(chmod(sub_dir, 0700) == 0);
    CHECK(mkdir(priv_dir, 0700) == 0);
    CHECK(chmod(priv_dir, 0700) == 0);
    CHECK(inq_world_save_read_private_file_status(priv_save, slot.mode, NULL, NULL)
          == INQ_SAVE_READ_MISSING);
    CHECK(inq_world_save_check_path(priv_save, slot.mode, slot.player_class, err, sizeof err));
    CHECK(inq_world_save_write_file(priv_save, &save, &slot) == INQ_SAVE_WRITE_OK);
    CHECK(inq_world_save_read_private_file_status(priv_save, slot.mode, NULL, &meta)
          == INQ_SAVE_READ_OK);
    CHECK(meta.mode == slot.mode && meta.saved_unix_sec == slot.saved_unix_sec &&
          meta.player_class == slot.player_class);
    CHECK(inq_world_save_read_private_file(priv_save, slot.mode, &disk, &meta));
    inq_world_save_free(&disk);

    CHECK(symlink("sub", sym_parent) == 0);
    CHECK(!inq_world_save_check_path(sym_save, slot.mode, slot.player_class, err, sizeof err));
    CHECK(inq_world_save_write_file(sym_save, &save, &slot) == INQ_SAVE_WRITE_FAILED);
    CHECK(!inq_world_save_read_private_file(sym_save, slot.mode, &disk, &meta));

    CHECK(!inq_world_save_check_path(dotdot_save, slot.mode, slot.player_class, err, sizeof err));
    CHECK(inq_world_save_write_file(dotdot_save, &save, &slot) == INQ_SAVE_WRITE_FAILED);
    CHECK(!inq_world_save_read_private_file(dotdot_save, slot.mode, &disk, &meta));

    CHECK(mkdir(world_dir, 0777) == 0);
    CHECK(chmod(world_dir, 0777) == 0);
    CHECK(mkdir(world_priv_dir, 0700) == 0);
    CHECK(chmod(world_priv_dir, 0700) == 0);
    CHECK(!inq_world_save_check_path(world_save, slot.mode, slot.player_class, err, sizeof err));
    CHECK(inq_world_save_write_file(world_save, &save, &slot) == INQ_SAVE_WRITE_FAILED);
    CHECK(chmod(world_dir, 0770) == 0);
    CHECK(!inq_world_save_check_path(world_save, slot.mode, slot.player_class, err, sizeof err));
    CHECK(inq_world_save_write_file(world_save, &save, &slot) == INQ_SAVE_WRITE_FAILED);
    CHECK(chmod(world_dir, 01770) == 0);
    CHECK(inq_world_save_check_path(world_save, slot.mode, slot.player_class, err, sizeof err));
    CHECK(chdir(priv_dir) == 0);
    CHECK(inq_world_save_check_path("ok.inqs", slot.mode, slot.player_class, err, sizeof err));
    CHECK(inq_world_save_read_private_file("ok.inqs", slot.mode, &disk, &meta));
    CHECK(chmod(world_dir, 0777) == 0);
    CHECK(chdir(world_priv_dir) == 0);
    CHECK(!inq_world_save_check_path("out.inqs", slot.mode, slot.player_class, err, sizeof err));
    CHECK(inq_world_save_write_file("out.inqs", &save, &slot) == INQ_SAVE_WRITE_FAILED);
    CHECK(fchdir(saved_cwd_fd) == 0);

    CHECK(inq_world_save_write_file(reserved_tmp, &save, &slot) == INQ_SAVE_WRITE_FAILED);
    CHECK(inq_world_save_write_file(lock_path, &save, &slot) == INQ_SAVE_WRITE_FAILED);
    CHECK(!inq_world_save_check_path(upper_lock, slot.mode, slot.player_class, err, sizeof err));
    CHECK(!inq_world_save_check_path(upper_tmp, slot.mode, slot.player_class, err, sizeof err));
    CHECK(!inq_world_save_check_path(upper_staging, slot.mode, slot.player_class, err, sizeof err));
    CHECK(inq_world_save_write_file(upper_lock, &save, &slot) == INQ_SAVE_WRITE_FAILED);
    CHECK(inq_world_save_write_file(upper_tmp, &save, &slot) == INQ_SAVE_WRITE_FAILED);
    CHECK(inq_world_save_write_file(upper_staging, &save, &slot) == INQ_SAVE_WRITE_FAILED);
    CHECK(mkdir(shared_dir, 0700) == 0);
    CHECK(chmod(shared_dir, 0755) == 0);
    CHECK(inq_world_save_write_file(shared_save, &save, &slot) == INQ_SAVE_WRITE_FAILED);
    CHECK(!inq_world_save_check_path(shared_save, slot.mode, slot.player_class, err, sizeof err) && err[0]);
    FILE *shared_file = fopen(shared_save, "wb");
    CHECK(shared_file);
    size_t shared_written = fwrite(buf, 1u, len, shared_file);
    int shared_close = fclose(shared_file);
    CHECK(shared_written == len && shared_close == 0);
    CHECK(inq_world_save_read_file(shared_save, slot.mode, &disk, &meta));
    CHECK(!inq_world_save_read_private_file(shared_save, slot.mode, &disk, &meta));
    struct stat st;

    CHECK(mkdir(ro_dir, 0700) == 0);
    CHECK(chmod(ro_dir, 0700) == 0);
    CHECK(inq_world_save_write_file(ro_save, &save, &slot) == INQ_SAVE_WRITE_OK);
    CHECK(chmod(ro_dir, 0500) == 0);
    CHECK(!inq_world_save_read_private_file(ro_save, slot.mode, &disk, &meta));
    CHECK(!inq_world_save_check_path(ro_save, slot.mode, slot.player_class, err, sizeof err));
    CHECK(inq_world_save_write_file(ro_save, &save, &slot) == INQ_SAVE_WRITE_FAILED);

    CHECK(mkdir(um_dir, 0700) == 0);
    CHECK(chmod(um_dir, 0700) == 0);
    mode_t old_umask = umask(0777);
    enum inq_save_write_status um_status = inq_world_save_write_file(um_save, &save, &slot);
    enum inq_save_write_status um_second_status = inq_world_save_write_file(um_save, &save, &slot);
    (void)umask(old_umask);
    CHECK(um_status == INQ_SAVE_WRITE_OK);
    CHECK(um_second_status == INQ_SAVE_WRITE_OK);
    CHECK(lstat(um_save, &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0777) == 0600);
    CHECK(lstat(um_lock, &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0777) == 0600);
    CHECK(unlink(um_save) == 0);
    CHECK(unlink(um_lock) == 0);
    CHECK(rmdir(um_dir) == 0);

    CHECK(inq_world_save_check_path(path, slot.mode, slot.player_class, err, sizeof err));
    struct inq_save_file_id id1 = { .valid = true };
    CHECK(inq_world_save_write_file_ex(path, &save, &slot, false, NULL, &id1) == INQ_SAVE_WRITE_OK);
    CHECK(!id1.valid);
    int32_t first_gold = save.gold;
    save.gold = first_gold == 0 ? 1 : 0;
    CHECK(inq_world_save_write_file_ex(path, &save, &slot, false, NULL, &id1)
          == INQ_SAVE_WRITE_EXISTS);
    CHECK(id1.valid);
    struct inq_save_file_id tmp_id = id1;
    const struct inq_save_file_id zero_id = {0};
    CHECK(inq_world_save_write_file_ex(path, &save, &slot, false, &id1, &tmp_id)
          == INQ_SAVE_WRITE_FAILED);
    CHECK(!tmp_id.valid);
    tmp_id = id1;
    CHECK(inq_world_save_write_file_ex(path, &save, &slot, true, &zero_id, &tmp_id)
          == INQ_SAVE_WRITE_FAILED);
    CHECK(!tmp_id.valid);
    CHECK(inq_world_save_read_private_file(path, slot.mode, &disk, &meta));
    CHECK(disk.gold == first_gold);
    struct inq_save_file_id id = id1;
    CHECK(inq_world_save_write_file_ex(path, &save, &slot, true, &id, &id) == INQ_SAVE_WRITE_OK);
    CHECK(!id.valid);
    CHECK(inq_world_save_read_private_file(path, slot.mode, &disk, &meta));
    CHECK(disk.gold == save.gold);
    save.gold = first_gold;
    struct inq_save_file_id id2 = {0};
    CHECK(inq_world_save_write_file_ex(path, &save, &slot, true, &id1, &id2)
          == INQ_SAVE_WRITE_EXISTS);
    CHECK(id2.valid);
    CHECK(inq_world_save_read_private_file(path, slot.mode, &disk, &meta));
    CHECK(disk.gold == (first_gold == 0 ? 1 : 0));
    struct inq_save_file_id stale_id = id1;
    CHECK(inq_world_save_write_file_ex(path, &save, &slot, true, &stale_id, &stale_id)
          == INQ_SAVE_WRITE_EXISTS);
    CHECK(stale_id.valid);
    CHECK(inq_world_save_write_file_ex(path, &save, &slot, true, &stale_id, &stale_id)
          == INQ_SAVE_WRITE_OK);
    CHECK(inq_world_save_read_private_file(path, slot.mode, &disk, &meta));
    CHECK(disk.gold == first_gold);
    CHECK(inq_world_save_check_path(path, slot.mode, slot.player_class, err, sizeof err));
    CHECK(lstat(path, &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0777) == 0600);
    CHECK(chmod(path, 0644) == 0);
    CHECK(!inq_world_save_read_private_file(path, slot.mode, &disk, &meta));
    CHECK(!inq_world_save_check_path(path, slot.mode, slot.player_class, err, sizeof err));
    CHECK(inq_world_save_write_file(path, &save, &slot) == INQ_SAVE_WRITE_FAILED);
    CHECK(chmod(path, 0600) == 0);

    CHECK(link(path, hardlink_path) == 0);
    CHECK(!inq_world_save_read_private_file(path, slot.mode, &disk, &meta));
    CHECK(!inq_world_save_check_path(path, slot.mode, slot.player_class, err, sizeof err));
    CHECK(inq_world_save_write_file(path, &save, &slot) == INQ_SAVE_WRITE_FAILED);
    CHECK(unlink(hardlink_path) == 0);
    CHECK(inq_world_save_read_private_file(path, slot.mode, &disk, &meta));

    CHECK(link(path, staging_path) == 0);
    CHECK(inq_world_save_check_path(path, slot.mode, slot.player_class, err, sizeof err));
    CHECK(lstat(staging_path, &st) == 0);
    CHECK(inq_world_save_read_private_file(path, slot.mode, &disk, &meta));
    CHECK(inq_world_save_write_file(path, &save, &slot) == INQ_SAVE_WRITE_OK);
    CHECK(lstat(staging_path, &st) != 0 && errno == ENOENT);
    CHECK(lstat(path, &st) == 0 && st.st_nlink == 1);

    static const char other_contents[] = "not-a-save-file\n";
    FILE *other_file = fopen(other_path, "wb");
    CHECK(other_file);
    size_t other_written = fwrite(other_contents, 1u, sizeof other_contents - 1u, other_file);
    int other_close = fclose(other_file);
    CHECK(other_written == sizeof other_contents - 1u && other_close == 0);
    CHECK(chmod(other_path, 0600) == 0);

    static const char stale_contents[] = "INQSpartial-temp";
    FILE *stale_file = fopen(staging_path, "wb");
    CHECK(stale_file);
    size_t stale_written = fwrite(stale_contents, 1u, sizeof stale_contents - 1u, stale_file);
    CHECK(fclose(stale_file) == 0 && stale_written == sizeof stale_contents - 1u);
    CHECK(chmod(staging_path, 0600) == 0);

    CHECK(inq_world_save_write_file(other_path, &save, &slot) == INQ_SAVE_WRITE_FAILED);
    CHECK(lstat(staging_path, &st) == 0);
    CHECK(inq_world_save_write_file(path, &save, &slot) == INQ_SAVE_WRITE_OK);
    CHECK(lstat(staging_path, &st) != 0 && errno == ENOENT);

    CHECK(lstat(lock_path, &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0777) == 0600);
    CHECK(chmod(lock_path, 0000) == 0);
    CHECK(inq_world_save_check_path(path, slot.mode, slot.player_class, err, sizeof err));
    CHECK(lstat(lock_path, &st) == 0 && (st.st_mode & 0777) == 0000);
    CHECK(inq_world_save_write_file(path, &save, &slot) == INQ_SAVE_WRITE_OK);
    CHECK(lstat(lock_path, &st) == 0 && (st.st_mode & 0777) == 0600);

    FILE *blocked_file = fopen(staging_path, "wb");
    CHECK(blocked_file);
    int blocked_written = fputc('x', blocked_file);
    CHECK(fclose(blocked_file) == 0 && blocked_written == 'x');
    CHECK(chmod(staging_path, 0644) == 0);
    CHECK(!inq_world_save_check_path(new_save_path, slot.mode, slot.player_class, err, sizeof err));
    CHECK(inq_world_save_write_file(new_save_path, &save, &slot) == INQ_SAVE_WRITE_FAILED);
    CHECK(lstat(new_save_path, &st) != 0 && errno == ENOENT);
    CHECK(unlink(staging_path) == 0);

    CHECK(chmod(lock_path, 0644) == 0);
    CHECK(!inq_world_save_check_path(path, slot.mode, slot.player_class, err, sizeof err) && err[0]);
    CHECK(inq_world_save_write_file(path, &save, &slot) == INQ_SAVE_WRITE_FAILED);
    CHECK(inq_world_save_read_private_file_status(path, slot.mode, NULL, NULL) == INQ_SAVE_READ_OK);
    CHECK(!inq_world_save_check_path_ex(path, slot.mode, false, slot.player_class, err, sizeof err)
          && err[0] && strstr(err, "lock") != NULL);
    CHECK(chmod(lock_path, 0600) == 0);
    CHECK(inq_world_save_check_path(path, slot.mode, slot.player_class, err, sizeof err));
    CHECK(inq_world_save_write_file(path, &save, &slot) == INQ_SAVE_WRITE_OK);
    lock_fd = open(lock_path, O_RDWR | O_NOFOLLOW | O_CLOEXEC);
    CHECK(lock_fd >= 0);
    CHECK(flock(lock_fd, LOCK_EX | LOCK_NB) == 0);
    CHECK(inq_world_save_check_path(path, slot.mode, slot.player_class, err, sizeof err));
    CHECK(inq_world_save_write_file(path, &save, &slot) == INQ_SAVE_WRITE_FAILED);
    int lock_close = close(lock_fd);
    lock_fd = -1;
    CHECK(lock_close == 0);
    CHECK(inq_world_save_write_file(path, &save, &slot) == INQ_SAVE_WRITE_OK);
    CHECK(lstat(path, &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0777) == 0600);
    meta = (struct inq_save_meta){0};
    CHECK(inq_world_save_read_meta(path, &meta));
    CHECK(meta_matches(&meta, source));
    meta = (struct inq_save_meta){0};
    CHECK(inq_world_save_read_file(path, slot.mode, &disk, &meta));
    CHECK(meta_matches(&meta, source));
    CHECK(inq_world_save_read_private_file(path, slot.mode, &disk, &meta));
    CHECK(meta_matches(&meta, source));
    CHECK(inq_world_save_restore(restored, &disk, VIEW_W, VIEW_H));
    CHECK(inq_world_digest(restored) == digest);

    struct inq_world_save invalid = save;
    invalid.script_flags = NULL;
    CHECK(inq_world_save_write_file(path, &invalid, &slot) == INQ_SAVE_WRITE_FAILED);
    inq_world_save_free(&disk);
    CHECK(inq_world_save_read_file(path, slot.mode, &disk, &meta));
    CHECK(meta_matches(&meta, source));
    CHECK(encodes_identically(&disk, &meta, buf, len));

    char other_readback[sizeof other_contents];
    other_file = fopen(other_path, "rb");
    CHECK(other_file);
    size_t other_read = fread(other_readback, 1u, sizeof other_readback, other_file);
    bool other_eof = feof(other_file) && !ferror(other_file);
    other_close = fclose(other_file);
    CHECK(other_read == sizeof other_contents - 1u && other_eof && other_close == 0);
    CHECK(memcmp(other_readback, other_contents, other_read) == 0);

    static const char garbage_contents[] = "INQS0123456789ABCDEF0123456789ABCDEF";
    FILE *garbage_file = fopen(garbage_path, "wb");
    CHECK(garbage_file);
    size_t garbage_written = fwrite(garbage_contents, 1u, sizeof garbage_contents - 1u,
                                    garbage_file);
    int garbage_close = fclose(garbage_file);
    CHECK(garbage_written == sizeof garbage_contents - 1u && garbage_close == 0);
    CHECK(inq_world_save_read_private_file_status(garbage_path, slot.mode, NULL, NULL)
          == INQ_SAVE_READ_FAILED);
    CHECK(inq_world_save_write_file(garbage_path, &save, &slot) == INQ_SAVE_WRITE_FAILED);

    char garbage_readback[sizeof garbage_contents];
    garbage_file = fopen(garbage_path, "rb");
    CHECK(garbage_file);
    size_t garbage_read = fread(garbage_readback, 1u, sizeof garbage_readback, garbage_file);
    bool garbage_eof = feof(garbage_file) && !ferror(garbage_file);
    garbage_close = fclose(garbage_file);
    CHECK(garbage_read == sizeof garbage_contents - 1u && garbage_eof && garbage_close == 0);
    CHECK(memcmp(garbage_readback, garbage_contents, garbage_read) == 0);

    /* Resolve the target from the link's directory, even with relative TMPDIR. */
    const char *target = path[0] == '/' ? path : strrchr(path, '/') + 1;
    CHECK(symlink(target, sym_path) == 0);
    CHECK(inq_world_save_write_file(sym_path, &save, &slot) == INQ_SAVE_WRITE_FAILED);
    CHECK(lstat(sym_path, &st) == 0 && S_ISLNK(st.st_mode));
    CHECK(!inq_world_save_read_file(sym_path, slot.mode, &disk, &meta));
    CHECK(!inq_world_save_read_meta(sym_path, &meta));

    CHECK(mkfifo(fifo_path, 0600) == 0);
    CHECK(inq_world_save_write_file(fifo_path, &save, &slot) == INQ_SAVE_WRITE_FAILED);
    CHECK(lstat(fifo_path, &st) == 0 && S_ISFIFO(st.st_mode));
    CHECK(!inq_world_save_read_file(fifo_path, slot.mode, &disk, &meta));
    CHECK(!inq_world_save_read_meta(fifo_path, &meta));

    uint8_t prefix_only[HEADER_BYTES + PREFIX_BYTES];
    CHECK(len >= sizeof prefix_only);
    memcpy(prefix_only, buf, sizeof prefix_only);
    put_le(prefix_only + PAYLOAD_OFFSET, PREFIX_BYTES, 8u);
    refresh_hash(prefix_only, sizeof prefix_only);
    FILE *prefix_file = fopen(prefix_path, "wb");
    CHECK(prefix_file);
    size_t written = fwrite(prefix_only, 1u, sizeof prefix_only, prefix_file);
    int close_result = fclose(prefix_file);
    CHECK(written == sizeof prefix_only && close_result == 0);
    CHECK(!inq_world_save_read_meta(prefix_path, &meta));
    CHECK(!inq_world_save_read_file(prefix_path, slot.mode, &disk, &meta));
    CHECK(!inq_world_save_check_path(prefix_path, slot.mode, slot.player_class, err, sizeof err));
    CHECK(inq_world_save_write_file(prefix_path, &save, &slot) == INQ_SAVE_WRITE_FAILED);

    struct inq_save_meta paladin_slot = slot;
    paladin_slot.player_class = INQ_CLASS_PALADIN;
    struct inq_world_save paladin_save = save;
    paladin_save.player_class = INQ_CLASS_PALADIN;
    strcpy(paladin_save.projs[0].proj_name, "fireball");
    CHECK(inq_world_save_encode(&paladin_save, &paladin_slot, &pal_buf, &pal_len));
    CHECK(build_v1_from_v2(pal_buf, pal_len, &v1_buf, &v1_len));
    v1_buf[PLAYER_CLASS_OFFSET] = INQ_CLASS_PRIEST;
    refresh_hash(v1_buf, v1_len);
    const char *v1_path = paths[SYN_V1_COMPAT];
    FILE *v1_file = fopen(v1_path, "wb");
    CHECK(v1_file);
    size_t v1_written = fwrite(v1_buf, 1u, v1_len, v1_file);
    int v1_close = fclose(v1_file);
    CHECK(v1_written == v1_len && v1_close == 0);
    CHECK(chmod(v1_path, 0600) == 0);
    CHECK(inq_world_save_read_meta(v1_path, &meta));
    CHECK(meta_matches_slot(&meta, &paladin_slot, source));
    CHECK(inq_world_save_read_file(v1_path, slot.mode, &disk, &meta));
    CHECK(disk.player_class == INQ_CLASS_PALADIN && disk.player_name[0] == '\0' &&
          disk.difficulty == 1u && disk.portrait_index == 0u);
    CHECK(inq_world_save_check_path(v1_path, slot.mode, INQ_CLASS_PALADIN, err, sizeof err));
    CHECK(!inq_world_save_check_path(v1_path, slot.mode, INQ_CLASS_PRIEST, err, sizeof err));
    CHECK(inq_world_save_write_file(v1_path, &paladin_save, &paladin_slot) == INQ_SAVE_WRITE_OK);
    CHECK(inq_world_save_read_file(v1_path, slot.mode, &disk, &meta));
    CHECK(disk.player_class == INQ_CLASS_PALADIN && strcmp(disk.player_name, "Aldric") == 0 &&
          disk.portrait_index == 2u && disk.difficulty == 2u);
    CHECK(encodes_identically(&disk, &meta, pal_buf, pal_len));

    free(buf);
    buf = NULL;
    struct inq_save_meta eternal_slot = slot;
    eternal_slot.mode = INQ_SAVE_MODE_ETERNAL;
    CHECK(inq_world_save_encode(&save, &eternal_slot, &buf, &len));
    CHECK(inq_world_save_write_file(eternal_path, &save, &eternal_slot) == INQ_SAVE_WRITE_OK);
    CHECK(inq_world_save_write_file(eternal_path, &save, &slot) == INQ_SAVE_WRITE_FAILED);
    struct inq_save_file_id out_id = id2;
    CHECK(inq_world_save_write_file_ex(eternal_path, &save, &slot, false, NULL, &out_id)
          == INQ_SAVE_WRITE_FAILED);
    CHECK(!out_id.valid);
    out_id = id2;
    CHECK(inq_world_save_write_file_ex(other_path, &save, &slot, false, NULL, &out_id)
          == INQ_SAVE_WRITE_FAILED);
    CHECK(!out_id.valid);
    err[0] = '\0';
    CHECK(!inq_world_save_check_path(eternal_path, slot.mode, slot.player_class, err, sizeof err) && err[0]);
    CHECK(!inq_world_save_check_path_ex(eternal_path, slot.mode, false, slot.player_class,
                                       err, sizeof err));
    CHECK(!inq_world_save_check_path_ex(other_path, slot.mode, false, slot.player_class,
                                       err, sizeof err));
    CHECK(inq_world_save_read_file(eternal_path, INQ_SAVE_MODE_ETERNAL, &disk, &meta));
    CHECK(encodes_identically(&disk, &meta, buf, len));

    CHECK(inq_world_save_write_file(path, &paladin_save, &paladin_slot) == INQ_SAVE_WRITE_FAILED);
    CHECK(inq_world_save_write_file(path, &paladin_save, NULL) == INQ_SAVE_WRITE_FAILED);
    struct inq_save_file_id diff_id = {0};
    CHECK(inq_world_save_write_file_ex(path, &paladin_save, &paladin_slot, false, NULL, &diff_id)
          == INQ_SAVE_WRITE_EXISTS);
    CHECK(diff_id.valid);
    err[0] = '\0';
    CHECK(!inq_world_save_check_path(path, slot.mode, paladin_slot.player_class, err, sizeof err) && err[0]);
    CHECK(inq_world_save_check_path_ex(path, slot.mode, false, paladin_slot.player_class,
                                      err, sizeof err));
    CHECK(!inq_world_save_check_path(path, slot.mode, 3u, err, sizeof err) && err[0]);
    CHECK(inq_world_save_read_file(path, slot.mode, &disk, &meta) && meta.player_class == slot.player_class);

    const char *cross_class_path = paths[SYN_CROSS_CLASS];
    CHECK(inq_world_save_write_file(cross_class_path, &save, &slot) == INQ_SAVE_WRITE_OK);
    CHECK(inq_world_save_write_file_ex(cross_class_path, &paladin_save, &paladin_slot,
                                      false, NULL, &diff_id) == INQ_SAVE_WRITE_EXISTS);
    CHECK(diff_id.valid);
    CHECK(inq_world_save_write_file_ex(cross_class_path, &paladin_save, &paladin_slot,
                                      true, &diff_id, NULL) == INQ_SAVE_WRITE_OK);
    CHECK(inq_world_save_read_private_file(cross_class_path, slot.mode, &disk, &meta));
    CHECK(meta.player_class == INQ_CLASS_PALADIN);
    CHECK(unlink(cross_class_path) == 0);
    CHECK(inq_world_save_write_file_ex(cross_class_path, &paladin_save, &paladin_slot,
                                      true, &diff_id, NULL) == INQ_SAVE_WRITE_OK);
    CHECK(unlink(cross_class_path) == 0);

    CHECK(inq_world_save_read_file(path, INQ_SAVE_MODE_CLASSIC, &decoded, NULL));
    CHECK(inq_world_save_restore(restored, &decoded, VIEW_W, VIEW_H));
    CHECK(inq_world_digest(restored) == digest);
    CHECK(inq_world_save_write_file(dir_slash, &save, NULL) == INQ_SAVE_WRITE_FAILED);
    CHECK(inq_world_save_write_file("/", &save, NULL) == INQ_SAVE_WRITE_FAILED);
    CHECK(inq_world_save_write_file(".", &save, NULL) == INQ_SAVE_WRITE_FAILED);
    CHECK(inq_world_save_write_file("..", &save, NULL) == INQ_SAVE_WRITE_FAILED);

    struct inq_save_probe_cache cache = {0};
    CHECK(inq_world_save_probe_private_file_cached(new_save_path, slot.mode, &cache)
          == INQ_SAVE_READ_MISSING);
    CHECK(cache.valid && !cache.exists);
    CHECK(inq_world_save_write_file(new_save_path, &save, &slot) == INQ_SAVE_WRITE_OK);
    CHECK(inq_world_save_probe_private_file_cached(new_save_path, slot.mode, &cache)
          == INQ_SAVE_READ_OK);
    CHECK(cache.valid && cache.exists);
    CHECK(inq_world_save_probe_private_file_cached(new_save_path, slot.mode, &cache)
          == INQ_SAVE_READ_OK);

    const uint8_t corrupt_header[HEADER_BYTES] = {0};
    FILE *corrupt_file = fopen(new_save_path, "wb");
    CHECK(corrupt_file);
    size_t corrupt_written = fwrite(corrupt_header, 1u, sizeof corrupt_header, corrupt_file);
    int corrupt_close = fclose(corrupt_file);
    CHECK(corrupt_written == sizeof corrupt_header && corrupt_close == 0);
    CHECK(inq_world_save_probe_private_file_cached(new_save_path, slot.mode, &cache)
          == INQ_SAVE_READ_FAILED);
    CHECK(cache.valid && cache.exists);
    CHECK(unlink(new_save_path) == 0);
    CHECK(inq_world_save_probe_private_file_cached(new_save_path, slot.mode, &cache)
          == INQ_SAVE_READ_MISSING);
    CHECK(cache.valid && !cache.exists);
    result = 0;

cleanup:
    if (saved_cwd_fd >= 0) {
        (void)fchdir(saved_cwd_fd);
        (void)close(saved_cwd_fd);
        saved_cwd_fd = -1;
    }
    if (lock_fd >= 0)
        (void)close(lock_fd);
    if (paths[SYN_RO_DIR])
        (void)chmod(paths[SYN_RO_DIR], 0700);
    if (paths[SYN_WORLD_DIR])
        (void)chmod(paths[SYN_WORLD_DIR], 0700);
    for (size_t i = SYN_COUNT; i-- > 0u;) {
        if (!paths[i])
            continue;
        if (syn_spec[i].clean == SYN_CLEAN_UNLINK)
            (void)unlink(paths[i]);
        else if (syn_spec[i].clean == SYN_CLEAN_RMDIR)
            (void)rmdir(paths[i]);
        free(paths[i]);
        paths[i] = NULL;
    }
    (void)unlink(sym_path);
    (void)unlink(path);
    free(buf);
    free(v1_buf);
    free(pal_buf);
    inq_world_save_free(&disk);
    inq_world_save_free(&decoded);
    inq_world_save_free(&save);
    inq_world_destroy(restored);
    inq_world_destroy(source);
    free(restored);
    free(source);
    return result;
}

static char *join_path(const char *dir, const char *name)
{
    int len = snprintf(NULL, 0, "%s/%s", dir, name);
    if (len < 0)
        return NULL;
    size_t size = (size_t)len + 1u;
    char *path = malloc(size);
    if (path)
        snprintf(path, size, "%s/%s", dir, name);
    return path;
}

static bool dir_supports_rename_noreplace(const char *dir)
{
#if defined(__linux__) && defined(SYS_renameat2)
    /* Each test run owns a separate mkdtemp directory. */
    const char a[] = ".rename-noreplace-probe-a";
    const char b[] = ".rename-noreplace-probe-b";
    int dfd = open(dir, O_RDONLY | O_DIRECTORY);
    if (dfd < 0)
        return false;

    bool supported = false;
    if (mkdirat(dfd, a, 0700) == 0) {
        if (mkdirat(dfd, b, 0700) == 0) {
            long rc = syscall(SYS_renameat2, dfd, a, dfd, b, 1u);
            supported = rc == -1 && errno == EEXIST;
            (void)unlinkat(dfd, b, AT_REMOVEDIR);
        }
        (void)unlinkat(dfd, a, AT_REMOVEDIR);
    }
    (void)close(dfd);
    return supported;
#else
    (void)dir;
    return false;
#endif
}

static int test_save_slots(const char *dir)
{
    enum {
        OUTER, SLOTS, NON_PRIVATE, NO_STRAY, BAD, SYMLINK, LOCK, OLD, MIDDLE, NEW,
        ETERNAL, OTHER, CORRUPT, BULK, BULK_LOCK, BULK_COUNT = 35
    };
    const char *names[] = {
        "slot-parent", "slot-parent/slots", "non-private", "no_stray", "no_stray/../bad",
        "slot-link",
        "slot-parent/slots/.inqs.lock", "slot-parent/slots/a.inqs",
        "slot-parent/slots/b.inqs", "slot-parent/slots/c.INQS",
        "slot-parent/slots/eternal.inqs", "slot-parent/slots/other.dat",
        "slot-parent/slots/corrupt.inqs", "bulk-slots", "bulk-slots/.inqs.lock"
    };
    char *paths[sizeof names / sizeof names[0]] = {0};
    char *bulk_paths[BULK_COUNT + 1u] = {0};
    enum {
        NUMBERED_BAD, NUMBERED_ETERNAL, NUMBERED_PUBLIC, NUMBERED_MAX, NUMBERED_DOTS,
        LONG_NAME, EXPLICIT, ANCESTOR, ANCESTOR_MID, CHILD, UNREADABLE_CHILD
    };
    const struct { const char *rel; bool is_dir; } extra_specs[] = {
        {"save_0001.inqs", false},
        {"save_0002.inqs", false},
        {"SAVE_0003.INQS", false},
        {"save_18446744073709551615.inqs", true},
        {"act1..2.inqs", false},
        {"long_save_name_0123456789_0123456789_0123456789_0123456789_012345.inqs", false},
        {".inqs.dir.explicit.inqs", false},
        {"anc0300", true},
        {"anc0300/mid", true},
        {"anc0300/mid/child", true},
        {"anc0300/unreadable_child", true}
    };
    char *extra_paths[sizeof extra_specs / sizeof extra_specs[0]] = {0};
    char *parity_paths[4] = {0};
    char *hl_paths[4] = {0};
    struct inq_world *source = calloc(1u, sizeof *source);
    struct inq_world_save save = {0};
    struct inq_world_save decoded = {0};
    struct inq_save_meta meta = slot;
    struct inq_save_meta decoded_meta = {0};
    struct inq_save_slot_entry entries[3];
    struct inq_save_slot_entry *allocated = NULL;
    struct inq_save_dir_scan *scan = NULL;
    struct inq_save_slot_entry *scan_entries = NULL;
    struct inq_save_slot_entry *cached_entries = NULL;
    struct inq_save_slot_entry *fresh_alloc = NULL;
    struct inq_save_slot_cache *slot_cache = NULL, *next_cache = NULL;
    struct inq_save_dir_watch *watch = NULL;
    bool restore_child_perm = false;
    uint8_t *encoded_buf = NULL;
    size_t encoded_len = 0u;
    int fd = -1;
    char *bulk_extra[2] = {0};
    struct inq_save_file_id invalid = {0};
    struct inq_save_dir_cache dir_cache = {0};
    struct stat st;
    size_t count = 99u;
    int result = 1;

    for (size_t i = 0u; i < sizeof names / sizeof names[0]; ++i) {
        paths[i] = join_path(dir, names[i]);
        CHECK(paths[i]);
    }

    bool supports_rename_noreplace = dir_supports_rename_noreplace(dir);
    mode_t previous_umask = umask(0777);
    bool ensured = inq_world_save_ensure_dir(paths[SLOTS]);
    (void)umask(previous_umask);
    if (supports_rename_noreplace)
        CHECK(ensured);
    if (!ensured)
        CHECK(inq_world_save_ensure_dir(paths[SLOTS]));
    CHECK(stat(paths[OUTER], &st) == 0 && (st.st_mode & 0777) == 0700);
    CHECK(stat(paths[SLOTS], &st) == 0 && (st.st_mode & 0777) == 0700);
    CHECK(inq_world_save_ensure_dir(paths[SLOTS]));
    uint64_t next_idx = 0u;
    CHECK(inq_world_save_next_slot_index(paths[SLOTS], &next_idx) && next_idx == 1u);
    scan = inq_world_save_scan_begin(paths[SLOTS], slot.mode, NULL, 0u);
    CHECK(scan);
    CHECK(inq_world_save_scan_step(scan, 0u, 0u) == INQ_SAVE_SCAN_DONE);
    CHECK(inq_world_save_scan_next_slot_index(scan, &next_idx) && next_idx == 1u);
    inq_world_save_scan_destroy(scan);
    scan = NULL;

    char unique_names[2][INQ_SAVE_SLOT_NAME_MAX];
    for (size_t i = 0u; i < 2u; ++i) {
        CHECK(inq_world_save_make_unique_slot_name(unique_names[i], sizeof unique_names[i]));
        CHECK(strlen(unique_names[i]) == 27u);
        CHECK(strncmp(unique_names[i], "save_u", 6u) == 0);
        CHECK(strspn(unique_names[i] + 6u, "0123456789abcdef") == 16u);
        CHECK(strcmp(unique_names[i] + 22u, ".inqs") == 0);
    }
    CHECK(strcmp(unique_names[0], unique_names[1]) != 0);
    CHECK(!inq_world_save_ensure_dir(paths[BAD]));
    CHECK(lstat(paths[NO_STRAY], &st) == -1 && errno == ENOENT);
    CHECK(mkdir(paths[NON_PRIVATE], 0700) == 0);
    CHECK(chmod(paths[NON_PRIVATE], 0755) == 0);
    CHECK(!inq_world_save_ensure_dir(paths[NON_PRIVATE]));
    CHECK(symlink(paths[SLOTS], paths[SYMLINK]) == 0);
    CHECK(!inq_world_save_ensure_dir(paths[SYMLINK]));
    CHECK(inq_world_save_list_dir(paths[SLOTS], slot.mode, entries, 3u, &count) && count == 0u);
    CHECK(inq_world_save_list_dir_alloc(paths[SLOTS], slot.mode, &allocated, &count));
    CHECK(allocated == NULL && count == 0u);

    CHECK(source && populate_world(source) && inq_world_save_capture(source, &save));
    /* Backdate the baseline so mutations register even with coarse timestamps. */
    const struct timespec baseline_times[2] = {{0, UTIME_OMIT}, {1, 0}};
    struct inq_save_dir_cache stat_cache = {0};
    CHECK(utimensat(AT_FDCWD, paths[SLOTS], baseline_times, 0) == 0);
    CHECK(inq_world_save_dir_stat_changed(paths[SLOTS], &stat_cache) && stat_cache.valid);
    CHECK(!inq_world_save_dir_stat_changed(paths[SLOTS], &stat_cache));
    CHECK(inq_world_save_dir_changed(paths[SLOTS], &dir_cache) && dir_cache.valid);
    CHECK(!inq_world_save_dir_changed(paths[SLOTS], &dir_cache));
    CHECK(inq_world_save_write_file(paths[OLD], &save, &meta) == INQ_SAVE_WRITE_OK);
    CHECK(inq_world_save_dir_stat_changed(paths[SLOTS], &stat_cache));
    CHECK(!inq_world_save_dir_stat_changed(paths[SLOTS], &stat_cache));
    CHECK(inq_world_save_dir_changed(paths[SLOTS], &dir_cache));
    CHECK(!inq_world_save_dir_changed(paths[SLOTS], &dir_cache));
    const struct inq_save_dir_cache before_stat_change = dir_cache;
    CHECK(before_stat_change.entries_count == 1u);
    CHECK(utimensat(AT_FDCWD, paths[SLOTS], baseline_times, 0) == 0);
    CHECK(inq_world_save_dir_stat_changed(paths[SLOTS], &dir_cache));
    CHECK(dir_cache.entries_count == before_stat_change.entries_count);
    CHECK(dir_cache.entries_sum == before_stat_change.entries_sum);
    CHECK(dir_cache.entries_xor == before_stat_change.entries_xor);
    CHECK(!inq_world_save_dir_changed(paths[SLOTS], &dir_cache));
    ++meta.saved_unix_sec;
    CHECK(inq_world_save_write_file(paths[MIDDLE], &save, &meta) == INQ_SAVE_WRITE_OK);
    ++save.tick;
    CHECK(inq_world_save_write_file(paths[NEW], &save, &meta) == INQ_SAVE_WRITE_OK);
    CHECK(inq_world_save_write_file(paths[OTHER], &save, &meta) == INQ_SAVE_WRITE_OK);
    meta.mode = INQ_SAVE_MODE_ETERNAL;
    CHECK(inq_world_save_write_file(paths[ETERNAL], &save, &meta) == INQ_SAVE_WRITE_OK);
    fd = open(paths[CORRUPT], O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    CHECK(fd >= 0);
    const uint8_t corrupt[512] = {0};
    ssize_t written = write(fd, corrupt, sizeof corrupt);
    int close_result = close(fd);
    fd = -1;
    CHECK(written == (ssize_t)sizeof corrupt && close_result == 0);

    CHECK(inq_world_save_dir_changed(paths[SLOTS], &dir_cache));
    CHECK(!inq_world_save_dir_changed(paths[SLOTS], &dir_cache));
    CHECK(chmod(paths[OLD], 0644) == 0);
    CHECK(inq_world_save_dir_changed(paths[SLOTS], &dir_cache));
    CHECK(!inq_world_save_dir_changed(paths[SLOTS], &dir_cache));
    CHECK(chmod(paths[OLD], 0600) == 0);
    CHECK(inq_world_save_dir_changed(paths[SLOTS], &dir_cache));
    fd = open(paths[CORRUPT], O_WRONLY | O_APPEND);
    CHECK(fd >= 0);
    written = write(fd, corrupt, 1u);
    close_result = close(fd);
    fd = -1;
    CHECK(written == 1 && close_result == 0);
    CHECK(inq_world_save_dir_changed(paths[SLOTS], &dir_cache));

    CHECK(inq_world_save_list_dir(paths[SLOTS], slot.mode, NULL, 0u, &count) && count == 3u);
    CHECK(inq_world_save_list_dir(paths[SLOTS], slot.mode, entries, 3u, &count) && count == 3u);
    CHECK(strcmp(entries[0].filename, "c.INQS") == 0);
    CHECK(strcmp(entries[1].filename, "b.inqs") == 0);
    CHECK(strcmp(entries[2].filename, "a.inqs") == 0);
    CHECK(inq_world_save_list_dir(paths[SLOTS], slot.mode, entries, 2u, &count) && count == 2u);
    CHECK(strcmp(entries[0].filename, "c.INQS") == 0);
    CHECK(strcmp(entries[1].filename, "b.inqs") == 0);

    CHECK(inq_world_save_delete_private_file(paths[NEW], slot.mode, &invalid)
          == INQ_SAVE_DELETE_FAILED);
    struct inq_save_file_id stale = entries[0].id;
    CHECK(inq_world_save_read_private_file_id_status(paths[NEW], slot.mode, &invalid,
                                                    &decoded, &decoded_meta)
          == INQ_SAVE_READ_FAILED);
    CHECK(inq_world_save_read_private_file_id_status(paths[NEW], slot.mode, &stale,
                                                    &decoded, &decoded_meta)
          == INQ_SAVE_READ_OK);
    CHECK(decoded.tick == save.tick && decoded_meta.saved_unix_sec == meta.saved_unix_sec);
    unsigned char saved_snapshot[sizeof decoded], saved_meta[sizeof decoded_meta];
    memcpy(saved_snapshot, &decoded, sizeof saved_snapshot);
    memcpy(saved_meta, &decoded_meta, sizeof saved_meta);
    meta.mode = slot.mode;
    ++meta.saved_unix_sec;
    ++save.tick;
    CHECK(inq_world_save_write_file_ex(paths[NEW], &save, &meta, true, &stale, NULL)
          == INQ_SAVE_WRITE_OK);
    CHECK(inq_world_save_read_private_file_id_status(paths[NEW], slot.mode, &stale,
                                                    &decoded, &decoded_meta)
          == INQ_SAVE_READ_CHANGED);
    CHECK(memcmp(saved_snapshot, &decoded, sizeof saved_snapshot) == 0);
    CHECK(memcmp(saved_meta, &decoded_meta, sizeof saved_meta) == 0);
    CHECK(inq_world_save_delete_private_file(paths[NEW], slot.mode, &stale)
          == INQ_SAVE_DELETE_FAILED);
    CHECK(inq_world_save_list_dir(paths[SLOTS], INQ_SAVE_MODE_ETERNAL, entries, 1u, &count)
          && count == 1u);
    CHECK(inq_world_save_delete_private_file(paths[ETERNAL], slot.mode, &entries[0].id)
          == INQ_SAVE_DELETE_FAILED);
    CHECK(inq_world_save_list_dir(paths[SLOTS], slot.mode, entries, 1u, &count) && count == 1u);
    CHECK(strcmp(entries[0].filename, "c.INQS") == 0);
    CHECK(utimensat(AT_FDCWD, paths[SLOTS], baseline_times, 0) == 0);
    CHECK(inq_world_save_dir_changed(paths[SLOTS], &dir_cache));
    CHECK(inq_world_save_delete_private_file(paths[NEW], slot.mode, &entries[0].id)
          == INQ_SAVE_DELETE_OK);
    CHECK(inq_world_save_dir_changed(paths[SLOTS], &dir_cache));
    CHECK(lstat(paths[NEW], &st) != 0 && errno == ENOENT);

    CHECK(inq_world_save_ensure_dir(paths[BULK]));
    for (unsigned i = 0u; i <= BULK_COUNT; ++i) {
        char filename[INQ_SAVE_SLOT_NAME_MAX];
        (void)snprintf(filename, sizeof filename, "slot-%02u.inqs", i);
        bulk_paths[i] = join_path(paths[BULK], i == BULK_COUNT ? ".hidden.inqs" : filename);
        CHECK(bulk_paths[i]);
        meta.saved_unix_sec = slot.saved_unix_sec + i;
        CHECK(inq_world_save_write_file(bulk_paths[i], &save, &meta) == INQ_SAVE_WRITE_OK);
    }
    CHECK(inq_world_save_list_dir(paths[BULK], slot.mode, NULL, 0u, &count) && count == BULK_COUNT);
    CHECK(inq_world_save_list_dir_alloc(paths[BULK], slot.mode, &allocated, &count));
    CHECK(allocated && count == BULK_COUNT);
    for (unsigned i = 0u; i < BULK_COUNT; ++i) {
        unsigned index = BULK_COUNT - 1u - i;
        const char *filename = strrchr(bulk_paths[index], '/') + 1;
        CHECK(strcmp(allocated[i].filename, filename) == 0 && allocated[i].id.valid);
        CHECK(allocated[i].meta.saved_unix_sec == slot.saved_unix_sec + index);
    }

    scan = inq_world_save_scan_begin(paths[BULK], slot.mode, NULL, 0u);
    CHECK(scan);
    size_t pending_steps = 0u;
    enum inq_save_scan_status scan_status;
    while ((scan_status = inq_world_save_scan_step(scan, 5u, 0u)) == INQ_SAVE_SCAN_PENDING) {
        ++pending_steps;
        CHECK(pending_steps <= BULK_COUNT);
    }
    CHECK(scan_status == INQ_SAVE_SCAN_DONE && pending_steps >= 6u);
    size_t scan_count = 0u;
    CHECK(inq_world_save_scan_take(scan, &scan_entries, &scan_count));
    CHECK(scan_entries && scan_count == BULK_COUNT);
    inq_world_save_scan_destroy(scan);

    scan = inq_world_save_scan_begin(paths[BULK], slot.mode, scan_entries, scan_count);
    CHECK(scan);
    CHECK(inq_world_save_scan_step(scan, 1u, 0u) == INQ_SAVE_SCAN_DONE);
    size_t cached_count = 0u;
    CHECK(inq_world_save_scan_take(scan, &cached_entries, &cached_count));
    CHECK(cached_entries && cached_count == BULK_COUNT);
    for (size_t i = 0u; i < scan_count; ++i) {
        CHECK(strcmp(scan_entries[i].filename, allocated[i].filename) == 0);
        CHECK(scan_entries[i].meta.saved_unix_sec == allocated[i].meta.saved_unix_sec);
        CHECK(scan_entries[i].id.valid &&
              scan_entries[i].id.content_hash == allocated[i].id.content_hash);
        CHECK(strcmp(cached_entries[i].filename, scan_entries[i].filename) == 0);
        CHECK(cached_entries[i].meta.saved_unix_sec == scan_entries[i].meta.saved_unix_sec);
        CHECK(cached_entries[i].id.valid &&
              cached_entries[i].id.content_hash == scan_entries[i].id.content_hash);
    }
    inq_world_save_scan_destroy(scan);
    scan = NULL;
    free(cached_entries);
    cached_entries = NULL;
    free(scan_entries);
    scan_entries = NULL;
    free(allocated);
    allocated = NULL;
    CHECK(inq_world_save_slot_cache_hash(NULL) == inq_world_save_slots_hash(NULL, 0u));
    scan = inq_world_save_scan_begin_cached(paths[BULK], slot.mode, NULL);
    CHECK(scan);
    CHECK(inq_world_save_scan_step(scan, 0u, 0u) == INQ_SAVE_SCAN_DONE);
    CHECK(inq_world_save_scan_changed(scan));
    slot_cache = inq_world_save_scan_take_cache(scan);
    CHECK(slot_cache);
    next_cache = inq_world_save_scan_take_cache(scan);
    CHECK(next_cache == NULL);
    inq_world_save_scan_destroy(scan);
    scan = NULL;

    size_t ce_count, found;
    const struct inq_save_slot_entry *ce = inq_world_save_slot_cache_entries(slot_cache, &ce_count);
    CHECK(ce && ce_count == BULK_COUNT);
    CHECK(inq_world_save_slot_cache_hash(slot_cache) == inq_world_save_slots_hash(ce, ce_count));
    for (size_t i = 0u; i < ce_count; ++i)
        CHECK(inq_world_save_slot_cache_find(slot_cache, ce[i].filename, &found) && found == i);
    CHECK(!inq_world_save_slot_cache_find(slot_cache, "missing.inqs", &found));

    scan = inq_world_save_scan_begin_cached(paths[BULK], slot.mode, slot_cache);
    CHECK(scan);
    CHECK(inq_world_save_scan_step(scan, 1u, 0u) == INQ_SAVE_SCAN_DONE);
    CHECK(!inq_world_save_scan_changed(scan));
    next_cache = inq_world_save_scan_take_cache(scan);
    CHECK(next_cache == NULL);
    inq_world_save_scan_destroy(scan);
    scan = NULL;

    scan = inq_world_save_scan_begin_cached_ex(paths[BULK], slot.mode, slot_cache, true);
    CHECK(scan);
    CHECK(inq_world_save_scan_step(scan, 1u, 0u) == INQ_SAVE_SCAN_PENDING);
    CHECK(inq_world_save_scan_step(scan, 0u, 0u) == INQ_SAVE_SCAN_DONE);
    CHECK(!inq_world_save_scan_changed(scan));
    inq_world_save_scan_destroy(scan);
    scan = NULL;

    ++meta.saved_unix_sec;
    CHECK(inq_world_save_write_file(bulk_paths[0], &save, &meta) == INQ_SAVE_WRITE_OK);
    CHECK(unlink(bulk_paths[1]) == 0);
    free(bulk_paths[1]);
    bulk_paths[1] = NULL;
    bulk_extra[0] = join_path(paths[BULK], "extra_a.inqs");
    bulk_extra[1] = join_path(paths[BULK], "extra_b.inqs");
    for (size_t i = 0u; i < 2u; ++i) {
        CHECK(bulk_extra[i]);
        ++meta.saved_unix_sec;
        CHECK(inq_world_save_write_file(bulk_extra[i], &save, &meta) == INQ_SAVE_WRITE_OK);
    }

    scan = inq_world_save_scan_begin_cached(paths[BULK], slot.mode, slot_cache);
    CHECK(scan);
    pending_steps = 0u;
    while ((scan_status = inq_world_save_scan_step(scan, 1u, 1u)) == INQ_SAVE_SCAN_PENDING) {
        ++pending_steps;
        CHECK(pending_steps < 8192u);
    }
    CHECK(scan_status == INQ_SAVE_SCAN_DONE && pending_steps > 0u);
    CHECK(inq_world_save_scan_changed(scan));
    next_cache = inq_world_save_scan_take_cache(scan);
    CHECK(next_cache);
    inq_world_save_scan_destroy(scan);
    scan = NULL;

    size_t fresh_count;
    CHECK(inq_world_save_list_dir_alloc(paths[BULK], slot.mode, &fresh_alloc, &fresh_count));
    ce = inq_world_save_slot_cache_entries(next_cache, &ce_count);
    CHECK(ce && fresh_alloc && ce_count == fresh_count && ce_count == BULK_COUNT + 1u);
    for (size_t i = 0u; i < ce_count; ++i) {
        CHECK(strcmp(ce[i].filename, fresh_alloc[i].filename) == 0);
        CHECK(ce[i].meta.saved_unix_sec == fresh_alloc[i].meta.saved_unix_sec);
        CHECK(ce[i].id.valid && ce[i].id.content_hash == fresh_alloc[i].id.content_hash);
    }
    CHECK(inq_world_save_slot_cache_hash(next_cache) ==
          inq_world_save_slots_hash(fresh_alloc, fresh_count));
    free(fresh_alloc);
    fresh_alloc = NULL;
    inq_world_save_slot_cache_destroy(next_cache);
    next_cache = NULL;
    inq_world_save_slot_cache_destroy(slot_cache);
    slot_cache = NULL;
    for (size_t i = 0u; i < 2u; ++i) {
        CHECK(unlink(bulk_extra[i]) == 0);
        free(bulk_extra[i]);
        bulk_extra[i] = NULL;
    }
    for (unsigned i = 0u; i <= BULK_COUNT; ++i) {
        if (!bulk_paths[i])
            continue;
        CHECK(unlink(bulk_paths[i]) == 0);
        free(bulk_paths[i]);
        bulk_paths[i] = NULL;
    }

    for (size_t i = 0u; i < sizeof extra_specs / sizeof extra_specs[0]; ++i) {
        extra_paths[i] = join_path(paths[SLOTS], extra_specs[i].rel);
        CHECK(extra_paths[i]);
    }
    fd = open(extra_paths[NUMBERED_BAD], O_WRONLY | O_CREAT | O_EXCL, 0600);
    CHECK(fd >= 0);
    written = write(fd, corrupt, sizeof corrupt);
    close_result = close(fd);
    fd = -1;
    CHECK(written == (ssize_t)sizeof corrupt && close_result == 0);
    CHECK(chmod(extra_paths[NUMBERED_BAD], 0600) == 0);
    meta.mode = INQ_SAVE_MODE_ETERNAL;
    CHECK(inq_world_save_write_file(extra_paths[NUMBERED_ETERNAL], &save, &meta)
          == INQ_SAVE_WRITE_OK);
    fd = open(extra_paths[NUMBERED_PUBLIC], O_WRONLY | O_CREAT | O_EXCL, 0644);
    CHECK(fd >= 0);
    written = write(fd, corrupt, 64u);
    close_result = close(fd);
    fd = -1;
    CHECK(written == 64 && close_result == 0);
    CHECK(chmod(extra_paths[NUMBERED_PUBLIC], 0644) == 0);
    CHECK(inq_world_save_next_slot_index(paths[SLOTS], &next_idx) && next_idx == 4u);
    CHECK(mkdir(extra_paths[NUMBERED_MAX], 0700) == 0);
    CHECK(inq_world_save_next_slot_index(paths[SLOTS], &next_idx) && next_idx == 4u);
    scan = inq_world_save_scan_begin(paths[SLOTS], slot.mode, NULL, 0u);
    CHECK(scan);
    CHECK(inq_world_save_scan_step(scan, 0u, 0u) == INQ_SAVE_SCAN_DONE);
    CHECK(inq_world_save_scan_next_slot_index(scan, &next_idx) && next_idx == 4u);
    inq_world_save_scan_destroy(scan);
    scan = NULL;

    meta.mode = slot.mode;
    scan = inq_world_save_scan_begin_cached(paths[SLOTS], slot.mode, NULL);
    CHECK(scan);
    CHECK(inq_world_save_scan_step(scan, 0u, 0u) == INQ_SAVE_SCAN_DONE &&
          inq_world_save_scan_changed(scan));
    slot_cache = inq_world_save_scan_take_cache(scan);
    CHECK(slot_cache);
    inq_world_save_scan_destroy(scan);
    scan = NULL;

    scan = inq_world_save_scan_begin_cached(paths[SLOTS], slot.mode, slot_cache);
    CHECK(scan);
    CHECK(inq_world_save_scan_step(scan, 1u, 0u) == INQ_SAVE_SCAN_DONE &&
          !inq_world_save_scan_changed(scan));
    inq_world_save_scan_destroy(scan);
    scan = NULL;

    scan = inq_world_save_scan_begin_cached_ex(paths[SLOTS], slot.mode, slot_cache, true);
    CHECK(scan);
    CHECK(inq_world_save_scan_step(scan, 0u, 0u) == INQ_SAVE_SCAN_DONE &&
          !inq_world_save_scan_changed(scan));
    inq_world_save_scan_destroy(scan);
    scan = NULL;

    scan = inq_world_save_scan_begin_cached(paths[SLOTS], INQ_SAVE_MODE_ETERNAL, slot_cache);
    CHECK(scan);
    CHECK(inq_world_save_scan_step(scan, 0u, 0u) == INQ_SAVE_SCAN_DONE &&
          inq_world_save_scan_changed(scan));
    next_cache = inq_world_save_scan_take_cache(scan);
    CHECK(next_cache);
    CHECK(inq_world_save_slot_cache_find(next_cache, extra_specs[NUMBERED_ETERNAL].rel, NULL));
    inq_world_save_scan_destroy(scan);
    scan = NULL;
    inq_world_save_slot_cache_destroy(next_cache);
    next_cache = NULL;

    CHECK(inq_world_save_encode(&save, &meta, &encoded_buf, &encoded_len));
    fd = open(extra_paths[NUMBERED_BAD], O_WRONLY | O_TRUNC);
    CHECK(fd >= 0);
    for (size_t offset = 0u; offset < encoded_len;) {
        written = write(fd, encoded_buf + offset, encoded_len - offset);
        if (written < 0 && errno == EINTR)
            continue;
        CHECK(written > 0);
        offset += (size_t)written;
    }
    close_result = close(fd);
    fd = -1;
    CHECK(close_result == 0);
    CHECK(chmod(extra_paths[NUMBERED_BAD], 0600) == 0);
    free(encoded_buf);
    encoded_buf = NULL;

    scan = inq_world_save_scan_begin_cached(paths[SLOTS], slot.mode, slot_cache);
    CHECK(scan);
    CHECK(inq_world_save_scan_step(scan, 0u, 0u) == INQ_SAVE_SCAN_DONE &&
          inq_world_save_scan_changed(scan));
    next_cache = inq_world_save_scan_take_cache(scan);
    CHECK(next_cache);
    CHECK(inq_world_save_slot_cache_find(next_cache, extra_specs[NUMBERED_BAD].rel, NULL));
    inq_world_save_scan_destroy(scan);
    scan = NULL;
    inq_world_save_slot_cache_destroy(next_cache);
    next_cache = NULL;
    inq_world_save_slot_cache_destroy(slot_cache);
    slot_cache = NULL;

    watch = inq_world_save_dir_watch_create(paths[SLOTS]);
    bool needs_scan = true;
    if (watch != NULL)
        CHECK(inq_world_save_dir_watch_poll(watch, paths[SLOTS], &needs_scan) && !needs_scan);

    fd = open(extra_paths[NUMBERED_BAD], O_WRONLY | O_TRUNC);
    CHECK(fd >= 0);
    written = write(fd, corrupt, sizeof corrupt);
    close_result = close(fd);
    fd = -1;
    CHECK(written == (ssize_t)sizeof corrupt && close_result == 0);

    if (watch != NULL) {
        CHECK(inq_world_save_dir_watch_poll(watch, paths[SLOTS], &needs_scan) && needs_scan);
        CHECK(inq_world_save_dir_watch_poll(watch, paths[SLOTS], &needs_scan) && !needs_scan);
    }
    CHECK(inq_world_save_write_file(extra_paths[EXPLICIT], &save, &meta) == INQ_SAVE_WRITE_OK);
    if (watch != NULL) {
        CHECK(inq_world_save_dir_watch_poll(watch, paths[SLOTS], &needs_scan) && needs_scan);
        CHECK(inq_world_save_dir_watch_poll(watch, paths[SLOTS], &needs_scan) && !needs_scan);
    } else {
        needs_scan = false;
        CHECK(!inq_world_save_dir_watch_poll(NULL, paths[SLOTS], &needs_scan) && needs_scan);
    }
    inq_world_save_dir_watch_destroy(watch);
    watch = NULL;
    CHECK(inq_world_save_read_private_file(extra_paths[EXPLICIT], slot.mode, &decoded,
                                          &decoded_meta));
    inq_world_save_free(&decoded);
    for (size_t i = NUMBERED_DOTS; i <= LONG_NAME; ++i)
        CHECK(inq_world_save_write_file(extra_paths[i], &save, &meta) == INQ_SAVE_WRITE_OK);
    CHECK(inq_world_save_list_dir_alloc(paths[SLOTS], slot.mode, &allocated, &count));
    for (size_t i = NUMBERED_DOTS; i <= LONG_NAME; ++i) {
        size_t index = 0u;
        while (index < count && strcmp(allocated[index].filename, extra_specs[i].rel) != 0)
            ++index;
        CHECK(index < count && allocated[index].id.valid);
        CHECK(inq_world_save_read_private_file_id_status(extra_paths[i], slot.mode,
                                                        &allocated[index].id, &decoded,
                                                        &decoded_meta) == INQ_SAVE_READ_OK);
        inq_world_save_free(&decoded);
        CHECK(inq_world_save_delete_private_file(extra_paths[i], slot.mode,
                                                &allocated[index].id) == INQ_SAVE_DELETE_OK);
    }

    CHECK(mkdir(extra_paths[ANCESTOR], 0700) == 0);
    CHECK(mkdir(extra_paths[ANCESTOR_MID], 0700) == 0);
    CHECK(chmod(extra_paths[ANCESTOR], 0300) == 0);
    CHECK(inq_world_save_ensure_dir(extra_paths[ANCESTOR_MID]));
    CHECK(inq_world_save_ensure_dir(extra_paths[CHILD]));
    CHECK(stat(extra_paths[CHILD], &st) == 0 && (st.st_mode & 0777) == 0700);
    watch = inq_world_save_dir_watch_create(extra_paths[CHILD]);
    if (watch != NULL) {
        CHECK(inq_world_save_dir_watch_poll(watch, extra_paths[CHILD], &needs_scan) && !needs_scan);
        CHECK(chmod(extra_paths[CHILD], 0755) == 0);
        restore_child_perm = true;
        CHECK(!inq_world_save_dir_watch_poll(watch, extra_paths[CHILD], &needs_scan) && needs_scan);
        CHECK(chmod(extra_paths[CHILD], 0700) == 0);
        restore_child_perm = false;
        inq_world_save_dir_watch_destroy(watch);
        watch = NULL;
    } else {
        needs_scan = false;
        CHECK(!inq_world_save_dir_watch_poll(NULL, extra_paths[CHILD], &needs_scan) && needs_scan);
    }

    static const char *const parity_names[4] = {
        "save_0001.inqs", "save_0003.inqs",
        "save_18446744073709551615.inqs", "save_18446744073709551614.inqs"
    };
    for (size_t i = 0u; i < sizeof parity_paths / sizeof parity_paths[0]; ++i) {
        parity_paths[i] = join_path(extra_paths[CHILD], parity_names[i]);
        CHECK(parity_paths[i]);
    }
    for (size_t i = 0u; i < 3u; ++i) {
        fd = open(parity_paths[i], O_WRONLY | O_CREAT | O_EXCL, 0600);
        CHECK(fd >= 0);
        close_result = close(fd);
        fd = -1;
        CHECK(close_result == 0);
    }
    CHECK(inq_world_save_next_slot_index(extra_paths[CHILD], &next_idx) && next_idx == 4u);
    scan = inq_world_save_scan_begin(extra_paths[CHILD], slot.mode, NULL, 0u);
    CHECK(scan);
    CHECK(inq_world_save_scan_step(scan, 0u, 0u) == INQ_SAVE_SCAN_DONE);
    CHECK(inq_world_save_scan_next_slot_index(scan, &next_idx) && next_idx == 4u);
    inq_world_save_scan_destroy(scan);
    scan = NULL;

    fd = open(parity_paths[3], O_WRONLY | O_CREAT | O_EXCL, 0600);
    CHECK(fd >= 0);
    close_result = close(fd);
    fd = -1;
    CHECK(close_result == 0);
    CHECK(inq_world_save_next_slot_index(extra_paths[CHILD], &next_idx) && next_idx == 2u);
    scan = inq_world_save_scan_begin(extra_paths[CHILD], slot.mode, NULL, 0u);
    CHECK(scan);
    CHECK(inq_world_save_scan_step(scan, 0u, 0u) == INQ_SAVE_SCAN_DONE);
    CHECK(inq_world_save_scan_next_slot_index(scan, &next_idx) && next_idx == 2u);
    inq_world_save_scan_destroy(scan);
    scan = NULL;

    scan = inq_world_save_scan_begin(extra_paths[CHILD], slot.mode, NULL, 0u);
    CHECK(scan);
    CHECK(chmod(extra_paths[CHILD], 0755) == 0);
    restore_child_perm = true;
    CHECK(inq_world_save_scan_step(scan, 0u, 0u) == INQ_SAVE_SCAN_FAILED);
    inq_world_save_scan_destroy(scan);
    scan = NULL;
    CHECK(chmod(extra_paths[CHILD], 0700) == 0);
    restore_child_perm = false;

    for (size_t i = 0u; i < sizeof parity_paths / sizeof parity_paths[0]; ++i) {
        CHECK(unlink(parity_paths[i]) == 0);
        free(parity_paths[i]);
        parity_paths[i] = NULL;
    }

    static const char *const hl_names[4] = {
        "save_hl.inqs", "alias.tmp", ".inqs.tmp", ".inqs.lock"
    };
    for (size_t i = 0u; i < sizeof hl_paths / sizeof hl_paths[0]; ++i) {
        hl_paths[i] = join_path(extra_paths[CHILD], hl_names[i]);
        CHECK(hl_paths[i]);
    }
    CHECK(inq_world_save_write_file(hl_paths[0], &save, &meta) == INQ_SAVE_WRITE_OK);
    CHECK(link(hl_paths[0], hl_paths[1]) == 0);
    scan = inq_world_save_scan_begin_cached(extra_paths[CHILD], slot.mode, NULL);
    CHECK(scan);
    CHECK(inq_world_save_scan_step(scan, 0u, 0u) == INQ_SAVE_SCAN_DONE &&
          inq_world_save_scan_changed(scan));
    slot_cache = inq_world_save_scan_take_cache(scan);
    CHECK(slot_cache);
    CHECK(!inq_world_save_slot_cache_find(slot_cache, "save_hl.inqs", NULL));
    inq_world_save_scan_destroy(scan);
    scan = NULL;

    CHECK(rename(hl_paths[1], hl_paths[2]) == 0);
    scan = inq_world_save_scan_begin_cached(extra_paths[CHILD], slot.mode, slot_cache);
    CHECK(scan);
    CHECK(inq_world_save_scan_step(scan, 0u, 0u) == INQ_SAVE_SCAN_DONE &&
          inq_world_save_scan_changed(scan));
    next_cache = inq_world_save_scan_take_cache(scan);
    CHECK(next_cache);
    CHECK(inq_world_save_slot_cache_find(next_cache, "save_hl.inqs", NULL));
    size_t hl_idx = 0u;
    CHECK(inq_world_save_slot_cache_find(next_cache, "save_hl.inqs", &hl_idx));
    const struct inq_save_slot_entry *hl_entries =
        inq_world_save_slot_cache_entries(next_cache, &ce_count);
    CHECK(hl_entries && hl_idx < ce_count);
    struct inq_save_file_id hl_id = hl_entries[hl_idx].id;
    CHECK(inq_world_save_write_file_ex(hl_paths[0], &save, &meta, true, &hl_id, NULL) ==
          INQ_SAVE_WRITE_OK);
    inq_world_save_scan_destroy(scan);
    scan = NULL;
    inq_world_save_slot_cache_destroy(next_cache);
    next_cache = NULL;
    inq_world_save_slot_cache_destroy(slot_cache);
    slot_cache = NULL;
    CHECK(unlink(hl_paths[0]) == 0);
    CHECK(lstat(hl_paths[2], &st) != 0 && errno == ENOENT);
    CHECK(unlink(hl_paths[3]) == 0);
    for (size_t i = 0u; i < sizeof hl_paths / sizeof hl_paths[0]; ++i) {
        free(hl_paths[i]);
        hl_paths[i] = NULL;
    }

    if (geteuid() != 0)
        CHECK(!inq_world_save_ensure_dir(extra_paths[UNREADABLE_CHILD]));
    result = 0;

cleanup:
    if (fd >= 0)
        (void)close(fd);
    free(encoded_buf);
    inq_world_save_dir_watch_destroy(watch);
    inq_world_save_scan_destroy(scan);
    free(cached_entries);
    free(scan_entries);
    free(fresh_alloc);
    inq_world_save_slot_cache_destroy(next_cache);
    inq_world_save_slot_cache_destroy(slot_cache);
    for (size_t i = 0u; i < 2u; ++i) {
        if (bulk_extra[i]) {
            (void)unlink(bulk_extra[i]);
            free(bulk_extra[i]);
        }
    }
    if (extra_paths[ANCESTOR])
        (void)chmod(extra_paths[ANCESTOR], 0700);
    if (restore_child_perm)
        (void)chmod(extra_paths[CHILD], 0700);
    for (size_t i = 0u; i < sizeof parity_paths / sizeof parity_paths[0]; ++i) {
        if (parity_paths[i]) {
            (void)unlink(parity_paths[i]);
            free(parity_paths[i]);
        }
    }
    for (size_t i = 0u; i < sizeof hl_paths / sizeof hl_paths[0]; ++i) {
        if (hl_paths[i]) {
            (void)unlink(hl_paths[i]);
            free(hl_paths[i]);
        }
    }
    for (size_t i = sizeof extra_specs / sizeof extra_specs[0]; i-- > 0u;) {
        if (!extra_paths[i])
            continue;
        if (extra_specs[i].is_dir)
            (void)rmdir(extra_paths[i]);
        else
            (void)unlink(extra_paths[i]);
        free(extra_paths[i]);
    }
    free(allocated);
    for (size_t i = 0u; i < sizeof bulk_paths / sizeof bulk_paths[0]; ++i) {
        if (bulk_paths[i]) {
            (void)unlink(bulk_paths[i]);
            free(bulk_paths[i]);
        }
    }
    for (size_t i = sizeof names / sizeof names[0]; i-- > 0u;) {
        if (!paths[i])
            continue;
        if (i <= BAD || i == BULK)
            (void)rmdir(paths[i]);
        else
            (void)unlink(paths[i]);
        free(paths[i]);
    }
    inq_world_save_free(&decoded);
    inq_world_save_free(&save);
    inq_world_destroy(source);
    free(source);
    return result;
}

static int test_mounted(const char *path)
{
    const char *dir = getenv("INQ_GAMEDATA");
    if (!dir) {
        fputs("SKIP mounted save_io: INQ_GAMEDATA not set\n", stderr);
        return 0;
    }
    char *probe_path = join_path(dir, "01_local.dat");
    int result = 1;
    struct inq_world *w = NULL;
    struct inq_world_save save = {0}, decoded = {0}, recaptured = {0};
    struct inq_save_meta meta = {0};
    struct inq_save_meta mounted_slot = slot;
    mounted_slot.player_class = INQ_CLASS_PALADIN;
    uint8_t *buf = NULL, *buf2 = NULL;
    size_t len = 0u, len2 = 0u;

    CHECK(probe_path);
    FILE *probe = dir[0] ? fopen(probe_path, "rb") : NULL;
    if (!probe) {
        fprintf(stderr, "ERROR: cannot open %s\n", probe_path);
        goto cleanup;
    }
    CHECK(fclose(probe) == 0);

    w = calloc(1u, sizeof *w);
    CHECK(w);
    CHECK(inq_world_init(w, dir, "hillbrandt", false, 0, 0, VIEW_W, VIEW_H));
    CHECK(w->level_gen == 0u);
    inq_world_step(w, VIEW_W, VIEW_H);
    CHECK(inq_world_add_inventory(w, "Tesak", "Test blade", 1u));
    w->gold += 37;
    ++w->stat_points;
    ++w->str;
    CHECK(inq_world_save_capture(w, &save));
    CHECK(inq_world_save_write_file(path, &save, &mounted_slot) == INQ_SAVE_WRITE_OK);
    CHECK(inq_world_save_encode(&save, &mounted_slot, &buf, &len));
    inq_world_save_free(&save);

    inq_world_destroy(w);
    CHECK(inq_world_init(w, dir, "hillbrandt", false, 0, 0, VIEW_W, VIEW_H));
    CHECK(inq_world_change_level(w, "muc1", true, 385, 285, VIEW_W, VIEW_H));
    CHECK(w->level_gen == 1u);
    CHECK(strcmp(w->level_name, "muc1") == 0);
    CHECK(inq_world_save_read_file(path, mounted_slot.mode, &decoded, &meta));
    CHECK(inq_world_save_restore(w, &decoded, VIEW_W, VIEW_H));
    CHECK(w->level_gen == 2u);
    CHECK(strcmp(w->level_name, "hillbrandt") == 0);
    CHECK(meta_matches_slot(&meta, &mounted_slot, w));
    CHECK(inq_world_save_capture(w, &recaptured));
    CHECK(encodes_identically(&recaptured, &mounted_slot, buf, len));
    inq_world_save_free(&recaptured);

    CHECK(inq_world_change_level(w, "muc1", true, 385, 285, VIEW_W, VIEW_H));
    CHECK(inq_world_change_level(w, "hillbrandt", true, 6440, 4300, VIEW_W, VIEW_H));
    CHECK(w->level_gen == 4u);
    CHECK(inq_world_save_capture(w, &save));
    CHECK(inq_world_save_write_file(path, &save, &mounted_slot) == INQ_SAVE_WRITE_OK);
    CHECK(inq_world_save_encode(&save, &mounted_slot, &buf2, &len2));
    inq_world_save_free(&save);

    inq_world_destroy(w);
    CHECK(inq_world_init(w, dir, "muc1", false, 0, 0, VIEW_W, VIEW_H));
    CHECK(w->level_gen == 0u);
    CHECK(inq_world_save_read_file(path, mounted_slot.mode, &decoded, &meta));
    CHECK(inq_world_save_restore(w, &decoded, VIEW_W, VIEW_H));
    CHECK(w->level_gen == 1u);
    CHECK(strcmp(w->level_name, "hillbrandt") == 0);
    CHECK(meta_matches_slot(&meta, &mounted_slot, w));
    CHECK(inq_world_save_capture(w, &recaptured));
    CHECK(encodes_identically(&recaptured, &mounted_slot, buf2, len2));
    recaptured.tick = UINT64_MAX;
    CHECK(inq_world_save_restore(w, &recaptured, VIEW_W, VIEW_H));
    CHECK(w->tick == UINT64_MAX);
    inq_world_step(w, VIEW_W, VIEW_H);
    CHECK(w->tick == 0u);
    inq_world_save_free(&recaptured);
    CHECK(inq_world_save_capture(w, &recaptured));
    CHECK(recaptured.tick == 0u);
    free(buf);
    buf = NULL;
    CHECK(inq_world_save_encode(&recaptured, &mounted_slot, &buf, &len));
    const uint32_t gen_before = w->level_gen;
    CHECK(inq_world_save_write_file(path, &recaptured, &mounted_slot) == INQ_SAVE_WRITE_OK);
    CHECK(inq_world_save_read_file(path, mounted_slot.mode, &decoded, &meta));
    CHECK(meta.tick == 0u);
    CHECK(inq_world_save_restore(w, &decoded, VIEW_W, VIEW_H));
    CHECK(w->level_gen == gen_before + 1u);
    CHECK(w->tick == 0u);
    inq_world_save_free(&recaptured);
    CHECK(inq_world_save_capture(w, &recaptured));
    CHECK(encodes_identically(&recaptured, &mounted_slot, buf, len));
    inq_world_destroy(w);
    CHECK(inq_world_init_from_save(w, dir, &decoded, VIEW_W, VIEW_H));
    CHECK(w->level_gen == 1u);
    CHECK(strcmp(w->level_name, "hillbrandt") == 0);
    CHECK(w->tick == 0u);
    const uint64_t init_from_save_digest = inq_world_digest(w);
    inq_world_save_free(&recaptured);
    CHECK(inq_world_save_capture(w, &recaptured));
    CHECK(encodes_identically(&recaptured, &mounted_slot, buf, len));
    inq_world_destroy(w);
    CHECK(inq_world_init(w, dir, "muc1", false, 0, 0, VIEW_W, VIEW_H));
    CHECK(inq_world_save_restore(w, &decoded, VIEW_W, VIEW_H));
    CHECK(w->level_gen == 1u);
    CHECK(inq_world_digest(w) == init_from_save_digest);
    strcpy(decoded.level_name, "no_such_level_xyz");
    inq_world_destroy(w);
    CHECK(!inq_world_init_from_save(w, dir, &decoded, VIEW_W, VIEW_H));
    CHECK(w->vfs == NULL && !w->has_level_gfx);
    CHECK(inq_world_valid_level_name("hill.brandt", 64u));
    CHECK(inq_world_valid_level_name("hill brandt", 64u));
    CHECK(inq_world_valid_level_name("act1..2", 64u));
    CHECK(inq_world_valid_level_name("hrad_\xc4\x8d" "esk\xc3\xbd", 64u));
    CHECK(!inq_world_valid_level_name("../hillbrandt", 64u));
    CHECK(!inq_world_init(w, dir, "../hillbrandt", false, 0, 0, VIEW_W, VIEW_H));
    CHECK(inq_world_init(w, dir, "hillbrandt", false, 0, 0, VIEW_W, VIEW_H));
    CHECK(!inq_world_change_level(w, "a/b", false, 0, 0, VIEW_W, VIEW_H));
    result = 0;

cleanup:
    (void)unlink(path);
    free(buf);
    free(buf2);
    inq_world_save_free(&recaptured);
    inq_world_save_free(&decoded);
    inq_world_save_free(&save);
    inq_world_destroy(w);
    free(w);
    free(probe_path);
    return result;
}

static bool is_under_dir(const char *path, const char *base)
{
    size_t len = strlen(base);
    return strcmp(path, base) == 0 || (strncmp(path, base, len) == 0 && path[len] == '/');
}

static bool safe_ancestor_fd(int dir_fd, uid_t euid)
{
    struct stat st;
    return fstat(dir_fd, &st) == 0 && S_ISDIR(st.st_mode) &&
        (st.st_uid == 0 || st.st_uid == euid) &&
        !((st.st_mode & (S_IWGRP | S_IWOTH)) && !(st.st_mode & S_ISVTX));
}

static bool canonical_dir_has_safe_ancestors(const char *abs_dir)
{
    if (!abs_dir || abs_dir[0] != '/')
        return false;

    uid_t euid = geteuid();
    int cur_fd;
    do {
        cur_fd = open("/", O_PATH | O_DIRECTORY | O_CLOEXEC);
    } while (cur_fd < 0 && errno == EINTR);
    if (cur_fd < 0)
        return false;

    const char *p = abs_dir;
    for (;;) {
        while (*p == '/')
            ++p;
        if (*p == '\0')
            break;
        const char *start = p;
        while (*p != '/' && *p != '\0')
            ++p;
        size_t len = (size_t)(p - start);
        char comp[256];
        if ((len == 1u && start[0] == '.') ||
            (len == 2u && start[0] == '.' && start[1] == '.') ||
            len >= sizeof comp || !safe_ancestor_fd(cur_fd, euid)) {
            close(cur_fd);
            return false;
        }

        memcpy(comp, start, len);
        comp[len] = '\0';
        int next_fd;
        do {
            next_fd = openat(cur_fd, comp, O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        } while (next_fd < 0 && errno == EINTR);
        close(cur_fd);
        if (next_fd < 0)
            return false;
        cur_fd = next_fd;
    }

    bool safe = safe_ancestor_fd(cur_fd, euid) &&
        faccessat(cur_fd, ".", W_OK | X_OK, AT_EACCESS) == 0;
    close(cur_fd);
    return safe;
}

static char *canonical_writable_dir(const char *cand)
{
    if (!cand || !cand[0])
        return NULL;
    char *real = realpath(cand, NULL);
    if (real && !is_under_dir(real, "/tmp") && canonical_dir_has_safe_ancestors(real))
        return real;
    free(real);
    return NULL;
}

/*
 * Keep all disk save_io fixtures strictly inside /srv/storage/tmp (honoring
 * TMPDIR only when it canonicalizes inside /srv/storage/tmp). Never write
 * fixtures under /tmp or arbitrary directories outside /srv/storage/tmp.
 */
static char *resolve_temp_root(void)
{
    char *storage = canonical_writable_dir("/srv/storage/tmp");
    if (!storage || strcmp(storage, "/srv/storage/tmp") != 0) {
        free(storage);
        return NULL;
    }
    char *env = canonical_writable_dir(getenv("TMPDIR"));
    if (env && is_under_dir(env, storage)) {
        free(storage);
        return env;
    }
    free(env);
    return storage;
}
#endif

enum { INQ_TEST_SKIP_RC = 77 };

static int run_disk_tests(bool skip_on_unsupported)
{
#if defined(__linux__) && defined(O_PATH)
    (void)umask(0077);

    char name[64];
    int len = snprintf(name, sizeof name, "inq-save-io-%jd-XXXXXX", (intmax_t)getpid());
    char *root = NULL, *dir = NULL, *synthetic = NULL, *sym = NULL, *mounted = NULL;
    char *main_lock = NULL;
    bool created = false;
    int result = 1;

    CHECK(len > 0 && (size_t)len < sizeof name);
    root = resolve_temp_root();
    if (!root) {
        fputs("SKIP disk save_io: /srv/storage/tmp unavailable\n", stderr);
        result = skip_on_unsupported ? INQ_TEST_SKIP_RC : 0;
        goto cleanup;
    }
    dir = join_path(root, name);
    CHECK(dir);
    CHECK(mkdtemp(dir) != NULL);
    created = true;
    CHECK(chmod(dir, 0700) == 0);
    synthetic = join_path(dir, "synthetic.inqs");
    sym = join_path(dir, "synthetic-link.inqs");
    mounted = join_path(dir, "mounted.inqs");
    main_lock = join_path(dir, ".inqs.lock");
    CHECK(synthetic && sym && mounted && main_lock);
    bool runtime_probe_ok = procfs_fd_accessible("/") || procfs_fd_accessible(".") ||
                            procfs_fd_accessible("/proc/self/fd");
    CHECK(inq_world_save_disk_supported() == runtime_probe_ok);
    bool procfs_ok = procfs_fd_accessible(dir);
    if (!procfs_ok) {
        char err[96] = {0};
        CHECK(!inq_world_save_check_path(synthetic, slot.mode, slot.player_class, err, sizeof err));
        CHECK(strstr(err, "/proc/self/fd") != NULL);
        fputs("SKIP disk save_io: /proc/self/fd unavailable\n", stderr);
        result = skip_on_unsupported ? INQ_TEST_SKIP_RC : 0;
        goto cleanup;
    }
    CHECK(test_synthetic(dir, synthetic, sym) == 0);
    CHECK(test_save_slots(dir) == 0);
    CHECK(test_mounted(mounted) == 0);
    result = 0;

cleanup:
    if (main_lock)
        (void)unlink(main_lock);
    if (created && rmdir(dir) != 0) {
        perror(dir);
        result = 1;
    }
    free(main_lock);
    free(mounted);
    free(sym);
    free(synthetic);
    free(dir);
    free(root);
    return result;
#else
    if (skip_on_unsupported) {
        fputs("SKIP disk save_io: Linux O_PATH unavailable\n", stderr);
        return INQ_TEST_SKIP_RC;
    }
    return 0;
#endif
}

int main(int argc, char **argv)
{
    if (argc == 1) {
        int result = test_memory_codec();
        if (result != 0)
            return result;
        return run_disk_tests(false);
    }
    if (argc == 2 && strcmp(argv[1], "--codec-only") == 0)
        return test_memory_codec();
    if (argc == 2 && strcmp(argv[1], "--disk-only") == 0)
        return run_disk_tests(true);

    fputs("usage: test_save_io [--codec-only|--disk-only]\n", stderr);
    return 2;
}
