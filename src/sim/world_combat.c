/* SPDX-License-Identifier: GPL-3.0-or-later */

#include "sim/world.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ai/ai.h"
#include "core/core.h"
#include "vfs/vfs.h"

static const char default_equip[INQ_CLASS_COUNT][INQ_EQUIP_COUNT][64] = {
    [INQ_CLASS_PALADIN] = {
        [INQ_EQUIP_WEAPON] = "Tesak",
        [INQ_EQUIP_SHIELD] = "PestniStit"
    },
    [INQ_CLASS_PRIEST] = {
        [INQ_EQUIP_WEAPON] = "BojovaHul",
        [INQ_EQUIP_SHIELD] = ""
    },
    [INQ_CLASS_THIEF] = {
        [INQ_EQUIP_WEAPON] = "Dyka",
        [INQ_EQUIP_SHIELD] = ""
    }
};

static enum inq_player_class class_index(const struct inq_world *w)
{
    return (w && (unsigned)w->player_class < INQ_CLASS_COUNT) ?
        w->player_class : INQ_CLASS_PALADIN;
}

static bool has_nul_str(const char *s, size_t n)
{
    return s != NULL && memchr(s, '\0', n) != NULL;
}

static enum inq_equip_slot fallback_default_slot(const char *id)
{
    if (!id || !id[0])
        return INQ_EQUIP_COUNT;
    for (size_t c = 0; c < INQ_CLASS_COUNT; ++c) {
        for (size_t i = 0; i < INQ_EQUIP_COUNT; ++i) {
            if (strcmp(default_equip[c][i], id) == 0)
                return (enum inq_equip_slot)i;
        }
    }
    return INQ_EQUIP_COUNT;
}

static bool equip_slot_matches(enum inq_equip_slot base, enum inq_equip_slot slot)
{
    return base == slot || (base == INQ_EQUIP_RING && slot == INQ_EQUIP_RING2);
}

struct class_spell {
    uint32_t id;
    const char *name;
    int32_t cost;
    const char *projectile;
    int32_t damage, radius;
    const char *desc;
    enum inq_damage_type dmg_type;
};

static const struct class_spell class_spells[INQ_CLASS_COUNT][INQ_WORLD_CLASS_SPELLS] = {
    [INQ_CLASS_PALADIN] = {
        {43u, "Healing Touch", 12, NULL, 0, 0, "Restores health.", INQ_DMG_MAGIC},
        {41u, "Endurance", 10, NULL, 0, 0, "Restores stamina.", INQ_DMG_MAGIC},
        {40u, "Bless", 15, NULL, 0, 0, "Boosts weapon damage.", INQ_DMG_MAGIC},
        {34u, "Shield of Faith", 18, NULL, 0, 0, "Raises armor.", INQ_DMG_MAGIC},
        {62u, "Blade of Fire", 20, NULL, 0, 0, "Adds fire damage.", INQ_DMG_MAGIC},
        {36u, "Lightning", 22, "azriah-lightning", 25, 0, "Strikes one enemy.", INQ_DMG_LIGHTNING},
        {58u, "Ball of Lightning", 30, "kulovy blesk multi", 32, 48, "Area lightning damage.", INQ_DMG_LIGHTNING},
        {59u, "Rain of Fire", 35, "fireball", 40, 64, "Area fire damage.", INQ_DMG_FIRE},
        {69u, "Divine Wrath", 45, "goraphiel", 55, 80, "Heavy area damage.", INQ_DMG_MAGIC}
    },
    [INQ_CLASS_PRIEST] = {
        {43u, "Healing Touch", 10, NULL, 0, 0, "Restores health.", INQ_DMG_MAGIC},
        {57u, "Regeneration", 12, NULL, 0, 0, "Restores health and stamina.", INQ_DMG_MAGIC},
        {40u, "Bless", 12, NULL, 0, 0, "Boosts weapon damage.", INQ_DMG_MAGIC},
        {34u, "Shield of Faith", 14, NULL, 0, 0, "Raises armor.", INQ_DMG_MAGIC},
        {62u, "Blade of Fire", 16, NULL, 0, 0, "Adds fire damage.", INQ_DMG_MAGIC},
        {15u, "Frost", 18, "ziraliah-iceball", 24, 0, "Strikes one enemy with frost.", INQ_DMG_FROST},
        {58u, "Ball of Lightning", 26, "kulovy blesk multi", 34, 48, "Area lightning damage.", INQ_DMG_LIGHTNING},
        {18u, "Infernal Flames", 32, "morath-megafireball", 44, 64, "Area fire damage.", INQ_DMG_FIRE},
        {69u, "Divine Wrath", 40, "goraphiel", 60, 80, "Heavy area damage.", INQ_DMG_MAGIC}
    },
    [INQ_CLASS_THIEF] = {
        {43u, "Healing Touch", 12, NULL, 0, 0, "Restores health.", INQ_DMG_MAGIC},
        {41u, "Endurance", 8, NULL, 0, 0, "Restores stamina.", INQ_DMG_MAGIC},
        {51u, "Keen Senses", 14, NULL, 0, 0, "Boosts weapon damage.", INQ_DMG_MAGIC},
        {33u, "Protection", 16, NULL, 0, 0, "Raises armor.", INQ_DMG_MAGIC},
        {62u, "Blade of Fire", 18, NULL, 0, 0, "Adds fire damage.", INQ_DMG_MAGIC},
        {12u, "Poisonous Saliva", 18, "poison-trap", 24, 0, "Strikes one enemy with venom.", INQ_DMG_POISON},
        {15u, "Frost", 22, "ziraliah-iceball", 28, 32, "Area frost damage.", INQ_DMG_FROST},
        {59u, "Rain of Fire", 30, "fireball", 38, 56, "Area fire damage.", INQ_DMG_FIRE},
        {29u, "Turn to Ashes", 38, "morath-megafireball", 48, 72, "Heavy area fire damage.", INQ_DMG_FIRE}
    }
};

bool inq_world_combat_valid_proj_for_class_slot(enum inq_player_class cls,
                                               uint8_t slot, const char *proj_name)
{
    if ((unsigned)cls >= INQ_CLASS_COUNT || slot >= INQ_WORLD_CLASS_SPELLS || !proj_name)
        return false;
    const char *projectile = class_spells[cls][slot].projectile;
    return projectile != NULL && strcmp(proj_name, projectile) == 0;
}

static char ascii_lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + ('a' - 'A')) : c;
}

static void lowercase(char *text)
{
    for (; *text; ++text)
        *text = ascii_lower(*text);
}

static bool safe_asset_segment(const char *s)
{
    if (!s || !s[0] || strcmp(s, ".") == 0 || strstr(s, ".."))
        return false;
    for (const unsigned char *p = (const unsigned char *)s; *p; ++p) {
        if (*p == '/' || *p == '\\' || *p < 0x20u || *p >= 0x7fu)
            return false;
    }
    return true;
}

bool inq_world_combat_valid_asset_segment(const char *s)
{
    return safe_asset_segment(s);
}

static bool potion_prefix(const char *id)
{
    const char *prefix = "lektvar";
    for (; *prefix; ++prefix, ++id) {
        if (ascii_lower(*id) != *prefix)
            return false;
    }
    return true;
}

static int32_t clamp_i32(int64_t value)
{
    if (value > INT32_MAX)
        return INT32_MAX;
    if (value < INT32_MIN)
        return INT32_MIN;
    return (int32_t)value;
}

static void restore_vital(int32_t *value, int32_t cap, int64_t amount)
{
    if (amount <= 0)
        return;
    if (*value < cap) {
        int64_t total = *value + amount;
        *value = total >= cap ? cap : (int32_t)total;
    }
}

static int32_t effective_spell_cost(const struct inq_world *w, int32_t base_cost)
{
    if (base_cost <= 0)
        return 0;
    int32_t wis = inq_world_wisdom_skill(w);
    if (wis <= 0)
        return base_cost;
    int32_t red = wis * 2;
    if (red > 50)
        red = 50;
    int32_t cost = (int32_t)((int64_t)base_cost * (100 - red) / 100);
    return cost < 1 ? 1 : cost;
}

static void maybe_clear_exhaustion(struct inq_world *w)
{
    if (w->exhausted && w->max_stamina > 0 &&
        (int64_t)w->stamina * 4 >= w->max_stamina) {
        w->exhausted = false;
        inq_world_push_log(w, "Recovered from exhaustion");
    }
}

static const struct inq_item_def *find_item(const struct inq_world *w, const char *id)
{
    return w->has_itm_db && id[0] ? inq_itm_find(&w->itm_db, id) : NULL;
}

static const char *default_equip_id_for_class(const struct inq_world *w,
                                             enum inq_player_class cls, enum inq_equip_slot slot)
{
    const char *id = default_equip[cls][slot];
    if (!id[0])
        return "";
    if (!w || !w->has_itm_db)
        return id;
    if (!inq_world_combat_valid_equip_slot(w, slot, id))
        return "";
    if (slot == INQ_EQUIP_SHIELD) {
        const char *def_wep = default_equip_id_for_class(w, cls, INQ_EQUIP_WEAPON);
        const struct inq_item_def *weapon = find_item(w, def_wep);
        if (weapon && weapon->two_handed)
            return "";
    }
    return id;
}

void inq_world_combat_init_data(struct inq_world *w)
{
    if (!w || !w->vfs)
        return;

    uint8_t *raw = NULL;
    size_t len = 0u;
    if (!w->has_itm_db) {
        if (inq_vfs_read_alloc(w->vfs, "data/main.itm", &raw, &len) == INQ_VFS_OK)
            w->has_itm_db = inq_itm_parse_lang(raw, len, w->lang, &w->itm_db) == INQ_FMT_OK;
        free(raw);
        raw = NULL;
        if (w->has_itm_db &&
            inq_vfs_read_alloc(w->vfs, "local/itdesc.txt", &raw, &len) == INQ_VFS_OK)
            (void)inq_itm_apply_descs_lang(&w->itm_db, raw, len, w->lang);
        free(raw);
        raw = NULL;
    }
    if (!w->has_proj_db) {
        if (inq_vfs_read_alloc(w->vfs, "data/projdetails.txt", &raw, &len) == INQ_VFS_OK)
            w->has_proj_db = inq_proj_details_parse_lang(raw, len, w->lang, &w->proj_db) == INQ_FMT_OK;
        free(raw);
        raw = NULL;
    }
    if (!w->has_spell_names) {
        if (inq_vfs_read_alloc(w->vfs, "local/texts.txt", &raw, &len) == INQ_VFS_OK)
            w->has_spell_names = inq_spell_names_parse_lang(raw, len, w->lang, &w->spell_names) == INQ_FMT_OK;
        free(raw);
    }
}

void inq_world_combat_free_data(struct inq_world *w)
{
    if (!w)
        return;
    inq_world_combat_free_player_lp2_extras(w);
    inq_itm_free(&w->itm_db);
    inq_proj_details_free(&w->proj_db);
    inq_spell_names_free(&w->spell_names);
    w->has_itm_db = false;
    w->has_proj_db = false;
    w->has_spell_names = false;
    for (size_t i = 0; i < w->pro_count; ++i) {
        if (w->pros[i].loaded)
            inq_pro_free(&w->pros[i].pro);
        w->pros[i].loaded = false;
        w->pros[i].missing = false;
    }
    w->pro_count = 0u;
    w->pro_miss_evict = 0u;
}

void inq_world_combat_default_equip_for_class(const struct inq_world *w, enum inq_player_class cls,
                                            char out_equip[INQ_EQUIP_COUNT][64])
{
    if ((unsigned)cls >= INQ_CLASS_COUNT)
        cls = INQ_CLASS_PALADIN;
    memset(out_equip, 0, INQ_EQUIP_COUNT * sizeof out_equip[0]);
    for (size_t i = 0; i < INQ_EQUIP_COUNT; ++i) {
        const char *id = default_equip_id_for_class(w, cls, (enum inq_equip_slot)i);
        if (id[0])
            memcpy(out_equip[i], id, strlen(id) + 1u);
    }
}

void inq_world_combat_default_equip(const struct inq_world *w, char out_equip[INQ_EQUIP_COUNT][64])
{
    inq_world_combat_default_equip_for_class(w, w ? w->player_class : INQ_CLASS_PALADIN, out_equip);
}

static int32_t clamp_i32_min1(int64_t value)
{
    return value < 1 ? 1 : clamp_i32(value);
}

void inq_world_combat_calc_max_vitals(enum inq_player_class cls, int32_t level,
                                      int32_t str, int32_t dex, int32_t con, int32_t intel,
                                      int32_t *out_hp, int32_t *out_stamina, int32_t *out_mana)
{
    (void)cls;
    const int64_t lv = (level < 1 ? 1 : (level > 99 ? 99 : level)) - 1;
    if (out_hp)
        *out_hp = clamp_i32_min1(2 * (int64_t)str + 3 * (int64_t)con + lv * 12);
    if (out_stamina)
        *out_stamina = clamp_i32_min1((int64_t)str + dex + 2 * (int64_t)con + intel + lv * 4);
    if (out_mana)
        *out_mana = clamp_i32_min1(5 * (int64_t)intel + lv * 6);
}

static const struct {
    int32_t str, dex, con, intel, cha;
} class_default_stats[INQ_CLASS_COUNT] = {
    [INQ_CLASS_PALADIN] = {10, 5, 5, 3, 2},
    [INQ_CLASS_PRIEST] = {2, 5, 3, 10, 5},
    [INQ_CLASS_THIEF] = {2, 10, 5, 3, 5}
};

void inq_world_combat_default_vitals(enum inq_player_class cls, int32_t *out_hp,
                                     int32_t *out_stamina, int32_t *out_mana)
{
    int32_t str, dex, con, intel;
    inq_world_combat_default_stats(cls, &str, &dex, &con, &intel, NULL);
    inq_world_combat_calc_max_vitals(cls, 1, str, dex, con, intel,
                                     out_hp, out_stamina, out_mana);
}

void inq_world_combat_default_stats(enum inq_player_class cls,
                                    int32_t *out_str, int32_t *out_dex,
                                    int32_t *out_con, int32_t *out_intel,
                                    int32_t *out_cha)
{
    if ((unsigned)cls >= INQ_CLASS_COUNT)
        cls = INQ_CLASS_PALADIN;

    if (out_str)
        *out_str = class_default_stats[cls].str;
    if (out_dex)
        *out_dex = class_default_stats[cls].dex;
    if (out_con)
        *out_con = class_default_stats[cls].con;
    if (out_intel)
        *out_intel = class_default_stats[cls].intel;
    if (out_cha)
        *out_cha = class_default_stats[cls].cha;
}

void inq_world_combat_reset_player(struct inq_world *w)
{
    if (!w)
        return;
    enum inq_player_class cls = class_index(w);
    w->level = 1;
    w->stat_points = 0;
    w->str = class_default_stats[cls].str;
    w->dex = class_default_stats[cls].dex;
    w->con = class_default_stats[cls].con;
    w->intel = class_default_stats[cls].intel;
    w->cha = class_default_stats[cls].cha;
    w->attack_cd = 0;
    w->party_spell_cd = 0u;
    w->hit_ticks = 0;
    w->buff_bless_ticks = 0u;
    w->buff_shield_ticks = 0u;
    w->buff_fire_ticks = 0u;
    w->selected_spell = 0u;
    w->combat_rng = 1u;
    w->combat_stance = 0u;
    w->run_mode = false;
    w->attack_mode = false;
    w->exhausted = false;
    w->defense_skill_ticks = 0u;
    w->divine_strike_ticks = 0u;
    w->active_weapon_set = 0u;
    memset(w->weapon_set_equip, 0, sizeof w->weapon_set_equip);
    memset(w->weapon_set_dur, 0, sizeof w->weapon_set_dur);
    memset(w->weapon_set_max_dur, 0, sizeof w->weapon_set_max_dur);
    inq_world_combat_default_equip(w, w->equip);
    for (size_t s = 0u; s < INQ_EQUIP_COUNT; ++s)
        (void)inq_world_set_equip_durability(w, (enum inq_equip_slot)s, 0, 0);
    memset(w->projs, 0, sizeof w->projs);
}

static void free_layer(struct inq_world_lp2_layer *layer)
{
    inq_lp2_free(&layer->lp2);
    free(layer->raw);
    *layer = (struct inq_world_lp2_layer){0};
}

void inq_world_combat_free_staged_lp2(struct inq_world_lp2_layer staged[3])
{
    if (!staged)
        return;
    for (size_t i = 0; i < 3u; ++i)
        free_layer(&staged[i]);
}

static bool load_lp2_layer(struct inq_vfs *vfs, const char *path, bool is_base,
                           struct inq_world_lp2_layer *layer)
{
    enum inq_vfs_error verr = inq_vfs_read_alloc(vfs, path, &layer->raw, &layer->raw_len);
    if (verr == INQ_VFS_ERR_NOT_FOUND)
        return true;
    if (verr == INQ_VFS_OK &&
        inq_lp2_parse(layer->raw, layer->raw_len, is_base, &layer->lp2) == INQ_FMT_OK) {
        layer->loaded = true;
        return true;
    }
    free_layer(layer);
    return false;
}

static bool player_lp2_path(char *path, size_t cap, const char *class_dir,
                            const char *stem, const char *suffix)
{
    int n = snprintf(path, cap, "animations/hlavni_postavy/%s/%s-%s.lp2",
                     class_dir, stem, suffix);
    if (n < 0 || (size_t)n >= cap)
        return false;
    lowercase(path);
    return true;
}

static bool equip_lp2_stem(const char id[64], char stem[80])
{
    if (!memchr(id, '\0', 64u) || !safe_asset_segment(id))
        return false;
    int n = snprintf(stem, 80u, "%s_v1_k1", id);
    return n >= 0 && n < 80;
}

static bool player_lp2_exists(struct inq_vfs *vfs, const char *class_dir,
                              const char *stem, const char *suffix)
{
    char path[INQ_VFS_PATH_MAX];
    return player_lp2_path(path, sizeof path, class_dir, stem, suffix) &&
           inq_vfs_exists(vfs, path);
}

static bool remdich_lp2_stem(const char *name, char stem[80])
{
    char alias[64];
    size_t len = strlen(name);
    if (len + 1u >= sizeof alias)
        return false;
    memcpy(alias, name, len + 1u);
    lowercase(alias);
    char *match = strstr(alias, "remdih");
    if (!match)
        return false;
    memmove(match + 6u, match + 5u, strlen(match + 5u) + 1u);
    match[5] = 'c';
    return equip_lp2_stem(alias, stem);
}

static bool resolve_equip_lp2_stem(struct inq_vfs *vfs, const struct inq_itm_db *itm_db,
                                   const char *class_dir, const char id[64],
                                   const char *suffix, char out_stem[80])
{
    out_stem[0] = '\0';
    if (!id[0] || !memchr(id, '\0', 64u) || !safe_asset_segment(id))
        return false;
    if (equip_lp2_stem(id, out_stem) &&
        player_lp2_exists(vfs, class_dir, out_stem, suffix))
        return true;
    const struct inq_item_def *def = itm_db ? inq_itm_find(itm_db, id) : NULL;
    const char *pic = NULL;
    if (def && def->picture1[0] && memchr(def->picture1, '\0', sizeof def->picture1)) {
        pic = def->picture1;
        if ((pic[0] == 'i' || pic[0] == 'I') && pic[1] == '_')
            pic += 2;
        if (safe_asset_segment(pic) && strlen(pic) < 64u) {
            int n = snprintf(out_stem, 80u, "%s_v1_k1", pic);
            if (n >= 0 && n < 80 && player_lp2_exists(vfs, class_dir, out_stem, suffix))
                return true;
        }
    }
    if ((remdich_lp2_stem(id, out_stem) &&
         player_lp2_exists(vfs, class_dir, out_stem, suffix)) ||
        (pic && remdich_lp2_stem(pic, out_stem) &&
         player_lp2_exists(vfs, class_dir, out_stem, suffix)))
        return true;
    out_stem[0] = '\0';
    return false;
}

bool inq_world_combat_stage_player_lp2(struct inq_vfs *vfs, const struct inq_itm_db *itm_db,
                                      enum inq_player_class cls,
                                      const char equip[INQ_EQUIP_COUNT][64],
                                      struct inq_world_lp2_layer out_layers[3])
{
    if (!vfs || !equip || !out_layers || (unsigned)cls >= INQ_CLASS_COUNT)
        return false;
    const char *class_dir = inq_player_class_lp2_dir(cls);
    memset(out_layers, 0, 3u * sizeof out_layers[0]);
    for (size_t i = 0; i < 3u; ++i) {
        struct inq_world_lp2_layer *candidate = &out_layers[i];
        const char *id = equip[i];
        if (id[0]) {
            if (!memchr(id, '\0', sizeof equip[i]) || !safe_asset_segment(id))
                goto fail;
            char stem[80];
            if (resolve_equip_lp2_stem(vfs, itm_db, class_dir, id, "noweap-walk", stem)) {
                char path[INQ_VFS_PATH_MAX];
                if (!player_lp2_path(path, sizeof path, class_dir, stem, "noweap-walk") ||
                    !load_lp2_layer(vfs, path, false, candidate))
                    goto fail;
            }
        }
        if (cls == INQ_CLASS_PALADIN && !candidate->loaded && i == INQ_EQUIP_ARMOR &&
            !load_lp2_layer(vfs, "animations/hlavni_postavy/paladin/zasteranormal-noweap-walk.lp2",
                            false, candidate))
            goto fail;
        if (cls == INQ_CLASS_PRIEST && !candidate->loaded &&
            i == INQ_EQUIP_ARMOR &&
            !load_lp2_layer(vfs, "animations/hlavni_postavy/knez/suknenormal-noweap-walk.lp2",
                            false, candidate))
            goto fail;
    }
    return true;

fail:
    inq_world_combat_free_staged_lp2(out_layers);
    return false;
}

static void resolve_action_suffix(struct inq_vfs *vfs, const struct inq_itm_db *itm_db,
                                   const char *class_dir,
                                   const char weapon[64], uint8_t rk, char suffix[32])
{
    static const char *const actions[INQ_LP2_REF_COUNT] = {
        NULL, "fight", "sattack1", "sattack2", "lattack", "spell1", "spell2"
    };
    char stem[80];
    if (weapon[0] && memchr(weapon, '\0', 64u) && safe_asset_segment(weapon)) {
        for (unsigned i = 1u; i <= 8u; ++i) {
            (void)snprintf(suffix, 32u, "weapon%u-%s", i, actions[rk]);
            if (resolve_equip_lp2_stem(vfs, itm_db, class_dir, weapon, suffix, stem) &&
                player_lp2_exists(vfs, class_dir, "base_char", suffix))
                return;
        }
    }
    (void)snprintf(suffix, 32u, "%s-%s", rk == 4u ? "weapon6" : "noweap", actions[rk]);
}

static bool detect_ranged_weapon(struct inq_vfs *vfs, const struct inq_itm_db *itm_db,
                                  const char *class_dir,
                                  const char weapon[64])
{
    char stem[80];
    if (!resolve_equip_lp2_stem(vfs, itm_db, class_dir, weapon, "weapon6-lattack", stem) &&
        !resolve_equip_lp2_stem(vfs, itm_db, class_dir, weapon, "weapon8-lattack", stem))
        return false;
    if (resolve_equip_lp2_stem(vfs, itm_db, class_dir, weapon, "noweap-sattack1", stem))
        return false;
    for (unsigned i = 1u; i <= 8u; ++i) {
        char suffix[32];
        (void)snprintf(suffix, sizeof suffix, "weapon%u-sattack1", i);
        if (resolve_equip_lp2_stem(vfs, itm_db, class_dir, weapon, suffix, stem))
            return false;
    }
    return true;
}

