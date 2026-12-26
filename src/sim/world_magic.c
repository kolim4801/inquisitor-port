/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "world.h"
#include "core/core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const struct {
    const char *name, *key, *skill;
    uint32_t first_spell;
    bool forbidden;
} schools[INQ_MAGIC_SCHOOL_COUNT] = {
    [INQ_MAGIC_DIVINE] = {"Divine Magic", "divine", "magic_divine", 40u, false},
    [INQ_MAGIC_TRUE_FAITH] = {"Magic of True Faith", "true_faith", "magic_true_faith", 30u, false},
    [INQ_MAGIC_MIRACLES] = {"Magic of Miracles", "miracles", "magic_miracles", 60u, false},
    [INQ_MAGIC_INQUISITORIAL] = {"Inquisitorial Magic", "inquisitorial", "magic_inquisitorial", 20u, false},
    [INQ_MAGIC_HERETICAL] = {"Heretical Magic", "heretical", "magic_heretical", 10u, true},
    [INQ_MAGIC_PAGAN] = {"Pagan Magic", "pagan", "magic_pagan", 50u, true},
    [INQ_MAGIC_INFERNAL] = {"Infernal Magic", "infernal", "magic_infernal", 0u, true}
};

static const struct {
    uint8_t rank, level, intel;
} mastery[] = {
    {1u, 1u, 1u}, {6u, 15u, 18u}, {11u, 35u, 38u}, {16u, 45u, 60u}
};

#define TIER(id) ((id) % 10 < 3 ? 1 : (id) % 10 < 6 ? 2 : (id) % 10 < 8 ? 3 : 4)
#define SPELL(id, school, target, type, cost, power, radius, name, desc, wav) \
    [id] = {id, INQ_MAGIC_##school, TIER(id), INQ_SPELL_TGT_##target, INQ_DMG_##type, \
            cost, power, radius, (id) < 20 || ((id) >= 50 && (id) < 60), \
            name, desc, "audio/spells/" wav ".wav"}

