/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ui/frontend_priv.h"
#include "core/core.h"
#include "fmt/fmt_img.h"
#include "fmt/fmt_textxml.h"
#include "input/input.h"
#include "render/render.h"
#include "text/text.h"
#include "vfs/vfs.h"

#include <ctype.h>
#include <limits.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>

static uint64_t fe_seed_clock_bits(void)
{
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    uint64_t ticks = ((uint64_t)now.dwHighDateTime << 32) | now.dwLowDateTime;
    uint64_t seconds = ticks / UINT64_C(10000000);
    uint64_t nanoseconds = (ticks % UINT64_C(10000000)) * 100u;
    LARGE_INTEGER counter;
    uint64_t clock_bits = seconds ^ (nanoseconds << 32);
    if (QueryPerformanceCounter(&counter))
        clock_bits ^= (uint64_t)counter.QuadPart;
    return clock_bits;
}
#endif

static const char FE_NAME_TOO_LONG_MSG[] = "Name is too long (max 31 bytes; Del clears)";
static const char FE_IME_START_MSG[] = "Finish text composition before starting";
static const char FE_NAME_INVALID_MSG[] = "Invalid hero name";

static bool options_subscreen(enum inq_fe_screen screen)
{
    return screen >= INQ_FE_OPTIONS_VIDEO && screen <= INQ_FE_OPTIONS_CONTROLS;
}

static void keep_option_row_visible(struct inq_frontend *fe, int32_t visible_rows)
{
    if (fe->opt_selected < fe->opt_scroll)
        fe->opt_scroll = fe->opt_selected;
    else if (fe->opt_selected >= fe->opt_scroll + visible_rows)
        fe->opt_scroll = fe->opt_selected - visible_rows + 1;
}

static void reset_options_draft(struct inq_frontend *fe, enum inq_fe_screen screen)
{
    fe->opt_draft = fe->options;
    fe->opt_selected = 0;
    fe->opt_scroll = 0;
    if (screen == INQ_FE_OPTIONS_VIDEO) {
        int32_t resolutions = inq_fe_opt_video_row_count(fe) - FE_OPT_VIDEO_DISPLAY_ROWS - 1;
        for (int32_t row = 0; row < resolutions; ++row) {
            uint32_t width = 0, height = 0;
            if (inq_fe_opt_video_row_value(fe, row, &width, &height, NULL) &&
                width == fe->options.width && height == fe->options.height) {
                fe->opt_selected = row;
                break;
            }
        }
        keep_option_row_visible(fe, FE_OPT_VIDEO_VISIBLE);
    }
}

static bool fe_load_lgfx(struct inq_vfs *vfs, const char *path, struct inq_lgfx *gfx)
{
    uint8_t *raw = NULL;
    size_t len;
    bool ok = inq_vfs_read_alloc(vfs, path, &raw, &len) == INQ_VFS_OK &&
              inq_lgfx_parse(raw, len, gfx) == INQ_FMT_OK;
    free(raw);
    return ok;
}

static bool fe_load_font(struct inq_vfs *vfs, const char *path, struct inq_bfi_font *font)
{
    uint8_t *raw = NULL;
    size_t len;
    bool ok = inq_vfs_read_alloc(vfs, path, &raw, &len) == INQ_VFS_OK &&
              inq_bfi_parse(raw, len, font) == INQ_FMT_OK;
    free(raw);
    return ok;
}

struct fe_class_name_scan {
    struct inq_frontend *fe;
    bool in_chtype;
    char *field;
    char id[64], visname[64];
};

static bool fe_class_name_tag_is(const struct inq_xml_tok *tok, const char *name)
{
    return tok->name_len == strlen(name) && memcmp(tok->name, name, tok->name_len) == 0;
}

static void fe_copy_class_name(char *dst, size_t cap, const char *text, size_t len)
{
    const char spaces[] = " \t\n\r\f\v";
    while (len && strchr(spaces, *text)) {
        ++text;
        --len;
    }
    while (len && strchr(spaces, text[len - 1u]))
        --len;
    if (len >= cap) {
        len = cap - 1u;
        while (len && ((unsigned char)text[len] & 0xc0u) == 0x80u)
            --len;
    }
    memcpy(dst, text, len);
    dst[len] = '\0';
}

static bool fe_scan_default_class_name(const struct inq_xml_tok *tok, void *user)
{
    static const char *const ids[INQ_CLASS_COUNT] = {
        [INQ_CLASS_PALADIN] = "player_paladin",
        [INQ_CLASS_PRIEST] = "player_knez",
        [INQ_CLASS_THIEF] = "player_zlodej"
    };
    struct fe_class_name_scan *scan = user;
    if (tok->kind == INQ_XML_TOK_TEXT) {
        if (scan->field)
            fe_copy_class_name(scan->field, sizeof scan->visname, tok->text, tok->text_len);
    } else if (fe_class_name_tag_is(tok, "chtype")) {
        if (tok->kind == INQ_XML_TOK_CLOSE && scan->in_chtype && scan->visname[0]) {
            for (size_t i = 0; i < INQ_CLASS_COUNT; ++i) {
                if (strcmp(scan->id, ids[i]) == 0) {
                    memcpy(scan->fe->default_class_names[i], scan->visname, sizeof scan->visname);
                    break;
                }
            }
        }
        scan->in_chtype = tok->kind == INQ_XML_TOK_OPEN;
        scan->field = NULL;
        scan->id[0] = scan->visname[0] = '\0';
    } else if (scan->in_chtype) {
        scan->field = NULL;
        if (tok->kind == INQ_XML_TOK_OPEN) {
            if (fe_class_name_tag_is(tok, "name"))
                scan->field = scan->id;
            else if (fe_class_name_tag_is(tok, "visname"))
                scan->field = scan->visname;
        }
    }
    return true;
}

static void fe_load_default_class_names(struct inq_frontend *fe)
{
    uint8_t *raw = NULL;
    char *utf8 = NULL;
    size_t len, utf8_len;
    if (inq_vfs_read_alloc(fe->vfs, "local/chtdesc.txt", &raw, &len) == INQ_VFS_OK &&
        inq_textxml_to_utf8_lang(raw, len, fe->lang, &utf8, &utf8_len) == INQ_FMT_OK) {
        struct fe_class_name_scan scan = {.fe = fe};
        inq_textxml_scan(utf8, utf8_len, fe_scan_default_class_name, &scan);
    }
    free(utf8);
    free(raw);
}

const char *inq_fe_ui_text(const struct inq_frontend *fe, const char *id,
                           const char *fallback)
{
    return fe->has_ui_strings ? inq_ui_strings_get(&fe->ui_strings, id, fallback) : fallback;
}

const char *inq_fe_class_label(const struct inq_frontend *fe, enum inq_player_class cls)
{
    const char *fallback = inq_player_class_name(cls);
    switch (cls) {
    case INQ_CLASS_PALADIN:
        return inq_fe_ui_text(fe, "PlayerType_Paladin", fallback);
    case INQ_CLASS_PRIEST:
        return inq_fe_ui_text(fe, "PlayerType_Priest", fallback);
    case INQ_CLASS_THIEF:
        return inq_fe_ui_text(fe, "PlayerType_Rogue", fallback);
    default:
        return fallback;
    }
}

static void fe_push_sfx(struct inq_frontend *fe, enum inq_fe_sfx sfx)
{
    const size_t cap = sizeof fe->sfx_q / sizeof fe->sfx_q[0];
    if (sfx != INQ_FE_SFX_NONE && fe->sfx_count < cap) {
        fe->sfx_q[(fe->sfx_head + fe->sfx_count) % cap] = sfx;
        ++fe->sfx_count;
    }
}

int32_t inq_fe_clamp_i32(int64_t value, int32_t lo, int32_t hi)
{
    return value < lo ? lo : value > hi ? hi : (int32_t)value;
}

struct inq_rect_i32 inq_fe_calc_menu_fit(uint32_t vw, uint32_t vh)
{
    struct inq_rect_i32 fit = {0};
    inq_render_calc_aspect_fit(1024u, 768u, vw ? vw : 800u, vh ? vh : 600u, &fit);
    return fit;
}

struct inq_rect_i32 inq_fe_scale_rect(struct inq_rect_i32 fit, const int32_t box[4])
{
    int64_t left = (int64_t)box[0] * fit.w / 1024;
    int64_t top = (int64_t)box[1] * fit.h / 768;
    int64_t right = ((int64_t)box[0] + box[2]) * fit.w / 1024;
    int64_t bottom = ((int64_t)box[1] + box[3]) * fit.h / 768;
    if (box[2] > 0 && right <= left)
        right = left + 1;
    if (box[3] > 0 && bottom <= top)
        bottom = top + 1;
    return (struct inq_rect_i32){
        inq_fe_clamp_i32(fit.x + left, INT32_MIN, INT32_MAX),
        inq_fe_clamp_i32(fit.y + top, INT32_MIN, INT32_MAX),
        (uint32_t)inq_fe_clamp_i32(right - left, 0, INT32_MAX),
        (uint32_t)inq_fe_clamp_i32(bottom - top, 0, INT32_MAX)
    };
}

bool inq_fe_rect_contains(struct inq_rect_i32 r, int32_t x, int32_t y)
{
    return x >= r.x && y >= r.y &&
           (int64_t)x - r.x < r.w && (int64_t)y - r.y < r.h;
}

const struct inq_ani *inq_fe_find_widget_anim(const struct inq_lgfx *gfx, const char *name)
{
    for (size_t i = 0; i < gfx->widget_count; ++i) {
        const struct inq_lgfx_widget *widget = &gfx->widgets[i];
        if (strcmp(widget->name, name) == 0 && widget->primary_anim_idx >= 0 &&
            (size_t)widget->primary_anim_idx < gfx->anim_count)
            return &gfx->anims[widget->primary_anim_idx];
    }
    return NULL;
}

static unsigned char ascii_lower(unsigned char c)
{
    return c >= 'A' && c <= 'Z' ? (unsigned char)(c + ('a' - 'A')) : c;
}

static const char *strstr_ci(const char *hay, const char *needle)
{
    do {
        const char *h = hay;
        const char *n = needle;
        while (*h && *n && ascii_lower((unsigned char)*h) == ascii_lower((unsigned char)*n)) {
            ++h;
            ++n;
        }
        if (!*n)
            return hay;
    } while (*hay++);
    return NULL;
}

const struct inq_ani_frame *inq_fe_pick_button_frame(const struct inq_ani *ani,
                                                    enum fe_button_state state, bool *out_exact)
{
    if (out_exact)
        *out_exact = false;
    if (!ani || !ani->frame_count)
        return NULL;
    const char *tag = state == FE_BUTTON_UNUSE ? "unuse" :
                      state == FE_BUTTON_LOCK ? "lock" : "normal";
    const struct inq_ani_frame *normal = &ani->frames[0];
    for (size_t i = 0; i < ani->frame_count; ++i) {
        const struct inq_ani_frame *frame = &ani->frames[i];
        if (strstr_ci(frame->path, tag)) {
            if (out_exact)
                *out_exact = true;
            return frame;
        }
        if (strstr_ci(frame->path, "normal"))
            normal = frame;
    }
    return normal;
}

struct fe_widget_rect {
    const char *name;
    int32_t box[4];
};

static struct inq_rect_i32 widget_or_fallback_rect(const struct inq_lgfx *gfx,
                                                   bool has_gfx, const char *widget_name,
                                                   const int32_t fallback_box[4],
                                                   int32_t off_x, int32_t off_y,
                                                   struct inq_rect_i32 fit)
{
    const struct inq_ani *ani = has_gfx && widget_name
        ? inq_fe_find_widget_anim(gfx, widget_name) : NULL;
    const int32_t *box = ani && ani->box[2] > 0 && ani->box[3] > 0
        ? ani->box : fallback_box;
    int32_t positioned[4] = {
        inq_fe_clamp_i32((int64_t)box[0] + off_x, INT32_MIN, INT32_MAX),
        inq_fe_clamp_i32((int64_t)box[1] + off_y, INT32_MIN, INT32_MAX),
        box[2], box[3]
    };
    return inq_fe_scale_rect(fit, positioned);
}

const char *const inq_fe_slot_ctrl_names[2][4] = {
    {"menu-loadgame-load_btr", "menu-loadgame-delete_btr",
     "menu-loadgame_btnup_sb", "menu-loadgame_btndn_sb"},
    {"menu-savegame-save_btr", "menu-savegame-delete_btr",
     "menu-savegame_btnup_sb", "menu-savegame_btndn_sb"}
};

struct inq_rect_i32 inq_fe_slot_ctrl_rect(const struct inq_frontend *fe, int32_t ctrl,
                                         struct inq_rect_i32 fit)
{
    static const int32_t boxes[4][4] = {
        {528, 698, 167, 39}, {708, 698, 166, 39}, {977, 114, 40, 40}, {977, 608, 39, 39}
    };
    if (ctrl < 0 || ctrl >= 4)
        return (struct inq_rect_i32){0};
    bool save = fe->screen == INQ_FE_SAVE_GAME;
    return widget_or_fallback_rect(save ? &fe->gfx_save : &fe->gfx_load,
                                   save ? fe->has_gfx_save : fe->has_gfx_load,
                                   inq_fe_slot_ctrl_names[save][ctrl], boxes[ctrl], 0, 0, fit);
}

struct inq_rect_i32 inq_fe_slot_row_rect(const struct inq_frontend *fe, int32_t vis_row,
                                        struct inq_rect_i32 fit)
{
    (void)fe;
    if (vis_row < 0 || vis_row >= FE_SLOT_VISIBLE_ROWS)
        return (struct inq_rect_i32){0};
    const int32_t box[4] = {430, 98 + vis_row * 86, 536, 82};
    return inq_fe_scale_rect(fit, box);
}

int32_t inq_fe_slot_row_count(const struct inq_frontend *fe)
{
    return (int32_t)fe->slot_count + (fe->screen == INQ_FE_SAVE_GAME);
}

