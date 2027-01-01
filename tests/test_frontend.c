/* SPDX-License-Identifier: GPL-3.0-or-later */

#if defined(__linux__)
#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif

#include "input/input.h"
#include "endgame/endgame.h"
#include "ui/eternal_hub.h"
#include "ui/frontend_priv.h"

#include <SDL.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__linux__)
#include <sys/stat.h>
#include <unistd.h>
#endif

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "%s:%d: %s failed\n", __func__, __LINE__, #condition); \
        goto cleanup; \
    } \
} while (0)

enum { WIDTH = 800, HEIGHT = 600, MOUNTED_FRAMES = 9 + INQ_CLASS_COUNT * (1 + 4) };

static struct inq_fe_action apply(struct inq_frontend *fe, struct inq_input_cmd cmd)
{
    struct inq_fe_action action = {0};
    inq_frontend_apply_cmd(fe, &cmd, WIDTH, HEIGHT, &action);
    return action;
}

static struct inq_fe_action send(struct inq_frontend *fe, enum inq_cmd_kind kind,
                                 int32_t dy, uint32_t param)
{
    return apply(fe, (struct inq_input_cmd){.kind = kind, .dy = dy, .param = param});
}

static struct inq_fe_action activate(struct inq_frontend *fe, int32_t step)
{
    if (step)
        send(fe, INQ_CMD_MENU_NAV, step, 0u);
    return send(fe, INQ_CMD_MENU_CONFIRM, 0, 0u);
}

static struct inq_fe_action point(struct inq_frontend *fe, enum inq_cmd_kind kind,
                                 struct inq_rect_i32 rect)
{
    return apply(fe, (struct inq_input_cmd){
        .kind = kind, .x = rect.x + rect.w / 2, .y = rect.y + rect.h / 2, .param = 1u
    });
}

static void clear_name(struct inq_frontend *fe)
{
    send(fe, INQ_CMD_TEXT_CLEAR, 0, 0u);
}

static void set_name(struct inq_frontend *fe, const char *s)
{
    clear_name(fe);
    /* Test fixtures are valid UTF-8. */
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        uint32_t cp = *p++;
        if (cp >= 0x80u) {
            size_t remaining = cp < 0xe0u ? 1u : cp < 0xf0u ? 2u : 3u;
            cp &= 0x7fu >> (remaining + 1u);
            while (remaining-- > 0u)
                cp = (cp << 6) | (*p++ & 0x3fu);
        }
        send(fe, INQ_CMD_TEXT_CHAR, 0, cp);
    }
}

static bool frame(struct inq_frontend *fe, struct inq_sw_fb *fb,
                  uint32_t min_count, uint64_t *digests, size_t index)
{
    static struct inq_scene scene;
    inq_frontend_render(fe, &scene, fb->w, fb->h, 0, 0);
    inq_scene_sort(&scene);
    bool ok = scene.count >= min_count && scene.overflow_count == 0u &&
              inq_sw_fb_render_scene(fb, &scene);
    inq_frontend_end_frame(fe);
    if (!ok)
        return false;
    digests[index] = inq_sw_fb_digest(fb);
    for (size_t i = 0; i < index; ++i)
        if (digests[index] == digests[i])
            return false;
    return true;
}

static struct inq_fe_action options_click(struct inq_frontend *fe, int32_t ctrl)
{
    struct inq_rect_i32 fit = inq_fe_calc_menu_fit(WIDTH, HEIGHT);
    struct inq_rect_i32 rect = fe->screen == INQ_FE_OPTIONS
        ? inq_fe_options_ctrl_rect(fe, ctrl, fit)
        : inq_fe_opt_sub_ctrl_rect(fe, fe->screen, ctrl, fit);
    return point(fe, INQ_CMD_PRIMARY_ACTION, rect);
}

static bool options_equal(const struct inq_fe_options *a, const struct inq_fe_options *b)
{
    if (a->width != b->width || a->height != b->height || a->fullscreen != b->fullscreen ||
        a->display_filter != b->display_filter || a->crt_scanlines != b->crt_scanlines ||
        a->enhanced_gfx != b->enhanced_gfx || a->brightness != b->brightness ||
        a->readable_dialogue != b->readable_dialogue ||
        a->curved_screen != b->curved_screen || a->stretch_fill != b->stretch_fill ||
        a->borders != b->borders)
        return false;
    for (int32_t row = 0; row < FE_OPT_AUDIO_COUNT; ++row) {
        if (inq_fe_opt_audio_row_volume(a, row) != inq_fe_opt_audio_row_volume(b, row))
            return false;
    }
    return true;
}

static bool check_audio_row(struct inq_frontend *fe, struct inq_sw_fb *fb,
                            int32_t row, uint32_t initial)
{
    struct inq_rect_i32 fit = inq_fe_calc_menu_fit(WIDTH, HEIGHT);
    int32_t vis = row - fe->opt_scroll;
    struct inq_rect_i32 left = inq_fe_opt_audio_btn_rect(fe, vis, 0, fit);
    struct inq_rect_i32 right = inq_fe_opt_audio_btn_rect(fe, vis, 1, fit);
    struct inq_rect_i32 track = inq_fe_opt_audio_btn_rect(fe, vis, 2, fit);
    struct inq_rect_i32 thumb0 = inq_fe_opt_audio_thumb_rect(fe, vis, 0u, fit);
    struct inq_rect_i32 thumb100 = inq_fe_opt_audio_thumb_rect(fe, vis, 100u, fit);
    const struct inq_rect_i32 thumbs[] = {thumb0, thumb100};
    for (size_t i = 0u; i < sizeof thumbs / sizeof thumbs[0]; ++i) {
        struct inq_rect_i32 thumb = thumbs[i];
        CHECK(thumb.w > 0 && thumb.h > 0);
        CHECK(thumb.x >= track.x && thumb.y >= track.y &&
              (int64_t)thumb.x + thumb.w <= (int64_t)track.x + track.w &&
              (int64_t)thumb.y + thumb.h <= (int64_t)track.y + track.h);
    }
    int32_t y = track.y + (int32_t)track.h / 2;
    const struct inq_input_cmd cmds[] = {
        {.kind = INQ_CMD_PRIMARY_ACTION, .param = 1u,
         .x = left.x + (int32_t)left.w / 2, .y = left.y + (int32_t)left.h / 2},
        {.kind = INQ_CMD_PRIMARY_ACTION, .param = 1u,
         .x = right.x + (int32_t)right.w / 2, .y = right.y + (int32_t)right.h / 2},
        {.kind = INQ_CMD_PRIMARY_ACTION, .param = 1u, .x = track.x, .y = y},
        {.kind = INQ_CMD_PRIMARY_ACTION, .param = 1u,
         .x = track.x + (int32_t)track.w / 2, .y = y},
        {.kind = INQ_CMD_PRIMARY_ACTION, .param = 1u,
         .x = track.x + (int32_t)track.w - 1, .y = y},
        {.kind = INQ_CMD_MENU_NAV, .dx = -1},
        {.kind = INQ_CMD_MENU_NAV, .dx = 1}
    };
    const uint32_t expected[] = {initial - 10u, initial, 0u, 50u, 100u, 90u, 100u};
    uint64_t digests[2];
    CHECK(inq_fe_opt_audio_row_volume(&fe->opt_draft, row) == initial);
    CHECK(frame(fe, fb, 1u, digests, 0u));
    for (size_t i = 0; i < sizeof cmds / sizeof cmds[0]; ++i) {
        uint64_t hash = inq_frontend_visual_hash(fe);
        struct inq_fe_options previous = fe->opt_draft;
        struct inq_fe_action action = apply(fe, cmds[i]);
        CHECK(action.kind == INQ_FE_ACT_OPTIONS_CHANGED);
        CHECK(inq_fe_opt_audio_row_volume(&action.options, row) == expected[i]);
        CHECK(options_equal(&action.options, &fe->opt_draft));
        for (int32_t other = 0; other < FE_OPT_AUDIO_COUNT; ++other) {
            if (other != row)
                CHECK(inq_fe_opt_audio_row_volume(&action.options, other) ==
                      inq_fe_opt_audio_row_volume(&previous, other));
        }
        CHECK(inq_frontend_visual_hash(fe) != hash);
        CHECK(frame(fe, fb, 1u, digests, 1u));
        digests[0] = digests[1];
    }

    struct inq_fe_action action = point(fe, INQ_CMD_PRIMARY_ACTION, thumb100);
    CHECK(action.kind == INQ_FE_ACT_NONE);
    CHECK(inq_fe_opt_audio_row_volume(&fe->opt_draft, row) == 100u);
    action = point(fe, INQ_CMD_PRIMARY_ACTION, thumb0);
    CHECK(action.kind == INQ_FE_ACT_OPTIONS_CHANGED);
    CHECK(inq_fe_opt_audio_row_volume(&fe->opt_draft, row) == 0u);
    struct inq_rect_i32 thumb50 = inq_fe_opt_audio_thumb_rect(fe, vis, 50u, fit);
    action = point(fe, INQ_CMD_PRIMARY_ACTION, thumb50);
    CHECK(action.kind == INQ_FE_ACT_OPTIONS_CHANGED);
    CHECK(inq_fe_opt_audio_row_volume(&fe->opt_draft, row) == 50u);
    action = point(fe, INQ_CMD_PRIMARY_ACTION, thumb100);
    CHECK(action.kind == INQ_FE_ACT_OPTIONS_CHANGED);
    CHECK(inq_fe_opt_audio_row_volume(&fe->opt_draft, row) == 100u);
    return true;

cleanup:
    return false;
}

static bool check_controls_rows(struct inq_frontend *fe, struct inq_rect_i32 fit)
{
    static struct inq_scene scene;
    inq_frontend_render(fe, &scene, WIDTH, HEIGHT, 0, 0);
    inq_frontend_end_frame(fe);
    for (int32_t vis = 0; vis < FE_OPT_CONTROLS_VISIBLE; ++vis) {
        struct inq_rect_i32 row = inq_fe_opt_controls_row_rect(fe, vis, fit);
        uint32_t i = 0;
        for (; i < scene.count; ++i) {
            const struct inq_draw_cmd *cmd = &scene.cmds[i];
            struct inq_rect_i32 dst = cmd->dst;
            if ((cmd->kind == INQ_DRAW_RECT || cmd->kind == INQ_DRAW_SPRITE) &&
                cmd->layer == 1 && cmd->y_sort_key == 2 && dst.w > 0u && dst.h > 0u &&
                inq_fe_rect_contains(row, dst.x, dst.y) &&
                (int64_t)dst.x + dst.w <= (int64_t)row.x + row.w &&
                (int64_t)dst.y + dst.h <= (int64_t)row.y + row.h)
                break;
        }
        CHECK(i < scene.count);
    }
    return true;

cleanup:
    return false;
}

static bool check_controls_scroll(struct inq_frontend *fe, struct inq_sw_fb *fb)
{
    const struct {
        enum inq_cmd_kind kind;
        int32_t step;
        int32_t scroll;
    } moves[] = {
        {INQ_CMD_SCROLL, 1, 0}, {INQ_CMD_MENU_NAV, -1, 0},
        {INQ_CMD_PRIMARY_ACTION, 1, 0},
        {INQ_CMD_SCROLL, -1, 1}, {INQ_CMD_MENU_NAV, 1, 2},
        {INQ_CMD_PRIMARY_ACTION, 2, 5}, {INQ_CMD_PRIMARY_ACTION, 1, 2},
        {INQ_CMD_MENU_NAV, -1, 1}, {INQ_CMD_SCROLL, 1, 0},
        {INQ_CMD_PRIMARY_ACTION, 2, 3}, {INQ_CMD_PRIMARY_ACTION, 2, 6},
        {INQ_CMD_PRIMARY_ACTION, 2, 9}, {INQ_CMD_PRIMARY_ACTION, 2, 12},
        {INQ_CMD_PRIMARY_ACTION, 2, 14}, {INQ_CMD_PRIMARY_ACTION, 2, 14},
        {INQ_CMD_SCROLL, -1, 14}, {INQ_CMD_MENU_NAV, 1, 14}
    };
    uint64_t digests[2];
    CHECK(fe->opt_scroll == 0);
    if (fb)
        CHECK(frame(fe, fb, 1u, digests, 0u));
    for (size_t i = 0; i < sizeof moves / sizeof moves[0]; ++i) {
        int32_t previous = fe->opt_scroll;
        uint64_t hash = inq_frontend_visual_hash(fe);
        struct inq_fe_action action = moves[i].kind == INQ_CMD_PRIMARY_ACTION
            ? options_click(fe, moves[i].step)
            : send(fe, moves[i].kind, moves[i].step, 0u);
        CHECK(action.kind == INQ_FE_ACT_NONE);
        CHECK(fe->opt_scroll == moves[i].scroll);
        if (previous != fe->opt_scroll) {
            CHECK(inq_frontend_visual_hash(fe) != hash);
            if (fb) {
                CHECK(frame(fe, fb, 1u, digests, 1u));
                digests[0] = digests[1];
            }
        }
    }
    return true;

cleanup:
    return false;
}

