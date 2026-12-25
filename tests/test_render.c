/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "core/core.h"
#include "fmt/fmt_img.h"
#include "render/render.h"
#include "render/band_pool.h"
#include "render/display_layout.h"
#include "render/xbr_cpu.h"
#include "render/xbr_shader_src.h"
#include "sim/world.h"
#include "ui/world_render.h"
#include "ui/side_borders.h"
#include "vfs/vfs.h"

#define CHECK(cond)                                             \
    do {                                                        \
        if (!(cond)) {                                          \
            fprintf(stderr, "%s:%d: check failed: %s\n",        \
                    __FILE__, __LINE__, #cond);                 \
            return 1;                                           \
        }                                                       \
    } while (0)

static void free_world_fg_scratch(struct inq_world *w)
{
    if (w && w->prewarm_worker && w->prewarm_worker_free) {
        w->prewarm_worker_free(w->prewarm_worker);
        w->prewarm_worker = NULL;
        w->prewarm_worker_free = NULL;
    }
    if (w && w->fg_scratch && w->fg_scratch_free) {
        w->fg_scratch_free(w->fg_scratch);
        w->fg_scratch = NULL;
        w->fg_scratch_free = NULL;
    }
}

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

    static const char dirs[] = "tex\0local/fnt";
    static const char names[] = "hero.tga\0mask.bmp\0loiter.tga\0nosferatu.bmp";
    const struct {
        const uint8_t *raw;
        uint32_t len;
        uint32_t name_off;
        uint32_t dir_off;
    } files[] = {
        { tga, sizeof tga, 0u, 0u },
        { bmp, sizeof bmp, sizeof "hero.tga", 0u },
        { tga, sizeof tga, sizeof "hero.tga" + sizeof "mask.bmp", 0u },
        { bmp, sizeof bmp, sizeof "hero.tga" + sizeof "mask.bmp" + sizeof "loiter.tga",
          sizeof "tex" },
    };
    enum {
        file_count = sizeof files / sizeof files[0],
        payload_size = 2u * sizeof tga + 2u * sizeof bmp,
    };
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
        put_u32_le(record, files[i].dir_off);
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
    CHECK_PIPELINE(hero.cache_id != 0u);
    uint64_t hero_cache_id = hero.cache_id;
    CHECK_PIPELINE(inq_render_cache_load_vfs(cache, vfs, "tex/mask.bmp", true, &mask)
                   == INQ_FMT_OK);
    inq_img_cache_stats(cache, &before);
    CHECK_PIPELINE(inq_render_cache_load_vfs(cache, vfs, "tex/hero.tga", false, &hero)
                   == INQ_FMT_OK);
    CHECK_PIPELINE(hero.cache_id == hero_cache_id);
    inq_img_cache_stats(cache, &after);
    CHECK_PIPELINE(after.hits > before.hits);
    char norm[INQ_FMT_PATH_MAX];
    size_t norm_len = 0u;
    uint64_t key = 0u;
    struct inq_surface_view keyed;
    CHECK_PIPELINE(inq_render_cache_key("tex/hero.tga", false, norm, &norm_len, &key));
    CHECK_PIPELINE(inq_render_cache_load_vfs_keyed(cache, vfs, norm, norm_len, key,
                                                   false, &keyed) == INQ_FMT_OK);
    CHECK_PIPELINE(keyed.cache_id == hero.cache_id && keyed.w == hero.w && keyed.h == hero.h);
    for (size_t y = 0u; y < hero.h; ++y) {
        CHECK_PIPELINE(memcmp(keyed.rgba + y * keyed.stride_bytes,
                              hero.rgba + y * hero.stride_bytes, (size_t)hero.w * 4u) == 0);
    }
    CHECK_PIPELINE(inq_render_cache_key("tex/mask.bmp", false, norm, &norm_len, &key));
    inq_img_cache_stats(cache, &before);
    CHECK_PIPELINE(inq_render_cache_load_vfs_keyed(cache, vfs, norm, norm_len, key,
                                                   false, &keyed) == INQ_FMT_OK);
    inq_img_cache_stats(cache, &after);
    CHECK_PIPELINE(after.misses > before.misses && keyed.cache_id != 0u && keyed.rgba != NULL);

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
    const struct inq_surface_view sprite = { texels, 4u, 4u, 16u, 0u };
    const struct inq_surface_view bad_stride = { texels, 4u, 4u, 15u, 0u };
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
    const struct inq_surface_view atlas = { atlas_pixels, 8u, 8u, 32u, 0u };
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
    const struct inq_surface_view atlas = { atlas_pixels, 4u, 2u, 16u, 0u };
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
          { 255u, 128u, 64u, 255u }, { 255u, 164u, 116u, 255u }, 255u },
        { INQ_BLEND_COLORKEY, { 100u, 150u, 200u, 90u },
          { 255u, 0u, 255u, 255u }, { 100u, 150u, 200u, 90u }, 255u },
        { INQ_BLEND_COLORKEY, { 100u, 150u, 200u, 90u },
          { 250u, 4u, 252u, 255u }, { 100u, 150u, 200u, 90u }, 255u },
        { INQ_BLEND_COLORKEY, { 100u, 150u, 200u, 90u },
          { 200u, 100u, 50u, 128u }, { 150u, 125u, 125u, 173u }, 255u },
        { INQ_BLEND_MODULATE, { 100u, 150u, 200u, 90u },
          { 200u, 100u, 50u, 128u }, { 78u, 59u, 39u, 90u }, 255u }
    };
    const int32_t quad[] = { 2, 0, 3, 0, 2, 1, 3, 1 };
    int result = 1;
    struct inq_scene *scene = calloc(1u, sizeof *scene);
    struct inq_sw_fb fb = { 0 };

    CHECK_PIPELINE(scene != NULL);
    CHECK_PIPELINE(inq_sw_fb_create(&fb, 4u, 2u));
    for (size_t i = 0u; i < sizeof cases / sizeof cases[0]; ++i) {
        const struct inq_surface_view sprite = { cases[i].texel, 1u, 1u, 4u, 0u };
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
    struct inq_ani_frame idle = { .path = "tex/hero.tga" };
    struct inq_ani_frame walk = { .path = "tex/mask.bmp" };
    struct inq_lgfx_widget journal_widgets[] = {
        { .name = "questbook_btn", .primary_anim_idx = 0 },
        { .name = "notebook_btn", .primary_anim_idx = 1 },
        { .name = "provebook_btn", .primary_anim_idx = 2 },
        { .name = "prevpage_btr", .primary_anim_idx = 3 },
        { .name = "nextpage_btr", .primary_anim_idx = 4 },
    };
    struct inq_ani journal_anims[] = {
        { .enabled = true, .box = { 212, 126, 41, 21 }, .frames = &idle, .frame_count = 1u },
        { .enabled = true, .box = { 253, 126, 46, 21 }, .frames = &idle, .frame_count = 1u },
        { .enabled = true, .box = { 299, 126, 55, 21 }, .frames = &idle, .frame_count = 1u },
        { .enabled = true, .box = { 457, 554, 30, 24 }, .frames = &idle, .frame_count = 1u },
        { .enabled = true, .box = { 531, 555, 29, 24 }, .frames = &idle, .frame_count = 1u },
    };
    struct inq_lgfx_widget dialogue_widgets[] = {
        { .name = "dialogbox_ca_sb", .primary_anim_idx = 0 },
        { .name = "dialogbox_btnup_sb", .primary_anim_idx = 1 },
        { .name = "dialogbox_btndn_sb", .primary_anim_idx = 2 },
    };
    struct inq_ani dialogue_anims[] = {
        { .enabled = true, .box = { 258, 114, 510, 418 }, .frames = &idle, .frame_count = 1u },
        { .enabled = true, .box = { 768, 139, 33, 40 }, .frames = &idle, .frame_count = 1u },
        { .enabled = true, .box = { 769, 477, 33, 40 }, .frames = &idle, .frame_count = 1u },
    };
    enum {
        JOURNAL_WIDGET_COUNT = sizeof journal_widgets / sizeof journal_widgets[0],
        DIALOGUE_WIDGET_COUNT = sizeof dialogue_widgets / sizeof dialogue_widgets[0],
        DIALOGUE_ROW_HEIGHT = 18,
    };
    struct inq_lgfx_node panels[] = {
        {
            .name = "framebtns_uic", .widgets = widgets, .widget_count = TAB_COUNT,
            .anims = anims, .anim_count = TAB_COUNT,
        },
        {
            .name = "journal_uic", .widgets = journal_widgets, .widget_count = JOURNAL_WIDGET_COUNT,
            .anims = journal_anims, .anim_count = JOURNAL_WIDGET_COUNT,
        },
        {
            .name = "dialogbox_uic", .widgets = dialogue_widgets, .widget_count = DIALOGUE_WIDGET_COUNT,
            .anims = dialogue_anims, .anim_count = DIALOGUE_WIDGET_COUNT,
        },
    };
    struct inq_bfi_glyph glyphs[] = {
        { .codepoint = ' ', .width_b = 2 },
        { .codepoint = 'A', .u2 = 1.0f, .v2 = 1.0f, .width_b = 4,
          .rect_right = 4, .rect_bottom = 4 },
    };
    struct inq_world_quest quest = { .id = "Q1", .state = 1u };
    struct inq_quest_def quest_def = { .id = "Q1", .title = "Test Quest", .desc = "Details" };
    struct inq_world_note note = { .id = "N1" };
    struct inq_note_def note_def = { .id = "N1", .text = "A clue." };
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
    struct inq_ani_frame death_frames[] = {
        { .path = "tex/hero.tga" },
        { .path = "tex/mask.bmp" },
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
    w->container_obj_index = -1;
    w->trade_npc_index = -1;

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
    chr->slot_count = 40u;
    chr->slots = calloc(chr->slot_count, sizeof *chr->slots);
    CHECK_PIPELINE(chr->slots != NULL);
    chr->slots[6] = (struct inq_chr_slot){
        .present = true, .ani = { .frames = &idle, .frame_count = 1u },
    };
    chr->slots[14] = (struct inq_chr_slot){
        .present = true, .ani = { .frames = &walk, .frame_count = 1u },
    };

    w->has_ui_gfx = true;
    w->ui_gfx.children = panels;
    w->ui_gfx.child_count = sizeof panels / sizeof panels[0];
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
        int32_t sx = box[0] + box[2] / 2 - 112;
        int32_t sy = box[1] + box[3] / 2 - 84;
        CHECK_PIPELINE(inq_world_panel_tab_at(w, 800u, 600u, sx, sy) == tab_defs[i].tab);
    }
    CHECK_PIPELINE(inq_world_panel_tab_at(w, 800u, 600u, 10, 10) == 0);
    for (size_t i = 0u; i < JOURNAL_WIDGET_COUNT; ++i) {
        const int32_t *box = journal_anims[i].box;
        int32_t sx = box[0] + box[2] / 2 - 112;
        int32_t sy = box[1] + box[3] / 2 - 84;
        CHECK_PIPELINE(inq_world_journal_btn_at(w, 800u, 600u, sx, sy) == (int32_t)i);
    }
    CHECK_PIPELINE(inq_world_journal_btn_at(w, 800u, 600u, 10, 10) == -1);

    scene = malloc(sizeof *scene);
    CHECK_PIPELINE(scene != NULL);
    CHECK_PIPELINE(inq_sw_fb_create(&fb, 800u, 600u));
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    /* The translucent gold center is composited over the darker item marker. */
    CHECK_PIPELINE(pixel_is(&fb, 120u, 120u, (struct inq_rgba8){ 228u, 189u, 68u, 255u }));
    CHECK_PIPELINE(pixel_is(&fb, 200u, 200u, (struct inq_rgba8){ 0u, 0u, 0u, 255u }));
    uint64_t d_idle = inq_sw_fb_digest(&fb);
    w->npcs[0].x += 8;
    w->cam_x += 4;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    uint64_t cached_digest = inq_sw_fb_digest(&fb);
    free_world_fg_scratch(w);
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    CHECK_PIPELINE(inq_sw_fb_digest(&fb) == cached_digest);
    w->npcs[0].x -= 8;
    w->cam_x -= 4;
    w->npcs[0].moving = true;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    uint64_t d_walk = inq_sw_fb_digest(&fb);
    /* Compact CHRs walk in slot d, whose first frame also supplies idle. */
    CHECK_PIPELINE(d_idle == d_walk);
    struct inq_ani_frame compact_walk[] = { idle, walk };
    chr->slots[6].ani.frames = compact_walk;
    chr->slots[6].ani.frame_count = 2u;
    uint64_t compact_phase0 = inq_world_visible_anim_hash(w, 800u, 600u);
    w->tick = 4u;
    CHECK_PIPELINE(inq_world_visible_anim_hash(w, 800u, 600u) != compact_phase0);
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    CHECK_PIPELINE(inq_sw_fb_digest(&fb) != d_walk);
    w->tick = 0u;

    chr->slots[6].ani.frames = loiter_frames;
    chr->slots[6].ani.frame_count = 2u;
    w->npcs[0].moving = false;
    w->tick = 8u;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    CHECK_PIPELINE(!pixel_is(&fb, 300u, 305u, (struct inq_rgba8){ 0u, 0u, 0u, 255u }));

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
    w->font_main = (struct inq_bfi_font){
        .glyphs = glyphs, .glyph_count = sizeof glyphs / sizeof glyphs[0],
        .line_gap = DIALOGUE_ROW_HEIGHT, .default_char = 'A',
    };
    w->has_font_main = true;

    CHECK_PIPELINE(inq_world_trade_action_btn_at(NULL, 800u, 600u, 150, 450) ==
                   INQ_TRADE_BTN_NONE);
    CHECK_PIPELINE(inq_world_trade_action_btn_at(w, 800u, 600u, 182, 455) ==
                   INQ_TRADE_BTN_REPAIR);
    CHECK_PIPELINE(inq_world_trade_action_btn_at(w, 800u, 600u, 374, 455) ==
                   INQ_TRADE_BTN_IDENTIFY);
    CHECK_PIPELINE(inq_world_trade_action_btn_at(w, 800u, 600u, 465, 455) ==
                   INQ_TRADE_BTN_STEAL);
    CHECK_PIPELINE(inq_world_trade_action_btn_at(w, 800u, 600u, 592, 455) ==
                   INQ_TRADE_BTN_EXIT);
    CHECK_PIPELINE(inq_world_trade_action_btn_at(w, 800u, 600u, 400, 300) ==
                   INQ_TRADE_BTN_NONE);
    {
        const struct inq_world_inv_item saved_item = w->inventory[0];
        const size_t saved_count = w->inventory_count;
        const int32_t saved_trade_npc_index = w->trade_npc_index;
        const uint8_t saved_trade_mode = w->trade_mode;
        const uint32_t saved_shop_type_mask = w->npcs[0].shop_type_mask;
        enum { IDENTIFY, SELL, INVENTORY, VIEW_COUNT };
        enum { MASKED_A, MASKED_B, IDENTIFIED, REMASKED, PASS_COUNT };
        uint64_t digests[PASS_COUNT][VIEW_COUNT];

        w->inventory[0] = (struct inq_world_inv_item){
            .item_id = "secret_relic", .vis_name = "SecretRelicAlpha",
            .count = 1u, .unidentified = true, .unidentified_count = 1u,
        };
        w->inventory_count = 1u;
        w->trade_npc_index = 0;
        w->npcs[0].shop_type_mask = 1u;

        for (size_t pass = 0u; pass < PASS_COUNT; ++pass) {
            if (pass == MASKED_B)
                strcpy(w->inventory[0].vis_name, "TotallyOtherNameOmega");
            w->inventory[0].unidentified = pass != IDENTIFIED;
            w->inventory[0].unidentified_count = pass != IDENTIFIED ? 1u : 0u;

            for (size_t view = 0u; view < VIEW_COUNT; ++view) {
                const bool trade_active = view != INVENTORY;
                const int32_t active_screen = view == INVENTORY ? 1 : 0;
                const int32_t ui_screen = trade_active ? 7 : active_screen;
                w->trade_mode = view == IDENTIFY ? 2u : 0u;
                inq_world_render_scene(scene, w, 800u, 600u, 100, 100, ui_screen,
                                       false, 0, NULL, NULL);
                CHECK_PIPELINE(scene->overflow_count == 0u);
                CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
                digests[pass][view] = inq_sw_fb_digest(&fb);
            }
        }

        w->npcs[0].shop_type_mask = saved_shop_type_mask;
        w->trade_mode = saved_trade_mode;
        w->trade_npc_index = saved_trade_npc_index;
        w->inventory_count = saved_count;
        w->inventory[0] = saved_item;

        for (size_t view = 0u; view < VIEW_COUNT; ++view)
            CHECK_PIPELINE(digests[REMASKED][view] == digests[MASKED_B][view]);
        CHECK_PIPELINE(digests[MASKED_B][IDENTIFY] == digests[MASKED_A][IDENTIFY]);
        CHECK_PIPELINE(digests[MASKED_B][SELL] == digests[MASKED_A][SELL]);
        CHECK_PIPELINE(digests[MASKED_B][INVENTORY] == digests[MASKED_A][INVENTORY]);
        CHECK_PIPELINE(digests[IDENTIFIED][IDENTIFY] != digests[MASKED_A][IDENTIFY]);
        CHECK_PIPELINE(digests[IDENTIFIED][SELL] != digests[MASKED_A][SELL]);
        CHECK_PIPELINE(digests[IDENTIFIED][INVENTORY] != digests[MASKED_A][INVENTORY]);

        struct inq_item_def stock_item = {
            .name = "sword", .type = 1u, .price = 40, .max_durability = 10,
        };
        struct inq_world_script_var stock_flags[] = {
            { .scope = "$sh:merchant", .name = "sword", .value = 2 },
            { .scope = "$sw:merchant", .name = "sword", .value = 1 },
            { .scope = "$sd:merchant", .name = "sword", .value = 6 },
            { .scope = "$sr:merchant", .name = "sword", .value = 0 },
        };
        const struct inq_itm_db saved_itm_db = w->itm_db;
        const bool saved_has_itm_db = w->has_itm_db;
        struct inq_world_script_var *const saved_flags = w->script_flags;
        const size_t saved_flag_count = w->script_flag_count;
        const size_t saved_flag_cap = w->script_flag_cap;
        char saved_npc_id[sizeof w->npcs[0].id];
        memcpy(saved_npc_id, w->npcs[0].id, sizeof saved_npc_id);

        strcpy(w->npcs[0].id, "merchant");
        static const char *const prefixes[] = { "$sh:", "$sw:", "$sd:", "$sr:" };
        for (size_t k = 0u; k < 4u; ++k) {
            CHECK_PIPELINE(inq_world_trade_npc_scope(w, &w->npcs[0], prefixes[k],
                stock_flags[k].scope, sizeof stock_flags[k].scope));
        }
        w->npcs[0].shop_type_mask = 1u << stock_item.type;
        w->trade_npc_index = 0;
        w->trade_mode = 0u;
        w->itm_db = (struct inq_itm_db){ .items = &stock_item, .count = 1u };
        w->has_itm_db = true;
        w->script_flags = stock_flags;
        w->script_flag_count = sizeof stock_flags / sizeof stock_flags[0];
        w->script_flag_cap = w->script_flag_count;

        uint64_t stock_digests[4];
        bool stock_rendered[4];
        for (size_t pass = 0u; pass < 4u; ++pass) {
            stock_flags[1].value = pass == 0u ? 1 : 2;
            stock_flags[2].value = pass == 3u ? 7 : 6;
            stock_flags[3].value = pass == 2u ? 1 : 0;
            inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 7,
                                   false, 0, NULL, NULL);
            stock_rendered[pass] = scene->overflow_count == 0u &&
                                   inq_sw_fb_render_scene(&fb, scene);
            stock_digests[pass] = inq_sw_fb_digest(&fb);
        }

        stock_flags[1].value = 1;
        stock_flags[2].value = 6;
        stock_flags[3].value = 0;
        const uint64_t buy_mode_digest = stock_digests[0];
        w->trade_mode = 3u;
        inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 7, false, 0, NULL, NULL);
        const bool steal_mode_rendered = scene->overflow_count == 0u &&
                                         inq_sw_fb_render_scene(&fb, scene);
        const uint64_t steal_mode_digest = inq_sw_fb_digest(&fb);

        w->script_flag_cap = saved_flag_cap;
        w->script_flag_count = saved_flag_count;
        w->script_flags = saved_flags;
        w->has_itm_db = saved_has_itm_db;
        w->itm_db = saved_itm_db;
        w->trade_mode = saved_trade_mode;
        w->trade_npc_index = saved_trade_npc_index;
        w->npcs[0].shop_type_mask = saved_shop_type_mask;
        memcpy(w->npcs[0].id, saved_npc_id, sizeof saved_npc_id);

        CHECK_PIPELINE(stock_rendered[0] && stock_rendered[1]);
        CHECK_PIPELINE(stock_digests[0] != stock_digests[1]);
        CHECK_PIPELINE(stock_rendered[2] && stock_rendered[3]);
        CHECK_PIPELINE(stock_digests[2] != stock_digests[3]);
        CHECK_PIPELINE(stock_rendered[0] && steal_mode_rendered &&
                       steal_mode_digest != buy_mode_digest);

        const struct inq_world_inv_item saved_second_item = w->inventory[1];
        w->trade_npc_index = 0;
        w->trade_mode = 0u;
        w->npcs[0].shop_type_mask = 1u << stock_item.type;
        w->itm_db = (struct inq_itm_db){ .items = &stock_item, .count = 1u };
        w->has_itm_db = true;
        w->inventory[0] = (struct inq_world_inv_item){ .item_id = "SwordA", .count = 1u };
        w->inventory[1] = (struct inq_world_inv_item){ .item_id = "PotionA", .count = 1u };
        w->inventory_count = 2u;

        CHECK_PIPELINE(inq_world_trade_stock_count(w) == 1u);
        CHECK_PIPELINE(inq_world_trade_buy_start(w, 5) == 0u);
        CHECK_PIPELINE(inq_world_trade_buy_row_at(w, 800u, 600u, 5, 150, 182) == 0);
        CHECK_PIPELINE(inq_world_trade_sell_row_at(w, 800u, 600u, 5, 450, 182) == 1);
        inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 7, false, 5, NULL, NULL);
        CHECK_PIPELINE(scene->overflow_count == 0u);
        CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
        const uint64_t digest_5 = inq_sw_fb_digest(&fb);
        inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 7, false, 1, NULL, NULL);
        CHECK_PIPELINE(scene->overflow_count == 0u);
        CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
        const uint64_t digest_1 = inq_sw_fb_digest(&fb);

        w->inventory[0] = saved_item;
        w->inventory[1] = saved_second_item;
        w->inventory_count = saved_count;
        w->trade_npc_index = saved_trade_npc_index;
        w->trade_mode = saved_trade_mode;
        w->npcs[0].shop_type_mask = saved_shop_type_mask;
        w->itm_db = saved_itm_db;
        w->has_itm_db = saved_has_itm_db;
        CHECK_PIPELINE(digest_5 == digest_1);
    }

    {
        /* Container panel (chestbg_uic). */
        const int32_t saved_container_obj_index = w->container_obj_index;
        const size_t saved_object_count = w->object_count;
        const struct inq_world_object saved_object = w->objects[0];
        const size_t saved_ground_item_count = w->ground_item_count;
        const struct inq_world_item saved_ground_item = w->ground_items[0];
        const size_t saved_inventory_count = w->inventory_count;
        void *saved_inventory = malloc(sizeof w->inventory);
        CHECK_PIPELINE(saved_inventory != NULL);
        memcpy(saved_inventory, w->inventory, sizeof w->inventory);
        const struct inq_itm_db saved_itm_db = w->itm_db;
        const bool saved_has_itm_db = w->has_itm_db;
        const bool saved_has_level_map = w->has_level_map;
        struct inq_item_def defs[] = {
            { .name = "ChestSword", .vis_name = "Secret Blade", .type = 1u,
              .dif_of_ident = 10, .flags = 0u },
        };

        w->objects[0] = (struct inq_world_object){
            .kind = INQ_OBJ_CONTAINER, .x = w->player_x, .y = w->player_y,
            .opened = true, .map_index = 0u,
        };
        w->object_count = 1u;
        w->ground_items[0] = (struct inq_world_item){
            .kind = 1u, .count = 1u, .collected = false,
            .x = w->player_x, .y = w->player_y,
            .item_id = "ChestSword", .vis_name = "Secret Blade",
        };
        w->ground_item_count = 1u;
        w->container_obj_index = 0;
        w->itm_db = (struct inq_itm_db){ .items = defs, .count = 1u };
        w->has_itm_db = true;
        w->has_level_map = false;

        w->inventory[0] = (struct inq_world_inv_item){ .item_id = "SwordA", .count = 1u };
        w->inventory[1] = (struct inq_world_inv_item){ .item_id = "PotionA", .count = 1u };
        w->inventory_count = 2u;

        const int32_t take_all = inq_world_container_action_btn_at(w, 800u, 600u, 180, 455);
        const int32_t close = inq_world_container_action_btn_at(w, 800u, 600u, 550, 455);
        const int32_t outside = inq_world_container_action_btn_at(w, 800u, 600u, 10, 10);
        const size_t take_start = inq_world_container_take_start(w, 5);
        const int32_t take_row = inq_world_container_take_row_at(w, 800u, 600u, 5, 150, 182);
        const int32_t store_row = inq_world_container_store_row_at(w, 800u, 600u, 5, 450, 182);

        inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 9, false, 0, NULL, NULL);
        const bool mask_a_rendered = scene->overflow_count == 0u && inq_sw_fb_render_scene(&fb, scene);
        const uint64_t mask_a = inq_sw_fb_digest(&fb);
        strcpy(w->ground_items[0].vis_name, "Another Name");
        defs[0].vis_name = "Revealed Sword";
        inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 9, false, 0, NULL, NULL);
        const bool mask_b_rendered = scene->overflow_count == 0u && inq_sw_fb_render_scene(&fb, scene);
        const uint64_t mask_b = inq_sw_fb_digest(&fb);

        defs[0].dif_of_ident = 0;
        inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 9, false, 0, NULL, NULL);
        const bool mask_id_rendered = scene->overflow_count == 0u && inq_sw_fb_render_scene(&fb, scene);
        const uint64_t mask_id = inq_sw_fb_digest(&fb);
        defs[0].dif_of_ident = 10;

        inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 9, false, 5, NULL, NULL);
        const bool rendered_5 = scene->overflow_count == 0u && inq_sw_fb_render_scene(&fb, scene);
        const uint64_t digest_5 = inq_sw_fb_digest(&fb);
        inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 9, false, 1, NULL, NULL);
        const bool rendered_1 = scene->overflow_count == 0u && inq_sw_fb_render_scene(&fb, scene);
        const uint64_t digest_1 = inq_sw_fb_digest(&fb);

        w->container_obj_index = saved_container_obj_index;
        w->objects[0] = saved_object;
        w->object_count = saved_object_count;
        w->ground_items[0] = saved_ground_item;
        w->ground_item_count = saved_ground_item_count;
        memcpy(w->inventory, saved_inventory, 2u * sizeof w->inventory[0]);
        free(saved_inventory);
        w->inventory_count = saved_inventory_count;
        w->itm_db = saved_itm_db;
        w->has_itm_db = saved_has_itm_db;
        w->has_level_map = saved_has_level_map;

        CHECK_PIPELINE(take_all == INQ_CONTAINER_BTN_TAKE_ALL);
        CHECK_PIPELINE(close == INQ_CONTAINER_BTN_CLOSE);
        CHECK_PIPELINE(outside == INQ_CONTAINER_BTN_NONE);
        CHECK_PIPELINE(take_start == 0u);
        CHECK_PIPELINE(take_row == 0);
        CHECK_PIPELINE(store_row == 1);
        CHECK_PIPELINE(mask_a_rendered && mask_b_rendered && mask_b == mask_a);
        CHECK_PIPELINE(mask_id_rendered && mask_id != mask_a);
        CHECK_PIPELINE(rendered_5 && rendered_1 && digest_5 == digest_1);
    }

    w->quest_db = (struct inq_quest_db){ .items = &quest_def, .count = 1u };
    w->note_db = (struct inq_note_db){ .items = &note_def, .count = 1u };
    w->has_quest_db = true;
    w->has_note_db = true;
    w->quests = &quest;
    w->quest_count = 1u;
    w->notes = &note;
    w->note_count = 1u;
    for (uint8_t tab = 0u; tab < 3u; ++tab) {
        w->journal_tab = tab;
        inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 2, false, 0, NULL, NULL);
        CHECK_PIPELINE(scene->overflow_count == 0u);
        CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    }

    w->journal_tab = 0u;
    quest_def.desc =
        "A\nA\nA\nA\nA\nA\nA\nA\nA\nA\nA\nA\nA\nA\nA\n"
        "AAAA AAAA\nAAAA AAAA\nAAAA AAAA\nAAAA AAAA\nAAAA AAAA\n"
        "AAAA AAAA\nAAAA AAAA\nAAAA AAAA\nAAAA AAAA\nAAAA AAAA\n"
        "AAAA AAAA\nAAAA AAAA\nAAAA AAAA\nAAAA AAAA\nAAAA AAAA\n";
    int32_t jdm = inq_world_journal_detail_max_scroll(w, 800u, 600u, 0);
    CHECK_PIPELINE(jdm > 0);
    CHECK_PIPELINE(inq_world_journal_detail_page_lines(w, 800u, 600u, 0) > 0);
    w->journal_detail_scroll = 0;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 2, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    uint64_t d_j0 = inq_sw_fb_digest(&fb);
    w->journal_detail_scroll = jdm;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 2, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    uint64_t d_jmax = inq_sw_fb_digest(&fb);
    CHECK_PIPELINE(d_j0 != d_jmax);
    quest_def.desc = "Details";
    w->journal_detail_scroll = 0;

    struct inq_world_dlg_choice dialogue_choices[24];
    char welcome[] = "Welcome.";
    char hello[] = "Hello.";
    char first_option[] = "First option";
    char second_option[] = "Second option";
    w->dlg.choices = dialogue_choices;
    w->dlg.choice_cap = sizeof(dialogue_choices) / sizeof(dialogue_choices[0]);
    w->dlg.active = true;
    strcpy(w->dlg.npc_name, "Sheriff");
    w->dlg.history[0] = (struct inq_world_dlg_line){ .text = welcome };
    w->dlg.history[1] = (struct inq_world_dlg_line){ .is_player = true, .text = hello };
    w->dlg.history_count = 2u;
    w->dlg.choices[0] = (struct inq_world_dlg_choice){ .text = first_option };
    w->dlg.choices[1] = (struct inq_world_dlg_choice){ .text = second_option };
    w->dlg.choice_count = 2u;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 6, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    uint64_t d_dlg = inq_sw_fb_digest(&fb);
    CHECK_PIPELINE(d_dlg != 0u);
    for (size_t i = 1u; i < DIALOGUE_WIDGET_COUNT; ++i) {
        const int32_t *box = dialogue_anims[i].box;
        int32_t sx = (box[0] + box[2] / 2) * 800 / 1024;
        int32_t sy = (box[1] + box[3] / 2) * 600 / 768;
        CHECK_PIPELINE(inq_world_dialogue_choice_at(w, 800u, 600u, sx, sy) == -(int32_t)i - 1);
    }
    const int32_t *area = dialogue_anims[0].box;
    int32_t choice_x = 300 * 800 / 1024;
    int32_t area_top = area[1] * 600 / 768;
    int32_t area_h = (area[3] * 600 + 384) / 768;
    int32_t bottom = area_top + area_h - 10;
    int32_t min_ch = area_h * 22 / 100;
    int32_t total_ch = 2 * (DIALOGUE_ROW_HEIGHT + 2);
    if (total_ch < min_ch)
        total_ch = min_ch;
    int32_t choice_y = bottom - total_ch + DIALOGUE_ROW_HEIGHT / 2;
    CHECK_PIPELINE(inq_world_dialogue_choice_at(w, 800u, 600u, choice_x, choice_y) == 0);
    CHECK_PIPELINE(inq_world_dialogue_choice_at(w, 800u, 600u,
                                              choice_x, choice_y + DIALOGUE_ROW_HEIGHT + 2) == 1);
    CHECK_PIPELINE(inq_world_dialogue_choice_at(w, 800u, 600u, 10, 10) == -1);

    CHECK_PIPELINE(inq_world_dialogue_max_scroll(w, 800u, 600u) == 0);
    w->dlg.history_count = 30u;
    char dialogue_history_text[30][32];
    for (size_t i = 0u; i < w->dlg.history_count; ++i) {
        w->dlg.history[i] = (struct inq_world_dlg_line){ .text = dialogue_history_text[i] };
        snprintf(dialogue_history_text[i], sizeof dialogue_history_text[i],
                 "Line %zu %s", i, i < 15u ? "A" : "AAAA AAAA");
    }
    int32_t max_scroll = inq_world_dialogue_max_scroll(w, 800u, 600u);
    CHECK_PIPELINE(max_scroll > 0);
    w->dlg.scroll_offset = 0;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 6, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    uint64_t d_bot = inq_sw_fb_digest(&fb);
    w->dlg.scroll_offset = max_scroll;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 6, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    uint64_t d_top = inq_sw_fb_digest(&fb);
    w->dlg.scroll_offset = max_scroll + 5;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 6, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    uint64_t d_over = inq_sw_fb_digest(&fb);
    CHECK_PIPELINE(d_bot != d_top && d_top == d_over);
    CHECK_PIPELINE(w->dlg.scroll_offset == max_scroll + 5);

    w->dlg.history_count = 1u;
    char multiline_history[] =
        "A\nA\nA\nA\nA\nA\nA\nA\nA\nA\nA\nA\n"
        "AAAA AAAA\nAAAA AAAA\nAAAA AAAA\nAAAA AAAA\nAAAA AAAA\nAAAA AAAA\n"
        "AAAA AAAA\nAAAA AAAA\nAAAA AAAA\nAAAA AAAA\nAAAA AAAA\nAAAA AAAA\n";
    w->dlg.history[0] = (struct inq_world_dlg_line){ .text = multiline_history };
    int32_t single_max = inq_world_dialogue_max_scroll(w, 800u, 600u);
    CHECK_PIPELINE(single_max > 0);
    w->dlg.scroll_offset = 0;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 6, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    uint64_t d_single_bot = inq_sw_fb_digest(&fb);
    w->dlg.scroll_offset = single_max;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 6, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    uint64_t d_single_top = inq_sw_fb_digest(&fb);
    CHECK_PIPELINE(d_single_bot != d_single_top);

    w->dlg.scroll_offset = 0;
    w->dlg.history_count = 2u;
    w->dlg.history[0] = (struct inq_world_dlg_line){ .text = welcome };
    w->dlg.history[1] = (struct inq_world_dlg_line){ .is_player = true, .text = hello };

    char option[] = "Option";
    w->dlg.choice_count = w->dlg.choice_cap;
    for (size_t i = 0u; i < w->dlg.choice_count; ++i)
        w->dlg.choices[i] = (struct inq_world_dlg_choice){ .text = option };
    w->dlg.selected_choice = 0;
    size_t win_start, win_count;
    inq_world_dialogue_choice_window(w, 800u, 600u, &win_start, &win_count);
    CHECK_PIPELINE(win_start == 0u && win_count > 0u && win_count < w->dlg.choice_count);
    int32_t area_x = area[0] * 800 / 1024;
    int32_t area_w = (area[2] * 800 + 512) / 1024;
    int32_t btn_y = area_top + 10 + 8;
    int32_t next_cx = area_x + 12 + (area_w - 24) - 11;
    int32_t prev_cx = next_cx - 26;
    CHECK_PIPELINE(inq_world_dialogue_choice_at(w, 800u, 600u, prev_cx, btn_y) == -4);
    CHECK_PIPELINE(inq_world_dialogue_choice_at(w, 800u, 600u, next_cx, btn_y) == -5);
    total_ch = (int32_t)win_count * (DIALOGUE_ROW_HEIGHT + 2) - 2;
    if (total_ch < min_ch)
        total_ch = min_ch;
    choice_y = bottom - total_ch + DIALOGUE_ROW_HEIGHT / 2;
    CHECK_PIPELINE(inq_world_dialogue_choice_at(w, 800u, 600u, choice_x, choice_y) == 0);

    size_t last_choice = w->dlg.choice_count - 1u;
    w->dlg.selected_choice = (int32_t)last_choice;
    inq_world_dialogue_choice_window(w, 800u, 600u, &win_start, &win_count);
    CHECK_PIPELINE(win_start > 0u && last_choice >= win_start && last_choice < win_start + win_count);
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 6, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));

    w->dlg.choice_count = 2u;
    char multiline_option[] =
        "First line\nSecond line\nThird line\nFourth line\nFifth line\nSixth line\n"
        "Seventh line\nEighth line\nNinth line\nTenth line\nEleventh line\nTwelfth line";
    char second[] = "Second";
    w->dlg.choices[0] = (struct inq_world_dlg_choice){ .text = multiline_option };
    w->dlg.choices[1] = (struct inq_world_dlg_choice){ .text = second };
    w->dlg.selected_choice = 0;
    CHECK_PIPELINE(inq_world_dialogue_choice_window(w, 800u, 600u, &win_start, &win_count) >= 1u);
    CHECK_PIPELINE(win_start == 0u && win_count == 1u);
    CHECK_PIPELINE(inq_world_dialogue_choice_at(w, 800u, 600u, choice_x, bottom - 1) == 0);
    CHECK_PIPELINE(inq_world_dialogue_choice_at(w, 800u, 600u, choice_x, bottom) == -1);

    w->dlg.selected_choice = 1;
    inq_world_dialogue_choice_window(w, 800u, 600u, &win_start, &win_count);
    CHECK_PIPELINE(win_start == 1u && win_count == 1u);
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 6, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    w->dlg.selected_choice = 0;
    inq_world_render_scene(scene, w, 120u, 60u, 100, 100, 6, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_world_dialogue_choice_window(w, 120u, 60u, &win_start, &win_count) == 1u &&
                   win_count == 1u);
    inq_world_render_scene(scene, w, 20u, 10u, 100, 100, 6, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_world_dialogue_choice_window(w, 20u, 10u, &win_start, &win_count) == 0u &&
                   win_count == 0u);
    w->dlg.active = true;
    w->dlg.history_count = 1u;
    w->dlg.history[0] = (struct inq_world_dlg_line){ .text = welcome };
    w->dlg.choice_count = 1u;
    w->dlg.selected_choice = 0;
    char scrolling_option[] =
        "A\nA\nA\nA\nA\nA\nA\nA\nA\nA\nA\nA\nA\n"
        "AAAA AAAA\nAAAA AAAA\nAAAA AAAA\nAAAA AAAA\nAAAA AAAA\nAAAA AAAA\n"
        "AAAA AAAA\nAAAA AAAA\nAAAA AAAA\nAAAA AAAA\nAAAA AAAA\nAAAA AAAA\nAAAA AAAA\n";
    w->dlg.choices[0] = (struct inq_world_dlg_choice){ .text = scrolling_option };
    int32_t cs = inq_world_dialogue_max_scroll(w, 800u, 600u);
    CHECK_PIPELINE(cs > 0);
    w->dlg.scroll_offset = 0;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 6, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    uint64_t d_choice_top = inq_sw_fb_digest(&fb);
    w->dlg.scroll_offset = cs;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 6, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    uint64_t d_choice_bottom = inq_sw_fb_digest(&fb);
    CHECK_PIPELINE(d_choice_top != d_choice_bottom);

    char short_line[] = "A";
    char wide_line[] = "AAAA AAAA";
    w->dlg.history_count = 30u;
    for (size_t i = 0u; i < w->dlg.history_count; ++i) {
        w->dlg.history[i] = (struct inq_world_dlg_line){ .text = i < 15u ? short_line : wide_line };
    }
    int32_t both_max = inq_world_dialogue_max_scroll(w, 800u, 600u);
    CHECK_PIPELINE(both_max > cs);
    w->dlg.scroll_offset = 0;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 6, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    uint64_t d0 = inq_sw_fb_digest(&fb);
    w->dlg.scroll_offset = cs;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 6, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    uint64_t dc = inq_sw_fb_digest(&fb);
    w->dlg.scroll_offset = both_max;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 6, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    uint64_t dmax = inq_sw_fb_digest(&fb);
    CHECK_PIPELINE(d0 != dc && dc != dmax && d0 != dmax);

    w->dlg.history_count = 1u;
    w->dlg.scroll_offset = 0;
    const char *const openings[] = { "Alpha\n", "Beta\n" };
    uint64_t opening_digests[2];
    char choice_text[sizeof("Alpha\n") + 24u * (sizeof("Same line\n") - 1u)];
    w->dlg.choices[0].text = choice_text;
    for (size_t i = 0u; i < 2u; ++i) {
        strcpy(choice_text, openings[i]);
        for (size_t line = 0u; line < 24u; ++line)
            strcat(choice_text, "Same line\n");
        CHECK_PIPELINE(inq_world_dialogue_max_scroll(w, 800u, 600u) > 0);
        inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 6, false, 0, NULL, NULL);
        CHECK_PIPELINE(scene->overflow_count == 0u);
        CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
        opening_digests[i] = inq_sw_fb_digest(&fb);
    }
    CHECK_PIPELINE(opening_digests[0] != opening_digests[1]);

    w->has_ui_gfx = false;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 6, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    CHECK_PIPELINE(inq_world_dialogue_choice_at(w, 800u, 600u,
                                              (768 + 33 / 2) * 800 / 1024,
                                              (139 + 40 / 2) * 600 / 768) == -2);
    CHECK_PIPELINE(inq_world_dialogue_choice_at(w, 800u, 600u,
                                              (769 + 33 / 2) * 800 / 1024,
                                              (477 + 40 / 2) * 600 / 768) == -3);

    w->dlg.history_count = 0u;
    w->dlg.scroll_offset = 0;
    w->dlg.active = false;
    w->dlg.choices = NULL;
    w->dlg.choice_count = 0u;
    w->dlg.choice_cap = 0u;

    for (size_t i = 0u; i < JOURNAL_WIDGET_COUNT; ++i) {
        const int32_t *box = journal_anims[i].box;
        int32_t sx = box[0] + box[2] / 2 - 112;
        int32_t sy = box[1] + box[3] / 2 - 84;
        CHECK_PIPELINE(inq_world_journal_btn_at(w, 800u, 600u, sx, sy) == (int32_t)i);
    }
    for (uint8_t tab = 0u; tab < 3u; ++tab) {
        w->journal_tab = tab;
        inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 2, false, 0, NULL, NULL);
        CHECK_PIPELINE(scene->overflow_count == 0u);
        CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    }
    w->has_ui_gfx = true;

    w->journal_tab = 0u;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 2, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    uint64_t d_full = inq_sw_fb_digest(&fb);
    panels[1].widget_count = 2u;
    panels[1].anim_count = 2u;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 2, false, 0, NULL, NULL);
    panels[1].widget_count = JOURNAL_WIDGET_COUNT;
    panels[1].anim_count = JOURNAL_WIDGET_COUNT;
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    uint64_t d_partial = inq_sw_fb_digest(&fb);
    CHECK_PIPELINE(d_partial != d_full);

    struct inq_surface_view test_atlas;
    CHECK_PIPELINE(inq_render_cache_load_vfs(w->img_cache, w->vfs, "local/fnt/nosferatu.bmp",
                                            true, &test_atlas) == INQ_FMT_OK);
    /* Only the first row of the fixture atlas is opaque. */
    struct inq_bfi_glyph clipped_glyphs[] = {
        { .codepoint = 'A', .u2 = 1.0f, .v2 = 0.25f, .width_b = 4,
          .rect_right = 4, .rect_bottom = 20 },
        { .codepoint = 'B', .u2 = 1.0f, .v2 = 0.25f, .width_b = 4,
          .rect_right = 4, .rect_bottom = 4 },
    };
    const struct inq_bfi_font clipped_font = {
        .glyphs = clipped_glyphs, .glyph_count = sizeof clipped_glyphs / sizeof clipped_glyphs[0],
        .line_gap = 6,
    };
    const struct inq_rgba8 clear = { 0u, 0u, 0u, 255u };
    inq_scene_clear(scene, clear);
    inq_render_draw_bfi_text_clipped(scene, 0u, 0, &clipped_font, test_atlas,
                                     10, 10, 0, 20, "AB",
                                     (struct inq_rgba8){ 255u, 255u, 255u, 255u });
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    CHECK_PIPELINE(!pixel_is(&fb, 15u, 11u, clear));

    w->has_level_gfx = true;
    w->level_gfx.anims = door_anims;
    w->level_gfx.anim_count = 2u;
    w->level_gfx.widgets = &door_widget;
    w->level_gfx.widget_count = 1u;
    w->objects[1].opened = false;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    CHECK_PIPELINE(!pixel_is(&fb, 404u, 200u, (struct inq_rgba8){ 0u, 0u, 0u, 255u }));
    uint64_t d_closed = inq_sw_fb_digest(&fb);
    w->objects[1].opened = true;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    CHECK_PIPELINE(!pixel_is(&fb, 404u, 200u, (struct inq_rgba8){ 0u, 0u, 0u, 255u }));
    uint64_t d_open = inq_sw_fb_digest(&fb);
    CHECK_PIPELINE(d_closed != d_open);

    w->level_gfx.children = &bg_child;
    w->level_gfx.child_count = 1u;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    CHECK_PIPELINE(!pixel_is(&fb, 504u, 200u, (struct inq_rgba8){ 0u, 0u, 0u, 255u }));

    inq_world_combat_reset_player(w);
    w->hp = w->max_hp = 100;
    CHECK_PIPELINE(inq_world_add_inventory(w, "test_item", "Test Item", 1u));
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 1, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));

    const struct inq_bfi_font *font = &w->font_main;
    const int32_t step = inq_render_measure_bfi_height(font, 0, "M");
    CHECK_PIPELINE(step > 0);
    const int32_t text_y = 152 - 84;
    const int32_t ix = 204 - 112 + 10;
    const int32_t iy = text_y + 2 * step + step / 2;
    const int32_t right_x = 542 - 112;
    const int32_t eq_y = text_y + step + step / 2;
    CHECK_PIPELINE(inq_world_inv_row_at(w, 800u, 600u, 0, ix, iy) == 0);
    CHECK_PIPELINE(inq_world_inv_row_at(w, 800u, 600u, 8, ix, iy) == 0);
    CHECK_PIPELINE(inq_world_equip_slot_at(w, 800u, 600u, 0, right_x + 10, eq_y) == 0);
    CHECK_PIPELINE(inq_world_equip_slot_at(w, 800u, 600u, 0, ix, eq_y) == -1);

    CHECK_PIPELINE(inq_world_inv_action_btn_at(NULL, 800u, 600u, 190, 455) == INQ_INV_BTN_NONE);
    CHECK_PIPELINE(inq_world_inv_action_btn_at(w, 800u, 600u, 190, 455) == INQ_INV_BTN_REPAIR);
    CHECK_PIPELINE(inq_world_inv_action_btn_at(w, 800u, 600u, 400, 455) == INQ_INV_BTN_IDENTIFY);
    CHECK_PIPELINE(inq_world_inv_action_btn_at(w, 800u, 600u, 610, 455) == INQ_INV_BTN_ALCHEMY);
    CHECK_PIPELINE(inq_world_inv_action_btn_at(w, 800u, 600u, 10, 10) == INQ_INV_BTN_NONE);

    {
        const uint8_t saved_mode = w->inv_mode;
        const int32_t saved_alchemy_slot = w->alchemy_slot_a;
        const size_t saved_inventory_count = w->inventory_count;
        const size_t saved_flag_count = w->script_flag_count;
        const struct inq_itm_db saved_itm_db = w->itm_db;
        const bool saved_has_itm_db = w->has_itm_db;
        unsigned char saved_inventory[sizeof w->inventory[0] * 2u];
        unsigned char saved_weapon[sizeof w->equip[INQ_EQUIP_WEAPON]];
        memcpy(saved_inventory, w->inventory, sizeof saved_inventory);
        memcpy(saved_weapon, &w->equip[INQ_EQUIP_WEAPON], sizeof saved_weapon);
        const bool added_potion = inq_world_add_inventory(w, "Pot_Hea_k1", "Healing Potion", 1u);
        uint64_t digests[4];
        bool rendered = true;

        w->alchemy_slot_a = -1;
        for (uint8_t mode = 0u; mode < 4u; ++mode) {
            w->inv_mode = mode;
            inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 1, false, 0, NULL, NULL);
            const bool mode_rendered = scene->overflow_count == 0u && inq_sw_fb_render_scene(&fb, scene);
            rendered = rendered && mode_rendered;
            digests[mode] = inq_sw_fb_digest(&fb);
        }

        w->alchemy_slot_a = 1;
        inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 1, false, 0, NULL, NULL);
        const bool highlighted_rendered = scene->overflow_count == 0u && inq_sw_fb_render_scene(&fb, scene);
        const uint64_t highlighted_digest = inq_sw_fb_digest(&fb);
        const int32_t inv_row = inq_world_inv_row_at(w, 800u, 600u, 0, ix, iy);
        const int32_t equip_slot = inq_world_equip_slot_at(w, 800u, 600u, 0, right_x + 10, eq_y);

        struct inq_item_def sword_def = {
            .name = "Tesak", .vis_name = "Test Sword", .type = 2u,
            .max_durability = 20, .dif_of_repair = 1
        };
        w->itm_db = (struct inq_itm_db){ .items = &sword_def, .count = 1u };
        w->has_itm_db = true;
        w->inventory_count = 0u;
        const bool added_sword = inq_world_add_inventory(w, "Tesak", "Test Sword", 1u);
        const bool worn_sword = added_sword && inq_world_set_inv_durability(w, 0u, 10);
        memset(&w->equip[INQ_EQUIP_WEAPON], 0, sizeof w->equip[INQ_EQUIP_WEAPON]);
    memcpy(w->equip[INQ_EQUIP_WEAPON], "Tesak", sizeof "Tesak");
        inq_world_set_equip_durability(w, INQ_EQUIP_WEAPON, 0, 20);
        w->alchemy_slot_a = -1;
        w->inv_mode = 0u;
        inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 1, false, 0, NULL, NULL);
        const bool durability_rendered = scene->overflow_count == 0u && inq_sw_fb_render_scene(&fb, scene);
        const uint64_t d_dur = inq_sw_fb_digest(&fb);

        w->itm_db = saved_itm_db;
        w->has_itm_db = saved_has_itm_db;
        memcpy(&w->equip[INQ_EQUIP_WEAPON], saved_weapon, sizeof saved_weapon);
        memcpy(w->inventory, saved_inventory, sizeof saved_inventory);
        w->inventory_count = saved_inventory_count;
        w->script_flag_count = saved_flag_count;
        w->alchemy_slot_a = saved_alchemy_slot;
        w->inv_mode = saved_mode;

        CHECK_PIPELINE(saved_inventory_count == 1u && added_potion);
        CHECK_PIPELINE(rendered && highlighted_rendered && digests[0] != 0u);
        CHECK_PIPELINE(digests[1] != digests[0] && digests[2] != digests[0]);
        CHECK_PIPELINE(highlighted_digest != digests[0] && highlighted_digest != digests[3]);
        CHECK_PIPELINE(inv_row == 0 && equip_slot == 0);
        CHECK_PIPELINE(worn_sword && durability_rendered && d_dur != digests[0]);
    }

    w->stat_points = 3;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 4, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    const int32_t stat_x = right_x + 270 - 10;
    for (int32_t stat = 0; stat < 5; ++stat) {
        const int32_t stat_y = iy + stat * step;
        CHECK_PIPELINE(inq_world_stat_btn_at(w, 800u, 600u, stat_x, stat_y) == stat);
    }
    const int32_t sp0_y = text_y + step + step / 2;
    CHECK_PIPELINE(!w->has_font_small);
    w->has_font_main = false;
    CHECK_PIPELINE(inq_world_inv_row_at(w, 800u, 600u, 0, ix, iy) == -1);
    CHECK_PIPELINE(inq_world_equip_slot_at(w, 800u, 600u, 0, right_x + 10, eq_y) == -1);
    CHECK_PIPELINE(inq_world_spell_row_at(w, 800u, 600u, 0, ix, sp0_y) == -1);
    CHECK_PIPELINE(inq_world_stat_btn_at(w, 800u, 600u, stat_x, iy) == -1);
    w->has_font_main = true;
    w->stat_points = 0;
    CHECK_PIPELINE(inq_world_stat_btn_at(w, 800u, 600u, stat_x, iy) == -1);

    {
        struct inq_lgfx_widget stats_widgets[] = {
            { .name = "stats-up-strength_btr", .primary_anim_idx = 0 },
            { .name = "stats-up-dex_btr", .primary_anim_idx = 1 },
            { .name = "stats-up-int_btr", .primary_anim_idx = 2 },
            { .name = "stats-up-const_btr", .primary_anim_idx = 3 },
            { .name = "stats-up-speed_btr", .primary_anim_idx = 4 },
            { .name = "stats-name_dw", .primary_anim_idx = 5 },
            { .name = "stats-strength_dw", .primary_anim_idx = 6 },
            { .name = "stats-attrpoints_dw", .primary_anim_idx = 7 },
            { .name = "stats-skillstable-title_dw", .primary_anim_idx = 8 },
            { .name = "skillstable_ca_sb", .primary_anim_idx = 9 },
        };
        struct inq_ani stats_anims[] = {
            { .enabled = true, .box = { 328, 270, 17, 20 } },
            { .enabled = true, .box = { 328, 294, 17, 20 } },
            { .enabled = true, .box = { 328, 318, 17, 20 } },
            { .enabled = true, .box = { 328, 342, 17, 20 } },
            { .enabled = true, .box = { 328, 366, 17, 20 } },
            { .enabled = true, .box = { 210, 141, 168, 16 } },
            { .enabled = true, .box = { 299, 273, 26, 16 } },
            { .enabled = true, .box = { 556, 529, 25, 16 } },
            { .enabled = true, .box = { 629, 131, 168, 16 } },
            { .enabled = true, .box = { 597, 148, 241, 445 } },
        };
        struct inq_lgfx_node stats_node = {
            .name = "stats_uic",
            .widgets = stats_widgets,
            .widget_count = sizeof stats_widgets / sizeof stats_widgets[0],
            .anims = stats_anims,
            .anim_count = sizeof stats_anims / sizeof stats_anims[0],
        };
        struct inq_lgfx_node unislots_panel = {
            .name = "unislots_uic", .child_count = 1u, .children = &stats_node,
        };
        const int32_t expected_stats[] = { 0, 1, 3, 2, 4 };
        enum { STAT_BUTTON_COUNT = sizeof expected_stats / sizeof expected_stats[0] };
        int32_t center_x[STAT_BUTTON_COUNT];
        int32_t center_y[STAT_BUTTON_COUNT];

        w->ui_gfx.children = &unislots_panel;
        w->ui_gfx.child_count = 1u;
        w->stat_points = 3;
        for (size_t i = 0; i < STAT_BUTTON_COUNT; ++i) {
            const int32_t *box = stats_anims[i].box;
            center_x[i] = box[0] + box[2] / 2 - 112;
            center_y[i] = box[1] + box[3] / 2 - 84;
            CHECK_PIPELINE(inq_world_stat_btn_at(w, 800u, 600u,
                                                center_x[i], center_y[i]) == expected_stats[i]);
        }
        struct inq_lgfx_node partial_stats_node = stats_node;
        partial_stats_node.widget_count = 1u;
        partial_stats_node.anim_count = 1u;
        unislots_panel.children = &partial_stats_node;
        for (int32_t stat = 0; stat < STAT_BUTTON_COUNT; ++stat) {
            const int32_t stat_y = iy + stat * step;
            CHECK_PIPELINE(inq_world_stat_btn_at(w, 800u, 600u, stat_x, stat_y) == stat);
        }
        unislots_panel.children = &stats_node;
        w->has_font_main = false;
        CHECK_PIPELINE(inq_world_stat_btn_at(w, 800u, 600u, center_x[0], center_y[0]) == -1);
        w->has_font_main = true;
        CHECK_PIPELINE(inq_world_stat_btn_at(w, 800u, 600u, 100, 100) == -1);
        inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 4, false, 0, NULL, NULL);
        CHECK_PIPELINE(scene->overflow_count == 0u);
        CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));

        {
            char saved_name[sizeof w->player_name];
            memcpy(saved_name, w->player_name, sizeof saved_name);
            snprintf(w->player_name, sizeof w->player_name,
                     "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA");
            inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 4, false, 0, NULL, NULL);
            size_t name_glyphs = 0u;
            for (uint32_t ci = 0u; ci < scene->count; ++ci) {
                const struct inq_draw_cmd *cmd = &scene->cmds[ci];
                if (cmd->kind != INQ_DRAW_SPRITE || cmd->layer != 3u || cmd->y_sort_key != 30)
                    continue;
                struct inq_rect_i32 span = cmd->has_clip ? cmd->clip : cmd->dst;
                if (span.y >= 50 && span.y < 75 && span.x < 300) {
                    ++name_glyphs;
                    CHECK_PIPELINE(span.x >= 98 && (int64_t)span.x + span.w <= 266);
                }
            }
            CHECK_PIPELINE(name_glyphs > 0u);
            memcpy(w->player_name, saved_name, sizeof w->player_name);
        }

        w->stat_points = 0;
        CHECK_PIPELINE(inq_world_stat_btn_at(w, 800u, 600u, center_x[0], center_y[0]) == -1);

        w->ui_gfx.children = &stats_node;
        w->ui_gfx.child_count = 1u;
        w->stat_points = 1;
        CHECK_PIPELINE(inq_world_stat_btn_at(w, 800u, 600u, center_x[3], center_y[3]) == 2);

        w->stat_points = 0;
        w->ui_gfx.children = panels;
        w->ui_gfx.child_count = sizeof panels / sizeof panels[0];
    }

    {
        const size_t saved_flag_count = w->script_flag_count;
        const int32_t saved_smithing = inq_world_smithing_skill(w);
        const bool set_high = inq_world_set_skill(w, "smithing", 12);
        const bool had_smithing_flag = set_high && w->script_flag_count == saved_flag_count;
        inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 4, false, 0, NULL, NULL);
        const bool high_rendered = scene->overflow_count == 0u && inq_sw_fb_render_scene(&fb, scene);
        const uint64_t high_digest = inq_sw_fb_digest(&fb);

        const bool set_low = inq_world_set_skill(w, "smithing", 1);
        inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 4, false, 0, NULL, NULL);
        const bool low_rendered = scene->overflow_count == 0u && inq_sw_fb_render_scene(&fb, scene);
        const uint64_t low_digest = inq_sw_fb_digest(&fb);

        const bool restored = !had_smithing_flag || inq_world_set_skill(w, "smithing", saved_smithing);
        w->script_flag_count = saved_flag_count;
        CHECK_PIPELINE(set_high && set_low && restored);
        CHECK_PIPELINE(high_rendered && low_rendered && high_digest != low_digest);
    }

    {
        const size_t saved_flag_count = w->script_flag_count;
        size_t stealth_flag_index = 0u;
        int32_t saved_stealth = 0;
        for (; stealth_flag_index < saved_flag_count; ++stealth_flag_index) {
            const struct inq_world_script_var *flag = &w->script_flags[stealth_flag_index];
            if (strcasecmp(flag->scope, "$skill") == 0 && strcasecmp(flag->name, "stealth") == 0) {
                saved_stealth = flag->value;
                break;
            }
        }

        const bool set_high = inq_world_set_skill(w, "stealth", 16);
        inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 4, false, 0, NULL, NULL);
        const bool high_rendered = scene->overflow_count == 0u && inq_sw_fb_render_scene(&fb, scene);
        const uint64_t stealth_high = inq_sw_fb_digest(&fb);

        const bool set_low = inq_world_set_skill(w, "stealth", 1);
        inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 4, false, 0, NULL, NULL);
        const bool low_rendered = scene->overflow_count == 0u && inq_sw_fb_render_scene(&fb, scene);
        const uint64_t stealth_low = inq_sw_fb_digest(&fb);

        if (stealth_flag_index < saved_flag_count)
            w->script_flags[stealth_flag_index].value = saved_stealth;
        w->script_flag_count = saved_flag_count;
        CHECK_PIPELINE(set_high && set_low);
        CHECK_PIPELINE(high_rendered && low_rendered && stealth_high != stealth_low);
    }

    w->selected_spell = 3u;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 5, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    const uint64_t d_sp3 = inq_sw_fb_digest(&fb);
    w->selected_spell = 5u;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 5, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    const uint64_t d_sp5 = inq_sw_fb_digest(&fb);
    CHECK_PIPELINE(d_sp3 != d_sp5);
    CHECK_PIPELINE(inq_world_spell_row_at(w, 800u, 600u, 0, ix, sp0_y) == 0);
    CHECK_PIPELINE(inq_world_spell_row_at(w, 800u, 600u, 0, ix, sp0_y + 8 * step) == 8);
    CHECK_PIPELINE(inq_world_spell_row_at(w, 800u, 600u, 0, ix, sp0_y + 9 * step) == -1);

    {
        /* Reuse the backing buffer at the shorter viewport height. */
        struct inq_sw_fb short_fb = fb;
        short_fb.h = 220u;
        const int32_t text_y_220 = 152 * 220 / 768;
        const int32_t first_y = text_y_220 + step;
        const int32_t short_iy = text_y_220 + 2 * step + step / 2;
        const int32_t bottom = 545 * 220 / 768;
        CHECK_PIPELINE(first_y < bottom);
        const int32_t last_row = (bottom - 1 - first_y) / step;
        CHECK_PIPELINE(last_row < INQ_EQUIP_BELT && last_row < 8);
        const int32_t last_y = first_y + last_row * step;
        const int32_t y = last_y + (bottom - last_y) / 2;
        const int32_t ix_220 = 204 * 800 / 1024 + 10;
        const int32_t rx_220 = 542 * 800 / 1024 + 10;

        inq_world_render_scene(scene, w, 800u, 220u, 100, 100, 1, false, 0, NULL, NULL);
        CHECK_PIPELINE(scene->overflow_count == 0u);
        CHECK_PIPELINE(inq_sw_fb_render_scene(&short_fb, scene));
        const uint64_t eq_unscrolled = inq_sw_fb_digest(&short_fb);
        CHECK_PIPELINE(inq_world_equip_slot_at(w, 800u, 220u, 0, rx_220, y) == last_row);
        inq_world_render_scene(scene, w, 800u, 220u, 100, 100, 1, false, 64, NULL, NULL);
        CHECK_PIPELINE(scene->overflow_count == 0u);
        CHECK_PIPELINE(inq_sw_fb_render_scene(&short_fb, scene));
        CHECK_PIPELINE(inq_sw_fb_digest(&short_fb) != eq_unscrolled);
        CHECK_PIPELINE(inq_world_equip_slot_at(w, 800u, 220u, 64, rx_220, y) == INQ_EQUIP_RING2);
        CHECK_PIPELINE(inq_world_inv_row_at(w, 800u, 220u, 64, ix_220, short_iy) == 0);

        struct inq_world_inv_item saved_items[11];
        const size_t saved_count = w->inventory_count;
        memcpy(saved_items, &w->inventory[1], sizeof saved_items);
        for (size_t i = 1u; i < 12u; ++i) {
            w->inventory[i] = (struct inq_world_inv_item){
                .item_id = "dummy", .vis_name = "Dummy Item", .count = 1u,
            };
        }
        w->inventory_count = 12u;
        const int32_t unscrolled_row = inq_world_inv_row_at(w, 800u, 220u, 0, ix_220, short_iy);
        const int32_t scrolled_row = inq_world_inv_row_at(w, 800u, 220u, 8, ix_220, short_iy);
        memcpy(&w->inventory[1], saved_items, sizeof saved_items);
        w->inventory_count = saved_count;
        CHECK_PIPELINE(unscrolled_row == 0);
        CHECK_PIPELINE(scrolled_row == 1);

        w->selected_spell = 8u;
        inq_world_render_scene(scene, w, 800u, 220u, 100, 100, 5, false, 0, NULL, NULL);
        CHECK_PIPELINE(scene->overflow_count == 0u);
        CHECK_PIPELINE(inq_sw_fb_render_scene(&short_fb, scene));
        const uint64_t prayers_unscrolled = inq_sw_fb_digest(&short_fb);
        CHECK_PIPELINE(inq_world_spell_row_at(w, 800u, 220u, 0, ix_220, y) == last_row);
        inq_world_render_scene(scene, w, 800u, 220u, 100, 100, 5, false, 64, NULL, NULL);
        CHECK_PIPELINE(scene->overflow_count == 0u);
        CHECK_PIPELINE(inq_sw_fb_render_scene(&short_fb, scene));
        CHECK_PIPELINE(inq_sw_fb_digest(&short_fb) != prayers_unscrolled);
        CHECK_PIPELINE(inq_world_spell_row_at(w, 800u, 220u, 64, ix_220, y) == 8);
        w->selected_spell = 5u;
    }

    /* Direction 6 uses attack slot 22 and death slot 38. */
    chr->slots[22] = chr->slots[14];
    chr->slots[38] = (struct inq_chr_slot){
        .present = true, .ani = { .frames = death_frames, .frame_count = 2u },
    };
    w->tick = 0u;
    struct inq_world_npc *npc = &w->npcs[0];
    npc->hostile = false;
    npc->dead = false;
    npc->moving = false;
    npc->combat_state = INQ_NPC_IDLE;
    npc->hp = npc->max_hp = 100;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    const uint64_t d_friendly = inq_sw_fb_digest(&fb);

    {
        w->stealth_active = true;
        w->steal_mode = false;
        inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
        const bool stealth_rendered = scene->overflow_count == 0u && inq_sw_fb_render_scene(&fb, scene);
        const uint64_t d_stealth = inq_sw_fb_digest(&fb);

        w->stealth_active = false;
        w->steal_mode = true;
        inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
        const bool steal_pill_rendered = scene->overflow_count == 0u &&
                                         inq_sw_fb_render_scene(&fb, scene);
        const uint64_t d_steal_pill = inq_sw_fb_digest(&fb);

        w->stealth_active = true;
        w->steal_mode = true;
        inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
        const bool stealth_both_rendered = scene->overflow_count == 0u &&
                                           inq_sw_fb_render_scene(&fb, scene);
        const uint64_t d_stealth_both = inq_sw_fb_digest(&fb);

        w->stealth_active = false;
        w->steal_mode = false;
        CHECK_PIPELINE(stealth_rendered && steal_pill_rendered && stealth_both_rendered);
        CHECK_PIPELINE(d_stealth != d_friendly && d_steal_pill != d_friendly &&
                       d_stealth_both != d_friendly && d_stealth != d_steal_pill &&
                       d_stealth_both != d_stealth && d_stealth_both != d_steal_pill);
    }

    {
        /* 7B.5: Party and summon rendering. */
        const size_t saved_flag_count = w->script_flag_count;
        const size_t saved_log_count = w->log_count;
        const uint32_t saved_log_seq = w->log_seq;
        const uint8_t saved_stance = w->party_stance;
        const bool saved_forbid = w->party_forbid_potion;
        const int32_t saved_hp = npc->hp;
        const bool saved_hostile = npc->hostile;
        const bool saved_is_summon = npc->is_summon;
        const uint16_t saved_summon_ticks = npc->summon_ticks;
        const bool saved_has_stay_anchor = npc->has_stay_anchor;
        const uint8_t saved_combat_state = npc->combat_state;
        char saved_log_lines[INQ_WORLD_LOG_MAX][INQ_WORLD_LOG_LINE_MAX];
        memcpy(saved_log_lines, w->log_lines, sizeof saved_log_lines);
        char saved_id[sizeof npc->id];
        memcpy(saved_id, npc->id, sizeof saved_id);

        snprintf(npc->id, sizeof npc->id, "companion");
        CHECK_PIPELINE(inq_world_party_join_npc(w, 0u));
        npc->hostile = false;
        npc->hp = 50;
        inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
        CHECK_PIPELINE(scene->overflow_count == 0u);
        CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
        const uint64_t d_companion = inq_sw_fb_digest(&fb);
        CHECK_PIPELINE(d_companion != d_friendly);
        CHECK_PIPELINE(pixel_is(&fb, 283u, 299u, (struct inq_rgba8){ 55u, 195u, 75u, 255u }));

        npc->is_summon = true;
        npc->summon_ticks = 90u;
        inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
        CHECK_PIPELINE(scene->overflow_count == 0u);
        CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
        const uint64_t d_summon = inq_sw_fb_digest(&fb);
        CHECK_PIPELINE(d_summon != d_companion && d_summon != d_friendly);
        CHECK_PIPELINE(pixel_is(&fb, 283u, 299u, (struct inq_rgba8){ 70u, 170u, 235u, 255u }));

        npc->is_summon = false;
        npc->summon_ticks = 0u;
        w->script_flag_count = saved_flag_count;
        w->party_stance = INQ_PARTY_STANCE_HOLD_WEAPONS;
        w->party_forbid_potion = true;
        inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
        CHECK_PIPELINE(scene->overflow_count == 0u);
        CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
        const uint64_t d_party_cfg = inq_sw_fb_digest(&fb);
        CHECK_PIPELINE(d_party_cfg != d_friendly);

        w->script_flag_count = saved_flag_count;
        w->party_stance = saved_stance;
        w->party_forbid_potion = saved_forbid;
        memcpy(w->log_lines, saved_log_lines, sizeof saved_log_lines);
        w->log_count = saved_log_count;
        w->log_seq = saved_log_seq;
        memcpy(npc->id, saved_id, sizeof saved_id);
        npc->hp = saved_hp;
        npc->hostile = saved_hostile;
        npc->is_summon = saved_is_summon;
        npc->summon_ticks = saved_summon_ticks;
        npc->has_stay_anchor = saved_has_stay_anchor;
        npc->combat_state = saved_combat_state;
        inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
        CHECK_PIPELINE(scene->overflow_count == 0u);
        CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
        CHECK_PIPELINE(inq_sw_fb_digest(&fb) == d_friendly);
    }

    {
        /* L3-01: Character panel and combat status badge. */
        const uint8_t saved_stance = w->combat_stance;
        const bool saved_run_mode = w->run_mode;
        const bool saved_attack_mode = w->attack_mode;
        const bool saved_exhausted = w->exhausted;
        const uint16_t saved_defense_ticks = w->defense_skill_ticks;
        const uint16_t saved_divine_ticks = w->divine_strike_ticks;
        const int32_t saved_stat_points = w->stat_points;
        const int32_t saved_skill_points = inq_world_skill_points(w);
        const size_t saved_flag_count = w->script_flag_count;
        const bool saved_has_font_main = w->has_font_main;
        struct inq_lgfx_node *saved_ui_children = w->ui_gfx.children;
        const size_t saved_ui_child_count = w->ui_gfx.child_count;

        CHECK_PIPELINE(saved_skill_points == 0);
        CHECK_PIPELINE(inq_world_skill_btn_at(w, 800u, 600u, 0, stat_x, iy) == -1);

        inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 4, false, 0, NULL, NULL);
        CHECK_PIPELINE(scene->overflow_count == 0u);
        CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
        const uint64_t d_char0 = inq_sw_fb_digest(&fb);

        w->combat_stance = INQ_COMBAT_STANCE_AGGRESSIVE;
        CHECK_PIPELINE(inq_world_add_skill_points(w, 10));
        CHECK_PIPELINE(inq_world_skill_points(w) == 10);
        const int32_t fallback_skill_x = right_x + 10;
        const int32_t fallback_skill_y = text_y + 8 * step + step / 2;
        w->has_font_main = false;
        CHECK_PIPELINE(inq_world_skill_btn_at(w, 800u, 600u, 0,
                                             fallback_skill_x, fallback_skill_y) == -1);
        w->has_font_main = true;
        CHECK_PIPELINE(inq_world_skill_btn_at(w, 800u, 600u, 0,
                                             fallback_skill_x, fallback_skill_y) == 0);
        w->has_font_main = saved_has_font_main;
        /* Stat points add fallback button rectangles with the synthetic font. */
        w->stat_points = 1;
        inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 4, false, 0, NULL, NULL);
        CHECK_PIPELINE(scene->overflow_count == 0u);
        CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
        const uint64_t d_char1 = inq_sw_fb_digest(&fb);
        CHECK_PIPELINE(d_char1 != d_char0);

        struct inq_lgfx_widget stats_widgets[] = {
            { .name = "stats-up-strength_btr", .primary_anim_idx = 0 },
            { .name = "stats-up-dex_btr", .primary_anim_idx = 1 },
            { .name = "stats-up-int_btr", .primary_anim_idx = 2 },
            { .name = "stats-up-const_btr", .primary_anim_idx = 3 },
            { .name = "stats-up-speed_btr", .primary_anim_idx = 4 },
            { .name = "skillstable_ca_sb", .primary_anim_idx = 5 },
        };
        struct inq_ani stats_anims[] = {
            { .enabled = true, .box = { 328, 270, 17, 20 } },
            { .enabled = true, .box = { 328, 294, 17, 20 } },
            { .enabled = true, .box = { 328, 318, 17, 20 } },
            { .enabled = true, .box = { 328, 342, 17, 20 } },
            { .enabled = true, .box = { 328, 366, 17, 20 } },
            { .enabled = true, .box = { 597, 148, 241, 445 } },
        };
        struct inq_lgfx_node stats_node = {
            .name = "stats_uic",
            .widgets = stats_widgets,
            .widget_count = sizeof stats_widgets / sizeof stats_widgets[0],
            .anims = stats_anims,
            .anim_count = sizeof stats_anims / sizeof stats_anims[0],
        };
        struct inq_lgfx_node unislots_panel = {
            .name = "unislots_uic", .child_count = 1u, .children = &stats_node,
        };
        const int32_t *skill_box = stats_anims[5].box;
        const int32_t skill_x = skill_box[0] - 112 + 2 + 204 + 8;
        const int32_t dec_x = skill_box[0] - 112 + 2 + 186 + 8;
        const int32_t label_x = skill_box[0] - 112 + 2 + 12;
        const int32_t above_y = skill_box[1] - 84 + 4;
        const int32_t skill_y = skill_box[1] - 84 + 10 + 2 + 9;
        const int32_t gap_y = skill_box[1] - 84 + 10 + 22;
        w->ui_gfx.children = &unislots_panel;
        w->ui_gfx.child_count = 1u;
        const int32_t expected_row0 = inq_world_skill_btn_for_row(w, 0u);
        CHECK_PIPELINE(expected_row0 >= 0);
        CHECK_PIPELINE(inq_world_skill_btn_at(w, 800u, 600u, 0, skill_x, skill_y) == expected_row0);
        CHECK_PIPELINE(inq_world_skill_btn_at(w, 800u, 600u, 0, dec_x, skill_y) == -1);
        CHECK_PIPELINE(inq_world_skill_btn_at(w, 800u, 600u, 0, label_x, skill_y) == -1);
        CHECK_PIPELINE(inq_world_skill_btn_at(w, 800u, 600u, 0, skill_x, above_y) == -1);
        CHECK_PIPELINE(inq_world_skill_btn_at(w, 800u, 600u, 0, skill_x, gap_y) == -1);
        const int32_t sx_640 = (skill_box[0] + 2 + 204 + 8) * 640 / 1024;
        const int32_t dec_640 = (skill_box[0] + 2 + 186 + 8) * 640 / 1024;
        const int32_t sy_480 = (skill_box[1] + 10 + 2 + 9) * 480 / 768;
        CHECK_PIPELINE(inq_world_skill_btn_at(w, 640u, 480u, 0, sx_640, sy_480) == expected_row0);
        CHECK_PIPELINE(inq_world_skill_btn_at(w, 640u, 480u, 0, dec_640, sy_480) == -1);
        CHECK_PIPELINE(inq_world_skill_btn_at(w, 640u, 480u, 0, skill_x, sy_480) == -1);

        if (w->script_flag_count == saved_flag_count) {
            const int32_t skill_delta = saved_skill_points - inq_world_skill_points(w);
            CHECK_PIPELINE(inq_world_add_skill_points(w, skill_delta));
        }
        w->script_flag_count = saved_flag_count;
        CHECK_PIPELINE(inq_world_skill_points(w) == 0);
        CHECK_PIPELINE(inq_world_skill_btn_at(w, 800u, 600u, 0, skill_x, skill_y) == -1);
        w->ui_gfx.children = saved_ui_children;
        w->ui_gfx.child_count = saved_ui_child_count;
        w->stat_points = saved_stat_points;

        w->run_mode = true;
        w->exhausted = true;
        inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
        CHECK_PIPELINE(scene->overflow_count == 0u);
        CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
        CHECK_PIPELINE(inq_sw_fb_digest(&fb) != d_friendly);

        w->combat_stance = saved_stance;
        w->run_mode = saved_run_mode;
        w->attack_mode = saved_attack_mode;
        w->exhausted = saved_exhausted;
        w->defense_skill_ticks = saved_defense_ticks;
        w->divine_strike_ticks = saved_divine_ticks;
        inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
        CHECK_PIPELINE(scene->overflow_count == 0u);
        CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
        CHECK_PIPELINE(inq_sw_fb_digest(&fb) == d_friendly);
    }

    {
        /* L3-02: Spellbook tabs, catalog rows, and school training. */
        const uint8_t saved_spellbook_tab = w->spellbook_tab;
        const uint8_t saved_catalog_spell = w->selected_catalog_spell;
        const size_t saved_flag_count = w->script_flag_count;
        const int32_t saved_skill_points = inq_world_skill_points(w);
        const size_t saved_log_count = w->log_count;
        const uint32_t saved_log_seq = w->log_seq;
        const size_t saved_audio_head = w->audio_cue_head;
        const size_t saved_audio_count = w->audio_cue_count;
        struct inq_world_script_var saved_flags[saved_flag_count ? saved_flag_count : 1u];
        char saved_log_lines[INQ_WORLD_LOG_MAX][INQ_WORLD_LOG_LINE_MAX];
        struct inq_world_audio_cue saved_audio_cues[INQ_WORLD_AUDIO_QUEUE_MAX];
        if (saved_flag_count > 0u)
            memcpy(saved_flags, w->script_flags, saved_flag_count * sizeof saved_flags[0]);
        memcpy(saved_log_lines, w->log_lines, sizeof saved_log_lines);
        memcpy(saved_audio_cues, w->audio_cues, sizeof saved_audio_cues);

        const int32_t sb_left = 204 - 112;
        const int32_t sb_width = 270;
        const int32_t sb_top = 152 - 84;
        const int32_t sb_row_x = sb_left + 10;
        const int32_t sb_row9_y = sb_top + 10 * step + step / 2;
        const int32_t train_x = sb_left + sb_width - 14;
        const int32_t train_y = sb_top + step / 2;

        w->spellbook_tab = 0u;
        inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 5, false, 0, NULL, NULL);
        CHECK_PIPELINE(scene->overflow_count == 0u);
        CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
        const uint64_t d_sb0 = inq_sw_fb_digest(&fb);
        CHECK_PIPELINE(inq_world_spell_row_at(w, 800u, 600u, 0, sb_row_x, sb_row9_y) == -1);

        w->spellbook_tab = 1u;
        CHECK_PIPELINE(!inq_world_magic_school_unlocked(w, INQ_MAGIC_DIVINE));
        inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 5, false, 0, NULL, NULL);
        CHECK_PIPELINE(scene->overflow_count == 0u);
        CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
        const uint64_t d_sb1 = inq_sw_fb_digest(&fb);
        CHECK_PIPELINE(d_sb1 != d_sb0);
        CHECK_PIPELINE(inq_world_spell_row_at(w, 800u, 600u, 0, sb_row_x, sb_row9_y) == 9);

        const int32_t tab_width = (95 * 800 + 512) / 1024;
        const int32_t tab_height = (34 * 600 + 384) / 768;
        const int32_t tab_y = 564 * 600 / 768 + tab_height / 2;
        for (int32_t tab = 0; tab < 8; ++tab) {
            const int32_t tab_x = (118 + 793 * tab / 8) * 800 / 1024 + tab_width / 2;
            CHECK_PIPELINE(inq_world_spellbook_tab_at(w, 800u, 600u, tab_x, tab_y) == tab);
        }
        CHECK_PIPELINE(inq_world_spellbook_tab_at(w, 800u, 600u, 10, 10) == -1);

        CHECK_PIPELINE(saved_skill_points == 0);
        CHECK_PIPELINE(inq_world_add_skill_points(w, 10));
        CHECK_PIPELINE(!inq_world_spellbook_train_at(w, 800u, 600u, train_x, train_y));
        CHECK_PIPELINE(inq_world_add_skill_points(w, -10));
        CHECK_PIPELINE(inq_world_learn_magic_school(w, INQ_MAGIC_DIVINE));
        CHECK_PIPELINE(inq_world_skill_points(w) == 0);
        CHECK_PIPELINE(!inq_world_spellbook_train_at(w, 800u, 600u, train_x, train_y));
        CHECK_PIPELINE(inq_world_add_skill_points(w, 10));
        CHECK_PIPELINE(inq_world_spellbook_train_at(w, 800u, 600u, train_x, train_y));

        w->spellbook_tab = 7u;
        inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 5, false, 0, NULL, NULL);
        CHECK_PIPELINE(scene->overflow_count == 0u);
        CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
        const uint64_t d_sb7 = inq_sw_fb_digest(&fb);
        CHECK_PIPELINE(d_sb7 != d_sb1 && d_sb7 != d_sb0);

        if (saved_flag_count > 0u)
            memcpy(w->script_flags, saved_flags, saved_flag_count * sizeof saved_flags[0]);
        w->script_flag_count = saved_flag_count;
        CHECK_PIPELINE(inq_world_skill_points(w) == saved_skill_points);
        w->spellbook_tab = saved_spellbook_tab;
        w->selected_catalog_spell = saved_catalog_spell;
        w->log_count = saved_log_count;
        w->log_seq = saved_log_seq;
        memcpy(w->log_lines, saved_log_lines, sizeof saved_log_lines);
        w->audio_cue_head = saved_audio_head;
        w->audio_cue_count = saved_audio_count;
        memcpy(w->audio_cues, saved_audio_cues, sizeof saved_audio_cues);

        inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
        CHECK_PIPELINE(scene->overflow_count == 0u);
        CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
        CHECK_PIPELINE(inq_sw_fb_digest(&fb) == d_friendly);
    }

    npc->hostile = true;
    npc->hp = 50;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    const uint64_t d_hostile = inq_sw_fb_digest(&fb);
    CHECK_PIPELINE(d_hostile != d_friendly);
    CHECK_PIPELINE(pixel_is(&fb, 283u, 299u, (struct inq_rgba8){ 200u, 40u, 42u, 255u }));
    CHECK_PIPELINE(pixel_is(&fb, 300u, 299u, (struct inq_rgba8){ 35u, 18u, 20u, 255u }));

    npc->combat_state = INQ_NPC_ATTACK;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    CHECK_PIPELINE(inq_sw_fb_digest(&fb) != d_hostile);

    npc->dead = true;
    npc->combat_state = INQ_NPC_DEAD;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    const uint64_t d_dead = inq_sw_fb_digest(&fb);
    CHECK_PIPELINE(d_dead != d_hostile && d_dead != d_friendly);

    const struct inq_chr_slot saved_death_slot = chr->slots[38];
    chr->slots[38] = (struct inq_chr_slot){ 0 };
    chr->slots[32] = saved_death_slot;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
    chr->slots[32] = (struct inq_chr_slot){ 0 };
    chr->slots[38] = saved_death_slot;
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    const uint64_t d_dead_fallback = inq_sw_fb_digest(&fb);
    CHECK_PIPELINE(d_dead_fallback == d_dead && d_dead_fallback != d_friendly);

    chr->slots[38] = (struct inq_chr_slot){ 0 };
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
    chr->slots[38] = saved_death_slot;
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    const uint64_t d_dead_missing = inq_sw_fb_digest(&fb);

    w->npc_count = 0u;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
    w->npc_count = 1u;
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    const uint64_t d_no_npc = inq_sw_fb_digest(&fb);
    CHECK_PIPELINE(d_dead_missing == d_no_npc && d_dead_missing != d_friendly);

    npc->hostile = false;
    npc->dead = false;
    npc->combat_state = INQ_NPC_IDLE;
    npc->hp = npc->max_hp;
    w->projs[0] = (struct inq_world_projectile){
        .active = true, .proj_name = "missing_test_projectile", .x = 100, .y = 100, .dir = 4u,
    };
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
    CHECK_PIPELINE(w->pro_count == 1u &&
                   strcmp(w->pros[0].key, "missing_test_projectile_r") == 0 &&
                   w->pros[0].missing && !w->pros[0].loaded);
    CHECK_PIPELINE(inq_world_load_pro(w, "missing_test_projectile", 4u) == NULL &&
                   w->pro_count == 1u);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    const uint64_t d_proj = inq_sw_fb_digest(&fb);
    CHECK_PIPELINE(d_proj != d_friendly);

    struct inq_ani_frame impact_frames[] = {
        { .path = "tex/hero.tga" },
        { .path = "tex/mask.bmp" },
    };
    struct inq_pro_entry flight_entry = { .ani = { .frames = &idle, .frame_count = 1u } };
    struct inq_pro_entry impact_entry = { .ani = { .frames = impact_frames, .frame_count = 2u } };
    struct inq_pro_phase phases[] = {
        { .entry_count = 1u, .entries = &flight_entry },
        { .entry_count = 1u, .entries = &impact_entry },
    };
    struct inq_pro pro = { .phase_count = 2u, .phases = phases };
    w->pros[1] = (struct inq_world_pro_entry){ .key = "impact_test_r", .pro = pro, .loaded = true };
    w->pro_count = 2u;
    w->projs[0] = (struct inq_world_projectile){
        .active = true, .proj_name = "impact_test", .dir = 4u, .x = 120, .y = 120,
        .impacted = true, .impact_ticks = 6u, .anim_tick = 0u,
    };
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    const uint64_t d_imp0 = inq_sw_fb_digest(&fb);
    w->projs[0].anim_tick = 1u;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    const uint64_t d_imp1 = inq_sw_fb_digest(&fb);
    CHECK_PIPELINE(d_imp0 != d_imp1);

    for (unsigned i = 0u; i <= INQ_WORLD_MAX_PROS; ++i) {
        char name[16];
        snprintf(name, sizeof name, "miss_%u", i);
        CHECK_PIPELINE(inq_world_load_pro(w, name, 4u) == NULL);
        CHECK_PIPELINE(w->pro_count <= INQ_WORLD_MAX_PROS);
    }
    CHECK_PIPELINE(w->pro_count == INQ_WORLD_MAX_PROS);
    CHECK_PIPELINE(inq_world_load_pro(w, "impact_test", 4u) == &w->pros[1].pro);
    char last_key[sizeof w->pros[0].key];
    snprintf(last_key, sizeof last_key, "miss_%u_r", (unsigned)INQ_WORLD_MAX_PROS);
    bool cached_last_miss = false;
    for (size_t i = 0u; i < w->pro_count; ++i) {
        const struct inq_world_pro_entry *entry = &w->pros[i];
        if (entry->missing && !entry->loaded && strcmp(entry->key, last_key) == 0)
            cached_last_miss = true;
    }
    CHECK_PIPELINE(cached_last_miss);

    /* --- Parity Check 1: Closed door frame-0 freeze (fixed_frame) --- */
    struct inq_lgfx saved_level_gfx = w->level_gfx;
    bool saved_level_outdoor = w->level_outdoor;
    uint64_t saved_tick = w->tick;
    int32_t saved_player_x = w->player_x;
    int32_t saved_player_y = w->player_y;
    int32_t saved_cam_x = w->cam_x;
    int32_t saved_cam_y = w->cam_y;
    size_t saved_npc_count = w->npc_count;
    struct inq_world_npc saved_npc0 = w->npcs[0];

    w->projs[0] = (struct inq_world_projectile){0};

    struct inq_ani_frame door_frames[2] = {
        { .path = "tex/hero.tga", .delay_ms = 100u },
        { .path = "tex/mask.bmp", .delay_ms = 100u }
    };
    struct inq_ani closed_door_anims[2] = {
        { .enabled = 1, .box = { 400, 200, 32, 32 }, .frames = door_frames, .frame_count = 2u },
        { .enabled = 1, .box = { 400, 200, 32, 32 }, .frames = door_frames, .frame_count = 2u }
    };
    door_widget.subs = NULL;
    door_widget.sub_count = 0u;

    struct inq_lgfx door_gfx = {0};
    door_gfx.anims = closed_door_anims;
    door_gfx.anim_count = 2u;
    door_gfx.widgets = &door_widget;
    door_gfx.widget_count = 1u;

    w->level_gfx = door_gfx;
    w->level_outdoor = true;
    w->cam_x = 200;
    w->cam_y = 0;
    w->npc_count = 0u;

    w->objects[1].opened = false;

    w->tick = 0u;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    const uint64_t d_door_t0 = inq_sw_fb_digest(&fb);

    w->tick = 4u;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    const uint64_t d_door_t4 = inq_sw_fb_digest(&fb);

    CHECK_PIPELINE(d_door_t0 == d_door_t4);

    /* --- Parity Check 2: zgrid depth sort + post-world additive light order --- */
    int16_t z_cells[4] = { 0, 1, 0, 0 };
    struct inq_ani_frame z_anim_frame0 = { .path = "tex/mask.bmp", .delay_ms = 100u };
    struct inq_ani_frame z_anim_frame1 = { .path = "tex/hero.tga", .delay_ms = 100u };
    struct inq_ani z_root_anims[2] = {
        {
            .enabled = 1,
            .has_zgrid = 1,
            .blend_mode = 0u,
            .box = { 580, 180, 80, 160 },
            .frames = &z_anim_frame0,
            .frame_count = 1u
        },
        {
            .enabled = 1,
            .has_zgrid = 0u,
            .blend_mode = 0x29u,
            .box = { 580, 180, 80, 40 },
            .frames = &z_anim_frame1,
            .frame_count = 1u
        }
    };
    struct inq_lgfx z_gfx = {
        .root_rect = { 0, 0, 1000, 1000 },
        .zgrid_mw = 2u,
        .zgrid_mh = 2u,
        .zgrid_cw = 500u,
        .zgrid_ch = 500u,
        .zgrid_cells = z_cells,
        .anims = z_root_anims,
        .anim_count = 2u
    };

    w->level_gfx = z_gfx;
    w->cam_x = 300;
    w->cam_y = 0;
    w->npc_count = 1u;
    w->npcs[0] = (struct inq_world_npc){
        .chr_index = 0, .x = 620, .y = 260, .dir = 6u, .moving = false, .dead = false, .hostile = false
    };

    z_cells[1] = 1; /* anim_idx (0) < K (1) -> anim[0] drawn BEFORE npc */
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    const uint64_t d_z0 = inq_sw_fb_digest(&fb);

    z_cells[1] = 0; /* anim_idx (0) >= K (0) -> anim[0] drawn AFTER npc */
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    const uint64_t d_z1 = inq_sw_fb_digest(&fb);

    CHECK_PIPELINE(d_z0 != d_z1);

    z_root_anims[1].enabled = 0;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    const uint64_t d_post_light = inq_sw_fb_digest(&fb);

    CHECK_PIPELINE(d_z1 != d_post_light);

    /* --- Parity Check 3: Nested sub_children interior/exterior visibility --- */
    struct inq_ani hut_in_anim = {
        .enabled = 1, .box = { 470, 470, 60, 60 }, .frames = &idle, .frame_count = 1u
    };
    struct inq_ani hut_ex_anim = {
        .enabled = 1, .box = { 470, 470, 60, 60 }, .frames = &walk, .frame_count = 1u
    };
    struct inq_lgfx_node sub_children[2] = {
        { .name = "hut in", .rect = { 460, 460, 80, 80 }, .anims = &hut_in_anim, .anim_count = 1u },
        { .name = "hut ex", .rect = { 460, 460, 80, 80 }, .anims = &hut_ex_anim, .anim_count = 1u }
    };
    struct inq_lgfx_node parent_child = {
        .name = "parent", .rect = { 460, 460, 80, 80 }, .children = sub_children, .child_count = 2u
    };
    struct inq_lgfx hut_gfx = {
        .children = &parent_child, .child_count = 1u
    };

    w->level_gfx = hut_gfx;
    w->cam_x = 200;
    w->cam_y = 200;
    w->npc_count = 0u;

    w->player_x = 500;
    w->player_y = 500;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    const uint64_t d_hut_in = inq_sw_fb_digest(&fb);

    w->player_x = 100;
    w->player_y = 100;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    const uint64_t d_hut_ex = inq_sw_fb_digest(&fb);

    CHECK_PIPELINE(d_hut_in != d_hut_ex);

    /* Restore all saved world fields */
    w->level_gfx = saved_level_gfx;
    w->level_outdoor = saved_level_outdoor;
    w->tick = saved_tick;
    w->player_x = saved_player_x;
    w->player_y = saved_player_y;
    w->cam_x = saved_cam_x;
    w->cam_y = saved_cam_y;
    w->npc_count = saved_npc_count;
    w->npcs[0] = saved_npc0;

    result = 0;