static void load_player_lp2(struct inq_vfs *vfs, const char *class_dir,
                             const char *stem, const char *suffix, bool is_base,
                             struct inq_world_lp2_layer *layer)
{
    char path[INQ_VFS_PATH_MAX];
    if (player_lp2_path(path, sizeof path, class_dir, stem, suffix))
        (void)load_lp2_layer(vfs, path, is_base, layer);
}

static void load_equipped_lp2(struct inq_vfs *vfs, const struct inq_itm_db *itm_db,
                               const char *class_dir,
                               const char id[64], const char *suffix,
                               struct inq_world_lp2_layer *layer)
{
    char stem[80];
    if (resolve_equip_lp2_stem(vfs, itm_db, class_dir, id, suffix, stem))
        load_player_lp2(vfs, class_dir, stem, suffix, false, layer);
}

void inq_world_combat_free_player_lp2_extras(struct inq_world *w)
{
    if (!w)
        return;
    for (size_t i = 0u; i < INQ_LP2_EXTRA_LAYERS; ++i)
        free_layer(&w->lp2_extra[i]);
    for (size_t rk = 0u; rk < INQ_LP2_REF_COUNT; ++rk) {
        struct inq_world_lp2_action *action = &w->lp2_actions[rk];
        for (size_t i = 0u; i < INQ_WORLD_MAX_LP2_LAYERS + INQ_LP2_EXTRA_LAYERS; ++i)
            free_layer(&action->layers[i]);
        action->attempted = false;
        action->loaded = false;
    }
    w->player_ranged_weapon = false;
    w->cached_anim_src = 0u;
    inq_world_invalidate_player_sprite_cache(w);
}

void inq_world_combat_reload_extra_lp2(struct inq_world *w)
{
    if (!w)
        return;
    inq_world_combat_free_player_lp2_extras(w);
    if (!w->vfs)
        return;
    const char *class_dir = inq_player_class_lp2_dir(w->player_class);
    const struct inq_itm_db *itm_db = w->has_itm_db ? &w->itm_db : NULL;
    w->player_ranged_weapon = detect_ranged_weapon(w->vfs, itm_db, class_dir,
                                                 w->equip[INQ_EQUIP_WEAPON]);
    for (size_t i = 0u; i < 3u; ++i)
        load_equipped_lp2(w->vfs, itm_db, class_dir, w->equip[INQ_EQUIP_HELM + i],
                          "noweap-walk", &w->lp2_extra[i]);
    if (w->player_class == INQ_CLASS_PRIEST) {
        char tmp_stem[80];
        bool has_armor_lp2 = w->equip[INQ_EQUIP_ARMOR][0] &&
            resolve_equip_lp2_stem(w->vfs, itm_db, class_dir, w->equip[INQ_EQUIP_ARMOR],
                                   "noweap-walk", tmp_stem);
        if (!has_armor_lp2)
            load_player_lp2(w->vfs, class_dir, "rukavynormalni", "noweap-walk", false,
                            &w->lp2_extra[3]);
        if (!w->lp2_extra[0].loaded)
            load_player_lp2(w->vfs, class_dir, "kapucenandana", "noweap-walk", false,
                            &w->lp2_extra[4]);
    }
    for (uint8_t rk = 1u; rk <= 6u; ++rk)
        (void)inq_world_combat_ensure_lp2_action(w, rk);
}

static bool action_suffix_is_two_handed(const char *suffix)
{
    return strncmp(suffix, "weapon4-", 8u) == 0 ||
           strncmp(suffix, "weapon6-", 8u) == 0 ||
           strncmp(suffix, "weapon7-", 8u) == 0;
}

const struct inq_world_lp2_action *inq_world_combat_ensure_lp2_action(struct inq_world *w, uint8_t rk)
{
    if (!w || rk == 0u || rk >= INQ_LP2_REF_COUNT)
        return NULL;
    struct inq_world_lp2_action *action = &w->lp2_actions[rk];
    if (action->attempted)
        return action->loaded ? action : NULL;
    action->attempted = true;
    if (!w->vfs)
        return NULL;
    const char *class_dir = inq_player_class_lp2_dir(w->player_class);
    char suffix[32];
    const struct inq_itm_db *itm_db = w->has_itm_db ? &w->itm_db : NULL;
    resolve_action_suffix(w->vfs, itm_db, class_dir, w->equip[INQ_EQUIP_WEAPON], rk, suffix);
    load_player_lp2(w->vfs, class_dir, "base_char", suffix, true, &action->layers[0]);
    if (!action->layers[0].loaded)
        return NULL;
    const struct inq_item_def *wdef = (itm_db && w->equip[INQ_EQUIP_WEAPON][0])
        ? inq_itm_find(itm_db, w->equip[INQ_EQUIP_WEAPON]) : NULL;
    bool two_handed_action = (wdef && wdef->two_handed) || action_suffix_is_two_handed(suffix);
    for (size_t slot = INQ_EQUIP_ARMOR; slot <= INQ_EQUIP_GLOVES; ++slot) {
        if (slot == INQ_EQUIP_SHIELD && two_handed_action)
            continue;
        load_equipped_lp2(w->vfs, itm_db, class_dir, w->equip[slot], suffix,
                          &action->layers[slot + 1u]);
    }
    bool has_armor_lp2 = action->layers[INQ_EQUIP_ARMOR + 1u].loaded;
    bool has_helm_lp2 = action->layers[INQ_EQUIP_HELM + 1u].loaded;
    if (w->equip[INQ_EQUIP_WEAPON][0] &&
        !action->layers[INQ_EQUIP_WEAPON + 1u].loaded) {
        static const char *const actions[INQ_LP2_REF_COUNT] = {
            NULL, "fight", "sattack1", "sattack2", "lattack", "spell1", "spell2"
        };
        struct inq_world_lp2_layer *weapon_layer = &action->layers[INQ_EQUIP_WEAPON + 1u];
        char weapon_suffix[32];
        for (unsigned i = 1u; i <= 8u && !weapon_layer->loaded; ++i) {
            (void)snprintf(weapon_suffix, sizeof weapon_suffix, "weapon%u-%s", i, actions[rk]);
            load_equipped_lp2(w->vfs, itm_db, class_dir, w->equip[INQ_EQUIP_WEAPON],
                              weapon_suffix, weapon_layer);
        }
        if (!weapon_layer->loaded) {
            (void)snprintf(weapon_suffix, sizeof weapon_suffix, "noweap-%s", actions[rk]);
            load_equipped_lp2(w->vfs, itm_db, class_dir, w->equip[INQ_EQUIP_WEAPON],
                              weapon_suffix, weapon_layer);
        }
    }
    if (!has_armor_lp2 &&
        (w->player_class == INQ_CLASS_PALADIN || w->player_class == INQ_CLASS_PRIEST))
        load_player_lp2(w->vfs, class_dir,
                        w->player_class == INQ_CLASS_PALADIN ? "zasteranormal" : "suknenormal",
                        suffix, false, &action->layers[1]);
    if (w->player_class == INQ_CLASS_PRIEST) {
        if (!has_armor_lp2)
            load_player_lp2(w->vfs, class_dir, "rukavynormalni", suffix, false, &action->layers[7]);
        if (!has_helm_lp2)
            load_player_lp2(w->vfs, class_dir, "kapucenandana", suffix, false, &action->layers[8]);
    }
    action->loaded = true;
    return action;
}

void inq_world_combat_commit_player_lp2(struct inq_world *w, struct inq_world_lp2_layer staged[3])
{
    if (!w || !staged)
        return;
    for (size_t i = 0; i < 3u; ++i) {
        free_layer(&w->lp2_layers[i + 1u]);
        w->lp2_layers[i + 1u] = staged[i];
        staged[i] = (struct inq_world_lp2_layer){0};
    }
    inq_world_invalidate_player_sprite_cache(w);
    if (w->vfs && w->lp2_layers[0].loaded)
        inq_world_combat_reload_extra_lp2(w);
}

bool inq_world_combat_reload_player_lp2(struct inq_world *w)
{
    if (!w || !w->vfs || !w->lp2_layers[0].loaded)
        return true;

    struct inq_world_lp2_layer staged[3];
    /* C11 requires a cast to add const to the elements of an array pointer. */
    if (!inq_world_combat_stage_player_lp2(w->vfs, w->has_itm_db ? &w->itm_db : NULL,
                                           w->player_class,
                                           (const char (*)[64])w->equip, staged))
        return false;
    struct inq_world_lp2_layer old[3];
    memcpy(old, &w->lp2_layers[1], sizeof old);
    memcpy(&w->lp2_layers[1], staged, sizeof staged);
    memset(staged, 0, sizeof staged);
    inq_world_invalidate_player_sprite_cache(w);
    if (!inq_world_ensure_player_sprite(w)) {
        for (size_t i = 0; i < 3u; ++i)
            free_layer(&w->lp2_layers[i + 1u]);
        memcpy(&w->lp2_layers[1], old, sizeof old);
        inq_world_invalidate_player_sprite_cache(w);
        (void)inq_world_ensure_player_sprite(w);
        return false;
    }
    for (size_t i = 0; i < 3u; ++i)
        free_layer(&old[i]);
    inq_world_combat_reload_extra_lp2(w);
    return true;
}

const struct inq_pro *inq_world_load_pro(struct inq_world *w, const char *proj_name, uint8_t dir)
{
    static const char *const suffixes[8] = {"l", "lu", "u", "ru", "r", "rd", "d", "ld"};
    char key[sizeof w->pros[0].key];
    if (!w || !safe_asset_segment(proj_name))
        return NULL;
    int n = snprintf(key, sizeof key, "%s_%s", proj_name, suffixes[dir & 7u]);
    if (n < 0 || (size_t)n >= sizeof key)
        return NULL;
    lowercase(key);
    for (size_t i = 0; i < w->pro_count; ++i) {
        if ((w->pros[i].loaded || w->pros[i].missing) && strcmp(w->pros[i].key, key) == 0)
            return w->pros[i].loaded ? &w->pros[i].pro : NULL;
    }
    if (!w->vfs)
        return NULL;

    char path[INQ_VFS_PATH_MAX];
    n = snprintf(path, sizeof path, "animations/proj/%s/%s.pro", proj_name, key);
    if (n < 0 || (size_t)n >= sizeof path)
        return NULL;
    lowercase(path);
    uint8_t *raw = NULL;
    size_t len = 0;
    struct inq_pro pro = {0};
    enum inq_vfs_error vfs_err = inq_vfs_read_alloc(w->vfs, path, &raw, &len);
    enum inq_fmt_err fmt_err = vfs_err == INQ_VFS_OK ?
        inq_pro_parse(raw, len, &pro) : INQ_FMT_OK;
    free(raw);
    if (vfs_err == INQ_VFS_ERR_IO || vfs_err == INQ_VFS_ERR_NOMEM ||
        fmt_err == INQ_FMT_ERR_OOM) {
        inq_pro_free(&pro);
        return NULL;
    }
    bool ok = vfs_err == INQ_VFS_OK && fmt_err == INQ_FMT_OK;

    struct inq_world_pro_entry *entry = NULL;
    if (w->pro_count < INQ_WORLD_MAX_PROS) {
        entry = &w->pros[w->pro_count++];
    } else {
        for (size_t i = 0; i < INQ_WORLD_MAX_PROS; ++i) {
            size_t idx = (w->pro_miss_evict + i) % INQ_WORLD_MAX_PROS;
            if (w->pros[idx].missing && !w->pros[idx].loaded) {
                entry = &w->pros[idx];
                inq_pro_free(&entry->pro);
                memset(entry, 0, sizeof *entry);
                w->pro_miss_evict = (uint8_t)((idx + 1u) % INQ_WORLD_MAX_PROS);
                break;
            }
        }
    }
    if (!entry) {
        inq_pro_free(&pro);
        return NULL;
    }
    memcpy(entry->key, key, strlen(key) + 1u);
    entry->loaded = ok;
    entry->missing = !ok;
    if (!ok) {
        inq_pro_free(&pro);
        return NULL;
    }
    entry->pro = pro;
    return &entry->pro;
}

void inq_world_combat_restore_vital(int32_t *value, int32_t cap, int64_t amount)
{
    restore_vital(value, cap, amount);
}

int32_t inq_world_combat_effective_spell_cost(const struct inq_world *w, int32_t base_cost)
{
    return effective_spell_cost(w, base_cost);
}

void inq_world_combat_maybe_clear_exhaustion(struct inq_world *w)
{
    maybe_clear_exhaustion(w);
}

void inq_world_player_dmg_range(const struct inq_world *w, int32_t *out_min, int32_t *out_max)
{
    if (!w) {
        if (out_min)
            *out_min = 0;
        if (out_max)
            *out_max = 0;
        return;
    }
    const char *weapon = w->equip[INQ_EQUIP_WEAPON];
    const struct inq_item_def *def = find_item(w, weapon);
    int32_t low = def ? def->hit_min : (weapon[0] ? 4 : 1);
    int32_t high = def ? def->hit_max : (weapon[0] ? 8 : 3);
    int32_t w_dur = 0, w_max = 0;
    (void)inq_world_get_equip_durability(w, INQ_EQUIP_WEAPON, &w_dur, &w_max);
    if (w_max > 0 && w_dur <= 0) {
        low = 1;
        high = 3;
    }
    const int32_t melee = inq_world_melee_skill(w);
    int64_t bonus = (w->str > 10 ? (w->str - 10) / 5 : 0) +
                    (w->buff_bless_ticks ? 3 : 0) +
                    (w->buff_fire_ticks ? 6 : 0);
    bonus += (melee > 1 ? melee - 1 : 0) / 2;
    if (w->script_flag_count > 0u) {
        if (inq_world_potion_buff_ticks(w, "str") > 0) bonus += 3;
        if (inq_world_potion_buff_ticks(w, "strdex") > 0) bonus += 4;
        if (inq_world_potion_buff_ticks(w, "strdexspd") > 0) bonus += 5;
        if (inq_world_potion_buff_ticks(w, "dexintspd") > 0) bonus += 4;
    }
    int64_t scaled_low = low + bonus;
    int64_t scaled_high = high + bonus;
    if (w->combat_stance == INQ_COMBAT_STANCE_AGGRESSIVE) {
        scaled_low = scaled_low * 125 / 100;
        scaled_high = scaled_high * 125 / 100;
    } else if (w->combat_stance == INQ_COMBAT_STANCE_DEFENSIVE) {
        scaled_low = scaled_low * 85 / 100;
        scaled_high = scaled_high * 85 / 100;
    }
    if (w->divine_strike_ticks > 0u) {
        scaled_low = scaled_low * 140 / 100;
        scaled_high = scaled_high * 140 / 100;
    }
    if (w->exhausted) {
        int32_t pct = inq_world_flagellant_skill(w) >= 1 ? 88 : 75;
        scaled_low = scaled_low * pct / 100;
        scaled_high = scaled_high * pct / 100;
    }
    int32_t magic_bonus = (w->buff_berserk_ticks > 0u ? 12 : 0) +
                          (w->buff_archangel_ticks > 0u ? 8 : 0);
    low = clamp_i32(scaled_low + magic_bonus);
    high = clamp_i32(scaled_high + magic_bonus);
    if (low < 1)
        low = 1;
    if (out_min)
        *out_min = low;
    if (out_max)
        *out_max = high < low ? low : high;
}

int32_t inq_world_player_armor(const struct inq_world *w)
{
    if (!w)
        return 0;
    static const enum inq_equip_slot slots[] = {
        INQ_EQUIP_ARMOR, INQ_EQUIP_SHIELD, INQ_EQUIP_HELM,
        INQ_EQUIP_BOOTS, INQ_EQUIP_GLOVES, INQ_EQUIP_BELT
    };
    int64_t armor = w->buff_shield_ticks ? 10 : 0;
    for (size_t i = 0; i < sizeof slots / sizeof slots[0]; ++i) {
        int32_t s_dur = 0, s_max = 0;
        (void)inq_world_get_equip_durability(w, slots[i], &s_dur, &s_max);
        if (s_max > 0 && s_dur <= 0)
            continue;
        const char *id = w->equip[slots[i]];
        const struct inq_item_def *def = find_item(w, id);
        if (def)
            armor += def->quality;
        else if (id[0])
            armor += 2;
        if (id[0] && slots[i] == INQ_EQUIP_ARMOR) {
            const int32_t sk = inq_world_armor_skill(w);
            armor += sk > 1 ? sk - 1 : 0;
        }
        if (id[0] && slots[i] == INQ_EQUIP_SHIELD) {
            const int32_t sk = inq_world_shield_skill(w);
            armor += sk > 1 ? sk - 1 : 0;
        }
    }
    if (w->script_flag_count > 0u) {
        if (inq_world_potion_buff_ticks(w, "dex") > 0) armor += 4;
        if (inq_world_potion_buff_ticks(w, "dexspd") > 0) armor += 6;
        if (inq_world_potion_buff_ticks(w, "strdexcon") > 0) armor += 10;
        if (inq_world_potion_buff_ticks(w, "dexconspd") > 0) armor += 10;
    }
    if (w->defense_skill_ticks > 0u)
        armor += 6 + (int64_t)inq_world_skill_mastery(inq_world_defense_skill(w)) * 3;
    if (w->combat_stance == INQ_COMBAT_STANCE_AGGRESSIVE)
        armor = armor * 80 / 100;
    else if (w->combat_stance == INQ_COMBAT_STANCE_DEFENSIVE)
        armor = armor * 125 / 100;
    if (w->exhausted)
        armor -= 4;
    armor += (w->buff_stone_skin_ticks > 0u ? 25 : 0) +
             (w->buff_protection_ticks > 0u ? 15 : 0);
    return armor < 0 ? 0 : clamp_i32(armor);
}

int32_t inq_world_player_attack_rating(const struct inq_world *w)
{
    if (!w)
        return 0;
    const struct inq_item_def *wdef = find_item(w, w->equip[INQ_EQUIP_WEAPON]);
    const int32_t melee = inq_world_melee_skill(w);
    const int32_t est = inq_world_enemy_estimation_skill(w);
    int64_t atk = (int64_t)w->dex + (wdef ? wdef->accuracy : 0) +
                  (melee > 1 ? melee - 1 : 0) * 3 +
                  (est > 1 ? est - 1 : 0) * 2;
    if (w->combat_stance == INQ_COMBAT_STANCE_AGGRESSIVE)
        atk = atk * 120 / 100;
    else if (w->combat_stance == INQ_COMBAT_STANCE_DEFENSIVE)
        atk = atk * 85 / 100;
    if (w->divine_strike_ticks > 0u)
        atk += 10;
    if (w->exhausted)
        atk -= inq_world_flagellant_skill(w) >= 1 ? 8 : 15;
    atk += (w->buff_bless_ticks > 0u ? 15 : 0) +
           (w->buff_berserk_ticks > 0u ? 25 : 0) +
           (w->buff_archangel_ticks > 0u ? 25 : 0);
    if (w->debuff_blind_ticks > 0u)
        atk -= 20;
    return atk < 1 ? 1 : clamp_i32(atk);
}

int32_t inq_world_player_defense_rating(const struct inq_world *w)
{
    if (!w)
        return 0;
    int32_t def_m = (int32_t)inq_world_skill_mastery(inq_world_defense_skill(w));
    int32_t shield_dur = 0, shield_max = 0;
    (void)inq_world_get_equip_durability(w, INQ_EQUIP_SHIELD, &shield_dur, &shield_max);
    const int32_t shield = w->equip[INQ_EQUIP_SHIELD][0] &&
        (shield_max <= 0 || shield_dur > 0) ? inq_world_shield_skill(w) : 0;
    const int32_t agility = inq_world_agility_skill(w);
    int64_t def = (int64_t)w->dex / 2 + (int64_t)w->cha / 2 +
                  inq_world_player_armor(w) + (shield > 1 ? shield - 1 : 0) * 2 +
                  (agility > 1 ? agility - 1 : 0) * 2;
    if (w->defense_skill_ticks > 0u)
        def += 12 + (int64_t)def_m * 4;
    if (w->combat_stance == INQ_COMBAT_STANCE_AGGRESSIVE)
        def = def * 80 / 100;
    else if (w->combat_stance == INQ_COMBAT_STANCE_DEFENSIVE)
        def = def * 130 / 100;
    if (w->exhausted)
        def -= 10;
    def += (w->buff_archangel_ticks > 0u ? 25 : 0) -
           (w->buff_berserk_ticks > 0u ? 20 : 0);
    return def < 0 ? 0 : clamp_i32(def);
}

int32_t inq_world_player_resist(const struct inq_world *w, enum inq_damage_type type)
{
    if (!w || (unsigned)type >= INQ_DMG_TYPE_COUNT)
        return 0;
    int64_t res;
    if (w->script_flag_count > 0u) {
        if ((type == INQ_DMG_FROST && inq_world_potion_buff_ticks(w, "strcon") > 0) ||
            (type == INQ_DMG_POISON && inq_world_potion_buff_ticks(w, "dexcon") > 0) ||
            (type == INQ_DMG_FIRE && inq_world_potion_buff_ticks(w, "conint") > 0) ||
            (type == INQ_DMG_LIGHTNING && inq_world_potion_buff_ticks(w, "conspd") > 0))
            res = 20;
        else
            res = 0;
        if (inq_world_potion_buff_ticks(w, "conintspd") > 0 &&
            type >= INQ_DMG_FIRE && type <= INQ_DMG_MAGIC)
            res += 20;
    } else {
        res = 0;
    }
    switch (type) {
    case INQ_DMG_PHYSICAL: {
        const int32_t armor_skill = inq_world_armor_skill(w);
        const int32_t armor = armor_skill > 1 ? (armor_skill - 1) * 2 : 0;
        res = (armor > 40 ? 40 : armor) + (w->defense_skill_ticks > 0u ? 15 : 0) +
              (w->buff_protection_ticks > 0u ? 15 : 0);
        break;
    }
    case INQ_DMG_FIRE:
    case INQ_DMG_FROST:
    case INQ_DMG_LIGHTNING: {
        const int32_t holy = inq_world_holy_protection_skill(w);
        res += (holy > 1 ? (holy - 1) * 3 : 0) + (w->buff_shield_ticks > 0u ? 5 : 0);
        if ((type == INQ_DMG_FIRE && w->buff_res_fire_ticks > 0u) ||
            (type == INQ_DMG_FROST && w->buff_res_frost_ticks > 0u) ||
            (type == INQ_DMG_LIGHTNING && w->buff_res_lightning_ticks > 0u))
            res += 35;
        break;
    }
    case INQ_DMG_POISON:
        res += inq_world_sturdiness_skill(w) >= 16 ? 25 : 0;
        if (w->script_flag_count > 0u && inq_world_potion_buff_ticks(w, "cle") > 0)
            res += 30;
        if (w->buff_res_poison_ticks > 0u)
            res += 35;
        break;
    case INQ_DMG_MAGIC: {
        const int32_t holy = inq_world_holy_protection_skill(w);
        res += (holy > 1 ? (holy - 1) * 3 : 0) + (w->buff_shield_ticks > 0u ? 10 : 0);
        if (w->script_flag_count > 0u && inq_world_potion_buff_ticks(w, "dexconint") > 0)
            res += 25;
        break;
    }
    default:
        return 0;
    }
    if (w->buff_solid_faith_ticks > 0u)
        res += type == INQ_DMG_MAGIC ? 20 : 15;
    if (w->buff_archangel_ticks > 0u)
        res += type == INQ_DMG_MAGIC ? 25 : 20;
    static const enum inq_equip_slot jewelry_slots[] = {
        INQ_EQUIP_AMULET, INQ_EQUIP_RING, INQ_EQUIP_RING2
    };
    for (size_t i = 0u; i < sizeof jewelry_slots / sizeof jewelry_slots[0]; ++i) {
        const struct inq_item_def *jewelry = find_item(w, w->equip[jewelry_slots[i]]);
        if (jewelry && jewelry->magic_type > 0 &&
            jewelry->magic_type == (int32_t)type)
            res += jewelry->quality > 0 ? (jewelry->quality > 25 ? 25 : jewelry->quality) : 5;
    }
    if (res < -50)
        return -50;
    return res > 90 ? 90 : (int32_t)res;
}

