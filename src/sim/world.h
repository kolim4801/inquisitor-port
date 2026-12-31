/* SPDX-License-Identifier: GPL-3.0-or-later */

#ifndef INQ_SIM_WORLD_H
#define INQ_SIM_WORLD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "fmt/fmt_anim2.h"
#include "fmt/fmt_dlg.h"
#include "fmt/fmt_img.h"
#include "fmt/fmt_itm.h"
#include "fmt/fmt_map.h"
#include "fmt/fmt_mps.h"
#include "text/text.h"

#define INQ_WORLD_LOG_MAX 16u
#define INQ_WORLD_LOG_LINE_MAX 160u
#define INQ_WORLD_MAX_NPCS 256u
#define INQ_WORLD_MAX_CHRS 96u
#define INQ_WORLD_MAX_INVENTORY 64u
#define INQ_WORLD_MAX_LP2_LAYERS 4u
#define INQ_LP2_REF_COUNT 7u
#define INQ_LP2_EXTRA_LAYERS 5u
#define INQ_WORLD_DIM_CACHE_SIZE 256u
#define INQ_WORLD_PATH_MAX 256u

struct inq_input_cmd;
struct inq_vfs;

enum { INQ_WORLD_MAX_HUD_OFFSETS = 128 };
enum { INQ_WORLD_PALADIN_SPELLS = 9u, INQ_WORLD_MAX_PROJS = 16u };
enum { INQ_PLAYER_SPRITE_LRU_CAP = 64u };
enum inq_player_class {
    INQ_CLASS_PALADIN = 0,
    INQ_CLASS_PRIEST  = 1,
    INQ_CLASS_THIEF   = 2,
    INQ_CLASS_COUNT   = 3
};
enum { INQ_WORLD_CLASS_SPELLS = INQ_WORLD_PALADIN_SPELLS };

enum inq_player_anim_mode {
    INQ_PANIM_IDLE = 0,        /* rk=0 G10 */
    INQ_PANIM_WALK_START,      /* rk=0 G0 */
    INQ_PANIM_WALK_A,          /* rk=0 G1 */
    INQ_PANIM_WALK_B,          /* rk=0 G2 */
    INQ_PANIM_WALK_STOP_A,     /* rk=0 G3 */
    INQ_PANIM_WALK_STOP_B,     /* rk=0 G4 */
    INQ_PANIM_FIGHT_DRAW,      /* rk=1 G5 */
    INQ_PANIM_FIGHT_IDLE,      /* rk=1 G11 */
    INQ_PANIM_ATTACK1,         /* rk=2 G6 */
    INQ_PANIM_ATTACK2,         /* rk=3 G7 */
    INQ_PANIM_LATTACK,         /* rk=4 G6 */
    INQ_PANIM_SPELL1,          /* rk=5 G6 */
    INQ_PANIM_SPELL2,          /* rk=6 G7 */
    INQ_PANIM_HIT,             /* rk=1 G8 */
    INQ_PANIM_DEATH            /* rk=1 G9 */
};

struct inq_world_create_opts {
    const char *level_name;
    enum inq_player_class player_class;
    uint8_t portrait_index; /* 0..3 */
    uint8_t difficulty;     /* 0=Easy, 1=Normal, 2=Hard */
    const char *player_name;
    bool has_custom_stats;
    int32_t str, dex, con, intel, cha; /* 5th base attribute (BaseAttrib_5: Speed) */
    bool has_spawn_override;
    int32_t spawn_x, spawn_y;
    enum inq_lang lang;
    uint8_t magic_school_mask; /* Bits 0..5: INQ_MAGIC_DIVINE..INQ_MAGIC_PAGAN. 0 keeps defaults. */
};

enum { INQ_WORLD_AUDIO_QUEUE_MAX = 32u };

enum inq_world_sfx_event {
    INQ_SFX_NONE = 0,
    INQ_SFX_STEP,
    INQ_SFX_MELEE_SWING,
    INQ_SFX_MELEE_HIT,
    INQ_SFX_PLAYER_HURT,
    INQ_SFX_PLAYER_DEATH,
    INQ_SFX_NPC_DEATH,
    INQ_SFX_SPELL_CAST,
    INQ_SFX_ITEM_PICKUP,
    INQ_SFX_GOLD_GAIN,
    INQ_SFX_EQUIP,
    INQ_SFX_POTION,
    INQ_SFX_QUEST_NEW,
    INQ_SFX_QUEST_DONE,
    INQ_SFX_LEVEL_UP,
    INQ_SFX_STAT_SPEND,
    INQ_SFX_DOOR_OPEN,
    INQ_SFX_DOOR_CLOSE,
    INQ_SFX_CONTAINER_OPEN,
    INQ_SFX_DIALOG_CLICK,
    INQ_SFX_SCRIPT_SOUND,
    INQ_SFX_NPC_ALERT
};

struct inq_world_audio_cue {
    enum inq_world_sfx_event kind;
    uint32_t param;
    char name[64];
};

struct inq_world_hud_offset { int32_t x, y; };

enum inq_world_obj_kind {
    INQ_OBJ_OTHER = 0,
    INQ_OBJ_PORTAL,
    INQ_OBJ_WORLDMAP,
    INQ_OBJ_DOOR,
    INQ_OBJ_CONTAINER,
    INQ_OBJ_SCRIPT,
    INQ_OBJ_DIALOGUE,
    INQ_OBJ_HAZARD
};

enum inq_muc_device {
    INQ_MUC_NONE = 0,
    INQ_MUC_KLADA_MALE = 1,
    INQ_MUC_KLADA_FEMALE = 2,
    INQ_MUC_STUL_MALE = 3,
    INQ_MUC_STUL_FEMALE = 4,
    INQ_MUC_SKRIPEC_MALE = 5,
    INQ_MUC_SKRIPEC_FEMALE = 6,
    INQ_MUC_PANNA_MALE = 7,
    INQ_MUC_PANNA_FEMALE = 8,
    INQ_MUC_PYRE_MALE = 9,
    INQ_MUC_PYRE_FEMALE = 10
};

enum inq_world_interact_kind {
    INQ_INTERACT_NONE = 0,
    INQ_INTERACT_NPC,
    INQ_INTERACT_OBJECT,
    INQ_INTERACT_ITEM
};

enum inq_world_ui_action {
    INQ_WORLD_UI_NONE = 0,
    INQ_WORLD_UI_INVENTORY,
    INQ_WORLD_UI_JOURNAL,
    INQ_WORLD_UI_MAP,
    INQ_WORLD_UI_CHARACTER,
    INQ_WORLD_UI_SPELLS,
    INQ_WORLD_UI_DIALOGUE,
    INQ_WORLD_UI_TRADE,
    INQ_WORLD_UI_PLAY_MOVIE,
    INQ_WORLD_UI_QUIT_GAME,
    INQ_WORLD_UI_CONTAINER,
    INQ_WORLD_UI_BOOK
};

struct inq_world_travel_target {
    char level_name[64];
    char loading_screen[64];
    int32_t travel_x;
    int32_t travel_y;
    uint8_t act;
    bool start_visible;
    bool unlocked;
};

enum inq_equip_slot {
    INQ_EQUIP_ARMOR = 0,
    INQ_EQUIP_WEAPON,
    INQ_EQUIP_SHIELD,
    INQ_EQUIP_HELM,
    INQ_EQUIP_BOOTS,
    INQ_EQUIP_GLOVES,
    INQ_EQUIP_AMULET,
    INQ_EQUIP_RING,
    INQ_EQUIP_BELT,
    INQ_EQUIP_RING2,
    INQ_EQUIP_COUNT
};

enum inq_npc_state {
    INQ_NPC_IDLE = 0,
    INQ_NPC_PATROL,
    INQ_NPC_CHASE,
    INQ_NPC_ATTACK,
    INQ_NPC_HIT,
    INQ_NPC_DEAD
};

struct inq_world_lp2_layer {
    uint8_t *raw;
    size_t raw_len;
    struct inq_lp2 lp2;
    bool loaded;
};

struct inq_world_lp2_action {
    bool attempted;
    bool loaded;
    struct inq_world_lp2_layer layers[INQ_WORLD_MAX_LP2_LAYERS + INQ_LP2_EXTRA_LAYERS];
};

struct inq_world_chr_entry {
    char name[64];
    struct inq_chr chr;
    bool loaded;
};

