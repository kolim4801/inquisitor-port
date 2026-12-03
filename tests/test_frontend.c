/* SPDX-License-Identifier: GPL-3.0-or-later */

#include "input/input.h"
#include "ui/frontend_priv.h"

#include <SDL.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "%s:%d: %s failed\n", __func__, __LINE__, #condition); \
        goto cleanup; \
    } \
} while (0)

enum { WIDTH = 800, HEIGHT = 600, MOUNTED_FRAMES = 5 + INQ_CLASS_COUNT * (1 + 4) };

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
    uint64_t missing_digest;
    CHECK(fe->gfx_main.widget_count == 0u);
    fe->has_gfx_main = true;
    CHECK(frame(fe, &fb, 20u, &missing_digest, 0u));
    fe->has_gfx_main = false;
    inq_frontend_set_options(fe, 5u, 5u, 5u);
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_main_btn_rect(fe, 4, fit)).kind == INQ_FE_ACT_NONE);
    CHECK(inq_frontend_screen(fe) == INQ_FE_OPTIONS);
    CHECK(inq_frontend_pop_sfx(fe) == INQ_FE_SFX_CLICK);
    for (int32_t row = 0; row < 3; ++row) {
        struct inq_rect_i32 minus = inq_fe_options_ctrl_rect(fe, row * 2, fit);
        struct inq_rect_i32 plus = inq_fe_options_ctrl_rect(fe, row * 2 + 1, fit);
        struct inq_input_cmd left = {.kind = INQ_CMD_MENU_NAV, .dx = -1};
        struct inq_input_cmd right = {.kind = INQ_CMD_MENU_NAV, .dx = 1};
        point(fe, INQ_CMD_CURSOR_MOVE, minus);
        struct inq_fe_action volume = point(fe, INQ_CMD_PRIMARY_ACTION, minus);
        CHECK(volume.kind == INQ_FE_ACT_OPTIONS_CHANGED);
        CHECK(volume.options.master_volume == (row == 0 ? 0u : 90u));
        CHECK(volume.options.music_volume == (row == 0 ? 5u : row == 1 ? 0u : 90u));
        CHECK(volume.options.sfx_volume == (row == 2 ? 0u : 5u));
        CHECK(inq_frontend_pop_sfx(fe) == INQ_FE_SFX_CLICK);
        CHECK(apply(fe, left).kind == INQ_FE_ACT_NONE);
        CHECK(inq_frontend_pop_sfx(fe) == INQ_FE_SFX_NONE);

        uint64_t options_digest[2];
        uint64_t options_hash = inq_frontend_visual_hash(fe);
        CHECK(frame(fe, &fb, 20u, options_digest, 0u));
        CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, plus).kind == INQ_FE_ACT_OPTIONS_CHANGED);
        CHECK(inq_frontend_pop_sfx(fe) == INQ_FE_SFX_CLICK);
        CHECK(inq_frontend_visual_hash(fe) != options_hash);
        CHECK(frame(fe, &fb, 20u, options_digest, 1u));

        for (unsigned expected = 20u; expected <= 100u; expected += 10u) {
            volume = apply(fe, right);
            CHECK(volume.kind == INQ_FE_ACT_OPTIONS_CHANGED);
            const uint32_t values[] = {volume.options.master_volume, volume.options.music_volume,
                                       volume.options.sfx_volume};
            CHECK(values[row] == expected);
            CHECK(inq_frontend_pop_sfx(fe) == INQ_FE_SFX_CLICK);
        }
        CHECK(apply(fe, right).kind == INQ_FE_ACT_NONE);
        CHECK(inq_frontend_pop_sfx(fe) == INQ_FE_SFX_NONE);
        volume = apply(fe, left);
        CHECK(volume.kind == INQ_FE_ACT_OPTIONS_CHANGED);
        const uint32_t values[] = {volume.options.master_volume, volume.options.music_volume,
                                   volume.options.sfx_volume};
        CHECK(values[row] == 90u);
        CHECK(inq_frontend_pop_sfx(fe) == INQ_FE_SFX_CLICK);
    }
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_options_ctrl_rect(fe, 6, fit)).kind == INQ_FE_ACT_NONE);
    CHECK(inq_frontend_screen(fe) == INQ_FE_MAIN && fe->focus_index == 4);
    CHECK(inq_frontend_pop_sfx(fe) == INQ_FE_SFX_CLICK);
    inq_frontend_set_options(fe, 100u, 100u, 100u);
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
    CHECK(draft.player_class == INQ_CLASS_PRIEST && points == 10);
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
    CHECK(trimmed.kind == INQ_FE_ACT_START_NEW_GAME);
    CHECK(strcmp(trimmed.new_game.player_name, name_31) == 0);

    inq_frontend_open(fe, INQ_FE_SELECT_PLAYER, true);
    activate(fe, 0);
    CHECK(inq_frontend_screen(fe) == INQ_FE_ATTRIB && fe->draft.player_class == INQ_CLASS_PRIEST);
    CHECK(fe->points_left == 10);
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
    CHECK(fe->draft.str == base.str + 1 && fe->points_left == 9);
    CHECK(inq_frontend_pop_sfx(fe) == INQ_FE_SFX_STAT_POINT);
    activate(fe, 5);
    CHECK(fe->draft.str == base.str && fe->points_left == 10);
    CHECK(inq_frontend_pop_sfx(fe) == INQ_FE_SFX_STAT_POINT);
    activate(fe, 0);
    CHECK(fe->draft.str == base.str && fe->points_left == 10);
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
    CHECK(fe->draft.str == base.str + 1 && fe->points_left == 9);
    send(fe, INQ_CMD_MENU_CANCEL, 0, 0u);
    CHECK(inq_frontend_screen(fe) == INQ_FE_SELECT_PLAYER);
    send(fe, INQ_CMD_MENU_CONFIRM, 0, 0u);
    CHECK(inq_frontend_screen(fe) == INQ_FE_ATTRIB);
    CHECK(strcmp(fe->draft.player_name, "Tom\xc3\xa1") == 0);
    CHECK(fe->draft.portrait_index == 3u);
    CHECK(fe->draft.str == base.str + 1 && fe->points_left == 9);
    CHECK(fe->focus_index == 0);
    activate(fe, 5);
    CHECK(fe->draft.str == base.str && fe->points_left == 10);
    CHECK(fe->focus_index == 5);

    CHECK(activate(fe, 7).kind == INQ_FE_ACT_NONE && fe->confirm_kind == FE_CONFIRM_AUTO_POINTS);
    /* Simulate an overlength name at confirmation, after the Start button's check. */
    fe->name_edit_len = sizeof fe->draft.player_name;
    memset(fe->name_edit, 'a', fe->name_edit_len);
    fe->name_edit[fe->name_edit_len] = '\0';
    fe->draft.player_name[0] = '\0';
    CHECK(activate(fe, 0).kind == INQ_FE_ACT_NONE);
    CHECK(fe->confirm_kind == FE_CONFIRM_NONE && strcmp(fe->status_msg, too_long) == 0);
    CHECK(fe->points_left == 10 && fe->draft.str == base.str && fe->draft.dex == base.dex &&
          fe->draft.con == base.con && fe->draft.intel == base.intel && fe->draft.speed == base.speed);
    set_name(fe, "Tom\xc3\xa1");
    CHECK(fe->status_msg[0] == '\0');
    CHECK(activate(fe, 0).kind == INQ_FE_ACT_NONE && fe->confirm_kind == FE_CONFIRM_AUTO_POINTS);
    struct inq_fe_action act = activate(fe, 0);
    CHECK(act.kind == INQ_FE_ACT_START_NEW_GAME);
    CHECK(fe->points_left == 10 && fe->draft.str == base.str && fe->draft.dex == base.dex &&
          fe->draft.con == base.con && fe->draft.intel == base.intel && fe->draft.speed == base.speed);
    CHECK(strcmp(act.new_game.player_name, "Tom\xc3\xa1") == 0);
    CHECK(act.new_game.player_class == INQ_CLASS_PRIEST &&
          act.new_game.portrait_index == 3u && act.new_game.difficulty == 2u);
    CHECK(act.new_game.str + act.new_game.dex + act.new_game.con + act.new_game.intel +
          act.new_game.speed == base.str + base.dex + base.con + base.intel + base.speed + 10);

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
    result = EXIT_SUCCESS;

