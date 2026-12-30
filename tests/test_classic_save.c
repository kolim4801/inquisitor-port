/* SPDX-License-Identifier: GPL-3.0-or-later */
#if defined(__linux__)
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#endif

#include "sim/classic_save.h"
#include "vfs/vfs.h"
#include "core/core.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__linux__)
#include <dirent.h>
#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "%s:%d: %s failed\n", __FILE__, __LINE__, #expr); \
        goto cleanup; \
    } \
} while (0)

enum { VIEW_W = 800, VIEW_H = 600 };

static char *join_path(const char *dir, const char *name)
{
    size_t size = strlen(dir) + strlen(name) + 2u;
    char *path = malloc(size);
    if (path)
        (void)snprintf(path, size, "%s/%s", dir, name);
    return path;
}

static const char *probe_gamedata_dir(void)
{
    const char *const vars[] = {"INQUISITOR_GAMEDATA", "INQ_GAMEDATA"};
    for (size_t i = 0u; i < sizeof vars / sizeof vars[0]; ++i) {
        const char *dir = getenv(vars[i]);
        if (!dir || !*dir)
            continue;
        char *path = join_path(dir, "01_levels.dat");
        FILE *file = path ? fopen(path, "rb") : NULL;
        free(path);
        if (file) {
            (void)fclose(file);
            return dir;
        }
    }
    return NULL;
}

static int test_classic_info_codec(void)
{
    const struct inq_classic_info cases[] = {
        {0, 0, "hillbrandt"}, {0, INT64_C(1709210096), "CD1"},
        {0, INT64_C(1795965889), "hillbrandt"}
    };
    const char *const names[] = {"hillbrandt", "cd1", "hillbrandt"};
    struct inq_classic_info decoded, bad = {0, -1, "hillbrandt"};
    uint8_t buf[INQ_CLASSIC_INFO_SIZE + 1u] = {0};
    for (size_t i = 0u; i < sizeof cases / sizeof cases[0]; ++i) {
        CHECK(inq_classic_info_encode(&cases[i], buf));
        CHECK(inq_classic_info_decode(buf, INQ_CLASSIC_INFO_SIZE, &decoded));
        CHECK(decoded.game_type == 0u && decoded.saved_unix_sec == cases[i].saved_unix_sec);
        CHECK(strcmp(decoded.level_name, names[i]) == 0);
    }
    CHECK(!inq_classic_info_decode(buf, 116u, &decoded));
    CHECK(!inq_classic_info_decode(buf, 118u, &decoded));
    CHECK(inq_classic_info_encode(&cases[1], buf));
    /* Mutate the type and the low bytes of month, day, year and hour. */
    const uint8_t mutations[][2] = {{0, 1}, {3, 13}, {7, 30}, {1, 0xe9}, {9, 24}};
    for (size_t i = 0u; i < sizeof mutations / sizeof mutations[0]; ++i) {
        size_t offset = mutations[i][0];
        uint8_t old = buf[offset];
        buf[offset] = mutations[i][1];
        CHECK(!inq_classic_info_decode(buf, INQ_CLASSIC_INFO_SIZE, &decoded));
        buf[offset] = old;
    }
    CHECK(!inq_classic_info_encode(&bad, buf));
    bad.saved_unix_sec = 0;
    const char *const invalid[] = {"../x", "bad/lvl"};
    for (size_t i = 0u; i < sizeof invalid / sizeof invalid[0]; ++i) {
        strcpy(bad.level_name, invalid[i]);
        CHECK(!inq_classic_info_encode(&bad, buf));
        CHECK(inq_classic_info_encode(&cases[0], buf));
        strcpy((char *)buf + 17u, invalid[i]);
        CHECK(!inq_classic_info_decode(buf, INQ_CLASSIC_INFO_SIZE, &decoded));
    }
    return 0;
cleanup:
    return 1;
}

static const struct inq_world_inv_item *find_item(const struct inq_world_save *save,
                                                  const char *id)
{
    for (size_t i = 0u; i < save->inventory_count; ++i)
        if (strcmp(save->inventory[i].item_id, id) == 0)
            return &save->inventory[i];
    return NULL;
}

static bool find_var(const struct inq_world_save *save, const char *scope,
                     const char *name, int32_t value)
{
    for (size_t i = 0u; i < save->script_flag_count; ++i) {
        const struct inq_world_script_var *var = &save->script_flags[i];
        if (strcmp(var->scope, scope) == 0 && strcmp(var->name, name) == 0 &&
            var->value == value)
            return true;
    }
    return false;
}

/* The buffer exporter writes raw chunks containing masked UTF-16LE XML. */
static size_t after_masked_xml(const uint8_t *dpk, size_t len, const char *text)
{
    size_t chars = strlen(text);
    if (len < 6u + 2u * chars)
        return 0u;
    for (size_t i = 6u; i <= len - 2u * chars; ++i) {
        size_t j = 0u;
        while (j < chars && dpk[i + 2u * j] == ((uint8_t)text[j] ^ 0x4au) &&
               dpk[i + 2u * j + 1u] == 0x4au)
            ++j;
        if (j == chars)
            return i + 2u * chars;
    }
    return 0u;
}

static bool has_var(const struct inq_world_save *save, const char *name, int32_t value)
{
    return find_var(save, "", name, value);
}

static size_t count_vars_with_scope(const struct inq_world_save *save, const char *scope)
{
    size_t count = 0u;
    for (size_t i = 0u; i < save->script_flag_count; ++i)
        if (strcmp(save->script_flags[i].scope, scope) == 0)
            ++count;
    return count;
}

enum { RAW_EQUIP_SLOTS = 16, RAW_BACKPACK_SLOTS = 3 };

struct raw_item {
    char id[51];
    int32_t cur, max;
    uint8_t flags, mod0;
    int32_t val0;
    bool custom_mods;
    uint8_t extra_type[4];
    int32_t extra_val[4];
};

static void raw_u32(uint8_t *dst, uint32_t value)
{
    for (size_t i = 0u; i < 4u; ++i)
        dst[i] = (uint8_t)(value >> (8u * i));
}

static uint8_t *raw_write_item(uint8_t *dst, const struct raw_item *item)
{
    size_t len = strlen(item->id) + 1u;
    memcpy(dst, item->id, len);
    dst += len;
    if (item->id[0]) {
        raw_u32(dst, (uint32_t)item->cur);
        raw_u32(dst + 4u, (uint32_t)item->max);
        dst[8] = item->flags;
        dst[9] = item->mod0;
        uint32_t v0 = (!item->custom_mods && item->mod0 >= 0xf5u && item->mod0 <= 0xf7u && item->val0 == 0)
                          ? 1u : (uint32_t)item->val0;
        raw_u32(dst + 10u, v0);
        for (size_t m = 0u; m < 4u; ++m) {
            uint8_t mt = item->custom_mods ? item->extra_type[m] : 0xffu;
            int32_t mv = item->custom_mods ? item->extra_val[m] : 0;
            dst[14u + m * 5u] = mt;
            raw_u32(dst + 15u + m * 5u, (uint32_t)mv);
        }
        dst += 34u;
    }
    return dst;
}

static size_t raw_write_being(uint8_t *being, const struct raw_item equip[RAW_EQUIP_SLOTS],
                             const struct raw_item *backpack, size_t count)
{
    const uint8_t prefix[] = "\x02\x01" "player_paladin\0\x05";
    const uint32_t stats[] = {14u, 12u, 14u, 10u, 10u};
    memcpy(being, prefix, sizeof prefix - 1u);
    uint8_t *profile = being + sizeof prefix - 1u;
    for (size_t i = 0u; i < sizeof stats / sizeof stats[0]; ++i)
        raw_u32(profile + 0x50u + i * 4u, stats[i]);
    raw_u32(profile + 0x74u, 1u);
    uint8_t *tag = profile + 0x550u;
    *tag = 0x22u;
    uint8_t *inventory = tag + 5u;
    raw_u32(inventory + 1u, 1u);
    uint8_t *pos = inventory + 5u;
    for (size_t i = 0u; i < RAW_EQUIP_SLOTS; ++i)
        pos = raw_write_item(pos, &equip[i]);
    pos += 62u;
    raw_u32(pos, (uint32_t)count);
    pos += 4u;
    for (size_t i = 0u; i < count; ++i) {
        raw_u32(pos, (uint32_t)(i % 8u));
        raw_u32(pos + 4u, (uint32_t)(i / 8u));
        pos = raw_write_item(pos + 8u, &backpack[i]);
    }
    raw_u32(tag + 1u, (uint32_t)(pos - inventory));
    *pos++ = 0xffu;
    return (size_t)(pos - being);
}

static bool import_raw_inventory(const struct raw_item equip[RAW_EQUIP_SLOTS],
                                const struct raw_item *backpack, size_t count,
                                struct inq_world_save *dst)
{
    if (count > RAW_BACKPACK_SLOTS)
        return false;

    static const char xml[] =
        "<main><gameType>0</gameType><playerCharsInfo>"
        "<playerChar fileid=\"0\" level=\"hillbrandt\" levelfile=\"hillbrandt_pri\">"
        "</playerChar></playerCharsInfo></main>";
    enum { XML_CHARS = sizeof xml - 1u, XML_BYTES = 2u + 2u * XML_CHARS };
    uint8_t main_data[XML_BYTES] = {0xffu, 0xfeu};
    uint8_t being[4096] = {0};
    const char names[] = "main_save_data.dat\0being_0.stt";
    enum { HEADER_SIZE = 6, ENTRY_SIZE = 24, FOOTER_SIZE = 16 };
    uint8_t dpk[HEADER_SIZE + sizeof main_data + sizeof being + 2u * (5u + ENTRY_SIZE) +
                sizeof names + FOOTER_SIZE] = {'D', 'R', 'P', 'K', 0, 0};
    uint8_t entries[2][ENTRY_SIZE] = {{0}};
    const uint8_t *const payloads[] = {main_data, being};
    for (size_t i = 0u; i < XML_CHARS; ++i)
        main_data[2u + 2u * i] = (uint8_t)xml[i];
    const size_t sizes[] = {sizeof main_data, raw_write_being(being, equip, backpack, count)};