int32_t inq_fe_slot_max_scroll(const struct inq_frontend *fe)
{
    int32_t rows = inq_fe_slot_row_count(fe);
    return rows > FE_SLOT_VISIBLE_ROWS ? rows - FE_SLOT_VISIBLE_ROWS : 0;
}

static bool slot_selected_visible(const struct inq_frontend *fe)
{
    return fe->slot_selected >= fe->slot_scroll &&
           fe->slot_selected < fe->slot_scroll + FE_SLOT_VISIBLE_ROWS;
}

bool inq_fe_slot_ctrl_enabled(const struct inq_frontend *fe, int32_t ctrl)
{
    switch (ctrl) {
    case 0:
        if (fe->slot_actions_disabled)
            return false;
        return slot_selected_visible(fe) && fe->slot_selected >= 0 &&
               fe->slot_selected < inq_fe_slot_row_count(fe);
    case 1:
        if (fe->slot_actions_disabled)
            return false;
        return slot_selected_visible(fe) &&
               fe->slot_selected >= (fe->screen == INQ_FE_SAVE_GAME) &&
               fe->slot_selected < inq_fe_slot_row_count(fe);
    case 2:
        return fe->slot_scroll > 0;
    case 3:
        return fe->slot_scroll < inq_fe_slot_max_scroll(fe);
    default:
        return false;
    }
}

struct inq_rect_i32 inq_fe_main_btn_rect(const struct inq_frontend *fe, int32_t idx,
                                        struct inq_rect_i32 fit)
{
    static const struct fe_widget_rect buttons[] = {
        {"menu-newgame_btn", {53, 67, 240, 40}},
        {"menu-resumegame_btr", {39, 158, 230, 40}},
        {"menu-savegame_btn", {29, 206, 230, 40}},
        {"menu-loadgame_btn", {21, 255, 225, 40}},
        {"menu-options_btn", {51, 342, 231, 41}},
        {"menu-credits_btn", {76, 390, 231, 41}},
        {"menu-exit_btr", {0, 715, 184, 40}}
    };
    if ((size_t)idx >= sizeof buttons / sizeof buttons[0])
        return (struct inq_rect_i32){0};
    return widget_or_fallback_rect(&fe->gfx_main, fe->has_gfx_main, buttons[idx].name,
                                   buttons[idx].box, 0, 0, fit);
}

struct inq_rect_i32 inq_fe_diff_btn_rect(const struct inq_frontend *fe, int32_t idx,
                                        struct inq_rect_i32 fit)
{
    static const struct fe_widget_rect buttons[] = {
        {"menu-newgame-difficulty-easy_btr", {607, 250, 180, 40}},
        {"menu-newgame-difficulty-medium_btr", {607, 322, 180, 40}},
        {"menu-newgame-difficulty-hard_btr", {607, 395, 180, 40}}
    };
    if ((size_t)idx >= sizeof buttons / sizeof buttons[0])
        return (struct inq_rect_i32){0};
    return widget_or_fallback_rect(&fe->gfx_diff, fe->has_gfx_diff, buttons[idx].name,
                                   buttons[idx].box, 0, 0, fit);
}

struct inq_rect_i32 inq_fe_diff_eternal_rect(const struct inq_frontend *fe, int32_t ctrl,
                                             struct inq_rect_i32 fit)
{
    (void)fe;
    if (ctrl < 0 || ctrl >= 5) return (struct inq_rect_i32){0};
    return inq_fe_scale_rect(fit, (const int32_t[4]){480, 480 + ctrl * 40, 440, 36});
}

struct inq_rect_i32 inq_fe_credits_arrow_rect(const struct inq_frontend *fe, int32_t idx,
                                             struct inq_rect_i32 fit)
{
    static const struct fe_widget_rect arrows[] = {
        {"menu-credits_btnup_sb", {977, 114, 40, 40}},
        {"menu-credits_btndn_sb", {977, 608, 39, 39}}
    };
    if ((size_t)idx >= sizeof arrows / sizeof arrows[0])
        return (struct inq_rect_i32){0};
    return widget_or_fallback_rect(&fe->gfx_credits, fe->has_gfx_credits, arrows[idx].name,
                                   arrows[idx].box, 0, 0, fit);
}

struct inq_rect_i32 inq_fe_select_btn_rect(const struct inq_frontend *fe, int32_t idx,
                                          struct inq_rect_i32 fit)
{
    static const struct fe_widget_rect buttons[] = {
        {"newgame-selectplayer-paladin_btr", {292, 716, 166, 40}},
        {"newgame-selectplayer-priest_btr", {467, 717, 169, 39}},
        {"newgame-selectplayer-thief_btr", {647, 717, 166, 39}},
        {"newgame-selectplayer-back_btr", {1, 716, 144, 38}}
    };
    if ((size_t)idx >= sizeof buttons / sizeof buttons[0])
        return (struct inq_rect_i32){0};
    return widget_or_fallback_rect(&fe->gfx_select, fe->has_gfx_select, buttons[idx].name,
                                   buttons[idx].box, 0, 0, fit);
}

const char *const inq_fe_select_figure_names[INQ_CLASS_COUNT][2] = {
    {"paladin-loiter", "paladin-intro"},
    {"priest-loiter", "priest-intro"},
    {"thief-loiter", "thief-intro"}
};

int32_t inq_fe_select_active_cls(const struct inq_frontend *fe)
{
    return (unsigned)fe->focus_index < INQ_CLASS_COUNT ? fe->focus_index : -1;
}

static void reset_select_animation(struct inq_frontend *fe)
{
    fe->select_loiter_start_ns = 0u;
    fe->select_intro_start_ns = 0u;
    fe->select_preview_class = -1;
    fe->select_intro_playing = false;
    memset(fe->select_frames, 0, sizeof fe->select_frames);
}

static uint64_t select_frame_duration(const struct inq_ani_frame *frame)
{
    return UINT64_C(1000000) * (frame->delay_ms ? frame->delay_ms : 1u);
}

/* A finished intro hands the figure back to its looping idle animation. */
static bool sample_select_animation(const struct inq_ani *ani, bool loop,
                                    uint64_t start_ns, uint64_t now_ns,
                                    size_t *frame, uint64_t *next_ns)
{
    *frame = 0u;
    if (!ani || !ani->enabled || !ani->frame_count)
        return false;
    if (loop && ani->frame_count == 1u)
        return true;

    uint64_t duration = 0u;
    for (size_t i = 0; i < ani->frame_count; ++i)
        duration += select_frame_duration(&ani->frames[i]);
    uint64_t elapsed = now_ns >= start_ns ? now_ns - start_ns : 0u;
    if (elapsed >= duration && !loop)
        return false;
    elapsed %= duration;

    uint64_t frame_ns = select_frame_duration(&ani->frames[*frame]);
    while (elapsed >= frame_ns) {
        elapsed -= frame_ns;
        frame_ns = select_frame_duration(&ani->frames[++*frame]);
    }
    uint64_t deadline;
    if (inq_add_u64(now_ns, frame_ns - elapsed, &deadline) && deadline < *next_ns)
        *next_ns = deadline;
    return true;
}

uint64_t inq_frontend_advance_animations(struct inq_frontend *fe, uint64_t now_ns)
{
    uint64_t next_ns = UINT64_MAX;
    if (!fe || fe->screen != INQ_FE_SELECT_PLAYER || !fe->has_gfx_select)
        return next_ns;
    if (fe->select_loiter_start_ns == 0u)
        fe->select_loiter_start_ns = now_ns;
    int32_t active = inq_fe_select_active_cls(fe);
    if (active != fe->select_preview_class) {
        fe->select_preview_class = active;
        fe->select_intro_start_ns = now_ns;
    }
    fe->select_intro_playing = false;
    for (int32_t cls = 0; cls < INQ_CLASS_COUNT; ++cls) {
        const char *const *names = inq_fe_select_figure_names[cls];
        size_t *frame = &fe->select_frames[cls];
        if (cls == active && sample_select_animation(
                inq_fe_find_widget_anim(&fe->gfx_select, names[1]), false,
                fe->select_intro_start_ns, now_ns, frame, &next_ns)) {
            fe->select_intro_playing = true;
        } else {
            (void)sample_select_animation(
                inq_fe_find_widget_anim(&fe->gfx_select, names[0]), true,
                fe->select_loiter_start_ns, now_ns, frame, &next_ns);
        }
    }
    return next_ns;
}

static struct inq_rect_i32 fe_select_figure_loiter_rect(const struct inq_frontend *fe,
                                                       int32_t cls_idx, struct inq_rect_i32 fit)
{
    static const int32_t boxes[][4] = {
        {291, 476, 145, 233}, {497, 486, 109, 224}, {699, 488, 106, 218}
    };
    if ((size_t)cls_idx >= sizeof boxes / sizeof boxes[0])
        return (struct inq_rect_i32){0};
    return widget_or_fallback_rect(&fe->gfx_select, fe->has_gfx_select,
        inq_fe_select_figure_names[cls_idx][0], boxes[cls_idx], 0, 0, fit);
}

struct inq_rect_i32 inq_fe_select_figure_rect(const struct inq_frontend *fe, int32_t cls_idx,
                                             struct inq_rect_i32 fit)
{
    if ((size_t)cls_idx >= sizeof inq_fe_select_figure_names / sizeof inq_fe_select_figure_names[0])
        return (struct inq_rect_i32){0};
    if (fe->has_gfx_select && cls_idx == inq_fe_select_active_cls(fe)) {
        const struct inq_ani *ani =
            inq_fe_find_widget_anim(&fe->gfx_select, inq_fe_select_figure_names[cls_idx][1]);
        if (ani && ani->enabled && ani->frame_count > 0 && ani->box[2] > 0 && ani->box[3] > 0)
            return inq_fe_scale_rect(fit, ani->box);
    }
    return fe_select_figure_loiter_rect(fe, cls_idx, fit);
}

struct inq_rect_i32 inq_fe_attrib_ctrl_rect(const struct inq_frontend *fe, int32_t ctrl,
                                           struct inq_rect_i32 fit)
{
    static const struct fe_widget_rect controls[] = {
        {"newgame-attribs-up-strength_btr", {272, 211, 16, 21}},
        {"newgame-attribs-up-dex_btr", {272, 245, 16, 21}},
        {"newgame-attribs-up-int_btr", {272, 280, 16, 21}},
        {"newgame-attribs-up-const_btr", {272, 315, 16, 21}},
        {"newgame-attribs-up-speed_btr", {272, 351, 16, 21}},
        {"newgame-attribs-down-strength_btr", {290, 213, 16, 19}},
        {"newgame-attribs-down-dex_btr", {290, 247, 16, 19}},
        {"newgame-attribs-down-int_btr", {290, 281, 16, 19}},
        {"newgame-attribs-down-const_btr", {290, 317, 16, 19}},
        {"newgame-attribs-down-speed_btr", {290, 353, 16, 19}},
        {"newgame-attribs-prevportrait_btr", {696, 537, 35, 35}},
        {"newgame-attribs-nextportrait_btr", {859, 537, 35, 35}},
        {"newgame-attribs-startgame_btr", {674, 608, 248, 39}},
        {"newgame-attribs-mainmenu_btr", {673, 666, 249, 39}},
        {"newgame-attribs-whitemagic1_bt2", {103, 485, 16, 21}},
        {"newgame-attribs-whitemagic2_bt2", {103, 519, 16, 21}},
        {"newgame-attribs-whitemagic3_bt2", {103, 551, 16, 21}},
        {"newgame-attribs-blackmagic1_bt2", {103, 586, 16, 21}},
        {"newgame-attribs-blackmagic2_bt2", {103, 621, 16, 21}},
        {"newgame-attribs-blackmagic3_bt2", {103, 656, 16, 21}}
    };
    if ((size_t)ctrl >= sizeof controls / sizeof controls[0])
        return (struct inq_rect_i32){0};
    return widget_or_fallback_rect(&fe->gfx_attrib, fe->has_gfx_attrib, controls[ctrl].name,
                                   controls[ctrl].box, 0, 0, fit);
}

struct inq_rect_i32 inq_fe_confirm_btn_rect(const struct inq_frontend *fe, int32_t idx,
                                           struct inq_rect_i32 fit)
{
    static const struct fe_widget_rect buttons[] = {
        {"menu-questionbox-yes_btr", {95, 213, 123, 39}},
        {"menu-questionbox-no_btr", {332, 217, 122, 39}}
    };
    if ((size_t)idx >= sizeof buttons / sizeof buttons[0])
        return (struct inq_rect_i32){0};
    return widget_or_fallback_rect(&fe->gfx_qbox, fe->has_gfx_qbox, buttons[idx].name,
                                   buttons[idx].box, 237, 225, fit);
}

static void fe_sync_name_state(struct inq_frontend *fe)
{
    if (!fe->ime_preedit[0] && strcmp(fe->status_msg, FE_IME_START_MSG) == 0)
        fe->status_msg[0] = '\0';

    if (fe->name_edit_len >= sizeof fe->draft.player_name) {
        fe->draft.player_name[0] = '\0';
        inq_frontend_set_status(fe, FE_NAME_TOO_LONG_MSG);
    } else if (fe->name_edit_len > 0u &&
               !inq_world_valid_player_name(fe->name_edit, sizeof fe->draft.player_name)) {
        fe->draft.player_name[0] = '\0';
        inq_frontend_set_status(fe, FE_NAME_INVALID_MSG);
    } else {
        memcpy(fe->draft.player_name, fe->name_edit, fe->name_edit_len + 1u);
        if (strcmp(fe->status_msg, FE_NAME_TOO_LONG_MSG) == 0 ||
            strcmp(fe->status_msg, FE_NAME_INVALID_MSG) == 0)
            fe->status_msg[0] = '\0';
    }
}

static bool fe_name_edit_set(struct inq_frontend *fe, const char *text)
{
    if (!text)
        text = "";
    size_t len = 0u;
    while (len < sizeof fe->name_edit - 1u && text[len])
        ++len;
    memmove(fe->name_edit, text, len);
    fe->name_edit[len] = '\0';
    fe->name_edit_len = len;
    fe->name_edit_overflow = false;
    fe_sync_name_state(fe);
    return true;
}