static const struct inq_spell_info spells[70] = {
    SPELL(0, INFERNAL, ENEMY, MAGIC, 8, 24, 0, "Confusion", "Confuses an enemy.", "zmateni"),
    SPELL(1, INFERNAL, ENEMY, MAGIC, 10, 30, 0, "Fear", "Drives an enemy away.", "des"),
    SPELL(2, INFERNAL, AOE, POISON, 14, 16, 48, "Breath of Death", "Poisons enemies in an area.", "dech"),
    SPELL(3, INFERNAL, ENEMY, MAGIC, 16, 24, 0, "Astral Attack", "Strikes an enemy with magic.", "astralni_utok"),
    SPELL(4, INFERNAL, AOE, POISON, 18, 18, 58, "Swarm of Flies", "Poisons and blinds enemies.", "mouchy"),
    SPELL(5, INFERNAL, ENEMY, MAGIC, 20, 32, 0, "Vampirism", "Steals health from an enemy.", "vampyrismus"),
    SPELL(6, INFERNAL, ENEMY, POISON, 24, 36, 0, "Decay", "Withers and weakens an enemy.", "rozklad"),
    SPELL(7, INFERNAL, AOE, POISON, 28, 32, 80, "Plague", "Spreads lingering poison.", "mor"),
    SPELL(8, INFERNAL, ENEMY, MAGIC, 36, 100, 0, "Instant Death", "Kills a vulnerable enemy.", "zabij"),
    SPELL(9, INFERNAL, ALLY_OR_SUMMON, MAGIC, 40, 36, 0, "Dance of the Dead", "Summons skeleton allies.", "tanec"),
    SPELL(10, HERETICAL, ENEMY, POISON, 8, 16, 0, "Intoxication", "Poisons and slows an enemy.", "opojeni"),
    SPELL(11, HERETICAL, SELF, FIRE, 10, 90, 0, "Fire Protection", "Raises fire resistance.", "ochrana_ohen"),
    SPELL(12, HERETICAL, ENEMY, POISON, 18, 24, 0, "Poisonous Saliva", "Strikes an enemy with venom.", "slina"),
    SPELL(13, HERETICAL, ENEMY, MAGIC, 18, 45, 0, "Insanity", "Frenzies an enemy.", "silenstvi"),
    SPELL(14, HERETICAL, SELF, PHYSICAL, 18, 120, 0, "Crown of Thorns", "Reflects part of incoming damage.", "koruna"),
    SPELL(15, HERETICAL, ENEMY, FROST, 18, 24, 0, "Frost", "Strikes and slows an enemy.", "zmrazeni"),
    SPELL(16, HERETICAL, ENEMY, MAGIC, 25, 75, 0, "Possession", "Turns an enemy against its allies.", "posedlost"),
    SPELL(17, HERETICAL, ALLY_OR_SUMMON, FIRE, 28, 28, 0, "Infernal Hounds", "Summons infernal hounds.", "smecka"),
    SPELL(18, HERETICAL, AOE, FIRE, 32, 44, 64, "Infernal Flames", "Burns enemies in an area.", "plameny"),
    SPELL(19, HERETICAL, AOE, MAGIC, 42, 48, 96, "Dark Mass", "Strikes an area with four elements.", "kruh"),
    SPELL(20, INQUISITORIAL, SELF, MAGIC, 7, 1, 0, "Sixth Sense", "Identifies inventory items.", "zreni"),
    SPELL(21, INQUISITORIAL, ENEMY, PHYSICAL, 10, 18, 0, "Open Wounds", "Inflicts a bleeding wound.", "rany"),
    SPELL(22, INQUISITORIAL, ENEMY, MAGIC, 12, 45, 0, "Curse", "Weakens an enemy.", "prokleti"),
    SPELL(23, INQUISITORIAL, SELF, MAGIC, 12, 150, 0, "Light", "Grants magical light.", "svetlo"),
    SPELL(24, INQUISITORIAL, AOE, MAGIC, 16, 45, 56, "Blinding", "Blinds nearby enemies.", "oslepeni"),
    SPELL(25, INQUISITORIAL, ENEMY, MAGIC, 20, 35, 0, "Crucifixion", "Damages and immobilizes an enemy.", "ukrizovani"),
    SPELL(26, INQUISITORIAL, AOE, PHYSICAL, 24, 34, 60, "Stoning", "Batters enemies with stones.", "ukamenovani"),
    SPELL(27, INQUISITORIAL, SELF, MAGIC, 26, 150, 0, "Invisibility", "Conceals the caster.", "neviditelnost"),
    SPELL(28, INQUISITORIAL, ENEMY, MAGIC, 34, 52, 0, "Stigma", "Turns an enemy against all beings.", "stigma"),
    SPELL(29, INQUISITORIAL, AOE, FIRE, 38, 48, 72, "Turn to Ashes", "Incinerates enemies in an area.", "zpopelneni"),
    SPELL(30, TRUE_FAITH, SELF, FROST, 10, 90, 0, "Frost Protection", "Raises frost resistance.", "ochrana_mraz"),
    SPELL(31, TRUE_FAITH, SELF, MAGIC, 10, 1, 0, "Cure Disease", "Removes disease.", "ocisteni_tela"),
    SPELL(32, TRUE_FAITH, SELF, MAGIC, 12, 1, 0, "Purge", "Removes harmful effects.", "ocisteni"),
    SPELL(33, TRUE_FAITH, SELF, PHYSICAL, 16, 120, 0, "Protection", "Reduces incoming damage.", "uzdrav"),
    SPELL(34, TRUE_FAITH, SELF, PHYSICAL, 18, 135, 0, "Shield of Faith", "Raises armor.", "stit"),
    SPELL(35, TRUE_FAITH, SELF, MAGIC, 20, 1, 120, "Dispel magic", "Removes active magical effects.", "znic_kouzla"),
    SPELL(36, TRUE_FAITH, ENEMY, LIGHTNING, 22, 25, 0, "Lightning", "Strikes one enemy with lightning.", "blesk"),
    SPELL(37, TRUE_FAITH, ENEMY, MAGIC, 26, 45, 0, "Exile", "Banishes a demon or undead enemy.", "vypovezeni"),
    SPELL(38, TRUE_FAITH, SELF, MAGIC, 32, 150, 0, "Spiritual Shield", "Shields the caster until they attack.", "stit"),
    SPELL(39, TRUE_FAITH, ENEMY, MAGIC, 36, 90, 0, "Pillar of Salt", "Petrifies one enemy.", "sloup"),
    SPELL(40, DIVINE, SELF, MAGIC, 15, 135, 0, "Bless", "Boosts weapon damage and spell penetration.", "pozehnani"),
    SPELL(41, DIVINE, SELF, MAGIC, 10, 24, 0, "Endurance", "Restores stamina and grants endurance.", "vytrvalost"),
    SPELL(42, DIVINE, SELF, MAGIC, 12, 120, 0, "Solid Faith", "Strengthens resistance to magic.", "vira"),
    SPELL(43, DIVINE, SELF, MAGIC, 12, 30, 0, "Healing Touch", "Restores health.", "dotek"),
    SPELL(44, DIVINE, SELF, LIGHTNING, 16, 120, 0, "Lightning Protection", "Raises lightning resistance.", "ochrana_blesk"),
    SPELL(45, DIVINE, SELF, MAGIC, 20, 135, 0, "Reflect Wounds", "Reflects part of incoming damage.", "zrcadlo"),
    SPELL(46, DIVINE, SELF, MAGIC, 24, 1, 0, "Divine Mercy", "Returns the caster to Holy Ground.", "milost"),
    SPELL(47, DIVINE, AOE, MAGIC, 28, 38, 80, "Holy Ground", "Consecrates the area as a return point.", "puda"),
    SPELL(48, DIVINE, ENEMY, MAGIC, 34, 48, 0, "Transubstantiation", "Turns a weaker enemy into a harmless creature.", "transubstantiation"),
    SPELL(49, DIVINE, ALLY_OR_SUMMON, MAGIC, 32, 32, 0, "Raise Dead", "Raises a fallen companion or summons a skeleton.", "zmrtvychvstani"),
    SPELL(50, PAGAN, SELF, MAGIC, 8, 18, 0, "Overdose", "Stimulates the caster and restores stamina.", "malatnost"),
    SPELL(51, PAGAN, SELF, MAGIC, 14, 120, 0, "Keen Senses", "Sharpens the caster's senses.", "smysly"),
    SPELL(52, PAGAN, SELF, POISON, 12, 90, 0, "Poison Protection", "Raises poison resistance.", "ochrana_jed"),
    SPELL(53, PAGAN, SELF, PHYSICAL, 16, 135, 0, "Stone Skin", "Hardens the caster's skin.", "kuze"),
    SPELL(54, PAGAN, SELF, PHYSICAL, 20, 120, 0, "Berserker", "Increases physical attack power.", "zurivost"),
    SPELL(55, PAGAN, OBJECT, PHYSICAL, 20, 32, 120, "Shatter", "Breaks a nearby non-magical object.", "roztristeni"),
    SPELL(56, PAGAN, AOE, LIGHTNING, 24, 35, 72, "Storm", "Strikes an area with lightning.", "boure"),
    SPELL(57, PAGAN, SELF, MAGIC, 12, 135, 0, "Regeneration", "Gradually restores health and stamina.", "regenerace"),
    SPELL(58, PAGAN, AOE, LIGHTNING, 30, 34, 48, "Ball of Lightning", "Electrocutes enemies in an area.", "kulovy_blesk"),
    SPELL(59, PAGAN, AOE, FIRE, 35, 40, 64, "Rain of Fire", "Rains fire on enemies in an area.", "dest"),
    SPELL(60, MIRACLES, SELF, MAGIC, 8, 105, 0, "Insight", "Improves spell penetration.", "prozreni"),
    SPELL(61, MIRACLES, ENEMY, MAGIC, 10, 20, 0, "Word of an Angel", "Strikes and stuns an enemy.", "slovo"),
    SPELL(62, MIRACLES, SELF, FIRE, 20, 120, 0, "Blade of Fire", "Adds fire damage to weapon attacks.", "cepel"),
    SPELL(63, MIRACLES, AOE, POISON, 18, 24, 60, "Locust Swarm", "Inflicts lingering damage across an area.", "kobylky"),
    SPELL(64, MIRACLES, SELF, MAGIC, 20, 150, 0, "Levitation", "Protects the caster from floor traps.", "levitace"),
    SPELL(65, MIRACLES, SELF, MAGIC, 22, 150, 0, "Salvation", "Protects against a fatal blow.", "spasa"),
    SPELL(66, MIRACLES, SELF, MAGIC, 26, 32, 0, "Sacrifice", "Converts stamina into health.", "obetovani"),
    SPELL(67, MIRACLES, SELF, MAGIC, 28, 150, 0, "Halo", "Surrounds the caster with a damaging aura.", "svatozar"),
    SPELL(68, MIRACLES, SELF, MAGIC, 36, 180, 0, "Archangel's Power", "Strengthens attacks and spell penetration.", "sila"),
    SPELL(69, MIRACLES, AOE, MAGIC, 45, 60, 80, "Divine Wrath", "Smites enemies and shatters non-magical objects.", "hnev")
};
#undef SPELL
#undef TIER

static bool valid_school(enum inq_magic_school school)
{
    return (unsigned)school < INQ_MAGIC_SCHOOL_COUNT;
}

const char *inq_world_magic_school_name(enum inq_magic_school school)
{
    return valid_school(school) ? schools[school].name : NULL;
}

const char *inq_world_magic_school_key(enum inq_magic_school school)
{
    return valid_school(school) ? schools[school].key : NULL;
}

bool inq_world_magic_school_is_forbidden(enum inq_magic_school school)
{
    return valid_school(school) && schools[school].forbidden;
}

uint8_t inq_world_class_max_magic_tier(enum inq_player_class cls)
{
    switch (cls) {
    case INQ_CLASS_PALADIN: return 2u;
    case INQ_CLASS_THIEF: return 3u;
    case INQ_CLASS_PRIEST: return 4u;
    default: return 0u;
    }
}

int32_t inq_world_class_max_magic_rank(enum inq_player_class cls)
{
    return 5 * (int32_t)inq_world_class_max_magic_tier(cls);
}

/** Return the immutable metadata for a catalog spell. */
const struct inq_spell_info *inq_world_spell_catalog_info(uint32_t spell_id)
{
    return spell_id < sizeof spells / sizeof spells[0] ? &spells[spell_id] : NULL;
}