enum { INQ_WORLD_NPC_MAX_SHOP_ITEMS = 32u, INQ_WORLD_TRADE_MAX_STOCK = 32u };

enum {
    INQ_WORLD_MAX_SUMMONS = 4u,
    INQ_WORLD_COMPANION_MAP_INDEX_BASE = 60000u,
    INQ_WORLD_SUMMON_MAP_INDEX_BASE = 61000u
};

enum inq_party_stance {
    INQ_PARTY_STANCE_CHARGE = 0,
    INQ_PARTY_STANCE_HOLD_WEAPONS = 1,
    INQ_PARTY_STANCE_STAY_HERE = 2,
    INQ_PARTY_STANCE_ATTACK_TARGET = 3,
    INQ_PARTY_STANCE_HELP_ME = 4
};

enum inq_damage_type {
    INQ_DMG_PHYSICAL = 0,
    INQ_DMG_FIRE = 1,
    INQ_DMG_FROST = 2,
    INQ_DMG_LIGHTNING = 3,
    INQ_DMG_POISON = 4,
    INQ_DMG_MAGIC = 5,
    INQ_DMG_TYPE_COUNT = 6
};

enum inq_combat_stance {
    INQ_COMBAT_STANCE_BALANCED = 0,
    INQ_COMBAT_STANCE_AGGRESSIVE = 1,
    INQ_COMBAT_STANCE_DEFENSIVE = 2
};

enum inq_magic_school {
    INQ_MAGIC_DIVINE = 0,
    INQ_MAGIC_TRUE_FAITH = 1,
    INQ_MAGIC_MIRACLES = 2,
    INQ_MAGIC_INQUISITORIAL = 3,
    INQ_MAGIC_HERETICAL = 4,
    INQ_MAGIC_PAGAN = 5,
    INQ_MAGIC_INFERNAL = 6,
    INQ_MAGIC_SCHOOL_COUNT = 7
};

enum inq_spell_target_kind {
    INQ_SPELL_TGT_SELF = 0,
    INQ_SPELL_TGT_ENEMY = 1,
    INQ_SPELL_TGT_AOE = 2,
    INQ_SPELL_TGT_OBJECT = 3,
    INQ_SPELL_TGT_ALLY_OR_SUMMON = 4
};

struct inq_spell_info {
    uint32_t id;
    enum inq_magic_school school;
    uint8_t tier;
    enum inq_spell_target_kind target_kind;
    enum inq_damage_type dmg_type;
    int32_t mana_cost;
    int32_t base_power;
    int32_t radius;
    bool forbidden;
    const char *name;
    const char *desc;
    const char *audio_wav;
};

struct inq_world_npc {
    int32_t x;
    int32_t y;
    int32_t home_x, home_y;
    uint8_t dir;
    uint32_t anim_tick;
    char id[41];
    int32_t chr_index;
    int64_t x_q16, y_q16;
    bool moving;
    size_t wp_index;
    uint32_t wait_ticks;
    size_t map_index;
    char vis_name[64];
    char dialogue[41];
    uint32_t ai_flags;
    int32_t level;
    int32_t alignment, hp, max_hp, attack_min, attack_max, armor;
    int32_t exp_gain, min_money, max_money, vis_range;
    uint16_t state_ticks, attack_cd;
    uint8_t combat_state;
    bool hostile, dead;
    bool auto_talk_done;
    uint8_t eternal_affix_mask; /* Runtime only. */
    /* Runtime-only presentation state. */
    char sfx_hit[64];
    char sfx_death[64];
    uint32_t shop_type_mask;
    uint8_t skill_smith;
    uint8_t skill_identify;
    uint8_t skill_perception;
    int32_t vis_angle;
    char shop_items[INQ_WORLD_NPC_MAX_SHOP_ITEMS][51];
    size_t shop_item_count;
    bool is_summon;
    bool is_synthetic;
    uint16_t summon_ticks;
    uint16_t potion_cd;
    int32_t stay_x;
    int32_t stay_y;
    bool has_stay_anchor;
    int16_t resists[INQ_DMG_TYPE_COUNT];
    uint8_t skill_melee, skill_armor, skill_defense;
    int32_t npc_dex, npc_spd, weapon_accuracy;
    uint8_t attack_dmg_type;
    uint16_t debuff_blind_ticks, debuff_curse_ticks, debuff_slow_ticks;
    uint16_t debuff_fear_ticks, debuff_frenzy_ticks, dot_ticks;
    int16_t dot_dmg;
    uint8_t dot_type;
    uint64_t spell_flags_lo;
    uint16_t spell_flags_hi;
    int32_t npc_intel;
    int32_t hear_range;
    uint16_t vis_speed_pct;
    uint8_t arch_type;
    uint8_t cowardice;
    uint16_t spell_cd;
    uint16_t buff_armor_ticks;
    uint16_t buff_reflect_ticks;
    bool alerted;
    char sfx_call_help[64];
    char sfx_enemy_seen[64];
    size_t nav_poly;
};

struct inq_world_projectile {
    bool active;
    char proj_name[48];
    uint8_t spell_slot, dir;
    int32_t x, y, vx, vy, target_x, target_y, damage, aoe_radius;
    int64_t x_q16, y_q16, vx_q16, vy_q16;
    uint32_t dist_traveled, max_range;
    uint64_t dist_traveled_q16;
    uint16_t anim_tick;
    bool impacted;
    uint16_t impact_ticks;
};

struct inq_world_object {
    enum inq_world_obj_kind kind;
    int32_t x, y, interact_x, interact_y;
    char name[46];
    char dst_level[46];
    int32_t dst_x, dst_y;
    bool opened, locked, looted, triggered;
    bool trapped;
    bool has_mps_polys;
    size_t map_index;
    uint32_t lock_f4;
    uint8_t lock_difficulty;
    uint16_t key_id;
    bool script_locked;
    int32_t trap_id;
    uint8_t trap_difficulty;
    int32_t trap_damage;
    uint32_t trap_kind;
    bool trap_alarm;
    uint32_t search_radius_x;
    uint32_t search_radius_y;
    char dlg_id[48];
    char script_tag[32];
    uint8_t muc_device;
    char target_name[64];
    bool is_switch;
    bool is_falling_bridge;
};

struct inq_world_item {
    int32_t x, y;
    uint32_t kind;
    uint8_t count;
    bool collected;
    char item_id[51];
    char vis_name[64];
    size_t map_index;
};

struct inq_world_floor_trap {
    int32_t x1, y1, x2, y2;
    uint32_t kind, flags;
    bool triggered, detected;
    size_t map_index;
};

struct inq_world_muc_timer { char level[64]; uint32_t ticks; uint8_t device; };

struct inq_world_level_delta {
    char level_name[64];
    uint8_t kind; /* 0=item, 1=door, 2=container, 3=script_obj, 4=dead_npc */
    size_t map_index;
    uint8_t val;
};

struct inq_world_script_var {
    char scope[48];
    char name[48];
    int32_t value;
};

struct inq_world_inv_item {
    char item_id[51];
    char vis_name[64];
    uint32_t count;
    int32_t durability;
    int32_t max_durability;
    uint32_t worn_count;
    bool unidentified;
    uint32_t unidentified_count;
    uint32_t durability_rem;
    uint32_t worn_unid_count;
    int32_t worn_unid_durability;
    uint32_t worn_unid_rem;
    int8_t bag_x, bag_y;
    uint8_t icon_tier;
};

struct inq_world_dim_entry {
    uint64_t key;
    uint32_t w;
    uint32_t h;
};

struct inq_world_point {
    int32_t x;
    int32_t y;
};

#define INQ_WORLD_DLG_STACK_MAX 32u
#define INQ_WORLD_DLG_HISTORY_MAX 32u

struct inq_world_quest {
    char id[64];
    uint8_t state; /* 1=ACTIVE, 2=DONE */
};

struct inq_world_note {
    char id[64];
};

struct inq_world_dlg_line {
    bool is_player;
    char *text;
};

struct inq_world_dlg_choice {
    uint32_t node_idx;
    bool synthetic_close;
    char *text;
};

struct inq_world_dialogue {
    bool active;
    char dlg_id[48];
    char npc_name[64];
    struct inq_dlg tree;
    struct inq_dlt strings;
    uint32_t stack[INQ_WORLD_DLG_STACK_MAX];
    size_t stack_depth;
    struct inq_world_dlg_line history[INQ_WORLD_DLG_HISTORY_MAX];
    size_t history_count;
    struct inq_world_dlg_choice *choices;
    size_t choice_count;
    size_t choice_cap;
    int32_t selected_choice;
    int32_t scroll_offset;
    uint32_t rng_state;
};