static void fe_reset_draft_for_class(struct inq_frontend *fe, enum inq_player_class cls)
{
    struct inq_fe_new_game *d = &fe->draft;
    d->player_class = cls;
    d->portrait_index = 0;
    const char *name = (unsigned)cls < INQ_CLASS_COUNT ? fe->default_class_names[cls] : "";
    if (!name[0] || !inq_world_valid_player_name(name, sizeof d->player_name))
        name = inq_fe_class_label(fe, cls);
    if (!name[0] || !inq_world_valid_player_name(name, sizeof d->player_name))
        name = inq_player_class_name(cls);
    (void)fe_name_edit_set(fe, name);
    inq_world_combat_default_stats(cls, &d->str, &d->dex, &d->con, &d->intel, &d->speed);
    fe->points_left = FE_ATTRIB_POINTS_INIT;
    d->magic_school_mask = 0u;
    fe->white_magic_left = cls == INQ_CLASS_PALADIN || cls == INQ_CLASS_PRIEST ? 2 : 1;
    fe->black_magic_left = cls == INQ_CLASS_PALADIN ? 0 : 1;
}

static void fe_distribute_points(struct inq_fe_new_game *d, int32_t *points_left)
{
    if (*points_left <= 0)
        return;
    int32_t *stats[] = {&d->str, &d->dex, &d->intel, &d->con, &d->speed};
    while (*points_left > 0) {
        bool added = false;
        for (size_t i = 0; i < sizeof stats / sizeof stats[0] && *points_left > 0; ++i) {
            if (*stats[i] < 99) {
                ++*stats[i];
                --*points_left;
                added = true;
            }
        }
        if (!added)
            break;
    }
}

static void fe_distribute_magic_books(struct inq_fe_new_game *d,
                                      int32_t *white_left, int32_t *black_left)
{
    for (uint8_t i = 0u; i < 3u && *white_left > 0; ++i) {
        uint8_t s = d->player_class == INQ_CLASS_PALADIN ? (uint8_t)((i + 1u) % 3u) : i;
        uint8_t bit = (uint8_t)(1u << s);
        if ((d->magic_school_mask & bit) == 0u) {
            d->magic_school_mask |= bit;
            --*white_left;
        }
    }
    for (uint8_t s = 3u; s < 6u && *black_left > 0; ++s) {
        uint8_t bit = (uint8_t)(1u << s);
        if ((d->magic_school_mask & bit) == 0u) {
            d->magic_school_mask |= bit;
            --*black_left;
        }
    }
}

static void fe_utf8_encode_cp(char *buf, uint32_t cp, size_t n)
{
    static const unsigned char prefix[] = {0, 0, 0xc0, 0xe0, 0xf0};
    unsigned char *dst = (unsigned char *)buf;
    dst[n] = 0;
    for (size_t i = n - 1; i > 0; --i) {
        dst[i] = (unsigned char)(0x80u | (cp & 0x3fu));
        cp >>= 6;
    }
    dst[0] = (unsigned char)(prefix[n] | cp);
}

static size_t fe_utf8_pop_cp(char *buf, size_t len)
{
    do {
        --len;
    } while (len && ((unsigned char)buf[len] & 0xc0u) == 0x80u);
    buf[len] = '\0';
    return len;
}

static bool fe_name_edit_append_cp(struct inq_frontend *fe, uint32_t cp)
{
    if (cp < 0x20u || (cp >= 0x7fu && cp <= 0x9fu) ||
        (cp >= 0xd800u && cp <= 0xdfffu) || cp > 0x10ffffu)
        return false;
    size_t n = cp < 0x80u ? 1u : cp < 0x800u ? 2u : cp < 0x10000u ? 3u : 4u;
    if (fe->name_edit_overflow || fe->name_edit_len + n >= sizeof fe->name_edit) {
        fe->name_edit_overflow = true;
        inq_frontend_set_status(fe, FE_NAME_TOO_LONG_MSG);
        return false;
    }
    fe_utf8_encode_cp(fe->name_edit + fe->name_edit_len, cp, n);
    fe->name_edit_len += n;
    fe_sync_name_state(fe);
    return true;
}

static void fe_name_edit_pop_cp(struct inq_frontend *fe)
{
    fe->name_edit_overflow = false;
    if (fe->name_edit_len == 0u)
        return;
    fe->name_edit_len = fe_utf8_pop_cp(fe->name_edit, fe->name_edit_len);
    fe_sync_name_state(fe);
}

struct inq_frontend *inq_frontend_create(const char *gamedata_dir)
{
    return inq_frontend_create_lang(gamedata_dir, INQ_LANG_EN);
}

struct inq_frontend *inq_frontend_create_lang(const char *gamedata_dir, enum inq_lang lang)
{
    if (gamedata_dir && !*gamedata_dir)
        return NULL;
    if ((unsigned int)lang > INQ_LANG_ES)
        return NULL;
    struct inq_frontend *fe = calloc(1, sizeof *fe);
    if (!fe)
        return NULL;
    fe->lang = lang;
    fe->slots_hash = inq_world_save_slots_hash(NULL, 0u);
    inq_frontend_close(fe);
    fe->draft.difficulty = 1;
    inq_fe_options_defaults(&fe->options);
    fe->opt_draft = fe->options;
    if (!gamedata_dir) {
        fe_reset_draft_for_class(fe, INQ_CLASS_PALADIN);
        return fe;
    }

    struct inq_vfs_mount_opts mo;
    inq_vfs_mount_opts_default(&mo);
    mo.class_mask = INQ_VFS_CLASS_NONE;
    mo.act_mask = INQ_VFS_ACT_NONE;
    mo.include_audio = false;
    mo.include_video = false;
    fe->vfs = inq_vfs_create();
    if (!fe->vfs || inq_vfs_mount_gamedata(fe->vfs, gamedata_dir, &mo) != INQ_VFS_OK)
        goto fail;
    fe->img_cache = inq_img_cache_create(16u * 1024u * 1024u, 512u);
    if (!fe->img_cache)
        goto fail;

    uint8_t *raw = NULL;
    size_t len;
    if (inq_vfs_read_alloc(fe->vfs, "local/texts.txt", &raw, &len) == INQ_VFS_OK)
        fe->has_ui_strings = inq_ui_strings_parse_lang(raw, len, fe->lang, &fe->ui_strings);
    free(raw);
    fe_load_default_class_names(fe);
    fe_reset_draft_for_class(fe, INQ_CLASS_PALADIN);
    fe->has_font_main = fe_load_font(fe->vfs, "local/fnt/nosferatu.bfi", &fe->font_main);
    fe->has_font_small = fe_load_font(fe->vfs, "local/fnt/nosferatus.bfi", &fe->font_small);
    fe->has_gfx_main = fe_load_lgfx(fe->vfs, "graphics/ui/menu/main_menu.gfx", &fe->gfx_main);
    fe->has_gfx_table = fe_load_lgfx(fe->vfs, "graphics/ui/menu/main_table.gfx", &fe->gfx_table);
    fe->has_gfx_diff = fe_load_lgfx(fe->vfs, "graphics/ui/menu/difficulty.gfx", &fe->gfx_diff);
    fe->has_gfx_select = fe_load_lgfx(fe->vfs, "graphics/ui/menu/select_player.gfx", &fe->gfx_select);
    fe->has_gfx_attrib = fe_load_lgfx(fe->vfs, "graphics/ui/menu/attrib.gfx", &fe->gfx_attrib);
    fe->has_gfx_credits = fe_load_lgfx(fe->vfs, "graphics/ui/menu/credits.gfx", &fe->gfx_credits);
    fe->has_gfx_qbox = fe_load_lgfx(fe->vfs, "graphics/ui/menu/question_box.gfx", &fe->gfx_qbox);
    fe->has_gfx_load = fe_load_lgfx(fe->vfs, "graphics/ui/menu/load_game.gfx", &fe->gfx_load);
    fe->has_gfx_save = fe_load_lgfx(fe->vfs, "graphics/ui/menu/save_game.gfx", &fe->gfx_save);
    fe->has_gfx_slotbox =
        fe_load_lgfx(fe->vfs, "graphics/ui/menu/load_save_floatbox.gfx", &fe->gfx_slotbox);
    fe->has_gfx_options =
        fe_load_lgfx(fe->vfs, "graphics/ui/menu/options.gfx", &fe->gfx_options);
    fe->has_gfx_opt_video =
        fe_load_lgfx(fe->vfs, "graphics/ui/menu/options_video.gfx", &fe->gfx_opt_video);
    fe->has_gfx_opt_video_row =
        fe_load_lgfx(fe->vfs, "graphics/ui/menu/options_video_float.gfx", &fe->gfx_opt_video_row);
    fe->has_gfx_opt_audio =
        fe_load_lgfx(fe->vfs, "graphics/ui/menu/options_audio.gfx", &fe->gfx_opt_audio);
    fe->has_gfx_opt_audio_bar =
        fe_load_lgfx(fe->vfs, "graphics/ui/menu/options_audio_bar.gfx", &fe->gfx_opt_audio_bar);
    fe->has_gfx_opt_controls =
        fe_load_lgfx(fe->vfs, "graphics/ui/menu/options_controls.gfx", &fe->gfx_opt_controls);
    fe->has_gfx_opt_controls_row =
        fe_load_lgfx(fe->vfs, "graphics/ui/menu/options_controls_float.gfx", &fe->gfx_opt_controls_row);
    fe->has_assets = true;
    return fe;

fail:
    inq_frontend_destroy(fe);
    return NULL;
}

void inq_frontend_destroy(struct inq_frontend *fe)
{
    if (!fe)
        return;
    inq_lgfx_free(&fe->gfx_main);
    inq_lgfx_free(&fe->gfx_table);
    inq_lgfx_free(&fe->gfx_diff);
    inq_lgfx_free(&fe->gfx_select);
    inq_lgfx_free(&fe->gfx_attrib);
    inq_lgfx_free(&fe->gfx_credits);
    inq_lgfx_free(&fe->gfx_qbox);
    inq_lgfx_free(&fe->gfx_load);
    inq_lgfx_free(&fe->gfx_save);
    inq_lgfx_free(&fe->gfx_slotbox);
    inq_lgfx_free(&fe->gfx_options);
    inq_lgfx_free(&fe->gfx_opt_video);
    inq_lgfx_free(&fe->gfx_opt_video_row);
    inq_lgfx_free(&fe->gfx_opt_audio);
    inq_lgfx_free(&fe->gfx_opt_audio_bar);
    inq_lgfx_free(&fe->gfx_opt_controls);
    inq_lgfx_free(&fe->gfx_opt_controls_row);
    inq_bfi_free(&fe->font_main);
    inq_bfi_free(&fe->font_small);
    inq_ui_strings_free(&fe->ui_strings);
    inq_img_cache_destroy(fe->img_cache);
    inq_vfs_destroy(fe->vfs);
    free(fe->owned_slots);
    fe->owned_slots = NULL;
    fe->slots = NULL;
    fe->slot_count = 0u;
    free(fe);
}

void inq_frontend_open(struct inq_frontend *fe, enum inq_fe_screen screen,
                       bool has_active_world)
{
    if (!fe)
        return;
    if (screen == INQ_FE_NONE && fe->img_cache)
        inq_img_cache_clear(fe->img_cache);
    fe->screen = screen;
    if (screen == INQ_FE_SELECT_PLAYER)
        reset_select_animation(fe);
    fe->has_active_world = has_active_world;
    if (!has_active_world || screen == INQ_FE_NONE)
        fe->has_in_memory_quicksave = false;
    fe->ime_preedit[0] = '\0';
    fe->draft_ready = false;
    if (screen == INQ_FE_DIFFICULTY) {
        fe->draft.eternal_enabled = false;
        fe->draft.eternal_tier = 0;
        fe->draft.eternal_players = 1;
        fe->draft.eternal_iron = false;
        fe->draft.eternal_seed = 0;
    }
    fe->status_msg[0] = '\0';
    if (screen == INQ_FE_ATTRIB)
        fe_sync_name_state(fe);
    fe->hover_index = -1;
    fe->credits_scroll = 0;
    fe->confirm_kind = FE_CONFIRM_NONE;
    fe->confirm_focus = 1;
    fe->confirm_hover = -1;
    fe->has_confirm_slot = false;
    fe->confirm_slot = (struct inq_fe_slot_action){0};
    fe->slot_scroll = 0;
    fe->slot_selected = screen == INQ_FE_LOAD_GAME && fe->slot_count == 0u ? -1 : 0;
    if (options_subscreen(screen))
        reset_options_draft(fe, screen);
    switch (screen) {
    case INQ_FE_MAIN:
        fe->focus_index = has_active_world ? 1 : 0;
        break;
    case INQ_FE_DIFFICULTY:
        fe->focus_index = 1;
        break;
    case INQ_FE_SELECT_PLAYER:
        fe->focus_index = (int32_t)fe->draft.player_class;
        break;
    default:
        fe->focus_index = 0;
        break;
    }
}

void inq_frontend_close(struct inq_frontend *fe)
{
    inq_frontend_open(fe, INQ_FE_NONE, false);
}

enum inq_fe_screen inq_frontend_screen(const struct inq_frontend *fe)
{
    return fe ? fe->screen : INQ_FE_NONE;
}

bool inq_frontend_is_open(const struct inq_frontend *fe)
{
    return inq_frontend_screen(fe) != INQ_FE_NONE;
}

bool inq_frontend_wants_text_input(const struct inq_frontend *fe)
{
    return fe && (fe->screen == INQ_FE_ATTRIB || fe->screen == INQ_FE_DIFFICULTY) &&
           fe->confirm_kind == FE_CONFIRM_NONE;
}

void inq_frontend_set_status(struct inq_frontend *fe, const char *msg)
{
    if (fe)
        snprintf(fe->status_msg, sizeof fe->status_msg, "%s", msg ? msg : "");
}