    size_t offset = HEADER_SIZE;
    for (size_t i = 0u; i < 2u; ++i) {
        size_t chunk_len = sizes[i] + 1u;
        dpk[offset] = (uint8_t)chunk_len;
        dpk[offset + 1u] = (uint8_t)(chunk_len >> 8u);
        dpk[offset + 2u] = INQ_DRPK_CHUNK_RAW;
        memcpy(dpk + offset + 3u, payloads[i], sizes[i]);
        /* Each RAW chunk ends its stream with a zero length. */
        raw_u32(entries[i], UINT32_MAX);
        raw_u32(entries[i] + 4u, i == 0u ? 0u : (uint32_t)sizeof "main_save_data.dat");
        raw_u32(entries[i] + 8u, (uint32_t)sizes[i]);
        raw_u32(entries[i] + 12u, (uint32_t)sizes[i] + 5u);
        raw_u32(entries[i] + 16u, (uint32_t)offset);
        memcpy(entries[i] + 20u, dpk + offset, 2u);
        offset += sizes[i] + 5u;
    }
    memcpy(dpk + offset, entries, sizeof entries);
    offset += sizeof entries;
    memcpy(dpk + offset, names, sizeof names);
    offset += sizeof names;
    raw_u32(dpk + offset, 2u);
    raw_u32(dpk + offset + 8u, (uint32_t)sizeof names);
    raw_u32(dpk + offset + 12u, (uint32_t)sizes[1]);
    offset += FOOTER_SIZE;
    for (size_t i = HEADER_SIZE; i < offset; ++i)
        dpk[i] ^= 0x4au;
    return inq_classic_save_import_buf(dpk, offset, NULL, 0u, dst, NULL);
}

