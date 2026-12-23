/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../src/core/core.h"
#include "../src/core/lru.h"
#include "../src/fmt/fmt_img.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdlib.h>
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "%d: %s\n", __LINE__, #cond); return 1; } } while (0)
#define ERR(call, expected) do { enum inq_fmt_err e = (call); CHECK(e == (expected)); inq_hash64_u32_le(h, (uint32_t)e); } while (0)
#define PIX(expected) do { CHECK(memcmp(dst, expected, sizeof(expected)) == 0); inq_hash64_bytes(h, dst, sizeof(expected)); } while (0)
#define TGA(n, cap) inq_tga_decode_into(tga, (n), dst, (cap), &info)
#define BMP(n, cap) inq_bmp_decode_into(bmp, (n), dst, (cap), &info)
static int test_tga(struct inq_hash64 *h)
{
    uint8_t tga[32] = {[2] = 2, [12] = 3, [14] = 1, [16] = 16, [17] = 0x21};
    uint8_t dst[24];
    struct inq_img_info info;
    const uint8_t a1[] = {255,0,255,0, 0,0,0,255, (7*255+15)/31,0,0,255};
    const uint8_t raw[] = {3,2,1,255, 6,5,4,255, 9,8,7,255, 12,11,10,255};
    const uint8_t bottom[] = {9,8,7,255, 12,11,10,255, 3,2,1,255, 6,5,4,255};
    const uint8_t flipped[] = {12,11,10,255, 9,8,7,255, 6,5,4,255, 3,2,1,255};
    const uint8_t rle[] = {3,2,1,17, 3,2,1,17, 6,5,4,37};
    memcpy(tga + 18, "\x1f\x7c\x00\x80\x00\x9c", 6);
    ERR(inq_tga_probe(tga, 24, &info), INQ_FMT_OK);
    CHECK(info.w == 3 && info.h == 1 && info.bpp == 16 && info.has_alpha);
    ERR(TGA(24, sizeof(dst)), INQ_FMT_OK); PIX(a1);
    tga[12] = tga[14] = 2; tga[16] = 24; tga[17] = 0x20;
    memcpy(tga + 18, "\1\2\3\4\5\6\7\10\11\12\13\14", 12);
    ERR(TGA(30, sizeof(dst)), INQ_FMT_OK); PIX(raw);
    tga[17] = 0; ERR(TGA(30, sizeof(dst)), INQ_FMT_OK); PIX(bottom);
    tga[17] = 0x10; ERR(TGA(30, sizeof(dst)), INQ_FMT_OK); PIX(flipped);
    tga[2] = 10; tga[12] = 3; tga[14] = 1; tga[16] = 32; tga[17] = 0x28;
    memcpy(tga + 18, "\x81\1\2\3\21\0\4\5\6\45", 10);
    ERR(TGA(28, sizeof(dst)), INQ_FMT_OK); PIX(rle);
    ERR(TGA(27, sizeof(dst)), INQ_FMT_ERR_TRUNCATED);
    ERR(TGA(28, 11), INQ_FMT_ERR_OVERFLOW);
    tga[18] = 0x83; ERR(TGA(28, sizeof(dst)), INQ_FMT_ERR_BAD_DATA);
    tga[12] = 0; ERR(TGA(28, sizeof(dst)), INQ_FMT_ERR_BAD_DATA);
    tga[12] = 1; tga[13] = 16; ERR(TGA(28, sizeof(dst)), INQ_FMT_ERR_BAD_DATA);
    ERR(inq_tga_probe((const uint8_t *)"ANIM", 4, &info), INQ_FMT_ERR_IS_ANIM);
    return 0;
}
static void make_bmp(uint8_t *bmp, uint8_t width, uint32_t height, uint8_t bpp)
{
    memset(bmp, 0, 78);
    bmp[0] = 'B'; bmp[1] = 'M'; bmp[2] = bpp == 24 ? 78 : 70;
    bmp[10] = 54; bmp[14] = 40; bmp[18] = width; bmp[26] = 1; bmp[28] = bpp;
    for (unsigned i = 0; i < 4; ++i) bmp[22 + i] = (uint8_t)(height >> (8 * i));
}
static int test_bmp(struct inq_hash64 *h)
{
    uint8_t bmp[78], dst[24];
    struct inq_img_info info;
    const uint8_t padded[] = {6,6,6,255, 5,5,5,255, 4,4,4,255, 1,1,1,255, 2,2,2,255, 3,3,3,255};
    const uint8_t top[] = {3,2,1,4, 7,6,5,8, 11,10,9,12, 15,14,13,16};
    const uint8_t luma[] = {6,6,6,6, 5,5,5,5, 4,4,4,4, 1,1,1,1, 2,2,2,2, 3,3,3,3};
    make_bmp(bmp, 3, 2, 24);
    memcpy(bmp + 54, "\1\1\1\2\2\2\3\3\3xxx\6\6\6\5\5\5\4\4\4yyy", 24);
    ERR(BMP(78, sizeof(dst)), INQ_FMT_OK); PIX(padded);
    inq_img_apply_luma_alpha(dst, 3u, 2u); PIX(luma);
    make_bmp(bmp, 2, UINT32_MAX - 1, 32);
    for (unsigned i = 0; i < 16; ++i) bmp[54 + i] = (uint8_t)(i + 1);
    ERR(inq_bmp_probe(bmp, 70, &info), INQ_FMT_OK); CHECK(info.top_down && info.bpp == 32);
    ERR(BMP(70, sizeof(dst)), INQ_FMT_OK); PIX(top);
    ERR(BMP(70, 15), INQ_FMT_ERR_OVERFLOW);
    ERR(BMP(69, sizeof(dst)), INQ_FMT_ERR_TRUNCATED);
    bmp[0] = 0; ERR(BMP(70, sizeof(dst)), INQ_FMT_ERR_BAD_MAGIC); bmp[0] = 'B';
    bmp[30] = 1; ERR(BMP(70, sizeof(dst)), INQ_FMT_ERR_UNSUPPORTED);
    make_bmp(bmp, 2, UINT32_C(0x80000000), 32);
    ERR(BMP(70, sizeof(dst)), INQ_FMT_ERR_BAD_DATA);
    return 0;
}
static size_t utf16(uint8_t *dst, const char *s)
{
    size_t n = 2;
    dst[0] = 0xff; dst[1] = 0xfe;
    for (; *s; ++s) {
        unsigned c = (unsigned char)*s;
        if (c >= 0xc0) { ++s; c = ((c & 31u) << 6) | ((unsigned char)*s & 63u); }
        dst[n++] = (uint8_t)c; dst[n++] = (uint8_t)(c >> 8);
    }
    return n;
}
static int test_bfi(struct inq_hash64 *h)
{
    uint8_t data[512]; struct inq_bfi_font font = {0};
    const char header[] = "FileVersion=1.0\nDefaultChar='?'\nBreakChar=' '\n";
    const char glyphs[] = "Character='?' u1=-1.0\nCharacter='A'\nCharacter='''\n"
                          "Character='\xc4\x8d'\nCharacter='\xc3\xa9'\nCharacter='\xc3\xb1'\n";
    const uint32_t codes[] = {'?', 'A', '\'', 0x010d, 0x00e9, 0x00f1};
    char input[256]; snprintf(input, sizeof(input), "%s%s", header, glyphs);
    size_t n = utf16(data, input);
    enum inq_fmt_err e = inq_bfi_parse(data, n, &font);
    int ok = e == INQ_FMT_OK && font.default_char == '?' && font.break_char == ' ' && font.glyph_count == 6;
    for (size_t i = 0; ok && i < sizeof(codes)/sizeof(*codes); ++i) {
        const struct inq_bfi_glyph *g = inq_bfi_find_glyph(&font, codes[i]);
        ok = g && g->codepoint == codes[i] && (i != 0 || g->u1 == -1.0f);
        if (ok) inq_hash64_u32_le(h, g->codepoint);
    }
    const struct inq_bfi_glyph *fallback = ok ? inq_bfi_find_glyph(&font, 0xffff) : NULL;
    ok = ok && fallback && fallback->codepoint == '?'; font.default_char = 0xfffe;
    ok = ok && !inq_bfi_find_glyph(&font, 0xffff); inq_bfi_free(&font); CHECK(ok);
    data[0] = 0; e = inq_bfi_parse(data, n, &font); inq_bfi_free(&font); CHECK(e == INQ_FMT_ERR_BAD_MAGIC);
    data[0] = 0xff; e = inq_bfi_parse(data, n-1, &font); inq_bfi_free(&font); CHECK(e == INQ_FMT_ERR_BAD_DATA);
    snprintf(input, sizeof(input), "%sCharacter='A' u1=1.5\n", header);
    n = utf16(data, input); e = inq_bfi_parse(data, n, &font); inq_bfi_free(&font); CHECK(e == INQ_FMT_ERR_BAD_DATA);
    return 0;
}
static int test_cache(struct inq_hash64 *h)
{
    struct inq_lru_stats s; const size_t limits[] = {0, SIZE_MAX};
    for (size_t i = 0; i < 2; ++i) {
        struct inq_img_cache *c = inq_img_cache_create(limits[i], 8); CHECK(c);
        inq_img_cache_stats(c, &s); inq_img_cache_destroy(c); CHECK(s.max_bytes == INQ_SPRITE_CACHE_MAX_BYTES);
    }
    uint8_t bmp[78], tga[21] = {[2]=2, [12]=1, [14]=1, [16]=24, [18]=9};
    make_bmp(bmp, 3, 2, 24); memset(bmp + 54, 37, 24);
    struct inq_img_cache *c = inq_img_cache_create(512, 4); CHECK(c);
    struct inq_img_info info;
    int ok = inq_img_cache_put_tga(c, 1, tga, sizeof(tga)) == INQ_FMT_OK && inq_img_cache_get(c, 1, &info);
    for (uint64_t k = 2; ok && k <= 8; ++k) {
        ok = inq_img_cache_put_bmp(c, k, bmp, sizeof(bmp), k % 2 == 0) == INQ_FMT_OK;
        const uint8_t *rgba = ok ? inq_img_cache_get(c, k, &info) : NULL;
        ok = rgba && info.w == 3 && info.h == 2 && rgba[3] == (k % 2 == 0 ? 37 : 255);
        if (ok) inq_hash64_bytes(h, rgba, 24);
    }
    ok = ok && !inq_img_cache_get(c, 1, &info); inq_img_cache_stats(c, &s);
    inq_img_cache_destroy(c); CHECK(ok && s.hits == 8 && s.misses == 1 && s.evictions > 0 && s.used_bytes <= 512);
    inq_hash64_u64_le(h, s.hits); return 0;
}
static int test_cache_key_norm_and_put_rgba(void)
{
    uint64_t key = inq_img_cache_key_norm("graphics/a.tga", 14u, false);
    CHECK(key != 0u && key == inq_img_cache_key_norm("graphics/a.tga", 14u, false));
    CHECK(key != inq_img_cache_key_norm("graphics/a.tga", 14u, true));
    CHECK(key != inq_img_cache_key_norm("graphics/b.tga", 14u, false));

    struct inq_img_cache *cache = inq_img_cache_create(512u, 4u);
    CHECK(cache);
    struct inq_img_info info = {.w = 4u, .h = 4u}, got;
    uint8_t rgba[4u * 4u * 4u];
    memset(rgba, 0x35, sizeof(rgba));
    CHECK(inq_img_cache_put_rgba(NULL, key, &info, rgba, sizeof(rgba)) == INQ_FMT_ERR_INVALID_ARG);
    CHECK(inq_img_cache_put_rgba(cache, key, NULL, rgba, sizeof(rgba)) == INQ_FMT_ERR_INVALID_ARG);
    CHECK(inq_img_cache_put_rgba(cache, key, &info, NULL, sizeof(rgba)) == INQ_FMT_ERR_INVALID_ARG);
    info.w = 0u;
    CHECK(inq_img_cache_put_rgba(cache, key, &info, rgba, sizeof(rgba)) == INQ_FMT_ERR_INVALID_ARG);
    info.w = 4u; info.h = 0u;
    CHECK(inq_img_cache_put_rgba(cache, key, &info, rgba, sizeof(rgba)) == INQ_FMT_ERR_INVALID_ARG);
    info.h = 4u;
    CHECK(inq_img_cache_put_rgba(cache, key, &info, rgba, sizeof(rgba) - 1u) == INQ_FMT_ERR_OVERFLOW);
    CHECK(inq_img_cache_put_rgba(cache, key, &info, rgba, sizeof(rgba)) == INQ_FMT_OK);
    uint64_t id = 0u, updated_id = 0u;
    const uint8_t *pixels = inq_img_cache_get_id(cache, key, &got, &id);
    CHECK(pixels && got.w == 4u && got.h == 4u && id != 0u &&
          memcmp(pixels, rgba, sizeof(rgba)) == 0);
    memset(rgba, 0xa7, sizeof(rgba));
    CHECK(inq_img_cache_put_rgba(cache, key, &info, rgba, sizeof(rgba)) == INQ_FMT_OK);
    pixels = inq_img_cache_get_id(cache, key, &got, &updated_id);
    CHECK(pixels && got.w == 4u && got.h == 4u && updated_id != 0u && updated_id != id &&
          memcmp(pixels, rgba, sizeof(rgba)) == 0);
    inq_img_cache_destroy(cache);
    return 0;
}
#define REJECT(parse, release, expected) do { \
    enum inq_fmt_err status = (parse); \
    release; \
    ERR(status, expected); \
} while (0)