static const size_t audio_volume_offsets[FE_OPT_AUDIO_COUNT] = {
    offsetof(struct inq_fe_options, music_volume),
    offsetof(struct inq_fe_options, ambient_volume),
    offsetof(struct inq_fe_options, player_volume),
    offsetof(struct inq_fe_options, npc_volume),
    offsetof(struct inq_fe_options, other_volume),
    offsetof(struct inq_fe_options, ui_volume),
    offsetof(struct inq_fe_options, ambient_ogg_volume),
    offsetof(struct inq_fe_options, sfx_volume),
    offsetof(struct inq_fe_options, master_volume)
};

uint32_t inq_fe_opt_audio_row_volume(const struct inq_fe_options *opts, int32_t row)
{
    if (!opts || row < 0 || row >= FE_OPT_AUDIO_COUNT)
        return 0;
    return *(const uint32_t *)((const unsigned char *)opts + audio_volume_offsets[row]);
}

static uint32_t *audio_row_volume(struct inq_fe_options *opts, int32_t row)
{
    if (row < 0 || row >= FE_OPT_AUDIO_COUNT) return NULL;
    return (uint32_t *)((unsigned char *)opts + audio_volume_offsets[row]);
}

void inq_fe_options_defaults(struct inq_fe_options *out)
{
    if (out) {
        *out = (struct inq_fe_options){
            .width = 800, .height = 600, .fullscreen = true,
            .display_filter = INQ_FILTER_LINEAR, .crt_scanlines = false,
            .enhanced_gfx = true, .readable_dialogue = true, .brightness = 100u,
            .curved_screen = false, .stretch_fill = false, .borders = INQ_BORDERS_TOUCH,
            .camera_lookahead = false, .floating_combat_text = true,
            .combat_feedback_fx = true, .loot_labels = false, .corner_minimap = false,
            .master_volume = 80, .music_volume = 70, .sfx_volume = 80,
            .ambient_volume = 100u, .ambient_ogg_volume = 100u, .player_volume = 100u,
            .npc_volume = 100u, .other_volume = 100u, .ui_volume = 100u
        };
    }
}

static bool valid_video_size(uint32_t width, uint32_t height)
{
    return width >= 640 && width <= 7680 && height >= 480 && height <= 4320;
}

void inq_frontend_set_options(struct inq_frontend *fe, const struct inq_fe_options *opts)
{
    if (!fe || !opts)
        return;
    fe->options = *opts;
    if (!valid_video_size(fe->options.width, fe->options.height)) {
        fe->options.width = 800;
        fe->options.height = 600;
    }
    if ((unsigned int)fe->options.display_filter > INQ_FILTER_HD)
        fe->options.display_filter = INQ_FILTER_LINEAR;
    if ((unsigned int)fe->options.borders > INQ_BORDERS_OFF)
        fe->options.borders = INQ_BORDERS_TOUCH;
    if (fe->options.brightness < 50u || fe->options.brightness > 150u)
        fe->options.brightness = 100u;
    for (int32_t row = 0; row < FE_OPT_AUDIO_COUNT; ++row) {
        uint32_t *volume = audio_row_volume(&fe->options, row);
        if (*volume > 100)
            *volume = 100;
    }
    if (fe->screen == INQ_FE_OPTIONS_VIDEO)
        reset_options_draft(fe, fe->screen);
    else
        fe->opt_draft = fe->options;
}

void inq_frontend_get_options(const struct inq_frontend *fe, struct inq_fe_options *out)
{
    if (fe && out)
        *out = fe->options;
}

static void fe_reconcile_main_focus(struct inq_frontend *fe)
{
    if (fe->screen == INQ_FE_MAIN && !inq_fe_main_btn_enabled(fe, fe->focus_index))
        fe->focus_index = fe->has_active_world ? 1 : 0;
}

static void fe_reconcile_slot_focus(struct inq_frontend *fe)
{
    if ((fe->screen == INQ_FE_LOAD_GAME || fe->screen == INQ_FE_SAVE_GAME) &&
        fe->focus_index == 1 && !inq_fe_slot_ctrl_enabled(fe, 1))
        fe->focus_index = 0;
}

void inq_frontend_set_slot_mode(struct inq_frontend *fe, bool enabled)
{
    if (!fe)
        return;
    fe->slot_mode = enabled;
    fe->has_disk_save = enabled ? (fe->slot_count > 0u) : fe->legacy_has_disk_save;
    fe_reconcile_main_focus(fe);
}

void inq_frontend_set_slot_actions_disabled(struct inq_frontend *fe, bool disabled)
{
    if (!fe)
        return;
    fe->slot_actions_disabled = disabled;
    fe_reconcile_main_focus(fe);
    fe_reconcile_slot_focus(fe);
}

static bool fe_save_file_id_equal(const struct inq_save_file_id *a,
                                  const struct inq_save_file_id *b)
{
    return a->valid == b->valid && a->parent_dev == b->parent_dev &&
           a->parent_ino == b->parent_ino && a->dev == b->dev && a->ino == b->ino &&
           a->nlink == b->nlink && a->size == b->size && a->file_mode == b->file_mode &&
           a->uid == b->uid && a->mtime_sec == b->mtime_sec && a->mtime_nsec == b->mtime_nsec &&
           a->ctime_sec == b->ctime_sec && a->ctime_nsec == b->ctime_nsec &&
           a->content_hash == b->content_hash;
}

static bool fe_slot_strings_terminated(const struct inq_save_slot_entry *slot)
{
    return memchr(slot->filename, '\0', sizeof slot->filename) != NULL &&
           memchr(slot->meta.label, '\0', sizeof slot->meta.label) != NULL &&
           memchr(slot->meta.level_name, '\0', sizeof slot->meta.level_name) != NULL;
}

static void apply_save_slots(struct inq_frontend *fe,
                             const struct inq_save_slot_entry *next_slots,
                             size_t count, uint64_t next_hash,
                             struct inq_save_slot_entry *next_owned,
                             const struct inq_save_slot_cache *lookup_cache)
{
    bool saving = fe->screen == INQ_FE_SAVE_GAME;
    bool had_new_row = false, had_slot = false;
    char prev_filename[INQ_SAVE_SLOT_NAME_MAX] = {0};
    struct inq_save_file_id prev_id = {0};
    if ((saving || fe->screen == INQ_FE_LOAD_GAME) && fe->slot_selected >= 0) {
        int32_t prev_idx = fe->slot_selected - saving;
        if (saving && fe->slot_selected == 0) {
            had_new_row = true;
        } else if (prev_idx >= 0 && prev_idx < (int32_t)fe->slot_count) {
            had_slot = true;
            memcpy(prev_filename, fe->slots[prev_idx].filename, sizeof prev_filename);
            prev_id = fe->slots[prev_idx].id;
        }
    }

    free(fe->owned_slots);
    fe->owned_slots = next_owned;
    fe->slots = next_slots;
    fe->slot_count = count;
    fe->slots_hash = next_hash;
    if ((saving || fe->screen == INQ_FE_LOAD_GAME) && fe->hover_index >= 100)
        fe->hover_index = -1;
    if (fe->slot_mode)
        fe->has_disk_save = fe->slot_count > 0u;
    int32_t prev_selected = fe->slot_selected;
    bool was_visible = prev_selected >= fe->slot_scroll &&
                       prev_selected - fe->slot_scroll < FE_SLOT_VISIBLE_ROWS;
    fe->slot_selected = had_new_row ? 0 : -1;
    if (fe->screen == INQ_FE_LOAD_GAME && prev_selected < 0 && !had_slot &&
        fe->slot_count > 0u)
        fe->slot_selected = 0;
    if (had_slot) {
        if (lookup_cache) {
            size_t k;
            if (inq_world_save_slot_cache_find(lookup_cache, prev_filename, &k) &&
                fe_save_file_id_equal(&fe->slots[k].id, &prev_id))
                fe->slot_selected = (int32_t)k + saving;
        } else {
            for (size_t k = 0; k < count; ++k) {
                const struct inq_save_slot_entry *s = &fe->slots[k];
                if (strncmp(s->filename, prev_filename, sizeof prev_filename) == 0 &&
                    fe_save_file_id_equal(&s->id, &prev_id)) {
                    fe->slot_selected = (int32_t)k + saving;
                    break;
                }
            }
        }
        if (fe->slot_selected >= 0 && was_visible && fe->slot_selected != prev_selected) {
            if (fe->slot_selected < fe->slot_scroll)
                fe->slot_scroll = fe->slot_selected;
            else if (fe->slot_selected - fe->slot_scroll >= FE_SLOT_VISIBLE_ROWS)
                fe->slot_scroll = fe->slot_selected - FE_SLOT_VISIBLE_ROWS + 1;
        }
    }
    fe->slot_scroll = inq_fe_clamp_i32(fe->slot_scroll, 0, inq_fe_slot_max_scroll(fe));
    if (fe->has_confirm_slot && fe->confirm_kind != FE_CONFIRM_NONE) {
        int32_t sel_idx = fe->slot_selected - saving;
        if (!(slot_selected_visible(fe) && sel_idx >= 0 &&
              (size_t)sel_idx < fe->slot_count &&
              strncmp(fe->slots[sel_idx].filename, fe->confirm_slot.filename,
                      sizeof fe->confirm_slot.filename) == 0 &&
              fe_save_file_id_equal(&fe->slots[sel_idx].id, &fe->confirm_slot.id))) {
            fe->confirm_kind = FE_CONFIRM_NONE;
            fe->has_confirm_slot = false;
            fe->confirm_focus = 0;
            fe->confirm_hover = -1;
        }
    }
    fe_reconcile_main_focus(fe);
    fe_reconcile_slot_focus(fe);
}

bool inq_frontend_set_save_slots(struct inq_frontend *fe,
                                 const struct inq_save_slot_entry *slots, size_t count)
{
    if (!fe || (!slots && count > 0u) || count > SIZE_MAX / sizeof *slots ||
        count > (size_t)INT32_MAX - 1u)
        return false;
    struct inq_save_slot_entry *next_owned = NULL;
    if (!slots || count == 0u) {
        count = 0u;
    } else {
        for (size_t i = 0u; i < count; ++i) {
            if (!fe_slot_strings_terminated(&slots[i]))
                return false;
        }
        next_owned = malloc(count * sizeof *slots);
        if (!next_owned)
            return false;
        memcpy(next_owned, slots, count * sizeof *slots);
    }

    uint64_t hash = inq_world_save_slots_hash(next_owned, count);
    apply_save_slots(fe, next_owned, count, hash, next_owned, NULL);
    return true;
}

bool inq_frontend_bind_save_slots(struct inq_frontend *fe,
                                  const struct inq_save_slot_cache *cache)
{
    if (!fe)
        return false;
    size_t count;
    const struct inq_save_slot_entry *entries = inq_world_save_slot_cache_entries(cache, &count);
    uint64_t hash = inq_world_save_slot_cache_hash(cache);
    if (count > (size_t)INT32_MAX - 1u)
        return false;
    apply_save_slots(fe, entries, count, hash, NULL, cache);
    return true;
}

void inq_frontend_set_has_quicksave(struct inq_frontend *fe, bool has_quicksave)
{
    if (fe) {
        fe->has_in_memory_quicksave = has_quicksave;
        fe_reconcile_main_focus(fe);
    }
}

void inq_frontend_set_has_disk_save(struct inq_frontend *fe, bool has_disk_save)
{
    if (fe) {
        fe->legacy_has_disk_save = has_disk_save;
        if (!fe->slot_mode)
            fe->has_disk_save = has_disk_save;
        fe_reconcile_main_focus(fe);
    }
}

bool inq_frontend_has_confirm(const struct inq_frontend *fe)
{
    return fe && fe->confirm_kind != FE_CONFIRM_NONE;
}

bool inq_frontend_prompt_load(struct inq_frontend *fe)
{
    if (!fe || fe->screen == INQ_FE_NONE || fe->confirm_kind != FE_CONFIRM_NONE ||
        (!fe->has_in_memory_quicksave && !fe->has_disk_save))
        return false;

    fe->confirm_kind = FE_CONFIRM_LOAD_GAME;
    fe->confirm_focus = 1;
    fe->confirm_hover = -1;
    fe_push_sfx(fe, INQ_FE_SFX_CLICK);
    return true;
}

bool inq_frontend_prompt_save(struct inq_frontend *fe)
{
    if (!fe || fe->screen == INQ_FE_NONE || fe->confirm_kind != FE_CONFIRM_NONE ||
        !fe->has_active_world)
        return false;

    fe->confirm_kind = FE_CONFIRM_SAVE_GAME;
    fe->confirm_focus = 1;
    fe->confirm_hover = -1;
    fe_push_sfx(fe, INQ_FE_SFX_CLICK);
    return true;
}

void inq_frontend_set_ime_preedit(struct inq_frontend *fe, const char *preedit)
{
    if (!fe)
        return;
    if (!preedit)
        preedit = "";

    size_t len = 0;
    while (len < sizeof fe->ime_preedit - 1 && preedit[len])
        ++len;
    while (len > 0 && ((unsigned char)preedit[len] & 0xc0u) == 0x80u)
        --len;
    memmove(fe->ime_preedit, preedit, len);
    fe->ime_preedit[len] = '\0';
    if (!fe->ime_preedit[0] && strcmp(fe->status_msg, FE_IME_START_MSG) == 0) {
        fe->status_msg[0] = '\0';
        if (fe->screen == INQ_FE_ATTRIB)
            fe_sync_name_state(fe);
    }
}

enum inq_fe_sfx inq_frontend_pop_sfx(struct inq_frontend *fe)
{
    if (!fe || !fe->sfx_count)
        return INQ_FE_SFX_NONE;
    const size_t cap = sizeof fe->sfx_q / sizeof fe->sfx_q[0];
    enum inq_fe_sfx sfx = fe->sfx_q[fe->sfx_head];
    fe->sfx_head = (fe->sfx_head + 1) % cap;
    --fe->sfx_count;
    return sfx;
}