cleanup:
    inq_frontend_destroy(long_fe);
    inq_sw_fb_destroy(&fb_hd);
    inq_sw_fb_destroy(&fb);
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
    CHECK(inq_frontend_screen(fe) == INQ_FE_OPTIONS);
    CHECK(frame(fe, &fb, 11u, digests, index++));
    point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_options_ctrl_rect(fe, 6, fit));
    CHECK(inq_frontend_screen(fe) == INQ_FE_MAIN);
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
            CHECK(fe->draft.str == baseline_str + 1 && fe->points_left == 9);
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
    CHECK(fe->draft.str == baseline_str && fe->points_left == 10);
    clear_name(fe);
    for (const char *c = "Jan"; *c; ++c)
        send(fe, INQ_CMD_TEXT_CHAR, 0, (uint32_t)(unsigned char)*c);
    int32_t intel = fe->draft.intel;
    struct inq_rect_i32 int_up = inq_fe_attrib_ctrl_rect(fe, 2, fit);
    point(fe, INQ_CMD_PRIMARY_ACTION, int_up);
    point(fe, INQ_CMD_PRIMARY_ACTION, int_up);
    CHECK(fe->draft.intel == intel + 2 && fe->points_left == 8);
    point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_attrib_ctrl_rect(fe, 11, fit));
    CHECK(point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_attrib_ctrl_rect(fe, 12, fit)).kind == INQ_FE_ACT_NONE);
    CHECK(fe->confirm_kind == FE_CONFIRM_AUTO_POINTS);
    uint64_t modal_digest[1];
    CHECK(frame(fe, &fb, 11u, modal_digest, 0u));
    struct inq_fe_action act = point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_confirm_btn_rect(fe, 0, fit));
    CHECK(act.kind == INQ_FE_ACT_START_NEW_GAME);
    const struct inq_fe_new_game *game = &act.new_game;
    struct inq_world_create_opts wopts = {
        .level_name = "hillbrandt", .player_class = game->player_class,
        .portrait_index = game->portrait_index, .difficulty = game->difficulty,
        .player_name = game->player_name, .has_custom_stats = true,
        .str = game->str, .dex = game->dex, .con = game->con, .intel = game->intel, .cha = game->speed
    };
    CHECK(inq_world_init_ex(w, gd, &wopts, WIDTH, HEIGHT));
    CHECK(w->player_class == INQ_CLASS_PRIEST && w->difficulty == 2u && w->portrait_index == 1u);
    CHECK(strcmp(w->player_name, "Jan") == 0 && w->intel == game->intel);

    for (int32_t cls = 0; cls < INQ_CLASS_COUNT; ++cls) {
        inq_frontend_open(fe, INQ_FE_SELECT_PLAYER, false);
        point(fe, INQ_CMD_PRIMARY_ACTION, inq_fe_select_btn_rect(fe, cls, fit));
        CHECK(inq_frontend_screen(fe) == INQ_FE_ATTRIB && (int32_t)fe->draft.player_class == cls);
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
    result = EXIT_SUCCESS;

cleanup:
    if (w)
        inq_world_destroy(w);
    free(w);
    inq_sw_fb_destroy(&fb);
    inq_frontend_destroy(fe);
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
    int result = test_unit_frontend();
    if (result == EXIT_SUCCESS && argc == 1)
        result = test_mounted_frontend();
    return result == 77 ? EXIT_SUCCESS : result;
}
