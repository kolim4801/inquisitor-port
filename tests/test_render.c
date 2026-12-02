/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "core/core.h"
#include "fmt/fmt_img.h"
#include "render/render.h"
#include "sim/world.h"
#include "ui/world_render.h"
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
    static const char names[] = "hero.tga\0mask.bmp\0loiter.tga";
    const struct {
        const uint8_t *raw;
        uint32_t len;
        uint32_t name_off;
    } files[] = {
        { tga, sizeof tga, 0u },
        { bmp, sizeof bmp, sizeof "hero.tga" },
        { tga, sizeof tga, sizeof "hero.tga" + sizeof "mask.bmp" },
    };
    enum { file_count = sizeof files / sizeof files[0], payload_size = 2u * sizeof tga + sizeof bmp };
    uint8_t archive[6u + payload_size + file_count * (5u + 24u)
                    + sizeof dirs + sizeof names + 16u] = { 'D', 'R', 'P', 'K' };
    uint32_t offset = 6u;
    uint32_t records = offset + payload_size + file_count * 5u;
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

static bool pixel_is(const struct inq_sw_fb *fb, size_t x, size_t y,
                     struct inq_rgba8 color)
{
    const uint8_t expected[] = { color.r, color.g, color.b, color.a };
    return memcmp(fb->rgba + (y * fb->w + x) * 4u, expected, sizeof expected) == 0;
}

static int test_quad_rasterizer(void)
{
    int result = 1;
    struct inq_scene *scene = calloc(1u, sizeof *scene);
    struct inq_sw_fb fb = { 0 };
    uint8_t texels[4u * 4u * 4u];
    memset(texels, 255, sizeof texels);
    const struct inq_surface_view sprite = { texels, 4u, 4u, 16u };
    const struct inq_surface_view bad_stride = { texels, 4u, 4u, 15u };
    const struct inq_rgba8 black = { 0u, 0u, 0u, 255u };
    const struct inq_rgba8 white = { 255u, 255u, 255u, 255u };
    const struct inq_rgba8 translucent = { 255u, 255u, 255u, 128u };
    const struct inq_rgba8 blended = { 128u, 128u, 128u, 255u };
    const int32_t quad[] = { 2, 2, 11, 2, 2, 11, 11, 11 };
    const struct inq_rgba8 translucent_corners[] = {
        translucent, translucent, translucent, translucent
    };

    CHECK_PIPELINE(scene != NULL);
    CHECK_PIPELINE(inq_sw_fb_create(&fb, 16u, 16u));
    inq_scene_init(scene, black);
    CHECK_PIPELINE(!inq_scene_push_quad(NULL, 0u, 0, sprite, quad, translucent_corners));
    CHECK_PIPELINE(!inq_scene_push_quad(scene, 0u, 0, bad_stride, quad, translucent_corners));
    CHECK_PIPELINE(inq_scene_push_quad(scene, 0u, 0, sprite, quad, translucent_corners));
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    /* Each pixel, including x == y on the shared diagonal, blends once. */
    for (size_t y = 2u; y <= 11u; ++y) {
        for (size_t x = 2u; x <= 11u; ++x) {
            CHECK_PIPELINE(pixel_is(&fb, x, y, blended));
        }
    }
    CHECK_PIPELINE(pixel_is(&fb, 1u, 1u, black));
    CHECK_PIPELINE(pixel_is(&fb, 12u, 12u, black));

    const int32_t flipped[] = { 11, 2, 2, 2, 11, 11, 2, 11 };
    const struct inq_rgba8 colors[] = {
        { 255u, 0u, 0u, 255u }, { 0u, 255u, 0u, 255u },
        { 0u, 0u, 255u, 255u }, { 255u, 255u, 0u, 255u }
    };
    inq_scene_clear(scene, black);
    CHECK_PIPELINE(inq_scene_push_quad(scene, 0u, 0, sprite, flipped, colors));
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    CHECK_PIPELINE(pixel_is(&fb, 11u, 2u, colors[0]));
    CHECK_PIPELINE(pixel_is(&fb, 2u, 2u, colors[1]));

    const int32_t skewed[] = { 4, 2, 13, 2, 2, 11, 11, 11 };
    const struct inq_rgba8 white_corners[] = { white, white, white, white };
    inq_scene_clear(scene, black);
    CHECK_PIPELINE(inq_scene_push_quad(scene, 0u, 0, sprite, skewed, white_corners));
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    CHECK_PIPELINE(pixel_is(&fb, 4u, 2u, white));
    CHECK_PIPELINE(pixel_is(&fb, 2u, 11u, white));
    CHECK_PIPELINE(pixel_is(&fb, 2u, 2u, black));
    CHECK_PIPELINE(pixel_is(&fb, 13u, 11u, black));
    result = 0;

cleanup:
    inq_sw_fb_destroy(&fb);
    free(scene);
    return result;
}

