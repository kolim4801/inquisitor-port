/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef INQ_INPUT_H
#define INQ_INPUT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "core/core.h"

/** Return the input module name. */
const char *inq_input_name(void);

/** Return the input API version. */
unsigned int inq_input_api_version(void);

#define INQ_INPUT_QUEUE_CAP 256u
#define INQ_MOD_SHIFT 1u
#define INQ_MOD_CTRL 2u
#define INQ_MAX_TOUCH_FINGERS 8u
#define INQ_TOUCH_DRAG_PX 12
#define INQ_MOUSE_DRAG_PX 8
#define INQ_TOUCH_LONG_PRESS_MS 450u
#define INQ_PAD_DEADZONE_DEFAULT 8000
#define INQ_PAD_TRIGGER_PRESS 16000
#define INQ_PAD_TRIGGER_RELEASE 10000
#define INQ_INPUT_PAD_REPEAT_MS 33u

enum inq_input_source {
    INQ_INPUT_KBM = 0,
    INQ_INPUT_CONTROLLER = 1,
    INQ_INPUT_TOUCH = 2
};

enum inq_cmd_kind {
    INQ_CMD_NONE = 0,
    INQ_CMD_MOVE_TO,
    INQ_CMD_MOVE_DIR,
    INQ_CMD_PRIMARY_ACTION,
    INQ_CMD_SECONDARY_ACTION,
    INQ_CMD_STOP_HOLD,
    INQ_CMD_DRAG_BEGIN,
    INQ_CMD_DRAG_MOVE,
    INQ_CMD_DRAG_END,
    INQ_CMD_SCROLL,
    INQ_CMD_HOTBAR_SLOT,
    INQ_CMD_PARTY_ATTACK,
    INQ_CMD_PARTY_FOLLOW,
    INQ_CMD_PARTY_GUARD,
    INQ_CMD_PARTY_HOLD,
    INQ_CMD_PAUSE_TOGGLE,
    INQ_CMD_MENU_CONFIRM,
    INQ_CMD_MENU_CANCEL,
    INQ_CMD_MENU_NAV,
    INQ_CMD_SCREEN_INVENTORY,
    INQ_CMD_SCREEN_JOURNAL,
    INQ_CMD_SCREEN_MAP,
    INQ_CMD_SCREEN_CHARACTER,
    INQ_CMD_SCREEN_SPELLS,
    INQ_CMD_SCREEN_SKILLS,
    INQ_CMD_SCREEN_NEXT_TAB,
    INQ_CMD_SCREEN_PREV_TAB,
    INQ_CMD_REPAIR,
    INQ_CMD_IDENTIFY,
    INQ_CMD_QUICKSAVE,
    INQ_CMD_QUICKLOAD,
    INQ_CMD_CURSOR_MOVE,
    INQ_CMD_TEXT_CHAR,
    INQ_CMD_TEXT_BACKSPACE,
    INQ_CMD_TEXT_CLEAR,
    INQ_CMD_STEALTH_TOGGLE,
    INQ_CMD_STEAL_TOGGLE,
    INQ_CMD_PARTY_HELP,
    INQ_CMD_COMBAT_STANCE,
    INQ_CMD_ATTACK_MODE,
    INQ_CMD_SKILL_DEFENSE,
    INQ_CMD_SKILL_STRIKE,
    INQ_CMD_MENU_ACTION,
    INQ_CMD_WEAPON_SET_CYCLE,
    INQ_CMD_QUICK_BELT,
    INQ_CMD_CENTER_CAMERA
};

/** Tick-stamped logical command consumed by sim and UI. */
struct inq_input_cmd {
    uint64_t tick;
    enum inq_input_source source;
    enum inq_cmd_kind kind;
    int32_t x;
    int32_t y;
    int32_t dx;
    int32_t dy;
    uint32_t param;
};

enum inq_raw_event_kind {
    INQ_RAW_KEY_DOWN = 0,
    INQ_RAW_KEY_UP,
    INQ_RAW_MOUSE_MOVE,
    INQ_RAW_MOUSE_DOWN,
    INQ_RAW_MOUSE_UP,
    INQ_RAW_MOUSE_WHEEL,
    INQ_RAW_TOUCH_DOWN,
    INQ_RAW_TOUCH_MOVE,
    INQ_RAW_TOUCH_UP,
    INQ_RAW_PAD_BUTTON_DOWN,
    INQ_RAW_PAD_BUTTON_UP,
    INQ_RAW_PAD_AXIS,
    INQ_RAW_PAD_REMOVED,
    INQ_RAW_FOCUS_LOST,
    INQ_RAW_TEXT_CHAR
};