enum { INQ_WORLD_MAX_PROS = 64u };

struct inq_world_pro_entry {
    char key[96];
    struct inq_pro pro;
    bool loaded;
    bool missing;
};

enum {
    INQ_AUTOMAP_FOG_W = 32u,
    INQ_AUTOMAP_FOG_H = 24u,
    INQ_AUTOMAP_FOG_BYTES = (INQ_AUTOMAP_FOG_W * INQ_AUTOMAP_FOG_H) / 8u
};

struct inq_world_fog_cache_entry {
    char level[64];
    uint8_t fog[INQ_AUTOMAP_FOG_BYTES];
    uint64_t used;
    bool valid;
};

struct inq_player_sprite_entry {
    uint8_t anim_src;
    uint32_t slot, frame, w, h;
    int32_t off_x, off_y;
    uint64_t cache_id, lru_stamp;
    uint8_t *rgba;
    size_t rgba_cap;
    bool valid;
};

enum { INQ_FLOAT_TEXT_MAX = 48u };
enum inq_float_text_kind { INQ_FTXT_DMG = 0, INQ_FTXT_CRIT, INQ_FTXT_PLAYER_HIT,
    INQ_FTXT_MISS, INQ_FTXT_HEAL, INQ_FTXT_XP, INQ_FTXT_GOLD, INQ_FTXT_LOOT };
struct inq_float_text {
    double wx, wy, vy;
    float age_s, max_s;
    int32_t value;
    enum inq_float_text_kind kind;
    char label[48];
    bool active;
};

struct npc_dialogue_actions;
enum inq_npc_dlg_event { INQ_NPC_EV_KILLED, INQ_NPC_EV_PKILLED, INQ_NPC_EV_FRIENDATTACK };

struct inq_world {
    struct npc_dialogue_actions *npc_dialogue_actions;
    struct npc_dialogue_actions *running_npc_actions;
    uint32_t view_width, view_height;
    struct inq_vfs *vfs;
    struct inq_img_cache *img_cache;
    char gamedata_dir[512];
    char level_name[64];
    bool level_outdoor;
    char level_loading_screen[32];
    enum inq_player_class player_class;
    enum inq_lang lang;
    uint8_t portrait_index;
    uint8_t difficulty;
    char player_name[32];
    struct inq_ui_strings ui_strings;
    bool has_ui_strings;
    struct inq_lgfx level_gfx;
    struct inq_map level_map;
    struct inq_mps level_mps;
    uint32_t *mps_door_polys;
    size_t mps_door_poly_count;
    struct inq_lgfx ui_gfx;
    struct inq_lgfx automap_gfx;
    struct inq_bfi_font font_main;
    struct inq_bfi_font font_small;
    bool has_level_gfx;
    bool has_multi_fx;
    bool has_level_map;
    bool has_level_mps;
    bool mps_has_portals;
    bool has_ui_gfx;
    bool has_automap_gfx;
    bool has_portrait;
    bool has_font_main;
    bool has_font_small;
    int32_t world_min_x;
    int32_t world_min_y;
    int32_t world_max_x;
    int32_t world_max_y;
    int64_t player_x_q16;
    int64_t player_y_q16;
    int32_t player_x;
    int32_t player_y;
    uint8_t player_dir;
    bool player_moving;
    bool has_target;
    int32_t target_x;
    int32_t target_y;
    struct inq_world_point path[INQ_WORLD_PATH_MAX];
    size_t path_count;
    size_t path_index;
    int32_t move_dir_x;
    int32_t move_dir_y;
    uint32_t anim_elapsed_ms;
    uint32_t anim_frame;
    int32_t hp;
    int32_t max_hp;
    int32_t stamina;
    int32_t max_stamina;
    int32_t mana;
    int32_t max_mana;
    int32_t gold;
    uint32_t hotbar_slot;
    uint32_t level_gen;
    int32_t cam_x;
    int32_t cam_y;
    struct inq_world_lp2_layer lp2_layers[INQ_WORLD_MAX_LP2_LAYERS];
    uint8_t *player_rgba; /* Borrowed from player_lru. */
    size_t player_rgba_cap;
    uint32_t player_w;
    uint32_t player_h;
    int32_t player_off_x;
    int32_t player_off_y;
    uint32_t cached_slot;
    uint32_t cached_frame;
    bool cached_valid;
    struct inq_world_lp2_layer lp2_extra[INQ_LP2_EXTRA_LAYERS];
    struct inq_world_lp2_action lp2_actions[INQ_LP2_REF_COUNT];
    uint8_t player_anim_mode;
    uint8_t player_anim_next_atk;
    uint8_t player_walk_leg;
    uint8_t cached_anim_src;
    uint32_t player_idle_wait_ms;
    bool player_ranged_weapon;
    struct inq_world_dim_entry dim_cache[INQ_WORLD_DIM_CACHE_SIZE];
    struct inq_world_chr_entry chrs[INQ_WORLD_MAX_CHRS];
    size_t chr_count;
    /* Runtime feedback; excluded from saves and deterministic digests. */
    struct inq_float_text float_texts[INQ_FLOAT_TEXT_MAX];
    uint32_t float_text_cursor;
    float player_hit_flash_s, npc_hit_flash_s[INQ_WORLD_MAX_NPCS];
    float cam_shake_s, cam_shake_mag;
    uint32_t cam_shake_seq;
    uint8_t drop_chime_kind;
    bool combat_feedback_enabled, floating_combat_text_enabled;
    /* Eternal runtime bonuses; excluded from saves and digests. */
    int32_t eternal_bonus_power, eternal_bonus_armor, eternal_bonus_hp;
    int32_t eternal_bonus_resist_avg, eternal_bonus_resists[7], eternal_applied_hp;
    uint32_t eternal_bonus_mf_pct;
    uint8_t eternal_crucible_buff_mask;
    bool eternal_heresy_active;
    uint8_t eternal_heresy_mutators;
    bool loot_labels_toggle, corner_minimap_open, radial_wheel_open;
    int32_t radial_selected, last_combat_sfx_wx, hover_npc_idx;
    bool last_combat_sfx_has_wx;
    struct inq_world_npc npcs[INQ_WORLD_MAX_NPCS];
    size_t npc_count;
    struct inq_world_object *objects;
    size_t object_count;
    size_t object_cap;
    struct inq_world_item *ground_items;
    size_t ground_item_count;
    size_t ground_item_cap;
    struct inq_world_floor_trap floor_traps[64];
    size_t floor_trap_count;
    struct inq_world_inv_item inventory[INQ_WORLD_MAX_INVENTORY];
    size_t inventory_count;
    struct inq_world_script_var *script_flags;
    size_t script_flag_count;
    size_t script_flag_cap;
    uint32_t *script_flag_hash;
    size_t script_flag_hash_cap;
    size_t script_flag_hash_count;
    bool script_flag_hash_dirty;
    uint32_t active_pot_buff_hint;
    struct inq_world_level_delta *level_deltas;
    size_t level_delta_count;
    size_t level_delta_cap;
    enum inq_world_interact_kind pending_kind;
    int32_t pending_index;
    int32_t active_npc_index;
    enum inq_world_ui_action pending_ui_action;
    char log_lines[INQ_WORLD_LOG_MAX][INQ_WORLD_LOG_LINE_MAX];
    size_t log_count;
    uint32_t log_seq;
    int32_t log_scroll;
    char str_quest_written[96];
    struct inq_quest_db quest_db;
    bool has_quest_db;
    struct inq_note_db note_db;
    bool has_note_db;
    int32_t exp;
    int32_t reputation;
    uint8_t journal_tab;
    int32_t journal_detail_scroll;
    struct inq_world_quest *quests;
    size_t quest_count;
    size_t quest_cap;
    struct inq_world_note *notes;
    size_t note_count;
    size_t note_cap;
    struct inq_world_dialogue dlg;
    uint64_t tick;
    struct inq_itm_db itm_db;
    struct inq_proj_db proj_db;
    struct inq_spell_names spell_names;
    bool has_itm_db, has_proj_db, has_spell_names;
    int32_t level, stat_points, str, dex, con, intel, cha; /* 5th base attribute (BaseAttrib_5: Speed) */
    int32_t attack_cd, hit_ticks;
    uint16_t buff_bless_ticks, buff_shield_ticks, buff_fire_ticks;
    char equip[INQ_EQUIP_COUNT][64];
    uint8_t equip_icon_tier[INQ_EQUIP_COUNT]; /* runtime 0=default k1, 1..6=k1..k6 */
    char equip_icon_id[INQ_EQUIP_COUNT][64];
    uint8_t active_weapon_set;
    char weapon_set_equip[3][2][64];
    int32_t weapon_set_dur[3][2];
    int32_t weapon_set_max_dur[3][2];
    char quick_belt[5][64];
    uint8_t selected_spell;
    uint64_t combat_rng;
    struct inq_world_projectile projs[INQ_WORLD_MAX_PROJS];
    struct inq_world_pro_entry pros[INQ_WORLD_MAX_PROS];
    size_t pro_count;
    uint8_t pro_miss_evict;