cleanup:
    if (w) {
        w->pro_count = 0u;
        w->pro_miss_evict = 0u;
        memset(w->pros, 0, sizeof w->pros);
        w->projs[0] = (struct inq_world_projectile){ 0 };
        w->npcs[0] = (struct inq_world_npc){ 0 };
        w->npc_count = 0u;
        w->inventory[0] = (struct inq_world_inv_item){ 0 };
        w->inventory_count = 0u;
        memset(w->equip, 0, sizeof w->equip);
        w->dlg.history_count = 0u;
        w->dlg.choices = NULL;
        w->dlg.choice_count = 0u;
        w->dlg.choice_cap = 0u;
        w->quest_db = (struct inq_quest_db){ 0 };
        w->note_db = (struct inq_note_db){ 0 };
        w->has_quest_db = false;
        w->has_note_db = false;
        w->quests = NULL;
        w->notes = NULL;
        w->quest_count = 0u;
        w->note_count = 0u;
        w->font_main = (struct inq_bfi_font){ 0 };
        w->has_font_main = false;
        w->ui_gfx = (struct inq_lgfx){ 0 };
        w->has_ui_gfx = false;
        w->level_gfx = (struct inq_lgfx){ 0 };
        w->has_level_gfx = false;
    }
    inq_sw_fb_destroy(&fb);
    free(scene);
    if (w) {
        free(w->ground_items);
        free(w->objects);
        free(w->chrs[0].chr.slots);
        free(w->script_flags);
        if (w->img_cache) inq_img_cache_destroy(w->img_cache);
        if (w->vfs) inq_vfs_destroy(w->vfs);
        free_world_fg_scratch(w);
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

static int test_l309_mounted_render(void)
{
    const char *gd = getenv("INQ_GAMEDATA");
    if (!gd || !gd[0]) gd = getenv("INQUISITOR_GAMEDATA");
    if (!gd || !gd[0]) return 0;

    char archive[4096];
    struct stat st;
    const int len = snprintf(archive, sizeof archive, "%s/01_levels.dat", gd);
    if (len < 0 || (size_t)len >= sizeof archive ||
        stat(archive, &st) != 0 || !S_ISREG(st.st_mode)) {
        return 0;
    }

    int result = 1;
    struct inq_scene *scene = malloc(sizeof *scene);
    struct inq_sw_fb fb = { 0 };
    struct inq_world *w = calloc(1u, sizeof *w);
    CHECK_PIPELINE(scene != NULL && w != NULL);
    CHECK_PIPELINE(inq_world_init(w, gd, "hillbrandt", false, 0, 0, 800u, 600u));
    CHECK_PIPELINE(inq_sw_fb_create(&fb, 800u, 600u));

    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    const uint64_t d_base = inq_sw_fb_digest(&fb);
    CHECK_PIPELINE(d_base != 0u);

    CHECK_PIPELINE(inq_world_add_inventory(w, "KronikaKillian", "KronikaKillian", 1u));
    CHECK_PIPELINE(inq_world_open_book(w, w->inventory_count - 1u));
    (void)inq_world_take_ui_action(w);
    CHECK_PIPELINE(inq_world_book_max_scroll(w, 800u, 600u) > 0);

    w->book_scroll = 0;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 10, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    const uint64_t d_book0 = inq_sw_fb_digest(&fb);
    CHECK_PIPELINE(d_book0 != d_base);

    w->book_scroll = 1;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 10, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    const uint64_t d_book1 = inq_sw_fb_digest(&fb);
    CHECK_PIPELINE(d_book1 != d_book0);
    CHECK_PIPELINE(inq_world_book_btn_at(w, 800u, 600u, 201, 495) == INQ_BOOK_BTN_PREV);
    CHECK_PIPELINE(inq_world_book_btn_at(w, 800u, 600u, 317, 495) == INQ_BOOK_BTN_NEXT);
    CHECK_PIPELINE(inq_world_book_btn_at(w, 800u, 600u, 595, 495) == INQ_BOOK_BTN_CLOSE);
    CHECK_PIPELINE(inq_world_book_btn_at(w, 800u, 600u, 10, 10) == INQ_BOOK_BTN_NONE);
    inq_world_close_book(w);

    w->map_mode = 0u;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 3, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    const uint64_t d_auto0 = inq_sw_fb_digest(&fb);
    CHECK_PIPELINE(d_auto0 != d_base);
    CHECK_PIPELINE(inq_world_map_btn_at(w, 800u, 600u, 40, 580) == INQ_MAP_BTN_BACK);
    CHECK_PIPELINE(inq_world_map_btn_at(w, 800u, 600u, 581, 413) == INQ_MAP_BTN_NONE);

    inq_world_reveal_automap(w, 200, 200);
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 3, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    const uint64_t d_auto1 = inq_sw_fb_digest(&fb);
    CHECK_PIPELINE(d_auto1 != d_auto0);

    w->map_mode = 1u;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 3, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    const uint64_t d_wmap = inq_sw_fb_digest(&fb);
    CHECK_PIPELINE(d_wmap != d_auto1);
    CHECK_PIPELINE(inq_world_map_btn_at(w, 800u, 600u, 40, 580) == INQ_MAP_BTN_BACK);

    char target_lvl[64] = "";
    CHECK_PIPELINE(inq_world_worldmap_target_at(w, 800u, 600u, 501, 158,
                                                 target_lvl, sizeof target_lvl));
    CHECK_PIPELINE(strcmp(target_lvl, "hillbrandt") == 0);
    CHECK_PIPELINE(!inq_world_worldmap_target_at(w, 800u, 600u, 151, 434,
                                                  target_lvl, sizeof target_lvl));
    w->map_mode = 0u;

    uint64_t act_digests[3];
    for (uint8_t act = 1u; act <= 3u; ++act) {
        w->act_banner = act;
        inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 11, false, 0, NULL, NULL);
        CHECK_PIPELINE(scene->overflow_count == 0u);
        CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
        act_digests[act - 1u] = inq_sw_fb_digest(&fb);
        CHECK_PIPELINE(act_digests[act - 1u] != 0u);
        CHECK_PIPELINE(inq_world_act_banner_ok_at(w, 800u, 600u, 718, 575));
        CHECK_PIPELINE(!inq_world_act_banner_ok_at(w, 800u, 600u, 10, 10));
    }
    const uint64_t d_act1 = act_digests[0];
    const uint64_t d_act2 = act_digests[1];
    const uint64_t d_act3 = act_digests[2];
    CHECK_PIPELINE(d_act1 != d_act2 && d_act2 != d_act3 && d_act1 != d_act3);
    inq_world_close_act_banner(w);

    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 0, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    CHECK_PIPELINE(inq_sw_fb_digest(&fb) == d_base);
    result = 0;

cleanup:
    inq_sw_fb_destroy(&fb);
    free(scene);
    if (w) {
        inq_world_destroy(w);
        free(w);
    }
    return result;
}

