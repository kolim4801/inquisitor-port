/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "input.h"

#include <SDL.h>
#include <math.h>
#include <string.h>

const char *inq_input_name(void)
{
    return "input";
}

unsigned int inq_input_api_version(void)
{
    return 2u;
}

static bool handle_touch_event(struct inq_input_router *r,
                               const struct inq_raw_event *ev);

static int32_t clamp_i32(int64_t v, int32_t lo, int32_t hi)
{
    if (v < (int64_t)lo) return lo;
    if (v > (int64_t)hi) return hi;
    return (int32_t)v;
}

static size_t reserved_slots(const struct inq_input_router *r)
{
    size_t n = (r->left_drag_active ? 1u : 0u) + (r->pad_move_dir_nonzero ? 1u : 0u);
    for (size_t i = 0u; i < INQ_MAX_TOUCH_FINGERS; ++i) {
        if (r->fingers[i].active && r->fingers[i].dragging) ++n;
    }
    return n;
}

static bool emit_cmd_raw(struct inq_input_router *r, uint64_t tick,
                         enum inq_input_source src, enum inq_cmd_kind kind,
                         int32_t x, int32_t y, int32_t dx, int32_t dy, uint32_t param)
{
    if (r->q_count >= INQ_INPUT_QUEUE_CAP) {
        r->dropped_cmd_count++;
        return false;
    }
    size_t idx = (r->q_head + r->q_count) % INQ_INPUT_QUEUE_CAP;
    struct inq_input_cmd *c = &r->queue[idx];
    c->tick = tick;
    c->source = src;
    c->kind = kind;
    c->x = x;
    c->y = y;
    c->dx = dx;
    c->dy = dy;
    c->param = param;
    r->q_count++;
    return true;
}

static bool emit_cmd_begin_lifecycle(struct inq_input_router *r, uint64_t tick,
                                     enum inq_input_source src, enum inq_cmd_kind kind,
                                     int32_t x, int32_t y, int32_t dx, int32_t dy, uint32_t param)
{
    if (r->q_count + reserved_slots(r) + 2u > INQ_INPUT_QUEUE_CAP) {
        r->dropped_cmd_count++;
        return false;
    }
    return emit_cmd_raw(r, tick, src, kind, x, y, dx, dy, param);
}

static bool emit_cmd_end_lifecycle(struct inq_input_router *r, uint64_t tick,
                                   enum inq_input_source src, enum inq_cmd_kind kind,
                                   int32_t x, int32_t y, int32_t dx, int32_t dy, uint32_t param)
{
    /* Caller must have already cleared its lifecycle active flag before calling. */
    return emit_cmd_raw(r, tick, src, kind, x, y, dx, dy, param);
}

static int8_t axis_dir(int16_t v);
static bool emit_cmd(struct inq_input_router *r, uint64_t tick,
                     enum inq_input_source src, enum inq_cmd_kind kind,
                     int32_t x, int32_t y, int32_t dx, int32_t dy, uint32_t param);
static bool sync_pad_move_dir(struct inq_input_router *r, uint64_t tick);

void inq_input_init(struct inq_input_router *r, uint32_t logical_w, uint32_t logical_h)
{
    if (!r) return;
    memset(r, 0, sizeof *r);
    uint32_t lw = (logical_w > 0u && logical_w <= 16384u) ? logical_w : 800u;
    uint32_t lh = (logical_h > 0u && logical_h <= 16384u) ? logical_h : 600u;
    r->viewport.logical_w = lw;
    r->viewport.logical_h = lh;
    r->viewport.window_w = lw;
    r->viewport.window_h = lh;
    r->viewport.dst_w = lw;
    r->viewport.dst_h = lh;
    r->pad_deadzone = INQ_PAD_DEADZONE_DEFAULT;
    r->cursor_x = (int32_t)(lw / 2u);
    r->cursor_y = (int32_t)(lh / 2u);
}

void inq_input_set_viewport(struct inq_input_router *r, uint32_t logical_w,
                            uint32_t logical_h, uint32_t window_w, uint32_t window_h,
                            int32_t dst_x, int32_t dst_y,
                            uint32_t dst_w, uint32_t dst_h)
{
    if (!r || logical_w == 0u || logical_h == 0u ||
        logical_w > 16384u || logical_h > 16384u ||
        window_w == 0u || window_h == 0u || window_w > 65536u || window_h > 65536u ||
        dst_w == 0u || dst_h == 0u || dst_w > 65536u || dst_h > 65536u) {
        return;
    }
    r->viewport.logical_w = logical_w;
    r->viewport.logical_h = logical_h;
    r->viewport.window_w = window_w;
    r->viewport.window_h = window_h;
    r->viewport.dst_x = dst_x;
    r->viewport.dst_y = dst_y;
    r->viewport.dst_w = dst_w;
    r->viewport.dst_h = dst_h;
    r->cursor_x = clamp_i32(r->cursor_x, 0, (int32_t)logical_w - 1);
    r->cursor_y = clamp_i32(r->cursor_y, 0, (int32_t)logical_h - 1);
}

static bool sync_pad_move_dir(struct inq_input_router *r, uint64_t tick)
{
    int16_t tx = (r->ui_mode || !r->has_active_pad) ? (int16_t)0 : r->pad_lx;
    int16_t ty = (r->ui_mode || !r->has_active_pad) ? (int16_t)0 : r->pad_ly;
    if (tx == r->pad_emitted_lx && ty == r->pad_emitted_ly)
        return true;
    if (tx == 0 && ty == 0) {
        r->pad_emitted_lx = 0;
        r->pad_emitted_ly = 0;
        if (r->pad_move_dir_nonzero) {
            r->pad_move_dir_nonzero = false;
            return emit_cmd_end_lifecycle(r, tick, INQ_INPUT_CONTROLLER,
                                          INQ_CMD_MOVE_DIR, r->cursor_x, r->cursor_y,
                                          0, 0, 0u);
        }
        return true;
    }
    if (!r->pad_move_dir_nonzero) {
        if (emit_cmd_begin_lifecycle(r, tick, INQ_INPUT_CONTROLLER,
                                     INQ_CMD_MOVE_DIR, r->cursor_x, r->cursor_y,
                                     tx, ty, 0u)) {
            r->pad_move_dir_nonzero = true;
            r->pad_emitted_lx = tx;
            r->pad_emitted_ly = ty;
            return true;
        }
        return false;
    }
    if (emit_cmd(r, tick, INQ_INPUT_CONTROLLER, INQ_CMD_MOVE_DIR,
                 r->cursor_x, r->cursor_y, tx, ty, 0u)) {
        r->pad_emitted_lx = tx;
        r->pad_emitted_ly = ty;
        return true;
    }
    return false;
}

void inq_input_set_ui_mode(struct inq_input_router *r, bool ui_mode)
{
    if (!r || r->ui_mode == ui_mode) return;
    r->ui_mode = ui_mode;
    if (ui_mode) {
        r->pad_ui_nav_x = axis_dir(r->pad_lx);
        r->pad_ui_nav_y = axis_dir(r->pad_ly);
    } else {
        r->pad_ui_nav_x = 0;
        r->pad_ui_nav_y = 0;
    }
    (void)sync_pad_move_dir(r, r->last_tick);
}

void inq_input_set_text_mode(struct inq_input_router *r, bool enabled)
{
    if (r) {
        r->text_input_mode = enabled;
        if (!enabled) {
            r->ime_composing = false;
            r->ime_preedit[0] = '\0';
        }
    }
}

const char *inq_input_ime_preedit(const struct inq_input_router *r)
{
    return (r && r->text_input_mode && r->ime_composing) ? r->ime_preedit : "";
}

static int32_t scale_axis(int64_t rel, uint32_t dst_dim, uint32_t logical_dim)
{
    if (logical_dim <= 1u || dst_dim <= 1u) return 0;
    int64_t scaled = (dst_dim < logical_dim)
                   ? (rel * (int64_t)(logical_dim - 1u)) / (int64_t)(dst_dim - 1u)
                   : (rel * (int64_t)logical_dim) / (int64_t)dst_dim;
    return clamp_i32(scaled, 0, (int32_t)logical_dim - 1);
}

bool inq_input_map_window_point(const struct inq_input_router *r, int32_t win_x,
                                int32_t win_y, int32_t *out_x, int32_t *out_y)
{
    if (!r || !out_x || !out_y || r->viewport.logical_w == 0u ||
        r->viewport.logical_h == 0u || r->viewport.dst_w == 0u ||
        r->viewport.dst_h == 0u) {
        return false;
    }
    int64_t rx = clamp_i32((int64_t)win_x - (int64_t)r->viewport.dst_x,
                           0, (int32_t)r->viewport.dst_w - 1);
    int64_t ry = clamp_i32((int64_t)win_y - (int64_t)r->viewport.dst_y,
                           0, (int32_t)r->viewport.dst_h - 1);
    *out_x = scale_axis(rx, r->viewport.dst_w, r->viewport.logical_w);
    *out_y = scale_axis(ry, r->viewport.dst_h, r->viewport.logical_h);
    return true;
}

static bool emit_cmd(struct inq_input_router *r, uint64_t tick,
                     enum inq_input_source src, enum inq_cmd_kind kind,
                     int32_t x, int32_t y, int32_t dx, int32_t dy, uint32_t param)
{
    if (r->q_count + reserved_slots(r) >= INQ_INPUT_QUEUE_CAP) {
        r->dropped_cmd_count++;
        return false;
    }
    return emit_cmd_raw(r, tick, src, kind, x, y, dx, dy, param);
}

