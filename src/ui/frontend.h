/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef INQ_UI_FRONTEND_H
#define INQ_UI_FRONTEND_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "sim/world.h"
#include "sim/world_save_io.h"

struct inq_input_cmd;
struct inq_scene;

enum inq_fe_screen {
    INQ_FE_NONE = 0,
    INQ_FE_MAIN,
    INQ_FE_DIFFICULTY,
    INQ_FE_SELECT_PLAYER,
    INQ_FE_ATTRIB,
    INQ_FE_CREDITS,
    INQ_FE_OPTIONS,
    INQ_FE_LOAD_GAME,
    INQ_FE_SAVE_GAME,
    INQ_FE_OPTIONS_VIDEO,
    INQ_FE_OPTIONS_AUDIO,
    INQ_FE_OPTIONS_CONTROLS
};

enum inq_fe_action_kind {
    INQ_FE_ACT_NONE = 0,
    INQ_FE_ACT_RESUME,
    INQ_FE_ACT_START_NEW_GAME,
    INQ_FE_ACT_QUIT,
    INQ_FE_ACT_QUICKSAVE,
    INQ_FE_ACT_QUICKLOAD,
    INQ_FE_ACT_PROMPT_LOAD,
    INQ_FE_ACT_OPTIONS_CHANGED,
    INQ_FE_ACT_PROMPT_SAVE,
    INQ_FE_ACT_OPEN_LOAD,
    INQ_FE_ACT_OPEN_SAVE,
    INQ_FE_ACT_LOAD_SLOT,
    INQ_FE_ACT_SAVE_SLOT,
    INQ_FE_ACT_DELETE_SLOT,
    INQ_FE_ACT_OPTIONS_APPLY
};

enum inq_fe_sfx {
    INQ_FE_SFX_NONE = 0,
    INQ_FE_SFX_CLICK,
    INQ_FE_SFX_STAT_POINT
};

struct inq_fe_new_game {
    enum inq_player_class player_class;
    uint8_t portrait_index;
    uint8_t difficulty;
    uint8_t magic_school_mask; /* Bits 0..5 -> INQ_MAGIC_DIVINE..INQ_MAGIC_PAGAN */
    bool eternal_enabled;
    uint8_t eternal_tier, eternal_players;
    bool eternal_iron;
    uint64_t eternal_seed;
    char player_name[32];
    int32_t str, dex, con, intel, speed; /* BaseAttrib_5 (Speed), stored in inq_world.cha */
};

struct inq_fe_options {
    uint32_t width;
    uint32_t height;
    bool fullscreen;
    enum inq_display_filter display_filter;
    bool enhanced_gfx;
    bool readable_dialogue;
    uint8_t brightness;
    bool crt_scanlines;
    bool curved_screen;
    bool stretch_fill;
    bool camera_lookahead, floating_combat_text, combat_feedback_fx;
    bool loot_labels, corner_minimap;
    enum inq_border_mode borders;
    uint32_t master_volume;
    uint32_t music_volume;
    uint32_t sfx_volume;
    uint32_t ambient_volume;
    uint32_t ambient_ogg_volume;
    uint32_t player_volume;
    uint32_t npc_volume;
    uint32_t other_volume;
    uint32_t ui_volume;
};

struct inq_fe_slot_action {
    bool is_new_slot;
    char filename[INQ_SAVE_SLOT_NAME_MAX];
    struct inq_save_file_id id;
};

struct inq_fe_action {
    enum inq_fe_action_kind kind;
    struct inq_fe_new_game new_game;
    struct inq_fe_options options;
    struct inq_fe_slot_action slot;
};

struct inq_frontend;

/* If gamedata_dir != NULL, mounts UI/menu VFS assets; returns NULL if
 * gamedata_dir fails to mount or on OOM. If gamedata_dir == NULL, creates
 * an asset-less frontend for headless unit testing. */
struct inq_frontend *inq_frontend_create(const char *gamedata_dir);
struct inq_frontend *inq_frontend_create_lang(const char *gamedata_dir, enum inq_lang lang);
void inq_frontend_destroy(struct inq_frontend *fe);
void inq_frontend_open(struct inq_frontend *fe, enum inq_fe_screen screen,
                       bool has_active_world);
void inq_frontend_close(struct inq_frontend *fe);
bool inq_frontend_is_open(const struct inq_frontend *fe);
enum inq_fe_screen inq_frontend_screen(const struct inq_frontend *fe);
bool inq_frontend_wants_text_input(const struct inq_frontend *fe);
void inq_frontend_set_status(struct inq_frontend *fe, const char *msg);
void inq_fe_options_defaults(struct inq_fe_options *out);
void inq_frontend_set_options(struct inq_frontend *fe, const struct inq_fe_options *opts);
void inq_frontend_get_options(const struct inq_frontend *fe, struct inq_fe_options *out);
void inq_frontend_set_has_quicksave(struct inq_frontend *fe, bool has_quicksave);
void inq_frontend_set_has_disk_save(struct inq_frontend *fe, bool has_disk_save);
void inq_frontend_set_slot_mode(struct inq_frontend *fe, bool enabled);
void inq_frontend_set_slot_actions_disabled(struct inq_frontend *fe, bool disabled);
/* Returns false on invalid arguments or allocation failure, leaving the previous list untouched. */
bool inq_frontend_set_save_slots(struct inq_frontend *fe,
                                 const struct inq_save_slot_entry *slots, size_t count);
/* A non-NULL cache must stay valid and immutable until the binding is replaced
 * or the frontend is destroyed. */
bool inq_frontend_bind_save_slots(struct inq_frontend *fe,
                                  const struct inq_save_slot_cache *cache);
bool inq_frontend_has_confirm(const struct inq_frontend *fe);
bool inq_frontend_prompt_load(struct inq_frontend *fe);
bool inq_frontend_prompt_save(struct inq_frontend *fe);
void inq_frontend_set_ime_preedit(struct inq_frontend *fe, const char *preedit);
/* Advance menu animation and return the next frame deadline, or UINT64_MAX. */
uint64_t inq_frontend_advance_animations(struct inq_frontend *fe, uint64_t now_ns);
uint64_t inq_frontend_visual_hash(const struct inq_frontend *fe);
enum inq_fe_sfx inq_frontend_pop_sfx(struct inq_frontend *fe);
bool inq_frontend_get_new_game_draft(const struct inq_frontend *fe,
                                    struct inq_fe_new_game *out, int32_t *out_points_left);
bool inq_frontend_apply_cmd(struct inq_frontend *fe, const struct inq_input_cmd *cmd,
                            uint32_t vw, uint32_t vh, struct inq_fe_action *out_action);
void inq_frontend_render(struct inq_frontend *fe, struct inq_scene *scene,
                         uint32_t vw, uint32_t vh, int32_t cursor_x, int32_t cursor_y);
void inq_frontend_end_frame(struct inq_frontend *fe);

#endif
