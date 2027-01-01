/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include <errno.h>
#include <inttypes.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#else
#include <windows.h>
#endif
#include <SDL.h>

#include "audio/audio.h"
#include "core/core.h"
#include "endgame/endgame.h"
#include "input/input.h"
#include "platform/platform.h"
#include "render/render.h"
#include "render/display_layout.h"
#include "sim/sim.h"
#include "sim/world.h"
#include "sim/world_save_io.h"
#include "sim/classic_save.h"
#include "ui/world_render.h"
#include "ui/side_borders.h"
#include "ui/frontend.h"
#include "ui/eternal_hub.h"
#include "ui/hud_qol.h"
#include "video/video.h"

static bool parse_tick_count(const char *s, uint64_t *out)
{
    if (!s || s[0] == '\0') return false;
    uint64_t v = 0u;
    for (size_t i = 0u; s[i] != '\0'; ++i) {
        if (s[i] < '0' || s[i] > '9') return false;
        v = v * 10u + (uint64_t)(s[i] - '0');
        if (v > UINT64_C(1000000)) return false;
    }
    *out = v;
    return true;
}

static bool parse_pace_mode(const char *s, enum inq_pace_mode *out)
{
    if (!s || !out) return false;
    if (strcmp(s, "event") == 0) { *out = INQ_PACE_EVENT_ONLY; return true; }
    if (strcmp(s, "adaptive") == 0) { *out = INQ_PACE_ADAPTIVE; return true; }
    if (strcmp(s, "active") == 0) { *out = INQ_PACE_ACTIVE; return true; }
    return false;
}

static bool parse_player_class(const char *s, enum inq_player_class *out)
{
    if (!s || !out) return false;
    char name[sizeof "paladin"];
    size_t i = 0u;
    for (; s[i] != '\0'; ++i) {
        if (i == sizeof name - 1u) return false;
        char c = s[i];
        name[i] = (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
    }
    name[i] = '\0';
    if (strcmp(name, "paladin") == 0) { *out = INQ_CLASS_PALADIN; return true; }
    if (strcmp(name, "priest") == 0) { *out = INQ_CLASS_PRIEST; return true; }
    if (strcmp(name, "thief") == 0) { *out = INQ_CLASS_THIEF; return true; }
    return false;
}

static bool parse_lang_arg(const char *s, enum inq_lang *out)
{
    if (!s || !out || !s[0] || !s[1] || s[2] != '\0') return false;
    char code[3] = {s[0], s[1], '\0'};
    for (size_t i = 0u; i < 2u; ++i) {
        if (code[i] >= 'A' && code[i] <= 'Z')
            code[i] = (char)(code[i] + ('a' - 'A'));
    }
    if (strcmp(code, "en") == 0) { *out = INQ_LANG_EN; return true; }
    if (strcmp(code, "cz") == 0) { *out = INQ_LANG_CZ; return true; }
    if (strcmp(code, "fr") == 0) { *out = INQ_LANG_FR; return true; }
    if (strcmp(code, "es") == 0) { *out = INQ_LANG_ES; return true; }
    return false;
}

static bool parse_seed_u64(const char *s, uint64_t *out)
{
    if (!s || s[0] < '0' || s[0] > '9') return false;
    int base = 10;
    const char *p = s;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        base = 16;
        p = s + 2;
        if (*p == '\0') return false;
    }
    for (size_t i = 0u; p[i] != '\0'; ++i) {
        unsigned char c = (unsigned char)p[i];
        bool ok = (c >= '0' && c <= '9') ||
                  (base == 16 && ((c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')));
        if (!ok) return false;
    }
    errno = 0;
    char *end = NULL;
    unsigned long long v = strtoull(s, &end, base);
    if (errno == ERANGE || !end || *end != '\0') return false;
    *out = (uint64_t)v;
    return true;
}

static bool parse_spawn_xy(const char *s, int32_t *out_x, int32_t *out_y)
{
    int32_t coords[2];
    for (size_t i = 0u; i < 2u; ++i) {
        const char *digits = (*s == '+' || *s == '-') ? s + 1 : s;
        const char *limit = digits;
        while (*limit >= '0' && *limit <= '9') ++limit;
        if (limit == digits || *limit != (i == 0u ? ',' : '\0')) return false;
        char *end;
        errno = 0;
        intmax_t value = strtoimax(s, &end, 10);
        if (errno == ERANGE || value < INT32_MIN || value > INT32_MAX ||
            end != limit) {
            return false;
        }
        coords[i] = (int32_t)value;
        if (i == 0u) s = end + 1;
    }
    *out_x = coords[0];
    *out_y = coords[1];
    return true;
}

struct visual_snapshot {
    uint8_t display_filter, borders;
    bool crt_scanlines, curved_screen, stretch_fill, borders_visible, tap_rmb_mode;
    uint32_t border_gen;
    uint8_t active_source;
    uint8_t world_trade_mode;
    int32_t ui_focus_col;
    int32_t ui_focus_row;
    int32_t drag_kind;
    char drag_label[48];
    int32_t ax[INQ_SIM_ACTOR_COUNT];
    int32_t ay[INQ_SIM_ACTOR_COUNT];
    int32_t hp[INQ_SIM_ACTOR_COUNT];
    uint32_t flags[INQ_SIM_ACTOR_COUNT];
    int32_t cursor_x;
    int32_t cursor_y;
    bool cursor_visible;
    int32_t ui_menu_index;
    int32_t ui_screen;
    int32_t scroll_offset;
    int32_t drag_x;
    int32_t drag_y;
    uint32_t hotbar_slot;
    uint32_t party_stance;
    uint32_t ui_confirm_count;
    uint32_t quicksave_flash;
    bool static_menu_mode;
    bool paused;
    bool drag_active;
    bool fe_open;
    uint64_t fe_hash;
    bool has_world;
    int32_t world_px;
    int32_t world_py;
    uint8_t world_dir;
    uint8_t world_player_class;
    uint8_t world_portrait_index;
    char world_player_name[32];
    bool world_moving;
    uint32_t world_anim_frame;
    uint32_t world_cursor_phase;
    uint8_t world_anim_mode;
    uint8_t world_cached_anim_src;
    bool vis_hashes_valid;
    uint64_t world_vis_anim_hash;
    int32_t world_cam_x;
    int32_t world_cam_y;
    uint32_t world_log_seq;
    int32_t world_log_scroll;
    uint32_t world_level_gen;
    uint64_t world_vis_npc_hash;
    uint64_t world_obj_hash;
    uint64_t world_dlg_hash;
    uint64_t world_combat_hash;
    uint8_t world_journal_tab;
    int32_t world_journal_detail_scroll;
    int32_t world_spellbook_detail_scroll;
    int32_t world_gold;
    uint32_t world_inv_count;
    uint32_t world_hotbar_slot;
    int32_t world_trade_npc;
    bool world_stealth_active;
    bool world_steal_mode;
    uint8_t world_inv_mode;
    int32_t world_alchemy_slot_a;
    int32_t world_container_obj;
    uint8_t world_party_stance;
    bool world_party_forbid_potion;
    uint32_t world_party_count;
    uint8_t world_combat_stance;
    bool world_run_mode;
    bool world_attack_mode;
    bool world_exhausted;
    bool world_defense_active;
    bool world_divine_active;
    uint8_t world_spellbook_tab, world_selected_catalog_spell;
    uint8_t world_spellbook_mode, world_selected_skill_row;
    uint8_t world_map_mode, world_act_banner;
    bool world_book_open;
    int32_t world_book_scroll, world_act_scroll;
    uint32_t world_magic_buff_mask;
    int32_t world_skill_points;
    char world_active_movie[64];
    uint64_t video_frame_seq;
    bool video_paused;
    bool eternal_active;
    bool eternal_fallen;
    uint8_t eternal_players;
    uint64_t eternal_seed, eternal_kills;
    uint32_t eternal_prestige;
    uint64_t eternal_digest;
};

struct interactive_ctx {
    struct inq_side_borders borders;
    struct inq_side_presses side_presses;
    bool side_borders_visible, tap_rmb_mode, border_stick_moving;
    const char *dump_presented_path;
    enum inq_save_mode save_mode;
    struct inq_eternal_state *eternal;
    struct inq_eternal_vault *eternal_vault;
    struct inq_eternal_vault *quicksave_eternal_vault;
    bool has_quicksave_eternal_vault;
    char active_save_path[800];
    struct inq_eternal_runtime eternal_rt;
    struct inq_eternal_hub_ui eternal_hub_ui;
    struct inq_world *qol_world;
    struct inq_world *gpu_preupload_world;
    uint32_t gpu_preupload_level_gen;
    bool gpu_scene_preuploaded;
    char eternal_vault_path[800];
    bool eternal_vault_dirty;
    bool eternal_tx_blocked;
    bool in_hub_tx;
    bool eternal_enabled;
    uint64_t eternal_boot_seed;
    enum inq_eternal_tier cli_eternal_tier;
    uint8_t cli_eternal_players;
    bool cli_eternal_iron;
    struct inq_frontend *frontend;
    const char *gamedata_dir;
    struct inq_settings *cfg;
    struct inq_window *win;
    struct inq_renderer *ren;
    struct inq_d3dparams_ini d3dparams;
    bool has_d3dparams;
    bool explicit_settings;
    bool settings_load_failed;
    bool can_save_settings;
    uint32_t settings_dirty_mask;
    uint64_t settings_save_due_ns;
    int32_t drag_replan_x, drag_replan_y;
    uint64_t drag_replan_tick;
    bool drag_replan_valid;
    char settings_path[768];
    struct inq_input_router *router;
    bool cursor_visible;
    struct inq_sim_state sim;
    struct inq_world *world;
    struct inq_audio *audio;
    struct inq_video_player *video_player;
    uint64_t video_last_ns;
    uint64_t video_frame_seq;
    bool video_paused;
    int32_t prev_audio_screen;
    uint32_t prev_audio_reset_seq;
    bool prev_audio_paused;
    bool prev_frontend_open;
    uint64_t last_audio_ns;
    uint32_t audio_step_seq;
    uint32_t audio_swing_seq;
    uint64_t last_footstep_ns;
    int32_t prev_walk_anim;
    const char *dump_frame_path;
    const char *save_file_path;
    char save_dir[512];
    bool has_save_dir;
    char default_quicksave_path[800];
    struct inq_save_probe_cache disk_save_cache;
    struct inq_save_dir_scan *slot_scan;
    uint64_t next_slot_index;
    bool has_next_slot_index;
    bool slot_scan_quiet;
    struct inq_save_slot_cache *slot_cache;
    struct inq_save_dir_watch *save_dir_watch;
    struct inq_save_dir_cache save_dir_stat_cache;
    uint64_t last_save_dir_scan_ns;
    uint64_t last_save_dir_revalidate_ns;
    bool slot_scan_needs_retry;
    bool slot_scan_revalidating;
    bool slot_scan_status_transient;
    /* Preserve an explicit Save/Load/Delete status until the screen changes. */
    bool slot_action_status_sticky;
    bool has_pending_save_target;
    struct inq_save_file_id pending_save_target;
    uint64_t last_disk_probe_ns;
    struct inq_pacer pacer;
    struct inq_tick_clock clock;
    enum inq_pace_mode active_mode;
    uint64_t last_event_ns;
    uint64_t last_clock_ns;
    bool has_tick_limit;
    uint64_t tick_limit;
    uint64_t ticks_executed;
    bool stop_on_resume;
    bool reconcile_pad_on_resume;
    bool has_resume_move;
    struct inq_input_cmd resume_move;
    bool static_menu_mode;
    bool manual_paused;
    bool quit_requested;
    int32_t ui_menu_index;
    int32_t ui_screen;
    int32_t scroll_offset;
    bool drag_active;
    int32_t drag_x;
    int32_t drag_y;
    int32_t ui_focus_col;
    int32_t ui_focus_row;
    int32_t drag_kind;
    int32_t drag_index;
    char drag_label[48];
    uint32_t ui_confirm_count;
    uint32_t quicksave_flash;
    bool has_quicksave;
    bool has_world_quicksave;
    struct inq_world_save quicksave_world;
    struct inq_sim_state quicksave_sim;
    int32_t quicksave_scroll;
    int32_t quicksave_ui_screen;
    int32_t quicksave_menu_index;
    bool have_rendered;
    struct visual_snapshot last_visual;
    struct visual_snapshot pending_visual;
    bool has_pending_visual;
};

static void sync_world_presentation(struct interactive_ctx *ctx)
{
    if (!ctx->world) return;
    ctx->world->camera_lookahead_enabled = ctx->cfg->camera_lookahead;
    ctx->world->enhanced_gfx = ctx->cfg->enhanced_gfx;
    ctx->world->readable_dialogue = ctx->cfg->readable_dialogue;
    bool visual_qol = !ctx->dump_frame_path && !ctx->dump_presented_path;
    ctx->world->floating_combat_text_enabled = visual_qol && ctx->cfg->floating_combat_text;
    ctx->world->combat_feedback_enabled = visual_qol && ctx->cfg->combat_feedback_fx;
    if (ctx->qol_world != ctx->world) {
        ctx->qol_world = ctx->world;
        ctx->world->loot_labels_toggle = visual_qol && ctx->cfg->loot_labels;
        ctx->world->corner_minimap_open = visual_qol && ctx->cfg->corner_minimap;
    }
    ctx->world->world_subpan_enabled = inq_renderer_is_gpu_scene_active(ctx->ren) &&
        (ctx->cfg->display_filter == INQ_FILTER_LINEAR ||
         ctx->cfg->display_filter == INQ_FILTER_HD) &&
        !ctx->dump_frame_path && !ctx->dump_presented_path;
}

static void preupload_world_sprites(struct interactive_ctx *ctx)
{
    if (!ctx->world || !inq_renderer_is_gpu_scene_active(ctx->ren) ||
        ctx->dump_frame_path || ctx->dump_presented_path) return;
    inq_world_prewarm_sprites_async(ctx->world, ctx->cfg->width, ctx->cfg->height, 64u);
    struct inq_surface_view views[2];
    size_t count = inq_world_pump_prewarm(ctx->world, 2u, views, 2u);
    if (count) (void)inq_renderer_preupload_sprites(ctx->ren, views, count);
}

static int32_t clamp_i32_local(int32_t v, int32_t lo, int32_t hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static bool is_ui_cmd(enum inq_cmd_kind kind)
{
    switch (kind) {
    case INQ_CMD_MENU_CONFIRM:
    case INQ_CMD_MENU_CANCEL:
    case INQ_CMD_MENU_NAV:
    case INQ_CMD_MENU_ACTION:
    case INQ_CMD_SCREEN_INVENTORY:
    case INQ_CMD_REPAIR:
    case INQ_CMD_IDENTIFY:
    case INQ_CMD_STEALTH_TOGGLE:
    case INQ_CMD_STEAL_TOGGLE:
    case INQ_CMD_SCREEN_JOURNAL:
    case INQ_CMD_SCREEN_MAP:
    case INQ_CMD_SCREEN_CHARACTER:
    case INQ_CMD_SCREEN_SPELLS:
    case INQ_CMD_SCREEN_SKILLS:
    case INQ_CMD_SCREEN_NEXT_TAB:
    case INQ_CMD_SCREEN_PREV_TAB:
    case INQ_CMD_QUICKSAVE:
    case INQ_CMD_QUICKLOAD:
    case INQ_CMD_CURSOR_MOVE:
    case INQ_CMD_SCROLL:
    case INQ_CMD_DRAG_BEGIN:
    case INQ_CMD_DRAG_MOVE:
    case INQ_CMD_DRAG_END:
    case INQ_CMD_TEXT_CHAR:
    case INQ_CMD_TEXT_BACKSPACE:
    case INQ_CMD_TEXT_CLEAR:
        return true;
    default:
        return false;
    }
}

struct menu_layout {
    int32_t px;
    int32_t py;
    int32_t pw;
    int32_t ph;
    int32_t tab_x;
    int32_t tab_y;
    int32_t tab_step;
    int32_t tab_w;
    int32_t tab_h;
    int32_t row_x;
    int32_t row_w;
    int32_t row_top;
    int32_t row_step;
    int32_t row_h;
};

/* Caller (run_interactive) guarantees 640 <= vw <= 7680 and 480 <= vh <= 4320. */
static void compute_menu_layout(int32_t vw, int32_t vh, struct menu_layout *out)
{
    out->px = vw / 4;
    out->py = vh / 5;
    out->pw = vw / 2;
    out->ph = (vh * 3) / 5;
    out->tab_x = out->px + 12;
    out->tab_y = out->py + 12;
    out->tab_step = (out->pw - 24) / 5;
    out->tab_w = out->tab_step - 2;
    out->tab_h = 16;
    out->row_x = out->px + 16;
    out->row_w = out->pw - 32;
    out->row_top = out->py + 44;
    out->row_step = (out->ph - 72) / 4;
    out->row_h = out->row_step - 6;
}

static void compute_actor_box(const struct inq_sim_actor *actor,
                              uint32_t size_px,
                              uint32_t vw, uint32_t vh,
                              int32_t *out_bx, int32_t *out_by)
{
    int32_t cx = 0, cy = 0;
    inq_sim_world_to_viewport(actor->pos_x, actor->pos_y, vw, vh, &cx, &cy);
    int32_t half = (int32_t)(size_px / 2u);
    int32_t max_x = (vw > size_px) ? (int32_t)(vw - size_px) : 0;
    int32_t max_y = (vh > size_px) ? (int32_t)(vh - size_px) : 0;
    *out_bx = clamp_i32_local(cx - half, 0, max_x);
    *out_by = clamp_i32_local(cy - half, 0, max_y);
}

static struct visual_snapshot compute_visual_snapshot_ex(const struct interactive_ctx *ctx,
                                                         bool compute_vis_hashes)
{
    struct visual_snapshot v;
    memset(&v, 0, sizeof v);
    v.display_filter = (uint8_t)ctx->cfg->display_filter;
    v.borders = (uint8_t)ctx->cfg->borders;
    v.crt_scanlines = ctx->cfg->crt_scanlines;
    v.curved_screen = ctx->cfg->curved_screen;
    v.stretch_fill = ctx->cfg->stretch_fill;
    v.borders_visible = ctx->side_borders_visible;
    v.tap_rmb_mode = ctx->tap_rmb_mode;
    v.border_gen = ctx->borders.generation;
    v.active_source = (uint8_t)ctx->router->active_source;
    v.ui_focus_col = ctx->ui_focus_col;
    v.ui_focus_row = ctx->ui_focus_row;
    v.drag_kind = ctx->drag_kind;
    memcpy(v.drag_label, ctx->drag_label, sizeof v.drag_label);
    if (!ctx->world) {
        for (uint32_t i = 0u; i < INQ_SIM_ACTOR_COUNT; ++i) {
            uint32_t sz = (i == 0u) ? 48u : 32u;
            compute_actor_box(&ctx->sim.actors[i], sz,
                              ctx->cfg->width, ctx->cfg->height, &v.ax[i], &v.ay[i]);
            v.hp[i] = ctx->sim.actors[i].hp;
            v.flags[i] = ctx->sim.actors[i].flags;
        }
        v.hotbar_slot = ctx->sim.hotbar_slot;
        v.party_stance = ctx->sim.party_stance;
    }
    v.cursor_x = ctx->router->cursor_x;
    v.cursor_y = ctx->router->cursor_y;
    v.cursor_visible = ctx->cursor_visible;
    v.ui_menu_index = ctx->ui_menu_index;
    v.ui_screen = ctx->ui_screen;
    v.video_frame_seq = ctx->video_frame_seq;
    v.video_paused = ctx->video_paused;
    v.scroll_offset = ctx->scroll_offset;
    v.drag_x = ctx->drag_x;
    v.drag_y = ctx->drag_y;
    v.ui_confirm_count = ctx->ui_confirm_count;
    v.quicksave_flash = ctx->quicksave_flash;
    v.static_menu_mode = ctx->static_menu_mode;
    v.paused = ctx->static_menu_mode || ctx->manual_paused;
    v.drag_active = ctx->drag_active;
    v.fe_open = ctx->frontend && inq_frontend_is_open(ctx->frontend);
    v.fe_hash = v.fe_open ? inq_frontend_visual_hash(ctx->frontend) : 0u;
    if (ctx->world) {
        v.has_world = true;
        v.world_trade_mode = ctx->world->trade_mode;
        v.world_px = ctx->world->player_x;
        v.world_py = ctx->world->player_y;
        v.world_dir = ctx->world->player_dir;
        v.world_player_class = (uint8_t)ctx->world->player_class;
        v.world_portrait_index = ctx->world->portrait_index;
        snprintf(v.world_player_name, sizeof v.world_player_name, "%s", ctx->world->player_name);
        v.world_moving = ctx->world->player_moving;
        v.world_anim_frame = ctx->world->anim_frame;
        v.world_cursor_phase = inq_world_cursor_anim_phase(
            ctx->world, ctx->cfg->width, ctx->cfg->height,
            ctx->router->cursor_x, ctx->router->cursor_y, ctx->ui_screen,
            ctx->static_menu_mode || ctx->manual_paused);
        v.world_anim_mode = ctx->world->player_anim_mode;
        v.world_cached_anim_src = ctx->world->cached_anim_src;
        if (compute_vis_hashes) {
            v.world_vis_anim_hash = inq_world_visible_anim_hash(ctx->world, ctx->cfg->width, ctx->cfg->height);
            v.world_vis_npc_hash = inq_world_visible_npc_hash(ctx->world, ctx->cfg->width, ctx->cfg->height);
            v.vis_hashes_valid = true;
        }
        v.world_cam_x = ctx->world->cam_x;
        v.world_cam_y = ctx->world->cam_y;
        v.world_log_seq = ctx->world->log_seq;
        v.world_log_scroll = ctx->world->log_scroll;
        v.world_level_gen = ctx->world->level_gen;
        v.world_obj_hash = inq_world_object_state_hash(ctx->world);
        v.world_dlg_hash = inq_world_dialogue_hash(ctx->world);
        v.world_combat_hash = inq_world_combat_hash(ctx->world);
        v.world_journal_tab = ctx->world->journal_tab;
        v.world_journal_detail_scroll = ctx->world->journal_detail_scroll;
        v.world_spellbook_detail_scroll = ctx->world->spellbook_detail_scroll;
        v.world_gold = ctx->world->gold;
        v.world_inv_count = (uint32_t)ctx->world->inventory_count;
        v.world_hotbar_slot = ctx->world->hotbar_slot;
        v.world_trade_npc = ctx->world->trade_npc_index;
        v.world_stealth_active = ctx->world->stealth_active;
        v.world_steal_mode = ctx->world->steal_mode;
        v.world_inv_mode = ctx->world->inv_mode;
        v.world_alchemy_slot_a = ctx->world->alchemy_slot_a;
        v.world_container_obj = ctx->world->container_obj_index;
        v.world_party_stance = ctx->world->party_stance;
        v.world_party_forbid_potion = ctx->world->party_forbid_potion;
        v.world_party_count = (uint32_t)inq_world_party_count(ctx->world);
        v.world_combat_stance = (uint8_t)ctx->world->combat_stance;
        v.world_run_mode = ctx->world->run_mode;
        v.world_attack_mode = ctx->world->attack_mode;
        v.world_exhausted = ctx->world->exhausted;
        v.world_defense_active = ctx->world->defense_skill_ticks > 0u;
        v.world_divine_active = ctx->world->divine_strike_ticks > 0u;
        v.world_spellbook_tab = ctx->world->spellbook_tab;
        v.world_spellbook_mode = ctx->world->spellbook_mode;
        v.world_selected_skill_row = ctx->world->selected_skill_row;
        v.world_selected_catalog_spell = ctx->world->selected_catalog_spell;
        v.world_map_mode = ctx->world->map_mode;
        v.world_act_banner = ctx->world->act_banner;
        v.world_book_open = ctx->world->book_open;
        v.world_book_scroll = ctx->world->book_scroll;
        v.world_act_scroll = ctx->world->act_scroll;
        v.world_magic_buff_mask = inq_world_magic_buff_mask(ctx->world);
        v.world_skill_points = inq_world_skill_points(ctx->world);
        snprintf(v.world_active_movie, sizeof v.world_active_movie, "%.63s",
                 ctx->world->active_movie);
    }
    if (ctx->eternal) {
        v.eternal_active = true;
        v.eternal_fallen = ctx->eternal->fallen;
        v.eternal_players = ctx->eternal->players;
        v.eternal_seed = ctx->eternal->seed;
        v.eternal_kills = ctx->eternal->total_kills;
        v.eternal_prestige = ctx->eternal->prestige_rank;
        v.eternal_digest = inq_eternal_digest(ctx->eternal);
    }
    return v;
}

static struct visual_snapshot compute_visual_snapshot(const struct interactive_ctx *ctx)
{
    return compute_visual_snapshot_ex(ctx, true);
}

static bool visual_cursor_changed(const struct visual_snapshot *a, const struct visual_snapshot *b)
{
    return a->cursor_x != b->cursor_x || a->cursor_y != b->cursor_y ||
           a->cursor_visible != b->cursor_visible ||
           (a->has_world && a->world_cursor_phase != b->world_cursor_phase);
}

static bool visual_equal_ex(const struct visual_snapshot *a, const struct visual_snapshot *b,
                            bool ignore_cursor, bool ignore_vis_hashes)
{
    if ((!ignore_cursor && visual_cursor_changed(a, b)) ||
        a->has_world != b->has_world ||
        (!ignore_vis_hashes && a->has_world && b->has_world &&
         (!a->vis_hashes_valid || !b->vis_hashes_valid ||
          a->world_vis_anim_hash != b->world_vis_anim_hash ||
          a->world_vis_npc_hash != b->world_vis_npc_hash)) ||
        (a->has_world &&
         (a->world_px != b->world_px || a->world_py != b->world_py ||
          a->world_dir != b->world_dir || a->world_moving != b->world_moving ||
          a->world_player_class != b->world_player_class ||
          a->world_portrait_index != b->world_portrait_index ||
          strcmp(a->world_player_name, b->world_player_name) != 0 ||
          a->world_anim_frame != b->world_anim_frame ||
          a->world_anim_mode != b->world_anim_mode ||
          a->world_cached_anim_src != b->world_cached_anim_src ||
          a->world_cam_x != b->world_cam_x || a->world_cam_y != b->world_cam_y ||
          a->world_log_seq != b->world_log_seq || a->world_log_scroll != b->world_log_scroll ||
          a->world_level_gen != b->world_level_gen ||
          a->world_obj_hash != b->world_obj_hash ||
          a->world_dlg_hash != b->world_dlg_hash ||
          a->world_combat_hash != b->world_combat_hash ||
          a->world_journal_tab != b->world_journal_tab ||
          a->world_journal_detail_scroll != b->world_journal_detail_scroll ||
          a->world_spellbook_detail_scroll != b->world_spellbook_detail_scroll ||
          a->world_gold != b->world_gold ||
          a->world_inv_count != b->world_inv_count ||
          a->world_trade_npc != b->world_trade_npc ||
          a->world_stealth_active != b->world_stealth_active ||
          a->world_steal_mode != b->world_steal_mode ||
          a->world_inv_mode != b->world_inv_mode ||
          a->world_alchemy_slot_a != b->world_alchemy_slot_a ||
          a->world_container_obj != b->world_container_obj ||
          a->world_party_stance != b->world_party_stance ||
          a->world_party_forbid_potion != b->world_party_forbid_potion ||
          a->world_party_count != b->world_party_count ||
          a->world_combat_stance != b->world_combat_stance ||
          a->world_run_mode != b->world_run_mode ||
          a->world_attack_mode != b->world_attack_mode ||
          a->world_exhausted != b->world_exhausted ||
          a->world_defense_active != b->world_defense_active ||
          a->world_divine_active != b->world_divine_active ||
          a->world_spellbook_tab != b->world_spellbook_tab ||
          a->world_spellbook_mode != b->world_spellbook_mode ||
          a->world_selected_skill_row != b->world_selected_skill_row ||
          a->world_selected_catalog_spell != b->world_selected_catalog_spell ||
          a->world_map_mode != b->world_map_mode ||
          a->world_act_banner != b->world_act_banner ||
          a->world_book_open != b->world_book_open ||
          a->world_book_scroll != b->world_book_scroll ||
          a->world_act_scroll != b->world_act_scroll ||
          a->world_magic_buff_mask != b->world_magic_buff_mask ||
          a->world_skill_points != b->world_skill_points ||
          strcmp(a->world_active_movie, b->world_active_movie) != 0 ||
          a->world_hotbar_slot != b->world_hotbar_slot))) {
        return false;
    }
    for (uint32_t i = 0u; i < INQ_SIM_ACTOR_COUNT; ++i) {
        if (a->ax[i] != b->ax[i] || a->ay[i] != b->ay[i] ||
            a->hp[i] != b->hp[i] || a->flags[i] != b->flags[i]) {
            return false;
        }
    }
    return a->display_filter == b->display_filter && a->borders == b->borders &&
           a->crt_scanlines == b->crt_scanlines && a->curved_screen == b->curved_screen &&
           a->stretch_fill == b->stretch_fill && a->borders_visible == b->borders_visible &&
           a->tap_rmb_mode == b->tap_rmb_mode && a->border_gen == b->border_gen &&
           a->active_source == b->active_source && a->world_trade_mode == b->world_trade_mode &&
           a->ui_focus_col == b->ui_focus_col && a->ui_focus_row == b->ui_focus_row &&
           a->drag_kind == b->drag_kind && strcmp(a->drag_label, b->drag_label) == 0 &&
           a->ui_menu_index == b->ui_menu_index && a->ui_screen == b->ui_screen &&
           a->video_frame_seq == b->video_frame_seq && a->video_paused == b->video_paused &&
           a->scroll_offset == b->scroll_offset && a->drag_x == b->drag_x &&
           a->drag_y == b->drag_y && a->hotbar_slot == b->hotbar_slot &&
           a->party_stance == b->party_stance &&
           a->ui_confirm_count == b->ui_confirm_count &&
           a->quicksave_flash == b->quicksave_flash &&
           a->static_menu_mode == b->static_menu_mode &&
           a->fe_open == b->fe_open && a->fe_hash == b->fe_hash &&
           a->paused == b->paused && a->drag_active == b->drag_active &&
           a->eternal_active == b->eternal_active && a->eternal_digest == b->eternal_digest &&
           a->eternal_fallen == b->eternal_fallen &&
           a->eternal_players == b->eternal_players &&
           a->eternal_seed == b->eternal_seed && a->eternal_kills == b->eternal_kills &&
           a->eternal_prestige == b->eternal_prestige;
}

static bool visual_equal(const struct visual_snapshot *a, const struct visual_snapshot *b)
{
    return visual_equal_ex(a, b, false, false);
}

static bool visual_equal_ignore_cursor(const struct visual_snapshot *a,
                                       const struct visual_snapshot *b)
{
    return visual_equal_ex(a, b, true, false);
}

static bool ctx_skip_vis_hashes(const struct interactive_ctx *ctx)
{
    bool det_dump = (ctx->dump_frame_path != NULL || ctx->dump_presented_path != NULL);
    return ctx->have_rendered && ctx->world != NULL &&
           !det_dump && ctx->pacer.mode != INQ_PACE_EVENT_ONLY &&
           ctx->ui_screen == 0 && !(ctx->frontend && inq_frontend_is_open(ctx->frontend)) &&
           !ctx->static_menu_mode && !ctx->manual_paused &&
           inq_world_has_interpolated_motion(ctx->world);
}

static void mark_dirty_if_visual_changed(struct interactive_ctx *ctx)
{
    bool skip = ctx_skip_vis_hashes(ctx);
    struct visual_snapshot cur = compute_visual_snapshot_ex(ctx, !skip);
    ctx->pending_visual = cur;
    ctx->has_pending_visual = true;
    if (!ctx->have_rendered ||
        !(skip ? visual_equal_ex(&cur, &ctx->last_visual, false, true)
               : visual_equal(&cur, &ctx->last_visual)))
        inq_pacer_mark_dirty(&ctx->pacer);
}

static void sync_pacer_next_tick(struct interactive_ctx *ctx, uint64_t now_ns)
{
    if (ctx->pacer.mode == INQ_PACE_EVENT_ONLY) return;
    uint64_t rem_sub = (ctx->clock.accum_sub_ns < INQ_SIM_SUBNS_PER_STEP)
        ? (INQ_SIM_SUBNS_PER_STEP - ctx->clock.accum_sub_ns) : 1u;
    uint64_t rem_ns = (rem_sub + (uint64_t)INQ_SIM_HZ - 1u) / (uint64_t)INQ_SIM_HZ;
    if (rem_ns == 0u) rem_ns = 1u;
    ctx->pacer.have_tick = true;
    ctx->pacer.next_tick_ns = (now_ns <= UINT64_MAX - rem_ns) ? (now_ns + rem_ns) : UINT64_MAX;
}

/* Explicit F5/F9 disk save/load runs synchronously on the single-threaded sim
 * loop to keep snapshot state tear-free and deterministic; resync the frame
 * clock afterward so slow fsync/read latency never triggers a tick burst. */
static void resync_clock_after_io(struct interactive_ctx *ctx, uint64_t io_start_ns)
{
    uint64_t now_ns = inq_monotonic_ns();
    if (now_ns <= io_start_ns)
        return;
    uint64_t io_elapsed_ns = now_ns - io_start_ns;
    ctx->last_clock_ns = (ctx->last_clock_ns <= UINT64_MAX - io_elapsed_ns)
        ? (ctx->last_clock_ns + io_elapsed_ns) : now_ns;
    if (ctx->last_clock_ns > now_ns)
        ctx->last_clock_ns = now_ns;
    if (ctx->last_event_ns < ctx->last_clock_ns)
        ctx->last_event_ns = ctx->last_clock_ns;
    sync_pacer_next_tick(ctx, ctx->last_clock_ns);
}

static bool join_save_slot_path(const char *dir, const char *filename, char *out, size_t cap)
{
    if (!dir || !*dir || !filename || !out || cap == 0u ||
        filename[0] == '.' || strchr(filename, '/'))
        return false;
    const char *suffix = strcmp(filename, "eternal_vault.inqv") == 0 ? ".inqv" : ".inqs";
    const size_t suffix_len = 5u;
    size_t len = strlen(filename);
    if (len < suffix_len)
        return false;
    const char *ext = filename + len - suffix_len;
    for (size_t i = 0u; i < suffix_len; ++i) {
        char c = ext[i];
        if (c >= 'A' && c <= 'Z')
            c = (char)(c + ('a' - 'A'));
        if (c != suffix[i])
            return false;
    }
    int written = snprintf(out, cap, "%s/%s", dir, filename);
    return written >= 0 && (size_t)written < cap;
}

static bool resolve_eternal_vault_path(struct interactive_ctx *ctx)
{
    if (ctx->has_save_dir && ctx->save_dir[0])
        return join_save_slot_path(ctx->save_dir, "eternal_vault.inqv",
                                  ctx->eternal_vault_path, sizeof ctx->eternal_vault_path);
    const char *path = ctx->active_save_path[0] ? ctx->active_save_path : ctx->save_file_path;
    if (!path || !path[0]) {
        ctx->eternal_vault_path[0] = '\0';
        return true;
    }
    const char *slash = strrchr(path, '/');
    size_t prefix = slash ? (size_t)(slash - path) + 1u : 0u;
    static const char name[] = "eternal_vault.inqv";
    if (prefix > sizeof ctx->eternal_vault_path - sizeof name) return false;
    if (prefix) memcpy(ctx->eternal_vault_path, path, prefix);
    memcpy(ctx->eternal_vault_path + prefix, name, sizeof name);
    return true;
}

static bool tx_path(char *out, size_t cap, const char *path, const char *suffix)
{
    int n = snprintf(out, cap, "%s%s", path, suffix);
    return n >= 0 && (size_t)n < cap;
}

static bool tx_sync_dir(const char *path)
{
#ifndef _WIN32
    char dir[1024];
    const char *slash = strrchr(path, '/');
    size_t n = slash ? (size_t)(slash - path) : 1u;
    if (slash == path) n = 1u;
    if (n >= sizeof dir) return false;
    if (slash) memcpy(dir, path, n); else dir[0] = '.';
    dir[n] = '\0';
    int fd = open(dir, O_RDONLY);
    if (fd < 0) return false;
    bool ok = fsync(fd) == 0;
    if (close(fd) != 0) ok = false;
    return ok;
#else
    (void)path;
    return true;
#endif
}

static bool tx_remove(const char *path)
{
    return remove(path) == 0 || errno == ENOENT;
}

static bool tx_replace_file(const char *src, const char *dst)
{
#ifdef _WIN32
    return MoveFileExA(src, dst, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
    return rename(src, dst) == 0;
#endif
}

static bool tx_parent_dir(const char *path, char *out, size_t cap)
{
    char dir[800];
    const char *slash = strrchr(path, '/');
    size_t n = slash ? (size_t)(slash - path) : 1u;
    if (slash == path) n = 1u;
    if (n >= sizeof dir) return false;
    if (slash) memcpy(dir, path, n); else dir[0] = '.';
    dir[n] = '\0';
    return inq_platform_canonicalize_existing_dir(dir, out, cap);
}

static bool tx_valid_save_path(const struct interactive_ctx *ctx, const char *vault_path,
                               const char *path)
{
    if (!path || !path[0]) return false;
    const char *segment = path;
    for (const unsigned char *p = (const unsigned char *)path; ; ++p) {
        if (*p != '\0' && (*p < 32u || *p == 127u || *p == '\\')) return false;
        if (*p == '/' || *p == '\0') {
            if ((size_t)((const char *)p - segment) == 2u &&
                segment[0] == '.' && segment[1] == '.') return false;
            if (*p == '\0') {
                if ((const char *)p == segment) return false;
                break;
            }
            segment = (const char *)p + 1;
        }
    }
    size_t basename_len = strlen(segment);
    if (basename_len < 5u || strcmp(segment, ".") == 0) return false;
    const char *ext = segment + basename_len - 5u;
    const char *suffix = ".inqs";
    for (size_t i = 0u; i < 5u; ++i) {
        char c = ext[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c + ('a' - 'A'));
        if (c != suffix[i]) return false;
    }
    char save_dir[800], allowed_dir[800];
    if (!tx_parent_dir(path, save_dir, sizeof save_dir)) return false;
    if (tx_parent_dir(vault_path, allowed_dir, sizeof allowed_dir) &&
        strcmp(save_dir, allowed_dir) == 0) return true;
    return ctx->save_file_path &&
           tx_parent_dir(ctx->save_file_path, allowed_dir, sizeof allowed_dir) &&
           strcmp(save_dir, allowed_dir) == 0;
}

static bool recover_eternal_tx(const struct interactive_ctx *ctx, const char *vault_path)
{
    char pending[832], tmp[832], bak[832], none[832], save[800];
    if (!tx_path(pending, sizeof pending, vault_path, ".tx_pending") ||
        !tx_path(tmp, sizeof tmp, vault_path, ".tx_tmp") ||
        !tx_path(bak, sizeof bak, vault_path, ".tx_save_bak") ||
        !tx_path(none, sizeof none, vault_path, ".tx_save_none")) return false;
    FILE *f = fopen(pending, "rb");
    if (!f) return errno == ENOENT;
    size_t n = fread(save, 1u, sizeof save, f);
    bool ok = n > 1u && save[n - 1u] == '\0' &&
              memchr(save, '\0', n - 1u) == NULL && fgetc(f) == EOF && !ferror(f);
    if (fclose(f) != 0) ok = false;
    if (!ok) {
        fputs("inquisitorport: security error: invalid Eternal transaction record\n", stderr);
        return false;
    }
    if (!tx_valid_save_path(ctx, vault_path, save)) {
        fputs("inquisitorport: security error: invalid Eternal transaction save path\n", stderr);
        return false;
    }
#ifndef _WIN32
    const char *paths[] = {bak, none, save};
    struct stat st;
    for (size_t i = 0u; i < sizeof paths / sizeof paths[0]; ++i) {
        if (lstat(paths[i], &st) == 0) {
            if (S_ISLNK(st.st_mode) || (i == 0u && (!S_ISREG(st.st_mode) || st.st_size <= 0)))
                return false;
        } else if (errno != ENOENT) return false;
    }
#endif
    f = fopen(tmp, "rb");
    if (f) {
        if (fclose(f) != 0) return false;
        f = fopen(bak, "rb");
        if (f) {
            if (fseek(f, 0, SEEK_END) != 0 || ftell(f) <= 0) { fclose(f); return false; }
            if (fclose(f) != 0) return false;
            if (!tx_replace_file(bak, save)) {
                char restore[832], err[160];
                if (!tx_path(restore, sizeof restore, save, ".tx_restore")) return false;
                f = fopen(bak, "rb");
                if (!f) return false;
                if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return false; }
                long size = ftell(f);
                if (size < 0 || fseek(f, 0, SEEK_SET) != 0) { fclose(f); return false; }
                uint8_t *buf = malloc((size_t)size + 1u);
                if (!buf) { fclose(f); return false; }
                ok = fread(buf, 1u, (size_t)size, f) == (size_t)size && !ferror(f);
                if (fclose(f) != 0) ok = false;
                if (ok) ok = inq_platform_write_private_file_atomic(restore, buf, (size_t)size,
                                                                     false, err, sizeof err) == INQ_FILE_WRITE_OK;
                free(buf);
                if (!ok || !tx_replace_file(restore, save)) return false;
            }
            if (!tx_sync_dir(save)) return false;
        } else if (errno != ENOENT) return false;
        else {
            f = fopen(none, "rb");
            if (f) {
                if (fclose(f) != 0 || !tx_remove(save) || !tx_sync_dir(save)) return false;
            } else if (errno != ENOENT) return false;
        }
        if (!tx_remove(tmp) || !tx_sync_dir(tmp)) return false;
    } else if (errno != ENOENT) return false;
    return tx_remove(bak) && tx_remove(none) && tx_remove(pending) && tx_sync_dir(pending);
}

static bool read_eternal_vault(struct interactive_ctx *ctx, struct inq_eternal_vault *vault)
{
    if (!resolve_eternal_vault_path(ctx)) return false;
    inq_eternal_vault_init(vault);
    if (ctx->eternal_vault_path[0]) {
        if (!recover_eternal_tx(ctx, ctx->eternal_vault_path)) {
            fputs("inquisitorport: Eternal transaction recovery failed\n", stderr);
            return false;
        }
        size_t cap = sizeof *vault * 4u + 4096u, len = 0u;
        uint8_t *buf = malloc(cap);
        bool found = false;
        char err[160] = {0};
        /* Bound the variable-length stash and memorial encoding. */
        bool ok = buf != NULL;
        if (ok) ok = inq_platform_read_private_file_optional(
            ctx->eternal_vault_path, (char *)buf, cap, &len, &found, err, sizeof err);
        if (ok && found) ok = inq_eternal_vault_decode(buf, len, vault);
        free(buf);
        if (!ok) {
            fprintf(stderr, "inquisitorport: Eternal vault load failed: %s\n",
                    err[0] ? err : "invalid vault or allocation failure");
            return false;
        }
    }
    return true;
}

static bool reload_eternal_vault_from_disk(struct interactive_ctx *ctx)
{
    struct inq_eternal_vault temp;
    if (!read_eternal_vault(ctx, &temp)) return false;
    if (!ctx->eternal_vault) ctx->eternal_vault = malloc(sizeof *ctx->eternal_vault);
    if (!ctx->eternal_vault) return false;
    *ctx->eternal_vault = temp;
    ctx->eternal_vault_dirty = false;
    return true;
}

static bool load_eternal_vault(struct interactive_ctx *ctx)
{
    return ctx->eternal_vault != NULL || reload_eternal_vault_from_disk(ctx);
}

static bool retry_eternal_tx(struct interactive_ctx *ctx)
{
    if (ctx->eternal_tx_blocked) {
        if (!ctx->eternal_vault_path[0] || !recover_eternal_tx(ctx, ctx->eternal_vault_path))
            return false;
        ctx->eternal_tx_blocked = false;
    }
    return true;
}

static bool save_eternal_vault(struct interactive_ctx *ctx)
{
    if (!retry_eternal_tx(ctx)) return false;
    if (!ctx->eternal_vault || !ctx->eternal_vault_path[0]) return false;
    uint8_t *buf = NULL;
    size_t len = 0u;
    char err[160] = {0};
    if (!inq_eternal_vault_encode(ctx->eternal_vault, &buf, &len)) {
        fputs("inquisitorport: Eternal vault encode failed\n", stderr);
        return false;
    }
    enum inq_file_write_status status = inq_platform_write_private_file_atomic(
        ctx->eternal_vault_path, buf, len, true, err, sizeof err);
    free(buf);
    if (status == INQ_FILE_WRITE_OK) ctx->eternal_vault_dirty = false;
    else fprintf(stderr, "inquisitorport: Eternal vault write uncertain or failed: %s\n", err);
    return status == INQ_FILE_WRITE_OK;
}

static bool init_eternal_for_world(struct interactive_ctx *ctx, struct inq_world *w)
{
    if (!ctx->eternal_enabled && ctx->save_mode != INQ_SAVE_MODE_ETERNAL) return true;
    if (!load_eternal_vault(ctx)) return false;
    if (!ctx->eternal) ctx->eternal = malloc(sizeof *ctx->eternal);
    if (!ctx->eternal) return false;
    inq_eternal_state_init(ctx->eternal, ctx->eternal_boot_seed, ctx->cli_eternal_tier,
        ctx->cli_eternal_players ? ctx->cli_eternal_players : 1u, ctx->cli_eternal_iron,
        w ? (uint8_t)w->player_class : 0u,
        w && w->player_name[0] ? w->player_name : "Inquisitor");
    ctx->eternal->hero_id = inq_eternal_vault_allocate_hero_id(ctx->eternal_vault,
        ctx->eternal->seed, ctx->eternal->player_class, ctx->eternal->char_name);
    (void)inq_eternal_generate_warrant(ctx->eternal);
    memset(&ctx->eternal_rt, 0, sizeof ctx->eternal_rt);
    return !w || (inq_eternal_world_store(w, ctx->eternal) &&
                 inq_eternal_world_apply_scaling(w, ctx->eternal, &ctx->eternal_rt));
}

static bool sync_eternal_after_world_load(struct interactive_ctx *ctx, struct inq_world *w)
{
    if (!ctx->eternal && !ctx->eternal_enabled && ctx->save_mode != INQ_SAVE_MODE_ETERNAL)
        return true;
    struct inq_eternal_state loaded_st;
    bool found = false;
    if (!inq_eternal_world_load(w, &loaded_st, &found)) return false;
    if (!ctx->eternal) {
        if (!found) {
            if (!init_eternal_for_world(ctx, NULL)) return false;
        } else {
            ctx->eternal = malloc(sizeof *ctx->eternal);
            if (!ctx->eternal) return false;
        }
    }
    if (!load_eternal_vault(ctx)) return false;
    if (found) {
        if (loaded_st.iron_inquisitor &&
            inq_eternal_vault_is_hero_fallen(ctx->eternal_vault, loaded_st.hero_id)) {
            loaded_st.fallen = true;
            w->hp = 0;
            w->player_moving = false;
            w->has_target = false;
            w->path_count = 0u;
            w->path_index = 0u;
            inq_world_push_log(w, "Iron Inquisitor fallen: permadeath enforced");
        }
        *ctx->eternal = loaded_st;
    }
    else if (!inq_eternal_world_store(w, ctx->eternal)) return false;
    memset(&ctx->eternal_rt, 0, sizeof ctx->eternal_rt);
    ctx->eternal_rt.was_fallen = ctx->eternal->fallen;
    return inq_eternal_world_apply_scaling(w, ctx->eternal, &ctx->eternal_rt);
}

static bool sync_eternal_from_disk(struct interactive_ctx *ctx, struct inq_world *w,
                                   const char *path)
{
    if (!ctx->eternal_enabled && ctx->save_mode != INQ_SAVE_MODE_ETERNAL) return true;
    struct inq_eternal_vault *old_vault = ctx->eternal_vault;
    struct inq_eternal_state *old_state = ctx->eternal;
    struct inq_eternal_state state = {0};
    if (old_state) state = *old_state;
    struct inq_eternal_runtime runtime = ctx->eternal_rt;
    bool dirty = ctx->eternal_vault_dirty;
    char old_path[sizeof ctx->active_save_path];
    char old_vault_path[sizeof ctx->eternal_vault_path];
    memcpy(old_path, ctx->active_save_path, sizeof old_path);
    memcpy(old_vault_path, ctx->eternal_vault_path, sizeof old_vault_path);
    int n = snprintf(ctx->active_save_path, sizeof ctx->active_save_path, "%s", path);
    ctx->eternal_vault = NULL;
    bool ok = n >= 0 && (size_t)n < sizeof ctx->active_save_path &&
        reload_eternal_vault_from_disk(ctx) && sync_eternal_after_world_load(ctx, w);
    if (ok) {
        free(old_vault);
        return true;
    }
    free(ctx->eternal_vault);
    ctx->eternal_vault = old_vault;
    if (old_state) *old_state = state;
    else free(ctx->eternal);
    ctx->eternal = old_state;
    ctx->eternal_rt = runtime;
    ctx->eternal_vault_dirty = dirty;
    memcpy(ctx->active_save_path, old_path, sizeof old_path);
    memcpy(ctx->eternal_vault_path, old_vault_path, sizeof old_vault_path);
    return false;
}

static void persist_fallen_world_to_disk(struct interactive_ctx *ctx)
{
    if (!ctx->active_save_path[0] || !ctx->world || !ctx->eternal) return;
    if (!retry_eternal_tx(ctx)) return;
    struct inq_world_save snap = {0};
    struct inq_eternal_save_guard guard = {0};
    if (!inq_eternal_world_begin_save(ctx->world, ctx->eternal, &ctx->eternal_rt, &guard))
        return;
    bool captured = inq_world_save_capture(ctx->world, &snap);
    inq_eternal_world_end_save(ctx->world, &guard);
    if (captured) {
        struct inq_save_meta meta = {
            .mode = ctx->save_mode,
            .saved_unix_sec = (int64_t)time(NULL),
            .player_class = snap.player_class,
            .lang = (uint8_t)ctx->cfg->lang,
            .level = snap.level, .hp = snap.hp, .max_hp = snap.max_hp,
            .gold = snap.gold, .tick = snap.tick
        };
        memcpy(meta.level_name, snap.level_name, sizeof meta.level_name);
        (void)snprintf(meta.label, sizeof meta.label, "%.63s", snap.player_name);
        (void)inq_world_save_write_file_ex(ctx->active_save_path, &snap, &meta,
                                           true, NULL, NULL);
    }
    inq_world_save_free(&snap);
}

static bool commit_eternal_character_save(struct interactive_ctx *ctx, const char *path)
{
    if (!retry_eternal_tx(ctx)) return false;
    (void)snprintf(ctx->active_save_path, sizeof ctx->active_save_path, "%s", path);
    if (!resolve_eternal_vault_path(ctx)) return false;
    if (ctx->eternal && ctx->eternal_vault) {
        inq_eternal_vault_record_loot_seq(ctx->eternal_vault,
            ctx->eternal->hero_id, ctx->eternal->loot_seq);
        if (!ctx->in_hub_tx) return save_eternal_vault(ctx);
    }
    return true;
}

static bool eternal_permadeath_locked(const struct interactive_ctx *ctx)
{
    return ctx->eternal && ctx->eternal->iron_inquisitor && ctx->eternal->fallen;
}

static void set_frontend_scan_status(struct interactive_ctx *ctx, const char *msg)
{
    inq_frontend_set_status(ctx->frontend, msg);
    ctx->slot_scan_status_transient = (msg != NULL && msg[0] != '\0');
}

static void set_frontend_action_status(struct interactive_ctx *ctx, const char *msg)
{
    inq_frontend_set_status(ctx->frontend, msg);
    ctx->slot_scan_status_transient = false;
    ctx->slot_action_status_sticky = (msg != NULL && msg[0] != '\0');
}

static bool resolve_settings_path(char *path, size_t cap)
{
    struct inq_platform_paths paths;
    char config_dir[768];
    if (!inq_platform_resolve_paths(&paths) ||
        !inq_platform_canonicalize_existing_dir(paths.config_dir, config_dir,
                                                sizeof config_dir))
        return false;
    const char *sep = (strcmp(config_dir, "/") == 0) ? "" : "/";
    int n = snprintf(path, cap, "%s%ssettings.ini", config_dir, sep);
    return n > 0 && (size_t)n < cap;
}

static void fe_options_from_settings(const struct inq_settings *s, struct inq_fe_options *out)
{
    *out = (struct inq_fe_options){
        .width = s->width,
        .height = s->height,
        .fullscreen = s->fullscreen,
        .display_filter = s->display_filter,
        .enhanced_gfx = s->enhanced_gfx,
        .readable_dialogue = s->readable_dialogue,
        .brightness = s->brightness,
        .crt_scanlines = s->crt_scanlines,
        .curved_screen = s->curved_screen,
        .camera_lookahead = s->camera_lookahead,
        .floating_combat_text = s->floating_combat_text,
        .combat_feedback_fx = s->combat_feedback_fx,
        .loot_labels = s->loot_labels,
        .corner_minimap = s->corner_minimap,
        .stretch_fill = s->stretch_fill,
        .borders = s->borders,
        .master_volume = s->master_volume,
        .music_volume = s->music_volume,
        .sfx_volume = s->sfx_volume,
        .ambient_volume = s->ambient_volume,
        .ambient_ogg_volume = s->ambient_ogg_volume,
        .player_volume = s->player_volume,
        .npc_volume = s->npc_volume,
        .other_volume = s->other_volume,
        .ui_volume = s->ui_volume,
    };
}

static void apply_audio_mix(struct interactive_ctx *ctx, const struct inq_fe_options *opts)
{
    if (ctx->audio == NULL)
        return;
    const struct inq_audio_mix mix = {
        .master_vol = opts->master_volume,
        .music_vol = opts->music_volume,
        .sfx_vol = opts->sfx_volume,
        .ambient_vol = opts->ambient_volume,
        .ambient_ogg_vol = opts->ambient_ogg_volume,
        .player_vol = opts->player_volume,
        .npc_vol = opts->npc_volume,
        .other_vol = opts->other_volume,
        .ui_vol = opts->ui_volume,
    };
    inq_audio_set_mix(ctx->audio, &mix);
}

static void sync_frontend_options(struct interactive_ctx *ctx)
{
    if (ctx->frontend != NULL) {
        struct inq_fe_options opts;
        fe_options_from_settings(ctx->cfg, &opts);
        inq_frontend_set_options(ctx->frontend, &opts);
    }
}

static void sync_input_viewport(struct interactive_ctx *ctx)
{
    struct inq_display_layout layout;
    if (ctx->ren && inq_renderer_get_layout(ctx->ren, &layout)) {
        ctx->side_borders_visible = layout.borders_visible;
        inq_input_set_viewport(ctx->router, ctx->cfg->width, ctx->cfg->height,
                               (uint32_t)layout.window_w, (uint32_t)layout.window_h,
                               layout.game.x, layout.game.y, layout.game.w, layout.game.h);
        return;
    }
    uint32_t win_w, win_h;
    if (!inq_window_get_size(ctx->win, &win_w, &win_h)) {
        win_w = ctx->cfg->width;
        win_h = ctx->cfg->height;
    }
    struct inq_rect_i32 dst;
    if (inq_render_calc_aspect_fit(ctx->cfg->width, ctx->cfg->height, win_w, win_h, &dst))
        inq_input_set_viewport(ctx->router, ctx->cfg->width, ctx->cfg->height,
                               win_w, win_h, dst.x, dst.y, dst.w, dst.h);
}

static void emit_border_move(struct interactive_ctx *ctx, int8_t dx, int8_t dy, uint64_t at_time_ns);

static void cancel_border_input(struct interactive_ctx *ctx, uint64_t at_time_ns)
{
    bool stop = ctx->border_stick_moving || ctx->borders.stick_active;
    inq_side_borders_cancel(&ctx->borders, NULL, NULL, NULL);
    if (stop) emit_border_move(ctx, 0, 0, at_time_ns);
}

static void update_side_borders(struct interactive_ctx *ctx)
{
    struct inq_display_layout layout;
    if (!ctx->ren || !inq_renderer_get_layout(ctx->ren, &layout)) return;
    if (!layout.borders_visible) {
        cancel_border_input(ctx, ctx->last_event_ns);
        inq_renderer_set_side_borders(ctx->ren, NULL, 0, 0, NULL, 0, 0, 0u, false);
        ctx->side_borders_visible = false;
        return;
    }
    struct inq_border_state st = {0};
    st.mode = ctx->cfg->borders;
    st.eternal_mode = ctx->eternal != NULL;
    st.display_opts = (struct inq_display_opts){
        ctx->cfg->display_filter, ctx->cfg->crt_scanlines, ctx->cfg->curved_screen,
        ctx->cfg->stretch_fill, ctx->cfg->borders, ctx->cfg->enhanced_gfx };
    if (ctx->ui_screen == 8) {
        st.context = INQ_BORDER_CTX_CUTSCENE;
        st.video_paused = ctx->video_paused;
    } else if (ctx->frontend && inq_frontend_is_open(ctx->frontend)) {
        st.context = INQ_BORDER_CTX_FRONTEND;
        st.fe_screen = (int32_t)inq_frontend_screen(ctx->frontend);
        st.fe_can_back = st.fe_screen != INQ_FE_MAIN;
    } else if (ctx->ui_screen != 0) {
        st.context = INQ_BORDER_CTX_MODAL;
        st.ui_screen = ctx->ui_screen;
    } else {
        st.context = INQ_BORDER_CTX_GAMEPLAY;
    }
    if ((st.context != INQ_BORDER_CTX_GAMEPLAY || st.mode != INQ_BORDERS_TOUCH ||
         ctx->manual_paused || ctx->static_menu_mode) &&
        (ctx->border_stick_moving || ctx->borders.stick_active))
        cancel_border_input(ctx, ctx->last_event_ns);
    st.paused = ctx->manual_paused;
    st.tap_rmb = ctx->tap_rmb_mode;
    st.active_source = ctx->router ? (uint8_t)ctx->router->active_source : 0u;
    st.game_w = (int32_t)layout.game.w;
    st.game_h = (int32_t)layout.game.h;
    st.border_px_w = (int32_t)layout.left.w;
    st.border_px_h = (int32_t)layout.left.h;
    if (ctx->world) {
        st.player_class = (uint8_t)ctx->world->player_class;
        st.hp = ctx->world->hp; st.hp_max = ctx->world->max_hp;
        st.mp = ctx->world->mana; st.mp_max = ctx->world->max_mana;
        st.running = ctx->world->run_mode;
        st.stealth = ctx->world->stealth_active;
        st.combat_stance = inq_world_combat_stance(ctx->world);
        st.party_stance = inq_world_party_stance(ctx->world);
    }
    inq_side_borders_update(&ctx->borders, &st);
    inq_renderer_set_side_borders(ctx->ren, ctx->borders.left_rgba,
        ctx->borders.panel_w, ctx->borders.panel_h, ctx->borders.right_rgba,
        ctx->borders.panel_w, ctx->borders.panel_h, ctx->borders.generation, true);
    ctx->side_borders_visible = true;
}

static void reset_frontend_scan_status(struct interactive_ctx *ctx)
{
    ctx->slot_scan_status_transient = false;
    ctx->slot_action_status_sticky = false;
}

static void clear_ui_drag(struct interactive_ctx *ctx)
{
    ctx->drag_active = false;
    ctx->drag_kind = 0;
    ctx->drag_index = -1;
    ctx->drag_label[0] = '\0';
}

static void reset_ui_focus(struct interactive_ctx *ctx)
{
    clear_ui_drag(ctx);
    ctx->ui_focus_col = 0;
    ctx->ui_focus_row = 0;
}

static void open_frontend_screen(struct interactive_ctx *ctx, enum inq_fe_screen screen,
                                 bool has_world)
{
    reset_ui_focus(ctx);
    inq_frontend_open(ctx->frontend, screen, has_world);
    reset_frontend_scan_status(ctx);
}

static bool frontend_save_slots_open(const struct interactive_ctx *ctx)
{
    enum inq_fe_screen screen = inq_frontend_screen(ctx->frontend);
    return screen == INQ_FE_LOAD_GAME || screen == INQ_FE_SAVE_GAME;
}

static bool frontend_should_poll_disk_saves(const struct interactive_ctx *ctx)
{
    if (ctx->static_menu_mode || ctx->save_file_path == NULL ||
        !inq_world_save_disk_supported() || !ctx->frontend ||
        inq_frontend_has_confirm(ctx->frontend))
        return false;

    return inq_frontend_screen(ctx->frontend) == INQ_FE_MAIN || frontend_save_slots_open(ctx);
}

static void clear_frontend_save_slots(struct interactive_ctx *ctx)
{
    if (!ctx)
        return;
    if (ctx->frontend)
        (void)inq_frontend_bind_save_slots(ctx->frontend, NULL);
    inq_world_save_slot_cache_destroy(ctx->slot_cache);
    ctx->slot_cache = NULL;
    inq_world_save_dir_watch_destroy(ctx->save_dir_watch);
    ctx->save_dir_watch = NULL;
    ctx->save_dir_stat_cache.valid = false;
    ctx->last_save_dir_scan_ns = 0u;
    ctx->last_save_dir_revalidate_ns = 0u;
    ctx->slot_scan_needs_retry = false;
    ctx->slot_scan_revalidating = false;
    ctx->has_next_slot_index = false;
    ctx->next_slot_index = 0u;
}

static bool frontend_shows_save_scan_error(const struct interactive_ctx *ctx)
{
    return frontend_save_slots_open(ctx) ||
           inq_frontend_screen(ctx->frontend) == INQ_FE_MAIN;
}

static void pump_frontend_save_slot_scan(struct interactive_ctx *ctx, bool allow_pending_status,
                                         uint64_t budget_ns)
{
    if (!ctx)
        return;
    ctx->has_pending_visual = false;
    if (!ctx->frontend || !ctx->slot_scan)
        return;

    uint64_t io_start_ns = inq_monotonic_ns();
    enum inq_save_scan_status st = inq_world_save_scan_step(ctx->slot_scan, 8u, budget_ns);
    bool sticky = ctx->slot_action_status_sticky;
    if (st == INQ_SAVE_SCAN_PENDING) {
        if (allow_pending_status && !sticky && !ctx->slot_scan_status_transient)
            set_frontend_scan_status(ctx, "Scanning saved games...");
    } else {
        bool was_revalidating = ctx->slot_scan_revalidating;
        ctx->slot_scan_revalidating = false;
        const char *error = NULL;
        if (st == INQ_SAVE_SCAN_DONE) {
            uint64_t next_idx = 0u;
            ctx->has_next_slot_index = inq_world_save_scan_next_slot_index(ctx->slot_scan, &next_idx);
            ctx->next_slot_index = ctx->has_next_slot_index ? next_idx : 0u;
            if (inq_world_save_scan_changed(ctx->slot_scan)) {
                struct inq_save_slot_cache *next_cache = inq_world_save_scan_take_cache(ctx->slot_scan);
                if (next_cache && inq_frontend_bind_save_slots(ctx->frontend, next_cache)) {
                    inq_world_save_slot_cache_destroy(ctx->slot_cache);
                    ctx->slot_cache = next_cache;
                } else {
                    inq_world_save_slot_cache_destroy(next_cache);
                    error = "Failed to inspect saved games";
                }
            }
        } else {
            clear_frontend_save_slots(ctx);
            error = "Failed to read save directory";
        }

        inq_world_save_scan_destroy(ctx->slot_scan);
        ctx->slot_scan = NULL;
        ctx->slot_scan_quiet = false;
        uint64_t done_ns = inq_monotonic_ns();
        ctx->last_disk_probe_ns = done_ns;
        if (error == NULL) {
            ctx->slot_scan_needs_retry = false;
            ctx->last_save_dir_scan_ns = done_ns;
            if (was_revalidating)
                ctx->last_save_dir_revalidate_ns = done_ns;
        } else {
            ctx->slot_scan_needs_retry = true;
        }
        if (error == NULL) {
            if (!sticky && ctx->slot_scan_status_transient)
                set_frontend_scan_status(ctx, "");
        } else if (!sticky && (allow_pending_status || frontend_shows_save_scan_error(ctx))) {
            set_frontend_scan_status(ctx, error);
        }
    }
    if (ctx->last_clock_ns != 0u)
        resync_clock_after_io(ctx, io_start_ns);
}

static void arm_save_dir_watch(struct interactive_ctx *ctx)
{
    if (!ctx || !ctx->has_save_dir)
        return;

    if (ctx->save_dir_watch != NULL) {
        bool ignored_needs_scan = false;
        if (!inq_world_save_dir_watch_poll(ctx->save_dir_watch, ctx->save_dir, &ignored_needs_scan)) {
            inq_world_save_dir_watch_destroy(ctx->save_dir_watch);
            ctx->save_dir_watch = NULL;
        }
    }
    if (ctx->save_dir_watch == NULL)
        ctx->save_dir_watch = inq_world_save_dir_watch_create(ctx->save_dir);
    if (ctx->save_dir_watch == NULL)
        (void)inq_world_save_dir_stat_changed(ctx->save_dir, &ctx->save_dir_stat_cache);
}

static void start_frontend_save_slot_scan(struct interactive_ctx *ctx, bool allow_pending_status,
                                          uint64_t budget_ns, bool revalidate_contents)
{
    if (!ctx || !ctx->frontend || !ctx->has_save_dir)
        return;

    inq_world_save_scan_destroy(ctx->slot_scan);
    uint64_t io_start_ns = inq_monotonic_ns();
    arm_save_dir_watch(ctx);
    bool effective_revalidate = revalidate_contents || (ctx->slot_cache == NULL);
    ctx->slot_scan = inq_world_save_scan_begin_cached_ex(ctx->save_dir, ctx->save_mode,
                                                        ctx->slot_cache, effective_revalidate);
    ctx->slot_scan_revalidating = (ctx->slot_scan != NULL) && effective_revalidate;
    ctx->slot_scan_quiet = ctx->slot_scan != NULL && !allow_pending_status;
    if (!ctx->slot_scan) {
        clear_frontend_save_slots(ctx);
        ctx->last_disk_probe_ns = inq_monotonic_ns();
        if (!ctx->slot_action_status_sticky &&
            (allow_pending_status || frontend_shows_save_scan_error(ctx)))
            set_frontend_scan_status(ctx, "Failed to read save directory");
    }
    if (ctx->last_clock_ns != 0u)
        resync_clock_after_io(ctx, io_start_ns);
    if (ctx->slot_scan)
        pump_frontend_save_slot_scan(ctx, allow_pending_status, budget_ns);
}

static void refresh_frontend_save_slots(struct interactive_ctx *ctx)
{
    start_frontend_save_slot_scan(ctx, false, UINT64_C(6000000), false);
}

static void open_frontend_save_slots(struct interactive_ctx *ctx,
                                     enum inq_fe_screen screen, bool has_world)
{
    open_frontend_screen(ctx, screen, has_world);
    ctx->slot_scan_quiet = false;
    if (ctx->slot_scan && ctx->slot_scan_revalidating)
        pump_frontend_save_slot_scan(ctx, true, UINT64_C(6000000));
    else
        start_frontend_save_slot_scan(ctx, true, UINT64_C(6000000), true);
}

static enum inq_save_read_status probe_disk_save(struct interactive_ctx *ctx)
{
    if (!inq_world_save_disk_supported() || ctx->save_file_path == NULL)
        return INQ_SAVE_READ_MISSING;

    uint64_t io_start_ns = inq_monotonic_ns();
    enum inq_save_read_status status = inq_world_save_probe_private_file_cached(
        ctx->save_file_path, ctx->save_mode, &ctx->disk_save_cache);
    if (ctx->last_clock_ns != 0u)
        resync_clock_after_io(ctx, io_start_ns);
    return status;
}

static enum inq_save_read_status refresh_frontend_disk_save(struct interactive_ctx *ctx,
                                                            uint64_t now_ns,
                                                            bool throttle)
{
    if (!ctx)
        return INQ_SAVE_READ_MISSING;
    ctx->has_pending_visual = false;
    if (!ctx->frontend)
        return INQ_SAVE_READ_MISSING;
    if ((ctx->save_file_path == NULL && !ctx->has_save_dir) ||
        !inq_world_save_disk_supported()) {
        inq_frontend_set_has_disk_save(ctx->frontend, false);
        return INQ_SAVE_READ_MISSING;
    }
    if (throttle && ctx->last_disk_probe_ns != 0u && now_ns >= ctx->last_disk_probe_ns &&
        now_ns - ctx->last_disk_probe_ns < UINT64_C(500000000)) {
        return ctx->disk_save_cache.valid ? ctx->disk_save_cache.status : INQ_SAVE_READ_MISSING;
    }
    if (ctx->has_save_dir) {
        ctx->last_disk_probe_ns = now_ns ? now_ns : inq_monotonic_ns();
        if (!ctx->slot_scan) {
            bool needs_scan = (ctx->slot_cache == NULL) || ctx->slot_scan_needs_retry;
            bool revalidate = ctx->slot_scan_needs_retry;
            if (!needs_scan) {
                static const uint64_t revalidate_interval_ns = UINT64_C(10000000000);
                static const uint64_t fallback_scan_interval_ns = UINT64_C(5000000000);
                uint64_t check_now = ctx->last_disk_probe_ns;
                bool periodic_revalidate_due = ctx->last_save_dir_revalidate_ns == 0u ||
                    check_now < ctx->last_save_dir_revalidate_ns ||
                    check_now - ctx->last_save_dir_revalidate_ns >= revalidate_interval_ns;
                uint64_t io_start_ns = inq_monotonic_ns();
                if (ctx->save_dir_watch != NULL) {
                    bool watch_needs_scan = true;
                    if (!inq_world_save_dir_watch_poll(ctx->save_dir_watch, ctx->save_dir,
                                                       &watch_needs_scan)) {
                        inq_world_save_dir_watch_destroy(ctx->save_dir_watch);
                        ctx->save_dir_watch = NULL;
                        needs_scan = true;
                    } else {
                        needs_scan = watch_needs_scan || periodic_revalidate_due;
                    }
                } else {
                    bool fallback_due = ctx->last_save_dir_scan_ns == 0u ||
                        check_now < ctx->last_save_dir_scan_ns ||
                        check_now - ctx->last_save_dir_scan_ns >= fallback_scan_interval_ns;
                    needs_scan = !throttle ||
                        inq_world_save_dir_stat_changed(ctx->save_dir, &ctx->save_dir_stat_cache) ||
                        fallback_due || periodic_revalidate_due;
                }
                if (periodic_revalidate_due)
                    revalidate = true;
                if (ctx->last_clock_ns != 0u)
                    resync_clock_after_io(ctx, io_start_ns);
            }
            if (needs_scan)
                start_frontend_save_slot_scan(ctx, false, UINT64_C(2000000), revalidate);
        }
        return ctx->disk_save_cache.valid ? ctx->disk_save_cache.status : INQ_SAVE_READ_MISSING;
    }
    enum inq_save_read_status st = probe_disk_save(ctx);
    ctx->last_disk_probe_ns = now_ns ? now_ns : inq_monotonic_ns();
    inq_frontend_set_has_disk_save(ctx->frontend, st == INQ_SAVE_READ_OK);
    return st;
}

static bool is_ui_overlay_open(const struct interactive_ctx *ctx)
{
    return ctx->static_menu_mode || ctx->manual_paused || (ctx->ui_screen != 0) ||
           inq_frontend_is_open(ctx->frontend);
}

static bool tick_limit_reached(const struct interactive_ctx *ctx)
{
    return ctx->has_tick_limit && ctx->ticks_executed >= ctx->tick_limit;
}

static bool audio_zone_known(const char *zone_name, void *opaque)
{
    return inq_audio_has_zone((const struct inq_audio *)opaque, zone_name);
}

static uint32_t calc_audio_dt_ms(struct interactive_ctx *ctx, uint64_t now_ns, bool paused)
{
    if (paused || ctx->prev_audio_paused || now_ns <= ctx->last_audio_ns) {
        ctx->last_audio_ns = now_ns;
        return 0u;
    }
    uint64_t elapsed_ms = (now_ns - ctx->last_audio_ns) / UINT64_C(1000000);
    if (elapsed_ms > 250u) {
        ctx->last_audio_ns = now_ns;
        return 250u;
    }
    ctx->last_audio_ns += elapsed_ms * UINT64_C(1000000);
    return (uint32_t)elapsed_ms;
}

static void sync_world_audio(struct interactive_ctx *ctx, uint64_t now_ns)
{
    if (!ctx || !ctx->audio) return;
    if (ctx->ui_screen == 8 && ctx->video_player) {
        bool paused = ctx->video_paused || ctx->manual_paused || ctx->static_menu_mode;
        inq_audio_set_paused(ctx->audio, paused);
        ctx->prev_audio_paused = paused;
        ctx->last_audio_ns = now_ns;
        return;
    }
    bool frontend_open = ctx->frontend && inq_frontend_is_open(ctx->frontend);
    if (!ctx->world || frontend_open) {
        if (frontend_open && !ctx->static_menu_mode) {
            if (ctx->world && !ctx->prev_frontend_open) {
                struct inq_world_audio_cue cue;
                while (inq_world_pop_audio_cue(ctx->world, &cue))
                    continue;
                inq_audio_sync_zones(ctx->audio, NULL, 0u, false);
                ctx->prev_audio_screen = ctx->ui_screen;
            }
            inq_audio_set_paused(ctx->audio, false);
            const char *cur = inq_audio_current_music(ctx->audio);
            if (!cur || strcmp(cur, "chram") != 0)
                (void)inq_audio_play_music(ctx->audio, "chram");
            uint32_t dt_ms = calc_audio_dt_ms(ctx, now_ns, false);
            ctx->prev_audio_paused = false;
            ctx->prev_frontend_open = true;
            inq_audio_update(ctx->audio, dt_ms);
        } else {
            inq_audio_set_paused(ctx->audio, true);
            ctx->last_audio_ns = now_ns;
            ctx->prev_audio_paused = true;
            ctx->prev_frontend_open = frontend_open;
        }
        return;
    }
    ctx->prev_frontend_open = false;

    static const char *const steps[] = {
        "audio/characters/step_stone1.wav",
        "audio/characters/step_stone2.wav",
        "audio/characters/step_stone3.wav",
        "audio/characters/step_stone4.wav",
    };
    static const char *const swings[] = {
        "audio/weapons/long_blade1.wav",
        "audio/weapons/long_blade2.wav",
        "audio/weapons/long_blade3.wav",
    };
    static const char *const spells[] = {
        "audio/spells/dotek.wav",
        "audio/spells/vytrvalost.wav",
        "audio/spells/pozehnani.wav",
        "audio/spells/stit.wav",
        "audio/spells/cepel.wav",
        "audio/spells/blesk.wav",
        "audio/spells/kulovy_blesk.wav",
        "audio/spells/dest.wav",
        "audio/spells/hnev.wav",
    };
    static const char *const player_hurt_paths[INQ_CLASS_COUNT] = {
        [INQ_CLASS_PALADIN] = "audio/characters/paladin/paladin_hit.wav",
        [INQ_CLASS_PRIEST] = "audio/characters/priest/priest_hit.wav",
        [INQ_CLASS_THIEF] = "audio/characters/rogue/zlodej_hit.wav",
    };
    static const char *const player_death_paths[INQ_CLASS_COUNT] = {
        [INQ_CLASS_PALADIN] = "audio/characters/paladin/paladin_death.wav",
        [INQ_CLASS_PRIEST] = "audio/characters/priest/priest_death.wav",
        [INQ_CLASS_THIEF] = "audio/characters/rogue/zlodej_death.wav",
    };
    static const char *const cue_paths[] = {
        [INQ_SFX_ITEM_PICKUP] = "audio/ui/getitem.wav",
        [INQ_SFX_GOLD_GAIN] = "audio/ui/getitem_gold.wav",
        [INQ_SFX_EQUIP] = "audio/ui/putitem_armour.wav",
        [INQ_SFX_POTION] = "audio/ui/useitem_potion.wav",
        [INQ_SFX_QUEST_NEW] = "audio/ui/setquest.wav",
        [INQ_SFX_QUEST_DONE] = "audio/ui/donequest.wav",
        [INQ_SFX_LEVEL_UP] = "audio/ui/new_level.wav",
        [INQ_SFX_STAT_SPEND] = "audio/ui/add_point.wav",
        [INQ_SFX_DOOR_OPEN] = "audio/environment/bars1_open.wav",
        [INQ_SFX_DOOR_CLOSE] = "audio/environment/bars1_close.wav",
        [INQ_SFX_CONTAINER_OPEN] = "audio/environment/barrel1_open.wav",
        [INQ_SFX_DIALOG_CLICK] = "audio/ui/dialog_select.wav",
    };

    bool paused = ctx->manual_paused || ctx->static_menu_mode;
    inq_audio_set_paused(ctx->audio, paused);
    if (ctx->world->audio_reset_seq != ctx->prev_audio_reset_seq) {
        inq_audio_reset_session(ctx->audio);
        ctx->prev_audio_reset_seq = ctx->world->audio_reset_seq;
        ctx->prev_audio_screen = ctx->ui_screen;
        ctx->last_audio_ns = now_ns;
        ctx->prev_audio_paused = paused;
    }
    if (ctx->ui_screen != ctx->prev_audio_screen) {
        if (!paused) {
            bool was_panel = ctx->prev_audio_screen >= 1 && ctx->prev_audio_screen <= 5;
            bool is_panel = ctx->ui_screen >= 1 && ctx->ui_screen <= 5;
            const char *path = NULL;
            if (ctx->ui_screen == 3)
                path = "audio/ui/use_automapping.wav";
            else if (ctx->prev_audio_screen == 0 && is_panel)
                path = "audio/ui/multipanelshow.wav";
            else if (was_panel && ctx->ui_screen == 0)
                path = "audio/ui/multipanelhide.wav";
            else if (was_panel && is_panel)
                path = "audio/ui/multipanelchange.wav";
            if (path)
                inq_audio_play_sfx_path_cat(ctx->audio, path, 100u, INQ_AUDIO_CAT_UI);
        }
        ctx->prev_audio_screen = ctx->ui_screen;
    }

    struct inq_world_audio_cue cue;
    int32_t cam_x = 0, cam_y = 0;
    inq_world_render_cam(ctx->world, &cam_x, &cam_y);
    int8_t combat_pan = 0;
    if (ctx->world->last_combat_sfx_has_wx && ctx->cfg->width) {
        int64_t p = ((int64_t)ctx->world->last_combat_sfx_wx - cam_x) * 200 /
                    ctx->cfg->width - 100;
        combat_pan = (int8_t)(p < -100 ? -100 : p > 100 ? 100 : p);
    }
    int32_t anim = ctx->world->player_anim_mode;
    if (!paused && (anim == INQ_PANIM_WALK_A || anim == INQ_PANIM_WALK_B) &&
        anim != ctx->prev_walk_anim && now_ns >= ctx->last_footstep_ns &&
        now_ns - ctx->last_footstep_ns >= UINT64_C(280000000)) {
        (void)inq_audio_play_sfx_path_cat(ctx->audio, steps[ctx->audio_step_seq++ % 4u],
                                         50u, INQ_AUDIO_CAT_PLAYER);
        ctx->last_footstep_ns = now_ns;
    }
    ctx->prev_walk_anim = anim;
    if (ctx->world->drop_chime_kind) {
        if (!paused) {
            uint8_t kind = ctx->world->drop_chime_kind;
            uint8_t volume = kind >= 3u ? 95u : kind == 2u ? 78u : 60u;
            if (kind < 3u || !inq_audio_play_sfx_path_cat(ctx->audio, "audio/ui/levelup.wav", volume, INQ_AUDIO_CAT_UI))
                (void)inq_audio_play_sfx_path_cat(ctx->audio, "audio/ui/getitem.wav", volume, INQ_AUDIO_CAT_UI);
        }
        ctx->world->drop_chime_kind = 0;
    }
    while (inq_world_pop_audio_cue(ctx->world, &cue)) {
        if (paused)
            continue;
        const char *path = NULL;
        char char_path[128];
        uint8_t volume_pct = 100u;
        enum inq_audio_category cat = INQ_AUDIO_CAT_OTHER;
        switch (cue.kind) {
        case INQ_SFX_STEP:
            continue;
        case INQ_SFX_MELEE_SWING:
            cat = INQ_AUDIO_CAT_PLAYER;
            path = swings[ctx->audio_swing_seq++ % 3u];
            break;
        case INQ_SFX_MELEE_HIT:
        case INQ_SFX_NPC_DEATH:
        case INQ_SFX_NPC_ALERT:
            cat = INQ_AUDIO_CAT_NPC;
            if (cue.name[0] != '\0' && cue.name[0] != '/' && !strstr(cue.name, "..")) {
                int n = snprintf(char_path, sizeof char_path, "audio/characters/%s.wav", cue.name);
                if (n > 0 && (size_t)n < sizeof char_path)
                    path = char_path;
            }
            break;
        case INQ_SFX_SPELL_CAST:
            if (cue.name[0] != '\0' && cue.name[0] != '/' && !strstr(cue.name, ".."))
                path = cue.name;
            else if (cue.param < sizeof spells / sizeof spells[0])
                path = spells[cue.param];
            break;
        case INQ_SFX_SCRIPT_SOUND:
            inq_audio_play_named_sfx_cat_pan(ctx->audio, cue.name, 100u, INQ_AUDIO_CAT_OTHER,
                                             combat_pan);
            break;
        case INQ_SFX_PLAYER_HURT:
        case INQ_SFX_PLAYER_DEATH:
            cat = INQ_AUDIO_CAT_PLAYER;
            if ((unsigned int)ctx->world->player_class < INQ_CLASS_COUNT)
                path = cue.kind == INQ_SFX_PLAYER_HURT
                    ? player_hurt_paths[ctx->world->player_class]
                    : player_death_paths[ctx->world->player_class];
            break;
        default:
            if ((size_t)cue.kind < sizeof cue_paths / sizeof cue_paths[0])
                path = cue_paths[cue.kind];
            break;
        }
        if (path)
            inq_audio_play_sfx_path_cat_pan(ctx->audio, path, volume_pct, cat,
                cat == INQ_AUDIO_CAT_NPC ? combat_pan : 0);
    }

    const char *zones[64];
    bool in_combat = false;
    size_t zcount = inq_world_audio_zones(ctx->world, zones, sizeof zones / sizeof zones[0],
                                         audio_zone_known, ctx->audio, &in_combat);
    uint8_t audio_hour = (uint8_t)((12u + (ctx->world->tick / UINT64_C(1800))) % UINT64_C(24));
    inq_audio_sync_zones_at_hour(ctx->audio, audio_hour, zones, zcount, in_combat);

    uint32_t dt_ms = calc_audio_dt_ms(ctx, now_ns, paused);
    ctx->prev_audio_paused = paused;
    inq_audio_update(ctx->audio, dt_ms);
}

static void sync_overlay_state(struct interactive_ctx *ctx, uint64_t at_time_ns)
{
    bool want_overlay = is_ui_overlay_open(ctx);
    bool was_overlay = ctx->router->ui_mode;
    enum inq_pace_mode target_mode = want_overlay ? INQ_PACE_EVENT_ONLY : ctx->active_mode;
    if (target_mode == INQ_PACE_EVENT_ONLY && ctx->pacer.mode != INQ_PACE_EVENT_ONLY) {
        if (at_time_ns > ctx->last_clock_ns) {
            uint64_t elapsed = at_time_ns - ctx->last_clock_ns;
            uint64_t rem_sub = (ctx->clock.accum_sub_ns < INQ_SIM_SUBNS_PER_STEP)
                ? (INQ_SIM_SUBNS_PER_STEP - ctx->clock.accum_sub_ns) : 1u;
            uint64_t rem_ns = (rem_sub + (uint64_t)INQ_SIM_HZ - 1u) / (uint64_t)INQ_SIM_HZ;
            uint64_t cap = (rem_ns > 0u) ? (rem_ns - 1u) : 0u;
            uint64_t frac = (elapsed > cap) ? cap : elapsed;
            if (frac > 0u) {
                (void)inq_tick_clock_advance(&ctx->clock, frac);
                ctx->last_clock_ns += frac;
            }
        }
        inq_pacer_set_mode(&ctx->pacer, INQ_PACE_EVENT_ONLY);
    } else if (target_mode != INQ_PACE_EVENT_ONLY && ctx->pacer.mode == INQ_PACE_EVENT_ONLY) {
        inq_pacer_set_mode(&ctx->pacer, target_mode);
        if (at_time_ns > ctx->last_clock_ns)
            ctx->last_clock_ns = at_time_ns;
        sync_pacer_next_tick(ctx, ctx->last_clock_ns);
    }
    if (!want_overlay && was_overlay) {
        if (!tick_limit_reached(ctx)) {
            if (ctx->has_resume_move) {
                if (ctx->world) {
                    ctx->resume_move.tick = ctx->world->tick;
                    (void)inq_world_apply_cmd(ctx->world, &ctx->resume_move,
                                              ctx->cfg->width, ctx->cfg->height);
                } else {
                    ctx->resume_move.tick = ctx->sim.tick;
                    (void)inq_sim_apply_cmd(&ctx->sim, &ctx->resume_move,
                                           ctx->cfg->width, ctx->cfg->height);
                }
            } else if (ctx->stop_on_resume || ctx->reconcile_pad_on_resume) {
                bool pad_active_held = (ctx->router->active_source == INQ_INPUT_CONTROLLER) &&
                                       ctx->router->has_active_pad &&
                                       (ctx->router->pad_lx != 0 || ctx->router->pad_ly != 0);
                if (pad_active_held) {
                    struct inq_input_cmd live_move = {
                        .tick = ctx->world ? ctx->world->tick : ctx->sim.tick,
                        .kind = INQ_CMD_MOVE_DIR,
                        .dx = ctx->router->pad_lx,
                        .dy = ctx->router->pad_ly
                    };
                    if (ctx->world) {
                        (void)inq_world_apply_cmd(ctx->world, &live_move,
                                                  ctx->cfg->width, ctx->cfg->height);
                    } else {
                        (void)inq_sim_apply_cmd(&ctx->sim, &live_move,
                                               ctx->cfg->width, ctx->cfg->height);
                    }
                } else if (ctx->stop_on_resume) {
                    struct inq_input_cmd stop_cmd = {
                        .tick = ctx->world ? ctx->world->tick : ctx->sim.tick,
                        .kind = INQ_CMD_STOP_HOLD
                    };
                    if (ctx->world) {
                        (void)inq_world_apply_cmd(ctx->world, &stop_cmd,
                                                  ctx->cfg->width, ctx->cfg->height);
                    } else {
                        (void)inq_sim_apply_cmd(&ctx->sim, &stop_cmd,
                                               ctx->cfg->width, ctx->cfg->height);
                    }
                }
            }
        }
        ctx->has_resume_move = false;
        ctx->stop_on_resume = false;
        ctx->reconcile_pad_on_resume = false;
    }
    ctx->router->last_tick = ctx->world ? ctx->world->tick : ctx->sim.tick;
    inq_input_set_ui_mode(ctx->router, want_overlay);
    bool want_text = inq_frontend_wants_text_input(ctx->frontend);
    inq_input_set_text_mode(ctx->router, want_text);
    if (ctx->frontend)
        inq_frontend_set_ime_preedit(ctx->frontend, inq_input_ime_preedit(ctx->router));
    inq_platform_set_text_input(want_text);
    if (ctx->frontend != NULL)
        inq_frontend_set_slot_actions_disabled(ctx->frontend,
                                              ctx->static_menu_mode || tick_limit_reached(ctx));
}

static void reset_world_panel_scroll(struct interactive_ctx *ctx)
{
    reset_ui_focus(ctx);
    ctx->scroll_offset = 0;
    ctx->ui_menu_index = 0;
    if (ctx->world) ctx->world->journal_detail_scroll = 0;
    if (ctx->world) ctx->world->spellbook_detail_scroll = 0;
}

static void close_cutscene_player(struct interactive_ctx *ctx)
{
    if (!ctx)
        return;
    if (ctx->video_player) {
        inq_video_destroy(ctx->video_player);
        ctx->video_player = NULL;
    }
    ctx->video_paused = false;
    ctx->video_frame_seq = 0u;
    ctx->video_last_ns = 0u;
    if (ctx->audio)
        inq_audio_set_cutscene_active(ctx->audio, false);
}

static void pump_cutscene_audio(struct interactive_ctx *ctx)
{
    if (!ctx || !ctx->audio || !ctx->video_player)
        return;
    int16_t buf[2048u * 2u];
    size_t queued = inq_audio_cutscene_queued_frames(ctx->audio);
    size_t budget = queued < 8192u ? 8192u - queued : 0u;
    for (;;) {
        size_t space = inq_audio_cutscene_free_frames(ctx->audio);
        if (space == 0u || budget == 0u)
            break;
        size_t want = space < 2048u ? space : 2048u;
        if (want > budget) want = budget;
        size_t n = inq_video_pop_audio(ctx->video_player, buf, want);
        if (n == 0u)
            break;
        size_t pushed = inq_audio_push_cutscene_pcm(ctx->audio, buf, n);
        budget -= pushed;
        if (pushed < n)
            break;
    }
}

static bool start_cutscene_player(struct interactive_ctx *ctx, const char *movie,
                                  enum inq_lang lang)
{
    close_cutscene_player(ctx);
    ctx->video_player = inq_video_open_gamedata_lang(ctx->gamedata_dir, movie, lang);
    if (!ctx->video_player) {
        inq_logf(INQ_LOG_WARN, "video", "could not play %s (decoder or GameData)", movie);
        return false;
    }
    ctx->ui_screen = 8;
    ctx->video_last_ns = inq_monotonic_ns();
    ctx->video_frame_seq = inq_video_frame_seq(ctx->video_player);
    if (ctx->audio) {
        inq_audio_set_cutscene_active(ctx->audio, true);
        inq_audio_set_paused(ctx->audio, false);
        pump_cutscene_audio(ctx);
    }
    inq_logf(INQ_LOG_INFO, "video", "playing %s", movie);
    return true;
}

static bool cutscene_audio_draining(const struct interactive_ctx *ctx)
{
    if (!ctx || !ctx->video_player || !ctx->audio || !inq_audio_device_open(ctx->audio))
        return false;
    if (inq_audio_cutscene_queued_frames(ctx->audio) > 0u)
        return true;
    return inq_video_pending_audio(ctx->video_player) > 0u &&
           inq_audio_cutscene_free_frames(ctx->audio) > 0u;
}

static void poll_world_act_banner(struct interactive_ctx *ctx, uint64_t at_time_ns)
{
    if (!ctx || !ctx->world || ctx->ui_screen == 8 || ctx->static_menu_mode ||
        ctx->has_tick_limit || inq_world_take_act_banner(ctx->world) == 0u)
        return;

    if (ctx->world->dlg.active) inq_world_dialogue_close(ctx->world);
    if (ctx->world->book_open) inq_world_close_book(ctx->world);
    ctx->world->map_mode = 0u;
    ctx->world->act_scroll = 0;
    ctx->ui_screen = 11;
    sync_overlay_state(ctx, at_time_ns);
}

static void dismiss_world_overlay(struct interactive_ctx *ctx)
{
    reset_ui_focus(ctx);
    bool quit_after = false;
    if (ctx->world && ctx->ui_screen == 6) {
        inq_world_dialogue_close(ctx->world);
    } else if (ctx->world && ctx->ui_screen == 7) {
        inq_world_trade_close(ctx->world);
    } else if (ctx->ui_screen == 8) {
        close_cutscene_player(ctx);
        if (ctx->world) {
            quit_after = ctx->world->active_movie_quit_after;
            ctx->world->active_movie[0] = '\0';
            ctx->world->active_movie_quit_after = false;
        }
    } else if (ctx->world && ctx->ui_screen == 9) {
        inq_world_container_close(ctx->world);
    } else if (ctx->world && ctx->ui_screen == 10) {
        inq_world_close_book(ctx->world);
    } else if (ctx->world && ctx->ui_screen == 11) {
        inq_world_close_act_banner(ctx->world);
    } else if (ctx->world && ctx->ui_screen == 3) {
        ctx->world->map_mode = 0u;
    }
    if (ctx->world) {
        inq_world_inv_mode_reset(ctx->world);
        ctx->world->steal_mode = false;
    }
    ctx->ui_screen = 0;
    if (quit_after) {
        if (ctx->frontend) open_frontend_screen(ctx, INQ_FE_MAIN, true);
        else ctx->quit_requested = true;
    }
}

static void toggle_screen(struct interactive_ctx *ctx, int32_t screen_id)
{
    if ((screen_id == 12 || screen_id == 13) && ctx->ui_screen != screen_id &&
        ((ctx->world && ctx->world->dlg.active) || (ctx->ui_screen != 0 && ctx->ui_screen != 12 && ctx->ui_screen != 13))) return;
    reset_ui_focus(ctx);
    int32_t next = (ctx->ui_screen == screen_id) ? 0 : screen_id;
    if (ctx->ui_screen >= 6 && ctx->ui_screen <= 11) {
        bool quit_after = ctx->world && ctx->ui_screen == 8 &&
                          ctx->world->active_movie_quit_after;
        dismiss_world_overlay(ctx);
        if (quit_after) return;
    }
    if (ctx->world && ctx->ui_screen == 1 && next != 1)
        inq_world_inv_mode_reset(ctx->world);
    if (ctx->world && next != 0)
        ctx->world->steal_mode = false;
    if (ctx->world && (ctx->ui_screen == 3 || next == 3))
        ctx->world->map_mode = 0u;
    ctx->ui_screen = next;
    if (ctx->world) reset_world_panel_scroll(ctx);
}

static int32_t world_panel_max_scroll(const struct interactive_ctx *ctx)
{
    size_t n;
    if (ctx->world && ctx->ui_screen == 2) {
        switch (ctx->world->journal_tab) {
        case 0: n = ctx->world->quest_count > 0u ? ctx->world->quest_count : ctx->world->log_count; break;
        case 1: n = ctx->world->note_count; break;
        case 2: n = ctx->world->log_count; break;
        default: n = 0u; break;
        }
    } else if (ctx->world && ctx->ui_screen == 1) {
        n = ctx->world->inventory_count > INQ_EQUIP_COUNT
            ? ctx->world->inventory_count : INQ_EQUIP_COUNT;
    } else if (ctx->world && ctx->ui_screen == 4) {
        n = inq_world_class_skill_count(ctx->world);
    } else if (ctx->world && ctx->ui_screen == 5) {
        if (ctx->world->spellbook_mode != 0u)
            n = inq_world_char_skill_count(ctx->world);
        else
            n = (ctx->world->spellbook_tab >= 1u &&
                 ctx->world->spellbook_tab <= INQ_MAGIC_SCHOOL_COUNT) ? 10u : INQ_WORLD_CLASS_SPELLS;
    } else if (ctx->world && ctx->ui_screen == 7) {
        n = inq_world_trade_stock_count(ctx->world);
        if (n < ctx->world->inventory_count) n = ctx->world->inventory_count;
        size_t last_row = n > 0u ? n - 1u : 0u;
        return last_row > (size_t)INT32_MAX ? INT32_MAX : (int32_t)last_row;
    } else if (ctx->world && ctx->ui_screen == 9) {
        n = inq_world_container_item_count(ctx->world);
        if (n < ctx->world->inventory_count) n = ctx->world->inventory_count;
        size_t last_row = n > 0u ? n - 1u : 0u;
        return last_row > (size_t)INT32_MAX ? INT32_MAX : (int32_t)last_row;
    } else {
        return 120;
    }
    const int32_t limit = INT32_MAX / 2;
    size_t idx = n > 0u ? n - 1u : 0u;
    return idx > (size_t)limit / 8u ? limit : (int32_t)(idx * 8u);
}

static void clamp_modal_list_scroll(struct interactive_ctx *ctx)
{
    if (!ctx || !ctx->world || !(ctx->ui_screen == 7 || ctx->ui_screen == 9))
        return;
    int32_t max_scroll = world_panel_max_scroll(ctx);
    ctx->scroll_offset = clamp_i32_local(ctx->scroll_offset, 0, max_scroll);
}

static void scroll_world_journal(struct interactive_ctx *ctx, int64_t delta_lines,
                                 int64_t entry_step)
{
    if (!ctx->world || ctx->ui_screen != 2) return;
    if ((ctx->world->journal_tab == 0u && ctx->world->quest_count > 0u) ||
        ctx->world->journal_tab == 1u) {
        int32_t detail_max = inq_world_journal_detail_max_scroll(
            ctx->world, ctx->cfg->width, ctx->cfg->height, ctx->scroll_offset);
        int32_t cur = clamp_i32_local(ctx->world->journal_detail_scroll, 0, detail_max);
        if ((delta_lines > 0 && cur < detail_max) || (delta_lines < 0 && cur > 0)) {
            int64_t next = (int64_t)cur + delta_lines;
            if (next < 0) next = 0;
            else if (next > (int64_t)detail_max) next = detail_max;
            ctx->world->journal_detail_scroll = (int32_t)next;
            return;
        }
        ctx->world->journal_detail_scroll = cur;
    }

    int32_t max_panel = world_panel_max_scroll(ctx);
    int64_t next_panel = (int64_t)ctx->scroll_offset + entry_step;
    if (next_panel < 0) next_panel = 0;
    else if (next_panel > (int64_t)max_panel) next_panel = max_panel;
    int32_t next_scroll = (int32_t)next_panel;
    if (next_scroll != ctx->scroll_offset) {
        ctx->scroll_offset = next_scroll;
        ctx->world->journal_detail_scroll = 0;
    }
}

static void scroll_dialogue(struct interactive_ctx *ctx, int64_t delta)
{
    int32_t max_scroll = inq_world_dialogue_max_scroll(ctx->world, ctx->cfg->width,
                                                     ctx->cfg->height);
    int32_t offset = clamp_i32_local(ctx->world->dlg.scroll_offset, 0, max_scroll);
    int64_t next = (int64_t)offset + delta;
    if (next < 0) next = 0;
    else if (next > max_scroll) next = max_scroll;
    ctx->world->dlg.scroll_offset = (int32_t)next;
}

static void copy_quicksave_status(char *out_status, size_t out_status_cap, const char *status)
{
    if (out_status && out_status_cap > 0u)
        (void)snprintf(out_status, out_status_cap, "%s", status);
}

static void clear_pending_save_target(struct interactive_ctx *ctx)
{
    ctx->has_pending_save_target = false;
    ctx->pending_save_target = (struct inq_save_file_id){0};
}

static bool perform_quicksave(struct interactive_ctx *ctx, bool allow_overwrite,
                              const struct inq_save_file_id *expected_existing,
                              char *out_status, size_t out_status_cap, bool *out_exists,
                              struct inq_save_file_id *out_existing)
{
    if (out_exists != NULL)
        *out_exists = false;
    if (out_existing != NULL)
        *out_existing = (struct inq_save_file_id){0};
    if (out_status && out_status_cap > 0u)
        out_status[0] = '\0';
    if (ctx->eternal && !retry_eternal_tx(ctx)) {
        copy_quicksave_status(out_status, out_status_cap, "Quicksave failed");
        return false;
    }

    if (!tick_limit_reached(ctx)) {
        if (ctx->world && (ctx->world->dlg.active || ctx->ui_screen == 6 ||
                           ctx->ui_screen == 8)) {
            const char *status = ctx->ui_screen == 8
                ? "Cannot save during cutscene" : "Cannot save during dialogue";
            inq_world_push_log(ctx->world, status);
            copy_quicksave_status(out_status, out_status_cap, status);
            return false;
        }
        if (ctx->world != NULL) {
            struct inq_world_save snap = {0};
            struct inq_eternal_save_guard guard = {0};
            if (ctx->eternal && !inq_eternal_world_begin_save(
                    ctx->world, ctx->eternal, &ctx->eternal_rt, &guard)) {
                copy_quicksave_status(out_status, out_status_cap, "Quicksave failed");
                return false;
            }
            bool captured = inq_world_save_capture(ctx->world, &snap);
            if (ctx->eternal) inq_eternal_world_end_save(ctx->world, &guard);
            if (!captured) {
                const char *status =
                    ctx->world->dlg.active ? "Cannot save during dialogue" : "Quicksave failed";
                inq_world_push_log(ctx->world, status);
                copy_quicksave_status(out_status, out_status_cap, status);
                return false;
            }
            if (ctx->save_file_path != NULL) {
                /* When --save-file is configured, F5/F9 operate strictly on that disk slot. */
                struct inq_save_meta meta = {
                    .mode = ctx->save_mode,
                    .saved_unix_sec = (int64_t)time(NULL),
                    .player_class = (uint8_t)ctx->world->player_class,
                    .lang = (uint8_t)ctx->cfg->lang,
                    .label = "Quicksave"
                };
                uint64_t io_start_ns = inq_monotonic_ns();
                enum inq_save_write_status write_st =
                    inq_world_save_write_file_ex(ctx->save_file_path, &snap, &meta,
                                                 allow_overwrite, expected_existing, out_existing);
                if (write_st == INQ_SAVE_WRITE_EXISTS) {
                    if (out_exists != NULL)
                        *out_exists = true;
                    resync_clock_after_io(ctx, io_start_ns);
                    inq_world_save_free(&snap);
                    return false;
                }
                char log_msg[INQ_WORLD_LOG_LINE_MAX];
                const char *status;
                if (write_st == INQ_SAVE_WRITE_OK) {
                    status = "Quicksaved";
                } else if (write_st == INQ_SAVE_WRITE_UNSYNCED) {
                    status = "Quicksaved to disk (durability uncertain)";
                } else if (write_st == INQ_SAVE_WRITE_UNKNOWN) {
                    status = "Quicksave failed (disk outcome unknown)";
                } else {
                    char err[96] = {0};
                    bool require_same_class = allow_overwrite && expected_existing == NULL;
                    (void)inq_world_save_check_path_ex(ctx->save_file_path, ctx->save_mode,
                                                       require_same_class,
                                                       (uint8_t)ctx->world->player_class,
                                                       err, sizeof err);
                    (void)snprintf(log_msg, sizeof log_msg,
                                   "Quicksave failed (%s)",
                                   err[0] ? err : "disk save failed");
                    status = log_msg;
                }
                resync_clock_after_io(ctx, io_start_ns);
                inq_world_save_free(&snap);
                if (write_st == INQ_SAVE_WRITE_OK ||
                    (write_st == INQ_SAVE_WRITE_UNSYNCED && !ctx->in_hub_tx)) {
                    if (!commit_eternal_character_save(ctx, ctx->save_file_path)) {
                        status = "Quicksave failed (Eternal character commit failed)";
                        inq_world_push_log(ctx->world, status);
                        copy_quicksave_status(out_status, out_status_cap, status);
                        fputs("inquisitorport: Eternal character save commit failed\n", stderr);
                        return false;
                    }
                    inq_world_push_log(ctx->world, status);
                    copy_quicksave_status(out_status, out_status_cap, status);
                    ctx->quicksave_flash++;
                    return true;
                }
                inq_world_push_log(ctx->world, status);
                copy_quicksave_status(out_status, out_status_cap, status);
                return false;
            }
            if (ctx->eternal && ctx->eternal_vault) {
                if (!ctx->quicksave_eternal_vault)
                    ctx->quicksave_eternal_vault = malloc(sizeof *ctx->quicksave_eternal_vault);
                if (!ctx->quicksave_eternal_vault) {
                    inq_world_save_free(&snap);
                    copy_quicksave_status(out_status, out_status_cap, "Quicksave failed");
                    return false;
                }
                *ctx->quicksave_eternal_vault = *ctx->eternal_vault;
                ctx->has_quicksave_eternal_vault = true;
            }
            inq_world_save_free(&ctx->quicksave_world);
            ctx->quicksave_world = snap;
            ctx->has_world_quicksave = true;
        } else {
            ctx->quicksave_sim = ctx->sim;
        }
        ctx->quicksave_scroll = ctx->scroll_offset;
        ctx->quicksave_ui_screen = ctx->ui_screen;
        ctx->quicksave_menu_index = ctx->ui_menu_index;
        ctx->has_quicksave = true;
        ctx->quicksave_flash++;
        copy_quicksave_status(out_status, out_status_cap, "Quicksaved");
        return true;
    }
    copy_quicksave_status(out_status, out_status_cap, "Quicksave failed");
    return false;
}

static bool save_hub_transfer(struct interactive_ctx *ctx)
{
    if (!retry_eternal_tx(ctx)) return false;
    ctx->eternal_vault_dirty = true;
    if (!inq_eternal_world_store(ctx->world, ctx->eternal)) return false;
    const char *path = ctx->active_save_path[0] ? ctx->active_save_path : ctx->save_file_path;
    if (!path || !path[0]) {
        inq_world_push_log(ctx->world, "Vault transfer not saved: no character save path");
        return false;
    }
    char save_path[sizeof ctx->active_save_path], tmp[832], bak[832], none[832], pending[832];
    int n = snprintf(save_path, sizeof save_path, "%s", path);
    if (n < 0 || (size_t)n >= sizeof save_path || !resolve_eternal_vault_path(ctx) ||
        !ctx->eternal_vault_path[0] || !recover_eternal_tx(ctx, ctx->eternal_vault_path) ||
        !tx_valid_save_path(ctx, ctx->eternal_vault_path, save_path) ||
        !tx_path(tmp, sizeof tmp, ctx->eternal_vault_path, ".tx_tmp") ||
        !tx_path(bak, sizeof bak, ctx->eternal_vault_path, ".tx_save_bak") ||
        !tx_path(none, sizeof none, ctx->eternal_vault_path, ".tx_save_none") ||
        !tx_path(pending, sizeof pending, ctx->eternal_vault_path, ".tx_pending")) return false;
    char err[160] = {0};
    uint8_t *buf = NULL;
    size_t len = 0u;
    inq_eternal_vault_record_loot_seq(ctx->eternal_vault,
                                      ctx->eternal->hero_id, ctx->eternal->loot_seq);
    bool ok = inq_eternal_vault_encode(ctx->eternal_vault, &buf, &len);
    if (ok) ok = inq_platform_write_private_file_atomic(tmp, buf, len, true, err, sizeof err)
                 == INQ_FILE_WRITE_OK;
    free(buf);
    if (!ok || !tx_remove(bak) || !tx_remove(none)) goto fail;
    FILE *f = fopen(save_path, "rb");
    if (f) {
        if (fseek(f, 0, SEEK_END) != 0) { fclose(f); goto fail; }
        long size = ftell(f);
        if (size < 0 || fseek(f, 0, SEEK_SET) != 0) { fclose(f); goto fail; }
        buf = malloc((size_t)size + 1u);
        if (!buf) { fclose(f); goto fail; }
        ok = fread(buf, 1u, (size_t)size, f) == (size_t)size && !ferror(f);
        if (fclose(f) != 0) ok = false;
        if (ok) ok = inq_platform_write_private_file_atomic(bak, buf, (size_t)size, true,
                                                            err, sizeof err) == INQ_FILE_WRITE_OK;
        free(buf);
    } else if (errno == ENOENT) {
        ok = inq_platform_write_private_file_atomic(none, "", 0u, true, err, sizeof err)
             == INQ_FILE_WRITE_OK;
    } else ok = false;
    if (!ok) goto fail;
    if (inq_platform_write_private_file_atomic(pending, save_path, strlen(save_path) + 1u,
                                               true, err, sizeof err) != INQ_FILE_WRITE_OK) {
        if (!recover_eternal_tx(ctx, ctx->eternal_vault_path)) {
            ctx->eternal_tx_blocked = true;
            fputs("inquisitorport: Eternal transaction rollback recovery failed\n", stderr);
        }
        goto fail;
    }
    const char *previous_path = ctx->save_file_path;
    ctx->save_file_path = save_path;
    ctx->in_hub_tx = true;
    ok = perform_quicksave(ctx, true, NULL, NULL, 0u, NULL, NULL);
    ctx->in_hub_tx = false;
    ctx->save_file_path = previous_path;
    if (!ok || !tx_replace_file(tmp, ctx->eternal_vault_path)) {
        if (!recover_eternal_tx(ctx, ctx->eternal_vault_path)) {
            ctx->eternal_tx_blocked = true;
            fputs("inquisitorport: Eternal transaction rollback recovery failed\n", stderr);
        }
        goto fail;
    }
    if (!tx_sync_dir(ctx->eternal_vault_path)) {
        ctx->eternal_tx_blocked = true;
        fprintf(stderr, "inquisitorport: Eternal hub transaction committed, but directory fsync failed; crash durability unconfirmed\n");
        return true;
    }
    if (!tx_remove(bak) || !tx_remove(none) || !tx_remove(pending) || !tx_sync_dir(pending))
        fprintf(stderr, "inquisitorport: Eternal hub transaction cleanup warning: I/O error\n");
    ctx->eternal_vault_dirty = false;
    return true;
fail:
    fprintf(stderr, "inquisitorport: Eternal hub transaction failed: %s\n",
            err[0] ? err : "I/O error");
    return false;
}

struct hub_snapshot {
    struct inq_eternal_state eternal;
    struct inq_eternal_vault vault;
    int32_t gold;
    bool vault_dirty;
};

static struct hub_snapshot *hub_snapshot_create(struct interactive_ctx *ctx)
{
    struct hub_snapshot *snapshot = malloc(sizeof *snapshot);
    if (!snapshot) {
        snprintf(ctx->eternal_hub_ui.status, sizeof ctx->eternal_hub_ui.status,
                 "TRANSFER FAILED - OUT OF MEMORY");
        return NULL;
    }
    snapshot->eternal = *ctx->eternal;
    snapshot->vault = *ctx->eternal_vault;
    snapshot->gold = ctx->world->gold;
    snapshot->vault_dirty = ctx->eternal_vault_dirty;
    return snapshot;
}

static void hub_snapshot_finish(struct interactive_ctx *ctx, struct hub_snapshot *snapshot,
                                bool dirty)
{
    const char *path = ctx->active_save_path[0] ? ctx->active_save_path : ctx->save_file_path;
    if (dirty && !save_hub_transfer(ctx)) {
        *ctx->eternal = snapshot->eternal;
        *ctx->eternal_vault = snapshot->vault;
        ctx->world->gold = snapshot->gold;
        ctx->eternal_vault_dirty = snapshot->vault_dirty;
        ctx->has_quicksave = false;
        inq_frontend_set_has_quicksave(ctx->frontend, false);
        (void)inq_eternal_world_store(ctx->world, ctx->eternal);
        (void)inq_eternal_world_apply_scaling(ctx->world, ctx->eternal, &ctx->eternal_rt);
        snprintf(ctx->eternal_hub_ui.status, sizeof ctx->eternal_hub_ui.status,
                 "%s", (!path || !path[0]) ? "SAVE CHARACTER FIRST" : "SAVE FAILED - REVERTED");
    }
    if (ctx->eternal_tx_blocked) {
        ctx->eternal_vault_dirty = true;
        snprintf(ctx->eternal_hub_ui.status, sizeof ctx->eternal_hub_ui.status,
                 "RECOVERY REQUIRED");
    }
    free(snapshot);
}

static int32_t menu_scroll_row(int32_t scroll_offset)
{
    return ((clamp_i32_local(scroll_offset, -120, 120) + 120) * 4) / 240;
}

static void activate_menu_row(struct interactive_ctx *ctx, int32_t row)
{
    ctx->ui_confirm_count++;
    if (ctx->ui_screen >= 1 && ctx->ui_screen <= 5) {
        if (ctx->world) {
            if (ctx->ui_screen == 1 || ctx->ui_screen == 5) {
                if (!tick_limit_reached(ctx) && !ctx->static_menu_mode) {
                    int32_t idx = (ctx->scroll_offset > 0 ? ctx->scroll_offset / 8 : 0) +
                                  clamp_i32_local(row, 0, 3);
                    struct inq_input_cmd hb = {
                        .tick = ctx->world->tick,
                        .kind = INQ_CMD_HOTBAR_SLOT,
                        .param = (uint32_t)(((ctx->ui_screen == 1) ? idx : (idx + 2)) % 10)
                    };
                    (void)inq_world_apply_cmd(ctx->world, &hb, ctx->cfg->width, ctx->cfg->height);
                }
            } else if (ctx->ui_screen == 2) {
                scroll_world_journal(ctx, 1, INT64_C(8));
            } else if (ctx->ui_screen == 3) {
                ctx->ui_screen = 0;
                ctx->ui_menu_index = clamp_i32_local(ctx->ui_menu_index, 0, 3);
            } else if (ctx->ui_screen == 4) {
                if (!tick_limit_reached(ctx) && !ctx->static_menu_mode) {
                    int32_t stat_idx = clamp_i32_local(row, 0, 4);
                    (void)inq_world_spend_stat(ctx->world, (uint8_t)stat_idx);
                }
            }
            return;
        }
        int32_t idx = menu_scroll_row(ctx->scroll_offset) + clamp_i32_local(row, 0, 3);
        bool can_sim = !tick_limit_reached(ctx) && !ctx->static_menu_mode;
        if (ctx->ui_screen == 1 || ctx->ui_screen == 5) {
            if (can_sim) {
                struct inq_input_cmd hb = {
                    .tick = ctx->sim.tick,
                    .kind = INQ_CMD_HOTBAR_SLOT,
                    .param = (uint32_t)(((ctx->ui_screen == 1) ? idx : (idx + 2)) % 10)
                };
                (void)inq_sim_apply_cmd(&ctx->sim, &hb, ctx->cfg->width, ctx->cfg->height);
            } else {
                ctx->scroll_offset = (ctx->scroll_offset >= 120)
                    ? -120 : clamp_i32_local(ctx->scroll_offset + 60, -120, 120);
            }
        } else if (ctx->ui_screen == 2) {
            ctx->scroll_offset = (ctx->scroll_offset >= 120)
                ? -120 : clamp_i32_local(ctx->scroll_offset + 60, -120, 120);
        } else if (ctx->ui_screen == 3) {
            ctx->ui_screen = 0;
        } else if (ctx->ui_screen == 4) {
            static const enum inq_cmd_kind stance_cmds[4] = {
                INQ_CMD_PARTY_ATTACK, INQ_CMD_PARTY_FOLLOW,
                INQ_CMD_PARTY_GUARD, INQ_CMD_PARTY_HOLD
            };
            if (idx >= 0 && idx < 4 && can_sim) {
                struct inq_input_cmd sc = { .tick = ctx->sim.tick, .kind = stance_cmds[idx] };
                (void)inq_sim_apply_cmd(&ctx->sim, &sc, ctx->cfg->width, ctx->cfg->height);
            } else if (idx >= 0 && idx < 4) {
                ctx->ui_screen = idx + 1;
            } else if (idx == 4) {
                ctx->ui_screen = 1;
            } else if (idx == 5) {
                ctx->ui_screen = 5;
            } else if (idx == 6) {
                ctx->ui_screen = 2;
            } else {
                ctx->ui_screen = 0;
            }
        }
        return;
    }
    switch (row) {
    case 0:
        if (!ctx->static_menu_mode) {
            ctx->ui_screen = 0;
            ctx->manual_paused = false;
        } else {
            ctx->ui_screen = 1;
        }
        break;
    case 1:
        ctx->ui_screen = 1;
        break;
    case 2:
        perform_quicksave(ctx, true, NULL, NULL, 0u, NULL, NULL);
        break;
    case 3:
        ctx->quit_requested = true;
        break;
    default:
        break;
    }
}

static void reconcile_input_after_quickload(struct interactive_ctx *ctx)
{
    if (ctx->static_menu_mode) return;

    bool pad_active_held = (ctx->router->active_source == INQ_INPUT_CONTROLLER) &&
                           ctx->router->has_active_pad &&
                           (ctx->router->pad_lx != 0 || ctx->router->pad_ly != 0);
    if (ctx->world != NULL) {
        bool world_held = ctx->world->move_dir_x != 0 || ctx->world->move_dir_y != 0;
        if (pad_active_held) {
            if (is_ui_overlay_open(ctx)) {
                if (ctx->world->has_target && world_held) {
                    ctx->world->move_dir_x = 0;
                    ctx->world->move_dir_y = 0;
                    ctx->reconcile_pad_on_resume = true;
                } else if (!ctx->world->has_target && world_held) {
                    ctx->stop_on_resume = true;
                } else {
                    ctx->reconcile_pad_on_resume = true;
                }
            } else {
                struct inq_input_cmd cmd = {
                    .tick = ctx->world->tick,
                    .kind = INQ_CMD_MOVE_DIR,
                    .dx = ctx->router->pad_lx,
                    .dy = ctx->router->pad_ly
                };
                (void)inq_world_apply_cmd(ctx->world, &cmd, ctx->cfg->width, ctx->cfg->height);
            }
        } else if (world_held) {
            if (ctx->world->has_target) {
                ctx->world->move_dir_x = 0;
                ctx->world->move_dir_y = 0;
            } else if (is_ui_overlay_open(ctx)) {
                ctx->stop_on_resume = true;
            } else {
                struct inq_input_cmd cmd = {
                    .tick = ctx->world->tick,
                    .kind = INQ_CMD_STOP_HOLD
                };
                (void)inq_world_apply_cmd(ctx->world, &cmd, ctx->cfg->width, ctx->cfg->height);
            }
        }
    } else {
        bool sim_manual = !ctx->sim.actors[0].has_target && ctx->sim.actors[0].manual_control;
        if (!pad_active_held && !sim_manual)
            return;

        if (is_ui_overlay_open(ctx)) {
            if (sim_manual)
                ctx->stop_on_resume = true;
            else
                ctx->reconcile_pad_on_resume = true;
            return;
        }

        struct inq_input_cmd cmd = {
            .tick = ctx->sim.tick,
            .kind = INQ_CMD_STOP_HOLD
        };
        if (pad_active_held) {
            cmd.kind = INQ_CMD_MOVE_DIR;
            cmd.dx = ctx->router->pad_lx;
            cmd.dy = ctx->router->pad_ly;
        }
        (void)inq_sim_apply_cmd(&ctx->sim, &cmd, ctx->cfg->width, ctx->cfg->height);
    }
}

enum quickload_result { QL_OK = 0, QL_NONE, QL_FAILED, QL_CHANGED };

static enum quickload_result restore_world_from_save_file(
    struct interactive_ctx *ctx, const char *path,
    const struct inq_save_file_id *expected_existing)
{
    bool had_world = (ctx->world != NULL);
    struct inq_world_save disk_snap = {0};
    uint64_t io_start_ns = inq_monotonic_ns();
    enum inq_save_read_status read_status = inq_world_save_read_private_file_id_status(
        path, ctx->save_mode, expected_existing, &disk_snap, NULL);
    bool read_ok = (read_status == INQ_SAVE_READ_OK);
    bool restored = false;
    if (had_world && !ctx->eternal_enabled && ctx->save_mode != INQ_SAVE_MODE_ETERNAL) {
        restored = read_ok && inq_world_save_restore(ctx->world, &disk_snap,
                                                     ctx->cfg->width, ctx->cfg->height);
    } else if (ctx->gamedata_dir && read_ok &&
               inq_world_valid_level_name(disk_snap.level_name, sizeof disk_snap.level_name)) {
        struct inq_world *next_world = calloc(1u, sizeof *next_world);
        if (next_world &&
            inq_world_init_from_save_lang(next_world, ctx->gamedata_dir, &disk_snap,
                                          ctx->cfg->lang, ctx->cfg->width, ctx->cfg->height) &&
            sync_eternal_from_disk(ctx, next_world, path)) {
            if (ctx->world) {
                inq_world_destroy(ctx->world);
                free(ctx->world);
            }
            ctx->world = next_world;
            ctx->ui_screen = 0;
            ctx->manual_paused = false;
            ctx->scroll_offset = 0;
            restored = true;
        } else {
            if (next_world) inq_world_destroy(next_world);
            free(next_world);
        }
    }
    inq_world_save_free(&disk_snap);
    resync_clock_after_io(ctx, io_start_ns);
    if (read_status == INQ_SAVE_READ_CHANGED)
        return QL_CHANGED;
    if (read_status == INQ_SAVE_READ_MISSING)
        return QL_NONE;
    if (!restored)
        return QL_FAILED;
    sync_world_presentation(ctx);
    preupload_world_sprites(ctx);
    if (!had_world && ctx->audio) {
        inq_audio_reset_session(ctx->audio);
        ctx->prev_audio_reset_seq = ctx->world->audio_reset_seq;
        ctx->prev_audio_screen = 0;
        ctx->prev_audio_paused = false;
        ctx->prev_frontend_open = false;
    }
    ctx->ui_menu_index = 0;
    if (ctx->ui_screen >= 6 && ctx->ui_screen <= 11) {
        ctx->world->active_movie_quit_after = false;
        dismiss_world_overlay(ctx);
    }
    int32_t min_s = (ctx->ui_screen == 1 || ctx->ui_screen == 2 || ctx->ui_screen == 5)
        ? 0 : -120;
    int32_t max_s = world_panel_max_scroll(ctx);
    if (max_s < min_s) max_s = min_s;
    ctx->scroll_offset = clamp_i32_local(ctx->scroll_offset, min_s, max_s);
    int32_t detail_max = INT32_MAX;
    if (ctx->ui_screen == 2) {
        detail_max = inq_world_journal_detail_max_scroll(
            ctx->world, ctx->cfg->width, ctx->cfg->height, ctx->scroll_offset);
    }
    ctx->world->journal_detail_scroll =
        clamp_i32_local(ctx->world->journal_detail_scroll, 0, detail_max);
    ctx->stop_on_resume = false;
    ctx->reconcile_pad_on_resume = false;
    ctx->has_resume_move = false;
    ctx->router->last_tick = ctx->world->tick;
    reconcile_input_after_quickload(ctx);
    ctx->quicksave_flash++;
    return QL_OK;
}

static enum quickload_result perform_quickload(struct interactive_ctx *ctx)
{
    if (eternal_permadeath_locked(ctx)) {
        if (ctx->world) inq_world_push_log(ctx->world,
            "Iron Inquisitor fallen: permadeath locks quickload");
        return QL_FAILED;
    }
    if (tick_limit_reached(ctx))
        return QL_FAILED;
    if (ctx->save_file_path != NULL &&
        (ctx->world != NULL || ctx->gamedata_dir != NULL))
        return restore_world_from_save_file(ctx, ctx->save_file_path, NULL);
    if (ctx->has_quicksave && (!ctx->world || ctx->has_world_quicksave)) {
        if (ctx->world) {
            if (ctx->eternal_enabled || ctx->save_mode == INQ_SAVE_MODE_ETERNAL) {
                struct inq_world *next_world = calloc(1u, sizeof *next_world);
                bool ok = next_world && ctx->gamedata_dir &&
                    inq_world_init_from_save_lang(next_world, ctx->gamedata_dir,
                        &ctx->quicksave_world, ctx->cfg->lang,
                        ctx->cfg->width, ctx->cfg->height) &&
                    sync_eternal_after_world_load(ctx, next_world);
                if (!ok) {
                    if (next_world) inq_world_destroy(next_world);
                    free(next_world);
                    return QL_FAILED;
                }
                if (ctx->has_quicksave_eternal_vault && ctx->eternal_vault) {
                    *ctx->eternal_vault = *ctx->quicksave_eternal_vault;
                    ctx->eternal_vault_dirty = false;
                }
                inq_world_destroy(ctx->world);
                free(ctx->world);
                ctx->world = next_world;
            } else if (!inq_world_save_restore(ctx->world, &ctx->quicksave_world,
                                               ctx->cfg->width, ctx->cfg->height)) {
                return QL_FAILED;
            }
            if (ctx->ui_screen >= 6 && ctx->ui_screen <= 11) {
                ctx->world->active_movie_quit_after = false;
                dismiss_world_overlay(ctx);
            }
            if (ctx->ui_screen == ctx->quicksave_ui_screen) {
                int32_t min_s =
                    (ctx->ui_screen == 1 || ctx->ui_screen == 2 || ctx->ui_screen == 5)
                    ? 0 : -120;
                int32_t max_s = world_panel_max_scroll(ctx);
                if (max_s < min_s) max_s = min_s;
                ctx->scroll_offset = clamp_i32_local(ctx->quicksave_scroll, min_s, max_s);
                int32_t detail_max = INT32_MAX;
                if (ctx->ui_screen == 2) {
                    detail_max = inq_world_journal_detail_max_scroll(
                        ctx->world, ctx->cfg->width, ctx->cfg->height, ctx->scroll_offset);
                }
                ctx->world->journal_detail_scroll =
                    clamp_i32_local(ctx->world->journal_detail_scroll, 0, detail_max);
            } else {
                ctx->scroll_offset = 0;
                ctx->world->journal_detail_scroll = 0;
            }
        } else {
            ctx->scroll_offset = ctx->quicksave_scroll;
            ctx->sim = ctx->quicksave_sim;
        }
        ctx->ui_menu_index = ctx->quicksave_menu_index;
        sync_world_presentation(ctx);
        preupload_world_sprites(ctx);
        ctx->ui_menu_index = clamp_i32_local(ctx->ui_menu_index, 0,
                                            (ctx->world && ctx->ui_screen == 4) ? 4 : 3);
        ctx->stop_on_resume = false;
        ctx->reconcile_pad_on_resume = false;
        ctx->has_resume_move = false;
        ctx->router->last_tick = ctx->world ? ctx->world->tick : ctx->sim.tick;
        reconcile_input_after_quickload(ctx);
        ctx->quicksave_flash++;
        return QL_OK;
    }
    return QL_NONE;
}

static void toggle_inv_mode(struct inq_world *w, uint8_t target_mode)
{
    w->alchemy_slot_a = -1;
    if (target_mode == 1u && inq_world_smithing_skill(w) <= 0) {
        inq_world_push_log(w, "Repair skill too low");
        return;
    }
    if (target_mode == 2u && inq_world_identify_skill(w) <= 0) {
        inq_world_push_log(w, "Identification skill too low");
        return;
    }
    if (target_mode == 3u && inq_world_alchemy_skill(w) <= 0) {
        inq_world_push_log(w, "Alchemy skill too low");
        return;
    }
    w->inv_mode = (w->inv_mode == target_mode) ? 0u : target_mode;
}

static bool apply_world_ui_action(struct interactive_ctx *ctx, uint64_t at_time_ns);

static void scroll_world_text(struct interactive_ctx *ctx, int64_t delta)
{
    int32_t *offset;
    int32_t max_scroll;
    if (ctx->ui_screen == 10) {
        offset = &ctx->world->book_scroll;
        max_scroll = inq_world_book_max_scroll(ctx->world, ctx->cfg->width, ctx->cfg->height);
    } else {
        offset = &ctx->world->act_scroll;
        max_scroll = inq_world_act_banner_max_scroll(ctx->world, ctx->cfg->width,
                                                     ctx->cfg->height);
    }
    int64_t next = (int64_t)*offset + delta;
    if (next < 0) next = 0;
    else if (next > max_scroll) next = max_scroll;
    *offset = (int32_t)next;
}

static void clamp_ui_focus(struct interactive_ctx *ctx, bool scroll_to_focus)
{
    struct inq_world *w = ctx->world;
    if (!w) return;
    int32_t col = clamp_i32_local(ctx->ui_focus_col, 0, ctx->ui_screen == 5 ? 0 : 1);
    uint32_t vw = ctx->cfg->width, vh = ctx->cfg->height;
    size_t count;
    int32_t unit = 8;
    switch (ctx->ui_screen) {
    case 1: count = col == 0 ? w->inventory_count : INQ_EQUIP_COUNT; break;
    case 4: count = col == 0 ? 5u : inq_world_class_skill_count(w); break;
    case 5:
        if (w->spellbook_mode != 0u)
            count = inq_world_char_skill_count(w);
        else if (w->spellbook_tab >= 1u && w->spellbook_tab <= INQ_MAGIC_SCHOOL_COUNT)
            count = 10u;
        else
            count = inq_world_has_ssbook_layout(w) ? 0u : INQ_WORLD_CLASS_SPELLS;
        break;
    case 7:
        count = col == 0 ? inq_world_trade_stock_count(w) : w->inventory_count;
        unit = 1;
        break;
    case 9:
        count = col == 0 ? inq_world_container_item_count(w) : w->inventory_count;
        unit = 1;
        break;
    default: return;
    }

    ctx->ui_focus_col = col;
    int32_t row = clamp_i32_local(ctx->ui_focus_row, 0, count ? (int32_t)(count - 1u) : 0);
    ctx->ui_focus_row = row;
    if (!scroll_to_focus) {
        if (unit == 1) clamp_modal_list_scroll(ctx);
        else ctx->scroll_offset = clamp_i32_local(ctx->scroll_offset, 0,
                                                  world_panel_max_scroll(ctx));
        return;
    }
    if (ctx->ui_screen == 4 && col == 0)
        return;
    size_t vis_sz = inq_world_panel_visible_rows(w, vw, vh, ctx->ui_screen, col);
    int32_t visible = (vis_sz > (size_t)INT32_MAX) ? INT32_MAX : (int32_t)vis_sz;
    if (visible < 1) visible = 1;
    int32_t max_start = count > (size_t)visible ? (int32_t)(count - (size_t)visible) : 0;
    int32_t start = ctx->scroll_offset > 0 ? ctx->scroll_offset / unit : 0;
    if (unit == 8 && start > max_start) start = max_start;
    else if (unit == 1 && count > 0u && (size_t)start >= count) start = (int32_t)(count - 1u);
    if (row < start) start = row;
    if (row - start >= visible) start = row - visible + 1;
    if (unit == 8 && start > max_start) start = max_start;
    if (start < 0) start = 0;
    ctx->scroll_offset = start * unit;
    if (unit == 1) clamp_modal_list_scroll(ctx);
}

static void clamp_and_scroll_focus(struct interactive_ctx *ctx)
{
    clamp_ui_focus(ctx, true);
}

static bool selected_worldmap_target(struct interactive_ctx *ctx,
                                     struct inq_world_travel_target *target)
{
    struct inq_world_travel_target targets[256];
    size_t cap = sizeof targets / sizeof targets[0];
    size_t count = inq_world_list_travel_targets(ctx->world, targets, cap);
    if (count > cap) count = cap;
    size_t unlocked = 0u;
    for (size_t i = 0; i < count; ++i) {
        if (targets[i].unlocked) targets[unlocked++] = targets[i];
    }
    if (unlocked == 0u) {
        ctx->ui_focus_row = 0;
        return false;
    }
    int32_t n = (int32_t)unlocked;
    ctx->ui_focus_row = (ctx->ui_focus_row % n + n) % n;
    *target = targets[ctx->ui_focus_row];
    return true;
}

static void sync_worldmap_controller_cursor(struct interactive_ctx *ctx)
{
    if (!ctx->world || ctx->ui_screen != 3 || ctx->world->map_mode != 1u) return;
    struct inq_world_travel_target target;
    if (!selected_worldmap_target(ctx, &target)) return;
    int32_t x, y;
    if (inq_world_worldmap_pin_center(ctx->world, ctx->cfg->width, ctx->cfg->height,
                                      target.level_name, &x, &y)) {
        ctx->router->cursor_x = x;
        ctx->router->cursor_y = y;
    }
}

static void apply_inventory_item(struct interactive_ctx *ctx, size_t row)
{
    struct inq_world *w = ctx->world;
    if (row >= w->inventory_count) return;
    switch (w->inv_mode) {
    case 1: (void)inq_world_self_repair_inv(w, row); break;
    case 2: (void)inq_world_self_identify_inv(w, row); break;
    case 3:
        if (w->alchemy_slot_a >= 0 && (size_t)w->alchemy_slot_a < w->inventory_count) {
            (void)inq_world_alchemy_mix(w, (size_t)w->alchemy_slot_a, row);
            w->alchemy_slot_a = -1;
        } else if (inq_world_alchemy_is_potion(w, row)) {
            w->alchemy_slot_a = (int32_t)row;
        } else {
            w->alchemy_slot_a = -1;
            inq_world_push_log(w, "Select a potion");
        }
        break;
    default:
        (void)inq_world_use_or_equip_inv(w, row);
        (void)apply_world_ui_action(ctx, ctx->last_event_ns);
        break;
    }
}

static void take_trade_item(struct interactive_ctx *ctx, size_t row)
{
    struct inq_world *w = ctx->world;
    if (row >= inq_world_trade_stock_count(w)) return;
    if (w->trade_mode == 3u) {
        (void)inq_world_trade_steal(w, row);
        if (w->trade_npc_index < 0) dismiss_world_overlay(ctx);
    } else {
        (void)inq_world_trade_buy(w, row);
    }
}

static void apply_trade_inventory_item(struct inq_world *w, size_t row, uint8_t mode)
{
    if (row >= w->inventory_count) return;
    if (mode == 1u) (void)inq_world_trade_repair(w, row);
    else if (mode == 2u) (void)inq_world_trade_identify(w, row);
    else if (mode == 0u) (void)inq_world_trade_sell(w, row);
}

static void page_world_journal(struct interactive_ctx *ctx, int32_t direction)
{
    int32_t lines = inq_world_journal_detail_page_lines(
        ctx->world, ctx->cfg->width, ctx->cfg->height, ctx->scroll_offset);
    scroll_world_journal(ctx, (int64_t)direction * lines, (int64_t)direction * 8);
}

static void open_controller_worldmap(struct interactive_ctx *ctx)
{
    ctx->world->map_mode = 1u;
    ctx->ui_focus_row = 0;
    sync_worldmap_controller_cursor(ctx);
}

static void toggle_cutscene_pause(struct interactive_ctx *ctx, uint64_t at_time_ns)
{
    if (!ctx->video_player) {
        dismiss_world_overlay(ctx);
        return;
    }
    ctx->video_paused = !ctx->video_paused;
    inq_video_set_paused(ctx->video_player, ctx->video_paused);
    ctx->video_last_ns = at_time_ns;
    if (ctx->audio)
        inq_audio_set_paused(ctx->audio,
            ctx->video_paused || ctx->manual_paused || ctx->static_menu_mode);
}

static void confirm_dialogue_choice(struct interactive_ctx *ctx)
{
    struct inq_world *w = ctx->world;
    if (!w->dlg.active) {
        ctx->ui_screen = 0;
        return;
    }
    size_t idx = w->dlg.selected_choice >= 0 ? (size_t)w->dlg.selected_choice : 0u;
    size_t start, count;
    inq_world_dialogue_choice_window(w, ctx->cfg->width, ctx->cfg->height, &start, &count);
    if (idx >= start && idx - start < count) {
        (void)inq_world_dialogue_choose(w, idx, ctx->cfg->width, ctx->cfg->height);
        if (!w->dlg.active) ctx->ui_screen = 0;
    }
}

static void apply_controller_overlay_action(struct interactive_ctx *ctx)
{
    struct inq_world *w = ctx->world;
    clamp_and_scroll_focus(ctx);
    switch (ctx->ui_screen) {
    case 1: {
        size_t row = (size_t)ctx->ui_focus_row;
        if (ctx->ui_focus_col == 0 && row < w->inventory_count &&
            inq_world_item_is_readable(w, row)) {
            if (inq_world_open_book(w, row))
                (void)apply_world_ui_action(ctx, ctx->last_event_ns);
        } else {
            const bool enabled[] = { true, inq_world_smithing_skill(w) > 0,
                                     inq_world_identify_skill(w) > 0,
                                     inq_world_alchemy_skill(w) > 0 };
            uint8_t mode = w->inv_mode;
            do { mode = (uint8_t)((mode + 1u) % 4u); } while (!enabled[mode]);
            toggle_inv_mode(w, mode);
        }
        break;
    }
    case 2: page_world_journal(ctx, -1); break;
    case 3:
        if (w->map_mode == 0u) open_controller_worldmap(ctx);
        else {
            ctx->ui_focus_row++;
            sync_worldmap_controller_cursor(ctx);
        }
        break;
    case 4:
        ctx->ui_focus_col ^= 1;
        clamp_and_scroll_focus(ctx);
        break;
    case 5:
        if (w->spellbook_mode == 0u &&
            w->spellbook_tab >= 1u && w->spellbook_tab <= INQ_MAGIC_SCHOOL_COUNT)
            (void)inq_world_spend_magic_school(w, (enum inq_magic_school)(w->spellbook_tab - 1u));
        break;
    case 6: confirm_dialogue_choice(ctx); break;
    case 7: {
        const bool enabled[] = { true, inq_world_trade_can_repair(w),
                                 inq_world_trade_can_identify(w), inq_world_trade_can_steal(w) };
        do { w->trade_mode = (uint8_t)((w->trade_mode + 1u) % 4u); }
        while (!enabled[w->trade_mode]);
        clamp_and_scroll_focus(ctx);
        break;
    }
    case 8: toggle_cutscene_pause(ctx, ctx->last_event_ns); break;
    case 9:
        (void)inq_world_container_take_all(w);
        clamp_and_scroll_focus(ctx);
        break;
    case 10: scroll_world_text(ctx, inq_world_book_page_lines(w, ctx->cfg->width, ctx->cfg->height)); break;
    case 11: dismiss_world_overlay(ctx); break;
    default: break;
    }
}

enum ui_drag_kind {
    UI_DRAG_NONE = 0,
    UI_DRAG_INV_ITEM = 1,
    UI_DRAG_EQUIP_SLOT = 2,
    UI_DRAG_TRADE_BUY = 3,
    UI_DRAG_TRADE_SELL = 4,
    UI_DRAG_CONT_TAKE = 5,
    UI_DRAG_CONT_STORE = 6
};

static void spend_char_skill_button(struct inq_world *w, int32_t skill_btn)
{
    if (skill_btn >= INQ_SKILL_BTN_MAGIC_BASE)
        (void)inq_world_spend_magic_school(
            w, (enum inq_magic_school)(skill_btn - INQ_SKILL_BTN_MAGIC_BASE));
    else if (skill_btn >= 0)
        (void)inq_world_spend_class_skill(w, (size_t)skill_btn);
}

static bool activate_skillbook_utility(struct interactive_ctx *ctx, int32_t skill_id)
{
    uint8_t mode;
    switch (skill_id) {
    case 24: mode = 1u; break;
    case 32: mode = 2u; break;
    case 15: mode = 3u; break;
    default: return false;
    }

    inq_world_inv_mode_reset(ctx->world);
    toggle_inv_mode(ctx->world, mode);
    if (ctx->world->inv_mode == mode) {
        ctx->ui_screen = 1;
        reset_world_panel_scroll(ctx);
        reset_ui_focus(ctx);
    }
    return true;
}

static bool apply_live_world_cmd(struct interactive_ctx *ctx, const struct inq_input_cmd *cmd)
{
    int32_t cam_x = 0, cam_y = 0;
    inq_world_render_cam(ctx->world, &cam_x, &cam_y);
    return inq_world_apply_cmd_at_cam(ctx->world, cmd, ctx->cfg->width, ctx->cfg->height,
                                      cam_x, cam_y);
}

static void apply_ui_view_cmd(struct interactive_ctx *ctx, const struct inq_input_cmd *cmd)
{
    struct inq_world *w = ctx->world;
    switch (cmd->kind) {
    case INQ_CMD_WEAPON_SET_CYCLE:
        if (w && (ctx->ui_screen == 0 || ctx->ui_screen == 1)) {
            (void)inq_world_cycle_weapon_set(w);
            inq_pacer_mark_dirty(&ctx->pacer);
        }
        break;
    case INQ_CMD_QUICK_BELT:
        if (w && ctx->ui_screen == 0 && !w->dlg.active && !ctx->manual_paused) {
            (void)inq_world_quick_belt_use(w, cmd->param);
            (void)apply_world_ui_action(ctx, ctx->last_event_ns);
            inq_pacer_mark_dirty(&ctx->pacer);
        }
        break;
    case INQ_CMD_MENU_NAV: {
        int32_t step = (cmd->dy != 0) ? cmd->dy : cmd->dx;
        if (ctx->ui_screen == 8) break;
        if (ctx->world && (ctx->ui_screen == 10 || ctx->ui_screen == 11)) {
            int32_t page = ctx->ui_screen == 10
                ? inq_world_book_page_lines(w, ctx->cfg->width, ctx->cfg->height) : 6;
            scroll_world_text(ctx, cmd->dy + (int64_t)cmd->dx * page);
            break;
        }
        if (w && (ctx->ui_screen == 1 || ctx->ui_screen == 4 ||
                  ctx->ui_screen == 7 || ctx->ui_screen == 9)) {
            if (cmd->dx != 0) ctx->ui_focus_col ^= 1;
            ctx->ui_focus_row += cmd->dy;
            clamp_and_scroll_focus(ctx);
            break;
        }
        if (w && ctx->ui_screen == 3) {
            if (w->map_mode == 1u) {
                ctx->ui_focus_row += step;
                sync_worldmap_controller_cursor(ctx);
            }
            break;
        }
        if (w && ctx->ui_screen == 5) {
            if (cmd->dx != 0) {
                const int32_t schools = INQ_MAGIC_SCHOOL_COUNT;
                const int32_t tab_step = cmd->dx > 0 ? 1 : -1;
                w->spellbook_mode = 0u;
                if (inq_world_has_ssbook_layout(w)) {
                    if (w->spellbook_tab == 0u)
                        w->spellbook_tab = cmd->dx > 0 ? 1u : (uint8_t)schools;
                    else
                        w->spellbook_tab = (uint8_t)((w->spellbook_tab - 1 + schools +
                                                     tab_step) % schools + 1);
                } else {
                    const int32_t tabs = schools + 1;
                    w->spellbook_tab = (uint8_t)((w->spellbook_tab + tabs + tab_step) % tabs);
                }
                reset_world_panel_scroll(ctx);
            }
            ctx->ui_focus_row += cmd->dy;
            clamp_and_scroll_focus(ctx);
            break;
        }
        if (ctx->ui_screen == 6 && ctx->world) {
            if (!ctx->world->dlg.active) {
                ctx->ui_screen = 0;
            } else if (ctx->world->dlg.choice_count > 0u) {
                int32_t previous = ctx->world->dlg.selected_choice;
                int32_t n = (int32_t)ctx->world->dlg.choice_count;
                int32_t next = (int32_t)((((int64_t)previous + step) % n + n) % n);
                ctx->world->dlg.selected_choice = next;
                scroll_dialogue(ctx, 0);
                size_t win_start, win_count;
                inq_world_dialogue_choice_window(ctx->world, ctx->cfg->width, ctx->cfg->height,
                                                 &win_start, &win_count);
                if (!(win_count > 0u && (size_t)next >= win_start &&
                      (size_t)next < win_start + win_count))
                    ctx->world->dlg.selected_choice = previous;
            }
            break;
        }
        if (w && ctx->ui_screen == 2) {
            if (cmd->dx != 0) {
                w->journal_tab = (uint8_t)((w->journal_tab + (cmd->dx > 0 ? 1 : 2)) % 3);
                reset_world_panel_scroll(ctx);
            }
            if (cmd->dy != 0) scroll_world_journal(ctx, cmd->dy, (int64_t)cmd->dy * 8);
            break;
        }
        if (step != 0) {
            int32_t row_count = (ctx->world && ctx->ui_screen == 4) ? 5 : 4;
            int32_t next = (int32_t)((((int64_t)ctx->ui_menu_index + step) % row_count +
                                      row_count) % row_count);
            ctx->ui_menu_index = next;
        }
        break;
    }
    case INQ_CMD_MENU_CONFIRM: {
        if (ctx->ui_screen == 8 || ctx->ui_screen == 10 || ctx->ui_screen == 11) {
            dismiss_world_overlay(ctx);
            break;
        }
        if (w) {
            clamp_and_scroll_focus(ctx);
            size_t row = (size_t)ctx->ui_focus_row;
            switch (ctx->ui_screen) {
            case 1:
                if (ctx->ui_focus_col == 0) apply_inventory_item(ctx, row);
                else if (w->inv_mode == 1u)
                    (void)inq_world_self_repair_equip(w, (enum inq_equip_slot)row);
                else
                    (void)inq_world_unequip_slot(w, (enum inq_equip_slot)row);
                clamp_and_scroll_focus(ctx);
                return;
            case 2:
                page_world_journal(ctx, 1);
                return;
            case 3: {
                struct inq_world_travel_target target;
                if (w->map_mode == 0u) {
                    open_controller_worldmap(ctx);
                } else if (selected_worldmap_target(ctx, &target) &&
                           inq_world_travel_to_target(w, target.level_name,
                                                      ctx->cfg->width, ctx->cfg->height)) {
                    dismiss_world_overlay(ctx);
                    reset_world_panel_scroll(ctx);
                    poll_world_act_banner(ctx, ctx->last_event_ns);
                }
                return;
            }
            case 4:
                if (ctx->ui_focus_col == 0) (void)inq_world_spend_stat(w, (uint8_t)row);
                else spend_char_skill_button(w, inq_world_skill_btn_for_row(w, row));
                return;
            case 5:
                if (w->spellbook_mode != 0u) {
                    if (row < 254u) {
                        if (w->selected_skill_row == (uint8_t)(row + 1u) &&
                            activate_skillbook_utility(ctx, inq_world_skillbook_skill_id(w, row)))
                            return;
                        if (w->selected_skill_row != (uint8_t)(row + 1u))
                            w->spellbook_detail_scroll = 0;
                        w->selected_skill_row = (uint8_t)(row + 1u);
                    }
                } else if (w->spellbook_tab == 0u) {
                    if (inq_world_has_ssbook_layout(w)) {
                        w->spellbook_tab = 1u;
                        reset_world_panel_scroll(ctx);
                    } else {
                        inq_world_select_spell(w, (uint8_t)row);
                    }
                } else if (w->spellbook_tab <= INQ_MAGIC_SCHOOL_COUNT) {
                    enum inq_magic_school school = (enum inq_magic_school)(w->spellbook_tab - 1u);
                    uint32_t spell_id = inq_world_magic_school_spell_id(school, row);
                    inq_world_select_catalog_spell(w, spell_id);
                    w->spellbook_detail_scroll = 0;
                }
                return;
            case 7:
                if (ctx->ui_focus_col == 0) take_trade_item(ctx, row);
                else apply_trade_inventory_item(w, row, w->trade_mode);
                clamp_and_scroll_focus(ctx);
                return;
            case 9:
                if (ctx->ui_focus_col == 0 && row < inq_world_container_item_count(w))
                    (void)inq_world_container_take(w, row);
                else if (ctx->ui_focus_col == 1 && row < w->inventory_count)
                    (void)inq_world_container_store(w, row);
                clamp_and_scroll_focus(ctx);
                return;
            default: break;
            }
        }
        if (ctx->ui_screen == 6 && w) {
            confirm_dialogue_choice(ctx);
            break;
        }
        activate_menu_row(ctx, ctx->ui_menu_index);
        break;
    }
    case INQ_CMD_MENU_CANCEL:
        if (w && ctx->ui_screen == 3 && w->map_mode == 1u) {
            w->map_mode = 0u;
        } else if (ctx->ui_screen != 0) {
            dismiss_world_overlay(ctx);
            ctx->ui_menu_index = clamp_i32_local(ctx->ui_menu_index, 0, 3);
        } else if (ctx->static_menu_mode) {
            ctx->quit_requested = true;
        } else {
            ctx->manual_paused = false;
        }
        break;
    case INQ_CMD_MENU_ACTION: if (w) apply_controller_overlay_action(ctx); break;
    case INQ_CMD_HOTBAR_SLOT:
        if (cmd->source != INQ_INPUT_KBM) break;
        if (ctx->world && ctx->ui_screen == 7) {
            size_t visible = inq_world_trade_visible_rows(
                ctx->world, ctx->cfg->width, ctx->cfg->height);
            if (visible > 8u)
                visible = 8u;
            size_t start = inq_world_trade_buy_start(ctx->world, ctx->scroll_offset);
            if (cmd->param < visible) {
                if (ctx->world->trade_mode == 3u) {
                    (void)inq_world_trade_steal(ctx->world, start + cmd->param);
                    if (ctx->world->trade_npc_index < 0) ctx->ui_screen = 0;
                } else {
                    (void)inq_world_trade_buy(ctx->world, start + cmd->param);
                }
                clamp_modal_list_scroll(ctx);
            }
        } else if (ctx->world && ctx->ui_screen == 9) {
            size_t visible = inq_world_container_visible_rows(
                ctx->world, ctx->cfg->width, ctx->cfg->height);
            if (visible > 8u)
                visible = 8u;
            size_t start = inq_world_container_take_start(ctx->world, ctx->scroll_offset);
            if (cmd->param < visible) {
                (void)inq_world_container_take(ctx->world, start + cmd->param);
                clamp_modal_list_scroll(ctx);
            }
        } else if (ctx->ui_screen == 6 && ctx->world && ctx->world->dlg.active) {
            size_t win_start, win_count;
            inq_world_dialogue_choice_window(ctx->world, ctx->cfg->width, ctx->cfg->height,
                                             &win_start, &win_count);
            if (win_count > 0u && cmd->param >= win_start &&
                cmd->param < win_start + win_count) {
                (void)inq_world_dialogue_choose(ctx->world, cmd->param,
                                                ctx->cfg->width, ctx->cfg->height);
                if (!ctx->world->dlg.active) ctx->ui_screen = 0;
            }
        }
        break;
    case INQ_CMD_REPAIR:
        if (ctx->world && ctx->ui_screen == 7 && inq_world_trade_can_repair(ctx->world))
            ctx->world->trade_mode = (ctx->world->trade_mode == 1u) ? 0u : 1u;
        else if (ctx->world && ctx->ui_screen == 1)
            toggle_inv_mode(ctx->world, 1u);
        break;
    case INQ_CMD_IDENTIFY:
        if (ctx->world && ctx->ui_screen == 7 && inq_world_trade_can_identify(ctx->world))
            ctx->world->trade_mode = (ctx->world->trade_mode == 2u) ? 0u : 2u;
        else if (ctx->world && ctx->ui_screen == 1)
            toggle_inv_mode(ctx->world, 2u);
        break;
    case INQ_CMD_PARTY_ATTACK:
        if (ctx->world && ctx->ui_screen == 1)
            toggle_inv_mode(ctx->world, 3u);
        break;
    case INQ_CMD_STEALTH_TOGGLE:
        if (ctx->world && ctx->ui_screen == 0)
            (void)inq_world_toggle_stealth(ctx->world);
        break;
    case INQ_CMD_STEAL_TOGGLE:
        if (ctx->world && ctx->ui_screen == 7) {
            if (inq_world_trade_can_steal(ctx->world))
                ctx->world->trade_mode = (ctx->world->trade_mode == 3u) ? 0u : 3u;
            else
                inq_world_push_log(ctx->world, "Stealing skill too low");
        } else if (ctx->world && ctx->ui_screen == 0) {
            if (inq_world_stealing_skill(ctx->world) >= 1) {
                ctx->world->steal_mode = !ctx->world->steal_mode;
                inq_world_push_log(ctx->world, ctx->world->steal_mode
                                   ? "Pickpocket mode ON" : "Pickpocket mode OFF");
            } else {
                inq_world_push_log(ctx->world, "Stealing skill too low");
            }
        }
        break;
    case INQ_CMD_SCREEN_INVENTORY: toggle_screen(ctx, 1); break;
    case INQ_CMD_SCREEN_JOURNAL: toggle_screen(ctx, 2); break;
    case INQ_CMD_SCREEN_MAP: toggle_screen(ctx, 3); break;
    case INQ_CMD_SCREEN_CHARACTER: toggle_screen(ctx, 4); break;
    case INQ_CMD_SCREEN_SPELLS:
        if (ctx->world && ctx->ui_screen == 5 && ctx->world->spellbook_mode != 0u) {
            ctx->world->spellbook_mode = 0u;
            reset_world_panel_scroll(ctx);
        } else {
            toggle_screen(ctx, 5);
            if (ctx->ui_screen == 5 && ctx->world)
                ctx->world->spellbook_mode = 0u;
        }
        break;
    case INQ_CMD_SCREEN_SKILLS:
        if (ctx->world && ctx->ui_screen == 5 && ctx->world->spellbook_mode == 0u) {
            ctx->world->spellbook_mode = 1u;
            ctx->world->selected_skill_row = 0u;
            reset_world_panel_scroll(ctx);
        } else {
            toggle_screen(ctx, 5);
            if (ctx->ui_screen == 5 && ctx->world) {
                ctx->world->spellbook_mode = 1u;
                ctx->world->selected_skill_row = 0u;
            }
        }
        break;
    case INQ_CMD_SCREEN_NEXT_TAB:
        if (ctx->ui_screen == 8 || ctx->ui_screen == 11) break;
        reset_ui_focus(ctx);
        if (ctx->ui_screen >= 6 && ctx->ui_screen <= 10)
            dismiss_world_overlay(ctx);
        if (ctx->world && ctx->ui_screen == 3)
            ctx->world->map_mode = 0u;
        if (ctx->world && ctx->ui_screen == 1)
            inq_world_inv_mode_reset(ctx->world);
        ctx->ui_screen = (ctx->ui_screen >= 1 && ctx->ui_screen < 5) ? (ctx->ui_screen + 1) : 1;
        if (ctx->world) reset_world_panel_scroll(ctx);
        break;
    case INQ_CMD_SCREEN_PREV_TAB:
        if (ctx->ui_screen == 8 || ctx->ui_screen == 11) break;
        reset_ui_focus(ctx);
        if (ctx->ui_screen >= 6 && ctx->ui_screen <= 10)
            dismiss_world_overlay(ctx);
        if (ctx->world && ctx->ui_screen == 3)
            ctx->world->map_mode = 0u;
        if (ctx->world && ctx->ui_screen == 1)
            inq_world_inv_mode_reset(ctx->world);
        ctx->ui_screen = (ctx->ui_screen > 1 && ctx->ui_screen <= 5) ? (ctx->ui_screen - 1) : 5;
        if (ctx->world) reset_world_panel_scroll(ctx);
        break;
    case INQ_CMD_SCROLL: {
        if (ctx->ui_screen == 8) break;
        int64_t d = (cmd->dy != 0) ? (int64_t)cmd->dy : (int64_t)cmd->dx;
        if (ctx->world && (ctx->ui_screen == 10 || ctx->ui_screen == 11)) {
            scroll_world_text(ctx, d);
            break;
        }
        if (ctx->ui_screen == 6 && ctx->world && ctx->world->dlg.active) {
            scroll_dialogue(ctx, d);
            break;
        }
        if (ctx->world && ctx->ui_screen == 2) {
            d = -d;
            scroll_world_journal(ctx, d, d * INT64_C(8));
            break;
        }
        if (ctx->world && ctx->ui_screen == 5 &&
            (inq_world_has_ssbook_layout(ctx->world) || ctx->world->spellbook_mode != 0u) &&
            cmd->x >= (int32_t)(ctx->cfg->width / 2u)) {
            int32_t max_d = inq_world_spellbook_detail_max_scroll(
                ctx->world, ctx->cfg->width, ctx->cfg->height);
            int32_t cur = clamp_i32_local(ctx->world->spellbook_detail_scroll, 0, max_d);
            int64_t next = (int64_t)cur + d;
            ctx->world->spellbook_detail_scroll = next < 0 ? 0 : (next > max_d ? max_d : (int32_t)next);
            break;
        }
        bool modal_list = (ctx->ui_screen == 7 || ctx->ui_screen == 9);
        if (ctx->world && (ctx->ui_screen == 1 || ctx->ui_screen == 4 ||
            ctx->ui_screen == 5 || ctx->ui_screen == 7 || ctx->ui_screen == 9 ||
            ctx->ui_screen == 10 || ctx->ui_screen == 11)) d = -d;
        int64_t next = (int64_t)ctx->scroll_offset + d * (modal_list ? 1 : 8);
        int32_t min_scroll = modal_list || (ctx->world &&
            (ctx->ui_screen == 1 || ctx->ui_screen == 2 ||
             ctx->ui_screen == 4 || ctx->ui_screen == 5)) ? 0 : -120;
        int32_t max_scroll = world_panel_max_scroll(ctx);
        if (next < min_scroll) next = min_scroll;
        else if (next > max_scroll) next = max_scroll;
        ctx->scroll_offset = (int32_t)next;
        break;
    }
    case INQ_CMD_DRAG_BEGIN: {
        if (w && ctx->ui_screen == 0 && !w->dlg.active &&
            !ctx->manual_paused && !ctx->static_menu_mode) {
            struct inq_input_cmd mcmd = *cmd;
            mcmd.kind = (cmd->param & 2u) != 0u ? INQ_CMD_PRIMARY_ACTION : INQ_CMD_MOVE_TO;
            (void)apply_live_world_cmd(ctx, &mcmd);
            break;
        }
        clear_ui_drag(ctx);
        ctx->drag_active = true;
        ctx->drag_x = cmd->x;
        ctx->drag_y = cmd->y;
        if (!w) break;

        uint32_t vw = ctx->cfg->width;
        uint32_t vh = ctx->cfg->height;
        int32_t scroll = ctx->scroll_offset;
        int32_t row = -1;
        const char *label = NULL;
        if (ctx->ui_screen == 1) {
            row = inq_world_inv_row_at(w, vw, vh, scroll, cmd->x, cmd->y);
            if (row >= 0 && (size_t)row < w->inventory_count) {
                ctx->drag_kind = UI_DRAG_INV_ITEM;
            } else {
                int32_t slot = inq_world_equip_slot_at(w, vw, vh, scroll, cmd->x, cmd->y);
                if (slot >= 0 && slot < INQ_EQUIP_COUNT && w->equip[slot][0]) {
                    ctx->drag_kind = UI_DRAG_EQUIP_SLOT;
                    ctx->drag_index = slot;
                    label = w->equip[slot];
                }
            }
        } else if (ctx->ui_screen == 7) {
            int32_t buy_idx = inq_world_trade_buy_row_at(w, vw, vh, scroll, cmd->x, cmd->y);
            if (buy_idx >= 0) {
                ctx->drag_kind = UI_DRAG_TRADE_BUY;
                ctx->drag_index = buy_idx;
                const struct inq_item_def *def =
                    inq_world_trade_stock_item(w, (size_t)buy_idx, NULL);
                if (def)
                    label = (def->vis_name && def->vis_name[0]) ? def->vis_name : def->name;
            } else {
                row = inq_world_trade_sell_row_at(w, vw, vh, scroll, cmd->x, cmd->y);
                if (row >= 0 && (size_t)row < w->inventory_count)
                    ctx->drag_kind = UI_DRAG_TRADE_SELL;
            }
        } else if (ctx->ui_screen == 9) {
            int32_t take_idx = inq_world_container_take_row_at(w, vw, vh, scroll, cmd->x, cmd->y);
            if (take_idx >= 0) {
                ctx->drag_kind = UI_DRAG_CONT_TAKE;
                ctx->drag_index = take_idx;
                struct inq_world_container_row crows[INQ_WORLD_CONTAINER_MAX_ROWS];
                size_t cc = inq_world_container_list(w, crows, INQ_WORLD_CONTAINER_MAX_ROWS);
                if ((size_t)take_idx < cc) {
                    (void)snprintf(ctx->drag_label, sizeof ctx->drag_label, "%.47s",
                                   crows[take_idx].vis_name[0]
                                       ? crows[take_idx].vis_name
                                       : crows[take_idx].item_id);
                }
            } else {
                row = inq_world_container_store_row_at(w, vw, vh, scroll, cmd->x, cmd->y);
                if (row >= 0 && (size_t)row < w->inventory_count)
                    ctx->drag_kind = UI_DRAG_CONT_STORE;
            }
        }
        if (ctx->drag_kind == UI_DRAG_INV_ITEM || ctx->drag_kind == UI_DRAG_TRADE_SELL ||
            ctx->drag_kind == UI_DRAG_CONT_STORE) {
            ctx->drag_index = row;
            label = w->inventory[row].vis_name[0] ? w->inventory[row].vis_name
                                                  : w->inventory[row].item_id;
        }
        if (label)
            (void)snprintf(ctx->drag_label, sizeof ctx->drag_label, "%.47s", label);
        break;
    }
    case INQ_CMD_DRAG_MOVE:
        if (w && ctx->ui_screen == 0 && !w->dlg.active &&
            !ctx->manual_paused && !ctx->static_menu_mode) {
            if ((cmd->param & 2u) != 0u)
                break;
            uint64_t drag_tick = w->tick;
            if (ctx->drag_replan_valid && ctx->drag_replan_tick == drag_tick &&
                llabs((int64_t)cmd->x - ctx->drag_replan_x) < 6 &&
                llabs((int64_t)cmd->y - ctx->drag_replan_y) < 6)
                break;
            ctx->drag_replan_valid = true;
            ctx->drag_replan_tick = drag_tick;
            ctx->drag_replan_x = cmd->x;
            ctx->drag_replan_y = cmd->y;
            struct inq_input_cmd mcmd = *cmd;
            mcmd.kind = INQ_CMD_MOVE_TO;
            (void)apply_live_world_cmd(ctx, &mcmd);
            break;
        }
        ctx->drag_active = true;
        ctx->drag_x = cmd->x;
        ctx->drag_y = cmd->y;
        break;
    case INQ_CMD_DRAG_END: {
        if (w && ctx->ui_screen == 0 && !w->dlg.active &&
            !ctx->manual_paused && !ctx->static_menu_mode &&
            ((cmd->param & 2u) != 0u || !ctx->drag_active)) {
            if ((cmd->param & 2u) == 0u) {
                struct inq_input_cmd mcmd = *cmd;
                mcmd.kind = INQ_CMD_MOVE_TO;
                (void)apply_live_world_cmd(ctx, &mcmd);
            }
            break;
        }
        int32_t drag_index = ctx->drag_index;
        if (w && ctx->drag_active && ctx->drag_kind != UI_DRAG_NONE && drag_index >= 0) {
            uint32_t vw = ctx->cfg->width;
            uint32_t vh = ctx->cfg->height;
            size_t row = (size_t)drag_index;
            if (ctx->ui_screen == 1) {
                int32_t btn = inq_world_inv_action_btn_at(w, vw, vh, cmd->x, cmd->y);
                if (ctx->drag_kind == UI_DRAG_INV_ITEM && row < w->inventory_count) {
                    int32_t belt = inq_hud_qol_visible(w) ?
                        inq_hud_qol_hit_quick_belt(vw, vh, cmd->x, cmd->y) : -1;
                    if (belt >= 0) {
                        (void)inq_world_quick_belt_assign(w, (size_t)belt, row);
                        inq_pacer_mark_dirty(&ctx->pacer);
                    } else if (btn == INQ_INV_BTN_REPAIR) {
                        (void)inq_world_self_repair_inv(w, row);
                    } else if (btn == INQ_INV_BTN_IDENTIFY) {
                        (void)inq_world_self_identify_inv(w, row);
                    } else if (btn == INQ_INV_BTN_ALCHEMY) {
                        if (inq_world_alchemy_skill(w) <= 0) {
                            inq_world_push_log(w, "Alchemy skill too low");
                        } else {
                            w->inv_mode = 3u;
                            apply_inventory_item(ctx, row);
                        }
                    } else {
                        int32_t target_row = inq_world_inv_row_at(
                            w, vw, vh, ctx->scroll_offset, cmd->x, cmd->y);
                        int32_t cell = inq_world_inv_cell_at(w, vw, vh, cmd->x, cmd->y);
                        if (target_row >= 0 && (size_t)target_row < w->inventory_count &&
                            target_row != drag_index && w->inv_mode == 3u &&
                            inq_world_alchemy_is_potion(w, row) &&
                            inq_world_alchemy_is_potion(w, (size_t)target_row)) {
                            (void)inq_world_alchemy_mix(w, row, (size_t)target_row);
                        } else if (cell >= 0) {
                            (void)inq_world_move_inventory_cell(w, row, cell);
                            inq_pacer_mark_dirty(&ctx->pacer);
                        } else if (target_row >= 0 && (size_t)target_row < w->inventory_count) {
                            (void)inq_world_swap_inventory(w, row, (size_t)target_row);
                        } else if (inq_world_inv_drop_zone_at(w, vw, vh, cmd->x, cmd->y) == 2) {
                            int32_t drop_slot = inq_world_equip_slot_at(
                                w, vw, vh, ctx->scroll_offset, cmd->x, cmd->y);
                            if (drop_slot >= 0 && drop_slot < INQ_EQUIP_COUNT)
                                (void)inq_world_equip_inv_to_slot(w, row,
                                    (enum inq_equip_slot)drop_slot);
                            else
                                (void)inq_world_use_or_equip_inv(w, row);
                            (void)apply_world_ui_action(ctx, ctx->last_event_ns);
                        }
                    }
                } else if (ctx->drag_kind == UI_DRAG_EQUIP_SLOT && drag_index < INQ_EQUIP_COUNT) {
                    enum inq_equip_slot slot = (enum inq_equip_slot)drag_index;
                    if (btn == INQ_INV_BTN_REPAIR) {
                        (void)inq_world_self_repair_equip(w, slot);
                    } else if (inq_world_inv_drop_zone_at(w, vw, vh, cmd->x, cmd->y) == 1 ||
                               inq_world_inv_row_at(w, vw, vh, ctx->scroll_offset,
                                                    cmd->x, cmd->y) >= 0) {
                        (void)inq_world_unequip_slot(w, slot);
                    }
                }
                clamp_ui_focus(ctx, false);
            } else if (ctx->ui_screen == 7) {
                int32_t col = inq_world_modal_column_at(w, vw, vh, cmd->x, cmd->y);
                if (ctx->drag_kind == UI_DRAG_TRADE_BUY && col == 2) {
                    take_trade_item(ctx, row);
                } else if (ctx->drag_kind == UI_DRAG_TRADE_SELL && row < w->inventory_count) {
                    if (col == 1) {
                        apply_trade_inventory_item(w, row, w->trade_mode);
                    } else {
                        int32_t btn = inq_world_trade_action_btn_at(w, vw, vh, cmd->x, cmd->y);
                        if (btn == INQ_TRADE_BTN_REPAIR)
                            (void)inq_world_trade_repair(w, row);
                        else if (btn == INQ_TRADE_BTN_IDENTIFY)
                            (void)inq_world_trade_identify(w, row);
                    }
                }
                clamp_ui_focus(ctx, false);
            } else if (ctx->ui_screen == 9) {
                int32_t col = inq_world_modal_column_at(w, vw, vh, cmd->x, cmd->y);
                if (ctx->drag_kind == UI_DRAG_CONT_TAKE && col == 2 &&
                    row < inq_world_container_item_count(w)) {
                    (void)inq_world_container_take(w, row);
                } else if (ctx->drag_kind == UI_DRAG_CONT_STORE && col == 1 &&
                           row < w->inventory_count) {
                    (void)inq_world_container_store(w, row);
                }
                clamp_ui_focus(ctx, false);
            }
        }
        clear_ui_drag(ctx);
        ctx->drag_x = cmd->x;
        ctx->drag_y = cmd->y;
        break;
    }
    case INQ_CMD_QUICKSAVE:
        (void)perform_quicksave(ctx, true, NULL, NULL, 0u, NULL, NULL);
        break;
    case INQ_CMD_QUICKLOAD: {
        enum quickload_result ql = perform_quickload(ctx);
        if (ql != QL_OK && ctx->world != NULL) {
            inq_world_push_log(ctx->world,
                               ql == QL_NONE ? "No quicksave available" : "Quickload failed");
        }
        break;
    }
    case INQ_CMD_PRIMARY_ACTION:
        if (ctx->world && (cmd->param & 1u) && (ctx->ui_screen == 12 || ctx->ui_screen == 13)) {
            bool close = false, dirty = false;
            if (ctx->ui_screen == 12 && ctx->eternal && ctx->eternal_vault) {
                struct hub_snapshot *snapshot = hub_snapshot_create(ctx);
                if (!snapshot) break;
                (void)inq_eternal_hub_click(&ctx->eternal_hub_ui, ctx->world, ctx->eternal,
                    ctx->eternal_vault, &ctx->eternal_rt, ctx->cfg->width, ctx->cfg->height,
                    cmd->x, cmd->y, &close, &dirty);
                hub_snapshot_finish(ctx, snapshot, dirty);
            } else if (ctx->ui_screen == 13)
                (void)inq_bestiary_respec_click(&ctx->eternal_hub_ui, ctx->world, ctx->eternal,
                    ctx->cfg->width, ctx->cfg->height, cmd->x, cmd->y, &close);
            if (close) ctx->ui_screen = 0;
            break;
        }
        if (ctx->world && ctx->ui_screen == 1 && (cmd->param & 1u) &&
            (ctx->world->floating_combat_text_enabled || ctx->world->combat_feedback_enabled ||
             ctx->world->loot_labels_toggle || ctx->world->corner_minimap_open ||
             ctx->world->radial_wheel_open) &&
            inq_hud_qol_hit_inv_sort(ctx->cfg->width, ctx->cfg->height, cmd->x, cmd->y)) {
            (void)inq_world_sort_inventory(ctx->world);
            break;
        }
        if (is_ui_overlay_open(ctx) && (cmd->param & 1u) != 0u) {
            if (ctx->world && ctx->ui_screen == 8) {
                dismiss_world_overlay(ctx);
                break;
            }
            if (ctx->world && ctx->ui_screen == 10) {
                int32_t btn = inq_world_book_btn_at(
                    ctx->world, ctx->cfg->width, ctx->cfg->height, cmd->x, cmd->y);
                if (btn == INQ_BOOK_BTN_PREV || btn == INQ_BOOK_BTN_NEXT) {
                    int64_t lines = inq_world_book_page_lines(
                        ctx->world, ctx->cfg->width, ctx->cfg->height);
                    scroll_world_text(ctx, btn == INQ_BOOK_BTN_PREV ? -lines : lines);
                } else if (btn == INQ_BOOK_BTN_CLOSE) {
                    dismiss_world_overlay(ctx);
                }
                break;
            }
            if (ctx->world && ctx->ui_screen == 11) {
                if (inq_world_act_banner_ok_at(
                        ctx->world, ctx->cfg->width, ctx->cfg->height, cmd->x, cmd->y))
                    dismiss_world_overlay(ctx);
                break;
            }
            if (ctx->world && ctx->ui_screen == 7) {
                int32_t btn = inq_world_trade_action_btn_at(
                    ctx->world, ctx->cfg->width, ctx->cfg->height, cmd->x, cmd->y);
                if (btn == INQ_TRADE_BTN_REPAIR) {
                    if (inq_world_trade_can_repair(ctx->world))
                        ctx->world->trade_mode = (ctx->world->trade_mode == 1u) ? 0u : 1u;
                    break;
                }
                if (btn == INQ_TRADE_BTN_IDENTIFY) {
                    if (inq_world_trade_can_identify(ctx->world))
                        ctx->world->trade_mode = (ctx->world->trade_mode == 2u) ? 0u : 2u;
                    break;
                }
                if (btn == INQ_TRADE_BTN_STEAL) {
                    if (inq_world_trade_can_steal(ctx->world))
                        ctx->world->trade_mode = (ctx->world->trade_mode == 3u) ? 0u : 3u;
                    else
                        inq_world_push_log(ctx->world, "Stealing skill too low");
                    break;
                }
                if (btn == INQ_TRADE_BTN_EXIT) {
                    dismiss_world_overlay(ctx);
                    break;
                }
                int32_t buy_idx = inq_world_trade_buy_row_at(
                    ctx->world, ctx->cfg->width, ctx->cfg->height,
                    ctx->scroll_offset, cmd->x, cmd->y);
                if (buy_idx >= 0) {
                    if (ctx->world->trade_mode == 3u) {
                        (void)inq_world_trade_steal(ctx->world, (size_t)buy_idx);
                        if (ctx->world->trade_npc_index < 0) ctx->ui_screen = 0;
                    } else {
                        (void)inq_world_trade_buy(ctx->world, (size_t)buy_idx);
                    }
                    clamp_modal_list_scroll(ctx);
                    break;
                }
                int32_t sell_idx = inq_world_trade_sell_row_at(
                    ctx->world, ctx->cfg->width, ctx->cfg->height,
                    ctx->scroll_offset, cmd->x, cmd->y);
                if (sell_idx >= 0) {
                    if (ctx->world->trade_mode == 1u)
                        (void)inq_world_trade_repair(ctx->world, (size_t)sell_idx);
                    else if (ctx->world->trade_mode == 2u)
                        (void)inq_world_trade_identify(ctx->world, (size_t)sell_idx);
                    else if (ctx->world->trade_mode == 0u) {
                        (void)inq_world_trade_sell(ctx->world, (size_t)sell_idx);
                        clamp_modal_list_scroll(ctx);
                    }
                }
                break;
            }
            if (ctx->world && ctx->ui_screen == 9) {
                int32_t btn = inq_world_container_action_btn_at(
                    ctx->world, ctx->cfg->width, ctx->cfg->height, cmd->x, cmd->y);
                if (btn == INQ_CONTAINER_BTN_TAKE_ALL) {
                    (void)inq_world_container_take_all(ctx->world);
                    clamp_modal_list_scroll(ctx);
                    break;
                }
                if (btn == INQ_CONTAINER_BTN_CLOSE) {
                    dismiss_world_overlay(ctx);
                    break;
                }
                int32_t take_idx = inq_world_container_take_row_at(
                    ctx->world, ctx->cfg->width, ctx->cfg->height,
                    ctx->scroll_offset, cmd->x, cmd->y);
                if (take_idx >= 0) {
                    (void)inq_world_container_take(ctx->world, (size_t)take_idx);
                    clamp_modal_list_scroll(ctx);
                    break;
                }
                int32_t store_idx = inq_world_container_store_row_at(
                    ctx->world, ctx->cfg->width, ctx->cfg->height,
                    ctx->scroll_offset, cmd->x, cmd->y);
                if (store_idx >= 0) {
                    (void)inq_world_container_store(ctx->world, (size_t)store_idx);
                    clamp_modal_list_scroll(ctx);
                }
                break;
            }
            if (ctx->ui_screen == 6 && ctx->world) {
                if (!ctx->world->dlg.active) {
                    ctx->ui_screen = 0;
                    break;
                }
                int32_t c = inq_world_dialogue_choice_at(ctx->world, ctx->cfg->width,
                                                         ctx->cfg->height, cmd->x, cmd->y);
                if (c >= 0) {
                    (void)inq_world_dialogue_choose(ctx->world, (size_t)c,
                                                    ctx->cfg->width, ctx->cfg->height);
                    if (!ctx->world->dlg.active) ctx->ui_screen = 0;
                } else if (c == -2) {
                    scroll_dialogue(ctx, 1);
                } else if (c == -3) {
                    scroll_dialogue(ctx, -1);
                } else if (c == -4 || c == -5) {
                    size_t win_start, win_count;
                    inq_world_dialogue_choice_window(ctx->world, ctx->cfg->width, ctx->cfg->height,
                                                     &win_start, &win_count);
                    if (c == -4 && win_start > 0u) {
                        ctx->world->dlg.selected_choice = (int32_t)(win_start - 1u);
                        ctx->world->dlg.scroll_offset = 0;
                    } else if (c == -5 && win_start + win_count < ctx->world->dlg.choice_count) {
                        ctx->world->dlg.selected_choice = (int32_t)(win_start + win_count);
                        ctx->world->dlg.scroll_offset = 0;
                    }
                }
                break;
            }
            if (ctx->world && ctx->ui_screen >= 1 && ctx->ui_screen <= 5) {
                if (ctx->ui_screen == 1) {
                    int32_t ws = inq_world_inv_weapon_set_at(
                        w, ctx->cfg->width, ctx->cfg->height, cmd->x, cmd->y);
                    if (ws >= 0) {
                        (void)inq_world_set_weapon_set(w, (uint8_t)ws);
                        inq_pacer_mark_dirty(&ctx->pacer);
                        break;
                    }
                    int32_t inv_btn = inq_world_inv_action_btn_at(
                        ctx->world, ctx->cfg->width, ctx->cfg->height, cmd->x, cmd->y);
                    if (inv_btn == INQ_INV_BTN_REPAIR) {
                        toggle_inv_mode(ctx->world, 1u);
                        break;
                    }
                    if (inv_btn == INQ_INV_BTN_IDENTIFY) {
                        toggle_inv_mode(ctx->world, 2u);
                        break;
                    }
                    if (inv_btn == INQ_INV_BTN_ALCHEMY) {
                        toggle_inv_mode(ctx->world, 3u);
                        break;
                    }
                    int32_t inv_row = inq_world_inv_row_at(
                        ctx->world, ctx->cfg->width, ctx->cfg->height,
                        ctx->scroll_offset, cmd->x, cmd->y);
                    if (inv_row >= 0) {
                        if (ctx->world->inv_mode == 1u) {
                            (void)inq_world_self_repair_inv(ctx->world, (size_t)inv_row);
                        } else if (ctx->world->inv_mode == 2u) {
                            (void)inq_world_self_identify_inv(ctx->world, (size_t)inv_row);
                        } else if (ctx->world->inv_mode == 3u) {
                            if (ctx->world->alchemy_slot_a < 0 ||
                                (size_t)ctx->world->alchemy_slot_a >= ctx->world->inventory_count) {
                                ctx->world->alchemy_slot_a = -1;
                                if (inq_world_alchemy_is_potion(ctx->world, (size_t)inv_row))
                                    ctx->world->alchemy_slot_a = inv_row;
                                else
                                    inq_world_push_log(ctx->world, "Select a potion");
                            } else {
                                (void)inq_world_alchemy_mix(ctx->world,
                                    (size_t)ctx->world->alchemy_slot_a, (size_t)inv_row);
                                ctx->world->alchemy_slot_a = -1;
                            }
                        } else {
                            (void)inq_world_use_or_equip_inv(ctx->world, (size_t)inv_row);
                            (void)apply_world_ui_action(ctx, ctx->last_event_ns);
                        }
                        break;
                    }
                    int32_t eq_slot = inq_world_equip_slot_at(
                        ctx->world, ctx->cfg->width, ctx->cfg->height,
                        ctx->scroll_offset, cmd->x, cmd->y);
                    if (eq_slot >= 0) {
                        if (ctx->world->inv_mode == 1u)
                            (void)inq_world_self_repair_equip(ctx->world, (enum inq_equip_slot)eq_slot);
                        else if (ctx->world->inv_mode == 0u)
                            (void)inq_world_unequip_slot(ctx->world, (enum inq_equip_slot)eq_slot);
                        break;
                    }
                }
                if (ctx->ui_screen == 2) {
                    int32_t jb = inq_world_journal_btn_at(ctx->world, ctx->cfg->width,
                                                          ctx->cfg->height, cmd->x, cmd->y);
                    if (jb >= 0 && jb <= 2) {
                        ctx->world->journal_tab = (uint8_t)jb;
                        reset_world_panel_scroll(ctx);
                        break;
                    }
                    if (jb == 3) {
                        int32_t pl = inq_world_journal_detail_page_lines(
                            ctx->world, ctx->cfg->width, ctx->cfg->height, ctx->scroll_offset);
                        scroll_world_journal(ctx, -(int64_t)pl, -INT64_C(8));
                        break;
                    }
                    if (jb == 4) {
                        int32_t pl = inq_world_journal_detail_page_lines(
                            ctx->world, ctx->cfg->width, ctx->cfg->height, ctx->scroll_offset);
                        scroll_world_journal(ctx, (int64_t)pl, INT64_C(8));
                        break;
                    }
                }
                if (ctx->ui_screen == 3) {
                    int32_t btn = inq_world_map_btn_at(
                        ctx->world, ctx->cfg->width, ctx->cfg->height, cmd->x, cmd->y);
                    if (ctx->world->map_mode == 1u) {
                        if (btn == INQ_MAP_BTN_BACK) {
                            ctx->world->map_mode = 0u;
                            break;
                        }
                        char level[sizeof ctx->world->level_name];
                        if (inq_world_worldmap_target_at(ctx->world, ctx->cfg->width,
                                                         ctx->cfg->height, cmd->x, cmd->y,
                                                         level, sizeof level) &&
                            inq_world_travel_to_target(ctx->world, level, ctx->cfg->width,
                                                       ctx->cfg->height)) {
                            ctx->world->map_mode = 0u;
                            ctx->ui_screen = 0;
                            reset_world_panel_scroll(ctx);
                            poll_world_act_banner(ctx, ctx->last_event_ns);
                        }
                        break;
                    }
                    if (btn == INQ_MAP_BTN_BACK) {
                        ctx->ui_screen = 0;
                        reset_world_panel_scroll(ctx);
                        break;
                    }
                    break;
                }
                if (ctx->ui_screen == 4) {
                    int32_t stat_btn = inq_world_stat_btn_at(
                        ctx->world, ctx->cfg->width, ctx->cfg->height, cmd->x, cmd->y);
                    if (stat_btn >= 0) {
                        (void)inq_world_spend_stat(ctx->world, (uint8_t)stat_btn);
                        break;
                    }
                    int32_t skill_btn = inq_world_skill_btn_at(
                        ctx->world, ctx->cfg->width, ctx->cfg->height, ctx->scroll_offset, cmd->x, cmd->y);
                    if (skill_btn >= 0) {
                        spend_char_skill_button(ctx->world, skill_btn);
                        break;
                    }
                }
                if (ctx->ui_screen == 5) {
                    int32_t sbt = inq_world_spellbook_tab_at(
                        ctx->world, ctx->cfg->width, ctx->cfg->height, cmd->x, cmd->y);
                    if (sbt == INQ_SPELLBOOK_TAB_SKILLS) {
                        ctx->world->spellbook_mode = ctx->world->spellbook_mode ? 0u : 1u;
                        ctx->world->selected_skill_row = 0u;
                        reset_world_panel_scroll(ctx);
                        break;
                    }
                    if (sbt == INQ_SPELLBOOK_PAGE_UP || sbt == INQ_SPELLBOOK_PAGE_DN) {
                        size_t vis = inq_world_panel_visible_rows(
                            ctx->world, ctx->cfg->width, ctx->cfg->height, 5, 0);
                        /* The spellbook uses 8 scroll units per row. */
                        int32_t page_step = (vis > 0u && vis <= (size_t)(INT32_MAX / 8))
                            ? (int32_t)(vis * 8u) : 8;
                        size_t total = ctx->world->spellbook_mode != 0u
                            ? inq_world_char_skill_count(ctx->world)
                            : (ctx->world->spellbook_tab >= 1u &&
                               ctx->world->spellbook_tab <= INQ_MAGIC_SCHOOL_COUNT ? 10u : 0u);
                        size_t max_start = total > vis ? total - vis : 0u;
                        int32_t max_scroll = max_start <= (size_t)(INT32_MAX / 8)
                            ? (int32_t)(max_start * 8u) : INT32_MAX;
                        int32_t scroll = clamp_i32_local(ctx->scroll_offset, 0, max_scroll);
                        if (sbt == INQ_SPELLBOOK_PAGE_UP)
                            ctx->scroll_offset = scroll >= page_step ? scroll - page_step : 0;
                        else
                            ctx->scroll_offset = page_step <= max_scroll - scroll
                                ? scroll + page_step : max_scroll;
                        break;
                    }
                    if (sbt == INQ_SPELLBOOK_DETAIL_UP || sbt == INQ_SPELLBOOK_DETAIL_DN) {
                        int32_t max_d = inq_world_spellbook_detail_max_scroll(
                            ctx->world, ctx->cfg->width, ctx->cfg->height);
                        int32_t page_d = inq_world_spellbook_detail_page_lines(
                            ctx->world, ctx->cfg->width, ctx->cfg->height);
                        int32_t step = page_d > 1 ? page_d - 1 : 1;
                        int32_t cur = clamp_i32_local(ctx->world->spellbook_detail_scroll, 0, max_d);
                        if (sbt == INQ_SPELLBOOK_DETAIL_UP)
                            ctx->world->spellbook_detail_scroll = cur >= step ? cur - step : 0;
                        else
                            ctx->world->spellbook_detail_scroll = step <= max_d - cur
                                ? cur + step : max_d;
                        break;
                    }
                    if (sbt >= 0 && sbt <= INQ_MAGIC_SCHOOL_COUNT) {
                        ctx->world->spellbook_mode = 0u;
                        ctx->world->spellbook_tab = (uint8_t)sbt;
                        reset_world_panel_scroll(ctx);
                        break;
                    }
                    if (ctx->world->spellbook_mode != 0u) {
                        int32_t sp_row = inq_world_spell_row_at(
                            ctx->world, ctx->cfg->width, ctx->cfg->height,
                            ctx->scroll_offset, cmd->x, cmd->y);
                        if (sp_row >= 0 && sp_row < 254) {
                            if (ctx->world->selected_skill_row == (uint8_t)(sp_row + 1) &&
                                activate_skillbook_utility(ctx, inq_world_skillbook_skill_id(
                                    ctx->world, (size_t)sp_row)))
                                break;
                            if (ctx->world->selected_skill_row != (uint8_t)(sp_row + 1))
                                ctx->world->spellbook_detail_scroll = 0;
                            ctx->world->selected_skill_row = (uint8_t)(sp_row + 1);
                        }
                        break;
                    }
                    if (ctx->world->spellbook_tab >= 1u &&
                        ctx->world->spellbook_tab <= INQ_MAGIC_SCHOOL_COUNT) {
                        enum inq_magic_school school =
                            (enum inq_magic_school)(ctx->world->spellbook_tab - 1u);
                        if (inq_world_spellbook_train_at(
                                ctx->world, ctx->cfg->width, ctx->cfg->height, cmd->x, cmd->y)) {
                            (void)inq_world_spend_magic_school(ctx->world, school);
                            break;
                        }
                        int32_t sp_row = inq_world_spell_row_at(
                            ctx->world, ctx->cfg->width, ctx->cfg->height,
                            ctx->scroll_offset, cmd->x, cmd->y);
                        if (sp_row >= 0) {
                            uint32_t spell_id =
                                inq_world_magic_school_spell_id(school, (size_t)sp_row);
                            inq_world_select_catalog_spell(ctx->world, spell_id);
                            ctx->world->spellbook_detail_scroll = 0;
                            const struct inq_spell_info *info = inq_world_spell_catalog_info(spell_id);
                            if (info != NULL && info->target_kind == INQ_SPELL_TGT_SELF) {
                                (void)inq_world_cast_spell_by_id(ctx->world, spell_id,
                                                                ctx->world->player_x, ctx->world->player_y);
                            }
                            break;
                        }
                    } else if (ctx->world->spellbook_tab == 0u &&
                               !inq_world_has_ssbook_layout(ctx->world)) {
                        /* The HUD 1..5 hotbar handles quick class spells in ssbook_uic. */
                        int32_t sp_row = inq_world_spell_row_at(
                            ctx->world, ctx->cfg->width, ctx->cfg->height,
                            ctx->scroll_offset, cmd->x, cmd->y);
                        if (sp_row >= 0) {
                            inq_world_select_spell(ctx->world, (uint8_t)sp_row);
                            if (sp_row < 5) {
                                (void)inq_world_cast_spell(ctx->world, (uint8_t)sp_row,
                                                           ctx->world->player_x, ctx->world->player_y);
                            }
                            break;
                        }
                    }
                }
                int32_t tab = inq_world_panel_tab_at(ctx->world, ctx->cfg->width,
                                                     ctx->cfg->height, cmd->x, cmd->y);
                if (tab >= 1 && tab <= 5) {
                    if (tab != 1) inq_world_inv_mode_reset(ctx->world);
                    if (tab == 3) ctx->world->map_mode = 0u;
                    ctx->ui_screen = tab;
                    reset_world_panel_scroll(ctx);
                }
                break;
            }
            struct menu_layout ml;
            compute_menu_layout((int32_t)ctx->cfg->width, (int32_t)ctx->cfg->height, &ml);
            bool hit = false;
            if (cmd->y >= ml.tab_y && cmd->y < ml.tab_y + ml.tab_h) {
                for (int32_t t = 0; t < 5; ++t) {
                    int32_t tx = ml.tab_x + t * ml.tab_step;
                    if (cmd->x >= tx && cmd->x < tx + ml.tab_w) {
                        ctx->ui_screen = t + 1;
                        if (ctx->world) reset_world_panel_scroll(ctx);
                        hit = true;
                        break;
                    }
                }
            }
            if (!hit && cmd->x >= ml.row_x && cmd->x < ml.row_x + ml.row_w) {
                for (int32_t r = 0; r < 4; ++r) {
                    int32_t ry = ml.row_top + r * ml.row_step;
                    if (cmd->y >= ry && cmd->y < ry + ml.row_h) {
                        ctx->ui_menu_index = r;
                        activate_menu_row(ctx, r);
                        break;
                    }
                }
            }
        }
        break;
    case INQ_CMD_SECONDARY_ACTION:
        if (is_ui_overlay_open(ctx) && (cmd->param & 1u) != 0u) {
            if (ctx->world && ctx->ui_screen == 1) {
                int32_t row = inq_world_inv_row_at(ctx->world, ctx->cfg->width,
                                                   ctx->cfg->height, ctx->scroll_offset,
                                                   cmd->x, cmd->y);
                if (row >= 0 && inq_world_open_book(ctx->world, (size_t)row)) {
                    (void)apply_world_ui_action(ctx, ctx->last_event_ns);
                    break;
                }
            }
            if (ctx->world && ctx->ui_screen == 3 && ctx->world->map_mode == 1u) {
                ctx->world->map_mode = 0u;
                break;
            }
            if (ctx->ui_screen >= 6 && ctx->ui_screen <= 11) {
                dismiss_world_overlay(ctx);
                ctx->ui_menu_index = clamp_i32_local(ctx->ui_menu_index, 0, 3);
                ctx->ui_confirm_count++;
                break;
            }
            if (ctx->world && ctx->ui_screen == 5 && ctx->world->spellbook_mode != 0u) {
                int32_t sp_row = inq_world_spell_row_at(
                    ctx->world, ctx->cfg->width, ctx->cfg->height, ctx->scroll_offset,
                    cmd->x, cmd->y);
                if (sp_row >= 0 && activate_skillbook_utility(
                        ctx, inq_world_skillbook_skill_id(ctx->world, (size_t)sp_row)))
                    break;
            }
            if (ctx->world && ctx->ui_screen >= 1 && ctx->ui_screen <= 5) {
                inq_world_inv_mode_reset(ctx->world);
                ctx->ui_screen = 0;
                ctx->ui_menu_index = clamp_i32_local(ctx->ui_menu_index, 0, 3);
                ctx->ui_confirm_count++;
                break;
            }
            struct menu_layout ml;
            compute_menu_layout((int32_t)ctx->cfg->width, (int32_t)ctx->cfg->height, &ml);
            if (cmd->x >= ml.px && cmd->x < ml.px + ml.pw &&
                cmd->y >= ml.py && cmd->y < ml.py + ml.ph) {
                ctx->ui_screen = 0;
                ctx->ui_menu_index = clamp_i32_local(ctx->ui_menu_index, 0, 3);
                ctx->ui_confirm_count++;
            }
        }
        break;
    case INQ_CMD_CURSOR_MOVE:
    default:
        break;
    }
}

static bool apply_world_ui_action(struct interactive_ctx *ctx, uint64_t at_time_ns)
{
    if (!ctx || !ctx->world) return false;
    enum inq_world_ui_action act = inq_world_take_ui_action(ctx->world);
    if (act == INQ_WORLD_UI_NONE) return false;
    ctx->world->steal_mode = false;
    int32_t screen_id = 0;
    switch (act) {
    case INQ_WORLD_UI_INVENTORY: screen_id = 1; break;
    case INQ_WORLD_UI_JOURNAL:   screen_id = 2; break;
    case INQ_WORLD_UI_MAP:
        if (ctx->world->map_mode == 1u) {
            ctx->ui_screen = 3;
            reset_world_panel_scroll(ctx);
            sync_overlay_state(ctx, at_time_ns);
            return true;
        }
        screen_id = 3;
        break;
    case INQ_WORLD_UI_CHARACTER: screen_id = 4; break;
    case INQ_WORLD_UI_SPELLS:    screen_id = 5; break;
    case INQ_WORLD_UI_DIALOGUE:
        ctx->ui_screen = 6;
        sync_overlay_state(ctx, at_time_ns);
        return true;
    case INQ_WORLD_UI_BOOK:
        if (ctx->world->dlg.active) inq_world_dialogue_close(ctx->world);
        ctx->ui_screen = 10;
        sync_overlay_state(ctx, at_time_ns);
        return true;
    case INQ_WORLD_UI_TRADE: {
        inq_world_dialogue_close(ctx->world);
        int32_t idx = ctx->world->trade_npc_index;
        if (idx >= 0 && (size_t)idx < ctx->world->npc_count) {
            const struct inq_world_npc *npc = &ctx->world->npcs[idx];
            const char *name = npc->vis_name[0] ? npc->vis_name :
                               (npc->id[0] ? npc->id : "Merchant");
            char line[128];
            ctx->ui_screen = 7;
            ctx->scroll_offset = 0;
            snprintf(line, sizeof line, "Trading with %.64s", name);
            inq_world_push_log(ctx->world, line);
        } else {
            ctx->ui_screen = 0;
        }
        sync_overlay_state(ctx, at_time_ns);
        return true;
    }
    case INQ_WORLD_UI_CONTAINER: {
        inq_world_dialogue_close(ctx->world);
        inq_world_trade_close(ctx->world);
        if (inq_world_container_is_open(ctx->world)) {
            const char *name = ctx->world->objects[ctx->world->container_obj_index].name;
            char line[128];
            ctx->ui_screen = 9;
            ctx->scroll_offset = 0;
            snprintf(line, sizeof line, "Opened %.46s", name[0] ? name : "Container");
            inq_world_push_log(ctx->world, line);
        } else {
            ctx->ui_screen = 0;
        }
        sync_overlay_state(ctx, at_time_ns);
        return true;
    }
    case INQ_WORLD_UI_PLAY_MOVIE:
    case INQ_WORLD_UI_QUIT_GAME: {
        bool quit_after = act == INQ_WORLD_UI_QUIT_GAME;
        if (quit_after && ctx->world->pending_movie_delay_ticks > 0u &&
            ctx->world->pending_movie[0] != '\0') {
            ctx->world->pending_movie_quit_after = true;
            return true;
        }
        uint32_t timer_sec = 0u;
        char movie[sizeof ctx->world->active_movie] = "";
        if (inq_world_take_pending_movie(ctx->world, movie, sizeof movie, &timer_sec) &&
            movie[0] != '\0') {
            (void)start_cutscene_player(ctx, movie, ctx->world->lang);
            snprintf(ctx->world->active_movie, sizeof ctx->world->active_movie, "%s", movie);
            ctx->world->active_movie_quit_after = quit_after;
            if (ctx->world->dlg.active) inq_world_dialogue_close(ctx->world);
            ctx->ui_screen = 8;
            char line[128];
            snprintf(line, sizeof line, "Cutscene: %.64s", movie);
            inq_world_push_log(ctx->world, line);
        } else if (quit_after) {
            inq_world_dialogue_close(ctx->world);
            ctx->ui_screen = 0;
            if (ctx->frontend) open_frontend_screen(ctx, INQ_FE_MAIN, true);
            else ctx->quit_requested = true;
        }
        sync_overlay_state(ctx, at_time_ns);
        return true;
    }
    case INQ_WORLD_UI_NONE:      break;
    }
    if (screen_id == 0) return false;
    toggle_screen(ctx, screen_id);
    sync_overlay_state(ctx, at_time_ns);
    return true;
}

static void drain_frontend_sfx(struct interactive_ctx *ctx);

static void report_frontend_quicksave(struct interactive_ctx *ctx, bool saved, const char *status)
{
    ctx->disk_save_cache.valid = false;
    (void)refresh_frontend_disk_save(ctx, 0u, false);
    inq_frontend_set_has_quicksave(ctx->frontend,
        ctx->has_quicksave && ctx->has_world_quicksave && ctx->save_file_path == NULL);
    set_frontend_action_status(ctx,
        status[0] ? status : (saved ? "Quicksaved" : "Quicksave failed"));
}

static void handle_frontend_prompt_save(struct interactive_ctx *ctx);

static void handle_frontend_quicksave(struct interactive_ctx *ctx)
{
    if (inq_frontend_has_confirm(ctx->frontend))
        return;
    if (!ctx->world) {
        set_frontend_action_status(ctx, "Start a game before quicksaving");
        return;
    }
    if (ctx->static_menu_mode || tick_limit_reached(ctx)) {
        set_frontend_action_status(ctx, "Quicksave unavailable in static mode");
        return;
    }

    bool have_expected = ctx->has_pending_save_target && ctx->pending_save_target.valid;
    struct inq_save_file_id expected = ctx->pending_save_target;
    clear_pending_save_target(ctx);

    char status[INQ_WORLD_LOG_LINE_MAX] = {0};
    if (ctx->save_file_path != NULL) {
        if (!have_expected) {
            handle_frontend_prompt_save(ctx);
            return;
        }
        bool exists = false;
        struct inq_save_file_id fresh_id = {0};
        bool saved = perform_quicksave(ctx, true, &expected, status, sizeof status,
                                       &exists, &fresh_id);
        if (exists) {
            ctx->disk_save_cache.valid = false;
            (void)refresh_frontend_disk_save(ctx, 0u, false);
            if (fresh_id.valid && inq_frontend_prompt_save(ctx->frontend)) {
                ctx->pending_save_target = fresh_id;
                ctx->has_pending_save_target = true;
                set_frontend_action_status(ctx,
                    "Save slot changed on disk; confirm overwrite again");
                drain_frontend_sfx(ctx);
            } else {
                report_frontend_quicksave(ctx, false, "Save slot changed on disk");
            }
            return;
        }
        report_frontend_quicksave(ctx, saved, status);
        return;
    }

    bool saved = perform_quicksave(ctx, true, NULL, status, sizeof status, NULL, NULL);
    report_frontend_quicksave(ctx, saved, status);
}

static void handle_frontend_prompt_save(struct interactive_ctx *ctx)
{
    if (inq_frontend_has_confirm(ctx->frontend))
        return;
    if (!ctx->world) {
        set_frontend_action_status(ctx, "Start a game before quicksaving");
        return;
    }
    if (ctx->static_menu_mode || tick_limit_reached(ctx)) {
        set_frontend_action_status(ctx, "Quicksave unavailable in static mode");
        return;
    }
    if (ctx->world->dlg.active || ctx->ui_screen == 6) {
        set_frontend_action_status(ctx, "Cannot save during dialogue");
        return;
    }

    clear_pending_save_target(ctx);

    char status[INQ_WORLD_LOG_LINE_MAX] = {0};
    bool exists = false;
    bool saved = false;
    struct inq_save_file_id existing_id = {0};
    if (ctx->save_file_path != NULL) {
        saved = perform_quicksave(ctx, false, NULL, status, sizeof status, &exists, &existing_id);
    } else {
        exists = ctx->has_quicksave && ctx->has_world_quicksave;
    }
    if (exists) {
        if (ctx->save_file_path != NULL) {
            ctx->disk_save_cache.valid = false;
            (void)refresh_frontend_disk_save(ctx, 0u, false);
            if (!existing_id.valid) {
                report_frontend_quicksave(ctx, false, "Quicksave failed");
                return;
            }
        }
        if (inq_frontend_prompt_save(ctx->frontend)) {
            if (ctx->save_file_path != NULL) {
                ctx->pending_save_target = existing_id;
                ctx->has_pending_save_target = true;
            }
            drain_frontend_sfx(ctx);
        }
        return;
    }

    if (ctx->audio && !ctx->static_menu_mode) {
        inq_audio_set_paused(ctx->audio, false);
        inq_audio_play_sfx_path_cat(ctx->audio, "audio/ui/dialog_select.wav", 100u,
                                    INQ_AUDIO_CAT_UI);
    }
    if (ctx->save_file_path == NULL)
        handle_frontend_quicksave(ctx);
    else
        report_frontend_quicksave(ctx, saved, status);
}

static void handle_frontend_quickload(struct interactive_ctx *ctx)
{
    if (eternal_permadeath_locked(ctx)) {
        set_frontend_action_status(ctx, "Iron Inquisitor fallen: start a new game");
        return;
    }
    if (inq_frontend_has_confirm(ctx->frontend))
        return;
    if (!ctx->world && ctx->save_file_path == NULL) {
        set_frontend_action_status(ctx, inq_world_save_disk_supported()
            ? "Start a game first, or pass --save-file to quickload"
            : "Start a game first before quickloading");
    } else if (ctx->static_menu_mode || tick_limit_reached(ctx)) {
        set_frontend_action_status(ctx, "Quickload unavailable in static mode");
    } else {
        enum quickload_result ql = perform_quickload(ctx);
        if (ql == QL_OK) {
            open_frontend_screen(ctx, INQ_FE_NONE, false);
            ctx->manual_paused = false;
            ctx->ui_screen = 0;
        } else {
            if (ctx->save_file_path != NULL) {
                ctx->disk_save_cache.valid = false;
                (void)refresh_frontend_disk_save(ctx, 0u, false);
            }
            set_frontend_action_status(ctx,
                ql == QL_NONE ? "No quicksave available" : "Quickload failed");
        }
    }
}

static void handle_frontend_prompt_load(struct interactive_ctx *ctx)
{
    if (eternal_permadeath_locked(ctx)) {
        set_frontend_action_status(ctx, "Iron Inquisitor fallen: start a new game");
        return;
    }
    if (inq_frontend_has_confirm(ctx->frontend))
        return;
    if (ctx->static_menu_mode || tick_limit_reached(ctx)) {
        set_frontend_action_status(ctx, "Quickload unavailable in static mode");
        return;
    }
    bool mem_ok = ctx->has_quicksave && ctx->has_world_quicksave &&
                  ctx->save_file_path == NULL;
    enum inq_save_read_status disk_st = ctx->has_save_dir
        ? probe_disk_save(ctx)
        : refresh_frontend_disk_save(ctx, 0u, false);
    bool disk_ok = (disk_st == INQ_SAVE_READ_OK);
    inq_frontend_set_has_quicksave(ctx->frontend, mem_ok);
    if (!(mem_ok || disk_ok)) {
        set_frontend_action_status(ctx,
            ctx->save_file_path != NULL && disk_st == INQ_SAVE_READ_FAILED
            ? "Quickload failed" : "No quicksave available");
    } else if (inq_frontend_prompt_load(ctx->frontend)) {
        drain_frontend_sfx(ctx);
    }
}

static void drain_frontend_sfx(struct interactive_ctx *ctx)
{
    enum inq_fe_sfx sfx;
    while ((sfx = inq_frontend_pop_sfx(ctx->frontend)) != INQ_FE_SFX_NONE) {
        if (ctx->audio && !ctx->static_menu_mode) {
            inq_audio_set_paused(ctx->audio, false);
            if (sfx == INQ_FE_SFX_CLICK)
                inq_audio_play_sfx_path_cat(ctx->audio, "audio/ui/dialog_select.wav", 100u,
                                            INQ_AUDIO_CAT_UI);
            else if (sfx == INQ_FE_SFX_STAT_POINT)
                inq_audio_play_sfx_path_cat(ctx->audio, "audio/ui/add_point.wav", 100u,
                                            INQ_AUDIO_CAT_UI);
        }
    }
}

static const char *frontend_save_block_reason(const struct interactive_ctx *ctx)
{
    if (!ctx->world)
        return "Start a game before saving";
    if (ctx->static_menu_mode || tick_limit_reached(ctx))
        return "Save unavailable in static mode";
    if (ctx->world->dlg.active || ctx->ui_screen == 6)
        return "Cannot save during dialogue";
    return NULL;
}

static void handle_frontend_save_slot(struct interactive_ctx *ctx,
                                      const struct inq_fe_slot_action *slot)
{
    if (ctx->eternal && !retry_eternal_tx(ctx)) {
        set_frontend_action_status(ctx, "Failed to save game");
        return;
    }
    const char *blocked = frontend_save_block_reason(ctx);
    if (blocked || !ctx->has_save_dir) {
        set_frontend_action_status(ctx, blocked ? blocked : "Save directory unavailable");
        return;
    }

    uint64_t io_start_ns = inq_monotonic_ns();
    struct inq_world_save snap = {0};
    enum inq_save_write_status result = INQ_SAVE_WRITE_FAILED;
    char path[800];
    struct inq_eternal_save_guard guard = {0};
    bool captured = !ctx->eternal || inq_eternal_world_begin_save(
        ctx->world, ctx->eternal, &ctx->eternal_rt, &guard);
    if (captured) {
        captured = inq_world_save_capture(ctx->world, &snap);
        if (ctx->eternal) inq_eternal_world_end_save(ctx->world, &guard);
    }
    if (captured) {
        struct inq_save_meta meta = {
            .mode = ctx->save_mode,
            .saved_unix_sec = (int64_t)time(NULL),
            .player_class = snap.player_class,
            .lang = (uint8_t)ctx->cfg->lang,
            .level = snap.level,
            .hp = snap.hp,
            .max_hp = snap.max_hp,
            .gold = snap.gold,
            .tick = snap.tick
        };
        memcpy(meta.level_name, snap.level_name, sizeof meta.level_name);
        const char *class_name = inq_player_class_name((enum inq_player_class)snap.player_class);
        const char *player_name = snap.player_name[0] ? snap.player_name : class_name;
        (void)snprintf(meta.label, sizeof meta.label, "%.31s - %.12s Lv.%" PRId32,
                       player_name, class_name, meta.level);
        if (slot->is_new_slot) {
            char filename[INQ_SAVE_SLOT_NAME_MAX];
            uint64_t index = ctx->next_slot_index;
            if (ctx->has_next_slot_index) {
                for (unsigned int attempt = 0u; attempt < 32u; ++attempt) {
                    (void)snprintf(filename, sizeof filename, "save_%04" PRIu64 ".inqs", index);
                    if (!join_save_slot_path(ctx->save_dir, filename, path, sizeof path))
                        break;
                    result = inq_world_save_write_file_ex(path, &snap, &meta, false, NULL, NULL);
                    if (result != INQ_SAVE_WRITE_EXISTS || index == UINT64_MAX)
                        break;
                    ++index;
                }
            }
            if (result == INQ_SAVE_WRITE_OK || result == INQ_SAVE_WRITE_UNSYNCED) {
                ctx->next_slot_index = index < UINT64_MAX ? index + 1u : index;
                ctx->has_next_slot_index = index < UINT64_MAX;
            } else if (result != INQ_SAVE_WRITE_UNKNOWN) {
                for (unsigned int attempt = 0u; attempt < 8u; ++attempt) {
                    if (!inq_world_save_make_unique_slot_name(filename, sizeof filename) ||
                        !join_save_slot_path(ctx->save_dir, filename, path, sizeof path))
                        break;
                    result = inq_world_save_write_file_ex(path, &snap, &meta, false, NULL, NULL);
                    if (result != INQ_SAVE_WRITE_EXISTS)
                        break;
                }
            }
        } else if (join_save_slot_path(ctx->save_dir, slot->filename, path, sizeof path)) {
            result = inq_world_save_write_file_ex(path, &snap, &meta, true, &slot->id, NULL);
        }
    }
    inq_world_save_free(&snap);
    resync_clock_after_io(ctx, io_start_ns);

    const char *status = "Failed to save game";
    if (result == INQ_SAVE_WRITE_OK || result == INQ_SAVE_WRITE_UNSYNCED)
        commit_eternal_character_save(ctx, path);
    switch (result) {
    case INQ_SAVE_WRITE_OK:
        status = "Save succesful";
        break;
    case INQ_SAVE_WRITE_UNSYNCED:
        status = "Saved to disk (durability uncertain)";
        break;
    case INQ_SAVE_WRITE_EXISTS:
        status = "Save slot changed on disk; select and confirm again";
        break;
    case INQ_SAVE_WRITE_UNKNOWN:
        status = "Save failed (disk outcome unknown)";
        break;
    case INQ_SAVE_WRITE_FAILED:
        break;
    }
    ctx->disk_save_cache.valid = false;
    start_frontend_save_slot_scan(ctx, false, UINT64_C(6000000), false);
    set_frontend_action_status(ctx, status);
}

struct settings_update_ctx {
    const struct inq_settings *cfg;
    uint32_t dirty_mask;
    bool invalid_existing;
};

static bool settings_update_transform(const char *existing, size_t existing_len,
                                      bool found, char *out_buf, size_t out_cap,
                                      size_t *out_len, char *err_buf, size_t err_cap,
                                      void *opaque)
{
    struct settings_update_ctx *u = opaque;
    if (!found)
        return inq_settings_format_buf(u->cfg, out_buf, out_cap, out_len, err_buf, err_cap);

    struct inq_settings parsed;
    if (!inq_settings_parse_buf(existing, existing_len, &parsed, err_buf, err_cap)) {
        u->invalid_existing = true;
        return false;
    }
    return inq_settings_patch_buf(existing, existing_len, u->cfg, u->dirty_mask,
                                  out_buf, out_cap, out_len, err_buf, err_cap);
}

static bool save_interactive_settings(struct interactive_ctx *ctx)
{
    char err[128];
    struct settings_update_ctx uctx = {
        .cfg = ctx->cfg,
        .dirty_mask = ctx->settings_dirty_mask,
    };
    uint64_t io_start_ns = inq_monotonic_ns();
    enum inq_file_write_status status = inq_platform_update_private_file_atomic(
        ctx->settings_path, INQ_SETTINGS_MAX_BYTES, INQ_SETTINGS_MAX_BYTES, true, 100u,
        settings_update_transform, &uctx, err, sizeof err);
    int write_err = errno;
    resync_clock_after_io(ctx, io_start_ns);

    switch (status) {
    case INQ_FILE_WRITE_OK:
        set_frontend_action_status(ctx, "Settings saved");
        return true;
    case INQ_FILE_WRITE_UNSYNCED:
        inq_logf(INQ_LOG_WARN, "settings", "sync warning for %s: %s", ctx->settings_path, err);
        set_frontend_action_status(ctx, "Settings saved (sync warning)");
        return true;
    case INQ_FILE_WRITE_FAILED:
        if (uctx.invalid_existing) {
            inq_logf(INQ_LOG_WARN, "settings", "refusing to overwrite invalid %s: %s",
                     ctx->settings_path, err);
            set_frontend_action_status(ctx,
                                       "Settings applied (invalid config preserved; not overwritten)");
        } else if (write_err == EAGAIN || write_err == EWOULDBLOCK) {
            inq_logf(INQ_LOG_WARN, "settings", "config lock busy for %s: %s",
                     ctx->settings_path, err);
            set_frontend_action_status(ctx, "Settings applied (config busy; retry OK to save)");
        } else {
            inq_logf(INQ_LOG_WARN, "settings", "failed to save %s: %s", ctx->settings_path, err);
            set_frontend_action_status(ctx, "Settings applied (failed to save config)");
        }
        return false;
    default:
        return false;
    }
}

static void persist_interactive_settings(struct interactive_ctx *ctx)
{
    if (ctx->can_save_settings) {
        if (ctx->settings_path[0] != '\0') {
            if (save_interactive_settings(ctx)) ctx->settings_dirty_mask = 0u;
        } else {
            ctx->settings_dirty_mask = 0u;
            inq_logf(INQ_LOG_WARN, "settings",
                     "cannot save settings: config directory unavailable (set HOME or XDG_CONFIG_HOME)");
            set_frontend_action_status(ctx, "Settings applied (config path unavailable; not saved)");
        }
    } else if (ctx->settings_load_failed) {
        ctx->settings_dirty_mask = 0u;
        inq_logf(INQ_LOG_WARN, "settings", "not overwriting invalid settings file");
        set_frontend_action_status(ctx, "Settings applied (invalid config preserved; not overwritten)");
    } else if (ctx->explicit_settings) {
        ctx->settings_dirty_mask = 0u;
        set_frontend_action_status(ctx, "Settings applied (override file not modified)");
    } else {
        ctx->settings_dirty_mask = 0u;
        set_frontend_action_status(ctx, "Settings applied (session only)");
    }
}

static void debounce_interactive_settings(struct interactive_ctx *ctx)
{
    if (ctx->settings_dirty_mask != 0u)
        ctx->settings_save_due_ns = inq_monotonic_ns() + UINT64_C(500000000);
}

static void apply_display_opts_and_save(struct interactive_ctx *ctx, uint32_t mask)
{
    const struct inq_settings *cfg = ctx->cfg;
    inq_renderer_set_display_opts(ctx->ren, &(struct inq_display_opts){
        cfg->display_filter, cfg->crt_scanlines, cfg->curved_screen,
        cfg->stretch_fill, cfg->borders, cfg->enhanced_gfx });
    sync_world_presentation(ctx);
    sync_frontend_options(ctx);
    sync_input_viewport(ctx);
    update_side_borders(ctx);
    if (!inq_renderer_is_gpu_scene_active(ctx->ren)) ctx->have_rendered = false;
    inq_pacer_mark_dirty(&ctx->pacer);
    if (ctx->can_save_settings && mask != 0u) {
        ctx->settings_dirty_mask |= mask;
        debounce_interactive_settings(ctx);
    }
}

static void apply_interactive_options(struct interactive_ctx *ctx, const struct inq_fe_options *opts)
{
    struct inq_settings *cfg = ctx->cfg;
    uint32_t old_w = cfg->width;
    uint32_t old_h = cfg->height;
    bool old_fs = cfg->fullscreen;
    bool dims_changed = opts->width != old_w || opts->height != old_h;
    uint32_t mode_mask = 0u;
    uint32_t display_mask = 0u;
    uint32_t audio_mask = 0u;
    uint32_t qol_mask = 0u;
    if (opts->camera_lookahead != cfg->camera_lookahead) qol_mask |= INQ_SETTINGS_FIELD_CAMERA_LOOKAHEAD;
    if (opts->floating_combat_text != cfg->floating_combat_text) qol_mask |= INQ_SETTINGS_FIELD_FLOATING_COMBAT_TEXT;
    if (opts->combat_feedback_fx != cfg->combat_feedback_fx) qol_mask |= INQ_SETTINGS_FIELD_COMBAT_FEEDBACK_FX;
    if (opts->loot_labels != cfg->loot_labels) qol_mask |= INQ_SETTINGS_FIELD_LOOT_LABELS;
    if (opts->corner_minimap != cfg->corner_minimap) qol_mask |= INQ_SETTINGS_FIELD_CORNER_MINIMAP;
    if (dims_changed)
        mode_mask |= INQ_SETTINGS_FIELD_WIDTH | INQ_SETTINGS_FIELD_HEIGHT;
    if (opts->fullscreen != old_fs)
        mode_mask |= INQ_SETTINGS_FIELD_FULLSCREEN;
    if (opts->display_filter != cfg->display_filter) display_mask |= INQ_SETTINGS_FIELD_DISPLAY_FILTER;
    if (opts->enhanced_gfx != cfg->enhanced_gfx) display_mask |= INQ_SETTINGS_FIELD_ENHANCED_GFX;
    if (opts->readable_dialogue != cfg->readable_dialogue)
        display_mask |= INQ_SETTINGS_FIELD_READABLE_DIALOGUE;
    if (opts->brightness != cfg->brightness) display_mask |= INQ_SETTINGS_FIELD_BRIGHTNESS;
    if (opts->crt_scanlines != cfg->crt_scanlines) display_mask |= INQ_SETTINGS_FIELD_CRT_SCANLINES;
    if (opts->curved_screen != cfg->curved_screen) display_mask |= INQ_SETTINGS_FIELD_CURVED_SCREEN;
    if (opts->stretch_fill != cfg->stretch_fill) display_mask |= INQ_SETTINGS_FIELD_STRETCH_FILL;
    if (opts->borders != cfg->borders) display_mask |= INQ_SETTINGS_FIELD_BORDERS;
    if (opts->master_volume != cfg->master_volume)
        audio_mask |= INQ_SETTINGS_FIELD_MASTER_VOL;
    if (opts->music_volume != cfg->music_volume)
        audio_mask |= INQ_SETTINGS_FIELD_MUSIC_VOL;
    if (opts->sfx_volume != cfg->sfx_volume)
        audio_mask |= INQ_SETTINGS_FIELD_SFX_VOL;
    if (opts->ambient_volume != cfg->ambient_volume)
        audio_mask |= INQ_SETTINGS_FIELD_AMBIENT_VOL;
    if (opts->ambient_ogg_volume != cfg->ambient_ogg_volume)
        audio_mask |= INQ_SETTINGS_FIELD_AMB_OGG_VOL;
    if (opts->player_volume != cfg->player_volume)
        audio_mask |= INQ_SETTINGS_FIELD_PLAYER_VOL;
    if (opts->npc_volume != cfg->npc_volume)
        audio_mask |= INQ_SETTINGS_FIELD_NPC_VOL;
    if (opts->other_volume != cfg->other_volume)
        audio_mask |= INQ_SETTINGS_FIELD_OTHER_VOL;
    if (opts->ui_volume != cfg->ui_volume)
        audio_mask |= INQ_SETTINGS_FIELD_UI_VOL;
    if (mode_mask == 0u && display_mask == 0u && audio_mask == 0u && qol_mask == 0u && ctx->settings_dirty_mask == 0u)
        return;

    if (audio_mask != 0u) {
        cfg->master_volume = opts->master_volume;
        cfg->music_volume = opts->music_volume;
        cfg->sfx_volume = opts->sfx_volume;
        cfg->ambient_volume = opts->ambient_volume;
        cfg->ambient_ogg_volume = opts->ambient_ogg_volume;
        cfg->player_volume = opts->player_volume;
        cfg->npc_volume = opts->npc_volume;
        cfg->other_volume = opts->other_volume;
        cfg->ui_volume = opts->ui_volume;
        apply_audio_mix(ctx, opts);
        if (ctx->can_save_settings) ctx->settings_dirty_mask |= audio_mask;
    }

    if (mode_mask != 0u) {
        if (ctx->static_menu_mode) {
            sync_frontend_options(ctx);
            set_frontend_action_status(ctx, "Video mode locked in static mode");
            return;
        }

        if (!inq_window_set_mode(ctx->win, opts->width, opts->height, opts->fullscreen)) {
            sync_frontend_options(ctx);
            set_frontend_action_status(ctx, "Failed to apply video mode");
            return;
        }
        if (dims_changed && !inq_renderer_resize(ctx->ren, opts->width, opts->height)) {
            if (!inq_window_set_mode(ctx->win, old_w, old_h, old_fs))
                inq_logf(INQ_LOG_WARN, "settings", "failed to restore window mode %ux%u",
                         old_w, old_h);
            sync_input_viewport(ctx);
            ctx->have_rendered = false;
            inq_pacer_mark_dirty(&ctx->pacer);
            sync_frontend_options(ctx);
            set_frontend_action_status(ctx, "Failed to apply video mode");
            return;
        }

        cfg->width = opts->width;
        cfg->height = opts->height;
        cfg->fullscreen = opts->fullscreen;
        sync_input_viewport(ctx);
        ctx->have_rendered = false;
        inq_pacer_mark_dirty(&ctx->pacer);
        if (ctx->can_save_settings) ctx->settings_dirty_mask |= mode_mask;
    }

    if (display_mask != 0u) {
        cfg->display_filter = opts->display_filter;
        cfg->enhanced_gfx = opts->enhanced_gfx;
        cfg->readable_dialogue = opts->readable_dialogue;
        cfg->brightness = opts->brightness;
        cfg->crt_scanlines = opts->crt_scanlines;
        cfg->curved_screen = opts->curved_screen;
        cfg->stretch_fill = opts->stretch_fill;
        cfg->borders = opts->borders;
        inq_renderer_set_display_opts(ctx->ren, &(struct inq_display_opts){
            cfg->display_filter, cfg->crt_scanlines, cfg->curved_screen,
            cfg->stretch_fill, cfg->borders, cfg->enhanced_gfx });
        sync_input_viewport(ctx);
        ctx->have_rendered = false;
        inq_pacer_mark_dirty(&ctx->pacer);
        if (ctx->can_save_settings) ctx->settings_dirty_mask |= display_mask;
    }

    cfg->camera_lookahead = opts->camera_lookahead;
    cfg->floating_combat_text = opts->floating_combat_text;
    cfg->combat_feedback_fx = opts->combat_feedback_fx;
    cfg->loot_labels = opts->loot_labels;
    cfg->corner_minimap = opts->corner_minimap;
    if (ctx->can_save_settings) ctx->settings_dirty_mask |= qol_mask;
    sync_world_presentation(ctx);
    if (ctx->world) {
        bool visual_qol = !ctx->dump_frame_path && !ctx->dump_presented_path;
        ctx->world->loot_labels_toggle = visual_qol && cfg->loot_labels;
        ctx->world->corner_minimap_open = visual_qol && cfg->corner_minimap;
    }
    debounce_interactive_settings(ctx);
}

static void handle_frontend_cmd(struct interactive_ctx *ctx, const struct inq_input_cmd *cmd,
                                uint64_t at_time_ns)
{
    if (ctx->ui_screen == 8) {
        if (cmd->kind == INQ_CMD_STOP_HOLD) {
            toggle_cutscene_pause(ctx, at_time_ns);
        } else if (cmd->kind == INQ_CMD_PAUSE_TOGGLE || cmd->kind == INQ_CMD_MENU_CANCEL ||
                   cmd->kind == INQ_CMD_MENU_CONFIRM || cmd->kind == INQ_CMD_PRIMARY_ACTION) {
            dismiss_world_overlay(ctx);
        } else {
            return;
        }
        sync_overlay_state(ctx, at_time_ns);
        return;
    }
    if (cmd->kind == INQ_CMD_QUICKSAVE) {
        handle_frontend_prompt_save(ctx);
        sync_overlay_state(ctx, at_time_ns);
        return;
    }

    if (cmd->kind == INQ_CMD_QUICKLOAD) {
        if (inq_frontend_has_confirm(ctx->frontend))
            return;
        if (!ctx->world && ctx->save_file_path == NULL) {
            set_frontend_action_status(ctx, inq_world_save_disk_supported()
                ? "Start a game first, or pass --save-file to quickload"
                : "Start a game first before quickloading");
        } else if (ctx->static_menu_mode || tick_limit_reached(ctx)) {
            set_frontend_action_status(ctx, "Quickload unavailable in static mode");
        } else if (ctx->world != NULL) {
            handle_frontend_prompt_load(ctx);
        } else {
            handle_frontend_quickload(ctx);
        }
        sync_overlay_state(ctx, at_time_ns);
        return;
    }

    if (!is_ui_cmd(cmd->kind) &&
        !((cmd->kind == INQ_CMD_PRIMARY_ACTION || cmd->kind == INQ_CMD_SECONDARY_ACTION) &&
          (cmd->param & 1u) != 0u) &&
        cmd->kind != INQ_CMD_PAUSE_TOGGLE && cmd->kind != INQ_CMD_HOTBAR_SLOT)
        return;

    struct inq_fe_action act = {0};
    enum inq_fe_screen prev_screen = inq_frontend_screen(ctx->frontend);
    (void)inq_frontend_apply_cmd(ctx->frontend, cmd, ctx->cfg->width, ctx->cfg->height, &act);
    if (prev_screen != inq_frontend_screen(ctx->frontend))
        reset_frontend_scan_status(ctx);
    if (act.kind != INQ_FE_ACT_QUICKSAVE && !inq_frontend_has_confirm(ctx->frontend))
        clear_pending_save_target(ctx);
    if (act.kind == INQ_FE_ACT_OPTIONS_CHANGED)
        apply_audio_mix(ctx, &act.options);
    drain_frontend_sfx(ctx);

    switch (act.kind) {
    case INQ_FE_ACT_OPTIONS_CHANGED:
        break;
    case INQ_FE_ACT_OPTIONS_APPLY:
        apply_interactive_options(ctx, &act.options);
        break;
    case INQ_FE_ACT_RESUME:
        open_frontend_screen(ctx, INQ_FE_NONE, false);
        ctx->manual_paused = false;
        ctx->ui_screen = 0;
        break;
    case INQ_FE_ACT_QUIT:
        ctx->quit_requested = true;
        break;
    case INQ_FE_ACT_QUICKSAVE:
        handle_frontend_quicksave(ctx);
        break;
    case INQ_FE_ACT_PROMPT_SAVE:
        handle_frontend_prompt_save(ctx);
        break;
    case INQ_FE_ACT_QUICKLOAD:
        handle_frontend_quickload(ctx);
        break;
    case INQ_FE_ACT_PROMPT_LOAD:
        handle_frontend_prompt_load(ctx);
        break;
    case INQ_FE_ACT_START_NEW_GAME: {
        if (ctx->static_menu_mode || tick_limit_reached(ctx)) {
            set_frontend_action_status(ctx, "Start Game unavailable in static mode");
            break;
        }
        uint64_t io_start_ns = inq_monotonic_ns();
        struct inq_world *next_world = calloc(1u, sizeof *next_world);
        struct inq_world_create_opts wopts = {
            .lang = ctx->cfg->lang,
            .player_class = act.new_game.player_class,
            .portrait_index = act.new_game.portrait_index,
            .difficulty = act.new_game.difficulty,
            .magic_school_mask = act.new_game.magic_school_mask,
            .player_name = act.new_game.player_name[0] ? act.new_game.player_name : NULL,
            .has_custom_stats = true,
            .str = act.new_game.str,
            .dex = act.new_game.dex,
            .con = act.new_game.con,
            .intel = act.new_game.intel,
            .cha = act.new_game.speed /* BaseAttrib_5 (Speed) */
        };
        if (!next_world || !ctx->gamedata_dir ||
            !inq_world_init_ex(next_world, ctx->gamedata_dir, &wopts,
                               ctx->cfg->width, ctx->cfg->height)) {
            free(next_world);
            set_frontend_action_status(ctx, "Failed to start new game");
            resync_clock_after_io(ctx, io_start_ns);
            break;
        }
        ctx->eternal_enabled = act.new_game.eternal_enabled;
        ctx->cli_eternal_tier = (enum inq_eternal_tier)act.new_game.eternal_tier;
        ctx->cli_eternal_players = act.new_game.eternal_players;
        ctx->cli_eternal_iron = act.new_game.eternal_iron;
        ctx->eternal_boot_seed = act.new_game.eternal_seed ? act.new_game.eternal_seed :
            ((uint64_t)time(NULL) ^ UINT64_C(0x494e5155));
        if (((ctx->eternal_enabled || ctx->save_mode == INQ_SAVE_MODE_ETERNAL) &&
             !reload_eternal_vault_from_disk(ctx)) ||
            !init_eternal_for_world(ctx, next_world)) {
            inq_world_destroy(next_world);
            free(next_world);
            set_frontend_action_status(ctx, "Failed to initialize Eternal game");
            resync_clock_after_io(ctx, io_start_ns);
            break;
        }
        if (ctx->world) {
            inq_world_destroy(ctx->world);
            free(ctx->world);
        }
        ctx->world = next_world;
        sync_world_presentation(ctx);
        preupload_world_sprites(ctx);
        inq_world_save_free(&ctx->quicksave_world);
        ctx->has_quicksave = false;
        ctx->has_world_quicksave = false;
        ctx->has_quicksave_eternal_vault = false;
        ctx->active_save_path[0] = '\0';
        ctx->eternal_vault_dirty = false;
        ctx->ui_screen = 0;
        ctx->manual_paused = false;
        ctx->scroll_offset = 0;
        ctx->stop_on_resume = false;
        ctx->reconcile_pad_on_resume = false;
        ctx->has_resume_move = false;
        open_frontend_screen(ctx, INQ_FE_NONE, false);
        if (ctx->audio) {
            inq_audio_reset_session(ctx->audio);
            ctx->prev_audio_reset_seq = ctx->world->audio_reset_seq;
            ctx->prev_audio_screen = 0;
            ctx->prev_audio_paused = false;
            ctx->prev_frontend_open = false;
        }
        /* The campaign intro follows character creation, independently of movie00
         * at startup. Missing media must still allow the new world to open. */
        if (!ctx->has_tick_limit && !ctx->dump_frame_path && !ctx->dump_presented_path)
            (void)start_cutscene_player(ctx, "movie01.wmv", ctx->world->lang);
        resync_clock_after_io(ctx, io_start_ns);
        break;
    }
    case INQ_FE_ACT_OPEN_LOAD:
        if (ctx->static_menu_mode || tick_limit_reached(ctx)) {
            set_frontend_action_status(ctx, "Load unavailable in static mode");
        } else if (ctx->has_save_dir) {
            open_frontend_save_slots(ctx, INQ_FE_LOAD_GAME, ctx->world != NULL);
        }
        break;
    case INQ_FE_ACT_OPEN_SAVE: {
        const char *blocked = frontend_save_block_reason(ctx);
        if (blocked) {
            set_frontend_action_status(ctx, blocked);
        } else if (ctx->has_save_dir) {
            open_frontend_save_slots(ctx, INQ_FE_SAVE_GAME, true);
        }
        break;
    }
    case INQ_FE_ACT_LOAD_SLOT: {
        if (eternal_permadeath_locked(ctx)) {
            set_frontend_action_status(ctx, "Iron Inquisitor fallen: start a new game");
            break;
        }
        if (!ctx->has_save_dir)
            break;
        char path[800];
        enum quickload_result load_res = QL_FAILED;
        if (!ctx->static_menu_mode && !tick_limit_reached(ctx) &&
            join_save_slot_path(ctx->save_dir, act.slot.filename, path, sizeof path))
            load_res = restore_world_from_save_file(ctx, path, &act.slot.id);
        if (load_res == QL_OK) {
            open_frontend_screen(ctx, INQ_FE_NONE, false);
            ctx->manual_paused = false;
            ctx->ui_screen = 0;
        }
        ctx->disk_save_cache.valid = false;
        if (load_res != QL_OK) {
            start_frontend_save_slot_scan(ctx, false, UINT64_C(6000000), false);
            set_frontend_action_status(ctx, load_res == QL_CHANGED
                ? "Save slot changed on disk; select and confirm again"
                : "Failed to load saved game");
        }
        break;
    }
    case INQ_FE_ACT_SAVE_SLOT:
        handle_frontend_save_slot(ctx, &act.slot);
        break;
    case INQ_FE_ACT_DELETE_SLOT: {
        if (!ctx->has_save_dir)
            break;
        if (ctx->static_menu_mode || tick_limit_reached(ctx)) {
            set_frontend_action_status(ctx, "Delete unavailable in static mode");
            break;
        }
        char path[800];
        uint64_t io_start_ns = inq_monotonic_ns();
        enum inq_save_delete_status del_res = INQ_SAVE_DELETE_FAILED;
        if (join_save_slot_path(ctx->save_dir, act.slot.filename, path, sizeof path))
            del_res = inq_world_save_delete_private_file(path, ctx->save_mode, &act.slot.id);
        resync_clock_after_io(ctx, io_start_ns);
        ctx->disk_save_cache.valid = false;
        start_frontend_save_slot_scan(ctx, false, UINT64_C(6000000), false);
        const char *message = "Failed to delete saved game";
        switch (del_res) {
        case INQ_SAVE_DELETE_OK:
            message = "Saved game deleted";
            break;
        case INQ_SAVE_DELETE_UNSYNCED:
            message = "Saved game deleted (durability uncertain)";
            break;
        case INQ_SAVE_DELETE_FAILED:
            break;
        }
        set_frontend_action_status(ctx, message);
        break;
    }
    case INQ_FE_ACT_NONE:
        break;
    }
    if (prev_screen != INQ_FE_MAIN && inq_frontend_screen(ctx->frontend) == INQ_FE_MAIN &&
        ctx->save_file_path != NULL) {
        (void)refresh_frontend_disk_save(ctx, at_time_ns, false);
    }
    sync_overlay_state(ctx, at_time_ns);
}

static void dispatch_game_cmd(struct interactive_ctx *ctx, const struct inq_input_cmd *cmd,
                              uint64_t at_time_ns)
{
    if (ctx->world && !ctx->manual_paused && !ctx->world->dlg.active && ctx->ui_screen == 0 &&
        !(ctx->frontend && inq_frontend_is_open(ctx->frontend))) {
        if (cmd->kind == INQ_CMD_WEAPON_SET_CYCLE) {
            (void)inq_world_cycle_weapon_set(ctx->world);
            inq_pacer_mark_dirty(&ctx->pacer);
            return;
        }
        if (cmd->kind == INQ_CMD_QUICK_BELT) {
            (void)inq_world_quick_belt_use(ctx->world, cmd->param);
            (void)apply_world_ui_action(ctx, at_time_ns);
            inq_pacer_mark_dirty(&ctx->pacer);
            return;
        }
    }
    if (ctx->world && ctx->ui_screen == 0 && cmd->kind == INQ_CMD_PRIMARY_ACTION) {
        struct inq_world *w = ctx->world;
        if (w->radial_wheel_open) {
            if (ctx->manual_paused || ctx->ui_screen != 0 || w->dlg.active ||
                (ctx->frontend && inq_frontend_is_open(ctx->frontend))) return;
            int32_t slot = inq_hud_qol_hit_radial(ctx->cfg->width, ctx->cfg->height, cmd->x, cmd->y);
            w->radial_wheel_open = false;
            if (slot >= 0 && slot < 4) {
                int32_t tx = w->player_x, ty = w->player_y;
                int64_t best = INT64_C(420) * 420 + 1;
                for (size_t i = 0u; i < w->npc_count; ++i) {
                    const struct inq_world_npc *npc = &w->npcs[i];
                    if (npc->dead || !npc->hostile || inq_world_is_party_member(w, i)) continue;
                    int64_t dx = (int64_t)npc->x - w->player_x;
                    int64_t dy = (int64_t)npc->y - w->player_y;
                    if (dx < -420 || dx > 420 || dy < -420 || dy > 420) continue;
                    int64_t d2 = dx * dx + dy * dy;
                    if (d2 < best || ((int32_t)i == w->hover_npc_idx && d2 <= INT64_C(420) * 420)) {
                        best = d2; tx = npc->x; ty = npc->y;
                        if ((int32_t)i == w->hover_npc_idx) break;
                    }
                }
                (void)inq_world_cast_spell(w, (uint8_t)slot, tx, ty);
            }
            else if (slot >= 4 && slot <= 6) {
                for (size_t i = 0; i < w->inventory_count; ++i) {
                    const struct inq_item_def *def = w->has_itm_db ? inq_itm_find(&w->itm_db, w->inventory[i].item_id) : NULL;
                    struct inq_alchemy_potion_info info;
                    bool match = slot == 6 ? inq_world_alchemy_parse_potion(w, w->inventory[i].item_id, &info) && strcmp(info.key, "DexHea") == 0 :
                        def && def->type == 3u && (slot == 4 ? (def->potion_type == 0 || def->potion_type == 3) : def->potion_type == 1);
                    if (match && inq_world_use_or_equip_inv(w, i)) break;
                }
            } else if (slot == 7) (void)inq_world_pickup_nearby(w, 140);
            return;
        }
        if (!ctx->manual_paused && ctx->ui_screen == 0 && !w->dlg.active &&
            !inq_frontend_is_open(ctx->frontend)) {
            if (w->floating_combat_text_enabled || w->combat_feedback_enabled) {
                uint32_t vw = ctx->cfg->width;
                uint32_t vh = ctx->cfg->height;
                int32_t ws = inq_hud_qol_hit_weapon_set(vw, vh, cmd->x, cmd->y);
                if (ws >= 0) {
                    (void)inq_world_set_weapon_set(w, (uint8_t)ws);
                    inq_pacer_mark_dirty(&ctx->pacer);
                    return;
                }
                int32_t belt = inq_hud_qol_hit_quick_belt(vw, vh, cmd->x, cmd->y);
                if (belt >= 0) {
                    (void)inq_world_quick_belt_use(w, (size_t)belt);
                    (void)apply_world_ui_action(ctx, at_time_ns);
                    inq_pacer_mark_dirty(&ctx->pacer);
                    return;
                }
            }
            bool labels = w->loot_labels_toggle || (SDL_GetModState() & KMOD_ALT) != 0;
            int32_t item = inq_hud_qol_hit_loot_label(w, ctx->cfg->width, ctx->cfg->height, cmd->x, cmd->y, labels);
            if (item >= 0) {
                int32_t cx, cy;
                inq_world_render_cam(w, &cx, &cy);
                struct inq_input_cmd move = *cmd;
                move.kind = INQ_CMD_MOVE_TO;
                move.x = w->ground_items[item].x - cx;
                move.y = w->ground_items[item].y - cy;
                if (apply_live_world_cmd(ctx, &move)) {
                    w->pending_kind = INQ_INTERACT_ITEM;
                    w->pending_index = item;
                }
                return;
            }
        }
    }
    bool consumed;
    if (ctx->world) {
        consumed = apply_live_world_cmd(ctx, cmd);
        (void)apply_world_ui_action(ctx, at_time_ns);
        poll_world_act_banner(ctx, at_time_ns);
    } else {
        consumed = inq_sim_apply_cmd(&ctx->sim, cmd, ctx->cfg->width, ctx->cfg->height);
    }
    if (!consumed && cmd->kind != INQ_CMD_NONE) {
        apply_ui_view_cmd(ctx, cmd);
        sync_overlay_state(ctx, at_time_ns);
    }
}

static void emit_border_move(struct interactive_ctx *ctx, int8_t dx, int8_t dy, uint64_t at_time_ns)
{
    bool moving = dx != 0 || dy != 0;
    if (moving && (is_ui_overlay_open(ctx) || eternal_permadeath_locked(ctx))) return;
    struct inq_input_cmd cmd = {
        .source = INQ_INPUT_TOUCH, .kind = INQ_CMD_MOVE_DIR, .dx = dx, .dy = dy,
        .tick = ctx->world ? ctx->world->tick : ctx->sim.tick
    };
    ctx->border_stick_moving = moving;
    dispatch_game_cmd(ctx, &cmd, at_time_ns);
}

static void open_game_menu(struct interactive_ctx *ctx, uint64_t at_time_ns)
{
    open_frontend_screen(ctx, INQ_FE_MAIN, ctx->world != NULL);
    (void)refresh_frontend_disk_save(ctx, at_time_ns, false);
    inq_frontend_set_has_quicksave(ctx->frontend,
        ctx->has_quicksave && ctx->has_world_quicksave && ctx->save_file_path == NULL);
}

static void handle_border_action(struct interactive_ctx *ctx, enum inq_border_action act,
                                 uint64_t at_time_ns)
{
    struct inq_world *w = ctx->world;
    struct inq_settings *cfg = ctx->cfg;
    struct inq_input_cmd cmd = { .source = INQ_INPUT_TOUCH };
    switch (act) {
    case INQ_BORDER_ACT_NONE: return;
    case INQ_BORDER_ACT_LOOT_NEARBY:
        if (w && !ctx->manual_paused && ctx->ui_screen == 0 && !w->dlg.active &&
            !(ctx->frontend && inq_frontend_is_open(ctx->frontend)))
            (void)inq_world_pickup_nearby(w, 140);
        break;
    case INQ_BORDER_ACT_TOGGLE_MINIMAP:
        if (w) w->corner_minimap_open = !w->corner_minimap_open;
        break;
    case INQ_BORDER_ACT_TOGGLE_RADIAL:
        if (w) w->radial_wheel_open = !w->radial_wheel_open;
        break;
    case INQ_BORDER_ACT_OPEN_ETERNAL_HUB:
        if (w) toggle_screen(ctx, ctx->eternal ? 12 : 13);
        break;
    case INQ_BORDER_ACT_TOGGLE_PAUSE:
        if (ctx->ui_screen == 8 && ctx->video_player) toggle_cutscene_pause(ctx, at_time_ns);
        else if (!ctx->static_menu_mode) ctx->manual_paused = !ctx->manual_paused;
        break;
    case INQ_BORDER_ACT_TOGGLE_RUN:
        if (w) (void)inq_world_toggle_run_mode(w);
        break;
    case INQ_BORDER_ACT_CYCLE_STANCE:
        if (w) (void)inq_world_cycle_combat_stance(w);
        break;
    case INQ_BORDER_ACT_TOGGLE_STEALTH:
        if (w) (void)inq_world_toggle_stealth(w);
        break;
    case INQ_BORDER_ACT_CYCLE_PARTY_STANCE:
        if (w) {
            uint8_t s = inq_world_party_stance(w);
            uint8_t next = s == INQ_PARTY_STANCE_HOLD_WEAPONS ? INQ_PARTY_STANCE_CHARGE :
                           s == INQ_PARTY_STANCE_CHARGE ? INQ_PARTY_STANCE_STAY_HERE :
                           s == INQ_PARTY_STANCE_STAY_HERE ? INQ_PARTY_STANCE_HELP_ME :
                           INQ_PARTY_STANCE_HOLD_WEAPONS;
            (void)inq_world_party_issue_command(w, next, -1);
        }
        break;
    case INQ_BORDER_ACT_TOGGLE_MAP:
        if (w) toggle_screen(ctx, 3);
        break;
    case INQ_BORDER_ACT_TOGGLE_SPELLS:
        if (w) toggle_screen(ctx, 5);
        break;
    case INQ_BORDER_ACT_DEFEND:
        if (w) (void)inq_world_activate_combat_skill(w, 0u);
        break;
    case INQ_BORDER_ACT_STRIKE_OR_STEAL:
        if (w && w->player_class == INQ_CLASS_THIEF) {
            cmd.kind = INQ_CMD_STEAL_TOGGLE;
            apply_ui_view_cmd(ctx, &cmd);
        } else if (w) (void)inq_world_activate_combat_skill(w, 1u);
        break;
    case INQ_BORDER_ACT_QUICKSAVE:
        if (w) (void)perform_quicksave(ctx, true, NULL, NULL, 0u, NULL, NULL);
        break;
    case INQ_BORDER_ACT_TOGGLE_TAP_RMB:
        ctx->tap_rmb_mode = !ctx->tap_rmb_mode;
        break;
    case INQ_BORDER_ACT_QUICK_CAST:
        if (w) (void)inq_world_quick_cast_selected(w);
        break;
    case INQ_BORDER_ACT_OPEN_SAVE:
        if (ctx->frontend && w) {
            if (ctx->has_save_dir) open_frontend_save_slots(ctx, INQ_FE_SAVE_GAME, true);
            else open_frontend_screen(ctx, INQ_FE_SAVE_GAME, true);
        }
        break;
    case INQ_BORDER_ACT_OPEN_MENU:
        if (ctx->frontend) open_game_menu(ctx, at_time_ns);
        else ctx->manual_paused = !ctx->manual_paused;
        break;
    case INQ_BORDER_ACT_CYCLE_STYLE: {
        static const struct {
            enum inq_display_filter filter;
            bool crt, curved;
        } styles[] = {
            {INQ_FILTER_LINEAR, false, false}, {INQ_FILTER_SHARP, false, false},
            {INQ_FILTER_INTEGER, false, false}, {INQ_FILTER_XBR, false, false},
            {INQ_FILTER_HD, false, false},
            {INQ_FILTER_LINEAR, true, false}, {INQ_FILTER_LINEAR, true, true},
            {INQ_FILTER_XBR, false, true}
        };
        size_t count = sizeof styles / sizeof styles[0], next = 0u;
        for (size_t i = 0; i < count; ++i) {
            if (styles[i].filter == cfg->display_filter && styles[i].crt == cfg->crt_scanlines &&
                styles[i].curved == cfg->curved_screen) {
                next = (i + 1u) % count;
                break;
            }
        }
        cfg->display_filter = styles[next].filter;
        cfg->crt_scanlines = styles[next].crt;
        cfg->curved_screen = styles[next].curved;
        apply_display_opts_and_save(ctx, INQ_SETTINGS_FIELD_DISPLAY_FILTER |
            INQ_SETTINGS_FIELD_CRT_SCANLINES | INQ_SETTINGS_FIELD_CURVED_SCREEN);
        return;
    }
    case INQ_BORDER_ACT_TOGGLE_CRT_CURVE: {
        bool crt = cfg->crt_scanlines;
        cfg->crt_scanlines = !cfg->curved_screen;
        cfg->curved_screen = crt;
        apply_display_opts_and_save(ctx, INQ_SETTINGS_FIELD_CRT_SCANLINES |
                                         INQ_SETTINGS_FIELD_CURVED_SCREEN);
        return;
    }
    case INQ_BORDER_ACT_CYCLE_BORDERS:
        cfg->borders = (enum inq_border_mode)((cfg->borders + 1u) % 3u);
        apply_display_opts_and_save(ctx, INQ_SETTINGS_FIELD_BORDERS);
        return;
    case INQ_BORDER_ACT_CLOSE_MODAL:
    case INQ_BORDER_ACT_SKIP_CUTSCENE:
        dismiss_world_overlay(ctx);
        break;
    case INQ_BORDER_ACT_NEXT_TAB:
        cmd.kind = INQ_CMD_SCREEN_NEXT_TAB;
        apply_ui_view_cmd(ctx, &cmd);
        break;
    case INQ_BORDER_ACT_SCROLL_UP:
    case INQ_BORDER_ACT_SCROLL_DOWN:
        cmd.kind = INQ_CMD_SCROLL;
        cmd.dy = act == INQ_BORDER_ACT_SCROLL_UP ? 3 : -3;
        apply_ui_view_cmd(ctx, &cmd);
        break;
    case INQ_BORDER_ACT_BACK:
        if (ctx->frontend && inq_frontend_is_open(ctx->frontend)) {
            cmd.kind = INQ_CMD_MENU_CANCEL;
            handle_frontend_cmd(ctx, &cmd, at_time_ns);
        }
        break;
    }
    sync_overlay_state(ctx, at_time_ns);
    mark_dirty_if_visual_changed(ctx);
}

static void drain_input_cmds(struct interactive_ctx *ctx, uint64_t at_time_ns)
{
    if (tick_limit_reached(ctx) || ctx->quit_requested) return;
    struct inq_input_cmd cmd;
    while (!tick_limit_reached(ctx) && !ctx->quit_requested &&
           inq_input_pop(ctx->router, &cmd)) {
        if (ctx->world && eternal_permadeath_locked(ctx) && !is_ui_overlay_open(ctx) &&
            !(ctx->frontend && inq_frontend_is_open(ctx->frontend)) &&
            cmd.kind != INQ_CMD_PAUSE_TOGGLE && cmd.kind != INQ_CMD_CURSOR_MOVE &&
            !is_ui_cmd(cmd.kind))
            continue;
        if (cmd.kind == INQ_CMD_CURSOR_MOVE || cmd.kind == INQ_CMD_PRIMARY_ACTION ||
            cmd.kind == INQ_CMD_SECONDARY_ACTION || cmd.kind == INQ_CMD_DRAG_BEGIN ||
            cmd.kind == INQ_CMD_DRAG_MOVE || cmd.kind == INQ_CMD_DRAG_END) {
            ctx->cursor_visible = true;
        }
        if (ctx->frontend && inq_frontend_is_open(ctx->frontend)) {
            /* Reuse overlay movement reconciliation when a world is paused. */
            if (!ctx->world || ctx->static_menu_mode ||
                (cmd.kind != INQ_CMD_STOP_HOLD && cmd.kind != INQ_CMD_MOVE_DIR)) {
                handle_frontend_cmd(ctx, &cmd, at_time_ns);
                continue;
            }
        }
        if (ctx->static_menu_mode) {
            /* D-015 --pace event: static menu/UI session (0 sim ticks); Esc/Space exits root menu. */
            if (cmd.kind == INQ_CMD_PAUSE_TOGGLE) {
                if (ctx->ui_screen != 0) dismiss_world_overlay(ctx);
                else ctx->quit_requested = true;
            } else if (is_ui_cmd(cmd.kind) ||
                       ((cmd.kind == INQ_CMD_PRIMARY_ACTION ||
                         cmd.kind == INQ_CMD_SECONDARY_ACTION) &&
                        (cmd.param & 1u) != 0u)) {
                apply_ui_view_cmd(ctx, &cmd);
            }
            sync_overlay_state(ctx, at_time_ns);
        } else if (cmd.kind == INQ_CMD_PAUSE_TOGGLE) {
            if (ctx->manual_paused) {
                ctx->manual_paused = false;
                dismiss_world_overlay(ctx);
            } else if (ctx->ui_screen != 0) {
                dismiss_world_overlay(ctx);
            } else if (ctx->world && ctx->frontend) {
                open_game_menu(ctx, at_time_ns);
            } else {
                ctx->manual_paused = true;
            }
            sync_overlay_state(ctx, at_time_ns);
        } else if (is_ui_overlay_open(ctx)) {
            if (ctx->ui_screen == 8 && cmd.kind == INQ_CMD_STOP_HOLD) {
                if (ctx->video_player != NULL) {
                    ctx->video_paused = !ctx->video_paused;
                    inq_video_set_paused(ctx->video_player, ctx->video_paused);
                    ctx->video_last_ns = at_time_ns;
                    if (ctx->audio) {
                        inq_audio_set_paused(ctx->audio,
                            ctx->video_paused || ctx->manual_paused || ctx->static_menu_mode);
                    }
                } else {
                    dismiss_world_overlay(ctx);
                }
                sync_overlay_state(ctx, at_time_ns);
            } else if (ctx->ui_screen == 11 && cmd.kind == INQ_CMD_STOP_HOLD) {
                dismiss_world_overlay(ctx);
                sync_overlay_state(ctx, at_time_ns);
            } else if (cmd.kind == INQ_CMD_STOP_HOLD) {
                ctx->stop_on_resume = true;
                ctx->reconcile_pad_on_resume = false;
                ctx->has_resume_move = false;
            } else if (cmd.kind == INQ_CMD_MOVE_DIR && cmd.dx == 0 && cmd.dy == 0) {
                bool has_target = ctx->world ? ctx->world->has_target : ctx->sim.actors[0].has_target;
                if (!has_target)
                    ctx->stop_on_resume = true;
                ctx->reconcile_pad_on_resume = false;
                ctx->has_resume_move = false;
            } else if (cmd.kind == INQ_CMD_MOVE_DIR) {
                ctx->resume_move = cmd;
                ctx->has_resume_move = true;
                ctx->stop_on_resume = false;
                ctx->reconcile_pad_on_resume = false;
            } else if (is_ui_cmd(cmd.kind) ||
                       ((cmd.kind == INQ_CMD_PARTY_ATTACK || cmd.kind == INQ_CMD_WEAPON_SET_CYCLE) &&
                        ctx->ui_screen == 1) ||
                       (cmd.kind == INQ_CMD_HOTBAR_SLOT && cmd.source == INQ_INPUT_KBM &&
                        (ctx->ui_screen == 6 || ctx->ui_screen == 7 || ctx->ui_screen == 9)) ||
                       ((cmd.kind == INQ_CMD_PRIMARY_ACTION ||
                         cmd.kind == INQ_CMD_SECONDARY_ACTION) &&
                        (cmd.param & 1u) != 0u)) {
                apply_ui_view_cmd(ctx, &cmd);
                sync_overlay_state(ctx, at_time_ns);
            }
        } else {
            ctx->stop_on_resume = false;
            ctx->reconcile_pad_on_resume = false;
            ctx->has_resume_move = false;
            if ((cmd.kind == INQ_CMD_PRIMARY_ACTION || cmd.kind == INQ_CMD_SECONDARY_ACTION) &&
                (cmd.param & 1u) != 0u)
                continue;
            if (ctx->world && !ctx->side_borders_visible &&
                cmd.kind == INQ_CMD_PRIMARY_ACTION && cmd.source == INQ_INPUT_TOUCH) {
                int32_t tbtn = inq_world_touch_btn_at(ctx->cfg->width, ctx->cfg->height,
                                                      cmd.x, cmd.y);
                if (tbtn != INQ_TOUCH_BTN_NONE) {
                    switch (tbtn) {
                    case INQ_TOUCH_BTN_CAST: (void)inq_world_quick_cast_selected(ctx->world); break;
                    case INQ_TOUCH_BTN_MAP: toggle_screen(ctx, 3); break;
                    case INQ_TOUCH_BTN_SPELLS: toggle_screen(ctx, 5); break;
                    case INQ_TOUCH_BTN_RUN: (void)inq_world_toggle_run_mode(ctx->world); break;
                    case INQ_TOUCH_BTN_STANCE: (void)inq_world_cycle_combat_stance(ctx->world); break;
                    case INQ_TOUCH_BTN_MENU:
                        if (ctx->frontend) {
                            open_game_menu(ctx, at_time_ns);
                        } else {
                            ctx->manual_paused = true;
                        }
                        break;
                    default: break;
                    }
                    sync_overlay_state(ctx, at_time_ns);
                    continue;
                }
            }
            if (ctx->tap_rmb_mode && ctx->world && cmd.kind == INQ_CMD_PRIMARY_ACTION &&
                cmd.source == INQ_INPUT_TOUCH)
                cmd.kind = INQ_CMD_SECONDARY_ACTION;
            dispatch_game_cmd(ctx, &cmd, at_time_ns);
        }
    }
    mark_dirty_if_visual_changed(ctx);
}

static void flush_due_input_timers(struct interactive_ctx *ctx, uint64_t up_to_ns)
{
    ctx->has_pending_visual = false;
    if (tick_limit_reached(ctx) || ctx->quit_requested) return;
    for (size_t i = 0u; i < INQ_INPUT_QUEUE_CAP; ++i) {
        if (tick_limit_reached(ctx) || ctx->quit_requested) break;
        uint64_t t_ns = inq_input_next_timer_ns(ctx->router, up_to_ns);
        if (t_ns == UINT64_MAX || t_ns > up_to_ns) break;
        uint64_t fire_ns = (up_to_ns - t_ns >= INQ_SIM_MAX_FRAME_NS) ? up_to_ns : t_ns;
        if (ctx->last_event_ns < fire_ns) ctx->last_event_ns = fire_ns;
        uint64_t tick = ctx->world ? ctx->world->tick : ctx->sim.tick;
        inq_input_update_due(ctx->router, tick, fire_ns / UINT64_C(1000000));
        drain_input_cmds(ctx, fire_ns);
        if (tick_limit_reached(ctx)) break;
        uint64_t next_t = inq_input_next_timer_ns(ctx->router, up_to_ns);
        if (next_t <= t_ns) break;
    }
}

static void advance_clock_to(struct interactive_ctx *ctx, uint64_t target_ns)
{
    ctx->has_pending_visual = false;
    if (ctx->pacer.mode == INQ_PACE_EVENT_ONLY || tick_limit_reached(ctx)) return;
    if (target_ns <= ctx->last_clock_ns) return;
    uint64_t delta_ns = target_ns - ctx->last_clock_ns;
    bool stalled = (delta_ns > INQ_SIM_MAX_FRAME_NS);
    uint64_t step_limit_ns = stalled
        ? (ctx->last_clock_ns + INQ_SIM_MAX_FRAME_NS) : target_ns;
    uint32_t steps_done = 0u;
    while (ctx->pacer.mode != INQ_PACE_EVENT_ONLY &&
           !tick_limit_reached(ctx) &&
           steps_done < INQ_SIM_MAX_STEPS_PER_FRAME) {
        uint64_t rem_sub = (ctx->clock.accum_sub_ns < INQ_SIM_SUBNS_PER_STEP)
            ? (INQ_SIM_SUBNS_PER_STEP - ctx->clock.accum_sub_ns) : 1u;
        uint64_t rem_ns = (rem_sub + (uint64_t)INQ_SIM_HZ - 1u) / (uint64_t)INQ_SIM_HZ;
        if (rem_ns == 0u) rem_ns = 1u;
        if (ctx->last_clock_ns > UINT64_MAX - rem_ns) break;
        uint64_t pre_flush_clock_ns = ctx->last_clock_ns;
        uint64_t tick_time_ns = pre_flush_clock_ns + rem_ns;
        if (tick_time_ns > step_limit_ns) break;
        flush_due_input_timers(ctx, tick_time_ns);
        if (ctx->pacer.mode == INQ_PACE_EVENT_ONLY || tick_limit_reached(ctx)) break;
        if (ctx->last_clock_ns != pre_flush_clock_ns) {
            /* Input during timer flush rebased the clock (e.g. disk save/load I/O);
             * stop this catch-up pass without overwriting the rebased clock. */
            stalled = false;
            break;
        }
        uint32_t stepped = inq_tick_clock_advance(&ctx->clock, rem_ns);
        ctx->last_clock_ns = tick_time_ns;
        if (ctx->last_event_ns < tick_time_ns) ctx->last_event_ns = tick_time_ns;
        if (stepped > 0u) {
            if (ctx->world) {
                inq_world_step(ctx->world, ctx->cfg->width, ctx->cfg->height);
                if (ctx->eternal) {
                    bool just_fell = false, vdirty = false;
                    if (!inq_eternal_world_sync_tick(ctx->world, ctx->eternal,
                            ctx->eternal_vault, &ctx->eternal_rt, &just_fell, &vdirty))
                        fputs("inquisitorport: Eternal tick sync failed\n", stderr);
                    if (just_fell) {
                        ctx->has_quicksave = ctx->has_world_quicksave =
                            ctx->has_quicksave_eternal_vault = false;
                        inq_world_save_free(&ctx->quicksave_world);
                        struct inq_eternal_vault committed;
                        if (read_eternal_vault(ctx, &committed)) {
                            (void)inq_eternal_vault_record_martyr(
                                &committed, ctx->eternal, "Slain in combat");
                            *ctx->eternal_vault = committed;
                            ctx->eternal_vault_dirty = true;
                            save_eternal_vault(ctx);
                        }
                        persist_fallen_world_to_disk(ctx);
                    }
                    if (vdirty && !just_fell) ctx->eternal_vault_dirty = true;
                }
                (void)apply_world_ui_action(ctx, tick_time_ns);
                poll_world_act_banner(ctx, tick_time_ns);
            } else {
                inq_sim_step(&ctx->sim);
            }
            ctx->ticks_executed++;
            steps_done++;
        }
    }
    if (stalled && ctx->pacer.mode != INQ_PACE_EVENT_ONLY &&
        !tick_limit_reached(ctx) &&
        ctx->last_clock_ns < target_ns) {
        ctx->last_clock_ns = target_ns;
        ctx->clock.accum_sub_ns = 0u;
    }
    if (ctx->last_event_ns < ctx->last_clock_ns) {
        ctx->last_event_ns = ctx->last_clock_ns;
    }
    if (ctx->pacer.mode != INQ_PACE_EVENT_ONLY) {
        sync_pacer_next_tick(ctx, ctx->last_clock_ns);
    }
}

static void border_panel_point(const struct inq_display_layout *l,
                               const struct inq_side_borders *sb,
                               enum inq_display_region r, double px, double py,
                               double *x, double *y)
{
    const struct inq_rect_i32 rect = r == INQ_REGION_LEFT ? l->left : l->right;
    *x = (px - rect.x) * sb->panel_w / (rect.w ? rect.w : 1u);
    *y = (py - rect.y) * sb->panel_h / (rect.h ? rect.h : 1u);
}

static void on_interactive_event(const void *ev_ptr, void *opaque)
{
    struct interactive_ctx *ctx = (struct interactive_ctx *)opaque;
    if (!ctx) return;
    ctx->has_pending_visual = false;
    if (!ev_ptr || tick_limit_reached(ctx) || ctx->quit_requested) return;
    uint64_t now_ns = inq_monotonic_ns();
    uint64_t ev_ns = inq_platform_event_time_ns(ev_ptr, now_ns);
    if (ev_ns < ctx->last_clock_ns) ev_ns = ctx->last_clock_ns;
    if (ev_ns < ctx->last_event_ns) ev_ns = ctx->last_event_ns;

    ctx->last_event_ns = ev_ns;
    uint64_t pre_ev_ns = (ev_ns > 0u) ? (ev_ns - 1u) : 0u;
    advance_clock_to(ctx, pre_ev_ns);
    if (tick_limit_reached(ctx)) return;
    flush_due_input_timers(ctx, pre_ev_ns);
    if (tick_limit_reached(ctx)) return;
    if (ev_ns < ctx->last_clock_ns) ev_ns = ctx->last_clock_ns;
    if (ev_ns < ctx->last_event_ns) ev_ns = ctx->last_event_ns;
    uint64_t tick = ctx->world ? ctx->world->tick : ctx->sim.tick;
    const SDL_Event *sdl_ev = ev_ptr;
    if (sdl_ev->type == SDL_WINDOWEVENT &&
        (sdl_ev->window.event == SDL_WINDOWEVENT_SIZE_CHANGED ||
         sdl_ev->window.event == SDL_WINDOWEVENT_RESIZED ||
         sdl_ev->window.event == SDL_WINDOWEVENT_EXPOSED ||
         sdl_ev->window.event == SDL_WINDOWEVENT_DISPLAY_CHANGED)) {
        sync_input_viewport(ctx);
        update_side_borders(ctx);
    }
    if (inq_platform_keydown_fkey(sdl_ev) == 8 && !(sdl_ev->key.keysym.mod & KMOD_SHIFT)) {
        ctx->cfg->enhanced_gfx = !ctx->cfg->enhanced_gfx;
        apply_display_opts_and_save(ctx, INQ_SETTINGS_FIELD_ENHANCED_GFX);
        fprintf(stderr, "Enhanced Graphics: %s\n",
                ctx->cfg->enhanced_gfx ? "On" : "Off");
        return;
    }
    if (ctx->world && !(ctx->frontend && inq_frontend_is_open(ctx->frontend)) &&
        sdl_ev->type == SDL_KEYDOWN && !sdl_ev->key.repeat) {
        SDL_Keycode key = sdl_ev->key.keysym.sym;
        if (ctx->ui_screen == 12 && ctx->eternal && ctx->eternal_vault &&
            (key == SDLK_LEFT || key == SDLK_RIGHT || key == SDLK_UP || key == SDLK_DOWN ||
             key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_SPACE || key == SDLK_ESCAPE)) {
            enum inq_hub_key hub_key = key == SDLK_LEFT ? INQ_HUB_KEY_LEFT :
                key == SDLK_RIGHT ? INQ_HUB_KEY_RIGHT : key == SDLK_UP ? INQ_HUB_KEY_UP :
                key == SDLK_DOWN ? INQ_HUB_KEY_DOWN : key == SDLK_ESCAPE ? INQ_HUB_KEY_CLOSE :
                INQ_HUB_KEY_CONFIRM;
            bool close = false, dirty = false;
            struct hub_snapshot *snapshot = hub_snapshot_create(ctx);
            if (!snapshot) {
                inq_pacer_mark_dirty(&ctx->pacer);
                return;
            }
            (void)inq_eternal_hub_key(&ctx->eternal_hub_ui, ctx->world, ctx->eternal,
                ctx->eternal_vault, &ctx->eternal_rt, hub_key, &close, &dirty);
            hub_snapshot_finish(ctx, snapshot, dirty);
            if (close) ctx->ui_screen = 0;
            inq_pacer_mark_dirty(&ctx->pacer);
            return;
        }
        if (ctx->ui_screen == 13 && (key == SDLK_ESCAPE || key == SDLK_UP || key == SDLK_DOWN)) {
            if (key == SDLK_ESCAPE) ctx->ui_screen = 0;
            else ctx->eternal_hub_ui.bestiary_scroll = clamp_i32_local(
                ctx->eternal_hub_ui.bestiary_scroll + (key == SDLK_UP ? -1 : 1), 0, 63);
            inq_pacer_mark_dirty(&ctx->pacer);
            return;
        }
        if (key == SDLK_F7 || (key == SDLK_F8 && (sdl_ev->key.keysym.mod & KMOD_SHIFT))) {
            toggle_screen(ctx, key == SDLK_F8 ? 13 : (ctx->eternal ? 12 : 13));
            mark_dirty_if_visual_changed(ctx);
            return;
        }
        if (key == SDLK_m && (sdl_ev->key.keysym.mod & KMOD_SHIFT) && ctx->ui_screen == 0) {
            ctx->world->corner_minimap_open = !ctx->world->corner_minimap_open;
            mark_dirty_if_visual_changed(ctx);
            return;
        }
        if ((sdl_ev->key.keysym.mod & KMOD_SHIFT) && ctx->ui_screen == 0 &&
            (key == SDLK_v || key == SDLK_r)) {
            if (key == SDLK_v) {
                if (!ctx->manual_paused && !ctx->world->dlg.active &&
                    !(ctx->frontend && inq_frontend_is_open(ctx->frontend)))
                    (void)inq_world_pickup_nearby(ctx->world, 140);
            }
            else ctx->world->radial_wheel_open = !ctx->world->radial_wheel_open;
            inq_pacer_mark_dirty(&ctx->pacer);
            return;
        }
    }
    if (sdl_ev->type == SDL_KEYDOWN || sdl_ev->type == SDL_KEYUP)
        if (sdl_ev->key.keysym.sym == SDLK_LALT || sdl_ev->key.keysym.sym == SDLK_RALT)
            inq_pacer_mark_dirty(&ctx->pacer);
    enum inq_display_hotkey hk = inq_platform_display_hotkey(ev_ptr);
    if (hk == INQ_HOTKEY_CYCLE_STYLE) {
        handle_border_action(ctx, INQ_BORDER_ACT_CYCLE_STYLE, ev_ns);
        return;
    }
    if (hk == INQ_HOTKEY_TOGGLE_STRETCH) {
        ctx->cfg->stretch_fill = !ctx->cfg->stretch_fill;
        apply_display_opts_and_save(ctx, INQ_SETTINGS_FIELD_STRETCH_FILL);
        return;
    }
    if (hk == INQ_HOTKEY_CYCLE_BORDERS) {
        handle_border_action(ctx, INQ_BORDER_ACT_CYCLE_BORDERS, ev_ns);
        return;
    }
    if (hk == INQ_HOTKEY_TOGGLE_FULLSCREEN) {
        if (!ctx->static_menu_mode) {
            ctx->cfg->fullscreen = !ctx->cfg->fullscreen;
            if (!inq_window_set_mode(ctx->win, ctx->cfg->width, ctx->cfg->height,
                                     ctx->cfg->fullscreen))
                ctx->cfg->fullscreen = !ctx->cfg->fullscreen;
            else
                apply_display_opts_and_save(ctx, INQ_SETTINGS_FIELD_FULLSCREEN);
        }
        return;
    }
    if (hk == INQ_HOTKEY_SCREENSHOT) {
        char spath[768];
        if (ctx->has_save_dir && ctx->save_dir[0])
            (void)snprintf(spath, sizeof spath, "%s/shot-%llu.ppm", ctx->save_dir,
                           (unsigned long long)ev_ns);
        else
            (void)snprintf(spath, sizeof spath, "/srv/storage/tmp/inquisitor-shot-%llu.ppm",
                           (unsigned long long)ev_ns);
        (void)inq_renderer_dump_presented_ppm(ctx->ren, 0, 0, spath);
        return;
    }
    struct inq_pointer_ev pev;
    if (inq_platform_extract_pointer_event(ev_ptr, &pev)) {
        if (pev.kind == INQ_PTR_FOCUS_LOST) {
            ctx->side_presses = (struct inq_side_presses){0};
            bool sch = false;
            int8_t sdx = 0, sdy = 0;
            inq_side_borders_cancel(&ctx->borders, &sch, &sdx, &sdy);
            if (sch || ctx->border_stick_moving) emit_border_move(ctx, 0, 0, ev_ns);
        } else {
            if (pev.is_synthetic) return;
            bool was_visible = ctx->side_borders_visible;
            sync_input_viewport(ctx);
            struct inq_display_layout layout;
            if (inq_renderer_get_layout(ctx->ren, &layout)) {
                double pw = layout.game.h ? (double)layout.left.w * 600.0 / layout.game.h : 0.0;
                int32_t panel_w = pw < 96.0 ? 96 : pw > 180.0 ? 180 : (int32_t)(pw + 0.5);
                if (layout.borders_visible != was_visible ||
                    (layout.borders_visible && ctx->borders.panel_w != panel_w))
                    update_side_borders(ctx);
                if (pev.kind == INQ_PTR_MOUSE_MOVE || pev.kind == INQ_PTR_MOUSE_DOWN ||
                    pev.kind == INQ_PTR_MOUSE_UP) {
                    struct inq_display_point pt = inq_display_hit_window(&layout, pev.x, pev.y);
                    bool down = pev.kind == INQ_PTR_MOUSE_DOWN, up = pev.kind == INQ_PTR_MOUSE_UP;
                    bool to_game = (down || up) ?
                        inq_display_mouse_deliver(&ctx->side_presses, pev.button, down,
                                                  layout.borders_visible, pt.region) :
                        (pt.region == INQ_REGION_GAME || ctx->side_presses.game != 0u);
                    if (layout.borders_visible &&
                        (pt.region == INQ_REGION_LEFT || pt.region == INQ_REGION_RIGHT ||
                         ctx->side_presses.separate != 0u || ctx->borders.stick_active ||
                         ctx->borders.pressed_side >= 0)) {
                        enum inq_display_region r =
                            (pt.region == INQ_REGION_LEFT || pt.region == INQ_REGION_RIGHT) ? pt.region :
                            (ctx->borders.stick_active || ctx->borders.pressed_side == 0) ?
                            INQ_REGION_LEFT : INQ_REGION_RIGHT;
                        double lx, ly;
                        enum inq_border_action act = INQ_BORDER_ACT_NONE;
                        bool sch = false;
                        int8_t sdx = 0, sdy = 0;
                        border_panel_point(&layout, &ctx->borders, r, pev.x, pev.y, &lx, &ly);
                        (void)inq_side_borders_pointer_mouse(&ctx->borders, r, lx, ly, down, up,
                                                             &act, &sch, &sdx, &sdy);
                        if (sch) emit_border_move(ctx, sdx, sdy, ev_ns);
                        if (act != INQ_BORDER_ACT_NONE) handle_border_action(ctx, act, ev_ns);
                        else if (sch || ctx->borders.stick_active) mark_dirty_if_visual_changed(ctx);
                    }
                    if (!to_game) return;
                    struct inq_raw_event raw = {0};
                    raw.kind = down ? INQ_RAW_MOUSE_DOWN : up ? INQ_RAW_MOUSE_UP : INQ_RAW_MOUSE_MOVE;
                    raw.tick = tick;
                    raw.now_ms = ev_ns / UINT64_C(1000000);
                    raw.mods = pev.shift ? INQ_MOD_SHIFT : 0u;
                    raw.code = pev.button == 1u ? INQ_MOUSE_LEFT : pev.button == 2u ? INQ_MOUSE_MIDDLE :
                               pev.button == 3u ? INQ_MOUSE_RIGHT : 0u;
                    double gx = layout.game_w > 0 ? pt.game_x / layout.game_w : 0.0;
                    double gy = layout.game_h > 0 ? pt.game_y / layout.game_h : 0.0;
                    raw.x = layout.game.x + (int32_t)llround(gx * layout.game.w);
                    raw.y = layout.game.y + (int32_t)llround(gy * layout.game.h);
                    if (layout.game.w && raw.x >= layout.game.x + (int32_t)layout.game.w)
                        raw.x = layout.game.x + (int32_t)layout.game.w - 1;
                    if (layout.game.h && raw.y >= layout.game.y + (int32_t)layout.game.h)
                        raw.y = layout.game.y + (int32_t)layout.game.h - 1;
                    (void)inq_input_push_raw(ctx->router, &raw);
                    if (ctx->frontend)
                        inq_frontend_set_ime_preedit(ctx->frontend, inq_input_ime_preedit(ctx->router));
                    drain_input_cmds(ctx, ev_ns);
                    return;
                }
                if (pev.kind == INQ_PTR_TOUCH_DOWN || pev.kind == INQ_PTR_TOUCH_MOVE ||
                    pev.kind == INQ_PTR_TOUCH_UP) {
                    struct inq_display_point pt = inq_display_hit_normalized(&layout, pev.nx, pev.ny);
                    enum inq_border_touch_phase phase = pev.kind == INQ_PTR_TOUCH_DOWN ? INQ_BORDER_TOUCH_DOWN :
                        pev.kind == INQ_PTR_TOUCH_MOVE ? INQ_BORDER_TOUCH_MOVE : INQ_BORDER_TOUCH_UP;
                    if (layout.borders_visible &&
                        (pt.region == INQ_REGION_LEFT || pt.region == INQ_REGION_RIGHT ||
                         (!ctx->borders.stick_is_mouse && ctx->borders.stick_active &&
                          ctx->borders.stick_touch_id == pev.touch_id && ctx->borders.stick_finger_id == pev.finger_id) ||
                         (!ctx->borders.pressed_is_mouse && ctx->borders.pressed_side >= 0 &&
                          ctx->borders.pressed_tid == pev.touch_id && ctx->borders.pressed_fid == pev.finger_id))) {
                        enum inq_display_region r = (pt.region == INQ_REGION_RIGHT ||
                            (!ctx->borders.stick_active && ctx->borders.pressed_side == 1)) ?
                            INQ_REGION_RIGHT : INQ_REGION_LEFT;
                        double lx, ly;
                        enum inq_border_action act = INQ_BORDER_ACT_NONE;
                        bool sch = false;
                        int8_t sdx = 0, sdy = 0;
                        border_panel_point(&layout, &ctx->borders, r, pev.nx * layout.window_w,
                                           pev.ny * layout.window_h, &lx, &ly);
                        if (inq_side_borders_pointer_touch(&ctx->borders, pev.touch_id, pev.finger_id,
                                                           r, lx, ly, phase, &act, &sch, &sdx, &sdy)) {
                            if (sch) emit_border_move(ctx, sdx, sdy, ev_ns);
                            if (act != INQ_BORDER_ACT_NONE) handle_border_action(ctx, act, ev_ns);
                            else mark_dirty_if_visual_changed(ctx);
                            return;
                        }
                    }
                    if (pev.kind == INQ_PTR_TOUCH_DOWN && pt.region != INQ_REGION_GAME) return;
                    double lx = (layout.game.x + (layout.game_w > 0 ? pt.game_x / layout.game_w : 0.0) *
                                 layout.game.w) / (layout.window_w > 0 ? layout.window_w : 1.0);
                    double ly = (layout.game.y + (layout.game_h > 0 ? pt.game_y / layout.game_h : 0.0) *
                                 layout.game.h) / (layout.window_h > 0 ? layout.window_h : 1.0);
                    struct inq_raw_event raw = {0};
                    raw.kind = pev.kind == INQ_PTR_TOUCH_DOWN ? INQ_RAW_TOUCH_DOWN :
                               pev.kind == INQ_PTR_TOUCH_MOVE ? INQ_RAW_TOUCH_MOVE : INQ_RAW_TOUCH_UP;
                    raw.tick = tick;
                    raw.now_ms = ev_ns / UINT64_C(1000000);
                    raw.has_touch_norm = true;
                    raw.touch_id = pev.touch_id;
                    raw.finger_id = pev.finger_id;
                    raw.touch_x_q16 = (uint16_t)llround(fmin(fmax(lx, 0.0), 1.0) * 65535.0);
                    raw.touch_y_q16 = (uint16_t)llround(fmin(fmax(ly, 0.0), 1.0) * 65535.0);
                    (void)inq_input_push_raw(ctx->router, &raw);
                    drain_input_cmds(ctx, ev_ns);
                    return;
                }
            }
        }
    }
    sync_input_viewport(ctx);
    (void)inq_input_feed_sdl_event(ctx->router, ev_ptr, tick,
                                   ev_ns / UINT64_C(1000000));
    if (ctx->frontend)
        inq_frontend_set_ime_preedit(ctx->frontend, inq_input_ime_preedit(ctx->router));
    drain_input_cmds(ctx, ev_ns);
}

#define INQ_G3X5(r0, r1, r2, r3, r4) \
    ((uint16_t)(((r0) << 12) | ((r1) << 9) | ((r2) << 6) | ((r3) << 3) | (r4)))

static void draw_ui_label(struct inq_scene *scene, uint8_t layer, int32_t y_sort_key,
                          int32_t x, int32_t y, uint32_t scale,
                          const char *text, struct inq_rgba8 color)
{
    static const uint16_t glyphs[26] = {
        INQ_G3X5(2, 5, 7, 5, 5), /* A */
        INQ_G3X5(6, 5, 6, 5, 6), /* B */
        INQ_G3X5(3, 4, 4, 4, 3), /* C */
        INQ_G3X5(6, 5, 5, 5, 6), /* D */
        INQ_G3X5(7, 4, 6, 4, 7), /* E */
        INQ_G3X5(7, 4, 6, 4, 4), /* F */
        INQ_G3X5(3, 4, 5, 5, 3), /* G */
        INQ_G3X5(5, 5, 7, 5, 5), /* H */
        INQ_G3X5(7, 2, 2, 2, 7), /* I */
        INQ_G3X5(3, 1, 1, 5, 2), /* J */
        INQ_G3X5(5, 5, 6, 5, 5), /* K */
        INQ_G3X5(4, 4, 4, 4, 7), /* L */
        INQ_G3X5(5, 7, 7, 5, 5), /* M */
        INQ_G3X5(7, 5, 5, 5, 5), /* N */
        INQ_G3X5(2, 5, 5, 5, 2), /* O */
        INQ_G3X5(6, 5, 6, 4, 4), /* P */
        INQ_G3X5(2, 5, 5, 7, 1), /* Q */
        INQ_G3X5(6, 5, 6, 5, 5), /* R */
        INQ_G3X5(3, 4, 2, 1, 6), /* S */
        INQ_G3X5(7, 2, 2, 2, 2), /* T */
        INQ_G3X5(5, 5, 5, 5, 7), /* U */
        INQ_G3X5(5, 5, 5, 5, 2), /* V */
        INQ_G3X5(5, 5, 7, 7, 5), /* W */
        INQ_G3X5(5, 5, 2, 5, 5), /* X */
        INQ_G3X5(5, 5, 2, 2, 2), /* Y */
        INQ_G3X5(7, 1, 2, 4, 7)  /* Z */
    };
    static bool atlas_ready = false;
    static uint8_t atlas_rgba[78u * 5u * 4u];
    if (!atlas_ready) {
        memset(atlas_rgba, 0, sizeof atlas_rgba);
        for (uint32_t g = 0u; g < 26u; ++g) {
            uint16_t bits = glyphs[g];
            for (uint32_t row = 0u; row < 5u; ++row) {
                uint32_t rbits = (uint32_t)((bits >> ((4u - row) * 3u)) & 7u);
                for (uint32_t col = 0u; col < 3u; ++col) {
                    if (((rbits >> (2u - col)) & 1u) != 0u) {
                        size_t off = ((size_t)row * 78u + (size_t)(g * 3u + col)) * 4u;
                        atlas_rgba[off + 0u] = 255u;
                        atlas_rgba[off + 1u] = 255u;
                        atlas_rgba[off + 2u] = 255u;
                        atlas_rgba[off + 3u] = 255u;
                    }
                }
            }
        }
        atlas_ready = true;
    }
    if (!scene || !text || scale == 0u) return;
    struct inq_surface_view atlas = { atlas_rgba, 78u, 5u, 78u * 4u, 0u };
    int32_t cx = x;
    for (size_t i = 0u; text[i] != '\0'; ++i) {
        char ch = text[i];
        if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 'a' + 'A');
        if (ch >= 'A' && ch <= 'Z') {
            int32_t gi = (int32_t)(ch - 'A');
            struct inq_rect_i32 src = { gi * 3, 0, 3u, 5u };
            struct inq_rect_i32 dst = { cx, y, 3u * scale, 5u * scale };
            (void)inq_scene_push_sprite(scene, layer, y_sort_key, atlas, src, dst, color, false);
        }
        cx += (int32_t)(4u * scale);
    }
}

static void render_overlay_menu(struct inq_scene *scene, int32_t vw, int32_t vh,
                                const struct visual_snapshot *vis,
                                uint8_t layer, int32_t base_sort)
{
    struct menu_layout ml;
    compute_menu_layout(vw, vh, &ml);
    (void)inq_scene_push_rect(scene, layer, base_sort + 0,
                              (struct inq_rect_i32){ ml.px, ml.py, (uint32_t)ml.pw, (uint32_t)ml.ph },
                              (struct inq_rgba8){ 22u, 20u, 30u, 230u });
    static const char *const tab_labels[5] = { "INV", "JRN", "MAP", "CHR", "SPL" };
    static const char *const screen_titles[6] = {
        "PAUSED", "INVENTORY", "JOURNAL", "MAP", "CHARACTER", "SPELLS"
    };
    for (int32_t t = 0; t < 5; ++t) {
        bool active_tab = ((t + 1) == vis->ui_screen);
        struct inq_rgba8 tc = active_tab
            ? (struct inq_rgba8){ 210u, 170u, 65u, 255u }
            : (struct inq_rgba8){ 55u, 52u, 68u, 255u };
        int32_t tx = ml.tab_x + t * ml.tab_step;
        (void)inq_scene_push_rect(scene, layer, base_sort + 1,
                                  (struct inq_rect_i32){ tx, ml.tab_y, (uint32_t)ml.tab_w, (uint32_t)ml.tab_h }, tc);
        struct inq_rgba8 lcol = active_tab
            ? (struct inq_rgba8){ 20u, 18u, 24u, 255u }
            : (struct inq_rgba8){ 225u, 222u, 232u, 255u };
        draw_ui_label(scene, layer, base_sort + 2, tx + (ml.tab_w - 22) / 2, ml.tab_y + 3, 2u,
                      tab_labels[t], lcol);
    }
    const char *hdr = (vis->ui_screen >= 1 && vis->ui_screen <= 5)
        ? screen_titles[vis->ui_screen]
        : (vis->static_menu_mode ? "MENU" : screen_titles[0]);
    draw_ui_label(scene, layer, base_sort + 2, ml.row_x, ml.tab_y + ml.tab_h + 3, 2u,
                  hdr, (struct inq_rgba8){ 235u, 220u, 175u, 255u });
    static const char *const screen_entries[5][8] = {
        { "IRON SWORD", "OAK SHIELD", "CHAIN HAUBERK", "HEAL POTION",
          "MANA VIAL", "WAX TORCH", "CRYPT KEY", "HOLY RELIC" },
        { "HILLBRANDT", "HERESY TRIAL", "WITNESS NOTE", "ABBEY CRYPT",
          "WATCH REPORT", "SEALED WRIT", "BLOOD OMEN", "INQUISITION" },
        { "TOWN SQUARE", "CATHEDRAL", "TAVERN", "SOUTH GATE",
          "GRAVEYARD", "CASTLE KEEP", "MILL ROAD", "DARK WOODS" },
        { "PARTY ATTACK", "PARTY FOLLOW", "PARTY GUARD", "PARTY HOLD",
          "PALADIN", "PRIEST", "THIEF", "BACK TO MENU" },
        { "SMITE", "MEND WOUND", "SANCTUARY", "PURIFY",
          "BLESSING", "LIGHTNING", "HOLY FIRE", "BANISH" }
    };
    const char *row_labels[4] = {
        !vis->static_menu_mode ? "RESUME" : "INVENTORY",
        "NEXT TAB",
        "QUICKSAVE",
        "QUIT"
    };
    if (vis->ui_screen >= 1 && vis->ui_screen <= 5) {
        int32_t base = menu_scroll_row(vis->scroll_offset);
        for (int32_t r = 0; r < 4; ++r) {
            row_labels[r] = screen_entries[vis->ui_screen - 1][base + r];
        }
    }
    for (int32_t r = 0; r < 4; ++r) {
        bool selected = (r == vis->ui_menu_index);
        struct inq_rgba8 rc = selected
            ? ((vis->ui_confirm_count & 1u)
                   ? (struct inq_rgba8){ 230u, 190u, 70u, 255u }
                   : (struct inq_rgba8){ 185u, 130u, 50u, 255u })
            : (struct inq_rgba8){ 52u, 48u, 64u, 255u };
        int32_t ry = ml.row_top + r * ml.row_step;
        (void)inq_scene_push_rect(scene, layer, base_sort + 2,
                                  (struct inq_rect_i32){ ml.row_x, ry, (uint32_t)ml.row_w, (uint32_t)ml.row_h }, rc);
        struct inq_rgba8 tcol = selected
            ? (struct inq_rgba8){ 20u, 18u, 24u, 255u }
            : (struct inq_rgba8){ 225u, 222u, 232u, 255u };
        draw_ui_label(scene, layer, base_sort + 3, ml.row_x + 12, ry + (ml.row_h - 10) / 2, 2u,
                      row_labels[r], tcol);
    }
    int32_t panel_bottom = ml.py + ml.ph;
    int32_t mbar_top = (ml.row_top < panel_bottom) ? ml.row_top : ml.py;
    int32_t mbar_avail = panel_bottom - mbar_top;
    int32_t mbar_h = (mbar_avail >= 16) ? 16 : ((mbar_avail > 0) ? mbar_avail : 1);
    int32_t mbar_span = (mbar_avail > mbar_h) ? (mbar_avail - mbar_h) : 0;
    int32_t scroll = clamp_i32_local(vis->scroll_offset, -120, 120);
    int32_t mbar_y = mbar_top + (mbar_span * (scroll + 120)) / 240;
    int32_t mbar_w = (ml.pw >= 10) ? 6 : ((ml.pw > 0) ? ml.pw : 1);
    int32_t mbar_x = (ml.pw >= 10) ? (ml.px + ml.pw - 10) : ml.px;
    (void)inq_scene_push_rect(scene, layer, base_sort + 3,
                              (struct inq_rect_i32){ mbar_x, mbar_y, (uint32_t)mbar_w, (uint32_t)mbar_h },
                              (struct inq_rgba8){ 160u, 190u, 220u, 255u });
}

struct world_overlay_ctx {
    int32_t vw;
    int32_t vh;
    const struct visual_snapshot *vis;
};

static void render_world_overlay_cb(struct inq_scene *scene, void *opaque)
{
    const struct world_overlay_ctx *ov = (const struct world_overlay_ctx *)opaque;
    if (ov->vis->paused && ov->vis->ui_screen == 0)
        render_overlay_menu(scene, ov->vw, ov->vh, ov->vis, 3u, 40);
}

static void fill_ui_focus(const struct visual_snapshot *vis, struct inq_world_ui_focus *out)
{
    memset(out, 0, sizeof *out);
    out->controller_active = (vis->active_source == (uint8_t)INQ_INPUT_CONTROLLER);
    out->touch_active = (vis->active_source == (uint8_t)INQ_INPUT_TOUCH) && !vis->paused;
    out->side_borders_active = vis->borders_visible;
    out->ui_screen = vis->ui_screen;
    out->scroll_offset = vis->scroll_offset;
    out->focus_col = vis->ui_focus_col;
    out->focus_row = vis->ui_focus_row;
    out->drag_active = vis->drag_active;
    out->drag_x = vis->drag_x;
    out->drag_y = vis->drag_y;
    memcpy(out->drag_label, vis->drag_label, sizeof out->drag_label);
    out->drag_label[sizeof out->drag_label - 1u] = '\0';
}

static void render_scene_content(struct inq_scene *scene, const struct inq_settings *cfg,
                                 struct interactive_ctx *ctx, const struct visual_snapshot *vis)
{
    if (vis->ui_screen == 8 && ctx->video_player) {
        struct inq_video_frame vf;
        if (inq_video_current_frame(ctx->video_player, &vf)) {
            inq_scene_init(scene, (struct inq_rgba8){ 0u, 0u, 0u, 255u });
            struct inq_rect_i32 dst = {0};
            if (inq_render_calc_aspect_fit(vf.w, vf.h, cfg->width, cfg->height, &dst)) {
                struct inq_surface_view surface = {vf.rgba, vf.w, vf.h, vf.stride_bytes, 0u};
                (void)inq_scene_push_sprite(scene, 3u, 0, surface,
                                           (struct inq_rect_i32){0, 0, vf.w, vf.h}, dst,
                                           (struct inq_rgba8){255u, 255u, 255u, 255u}, false);
            }
            if (ctx->world) {
                struct inq_world_ui_focus focus;
                fill_ui_focus(vis, &focus);
                if (vis->video_paused)
                    inq_world_render_cutscene_paused(scene, ctx->world, cfg->width, cfg->height);
                inq_world_render_input_overlay(scene, ctx->world, cfg->width, cfg->height, &focus);
            }
            return;
        }
    }
    if (ctx->frontend && inq_frontend_is_open(ctx->frontend)) {
        inq_frontend_render(ctx->frontend, scene, cfg->width, cfg->height,
                            vis->cursor_visible ? vis->cursor_x : -1,
                            vis->cursor_visible ? vis->cursor_y : -1);
        return;
    }
    if (ctx->world) {
        struct inq_world_ui_focus focus;
        fill_ui_focus(vis, &focus);
        sync_world_presentation(ctx);
        if (ctx->gpu_preupload_world != ctx->world ||
            ctx->gpu_preupload_level_gen != ctx->world->level_gen) {
            ctx->gpu_preupload_world = ctx->world;
            ctx->gpu_preupload_level_gen = ctx->world->level_gen;
            ctx->gpu_scene_preuploaded = false;
        }
        if (!ctx->gpu_scene_preuploaded && inq_renderer_is_gpu_scene_active(ctx->ren) &&
            !ctx->dump_frame_path && !ctx->dump_presented_path) {
            struct inq_surface_view views[32];
            inq_world_prewarm_sprites_async(ctx->world, cfg->width, cfg->height, 64u);
            size_t count = inq_world_pump_prewarm(ctx->world, 32u, views, 32u);
            if (count) {
                (void)inq_renderer_preupload_sprites(ctx->ren, views, count);
                ctx->gpu_scene_preuploaded = true;
            }
        }
        struct world_overlay_ctx ov = { (int32_t)cfg->width, (int32_t)cfg->height, vis };
        bool saved_loot = ctx->world->loot_labels_toggle;
        ctx->world->loot_labels_toggle |= !ctx->dump_frame_path && !ctx->dump_presented_path &&
                                          (SDL_GetModState() & KMOD_ALT) != 0;
        inq_world_render_scene(scene, ctx->world, cfg->width, cfg->height,
                               vis->cursor_x, vis->cursor_y,
                               vis->ui_screen, vis->paused, vis->scroll_offset,
                               render_world_overlay_cb, &ov);
        ctx->world->loot_labels_toggle = saved_loot;
        if (vis->ui_screen == 12 && ctx->eternal && ctx->eternal_vault)
            inq_eternal_hub_render(scene, ctx->world, cfg->width, cfg->height,
                                   &ctx->eternal_hub_ui, ctx->eternal, ctx->eternal_vault);
        if (vis->ui_screen == 13)
            inq_bestiary_respec_render(scene, ctx->world, cfg->width, cfg->height,
                                       &ctx->eternal_hub_ui, ctx->eternal);
        if (ctx->eternal && vis->ui_screen == 0)
            inq_world_render_eternal_badge(scene, ctx->world, cfg->width, cfg->height,
                                           ctx->eternal);
        inq_world_render_input_overlay(scene, ctx->world, cfg->width, cfg->height, &focus);
        return;
    }
    int32_t vw = (int32_t)cfg->width;
    int32_t vh = (int32_t)cfg->height;
    inq_scene_init(scene, (struct inq_rgba8){ 16u, 14u, 20u, 255u });

    for (uint32_t i = 0u; i < INQ_SIM_ACTOR_COUNT; ++i) {
        uint32_t sz = (i == 0u) ? 48u : 32u;
        struct inq_rgba8 col = (i == 0u)
            ? (struct inq_rgba8){ (ctx->sim.actors[0].flags & 4u) ? 220u : 180u, 60u, 40u, 255u }
            : (i <= 3u ? (struct inq_rgba8){ 60u, 130u, 200u, 255u }
                       : (struct inq_rgba8){ 175u, (ctx->sim.actors[i].flags & 8u) ? 80u : 130u, 55u, 255u });
        (void)inq_scene_push_rect(scene, 0u, vis->ay[i],
                                  (struct inq_rect_i32){ vis->ax[i], vis->ay[i], sz, sz }, col);
        int32_t hp_y = (vis->ay[i] >= 5) ? (vis->ay[i] - 5) : 0;
        if (vis->hp[i] > 0) {
            int64_t scaled = ((int64_t)vis->hp[i] * (int64_t)sz) / 200;
            uint32_t hp_w = (scaled < 4) ? 4u
                          : ((scaled > (int64_t)sz) ? sz : (uint32_t)scaled);
            (void)inq_scene_push_rect(scene, 0u, vis->ay[i] + 1,
                                      (struct inq_rect_i32){ vis->ax[i], hp_y, hp_w, 3u },
                                      (struct inq_rgba8){ 70u, 210u, 90u, 255u });
        } else {
            (void)inq_scene_push_rect(scene, 0u, vis->ay[i] + 1,
                                      (struct inq_rect_i32){ vis->ax[i], hp_y, sz, 3u },
                                      (struct inq_rgba8){ 110u, 35u, 35u, 255u });
        }
    }

    int32_t bar_y = (vh > 40) ? (vh - 40) : 0;
    (void)inq_scene_push_rect(scene, 1u, 0,
                              (struct inq_rect_i32){ 0, bar_y, (uint32_t)vw, 40u },
                              (struct inq_rgba8){ 26u, 22u, 30u, 220u });
    for (uint32_t s = 0u; s < 10u; ++s) {
        int32_t sx = 12 + (int32_t)(s * 24u);
        if (sx + 20 > vw - 18) break;
        struct inq_rgba8 scol = (s == vis->hotbar_slot)
            ? (struct inq_rgba8){ 230u, 180u, 50u, 255u }
            : (struct inq_rgba8){ 70u, 65u, 80u, 255u };
        (void)inq_scene_push_rect(scene, 1u, 1,
                                  (struct inq_rect_i32){ sx, bar_y + 9, 20u, 22u }, scol);
    }
    if (vw >= 340) {
        struct inq_rgba8 stance_cols[5] = {
            { 90u, 90u, 100u, 255u },
            { 200u, 60u, 60u, 255u },
            { 70u, 160u, 220u, 255u },
            { 80u, 180u, 90u, 255u },
            { 200u, 170u, 60u, 255u }
        };
        uint32_t si = (vis->party_stance <= 4u) ? vis->party_stance : 0u;
        (void)inq_scene_push_rect(scene, 1u, 1,
                                  (struct inq_rect_i32){ 260, bar_y + 9, 44u, 22u },
                                  stance_cols[si]);
        if (vis->ui_screen > 0 && vw >= 420) {
            (void)inq_scene_push_rect(scene, 1u, 1,
                                      (struct inq_rect_i32){ 314, bar_y + 9, 64u, 22u },
                                      (struct inq_rgba8){ 110u, (uint8_t)(80u + vis->ui_screen * 25), 190u, 255u });
        }
        (void)inq_scene_push_rect(scene, 1u, 1,
                                  (struct inq_rect_i32){ vw - 36, bar_y + 12, 16u, 16u },
                                  (vis->quicksave_flash & 1u)
                                      ? (struct inq_rgba8){ 100u, 220u, 140u, 255u }
                                      : (struct inq_rgba8){ 55u, 52u, 62u, 255u });
    }

    int32_t track_y = (vh > 16) ? 8 : 0;
    int32_t track_h = (vh > 64) ? (vh - 64) : ((vh > track_y) ? (vh - track_y) : 1);
    int32_t track_x = (vw > 12) ? (vw - 12) : 0;
    uint32_t track_w = (vw >= 8) ? 8u : ((vw > 0) ? (uint32_t)vw : 1u);
    (void)inq_scene_push_rect(scene, 1u, 1,
                              (struct inq_rect_i32){ track_x, track_y, track_w, (uint32_t)track_h },
                              (struct inq_rgba8){ 36u, 33u, 44u, 220u });
    int32_t thumb_h = (track_h >= 20) ? 20 : track_h;
    int32_t thumb_span = (track_h > thumb_h) ? (track_h - thumb_h) : 0;
    int32_t scroll = clamp_i32_local(vis->scroll_offset, -120, 120);
    int32_t thumb_y = track_y + (thumb_span * (scroll + 120)) / 240;
    (void)inq_scene_push_rect(scene, 1u, 2,
                              (struct inq_rect_i32){ track_x, thumb_y, track_w, (uint32_t)thumb_h },
                              (struct inq_rgba8){ 180u, 160u, 110u, 255u });

    if (vis->paused || vis->ui_screen != 0)
        render_overlay_menu(scene, vw, vh, vis, 2u, 0);

    if (vis->drag_active) {
        int32_t dx = clamp_i32_local(vis->drag_x - 8, 0, vw > 16 ? vw - 16 : 0);
        int32_t dy = clamp_i32_local(vis->drag_y - 8, 0, vh > 16 ? vh - 16 : 0);
        (void)inq_scene_push_rect(scene, 3u, 0,
                                  (struct inq_rect_i32){ dx, dy, 16u, 16u },
                                  (struct inq_rgba8){ 230u, 200u, 60u, 180u });
    }
    int32_t cx = clamp_i32_local(vis->cursor_x - 5, 0, vw > 10 ? vw - 10 : 0);
    int32_t cy = clamp_i32_local(vis->cursor_y - 5, 0, vh > 10 ? vh - 10 : 0);
    (void)inq_scene_push_rect(scene, 3u, 1,
                              (struct inq_rect_i32){ cx, cy, 10u, 10u },
                              (struct inq_rgba8){ 240u, 240u, 250u, 255u });
}

static void render_interactive_scene(struct inq_scene *scene, const struct inq_settings *cfg,
                                     struct interactive_ctx *ctx,
                                     const struct visual_snapshot *vis)
{
    render_scene_content(scene, cfg, ctx, vis);
    if (cfg->brightness == 100u || vis->ui_screen == 8) return;
    int32_t adjustment = (int32_t)cfg->brightness - 100;
    uint8_t shade = adjustment > 0 ? 255u : 0u;
    uint8_t opacity = (uint8_t)((abs(adjustment) * 255 + 50) / 100);
    (void)inq_scene_push_rect(scene, 3u, INT32_MAX,
                              (struct inq_rect_i32){0, 0, cfg->width, cfg->height},
                              (struct inq_rgba8){shade, shade, shade, opacity});
}

struct interactive_opts {
    uint32_t window_w, window_h;
    bool has_cli_fullscreen;
    bool cli_fullscreen;
    bool has_cli_vsync, cli_vsync;
    bool has_cli_smooth_camera, cli_smooth_camera;
    bool has_cli_enhanced_gfx, cli_enhanced_gfx;
    const char *dump_presented_path;
    bool has_display_filter; enum inq_display_filter cli_display_filter;
    bool has_borders; enum inq_border_mode cli_borders;
    bool cli_crt, cli_curved, cli_stretch;
    bool style_crt, style_curved;
    bool start_menu;
    bool explicit_settings;
    bool save_explicit_settings;
    bool settings_load_failed;
    char settings_path[768];
    const char *gamedata_dir;
    const char *d3dparams_path;
    const char *gfx_ini_path;
    struct inq_d3dparams_ini d3dparams;
    bool has_d3dparams;
    const char *level_name;
    bool has_class;
    enum inq_player_class player_class;
    bool has_spawn;
    int32_t spawn_x;
    int32_t spawn_y;
    const char *dump_frame_path;
    const char *save_file_path;
    const char *save_dir;
    const char *load_save_path;
    bool eternal_enabled;
    enum inq_eternal_tier eternal_tier;
    uint8_t eternal_players;
    bool eternal_iron;
};

static bool configure_save_dir(struct interactive_ctx *ctx, const char *dir, bool allow_default)
{
    struct inq_platform_paths paths;
    char eternal_dir[512];
    bool explicit_dir = dir != NULL;
    if (!explicit_dir) {
        if (!allow_default || !inq_world_save_disk_supported() ||
            !inq_platform_resolve_paths(&paths))
            return true;
        if (ctx->save_mode == INQ_SAVE_MODE_ETERNAL) {
            size_t plen = strlen(paths.save_dir);
            if (plen + sizeof "/eternal" > sizeof eternal_dir) {
                fputs("inquisitorport: Eternal save directory path too long\n", stderr);
                return false;
            }
            memcpy(eternal_dir, paths.save_dir, plen);
            memcpy(eternal_dir + plen, "/eternal", sizeof "/eternal");
            dir = eternal_dir;
        } else {
            dir = paths.save_dir;
        }
    }

    size_t len = strlen(dir);
    if (len < sizeof ctx->save_dir) {
        memcpy(ctx->save_dir, dir, len + 1u);
        ctx->has_save_dir = inq_world_save_ensure_dir(ctx->save_dir) &&
            join_save_slot_path(ctx->save_dir, "quicksave.inqs", ctx->default_quicksave_path,
                                 sizeof ctx->default_quicksave_path);
    }
    if (ctx->has_save_dir) {
        if (ctx->save_dir[0] && !join_save_slot_path(ctx->save_dir, "eternal_vault.inqv",
                ctx->eternal_vault_path, sizeof ctx->eternal_vault_path))
            return false;
        ctx->save_file_path = ctx->default_quicksave_path;
        if (ctx->frontend != NULL) {
            inq_frontend_set_slot_mode(ctx->frontend, true);
            inq_frontend_set_slot_actions_disabled(ctx->frontend,
                                                  ctx->static_menu_mode || tick_limit_reached(ctx));
            refresh_frontend_save_slots(ctx);
        }
    } else if (explicit_dir) {
        fprintf(stderr, "inquisitorport: invalid --save-dir: %s\n", dir);
        return false;
    }
    return true;
}

static bool interactive_allows_interpolation(const struct interactive_ctx *ctx,
                                             bool deterministic_dump)
{
    return !deterministic_dump && ctx->pacer.mode != INQ_PACE_EVENT_ONLY &&
           ctx->world && !ctx->manual_paused && ctx->ui_screen == 0 &&
           !(ctx->frontend && inq_frontend_is_open(ctx->frontend));
}

static bool update_cursor_overlay(struct inq_renderer *ren, struct inq_world *world,
                                  const struct inq_settings *cfg,
                                  const struct visual_snapshot *vis)
{
    if (!vis->cursor_visible) {
        inq_renderer_set_cursor_overlay(ren, (struct inq_surface_view){0}, 0, 0, false);
        return true;
    }

    struct inq_surface_view sprite;
    int32_t x, y;
    if (!inq_world_resolve_cursor_sprite(world, cfg->width, cfg->height,
                                         vis->cursor_x, vis->cursor_y,
                                         vis->ui_screen, vis->paused, &sprite, &x, &y))
        return false;
    inq_renderer_set_cursor_overlay(ren, sprite, x, y, true);
    return true;
}

static int run_interactive(const struct inq_settings *cfg, uint64_t seed,
                           enum inq_pace_mode pace_mode,
                           bool has_max_ticks, uint64_t max_ticks,
                           const struct interactive_opts *iopts)
{
    if (!cfg || cfg->width < 640u || cfg->height < 480u ||
        cfg->width > 7680u || cfg->height > 4320u) {
        fputs("inquisitorport: viewport must be between 640x480 and 7680x4320\n", stderr);
        return 2;
    }
    if (pace_mode == INQ_PACE_EVENT_ONLY && has_max_ticks && max_ticks > 0u) {
        fputs("inquisitorport: --pace event supports at most --max-ticks 0\n", stderr);
        return 2;
    }
    struct inq_window *win = NULL;
    struct inq_renderer *ren = NULL;
    struct inq_scene *scene = calloc(1u, sizeof *scene);
    struct interactive_ctx *ctx = calloc(1u, sizeof *ctx);
    if (!scene || !ctx || !(ctx->router = calloc(1u, sizeof *ctx->router))) {
        fputs("inquisitorport: out of memory\n", stderr);
        free(ctx ? ctx->router : NULL);
        free(ctx);
        free(scene);
        return 1;
    }
    if (!inq_platform_init(false)) {
        fputs("inquisitorport: platform init failed\n", stderr);
        free(ctx->router);
        free(ctx);
        free(scene);
        return 1;
    }

    int rc = 1;
    inq_eternal_hub_init(&ctx->eternal_hub_ui);
    uint64_t frames = 0u;
    bool cursor_overlay_active = false;
    bool os_cursor_hidden = false;
    uint64_t last_present_ns = 0u;
    uint64_t next_present_ns = 0u;
    ctx->save_mode = (iopts && iopts->eternal_enabled)
        ? INQ_SAVE_MODE_ETERNAL : INQ_SAVE_MODE_CLASSIC;
    ctx->eternal_enabled = iopts && iopts->eternal_enabled;
    ctx->eternal_boot_seed = seed;
    if (iopts) {
        ctx->cli_eternal_tier = iopts->eternal_tier;
        ctx->cli_eternal_players = iopts->eternal_players;
        ctx->cli_eternal_iron = iopts->eternal_iron;
    }
    uint32_t init_win_w = (iopts && iopts->window_w > 0u) ? iopts->window_w : cfg->width;
    uint32_t init_win_h = (iopts && iopts->window_h > 0u) ? iopts->window_h : cfg->height;
    struct inq_settings active_cfg = *cfg;
    inq_side_borders_init(&ctx->borders);
    struct inq_world_save loaded = {0};
    struct inq_save_meta loaded_meta = {0};
    bool restored_loaded_save = false;
    win = inq_window_create("Inquisitor", init_win_w, init_win_h, cfg->fullscreen);
    if (!win) {
        fputs("inquisitorport: window creation failed\n", stderr);
        goto cleanup;
    }
    if (iopts && iopts->has_d3dparams) {
        ctx->d3dparams = iopts->d3dparams;
        ctx->has_d3dparams = true;
    }
    if (iopts && iopts->has_cli_vsync)
        inq_renderer_set_vsync_hint(iopts->cli_vsync);
    else if (iopts && iopts->d3dparams_path != NULL && iopts->has_d3dparams)
        inq_renderer_set_vsync_hint(inq_d3dparams_wants_vsync(&ctx->d3dparams));
    else
        inq_renderer_set_vsync_hint(active_cfg.vsync);
    ren = inq_renderer_create(inq_window_native_handle(win), cfg->renderer,
                              cfg->width, cfg->height);
    if (!ren) {
        fputs("inquisitorport: renderer creation failed\n", stderr);
        goto cleanup;
    }

    ctx->dump_frame_path = iopts ? iopts->dump_frame_path : NULL;
    ctx->dump_presented_path = iopts ? iopts->dump_presented_path : NULL;
    inq_renderer_set_display_opts(ren, &(struct inq_display_opts){
        active_cfg.display_filter, active_cfg.crt_scanlines, active_cfg.curved_screen,
        active_cfg.stretch_fill, active_cfg.borders, active_cfg.enhanced_gfx });
    bool deterministic_dump = (ctx->dump_frame_path != NULL || ctx->dump_presented_path != NULL);
    if (!deterministic_dump) {
        SDL_ShowCursor(SDL_DISABLE);
        os_cursor_hidden = true;
    }
    inq_renderer_set_gpu_scene(ren, ctx->dump_frame_path == NULL);
    uint32_t display_hz = inq_window_refresh_hz(win);
    if (display_hz == 0u || display_hz > 60u) display_hz = 60u;
    const char *fps_cap_env = getenv("INQ_FPS_CAP");
    if (fps_cap_env && *fps_cap_env) {
        char *fps_end = NULL;
        errno = 0;
        unsigned long fps_value = strtoul(fps_cap_env, &fps_end, 10);
        if (errno == 0 && fps_end != fps_cap_env && *fps_end == '\0' &&
            fps_value > 0u && fps_value <= 1000u)
            display_hz = (uint32_t)fps_value;
    }
    uint64_t frame_ns = UINT64_C(1000000000) / display_hz;
    ctx->cfg = &active_cfg;
    ctx->win = win;
    ctx->ren = ren;
    ctx->gamedata_dir = iopts ? iopts->gamedata_dir : NULL;
    ctx->save_file_path = iopts ? iopts->save_file_path : NULL;
    if (iopts && iopts->load_save_path)
        (void)snprintf(ctx->active_save_path, sizeof ctx->active_save_path, "%s",
                      ctx->save_file_path ? ctx->save_file_path : iopts->load_save_path);
    ctx->static_menu_mode = (pace_mode == INQ_PACE_EVENT_ONLY);
    ctx->explicit_settings = iopts && iopts->explicit_settings;
    ctx->settings_load_failed = iopts && iopts->settings_load_failed;
    ctx->can_save_settings = iopts && (!ctx->explicit_settings || iopts->save_explicit_settings) &&
                             !ctx->settings_load_failed &&
                             !ctx->static_menu_mode &&
                             !has_max_ticks && iopts->dump_frame_path == NULL && iopts->dump_presented_path == NULL;
    if (ctx->can_save_settings) {
        if (iopts && iopts->settings_path[0] != '\0') {
            size_t sp_len = strlen(iopts->settings_path);
            if (sp_len < sizeof ctx->settings_path)
                memcpy(ctx->settings_path, iopts->settings_path, sp_len + 1u);
            else
                ctx->settings_path[0] = '\0';
        } else {
            ctx->settings_path[0] = '\0';
            inq_logf(INQ_LOG_WARN, "settings",
                     "cannot save settings: config directory unavailable (set HOME or XDG_CONFIG_HOME)");
        }
    }
    ctx->has_tick_limit = has_max_ticks;
    ctx->tick_limit = max_ticks;
    bool boot_to_menu = iopts && iopts->gamedata_dir && iopts->start_menu;
    if (iopts && iopts->gamedata_dir &&
        (boot_to_menu || (iopts->dump_frame_path == NULL && iopts->dump_presented_path == NULL))) {
        ctx->frontend = inq_frontend_create_lang(iopts->gamedata_dir, active_cfg.lang);
        if (!ctx->frontend) {
            if (boot_to_menu) {
                fputs("inquisitorport: failed to load GameData or frontend\n", stderr);
                goto cleanup;
            }
            fputs("inquisitorport: warning: frontend creation failed\n", stderr);
        } else {
            sync_frontend_options(ctx);
        }
    }
    if (ctx->frontend != NULL && boot_to_menu)
        open_frontend_screen(ctx, INQ_FE_MAIN, false);
    if (iopts && iopts->gamedata_dir && iopts->save_file_path == NULL) {
        bool allow_default = !ctx->static_menu_mode && !has_max_ticks &&
                             iopts->dump_frame_path == NULL && iopts->dump_presented_path == NULL && iopts->load_save_path == NULL;
        if (!configure_save_dir(ctx, iopts->save_dir, allow_default)) {
            rc = 1;
            goto cleanup;
        }
    }
    if (ctx->frontend != NULL && boot_to_menu && !ctx->has_save_dir)
        (void)refresh_frontend_disk_save(ctx, 0u, false);
    if (iopts && iopts->gamedata_dir && !boot_to_menu) {
        bool have_loaded = iopts->load_save_path != NULL;
        if (have_loaded) {
            bool read_ok = inq_classic_save_probe_path(iopts->load_save_path)
                               ? (ctx->save_mode == INQ_SAVE_MODE_CLASSIC &&
                                  inq_classic_save_import_path(iopts->load_save_path, &loaded,
                                                               &loaded_meta))
                               : inq_world_save_read_file(iopts->load_save_path,
                                                          ctx->save_mode, &loaded,
                                                          &loaded_meta);
            if (!read_ok ||
                !inq_world_valid_level_name(loaded.level_name, sizeof loaded.level_name)) {
                fprintf(stderr, "inquisitorport: failed to load save file: %s\n",
                        iopts->load_save_path);
                goto cleanup;
            }
        }
        ctx->world = calloc(1u, sizeof *ctx->world);
        if (!ctx->world) {
            fputs("inquisitorport: out of memory\n", stderr);
            goto cleanup;
        }
        if (have_loaded) {
            if (!inq_world_init_from_save_lang(ctx->world, iopts->gamedata_dir, &loaded,
                                               active_cfg.lang, cfg->width, cfg->height)) {
                fprintf(stderr, "inquisitorport: failed to load save file: %s\n",
                        iopts->load_save_path);
                goto cleanup;
            }
            restored_loaded_save = true;
        } else {
            struct inq_world_create_opts wopts = {
                .lang = active_cfg.lang,
                .level_name = iopts->level_name,
                .player_class = iopts->has_class ? iopts->player_class : INQ_CLASS_PALADIN,
                .portrait_index = 0u,
                .difficulty = 1u,
                .has_spawn_override = iopts->has_spawn,
                .spawn_x = iopts->spawn_x,
                .spawn_y = iopts->spawn_y
            };
            if (!inq_world_init_ex(ctx->world, iopts->gamedata_dir, &wopts,
                                   cfg->width, cfg->height)) {
                fputs("inquisitorport: failed to load GameData or level\n", stderr);
                goto cleanup;
            }
        }
        if (iopts->gfx_ini_path != NULL &&
            !inq_world_load_gfx_ini(ctx->world, iopts->gfx_ini_path)) {
            fprintf(stderr, "inquisitorport: failed to load --gfx-ini %s\n",
                    iopts->gfx_ini_path);
            goto cleanup;
        }
        sync_world_presentation(ctx);
        preupload_world_sprites(ctx);
        if (!deterministic_dump && pace_mode != INQ_PACE_EVENT_ONLY) {
            inq_world_prewarm_sprites(ctx->world, active_cfg.width, active_cfg.height,
                                      32u, UINT64_C(10000000));
            inq_world_prewarm_sprites_async(ctx->world, active_cfg.width, active_cfg.height, 64u);
        }
        if (iopts->save_file_path != NULL) {
            char save_err[96];
            if (!inq_world_save_check_path(iopts->save_file_path, ctx->save_mode,
                                           (uint8_t)ctx->world->player_class,
                                           save_err, sizeof save_err)) {
                fprintf(stderr,
                        "inquisitorport: warning: invalid --save-file %s: %s "
                        "(F5 disk quicksave will fail until destination is valid)\n",
                        iopts->save_file_path, save_err);
            }
        }
    }
    if (!ctx->world)
        inq_sim_init(&ctx->sim, seed);
    if (ctx->eternal_enabled || ctx->save_mode == INQ_SAVE_MODE_ETERNAL) {
        bool ok = restored_loaded_save
            ? sync_eternal_from_disk(ctx, ctx->world, iopts->load_save_path)
            : init_eternal_for_world(ctx, ctx->world);
        if (!ok) {
            fputs("inquisitorport: Eternal initialization or save payload invalid\n", stderr);
            goto cleanup;
        }
    }
    /* When --save-file is unset, seed in-memory F9 quickload with the restored
     * --load-save snapshot until the first F5 save. When --save-file is set,
     * F5/F9 operate strictly on that disk slot. */
    if (restored_loaded_save && ctx->save_file_path == NULL) {
        if (ctx->eternal && ctx->eternal_vault) {
            ctx->quicksave_eternal_vault = malloc(sizeof *ctx->quicksave_eternal_vault);
            if (!ctx->quicksave_eternal_vault) goto cleanup;
            *ctx->quicksave_eternal_vault = *ctx->eternal_vault;
            ctx->has_quicksave_eternal_vault = true;
        }
        ctx->quicksave_world = loaded;
        loaded = (struct inq_world_save){0};
        ctx->quicksave_scroll = 0;
        ctx->quicksave_ui_screen = 0;
        ctx->quicksave_menu_index = 0;
        ctx->has_world_quicksave = true;
        ctx->has_quicksave = true;
    } else {
        inq_world_save_free(&loaded);
    }
    inq_input_init(ctx->router, cfg->width, cfg->height);
    sync_input_viewport(ctx);
    ctx->manual_paused = false;
    ctx->active_mode = pace_mode;
    if (restored_loaded_save)
        reconcile_input_after_quickload(ctx);
    inq_pacer_init(&ctx->pacer, pace_mode, UINT64_C(1000000000) / INQ_SIM_HZ);
    inq_tick_clock_init(&ctx->clock);
    ctx->last_clock_ns = inq_monotonic_ns();
    ctx->last_event_ns = ctx->last_clock_ns;
    sync_overlay_state(ctx, ctx->last_clock_ns);
    sync_pacer_next_tick(ctx, ctx->last_clock_ns);

    if (ctx->gamedata_dir != NULL && ctx->dump_frame_path == NULL && ctx->dump_presented_path == NULL) {
        struct inq_fe_options init_opts;
        fe_options_from_settings(ctx->cfg, &init_opts);
        ctx->audio = inq_audio_create(ctx->gamedata_dir, ctx->cfg->master_volume,
                                      ctx->cfg->music_volume, ctx->cfg->sfx_volume, false);
        apply_audio_mix(ctx, &init_opts);
        ctx->last_audio_ns = ctx->last_clock_ns;
        ctx->prev_audio_screen = ctx->ui_screen;
        ctx->prev_audio_reset_seq = ctx->world ? ctx->world->audio_reset_seq : 0u;
        ctx->prev_audio_paused = (ctx->world != NULL) &&
                                 (ctx->manual_paused || ctx->static_menu_mode);
    }
    if (iopts && iopts->start_menu && !has_max_ticks && !deterministic_dump) {
        if (start_cutscene_player(ctx, "movie00.wmv", active_cfg.lang)) {
            sync_overlay_state(ctx, ctx->video_last_ns);
            inq_pacer_mark_dirty(&ctx->pacer);
        }
    }
    sync_world_audio(ctx, inq_monotonic_ns());
    uint64_t next_frontend_ns = UINT64_MAX;

    for (;;) {
        sync_world_presentation(ctx);
        if (inq_pacer_should_render(&ctx->pacer)) {
            bool skip_hashes = ctx_skip_vis_hashes(ctx);
            struct visual_snapshot vis = (ctx->has_pending_visual &&
                                          (skip_hashes || !ctx->world || ctx->pending_visual.vis_hashes_valid))
                ? ctx->pending_visual : (skip_hashes ? compute_visual_snapshot_ex(ctx, false)
                                                     : compute_visual_snapshot(ctx));
            ctx->has_pending_visual = false;
            bool cold_first_frame = !ctx->have_rendered && ctx->ticks_executed == 0u;
            if (!deterministic_dump && ctx->pacer.mode != INQ_PACE_EVENT_ONLY && ctx->world) {
                struct inq_world *world = ctx->world;
                if (!world->prewarm_done || world->level_gen != world->prewarm_level_gen) {
                    inq_world_prewarm_sprites(world, active_cfg.width, active_cfg.height,
                                              32u, UINT64_C(10000000));
                    inq_world_prewarm_sprites_async(world, active_cfg.width, active_cfg.height, 64u);
                    preupload_world_sprites(ctx);
                } else if (ctx->ui_screen == 0 &&
                           (llabs((int64_t)world->cam_x - world->prewarm_cam_x) >=
                                (int64_t)(active_cfg.width / 3u) ||
                            llabs((int64_t)world->cam_y - world->prewarm_cam_y) >=
                                (int64_t)(active_cfg.height / 3u))) {
                    inq_world_prewarm_sprites_async(world, active_cfg.width, active_cfg.height, 24u);
                }
                if (ctx->ui_screen == 0) {
                    struct inq_surface_view pre_views[2];
                    size_t pre_n = inq_world_pump_prewarm(world, 4u, pre_views, 2u);
                    if (pre_n > 0u && inq_renderer_is_gpu_scene_active(ren))
                        (void)inq_renderer_preupload_sprites(ren, pre_views, pre_n);
                }
            }
            bool can_gl_cursor = !deterministic_dump && ctx->world && !vis.fe_open &&
                                 vis.ui_screen != 8 && inq_renderer_is_gpu_scene_active(ren);
            if (cursor_overlay_active && can_gl_cursor && ctx->have_rendered &&
                visual_equal_ignore_cursor(&vis, &ctx->last_visual) &&
                !inq_world_has_interpolated_motion(ctx->world) &&
                visual_cursor_changed(&vis, &ctx->last_visual) &&
                update_cursor_overlay(ren, ctx->world, &active_cfg, &vis) &&
                inq_renderer_present_cursor_only(ren)) {
                ctx->last_visual = vis;
                inq_pacer_note_rendered(&ctx->pacer);
                frames++;
                last_present_ns = inq_monotonic_ns();
                if (tick_limit_reached(ctx)) break;
                continue;
            }

            if (ctx->world) {
                bool allow_interp = interactive_allows_interpolation(ctx, deterministic_dump);
                uint64_t pnow = inq_monotonic_ns();
                ctx->world->smooth_camera_enabled = allow_interp && active_cfg.smooth_camera;
                ctx->world->fx_interp_enabled = allow_interp && !tick_limit_reached(ctx);
                uint32_t alpha_q16 = 65536u;
                if (allow_interp && ctx->world->interp_valid && !tick_limit_reached(ctx)) {
                    /* The simulation clock only commits whole steps during gameplay. */
                    uint64_t elapsed_ns = pnow > ctx->last_clock_ns
                        ? pnow - ctx->last_clock_ns : 0u;
                    if (elapsed_ns <= INQ_SIM_SUBNS_PER_STEP / INQ_SIM_HZ) {
                        uint64_t sub_ns = ctx->clock.accum_sub_ns + elapsed_ns * INQ_SIM_HZ;
                        uint64_t a = sub_ns * UINT64_C(65536) / INQ_SIM_SUBNS_PER_STEP;
                        alpha_q16 = a > 65536u ? 65536u : (uint32_t)a;
                    }
                }
                double dt_sec = (last_present_ns && pnow > last_present_ns)
                    ? (double)(pnow - last_present_ns) * 1e-9 : 1.0 / (double)display_hz;
                if (dt_sec > 0.1) dt_sec = 0.1;
                if (!deterministic_dump && !is_ui_overlay_open(ctx) && !ctx->manual_paused)
                    inq_world_step_visual_fx(ctx->world, dt_sec);
                inq_world_update_presentation(ctx->world, alpha_q16, dt_sec,
                                              active_cfg.width, active_cfg.height);
            }
            bool use_overlay = can_gl_cursor &&
                               update_cursor_overlay(ren, ctx->world, &active_cfg, &vis);
            if (!use_overlay)
                inq_renderer_set_cursor_overlay(ren, (struct inq_surface_view){0}, 0, 0, false);
            if (ctx->world)
                ctx->world->suppress_scene_cursor = use_overlay;

            render_interactive_scene(scene, &active_cfg, ctx, &vis);
            /* Scene construction can evict a cursor resolved before the cache was pinned. */
            if (use_overlay && vis.cursor_visible &&
                !update_cursor_overlay(ren, ctx->world, &active_cfg, &vis)) {
                if (ctx->world->img_cache)
                    inq_img_cache_end_frame(ctx->world->img_cache);
                use_overlay = false;
                ctx->world->suppress_scene_cursor = false;
                inq_renderer_set_cursor_overlay(ren, (struct inq_surface_view){0}, 0, 0, false);
                render_interactive_scene(scene, &active_cfg, ctx, &vis);
            }
            update_side_borders(ctx);
            bool presented = inq_renderer_present(ren, scene);
            cursor_overlay_active = use_overlay && inq_renderer_is_gpu_scene_active(ren);
            if (vis.fe_open && ctx->frontend)
                inq_frontend_end_frame(ctx->frontend);
            else if (ctx->world && ctx->world->img_cache)
                inq_img_cache_end_frame(ctx->world->img_cache);
            if (!presented) {
                fputs("inquisitorport: renderer present failed\n", stderr);
                goto cleanup;
            }
            last_present_ns = inq_monotonic_ns();
            if (next_present_ns == 0u) next_present_ns = last_present_ns + frame_ns;
            else {
                next_present_ns += frame_ns;
                if (last_present_ns > next_present_ns + frame_ns)
                    next_present_ns = last_present_ns + frame_ns;
            }
            ctx->last_visual = vis;
            ctx->have_rendered = true;
            inq_pacer_note_rendered(&ctx->pacer);
            frames++;
            if (cold_first_frame) {
                ctx->last_clock_ns = inq_monotonic_ns();
                ctx->last_event_ns = ctx->last_clock_ns;
                ctx->clock.accum_sub_ns = 0u;
                sync_pacer_next_tick(ctx, ctx->last_clock_ns);
            }
            if (tick_limit_reached(ctx)) break;
        } else if (!deterministic_dump && ctx->pacer.mode != INQ_PACE_EVENT_ONLY &&
                   ctx->world && ctx->ui_screen == 0 && ctx->have_rendered) {
            struct inq_surface_view pre_views[2];
            size_t pre_n = inq_world_pump_prewarm(ctx->world, 2u, pre_views, 2u);
            if (pre_n > 0u && inq_renderer_is_gpu_scene_active(ren))
                (void)inq_renderer_preupload_sprites(ren, pre_views, pre_n);
        }

        uint64_t now_ns = inq_monotonic_ns();
        uint64_t input_timer_ns = inq_input_next_timer_ns(ctx->router, now_ns);
        uint64_t next_timer_ns =
            next_frontend_ns < input_timer_ns ? next_frontend_ns : input_timer_ns;
        bool confirming = ctx->frontend && inq_frontend_has_confirm(ctx->frontend);
        if (ctx->slot_scan != NULL && !confirming) {
            next_timer_ns = now_ns;
        } else if (frontend_should_poll_disk_saves(ctx)) {
            uint64_t probe_due_ns = now_ns;
            if (ctx->last_disk_probe_ns != 0u &&
                !inq_add_u64(ctx->last_disk_probe_ns, UINT64_C(500000000), &probe_due_ns)) {
                probe_due_ns = UINT64_MAX;
            }
            if (probe_due_ns < next_timer_ns)
                next_timer_ns = probe_due_ns;
        }
        if (ctx->ui_screen == 8 && ctx->video_player != NULL) {
            uint64_t vid_ns = inq_video_next_deadline_ns(ctx->video_player, now_ns);
            if (vid_ns == UINT64_MAX && !ctx->video_paused &&
                inq_video_finished(ctx->video_player)) {
                if (cutscene_audio_draining(ctx)) {
                    size_t rem_frames = inq_audio_cutscene_queued_frames(ctx->audio) +
                                        inq_video_pending_audio(ctx->video_player);
                    uint64_t rem_ns = ((uint64_t)rem_frames * UINT64_C(1000000000)) /
                                      (uint64_t)INQ_AUDIO_SAMPLE_RATE;
                    if (rem_ns < UINT64_C(10000000))
                        rem_ns = UINT64_C(10000000);
                    else if (rem_ns > UINT64_C(25000000))
                        rem_ns = UINT64_C(25000000);
                    vid_ns = (now_ns <= UINT64_MAX - rem_ns) ? (now_ns + rem_ns) : UINT64_MAX;
                } else {
                    vid_ns = now_ns;
                }
            }
            if (vid_ns < next_timer_ns)
                next_timer_ns = vid_ns;
        }
        if (!deterministic_dump && ctx->pacer.mode != INQ_PACE_EVENT_ONLY &&
            ctx->world && ctx->ui_screen == 0 && ctx->have_rendered &&
            inq_world_has_prewarm_work(ctx->world)) {
            uint64_t prewarm_due_ns = now_ns <= UINT64_MAX - UINT64_C(16000000)
                ? now_ns + UINT64_C(16000000) : UINT64_MAX;
            if (prewarm_due_ns < next_timer_ns)
                next_timer_ns = prewarm_due_ns;
        }
        bool interp_motion = interactive_allows_interpolation(ctx, deterministic_dump) &&
                             inq_world_has_interpolated_motion(ctx->world);
        uint64_t next_interp_ns = UINT64_MAX;
        if (interp_motion) {
            next_interp_ns = next_present_ns != 0u ? next_present_ns : now_ns;
            if (next_interp_ns < next_timer_ns)
                next_timer_ns = next_interp_ns;
        }
        if (ctx->settings_dirty_mask != 0u && ctx->settings_save_due_ns != 0u &&
            ctx->settings_save_due_ns < next_timer_ns) {
            next_timer_ns = ctx->settings_save_due_ns;
        }
        int32_t timeout_ms = inq_pacer_next_timeout_ms(&ctx->pacer, now_ns, next_timer_ns);
        uint64_t earliest_ns = next_timer_ns;
        if (ctx->pacer.mode != INQ_PACE_EVENT_ONLY && ctx->pacer.have_tick &&
            ctx->pacer.next_tick_ns < earliest_ns) {
            earliest_ns = ctx->pacer.next_tick_ns;
        }
        if (interp_motion && earliest_ns != UINT64_MAX && earliest_ns > now_ns) {
            uint64_t rem_ns = earliest_ns - now_ns;
            if (rem_ns <= UINT64_C(2000000)) {
                inq_sleep_until_ns(earliest_ns);
                timeout_ms = 0;
            } else {
                uint64_t wait_ms = (rem_ns - UINT64_C(1500000)) / UINT64_C(1000000);
                timeout_ms = wait_ms > INT32_MAX ? INT32_MAX : (int32_t)wait_ms;
            }
        }
        struct inq_event_wait_result wait_res = {0};
        if (!inq_window_wait_events(win, timeout_ms, on_interactive_event, ctx, &wait_res)) {
            fputs("inquisitorport: event wait failed\n", stderr);
            goto cleanup;
        }
        if (wait_res.quit_requested || ctx->quit_requested) break;
        if (wait_res.window_damaged) inq_pacer_mark_dirty(&ctx->pacer);
        if (interp_motion && !wait_res.received_event && !wait_res.window_damaged &&
            !wait_res.quit_requested && !ctx->quit_requested && earliest_ns != UINT64_MAX) {
            uint64_t after_ns = inq_monotonic_ns();
            if (after_ns < earliest_ns && earliest_ns - after_ns <= UINT64_C(2500000))
                inq_sleep_until_ns(earliest_ns);
        }

        uint64_t step_now = inq_monotonic_ns();
        if (step_now < ctx->last_event_ns) step_now = ctx->last_event_ns;
        bool tick_due = (ctx->pacer.mode != INQ_PACE_EVENT_ONLY) &&
                        ctx->pacer.have_tick && (step_now >= ctx->pacer.next_tick_ns);
        uint64_t due_input_ns = inq_input_next_timer_ns(ctx->router, step_now);
        bool timer_due = (due_input_ns != UINT64_MAX && due_input_ns <= step_now);
        if ((tick_due || timer_due) && !tick_limit_reached(ctx) && !ctx->quit_requested) {
            /* Causal barrier: drain any OS events queued at or before step_now before advancing ticks/timers. */
            struct inq_event_wait_result poll_res = {0};
            if (!inq_window_wait_events(win, 0, on_interactive_event, ctx, &poll_res)) {
                fputs("inquisitorport: event poll failed\n", stderr);
                goto cleanup;
            }
            if (poll_res.quit_requested || ctx->quit_requested) break;
            if (poll_res.window_damaged) inq_pacer_mark_dirty(&ctx->pacer);
            if (step_now < ctx->last_event_ns) step_now = ctx->last_event_ns;
            advance_clock_to(ctx, step_now);
            if (!tick_limit_reached(ctx) && !ctx->quit_requested) {
                flush_due_input_timers(ctx, step_now);
            }
            if (ctx->quit_requested) break;
        }
        if (ctx->ui_screen == 8 && ctx->video_player != NULL &&
            !tick_limit_reached(ctx) && !ctx->quit_requested) {
            if (!ctx->video_paused) {
                uint64_t dt_ns = step_now > ctx->video_last_ns ? step_now - ctx->video_last_ns : 0u;
                ctx->video_last_ns = step_now;
                ctx->has_pending_visual = false;
                uint64_t queued_frames = ctx->audio ?
                    (uint64_t)inq_audio_cutscene_queued_frames(ctx->audio) : 0u;
                (void)inq_video_advance_av(ctx->video_player, dt_ns, queued_frames);
                pump_cutscene_audio(ctx);
                ctx->video_frame_seq = inq_video_frame_seq(ctx->video_player);
                if (inq_video_finished(ctx->video_player) && !cutscene_audio_draining(ctx)) {
                    inq_logf(INQ_LOG_INFO, "video", "finished after %" PRIu64 " frames",
                             ctx->video_frame_seq);
                    dismiss_world_overlay(ctx);
                    sync_overlay_state(ctx, step_now);
                    if (ctx->quit_requested) break;
                }
            } else {
                ctx->video_last_ns = step_now;
            }
        }
        if (ctx->settings_dirty_mask != 0u && ctx->settings_save_due_ns != 0u &&
            step_now >= ctx->settings_save_due_ns) {
            persist_interactive_settings(ctx);
            ctx->settings_save_due_ns = 0u;
        }
        sync_world_audio(ctx, step_now);
        confirming = ctx->frontend && inq_frontend_has_confirm(ctx->frontend);
        if (ctx->slot_scan != NULL && !confirming) {
            bool slots_open = frontend_save_slots_open(ctx);
            bool show_pending = slots_open && !ctx->slot_scan_quiet;
            uint64_t budget_ns = slots_open ? UINT64_C(6000000) : UINT64_C(2000000);
            pump_frontend_save_slot_scan(ctx, show_pending, budget_ns);
        } else if (frontend_should_poll_disk_saves(ctx)) {
            (void)refresh_frontend_disk_save(ctx, step_now, !wait_res.window_damaged);
        }
        if (!deterministic_dump)
            next_frontend_ns = inq_frontend_advance_animations(ctx->frontend, step_now);
        mark_dirty_if_visual_changed(ctx);
        if (!inq_pacer_should_render(&ctx->pacer) && !tick_limit_reached(ctx) &&
            interactive_allows_interpolation(ctx, deterministic_dump) &&
            inq_world_has_interpolated_motion(ctx->world) &&
            (last_present_ns == 0u ||
             (last_present_ns <= UINT64_MAX - frame_ns &&
              step_now >= last_present_ns + frame_ns))) {
            inq_pacer_mark_dirty(&ctx->pacer);
        }
        if (!inq_pacer_should_render(&ctx->pacer) && tick_limit_reached(ctx)) {
            break;
        }
    }
    rc = 0;

cleanup:
    if (os_cursor_hidden)
        SDL_ShowCursor(SDL_ENABLE);
    if (ctx->settings_dirty_mask != 0u) persist_interactive_settings(ctx);
    free(ctx->quicksave_eternal_vault);
    inq_world_save_scan_destroy(ctx->slot_scan);
    ctx->slot_scan = NULL;
    inq_world_save_free(&loaded);
    if (ren) {
        if (rc == 0 && ctx->have_rendered && inq_renderer_is_gpu_scene_active(ren)) {
            if (ctx->world) {
                ctx->world->suppress_scene_cursor = false;
                ctx->world->render_alpha_q16 = 65536u;
                ctx->world->smooth_cam_valid = false;
                ctx->world->fx_interp_enabled = false;
            }
            render_interactive_scene(scene, &active_cfg, ctx, &ctx->last_visual);
            (void)inq_renderer_sync_sw(ren, scene);
            if (ctx->last_visual.fe_open && ctx->frontend)
                inq_frontend_end_frame(ctx->frontend);
            else if (ctx->world && ctx->world->img_cache)
                inq_img_cache_end_frame(ctx->world->img_cache);
        }
        if (rc == 0 && ctx->dump_frame_path != NULL &&
            !inq_renderer_dump_ppm(ren, ctx->dump_frame_path)) {
            fputs("inquisitorport: frame dump failed\n", stderr);
            rc = 1;
        }
        int32_t dump_w = 0;
        int32_t dump_h = 0;
        if (!active_cfg.fullscreen) {
            struct inq_display_layout dl = {0};
            if (!inq_renderer_get_layout(ren, &dl) || dl.drawable_w <= 0 || dl.drawable_h <= 0) {
                bool use_cli_win = iopts && iopts->window_w > 0u &&
                                   active_cfg.width == cfg->width && active_cfg.height == cfg->height;
                dump_w = (int32_t)(use_cli_win ? iopts->window_w : active_cfg.width);
                dump_h = (int32_t)(use_cli_win ? iopts->window_h : active_cfg.height);
            }
        }
        if (rc == 0 && ctx->dump_presented_path != NULL &&
            !inq_renderer_dump_presented_ppm(ren, dump_w, dump_h,
                                             ctx->dump_presented_path)) {
            fputs("inquisitorport: failed to dump presented frame\n", stderr);
            rc = 1;
        }
        if (rc == 0) {
            uint64_t rdigest = inq_renderer_last_digest(ren);
            uint64_t sdigest = ctx->world ? inq_world_digest(ctx->world)
                               : ctx->frontend ? inq_frontend_visual_hash(ctx->frontend)
                                               : inq_sim_digest(&ctx->sim);
            uint64_t sticks = ctx->ticks_executed;
            printf("RESULT mode=interactive ticks=%" PRIu64 " frames=%" PRIu64
                   " seed=0x%016" PRIx64 " digest=0x%016" PRIx64
                   " render_digest=0x%016" PRIx64 " res=%ux%u lang=%s\n",
                   sticks, frames, seed, sdigest, rdigest,
                   active_cfg.width, active_cfg.height, inq_lang_code(active_cfg.lang));
        }
        inq_renderer_destroy(ren);
    }
    inq_side_borders_destroy(&ctx->borders);
    inq_window_destroy(win);
    close_cutscene_player(ctx);
    inq_audio_destroy(ctx->audio);
    ctx->audio = NULL;
    inq_platform_set_text_input(false);
    inq_frontend_destroy(ctx->frontend);
    ctx->frontend = NULL;
    inq_world_save_slot_cache_destroy(ctx->slot_cache);
    ctx->slot_cache = NULL;
    inq_world_save_dir_watch_destroy(ctx->save_dir_watch);
    ctx->save_dir_watch = NULL;
    inq_platform_shutdown();
    inq_world_save_free(&ctx->quicksave_world);
    if (ctx->world) {
        inq_world_destroy(ctx->world);
        free(ctx->world);
    }
    free(ctx->eternal);
    free(ctx->eternal_vault);
    free(ctx->router);
    free(ctx);
    free(scene);
    return rc;
}

static bool load_d3dparams_file(const char *path, struct inq_d3dparams_ini *out)
{
    FILE *file = fopen(path, "rb");
    if (file == NULL) return false;

    uint8_t *buf = malloc(INQ_XML2_MAX_BYTES + 1u);
    if (buf == NULL) {
        fclose(file);
        return false;
    }

    size_t len = fread(buf, 1u, INQ_XML2_MAX_BYTES + 1u, file);
    bool ok = !ferror(file) && len <= INQ_XML2_MAX_BYTES;
    if (fclose(file) != 0) ok = false;
    if (ok) ok = inq_d3dparams_ini_parse(buf, len, out) == INQ_FMT_OK;
    free(buf);
    return ok;
}

int main(int argc, char *argv[])
{
#ifdef SDL_MAIN_HANDLED
    SDL_SetMainReady();
#endif
    const char *kmsdrm = getenv("INQ_KMSDRM");
    if (kmsdrm && strcmp(kmsdrm, "1") == 0 && !getenv("SDL_VIDEODRIVER"))
        SDL_SetHint(SDL_HINT_VIDEODRIVER, "kmsdrm");
    if (argc == 1) {
        (void)inq_core_name();
        (void)inq_core_api_version();
        (void)inq_platform_name();
        (void)inq_platform_api_version();
        (void)inq_sim_name();
        (void)inq_sim_api_version();
        puts("inquisitorport " INQ_VERSION);
        return 0;
    }
    if (argc == 2) {
        if (strcmp(argv[1], "--version") == 0) {
            puts("inquisitorport " INQ_VERSION);
            return 0;
        }
        if (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0) {
            bool disk_supported = inq_world_save_disk_supported();
            printf("Usage: inquisitorport [--version|--help] "
                   "[--ticks <N>|--replay <N>|--interactive] [--seed <u64>] "
                   "[--settings <path> [--save-settings]] [--pace <event|adaptive|active>] [--max-ticks <N>] "
                   "[--d3dparams <path>] [--gfx-ini <path>] "
                   "[--gamedata <dir>] [--menu] [--level <name>] [--spawn <x,y>] "
                   "[--class <paladin|priest|thief>] [--lang <en|cz|fr|es>] "
                   "[--window <WxH>] [--fullscreen] [--vsync|--no-vsync] "
                   "[--smooth-camera|--no-smooth-camera] "
                   "[--display-style <linear|sharp|integer|xbr|hd|crt|crt-curved|xbr-curved>] "
                   "[--enhanced-gfx|--classic-gfx] "
                   "[--borders <touch|art|off>] [--crt] [--curved] [--stretch] "
                   "[--dump-frame <path.ppm>] [--dump-presented <path.ppm>]%s\n",
                   disk_supported ? " [--save-file <path>|--save-dir <dir>] [--load-save <path>]" : "");
            puts("  --pace event: static menu/UI session (0 sim ticks; Esc/Space exits root menu)");
            if (disk_supported) {
                puts("  --save-file <path>: disk quicksave slot for F5/F9 in a dedicated existing user-owned private (0700) directory\n"
                     "  --save-dir <dir>: private directory for save slots and F5/F9\n"
                     "  --load-save <path>: restore initial world state from a save file (seeds in-memory F9 when disk quicksave is disabled)\n"
                     "  frame dumps cannot be combined with --save-file, --save-dir, or --load-save\n"
                     "  --load-save cannot be combined with --level or --spawn");
            }
            puts("  --eternal [--eternal-tier <penitent|heretic|apocalyptic>] [--players <1..8>] [--iron-inquisitor]: opt-in L6 Eternal Inquisition Mode");
            return 0;
        }
    }

    bool have_ticks = false, have_replay = false, interactive = false;
    bool have_pace = false, have_max_ticks = false;
    bool has_lang_override = false;
    bool have_eternal_tier = false, have_players = false;
    enum inq_lang lang_override = INQ_LANG_EN;
    uint64_t ticks = 0u, max_ticks = 0u, seed = 1u;
    enum inq_pace_mode pace_mode = INQ_PACE_ADAPTIVE;
    const char *settings_path = NULL;
    struct interactive_opts iopts = {0};
    for (int i = 1; i < argc; ++i) {
        const char *arg = argv[i];
        if (strcmp(arg, "--ticks") == 0) {
            if (i + 1 >= argc || !parse_tick_count(argv[++i], &ticks)) {
                fputs("inquisitorport: invalid --ticks value\n", stderr);
                return 2;
            }
            have_ticks = true;
        } else if (strcmp(arg, "--replay") == 0) {
            if (i + 1 >= argc || !parse_tick_count(argv[++i], &ticks)) {
                fputs("inquisitorport: invalid --replay value\n", stderr);
                return 2;
            }
            have_replay = true;
        } else if (strcmp(arg, "--interactive") == 0) {
            interactive = true;
        } else if (strcmp(arg, "--menu") == 0) {
            iopts.start_menu = true;
        } else if (strcmp(arg, "--fullscreen") == 0) {
            iopts.window_w = 0u;
            iopts.window_h = 0u;
            iopts.has_cli_fullscreen = true;
            iopts.cli_fullscreen = true;
        } else if (strcmp(arg, "--window") == 0) {
            unsigned long w, h;
            char *end;
            const char *value = i + 1 < argc ? argv[++i] : "";
            if (*value < '0' || *value > '9') {
                fputs("inquisitorport: invalid --window value\n", stderr); return 2;
            }
            errno = 0;
            w = strtoul(value, &end, 10);
            if (errno || (*end != 'x' && *end != 'X') || end[1] < '0' || end[1] > '9') {
                fputs("inquisitorport: invalid --window value\n", stderr); return 2;
            }
            h = strtoul(end + 1, &end, 10);
            if (errno || *end || w < 320u || w > 4096u || h < 320u || h > 4096u) {
                fputs("inquisitorport: invalid --window value\n", stderr); return 2;
            }
            iopts.window_w = (uint32_t)w; iopts.window_h = (uint32_t)h;
            iopts.has_cli_fullscreen = true;
            iopts.cli_fullscreen = false;
        } else if (strcmp(arg, "--vsync") == 0 || strcmp(arg, "--no-vsync") == 0) {
            iopts.has_cli_vsync = true;
            iopts.cli_vsync = strcmp(arg, "--vsync") == 0;
        } else if (strcmp(arg, "--smooth-camera") == 0 || strcmp(arg, "--no-smooth-camera") == 0) {
            iopts.has_cli_smooth_camera = true;
            iopts.cli_smooth_camera = strcmp(arg, "--smooth-camera") == 0;
        } else if (strcmp(arg, "--enhanced-gfx") == 0 || strcmp(arg, "--classic-gfx") == 0) {
            iopts.has_cli_enhanced_gfx = true;
            iopts.cli_enhanced_gfx = strcmp(arg, "--enhanced-gfx") == 0;
        } else if (strcmp(arg, "--display-style") == 0) {
            const char *value = i + 1 < argc ? argv[++i] : "";
            iopts.has_display_filter = true;
            if (strcmp(value, "linear") == 0 || strcmp(value, "crt") == 0 ||
                strcmp(value, "crt-curved") == 0) iopts.cli_display_filter = INQ_FILTER_LINEAR;
            else if (strcmp(value, "sharp") == 0) iopts.cli_display_filter = INQ_FILTER_SHARP;
            else if (strcmp(value, "integer") == 0) iopts.cli_display_filter = INQ_FILTER_INTEGER;
            else if (strcmp(value, "hd") == 0) iopts.cli_display_filter = INQ_FILTER_HD;
            else if (strcmp(value, "xbr") == 0 || strcmp(value, "xbr-curved") == 0)
                iopts.cli_display_filter = INQ_FILTER_XBR;
            else { fputs("inquisitorport: invalid --display-style value\n", stderr); return 2; }
            iopts.style_crt = strcmp(value, "crt") == 0 || strcmp(value, "crt-curved") == 0;
            iopts.style_curved = strcmp(value, "crt-curved") == 0 || strcmp(value, "xbr-curved") == 0;
        } else if (strcmp(arg, "--borders") == 0) {
            const char *value = i + 1 < argc ? argv[++i] : "";
            iopts.has_borders = true;
            if (strcmp(value, "touch") == 0) iopts.cli_borders = INQ_BORDERS_TOUCH;
            else if (strcmp(value, "art") == 0) iopts.cli_borders = INQ_BORDERS_ART;
            else if (strcmp(value, "off") == 0) iopts.cli_borders = INQ_BORDERS_OFF;
            else { fputs("inquisitorport: invalid --borders value\n", stderr); return 2; }
        } else if (strcmp(arg, "--crt") == 0) {
            iopts.cli_crt = true;
        } else if (strcmp(arg, "--curved") == 0) {
            iopts.cli_curved = true;
        } else if (strcmp(arg, "--stretch") == 0) {
            iopts.cli_stretch = true;
        } else if (strcmp(arg, "--max-ticks") == 0) {
            if (i + 1 >= argc || !parse_tick_count(argv[++i], &max_ticks)) {
                fputs("inquisitorport: invalid --max-ticks value\n", stderr);
                return 2;
            }
            have_max_ticks = true;
        } else if (strcmp(arg, "--pace") == 0) {
            if (i + 1 >= argc || !parse_pace_mode(argv[++i], &pace_mode)) {
                fputs("inquisitorport: invalid --pace value\n", stderr);
                return 2;
            }
            have_pace = true;
        } else if (strcmp(arg, "--seed") == 0) {
            if (i + 1 >= argc || !parse_seed_u64(argv[++i], &seed)) {
                fputs("inquisitorport: invalid --seed value\n", stderr);
                return 2;
            }
        } else if (strcmp(arg, "--settings") == 0) {
            if (i + 1 >= argc || argv[i + 1][0] == '\0') {
                fputs("inquisitorport: missing --settings path\n", stderr);
                return 2;
            }
            settings_path = argv[++i];
        } else if (strcmp(arg, "--save-settings") == 0) {
            iopts.save_explicit_settings = true;
        } else if (strcmp(arg, "--gamedata") == 0 ||
                   strcmp(arg, "--d3dparams") == 0 ||
                   strcmp(arg, "--gfx-ini") == 0 ||
                   strcmp(arg, "--level") == 0 ||
                   strcmp(arg, "--dump-frame") == 0 ||
                   strcmp(arg, "--dump-presented") == 0 ||
                   strcmp(arg, "--save-file") == 0 ||
                   strcmp(arg, "--save-dir") == 0 ||
                   strcmp(arg, "--load-save") == 0) {
            if ((strcmp(arg, "--save-file") == 0 || strcmp(arg, "--save-dir") == 0 ||
                 strcmp(arg, "--load-save") == 0) &&
                !inq_world_save_disk_supported()) {
                fprintf(stderr,
                        "inquisitorport: %s is unsupported in this environment (requires Linux with O_PATH and accessible /proc/self/fd)\n",
                        arg);
                return 2;
            }
            if (i + 1 >= argc || argv[i + 1][0] == '\0' ||
                strncmp(argv[i + 1], "--", 2u) == 0) {
                fprintf(stderr, "inquisitorport: missing %s value\n", arg);
                return 2;
            }
            const char *value = argv[++i];
            if (strcmp(arg, "--gamedata") == 0) iopts.gamedata_dir = value;
            else if (strcmp(arg, "--d3dparams") == 0) iopts.d3dparams_path = value;
            else if (strcmp(arg, "--gfx-ini") == 0) iopts.gfx_ini_path = value;
            else if (strcmp(arg, "--level") == 0) iopts.level_name = value;
            else if (strcmp(arg, "--save-file") == 0) iopts.save_file_path = value;
            else if (strcmp(arg, "--save-dir") == 0) iopts.save_dir = value;
            else if (strcmp(arg, "--load-save") == 0) iopts.load_save_path = value;
            else if (strcmp(arg, "--dump-presented") == 0) iopts.dump_presented_path = value;
            else iopts.dump_frame_path = value;
        } else if (strcmp(arg, "--spawn") == 0) {
            if (i + 1 >= argc ||
                !parse_spawn_xy(argv[++i], &iopts.spawn_x, &iopts.spawn_y)) {
                fputs("inquisitorport: invalid --spawn value\n", stderr);
                return 2;
            }
            iopts.has_spawn = true;
        } else if (strcmp(arg, "--class") == 0) {
            if (i + 1 >= argc || !parse_player_class(argv[++i], &iopts.player_class)) {
                fputs("inquisitorport: invalid --class value\n", stderr);
                return 2;
            }
            iopts.has_class = true;
        } else if (strcmp(arg, "--lang") == 0) {
            if (i + 1 >= argc || !parse_lang_arg(argv[++i], &lang_override)) {
                fputs("inquisitorport: invalid --lang value\n", stderr);
                return 2;
            }
            has_lang_override = true;
        } else if (strcmp(arg, "--eternal") == 0) {
            iopts.eternal_enabled = true;
        } else if (strcmp(arg, "--eternal-tier") == 0) {
            if (i + 1 >= argc || !inq_eternal_parse_tier(argv[++i], &iopts.eternal_tier)) {
                fputs("inquisitorport: invalid --eternal-tier value\n", stderr);
                return 2;
            }
            have_eternal_tier = true;
        } else if (strcmp(arg, "--players") == 0) {
            uint64_t pl = 0u;
            if (i + 1 >= argc || !parse_tick_count(argv[++i], &pl) || pl < 1u || pl > 8u) {
                fputs("inquisitorport: invalid --players value (expected 1..8)\n", stderr);
                return 2;
            }
            iopts.eternal_players = (uint8_t)pl;
            have_players = true;
        } else if (strcmp(arg, "--iron-inquisitor") == 0) {
            iopts.eternal_iron = true;
        } else {
            fputs("inquisitorport: unknown argument\n", stderr);
            return 2;
        }
    }

    bool dump_any = (iopts.dump_frame_path != NULL || iopts.dump_presented_path != NULL);
    if ((have_ticks ? 1 : 0) + (have_replay ? 1 : 0) + (interactive ? 1 : 0) > 1) {
        fputs("inquisitorport: --ticks, --replay, and --interactive are mutually exclusive\n", stderr);
        return 2;
    }
    if (!interactive && iopts.start_menu) {
        fputs("inquisitorport: --menu requires --interactive\n", stderr);
        return 2;
    }
    if (!iopts.gamedata_dir && iopts.start_menu) {
        fputs("inquisitorport: --menu requires --gamedata\n", stderr);
        return 2;
    }
    if (iopts.start_menu &&
        (iopts.level_name || iopts.has_spawn || iopts.has_class || iopts.load_save_path)) {
        fputs("inquisitorport: --menu cannot be combined with --level, --spawn, --class, or --load-save\n",
              stderr);
        return 2;
    }
    if (iopts.start_menu && iopts.gfx_ini_path) {
        fputs("inquisitorport: --menu cannot be combined with --gfx-ini\n", stderr);
        return 2;
    }
    if (iopts.start_menu && pace_mode == INQ_PACE_EVENT_ONLY) {
        fputs("inquisitorport: --menu cannot be combined with --pace event\n", stderr);
        return 2;
    }
    if (!interactive && iopts.has_class) {
        fputs("inquisitorport: --class requires --interactive\n", stderr);
        return 2;
    }
    if (!interactive && ((iopts.gamedata_dir && !iopts.eternal_enabled) || dump_any)) {
        fputs("inquisitorport: --gamedata and frame dumps require --interactive\n", stderr);
        return 2;
    }
    if (!interactive && (iopts.d3dparams_path || iopts.gfx_ini_path)) {
        fprintf(stderr, "inquisitorport: %s requires --interactive\n",
                iopts.d3dparams_path ? "--d3dparams" : "--gfx-ini");
        return 2;
    }
    if (!iopts.gamedata_dir && iopts.gfx_ini_path) {
        fputs("inquisitorport: --gfx-ini requires --gamedata\n", stderr);
        return 2;
    }
    if (iopts.save_file_path && iopts.save_dir) {
        fputs("inquisitorport: --save-file and --save-dir are mutually exclusive\n", stderr);
        return 2;
    }
    if (!interactive && (iopts.save_file_path || iopts.save_dir || iopts.load_save_path)) {
        fputs("inquisitorport: --save-file, --save-dir, and --load-save require --interactive\n",
              stderr);
        return 2;
    }
    if (!iopts.gamedata_dir && iopts.has_class) {
        fputs("inquisitorport: --class requires --gamedata\n", stderr);
        return 2;
    }
    if (!iopts.gamedata_dir && (iopts.level_name || iopts.has_spawn)) {
        fputs("inquisitorport: --level and --spawn require --gamedata\n", stderr);
        return 2;
    }
    if (!iopts.gamedata_dir && (iopts.save_file_path || iopts.save_dir || iopts.load_save_path)) {
        fputs("inquisitorport: --save-file, --save-dir, and --load-save require --gamedata\n",
              stderr);
        return 2;
    }
    if (dump_any && (iopts.save_file_path || iopts.save_dir || iopts.load_save_path)) {
        fputs("inquisitorport: frame dumps cannot be combined with --save-file, --save-dir, or --load-save\n",
              stderr);
        return 2;
    }
    if (iopts.load_save_path && (iopts.level_name || iopts.has_spawn)) {
        fputs("inquisitorport: --load-save cannot be combined with --level or --spawn\n",
              stderr);
        return 2;
    }
    if (iopts.load_save_path && iopts.has_class) {
        fputs("inquisitorport: --load-save cannot be combined with --class\n", stderr);
        return 2;
    }
    if (!iopts.eternal_enabled && (have_eternal_tier || have_players || iopts.eternal_iron)) {
        fputs("inquisitorport: --eternal-tier, --players, and --iron-inquisitor require --eternal\n",
              stderr);
        return 2;
    }
    if (!have_ticks && !have_replay && !interactive) {
        fputs("inquisitorport: expected --ticks, --replay, or --interactive\n", stderr);
        return 2;
    }
    if (!interactive && (have_pace || have_max_ticks)) {
        fputs("inquisitorport: --pace and --max-ticks require --interactive\n", stderr);
        return 2;
    }
    if (interactive && pace_mode == INQ_PACE_EVENT_ONLY &&
        have_max_ticks && max_ticks > 0u) {
        fputs("inquisitorport: --pace event supports at most --max-ticks 0\n", stderr);
        return 2;
    }

    struct inq_settings cfg;
    char err[128];
    iopts.explicit_settings = (settings_path != NULL);
    if (iopts.save_explicit_settings &&
        (!interactive || !settings_path || strlen(settings_path) >= sizeof iopts.settings_path)) {
        fputs("inquisitorport: --save-settings requires --interactive and a valid --settings path\n", stderr);
        return 2;
    }
    if (settings_path != NULL) {
        if (!inq_settings_load_file(settings_path, &cfg, err, sizeof err)) {
            fprintf(stderr, "inquisitorport: settings error: %s\n", err);
            return 2;
        }
        if (iopts.save_explicit_settings)
            memcpy(iopts.settings_path, settings_path, strlen(settings_path) + 1u);
    } else if (interactive && pace_mode != INQ_PACE_EVENT_ONLY &&
               !have_max_ticks && !dump_any) {
        inq_settings_defaults(&cfg);
        if (resolve_settings_path(iopts.settings_path, sizeof iopts.settings_path)) {
            char *buf = malloc(INQ_SETTINGS_MAX_BYTES);
            if (buf == NULL) {
                iopts.settings_load_failed = true;
                inq_logf(INQ_LOG_WARN, "settings", "ignoring %s: out of memory",
                         iopts.settings_path);
            } else {
                size_t used;
                bool found;
                bool ok = inq_platform_read_private_file_optional(
                    iopts.settings_path, buf, INQ_SETTINGS_MAX_BYTES,
                    &used, &found, err, sizeof err);
                if (!ok) {
                    iopts.settings_load_failed = true;
                    inq_logf(INQ_LOG_WARN, "settings", "ignoring %s: %s", iopts.settings_path, err);
                } else if (found && !inq_settings_parse_buf(buf, used, &cfg, err, sizeof err)) {
                    iopts.settings_load_failed = true;
                    inq_logf(INQ_LOG_WARN, "settings", "invalid %s: %s", iopts.settings_path, err);
                    inq_settings_defaults(&cfg);
                }
                free(buf);
            }
        } else {
            iopts.settings_path[0] = '\0';
            inq_logf(INQ_LOG_WARN, "settings",
                     "config directory unavailable (set HOME or XDG_CONFIG_HOME); using defaults");
        }
    } else {
        inq_settings_defaults(&cfg);
    }

    if (iopts.has_display_filter) {
        cfg.display_filter = iopts.cli_display_filter;
        cfg.crt_scanlines = iopts.style_crt;
        cfg.curved_screen = iopts.style_curved;
    }
    if (iopts.has_cli_enhanced_gfx) cfg.enhanced_gfx = iopts.cli_enhanced_gfx;
    if (iopts.has_borders) cfg.borders = iopts.cli_borders;
    if (iopts.cli_crt) cfg.crt_scanlines = true;
    if (iopts.cli_curved) cfg.curved_screen = true;
    if (iopts.cli_stretch) cfg.stretch_fill = true;

    if (iopts.d3dparams_path != NULL) {
        if (!load_d3dparams_file(iopts.d3dparams_path, &iopts.d3dparams)) {
            fprintf(stderr, "inquisitorport: failed to load --d3dparams %s\n",
                    iopts.d3dparams_path);
            return 2;
        }
        iopts.has_d3dparams = true;
        inq_settings_apply_d3dparams(&cfg, &iopts.d3dparams, !iopts.explicit_settings);
    } else if (iopts.gamedata_dir != NULL) {
        static const char suffix[] = "/d3dparams.ini";
        char path[4096];
        size_t dir_len = strlen(iopts.gamedata_dir);
        if (dir_len <= sizeof path - sizeof suffix) {
            memcpy(path, iopts.gamedata_dir, dir_len);
            memcpy(path + dir_len, suffix, sizeof suffix);
            if (load_d3dparams_file(path, &iopts.d3dparams)) {
                iopts.has_d3dparams = true;
                inq_settings_apply_d3dparams(&cfg, &iopts.d3dparams, false);
            }
        }
    }

    if (iopts.has_cli_fullscreen) {
        cfg.fullscreen = iopts.cli_fullscreen;
    }
    if (iopts.has_cli_vsync)
        cfg.vsync = iopts.cli_vsync;
    if (iopts.has_cli_smooth_camera)
        cfg.smooth_camera = iopts.cli_smooth_camera;

    if (has_lang_override)
        cfg.lang = lang_override;

    if (interactive) {
        return run_interactive(&cfg, seed, pace_mode, have_max_ticks, max_ticks, &iopts);
    }

    if (!inq_platform_init(true)) {
        fputs("inquisitorport: platform init failed\n", stderr);
        return 1;
    }
    uint64_t digest = 0u;
    struct inq_eternal_state est;
    if (iopts.eternal_enabled) {
        inq_eternal_state_init(&est, seed, iopts.eternal_tier,
            iopts.eternal_players ? iopts.eternal_players : 1u,
            iopts.eternal_iron,
            (uint8_t)(iopts.has_class ? iopts.player_class : INQ_CLASS_PALADIN),
            "Inquisitor");
        (void)inq_eternal_generate_warrant(&est);
    }
    if (iopts.eternal_enabled && iopts.gamedata_dir != NULL) {
        struct inq_world *w = calloc(1u, sizeof *w);
        struct inq_eternal_runtime rt = {0};
        struct inq_world_create_opts wopts = {
            .lang = cfg.lang,
            .level_name = iopts.level_name,
            .player_class = iopts.has_class ? iopts.player_class : INQ_CLASS_PALADIN,
            .difficulty = 1u,
            .has_spawn_override = iopts.has_spawn,
            .spawn_x = iopts.spawn_x,
            .spawn_y = iopts.spawn_y
        };
        bool ok = w != NULL;
        if (ok)
            ok = inq_world_init_ex(w, iopts.gamedata_dir, &wopts, cfg.width, cfg.height);
        if (ok) {
            w->enhanced_gfx = iopts.has_cli_enhanced_gfx && iopts.cli_enhanced_gfx;
            est.player_class = (uint8_t)w->player_class;
            snprintf(est.char_name, sizeof est.char_name, "%s",
                     w->player_name[0] ? w->player_name : "Inquisitor");
            ok = inq_eternal_world_store(w, &est) &&
                 inq_eternal_world_apply_scaling(w, &est, &rt);
        }
        for (uint64_t t = 0u; ok && t < ticks; ++t) {
            inq_world_step(w, cfg.width, cfg.height);
            bool just_fell = false, vdirty = false;
            ok = inq_eternal_world_sync_tick(w, &est, NULL, &rt, &just_fell, &vdirty);
        }
        if (ok) digest = inq_world_digest(w);
        if (w) inq_world_destroy(w);
        free(w);
        if (!ok) {
            fputs("inquisitorport: Eternal headless world failed\n", stderr);
            inq_platform_shutdown();
            return 1;
        }
    } else if (have_replay) {
        if (!inq_sim_run_replay(seed, ticks, &digest)) {
            inq_platform_shutdown();
            return 1;
        }
    } else {
        struct inq_sim_state st;
        inq_sim_init(&st, seed);
        for (uint64_t t = 0u; t < ticks; ++t)
            inq_sim_step(&st);
        digest = inq_sim_digest(&st);
    }
    inq_platform_shutdown();

    if (iopts.eternal_enabled) {
        uint64_t edigest = inq_eternal_digest(&est);
        printf("RESULT mode=%s ticks=%" PRIu64 " seed=0x%016" PRIx64
               " digest=0x%016" PRIx64 " res=%ux%u lang=%s"
               " eternal_digest=0x%016" PRIx64 " tier=%s players=%u%s\n",
               have_replay ? "replay" : "ticks",
               ticks, seed, digest, cfg.width, cfg.height,
               inq_lang_code(cfg.lang), edigest,
               inq_eternal_tier_name(est.tier), (unsigned)est.players,
               est.iron_inquisitor ? " iron=1" : "");
    } else {
        printf("RESULT mode=%s ticks=%" PRIu64 " seed=0x%016" PRIx64
               " digest=0x%016" PRIx64 " res=%ux%u lang=%s\n",
               have_replay ? "replay" : "ticks",
               ticks, seed, digest, cfg.width, cfg.height,
               inq_lang_code(cfg.lang));
    }
    return 0;
}
