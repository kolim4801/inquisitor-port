/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef INQ_UI_FRONTEND_PRIV_H
#define INQ_UI_FRONTEND_PRIV_H

#include "ui/frontend.h"
#include "fmt/fmt_img.h"
#include "render/render.h"
#include "text/text.h"
#include "vfs/vfs.h"

enum fe_confirm_kind {
    FE_CONFIRM_NONE = 0,
    FE_CONFIRM_NEW_GAME_QUIT,
    FE_CONFIRM_AUTO_POINTS,
    FE_CONFIRM_AUTO_BOOKS,
    FE_CONFIRM_QUIT_GAME,
    FE_CONFIRM_LOAD_GAME,
    FE_CONFIRM_SAVE_GAME,
    FE_CONFIRM_DELETE_SLOT
};

enum fe_button_state {
    FE_BUTTON_NORMAL = 0,
    FE_BUTTON_LOCK,
    FE_BUTTON_UNUSE
};

enum {
    FE_CREDITS_LINES = 52u,
    FE_SLOT_VISIBLE_ROWS = 6,
    FE_ATTRIB_POINTS_INIT = 25,
    FE_OPT_VIDEO_PRESETS = 6,
    FE_OPT_VIDEO_VISIBLE = 8,
    FE_OPT_AUDIO_COUNT = 9,
    FE_OPT_AUDIO_VISIBLE = 6,
    FE_OPT_CONTROLS_COUNT = 29,
    FE_OPT_CONTROLS_VISIBLE = 15
};

enum {
    FE_OPT_VIDEO_FILTER = 0,
    FE_OPT_VIDEO_ENHANCED_GFX,
    FE_OPT_VIDEO_SCANLINES,
    FE_OPT_VIDEO_CURVE,
    FE_OPT_VIDEO_BORDERS,
    FE_OPT_VIDEO_ASPECT,
    FE_OPT_VIDEO_LOOKAHEAD,
    FE_OPT_VIDEO_COMBAT_TEXT,
    FE_OPT_VIDEO_COMBAT_FX,
    FE_OPT_VIDEO_LOOT_LABELS,
    FE_OPT_VIDEO_MINIMAP,
    FE_OPT_VIDEO_BRIGHTNESS,
    FE_OPT_VIDEO_READABLE_DIALOGUE,
    FE_OPT_VIDEO_DISPLAY_ROWS
};

struct inq_frontend {
    bool has_assets;
    struct inq_vfs *vfs;
    struct inq_img_cache *img_cache;
    enum inq_lang lang;
    struct inq_ui_strings ui_strings;
    bool has_ui_strings;
    struct inq_bfi_font font_main, font_small;
    bool has_font_main, has_font_small;
    struct inq_lgfx gfx_main, gfx_table, gfx_diff, gfx_select, gfx_attrib, gfx_credits, gfx_qbox;
    bool has_gfx_main, has_gfx_table, has_gfx_diff, has_gfx_select;
    bool has_gfx_attrib, has_gfx_credits, has_gfx_qbox;
    struct inq_lgfx gfx_load, gfx_save, gfx_slotbox;
    bool has_gfx_load, has_gfx_save, has_gfx_slotbox;
    struct inq_lgfx gfx_options, gfx_opt_video, gfx_opt_video_row,
                    gfx_opt_audio, gfx_opt_audio_bar,
                    gfx_opt_controls, gfx_opt_controls_row;
    bool has_gfx_options, has_gfx_opt_video, has_gfx_opt_video_row,
         has_gfx_opt_audio, has_gfx_opt_audio_bar,
         has_gfx_opt_controls, has_gfx_opt_controls_row;
    enum inq_fe_screen screen;
    bool has_active_world;
    bool has_in_memory_quicksave;
    bool has_disk_save;
    bool legacy_has_disk_save;
    bool slot_mode;
    bool slot_actions_disabled;
    const struct inq_save_slot_entry *slots;
    struct inq_save_slot_entry *owned_slots;
    size_t slot_count;
    uint64_t slots_hash;
    int32_t slot_selected, slot_scroll;
    bool has_confirm_slot;
    struct inq_fe_slot_action confirm_slot;
    int32_t focus_index, hover_index, credits_scroll;
    uint64_t select_loiter_start_ns, select_intro_start_ns;
    int32_t select_preview_class;
    bool select_intro_playing;
    size_t select_frames[INQ_CLASS_COUNT];
    enum fe_confirm_kind confirm_kind;
    int32_t confirm_focus, confirm_hover;
    struct inq_fe_new_game draft;
    bool draft_ready;
    int32_t points_left;
    char default_class_names[INQ_CLASS_COUNT][64];
    int32_t white_magic_left, black_magic_left;
    char name_edit[129];
    size_t name_edit_len;
    bool name_edit_overflow;
    struct inq_fe_options options;
    struct inq_fe_options opt_draft;
    int32_t opt_selected, opt_scroll;
    char ime_preedit[64];
    char status_msg[128];
    enum inq_fe_sfx sfx_q[16];
    size_t sfx_head, sfx_count;
};

const char *inq_fe_ui_text(const struct inq_frontend *fe,
                           const char *id,
                           const char *fallback);

const char *inq_fe_class_label(const struct inq_frontend *fe,
                               enum inq_player_class cls);

int32_t inq_fe_clamp_i32(int64_t value, int32_t lo, int32_t hi);

