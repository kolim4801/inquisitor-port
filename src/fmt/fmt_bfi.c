/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "fmt/fmt_img_internal.h"

#include <float.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static int digit(char c) { return c >= '0' && c <= '9'; }

static int parse_integer(const char *s, int64_t limit, int64_t *v)
{
    int64_t n = 0;
    if (!digit(*s)) return 0;
    do {
        int d = *s++ - '0';
        if (n > (limit - d) / 10) return 0;
        n = n * 10 + d;
    } while (digit(*s));
    if (*s) return 0;
    *v = n;
    return 1;
}

static int parse_i32(const char *s, int32_t *v)
{
    int negative = *s == '-';
    int64_t n;
    if (*s == '+' || negative) ++s;
    if (!parse_integer(s, (int64_t)INT32_MAX + negative, &n)) return 0;
    *v = (int32_t)(negative ? -n : n);
    return 1;
}

static int parse_u32(const char *s, uint32_t *v)
{
    int64_t n;
    if (*s == '+') ++s;
    if (!parse_integer(s, UINT32_MAX, &n)) return 0;
    *v = (uint32_t)n;
    return 1;
}

static int parse_f32(const char *s, float *v)
{
    int negative = *s == '-';
    double n = 0.0;
    if (*s == '+' || negative) ++s;
    if (!digit(*s)) return 0;
    do {
        n = n * 10.0 + (*s++ - '0');
        if (n > FLT_MAX) return 0;
    } while (digit(*s));
    if (*s == '.') {
        double place = 0.1;
        if (!digit(*++s)) return 0;
        do {
            n += (*s++ - '0') * place;
            place *= 0.1;
        } while (digit(*s));
    }
    if (*s || n > FLT_MAX) return 0;
    *v = (float)(negative ? -n : n);
    return 1;
}

static int space(char c) { return c == ' ' || c == '\t'; }

static int glyph_fields(char *s, struct inq_bfi_glyph *g)
{
    while (*s) {
        while (space(*s)) ++s;
        if (!*s) break;
        char *key = s;
        while (*s && *s != '=' && !space(*s)) ++s;
        if (*s != '=') return 0;
        *s++ = '\0';
        char *value = s;
        while (*s && !space(*s)) ++s;
        if (*s) *s++ = '\0';
        float *uv = NULL;
        if (!strcmp(key, "u1")) uv = &g->u1;
        if (!strcmp(key, "v1")) uv = &g->v1;
        if (!strcmp(key, "u2")) uv = &g->u2;
        if (!strcmp(key, "v2")) uv = &g->v2;
        if (uv && (!parse_f32(value, uv) ||
                   !((*uv >= 0.0f && *uv <= 1.0f) || *uv == -1.0f))) return 0;
#define GLYPH_INT(key_name, field) \
        if (!strcmp(key, key_name) && !parse_i32(value, &g->field)) return 0
        GLYPH_INT("WidthA", width_a);
        GLYPH_INT("WidthB", width_b);
        GLYPH_INT("WidthC", width_c);
        GLYPH_INT("ScreenRectLeft", rect_left);
        GLYPH_INT("ScreenRectTop", rect_top);
        GLYPH_INT("ScreenRectRight", rect_right);
        GLYPH_INT("ScreenRectBottom", rect_bottom);
        GLYPH_INT("CharAscent", char_ascent);
#undef GLYPH_INT
    }
    return 1;
}

static int header_field(char *line, const uint16_t *units, size_t n,
                        struct inq_bfi_font *font)
{
    char *s = line;
    while (space(*s)) ++s;
    if (!*s) return 1;
    char *value = strchr(s, '=');
    if (!value) return 0;
    *value++ = '\0';
    uint32_t number;
    if (!strcmp(s, "FileVersion")) { float version; return parse_f32(value, &version); }
    if (!strcmp(s, "FontName")) {
        size_t count = strlen(value);
        if (count >= sizeof font->font_name) count = sizeof font->font_name - 1;
        memcpy(font->font_name, value, count);
        font->font_name[count] = '\0';
        return 1;
    }
    if (!strcmp(s, "DefaultChar") || !strcmp(s, "BreakChar")) {
        uint32_t *ch = !strcmp(s, "DefaultChar") ? &font->default_char : &font->break_char;
        if (strlen(value) == 3 && value[0] == '\'' && value[2] == '\'') {
            size_t index = (size_t)(value - line) + 1u;
            if (index >= n) return 0;
            *ch = units[index];
            return 1;
        }
        return parse_u32(value, ch);
    }
#define HEADER(key, field, parse) if (!strcmp(s, key)) return parse(value, &font->field)
    HEADER("FontSize", font_size, parse_u32);
    HEADER("LineGap", line_gap, parse_i32);
    HEADER("ColorOp", color_op, parse_u32);
    HEADER("AlphaOp", alpha_op, parse_u32);
    HEADER("SrcBlendFactor", src_blend, parse_u32);
    HEADER("DestBlendFactor", dst_blend, parse_u32);
    HEADER("BlendOp", blend_op, parse_u32);
    HEADER("TextScaleX", text_scale_x, parse_f32);
    HEADER("TextScaleY", text_scale_y, parse_f32);
#undef HEADER
#define WRITE_FLAG(key, field) \
    if (!strcmp(s, key)) { \
        if (!parse_u32(value, &number) || number > UINT8_MAX) return 0; \
        font->field = (uint8_t)number; \
        return 1; \
    }
    WRITE_FLAG("WriteAlpha", write_alpha);
    WRITE_FLAG("WriteRed", write_red);
    WRITE_FLAG("WriteGreen", write_green);
    WRITE_FLAG("WriteBlue", write_blue);
#undef WRITE_FLAG
    return 1;
}