static enum inq_equip_slot slot_for_type(uint8_t type)
{
    switch (type) {
    case 0: return INQ_EQUIP_ARMOR;
    case 1: return INQ_EQUIP_SHIELD;
    case 2: return INQ_EQUIP_WEAPON;
    case 7: return INQ_EQUIP_HELM;
    case 8: return INQ_EQUIP_BOOTS;
    case 9: return INQ_EQUIP_GLOVES;
    case 10: return INQ_EQUIP_AMULET;
    case 11: return INQ_EQUIP_RING;
    case 12: return INQ_EQUIP_BELT;
    default: return INQ_EQUIP_COUNT;
    }
}

bool inq_world_combat_valid_equip_slot(const struct inq_world *w, enum inq_equip_slot slot,
                                       const char *id)
{
    if ((unsigned int)slot >= INQ_EQUIP_COUNT)
        return false;
    if (id && !id[0])
        return true;
    if (!safe_asset_segment(id) || strlen(id) >= sizeof(((struct inq_world_inv_item *)0)->item_id))
        return false;
    if (!w || !w->has_itm_db)
        return equip_slot_matches(fallback_default_slot(id), slot);
    const struct inq_item_def *def = inq_itm_find(&w->itm_db, id);
    return def && equip_slot_matches(slot_for_type(def->type), slot);
}

static void consume_item(struct inq_world *w, size_t index)
{
    if (--w->inventory[index].count == 0u) {
        --w->inventory_count;
        memmove(&w->inventory[index], &w->inventory[index + 1u],
                (w->inventory_count - index) * sizeof w->inventory[0]);
        w->inventory[w->inventory_count] = (struct inq_world_inv_item){0};
    }
}

static const char *item_label(const struct inq_world *w, const char *id)
{
    const struct inq_item_def *def = find_item(w, id);
    return def && def->vis_name && def->vis_name[0] ? def->vis_name : id;
}

static void log_item(struct inq_world *w, const char *action, const char *name)
{
    char line[INQ_WORLD_LOG_LINE_MAX];
    snprintf(line, sizeof line, "%s %s", action, name);
    inq_world_push_log(w, line);
}

static size_t find_inv_idx(const struct inq_world *w, const char *id)
{
    for (size_t i = 0u; i < w->inventory_count; ++i) {
        const char *item_id = w->inventory[i].item_id;
        size_t j = 0u;
        while (id[j] && ascii_lower(id[j]) == ascii_lower(item_id[j]))
            ++j;
        if (!id[j] && !item_id[j])
            return i;
    }
    return w->inventory_count;
}

static void restore_unequipped_durability(struct inq_world *w, const char *item_id,
                                         bool worn, int32_t dur, int32_t max_dur)
{
    if (!worn)
        return;
    size_t idx = find_inv_idx(w, item_id);
    if (idx >= w->inventory_count || max_dur <= 0)
        return;
    (void)inq_world_push_inv_worn(w, idx, dur);
}

/* Index equal to inventory_count represents unequipping without an incoming item. */
static bool change_equipment(struct inq_world *w, enum inq_equip_slot slot, size_t index)
{
    struct inq_world_inv_item saved[INQ_WORLD_MAX_INVENTORY];
    size_t saved_count = w->inventory_count;
    char saved_equip[INQ_EQUIP_COUNT][64];
    uint8_t saved_icon_tier[INQ_EQUIP_COUNT];
    char saved_icon_id[INQ_EQUIP_COUNT][64];
    memcpy(saved, w->inventory, sizeof saved);
    memcpy(saved_equip, w->equip, sizeof saved_equip);
    memcpy(saved_icon_tier, w->equip_icon_tier, sizeof saved_icon_tier);
    memcpy(saved_icon_id, w->equip_icon_id, sizeof saved_icon_id);
    if (!has_nul_str(saved_equip[slot], sizeof saved_equip[slot]))
        return false;
    const char *previous = saved_equip[slot];

    bool incoming = index < saved_count;
    enum inq_equip_slot conflict_slot = INQ_EQUIP_COUNT;
    if (incoming) {
        if (!has_nul_str(saved[index].item_id, sizeof saved[index].item_id) ||
            !has_nul_str(saved[index].vis_name, sizeof saved[index].vis_name))
            return false;
        const char *id = saved[index].item_id;
        if (strlen(id) >= sizeof w->equip[0] ||
            !inq_world_combat_valid_equip_slot(w, slot, id))
            return false;
        const struct inq_item_def *def = find_item(w, id);
        if (slot == INQ_EQUIP_WEAPON && def && def->two_handed &&
            saved_equip[INQ_EQUIP_SHIELD][0]) {
            conflict_slot = INQ_EQUIP_SHIELD;
        } else if (slot == INQ_EQUIP_SHIELD && saved_equip[INQ_EQUIP_WEAPON][0]) {
            if (!has_nul_str(saved_equip[INQ_EQUIP_WEAPON], sizeof saved_equip[INQ_EQUIP_WEAPON]))
                return false;
            const struct inq_item_def *wdef = find_item(w, saved_equip[INQ_EQUIP_WEAPON]);
            if (wdef && wdef->two_handed)
                conflict_slot = INQ_EQUIP_WEAPON;
        }
    }

    if (conflict_slot != INQ_EQUIP_COUNT &&
        !has_nul_str(saved_equip[conflict_slot], sizeof saved_equip[conflict_slot]))
        return false;

    const uint32_t inc_w_id = incoming ? inq_world_inv_worn_id_count(&saved[index]) : 0u;
    const uint32_t inc_wu = incoming ? inq_world_inv_worn_unid_count(&saved[index]) : 0u;
    const bool incoming_worn = inc_w_id > 0u;
    const int32_t incoming_max = incoming ? saved[index].max_durability : 0;
    const int32_t inc_q_id = incoming_worn ?
        (saved[index].durability < 0 ? 0 :
         (saved[index].durability >= incoming_max ? incoming_max - 1 : saved[index].durability))
        : incoming_max;
    const uint32_t inc_r_id = (incoming_worn && inc_q_id < incoming_max - 1 &&
                               saved[index].durability_rem < inc_w_id)
        ? saved[index].durability_rem : 0u;
    const int32_t incoming_dur = incoming_worn
        ? inq_world_inv_next_worn_durability(&saved[index]) : incoming_max;
    int32_t prev_dur = 0, prev_max = 0;
    bool prev_worn = previous[0] && inq_world_get_equip_durability(w, slot, &prev_dur, &prev_max);
    int32_t conf_dur = 0, conf_max = 0;
    bool conf_worn = conflict_slot != INQ_EQUIP_COUNT &&
                     inq_world_get_equip_durability(w, conflict_slot, &conf_dur, &conf_max);
    uint8_t prev_tier = (previous[0] && w->equip_icon_id[slot][0] &&
                         strcmp(w->equip_icon_id[slot], previous) == 0)
                        ? w->equip_icon_tier[slot] : 0u;
    uint8_t conf_tier = (conflict_slot != INQ_EQUIP_COUNT &&
                         w->equip_icon_id[conflict_slot][0] &&
                         strcmp(w->equip_icon_id[conflict_slot], saved_equip[conflict_slot]) == 0)
                        ? w->equip_icon_tier[conflict_slot] : 0u;
    uint8_t inc_tier = incoming ? saved[index].icon_tier : 0u;
    if (inc_w_id > 0u || inc_wu > 0u || prev_worn || conf_worn) {
        if (!inq_world_equip_durability_reserve(w))
            return false;
    }

    if (prev_worn &&
        !(incoming && strcmp(previous, saved[index].item_id) == 0 && saved[index].count == 1u)) {
        size_t prev_idx = find_inv_idx(w, previous);
        if (prev_idx < w->inventory_count &&
            inq_world_inv_worn_count(&w->inventory[prev_idx]) >= (uint32_t)INT32_MAX)
            return false;
    }
    if (conf_worn) {
        const char *conflict = saved_equip[conflict_slot];
        if (!(incoming && strcmp(conflict, saved[index].item_id) == 0 && saved[index].count == 1u)) {
            size_t conf_idx = find_inv_idx(w, conflict);
            if (conf_idx < w->inventory_count &&
                inq_world_inv_worn_count(&w->inventory[conf_idx]) >= (uint32_t)INT32_MAX)
                return false;
        }
    }

    if (incoming)
        consume_item(w, index);

    if (previous[0] && !inq_world_add_inventory(w, previous, item_label(w, previous), 1u))
        goto rollback;
    if (conflict_slot != INQ_EQUIP_COUNT) {
        const char *conflict = saved_equip[conflict_slot];
        if (!inq_world_add_inventory(w, conflict, item_label(w, conflict), 1u))
            goto rollback;
        memset(w->equip[conflict_slot], 0, sizeof w->equip[conflict_slot]);
    }
    memset(w->equip[slot], 0, sizeof w->equip[slot]);
    if (incoming)
        memcpy(w->equip[slot], saved[index].item_id, strlen(saved[index].item_id) + 1u);
    if ((slot <= INQ_EQUIP_GLOVES || conflict_slot <= INQ_EQUIP_GLOVES) &&
        !inq_world_combat_reload_player_lp2(w))
        goto rollback;
    if (incoming) {
        size_t rem_idx = find_inv_idx(w, saved[index].item_id);
        if (saved[index].count == 1u) {
            if (rem_idx == w->inventory_count)
                inq_world_clear_inv_item_meta(w, saved[index].item_id);
        } else if (incoming_worn && rem_idx < w->inventory_count) {
            const uint32_t next_w_id = inc_w_id - 1u;
            const uint32_t next_r_id = next_w_id > 0u && inc_r_id > 0u ? inc_r_id - 1u : 0u;
            (void)inq_world_set_inv_id_worn_pool(w, rem_idx, next_w_id, inc_q_id, next_r_id);
        }
    }
    if (conflict_slot != INQ_EQUIP_COUNT) {
        (void)inq_world_set_equip_durability(w, conflict_slot, 0, 0);
        restore_unequipped_durability(w, saved_equip[conflict_slot], conf_worn,
                                     conf_dur, conf_max);
        w->equip_icon_tier[conflict_slot] = 0u;
        w->equip_icon_id[conflict_slot][0] = '\0';
        if (conf_tier) {
            size_t cidx = find_inv_idx(w, saved_equip[conflict_slot]);
            if (cidx < w->inventory_count)
                w->inventory[cidx].icon_tier = conf_tier;
        }
    }
    if (previous[0])
        restore_unequipped_durability(w, previous, prev_worn, prev_dur, prev_max);
    if (prev_tier) {
        size_t pidx = find_inv_idx(w, previous);
        if (pidx < w->inventory_count)
            w->inventory[pidx].icon_tier = prev_tier;
    }
    if (incoming)
        (void)inq_world_set_equip_durability(w, slot, incoming_dur, incoming_max);
    else
        (void)inq_world_set_equip_durability(w, slot, 0, 0);
    if (incoming && inc_tier) {
        w->equip_icon_tier[slot] = inc_tier;
        memcpy(w->equip_icon_id[slot], saved[index].item_id, strlen(saved[index].item_id) + 1u);
    } else {
        w->equip_icon_tier[slot] = 0u;
        w->equip_icon_id[slot][0] = '\0';
    }

    if (incoming) {
        const struct inq_world_inv_item *item = &saved[index];
        log_item(w, "Equipped", item->vis_name[0] ? item->vis_name : item->item_id);
    } else {
        log_item(w, "Unequipped", item_label(w, previous));
    }
    inq_world_push_audio_cue(w, INQ_SFX_EQUIP, 0u, NULL);
    return true;

rollback:
    memcpy(w->equip, saved_equip, sizeof saved_equip);
    memcpy(w->equip_icon_tier, saved_icon_tier, sizeof saved_icon_tier);
    memcpy(w->equip_icon_id, saved_icon_id, sizeof saved_icon_id);
    memcpy(w->inventory, saved, sizeof saved);
    w->inventory_count = saved_count;
    if (incoming && (inc_w_id > 0u || inc_wu > 0u))
        (void)inq_world_restore_inv_worn_pools(w, index, &saved[index]);
    return false;
}

static void player_facing_delta(uint8_t player_dir, int32_t *out_dx, int32_t *out_dy);
static bool within_radius(int64_t dx, int64_t dy, int32_t radius);

static bool item_id_has_prefix(const char *id, const char *prefix)
{
    while (*prefix) {
        if (ascii_lower(*id++) != *prefix++)
            return false;
    }
    return true;
}

bool inq_world_use_or_equip_inv(struct inq_world *w, size_t inv_idx)
{
    if (!w || w->hp <= 0 || inv_idx >= w->inventory_count)
        return false;
    const struct inq_world_inv_item *item = &w->inventory[inv_idx];
    if (!has_nul_str(item->item_id, sizeof item->item_id) ||
        !has_nul_str(item->vis_name, sizeof item->vis_name) ||
        !item->count || !item->item_id[0])
        return false;
    if (item->count <= inq_world_inv_unidentified_count(item)) return false;

    const struct inq_item_def *def = find_item(w, item->item_id);
    bool is_std_potion = def ? def->type == 3u : !w->has_itm_db && potion_prefix(item->item_id);
    struct inq_alchemy_potion_info pinfo;
    bool is_crafted_potion = !is_std_potion && !def &&
                             inq_world_alchemy_parse_potion(w, item->item_id, &pinfo);
    if (is_std_potion || is_crafted_potion) {
        int32_t feedback_prev_hp = w->hp;
        const bool consumed_last = (item->count == 1u);
        const uint32_t worn_id = inq_world_inv_worn_id_count(item);
        if (!consumed_last && worn_id > 0u && !inq_world_equip_durability_reserve(w))
            return false;
        int32_t mastery = (int32_t)inq_world_skill_mastery(inq_world_alchemy_skill(w));
        if (is_std_potion) {
            int32_t type = def ? def->potion_type : 0;
            int32_t boost = mastery * 5;
            if (type == 0 || type == 3) {
                restore_vital(&w->hp, w->max_hp, 35 + boost);
            } else if (type == 1) {
                restore_vital(&w->mana, w->max_mana, 35 + boost);
            } else if (type == 2) {
                restore_vital(&w->stamina, w->max_stamina, 35 + boost);
                maybe_clear_exhaustion(w);
            } else {
                restore_vital(&w->hp, w->max_hp, 25 + boost);
                restore_vital(&w->mana, w->max_mana, 25 + boost);
                restore_vital(&w->stamina, w->max_stamina, 25 + boost);
                maybe_clear_exhaustion(w);
            }
        } else {
            unsigned int ess = 0u;
            for (unsigned int bits = pinfo.mask; bits != 0u; bits >>= 1)
                ess += bits & 1u;
            int32_t req_con = ess == 4u ? 10 : (pinfo.quality >= 5u ? 25 :
                                               pinfo.quality == 4u ? 15 : 1);
            if (w->con < req_con) {
                inq_world_push_log(w, "Constitution is too low.");
                return false;
            }
            if (ess == 4u) {
                int32_t gain = pinfo.quality >= 4u ? 2 : 1;
                switch (pinfo.mask) {
                case INQ_ALCH_STR | INQ_ALCH_DEX | INQ_ALCH_CON | INQ_ALCH_INT:
                    w->str = clamp_i32((int64_t)w->str + gain);
                    break;
                case INQ_ALCH_DEX | INQ_ALCH_CON | INQ_ALCH_INT | INQ_ALCH_SPD:
                    w->dex = clamp_i32((int64_t)w->dex + gain);
                    break;
                case INQ_ALCH_STR | INQ_ALCH_DEX | INQ_ALCH_CON | INQ_ALCH_SPD:
                    w->con = clamp_i32((int64_t)w->con + gain);
                    w->max_hp = clamp_i32((int64_t)w->max_hp + gain * 10);
                    w->hp = clamp_i32((int64_t)w->hp + gain * 10);
                    if (w->hp > w->max_hp) w->hp = w->max_hp;
                    break;
                case INQ_ALCH_STR | INQ_ALCH_CON | INQ_ALCH_INT | INQ_ALCH_SPD:
                    w->intel = clamp_i32((int64_t)w->intel + gain);
                    w->max_mana = clamp_i32((int64_t)w->max_mana + gain * 8);
                    w->mana = clamp_i32((int64_t)w->mana + gain * 8);
                    if (w->mana > w->max_mana) w->mana = w->max_mana;
                    break;
                case INQ_ALCH_STR | INQ_ALCH_DEX | INQ_ALCH_INT | INQ_ALCH_SPD:
                    w->cha = clamp_i32((int64_t)w->cha + gain);
                    break;
                }
            } else if (ess <= 3u) {
                int32_t quality = (int32_t)pinfo.quality;
                int32_t vital_amt = 25 + 15 * quality + 5 * mastery;
                if (pinfo.mask & INQ_ALCH_HEA)
                    restore_vital(&w->hp, w->max_hp, vital_amt);
                if (pinfo.mask & INQ_ALCH_MAN)
                    restore_vital(&w->mana, w->max_mana, vital_amt);
                if (pinfo.mask & INQ_ALCH_STA) {
                    restore_vital(&w->stamina, w->max_stamina, vital_amt);
                    maybe_clear_exhaustion(w);
                }
                if (pinfo.mask & INQ_ALCH_CLE)
                    restore_vital(&w->hp, w->max_hp, 15 * quality);
                if (strcmp(pinfo.key, "cle") == 0) {
                    w->debuff_poison_ticks = w->debuff_disease_ticks = w->debuff_curse_ticks = 0u;
                    w->debuff_bleed_ticks = w->debuff_blind_ticks = w->debuff_slow_ticks = 0u;
                } else if (strcmp(pinfo.key, "dexhea") == 0) w->debuff_poison_ticks = 0u;
                else if (strcmp(pinfo.key, "conhea") == 0) w->debuff_disease_ticks = 0u;
                else if (strcmp(pinfo.key, "conman") == 0) w->debuff_curse_ticks = 0u;
                else if (strcmp(pinfo.key, "dexman") == 0) {
                    w->debuff_slow_ticks = w->debuff_stun_ticks = 0u;
                } else if (strcmp(pinfo.key, "consta") == 0 || strcmp(pinfo.key, "inthea") == 0) {
                    w->debuff_blind_ticks = 0u;
                    maybe_clear_exhaustion(w);
                }
                if (pinfo.mask & (INQ_ALCH_STR | INQ_ALCH_DEX | INQ_ALCH_CON |
                                  INQ_ALCH_INT | INQ_ALCH_SPD | INQ_ALCH_CLE)) {
                    int32_t ticks = 180 + 60 * quality;
                    int32_t current_ticks = inq_world_potion_buff_ticks(w, pinfo.key);
                    if (ticks > current_ticks)
                        (void)inq_world_set_potion_buff(w, pinfo.key, ticks);
                }
            }
        }
        log_item(w, "Used", item->vis_name[0] ? item->vis_name : item->item_id);
        char consumed_id[sizeof(item->item_id)];
        if (consumed_last)
            memcpy(consumed_id, item->item_id, sizeof consumed_id);
        if (!consumed_last && worn_id > 0u)
            (void)inq_world_pop_inv_worn(w, inv_idx);
        consume_item(w, inv_idx);
        if (consumed_last)
            inq_world_clear_inv_item_meta(w, consumed_id);
        if (w->hp > feedback_prev_hp)
            inq_world_push_float_text(w, w->player_x, w->player_y, INQ_FTXT_HEAL, w->hp - feedback_prev_hp, NULL);
        inq_world_push_audio_cue(w, INQ_SFX_POTION, 0u, NULL);
        return true;
    }
    const char *id = item->item_id;
    int32_t school = -1;
    if (def && def->type == 15u) {
        school = def->magic_type;
    } else if (!def && item_id_has_prefix(id, "magickakniha") &&
               id[12] >= '1' && id[12] <= '7' && id[13] == '\0') {
        school = id[12] - '1';
    }
    if ((def && def->type == 15u) || school >= 0) {
        if ((unsigned)school >= INQ_MAGIC_SCHOOL_COUNT ||
            !inq_world_learn_magic_school(w, (enum inq_magic_school)school))
            return false;
        consume_item(w, inv_idx);
        return true;
    }
    if (def ? def->type == 16u :
        item_id_has_prefix(id, "magickysvitek") && id[13] == '\0') {
        if (!inq_world_learn_next_eligible_spell(w))
            return false;
        consume_item(w, inv_idx);
        return true;
    }
    if (def ? def->type == 4u :
        item_id_has_prefix(id, "pecet") && id[5] >= '1' && id[5] <= '9' && id[6] == '\0') {
        int32_t fx, fy;
        player_facing_delta(w->player_dir, &fx, &fy);
        int32_t tx = clamp_i32((int64_t)w->player_x + fx * 48);
        int32_t ty = clamp_i32((int64_t)w->player_y + fy * 48);
        int64_t closest_dist_sq = 360 * 360 + 1;
        for (size_t i = 0; i < w->npc_count; ++i) {
            const struct inq_world_npc *npc = &w->npcs[i];
            if (npc->dead || !npc->hostile)
                continue;
            int64_t dx = (int64_t)npc->x - w->player_x;
            int64_t dy = (int64_t)npc->y - w->player_y;
            if (!within_radius(dx, dy, 360))
                continue;
            int64_t dist_sq = dx * dx + dy * dy;
            if (dist_sq < closest_dist_sq) {
                closest_dist_sq = dist_sq;
                tx = npc->x;
                ty = npc->y;
            }
        }
        return inq_world_cast_seal(w, inv_idx, tx, ty);
    }
    enum inq_equip_slot slot = INQ_EQUIP_COUNT;
    if (def != NULL) {
        if (def->type == 14u && def->desc && def->desc[0] != '\0')
            return inq_world_open_book(w, inv_idx);
        if (def->req_level > w->level)
            return false;
        slot = slot_for_type(def->type);
    } else if (!w->has_itm_db) {
        slot = fallback_default_slot(item->item_id);
    } else {
        return false;
    }
    if (slot == INQ_EQUIP_RING && w->equip[INQ_EQUIP_RING][0] &&
        !w->equip[INQ_EQUIP_RING2][0])
        slot = INQ_EQUIP_RING2;
    if (slot == INQ_EQUIP_COUNT || strlen(item->item_id) >= sizeof w->equip[0] ||
        !inq_world_combat_valid_equip_slot(w, slot, item->item_id))
        return false;
    return change_equipment(w, slot, inv_idx);
}

bool inq_world_equip_inv_to_slot(struct inq_world *w, size_t inv_idx,
                                 enum inq_equip_slot target_slot)
{
    if (!w || w->hp <= 0 || inv_idx >= w->inventory_count ||
        (unsigned int)target_slot >= INQ_EQUIP_COUNT)
        return false;
    const struct inq_world_inv_item *item = &w->inventory[inv_idx];
    if (!has_nul_str(item->item_id, sizeof item->item_id) || !item->item_id[0] ||
        !has_nul_str(item->vis_name, sizeof item->vis_name) || !item->count ||
        item->count <= inq_world_inv_unidentified_count(item))
        return false;
    const struct inq_item_def *def = find_item(w, item->item_id);
    if ((w->has_itm_db && (!def || def->req_level > w->level)) ||
        !inq_world_combat_valid_equip_slot(w, target_slot, item->item_id))
        return false;
    return change_equipment(w, target_slot, inv_idx);
}

