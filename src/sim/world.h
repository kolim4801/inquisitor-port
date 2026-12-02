/* SPDX-License-Identifier: GPL-3.0-or-later */

#ifndef INQ_SIM_WORLD_H
#define INQ_SIM_WORLD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "fmt/fmt_anim2.h"
#include "fmt/fmt_img.h"
#include "fmt/fmt_map.h"
#include "fmt/fmt_mps.h"

#define INQ_WORLD_LOG_MAX 16u
#define INQ_WORLD_LOG_LINE_MAX 160u
#define INQ_WORLD_MAX_NPCS 256u
#define INQ_WORLD_MAX_CHRS 96u
#define INQ_WORLD_MAX_INVENTORY 64u
#define INQ_WORLD_MAX_LP2_LAYERS 4u
#define INQ_WORLD_DIM_CACHE_SIZE 256u
#define INQ_WORLD_PATH_MAX 256u

struct inq_input_cmd;
struct inq_vfs;

enum { INQ_WORLD_MAX_HUD_OFFSETS = 128 };
struct inq_world_hud_offset { int32_t x, y; };

enum inq_world_obj_kind {
    INQ_OBJ_OTHER = 0,
    INQ_OBJ_PORTAL,
    INQ_OBJ_WORLDMAP,
    INQ_OBJ_DOOR,
    INQ_OBJ_CONTAINER,
    INQ_OBJ_SCRIPT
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
    INQ_WORLD_UI_SPELLS
};

struct inq_world_lp2_layer {
    uint8_t *raw;
    size_t raw_len;
    struct inq_lp2 lp2;
    bool loaded;
};

struct inq_world_chr_entry {
    char name[64];
    struct inq_chr chr;
    bool loaded;
};

struct inq_world_npc {
    int32_t x;
    int32_t y;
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
};

struct inq_world_object {
    enum inq_world_obj_kind kind;
    int32_t x, y, interact_x, interact_y;
    char name[46];
    char dst_level[46];
    int32_t dst_x, dst_y;
    bool opened, locked, looted, triggered;
    size_t map_index;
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

struct inq_world_level_delta {
    char level_name[64];
    uint8_t kind; /* 0=item, 1=door, 2=container, 3=script_obj */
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

struct inq_world {
    struct inq_vfs *vfs;
    struct inq_img_cache *img_cache;
    char gamedata_dir[512];
    char level_name[64];
    struct inq_lgfx level_gfx;
    struct inq_map level_map;
    struct inq_mps level_mps;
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
    uint8_t *player_rgba;
    size_t player_rgba_cap;
    uint32_t player_w;
    uint32_t player_h;
    int32_t player_off_x;
    int32_t player_off_y;
    uint32_t cached_slot;
    uint32_t cached_frame;
    bool cached_valid;
    struct inq_world_dim_entry dim_cache[INQ_WORLD_DIM_CACHE_SIZE];
    struct inq_world_chr_entry chrs[INQ_WORLD_MAX_CHRS];
    size_t chr_count;
    struct inq_world_npc npcs[INQ_WORLD_MAX_NPCS];
    size_t npc_count;
    struct inq_world_object *objects;
    size_t object_count;
    size_t object_cap;
    struct inq_world_item *ground_items;
    size_t ground_item_count;
    size_t ground_item_cap;
    struct inq_world_inv_item inventory[INQ_WORLD_MAX_INVENTORY];
    size_t inventory_count;
    struct inq_world_script_var *script_flags;
    size_t script_flag_count;
    size_t script_flag_cap;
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
    uint64_t tick;
};

bool inq_world_init(struct inq_world *w, const char *gamedata_dir,
                    const char *level_name, bool has_spawn_override,
                    int32_t spawn_x, int32_t spawn_y, uint32_t vw, uint32_t vh);
bool inq_world_change_level(struct inq_world *w, const char *level_name,
                            bool has_spawn_override, int32_t spawn_x, int32_t spawn_y,
                            uint32_t vw, uint32_t vh);
void inq_world_destroy(struct inq_world *w);
const struct inq_lgfx_node *inq_world_find_ui_child(const struct inq_lgfx_node *children,
                                                    size_t count, const char *name);
const struct inq_lgfx_node *inq_world_main_hud(const struct inq_world *w);
void inq_world_compute_hud_offsets(const struct inq_lgfx_node *node, uint32_t vw, uint32_t vh,
                                   struct inq_world_hud_offset offsets[INQ_WORLD_MAX_HUD_OFFSETS]);
bool inq_world_apply_cmd(struct inq_world *w, const struct inq_input_cmd *cmd,
                         uint32_t vw, uint32_t vh);
void inq_world_step(struct inq_world *w, uint32_t vw, uint32_t vh);
void inq_world_update_camera(struct inq_world *w, uint32_t vw, uint32_t vh);
bool inq_world_ensure_player_sprite(struct inq_world *w);
void inq_world_push_log(struct inq_world *w, const char *utf8_line);
enum inq_world_ui_action inq_world_take_ui_action(struct inq_world *w);
uint64_t inq_world_visible_npc_hash(const struct inq_world *w, uint32_t vw, uint32_t vh);
uint64_t inq_world_object_state_hash(const struct inq_world *w);
bool inq_world_add_inventory(struct inq_world *w, const char *item_id,
                             const char *vis_name, uint32_t count);
uint64_t inq_world_digest(const struct inq_world *w);

#endif