struct inq_rect_i32 inq_fe_calc_menu_fit(uint32_t vw, uint32_t vh);

struct inq_rect_i32 inq_fe_scale_rect(struct inq_rect_i32 fit,
                                      const int32_t box[4]);

bool inq_fe_rect_contains(struct inq_rect_i32 r, int32_t x, int32_t y);

const struct inq_ani *inq_fe_find_widget_anim(const struct inq_lgfx *gfx,
                                             const char *name);

const struct inq_ani_frame *inq_fe_pick_button_frame(const struct inq_ani *ani,
                                                    enum fe_button_state state, bool *out_exact);

bool inq_fe_main_btn_enabled(const struct inq_frontend *fe, int32_t idx);
extern const char *const inq_fe_slot_ctrl_names[2][4];
struct inq_rect_i32 inq_fe_slot_ctrl_rect(const struct inq_frontend *fe, int32_t ctrl,
                                         struct inq_rect_i32 fit);
struct inq_rect_i32 inq_fe_slot_row_rect(const struct inq_frontend *fe, int32_t vis_row,
                                        struct inq_rect_i32 fit);
int32_t inq_fe_slot_row_count(const struct inq_frontend *fe);
int32_t inq_fe_slot_max_scroll(const struct inq_frontend *fe);
bool inq_fe_slot_ctrl_enabled(const struct inq_frontend *fe, int32_t ctrl);
struct inq_rect_i32 inq_fe_options_ctrl_rect(const struct inq_frontend *fe,
                                            int32_t ctrl, struct inq_rect_i32 fit);
struct inq_rect_i32 inq_fe_opt_sub_ctrl_rect(const struct inq_frontend *fe,
                                            enum inq_fe_screen screen, int32_t ctrl,
                                            struct inq_rect_i32 fit);
int32_t inq_fe_opt_video_row_count(const struct inq_frontend *fe);
bool inq_fe_opt_video_row_value(const struct inq_frontend *fe, int32_t row,
                               uint32_t *out_w, uint32_t *out_h, bool *out_is_fullscreen);
struct inq_rect_i32 inq_fe_opt_video_row_rect(const struct inq_frontend *fe,
                                             int32_t vis_row, struct inq_rect_i32 fit);
struct inq_rect_i32 inq_fe_opt_audio_row_rect(const struct inq_frontend *fe,
                                             int32_t vis_row, struct inq_rect_i32 fit);
/* part: 0 = left pearl, 1 = right pearl, 2 = slider track. */
struct inq_rect_i32 inq_fe_opt_audio_btn_rect(const struct inq_frontend *fe,
                                             int32_t vis_row, int32_t part,
                                             struct inq_rect_i32 fit);
void inq_fe_opt_audio_slider_metrics(const struct inq_frontend *fe,
                                     int32_t *out_track_x, int32_t *out_track_w,
                                     int32_t *out_thumb_w, int32_t *out_travel);
struct inq_rect_i32 inq_fe_opt_audio_thumb_rect(const struct inq_frontend *fe,
                                               int32_t vis_row, uint32_t volume,
                                               struct inq_rect_i32 fit);
uint32_t inq_fe_opt_audio_row_volume(const struct inq_fe_options *opts, int32_t row);
struct inq_rect_i32 inq_fe_opt_controls_row_rect(const struct inq_frontend *fe,
                                                int32_t vis_row, struct inq_rect_i32 fit);
int32_t inq_fe_opt_max_scroll(const struct inq_frontend *fe, enum inq_fe_screen screen);
struct inq_rect_i32 inq_fe_main_btn_rect(const struct inq_frontend *fe,
                                        int32_t idx,
                                        struct inq_rect_i32 fit);

struct inq_rect_i32 inq_fe_diff_btn_rect(const struct inq_frontend *fe,
                                        int32_t idx,
                                        struct inq_rect_i32 fit);
struct inq_rect_i32 inq_fe_diff_eternal_rect(const struct inq_frontend *fe,
                                             int32_t ctrl, struct inq_rect_i32 fit);

struct inq_rect_i32 inq_fe_credits_arrow_rect(const struct inq_frontend *fe,
                                             int32_t idx,
                                             struct inq_rect_i32 fit);
int32_t inq_fe_credits_max_scroll(const struct inq_frontend *fe, struct inq_rect_i32 fit);
int32_t inq_fe_credits_line_step(const struct inq_frontend *fe, struct inq_rect_i32 fit);

struct inq_rect_i32 inq_fe_select_btn_rect(const struct inq_frontend *fe,
                                          int32_t idx,
                                          struct inq_rect_i32 fit);

struct inq_rect_i32 inq_fe_select_figure_rect(const struct inq_frontend *fe,
                                             int32_t cls_idx,
                                             struct inq_rect_i32 fit);
extern const char *const inq_fe_select_figure_names[INQ_CLASS_COUNT][2];
int32_t inq_fe_select_active_cls(const struct inq_frontend *fe);

struct inq_rect_i32 inq_fe_attrib_ctrl_rect(const struct inq_frontend *fe,
                                           int32_t ctrl,
                                           struct inq_rect_i32 fit);

struct inq_rect_i32 inq_fe_confirm_btn_rect(const struct inq_frontend *fe,
                                           int32_t idx,
                                           struct inq_rect_i32 fit);

#endif