bool inq_world_unequip_slot(struct inq_world *w, enum inq_equip_slot slot)
{
    return w && w->hp > 0 && (unsigned int)slot < INQ_EQUIP_COUNT && w->equip[slot][0] &&
           has_nul_str(w->equip[slot], sizeof w->equip[slot]) &&
           (w->has_itm_db || equip_slot_matches(fallback_default_slot(w->equip[slot]), slot)) &&
           change_equipment(w, slot, w->inventory_count);
}

static void apply_vital_delta(int32_t *current, int32_t *max, int32_t delta)
{
    *max = clamp_i32((int64_t)*max + delta);
    const int64_t value = (int64_t)*current + delta;
    *current = value < 0 ? 0 : (value > *max ? *max : (int32_t)value);
}

bool inq_world_spend_stat(struct inq_world *w, uint8_t stat_idx)
{
    if (!w || w->hp <= 0 || w->stat_points <= 0)
        return false;
    int32_t *stats[] = {&w->str, &w->dex, &w->con, &w->intel, &w->cha};
    if (stat_idx >= sizeof stats / sizeof stats[0] || *stats[stat_idx] >= INT32_MAX)
        return false;
    int32_t old_hp, old_stamina, old_mana;
    int32_t new_hp, new_stamina, new_mana;
    inq_world_combat_calc_max_vitals(w->player_class, w->level, w->str, w->dex, w->con, w->intel,
                                     &old_hp, &old_stamina, &old_mana);
    ++*stats[stat_idx];
    inq_world_combat_calc_max_vitals(w->player_class, w->level, w->str, w->dex, w->con, w->intel,
                                     &new_hp, &new_stamina, &new_mana);
    apply_vital_delta(&w->hp, &w->max_hp, new_hp - old_hp);
    apply_vital_delta(&w->stamina, &w->max_stamina, new_stamina - old_stamina);
    apply_vital_delta(&w->mana, &w->max_mana, new_mana - old_mana);
    --w->stat_points;
    inq_world_push_audio_cue(w, INQ_SFX_STAT_SPEND, 0u, NULL);
    return true;
}

uint32_t inq_world_spell_id_for_slot(uint8_t slot)
{
    return slot < INQ_WORLD_CLASS_SPELLS ? class_spells[INQ_CLASS_PALADIN][slot].id : 0u;
}

uint32_t inq_world_spell_id_for_world(const struct inq_world *w, uint8_t slot)
{
    return slot < INQ_WORLD_CLASS_SPELLS ? class_spells[class_index(w)][slot].id : 0u;
}

const char *inq_world_spell_name(const struct inq_world *w, uint8_t slot)
{
    if (!w || slot >= INQ_WORLD_CLASS_SPELLS)
        return "";
    const struct class_spell *sp = &class_spells[class_index(w)][slot];
    const char *name = w->has_spell_names ? w->spell_names.names[sp->id] : NULL;
    return name && name[0] ? name : sp->name;
}

const char *inq_world_spell_desc(const struct inq_world *w, uint8_t slot)
{
    if (!w || slot >= INQ_WORLD_CLASS_SPELLS)
        return "";
    const struct class_spell *sp = &class_spells[class_index(w)][slot];
    if (w->has_ui_strings) {
        char key[32];
        snprintf(key, sizeof key, "SpellDesc_%u", sp->id);
        const char *loc = inq_world_ui_text(w, key, NULL);
        if (loc && loc[0])
            return loc;
    }
    return sp->desc;
}

int32_t inq_world_spell_mana_cost(uint8_t slot)
{
    return slot < INQ_WORLD_CLASS_SPELLS ? class_spells[INQ_CLASS_PALADIN][slot].cost : 0;
}

int32_t inq_world_spell_mana_cost_for_world(const struct inq_world *w, uint8_t slot)
{
    return slot < INQ_WORLD_CLASS_SPELLS ?
        effective_spell_cost(w, class_spells[class_index(w)][slot].cost) : 0;
}

void inq_world_select_spell(struct inq_world *w, uint8_t slot)
{
    if (w && slot < INQ_WORLD_CLASS_SPELLS) {
        w->selected_spell = slot;
        w->selected_catalog_spell = 0u;
        if (w->hotbar_slot >= INQ_WORLD_CLASS_SPELLS)
            w->hotbar_slot = slot;
    }
}

static uint64_t next_rng(struct inq_world *w)
{
    struct inq_rng r = { .state = w->combat_rng };
    uint64_t v = inq_rng_next_u64(&r);
    w->combat_rng = r.state;
    return v;
}

static int32_t roll_range(struct inq_world *w, int32_t low, int32_t high)
{
    if (high < low)
        high = low;
    uint64_t span = (uint64_t)((int64_t)high - low) + 1u;
    struct inq_rng r = { .state = w->combat_rng };
    uint32_t offset = span <= UINT32_MAX ? inq_rng_range_u32(&r, (uint32_t)span) :
                                         (uint32_t)(inq_rng_next_u64(&r) >> 32);
    w->combat_rng = r.state;
    return (int32_t)((int64_t)low + offset);
}

static uint8_t combat_chr_dir(int64_t dx, int64_t dy)
{
    if (dx == 0 && dy == 0)
        return 6u;
    uint64_t ax = dx < 0 ? 0u - (uint64_t)dx : (uint64_t)dx;
    uint64_t ay = dy < 0 ? 0u - (uint64_t)dy : (uint64_t)dy;
    if (ay <= (ax / 1000u) * 414u + (ax % 1000u) * 414u / 1000u)
        return dx < 0 ? 0u : 4u;
    if (ax <= (ay / 1000u) * 414u + (ay % 1000u) * 414u / 1000u)
        return dy < 0 ? 2u : 6u;
    if (dy < 0)
        return dx < 0 ? 1u : 3u;
    return dx < 0 ? 7u : 5u;
}

static void player_facing_delta(uint8_t player_dir, int32_t *out_dx, int32_t *out_dy)
{
    static const int32_t dx[] = { -1, -1, 0, 1, 1, 1, 0, -1 };
    static const int32_t dy[] = {  0, -1, -1, -1, 0, 1, 1, 1 };
    *out_dx = dx[player_dir & 7u];
    *out_dy = dy[player_dir & 7u];
}

static inline bool within_radius(int64_t dx, int64_t dy, int32_t radius)
{
    if (radius < 0)
        return false;
    uint64_t r = (uint64_t)radius;
    uint64_t ax = dx < 0 ? (uint64_t)(-(dx + 1)) + 1u : (uint64_t)dx;
    uint64_t ay = dy < 0 ? (uint64_t)(-(dy + 1)) + 1u : (uint64_t)dy;
    if (ax > r || ay > r)
        return false;
    return ax * ax + ay * ay <= r * r;
}

static bool segment_hits_circle(int32_t x0, int32_t y0, int32_t x1, int32_t y1,
                                int32_t cx, int32_t cy, int32_t radius,
                                double *out_t, int32_t *out_hx, int32_t *out_hy)
{
    double dx = (double)x1 - (double)x0, dy = (double)y1 - (double)y0;
    double ox = (double)x0 - (double)cx, oy = (double)y0 - (double)cy;
    double c = ox * ox + oy * oy - (double)radius * (double)radius;
    double half_b = ox * dx + oy * dy;
    double t = 0.0;
    if (c <= 0.0) {
        if (half_b > 0.0)
            return false;
    } else {
        double a = dx * dx + dy * dy;
        if (a <= 0.0)
            return false;
        double disc = half_b * half_b - a * c;
        if (disc < 0.0)
            return false;
        t = (-half_b - sqrt(disc)) / a;
        if (t < 0.0 || t > 1.0)
            return false;
    }
    double hx = (double)x0 + t * dx, hy = (double)y0 + t * dy;
    *out_t = t;
    *out_hx = clamp_i32((int64_t)llround(hx));
    *out_hy = clamp_i32((int64_t)llround(hy));
    return true;
}

static uint64_t combat_isqrt(uint64_t n)
{
    uint64_t root = 0u;
    uint64_t bit = UINT64_C(1) << 62;
    while (bit > n)
        bit >>= 2;
    for (; bit != 0u; bit >>= 2) {
        if (n >= root + bit) {
            n -= root + bit;
            root = (root >> 1) + bit;
        } else {
            root >>= 1;
        }
    }
    return root;
}

static int32_t q16_to_px_combat(int64_t q16)
{
    int64_t fraction = q16 % 65536;
    return clamp_i32(q16 / 65536 + (fraction >= 32768) - (fraction <= -32768));
}

static int64_t add_q16(int64_t pos, int64_t velocity)
{
    if (velocity > 0 && pos > INT64_MAX - velocity)
        return INT64_MAX;
    if (velocity < 0 && pos < INT64_MIN - velocity)
        return INT64_MIN;
    return pos + velocity;
}

static void combat_velocity(int64_t dx, int64_t dy, int32_t speed,
                            int32_t *vx, int32_t *vy)
{
    if ((dx == 0 && dy == 0) || speed <= 0) {
        *vx = 0;
        *vy = 0;
        return;
    }
    if (speed > 65536) {
        double length = sqrt((double)dx * dx + (double)dy * dy);
        *vx = clamp_i32((int64_t)llround(speed * (dx / length)));
        *vy = clamp_i32((int64_t)llround(speed * (dy / length)));
        return;
    }
    /* Bound the coordinates before computing a Q12 length. */
    const int64_t axis_limit = INT64_C(1) << 18;
    while (dx < -axis_limit || dx > axis_limit || dy < -axis_limit || dy > axis_limit) {
        dx /= 2;
        dy /= 2;
    }
    int64_t length = (int64_t)combat_isqrt((uint64_t)(dx * dx + dy * dy) << 24);
    if (length <= 0) {
        *vx = 0;
        *vy = 0;
        return;
    }
    int64_t scale = (int64_t)speed * 4096;
    int64_t x = dx * scale, y = dy * scale;
    *vx = (int32_t)((x + (x < 0 ? -length / 2 : length / 2)) / length);
    *vy = (int32_t)((y + (y < 0 ? -length / 2 : length / 2)) / length);
}

static bool death_delta_matches(const struct inq_world *w,
                                const struct inq_world_level_delta *delta,
                                size_t map_index)
{
    if (delta->kind != 4u || delta->map_index != map_index)
        return false;
    for (size_t i = 0; i < sizeof delta->level_name; ++i) {
        if (ascii_lower(delta->level_name[i]) != ascii_lower(w->level_name[i]))
            return false;
        if (!delta->level_name[i])
            return true;
    }
    return true;
}

bool inq_world_combat_npc_is_dead_delta(const struct inq_world *w, size_t map_index)
{
    if (!w || !w->level_deltas)
        return false;
    for (size_t i = 0; i < w->level_delta_count; ++i) {
        const struct inq_world_level_delta *delta = &w->level_deltas[i];
        if (delta->val != 0u && death_delta_matches(w, delta, map_index))
            return true;
    }
    return false;
}

bool inq_world_combat_record_death_delta(struct inq_world *w, size_t map_index)
{
    if (!w)
        return false;
    if (w->level_deltas) {
        for (size_t i = 0; i < w->level_delta_count; ++i) {
            struct inq_world_level_delta *delta = &w->level_deltas[i];
            if (death_delta_matches(w, delta, map_index)) {
                delta->val = 1u;
                return true;
            }
        }
    }
    if (w->level_delta_count >= INQ_WORLD_SAVE_MAX_RECORDS)
        return false;
    if (!w->level_deltas || w->level_delta_count >= w->level_delta_cap) {
        size_t max_cap = SIZE_MAX / sizeof *w->level_deltas;
        if (w->level_delta_cap > max_cap / 2u)
            return false;
        size_t cap = w->level_delta_cap ? w->level_delta_cap * 2u : 64u;
        if (cap <= w->level_delta_count || cap > max_cap)
            return false;
        struct inq_world_level_delta *deltas = realloc(w->level_deltas, cap * sizeof *deltas);
        if (!deltas)
            return false;
        w->level_deltas = deltas;
        w->level_delta_cap = cap;
    }
    struct inq_world_level_delta *delta = &w->level_deltas[w->level_delta_count++];
    *delta = (struct inq_world_level_delta){.kind = 4u, .map_index = map_index, .val = 1u};
    memcpy(delta->level_name, w->level_name, sizeof delta->level_name - 1u);
    lowercase(delta->level_name);
    return true;
}

bool inq_world_combat_clear_death_delta(struct inq_world *w, size_t map_index)
{
    if (!w || !w->level_deltas)
        return false;
    for (size_t i = 0u; i < w->level_delta_count; ++i) {
        if (death_delta_matches(w, &w->level_deltas[i], map_index)) {
            --w->level_delta_count;
            if (i < w->level_delta_count) {
                memmove(&w->level_deltas[i], &w->level_deltas[i + 1u],
                        (w->level_delta_count - i) * sizeof w->level_deltas[0]);
            }
            return true;
        }
    }
    return false;
}

int64_t inq_world_exp_for_next_level(int32_t level)
{
    if (level < 1)
        level = 1;
    if (level > 99)
        level = 99;
    return 110 * (int64_t)level * ((int64_t)level + 1) / 2;
}

void inq_world_combat_gain_exp(struct inq_world *w, int32_t amount)
{
    if (!w)
        return;
    if (amount > 0) inq_world_push_float_text(w, w->player_x, w->player_y, INQ_FTXT_XP, amount, NULL);
    w->exp = clamp_i32((int64_t)w->exp + amount);
    if (w->level < 1)
        w->level = 1;
    while (w->level < 99 && w->exp >= inq_world_exp_for_next_level(w->level)) {
        ++w->level;
        w->stat_points = clamp_i32((int64_t)w->stat_points + 3);
        w->max_hp = clamp_i32((int64_t)w->max_hp + 12);
        w->max_mana = clamp_i32((int64_t)w->max_mana + 6);
        w->max_stamina = clamp_i32((int64_t)w->max_stamina + 4);
        if (w->hp > 0) {
            w->hp = w->max_hp;
            w->mana = w->max_mana;
            w->stamina = w->max_stamina;
        }
        maybe_clear_exhaustion(w);
        (void)inq_world_add_skill_points(w, 2);
        inq_world_push_log(w, "Level up!");
        inq_world_push_audio_cue(w, INQ_SFX_LEVEL_UP, 0u, NULL);
    }
}

static void format_combat_s1(char *out, size_t cap, const char *tpl, const char *arg)
{
    if (cap == 0u)
        return;
    const char *slot = strstr(tpl, "%s");
    const char *parts[] = {tpl, arg, slot ? slot + 2 : ""};
    const size_t lengths[] = {slot ? (size_t)(slot - tpl) : strlen(tpl),
                              slot ? strlen(arg) : 0u, strlen(parts[2])};
    size_t used = 0u;
    for (size_t i = 0u; i < sizeof parts / sizeof parts[0]; ++i) {
        size_t available = cap - 1u - used;
        size_t count = lengths[i] < available ? lengths[i] : available;
        memcpy(out + used, parts[i], count);
        used += count;
    }
    out[used] = '\0';
}

static bool str_contains_ci(const char *s, const char *needle)
{
    if (!*needle)
        return true;
    for (; *s; ++s) {
        size_t i = 0u;
        while (needle[i] && s[i] && ascii_lower(s[i]) == ascii_lower(needle[i]))
            ++i;
        if (!needle[i])
            return true;
    }
    return false;
}

static bool party_try_drink_heal_potion(struct inq_world *w, struct inq_world_npc *member)
{
    if (!w || !member || w->party_forbid_potion || member->is_summon || member->dead ||
        member->potion_cd > 0u || member->max_hp <= 0 ||
        (int64_t)member->hp * 100 > (int64_t)member->max_hp * 40)
        return false;

    for (size_t i = 0u; i < w->inventory_count; ++i) {
        const struct inq_world_inv_item *item = &w->inventory[i];
        if (item->count <= inq_world_inv_unidentified_count(item) ||
            !has_nul_str(item->item_id, sizeof item->item_id) ||
            !has_nul_str(item->vis_name, sizeof item->vis_name))
            continue;
        const struct inq_item_def *def = find_item(w, item->item_id);
        struct inq_alchemy_potion_info pinfo;
        int32_t heal = 50;
        if (def) {
            if (def->type != 3u || (def->potion_type != 0 && def->potion_type != 3))
                continue;
        } else if (inq_world_alchemy_parse_potion(w, item->item_id, &pinfo) &&
                   (pinfo.mask & INQ_ALCH_HEA) != 0u) {
            heal = 30 + 20 * (int32_t)pinfo.quality;
        } else if (w->has_itm_db || !potion_prefix(item->item_id) ||
                   str_contains_ci(item->item_id, "man") || str_contains_ci(item->item_id, "stam")) {
            continue;
        }

        const bool consumed_last = item->count == 1u;
        const uint32_t worn_id = inq_world_inv_worn_id_count(item);
        if (!consumed_last && worn_id > 0u && !inq_world_equip_durability_reserve(w))
            return false;
        const char *label = item->vis_name[0] ? item->vis_name : item_label(w, item->item_id);
        char line[INQ_WORLD_LOG_LINE_MAX];
        format_combat_s1(line, sizeof line,
                         inq_world_ui_text(w, "Lang_PotionXDrank", "Used up %s"), label);
        char consumed_id[sizeof item->item_id];
        if (consumed_last)
            memcpy(consumed_id, item->item_id, sizeof consumed_id);
        restore_vital(&member->hp, member->max_hp, heal);
        member->potion_cd = 60u;
        if (!consumed_last && worn_id > 0u)
            (void)inq_world_pop_inv_worn(w, i);
        consume_item(w, i);
        if (consumed_last)
            inq_world_clear_inv_item_meta(w, consumed_id);
        inq_world_push_log(w, line);
        inq_world_push_audio_cue(w, INQ_SFX_POTION, 0u, NULL);
        return true;
    }
    return false;
}

static bool apply_party_member_damage(struct inq_world *w, size_t member_idx, int32_t raw_dmg)
{
    if (member_idx >= w->npc_count || w->npcs[member_idx].dead)
        return false;
    struct inq_world_npc *member = &w->npcs[member_idx];
    int64_t dmg = (int64_t)raw_dmg - member->armor / 4;
    int64_t hp = (int64_t)member->hp - (dmg < 1 ? 1 : dmg);
    if (hp > 0) {
        member->hp = (int32_t)hp;
        member->combat_state = INQ_NPC_HIT;
        member->state_ticks = 8u;
        member->moving = false;
        inq_world_push_audio_cue(w, INQ_SFX_MELEE_HIT, 0u,
                                 member->sfx_hit[0] ? member->sfx_hit : NULL);
        (void)party_try_drink_heal_potion(w, member);
        return false;
    }

    const char *name = member->vis_name[0] ? member->vis_name : member->id;
    const char *death_sound = member->sfx_death[0] ? member->sfx_death : NULL;
    char line[INQ_WORLD_LOG_LINE_MAX];
    if (member->is_summon) {
        format_combat_s1(line, sizeof line, "%s has fallen.", name);
        inq_world_push_log(w, line);
        inq_world_push_audio_cue(w, INQ_SFX_NPC_DEATH, 0u, death_sound);
        inq_world_remove_npc_at(w, member_idx);
        return true;
    }
    if (member->map_index < INQ_FMT_MAP_MAX_RECORDS &&
        !inq_world_combat_record_death_delta(w, member->map_index)) {
        member->hp = 1;
        member->combat_state = INQ_NPC_HIT;
        member->state_ticks = 8u;
        member->moving = false;
        return false;
    }

    member->hp = 0;
    member->dead = true;
    member->combat_state = INQ_NPC_DEAD;
    member->moving = false;
    member->state_ticks = 0u;
    format_combat_s1(line, sizeof line,
                     inq_world_ui_text(w, "FriendKilled_1", "%s has been killed."), name);
    inq_world_push_log(w, line);
    inq_world_push_audio_cue(w, INQ_SFX_NPC_DEATH, 0u, death_sound);
    (void)inq_world_run_npc_dlg_event(w, member_idx, INQ_NPC_EV_KILLED);
    return false;
}

bool inq_world_npc_has_spell(const struct inq_world_npc *npc, uint32_t spell_id)
{
    if (!npc || spell_id >= 70u)
        return false;
    return spell_id < 64u ? (npc->spell_flags_lo & (UINT64_C(1) << spell_id)) != 0u :
        (npc->spell_flags_hi & (1u << (spell_id - 64u))) != 0u;
}

bool inq_world_npc_is_fleeing(const struct inq_world_npc *npc)
{
    return npc && !npc->dead && npc->hostile &&
        inq_ai_should_flee(npc->hp, npc->max_hp, npc->cowardice);
}

static size_t npc_find_heal_potion_idx(const struct inq_world *w,
                                      const struct inq_world_npc *npc)
{
    if (!npc || npc->shop_type_mask != 0u)
        return SIZE_MAX;
    for (size_t i = 0u; i < npc->shop_item_count; ++i) {
        const char *id = npc->shop_items[i];
        if (!id[0])
            continue;
        const struct inq_item_def *def = find_item(w, id);
        if (def ? def->type == 3u && (def->potion_type == 0 || def->potion_type == 3) :
            potion_prefix(id) && !str_contains_ci(id, "man") && !str_contains_ci(id, "stam"))
            return i;
    }
    return SIZE_MAX;
}

static bool npc_drink_carried_potion(struct inq_world *w, struct inq_world_npc *npc)
{
    size_t idx = npc_find_heal_potion_idx(w, npc);
    if (idx == SIZE_MAX)
        return false;
    --npc->shop_item_count;
    if (idx < npc->shop_item_count)
        memmove(npc->shop_items[idx], npc->shop_items[idx + 1u],
                (npc->shop_item_count - idx) * sizeof npc->shop_items[0]);
    int32_t heal = npc->max_hp / 3;
    if (heal < 30)
        heal = 30;
    restore_vital(&npc->hp, npc->max_hp, heal);
    npc->potion_cd = 150u;
    char line[INQ_WORLD_LOG_LINE_MAX];
    format_combat_s1(line, sizeof line, "%s drank a potion",
                     npc->vis_name[0] ? npc->vis_name : npc->id);
    inq_world_push_log(w, line);
    inq_world_push_audio_cue(w, INQ_SFX_POTION, 0u, NULL);
    return true;
}

static void npc_alert_allies(struct inq_world *w, size_t idx, bool damaged)
{
    if (idx >= w->npc_count)
        return;
    struct inq_world_npc *npc = &w->npcs[idx];
    npc->alerted = true;
    const char *clip = (damaged && npc->sfx_call_help[0]) ?
        npc->sfx_call_help : npc->sfx_enemy_seen;
    if (clip[0] != '\0')
        inq_world_push_audio_cue(w, INQ_SFX_NPC_ALERT, 0u, clip);
    if ((npc->ai_flags & UINT32_C(0x04)) == 0u)
        return;
    int32_t hear = npc->hear_range > 0 ? npc->hear_range : 320;
    for (size_t j = 0u; j < w->npc_count; ++j) {
        struct inq_world_npc *other = &w->npcs[j];
        if (j != idx && !other->dead && !other->hostile && !other->alerted &&
            other->shop_type_mask == 0u && !inq_world_is_party_member(w, j) &&
            (other->ai_flags & UINT32_C(0x40)) == (npc->ai_flags & UINT32_C(0x40)) &&
            within_radius((int64_t)other->x - npc->x, (int64_t)other->y - npc->y, hear)) {
            other->hostile = true;
            other->alerted = true;
        }
    }
}

static size_t hostile_summon_count(const struct inq_world *w)
{
    size_t count = 0u;
    for (size_t i = 0u; i < w->npc_count; ++i) {
        const struct inq_world_npc *npc = &w->npcs[i];
        if (!npc->dead && npc->hostile && npc->is_synthetic)
            ++count;
    }
    return count;
}

