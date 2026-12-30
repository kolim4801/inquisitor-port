/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <SDL.h>
#include <stdio.h>
#include <string.h>

#include "core/core.h"
#include "input/input.h"

#define CHECK(cond)                                             \
    do {                                                        \
        if (!(cond)) {                                          \
            fprintf(stderr, "%s:%d: check failed: %s\n",        \
                    __FILE__, __LINE__, #cond);                 \
            return 1;                                           \
        }                                                       \
    } while (0)

static void hash_drain(struct inq_input_router *r, struct inq_hash64 *h, size_t *out_n)
{
    struct inq_input_cmd c;
    size_t n = 0u;
    while (inq_input_pop(r, &c)) {
        inq_input_cmd_hash(&c, h);
        ++n;
    }
    if (out_n) *out_n = n;
}

static uint64_t run_deterministic_script(void)
{
    struct inq_input_router r;
    struct inq_hash64 h;
    struct inq_input_cmd c;
    inq_hash64_init(&h);
    inq_input_init(&r, 800u, 600u);

    SDL_Event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = SDL_KEYDOWN;
    ev.key.keysym.sym = SDLK_a;
    inq_input_feed_sdl_event(&r, &ev, 1u, 10u);

    memset(&ev, 0, sizeof ev);
    ev.type = SDL_FINGERDOWN;
    ev.tfinger.fingerId = 9;
    ev.tfinger.x = 0.25f;
    ev.tfinger.y = 0.75f;
    inq_input_feed_sdl_event(&r, &ev, 2u, 20u);

    ev.type = SDL_FINGERUP;
    inq_input_feed_sdl_event(&r, &ev, 3u, 50u);

    memset(&ev, 0, sizeof ev);
    ev.type = SDL_CONTROLLERBUTTONDOWN;
    ev.cbutton.button = SDL_CONTROLLER_BUTTON_Y;
    inq_input_feed_sdl_event(&r, &ev, 4u, 60u);

    while (inq_input_pop(&r, &c))
        inq_input_cmd_hash(&c, &h);
    return inq_hash64_finish(&h);
}

int main(void)
{
    struct inq_input_router r;
    struct inq_input_cmd c;
    struct inq_raw_event raw;
    struct inq_hash64 h;
    SDL_Event ev;

    CHECK(strcmp(inq_input_name(), "input") == 0);
    CHECK(inq_input_api_version() == 2u);

    inq_input_init(&r, 800u, 600u);
    inq_input_set_viewport(&r, 800u, 600u, 1920u, 1080u, 240, 0, 1440u, 1080u);
    int32_t lx = -1, ly = -1;
    CHECK(inq_input_map_window_point(&r, 240, 0, &lx, &ly) && lx == 0 && ly == 0);
    CHECK(inq_input_map_window_point(&r, 960, 540, &lx, &ly) && lx == 400 && ly == 300);
    CHECK(inq_input_map_window_point(&r, 1679, 1079, &lx, &ly) && lx == 799 && ly == 599);
    CHECK(inq_input_map_window_point(&r, 0, 0, &lx, &ly) && lx == 0 && ly == 0);

    /* Authentic SDL_TOUCH_MOUSEID synthetic event deduplication */
    inq_input_init(&r, 800u, 600u);
    memset(&ev, 0, sizeof ev);
    ev.type = SDL_MOUSEBUTTONDOWN;
    ev.button.which = SDL_TOUCH_MOUSEID;
    ev.button.button = SDL_BUTTON_LEFT;
    ev.button.x = 120;
    ev.button.y = 140;
    CHECK(!inq_input_feed_sdl_event(&r, &ev, 1u, 10u));

    ev.type = SDL_MOUSEMOTION;
    ev.motion.which = SDL_TOUCH_MOUSEID;
    ev.motion.x = 130;
    ev.motion.y = 150;
    CHECK(!inq_input_feed_sdl_event(&r, &ev, 1u, 12u));

    ev.type = SDL_MOUSEWHEEL;
    ev.wheel.which = SDL_TOUCH_MOUSEID;
    ev.wheel.y = 2;
    CHECK(!inq_input_feed_sdl_event(&r, &ev, 1u, 14u));

    ev.type = SDL_MOUSEBUTTONUP;
    ev.button.which = SDL_TOUCH_MOUSEID;
    ev.button.button = SDL_BUTTON_LEFT;
    CHECK(!inq_input_feed_sdl_event(&r, &ev, 1u, 16u));

    CHECK(r.dedup_dropped_count == 4u);
    CHECK(inq_input_queue_len(&r) == 0u);

    /* Touch single tap */
    memset(&ev, 0, sizeof ev);
    ev.type = SDL_FINGERDOWN;
    ev.tfinger.fingerId = 1;
    ev.tfinger.x = 0.5f;
    ev.tfinger.y = 0.5f;
    CHECK(inq_input_feed_sdl_event(&r, &ev, 2u, 100u));
    ev.type = SDL_FINGERUP;
    CHECK(inq_input_feed_sdl_event(&r, &ev, 3u, 140u));
    CHECK(inq_input_queue_len(&r) == 1u);
    CHECK(inq_input_pop(&r, &c));
    CHECK(c.source == INQ_INPUT_TOUCH && c.kind == INQ_CMD_PRIMARY_ACTION);
    CHECK(c.x == 400 && c.y == 300);

    /* Touch long-press emits single SECONDARY_ACTION and finger-up emits nothing extra */
    memset(&ev, 0, sizeof ev);
    ev.type = SDL_FINGERDOWN;
    ev.tfinger.fingerId = 2;
    ev.tfinger.x = 0.25f;
    ev.tfinger.y = 0.25f;
    CHECK(inq_input_feed_sdl_event(&r, &ev, 10u, 1000u));
    inq_input_update(&r, 11u, 1400u);
    CHECK(inq_input_queue_len(&r) == 0u);
    inq_input_update(&r, 12u, 1460u);
    CHECK(inq_input_queue_len(&r) == 1u);
    ev.type = SDL_FINGERUP;
    CHECK(inq_input_feed_sdl_event(&r, &ev, 13u, 1500u));
    CHECK(inq_input_queue_len(&r) == 1u);
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_SECONDARY_ACTION && c.tick == 12u);

    /* Touch drag-and-drop */
    memset(&raw, 0, sizeof raw);
    raw.kind = INQ_RAW_TOUCH_DOWN; raw.tick = 20u; raw.now_ms = 2000u;
    raw.finger_id = 3; raw.x = 100; raw.y = 100;
    CHECK(inq_input_push_raw(&r, &raw));
    raw.kind = INQ_RAW_TOUCH_MOVE; raw.tick = 21u; raw.now_ms = 2020u;
    raw.x = 150; raw.y = 120;
    CHECK(inq_input_push_raw(&r, &raw));
    raw.kind = INQ_RAW_TOUCH_UP; raw.tick = 22u; raw.now_ms = 2040u;
    raw.x = 160; raw.y = 130;
    CHECK(inq_input_push_raw(&r, &raw));
    CHECK(inq_input_queue_len(&r) == 3u);
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_DRAG_BEGIN && c.x == 100 && c.y == 100);
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_DRAG_MOVE && c.x == 150 && c.dx == 50 && c.dy == 20);
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_DRAG_END && c.x == 160 && c.y == 130);

    /* Two-finger tap -> one SECONDARY_ACTION at midpoint */
    memset(&raw, 0, sizeof raw);
    raw.tick = 30u; raw.now_ms = 3000u;
    raw.kind = INQ_RAW_TOUCH_DOWN; raw.finger_id = 10; raw.x = 200; raw.y = 200;
    CHECK(inq_input_push_raw(&r, &raw));
    raw.finger_id = 11; raw.x = 240; raw.y = 240;
    CHECK(inq_input_push_raw(&r, &raw));
    raw.kind = INQ_RAW_TOUCH_UP; raw.tick = 31u; raw.now_ms = 3050u;
    raw.finger_id = 11; CHECK(inq_input_push_raw(&r, &raw));
    raw.finger_id = 10; raw.x = 200; raw.y = 200; CHECK(inq_input_push_raw(&r, &raw));
    CHECK(inq_input_queue_len(&r) == 1u);
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_SECONDARY_ACTION && c.x == 220 && c.y == 220);

    /* Two-finger vertical scroll */
    memset(&raw, 0, sizeof raw);
    raw.tick = 35u; raw.now_ms = 3500u;
    raw.kind = INQ_RAW_TOUCH_DOWN; raw.finger_id = 12; raw.x = 300; raw.y = 300;
    CHECK(inq_input_push_raw(&r, &raw));
    raw.finger_id = 13; raw.x = 320; raw.y = 300;
    CHECK(inq_input_push_raw(&r, &raw));
    raw.kind = INQ_RAW_TOUCH_MOVE; raw.tick = 36u; raw.now_ms = 3520u;
    raw.finger_id = 12; raw.x = 300; raw.y = 330;
    CHECK(inq_input_push_raw(&r, &raw));
    raw.finger_id = 13; raw.x = 320; raw.y = 330;
    CHECK(inq_input_push_raw(&r, &raw));
    raw.kind = INQ_RAW_TOUCH_UP; raw.tick = 37u; raw.now_ms = 3540u;
    raw.finger_id = 12; CHECK(inq_input_push_raw(&r, &raw));
    raw.finger_id = 13; CHECK(inq_input_push_raw(&r, &raw));
    CHECK(inq_input_queue_len(&r) >= 1u);
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_SCROLL && c.dy > 0);
    while (inq_input_pop(&r, &c)) CHECK(c.kind == INQ_CMD_SCROLL);

    /* Controller deadzone, cursor clamping, UI vs gameplay parity, trigger hysteresis */
    memset(&raw, 0, sizeof raw);
    raw.kind = INQ_RAW_PAD_AXIS; raw.code = INQ_PAD_AXIS_LX; raw.axis_val = 5000; raw.tick = 40u;
    CHECK(inq_input_push_raw(&r, &raw));
    CHECK(inq_input_queue_len(&r) == 0u);
    raw.axis_val = 20000;
    CHECK(inq_input_push_raw(&r, &raw));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_MOVE_DIR && c.dx == 20000);
    raw.axis_val = 0;
    CHECK(inq_input_push_raw(&r, &raw));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_MOVE_DIR && c.dx == 0 && c.dy == 0);

    raw.code = INQ_PAD_AXIS_RX; raw.axis_val = 32767;
    CHECK(inq_input_push_raw(&r, &raw));
    raw.code = INQ_PAD_AXIS_RY; raw.axis_val = 32767;
    CHECK(inq_input_push_raw(&r, &raw));
    for (uint64_t t = 41u; t < 110u; ++t)
        inq_input_update(&r, t, t * 33u);
    CHECK(r.cursor_x == 799 && r.cursor_y == 599);
    while (inq_input_pop(&r, &c)) CHECK(c.kind == INQ_CMD_CURSOR_MOVE);

    raw.kind = INQ_RAW_PAD_BUTTON_DOWN; raw.code = INQ_PAD_BTN_RB; raw.tick = 111u;
    CHECK(inq_input_push_raw(&r, &raw));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_HOTBAR_SLOT && c.param == 1u);
    raw.code = INQ_PAD_BTN_LB;
    CHECK(inq_input_push_raw(&r, &raw));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_HOTBAR_SLOT && c.param == 0u);

    raw.kind = INQ_RAW_PAD_AXIS; raw.code = INQ_PAD_AXIS_LT; raw.axis_val = 16000;
    CHECK(inq_input_push_raw(&r, &raw));
    raw.axis_val = 20000;
    CHECK(inq_input_push_raw(&r, &raw));
    CHECK(inq_input_queue_len(&r) == 1u);
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_SCREEN_CHARACTER);
    raw.axis_val = 9000;
    CHECK(inq_input_push_raw(&r, &raw));
    raw.axis_val = 17000;
    CHECK(inq_input_push_raw(&r, &raw));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_SCREEN_CHARACTER);

    inq_input_set_ui_mode(&r, true);
    raw.kind = INQ_RAW_PAD_BUTTON_DOWN; raw.code = INQ_PAD_BTN_DPAD_DOWN;
    CHECK(inq_input_push_raw(&r, &raw));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_MENU_NAV && c.dy == 1);
    raw.code = INQ_PAD_BTN_RB;
    CHECK(inq_input_push_raw(&r, &raw));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_SCREEN_NEXT_TAB);
    inq_input_set_ui_mode(&r, false);

    /* KB/M bindings + key repeat handling + flipped wheel + queue overflow cap */
    memset(&ev, 0, sizeof ev);
    ev.type = SDL_KEYDOWN; ev.key.keysym.sym = SDLK_ESCAPE; ev.key.repeat = 0;
    CHECK(inq_input_feed_sdl_event(&r, &ev, 120u, 4000u));
    ev.key.repeat = 1;
    CHECK(inq_input_feed_sdl_event(&r, &ev, 121u, 4020u));
    CHECK(inq_input_queue_len(&r) == 1u);
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_PAUSE_TOGGLE);

    raw = (struct inq_raw_event){.kind = INQ_RAW_KEY_DOWN, .code = INQ_KEY_R};
    CHECK(inq_input_push_raw(&r, &raw));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_REPAIR);

    ev.key.keysym.sym = SDLK_r;
    ev.key.repeat = 0;
    CHECK(inq_input_feed_sdl_event(&r, &ev, 122u, 4030u));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_REPAIR);

    raw = (struct inq_raw_event){.kind = INQ_RAW_KEY_DOWN, .code = INQ_KEY_D};
    CHECK(inq_input_push_raw(&r, &raw));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_IDENTIFY);

    ev.key.keysym.sym = SDLK_d;
    ev.key.repeat = 0;
    CHECK(inq_input_feed_sdl_event(&r, &ev, 122u, 4035u));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_IDENTIFY);

    memset(&ev, 0, sizeof ev);
    ev.type = SDL_MOUSEWHEEL; ev.wheel.y = 3; ev.wheel.direction = SDL_MOUSEWHEEL_FLIPPED;
    CHECK(inq_input_feed_sdl_event(&r, &ev, 122u, 4040u));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_SCROLL && c.dy == -3);

    inq_input_init(&r, 800u, 600u);
    memset(&raw, 0, sizeof raw);
    raw.kind = INQ_RAW_KEY_DOWN; raw.code = INQ_KEY_F5;
    for (uint32_t i = 0u; i < INQ_INPUT_QUEUE_CAP + 10u; ++i) {
        raw.tick = 200u + i;
        (void)inq_input_push_raw(&r, &raw);
    }
    CHECK(inq_input_queue_len(&r) == INQ_INPUT_QUEUE_CAP);
    CHECK(r.dropped_cmd_count == 10u);
    size_t popped = 0u;
    inq_hash64_init(&h);
    hash_drain(&r, &h, &popped);
    CHECK(popped == INQ_INPUT_QUEUE_CAP);
    CHECK(inq_hash64_finish(&h) != 0u);

    /* Finding #5: asymmetric off-center viewport touch mapping */
    inq_input_init(&r, 800u, 600u);
    inq_input_set_viewport(&r, 800u, 600u, 1920u, 1080u, 100, 60, 1200u, 900u);
    memset(&ev, 0, sizeof ev);
    ev.type = SDL_FINGERDOWN; ev.tfinger.fingerId = 41;
    ev.tfinger.x = 0.5f; ev.tfinger.y = 0.5f;
    CHECK(inq_input_feed_sdl_event(&r, &ev, 300u, 5000u));
    ev.type = SDL_FINGERUP;
    CHECK(inq_input_feed_sdl_event(&r, &ev, 301u, 5040u));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_PRIMARY_ACTION && c.x == 573 && c.y == 320);

    /* Findings #1 & #2: multi-controller instance isolation and unplug reset */
    inq_input_init(&r, 800u, 600u);
    memset(&ev, 0, sizeof ev);
    ev.type = SDL_CONTROLLERAXISMOTION; ev.caxis.which = 1;
    ev.caxis.axis = SDL_CONTROLLER_AXIS_LEFTX; ev.caxis.value = 20000;
    CHECK(inq_input_feed_sdl_event(&r, &ev, 310u, 5100u));
    ev.caxis.axis = SDL_CONTROLLER_AXIS_RIGHTX; ev.caxis.value = 32767;
    CHECK(inq_input_feed_sdl_event(&r, &ev, 310u, 5100u));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_MOVE_DIR && c.dx == 20000);

    ev.caxis.which = 2;
    ev.caxis.axis = SDL_CONTROLLER_AXIS_LEFTX; ev.caxis.value = 0;
    CHECK(!inq_input_feed_sdl_event(&r, &ev, 311u, 5110u));
    ev.caxis.axis = SDL_CONTROLLER_AXIS_TRIGGERLEFT; ev.caxis.value = 25000;
    CHECK(!inq_input_feed_sdl_event(&r, &ev, 311u, 5110u));
    CHECK(r.pad_lx == 20000 && !r.lt_down && inq_input_queue_len(&r) == 0u);

    memset(&ev, 0, sizeof ev);
    ev.type = SDL_CONTROLLERDEVICEREMOVED; ev.cdevice.which = 2;
    CHECK(inq_input_feed_sdl_event(&r, &ev, 312u, 5120u));
    CHECK(r.has_active_pad && r.active_pad_id == 1 && r.pad_lx == 20000);

    ev.cdevice.which = 1;
    CHECK(inq_input_feed_sdl_event(&r, &ev, 313u, 5130u));
    CHECK(!r.has_active_pad && r.pad_lx == 0 && r.pad_rx == 0 && !r.lt_down);
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_MOVE_DIR && c.dx == 0 && c.dy == 0);
    inq_input_update(&r, 314u, 5140u);
    CHECK(inq_input_queue_len(&r) == 0u);

    /* Finding #3: UI mode stops held movement and restores held stick safely */
    memset(&ev, 0, sizeof ev);
    ev.type = SDL_CONTROLLERAXISMOTION; ev.caxis.which = 2;
    ev.caxis.axis = SDL_CONTROLLER_AXIS_LEFTX; ev.caxis.value = 20000;
    CHECK(inq_input_feed_sdl_event(&r, &ev, 320u, 5200u));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_MOVE_DIR && c.dx == 20000);
    inq_input_set_ui_mode(&r, true);
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_MOVE_DIR && c.dx == 0 && c.dy == 0);
    ev.caxis.value = 0;
    CHECK(inq_input_feed_sdl_event(&r, &ev, 321u, 5210u));
    inq_input_set_ui_mode(&r, false);
    CHECK(inq_input_queue_len(&r) == 0u);

    ev.caxis.value = -20000;
    CHECK(inq_input_feed_sdl_event(&r, &ev, 322u, 5220u));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_MOVE_DIR && c.dx == -20000);
    inq_input_set_ui_mode(&r, true);
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_MOVE_DIR && c.dx == 0 && c.dy == 0);
    inq_input_set_ui_mode(&r, false);
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_MOVE_DIR && c.dx == -20000);

    /* Finding #4: DRAG_END survives full queue saturation */
    inq_input_init(&r, 800u, 600u);
    memset(&raw, 0, sizeof raw);
    raw.tick = 400u; raw.kind = INQ_RAW_MOUSE_DOWN; raw.code = INQ_MOUSE_LEFT;
    raw.x = 100; raw.y = 100; CHECK(inq_input_push_raw(&r, &raw));
    raw.kind = INQ_RAW_MOUSE_MOVE; raw.x = 130; raw.y = 100;
    CHECK(inq_input_push_raw(&r, &raw));
    raw.kind = INQ_RAW_KEY_DOWN; raw.code = INQ_KEY_F5;
    for (uint32_t i = 0u; i < 300u; ++i) {
        raw.tick = 401u + i;
        (void)inq_input_push_raw(&r, &raw);
    }
    raw.kind = INQ_RAW_MOUSE_UP; raw.code = INQ_MOUSE_LEFT; raw.x = 150; raw.y = 150;
    CHECK(inq_input_push_raw(&r, &raw));
    CHECK(inq_input_queue_len(&r) == INQ_INPUT_QUEUE_CAP);
    struct inq_input_cmd first_cmd, last_cmd;
    CHECK(inq_input_pop(&r, &first_cmd) && first_cmd.kind == INQ_CMD_DRAG_BEGIN);
    last_cmd.kind = INQ_CMD_NONE;
    while (inq_input_pop(&r, &c)) last_cmd = c;
    CHECK(last_cmd.kind == INQ_CMD_DRAG_END && last_cmd.x == 150 && last_cmd.y == 150);

    /* Unmapped button does not claim active controller slot */
    inq_input_init(&r, 800u, 600u);
    memset(&ev, 0, sizeof ev);
    ev.type = SDL_CONTROLLERBUTTONDOWN;
    ev.cbutton.which = 1; ev.cbutton.button = SDL_CONTROLLER_BUTTON_GUIDE;
    CHECK(!inq_input_feed_sdl_event(&r, &ev, 500u, 7000u));
    CHECK(!r.has_active_pad);
    ev.cbutton.which = 2; ev.cbutton.button = SDL_CONTROLLER_BUTTON_A;
    CHECK(inq_input_feed_sdl_event(&r, &ev, 501u, 7010u));
    CHECK(r.has_active_pad && r.active_pad_id == 2);
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_PRIMARY_ACTION);

    /* Long-press released before next inq_input_update still yields SECONDARY_ACTION */
    inq_input_init(&r, 800u, 600u);
    memset(&ev, 0, sizeof ev);
    ev.type = SDL_FINGERDOWN; ev.tfinger.fingerId = 51;
    ev.tfinger.x = 0.5f; ev.tfinger.y = 0.5f;
    CHECK(inq_input_feed_sdl_event(&r, &ev, 510u, 6000u));
    ev.type = SDL_FINGERUP;
    CHECK(inq_input_feed_sdl_event(&r, &ev, 511u, 6500u));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_SECONDARY_ACTION);
    CHECK(inq_input_queue_len(&r) == 0u);

    /* Focus loss releases latched mouse drag cleanly */
    inq_input_init(&r, 800u, 600u);
    memset(&raw, 0, sizeof raw);
    raw.tick = 520u; raw.kind = INQ_RAW_MOUSE_DOWN; raw.code = INQ_MOUSE_LEFT;
    raw.x = 100; raw.y = 100; CHECK(inq_input_push_raw(&r, &raw));
    raw.kind = INQ_RAW_MOUSE_MOVE; raw.x = 130; raw.y = 100;
    CHECK(inq_input_push_raw(&r, &raw));
    memset(&ev, 0, sizeof ev);
    ev.type = SDL_WINDOWEVENT; ev.window.event = SDL_WINDOWEVENT_FOCUS_LOST;
    CHECK(inq_input_feed_sdl_event(&r, &ev, 521u, 7200u));
    CHECK(!r.left_down && !r.left_drag_active);
    last_cmd.kind = INQ_CMD_NONE;
    while (inq_input_pop(&r, &c)) last_cmd = c;
    CHECK(last_cmd.kind == INQ_CMD_DRAG_END);
    raw.kind = INQ_RAW_MOUSE_UP; raw.code = INQ_MOUSE_LEFT;
    CHECK(inq_input_push_raw(&r, &raw));
    CHECK(inq_input_queue_len(&r) == 0u);

    /* Rejected DRAG_BEGIN under full queue never becomes click on release (mouse & touch) */
    inq_input_init(&r, 800u, 600u);
    memset(&raw, 0, sizeof raw);
    raw.kind = INQ_RAW_KEY_DOWN; raw.code = INQ_KEY_F5;
    for (uint32_t i = 0u; i < INQ_INPUT_QUEUE_CAP; ++i) {
        raw.tick = 530u + i; (void)inq_input_push_raw(&r, &raw);
    }
    raw.kind = INQ_RAW_MOUSE_DOWN; raw.code = INQ_MOUSE_LEFT; raw.x = 100; raw.y = 100;
    CHECK(inq_input_push_raw(&r, &raw));
    raw.kind = INQ_RAW_MOUSE_MOVE; raw.x = 140; raw.y = 100;
    CHECK(!inq_input_push_raw(&r, &raw));
    CHECK(r.left_drag_suppressed && !r.left_drag_active);
    while (inq_input_pop(&r, &c)) {}
    raw.kind = INQ_RAW_MOUSE_UP; raw.code = INQ_MOUSE_LEFT;
    CHECK(inq_input_push_raw(&r, &raw));
    CHECK(inq_input_queue_len(&r) == 0u);

    memset(&raw, 0, sizeof raw);
    raw.kind = INQ_RAW_KEY_DOWN; raw.code = INQ_KEY_F5;
    for (uint32_t i = 0u; i < INQ_INPUT_QUEUE_CAP; ++i) {
        raw.tick = 600u + i; (void)inq_input_push_raw(&r, &raw);
    }
    memset(&raw, 0, sizeof raw);
    raw.kind = INQ_RAW_TOUCH_DOWN; raw.finger_id = 61; raw.x = 100; raw.y = 100;
    CHECK(inq_input_push_raw(&r, &raw));
    raw.kind = INQ_RAW_TOUCH_MOVE; raw.x = 140; raw.y = 100;
    CHECK(!inq_input_push_raw(&r, &raw));
    while (inq_input_pop(&r, &c)) {}
    raw.kind = INQ_RAW_TOUCH_UP;
    CHECK(inq_input_push_raw(&r, &raw));
    CHECK(inq_input_queue_len(&r) == 0u);

    /* Held stick exiting UI under full queue resumes via inq_input_update once drained */
    inq_input_init(&r, 800u, 600u);
    memset(&raw, 0, sizeof raw);
    raw.kind = INQ_RAW_PAD_AXIS; raw.pad_id = 3; raw.code = INQ_PAD_AXIS_LX;
    raw.axis_val = 20000; raw.tick = 700u;
    CHECK(inq_input_push_raw(&r, &raw));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_MOVE_DIR && c.dx == 20000);
    inq_input_set_ui_mode(&r, true);
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_MOVE_DIR && c.dx == 0);
    memset(&raw, 0, sizeof raw);
    raw.kind = INQ_RAW_KEY_DOWN; raw.code = INQ_KEY_F5;
    for (uint32_t i = 0u; i < INQ_INPUT_QUEUE_CAP; ++i) {
        raw.tick = 701u + i; (void)inq_input_push_raw(&r, &raw);
    }
    inq_input_set_ui_mode(&r, false);
    while (inq_input_pop(&r, &c)) {}
    inq_input_update(&r, 999u, 9990u);
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_MOVE_DIR && c.dx == 20000);

    /* Downscaled viewport endpoints remain reachable */
    inq_input_init(&r, 800u, 600u);
    inq_input_set_viewport(&r, 800u, 600u, 400u, 300u, 0, 0, 400u, 300u);
    CHECK(inq_input_map_window_point(&r, 0, 0, &lx, &ly) && lx == 0 && ly == 0);
    CHECK(inq_input_map_window_point(&r, 399, 299, &lx, &ly) && lx == 799 && ly == 599);

    /* Long-press dropped by full queue retries and succeeds on next update */
    inq_input_init(&r, 800u, 600u);
    memset(&raw, 0, sizeof raw);
    raw.kind = INQ_RAW_TOUCH_DOWN; raw.tick = 800u; raw.now_ms = 8000u;
    raw.finger_id = 71; raw.x = 200; raw.y = 200;
    CHECK(inq_input_push_raw(&r, &raw));
    raw.kind = INQ_RAW_KEY_DOWN; raw.code = INQ_KEY_F5;
    for (uint32_t i = 0u; i < INQ_INPUT_QUEUE_CAP; ++i) {
        raw.tick = 801u + i; (void)inq_input_push_raw(&r, &raw);
    }
    inq_input_update(&r, 810u, 8500u);
    while (inq_input_pop(&r, &c)) CHECK(c.kind == INQ_CMD_QUICKSAVE);
    inq_input_update(&r, 811u, 8520u);
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_SECONDARY_ACTION);

    /* Two-finger horizontal swipe does not emit SECONDARY_ACTION */
    inq_input_init(&r, 800u, 600u);
    memset(&raw, 0, sizeof raw);
    raw.tick = 820u; raw.now_ms = 8600u;
    raw.kind = INQ_RAW_TOUCH_DOWN; raw.finger_id = 81; raw.x = 200; raw.y = 200;
    CHECK(inq_input_push_raw(&r, &raw));
    raw.finger_id = 82; raw.x = 240; raw.y = 200;
    CHECK(inq_input_push_raw(&r, &raw));
    raw.kind = INQ_RAW_TOUCH_MOVE; raw.tick = 821u; raw.now_ms = 8620u;
    raw.finger_id = 81; raw.x = 240; raw.y = 200; CHECK(inq_input_push_raw(&r, &raw));
    raw.finger_id = 82; raw.x = 280; raw.y = 200; CHECK(inq_input_push_raw(&r, &raw));
    raw.kind = INQ_RAW_TOUCH_UP; raw.tick = 822u; raw.now_ms = 8640u;
    raw.finger_id = 81; CHECK(inq_input_push_raw(&r, &raw));
    raw.finger_id = 82; CHECK(inq_input_push_raw(&r, &raw));
    CHECK(inq_input_queue_len(&r) == 0u);

    /* SDL_MOUSE_TOUCHID synthetic touch events are dropped */
    memset(&ev, 0, sizeof ev);
    ev.type = SDL_FINGERDOWN; ev.tfinger.touchId = SDL_MOUSE_TOUCHID;
    ev.tfinger.fingerId = 1; ev.tfinger.x = 0.5f; ev.tfinger.y = 0.5f;
    CHECK(!inq_input_feed_sdl_event(&r, &ev, 830u, 8700u));
    ev.type = SDL_FINGERUP;
    CHECK(!inq_input_feed_sdl_event(&r, &ev, 831u, 8720u));
    CHECK(r.dedup_dropped_count == 2u && inq_input_queue_len(&r) == 0u);

    /* Focus-loss mouse drag end keeps mouse's own coordinates even if shared cursor moved */
    inq_input_init(&r, 800u, 600u);
    memset(&raw, 0, sizeof raw);
    raw.tick = 840u; raw.kind = INQ_RAW_MOUSE_DOWN; raw.code = INQ_MOUSE_LEFT;
    raw.x = 100; raw.y = 100; CHECK(inq_input_push_raw(&r, &raw));
    raw.kind = INQ_RAW_MOUSE_MOVE; raw.x = 140; raw.y = 120;
    CHECK(inq_input_push_raw(&r, &raw));
    raw.kind = INQ_RAW_PAD_AXIS; raw.pad_id = 1; raw.code = INQ_PAD_AXIS_RX; raw.axis_val = 32767;
    CHECK(inq_input_push_raw(&r, &raw));
    inq_input_update(&r, 841u, 8800u);
    CHECK(r.cursor_x != 140);
    while (inq_input_pop(&r, &c)) {}
    raw.kind = INQ_RAW_FOCUS_LOST; raw.tick = 842u;
    CHECK(inq_input_push_raw(&r, &raw));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_DRAG_END && c.x == 140 && c.y == 120);

    /* Multi-touch-device isolation with matching fingerId */
    inq_input_init(&r, 800u, 600u);
    memset(&ev, 0, sizeof ev);
    ev.type = SDL_FINGERDOWN; ev.tfinger.touchId = 10; ev.tfinger.fingerId = 1;
    ev.tfinger.x = 0.25f; ev.tfinger.y = 0.25f;
    CHECK(inq_input_feed_sdl_event(&r, &ev, 850u, 8900u));
    ev.tfinger.touchId = 20; ev.tfinger.fingerId = 1;
    ev.tfinger.x = 0.75f; ev.tfinger.y = 0.75f;
    CHECK(inq_input_feed_sdl_event(&r, &ev, 850u, 8910u));
    ev.type = SDL_FINGERUP; ev.tfinger.touchId = 20; ev.tfinger.fingerId = 1;
    CHECK(inq_input_feed_sdl_event(&r, &ev, 851u, 8920u));
    CHECK(inq_input_queue_len(&r) == 0u);
    ev.tfinger.touchId = 10; ev.tfinger.fingerId = 1;
    ev.tfinger.x = 0.25f; ev.tfinger.y = 0.25f;
    CHECK(inq_input_feed_sdl_event(&r, &ev, 852u, 8930u));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_SECONDARY_ACTION);
    CHECK(inq_input_queue_len(&r) == 0u);

    /* Direct DOWN->UP jump beyond drag threshold without MOVE (mouse & touch) */
    inq_input_init(&r, 800u, 600u);
    memset(&raw, 0, sizeof raw);
    raw.tick = 860u; raw.kind = INQ_RAW_MOUSE_DOWN; raw.code = INQ_MOUSE_LEFT;
    raw.x = 100; raw.y = 100; CHECK(inq_input_push_raw(&r, &raw));
    raw.kind = INQ_RAW_MOUSE_UP; raw.x = 150; raw.y = 100;
    CHECK(inq_input_push_raw(&r, &raw));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_DRAG_BEGIN && c.x == 100);
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_DRAG_MOVE && c.dx == 50);
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_DRAG_END && c.x == 150);

    memset(&raw, 0, sizeof raw);
    raw.tick = 861u; raw.now_ms = 9000u; raw.kind = INQ_RAW_TOUCH_DOWN;
    raw.touch_id = 1; raw.finger_id = 5; raw.x = 100; raw.y = 100;
    CHECK(inq_input_push_raw(&r, &raw));
    raw.kind = INQ_RAW_TOUCH_UP; raw.x = 150; raw.y = 100; raw.now_ms = 9020u;
    CHECK(inq_input_push_raw(&r, &raw));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_DRAG_BEGIN && c.x == 100);
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_DRAG_MOVE && c.dx == 50);
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_DRAG_END && c.x == 150);

    /* Two-finger tap stays pending on first release so remaining finger swipe cancels it */
    inq_input_init(&r, 800u, 600u);
    memset(&raw, 0, sizeof raw);
    raw.tick = 870u; raw.now_ms = 9100u;
    raw.kind = INQ_RAW_TOUCH_DOWN; raw.finger_id = 1; raw.x = 200; raw.y = 200;
    CHECK(inq_input_push_raw(&r, &raw));
    raw.finger_id = 2; raw.x = 240; raw.y = 200;
    CHECK(inq_input_push_raw(&r, &raw));
    raw.kind = INQ_RAW_TOUCH_UP; raw.finger_id = 2;
    CHECK(inq_input_push_raw(&r, &raw));
    CHECK(inq_input_queue_len(&r) == 0u);
    raw.kind = INQ_RAW_TOUCH_MOVE; raw.finger_id = 1; raw.x = 260; raw.y = 200;
    CHECK(inq_input_push_raw(&r, &raw));
    raw.kind = INQ_RAW_TOUCH_UP; raw.finger_id = 1;
    CHECK(inq_input_push_raw(&r, &raw));
    CHECK(inq_input_queue_len(&r) == 0u);

    /* Hotbar slot remains unchanged when queue is saturated */
    inq_input_init(&r, 800u, 600u);
    memset(&raw, 0, sizeof raw);
    raw.kind = INQ_RAW_KEY_DOWN; raw.code = INQ_KEY_F5;
    for (uint32_t i = 0u; i < INQ_INPUT_QUEUE_CAP; ++i) {
        raw.tick = 880u + i; (void)inq_input_push_raw(&r, &raw);
    }
    raw.code = INQ_KEY_5; CHECK(!inq_input_push_raw(&r, &raw));
    raw.kind = INQ_RAW_PAD_BUTTON_DOWN; raw.pad_id = 1; raw.code = INQ_PAD_BTN_RB;
    CHECK(!inq_input_push_raw(&r, &raw));
    CHECK(r.active_hotbar_slot == 0u);

    /* Dropped DRAG_MOVE preserves cumulative delta baseline */
    inq_input_init(&r, 800u, 600u);
    memset(&raw, 0, sizeof raw);
    raw.tick = 900u; raw.kind = INQ_RAW_MOUSE_DOWN; raw.code = INQ_MOUSE_LEFT;
    raw.x = 100; raw.y = 100; CHECK(inq_input_push_raw(&r, &raw));
    raw.kind = INQ_RAW_MOUSE_MOVE; raw.x = 120; raw.y = 100;
    CHECK(inq_input_push_raw(&r, &raw));
    raw.kind = INQ_RAW_KEY_DOWN; raw.code = INQ_KEY_F5;
    for (uint32_t i = 0u; i < INQ_INPUT_QUEUE_CAP; ++i) {
        raw.tick = 901u + i; (void)inq_input_push_raw(&r, &raw);
    }
    raw.kind = INQ_RAW_MOUSE_MOVE; raw.x = 150; raw.y = 100; raw.tick = 1200u;
    CHECK(!inq_input_push_raw(&r, &raw));
    while (inq_input_pop(&r, &c)) {}
    raw.x = 170; raw.y = 100; raw.tick = 1201u;
    CHECK(inq_input_push_raw(&r, &raw));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_DRAG_MOVE && c.dx == 50);

    /* Second finger after long press does not fire a second SECONDARY_ACTION */
    inq_input_init(&r, 800u, 600u);
    memset(&raw, 0, sizeof raw);
    raw.kind = INQ_RAW_TOUCH_DOWN; raw.tick = 1210u; raw.now_ms = 12000u;
    raw.touch_id = 1; raw.finger_id = 1; raw.x = 200; raw.y = 200;
    CHECK(inq_input_push_raw(&r, &raw));
    inq_input_update(&r, 1211u, 12500u);
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_SECONDARY_ACTION);
    raw.finger_id = 2; raw.x = 240; raw.y = 200; raw.tick = 1212u; raw.now_ms = 12520u;
    CHECK(inq_input_push_raw(&r, &raw));
    raw.kind = INQ_RAW_TOUCH_UP; raw.finger_id = 2; CHECK(inq_input_push_raw(&r, &raw));
    raw.finger_id = 1; CHECK(inq_input_push_raw(&r, &raw));
    CHECK(inq_input_queue_len(&r) == 0u);

    /* Dropped two-finger scroll preserves total displacement */
    inq_input_init(&r, 800u, 600u);
    memset(&raw, 0, sizeof raw);
    raw.kind = INQ_RAW_KEY_DOWN; raw.code = INQ_KEY_F5;
    for (uint32_t i = 0u; i < INQ_INPUT_QUEUE_CAP; ++i) {
        raw.tick = 1220u + i; (void)inq_input_push_raw(&r, &raw);
    }
    memset(&raw, 0, sizeof raw);
    raw.tick = 1500u; raw.now_ms = 15000u;
    raw.kind = INQ_RAW_TOUCH_DOWN; raw.finger_id = 3; raw.x = 300; raw.y = 300;
    CHECK(inq_input_push_raw(&r, &raw));
    raw.finger_id = 4; raw.x = 320; raw.y = 300;
    CHECK(inq_input_push_raw(&r, &raw));
    raw.kind = INQ_RAW_TOUCH_MOVE; raw.tick = 1501u; raw.now_ms = 15020u;
    raw.finger_id = 3; raw.x = 300; raw.y = 330; CHECK(!inq_input_push_raw(&r, &raw));
    raw.finger_id = 4; raw.x = 320; raw.y = 330; CHECK(!inq_input_push_raw(&r, &raw));
    while (inq_input_pop(&r, &c)) {}
    raw.finger_id = 3; raw.x = 300; raw.y = 340; CHECK(inq_input_push_raw(&r, &raw));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_SCROLL && c.dy == 35);

    /* Dropped UI MENU_NAV retries via inq_input_update; dropped CURSOR_MOVE keeps delta */
    inq_input_init(&r, 800u, 600u);
    inq_input_set_ui_mode(&r, true);
    memset(&raw, 0, sizeof raw);
    raw.kind = INQ_RAW_KEY_DOWN; raw.code = INQ_KEY_F5;
    for (uint32_t i = 0u; i < INQ_INPUT_QUEUE_CAP; ++i) {
        raw.tick = 1600u + i; (void)inq_input_push_raw(&r, &raw);
    }
    memset(&raw, 0, sizeof raw);
    raw.kind = INQ_RAW_PAD_AXIS; raw.pad_id = 5; raw.code = INQ_PAD_AXIS_LX;
    raw.axis_val = 20000; raw.tick = 1900u;
    CHECK(!inq_input_push_raw(&r, &raw));
    while (inq_input_pop(&r, &c)) {}
    inq_input_update(&r, 1901u, 19000u);
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_MENU_NAV && c.dx == 1);

    inq_input_init(&r, 800u, 600u);
    memset(&raw, 0, sizeof raw);
    raw.kind = INQ_RAW_KEY_DOWN; raw.code = INQ_KEY_F5;
    for (uint32_t i = 0u; i < INQ_INPUT_QUEUE_CAP; ++i) {
        raw.tick = 1910u + i; (void)inq_input_push_raw(&r, &raw);
    }
    memset(&raw, 0, sizeof raw);
    raw.kind = INQ_RAW_MOUSE_MOVE; raw.x = 500; raw.y = 300; raw.tick = 2200u;
    CHECK(!inq_input_push_raw(&r, &raw));
    CHECK(r.cursor_x == 400);
    while (inq_input_pop(&r, &c)) {}
    raw.x = 550; raw.y = 300; raw.tick = 2201u;
    CHECK(inq_input_push_raw(&r, &raw));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_CURSOR_MOVE && c.dx == 150);

    inq_input_init(&r, 800u, 600u);
    CHECK(inq_input_next_timer_ns(&r, UINT64_C(1000000000)) == UINT64_MAX);
    memset(&ev, 0, sizeof ev);
    ev.type = SDL_FINGERDOWN; ev.tfinger.fingerId = 99;
    ev.tfinger.x = 0.5f; ev.tfinger.y = 0.5f;
    CHECK(inq_input_feed_sdl_event(&r, &ev, 2300u, 1000u));
    CHECK(inq_input_next_timer_ns(&r, UINT64_C(1000000000)) ==
          (UINT64_C(1000) + INQ_TOUCH_LONG_PRESS_MS) * UINT64_C(1000000));
    inq_input_init(&r, 800u, 600u);
    r.has_active_pad = true;
    r.active_source = INQ_INPUT_CONTROLLER;
    r.pad_rx = 16000;
    CHECK(inq_input_next_timer_ns(&r, UINT64_C(2000000000)) == UINT64_C(2000000000));
    inq_input_update(&r, 2301u, 2000u);
    CHECK(inq_input_next_timer_ns(&r, UINT64_C(2010000000)) == UINT64_C(2033000000));
    while (inq_input_pop(&r, &c)) {}
    /* Direct higher-frequency caller still receives per-update displacement; timer reschedules +33ms. */
    inq_input_update(&r, 2302u, 2010u);
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_CURSOR_MOVE);
    CHECK(inq_input_next_timer_ns(&r, UINT64_C(2020000000)) == UINT64_C(2043000000));
    inq_input_update(&r, 2303u, 2043u);
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_CURSOR_MOVE);
    CHECK(inq_input_next_timer_ns(&r, UINT64_C(2050000000)) == UINT64_C(2076000000));

    inq_input_init(&r, 800u, 600u);
    memset(&raw, 0, sizeof raw);
    raw.kind = INQ_RAW_PAD_AXIS; raw.pad_id = 1; raw.code = INQ_PAD_AXIS_RX;
    raw.axis_val = 20000; raw.tick = 2400u; raw.now_ms = 2000u;
    CHECK(inq_input_push_raw(&r, &raw));
    CHECK(inq_input_next_timer_ns(&r, UINT64_C(2015000000)) == UINT64_C(2000000000));

    /* Due-only updates must fire an earlier touch long-press without advancing pad cursor repeat. */
    inq_input_init(&r, 800u, 600u);
    memset(&ev, 0, sizeof ev);
    ev.type = SDL_FINGERDOWN; ev.tfinger.fingerId = 100;
    ev.tfinger.x = 0.25f; ev.tfinger.y = 0.25f;
    uint64_t down_ms = 4010u - INQ_TOUCH_LONG_PRESS_MS;
    CHECK(inq_input_feed_sdl_event(&r, &ev, 2400u, down_ms));
    r.has_active_pad = true;
    r.active_source = INQ_INPUT_CONTROLLER;
    r.pad_rx = 16000;
    inq_input_update_due(&r, 2401u, 4000u);
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_CURSOR_MOVE);
    CHECK(inq_input_next_timer_ns(&r, UINT64_C(4000000000)) == UINT64_C(4010000000));
    int32_t cx_before = r.cursor_x;
    inq_input_update_due(&r, 2402u, 4010u);
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_SECONDARY_ACTION && c.source == INQ_INPUT_TOUCH);
    CHECK(inq_input_queue_len(&r) == 0u && r.cursor_x == cx_before);
    CHECK(inq_input_next_timer_ns(&r, UINT64_C(4010000000)) == UINT64_C(4033000000));
    inq_input_update_due(&r, 2403u, 4033u);
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_CURSOR_MOVE);

    /* Overdue delay (33..249 ms past deadline) advances strictly past now_ms so repeated due calls never burst. */
    inq_input_update_due(&r, 2404u, 4166u);
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_CURSOR_MOVE);
    CHECK(inq_input_queue_len(&r) == 0u);
    CHECK(inq_input_next_timer_ns(&r, UINT64_C(4166000000)) == UINT64_C(4198000000));
    inq_input_update_due(&r, 2405u, 4166u);
    CHECK(inq_input_queue_len(&r) == 0u);

    r.cursor_x = 795; r.cursor_y = 300; r.pad_rx = 16000; r.pad_ry = 0;
    inq_input_update(&r, 2406u, 4200u);
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_CURSOR_MOVE && r.cursor_x == 799);
    CHECK(!r.pad_repeat_armed);
    CHECK(inq_input_next_timer_ns(&r, UINT64_C(4200000000)) == UINT64_MAX);
    r.cursor_x = 799; r.pad_rx = 16000; r.pad_ry = 0;
    CHECK(inq_input_next_timer_ns(&r, UINT64_C(4200000000)) == UINT64_MAX);
    r.cursor_x = 0; r.pad_rx = -16000; r.pad_ry = 0;
    CHECK(inq_input_next_timer_ns(&r, UINT64_C(4200000000)) == UINT64_MAX);
    inq_input_set_ui_mode(&r, true);
    r.pad_rx = 2000; r.pad_ry = 0;
    CHECK(inq_input_next_timer_ns(&r, UINT64_C(4200000000)) == UINT64_MAX);
    r.pad_rx = 8192; r.pad_ry = 0;
    CHECK(inq_input_next_timer_ns(&r, UINT64_C(4200000000)) != UINT64_MAX);

    inq_input_set_ui_mode(&r, false);
    r.viewport.logical_w = (uint32_t)INT32_MAX + 1u;
    r.viewport.logical_h = UINT32_MAX;
    r.cursor_x = 0; r.cursor_y = 0;
    r.pad_rx = 16000; r.pad_ry = 0;
    CHECK(inq_input_next_timer_ns(&r, UINT64_C(4200000000)) != UINT64_MAX);
    inq_input_update_due(&r, 2407u, 4200u);
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_CURSOR_MOVE && r.cursor_x > 0);

    /* Full-queue pad repeat must stay immediately due after draining (gameplay and UI). */
    inq_input_init(&r, 800u, 600u);
    memset(&raw, 0, sizeof raw);
    raw.kind = INQ_RAW_PAD_AXIS; raw.pad_id = 1; raw.code = INQ_PAD_AXIS_RX;
    raw.axis_val = 16000; raw.tick = 2500u; raw.now_ms = 5000u;
    CHECK(inq_input_push_raw(&r, &raw));
    struct inq_raw_event fill_btn;
    memset(&fill_btn, 0, sizeof fill_btn);
    fill_btn.kind = INQ_RAW_PAD_BUTTON_DOWN;
    fill_btn.pad_id = 1;
    fill_btn.code = INQ_PAD_BTN_START;
    fill_btn.tick = 2501u;
    fill_btn.now_ms = 5000u;
    for (size_t i = 0u; i < INQ_INPUT_QUEUE_CAP; ++i)
        CHECK(inq_input_push_raw(&r, &fill_btn));
    CHECK(inq_input_queue_len(&r) == INQ_INPUT_QUEUE_CAP);
    int32_t full_cx = r.cursor_x;
    inq_input_update_due(&r, 2502u, 5000u);
    CHECK(r.cursor_x == full_cx);
    CHECK(inq_input_next_timer_ns(&r, UINT64_C(5000000000)) == UINT64_C(5000000000));
    while (inq_input_pop(&r, &c)) {}
    inq_input_update_due(&r, 2503u, 5000u);
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_CURSOR_MOVE && r.cursor_x > full_cx);
    CHECK(inq_input_next_timer_ns(&r, UINT64_C(5000000000)) == UINT64_C(5033000000));

    inq_input_set_ui_mode(&r, true);
    for (size_t i = 0u; i < INQ_INPUT_QUEUE_CAP; ++i)
        CHECK(inq_input_push_raw(&r, &fill_btn));
    CHECK(inq_input_queue_len(&r) == INQ_INPUT_QUEUE_CAP);
    inq_input_update_due(&r, 2504u, 5033u);
    CHECK(inq_input_next_timer_ns(&r, UINT64_C(5033000000)) == UINT64_C(5033000000));
    while (inq_input_pop(&r, &c)) {}
    inq_input_update_due(&r, 2505u, 5033u);
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_SCROLL);
    CHECK(inq_input_next_timer_ns(&r, UINT64_C(5033000000)) == UINT64_C(5066000000));

    inq_input_init(&r, 800u, 600u);
    CHECK(r.text_input_mode == false);
    raw = (struct inq_raw_event){
        .kind = INQ_RAW_KEY_DOWN, .code = INQ_KEY_BACKSPACE,
        .tick = 2600u, .now_ms = 6000u
    };
    CHECK(inq_input_push_raw(&r, &raw));
    CHECK(!inq_input_pop(&r, &c));

    raw.kind = INQ_RAW_TEXT_CHAR;
    raw.code = 'A';
    CHECK(inq_input_push_raw(&r, &raw));
    CHECK(inq_input_queue_len(&r) == 0u);

    SDL_Event sev = {0};
    sev.type = SDL_TEXTINPUT;
    snprintf(sev.text.text, sizeof sev.text.text, "Hi");
    CHECK(!inq_input_feed_sdl_event(&r, &sev, 2600u, 6000u));
    CHECK(!inq_input_pop(&r, &c));

    inq_input_set_text_mode(&r, true);
    CHECK(r.text_input_mode == true);
    raw.kind = INQ_RAW_KEY_DOWN;
    const uint32_t hotkeys[] = {INQ_KEY_A, INQ_KEY_I, INQ_KEY_SPACE, INQ_KEY_F5};
    for (size_t i = 0u; i < sizeof hotkeys / sizeof hotkeys[0]; ++i) {
        raw.code = hotkeys[i];
        CHECK(inq_input_push_raw(&r, &raw));
        CHECK(!inq_input_pop(&r, &c));
    }

    const struct {
        uint32_t key;
        enum inq_cmd_kind command;
    } text_keys[] = {
        {INQ_KEY_BACKSPACE, INQ_CMD_TEXT_BACKSPACE},
        {INQ_KEY_ESCAPE, INQ_CMD_PAUSE_TOGGLE},
        {INQ_KEY_RETURN, INQ_CMD_MENU_CONFIRM},
        {INQ_KEY_TAB, INQ_CMD_SCREEN_NEXT_TAB},
        {INQ_KEY_DOWN, INQ_CMD_MENU_NAV}
    };
    for (size_t i = 0u; i < sizeof text_keys / sizeof text_keys[0]; ++i) {
        raw.code = text_keys[i].key;
        CHECK(inq_input_push_raw(&r, &raw));
        CHECK(inq_input_pop(&r, &c) && c.kind == text_keys[i].command);
        if (raw.code == INQ_KEY_DOWN)
            CHECK(c.dy == 1);
        CHECK(!inq_input_pop(&r, &c));
    }

    raw.kind = INQ_RAW_TEXT_CHAR;
    const uint32_t invalid_codepoints[] = {'\n', 0x7fu, 0x85u, 0xD800u, 0x110000u};
    for (size_t i = 0u; i < sizeof invalid_codepoints / sizeof invalid_codepoints[0]; ++i) {
        raw.code = invalid_codepoints[i];
        CHECK(inq_input_push_raw(&r, &raw));
        CHECK(!inq_input_pop(&r, &c));
    }

    snprintf(sev.text.text, sizeof sev.text.text, "Tom\xc3\xa1\xc5\xa1");
    CHECK(inq_input_feed_sdl_event(&r, &sev, 2600u, 6000u));
    const uint32_t codepoints[] = {'T', 'o', 'm', 0x00E1u, 0x0161u};
    for (size_t i = 0u; i < sizeof codepoints / sizeof codepoints[0]; ++i) {
        CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_TEXT_CHAR && c.param == codepoints[i]);
        CHECK(c.dx == 0 && c.dy == 0);
    }
    CHECK(!inq_input_pop(&r, &c));

    snprintf(sev.text.text, sizeof sev.text.text, "\xc3\x28");
    CHECK(!inq_input_feed_sdl_event(&r, &sev, 2600u, 6000u));
    CHECK(!inq_input_pop(&r, &c));
    snprintf(sev.text.text, sizeof sev.text.text, "\xc0\xaf");
    CHECK(!inq_input_feed_sdl_event(&r, &sev, 2600u, 6000u));
    CHECK(!inq_input_pop(&r, &c));
    memset(sev.text.text, 'A', sizeof sev.text.text);
    CHECK(!inq_input_feed_sdl_event(&r, &sev, 2600u, 6000u));
    CHECK(!inq_input_pop(&r, &c));

    raw.kind = INQ_RAW_TEXT_CHAR;
    raw.code = 'X';
    while (inq_input_queue_len(&r) < INQ_INPUT_QUEUE_CAP - 1u)
        CHECK(inq_input_push_raw(&r, &raw));
    uint64_t drops_before = r.dropped_cmd_count;
    snprintf(sev.text.text, sizeof sev.text.text, "ab");
    CHECK(!inq_input_feed_sdl_event(&r, &sev, 2600u, 6000u));
    CHECK(inq_input_queue_len(&r) == INQ_INPUT_QUEUE_CAP - 1u);
    CHECK(r.dropped_cmd_count == drops_before + 2u);
    while (inq_input_pop(&r, &c)) {}

    sev = (SDL_Event){0};
    sev.type = SDL_TEXTEDITING;
    snprintf(sev.edit.text, sizeof sev.edit.text, "ni");
    CHECK(inq_input_feed_sdl_event(&r, &sev, 2600u, 6000u) && r.ime_composing);
    CHECK(strcmp(inq_input_ime_preedit(&r), "ni") == 0);

    sev = (SDL_Event){0};
    sev.type = SDL_KEYDOWN;
    const SDL_Keycode ime_keys[] = {
        SDLK_RETURN, SDLK_RIGHT, SDLK_LEFT, SDLK_DOWN, SDLK_BACKSPACE, SDLK_DELETE,
        SDLK_ESCAPE
    };
    for (size_t i = 0u; i < sizeof ime_keys / sizeof ime_keys[0]; ++i) {
        sev.key.keysym.sym = ime_keys[i];
        CHECK(inq_input_feed_sdl_event(&r, &sev, 2600u, 6000u));
        CHECK(!inq_input_pop(&r, &c));
    }

    sev = (SDL_Event){0};
    sev.type = SDL_TEXTINPUT;
    snprintf(sev.text.text, sizeof sev.text.text, "n");
    CHECK(inq_input_feed_sdl_event(&r, &sev, 2600u, 6000u) && !r.ime_composing);
    CHECK(inq_input_ime_preedit(&r)[0] == '\0');
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_TEXT_CHAR && c.param == 'n');
    CHECK(!inq_input_pop(&r, &c));

    sev = (SDL_Event){0};
    sev.type = SDL_KEYDOWN;
    sev.key.keysym.sym = SDLK_DELETE;
    CHECK(inq_input_feed_sdl_event(&r, &sev, 2600u, 6000u));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_TEXT_CLEAR);
    CHECK(!inq_input_pop(&r, &c));

    sev = (SDL_Event){0};
    sev.type = SDL_TEXTEDITING;
    snprintf(sev.edit.text, sizeof sev.edit.text, "ka");
    CHECK(inq_input_feed_sdl_event(&r, &sev, 2600u, 6000u) && r.ime_composing);
    CHECK(strcmp(inq_input_ime_preedit(&r), "ka") == 0);
    sev.edit.text[0] = '\0';
    CHECK(inq_input_feed_sdl_event(&r, &sev, 2600u, 6000u) && !r.ime_composing);
    CHECK(inq_input_ime_preedit(&r)[0] == '\0');

    sev = (SDL_Event){0};
    sev.type = SDL_KEYDOWN;
    sev.key.keysym.sym = SDLK_RETURN;
    CHECK(inq_input_feed_sdl_event(&r, &sev, 2600u, 6000u));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_MENU_CONFIRM);
    CHECK(!inq_input_pop(&r, &c));

    sev = (SDL_Event){0};
    sev.type = SDL_TEXTEDITING;
    snprintf(sev.edit.text, sizeof sev.edit.text, "ni");
    CHECK(inq_input_feed_sdl_event(&r, &sev, 2600u, 6000u));
    CHECK(r.ime_composing && strcmp(inq_input_ime_preedit(&r), "ni") == 0);

    sev = (SDL_Event){0};
    sev.type = SDL_WINDOWEVENT;
    sev.window.event = SDL_WINDOWEVENT_FOCUS_LOST;
    CHECK(inq_input_feed_sdl_event(&r, &sev, 2600u, 6000u));
    CHECK(!r.ime_composing && inq_input_ime_preedit(&r)[0] == '\0');

    sev = (SDL_Event){0};
    sev.type = SDL_KEYDOWN;
    sev.key.keysym.sym = SDLK_RETURN;
    CHECK(inq_input_feed_sdl_event(&r, &sev, 2600u, 6000u));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_MENU_CONFIRM);
    CHECK(!inq_input_pop(&r, &c));

    sev = (SDL_Event){0};
    sev.type = SDL_TEXTEDITING;
    memset(sev.edit.text, 'A', sizeof sev.edit.text);
    CHECK(inq_input_feed_sdl_event(&r, &sev, 2600u, 6000u));
    CHECK(strlen(inq_input_ime_preedit(&r)) == sizeof sev.edit.text);
    inq_input_set_text_mode(&r, false);
    CHECK(!r.ime_composing);
    CHECK(inq_input_ime_preedit(&r)[0] == '\0');
    CHECK(r.text_input_mode == false);
    sev = (SDL_Event){0};
    sev.type = SDL_KEYDOWN;
    sev.key.keysym.sym = SDLK_DELETE;
    CHECK(inq_input_feed_sdl_event(&r, &sev, 2600u, 6000u));
    CHECK(!inq_input_pop(&r, &c));

    raw.kind = INQ_RAW_KEY_DOWN;
    raw.code = INQ_KEY_I;
    CHECK(inq_input_push_raw(&r, &raw));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_SCREEN_INVENTORY);
    CHECK(!inq_input_pop(&r, &c));

    inq_input_set_text_mode(&r, true);
    sev = (SDL_Event){0};
    sev.type = SDL_TEXTINPUT;
    memcpy(sev.text.text, "A", sizeof "A");
    CHECK(inq_input_feed_sdl_event(&r, &sev, 2601u, 6000u));
    memcpy(sev.text.text, "B", sizeof "B");
    CHECK(inq_input_feed_sdl_event(&r, &sev, 2601u, 6000u));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_TEXT_CHAR && c.param == 'A');
    CHECK(c.dx == 0 && c.dy == 0);
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_TEXT_CHAR && c.param == 'B');
    CHECK(c.dx == 0 && c.dy == 0);
    CHECK(!inq_input_pop(&r, &c));

    const char first_chunk[] = "1234567890123456789012345678901";
    memcpy(sev.text.text, first_chunk, sizeof first_chunk);
    CHECK(inq_input_feed_sdl_event(&r, &sev, 2601u, 6000u));
    memcpy(sev.text.text, "23", sizeof "23");
    CHECK(inq_input_feed_sdl_event(&r, &sev, 2601u, 6005u));
    CHECK(inq_input_queue_len(&r) == 33u);
    const char split_text[] = "123456789012345678901234567890123";
    for (size_t i = 0u; i < sizeof split_text - 1u; ++i) {
        CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_TEXT_CHAR);
        CHECK(c.param == (uint32_t)split_text[i]);
        CHECK(c.dx == 0 && c.dy == 0);
    }
    CHECK(!inq_input_pop(&r, &c));

    uint64_t d1 = run_deterministic_script();
    uint64_t d2 = run_deterministic_script();
    CHECK(d1 == d2 && d1 != 0u);

    sev = (SDL_Event){0};
    sev.type = SDL_TEXTINPUT;
    memcpy(sev.text.text, "Ab\xc3\x28", sizeof "Ab\xc3\x28");
    CHECK(!inq_input_feed_sdl_event(&r, &sev, 2601u, 6005u));
    CHECK(!inq_input_pop(&r, &c));

    const char *const empty_preedits[] = {"\x01", "\xc3\x28"};
    for (size_t i = 0u; i < sizeof empty_preedits / sizeof empty_preedits[0]; ++i) {
        sev = (SDL_Event){0};
        sev.type = SDL_TEXTEDITING;
        snprintf(sev.edit.text, sizeof sev.edit.text, "%s", empty_preedits[i]);
        CHECK(inq_input_feed_sdl_event(&r, &sev, 2601u, 6005u));
        CHECK(!r.ime_composing && inq_input_ime_preedit(&r)[0] == '\0');

        sev = (SDL_Event){0};
        sev.type = SDL_KEYDOWN;
        sev.key.keysym.sym = SDLK_RETURN;
        CHECK(inq_input_feed_sdl_event(&r, &sev, 2601u, 6005u));
        CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_MENU_CONFIRM);
        CHECK(!inq_input_pop(&r, &c));
    }

    inq_input_set_text_mode(&r, false);
    sev = (SDL_Event){0};
    sev.type = SDL_KEYDOWN;
    sev.key.keysym.sym = SDLK_h;
    CHECK(inq_input_feed_sdl_event(&r, &sev, 2601u, 6005u));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_STEALTH_TOGGLE);
    CHECK(!inq_input_pop(&r, &c));

    sev.key.keysym.sym = SDLK_e;
    CHECK(inq_input_feed_sdl_event(&r, &sev, 2601u, 6005u));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_STEAL_TOGGLE);
    CHECK(!inq_input_pop(&r, &c));

    sev.key.keysym.sym = SDLK_x;
    CHECK(inq_input_feed_sdl_event(&r, &sev, 2601u, 6005u));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_PARTY_HELP);
    CHECK(!inq_input_pop(&r, &c));

    sev.key.keysym.sym = SDLK_t;
    CHECK(inq_input_feed_sdl_event(&r, &sev, 2602u, 6006u));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_COMBAT_STANCE);
    CHECK(!inq_input_pop(&r, &c));

    sev.key.keysym.sym = SDLK_v;
    CHECK(inq_input_feed_sdl_event(&r, &sev, 2603u, 6007u));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_ATTACK_MODE);
    CHECK(!inq_input_pop(&r, &c));

    sev.key.keysym.sym = SDLK_q;
    CHECK(inq_input_feed_sdl_event(&r, &sev, 2604u, 6008u));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_SCREEN_JOURNAL);
    CHECK(!inq_input_pop(&r, &c));

    sev.key.keysym.sym = SDLK_j;
    CHECK(inq_input_feed_sdl_event(&r, &sev, 2604u, 6008u));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_SCREEN_JOURNAL);
    CHECK(!inq_input_pop(&r, &c));

    sev.key.keysym.sym = SDLK_p;
    CHECK(inq_input_feed_sdl_event(&r, &sev, 2604u, 6008u));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_SKILL_DEFENSE);
    CHECK(!inq_input_pop(&r, &c));

    sev.key.keysym.sym = SDLK_w;
    CHECK(inq_input_feed_sdl_event(&r, &sev, 2605u, 6009u));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_SKILL_STRIKE);
    CHECK(!inq_input_pop(&r, &c));

    /* Gameplay stick clicks and right-trigger chords. */
    inq_input_init(&r, 800u, 600u);
    inq_input_set_ui_mode(&r, false);
    ev = (SDL_Event){0};
    ev.type = SDL_CONTROLLERBUTTONDOWN;
    ev.cbutton.which = 1;
    ev.cbutton.button = SDL_CONTROLLER_BUTTON_LEFTSTICK;
    CHECK(inq_input_feed_sdl_event(&r, &ev, 2606u, 6010u));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_REPAIR);
    ev.cbutton.button = SDL_CONTROLLER_BUTTON_RIGHTSTICK;
    CHECK(inq_input_feed_sdl_event(&r, &ev, 2606u, 6010u));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_COMBAT_STANCE);
    CHECK(!inq_input_pop(&r, &c));

    SDL_Event rt = {0};
    rt.type = SDL_CONTROLLERAXISMOTION;
    rt.caxis.which = ev.cbutton.which;
    rt.caxis.axis = SDL_CONTROLLER_AXIS_TRIGGERRIGHT;
    rt.caxis.value = INQ_PAD_TRIGGER_PRESS;
    CHECK(inq_input_feed_sdl_event(&r, &rt, 2607u, 6011u));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_HOTBAR_SLOT);
    CHECK(!inq_input_pop(&r, &c));

    const struct {
        Uint8 button;
        enum inq_cmd_kind command;
    } rt_chords[] = {
        {SDL_CONTROLLER_BUTTON_A, INQ_CMD_ATTACK_MODE},
        {SDL_CONTROLLER_BUTTON_B, INQ_CMD_STOP_HOLD},
        {SDL_CONTROLLER_BUTTON_X, INQ_CMD_SKILL_DEFENSE},
        {SDL_CONTROLLER_BUTTON_Y, INQ_CMD_SKILL_STRIKE},
        {SDL_CONTROLLER_BUTTON_DPAD_UP, INQ_CMD_PARTY_HELP},
        {SDL_CONTROLLER_BUTTON_DPAD_DOWN, INQ_CMD_IDENTIFY},
        {SDL_CONTROLLER_BUTTON_DPAD_LEFT, INQ_CMD_SCREEN_JOURNAL},
        {SDL_CONTROLLER_BUTTON_DPAD_RIGHT, INQ_CMD_SCREEN_SPELLS},
        {SDL_CONTROLLER_BUTTON_START, INQ_CMD_QUICKSAVE},
        {SDL_CONTROLLER_BUTTON_BACK, INQ_CMD_QUICKLOAD},
        {SDL_CONTROLLER_BUTTON_LEFTSTICK, INQ_CMD_STEALTH_TOGGLE},
        {SDL_CONTROLLER_BUTTON_RIGHTSTICK, INQ_CMD_STEAL_TOGGLE},
    };
    for (size_t i = 0u; i < sizeof rt_chords / sizeof rt_chords[0]; ++i) {
        ev.cbutton.button = rt_chords[i].button;
        CHECK(inq_input_feed_sdl_event(&r, &ev, 2608u, 6012u));
        CHECK(inq_input_pop(&r, &c) && c.kind == rt_chords[i].command);
        if (ev.cbutton.button == SDL_CONTROLLER_BUTTON_X)
            CHECK(c.param == 0u);
        CHECK(!inq_input_pop(&r, &c));
    }

    rt.caxis.value = 0;
    (void)inq_input_feed_sdl_event(&r, &rt, 2609u, 6013u);
    ev.cbutton.button = SDL_CONTROLLER_BUTTON_A;
    CHECK(inq_input_feed_sdl_event(&r, &ev, 2609u, 6013u));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_PRIMARY_ACTION);
    CHECK(!inq_input_pop(&r, &c));

    ev.cbutton.button = SDL_CONTROLLER_BUTTON_X;
    CHECK(inq_input_feed_sdl_event(&r, &ev, 2609u, 6013u));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_HOTBAR_SLOT);
    CHECK(!inq_input_pop(&r, &c));

    /* UI buttons use the same bindings with RT released or held. */
    inq_input_set_ui_mode(&r, true);
    const Sint16 ui_rt_values[] = {0, INQ_PAD_TRIGGER_PRESS};
    for (size_t i = 0u; i < sizeof ui_rt_values / sizeof ui_rt_values[0]; ++i) {
        rt.caxis.value = ui_rt_values[i];
        CHECK(inq_input_feed_sdl_event(&r, &rt, 2610u, 6014u));
        if (rt.caxis.value >= INQ_PAD_TRIGGER_PRESS)
            CHECK(!inq_input_pop(&r, &c));
        ev.cbutton.button = SDL_CONTROLLER_BUTTON_X;
        CHECK(inq_input_feed_sdl_event(&r, &ev, 2610u, 6014u));
        CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_MENU_ACTION);
        CHECK(!inq_input_pop(&r, &c));
        ev.cbutton.button = SDL_CONTROLLER_BUTTON_LEFTSTICK;
        CHECK(inq_input_feed_sdl_event(&r, &ev, 2610u, 6014u));
        CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_REPAIR);
        ev.cbutton.button = SDL_CONTROLLER_BUTTON_RIGHTSTICK;
        CHECK(inq_input_feed_sdl_event(&r, &ev, 2610u, 6014u));
        CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_IDENTIFY);
        CHECK(!inq_input_pop(&r, &c));
    }

    inq_input_init(&r, 800u, 600u);
    sev = (SDL_Event){0};
    sev.type = SDL_KEYDOWN;
    sev.key.keysym.sym = SDLK_k;
    inq_input_set_ui_mode(&r, false);
    CHECK(inq_input_feed_sdl_event(&r, &sev, 2611u, 6015u));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_SCREEN_SKILLS);
    CHECK(!inq_input_pop(&r, &c));
    inq_input_set_ui_mode(&r, true);
    CHECK(inq_input_feed_sdl_event(&r, &sev, 2612u, 6016u));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_SCREEN_SKILLS);
    CHECK(!inq_input_pop(&r, &c));

    raw = (struct inq_raw_event){ .kind = INQ_RAW_KEY_DOWN, .code = INQ_KEY_K };
    CHECK(inq_input_push_raw(&r, &raw));
    CHECK(inq_input_pop(&r, &c) && c.kind == INQ_CMD_SCREEN_SKILLS);
    CHECK(!inq_input_pop(&r, &c));
    inq_input_set_text_mode(&r, true);
    CHECK(inq_input_push_raw(&r, &raw));
    CHECK(!inq_input_pop(&r, &c));
    inq_input_set_text_mode(&r, false);

    printf("INPUT_DIGEST=0x%016llx\n", (unsigned long long)d1);
    return 0;
}
