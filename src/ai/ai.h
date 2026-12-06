/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef INQ_AI_H
#define INQ_AI_H

#include <stdbool.h>
#include <stdint.h>

const char *inq_ai_name(void);
unsigned int inq_ai_api_version(void);

enum inq_ai_action {
    INQ_AI_ACT_NONE = 0,
    INQ_AI_ACT_FLEE,
    INQ_AI_ACT_DRINK_POTION,
    INQ_AI_ACT_CAST_SELF,
    INQ_AI_ACT_CAST_OFFENSIVE,
    INQ_AI_ACT_MELEE_OR_CHASE
};

enum inq_ai_spell_role {
    INQ_AI_SPELL_NONE = 0,
    INQ_AI_SPELL_OFFENSIVE,
    INQ_AI_SPELL_HEAL,
    INQ_AI_SPELL_SELF_BUFF,
    INQ_AI_SPELL_SUMMON
};

struct inq_ai_npc_view {
    int32_t hp, max_hp, level, vis_range;
    uint32_t ai_flags;
    uint64_t spell_flags_lo;
    uint16_t spell_flags_hi, vis_speed_pct, spell_cd, potion_cd;
    uint8_t arch_type, cowardice;
    bool slowed, has_heal_potion, has_buff_active, has_target, target_los;
    bool is_companion, ally_needs_heal, summon_room;
    int64_t target_dist_sq;
};

struct inq_ai_decision {
    enum inq_ai_action action;
    int32_t spell_id;
    int32_t move_speed;
};

/* Return the AI role for a spell ID. */
enum inq_ai_spell_role inq_ai_classify_spell(uint32_t spell_id);

/* Select an enabled spell with the requested role. */
int32_t inq_ai_pick_spell(uint64_t flags_lo, uint16_t flags_hi, enum inq_ai_spell_role role);

/* Scale base movement speed by the visibility speed percentage and slow status. */
int32_t inq_ai_scaled_speed(int32_t base_speed, uint16_t vis_speed_pct, bool slowed);

/* Determine whether current health and cowardice warrant fleeing. */
bool inq_ai_should_flee(int32_t hp, int32_t max_hp, uint8_t cowardice);

/* Determine whether the NPC should call for help given its flags and alert state. */
bool inq_ai_should_call_help(uint32_t ai_flags, bool already_alerted);

/* Choose an action deterministically from the NPC view. */
struct inq_ai_decision inq_ai_decide(const struct inq_ai_npc_view *view);

#endif
