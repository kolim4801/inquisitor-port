/* SPDX-License-Identifier: GPL-3.0-or-later */

#include <stdio.h>
#include <string.h>

#include "core/core.h"
#include "platform/platform.h"
#include "input/input.h"
#include "vfs/vfs.h"
#include "fmt/fmt.h"
#include "text/text.h"
#include "sim/sim.h"
#include "ai/ai.h"
#include "render/render.h"
#include "ui/ui.h"
#include "audio/audio.h"
#include "video/video.h"
#include "endgame/endgame.h"

#define CHECK(cond)                                     \
    do {                                                \
        if (!(cond)) {                                  \
            fprintf(stderr, "%s:%d: check failed: %s\n", \
                    __FILE__, __LINE__, #cond);          \
            return 1;                                   \
        }                                               \
    } while (0)

#define CHECK_COMPONENT_VER(component, ver)                             \
    do {                                                                \
        const char *name = inq_##component##_name();                     \
        CHECK(name != NULL && strcmp(name, #component) == 0);           \
        CHECK(inq_##component##_api_version() == (ver));                 \
    } while (0)

#define CHECK_COMPONENT(component) CHECK_COMPONENT_VER(component, 1u)

static int check_ai(void)
{
    CHECK(inq_ai_classify_spell(43u) == INQ_AI_SPELL_HEAL);
    CHECK(inq_ai_classify_spell(57u) == INQ_AI_SPELL_HEAL);
    CHECK(inq_ai_classify_spell(9u) == INQ_AI_SPELL_SUMMON);
    CHECK(inq_ai_classify_spell(17u) == INQ_AI_SPELL_SUMMON);
    CHECK(inq_ai_classify_spell(49u) == INQ_AI_SPELL_SUMMON);
    CHECK(inq_ai_classify_spell(20u) == INQ_AI_SPELL_NONE);
    CHECK(inq_ai_classify_spell(46u) == INQ_AI_SPELL_NONE);
    CHECK(inq_ai_classify_spell(55u) == INQ_AI_SPELL_NONE);
    CHECK(inq_ai_classify_spell(70u) == INQ_AI_SPELL_NONE);
    CHECK(inq_ai_classify_spell(14u) == INQ_AI_SPELL_SELF_BUFF);
    CHECK(inq_ai_classify_spell(45u) == INQ_AI_SPELL_SELF_BUFF);
    CHECK(inq_ai_classify_spell(53u) == INQ_AI_SPELL_SELF_BUFF);
    CHECK(inq_ai_classify_spell(6u) == INQ_AI_SPELL_OFFENSIVE);
    CHECK(inq_ai_classify_spell(18u) == INQ_AI_SPELL_OFFENSIVE);
    CHECK(inq_ai_classify_spell(69u) == INQ_AI_SPELL_OFFENSIVE);

    const uint64_t offensive = UINT64_C(1) << 6;
    const uint64_t summon = UINT64_C(1) << 9;
    const uint64_t heal = UINT64_C(1) << 43;
    const uint64_t buff = UINT64_C(1) << 45;
    CHECK(inq_ai_pick_spell(offensive | heal, 0u, INQ_AI_SPELL_HEAL) == 43);
    CHECK(inq_ai_pick_spell(UINT64_C(1), 0u, INQ_AI_SPELL_OFFENSIVE) == 0);
    CHECK(inq_ai_pick_spell(UINT64_C(1) << 63, 0u, INQ_AI_SPELL_OFFENSIVE) == 63);
    CHECK(inq_ai_pick_spell(0u, 1u, INQ_AI_SPELL_SELF_BUFF) == 64);
    CHECK(inq_ai_pick_spell(heal, 1u << 5, INQ_AI_SPELL_OFFENSIVE) == 69);
    CHECK(inq_ai_pick_spell(heal, 1u << 5, INQ_AI_SPELL_SUMMON) == -1);

    CHECK(inq_ai_scaled_speed(0, 100u, false) == 0);
    CHECK(inq_ai_scaled_speed(-1, 150u, true) == 0);
    CHECK(inq_ai_scaled_speed(10, 150u, true) == 1);
    CHECK(inq_ai_scaled_speed(10, 0u, false) == 10);
    CHECK(inq_ai_scaled_speed(10, 49u, false) == 5);
    CHECK(inq_ai_scaled_speed(10, 250u, false) == 20);
    CHECK(inq_ai_scaled_speed(10, 150u, false) == 15);

    CHECK(inq_ai_should_flee(6, 20, 35u));
    CHECK(inq_ai_should_flee(7, 20, 35u));
    CHECK(!inq_ai_should_flee(8, 20, 35u));
    CHECK(!inq_ai_should_flee(1, 20, 0u));
    CHECK(!inq_ai_should_flee(0, 20, 35u));
    CHECK(!inq_ai_should_flee(-1, 20, 35u));
    CHECK(inq_ai_should_call_help(0x04u, false));
    CHECK(!inq_ai_should_call_help(0x04u, true));
    CHECK(!inq_ai_should_call_help(0x02u, false));

    CHECK(inq_ai_decide(NULL).action == INQ_AI_ACT_NONE);

    struct inq_ai_npc_view view = {
        .hp = 100,
        .max_hp = 100,
        .spell_flags_lo = heal | buff | offensive,
        .has_target = true,
        .target_los = true,
        .is_companion = true,
        .ally_needs_heal = true,
        .target_dist_sq = INT64_C(280) * 280,
    };
    struct inq_ai_decision decision = inq_ai_decide(&view);
    CHECK(decision.action == INQ_AI_ACT_CAST_SELF && decision.spell_id == 43);

    view.ally_needs_heal = false;
    decision = inq_ai_decide(&view);
    CHECK(decision.action == INQ_AI_ACT_CAST_SELF && decision.spell_id == 45);

    view.has_buff_active = true;
    decision = inq_ai_decide(&view);
    CHECK(decision.action == INQ_AI_ACT_CAST_OFFENSIVE && decision.spell_id == 6);

    view.is_companion = false;
    view.has_heal_potion = true;
    view.cowardice = 65u;
    view.hp = 35;
    CHECK(inq_ai_decide(&view).action == INQ_AI_ACT_DRINK_POTION);
    view.hp = 36;
    decision = inq_ai_decide(&view);
    CHECK(decision.action == INQ_AI_ACT_CAST_SELF && decision.spell_id == 43);

    view.has_heal_potion = false;
    view.hp = 60;
    decision = inq_ai_decide(&view);
    CHECK(decision.action == INQ_AI_ACT_CAST_SELF && decision.spell_id == 43);

    view.hp = 61;
    decision = inq_ai_decide(&view);
    CHECK(decision.action == INQ_AI_ACT_FLEE && decision.move_speed <= 2);
    view.has_target = false;
    CHECK(inq_ai_decide(&view).action != INQ_AI_ACT_FLEE);
    view.has_target = true;

    view.hp = view.max_hp;
    view.spell_flags_lo |= summon;
    view.has_buff_active = false;
    view.summon_room = true;
    decision = inq_ai_decide(&view);
    CHECK(decision.action == INQ_AI_ACT_CAST_SELF && decision.spell_id == 45);

    view.has_buff_active = true;
    decision = inq_ai_decide(&view);
    CHECK(decision.action == INQ_AI_ACT_CAST_OFFENSIVE && decision.spell_id == 9);

    view.summon_room = false;
    decision = inq_ai_decide(&view);
    CHECK(decision.action == INQ_AI_ACT_CAST_OFFENSIVE && decision.spell_id == 6);

    view.spell_flags_lo &= ~offensive;
    CHECK(inq_ai_decide(&view).action == INQ_AI_ACT_MELEE_OR_CHASE);
    return 0;
}

int main(void)
{
    CHECK_COMPONENT(core);
    CHECK_COMPONENT(platform);
    CHECK_COMPONENT_VER(input, 2u);
    CHECK_COMPONENT(vfs);
    CHECK_COMPONENT(fmt);
    CHECK_COMPONENT(text);
    CHECK_COMPONENT_VER(sim, 2u);
    CHECK_COMPONENT(ai);
    CHECK_COMPONENT(render);
    CHECK_COMPONENT(ui);
    CHECK_COMPONENT(audio);
    CHECK_COMPONENT(video);
    CHECK_COMPONENT(endgame);
    if (check_ai() != 0)
        return 1;
    return 0;
}