    /* Runtime-only presentation state. */
    struct inq_player_sprite_entry player_lru[INQ_PLAYER_SPRITE_LRU_CAP];
    uint64_t player_cache_id, player_lru_clock;
    uint8_t *lp2_zbuf, *lp2_tmp_rgba, *lp2_tmp_z;
    size_t lp2_zbuf_cap, lp2_tmp_rgba_cap, lp2_tmp_z_cap;
    struct inq_ani cursor_anis[7];
    bool cursor_ani_loaded[7];
    bool cursor_ani_failed[7];
    void *fg_scratch;
    void (*fg_scratch_free)(void *);
    void *prewarm_worker;
    void (*prewarm_worker_free)(void *);
    int32_t prewarm_cam_x, prewarm_cam_y;
    bool prewarm_done;
    uint32_t prewarm_level_gen;
    int32_t prev_player_x, prev_player_y;
    int32_t prev_cam_x, prev_cam_y;
    int32_t prev_npc_x[INQ_WORLD_MAX_NPCS], prev_npc_y[INQ_WORLD_MAX_NPCS];
    int32_t prev_proj_x[INQ_WORLD_MAX_PROJS], prev_proj_y[INQ_WORLD_MAX_PROJS];
    bool prev_proj_active[INQ_WORLD_MAX_PROJS];
    uint32_t proj_gen[INQ_WORLD_MAX_PROJS];
    uint32_t prev_proj_gen[INQ_WORLD_MAX_PROJS];
    uint8_t queued_action_kind;
    size_t queued_npc_idx;
    int32_t queued_x, queued_y;
    uint8_t queued_action_ticks;
    bool interp_valid;
    uint32_t render_alpha_q16;
    bool smooth_camera_enabled;
    bool camera_lookahead_enabled;
    double lookahead_x, lookahead_y;
    bool world_subpan_enabled;
    bool enhanced_gfx;
    bool readable_dialogue;
    bool fx_interp_enabled;
    double smooth_cam_x, smooth_cam_y;
    double smooth_cam_vx, smooth_cam_vy;
    bool smooth_cam_valid;
    bool suppress_scene_cursor;
    struct inq_world_audio_cue audio_cues[INQ_WORLD_AUDIO_QUEUE_MAX];
    size_t audio_cue_head, audio_cue_count;
    uint32_t audio_reset_seq;
    uint8_t step_sfx_ticks;
    int32_t trade_npc_index;
    uint8_t trade_mode; /* 0=buy/sell, 1=repair, 2=identify, 3=steal */
    int32_t container_obj_index;
    uint8_t inv_mode; /* 0=equip/use, 1=self-repair, 2=self-identify, 3=alchemy mix */
    int32_t alchemy_slot_a;
    bool stealth_active;
    uint16_t stealth_ticks;
    bool steal_mode;
    char pending_movie[64];
    uint32_t pending_movie_timer_sec;
    uint32_t pending_movie_delay_ticks;
    char active_movie[64];
    bool active_movie_quit_after;
    bool pending_movie_has_transfer;
    bool pending_movie_quit_after;
    char pending_movie_level[64];
    int32_t pending_movie_x, pending_movie_y;
    uint8_t party_stance;        /* enum inq_party_stance; 0 = Charge */
    bool party_forbid_potion;    /* false = auto-potion ALLOWED (default); true = FORBIDDEN */
    bool has_party_target;
    int32_t party_target_npc;
    uint16_t party_spell_cd;     /* 30-tick recovery after casting Infernal Hounds (17) / Raise Dead (49) */
    uint8_t combat_stance;        /* enum inq_combat_stance; 0 = Balanced */
    bool run_mode;                /* false = Walk default */
    bool attack_mode;             /* false = normal cursor default */
    bool exhausted;               /* true when stamina hits 0 until recovered >= 25% */
    uint16_t defense_skill_ticks;
    uint16_t divine_strike_ticks;
    uint8_t spellbook_tab, selected_catalog_spell;
    uint8_t spellbook_mode, selected_skill_row;
    int32_t spellbook_detail_scroll;
    uint16_t seal_cd;
    uint16_t buff_endurance_ticks, buff_solid_faith_ticks, buff_protection_ticks;
    uint16_t buff_spiritual_shield_ticks;
    uint16_t buff_res_fire_ticks, buff_res_frost_ticks;
    uint16_t buff_res_lightning_ticks, buff_res_poison_ticks;
    uint16_t buff_reflect_ticks, buff_insight_ticks, buff_levitation_ticks;
    uint16_t buff_salvation_ticks, buff_halo_ticks, buff_archangel_ticks;
    uint16_t buff_keen_ticks, buff_stone_skin_ticks, buff_berserk_ticks;
    uint16_t buff_regen_ticks;
    uint16_t debuff_poison_ticks, debuff_disease_ticks, debuff_curse_ticks;
    uint16_t debuff_slow_ticks;
    uint16_t debuff_bleed_ticks, debuff_blind_ticks, debuff_stun_ticks;
    uint16_t buff_invis_ticks, spell_cd, player_potion_cd;
    uint16_t in_combat_ticks;
    char holy_ground_level[64];
    int32_t holy_ground_x, holy_ground_y;
    char muc_timer_level[64];
    uint32_t muc_timer_ticks;
    uint8_t muc_timer_device;
    struct inq_world_muc_timer muc_timers[8];
    uint16_t muc_anim_ticks;
    uint8_t muc_anim_device;
    uint8_t muc_anim_kind;
    uint16_t hazard_tick_cd;
    struct inq_gfx_ini gfx_ini;
    bool has_gfx_ini;
    bool has_map_mapping;
    int32_t map_w1x, map_w1y, map_m1x, map_m1y;
    int32_t map_w2x, map_w2y, map_m2x, map_m2y;
    uint8_t automap_fog[INQ_AUTOMAP_FOG_BYTES];
    struct inq_world_fog_cache_entry fog_cache[8];
    uint64_t fog_cache_clock;
    uint8_t map_mode; /* 0=local automap, 1=Ultherst world map */
    struct inq_lgfx worldmap_gfx;
    bool has_worldmap_gfx;
    bool worldmap_gfx_tried;
    struct inq_lgfx automap_back_gfx;
    bool has_automap_back_gfx;
    struct inq_lgfx automap_player_gfx;
    bool has_automap_player_gfx;
    bool automap_ui_gfx_tried;
    uint8_t act_banner; /* 0=none, 1..3=Act I..III chapter banner */
    bool act_banner_pending;
    bool request_credits;
    int32_t act_scroll;
    struct inq_lgfx act_gfx;
    uint8_t act_gfx_act;
    bool has_act_gfx;
    bool book_open;
    char book_item_id[51];
    int32_t book_scroll;
};