static bool check_options(struct inq_frontend *fe, struct inq_sw_fb *fb,
                          struct inq_rect_i32 fit)
{
    const struct inq_rect_i32 sidebar = inq_fe_main_btn_rect(fe, 4, fit);
    struct inq_fe_options opts, committed;
    inq_fe_options_defaults(&opts);
    CHECK(opts.fullscreen && opts.enhanced_gfx && opts.readable_dialogue && opts.brightness == 100u);
    CHECK(!opts.camera_lookahead && opts.floating_combat_text && opts.combat_feedback_fx);
    CHECK(!opts.loot_labels && !opts.corner_minimap);
    CHECK(opts.master_volume == 80u && opts.music_volume == 70u && opts.sfx_volume == 80u);
    CHECK(opts.ambient_volume == 100u && opts.ambient_ogg_volume == 100u &&
          opts.player_volume == 100u && opts.npc_volume == 100u &&
          opts.other_volume == 100u && opts.ui_volume == 100u);
    inq_frontend_set_options(fe, &opts);

    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, sidebar).kind == INQ_FE_ACT_NONE);
    CHECK(fe->screen == INQ_FE_OPTIONS);
    CHECK(inq_frontend_pop_sfx(fe) == INQ_FE_SFX_CLICK);
    CHECK(send(fe, INQ_CMD_MENU_CANCEL, 0, 0u).kind == INQ_FE_ACT_NONE);
    CHECK(fe->screen == INQ_FE_MAIN && fe->focus_index == 4);
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, sidebar).kind == INQ_FE_ACT_NONE);
    CHECK(fe->screen == INQ_FE_OPTIONS);

    for (int32_t cancel = 0; cancel < 2; ++cancel) {
        CHECK(options_click(fe, 0).kind == INQ_FE_ACT_NONE);
        CHECK(fe->screen == INQ_FE_OPTIONS_VIDEO);
        const struct inq_rect_i32 preset = inq_fe_opt_video_row_rect(fe, 1, fit);
        const struct inq_rect_i32 fullscreen = inq_fe_opt_video_row_rect(fe, 6, fit);
        uint64_t digests[4];
        CHECK(inq_fe_opt_video_row_count(fe) == 20);
        CHECK(frame(fe, fb, 1u, digests, 0u));
        CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, preset).kind == INQ_FE_ACT_NONE);
        CHECK(fe->opt_draft.width == 1024u && fe->opt_draft.height == 768u);
        CHECK(frame(fe, fb, 1u, digests, 1u));
        CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, fullscreen).kind == INQ_FE_ACT_NONE);
        CHECK(!fe->opt_draft.fullscreen);
        CHECK(frame(fe, fb, 1u, digests, 2u));
        CHECK(point(fe, INQ_CMD_CURSOR_MOVE, preset).kind == INQ_FE_ACT_NONE);
        CHECK(frame(fe, fb, 1u, digests, 3u));
        struct inq_fe_action action = cancel == 0 ? options_click(fe, 0)
            : send(fe, INQ_CMD_MENU_CANCEL, 0, 0u);
        CHECK(action.kind == INQ_FE_ACT_NONE);
        CHECK(fe->screen == INQ_FE_OPTIONS && fe->focus_index == 0);
        inq_frontend_get_options(fe, &committed);
        CHECK(options_equal(&committed, &opts) && options_equal(&fe->opt_draft, &opts));
    }

    opts.width = 1366u;
    opts.height = 768u;
    opts.fullscreen = true;
    inq_frontend_set_options(fe, &opts);
    CHECK(options_click(fe, 0).kind == INQ_FE_ACT_NONE);
    CHECK(fe->screen == INQ_FE_OPTIONS_VIDEO && fe->opt_selected == 6);
    CHECK(inq_fe_opt_video_row_count(fe) == 21);
    uint32_t width, height;
    bool fullscreen;
    CHECK(inq_fe_opt_video_row_value(fe, 6, &width, &height, &fullscreen));
    CHECK(width == opts.width && height == opts.height && !fullscreen);
    CHECK(inq_fe_opt_video_row_value(fe, 7, NULL, NULL, &fullscreen) && fullscreen);

    static struct inq_scene scene;
    inq_frontend_render(fe, &scene, WIDTH, HEIGHT, 0, 0);
    inq_frontend_end_frame(fe);
    struct inq_rect_i32 custom = inq_fe_opt_video_row_rect(fe, 6, fit);
    unsigned glyphs = 0u;
    for (uint32_t i = 0; i < scene.count; ++i) {
        const struct inq_draw_cmd *cmd = &scene.cmds[i];
        if (cmd->kind == INQ_DRAW_SPRITE && cmd->layer == 1 && cmd->y_sort_key == 2 &&
            inq_fe_rect_contains(custom, cmd->dst.x, cmd->dst.y)) {
            CHECK(!cmd->has_clip);
            CHECK((int64_t)cmd->dst.x + cmd->dst.w <= (int64_t)custom.x + custom.w);
            CHECK((int64_t)cmd->dst.y + cmd->dst.h <= (int64_t)custom.y + custom.h);
            ++glyphs;
        }
    }
    CHECK(glyphs == 8u);
    uint64_t custom_digest;
    CHECK(frame(fe, fb, 1u, &custom_digest, 0u) && custom_digest != 0u);
    CHECK(send(fe, INQ_CMD_MENU_NAV, 1, 0u).kind == INQ_FE_ACT_NONE);
    CHECK(send(fe, INQ_CMD_MENU_NAV, 1, 0u).kind == INQ_FE_ACT_NONE);
    CHECK(fe->opt_selected == 8 && fe->opt_scroll > 0);
    const enum inq_display_filter filters[] = {
        INQ_FILTER_SHARP, INQ_FILTER_INTEGER, INQ_FILTER_XBR, INQ_FILTER_HD, INQ_FILTER_LINEAR
    };
    for (size_t i = 0; i < sizeof filters / sizeof filters[0]; ++i) {
        CHECK(send(fe, INQ_CMD_MENU_CONFIRM, 0, 0u).kind == INQ_FE_ACT_NONE);
        CHECK(fe->opt_draft.display_filter == filters[i]);
    }
    CHECK(apply(fe, (struct inq_input_cmd){.kind = INQ_CMD_MENU_NAV, .dx = -1}).kind ==
          INQ_FE_ACT_NONE && fe->opt_draft.display_filter == INQ_FILTER_HD);
    CHECK(activate(fe, 1).kind == INQ_FE_ACT_NONE && !fe->opt_draft.enhanced_gfx);
    CHECK(activate(fe, 0).kind == INQ_FE_ACT_NONE && fe->opt_draft.enhanced_gfx);
    CHECK(activate(fe, 0).kind == INQ_FE_ACT_NONE && !fe->opt_draft.enhanced_gfx);
    CHECK(activate(fe, 1).kind == INQ_FE_ACT_NONE && fe->opt_draft.crt_scanlines);
    CHECK(activate(fe, 1).kind == INQ_FE_ACT_NONE && fe->opt_draft.curved_screen);
    CHECK(activate(fe, 1).kind == INQ_FE_ACT_NONE && fe->opt_draft.borders == INQ_BORDERS_ART);
    CHECK(send(fe, INQ_CMD_MENU_CONFIRM, 0, 0u).kind == INQ_FE_ACT_NONE &&
          fe->opt_draft.borders == INQ_BORDERS_OFF);
    CHECK(send(fe, INQ_CMD_MENU_CONFIRM, 0, 0u).kind == INQ_FE_ACT_NONE &&
          fe->opt_draft.borders == INQ_BORDERS_TOUCH);
    CHECK(send(fe, INQ_CMD_MENU_CONFIRM, 0, 0u).kind == INQ_FE_ACT_NONE);
    CHECK(activate(fe, 1).kind == INQ_FE_ACT_NONE && fe->opt_draft.stretch_fill);
    CHECK(activate(fe, 1).kind == INQ_FE_ACT_NONE && fe->opt_draft.camera_lookahead);
    while (fe->opt_selected < inq_fe_opt_video_row_count(fe) - 2)
        CHECK(send(fe, INQ_CMD_MENU_NAV, 1, 0u).kind == INQ_FE_ACT_NONE);
    CHECK(activate(fe, 0).kind == INQ_FE_ACT_NONE && fe->opt_draft.brightness == 95u);
    CHECK(activate(fe, 1).kind == INQ_FE_ACT_NONE && !fe->opt_draft.readable_dialogue);
    opts.brightness = 95u;
    opts.readable_dialogue = false;
    opts.display_filter = INQ_FILTER_HD;
    opts.enhanced_gfx = false;
    opts.crt_scanlines = true;
    opts.curved_screen = true;
    opts.stretch_fill = true;
    opts.camera_lookahead = true;
    opts.borders = INQ_BORDERS_ART;
    struct inq_fe_action action = options_click(fe, 1);
    CHECK(action.kind == INQ_FE_ACT_OPTIONS_APPLY && options_equal(&action.options, &opts));
    CHECK(action.options.camera_lookahead);
    inq_frontend_get_options(fe, &committed);
    CHECK(options_equal(&committed, &opts));
    CHECK(committed.camera_lookahead);
    CHECK(options_click(fe, 0).kind == INQ_FE_ACT_NONE);
    CHECK(options_click(fe, 2).kind == INQ_FE_ACT_NONE);
    inq_frontend_get_options(fe, &committed);
    CHECK(options_equal(&committed, &opts));
    inq_fe_options_defaults(&opts);
    CHECK(options_equal(&fe->opt_draft, &opts));
    action = options_click(fe, 1);
    CHECK(action.kind == INQ_FE_ACT_OPTIONS_APPLY && options_equal(&action.options, &opts));
    CHECK(fe->screen == INQ_FE_OPTIONS && fe->focus_index == 0);
    inq_frontend_get_options(fe, &committed);
    CHECK(options_equal(&committed, &opts));

    opts.width = 1024u;
    opts.height = 768u;
    opts.fullscreen = true;
    opts.music_volume = 50u;
    opts.ambient_ogg_volume = 50u;
    opts.sfx_volume = 50u;
    opts.master_volume = 50u;
    inq_frontend_set_options(fe, &opts);
    const enum inq_cmd_kind audio_exit[] = {
        INQ_CMD_PRIMARY_ACTION, INQ_CMD_MENU_CANCEL, INQ_CMD_SECONDARY_ACTION
    };
    for (size_t i = 0; i < sizeof audio_exit / sizeof audio_exit[0]; ++i) {
        CHECK(options_click(fe, 1).kind == INQ_FE_ACT_NONE);
        CHECK(fe->screen == INQ_FE_OPTIONS_AUDIO && fe->opt_scroll == 0);
        CHECK(check_audio_row(fe, fb, 0, 50u));
        action = audio_exit[i] == INQ_CMD_PRIMARY_ACTION ? options_click(fe, 0)
            : send(fe, audio_exit[i], 0, 1u);
        CHECK(action.kind == INQ_FE_ACT_OPTIONS_CHANGED && options_equal(&action.options, &opts));
        CHECK(fe->screen == INQ_FE_OPTIONS && fe->focus_index == 1);
        inq_frontend_get_options(fe, &committed);
        CHECK(options_equal(&committed, &opts) && options_equal(&fe->opt_draft, &opts));
    }

    CHECK(options_click(fe, 1).kind == INQ_FE_ACT_NONE);
    CHECK(fe->screen == INQ_FE_OPTIONS_AUDIO && fe->opt_scroll == 0);
    for (int32_t row = 0; row < 6; ++row)
        CHECK(check_audio_row(fe, fb, row, inq_fe_opt_audio_row_volume(&opts, row)));

    CHECK(send(fe, INQ_CMD_SCROLL, -1, 0u).kind == INQ_FE_ACT_NONE);
    CHECK(fe->opt_scroll == 1);
    CHECK(check_audio_row(fe, fb, 6, 50u));
    CHECK(send(fe, INQ_CMD_MENU_NAV, 1, 0u).kind == INQ_FE_ACT_NONE);
    CHECK(fe->opt_scroll == 2 && fe->opt_selected == 7);
    CHECK(check_audio_row(fe, fb, 7, 50u));
    CHECK(options_click(fe, 4).kind == INQ_FE_ACT_NONE);
    CHECK(fe->opt_scroll == 3);
    CHECK(check_audio_row(fe, fb, 8, 50u));
    const struct inq_fe_options defaults = {
        .width = 1024u, .height = 768u, .fullscreen = true, .enhanced_gfx = true,
        .readable_dialogue = true, .brightness = 100u,
        .music_volume = 70u, .ambient_volume = 100u, .player_volume = 100u,
        .npc_volume = 100u, .other_volume = 100u, .ui_volume = 100u,
        .ambient_ogg_volume = 100u, .sfx_volume = 80u, .master_volume = 80u
    };
    action = options_click(fe, 2);
    CHECK(action.kind == INQ_FE_ACT_OPTIONS_CHANGED);
    CHECK(options_equal(&action.options, &defaults) && options_equal(&fe->opt_draft, &defaults));
    inq_frontend_get_options(fe, &committed);
    CHECK(options_equal(&committed, &opts));
    action = options_click(fe, 1);
    CHECK(action.kind == INQ_FE_ACT_OPTIONS_APPLY && options_equal(&action.options, &defaults));
    CHECK(fe->screen == INQ_FE_OPTIONS && fe->focus_index == 1);
    inq_frontend_get_options(fe, &committed);
    CHECK(options_equal(&committed, &defaults));

    const enum inq_cmd_kind controls_exit[] = {
        INQ_CMD_PRIMARY_ACTION, INQ_CMD_MENU_CONFIRM, INQ_CMD_MENU_CANCEL, INQ_CMD_SECONDARY_ACTION
    };
    for (size_t i = 0; i < sizeof controls_exit / sizeof controls_exit[0]; ++i) {
        CHECK(options_click(fe, 2).kind == INQ_FE_ACT_NONE);
        CHECK(fe->screen == INQ_FE_OPTIONS_CONTROLS && fe->opt_scroll == 0);
        if (i == 0u) {
            CHECK(check_controls_rows(fe, fit));
            CHECK(check_controls_scroll(fe, fb));
        }
        action = controls_exit[i] == INQ_CMD_PRIMARY_ACTION ? options_click(fe, 0)
            : send(fe, controls_exit[i], 0, 1u);
        CHECK(action.kind == INQ_FE_ACT_NONE);
        CHECK(fe->screen == INQ_FE_OPTIONS && fe->focus_index == 2);
    }
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, sidebar).kind == INQ_FE_ACT_NONE);
    CHECK(fe->screen == INQ_FE_MAIN && fe->focus_index == 4);
    while (inq_frontend_pop_sfx(fe) != INQ_FE_SFX_NONE)
        ;
    return true;

cleanup:
    return false;
}

static int test_class_animation(void)
{
    const uint64_t ms = UINT64_C(1000000);
    const uint64_t start = 1000u * ms;
    struct inq_ani_frame idle[] = {{.delay_ms = 80}, {.delay_ms = 120}};
    struct inq_ani_frame intro[] = {{.delay_ms = 30}, {.delay_ms = 70}};
    struct inq_ani anims[INQ_CLASS_COUNT * 2];
    struct inq_lgfx_widget widgets[INQ_CLASS_COUNT * 2] = {0};
    for (int32_t cls = 0; cls < INQ_CLASS_COUNT; ++cls) {
        size_t first = (size_t)cls * 2u;
        anims[first] = (struct inq_ani){.enabled = 1u, .frames = idle, .frame_count = 2u};
        anims[first + 1u] = (struct inq_ani){.enabled = 1u, .frames = intro, .frame_count = 2u};
        for (size_t j = 0; j < 2; ++j) {
            struct inq_lgfx_widget *widget = &widgets[first + j];
            widget->primary_anim_idx = (int32_t)(first + j);
            snprintf(widget->name, sizeof widget->name, "%s", inq_fe_select_figure_names[cls][j]);
        }
    }
    struct inq_frontend fe = {
        .has_gfx_select = true,
        .gfx_select = {
            .anims = anims, .anim_count = INQ_CLASS_COUNT * 2,
            .widgets = widgets, .widget_count = INQ_CLASS_COUNT * 2
        }
    };
    struct inq_rect_i32 fit = inq_fe_calc_menu_fit(WIDTH, HEIGHT);
    inq_frontend_open(&fe, INQ_FE_SELECT_PLAYER, false);

    for (int32_t cls = 0; cls < INQ_CLASS_COUNT; ++cls) {
        uint64_t t = start + (uint64_t)cls * 200u * ms;
        if (cls == INQ_CLASS_PRIEST) {
            point(&fe, INQ_CMD_CURSOR_MOVE, inq_fe_select_btn_rect(&fe, cls, fit));
        } else if (cls == INQ_CLASS_THIEF) {
            send(&fe, INQ_CMD_MENU_NAV, 1, 0u);
        }
        CHECK(inq_frontend_advance_animations(&fe, t) == t + 30u * ms);
        CHECK(fe.select_preview_class == cls && fe.select_intro_playing && fe.select_frames[cls] == 0u);
        uint64_t first = inq_frontend_visual_hash(&fe);
        CHECK(inq_frontend_advance_animations(&fe, t + 29u * ms) == t + 30u * ms);
        CHECK(inq_frontend_visual_hash(&fe) == first);
        CHECK(inq_frontend_advance_animations(&fe, t + 30u * ms) == t + 80u * ms);
        CHECK(fe.select_frames[cls] == 1u && inq_frontend_visual_hash(&fe) != first);
        CHECK(inq_frontend_advance_animations(&fe, t + 100u * ms) == t + 200u * ms);
        CHECK(!fe.select_intro_playing && fe.select_frames[cls] == 1u);
    }

    /* Returning to a class restarts its intro. Confirm still opens attributes. */
    point(&fe, INQ_CMD_CURSOR_MOVE, inq_fe_select_btn_rect(&fe, INQ_CLASS_PALADIN, fit));
    CHECK(inq_frontend_advance_animations(&fe, start + 600u * ms) == start + 630u * ms);
    CHECK(fe.select_intro_playing && fe.select_frames[INQ_CLASS_PALADIN] == 0u);
    CHECK(activate(&fe, 0).kind == INQ_FE_ACT_NONE);
    CHECK(fe.screen == INQ_FE_ATTRIB);
    CHECK(inq_frontend_advance_animations(&fe, start + 800u * ms) == UINT64_MAX);
    send(&fe, INQ_CMD_MENU_CANCEL, 0, 0u);
    CHECK(inq_frontend_advance_animations(&fe, start + 810u * ms) == start + 840u * ms);
    CHECK(fe.select_intro_playing && fe.select_frames[INQ_CLASS_PALADIN] == 0u);

    anims[1].enabled = 0u;
    CHECK(inq_frontend_advance_animations(&fe, start + 900u * ms) == start + 1010u * ms);
    CHECK(!fe.select_intro_playing && fe.select_frames[INQ_CLASS_PALADIN] == 1u);
    return EXIT_SUCCESS;

cleanup:
    return EXIT_FAILURE;
}