uint32_t inq_world_magic_school_spell_id(enum inq_magic_school school, size_t index)
{
    return valid_school(school) && index < 10u
        ? schools[school].first_spell + (uint32_t)index : UINT32_MAX;
}

const char *inq_world_spell_catalog_name(const struct inq_world *w, uint32_t spell_id)
{
    const struct inq_spell_info *info = inq_world_spell_catalog_info(spell_id);
    if (!info)
        return NULL;
    if (w && w->has_spell_names && w->spell_names.names[spell_id] &&
        w->spell_names.names[spell_id][0] != '\0')
        return w->spell_names.names[spell_id];
    return info->name;
}

const char *inq_world_spell_localized_desc(const struct inq_world *w, uint32_t spell_id)
{
    const struct inq_spell_info *info = inq_world_spell_catalog_info(spell_id);
    if (!info)
        return "";
    const char *fallback = info->desc ? info->desc : "";
    char key[sizeof("SpellDesc_4294967295")];
    snprintf(key, sizeof(key), "SpellDesc_%u", (unsigned)spell_id);
    return inq_world_ui_text(w, key, fallback);
}

int32_t inq_world_magic_school_rank(const struct inq_world *w, enum inq_magic_school school)
{
    if (!w || !valid_school(school))
        return 0;
    const int32_t rank = inq_world_script_var_get(w, "$skill", schools[school].skill);
    const int32_t cap = inq_world_class_max_magic_rank(w->player_class);
    return rank < 0 ? 0 : (rank > cap ? cap : rank);
}

/** Check the learned rank, class cap, and hero requirements together. */
uint8_t inq_world_magic_school_tier(const struct inq_world *w, enum inq_magic_school school)
{
    if (!inq_world_magic_school_unlocked(w, school))
        return 0u;

    const int32_t rank = inq_world_magic_school_rank(w, school);
    uint8_t tier = 0u;
    const uint8_t cap = inq_world_class_max_magic_tier(w->player_class);
    while (tier < cap && tier < sizeof mastery / sizeof mastery[0] &&
           rank >= mastery[tier].rank &&
           w->level >= mastery[tier].level && w->intel >= mastery[tier].intel)
        ++tier;
    return tier;
}

bool inq_world_magic_spell_catalog_available(const struct inq_world *w, uint32_t spell_id)
{
    const struct inq_spell_info *info = inq_world_spell_catalog_info(spell_id);
    return w && info && inq_world_spell_is_learned(w, spell_id) &&
           inq_world_magic_school_tier(w, info->school) >= info->tier;
}

/** Learn the first eligible spell in game ID order. */
bool inq_world_learn_next_eligible_spell(struct inq_world *w)
{
    if (!w)
        return false;

    uint8_t tiers[INQ_MAGIC_SCHOOL_COUNT];
    for (unsigned school = 0; school < INQ_MAGIC_SCHOOL_COUNT; ++school)
        tiers[school] = inq_world_magic_school_tier(w, (enum inq_magic_school)school);
    for (uint32_t id = 0; id < sizeof spells / sizeof spells[0]; ++id) {
        const struct inq_spell_info *info = &spells[id];
        if (tiers[info->school] >= info->tier && !inq_world_spell_is_learned(w, id))
            return inq_world_learn_spell(w, id);
    }
    return false;
}

int32_t inq_world_spell_catalog_cost(const struct inq_world *w, uint32_t spell_id)
{
    const struct inq_spell_info *info = inq_world_spell_catalog_info(spell_id);
    return w && info ? inq_world_combat_effective_spell_cost(w, info->mana_cost) : 0;
}

void inq_world_select_catalog_spell(struct inq_world *w, uint32_t spell_id)
{
    if (!w)
        return;
    if (spell_id == UINT32_MAX)
        w->selected_catalog_spell = 0u;
    else if (inq_world_magic_spell_catalog_available(w, spell_id))
        w->selected_catalog_spell = (uint8_t)(spell_id + 1u);
}

enum {
    MAGIC_REACH = 360,
    MAGIC_AIM_TOLERANCE = 56,
    MAGIC_DOT_INTERVAL = 30
};

enum magic_affliction {
    AFFLICT_NONE,
    AFFLICT_BLIND,
    AFFLICT_CURSE,
    AFFLICT_SLOW,
    AFFLICT_FEAR,
    AFFLICT_FRENZY,
    AFFLICT_PARALYZE
};

static const struct magic_attack {
    enum magic_affliction affliction;
    uint16_t duration;
    uint8_t dot_ticks;
    bool undead_only;
    bool execute;
    bool drain;
    bool four_elements;
} attacks[70] = {
    [0] = {.affliction = AFFLICT_FRENZY, .duration = 90},
    [1] = {.affliction = AFFLICT_FEAR, .duration = 120},
    [2] = {.dot_ticks = 3},
    [4] = {.affliction = AFFLICT_BLIND, .duration = 120, .dot_ticks = 3},
    [5] = {.drain = true},
    [6] = {.affliction = AFFLICT_CURSE, .duration = 150, .dot_ticks = 4},
    [7] = {.dot_ticks = 6},
    [8] = {.execute = true},
    [10] = {.affliction = AFFLICT_SLOW, .duration = 120, .dot_ticks = 3},
    [13] = {.affliction = AFFLICT_FRENZY, .duration = 150},
    [15] = {.affliction = AFFLICT_SLOW, .duration = 120},
    [16] = {.affliction = AFFLICT_FRENZY, .duration = 210},
    [18] = {.dot_ticks = 4},
    [19] = {.four_elements = true},
    [21] = {.dot_ticks = 4},
    [22] = {.affliction = AFFLICT_CURSE, .duration = 150},
    [24] = {.affliction = AFFLICT_BLIND, .duration = 150},
    [25] = {.affliction = AFFLICT_PARALYZE, .duration = 90},
    [28] = {.affliction = AFFLICT_FRENZY, .duration = 180},
    [37] = {.undead_only = true, .execute = true},
    [39] = {.affliction = AFFLICT_PARALYZE, .duration = 90},
    [47] = {.undead_only = true, .execute = true},
    [59] = {.dot_ticks = 4},
    [61] = {.affliction = AFFLICT_PARALYZE, .duration = 22},
    [63] = {.dot_ticks = 5}
};

/** Compare local distances without squaring arbitrary map-coordinate deltas. */
static int64_t distance_in_range(int32_t x, int32_t y, int32_t tx, int32_t ty,
                                 int32_t range)
{
    const int64_t dx = (int64_t)x - tx;
    const int64_t dy = (int64_t)y - ty;
    if (dx < -range || dx > range || dy < -range || dy > range)
        return INT64_MAX;

    const int64_t squared = dx * dx + dy * dy;
    return squared <= (int64_t)range * range ? squared : INT64_MAX;
}

static bool magic_hostile(const struct inq_world *w, size_t index)
{
    const struct inq_world_npc *npc = &w->npcs[index];
    return npc->hp > 0 && !npc->dead && npc->hostile && !inq_world_is_party_member(w, index);
}