static int test_l310_input_overlay(void)
{
    int result = 1;
    struct inq_scene *scene = malloc(sizeof *scene);
    struct inq_sw_fb fb = { 0 };
    struct inq_world *w = NULL;
    static struct inq_world w_unit = { 0 };
    const struct inq_rgba8 black = { 0u, 0u, 0u, 255u };
    struct inq_world_ui_focus focus = { 0 };
    CHECK_PIPELINE(scene != NULL);

    for (int32_t i = INQ_TOUCH_BTN_CAST; i <= INQ_TOUCH_BTN_MENU; ++i) {
        CHECK_PIPELINE(inq_world_touch_btn_at(800u, 600u, (800 - 282) + i * 46 + 22, 20) == i);
        CHECK_PIPELINE(inq_world_touch_btn_at(1024u, 768u, (1024 - 282) + i * 46 + 22, 20) == i);
    }
    CHECK_PIPELINE(inq_world_touch_btn_at(800u, 600u, 0, 0) == INQ_TOUCH_BTN_NONE);
    CHECK_PIPELINE(inq_world_touch_btn_at(800u, 600u, 517, 20) == INQ_TOUCH_BTN_NONE);
    CHECK_PIPELINE(inq_world_touch_btn_at(800u, 600u, 795, 20) == INQ_TOUCH_BTN_NONE);
    CHECK_PIPELINE(inq_world_touch_btn_at(800u, 600u, 540, 36) == INQ_TOUCH_BTN_NONE);

    CHECK_PIPELINE(inq_world_inv_drop_zone_at(&w_unit, 800u, 600u, 200, 150) == 1);
    CHECK_PIPELINE(inq_world_inv_drop_zone_at(&w_unit, 800u, 600u, 450, 150) == 2);
    CHECK_PIPELINE(inq_world_inv_drop_zone_at(&w_unit, 800u, 600u, 10, 10) == 0);
    CHECK_PIPELINE(inq_world_inv_drop_zone_at(NULL, 800u, 600u, 200, 150) == 0);
    CHECK_PIPELINE(inq_world_modal_column_at(&w_unit, 800u, 600u, 150, 220) == 1);
    CHECK_PIPELINE(inq_world_modal_column_at(&w_unit, 800u, 600u, 450, 220) == 2);
    CHECK_PIPELINE(inq_world_modal_column_at(&w_unit, 800u, 600u, 10, 10) == 0);
    CHECK_PIPELINE(inq_world_modal_column_at(NULL, 800u, 600u, 150, 220) == 0);
    CHECK_PIPELINE(inq_world_panel_visible_rows(NULL, 800u, 600u, 1, 0) == 0u);
    CHECK_PIPELINE(inq_world_panel_visible_rows(&w_unit, 800u, 600u, 0, 0) == 0u);
    CHECK_PIPELINE(inq_world_panel_visible_rows(&w_unit, 800u, 600u, 1, 2) == 0u);
    CHECK_PIPELINE(inq_world_panel_visible_rows(&w_unit, 800u, 600u, 5, 1) == 0u);
    CHECK_PIPELINE(inq_world_panel_visible_rows(&w_unit, 800u, 600u, 4, 0) == 5u);

    inq_scene_init(scene, black);
    inq_world_render_input_overlay(scene, &w_unit, 800u, 600u, &focus);
    CHECK_PIPELINE(scene->count == 0u);

    inq_scene_clear(scene, black);
    focus.touch_active = true;
    focus.ui_screen = 0;
    inq_world_render_input_overlay(scene, &w_unit, 800u, 600u, &focus);
    CHECK_PIPELINE(scene->count > 0u && scene->overflow_count == 0u);

    inq_scene_clear(scene, black);
    focus = (struct inq_world_ui_focus){
        .ui_screen = 1, .drag_active = true, .drag_x = 400, .drag_y = 300
    };
    snprintf(focus.drag_label, sizeof focus.drag_label, "Pot");
    inq_world_render_input_overlay(scene, &w_unit, 800u, 600u, &focus);
    CHECK_PIPELINE(scene->count > 0u && scene->overflow_count == 0u);

    const char *gd = getenv("INQ_GAMEDATA");
    if (!gd || !gd[0]) gd = getenv("INQUISITOR_GAMEDATA");
    if (!gd || !gd[0]) {
        result = 0;
        goto cleanup;
    }

    char archive[4096];
    struct stat st;
    const int len = snprintf(archive, sizeof archive, "%s/01_levels.dat", gd);
    if (len < 0 || (size_t)len >= sizeof archive ||
        stat(archive, &st) != 0 || !S_ISREG(st.st_mode)) {
        result = 0;
        goto cleanup;
    }

    w = calloc(1u, sizeof *w);
    CHECK_PIPELINE(w != NULL);
    CHECK_PIPELINE(inq_world_init(w, gd, "hillbrandt", false, 0, 0, 800u, 600u));
    CHECK_PIPELINE(inq_sw_fb_create(&fb, 800u, 600u));

    int32_t px = -1;
    int32_t py = -1;
    CHECK_PIPELINE(inq_world_worldmap_pin_center(w, 800u, 600u, "hillbrandt", &px, &py));
    CHECK_PIPELINE(px >= 0 && px < 800 && py >= 0 && py < 600);
    CHECK_PIPELINE(!inq_world_worldmap_pin_center(w, 800u, 600u, "nosuch_l310_pin", &px, &py));

    CHECK_PIPELINE(inq_world_add_inventory(w, "KronikaKillian", "KronikaKillian", 1u));
    const struct {
        int32_t screen;
        int32_t column;
    } controller_cases[] = { { 1, 0 }, { 1, 1 }, { 4, 0 }, { 5, 0 }, { 7, 1 } };
    for (size_t i = 0u; i < sizeof controller_cases / sizeof controller_cases[0]; ++i) {
        inq_scene_clear(scene, black);
        focus = (struct inq_world_ui_focus){
            .controller_active = true,
            .ui_screen = controller_cases[i].screen,
            .focus_col = controller_cases[i].column,
            .focus_row = 0
        };
        inq_world_render_input_overlay(scene, w, 800u, 600u, &focus);
        CHECK_PIPELINE(scene->count > 0u && scene->overflow_count == 0u);
        CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    }
    CHECK_PIPELINE(inq_world_panel_visible_rows(w, 800u, 600u, 1, 0) > 0u);
    CHECK_PIPELINE(inq_world_panel_visible_rows(w, 800u, 600u, 1, 1) > 0u);
    CHECK_PIPELINE(inq_world_panel_visible_rows(w, 800u, 600u, 4, 0) == 5u);
    CHECK_PIPELINE(inq_world_panel_visible_rows(w, 800u, 600u, 4, 1) > 0u);
    CHECK_PIPELINE(inq_world_panel_visible_rows(w, 800u, 600u, 5, 0) > 0u);
    CHECK_PIPELINE(inq_world_panel_visible_rows(w, 800u, 600u, 7, 0) ==
                   inq_world_trade_visible_rows(w, 800u, 600u));
    CHECK_PIPELINE(inq_world_panel_visible_rows(w, 800u, 600u, 7, 1) ==
                   inq_world_trade_visible_rows(w, 800u, 600u));
    CHECK_PIPELINE(inq_world_panel_visible_rows(w, 800u, 600u, 9, 0) ==
                   inq_world_container_visible_rows(w, 800u, 600u));
    CHECK_PIPELINE(inq_world_panel_visible_rows(w, 800u, 600u, 9, 1) ==
                   inq_world_container_visible_rows(w, 800u, 600u));
    result = 0;

cleanup:
    inq_sw_fb_destroy(&fb);
    free(scene);
    if (w) {
        inq_world_destroy(w);
        free(w);
    }
    return result;
}