static bool apply_npc_damage_from(struct inq_world *w, size_t npc_index, int32_t raw_dmg,
                                  enum inq_damage_type dmg_type, bool is_melee,
                                  bool reflect_to_player, size_t reflect_npc_idx,
                                  bool *out_attacker_removed)
{
    if (out_attacker_removed)
        *out_attacker_removed = false;
    if (npc_index >= w->npc_count || w->npcs[npc_index].dead)
        return false;
    if (inq_world_is_party_member(w, npc_index)) {
        uint32_t generation = w->level_gen;
        (void)apply_party_member_damage(w, npc_index, raw_dmg);
        if (reflect_to_player && w->level_gen == generation && npc_index < w->npc_count &&
            w->npcs[npc_index].dead)
            (void)inq_world_run_npc_dlg_event(w, npc_index, INQ_NPC_EV_PKILLED);
        return false;
    }
    struct inq_world_npc *npc = &w->npcs[npc_index];
    npc->hostile = true;
    int64_t dmg = raw_dmg;
    if (dmg_type == INQ_DMG_PHYSICAL)
        dmg -= ((int64_t)npc->armor + (npc->buff_armor_ticks > 0u ? 20 : 0)) / 4;
    if (dmg < 1)
        dmg = 1;
    int32_t eff_res = npc->resists[dmg_type];
    if (eff_res > 0) {
        eff_res -= (int32_t)inq_world_skill_mastery(inq_world_enemy_estimation_skill(w)) * 5;
        if (eff_res < 0)
            eff_res = 0;
    }
    if (eff_res >= 100) {
        inq_world_push_log(w, "Immune!");
        return false;
    }
    if (eff_res != 0) {
        dmg = dmg * (100 - eff_res) / 100;
        if (dmg < 1)
            dmg = 1;
    }
    if (npc->debuff_curse_ticks > 0u)
        dmg = clamp_i32(dmg * INT64_C(120) / 100);
    inq_world_push_float_text(w, npc->x, npc->y, INQ_FTXT_DMG, clamp_i32(dmg), NULL);
    w->last_combat_sfx_wx = npc->x;
    w->last_combat_sfx_has_wx = true;
    if (w->combat_feedback_enabled) {
        w->npc_hit_flash_s[npc_index] = 0.14f;
        if (!is_melee) { w->cam_shake_s = 0.12f; w->cam_shake_mag = 3.5f; ++w->cam_shake_seq; }
    }
    int64_t hp = (int64_t)npc->hp - dmg;
    if (hp > 0) {
        npc->hp = (int32_t)hp;
        npc->combat_state = INQ_NPC_HIT;
        npc->state_ticks = 8u;
        npc->moving = false;
        if (is_melee)
            inq_world_push_audio_cue(w, INQ_SFX_MELEE_HIT, 0u,
                                     npc->sfx_hit[0] ? npc->sfx_hit : NULL);
        if (inq_ai_should_call_help(npc->ai_flags, npc->alerted))
            npc_alert_allies(w, npc_index, true);
        if (is_melee && npc->buff_reflect_ticks > 0u &&
            !inq_world_is_party_member(w, npc_index)) {
            int32_t reflected = clamp_i32(dmg / 3);
            if (reflected < 1)
                reflected = 1;
            if (reflect_to_player && w->hp > 0) {
                (void)inq_world_combat_damage_player(w, reflected,
                                                    INQ_DMG_MAGIC, false, npc->map_index);
            } else if (reflect_npc_idx < w->npc_count &&
                       reflect_npc_idx != npc_index &&
                       inq_world_is_party_member(w, reflect_npc_idx)) {
                bool removed = apply_party_member_damage(w, reflect_npc_idx, reflected);
                if (out_attacker_removed)
                    *out_attacker_removed = removed;
            }
        }
        return true;
    }

    bool already_recorded = inq_world_combat_npc_is_dead_delta(w, npc->map_index);
    if (!inq_world_combat_record_death_delta(w, npc->map_index)) {
        npc->hp = 1;
        npc->dead = false;
        npc->combat_state = INQ_NPC_HIT;
        npc->state_ticks = 8u;
        npc->moving = false;
        return true;
    }

    npc->hp = 0;
    npc->dead = true;
    npc->combat_state = INQ_NPC_DEAD;
    npc->moving = false;
    npc->state_ticks = 0u;
    if (!already_recorded) {
        int32_t exp_gain = npc->exp_gain > 0 ? npc->exp_gain : 15;
        inq_world_combat_gain_exp(w, exp_gain);
        int32_t min_money = npc->min_money < 0 ? 0 : npc->min_money;
        if (npc->max_money >= min_money && npc->max_money > 0) {
            int32_t gold = roll_range(w, min_money, npc->max_money);
            w->gold = clamp_i32((int64_t)w->gold + gold);
            if (gold > 0) {
                inq_world_push_float_text(w, npc->x, npc->y, INQ_FTXT_GOLD, gold, NULL);
                if (w->drop_chime_kind < 1u) w->drop_chime_kind = 1u;
            }
        }
    }
    log_item(w, "Killed", npc->vis_name[0] ? npc->vis_name : npc->id);
    inq_world_push_audio_cue(w, INQ_SFX_NPC_DEATH, 0u,
                             npc->sfx_death[0] ? npc->sfx_death : NULL);
    if (!already_recorded && !npc->is_summon && !inq_world_is_party_member(w, npc_index))
        (void)inq_world_drop_npc_loot(w, npc);
    uint32_t generation = w->level_gen;
    (void)inq_world_run_npc_dlg_event(w, npc_index, INQ_NPC_EV_KILLED);
    if (reflect_to_player && w->level_gen == generation && npc_index < w->npc_count)
        (void)inq_world_run_npc_dlg_event(w, npc_index, INQ_NPC_EV_PKILLED);
    return true;
}

static bool apply_npc_damage_typed(struct inq_world *w, size_t npc_index, int32_t raw_dmg,
                                   enum inq_damage_type dmg_type, bool is_melee)
{
    return apply_npc_damage_from(w, npc_index, raw_dmg, dmg_type, is_melee, false,
                                 SIZE_MAX, NULL);
}

bool inq_world_combat_apply_npc_damage_typed(struct inq_world *w, size_t npc_index,
                                             int32_t raw_dmg, enum inq_damage_type dmg_type,
                                             bool is_melee)
{
    if (!w || (unsigned)dmg_type >= INQ_DMG_TYPE_COUNT)
        return false;
    if (w->eternal_bonus_power > 0)
        raw_dmg = clamp_i32((int64_t)raw_dmg + w->eternal_bonus_power);
    if (npc_index >= w->npc_count || w->npcs[npc_index].dead)
        return false;
    if (!w->npcs[npc_index].hostile) {
        uint32_t generation = w->level_gen;
        (void)inq_world_run_npc_dlg_event(w, npc_index, INQ_NPC_EV_FRIENDATTACK);
        if (w->level_gen != generation || npc_index >= w->npc_count || w->npcs[npc_index].dead)
            return false;
    }
    return apply_npc_damage_from(w, npc_index, raw_dmg, dmg_type, is_melee, true,
                                 SIZE_MAX, NULL);
}

uint64_t inq_world_combat_next_rng(struct inq_world *w)
{
    return next_rng(w);
}

static void maybe_break_stealth_after_action(struct inq_world *w)
{
    if (!w->stealth_active)
        return;
    const uint8_t m = inq_world_skill_mastery(inq_world_stealth_skill(w));
    if (m < 3u) {
        inq_world_break_stealth(w, false);
        return;
    }
    const uint64_t keep_pct = (m >= 4u) ? 70u : 40u;
    if (next_rng(w) % 100u >= keep_pct)
        inq_world_break_stealth(w, false);
    else
        inq_world_push_log(w, "Remained hidden");
}

void inq_world_trigger_player_anim(struct inq_world *w, enum inq_player_anim_mode mode)
{
    if (!w || (w->hp <= 0 && mode != INQ_PANIM_DEATH))
        return;
    if (mode == INQ_PANIM_HIT) {
        switch (w->player_anim_mode) {
        case INQ_PANIM_ATTACK1:
        case INQ_PANIM_ATTACK2:
        case INQ_PANIM_LATTACK:
        case INQ_PANIM_SPELL1:
        case INQ_PANIM_SPELL2:
            return;
        default:
            break;
        }
    }
    w->player_anim_mode = (uint8_t)mode;
    w->anim_frame = 0u;
    w->anim_elapsed_ms = 0u;
    w->player_idle_wait_ms = 0u;
}

void inq_world_combat_after_offensive_action(struct inq_world *w)
{
    w->buff_spiritual_shield_ticks = 0u;
    maybe_break_stealth_after_action(w);
}

bool inq_world_combat_attack_npc(struct inq_world *w, size_t npc_index)
{
    if (w && w->attack_cd > 0 && !w->dlg.active && w->hp > 0 &&
        w->debuff_stun_ticks == 0u && npc_index < w->npc_count && !w->npcs[npc_index].dead) {
        w->queued_action_kind = 1u;
        w->queued_npc_idx = npc_index;
        w->queued_action_ticks = 5u;
        return false;
    }
    if (!w || w->dlg.active || w->hp <= 0 || w->attack_cd > 0 || w->debuff_stun_ticks > 0u ||
        npc_index >= w->npc_count || w->npcs[npc_index].dead)
        return false;
    const struct inq_world_npc *npc = &w->npcs[npc_index];
    const struct inq_item_def *wdef = find_item(w, w->equip[INQ_EQUIP_WEAPON]);
    int64_t dx = (int64_t)npc->x - w->player_x;
    int64_t dy = (int64_t)npc->y - w->player_y;
    if (!within_radius(dx, dy, w->player_ranged_weapon ? 380 : 88) ||
        !inq_world_segment_walkable(w, w->player_x, w->player_y, npc->x, npc->y))
        return false;

    if (!npc->hostile) {
        uint32_t generation = w->level_gen;
        (void)inq_world_run_npc_dlg_event(w, npc_index, INQ_NPC_EV_FRIENDATTACK);
        if (w->level_gen != generation || npc_index >= w->npc_count || w->npcs[npc_index].dead)
            return true;
        npc = &w->npcs[npc_index];
    }

    if (w->party_stance == INQ_PARTY_STANCE_ATTACK_TARGET && !w->has_party_target) {
        w->has_party_target = true;
        w->party_target_npc = (int32_t)npc_index;
    }
    if (w->max_stamina > 0) {
        int32_t cost = 1 + (wdef && wdef->rza_milli > 0 ? wdef->rza_milli / 150 : 0);
        if (cost > 6)
            cost = 6;
        if (w->combat_stance == INQ_COMBAT_STANCE_AGGRESSIVE)
            ++cost;
        else if (w->combat_stance == INQ_COMBAT_STANCE_DEFENSIVE && cost > 1)
            --cost;
        if (w->divine_strike_ticks > 0u)
            cost *= 2;
        w->stamina = w->stamina > cost ? w->stamina - cost : 0;
        if (w->stamina == 0) {
            w->exhausted = true;
            w->run_mode = false;
            inq_world_push_log(w, inq_world_ui_text(w, "NegEff_Weak", "Exhaustion"));
        }
    }
    w->attack_cd = w->combat_stance == INQ_COMBAT_STANCE_AGGRESSIVE ? 14 :
                   w->combat_stance == INQ_COMBAT_STANCE_DEFENSIVE ? 20 : 16;
    if (w->exhausted)
        w->attack_cd += 4;
    if (w->debuff_slow_ticks > 0u)
        w->attack_cd += 4;
    w->player_dir = dx || dy ? combat_chr_dir(dx, dy) : 6u;
    inq_world_trigger_player_anim(w, w->player_ranged_weapon ? INQ_PANIM_LATTACK :
                                (w->player_anim_next_atk ? INQ_PANIM_ATTACK2 : INQ_PANIM_ATTACK1));
    w->player_anim_next_atk ^= 1u;
    inq_world_push_audio_cue(w, INQ_SFX_MELEE_SWING, 0u, NULL);
    const bool was_stealthed = w->stealth_active;
    const bool can_miss = npc->armor > 0 || npc->skill_defense > 0u || npc->npc_dex > 0 ||
                          w->exhausted || w->combat_stance == INQ_COMBAT_STANCE_DEFENSIVE;
    int32_t hit_pct = 100;
    if (can_miss) {
        int64_t npc_def = (int64_t)npc->armor + npc->npc_dex / 2 + npc->npc_spd / 2 +
                          (int64_t)npc->skill_defense * 2;
        npc_def -= (npc->debuff_blind_ticks > 0u ? 20 : 0) +
                   (npc->debuff_curse_ticks > 0u ? 15 : 0);
        int32_t atk = inq_world_player_attack_rating(w);
        hit_pct = clamp_i32(92 + (atk - npc_def) * 2);
        if (hit_pct < 15)
            hit_pct = 15;
        if (hit_pct > 100)
            hit_pct = 100;
    }
    if (hit_pct < 100 && next_rng(w) % 100u >= (uint64_t)hit_pct) {
        inq_world_push_log(w, "Missed!");
        inq_world_push_float_text(w, npc->x, npc->y, INQ_FTXT_MISS, 0, NULL);
        w->last_combat_sfx_wx = npc->x; w->last_combat_sfx_has_wx = true;
        if (!inq_world_is_party_member(w, npc_index))
            w->npcs[npc_index].hostile = true;
        inq_world_combat_after_offensive_action(w);
        (void)inq_world_wear_equip_slot(w, INQ_EQUIP_WEAPON, 1);
        return true;
    }
    int32_t low, high;
    inq_world_player_dmg_range(w, &low, &high);
    const bool behind = inq_world_is_behind_npc(w, npc);
    const bool unaware = was_stealthed || (behind && npc->combat_state != INQ_NPC_CHASE &&
                                          npc->combat_state != INQ_NPC_ATTACK);
    int32_t raw_dmg = roll_range(w, low, high);
    if (w->player_ranged_weapon)
        raw_dmg = clamp_i32((int64_t)raw_dmg + inq_world_ranged_skill(w) + w->dex / 4);
    if (w->eternal_bonus_power > 0)
        raw_dmg = clamp_i32((int64_t)raw_dmg + w->eternal_bonus_power);
    const int32_t amb_skill = unaware ? inq_world_ambush_skill(w) : 0;
    const int32_t melee_skill = inq_world_melee_skill(w);
    bool stun_hit = false;
    bool critical = false;
    if (amb_skill >= 1) {
        const uint8_t amb_m = inq_world_skill_mastery(amb_skill);
        const int64_t mult = 150 + 35 * (int64_t)amb_m + 2 * (int64_t)amb_skill;
        int64_t amb_dmg = (int64_t)raw_dmg * mult / 100;
        bool instakill = false;
        if (amb_m >= 3u && npc->max_hp < 400 && npc->level <= (int64_t)w->level + 2) {
            const uint64_t ik_pct = (amb_m >= 4u) ? 20u : 10u;
            if (next_rng(w) % 100u < ik_pct) {
                amb_dmg = (int64_t)npc->hp + (npc->armor > 0 ? (int64_t)npc->armor : 0) + 1;
                instakill = true;
            }
        }
        if (instakill) {
            inq_world_push_log(w, "Ambush! Instant kill!");
        } else {
            int64_t crit_pct = 15 + 10 * (int64_t)amb_m + amb_skill;
            if (crit_pct > 75)
                crit_pct = 75;
            if (next_rng(w) % 100u < (uint64_t)crit_pct) {
                amb_dmg = amb_dmg * 3 / 2;
                critical = true;
                inq_world_push_log(w, "Ambush critical hit!");
            } else {
                inq_world_push_log(w, "Ambush strike!");
            }
        }
        raw_dmg = clamp_i32(amb_dmg);
    } else if (w->divine_strike_ticks > 0u || melee_skill >= 6) {
        int32_t crit_skill = melee_skill;
        if (w->divine_strike_ticks > 0u) {
            int32_t ds = w->player_class == INQ_CLASS_THIEF
                ? inq_world_magical_attack_skill(w)
                : inq_world_divine_strike_skill(w);
            if (ds > crit_skill)
                crit_skill = ds;
        }
        int32_t crit_pct = 15 + (int32_t)inq_world_skill_mastery(crit_skill) * 10;
        if (crit_pct > 75)
            crit_pct = 75;
        if (next_rng(w) % 100u < (uint64_t)crit_pct) {
            raw_dmg = clamp_i32((int64_t)raw_dmg * 3 / 2);
            critical = true;
            inq_world_push_log(w, "Critical hit!");
            stun_hit = w->divine_strike_ticks > 0u;
        }
    }
    uint32_t feedback_cursor = w->float_text_cursor;
    size_t npc_count = w->npc_count;
    enum inq_damage_type weapon_type = INQ_DMG_PHYSICAL;
    if (wdef && wdef->magic_type > 0 && wdef->magic_type <= 5)
        weapon_type = (enum inq_damage_type)wdef->magic_type;
    bool dealt = apply_npc_damage_from(w, npc_index, raw_dmg, weapon_type, true,
                                      true, SIZE_MAX, NULL);
    if (dealt && critical) {
        if (w->floating_combat_text_enabled && w->float_text_cursor != feedback_cursor) {
            uint32_t slot = feedback_cursor % INQ_FLOAT_TEXT_MAX;
            if (w->float_texts[slot].kind == INQ_FTXT_DMG) {
                w->float_texts[slot].kind = INQ_FTXT_CRIT;
                w->float_texts[slot].max_s = 1.1f;
            }
        }
        if (w->combat_feedback_enabled) {
            w->cam_shake_s = 0.12f; w->cam_shake_mag = 4.0f; ++w->cam_shake_seq;
        }
    }
    if (dealt && stun_hit && w->npc_count == npc_count && !w->npcs[npc_index].dead)
        w->npcs[npc_index].state_ticks = 18u;
    (void)inq_world_wear_equip_slot(w, INQ_EQUIP_WEAPON, 1);
    inq_world_combat_after_offensive_action(w);
    return true;
}

bool inq_world_combat_attack_in_place(struct inq_world *w, int32_t world_x, int32_t world_y)
{
    if (w && w->attack_cd > 0 && !w->dlg.active && w->hp > 0 && w->debuff_stun_ticks == 0u) {
        w->queued_action_kind = 2u;
        w->queued_x = world_x;
        w->queued_y = world_y;
        w->queued_action_ticks = 5u;
        return false;
    }
    if (!w || w->dlg.active || w->hp <= 0 || w->attack_cd > 0 || w->debuff_stun_ticks > 0u)
        return false;
    w->has_target = false;
    w->path_count = 0u;
    w->path_index = 0u;
    w->player_moving = false;
    w->pending_kind = INQ_INTERACT_NONE;
    w->pending_index = -1;
    w->move_dir_x = 0;
    w->move_dir_y = 0;

    int64_t adx = (int64_t)world_x - w->player_x;
    int64_t ady = (int64_t)world_y - w->player_y;
    if (adx != 0 || ady != 0)
        w->player_dir = combat_chr_dir(adx, ady);

    size_t best_idx = w->npc_count;
    int64_t best_d2 = INT64_MAX;
    bool best_on_cursor = false;
    for (size_t i = 0u; i < w->npc_count; ++i) {
        const struct inq_world_npc *npc = &w->npcs[i];
        if (npc->dead || inq_world_is_party_member(w, i) ||
            (!npc->hostile && !w->attack_mode))
            continue;
        int64_t pdx = (int64_t)npc->x - w->player_x;
        int64_t pdy = (int64_t)npc->y - w->player_y;
        if (!within_radius(pdx, pdy, w->player_ranged_weapon ? 380 : 88) ||
            !inq_world_segment_walkable(w, w->player_x, w->player_y, npc->x, npc->y))
            continue;
        int64_t cdx = (int64_t)world_x - npc->x;
        int64_t cdy = (int64_t)world_y - npc->y;
        if (within_radius(cdx, cdy, 48)) {
            int64_t d2 = cdx * cdx + cdy * cdy;
            if (!best_on_cursor || d2 < best_d2) {
                best_on_cursor = true;
                best_d2 = d2;
                best_idx = i;
            }
        } else if (!best_on_cursor &&
                   (adx == 0 && ady == 0 ? true : (pdx * adx + pdy * ady > 0))) {
            int64_t d2 = pdx * pdx + pdy * pdy;
            if (d2 < best_d2) {
                best_d2 = d2;
                best_idx = i;
            }
        }
    }
    if (best_idx < w->npc_count)
        return inq_world_combat_attack_npc(w, best_idx);

    w->attack_cd = w->combat_stance == INQ_COMBAT_STANCE_AGGRESSIVE ? 14 :
                   w->combat_stance == INQ_COMBAT_STANCE_DEFENSIVE ? 20 : 16;
    if (w->exhausted)
        w->attack_cd += 4;
    if (w->debuff_slow_ticks > 0u)
        w->attack_cd += 4;
    inq_world_trigger_player_anim(w, w->player_ranged_weapon ? INQ_PANIM_LATTACK :
                                (w->player_anim_next_atk ? INQ_PANIM_ATTACK2 : INQ_PANIM_ATTACK1));
    w->player_anim_next_atk ^= 1u;
    inq_world_push_audio_cue(w, INQ_SFX_MELEE_SWING, 0u, NULL);
    return true;
}

void inq_world_combat_set_hostile(struct inq_world *w, size_t npc_index, bool group)
{
    if (!w || npc_index >= w->npc_count || w->npcs[npc_index].dead)
        return;
    struct inq_world_npc *npc = &w->npcs[npc_index];
    npc->hostile = true;
    (void)next_rng(w);
    if (!group)
        return;

    for (size_t i = 0; i < w->npc_count; ++i) {
        struct inq_world_npc *other = &w->npcs[i];
        if (!other->dead && other->alignment == npc->alignment &&
            within_radius((int64_t)other->x - npc->x, (int64_t)other->y - npc->y, 400))
            other->hostile = true;
    }
}

static bool launch_projectile(struct inq_world *w, uint8_t slot, int32_t target_x,
                              int32_t target_y)
{
    struct inq_world_projectile *proj = NULL;
    for (size_t i = 0; i < INQ_WORLD_MAX_PROJS; ++i) {
        if (!w->projs[i].active) {
            proj = &w->projs[i];
            break;
        }
    }
    if (!proj)
        return false;

    const size_t proj_idx = (size_t)(proj - w->projs);
    ++w->proj_gen[proj_idx];

    const struct class_spell *sp = &class_spells[class_index(w)][slot];
    const char *name = sp->projectile;
    const struct inq_proj_detail *def = w->has_proj_db ?
        inq_proj_details_find(&w->proj_db, name) : NULL;
    int32_t speed = def ? def->speed / 40 : 16;
    if (speed < 10)
        speed = 10;
    if (speed > 28)
        speed = 28;

    int64_t dx = (int64_t)target_x - w->player_x;
    int64_t dy = (int64_t)target_y - w->player_y;
    if (!dx && !dy) {
        int32_t facing_x, facing_y;
        player_facing_delta(w->player_dir, &facing_x, &facing_y);
        dx = facing_x;
        dy = facing_y;
    }
    *proj = (struct inq_world_projectile){
        .active = true, .spell_slot = slot,
        .x = w->player_x, .y = w->player_y,
        .x_q16 = (int64_t)w->player_x * 65536,
        .y_q16 = (int64_t)w->player_y * 65536,
        .target_x = target_x, .target_y = target_y,
        .damage = clamp_i32((int64_t)sp->damage + w->intel),
        .aoe_radius = sp->radius,
        .max_range = def && def->range > 0 ?
            (def->range > 16384 ? 16384u : (uint32_t)def->range) : 240u
    };
    double len = sqrt((double)dx * dx + (double)dy * dy);
    proj->vx_q16 = (int64_t)llround((double)dx * speed * 65536.0 / len);
    proj->vy_q16 = (int64_t)llround((double)dy * speed * 65536.0 / len);
    proj->vx = q16_to_px_combat(proj->vx_q16);
    proj->vy = q16_to_px_combat(proj->vy_q16);
    proj->dir = combat_chr_dir(proj->vx_q16, proj->vy_q16);
    snprintf(proj->proj_name, sizeof proj->proj_name, "%s", name);
    (void)inq_world_load_pro(w, proj->proj_name, proj->dir);
    return true;
}