static bool is_valid_text_cp(uint32_t cp)
{
    return cp >= 0x20u && cp <= 0x10FFFFu &&
           !(cp >= 0x7Fu && cp <= 0x9Fu) &&
           !(cp >= 0xD800u && cp <= 0xDFFFu);
}

static bool decode_utf8_next(const char *s, size_t cap, size_t *pos, uint32_t *out_cp)
{
    uint32_t lead;
    uint32_t cp, minimum;
    size_t length;

    if (!s || !pos || !out_cp || *pos >= cap) return false;
    lead = (unsigned char)s[*pos];
    if (lead == 0u) return false;
    if (lead <= 0x7Fu) {
        cp = lead;
        minimum = 0u;
        length = 1u;
    } else if (lead >= 0xC2u && lead <= 0xDFu) {
        cp = lead & 0x1Fu;
        minimum = 0x80u;
        length = 2u;
    } else if (lead >= 0xE0u && lead <= 0xEFu) {
        cp = lead & 0x0Fu;
        minimum = 0x800u;
        length = 3u;
    } else if (lead >= 0xF0u && lead <= 0xF4u) {
        cp = lead & 0x07u;
        minimum = 0x10000u;
        length = 4u;
    } else {
        return false;
    }

    if (length > cap - *pos) return false;
    for (size_t i = 1u; i < length; ++i) {
        uint32_t byte = (unsigned char)s[*pos + i];
        if (byte < 0x80u || byte > 0xBFu) return false;
        cp = (cp << 6) | (byte & 0x3Fu);
    }
    if (cp < minimum || cp > 0x10FFFFu ||
        (cp >= 0xD800u && cp <= 0xDFFFu)) return false;

    *pos += length;
    *out_cp = cp;
    return true;
}

static void set_ime_preedit(struct inq_input_router *r, const char *text, size_t cap)
{
    r->ime_preedit[0] = '\0';
    r->ime_composing = false;
    if (!text || cap == 0u || text[0] == '\0') return;

    size_t pos = 0u;
    size_t out = 0u;
    while (pos < cap) {
        size_t prev = pos;
        uint32_t cp;
        if (!decode_utf8_next(text, cap, &pos, &cp)) break;
        if (!is_valid_text_cp(cp)) continue;
        if (out + (pos - prev) >= sizeof r->ime_preedit) break;
        memcpy(r->ime_preedit + out, text + prev, pos - prev);
        out += pos - prev;
    }
    r->ime_preedit[out] = '\0';
    r->ime_composing = (out > 0u);
}

static bool handle_key_event(struct inq_input_router *r, const struct inq_raw_event *ev)
{
    if (ev->code == (uint32_t)INQ_KEY_UNKNOWN) return true;
    r->active_source = INQ_INPUT_KBM;
    if (ev->kind == INQ_RAW_KEY_UP) return true;
    if (r->text_input_mode) {
        if (r->ime_composing) return true;
        switch ((enum inq_key_code)ev->code) {
        case INQ_KEY_BACKSPACE:
            return emit_cmd(r, ev->tick, INQ_INPUT_KBM, INQ_CMD_TEXT_BACKSPACE,
                            r->cursor_x, r->cursor_y, 0, 0, 0u);
        case INQ_KEY_DELETE:
            return emit_cmd(r, ev->tick, INQ_INPUT_KBM, INQ_CMD_TEXT_CLEAR,
                            r->cursor_x, r->cursor_y, 0, 0, 0u);
        case INQ_KEY_ESCAPE: case INQ_KEY_RETURN: case INQ_KEY_TAB:
        case INQ_KEY_UP: case INQ_KEY_DOWN: case INQ_KEY_LEFT: case INQ_KEY_RIGHT:
            break;
        default:
            return true;
        }
    }
    enum inq_cmd_kind kind = INQ_CMD_NONE;
    int32_t dx = 0, dy = 0;
    uint32_t param = 0u;
    bool set_hotbar = false;
    switch ((enum inq_key_code)ev->code) {
    case INQ_KEY_1: case INQ_KEY_2: case INQ_KEY_3: case INQ_KEY_4: case INQ_KEY_5:
    case INQ_KEY_6: case INQ_KEY_7: case INQ_KEY_8: case INQ_KEY_9:
        kind = INQ_CMD_HOTBAR_SLOT;
        param = ev->code - (uint32_t)INQ_KEY_1;
        set_hotbar = true;
        break;
    case INQ_KEY_0:
        kind = INQ_CMD_HOTBAR_SLOT;
        param = 9u;
        set_hotbar = true;
        break;
    case INQ_KEY_A: kind = INQ_CMD_PARTY_ATTACK; break;
    case INQ_KEY_U: kind = INQ_CMD_WEAPON_SET_CYCLE; break;
    case INQ_KEY_F1: case INQ_KEY_F2: case INQ_KEY_F3: case INQ_KEY_F4:
        kind = INQ_CMD_QUICK_BELT;
        param = ev->code - (uint32_t)INQ_KEY_F1;
        break;
    case INQ_KEY_F6:
        kind = INQ_CMD_QUICK_BELT;
        param = 5u;
        break;
    case INQ_KEY_F: kind = INQ_CMD_PARTY_FOLLOW; break;
    case INQ_KEY_G: kind = INQ_CMD_PARTY_GUARD; break;
    case INQ_KEY_Z: kind = INQ_CMD_PARTY_HOLD; break;
    case INQ_KEY_X: kind = INQ_CMD_PARTY_HELP; break;
    case INQ_KEY_T: kind = INQ_CMD_COMBAT_STANCE; break;
    case INQ_KEY_V: kind = INQ_CMD_ATTACK_MODE; break;
    case INQ_KEY_P: kind = INQ_CMD_SKILL_DEFENSE; break;
    case INQ_KEY_W: kind = INQ_CMD_SKILL_STRIKE; break;
    case INQ_KEY_I: kind = INQ_CMD_SCREEN_INVENTORY; break;
    case INQ_KEY_Q: case INQ_KEY_J: kind = INQ_CMD_SCREEN_JOURNAL; break;
    case INQ_KEY_M: kind = INQ_CMD_SCREEN_MAP; break;
    case INQ_KEY_R: kind = INQ_CMD_REPAIR; break;
    case INQ_KEY_D: kind = INQ_CMD_IDENTIFY; break;
    case INQ_KEY_C: kind = INQ_CMD_SCREEN_CHARACTER; break;
    case INQ_KEY_B: case INQ_KEY_S: kind = INQ_CMD_SCREEN_SPELLS; break;
    case INQ_KEY_K: kind = INQ_CMD_SCREEN_SKILLS; break;
    case INQ_KEY_H: kind = INQ_CMD_STEALTH_TOGGLE; break;
    case INQ_KEY_E: kind = INQ_CMD_STEAL_TOGGLE; break;
    case INQ_KEY_ESCAPE: kind = INQ_CMD_PAUSE_TOGGLE; break;
    case INQ_KEY_SPACE: kind = INQ_CMD_STOP_HOLD; break;
    case INQ_KEY_RETURN: kind = INQ_CMD_MENU_CONFIRM; break;
    case INQ_KEY_TAB: kind = INQ_CMD_SCREEN_NEXT_TAB; break;
    case INQ_KEY_UP: kind = INQ_CMD_MENU_NAV; dy = -1; break;
    case INQ_KEY_DOWN: kind = INQ_CMD_MENU_NAV; dy = 1; break;
    case INQ_KEY_LEFT: kind = INQ_CMD_MENU_NAV; dx = -1; break;
    case INQ_KEY_RIGHT: kind = INQ_CMD_MENU_NAV; dx = 1; break;
    case INQ_KEY_F5: kind = INQ_CMD_QUICKSAVE; break;
    case INQ_KEY_F9: kind = INQ_CMD_QUICKLOAD; break;
    case INQ_KEY_HOME: kind = INQ_CMD_CENTER_CAMERA; break;
    case INQ_KEY_PAGEUP:
        if (r->ui_mode) { kind = INQ_CMD_SCROLL; dy = 3; }
        else return true;
        break;
    case INQ_KEY_PAGEDOWN:
        if (r->ui_mode) { kind = INQ_CMD_SCROLL; dy = -3; }
        else return true;
        break;
    default: return true;
    }
    bool ok = emit_cmd(r, ev->tick, INQ_INPUT_KBM, kind, r->cursor_x, r->cursor_y, dx, dy, param);
    if (ok && set_hotbar) r->active_hotbar_slot = param;
    return ok;
}