static bool ppm_tmp_root(const char *candidate, char **root)
{
    static const char project[] = "/srv/storage/projects/inquisitor-port";
    if (is_disallowed_tmp(candidate) || !is_writable_dir(candidate)) return false;
    char *resolved = realpath(candidate, NULL);
    size_t project_len = sizeof project - 1u;
    if (is_disallowed_tmp(resolved) ||
        (strncmp(resolved, project, project_len) == 0 &&
         (resolved[project_len] == '\0' || resolved[project_len] == '/'))) {
        free(resolved);
        return false;
    }
    *root = resolved;
    return true;
}

static int test_ppm_and_bfi_text(void)
{
    int result = 1;
    struct inq_scene *scene = NULL;
    struct inq_sw_fb fb = { 0 };
    struct inq_bfi_font font = { 0 };
    FILE *fp = NULL;
    char *root = NULL;
    char dir_path[4000];
    char path[4096];
    bool dir_created = false;
    bool ppm_attempted = false;
    const struct inq_rgba8 black = { 0u, 0u, 0u, 255u };
    const struct inq_rgba8 gold = { 225u, 195u, 110u, 255u };

    CHECK_PIPELINE(!inq_sw_fb_write_ppm(NULL, "x.ppm"));
    CHECK_PIPELINE(!inq_renderer_dump_ppm(NULL, "x.ppm"));
    scene = calloc(1u, sizeof *scene);
    CHECK_PIPELINE(scene != NULL);
    CHECK_PIPELINE(inq_sw_fb_create(&fb, 16u, 16u));
    inq_scene_init(scene, (struct inq_rgba8){ 12u, 34u, 56u, 255u });
    CHECK_PIPELINE(inq_scene_push_rect(scene, 0u, 0, (struct inq_rect_i32){ 0, 0, 4u, 4u },
                                      (struct inq_rgba8){ 200u, 100u, 50u, 255u }));
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));

    CHECK_PIPELINE(ppm_tmp_root(getenv("TMPDIR"), &root) ||
                   ppm_tmp_root("/srv/storage/tmp", &root) || ppm_tmp_root(".", &root));
    int len = snprintf(dir_path, sizeof dir_path, "%s/inq_render_XXXXXX", root);
    CHECK_PIPELINE(len >= 0 && (size_t)len < sizeof dir_path);
    CHECK_PIPELINE(mkdtemp(dir_path) != NULL);
    dir_created = true;
    len = snprintf(path, sizeof path, "%s/out.ppm", dir_path);
    CHECK_PIPELINE(len >= 0 && (size_t)len < sizeof path);
    ppm_attempted = true;
    CHECK_PIPELINE(inq_sw_fb_write_ppm(&fb, path));
    struct inq_sw_fb bad_fb = fb;
    bad_fb.rgba = NULL;
    CHECK_PIPELINE(!inq_sw_fb_write_ppm(&bad_fb, path));

    static const char header[] = "P6\n16 16\n255\n";
    enum { header_len = sizeof header - 1u };
    uint8_t ppm[header_len + 16u * 16u * 3u];
    const uint8_t rect_rgb[] = { 200u, 100u, 50u };
    const uint8_t bg_rgb[] = { 12u, 34u, 56u };
    for (unsigned pass = 0u; pass < 2u; ++pass) {
        if (pass == 1u)
            CHECK_PIPELINE(inq_sw_fb_write_ppm(&fb, path));
        fp = fopen(path, "rb");
        CHECK_PIPELINE(fp != NULL);
        CHECK_PIPELINE(fread(ppm, 1u, sizeof ppm, fp) == sizeof ppm);
        CHECK_PIPELINE(fgetc(fp) == EOF && feof(fp) && !ferror(fp));
        CHECK_PIPELINE(memcmp(ppm, header, header_len) == 0);
        for (size_t y = 0u; y < 16u; ++y) {
            for (size_t x = 0u; x < 16u; ++x) {
                const uint8_t *rgb = x < 4u && y < 4u ? rect_rgb : bg_rgb;
                CHECK_PIPELINE(memcmp(ppm + header_len + (y * 16u + x) * 3u, rgb, 3u) == 0);
            }
        }
        int close_result = fclose(fp);
        fp = NULL;
        CHECK_PIPELINE(close_result == 0);
    }
    CHECK_PIPELINE(unlink(path) == 0);
    ppm_attempted = false;
    CHECK_PIPELINE(rmdir(dir_path) == 0);
    dir_created = false;
    inq_sw_fb_destroy(&fb);