static bool cast_class_slot_spell(struct inq_world *w, uint8_t slot, int32_t target_x, int32_t target_y)
{
    if (!w || w->dlg.active || w->hp <= 0 || slot >= INQ_WORLD_CLASS_SPELLS)
        return false;
    const struct class_spell *sp = &class_spells[class_index(w)][slot];
    int32_t cost = effective_spell_cost(w, sp->cost);
    if (w->mana < cost)
        return false;
    if (sp->projectile && !launch_projectile(w, slot, target_x, target_y))
        return false;

    w->mana -= cost;
    if (target_x != w->player_x || target_y != w->player_y)
        w->player_dir = combat_chr_dir((int64_t)target_x - w->player_x,
                                       (int64_t)target_y - w->player_y);
    int32_t feedback_prev_hp = w->hp;
    switch (slot) {
    case 0:
        restore_vital(&w->hp, w->max_hp, INT64_C(40) + (int64_t)w->intel * 2);
        break;
    case 1:
        if (class_index(w) == INQ_CLASS_PRIEST) {
            restore_vital(&w->hp, w->max_hp, INT64_C(25) + w->intel);
            restore_vital(&w->stamina, w->max_stamina, INT64_C(35) + w->intel);
        } else {
            restore_vital(&w->stamina, w->max_stamina, INT64_C(50) + w->intel);
        }
        maybe_clear_exhaustion(w);
        break;
    case 2: w->buff_bless_ticks = 300u; break;
    case 3: w->buff_shield_ticks = 300u; break;
    case 4: w->buff_fire_ticks = 300u; break;
    default: break;
    }
    if (w->hp > feedback_prev_hp)
        inq_world_push_float_text(w, w->player_x, w->player_y, INQ_FTXT_HEAL, w->hp - feedback_prev_hp, NULL);
    log_item(w, "Cast", inq_world_spell_name(w, slot));
    inq_world_push_audio_cue(w, INQ_SFX_SPELL_CAST, slot, NULL);
    if (sp->projectile != NULL)
        inq_world_combat_after_offensive_action(w);
    else if (w->stealth_active)
        maybe_break_stealth_after_action(w);
    inq_world_trigger_player_anim(w, sp->projectile != NULL ? INQ_PANIM_SPELL2 : INQ_PANIM_SPELL1);
    return true;
}

static bool combat_eq_ci(const char *a, const char *b)
{
    while (*a && ascii_lower(*a) == ascii_lower(*b)) {
        ++a;
        ++b;
    }
    return *a == *b;
}

static void combat_clear_pdd_flags(struct inq_world *w, const char *key)
{
    if (!w || !key || !key[0])
        return;
    for (size_t k = 0u; k < w->script_flag_count; ++k) {
        struct inq_world_script_var *pv = &w->script_flags[k];
        if (strncmp(pv->scope, "$pdd:", 5u) == 0 && combat_eq_ci(pv->name, key))
            pv->value = 0;
    }
}

bool inq_world_spell_is_available(const struct inq_world *w, uint32_t spell_id)
{
    if (!w)
        return false;
    enum inq_player_class cls = class_index(w);
    for (size_t s = 0u; s < INQ_WORLD_CLASS_SPELLS; ++s) {
        if (class_spells[cls][s].id == spell_id)
            return true;
    }

    /* Pre-L3-02 class magic school caps. */
    if (spell_id == 17u && (cls == INQ_CLASS_PRIEST || cls == INQ_CLASS_THIEF))
        return true;
    if (spell_id == 49u && cls == INQ_CLASS_PRIEST)
        return true;
    return inq_world_magic_spell_catalog_available(w, spell_id);
}

bool inq_world_cast_spell_by_id(struct inq_world *w, uint32_t spell_id,
                               int32_t target_x, int32_t target_y)
{
    if (!w || w->dlg.active || w->hp <= 0 || !inq_world_spell_is_available(w, spell_id))
        return false;
    if (spell_id != 17u && spell_id != 49u) {
        const struct class_spell *spells = class_spells[class_index(w)];
        for (size_t s = 0u; s < INQ_WORLD_CLASS_SPELLS; ++s) {
            if (spells[s].id == spell_id)
                return cast_class_slot_spell(w, (uint8_t)s, target_x, target_y);
        }
        if (inq_world_magic_cast_catalog_spell(w, spell_id, target_x, target_y)) {
            if (target_x != w->player_x || target_y != w->player_y)
                w->player_dir = combat_chr_dir((int64_t)target_x - w->player_x,
                                               (int64_t)target_y - w->player_y);
            return true;
        }
        return false;
    }

    const bool hounds = spell_id == 17u;
    const int32_t cost = effective_spell_cost(w, hounds ? 28 : 32);
    if (w->mana < cost || w->party_spell_cd > 0u ||
        (hounds && inq_world_summon_count(w) >= INQ_WORLD_MAX_SUMMONS))
        return false;

    const char *resurrected = NULL;
    if (!hounds) {
        bool clicked_unreachable = false;
        size_t target_idx = inq_world_find_resurrect_target(w, target_x, target_y, &clicked_unreachable);
        if (target_idx == SIZE_MAX && clicked_unreachable)
            return false;
        if (target_idx < w->npc_count) {
            struct inq_world_npc *npc = &w->npcs[target_idx];
            if (npc->map_index < INQ_FMT_MAP_MAX_RECORDS)
                (void)inq_world_combat_clear_death_delta(w, npc->map_index);
            npc->dead = false;
            npc->hp = npc->max_hp > 1 ? npc->max_hp / 2 : 1;
            npc->combat_state = INQ_NPC_IDLE;
            npc->hostile = false;
            npc->state_ticks = 0u;
            npc->moving = false;
            const char *alias_target = NULL;
            if (npc->dialogue[0]) {
                for (size_t f = 0u; f < w->script_flag_count; ++f) {
                    const struct inq_world_script_var *fv = &w->script_flags[f];
                    if (strncmp(fv->scope, "$pa:", 4u) == 0 && fv->value != 0 &&
                        combat_eq_ci(fv->scope + 4u, npc->dialogue)) {
                        alias_target = fv->name;
                        break;
                    }
                }
            }
            bool flipped_direct = false;
            for (size_t f = 0u; f < w->script_flag_count; ++f) {
                struct inq_world_script_var *fv = &w->script_flags[f];
                if (strcmp(fv->scope, "$party") == 0 && fv->value == 2 &&
                    combat_eq_ci(fv->name, npc->id)) {
                    fv->value = 1;
                    combat_clear_pdd_flags(w, fv->name);
                    flipped_direct = true;
                }
            }
            if (!flipped_direct) {
                for (size_t f = 0u; f < w->script_flag_count; ++f) {
                    struct inq_world_script_var *fv = &w->script_flags[f];
                    if (strcmp(fv->scope, "$party") == 0 && fv->value == 2 &&
                        ((npc->dialogue[0] && combat_eq_ci(fv->name, npc->dialogue)) ||
                         (alias_target && combat_eq_ci(fv->name, alias_target)))) {
                        fv->value = 1;
                        combat_clear_pdd_flags(w, fv->name);
                    }
                }
            }
            combat_clear_pdd_flags(w, npc->id);
            combat_clear_pdd_flags(w, npc->dialogue);
            combat_clear_pdd_flags(w, alias_target);
            resurrected = npc->vis_name[0] ? npc->vis_name : npc->id;
        }
    }
    if (!resurrected) {
        int64_t dx = (int64_t)target_x - w->player_x;
        int64_t dy = (int64_t)target_y - w->player_y;
        if (dx == 0 && dy == 0) {
            int32_t fx = 1, fy = 0;
            if (w->player_dir < 8u)
                player_facing_delta(w->player_dir, &fx, &fy);
            dx = fx * 48;
            dy = fy * 48;
        } else if (!within_radius(dx, dy, 160)) {
            int32_t vx, vy;
            combat_velocity(dx, dy, 160, &vx, &vy);
            if (!within_radius(vx, vy, 160))
                combat_velocity(dx, dy, 159, &vx, &vy);
            dx = vx;
            dy = vy;
        }
        int32_t sx = clamp_i32((int64_t)w->player_x + dx);
        int32_t sy = clamp_i32((int64_t)w->player_y + dy);
        int64_t ticks = 600 + (int64_t)(w->intel > 0 ? w->intel : 0) * 25;
        uint16_t duration = (uint16_t)(ticks > 60000 ? 60000 : ticks);
        if (inq_world_summon_ally(w, hounds ? "PekelnyPes" : "skeleton", sx, sy, duration) < 0)
            return false;
        if (hounds && w->intel >= 16 && inq_world_summon_count(w) < INQ_WORLD_MAX_SUMMONS)
            if (inq_world_summon_ally(w, "PekelnyPes", clamp_i32((int64_t)sx + 28), sy, duration) < 0)
                (void)inq_world_summon_ally(w, "PekelnyPes", sx, sy, duration);
    }

    w->mana -= cost;
    w->party_spell_cd = 30u;
    inq_world_trigger_player_anim(w, INQ_PANIM_SPELL1);
    if (target_x != w->player_x || target_y != w->player_y)
        w->player_dir = combat_chr_dir((int64_t)target_x - w->player_x,
                                       (int64_t)target_y - w->player_y);
    if (resurrected) {
        log_item(w, "Resurrected", resurrected);
    } else {
        const char *name = w->has_spell_names ? w->spell_names.names[spell_id] : NULL;
        if (!name || !name[0])
            name = hounds ? "Infernal Hounds" : "Raise Dead";
        log_item(w, "Cast", inq_world_ui_text(w, hounds ? "SpellName_17" : "SpellName_49", name));
    }
    inq_world_push_audio_cue(w, INQ_SFX_SPELL_CAST, 0u, NULL);
    if (w->stealth_active)
        maybe_break_stealth_after_action(w);
    return true;
}

bool inq_world_cast_spell(struct inq_world *w, uint8_t slot, int32_t target_x, int32_t target_y)
{
    if (!w || slot >= INQ_WORLD_CLASS_SPELLS)
        return false;
    return inq_world_cast_spell_by_id(w, class_spells[class_index(w)][slot].id,
                                     target_x, target_y);
}

static void apply_projectile_damage(struct inq_world *w, size_t npc_index,
                                    int32_t damage, enum inq_damage_type dmg_type)
{
    struct inq_world_npc *npc = &w->npcs[npc_index];
    if (!npc->hostile) {
        uint32_t generation = w->level_gen;
        (void)inq_world_run_npc_dlg_event(w, npc_index, INQ_NPC_EV_FRIENDATTACK);
        if (w->level_gen != generation || npc_index >= w->npc_count || w->npcs[npc_index].dead)
            return;
        npc = &w->npcs[npc_index];
    }
    if (npc->resists[INQ_DMG_MAGIC] > 0) {
        int32_t evade = npc->resists[INQ_DMG_MAGIC] / 2;
        if (evade > 60)
            evade = 60;
        if (next_rng(w) % 100u < (uint64_t)evade) {
            npc->hostile = true;
            inq_world_push_log(w, "Resisted!");
            return;
        }
    }
    if (w->eternal_bonus_power > 0)
        damage = clamp_i32((int64_t)damage + w->eternal_bonus_power);
    (void)apply_npc_damage_from(w, npc_index, damage, dmg_type, false, true, SIZE_MAX, NULL);
}

static void tick_projectile(struct inq_world *w, struct inq_world_projectile *proj)
{
    if (!proj->active)
        return;
    if ((proj->dist_traveled_q16 >> 16) != (uint64_t)proj->dist_traveled)
        proj->dist_traveled_q16 = (uint64_t)proj->dist_traveled << 16;
    if (proj->impacted) {
        ++proj->anim_tick;
        if (proj->impact_ticks > 0u)
            --proj->impact_ticks;
        if (proj->impact_ticks == 0u)
            proj->active = false;
        return;
    }

    uint64_t max_range_q16 = (uint64_t)proj->max_range << 16;
    if (proj->dist_traveled_q16 >= max_range_q16) {
        proj->active = false;
        return;
    }
    uint64_t rem_q16 = max_range_q16 - proj->dist_traveled_q16;
    if (proj->vx_q16 == 0 && proj->vy_q16 == 0 && (proj->vx != 0 || proj->vy != 0)) {
        proj->vx_q16 = (int64_t)proj->vx * 65536;
        proj->vy_q16 = (int64_t)proj->vy * 65536;
    }
    double step_len_q16 = hypot((double)proj->vx_q16, (double)proj->vy_q16);
    if (step_len_q16 <= 0.0) {
        proj->active = false;
        return;
    }
    int64_t step_qx = proj->vx_q16, step_qy = proj->vy_q16;
    if (step_len_q16 > (double)rem_q16) {
        double scale = (double)rem_q16 / step_len_q16;
        step_qx = llround((double)step_qx * scale);
        step_qy = llround((double)step_qy * scale);
    }

    const int64_t min_q16 = (int64_t)INT32_MIN * 65536;
    const int64_t max_q16 = (int64_t)INT32_MAX * 65536;
    int32_t prev_x = proj->x, prev_y = proj->y;
    int64_t prev_qx = proj->x_q16, prev_qy = proj->y_q16;
    if (prev_qx < min_q16 || prev_qx > max_q16 || q16_to_px_combat(prev_qx) != prev_x)
        prev_qx = (int64_t)prev_x * 65536;
    if (prev_qy < min_q16 || prev_qy > max_q16 || q16_to_px_combat(prev_qy) != prev_y)
        prev_qy = (int64_t)prev_y * 65536;
    int64_t raw_qx = add_q16(prev_qx, step_qx);
    int64_t raw_qy = add_q16(prev_qy, step_qy);
    bool hit_bounds = raw_qx < min_q16 || raw_qx > max_q16 ||
                      raw_qy < min_q16 || raw_qy > max_q16;
    int64_t next_qx = raw_qx < min_q16 ? min_q16 : raw_qx > max_q16 ? max_q16 : raw_qx;
    int64_t next_qy = raw_qy < min_q16 ? min_q16 : raw_qy > max_q16 ? max_q16 : raw_qy;
    int64_t dx_step = (int64_t)q16_to_px_combat(next_qx) - prev_x;
    int64_t dy_step = (int64_t)q16_to_px_combat(next_qy) - prev_y;
    double rem_px = (double)rem_q16 / 65536.0;
    bool range_end = step_len_q16 >= (double)rem_q16;
    /* Rounded pixel endpoints must also fit within the available range. */
    while (hypot((double)dx_step, (double)dy_step) > rem_px) {
        if (llabs(dx_step) >= llabs(dy_step)) {
            dx_step += dx_step < 0 ? 1 : -1;
            next_qx = dx_step == 0 ? prev_qx : ((int64_t)prev_x + dx_step) * 65536;
        } else {
            dy_step += dy_step < 0 ? 1 : -1;
            next_qy = dy_step == 0 ? prev_qy : ((int64_t)prev_y + dy_step) * 65536;
        }
        if (dx_step == 0 && dy_step == 0)
            range_end = true;
    }

    int32_t nx = (int32_t)((int64_t)prev_x + dx_step);
    int32_t ny = (int32_t)((int64_t)prev_y + dy_step);
    bool arrived = false;
    if (proj->aoe_radius > 0) {
        double target_dist = hypot((double)proj->target_x - prev_x,
                                   (double)proj->target_y - prev_y);
        int64_t target_qx = (int64_t)proj->target_x * 65536;
        int64_t target_qy = (int64_t)proj->target_y * 65536;
        double tx = (double)(target_qx - prev_qx);
        double ty = (double)(target_qy - prev_qy);
        bool target_in_range = target_dist <= rem_px && hypot(tx, ty) <= (double)rem_q16;
        if (target_dist == 0.0 && target_in_range) {
            next_qx = prev_qx;
            next_qy = prev_qy;
            arrived = true;
        } else {
            double sdx = (double)(next_qx - prev_qx);
            double sdy = (double)(next_qy - prev_qy);
            double seg_len_sq = sdx * sdx + sdy * sdy;
            double dot = tx * sdx + ty * sdy;
            double cross = tx * sdy - ty * sdx;
            if (target_in_range && seg_len_sq > 0.0 && dot >= 0.0 && dot <= seg_len_sq &&
                cross * cross <= seg_len_sq * (65536.0 * 65536.0)) {
                next_qx = target_qx;
                next_qy = target_qy;
                arrived = true;
            }
        }
        if (arrived) {
            nx = proj->target_x;
            ny = proj->target_y;
        }
    }
    bool blocked = (nx != prev_x || ny != prev_y) &&
                   !inq_world_segment_walkable(w, prev_x, prev_y, nx, ny);
    size_t hit = w->npc_count;
    double best_t = 2.0;
    int32_t best_hx = nx, best_hy = ny;
    for (size_t i = 0; i < w->npc_count; ++i) {
        const struct inq_world_npc *npc = &w->npcs[i];
        double t;
        int32_t hx, hy;
        if (!npc->dead && npc->hostile &&
            (int64_t)npc->x >= (int64_t)(prev_x < nx ? prev_x : nx) - 28 &&
            (int64_t)npc->x <= (int64_t)(prev_x > nx ? prev_x : nx) + 28 &&
            (int64_t)npc->y >= (int64_t)(prev_y < ny ? prev_y : ny) - 28 &&
            (int64_t)npc->y <= (int64_t)(prev_y > ny ? prev_y : ny) + 28 &&
            segment_hits_circle(prev_x, prev_y, nx, ny, npc->x, npc->y, 28, &t, &hx, &hy) &&
            t < best_t &&
            inq_world_segment_walkable(w, prev_x, prev_y, hx, hy) &&
            inq_world_segment_walkable(w, hx, hy, npc->x, npc->y)) {
            hit = i;
            best_t = t;
            best_hx = hx;
            best_hy = hy;
        }
    }

    if (hit < w->npc_count) {
        nx = best_hx;
        ny = best_hy;
    } else if (blocked) {
        int32_t wx = prev_x, wy = prev_y;
        int64_t dx = (int64_t)nx - prev_x, dy = (int64_t)ny - prev_y;
        uint64_t adx = (uint64_t)llabs(dx), ady = (uint64_t)llabs(dy);
        uint64_t span = adx > ady ? adx : ady;
        uint64_t lo = 0u, hi = span;
        while (lo + 1u < hi) {
            uint64_t mid = lo + (hi - lo) / 2u;
            double t = (double)mid / (double)span;
            int32_t x = (int32_t)((int64_t)prev_x + llround((double)dx * t));
            int32_t y = (int32_t)((int64_t)prev_y + llround((double)dy * t));
            if (inq_world_segment_walkable(w, prev_x, prev_y, x, y)) {
                lo = mid;
                wx = x;
                wy = y;
            } else {
                hi = mid;
            }
        }
        nx = wx;
        ny = wy;
    }
    if (blocked || hit < w->npc_count) {
        next_qx = nx == prev_x ? prev_qx : (int64_t)nx * 65536;
        next_qy = ny == prev_y ? prev_qy : (int64_t)ny * 65536;
    }

    uint64_t actual_q16 = (uint64_t)llround(hypot((double)(next_qx - prev_qx),
                                                (double)(next_qy - prev_qy)));
    if (actual_q16 > rem_q16 ||
        (range_end && !hit_bounds && !arrived && !blocked && hit == w->npc_count))
        actual_q16 = rem_q16;
    proj->dist_traveled_q16 += actual_q16;
    proj->dist_traveled = (uint32_t)(proj->dist_traveled_q16 >> 16);
    proj->x = nx;
    proj->y = ny;
    proj->x_q16 = next_qx;
    proj->y_q16 = next_qy;
    if (!hit_bounds && !arrived && proj->dist_traveled_q16 < max_range_q16 &&
        !blocked && hit == w->npc_count) {
        if (nx != prev_x || ny != prev_y)
            ++proj->anim_tick;
        return;
    }

    proj->impacted = true;
    proj->impact_ticks = 6u;
    proj->anim_tick = 0u;
    enum inq_damage_type dmg_type = proj->spell_slot < INQ_WORLD_CLASS_SPELLS ?
        class_spells[class_index(w)][proj->spell_slot].dmg_type : INQ_DMG_MAGIC;
    if (proj->aoe_radius <= 0) {
        if (hit < w->npc_count)
            apply_projectile_damage(w, hit, proj->damage, dmg_type);
        return;
    }
    for (size_t i = 0; i < w->npc_count;) {
        const struct inq_world_npc *npc = &w->npcs[i];
        size_t count = w->npc_count;
        if (!npc->dead && npc->hostile &&
            within_radius((int64_t)npc->x - proj->x, (int64_t)npc->y - proj->y,
                          proj->aoe_radius) &&
            inq_world_segment_walkable(w, proj->x, proj->y, npc->x, npc->y))
            apply_projectile_damage(w, i, proj->damage, dmg_type);
        if (w->npc_count == count)
            ++i;
    }
}

static void move_combat_npc(struct inq_world *w, struct inq_world_npc *npc,
                            int64_t dx, int64_t dy, int32_t speed)
{
    if (dx == 0 && dy == 0) {
        npc->moving = false;
        return;
    }
    int32_t vx, vy;
    combat_velocity(dx, dy, speed, &vx, &vy);
    int32_t nx = clamp_i32((int64_t)npc->x + vx);
    int32_t ny = clamp_i32((int64_t)npc->y + vy);
    npc->combat_state = INQ_NPC_CHASE;
    npc->dir = combat_chr_dir(dx, dy);
    if (!inq_world_segment_walkable(w, npc->x, npc->y, nx, ny)) {
        int32_t orig_nx = nx;
        int32_t orig_ny = ny;
        static const int16_t probe_angles[] = { 30, -30, 60, -60, 90, -90 };
        bool moved = false;
        if (w->has_level_mps &&
            !inq_mps_point_walkable(&w->level_mps, orig_nx, orig_ny, NULL)) {
        for (size_t i = 0u; i < sizeof probe_angles / sizeof probe_angles[0]; ++i) {
            int64_t angle = probe_angles[i];
            int64_t pdx = dx, pdy = dy;
            if (angle == 30 || angle == -30) {
                pdx = angle > 0 ? dx * 7 - dy * 4 : dx * 7 + dy * 4;
                pdy = angle > 0 ? dx * 4 + dy * 7 : -dx * 4 + dy * 7;
            } else if (angle == 60 || angle == -60) {
                pdx = angle > 0 ? dx * 1 - dy * 2 : dx * 1 + dy * 2;
                pdy = angle > 0 ? dx * 2 + dy * 1 : -dx * 2 + dy * 1;
            } else {
                pdx = angle > 0 ? -dy : dy;
                pdy = angle > 0 ? dx : -dx;
            }
            combat_velocity(pdx, pdy, speed, &vx, &vy);
            nx = clamp_i32((int64_t)npc->x + vx);
            ny = clamp_i32((int64_t)npc->y + vy);
            if (inq_world_segment_walkable(w, npc->x, npc->y, nx, ny)) {
                moved = true;
                break;
            }
        }
        }
        if (!moved && orig_nx != npc->x &&
            inq_world_segment_walkable(w, npc->x, npc->y, orig_nx, npc->y)) {
            nx = orig_nx;
            ny = npc->y;
            moved = true;
        }
        if (!moved && orig_ny != npc->y &&
            inq_world_segment_walkable(w, npc->x, npc->y, npc->x, orig_ny)) {
            nx = npc->x;
            ny = orig_ny;
            moved = true;
        }
        if (!moved) {
            npc->moving = false;
            return;
        }
    }
    npc->moving = true;
    npc->x = nx;
    npc->y = ny;
    npc->x_q16 = (int64_t)npc->x * 65536;
    npc->y_q16 = (int64_t)npc->y * 65536;
    ++npc->anim_tick;
}