static int test_l401_bfi_diacritics(void)
{
    int result = 1;
    struct inq_scene *scene = NULL;
    struct inq_sw_fb fb = { 0 };
    struct inq_bfi_font font_ascii = { 0 };
    struct inq_bfi_font font_cz = { 0 };
    const struct inq_rgba8 black = { 0u, 0u, 0u, 255u };
    const struct inq_rgba8 white = { 255u, 255u, 255u, 255u };
    const struct inq_rgba8 yellow = { 255u, 255u, 0u, 255u };
    static const uint8_t quadrant_rgba[2][2][4] = {
        { { 0u, 255u, 0u, 255u }, { 0u, 0u, 255u, 255u } },
        { { 255u, 255u, 0u, 255u }, { 0u, 0u, 0u, 0u } },
    };
    uint8_t atlas_pixels[8u * 8u * 4u];
    for (size_t y = 0u; y < 8u; ++y) {
        for (size_t x = 0u; x < 8u; ++x) {
            memcpy(&atlas_pixels[(y * 8u + x) * 4u], quadrant_rgba[y / 4u][x / 4u], 4u);
        }
    }
    const struct inq_surface_view atlas = { atlas_pixels, 8u, 8u, 32u, 0u };

#define BFI_METRICS " WidthA=0 WidthB=4 WidthC=0" \
                    " ScreenRectLeft=0 ScreenRectTop=0 ScreenRectRight=4 ScreenRectBottom=4\n"
#define BFI_GREEN " u1=0.0 v1=0.0 u2=0.5 v2=0.5" BFI_METRICS
    static const char ascii_text[] =
        "FileVersion=1.0\nFontSize=8\nLineGap=10\nDefaultChar='?'\n"
        "Character='C'" BFI_GREEN
        "Character='c'" BFI_GREEN
        "Character='r'" BFI_GREEN
        "Character='e'" BFI_GREEN
        "Character='n'" BFI_GREEN
        "Character='!'" BFI_GREEN
        "Character='?' u1=0.5 v1=0.0 u2=1.0 v2=0.5" BFI_METRICS;
    static const char exact_row[] =
        "Character='c' u1=0.0 v1=0.5 u2=0.5 v2=1.0" BFI_METRICS;
#undef BFI_GREEN
#undef BFI_METRICS
    enum { ascii_bfi_size = 2u * sizeof ascii_text };
    uint8_t bfi[ascii_bfi_size + 2u * (sizeof exact_row - 1u)] = { 0xffu, 0xfeu };
    for (size_t i = 0u; i < sizeof ascii_text - 1u; ++i) {
        put_u16_le(bfi + 2u + i * 2u, (uint8_t)ascii_text[i]);
    }
    CHECK_PIPELINE(inq_bfi_parse(bfi, ascii_bfi_size, &font_ascii) == INQ_FMT_OK);
    for (size_t i = 0u; i < sizeof exact_row - 1u; ++i) {
        put_u16_le(bfi + ascii_bfi_size + i * 2u, (uint8_t)exact_row[i]);
    }
    put_u16_le(bfi + ascii_bfi_size + 2u * (sizeof "Character='" - 1u), 0x010Du);
    CHECK_PIPELINE(inq_bfi_parse(bfi, sizeof bfi, &font_cz) == INQ_FMT_OK);

    scene = calloc(1u, sizeof *scene);
    CHECK_PIPELINE(scene != NULL);
    inq_scene_init(scene, black);
    CHECK_PIPELINE(inq_sw_fb_create(&fb, 32u, 8u));

    enum { FOLDED, ASCII, DEFAULTS, EXACT, BASE_C, DEFAULT_CHAR };
    const struct {
        const struct inq_bfi_font *font;
        const char *text;
    } cases[] = {
        [FOLDED] = { &font_ascii, "\xC4\x8C\xC5\x99\xC3\xA9\xC3\xB1\xC2\xA1\xC2\xBF" },
        [ASCII] = { &font_ascii, "Cren!?" },
        [DEFAULTS] = { &font_ascii, "??????" },
        [EXACT] = { &font_cz, "\xC4\x8D" },
        [BASE_C] = { &font_cz, "c" },
        [DEFAULT_CHAR] = { &font_cz, "?" },
    };
    uint64_t digests[sizeof cases / sizeof *cases];
    for (size_t i = 0u; i < sizeof cases / sizeof *cases; ++i) {
        inq_scene_clear(scene, black);
        inq_render_draw_bfi_text(scene, 0u, 0, cases[i].font, atlas, 0, 0, 0, cases[i].text, white);
        CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
        digests[i] = inq_sw_fb_digest(&fb);
        if (i == EXACT) {
            for (size_t y = 0u; y < 4u; ++y) {
                for (size_t x = 0u; x < 4u; ++x) {
                    CHECK_PIPELINE(pixel_is(&fb, x, y, yellow));
                }
            }
        }
    }
    CHECK_PIPELINE(digests[FOLDED] == digests[ASCII]);
    CHECK_PIPELINE(digests[FOLDED] != digests[DEFAULTS]);
    CHECK_PIPELINE(digests[EXACT] != digests[BASE_C]);
    CHECK_PIPELINE(digests[EXACT] != digests[DEFAULT_CHAR]);
    result = 0;

cleanup:
    inq_bfi_free(&font_cz);
    inq_bfi_free(&font_ascii);
    inq_sw_fb_destroy(&fb);
    free(scene);
    return result;
}