/** Resolve a click to the nearest hostile within spell range and click tolerance. */
static size_t aimed_hostile(const struct inq_world *w, int32_t x, int32_t y)
{
    size_t nearest = SIZE_MAX;
    int64_t best = INT64_MAX;
    for (size_t i = 0; i < w->npc_count; ++i) {
        const struct inq_world_npc *npc = &w->npcs[i];
        const int64_t distance = distance_in_range(npc->x, npc->y, x, y, MAGIC_AIM_TOLERANCE);
        if (distance < best && magic_hostile(w, i) &&
            distance_in_range(npc->x, npc->y, w->player_x, w->player_y, MAGIC_REACH) != INT64_MAX) {
            nearest = i;
            best = distance;
        }
    }
    return nearest;
}

static int32_t clamp_power(int64_t value)
{
    if (value < 1)
        return 1;
    return value > INT32_MAX ? INT32_MAX : (int32_t)value;
}

static int32_t aligned_power(const struct inq_world *w, const struct inq_spell_info *info)
{
    int32_t alignment = w->reputation / 10;
    if (info->forbidden)
        alignment = -alignment;
    if (alignment < -5)
        alignment = -5;
    if (alignment > 10)
        alignment = 10;
    return clamp_power((int64_t)info->base_power + alignment);
}

static char magic_ascii_lower(char ch)
{
    return ch >= 'A' && ch <= 'Z' ? (char)(ch + ('a' - 'A')) : ch;
}

static bool magic_equal_ci(const char *a, const char *b)
{
    while (*a && magic_ascii_lower(*a) == magic_ascii_lower(*b)) {
        ++a;
        ++b;
    }
    return *a == *b;
}

static size_t magic_var_index(const struct inq_world *w, const char *scope,
                              const char *name)
{
    size_t i = 0u;
    for (; i < w->script_flag_count; ++i) {
        const struct inq_world_script_var *var = &w->script_flags[i];
        if (magic_equal_ci(var->scope, scope) && magic_equal_ci(var->name, name))
            break;
    }
    return i;
}

int32_t inq_world_script_var_get(const struct inq_world *w, const char *scope,
                                  const char *name)
{
    if (!w || !scope || !name)
        return 0;
    const size_t index = magic_var_index(w, scope, name);
    return index < w->script_flag_count ? w->script_flags[index].value : 0;
}

bool inq_world_script_var_reserve(struct inq_world *w, size_t extra)
{
    if (!w || w->script_flag_count > INQ_WORLD_SAVE_MAX_RECORDS ||
        extra > INQ_WORLD_SAVE_MAX_RECORDS - w->script_flag_count)
        return false;
    const size_t needed = w->script_flag_count + extra;
    if (needed <= w->script_flag_cap)
        return true;

    size_t cap = w->script_flag_cap ? w->script_flag_cap * 2u : 64u;
    if (cap < needed)
        cap = needed;
    if (cap > INQ_WORLD_SAVE_MAX_RECORDS)
        cap = INQ_WORLD_SAVE_MAX_RECORDS;
    struct inq_world_script_var *vars = realloc(w->script_flags, cap * sizeof *vars);
    if (!vars)
        return false;
    w->script_flags = vars;
    w->script_flag_cap = cap;
    return true;
}

bool inq_world_script_var_set(struct inq_world *w, const char *scope, const char *name,
                               int32_t value)
{
    if (!w || !scope || !name)
        return false;
    char scope_buf[sizeof w->script_flags[0].scope];
    char name_buf[sizeof w->script_flags[0].name];
    const size_t scope_len = strlen(scope);
    const size_t name_len = strlen(name);
    if (scope_len >= sizeof scope_buf || name_len >= sizeof name_buf)
        return false;
    memcpy(scope_buf, scope, scope_len + 1u);
    memcpy(name_buf, name, name_len + 1u);
    const size_t index = magic_var_index(w, scope_buf, name_buf);
    if (index == w->script_flag_count) {
        if (!inq_world_script_var_reserve(w, 1u))
            return false;
        struct inq_world_script_var *var = &w->script_flags[w->script_flag_count++];
        *var = (struct inq_world_script_var){0};
        memcpy(var->scope, scope_buf, scope_len + 1u);
        memcpy(var->name, name_buf, name_len + 1u);
    }
    w->script_flags[index].value = value;
    return true;
}

bool inq_world_magic_school_unlocked(const struct inq_world *w, enum inq_magic_school school)
{
    return valid_school(school) && inq_world_script_var_get(w, "$ms", schools[school].key) != 0;
}

bool inq_world_spell_is_learned(const struct inq_world *w, uint32_t spell_id)
{
    if (!inq_world_spell_catalog_info(spell_id))
        return false;
    char key[12];
    (void)snprintf(key, sizeof key, "%u", (unsigned)spell_id);
    return inq_world_script_var_get(w, "$sp", key) != 0;
}

static void magic_log(struct inq_world *w, const char *action, const char *name)
{
    char line[INQ_WORLD_LOG_LINE_MAX];
    (void)snprintf(line, sizeof line, "%s %s", action, name ? name : "");
    inq_world_push_log(w, line);
}

bool inq_world_learn_magic_school(struct inq_world *w, enum inq_magic_school school)
{
    if (!w || w->hp <= 0 || !valid_school(school) || inq_world_magic_school_unlocked(w, school))
        return false;
    const char *key = schools[school].key;
    const char *skill = schools[school].skill;
    const bool add_rank = inq_world_script_var_get(w, "$skill", skill) < 1;
    const size_t new_vars = (size_t)(magic_var_index(w, "$ms", key) == w->script_flag_count) +
        (size_t)(add_rank && magic_var_index(w, "$skill", skill) == w->script_flag_count);
    if (!inq_world_script_var_reserve(w, new_vars))
        return false;

    (void)inq_world_script_var_set(w, "$ms", key, 1);
    if (add_rank)
        (void)inq_world_script_var_set(w, "$skill", skill, 1);
    magic_log(w, "Learned", schools[school].name);
    inq_world_push_audio_cue(w, INQ_SFX_STAT_SPEND, 0u, NULL);
    return true;
}

bool inq_world_spend_magic_school(struct inq_world *w, enum inq_magic_school school)
{
    if (!w || w->hp <= 0 || !inq_world_magic_school_unlocked(w, school))
        return false;
    const int32_t rank = inq_world_magic_school_rank(w, school);
    const int32_t cost = inq_world_skill_upgrade_cost(rank);
    if (rank >= inq_world_class_max_magic_rank(w->player_class) ||
        cost <= 0 || inq_world_skill_points(w) < cost)
        return false;

    const char *skill = schools[school].skill;
    if (magic_var_index(w, "$skill", skill) == w->script_flag_count &&
        !inq_world_script_var_reserve(w, 1u))
        return false;
    if (!inq_world_add_skill_points(w, -cost))
        return false;
    (void)inq_world_script_var_set(w, "$skill", skill, rank + 1);
    inq_world_push_audio_cue(w, INQ_SFX_STAT_SPEND, 0u, NULL);
    return true;
}

bool inq_world_learn_spell(struct inq_world *w, uint32_t spell_id)
{
    const struct inq_spell_info *info = inq_world_spell_catalog_info(spell_id);
    if (!w || w->hp <= 0 || !info || inq_world_magic_school_tier(w, info->school) < info->tier)
        return false;
    char key[12];
    (void)snprintf(key, sizeof key, "%u", (unsigned)spell_id);
    if (inq_world_script_var_get(w, "$sp", key) != 0 ||
        !inq_world_script_var_set(w, "$sp", key, 1))
        return false;
    magic_log(w, "Learned spell:", inq_world_spell_catalog_name(w, spell_id));
    inq_world_push_audio_cue(w, INQ_SFX_STAT_SPEND, 0u, NULL);
    return true;
}