static int test_classic_buf_roundtrip_all_classes(void)
{
    const unsigned classes[] = {INQ_CLASS_PALADIN, INQ_CLASS_PRIEST, INQ_CLASS_THIEF};
    const char *const names[] = {"Valerius & Co", "Kn\xc4\x9bz Petr", "Lupi\xc4\x8d"};
    struct inq_world_quest quests[] = {{"q_act", 1}, {"q_done & \"xml\"", 2}};
    struct inq_world_note notes[] = {{"n_<xml>"}};
    struct inq_world_script_var flags[] = {
        {"", "_var_a", 42}, {"", "_neg", -7},
        {"$eq_max", "1", 28}, {"$eq_dur", "1", 16}, {"$eq_max", "0", 40},
        {"$eq_mt0", "1", 0x02}, {"$eq_mv0", "1", 5},
        {"$inv_mt0", "lektvarmany", 0xf6}, {"$inv_mv0", "lektvarmany", 3},
        {"$cl_time", "mis0", 0x9abc}, {"$cl_time", "mis1", 0x5678},
        {"$cl_time", "mis2", 0x1234}, {"$cl_time", "mis3", 0},
        {"$cl_time", "ai0", 0xc5b1}, {"$cl_time", "ai1", 0},
        {"$cl_time", "ai2", 0}, {"$cl_time", "ai3", 0},
        {"$cl_qb", "q0", 0x1234}, {"$cl_qb", "q30", 0xabcd},
        {"$cl_sp", "s0", 0x5678}, {"$cl_sp", "s39", 0xffff},
        {"$cl_meta", "stance", 7}
    };
    const struct inq_world_script_var inv_flags[] = {
        {"$inv_uid", "pecet1", 1},
        {"$inv_uid", "velkasekera", 2}, {"$inv_w", "velkasekera", 2},
        {"$inv_dur", "velkasekera", 13}, {"$inv_dr", "velkasekera", 1},
        {"$inv_wu", "velkasekera", 2}, {"$inv_wud", "velkasekera", 21},
        {"$inv_wur", "velkasekera", 1}
    };
    struct inq_world_save src = {
        .level_name = "alvaron_s", .player_x = 1234, .player_y = 2345, .player_dir = 5,
        .str = 18, .dex = 15, .con = 22, .intel = 14, .cha = 11,
        .gold = 4321, .exp = 9876, .reputation = 12,
        .tick = 0u,
        .equip = {
            [INQ_EQUIP_WEAPON] = "Tesak", [INQ_EQUIP_ARMOR] = "DratenaZbroj",
            [INQ_EQUIP_SHIELD] = "KruhovyStit", [INQ_EQUIP_RING] = "Prsten",
            [INQ_EQUIP_BOOTS] = "Boty"
        },
        .inventory = {
            {.item_id = "LektvarZivota", .count = 2, .bag_x = -1, .bag_y = -1},
            {.item_id = "LektvarMany", .count = 1, .bag_x = -1, .bag_y = -1},
            {.item_id = "LektvarStaminy", .count = 1, .bag_x = -1, .bag_y = -1},
            {.item_id = "Pecet1", .count = 1, .bag_x = -1, .bag_y = -1, .unidentified = true, .unidentified_count = 1},
            {.item_id = "VelkaSekera", .count = 4, .bag_x = -1, .bag_y = -1, .durability = 12,
             .max_durability = 30, .worn_count = 4, .unidentified = true,
             .unidentified_count = 2, .durability_rem = 1, .worn_unid_count = 2,
             .worn_unid_durability = 20, .worn_unid_rem = 1}
        },
        .inventory_count = 5, .quests = quests, .quest_count = 2,
        .notes = notes, .note_count = 1, .script_flags = flags,
        .script_flag_count = sizeof flags / sizeof flags[0]
    };
    struct inq_world_save dst = {0};
    struct inq_save_meta slot = {.mode = INQ_SAVE_MODE_CLASSIC, .saved_unix_sec = 1795965889};
    struct inq_save_meta meta;
    uint8_t info[INQ_CLASSIC_INFO_SIZE], *dpk = NULL, *dpk2 = NULL, *rejected = NULL;
    uint8_t *scratch = NULL;
    size_t len = 0u, len2 = 0u, rejected_len = 0u;
    int result = 1;

    for (size_t i = 0u; i < sizeof classes / sizeof classes[0]; ++i) {
        unsigned cls = classes[i];
        src.player_class = slot.player_class = (uint8_t)cls;
        src.portrait_index = (uint8_t)((cls + 1u) & 3u);
        src.difficulty = (uint8_t)(cls % 3u);
        src.level = 7 + (int32_t)cls;
        inq_world_combat_calc_max_vitals(cls, src.level, src.str, src.dex, src.con, src.intel,
                                         &src.max_hp, &src.max_stamina, &src.max_mana);
        src.hp = 45;
        src.stamina = 30;
        src.mana = 25;
        strcpy(src.player_name, names[i]);
        src.active_weapon_set = (uint8_t)i;
        src.inventory[1].bag_x = (int8_t)(i == 2u ? 7 : i);
        src.inventory[1].bag_y = (int8_t)(i == 2u ? 10 : i);
        free(dpk);
        dpk = NULL;
        CHECK(inq_classic_save_export_buf(&src, &slot, &dpk, &len, info));
        CHECK(inq_classic_save_import_buf(dpk, len, info, sizeof info, &dst, &meta));
        const struct inq_world_inv_item *placed = find_item(&dst, src.inventory[1].item_id);
        CHECK(dst.active_weapon_set == i && placed &&
              placed->bag_x == src.inventory[1].bag_x && placed->bag_y == src.inventory[1].bag_y);
        CHECK(dst.player_class == cls && dst.portrait_index == src.portrait_index &&
              dst.difficulty == src.difficulty && strcmp(dst.player_name, src.player_name) == 0);
        CHECK(dst.level == src.level && dst.str == src.str && dst.dex == src.dex &&
              dst.con == src.con && dst.intel == src.intel && dst.cha == src.cha);
        CHECK(dst.hp == 45 && dst.max_hp == src.max_hp && dst.max_hp > dst.hp);
        CHECK(dst.stamina == 30 && dst.max_stamina == src.max_stamina);
        CHECK(dst.mana == 25 && dst.max_mana == src.max_mana);
        CHECK(dst.gold == src.gold && dst.exp == src.exp && dst.reputation == src.reputation &&
              dst.tick == 0u && strcmp(dst.level_name, src.level_name) == 0);
        CHECK(dst.player_x == src.player_x && dst.player_y == src.player_y &&
              dst.player_dir == src.player_dir);
        CHECK(meta.mode == slot.mode && meta.saved_unix_sec == slot.saved_unix_sec &&
              meta.player_class == cls && meta.lang == INQ_LANG_EN &&
              strcmp(meta.label, src.player_name) == 0 && strcmp(meta.level_name, src.level_name) == 0);
        CHECK(meta.level == src.level && meta.hp == src.hp && meta.max_hp == src.max_hp &&
              meta.gold == src.gold && meta.tick == 0u);
        for (size_t j = 0u; j < INQ_EQUIP_COUNT; ++j)
            CHECK(strcmp(dst.equip[j], src.equip[j]) == 0);
        CHECK(dst.inventory_count == src.inventory_count);
        for (size_t j = 0u; j < src.inventory_count; ++j) {
            const struct inq_world_inv_item *expected = &src.inventory[j];
            const struct inq_world_inv_item *item = find_item(&dst, expected->item_id);
            CHECK(item && strcmp(item->vis_name, expected->vis_name) == 0 &&
                  item->count == expected->count && item->durability == expected->durability &&
                  item->max_durability == expected->max_durability && item->worn_count == expected->worn_count &&
                  item->durability_rem == expected->durability_rem &&
                  item->worn_unid_count == expected->worn_unid_count &&
                  item->worn_unid_durability == expected->worn_unid_durability &&
                  item->worn_unid_rem == expected->worn_unid_rem &&
                  item->unidentified == expected->unidentified &&
                  item->unidentified_count == expected->unidentified_count);
        }
        CHECK(dst.quest_count == 2u && dst.note_count == 1u);
        for (size_t j = 0u; j < dst.quest_count; ++j)
            CHECK(strcmp(dst.quests[j].id, quests[j].id) == 0 && dst.quests[j].state == quests[j].state);
        CHECK(strcmp(dst.notes[0].id, notes[0].id) == 0);
        CHECK(count_vars_with_scope(&dst, "") == 2u &&
              has_var(&dst, "_var_a", 42) && has_var(&dst, "_neg", -7));
        CHECK(count_vars_with_scope(&dst, "$eq_max") == 2u &&
              count_vars_with_scope(&dst, "$eq_dur") == 1u &&
              find_var(&dst, "$eq_max", "1", 28) && find_var(&dst, "$eq_dur", "1", 16) &&
              find_var(&dst, "$eq_max", "0", 40));
        CHECK(find_var(&dst, "$eq_mt0", "1", 0x02) && find_var(&dst, "$eq_mv0", "1", 5) &&
              find_var(&dst, "$inv_mt0", "lektvarmany", 0xf6) &&
              find_var(&dst, "$inv_mv0", "lektvarmany", 3));
        for (size_t j = 0u; j < sizeof inv_flags / sizeof inv_flags[0]; ++j) {
            const struct inq_world_script_var *flag = &inv_flags[j];
            CHECK(find_var(&dst, flag->scope, flag->name, flag->value));
        }
        CHECK(find_var(&dst, "$cl_time", "mis0", 0x9abc) &&
              find_var(&dst, "$cl_time", "mis1", 0x5678) &&
              find_var(&dst, "$cl_time", "mis2", 0x1234) &&
              find_var(&dst, "$cl_time", "mis3", 0));
        CHECK(find_var(&dst, "$cl_time", "ai0", 0xc5b1) &&
              find_var(&dst, "$cl_time", "ai1", 0) &&
              find_var(&dst, "$cl_time", "ai2", 0) &&
              find_var(&dst, "$cl_time", "ai3", 0));
        CHECK(inq_classic_save_export_buf(&dst, &slot, &dpk2, &len2, info));
        CHECK(inq_classic_save_import_buf(dpk2, len2, info, sizeof info, &dst, &meta));
        CHECK(dst.tick == 0u && meta.tick == 0u);
        CHECK(find_var(&dst, "$cl_qb", "q0", 0x1234) &&
              find_var(&dst, "$cl_qb", "q30", 0xabcd) &&
              find_var(&dst, "$cl_sp", "s0", 0x5678) &&
              find_var(&dst, "$cl_sp", "s39", 0xffff) &&
              find_var(&dst, "$cl_meta", "stance", 7));
        CHECK(find_var(&dst, "$cl_time", "mis0", 0x9abc) &&
              find_var(&dst, "$cl_time", "mis1", 0x5678) &&
              find_var(&dst, "$cl_time", "mis2", 0x1234) &&
              find_var(&dst, "$cl_time", "mis3", 0));
        CHECK(find_var(&dst, "$cl_time", "ai0", 0xc5b1) &&
              find_var(&dst, "$cl_time", "ai1", 0) &&
              find_var(&dst, "$cl_time", "ai2", 0) &&
              find_var(&dst, "$cl_time", "ai3", 0));
        CHECK(count_vars_with_scope(&dst, "$eq_max") == 2u &&
              count_vars_with_scope(&dst, "$eq_dur") == 1u &&
              find_var(&dst, "$eq_max", "1", 28) && find_var(&dst, "$eq_dur", "1", 16) &&
              find_var(&dst, "$eq_max", "0", 40));
        CHECK(find_var(&dst, "$eq_mt0", "1", 0x02) && find_var(&dst, "$eq_mv0", "1", 5) &&
              find_var(&dst, "$inv_mt0", "lektvarmany", 0xf6) &&
              find_var(&dst, "$inv_mv0", "lektvarmany", 3));
        free(dpk2);
        dpk2 = NULL;
    }
    const char tag[] = "gameType";
    uint8_t encoded_tag[2u * (sizeof tag - 1u)];
    for (size_t i = 0u; i < sizeof tag - 1u; ++i) {
        encoded_tag[2u * i] = (uint8_t)tag[i] ^ 0x4au;
        encoded_tag[2u * i + 1u] = 0x4au;
    }
    scratch = malloc(len);
    CHECK(scratch && len >= 6u + sizeof encoded_tag);
    memcpy(scratch, dpk, len);
    unsigned renamed = 0u;
    for (size_t i = 6u; i <= len - sizeof encoded_tag; ++i) {
        if (memcmp(scratch + i, encoded_tag, sizeof encoded_tag) == 0) {
            scratch[i + sizeof encoded_tag - 2u] = 'X' ^ 0x4au;
            ++renamed;
        }
    }
    CHECK(renamed == 2u);
    CHECK(!inq_classic_save_import_buf(scratch, len, info, sizeof info, &dst, &meta));
    CHECK(dst.player_x == 1234 && dst.quest_count == 2u);
    dpk[0] ^= 0xffu;
    CHECK(!inq_classic_save_import_buf(dpk, len, NULL, 0u, &dst, &meta));
    CHECK(dst.player_x == 1234 && dst.quest_count == 2u);

    struct inq_world_level_delta deltas[2] = {
        {.level_name = "alvaron_s", .kind = 1u, .map_index = 13u, .val = 1u},
        {.level_name = "alvaron_s", .kind = 1u, .map_index = 13u, .val = 1u}
    };
    struct inq_world_script_var sf = {"$haz", "cd", 30};
    struct inq_world_script_var mismatch = {"$inv_w", "velkasekera", 99};
    struct inq_world_npc npc = {
        .id = "bandita", .map_index = 13u, .hp = 1, .dead = true, .combat_state = INQ_NPC_DEAD
    };
    struct inq_world_save bad = src;
    bad.inventory_count = 1u;
    bad.inventory[0].count = 257u;
    CHECK(!inq_classic_save_export_buf(&bad, &slot, &rejected, &rejected_len, info));
    struct inq_world_script_var invalid_binary[][2] = {
        {{"$cl_qb", "q31", 1}}, {{"$cl_qb", "q01", 1}},
        {{"$cl_qb", "q0", -1}}, {{"$cl_qb", "q0", 65536}},
        {{"$cl_qb", "q0", 1}, {"$cl_qb", "q0", 2}},
        {{"$cl_sp", "s40", 1}}, {{"$cl_sp", "s00", 1}},
        {{"$cl_sp", "s0", -1}}, {{"$cl_sp", "s0", 65536}},
        {{"$cl_sp", "s0", 1}, {"$cl_sp", "s0", 2}},
        {{"$cl_meta", "other", 1}}, {{"$cl_meta", "stance", -1}},
        {{"$cl_meta", "stance", 1}, {"$cl_meta", "stance", 2}}
    };
    for (size_t i = 0u; i < sizeof invalid_binary / sizeof invalid_binary[0]; ++i) {
        bad = src;
        bad.script_flags = invalid_binary[i];
        bad.script_flag_count = invalid_binary[i][1].scope[0] ? 2u : 1u;
        CHECK(!inq_classic_save_export_buf(&bad, &slot, &rejected, &rejected_len, info));
    }
    bad = src;
    bad.level_deltas = deltas;
    bad.level_delta_count = 2u;
    CHECK(!inq_classic_save_export_buf(&bad, &slot, &rejected, &rejected_len, info));
    bad.level_delta_count = 1u;
    deltas[0].kind = 5u;
    CHECK(!inq_classic_save_export_buf(&bad, &slot, &rejected, &rejected_len, info));
    deltas[0].kind = 4u;
    deltas[0].val = 0u;
    CHECK(!inq_classic_save_export_buf(&bad, &slot, &rejected, &rejected_len, info));
    deltas[0].val = 1u;
    bad.npcs = &npc;
    bad.npc_count = 1u;
    npc.hp = 1; npc.max_hp = 1;
    npc.dead = false;
    npc.combat_state = INQ_NPC_IDLE;
    CHECK(!inq_classic_save_export_buf(&bad, &slot, &rejected, &rejected_len, info));

    bad = src;
    bad.npcs = &npc;
    bad.npc_count = 1u;
    npc.hp = 1; npc.max_hp = 1;
    npc.dead = true;
    npc.combat_state = INQ_NPC_DEAD;
    CHECK(!inq_classic_save_export_buf(&bad, &slot, &rejected, &rejected_len, info));

    npc.dead = false;
    npc.combat_state = INQ_NPC_IDLE;
    npc.x = 100;
    npc.x_q16 = 200LL * 65536LL;
    CHECK(!inq_classic_save_export_buf(&bad, &slot, &rejected, &rejected_len, info));

    bad = src;
    strcpy(bad.weapon_set_equip[0][0], "Tesak");
    bad.weapon_set_dur[0][0] = 29;
    bad.weapon_set_max_dur[0][0] = 28;
    CHECK(!inq_classic_save_export_buf(&bad, &slot, &rejected, &rejected_len, info));
    bad = src;
    bad.weapon_set_max_dur[0][0] = 28;
    CHECK(!inq_classic_save_export_buf(&bad, &slot, &rejected, &rejected_len, info));
    bad = src;
    strcpy(bad.weapon_set_equip[bad.active_weapon_set][0], "VelkaSekera");
    CHECK(!inq_classic_save_export_buf(&bad, &slot, &rejected, &rejected_len, info));
    bad = src;
    strcpy(bad.weapon_set_equip[(bad.active_weapon_set + 1u) % 3u][0], "../bad");
    CHECK(!inq_classic_save_export_buf(&bad, &slot, &rejected, &rejected_len, info));
    bad = src;
    strcpy(bad.quick_belt[1], "a/b");
    CHECK(!inq_classic_save_export_buf(&bad, &slot, &rejected, &rejected_len, info));

    bad = src;
    bad.projs[0].active = true;
    CHECK(!inq_classic_save_export_buf(&bad, &slot, &rejected, &rejected_len, info));
    bad = src;
    bad.buff_bless_ticks = 30u;
    CHECK(!inq_classic_save_export_buf(&bad, &slot, &rejected, &rejected_len, info));
    bad = src;
    bad.player_moving = true;
    CHECK(!inq_classic_save_export_buf(&bad, &slot, &rejected, &rejected_len, info));

    bad = src;
    bad.script_flags = &sf;
    bad.script_flag_count = 1u;
    CHECK(!inq_classic_save_export_buf(&bad, &slot, &rejected, &rejected_len, info));
    bad = src;
    bad.max_hp = src.max_hp + 50;
    CHECK(!inq_classic_save_export_buf(&bad, &slot, &rejected, &rejected_len, info));
    bad = src;
    bad.script_flags = &mismatch;
    bad.script_flag_count = 1u;
    CHECK(!inq_classic_save_export_buf(&bad, &slot, &rejected, &rejected_len, info));
    bad = src;
    bad.inventory[4].durability_rem = 2u;
    CHECK(!inq_classic_save_export_buf(&bad, &slot, &rejected, &rejected_len, info));
    struct inq_world_script_var orphan_dur = {"$eq_dur", "1", 16};
    struct inq_world_script_var over_dur[] = {{"$eq_max", "1", 28}, {"$eq_dur", "1", 29}};
    struct inq_world_script_var empty_slot_max = {"$eq_max", "8", 20};
    bad = src;
    bad.script_flags = &orphan_dur;
    bad.script_flag_count = 1u;
    strcpy(bad.weapon_set_equip[bad.active_weapon_set][0], bad.equip[INQ_EQUIP_WEAPON]);
    bad.weapon_set_dur[bad.active_weapon_set][0] = 15;
    bad.weapon_set_max_dur[bad.active_weapon_set][0] = 28;
    CHECK(inq_classic_save_export_buf(&bad, &slot, &rejected, &rejected_len, info));
    free(rejected);
    rejected = NULL;
    bad.weapon_set_dur[bad.active_weapon_set][0] = 0;
    bad.weapon_set_max_dur[bad.active_weapon_set][0] = 0;
    CHECK(!inq_classic_save_export_buf(&bad, &slot, &rejected, &rejected_len, info));
    bad = src;
    bad.script_flags = over_dur;
    bad.script_flag_count = sizeof over_dur / sizeof over_dur[0];
    CHECK(!inq_classic_save_export_buf(&bad, &slot, &rejected, &rejected_len, info));
    bad.script_flags = &empty_slot_max;
    bad.script_flag_count = 1u;
    CHECK(!inq_classic_save_export_buf(&bad, &slot, &rejected, &rejected_len, info));

    struct inq_world_script_var unpaired_mod = {"$inv_mt0", "pecet1", 0xfdu};
    struct inq_world_script_var out_of_range_mod[] = {
        {"$eq_mt0", "1", 256}, {"$eq_mv0", "1", 1}
    };
    struct inq_world_script_var orphan_mod[] = {
        {"$inv_mt0", "NoSuchItem", 0xfd}, {"$inv_mv0", "NoSuchItem", 32}
    };
    struct inq_world_script_var potion_mod[] = {
        {"$inv_mt0", "lektvarzivota", 0x02}, {"$inv_mv0", "lektvarzivota", 1}
    };
    bad.script_flags = &unpaired_mod;
    bad.script_flag_count = 1u;
    CHECK(!inq_classic_save_export_buf(&bad, &slot, &rejected, &rejected_len, info));
    bad.script_flags = out_of_range_mod;
    bad.script_flag_count = sizeof out_of_range_mod / sizeof out_of_range_mod[0];
    CHECK(!inq_classic_save_export_buf(&bad, &slot, &rejected, &rejected_len, info));
    bad.script_flags = orphan_mod;
    bad.script_flag_count = sizeof orphan_mod / sizeof orphan_mod[0];
    CHECK(!inq_classic_save_export_buf(&bad, &slot, &rejected, &rejected_len, info));
    bad.script_flags = potion_mod;
    bad.script_flag_count = sizeof potion_mod / sizeof potion_mod[0];
    CHECK(!inq_classic_save_export_buf(&bad, &slot, &rejected, &rejected_len, info));

    struct inq_world_script_var partial_time = {"$cl_time", "mis0", 1};
    struct inq_world_script_var bad_time_range[] = {
        {"$cl_time", "mis0", 0x10000}, {"$cl_time", "mis1", 0},
        {"$cl_time", "mis2", 0}, {"$cl_time", "mis3", 0}
    };
    bad = src;
    bad.script_flags = &partial_time;
    bad.script_flag_count = 1u;
    CHECK(!inq_classic_save_export_buf(&bad, &slot, &rejected, &rejected_len, info));
    bad.script_flags = bad_time_range;
    bad.script_flag_count = sizeof bad_time_range / sizeof bad_time_range[0];
    CHECK(!inq_classic_save_export_buf(&bad, &slot, &rejected, &rejected_len, info));

    bad = src;
    slot.mode = INQ_SAVE_MODE_ETERNAL;
    CHECK(!inq_classic_save_export_buf(&bad, &slot, &rejected, &rejected_len, info));
    slot.mode = INQ_SAVE_MODE_CLASSIC;

    src.tick = 1u;
    CHECK(inq_classic_save_export_buf(&src, &slot, &dpk2, &len2, info));
    size_t timer = after_masked_xml(dpk2, len2, "<misGameTime>");
    CHECK(timer != 0u && timer < len2 && dpk2[timer] == ('D' ^ 0x4au));
    dpk2[timer] = 'E' ^ 0x4au;
    unsigned char baseline[sizeof dst];
    memcpy(baseline, &dst, sizeof dst);
    CHECK(!inq_classic_save_import_buf(dpk2, len2, info, sizeof info, &dst, &meta));
    CHECK(memcmp(&dst, baseline, sizeof dst) == 0);
    result = 0;
cleanup:
    free(scratch);
    free(rejected);
    free(dpk2);
    free(dpk);
    inq_world_save_free(&dst);
    return result;
}