static int test_fpf(struct inq_hash64 *h)
{
    /* Chunks at 12, 23, 37, 48 and 56, with a nested chunk at 60. */
    uint8_t data[179] = {
        'F', 'P', 'F', 'B', [8] = 59,
        [12] = 0x0e, [13] = 1, [23] = 0x2e, [24] = 1,
        [37] = 0x28, [48] = 0x08, [56] = 0x20, [60] = 0x0e, [61] = 1,
        [71] = 1, [75] = 2, [79] = 3, [83] = 4, [87] = 5, [91] = 6,
        [92] = 2, [96] = 7, [136] = 8, [137] = 9, [177] = 10
    };
    struct inq_fpf fpf = {0};
    size_t n = sizeof(data) - 1;
    enum inq_fmt_err status = inq_fpf_parse(data, n, &fpf);
    int ok = status == INQ_FMT_OK && fpf.version == 0 && fpf.payload_size == 59 &&
             fpf.point_count == 3 && fpf.bbox[0] == 1 && fpf.bbox[1] == 2 &&
             fpf.bbox[2] == 3 && fpf.bbox[3] == 4 && fpf.tail_u32 == 5 &&
             fpf.tail_u8 == 6 && fpf.rec_count == 2 && fpf.recs[0].raw[0] == 7 &&
             fpf.recs[0].raw[40] == 8 && fpf.recs[1].raw[0] == 9 && fpf.recs[1].raw[40] == 10;
    if (ok) inq_hash64_bytes(h, fpf.recs, 82);
    inq_fpf_free(&fpf); CHECK(ok);
    data[0] = 0; REJECT(inq_fpf_parse(data, n, &fpf), inq_fpf_free(&fpf), INQ_FMT_ERR_BAD_MAGIC);
    data[0] = 'F'; data[4] = 1;
    REJECT(inq_fpf_parse(data, n, &fpf), inq_fpf_free(&fpf), INQ_FMT_ERR_UNSUPPORTED);
    data[4] = 0; data[12] = 0xff;
    REJECT(inq_fpf_parse(data, n, &fpf), inq_fpf_free(&fpf), INQ_FMT_ERR_UNSUPPORTED);
    data[12] = 0x0e;
    REJECT(inq_fpf_parse(data, sizeof(data), &fpf), inq_fpf_free(&fpf), INQ_FMT_ERR_BAD_DATA);
    REJECT(inq_fpf_parse(data, 70, &fpf), inq_fpf_free(&fpf), INQ_FMT_ERR_TRUNCATED);
    return 0;
}