static bool handle_mouse_event(struct inq_input_router *r, const struct inq_raw_event *ev)
{
    int32_t lx = r->cursor_x, ly = r->cursor_y;
    r->active_source = INQ_INPUT_KBM;
    if (ev->kind == INQ_RAW_MOUSE_WHEEL) {
        return emit_cmd(r, ev->tick, INQ_INPUT_KBM, INQ_CMD_SCROLL,
                        lx, ly, ev->dx, ev->dy, 0u);
    }
    if (!inq_input_map_window_point(r, ev->x, ev->y, &lx, &ly))
        return false;
    int32_t dx = lx - r->cursor_x;
    int32_t dy = ly - r->cursor_y;

    if (ev->kind == INQ_RAW_MOUSE_DOWN) {
        r->cursor_x = lx;
        r->cursor_y = ly;
        if (ev->code == INQ_MOUSE_LEFT) {
            if (r->left_drag_active) {
                r->left_drag_active = false;
                (void)emit_cmd_end_lifecycle(r, ev->tick, INQ_INPUT_KBM,
                                             INQ_CMD_DRAG_END, r->left_cur_x, r->left_cur_y,
                                             0, 0, r->left_down_shift ? 2u : 0u);
            }
            r->left_down_shift = (ev->mods & INQ_MOD_SHIFT) != 0u;
            r->left_down = true;
            r->left_drag_suppressed = false;
            r->left_down_x = lx;
            r->left_down_y = ly;
            r->left_cur_x = lx;
            r->left_cur_y = ly;
            return true;
        }
        if (ev->code == INQ_MOUSE_RIGHT) {
            return emit_cmd(r, ev->tick, INQ_INPUT_KBM, INQ_CMD_SECONDARY_ACTION,
                            lx, ly, 0, 0, r->ui_mode ? 1u : 0u);
        }
        return true;
    }
    if (ev->kind == INQ_RAW_MOUSE_MOVE) {
        if (r->left_down) {
            r->cursor_x = lx;
            r->cursor_y = ly;
            if (r->left_drag_suppressed) return true;
            if (!r->left_drag_active) {
                int64_t ddx = (int64_t)lx - (int64_t)r->left_down_x;
                int64_t ddy = (int64_t)ly - (int64_t)r->left_down_y;
                if (ddx * ddx + ddy * ddy >= (int64_t)INQ_MOUSE_DRAG_PX * INQ_MOUSE_DRAG_PX) {
                    if (emit_cmd_begin_lifecycle(r, ev->tick, INQ_INPUT_KBM, INQ_CMD_DRAG_BEGIN,
                                                 r->left_down_x, r->left_down_y, 0, 0,
                                                 r->left_down_shift ? 2u : 0u)) {
                        r->left_drag_active = true;
                        r->next_drag_update_ms = ev->now_ms + 66u;
                        r->left_cur_x = r->left_down_x;
                        r->left_cur_y = r->left_down_y;
                        if (emit_cmd(r, ev->tick, INQ_INPUT_KBM, INQ_CMD_DRAG_MOVE,
                                     lx, ly, (int32_t)ddx, (int32_t)ddy,
                                     r->left_down_shift ? 2u : 0u)) {
                            r->left_cur_x = lx;
                            r->left_cur_y = ly;
                        }
                        return true;
                    }
                    r->left_drag_suppressed = true;
                    return false;
                }
                r->left_cur_x = lx;
                r->left_cur_y = ly;
                return true;
            }
            int32_t mdx = lx - r->left_cur_x;
            int32_t mdy = ly - r->left_cur_y;
            if (mdx != 0 || mdy != 0) {
                if (emit_cmd(r, ev->tick, INQ_INPUT_KBM, INQ_CMD_DRAG_MOVE,
                             lx, ly, mdx, mdy, r->left_down_shift ? 2u : 0u)) {
                    r->left_cur_x = lx;
                    r->left_cur_y = ly;
                    return true;
                }
                return false;
            }
            return true;
        }
        if (dx != 0 || dy != 0) {
            if (emit_cmd(r, ev->tick, INQ_INPUT_KBM, INQ_CMD_CURSOR_MOVE, lx, ly, dx, dy, 0u)) {
                r->cursor_x = lx;
                r->cursor_y = ly;
                return true;
            }
            return false;
        }
        return true;
    }
    if (ev->kind == INQ_RAW_MOUSE_UP) {
        r->cursor_x = lx;
        r->cursor_y = ly;
    }
    if (ev->kind == INQ_RAW_MOUSE_UP && ev->code == INQ_MOUSE_LEFT && r->left_down) {
        bool was_drag = r->left_drag_active;
        bool was_suppressed = r->left_drag_suppressed;
        bool shift = r->left_down_shift || ((ev->mods & INQ_MOD_SHIFT) != 0u);
        uint32_t sp = r->left_down_shift ? 2u : 0u;
        r->left_down_shift = false;
        r->left_down = false;
        r->left_drag_active = false;
        r->next_drag_update_ms = 0u;
        r->left_drag_suppressed = false;
        if (was_drag) {
            return emit_cmd_end_lifecycle(r, ev->tick, INQ_INPUT_KBM, INQ_CMD_DRAG_END,
                                          lx, ly, lx - r->left_cur_x, ly - r->left_cur_y, sp);
        }
        if (was_suppressed) return true;
        int64_t ddx = (int64_t)lx - (int64_t)r->left_down_x;
        int64_t ddy = (int64_t)ly - (int64_t)r->left_down_y;
        if (ddx * ddx + ddy * ddy >= (int64_t)INQ_MOUSE_DRAG_PX * INQ_MOUSE_DRAG_PX) {
            if (emit_cmd_begin_lifecycle(r, ev->tick, INQ_INPUT_KBM, INQ_CMD_DRAG_BEGIN,
                                         r->left_down_x, r->left_down_y, 0, 0, sp)) {
                r->left_drag_active = true;
                bool moved = emit_cmd(r, ev->tick, INQ_INPUT_KBM, INQ_CMD_DRAG_MOVE,
                                      lx, ly, (int32_t)ddx, (int32_t)ddy, sp);
                r->left_drag_active = false;
                return emit_cmd_end_lifecycle(r, ev->tick, INQ_INPUT_KBM, INQ_CMD_DRAG_END,
                                              lx, ly, moved ? 0 : (int32_t)ddx,
                                              moved ? 0 : (int32_t)ddy, sp);
            }
            return true;
        }
        return emit_cmd(r, ev->tick, INQ_INPUT_KBM, INQ_CMD_PRIMARY_ACTION,
                        lx, ly, 0, 0, (r->ui_mode ? 1u : 0u) | (shift ? 2u : 0u));
    }
    return true;
}

static int16_t filter_axis(int16_t raw, int16_t deadzone)
{
    int32_t v = (int32_t)raw;
    int32_t dz = (deadzone > 0) ? (int32_t)deadzone : 0;
    return (v > -dz && v < dz) ? (int16_t)0 : raw;
}

static int8_t axis_dir(int16_t v)
{
    if (v >= 16384) return 1;
    if (v <= -16384) return -1;
    return 0;
}

static void filter_stick_radial(int16_t *x, int16_t *y, int16_t deadzone)
{
    float fx = (float)*x / 32767.0f;
    float fy = (float)*y / 32767.0f;
    float norm = sqrtf(fx * fx + fy * fy);
    float dz = (deadzone > 0) ? (float)deadzone / 32767.0f : 0.0f;
    if (norm <= dz) {
        *x = 0;
        *y = 0;
        return;
    }
    float curved = 0.35f * norm + 0.65f * norm * norm;
    float factor = curved / norm;
    float out_x = fx * factor * 32767.0f;
    float out_y = fy * factor * 32767.0f;
    if (out_x > 32767.0f) out_x = 32767.0f;
    if (out_x < -32767.0f) out_x = -32767.0f;
    if (out_y > 32767.0f) out_y = 32767.0f;
    if (out_y < -32767.0f) out_y = -32767.0f;
    *x = (int16_t)out_x;
    *y = (int16_t)out_y;
}