static int test_l502b_gfx_panels(void)
{
    int result = 1;
    struct inq_world *w = calloc(1u, sizeof *w);
    struct inq_scene *scene = calloc(1u, sizeof *scene);
    struct inq_sw_fb fb = { 0 };
    struct inq_bfi_glyph glyphs[] = {
        { .codepoint = ' ', .width_b = 4, .rect_right = 4, .rect_bottom = 16 },
        { .codepoint = 'A', .width_b = 4, .rect_right = 4, .rect_bottom = 16 },
        { .codepoint = 'M', .width_b = 4, .rect_right = 4, .rect_bottom = 16 },
    };
    struct inq_lgfx_widget paperdoll_widgets[] = {
        { .name = "#l_#2_mapchar_body_ia", .primary_anim_idx = 1 },
        { .name = "#l_#2_mapchar_weapons_ia", .primary_anim_idx = 2 },
        { .name = "#l_#2_mapchar_shield_ia", .primary_anim_idx = 3 },
        { .name = "#l_#2_mapchar_ring2_ia", .primary_anim_idx = 4 },
    };
    struct inq_ani paperdoll_anims[] = {
        { .enabled = true, .box = { 183, 139, 304, 450 } },
        { .enabled = true, .box = { 289, 277, 75, 89 } },
        { .enabled = true, .box = { 203, 321, 62, 138 } },
        { .enabled = true, .box = { 399, 314, 56, 99 } },
        { .enabled = true, .box = { 439, 484, 31, 28 } },
    };
    struct inq_lgfx_widget bag_widgets[] = {
        { .name = "#x0_#y0_#r_#2_bag_ia", .primary_anim_idx = 0 },
        { .name = "cashcounterbagright_dw", .primary_anim_idx = 1 },
    };
    struct inq_ani bag_anims[] = {
        { .enabled = true, .box = { 551, 154, 32, 32 } },
        { .enabled = true, .box = { 575, 533, 77, 15 } },
    };
    struct inq_lgfx_widget spellbook_widgets[] = {
        { .name = "human_btn", .primary_anim_idx = 0 },
        { .name = "water_btn", .primary_anim_idx = 1 },
        { .name = "body_btn", .primary_anim_idx = 2 },
        { .name = "air_btn", .primary_anim_idx = 3 },
        { .name = "earth_btn", .primary_anim_idx = 4 },
        { .name = "fire_btn", .primary_anim_idx = 5 },
        { .name = "magic_btn", .primary_anim_idx = 6 },
        { .name = "skillbook_bt2", .primary_anim_idx = 7 },
        { .name = "ssbookleft_btnup_sb", .primary_anim_idx = 8 },
        { .name = "ssbookleft_btndn_sb", .primary_anim_idx = 9 },
        { .name = "ssbookright_btnup_sb", .primary_anim_idx = 10 },
        { .name = "ssbookright_btndn_sb", .primary_anim_idx = 11 },
        { .name = "ssbookleft_ca_sb", .primary_anim_idx = 12 },
        { .name = "ssbookright_ca_sb", .primary_anim_idx = 13 },
    };
    struct inq_ani spellbook_anims[] = {
        { .enabled = true, .box = { 381, 125, 30, 21 } },
        { .enabled = true, .box = { 298, 125, 30, 22 } },
        { .enabled = true, .box = { 328, 126, 30, 21 } },
        { .enabled = true, .box = { 269, 125, 30, 23 } },
        { .enabled = true, .box = { 242, 125, 30, 24 } },
        { .enabled = true, .box = { 219, 125, 30, 24 } },
        { .enabled = true, .box = { 354, 125, 30, 23 } },
        { .enabled = true, .box = { 415, 125, 55, 18 } },
        { .enabled = true, .box = { 447, 547, 20, 21 } },
        { .enabled = true, .box = { 447, 568, 20, 21 } },
        { .enabled = true, .box = { 804, 545, 20, 21 } },
        { .enabled = true, .box = { 804, 566, 20, 21 } },
        { .enabled = true, .box = { 183, 147, 304, 443 } },
        { .enabled = true, .box = { 531, 148, 302, 441 } },
    };
    struct inq_lgfx_widget journal_widgets[] = {
        { .name = "journal-leftpage_dw", .primary_anim_idx = 0 },
        { .name = "journal-rightpage_dw", .primary_anim_idx = 1 },
    };
    struct inq_ani journal_anims[] = {
        { .enabled = true, .box = { 183, 147, 304, 443 } },
        { .enabled = true, .box = { 531, 148, 302, 441 } },
    };
    struct inq_lgfx_node panels[] = {
        {
            .name = "mapcharbg-left_uic",
            .widgets = paperdoll_widgets, .widget_count = sizeof paperdoll_widgets / sizeof *paperdoll_widgets,
            .anims = paperdoll_anims, .anim_count = sizeof paperdoll_anims / sizeof *paperdoll_anims,
        },
        {
            .name = "bagbg-right_uic",
            .widgets = bag_widgets, .widget_count = sizeof bag_widgets / sizeof *bag_widgets,
            .anims = bag_anims, .anim_count = sizeof bag_anims / sizeof *bag_anims,
        },
        {
            .name = "ssbook_uic",
            .widgets = spellbook_widgets, .widget_count = sizeof spellbook_widgets / sizeof *spellbook_widgets,
            .anims = spellbook_anims, .anim_count = sizeof spellbook_anims / sizeof *spellbook_anims,
        },
        {
            .name = "journal_uic",
            .widgets = journal_widgets, .widget_count = sizeof journal_widgets / sizeof *journal_widgets,
            .anims = journal_anims, .anim_count = sizeof journal_anims / sizeof *journal_anims,
        },
    };
    struct inq_lgfx_node unislots = {
        .name = "unislots_uic", .children = panels, .child_count = sizeof panels / sizeof *panels,
    };
    enum { QUEST_LINES = 55 };
    char desc[QUEST_LINES * (sizeof "AAAA\n" - 1u) + 1u] = { 0 };
    struct inq_world_quest quest = { .id = "Q1", .state = 1u };
    struct inq_quest_def quest_def = { .id = "Q1", .desc = desc };
    const uint32_t viewports[][2] = { { 800u, 600u }, { 640u, 480u } };
    const struct {
        int32_t x, y, slot;
    } equip_hits[] = {
        { 203 + 20, 321 + 40, INQ_EQUIP_WEAPON },
        { 399 + 20, 314 + 40, INQ_EQUIP_SHIELD },
        { 289 + 20, 277 + 30, INQ_EQUIP_ARMOR },
        { 439 + 10, 484 + 10, INQ_EQUIP_RING2 },
    };
    const int32_t book_hits[] = {
        1, 2, 3, 4, 5, 6, 7, INQ_SPELLBOOK_TAB_SKILLS,
        INQ_SPELLBOOK_PAGE_UP, INQ_SPELLBOOK_PAGE_DN,
        INQ_SPELLBOOK_DETAIL_UP, INQ_SPELLBOOK_DETAIL_DN,
    };

    CHECK_PIPELINE(w != NULL && scene != NULL);
    w->font_small = (struct inq_bfi_font){
        .glyphs = glyphs, .glyph_count = sizeof glyphs / sizeof *glyphs,
        .line_gap = 16, .default_char = 'A',
    };
    w->has_font_small = true;
    w->has_ui_gfx = true;
    w->ui_gfx.children = &unislots;
    w->ui_gfx.child_count = 1u;
    w->inventory[0] = (struct inq_world_inv_item){ .item_id = "item_0", .count = 1u };
    w->inventory[1] = (struct inq_world_inv_item){ .item_id = "item_1", .count = 1u };
    w->inventory_count = 2u;
    for (size_t i = 0u; i < QUEST_LINES; ++i)
        memcpy(desc + i * (sizeof "AAAA\n" - 1u), "AAAA\n", sizeof "AAAA\n" - 1u);
    char skill_desc_key[32];
    int32_t first_skill_id = inq_world_skillbook_skill_id(w, 0u);
    CHECK_PIPELINE(first_skill_id > 0);
    snprintf(skill_desc_key, sizeof skill_desc_key, "SkillDesc_%d", (int)first_skill_id);
    struct inq_ui_string_entry skill_desc_entries[2] = {
        { .id = "SkillDesc_0", .text = desc },
        { .id = skill_desc_key, .text = desc }
    };
    w->ui_strings = (struct inq_ui_strings){ .entries = skill_desc_entries, .count = 2u };
    w->has_ui_strings = true;
    w->quests = &quest;
    w->quest_count = 1u;
    w->quest_db = (struct inq_quest_db){ .items = &quest_def, .count = 1u };
    w->has_quest_db = true;

    for (size_t i = 0u; i < sizeof viewports / sizeof *viewports; ++i) {
        const uint32_t vw = viewports[i][0];
        const uint32_t vh = viewports[i][1];
        const bool centered = vw == 800u;
        CHECK_PIPELINE(inq_sw_fb_create(&fb, vw, vh));

#define PANEL_POINT(x, y) \
    (centered ? (x) - 112 : (x) * 640 / 1024), (centered ? (y) - 84 : (y) * 480 / 768)
        CHECK_PIPELINE(inq_world_inv_action_btn_at(w, vw, vh, 190, 455) == INQ_INV_BTN_NONE);
        for (int32_t cell = 0; cell < 3; ++cell) {
            CHECK_PIPELINE(inq_world_inv_row_at(w, vw, vh, 0, PANEL_POINT(551 + 16 + cell * 32, 154 + 16))
                           == (cell < 2 ? cell : -1));
        }
        for (size_t k = 0u; k < sizeof equip_hits / sizeof *equip_hits; ++k) {
            CHECK_PIPELINE(inq_world_equip_slot_at(w, vw, vh, 0, PANEL_POINT(equip_hits[k].x, equip_hits[k].y))
                           == equip_hits[k].slot);
        }
        CHECK_PIPELINE(inq_world_equip_slot_at(w, vw, vh, 0, 10, 10) == -1);
        CHECK_PIPELINE(inq_world_inv_drop_zone_at(w, vw, vh, PANEL_POINT(250, 300)) == 2);
        CHECK_PIPELINE(inq_world_inv_drop_zone_at(w, vw, vh, PANEL_POINT(600, 300)) == 1);
        CHECK_PIPELINE(inq_world_inv_drop_zone_at(w, vw, vh, 10, 10) == 0);
        inq_world_render_scene(scene, w, vw, vh, 100, 100, 1, false, 0, NULL, NULL);
        CHECK_PIPELINE(scene->overflow_count == 0u);
        CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));

        for (size_t k = 0u; k < sizeof book_hits / sizeof *book_hits; ++k) {
            const int32_t *box = spellbook_anims[k].box;
            const int32_t x = box[0] + box[2] / 2;
            const int32_t y = box[1] + box[3] / 2;
            CHECK_PIPELINE(inq_world_spellbook_tab_at(w, vw, vh, PANEL_POINT(x, y)) == book_hits[k]);
        }
        CHECK_PIPELINE(inq_world_spellbook_tab_at(w, vw, vh, 150, 455) == -1);
        const size_t skill_count = inq_world_char_skill_count(w);
        CHECK_PIPELINE(skill_count > 0u);
        for (uint8_t page = 0u; page < 3u; ++page) {
            w->spellbook_mode = page == 2u ? 1u : 0u;
            w->spellbook_tab = page == 0u ? 0u : 1u;
            if (page == 0u) {
                CHECK_PIPELINE(inq_world_spell_row_at(w, vw, vh, 0, PANEL_POINT(183 + 40, 147 + 41)) == -1);
            } else {
                CHECK_PIPELINE(!inq_world_spellbook_train_at(w, vw, vh, PANEL_POINT(460, 160)));
                const size_t rows = page == 2u && skill_count < 7u ? skill_count : 7u;
                for (size_t row = 0u; row < rows; ++row) {
                    /* The final row ends at the left page boundary. */
                    const int32_t row_y = 147 + 21 + (int32_t)row * 65 + (row == 6u ? 16 : 20);
                    CHECK_PIPELINE(inq_world_spell_row_at(w, vw, vh, 0, PANEL_POINT(183 + 40, row_y))
                                   == (int32_t)row);
                }
            }
            inq_world_render_scene(scene, w, vw, vh, 100, 100, 5, false, 0, NULL, NULL);
            CHECK_PIPELINE(scene->overflow_count == 0u);
            CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
        }
        CHECK_PIPELINE(inq_world_spellbook_detail_page_lines(w, vw, vh) > 0);
        CHECK_PIPELINE(inq_world_spellbook_detail_max_scroll(w, vw, vh) >= 0);
        w->spellbook_mode = 1u;
        w->selected_skill_row = 1u;
        CHECK_PIPELINE(inq_world_spellbook_detail_max_scroll(w, vw, vh) > 0);
        w->spellbook_detail_scroll = 2;
        inq_world_render_scene(scene, w, vw, vh, 100, 100, 5, false, 0, NULL, NULL);
        CHECK_PIPELINE(scene->overflow_count == 0u);
        CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
        w->spellbook_detail_scroll = 0;
        w->selected_skill_row = 0u;
        w->spellbook_mode = 0u;
#undef PANEL_POINT

        w->journal_tab = 0u;
        CHECK_PIPELINE(inq_world_journal_detail_page_lines(w, vw, vh, 0) > 0);
        CHECK_PIPELINE(inq_world_journal_detail_max_scroll(w, vw, vh, 0) > 0);
        for (uint8_t tab = 0u; tab < 3u; ++tab) {
            w->journal_tab = tab;
            inq_world_render_scene(scene, w, vw, vh, 100, 100, 2, false, 0, NULL, NULL);
            CHECK_PIPELINE(scene->overflow_count == 0u);
            CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
        }
        inq_sw_fb_destroy(&fb);
    }

    /* Supply a synthetic atlas so the fallback text and hit testing are active. */
    w->vfs = inq_vfs_create();
    w->img_cache = inq_img_cache_create(4096u, 8u);
    CHECK_PIPELINE(w->vfs != NULL && w->img_cache != NULL);
    uint8_t atlas[54u + 16u * 12u] = { 'B', 'M' };
    put_u32_le(atlas + 2u, sizeof atlas);
    put_u32_le(atlas + 10u, 54u);
    put_u32_le(atlas + 14u, 40u);
    put_u32_le(atlas + 18u, 4u);
    put_u32_le(atlas + 22u, 16u);
    put_u16_le(atlas + 26u, 1u);
    put_u16_le(atlas + 28u, 24u);
    memset(atlas + 54u, 255, sizeof atlas - 54u);
    char atlas_path[INQ_FMT_PATH_MAX];
    size_t atlas_path_len;
    uint64_t atlas_key;
    CHECK_PIPELINE(inq_render_cache_key("local/fnt/nosferatus.bmp", true,
                                       atlas_path, &atlas_path_len, &atlas_key));
    CHECK_PIPELINE(inq_img_cache_put_bmp(w->img_cache, atlas_key, atlas, sizeof atlas, true)
                   == INQ_FMT_OK);

    CHECK_PIPELINE(inq_world_has_ssbook_layout(w));
    CHECK_PIPELINE(inq_world_script_var_set(w, "$ms", "divine", 1));
    const size_t skill_count = inq_world_char_skill_count(w);
    bool found_identification = false;
    bool found_smithing = false;
    for (size_t idx = 0u; idx < skill_count; ++idx) {
        int32_t skill_id = inq_world_skillbook_skill_id(w, idx);
        if (skill_id == 32)
            found_identification = true;
        if (skill_id == 24)
            found_smithing = true;
    }
    CHECK_PIPELINE(found_identification && found_smithing);
    CHECK_PIPELINE(inq_world_skillbook_skill_id(w, 0u) == -1);
    CHECK_PIPELINE(inq_world_skillbook_skill_id(w, skill_count) == -1);

    CHECK_PIPELINE(inq_sw_fb_create(&fb, 800u, 600u));
    w->inv_mode = 1u;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 1, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    w->inv_mode = 0u;

    memcpy(w->equip[INQ_EQUIP_WEAPON], "weapon_0", sizeof "weapon_0");
    inq_world_render_scene(scene, w, 800u, 600u, 10, 10, 1, false, 0, NULL, NULL);
    const size_t unhovered_cmds = scene->count;
    const int32_t hover_points[][2] = {
        { 551 + 16 - 112, 154 + 16 - 84 },
        { 203 + 20 - 112, 321 + 40 - 84 },
    };
    for (size_t i = 0u; i < sizeof hover_points / sizeof *hover_points; ++i) {
        inq_world_render_scene(scene, w, 800u, 600u, hover_points[i][0], hover_points[i][1],
                               1, false, 0, NULL, NULL);
        CHECK_PIPELINE(scene->count > unhovered_cmds);
        CHECK_PIPELINE(scene->overflow_count == 0u);
        CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    }
    w->equip[INQ_EQUIP_WEAPON][0] = '\0';
    inq_sw_fb_destroy(&fb);

    w->has_ui_gfx = false;
    CHECK_PIPELINE(!inq_world_has_ssbook_layout(w));
    w->spellbook_mode = 1u;
    w->spellbook_tab = 1u;
    w->selected_skill_row = 1u;
    CHECK_PIPELINE(inq_world_spellbook_detail_max_scroll(w, 800u, 600u) > 0);
    w->selected_skill_row = 2u;
    CHECK_PIPELINE(inq_world_spellbook_detail_page_lines(w, 800u, 600u) > 0);
    CHECK_PIPELINE(inq_world_spellbook_detail_max_scroll(w, 800u, 600u) > 0);
    CHECK_PIPELINE(inq_sw_fb_create(&fb, 800u, 600u));
    CHECK_PIPELINE(inq_world_panel_visible_rows(w, 800u, 600u, 5, 0) > 0u);
    CHECK_PIPELINE(!inq_world_spellbook_train_at(w, 800u, 600u, 190, 120));
    int32_t skill_row = -1;
    for (int32_t y = 80; y <= 250 && skill_row < 0; ++y)
        skill_row = inq_world_spell_row_at(w, 800u, 600u, 0, 180, y);
    CHECK_PIPELINE(skill_row == 0);
    w->spellbook_detail_scroll = 0;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 5, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    w->spellbook_detail_scroll = 2;
    inq_world_render_scene(scene, w, 800u, 600u, 100, 100, 5, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    w->spellbook_detail_scroll = 0;
    result = 0;

cleanup:
    if (w) {
        inq_img_cache_destroy(w->img_cache);
        inq_vfs_destroy(w->vfs);
        w->quests = NULL;
        w->quest_db.items = NULL;
        w->font_small.glyphs = NULL;
        w->ui_gfx.children = NULL;
        w->ui_strings.entries = NULL;
        w->ui_strings.count = 0u;
        w->has_ui_strings = false;
        w->has_quest_db = false;
        w->has_font_small = false;
        w->has_ui_gfx = false;
        free(w->script_flags);
    }
    free(scene);
    free_world_fg_scratch(w);
    free(w);
    inq_sw_fb_destroy(&fb);
    return result;
}