static const char ani_path[] = "ui\\btn\\ok.tga";

static int test_ani(struct inq_hash64 *h)
{
    uint8_t v0[152] = {'A', 'N', 'I', 'M', [38] = 1, [46] = 2, [50] = 3,
                       [78] = 4, [88] = 1, [109] = 1, [126] = 8};
    memcpy(v0 + 130, "test.pdc", 8);
    struct inq_ani ani = {0};
    uint64_t pdc_hash0 = 0u;
    for (size_t trailer = 6; trailer <= 14; trailer += 8) {
        enum inq_fmt_err status = inq_ani_parse(v0, 138 + trailer, &ani);
        int ok = status == INQ_FMT_OK && ani.kind == INQ_ANI_KIND_ANIM && ani.version == 0 &&
                 ani.has_pdc == 1 && ani.pdc_count == 1 && ani.frame_count == 1 &&
                 !ani.frames[0].path[0] && ani.frames[0].dx == 2 && ani.frames[0].dy == 3 &&
                 ani.frames[0].delay_ms == 4;
        if (ok) inq_hash64_u32_le(h, ani.pdc_count);
        if (trailer == 6u)
            pdc_hash0 = ani.footer_hash;
        inq_ani_free(&ani); CHECK(ok);
    }
    v0[130] = 'b';
    enum inq_fmt_err mutated_status = inq_ani_parse(v0, 138u + 6u, &ani);
    int mutated_ok = mutated_status == INQ_FMT_OK && ani.footer_hash != pdc_hash0;
    inq_hash64_u64_le(h, pdc_hash0);
    inq_ani_free(&ani);
    v0[130] = 't';
    CHECK(mutated_ok);
    for (uint8_t quad = 0; quad <= 1; ++quad) {
        uint8_t v1[160] = {'A', 'N', 'I', 'M', [4] = 1, [38] = 1,
                           [43] = 9, [47] = 10, [51] = 11};
        size_t str = 55 + 24u * quad, footer = str + 4 + sizeof(ani_path) - 1 + 8;
        v1[42] = quad; v1[str] = sizeof(ani_path) - 1;
        const int32_t quad_coords[] = {10, 11, -257, 512, -4097, 8192, -65537, 131072};
        if (quad == 1) {
            for (size_t q = 2; q < 8; ++q) {
                uint32_t coord = (uint32_t)quad_coords[q];
                for (unsigned byte = 0; byte < 4; ++byte)
                    v1[47 + q * 4 + byte] = (uint8_t)(coord >> (byte * 8));
            }
        }
        memcpy(v1 + str + 4, ani_path, sizeof(ani_path) - 1);
        v1[footer + 5] = 1; v1[footer + 10] = (uint8_t)(1u + quad);
        if (!quad) v1[footer + 6 + 17] = 1;
        if (!quad) {
            for (uint8_t count = 0u; count <= 2u; count += 2u) {
                uint8_t sample[sizeof v1 + 36u + 65u] = {0};
                memcpy(sample, v1, footer);
                sample[footer] = 1u;
                sample[footer + 13u] = 2u;
                sample[footer + 17u] = 2u;
                sample[footer + 21u] = 3u;
                sample[footer + 25u] = 4u;
                size_t fx = footer + 36u + 6u;
                sample[fx - 1u] = 1u;
                sample[fx + 4u] = 1u;
                sample[fx + 17u] = count;
                struct inq_ani parsed;
                if (inq_ani_parse(sample, fx + 25u + (size_t)count * 20u + 1u,
                                  &parsed) != INQ_FMT_OK ||
                    !parsed.has_fx || parsed.fx_kind != 1u ||
                    parsed.fx_keyframe_count != count ||
                    !parsed.has_zgrid || parsed.zgrid_mw != 2u ||
                    parsed.zgrid_mh != 2u || parsed.zgrid_cw != 3u ||
                    parsed.zgrid_ch != 4u)
                    abort();
                inq_ani_free(&parsed);
            }
        }
        enum inq_fmt_err status = inq_ani_parse(v1, footer + 7 + (quad ? 23u : 45u), &ani);
        int ok = status == INQ_FMT_OK && ani.version == 1 && ani.has_fx == 1 && !ani.has_pdc &&
                 ani.frame_count == 1 && ani.frames[0].has_quad == quad &&
                 ani.frames[0].delay_ms == 9 && ani.frames[0].dx == 10 && ani.frames[0].dy == 11 &&
                 !strcmp(ani.frames[0].path, "ui/btn/ok.tga") &&
                 ani.frames[0].path_len == strlen(ani.frames[0].path) &&
                 ani.frames[0].cache_key != 0u &&
                 ani.frames[0].cache_key == inq_img_cache_key_norm(ani.frames[0].path,
                                                                  ani.frames[0].path_len, false);
        if (ok && quad == 1) {
            ok = ani.frames[0].quad[0] == 10 && ani.frames[0].quad[1] == 11;
            for (size_t q = 2; q < 8; ++q)
                ok = ok && ani.frames[0].quad[q] == quad_coords[q];
        }
        if (ok) inq_hash64_u32_le(h, ani.frames[0].has_quad);
        inq_ani_free(&ani); CHECK(ok);
    }
    const uint8_t digits[] = {'2', '3', '4', '4', '5', '6'};
    const uint8_t counts[] = {57, 45, 45, 65, 45, 40};
    for (size_t i = 0; i < sizeof(digits); ++i) {
        uint8_t ax[96] = {'A', '0', '0', digits[i], i == 3};
        size_t count = counts[i], off = count + 8, n = off + 6 + sizeof(ani_path);
        ax[count] = 1; ax[count + 4] = (uint8_t)off;
        ax[off] = 0x34; ax[off + 1] = 0x12; ax[off + 2] = (uint8_t)(off + 6);
        memcpy(ax + off + 6, ani_path, sizeof(ani_path));
        enum inq_fmt_err status = inq_ani_parse(ax, n, &ani);
        int ok = status == INQ_FMT_OK &&
                 ani.kind == (enum inq_ani_kind)(INQ_ANI_KIND_A002 + digits[i] - '2') &&
                 ani.version == (uint32_t)(i == 3) && ani.frame_count == 1 &&
                 ani.frames[0].color_key == 0x1234 && !strcmp(ani.frames[0].path, "ui/btn/ok.tga");
        if (ok) inq_hash64_u32_le(h, (uint32_t)ani.kind * 2u + ani.version);
        inq_ani_free(&ani); CHECK(ok);
        if (i != 0) continue;
        ax[count] = 0;
        REJECT(inq_ani_parse(ax, n, &ani), inq_ani_free(&ani), INQ_FMT_ERR_BAD_DATA);
        ax[count] = 1; ax[off + 2] = 0;
        REJECT(inq_ani_parse(ax, n, &ani), inq_ani_free(&ani), INQ_FMT_ERR_BAD_DATA);
    }
    REJECT(inq_ani_parse(v0, 41, &ani), inq_ani_free(&ani), INQ_FMT_ERR_TRUNCATED);
    v0[0] = 0; REJECT(inq_ani_parse(v0, sizeof(v0), &ani), inq_ani_free(&ani), INQ_FMT_ERR_BAD_MAGIC);
    return 0;
}