static bool handle_pad_event(struct inq_input_router *r, const struct inq_raw_event *ev)
{
    if (ev->kind == INQ_RAW_PAD_REMOVED) {
        if (!r->has_active_pad || ev->pad_id != r->active_pad_id)
            return true;
        r->has_active_pad = false;
        r->active_pad_id = 0;
        r->pad_lx = 0;
        r->pad_ly = 0;
        r->pad_raw_rx = 0;
        r->pad_raw_ry = 0;
        r->pad_rx = 0;
        r->pad_ry = 0;
        r->pad_repeat_armed = false;
        r->next_pad_update_ms = 0u;
        r->pad_ui_nav_x = 0;
        r->pad_ui_nav_y = 0;
        r->lt_down = false;
        r->rt_down = false;
        return sync_pad_move_dir(r, ev->tick);
    }

    if (ev->kind == INQ_RAW_PAD_BUTTON_DOWN || ev->kind == INQ_RAW_PAD_BUTTON_UP) {
        if (ev->code < (uint32_t)INQ_PAD_BTN_A || ev->code > (uint32_t)INQ_PAD_BTN_RSTICK)
            return false;
    } else if (ev->kind == INQ_RAW_PAD_AXIS) {
        if (ev->code < (uint32_t)INQ_PAD_AXIS_LX || ev->code > (uint32_t)INQ_PAD_AXIS_RT)
            return false;
    }

    if (r->has_active_pad) {
        if (ev->pad_id != r->active_pad_id)
            return false;
    } else {
        bool claim = (ev->kind == INQ_RAW_PAD_BUTTON_DOWN);
        if (ev->kind == INQ_RAW_PAD_AXIS) {
            if ((enum inq_pad_axis)ev->code == INQ_PAD_AXIS_LT ||
                (enum inq_pad_axis)ev->code == INQ_PAD_AXIS_RT) {
                claim = (ev->axis_val >= INQ_PAD_TRIGGER_PRESS);
            } else {
                claim = (filter_axis(ev->axis_val, r->pad_deadzone) != 0);
            }
        }
        if (!claim) return true;
        r->has_active_pad = true;
        r->active_pad_id = ev->pad_id;
    }

    r->active_source = INQ_INPUT_CONTROLLER;
    if (ev->kind == INQ_RAW_PAD_BUTTON_UP) return true;
    if (ev->kind == INQ_RAW_PAD_BUTTON_DOWN) {
        enum inq_cmd_kind k = INQ_CMD_NONE;
        int32_t dx = 0, dy = 0;
        uint32_t param = 0u;
        bool set_hotbar = false;
        if (!r->ui_mode && r->rt_down) {
            switch ((enum inq_pad_button)ev->code) {
            case INQ_PAD_BTN_A: k = INQ_CMD_ATTACK_MODE; break;
            case INQ_PAD_BTN_B: k = INQ_CMD_STOP_HOLD; break;
            case INQ_PAD_BTN_X: k = INQ_CMD_SKILL_DEFENSE; break;
            case INQ_PAD_BTN_Y: k = INQ_CMD_SKILL_STRIKE; break;
            case INQ_PAD_BTN_DPAD_UP: k = INQ_CMD_PARTY_HELP; break;
            case INQ_PAD_BTN_DPAD_DOWN: k = INQ_CMD_IDENTIFY; break;
            case INQ_PAD_BTN_DPAD_LEFT: k = INQ_CMD_SCREEN_JOURNAL; break;
            case INQ_PAD_BTN_DPAD_RIGHT: k = INQ_CMD_SCREEN_SPELLS; break;
            case INQ_PAD_BTN_START: k = INQ_CMD_QUICKSAVE; break;
            case INQ_PAD_BTN_BACK: k = INQ_CMD_QUICKLOAD; break;
            case INQ_PAD_BTN_LB:
                param = (r->active_hotbar_slot + 9u) % 10u;
                k = INQ_CMD_HOTBAR_SLOT;
                set_hotbar = true;
                break;
            case INQ_PAD_BTN_RB:
                param = (r->active_hotbar_slot + 1u) % 10u;
                k = INQ_CMD_HOTBAR_SLOT;
                set_hotbar = true;
                break;
            case INQ_PAD_BTN_LSTICK: k = INQ_CMD_STEALTH_TOGGLE; break;
            case INQ_PAD_BTN_RSTICK: k = INQ_CMD_STEAL_TOGGLE; break;
            default: return true;
            }
        } else {
            switch ((enum inq_pad_button)ev->code) {
            case INQ_PAD_BTN_A: k = r->ui_mode ? INQ_CMD_MENU_CONFIRM : INQ_CMD_PRIMARY_ACTION; break;
            case INQ_PAD_BTN_B: k = r->ui_mode ? INQ_CMD_MENU_CANCEL : INQ_CMD_SECONDARY_ACTION; break;
            case INQ_PAD_BTN_X:
                if (r->ui_mode) { k = INQ_CMD_MENU_ACTION; }
                else { k = INQ_CMD_HOTBAR_SLOT; param = r->active_hotbar_slot; }
                break;
            case INQ_PAD_BTN_Y: k = INQ_CMD_SCREEN_INVENTORY; break;
            case INQ_PAD_BTN_START: k = INQ_CMD_PAUSE_TOGGLE; break;
            case INQ_PAD_BTN_BACK: k = INQ_CMD_SCREEN_MAP; break;
            case INQ_PAD_BTN_LB:
                if (r->ui_mode) { k = INQ_CMD_SCREEN_PREV_TAB; }
                else {
                    param = (r->active_hotbar_slot + 9u) % 10u;
                    k = INQ_CMD_HOTBAR_SLOT;
                    set_hotbar = true;
                }
                break;
            case INQ_PAD_BTN_RB:
                if (r->ui_mode) { k = INQ_CMD_SCREEN_NEXT_TAB; }
                else {
                    param = (r->active_hotbar_slot + 1u) % 10u;
                    k = INQ_CMD_HOTBAR_SLOT;
                    set_hotbar = true;
                }
                break;
            case INQ_PAD_BTN_DPAD_UP:
                if (r->ui_mode) { k = INQ_CMD_MENU_NAV; dy = -1; } else { k = INQ_CMD_PARTY_ATTACK; }
                break;
            case INQ_PAD_BTN_DPAD_DOWN:
                if (r->ui_mode) { k = INQ_CMD_MENU_NAV; dy = 1; } else { k = INQ_CMD_PARTY_HOLD; }
                break;
            case INQ_PAD_BTN_DPAD_LEFT:
                if (r->ui_mode) { k = INQ_CMD_MENU_NAV; dx = -1; } else { k = INQ_CMD_PARTY_FOLLOW; }
                break;
            case INQ_PAD_BTN_DPAD_RIGHT:
                if (r->ui_mode) { k = INQ_CMD_MENU_NAV; dx = 1; } else { k = INQ_CMD_PARTY_GUARD; }
                break;
            case INQ_PAD_BTN_LSTICK:
                k = INQ_CMD_REPAIR;
                break;
            case INQ_PAD_BTN_RSTICK:
                k = r->ui_mode ? INQ_CMD_IDENTIFY : INQ_CMD_COMBAT_STANCE;
                break;
            default: return true;
            }
        }
        bool ok = emit_cmd(r, ev->tick, INQ_INPUT_CONTROLLER, k, r->cursor_x, r->cursor_y, dx, dy, param);
        if (ok && set_hotbar) r->active_hotbar_slot = param;
        return ok;
    }
    if (ev->kind == INQ_RAW_PAD_AXIS) {
        int16_t fv = filter_axis(ev->axis_val, r->pad_deadzone);
        switch ((enum inq_pad_axis)ev->code) {
        case INQ_PAD_AXIS_LX:
        case INQ_PAD_AXIS_LY:
            if (ev->code == INQ_PAD_AXIS_LX) r->pad_lx = fv; else r->pad_ly = fv;
            if (r->ui_mode) {
                int8_t nx = axis_dir(r->pad_lx), ny = axis_dir(r->pad_ly);
                if (nx != r->pad_ui_nav_x || ny != r->pad_ui_nav_y) {
                    if (nx != 0 || ny != 0) {
                        if (emit_cmd(r, ev->tick, INQ_INPUT_CONTROLLER, INQ_CMD_MENU_NAV,
                                     r->cursor_x, r->cursor_y, nx, ny, 0u)) {
                            r->pad_ui_nav_x = nx;
                            r->pad_ui_nav_y = ny;
                            return true;
                        }
                        return false;
                    }
                    r->pad_ui_nav_x = 0;
                    r->pad_ui_nav_y = 0;
                }
                return true;
            }
            return sync_pad_move_dir(r, ev->tick);
        case INQ_PAD_AXIS_RX:
        case INQ_PAD_AXIS_RY: {
            bool was_active = (r->pad_rx != 0 || r->pad_ry != 0);
            if (ev->code == INQ_PAD_AXIS_RX) r->pad_raw_rx = ev->axis_val;
            else r->pad_raw_ry = ev->axis_val;
            int16_t raw_x = r->pad_raw_rx;
            int16_t raw_y = r->pad_raw_ry;
            filter_stick_radial(&raw_x, &raw_y, r->pad_deadzone);
            r->pad_rx = raw_x;
            r->pad_ry = raw_y;
            bool now_active = (r->pad_rx != 0 || r->pad_ry != 0);
            if (!was_active && now_active) {
                r->pad_repeat_armed = true;
                r->next_pad_update_ms = ev->now_ms;
                r->pad_cursor_rem_x = 0.0f;
                r->pad_cursor_rem_y = 0.0f;
            } else if (!now_active) {
                r->pad_repeat_armed = false;
                r->next_pad_update_ms = 0u;
                r->pad_cursor_rem_x = 0.0f;
                r->pad_cursor_rem_y = 0.0f;
            }
            return true;
        }
        case INQ_PAD_AXIS_LT:
            if (!r->lt_down && ev->axis_val >= INQ_PAD_TRIGGER_PRESS) {
                r->lt_down = true;
                return emit_cmd(r, ev->tick, INQ_INPUT_CONTROLLER, INQ_CMD_SCREEN_CHARACTER,
                                r->cursor_x, r->cursor_y, 0, 0, 0u);
            }
            if (r->lt_down && ev->axis_val <= INQ_PAD_TRIGGER_RELEASE) r->lt_down = false;
            return true;
        case INQ_PAD_AXIS_RT:
            if (!r->rt_down && ev->axis_val >= INQ_PAD_TRIGGER_PRESS) {
                r->rt_down = true;
                if (r->ui_mode) return true;
                return emit_cmd(r, ev->tick, INQ_INPUT_CONTROLLER, INQ_CMD_HOTBAR_SLOT,
                                r->cursor_x, r->cursor_y, 0, 0, r->active_hotbar_slot);
            }
            if (r->rt_down && ev->axis_val <= INQ_PAD_TRIGGER_RELEASE) r->rt_down = false;
            return true;
        default: return true;
        }
    }
    return true;
}

