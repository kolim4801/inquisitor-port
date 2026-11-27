/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

    bool quit = true;
    CHECK(inq_platform_init(true));
    CHECK(inq_window_create("t", 800u, 600u, false) == NULL);
    CHECK(inq_window_create("t", UINT32_MAX, 600u, false) == NULL);
    CHECK(inq_window_create("t", 800u, UINT32_MAX, false) == NULL);
    CHECK(inq_window_pump_events(NULL, &quit) && !quit);
    inq_platform_shutdown();

    if (setenv("SDL_VIDEODRIVER", "dummy", 0) == 0 && inq_platform_init(false)) {
        CHECK(inq_window_create("bad", UINT32_MAX, 600u, false) == NULL);
        CHECK(inq_window_create("bad", 800u, UINT32_MAX, false) == NULL);
        struct inq_window *w1 = inq_window_create("w1", 800u, 600u, false);
        struct inq_window *w2 = inq_window_create("w2", 800u, 600u, false);
        if (w1 && w2) {
            CHECK(inq_window_pump_events(w1, &quit) && !quit);
        }
        inq_platform_shutdown();
        if (w1) {
            CHECK(!inq_window_pump_events(w1, &quit));
        }
        inq_window_destroy(w1);
        inq_window_destroy(w2);
    }
    return 0;
}