bool inq_frontend_get_new_game_draft(const struct inq_frontend *fe,
                                    struct inq_fe_new_game *out, int32_t *out_points_left)
{
    if (!fe)
        return false;
    if (out)
        *out = fe->draft;
    if (out_points_left)
        *out_points_left = fe->points_left;
    return true;
}

void inq_frontend_end_frame(struct inq_frontend *fe)
{
    if (fe && fe->img_cache)
        inq_img_cache_end_frame(fe->img_cache);
}

static void hash_options(struct inq_hash64 *hash, const struct inq_fe_options *opts)
{
    inq_hash64_u32_le(hash, opts->width);
    inq_hash64_u32_le(hash, opts->height);
    inq_hash64_u32_le(hash, opts->fullscreen);
    inq_hash64_u32_le(hash, opts->display_filter);
    inq_hash64_u32_le(hash, opts->enhanced_gfx);
    inq_hash64_u32_le(hash, opts->readable_dialogue);
    inq_hash64_u32_le(hash, opts->brightness);
    inq_hash64_u32_le(hash, opts->crt_scanlines);
    inq_hash64_u32_le(hash, opts->curved_screen);
    inq_hash64_u32_le(hash, opts->stretch_fill);
    inq_hash64_u32_le(hash, opts->borders);
    inq_hash64_u32_le(hash, opts->camera_lookahead);
    inq_hash64_u32_le(hash, opts->floating_combat_text);
    inq_hash64_u32_le(hash, opts->combat_feedback_fx);
    inq_hash64_u32_le(hash, opts->loot_labels);
    inq_hash64_u32_le(hash, opts->corner_minimap);
    for (int32_t row = 0; row < FE_OPT_AUDIO_COUNT; ++row)
        inq_hash64_u32_le(hash, inq_fe_opt_audio_row_volume(opts, row));
}

uint64_t inq_frontend_visual_hash(const struct inq_frontend *fe)
{
    if (!fe)
        return 0;
    struct inq_hash64 h;
    inq_hash64_init(&h);
    const struct inq_fe_new_game *d = &fe->draft;
    const uint32_t values[] = {
        fe->screen, fe->has_active_world, fe->has_in_memory_quicksave, fe->has_disk_save,
        fe->slot_mode, fe->slot_actions_disabled,
        (uint32_t)fe->focus_index,
        (uint32_t)fe->hover_index, (uint32_t)fe->credits_scroll, fe->confirm_kind,
        (uint32_t)fe->confirm_focus, (uint32_t)fe->confirm_hover,
        d->player_class, d->portrait_index, d->difficulty,
        (uint32_t)d->str, (uint32_t)d->dex, (uint32_t)d->con,
        (uint32_t)d->intel, (uint32_t)d->speed, (uint32_t)fe->points_left,
        (uint32_t)d->magic_school_mask, (uint32_t)fe->white_magic_left,
        (uint32_t)fe->black_magic_left,
        fe->name_edit_overflow, (uint32_t)fe->opt_selected, (uint32_t)fe->opt_scroll
    };
    for (size_t i = 0; i < sizeof values / sizeof values[0]; ++i)
        inq_hash64_u32_le(&h, values[i]);
    hash_options(&h, &fe->options);
    inq_hash64_u32_le(&h, d->eternal_enabled);
    inq_hash64_u32_le(&h, d->eternal_tier);
    inq_hash64_u32_le(&h, d->eternal_players);
    inq_hash64_u32_le(&h, d->eternal_iron);
    inq_hash64_u64_le(&h, d->eternal_seed);
    hash_options(&h, &fe->opt_draft);
    if (fe->screen == INQ_FE_SELECT_PLAYER && fe->has_gfx_select) {
        inq_hash64_u32_le(&h, (uint32_t)fe->select_preview_class);
        inq_hash64_u32_le(&h, fe->select_intro_playing);
        for (size_t i = 0; i < INQ_CLASS_COUNT; ++i)
            inq_hash64_u64_le(&h, fe->select_frames[i]);
    }
    if (fe->screen == INQ_FE_LOAD_GAME || fe->screen == INQ_FE_SAVE_GAME) {
        inq_hash64_u32_le(&h, (uint32_t)fe->slot_count);
        inq_hash64_u32_le(&h, (uint32_t)fe->slot_selected);
        inq_hash64_u32_le(&h, (uint32_t)fe->slot_scroll);
        inq_hash64_u64_le(&h, fe->slots_hash);
    }
    inq_hash64_bytes(&h, d->player_name, strlen(d->player_name) + 1);
    inq_hash64_bytes(&h, fe->name_edit, fe->name_edit_len + 1u);
    inq_hash64_bytes(&h, fe->ime_preedit, strlen(fe->ime_preedit) + 1);
    inq_hash64_bytes(&h, fe->status_msg, strlen(fe->status_msg) + 1);
    return inq_hash64_finish(&h);
}

bool inq_fe_main_btn_enabled(const struct inq_frontend *fe, int32_t idx)
{
    if (fe->slot_mode && fe->slot_actions_disabled && (idx == 2 || idx == 3))
        return false;
    return idx == 0 || idx == 4 || idx == 5 || idx == 6 ||
           ((idx == 1 || idx == 2) && fe->has_active_world) ||
           (idx == 3 && (fe->slot_mode || fe->has_in_memory_quicksave || fe->has_disk_save));
}

struct inq_rect_i32 inq_fe_options_ctrl_rect(const struct inq_frontend *fe,
                                            int32_t ctrl, struct inq_rect_i32 fit)
{
    static const struct fe_widget_rect controls[] = {
        {"menu-options-video_btr", {589, 170, 228, 39}},
        {"menu-options-audio_btr", {589, 244, 228, 39}},
        {"menu-options-controls_btr", {590, 317, 228, 39}}
    };
    if (ctrl < 0 || ctrl >= 3)
        return (struct inq_rect_i32){0};
    return widget_or_fallback_rect(&fe->gfx_options, fe->has_gfx_options,
                                   controls[ctrl].name, controls[ctrl].box, 0, 0, fit);
}

struct inq_rect_i32 inq_fe_opt_sub_ctrl_rect(const struct inq_frontend *fe,
                                            enum inq_fe_screen screen, int32_t ctrl,
                                            struct inq_rect_i32 fit)
{
    static const char *const names[][5] = {
        {"menu-options-video-back_btr", "menu-options-video-ok_btr",
         "menu-options-video-default_btr", "menu-options-video_btnup_sb",
         "menu-options-video_btndn_sb"},
        {"menu-options-audio-back_btr", "menu-options-audio-ok_btr",
         "menu-options-audio-default_btr", "menu-options-audio_btnup_sb",
         "menu-options-audio_btndn_sb"},
        {"menu-options-controls-back_btr", NULL, NULL,
         "menu-options-controls_btnup_sb", "menu-options-controls_btndn_sb"}
    };
    static const int32_t boxes[][4] = {
        {430, 699, 164, 38}, {606, 698, 164, 38}, {786, 699, 164, 38},
        {977, 114, 40, 40}, {977, 608, 39, 39}
    };
    const struct inq_lgfx *const gfx[] = {
        &fe->gfx_opt_video, &fe->gfx_opt_audio, &fe->gfx_opt_controls
    };
    const bool has_gfx[] = {
        fe->has_gfx_opt_video, fe->has_gfx_opt_audio, fe->has_gfx_opt_controls
    };
    bool controls = screen == INQ_FE_OPTIONS_CONTROLS;
    if (!options_subscreen(screen) || ctrl < 0 || ctrl >= (controls ? 3 : 5))
        return (struct inq_rect_i32){0};
    int32_t index = screen - INQ_FE_OPTIONS_VIDEO;
    int32_t button = controls && ctrl > 0 ? ctrl + 2 : ctrl;
    const int32_t *box = boxes[controls && ctrl == 0 ? 1 : button];
    return widget_or_fallback_rect(gfx[index], has_gfx[index],
                                   names[index][button], box, 0, 0, fit);
}

static const uint32_t video_presets[FE_OPT_VIDEO_PRESETS][2] = {
    {800, 600}, {1024, 768}, {1280, 720}, {1280, 960}, {1600, 1200}, {1920, 1080}
};

static int32_t video_resolution_fullscreen_count(const struct inq_frontend *fe)
{
    uint32_t width = fe->options.width, height = fe->options.height;
    if (valid_video_size(width, height)) {
        for (int32_t i = 0; i < FE_OPT_VIDEO_PRESETS; ++i) {
            if (width == video_presets[i][0] && height == video_presets[i][1])
                return FE_OPT_VIDEO_PRESETS + 1;
        }
        return FE_OPT_VIDEO_PRESETS + 2;
    }
    return FE_OPT_VIDEO_PRESETS + 1;
}

int32_t inq_fe_opt_video_row_count(const struct inq_frontend *fe)
{
    return video_resolution_fullscreen_count(fe) + FE_OPT_VIDEO_DISPLAY_ROWS;
}

bool inq_fe_opt_video_row_value(const struct inq_frontend *fe, int32_t row,
                               uint32_t *out_w, uint32_t *out_h, bool *out_is_fullscreen)
{
    int32_t count = video_resolution_fullscreen_count(fe);
    if (row < 0 || row >= count)
        return false;
    bool fullscreen = row == count - 1;
    if (out_w)
        *out_w = fullscreen ? 0u : row < FE_OPT_VIDEO_PRESETS ? video_presets[row][0] : fe->options.width;
    if (out_h)
        *out_h = fullscreen ? 0u : row < FE_OPT_VIDEO_PRESETS ? video_presets[row][1] : fe->options.height;
    if (out_is_fullscreen)
        *out_is_fullscreen = fullscreen;
    return true;
}

struct inq_rect_i32 inq_fe_opt_video_row_rect(const struct inq_frontend *fe,
                                             int32_t vis_row, struct inq_rect_i32 fit)
{
    (void)fe;
    if (vis_row < 0 || vis_row >= FE_OPT_VIDEO_VISIBLE)
        return (struct inq_rect_i32){0};
    return inq_fe_scale_rect(fit, (const int32_t[4]){503, 114 + vis_row * 68, 389, 56});
}

struct inq_rect_i32 inq_fe_opt_audio_row_rect(const struct inq_frontend *fe,
                                             int32_t vis_row, struct inq_rect_i32 fit)
{
    (void)fe;
    if (vis_row < 0 || vis_row >= FE_OPT_AUDIO_VISIBLE)
        return (struct inq_rect_i32){0};
    return inq_fe_scale_rect(fit, (const int32_t[4]){515, 104 + vis_row * 94, 366, 83});
}

struct inq_rect_i32 inq_fe_opt_audio_btn_rect(const struct inq_frontend *fe,
                                             int32_t vis_row, int32_t part,
                                             struct inq_rect_i32 fit)
{
    static const int32_t boxes[][4] = {
        {0, 28, 16, 16}, {350, 29, 15, 15}, {16, 18, 334, 28}
    };
    (void)fe;
    if (vis_row < 0 || vis_row >= FE_OPT_AUDIO_VISIBLE || part < 0 || part >= 3)
        return (struct inq_rect_i32){0};
    const int32_t *box = boxes[part];
    return inq_fe_scale_rect(fit, (const int32_t[4]){
        515 + box[0], 104 + vis_row * 94 + box[1], box[2], box[3]
    });
}

void inq_fe_opt_audio_slider_metrics(const struct inq_frontend *fe,
                                     int32_t *out_track_x, int32_t *out_track_w,
                                     int32_t *out_thumb_w, int32_t *out_travel)
{
    const int32_t track_x = 16;
    const int32_t track_w = 334;
    int32_t thumb_w = 12;
    if (fe && fe->has_gfx_opt_audio_bar) {
        const struct inq_ani *rider =
            inq_fe_find_widget_anim(&fe->gfx_opt_audio_bar, "opt-horiz-slider_rider_hsl");
        thumb_w = rider && rider->box[2] > 0 && rider->box[2] < track_w ? rider->box[2] : 37;
    }
    int32_t travel = track_w - thumb_w;

    if (out_track_x)
        *out_track_x = track_x;
    if (out_track_w)
        *out_track_w = track_w;
    if (out_thumb_w)
        *out_thumb_w = thumb_w;
    if (out_travel)
        *out_travel = travel;
}

struct inq_rect_i32 inq_fe_opt_audio_thumb_rect(const struct inq_frontend *fe,
                                               int32_t vis_row, uint32_t volume,
                                               struct inq_rect_i32 fit)
{
    if (vis_row < 0 || vis_row >= FE_OPT_AUDIO_VISIBLE)
        return (struct inq_rect_i32){0};
    volume = volume > 100u ? 100u : volume;

    int32_t track_x, track_w, thumb_w, travel;
    inq_fe_opt_audio_slider_metrics(fe, &track_x, &track_w, &thumb_w, &travel);
    int32_t slider_pos = (int32_t)(((int64_t)travel * volume + 50) / 100);
    return inq_fe_scale_rect(fit, (const int32_t[4]){
        515 + track_x + slider_pos, 104 + vis_row * 94 + 27, thumb_w, 18
    });
}

struct inq_rect_i32 inq_fe_opt_controls_row_rect(const struct inq_frontend *fe,
                                                int32_t vis_row, struct inq_rect_i32 fit)
{
    (void)fe;
    if (vis_row < 0 || vis_row >= FE_OPT_CONTROLS_VISIBLE)
        return (struct inq_rect_i32){0};
    return inq_fe_scale_rect(fit, (const int32_t[4]){480, 104 + vis_row * 36, 436, 32});
}

int32_t inq_fe_opt_max_scroll(const struct inq_frontend *fe, enum inq_fe_screen screen)
{
    switch (screen) {
    case INQ_FE_OPTIONS_VIDEO: {
        int32_t count = inq_fe_opt_video_row_count(fe);
        return count > FE_OPT_VIDEO_VISIBLE ? count - FE_OPT_VIDEO_VISIBLE : 0;
    }
    case INQ_FE_OPTIONS_AUDIO:
        return FE_OPT_AUDIO_COUNT - FE_OPT_AUDIO_VISIBLE;
    case INQ_FE_OPTIONS_CONTROLS:
        return FE_OPT_CONTROLS_COUNT - FE_OPT_CONTROLS_VISIBLE;
    default:
        return 0;
    }
}