bool inq_input_push_raw(struct inq_input_router *r, const struct inq_raw_event *ev)
{
    if (!r || !ev) return false;
    if (ev->is_synthetic_touch_mouse) {
        r->dedup_dropped_count++;
        return false;
    }
    r->last_tick = ev->tick;
    switch (ev->kind) {
    case INQ_RAW_KEY_DOWN:
    case INQ_RAW_KEY_UP:
        return handle_key_event(r, ev);
    case INQ_RAW_MOUSE_MOVE:
    case INQ_RAW_MOUSE_DOWN:
    case INQ_RAW_MOUSE_UP:
    case INQ_RAW_MOUSE_WHEEL:
        return handle_mouse_event(r, ev);
    case INQ_RAW_TOUCH_DOWN:
    case INQ_RAW_TOUCH_MOVE:
    case INQ_RAW_TOUCH_UP:
        return handle_touch_event(r, ev);
    case INQ_RAW_PAD_BUTTON_DOWN:
    case INQ_RAW_PAD_BUTTON_UP:
    case INQ_RAW_PAD_AXIS:
    case INQ_RAW_PAD_REMOVED:
        return handle_pad_event(r, ev);
    case INQ_RAW_FOCUS_LOST: {
        r->ime_composing = false;
        r->ime_preedit[0] = '\0';
        if (r->left_drag_active) {
            r->left_drag_active = false;
            (void)emit_cmd_end_lifecycle(r, ev->tick, INQ_INPUT_KBM, INQ_CMD_DRAG_END,
                                         r->left_cur_x, r->left_cur_y, 0, 0,
                                         r->left_down_shift ? 2u : 0u);
        }
        r->left_down = false;
        r->left_drag_suppressed = false;
        for (size_t i = 0u; i < INQ_MAX_TOUCH_FINGERS; ++i) {
            if (r->fingers[i].active && r->fingers[i].dragging) {
                r->fingers[i].dragging = false;
                (void)emit_cmd_end_lifecycle(r, ev->tick, INQ_INPUT_TOUCH, INQ_CMD_DRAG_END,
                                             r->fingers[i].cur_x, r->fingers[i].cur_y, 0, 0, 0u);
            }
            memset(&r->fingers[i], 0, sizeof r->fingers[i]);
        }
        r->two_finger_active = false;
        r->two_finger_scrolled = false;
        r->two_finger_moved = false;
        r->pad_lx = 0;
        r->pad_ly = 0;
        r->pad_raw_rx = 0;
        r->pad_raw_ry = 0;
        r->pad_rx = 0;
        r->pad_ry = 0;
        r->pad_repeat_armed = false;
        r->next_pad_update_ms = 0u;
        r->pad_ui_nav_x = 0;
        r->pad_ui_nav_y = 0;
        r->lt_down = false;
        r->rt_down = false;
        return sync_pad_move_dir(r, ev->tick);
    }
    case INQ_RAW_TEXT_CHAR:
        if (!r->text_input_mode || !is_valid_text_cp(ev->code)) return true;
        r->active_source = INQ_INPUT_KBM;
        return emit_cmd(r, ev->tick, INQ_INPUT_KBM, INQ_CMD_TEXT_CHAR,
                        r->cursor_x, r->cursor_y, ev->dx, ev->dy, ev->code);
    default:
        return false;
    }
}

bool inq_input_pop(struct inq_input_router *r, struct inq_input_cmd *out)
{
    if (!r || !out) return false;
    if (r->q_count == 0u) return false;
    *out = r->queue[r->q_head];
    r->q_head = (r->q_head + 1u) % INQ_INPUT_QUEUE_CAP;
    r->q_count--;
    return true;
}

size_t inq_input_queue_len(const struct inq_input_router *r)
{
    return r ? r->q_count : 0u;
}

void inq_input_cmd_hash(const struct inq_input_cmd *cmd, struct inq_hash64 *h)
{
    if (!cmd || !h) return;
    inq_hash64_u64_le(h, cmd->tick);
    inq_hash64_u32_le(h, (uint32_t)cmd->source);
    inq_hash64_u32_le(h, (uint32_t)cmd->kind);
    inq_hash64_u32_le(h, (uint32_t)cmd->x);
    inq_hash64_u32_le(h, (uint32_t)cmd->y);
    inq_hash64_u32_le(h, (uint32_t)cmd->dx);
    inq_hash64_u32_le(h, (uint32_t)cmd->dy);
    inq_hash64_u32_le(h, cmd->param);
}

static size_t count_active_touches(const struct inq_input_router *r)
{
    size_t n = 0u;
    for (size_t i = 0u; i < INQ_MAX_TOUCH_FINGERS; ++i) {
        if (r->fingers[i].active) ++n;
    }
    return n;
}

static struct inq_touch_slot *find_touch_slot(struct inq_input_router *r,
                                              int64_t tid, int64_t fid, bool create)
{
    struct inq_touch_slot *free_slot = NULL;
    for (size_t i = 0u; i < INQ_MAX_TOUCH_FINGERS; ++i) {
        if (r->fingers[i].active) {
            if (r->fingers[i].touch_id == tid && r->fingers[i].finger_id == fid)
                return &r->fingers[i];
        } else if (create && !free_slot) {
            free_slot = &r->fingers[i];
        }
    }
    return free_slot;
}

static void map_touch_point(const struct inq_input_router *r, const struct inq_raw_event *ev,
                            int32_t *out_x, int32_t *out_y)
{
    if (!ev->has_touch_norm) {
        (void)inq_input_map_window_point(r, ev->x, ev->y, out_x, out_y);
        return;
    }
    uint64_t win_w = r->viewport.window_w ? (uint64_t)r->viewport.window_w : (uint64_t)r->viewport.dst_w;
    uint64_t win_h = r->viewport.window_h ? (uint64_t)r->viewport.window_h : (uint64_t)r->viewport.dst_h;
    int32_t wx = (int32_t)(((uint64_t)ev->touch_x_q16 * win_w) >> 16);
    int32_t wy = (int32_t)(((uint64_t)ev->touch_y_q16 * win_h) >> 16);
    (void)inq_input_map_window_point(r, wx, wy, out_x, out_y);
}

static void compute_two_finger_mid(const struct inq_input_router *r, int32_t *mx, int32_t *my)
{
    int64_t sx = 0, sy = 0;
    int count = 0;
    for (size_t i = 0u; i < INQ_MAX_TOUCH_FINGERS && count < 2; ++i) {
        if (r->fingers[i].active) {
            sx += r->fingers[i].cur_x;
            sy += r->fingers[i].cur_y;
            ++count;
        }
    }
    *mx = (count > 0) ? (int32_t)(sx / count) : r->cursor_x;
    *my = (count > 0) ? (int32_t)(sy / count) : r->cursor_y;
}