static int test_unit_frontend(void)
{
    struct inq_frontend *fe = inq_frontend_create("");
    struct inq_frontend *long_fe = NULL;
    struct inq_sw_fb fb = {0};
    struct inq_sw_fb fb_hd = {0};
    uint64_t digests[2];
    struct inq_fe_new_game draft, base;
    int32_t points;
    int result = EXIT_FAILURE;

    CHECK(fe == NULL);
    CHECK((fe = inq_frontend_create(NULL)) != NULL);
    CHECK(inq_sw_fb_create(&fb, WIDTH, HEIGHT));
    inq_frontend_open(fe, INQ_FE_MAIN, true);
    CHECK(!inq_frontend_prompt_load(fe));
    CHECK(!inq_frontend_has_confirm(fe));
    CHECK(inq_frontend_pop_sfx(fe) == INQ_FE_SFX_NONE);
    inq_frontend_set_has_quicksave(fe, true);
    CHECK(inq_frontend_prompt_load(fe));
    CHECK(fe->confirm_kind == FE_CONFIRM_LOAD_GAME &&
          fe->confirm_focus == 1 && fe->confirm_hover == -1);
    CHECK(!inq_frontend_prompt_load(fe));
    CHECK(inq_frontend_pop_sfx(fe) == INQ_FE_SFX_CLICK);
    CHECK(inq_frontend_pop_sfx(fe) == INQ_FE_SFX_NONE);
    CHECK(activate(fe, 0).kind == INQ_FE_ACT_NONE);
    CHECK(!inq_frontend_has_confirm(fe) && inq_frontend_screen(fe) == INQ_FE_MAIN);
    CHECK(inq_frontend_pop_sfx(fe) == INQ_FE_SFX_CLICK);
    inq_frontend_set_has_quicksave(fe, false);
    inq_frontend_set_has_disk_save(fe, true);
    CHECK(inq_frontend_prompt_load(fe));
    CHECK(activate(fe, 1).kind == INQ_FE_ACT_QUICKLOAD);
    CHECK(!inq_frontend_has_confirm(fe));
    CHECK(inq_frontend_pop_sfx(fe) == INQ_FE_SFX_CLICK);
    CHECK(inq_frontend_pop_sfx(fe) == INQ_FE_SFX_CLICK);
    inq_frontend_set_has_disk_save(fe, false);

    inq_frontend_open(fe, INQ_FE_MAIN, false);
    CHECK(inq_frontend_is_open(fe) && !inq_frontend_wants_text_input(fe));
    struct inq_rect_i32 fit = inq_fe_calc_menu_fit(WIDTH, HEIGHT);
    send(fe, INQ_CMD_MENU_NAV, 1, 0u);
    CHECK(fe->focus_index == 4);
    send(fe, INQ_CMD_MENU_NAV, 1, 0u);
    CHECK(fe->focus_index == 5);
    struct inq_rect_i32 save_rect = inq_fe_main_btn_rect(fe, 2, fit);
    struct inq_rect_i32 load_rect = inq_fe_main_btn_rect(fe, 3, fit);
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, save_rect).kind == INQ_FE_ACT_NONE);
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, load_rect).kind == INQ_FE_ACT_NONE);
    inq_frontend_set_slot_mode(fe, true);
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, load_rect).kind == INQ_FE_ACT_OPEN_LOAD);
    inq_frontend_open(fe, INQ_FE_LOAD_GAME, false);
    CHECK(fe->screen == INQ_FE_LOAD_GAME && fe->slot_count == 0u);
    inq_frontend_set_slot_mode(fe, false);
    inq_frontend_open(fe, INQ_FE_MAIN, false);
    uint64_t missing_digest;
    CHECK(fe->gfx_main.widget_count == 0u);
    fe->has_gfx_main = true;
    CHECK(frame(fe, &fb, 20u, &missing_digest, 0u));
    fe->has_gfx_main = false;
    CHECK(check_options(fe, &fb, fit));
    inq_frontend_open(fe, INQ_FE_MAIN, false);
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, (struct inq_rect_i32){130, 175, 1, 1}).kind == INQ_FE_ACT_NONE);
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, (struct inq_rect_i32){130, 175 - 37, 1, 1}).kind == INQ_FE_ACT_NONE);
    CHECK(send(fe, INQ_CMD_MENU_CANCEL, 0, 0u).kind == INQ_FE_ACT_QUIT);
    uint64_t main_hash = inq_frontend_visual_hash(fe);
    CHECK(frame(fe, &fb, 20u, digests, 0u));
    inq_frontend_set_has_disk_save(fe, true);
    inq_frontend_open(fe, INQ_FE_MAIN, false);
    CHECK(fe->has_disk_save && inq_frontend_visual_hash(fe) != main_hash);
    uint64_t disk_save_digest;
    CHECK(frame(fe, &fb, 20u, &disk_save_digest, 0u));
    CHECK(disk_save_digest != digests[0]);
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, load_rect).kind == INQ_FE_ACT_QUICKLOAD);
    CHECK(fe->confirm_kind == FE_CONFIRM_NONE);
    point(fe, INQ_CMD_CURSOR_MOVE, load_rect);
    CHECK(fe->focus_index == 3);
    inq_frontend_set_has_disk_save(fe, false);
    CHECK(fe->focus_index != 3);
    point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_main_btn_rect(fe, 5, fit));
    CHECK(inq_frontend_screen(fe) == INQ_FE_CREDITS);
    int32_t max_scroll = inq_fe_credits_max_scroll(fe, fit);
    CHECK(max_scroll == 0);
    send(fe, INQ_CMD_SCROLL, -1, 0u);
    CHECK(fe->credits_scroll == 0);
    static struct inq_scene cscene;
    inq_frontend_render(fe, &cscene, WIDTH, HEIGHT, 0, 0);
    inq_frontend_end_frame(fe);
    struct inq_rect_i32 credits_body =
        inq_fe_scale_rect(fit, (const int32_t[4]){445, 108, 505, 558});
    bool saw_credits_text = false;
    for (uint32_t i = 0; i < cscene.count; ++i) {
        const struct inq_draw_cmd *cmd = &cscene.cmds[i];
        struct inq_rect_i32 vis = cmd->has_clip ? cmd->clip : cmd->dst;
        if (cmd->kind == INQ_DRAW_SPRITE && cmd->layer == 1 && cmd->y_sort_key == 3 &&
            vis.w > 0 && vis.h > 0 && vis.x >= credits_body.x && vis.y >= credits_body.y &&
            (int64_t)vis.x + vis.w <= (int64_t)credits_body.x + credits_body.w &&
            (int64_t)vis.y + vis.h <= (int64_t)credits_body.y + credits_body.h) {
            saw_credits_text = true;
            break;
        }
    }
    CHECK(saw_credits_text);
    for (int32_t i = 0; i < 2; ++i) {
        struct inq_rect_i32 arrow = inq_fe_credits_arrow_rect(fe, i, fit);
        bool overlaps = false;
        for (uint32_t j = 0; j < cscene.count; ++j) {
            const struct inq_draw_cmd *cmd = &cscene.cmds[j];
            struct inq_rect_i32 dst = cmd->dst;
            if (cmd->layer == 1 && dst.w && dst.h && arrow.w && arrow.h &&
                dst.x < (int64_t)arrow.x + arrow.w && arrow.x < (int64_t)dst.x + dst.w &&
                dst.y < (int64_t)arrow.y + arrow.h && arrow.y < (int64_t)dst.y + dst.h) {
                overlaps = true;
                break;
            }
        }
        CHECK(overlaps);
    }
    point(fe, INQ_CMD_PRIMARY_ACTION, credits_body);
    CHECK(inq_frontend_screen(fe) == INQ_FE_CREDITS);
    inq_frontend_set_status(fe, "Saved");
    CHECK(strcmp(fe->status_msg, "Saved") == 0);
    send(fe, INQ_CMD_MENU_CANCEL, 0, 0u);
    CHECK(inq_frontend_screen(fe) == INQ_FE_MAIN);
    CHECK(fe->status_msg[0] == '\0');

    point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_main_btn_rect(fe, 5, fit));
    CHECK(inq_frontend_screen(fe) == INQ_FE_CREDITS);
    point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_main_btn_rect(fe, 5, fit));
    CHECK(inq_frontend_screen(fe) == INQ_FE_MAIN);
    CHECK(fe->focus_index == 5);

    inq_frontend_open(fe, INQ_FE_MAIN, true);
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, save_rect).kind == INQ_FE_ACT_PROMPT_SAVE);
    CHECK(fe->confirm_kind == FE_CONFIRM_NONE);
    while (inq_frontend_pop_sfx(fe) != INQ_FE_SFX_NONE) {
    }
    CHECK(inq_frontend_prompt_save(fe));
    CHECK(fe->confirm_kind == FE_CONFIRM_SAVE_GAME &&
          fe->confirm_focus == 1 && fe->confirm_hover == -1);
    CHECK(inq_frontend_pop_sfx(fe) == INQ_FE_SFX_CLICK);
    CHECK(!inq_frontend_prompt_save(fe));
    CHECK(send(fe, INQ_CMD_MENU_CANCEL, 0, 0u).kind == INQ_FE_ACT_NONE);
    CHECK(fe->confirm_kind == FE_CONFIRM_NONE);
    CHECK(inq_frontend_prompt_save(fe));
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_confirm_btn_rect(fe, 0, fit)).kind ==
          INQ_FE_ACT_QUICKSAVE);
    CHECK(fe->confirm_kind == FE_CONFIRM_NONE);
    fe->has_active_world = false;
    bool prompted_without_world = inq_frontend_prompt_save(fe);
    fe->has_active_world = true;
    CHECK(!prompted_without_world);
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, load_rect).kind == INQ_FE_ACT_NONE);
    CHECK(fe->confirm_kind == FE_CONFIRM_NONE);
    inq_frontend_set_has_quicksave(fe, true);
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, load_rect).kind == INQ_FE_ACT_NONE);
    CHECK(fe->confirm_kind == FE_CONFIRM_LOAD_GAME &&
          fe->confirm_focus == 1 && fe->confirm_hover == -1);
    CHECK(send(fe, INQ_CMD_MENU_CANCEL, 0, 0u).kind == INQ_FE_ACT_NONE);
    CHECK(fe->confirm_kind == FE_CONFIRM_NONE);
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, load_rect).kind == INQ_FE_ACT_NONE);
    CHECK(fe->confirm_kind == FE_CONFIRM_LOAD_GAME);
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_confirm_btn_rect(fe, 0, fit)).kind ==
          INQ_FE_ACT_QUICKLOAD);
    CHECK(fe->confirm_kind == FE_CONFIRM_NONE);
    inq_frontend_set_has_quicksave(fe, false);
    inq_frontend_set_has_disk_save(fe, true);
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, load_rect).kind == INQ_FE_ACT_PROMPT_LOAD);
    CHECK(fe->confirm_kind == FE_CONFIRM_NONE);
    CHECK(inq_frontend_prompt_load(fe));
    CHECK(fe->confirm_kind == FE_CONFIRM_LOAD_GAME);
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_confirm_btn_rect(fe, 0, fit)).kind ==
          INQ_FE_ACT_QUICKLOAD);
    CHECK(fe->confirm_kind == FE_CONFIRM_NONE);
    inq_frontend_set_has_disk_save(fe, false);
    CHECK(activate(fe, 0).kind == INQ_FE_ACT_RESUME);
    CHECK(activate(fe, -1).kind == INQ_FE_ACT_NONE);
    CHECK(inq_frontend_screen(fe) == INQ_FE_MAIN && fe->confirm_kind == FE_CONFIRM_NEW_GAME_QUIT);
    CHECK(inq_frontend_has_confirm(fe));
    uint64_t qs_d0, qs_d1;
    CHECK(frame(fe, &fb, 20u, &qs_d0, 0u));
    uint64_t qs_h0 = inq_frontend_visual_hash(fe);
    inq_frontend_set_has_quicksave(fe, true);
    CHECK(inq_frontend_visual_hash(fe) != qs_h0);
    CHECK(frame(fe, &fb, 20u, &qs_d1, 0u));
    CHECK(qs_d1 != qs_d0);
    point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_confirm_btn_rect(fe, 0, fit));
    CHECK(inq_frontend_screen(fe) == INQ_FE_DIFFICULTY);
    CHECK(send(fe, INQ_CMD_MENU_CANCEL, 0, 0u).kind == INQ_FE_ACT_NONE);
    CHECK(inq_frontend_screen(fe) == INQ_FE_MAIN && fe->has_in_memory_quicksave == true);
    inq_frontend_set_has_quicksave(fe, false);
    inq_frontend_open(fe, INQ_FE_MAIN, true);
    CHECK(activate(fe, 0).kind == INQ_FE_ACT_RESUME);
    CHECK(activate(fe, -1).kind == INQ_FE_ACT_NONE);
    CHECK(send(fe, INQ_CMD_MENU_CANCEL, 0, 0u).kind == INQ_FE_ACT_NONE);
    CHECK(inq_frontend_screen(fe) == INQ_FE_MAIN && fe->confirm_kind == FE_CONFIRM_NONE);
    CHECK(!inq_frontend_has_confirm(fe));
    struct inq_rect_i32 exit_rect = inq_fe_main_btn_rect(fe, 6, fit);
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, exit_rect).kind == INQ_FE_ACT_NONE);
    CHECK(fe->confirm_kind == FE_CONFIRM_QUIT_GAME);
    CHECK(send(fe, INQ_CMD_MENU_CANCEL, 0, 0u).kind == INQ_FE_ACT_NONE);
    CHECK(fe->confirm_kind == FE_CONFIRM_NONE);
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, exit_rect).kind == INQ_FE_ACT_NONE);
    CHECK(fe->confirm_kind == FE_CONFIRM_QUIT_GAME);
    struct inq_rect_i32 prompt_rect = inq_fe_scale_rect(fit,
        (const int32_t[4]){237 + 136, 225 + 88, 297, 113});
    inq_frontend_render(fe, &cscene, WIDTH, HEIGHT, 0, 0);
    inq_frontend_end_frame(fe);
    size_t prompt_rows = 0u;
    int32_t last_prompt_y = INT32_MIN;
    for (uint32_t i = 0; i < cscene.count; ++i) {
        const struct inq_draw_cmd *c = &cscene.cmds[i];
        if (c->layer != 4 || c->y_sort_key != 4)
            continue;
        CHECK(inq_fe_rect_contains(prompt_rect, c->dst.x, c->dst.y));
        CHECK((int64_t)c->dst.x + c->dst.w <= (int64_t)prompt_rect.x + prompt_rect.w);
        CHECK((int64_t)c->dst.y + c->dst.h <= (int64_t)prompt_rect.y + prompt_rect.h);
        CHECK(!c->has_clip);
        if (c->dst.y > last_prompt_y) {
            last_prompt_y = c->dst.y;
            ++prompt_rows;
        }
    }
    CHECK(prompt_rows >= 3u);
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_confirm_btn_rect(fe, 0, fit)).kind == INQ_FE_ACT_QUIT);
    inq_frontend_open(fe, INQ_FE_MAIN, true);
    activate(fe, -1);
    activate(fe, 1);
    CHECK(inq_frontend_screen(fe) == INQ_FE_DIFFICULTY);
    activate(fe, 1);
    CHECK(inq_frontend_screen(fe) == INQ_FE_SELECT_PLAYER && fe->draft.difficulty == 2u);
    point(fe, INQ_CMD_CURSOR_MOVE, inq_fe_select_btn_rect(fe, 0, fit));
    CHECK(fe->hover_index == 0 && fe->focus_index == 0);
    send(fe, INQ_CMD_MENU_NAV, 1, 0u);
    CHECK(fe->focus_index == 1 && fe->hover_index == -1);
    send(fe, INQ_CMD_MENU_NAV, -1, 0u);
    activate(fe, 1);
    CHECK(inq_frontend_screen(fe) == INQ_FE_ATTRIB && inq_frontend_wants_text_input(fe));
    CHECK(inq_frontend_get_new_game_draft(fe, &draft, &points));
    CHECK(draft.player_class == INQ_CLASS_PRIEST && points == FE_ATTRIB_POINTS_INIT);
    inq_world_combat_default_stats(INQ_CLASS_PRIEST, &base.str, &base.dex, &base.con,
                                   &base.intel, &base.speed);
    CHECK(draft.str == base.str && draft.dex == base.dex && draft.con == base.con &&
          draft.intel == base.intel && draft.speed == base.speed);
    CHECK(strcmp(draft.player_name, "Priest") == 0);
    for (size_t i = 0; i < sizeof "Priest" - 1u; ++i)
        send(fe, INQ_CMD_TEXT_BACKSPACE, 0, 0u);
    CHECK(fe->draft.player_name[0] == '\0');
    const uint32_t name[] = {'T', 'o', 'm', 0x00e1u, 0x0161u};
    for (size_t i = 0; i < sizeof name / sizeof name[0]; ++i)
        send(fe, INQ_CMD_TEXT_CHAR, 0, name[i]);
    CHECK(strcmp(fe->draft.player_name, "Tom\xc3\xa1\xc5\xa1") == 0);
    send(fe, INQ_CMD_TEXT_CHAR, 0, '\n');
    CHECK(strcmp(fe->draft.player_name, "Tom\xc3\xa1\xc5\xa1") == 0);
    send(fe, INQ_CMD_TEXT_BACKSPACE, 0, 0u);
    CHECK(strcmp(fe->draft.player_name, "Tom\xc3\xa1") == 0);

    uint64_t ascii_digest, accented_digest, empty_digest, unsupported_digest;
    send(fe, INQ_CMD_TEXT_BACKSPACE, 0, 0u);
    CHECK(frame(fe, &fb, 20u, &ascii_digest, 0u));
    send(fe, INQ_CMD_TEXT_CHAR, 0, 0x00e1u);
    send(fe, INQ_CMD_TEXT_CHAR, 0, 0x0161u);
    CHECK(frame(fe, &fb, 20u, &accented_digest, 0u));
    CHECK(accented_digest != ascii_digest);

    clear_name(fe);
    CHECK(frame(fe, &fb, 20u, &empty_digest, 0u));
    send(fe, INQ_CMD_TEXT_CHAR, 0, 0x03a9u);
    CHECK(frame(fe, &fb, 20u, &unsupported_digest, 0u));
    CHECK(unsupported_digest != empty_digest);
    clear_name(fe);
    send(fe, INQ_CMD_TEXT_CHAR, 0, 'A');
    send(fe, INQ_CMD_TEXT_CHAR, 0, '\\');
    send(fe, INQ_CMD_TEXT_CHAR, 0, 'n');
    send(fe, INQ_CMD_TEXT_CHAR, 0, 'B');
    CHECK(strcmp(fe->draft.player_name, "A\\nB") == 0);
    static struct inq_scene nscene;
    inq_frontend_render(fe, &nscene, WIDTH, HEIGHT, 0, 0);
    inq_frontend_end_frame(fe);
    struct inq_rect_i32 name_rect = inq_fe_scale_rect(fit, (const int32_t[4]){101, 121, 203, 26});
    size_t matched = 0;
    int32_t name_y = 0;
    for (size_t i = 0; i < nscene.count; ++i) {
        const struct inq_draw_cmd *c = &nscene.cmds[i];
        if (c->layer == 3 && c->y_sort_key == 0 && inq_fe_rect_contains(name_rect, c->dst.x, c->dst.y)) {
            if (matched == 0)
                name_y = c->dst.y;
            CHECK(c->dst.y == name_y);
            ++matched;
        }
    }
    CHECK(matched >= 4u);
    uint64_t bs_digest, q_digest;
    CHECK(frame(fe, &fb, 20u, &bs_digest, 0u));
    clear_name(fe);
    send(fe, INQ_CMD_TEXT_CHAR, 0, 'A');
    send(fe, INQ_CMD_TEXT_CHAR, 0, '?');
    send(fe, INQ_CMD_TEXT_CHAR, 0, 'n');
    send(fe, INQ_CMD_TEXT_CHAR, 0, 'B');
    CHECK(frame(fe, &fb, 20u, &q_digest, 0u));
    CHECK(bs_digest != q_digest);
    CHECK(inq_sw_fb_create(&fb_hd, 1024u, 768u));
    uint64_t z_hd, q_hd, z_800, q_800;
    set_name(fe, "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAZ");
    CHECK(frame(fe, &fb_hd, 20u, &z_hd, 0u));
    CHECK(frame(fe, &fb, 20u, &z_800, 0u));
    set_name(fe, "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAQ");
    CHECK(frame(fe, &fb_hd, 20u, &q_hd, 0u));
    CHECK(frame(fe, &fb, 20u, &q_800, 0u));
    CHECK(z_hd != q_hd && z_800 != q_800);
    uint64_t han_digest, zi_digest, question_digest;
    set_name(fe, "\xe6\xbc\xa2");
    CHECK(frame(fe, &fb, 20u, &han_digest, 0u));
    set_name(fe, "\xe5\xad\x97");
    CHECK(frame(fe, &fb, 20u, &zi_digest, 0u));
    set_name(fe, "?");
    CHECK(frame(fe, &fb, 20u, &question_digest, 0u));
    CHECK(han_digest != zi_digest && han_digest != question_digest && zi_digest != question_digest);
    uint64_t eva_accented_digest, eva_ascii_digest;
    set_name(fe, "\xc3\x89va");
    CHECK(frame(fe, &fb, 20u, &eva_accented_digest, 0u));
    set_name(fe, "Eva");
    CHECK(frame(fe, &fb, 20u, &eva_ascii_digest, 0u));
    CHECK(eva_accented_digest != eva_ascii_digest);
    uint64_t eva_upper_digest, eva_lower_digest;
    set_name(fe, "EVA");
    CHECK(frame(fe, &fb, 20u, &eva_upper_digest, 0u));
    set_name(fe, "eva");
    CHECK(frame(fe, &fb, 20u, &eva_lower_digest, 0u));
    CHECK(eva_ascii_digest != eva_upper_digest && eva_ascii_digest != eva_lower_digest &&
          eva_upper_digest != eva_lower_digest);

    struct inq_input_router r;
    inq_input_init(&r, WIDTH, HEIGHT);
    inq_input_set_text_mode(&r, true);
    clear_name(fe);
    static const char name_31[] = "1234567890123456789012345678901";
    static const char name_33[] = "123456789012345678901234567890123";
    static const char too_long[] = "Name is too long (max 31 bytes; Del clears)";
    struct inq_rect_i32 start_rect = inq_fe_attrib_ctrl_rect(fe, 12, fit);
    SDL_Event event = {0};
    event.type = SDL_TEXTINPUT;
    memcpy(event.text.text, name_31, sizeof name_31);
    CHECK(inq_input_feed_sdl_event(&r, &event, 1u, 1u));
    memcpy(event.text.text, "23", sizeof "23");
    CHECK(inq_input_feed_sdl_event(&r, &event, 1u, 1u));
    struct inq_input_cmd cmd;
    while (inq_input_pop(&r, &cmd))
        apply(fe, cmd);
    CHECK(fe->name_edit_len == 33u && strcmp(fe->name_edit, name_33) == 0);
    CHECK(fe->draft.player_name[0] == '\0' && strcmp(fe->status_msg, too_long) == 0);
    CHECK(fe->points_left > 0);
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, start_rect).kind == INQ_FE_ACT_NONE);
    CHECK(fe->confirm_kind == FE_CONFIRM_NONE);
    send(fe, INQ_CMD_MENU_CANCEL, 0, 0u);
    CHECK(inq_frontend_screen(fe) == INQ_FE_SELECT_PLAYER);
    activate(fe, 0);
    CHECK(inq_frontend_screen(fe) == INQ_FE_ATTRIB && fe->draft.player_class == INQ_CLASS_PRIEST);
    CHECK(fe->name_edit_len == 33u && strcmp(fe->name_edit, name_33) == 0);
    CHECK(fe->draft.player_name[0] == '\0' && strcmp(fe->status_msg, too_long) == 0);

    send(fe, INQ_CMD_TEXT_BACKSPACE, 0, 0u);
    CHECK(fe->name_edit_len == 32u && strcmp(fe->status_msg, too_long) == 0);
    send(fe, INQ_CMD_TEXT_BACKSPACE, 0, 0u);
    CHECK(fe->name_edit_len == 31u && strcmp(fe->draft.player_name, name_31) == 0);
    CHECK(fe->status_msg[0] == '\0');
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, start_rect).kind == INQ_FE_ACT_NONE);
    CHECK(fe->confirm_kind == FE_CONFIRM_AUTO_POINTS);
    struct inq_fe_action trimmed = activate(fe, 0);
    CHECK(trimmed.kind == INQ_FE_ACT_NONE && fe->points_left == 0);
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, start_rect).kind == INQ_FE_ACT_NONE);
    CHECK(fe->confirm_kind == FE_CONFIRM_AUTO_BOOKS);
    CHECK(activate(fe, 0).kind == INQ_FE_ACT_NONE);
    trimmed = point(fe, INQ_CMD_PRIMARY_ACTION, start_rect);
    CHECK(trimmed.kind == INQ_FE_ACT_START_NEW_GAME);
    CHECK(strcmp(trimmed.new_game.player_name, name_31) == 0);

    inq_frontend_open(fe, INQ_FE_SELECT_PLAYER, true);
    activate(fe, 0);
    CHECK(inq_frontend_screen(fe) == INQ_FE_ATTRIB && fe->draft.player_class == INQ_CLASS_PRIEST);
    CHECK(fe->points_left == FE_ATTRIB_POINTS_INIT);
    clear_name(fe);
    static const char paste_chunk[] = "aaaaaaaaaaaaaaaaaaaaaaaaa";
    memcpy(event.text.text, paste_chunk, sizeof paste_chunk);
    for (unsigned i = 0u; i < 4u; ++i)
        CHECK(inq_input_feed_sdl_event(&r, &event, 1u, 2u));
    while (inq_input_pop(&r, &cmd))
        apply(fe, cmd);
    CHECK(fe->name_edit_len == 100u && strcmp(fe->status_msg, too_long) == 0);
    for (unsigned i = 0u; i < 4u; ++i)
        CHECK(inq_input_feed_sdl_event(&r, &event, 1u, 2u));
    while (inq_input_pop(&r, &cmd))
        apply(fe, cmd);
    CHECK(fe->name_edit_len == 128u && strlen(fe->name_edit) == 128u &&
          strspn(fe->name_edit, "a") == 128u && strcmp(fe->status_msg, too_long) == 0);
    uint64_t paste_digest;
    CHECK(frame(fe, &fb, 20u, &paste_digest, 0u));
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, start_rect).kind == INQ_FE_ACT_NONE);
    CHECK(fe->confirm_kind == FE_CONFIRM_NONE);
    clear_name(fe);
    CHECK(fe->name_edit_len == 0u && fe->status_msg[0] == '\0');
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, start_rect).kind == INQ_FE_ACT_NONE);
    CHECK(fe->confirm_kind == FE_CONFIRM_AUTO_POINTS);
    send(fe, INQ_CMD_MENU_CANCEL, 0, 0u);

    set_name(fe, "Tom\xc3\xa1");
    CHECK(strcmp(fe->draft.player_name, "Tom\xc3\xa1") == 0);

    CHECK(fe->draft.portrait_index == 0u);
    activate(fe, 11);
    CHECK(fe->draft.portrait_index == 1u);
    activate(fe, -1);
    CHECK(fe->draft.portrait_index == 0u);
    activate(fe, 0);
    CHECK(fe->draft.portrait_index == 3u);
    while (inq_frontend_pop_sfx(fe) != INQ_FE_SFX_NONE)
        continue;
    activate(fe, -10);
    CHECK(fe->draft.str == base.str + 1 && fe->points_left == FE_ATTRIB_POINTS_INIT - 1);
    CHECK(inq_frontend_pop_sfx(fe) == INQ_FE_SFX_STAT_POINT);
    activate(fe, 5);
    CHECK(fe->draft.str == base.str && fe->points_left == FE_ATTRIB_POINTS_INIT);
    CHECK(inq_frontend_pop_sfx(fe) == INQ_FE_SFX_STAT_POINT);
    activate(fe, 0);
    CHECK(fe->draft.str == base.str && fe->points_left == FE_ATTRIB_POINTS_INIT);
    CHECK(inq_frontend_pop_sfx(fe) == INQ_FE_SFX_NONE);
    uint64_t attrib_hash = inq_frontend_visual_hash(fe);
    CHECK(attrib_hash != main_hash && frame(fe, &fb, 20u, digests, 1u));

    uint64_t next_portrait_digest, restored_portrait_digest;
    point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_attrib_ctrl_rect(fe, 11, fit));
    CHECK(fe->draft.portrait_index == 0u);
    CHECK(frame(fe, &fb, 20u, &next_portrait_digest, 0u));
    point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_attrib_ctrl_rect(fe, 10, fit));
    CHECK(fe->draft.portrait_index == 3u);
    CHECK(frame(fe, &fb, 20u, &restored_portrait_digest, 0u));
    CHECK(next_portrait_digest != digests[1] && restored_portrait_digest == digests[1]);

    uint64_t status_digest;
    inq_frontend_set_status(fe, "Start failed");
    CHECK(inq_frontend_visual_hash(fe) != attrib_hash);
    CHECK(frame(fe, &fb, 20u, &status_digest, 0u));
    CHECK(inq_sw_fb_digest(&fb) != digests[1]);
    inq_frontend_set_status(fe, NULL);
    CHECK(inq_frontend_visual_hash(fe) == attrib_hash);
    CHECK(frame(fe, &fb, 20u, &status_digest, 0u));
    CHECK(status_digest == digests[1]);

    uint64_t ime_digest;
    inq_frontend_set_ime_preedit(fe, "ni");
    CHECK(inq_frontend_visual_hash(fe) != attrib_hash);
    CHECK(frame(fe, &fb, 20u, &ime_digest, 0u));
    CHECK(ime_digest != digests[1]);
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_attrib_ctrl_rect(fe, 12, fit)).kind == INQ_FE_ACT_NONE);
    CHECK(fe->confirm_kind == FE_CONFIRM_NONE);
    CHECK(strcmp(fe->ime_preedit, "ni") == 0);
    const char ime_warning[] = "Finish text composition before starting";
    CHECK(strcmp(fe->status_msg, ime_warning) == 0);
    inq_frontend_set_ime_preedit(fe, NULL);
    CHECK(fe->status_msg[0] == '\0');
    CHECK(inq_frontend_visual_hash(fe) == attrib_hash);

    inq_frontend_set_status(fe, ime_warning);
    send(fe, INQ_CMD_TEXT_CHAR, 0, 's');
    CHECK(fe->status_msg[0] == '\0');
    CHECK(strcmp(fe->draft.player_name, "Tom\xc3\xa1s") == 0);

    clear_name(fe);
    for (size_t i = 0; i < 126u; ++i)
        send(fe, INQ_CMD_TEXT_CHAR, 0, 'a');
    send(fe, INQ_CMD_TEXT_CHAR, 0, 0x20acu);
    CHECK(fe->name_edit_len == 126u && fe->name_edit_overflow);
    send(fe, INQ_CMD_TEXT_CHAR, 0, 'x');
    CHECK(fe->name_edit_len == 126u && fe->name_edit_overflow);
    send(fe, INQ_CMD_TEXT_BACKSPACE, 0, 0u);
    CHECK(fe->name_edit_len == 125u && !fe->name_edit_overflow);
    send(fe, INQ_CMD_TEXT_CHAR, 0, 'x');
    CHECK(fe->name_edit_len == 126u && fe->name_edit[125] == 'x');
    clear_name(fe);

    fe->name_edit[0] = '\x01';
    fe->name_edit[1] = '\0';
    fe->name_edit_len = 1u;
    struct inq_fe_action invalid = point(fe, INQ_CMD_PRIMARY_ACTION, start_rect);
    CHECK(invalid.kind == INQ_FE_ACT_NONE && fe->confirm_kind == FE_CONFIRM_NONE);
    CHECK(strcmp(fe->status_msg, "Invalid hero name") == 0);
    CHECK(fe->name_edit_len == 1u && fe->name_edit[0] == '\x01');
    set_name(fe, "Tom\xc3\xa1");
    CHECK(strcmp(fe->draft.player_name, "Tom\xc3\xa1") == 0 && fe->status_msg[0] == '\0');

    activate(fe, -5);
    CHECK(fe->draft.str == base.str + 1 && fe->points_left == FE_ATTRIB_POINTS_INIT - 1);
    send(fe, INQ_CMD_MENU_CANCEL, 0, 0u);
    CHECK(inq_frontend_screen(fe) == INQ_FE_SELECT_PLAYER);
    send(fe, INQ_CMD_MENU_CONFIRM, 0, 0u);
    CHECK(inq_frontend_screen(fe) == INQ_FE_ATTRIB);
    CHECK(strcmp(fe->draft.player_name, "Tom\xc3\xa1") == 0);
    CHECK(fe->draft.portrait_index == 3u);
    CHECK(fe->draft.str == base.str + 1 && fe->points_left == FE_ATTRIB_POINTS_INIT - 1);
    CHECK(fe->focus_index == 0);
    activate(fe, 5);
    CHECK(fe->draft.str == base.str && fe->points_left == FE_ATTRIB_POINTS_INIT);
    CHECK(fe->focus_index == 5);

    CHECK(activate(fe, 7).kind == INQ_FE_ACT_NONE && fe->confirm_kind == FE_CONFIRM_AUTO_POINTS);
    /* Simulate an overlength name at confirmation, after the Start button's check. */
    fe->name_edit_len = sizeof fe->draft.player_name;
    memset(fe->name_edit, 'a', fe->name_edit_len);
    fe->name_edit[fe->name_edit_len] = '\0';
    fe->draft.player_name[0] = '\0';
    CHECK(activate(fe, 0).kind == INQ_FE_ACT_NONE);
    CHECK(fe->confirm_kind == FE_CONFIRM_NONE && fe->points_left == 0);
    CHECK(fe->draft.str == base.str + 5 && fe->draft.dex == base.dex + 5 &&
          fe->draft.con == base.con + 5 && fe->draft.intel == base.intel + 5 && fe->draft.speed == base.speed + 5);
    set_name(fe, "Tom\xc3\xa1");
    CHECK(fe->status_msg[0] == '\0');
    CHECK(activate(fe, 0).kind == INQ_FE_ACT_NONE && fe->confirm_kind == FE_CONFIRM_AUTO_BOOKS);
    CHECK(activate(fe, 0).kind == INQ_FE_ACT_NONE);
    struct inq_fe_action act = activate(fe, 0);
    CHECK(act.kind == INQ_FE_ACT_START_NEW_GAME);
    CHECK(fe->points_left == 0);
    CHECK(strcmp(act.new_game.player_name, "Tom\xc3\xa1") == 0);
    CHECK(act.new_game.player_class == INQ_CLASS_PRIEST &&
          act.new_game.portrait_index == 3u && act.new_game.difficulty == 2u);
    CHECK(act.new_game.magic_school_mask == ((1u << 0) | (1u << 1) | (1u << 3)));
    CHECK(act.new_game.str + act.new_game.dex + act.new_game.con + act.new_game.intel +
          act.new_game.speed == base.str + base.dex + base.con + base.intel + base.speed + FE_ATTRIB_POINTS_INIT);

    {
        static const char xml_open[] = "<string id=\"CreditsText_01\">Opening Credits</string>"
                                       "<string id=\"CreditsText_34\">";
        static const char xml_line[] = "CREDITS HEADER LINE &amp; DETAILS\n";
        static const char decoded_line[] = "CREDITS HEADER LINE & DETAILS\n";
        static const char tail[] = "FINAL TAIL MARKER";
        static const char xml_end[] = "FINAL TAIL MARKER</string>";
        enum { LINE_COUNT = 70 };
        char xml[sizeof xml_open - 1u + LINE_COUNT * (sizeof xml_line - 1u) + sizeof xml_end];
        size_t offset = sizeof xml_open - 1u;
        memcpy(xml, xml_open, offset);
        for (size_t i = 0; i < LINE_COUNT; ++i) {
            memcpy(xml + offset, xml_line, sizeof xml_line - 1u);
            offset += sizeof xml_line - 1u;
        }
        memcpy(xml + offset, xml_end, sizeof xml_end);

        CHECK((long_fe = inq_frontend_create(NULL)) != NULL);
        {
            static const char bare[] = "<string id=\"DeleteSave\">First\\Second \\&lt;tag\\&gt;</string>";
            static const char newline[] = "<string id=\"DeleteSave\">First\nSecond \\&lt;tag\\&gt;</string>";
            uint64_t bare_digest, newline_digest;
            inq_frontend_open(long_fe, INQ_FE_MAIN, false);
            long_fe->confirm_kind = FE_CONFIRM_DELETE_SLOT;
            CHECK(inq_ui_strings_parse((const uint8_t *)bare, sizeof bare - 1u, &long_fe->ui_strings));
            long_fe->has_ui_strings = true;
            CHECK(frame(long_fe, &fb, 1u, &bare_digest, 0u));
            inq_frontend_render(long_fe, &cscene, WIDTH, HEIGHT, 0, 0);
            inq_frontend_end_frame(long_fe);
            size_t glyphs = 0u;
            int32_t first_y = INT32_MIN, second_y = INT32_MIN;
            for (uint32_t i = 0u; i < cscene.count; ++i) {
                const struct inq_draw_cmd *cmd = &cscene.cmds[i];
                if (cmd->layer != 4 || cmd->y_sort_key != 4) continue;
                ++glyphs;
                if (first_y == INT32_MIN) first_y = cmd->dst.y;
                else if (cmd->dst.y != first_y && second_y == INT32_MIN) second_y = cmd->dst.y;
                else CHECK(cmd->dst.y == first_y || cmd->dst.y == second_y);
            }
            CHECK(glyphs == 18u && second_y > first_y);
            CHECK(inq_ui_strings_parse((const uint8_t *)newline, sizeof newline - 1u, &long_fe->ui_strings));
            CHECK(frame(long_fe, &fb, 1u, &newline_digest, 0u));
            CHECK(bare_digest == newline_digest);
        }
        inq_frontend_open(long_fe, INQ_FE_CREDITS, false);
        CHECK(inq_ui_strings_parse((const uint8_t *)xml, sizeof xml - 1u, &long_fe->ui_strings));
        long_fe->has_ui_strings = true;
        const char *decoded = inq_ui_strings_get(&long_fe->ui_strings, "CreditsText_34", NULL);
        CHECK(decoded != NULL && strlen(decoded) > 512u);
        for (size_t i = 0; i < LINE_COUNT; ++i) {
            CHECK(strncmp(decoded, decoded_line, sizeof decoded_line - 1u) == 0);
            decoded += sizeof decoded_line - 1u;
        }
        CHECK(strcmp(decoded, tail) == 0);

        int32_t entry_top = inq_fe_credits_line_step(long_fe, fit);
        int32_t long_max = inq_fe_credits_max_scroll(long_fe, fit);
        CHECK(long_max > entry_top);
        long_fe->credits_scroll = 0;
        send(long_fe, INQ_CMD_SCROLL, -1, 0u);
        CHECK(long_fe->credits_scroll > 0);
        send(long_fe, INQ_CMD_SCROLL, -1000, 0u);
        CHECK(long_fe->credits_scroll == long_max);
        long_fe->credits_scroll = entry_top;
        uint64_t top_digest;
        CHECK(frame(long_fe, &fb, 1u, &top_digest, 0u));

        long_fe->credits_scroll = long_max;
        inq_frontend_render(long_fe, &cscene, WIDTH, HEIGHT, 0, 0);
        inq_scene_sort(&cscene);
        CHECK(cscene.overflow_count == 0u && inq_sw_fb_render_scene(&fb, &cscene));
        uint64_t end_digest = inq_sw_fb_digest(&fb);
        inq_frontend_end_frame(long_fe);
        CHECK(end_digest != top_digest);

        struct inq_rect_i32 body = inq_fe_scale_rect(fit, (const int32_t[4]){445, 108, 505, 558});
        int64_t bottom = (int64_t)body.y + body.h;
        bool saw_text = false;
        for (uint32_t i = 0; i < cscene.count; ++i) {
            const struct inq_draw_cmd *c = &cscene.cmds[i];
            struct inq_rect_i32 vis = c->has_clip ? c->clip : c->dst;
            int64_t vis_bottom = (int64_t)vis.y + vis.h;
            if (c->kind == INQ_DRAW_SPRITE && c->layer == 1 && c->y_sort_key == 3 &&
                vis.y < bottom && vis_bottom > body.y) {
                CHECK(vis.y >= body.y && vis_bottom <= bottom);
                saw_text = true;
            }
        }
        CHECK(saw_text);
    }

    {
        inq_frontend_open(fe, INQ_FE_OPTIONS_AUDIO, false);
        CHECK(fe->screen == INQ_FE_OPTIONS_AUDIO && fe->focus_index == 0);
        send(fe, INQ_CMD_SCREEN_PREV_TAB, 0, 0u);
        CHECK(fe->focus_index == 2);
        send(fe, INQ_CMD_SCREEN_NEXT_TAB, 0, 0u);
        CHECK(fe->focus_index == 0);
        send(fe, INQ_CMD_SCREEN_NEXT_TAB, 0, 0u);
        CHECK(fe->focus_index == 2);
        send(fe, INQ_CMD_SCREEN_PREV_TAB, 0, 0u);
        CHECK(fe->focus_index == 0 && fe->opt_scroll == 0);

        struct inq_rect_i32 thumb0 = inq_fe_opt_audio_thumb_rect(fe, 0, 0u, fit);
        struct inq_rect_i32 thumb50 = inq_fe_opt_audio_thumb_rect(fe, 0, 50u, fit);
        struct inq_rect_i32 thumb100 = inq_fe_opt_audio_thumb_rect(fe, 0, 100u, fit);
        struct inq_rect_i32 cancel = inq_fe_opt_sub_ctrl_rect(fe, INQ_FE_OPTIONS_AUDIO, 0, fit);
        CHECK(point(fe, INQ_CMD_DRAG_BEGIN, thumb0).kind == INQ_FE_ACT_OPTIONS_CHANGED);
        CHECK(inq_fe_opt_audio_row_volume(&fe->opt_draft, 0) == 0u);
        point(fe, INQ_CMD_DRAG_MOVE, thumb50);
        CHECK(inq_fe_opt_audio_row_volume(&fe->opt_draft, 0) == 50u);
        CHECK(fe->screen == INQ_FE_OPTIONS_AUDIO);
        point(fe, INQ_CMD_DRAG_MOVE, cancel);
        CHECK(fe->screen == INQ_FE_OPTIONS_AUDIO);
        point(fe, INQ_CMD_DRAG_END, thumb100);
        CHECK(inq_fe_opt_audio_row_volume(&fe->opt_draft, 0) == 100u);
        CHECK(fe->screen == INQ_FE_OPTIONS_AUDIO);
    }

    inq_frontend_open(fe, INQ_FE_ATTRIB, false);
    CHECK(fe->screen == INQ_FE_ATTRIB && fe->focus_index == 0);
    send(fe, INQ_CMD_SCREEN_PREV_TAB, 0, 0u);
    CHECK(fe->focus_index == 19);
    send(fe, INQ_CMD_SCREEN_NEXT_TAB, 0, 0u);
    CHECK(fe->focus_index == 0);

    inq_frontend_open(fe, INQ_FE_SELECT_PLAYER, false);
    point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_select_btn_rect(fe, INQ_CLASS_PALADIN, fit));
    CHECK(fe->screen == INQ_FE_ATTRIB && fe->draft.player_class == INQ_CLASS_PALADIN);
    CHECK(fe->white_magic_left == 2 && fe->black_magic_left == 0 && fe->draft.magic_school_mask == 0u);
    uint64_t h0 = inq_frontend_visual_hash(fe);
    struct inq_rect_i32 white_tome = inq_fe_attrib_ctrl_rect(fe, 14, fit);
    point(fe, INQ_CMD_PRIMARY_ACTION, white_tome);
    CHECK(fe->white_magic_left == 1 && fe->draft.magic_school_mask == 1u);
    CHECK(inq_frontend_visual_hash(fe) != h0);
    point(fe, INQ_CMD_PRIMARY_ACTION, white_tome);
    CHECK(fe->white_magic_left == 2 && fe->draft.magic_school_mask == 0u);
    CHECK(inq_frontend_visual_hash(fe) == h0);
    point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_attrib_ctrl_rect(fe, 17, fit));
    CHECK(fe->black_magic_left == 0 && (fe->draft.magic_school_mask & (1u << 3)) == 0u);
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_attrib_ctrl_rect(fe, 12, fit)).kind == INQ_FE_ACT_NONE);
    CHECK(fe->confirm_kind == FE_CONFIRM_AUTO_POINTS);
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_confirm_btn_rect(fe, 0, fit)).kind == INQ_FE_ACT_NONE);
    CHECK(fe->screen == INQ_FE_ATTRIB && fe->points_left == 0 &&
          fe->draft.str == 15 && fe->draft.dex == 10 && fe->draft.intel == 8 &&
          fe->draft.con == 10 && fe->draft.speed == 7);
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_attrib_ctrl_rect(fe, 12, fit)).kind == INQ_FE_ACT_NONE);
    CHECK(fe->confirm_kind == FE_CONFIRM_AUTO_BOOKS);
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_confirm_btn_rect(fe, 0, fit)).kind == INQ_FE_ACT_NONE);
    CHECK(fe->screen == INQ_FE_ATTRIB && fe->white_magic_left == 0 &&
          fe->draft.magic_school_mask == ((1u << 1) | (1u << 2)));

    inq_frontend_open(fe, INQ_FE_SELECT_PLAYER, false);
    point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_select_btn_rect(fe, INQ_CLASS_THIEF, fit));
    CHECK(fe->screen == INQ_FE_ATTRIB && fe->draft.player_class == INQ_CLASS_THIEF);
    CHECK(fe->white_magic_left == 1 && fe->black_magic_left == 1);
    point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_attrib_ctrl_rect(fe, 17, fit));
    CHECK(fe->white_magic_left == 1 && fe->black_magic_left == 0 &&
          (fe->draft.magic_school_mask & (1u << 3)) != 0u);
    for (int i = 0; i < FE_ATTRIB_POINTS_INIT; ++i)
        point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_attrib_ctrl_rect(fe, 1, fit));
    CHECK(fe->points_left == 0);
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_attrib_ctrl_rect(fe, 12, fit)).kind == INQ_FE_ACT_NONE);
    CHECK(fe->confirm_kind == FE_CONFIRM_AUTO_BOOKS);
    uint64_t books_digest;
    CHECK(frame(fe, &fb, 20u, &books_digest, 0u));
    act = point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_confirm_btn_rect(fe, 0, fit));
    CHECK(act.kind == INQ_FE_ACT_NONE && fe->white_magic_left == 0);
    act = point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_attrib_ctrl_rect(fe, 12, fit));
    CHECK(act.kind == INQ_FE_ACT_START_NEW_GAME &&
          act.new_game.magic_school_mask == ((1u << 0) | (1u << 3)));

    result = EXIT_SUCCESS;