static int32_t hit_test(const struct inq_frontend *fe, const struct inq_input_cmd *cmd,
                        struct inq_rect_i32 fit, int32_t count,
                        struct inq_rect_i32 (*rect)(const struct inq_frontend *, int32_t,
                                                     struct inq_rect_i32))
{
    for (int32_t i = 0; i < count; ++i) {
        if (inq_fe_rect_contains(rect(fe, i, fit), cmd->x, cmd->y) ||
            (rect == inq_fe_select_btn_rect && i < 3 &&
             (inq_fe_rect_contains(inq_fe_select_figure_rect(fe, i, fit), cmd->x, cmd->y) ||
              inq_fe_rect_contains(fe_select_figure_loiter_rect(fe, i, fit), cmd->x, cmd->y))))
            return i;
    }
    return -1;
}

static void change_screen(struct inq_frontend *fe, enum inq_fe_screen screen, int32_t focus)
{
    fe->screen = screen;
    if (screen == INQ_FE_SELECT_PLAYER)
        reset_select_animation(fe);
    fe->focus_index = focus;
    fe->hover_index = -1;
    fe->ime_preedit[0] = '\0';
    if (screen == INQ_FE_MAIN)
        fe->draft_ready = false;
    fe->status_msg[0] = '\0';
    if (screen == INQ_FE_ATTRIB)
        fe_sync_name_state(fe);
    fe_push_sfx(fe, INQ_FE_SFX_CLICK);
}

static void start_new_game(struct inq_frontend *fe, const struct inq_fe_new_game *src,
                           struct inq_fe_action *out_action)
{
    if (fe->name_edit_len >= sizeof out_action->new_game.player_name) {
        inq_frontend_set_status(fe, FE_NAME_TOO_LONG_MSG);
        return;
    }
    struct inq_fe_new_game launch = *src;
    if (fe->name_edit_len > 0u) {
        if (!inq_world_valid_player_name(fe->name_edit, sizeof launch.player_name)) {
            inq_frontend_set_status(fe, FE_NAME_INVALID_MSG);
            return;
        }
        memcpy(launch.player_name, fe->name_edit, fe->name_edit_len + 1u);
    } else {
        const char *name = inq_fe_class_label(fe, launch.player_class);
        if (!*name || !inq_world_valid_player_name(name, sizeof launch.player_name))
            name = inq_player_class_name(launch.player_class);
        snprintf(launch.player_name, sizeof launch.player_name, "%s", name);
    }
    *out_action = (struct inq_fe_action){
        .kind = INQ_FE_ACT_START_NEW_GAME,
        .new_game = launch
    };
}

static bool apply_confirm_cmd(struct inq_frontend *fe, const struct inq_input_cmd *cmd,
                              struct inq_rect_i32 fit, struct inq_fe_action *out_action)
{
    int32_t choice = fe->confirm_focus;
    switch (cmd->kind) {
    case INQ_CMD_CURSOR_MOVE:
        fe->confirm_hover = hit_test(fe, cmd, fit, 2, inq_fe_confirm_btn_rect);
        if (fe->confirm_hover >= 0)
            fe->confirm_focus = fe->confirm_hover;
        return true;
    case INQ_CMD_MENU_NAV:
        if (cmd->dx || cmd->dy) {
            fe->confirm_focus = 1 - fe->confirm_focus;
            fe->confirm_hover = -1;
        }
        return true;
    case INQ_CMD_PRIMARY_ACTION:
        choice = hit_test(fe, cmd, fit, 2, inq_fe_confirm_btn_rect);
        break;
    case INQ_CMD_MENU_CONFIRM:
        break;
    case INQ_CMD_MENU_CANCEL:
    case INQ_CMD_PAUSE_TOGGLE:
    case INQ_CMD_SECONDARY_ACTION:
        choice = 1;
        break;
    default:
        return false;
    }

    if (choice == 0 || choice == 1) {
        enum fe_confirm_kind kind = fe->confirm_kind;
        fe->confirm_kind = FE_CONFIRM_NONE;
        fe->confirm_hover = -1;
        fe_push_sfx(fe, INQ_FE_SFX_CLICK);
        if (choice == 0 && kind == FE_CONFIRM_NEW_GAME_QUIT)
            inq_frontend_open(fe, INQ_FE_DIFFICULTY, fe->has_active_world);
        else if (choice == 0 && kind == FE_CONFIRM_AUTO_POINTS)
            fe_distribute_points(&fe->draft, &fe->points_left);
        else if (choice == 0 && kind == FE_CONFIRM_AUTO_BOOKS)
            fe_distribute_magic_books(&fe->draft, &fe->white_magic_left, &fe->black_magic_left);
        else if (choice == 0 && kind == FE_CONFIRM_LOAD_GAME) {
            out_action->kind = fe->has_confirm_slot ? INQ_FE_ACT_LOAD_SLOT : INQ_FE_ACT_QUICKLOAD;
            if (fe->has_confirm_slot)
                out_action->slot = fe->confirm_slot;
        } else if (choice == 0 && kind == FE_CONFIRM_SAVE_GAME) {
            out_action->kind = fe->has_confirm_slot ? INQ_FE_ACT_SAVE_SLOT : INQ_FE_ACT_QUICKSAVE;
            if (fe->has_confirm_slot)
                out_action->slot = fe->confirm_slot;
        } else if (choice == 0 && kind == FE_CONFIRM_DELETE_SLOT) {
            out_action->kind = INQ_FE_ACT_DELETE_SLOT;
            out_action->slot = fe->confirm_slot;
        } else if (choice == 0 && kind == FE_CONFIRM_QUIT_GAME) {
            out_action->kind = INQ_FE_ACT_QUIT;
        }
        fe->has_confirm_slot = false;
        fe->confirm_slot = (struct inq_fe_slot_action){0};
    }
    return true;
}

static void activate_attrib(struct inq_frontend *fe, int32_t idx, struct inq_fe_action *out_action)
{
    struct inq_fe_new_game *d = &fe->draft;
    if (idx < 10) {
        int32_t *stats[] = {&d->str, &d->dex, &d->intel, &d->con, &d->speed};
        int32_t *stat = stats[idx % 5];
        int32_t base[5];
        inq_world_combat_default_stats(d->player_class, &base[0], &base[1],
                                       &base[3], &base[2], &base[4]);
        if (idx < 5 && fe->points_left > 0 && *stat < 99) {
            ++*stat;
            --fe->points_left;
        } else if (idx >= 5 && *stat > base[idx % 5]) {
            --*stat;
            ++fe->points_left;
        } else {
            return;
        }
        fe_push_sfx(fe, INQ_FE_SFX_STAT_POINT);
    } else if (idx <= 11) {
        d->portrait_index = (uint8_t)((d->portrait_index + (idx == 10 ? 3u : 1u)) % 4u);
    } else if (idx == 13) {
        change_screen(fe, INQ_FE_MAIN, fe->has_active_world ? 1 : 0);
    } else if (idx >= 14 && idx < 20) {
        uint8_t bit = (uint8_t)(1u << (idx - 14));
        int32_t *left = idx < 17 ? &fe->white_magic_left : &fe->black_magic_left;
        if (d->magic_school_mask & bit) {
            d->magic_school_mask &= (uint8_t)~bit;
            ++*left;
            fe_push_sfx(fe, INQ_FE_SFX_STAT_POINT);
        } else if (*left > 0) {
            d->magic_school_mask |= bit;
            --*left;
            fe_push_sfx(fe, INQ_FE_SFX_STAT_POINT);
        }
    } else if (fe->ime_preedit[0]) {
        inq_frontend_set_status(fe, FE_IME_START_MSG);
    } else if (fe->name_edit_len >= sizeof d->player_name) {
        inq_frontend_set_status(fe, FE_NAME_TOO_LONG_MSG);
    } else if (fe->name_edit_len > 0u &&
               !inq_world_valid_player_name(fe->name_edit, sizeof d->player_name)) {
        inq_frontend_set_status(fe, FE_NAME_INVALID_MSG);
    } else if (fe->points_left > 0) {
        fe->confirm_kind = FE_CONFIRM_AUTO_POINTS;
        fe->confirm_focus = 0;
        fe->confirm_hover = -1;
    } else if (fe->white_magic_left > 0 || fe->black_magic_left > 0) {
        fe->confirm_kind = FE_CONFIRM_AUTO_BOOKS;
        fe->confirm_focus = 0;
        fe->confirm_hover = -1;
    } else {
        start_new_game(fe, d, out_action);
    }
}

static void activate_options(struct inq_frontend *fe, int32_t idx)
{
    enum inq_fe_screen sub = INQ_FE_OPTIONS_VIDEO + idx;
    reset_options_draft(fe, sub);
    change_screen(fe, sub, 0);
}

static bool audio_options_differ(const struct inq_fe_options *a,
                                 const struct inq_fe_options *b)
{
    for (int32_t row = 0; row < FE_OPT_AUDIO_COUNT; ++row) {
        if (inq_fe_opt_audio_row_volume(a, row) != inq_fe_opt_audio_row_volume(b, row))
            return true;
    }
    return false;
}

static void cancel_options_audio(struct inq_frontend *fe, struct inq_fe_action *out_action)
{
    if (audio_options_differ(&fe->opt_draft, &fe->options)) {
        out_action->kind = INQ_FE_ACT_OPTIONS_CHANGED;
        out_action->options = fe->options;
    }
    fe->opt_draft = fe->options;
    change_screen(fe, INQ_FE_OPTIONS, 1);
}

static void scroll_options_list(struct inq_frontend *fe, int64_t delta)
{
    fe->opt_scroll = inq_fe_clamp_i32((int64_t)fe->opt_scroll + delta, 0,
                                     inq_fe_opt_max_scroll(fe, fe->screen));
    if (fe->screen != INQ_FE_OPTIONS_CONTROLS) {
        int32_t visible_rows = fe->screen == INQ_FE_OPTIONS_AUDIO ?
                               FE_OPT_AUDIO_VISIBLE : FE_OPT_VIDEO_VISIBLE;
        fe->opt_selected = inq_fe_clamp_i32(fe->opt_selected, fe->opt_scroll,
                                           fe->opt_scroll + visible_rows - 1);
    }
    fe->hover_index = -1;
}

static void activate_video_row(struct inq_frontend *fe, int32_t direction)
{
    struct inq_fe_options *draft = &fe->opt_draft;
    uint32_t width, height;
    bool fullscreen;
    if (inq_fe_opt_video_row_value(fe, fe->opt_selected, &width, &height, &fullscreen)) {
        if (fullscreen) {
            draft->fullscreen = !draft->fullscreen;
        } else if (direction == 0) {
            draft->width = width;
            draft->height = height;
        } else {
            return;
        }
    } else {
        switch (fe->opt_selected - video_resolution_fullscreen_count(fe)) {
        case FE_OPT_VIDEO_FILTER:
            draft->display_filter = (draft->display_filter +
                (direction < 0 ? INQ_FILTER_HD : 1)) % (INQ_FILTER_HD + 1);
            break;
        case FE_OPT_VIDEO_ENHANCED_GFX:
            draft->enhanced_gfx = !draft->enhanced_gfx;
            break;
        case FE_OPT_VIDEO_SCANLINES:
            draft->crt_scanlines = !draft->crt_scanlines;
            break;
        case FE_OPT_VIDEO_CURVE:
            draft->curved_screen = !draft->curved_screen;
            break;
        case FE_OPT_VIDEO_BORDERS:
            draft->borders = (draft->borders +
                (direction < 0 ? INQ_BORDERS_OFF : 1)) % (INQ_BORDERS_OFF + 1);
            break;
        case FE_OPT_VIDEO_ASPECT:
            draft->stretch_fill = !draft->stretch_fill;
            break;
        case FE_OPT_VIDEO_LOOKAHEAD:
            draft->camera_lookahead = !draft->camera_lookahead;
            break;
        case FE_OPT_VIDEO_COMBAT_TEXT:
            draft->floating_combat_text = !draft->floating_combat_text;
            break;
        case FE_OPT_VIDEO_COMBAT_FX:
            draft->combat_feedback_fx = !draft->combat_feedback_fx;
            break;
        case FE_OPT_VIDEO_LOOT_LABELS:
            draft->loot_labels = !draft->loot_labels;
            break;
        case FE_OPT_VIDEO_MINIMAP:
            draft->corner_minimap = !draft->corner_minimap;
            break;
        case FE_OPT_VIDEO_BRIGHTNESS: {
            int32_t level = (int32_t)draft->brightness + (direction > 0 ? 5 : -5);
            if (direction == 0 && level < 50) level = 150;
            draft->brightness = (uint8_t)inq_fe_clamp_i32(level, 50, 150);
            break;
        }
        case FE_OPT_VIDEO_READABLE_DIALOGUE:
            draft->readable_dialogue = !draft->readable_dialogue;
            break;
        default:
            return;
        }
    }
    fe_push_sfx(fe, INQ_FE_SFX_CLICK);
}

static void change_audio_volume(struct inq_frontend *fe, int64_t value,
                                struct inq_fe_action *out_action)
{
    uint32_t *volume = audio_row_volume(&fe->opt_draft, fe->opt_selected);
    if (!volume) return;
    uint32_t next = (uint32_t)inq_fe_clamp_i32(value, 0, 100);
    if (*volume == next)
        return;
    *volume = next;
    out_action->kind = INQ_FE_ACT_OPTIONS_CHANGED;
    out_action->options = fe->opt_draft;
    fe_push_sfx(fe, INQ_FE_SFX_CLICK);
}

