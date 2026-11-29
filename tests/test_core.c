/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <SDL.h>

#include "core/core.h"
#include "platform/platform.h"

#define CHECK(cond)                                             \
    do {                                                        \
        if (!(cond)) {                                          \
            fprintf(stderr, "%s:%d: check failed: %s\n",        \
                    __FILE__, __LINE__, #cond);                 \
            return 1;                                           \
        }                                                       \
    } while (0)

struct ev_tally {
    uint32_t total;
    uint32_t keydowns;
    uint32_t focus_lost;
    uint32_t user_events;
    uint32_t text_edits;
    uint32_t pad_events;
    Uint32 last_ts;
};
static void count_events_cb(const void *sdl_event_ptr, void *ctx)
{
    const SDL_Event *ev = (const SDL_Event *)sdl_event_ptr;
    struct ev_tally *t = (struct ev_tally *)ctx;
    if (!ev || !t) return;
    t->total++;
    if (ev->type == SDL_WINDOWEVENT && ev->window.event == SDL_WINDOWEVENT_FOCUS_LOST)
        t->focus_lost++;
    if (ev->type == SDL_USEREVENT && (ev->user.code == 42 || ev->user.code == 99))
        t->user_events++;
#if SDL_VERSION_ATLEAST(2, 0, 22)
    if (ev->type == SDL_TEXTEDITING_EXT)
        t->text_edits++;
#endif
    if (((ev->type == SDL_CONTROLLERBUTTONDOWN || ev->type == SDL_CONTROLLERBUTTONUP) &&
         ev->cbutton.which == 0x7fff0001) ||
        (ev->type == SDL_CONTROLLERDEVICEREMOVED && ev->cdevice.which == 0x7fff0001)) {
        t->pad_events++;
    }
    if (ev->type == SDL_KEYDOWN) {
        t->keydowns++;
        t->last_ts = ev->common.timestamp;
    }
}

static void destroy_win_cb(const void *ev_ptr, void *ctx)
{
    (void)ev_ptr;
    struct inq_window **wp = (struct inq_window **)ctx;
    if (wp && *wp) {
        inq_window_destroy(*wp);
        *wp = NULL;
    }
}

static void shutdown_platform_cb(const void *ev_ptr, void *ctx)
{
    (void)ev_ptr;
    bool *called = (bool *)ctx;
    if (called) *called = true;
    inq_platform_shutdown();
}

struct reinit_ctx {
    bool ran;
    bool reinit_ok;
    bool pushed_next;
};

static void reinit_platform_cb(const void *ev_ptr, void *ctx)
{
    (void)ev_ptr;
    struct reinit_ctx *rc = (struct reinit_ctx *)ctx;
    if (!rc) return;
    rc->ran = true;
    inq_platform_shutdown();
    rc->reinit_ok = inq_platform_init(false);
    if (rc->reinit_ok) {
        SDL_Event ev = {0};
        ev.type = SDL_USEREVENT;
        ev.user.code = 99;
        rc->pushed_next = (SDL_PushEvent(&ev) == 1);
    }
}

int main(void)
{
    int64_t si = 0;
    uint64_t su = 0;
    size_t ss = 0;
    CHECK(inq_add_i64(10, 20, &si) && si == 30);
    CHECK(!inq_add_i64(INT64_MAX, 1, &si));
    CHECK(!inq_add_i64(INT64_MIN, -1, &si));
    CHECK(inq_sub_i64(10, 25, &si) && si == -15);
    CHECK(!inq_sub_i64(INT64_MIN, 1, &si));
    CHECK(inq_sub_i64(-5, INT64_MIN, &si) && si == INT64_MAX - 4);
    CHECK(inq_mul_i64(-7, 6, &si) && si == -42);
    CHECK(!inq_mul_i64(INT64_MIN, -1, &si));
    CHECK(!inq_mul_i64(INT64_MAX / 2 + 1, 2, &si));
    CHECK(inq_add_u64(10u, 20u, &su) && su == 30u);
    CHECK(!inq_add_u64(UINT64_MAX, 1u, &su));
    CHECK(inq_mul_size(0u, SIZE_MAX, &ss) && ss == 0u);
    CHECK(!inq_mul_size(SIZE_MAX, 2u, &ss));

    inq_log_set_level(INQ_LOG_DEBUG);
    CHECK(inq_log_get_level() == INQ_LOG_DEBUG);
    inq_log_set_level((enum inq_log_level)99);
    CHECK(inq_log_get_level() == INQ_LOG_DEBUG);
    inq_log_set_level(INQ_LOG_ERROR);
    CHECK(inq_log_get_level() == INQ_LOG_ERROR);
    inq_logf(INQ_LOG_INFO, "test", "suppressed");
    inq_log_set_level(INQ_LOG_WARN);

    struct inq_rng r1, r2, r3;
    inq_rng_seed_stream(&r1, 0u, INQ_RNG_WORLD);
    inq_rng_seed_stream(&r2, 0u, INQ_RNG_WORLD);
    inq_rng_seed_stream(&r3, 0u, INQ_RNG_COMBAT);
    uint64_t v1 = inq_rng_next_u64(&r1), v2 = inq_rng_next_u64(&r2), v3 = inq_rng_next_u64(&r3);
    CHECK(v1 == v2 && v1 != v3);
    CHECK(inq_rng_range_u32(&r1, 0u) == 0u);
    for (int i = 0; i < 64; ++i)
        CHECK(inq_rng_range_u32(&r1, 7u) < 7u);

    struct inq_hash64 h1, h2;
    inq_hash64_init(&h1);
    CHECK(inq_hash64_finish(&h1) == UINT64_C(0xcbf29ce484222325));
    inq_hash64_bytes(&h1, "foobar", 6u);
    CHECK(inq_hash64_finish(&h1) == UINT64_C(0x85944171f73967e8));

    static const uint8_t le_ref[12] = { 1, 2, 3, 4, 8, 7, 6, 5, 4, 3, 2, 1 };
    inq_hash64_init(&h1);
    inq_hash64_bytes(&h1, le_ref, sizeof le_ref);
    inq_hash64_init(&h2);
    inq_hash64_u32_le(&h2, 0x04030201u);
    inq_hash64_u64_le(&h2, UINT64_C(0x0102030405060708));
    CHECK(inq_hash64_finish(&h1) == inq_hash64_finish(&h2));

    struct inq_settings cfg;
    char err[128];
    inq_settings_defaults(&cfg);
    CHECK(cfg.width == 800u && cfg.height == 600u && !cfg.fullscreen && cfg.lang == INQ_LANG_EN);

    const char *ini_ok =
        "# sample\n[video]\nwidth=1024\nheight=768\nfullscreen=true\nrenderer=gles2\n"
        "[locale]\nlanguage=es\n[audio]\nmaster_volume=50\nmusic_volume=40\nsfx_volume=30\n";
    CHECK(inq_settings_parse_buf(ini_ok, strlen(ini_ok), &cfg, err, sizeof err));
    CHECK(cfg.width == 1024u && cfg.height == 768u && cfg.fullscreen);
    CHECK(cfg.renderer == INQ_RENDER_GLES2 && cfg.lang == INQ_LANG_ES);
    CHECK(cfg.master_volume == 50u && cfg.music_volume == 40u && cfg.sfx_volume == 30u);

    CHECK(!inq_settings_parse_buf("[bogus]\nx=1\n", 12u, &cfg, err, sizeof err) && err[0] != '\0');
    CHECK(!inq_settings_parse_buf("[video]\nwidth=100\n", 18u, &cfg, err, sizeof err));
    CHECK(!inq_settings_parse_buf(ini_ok, (size_t)INQ_SETTINGS_MAX_BYTES + 1u, &cfg, err, sizeof err));
    CHECK(!inq_settings_load_file("/nonexistent/inq/settings.ini", &cfg, err, sizeof err));

    struct inq_platform_paths paths;
    CHECK(setenv("HOME", "/home/inqtest", 1) == 0);
    CHECK(setenv("XDG_CONFIG_HOME", "relative/dir", 1) == 0);
    CHECK(setenv("XDG_DATA_HOME", "/tmp/../etc", 1) == 0);
    CHECK(inq_platform_resolve_paths(&paths));
    CHECK(strcmp(paths.config_dir, "/home/inqtest/.config/inquisitorport") == 0);
    CHECK(strcmp(paths.data_dir, "/home/inqtest/.local/share/inquisitorport") == 0);
    CHECK(strcmp(paths.save_dir, "/home/inqtest/.local/share/inquisitorport/saves") == 0);

    CHECK(setenv("XDG_CONFIG_HOME", "/opt/inq_cfg/", 1) == 0);
    CHECK(setenv("XDG_DATA_HOME", "/opt/inq_data", 1) == 0);
    CHECK(inq_platform_resolve_paths(&paths));
    CHECK(strcmp(paths.config_dir, "/opt/inq_cfg/inquisitorport") == 0);
    CHECK(strcmp(paths.data_dir, "/opt/inq_data/inquisitorport") == 0);

    CHECK(unsetenv("XDG_CONFIG_HOME") == 0 && unsetenv("XDG_DATA_HOME") == 0);
    CHECK(setenv("HOME", "relhome", 1) == 0);
    CHECK(!inq_platform_resolve_paths(&paths));

    uint64_t t0 = inq_monotonic_ns();
    inq_sleep_ms(2u);
    uint64_t t1 = inq_monotonic_ns();
    CHECK(t0 > 0u && t1 >= t0);

    struct inq_pacer pacer;
    inq_pacer_init(NULL, INQ_PACE_EVENT_ONLY, 0u);
    inq_pacer_set_mode(NULL, INQ_PACE_ACTIVE);
    inq_pacer_mark_dirty(NULL);
    inq_pacer_note_rendered(NULL);
    inq_pacer_step_tick(NULL, 0u);
    CHECK(!inq_pacer_should_render(NULL));
    CHECK(inq_pacer_next_timeout_ms(NULL, 0u, UINT64_MAX) == 0);
    inq_pacer_init(&pacer, INQ_PACE_EVENT_ONLY, 0u);
    CHECK(pacer.tick_ns == 16666667u && !pacer.have_tick);
    CHECK(inq_pacer_should_render(&pacer));
    CHECK(inq_pacer_next_timeout_ms(&pacer, 0u, UINT64_MAX) == 0);
    inq_pacer_note_rendered(&pacer);
    CHECK(!inq_pacer_should_render(&pacer));
    CHECK(inq_pacer_next_timeout_ms(&pacer, 100u, UINT64_MAX) == -1);
    CHECK(inq_pacer_next_timeout_ms(&pacer, 100u, 100u) == 0);
    CHECK(inq_pacer_next_timeout_ms(&pacer, 101u, 100u) == 0);
    CHECK(inq_pacer_next_timeout_ms(&pacer, 100u, 101u) == 1);
    CHECK(inq_pacer_next_timeout_ms(&pacer, 100u, 1000101u) == 2);
    CHECK(inq_pacer_next_timeout_ms(&pacer, 0u, UINT64_MAX - 1u) == INT32_MAX);
    inq_pacer_mark_dirty(&pacer);
    CHECK(inq_pacer_should_render(&pacer));
    CHECK(inq_pacer_next_timeout_ms(&pacer, 0u, UINT64_MAX) == 0);

    const enum inq_pace_mode tick_modes[] = {INQ_PACE_ADAPTIVE, INQ_PACE_ACTIVE};
    for (size_t i = 0u; i < sizeof tick_modes / sizeof tick_modes[0]; ++i) {
        enum inq_pace_mode other = (tick_modes[i] == INQ_PACE_ADAPTIVE)
            ? INQ_PACE_ACTIVE : INQ_PACE_ADAPTIVE;
        inq_pacer_init(&pacer, INQ_PACE_EVENT_ONLY, 0u);
        inq_pacer_set_mode(&pacer, tick_modes[i]);
        CHECK(pacer.mode == tick_modes[i] && pacer.dirty && !pacer.have_tick);
        CHECK(inq_pacer_next_timeout_ms(&pacer, 100u, UINT64_MAX) == 0);
        inq_pacer_note_rendered(&pacer);
        CHECK(inq_pacer_next_timeout_ms(&pacer, 100u, UINT64_MAX) == 17);
        CHECK(pacer.have_tick && pacer.next_tick_ns == 16666767u);
        CHECK(inq_pacer_next_timeout_ms(&pacer, 101u, 1000101u) == 1);
        CHECK(inq_pacer_next_timeout_ms(&pacer, 101u, 20000101u) == 17);
        CHECK(inq_pacer_next_timeout_ms(&pacer, 16666767u, UINT64_MAX) == 0);
        inq_pacer_step_tick(&pacer, 50000000u);
        CHECK(pacer.next_tick_ns == 50000101u);
        CHECK(inq_pacer_next_timeout_ms(&pacer, 50000000u, UINT64_MAX) == 1);
        inq_pacer_step_tick(&pacer, 66666768u);
        CHECK(pacer.next_tick_ns == 83333435u);
        CHECK(inq_pacer_next_timeout_ms(&pacer, 66666768u, UINT64_MAX) == 17);
        inq_pacer_set_mode(&pacer, tick_modes[i]);
        CHECK(!pacer.dirty && pacer.have_tick && pacer.next_tick_ns == 83333435u);
        inq_pacer_set_mode(&pacer, other);
        CHECK(pacer.mode == other && pacer.dirty && pacer.have_tick &&
              pacer.next_tick_ns == 83333435u);
        inq_pacer_init(&pacer, tick_modes[i], 0u);
        inq_pacer_note_rendered(&pacer);
        inq_pacer_step_tick(&pacer, UINT64_MAX - 1u);
        CHECK(pacer.next_tick_ns == UINT64_MAX);
        CHECK(inq_pacer_next_timeout_ms(&pacer, UINT64_MAX - 1u, UINT64_MAX) == 1);
        CHECK(inq_pacer_next_timeout_ms(&pacer, UINT64_MAX, UINT64_MAX) == 0);
    }
    inq_pacer_set_mode(&pacer, INQ_PACE_EVENT_ONLY);
    inq_pacer_note_rendered(&pacer);
    CHECK(inq_pacer_next_timeout_ms(&pacer, UINT64_MAX, UINT64_MAX) == -1);

    bool quit = true;
    struct inq_event_wait_result event_wait = {true, true, true};
    CHECK(inq_platform_init(true));
    CHECK(inq_window_create("t", 800u, 600u, false) == NULL);
    CHECK(inq_window_create("t", UINT32_MAX, 600u, false) == NULL);
    CHECK(inq_window_create("t", 800u, UINT32_MAX, false) == NULL);
    CHECK(inq_window_pump_events(NULL, &quit) && !quit);
    CHECK(inq_window_wait_events(NULL, 0, NULL, NULL, &event_wait));
    CHECK(!event_wait.received_event && !event_wait.window_damaged &&
          !event_wait.quit_requested);
    uint64_t hl_t0 = inq_monotonic_ns();
    CHECK(inq_window_wait_events(NULL, 5, NULL, NULL, &event_wait));
    CHECK(inq_monotonic_ns() - hl_t0 >= UINT64_C(3000000));
    CHECK(!event_wait.received_event && !event_wait.window_damaged &&
          !event_wait.quit_requested);
    CHECK(!inq_window_wait_events(NULL, -1, NULL, NULL, &event_wait));
    inq_platform_shutdown();

    CHECK(setenv("SDL_VIDEODRIVER", "dummy", 1) == 0);
    CHECK(setenv("SDL_AUTO_UPDATE_JOYSTICKS", "0", 1) == 0);
    CHECK(setenv("SDL_AUTO_UPDATE_SENSORS", "0", 1) == 0);
    CHECK(setenv("SDL_JOYSTICK_HIDAPI", "0", 1) == 0);
    CHECK(inq_platform_init(false));
    CHECK(inq_window_create("bad", UINT32_MAX, 600u, false) == NULL);
    CHECK(inq_window_create("bad", 800u, UINT32_MAX, false) == NULL);
    struct inq_window *w1 = inq_window_create("w1", 800u, 600u, false);
    struct inq_window *w2 = inq_window_create("w2", 800u, 600u, false);
    CHECK(w1 != NULL && w2 != NULL);

    CHECK(inq_window_wait_events(w1, 0, NULL, NULL, &event_wait));
    CHECK(inq_window_wait_events(w2, 0, NULL, NULL, &event_wait));
    CHECK(!event_wait.quit_requested);
    CHECK(inq_window_pump_events(w1, &quit) && !quit);
    CHECK(inq_window_wait_events(w1, 1, NULL, NULL, &event_wait));
    CHECK(!event_wait.received_event && !event_wait.window_damaged &&
          !event_wait.quit_requested);

    uint32_t id1 = inq_window_id(w1), id2 = inq_window_id(w2);
    CHECK(id1 != 0u && id2 != 0u && id1 != id2);
    CHECK(inq_window_native_handle(w1) != NULL);

    SDL_Event ev = {0};
    ev.type = SDL_KEYDOWN;
    ev.key.windowID = id2;
    ev.key.keysym.sym = SDLK_a;
    Uint32 t_lo = SDL_GetTicks();
    for (int k = 0; k < 8; ++k) CHECK(SDL_PushEvent(&ev) == 1);
    Uint32 t_hi = SDL_GetTicks();
    SDL_Event fl_ev = {0};
    fl_ev.type = SDL_WINDOWEVENT;
    fl_ev.window.event = SDL_WINDOWEVENT_FOCUS_LOST;
    fl_ev.window.windowID = id2;
    CHECK(SDL_PushEvent(&fl_ev) == 1);
    SDL_Event ue = {0};
    ue.type = SDL_USEREVENT;
    ue.user.windowID = id2;
    ue.user.code = 42;
    CHECK(SDL_PushEvent(&ue) == 1);
    inq_sleep_ms(30u);
    Uint32 t_after_sleep = SDL_GetTicks();
    struct ev_tally ev_t1 = {0};
    CHECK(inq_window_wait_events(w1, 0, count_events_cb, &ev_t1, &event_wait));
    CHECK(event_wait.received_event && ev_t1.keydowns == 8u &&
          ev_t1.focus_lost == 1u && ev_t1.user_events == 1u &&
          ev_t1.last_ts >= t_lo && ev_t1.last_ts <= t_hi &&
          ev_t1.last_ts < t_after_sleep &&
          !event_wait.window_damaged && !event_wait.quit_requested);

    ev = (SDL_Event){0};
    ev.type = SDL_DROPFILE;
    ev.drop.windowID = id1;
    ev.drop.file = SDL_strdup("drop.txt");
    CHECK(ev.drop.file != NULL);
    CHECK(SDL_PushEvent(&ev) == 1);
    CHECK(inq_window_wait_events(w1, 0, NULL, NULL, &event_wait));
    CHECK(event_wait.received_event);

    ev = (SDL_Event){0};
    ev.type = SDL_DROPTEXT;
    ev.drop.windowID = id2;
    ev.drop.file = SDL_strdup("droptext");
    CHECK(ev.drop.file != NULL);
    CHECK(SDL_PushEvent(&ev) == 1);
    CHECK(inq_window_pump_events(w1, &quit) && !quit);

#if SDL_VERSION_ATLEAST(2, 0, 22)
    ev = (SDL_Event){0};
    ev.type = SDL_TEXTEDITING_EXT;
    ev.editExt.windowID = id2;
    ev.editExt.text = SDL_strdup("ime");
    CHECK(ev.editExt.text != NULL);
    CHECK(SDL_PushEvent(&ev) == 1);
    struct ev_tally tx1 = {0};
    CHECK(inq_window_wait_events(w1, 0, count_events_cb, &tx1, &event_wait));
    CHECK(event_wait.received_event && tx1.text_edits == 1u);
#endif

    if (SDL_GetTicks() < 25u) inq_sleep_ms(25u);
    uint64_t before_ns = inq_monotonic_ns();
    ev = (SDL_Event){0};
    ev.type = SDL_KEYDOWN;
    ev.common.timestamp = SDL_GetTicks() - 20u;
    uint64_t after_ns = inq_monotonic_ns();
    uint64_t ts1 = inq_platform_event_time_ns(&ev, after_ns);
    inq_sleep_ms(10u);
    uint64_t ts2 = inq_platform_event_time_ns(&ev, inq_monotonic_ns());
    uint64_t lo_ns = (before_ns > UINT64_C(60000000)) ? (before_ns - UINT64_C(60000000)) : 0u;
    CHECK(ts1 >= lo_ns && ts1 <= after_ns);
    CHECK(ts1 == ts2);
    uint64_t delta26_ms = UINT64_C(26) * UINT64_C(86400) * UINT64_C(1000);
    uint64_t before26_ns = inq_monotonic_ns();
    ev.common.timestamp = (Uint32)(SDL_GetTicks() + (Uint32)delta26_ms);
    uint64_t after26_ns = inq_monotonic_ns();
    uint64_t future_lo_ns = before26_ns + delta26_ms * UINT64_C(1000000) - UINT64_C(100000000);
    uint64_t future_now_ns = after26_ns + delta26_ms * UINT64_C(1000000) + UINT64_C(100000000);
    uint64_t ts26 = inq_platform_event_time_ns(&ev, future_now_ns);
    CHECK(ts26 >= future_lo_ns && ts26 <= future_now_ns);

    uint64_t before_wrap_ns = inq_monotonic_ns();
    Uint32 cur_ticks = SDL_GetTicks();
    uint64_t after_wrap_ns = inq_monotonic_ns();
    uint64_t to_zero_ms = UINT64_C(0x100000000) - (uint64_t)cur_ticks;
    uint64_t wrap_now_ns = after_wrap_ns + (to_zero_ms + 200u) * UINT64_C(1000000);
    ev.common.timestamp = 0u;
    uint64_t ts_zero = inq_platform_event_time_ns(&ev, wrap_now_ns);
    uint64_t zero_lo_ns = before_wrap_ns + to_zero_ms * UINT64_C(1000000) - UINT64_C(100000000);
    uint64_t zero_hi_ns = after_wrap_ns + to_zero_ms * UINT64_C(1000000) + UINT64_C(100000000);
    CHECK(ts_zero >= zero_lo_ns && ts_zero <= zero_hi_ns && ts_zero < wrap_now_ns);

    ev = (SDL_Event){0};
    ev.type = SDL_WINDOWEVENT;
    ev.window.event = SDL_WINDOWEVENT_EXPOSED;
    ev.window.windowID = id2;
    CHECK(SDL_PushEvent(&ev) == 1);
    CHECK(inq_window_wait_events(w1, 0, NULL, NULL, &event_wait));
    CHECK(event_wait.received_event && !event_wait.window_damaged);
    CHECK(inq_window_wait_events(w2, -1, NULL, NULL, &event_wait) &&
          event_wait.window_damaged);

    ev.window.windowID = id1;
    CHECK(SDL_PushEvent(&ev) == 1);
    CHECK(inq_window_pump_events(w1, &quit) && !quit);
    CHECK(inq_window_wait_events(w1, -1, NULL, NULL, &event_wait) &&
          event_wait.window_damaged);

    ev.window.windowID = UINT32_MAX;
    CHECK(SDL_PushEvent(&ev) == 1);
    CHECK(inq_window_wait_events(NULL, 0, NULL, NULL, &event_wait));
    CHECK(event_wait.received_event && !event_wait.window_damaged);

    SDL_Event pe = {0};
    pe.type = SDL_CONTROLLERBUTTONDOWN;
    pe.cbutton.which = 0x7fff0001;
    pe.cbutton.button = SDL_CONTROLLER_BUTTON_A;
    CHECK(SDL_PushEvent(&pe) == 1);
    pe.type = SDL_CONTROLLERBUTTONUP;
    CHECK(SDL_PushEvent(&pe) == 1);
    pe = (SDL_Event){0};
    pe.type = SDL_CONTROLLERDEVICEREMOVED;
    pe.cdevice.which = 0x7fff0001;
    CHECK(SDL_PushEvent(&pe) == 1);
    struct ev_tally p1 = {0};
    CHECK(inq_window_wait_events(w1, 0, count_events_cb, &p1, &event_wait));
    CHECK(event_wait.received_event && p1.pad_events == 3u);

    ev = (SDL_Event){0};
    ev.type = SDL_KEYDOWN;
    ev.key.windowID = id2;
    ev.key.keysym.sym = SDLK_b;
    CHECK(SDL_PushEvent(&ev) == 1);
    CHECK(inq_window_wait_events(w2, 0, destroy_win_cb, &w2, &event_wait));
    CHECK(w2 == NULL && event_wait.quit_requested);

    ev = (SDL_Event){0};
    ev.type = SDL_WINDOWEVENT;
    ev.window.event = SDL_WINDOWEVENT_CLOSE;
    ev.window.windowID = id1;
    CHECK(SDL_PushEvent(&ev) == 1);
    CHECK(inq_window_wait_events(w1, 0, NULL, NULL, &event_wait));
    CHECK(event_wait.quit_requested);
    CHECK(inq_window_wait_events(w1, -1, NULL, NULL, &event_wait) &&
          event_wait.quit_requested);

    struct inq_window *w4 = inq_window_create("w4", 640u, 480u, false);
    CHECK(w4 != NULL);
    uint32_t id4 = inq_window_id(w4);
    bool shut_cb_ran = false;
    ev = (SDL_Event){0};
    ev.type = SDL_KEYDOWN;
    ev.key.windowID = id4;
    ev.key.keysym.sym = SDLK_q;
    CHECK(SDL_PushEvent(&ev) == 1);
    CHECK(inq_window_wait_events(w4, 0, shutdown_platform_cb, &shut_cb_ran, &event_wait));
    CHECK(shut_cb_ran && event_wait.quit_requested);
    CHECK(inq_window_id(w4) == 0u && inq_window_native_handle(w4) == NULL);
    CHECK(!inq_window_wait_events(w4, 0, NULL, NULL, &event_wait));
    inq_window_destroy(w4);

    inq_platform_shutdown();
    /* inq_platform_shutdown() tears down SDL handles without freeing caller-owned struct inq_window handles. */
    CHECK(inq_window_id(w1) == 0u && inq_window_native_handle(w1) == NULL);
    CHECK(!inq_window_pump_events(w1, &quit));
    CHECK(!inq_window_wait_events(w1, 0, NULL, NULL, &event_wait));
    inq_window_destroy(w1);
    inq_window_destroy(w2);

    CHECK(inq_platform_init(false));
    ev = (SDL_Event){0};
    ev.type = SDL_USEREVENT;
    ev.user.code = 77;
    CHECK(SDL_PushEvent(&ev) == 1);
    struct reinit_ctx rctx = {0};
    CHECK(inq_window_wait_events(NULL, 0, reinit_platform_cb, &rctx, &event_wait));
    CHECK(rctx.ran && rctx.reinit_ok && rctx.pushed_next && event_wait.quit_requested);
    struct ev_tally post_reinit = {0};
    CHECK(inq_window_wait_events(NULL, 0, count_events_cb, &post_reinit, &event_wait));
    CHECK(event_wait.received_event && !event_wait.quit_requested && post_reinit.user_events == 1u);
    inq_platform_shutdown();
    return 0;
}