cleanup:
    inq_frontend_destroy(long_fe);
    inq_sw_fb_destroy(&fb_hd);
    inq_sw_fb_destroy(&fb);
    inq_frontend_destroy(fe);
    return result;
}

enum { TEST_SLOT_COUNT = 8, MANY_TEST_SLOTS = 40 };

static void fill_test_slots(struct inq_save_slot_entry *slots, int32_t count)
{
    for (int32_t i = 0; i < count; ++i) {
        struct inq_save_slot_entry *slot = &slots[i];
        *slot = (struct inq_save_slot_entry){0};
        snprintf(slot->filename, sizeof slot->filename, "slot-%u.inqs", (unsigned)i);
        snprintf(slot->meta.label, sizeof slot->meta.label, "Test Save %u", (unsigned)i);
        slot->meta.saved_unix_sec = INT64_C(1700000000) - i;
        slot->meta.level = 10 + i;
        slot->meta.player_class = (uint8_t)(i % INQ_CLASS_COUNT);
        slot->id.valid = true;
        slot->id.ino = 100u + (uint64_t)i;
        slot->id.content_hash = UINT64_C(0x123456789abcdef0) + (uint64_t)i;
    }
}

static int test_unit_slot_refresh(void)
{
    struct inq_frontend *fe = inq_frontend_create(NULL);
    struct inq_save_slot_entry browse_slots[TEST_SLOT_COUNT];
    const enum inq_fe_screen screens[] = {INQ_FE_LOAD_GAME, INQ_FE_SAVE_GAME};
    struct inq_rect_i32 fit = inq_fe_calc_menu_fit(WIDTH, HEIGHT);
    int result = EXIT_FAILURE;

    CHECK(fe);
    inq_frontend_set_slot_mode(fe, true);
    fill_test_slots(browse_slots, TEST_SLOT_COUNT);
    CHECK(inq_frontend_set_save_slots(fe, browse_slots, 1u));
    inq_frontend_open(fe, INQ_FE_MAIN, false);
    CHECK(fe->has_disk_save);
    inq_frontend_set_slot_mode(fe, false);
    CHECK(!fe->has_disk_save && !inq_fe_main_btn_enabled(fe, 3));
    inq_frontend_set_slot_mode(fe, true);
    CHECK(fe->has_disk_save && inq_fe_main_btn_enabled(fe, 3));
    uint64_t main_hash = inq_frontend_visual_hash(fe);
    inq_frontend_set_slot_actions_disabled(fe, true);
    CHECK(inq_frontend_visual_hash(fe) != main_hash);
    inq_frontend_set_slot_actions_disabled(fe, false);
    CHECK(inq_frontend_visual_hash(fe) == main_hash);
    CHECK(inq_frontend_set_save_slots(fe, browse_slots, 2u));
    CHECK(fe->has_disk_save && inq_frontend_visual_hash(fe) == main_hash);

    for (size_t i = 0; i < sizeof screens / sizeof screens[0]; ++i) {
        struct inq_save_slot_entry slots[4];
        int32_t offset = screens[i] == INQ_FE_SAVE_GAME;

        fill_test_slots(slots, 4);
        if (screens[i] == INQ_FE_LOAD_GAME) {
            CHECK(inq_frontend_set_save_slots(fe, slots, 4u));
            inq_frontend_open(fe, INQ_FE_LOAD_GAME, true);
            point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_slot_row_rect(fe, 0, fit));
            CHECK(fe->slot_selected == 0);
            point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_slot_ctrl_rect(fe, 1, fit));
            CHECK(inq_frontend_has_confirm(fe));
            CHECK(inq_frontend_set_save_slots(fe, slots + 1, 3u));
            CHECK(!inq_frontend_has_confirm(fe));
        }
        /* Use slots[1..3] as A, B, C and slot[0] as X. */
        CHECK(inq_frontend_set_save_slots(fe, slots + 1, 3u));
        inq_frontend_open(fe, screens[i], true);
        if (offset) {
            CHECK(inq_frontend_set_save_slots(fe, slots, 4u));
            CHECK(fe->slot_selected == 0);
            CHECK(inq_frontend_set_save_slots(fe, slots + 1, 3u));
            CHECK(fe->slot_selected == 0 && inq_fe_slot_ctrl_enabled(fe, 0));
        }

        point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_slot_row_rect(fe, 1 + offset, fit));
        CHECK(fe->slot_selected == 1 + offset);
        CHECK(inq_frontend_set_save_slots(fe, slots, 4u));
        CHECK(fe->slot_selected == 2 + offset);
        CHECK(inq_fe_slot_ctrl_enabled(fe, 0) && inq_fe_slot_ctrl_enabled(fe, 1));

        slots[2] = slots[3];
        CHECK(inq_frontend_set_save_slots(fe, slots, 3u));
        CHECK(fe->slot_selected == -1);
        CHECK(!inq_fe_slot_ctrl_enabled(fe, 0) && !inq_fe_slot_ctrl_enabled(fe, 1));

        point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_slot_row_rect(fe, 1 + offset, fit));
        CHECK(fe->slot_selected == 1 + offset);
        ++slots[1].id.content_hash;
        CHECK(inq_frontend_set_save_slots(fe, slots, 3u));
        CHECK(fe->slot_selected == -1);
        CHECK(!inq_fe_slot_ctrl_enabled(fe, 0) && !inq_fe_slot_ctrl_enabled(fe, 1));
    }

    CHECK(inq_frontend_set_save_slots(fe, browse_slots, TEST_SLOT_COUNT));
    inq_frontend_open(fe, INQ_FE_LOAD_GAME, true);
    CHECK(fe->slot_selected == 0 && fe->slot_scroll == 0);
    point(fe, INQ_CMD_CURSOR_MOVE, inq_fe_slot_row_rect(fe, 1, fit));
    CHECK(fe->hover_index == 101);
    send(fe, INQ_CMD_SCROLL, -1, 0u);
    CHECK(fe->slot_scroll == 1 && fe->hover_index == -1);

    point(fe, INQ_CMD_CURSOR_MOVE, inq_fe_slot_row_rect(fe, 1, fit));
    CHECK(fe->hover_index == 101);
    CHECK(inq_frontend_set_save_slots(fe, browse_slots, TEST_SLOT_COUNT));
    CHECK(fe->hover_index == -1);

    point(fe, INQ_CMD_CURSOR_MOVE, inq_fe_slot_row_rect(fe, 1, fit));
    CHECK(fe->hover_index == 101);
    point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_slot_ctrl_rect(fe, 2, fit));
    CHECK(fe->slot_scroll == 0 && fe->hover_index == -1);

    send(fe, INQ_CMD_SCROLL, -2, 0u);
    CHECK(fe->slot_scroll == 2);
    CHECK(!inq_fe_slot_ctrl_enabled(fe, 0));
    CHECK(inq_frontend_set_save_slots(fe, browse_slots, TEST_SLOT_COUNT));
    CHECK(fe->slot_selected == 0 && fe->slot_scroll == 2);
    CHECK(!inq_fe_slot_ctrl_enabled(fe, 0));
    result = EXIT_SUCCESS;

