/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef INQ_UI_WORLD_RENDER_H
#define INQ_UI_WORLD_RENDER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct inq_scene;
struct inq_surface_view;
struct inq_world;
struct inq_eternal_state;

typedef void (*inq_world_overlay_fn)(struct inq_scene *scene, void *ctx);

int32_t inq_world_panel_tab_at(const struct inq_world *world,
                               uint32_t vw, uint32_t vh,
                               int32_t x, int32_t y);
int32_t inq_world_inv_row_at(const struct inq_world *world, uint32_t vw, uint32_t vh,
                             int32_t scroll_offset, int32_t x, int32_t y);
int32_t inq_world_inv_weapon_set_at(const struct inq_world *world, uint32_t vw, uint32_t vh,
                                    int32_t x, int32_t y);
int32_t inq_world_inv_cell_at(const struct inq_world *world, uint32_t vw, uint32_t vh,
                              int32_t x, int32_t y);
size_t inq_world_trade_visible_rows(const struct inq_world *world, uint32_t vw, uint32_t vh);
size_t inq_world_trade_buy_start(const struct inq_world *world, int32_t scroll_offset);
int32_t inq_world_trade_buy_row_at(const struct inq_world *world, uint32_t vw, uint32_t vh,
                                    int32_t scroll_offset, int32_t x, int32_t y);
int32_t inq_world_trade_sell_row_at(const struct inq_world *world, uint32_t vw, uint32_t vh,
                                     int32_t scroll_offset, int32_t x, int32_t y);

enum inq_trade_action_btn {
    INQ_TRADE_BTN_NONE = -1,
    INQ_TRADE_BTN_REPAIR = 0,
    INQ_TRADE_BTN_IDENTIFY = 1,
    INQ_TRADE_BTN_STEAL = 2,
    INQ_TRADE_BTN_EXIT = 3
};

int32_t inq_world_trade_action_btn_at(const struct inq_world *world,
                                      uint32_t vw, uint32_t vh,
                                      int32_t x, int32_t y);

enum inq_container_action_btn {
    INQ_CONTAINER_BTN_NONE = -1,
    INQ_CONTAINER_BTN_TAKE_ALL = 0,
    INQ_CONTAINER_BTN_CLOSE = 1
};

size_t inq_world_container_visible_rows(const struct inq_world *world, uint32_t vw, uint32_t vh);
size_t inq_world_container_take_start(const struct inq_world *world, int32_t scroll_offset);
int32_t inq_world_container_take_row_at(const struct inq_world *world, uint32_t vw, uint32_t vh,
                                       int32_t scroll_offset, int32_t x, int32_t y);
int32_t inq_world_container_store_row_at(const struct inq_world *world, uint32_t vw, uint32_t vh,
                                        int32_t scroll_offset, int32_t x, int32_t y);
int32_t inq_world_container_action_btn_at(const struct inq_world *world,
                                          uint32_t vw, uint32_t vh,
                                          int32_t x, int32_t y);

enum inq_inv_action_btn {
    INQ_INV_BTN_NONE = -1,
    INQ_INV_BTN_REPAIR = 0,
    INQ_INV_BTN_IDENTIFY = 1,
    INQ_INV_BTN_ALCHEMY = 2
};

int32_t inq_world_inv_action_btn_at(const struct inq_world *world,
                                    uint32_t vw, uint32_t vh,
                                    int32_t x, int32_t y);

int32_t inq_world_equip_slot_at(const struct inq_world *world, uint32_t vw, uint32_t vh,
                                int32_t scroll_offset, int32_t x, int32_t y);
int32_t inq_world_stat_btn_at(const struct inq_world *world, uint32_t vw, uint32_t vh,
                              int32_t x, int32_t y);
enum { INQ_SKILL_BTN_MAGIC_BASE = 1000 };
int32_t inq_world_skill_btn_at(const struct inq_world *world, uint32_t vw, uint32_t vh,
                               int32_t scroll_offset, int32_t x, int32_t y);