static int test_classic_equip_spill_and_durability(void)
{
    const struct raw_item equip[RAW_EQUIP_SLOTS] = {
        [0] = {.id = "Sipy", .cur = 20, .max = 20, .flags = 0x18, .mod0 = 0xff},
        [1] = {.id = "Prsten1", .cur = 15, .max = 20, .flags = 0x18, .mod0 = 0xff},
        [2] = {.id = "Prsten2", .cur = 10, .max = 20, .flags = 0x18, .mod0 = 0xff},
        [12] = {.id = "Spill", .cur = 10, .max = 20, .flags = 0x08, .mod0 = 0xff},
        [11] = {.id = "Lektvar", .flags = 0x18, .mod0 = 0xf5}
    };
    const struct raw_item worn_eq[RAW_EQUIP_SLOTS] = {
        [9] = {.id = "Tesak", .cur = 15, .max = 28, .flags = 0x18, .mod0 = 0xff}
    };
    const struct raw_item empty[RAW_EQUIP_SLOTS] = {0};
    const struct raw_item reverse[] = {
        {.id = "Tesak", .cur = 13, .max = 30, .flags = 0x18, .mod0 = 0xff},
        {.id = "tesak", .cur = 12, .max = 30, .flags = 0x18, .mod0 = 0xff}
    };
    const struct {
        size_t count;
        struct raw_item items[RAW_BACKPACK_SLOTS];
    } invalid[] = {
        {2u, {{"Tesak", 20, 30, 0x18, 0xff, 0, false, {0}, {0}},
              {"Tesak", 20, 40, 0x18, 0xff, 0, false, {0}, {0}}}},
        {2u, {{"Tesak", 10, 30, 0x18, 0xff, 0, false, {0}, {0}},
              {"Tesak", 25, 30, 0x18, 0xff, 0, false, {0}, {0}}}},
        {3u, {{"Tesak", 12, 30, 0x18, 0xff, 0, false, {0}, {0}},
              {"Tesak", 13, 30, 0x18, 0xff, 0, false, {0}, {0}},
              {"Tesak", 14, 30, 0x18, 0xff, 0, false, {0}, {0}}}},
        {1u, {{"Tesak", 65536, 30, 0x18, 0xff, 0, false, {0}, {0}}}},
        {1u, {{"Tesak", 5, 0, 0x18, 0xff, 0, false, {0}, {0}}}},
        {2u, {{"MagickySvitek", 0, 0, 0x18, 0xfd, 32, false, {0}, {0}},
              {"MagickySvitek", 0, 0, 0x18, 0xfd, 43, false, {0}, {0}}}},
        {1u, {{"Tesak", 20, 30, 0x18, 0xff, 7, true, {0xff, 0xff, 0xff, 0xff}, {0}}}}
    };
    struct inq_world_save dst = {0};
    struct inq_save_meta slot = {.mode = INQ_SAVE_MODE_CLASSIC};
    uint8_t info[INQ_CLASSIC_INFO_SIZE], *dpk = NULL;
    size_t len = 0u;
    uint8_t baseline[sizeof dst];
    struct inq_world_script_var baseline_flags[4];
    int result = 1;

    CHECK(import_raw_inventory(equip, NULL, 0u, &dst));
    CHECK(strcmp(dst.equip[INQ_EQUIP_RING], "Prsten1") == 0);
    CHECK(strcmp(dst.equip[INQ_EQUIP_RING2], "Prsten2") == 0 &&
          find_var(&dst, "$eq_max", "9", 20) && find_var(&dst, "$eq_dur", "9", 11));
    CHECK(find_item(&dst, "Sipy"));
    const struct inq_world_inv_item *ring = find_item(&dst, "Spill");
    CHECK(ring && ring->count == 1u && ring->durability == 10 && ring->max_durability == 20 &&
          ring->worn_count == 1u && ring->worn_unid_count == 1u && ring->unidentified);
    const struct inq_world_inv_item *potion = find_item(&dst, "LektvarZivota");
    CHECK(potion && potion->count == 1u);
    CHECK(inq_classic_save_export_buf(&dst, &slot, &dpk, &len, info));
    CHECK(inq_classic_save_import_buf(dpk, len, info, sizeof info, &dst, NULL));
    CHECK(strcmp(dst.equip[INQ_EQUIP_RING], "Prsten1") == 0 &&
          strcmp(dst.equip[INQ_EQUIP_RING2], "Prsten2") == 0 &&
          find_var(&dst, "$eq_max", "7", 20) && find_var(&dst, "$eq_dur", "7", 16) &&
          find_var(&dst, "$eq_max", "9", 20) && find_var(&dst, "$eq_dur", "9", 11));
    free(dpk);
    dpk = NULL;
    struct raw_item unidentified[RAW_EQUIP_SLOTS] = {0};
    unidentified[2] = equip[2];
    unidentified[2].flags = 0x08;
    CHECK(import_raw_inventory(unidentified, NULL, 0u, &dst));
    ring = find_item(&dst, "Prsten2");
    CHECK(!dst.equip[INQ_EQUIP_RING2][0] && ring && ring->count == 1u &&
          ring->durability == 10 && ring->max_durability == 20 &&
          ring->worn_count == 1u && ring->worn_unid_count == 1u && ring->unidentified);
    for (size_t i = 1u; i <= 10u; ++i) {
        if (i == 2u) continue;
        unidentified[i] = unidentified[2];
        unidentified[2] = (struct raw_item){0};
        CHECK(!import_raw_inventory(unidentified, NULL, 0u, &dst));
        unidentified[2] = unidentified[i];
        unidentified[i] = (struct raw_item){0};
    }

    CHECK(import_raw_inventory(worn_eq, NULL, 0u, &dst));
    CHECK(strcmp(dst.equip[INQ_EQUIP_WEAPON], "Tesak") == 0 &&
          find_var(&dst, "$eq_max", "1", 28) && find_var(&dst, "$eq_dur", "1", 16));
    CHECK(inq_classic_save_export_buf(&dst, &slot, &dpk, &len, info));
    CHECK(inq_classic_save_import_buf(dpk, len, info, sizeof info, &dst, NULL));
    CHECK(find_var(&dst, "$eq_max", "1", 28) && find_var(&dst, "$eq_dur", "1", 16));

    const struct raw_item worn_mod_eq[RAW_EQUIP_SLOTS] = {
        [9] = {"Tesak", 15, 28, 0x18, 0x02, 5, true, {0x14, 0xff, 0xff, 0xff}, {-3, 0, 0, 0}}
    };
    const struct raw_item mod_bp[2] = {
        {"MagickySvitek", 0, 0, 0x18, 0xfd, 32, false, {0}, {0}},
        {"Lektvar", 0, 0, 0x18, 0xf6, 3, true, {0xff, 0xff, 0xff, 0xff}, {0}}
    };
    const struct inq_world_script_var mod_flags[] = {
        {"$eq_max", "1", 28}, {"$eq_dur", "1", 16},
        {"$eq_mt0", "1", 0x02}, {"$eq_mv0", "1", 5},
        {"$eq_mt1", "1", 0x14}, {"$eq_mv1", "1", -3},
        {"$inv_mt0", "magickysvitek", 0xfd}, {"$inv_mv0", "magickysvitek", 32},
        {"$inv_mt0", "lektvarmany", 0xf6}, {"$inv_mv0", "lektvarmany", 3}
    };
    CHECK(import_raw_inventory(worn_mod_eq, mod_bp, 2u, &dst));
    for (size_t i = 0u; i < sizeof mod_flags / sizeof mod_flags[0]; ++i) {
        const struct inq_world_script_var *flag = &mod_flags[i];
        CHECK(find_var(&dst, flag->scope, flag->name, flag->value));
    }
    free(dpk);
    dpk = NULL;
    CHECK(inq_classic_save_export_buf(&dst, &slot, &dpk, &len, info));
    CHECK(inq_classic_save_import_buf(dpk, len, info, sizeof info, &dst, NULL));
    for (size_t i = 0u; i < sizeof mod_flags / sizeof mod_flags[0]; ++i) {
        const struct inq_world_script_var *flag = &mod_flags[i];
        CHECK(find_var(&dst, flag->scope, flag->name, flag->value));
    }

    const struct raw_item mixed_pot[2] = {
        {.id = "lektvar", .flags = 0x18, .mod0 = 0xf5},
        {.id = "LEKTVAR", .flags = 0x18, .mod0 = 0xf5}
    };
    CHECK(import_raw_inventory(empty, mixed_pot, sizeof mixed_pot / sizeof mixed_pot[0], &dst));
    CHECK(dst.inventory_count == 1u && strcmp(dst.inventory[0].item_id, "LektvarZivota") == 0 &&
          dst.inventory[0].count == 2u);

    struct inq_world_save pot_src = {
        .level_name = "hillbrandt", .player_class = INQ_CLASS_PALADIN, .level = 1,
        .str = 14, .dex = 12, .con = 14, .intel = 10, .cha = 10,
        .inventory_count = 1u, .inventory = {{.item_id = "lektvarzivota", .count = 2}}
    };
    inq_world_combat_calc_max_vitals(pot_src.player_class, pot_src.level,
                                     pot_src.str, pot_src.dex, pot_src.con, pot_src.intel,
                                     &pot_src.max_hp, &pot_src.max_stamina, &pot_src.max_mana);
    pot_src.hp = pot_src.max_hp;
    pot_src.stamina = pot_src.max_stamina;
    pot_src.mana = pot_src.max_mana;
    free(dpk);
    dpk = NULL;
    CHECK(inq_classic_save_export_buf(&pot_src, &slot, &dpk, &len, info));
    CHECK(inq_classic_save_import_buf(dpk, len, info, sizeof info, &dst, NULL));
    CHECK(dst.inventory_count == 1u && strcmp(dst.inventory[0].item_id, "LektvarZivota") == 0 &&
          dst.inventory[0].count == 2u);

    const struct raw_item excess[] = {
        {.id = "Tesak", .cur = 22, .max = 20, .flags = 0x19, .mod0 = 0xff}
    };
    CHECK(import_raw_inventory(empty, excess, 1u, &dst));
    const struct inq_world_inv_item *clamped = find_item(&dst, "Tesak");
    CHECK(clamped && clamped->durability == 20 && clamped->max_durability == 20);

    CHECK(import_raw_inventory(empty, reverse, sizeof reverse / sizeof reverse[0], &dst));
    CHECK(dst.inventory_count == 1u);
    const struct inq_world_inv_item *tesak = find_item(&dst, "Tesak");
    CHECK(tesak && tesak->count == 2u && tesak->worn_count == 2u && tesak->durability == 12 &&
          tesak->durability_rem == 1u && tesak->max_durability == 30);
    CHECK(dst.script_flag_count == sizeof baseline_flags / sizeof baseline_flags[0] &&
          dst.script_flags && find_var(&dst, "$player", "alignment", 50));
    memcpy(baseline, &dst, sizeof baseline);
    memcpy(baseline_flags, dst.script_flags, sizeof baseline_flags);
    for (size_t i = 0u; i < sizeof invalid / sizeof invalid[0]; ++i) {
        CHECK(memcmp(&dst, baseline, sizeof baseline) == 0 &&
              memcmp(dst.script_flags, baseline_flags, sizeof baseline_flags) == 0);
        CHECK(!import_raw_inventory(empty, invalid[i].items, invalid[i].count, &dst));
        CHECK(memcmp(&dst, baseline, sizeof baseline) == 0 &&
              memcmp(dst.script_flags, baseline_flags, sizeof baseline_flags) == 0);
    }
    const struct raw_item unid_eq[RAW_EQUIP_SLOTS] = {
        [9] = {.id = "Tesak", .cur = 15, .max = 28, .flags = 0x08, .mod0 = 0xff}
    };
    CHECK(!import_raw_inventory(unid_eq, NULL, 0u, &dst));
    CHECK(memcmp(&dst, baseline, sizeof baseline) == 0 &&
          memcmp(dst.script_flags, baseline_flags, sizeof baseline_flags) == 0);
    result = 0;
cleanup:
    free(dpk);
    inq_world_save_free(&dst);
    return result;
}