cleanup:
    inq_frontend_destroy(fe);
    return result;
}

static int test_unit_slot_render(void)
{
    struct inq_frontend *fe = inq_frontend_create(NULL);
    struct inq_sw_fb fb = {0};
    struct inq_save_slot_entry slots[2];
    struct inq_rect_i32 fit = inq_fe_calc_menu_fit(WIDTH, HEIGHT);
    uint64_t digests[3];
    int result = EXIT_FAILURE;

    CHECK(fe && !fe->has_gfx_slotbox && inq_sw_fb_create(&fb, WIDTH, HEIGHT));
    fill_test_slots(slots, 2);
    inq_frontend_set_slot_mode(fe, true);
    CHECK(inq_frontend_set_save_slots(fe, slots, 2u));
    inq_frontend_open(fe, INQ_FE_LOAD_GAME, false);
    CHECK(fe->slot_selected == 0 && fe->hover_index == -1);
    CHECK(frame(fe, &fb, 1u, digests, 0u));

    struct inq_rect_i32 row_one = inq_fe_slot_row_rect(fe, 1, fit);
    point(fe, INQ_CMD_CURSOR_MOVE, row_one);
    CHECK(fe->slot_selected == 0 && fe->hover_index == 101);
    CHECK(frame(fe, &fb, 1u, digests, 1u));

    point(fe, INQ_CMD_PRIMARY_ACTION, row_one);
    point(fe, INQ_CMD_CURSOR_MOVE, (struct inq_rect_i32){0, 0, 1, 1});
    CHECK(fe->slot_selected == 1 && fe->hover_index == -1);
    CHECK(frame(fe, &fb, 1u, digests, 2u));
    result = EXIT_SUCCESS;

cleanup:
    inq_sw_fb_destroy(&fb);
    inq_frontend_destroy(fe);
    return result;
}