struct inq_world_save {
    struct inq_world_npc *npcs;
    size_t npc_count;
    int32_t active_npc_index;
    char level_name[64];
    uint8_t player_class; /* 0 = Paladin */
    uint8_t portrait_index; /* 0..3 */
    uint8_t difficulty;     /* 0 = Easy, 1 = Normal, 2 = Hard */
    char player_name[32];   /* NUL-terminated UTF-8; empty defaults to class name on restore */
    int32_t player_x;
    int32_t player_y;
    int64_t player_x_q16;
    int64_t player_y_q16;
    uint8_t player_dir;
    bool player_moving;
    bool has_target;
    int32_t target_x;
    int32_t target_y;
    struct inq_world_point path[INQ_WORLD_PATH_MAX];
    size_t path_count;
    size_t path_index;
    int32_t move_dir_x;
    int32_t move_dir_y;
    enum inq_world_interact_kind pending_kind;
    int32_t pending_index;
    uint32_t anim_frame;
    uint32_t anim_elapsed_ms;
    int32_t hp;
    int32_t max_hp;
    int32_t stamina;
    int32_t max_stamina;
    int32_t mana;
    int32_t max_mana;
    int32_t gold;
    int32_t exp;
    int32_t reputation;
    int32_t log_scroll;
    uint8_t journal_tab;
    int32_t journal_detail_scroll;
    uint32_t hotbar_slot;
    uint64_t tick;
    struct inq_world_inv_item inventory[INQ_WORLD_MAX_INVENTORY];
    size_t inventory_count;
    char log_lines[INQ_WORLD_LOG_MAX][INQ_WORLD_LOG_LINE_MAX];
    size_t log_count;
    uint32_t log_seq;
    struct inq_world_script_var *script_flags;
    size_t script_flag_count;
    struct inq_world_level_delta *level_deltas;
    size_t level_delta_count;
    struct inq_world_quest *quests;
    size_t quest_count;
    struct inq_world_note *notes;
    size_t note_count;
    int32_t level, stat_points, str, dex, con, intel, cha, attack_cd, hit_ticks;
    uint16_t buff_bless_ticks, buff_shield_ticks, buff_fire_ticks;
    char equip[INQ_EQUIP_COUNT][64];
    uint8_t active_weapon_set;
    char weapon_set_equip[3][2][64];
    int32_t weapon_set_dur[3][2];
    int32_t weapon_set_max_dur[3][2];
    char quick_belt[5][64];
    uint8_t selected_spell;
    uint64_t combat_rng;
    struct inq_world_projectile projs[INQ_WORLD_MAX_PROJS];
};

bool inq_world_valid_level_name(const char *name, size_t cap);
bool inq_world_valid_player_name(const char *name, size_t cap);
const char *inq_player_class_name(enum inq_player_class cls);
const char *inq_player_class_ui_gfx(enum inq_player_class cls);
const char *inq_player_class_lp2_dir(enum inq_player_class cls);
const char *inq_player_class_dlg_suffix(enum inq_player_class cls);
void inq_player_class_portrait_path(enum inq_player_class cls, uint8_t portrait_idx,
                                    bool creation_large, char *out, size_t cap);
const char *inq_world_ui_text(const struct inq_world *w, const char *id, const char *fallback);
const char *inq_world_skill_localized_name(const struct inq_world *w, int32_t skill_id,
                                           const char *fallback);
const char *inq_world_skill_localized_desc(const struct inq_world *w, int32_t skill_id,
                                           const char *fallback);
bool inq_world_item_icon_path(const struct inq_world *w, const char *item_id,
                              char *out_path, size_t out_cap);
bool inq_world_item_icon_path_tier(const struct inq_world *w, const char *item_id,
                                   uint8_t tier, char *out_path, size_t out_cap);
size_t inq_world_format_desc(const char *raw, int32_t x_value, char *out, size_t out_cap);
bool inq_world_init(struct inq_world *w, const char *gamedata_dir,
                    const char *level_name, bool has_spawn_override,
                    int32_t spawn_x, int32_t spawn_y, uint32_t vw, uint32_t vh);
bool inq_world_init_ex(struct inq_world *w, const char *gamedata_dir,
                       const struct inq_world_create_opts *opts, uint32_t vw, uint32_t vh);
bool inq_world_init_from_save(struct inq_world *w, const char *gamedata_dir,
                              const struct inq_world_save *save,
                              uint32_t vw, uint32_t vh);
bool inq_world_init_from_save_lang(struct inq_world *w, const char *gamedata_dir,
                                   const struct inq_world_save *save,
                                   enum inq_lang lang, uint32_t vw, uint32_t vh);
bool inq_world_change_level(struct inq_world *w, const char *level_name,
                            bool has_spawn_override, int32_t spawn_x, int32_t spawn_y,
                            uint32_t vw, uint32_t vh);
void inq_world_push_float_text(struct inq_world *w, double wx, double wy,
                               enum inq_float_text_kind kind, int32_t value, const char *label);
void inq_world_step_visual_fx(struct inq_world *w, double dt_s);
uint32_t inq_world_pickup_nearby(struct inq_world *w, int32_t radius_px);
bool inq_world_sort_inventory(struct inq_world *w);
void inq_world_destroy(struct inq_world *w);
/* out must be zero-initialized or hold an owned snapshot. */
bool inq_world_save_capture(const struct inq_world *w, struct inq_world_save *out);
bool inq_world_save_restore(struct inq_world *w, const struct inq_world_save *save,
                            uint32_t vw, uint32_t vh);
void inq_world_save_free(struct inq_world_save *save);
const struct inq_lgfx_node *inq_world_find_ui_child(const struct inq_lgfx_node *children,
                                                    size_t count, const char *name);
const struct inq_lgfx_node *inq_world_main_hud(const struct inq_world *w);
void inq_world_compute_hud_offsets(const struct inq_lgfx_node *node, uint32_t vw, uint32_t vh,
                                   struct inq_world_hud_offset offsets[INQ_WORLD_MAX_HUD_OFFSETS]);
bool inq_world_apply_cmd(struct inq_world *w, const struct inq_input_cmd *cmd,
                         uint32_t vw, uint32_t vh);
bool inq_world_apply_cmd_at_cam(struct inq_world *w, const struct inq_input_cmd *cmd,
                                uint32_t vw, uint32_t vh, int32_t pick_cam_x, int32_t pick_cam_y);
void inq_world_step(struct inq_world *w, uint32_t vw, uint32_t vh);
void inq_world_update_camera(struct inq_world *w, uint32_t vw, uint32_t vh);
void inq_world_reset_presentation_motion(struct inq_world *w);
bool inq_world_has_interpolated_motion(const struct inq_world *w);
void inq_world_update_presentation(struct inq_world *w, uint32_t alpha_q16,
                                   double dt_sec, uint32_t vw, uint32_t vh);
void inq_world_render_cam(const struct inq_world *w, int32_t *out_x, int32_t *out_y);
void inq_world_render_cam_f(const struct inq_world *w, double *out_x, double *out_y);
void inq_world_invalidate_player_sprite_cache(struct inq_world *w);
bool inq_world_ensure_player_sprite(struct inq_world *w);
void inq_world_push_log(struct inq_world *w, const char *utf8_line);
void inq_world_push_audio_cue(struct inq_world *w, enum inq_world_sfx_event kind,
                              uint32_t param, const char *name);
bool inq_world_pop_audio_cue(struct inq_world *w, struct inq_world_audio_cue *out);
typedef bool (*inq_world_zone_filter_fn)(const char *zone_name, void *opaque);
size_t inq_world_audio_zones(const struct inq_world *w, const char **out_names,
                             size_t max_names, inq_world_zone_filter_fn filter,
                             void *filter_opaque, bool *out_in_combat);
enum inq_world_ui_action inq_world_take_ui_action(struct inq_world *w);
uint64_t inq_world_visible_npc_hash(const struct inq_world *w, uint32_t vw, uint32_t vh);
uint64_t inq_world_object_state_hash(const struct inq_world *w);
bool inq_world_add_inventory(struct inq_world *w, const char *item_id,
                             const char *vis_name, uint32_t count);
uint64_t inq_world_digest(const struct inq_world *w);

bool inq_world_run_npc_dlg_event(struct inq_world *w, size_t npc_idx, enum inq_npc_dlg_event ev);
bool inq_world_start_dialogue(struct inq_world *w, size_t npc_index,
                              uint32_t vw, uint32_t vh);
bool inq_world_dialogue_choose(struct inq_world *w, size_t choice_idx,
                               uint32_t vw, uint32_t vh);
void inq_world_dialogue_close(struct inq_world *w);
uint64_t inq_world_dialogue_hash(const struct inq_world *w);

void inq_world_player_dmg_range(const struct inq_world *w, int32_t *out_min, int32_t *out_max);
int32_t inq_world_player_armor(const struct inq_world *w);
int32_t inq_world_player_alignment(const struct inq_world *w);
int64_t inq_world_exp_for_next_level(int32_t level);
uint32_t inq_world_spell_id_for_slot(uint8_t slot);
uint32_t inq_world_spell_id_for_world(const struct inq_world *w, uint8_t slot);
const char *inq_world_spell_name(const struct inq_world *w, uint8_t slot);
const char *inq_world_spell_desc(const struct inq_world *w, uint8_t slot);
int32_t inq_world_spell_mana_cost(uint8_t slot);
int32_t inq_world_spell_mana_cost_for_world(const struct inq_world *w, uint8_t slot);
bool inq_world_use_or_equip_inv(struct inq_world *w, size_t inv_idx);
bool inq_world_equip_inv_to_slot(struct inq_world *w, size_t inv_idx,
                                 enum inq_equip_slot target_slot);
