/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/core.h"
#include "core/lru.h"
#include "platform/platform.h"
#include "render/render.h"
#include "sim/sim.h"
#include "text/text.h"

#define CHECK(cond)                                             \
    do {                                                        \
        if (!(cond)) {                                          \
            fprintf(stderr, "%s:%d: check failed: %s\n",        \
                    __FILE__, __LINE__, #cond);                 \
            return 1;                                           \
        }                                                       \
    } while (0)

struct reentrant_ctx {
    struct inq_lru_cache *cache;
    bool rejected_all;
};

static void reentrant_fill_cb(uint8_t *dst, size_t len, void *vctx)
{
    struct reentrant_ctx *r = (struct reentrant_ctx *)vctx;
    uint8_t dummy = 1u;
    size_t out_len = 0u;
    inq_lru_clear(r->cache);
    bool r_remove = inq_lru_remove(r->cache, 1u);
    bool r_put = inq_lru_put(r->cache, 2u, &dummy, 1u, 0u);
    const void *r_get = inq_lru_get(r->cache, 1u, &out_len, NULL);
    r->rejected_all = (!r_remove && !r_put && r_get == NULL);
    memset(dst, 0xAB, len);
}

static void self_destroy_fill_cb(uint8_t *dst, size_t len, void *vctx)
{
    struct inq_lru_cache *victim = (struct inq_lru_cache *)vctx;
    inq_lru_destroy(victim);
    memset(dst, 0xCD, len);
}

static void zero_len_fill_cb(uint8_t *dst, size_t len, void *vctx)
{
    bool *called = (bool *)vctx;
    *called = (dst != NULL && len == 0u);
}

static const uint8_t g_cz_sample[] = {
    'P', 0xF8u, 0xEDu, 'l', 'i', 0x9Au, ' ', 0x9Eu, 'l', 'u',
    0x9Du, 'o', 'u', 0xE8u, 'k', 0xFDu, ' ', 'k', 0xF9u, 0xF2u
};

static void warmup_fill_cb(uint8_t *dst, size_t len, void *vctx)
{
    uint8_t tag = *(const uint8_t *)vctx;
    memset(dst, tag, len);
}

static int run_frame_workload(struct inq_lru_cache *sc, struct inq_text_cache *tc,
                              bool enforce_budgets)
{
    /* Fault in full 64 MiB sprite and 8 MiB text arenas with zero temp heap allocations */
    for (uint64_t i = 0u; i < 260u; ++i) {
        uint8_t tag = (uint8_t)(1u + (i % 127u));
        CHECK(inq_lru_put_fill(sc, UINT64_C(20000) + i, 256u * 1024u,
                               (uint32_t)i, warmup_fill_cb, &tag));
    }
    uint8_t stack_page[4096];
    memset(stack_page, 'M', sizeof stack_page);
    for (uint64_t i = 0u; i < 2100u; ++i) {
        stack_page[0] = (uint8_t)('A' + (i % 26u));
        stack_page[sizeof stack_page - 1u] = (uint8_t)('0' + (i % 10u));
        CHECK(inq_text_cache_put_cp(tc, UINT64_C(20000) + i, INQ_CP_1252,
                                    stack_page, sizeof stack_page));
    }

    const uint32_t spr_w = 32u, spr_h = 48u;
    const size_t spr_bytes = (size_t)spr_w * (size_t)spr_h * 4u;
    uint8_t *spr_src = malloc(spr_bytes);
    CHECK(spr_src != NULL);
    for (size_t p = 0u; p < spr_bytes; p += 4u) {
        spr_src[p + 0u] = 180u;
        spr_src[p + 1u] = 90u;
        spr_src[p + 2u] = 60u;
        spr_src[p + 3u] = 255u;
    }
    for (uint32_t a = 0u; a < INQ_SIM_ACTOR_COUNT; ++a) {
        spr_src[0] = (uint8_t)(80u + a * 16u);
        CHECK(inq_lru_put(sc, 5000u + a, spr_src, spr_bytes, a));
    }
    for (uint32_t k = 0u; k < 4u; ++k) {
        CHECK(inq_text_cache_put_cp(tc, 5000u + k, INQ_CP_1250,
                                    g_cz_sample, sizeof g_cz_sample));
    }

    struct inq_sim_state sim;
    inq_sim_init(&sim, 42u);
    struct inq_sw_fb fb;
    CHECK(inq_sw_fb_create(&fb, INQ_RENDER_DEFAULT_W, INQ_RENDER_DEFAULT_H));
    struct inq_scene *scn = calloc(1u, sizeof *scn);
    CHECK(scn != NULL);
    uint64_t frame_ns[100];
    uint64_t loop_t0 = inq_monotonic_ns();
    for (size_t f = 0u; f < 100u; ++f) {
        uint64_t t0 = inq_monotonic_ns();
        inq_sim_step(&sim);
        uint32_t rot_a = (uint32_t)(f % INQ_SIM_ACTOR_COUNT);
        spr_src[0] = (uint8_t)(80u + rot_a * 16u);
        CHECK(inq_lru_put(sc, 5000u + rot_a, spr_src, spr_bytes, (uint32_t)f));
        CHECK(inq_text_cache_put_cp(tc, 5000u + (f & 3u), INQ_CP_1250,
                                    g_cz_sample, sizeof g_cz_sample));

        size_t hud_len = 0u;
        const char *hud_txt = inq_text_cache_get(tc, 5000u + (f & 3u), &hud_len);
        CHECK(hud_txt != NULL && hud_len > 0u);

        inq_scene_clear(scn, (struct inq_rgba8){ 16u, 18u, 24u, 255u });
        uint32_t hud_w = (uint32_t)(hud_len * 4u);
        if (hud_w > 400u) hud_w = 400u;
        CHECK(inq_scene_push_rect(scn, 2u, 10, (struct inq_rect_i32){ 12, 12, hud_w, 16u },
                                  (struct inq_rgba8){ 40u, 48u, 72u, 255u }));
        for (uint32_t a = 0u; a < INQ_SIM_ACTOR_COUNT; ++a) {
            size_t got_spr_len = 0u;
            const uint8_t *sp = inq_lru_get(sc, 5000u + a, &got_spr_len, NULL);
            CHECK(sp != NULL && got_spr_len == spr_bytes);
            int32_t sx = (int32_t)(((sim.actors[a].pos_x / INT64_C(65536)) % 700 + 700) % 700);
            int32_t sy = (int32_t)(((sim.actors[a].pos_y / INT64_C(65536)) % 500 + 500) % 500);
            struct inq_surface_view sv = { sp, spr_w, spr_h, spr_w * 4u, 0u };
            CHECK(inq_scene_push_sprite(scn, 1u, sy, sv,
                                        (struct inq_rect_i32){ 0, 0, spr_w, spr_h },
                                        (struct inq_rect_i32){ sx, sy, spr_w, spr_h },
                                        (struct inq_rgba8){ 255u, 255u, 255u, 255u }, false));
        }
        CHECK(inq_sw_fb_render_scene(&fb, scn));
        uint64_t t1 = inq_monotonic_ns();
        CHECK(t1 >= t0);
        frame_ns[f] = t1 - t0;
    }
    uint64_t loop_t1 = inq_monotonic_ns();
    CHECK(loop_t1 > loop_t0);
    free(spr_src);

    struct inq_lru_stats sstats;
    struct inq_lru_stats tstats;
    inq_lru_get_stats(sc, &sstats);
    inq_text_cache_stats(tc, &tstats);
    CHECK(sstats.used_bytes >= (INQ_SPRITE_CACHE_MAX_BYTES * 7u) / 8u);
    CHECK(sstats.used_bytes <= INQ_SPRITE_CACHE_MAX_BYTES && sstats.peak_bytes <= INQ_SPRITE_CACHE_MAX_BYTES);
    CHECK(tstats.used_bytes >= (INQ_TEXT_CACHE_MAX_BYTES * 7u) / 8u);
    CHECK(tstats.used_bytes <= INQ_TEXT_CACHE_MAX_BYTES && tstats.peak_bytes <= INQ_TEXT_CACHE_MAX_BYTES);

    struct inq_frame_stats fs;
    CHECK(inq_frame_stats_compute(frame_ns, 100u, &fs));
    CHECK(fs.p50_ns <= fs.p95_ns && fs.p95_ns <= fs.p99_ns && fs.p99_ns <= fs.max_ns);

    uint64_t rss = 0u, peak_rss = 0u;
    bool has_rss = inq_platform_rss_bytes(&rss, &peak_rss);
    if (has_rss) {
        CHECK(rss > 0u && peak_rss >= rss);
    } else {
        fprintf(stderr, "NOTE: /proc/self/status unavailable; skipping RSS check\n");
    }

    if (enforce_budgets) {
        CHECK(fs.p95_ns > 0u && fs.p95_ns <= UINT64_C(40000000));
        CHECK(fs.p99_ns > 0u && fs.p99_ns <= UINT64_C(66700000));
        CHECK(has_rss && peak_rss <= UINT64_C(256) * UINT64_C(1024) * UINT64_C(1024));
    }

    printf("BUDGETS rss=%llu peak_rss=%llu sprite_peak=%zu text_peak=%zu p95_ns=%llu p99_ns=%llu\n",
           (unsigned long long)rss, (unsigned long long)peak_rss,
           sstats.peak_bytes, tstats.peak_bytes,
           (unsigned long long)fs.p95_ns, (unsigned long long)fs.p99_ns);

    free(scn);
    inq_sw_fb_destroy(&fb);
    return 0;
}

int main(int argc, char **argv)
{
    bool enforce_budgets = false;
    if (argc == 2 && strcmp(argv[1], "--enforce-budgets") == 0) {
        enforce_budgets = true;
    } else if (argc != 1) {
        fprintf(stderr, "usage: %s [--enforce-budgets]\n", argc > 0 ? argv[0] : "test_budgets");
        return 2;
    }

    CHECK(strcmp(inq_text_name(), "text") == 0);
    CHECK(inq_text_api_version() == 1u);

    if (enforce_budgets) {
        struct inq_lru_cache *sc = inq_lru_create(INQ_SPRITE_CACHE_MAX_BYTES, 512u);
        struct inq_text_cache *tc = inq_text_cache_create(INQ_TEXT_CACHE_MAX_BYTES);
        CHECK(sc != NULL && tc != NULL);
        int rc = run_frame_workload(sc, tc, true);
        inq_text_cache_destroy(tc);
        inq_lru_destroy(sc);
        return rc;
    }

    /* 1. 64 MiB Sprite/Tile LRU Cache stress test */
    struct inq_lru_cache *sc = inq_lru_create(INQ_SPRITE_CACHE_MAX_BYTES, 512u);
    CHECK(sc != NULL);

    uint8_t tiny[16] = { 1, 2, 3, 4 };
    CHECK(inq_lru_put(sc, 1u, tiny, sizeof tiny, 7u));
    CHECK(!inq_lru_put(sc, 2u, tiny, INQ_SPRITE_CACHE_MAX_BYTES + 1u, 0u));

    struct inq_lru_stats sstats;
    inq_lru_get_stats(sc, &sstats);
    CHECK(sstats.evictions == 0u && sstats.entry_count == 1u);

    size_t out_len = 0u;
    uint32_t out_meta = 0u;
    const uint8_t *got = inq_lru_get(sc, 1u, &out_len, &out_meta);
    CHECK(got != NULL && out_len == sizeof tiny && out_meta == 7u);
    CHECK(inq_lru_put(sc, 1u, tiny, 0u, 9u));
    got = inq_lru_get(sc, 1u, &out_len, &out_meta);
    CHECK(got != NULL && out_len == 0u && out_meta == 9u);

    const size_t tile_sz = 256u * 1024u;
    uint8_t *tile = malloc(tile_sz);
    CHECK(tile != NULL);
    memset(tile, 0x5Au, tile_sz);
    CHECK(inq_lru_put(sc, 1u, tile, tile_sz, 11u));
    inq_lru_get_stats(sc, &sstats);
    size_t big_used = sstats.used_bytes;
    CHECK(inq_lru_put(sc, 1u, tiny, 8u, 12u));
    inq_lru_get_stats(sc, &sstats);
    CHECK(sstats.used_bytes < big_used);

    struct reentrant_ctx rctx = { sc, false };
    CHECK(inq_lru_put_fill(sc, 777u, 16u, 3u, reentrant_fill_cb, &rctx));
    CHECK(rctx.rejected_all);
    got = inq_lru_get(sc, 777u, &out_len, &out_meta);
    CHECK(got != NULL && out_len == 16u && got[0] == 0xABu);

    bool zero_cb_ran = false;
    CHECK(inq_lru_put_fill(sc, 778u, 0u, 5u, zero_len_fill_cb, &zero_cb_ran));
    CHECK(zero_cb_ran);

    struct inq_lru_cache *victim = inq_lru_create(512u, 8u);
    CHECK(victim != NULL);
    CHECK(!inq_lru_put_fill(victim, 1u, 16u, 1u, self_destroy_fill_cb, victim));

    for (uint64_t i = 0u; i < 400u; ++i) {
        tile[0] = (uint8_t)(i & 0xFFu);
        CHECK(inq_lru_put(sc, 1000u + i, tile, tile_sz, (uint32_t)i));
    }
    inq_lru_get_stats(sc, &sstats);
    CHECK(sstats.used_bytes <= INQ_SPRITE_CACHE_MAX_BYTES);
    CHECK(sstats.peak_bytes <= INQ_SPRITE_CACHE_MAX_BYTES);
    CHECK(sstats.evictions > 0u);
    CHECK(inq_lru_get(sc, 1399u, &out_len, &out_meta) != NULL && out_len == tile_sz);
    CHECK(inq_lru_get(sc, 1000u, &out_len, &out_meta) == NULL);
    free(tile);

    /* 2. CP1250/CP1252 UTF-8 conversion and <= 8 MiB Text Cache stress test */
    CHECK(inq_lang_codepage(INQ_LANG_EN) == INQ_CP_1252);
    CHECK(inq_lang_codepage(INQ_LANG_FR) == INQ_CP_1252);
    CHECK(inq_lang_codepage(INQ_LANG_ES) == INQ_CP_1252);
    CHECK(inq_lang_codepage(INQ_LANG_CZ) == INQ_CP_1250);

    static const uint8_t cz_raw[] = {
        'P', 0xF8u, 0xEDu, 'l', 'i', 0x9Au, ' ', 0x9Eu, 'l', 'u',
        0x9Du, 'o', 'u', 0xE8u, 'k', 0xFDu, ' ', 'k', 0xF9u, 0xF2u
    };
    static const uint8_t cz_expected_utf8[] = {
        'P', 0xC5u, 0x99u, 0xC3u, 0xADu, 'l', 'i', 0xC5u, 0xA1u, ' ',
        0xC5u, 0xBEu, 'l', 'u', 0xC5u, 0xA5u, 'o', 'u', 0xC4u, 0x8Du,
        'k', 0xC3u, 0xBDu, ' ', 'k', 0xC5u, 0xAFu, 0xC5u, 0x88u, 0x00u
    };
    char ubuf[128];
    size_t ulen = 0u;
    CHECK(inq_text_cp_to_utf8(INQ_CP_1250, cz_raw, sizeof cz_raw, ubuf, sizeof ubuf, &ulen));
    CHECK(ulen == sizeof(cz_expected_utf8) - 1u);
    CHECK(memcmp(ubuf, cz_expected_utf8, sizeof cz_expected_utf8) == 0);
    CHECK(!inq_text_cp_to_utf8(INQ_CP_1250, cz_raw, sizeof cz_raw, ubuf, 5u, &ulen));
    CHECK(ulen == sizeof(cz_expected_utf8) - 1u);

    static const uint8_t esfr_raw[] = {
        0xA1u, 'E', 's', 'p', 'a', 0xF1u, 'o', 'l', ' ', '&', ' ',
        'F', 'r', 'a', 'n', 0xE7u, 'a', 'i', 's', ' ', 0x9Cu, 'u', 'f', '!'
    };
    static const uint8_t esfr_expected_utf8[] = {
        0xC2u, 0xA1u, 'E', 's', 'p', 'a', 0xC3u, 0xB1u, 'o', 'l', ' ', '&', ' ',
        'F', 'r', 'a', 'n', 0xC3u, 0xA7u, 'a', 'i', 's', ' ', 0xC5u, 0x93u, 'u', 'f', '!', 0x00u
    };
    CHECK(inq_text_cp_to_utf8(INQ_CP_1252, esfr_raw, sizeof esfr_raw, ubuf, sizeof ubuf, &ulen));
    CHECK(ulen == sizeof(esfr_expected_utf8) - 1u);
    CHECK(memcmp(ubuf, esfr_expected_utf8, sizeof esfr_expected_utf8) == 0);

    static const uint8_t undef_raw[1] = { 0x81u };
    CHECK(inq_text_cp_to_utf8(INQ_CP_1250, undef_raw, 1u, ubuf, sizeof ubuf, &ulen));
    CHECK(ulen == 3u && (uint8_t)ubuf[0] == 0xEFu && (uint8_t)ubuf[1] == 0xBFu && (uint8_t)ubuf[2] == 0xBDu);

    /* Invalid input zeroes *out_len and preserves dst */
    ulen = 777u;
    ubuf[0] = 'X';
    CHECK(!inq_text_cp_to_utf8((enum inq_codepage)99, cz_raw, sizeof cz_raw, ubuf, sizeof ubuf, &ulen));
    CHECK(ulen == 0u && ubuf[0] == 'X');

    /* Overlapping in-place UTF-8 expansion: short cap preserves input so retry succeeds */
    char overlap[64];
    memcpy(overlap, cz_raw, sizeof cz_raw);
    CHECK(!inq_text_cp_to_utf8(INQ_CP_1250, (const uint8_t *)overlap, sizeof cz_raw,
                               overlap, 10u, &ulen));
    CHECK(ulen == sizeof(cz_expected_utf8) - 1u && (uint8_t)overlap[0] == cz_raw[0]);
    CHECK(inq_text_cp_to_utf8(INQ_CP_1250, (const uint8_t *)overlap, sizeof cz_raw,
                              overlap, sizeof overlap, &ulen));
    CHECK(ulen == sizeof(cz_expected_utf8) - 1u);
    CHECK(memcmp(overlap, cz_expected_utf8, sizeof cz_expected_utf8) == 0);

    /* Tiny cache below base+node overhead returns NULL; zero-length entries stay bounded */
    CHECK(inq_lru_create(32u, 64u) == NULL);
    struct inq_lru_cache *zcache = inq_lru_create(256u, 64u);
    CHECK(zcache != NULL);
    for (uint64_t i = 0u; i < 64u; ++i) {
        CHECK(inq_lru_put(zcache, i, "", 0u, 0u));
    }
    struct inq_lru_stats zstats;
    inq_lru_get_stats(zcache, &zstats);
    CHECK(zstats.evictions > 0u && zstats.entry_count < 64u);
    inq_lru_destroy(zcache);

    /* Two 88-byte payloads fill the arena after metadata and block overhead. */
    struct inq_lru_cache *p = inq_lru_create(512u, 8u);
    CHECK(p != NULL);
    const uint8_t pin_data1[88] = { 0x11u };
    const uint8_t pin_data2[88] = { 0x22u };
    struct inq_lru_stats pin_stats;
    inq_lru_begin_pin(p);
    CHECK(inq_lru_put(p, 1u, pin_data1, sizeof pin_data1, 0u));
    CHECK(inq_lru_put(p, 2u, pin_data2, sizeof pin_data2, 0u));
    const void *p1 = inq_lru_get(p, 1u, NULL, NULL);
    const void *p2 = inq_lru_get(p, 2u, NULL, NULL);
    CHECK(p1 != NULL && p2 != NULL);
    CHECK(!inq_lru_put(p, 1u, pin_data2, sizeof pin_data2, 0u));
    CHECK(!inq_lru_put(p, 3u, pin_data1, sizeof pin_data1, 0u));
    inq_lru_get_stats(p, &pin_stats);
    CHECK(pin_stats.evictions == 0u);
    CHECK(memcmp(p1, pin_data1, sizeof pin_data1) == 0);
    CHECK(memcmp(p2, pin_data2, sizeof pin_data2) == 0);

    inq_lru_end_pin(p);
    CHECK(inq_lru_put(p, 3u, pin_data1, sizeof pin_data1, 0u));
    CHECK(inq_lru_get(p, 1u, NULL, NULL) == NULL);

    inq_lru_begin_pin(p);
    CHECK(inq_lru_get(p, 3u, NULL, NULL) != NULL);
    CHECK(inq_lru_put(p, 4u, pin_data2, sizeof pin_data2, 0u));
    CHECK(inq_lru_get(p, 2u, NULL, NULL) == NULL);
    CHECK(inq_lru_get(p, 3u, NULL, NULL) != NULL);
    inq_lru_get_stats(p, &pin_stats);
    CHECK(pin_stats.evictions == 2u);
    inq_lru_destroy(p);

    struct inq_lru_cache *frag = inq_lru_create(1024u, 8u);
    CHECK(frag != NULL);
    uint8_t frag_a[200];
    uint8_t frag_p[200];
    uint8_t frag_b[200];
    uint8_t frag_big[420];
    memset(frag_a, 0xA1u, sizeof frag_a);
    memset(frag_p, 0xB2u, sizeof frag_p);
    memset(frag_b, 0xC3u, sizeof frag_b);
    memset(frag_big, 0xD4u, sizeof frag_big);
    CHECK(inq_lru_put(frag, 1u, frag_a, sizeof frag_a, 0u));
    CHECK(inq_lru_put(frag, 2u, frag_p, sizeof frag_p, 0u));
    CHECK(inq_lru_put(frag, 3u, frag_b, sizeof frag_b, 0u));

    inq_lru_begin_pin(frag);
    CHECK(inq_lru_get(frag, 2u, NULL, NULL) != NULL);
    CHECK(!inq_lru_put(frag, 4u, frag_big, sizeof frag_big, 0u));
    inq_lru_get_stats(frag, &pin_stats);
    CHECK(pin_stats.evictions == 0u && pin_stats.entry_count == 3u);
    CHECK(!inq_lru_put(frag, 1u, frag_big, sizeof frag_big, 0u));
    inq_lru_get_stats(frag, &pin_stats);
    CHECK(pin_stats.evictions == 0u && pin_stats.entry_count == 3u);
    inq_lru_end_pin(frag);

    got = inq_lru_get(frag, 1u, &out_len, NULL);
    CHECK(got != NULL && out_len == sizeof frag_a && memcmp(got, frag_a, sizeof frag_a) == 0);
    got = inq_lru_get(frag, 2u, &out_len, NULL);
    CHECK(got != NULL && out_len == sizeof frag_p && memcmp(got, frag_p, sizeof frag_p) == 0);
    got = inq_lru_get(frag, 3u, &out_len, NULL);
    CHECK(got != NULL && out_len == sizeof frag_b && memcmp(got, frag_b, sizeof frag_b) == 0);
    CHECK(inq_lru_put(frag, 4u, frag_big, sizeof frag_big, 0u));
    got = inq_lru_get(frag, 4u, &out_len, NULL);
    CHECK(got != NULL && out_len == sizeof frag_big && memcmp(got, frag_big, sizeof frag_big) == 0);
    inq_lru_destroy(frag);

    struct inq_lru_cache *pk = inq_lru_create(512u, 8u);
    CHECK(pk != NULL);
    CHECK(inq_lru_put(pk, 1u, pin_data1, sizeof pin_data1, 0u));
    CHECK(inq_lru_put(pk, 2u, pin_data2, sizeof pin_data2, 0u));
    struct inq_lru_stats before;
    inq_lru_begin_pin(pk);
    CHECK(inq_lru_get(pk, 2u, NULL, NULL) != NULL);
    inq_lru_get_stats(pk, &before);
    const void *pk1 = inq_lru_peek(pk, 1u, &out_len, &out_meta);
    CHECK(pk1 != NULL && out_len == sizeof pin_data1 &&
          memcmp(pk1, pin_data1, sizeof pin_data1) == 0);
    CHECK(inq_lru_peek(pk, 999u, &out_len, &out_meta) == NULL);
    inq_lru_get_stats(pk, &pin_stats);
    CHECK(pin_stats.hits == before.hits && pin_stats.misses == before.misses);
    CHECK(inq_lru_put(pk, 3u, pin_data1, sizeof pin_data1, 0u));
    CHECK(inq_lru_peek(pk, 1u, NULL, NULL) == NULL);
    CHECK(inq_lru_peek(pk, 2u, NULL, NULL) != NULL);
    inq_lru_end_pin(pk);
    inq_lru_destroy(pk);

    /* Ensure text cache clamps requested limit to 8 MiB */
    struct inq_text_cache *tc = inq_text_cache_create(32u * 1024u * 1024u);
    CHECK(tc != NULL);
    struct inq_lru_stats tstats;
    inq_text_cache_stats(tc, &tstats);
    CHECK(tstats.max_bytes == INQ_TEXT_CACHE_MAX_BYTES);

    const size_t page_sz = 64u * 1024u;
    uint8_t *page = malloc(page_sz);
    CHECK(page != NULL);
    memset(page, 'A', page_sz);
    for (uint64_t i = 0u; i < 200u; ++i) {
        page[0] = (uint8_t)('a' + (i % 26u));
        CHECK(inq_text_cache_put_cp(tc, i, INQ_CP_1252, page, page_sz));
    }
    inq_text_cache_stats(tc, &tstats);
    CHECK(tstats.used_bytes <= INQ_TEXT_CACHE_MAX_BYTES);
    CHECK(tstats.peak_bytes <= INQ_TEXT_CACHE_MAX_BYTES);
    CHECK(tstats.evictions > 0u);
    size_t tlen = 0u;
    const char *got_txt = inq_text_cache_get(tc, 199u, &tlen);
    CHECK(got_txt != NULL && tlen == page_sz && got_txt[tlen] == '\0');
    CHECK(inq_text_cache_get(tc, 0u, &tlen) == NULL);
    free(page);

    const size_t big_txt_sz = 7u * 1024u * 1024u;
    uint8_t *big_page = malloc(big_txt_sz);
    CHECK(big_page != NULL);
    memset(big_page, 'Z', big_txt_sz);
    CHECK(inq_text_cache_put_cp(tc, 999u, INQ_CP_1252, big_page, big_txt_sz));
    free(big_page);
    inq_text_cache_stats(tc, &tstats);
    CHECK(tstats.max_bytes == INQ_TEXT_CACHE_MAX_BYTES);
    CHECK(tstats.used_bytes <= INQ_TEXT_CACHE_MAX_BYTES);
    CHECK(tstats.peak_bytes <= INQ_TEXT_CACHE_MAX_BYTES);
    got_txt = inq_text_cache_get(tc, 999u, &tlen);
    CHECK(got_txt != NULL && tlen == big_txt_sz &&
          got_txt[0] == 'Z' && got_txt[big_txt_sz - 1u] == 'Z' && got_txt[tlen] == '\0');

    /* 3. Frame percentile statistics & overflow-free mean */
    static const uint64_t ref_samples[10] = {
        900u, 100u, 500u, 200u, 1000u, 300u, 700u, 400u, 800u, 600u
    };
    struct inq_frame_stats fs;
    CHECK(inq_frame_stats_compute(ref_samples, 10u, &fs));
    CHECK(fs.p50_ns == 500u && fs.p95_ns == 1000u && fs.p99_ns == 1000u && fs.max_ns == 1000u && fs.mean_ns == 550u);
    static const uint64_t huge_samples[2] = { UINT64_MAX - 10u, UINT64_MAX - 2u };
    CHECK(inq_frame_stats_compute(huge_samples, 2u, &fs));
    CHECK(fs.mean_ns == UINT64_MAX - 6u);

    fs.p50_ns = 12345u;
    CHECK(inq_frame_stats_compute(&fs.p50_ns, 1u, &fs));
    CHECK(fs.p50_ns == 12345u && fs.max_ns == 12345u && fs.mean_ns == 12345u && fs.count == 1u);

    /* 4. 100-frame 800x600 sim + sprite/text cache + software render + Linux RSS check */
    int rc = run_frame_workload(sc, tc, false);
    inq_text_cache_destroy(tc);
    inq_lru_destroy(sc);
    return rc;
}