size_t inq_world_char_skill_count(const struct inq_world *world);
int32_t inq_world_skill_btn_for_row(const struct inq_world *world, size_t row);
int32_t inq_world_spell_row_at(const struct inq_world *world, uint32_t vw, uint32_t vh,
                               int32_t scroll_offset, int32_t x, int32_t y);
enum {
    INQ_SPELLBOOK_TAB_SKILLS = 8,
    INQ_SPELLBOOK_PAGE_UP = 9,
    INQ_SPELLBOOK_PAGE_DN = 10,
    INQ_SPELLBOOK_DETAIL_UP = 11,
    INQ_SPELLBOOK_DETAIL_DN = 12
};
int32_t inq_world_spellbook_tab_at(const struct inq_world *world, uint32_t vw, uint32_t vh,
                                   int32_t x, int32_t y);
bool inq_world_spellbook_train_at(const struct inq_world *world, uint32_t vw, uint32_t vh,
                                  int32_t x, int32_t y);
bool inq_world_has_ssbook_layout(const struct inq_world *world);
int32_t inq_world_skillbook_skill_id(const struct inq_world *world, size_t row);
int32_t inq_world_spellbook_detail_max_scroll(const struct inq_world *world, uint32_t vw, uint32_t vh);
int32_t inq_world_spellbook_detail_page_lines(const struct inq_world *world, uint32_t vw, uint32_t vh);

int32_t inq_world_dialogue_choice_at(const struct inq_world *world,
                                    uint32_t vw, uint32_t vh,
                                    int32_t x, int32_t y);
size_t inq_world_dialogue_choice_window(const struct inq_world *world,
                                        uint32_t vw, uint32_t vh,
                                        size_t *out_start, size_t *out_count);
int32_t inq_world_dialogue_max_scroll(const struct inq_world *world,
                                      uint32_t vw, uint32_t vh);
int32_t inq_world_journal_btn_at(const struct inq_world *world,
                                 uint32_t vw, uint32_t vh,
                                 int32_t x, int32_t y);
int32_t inq_world_journal_detail_max_scroll(const struct inq_world *world,
                                            uint32_t vw, uint32_t vh,
                                            int32_t scroll_offset);
int32_t inq_world_journal_detail_page_lines(const struct inq_world *world,
                                            uint32_t vw, uint32_t vh,
                                            int32_t scroll_offset);

enum inq_book_btn {
    INQ_BOOK_BTN_NONE = -1,
    INQ_BOOK_BTN_PREV = 0,
    INQ_BOOK_BTN_NEXT = 1,
    INQ_BOOK_BTN_CLOSE = 2
};

int32_t inq_world_book_btn_at(const struct inq_world *world, uint32_t vw, uint32_t vh,
                              int32_t x, int32_t y);
int32_t inq_world_book_max_scroll(const struct inq_world *world, uint32_t vw, uint32_t vh);
int32_t inq_world_book_page_lines(const struct inq_world *world, uint32_t vw, uint32_t vh);

enum inq_map_btn {
    INQ_MAP_BTN_NONE = -1,
    INQ_MAP_BTN_BACK = 1
};

/* Both fullscreen maps (local automap: map_mode == 0, world map: map_mode == 1)
 * expose only the bottom-left BACK button. INQ_OBJ_WORLDMAP transition exits
 * and the controller shortcut open the world map. */
int32_t inq_world_map_btn_at(const struct inq_world *world, uint32_t vw, uint32_t vh,
                             int32_t x, int32_t y);
bool inq_world_worldmap_target_at(struct inq_world *world, uint32_t vw, uint32_t vh,
                                  int32_t x, int32_t y,
                                  char *out_level, size_t out_cap);

bool inq_world_act_banner_ok_at(const struct inq_world *world, uint32_t vw, uint32_t vh,
                                int32_t x, int32_t y);