enum inq_key_code {
    INQ_KEY_UNKNOWN = 0,
    INQ_KEY_1, INQ_KEY_2, INQ_KEY_3, INQ_KEY_4, INQ_KEY_5,
    INQ_KEY_6, INQ_KEY_7, INQ_KEY_8, INQ_KEY_9, INQ_KEY_0,
    INQ_KEY_A, INQ_KEY_B, INQ_KEY_C, INQ_KEY_D, INQ_KEY_F, INQ_KEY_G,
    INQ_KEY_I, INQ_KEY_J, INQ_KEY_M, INQ_KEY_R, INQ_KEY_Z,
    INQ_KEY_ESCAPE, INQ_KEY_SPACE, INQ_KEY_RETURN, INQ_KEY_TAB,
    INQ_KEY_UP, INQ_KEY_DOWN, INQ_KEY_LEFT, INQ_KEY_RIGHT,
    INQ_KEY_F5, INQ_KEY_F9,
    INQ_KEY_BACKSPACE,
    INQ_KEY_DELETE,
    INQ_KEY_E,
    INQ_KEY_H,
    INQ_KEY_X,
    INQ_KEY_T,
    INQ_KEY_V,
    INQ_KEY_Q,
    INQ_KEY_W, INQ_KEY_K,
    INQ_KEY_U, INQ_KEY_F1, INQ_KEY_F2, INQ_KEY_F3, INQ_KEY_F4,
    INQ_KEY_S, INQ_KEY_HOME, INQ_KEY_F6, INQ_KEY_PAGEUP, INQ_KEY_PAGEDOWN, INQ_KEY_P
};

enum inq_mouse_button {
    INQ_MOUSE_NONE = 0,
    INQ_MOUSE_LEFT = 1,
    INQ_MOUSE_RIGHT = 2,
    INQ_MOUSE_MIDDLE = 3
};

enum inq_pad_button {
    INQ_PAD_BTN_INVALID = 0,
    INQ_PAD_BTN_A, INQ_PAD_BTN_B, INQ_PAD_BTN_X, INQ_PAD_BTN_Y,
    INQ_PAD_BTN_BACK, INQ_PAD_BTN_START, INQ_PAD_BTN_LB, INQ_PAD_BTN_RB,
    INQ_PAD_BTN_DPAD_UP, INQ_PAD_BTN_DPAD_DOWN,
    INQ_PAD_BTN_DPAD_LEFT, INQ_PAD_BTN_DPAD_RIGHT,
    INQ_PAD_BTN_LSTICK, INQ_PAD_BTN_RSTICK
};

enum inq_pad_axis {
    INQ_PAD_AXIS_INVALID = 0,
    INQ_PAD_AXIS_LX, INQ_PAD_AXIS_LY,
    INQ_PAD_AXIS_RX, INQ_PAD_AXIS_RY,
    INQ_PAD_AXIS_LT, INQ_PAD_AXIS_RT
};

struct inq_raw_event {
    enum inq_raw_event_kind kind;
    uint64_t tick;
    uint64_t now_ms;
    bool is_synthetic_touch_mouse;
    bool has_touch_norm;
    int32_t x;
    int32_t y;
    int32_t dx;
    int32_t dy;
    int64_t touch_id;
    int64_t finger_id;
    uint16_t touch_x_q16;
    uint16_t touch_y_q16;
    int32_t pad_id;
    int16_t axis_val;
    uint32_t code;
    uint32_t mods;
};

struct inq_input_viewport {
    uint32_t logical_w;
    uint32_t logical_h;
    uint32_t window_w;
    uint32_t window_h;
    int32_t dst_x;
    int32_t dst_y;
    uint32_t dst_w;
    uint32_t dst_h;
};

struct inq_touch_slot {
    bool active;
    bool dragging;
    bool drag_suppressed;
    bool long_press_fired;
    bool multi_touch_gesture;
    int64_t touch_id;
    int64_t finger_id;
    int32_t start_x;
    int32_t start_y;
    int32_t cur_x;
    int32_t cur_y;
    uint64_t down_ms;
};