static int test_l503_fast_paths_and_anim_hash(void)
{
    int result = 1;
    struct inq_scene *scene = calloc(1u, sizeof *scene);
    struct inq_sw_fb fb_fast = { 0 };
    struct inq_sw_fb fb_ref = { 0 };
    struct inq_world *w = calloc(1u, sizeof *w);

    static const uint8_t spr_4x2[4u * 2u * 4u] = {
        /* row 0: opaque, premul zero-alpha glow, colorkey magenta, translucent */
        200u, 100u, 50u, 255u,   40u, 20u, 10u, 0u,
        255u, 0u, 255u, 255u,    180u, 90u, 45u, 128u,
        /* row 1: zero pixel, semitransparent shadow, white, dark */
        0u, 0u, 0u, 0u,          0u, 0u, 0u, 76u,
        255u, 255u, 255u, 255u,  20u, 60u, 100u, 200u
    };
    uint8_t spr_4x4[4u * 4u * 4u];
    memcpy(spr_4x4 + 0u * 16u, spr_4x2, 16u);
    memcpy(spr_4x4 + 1u * 16u, spr_4x2, 16u);
    memcpy(spr_4x4 + 2u * 16u, spr_4x2 + 16u, 16u);
    memcpy(spr_4x4 + 3u * 16u, spr_4x2 + 16u, 16u);

    const struct inq_surface_view sv_1x1 = { spr_4x2, 4u, 2u, 16u, 0u };
    const struct inq_surface_view sv_ref = { spr_4x4, 4u, 4u, 16u, 0u };
    const struct inq_rgba8 bg = { 90u, 110u, 130u, 200u };
    const struct inq_rgba8 white = { 255u, 255u, 255u, 255u };

    static const enum inq_blend_mode modes[] = {
        INQ_BLEND_ALPHA, INQ_BLEND_PREMUL, INQ_BLEND_COLORKEY,
        INQ_BLEND_SHADOW_MUL, INQ_BLEND_ADDITIVE, INQ_BLEND_ADD_ONE,
        INQ_BLEND_LIGHT_MUL, INQ_BLEND_ADD_SRCCOLOR, INQ_BLEND_MODULATE
    };

    CHECK_PIPELINE(scene != NULL && w != NULL);
    CHECK_PIPELINE(inq_sw_fb_create(&fb_fast, 8u, 6u));
    CHECK_PIPELINE(inq_sw_fb_create(&fb_ref, 8u, 6u));

    /* 1. Unscaled 1:1 sprite fast path vs generic scaled path across blend modes & flip_x */
    for (size_t m = 0u; m < sizeof modes / sizeof modes[0]; ++m) {
        for (int flip = 0; flip <= 1; ++flip) {
            inq_scene_clear(scene, bg);
            CHECK_PIPELINE(inq_scene_push_sprite(scene, 0u, 0, sv_1x1,
                                                (struct inq_rect_i32){ 0, 0, 4u, 2u },
                                                (struct inq_rect_i32){ 2, 1, 4u, 2u },
                                                white, flip != 0));
            inq_scene_set_last_blend(scene, modes[m]);
            CHECK_PIPELINE(inq_scene_push_sprite(scene, 0u, 1, sv_1x1,
                                                (struct inq_rect_i32){ 0, 0, 4u, 2u },
                                                (struct inq_rect_i32){ -1, 4, 4u, 2u },
                                                white, flip != 0));
            inq_scene_set_last_blend(scene, modes[m]);
            CHECK_PIPELINE(inq_sw_fb_render_scene(&fb_fast, scene));

            inq_scene_clear(scene, bg);
            CHECK_PIPELINE(inq_scene_push_sprite(scene, 0u, 0, sv_ref,
                                                (struct inq_rect_i32){ 0, 0, 4u, 4u },
                                                (struct inq_rect_i32){ 2, 1, 4u, 2u },
                                                white, flip != 0));
            inq_scene_set_last_blend(scene, modes[m]);
            CHECK_PIPELINE(inq_scene_push_sprite(scene, 0u, 1, sv_ref,
                                                (struct inq_rect_i32){ 0, 0, 4u, 4u },
                                                (struct inq_rect_i32){ -1, 4, 4u, 2u },
                                                white, flip != 0));
            inq_scene_set_last_blend(scene, modes[m]);
            CHECK_PIPELINE(inq_sw_fb_render_scene(&fb_ref, scene));

            CHECK_PIPELINE(inq_sw_fb_digest(&fb_fast) == inq_sw_fb_digest(&fb_ref));
        }
    }

    /* 2. Bounded fast-path quad (uniform & per-corner gradient) and extreme quad fallback */
    static const uint8_t tex_4px[16] = {
        200u, 100u, 50u, 255u,   40u, 200u, 80u, 255u,
        60u, 120u, 220u, 255u,   240u, 220u, 40u, 255u
    };
    const struct inq_surface_view qsv = { tex_4px, 2u, 2u, 8u, 0u };
    const struct inq_rgba8 shadow_c[4] = {
        { 255u, 255u, 255u, 255u }, { 255u, 255u, 255u, 255u },
        { 255u, 255u, 255u, 255u }, { 255u, 255u, 255u, 255u }
    };
    const int32_t rect_quad[8] = { 2, 1, 5, 1, 2, 4, 5, 4 };
    inq_scene_clear(scene, bg);
    CHECK_PIPELINE(inq_scene_push_quad(scene, 0u, 0, qsv, rect_quad, shadow_c));
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb_fast, scene));
    CHECK_PIPELINE(pixel_is(&fb_fast, 2u, 1u, (struct inq_rgba8){ 200u, 100u, 50u, 255u }));
    CHECK_PIPELINE(pixel_is(&fb_fast, 5u, 1u, (struct inq_rgba8){ 40u, 200u, 80u, 255u }));
    CHECK_PIPELINE(pixel_is(&fb_fast, 2u, 4u, (struct inq_rgba8){ 60u, 120u, 220u, 255u }));
    CHECK_PIPELINE(pixel_is(&fb_fast, 5u, 4u, (struct inq_rgba8){ 240u, 220u, 40u, 255u }));

    const struct inq_rgba8 grad_c[4] = {
        { 255u, 0u, 0u, 255u }, { 0u, 255u, 0u, 255u },
        { 0u, 0u, 255u, 255u }, { 255u, 255u, 255u, 255u }
    };
    static const uint8_t white_tex[16] = {
        255u, 255u, 255u, 255u,  255u, 255u, 255u, 255u,
        255u, 255u, 255u, 255u,  255u, 255u, 255u, 255u
    };
    const struct inq_surface_view wsv = { white_tex, 2u, 2u, 8u, 0u };
    inq_scene_clear(scene, bg);
    CHECK_PIPELINE(inq_scene_push_quad(scene, 0u, 0, wsv, rect_quad, grad_c));
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb_fast, scene));
    CHECK_PIPELINE(pixel_is(&fb_fast, 2u, 1u, grad_c[0]));
    CHECK_PIPELINE(pixel_is(&fb_fast, 5u, 1u, grad_c[1]));
    CHECK_PIPELINE(pixel_is(&fb_fast, 2u, 4u, grad_c[2]));
    CHECK_PIPELINE(pixel_is(&fb_fast, 5u, 4u, grad_c[3]));

    const int32_t huge_quad[8] = { -100000, 0, 100000, 0, -100000, 100000, 100000, 100000 };
    inq_scene_clear(scene, bg);
    CHECK_PIPELINE(inq_scene_push_quad(scene, 0u, 0, wsv, huge_quad, grad_c));
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb_fast, scene));

    /* 3. Visible animation hash invariance and exact tick-transition sensitivity */
    struct inq_ani_frame frames[2] = { 0 };
    struct inq_ani anim = {
        .enabled = true,
        .frame_count = 2u,
        .frames = frames,
        .box = { 100, 100, 32, 32 }
    };
    w->level_gfx.anims = &anim;
    w->level_gfx.anim_count = 1u;
    w->tick = 0u;
    const uint64_t h0 = inq_world_visible_anim_hash(w, 800u, 600u);
    w->tick = 1u;
    CHECK_PIPELINE(inq_world_visible_anim_hash(w, 800u, 600u) == h0);
    w->tick = 3u;
    CHECK_PIPELINE(inq_world_visible_anim_hash(w, 800u, 600u) == h0);
    w->tick = 4u;
    const uint64_t h4 = inq_world_visible_anim_hash(w, 800u, 600u);
    CHECK_PIPELINE(h4 != h0);

    w->cam_x = 2000;
    w->cam_y = 2000;
    w->tick = 0u;
    const uint64_t h_off = inq_world_visible_anim_hash(w, 800u, 600u);
    w->tick = 4u;
    CHECK_PIPELINE(inq_world_visible_anim_hash(w, 800u, 600u) == h_off);

    struct inq_ani_fx_keyframe fx_kf[2] = {
        { .delay_ms = 132u }, { .delay_ms = 132u }
    };
    anim.frame_count = 1u;
    anim.has_fx_color = true;
    anim.fx_keyframes = fx_kf;
    anim.fx_keyframe_count = 2u;
    w->cam_x = 0;
    w->cam_y = 0;
    w->tick = 0u;
    const uint64_t fx0 = inq_world_visible_anim_hash(w, 800u, 600u);
    w->tick = 3u;
    CHECK_PIPELINE(inq_world_visible_anim_hash(w, 800u, 600u) == fx0);
    w->tick = 4u;
    CHECK_PIPELINE(inq_world_visible_anim_hash(w, 800u, 600u) != fx0);

    w->level_gfx.anims = NULL;
    w->level_gfx.anim_count = 0u;
    struct inq_chr_slot chr_slots[64];
    memset(chr_slots, 0, sizeof chr_slots);
    static const char *const walk_paths[2] = { "walk0.tga", "walk1.tga" };
    static const char *const idle_paths[1] = { "idle0.tga" };
    chr_slots[0].present = true;
    chr_slots[0].paths = (char **)idle_paths;
    chr_slots[0].path_count = 1u;
    chr_slots[8].present = true;
    chr_slots[8].paths = (char **)walk_paths;
    chr_slots[8].path_count = 2u;
    w->chr_count = 1u;
    w->chrs[0].chr.slot_count = 64u;
    w->chrs[0].chr.slots = chr_slots;
    w->npc_count = 1u;
    w->npcs[0].chr_index = 0;
    w->npcs[0].x = 200;
    w->npcs[0].y = 200;
    w->tick = 0u;
    const uint64_t n_idle = inq_world_visible_anim_hash(w, 800u, 600u);
    w->tick = 10u;
    CHECK_PIPELINE(inq_world_visible_anim_hash(w, 800u, 600u) == n_idle);
    w->npcs[0].moving = true;
    w->tick = 0u;
    const uint64_t n_move0 = inq_world_visible_anim_hash(w, 800u, 600u);
    w->tick = 4u;
    CHECK_PIPELINE(inq_world_visible_anim_hash(w, 800u, 600u) != n_move0);

    w->npc_count = 0u;
    w->chr_count = 0u;
    w->chrs[0].chr.slots = NULL;
    result = 0;

cleanup:
    if (w) {
        w->level_gfx.anims = NULL;
        w->chrs[0].chr.slots = NULL;
    }
    free_world_fg_scratch(w);
    free(w);
    inq_sw_fb_destroy(&fb_ref);
    inq_sw_fb_destroy(&fb_fast);
    free(scene);
    return result;
}

static int test_l503_modal_visual_fixes(void)
{
    int result = 1;
    struct inq_vfs *vfs = NULL;
    struct inq_img_cache *cache = NULL;
    struct inq_world *w = NULL;
    struct inq_scene *scene = NULL;
    struct inq_sw_fb fb_a = { 0 };
    struct inq_sw_fb fb_b = { 0 };
    char dir[4096];
    char archive[sizeof dir + sizeof "/01_data.dat"];
    bool dir_created = false;
    bool archive_attempted = false;

    const char *root = getenv("TMPDIR");
    if (is_disallowed_tmp(root))
        root = is_writable_dir("/srv/storage/tmp") ? "/srv/storage/tmp" : ".";
    int len = snprintf(dir, sizeof dir, "%s/inq_modal_test_%ld", root, (long)getpid());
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

    w = calloc(1u, sizeof *w);
    scene = calloc(1u, sizeof *scene);
    CHECK_PIPELINE(w != NULL && scene != NULL);
    CHECK_PIPELINE(inq_sw_fb_create(&fb_a, 800u, 600u));
    CHECK_PIPELINE(inq_sw_fb_create(&fb_b, 800u, 600u));

    w->vfs = vfs;
    w->img_cache = cache;
    static struct inq_bfi_glyph glyphs[] = {
        { .codepoint = ' ', .width_b = 4, .rect_right = 4, .rect_bottom = 16 },
        { .codepoint = 'A', .u2 = 1.0f, .v2 = 0.25f, .width_b = 4,
          .rect_right = 4, .rect_bottom = 16 },
        { .codepoint = 'I', .u2 = 1.0f, .v2 = 0.25f, .width_b = 4,
          .rect_right = 4, .rect_bottom = 16 },
    };
    w->font_main = (struct inq_bfi_font){
        .glyphs = glyphs,
        .glyph_count = sizeof glyphs / sizeof *glyphs,
        .line_gap = 16,
        .default_char = 'A',
    };
    w->has_font_main = true;
    w->has_font_small = false;

    /* 1. Act banner header keeps {0, 0, 1024, 124} box (not fullscreen-stretched)
     *    and Act1_Intro double-backslash newlines unescape identically to LF. */
    struct inq_ani_frame act_hdr_frame = { .path = "tex/hero.tga" };
    struct inq_ani act_anims[1] = {
        { .enabled = true, .box = { 0, 0, 1024, 124 },
          .frame_count = 1u, .frames = &act_hdr_frame }
    };
    w->act_gfx = (struct inq_lgfx){ .anims = act_anims, .anim_count = 1u };
    w->act_gfx_act = 1u;
    w->has_act_gfx = true;
    w->act_banner = 1u;

    struct inq_ui_string_entry esc_entries[2] = {
        { .id = "Act1_Intro_01", .text = "AAA\\\\n\\\\n" },
        { .id = "Act1_Intro_02", .text = "AAA" },
    };
    w->ui_strings = (struct inq_ui_strings){ .entries = esc_entries, .count = 2u };
    w->has_ui_strings = true;
    inq_world_render_scene(scene, w, 800u, 600u, 10, 10, 11, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb_a, scene));

    /* Header sprite pixel (400, 10) must be opaque red; outer margin (100, 200) must stay clear. */
    const uint8_t *hdr_px = fb_a.rgba + (10u * fb_a.w + 400u) * 4u;
    const uint8_t *bg_px = fb_a.rgba + (200u * fb_a.w + 100u) * 4u;
    CHECK_PIPELINE(hdr_px[0] == 255u && hdr_px[1] == 0u && hdr_px[2] == 0u);
    CHECK_PIPELINE(bg_px[0] == 16u && bg_px[1] == 13u && bg_px[2] == 19u);

    struct inq_ui_string_entry lf_entries[2] = {
        { .id = "Act1_Intro_01", .text = "AAA\n\n" },
        { .id = "Act1_Intro_02", .text = "AAA" },
    };
    w->ui_strings.entries = lf_entries;
    inq_world_render_scene(scene, w, 800u, 600u, 10, 10, 11, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb_b, scene));
    CHECK_PIPELINE(inq_sw_fb_digest(&fb_a) == inq_sw_fb_digest(&fb_b));

    struct inq_ui_string_entry split_entries[2] = {
        { .id = "Act1_Intro_01", .text = "AAA" },
        { .id = "Act1_Intro_02", .text = "AAA" },
    };
    struct inq_ui_string_entry joined_entry[1] = {
        { .id = "Act1_Intro_01", .text = "AAA AAA" },
    };
    w->ui_strings = (struct inq_ui_strings){ .entries = split_entries, .count = 2u };
    inq_world_render_scene(scene, w, 800u, 600u, 10, 10, 11, false, 0, NULL, NULL);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb_a, scene));
    w->ui_strings = (struct inq_ui_strings){ .entries = joined_entry, .count = 1u };
    inq_world_render_scene(scene, w, 800u, 600u, 10, 10, 11, false, 0, NULL, NULL);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb_b, scene));
    CHECK_PIPELINE(inq_sw_fb_digest(&fb_a) == inq_sw_fb_digest(&fb_b));

    /* 2. Worldmap status bar renders visible glyph pixels inside line 1 rect at 800x600. */
    w->act_banner = 0u;
    w->map_mode = 1u;
    strcpy(w->level_name, "hillbrandt");
    inq_world_render_scene(scene, w, 800u, 600u, 10, 10, 3, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb_a, scene));
    bool saw_text = false;
    for (uint32_t y = 554u; y < 575u && !saw_text; ++y) {
        for (uint32_t x = 164u; x < 320u; ++x) {
            const uint8_t *p = fb_a.rgba + ((size_t)y * fb_a.w + x) * 4u;
            if (p[0] > 40u || p[1] > 40u || p[2] > 40u) {
                saw_text = true;
                break;
            }
        }
    }
    CHECK_PIPELINE(saw_text);
    result = 0;

cleanup:
    if (w) {
        w->has_act_gfx = false;
        w->act_gfx = (struct inq_lgfx){ 0 };
        w->font_main.glyphs = NULL;
        w->has_font_main = false;
        w->ui_strings.entries = NULL;
        w->ui_strings.count = 0u;
        w->has_ui_strings = false;
        w->img_cache = NULL;
        w->vfs = NULL;
        free_world_fg_scratch(w);
        free(w);
    }
    inq_sw_fb_destroy(&fb_a);
    inq_sw_fb_destroy(&fb_b);
    free(scene);
    inq_img_cache_destroy(cache);
    inq_vfs_destroy(vfs);
    if (archive_attempted) (void)unlink(archive);
    if (dir_created) (void)rmdir(dir);
    return result;
}

static int test_npc_combat_flyer_and_pill_layout(void)
{
    const char *gd = getenv("INQ_GAMEDATA");
    if (!gd || !gd[0]) gd = getenv("INQUISITOR_GAMEDATA");
    if (!gd || !gd[0]) return 0;

    int result = 1;
    struct inq_world *w = calloc(1u, sizeof *w);
    struct inq_scene *scene = malloc(sizeof *scene);
    struct inq_sw_fb baseline = { 0 };
    struct inq_sw_fb fb = { 0 };
    uint8_t *raw = NULL;
    CHECK_PIPELINE(w != NULL && scene != NULL);
    CHECK_PIPELINE(inq_world_init(w, gd, "kes1a", false, 0, 0, 800u, 600u));
    CHECK_PIPELINE(inq_sw_fb_create(&baseline, 800u, 600u));
    CHECK_PIPELINE(inq_sw_fb_create(&fb, 800u, 600u));
    CHECK_PIPELINE(w->has_portrait && inq_world_main_hud(w) != NULL);

    w->stealth_active = false;
    w->run_mode = false;
    inq_world_render_scene(scene, w, 800u, 600u, 0, 0, 0, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&baseline, scene));
    w->stealth_active = true;
    w->run_mode = true;
    inq_world_render_scene(scene, w, 800u, 600u, 0, 0, 0, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    for (uint32_t y = 14u; y <= 34u; ++y) {
        size_t off = ((size_t)y * fb.w + 20u) * 4u;
        CHECK_PIPELINE(memcmp(baseline.rgba + off, fb.rgba + off, 51u * 4u) == 0);
    }
    bool pill_changed = false;
    for (uint32_t y = 14u; y <= 32u; ++y) {
        size_t off = ((size_t)y * fb.w + 96u) * 4u;
        if (memcmp(baseline.rgba + off, fb.rgba + off, 105u * 4u) != 0)
            pill_changed = true;
    }
    CHECK_PIPELINE(pill_changed);

    /* Keep the mounted assets, but remove scenery, HUD and other actors so
     * digest differences can only come from the test NPC's animation. */
    w->stealth_active = false;
    w->run_mode = false;
    w->cam_x = 0;
    w->cam_y = 0;
    w->tick = 0u;
    w->player_x = -10000;
    w->player_y = -10000;
    inq_lgfx_free(&w->level_gfx);
    w->has_level_gfx = false;
    inq_lgfx_free(&w->ui_gfx);
    w->has_ui_gfx = false;
    w->object_count = 0u;
    w->ground_item_count = 0u;
    w->npc_count = 0u;
    inq_world_render_scene(scene, w, 800u, 600u, 0, 0, 0, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&baseline, scene));
    const uint64_t empty_digest = inq_sw_fb_digest(&baseline);

    static const char *const chr_names[] = { "bandita01", "bat01" };
    static const uint8_t states[] = {
        INQ_NPC_IDLE, INQ_NPC_ATTACK, INQ_NPC_HIT, INQ_NPC_DEAD
    };
    int32_t chr_indices[2];
    for (size_t c = 0u; c < 2u; ++c) {
        char path[INQ_FMT_PATH_MAX];
        int len = snprintf(path, sizeof path, "animations/%s.chr", chr_names[c]);
        CHECK_PIPELINE(len >= 0 && (size_t)len < sizeof path);
        CHECK_PIPELINE(w->chr_count < INQ_WORLD_MAX_CHRS);
        size_t raw_len = 0u;
        CHECK_PIPELINE(inq_vfs_read_alloc(w->vfs, path, &raw, &raw_len) == INQ_VFS_OK);
        chr_indices[c] = (int32_t)w->chr_count++;
        struct inq_world_chr_entry *entry = &w->chrs[chr_indices[c]];
        CHECK_PIPELINE(inq_chr_parse(raw, raw_len, &entry->chr) == INQ_FMT_OK);
        free(raw);
        raw = NULL;
        entry->loaded = true;
        (void)snprintf(entry->name, sizeof entry->name, "%s", chr_names[c]);
    }

    w->npc_count = 1u;
    struct inq_world_npc *npc = &w->npcs[0];
    *npc = (struct inq_world_npc){
        .x = 400, .y = 350, .chr_index = chr_indices[0], .dir = 0u
    };
    /* G6 attack and G8 hit frame 5 distinguish mid-swing/recoil from idle. */
    w->tick = 15u;
    uint64_t digests[4];
    for (size_t s = 0u; s < 4u; ++s) {
        npc->combat_state = states[s];
        /* Keep dead/hostile/HP fixed: disappearance or a health bar
         * must not masquerade as selecting a different combat frame. */
        inq_world_render_scene(scene, w, 800u, 600u, 0, 0, 0, false, 0, NULL, NULL);
        CHECK_PIPELINE(scene->overflow_count == 0u);
        CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
        digests[s] = inq_sw_fb_digest(&fb);
        CHECK_PIPELINE(digests[s] != empty_digest);
        for (size_t prev = 0u; prev < s; ++prev)
            CHECK_PIPELINE(digests[s] != digests[prev]);
    }

    /* Verify the flyer's idle height separately from humanoid combat states. */
    w->tick = 0u;
    npc->chr_index = chr_indices[1];
    npc->combat_state = INQ_NPC_IDLE;
    CHECK_PIPELINE(w->chrs[npc->chr_index].loaded);
    const struct inq_chr *flyer = &w->chrs[npc->chr_index].chr;
    CHECK_PIPELINE(flyer->slot_count > 0u);
    const struct inq_chr_slot *idle = &flyer->slots[0];
    for (size_t s = 0u; s < flyer->slot_count; s += 8u) {
        const struct inq_chr_slot *slot = &flyer->slots[s];
        if (!slot->present) continue;
        bool found = false;
        for (size_t f = 0u; f < slot->ani.frame_count; ++f) {
            const char *path = slot->ani.frames[f].path;
            if (strstr(path, "loiter") && !strstr(path, "loiterfp"))
                found = true;
        }
        if (found) {
            idle = slot;
            break;
        }
    }
    CHECK_PIPELINE(idle->present && idle->ani.frame_count > 0u);
    CHECK_PIPELINE((int64_t)idle->ani.box[1] + idle->ani.box[3] <= -5);
    const struct inq_ani_frame *flyer_frame = &idle->ani.frames[0];
    CHECK_PIPELINE(flyer_frame->path[0] != '\0');
    const bool flyer_flip_x = flyer_frame->has_quad &&
                              flyer_frame->quad[0] > flyer_frame->quad[2] &&
                              flyer_frame->quad[4] > flyer_frame->quad[6];
    const int32_t sx = npc->x - w->cam_x;
    const int32_t sy = npc->y - w->cam_y;
    const int64_t expected_y = (int64_t)sy + idle->ani.box[1] + flyer_frame->dy;
    inq_world_render_scene(scene, w, 800u, 600u, 0, 0, 0, false, 0, NULL, NULL);
    CHECK_PIPELINE(scene->overflow_count == 0u);
    struct inq_surface_view flyer_sv = {0};
    CHECK_PIPELINE(inq_render_cache_load_vfs(w->img_cache, w->vfs,
                                             flyer_frame->path, false,
                                             &flyer_sv) == INQ_FMT_OK);
    CHECK_PIPELINE(flyer_sv.rgba != NULL && flyer_sv.w > 0u && flyer_sv.h > 0u);
    const int64_t flyer_offset_x = (int64_t)idle->ani.box[0] + flyer_frame->dx;
    const int64_t expected_x = flyer_flip_x
        ? (int64_t)sx - (flyer_offset_x + (int64_t)flyer_sv.w)
        : (int64_t)sx + flyer_offset_x;
    bool saw_flyer = false;
    for (uint32_t i = 0u; i < scene->count; ++i) {
        const struct inq_draw_cmd *cmd = &scene->cmds[i];
        if (cmd->kind == INQ_DRAW_SPRITE && cmd->layer == 1u &&
            cmd->sprite.rgba == flyer_sv.rgba &&
            cmd->sprite.w == flyer_sv.w && cmd->sprite.h == flyer_sv.h &&
            cmd->dst.x == expected_x && cmd->dst.y == expected_y &&
            cmd->dst.w == flyer_sv.w && cmd->dst.h == flyer_sv.h &&
            cmd->flip_x == flyer_flip_x) {
            CHECK_PIPELINE(cmd->y_sort_key == 0);
            saw_flyer = true;
        }
    }
    CHECK_PIPELINE(saw_flyer);
    CHECK_PIPELINE(inq_sw_fb_render_scene(&fb, scene));
    uint32_t min_y = fb.h;
    for (uint32_t y = 0u; y < fb.h; ++y) {
        for (uint32_t x = 200u; x < 600u; ++x) {
            size_t off = ((size_t)y * fb.w + x) * 4u;
            const uint8_t *p = fb.rgba + off;
            const uint8_t *bg = baseline.rgba + off;
            /* Shadows only darken; count lit sprite pixels above the flat background. */
            if ((p[0] > bg[0] || p[1] > bg[1] || p[2] > bg[2]) && y < min_y)
                min_y = y;
        }
    }
    CHECK_PIPELINE(min_y < fb.h);
    CHECK_PIPELINE((int64_t)min_y >= expected_y);
    CHECK_PIPELINE((int32_t)min_y < sy - 20);
    result = 0;