static bool magic_contains_ci(const char *text, const char *word)
{
    for (; *text; ++text) {
        size_t i = 0u;
        while (word[i] && magic_ascii_lower(text[i]) == word[i])
            ++i;
        if (!word[i])
            return true;
    }
    return false;
}

static bool magic_ascii_letter(char ch)
{
    const char lower = magic_ascii_lower(ch);
    return lower >= 'a' && lower <= 'z';
}

static bool magic_contains_word_ci(const char *text, const char *word)
{
    for (const char *start = text; *start; ++start) {
        if (start != text && magic_ascii_letter(start[-1]))
            continue;
        size_t i = 0u;
        while (word[i] && magic_ascii_lower(start[i]) == magic_ascii_lower(word[i]))
            ++i;
        if (!word[i] && !magic_ascii_letter(start[i]))
            return true;
    }
    return false;
}

bool inq_world_magic_is_undead_or_demon(const char *npc_id)
{
    static const char *const keywords[] = {
        "skeleton", "kostl", "zombie", "ghoul", "lich", "wraith", "ghost", "duch",
        "vampir", "upir", "demon", "dabel", "devil", "ifrit", "pekel", "peklo"
    };
    if (!npc_id)
        return false;
    for (size_t i = 0; i < sizeof keywords / sizeof keywords[0]; ++i) {
        if (magic_contains_ci(npc_id, keywords[i]))
            return true;
    }
    return magic_contains_word_ci(npc_id, "imp");
}

static bool spell_resisted(struct inq_world *w, struct inq_world_npc *npc, int32_t pen)
{
    int32_t evade = npc->resists[INQ_DMG_MAGIC] / 2 - pen;
    if (evade < 0)
        evade = 0;
    if (evade > 60)
        evade = 60;
    if (inq_world_combat_next_rng(w) % 100u >= (uint64_t)evade)
        return false;
    npc->hostile = true;
    inq_world_push_log(w, "Resisted!");
    return true;
}

static void apply_spell_npc_hit(struct inq_world *w, size_t idx,
                                const struct inq_spell_info *info,
                                const struct magic_attack *atk, int32_t power, int32_t pen)
{
    struct inq_world_npc *npc = &w->npcs[idx];
    if (spell_resisted(w, npc, pen))
        return;

    const bool weaker = npc->level < (int64_t)w->level + power / 6;
    if (info->id == 48u && weaker) {
        npc->hp = npc->max_hp = 1;
        npc->attack_min = npc->attack_max = 1;
        npc->debuff_fear_ticks = 240u;
        npc->hostile = true;
        return;
    }

    bool dealt = false;
    if (atk->four_elements) {
        static const enum inq_damage_type elements[] = {
            INQ_DMG_FIRE, INQ_DMG_POISON, INQ_DMG_LIGHTNING, INQ_DMG_FROST
        };
        for (size_t i = 0; i < sizeof elements / sizeof elements[0]; ++i)
            dealt |= inq_world_combat_apply_npc_damage_typed(w, idx, power / 2, elements[i],
                                                            false);
    } else {
        int32_t dmg = power;
        if (atk->undead_only && !inq_world_magic_is_undead_or_demon(npc->id))
            dmg = clamp_power(power / 4);
        else if (atk->execute && weaker)
            dmg = clamp_power((int64_t)npc->hp + npc->armor + 100);
        const int32_t hp_before = npc->hp;
        dealt = inq_world_combat_apply_npc_damage_typed(w, idx, dmg, info->dmg_type, false);
        if (dealt && atk->drain) {
            const int32_t lost = hp_before - npc->hp;
            if (lost > 0)
                inq_world_combat_restore_vital(&w->hp, w->max_hp, clamp_power(lost / 4));
        }
    }

    if (!dealt || npc->hp <= 0 || npc->dead)
        return;
    switch (atk->affliction) {
    case AFFLICT_BLIND: npc->debuff_blind_ticks = atk->duration; break;
    case AFFLICT_CURSE: npc->debuff_curse_ticks = atk->duration; break;
    case AFFLICT_SLOW: npc->debuff_slow_ticks = atk->duration; break;
    case AFFLICT_FEAR: npc->debuff_fear_ticks = atk->duration; break;
    case AFFLICT_FRENZY: npc->debuff_frenzy_ticks = atk->duration; break;
    case AFFLICT_PARALYZE:
        npc->state_ticks = atk->duration;
        npc->combat_state = INQ_NPC_HIT;
        break;
    case AFFLICT_NONE: break;
    }
    if (atk->dot_ticks > 0) {
        const int32_t dot = clamp_power(power / 3);
        npc->dot_ticks = (uint16_t)(atk->dot_ticks * MAGIC_DOT_INTERVAL);
        npc->dot_dmg = (int16_t)(dot > INT16_MAX ? INT16_MAX : dot);
        npc->dot_type = (uint8_t)info->dmg_type;
    }
}

static void shatter_locks(struct inq_world *w, int32_t x, int32_t y, int32_t radius)
{
    char scope[sizeof w->script_flags[0].scope];
    const int scope_len = snprintf(scope, sizeof scope, "$obj:%s", w->level_name);
    const bool valid_scope = scope_len > 0 && (size_t)scope_len < sizeof scope;
    for (size_t i = 0; i < w->object_count; ++i) {
        struct inq_world_object *obj = &w->objects[i];
        if (!obj->locked || obj->script_locked || obj->lock_difficulty >= 250u ||
            distance_in_range(obj->x, obj->y, x, y, radius) == INT64_MAX)
            continue;
        const size_t flag = valid_scope ? magic_var_index(w, scope, obj->name) : SIZE_MAX;
        if (!inq_world_unlock_object(w, i, obj->kind == INQ_OBJ_DOOR))
            continue;
        if (flag < w->script_flag_count)
            w->script_flags[flag].value = 0;
    }
}

#define BUFF(id, field) [id] = offsetof(struct inq_world, field)
static const size_t spell_buff_offsets[70] = {
    BUFF(11, buff_res_fire_ticks), BUFF(14, buff_reflect_ticks),
    BUFF(30, buff_res_frost_ticks), BUFF(33, buff_protection_ticks),
    BUFF(34, buff_shield_ticks), BUFF(38, buff_spiritual_shield_ticks),
    BUFF(40, buff_bless_ticks), BUFF(41, buff_endurance_ticks),
    BUFF(42, buff_solid_faith_ticks), BUFF(44, buff_res_lightning_ticks),
    BUFF(45, buff_reflect_ticks), BUFF(51, buff_keen_ticks),
    BUFF(52, buff_res_poison_ticks), BUFF(53, buff_stone_skin_ticks),
    BUFF(54, buff_berserk_ticks), BUFF(57, buff_regen_ticks),
    BUFF(60, buff_insight_ticks), BUFF(62, buff_fire_ticks),
    BUFF(64, buff_levitation_ticks), BUFF(65, buff_salvation_ticks),
    BUFF(67, buff_halo_ticks), BUFF(68, buff_archangel_ticks)
};
#undef BUFF