#if defined(__linux__)
struct temp_slot {
    char *root, *slot, *dpk, *info;
};

static bool make_temp_slot(struct temp_slot *tmp)
{
    const char *dir = getenv("TMPDIR");
    if (!dir || !*dir)
        dir = "/tmp";
    char *root = join_path(dir, "inq-classic-XXXXXX");
    if (!root || !mkdtemp(root)) {
        free(root);
        return false;
    }
    tmp->root = root;
    tmp->slot = join_path(root, "slot");
    if (!tmp->slot)
        return false;
    tmp->dpk = join_path(tmp->slot, "save.dpk");
    tmp->info = join_path(tmp->slot, "info.dat");
    return tmp->dpk && tmp->info;
}

static void remove_temp_slot(struct temp_slot *tmp)
{
    if (tmp->info)
        (void)unlink(tmp->info);
    if (tmp->dpk)
        (void)unlink(tmp->dpk);
    if (tmp->slot)
        (void)rmdir(tmp->slot);
    if (tmp->root)
        (void)rmdir(tmp->root);
    free(tmp->info);
    free(tmp->dpk);
    free(tmp->slot);
    free(tmp->root);
}

static bool write_text(const char *path, const char *contents)
{
    FILE *file = fopen(path, "wb");
    if (!file)
        return false;
    bool ok = fputs(contents, file) != EOF;
    return fclose(file) == 0 && ok;
}
#endif