static int64_t distance_sq_in_radius(int64_t dx, int64_t dy, int32_t radius)
{
    return within_radius(dx, dy, radius) ? dx * dx + dy * dy : INT64_MAX;
}

static size_t party_member_target(struct inq_world *w, const struct inq_world_npc *npc)
{
    if (w->party_stance == INQ_PARTY_STANCE_HOLD_WEAPONS)
        return w->npc_count;
    if (w->party_stance == INQ_PARTY_STANCE_ATTACK_TARGET) {
        size_t target = (size_t)w->party_target_npc;
        if (w->has_party_target && target < w->npc_count && !w->npcs[target].dead &&
            !inq_world_is_party_member(w, target))
            return target;
        w->has_party_target = false;
        w->party_target_npc = -1;
    }

    int32_t x = npc->x, y = npc->y, radius = 360;
    if (w->party_stance == INQ_PARTY_STANCE_STAY_HERE) {
        x = npc->stay_x;
        y = npc->stay_y;
        radius = 96;
    } else if (w->party_stance == INQ_PARTY_STANCE_HELP_ME) {
        x = w->player_x;
        y = w->player_y;
    }
    size_t target = w->npc_count;
    int64_t best = INT64_MAX;
    for (size_t i = 0u; i < w->npc_count; ++i) {
        const struct inq_world_npc *other = &w->npcs[i];
        if (other->dead || !other->hostile || inq_world_is_party_member(w, i))
            continue;
        int64_t dist = distance_sq_in_radius((int64_t)other->x - x, (int64_t)other->y - y,
                                             radius);
        if (w->party_stance == INQ_PARTY_STANCE_CHARGE) {
            int64_t player_dist = distance_sq_in_radius((int64_t)other->x - w->player_x,
                                                        (int64_t)other->y - w->player_y, radius);
            if (player_dist < dist)
                dist = player_dist;
        }
        if (dist < best) {
            best = dist;
            target = i;
        }
    }
    return target;
}

/* NPC spells hit the player directly via npc_cast_spell; no NPC-to-player projectiles exist. */
static int32_t apply_eternal_spell_resist(const struct inq_world *w, int32_t raw_dmg,
                                          unsigned school)
{
    if (school >= (sizeof(w->eternal_bonus_resists) / sizeof(w->eternal_bonus_resists[0])) || w->eternal_bonus_resists[school] == 0)
        return raw_dmg;
    int32_t res = w->eternal_bonus_resists[school];
    if (res < -100) res = -100;
    if (res > 85) res = 85;
    int32_t dmg = clamp_i32((int64_t)raw_dmg * (100 - res) / 100);
    return dmg < 1 ? 1 : dmg;
}

static bool npc_cast_spell(struct inq_world *w, size_t caster_idx, uint32_t spell_id,
                           bool target_is_player, size_t target_npc_idx)
{
    const struct inq_spell_info *info = inq_world_spell_catalog_info(spell_id);
    enum inq_ai_spell_role role = inq_ai_classify_spell(spell_id);
    if (caster_idx >= w->npc_count || !info || role == INQ_AI_SPELL_NONE)
        return false;

    struct inq_world_npc *caster = &w->npcs[caster_idx];
    bool is_companion = inq_world_is_party_member(w, caster_idx);
    if (role == INQ_AI_SPELL_SUMMON) {
        const char *id = spell_id == 17u ? "PekelnyPes" : "skeleton";
        int32_t summoned = is_companion ?
            inq_world_summon_ally(w, id, caster->x, caster->y, 600u) :
            inq_world_spawn_hostile_summon(w, id, caster->x, caster->y);
        if (summoned < 0)
            return false;
        caster = &w->npcs[caster_idx];
    }

    caster->spell_cd = (uint16_t)(75u + (uint16_t)info->tier * 25u);
    caster->combat_state = INQ_NPC_ATTACK;
    caster->state_ticks = 10u;
    caster->moving = false;
    const char *sp_name = inq_world_spell_catalog_name(w, spell_id);
    log_item(w, "Cast", sp_name ? sp_name : info->name);
    inq_world_push_audio_cue(w, INQ_SFX_SPELL_CAST, 0u, info->audio_wav);

    int32_t level = caster->level > 0 ? caster->level : 1;
    int32_t intel = caster->npc_intel > 0 ? caster->npc_intel : 0;
    if (role == INQ_AI_SPELL_HEAL) {
        int32_t heal = clamp_i32(30 + (int64_t)level * 2 + intel);
        if (is_companion && w->hp > 0 && w->max_hp > 0 &&
            (int64_t)w->hp * 100 <= (int64_t)w->max_hp * 60) {
            restore_vital(&w->hp, w->max_hp, heal);
            if (spell_id == 31u || spell_id == 32u)
                w->debuff_disease_ticks = 0u;
            if (spell_id == 32u)
                w->debuff_poison_ticks = w->debuff_curse_ticks = w->debuff_slow_ticks = 0u;
        } else {
            restore_vital(&caster->hp, caster->max_hp, heal);
        }
    } else if (role == INQ_AI_SPELL_SELF_BUFF) {
        if (spell_id == 14u || spell_id == 45u || spell_id == 67u)
            caster->buff_reflect_ticks = 240u;
        else
            caster->buff_armor_ticks = 240u;
    } else if (role == INQ_AI_SPELL_OFFENSIVE) {
        int32_t dmg = clamp_i32((int64_t)info->base_power / 2 + level + intel / 4);
        if (dmg < 6)
            dmg = 6;
        if (target_is_player && w->hp > 0) {
            if (inq_world_player_resist(w, info->dmg_type) >= 100)
                return true;
            dmg = apply_eternal_spell_resist(w, dmg, info->school);
            int32_t diff_pct = (w->difficulty >= 2u) ? 130 :
                ((w->difficulty == 0u && w->level_name[0] != '\0') ? 75 : 100);
            dmg = dmg * diff_pct / 100;
            if (dmg < 1)
                dmg = 1;
            int32_t dealt = inq_world_combat_damage_player(w, dmg, info->dmg_type, false,
                                                         caster->map_index);
            if (dealt > 0 && w->hp > 0) {
                switch (spell_id) {
                case 2u: case 4u: case 7u: case 10u: case 12u: case 63u:
                    if (w->debuff_poison_ticks < 90u)
                        w->debuff_poison_ticks = 90u;
                    break;
                case 6u:
                    if (w->debuff_disease_ticks < 90u)
                        w->debuff_disease_ticks = 90u;
                    if (w->debuff_curse_ticks < 90u)
                        w->debuff_curse_ticks = 90u;
                    break;
                case 22u:
                    if (w->debuff_curse_ticks < 120u)
                        w->debuff_curse_ticks = 120u;
                    break;
                case 15u:
                    if (w->debuff_slow_ticks < 90u)
                        w->debuff_slow_ticks = 90u;
                    break;
                default:
                    break;
                }
                if (w->buff_reflect_ticks > 0u && !caster->dead)
                    (void)apply_npc_damage_typed(w, caster_idx, dealt / 3 > 0 ? dealt / 3 : 1,
                                                INQ_DMG_MAGIC, false);
            }
        } else if (!target_is_player && target_npc_idx < w->npc_count &&
                   !w->npcs[target_npc_idx].dead) {
            if (inq_world_is_party_member(w, target_npc_idx))
                (void)apply_party_member_damage(w, target_npc_idx, dmg);
            else
                (void)apply_npc_damage_typed(w, target_npc_idx, dmg, info->dmg_type, false);
        }
    }
    return true;
}

static bool tick_party_member(struct inq_world *w, size_t member_idx)
{
    struct inq_world_npc *npc = &w->npcs[member_idx];
    if (npc->dead) {
        npc->moving = false;
        return false;
    }
    if (npc->is_summon && (npc->summon_ticks == 0u || --npc->summon_ticks == 0u)) {
        char line[INQ_WORLD_LOG_LINE_MAX];
        format_combat_s1(line, sizeof line, "%s vanished.",
                         npc->vis_name[0] ? npc->vis_name : npc->id);
        inq_world_push_log(w, line);
        inq_world_remove_npc_at(w, member_idx);
        return true;
    }
    if (npc->state_ticks > 0u && --npc->state_ticks == 0u &&
        (npc->combat_state == INQ_NPC_HIT || npc->combat_state == INQ_NPC_ATTACK))
        npc->combat_state = INQ_NPC_IDLE;
    if (npc->attack_cd > 0u)
        --npc->attack_cd;
    if (npc->potion_cd > 0u)
        --npc->potion_cd;
    if (npc->spell_cd > 0u)
        --npc->spell_cd;
    if (npc->buff_armor_ticks > 0u)
        --npc->buff_armor_ticks;
    if (npc->buff_reflect_ticks > 0u)
        --npc->buff_reflect_ticks;
    (void)party_try_drink_heal_potion(w, npc);
    if ((npc->combat_state == INQ_NPC_HIT || npc->combat_state == INQ_NPC_ATTACK) &&
        npc->state_ticks > 0u) {
        npc->moving = false;
        return false;
    }

    bool stay = w->party_stance == INQ_PARTY_STANCE_STAY_HERE;
    if (stay && !npc->has_stay_anchor) {
        npc->stay_x = npc->x;
        npc->stay_y = npc->y;
        npc->has_stay_anchor = true;
    }
    size_t target = party_member_target(w, npc);
    struct inq_ai_npc_view view = {
        .hp = npc->hp,
        .max_hp = npc->max_hp,
        .level = npc->level,
        .vis_range = 360,
        .ai_flags = npc->ai_flags,
        .spell_flags_lo = npc->spell_flags_lo,
        .spell_flags_hi = npc->spell_flags_hi,
        .vis_speed_pct = npc->vis_speed_pct,
        .spell_cd = npc->spell_cd,
        .potion_cd = npc->potion_cd,
        .arch_type = npc->arch_type,
        .cowardice = npc->cowardice,
        .slowed = npc->debuff_slow_ticks > 0u,
        .has_buff_active = npc->buff_armor_ticks > 0u || npc->buff_reflect_ticks > 0u,
        .is_companion = true,
        .ally_needs_heal =
            (w->hp > 0 && w->max_hp > 0 && (int64_t)w->hp * 100 <= (int64_t)w->max_hp * 60) ||
            (npc->max_hp > 0 && (int64_t)npc->hp * 100 <= (int64_t)npc->max_hp * 60),
        .has_target = target < w->npc_count,
        .target_dist_sq = INT64_MAX
    };
    if (view.has_target) {
        const struct inq_world_npc *other = &w->npcs[target];
        view.target_los = inq_world_segment_walkable(w, npc->x, npc->y, other->x, other->y);
        view.target_dist_sq = distance_sq_in_radius((int64_t)other->x - npc->x,
                                                    (int64_t)other->y - npc->y, 360);
    }
    struct inq_ai_decision dec = inq_ai_decide(&view);
    if ((dec.action == INQ_AI_ACT_CAST_SELF || dec.action == INQ_AI_ACT_CAST_OFFENSIVE) &&
        npc_cast_spell(w, member_idx, (uint32_t)dec.spell_id, false, target))
        return false;

    if (view.has_target) {
        const struct inq_world_npc *other = &w->npcs[target];
        int64_t dx = (int64_t)other->x - npc->x;
        int64_t dy = (int64_t)other->y - npc->y;
        if (within_radius(dx, dy, 60) && view.target_los) {
            npc->moving = false;
            npc->dir = combat_chr_dir(dx, dy);
            if (npc->attack_cd == 0u) {
                npc->attack_cd = 24u;
                npc->state_ticks = 8u;
                npc->combat_state = INQ_NPC_ATTACK;
                bool attacker_removed = false;
                (void)apply_npc_damage_from(w, target,
                                            roll_range(w, npc->attack_min, npc->attack_max),
                                            INQ_DMG_PHYSICAL, true, false, member_idx,
                                            &attacker_removed);
                if (attacker_removed)
                    return true;
            }
        } else {
            move_combat_npc(w, npc, dx, dy, dec.move_speed);
        }
        return false;
    }

    int64_t dx = (int64_t)(stay ? npc->stay_x : w->player_x) - npc->x;
    int64_t dy = (int64_t)(stay ? npc->stay_y : w->player_y) - npc->y;
    int32_t radius = stay ? 16 : w->party_stance == INQ_PARTY_STANCE_HELP_ME ? 40 :
                     w->party_stance == INQ_PARTY_STANCE_HOLD_WEAPONS ? 52 : 64;
    if (!within_radius(dx, dy, radius)) {
        move_combat_npc(w, npc, dx, dy, dec.move_speed);
    } else {
        npc->combat_state = INQ_NPC_IDLE;
        npc->moving = false;
    }
    return false;
}

int32_t inq_world_combat_damage_player(struct inq_world *w, int32_t raw_dmg,
                                       enum inq_damage_type dmg_type, bool wear_armor,
                                       size_t wear_seed)
{
    if (!w || raw_dmg <= 0)
        return 0;
    if ((unsigned)dmg_type >= INQ_DMG_TYPE_COUNT)
        dmg_type = INQ_DMG_PHYSICAL;

    int64_t dmg = raw_dmg;
    if (dmg_type == INQ_DMG_PHYSICAL && w->eternal_bonus_armor > 0) {
        dmg = dmg * 100 / (100 + (int64_t)w->eternal_bonus_armor);
        if (dmg < 1)
            dmg = 1;
    }
    if (dmg_type == INQ_DMG_PHYSICAL) {
        dmg -= inq_world_player_armor(w) / 4;
        if (dmg < 1)
            dmg = 1;
    }
    int32_t res = inq_world_player_resist(w, dmg_type);
    dmg = dmg * (100 - res) / 100;
    if (dmg < 1)
        dmg = 1;
    int32_t flag = inq_world_flagellant_skill(w);
    dmg = dmg * (100 - (flag > 25 ? 25 : flag)) / 100;
    if (dmg < 1)
        dmg = 1;
    if (w->defense_skill_ticks > 0u) {
        dmg = dmg * 70 / 100;
        if (dmg < 1)
            dmg = 1;
    }
    if (w->debuff_curse_ticks > 0u)
        dmg = clamp_i32(dmg * INT64_C(115) / 100);
    int32_t prev_hp = w->hp;
    int64_t hp = (int64_t)prev_hp - dmg;
    w->hp = hp > 0 ? (int32_t)hp : 0;
    if (w->buff_salvation_ticks > 0u && prev_hp > 0 && hp <= 0) {
        int64_t need = (1 - hp) * 2;
        if (w->mana >= need && w->mana > 0) {
            w->mana -= (int32_t)need;
            hp = 1;
            w->hp = 1;
        } else {
            w->mana = 0;
            w->buff_salvation_ticks = 0u;
        }
    }
    if (w->defense_skill_ticks > 0u && prev_hp > 0 && hp <= 0 && w->stamina > 0) {
        w->hp = 1;
        w->stamina = w->stamina > 8 ? w->stamina - 8 : 0;
        if (w->stamina == 0) {
            w->exhausted = true;
            w->run_mode = false;
        }
        inq_world_push_log(w, "Deflected fatal blow!");
    }
    if (prev_hp > 0) {
        w->in_combat_ticks = 180u;
        inq_world_push_float_text(w, w->player_x, w->player_y, INQ_FTXT_PLAYER_HIT, clamp_i32(dmg), NULL);
        if (w->combat_feedback_enabled) {
            w->player_hit_flash_s = 0.16f; w->cam_shake_s = 0.12f;
            w->cam_shake_mag = 2.5f; ++w->cam_shake_seq;
        }
    }
    w->hit_ticks = 6;
    inq_world_trigger_player_anim(w, w->hp <= 0 ? INQ_PANIM_DEATH : INQ_PANIM_HIT);
    if (prev_hp > 0) {
        if (w->stealth_active)
            inq_world_break_stealth(w, true);
        if (wear_armor && dmg_type == INQ_DMG_PHYSICAL) {
            static const enum inq_equip_slot armor_slots[] = {
                INQ_EQUIP_ARMOR, INQ_EQUIP_SHIELD, INQ_EQUIP_HELM,
                INQ_EQUIP_BOOTS, INQ_EQUIP_GLOVES
            };
            enum inq_equip_slot intact[sizeof armor_slots / sizeof armor_slots[0]];
            size_t intact_count = 0u;
            for (size_t i = 0; i < sizeof armor_slots / sizeof armor_slots[0]; ++i) {
                enum inq_equip_slot slot = armor_slots[i];
                if (!w->equip[slot][0])
                    continue;
                int32_t dur = 0, max_dur = 0;
                (void)inq_world_get_equip_durability(w, slot, &dur, &max_dur);
                if (max_dur > 0 && dur > 0)
                    intact[intact_count++] = slot;
            }
            if (intact_count > 0u) {
                enum inq_equip_slot picked = intact[(w->tick + wear_seed) % intact_count];
                (void)inq_world_wear_equip_slot(w, picked, 1);
            }
        }
        inq_world_push_audio_cue(w, w->hp == 0 ? INQ_SFX_PLAYER_DEATH :
                                 INQ_SFX_PLAYER_HURT, 0u, NULL);
    }
    return clamp_i32(dmg);
}