static void dispel_magic(struct inq_world *w, int32_t radius)
{
    for (size_t i = 0; i < sizeof spell_buff_offsets / sizeof spell_buff_offsets[0]; ++i) {
        if (spell_buff_offsets[i])
            *(uint16_t *)((char *)w + spell_buff_offsets[i]) = 0u;
    }
    w->stealth_ticks = 0u;
    w->stealth_active = false;
    const size_t light = magic_var_index(w, "$magic", "light_ticks");
    if (light < w->script_flag_count)
        w->script_flags[light].value = 0;
    for (size_t i = 0; i < w->npc_count; ++i) {
        struct inq_world_npc *npc = &w->npcs[i];
        if (distance_in_range(npc->x, npc->y, w->player_x, w->player_y, radius) == INT64_MAX)
            continue;
        if (npc->hostile && !inq_world_is_party_member(w, i)) {
            npc->buff_armor_ticks = 0u;
            npc->buff_reflect_ticks = 0u;
            continue;
        }
        npc->debuff_blind_ticks = npc->debuff_curse_ticks = npc->debuff_slow_ticks = 0u;
        npc->debuff_fear_ticks = npc->debuff_frenzy_ticks = npc->dot_ticks = 0u;
        npc->dot_dmg = 0;
        npc->dot_type = 0u;
        if (npc->combat_state == INQ_NPC_HIT) {
            npc->state_ticks = 0u;
            npc->combat_state = npc->hostile ? INQ_NPC_CHASE : INQ_NPC_IDLE;
        }
    }
}

static bool return_to_holy_ground(struct inq_world *w)
{
    if (!magic_equal_ci(w->holy_ground_level, w->level_name)) {
        char level[sizeof w->holy_ground_level];
        memcpy(level, w->holy_ground_level, sizeof level);
        return inq_world_change_level(w, level, true, w->holy_ground_x, w->holy_ground_y, 0u, 0u);
    }
    int32_t x = w->holy_ground_x;
    int32_t y = w->holy_ground_y;
    if (w->world_max_x > w->world_min_x) {
        if (x < w->world_min_x)
            x = w->world_min_x;
        else if (x > w->world_max_x)
            x = w->world_max_x;
    }
    if (w->world_max_y > w->world_min_y) {
        if (y < w->world_min_y)
            y = w->world_min_y;
        else if (y > w->world_max_y)
            y = w->world_max_y;
    }
    w->player_x = x;
    w->player_y = y;
    w->player_x_q16 = (int64_t)w->player_x * 65536;
    w->player_y_q16 = (int64_t)w->player_y * 65536;
    w->has_target = w->player_moving = false;
    w->path_count = w->path_index = 0u;
    w->move_dir_x = w->move_dir_y = 0;
    w->pending_kind = INQ_INTERACT_NONE;
    w->pending_index = -1;
    inq_world_update_camera(w, 0u, 0u);
    return true;
}

static bool apply_catalog_utility(struct inq_world *w, const struct inq_spell_info *info,
                                  int32_t x, int32_t y, int32_t power)
{
    const size_t buff_offset = spell_buff_offsets[info->id];
    if (buff_offset)
        *(uint16_t *)((char *)w + buff_offset) = (uint16_t)(power > UINT16_MAX ? UINT16_MAX : power);

    switch (info->id) {
    case 9:
        if (distance_in_range(x, y, w->player_x, w->player_y, MAGIC_REACH) == INT64_MAX) {
            x = w->player_x;
            y = w->player_y;
        }
        return inq_world_summon_ally(w, "skeleton", x, y, 600u) >= 0;
    case 20:
        for (size_t i = 0; i < w->inventory_count; ++i) {
            struct inq_world_inv_item *item = &w->inventory[i];
            if ((item->unidentified || item->unidentified_count > 0u) &&
                !inq_world_set_inv_unidentified(w, i, false))
                return false;
        }
        break;
    case 23:
        return inq_world_script_var_set(w, "$magic", "light_ticks", power);
    case 27:
        w->buff_invis_ticks = 300u;
        break;
    case 35:
        dispel_magic(w, info->radius);
        /* fall through */
    case 32:
        w->debuff_poison_ticks = w->debuff_curse_ticks = w->debuff_slow_ticks = 0u;
        /* fall through */
    case 31:
        w->debuff_disease_ticks = 0u;
        break;
    case 41:
    case 50:
        inq_world_combat_restore_vital(&w->stamina, w->max_stamina, power);
        inq_world_combat_maybe_clear_exhaustion(w);
        break;
    case 43:
        inq_world_combat_restore_vital(&w->hp, w->max_hp, power);
        break;
    case 46:
        return return_to_holy_ground(w);
    case 47:
        if (strlen(w->level_name) >= sizeof w->script_flags[0].name)
            return false;
        memcpy(w->holy_ground_level, w->level_name, sizeof w->holy_ground_level);
        w->holy_ground_x = w->player_x;
        w->holy_ground_y = w->player_y;
        break;
    case 55:
    case 69:
        shatter_locks(w, x, y, info->radius > 0 ? info->radius : 120);
        break;
    case 66: {
        const int64_t limit = 3 * (int64_t)power;
        const int32_t consumed = w->stamina < limit ? w->stamina : (int32_t)limit;
        w->stamina -= consumed;
        if (w->stamina == 0) {
            w->exhausted = true;
            w->run_mode = false;
        }
        inq_world_combat_restore_vital(&w->hp, w->max_hp, clamp_power((int64_t)consumed * 2 / 3));
        break;
    }
    default: break;
    }

    if (info->id == 31u || info->id == 32u || info->id == 43u || info->id == 57u) {
        for (size_t i = 0; i < w->npc_count; ++i) {
            struct inq_world_npc *npc = &w->npcs[i];
            if (npc->dead || npc->hp <= 0 || !inq_world_is_party_member(w, i) ||
                distance_in_range(npc->x, npc->y, w->player_x, w->player_y, 180) == INT64_MAX)
                continue;
            if (info->id == 43u || info->id == 57u)
                inq_world_combat_restore_vital(&npc->hp, npc->max_hp, power);
            if (info->id == 31u || info->id == 32u)
                npc->dot_ticks = 0u;
            if (info->id == 31u || info->id == 32u)
                npc->dot_dmg = 0;
            if (info->id == 32u) {
                npc->debuff_blind_ticks = 0u;
                npc->debuff_curse_ticks = 0u;
                npc->debuff_slow_ticks = 0u;
                npc->debuff_fear_ticks = 0u;
            }
        }
    }
    return true;
}

static void magic_face_target(struct inq_world *w, int32_t target_x, int32_t target_y)
{
    int64_t dx = (int64_t)target_x - w->player_x;
    int64_t dy = (int64_t)target_y - w->player_y;
    if (dx == 0 && dy == 0)
        return;
    uint64_t ax = dx < 0 ? (uint64_t)-dx : (uint64_t)dx;
    uint64_t ay = dy < 0 ? (uint64_t)-dy : (uint64_t)dy;
    if (ay * 1000u <= ax * 414u)
        w->player_dir = dx < 0 ? 0u : 4u;
    else if (ax * 1000u <= ay * 414u)
        w->player_dir = dy < 0 ? 2u : 6u;
    else if (dy < 0)
        w->player_dir = dx < 0 ? 1u : 3u;
    else
        w->player_dir = dx < 0 ? 7u : 5u;
}

