/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ui/frontend_priv.h"
#include "fmt/fmt_img.h"
#include "render/render.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const struct inq_rgba8 white = {255, 255, 255, 255};
static const struct inq_rgba8 cream = {245, 227, 188, 255};
static const struct inq_rgba8 dark = {35, 25, 30, 235};
static const struct inq_rgba8 dim_tint = {110u, 100u, 105u, 200u};

static enum inq_blend_mode fe_blend_mode(uint8_t blend, uint8_t flags)
{
    if (flags == 0xc8u) return INQ_BLEND_LIGHTMAP_ADD;
    switch (blend) {
    case 0x41: return INQ_BLEND_SHADOW_MUL;
    case 0x42: return INQ_BLEND_SCREEN;
    case 0x62: return INQ_BLEND_PREMUL;
    case 0x22: return INQ_BLEND_ADD_ONE;
    case 0x23: return INQ_BLEND_ADD_SRCCOLOR;
    case 0x25: return INQ_BLEND_ADDITIVE;
    case 0x29: return INQ_BLEND_LIGHT_MUL;
    case 0x65: return INQ_BLEND_COLORKEY;
    case 0x19: return INQ_BLEND_MODULATE;
    default: return INQ_BLEND_ALPHA;
    }
}

static bool fe_load_sprite(const struct inq_frontend *fe, const char *path,
                           bool luma_alpha, struct inq_surface_view *sv)
{
    return fe->vfs && fe->img_cache && path && path[0] &&
        inq_render_cache_load_vfs(fe->img_cache, fe->vfs, path, luma_alpha, sv) == INQ_FMT_OK;
}

static bool fe_is_cutout_fill(const char *path)
{
    return path &&
        (strstr(path, "save_nadpis") != NULL ||
         strstr(path, "select_nadpis") != NULL ||
         (strstr(path, "attribute_area_") != NULL &&
          strstr(path, "attribute_area_attribute_buttons") == NULL));
}

static void fe_push_ani_frame(struct inq_scene *scene, const struct inq_frontend *fe,
                              uint8_t layer, int32_t y_sort, const struct inq_ani *ani,
                              const struct inq_ani_frame *frame, struct inq_rect_i32 fit,
                              int32_t off_x, int32_t off_y, const struct inq_rect_i32 *dst_override,
                              bool dimmed)
{
    struct inq_surface_view sv;
    if (!ani || !ani->enabled || !frame || !fe_load_sprite(fe, frame->path, false, &sv))
        return;
    int32_t box[4] = {
        inq_fe_clamp_i32((int64_t)ani->box[0] + off_x, INT32_MIN, INT32_MAX),
        inq_fe_clamp_i32((int64_t)ani->box[1] + off_y, INT32_MIN, INT32_MAX),
        ani->box[2] > 0 ? ani->box[2] : (int32_t)sv.w,
        ani->box[3] > 0 ? ani->box[3] : (int32_t)sv.h
    };
    if (!dst_override && ani->frame_count > 2u &&
        (frame->dx != 0 || frame->dy != 0 ||
         (int32_t)sv.w != ani->box[2] || (int32_t)sv.h != ani->box[3])) {
        box[0] = inq_fe_clamp_i32((int64_t)ani->box[0] + frame->dx + off_x, INT32_MIN, INT32_MAX);
        box[1] = inq_fe_clamp_i32((int64_t)ani->box[1] + frame->dy + off_y, INT32_MIN, INT32_MAX);
        box[2] = (int32_t)sv.w;
        box[3] = (int32_t)sv.h;
    }
    if (!dst_override && fe_is_cutout_fill(frame->path)) {
        box[0] = inq_fe_clamp_i32((int64_t)box[0] - 2, INT32_MIN, INT32_MAX);
        box[1] = inq_fe_clamp_i32((int64_t)box[1] - 2, INT32_MIN, INT32_MAX);
        box[2] = inq_fe_clamp_i32((int64_t)box[2] + 4, 1, INT32_MAX);
        box[3] = inq_fe_clamp_i32((int64_t)box[3] + 4, 1, INT32_MAX);
    }
    struct inq_rect_i32 dst = dst_override ? *dst_override : inq_fe_scale_rect(fit, box);
    if (dst.w && dst.h && inq_scene_push_sprite(scene, layer, y_sort, sv,
            (struct inq_rect_i32){0, 0, sv.w, sv.h}, dst, dimmed ? dim_tint : white, false))
        inq_scene_set_last_blend(scene, fe_blend_mode(ani->blend_mode, ani->blend_flags));
}

static uint32_t fe_utf8_next_cp(const char **p)
{
    const unsigned char *s = (const unsigned char *)*p;
    uint32_t cp = s[0];
    ++*p;
    if (cp < 0x80u)
        return cp;

    unsigned length;
    uint32_t minimum;
    if (cp >= 0xc2u && cp <= 0xdfu) {
        length = 2;
        minimum = 0x80u;
        cp &= 0x1fu;
    } else if (cp >= 0xe0u && cp <= 0xefu) {
        length = 3;
        minimum = 0x800u;
        cp &= 0x0fu;
    } else if (cp >= 0xf0u && cp <= 0xf4u) {
        length = 4;
        minimum = 0x10000u;
        cp &= 0x07u;
    } else {
        return 0xFFFDu;
    }

    for (unsigned i = 1; i < length; ++i) {
        if ((s[i] & 0xc0u) != 0x80u)
            return 0xFFFDu;
        cp = (cp << 6) | (s[i] & 0x3fu);
    }
    if (cp < minimum || (cp >= 0xd800u && cp <= 0xdfffu) || cp > 0x10ffffu)
        return 0xFFFDu;
    *p += length - 1u;
    return cp;
}

static unsigned char fe_fallback_fold_cp(uint32_t cp)
{
    if (cp == 0xFFFDu || cp < 0x20u || cp == 0x7Fu)
        return '?';
    if (cp < 0x80u)
        return (unsigned char)cp;
    return 0u;
}

static uint32_t fe_fallback_cp_glyphs(uint32_t cp)
{
    if (fe_fallback_fold_cp(cp) != 0u)
        return 1u;
    return cp <= 0xFFFFu ? 6u : 8u;
}

enum { glyph_w = 3, glyph_h = 5 };

static void fe_push_fallback_glyph(struct inq_scene *scene, uint8_t layer, int32_t y_sort,
                                   struct inq_surface_view atlas, const char *glyphs,
                                   unsigned char ch, struct inq_rect_i32 dst,
                                   struct inq_rgba8 color, int64_t right, int64_t top,
                                   int64_t bottom)
{
    int64_t x = dst.x, y = dst.y, x2 = x + dst.w, y2 = y + dst.h;
    int64_t cx0 = x, cx1 = x2 > right ? right : x2;
    int64_t cy0 = y < top ? top : y, cy1 = y2 > bottom ? bottom : y2;
    if (!scene || ch == ' ' || cx0 >= cx1 || cy0 >= cy1)
        return;
    const char *glyph = strchr(glyphs, ch);
    if (!glyph)
        glyph = strchr(glyphs, '?');
    int32_t sx = (int32_t)(glyph - glyphs) * glyph_w;
    if (inq_scene_push_sprite(scene, layer, y_sort, atlas,
            (struct inq_rect_i32){sx, 0, glyph_w, glyph_h}, dst, color, false) &&
        (cx1 < x2 || cy0 > y || cy1 < y2)) {
        struct inq_draw_cmd *cmd = &scene->cmds[scene->count - 1u];
        cmd->has_clip = true;
        cmd->clip = (struct inq_rect_i32){(int32_t)cx0, (int32_t)cy0,
            (uint32_t)(cx1 - cx0), (uint32_t)(cy1 - cy0)};
    }
}