static int test_classic_disk_and_probes(void)
{
#if defined(__linux__)
    struct temp_slot tmp = {0};
    struct inq_world_save src = {
        .level_name = "hillbrandt", .player_class = INQ_CLASS_PALADIN, .level = 1,
        .str = 20, .dex = 16, .con = 20, .intel = 20, .cha = 10,
        .hp = 80, .stamina = 75, .mana = 60, .player_x = 1234
    };
    struct inq_world_save dst = {0};
    struct inq_drpk *arc = NULL;
    DIR *dir = NULL;
    uint8_t *entry = NULL;
    char *link = NULL, *native = NULL, *extra = NULL;
    unsigned found = 0u;
    int result = 1;

    inq_world_combat_calc_max_vitals(src.player_class, src.level, src.str, src.dex, src.con, src.intel,
                                     &src.max_hp, &src.max_stamina, &src.max_mana);
    CHECK(make_temp_slot(&tmp));
    CHECK(inq_classic_save_export_dir(tmp.slot, &src, NULL));
    CHECK(inq_classic_save_probe_path(tmp.slot) && inq_classic_save_probe_path(tmp.dpk));
    CHECK(inq_drpk_open(tmp.dpk, &arc) == INQ_VFS_OK);
    CHECK(inq_drpk_entry_count(arc) == 3u);
    char prev[128] = "";
    for (size_t i = 0u; i < inq_drpk_entry_count(arc); ++i) {
        char path[128];
        size_t len = 0u;
        CHECK(inq_drpk_entry_path(arc, i, path, sizeof path) == INQ_VFS_OK);
        if (i > 0u)
            CHECK(strcmp(prev, path) < 0);
        strcpy(prev, path);
        CHECK(inq_drpk_read_entry(arc, i, &entry, &len, NULL) == INQ_VFS_OK && len > 0u);
        if (strcmp(path, "being_0.stt") == 0)
            found |= 1u;
        else if (strcmp(path, "level_.sta") == 0)
            found |= 2u;
        else if (strcmp(path, "main_save_data.dat") == 0)
            found |= 4u;
        free(entry);
        entry = NULL;
    }
    CHECK(found == 7u);
    CHECK(inq_classic_save_import_path(tmp.slot, &dst, NULL) && dst.player_x == src.player_x);
    CHECK(dst.hp == src.hp && dst.max_hp == src.max_hp &&
          dst.stamina == src.stamina && dst.max_stamina == src.max_stamina &&
          dst.mana == src.mana && dst.max_mana == src.max_mana);
    CHECK(inq_classic_save_import_path(tmp.dpk, &dst, NULL) && dst.player_x == src.player_x);
    struct inq_world_save src2 = src;
    strcpy(src2.level_name, "alvaron_s");
    src2.player_x = 5678;
    CHECK(inq_classic_save_export_dir(tmp.slot, &src2, NULL));
    CHECK(inq_classic_save_import_path(tmp.slot, &dst, NULL) &&
          strcmp(dst.level_name, "alvaron_s") == 0 && dst.player_x == 5678);
    dir = opendir(tmp.root);
    CHECK(dir);
    const char prefix[] = ".classic-slot-";
    struct dirent *ent;
    errno = 0;
    while ((ent = readdir(dir)) != NULL)
        CHECK(strncmp(ent->d_name, prefix, sizeof prefix - 1u) != 0);
    CHECK(errno == 0);
    int close_result = closedir(dir);
    dir = NULL;
    CHECK(close_result == 0);
    extra = join_path(tmp.slot, "extra.txt");
    CHECK(extra && write_text(extra, "keep"));
    CHECK(!inq_classic_save_export_dir(tmp.slot, &src, NULL));
    CHECK(inq_classic_save_import_path(tmp.slot, &dst, NULL) &&
          strcmp(dst.level_name, "alvaron_s") == 0 && dst.player_x == 5678);
    CHECK(access(extra, F_OK) == 0);
    CHECK(unlink(extra) == 0);
    free(extra);
    extra = NULL;
    link = join_path(tmp.root, "slot-link");
    native = join_path(tmp.root, "native.inqs");
    CHECK(link && native && symlink("slot", link) == 0 && write_text(native, "INQS..."));
    const char *const invalid[] = {link, native};
    for (size_t i = 0u; i < sizeof invalid / sizeof invalid[0]; ++i) {
        CHECK(!inq_classic_save_probe_path(invalid[i]));
        CHECK(!inq_classic_save_import_path(invalid[i], &dst, NULL));
        CHECK(!inq_classic_save_export_dir(invalid[i], &src, NULL));
    }
    CHECK(write_text(tmp.info, "corrupt"));
    CHECK(!inq_classic_save_import_path(tmp.slot, &dst, NULL));
    CHECK(!inq_classic_save_import_path(tmp.dpk, &dst, NULL));
    CHECK(unlink(tmp.info) == 0);
    CHECK(inq_classic_save_import_path(tmp.dpk, &dst, NULL) && dst.player_x == src2.player_x);
    result = 0;
cleanup:
    free(entry);
    if (dir)
        (void)closedir(dir);
    if (arc)
        inq_drpk_close(arc);
    if (extra)
        (void)unlink(extra);
    if (native)
        (void)unlink(native);
    if (link)
        (void)unlink(link);
    free(extra);
    free(native);
    free(link);
    remove_temp_slot(&tmp);
    inq_world_save_free(&dst);
    return result;
#else
    return 0;
#endif
}

#if defined(__linux__)
static bool played_npc_matches(const struct inq_world_npc *a, const struct inq_world_npc *b)
{
    return a->x == b->x && a->y == b->y && a->home_x == b->home_x && a->home_y == b->home_y &&
           a->dir == b->dir && a->moving == b->moving && a->combat_state == b->combat_state &&
           a->hostile == b->hostile && a->dead == b->dead && a->anim_tick == b->anim_tick &&
           a->wait_ticks == b->wait_ticks && a->ai_flags == b->ai_flags &&
           a->chr_index == b->chr_index && a->level == b->level && a->alignment == b->alignment &&
           a->hp == b->hp && a->max_hp == b->max_hp && a->attack_min == b->attack_min &&
           a->attack_max == b->attack_max && a->armor == b->armor && a->exp_gain == b->exp_gain &&
           a->min_money == b->min_money && a->max_money == b->max_money &&
           a->vis_range == b->vis_range && a->state_ticks == b->state_ticks &&
           a->attack_cd == b->attack_cd && a->x_q16 == b->x_q16 && a->y_q16 == b->y_q16 &&
           a->wp_index == b->wp_index && a->map_index == b->map_index &&
           strcmp(a->id, b->id) == 0 && strcmp(a->vis_name, b->vis_name) == 0 &&
           strcmp(a->dialogue, b->dialogue) == 0;
}

static bool played_state_matches(const struct inq_world_save *save,
                                 const struct inq_world_save *expected)
{
    const struct inq_world_script_var flags[] = {
        {"$cl_time", "mis0", 0x9abc}, {"$cl_time", "mis1", 0x5678},
        {"$cl_time", "mis2", 0x1234}, {"$cl_time", "mis3", 0},
        {"$cl_time", "ai0", 0xc5b1}, {"$cl_time", "ai1", 0},
        {"$cl_time", "ai2", 0}, {"$cl_time", "ai3", 0},
        {"$cl_qb", "q0", 0x1234}, {"$cl_qb", "q30", 0xabcd},
        {"$cl_sp", "s0", 0x5678}, {"$cl_meta", "stance", 7}
    };
    if (save->tick != 915u || save->active_weapon_set != 1u)
        return false;
    for (size_t i = 0u; i < sizeof flags / sizeof flags[0]; ++i)
        if (!find_var(save, flags[i].scope, flags[i].name, flags[i].value))
            return false;
    for (size_t s = 0u; s < 3u; ++s)
        for (size_t h = 0u; h < 2u; ++h)
            if (strcmp(save->weapon_set_equip[s][h], expected->weapon_set_equip[s][h]) ||
                save->weapon_set_dur[s][h] != expected->weapon_set_dur[s][h] ||
                save->weapon_set_max_dur[s][h] != expected->weapon_set_max_dur[s][h])
                return false;
    for (size_t i = 0u; i < 5u; ++i)
        if (strcmp(save->quick_belt[i], expected->quick_belt[i]))
            return false;
    return true;
}

static bool has_delta(const struct inq_world_save *save, const struct inq_world_level_delta *d)
{
    for (size_t i = 0u; i < save->level_delta_count; ++i) {
        const struct inq_world_level_delta *p = &save->level_deltas[i];
        if (!strcmp(p->level_name, d->level_name) && p->kind == d->kind &&
            p->map_index == d->map_index && p->val == d->val)
            return true;
    }
    return false;
}

#endif