static void tick_npc_combat(struct inq_world *w, size_t *io_npc_idx,
                            const size_t *party_idxs, size_t party_n,
                            const uint8_t *is_party, size_t hostile_summons)
{
    if (is_party[*io_npc_idx])
        return;
    struct inq_world_npc *npc = &w->npcs[*io_npc_idx];
    if (npc->dead)
        return;
    if (npc->debuff_blind_ticks > 0u)
        --npc->debuff_blind_ticks;
    if (npc->debuff_curse_ticks > 0u)
        --npc->debuff_curse_ticks;
    if (npc->debuff_slow_ticks > 0u)
        --npc->debuff_slow_ticks;
    if (npc->debuff_fear_ticks > 0u)
        --npc->debuff_fear_ticks;
    if (npc->debuff_frenzy_ticks > 0u)
        --npc->debuff_frenzy_ticks;
    if (npc->dot_ticks > 0u) {
        --npc->dot_ticks;
        if (npc->dot_ticks % 30u == 0u && npc->dot_dmg > 0) {
            enum inq_damage_type type = (unsigned)npc->dot_type < INQ_DMG_TYPE_COUNT ?
                (enum inq_damage_type)npc->dot_type : INQ_DMG_MAGIC;
            (void)apply_npc_damage_typed(w, *io_npc_idx, npc->dot_dmg, type, false);
            if (npc->dead)
                return;
        }
    }
    if (npc->state_ticks > 0u && --npc->state_ticks == 0u &&
        (npc->combat_state == INQ_NPC_HIT || npc->combat_state == INQ_NPC_ATTACK))
        npc->combat_state = npc->hostile ? INQ_NPC_CHASE : INQ_NPC_IDLE;
    if (npc->attack_cd > 0u)
        --npc->attack_cd;
    if (npc->spell_cd > 0u)
        --npc->spell_cd;
    if (npc->buff_armor_ticks > 0u)
        --npc->buff_armor_ticks;
    if (npc->buff_reflect_ticks > 0u)
        --npc->buff_reflect_ticks;
    if (npc->potion_cd > 0u)
        --npc->potion_cd;
    if (!npc->hostile)
        return;
    if ((npc->combat_state == INQ_NPC_HIT || npc->combat_state == INQ_NPC_ATTACK) &&
        npc->state_ticks > 0u) {
        npc->moving = false;
        return;
    }

    const bool has_party = party_n > 0u;
    bool player_target = w->hp > 0;
    if (w->buff_spiritual_shield_ticks > 0u && inq_world_magic_is_undead_or_demon(npc->id)) {
        if (!has_party) {
            npc->moving = false;
            return;
        }
        player_target = false;
    }
    const int32_t status_move_speed = npc->debuff_slow_ticks > 0u ? 1 : 3;
    const uint32_t attack_cooldown = npc->debuff_slow_ticks > 0u ? 42u : 28u;
    int64_t dx = (int64_t)w->player_x - npc->x;
    int64_t dy = (int64_t)w->player_y - npc->y;
    if (npc->debuff_fear_ticks > 0u && w->hp > 0) {
        move_combat_npc(w, npc, dx || dy ? -dx : 1, -dy, status_move_speed);
        return;
    }
    int32_t vis_range = npc->vis_range > 0 ? npc->vis_range : 320;
    if (npc->debuff_frenzy_ticks > 0u) {
        int64_t best = INT64_MAX;
        size_t target = w->npc_count;
        for (size_t j = 0u; j < w->npc_count; ++j) {
            const struct inq_world_npc *other = &w->npcs[j];
            if (j == *io_npc_idx || other->dead || (has_party && is_party[j]))
                continue;
            int64_t dist = distance_sq_in_radius((int64_t)other->x - npc->x,
                                                 (int64_t)other->y - npc->y, vis_range);
            if (dist < best) {
                best = dist;
                target = j;
            }
        }
        if (target < w->npc_count) {
            const struct inq_world_npc *other = &w->npcs[target];
            int64_t tx = (int64_t)other->x - npc->x;
            int64_t ty = (int64_t)other->y - npc->y;
            if (within_radius(tx, ty, 56) &&
                inq_world_segment_walkable(w, npc->x, npc->y, other->x, other->y)) {
                npc->moving = false;
                npc->dir = combat_chr_dir(tx, ty);
                if (npc->attack_cd == 0u) {
                    enum inq_damage_type type = npc->attack_dmg_type;
                    if ((unsigned)type >= INQ_DMG_TYPE_COUNT)
                        type = INQ_DMG_PHYSICAL;
                    npc->combat_state = INQ_NPC_ATTACK;
                    npc->state_ticks = 8u;
                    npc->attack_cd = attack_cooldown;
                    (void)apply_npc_damage_typed(w, target,
                        roll_range(w, npc->attack_min, npc->attack_max), type, false);
                }
            } else {
                move_combat_npc(w, npc, tx, ty, status_move_speed);
            }
            return;
        }
    }
    if (!player_target && !has_party) {
        if (npc->combat_state == INQ_NPC_CHASE) {
            npc->combat_state = INQ_NPC_IDLE;
            npc->moving = false;
        }
        return;
    }
    if (player_target && w->stealth_active) {
        bool detected = false;
        if (inq_world_npc_can_detect_player(w, npc) &&
            (within_radius(dx, dy, 56) || w->tick % 10u == 0u)) {
            const int32_t st_skill = inq_world_stealth_skill(w);
            const bool behind = inq_world_is_behind_npc(w, npc);
            int64_t det_pct = 25 + (int32_t)npc->skill_perception * 3 +
                              (int64_t)npc->level * 2 - (int64_t)st_skill * 4 -
                              (behind ? 25 : 0) + (within_radius(dx, dy, 72) ? 25 : 0);
            if (det_pct < 5)
                det_pct = 5;
            if (det_pct > 95)
                det_pct = 95;
            detected = next_rng(w) % 100u < (uint64_t)det_pct;
        }
        player_target = detected;
        if (detected)
            inq_world_break_stealth(w, true);
    }
    if (!player_target && !has_party) {
        if (npc->combat_state == INQ_NPC_CHASE)
            npc->combat_state = INQ_NPC_IDLE;
        npc->moving = false;
        return;
    }

    size_t tgt_npc_idx = w->npc_count;
    int32_t tx_pos = w->player_x;
    int32_t ty_pos = w->player_y;
    if (has_party) {
        int32_t player_range = vis_range > 56 ? vis_range : 56;
        int64_t best = player_target ? distance_sq_in_radius(dx, dy, player_range) : INT64_MAX;
        for (size_t p = 0u; p < party_n; ++p) {
            const size_t i = party_idxs[p];
            const struct inq_world_npc *other = &w->npcs[i];
            if (other->dead || !is_party[i])
                continue;
            int64_t dist = distance_sq_in_radius((int64_t)other->x - npc->x,
                                                 (int64_t)other->y - npc->y, vis_range);
            if (dist < best) {
                best = dist;
                tgt_npc_idx = i;
            }
        }
        if (tgt_npc_idx < w->npc_count) {
            tx_pos = w->npcs[tgt_npc_idx].x;
            ty_pos = w->npcs[tgt_npc_idx].y;
        }
    }

    bool target_is_player = player_target && tgt_npc_idx == w->npc_count;
    bool has_target = target_is_player || tgt_npc_idx < w->npc_count;
    int64_t tx = (int64_t)tx_pos - npc->x;
    int64_t ty = (int64_t)ty_pos - npc->y;
    int64_t target_dist_sq = has_target ? distance_sq_in_radius(tx, ty, vis_range) : INT64_MAX;
    bool target_in_range = has_target && target_dist_sq != INT64_MAX;
    bool target_los = (target_in_range || (has_target && within_radius(tx, ty, 56))) &&
                      inq_world_segment_walkable(w, npc->x, npc->y, tx_pos, ty_pos);
    if (target_in_range && !npc->alerted && target_los)
        npc_alert_allies(w, *io_npc_idx, false);

    bool need_heal_potion = npc->potion_cd == 0u && npc->max_hp > 0 && npc->hp > 0 &&
                            (int64_t)npc->hp * 100 <= (int64_t)npc->max_hp * 35;
    bool need_summon_room = target_in_range && target_los && npc->spell_cd == 0u &&
                            (npc->spell_flags_lo != 0u || npc->spell_flags_hi != 0u) &&
                            target_dist_sq >= 0 && target_dist_sq <= INT64_C(280) * 280;
    struct inq_ai_npc_view view = {
        .hp = npc->hp,
        .max_hp = npc->max_hp,
        .level = npc->level,
        .vis_range = vis_range,
        .ai_flags = npc->ai_flags,
        .spell_flags_lo = npc->spell_flags_lo,
        .spell_flags_hi = npc->spell_flags_hi,
        .vis_speed_pct = npc->vis_speed_pct,
        .spell_cd = npc->spell_cd,
        .potion_cd = npc->potion_cd,
        .arch_type = npc->arch_type,
        .cowardice = npc->cowardice,
        .slowed = npc->debuff_slow_ticks > 0u,
        .has_heal_potion = need_heal_potion && npc_find_heal_potion_idx(w, npc) < npc->shop_item_count,
        .has_buff_active = npc->buff_armor_ticks > 0u || npc->buff_reflect_ticks > 0u,
        .has_target = target_in_range,
        .target_los = target_los,
        .is_companion = false,
        .summon_room = need_summon_room && hostile_summons < 4u,
        .target_dist_sq = target_dist_sq
    };
    struct inq_ai_decision dec = inq_ai_decide(&view);
    if (dec.action == INQ_AI_ACT_DRINK_POTION) {
        if (npc_drink_carried_potion(w, npc))
            return;
    } else if (dec.action == INQ_AI_ACT_FLEE) {
        if (target_in_range) {
            move_combat_npc(w, npc, tx || ty ? -tx : 1, -ty, dec.move_speed);
            return;
        }
    } else if (dec.action == INQ_AI_ACT_CAST_SELF) {
        if (npc_cast_spell(w, *io_npc_idx, (uint32_t)dec.spell_id, false, *io_npc_idx))
            return;
    } else if (dec.action == INQ_AI_ACT_CAST_OFFENSIVE) {
        size_t count = w->npc_count;
        if (npc_cast_spell(w, *io_npc_idx, (uint32_t)dec.spell_id, target_is_player,
                           tgt_npc_idx)) {
            if (w->npc_count < count && tgt_npc_idx < *io_npc_idx)
                --(*io_npc_idx);
            return;
        }
    }

    const int32_t chase_speed = dec.move_speed;
    if (!is_party[*io_npc_idx] && npc->combat_state == INQ_NPC_CHASE &&
        (npc->home_x != 0 || npc->home_y != 0) &&
        !within_radius((int64_t)npc->x - npc->home_x, (int64_t)npc->y - npc->home_y, 950) &&
        !within_radius(dx, dy, 550)) {
        npc->combat_state = INQ_NPC_IDLE;
        move_combat_npc(w, npc, (int64_t)npc->home_x - npc->x,
                        (int64_t)npc->home_y - npc->y, chase_speed);
        return;
    }
    if (!has_target) {
        if (npc->combat_state == INQ_NPC_CHASE)
            npc->combat_state = INQ_NPC_IDLE;
        npc->moving = false;
        return;
    }
    if (!target_is_player) {
        if (within_radius(tx, ty, 56) && view.target_los) {
            npc->moving = false;
            npc->dir = combat_chr_dir(tx, ty);
            if (npc->attack_cd == 0u) {
                npc->combat_state = INQ_NPC_ATTACK;
                npc->state_ticks = 8u;
                npc->attack_cd = attack_cooldown;
                int32_t dmg = roll_range(w, npc->attack_min, npc->attack_max);
                if (apply_party_member_damage(w, tgt_npc_idx, dmg) && tgt_npc_idx < *io_npc_idx)
                    --(*io_npc_idx);
            }
        } else {
            move_combat_npc(w, npc, tx, ty, chase_speed);
        }
        return;
    }
    if (within_radius(dx, dy, 56) && view.target_los) {
        npc->moving = false;
        npc->dir = combat_chr_dir(dx, dy);
        if (npc->attack_cd == 0u) {
            npc->combat_state = INQ_NPC_ATTACK;
            npc->state_ticks = 8u;
            npc->attack_cd = attack_cooldown;
            const int32_t holy_aura = inq_world_holy_aura_skill(w);
            const int32_t agility = inq_world_agility_skill(w);
            int32_t shield_dur = 0, shield_max = 0;
            (void)inq_world_get_equip_durability(w, INQ_EQUIP_SHIELD, &shield_dur, &shield_max);
            const int32_t shield_sk = w->equip[INQ_EQUIP_SHIELD][0] &&
                (shield_max <= 0 || shield_dur > 0) ? inq_world_shield_skill(w) : 0;
            if (w->combat_stance == INQ_COMBAT_STANCE_DEFENSIVE ||
                w->defense_skill_ticks > 0u || agility > 0 || shield_sk > 0 || holy_aura > 0 ||
                npc->debuff_blind_ticks > 0u || npc->debuff_curse_ticks > 0u) {
                int64_t base_eatk = (int64_t)npc->npc_dex + npc->weapon_accuracy +
                                    (int64_t)npc->skill_melee * 3;
                int64_t enemy_atk = (base_eatk > 0 ? base_eatk : 10 + (int64_t)npc->level * 2) -
                                    (int64_t)holy_aura * 2 -
                                    ((npc->debuff_blind_ticks > 0u ? 30 : 0) +
                                     (npc->debuff_curse_ticks > 0u ? 15 : 0));
                int64_t player_def = inq_world_player_defense_rating(w);
                int64_t avoid_pct = 10 + (player_def - enemy_atk) +
                                    (w->combat_stance == INQ_COMBAT_STANCE_DEFENSIVE ? 15 : 0) +
                                    (w->defense_skill_ticks > 0u ? 20 : 0) +
                                    (int64_t)agility * 2 + shield_sk;
                if (avoid_pct < 5)
                    avoid_pct = 5;
                if (avoid_pct > 75)
                    avoid_pct = 75;
                if (next_rng(w) % 100u < (uint64_t)avoid_pct) {
                    inq_world_push_log(w, agility > 0 && shield_sk == 0 &&
                                      w->defense_skill_ticks == 0u ? "Dodged!" : "Parried!");
                    if (w->defense_skill_ticks > 0u && w->max_stamina > 0) {
                        w->stamina = w->stamina > 0 ? w->stamina - 1 : 0;
                        if (w->stamina == 0) {
                            w->exhausted = true;
                            w->run_mode = false;
                        }
                    }
                    if (agility > 0) {
                        int32_t ret = roll_range(w, npc->attack_min, npc->attack_max) / 4;
                        (void)apply_npc_damage_from(w, *io_npc_idx, ret < 1 ? 1 : ret,
                                                    INQ_DMG_PHYSICAL, true, true, SIZE_MAX, NULL);
                    }
                    return;
                }
            }
            enum inq_damage_type dt = npc->attack_dmg_type;
            if ((unsigned)dt >= INQ_DMG_TYPE_COUNT)
                dt = INQ_DMG_PHYSICAL;
            int32_t raw_dmg = roll_range(w, npc->attack_min, npc->attack_max);
            int32_t diff_pct = (w->difficulty >= 2u) ? 130 :
                ((w->difficulty == 0u && w->level_name[0] != '\0') ? 75 : 100);
            raw_dmg = clamp_i32((int64_t)raw_dmg * diff_pct / 100);
            if (raw_dmg < 1)
                raw_dmg = 1;
            int32_t dealt = inq_world_combat_damage_player(w,
                raw_dmg, dt, true, npc->map_index);
            if (dealt > 0 && dt == INQ_DMG_POISON && inq_world_player_resist(w, INQ_DMG_POISON) < 100)
                w->debuff_poison_ticks = 150u;
            if (dealt > 0 && w->hp > 0) {
                if (w->buff_reflect_ticks > 0u && !npc->dead)
                    (void)apply_npc_damage_typed(w, *io_npc_idx,
                        dealt / 3 > 0 ? dealt / 3 : 1, INQ_DMG_MAGIC, false);
                if (w->buff_halo_ticks > 0u && !npc->dead)
                    (void)apply_npc_damage_typed(w, *io_npc_idx,
                        10 + (w->intel > 0 ? w->intel / 4 : 0), INQ_DMG_PHYSICAL, false);
            }
        }
        return;
    }

    if (!within_radius(dx, dy, vis_range)) {
        if (npc->combat_state == INQ_NPC_CHASE || has_party) {
            if (npc->combat_state == INQ_NPC_CHASE)
                npc->combat_state = INQ_NPC_IDLE;
            npc->moving = false;
        }
        return;
    }
    move_combat_npc(w, npc, dx, dy, chase_speed);
}

void inq_world_combat_tick(struct inq_world *w)
{
    if (!w || w->dlg.active)
        return;
    if (w->attack_cd > 0)
        --w->attack_cd;
    if (w->debuff_bleed_ticks > 0u) --w->debuff_bleed_ticks;
    if (w->debuff_blind_ticks > 0u) --w->debuff_blind_ticks;
    if (w->debuff_stun_ticks > 0u) --w->debuff_stun_ticks;
    if (w->buff_invis_ticks > 0u) --w->buff_invis_ticks;
    if (w->spell_cd > 0u) --w->spell_cd;
    if (w->player_potion_cd > 0u) --w->player_potion_cd;
    if (w->in_combat_ticks > 0u) --w->in_combat_ticks;
    if (w->party_spell_cd > 0u) --w->party_spell_cd;
    if (w->hit_ticks > 0)
        --w->hit_ticks;
    if (w->buff_bless_ticks > 0u)
        --w->buff_bless_ticks;
    if (w->buff_shield_ticks > 0u)
        --w->buff_shield_ticks;
    if (w->buff_fire_ticks > 0u)
        --w->buff_fire_ticks;
    if (w->defense_skill_ticks > 0u)
        --w->defense_skill_ticks;
    if (w->divine_strike_ticks > 0u)
        --w->divine_strike_ticks;
    inq_world_tick_potion_buffs(w);
    inq_world_magic_tick(w);
    if (w->stealth_active) {
        if (w->hp <= 0 || w->stealth_ticks == 0u) {
            inq_world_break_stealth(w, false);
        } else {
            --w->stealth_ticks;
            const uint8_t m = inq_world_skill_mastery(inq_world_stealth_skill(w));
            const uint64_t drain_period = (uint64_t)(12u + 6u * (m > 0u ? m : 1u));
            if (w->tick > 0u && w->tick % drain_period == 0u) {
                const int32_t drain = (w->player_moving && m <= 1u) ? 2 : 1;
                w->stamina = w->stamina > drain ? w->stamina - drain : 0;
                if (w->stamina <= 0) {
                    inq_world_break_stealth(w, false);
                    inq_world_push_log(w, inq_world_ui_text(w, "InsuffStamina", "Not enough Stamina"));
                }
            }
            if (w->stealth_active && w->stealth_ticks == 0u)
                inq_world_break_stealth(w, false);
        }
    }
    if (w->hp > 0 && w->tick > 0u && w->tick % 30u == 0u) {
        restore_vital(&w->hp, w->max_hp, 1);
        if (!w->stealth_active && !(w->run_mode && w->player_moving))
            restore_vital(&w->stamina, w->max_stamina,
                          1 + ((w->exhausted || w->combat_stance == INQ_COMBAT_STANCE_DEFENSIVE) ?
                               2 : 0));
        restore_vital(&w->mana, w->max_mana, 1 + inq_world_mana_restore_skill(w) / 4);
        if (w->debuff_bleed_ticks > 0u)
            (void)inq_world_combat_damage_player(w, 3, INQ_DMG_PHYSICAL, false, 2u);
        if (w->script_flag_count > 0u) {
            if (inq_world_potion_buff_ticks(w, "strconspd") > 0)
                restore_vital(&w->hp, w->max_hp, 4);
            if (inq_world_potion_buff_ticks(w, "strintspd") > 0)
                restore_vital(&w->mana, w->max_mana, 4);
            if (inq_world_potion_buff_ticks(w, "strspd") > 0)
                restore_vital(&w->stamina, w->max_stamina, 4);
        }
        maybe_clear_exhaustion(w);
    }
    for (size_t i = 0; i < INQ_WORLD_MAX_PROJS; ++i)
        tick_projectile(w, &w->projs[i]);
    size_t party_idxs[INQ_WORLD_MAX_NPCS];
    size_t party_n = 0u;
    uint8_t is_party[INQ_WORLD_MAX_NPCS] = {0};
    size_t npc_n = w->npc_count < INQ_WORLD_MAX_NPCS ? w->npc_count : INQ_WORLD_MAX_NPCS;
    for (size_t i = 0u; i < npc_n; ++i) {
        if (inq_world_is_party_member(w, i)) {
            party_idxs[party_n++] = i;
            is_party[i] = 1u;
        }
    }
    size_t hostile_summons = hostile_summon_count(w);
    if (party_n > 0u) {
        for (size_t i = 0; i < w->npc_count;) {
            if (i < npc_n && is_party[i] && tick_party_member(w, i))
                continue;
            ++i;
        }
        /* Party membership is stable during these ticks; dead members remain members. */
    }
    for (size_t i = 0; i < w->npc_count; ++i)
        tick_npc_combat(w, &i, party_idxs, party_n, is_party, hostile_summons);
}

static bool combat_state_dirty(const struct inq_world *w)
{
    return w->combat_stance != 0u || w->run_mode || w->attack_mode || w->exhausted ||
           w->defense_skill_ticks > 0u || w->divine_strike_ticks > 0u ||
           inq_world_magic_state_dirty(w);
}

bool inq_world_combat_has_nondefault_state(const struct inq_world *w)
{
    if (!w)
        return false;
    if (combat_state_dirty(w))
        return true;
    enum inq_player_class cls = class_index(w);
    int32_t def_hp, def_sta, def_mana;
    inq_world_combat_default_vitals(cls, &def_hp, &def_sta, &def_mana);
    if (w->level != 1 || w->stat_points != 0 ||
        w->str != class_default_stats[cls].str || w->dex != class_default_stats[cls].dex ||
        w->con != class_default_stats[cls].con || w->intel != class_default_stats[cls].intel ||
        w->cha != class_default_stats[cls].cha || w->attack_cd != 0 ||
        w->hit_ticks != 0 || w->buff_bless_ticks || w->buff_shield_ticks ||
        w->buff_fire_ticks || w->selected_spell || w->combat_rng != 1u ||
        w->hp != def_hp || w->max_hp != def_hp ||
        w->stamina != def_sta || w->max_stamina != def_sta ||
        w->mana != def_mana || w->max_mana != def_mana ||
        w->stealth_active || w->stealth_ticks > 0u || w->steal_mode ||
        w->party_stance != 0u || w->party_forbid_potion || w->has_party_target ||
        w->party_spell_cd > 0u)
        return true;
    for (size_t i = 0; i < INQ_EQUIP_COUNT; ++i) {
        if (strcmp(w->equip[i], default_equip_id_for_class(w, cls,
                                                          (enum inq_equip_slot)i)) != 0)
            return true;
    }
    for (size_t i = 0; i < INQ_WORLD_MAX_PROJS; ++i) {
        if (w->projs[i].active)
            return true;
    }
    for (size_t i = 0; i < w->npc_count; ++i) {
        const struct inq_world_npc *npc = &w->npcs[i];
        if (npc->dead || npc->combat_state != INQ_NPC_IDLE || npc->hp != npc->max_hp ||
            npc->state_ticks != 0u || npc->attack_cd != 0u ||
            npc->is_summon || npc->summon_ticks != 0u || npc->potion_cd != 0u ||
            npc->has_stay_anchor)
            return true;
    }
    return false;
}

uint64_t inq_world_combat_hash(const struct inq_world *w)
{
    struct inq_hash64 h;
    inq_hash64_init(&h);
    if (!w)
        return inq_hash64_finish(&h);

    const uint32_t stats[] = {
        (uint32_t)w->level, (uint32_t)w->stat_points, (uint32_t)w->str,
        (uint32_t)w->dex, (uint32_t)w->con, (uint32_t)w->intel, (uint32_t)w->cha,
        (uint32_t)w->hp, (uint32_t)w->max_hp, (uint32_t)w->stamina,
        (uint32_t)w->max_stamina, (uint32_t)w->mana, (uint32_t)w->max_mana,
        w->buff_bless_ticks, w->buff_shield_ticks, w->buff_fire_ticks,
        w->selected_spell, (uint32_t)w->hit_ticks, (uint32_t)w->attack_cd
    };
    for (size_t i = 0; i < sizeof stats / sizeof stats[0]; ++i)
        inq_hash64_u32_le(&h, stats[i]);
    inq_hash64_u64_le(&h, w->combat_rng);
    for (size_t i = 0; i < INQ_EQUIP_COUNT; ++i)
        inq_hash64_bytes(&h, w->equip[i], strlen(w->equip[i]) + 1u);

    for (size_t i = 0; i < INQ_WORLD_MAX_PROJS; ++i) {
        const struct inq_world_projectile *proj = &w->projs[i];
        inq_hash64_u32_le(&h, proj->active ? 1u : 0u);
        if (!proj->active)
            continue;
        const uint32_t fields[] = {
            proj->spell_slot, proj->dir, (uint32_t)proj->x, (uint32_t)proj->y,
            (uint32_t)proj->vx, (uint32_t)proj->vy, (uint32_t)proj->target_x,
            (uint32_t)proj->target_y, (uint32_t)proj->damage, (uint32_t)proj->aoe_radius,
            proj->dist_traveled, proj->max_range, proj->anim_tick,
            proj->impacted ? 1u : 0u, proj->impact_ticks
        };
        inq_hash64_bytes(&h, proj->proj_name, strlen(proj->proj_name) + 1u);
        for (size_t j = 0; j < sizeof fields / sizeof fields[0]; ++j)
            inq_hash64_u32_le(&h, fields[j]);
        inq_hash64_u64_le(&h, (uint64_t)proj->x_q16);
        inq_hash64_u64_le(&h, (uint64_t)proj->y_q16);
        inq_hash64_u64_le(&h, (uint64_t)proj->vx_q16);
        inq_hash64_u64_le(&h, (uint64_t)proj->vy_q16);
        inq_hash64_u64_le(&h, proj->dist_traveled_q16);
    }
    bool party_dirty = w->party_stance != 0u || w->party_forbid_potion ||
                       w->has_party_target || w->party_spell_cd > 0u;
    inq_hash64_u64_le(&h, (uint64_t)w->npc_count);
    for (size_t i = 0; i < w->npc_count; ++i) {
        const struct inq_world_npc *npc = &w->npcs[i];
        if (npc->is_summon || npc->summon_ticks != 0u || npc->potion_cd != 0u ||
            npc->has_stay_anchor)
            party_dirty = true;
        inq_hash64_u64_le(&h, (uint64_t)npc->map_index);
        inq_hash64_u32_le(&h, (uint32_t)npc->alignment);
        inq_hash64_u32_le(&h, (uint32_t)npc->hp);
        inq_hash64_u32_le(&h, (uint32_t)npc->max_hp);
        inq_hash64_u32_le(&h, (uint32_t)npc->attack_min);
        inq_hash64_u32_le(&h, (uint32_t)npc->attack_max);
        inq_hash64_u32_le(&h, (uint32_t)npc->armor);
        inq_hash64_u32_le(&h, (uint32_t)npc->exp_gain);
        inq_hash64_u32_le(&h, (uint32_t)npc->min_money);
        inq_hash64_u32_le(&h, (uint32_t)npc->max_money);
        inq_hash64_u32_le(&h, (uint32_t)npc->vis_range);
        inq_hash64_u32_le(&h, (uint32_t)npc->level);
        inq_hash64_u32_le(&h, npc->combat_state);
        inq_hash64_u32_le(&h, npc->hostile ? 1u : 0u);
        inq_hash64_u32_le(&h, npc->dead ? 1u : 0u);
        inq_hash64_u32_le(&h, npc->state_ticks);
        inq_hash64_u32_le(&h, npc->attack_cd);
    }
    if (w->stealth_active || w->stealth_ticks > 0u || w->steal_mode) {
        inq_hash64_u32_le(&h, w->stealth_active ? 1u : 0u);
        inq_hash64_u32_le(&h, (uint32_t)w->stealth_ticks);
        inq_hash64_u32_le(&h, w->steal_mode ? 1u : 0u);
    }
    if (party_dirty) {
        inq_hash64_u32_le(&h, w->party_spell_cd);
        inq_hash64_u32_le(&h, w->party_stance);
        inq_hash64_u32_le(&h, w->party_forbid_potion ? 1u : 0u);
        inq_hash64_u32_le(&h, w->has_party_target ? 1u : 0u);
        inq_hash64_u32_le(&h, w->has_party_target ? (uint32_t)w->party_target_npc : UINT32_MAX);
        for (size_t i = 0; i < w->npc_count; ++i) {
            const struct inq_world_npc *npc = &w->npcs[i];
            inq_hash64_u32_le(&h, npc->is_summon ? 1u : 0u);
            inq_hash64_u32_le(&h, npc->summon_ticks);
            inq_hash64_u32_le(&h, npc->potion_cd);
            inq_hash64_u32_le(&h, npc->has_stay_anchor ? 1u : 0u);
            inq_hash64_u32_le(&h, npc->has_stay_anchor ? (uint32_t)npc->stay_x : 0u);
            inq_hash64_u32_le(&h, npc->has_stay_anchor ? (uint32_t)npc->stay_y : 0u);
        }
    }
    if (combat_state_dirty(w)) {
        inq_hash64_u32_le(&h, (uint32_t)w->combat_stance);
        inq_hash64_u32_le(&h, w->run_mode ? 1u : 0u);
        inq_hash64_u32_le(&h, w->attack_mode ? 1u : 0u);
        inq_hash64_u32_le(&h, w->exhausted ? 1u : 0u);
        inq_hash64_u32_le(&h, w->defense_skill_ticks);
        inq_hash64_u32_le(&h, w->divine_strike_ticks);
    }
    return inq_hash64_finish(&h);
}