struct inq_input_router {
    struct inq_input_viewport viewport;
    struct inq_input_cmd queue[INQ_INPUT_QUEUE_CAP];
    size_t q_head;
    size_t q_count;
    uint64_t last_tick;
    enum inq_input_source active_source;
    bool ui_mode;
    bool text_input_mode;
    bool ime_composing;
    char ime_preedit[64];
    bool has_active_pad;
    int32_t active_pad_id;
    bool pad_move_dir_nonzero;
    int32_t cursor_x;
    int32_t cursor_y;
    float pad_cursor_rem_x;
    float pad_cursor_rem_y;
    int16_t pad_deadzone;
    uint32_t active_hotbar_slot;
    bool left_down;
    bool left_down_shift;
    bool left_drag_active;
    bool left_drag_suppressed;
    int32_t left_down_x;
    int32_t left_down_y;
    int32_t left_cur_x;
    int32_t left_cur_y;
    bool lt_down;
    bool rt_down;
    int16_t pad_lx;
    int16_t pad_ly;
    int16_t pad_emitted_lx;
    int16_t pad_emitted_ly;
    int16_t pad_raw_rx;
    int16_t pad_raw_ry;
    int16_t pad_rx;
    int16_t pad_ry;
    int8_t pad_ui_nav_x;
    int8_t pad_ui_nav_y;
    struct inq_touch_slot fingers[INQ_MAX_TOUCH_FINGERS];
    bool two_finger_active;
    bool two_finger_scrolled;
    bool two_finger_moved;
    int32_t two_finger_start_x;
    int32_t two_finger_start_y;
    int32_t two_finger_mid_x;
    int32_t two_finger_mid_y;
    uint64_t dedup_dropped_count;
    uint64_t dropped_cmd_count;
    bool pad_repeat_armed;
    uint64_t next_pad_update_ms;
    uint64_t next_drag_update_ms;
};

/** Initialize router state for logical_w x logical_h (defaults 800x600 if 0). */
void inq_input_init(struct inq_input_router *r, uint32_t logical_w, uint32_t logical_h);

/** Set logical viewport, window size, and target rect for coordinate mapping. */
void inq_input_set_viewport(struct inq_input_router *r, uint32_t logical_w,
                            uint32_t logical_h, uint32_t window_w, uint32_t window_h,
                            int32_t dst_x, int32_t dst_y,
                            uint32_t dst_w, uint32_t dst_h);

/** Toggle UI menu navigation mode vs. isometric gameplay mode. */
void inq_input_set_ui_mode(struct inq_input_router *r, bool ui_mode);
void inq_input_set_text_mode(struct inq_input_router *r, bool enabled);
const char *inq_input_ime_preedit(const struct inq_input_router *r);

/** Map window coordinates into clamped logical viewport coordinates. */
bool inq_input_map_window_point(const struct inq_input_router *r, int32_t win_x,
                                int32_t win_y, int32_t *out_x, int32_t *out_y);

/** Translate and queue one logical/raw input event. */
bool inq_input_push_raw(struct inq_input_router *r, const struct inq_raw_event *ev);

/** Advance time-dependent touch (long-press) and analog stick cursor/scroll state. */
void inq_input_update(struct inq_input_router *r, uint64_t tick, uint64_t now_ms);

/** Advance only time-based input timers whose deadlines are due at or before now_ms. */
void inq_input_update_due(struct inq_input_router *r, uint64_t tick, uint64_t now_ms);

/** Return next monotonic ns deadline for active time-based input (long-press/analog), or UINT64_MAX if none. */
uint64_t inq_input_next_timer_ns(const struct inq_input_router *r, uint64_t now_ns);

/**
 * Translate an SDL event with SDL_TOUCH_MOUSEID dedup.
 * sdl_event_ptr is a borrowed const SDL_Event *. The caller retains ownership
 * of SDL-allocated payloads such as drop.file and editExt.text, which platform.c
 * frees in free_event_payload().
 */
bool inq_input_feed_sdl_event(struct inq_input_router *r, const void *sdl_event_ptr,
                              uint64_t tick, uint64_t now_ms);

/** Pop oldest queued command; return false when empty. */
bool inq_input_pop(struct inq_input_router *r, struct inq_input_cmd *out);

/** Return number of commands waiting in the queue. */
size_t inq_input_queue_len(const struct inq_input_router *r);

/** Hash one command in canonical little-endian byte order. */
void inq_input_cmd_hash(const struct inq_input_cmd *cmd, struct inq_hash64 *h);

#endif /* INQ_INPUT_H */
