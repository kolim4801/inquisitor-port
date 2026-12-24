/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef INQ_SIDE_BORDERS_H
#define INQ_SIDE_BORDERS_H
#include "render/display_layout.h"
#define INQ_BORDER_MAX_BTNS 16

enum inq_border_context { INQ_BORDER_CTX_GAMEPLAY = 0, INQ_BORDER_CTX_MODAL, INQ_BORDER_CTX_CUTSCENE, INQ_BORDER_CTX_FRONTEND };
enum inq_border_action {
    INQ_BORDER_ACT_NONE = 0, INQ_BORDER_ACT_TOGGLE_PAUSE, INQ_BORDER_ACT_TOGGLE_RUN,
    INQ_BORDER_ACT_CYCLE_STANCE, INQ_BORDER_ACT_TOGGLE_STEALTH, INQ_BORDER_ACT_CYCLE_PARTY_STANCE,
    INQ_BORDER_ACT_TOGGLE_MAP, INQ_BORDER_ACT_TOGGLE_SPELLS, INQ_BORDER_ACT_DEFEND,
    INQ_BORDER_ACT_STRIKE_OR_STEAL, INQ_BORDER_ACT_QUICKSAVE, INQ_BORDER_ACT_TOGGLE_TAP_RMB,
    INQ_BORDER_ACT_QUICK_CAST, INQ_BORDER_ACT_OPEN_SAVE, INQ_BORDER_ACT_OPEN_MENU,
    INQ_BORDER_ACT_CYCLE_STYLE, INQ_BORDER_ACT_TOGGLE_CRT_CURVE, INQ_BORDER_ACT_CYCLE_BORDERS,
    INQ_BORDER_ACT_CLOSE_MODAL, INQ_BORDER_ACT_NEXT_TAB, INQ_BORDER_ACT_SCROLL_UP,
    INQ_BORDER_ACT_SCROLL_DOWN, INQ_BORDER_ACT_SKIP_CUTSCENE, INQ_BORDER_ACT_BACK,
    INQ_BORDER_ACT_LOOT_NEARBY, INQ_BORDER_ACT_TOGGLE_MINIMAP,
    INQ_BORDER_ACT_TOGGLE_RADIAL, INQ_BORDER_ACT_OPEN_ETERNAL_HUB
};
enum inq_border_touch_phase { INQ_BORDER_TOUCH_DOWN = 0, INQ_BORDER_TOUCH_MOVE, INQ_BORDER_TOUCH_UP };
struct inq_border_state {
    enum inq_border_context context;
    enum inq_border_mode mode;
    struct inq_display_opts display_opts;
    bool paused, running, stealth, tap_rmb, video_paused, fe_can_back;
    bool eternal_mode;
    uint8_t player_class, combat_stance, party_stance, active_source;
    int32_t hp, hp_max, mp, mp_max, ui_screen, fe_screen;
    int32_t game_w, game_h, border_px_w, border_px_h;
};
struct inq_border_button {
    int32_t x, y, w, h;
    enum inq_border_action action;
    char label[16], sub[16];
    bool lit;
};
struct inq_side_borders {
    uint8_t *left_rgba, *right_rgba;
    int32_t panel_w, panel_h;
    uint32_t generation;
    uint64_t state_hash;
    struct inq_border_button buttons[2][INQ_BORDER_MAX_BTNS];
    size_t button_counts[2];
    int32_t stick_cx, stick_cy, stick_radius;
    bool stick_active, stick_is_mouse;
    int64_t stick_touch_id, stick_finger_id;
    int8_t stick_dx, stick_dy;
    float stick_nx, stick_ny;
    int8_t pressed_side, pressed_idx;
    bool pressed_is_mouse;
    int64_t pressed_tid, pressed_fid;
};
void inq_side_borders_init(struct inq_side_borders *sb);
void inq_side_borders_destroy(struct inq_side_borders *sb);
bool inq_side_borders_update(struct inq_side_borders *sb, const struct inq_border_state *st);
size_t inq_side_borders_button_count(const struct inq_side_borders *sb, enum inq_display_region region);
const struct inq_border_button *inq_side_borders_button_at(const struct inq_side_borders *sb, enum inq_display_region region, size_t index);
bool inq_side_borders_pointer_mouse(struct inq_side_borders *sb, enum inq_display_region region, double local_x, double local_y, bool down, bool up, enum inq_border_action *out_action, bool *out_stick_changed, int8_t *out_dx, int8_t *out_dy);
bool inq_side_borders_pointer_touch(struct inq_side_borders *sb, int64_t touch_id, int64_t finger_id, enum inq_display_region region, double local_x, double local_y, enum inq_border_touch_phase phase, enum inq_border_action *out_action, bool *out_stick_changed, int8_t *out_dx, int8_t *out_dy);
void inq_side_borders_cancel(struct inq_side_borders *sb, bool *out_stick_changed, int8_t *out_dx, int8_t *out_dy);
#endif