static bool slot_action_matches(const struct inq_fe_action *act, enum inq_fe_action_kind kind,
                                const struct inq_save_slot_entry *slot)
{
    const struct inq_save_file_id *a = &act->slot.id;
    const struct inq_save_file_id *b = &slot->id;
    return act->kind == kind && !act->slot.is_new_slot &&
           strcmp(act->slot.filename, slot->filename) == 0 &&
           a->valid == b->valid && a->parent_dev == b->parent_dev &&
           a->parent_ino == b->parent_ino && a->dev == b->dev && a->ino == b->ino &&
           a->nlink == b->nlink && a->size == b->size && a->file_mode == b->file_mode &&
           a->uid == b->uid && a->mtime_sec == b->mtime_sec && a->mtime_nsec == b->mtime_nsec &&
           a->ctime_sec == b->ctime_sec && a->ctime_nsec == b->ctime_nsec &&
           a->content_hash == b->content_hash;
}

static void drain_sfx(struct inq_frontend *fe)
{
    while (inq_frontend_pop_sfx(fe) != INQ_FE_SFX_NONE)
        ;
}

static int test_unit_slots(void)
{
    struct inq_frontend *fe = inq_frontend_create(NULL);
    struct inq_sw_fb slot_fb = {0};
    static struct inq_save_slot_entry slots[MANY_TEST_SLOTS];
    const enum inq_fe_screen screens[] = {INQ_FE_LOAD_GAME, INQ_FE_SAVE_GAME};
    struct inq_rect_i32 fit = inq_fe_calc_menu_fit(WIDTH, HEIGHT);
    int result = EXIT_FAILURE;

    CHECK(fe && inq_sw_fb_create(&slot_fb, WIDTH, HEIGHT));
    fill_test_slots(slots, MANY_TEST_SLOTS);
    inq_frontend_set_slot_mode(fe, true);
    inq_frontend_open(fe, INQ_FE_MAIN, false);
    struct inq_rect_i32 save_sidebar = inq_fe_main_btn_rect(fe, 2, fit);
    struct inq_rect_i32 load_sidebar = inq_fe_main_btn_rect(fe, 3, fit);
    CHECK(inq_fe_main_btn_enabled(fe, 3));
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, load_sidebar).kind == INQ_FE_ACT_OPEN_LOAD);
    inq_frontend_open(fe, INQ_FE_LOAD_GAME, false);
    CHECK(inq_frontend_screen(fe) == INQ_FE_LOAD_GAME);
    CHECK(!inq_fe_slot_ctrl_enabled(fe, 0));
    CHECK(!inq_fe_slot_ctrl_enabled(fe, 1));

    inq_frontend_open(fe, INQ_FE_MAIN, false);
    CHECK(inq_frontend_set_save_slots(fe, slots, 1u));
    CHECK(!inq_frontend_set_save_slots(NULL, NULL, 0u));
    CHECK(!inq_frontend_set_save_slots(fe, NULL, 1u));
    CHECK(!inq_frontend_set_save_slots(fe, slots, (size_t)INT32_MAX));
    struct inq_save_slot_entry bad_slot = slots[0];
    memset(bad_slot.filename, 'a', sizeof bad_slot.filename);
    CHECK(!inq_frontend_set_save_slots(fe, &bad_slot, 1u));
    bad_slot = slots[0];
    memset(bad_slot.meta.label, 'b', sizeof bad_slot.meta.label);
    CHECK(!inq_frontend_set_save_slots(fe, &bad_slot, 1u));
    bad_slot = slots[0];
    memset(bad_slot.meta.level_name, 'c', sizeof bad_slot.meta.level_name);
    CHECK(!inq_frontend_set_save_slots(fe, &bad_slot, 1u));
    CHECK(fe->slot_count == 1u);
    CHECK(inq_fe_main_btn_enabled(fe, 3));
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, load_sidebar).kind == INQ_FE_ACT_OPEN_LOAD);
    inq_frontend_open(fe, INQ_FE_MAIN, true);
    CHECK(inq_fe_main_btn_enabled(fe, 2));
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, save_sidebar).kind == INQ_FE_ACT_OPEN_SAVE);

    CHECK(inq_frontend_set_save_slots(fe, slots, TEST_SLOT_COUNT));
    inq_frontend_open(fe, INQ_FE_LOAD_GAME, false);
    struct inq_rect_i32 load = inq_fe_slot_ctrl_rect(fe, 0, fit);
    struct inq_rect_i32 delete_load = inq_fe_slot_ctrl_rect(fe, 1, fit);
    struct inq_rect_i32 up = inq_fe_slot_ctrl_rect(fe, 2, fit);
    struct inq_rect_i32 down = inq_fe_slot_ctrl_rect(fe, 3, fit);
    uint64_t top = inq_frontend_visual_hash(fe);
    send(fe, INQ_CMD_SCROLL, -1, 0u);
    uint64_t middle = inq_frontend_visual_hash(fe);
    CHECK(fe->slot_scroll == 1 && middle != top);
    point(fe, INQ_CMD_PRIMARY_ACTION, down);
    uint64_t bottom = inq_frontend_visual_hash(fe);
    CHECK(fe->slot_scroll == 2 && bottom != middle && bottom != top);
    point(fe, INQ_CMD_PRIMARY_ACTION, up);
    CHECK(fe->slot_scroll == 1 && inq_frontend_visual_hash(fe) == middle);
    send(fe, INQ_CMD_MENU_NAV, 1, 0u);
    CHECK(fe->slot_selected == 1 && fe->slot_scroll == 1);
    CHECK(inq_frontend_visual_hash(fe) != middle);

    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_slot_row_rect(fe, 5, fit)).kind ==
          INQ_FE_ACT_NONE);
    CHECK(fe->slot_selected == 6);
    struct inq_fe_action act = point(fe, INQ_CMD_PRIMARY_ACTION, load);
    CHECK(slot_action_matches(&act, INQ_FE_ACT_LOAD_SLOT, &slots[6]));
    CHECK(!inq_frontend_has_confirm(fe));

    inq_frontend_open(fe, INQ_FE_LOAD_GAME, true);
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_slot_row_rect(fe, 2, fit)).kind ==
          INQ_FE_ACT_NONE);
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, load).kind == INQ_FE_ACT_NONE);
    CHECK(fe->confirm_kind == FE_CONFIRM_LOAD_GAME);
    act = point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_confirm_btn_rect(fe, 0, fit));
    CHECK(slot_action_matches(&act, INQ_FE_ACT_LOAD_SLOT, &slots[2]));
    CHECK(!inq_frontend_has_confirm(fe));

    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, delete_load).kind == INQ_FE_ACT_NONE);
    CHECK(fe->confirm_kind == FE_CONFIRM_DELETE_SLOT);
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_confirm_btn_rect(fe, 1, fit)).kind ==
          INQ_FE_ACT_NONE);
    CHECK(!inq_frontend_has_confirm(fe) && !fe->has_confirm_slot);
    CHECK(inq_frontend_screen(fe) == INQ_FE_LOAD_GAME &&
          fe->slot_count == TEST_SLOT_COUNT && fe->slot_selected == 2);
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, delete_load).kind == INQ_FE_ACT_NONE);
    CHECK(fe->confirm_kind == FE_CONFIRM_DELETE_SLOT);
    act = point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_confirm_btn_rect(fe, 0, fit));
    CHECK(slot_action_matches(&act, INQ_FE_ACT_DELETE_SLOT, &slots[2]));
    CHECK(!inq_frontend_has_confirm(fe));

    drain_sfx(fe);
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, load_sidebar).kind == INQ_FE_ACT_NONE);
    CHECK(inq_frontend_screen(fe) == INQ_FE_MAIN);
    CHECK(inq_frontend_pop_sfx(fe) == INQ_FE_SFX_CLICK);
    CHECK(inq_frontend_pop_sfx(fe) == INQ_FE_SFX_NONE);

    inq_frontend_open(fe, INQ_FE_SAVE_GAME, true);
    struct inq_rect_i32 save = inq_fe_slot_ctrl_rect(fe, 0, fit);
    struct inq_rect_i32 delete_save = inq_fe_slot_ctrl_rect(fe, 1, fit);
    CHECK(fe->slot_selected == 0);
    CHECK(inq_fe_slot_ctrl_enabled(fe, 0));
    CHECK(!inq_fe_slot_ctrl_enabled(fe, 1));
    act = point(fe, INQ_CMD_PRIMARY_ACTION, save);
    CHECK(act.kind == INQ_FE_ACT_SAVE_SLOT && act.slot.is_new_slot);
    CHECK(!inq_frontend_has_confirm(fe));

    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_slot_row_rect(fe, 1, fit)).kind ==
          INQ_FE_ACT_NONE);
    CHECK(fe->slot_selected == 1);
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, save).kind == INQ_FE_ACT_NONE);
    CHECK(fe->confirm_kind == FE_CONFIRM_SAVE_GAME);
    act = point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_confirm_btn_rect(fe, 0, fit));
    CHECK(slot_action_matches(&act, INQ_FE_ACT_SAVE_SLOT, &slots[0]));
    CHECK(!inq_frontend_has_confirm(fe));
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, delete_save).kind == INQ_FE_ACT_NONE);
    CHECK(fe->confirm_kind == FE_CONFIRM_DELETE_SLOT);
    act = point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_confirm_btn_rect(fe, 0, fit));
    CHECK(slot_action_matches(&act, INQ_FE_ACT_DELETE_SLOT, &slots[0]));
    CHECK(!inq_frontend_has_confirm(fe));

    drain_sfx(fe);
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, save_sidebar).kind == INQ_FE_ACT_NONE);
    CHECK(inq_frontend_screen(fe) == INQ_FE_MAIN);
    CHECK(inq_frontend_pop_sfx(fe) == INQ_FE_SFX_CLICK);
    CHECK(inq_frontend_pop_sfx(fe) == INQ_FE_SFX_NONE);

    for (size_t i = 0; i < sizeof screens / sizeof screens[0]; ++i) {
        bool saving = screens[i] == INQ_FE_SAVE_GAME;
        inq_frontend_open(fe, screens[i], true);
        CHECK(fe->slot_count == TEST_SLOT_COUNT);
        struct inq_rect_i32 primary = inq_fe_slot_ctrl_rect(fe, 0, fit);
        struct inq_rect_i32 delete_slot = inq_fe_slot_ctrl_rect(fe, 1, fit);
        /* Save row 0 creates a new slot. Row 1 also exercises the Delete guard. */
        for (int32_t row = 0; row <= saving; ++row) {
            CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_slot_row_rect(fe, row, fit)).kind ==
                  INQ_FE_ACT_NONE);
            CHECK(fe->slot_selected == row);
            send(fe, INQ_CMD_SCROLL, -2, 0u);
            CHECK(fe->slot_selected == row && fe->slot_scroll > fe->slot_selected);
            CHECK(!inq_fe_slot_ctrl_enabled(fe, 0));
            CHECK(!inq_fe_slot_ctrl_enabled(fe, 1));
            CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, primary).kind == INQ_FE_ACT_NONE);
            CHECK(fe->confirm_kind == FE_CONFIRM_NONE);
            CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, delete_slot).kind == INQ_FE_ACT_NONE);
            CHECK(fe->confirm_kind == FE_CONFIRM_NONE);
            CHECK(send(fe, INQ_CMD_MENU_CONFIRM, 0, 0u).kind == INQ_FE_ACT_NONE);
            CHECK(fe->confirm_kind == FE_CONFIRM_NONE);
            send(fe, INQ_CMD_SCROLL, 2, 0u);
            CHECK(fe->slot_scroll == 0 && fe->slot_selected == row);
            CHECK(inq_fe_slot_ctrl_enabled(fe, 0));
            CHECK(inq_fe_slot_ctrl_enabled(fe, 1) == (!saving || row > 0));
        }
    }

    inq_frontend_open(fe, INQ_FE_LOAD_GAME, false);
    CHECK(fe->slot_count == TEST_SLOT_COUNT && fe->slot_selected == 0);
    uint64_t slot_hash = inq_frontend_visual_hash(fe);
    uint64_t slot_digests[2];
    CHECK(frame(fe, &slot_fb, 1u, slot_digests, 0u));
    apply(fe, (struct inq_input_cmd){.kind = INQ_CMD_MENU_NAV, .dx = 1});
    CHECK(fe->focus_index == 1 && inq_frontend_visual_hash(fe) != slot_hash);
    CHECK(frame(fe, &slot_fb, 1u, slot_digests, 1u));
    CHECK(send(fe, INQ_CMD_MENU_CONFIRM, 0, 0u).kind == INQ_FE_ACT_NONE);
    CHECK(fe->confirm_kind == FE_CONFIRM_DELETE_SLOT);
    apply(fe, (struct inq_input_cmd){.kind = INQ_CMD_MENU_NAV, .dx = -1});
    act = send(fe, INQ_CMD_MENU_CONFIRM, 0, 0u);
    CHECK(slot_action_matches(&act, INQ_FE_ACT_DELETE_SLOT, &slots[0]));
    CHECK(fe->focus_index == 1);
    send(fe, INQ_CMD_SCROLL, -2, 0u);
    CHECK(!inq_fe_slot_ctrl_enabled(fe, 1) && fe->focus_index == 0);

    inq_frontend_open(fe, INQ_FE_SAVE_GAME, true);
    CHECK(fe->slot_selected == 0 && !inq_fe_slot_ctrl_enabled(fe, 1));
    apply(fe, (struct inq_input_cmd){.kind = INQ_CMD_MENU_NAV, .dx = 1});
    CHECK(fe->focus_index == 0);
    act = send(fe, INQ_CMD_MENU_CONFIRM, 0, 0u);
    CHECK(act.kind == INQ_FE_ACT_SAVE_SLOT && act.slot.is_new_slot);
    CHECK(!inq_frontend_has_confirm(fe));

    send(fe, INQ_CMD_MENU_NAV, 1, 0u);
    CHECK(fe->slot_selected == 1);
    send(fe, INQ_CMD_SCREEN_NEXT_TAB, 0, 0u);
    CHECK(fe->focus_index == 1);
    CHECK(send(fe, INQ_CMD_MENU_CONFIRM, 0, 0u).kind == INQ_FE_ACT_NONE);
    CHECK(fe->confirm_kind == FE_CONFIRM_DELETE_SLOT);
    send(fe, INQ_CMD_MENU_CANCEL, 0, 0u);
    CHECK(!inq_frontend_has_confirm(fe));
    send(fe, INQ_CMD_MENU_NAV, -1, 0u);
    CHECK(fe->slot_selected == 0 && fe->focus_index == 0);

    CHECK(inq_frontend_set_save_slots(fe, slots, MANY_TEST_SLOTS));
    CHECK(fe->slot_count == MANY_TEST_SLOTS);
    const struct inq_save_slot_entry *oldest = &slots[MANY_TEST_SLOTS - 1];
    for (size_t i = 0; i < sizeof screens / sizeof screens[0]; ++i) {
        bool saving = screens[i] == INQ_FE_SAVE_GAME;
        inq_frontend_open(fe, screens[i], true);
        send(fe, INQ_CMD_SCROLL, -MANY_TEST_SLOTS, 0u);
        CHECK(fe->slot_scroll == MANY_TEST_SLOTS + saving - FE_SLOT_VISIBLE_ROWS);
        CHECK(point(fe, INQ_CMD_PRIMARY_ACTION,
                    inq_fe_slot_row_rect(fe, FE_SLOT_VISIBLE_ROWS - 1, fit)).kind ==
              INQ_FE_ACT_NONE);
        CHECK(fe->slot_selected == MANY_TEST_SLOTS - 1 + saving);

        struct inq_rect_i32 yes = inq_fe_confirm_btn_rect(fe, 0, fit);
        CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_slot_ctrl_rect(fe, 0, fit)).kind ==
              INQ_FE_ACT_NONE);
        CHECK(fe->confirm_kind == (saving ? FE_CONFIRM_SAVE_GAME : FE_CONFIRM_LOAD_GAME));
        act = point(fe, INQ_CMD_PRIMARY_ACTION, yes);
        CHECK(slot_action_matches(&act, saving ? INQ_FE_ACT_SAVE_SLOT : INQ_FE_ACT_LOAD_SLOT,
                                  oldest));

        CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_slot_ctrl_rect(fe, 1, fit)).kind ==
              INQ_FE_ACT_NONE);
        CHECK(fe->confirm_kind == FE_CONFIRM_DELETE_SLOT);
        act = point(fe, INQ_CMD_PRIMARY_ACTION, yes);
        CHECK(slot_action_matches(&act, INQ_FE_ACT_DELETE_SLOT, oldest));
    }

    inq_frontend_set_slot_mode(fe, true);
    CHECK(inq_frontend_set_save_slots(fe, slots, TEST_SLOT_COUNT));
    inq_frontend_open(fe, INQ_FE_MAIN, true);
    inq_frontend_set_slot_actions_disabled(fe, true);
    CHECK(!inq_fe_main_btn_enabled(fe, 2) && !inq_fe_main_btn_enabled(fe, 3));

    for (size_t i = 0; i < sizeof screens / sizeof screens[0]; ++i) {
        inq_frontend_set_slot_actions_disabled(fe, true);
        inq_frontend_open(fe, screens[i], true);
        if (screens[i] == INQ_FE_SAVE_GAME)
            send(fe, INQ_CMD_MENU_NAV, 1, 0u);
        CHECK(!inq_fe_slot_ctrl_enabled(fe, 0) && !inq_fe_slot_ctrl_enabled(fe, 1));
        CHECK(fe->focus_index == 0);

        inq_frontend_set_slot_actions_disabled(fe, false);
        CHECK(inq_fe_slot_ctrl_enabled(fe, 0) && inq_fe_slot_ctrl_enabled(fe, 1));
        send(fe, INQ_CMD_SCREEN_NEXT_TAB, 0, 0u);
        CHECK(fe->focus_index == 1);
        inq_frontend_set_slot_actions_disabled(fe, true);
        CHECK(fe->focus_index == 0);
    }

    inq_frontend_set_slot_actions_disabled(fe, false);
    inq_frontend_open(fe, INQ_FE_MAIN, true);
    CHECK(inq_fe_main_btn_enabled(fe, 2) && inq_fe_main_btn_enabled(fe, 3));
    result = EXIT_SUCCESS;

