/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "core/core.h"
#include "fmt/fmt_img.h"
#include "render/render.h"
#include "vfs/vfs.h"

#define CHECK(cond)                                             \
    do {                                                        \
        if (!(cond)) {                                          \
            fprintf(stderr, "%s:%d: check failed: %s\n",        \
                    __FILE__, __LINE__, #cond);                 \
            return 1;                                           \
        }                                                       \
    } while (0)

static void put_u16_le(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put_u32_le(uint8_t *p, uint32_t v)
{
    put_u16_le(p, (uint16_t)v);
    put_u16_le(p + 2u, (uint16_t)(v >> 16));
}

static bool write_synth_drpk(const char *path)
{
    uint8_t tga[18u + 4u * 4u * 2u] = { 0 };
    tga[2] = 2u;
    put_u16_le(tga + 12u, 4u);
    put_u16_le(tga + 14u, 4u);
    tga[16] = 16u;
    tga[17] = 0x20u;
    for (size_t i = 0; i < 16u; ++i) {
        put_u16_le(tga + 18u + i * 2u, i == 0u ? 0x7C1Fu : 0xFC00u);
    }

    /* The first stored BMP row is the bottom row, and the last is the top. */
    uint8_t bmp[54u + 4u * 12u] = { 'B', 'M' };
    put_u32_le(bmp + 2u, sizeof bmp);
    put_u32_le(bmp + 10u, 54u);
    put_u32_le(bmp + 14u, 40u);
    put_u32_le(bmp + 18u, 4u);
    put_u32_le(bmp + 22u, 4u);
    put_u16_le(bmp + 26u, 1u);
    put_u16_le(bmp + 28u, 24u);
    put_u32_le(bmp + 34u, sizeof bmp - 54u);
    memset(bmp + 54u + 3u * 12u, 128, 12u);

    static const char dirs[] = "tex";
    static const char names[] = "hero.tga\0mask.bmp";
    const struct {
        const uint8_t *raw;
        uint32_t len;
        uint32_t name_off;
    } files[] = {
        { tga, sizeof tga, 0u },
        { bmp, sizeof bmp, sizeof "hero.tga" },
    };
    enum { file_count = sizeof files / sizeof files[0] };
    uint8_t archive[6u + sizeof tga + sizeof bmp + file_count * (5u + 24u)
                    + sizeof dirs + sizeof names + 16u] = { 'D', 'R', 'P', 'K' };
    uint32_t offset = 6u;
    uint32_t records = offset + sizeof tga + sizeof bmp + file_count * 5u;
    uint32_t max_raw = 0u;
    for (size_t i = 0; i < file_count; ++i) {
        uint32_t len = files[i].len;
        uint8_t *record = archive + records + i * 24u;
        put_u16_le(archive + offset, (uint16_t)(len + 1u));
        archive[offset + 2u] = INQ_DRPK_CHUNK_RAW;
        memcpy(archive + offset + 3u, files[i].raw, len);
        put_u32_le(record + 4u, files[i].name_off);
        put_u32_le(record + 8u, len);
        put_u32_le(record + 12u, len + 5u);
        put_u32_le(record + 16u, offset);
        put_u16_le(record + 20u, (uint16_t)(len + 1u));
        put_u16_le(record + 22u, 0xBEEFu);
        offset += len + 5u;
        if (len > max_raw) max_raw = len;
    }
    uint8_t *tables = archive + records + file_count * 24u;
    memcpy(tables, dirs, sizeof dirs);
    memcpy(tables + sizeof dirs, names, sizeof names);
    uint8_t *footer = tables + sizeof dirs + sizeof names;
    put_u32_le(footer, file_count);
    put_u32_le(footer + 4u, sizeof dirs);
    put_u32_le(footer + 8u, sizeof names);
    put_u32_le(footer + 12u, max_raw);
    for (size_t i = 6u; i < sizeof archive; ++i) archive[i] ^= INQ_DRPK_XOR_KEY;

    FILE *fp = fopen(path, "wb");
    if (!fp) return false;
    bool ok = fwrite(archive, 1u, sizeof archive, fp) == sizeof archive;
    return fclose(fp) == 0 && ok;
}

static bool is_disallowed_tmp(const char *p)
{
    return !p || !*p || strcmp(p, "/tmp") == 0 || strncmp(p, "/tmp/", 5u) == 0;
}

static bool is_writable_dir(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode) && access(p, W_OK | X_OK) == 0;
}

#define CHECK_PIPELINE(cond)                                    \
    do {                                                        \
        if (!(cond)) {                                          \
            fprintf(stderr, "%s:%d: check failed: %s\n",        \
                    __FILE__, __LINE__, #cond);                 \
            goto cleanup;                                       \
        }                                                       \
    } while (0)

static int test_vfs_image_pipeline(void)
{
    int result = 1;
    struct inq_vfs *vfs = NULL;
    struct inq_img_cache *cache = NULL;
    struct inq_scene *scene = NULL;
    struct inq_sw_fb fb = { 0 };
    char dir[4096];
    char archive[sizeof dir + sizeof "/01_data.dat"];
    bool dir_created = false;
    bool archive_attempted = false;

    const char *root = getenv("TMPDIR");
    if (is_disallowed_tmp(root)) {
        root = is_writable_dir("/srv/storage/tmp") ? "/srv/storage/tmp" : ".";
    }
    int len = snprintf(dir, sizeof dir, "%s/inq_render_test_%ld", root, (long)getpid());
    CHECK_PIPELINE(len >= 0 && (size_t)len < sizeof dir);
    CHECK_PIPELINE(mkdir(dir, 0700) == 0);
    dir_created = true;
    len = snprintf(archive, sizeof archive, "%s/01_data.dat", dir);
    CHECK_PIPELINE(len >= 0 && (size_t)len < sizeof archive);
    archive_attempted = true;
    CHECK_PIPELINE(write_synth_drpk(archive));

    vfs = inq_vfs_create();
    CHECK_PIPELINE(vfs != NULL);
    CHECK_PIPELINE(inq_vfs_mount_gamedata(vfs, dir, NULL) == 0);
    cache = inq_img_cache_create(65536u, 8u);
    CHECK_PIPELINE(cache != NULL);

    struct inq_surface_view hero, mask;
    struct inq_lru_stats before, after;
    CHECK_PIPELINE(inq_render_cache_load_vfs(cache, vfs, "TEX\\hero.tga", false, &hero)
                   == INQ_FMT_OK);
    CHECK_PIPELINE(inq_render_cache_load_vfs(cache, vfs, "tex/mask.bmp", true, &mask)
                   == INQ_FMT_OK);
    inq_img_cache_stats(cache, &before);
    CHECK_PIPELINE(inq_render_cache_load_vfs(cache, vfs, "tex/hero.tga", false, &hero)
                   == INQ_FMT_OK);
    inq_img_cache_stats(cache, &after);
    CHECK_PIPELINE(after.hits > before.hits);

    struct inq_surface_view missing = { .w = 77u, .h = 88u, .stride_bytes = 308u };
    CHECK_PIPELINE(inq_render_cache_load_vfs(cache, vfs, "tex/missing.tga", false, &missing)
                   == INQ_FMT_ERR_BAD_DATA);
    CHECK_PIPELINE(missing.rgba == NULL && missing.w == 0u &&
                   missing.h == 0u && missing.stride_bytes == 0u);

    scene = calloc(1u, sizeof *scene);
    CHECK_PIPELINE(scene != NULL);
    inq_scene_init(scene, (struct inq_rgba8){ 0u, 255u, 128u, 255u });
    const struct inq_rect_i32 full = { 0, 0, 0u, 0u };
    const struct inq_rgba8 white = { 255u, 255u, 255u, 255u };
    CHECK_PIPELINE(inq_scene_push_sprite(scene, 0u, 0, hero, full,
                                         (struct inq_rect_i32){ 2, 2, 4u, 4u }, white, false));
    CHECK_PIPELINE(inq_scene_push_sprite(scene, 0u, 0, mask, full,
                                         (struct inq_rect_i32){ 8, 2, 4u, 4u }, white, false));
    CHECK_PIPELINE(inq_sw_fb_create(&fb, 32u, 32u));
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    uint64_t digest = inq_sw_fb_digest(&fb);
    CHECK_PIPELINE(digest != 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    CHECK_PIPELINE(inq_sw_fb_digest(&fb) == digest);

    const uint8_t bg[] = { 0u, 255u, 128u, 255u };
    const uint8_t red[] = { 255u, 0u, 0u, 255u };
    const uint8_t gray_blend[] = { 64u, 191u, 128u, 255u };
    CHECK_PIPELINE(memcmp(fb.rgba + (2u * fb.w + 2u) * 4u, bg, sizeof bg) == 0);
    CHECK_PIPELINE(memcmp(fb.rgba + (2u * fb.w + 3u) * 4u, red, sizeof red) == 0);
    CHECK_PIPELINE(memcmp(fb.rgba + (2u * fb.w + 8u) * 4u, gray_blend, sizeof gray_blend) == 0);
    CHECK_PIPELINE(memcmp(fb.rgba + (5u * fb.w + 8u) * 4u, bg, sizeof bg) == 0);
    result = 0;

cleanup:
    if (fb.rgba) inq_sw_fb_destroy(&fb);
    free(scene);
    if (cache) inq_img_cache_destroy(cache);
    if (vfs) inq_vfs_destroy(vfs);
    if (archive_attempted && unlink(archive) != 0 && result == 0) {
        perror("unlink synthetic render archive");
        result = 1;
    }
    if (dir_created && rmdir(dir) != 0) {
        perror("rmdir synthetic render directory");
        result = 1;
    }
    return result;
}

#undef CHECK_PIPELINE

int main(void)
{
    CHECK(strcmp(inq_render_name(), "render") == 0);
    CHECK(inq_render_api_version() == 1u);

    /* Aspect-fit layout checks (including D-014 800x600 default) */
    struct inq_rect_i32 ar;
    CHECK(inq_render_calc_aspect_fit(800u, 600u, 1920u, 1080u, &ar));
    CHECK(ar.x == 240 && ar.y == 0 && ar.w == 1440u && ar.h == 1080u);
    CHECK(inq_render_calc_aspect_fit(800u, 600u, 1280u, 720u, &ar));
    CHECK(ar.x == 160 && ar.y == 0 && ar.w == 960u && ar.h == 720u);
    CHECK(inq_render_calc_aspect_fit(800u, 600u, 800u, 600u, &ar));
    CHECK(ar.x == 0 && ar.y == 0 && ar.w == 800u && ar.h == 600u);
    CHECK(inq_render_calc_aspect_fit(800u, 600u, 600u, 800u, &ar));
    CHECK(ar.x == 0 && ar.y == 175 && ar.w == 600u && ar.h == 450u);
    CHECK(!inq_render_calc_aspect_fit(0u, 600u, 800u, 600u, &ar));
    CHECK(!inq_render_calc_aspect_fit(800u, 600u, 0u, 600u, &ar));
    CHECK(!inq_render_calc_aspect_fit(800u, 600u, 70000u, 600u, &ar));
    CHECK(!inq_render_calc_aspect_fit(800u, 600u, 800u, 600u, NULL));

    /* Software framebuffer allocation bounds */
    struct inq_sw_fb fb;
    CHECK(!inq_sw_fb_create(&fb, 0u, 16u));
    CHECK(!inq_sw_fb_create(&fb, INQ_RENDER_MAX_DIM + 1u, 16u));
    CHECK(inq_sw_fb_create(&fb, 16u, 16u));

    /* Scene validation, sorting stability, and capacity overflow */
    struct inq_scene *s1 = calloc(1u, sizeof *s1);
    struct inq_scene *s2 = calloc(1u, sizeof *s2);
    CHECK(s1 != NULL && s2 != NULL);
    struct inq_rgba8 bg = { 10u, 20u, 30u, 255u };
    inq_scene_init(s1, bg);

    static const uint8_t sprite_px[16] = {
        200u, 40u, 20u, 255u,   40u, 200u, 20u, 255u,
        20u, 40u, 200u, 128u,    0u,   0u,  0u,   0u
    };
    struct inq_surface_view sp = { sprite_px, 2u, 2u, 8u };
    struct inq_surface_view bad_stride = { sprite_px, 2u, 2u, 4u };
    struct inq_rect_i32 full = { 0, 0, 0u, 0u };
    struct inq_rect_i32 bad_src = { -1, 0, 1u, 1u };
    struct inq_rect_i32 valid_dst = { 2, 2, 2u, 2u };
    struct inq_rgba8 white = { 255u, 255u, 255u, 255u };
    CHECK(!inq_scene_push_sprite(s1, 1u, 10, bad_stride, full, valid_dst, white, false));
    CHECK(!inq_scene_push_sprite(s1, 1u, 10, sp, bad_src, valid_dst, white, false));
    CHECK(!inq_scene_push_rect(s1, 0u, 0, (struct inq_rect_i32){ 0, 0, 0u, 4u }, bg));

    /* Push out-of-order layers/Y keys plus same-(layer, y) tie break */
    CHECK(inq_scene_push_rect(s1, 2u, 5, (struct inq_rect_i32){ 12, 12, 2u, 2u },
                              (struct inq_rgba8){ 255u, 0u, 0u, 255u }));
    CHECK(inq_scene_push_rect(s1, 1u, 30, (struct inq_rect_i32){ 2, 2, 4u, 4u },
                              (struct inq_rgba8){ 100u, 120u, 140u, 255u }));
    CHECK(inq_scene_push_sprite(s1, 1u, 30, sp, full, valid_dst, white, true));
    CHECK(inq_scene_push_rect(s1, 0u, -100, (struct inq_rect_i32){ -2, -2, 4u, 4u },
                              (struct inq_rgba8){ 0u, 255u, 0u, 255u }));

    *s2 = *s1;
    inq_scene_sort(s2);
    CHECK(s2->cmds[0].layer == 0u);
    CHECK(s2->cmds[1].layer == 1u && s2->cmds[1].submit_order == 1u);
    CHECK(s2->cmds[2].layer == 1u && s2->cmds[2].submit_order == 2u);
    CHECK(s2->cmds[3].layer == 2u);

    /* Unsorted vs sorted scene must produce bit-exact framebuffer digest */
    CHECK(inq_sw_fb_render_scene(&fb, s1));
    uint64_t d_unsorted = inq_sw_fb_digest(&fb);
    CHECK(d_unsorted != 0u);

    /* Check clipped rect at (0,0), flipped opaque sprite at (2,2)/(3,2), alpha blend at (3,3), transparent at (2,3) */
    const uint8_t *px00 = fb.rgba;
    CHECK(px00[0] == 0u && px00[1] == 255u && px00[2] == 0u && px00[3] == 255u);
    const uint8_t *px22 = fb.rgba + (2u * 16u + 2u) * 4u;
    CHECK(px22[0] == 40u && px22[1] == 200u && px22[2] == 20u && px22[3] == 255u);
    const uint8_t *px32 = fb.rgba + (2u * 16u + 3u) * 4u;
    CHECK(px32[0] == 200u && px32[1] == 40u && px32[2] == 20u && px32[3] == 255u);
    const uint8_t *px33 = fb.rgba + (3u * 16u + 3u) * 4u;
    CHECK(px33[0] == 60u && px33[3] == 255u);
    const uint8_t *px23 = fb.rgba + (3u * 16u + 2u) * 4u;
    CHECK(px23[0] == 100u && px23[1] == 120u && px23[2] == 140u && px23[3] == 255u);

    CHECK(inq_sw_fb_render_scene(&fb, s2));
    uint64_t d_sorted = inq_sw_fb_digest(&fb);
    CHECK(d_unsorted == d_sorted);
    inq_sw_fb_destroy(&fb);

    /* Capacity overflow count */
    inq_scene_clear(s2, bg);
    for (uint32_t i = 0u; i < INQ_SCENE_MAX_CMDS; ++i) {
        CHECK(inq_scene_push_rect(s2, 0u, (int32_t)i, (struct inq_rect_i32){ 0, 0, 1u, 1u }, bg));
    }
    CHECK(!inq_scene_push_rect(s2, 0u, 9999, (struct inq_rect_i32){ 0, 0, 1u, 1u }, bg));
    CHECK(s2->count == INQ_SCENE_MAX_CMDS && s2->overflow_count == 1u);

    /* Backend selection and D-014 800x600 fallback */
    CHECK(inq_renderer_create(NULL, INQ_RENDER_GLES2, 800u, 600u) == NULL);
    struct inq_renderer *ren = inq_renderer_create(NULL, INQ_RENDER_AUTO, 0u, 0u);
    CHECK(ren != NULL);
    CHECK(inq_renderer_active_backend(ren) == INQ_RENDER_SOFTWARE);
    CHECK(inq_renderer_present(ren, s1));
    uint64_t d_ren = inq_renderer_last_digest(ren);
    CHECK(d_ren != 0u);

    struct inq_sw_fb ref_800;
    CHECK(inq_sw_fb_create(&ref_800, 800u, 600u));
    CHECK(inq_sw_fb_render_scene(&ref_800, s1));
    CHECK(d_ren == inq_sw_fb_digest(&ref_800));

    inq_sw_fb_destroy(&ref_800);
    inq_renderer_destroy(ren);
    free(s1);
    free(s2);
    CHECK(test_vfs_image_pipeline() == 0);
    printf("RENDER_DIGEST=0x%016llx\n", (unsigned long long)d_ren);
    return 0;
}