#define BFI_GLYPH_FIELDS " u1=0.0 v1=0.0 u2=0.5 v2=0.5 WidthA=0 WidthB=4 WidthC=1" \
                         " ScreenRectLeft=0 ScreenRectTop=0 ScreenRectRight=4 ScreenRectBottom=4\n"
    static const char bfi_text[] =
        "FileVersion=1.0\nFontSize=8\nLineGap=10\nDefaultChar='A'\n"
        "Character='A'" BFI_GLYPH_FIELDS
        "Character='B'" BFI_GLYPH_FIELDS
        "Character=' ' u1=-1.0 v1=-1.0 u2=-1.0 v2=-1.0 WidthA=0 WidthB=4 WidthC=0"
        " ScreenRectLeft=0 ScreenRectTop=0 ScreenRectRight=0 ScreenRectBottom=0\n"
        "Character='?'" BFI_GLYPH_FIELDS;
#undef BFI_GLYPH_FIELDS
    uint8_t bfi[2u * sizeof bfi_text] = { 0xffu, 0xfeu };
    for (size_t i = 0; i < sizeof bfi_text - 1u; ++i) {
        put_u16_le(bfi + 2u + i * 2u, (uint8_t)bfi_text[i]);
    }
    CHECK_PIPELINE(inq_bfi_parse(bfi, sizeof bfi, &font) == INQ_FMT_OK);
    CHECK_PIPELINE(inq_render_measure_bfi_height(&font, 8, "A B") == 20);
    CHECK_PIPELINE(inq_render_measure_bfi_height(&font, 8, "AAA") == 30);
    CHECK_PIPELINE(inq_render_measure_bfi_height(&font, 8, "") == 0);

    uint8_t atlas_pixels[8u * 8u * 4u];
    memset(atlas_pixels, 255, sizeof atlas_pixels);
    const struct inq_surface_view atlas = { atlas_pixels, 8u, 8u, 32u };
    CHECK_PIPELINE(inq_sw_fb_create(&fb, 32u, 32u));
    inq_scene_clear(scene, black);
    inq_render_draw_bfi_text(scene, 0u, 0, &font, atlas, 2, 2, 0, "A B\nA", gold);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    CHECK_PIPELINE(pixel_is(&fb, 3u, 3u, gold));
    CHECK_PIPELINE(pixel_is(&fb, 8u, 3u, black));
    CHECK_PIPELINE(pixel_is(&fb, 12u, 3u, gold));
    CHECK_PIPELINE(pixel_is(&fb, 3u, 13u, gold));

    inq_scene_clear(scene, black);
    int32_t next_y = inq_render_draw_bfi_text(scene, 0u, 0, &font, atlas, 2, 2, 8, "A B", gold);
    CHECK_PIPELINE(next_y == 22);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    CHECK_PIPELINE(pixel_is(&fb, 3u, 3u, gold));
    for (size_t y = 2u; y <= 5u; ++y) {
        for (size_t x = 0u; x < 4u; ++x) {
            CHECK_PIPELINE(pixel_is(&fb, 2u + x, y + 10u, gold));
            CHECK_PIPELINE(pixel_is(&fb, 11u + x, y, black));
        }
    }

    inq_scene_clear(scene, black);
    next_y = inq_render_draw_bfi_text(scene, 0u, 0, &font, atlas, 2, 2, 8, "AAA", gold);
    CHECK_PIPELINE(next_y == 32);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    CHECK_PIPELINE(pixel_is(&fb, 3u, 3u, gold));
    CHECK_PIPELINE(pixel_is(&fb, 7u, 3u, black));
    CHECK_PIPELINE(pixel_is(&fb, 3u, 13u, gold));
    CHECK_PIPELINE(pixel_is(&fb, 7u, 13u, black));
    CHECK_PIPELINE(pixel_is(&fb, 3u, 23u, gold));

    inq_scene_clear(scene, black);
    int32_t clip_y = inq_render_draw_bfi_text_clipped(
        scene, 0u, 0, &font, atlas, 2, 2, 8, 14, "A B", gold);
    CHECK_PIPELINE(clip_y == 12);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    CHECK_PIPELINE(pixel_is(&fb, 3u, 3u, gold));
    CHECK_PIPELINE(pixel_is(&fb, 3u, 13u, black));

    inq_scene_clear(scene, black);
    inq_render_draw_bfi_text(scene, 0u, 0, &font, atlas, 2, 2, 2, "A", gold);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    CHECK_PIPELINE(pixel_is(&fb, 2u, 3u, gold));
    CHECK_PIPELINE(pixel_is(&fb, 3u, 3u, gold));
    CHECK_PIPELINE(pixel_is(&fb, 4u, 3u, black));
    CHECK_PIPELINE(pixel_is(&fb, 5u, 3u, black));

    inq_scene_clear(scene, black);
    inq_render_draw_bfi_text(scene, 0u, 0, &font, atlas, 2, 2, 0, "\xC2\xA0" "A", gold);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    for (size_t y = 2u; y < 6u; ++y) {
        for (size_t x = 2u; x < 6u; ++x)
            CHECK_PIPELINE(pixel_is(&fb, x, y, black));
        for (size_t x = 6u; x < 10u; ++x)
            CHECK_PIPELINE(pixel_is(&fb, x, y, gold));
    }
    result = 0;