static bool handle_touch_event(struct inq_input_router *r, const struct inq_raw_event *ev)
{
    int32_t lx = r->cursor_x, ly = r->cursor_y;
    r->active_source = INQ_INPUT_TOUCH;
    map_touch_point(r, ev, &lx, &ly);
    int64_t thresh2 = (int64_t)INQ_TOUCH_DRAG_PX * INQ_TOUCH_DRAG_PX;

    if (ev->kind == INQ_RAW_TOUCH_DOWN) {
        struct inq_touch_slot *existing = find_touch_slot(r, ev->touch_id, ev->finger_id, false);
        if (existing && existing->dragging) {
            existing->dragging = false;
            (void)emit_cmd_end_lifecycle(r, ev->tick, INQ_INPUT_TOUCH, INQ_CMD_DRAG_END,
                                         existing->cur_x, existing->cur_y, 0, 0, 0u);
        }
        struct inq_touch_slot *slot = existing ? existing
                                               : find_touch_slot(r, ev->touch_id, ev->finger_id, true);
        if (!slot) return true;
        bool had_multi = false;
        for (size_t i = 0u; i < INQ_MAX_TOUCH_FINGERS; ++i) {
            if (r->fingers[i].active &&
                (r->fingers[i].multi_touch_gesture || r->fingers[i].long_press_fired)) {
                had_multi = true;
            }
        }
        slot->active = true;
        slot->dragging = false;
        slot->drag_suppressed = false;
        slot->long_press_fired = false;
        slot->multi_touch_gesture = false;
        slot->touch_id = ev->touch_id;
        slot->finger_id = ev->finger_id;
        slot->start_x = lx;
        slot->start_y = ly;
        slot->cur_x = lx;
        slot->cur_y = ly;
        slot->down_ms = ev->now_ms;
        size_t active = count_active_touches(r);
        if (active == 1u) {
            r->cursor_x = lx;
            r->cursor_y = ly;
            r->two_finger_active = false;
            r->two_finger_scrolled = false;
            r->two_finger_moved = false;
        } else {
            for (size_t i = 0u; i < INQ_MAX_TOUCH_FINGERS; ++i) {
                if (!r->fingers[i].active) continue;
                if (r->fingers[i].dragging) {
                    r->fingers[i].dragging = false;
                    (void)emit_cmd_end_lifecycle(r, ev->tick, INQ_INPUT_TOUCH, INQ_CMD_DRAG_END,
                                                 r->fingers[i].cur_x, r->fingers[i].cur_y, 0, 0, 0u);
                }
                r->fingers[i].start_x = r->fingers[i].cur_x;
                r->fingers[i].start_y = r->fingers[i].cur_y;
                r->fingers[i].multi_touch_gesture = true;
            }
            if (active == 2u && !had_multi) {
                int32_t mx = 0, my = 0;
                compute_two_finger_mid(r, &mx, &my);
                r->two_finger_active = true;
                r->two_finger_scrolled = false;
                r->two_finger_moved = false;
                r->two_finger_start_x = mx;
                r->two_finger_start_y = my;
                r->two_finger_mid_x = mx;
                r->two_finger_mid_y = my;
            } else {
                r->two_finger_active = false;
            }
        }
        return true;
    }

    struct inq_touch_slot *slot = find_touch_slot(r, ev->touch_id, ev->finger_id, false);
    if (!slot) return true;

    if (ev->kind == INQ_RAW_TOUCH_MOVE) {
        size_t active = count_active_touches(r);
        if (active >= 2u && r->two_finger_active) {
            slot->cur_x = lx;
            slot->cur_y = ly;
            int32_t mx = 0, my = 0;
            compute_two_finger_mid(r, &mx, &my);
            int64_t mid_dx = (int64_t)mx - (int64_t)r->two_finger_start_x;
            int32_t total_dy = my - r->two_finger_start_y;
            int32_t step_dy = my - r->two_finger_mid_y;
            int64_t fdx = (int64_t)slot->cur_x - (int64_t)slot->start_x;
            int64_t fdy = (int64_t)slot->cur_y - (int64_t)slot->start_y;
            if (mid_dx * mid_dx + (int64_t)total_dy * total_dy >= thresh2 ||
                fdx * fdx + fdy * fdy >= thresh2) {
                r->two_finger_moved = true;
            }
            if (!r->two_finger_scrolled) {
                int64_t abs_dy = (total_dy < 0) ? -(int64_t)total_dy : (int64_t)total_dy;
                if (abs_dy >= INQ_TOUCH_DRAG_PX) {
                    if (emit_cmd(r, ev->tick, INQ_INPUT_TOUCH, INQ_CMD_SCROLL,
                                 mx, my, 0, total_dy, 0u)) {
                        r->two_finger_scrolled = true;
                        r->two_finger_mid_x = mx;
                        r->two_finger_mid_y = my;
                        return true;
                    }
                    return false;
                }
                r->two_finger_mid_x = mx;
                r->two_finger_mid_y = my;
            } else if (step_dy != 0) {
                if (emit_cmd(r, ev->tick, INQ_INPUT_TOUCH, INQ_CMD_SCROLL,
                             mx, my, 0, step_dy, 0u)) {
                    r->two_finger_mid_x = mx;
                    r->two_finger_mid_y = my;
                    return true;
                }
                return false;
            }
            return true;
        }
        if (slot->multi_touch_gesture) {
            slot->cur_x = lx;
            slot->cur_y = ly;
            int64_t fdx = (int64_t)lx - (int64_t)slot->start_x;
            int64_t fdy = (int64_t)ly - (int64_t)slot->start_y;
            if (fdx * fdx + fdy * fdy >= thresh2) r->two_finger_moved = true;
            return true;
        }
        if (!slot->long_press_fired && !slot->drag_suppressed) {
            r->cursor_x = lx;
            r->cursor_y = ly;
            if (!slot->dragging) {
                int64_t ddx = (int64_t)lx - (int64_t)slot->start_x;
                int64_t ddy = (int64_t)ly - (int64_t)slot->start_y;
                if (ddx * ddx + ddy * ddy >= thresh2) {
                    if (emit_cmd_begin_lifecycle(r, ev->tick, INQ_INPUT_TOUCH, INQ_CMD_DRAG_BEGIN,
                                                 slot->start_x, slot->start_y, 0, 0, 0u)) {
                        slot->dragging = true;
                        slot->cur_x = slot->start_x;
                        slot->cur_y = slot->start_y;
                        if (emit_cmd(r, ev->tick, INQ_INPUT_TOUCH, INQ_CMD_DRAG_MOVE,
                                     lx, ly, (int32_t)ddx, (int32_t)ddy, 0u)) {
                            slot->cur_x = lx;
                            slot->cur_y = ly;
                        }
                    } else {
                        slot->drag_suppressed = true;
                        return false;
                    }
                    return true;
                }
                slot->cur_x = lx;
                slot->cur_y = ly;
            } else {
                int32_t tdx = lx - slot->cur_x;
                int32_t tdy = ly - slot->cur_y;
                if (tdx != 0 || tdy != 0) {
                    if (emit_cmd(r, ev->tick, INQ_INPUT_TOUCH, INQ_CMD_DRAG_MOVE,
                                 lx, ly, tdx, tdy, 0u)) {
                        slot->cur_x = lx;
                        slot->cur_y = ly;
                        return true;
                    }
                    return false;
                }
            }
        }
        return true;
    }

    if (ev->kind == INQ_RAW_TOUCH_UP) {
        bool ok = true;
        bool was_multi = slot->multi_touch_gesture;
        if (was_multi && r->two_finger_active) {
            int64_t fdx = (int64_t)lx - (int64_t)slot->start_x;
            int64_t fdy = (int64_t)ly - (int64_t)slot->start_y;
            if (fdx * fdx + fdy * fdy >= thresh2) r->two_finger_moved = true;
        }
        if (!was_multi) {
            r->cursor_x = lx;
            r->cursor_y = ly;
            if (slot->dragging) {
                slot->dragging = false;
                ok = emit_cmd_end_lifecycle(r, ev->tick, INQ_INPUT_TOUCH, INQ_CMD_DRAG_END,
                                            lx, ly, lx - slot->cur_x, ly - slot->cur_y, 0u);
            } else if (!slot->drag_suppressed && !slot->long_press_fired) {
                int64_t ddx = (int64_t)lx - (int64_t)slot->start_x;
                int64_t ddy = (int64_t)ly - (int64_t)slot->start_y;
                if (ddx * ddx + ddy * ddy >= thresh2) {
                    if (emit_cmd_begin_lifecycle(r, ev->tick, INQ_INPUT_TOUCH, INQ_CMD_DRAG_BEGIN,
                                                 slot->start_x, slot->start_y, 0, 0, 0u)) {
                        slot->dragging = true;
                        bool moved = emit_cmd(r, ev->tick, INQ_INPUT_TOUCH, INQ_CMD_DRAG_MOVE,
                                              lx, ly, (int32_t)ddx, (int32_t)ddy, 0u);
                        slot->dragging = false;
                        ok = emit_cmd_end_lifecycle(r, ev->tick, INQ_INPUT_TOUCH, INQ_CMD_DRAG_END,
                                                    lx, ly, moved ? 0 : (int32_t)ddx,
                                                    moved ? 0 : (int32_t)ddy, 0u);
                    }
                } else {
                    enum inq_cmd_kind tk = INQ_CMD_PRIMARY_ACTION;
                    if (ev->now_ms >= slot->down_ms &&
                        (ev->now_ms - slot->down_ms) >= INQ_TOUCH_LONG_PRESS_MS) {
                        tk = INQ_CMD_SECONDARY_ACTION;
                    }
                    ok = emit_cmd(r, ev->tick, INQ_INPUT_TOUCH, tk,
                                  lx, ly, 0, 0, r->ui_mode ? 1u : 0u);
                }
            }
        }
        memset(slot, 0, sizeof *slot);
        if (count_active_touches(r) == 0u) {
            if (was_multi && r->two_finger_active &&
                !r->two_finger_scrolled && !r->two_finger_moved) {
                ok = emit_cmd(r, ev->tick, INQ_INPUT_TOUCH, INQ_CMD_SECONDARY_ACTION,
                              r->two_finger_mid_x, r->two_finger_mid_y, 0, 0,
                              r->ui_mode ? 1u : 0u);
            }
            r->two_finger_active = false;
            r->two_finger_scrolled = false;
            r->two_finger_moved = false;
        }
        return ok;
    }
    return true;
}

static int32_t viewport_cursor_max(uint32_t dim)
{
    if (dim == 0u) return 0;
    uint32_t last = dim - 1u;
    return (last > (uint32_t)INT32_MAX) ? INT32_MAX : (int32_t)last;
}

static bool pad_repeat_would_emit(const struct inq_input_router *r)
{
    if (!r || !r->has_active_pad || r->active_source != INQ_INPUT_CONTROLLER)
        return false;
    if (r->pad_rx == 0 && r->pad_ry == 0)
        return false;
    if (r->ui_mode) {
        return ((int32_t)r->pad_rx / 4096) != 0 || ((int32_t)r->pad_ry / 4096) != 0;
    }
    float sx_f = (float)r->pad_rx / 32767.0f * 15.0f;
    float sy_f = (float)r->pad_ry / 32767.0f * 15.0f;
    int32_t sx = (int32_t)(sx_f + r->pad_cursor_rem_x);
    int32_t sy = (int32_t)(sy_f + r->pad_cursor_rem_y);
    int32_t max_x = viewport_cursor_max(r->viewport.logical_w);
    int32_t max_y = viewport_cursor_max(r->viewport.logical_h);
    int32_t nx = clamp_i32((int64_t)r->cursor_x + sx, 0, max_x);
    int32_t ny = clamp_i32((int64_t)r->cursor_y + sy, 0, max_y);
    return nx != r->cursor_x || ny != r->cursor_y;
}

static bool drag_repeat_would_emit(const struct inq_input_router *r)
{
    return r && r->left_down && !r->ui_mode && r->left_drag_active;
}