static void sift(struct inq_bfi_glyph *glyphs, size_t root, size_t count)
{
    struct inq_bfi_glyph glyph = glyphs[root];
    while (root < count / 2) {
        size_t child = root * 2 + 1;
        if (child + 1 < count && glyphs[child + 1].codepoint > glyphs[child].codepoint)
            ++child;
        if (glyph.codepoint >= glyphs[child].codepoint) break;
        glyphs[root] = glyphs[child];
        root = child;
    }
    glyphs[root] = glyph;
}

enum inq_fmt_err inq_bfi_parse(const uint8_t *buf, size_t len, struct inq_bfi_font *out)
{
    if (!buf || !out) return INQ_FMT_ERR_INVALID_ARG;
    memset(out, 0, sizeof *out);
    if (len < 4) return INQ_FMT_ERR_TRUNCATED;
    if (len & 1u) return INQ_FMT_ERR_BAD_DATA;
    if (buf[0] != 0xff || buf[1] != 0xfe) return INQ_FMT_ERR_BAD_MAGIC;

    size_t capacity = 0;
    enum inq_fmt_err error = INQ_FMT_ERR_BAD_DATA;
    for (size_t pos = 2; pos < len;) {
        uint16_t units[512];
        char line[513];
        size_t n = 0;
        while (pos < len) {
            uint16_t c = inq_u16le(buf + pos);
            pos += 2;
            if (c == '\n') break;
            if (c == '\r') continue;
            if (n == sizeof units / sizeof *units || (c == 0 && n != 11)) goto fail;
            units[n] = c;
            line[n++] = c > 0 && c <= 0x7f ? (char)c : '\x7f';
        }
        line[n] = '\0';
        if (n < 11u || memcmp(line, "Character='", 11u) != 0) {
            if (!header_field(line, units, n, out)) goto fail;
            continue;
        }
        if (n < 13 || units[12] != '\'' || (n > 13 && !space(line[13]))) goto fail;
        struct inq_bfi_glyph glyph = {0};
        glyph.codepoint = units[11];
        if (!glyph_fields(line + 13, &glyph) || out->glyph_count == INQ_FMT_BFI_MAX_GLYPHS)
            goto fail;
        if (out->glyph_count == capacity) {
            capacity = capacity ? capacity * 2 : 32;
            struct inq_bfi_glyph *grown = realloc(out->glyphs, capacity * sizeof *grown);
            if (!grown) {
                error = INQ_FMT_ERR_OOM;
                goto fail;
            }
            out->glyphs = grown;
        }
        out->glyphs[out->glyph_count++] = glyph;
    }
    if (!out->glyph_count) goto fail;
    for (size_t i = out->glyph_count / 2; i > 0; --i) sift(out->glyphs, i - 1, out->glyph_count);
    for (size_t i = out->glyph_count - 1; i > 0; --i) {
        struct inq_bfi_glyph first = out->glyphs[0];
        out->glyphs[0] = out->glyphs[i];
        out->glyphs[i] = first;
        sift(out->glyphs, 0, i);
    }
    for (size_t i = 0; i < out->glyph_count; ++i) {
        uint32_t codepoint = out->glyphs[i].codepoint;
        if (codepoint < 128u) out->ascii_lut[codepoint] = &out->glyphs[i];
    }
    out->has_ascii_lut = true;
    return INQ_FMT_OK;

fail:
    inq_bfi_free(out);
    return error;
}

void inq_bfi_free(struct inq_bfi_font *font)
{
    if (!font) return;
    free(font->glyphs);
    memset(font, 0, sizeof *font);
}

const struct inq_bfi_glyph *inq_bfi_find_glyph(const struct inq_bfi_font *font, uint32_t codepoint)
{
    if (!font) return NULL;
    if (codepoint < 128u && font->has_ascii_lut) {
        if (font->ascii_lut[codepoint]) return font->ascii_lut[codepoint];
        if (codepoint == font->default_char) return NULL;
        codepoint = font->default_char;
        if (codepoint < 128u && font->ascii_lut[codepoint]) return font->ascii_lut[codepoint];
    }
    for (;;) {
        size_t lo = 0, hi = font->glyph_count;
        while (lo < hi) {
            size_t mid = lo + (hi - lo) / 2;
            if (font->glyphs[mid].codepoint == codepoint) return &font->glyphs[mid];
            if (font->glyphs[mid].codepoint < codepoint) lo = mid + 1;
            else hi = mid;
        }
        if (codepoint == font->default_char) return NULL;
        codepoint = font->default_char;
    }
}