cleanup:
    if (fp) fclose(fp);
    if (ppm_attempted) unlink(path);
    if (dir_created) rmdir(dir_path);
    free(root);
    inq_bfi_free(&font);
    inq_sw_fb_destroy(&fb);
    free(scene);
    return result;
}

static int test_clipped_glyph_and_degenerate_quad(void)
{
    int result = 1;
    struct inq_scene *scene = calloc(1u, sizeof *scene);
    struct inq_sw_fb fb_ref = { 0 };
    struct inq_sw_fb fb_clip = { 0 };
    static const uint8_t atlas_pixels[] = {
        255u, 0u, 0u, 255u, 0u, 255u, 0u, 255u, 0u, 0u, 255u, 255u, 255u, 255u, 0u, 255u,
        255u, 0u, 0u, 255u, 0u, 255u, 0u, 255u, 0u, 0u, 255u, 255u, 255u, 255u, 0u, 255u
    };
    const struct inq_surface_view atlas = { atlas_pixels, 4u, 2u, 16u };
    struct inq_bfi_glyph glyph = {
        .codepoint = 'A', .u1 = 0.0f, .v1 = 0.0f, .u2 = 1.0f, .v2 = 1.0f,
        .width_a = -2, .width_b = 8, .width_c = 0,
        .rect_left = 0, .rect_top = 0, .rect_right = 8, .rect_bottom = 2
    };
    const struct inq_bfi_font font = { .glyphs = &glyph, .glyph_count = 1u };
    const struct inq_rgba8 black = { 0u, 0u, 0u, 255u };
    const struct inq_rgba8 white = { 255u, 255u, 255u, 255u };
    const int32_t quad[] = { 0, 0, 100, 100, 200, 200, 300, 300 };

    CHECK_PIPELINE(scene != NULL);
    CHECK_PIPELINE(inq_sw_fb_create(&fb_ref, 12u, 6u));
    CHECK_PIPELINE(inq_sw_fb_create(&fb_clip, 12u, 6u));
    inq_scene_init(scene, black);
    inq_render_draw_bfi_text_clipped(
        scene, 0u, 0, &font, atlas, 4, 2, 0, INT32_MAX, "A", white);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb_ref, scene));
    CHECK_PIPELINE(pixel_is(&fb_ref, 4u, 2u, (struct inq_rgba8){0u, 255u, 0u, 255u}));
    CHECK_PIPELINE(pixel_is(&fb_ref, 9u, 3u, (struct inq_rgba8){255u, 255u, 0u, 255u}));

    inq_scene_clear(scene, black);
    inq_render_draw_bfi_text_clipped(
        scene, 0u, 0, &font, atlas, 4, 2, 5, INT32_MAX, "A", white);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb_clip, scene));
    for (size_t y = 0u; y < fb_clip.h; ++y) {
        for (size_t x = 0u; x < fb_clip.w; ++x) {
            if (x >= 4u && x < 9u && y >= 2u && y < 4u) {
                size_t offset = (y * fb_clip.w + x) * 4u;
                CHECK_PIPELINE(memcmp(fb_clip.rgba + offset, fb_ref.rgba + offset, 4u) == 0);
            } else {
                CHECK_PIPELINE(pixel_is(&fb_clip, x, y, black));
            }
        }
    }

    inq_scene_clear(scene, black);
    CHECK_PIPELINE(inq_scene_push_quad(scene, 0u, 0, atlas, quad, NULL));
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb_clip, scene));
    for (size_t y = 0u; y < fb_clip.h; ++y) {
        for (size_t x = 0u; x < fb_clip.w; ++x) {
            CHECK_PIPELINE(pixel_is(&fb_clip, x, y, black));
        }
    }
    result = 0;