static void input_update_impl(struct inq_input_router *r, uint64_t tick, uint64_t now_ms,
                              bool pad_due_only)
{
    if (!r) return;
    r->last_tick = tick;
    (void)sync_pad_move_dir(r, tick);
    if (r->has_active_pad && r->ui_mode) {
        int8_t nx = axis_dir(r->pad_lx), ny = axis_dir(r->pad_ly);
        if (nx == 0 && ny == 0) {
            r->pad_ui_nav_x = 0;
            r->pad_ui_nav_y = 0;
        } else if (nx != r->pad_ui_nav_x || ny != r->pad_ui_nav_y) {
            if (emit_cmd(r, tick, INQ_INPUT_CONTROLLER, INQ_CMD_MENU_NAV,
                         r->cursor_x, r->cursor_y, nx, ny, 0u)) {
                r->pad_ui_nav_x = nx;
                r->pad_ui_nav_y = ny;
            }
        }
    }
    if (count_active_touches(r) == 1u) {
        for (size_t i = 0u; i < INQ_MAX_TOUCH_FINGERS; ++i) {
            struct inq_touch_slot *s = &r->fingers[i];
            if (!s->active) continue;
            if (!s->multi_touch_gesture && !s->dragging && !s->drag_suppressed &&
                !s->long_press_fired && now_ms >= s->down_ms &&
                (now_ms - s->down_ms) >= INQ_TOUCH_LONG_PRESS_MS) {
                if (emit_cmd(r, tick, INQ_INPUT_TOUCH, INQ_CMD_SECONDARY_ACTION,
                             s->cur_x, s->cur_y, 0, 0, r->ui_mode ? 1u : 0u)) {
                    s->long_press_fired = true;
                }
            }
            break;
        }
    }
    if (pad_repeat_would_emit(r)) {
        if (!pad_due_only || !r->pad_repeat_armed || now_ms >= r->next_pad_update_ms) {
            bool emitted = false;
            if (r->ui_mode) {
                int32_t sdx = (int32_t)r->pad_rx / 4096;
                int32_t sdy = (int32_t)r->pad_ry / 4096;
                if (sdx != 0 || sdy != 0)
                    emitted = emit_cmd(r, tick, INQ_INPUT_CONTROLLER, INQ_CMD_SCROLL,
                                       r->cursor_x, r->cursor_y, sdx, sdy, 0u);
            } else {
                float sx_f = (float)r->pad_rx / 32767.0f * 15.0f;
                float sy_f = (float)r->pad_ry / 32767.0f * 15.0f;
                float total_x = sx_f + r->pad_cursor_rem_x;
                float total_y = sy_f + r->pad_cursor_rem_y;
                int32_t sx = (int32_t)total_x;
                int32_t sy = (int32_t)total_y;
                int32_t max_x = viewport_cursor_max(r->viewport.logical_w);
                int32_t max_y = viewport_cursor_max(r->viewport.logical_h);
                int32_t nx = clamp_i32((int64_t)r->cursor_x + sx, 0, max_x);
                int32_t ny = clamp_i32((int64_t)r->cursor_y + sy, 0, max_y);
                int32_t dx = nx - r->cursor_x;
                int32_t dy = ny - r->cursor_y;
                r->pad_cursor_rem_x = total_x - (float)sx;
                r->pad_cursor_rem_y = total_y - (float)sy;
                if (dx != 0 || dy != 0) {
                    if (emit_cmd(r, tick, INQ_INPUT_CONTROLLER, INQ_CMD_CURSOR_MOVE,
                                 nx, ny, dx, dy, 0u)) {
                        r->cursor_x = nx;
                        r->cursor_y = ny;
                        emitted = true;
                    }
                }
            }
            if (!emitted) {
                r->next_pad_update_ms = now_ms;
                r->pad_repeat_armed = true;
            } else if (pad_repeat_would_emit(r)) {
                uint64_t next_ms = UINT64_MAX;
                if (r->pad_repeat_armed && now_ms >= r->next_pad_update_ms &&
                    (now_ms - r->next_pad_update_ms) < 250u) {
                    uint64_t delta = now_ms - r->next_pad_update_ms;
                    uint64_t steps = (delta / INQ_INPUT_PAD_REPEAT_MS) + 1u;
                    uint64_t adv = steps * INQ_INPUT_PAD_REPEAT_MS;
                    if (!inq_add_u64(r->next_pad_update_ms, adv, &next_ms))
                        next_ms = UINT64_MAX;
                } else {
                    if (!inq_add_u64(now_ms, INQ_INPUT_PAD_REPEAT_MS, &next_ms))
                        next_ms = UINT64_MAX;
                }
                r->next_pad_update_ms = next_ms;
                r->pad_repeat_armed = true;
            } else {
                r->pad_repeat_armed = false;
                r->next_pad_update_ms = 0u;
            }
        }
    } else {
        r->pad_repeat_armed = false;
        r->next_pad_update_ms = 0u;
    }
    if (drag_repeat_would_emit(r) &&
        (r->next_drag_update_ms == 0u || now_ms >= r->next_drag_update_ms)) {
        if (emit_cmd(r, tick, INQ_INPUT_KBM, INQ_CMD_DRAG_MOVE,
                     r->left_cur_x, r->left_cur_y, 0, 0,
                     r->left_down_shift ? 2u : 0u)) {
            uint64_t next_ms = UINT64_MAX;
            (void)inq_add_u64(now_ms, 66u, &next_ms);
            r->next_drag_update_ms = next_ms;
        }
    }
}

void inq_input_update(struct inq_input_router *r, uint64_t tick, uint64_t now_ms)
{
    input_update_impl(r, tick, now_ms, false);
}

void inq_input_update_due(struct inq_input_router *r, uint64_t tick, uint64_t now_ms)
{
    input_update_impl(r, tick, now_ms, true);
}

uint64_t inq_input_next_timer_ns(const struct inq_input_router *r, uint64_t now_ns)
{
    if (!r) return UINT64_MAX;
    uint64_t best = UINT64_MAX;
    if (count_active_touches(r) == 1u) {
        for (size_t i = 0u; i < INQ_MAX_TOUCH_FINGERS; ++i) {
            const struct inq_touch_slot *s = &r->fingers[i];
            if (!s->active) continue;
            if (!s->multi_touch_gesture && !s->dragging &&
                !s->drag_suppressed && !s->long_press_fired) {
                uint64_t fire_ms = 0u;
                if (inq_add_u64(s->down_ms, INQ_TOUCH_LONG_PRESS_MS, &fire_ms) &&
                    fire_ms <= UINT64_MAX / UINT64_C(1000000)) {
                    uint64_t fire_ns = fire_ms * UINT64_C(1000000);
                    if (fire_ns < best) best = fire_ns;
                }
            }
            break;
        }
    }
    if (pad_repeat_would_emit(r)) {
        uint64_t pad_ns = now_ns;
        if (r->pad_repeat_armed) {
            pad_ns = (r->next_pad_update_ms <= UINT64_MAX / UINT64_C(1000000))
                     ? (r->next_pad_update_ms * UINT64_C(1000000)) : UINT64_MAX;
        }
        if (pad_ns < best) best = pad_ns;
    }
    if (drag_repeat_would_emit(r)) {
        uint64_t drag_ns = now_ns;
        if (r->next_drag_update_ms != 0u)
            drag_ns = (r->next_drag_update_ms <= UINT64_MAX / UINT64_C(1000000))
                      ? r->next_drag_update_ms * UINT64_C(1000000) : UINT64_MAX;
        if (drag_ns < best) best = drag_ns;
    }
    if (drag_repeat_would_emit(r)) {
        uint64_t drag_ns = now_ns;
        if (r->next_drag_update_ms != 0u)
            drag_ns = (r->next_drag_update_ms <= UINT64_MAX / UINT64_C(1000000))
                      ? r->next_drag_update_ms * UINT64_C(1000000) : UINT64_MAX;
        if (drag_ns < best) best = drag_ns;
    }
    return best;
}

static enum inq_key_code map_sdl_key(SDL_Keycode sym)
{
    switch (sym) {
    case SDLK_1: return INQ_KEY_1; case SDLK_2: return INQ_KEY_2;
    case SDLK_3: return INQ_KEY_3; case SDLK_4: return INQ_KEY_4;
    case SDLK_5: return INQ_KEY_5; case SDLK_6: return INQ_KEY_6;
    case SDLK_7: return INQ_KEY_7; case SDLK_8: return INQ_KEY_8;
    case SDLK_9: return INQ_KEY_9; case SDLK_0: return INQ_KEY_0;
    case SDLK_a: return INQ_KEY_A; case SDLK_b: return INQ_KEY_B;
    case SDLK_c: return INQ_KEY_C; case SDLK_d: return INQ_KEY_D;
    case SDLK_e: return INQ_KEY_E;
    case SDLK_f: return INQ_KEY_F;
    case SDLK_g: return INQ_KEY_G; case SDLK_i: return INQ_KEY_I;
    case SDLK_h: return INQ_KEY_H;
    case SDLK_j: return INQ_KEY_J; case SDLK_m: return INQ_KEY_M;
    case SDLK_r: return INQ_KEY_R;
    case SDLK_x: return INQ_KEY_X;
    case SDLK_t: return INQ_KEY_T;
    case SDLK_v: return INQ_KEY_V;
    case SDLK_q: return INQ_KEY_Q;
    case SDLK_p: return INQ_KEY_P;
    case SDLK_w: return INQ_KEY_W;
    case SDLK_s: return INQ_KEY_S;
    case SDLK_u: return INQ_KEY_U;
    case SDLK_F1: return INQ_KEY_F1; case SDLK_F2: return INQ_KEY_F2;
    case SDLK_F3: return INQ_KEY_F3; case SDLK_F4: return INQ_KEY_F4;
    case SDLK_k: return INQ_KEY_K;
    case SDLK_z: return INQ_KEY_Z;
    case SDLK_ESCAPE: return INQ_KEY_ESCAPE;
    case SDLK_SPACE: return INQ_KEY_SPACE;
    case SDLK_RETURN: case SDLK_KP_ENTER: return INQ_KEY_RETURN;
    case SDLK_TAB: return INQ_KEY_TAB;
    case SDLK_UP: return INQ_KEY_UP;
    case SDLK_DOWN: return INQ_KEY_DOWN;
    case SDLK_LEFT: return INQ_KEY_LEFT;
    case SDLK_RIGHT: return INQ_KEY_RIGHT;
    case SDLK_F5: return INQ_KEY_F5;
    case SDLK_F6: return INQ_KEY_F6;
    case SDLK_F9: return INQ_KEY_F9;
    case SDLK_HOME: return INQ_KEY_HOME;
    case SDLK_PAGEUP: return INQ_KEY_PAGEUP;
    case SDLK_PAGEDOWN: return INQ_KEY_PAGEDOWN;
    case SDLK_BACKSPACE: return INQ_KEY_BACKSPACE;
    case SDLK_DELETE: return INQ_KEY_DELETE;
    default: return INQ_KEY_UNKNOWN;
    }
}