static int32_t fe_draw_fallback_text(struct inq_scene *scene, uint8_t layer, int32_t y_sort,
                                     struct inq_rect_i32 rect, const char *text,
                                     struct inq_rgba8 color, int32_t clip_top,
                                     int32_t clip_bottom)
{
    static const char glyphs[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
        "abcdefghijklmnopqrstuvwxyz"
        "0123456789"
        "+-<>:_/."
        "\"\\!#$%&'()*,;=@[]^`{|}~"
        "?";
    /* Each octal digit encodes one row of three pixels, from top to bottom. */
    static const uint16_t masks[] = {
        025755, 065656, 034443, 065556, 074647, 074644, 034553, /* A-G */
        055755, 072227, 011153, 055655, 044447, 057555, 057775, /* H-N */
        025552, 065644, 025573, 065655, 034216, 072222, 055557, /* O-U */
        055552, 055757, 055255, 055222, 071247,                 /* V-Z */
        006157, 044656, 003443, 011353, 003743, 034644, 003536, /* a-g */
        044655, 020222, 010152, 044565, 044443, 007755, 006555, /* h-n */
        002552, 006564, 003531, 003444, 003616, 027223, 005553, /* o-u */
        005552, 005575, 005225, 005536, 007127,                 /* v-z */
        075557, 026227, 061247, 061316, 055711,                 /* 0-4 */
        074316, 034657, 071222, 075757, 075713,                 /* 5-9 */
        002720, 000700, 012421, 042124, 002020, 000007, 011244, 000002, /* +-<>:_/. */
        055000, 044211, 022202, 057575, 027632, 051245, 025253, 022000, /* "\!#$%&' */
        012221, 042224, 052725, 000024, 002024, 007070, 075747, 032223, /* ()*,;=@[ */
        062226, 025000, 042000, 032623, 022222, 062326, 003600,         /* ]^`{|}~ */
        061202                                                          /* ? (fallback last) */
    };
    _Static_assert(sizeof masks / sizeof masks[0] == sizeof glyphs - 1,
                   "Fallback glyph map and bitmap count must match");
    enum { atlas_w = (sizeof glyphs - 1) * glyph_w };
    static uint8_t rgba[atlas_w * glyph_h * 4];
    static bool atlas_ready;
    if (scene && !atlas_ready) {
        for (size_t g = 0; g < sizeof masks / sizeof masks[0]; ++g) {
            for (unsigned row = 0; row < glyph_h; ++row) {
                for (unsigned col = 0; col < glyph_w; ++col) {
                    size_t pixel = (row * atlas_w + g * glyph_w + col) * 4u;
                    unsigned bit = (glyph_h - 1u - row) * glyph_w + glyph_w - 1u - col;
                    if ((masks[g] >> bit) & 1u)
                        memset(rgba + pixel, 255, 4u);
                }
            }
        }
        atlas_ready = true;
    }

    const struct inq_surface_view atlas = {rgba, atlas_w, glyph_h, atlas_w * 4u, 0u};
    uint32_t scale = rect.h >= 22u ? 2u : 1u;
    int64_t left = (int64_t)rect.x + 2;
    int64_t right = inq_fe_clamp_i32((int64_t)rect.x + rect.w, INT32_MIN, INT32_MAX);
    if (left >= right)
        return rect.y;
    int64_t top = scene ? (int64_t)clip_top : (int64_t)INT32_MIN;
    int64_t bottom = scene ? (int64_t)clip_bottom : (int64_t)INT32_MAX;
    int64_t x = left;
    int64_t y = (int64_t)rect.y + 2;
    uint32_t w = glyph_w * scale;
    uint32_t h = glyph_h * scale;
    uint32_t adv = 4u * scale;
    uint32_t line_h = 6u * scale;
    bool wrapped = false;
    while (*text && y < bottom) {
        if (*text == '\n') {
            ++text;
            x = left;
            y += line_h;
            wrapped = false;
            continue;
        }
        if (*text == ' ') {
            ++text;
            if (x == left && wrapped)
                continue;
            if (x < right)
                x += adv;
            continue;
        }

        const char *scan = text;
        size_t word_glyphs = 0u;
        while (*scan && *scan != '\n' && *scan != ' ')
            word_glyphs += fe_fallback_cp_glyphs(fe_utf8_next_cp(&scan));
        int64_t word_w = word_glyphs ? (int64_t)word_glyphs * (int64_t)adv - (int64_t)scale : 0;
        if (x > left && x + word_w > right) {
            x = left;
            y += line_h;
            wrapped = true;
            if (y >= bottom)
                break;
        }

        while (text < scan && y < bottom) {
            uint32_t cp = fe_utf8_next_cp(&text);
            unsigned char ch = fe_fallback_fold_cp(cp);
            char tag[12] = {(char)ch, '\0'};
            if (ch == 0u)
                snprintf(tag, sizeof tag, cp <= 0xFFFFu ? "U+%04X" : "U+%06X", (unsigned)cp);
            size_t tag_len = strlen(tag);
            int64_t tag_w = tag_len ? (int64_t)tag_len * (int64_t)adv - (int64_t)scale : 0;
            if (x > left && x + tag_w > right) {
                x = left;
                y += line_h;
                wrapped = true;
                if (y >= bottom)
                    break;
            }
            for (const char *p = tag; *p && y < bottom; ++p) {
                if (x > left && x + (int64_t)w > right) {
                    x = left;
                    y += line_h;
                    wrapped = true;
                    if (y >= bottom)
                        break;
                }
                fe_push_fallback_glyph(scene, layer, y_sort, atlas, glyphs, (unsigned char)*p,
                    (struct inq_rect_i32){(int32_t)x, (int32_t)y, w, h}, color, right, top, bottom);
                x += adv;
            }
        }
    }
    int32_t hi = rect.y <= (int32_t)bottom ? (int32_t)bottom : rect.y;
    return inq_fe_clamp_i32(y + line_h, rect.y, hi);
}

static int32_t fe_measure_text_height(const struct inq_bfi_font *font,
                                      struct inq_rect_i32 rect, const char *text)
{
    if (font)
        return inq_render_measure_bfi_height(font, (int32_t)rect.w, text);
    rect.y = 0;
    return fe_draw_fallback_text(NULL, 0, 0, rect, text, cream, INT32_MIN, INT32_MAX);
}

static char *fe_copy_unescaped_newlines(const char *text, char *tmp, size_t cap,
                                         bool bare_backslash_newline)
{
    size_t len = strlen(text);
    char *buf = len < cap ? tmp : malloc(len + 1u);
    if (!buf)
        return NULL;
    char *dst = buf;
    while (*text) {
        if (text[0] == '\\' && text[1] == 'n') {
            *dst++ = '\n';
            text += 2;
        } else if (bare_backslash_newline && text[0] == '\\' && text[1] != '<' && text[1] != '>') {
            *dst++ = '\n';
            ++text;
        } else {
            *dst++ = *text++;
        }
    }
    *dst = '\0';
    return buf;
}

static int32_t fe_layout_text_window(struct inq_scene *scene, const struct inq_frontend *fe,
                                     uint8_t layer, int32_t y_sort, struct inq_rect_i32 rect,
                                     const char *text, struct inq_rgba8 color, bool prefer_main,
                                     bool unescape_newlines, int32_t clip_top, int32_t clip_bottom)
{
    if (!fe || !text || !text[0] || !rect.w || !rect.h)
        return rect.y;

    char tmp[512];
    char *heap = NULL;
    /* unescape_newlines is used only for Inquisitor ui_strings XML, where bare '\'
     * encodes a line break (e.g. DeleteSave); dynamic text/paths pass false. */
    if (unescape_newlines && strchr(text, '\\')) {
        char *buf = fe_copy_unescaped_newlines(text, tmp, sizeof tmp, true);
        if (!buf)
            return rect.y;
        if (buf != tmp)
            heap = buf;
        text = buf;
    }
    bool main = fe->has_font_main && (prefer_main || !fe->has_font_small);
    const struct inq_bfi_font *font = main ? &fe->font_main : &fe->font_small;
    struct inq_surface_view atlas;
    if ((!fe->has_font_small && !fe->has_font_main) ||
        !fe_load_sprite(fe, main ? "local/fnt/nosferatu.bmp" : "local/fnt/nosferatus.bmp",
                        true, &atlas))
        font = NULL;
    int32_t end;
    if (!scene)
        end = inq_fe_clamp_i32((int64_t)rect.y + fe_measure_text_height(font, rect, text),
                               rect.y, INT32_MAX);
    else if (!font)
        end = fe_draw_fallback_text(scene, layer, y_sort, rect, text, color, clip_top, clip_bottom);
    else
        end = inq_render_draw_bfi_text_window(scene, layer, y_sort, font, atlas, rect.x,
            rect.y, (int32_t)rect.w, clip_top, clip_bottom, text, color);
    free(heap);
    return end;
}

static int32_t fe_draw_text_box(struct inq_scene *scene, const struct inq_frontend *fe,
                                uint8_t layer, int32_t y_sort, struct inq_rect_i32 rect,
                                const char *text, struct inq_rgba8 color, bool prefer_main,
                                bool unescape_newlines)
{
    return fe_layout_text_window(scene, fe, layer, y_sort, rect, text, color, prefer_main,
        unescape_newlines, INT32_MIN,
        inq_fe_clamp_i32((int64_t)rect.y + rect.h, INT32_MIN, INT32_MAX));
}

struct fe_frame_override {
    const struct inq_ani *ani;
    const struct inq_ani_frame *frame;
    const struct inq_rect_i32 *dst;
    bool dimmed;
};

static void fe_draw_lgfx_frames(struct inq_scene *scene, const struct inq_frontend *fe,
                                const struct inq_lgfx *gfx, uint8_t layer, int32_t base_sort,
                                struct inq_rect_i32 fit, int32_t off_x, int32_t off_y,
                                const struct fe_frame_override *overrides, size_t count)
{
    for (int pass = 0; pass < 2; ++pass) {
        for (size_t a = 0; a < gfx->anim_count; ++a) {
            const struct inq_ani *ani = &gfx->anims[a];
            const struct inq_ani_frame *frame = ani->frame_count ? ani->frames : NULL;
            const struct inq_rect_i32 *dst = NULL;
            bool dimmed = false;
            for (size_t i = 0; i < count; ++i) {
                if (ani == overrides[i].ani) {
                    frame = overrides[i].frame;
                    dst = overrides[i].dst;
                    dimmed = overrides[i].dimmed;
                    break;
                }
            }
            if (frame && (fe_is_cutout_fill(frame->path) != (pass == 0)))
                continue;
            fe_push_ani_frame(scene, fe, layer, base_sort, ani, frame, fit, off_x, off_y, dst, dimmed);
        }
    }
}

static void fe_draw_lgfx_all(struct inq_scene *scene, const struct inq_frontend *fe,
                             const struct inq_lgfx *gfx, uint8_t layer, int32_t base_sort,
                             struct inq_rect_i32 fit, int32_t off_x, int32_t off_y)
{
    fe_draw_lgfx_frames(scene, fe, gfx, layer, base_sort, fit, off_x, off_y, NULL, 0);
}

static enum fe_button_state fe_button_state(int32_t idx, int32_t hover, int32_t focus)
{
    return idx == hover || idx == focus ? FE_BUTTON_LOCK : FE_BUTTON_NORMAL;
}

static void fe_menu_buttons(struct inq_scene *scene, const struct inq_frontend *fe,
                            const struct inq_lgfx *gfx, struct inq_rect_i32 fit,
                            uint8_t layer, int32_t sort, int32_t hover, int32_t focus,
                            const char *const names[], const char *const labels[],
                            int32_t count, unsigned disabled,
                            struct inq_rect_i32 (*rect)(const struct inq_frontend *, int32_t,
                                                        struct inq_rect_i32),
                            struct fe_frame_override *frames)
{
    for (int32_t i = 0; i < count; ++i) {
        enum fe_button_state state = disabled & (1u << i) ? FE_BUTTON_UNUSE :
                                     fe_button_state(i, hover, focus);
        if (gfx && names && frames) {
            const struct inq_ani *ani = inq_fe_find_widget_anim(gfx, names[i]);
            bool exact = false;
            const struct inq_ani_frame *frame =
                (ani && ani->enabled) ? inq_fe_pick_button_frame(ani, state, &exact) : NULL;
            bool dim_fallback = (state == FE_BUTTON_UNUSE && !exact);
            struct inq_surface_view sv;
            if (frame && fe_load_sprite(fe, frame->path, false, &sv) && sv.w > 0u && sv.h > 0u) {
                if (ani->box[2] > 0 && ani->box[3] > 0) {
                    frames[i] = (struct fe_frame_override){
                        .ani = ani, .frame = frame, .dimmed = dim_fallback
                    };
                    continue;
                }
                frames[i] = (struct fe_frame_override){.ani = ani};
                struct inq_rect_i32 btn_rect = rect(fe, i, fit);
                if (btn_rect.w && btn_rect.h &&
                    inq_scene_push_sprite(scene, layer, sort + 1, sv,
                        (struct inq_rect_i32){0, 0, sv.w, sv.h}, btn_rect,
                        dim_fallback ? dim_tint : white, false))
                    inq_scene_set_last_blend(scene, fe_blend_mode(ani->blend_mode, ani->blend_flags));
                continue;
            }
            frames[i] = (struct fe_frame_override){.ani = ani};
        }
        struct inq_rect_i32 btn_rect = rect(fe, i, fit);
        bool locked = state == FE_BUTTON_LOCK;
        bool unavailable = state == FE_BUTTON_UNUSE;
        inq_scene_push_rect(scene, layer, sort + 1, btn_rect,
            unavailable ? (struct inq_rgba8){28, 22, 26, 200} : locked ? cream : dark);
        if (labels && labels[i])
            fe_draw_text_box(scene, fe, layer, sort + 2, btn_rect, labels[i],
                unavailable ? (struct inq_rgba8){130, 120, 115, 255} : locked ? dark : cream,
                false, false);
    }
}

static void fe_draw_centered_text(struct inq_scene *scene, const struct inq_frontend *fe,
                                  uint8_t layer, int32_t sort, struct inq_rect_i32 rect,
                                  const char *text, struct inq_rgba8 color, bool prefer_main);

static void fe_render_main(struct inq_scene *scene, const struct inq_frontend *fe,
                           struct inq_rect_i32 fit, bool interactive)
{
    static const char *const names[] = {
        "menu-newgame_btn", "menu-resumegame_btr", "menu-savegame_btn", "menu-loadgame_btn",
        "menu-options_btn", "menu-credits_btn", "menu-exit_btr"
    };
    static const char *const labels[] = {"New Game", "Resume", "Save", "Load",
        "Options", "Credits", "Exit"};
    struct fe_frame_override buttons[7];
    unsigned disabled = 0u;
    for (int32_t i = 0; i < 7; ++i) {
        if (!inq_fe_main_btn_enabled(fe, i))
            disabled |= 1u << i;
    }
    fe_menu_buttons(scene, fe, fe->has_gfx_main ? &fe->gfx_main : NULL, fit, 0, 0,
        interactive ? fe->hover_index : -1, interactive ? fe->focus_index : -1,
        names, labels, 7, disabled, inq_fe_main_btn_rect, buttons);
    if (fe->has_gfx_main)
        fe_draw_lgfx_frames(scene, fe, &fe->gfx_main, 0, 0, fit, 0, 0, buttons, 7);
    if (!interactive)
        return;
    if (fe->has_gfx_table)
        fe_draw_lgfx_all(scene, fe, &fe->gfx_table, 0, 3, fit, 0, 0);
    const struct inq_lgfx *table = fe->has_gfx_table ? &fe->gfx_table : NULL;
    const struct inq_ani *version = table ?
        inq_fe_find_widget_anim(table, "menu-inquisitor-version_dw") : NULL;
    const int32_t *vbox = version && version->box[2] > 0 && version->box[3] > 0 ?
        version->box : (const int32_t[4]){616, 685, 169, 18};
    fe_draw_centered_text(scene, fe, 0, 4,
        inq_fe_scale_rect(fit, (const int32_t[4]){
            vbox[0], inq_fe_clamp_i32((int64_t)vbox[1] - 2, INT32_MIN, INT32_MAX),
            vbox[2], vbox[3] < 26 ? 26 : vbox[3]}),
        "1.10", cream, false);
}

static void fe_format_unix_time(int64_t sec, char *out, size_t cap)
{
    if (!cap)
        return;
    if (sec <= 0) {
        out[0] = '\0';
        return;
    }

    /* Count Gregorian years in 400-year cycles starting in March. */
    int64_t days = sec / 86400 + 719468;
    int64_t era = days / 146097;
    int64_t day_of_era = days % 146097;
    int64_t year_of_era = (day_of_era - day_of_era / 1460 +
                          day_of_era / 36524 - day_of_era / 146096) / 365;
    int64_t year = era * 400 + year_of_era;
    int64_t day_of_year = day_of_era -
                         (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
    int64_t march_month = (5 * day_of_year + 2) / 153;
    int day = (int)(day_of_year - (153 * march_month + 2) / 5 + 1);
    int month = (int)(march_month < 10 ? march_month + 3 : march_month - 9);
    year += month <= 2;
    snprintf(out, cap, "%04" PRId64 "-%02d-%02d %02d:%02d", year, month, day,
             (int)(sec / 3600 % 24), (int)(sec / 60 % 60));
}

static void fe_strip_escapes(const char *src, char *dst, size_t cap)
{
    if (!cap)
        return;
    while (*src && cap > 1u) {
        if (src[0] == '\\' && (src[1] == '<' || src[1] == '>'))
            ++src;
        *dst++ = *src++;
        --cap;
    }
    *dst = '\0';
}

static struct inq_rect_i32 fe_center_text_rect(const struct inq_frontend *fe,
                                               struct inq_rect_i32 rect, const char *text,
                                               bool prefer_main)
{
    bool main = fe->has_font_main && (prefer_main || !fe->has_font_small);
    const struct inq_bfi_font *font = main ? &fe->font_main : &fe->font_small;
    struct inq_surface_view atlas;
    if (!(main || fe->has_font_small) ||
        !fe_load_sprite(fe, main ? "local/fnt/nosferatu.bmp" : "local/fnt/nosferatus.bmp",
                        true, &atlas))
        font = NULL;

    int64_t width = font ? 0 : 0;
    for (const char *p = text; *p && width < rect.w;) {
        uint32_t cp = fe_utf8_next_cp(&p);
        if (font) {
            const struct inq_bfi_glyph *glyph = inq_bfi_find_glyph(font, cp);
            int64_t advance = glyph ? (int64_t)glyph->width_a + glyph->width_b + glyph->width_c : 0;
            width += advance > 0 ? advance : font->font_size ? font->font_size / 3u + 2u : 6u;
        } else {
            uint32_t scale = rect.h >= 22u ? 2u : 1u;
            unsigned char folded = fe_fallback_fold_cp(cp);
            size_t glyph_count = folded ? 1u : strlen(cp <= 0xFFFFu ? "U+0000" : "U+000000");
            width += (int64_t)(4u * scale * glyph_count);
        }
    }
    if (width < rect.w) {
        int32_t inset = (int32_t)((rect.w - width) / 2);
        rect.x = inq_fe_clamp_i32((int64_t)rect.x + inset, INT32_MIN, INT32_MAX);
        rect.w -= (uint32_t)inset;
    }
    return rect;
}

static void fe_draw_centered_text(struct inq_scene *scene, const struct inq_frontend *fe,
                                  uint8_t layer, int32_t sort, struct inq_rect_i32 rect,
                                  const char *text, struct inq_rgba8 color, bool prefer_main)
{
    fe_draw_text_box(scene, fe, layer, sort, fe_center_text_rect(fe, rect, text, prefer_main),
                     text, color, prefer_main, false);
}

static void fe_render_load_save(struct inq_scene *scene, const struct inq_frontend *fe,
                                struct inq_rect_i32 fit)
{
    fe_render_main(scene, fe, fit, false);
    bool is_save = fe->screen == INQ_FE_SAVE_GAME;
    const struct inq_lgfx *gfx = is_save ? (fe->has_gfx_save ? &fe->gfx_save : NULL) :
                                         (fe->has_gfx_load ? &fe->gfx_load : NULL);
    const char *const *controls = inq_fe_slot_ctrl_names[is_save ? 1 : 0];
    const char *action = is_save ? "Save" : "Load";
    const char *const labels[] = {
        inq_fe_ui_text(fe, action, action), inq_fe_ui_text(fe, "Delete", "Delete"), "^", "v"
    };
    const struct inq_ani *ctrl_anims[4] = {0};
    const struct inq_ani *gradients[2] = {0};
    const struct inq_ani *rider = NULL;
    const struct inq_ani *title_box = NULL;

    if (gfx) {
        gradients[0] = inq_fe_find_widget_anim(gfx, "save_gradient_top");
        gradients[1] = inq_fe_find_widget_anim(gfx, "save_gradient_bottom");
        rider = inq_fe_find_widget_anim(gfx, is_save ? "menu-savegame_rider_sb" :
                                                       "menu-loadgame_rider_sb");
        title_box = inq_fe_find_widget_anim(gfx, is_save ? "menu-savegame-title_dw" :
                                                           "menu-loadgame-title_dw");
        for (size_t i = 0; i < 4; ++i)
            ctrl_anims[i] = inq_fe_find_widget_anim(gfx, controls[i]);
        const struct fe_frame_override hidden[] = {
            {.ani = gradients[0]}, {.ani = gradients[1]}, {.ani = rider},
            {.ani = ctrl_anims[0]}, {.ani = ctrl_anims[1]},
            {.ani = ctrl_anims[2]}, {.ani = ctrl_anims[3]}
        };
        fe_draw_lgfx_frames(scene, fe, gfx, 0, 0, fit, 0, 0, hidden,
                            sizeof hidden / sizeof hidden[0]);
    }

    for (int32_t i = 0; i < 4; ++i) {
        bool enabled = inq_fe_slot_ctrl_enabled(fe, i);
        enum fe_button_state state = i < 2 && !enabled ? FE_BUTTON_UNUSE :
            enabled && (fe->hover_index == i || (i < 2 && fe->focus_index == i))
                ? FE_BUTTON_LOCK : FE_BUTTON_NORMAL;
        const struct inq_ani *ani = ctrl_anims[i];
        bool exact = false;
        const struct inq_ani_frame *frame = ani && ani->enabled ?
            inq_fe_pick_button_frame(ani, state, &exact) : NULL;
        struct inq_rect_i32 rect = inq_fe_slot_ctrl_rect(fe, i, fit);
        struct inq_surface_view sv;
        if (frame && fe_load_sprite(fe, frame->path, false, &sv) && sv.w && sv.h) {
            if (rect.w && rect.h && inq_scene_push_sprite(scene, 0, 1, sv,
                    (struct inq_rect_i32){0, 0, sv.w, sv.h}, rect,
                    state == FE_BUTTON_UNUSE && !exact ? dim_tint : white, false))
                inq_scene_set_last_blend(scene, fe_blend_mode(ani->blend_mode, ani->blend_flags));
        } else {
            bool locked = state == FE_BUTTON_LOCK;
            inq_scene_push_rect(scene, 0, 1, rect,
                                !enabled ? (struct inq_rgba8){28, 22, 26, 200} :
                                locked ? cream : dark);
            fe_draw_centered_text(scene, fe, 0, 2, rect, labels[i],
                                  !enabled ? dim_tint : locked ? dark : cream, false);
        }
    }

    if (rider && rider->frame_count) {
        int32_t max_scroll = inq_fe_slot_max_scroll(fe);
        int32_t y = 154;
        if (max_scroll > 0)
            y += (int32_t)((int64_t)(587 - 154) * fe->slot_scroll / max_scroll);
        fe_push_ani_frame(scene, fe, 0, 1, rider, rider->frames, fit, 0,
            inq_fe_clamp_i32((int64_t)y - rider->box[1], INT32_MIN, INT32_MAX), NULL, false);
    }

    fe_draw_centered_text(scene, fe, 1, 3,
        inq_fe_scale_rect(fit, title_box && title_box->box[2] > 0 && title_box->box[3] > 0 ?
            title_box->box : (const int32_t[4]){605, 40, 187, 23}), labels[0], cream, true);

    const struct inq_ani *slot_button = fe->has_gfx_slotbox ?
        inq_fe_find_widget_anim(&fe->gfx_slotbox, "menu-fb-loadsave_bt2") : NULL;
    int32_t rows = fe->slots ? inq_fe_slot_row_count(fe) : (int32_t)is_save;
    for (int32_t vis = 0; vis < FE_SLOT_VISIBLE_ROWS; ++vis) {
        int32_t row = fe->slot_scroll + vis;
        if (row < 0 || row >= rows)
            break;
        int32_t off_x = 430, off_y = 98 + vis * 86;
        bool is_selected = row == fe->slot_selected;
        bool is_hovered = fe->hover_index == 100 + vis;
        if (fe->has_gfx_slotbox) {
            const struct fe_frame_override button = {
                .ani = slot_button,
                .frame = inq_fe_pick_button_frame(slot_button,
                    is_selected || is_hovered ? FE_BUTTON_LOCK : FE_BUTTON_NORMAL, NULL)
            };
            fe_draw_lgfx_frames(scene, fe, &fe->gfx_slotbox, 1, 0, fit,
                                off_x, off_y, &button, 1);
        } else {
            struct inq_rgba8 fill = is_selected ? (struct inq_rgba8){96u, 70u, 42u, 245u} :
                is_hovered ? (struct inq_rgba8){64u, 48u, 38u, 240u} : dark;
            inq_scene_push_rect(scene, 1, 0, inq_fe_slot_row_rect(fe, vis, fit), fill);
            if (is_selected || is_hovered)
                inq_scene_push_rect(scene, 1, 1,
                    inq_fe_scale_rect(fit, (const int32_t[4]){off_x + 14, off_y + 20, 32, 42}),
                    is_selected ? (struct inq_rgba8){225u, 185u, 110u, 255u} :
                                  (struct inq_rgba8){150u, 120u, 85u, 255u});
        }

        char title_buf[256], comment_buf[256];
        const char *title, *comment;
        if (is_save && row == 0) {
            fe_strip_escapes(inq_fe_ui_text(fe, "NewSaveId", "<New Save >"),
                             title_buf, sizeof title_buf);
            title = title_buf;
            comment = "Create a new save slot";
        } else {
            const struct inq_save_slot_entry *s = &fe->slots[is_save ? row - 1 : row];
            char date[40];
            fe_format_unix_time(s->meta.saved_unix_sec, date, sizeof date);
            title = s->meta.label[0] ? s->meta.label : s->filename;
            snprintf(comment_buf, sizeof comment_buf, "%s Lv.%" PRId32 "%s%s%s%s",
                inq_fe_class_label(fe, s->meta.player_class), s->meta.level,
                s->meta.level_name[0] ? " | " : "", s->meta.level_name,
                date[0] ? " | " : "", date);
            comment = comment_buf;
        }
        fe_draw_text_box(scene, fe, 1, 2,
            inq_fe_scale_rect(fit, (const int32_t[4]){off_x + 68, off_y + 14, 396, 25}),
            title, cream, true, false);
        fe_draw_text_box(scene, fe, 1, 2,
            inq_fe_scale_rect(fit, (const int32_t[4]){off_x + 68, off_y + 42, 396, 25}),
            comment, cream, false, false);
    }

    if (!is_save && rows == 0)
        fe_draw_centered_text(scene, fe, 2, 0,
            inq_fe_scale_rect(fit, (const int32_t[4]){440, 320, 516, 36}),
            "No saved games", cream, true);

    for (size_t i = 0; i < 2; ++i) {
        const struct inq_ani *ani = gradients[i];
        if (ani && ani->frame_count)
            fe_push_ani_frame(scene, fe, 2, 1, ani, ani->frames, fit, 0, 0, NULL, false);
    }
}

static void fe_draw_options_backdrop(struct inq_scene *scene, struct inq_rect_i32 fit)
{
    inq_scene_push_rect(scene, 1, -1,
        inq_fe_scale_rect(fit, (const int32_t[4]){430, 80, 540, 610}),
        (struct inq_rgba8){18, 14, 18, 235});
}

static void fe_draw_options_title(struct inq_scene *scene, const struct inq_frontend *fe,
                                  const struct inq_lgfx *gfx, struct inq_rect_i32 fit,
                                  const char *widget, const char *label)
{
    const struct inq_ani *title = gfx ? inq_fe_find_widget_anim(gfx, widget) : NULL;
    const int32_t *box = title && title->box[2] > 0 && title->box[3] > 0 ?
        title->box : (const int32_t[4]){605, 40, 187, 23};
    fe_draw_centered_text(scene, fe, 1, 3,
        inq_fe_scale_rect(fit, (const int32_t[4]){box[0], box[1] - 2, box[2],
            box[3] < 26 ? 26 : box[3]}),
        inq_fe_ui_text(fe, label, label), cream, false);
}

static void fe_render_options(struct inq_scene *scene, const struct inq_frontend *fe,
                              struct inq_rect_i32 fit)
{
    static const char *const names[] = {
        "menu-options-video_btr", "menu-options-audio_btr", "menu-options-controls_btr"
    };
    static const char *const labels[] = {"Video", "Audio", "Controls"};
    const struct inq_lgfx *gfx = fe->has_gfx_options ? &fe->gfx_options : NULL;
    struct fe_frame_override buttons[3];
    fe_render_main(scene, fe, fit, false);
    fe_menu_buttons(scene, fe, gfx, fit, 1, 0, fe->hover_index, fe->focus_index,
        names, labels, 3, 0, inq_fe_options_ctrl_rect, buttons);
    if (gfx)
        fe_draw_lgfx_frames(scene, fe, gfx, 1, 0, fit, 0, 0, buttons, 3);
    else
        fe_draw_options_backdrop(scene, fit);
    fe_draw_options_title(scene, fe, gfx, fit, "menu-options-title_dw", "Options");
}

static void fe_render_options_chrome(struct inq_scene *scene, const struct inq_frontend *fe,
                                     const struct inq_lgfx *gfx, struct inq_rect_i32 fit,
                                     const char *prefix, const char *title)
{
    static const char *const suffixes[] = {
        "-back_btr", "-ok_btr", "-default_btr", "_btnup_sb", "_btndn_sb"
    };
    static const char *const labels[] = {"Back", "OK", "Default", "^", "v"};
    static const char *const gradient_names[] = {"save_gradient_top", "save_gradient_bottom"};
    const bool controls = fe->screen == INQ_FE_OPTIONS_CONTROLS;
    const int32_t action_count = controls ? 1 : 3;
    const int32_t max_scroll = inq_fe_opt_max_scroll(fe, fe->screen);
    struct fe_frame_override hidden[8] = {0};
    char widget[64];

    fe_render_main(scene, fe, fit, false);
    for (int32_t i = 0; i < action_count + 2; ++i) {
        int32_t button = i < action_count ? i : 3 + i - action_count;
        snprintf(widget, sizeof widget, "%s%s", prefix, suffixes[button]);
        const struct inq_ani *ani = gfx ? inq_fe_find_widget_anim(gfx, widget) : NULL;
        hidden[i].ani = ani;
        bool disabled = i >= action_count && max_scroll == 0;
        bool locked = !disabled && (fe->hover_index == i ||
                                      (i < action_count && fe->focus_index == i + 1));
        enum fe_button_state state = disabled ? FE_BUTTON_UNUSE :
                                     locked ? FE_BUTTON_LOCK : FE_BUTTON_NORMAL;
        bool exact = false;
        const struct inq_ani_frame *frame = ani && ani->enabled ?
            inq_fe_pick_button_frame(ani, state, &exact) : NULL;
        struct inq_rect_i32 rect = inq_fe_opt_sub_ctrl_rect(fe, fe->screen, i, fit);
        struct inq_surface_view sv;
        if (frame && fe_load_sprite(fe, frame->path, false, &sv) && sv.w && sv.h) {
            if (rect.w && rect.h && inq_scene_push_sprite(scene, 1, 1, sv,
                    (struct inq_rect_i32){0, 0, sv.w, sv.h}, rect,
                    disabled && !exact ? dim_tint : white, false))
                inq_scene_set_last_blend(scene, fe_blend_mode(ani->blend_mode, ani->blend_flags));
        } else {
            inq_scene_push_rect(scene, 1, 1, rect, locked ? cream : dark);
            fe_draw_centered_text(scene, fe, 1, 2, rect,
                inq_fe_ui_text(fe, labels[button], labels[button]),
                disabled ? dim_tint : locked ? dark : cream, false);
        }
    }

    if (gfx) {
        snprintf(widget, sizeof widget, "%s_rider_sb", prefix);
        const struct inq_ani *rider = inq_fe_find_widget_anim(gfx, widget);
        hidden[5].ani = rider;
        for (size_t i = 0; i < 2; ++i)
            hidden[6 + i].ani = inq_fe_find_widget_anim(gfx, gradient_names[i]);
        fe_draw_lgfx_frames(scene, fe, gfx, 1, 0, fit, 0, 0, hidden,
                            sizeof hidden / sizeof hidden[0]);

        if (rider && rider->frame_count) {
            int32_t y = 160;
            if (max_scroll > 0)
                y += (int32_t)((int64_t)(580 - 160) * fe->opt_scroll / max_scroll);
            fe_push_ani_frame(scene, fe, 1, 1, rider, rider->frames, fit, 0,
                inq_fe_clamp_i32((int64_t)y - rider->box[1], INT32_MIN, INT32_MAX), NULL, false);
        }
        for (size_t i = 0; i < 2; ++i) {
            const struct inq_ani *ani = hidden[6 + i].ani;
            if (ani && ani->frame_count)
                fe_push_ani_frame(scene, fe, 2, 1, ani, ani->frames, fit, 0, 0, NULL, false);
        }
    } else {
        fe_draw_options_backdrop(scene, fit);
    }
    snprintf(widget, sizeof widget, "%s-title_dw", prefix);
    fe_draw_options_title(scene, fe, gfx, fit, widget, title);
}

static void fe_render_options_video(struct inq_scene *scene, const struct inq_frontend *fe,
                                     struct inq_rect_i32 fit)
{
    static const char *const filter_labels[] = {
        [INQ_FILTER_LINEAR] = "Filter: Linear",
        [INQ_FILTER_SHARP] = "Filter: Sharp Pixel",
        [INQ_FILTER_INTEGER] = "Filter: Integer Sharp",
        [INQ_FILTER_XBR] = "Filter: xBR Lv2",
        [INQ_FILTER_HD] = "Filter: HD"
    };
    static const char *const border_labels[] = {
        [INQ_BORDERS_TOUCH] = "4:3 Borders: Touch",
        [INQ_BORDERS_ART] = "4:3 Borders: Art",
        [INQ_BORDERS_OFF] = "4:3 Borders: Off"
    };
    fe_render_options_chrome(scene, fe, fe->has_gfx_opt_video ? &fe->gfx_opt_video : NULL,
                             fit, "menu-options-video", "Video");
    const struct inq_lgfx *gfx = fe->has_gfx_opt_video_row ? &fe->gfx_opt_video_row : NULL;
    const struct inq_ani *gem = gfx ? inq_fe_find_widget_anim(gfx, "menu-fb-video_bt2") : NULL;
    const struct inq_fe_options *draft = &fe->opt_draft;
    int32_t row_count = inq_fe_opt_video_row_count(fe);
    int32_t display_start = row_count - FE_OPT_VIDEO_DISPLAY_ROWS;
    for (int32_t vis = 0; vis < FE_OPT_VIDEO_VISIBLE && fe->opt_scroll + vis < row_count; ++vis) {
        int32_t row = fe->opt_scroll + vis;
        const int32_t off_x = 503;
        int32_t off_y = 114 + vis * 68;
        uint32_t w, h;
        bool is_fs;
        bool active;
        bool focused = (fe->focus_index == 0 && fe->opt_selected == row) ||
                       fe->hover_index == 100 + vis;
        char resolution[sizeof "4294967295 x 4294967295"];
        const char *label;
        if (inq_fe_opt_video_row_value(fe, row, &w, &h, &is_fs)) {
            if (is_fs) {
                active = draft->fullscreen;
                label = inq_fe_ui_text(fe, "Fullscreen", "Fullscreen");
            } else {
                active = w == draft->width && h == draft->height;
                snprintf(resolution, sizeof resolution, "%u x %u", (unsigned)w, (unsigned)h);
                label = resolution;
            }
        } else {
            switch (row - display_start) {
            case FE_OPT_VIDEO_FILTER:
                active = draft->display_filter != INQ_FILTER_LINEAR;
                label = filter_labels[draft->display_filter];
                break;
            case FE_OPT_VIDEO_ENHANCED_GFX:
                active = draft->enhanced_gfx;
                label = active ? "Enhanced Graphics: On" : "Enhanced Graphics: Off";
                break;
            case FE_OPT_VIDEO_SCANLINES:
                active = draft->crt_scanlines;
                label = active ? "CRT Scanlines: On" : "CRT Scanlines: Off";
                break;
            case FE_OPT_VIDEO_CURVE:
                active = draft->curved_screen;
                label = active ? "Curved Screen: On" : "Curved Screen: Off";
                break;
            case FE_OPT_VIDEO_BORDERS:
                active = draft->borders != INQ_BORDERS_OFF;
                label = border_labels[draft->borders];
                break;
            case FE_OPT_VIDEO_ASPECT:
                active = draft->stretch_fill;
                label = active ? "Aspect: Stretch" : "Aspect: Fit";
                break;
            case FE_OPT_VIDEO_LOOKAHEAD:
                active = draft->camera_lookahead;
                label = active ? "Camera Lookahead: On" : "Camera Lookahead: Off";
                break;
            case FE_OPT_VIDEO_COMBAT_TEXT:
                active = draft->floating_combat_text;
                label = active ? "Combat Numbers: On" : "Combat Numbers: Off";
                break;
            case FE_OPT_VIDEO_COMBAT_FX:
                active = draft->combat_feedback_fx;
                label = active ? "Hit Flash & Shake: On" : "Hit Flash & Shake: Off";
                break;
            case FE_OPT_VIDEO_LOOT_LABELS:
                active = draft->loot_labels;
                label = active ? "Loot Labels: On" : "Loot Labels: Off";
                break;
            case FE_OPT_VIDEO_MINIMAP:
                active = draft->corner_minimap;
                label = active ? "Corner Minimap: On" : "Corner Minimap: Off";
                break;
            case FE_OPT_VIDEO_BRIGHTNESS:
                active = draft->brightness != 100u;
                snprintf(resolution, sizeof resolution, "Brightness: %u%%", (unsigned)draft->brightness);
                label = resolution;
                break;
            case FE_OPT_VIDEO_READABLE_DIALOGUE:
                active = draft->readable_dialogue;
                label = active ? "Readable Dialogue: On" : "Readable Dialogue: Off";
                break;
            default:
                continue;
            }
        }

        if (gfx) {
            const struct fe_frame_override button = {
                .ani = gem, .frame = gem ? inq_fe_pick_button_frame(gem,
                    active ? FE_BUTTON_LOCK : FE_BUTTON_NORMAL, NULL) : NULL
            };
            fe_draw_lgfx_frames(scene, fe, gfx, 1, 1, fit, off_x, off_y, &button, 1);
        } else {
            inq_scene_push_rect(scene, 1, 1, inq_fe_opt_video_row_rect(fe, vis, fit), dark);
            inq_scene_push_rect(scene, 1, 2, inq_fe_scale_rect(fit,
                (const int32_t[4]){off_x + 24, off_y + 19, 18, 18}),
                active ? cream : dim_tint);
        }
        if (focused)
            inq_scene_push_rect(scene, 1, 2, inq_fe_scale_rect(fit,
                (const int32_t[4]){off_x - 6, off_y + 12, 3, 32}), cream);
        fe_draw_centered_text(scene, fe, 1, 2, inq_fe_scale_rect(fit,
            (const int32_t[4]){off_x + 81, off_y + 15, 237, 26}), label, cream, false);
    }
}

static const struct inq_ani_frame *fe_audio_bar_frame(const struct inq_ani *ani, bool locked)
{
    if (!ani || !ani->frame_count)
        return NULL;
    /* Audio slider frames are stored in normal, lock order. */
    return &ani->frames[locked && ani->frame_count > 1];
}

static void fe_render_options_audio(struct inq_scene *scene, const struct inq_frontend *fe,
                                     struct inq_rect_i32 fit)
{
    static const struct {
        const char *id;
        const char *fallback;
    } labels[] = {
        {"SoundVolume_Music", "Music"},
        {"SoundVolume_Ambient", "Environmental sounds"},
        {"SoundVolume_Player", "Player Character sounds"},
        {"SoundVolume_OtherChar", "NPC sounds"},
        {"SoundVolume_OtherAction", "Other game sounds"},
        {"SoundVolume_UI", "User-Interface sounds"},
        {"SoundVolume_Ambient_OGG", "Background sounds"},
        {"SFX Volume", "SFX Volume"},
        {"Master Volume", "Master Volume"}
    };
    fe_render_options_chrome(scene, fe, fe->has_gfx_opt_audio ? &fe->gfx_opt_audio : NULL,
                             fit, "menu-options-audio", "Audio");
    const struct inq_lgfx *gfx = fe->has_gfx_opt_audio_bar ? &fe->gfx_opt_audio_bar : NULL;
    const struct inq_ani *left = gfx ?
        inq_fe_find_widget_anim(gfx, "opt-horiz-slider_btnlft_hsl") : NULL;
    const struct inq_ani *right = gfx ?
        inq_fe_find_widget_anim(gfx, "opt-horiz-slider_btnrght_hsl") : NULL;
    const struct inq_ani *rider = gfx ?
        inq_fe_find_widget_anim(gfx, "opt-horiz-slider_rider_hsl") : NULL;

    for (int32_t vis = 0; vis < FE_OPT_AUDIO_VISIBLE; ++vis) {
        int32_t row = fe->opt_scroll + vis;
        if (row < 0 || (size_t)row >= sizeof labels / sizeof labels[0])
            continue;

        const int32_t off_x = 515;
        int32_t off_y = 104 + vis * 94;
        uint32_t volume = inq_fe_opt_audio_row_volume(&fe->opt_draft, row);
        int32_t track_x, track_w, thumb_w, travel;
        inq_fe_opt_audio_slider_metrics(fe, &track_x, &track_w, &thumb_w, &travel);
        int32_t slider_pos = (int32_t)(((int64_t)travel * volume + 50) / 100);
        int32_t left_index = 200 + vis * 2;
        bool left_hovered = fe->hover_index == left_index;
        bool right_hovered = fe->hover_index == left_index + 1;
        bool focused = fe->focus_index == 0 && fe->opt_selected == row;
        bool hovered = fe->hover_index == 100 + vis || left_hovered || right_hovered;

        if (gfx) {
            const struct fe_frame_override parts[] = {
                {.ani = left, .frame = fe_audio_bar_frame(left, left_hovered)},
                {.ani = right, .frame = fe_audio_bar_frame(right, right_hovered)},
                {.ani = rider}
            };
            fe_draw_lgfx_frames(scene, fe, gfx, 1, 1, fit, off_x, off_y, parts, 3);
            if (rider) {
                int32_t dx = (int32_t)((int64_t)off_x + track_x + slider_pos - rider->box[0]);
                fe_push_ani_frame(scene, fe, 1, 2, rider, fe_audio_bar_frame(rider, focused || hovered),
                                  fit, dx, off_y, NULL, false);
            }
        } else {
            inq_scene_push_rect(scene, 1, 1, inq_fe_opt_audio_row_rect(fe, vis, fit), dark);
            inq_scene_push_rect(scene, 1, 2, inq_fe_scale_rect(fit,
                (const int32_t[4]){off_x + track_x, off_y + 34, track_w, 4}), dim_tint);
            inq_scene_push_rect(scene, 1, 2, inq_fe_opt_audio_thumb_rect(fe, vis, volume, fit),
                focused || hovered ? white : cream);
            inq_scene_push_rect(scene, 1, 2, inq_fe_opt_audio_btn_rect(fe, vis, 0, fit),
                                left_hovered ? cream : dim_tint);
            inq_scene_push_rect(scene, 1, 2, inq_fe_opt_audio_btn_rect(fe, vis, 1, fit),
                                right_hovered ? cream : dim_tint);
            char percent[sizeof "4294967295%"];
            snprintf(percent, sizeof percent, "%u%%", (unsigned)volume);
            fe_draw_centered_text(scene, fe, 1, 2, inq_fe_scale_rect(fit,
                (const int32_t[4]){off_x + 292, off_y + 58, 68, 18}), percent, cream, false);
        }
        fe_draw_centered_text(scene, fe, 1, 2, inq_fe_scale_rect(fit,
            (const int32_t[4]){off_x + 76, off_y + 55, 224, 26}),
            inq_fe_ui_text(fe, labels[row].id, labels[row].fallback), cream, false);
    }
}

static void fe_render_options_controls(struct inq_scene *scene, const struct inq_frontend *fe,
                                        struct inq_rect_i32 fit)
{
    static const struct { const char *action; const char *key; } fallback_controls[] = {
        {"Primary action", "LMB"},
        {"Attack in place", "Shift + LMB"},
        {"Cast spell", "RMB"},
        {"Swap weapon", "W"},
        {"Toggle run / walk", "R"},
        {"Character sheet", "C"},
        {"Inventory", "I"},
        {"Quests", "Q"},
        {"Notes", "N"},
        {"Evidence", "P"},
        {"Spellbook", "S"},
        {"Skillbook", "K"},
        {"Combat mode", "T"},
        {"World map", "M"},
        {"Highlight loot", "Alt"},
        {"Quickbelt slots", "1 - 8"},
        {"Quick spells", "F1 - F12"},
        {"Party attack", "A"},
        {"Party follow", "F"},
        {"Party guard", "G"},
        {"Party hold", "Z"},
        {"Tactical Pause", "Space"},
        {"Main menu", "Esc"},
        {"Quick save", "F5"},
        {"Quick load", "F9"},
        {"Zoom camera", "Wheel"},
        {"Center camera", "Home"},
        {"Toggle minimap", "Tab"},
        {"Graphics", "F8"},
        {"Fullscreen / Filter", "F11"}
    };

    fe_render_options_chrome(scene, fe, fe->has_gfx_opt_controls ? &fe->gfx_opt_controls : NULL,
                             fit, "menu-options-controls", "Controls");
    for (int32_t vis = 0; vis < FE_OPT_CONTROLS_VISIBLE; ++vis) {
        int32_t row = fe->opt_scroll + vis + 1;
        if (row < 1 || row > FE_OPT_CONTROLS_COUNT)
            continue;

        const int32_t off_x = 480;
        int32_t off_y = 104 + vis * 36;
        if (fe->has_gfx_opt_controls_row)
            fe_draw_lgfx_all(scene, fe, &fe->gfx_opt_controls_row, 1, 1, fit, off_x, off_y);
        else
            inq_scene_push_rect(scene, 1, 1, inq_fe_opt_controls_row_rect(fe, vis, fit), dark);

        char id[sizeof "GameControlsText_2147483647a"];
        snprintf(id, sizeof id, "GameControlsText_%02da", (int)row);
        fe_draw_text_box(scene, fe, 1, 2, inq_fe_scale_rect(fit,
            (const int32_t[4]){off_x + 16, off_y + 5, 265, 22}),
            inq_fe_ui_text(fe, id, fallback_controls[row - 1].action), cream, false, false);
        snprintf(id, sizeof id, "GameControlsText_%02db", (int)row);
        fe_draw_centered_text(scene, fe, 1, 2, inq_fe_scale_rect(fit,
            (const int32_t[4]){off_x + 300, off_y + 5, 121, 22}),
            inq_fe_ui_text(fe, id, fallback_controls[row - 1].key), cream, false);
    }
}

static void fe_render_difficulty(struct inq_scene *scene, const struct inq_frontend *fe,
                                 struct inq_rect_i32 fit)
{
    static const char *const names[] = {"menu-newgame-difficulty-easy_btr",
        "menu-newgame-difficulty-medium_btr", "menu-newgame-difficulty-hard_btr"};
    static const char *const labels[] = {"Easy", "Medium", "Hard"};
    struct fe_frame_override buttons[3];
    fe_render_main(scene, fe, fit, false);
    fe_menu_buttons(scene, fe, fe->has_gfx_diff ? &fe->gfx_diff : NULL, fit, 1, 0,
        fe->hover_index, fe->focus_index, names, labels, 3, 0, inq_fe_diff_btn_rect, buttons);
    if (fe->has_gfx_diff)
        fe_draw_lgfx_frames(scene, fe, &fe->gfx_diff, 1, 0, fit, 0, 0, buttons, 3);
    fe_draw_options_title(scene, fe, fe->has_gfx_diff ? &fe->gfx_diff : NULL, fit,
                          "menu-newgame-difficulty-title_dw", "Difficulty");
    static const char *const tiers[] = {"Penitent", "Heretic", "Apocalyptic"};
    const struct inq_rgba8 gold = {177, 139, 75, 255};
    char labels_eternal[5][96];
    snprintf(labels_eternal[0], sizeof labels_eternal[0], "Mode: %s  (E)",
             fe->draft.eternal_enabled ? "Eternal" : "Classic");
    snprintf(labels_eternal[1], sizeof labels_eternal[1], "Tier: %s",
             tiers[fe->draft.eternal_tier % 3u]);
    snprintf(labels_eternal[2], sizeof labels_eternal[2], "/players: %u",
             (unsigned)fe->draft.eternal_players);
    snprintf(labels_eternal[3], sizeof labels_eternal[3], "Iron Inquisitor: %s",
             fe->draft.eternal_iron ? "On" : "Off");
    if (fe->draft.eternal_seed)
        snprintf(labels_eternal[4], sizeof labels_eternal[4], "Seed: %llu (randomize)",
                 (unsigned long long)fe->draft.eternal_seed);
    else
        snprintf(labels_eternal[4], sizeof labels_eternal[4], "Seed: Auto (randomize)");
    inq_scene_push_rect(scene, 1, 1, inq_fe_scale_rect(fit,
        (const int32_t[4]){474, 446, 452, 238}), gold);
    inq_scene_push_rect(scene, 1, 2, inq_fe_scale_rect(fit,
        (const int32_t[4]){476, 448, 448, 234}), dark);
    fe_draw_centered_text(scene, fe, 1, 3, inq_fe_scale_rect(fit,
        (const int32_t[4]){480, 450, 440, 26}), "Eternal Inquisition", cream, false);
    for (int32_t i = 0; i < 5; ++i) {
        struct inq_rect_i32 rect = inq_fe_diff_eternal_rect(fe, i, fit);
        inq_scene_push_rect(scene, 1, 3, rect, dim_tint);
        fe_draw_centered_text(scene, fe, 1, 4, rect, labels_eternal[i], cream, false);
    }
}

static struct inq_rect_i32 fe_credits_body_rect(struct inq_rect_i32 fit)
{
    return inq_fe_scale_rect(fit, (const int32_t[4]){445, 108, 505, 558});
}

static const char fe_credits_missing_msg[] = "Credits unavailable";
static const struct inq_rgba8 credits_amber = {216u, 138u, 60u, 255u};

static const char *fe_credits_lookup(const struct inq_frontend *fe, int32_t line)
{
    if (!fe || !fe->has_ui_strings)
        return NULL;
    char id[32];
    snprintf(id, sizeof id, "CreditsText_%02d", (int)(line + 1));
    return inq_ui_strings_get(&fe->ui_strings, id, NULL);
}

static int32_t fe_credits_last_nonempty(const struct inq_frontend *fe)
{
    for (int32_t i = (int32_t)FE_CREDITS_LINES - 1; i >= 0; --i) {
        const char *raw = fe_credits_lookup(fe, i);
        if (raw && raw[0])
            return i;
    }
    return -1;
}

static int32_t fe_credits_layout_entry(struct inq_scene *scene, const struct inq_frontend *fe,
                                       struct inq_rect_i32 body, const char *text, int64_t draw_y,
                                       int32_t top, int32_t bottom)
{
    char tmp[512];
    char *buf = fe_copy_unescaped_newlines(text, tmp, sizeof tmp, true);
    if (!buf)
        return 0;

    int32_t gap = fe->has_font_small ? 4 : 0;
    int64_t height = 0;
    char *next;
    for (char *segment = buf; segment; segment = next) {
        next = strchr(segment, '\n');
        if (next)
            *next++ = '\0';
        const char *line = *segment ? segment : " ";
        struct inq_rect_i32 rect = fe_center_text_rect(fe,
            (struct inq_rect_i32){body.x, 0, body.w, body.h}, line, false);
        int32_t line_h = fe_layout_text_window(NULL, fe, 1, 3, rect, line, credits_amber,
                                               false, false, INT32_MIN, INT32_MAX);
        int64_t y = draw_y + height;
        if (scene && y < bottom && y + line_h > top) {
            rect.y = inq_fe_clamp_i32(y, INT32_MIN, INT32_MAX);
            fe_layout_text_window(scene, fe, 1, 3, rect, line, credits_amber,
                                  false, false, top, bottom);
        }
        height += (int64_t)line_h + gap;
    }

    if (buf != tmp)
        free(buf);
    return inq_fe_clamp_i32(height, 0, INT32_MAX);
}

static int32_t fe_credits_entry_height(const struct inq_frontend *fe, struct inq_rect_i32 body,
                                       const char *text)
{
    return fe_credits_layout_entry(NULL, fe, body, text, 0, INT32_MIN, INT32_MAX);
}

int32_t inq_fe_credits_line_step(const struct inq_frontend *fe, struct inq_rect_i32 fit)
{
    struct inq_rect_i32 body = fe_credits_body_rect(fit);
    if (!body.w || !body.h)
        return 12;
    int32_t step = fe ? fe_credits_entry_height(fe, body, " ") : 0;
    return step > 0 ? step : 1;
}

int32_t inq_fe_credits_max_scroll(const struct inq_frontend *fe, struct inq_rect_i32 fit)
{
    if (!fe)
        return 0;
    struct inq_rect_i32 body = fe_credits_body_rect(fit);
    if (!body.w || !body.h)
        return 0;
    int32_t last = fe_credits_last_nonempty(fe);
    int64_t total_h = 0;
    if (last < 0) {
        total_h = fe_credits_entry_height(fe, body, fe_credits_missing_msg);
    } else {
        for (int32_t i = 0; i <= last; ++i) {
            const char *raw = fe_credits_lookup(fe, i);
            if (!raw)
                continue;
            total_h += fe_credits_entry_height(fe, body, raw);
        }
    }
    return inq_fe_clamp_i32(total_h - (int64_t)body.h, 0, INT32_MAX);
}

static void fe_render_credits(struct inq_scene *scene, const struct inq_frontend *fe,
                              struct inq_rect_i32 fit)
{
    static const char *const names[] = {"menu-credits_btnup_sb", "menu-credits_btndn_sb"};
    static const char *const labels[] = {"^", "v"};
    struct fe_frame_override arrows[2];
    fe_render_main(scene, fe, fit, false);
    fe_menu_buttons(scene, fe, fe->has_gfx_credits ? &fe->gfx_credits : NULL, fit, 1, 0,
        -1, -1, names, labels, 2, 0, inq_fe_credits_arrow_rect, arrows);
    if (fe->has_gfx_credits)
        fe_draw_lgfx_frames(scene, fe, &fe->gfx_credits, 1, 0, fit, 0, 0, arrows, 2);
    fe_draw_options_title(scene, fe, fe->has_gfx_credits ? &fe->gfx_credits : NULL, fit,
                          "menu-credits-title_dw", "Credits");
    struct inq_rect_i32 body = fe_credits_body_rect(fit);
    if (!body.w || !body.h)
        return;
    int32_t top = body.y;
    int32_t bottom = inq_fe_clamp_i32((int64_t)body.y + body.h, INT32_MIN, INT32_MAX);
    int32_t last = fe_credits_last_nonempty(fe);
    int32_t scroll = inq_fe_clamp_i32(fe->credits_scroll, 0, inq_fe_credits_max_scroll(fe, fit));
    int64_t draw_y = (int64_t)top - scroll;
    if (last < 0) {
        fe_credits_layout_entry(scene, fe, body, fe_credits_missing_msg, draw_y, top, bottom);
        return;
    }
    for (int32_t i = 0; i <= last && draw_y < bottom; ++i) {
        const char *raw = fe_credits_lookup(fe, i);
        if (raw)
            draw_y += fe_credits_layout_entry(scene, fe, body, raw, draw_y, top, bottom);
    }
}

static void fe_render_select_player(struct inq_scene *scene, const struct inq_frontend *fe,
                                    struct inq_rect_i32 fit)
{
    static const char *const names[] = {"newgame-selectplayer-paladin_btr",
        "newgame-selectplayer-priest_btr", "newgame-selectplayer-thief_btr",
        "newgame-selectplayer-back_btr"};
    static const char *const labels[] = {"Paladin", "Priest", "Thief", "Back"};
    int32_t active_cls = inq_fe_select_active_cls(fe);

    struct fe_frame_override frames[10];
    struct inq_rect_i32 figure_rects[3];
    fe_menu_buttons(scene, fe, fe->has_gfx_select ? &fe->gfx_select : NULL, fit, 0, 0,
        fe->hover_index, fe->focus_index, names, labels, 4, 0, inq_fe_select_btn_rect, frames);
    if (fe->has_gfx_select) {
        for (int32_t cls = 0; cls < 3; ++cls) {
            const struct inq_ani *loiter =
                inq_fe_find_widget_anim(&fe->gfx_select, inq_fe_select_figure_names[cls][0]);
            const struct inq_ani *intro =
                inq_fe_find_widget_anim(&fe->gfx_select, inq_fe_select_figure_names[cls][1]);
            bool use_intro = cls == active_cls && intro && intro->enabled && intro->frame_count > 0;
            struct fe_frame_override *pair = &frames[4 + cls * 2];
            pair[0] = (struct fe_frame_override){.ani = loiter};
            pair[1] = (struct fe_frame_override){.ani = intro};
            struct fe_frame_override *chosen = &pair[use_intro ? 1 : 0];
            const struct inq_ani *ani = chosen->ani;
            if (ani && ani->enabled && ani->frame_count > 0) {
                chosen->frame = &ani->frames[use_intro ? ani->frame_count / 2 : 0];
                if (ani->box[2] <= 0 || ani->box[3] <= 0) {
                    figure_rects[cls] = inq_fe_select_figure_rect(fe, cls, fit);
                    chosen->dst = &figure_rects[cls];
                }
            }
        }
        fe_draw_lgfx_frames(scene, fe, &fe->gfx_select, 0, 0, fit, 0, 0, frames, 10);
    }
    fe_draw_centered_text(scene, fe, 0, 3,
        inq_fe_scale_rect(fit, (const int32_t[4]){412, 13, 269, 28}),
        inq_fe_ui_text(fe, "ChooseYourCharacter", ""), cream, false);
}

static void fe_render_confirm(struct inq_scene *scene, const struct inq_frontend *fe,
                              struct inq_rect_i32 fit, uint32_t vw, uint32_t vh)
{
    static const char *const names[] = {"menu-questionbox-yes_btr", "menu-questionbox-no_btr"};
    static const char *const labels[] = {"Yes", "No"};
    struct fe_frame_override buttons[2];
    inq_scene_push_rect(scene, 4, 0, (struct inq_rect_i32){0, 0, vw, vh},
                        (struct inq_rgba8){10, 8, 12, 165});
    fe_menu_buttons(scene, fe, fe->has_gfx_qbox ? &fe->gfx_qbox : NULL, fit, 4, 1,
        fe->confirm_hover, fe->confirm_focus, names, labels, 2, 0, inq_fe_confirm_btn_rect, buttons);
    if (fe->has_gfx_qbox)
        fe_draw_lgfx_frames(scene, fe, &fe->gfx_qbox, 4, 1, fit, 237, 225, buttons, 2);
    const char *prompt;
    if (fe->confirm_kind == FE_CONFIRM_AUTO_POINTS)
        prompt = inq_fe_ui_text(fe, "NewGame_Err_PointsLeft", "Use remaining points?");
    else if (fe->confirm_kind == FE_CONFIRM_AUTO_BOOKS)
        prompt = inq_fe_ui_text(fe, "NewGame_Err_BooksLeft", "Select remaining Arcane Tomes automatically?");
    else if (fe->confirm_kind == FE_CONFIRM_QUIT_GAME)
        prompt = "Quit current game and exit? Unsaved progress will be lost.";
    else if (fe->confirm_kind == FE_CONFIRM_LOAD_GAME)
        prompt = "Load saved game? Unsaved progress will be lost.";
    else if (fe->confirm_kind == FE_CONFIRM_SAVE_GAME)
        prompt = "Overwrite existing saved game? Previous save will be replaced.";
    else if (fe->confirm_kind == FE_CONFIRM_DELETE_SLOT)
        prompt = inq_fe_ui_text(fe, "DeleteSave", "Do you really want to delete this saved game?");
    else
        prompt = inq_fe_ui_text(fe, "StartGame_EndGameQ", "Quit current game and start new?");
    char prompt_buf[256];
    if (fe->has_in_memory_quicksave &&
        (fe->confirm_kind == FE_CONFIRM_NEW_GAME_QUIT || fe->confirm_kind == FE_CONFIRM_QUIT_GAME)) {
        snprintf(prompt_buf, sizeof prompt_buf, "%s\\n(Also clears in-memory quicksave)", prompt);
        prompt = prompt_buf;
    }
    fe_draw_text_box(scene, fe, 4, 4, inq_fe_scale_rect(fit,
        (const int32_t[4]){237 + 136, 225 + 88, 297, 113}), prompt, cream, false, true);
}

static void fe_render_cursor(struct inq_scene *scene, const struct inq_frontend *fe,
                              int32_t cursor_x, int32_t cursor_y)
{
    if (cursor_x < 0 || cursor_y < 0)
        return;
    struct inq_surface_view sv;
    if (fe_load_sprite(fe, "graphics/ui/cursor/default/default_pri.tga", false, &sv))
        inq_scene_push_sprite(scene, 5, 0, sv, (struct inq_rect_i32){0, 0, sv.w, sv.h},
                              (struct inq_rect_i32){cursor_x, cursor_y, sv.w, sv.h}, white, false);
    else
        inq_scene_push_rect(scene, 5, 0, (struct inq_rect_i32){cursor_x, cursor_y, 10, 10}, white);
}

static const int32_t *fe_attrib_box(const struct inq_lgfx *gfx, const char *suffix,
                                   const int32_t fallback[4])
{
    char name[64];
    snprintf(name, sizeof name, "newgame-attribs-%s", suffix);
    const struct inq_ani *ani = gfx ? inq_fe_find_widget_anim(gfx, name) : NULL;
    if (gfx && !ani)
        ani = inq_fe_find_widget_anim(gfx, suffix);
    return ani && ani->box[2] > 0 && ani->box[3] > 0 ? ani->box : fallback;
}

static void fe_draw_attrib_text(struct inq_scene *scene, const struct inq_frontend *fe,
                                const struct inq_lgfx *gfx, struct inq_rect_i32 fit,
                                const char *suffix, const int32_t box[4],
                                const char *text, bool prefer_main, bool unescape_newlines)
{
    fe_draw_text_box(scene, fe, 3, 0, inq_fe_scale_rect(fit, fe_attrib_box(gfx, suffix, box)),
                     text, cream, prefer_main, unescape_newlines);
}

static const char *fe_fit_name_tail(const struct inq_frontend *fe, struct inq_rect_i32 rect,
                                    const char *name)
{
    const char *tail = name;
    bool main = !fe->has_font_small && fe->has_font_main;
    const struct inq_bfi_font *font = main ? &fe->font_main : &fe->font_small;
    struct inq_surface_view atlas;
    if ((fe->has_font_main || fe->has_font_small) &&
        fe_load_sprite(fe, main ? "local/fnt/nosferatu.bmp" : "local/fnt/nosferatus.bmp",
                       true, &atlas)) {
        int32_t single_h = inq_render_measure_bfi_height(font, (int32_t)rect.w, "_");
        while (tail[0] && tail[1] &&
               inq_render_measure_bfi_height(font, (int32_t)rect.w, tail) > single_h)
            (void)fe_utf8_next_cp(&tail);
    } else {
        uint32_t scale = rect.h >= 22u ? 2u : 1u;
        int64_t avail = (int64_t)rect.w - 2;
        size_t total = 0;
        for (const char *p = tail; *p;) {
            uint32_t cp = fe_utf8_next_cp(&p);
            total += fe_fallback_cp_glyphs(cp);
        }
        while (tail[0] && tail[1] &&
               (int64_t)total * (int64_t)(4u * scale) - (int64_t)scale > avail) {
            uint32_t cp = fe_utf8_next_cp(&tail);
            total -= fe_fallback_cp_glyphs(cp);
        }
    }
    return tail;
}

static void fe_upper_colon(const char *src, char *dst, size_t cap)
{
    if (cap == 0u)
        return;
    size_t i = 0;
    for (; i + 1u < cap && src[i]; ++i) {
        char ch = src[i];
        dst[i] = ch >= 'a' && ch <= 'z' ? (char)(ch - 'a' + 'A') : ch;
    }
    if (i > 0u && i + 1u < cap && dst[i - 1u] != ':')
        dst[i++] = ':';
    dst[i] = '\0';
}

static void fe_render_attrib(struct inq_scene *scene, const struct inq_frontend *fe,
                             struct inq_rect_i32 fit)
{
    static const char *const names[] = {
        "newgame-attribs-up-strength_btr", "newgame-attribs-up-dex_btr",
        "newgame-attribs-up-int_btr", "newgame-attribs-up-const_btr",
        "newgame-attribs-up-speed_btr", "newgame-attribs-down-strength_btr",
        "newgame-attribs-down-dex_btr", "newgame-attribs-down-int_btr",
        "newgame-attribs-down-const_btr", "newgame-attribs-down-speed_btr",
        "newgame-attribs-prevportrait_btr", "newgame-attribs-nextportrait_btr",
        "newgame-attribs-startgame_btr", "newgame-attribs-mainmenu_btr",
        "newgame-attribs-whitemagic1_bt2", "newgame-attribs-whitemagic2_bt2",
        "newgame-attribs-whitemagic3_bt2", "newgame-attribs-blackmagic1_bt2",
        "newgame-attribs-blackmagic2_bt2", "newgame-attribs-blackmagic3_bt2"
    };
    static const char *const labels[] = {"+", "+", "+", "+", "+", "-", "-", "-", "-", "-",
        "<", ">", "Start Game", "Main Menu", "*", "*", "*", "*", "*", "*"};
    const struct inq_lgfx *gfx = fe->has_gfx_attrib ? &fe->gfx_attrib : NULL;
    const struct inq_fe_new_game *d = &fe->draft;
    struct fe_frame_override buttons[sizeof names / sizeof names[0]] = {0};
    fe_menu_buttons(scene, fe, gfx, fit, 0, 0, fe->hover_index, fe->focus_index,
        names, labels, sizeof buttons / sizeof buttons[0], 0, inq_fe_attrib_ctrl_rect, buttons);
    for (size_t m = 0; m < 6u; ++m) {
        size_t bi = 14u + m;
        if (buttons[bi].ani) {
            enum fe_button_state st = (d->magic_school_mask & (1u << m)) ? FE_BUTTON_LOCK :
                ((fe->hover_index == (int32_t)bi || fe->focus_index == (int32_t)bi) ?
                    FE_BUTTON_LOCK : FE_BUTTON_NORMAL);
            buttons[bi].frame = inq_fe_pick_button_frame(buttons[bi].ani, st, NULL);
        }
    }
    if (gfx) {
        for (int pass = 0; pass < 2; ++pass) {
            for (size_t a = 0; a < gfx->anim_count; ++a) {
                const struct inq_ani *ani = &gfx->anims[a];
                if (!ani->frame_count)
                    continue;
                const char *path = ani->frames[0].path;
                if (strstr(path, "attribute_ram_") || strstr(path, "attribute_portrait_center"))
                    continue;
                const struct inq_ani_frame *frame = &ani->frames[0];
                for (size_t i = 0; i < sizeof buttons / sizeof buttons[0]; ++i) {
                    if (buttons[i].ani == ani) {
                        frame = buttons[i].frame;
                        break;
                    }
                }
                if (!frame || fe_is_cutout_fill(frame->path) != (pass == 0))
                    continue;
                fe_push_ani_frame(scene, fe, 0, 0, ani, frame, fit, 0, 0, NULL, false);
            }
        }
    }

    static const int32_t fallback_pb[4] = {791, 313, 5, 5};
    const int32_t *pb = fe_attrib_box(gfx, "portraitpos", fallback_pb);
    int64_t cx = (int64_t)pb[0] + pb[2] / 2;
    int64_t cy = (int64_t)pb[1] + pb[3] / 2;
    char ppath[INQ_VFS_PATH_MAX];
    struct inq_surface_view psv;
    inq_player_class_portrait_path(d->player_class, d->portrait_index, true, ppath, sizeof ppath);
    if (fe_load_sprite(fe, ppath, false, &psv) && psv.w > 0u && psv.h > 0u) {
        const int32_t box[4] = {
            inq_fe_clamp_i32(cx - (int64_t)psv.w / 2, INT32_MIN, INT32_MAX),
            inq_fe_clamp_i32(cy - (int64_t)psv.h / 2, INT32_MIN, INT32_MAX),
            (int32_t)psv.w, (int32_t)psv.h
        };
        inq_scene_push_sprite(scene, 1, 0, psv, (struct inq_rect_i32){0, 0, psv.w, psv.h},
                              inq_fe_scale_rect(fit, box), white, false);
    } else {
        const int32_t pbox[4] = {
            inq_fe_clamp_i32(cx - 90, INT32_MIN, INT32_MAX),
            inq_fe_clamp_i32(cy - 110, INT32_MIN, INT32_MAX),
            180, 220
        };
        struct inq_rect_i32 rect = inq_fe_scale_rect(fit, pbox);
        char plabel[32];
        snprintf(plabel, sizeof plabel, "Portrait %u/4", (unsigned)d->portrait_index + 1u);
        inq_scene_push_rect(scene, 1, 0, rect, dark);
        fe_draw_text_box(scene, fe, 1, 1, rect, plabel, cream, false, false);
    }

    if (gfx) {
        for (size_t a = 0; a < gfx->anim_count; ++a) {
            const struct inq_ani *ani = &gfx->anims[a];
            if (ani->frame_count && strstr(ani->frames[0].path, "attribute_ram_"))
                fe_push_ani_frame(scene, fe, 2, 0, ani, &ani->frames[0], fit, 0, 0, NULL, false);
        }
    }

    char name[sizeof fe->name_edit + sizeof fe->ime_preedit + 4];
    if (fe->ime_preedit[0])
        snprintf(name, sizeof name, "%s[%s]_", fe->name_edit, fe->ime_preedit);
    else
        snprintf(name, sizeof name, "%s_", fe->name_edit);
    fe_draw_centered_text(scene, fe, 3, 0,
        inq_fe_scale_rect(fit, fe_attrib_box(gfx, "prof_dw", (const int32_t[4]){122, 73, 161, 26})),
        inq_fe_class_label(fe, d->player_class), cream, false);
    struct inq_rect_i32 name_rect =
        inq_fe_scale_rect(fit, fe_attrib_box(gfx, "name_dw", (const int32_t[4]){101, 121, 203, 26}));
    fe_draw_text_box(scene, fe, 3, 0, name_rect, fe_fit_name_tail(fe, name_rect, name), cream, false, false);
    fe_draw_attrib_text(scene, fe, gfx, fit, "portrait-title_dw", (const int32_t[4]){688, 73, 208, 26},
                        inq_fe_ui_text(fe, "Portrait", "Portrait"), false, true);
    char title[128];
    fe_upper_colon(inq_fe_ui_text(fe, "Attributes", "Attributes"), title, sizeof title);
    fe_draw_attrib_text(scene, fe, gfx, fit, "attribtitle_dw", (const int32_t[4]){101, 168, 203, 26},
                        title, false, true);

    int32_t hp = 1, sta = 1, mana = 1;
    inq_world_combat_calc_max_vitals(d->player_class, 0, d->str, d->dex, d->con, d->intel,
                                    &hp, &sta, &mana);
    const struct {
        const char *widget, *id, *fallback;
        int32_t label_x, y, label_w, value_x, value;
    } rows[] = {
        {"strength", "BaseAttrib_1", "Strength", 98, 211, 123, 233, d->str},
        {"dex", "BaseAttrib_2", "Dexterity", 98, 246, 123, 233, d->dex},
        {"int", "BaseAttrib_4", "Intelligence", 98, 280, 123, 233, d->intel},
        {"const", "BaseAttrib_3", "Constitution", 98, 315, 123, 233, d->con},
        {"speed", "BaseAttrib_5", "Speed", 98, 351, 123, 233, d->speed},
        {"attribpnts", "NewGame_DistPoints", "Points to use", 98, 393, 144, 263, fe->points_left},
        {"health", "Health", "Health", 378, 82, 154, 546, hp},
        {"stamina", "Stamina", "Stamina", 378, 118, 154, 546, sta},
        {"mana", "Mana", "Mana", 378, 154, 154, 546, mana}
    };
    for (size_t i = 0; i < sizeof rows / sizeof rows[0]; ++i) {
        char widget[32], value[16];
        snprintf(widget, sizeof widget, "%s-title_dw", rows[i].widget);
        fe_draw_attrib_text(scene, fe, gfx, fit, widget,
            (const int32_t[4]){rows[i].label_x, rows[i].y, rows[i].label_w, 22},
            inq_fe_ui_text(fe, rows[i].id, rows[i].fallback), false, true);
        snprintf(widget, sizeof widget, "%s_dw", rows[i].widget);
        snprintf(value, sizeof value, "%" PRId32, rows[i].value);
        fe_draw_attrib_text(scene, fe, gfx, fit, widget,
            (const int32_t[4]){rows[i].value_x, rows[i].y, 36, 22}, value, false, false);
    }
    fe_upper_colon(inq_fe_ui_text(fe, "MagicalBooks", "Arcane Tomes"), title, sizeof title);
    fe_draw_attrib_text(scene, fe, gfx, fit, "magic-title_dw", (const int32_t[4]){92, 440, 225, 26},
                        title, false, true);
    static const struct {
        const char *widget, *id;
        int32_t y;
    } tomes[] = {
        {"whitemagic1_dw", "Abil_Magic-Theologia", 484},
        {"whitemagic2_dw", "SkillName_1", 518},
        {"whitemagic3_dw", "SkillName_2", 551},
        {"blackmagic1_dw", "SkillName_3", 586},
        {"blackmagic2_dw", "SkillName_4", 621},
        {"blackmagic3_dw", "SkillName_5", 656}
    };
    for (size_t i = 0; i < sizeof tomes / sizeof tomes[0]; ++i)
        fe_draw_attrib_text(scene, fe, gfx, fit, tomes[i].widget,
            (const int32_t[4]){132, tomes[i].y, 175, 22},
            inq_fe_ui_text(fe, tomes[i].id, ""), false, true);

    char magic_points[16];
    snprintf(magic_points, sizeof magic_points, "%" PRId32, fe->white_magic_left);
    fe_draw_centered_text(scene, fe, 3, 0,
        inq_fe_scale_rect(fit, fe_attrib_box(gfx, "whitemagicpnts_dw", (const int32_t[4]){138, 696, 36, 22})),
        magic_points, cream, false);
    snprintf(magic_points, sizeof magic_points, "%" PRId32, fe->black_magic_left);
    fe_draw_centered_text(scene, fe, 3, 0,
        inq_fe_scale_rect(fit, fe_attrib_box(gfx, "blackmagicpnts_dw", (const int32_t[4]){228, 696, 36, 22})),
        magic_points, cream, false);

    fe_upper_colon(inq_fe_ui_text(fe, "Skills", "Skills"), title, sizeof title);
    fe_draw_attrib_text(scene, fe, gfx, fit, "skills-title_dw", (const int32_t[4]){381, 200, 203, 26},
                        title, false, true);
    static const struct {
        const char *id;
        int32_t y;
    } basic_skills[] = {
        {"SkillName_7", 247}, {"SkillName_8", 282}, {"SkillName_9", 316},
        {"SkillName_10", 351}, {"SkillName_32", 387}
    };
    char widget[32];
    for (size_t i = 0; i < sizeof basic_skills / sizeof basic_skills[0]; ++i) {
        snprintf(widget, sizeof widget, "basicskills%zu_dw", i + 1u);
        fe_draw_attrib_text(scene, fe, gfx, fit, widget,
            (const int32_t[4]){377, basic_skills[i].y, 204, 22},
            inq_fe_ui_text(fe, basic_skills[i].id, ""), false, true);
    }

    static const int32_t class_skill_y[] = {446, 481, 515, 550, 586, 622, 657};
    int first_skill = 18;
    if (d->player_class == INQ_CLASS_PRIEST)
        first_skill = 11;
    else if (d->player_class == INQ_CLASS_THIEF)
        first_skill = 25;
    for (size_t i = 0; i < sizeof class_skill_y / sizeof class_skill_y[0]; ++i) {
        char id[16];
        snprintf(widget, sizeof widget, "exskills%zu_dw", i + 1u);
        snprintf(id, sizeof id, "SkillName_%d", first_skill + (int)i);
        fe_draw_attrib_text(scene, fe, gfx, fit, widget,
            (const int32_t[4]){377, class_skill_y[i], 204, 22},
            inq_fe_ui_text(fe, id, ""), false, true);
    }
}

static void fe_render_status(struct inq_scene *scene, const struct inq_frontend *fe,
                             struct inq_rect_i32 fit)
{
    if (!fe->status_msg[0])
        return;
    static const int32_t box_default[4] = {390, 640, 600, 32};
    static const int32_t box_attrib[4]  = {112, 722, 800, 32};
    static const int32_t box_select[4]  = {212, 46, 600, 32};
    static const int32_t box_slots[4]   = {430, 654, 538, 32};
    const int32_t *box = box_default;
    if (fe->screen == INQ_FE_ATTRIB)
        box = box_attrib;
    else if (fe->screen == INQ_FE_SELECT_PLAYER)
        box = box_select;
    else if (fe->screen == INQ_FE_LOAD_GAME || fe->screen == INQ_FE_SAVE_GAME ||
             fe->screen == INQ_FE_OPTIONS ||
             (fe->screen >= INQ_FE_OPTIONS_VIDEO && fe->screen <= INQ_FE_OPTIONS_CONTROLS))
        box = box_slots;
    struct inq_rect_i32 banner = inq_fe_scale_rect(fit, box);
    inq_scene_push_rect(scene, 3, 20, banner, dark);
    fe_draw_text_box(scene, fe, 3, 21, banner, fe->status_msg, cream, false, false);
}

void inq_frontend_render(struct inq_frontend *fe, struct inq_scene *scene,
                         uint32_t vw, uint32_t vh, int32_t cursor_x, int32_t cursor_y)
{
    inq_scene_init(scene, (struct inq_rgba8){12u, 10u, 14u, 255u});
    if (!fe || !scene || fe->screen == INQ_FE_NONE)
        return;
    if (fe->img_cache)
        inq_img_cache_begin_frame(fe->img_cache);
    struct inq_rect_i32 fit = inq_fe_calc_menu_fit(vw, vh);
    vw = vw ? vw : 800u;
    vh = vh ? vh : 600u;
    switch (fe->screen) {
    case INQ_FE_MAIN: fe_render_main(scene, fe, fit, true); break;
    case INQ_FE_OPTIONS: fe_render_options(scene, fe, fit); break;
    case INQ_FE_OPTIONS_VIDEO: fe_render_options_video(scene, fe, fit); break;
    case INQ_FE_OPTIONS_AUDIO: fe_render_options_audio(scene, fe, fit); break;
    case INQ_FE_OPTIONS_CONTROLS: fe_render_options_controls(scene, fe, fit); break;
    case INQ_FE_DIFFICULTY: fe_render_difficulty(scene, fe, fit); break;
    case INQ_FE_CREDITS: fe_render_credits(scene, fe, fit); break;
    case INQ_FE_SELECT_PLAYER: fe_render_select_player(scene, fe, fit); break;
    case INQ_FE_ATTRIB: fe_render_attrib(scene, fe, fit); break;
    case INQ_FE_LOAD_GAME:
    case INQ_FE_SAVE_GAME: fe_render_load_save(scene, fe, fit); break;
    case INQ_FE_NONE: break;
    }
    fe_render_status(scene, fe, fit);
    if (fe->confirm_kind != FE_CONFIRM_NONE)
        fe_render_confirm(scene, fe, fit, vw, vh);
    fe_render_cursor(scene, fe, cursor_x, cursor_y);
}