static int test_classic_played_state_roundtrip(void)
{
#if defined(__linux__)
    struct temp_slot tmp = {0};
    struct inq_world_level_delta deltas[] = {
        {"alvaron_s", 0u, 1u, 1u}, {"alvaron_s", 1u, 2u, 1u},
        {"alvaron_s", 2u, 3u, 1u}, {"hillbrandt", 3u, 4u, 1u},
        {"hillbrandt", 4u, 5u, 1u}
    };
    struct inq_world_npc npcs[] = {
        {.map_index = 42u, .x = 100, .y = -75, .x_q16 = 100LL * 65536 + 16384,
         .y_q16 = -75LL * 65536 - 32768 + 1, .home_x = 90, .home_y = -80,
         .dir = 3u, .moving = false, .combat_state = INQ_NPC_DEAD, .hostile = true,
         .dead = true, .hp = 0, .max_hp = 120, .level = 7, .alignment = -2,
         .attack_min = 4, .attack_max = 13, .armor = 5, .exp_gain = 33,
         .min_money = 2, .max_money = 9, .vis_range = 40, .chr_index = 8,
         .wp_index = 12u, .ai_flags = 0x1234u, .anim_tick = 17u, .wait_ticks = 23u,
         .state_ticks = 0u, .attack_cd = 6u, .id = "dead_npc", .vis_name = "Fallen",
         .dialogue = "dead_dialogue"},
        {.map_index = 43u, .x = -120, .y = 81, .x_q16 = -120LL * 65536 + 32768,
         .y_q16 = 81LL * 65536 + 32767, .home_x = -130, .home_y = 70,
         .dir = 6u, .moving = true, .combat_state = INQ_NPC_IDLE, .hostile = true,
         .dead = false, .hp = 47, .max_hp = 105, .level = 9, .alignment = 3,
         .attack_min = 6, .attack_max = 19, .armor = 8, .exp_gain = 51,
         .min_money = 4, .max_money = 15, .vis_range = 55, .chr_index = 11,
         .wp_index = 7u, .ai_flags = 0x5678u, .anim_tick = 31u, .wait_ticks = 13u,
         .state_ticks = 5u, .attack_cd = 9u, .id = "living_npc", .vis_name = "Wounded",
         .dialogue = "living_dialogue"}
    };
    struct inq_world_script_var flags[] = {
        {"$cl_time", "mis0", 0x9abc}, {"$cl_time", "mis1", 0x5678},
        {"$cl_time", "mis2", 0x1234}, {"$cl_time", "mis3", 0},
        {"$cl_time", "ai0", 0xc5b1}, {"$cl_time", "ai1", 0},
        {"$cl_time", "ai2", 0}, {"$cl_time", "ai3", 0},
        {"$cl_qb", "q0", 0x1234}, {"$cl_qb", "q30", 0xabcd},
        {"$cl_sp", "s0", 0x5678}, {"$cl_meta", "stance", 7}
    };
    struct inq_world_save src = {
        .player_class = INQ_CLASS_PALADIN, .level_name = "alvaron_s", .level = 1,
        .str = 20, .dex = 16, .con = 20, .intel = 20, .cha = 10,
        .hp = 80, .stamina = 75, .mana = 60, .tick = 915u, .active_weapon_set = 1u,
        .equip = {[INQ_EQUIP_WEAPON] = "Tesak", [INQ_EQUIP_SHIELD] = "KruhovyStit"},
        .weapon_set_equip = {{"VelkaSekera", ""}, {"Tesak", "KruhovyStit"},
                             {"BojovaHul", "PestniStit"}},
        .weapon_set_dur = {{18, 0}, {15, 12}, {22, 10}},
        .weapon_set_max_dur = {{30, 0}, {28, 20}, {25, 20}},
        .quick_belt = {"LektvarZivota", "LektvarMany", "LektvarStaminy", "Pecet1", ""},
        .level_deltas = deltas, .level_delta_count = sizeof deltas / sizeof deltas[0],
        .npcs = npcs, .npc_count = sizeof npcs / sizeof npcs[0], .script_flags = flags,
        .script_flag_count = sizeof flags / sizeof flags[0]
    };
    struct inq_world_save dst = {0}, dst2 = {0};
    struct inq_save_meta meta = {0};
    struct inq_drpk *arc = NULL;
    uint8_t *dpk = NULL, info[INQ_CLASSIC_INFO_SIZE];
    size_t len = 0u;
    int result = 1;
    const char *const paths[] = {"being_0.stt", "inq_played.dat", "level_.sta", "main_save_data.dat"};
    const struct inq_world_level_delta death = {"alvaron_s", 4u, 42u, 1u};

    inq_world_combat_calc_max_vitals(src.player_class, src.level, src.str, src.dex, src.con, src.intel,
                                     &src.max_hp, &src.max_stamina, &src.max_mana);
    CHECK(make_temp_slot(&tmp));
    CHECK(inq_classic_save_export_dir(tmp.slot, &src, NULL));
    CHECK(inq_drpk_open(tmp.dpk, &arc) == INQ_VFS_OK);
    CHECK(inq_drpk_entry_count(arc) == 4u);
    for (size_t i = 0u; i < 4u; ++i) {
        char path[128];
        CHECK(inq_drpk_entry_path(arc, i, path, sizeof path) == INQ_VFS_OK);
        CHECK(strcmp(path, paths[i]) == 0 && (i == 0u || strcmp(paths[i - 1u], path) < 0));
    }
    CHECK(inq_classic_save_import_path(tmp.slot, &dst, &meta));
    CHECK(dst.npc_count == src.npc_count);
    CHECK(meta.tick == 915u && played_state_matches(&dst, &src));
    CHECK(dst.level_delta_count == src.level_delta_count + 1u && has_delta(&dst, &death));
    for (size_t i = 0u; i < src.level_delta_count; ++i)
        CHECK(has_delta(&dst, &deltas[i]));
    CHECK(inq_classic_save_export_buf(&dst, &meta, &dpk, &len, info));
    CHECK(inq_classic_save_import_buf(dpk, len, info, sizeof info, &dst2, NULL));
    CHECK(dst2.npc_count == src.npc_count);
    for (size_t i = 0u; i < src.npc_count; ++i)
        CHECK(played_npc_matches(&dst.npcs[i], &src.npcs[i]) &&
              played_npc_matches(&dst2.npcs[i], &src.npcs[i]));
    CHECK(played_state_matches(&dst2, &src) && dst2.level_delta_count == dst.level_delta_count);
    for (size_t i = 0u; i < dst.level_delta_count; ++i)
        CHECK(has_delta(&dst2, &dst.level_deltas[i]));
    size_t pos = 0u;
    for (size_t i = 6u; i + 5u <= len; ++i) {
        if (dpk[i] == ('I' ^ 0x4au) && dpk[i + 1u] == ('N' ^ 0x4au) &&
            dpk[i + 2u] == ('Q' ^ 0x4au) && dpk[i + 3u] == ('P' ^ 0x4au)) {
            pos = i;
            break;
        }
    }
    CHECK(pos != 0u && dpk[pos + 4u] == (1u ^ 0x4au));
    dpk[pos + 4u] = 2u ^ 0x4au;
    unsigned char baseline[sizeof dst2];
    memcpy(baseline, &dst2, sizeof dst2);
    CHECK(!inq_classic_save_import_buf(dpk, len, info, sizeof info, &dst2, NULL));
    CHECK(memcmp(baseline, &dst2, sizeof dst2) == 0);
    CHECK(played_state_matches(&dst2, &src) && dst2.level_delta_count == dst.level_delta_count);
    for (size_t i = 0u; i < dst.level_delta_count; ++i)
        CHECK(has_delta(&dst2, &dst.level_deltas[i]));
    result = 0;
cleanup:
    free(dpk);
    if (arc)
        inq_drpk_close(arc);
    inq_world_save_free(&dst2);
    inq_world_save_free(&dst);
    remove_temp_slot(&tmp);
    return result;
#else
    return 0;
#endif
}


static int test_classic_mounted_live_world(void)
{
#if defined(__linux__)
    const char *gd = probe_gamedata_dir();
    if (!gd)
        return 0;
    struct temp_slot tmp = {0};
    struct inq_world *w = calloc(1u, sizeof *w), *w2 = NULL, *w3 = NULL;
    struct inq_world_save src = {0}, dst = {0}, src2 = {0}, dst2 = {0};
    const struct inq_world_create_opts opts = {
        .level_name = "hillbrandt", .player_class = INQ_CLASS_PRIEST
    };
    int result = 1;

    CHECK(w && make_temp_slot(&tmp));
    CHECK(inq_world_init_ex(w, gd, &opts, VIEW_W, VIEW_H));
    CHECK(strcmp(w->equip[INQ_EQUIP_WEAPON], "BojovaHul") == 0);
    int32_t eq_dur = 0, eq_max = 0;
    (void)inq_world_get_equip_durability(w, INQ_EQUIP_WEAPON, &eq_dur, &eq_max);
    CHECK(eq_max > 12);
    const int32_t expected_eq_max = eq_max;
    CHECK(inq_world_set_equip_durability(w, INQ_EQUIP_WEAPON, 10, eq_max));
    CHECK(inq_world_script_var_set(w, "$eq_max", "1", eq_max));
    w->gold = 777;
    w->str = 19;
    int32_t drv_hp, drv_sta, drv_mana;
    inq_world_combat_calc_max_vitals(w->player_class, w->level, w->str, w->dex, w->con, w->intel,
                                     &drv_hp, &drv_sta, &drv_mana);
    CHECK(inq_world_script_var_set(w, "", "_classic_test_flag", 99));
    w->hp = 35;
    w->mana = 40;
    w->stamina = 50;
    const int32_t expected_max_stamina = w->stamina > drv_sta ? w->stamina : drv_sta;
    w->max_hp = drv_hp;
    w->max_mana = drv_mana;
    w->max_stamina = expected_max_stamina;
    CHECK(inq_world_add_inventory(w, "Tesak", NULL, 3u));
    CHECK(inq_world_add_inventory(w, "PestniStit", NULL, 1u));
    size_t tesak_idx = w->inventory_count, shield_idx = w->inventory_count;
    for (size_t i = 0u; i < w->inventory_count; ++i) {
        if (strcmp(w->inventory[i].item_id, "Tesak") == 0)
            tesak_idx = i;
        if (strcmp(w->inventory[i].item_id, "PestniStit") == 0)
            shield_idx = i;
    }
    CHECK(tesak_idx < w->inventory_count && shield_idx < w->inventory_count);
    CHECK(w->inventory[tesak_idx].max_durability > 15);
    const int32_t tesak_max = w->inventory[tesak_idx].max_durability;
    const int32_t shield_max = w->inventory[shield_idx].max_durability;
    CHECK(inq_world_set_inv_id_worn_pool(w, tesak_idx, 2u, 12, 1u));
    CHECK(inq_world_set_inv_unidentified(w, shield_idx, true));
    CHECK(inq_world_save_capture(w, &src));
    CHECK(inq_classic_save_export_dir(tmp.slot, &src, NULL));
    CHECK(inq_classic_save_import_path(tmp.slot, &dst, NULL));
    inq_world_destroy(w);
    free(w);
    w = NULL;
    w2 = calloc(1u, sizeof *w2);
    CHECK(w2 && inq_world_init_from_save(w2, gd, &dst, VIEW_W, VIEW_H));
    CHECK(w2->hp == 35 && w2->max_hp == drv_hp && w2->mana == 40 && w2->max_mana == drv_mana &&
          w2->stamina == 50 && w2->max_stamina == expected_max_stamina);
    for (unsigned i = 0u; i < 5u; ++i)
        inq_world_step(w2, VIEW_W, VIEW_H);
    CHECK(inq_world_get_equip_durability(w2, INQ_EQUIP_WEAPON, &eq_dur, &eq_max) &&
          eq_dur == 10 && eq_max == expected_eq_max);
    const struct inq_world_inv_item *tesak = NULL, *shield = NULL;
    for (size_t i = 0u; i < w2->inventory_count; ++i) {
        const struct inq_world_inv_item *item = &w2->inventory[i];
        if (strcmp(item->item_id, "Tesak") == 0)
            tesak = item;
        if (strcmp(item->item_id, "PestniStit") == 0)
            shield = item;
    }
    CHECK(tesak && tesak->count == 3u && tesak->max_durability == tesak_max &&
          tesak->worn_count == 2u && tesak->durability == 12 && tesak->durability_rem == 1u);
    CHECK(shield && shield->count == 1u && shield->max_durability == shield_max &&
          shield->unidentified && shield->unidentified_count == 1u);
    CHECK(w2->player_class == INQ_CLASS_PRIEST && w2->gold == 777 && w2->str == 19);
    CHECK(w2->max_hp == drv_hp && w2->max_mana == drv_mana &&
          w2->max_stamina == expected_max_stamina);
    CHECK(inq_world_script_var_get(w2, "", "_classic_test_flag") == 99);
    for (unsigned i = 0u; i < 15u; ++i)
        inq_world_step(w2, VIEW_W, VIEW_H);
    CHECK(w2->tick == 20u && w2->tick > 0u);
    CHECK(inq_world_set_weapon_set(w2, 1u));
    strcpy(w2->weapon_set_equip[1][0], "Tesak");
    w2->weapon_set_dur[1][0] = 12;
    w2->weapon_set_max_dur[1][0] = tesak_max;
    /* Switching away synchronizes the active equipment into the set. */
    strcpy(w2->equip[INQ_EQUIP_WEAPON], "Tesak");
    CHECK(inq_world_set_equip_durability(w2, INQ_EQUIP_WEAPON, 12, tesak_max));
    CHECK(inq_world_set_weapon_set(w2, 0u));
    CHECK(w2->inventory_count > 0u && inq_world_quick_belt_assign(w2, 0u, 0u));
    size_t victim = 0u;
    CHECK(victim < w2->npc_count && !w2->npcs[victim].dead &&
          w2->npcs[victim].map_index < w2->level_map.npc_count);
    size_t victim_mi = w2->npcs[victim].map_index;
    CHECK(inq_world_combat_record_death_delta(w2, victim_mi));
    w2->npcs[victim].dead = true;
    w2->npcs[victim].hp = 0;
    w2->npcs[victim].combat_state = INQ_NPC_DEAD;
    w2->npcs[victim].moving = false;
    w2->npcs[victim].state_ticks = 0;
    size_t survivor = 0u;
    while (survivor < w2->npc_count &&
           (survivor == victim || w2->npcs[survivor].dead || w2->npcs[survivor].max_hp <= 1 ||
            w2->npcs[survivor].map_index >= w2->level_map.npc_count))
        ++survivor;
    CHECK(survivor < w2->npc_count);
    w2->npcs[survivor].hp = w2->npcs[survivor].max_hp - 1;
    w2->npcs[survivor].moving = true;
    const struct inq_world_npc expected_survivor = w2->npcs[survivor];
    const struct inq_world_npc expected_victim = w2->npcs[victim];
    CHECK(inq_world_save_capture(w2, &src2));
    CHECK(inq_classic_save_export_dir(tmp.slot, &src2, NULL));
    CHECK(inq_classic_save_import_path(tmp.slot, &dst2, NULL));
    w3 = calloc(1u, sizeof *w3);
    CHECK(w3);
    strcpy(dst2.weapon_set_equip[1][0], "KruhovyStit");
    CHECK(!inq_world_init_from_save(w3, gd, &dst2, VIEW_W, VIEW_H));
    strcpy(dst2.weapon_set_equip[1][0], "Tesak");
    strcpy(dst2.quick_belt[1], "UnknownBeltItem");
    CHECK(!inq_world_init_from_save(w3, gd, &dst2, VIEW_W, VIEW_H));
    dst2.quick_belt[1][0] = '\0';
    CHECK(inq_world_init_from_save(w3, gd, &dst2, VIEW_W, VIEW_H));
    CHECK(w3->tick == src2.tick && strcmp(w3->weapon_set_equip[1][0], "Tesak") == 0 &&
          w3->weapon_set_dur[1][0] == 12 && w3->quick_belt[0][0] != '\0');
    bool found_dead = false, found_survivor = false;
    for (size_t i = 0u; i < w3->npc_count; ++i) {
        const struct inq_world_npc *n = &w3->npcs[i];
        if (n->map_index == victim_mi) {
            CHECK(n->dead && n->hp == expected_victim.hp && n->x == expected_victim.x &&
                  n->y == expected_victim.y && n->moving == expected_victim.moving);
            found_dead = true;
        }
        if (n->map_index == expected_survivor.map_index) {
            CHECK(!n->dead && n->hp == expected_survivor.hp && n->x == expected_survivor.x &&
                  n->y == expected_survivor.y && n->moving == expected_survivor.moving);
            found_survivor = true;
        }
    }
    CHECK(found_dead && found_survivor);
    result = 0;
cleanup:
    if (w)
        inq_world_destroy(w);
    if (w2)
        inq_world_destroy(w2);
    if (w3)
        inq_world_destroy(w3);
    free(w);
    free(w2);
    free(w3);
    inq_world_save_free(&src2);
    inq_world_save_free(&dst2);
    inq_world_save_free(&src);
    inq_world_save_free(&dst);
    remove_temp_slot(&tmp);
    return result;
#else
    return 0;
#endif
}