static void activate_options_sub_ctrl(struct inq_frontend *fe, int32_t ctrl,
                                      struct inq_fe_action *out_action)
{
    bool audio = fe->screen == INQ_FE_OPTIONS_AUDIO;
    bool controls = fe->screen == INQ_FE_OPTIONS_CONTROLS;
    if (ctrl == 0) {
        if (audio) {
            cancel_options_audio(fe, out_action);
        } else {
            fe->opt_draft = fe->options;
            change_screen(fe, INQ_FE_OPTIONS, controls ? 2 : 0);
        }
    } else if (controls) {
        scroll_options_list(fe, ctrl == 1 ? -3 : 3);
    } else if (ctrl == 1) {
        fe->options = fe->opt_draft;
        out_action->kind = INQ_FE_ACT_OPTIONS_APPLY;
        out_action->options = fe->options;
        change_screen(fe, INQ_FE_OPTIONS, audio ? 1 : 0);
    } else if (ctrl == 2) {
        struct inq_fe_options defs;
        inq_fe_options_defaults(&defs);
        fe->focus_index = 3;
        if (audio) {
            if (audio_options_differ(&fe->opt_draft, &defs)) {
                for (int32_t row = 0; row < FE_OPT_AUDIO_COUNT; ++row) {
                    *audio_row_volume(&fe->opt_draft, row) =
                        inq_fe_opt_audio_row_volume(&defs, row);
                }
                out_action->kind = INQ_FE_ACT_OPTIONS_CHANGED;
                out_action->options = fe->opt_draft;
            }
        } else {
            fe->opt_draft.width = defs.width;
            fe->opt_draft.height = defs.height;
            fe->opt_draft.fullscreen = defs.fullscreen;
            fe->opt_draft.display_filter = defs.display_filter;
            fe->opt_draft.enhanced_gfx = defs.enhanced_gfx;
            fe->opt_draft.readable_dialogue = defs.readable_dialogue;
            fe->opt_draft.brightness = defs.brightness;
            fe->opt_draft.crt_scanlines = defs.crt_scanlines;
            fe->opt_draft.curved_screen = defs.curved_screen;
            fe->opt_draft.stretch_fill = defs.stretch_fill;
            fe->opt_draft.borders = defs.borders;
            fe->opt_draft.camera_lookahead = defs.camera_lookahead;
            fe->opt_draft.floating_combat_text = defs.floating_combat_text;
            fe->opt_draft.combat_feedback_fx = defs.combat_feedback_fx;
            fe->opt_draft.loot_labels = defs.loot_labels;
            fe->opt_draft.corner_minimap = defs.corner_minimap;
            fe->opt_selected = 0;
            fe->opt_scroll = 0;
        }
        fe_push_sfx(fe, INQ_FE_SFX_CLICK);
    } else {
        scroll_options_list(fe, ctrl == 3 ? -1 : 1);
    }
}

static void apply_options_subscreen_pointer(struct inq_frontend *fe,
                                            const struct inq_input_cmd *cmd,
                                            struct inq_rect_i32 fit,
                                            struct inq_fe_action *out_action)
{
    bool audio = fe->screen == INQ_FE_OPTIONS_AUDIO;
    bool controls = fe->screen == INQ_FE_OPTIONS_CONTROLS;
    int32_t ctrl = -1;
    for (int32_t i = 0; i < (controls ? 3 : 5); ++i) {
        if (inq_fe_rect_contains(inq_fe_opt_sub_ctrl_rect(fe, fe->screen, i, fit),
                                 cmd->x, cmd->y)) {
            ctrl = i;
            break;
        }
    }

    bool move = cmd->kind == INQ_CMD_CURSOR_MOVE;
    bool drag = cmd->kind == INQ_CMD_DRAG_BEGIN ||
                cmd->kind == INQ_CMD_DRAG_MOVE ||
                cmd->kind == INQ_CMD_DRAG_END;
    if (move) {
        fe->hover_index = ctrl;
        if (ctrl >= 0 && ctrl < (controls ? 1 : 3))
            fe->focus_index = ctrl + 1;
    } else if (!drag && inq_fe_rect_contains(inq_fe_main_btn_rect(fe, 4, fit), cmd->x, cmd->y)) {
        activate_options_sub_ctrl(fe, 0, out_action);
        return;
    } else if (!drag && ctrl >= 0) {
        activate_options_sub_ctrl(fe, ctrl, out_action);
    }
    if (ctrl >= 0)
        return;

    int32_t vis;
    if (controls) {
        vis = hit_test(fe, cmd, fit, FE_OPT_CONTROLS_VISIBLE, inq_fe_opt_controls_row_rect);
    } else if (audio) {
        vis = hit_test(fe, cmd, fit, FE_OPT_AUDIO_VISIBLE, inq_fe_opt_audio_row_rect);
    } else {
        vis = hit_test(fe, cmd, fit, FE_OPT_VIDEO_VISIBLE, inq_fe_opt_video_row_rect);
    }
    if (vis < 0)
        return;

    int32_t part = -1;
    struct inq_rect_i32 rect = {0};
    if (audio) {
        for (int32_t i = 0; i < 3; ++i) {
            rect = inq_fe_opt_audio_btn_rect(fe, vis, i, fit);
            if (inq_fe_rect_contains(rect, cmd->x, cmd->y)) {
                part = i;
                break;
            }
        }
    }
    if (move) {
        fe->hover_index = part >= 0 && part < 2 ? 200 + vis * 2 + part : 100 + vis;
    } else if (!controls) {
        fe->focus_index = 0;
        fe->opt_selected = fe->opt_scroll + vis;
        if (!audio) {
            activate_video_row(fe, 0);
        } else if (part == 2) {
            struct inq_rect_i32 thumb0 = inq_fe_opt_audio_thumb_rect(fe, vis, 0u, fit);
            struct inq_rect_i32 thumb100 = inq_fe_opt_audio_thumb_rect(fe, vis, 100u, fit);
            int64_t min_x = (int64_t)thumb0.x + (int64_t)thumb0.w / 2;
            int64_t max_x = (int64_t)thumb100.x + (int64_t)thumb100.w / 2;
            int64_t den = max_x > min_x ? max_x - min_x : 1;
            int64_t rel = (int64_t)cmd->x - min_x;
            if (rel < 0)
                rel = 0;
            else if (rel > den)
                rel = den;
            change_audio_volume(fe, (rel * 100 + den / 2) / den, out_action);
        } else if (part >= 0) {
            int64_t volume = inq_fe_opt_audio_row_volume(&fe->opt_draft, fe->opt_selected);
            change_audio_volume(fe, volume + (part == 0 ? -10 : 10), out_action);
        }
    }
}

static bool apply_options_subscreen_cmd(struct inq_frontend *fe, const struct inq_input_cmd *cmd,
                                        struct inq_rect_i32 fit, int32_t step,
                                        struct inq_fe_action *out_action)
{
    bool audio = fe->screen == INQ_FE_OPTIONS_AUDIO;
    bool controls = fe->screen == INQ_FE_OPTIONS_CONTROLS;
    switch (cmd->kind) {
    case INQ_CMD_CURSOR_MOVE:
    case INQ_CMD_PRIMARY_ACTION:
        apply_options_subscreen_pointer(fe, cmd, fit, out_action);
        return true;
    case INQ_CMD_DRAG_BEGIN:
    case INQ_CMD_DRAG_MOVE:
    case INQ_CMD_DRAG_END:
        if (!audio)
            return false;
        apply_options_subscreen_pointer(fe, cmd, fit, out_action);
        return true;
    case INQ_CMD_MENU_CANCEL:
    case INQ_CMD_PAUSE_TOGGLE:
    case INQ_CMD_SECONDARY_ACTION:
        activate_options_sub_ctrl(fe, 0, out_action);
        return true;
    case INQ_CMD_MENU_CONFIRM:
        if (controls || fe->focus_index > 0)
            activate_options_sub_ctrl(fe, controls ? 0 : fe->focus_index - 1, out_action);
        else if (!audio)
            activate_video_row(fe, 0);
        return true;
    case INQ_CMD_SCROLL:
        if (cmd->dy)
            scroll_options_list(fe, cmd->dy > 0 ? -1 : 1);
        return true;
    case INQ_CMD_SCREEN_PREV_TAB:
    case INQ_CMD_SCREEN_NEXT_TAB:
        if (!controls) {
            fe->focus_index = fe->focus_index == 0 ? 2 : 0;
            fe->hover_index = -1;
        }
        return true;
    case INQ_CMD_MENU_NAV:
        break;
    default:
        return false;
    }

    if (!step)
        return true;
    fe->hover_index = -1;
    if (controls) {
        if (cmd->dy)
            scroll_options_list(fe, cmd->dy < 0 ? -1 : 1);
        return true;
    }

    int32_t last = (audio ? FE_OPT_AUDIO_COUNT : inq_fe_opt_video_row_count(fe)) - 1;
    if (cmd->dy) {
        if (fe->focus_index == 0) {
            int64_t next = (int64_t)fe->opt_selected + step;
            fe->opt_selected = inq_fe_clamp_i32(next, 0, last);
            if (next > last)
                fe->focus_index = 2;
        } else if (step < 0) {
            fe->focus_index = 0;
            fe->opt_selected = last;
        }
        keep_option_row_visible(fe, audio ? FE_OPT_AUDIO_VISIBLE : FE_OPT_VIDEO_VISIBLE);
    } else if (fe->focus_index > 0) {
        fe->focus_index = (fe->focus_index - 1 + (step < 0 ? 2 : 1)) % 3 + 1;
    } else if (audio) {
        int64_t volume = inq_fe_opt_audio_row_volume(&fe->opt_draft, fe->opt_selected);
        change_audio_volume(fe, volume + (step < 0 ? -10 : 10), out_action);
    } else {
        activate_video_row(fe, step);
    }
    return true;
}

static void activate_main(struct inq_frontend *fe, int32_t idx, struct inq_fe_action *out_action)
{
    static const enum inq_fe_action_kind actions[] = {
        INQ_FE_ACT_NONE, INQ_FE_ACT_RESUME, INQ_FE_ACT_NONE, INQ_FE_ACT_QUICKLOAD,
        INQ_FE_ACT_NONE, INQ_FE_ACT_NONE, INQ_FE_ACT_QUIT
    };
    if (fe->slot_mode && (idx == 2 || idx == 3)) {
        fe_push_sfx(fe, INQ_FE_SFX_CLICK);
        out_action->kind = idx == 2 ? INQ_FE_ACT_OPEN_SAVE : INQ_FE_ACT_OPEN_LOAD;
        return;
    }
    if (!fe->slot_mode && idx == 3 && !fe->has_in_memory_quicksave && !fe->has_disk_save)
        return;
    if (idx == 2 && fe->has_active_world) {
        out_action->kind = INQ_FE_ACT_PROMPT_SAVE;
        return;
    }
    if (idx == 3 && fe->has_active_world) {
        if (fe->has_in_memory_quicksave)
            inq_frontend_prompt_load(fe);
        else
            out_action->kind = INQ_FE_ACT_PROMPT_LOAD;
        return;
    }
    fe_push_sfx(fe, INQ_FE_SFX_CLICK);
    if (idx == 0 && fe->has_active_world) {
        fe->confirm_kind = FE_CONFIRM_NEW_GAME_QUIT;
        fe->confirm_focus = 1;
        fe->confirm_hover = -1;
    } else if (idx == 0) {
        inq_frontend_open(fe, INQ_FE_DIFFICULTY, fe->has_active_world);
    } else if (idx == 4) {
        fe->screen = INQ_FE_OPTIONS;
        fe->focus_index = 0;
        fe->hover_index = -1;
        fe->status_msg[0] = '\0';
    } else if (idx == 5) {
        fe->screen = INQ_FE_CREDITS;
        fe->credits_scroll = 0;
        fe->hover_index = -1;
        fe->status_msg[0] = '\0';
    } else if (idx == 6 && fe->has_active_world) {
        fe->confirm_kind = FE_CONFIRM_QUIT_GAME;
        fe->confirm_focus = 1;
        fe->confirm_hover = -1;
    } else {
        out_action->kind = actions[idx];
    }
}

static bool apply_credits_cmd(struct inq_frontend *fe, const struct inq_input_cmd *cmd,
                              struct inq_rect_i32 fit, int32_t step)
{
    int64_t step_px = (int64_t)inq_fe_credits_line_step(fe, fit);
    int64_t delta;
    switch (cmd->kind) {
    case INQ_CMD_SCROLL:
        delta = -(int64_t)cmd->dy * 2 * step_px;
        break;
    case INQ_CMD_MENU_NAV:
        delta = (int64_t)step * step_px;
        break;
    case INQ_CMD_PRIMARY_ACTION:
        for (size_t i = 0; i < 2; ++i) {
            struct inq_rect_i32 rect = inq_fe_credits_arrow_rect(fe, (int32_t)i, fit);
            if (inq_fe_rect_contains(rect, cmd->x, cmd->y)) {
                delta = (i == 0 ? -3 : 3) * step_px;
                goto scroll;
            }
        }
        if (inq_fe_rect_contains(inq_fe_main_btn_rect(fe, 5, fit), cmd->x, cmd->y)) {
            change_screen(fe, INQ_FE_MAIN, 5);
        }
        return true;
    case INQ_CMD_MENU_CONFIRM:
    case INQ_CMD_MENU_CANCEL:
    case INQ_CMD_PAUSE_TOGGLE:
    case INQ_CMD_SECONDARY_ACTION:
        change_screen(fe, INQ_FE_MAIN, 5);
        return true;
    default:
        return false;
    }
scroll:
    fe->credits_scroll = inq_fe_clamp_i32((int64_t)fe->credits_scroll + delta,
                                           0, inq_fe_credits_max_scroll(fe, fit));
    return true;
}

static struct inq_fe_slot_action selected_slot_action(const struct inq_frontend *fe)
{
    int32_t idx = fe->slot_selected - (fe->screen == INQ_FE_SAVE_GAME);
    const struct inq_save_slot_entry *slot = &fe->slots[idx];
    struct inq_fe_slot_action action = {.id = slot->id};
    memcpy(action.filename, slot->filename, sizeof action.filename);
    return action;
}

