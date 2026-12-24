/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef INQ_FMT_FMT_ANIM2_H
#define INQ_FMT_FMT_ANIM2_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "fmt/fmt_img.h"

#define INQ_LP2_MAX_FRAMES 512u
#define INQ_LP2_MAX_DIM 4096u
#define INQ_LP2_MAX_PIXELS (4u * 1024u * 1024u)
#define INQ_LP2_MAX_DECODED_BYTES (64u * 1024u * 1024u)
#define INQ_LP2_MAX_TAIL_PAIRS 1024u
#define INQ_CHR_MAX_SLOTS 512u
#define INQ_CHR_MAX_TOTAL_FRAMES 16384u
#define INQ_PRO_MAX_PHASES 8u
#define INQ_XML2_MAX_ITEMS 2048u
#define INQ_XML2_MAX_BYTES (1u * 1024u * 1024u)

struct inq_lp2_frame_desc {
    int32_t x1, y1, x2, y2;
    uint32_t w, h, color_len, z_len, color_offset, z_offset, z_pixel_count;
    bool empty, implicit_to_tail, eof_sentinel, z_area_mismatch;
};

struct inq_lp2_base_frame {
    uint32_t delay_ms, w, h;
    int32_t dx, dy;
    uint16_t frame_idx;
    uint8_t ref_kind;
};

struct inq_lp2_base_slot {
    bool present;
    uint32_t anim_ver, frame_count;
    int32_t box_x, box_y, box_w, box_h;
    struct inq_lp2_base_frame *frames;
};

struct inq_lp2_pair {
    uint32_t a, b;
};

struct inq_lp2_equip_tail {
    uint32_t layer_id, kind, tag;
    uint32_t cnt_a, cnt_b, cnt_c;
    struct inq_lp2_pair *list_a;
    struct inq_lp2_pair *list_b;
    struct inq_lp2_pair *list_c;
};

struct inq_lp2 {
    bool is_base_char;
    bool has_step_deltas;
    int32_t step_dx[8], step_dy[8];
    uint32_t version, tail_off, frame_count;
    struct inq_lp2_frame_desc *frames;
    struct inq_lp2_base_slot *base_slots;
    size_t base_slot_count;
    struct inq_lp2_equip_tail equip;
};

enum inq_fmt_err inq_lp2_parse(const uint8_t *buf, size_t len, bool is_base_char,
                              struct inq_lp2 *out);
enum inq_fmt_err inq_lp2_decode_frame_rgba(const uint8_t *buf, size_t len,
                                         const struct inq_lp2 *lp2, uint32_t frame_idx,
                                         uint8_t *rgba_out, size_t rgba_cap,
                                         uint8_t *z_out_opt, size_t z_cap);
enum inq_fmt_err inq_lp2_validate_base_refs(const struct inq_lp2 *lp2,
                                            const uint32_t source_frame_counts[7]);
void inq_lp2_free(struct inq_lp2 *lp2);

enum inq_chr_kind {
    INQ_CHR_STANDARD = 0,
    INQ_CHR_PROJ_ARCH8 = 1,
    INQ_CHR_OFFSET_INDEX = 2
};

struct inq_chr_slot {
    bool present;
    struct inq_ani ani;
    char **paths;
    size_t path_count;
};

struct inq_chr_slot_cache {
    bool valid;
    int16_t death[8], hit[8], attack[8], combat_idle[8], idle[8];
    int16_t first_nonempty;
};

struct inq_chr {
    enum inq_chr_kind kind;
    uint16_t arch;
    uint32_t version_or_tag, slot_count, active_count;
    struct inq_chr_slot *slots;
    struct inq_chr_slot_cache slot_cache;
    bool has_proj_trailer;
    int32_t proj_trailer[8];
    uint32_t t004_count;
};