bool inq_world_unequip_slot(struct inq_world *w, enum inq_equip_slot slot);
bool inq_world_spend_stat(struct inq_world *w, uint8_t stat_idx);
bool inq_world_cast_spell(struct inq_world *w, uint8_t slot, int32_t target_x, int32_t target_y);
void inq_world_select_spell(struct inq_world *w, uint8_t slot);
uint64_t inq_world_combat_hash(const struct inq_world *w);
const struct inq_pro *inq_world_load_pro(struct inq_world *w, const char *proj_name, uint8_t dir);

int32_t inq_world_skill_points(const struct inq_world *w);
bool inq_world_npc_in_custody(const struct inq_world *w, const char *npc_id);
bool inq_world_companion_joined(const struct inq_world *w, const char *npc_id);
uint8_t inq_world_current_act(const struct inq_world *w);
size_t inq_world_list_travel_targets(const struct inq_world *w,
                                     struct inq_world_travel_target *out,
                                     size_t cap);
bool inq_world_take_pending_movie(struct inq_world *w,
                                  char *out_movie, size_t movie_cap,
                                  uint32_t *out_timer_sec);
struct inq_world_trade_row {
    const struct inq_item_def *item;
    uint32_t qty;
    int32_t buy_price;
    bool worn;
    int32_t durability;
    int32_t max_durability;
    uint32_t worn_qty;
    int32_t min_durability;
};

size_t inq_world_trade_list_stock(const struct inq_world *w,
                                  struct inq_world_trade_row *out,
                                  size_t cap);
size_t inq_world_trade_stock_count(const struct inq_world *w);
uint32_t inq_world_trade_stock_qty(const struct inq_world *w, size_t stock_idx);
bool inq_world_trade_stock_condition(const struct inq_world *w, size_t stock_idx,
                                     int32_t *out_durability,
                                     int32_t *out_max_durability,
                                     uint32_t *out_worn_qty);
const struct inq_item_def *inq_world_trade_stock_item(const struct inq_world *w,
                                                     size_t stock_idx,
                                                     int32_t *out_buy_price);
int32_t inq_world_trade_sell_price(const struct inq_world *w, size_t inv_idx);
bool inq_world_trade_buy(struct inq_world *w, size_t stock_idx);
bool inq_world_trade_sell(struct inq_world *w, size_t inv_idx);
bool inq_world_trade_can_repair(const struct inq_world *w);
bool inq_world_trade_can_identify(const struct inq_world *w);
int64_t inq_world_trade_repair_cost(const struct inq_world *w, size_t inv_idx);
int64_t inq_world_trade_identify_cost(const struct inq_world *w, size_t inv_idx);
bool inq_world_trade_repair(struct inq_world *w, size_t inv_idx);
bool inq_world_trade_repair_equip(struct inq_world *w, size_t slot);
bool inq_world_trade_identify(struct inq_world *w, size_t inv_idx);
bool inq_world_set_inv_durability(struct inq_world *w, size_t inv_idx, int32_t durability);
uint32_t inq_world_inv_worn_count(const struct inq_world_inv_item *item);
uint32_t inq_world_inv_worn_unid_count(const struct inq_world_inv_item *item);
uint32_t inq_world_inv_worn_id_count(const struct inq_world_inv_item *item);
int32_t inq_world_inv_next_worn_durability(const struct inq_world_inv_item *item);
int32_t inq_world_inv_min_worn_durability(const struct inq_world_inv_item *item, uint32_t count);
bool inq_world_set_inv_id_worn_pool(struct inq_world *w, size_t inv_idx,
                                     uint32_t worn_id_count, int32_t durability,
                                     uint32_t durability_rem);
bool inq_world_restore_inv_worn_pools(struct inq_world *w, size_t inv_idx,
                                       const struct inq_world_inv_item *saved);
bool inq_world_push_inv_worn(struct inq_world *w, size_t inv_idx, int32_t durability);
bool inq_world_pop_inv_worn(struct inq_world *w, size_t inv_idx);
bool inq_world_set_inv_worn(struct inq_world *w, size_t inv_idx,
                            uint32_t worn_count, int32_t durability);
bool inq_world_set_inv_unidentified(struct inq_world *w, size_t inv_idx, bool unidentified);
uint32_t inq_world_inv_unidentified_count(const struct inq_world_inv_item *item);
void inq_world_trade_close(struct inq_world *w);

enum { INQ_WORLD_CONTAINER_MAX_ROWS = 64u };
struct inq_world_container_row {
    bool is_map_item;
    size_t map_item_idx;
    char item_id[51];
    char vis_name[64];
    uint32_t count;
    uint32_t unidentified_count;
    uint32_t worn_id_count;
    int32_t durability;
    int32_t min_durability;
    int32_t max_durability;
};

int32_t inq_world_lockpick_skill(const struct inq_world *w);
int32_t inq_world_trap_skill(const struct inq_world *w);
bool inq_world_disarm_object_trap(struct inq_world *w, size_t obj_idx);
bool inq_world_container_scope(const struct inq_world *w, const struct inq_world_object *obj,
                               const char *prefix, char *out, size_t cap);
bool inq_world_container_is_open(const struct inq_world *w);
void inq_world_container_close(struct inq_world *w);
size_t inq_world_container_list(const struct inq_world *w,
                                struct inq_world_container_row *out, size_t cap);
size_t inq_world_container_item_count(const struct inq_world *w);
bool inq_world_container_take(struct inq_world *w, size_t row_idx);
bool inq_world_container_take_all(struct inq_world *w);
bool inq_world_container_store(struct inq_world *w, size_t inv_idx);

enum inq_alchemy_essence {
    INQ_ALCH_NONE = 0u,
    INQ_ALCH_STR  = 1u << 0,
    INQ_ALCH_DEX  = 1u << 1,
    INQ_ALCH_CON  = 1u << 2,
    INQ_ALCH_INT  = 1u << 3,
    INQ_ALCH_SPD  = 1u << 4,
    INQ_ALCH_HEA  = 1u << 5,
    INQ_ALCH_MAN  = 1u << 6,
    INQ_ALCH_STA  = 1u << 7,
    INQ_ALCH_CLE  = 1u << 8
};

struct inq_alchemy_potion_info {
    uint16_t mask;
    uint8_t quality; /* 1..5 */
    char key[20];    /* e.g. "StrDex", "ConHea", "StrDexConInt" */
    char title[64];  /* "<Prefix> <Potion Name>" */
};

int32_t inq_world_smithing_skill(const struct inq_world *w);
int32_t inq_world_identify_skill(const struct inq_world *w);
int32_t inq_world_alchemy_skill(const struct inq_world *w);
uint8_t inq_world_skill_mastery(int32_t rank);
bool inq_world_set_skill(struct inq_world *w, const char *skill_name, int32_t rank);
bool inq_world_wear_equip_slot(struct inq_world *w, enum inq_equip_slot slot, int32_t amount);
bool inq_world_self_can_repair_inv(const struct inq_world *w, size_t inv_idx);
bool inq_world_self_repair_inv(struct inq_world *w, size_t inv_idx);
bool inq_world_self_can_repair_equip(const struct inq_world *w, enum inq_equip_slot slot);
bool inq_world_self_repair_equip(struct inq_world *w, enum inq_equip_slot slot);
bool inq_world_self_can_identify_inv(const struct inq_world *w, size_t inv_idx);
bool inq_world_self_identify_inv(struct inq_world *w, size_t inv_idx);
bool inq_world_alchemy_parse_potion(const struct inq_world *w, const char *item_id,
                                    struct inq_alchemy_potion_info *out);
bool inq_world_alchemy_is_potion(const struct inq_world *w, size_t inv_idx);
bool inq_world_alchemy_can_mix(const struct inq_world *w, size_t idx_a, size_t idx_b,
                               struct inq_alchemy_potion_info *out_result);