cleanup:
    inq_sw_fb_destroy(&fb_clip);
    inq_sw_fb_destroy(&fb_ref);
    free(scene);
    return result;
}

static int test_blend_modes(void)
{
    static const struct {
        enum inq_blend_mode mode;
        struct inq_rgba8 background;
        uint8_t texel[4];
        struct inq_rgba8 expected;
        uint8_t tint_alpha;
    } cases[] = {
        { INQ_BLEND_SHADOW_MUL, { 200u, 100u, 50u, 255u },
          { 0u, 0u, 0u, 255u }, { 200u, 100u, 50u, 255u }, 255u },
        { INQ_BLEND_SHADOW_MUL, { 200u, 100u, 50u, 255u },
          { 255u, 255u, 255u, 255u }, { 0u, 0u, 0u, 255u }, 255u },
        { INQ_BLEND_SHADOW_MUL, { 200u, 100u, 50u, 255u },
          { 128u, 128u, 128u, 255u }, { 100u, 50u, 25u, 255u }, 255u },
        { INQ_BLEND_SHADOW_MUL, { 200u, 100u, 50u, 255u },
          { 255u, 255u, 255u, 0u }, { 200u, 100u, 50u, 255u }, 255u },
        { INQ_BLEND_PREMUL, { 100u, 100u, 100u, 255u },
          { 80u, 40u, 20u, 128u }, { 130u, 90u, 70u, 255u }, 255u },
        { INQ_BLEND_PREMUL, { 100u, 100u, 100u, 255u },
          { 240u, 240u, 240u, 128u }, { 255u, 255u, 255u, 255u }, 255u },
        { INQ_BLEND_PREMUL, { 100u, 100u, 100u, 255u },
          { 200u, 180u, 160u, 255u }, { 100u, 100u, 100u, 255u }, 0u },
        { INQ_BLEND_PREMUL, { 100u, 100u, 100u, 255u },
          { 200u, 100u, 50u, 255u }, { 150u, 100u, 75u, 255u }, 128u },
        { INQ_BLEND_ADDITIVE, { 100u, 150u, 200u, 255u },
          { 80u, 120u, 100u, 255u }, { 180u, 255u, 255u, 255u }, 255u },
        { INQ_BLEND_ADDITIVE, { 100u, 150u, 200u, 255u },
          { 200u, 200u, 200u, 0u }, { 100u, 150u, 200u, 255u }, 255u },
        { INQ_BLEND_ADD_ONE, { 100u, 150u, 200u, 255u },
          { 80u, 120u, 100u, 0u }, { 180u, 255u, 255u, 255u }, 255u },
        { INQ_BLEND_LIGHT_MUL, { 100u, 100u, 100u, 255u },
          { 0u, 0u, 0u, 255u }, { 100u, 100u, 100u, 255u }, 255u },
        { INQ_BLEND_LIGHT_MUL, { 100u, 100u, 100u, 255u },
          { 255u, 165u, 8u, 255u }, { 200u, 165u, 103u, 255u }, 255u },
        { INQ_BLEND_ADD_SRCCOLOR, { 100u, 100u, 100u, 255u },
          { 0u, 0u, 0u, 255u }, { 100u, 100u, 100u, 255u }, 255u },
        { INQ_BLEND_ADD_SRCCOLOR, { 100u, 100u, 100u, 255u },
          { 255u, 128u, 64u, 255u }, { 255u, 164u, 116u, 255u }, 255u }
    };
    const int32_t quad[] = { 2, 0, 3, 0, 2, 1, 3, 1 };
    int result = 1;
    struct inq_scene *scene = calloc(1u, sizeof *scene);
    struct inq_sw_fb fb = { 0 };

    CHECK_PIPELINE(scene != NULL);
    CHECK_PIPELINE(inq_sw_fb_create(&fb, 4u, 2u));
    for (size_t i = 0u; i < sizeof cases / sizeof cases[0]; ++i) {
        const struct inq_surface_view sprite = { cases[i].texel, 1u, 1u, 4u };
        const struct inq_rgba8 tint = { 255u, 255u, 255u, cases[i].tint_alpha };
        const struct inq_rgba8 corners[] = { tint, tint, tint, tint };
        inq_scene_clear(scene, cases[i].background);
        CHECK_PIPELINE(inq_scene_push_sprite(scene, 0u, 0, sprite,
                                            (struct inq_rect_i32){ 0, 0, 1u, 1u },
                                            (struct inq_rect_i32){ 0, 0, 1u, 1u },
                                            tint, false));
        inq_scene_set_last_blend(scene, cases[i].mode);
        CHECK_PIPELINE(inq_scene_push_quad(scene, 0u, 0, sprite, quad, corners));
        inq_scene_set_last_blend(scene, cases[i].mode);
        CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
        CHECK_PIPELINE(pixel_is(&fb, 0u, 0u, cases[i].expected));
        CHECK_PIPELINE(pixel_is(&fb, 1u, 0u, cases[i].background));
        for (size_t y = 0u; y < 2u; ++y) {
            for (size_t x = 2u; x < 4u; ++x) {
                CHECK_PIPELINE(pixel_is(&fb, x, y, cases[i].expected));
            }
        }
    }
    result = 0;

cleanup:
    inq_sw_fb_destroy(&fb);
    free(scene);
    return result;
}