static enum inq_pad_button map_sdl_pad_button(Uint8 btn)
{
    switch (btn) {
    case SDL_CONTROLLER_BUTTON_A: return INQ_PAD_BTN_A;
    case SDL_CONTROLLER_BUTTON_B: return INQ_PAD_BTN_B;
    case SDL_CONTROLLER_BUTTON_X: return INQ_PAD_BTN_X;
    case SDL_CONTROLLER_BUTTON_Y: return INQ_PAD_BTN_Y;
    case SDL_CONTROLLER_BUTTON_BACK: return INQ_PAD_BTN_BACK;
    case SDL_CONTROLLER_BUTTON_START: return INQ_PAD_BTN_START;
    case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: return INQ_PAD_BTN_LB;
    case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: return INQ_PAD_BTN_RB;
    case SDL_CONTROLLER_BUTTON_LEFTSTICK: return INQ_PAD_BTN_LSTICK;
    case SDL_CONTROLLER_BUTTON_RIGHTSTICK: return INQ_PAD_BTN_RSTICK;
    case SDL_CONTROLLER_BUTTON_DPAD_UP: return INQ_PAD_BTN_DPAD_UP;
    case SDL_CONTROLLER_BUTTON_DPAD_DOWN: return INQ_PAD_BTN_DPAD_DOWN;
    case SDL_CONTROLLER_BUTTON_DPAD_LEFT: return INQ_PAD_BTN_DPAD_LEFT;
    case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: return INQ_PAD_BTN_DPAD_RIGHT;
    default: return INQ_PAD_BTN_INVALID;
    }
}

static enum inq_pad_axis map_sdl_pad_axis(Uint8 axis)
{
    switch (axis) {
    case SDL_CONTROLLER_AXIS_LEFTX: return INQ_PAD_AXIS_LX;
    case SDL_CONTROLLER_AXIS_LEFTY: return INQ_PAD_AXIS_LY;
    case SDL_CONTROLLER_AXIS_RIGHTX: return INQ_PAD_AXIS_RX;
    case SDL_CONTROLLER_AXIS_RIGHTY: return INQ_PAD_AXIS_RY;
    case SDL_CONTROLLER_AXIS_TRIGGERLEFT: return INQ_PAD_AXIS_LT;
    case SDL_CONTROLLER_AXIS_TRIGGERRIGHT: return INQ_PAD_AXIS_RT;
    default: return INQ_PAD_AXIS_INVALID;
    }
}

static uint16_t float_norm_to_q16(float f)
{
    if (!(f > 0.0f)) return 0u;
    if (f >= 1.0f) return 65535u;
    uint32_t v = (uint32_t)(f * 65535.0f + 0.5f);
    return (v > 65535u) ? 65535u : (uint16_t)v;
}

bool inq_input_feed_sdl_event(struct inq_input_router *r, const void *sdl_event_ptr,
                              uint64_t tick, uint64_t now_ms)
{
    if (!r || !sdl_event_ptr) return false;
    const SDL_Event *ev = (const SDL_Event *)sdl_event_ptr;
    struct inq_raw_event raw;
    memset(&raw, 0, sizeof raw);
    raw.tick = tick;
    raw.now_ms = now_ms;

    switch (ev->type) {
    case SDL_KEYDOWN:
    case SDL_KEYUP: {
        enum inq_key_code kc = map_sdl_key(ev->key.keysym.sym);
        if (ev->type == SDL_KEYDOWN && ev->key.repeat != 0 &&
            kc != INQ_KEY_UP && kc != INQ_KEY_DOWN &&
            kc != INQ_KEY_LEFT && kc != INQ_KEY_RIGHT && kc != INQ_KEY_BACKSPACE) {
            return true;
        }
        raw.kind = (ev->type == SDL_KEYDOWN) ? INQ_RAW_KEY_DOWN : INQ_RAW_KEY_UP;
        raw.code = (uint32_t)kc;
        return inq_input_push_raw(r, &raw);
    }
    case SDL_TEXTEDITING:
        if (!r->text_input_mode) return false;
        set_ime_preedit(r, ev->edit.text, sizeof ev->edit.text);
        return true;
#if SDL_VERSION_ATLEAST(2, 0, 22)
    case SDL_TEXTEDITING_EXT:
        /* Borrowed const SDL_Event*: caller (platform.c free_event_payload) frees ev->editExt.text. */
        if (!r->text_input_mode) return false;
        set_ime_preedit(r, ev->editExt.text, SIZE_MAX);
        return true;
#endif
    case SDL_TEXTINPUT: {
        if (!r->text_input_mode) return false;
        r->ime_composing = false;
        r->ime_preedit[0] = '\0';
        const char *s = ev->text.text;
        size_t pos = 0u;
        uint32_t cps[sizeof ev->text.text];
        size_t count = 0u;
        uint32_t cp;
        while (decode_utf8_next(s, sizeof ev->text.text, &pos, &cp)) {
            if (is_valid_text_cp(cp)) cps[count++] = cp;
        }
        if (pos >= sizeof ev->text.text || s[pos] != '\0' || count == 0u) return false;

        size_t used = r->q_count + reserved_slots(r);
        if (used >= INQ_INPUT_QUEUE_CAP || (INQ_INPUT_QUEUE_CAP - used) < count) {
            r->dropped_cmd_count += (uint64_t)count;
            return false;
        }

        raw.kind = INQ_RAW_TEXT_CHAR;
        raw.dx = 0;
        raw.dy = 0;
        for (size_t i = 0u; i < count; ++i) {
            raw.code = cps[i];
            (void)inq_input_push_raw(r, &raw);
        }
        return true;
    }
    case SDL_MOUSEMOTION:
        raw.kind = INQ_RAW_MOUSE_MOVE;
        raw.is_synthetic_touch_mouse = (ev->motion.which == SDL_TOUCH_MOUSEID);
        raw.x = ev->motion.x;
        raw.y = ev->motion.y;
        return inq_input_push_raw(r, &raw);
    case SDL_MOUSEBUTTONDOWN:
    case SDL_MOUSEBUTTONUP:
        raw.kind = (ev->type == SDL_MOUSEBUTTONDOWN) ? INQ_RAW_MOUSE_DOWN : INQ_RAW_MOUSE_UP;
        raw.mods = ((SDL_GetModState() & KMOD_SHIFT) ? INQ_MOD_SHIFT : 0u) |
                   ((SDL_GetModState() & KMOD_CTRL) ? INQ_MOD_CTRL : 0u);
        raw.is_synthetic_touch_mouse = (ev->button.which == SDL_TOUCH_MOUSEID);
        raw.x = ev->button.x;
        raw.y = ev->button.y;
        if (ev->button.button == SDL_BUTTON_LEFT) raw.code = INQ_MOUSE_LEFT;
        else if (ev->button.button == SDL_BUTTON_RIGHT) raw.code = INQ_MOUSE_RIGHT;
        else if (ev->button.button == SDL_BUTTON_MIDDLE) raw.code = INQ_MOUSE_MIDDLE;
        return inq_input_push_raw(r, &raw);
    case SDL_MOUSEWHEEL: {
        raw.kind = INQ_RAW_MOUSE_WHEEL;
        raw.is_synthetic_touch_mouse = (ev->wheel.which == SDL_TOUCH_MOUSEID);
        int64_t wx = (int64_t)ev->wheel.x;
        int64_t wy = (int64_t)ev->wheel.y;
        if (ev->wheel.direction == SDL_MOUSEWHEEL_FLIPPED) {
            wx = -wx;
            wy = -wy;
        }
        raw.dx = clamp_i32(wx, INT32_MIN, INT32_MAX);
        raw.dy = clamp_i32(wy, INT32_MIN, INT32_MAX);
        return inq_input_push_raw(r, &raw);
    }
    case SDL_FINGERDOWN:
    case SDL_FINGERMOTION:
    case SDL_FINGERUP:
        if (ev->type == SDL_FINGERDOWN) raw.kind = INQ_RAW_TOUCH_DOWN;
        else if (ev->type == SDL_FINGERMOTION) raw.kind = INQ_RAW_TOUCH_MOVE;
        else raw.kind = INQ_RAW_TOUCH_UP;
        raw.is_synthetic_touch_mouse = (ev->tfinger.touchId == SDL_MOUSE_TOUCHID);
        raw.has_touch_norm = true;
        raw.touch_id = (int64_t)ev->tfinger.touchId;
        raw.finger_id = (int64_t)ev->tfinger.fingerId;
        raw.touch_x_q16 = float_norm_to_q16(ev->tfinger.x);
        raw.touch_y_q16 = float_norm_to_q16(ev->tfinger.y);
        return inq_input_push_raw(r, &raw);
    case SDL_CONTROLLERBUTTONDOWN:
    case SDL_CONTROLLERBUTTONUP:
        raw.kind = (ev->type == SDL_CONTROLLERBUTTONDOWN)
                   ? INQ_RAW_PAD_BUTTON_DOWN : INQ_RAW_PAD_BUTTON_UP;
        raw.pad_id = (int32_t)ev->cbutton.which;
        raw.code = (uint32_t)map_sdl_pad_button(ev->cbutton.button);
        return inq_input_push_raw(r, &raw);
    case SDL_CONTROLLERAXISMOTION:
        raw.kind = INQ_RAW_PAD_AXIS;
        raw.pad_id = (int32_t)ev->caxis.which;
        raw.code = (uint32_t)map_sdl_pad_axis(ev->caxis.axis);
        raw.axis_val = (int16_t)ev->caxis.value;
        return inq_input_push_raw(r, &raw);
    case SDL_CONTROLLERDEVICEREMOVED:
        raw.kind = INQ_RAW_PAD_REMOVED;
        raw.pad_id = (int32_t)ev->cdevice.which;
        return inq_input_push_raw(r, &raw);
    case SDL_WINDOWEVENT:
        if (ev->window.event == SDL_WINDOWEVENT_FOCUS_LOST ||
            ev->window.event == SDL_WINDOWEVENT_MINIMIZED ||
            ev->window.event == SDL_WINDOWEVENT_HIDDEN) {
            raw.kind = INQ_RAW_FOCUS_LOST;
            return inq_input_push_raw(r, &raw);
        }
        return false;
    default:
        return false;
    }
}