bool inq_world_alchemy_mix(struct inq_world *w, size_t idx_a, size_t idx_b);
int32_t inq_world_potion_buff_ticks(const struct inq_world *w, const char *buff_key);
bool inq_world_set_potion_buff(struct inq_world *w, const char *buff_key, int32_t ticks);
void inq_world_tick_potion_buffs(struct inq_world *w);
void inq_world_inv_mode_reset(struct inq_world *w);
int32_t inq_world_ambush_skill(const struct inq_world *w);
int32_t inq_world_stealth_skill(const struct inq_world *w);
int32_t inq_world_stealing_skill(const struct inq_world *w);
int32_t inq_world_perception_skill(const struct inq_world *w);
int32_t inq_world_eloquence_skill(const struct inq_world *w);
int32_t inq_world_authority_skill(const struct inq_world *w);
int32_t inq_world_mana_restore_skill(const struct inq_world *w);
int32_t inq_world_insight_skill(const struct inq_world *w);
bool inq_world_is_stealth_active(const struct inq_world *w);
bool inq_world_toggle_stealth(struct inq_world *w);
void inq_world_break_stealth(struct inq_world *w, bool detected);
bool inq_world_is_behind_npc(const struct inq_world *w, const struct inq_world_npc *npc);
bool inq_world_npc_can_detect_player(const struct inq_world *w, const struct inq_world_npc *npc);
bool inq_world_can_pickpocket_npc(const struct inq_world *w, size_t npc_index);
bool inq_world_pickpocket_npc(struct inq_world *w, size_t npc_index);
bool inq_world_trade_can_steal(const struct inq_world *w);
bool inq_world_trade_steal(struct inq_world *w, size_t stock_idx);

bool inq_world_npc_is_companion(const struct inq_world *w, size_t npc_index);
bool inq_world_npc_is_fallen_companion(const struct inq_world *w, size_t npc_index);
size_t inq_world_find_resurrect_target(const struct inq_world *w,
                                       int32_t target_x, int32_t target_y,
                                       bool *out_clicked_unreachable);
bool inq_world_npc_is_summon(const struct inq_world *w, size_t npc_index);
bool inq_world_is_party_member(const struct inq_world *w, size_t npc_index);
size_t inq_world_party_count(const struct inq_world *w);
bool inq_world_player_is_dead(const struct inq_world *w);
size_t inq_world_summon_count(const struct inq_world *w);
bool inq_world_party_join_npc(struct inq_world *w, size_t npc_index);
bool inq_world_party_unjoin_npc(struct inq_world *w, const char *npc_id);
uint8_t inq_world_party_stance(const struct inq_world *w);
const char *inq_world_party_stance_label(const struct inq_world *w, uint8_t stance);
bool inq_world_party_issue_command(struct inq_world *w, uint8_t stance, int32_t target_npc);
bool inq_world_party_auto_potion(const struct inq_world *w);
bool inq_world_toggle_party_auto_potion(struct inq_world *w);
bool inq_world_party_is_gathered(const struct inq_world *w, int32_t max_dist);
int32_t inq_world_summon_ally(struct inq_world *w, const char *chtype_id, int32_t x, int32_t y, uint16_t duration_ticks);
bool inq_world_cast_spell_by_id(struct inq_world *w, uint32_t spell_id, int32_t target_x, int32_t target_y);
bool inq_world_spell_is_available(const struct inq_world *w, uint32_t spell_id);
const char *inq_world_magic_school_name(enum inq_magic_school school);
const char *inq_world_magic_school_key(enum inq_magic_school school);
bool inq_world_magic_school_is_forbidden(enum inq_magic_school school);
uint8_t inq_world_class_max_magic_tier(enum inq_player_class cls);
int32_t inq_world_class_max_magic_rank(enum inq_player_class cls);
bool inq_world_magic_school_unlocked(const struct inq_world *w, enum inq_magic_school school);
bool inq_world_learn_magic_school(struct inq_world *w, enum inq_magic_school school);
int32_t inq_world_magic_school_rank(const struct inq_world *w, enum inq_magic_school school);
uint8_t inq_world_magic_school_tier(const struct inq_world *w, enum inq_magic_school school);
bool inq_world_spend_magic_school(struct inq_world *w, enum inq_magic_school school);
bool inq_world_spell_is_learned(const struct inq_world *w, uint32_t spell_id);
bool inq_world_learn_spell(struct inq_world *w, uint32_t spell_id);
bool inq_world_learn_next_eligible_spell(struct inq_world *w);
const struct inq_spell_info *inq_world_spell_catalog_info(uint32_t spell_id);
uint32_t inq_world_magic_school_spell_id(enum inq_magic_school school, size_t index);
const char *inq_world_spell_catalog_name(const struct inq_world *w, uint32_t spell_id);
const char *inq_world_spell_localized_desc(const struct inq_world *w, uint32_t spell_id);
int32_t inq_world_spell_catalog_cost(const struct inq_world *w, uint32_t spell_id);
void inq_world_select_catalog_spell(struct inq_world *w, uint32_t spell_id);
bool inq_world_cast_seal(struct inq_world *w, size_t inv_idx, int32_t target_x, int32_t target_y);
uint32_t inq_world_magic_buff_mask(const struct inq_world *w);
int32_t inq_world_player_attack_rating(const struct inq_world *w);
int32_t inq_world_player_defense_rating(const struct inq_world *w);
int32_t inq_world_player_resist(const struct inq_world *w, enum inq_damage_type type);
int32_t inq_world_combat_damage_player(struct inq_world *w, int32_t raw_dmg,
                                       enum inq_damage_type dmg_type,
                                       bool wear_armor, size_t wear_seed);
const char *inq_world_player_rank_title(const struct inq_world *w);
uint8_t inq_world_muc_level_device(const struct inq_world *w, const char *level_name);
bool inq_world_object_is_active(const struct inq_world *w, const struct inq_world_object *obj);
bool inq_world_start_object_dialogue(struct inq_world *w, const char *dlg_id,
                                     const char *display_name, uint32_t vw, uint32_t vh);
uint8_t inq_world_player_rank_tier(const struct inq_world *w);
bool inq_world_set_player_rank_tier(struct inq_world *w, uint8_t tier);
bool inq_world_has_note(const struct inq_world *w, const char *note_id);
int32_t inq_world_inquisition_evidence_count(const struct inq_world *w);
int32_t inq_world_inquisition_torture_count(const struct inq_world *w);
int32_t inq_world_inquisition_execution_count(const struct inq_world *w);
bool inq_world_inquisition_session_active(const struct inq_world *w);
uint8_t inq_world_combat_stance(const struct inq_world *w);
const char *inq_world_combat_stance_label(uint8_t stance);
bool inq_world_set_combat_stance(struct inq_world *w, uint8_t stance);
bool inq_world_cycle_combat_stance(struct inq_world *w);
bool inq_world_toggle_run_mode(struct inq_world *w);
bool inq_world_toggle_attack_mode(struct inq_world *w);
bool inq_world_activate_combat_skill(struct inq_world *w, uint8_t skill_kind);
int32_t inq_world_melee_skill(const struct inq_world *w);
int32_t inq_world_ranged_skill(const struct inq_world *w);
int32_t inq_world_armor_skill(const struct inq_world *w);
int32_t inq_world_shield_skill(const struct inq_world *w);
int32_t inq_world_sturdiness_skill(const struct inq_world *w);
int32_t inq_world_holy_protection_skill(const struct inq_world *w);
int32_t inq_world_enemy_estimation_skill(const struct inq_world *w);
int32_t inq_world_defense_skill(const struct inq_world *w);
int32_t inq_world_divine_strike_skill(const struct inq_world *w);
int32_t inq_world_agility_skill(const struct inq_world *w);
int32_t inq_world_magical_attack_skill(const struct inq_world *w);
int32_t inq_world_flagellant_skill(const struct inq_world *w);
int32_t inq_world_holy_aura_skill(const struct inq_world *w);
int32_t inq_world_wisdom_skill(const struct inq_world *w);
int32_t inq_world_skill_rank(const struct inq_world *w, const char *skill_name);
int32_t inq_world_skill_upgrade_cost(int32_t current_rank);
bool inq_world_spend_skill(struct inq_world *w, const char *skill_name);
size_t inq_world_class_skill_count(const struct inq_world *w);
const char *inq_world_class_skill_key(const struct inq_world *w, size_t index);
const char *inq_world_class_skill_label(const struct inq_world *w, size_t index);
bool inq_world_spend_class_skill(struct inq_world *w, size_t index);
bool inq_world_add_skill_points(struct inq_world *w, int32_t delta);