static void lgfx_put_u32(uint8_t *dst, uint32_t v)
{
    dst[0] = (uint8_t)v; dst[1] = (uint8_t)(v >> 8);
    dst[2] = (uint8_t)(v >> 16); dst[3] = (uint8_t)(v >> 24);
}

static void build_nested_lgfx(uint8_t *buf, size_t cap, size_t depth,
                              size_t *out_len)
{
    size_t p = 84u;

    memset(buf, 0, cap);
    memcpy(buf, "LGFX", 4u);
    lgfx_put_u32(buf + 4u, 1u);
    lgfx_put_u32(buf + 30u, 4u);
    memcpy(buf + 34u, "root", 4u);
    lgfx_put_u32(buf + 80u, depth > 0u ? 1u : 0u);
    for (size_t i = 0; i < depth; ++i) {
        lgfx_put_u32(buf + p, (uint32_t)(i + 1u));
        lgfx_put_u32(buf + p + 5u, 1u);
        buf[p + 9u] = 'a';
        lgfx_put_u32(buf + p + 52u, i + 1u < depth ? 1u : 0u);
        p += 56u;
    }
    *out_len = p + 8u;
}

static int test_lgfx(struct inq_hash64 *h)
{
    enum { FIRST = 64, SECOND = FIRST + 49 + 24 + 6 + 1, TAIL = SECOND + 49 + 24 + 14 };
    /* pdc_ver == 0 selects a 6-byte trailer; pdc_ver == 1 selects 14 bytes. */
    uint8_t data[TAIL + 29] = {'L', 'G', 'F', 'X', [4] = 1, [8] = 1, [17] = 32, [18] = 3,
                               [21] = 88, [22] = 2, [25] = 7, [29] = 1, [30] = 4,
                               [59] = 2, [FIRST - 1] = 1, [SECOND - 1] = 1, [TAIL - 8] = 2};
    memcpy(data + 34, "root", 4);
    memcpy(data + FIRST, "ANIM", 4); memcpy(data + SECOND, "ANIM", 4);
    data[FIRST + 4] = data[SECOND + 4] = 1;
    data[FIRST + 48] = data[SECOND + 48] = 1;
    data[SECOND + 49] = 1;
    struct inq_lgfx lgfx = {0};
    enum inq_fmt_err status = inq_lgfx_parse(data, sizeof(data), &lgfx);
    int ok = status == INQ_FMT_OK && lgfx.version == 1 && lgfx.root_tag == 1 &&
             lgfx.root_rect[2] == 800 && lgfx.root_rect[3] == 600 && lgfx.root_id == 7 &&
             lgfx.root_flag == 1 && !strcmp(lgfx.root_name, "root") && lgfx.anim_count == 2 &&
             lgfx.anims[0].enabled == 1u && lgfx.anims[1].enabled == 1u &&
             lgfx.anims[0].has_pdc && lgfx.anims[1].has_pdc && lgfx.tail_offset == TAIL &&
             lgfx.tail_bytes == 29 && lgfx.has_tail_counts &&
             lgfx.root_grp_count == 0 && lgfx.root_widget_count == 0 &&
             lgfx.total_nodes == 1 && lgfx.total_anims == 2;
    if (ok) inq_hash64_u32_le(h, (uint32_t)(lgfx.total_nodes * 16u + lgfx.total_anims));
    inq_lgfx_free(&lgfx); CHECK(ok);

    data[FIRST - 1] = 0u;
    status = inq_lgfx_parse(data, sizeof(data), &lgfx);
    ok = status == INQ_FMT_OK && lgfx.anim_count == 2u &&
         lgfx.anims[0].enabled == 0u && lgfx.anims[1].enabled == 1u;
    if (ok) inq_hash64_u32_le(h, lgfx.anims[0].enabled);
    inq_lgfx_free(&lgfx);
    data[FIRST - 1] = 1u;
    CHECK(ok);
    REJECT(inq_lgfx_parse(data, TAIL + 28, &lgfx), inq_lgfx_free(&lgfx), INQ_FMT_ERR_TRUNCATED);
    REJECT(inq_lgfx_parse(data, TAIL + 10, &lgfx), inq_lgfx_free(&lgfx), INQ_FMT_ERR_TRUNCATED);
    data[TAIL] = 1;
    REJECT(inq_lgfx_parse(data, TAIL + 10, &lgfx), inq_lgfx_free(&lgfx), INQ_FMT_ERR_TRUNCATED);
    data[TAIL] = 0;
    data[TAIL + 1] = 1;
    REJECT(inq_lgfx_parse(data, sizeof(data), &lgfx), inq_lgfx_free(&lgfx), INQ_FMT_ERR_UNSUPPORTED);
    data[TAIL + 1] = 0;
    data[SECOND + 49] = 0;
    REJECT(inq_lgfx_parse(data, sizeof(data), &lgfx), inq_lgfx_free(&lgfx), INQ_FMT_ERR_BAD_DATA);
    data[SECOND + 49] = 1;
    data[0] = 0; REJECT(inq_lgfx_parse(data, sizeof(data), &lgfx), inq_lgfx_free(&lgfx), INQ_FMT_ERR_BAD_MAGIC);
    data[0] = 'L'; data[4] = 2;
    REJECT(inq_lgfx_parse(data, sizeof(data), &lgfx), inq_lgfx_free(&lgfx), INQ_FMT_ERR_UNSUPPORTED);
    data[4] = 1; REJECT(inq_lgfx_parse(data, 22, &lgfx), inq_lgfx_free(&lgfx), INQ_FMT_ERR_TRUNCATED);
    data[FIRST + 4] = 2;
    REJECT(inq_lgfx_parse(data, sizeof(data), &lgfx), inq_lgfx_free(&lgfx), INQ_FMT_ERR_UNSUPPORTED);

    /* Full recursive LGFX tree: root zgrid + widget (01 01 + chain15) + group + child node + zone */
    uint8_t tree[640] = {0};
    size_t p = 0;
    memcpy(tree, "LGFX", 4);
    lgfx_put_u32(tree + 4, 1); lgfx_put_u32(tree + 30, 4); memcpy(tree + 34, "root", 4);
    lgfx_put_u32(tree + 59, 2);
    p = 63;
    for (size_t a = 0; a < 2u; ++a) {
        tree[p++] = 1u;
        memcpy(tree + p, "ANIM", 4u);
        lgfx_put_u32(tree + p + 4u, 1u);
        p += 42u + 7u;
    }
    tree[p] = 1;
    tree[p + 1] = 0x5au;
    lgfx_put_u32(tree + p + 13, 2); lgfx_put_u32(tree + p + 17, 2);
    lgfx_put_u32(tree + p + 21, 28); lgfx_put_u32(tree + p + 25, 20);
    p += 29 + 8; /* 2x2 i16 cells at 200 */
    p += 4; /* List 0 = 0 */
    lgfx_put_u32(tree + p, 1); p += 4; /* List 1 = 1 widget */
    size_t w0_pad_off = p + 12u;
    lgfx_put_u32(tree + p, 10); lgfx_put_u32(tree + p + 5, 2); memcpy(tree + p + 9, "w0", 2);
    lgfx_put_u32(tree + p + 22, 1); p += 26; /* sub_cnt = 1 */
    tree[p] = 1; tree[p + 1] = 1; p += 2;
    lgfx_put_u32(tree + p, 0u); p += 4; tree[p++] = 1; p += 10; tree[p++] = 0; /* anim_idx=0, has10=1, more=0 */
    lgfx_put_u32(tree + p + 4, 1); p += 8; /* 4B + has_tail=1 */
    lgfx_put_u32(tree + p, 1); p += 4;
    size_t w0_idx2_off = p;
    lgfx_put_u32(tree + p, 1u); p += 15; tree[p++] = 0; p += 8; /* chain15 hc=1, next=0 */
    p += 4; /* List 2 = 0 */
    lgfx_put_u32(tree + p, 1); p += 4; /* List 3 = 1 group */
    lgfx_put_u32(tree + p, 1); tree[p + 4] = 1u; lgfx_put_u32(tree + p + 5, 2); memcpy(tree + p + 9, "g0", 2);
    lgfx_put_u32(tree + p + 11, 21); lgfx_put_u32(tree + p + 15, 2); p += 19;
    lgfx_put_u32(tree + p, 11); lgfx_put_u32(tree + p + 4, 12); p += 8;
    lgfx_put_u32(tree + p, 1); p += 4; /* List 4 = 1 child */
    lgfx_put_u32(tree + p, 2); lgfx_put_u32(tree + p + 5, 2); memcpy(tree + p + 9, "c0", 2);
    tree[p + 11] = 3; lgfx_put_u32(tree + p + 12, 10); lgfx_put_u32(tree + p + 16, 20);
    lgfx_put_u32(tree + p + 20, 30); lgfx_put_u32(tree + p + 24, 40);
    size_t c0_vis_off = p + 28u;
    lgfx_put_u32(tree + p + 28, 1); lgfx_put_u32(tree + p + 32, 1); p += 36; /* 1 child anim */
    tree[p++] = 1; memcpy(tree + p, "ANIM", 4); lgfx_put_u32(tree + p + 4, 1); lgfx_put_u32(tree + p + 38, 1); p += 42;
    p += 13; lgfx_put_u32(tree + p, 1); tree[p + 4] = 'a'; p += 5 + 8; /* 1 frame len=1 "a" */
    p += 1 + 4 + 1 + 1; /* child anim footer */
    tree[p++] = 0; /* child zgrid = 0 */
    p += 20; /* child List 0..4 = 0 */
    p += 4; /* List 5 = 0 */
    lgfx_put_u32(tree + p, 1); p += 4; /* List 6 = 1 zone */
    lgfx_put_u32(tree + p + 20, 1); lgfx_put_u32(tree + p + 25, 1); p += 29;
    lgfx_put_u32(tree + p, 0); p += 4;
    lgfx_put_u32(tree + p, 1); lgfx_put_u32(tree + p + 4, 17); p += 8;
    CHECK(inq_lgfx_parse(tree, p, &lgfx) == INQ_FMT_OK);
    ok = lgfx.has_zgrid == 1 && lgfx.zgrid_cells != NULL && lgfx.zgrid_mw == 2 && lgfx.zgrid_mh == 2 &&
         lgfx.zgrid_hdr[0] == 0x5au &&
         lgfx.anim_count == 2 && lgfx.widget_count == 1 && !strcmp(lgfx.widgets[0].name, "w0") &&
         lgfx.widgets[0].primary_anim_idx == 0 && lgfx.widgets[0].anim_index_count == 2u &&
         lgfx.widgets[0].anim_indices[0] == 0u && lgfx.widgets[0].anim_indices[1] == 1u &&
         lgfx.widgets[0].subs != NULL && lgfx.widgets[0].subs[0].kind == 1u &&
         lgfx.widgets[0].subs[0].anim_start == 0u && lgfx.widgets[0].subs[0].anim_count == 2u &&
         lgfx.group_count == 1 && !strcmp(lgfx.groups[0].name, "g0") && lgfx.groups[0].id_count == 2 && lgfx.groups[0].ids[1] == 12 &&
         lgfx.groups[0].id == 1u && lgfx.groups[0].flag == 1u &&
         lgfx.child_count == 1 && !strcmp(lgfx.children[0].name, "c0") && lgfx.children[0].anim_count == 1 &&
         lgfx.zone_count == 1 && lgfx.zones[0].layer_id_count == 1 && lgfx.zones[0].extra_ids[0] == 17 &&
         lgfx.total_nodes == 2 && lgfx.total_anims == 3;
    uint64_t w0_hash = 0u;
    if (ok) {
        inq_hash64_u32_le(h, lgfx.zgrid_hdr[0]);
        inq_hash64_u32_le(h, lgfx.zgrid_mw);
        inq_hash64_u32_le(h, lgfx.zgrid_mh);
        inq_hash64_u32_le(h, (uint32_t)lgfx.total_nodes);
        inq_hash64_u32_le(h, (uint32_t)lgfx.total_anims);
        inq_hash64_u32_le(h, lgfx.widgets[0].anim_indices[1]);
        inq_hash64_u32_le(h, lgfx.groups[0].flag);
        inq_hash64_u32_le(h, (uint32_t)lgfx.widgets[0].subs[0].anim_count);
        w0_hash = lgfx.widgets[0].payload_hash;
        inq_hash64_u64_le(h, w0_hash);
    }
    inq_lgfx_free(&lgfx); CHECK(ok);
    tree[w0_pad_off] ^= 1u;
    ok = inq_lgfx_parse(tree, p, &lgfx) == INQ_FMT_OK &&
         lgfx.widgets[0].payload_hash != w0_hash;
    inq_lgfx_free(&lgfx);
    tree[w0_pad_off] ^= 1u;
    CHECK(ok);
    REJECT(inq_lgfx_parse(tree, 199u, &lgfx), inq_lgfx_free(&lgfx), INQ_FMT_ERR_TRUNCATED);
    REJECT(inq_lgfx_parse(tree, p - 1u, &lgfx), inq_lgfx_free(&lgfx), INQ_FMT_ERR_TRUNCATED);
    REJECT(inq_lgfx_parse(tree, p + 1u, &lgfx), inq_lgfx_free(&lgfx), INQ_FMT_ERR_BAD_DATA);
    lgfx_put_u32(tree + c0_vis_off, 2u);
    REJECT(inq_lgfx_parse(tree, p, &lgfx), inq_lgfx_free(&lgfx), INQ_FMT_ERR_BAD_DATA);
    lgfx_put_u32(tree + c0_vis_off, 1u);
    lgfx_put_u32(tree + w0_idx2_off, 2u);
    REJECT(inq_lgfx_parse(tree, p, &lgfx), inq_lgfx_free(&lgfx), INQ_FMT_ERR_BAD_DATA);
    lgfx_put_u32(tree + w0_idx2_off, 1u);

    uint8_t nest[2048];
    size_t nlen;
    build_nested_lgfx(nest, sizeof(nest), INQ_FMT_LGFX_MAX_DEPTH, &nlen);
    ok = inq_lgfx_parse(nest, nlen, &lgfx) == INQ_FMT_OK &&
         lgfx.total_nodes == INQ_FMT_LGFX_MAX_DEPTH + 1u;
    if (ok)
        inq_hash64_u32_le(h, (uint32_t)lgfx.total_nodes);
    inq_lgfx_free(&lgfx);
    CHECK(ok);
    build_nested_lgfx(nest, sizeof(nest), INQ_FMT_LGFX_MAX_DEPTH + 1u, &nlen);
    REJECT(inq_lgfx_parse(nest, nlen, &lgfx), inq_lgfx_free(&lgfx), INQ_FMT_ERR_OVERFLOW);

    size_t wcap = 500000u;
    uint8_t *wbuf = calloc(1u, wcap);
    CHECK(wbuf != NULL);
    build_nested_lgfx(wbuf, wcap, 0u, &p);
    lgfx_put_u32(wbuf + p - 12u, 5u);
    p -= 8u;
    for (uint32_t c = 0; c < 5u; ++c) {
        uint32_t wcnt = c < 4u ? INQ_FMT_LGFX_MAX_LIST_ITEMS : 1u;
        lgfx_put_u32(wbuf + p, c + 1u);
        lgfx_put_u32(wbuf + p + 5u, 1u);
        wbuf[p + 9u] = 'a';
        lgfx_put_u32(wbuf + p + 40u, wcnt);
        p += 44u;
        for (uint32_t k = 0; k < wcnt; ++k) {
            lgfx_put_u32(wbuf + p, k);
            lgfx_put_u32(wbuf + p + 5u, 1u);
            wbuf[p + 9u] = 'w';
            p += 25u;
        }
        p += 12u;
    }
    p += 8u;
    enum inq_fmt_err err = inq_lgfx_parse(wbuf, p, &lgfx);
    inq_lgfx_free(&lgfx);
    free(wbuf);
    CHECK(err == INQ_FMT_ERR_OVERFLOW);

    uint8_t tiny[80] = {'L', 'G', 'F', 'X', [4] = 1, [30] = 4};
    memcpy(tiny + 34u, "root", 4u);
    lgfx_put_u32(tiny + 59u, 1000u);
    REJECT(inq_lgfx_parse(tiny, sizeof(tiny), &lgfx), inq_lgfx_free(&lgfx), INQ_FMT_ERR_TRUNCATED);

    size_t fcap = 1800000u;
    uint8_t *fbuf = calloc(1u, fcap);
    CHECK(fbuf != NULL);
    memcpy(fbuf, "LGFX", 4u);
    lgfx_put_u32(fbuf + 4u, 1u);
    lgfx_put_u32(fbuf + 30u, 4u);
    memcpy(fbuf + 34u, "root", 4u);
    lgfx_put_u32(fbuf + 59u, 17u);
    p = 63u;
    for (size_t a = 0; a < 17u; ++a) {
        fbuf[p++] = 1u;
        memcpy(fbuf + p, "ANIM", 4u);
        lgfx_put_u32(fbuf + p + 4u, 1u);
        uint32_t fcnt = a < 16u ? INQ_FMT_ANI_MAX_FRAMES : 1u;
        lgfx_put_u32(fbuf + p + 38u, fcnt);
        p += 42u + (size_t)fcnt * 25u + 7u;
    }
    p += 29u;
    int frame_err = inq_lgfx_parse(fbuf, p, &lgfx);
    inq_lgfx_free(&lgfx);
    free(fbuf);
    CHECK(frame_err == INQ_FMT_ERR_OVERFLOW);
    uint8_t tail_buf[256] = {0};
    size_t tp = 0u;
    memcpy(tail_buf, "LGFX", 4u);
    lgfx_put_u32(tail_buf + 4u, 1u);
    lgfx_put_u32(tail_buf + 30u, 4u);
    memcpy(tail_buf + 34u, "root", 4u);
    lgfx_put_u32(tail_buf + 59u, 1u);
    tp = 63u;
    tail_buf[tp++] = 1u;
    memcpy(tail_buf + tp, "ANIM", 4u);
    lgfx_put_u32(tail_buf + tp + 4u, 1u);
    tp += 42u + 7u;
    tp += 1u + 4u; /* zgrid=0 + List 0=0 */
    lgfx_put_u32(tail_buf + tp, 1u);
    tp += 4u; /* List 1=1 */
    lgfx_put_u32(tail_buf + tp, 1u);
    lgfx_put_u32(tail_buf + tp + 5u, 1u);
    tail_buf[tp + 9u] = 'w';
    lgfx_put_u32(tail_buf + tp + 21u, 1u);
    tp += 25u;
    tail_buf[tp] = 1u;
    tail_buf[tp + 1u] = 1u;
    lgfx_put_u32(tail_buf + tp + 2u, 0u);
    tp += 16u;
    size_t tail_off = tp;
    tp += 24u;
    CHECK(inq_lgfx_parse(tail_buf, tp, &lgfx) == INQ_FMT_OK &&
          lgfx.widgets[0].anim_index_count == 1u &&
          lgfx.widgets[0].anim_indices[0] == 0u);
    inq_hash64_u32_le(h, lgfx.widgets[0].anim_indices[0]);
    inq_lgfx_free(&lgfx);
    lgfx_put_u32(tail_buf + tail_off, 1u);
    REJECT(inq_lgfx_parse(tail_buf, tp, &lgfx), inq_lgfx_free(&lgfx), INQ_FMT_ERR_BAD_DATA);

    uint8_t empty_buf[160] = {0};
    memcpy(empty_buf, "LGFX", 4u);
    lgfx_put_u32(empty_buf + 4u, 1u);
    size_t ep = 59u + 1u + 16u;
    lgfx_put_u32(empty_buf + ep, 1u);
    ep += 4u;
    lgfx_put_u32(empty_buf + ep, 9u);
    ep += 55u + 8u;
    CHECK(inq_lgfx_parse(empty_buf, ep, &lgfx) == INQ_FMT_OK &&
          lgfx.root_name[0] == '\0' && lgfx.child_count == 1u &&
          lgfx.children[0].name[0] == '\0');
    inq_hash64_u32_le(h, lgfx.children[0].id);
    inq_lgfx_free(&lgfx);
    return 0;
}

int main(void)
{
    struct inq_hash64 h; inq_hash64_init(&h);
    CHECK(!test_tga(&h) && !test_bmp(&h) && !test_bfi(&h) && !test_cache(&h));
    CHECK(!test_cache_key_norm_and_put_rgba());
    CHECK(!test_fpf(&h) && !test_ani(&h) && !test_lgfx(&h));
    printf("FMT_IMG_DIGEST=0x%016llx\n", (unsigned long long)inq_hash64_finish(&h)); return 0;
}