cleanup:
    free(raw);
    free(scene); /* inq_scene owns no allocations; there is no scene destroy API. */
    inq_sw_fb_destroy(&baseline);
    inq_sw_fb_destroy(&fb);
    if (w) {
        inq_world_destroy(w);
        free(w);
    }
    return result;
}

#undef CHECK_PIPELINE

static int test_v3_render_quad_blend_lightmap(void)
{
#define CHECK_V3(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); \
        result = 1; \
        goto cleanup; \
    } \
} while (0)

    int result = 1;
    struct inq_scene *scene = calloc(1u, sizeof *scene);
    struct inq_sw_fb fb = { 0 };
    uint8_t texels[4u * 4u * 4u];
    memset(texels, 255, sizeof texels);
    struct inq_surface_view sprite = { texels, 4u, 4u, 16u, 0u };

    CHECK_V3(scene != NULL);

    /* 1. Quad Triangulation {{0,1,2},{1,2,3}} */
    /* Corner colors: v0=red, v1=black, v2=black, v3=green */
    struct inq_rgba8 v0 = { 255u, 0u, 0u, 255u };
    struct inq_rgba8 v1 = { 0u, 0u, 0u, 255u };
    struct inq_rgba8 v2 = { 0u, 0u, 0u, 255u };
    struct inq_rgba8 v3 = { 0u, 255u, 0u, 255u };
    struct inq_rgba8 quad_colors[4] = { v0, v1, v2, v3 };

    /* 1a. Fast linear quad path: 16x16 quad at (0,0) on 32x32 FB */
    CHECK_V3(inq_sw_fb_create(&fb, 32u, 32u));
    inq_scene_init(scene, (struct inq_rgba8){ 0u, 0u, 0u, 255u });
    int32_t quad_fast[8] = { 0, 0, 15, 0, 0, 15, 15, 15 };
    CHECK_V3(inq_scene_push_quad(scene, 0u, 0, sprite, quad_fast, quad_colors));
    CHECK_V3(inq_sw_fb_render_scene(&fb, scene));

    const uint8_t *p_fast_4_4 = fb.rgba + (4u * 32u + 4u) * 4u;
    CHECK_V3(p_fast_4_4[1] == 0u && p_fast_4_4[0] > 0u);

    const uint8_t *p_fast_12_12 = fb.rgba + (12u * 32u + 12u) * 4u;
    CHECK_V3(p_fast_12_12[0] == 0u && p_fast_12_12[1] > 0u);

    inq_sw_fb_destroy(&fb);

    /* 1b. Large-quad fallback path: quad width > 65536 cutoff */
    /* e.g., 65538 x 65538 quad starting at (0,0), FB 32x32 */
    CHECK_V3(inq_sw_fb_create(&fb, 32u, 32u));
    inq_scene_clear(scene, (struct inq_rgba8){ 0u, 0u, 0u, 255u });
    int32_t quad_huge[8] = { 0, 0, 65537, 0, 0, 65537, 65537, 65537 };
    CHECK_V3(inq_scene_push_quad(scene, 0u, 0, sprite, quad_huge, quad_colors));
    CHECK_V3(inq_sw_fb_render_scene(&fb, scene));

    const uint8_t *p_huge_2_2 = fb.rgba + (2u * 32u + 2u) * 4u;
    CHECK_V3(p_huge_2_2[1] == 0u && p_huge_2_2[0] > 0u);

    inq_sw_fb_destroy(&fb);

    /* 2. INQ_BLEND_SCREEN */
    CHECK_V3(inq_sw_fb_create(&fb, 32u, 32u));
    inq_scene_clear(scene, (struct inq_rgba8){ 0u, 0u, 0u, 255u });
    /* Base rect {128, 64, 0, 255} over (0,0,32,32) */
    struct inq_rect_i32 base_rect = { 0, 0, 32u, 32u };
    struct inq_rgba8 base_color = { 128u, 64u, 0u, 255u };
    CHECK_V3(inq_scene_push_rect(scene, 0u, 0, base_rect, base_color));

    /* White 1x1 image, tint {100,100,100,255}, blend INQ_BLEND_SCREEN over (0,0,16,16) */
    uint8_t white_texel[4] = { 255u, 255u, 255u, 255u };
    struct inq_surface_view white_img = { white_texel, 1u, 1u, 4u, 0u };
    struct inq_rect_i32 screen_src = { 0, 0, 0u, 0u };
    struct inq_rect_i32 screen_dst = { 0, 0, 16u, 16u };
    struct inq_rgba8 screen_tint = { 100u, 100u, 100u, 255u };
    CHECK_V3(inq_scene_push_sprite(scene, 0u, 0, white_img, screen_src, screen_dst, screen_tint, false));
    inq_scene_set_last_blend(scene, INQ_BLEND_SCREEN);
    CHECK_V3(inq_sw_fb_render_scene(&fb, scene));

    const uint8_t *p_screen = fb.rgba + (4u * 32u + 4u) * 4u;
    CHECK_V3(p_screen[0] >= 177u && p_screen[0] <= 179u);
    CHECK_V3(p_screen[1] >= 138u && p_screen[1] <= 140u);
    CHECK_V3(p_screen[2] >= 99u && p_screen[2] <= 101u);

    inq_sw_fb_destroy(&fb);

    /* 3. INQ_BLEND_LIGHTMAP_ADD */
    CHECK_V3(inq_sw_fb_create(&fb, 32u, 32u));
    inq_scene_clear(scene, (struct inq_rgba8){ 0u, 0u, 0u, 255u });
    inq_scene_set_lightmap(scene, 50u, false, 0, 0, 0, 0u);

    /* Layer 0: full-FB opaque white (255,255,255,255) base rect */
    struct inq_rect_i32 full_fb = { 0, 0, 32u, 32u };
    struct inq_rgba8 white_color = { 255u, 255u, 255u, 255u };
    CHECK_V3(inq_scene_push_rect(scene, 0u, 0, full_fb, white_color));

    /* Layer 0: INQ_BLEND_LIGHTMAP_ADD sprite over (4,4,8,8) with (0,0,0,0) texels */
    uint8_t zero_texel[4] = { 0u, 0u, 0u, 0u };
    struct inq_surface_view zero_img = { zero_texel, 1u, 1u, 4u, 0u };
    struct inq_rect_i32 lm_dst = { 4, 4, 8u, 8u };
    CHECK_V3(inq_scene_push_sprite(scene, 0u, 0, zero_img, (struct inq_rect_i32){0,0,0,0}, lm_dst, white_color, false));
    inq_scene_set_last_blend(scene, INQ_BLEND_LIGHTMAP_ADD);

    /* Layer 2: opaque white HUD rect at (20,20,8,8) */
    struct inq_rect_i32 hud_dst = { 20, 20, 8u, 8u };
    CHECK_V3(inq_scene_push_rect(scene, 2u, 0, hud_dst, white_color));

    CHECK_V3(inq_sw_fb_render_scene(&fb, scene));

    const uint8_t *p_0_0 = fb.rgba + (0u * 32u + 0u) * 4u;
    CHECK_V3(p_0_0[0] == 50u && p_0_0[1] == 50u && p_0_0[2] == 50u && p_0_0[3] == 255u);

    const uint8_t *p_6_6 = fb.rgba + (6u * 32u + 6u) * 4u;
    CHECK_V3(p_6_6[0] == 255u && p_6_6[1] == 255u && p_6_6[2] == 255u && p_6_6[3] == 255u);

    const uint8_t *p_22_22 = fb.rgba + (22u * 32u + 22u) * 4u;
    CHECK_V3(p_22_22[0] == 255u && p_22_22[1] == 255u && p_22_22[2] == 255u && p_22_22[3] == 255u);

    result = 0;
cleanup:
    inq_sw_fb_destroy(&fb);
    free(scene);
#undef CHECK_V3
    return result;
}

static int test_display_layout_and_curve(void)
{
    struct inq_display_opts opts = { 0 };
    opts.filter = INQ_FILTER_LINEAR;
    opts.borders = INQ_BORDERS_TOUCH;
    struct inq_display_layout l = inq_display_calc_layout(1920, 1080, 1920, 1080, 800, 600, &opts);
    CHECK(l.borders_visible && l.game.x == 240 && l.game.y == 0 && l.game.w == 1440 && l.game.h == 1080);
    CHECK(l.left.x == 0 && l.left.y == 0 && l.left.w == 240 && l.left.h == 1080);
    CHECK(l.right.x == 1680 && l.right.y == 0 && l.right.w == 240 && l.right.h == 1080);
    opts.borders = INQ_BORDERS_OFF;
    l = inq_display_calc_layout(1920, 1080, 1920, 1080, 800, 600, &opts);
    CHECK(!l.borders_visible && l.left.w == 0 && l.right.w == 0);
    CHECK(l.game.x == 240 && l.game.y == 0 && l.game.w == 1440 && l.game.h == 1080);
    opts.stretch_fill = true;
    l = inq_display_calc_layout(1920, 1080, 1920, 1080, 800, 600, &opts);
    CHECK(!l.borders_visible && l.game.x == 0 && l.game.y == 0 && l.game.w == 1920 && l.game.h == 1080);
    opts.stretch_fill = false;
    opts.filter = INQ_FILTER_INTEGER;
    l = inq_display_calc_layout(1920, 1200, 1920, 1200, 800, 600, &opts);
    CHECK(l.game.w == 1600 && l.game.h == 1200);
    l = inq_display_calc_layout(1920, 1080, 1920, 1080, 800, 600, &opts);
    CHECK(l.game.w == 800 && l.game.h == 600);
    opts.filter = INQ_FILTER_LINEAR;
    opts.curved_screen = true;
    l = inq_display_calc_layout(1920, 1080, 1920, 1080, 800, 600, &opts);
    const int points[][2] = { {400, 300}, {200, 150}, {600, 450}, {120, 480} };
    for (size_t i = 0; i < sizeof points / sizeof points[0]; ++i) {
        int32_t x, y;
        CHECK(inq_display_game_to_window(&l, points[i][0], points[i][1], &x, &y));
        struct inq_display_point p = inq_display_hit_window(&l, x, y);
        CHECK(p.region == INQ_REGION_GAME && fabs(p.game_x - points[i][0]) <= 1.0 && fabs(p.game_y - points[i][1]) <= 1.0);
    }
    struct inq_side_presses held = { 0 };
    CHECK(!inq_display_mouse_deliver(&held, 1, true, true, INQ_REGION_LEFT));
    CHECK(!inq_display_mouse_deliver(&held, 1, true, true, INQ_REGION_GAME));
    CHECK(!inq_display_mouse_deliver(&held, 1, false, true, INQ_REGION_GAME));
    CHECK(inq_display_mouse_deliver(&held, 1, true, true, INQ_REGION_GAME));
    CHECK(inq_display_mouse_deliver(&held, 1, false, true, INQ_REGION_LEFT));
    return 0;
}

static int test_xbr_cpu_and_side_borders(void)
{
    uint8_t src[8 * 8 * 4], dst[16 * 16 * 4] = { 0 };
    for (size_t i = 0; i < sizeof src; ++i) src[i] = (uint8_t)(i | 1u);
    CHECK(inq_xbr_scale_rgba(src, 8, 8, dst, 2));
    for (size_t i = 0; i < sizeof dst; ++i) CHECK(dst[i] != 0);
    CHECK(!inq_xbr_scale_rgba(src, 8, 8, dst, 4));
    struct inq_side_borders sb;
    inq_side_borders_init(&sb);
    struct inq_border_state st = { 0 };
    st.game_w = 800; st.game_h = 600; st.border_px_w = 240; st.border_px_h = 1080;
    const enum inq_border_mode modes[] = { INQ_BORDERS_TOUCH, INQ_BORDERS_ART };
    const char *forbidden[] = { "INV", "INVENTORY", "JOUR", "JOURNAL", "CHAR", "CHARACTER", "1", "2", "3", "4", "5", "6", "7", "8", "9", "10" };
    for (size_t m = 0; m < sizeof modes / sizeof modes[0]; ++m) {
        st.mode = modes[m];
        for (int c = INQ_BORDER_CTX_GAMEPLAY; c <= INQ_BORDER_CTX_FRONTEND; ++c) {
            st.context = (enum inq_border_context)c;
            CHECK(inq_side_borders_update(&sb, &st));
            uint32_t generation = sb.generation;
            CHECK(inq_side_borders_update(&sb, &st));
            CHECK(sb.generation == generation);
            st.paused = !st.paused;
            CHECK(inq_side_borders_update(&sb, &st));
            CHECK(sb.generation == generation + 1u);
            for (int side = INQ_REGION_LEFT; side <= INQ_REGION_RIGHT; ++side) {
                enum inq_display_region region = (enum inq_display_region)side;
                for (size_t i = 0; i < inq_side_borders_button_count(&sb, region); ++i) {
                    const struct inq_border_button *b = inq_side_borders_button_at(&sb, region, i);
                    CHECK(b != NULL);
                    for (size_t j = 0; j < sizeof forbidden / sizeof forbidden[0]; ++j)
                        CHECK(strcmp(b->label, forbidden[j]) != 0);
                }
            }
        }
    }
    st.mode = INQ_BORDERS_TOUCH; st.context = INQ_BORDER_CTX_GAMEPLAY;
    CHECK(inq_side_borders_update(&sb, &st));
    enum inq_border_action action; bool changed; int8_t dx, dy;
    CHECK(inq_side_borders_pointer_touch(&sb, 1, 2, INQ_REGION_LEFT, sb.stick_cx + sb.stick_radius / 2.0, sb.stick_cy, INQ_BORDER_TOUCH_DOWN, &action, &changed, &dx, &dy));
    CHECK(sb.stick_active && dx == 1 && dy == 0 && changed);
    CHECK(inq_side_borders_pointer_touch(&sb, 1, 2, INQ_REGION_OUTSIDE, -25.0, sb.stick_cy - 30.0, INQ_BORDER_TOUCH_MOVE, &action, &changed, &dx, &dy));
    CHECK(inq_side_borders_pointer_touch(&sb, 1, 2, INQ_REGION_OUTSIDE, -25.0, sb.stick_cy - 30.0, INQ_BORDER_TOUCH_UP, &action, &changed, &dx, &dy));
    CHECK(!sb.stick_active && dx == 0 && dy == 0 && changed);
    const struct inq_border_button *pause = NULL;
    for (size_t i = 0; i < inq_side_borders_button_count(&sb, INQ_REGION_LEFT); ++i) {
        const struct inq_border_button *b = inq_side_borders_button_at(&sb, INQ_REGION_LEFT, i);
        if (strcmp(b->label, "PAUSE") == 0) pause = b;
    }
    CHECK(pause != NULL);
    double x = pause->x + pause->w / 2.0, y = pause->y + pause->h / 2.0;
    CHECK(inq_side_borders_pointer_touch(&sb, 1, 2, INQ_REGION_LEFT, x, y, INQ_BORDER_TOUCH_DOWN, &action, &changed, &dx, &dy));
    CHECK(inq_side_borders_pointer_touch(&sb, 1, 2, INQ_REGION_LEFT, x, y, INQ_BORDER_TOUCH_UP, &action, &changed, &dx, &dy));
    CHECK(action == INQ_BORDER_ACT_TOGGLE_PAUSE);
    inq_side_borders_destroy(&sb);
    return 0;
}

static int test_warm_lightmap(void)
{
    struct inq_scene *scene = calloc(1u, sizeof *scene);
    struct inq_sw_fb fb = { 0 };
    CHECK(scene != NULL && inq_sw_fb_create(&fb, 4u, 4u));
    inq_scene_init(scene, (struct inq_rgba8){ 255u, 255u, 255u, 255u });
    inq_scene_set_lightmap(scene, 64u, false, 0, 0, 0, 0u);
    CHECK(inq_sw_fb_render_scene(&fb, scene));
    uint8_t gray[4];
    memcpy(gray, fb.rgba, sizeof gray);
    CHECK(gray[0] == gray[1] && gray[1] == gray[2]);
    scene->lightmap_warm_tint = true;
    CHECK(inq_sw_fb_render_scene(&fb, scene));
    CHECK(memcmp(gray, fb.rgba, sizeof gray) != 0 && fb.rgba[2] > fb.rgba[0]);
    uint8_t shadow[4];
    memcpy(shadow, fb.rgba, sizeof shadow);
    inq_scene_set_lightmap(scene, 210u, false, 0, 0, 0, 0u);
    scene->lightmap_warm_tint = false;
    CHECK(inq_sw_fb_render_scene(&fb, scene));
    memcpy(gray, fb.rgba, sizeof gray);
    scene->lightmap_warm_tint = true;
    CHECK(inq_sw_fb_render_scene(&fb, scene));
    CHECK(memcmp(gray, fb.rgba, sizeof gray) != 0 && fb.rgba[0] > fb.rgba[2]);
    CHECK((unsigned)fb.rgba[0] + fb.rgba[1] + fb.rgba[2] >
          2u * ((unsigned)shadow[0] + shadow[1] + shadow[2]));
    inq_sw_fb_destroy(&fb);
    free(scene);
    return 0;
}

static int test_sw_biome_hud_isolation(void)
{
    const struct inq_rgba8 world = { 120u, 120u, 100u, 255u };
    const struct inq_rgba8 hud = { 200u, 140u, 80u, 255u };
    struct inq_scene *scene = calloc(1u, sizeof *scene);
    struct inq_sw_fb fb = { 0 };
    struct inq_renderer *ren = inq_renderer_create(NULL, INQ_RENDER_SOFTWARE, 64u, 64u);
    CHECK(scene != NULL && ren != NULL && inq_sw_fb_create(&fb, 64u, 64u));
    struct inq_display_opts opts;
    inq_renderer_get_display_opts(ren, &opts);
    opts.enhanced_gfx = true;
    opts.crt_scanlines = false;
    opts.curved_screen = false;
    opts.filter = INQ_FILTER_SHARP;
    inq_renderer_set_display_opts(ren, &opts);
    inq_scene_init(scene, (struct inq_rgba8){ 0u, 0u, 0u, 255u });
    scene->gfx_biome = INQ_BIOME_FOREST;
    scene->gfx_time = 0.25f;
    CHECK(inq_scene_push_rect(scene, 0u, 0, (struct inq_rect_i32){ 0, 0, 64u, 64u }, world));
    CHECK(inq_scene_push_rect(scene, 3u, 0, (struct inq_rect_i32){ 0, 0, 16u, 16u }, hud));
    CHECK(inq_renderer_sync_sw(ren, scene));
    CHECK(inq_sw_fb_render_scene(&fb, scene));
    CHECK(inq_renderer_last_digest(ren) == inq_sw_fb_digest(&fb));
    CHECK(!pixel_is(&fb, 40u, 40u, world));
    CHECK(pixel_is(&fb, 4u, 4u, hud));

    const char *path = "/srv/storage/tmp/test_sw_hud_iso.ppm";
    const char hdr[] = "P6\n64 64\n255\n";
    uint8_t rgb[3];
    CHECK(inq_renderer_dump_presented_ppm(ren, 64, 64, path));
    FILE *fp = fopen(path, "rb");
    CHECK(fp != NULL);
    CHECK(fseek(fp, (long)(sizeof hdr - 1u + (4u * 64u + 4u) * 3u), SEEK_SET) == 0);
    CHECK(fread(rgb, 1u, sizeof rgb, fp) == sizeof rgb);
    CHECK(fclose(fp) == 0 && remove(path) == 0);
    CHECK(rgb[0] == hud.r && rgb[1] == hud.g && rgb[2] == hud.b);
    inq_renderer_destroy(ren);
    inq_sw_fb_destroy(&fb);
    free(scene);
    return 0;
}

static int test_render_digest_invariance_and_dump_presented(void)
{
    struct inq_scene *scene = calloc(1u, sizeof *scene);
    CHECK(scene != NULL);
    inq_scene_init(scene, (struct inq_rgba8){ 12u, 34u, 56u, 255u });
    CHECK(inq_scene_push_rect(scene, 0u, 0, (struct inq_rect_i32){ 0, 0, 40u, 40u }, (struct inq_rgba8){ 200u, 100u, 50u, 255u }));
    struct inq_renderer *ren = inq_renderer_create(NULL, INQ_RENDER_SOFTWARE, 800u, 600u);
    CHECK(ren != NULL && inq_renderer_present(ren, scene));
    uint64_t baseline_digest = inq_renderer_last_digest(ren);
    scene->gfx_biome = INQ_BIOME_NONE;
    scene->gfx_time = 10.0f;
    CHECK(inq_renderer_present(ren, scene));
    CHECK(inq_renderer_last_digest(ren) == baseline_digest);
    const enum inq_display_filter filters[] = { INQ_FILTER_LINEAR, INQ_FILTER_SHARP, INQ_FILTER_INTEGER, INQ_FILTER_XBR, INQ_FILTER_HD };
    const enum inq_border_mode borders[] = { INQ_BORDERS_TOUCH, INQ_BORDERS_ART, INQ_BORDERS_OFF };
    struct inq_display_opts opts;
    inq_renderer_get_display_opts(ren, &opts);
    opts.crt_scanlines = true; opts.curved_screen = true; opts.stretch_fill = true;
    for (size_t i = 0; i < sizeof filters / sizeof filters[0]; ++i) {
        opts.filter = filters[i];
        for (size_t j = 0; j < sizeof borders / sizeof borders[0]; ++j) {
            opts.borders = borders[j];
            inq_renderer_set_display_opts(ren, &opts);
            CHECK(inq_renderer_present(ren, scene));
            CHECK(inq_renderer_last_digest(ren) == baseline_digest);
        }
    }
    const char *tmpdir = getenv("TMPDIR");
    if (is_disallowed_tmp(tmpdir)) tmpdir = access("/srv/storage/tmp", W_OK) == 0 ? "/srv/storage/tmp" : "/tmp";
    char tmp_path[4096];
    int len = snprintf(tmp_path, sizeof tmp_path, "%s/inq_test_presented_%lld.ppm", tmpdir, (long long)getpid());
    CHECK(len >= 0 && (size_t)len < sizeof tmp_path);
    CHECK(inq_renderer_dump_presented_ppm(ren, 1280, 720, tmp_path));
    const char hdr[] = "P6\n1280 720\n255\n";
    char actual[sizeof hdr - 1u];
    FILE *fp = fopen(tmp_path, "rb");
    CHECK(fp != NULL && fread(actual, 1u, sizeof actual, fp) == sizeof actual);
    CHECK(memcmp(actual, hdr, sizeof actual) == 0);
    CHECK(fseek(fp, 0, SEEK_END) == 0 && ftell(fp) == (long)(strlen(hdr) + 1280u * 720u * 3u));
    CHECK(fclose(fp) == 0 && remove(tmp_path) == 0);
    inq_renderer_destroy(ren);
    free(scene);
    return 0;
}