static int test_classic_real_fixture(void)
{
    const char *path = getenv("INQ_CLASSIC_SAVE_FIXTURE");
    if (!path || !*path)
        return 0;
    const char *gd = probe_gamedata_dir();
    const char *const items[] = {
        "LektvarZivota", "LektvarMany", "LektvarStaminy", "Pecet1", "MagickySvitek"
    };
    const char *const skills[] = {
        "magic_divine", "magic_true_faith", "melee", "ranged", "armor", "perception",
        "shield", "smithing", "identification"
    };
    struct inq_world_save save = {0}, save2 = {0};
    struct inq_save_meta meta;
    struct inq_world *w = NULL;
    uint8_t info[INQ_CLASSIC_INFO_SIZE], *dpk = NULL;
    size_t len = 0u;
    int result = 1;

    CHECK(inq_classic_save_probe_path(path));
    CHECK(inq_classic_save_import_path(path, &save, &meta));
    CHECK(save.tick == 0u && meta.tick == 0u);
    CHECK(find_var(&save, "$cl_time", "mis0", 0x14d8) &&
          find_var(&save, "$cl_time", "mis1", 0x03b5) &&
          find_var(&save, "$cl_time", "mis2", 0) && find_var(&save, "$cl_time", "mis3", 0));
    CHECK(find_var(&save, "$cl_time", "ai0", 0xc5b1) && find_var(&save, "$cl_time", "ai1", 0) &&
          find_var(&save, "$cl_time", "ai2", 0) && find_var(&save, "$cl_time", "ai3", 0));
    CHECK(meta.mode == INQ_SAVE_MODE_CLASSIC && save.player_class == INQ_CLASS_PALADIN);
    CHECK(strcmp(save.level_name, "hillbrandt") == 0 && save.player_x == 7610 && save.player_y == 6160);
    CHECK(save.str == 15 && save.dex == 10 && save.con == 10 && save.intel == 8 && save.cha == 7);
    CHECK(save.level == 1 && save.gold == 0 && save.portrait_index == 0u);
    CHECK(find_var(&save, "$player", "alignment", 50));
    CHECK(find_var(&save, "$ms", "divine", 1) && find_var(&save, "$ms", "true_faith", 1));
    for (size_t i = 0u; i < sizeof skills / sizeof skills[0]; ++i)
        CHECK(find_var(&save, "$skill", skills[i], 1));
    CHECK(save.hp == 60 && save.max_hp == 60 && save.mana == 40 && save.max_mana == 40 &&
          save.stamina == 53 && save.max_stamina == 53);
    CHECK(strcmp(save.equip[INQ_EQUIP_WEAPON], "Tesak") == 0 &&
          strcmp(save.equip[INQ_EQUIP_SHIELD], "PestniStit") == 0);
    CHECK(find_var(&save, "$eq_max", "1", 28) && find_var(&save, "$eq_max", "2", 20));
    CHECK(save.inventory_count == 5u);
    CHECK(strcmp(save.inventory[0].item_id, "LektvarMany") == 0 &&
          strcmp(save.inventory[1].item_id, "LektvarStaminy") == 0 &&
          strcmp(save.inventory[2].item_id, "LektvarZivota") == 0);
    for (size_t i = 0u; i < sizeof items / sizeof items[0]; ++i)
        CHECK(find_item(&save, items[i]));
    CHECK(has_var(&save, "_vislevel_hillbrandt", 1));
    CHECK(find_var(&save, "$inv_mt0", "lektvarstaminy", 0xf7) &&
          find_var(&save, "$inv_mv0", "lektvarstaminy", 3));
    CHECK(find_var(&save, "$inv_mt0", "lektvarzivota", 0xf5) &&
          find_var(&save, "$inv_mv0", "lektvarzivota", 3));
    CHECK(find_var(&save, "$inv_mt0", "magickysvitek", 0xfd) &&
          find_var(&save, "$inv_mv0", "magickysvitek", 32));
    CHECK(inq_classic_save_export_buf(&save, &meta, &dpk, &len, info));
    CHECK(inq_classic_save_import_buf(dpk, len, info, sizeof info, &save2, NULL));
    CHECK(save2.tick == 0u);
    CHECK(save2.gold == 0 && save2.portrait_index == 0u);
    CHECK(find_var(&save2, "$player", "alignment", 50));
    CHECK(find_var(&save2, "$ms", "divine", 1) && find_var(&save2, "$ms", "true_faith", 1));
    for (size_t i = 0u; i < sizeof skills / sizeof skills[0]; ++i)
        CHECK(find_var(&save2, "$skill", skills[i], 1));
    CHECK(find_var(&save2, "$cl_time", "mis0", 0x14d8) &&
          find_var(&save2, "$cl_time", "mis1", 0x03b5) &&
          find_var(&save2, "$cl_time", "mis2", 0) && find_var(&save2, "$cl_time", "mis3", 0));
    CHECK(find_var(&save2, "$cl_time", "ai0", 0xc5b1) && find_var(&save2, "$cl_time", "ai1", 0) &&
          find_var(&save2, "$cl_time", "ai2", 0) && find_var(&save2, "$cl_time", "ai3", 0));
    CHECK(find_var(&save2, "$eq_max", "1", 28) && find_var(&save2, "$eq_max", "2", 20));
    CHECK(save2.inventory_count >= 3u &&
          strcmp(save2.inventory[0].item_id, "LektvarMany") == 0 &&
          strcmp(save2.inventory[1].item_id, "LektvarStaminy") == 0 &&
          strcmp(save2.inventory[2].item_id, "LektvarZivota") == 0);
    CHECK(find_var(&save2, "$inv_mt0", "lektvarstaminy", 0xf7) &&
          find_var(&save2, "$inv_mv0", "lektvarstaminy", 3));
    CHECK(find_var(&save2, "$inv_mt0", "lektvarzivota", 0xf5) &&
          find_var(&save2, "$inv_mv0", "lektvarzivota", 3));
    CHECK(find_var(&save2, "$inv_mt0", "magickysvitek", 0xfd) &&
          find_var(&save2, "$inv_mv0", "magickysvitek", 32));
    if (gd) {
        w = calloc(1u, sizeof *w);
        CHECK(w && inq_world_init_from_save(w, gd, &save, VIEW_W, VIEW_H));
        for (unsigned i = 0u; i < 10u; ++i)
            inq_world_step(w, VIEW_W, VIEW_H);
    }
    result = 0;
cleanup:
    if (w)
        inq_world_destroy(w);
    free(w);
    free(dpk);
    inq_world_save_free(&save2);
    inq_world_save_free(&save);
    return result;
}

int main(void)
{
    int result = test_classic_info_codec();
    result |= test_classic_buf_roundtrip_all_classes();
    result |= test_classic_equip_spill_and_durability();
    result |= test_classic_disk_and_probes();
    result |= test_classic_played_state_roundtrip();
    result |= test_classic_mounted_live_world();
    result |= test_classic_real_fixture();
    return result ? EXIT_FAILURE : EXIT_SUCCESS;
}