cleanup:
    inq_sw_fb_destroy(&slot_fb);
    inq_frontend_destroy(fe);
    return result;
}

static int test_mounted_frontend(void)
{
    const char *gd = getenv("INQ_GAMEDATA");
    if (!gd || !*gd)
        gd = getenv("INQ_GAMEDATA_DIR");
    if (!gd || !*gd)
        return 77;

    struct inq_frontend *fe = inq_frontend_create(gd);
    struct inq_world *w = calloc(1u, sizeof *w);
    struct inq_sw_fb fb = {0};
    struct inq_rect_i32 fit = inq_fe_calc_menu_fit(WIDTH, HEIGHT);
    uint64_t digests[MOUNTED_FRAMES];
    size_t index = 0u;
    int result = EXIT_FAILURE;

    CHECK(fe && w && inq_sw_fb_create(&fb, WIDTH, HEIGHT));
    inq_frontend_open(fe, INQ_FE_MAIN, true);
    CHECK(frame(fe, &fb, 11u, digests, index++));
    point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_main_btn_rect(fe, 4, fit));
    CHECK(fe->screen == INQ_FE_OPTIONS && fe->has_gfx_options);
    CHECK(frame(fe, &fb, 11u, digests, index++));
    CHECK(options_click(fe, 0).kind == INQ_FE_ACT_NONE);
    CHECK(fe->screen == INQ_FE_OPTIONS_VIDEO && fe->has_gfx_opt_video && fe->has_gfx_opt_video_row);
    CHECK(frame(fe, &fb, 11u, digests, index++));
    CHECK(options_click(fe, 0).kind == INQ_FE_ACT_NONE);
    CHECK(fe->screen == INQ_FE_OPTIONS && fe->focus_index == 0);
    CHECK(options_click(fe, 1).kind == INQ_FE_ACT_NONE);
    CHECK(fe->screen == INQ_FE_OPTIONS_AUDIO && fe->has_gfx_opt_audio && fe->has_gfx_opt_audio_bar);
    CHECK(frame(fe, &fb, 11u, digests, index++));
    struct inq_rect_i32 thumb100 = inq_fe_opt_audio_thumb_rect(fe, 0, 100u, fit);
    struct inq_fe_action action = point(fe, INQ_CMD_PRIMARY_ACTION, thumb100);
    CHECK(action.kind == INQ_FE_ACT_OPTIONS_CHANGED);
    CHECK(action.options.music_volume == 100u);
    action = point(fe, INQ_CMD_PRIMARY_ACTION, thumb100);
    CHECK(action.kind == INQ_FE_ACT_NONE);
    CHECK(inq_fe_opt_audio_row_volume(&fe->opt_draft, 0) == 100u);
    CHECK(send(fe, INQ_CMD_SCROLL, -1, 0u).kind == INQ_FE_ACT_NONE);
    CHECK(fe->opt_scroll == 1);
    CHECK(frame(fe, &fb, 11u, digests, index++));
    action = send(fe, INQ_CMD_MENU_CANCEL, 0, 0u);
    CHECK(action.kind == INQ_FE_ACT_OPTIONS_CHANGED && action.options.music_volume == 70u);
    CHECK(fe->screen == INQ_FE_OPTIONS && fe->focus_index == 1);
    CHECK(options_click(fe, 2).kind == INQ_FE_ACT_NONE);
    CHECK(fe->screen == INQ_FE_OPTIONS_CONTROLS &&
          fe->has_gfx_opt_controls && fe->has_gfx_opt_controls_row);
    CHECK(check_controls_rows(fe, fit));
    CHECK(frame(fe, &fb, 11u, digests, index++));
    CHECK(check_controls_scroll(fe, &fb));
    CHECK(send(fe, INQ_CMD_MENU_CONFIRM, 0, 0u).kind == INQ_FE_ACT_NONE);
    CHECK(fe->screen == INQ_FE_OPTIONS && fe->focus_index == 2);
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_main_btn_rect(fe, 4, fit)).kind == INQ_FE_ACT_NONE);
    CHECK(fe->screen == INQ_FE_MAIN && fe->focus_index == 4);
    for (size_t i = 1u; i < index; ++i)
        CHECK(digests[i] != 0u);
    inq_frontend_open(fe, INQ_FE_CREDITS, false);
    CHECK(frame(fe, &fb, 11u, digests, index++));
    int32_t max_scroll = inq_fe_credits_max_scroll(fe, fit);
    CHECK(max_scroll > 0);
    send(fe, INQ_CMD_SCROLL, -1000, 0u);
    CHECK(fe->credits_scroll == max_scroll);
    struct inq_rect_i32 body = inq_fe_scale_rect(fit, (const int32_t[4]){445, 108, 505, 558});
    static struct inq_scene credits_scene;
    inq_frontend_render(fe, &credits_scene, WIDTH, HEIGHT, 0, 0);
    inq_frontend_end_frame(fe);
    int32_t first_y = INT32_MAX;
    int32_t last_y = INT32_MIN;
    int64_t bottom = (int64_t)body.y + body.h;
    for (uint32_t i = 0; i < credits_scene.count; ++i) {
        const struct inq_draw_cmd *c = &credits_scene.cmds[i];
        struct inq_rect_i32 vis = c->has_clip ? c->clip : c->dst;
        int64_t vis_bottom = (int64_t)vis.y + vis.h;
        if (c->kind == INQ_DRAW_SPRITE && c->layer == 1 && c->y_sort_key == 3 &&
            vis.y < bottom && vis_bottom > body.y) {
            CHECK(vis.y >= body.y && vis_bottom <= bottom);
            if (vis.y < first_y)
                first_y = vis.y;
            if (vis.y > last_y)
                last_y = vis.y;
        }
    }
    CHECK((int64_t)last_y - first_y > body.h / 2u);
    while (inq_frontend_pop_sfx(fe) != INQ_FE_SFX_NONE) {
    }
    point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_main_btn_rect(fe, 5, fit));
    CHECK(inq_frontend_screen(fe) == INQ_FE_MAIN);
    CHECK(inq_frontend_pop_sfx(fe) == INQ_FE_SFX_CLICK &&
          inq_frontend_pop_sfx(fe) == INQ_FE_SFX_NONE);

    struct inq_ani *resume_ani = NULL;
    for (size_t i = 0; i < fe->gfx_main.widget_count; ++i) {
        const struct inq_lgfx_widget *widget = &fe->gfx_main.widgets[i];
        if (strcmp(widget->name, "menu-resumegame_btr") == 0) {
            int32_t resume_anim_idx = widget->primary_anim_idx;
            CHECK(resume_anim_idx >= 0 && (size_t)resume_anim_idx < fe->gfx_main.anim_count);
            resume_ani = &fe->gfx_main.anims[resume_anim_idx];
            break;
        }
    }
    CHECK(resume_ani && resume_ani->frames && resume_ani->frame_count > 0u);
    const struct inq_ani original_resume_ani = *resume_ani;
    struct inq_rect_i32 resume_rect = inq_fe_main_btn_rect(fe, 1, fit);
    static struct inq_scene resume_scene;
    resume_ani->frames = &original_resume_ani.frames[0];
    resume_ani->frame_count = 1u;
    inq_frontend_render(fe, &resume_scene, WIDTH, HEIGHT, 0, 0);
    inq_frontend_end_frame(fe);
    resume_ani->frames = original_resume_ani.frames;
    resume_ani->frame_count = original_resume_ani.frame_count;
    bool found_dimmed_resume = false;
    for (uint32_t i = 0; i < resume_scene.count; ++i) {
        const struct inq_draw_cmd *c = &resume_scene.cmds[i];
        if (c->kind == INQ_DRAW_SPRITE &&
            c->dst.x < (int64_t)resume_rect.x + resume_rect.w &&
            (int64_t)c->dst.x + c->dst.w > resume_rect.x &&
            c->dst.y < (int64_t)resume_rect.y + resume_rect.h &&
            (int64_t)c->dst.y + c->dst.h > resume_rect.y &&
            c->color.r < 255u && c->color.a < 255u) {
            found_dimmed_resume = true;
            break;
        }
    }
    CHECK(found_dimmed_resume);
    CHECK(frame(fe, &fb, 11u, digests, index++));

    int32_t anim_idx = -1;
    for (size_t i = 0; i < fe->gfx_main.widget_count; ++i) {
        const struct inq_lgfx_widget *widget = &fe->gfx_main.widgets[i];
        if (strcmp(widget->name, "menu-newgame_btn") == 0) {
            anim_idx = widget->primary_anim_idx;
            break;
        }
    }
    CHECK(anim_idx >= 0 && (size_t)anim_idx < fe->gfx_main.anim_count);
    int32_t box_width = fe->gfx_main.anims[anim_idx].box[2];
    fe->gfx_main.anims[anim_idx].box[2] = 0;
    struct inq_rect_i32 btn_rect = inq_fe_main_btn_rect(fe, 0, fit);
    static struct inq_scene button_scene;
    inq_frontend_render(fe, &button_scene, WIDTH, HEIGHT, 0, 0);
    inq_frontend_end_frame(fe);
    fe->gfx_main.anims[anim_idx].box[2] = box_width;
    bool found_button = false;
    for (uint32_t i = 0; i < button_scene.count; ++i) {
        const struct inq_draw_cmd *c = &button_scene.cmds[i];
        if (c->layer == 0 && c->y_sort_key == 1 && c->kind == INQ_DRAW_SPRITE &&
            c->dst.x == btn_rect.x && c->dst.y == btn_rect.y &&
            c->dst.w == btn_rect.w && c->dst.h == btn_rect.h) {
            found_button = true;
            break;
        }
    }
    CHECK(found_button);

    point(fe, INQ_CMD_PRIMARY_ACTION, (struct inq_rect_i32){135, 66, 1, 1});
    CHECK(inq_frontend_screen(fe) == INQ_FE_DIFFICULTY);
    CHECK(frame(fe, &fb, 11u, digests, index++));
    activate(fe, 1);
    CHECK(inq_frontend_screen(fe) == INQ_FE_SELECT_PLAYER);
    for (int32_t cls = 0; cls < INQ_CLASS_COUNT; ++cls) {
        point(fe, INQ_CMD_CURSOR_MOVE, inq_fe_select_btn_rect(fe, cls, fit));
        CHECK(fe->hover_index == cls);
        CHECK(frame(fe, &fb, 11u, digests, index++));
    }

    const struct inq_ani *intro = inq_fe_find_widget_anim(&fe->gfx_select, "priest-intro");
    CHECK(intro && intro->enabled && intro->frame_count > 0 &&
          intro->box[2] > 0 && intro->box[3] > 0);
    fe->focus_index = INQ_CLASS_THIEF;
    struct inq_rect_i32 loiter_rect = inq_fe_select_figure_rect(fe, INQ_CLASS_PRIEST, fit);
    fe->focus_index = INQ_CLASS_PRIEST;
    struct inq_rect_i32 active_rect = inq_fe_select_figure_rect(fe, INQ_CLASS_PRIEST, fit);
    struct inq_rect_i32 expected_rect = inq_fe_scale_rect(fit, intro->box);
    CHECK(active_rect.x == expected_rect.x && active_rect.y == expected_rect.y &&
          active_rect.w == expected_rect.w && active_rect.h == expected_rect.h);
    struct inq_ani *priest_intro = &fe->gfx_select.anims[intro - fe->gfx_select.anims];
    int32_t original_intro_box[4];
    memcpy(original_intro_box, priest_intro->box, sizeof original_intro_box);
    priest_intro->box[0] = 1024;
    fe->focus_index = INQ_CLASS_THIEF;
    point(fe, INQ_CMD_CURSOR_MOVE, loiter_rect);
    bool priest_focused = fe->focus_index == INQ_CLASS_PRIEST;
    point(fe, INQ_CMD_PRIMARY_ACTION, loiter_rect);
    memcpy(priest_intro->box, original_intro_box, sizeof original_intro_box);
    CHECK(priest_focused);
    CHECK(inq_frontend_screen(fe) == INQ_FE_ATTRIB && fe->draft.player_class == INQ_CLASS_PRIEST);
    const struct inq_ani *stamina_ani =
        inq_fe_find_widget_anim(&fe->gfx_attrib, "newgame-attribs-stamina_dw");
    const struct inq_ani *mana_ani =
        inq_fe_find_widget_anim(&fe->gfx_attrib, "newgame-attribs-mana_dw");
    CHECK(stamina_ani && mana_ani && stamina_ani->box[2] > 0 && mana_ani->box[2] > 0);
    struct inq_rect_i32 stamina_box = inq_fe_scale_rect(fit, stamina_ani->box);
    struct inq_rect_i32 mana_box = inq_fe_scale_rect(fit, mana_ani->box);
    const struct inq_rect_i32 meter_boxes[] = {stamina_box, mana_box};
    int32_t baseline_str = fe->draft.str;
    static struct inq_scene scene_before, scene_after;
    struct inq_scene *const scenes[] = {&scene_before, &scene_after};
    uint64_t meter_digests[2][2];
    for (size_t sample = 0; sample < 2; ++sample) {
        if (sample == 1) {
            point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_attrib_ctrl_rect(fe, 0, fit));
            CHECK(fe->draft.str == baseline_str + 1 && fe->points_left == FE_ATTRIB_POINTS_INIT - 1);
        }
        struct inq_scene *scene = scenes[sample];
        inq_frontend_render(fe, scene, WIDTH, HEIGHT, 0, 0);
        for (size_t meter = 0; meter < 2; ++meter) {
            struct inq_hash64 hash;
            inq_hash64_init(&hash);
            struct inq_rect_i32 box = meter_boxes[meter];
            for (uint32_t i = 0; i < scene->count; ++i) {
                const struct inq_draw_cmd *c = &scene->cmds[i];
                struct inq_rect_i32 dst = c->dst;
                if (c->kind != INQ_DRAW_SPRITE || dst.w <= 0 || dst.h <= 0 ||
                    dst.x >= (int64_t)box.x + box.w || box.x >= (int64_t)dst.x + dst.w ||
                    dst.y >= (int64_t)box.y + box.h || box.y >= (int64_t)dst.y + dst.h)
                    continue;
                inq_hash64_i64_le(&hash, dst.x);
                inq_hash64_i64_le(&hash, dst.y);
                inq_hash64_i64_le(&hash, dst.w);
                inq_hash64_i64_le(&hash, dst.h);
                inq_hash64_i64_le(&hash, c->src.x);
                inq_hash64_i64_le(&hash, c->src.y);
                inq_hash64_i64_le(&hash, c->src.w);
                inq_hash64_i64_le(&hash, c->src.h);
                for (uint32_t y = 0; y < c->sprite.h; ++y) {
                    const uint8_t *row = c->sprite.rgba + (size_t)y * c->sprite.stride_bytes;
                    inq_hash64_bytes(&hash, row, (size_t)c->sprite.w * 4u);
                }
            }
            meter_digests[sample][meter] = inq_hash64_finish(&hash);
        }
        inq_frontend_end_frame(fe);
    }
    CHECK(meter_digests[1][0] != meter_digests[0][0]);
    CHECK(meter_digests[1][1] == meter_digests[0][1]);
    point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_attrib_ctrl_rect(fe, 5, fit));
    CHECK(fe->draft.str == baseline_str && fe->points_left == FE_ATTRIB_POINTS_INIT);
    clear_name(fe);
    for (const char *c = "Jan"; *c; ++c)
        send(fe, INQ_CMD_TEXT_CHAR, 0, (uint32_t)(unsigned char)*c);
    int32_t intel = fe->draft.intel;
    struct inq_rect_i32 int_up = inq_fe_attrib_ctrl_rect(fe, 2, fit);
    point(fe, INQ_CMD_PRIMARY_ACTION, int_up);
    point(fe, INQ_CMD_PRIMARY_ACTION, int_up);
    CHECK(fe->draft.intel == intel + 2 && fe->points_left == FE_ATTRIB_POINTS_INIT - 2);
    point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_attrib_ctrl_rect(fe, 16, fit));
    point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_attrib_ctrl_rect(fe, 18, fit));
    CHECK(fe->white_magic_left == 1 && fe->black_magic_left == 0);
    point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_attrib_ctrl_rect(fe, 11, fit));
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_attrib_ctrl_rect(fe, 12, fit)).kind == INQ_FE_ACT_NONE);
    CHECK(fe->confirm_kind == FE_CONFIRM_AUTO_POINTS);
    uint64_t modal_digest[1];
    CHECK(frame(fe, &fb, 11u, modal_digest, 0u));
    struct inq_fe_action act = point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_confirm_btn_rect(fe, 0, fit));
    CHECK(act.kind == INQ_FE_ACT_NONE && fe->points_left == 0);
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_attrib_ctrl_rect(fe, 12, fit)).kind == INQ_FE_ACT_NONE);
    CHECK(fe->confirm_kind == FE_CONFIRM_AUTO_BOOKS);
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_confirm_btn_rect(fe, 0, fit)).kind == INQ_FE_ACT_NONE);
    act = point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_attrib_ctrl_rect(fe, 12, fit));
    CHECK(act.kind == INQ_FE_ACT_START_NEW_GAME);
    const struct inq_fe_new_game *game = &act.new_game;
    CHECK(game->magic_school_mask ==
          ((1u << INQ_MAGIC_DIVINE) | (1u << INQ_MAGIC_MIRACLES) | (1u << INQ_MAGIC_HERETICAL)));
    struct inq_world_create_opts wopts = {
        .level_name = "hillbrandt", .player_class = game->player_class,
        .portrait_index = game->portrait_index, .difficulty = game->difficulty,
        .player_name = game->player_name, .has_custom_stats = true,
        .magic_school_mask = game->magic_school_mask,
        .str = game->str, .dex = game->dex, .con = game->con, .intel = game->intel, .cha = game->speed
    };
    struct inq_world_create_opts bad_opts = wopts;
    bad_opts.magic_school_mask = 0x40u;
    CHECK(!inq_world_init_ex(w, gd, &bad_opts, WIDTH, HEIGHT));
    CHECK(inq_world_init_ex(w, gd, &wopts, WIDTH, HEIGHT));
    CHECK(inq_world_magic_school_unlocked(w, INQ_MAGIC_DIVINE) &&
          inq_world_magic_school_unlocked(w, INQ_MAGIC_MIRACLES) &&
          inq_world_magic_school_unlocked(w, INQ_MAGIC_HERETICAL) &&
          !inq_world_magic_school_unlocked(w, INQ_MAGIC_TRUE_FAITH) &&
          inq_world_magic_school_rank(w, INQ_MAGIC_MIRACLES) == 1);
    CHECK(w->player_class == INQ_CLASS_PRIEST && w->difficulty == 2u && w->portrait_index == 1u);
    CHECK(strcmp(w->player_name, "Jan") == 0 && w->intel == game->intel);

    for (int32_t cls = 0; cls < INQ_CLASS_COUNT; ++cls) {
        inq_frontend_open(fe, INQ_FE_SELECT_PLAYER, false);
        point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_select_btn_rect(fe, cls, fit));
        CHECK(inq_frontend_screen(fe) == INQ_FE_ATTRIB && (int32_t)fe->draft.player_class == cls);
        CHECK(fe->default_class_names[cls][0] != '\0');
        CHECK(strcmp(fe->draft.player_name, fe->default_class_names[cls]) == 0);
        if (cls == INQ_CLASS_PALADIN) {
            uint64_t tome_before = 0, tome_after = 0;
            struct inq_rect_i32 white_tome = inq_fe_attrib_ctrl_rect(fe, 14, fit);
            CHECK(frame(fe, &fb, 11u, &tome_before, 0u));
            point(fe, INQ_CMD_PRIMARY_ACTION, white_tome);
            CHECK(fe->white_magic_left == 1 && frame(fe, &fb, 11u, &tome_after, 0u) &&
                  tome_after != tome_before);
            point(fe, INQ_CMD_PRIMARY_ACTION, white_tome);
        }
        for (uint8_t portrait = 0u; portrait < 4u; ++portrait) {
            CHECK(fe->draft.portrait_index == portrait);
            CHECK(index < MOUNTED_FRAMES);
            CHECK(frame(fe, &fb, 11u, digests, index++));
            point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_attrib_ctrl_rect(fe, 11, fit));
        }
    }
    for (size_t i = 0; i < index; ++i)
        CHECK(modal_digest[0] != digests[i]);
    CHECK(index == MOUNTED_FRAMES);

    CHECK(fe->has_gfx_attrib);
    fe->has_gfx_attrib = false;
    static struct inq_scene portrait_scene;
    inq_frontend_render(fe, &portrait_scene, WIDTH, HEIGHT, 0, 0);
    inq_frontend_end_frame(fe);
    bool found_portrait = false;
    for (uint32_t i = 0; i < portrait_scene.count; ++i) {
        const struct inq_draw_cmd *c = &portrait_scene.cmds[i];
        if (c->layer == 1 && c->y_sort_key == 0 && c->kind == INQ_DRAW_SPRITE) {
            found_portrait = true;
            break;
        }
    }
    CHECK(found_portrait);
    uint64_t portrait_digests[2];
    CHECK(frame(fe, &fb, 11u, portrait_digests, 0u));
    point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_attrib_ctrl_rect(fe, 11, fit));
    CHECK(fe->draft.portrait_index == 1u);
    CHECK(frame(fe, &fb, 11u, portrait_digests, 1u));
    fe->has_gfx_attrib = true;

    struct inq_save_slot_entry slots[TEST_SLOT_COUNT];
    uint64_t slot_digests[2];
    CHECK(fe->has_gfx_load && fe->has_gfx_save && fe->has_gfx_slotbox);
    fill_test_slots(slots, TEST_SLOT_COUNT);
    inq_frontend_set_slot_mode(fe, true);
    CHECK(inq_frontend_set_save_slots(fe, slots, TEST_SLOT_COUNT));
    inq_frontend_open(fe, INQ_FE_LOAD_GAME, true);
    CHECK(frame(fe, &fb, 11u, slot_digests, 0u));
    inq_frontend_open(fe, INQ_FE_SAVE_GAME, true);
    CHECK(frame(fe, &fb, 11u, slot_digests, 1u));
    CHECK(slot_digests[0] != 0u && slot_digests[1] != 0u);
    CHECK(inq_frontend_set_save_slots(fe, NULL, 0u));
    inq_frontend_set_slot_mode(fe, false);
    inq_frontend_close(fe);
    result = EXIT_SUCCESS;