static int test_world_render_npc_and_panels(void)
{
    static const struct {
        const char *name;
        int32_t box[4];
        int32_t tab;
    } tab_defs[] = {
        { "inv_btn",     { 225, 596, 26, 15 }, 1 },
        { "journal_btn", { 251, 595, 25, 16 }, 2 },
        { "ssbook_btn",  { 276, 595, 27, 17 }, 5 },
        { "stats_btn",   { 303, 596, 26, 16 }, 4 },
        { "automap_btr", { 329, 596, 25, 16 }, 3 },
    };
    enum { TAB_COUNT = sizeof tab_defs / sizeof tab_defs[0] };
    struct inq_lgfx_widget widgets[TAB_COUNT] = { 0 };
    struct inq_ani anims[TAB_COUNT] = { 0 };
    uint32_t anim_indices[TAB_COUNT];
    struct inq_lgfx_node tabs = {
        .name = "framebtns_uic",
        .widgets = widgets, .widget_count = TAB_COUNT,
        .anims = anims, .anim_count = TAB_COUNT,
    };
    struct inq_ani_frame idle = { .path = "tex/hero.tga" };
    struct inq_ani_frame walk = { .path = "tex/mask.bmp" };
    struct inq_ani door_anims[2] = {
        { .enabled = true, .box = { 400, 200, 8, 8 }, .frames = &idle, .frame_count = 1u },
        { .enabled = true, .box = { 400, 200, 8, 8 }, .frames = &walk, .frame_count = 1u },
    };
    struct inq_ani bg_anim = {
        .enabled = true, .box = { 500, 200, 8, 8 }, .frames = &idle, .frame_count = 1u
    };
    struct inq_lgfx_node bg_child = { .name = "bg", .anims = &bg_anim, .anim_count = 1u };
    uint32_t door_indices[5] = { 0u, 1u, 0u, 0u, 1u };
    struct inq_lgfx_widget door_widget = {
        .name = "TestDoor", .primary_anim_idx = 0,
        .anim_indices = door_indices, .anim_index_count = 5u
    };
    struct inq_ani_frame loiter_frames[] = {
        { .path = "tex/loiter.tga" },
        { .path = "" },
    };
    int result = 1;
    struct inq_world *w = calloc(1u, sizeof *w);
    struct inq_scene *scene = NULL;
    struct inq_sw_fb fb = { 0 };
    char *root = NULL;
    char dir[4000];
    char archive[sizeof dir + sizeof "/01_data.dat"];
    bool dir_created = false;
    bool archive_attempted = false;

    CHECK_PIPELINE(w != NULL);
    CHECK_PIPELINE(ppm_tmp_root(getenv("TMPDIR"), &root) ||
                   ppm_tmp_root("/srv/storage/tmp", &root) || ppm_tmp_root(".", &root));
    int len = snprintf(dir, sizeof dir, "%s/inq_world_render_XXXXXX", root);
    CHECK_PIPELINE(len >= 0 && (size_t)len < sizeof dir);
    CHECK_PIPELINE(mkdtemp(dir) != NULL);
    dir_created = true;
    len = snprintf(archive, sizeof archive, "%s/01_data.dat", dir);
    CHECK_PIPELINE(len >= 0 && (size_t)len < sizeof archive);
    archive_attempted = true;
    CHECK_PIPELINE(write_synth_drpk(archive));
    w->vfs = inq_vfs_create();
    CHECK_PIPELINE(w->vfs != NULL);
    CHECK_PIPELINE(inq_vfs_mount_gamedata(w->vfs, dir, NULL) == 0);
    w->img_cache = inq_img_cache_create(65536u, 16u);
    CHECK_PIPELINE(w->img_cache != NULL);
    w->world_max_x = 800;
    w->world_max_y = 600;
    w->active_npc_index = -1;
    w->pending_index = -1;

    w->ground_items = calloc(1u, sizeof *w->ground_items);
    CHECK_PIPELINE(w->ground_items != NULL);
    w->ground_item_cap = 1u;
    w->ground_item_count = 1u;
    w->ground_items[0] = (struct inq_world_item){ .kind = 0u, .x = 120, .y = 120 };
    w->objects = calloc(2u, sizeof *w->objects);
    CHECK_PIPELINE(w->objects != NULL);
    w->object_cap = 2u;
    w->object_count = 2u;
    w->objects[0] = (struct inq_world_object){ .kind = INQ_OBJ_PORTAL, .x = 200, .y = 200 };
    w->objects[1] = (struct inq_world_object){
        .kind = INQ_OBJ_DOOR, .x = 400, .y = 200,
        .interact_x = 400, .interact_y = 200,
        .name = "TestDoor", .opened = false, .map_index = 1u
    };
    w->npc_count = 1u;
    w->npcs[0] = (struct inq_world_npc){
        .chr_index = 0, .x = 300, .y = 300, .dir = 6u, .moving = false,
    };
    w->chr_count = 1u;
    struct inq_chr *chr = &w->chrs[0].chr;
    chr->slot_count = 24u;
    chr->slots = calloc(chr->slot_count, sizeof *chr->slots);
    CHECK_PIPELINE(chr->slots != NULL);
    chr->slots[6] = (struct inq_chr_slot){
        .present = true, .ani = { .frames = &idle, .frame_count = 1u },
    };
    chr->slots[14] = (struct inq_chr_slot){
        .present = true, .ani = { .frames = &walk, .frame_count = 1u },
    };

    w->ui_gfx.children = &tabs;
    w->ui_gfx.child_count = 1u;
    for (size_t i = 0; i < TAB_COUNT; ++i) {
        const int32_t *box = tab_defs[i].box;
        strcpy(widgets[i].name, tab_defs[i].name);
        memcpy(anims[i].box, box, sizeof anims[i].box);
        anim_indices[i] = (uint32_t)i;
        widgets[i].anim_indices = &anim_indices[i];
        widgets[i].anim_index_count = 1u;
    }
    for (size_t i = 0; i < TAB_COUNT; ++i) {
        const int32_t *box = tab_defs[i].box;
        int32_t sx = (box[0] + box[2] / 2) * 800 / 1024;
        int32_t sy = (box[1] + box[3] / 2) * 600 / 768;
        CHECK_PIPELINE(inq_world_panel_tab_at(w, 800u, 600u, sx, sy) == tab_defs[i].tab);
    }
    CHECK_PIPELINE(inq_world_panel_tab_at(w, 800u, 600u, 10, 10) == 0);

    scene = malloc(sizeof *scene);
    CHECK_PIPELINE(scene != NULL);
    CHECK_PIPELINE(inq_sw_fb_create(&fb, 800u, 600u));
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    /* The translucent gold center is composited over the darker item marker. */
    CHECK_PIPELINE(pixel_is(&fb, 120u, 120u, (struct inq_rgba8){ 229u, 189u, 68u, 255u }));
    CHECK_PIPELINE(!pixel_is(&fb, 200u, 200u, (struct inq_rgba8){ 12u, 10u, 14u, 255u }));
    uint64_t d_idle = inq_sw_fb_digest(&fb);
    w->npcs[0].moving = true;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    uint64_t d_walk = inq_sw_fb_digest(&fb);
    CHECK_PIPELINE(d_idle != d_walk);

    chr->slots[6].ani.frames = loiter_frames;
    chr->slots[6].ani.frame_count = 2u;
    w->npcs[0].moving = false;
    w->tick = 8u;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    CHECK_PIPELINE(!pixel_is(&fb, 300u, 305u, (struct inq_rgba8){ 12u, 10u, 14u, 255u }));

    for (int32_t screen = 1; screen <= TAB_COUNT; ++screen) {
        uint64_t digest = 0u;
        for (size_t pass = 0; pass < 2u; ++pass) {
            inq_world_render_scene(scene, w, 800u, 600u, 100, 100, screen, false, 0, NULL, NULL);
            CHECK_PIPELINE(scene->overflow_count == 0u);
            CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
            uint64_t rendered = inq_sw_fb_digest(&fb);
            CHECK_PIPELINE(rendered != 0u && (pass == 0u || rendered == digest));
            digest = rendered;
        }
    }
    w->has_level_gfx = true;
    w->level_gfx.anims = door_anims;
    w->level_gfx.anim_count = 2u;
    w->level_gfx.widgets = &door_widget;
    w->level_gfx.widget_count = 1u;
    w->objects[1].opened = false;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    CHECK_PIPELINE(!pixel_is(&fb, 404u, 200u, (struct inq_rgba8){ 12u, 10u, 14u, 255u }));
    uint64_t d_closed = inq_sw_fb_digest(&fb);
    w->objects[1].opened = true;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    CHECK_PIPELINE(!pixel_is(&fb, 404u, 200u, (struct inq_rgba8){ 12u, 10u, 14u, 255u }));
    uint64_t d_open = inq_sw_fb_digest(&fb);
    CHECK_PIPELINE(d_closed != d_open);

    w->level_gfx.children = &bg_child;
    w->level_gfx.child_count = 1u;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    CHECK_PIPELINE(!pixel_is(&fb, 504u, 200u, (struct inq_rgba8){ 12u, 10u, 14u, 255u }));
    result = 0;

cleanup:
    if (w) {
        w->level_gfx = (struct inq_lgfx){ 0 };
        w->has_level_gfx = false;
    }
    inq_sw_fb_destroy(&fb);
    free(scene);
    if (w) {
        free(w->ground_items);
        free(w->objects);
        free(w->chrs[0].chr.slots);
        if (w->img_cache) inq_img_cache_destroy(w->img_cache);
        if (w->vfs) inq_vfs_destroy(w->vfs);
        free(w);
    }
    if (archive_attempted && unlink(archive) != 0 && errno != ENOENT) {
        perror("unlink synthetic world archive");
        result = 1;
    }
    if (dir_created && rmdir(dir) != 0) {
        perror("rmdir synthetic world directory");
        result = 1;
    }
    free(root);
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
    CHECK(test_quad_rasterizer() == 0);
    CHECK(test_ppm_and_bfi_text() == 0);
    CHECK(test_clipped_glyph_and_degenerate_quad() == 0);
    CHECK(test_blend_modes() == 0);
    CHECK(test_world_render_npc_and_panels() == 0);
    printf("RENDER_DIGEST=0x%016llx\n", (unsigned long long)d_ren);
    return 0;
}