bool inq_world_magic_cast_catalog_spell(struct inq_world *w, uint32_t spell_id,
                                        int32_t target_x, int32_t target_y)
{
    if (!w || w->dlg.active || w->hp <= 0 || spell_id >= 70u ||
        spell_id == 17u || spell_id == 49u ||
        !inq_world_magic_spell_catalog_available(w, spell_id))
        return false;
    if ((spell_id == 46u && !w->holy_ground_level[0]) ||
        (spell_id == 66u && w->stamina <= 0))
        return false;

    const struct inq_spell_info *info = &spells[spell_id];
    if ((spell_id == 55u ||
         (info->target_kind == INQ_SPELL_TGT_AOE && info->radius > 0 && spell_id != 47u)) &&
        distance_in_range(target_x, target_y, w->player_x, w->player_y, MAGIC_REACH) == INT64_MAX)
        return false;

    const int32_t power = clamp_power((int64_t)aligned_power(w, info) +
                                      inq_world_magic_school_rank(w, info->school) +
                                      inq_world_insight_skill(w) / 2 +
                                      (w->intel > 0 ? w->intel / 4 : 0));
    const int32_t cost = inq_world_spell_catalog_cost(w, spell_id);
    if (w->mana < cost)
        return false;
    size_t enemy_idx = SIZE_MAX;
    if (info->target_kind == INQ_SPELL_TGT_ENEMY) {
        enemy_idx = aimed_hostile(w, target_x, target_y);
        if (enemy_idx == SIZE_MAX)
            return false;
    }
    w->mana -= cost;

    if (!apply_catalog_utility(w, info, target_x, target_y, power)) {
        w->mana += cost;
        return false;
    }

    const int32_t pen = inq_world_insight_skill(w) / 2 +
                        (w->buff_bless_ticks ? 10 : 0) + (w->buff_insight_ticks ? 10 : 0) +
                        (w->buff_archangel_ticks ? 20 : 0);
    const struct magic_attack *atk = &attacks[spell_id];
    if (info->target_kind == INQ_SPELL_TGT_AOE && info->radius > 0) {
        const int32_t aoe_x = spell_id == 47u ? w->player_x : target_x;
        const int32_t aoe_y = spell_id == 47u ? w->player_y : target_y;
        for (size_t i = 0; i < w->npc_count; ++i) {
            const struct inq_world_npc *npc = &w->npcs[i];
            if (magic_hostile(w, i) &&
                distance_in_range(npc->x, npc->y, aoe_x, aoe_y, info->radius) != INT64_MAX)
                apply_spell_npc_hit(w, i, info, atk, power, pen);
        }
    } else if (info->target_kind == INQ_SPELL_TGT_ENEMY) {
        apply_spell_npc_hit(w, enemy_idx, info, atk, power, pen);
    }

    if (info->forbidden && w->reputation > INT32_MIN)
        --w->reputation;
    if (info->target_kind == INQ_SPELL_TGT_ENEMY || info->target_kind == INQ_SPELL_TGT_AOE ||
        spell_id == 55u)
        inq_world_combat_after_offensive_action(w);
    magic_face_target(w, target_x, target_y);
    inq_world_trigger_player_anim(w,
        (info->target_kind == INQ_SPELL_TGT_ENEMY || info->target_kind == INQ_SPELL_TGT_AOE) ?
        INQ_PANIM_SPELL2 : INQ_PANIM_SPELL1);
    magic_log(w, "Cast", inq_world_spell_catalog_name(w, spell_id));
    inq_world_push_audio_cue(w, INQ_SFX_SPELL_CAST, 0u, info->audio_wav);
    return true;
}

bool inq_world_cast_seal(struct inq_world *w, size_t inv_idx, int32_t target_x, int32_t target_y)
{
    static const struct {
        const char *name;
        enum inq_damage_type damage_type;
        int32_t mana_cost, base_damage, intel_halves, radius;
        const char *audio_wav;
    } seals[] = {
        {"Hazmidar", INQ_DMG_FIRE, 16, 28, 1, 0, "audio/spells/hazmidar.wav"},
        {"Morath", INQ_DMG_FIRE, 24, 44, 2, 56, "audio/spells/morath.wav"},
        {"Goraphiel", INQ_DMG_FIRE, 32, 62, 3, 80, "audio/spells/goraphiel.wav"},
        {"Marchiel", INQ_DMG_LIGHTNING, 18, 30, 1, 0, "audio/spells/marchiel.wav"},
        {"Azriah", INQ_DMG_LIGHTNING, 24, 36, 2, 0, "audio/spells/azriah.wav"},
        {"Mirael", INQ_DMG_LIGHTNING, 34, 32, 2, 140, "audio/spells/mirael.wav"},
        {"Ziraliah", INQ_DMG_FROST, 16, 26, 1, 0, "audio/spells/ziraliah.wav"},
        {"Vidergo", INQ_DMG_FROST, 24, 38, 2, 110, "audio/spells/vidergo.wav"},
        {"Elgaroth", INQ_DMG_FROST, 28, 48, 2, 0, "audio/spells/elgaroth.wav"}
    };

    if (!w || w->dlg.active || w->hp <= 0 || w->seal_cd > 0u ||
        inv_idx >= w->inventory_count)
        return false;

    struct inq_world_inv_item *item = &w->inventory[inv_idx];
    if (item->count == 0u || item->count <= inq_world_inv_unidentified_count(item) ||
        !memchr(item->item_id, '\0', sizeof item->item_id))
        return false;

    const struct inq_item_def *def = w->has_itm_db ? inq_itm_find(&w->itm_db, item->item_id) : NULL;
    int32_t seal_idx;
    if (def) {
        if (def->type != 4u || def->potion_type < 0 || def->potion_type >= 9)
            return false;
        seal_idx = def->potion_type;
    } else {
        const char *id = item->item_id;
        const char prefix[] = "pecet";
        for (size_t i = 0; i < sizeof prefix - 1u; ++i) {
            if (magic_ascii_lower(id[i]) != prefix[i])
                return false;
        }
        if (id[5] < '1' || id[5] > '9' || id[6] != '\0')
            return false;
        seal_idx = id[5] - '1';
    }

    const int32_t cost = inq_world_combat_effective_spell_cost(w, seals[seal_idx].mana_cost);
    if (w->mana < cost)
        return false;

    const int32_t radius = seals[seal_idx].radius;
    const bool around_caster = seal_idx == 5 || seal_idx == 7;
    if (radius > 0 && !around_caster &&
        distance_in_range(target_x, target_y, w->player_x, w->player_y, MAGIC_REACH) == INT64_MAX)
        return false;

    size_t idx = SIZE_MAX;
    if (radius <= 0) {
        idx = aimed_hostile(w, target_x, target_y);
        if (idx == SIZE_MAX)
            return false;
    }

    const int32_t max_ch = def && def->max_durability > 0 ? def->max_durability : 20;
    const int32_t stored_ch = inq_world_script_var_get(w, "$seal_ch", item->item_id);
    const int32_t cur_ch = (stored_ch > 0 && stored_ch <= max_ch) ? stored_ch : max_ch;
    const int32_t ch = cur_ch - 1;
    const int32_t next_ch = ch == 0 && item->count > 1u ? max_ch : ch;
    if ((next_ch != 0 || stored_ch > 0) &&
        !inq_world_script_var_set(w, "$seal_ch", item->item_id, next_ch))
        return false;

    w->mana -= cost;
    w->seal_cd = 15u;
    if (ch == 0 && --item->count == 0u) {
        inq_world_clear_inv_item_meta(w, item->item_id);
        --w->inventory_count;
        memmove(item, item + 1, (w->inventory_count - inv_idx) * sizeof *item);
    }

    const int32_t damage = clamp_power(seals[seal_idx].base_damage +
                                      (int64_t)w->intel * seals[seal_idx].intel_halves / 2);
    const enum inq_damage_type damage_type = seals[seal_idx].damage_type;
    if (radius > 0) {
        const int32_t x = around_caster ? w->player_x : target_x;
        const int32_t y = around_caster ? w->player_y : target_y;
        unsigned hits = 0u;
        for (size_t i = 0; i < w->npc_count; ++i) {
            const struct inq_world_npc *npc = &w->npcs[i];
            if (magic_hostile(w, i) &&
                distance_in_range(npc->x, npc->y, x, y, radius) != INT64_MAX) {
                (void)inq_world_combat_apply_npc_damage_typed(w, i, damage, damage_type, false);
                if (++hits == 4u && seal_idx == 5)
                    break;
            }
        }
    } else {
        size_t hit[3];
        const size_t max_hits = seal_idx == 4 ? 3u : 1u;
        for (size_t n = 0; idx != SIZE_MAX && n < max_hits; ++n) {
            hit[n] = idx;
            const int32_t x = w->npcs[idx].x;
            const int32_t y = w->npcs[idx].y;
            const bool dealt =
                inq_world_combat_apply_npc_damage_typed(w, idx, damage, damage_type, false);
            if (seal_idx == 8 && dealt && magic_hostile(w, idx))
                w->npcs[idx].debuff_slow_ticks = 180u;
            if (n + 1u == max_hits)
                break;

            idx = SIZE_MAX;
            int64_t best = INT64_MAX;
            for (size_t i = 0; i < w->npc_count; ++i) {
                if (i == hit[0] || (n == 1u && i == hit[1]) || !magic_hostile(w, i))
                    continue;
                const struct inq_world_npc *npc = &w->npcs[i];
                const int64_t distance = distance_in_range(npc->x, npc->y, x, y, 160);
                if (distance < best) {
                    idx = i;
                    best = distance;
                }
            }
        }
    }

    inq_world_combat_after_offensive_action(w);
    magic_face_target(w, target_x, target_y);
    inq_world_trigger_player_anim(w, INQ_PANIM_SPELL2);
    magic_log(w, "Cast", seals[seal_idx].name);
    inq_world_push_audio_cue(w, INQ_SFX_SPELL_CAST, 0u, seals[seal_idx].audio_wav);
    return true;
}