int32_t inq_world_act_banner_max_scroll(const struct inq_world *world, uint32_t vw, uint32_t vh);

enum inq_touch_btn {
    INQ_TOUCH_BTN_NONE = -1,
    INQ_TOUCH_BTN_CAST = 0,
    INQ_TOUCH_BTN_MAP = 1,
    INQ_TOUCH_BTN_SPELLS = 2,
    INQ_TOUCH_BTN_RUN = 3,
    INQ_TOUCH_BTN_STANCE = 4,
    INQ_TOUCH_BTN_MENU = 5,
    INQ_TOUCH_BTN_COUNT = 6
};

struct inq_world_ui_focus {
    bool controller_active;
    bool touch_active;
    bool side_borders_active;
    int32_t ui_screen;
    int32_t scroll_offset;
    int32_t focus_col;
    int32_t focus_row;
    bool drag_active;
    int32_t drag_x;
    int32_t drag_y;
    char drag_label[48];
};

int32_t inq_world_touch_btn_at(uint32_t vw, uint32_t vh, int32_t x, int32_t y);
int32_t inq_world_inv_drop_zone_at(const struct inq_world *world, uint32_t vw, uint32_t vh,
                                   int32_t x, int32_t y);
int32_t inq_world_modal_column_at(const struct inq_world *world, uint32_t vw, uint32_t vh,
                                  int32_t x, int32_t y);
bool inq_world_worldmap_pin_center(struct inq_world *world, uint32_t vw, uint32_t vh,
                                   const char *level_name, int32_t *out_x, int32_t *out_y);
void inq_world_render_input_overlay(struct inq_scene *scene, struct inq_world *world,
                                    uint32_t vw, uint32_t vh,
                                    const struct inq_world_ui_focus *focus);
size_t inq_world_panel_visible_rows(const struct inq_world *world, uint32_t vw, uint32_t vh,
                                    int32_t ui_screen, int32_t focus_col);

uint32_t inq_world_cursor_anim_phase(const struct inq_world *world,
                                     uint32_t vw, uint32_t vh,
                                     int32_t cursor_x, int32_t cursor_y,
                                     int32_t ui_screen, bool paused);

void inq_world_prewarm_sprites(struct inq_world *world, uint32_t vw, uint32_t vh,
                               uint32_t max_decodes, uint64_t budget_ns);
/* Call both async prewarm entry points on the world/render thread. */
void inq_world_prewarm_sprites_async(struct inq_world *world, uint32_t vw, uint32_t vh,
                                    uint32_t max_enqueue);
/* Returned views borrow pixels from the image cache. */
size_t inq_world_pump_prewarm(struct inq_world *world, size_t max_commits,
                             struct inq_surface_view *out_views, size_t max_views);
bool inq_world_has_prewarm_work(const struct inq_world *world);

bool inq_world_resolve_cursor_sprite(struct inq_world *world,
                                      uint32_t vw, uint32_t vh,
                                      int32_t cursor_x, int32_t cursor_y,
                                      int32_t ui_screen, bool paused,
                                      struct inq_surface_view *out_sv,
                                      int32_t *out_x, int32_t *out_y);

void inq_world_render_scene(struct inq_scene *scene,
                            struct inq_world *world,
                            uint32_t vw, uint32_t vh,
                            int32_t cursor_x, int32_t cursor_y,
                            int32_t ui_screen, bool paused,
                            int32_t scroll_offset,
                            inq_world_overlay_fn overlay_fn,
                            void *overlay_ctx);

uint64_t inq_world_visible_anim_hash(const struct inq_world *world,
                                     uint32_t vw, uint32_t vh);

void inq_world_render_cutscene_paused(struct inq_scene *scene, struct inq_world *world,
                                      uint32_t vw, uint32_t vh);

void inq_world_render_eternal_badge(struct inq_scene *scene, struct inq_world *world,
                                    uint32_t vw, uint32_t vh,
                                    const struct inq_eternal_state *eternal);

#endif