cleanup:
    if (w)
        inq_world_destroy(w);
    free(w);
    inq_sw_fb_destroy(&fb);
    inq_frontend_destroy(fe);
    return result;
}

#if defined(__linux__)
static bool is_under_dir(const char *path, const char *base)
{
    size_t len = strlen(base);
    return strcmp(path, base) == 0 || (strncmp(path, base, len) == 0 && path[len] == '/');
}

static char *canonical_writable_dir(const char *cand)
{
    if (!cand || !cand[0])
        return NULL;
    char *real = realpath(cand, NULL);
    struct stat st;
    if (real && stat(real, &st) == 0 && S_ISDIR(st.st_mode) && access(real, W_OK | X_OK) == 0)
        return real;
    free(real);
    return NULL;
}

static char *resolve_temp_root(void)
{
    char *storage = canonical_writable_dir("/srv/storage/tmp");
    if (!storage || strcmp(storage, "/srv/storage/tmp") != 0) {
        free(storage);
        return NULL;
    }
    char *env = canonical_writable_dir(getenv("TMPDIR"));
    if (env && is_under_dir(env, storage)) {
        free(storage);
        return env;
    }
    free(env);
    return storage;
}
#endif

static int test_unit_slot_bind(void)
{
    struct inq_frontend *fe = inq_frontend_create(NULL);
    int result = EXIT_FAILURE;
#if defined(__linux__)
    char *root = NULL;
    char dir[512];
    bool created = false;
    const char *names[] = {"save_0001.inqs", "save_0002.inqs", "save_0003.inqs",
                           ".inqs.lock", ".inqs.tmp"};
    char paths[sizeof names / sizeof names[0]][600];
    bool paths_ready = false;
    struct inq_save_dir_scan *scan = NULL;
    struct inq_save_slot_cache *cache1 = NULL, *cache2 = NULL;
#endif

    CHECK(fe);
    inq_frontend_set_slot_mode(fe, true);
    inq_frontend_open(fe, INQ_FE_LOAD_GAME, false);
    CHECK(inq_frontend_set_save_slots(fe, NULL, 0u));
    uint64_t empty_hash = inq_frontend_visual_hash(fe);
    CHECK(inq_frontend_bind_save_slots(fe, NULL));
    CHECK(fe->slots == NULL && fe->slot_count == 0u && fe->slot_selected == -1);
    CHECK(inq_frontend_visual_hash(fe) == empty_hash);

#if defined(__linux__)
    if (inq_world_save_disk_supported()) {
        root = resolve_temp_root();
        if (!root) {
            fputs("SKIP disk frontend slot_bind: /srv/storage/tmp unavailable\n", stderr);
            result = EXIT_SUCCESS;
            goto cleanup;
        }
        int dir_len = snprintf(dir, sizeof dir, "%s/inq-frontend-slots-XXXXXX", root);
        CHECK(dir_len > 0 && (size_t)dir_len < sizeof dir);
        CHECK(mkdtemp(dir) != NULL);
        created = true;
        CHECK(chmod(dir, 0700) == 0);
        for (size_t i = 0u; i < sizeof names / sizeof names[0]; ++i) {
            int len = snprintf(paths[i], sizeof paths[0], "%s/%s", dir, names[i]);
            CHECK(len > 0 && (size_t)len < sizeof paths[0]);
        }
        paths_ready = true;

        const struct inq_world_save save = {
            .level_name = "hillbrandt", .active_npc_index = -1, .pending_index = -1, .level = 1
        };
        struct inq_save_meta meta = {
            .mode = INQ_SAVE_MODE_CLASSIC, .level_name = "hillbrandt", .level = 1
        };
        for (size_t i = 0u; i < 2u; ++i) {
            ++meta.saved_unix_sec;
            CHECK(inq_world_save_write_file(paths[i], &save, &meta) == INQ_SAVE_WRITE_OK);
        }
        scan = inq_world_save_scan_begin_cached(dir, meta.mode, NULL);
        CHECK(scan && inq_world_save_scan_step(scan, 0u, 0u) == INQ_SAVE_SCAN_DONE);
        cache1 = inq_world_save_scan_take_cache(scan);
        CHECK(cache1);
        inq_world_save_scan_destroy(scan);
        scan = NULL;

        size_t count1;
        const struct inq_save_slot_entry *entries1 = inq_world_save_slot_cache_entries(cache1, &count1);
        CHECK(entries1 && count1 == 2u);
        CHECK(inq_frontend_set_save_slots(fe, entries1, count1));
        uint64_t copied_hash = inq_frontend_visual_hash(fe);
        CHECK(inq_frontend_bind_save_slots(fe, cache1));
        CHECK(fe->slots == entries1 && fe->owned_slots == NULL);
        CHECK(inq_frontend_visual_hash(fe) == copied_hash);

        struct inq_rect_i32 fit = inq_fe_calc_menu_fit(WIDTH, HEIGHT);
        point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_slot_row_rect(fe, 1, fit));
        CHECK(fe->slot_selected == 1 && strcmp(fe->slots[1].filename, names[0]) == 0);
        ++meta.saved_unix_sec;
        CHECK(inq_world_save_write_file(paths[2], &save, &meta) == INQ_SAVE_WRITE_OK);
        scan = inq_world_save_scan_begin_cached(dir, meta.mode, cache1);
        CHECK(scan && inq_world_save_scan_step(scan, 0u, 0u) == INQ_SAVE_SCAN_DONE);
        cache2 = inq_world_save_scan_take_cache(scan);
        CHECK(cache2);
        inq_world_save_scan_destroy(scan);
        scan = NULL;

        CHECK(inq_frontend_set_save_slots(fe, entries1, count1));
        CHECK(fe->owned_slots && fe->slot_selected == 1);
        CHECK(inq_frontend_bind_save_slots(fe, cache2));
        CHECK(fe->owned_slots == NULL && fe->slot_count == 3u && fe->slot_selected == 2);
        CHECK(strcmp(fe->slots[2].filename, names[0]) == 0);
    }
#endif
    result = EXIT_SUCCESS;

cleanup:
    if (fe)
        (void)inq_frontend_bind_save_slots(fe, NULL);
#if defined(__linux__)
    inq_world_save_scan_destroy(scan);
    inq_world_save_slot_cache_destroy(cache2);
    inq_world_save_slot_cache_destroy(cache1);
    if (paths_ready) {
        for (size_t i = 0u; i < sizeof names / sizeof names[0]; ++i)
            (void)unlink(paths[i]);
    }
    if (created)
        (void)rmdir(dir);
    free(root);
#endif
    inq_frontend_destroy(fe);
    return result;
}

static int test_hub_primary_keys(void)
{
    int result = EXIT_FAILURE;
    struct inq_world *w = calloc(1u, sizeof *w);
    struct inq_eternal_state st;
    struct inq_eternal_vault vault;
    struct inq_eternal_runtime rt = { 0 };
    struct inq_eternal_hub_ui ui;
    bool close = true, dirty = true;
    CHECK(w != NULL);
    inq_eternal_state_init(&st, 42u, INQ_ETERNAL_PENITENT, 1u, false, 0u, "Tester");
    inq_eternal_vault_init(&vault);
    inq_eternal_hub_init(&ui);
    CHECK(inq_eternal_hub_key(&ui, w, &st, &vault, &rt, INQ_HUB_KEY_CONFIRM, &close, &dirty));
    CHECK(st.has_active_warrant && !close && !dirty);
    CHECK(inq_eternal_warrant_record_kill(&st, st.active_warrant.kills_required));
    CHECK(inq_eternal_hub_key(&ui, w, &st, &vault, &rt, INQ_HUB_KEY_CONFIRM, &close, &dirty));
    CHECK(!st.has_active_warrant && st.warrants_completed == 1u);
    ui.tab = 4;
    CHECK(!inq_eternal_hub_key(&ui, w, &st, &vault, &rt, INQ_HUB_KEY_CONFIRM, &close, &dirty));
    result = EXIT_SUCCESS;
cleanup:
    if (w) free(w->script_flags);
    free(w);
    return result;
}

static int test_localized_unit_render(void)
{
    const enum inq_lang langs[] = {INQ_LANG_CZ, INQ_LANG_FR, INQ_LANG_ES};
    const char *names[] = {"ěščřžýáíéůúďťň", "éèêëàâçîïôùûüœ", "áéíóúüñ¿¡"};
    const enum inq_fe_screen screens[] = {
        INQ_FE_MAIN, INQ_FE_DIFFICULTY, INQ_FE_SELECT_PLAYER, INQ_FE_ATTRIB,
        INQ_FE_OPTIONS, INQ_FE_OPTIONS_VIDEO, INQ_FE_OPTIONS_AUDIO, INQ_FE_OPTIONS_CONTROLS
    };
    struct inq_frontend *fe = NULL;
    struct inq_sw_fb fb = {0};
    static struct inq_scene scene;
    int result = EXIT_FAILURE;
    CHECK(inq_sw_fb_create(&fb, WIDTH, HEIGHT));
    for (size_t l = 0u; l < sizeof langs / sizeof langs[0]; ++l) {
        fe = inq_frontend_create_lang(NULL, langs[l]);
        CHECK(fe);
        for (size_t i = 0u; i < sizeof screens / sizeof screens[0]; ++i) {
            inq_frontend_open(fe, screens[i], false);
            if (screens[i] == INQ_FE_ATTRIB) {
                set_name(fe, names[l]);
                CHECK(strcmp(fe->name_edit, names[l]) == 0);
            }
            inq_frontend_render(fe, &scene, WIDTH, HEIGHT, 0, 0);
            inq_scene_sort(&scene);
            CHECK(scene.count > 0u && scene.overflow_count == 0u &&
                  inq_sw_fb_render_scene(&fb, &scene));
            inq_frontend_end_frame(fe);
        }
        inq_frontend_destroy(fe);
        fe = NULL;
    }
    result = EXIT_SUCCESS;
cleanup:
    inq_frontend_destroy(fe);
    inq_sw_fb_destroy(&fb);
    return result;
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--mounted-only") == 0)
        return test_mounted_frontend();
    if (argc != 1 && (argc != 2 || strcmp(argv[1], "--unit-only") != 0)) {
        fprintf(stderr, "Usage: %s [--unit-only | --mounted-only]\n", argv[0]);
        return EXIT_FAILURE;
    }
    int result = test_localized_unit_render();
    if (result == EXIT_SUCCESS)
        result = test_hub_primary_keys();
    if (result == EXIT_SUCCESS)
        result = test_class_animation();
    if (result == EXIT_SUCCESS)
        result = test_unit_frontend();
    if (result == EXIT_SUCCESS)
        result = test_unit_slots();
    if (result == EXIT_SUCCESS)
        result = test_unit_slot_refresh();
    if (result == EXIT_SUCCESS)
        result = test_unit_slot_render();
    if (result == EXIT_SUCCESS)
        result = test_unit_slot_bind();
    if (result == EXIT_SUCCESS && argc == 1)
        result = test_mounted_frontend();
    return result == 77 ? EXIT_SUCCESS : result;
}