#define MAGIC_TIMER(member) offsetof(struct inq_world, member)
static const size_t magic_timers[] = {
    MAGIC_TIMER(buff_endurance_ticks), MAGIC_TIMER(buff_solid_faith_ticks),
    MAGIC_TIMER(buff_protection_ticks), MAGIC_TIMER(buff_spiritual_shield_ticks),
    MAGIC_TIMER(buff_res_fire_ticks), MAGIC_TIMER(buff_res_frost_ticks),
    MAGIC_TIMER(buff_res_lightning_ticks), MAGIC_TIMER(buff_res_poison_ticks),
    MAGIC_TIMER(buff_reflect_ticks), MAGIC_TIMER(buff_insight_ticks),
    MAGIC_TIMER(buff_levitation_ticks), MAGIC_TIMER(buff_salvation_ticks),
    MAGIC_TIMER(buff_halo_ticks), MAGIC_TIMER(buff_archangel_ticks),
    MAGIC_TIMER(buff_keen_ticks), MAGIC_TIMER(buff_stone_skin_ticks),
    MAGIC_TIMER(buff_berserk_ticks), MAGIC_TIMER(buff_regen_ticks),
    MAGIC_TIMER(debuff_poison_ticks), MAGIC_TIMER(debuff_disease_ticks),
    MAGIC_TIMER(debuff_curse_ticks), MAGIC_TIMER(debuff_slow_ticks),
    MAGIC_TIMER(seal_cd)
};
#undef MAGIC_TIMER

void inq_world_magic_tick(struct inq_world *w)
{
    if (!w)
        return;

    if (w->tick > 0u && w->tick % 30u == 0u && w->hp > 0) {
        if (w->buff_endurance_ticks > 0u) {
            inq_world_combat_restore_vital(&w->stamina, w->max_stamina, 2);
            inq_world_combat_maybe_clear_exhaustion(w);
        }
        if (w->buff_regen_ticks > 0u) {
            inq_world_combat_restore_vital(&w->hp, w->max_hp, 3);
            inq_world_combat_restore_vital(&w->stamina, w->max_stamina, 2);
            inq_world_combat_maybe_clear_exhaustion(w);
        }
        if (w->buff_halo_ticks > 0u) {
            const int32_t damage = 4 + (int32_t)(w->level / 3u);
            for (size_t i = 0; i < w->npc_count; ++i) {
                if (magic_hostile(w, i) &&
                    distance_in_range(w->npcs[i].x, w->npcs[i].y,
                                      w->player_x, w->player_y, 96) != INT64_MAX)
                    (void)inq_world_combat_apply_npc_damage_typed(
                        w, i, damage, INQ_DMG_MAGIC, false);
            }
        }
        if (w->debuff_poison_ticks > 0u)
            (void)inq_world_combat_damage_player(w, 4, INQ_DMG_POISON, false, 0u);
        if (w->debuff_disease_ticks > 0u && w->hp > 0)
            (void)inq_world_combat_damage_player(w, 3, INQ_DMG_POISON, false, 1u);
    }

    for (size_t i = 0; i < sizeof magic_timers / sizeof magic_timers[0]; ++i) {
        uint16_t *timer = (uint16_t *)((unsigned char *)w + magic_timers[i]);
        if (*timer > 0u)
            --*timer;
    }

    const size_t light = magic_var_index(w, "$magic", "light_ticks");
    if (light < w->script_flag_count && w->script_flags[light].value > 0)
        --w->script_flags[light].value;
}

bool inq_world_magic_state_dirty(const struct inq_world *w)
{
    return w && (w->spellbook_tab != 0u || w->selected_catalog_spell != 0u ||
                 w->seal_cd != 0u || inq_world_magic_buff_mask(w) != 0u ||
                 w->holy_ground_level[0] != '\0');
}

uint32_t inq_world_magic_buff_mask(const struct inq_world *w)
{
    if (!w)
        return 0u;

    uint32_t mask = 0u;
    for (size_t i = 0; i < sizeof magic_timers / sizeof magic_timers[0]; ++i) {
        const uint16_t *timer = (const uint16_t *)((const unsigned char *)w + magic_timers[i]);
        if (*timer != 0u)
            mask |= UINT32_C(1) << i;
    }
    return mask;
}