bool inq_world_npc_has_spell(const struct inq_world_npc *npc, uint32_t spell_id);
bool inq_world_npc_is_fleeing(const struct inq_world_npc *npc);

bool inq_world_load_gfx_ini(struct inq_world *w, const char *path);
int32_t inq_world_tree_sway_px(const struct inq_world *w, uint64_t instance_seed, uint64_t time_ms);
bool inq_world_item_is_readable(const struct inq_world *w, size_t inv_idx);
bool inq_world_open_book(struct inq_world *w, size_t inv_idx);
void inq_world_close_book(struct inq_world *w);
const char *inq_world_book_title(const struct inq_world *w);
const char *inq_world_book_body(const struct inq_world *w);
void inq_world_automap_world_to_uv(const struct inq_world *w, int32_t wx, int32_t wy,
                                   int32_t *out_mx, int32_t *out_my);
void inq_world_reveal_automap(struct inq_world *w, int32_t wx, int32_t wy);
bool inq_world_automap_cell_revealed(const struct inq_world *w, uint32_t gx, uint32_t gy);
void inq_world_ensure_automap_ui_gfx(struct inq_world *w);
bool inq_world_ensure_worldmap_gfx(struct inq_world *w);
bool inq_world_ensure_act_gfx(struct inq_world *w, uint8_t act);
bool inq_world_open_act_banner(struct inq_world *w, uint8_t act);
uint8_t inq_world_take_act_banner(struct inq_world *w);
void inq_world_close_act_banner(struct inq_world *w);
const char *inq_world_level_display_name(const struct inq_world *w, const char *level_name);
bool inq_world_travel_to_target(struct inq_world *w, const char *level_name,
                                uint32_t vw, uint32_t vh);
bool inq_world_swap_inventory(struct inq_world *w, size_t a, size_t b);
int32_t inq_world_inv_cell_of(const struct inq_world *w, size_t inv_idx);
bool inq_world_move_inventory_cell(struct inq_world *w, size_t inv_idx, int32_t target_cell);
bool inq_world_drop_inventory_item(struct inq_world *w, size_t inv_idx);
bool inq_world_split_inventory_stack(struct inq_world *w, size_t inv_idx);
bool inq_world_fail_quest(struct inq_world *w, const char *id);
bool inq_world_set_weapon_set(struct inq_world *w, uint8_t set_idx);
bool inq_world_cycle_weapon_set(struct inq_world *w);
bool inq_world_quick_belt_assign(struct inq_world *w, size_t belt_slot, size_t inv_idx);
bool inq_world_quick_belt_use(struct inq_world *w, size_t belt_slot);
bool inq_world_quick_cast_selected(struct inq_world *w);

/* Internal world/combat hooks. */
bool inq_world_trade_npc_scope(const struct inq_world *w,
                               const struct inq_world_npc *npc,
                               const char *prefix, char *scope, size_t cap);
void inq_world_clear_inv_item_meta(struct inq_world *w, const char *item_id);
bool inq_world_unlock_object(struct inq_world *w, size_t obj_idx, bool open_door);
bool inq_world_equip_durability_reserve(struct inq_world *w);
bool inq_world_get_equip_durability(const struct inq_world *w, enum inq_equip_slot slot,
                                    int32_t *out_durability, int32_t *out_max_durability);
bool inq_world_set_equip_durability(struct inq_world *w, enum inq_equip_slot slot,
                                    int32_t durability, int32_t max_durability);
const char *inq_world_item_unidentified_label(const struct inq_world *w, const char *item_id);
bool inq_world_combat_valid_asset_segment(const char *s);
bool inq_world_combat_valid_proj_for_class_slot(enum inq_player_class cls,
                                               uint8_t slot, const char *proj_name);
bool inq_world_combat_valid_equip_slot(const struct inq_world *w, enum inq_equip_slot slot,
                                      const char *id);
enum { INQ_WORLD_SAVE_MAX_RECORDS = 65536u };

bool inq_world_segment_walkable(const struct inq_world *w, int32_t x0, int32_t y0,
                                int32_t x1, int32_t y1);
void inq_world_combat_init_data(struct inq_world *w);
void inq_world_combat_free_data(struct inq_world *w);
void inq_world_combat_default_equip(const struct inq_world *w, char out_equip[INQ_EQUIP_COUNT][64]);
void inq_world_combat_default_equip_for_class(const struct inq_world *w, enum inq_player_class cls,
                                            char out_equip[INQ_EQUIP_COUNT][64]);
void inq_world_combat_reset_player(struct inq_world *w);
void inq_world_combat_default_vitals(enum inq_player_class cls, int32_t *out_hp,
                                     int32_t *out_stamina, int32_t *out_mana);
void inq_world_combat_calc_max_vitals(enum inq_player_class cls, int32_t level,
                                      int32_t str, int32_t dex, int32_t con, int32_t intel,
                                      int32_t *out_hp, int32_t *out_stamina, int32_t *out_mana);
void inq_world_combat_default_stats(enum inq_player_class cls,
                                    int32_t *out_str, int32_t *out_dex,
                                    int32_t *out_con, int32_t *out_intel,
                                    int32_t *out_speed);
void inq_world_combat_gain_exp(struct inq_world *w, int32_t amount);
void inq_world_combat_tick(struct inq_world *w);
bool inq_world_combat_attack_npc(struct inq_world *w, size_t npc_index);
bool inq_world_combat_attack_in_place(struct inq_world *w, int32_t world_x, int32_t world_y);
void inq_world_combat_set_hostile(struct inq_world *w, size_t npc_index, bool group);
bool inq_world_combat_stage_player_lp2(struct inq_vfs *vfs, const struct inq_itm_db *itm_db,
                                      enum inq_player_class cls,
                                      const char equip[INQ_EQUIP_COUNT][64],
                                      struct inq_world_lp2_layer out_layers[3]);
void inq_world_combat_commit_player_lp2(struct inq_world *w, struct inq_world_lp2_layer staged[3]);
void inq_world_combat_free_staged_lp2(struct inq_world_lp2_layer staged[3]);
bool inq_world_combat_reload_player_lp2(struct inq_world *w);
void inq_world_combat_free_player_lp2_extras(struct inq_world *w);
void inq_world_combat_reload_extra_lp2(struct inq_world *w);
const struct inq_world_lp2_action *inq_world_combat_ensure_lp2_action(struct inq_world *w, uint8_t rk);
void inq_world_trigger_player_anim(struct inq_world *w, enum inq_player_anim_mode mode);
bool inq_world_combat_npc_is_dead_delta(const struct inq_world *w, size_t map_index);
bool inq_world_combat_record_death_delta(struct inq_world *w, size_t map_index);
bool inq_world_combat_has_nondefault_state(const struct inq_world *w);
void inq_world_remove_npc_at(struct inq_world *w, size_t idx);
bool inq_world_combat_clear_death_delta(struct inq_world *w, size_t map_index);
int32_t inq_world_script_var_get(const struct inq_world *w, const char *scope, const char *name);
bool inq_world_script_var_set(struct inq_world *w, const char *scope, const char *name, int32_t value);
bool inq_world_script_var_reserve(struct inq_world *w, size_t extra);
bool inq_world_combat_apply_npc_damage_typed(struct inq_world *w, size_t npc_index,
                                             int32_t raw_dmg, enum inq_damage_type dmg_type,
                                             bool is_melee);
int32_t inq_world_combat_effective_spell_cost(const struct inq_world *w, int32_t base_cost);
void inq_world_combat_restore_vital(int32_t *value, int32_t cap, int64_t amount);
void inq_world_combat_maybe_clear_exhaustion(struct inq_world *w);
void inq_world_combat_after_offensive_action(struct inq_world *w);
uint64_t inq_world_combat_next_rng(struct inq_world *w);
bool inq_world_magic_cast_catalog_spell(struct inq_world *w, uint32_t spell_id,
                                        int32_t target_x, int32_t target_y);
bool inq_world_magic_spell_catalog_available(const struct inq_world *w, uint32_t spell_id);
void inq_world_magic_tick(struct inq_world *w);
bool inq_world_magic_state_dirty(const struct inq_world *w);
bool inq_world_magic_is_undead_or_demon(const char *npc_id);

bool inq_world_drop_npc_loot(struct inq_world *w, const struct inq_world_npc *npc);
int32_t inq_world_spawn_hostile_summon(struct inq_world *w, const char *chtype_id,
                                       int32_t x, int32_t y);

#endif
