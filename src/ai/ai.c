/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ai.h"

const char *inq_ai_name(void)
{
    return "ai";
}

unsigned int inq_ai_api_version(void)
{
    return 1u;
}

enum inq_ai_spell_role inq_ai_classify_spell(uint32_t spell_id)
{
    if (spell_id >= 70u)
        return INQ_AI_SPELL_NONE;

    switch (spell_id) {
    case 31: case 32: case 43: case 57: case 66:
        return INQ_AI_SPELL_HEAL;
    case 9: case 17: case 49:
        return INQ_AI_SPELL_SUMMON;
    case 20: case 46: case 55:
        return INQ_AI_SPELL_NONE;
    case 11: case 14: case 23: case 27: case 30: case 33:
    case 34: case 38: case 40: case 41: case 42: case 44:
    case 45: case 50: case 51: case 52: case 53: case 54:
    case 60: case 62: case 64: case 65: case 67: case 68:
        return INQ_AI_SPELL_SELF_BUFF;
    default:
        return INQ_AI_SPELL_OFFENSIVE;
    }
}

static int32_t pick_spell_rotated(uint64_t flags_lo, uint16_t flags_hi,
                                  enum inq_ai_spell_role role, uint64_t rotation)
{
    if ((flags_lo | flags_hi) == 0u)
        return -1;
    uint32_t count = 0u;
    for (uint32_t id = 0u; id < 70u; ++id) {
        bool enabled = id < 64u ? ((flags_lo >> id) & UINT64_C(1))
                                : ((flags_hi >> (id - 64u)) & 1u);
        if (enabled && inq_ai_classify_spell(id) == role)
            ++count;
    }
    if (count == 0u)
        return -1;

    uint32_t selected = (uint32_t)(rotation % count);
    for (uint32_t id = 0u; id < 70u; ++id) {
        bool enabled = id < 64u ? ((flags_lo >> id) & UINT64_C(1))
                                : ((flags_hi >> (id - 64u)) & 1u);
        if (!enabled || inq_ai_classify_spell(id) != role)
            continue;
        if (selected == 0u)
            return (int32_t)id;
        --selected;
    }
    return -1;
}

int32_t inq_ai_pick_spell(uint64_t flags_lo, uint16_t flags_hi, enum inq_ai_spell_role role)
{
    return pick_spell_rotated(flags_lo, flags_hi, role, 0u);
}

int32_t inq_ai_scaled_speed(int32_t base_speed, uint16_t vis_speed_pct, bool slowed)
{
    if (base_speed <= 0)
        return 0;
    if (slowed)
        return 1;

    uint16_t pct = vis_speed_pct == 0u ? 100u : vis_speed_pct;
    if (pct < 50u)
        pct = 50u;
    if (pct > 200u)
        pct = 200u;

    int64_t speed = ((int64_t)base_speed * pct + 50) / 100;
    if (speed > INT32_MAX)
        return INT32_MAX;
    return speed < 1 ? 1 : (int32_t)speed;
}

static bool hp_at_or_below(int32_t hp, int32_t max_hp, uint8_t pct)
{
    return max_hp > 0 && hp > 0 && (int64_t)hp * 100 <= (int64_t)max_hp * pct;
}

bool inq_ai_should_flee(int32_t hp, int32_t max_hp, uint8_t cowardice)
{
    return cowardice > 0u && hp_at_or_below(hp, max_hp, cowardice);
}

bool inq_ai_should_call_help(uint32_t ai_flags, bool already_alerted)
{
    return (ai_flags & UINT32_C(0x04)) != 0u && !already_alerted;
}

static int32_t pick_npc_spell(const struct inq_ai_npc_view *view, enum inq_ai_spell_role role)
{
    return pick_spell_rotated(view->spell_flags_lo, view->spell_flags_hi, role,
                              (uint64_t)(uint32_t)view->hp ^ (uint64_t)view->target_dist_sq);
}

struct inq_ai_decision inq_ai_decide(const struct inq_ai_npc_view *view)
{
    if (!view)
        return (struct inq_ai_decision){INQ_AI_ACT_NONE, -1, 0};

    int32_t base = view->is_companion ? 4 : 3;
    int32_t speed = inq_ai_scaled_speed(base, view->vis_speed_pct, view->slowed);
    const int64_t cast_range_sq = INT64_C(280) * 280;
    bool in_cast_range = view->has_target && view->target_los &&
                         view->target_dist_sq >= 0 && view->target_dist_sq <= cast_range_sq;

    if (!view->is_companion && view->has_heal_potion && view->potion_cd == 0u &&
        hp_at_or_below(view->hp, view->max_hp, 35u))
        return (struct inq_ai_decision){INQ_AI_ACT_DRINK_POTION, -1, speed};

    if (view->spell_cd == 0u &&
        (view->is_companion ? view->ally_needs_heal
                            : hp_at_or_below(view->hp, view->max_hp, 60u))) {
        int32_t sp = pick_npc_spell(view, INQ_AI_SPELL_HEAL);
        if (sp >= 0)
            return (struct inq_ai_decision){INQ_AI_ACT_CAST_SELF, sp, speed};
    }

    if (!view->is_companion && view->has_target &&
        inq_ai_should_flee(view->hp, view->max_hp, view->cowardice))
        return (struct inq_ai_decision){INQ_AI_ACT_FLEE, -1, speed > 2 ? 2 : speed};

    if (view->has_target && view->spell_cd == 0u && view->target_los) {
        if (!view->has_buff_active) {
            int32_t sp = pick_npc_spell(view, INQ_AI_SPELL_SELF_BUFF);
            if (sp >= 0)
                return (struct inq_ai_decision){INQ_AI_ACT_CAST_SELF, sp, speed};
        }
        if (in_cast_range) {
            if (!view->is_companion && view->summon_room) {
                int32_t sp = pick_npc_spell(view, INQ_AI_SPELL_SUMMON);
                if (sp >= 0)
                    return (struct inq_ai_decision){INQ_AI_ACT_CAST_OFFENSIVE, sp, speed};
            }
            int32_t sp = pick_npc_spell(view, INQ_AI_SPELL_OFFENSIVE);
            if (sp >= 0)
                return (struct inq_ai_decision){INQ_AI_ACT_CAST_OFFENSIVE, sp, speed};
        }
    }

    return (struct inq_ai_decision){INQ_AI_ACT_MELEE_OR_CHASE, -1, speed};
}