static void prompt_slot_action(struct inq_frontend *fe, enum fe_confirm_kind kind,
                                struct inq_fe_slot_action action)
{
    fe->confirm_kind = kind;
    fe->confirm_slot = action;
    fe->has_confirm_slot = true;
    fe->confirm_focus = 1;
    fe->confirm_hover = -1;
    fe_push_sfx(fe, INQ_FE_SFX_CLICK);
}

static void activate_slot(struct inq_frontend *fe, struct inq_fe_action *out_action)
{
    if (!inq_fe_slot_ctrl_enabled(fe, 0))
        return;
    if (fe->screen == INQ_FE_SAVE_GAME) {
        if (fe->slot_selected > 0) {
            prompt_slot_action(fe, FE_CONFIRM_SAVE_GAME, selected_slot_action(fe));
            return;
        }
        out_action->kind = INQ_FE_ACT_SAVE_SLOT;
        out_action->slot.is_new_slot = true;
    } else {
        struct inq_fe_slot_action action = selected_slot_action(fe);
        if (fe->has_active_world) {
            prompt_slot_action(fe, FE_CONFIRM_LOAD_GAME, action);
            return;
        }
        out_action->kind = INQ_FE_ACT_LOAD_SLOT;
        out_action->slot = action;
    }
    fe_push_sfx(fe, INQ_FE_SFX_CLICK);
}

static bool apply_slot_screen_cmd(struct inq_frontend *fe, const struct inq_input_cmd *cmd,
                                  struct inq_rect_i32 fit,
                                  struct inq_fe_action *out_action)
{
    int32_t rows = inq_fe_slot_row_count(fe);
    int32_t sidebar = fe->screen == INQ_FE_SAVE_GAME ? 2 : 3;
    switch (cmd->kind) {
    case INQ_CMD_CURSOR_MOVE:
    case INQ_CMD_PRIMARY_ACTION: {
        int32_t visible = inq_fe_clamp_i32(rows - fe->slot_scroll, 0, FE_SLOT_VISIBLE_ROWS);
        int32_t row = hit_test(fe, cmd, fit, visible, inq_fe_slot_row_rect);
        int32_t ctrl = hit_test(fe, cmd, fit, 4, inq_fe_slot_ctrl_rect);
        if (cmd->kind == INQ_CMD_CURSOR_MOVE) {
            fe->hover_index = ctrl >= 0 ? ctrl : (row >= 0 ? 100 + row : -1);
            if ((ctrl == 0 || ctrl == 1) && inq_fe_slot_ctrl_enabled(fe, ctrl))
                fe->focus_index = ctrl;
        } else if (row >= 0) {
            fe->slot_selected = fe->slot_scroll + row;
            fe->focus_index = 0;
            fe_push_sfx(fe, INQ_FE_SFX_CLICK);
        } else if (ctrl == 0) {
            fe->focus_index = 0;
            activate_slot(fe, out_action);
        } else if (ctrl >= 0) {
            if (inq_fe_slot_ctrl_enabled(fe, ctrl)) {
                if (ctrl == 1) {
                    fe->focus_index = 1;
                    prompt_slot_action(fe, FE_CONFIRM_DELETE_SLOT, selected_slot_action(fe));
                } else {
                    fe->slot_scroll += ctrl == 2 ? -1 : 1;
                    if (fe->hover_index >= 100)
                        fe->hover_index = -1;
                    fe_reconcile_slot_focus(fe);
                    fe_push_sfx(fe, INQ_FE_SFX_CLICK);
                }
            }
        } else if (inq_fe_rect_contains(inq_fe_main_btn_rect(fe, sidebar, fit), cmd->x, cmd->y)) {
            change_screen(fe, INQ_FE_MAIN, sidebar);
        }
        return true;
    }
    case INQ_CMD_SCROLL: {
        int32_t next_scroll = inq_fe_clamp_i32((int64_t)fe->slot_scroll - cmd->dy, 0,
                                             inq_fe_slot_max_scroll(fe));
        if (next_scroll != fe->slot_scroll) {
            fe->slot_scroll = next_scroll;
            if (fe->hover_index >= 100)
                fe->hover_index = -1;
        }
        fe_reconcile_slot_focus(fe);
        return true;
    }
    case INQ_CMD_MENU_NAV:
        if (cmd->dy != 0) {
            if (rows > 0) {
                fe->slot_selected = inq_fe_clamp_i32((int64_t)fe->slot_selected + cmd->dy,
                                                    0, rows - 1);
                if (fe->slot_selected < fe->slot_scroll)
                    fe->slot_scroll = fe->slot_selected;
                else if (fe->slot_selected >= fe->slot_scroll + FE_SLOT_VISIBLE_ROWS)
                    fe->slot_scroll = fe->slot_selected - FE_SLOT_VISIBLE_ROWS + 1;
            }
            fe->focus_index = 0;
            fe->hover_index = -1;
            return true;
        }
        if (cmd->dx == 0)
            return true;
        break;
    case INQ_CMD_SCREEN_NEXT_TAB:
    case INQ_CMD_SCREEN_PREV_TAB:
        break;
    case INQ_CMD_MENU_CONFIRM:
        if (fe->focus_index == 1 && inq_fe_slot_ctrl_enabled(fe, 1))
            prompt_slot_action(fe, FE_CONFIRM_DELETE_SLOT, selected_slot_action(fe));
        else
            activate_slot(fe, out_action);
        return true;
    case INQ_CMD_MENU_CANCEL:
    case INQ_CMD_PAUSE_TOGGLE:
    case INQ_CMD_SECONDARY_ACTION:
        change_screen(fe, INQ_FE_MAIN, sidebar);
        return true;
    default:
        return false;
    }

    if (inq_fe_slot_ctrl_enabled(fe, 1)) {
        fe->focus_index = fe->focus_index == 1 ? 0 : 1;
        fe->hover_index = -1;
    } else {
        fe->focus_index = 0;
    }
    return true;
}

bool inq_frontend_apply_cmd(struct inq_frontend *fe, const struct inq_input_cmd *cmd,
                            uint32_t vw, uint32_t vh, struct inq_fe_action *out_action)
{
    static const struct {
        int32_t count;
        struct inq_rect_i32 (*rect)(const struct inq_frontend *, int32_t, struct inq_rect_i32);
    } menus[] = {
        [INQ_FE_MAIN] = {7, inq_fe_main_btn_rect},
        [INQ_FE_DIFFICULTY] = {3, inq_fe_diff_btn_rect},
        [INQ_FE_SELECT_PLAYER] = {4, inq_fe_select_btn_rect},
        [INQ_FE_ATTRIB] = {20, inq_fe_attrib_ctrl_rect},
        [INQ_FE_OPTIONS] = {3, inq_fe_options_ctrl_rect}
    };
    struct inq_fe_action dummy = {0};
    if (!out_action)
        out_action = &dummy;
    *out_action = (struct inq_fe_action){0};
    if (!fe || !cmd || fe->screen == INQ_FE_NONE)
        return false;
    struct inq_rect_i32 fit = inq_fe_calc_menu_fit(vw, vh);
    if ((cmd->kind == INQ_CMD_PRIMARY_ACTION || cmd->kind == INQ_CMD_SECONDARY_ACTION) &&
        !(cmd->param & 1u))
        return false;
    if (fe->confirm_kind != FE_CONFIRM_NONE)
        return apply_confirm_cmd(fe, cmd, fit, out_action);

    if (fe->screen == INQ_FE_DIFFICULTY) {
        if (cmd->kind == INQ_CMD_TEXT_CHAR && (cmd->param == 'e' || cmd->param == 'E')) {
            fe->draft.eternal_enabled = !fe->draft.eternal_enabled;
            return true;
        }
        if (cmd->kind == INQ_CMD_PRIMARY_ACTION) {
            int32_t ctrl = hit_test(fe, cmd, fit, 5, inq_fe_diff_eternal_rect);
            if (ctrl >= 0) {
                switch (ctrl) {
                case 0: fe->draft.eternal_enabled = !fe->draft.eternal_enabled; break;
                case 1: fe->draft.eternal_tier = (fe->draft.eternal_tier + 1u) % 3u; break;
                case 2: fe->draft.eternal_players = fe->draft.eternal_players % 8u + 1u; break;
                case 3: fe->draft.eternal_iron = !fe->draft.eternal_iron; break;
                case 4: {
#ifdef _WIN32
                    uint64_t seed = fe_seed_clock_bits() ^ fe->draft.eternal_seed;
#else
                    struct timespec ts = {0};
                    (void)timespec_get(&ts, TIME_UTC);
                    uint64_t seed = (uint64_t)ts.tv_sec ^ ((uint64_t)ts.tv_nsec << 32) ^ fe->draft.eternal_seed;
#endif
                    seed += UINT64_C(0x9e3779b97f4a7c15);
                    seed = (seed ^ (seed >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
                    seed = (seed ^ (seed >> 27)) * UINT64_C(0x94d049bb133111eb);
                    fe->draft.eternal_seed = (seed ^ (seed >> 31)) | 1u;
                    break;
                }
                }
                fe_push_sfx(fe, INQ_FE_SFX_CLICK);
                return true;
            }
        }
    }

    int32_t step = cmd->dy ? cmd->dy : cmd->dx;
    if (options_subscreen(fe->screen))
        return apply_options_subscreen_cmd(fe, cmd, fit, step, out_action);
    if (fe->screen == INQ_FE_LOAD_GAME || fe->screen == INQ_FE_SAVE_GAME)
        return apply_slot_screen_cmd(fe, cmd, fit, out_action);
    if (fe->screen == INQ_FE_CREDITS)
        return apply_credits_cmd(fe, cmd, fit, step);
    if ((size_t)fe->screen >= sizeof menus / sizeof menus[0])
        return false;

    bool main = fe->screen == INQ_FE_MAIN;
    bool attrib = fe->screen == INQ_FE_ATTRIB;
    bool options = fe->screen == INQ_FE_OPTIONS;
    int32_t count = menus[fe->screen].count;
    int32_t idx = fe->focus_index;
    if (cmd->kind == INQ_CMD_CURSOR_MOVE || cmd->kind == INQ_CMD_PRIMARY_ACTION)
        idx = hit_test(fe, cmd, fit, count, menus[fe->screen].rect);
    bool enabled = idx >= 0 && idx < count && (!main || inq_fe_main_btn_enabled(fe, idx));
    switch (cmd->kind) {
    case INQ_CMD_CURSOR_MOVE:
        fe->hover_index = idx;
        if (enabled)
            fe->focus_index = idx;
        return true;
    case INQ_CMD_SCREEN_PREV_TAB:
    case INQ_CMD_SCREEN_NEXT_TAB:
        if (!attrib)
            return false;
        step = cmd->dy ? cmd->dy : (cmd->kind == INQ_CMD_SCREEN_PREV_TAB ? -1 : 1);
        /* fall through */
    case INQ_CMD_MENU_NAV:
        if (attrib && cmd->kind == INQ_CMD_MENU_NAV && !cmd->dy && cmd->dx &&
            idx >= 0 && idx < 12) {
            fe->hover_index = -1;
            activate_attrib(fe, idx < 10 ? idx % 5 + (step < 0 ? 5 : 0)
                                        : (step < 0 ? 10 : 11), out_action);
        } else if (step) {
            for (int32_t i = 0; i < count; ++i) {
                idx = ((idx % count + step % count) % count + count) % count;
                if (!main || inq_fe_main_btn_enabled(fe, idx)) {
                    fe->focus_index = idx;
                    fe->hover_index = -1;
                    break;
                }
            }
        }
        return true;
    case INQ_CMD_PRIMARY_ACTION:
    case INQ_CMD_MENU_CONFIRM:
        if (options && idx < 0 && cmd->kind == INQ_CMD_PRIMARY_ACTION &&
            inq_fe_rect_contains(inq_fe_main_btn_rect(fe, 4, fit), cmd->x, cmd->y)) {
            change_screen(fe, INQ_FE_MAIN, 4);
            return true;
        }
        if (!enabled)
            return true;
        if (main) {
            activate_main(fe, idx, out_action);
        } else if (attrib) {
            activate_attrib(fe, idx, out_action);
        } else if (options) {
            activate_options(fe, idx);
        } else if (fe->screen == INQ_FE_DIFFICULTY) {
            fe->draft.difficulty = (uint8_t)idx;
            change_screen(fe, INQ_FE_SELECT_PLAYER, (int32_t)fe->draft.player_class);
        } else if (idx < 3) {
            if (!fe->draft_ready || (enum inq_player_class)idx != fe->draft.player_class)
                fe_reset_draft_for_class(fe, (enum inq_player_class)idx);
            fe->draft_ready = true;
            change_screen(fe, INQ_FE_ATTRIB, 0);
        } else {
            change_screen(fe, INQ_FE_DIFFICULTY, (int32_t)fe->draft.difficulty);
        }
        return true;
    case INQ_CMD_SECONDARY_ACTION:
        if (main || attrib || options)
            return false;
        /* fall through */
    case INQ_CMD_MENU_CANCEL:
    case INQ_CMD_PAUSE_TOGGLE:
        if (main)
            out_action->kind = fe->has_active_world ? INQ_FE_ACT_RESUME : INQ_FE_ACT_QUIT;
        else if (attrib)
            change_screen(fe, INQ_FE_SELECT_PLAYER, (int32_t)fe->draft.player_class);
        else if (options)
            change_screen(fe, INQ_FE_MAIN, 4);
        else if (fe->screen == INQ_FE_SELECT_PLAYER)
            change_screen(fe, INQ_FE_DIFFICULTY, (int32_t)fe->draft.difficulty);
        else
            change_screen(fe, INQ_FE_MAIN, fe->has_active_world ? 1 : 0);
        return true;
    case INQ_CMD_TEXT_CHAR:
        if (!attrib)
            return false;
        (void)fe_name_edit_append_cp(fe, cmd->param);
        return true;
    case INQ_CMD_TEXT_BACKSPACE:
        if (attrib)
            fe_name_edit_pop_cp(fe);
        return attrib;
    case INQ_CMD_TEXT_CLEAR:
        if (attrib)
            (void)fe_name_edit_set(fe, "");
        return attrib;
    default:
        return false;
    }
}