static int test_smoothness_render_paths(void)
{
    struct inq_scene *scene = calloc(1u, sizeof *scene);
    struct inq_sw_fb fb = { 0 };
    const struct inq_rgba8 white = { 255u, 255u, 255u, 255u };
    const struct inq_rect_i32 full = { 0, 0, 0u, 0u };
    CHECK(scene != NULL);
    CHECK(inq_sw_fb_create(&fb, 160u, 160u));
    inq_scene_init(scene, white);
    CHECK(inq_scene_push_rect(scene, 0u, 0, (struct inq_rect_i32){ 0, 0, 160u, 160u }, white));
    inq_scene_set_lightmap(scene, 26u, true, 80, 80, 195, 185u);
    for (unsigned pass = 0u; pass < 3u; ++pass) {
        if (pass == 2u) inq_scene_set_lightmap(scene, 124u, false, 80, 80, 195, 185u);
        CHECK(inq_sw_fb_render_scene(&fb, scene));
        for (int y = 0; y < 160; ++y) {
            for (int x = 0; x < 160; ++x) {
                uint64_t r2 = 195u * 195u, r4 = r2 * r2;
                int dx = x - 80, dy = y - 80;
                uint64_t d2 = (uint64_t)(dx * dx + dy * dy);
                uint64_t t = r2 - d2;
                uint32_t light = pass == 2u ? 124u :
                    26u + (uint32_t)((t * t * 185u + r4 / 2u) / r4);
                if (light > 255u) light = 255u;
                uint8_t expected = (uint8_t)((255u * light + 127u) / 255u);
                const uint8_t *p = fb.rgba + ((size_t)y * 160u + (size_t)x) * 4u;
                CHECK(p[0] == expected && p[1] == expected && p[2] == expected && p[3] == 255u);
            }
        }
    }
    uint8_t texels[7u * 5u * 4u];
    for (size_t i = 0; i < 35u; ++i) {
        texels[i * 4u] = (uint8_t)(i * 7u);
        texels[i * 4u + 1u] = (uint8_t)(i * 3u);
        texels[i * 4u + 2u] = (uint8_t)(i * 5u);
        texels[i * 4u + 3u] = 255u;
    }
    struct inq_surface_view sv = { texels, 7u, 5u, 28u, 0u };
    for (unsigned flip = 0u; flip < 2u; ++flip) {
        inq_scene_clear(scene, white);
        CHECK(inq_scene_push_sprite(scene, 0u, 0, sv, full,
                                    (struct inq_rect_i32){ 0, 0, 23u, 19u }, white, flip != 0u));
        CHECK(inq_sw_fb_render_scene(&fb, scene));
        for (size_t y = 0; y < 19u; ++y) {
            for (size_t x = 0; x < 23u; ++x) {
                size_t sx = x * 7u / 23u, sy = y * 5u / 19u;
                if (flip) sx = 6u - sx;
                CHECK(memcmp(fb.rgba + (y * 160u + x) * 4u,
                             texels + (sy * 7u + sx) * 4u, 4u) == 0);
            }
        }
    }
    inq_sw_fb_destroy(&fb);
    CHECK(inq_sw_fb_create(&fb, 160u, 120u));
    struct inq_renderer *ren = inq_renderer_create(NULL, INQ_RENDER_SOFTWARE, 160u, 120u);
    CHECK(ren != NULL);
    CHECK(inq_renderer_preupload_sprites(ren, &sv, 1u) == 0u);
    CHECK(inq_renderer_preupload_sprites(NULL, &sv, 1u) == 0u);
    CHECK(inq_renderer_preupload_sprites(ren, NULL, 1u) == 0u);
    inq_renderer_set_gpu_scene(ren, true);
    CHECK(!inq_renderer_is_gpu_scene_active(ren));
    inq_renderer_set_cursor_overlay(ren, sv, 4, 4, true);
    inq_renderer_set_cursor_overlay(ren, sv, 4, 4, false);
    uint64_t previous_digest = 0u;
    for (unsigned change = 0u; change < 2u; ++change) {
        inq_scene_clear(scene, white);
        CHECK(inq_scene_push_rect(scene, 0u, 0, (struct inq_rect_i32){ 0, 0, 160u, 120u },
                                  (struct inq_rgba8){ (uint8_t)(20u + change), 40u, 60u, 255u }));
        CHECK(inq_scene_push_sprite(scene, 1u, 0, sv, full,
                                    (struct inq_rect_i32){ 10, 10, 23u, 19u }, white, false));
        CHECK(inq_sw_fb_render_scene(&fb, scene));
        uint64_t digest = inq_sw_fb_digest(&fb);
        if (change != 0u) CHECK(digest != previous_digest);
        previous_digest = digest;
        for (unsigned pass = 0u; pass < 2u; ++pass) {
            CHECK(inq_renderer_present(ren, scene));
            CHECK(inq_renderer_last_digest(ren) == digest);
        }
        CHECK(inq_renderer_sync_sw(ren, scene));
        CHECK(inq_renderer_last_digest(ren) == digest);
    }
    inq_renderer_set_gpu_scene(ren, false);
    CHECK(!inq_renderer_is_gpu_scene_active(ren));
    inq_renderer_destroy(ren);
    inq_sw_fb_destroy(&fb);
    free(scene);

    uint8_t pattern[8u * 8u * 4u], first[16u * 16u * 4u];
    uint8_t second[sizeof first], repeat[sizeof first];
    for (size_t i = 0; i < sizeof pattern; ++i) pattern[i] = (uint8_t)(i * 13u + 1u);
    CHECK(inq_xbr_scale_rgba(pattern, 8, 8, first, 2));
    for (size_t i = 0; i < sizeof pattern; ++i) pattern[i] ^= 0xffu;
    CHECK(inq_xbr_scale_rgba(pattern, 8, 8, second, 2));
    CHECK(memcmp(first, second, sizeof first) != 0);
    for (size_t i = 0; i < sizeof pattern; ++i) pattern[i] ^= 0xffu;
    CHECK(inq_xbr_scale_rgba(pattern, 8, 8, repeat, 2));
    CHECK(memcmp(first, repeat, sizeof first) == 0);
    size_t shader_len = 0u;
    for (size_t i = 0; i < INQ_XBR_SHADER_CHUNK_COUNT; ++i)
        shader_len += strlen(inq_xbr_shader_chunks[i]);
    char *shader = malloc(shader_len + 1u);
    CHECK(shader != NULL);
    shader[0] = '\0';
    for (size_t i = 0; i < INQ_XBR_SHADER_CHUNK_COUNT; ++i)
        strcat(shader, inq_xbr_shader_chunks[i]);
    CHECK(strstr(shader, "mat4x3") == NULL && strstr(shader, "mat2x3") == NULL);
    free(shader);
    return 0;
}

static int test_band_pool_and_parallel_determinism(uint64_t *render_digest)
{
    for (uint32_t t = 0u; t <= 65535u; ++t) {
        uint32_t u = t + 128u;
        CHECK(((u + (u >> 8)) >> 8) == (t + 127u) / 255u);
    }

    struct inq_scene *scene = calloc(1u, sizeof *scene);
    CHECK(scene != NULL);
    uint8_t texels[64u * 64u * 4u];
    for (size_t i = 0; i < 64u * 64u; ++i) {
        texels[i * 4u] = (uint8_t)(i * 13u);
        texels[i * 4u + 1u] = (uint8_t)(i * 7u);
        texels[i * 4u + 2u] = (uint8_t)(i * 3u);
        texels[i * 4u + 3u] = (uint8_t)(i * 11u);
    }
    struct inq_surface_view sprite = { texels, 64u, 64u, 256u, 0u };
    uint8_t wide_texels[4u][69u * 40u * 4u];
    const enum inq_blend_mode wide_blends[] = { INQ_BLEND_ALPHA, INQ_BLEND_COLORKEY,
        INQ_BLEND_SHADOW_MUL, INQ_BLEND_PREMUL };
    for (size_t mode = 0; mode < 4u; ++mode) {
        for (size_t y = 0; y < 40u; ++y) {
            for (size_t x = 0; x < 69u; ++x) {
                uint8_t *px = &wide_texels[mode][(y * 69u + x) * 4u];
                px[0] = (uint8_t)(x * 17u + y * 3u);
                px[1] = (uint8_t)(x * 7u + y * 11u);
                px[2] = (uint8_t)(x * 5u + y * 19u);
                px[3] = y % 3u == 0u ? 0u : y % 3u == 1u ? 255u : (uint8_t)(1u + (x * 13u + y) % 254u);
                if (mode == 1u && x % 3u == 0u) {
                    px[0] = 252u; px[1] = 4u; px[2] = 250u;
                } else if (mode == 3u && y % 3u == 0u) {
                    px[0] = px[1] = px[2] = 0u;
                } else if (mode == 3u && y % 3u == 2u) {
                    px[0] = 255u;
                }
            }
        }
    }
    const struct inq_rect_i32 full = { 0, 0, 0u, 0u };
    const struct inq_rgba8 white = { 255u, 255u, 255u, 255u };
    const struct inq_rgba8 colors[4] = {
        { 255u, 80u, 40u, 255u }, { 40u, 255u, 80u, 220u },
        { 80u, 40u, 255u, 200u }, { 255u, 255u, 120u, 255u }
    };
    const int32_t quad1[8] = { 20, 140, 400, 140, 20, 360, 400, 360 };
    const int32_t quad2[8] = { 410, 140, 760, 155, 420, 345, 770, 360 };
    inq_scene_init(scene, (struct inq_rgba8){ 21u, 37u, 53u, 255u });
    inq_scene_set_lightmap(scene, 110u, true, 390, 290, 180, 120u);
    CHECK(inq_scene_push_quad(scene, 0u, 0, sprite, quad1, colors));
    CHECK(inq_scene_push_quad(scene, 0u, 1, sprite, quad2, colors));
    CHECK(inq_scene_push_rect(scene, 0u, 2, (struct inq_rect_i32){ 100, 145, 300u, 170u },
                              (struct inq_rgba8){ 70u, 90u, 160u, 130u }));
    CHECK(inq_scene_push_rect(scene, 1u, 3, (struct inq_rect_i32){ 350, 295, 200u, 160u },
                              (struct inq_rgba8){ 190u, 40u, 100u, 170u }));
    const enum inq_blend_mode blends[] = { INQ_BLEND_ALPHA, INQ_BLEND_COLORKEY,
        INQ_BLEND_ADDITIVE, INQ_BLEND_SHADOW_MUL, INQ_BLEND_LIGHTMAP_ADD };
    for (size_t i = 0; i < sizeof blends / sizeof blends[0]; ++i) {
        struct inq_rect_i32 dst = { 80 + (int32_t)i * 110, 125 + (int32_t)i * 45,
                                    i < 2u ? 64u : 130u, i < 2u ? 64u : 160u };
        CHECK(inq_scene_push_sprite(scene, 0u, (int32_t)(10u + i), sprite, full, dst, white, i >= 2u));
        inq_scene_set_last_blend(scene, blends[i]);
    }
    for (int32_t i = 0; i < 3; ++i) {
        CHECK(inq_scene_push_sprite(scene, (uint8_t)(2 + i % 2), i, sprite, full,
                                    (struct inq_rect_i32){ 650, 120 + i * 150, 100u, 90u }, white, false));
    }
    for (size_t i = 0; i < 4u; ++i) {
        struct inq_surface_view wide = { wide_texels[i], 69u, 40u, 69u * 4u, 0u };
        CHECK(inq_scene_push_sprite(scene, 3u, (int32_t)(10u + i), wide, full,
                                    (struct inq_rect_i32){ 40 + (int32_t)i * 100, 135, 69u, 40u }, white, false));
        inq_scene_set_last_blend(scene, wide_blends[i]);
    }
    struct inq_sw_fb fb1 = { 0 }, fb4 = { 0 };
    CHECK(inq_sw_fb_create(&fb1, 800u, 600u));
    CHECK(inq_sw_fb_create(&fb4, 800u, 600u));
    inq_band_pool_set_threads(1);
    CHECK(inq_sw_fb_render_scene(&fb1, scene));
    uint64_t digest1 = inq_sw_fb_digest(&fb1);
    inq_band_pool_set_threads(4);
    CHECK(inq_sw_fb_render_scene(&fb4, scene));
    uint64_t digest4 = inq_sw_fb_digest(&fb4);
    CHECK(digest1 != 0u && digest1 == digest4);
    CHECK(memcmp(fb1.rgba, fb4.rgba, fb1.size_bytes) == 0);
    *render_digest = digest1;

    size_t src_size = 320u * 240u * 4u, dst_size = 640u * 480u * 4u;
    uint8_t *src = malloc(src_size), *out1 = malloc(dst_size), *out4 = malloc(dst_size);
    CHECK(src != NULL && out1 != NULL && out4 != NULL);
    for (size_t i = 0; i < src_size; ++i) src[i] = (uint8_t)(i * 37u + i / 127u);
    inq_band_pool_set_threads(1);
    CHECK(inq_xbr_scale_rgba(src, 320, 240, out1, 2));
    inq_band_pool_set_threads(4);
    CHECK(inq_xbr_scale_rgba(src, 320, 240, out4, 2));
    CHECK(memcmp(out1, out4, dst_size) == 0);
    free(src); free(out1); free(out4);

    struct inq_renderer *ren = inq_renderer_create(NULL, INQ_RENDER_SOFTWARE, 800u, 600u);
    CHECK(ren != NULL);
    struct inq_display_opts opts;
    inq_renderer_get_display_opts(ren, &opts);
    opts.filter = INQ_FILTER_LINEAR; opts.crt_scanlines = true;
    opts.curved_screen = true; opts.borders = INQ_BORDERS_TOUCH;
    inq_renderer_set_display_opts(ren, &opts);
    struct inq_side_borders sb;
    inq_side_borders_init(&sb);
    struct inq_border_state st = { 0 };
    st.mode = INQ_BORDERS_TOUCH; st.context = INQ_BORDER_CTX_GAMEPLAY;
    st.game_w = 800; st.game_h = 600; st.border_px_w = 160; st.border_px_h = 720;
    st.display_opts = opts;
    CHECK(inq_side_borders_update(&sb, &st));
    inq_renderer_set_side_borders(ren, sb.left_rgba, sb.panel_w, sb.panel_h,
                                  sb.right_rgba, sb.panel_w, sb.panel_h, sb.generation, true);
    const char *tmpdir = getenv("TMPDIR");
    if (is_disallowed_tmp(tmpdir)) tmpdir = access("/srv/storage/tmp", W_OK) == 0 ? "/srv/storage/tmp" : "/tmp";
    char path1[4096], path4[4096];
    int n1 = snprintf(path1, sizeof path1, "%s/inq_band_1_%lld.ppm", tmpdir, (long long)getpid());
    int n4 = snprintf(path4, sizeof path4, "%s/inq_band_4_%lld.ppm", tmpdir, (long long)getpid());
    CHECK(n1 >= 0 && (size_t)n1 < sizeof path1 && n4 >= 0 && (size_t)n4 < sizeof path4);
    inq_band_pool_set_threads(1);
    CHECK(inq_renderer_present(ren, scene));
    CHECK(inq_renderer_dump_presented_ppm(ren, 1280, 720, path1));
    inq_band_pool_set_threads(4);
    CHECK(inq_renderer_present(ren, scene));
    CHECK(inq_renderer_dump_presented_ppm(ren, 1280, 720, path4));
    FILE *f1 = fopen(path1, "rb"), *f4 = fopen(path4, "rb");
    CHECK(f1 != NULL && f4 != NULL);
    int c1, c4;
    do {
        c1 = fgetc(f1); c4 = fgetc(f4);
        CHECK(c1 == c4);
    } while (c1 != EOF);
    CHECK(!ferror(f1) && !ferror(f4));
    CHECK(fclose(f1) == 0 && fclose(f4) == 0);
    CHECK(remove(path1) == 0 && remove(path4) == 0);
    inq_side_borders_destroy(&sb);
    inq_renderer_destroy(ren);
    inq_sw_fb_destroy(&fb1); inq_sw_fb_destroy(&fb4);
    free(scene);
    inq_band_pool_set_threads(0);
    return 0;
}

static int test_wave3_subpixel_fx_and_present_paths(void)
{
    int result = 1;
    struct inq_scene *scene = calloc(1u, sizeof *scene);
    struct inq_world *w = calloc(1u, sizeof *w);
    struct inq_sw_fb fb = { 0 };
    struct inq_renderer *ren = NULL;
    const uint8_t pixels[16] = {
        255u, 255u, 255u, 255u, 200u, 30u, 40u, 255u,
        20u, 220u, 60u, 255u, 30u, 40u, 200u, 255u
    };
    const uint8_t cursor_pixels[4u * 4u * 4u] = { 255u, 255u, 255u, 255u };
    const struct inq_surface_view sv = { pixels, 2u, 2u, 8u, 0u };
    const struct inq_surface_view cursor = { cursor_pixels, 4u, 4u, 16u, 0u };
    const struct inq_rgba8 white = { 255u, 255u, 255u, 255u };
    const struct inq_rgba8 colors[4] = { white, white, white, white };
    const int32_t quad[8] = { 30, 30, 40, 30, 30, 40, 40, 40 };
#define WAVE3_CHECK(cond) do { if (!(cond)) { \
    fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); \
    goto cleanup; } } while (0)
    WAVE3_CHECK(scene != NULL && w != NULL);
    WAVE3_CHECK(inq_sw_fb_create(&fb, 64u, 64u));
    inq_scene_init(scene, (struct inq_rgba8){ 10u, 20u, 30u, 255u });
    WAVE3_CHECK(inq_scene_push_rect(scene, 0u, 0, (struct inq_rect_i32){ 2, 2, 12u, 12u }, white));
    WAVE3_CHECK(inq_scene_push_sprite(scene, 0u, 1, sv, (struct inq_rect_i32){ 0, 0, 2u, 2u },
                                      (struct inq_rect_i32){ 16, 16, 8u, 8u }, white, false));
    WAVE3_CHECK(inq_scene_push_quad(scene, 0u, 2, sv, quad, colors));
    inq_scene_set_lightmap(scene, 40u, true, 32, 32, 24, 180u);
    WAVE3_CHECK(inq_sw_fb_render_scene(&fb, scene));
    uint64_t base_digest = inq_sw_fb_digest(&fb);
    inq_scene_apply_subpixel_range(scene, 0u, 0.375f, -0.625f);
    inq_scene_set_lightmap_subpixel(scene, 0.5f, -0.25f);
    WAVE3_CHECK(scene->cmds[0].sub_x == 0.375f && scene->cmds[0].sub_y == -0.625f);
    WAVE3_CHECK(scene->player_light_sub_x == 0.5f);
    WAVE3_CHECK(inq_sw_fb_render_scene(&fb, scene));
    WAVE3_CHECK(inq_sw_fb_digest(&fb) == base_digest);

    ren = inq_renderer_create(NULL, INQ_RENDER_SOFTWARE, 640u, 480u);
    WAVE3_CHECK(ren != NULL && inq_renderer_present(ren, scene));
    uint64_t present_digest = inq_renderer_last_digest(ren);
    struct inq_display_opts opts;
    inq_renderer_get_display_opts(ren, &opts);
    opts.crt_scanlines = true; opts.curved_screen = false;
    opts.borders = INQ_BORDERS_OFF; opts.stretch_fill = true;
    inq_renderer_set_display_opts(ren, &opts);
    inq_renderer_set_cursor_overlay(ren, cursor, 4, 4, true);
    WAVE3_CHECK(inq_renderer_present(ren, scene));
    WAVE3_CHECK(inq_renderer_last_digest(ren) == present_digest);
    opts.curved_screen = true;
    inq_renderer_set_display_opts(ren, &opts);
    inq_renderer_set_cursor_overlay(ren, cursor, 4, 4, false);
    WAVE3_CHECK(inq_renderer_present(ren, scene));
    WAVE3_CHECK(inq_renderer_last_digest(ren) == present_digest);

    w->img_cache = inq_img_cache_create(4096u, 8u);
    w->vfs = inq_vfs_create();
    WAVE3_CHECK(w->img_cache != NULL && w->vfs != NULL);
    const struct inq_img_info info = { .w = 1u, .h = 1u, .bpp = 32u, .has_alpha = 1u };
    const uint8_t pixel[4] = { 255u, 255u, 255u, 255u };
    struct inq_ani_frame frame = { .cache_key = 1u, .path_len = 1u, .path = "x" };
    WAVE3_CHECK(inq_img_cache_put_rgba(w->img_cache, frame.cache_key, &info, pixel, sizeof pixel) == INQ_FMT_OK);
    struct inq_ani_fx_keyframe keys[2] = { { .delay_ms = 100u }, { .delay_ms = 100u } };
    for (size_t i = 0u; i < 4u; ++i) {
        keys[0].corner_rgba[i][3] = 255u;
        keys[1].corner_rgba[i][0] = 200u; keys[1].corner_rgba[i][1] = 100u;
        keys[1].corner_rgba[i][2] = 50u; keys[1].corner_rgba[i][3] = 255u;
    }
    struct inq_ani anim = { .enabled = true, .frame_count = 1u, .frames = &frame,
                            .box = { 10, 10, 1, 1 }, .has_fx_color = true,
                            .fx_keyframe_count = 2u, .fx_keyframes = keys };
    w->level_gfx.anims = &anim; w->level_gfx.anim_count = 1u;
    w->level_gfx.root_layout[17] = 1u;
    w->suppress_scene_cursor = true;
    struct inq_rgba8 endpoint = { 0 };
    for (unsigned pass = 0u; pass < 4u; ++pass) {
        w->tick = pass == 3u ? 2u : 1u;
        w->fx_interp_enabled = pass != 0u;
        w->interp_valid = true;
        w->render_alpha_q16 = pass == 1u ? 32768u : (pass == 3u ? 0u : 65536u);
        inq_world_render_scene(scene, w, 64u, 64u, 0, 0, 0, false, 0, NULL, NULL);
        const struct inq_draw_cmd *sprite = NULL;
        for (size_t i = 0u; i < scene->count; ++i)
            if (scene->cmds[i].kind == INQ_DRAW_SPRITE && scene->cmds[i].sprite.rgba == inq_img_cache_get_id(w->img_cache, frame.cache_key, NULL, NULL))
                sprite = &scene->cmds[i];
        WAVE3_CHECK(sprite != NULL && sprite->color.a == 255u);
        if (pass == 0u)
            WAVE3_CHECK(sprite->color.r == 0u && sprite->color.g == 0u && sprite->color.b == 0u);
        else if (pass == 1u)
            WAVE3_CHECK(sprite->color.r >= 25u && sprite->color.r <= 40u &&
                        sprite->color.g >= 15u && sprite->color.g <= 19u &&
                        sprite->color.b >= 7u && sprite->color.b <= 10u);
        else if (pass == 2u) {
            endpoint = sprite->color;
            WAVE3_CHECK(endpoint.r == 66u && endpoint.g == 33u && endpoint.b == 17u && endpoint.a == 255u);
        } else
            WAVE3_CHECK(sprite->color.r == endpoint.r && sprite->color.g == endpoint.g &&
                        sprite->color.b == endpoint.b && sprite->color.a == endpoint.a);
    }
    result = 0;
cleanup:
    if (w) {
        free_world_fg_scratch(w);
        inq_img_cache_destroy(w->img_cache);
        inq_vfs_destroy(w->vfs);
    }
    inq_renderer_destroy(ren);
    inq_sw_fb_destroy(&fb);
    free(w);
    free(scene);
#undef WAVE3_CHECK
    return result;
}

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
    CHECK(!s1->world_subpan_active);
    s1->world_subpan_active = true;
    inq_scene_clear(s1, bg);
    CHECK(!s1->world_subpan_active);
    /* Exercise every layer, unsorted keys, and equal-key submission order. */
    const uint8_t layers[] = { 3u, 1u, 0u, 2u, 3u, 3u, 3u };
    const int32_t keys[] = { 2, 0, 0, 0, 1, 2, 0 };
    for (size_t i = 0u; i < sizeof layers; ++i)
        CHECK(inq_scene_push_rect(s1, layers[i], keys[i],
              (struct inq_rect_i32){ 0, 0, 1u, 1u },
              (struct inq_rgba8){ (uint8_t)(i + 1u), 0u, 0u, 255u }));
    *s2 = *s1;
    inq_scene_sort(s2);
    const uint32_t expected_order[] = { 2u, 1u, 3u, 6u, 4u, 0u, 5u };
    for (size_t i = 0u; i < sizeof expected_order / sizeof expected_order[0]; ++i)
        CHECK(s2->cmds[i].submit_order == expected_order[i]);
    CHECK(inq_sw_fb_render_scene(&fb, s1));
    CHECK(fb.rgba[0] == 6u);
    inq_scene_clear(s1, bg);

    static const uint8_t sprite_px[16] = {
        200u, 40u, 20u, 255u,   40u, 200u, 20u, 255u,
        20u, 40u, 200u, 128u,    0u,   0u,  0u,   0u
    };
    struct inq_surface_view sp = { sprite_px, 2u, 2u, 8u, 0u };
    struct inq_surface_view bad_stride = { sprite_px, 2u, 2u, 4u, 0u };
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

    CHECK(inq_renderer_resize(ren, 1024u, 768u));
    CHECK(inq_renderer_present(ren, s1));
    const uint64_t resized_digest = inq_renderer_last_digest(ren);
    CHECK(resized_digest != 0u);
    struct inq_sw_fb ref_1024;
    CHECK(inq_sw_fb_create(&ref_1024, 1024u, 768u));
    CHECK(inq_sw_fb_render_scene(&ref_1024, s1));
    CHECK(resized_digest == inq_sw_fb_digest(&ref_1024));
    inq_sw_fb_destroy(&ref_1024);

    CHECK(!inq_renderer_resize(ren, 0u, 600u));
    CHECK(inq_renderer_last_digest(ren) == resized_digest);
    CHECK(inq_renderer_present(ren, s1));
    CHECK(inq_renderer_last_digest(ren) == resized_digest);
    CHECK(!inq_renderer_resize(ren, INQ_RENDER_MAX_DIM + 1u, 600u));
    CHECK(inq_renderer_last_digest(ren) == resized_digest);
    CHECK(inq_renderer_present(ren, s1));
    CHECK(inq_renderer_last_digest(ren) == resized_digest);
    CHECK(inq_renderer_resize(ren, 1024u, 768u));
    inq_renderer_destroy(ren);
    free(s1);
    free(s2);
    CHECK(test_display_layout_and_curve() == 0);
    CHECK(test_xbr_cpu_and_side_borders() == 0);
    CHECK(test_render_digest_invariance_and_dump_presented() == 0);
    CHECK(test_vfs_image_pipeline() == 0);
    CHECK(test_quad_rasterizer() == 0);
    CHECK(test_ppm_and_bfi_text() == 0);
    CHECK(test_clipped_glyph_and_degenerate_quad() == 0);
    CHECK(test_blend_modes() == 0);
    CHECK(test_world_render_npc_and_panels() == 0);
    CHECK(test_l309_mounted_render() == 0);
    CHECK(test_l310_input_overlay() == 0);
    CHECK(test_l401_bfi_diacritics() == 0);
    CHECK(test_l502b_gfx_panels() == 0);
    CHECK(test_l503_fast_paths_and_anim_hash() == 0);
    CHECK(test_l503_modal_visual_fixes() == 0);
    CHECK(test_npc_combat_flyer_and_pill_layout() == 0);
    CHECK(test_v3_render_quad_blend_lightmap() == 0);
    CHECK(test_warm_lightmap() == 0);
    CHECK(test_sw_biome_hud_isolation() == 0);
    uint64_t render_digest = 0u;
    CHECK(test_smoothness_render_paths() == 0);
    CHECK(test_wave3_subpixel_fx_and_present_paths() == 0);
    CHECK(test_band_pool_and_parallel_determinism(&render_digest) == 0);
    printf("RENDER_DIGEST=0x%016llx\n", (unsigned long long)render_digest);
    return 0;
}