enum inq_fmt_err inq_chr_parse(const uint8_t *buf, size_t len, struct inq_chr *out);
void inq_chr_build_slot_cache(struct inq_chr *chr);
void inq_chr_free(struct inq_chr *chr);

struct inq_pro_entry {
    uint8_t flag;
    struct inq_ani ani;
};

struct inq_pro_phase {
    uint8_t hdr[9];
    uint32_t tail_u32;
    uint32_t entry_count;
    struct inq_pro_entry *entries;
};

struct inq_pro {
    uint8_t header[32];
    uint32_t phase_count;
    bool used_pdc14_fallback;
    struct inq_pro_phase *phases;
};

enum inq_fmt_err inq_pro_parse(const uint8_t *buf, size_t len, struct inq_pro *out);
void inq_pro_free(struct inq_pro *pro);

struct inq_prj_node {
    char name[256];
    uint32_t parent_id;
    uint32_t approx;
};

struct inq_prj_move {
    uint32_t char_id, item_id, proj_id;
    char name[64];
    uint32_t approx;
    int32_t move_idx;
    char sprite[96];
    int32_t dx, dy;
};

struct inq_prj {
    uint32_t version, version_minor, char_count, item_count, proj_count, move_count;
    struct inq_prj_node *chars;
    struct inq_prj_node *items;
    struct inq_prj_node *projs;
    struct inq_prj_move *moves;
};

struct inq_mve_named {
    char name[64];
};

struct inq_mve_abil_sound {
    char name[64];
    char sound[96];
};

struct inq_mve_move {
    char name[64];
    uint32_t weapon_id, spell_id;
    int32_t index;
    char sound[96], effect_back[96];
};

struct inq_mve {
    uint32_t version, version_minor, weapon_count, spell_count, move_count, abil_sound_count;
    struct inq_mve_named *weapons;
    struct inq_mve_named *spells;
    struct inq_mve_move *moves;
    struct inq_mve_abil_sound *abil_sounds;
};

struct inq_gfx_ini {
    int batch_load_character_gfx, create_log_file;
    int32_t tree_anim_basic_swing, tree_anim_max_rnd_delta,
        tree_anim_period_ms, tree_anim_max_rnd_period_delta_ms;
};

enum inq_fmt_err inq_prj_parse(const uint8_t *buf, size_t len, struct inq_prj *out);
void inq_prj_free(struct inq_prj *prj);
enum inq_fmt_err inq_mve_parse(const uint8_t *buf, size_t len, struct inq_mve *out);
void inq_mve_free(struct inq_mve *mve);
void inq_gfx_ini_defaults(struct inq_gfx_ini *out);
enum inq_fmt_err inq_gfx_ini_parse(const uint8_t *buf, size_t len, struct inq_gfx_ini *out);
int32_t inq_tree_sway_offset_px(const struct inq_gfx_ini *gfx, uint64_t instance_seed,
                               uint64_t time_ms);

struct inq_settings;

struct inq_d3dparams_ini {
    int start_windowed;
    uint32_t initial_screen_width;
    uint32_t initial_screen_height;
    uint32_t max_refresh_rate;
    int allow_non_pow2_textures;
    int want_motion_blur;
    uint32_t vertex_buffer_flush_num_vertices;
    uint32_t max_point_primitive_count;
    uint32_t max_line_primitive_count;
    uint32_t max_triangle_primitive_count;
    uint32_t fullscreen_presentation_interval;
};

void inq_d3dparams_ini_defaults(struct inq_d3dparams_ini *out);
enum inq_fmt_err inq_d3dparams_ini_parse(const uint8_t *buf, size_t len,
                                         struct inq_d3dparams_ini *out);
bool inq_d3dparams_wants_vsync(const struct inq_d3dparams_ini *d3d);
void inq_settings_apply_d3dparams(struct inq_settings *cfg,
                                  const struct inq_d3dparams_ini *d3d,
                                  bool apply_display);

#endif /* INQ_FMT_FMT_ANIM2_H */
