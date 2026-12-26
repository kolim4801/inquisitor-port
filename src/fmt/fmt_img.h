/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef INQ_FMT_FMT_IMG_H
#define INQ_FMT_FMT_IMG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "core/core.h"
#include "core/lru.h"

#define INQ_FMT_IMG_MAX_DIM 4096u
#define INQ_FMT_IMG_MAX_PIXELS (4096u * 4096u)
#define INQ_FMT_IMG_MAX_BYTES ((size_t)64u * 1024u * 1024u)
#define INQ_FMT_BFI_MAX_GLYPHS 65536u
#define INQ_FMT_ANI_MAX_FRAMES 4096u
#define INQ_FMT_FPF_MAX_CHUNKS 4096u
#define INQ_FMT_FPF_MAX_POINTS 65536u
#define INQ_FMT_FPF_MAX_RECS 4096u
#define INQ_FMT_LGFX_MAX_ANIMS 16384u
#define INQ_FMT_LGFX_MAX_DEPTH 32u
#define INQ_FMT_LGFX_MAX_NODES 1024u
#define INQ_FMT_LGFX_MAX_TOTAL_ANIMS 32768u
#define INQ_FMT_LGFX_MAX_TOTAL_FRAMES 65536u
#define INQ_FMT_LGFX_MAX_LIST_ITEMS 4096u
#define INQ_FMT_LGFX_MAX_SUB 64u
#define INQ_FMT_LGFX_MAX_CHAIN 1024u
#define INQ_FMT_LGFX_MAX_IDS 16384u
#define INQ_FMT_LGFX_MAX_TOTAL_WIDGETS 16384u
#define INQ_FMT_LGFX_MAX_TOTAL_SUBS 32768u
#define INQ_FMT_LGFX_MAX_TOTAL_GROUPS 16384u
#define INQ_FMT_LGFX_MAX_TOTAL_IDS 131072u
#define INQ_FMT_LGFX_MAX_TOTAL_ZGRID_CELLS (4u * 1024u * 1024u)
#define INQ_FMT_ZGRID_MAX_DIM 1024u
#define INQ_FMT_FX_MAX_KEYFRAMES 1024u
#define INQ_FMT_PATH_MAX 256u

enum inq_fmt_err {
    INQ_FMT_OK = 0,
    INQ_FMT_ERR_INVALID_ARG,
    INQ_FMT_ERR_TRUNCATED,
    INQ_FMT_ERR_BAD_MAGIC,
    INQ_FMT_ERR_UNSUPPORTED,
    INQ_FMT_ERR_BAD_DATA,
    INQ_FMT_ERR_OVERFLOW,
    INQ_FMT_ERR_OOM,
    INQ_FMT_ERR_IS_ANIM
};

const char *inq_fmt_err_str(enum inq_fmt_err err);

struct inq_img_info {
    uint32_t w, h;
    uint8_t bpp, has_alpha, top_down, rle;
};

struct inq_img_rgba {
    uint32_t w, h;
    uint8_t *rgba;
    size_t size_bytes;
};

void inq_img_rgba_free(struct inq_img_rgba *img);

enum inq_fmt_err inq_tga_probe(const uint8_t *buf, size_t len,
                              struct inq_img_info *info);
enum inq_fmt_err inq_tga_decode_into(const uint8_t *buf, size_t len,
                                    uint8_t *dst_rgba, size_t dst_cap,
                                    struct inq_img_info *info);
enum inq_fmt_err inq_tga_decode(const uint8_t *buf, size_t len,
                               struct inq_img_rgba *out);

enum inq_fmt_err inq_bmp_probe(const uint8_t *buf, size_t len,
                              struct inq_img_info *info);
enum inq_fmt_err inq_bmp_decode_into(const uint8_t *buf, size_t len,
                                    uint8_t *dst_rgba, size_t dst_cap,
                                    struct inq_img_info *info);
enum inq_fmt_err inq_bmp_decode(const uint8_t *buf, size_t len,
                               struct inq_img_rgba *out);
void inq_img_apply_luma_alpha(uint8_t *rgba, uint32_t w, uint32_t h);

struct inq_bfi_glyph {
    uint32_t codepoint;
    float u1, v1, u2, v2;
    int32_t width_a, width_b, width_c;
    int32_t rect_left, rect_top, rect_right, rect_bottom;
    int32_t char_ascent;
};

struct inq_bfi_font {
    char font_name[64];
    uint32_t font_size;
    int32_t line_gap;
    uint32_t default_char, break_char, color_op, alpha_op, src_blend, dst_blend, blend_op;
    uint8_t write_alpha, write_red, write_green, write_blue;
    float text_scale_x, text_scale_y;
    struct inq_bfi_glyph *glyphs;
    size_t glyph_count;
    const struct inq_bfi_glyph *ascii_lut[128];
    bool has_ascii_lut;
};

enum inq_fmt_err inq_bfi_parse(const uint8_t *buf, size_t len,
                              struct inq_bfi_font *out);
void inq_bfi_free(struct inq_bfi_font *font);
const struct inq_bfi_glyph *inq_bfi_find_glyph(const struct inq_bfi_font *font,
                                              uint32_t codepoint);

struct inq_fpf_rec {
    uint8_t raw[41];
};

struct inq_fpf {
    uint32_t version, payload_size;
    uint8_t primary_flags;
    uint32_t chunk_count, point_count;
    int32_t bbox[4];
    uint32_t tail_u32;
    uint8_t tail_u8;
    struct inq_fpf_rec *recs;
    size_t rec_count;
};

enum inq_fmt_err inq_fpf_parse(const uint8_t *buf, size_t len, struct inq_fpf *out);
void inq_fpf_free(struct inq_fpf *fpf);

enum inq_ani_kind {
    INQ_ANI_KIND_ANIM = 0,
    INQ_ANI_KIND_A002,
    INQ_ANI_KIND_A003,
    INQ_ANI_KIND_A004,
    INQ_ANI_KIND_A005,
    INQ_ANI_KIND_A006
};

struct inq_ani_frame {
    uint64_t cache_key;
    int32_t dx, dy;
    int32_t quad[8];
    uint32_t delay_ms;
    uint16_t color_key;
    uint16_t path_len;
    uint8_t has_quad;
    char path[INQ_FMT_PATH_MAX];
};

struct inq_ani_fx_keyframe {
    uint8_t corner_rgba[4][4];
    uint32_t delay_ms;
};

struct inq_ani {
    enum inq_ani_kind kind;
    uint32_t version;
    int32_t box[4];
    uint8_t enabled, has_fx, has_pdc;
    uint8_t has_zgrid;
    uint8_t blend_mode;
    uint8_t blend_flags;
    uint32_t zgrid_mw, zgrid_mh, zgrid_cw, zgrid_ch;
    uint32_t fx_kind, fx_keyframe_count;
    uint8_t has_fx_color;
    uint8_t fx_corner_rgba[4][4];
    struct inq_ani_fx_keyframe *fx_keyframes;
    uint32_t pdc_count;
    uint64_t footer_hash;
    struct inq_ani_frame *frames;
    size_t frame_count;
};

enum inq_fmt_err inq_ani_parse(const uint8_t *buf, size_t len, struct inq_ani *out);
void inq_ani_free(struct inq_ani *ani);

struct inq_lgfx_widget_sub {
    uint8_t kind;
    size_t anim_start;
    size_t anim_count;
};

struct inq_lgfx_widget {
    char name[INQ_FMT_PATH_MAX];
    uint32_t id;
    uint8_t flag;
    uint32_t sub_count;
    int32_t primary_anim_idx;
    struct inq_lgfx_widget_sub *subs;
    uint32_t *anim_indices;
    size_t anim_index_count;
    uint64_t payload_hash;
};

struct inq_lgfx_group {
    char name[INQ_FMT_PATH_MAX];
    uint32_t id;
    uint8_t flag;
    uint32_t tag;
    uint32_t *ids;
    size_t id_count;
};

struct inq_lgfx_zone {
    uint32_t flags;
    int32_t rect[4];
    uint32_t tag;
    uint8_t sub_flag;
    uint32_t *layer_ids;
    size_t layer_id_count;
    uint32_t *extra_ids;
    size_t extra_id_count;
};

struct inq_lgfx_node {
    char name[INQ_FMT_PATH_MAX];
    uint32_t id;
    uint8_t flag;
    uint8_t node_type;
    int32_t rect[4];
    uint32_t visible_anim_count;
    struct inq_ani *anims;
    size_t anim_count;
    uint8_t has_zgrid;
    uint8_t zgrid_hdr[12];
    uint32_t zgrid_mw, zgrid_mh, zgrid_cw, zgrid_ch;
    int16_t *zgrid_cells;
    struct inq_lgfx_widget *widgets;
    size_t widget_count;
    struct inq_lgfx_group *groups;
    size_t group_count;
    struct inq_lgfx_node *children;
    size_t child_count;
};

struct inq_lgfx {
    uint32_t version;
    uint8_t root_tag;
    int32_t root_rect[4];
    uint32_t root_id;
    uint8_t root_flag;
    char root_name[INQ_FMT_PATH_MAX];
    uint8_t root_layout[21];
    struct inq_ani *anims;
    size_t anim_count;
    size_t tail_offset, tail_bytes;
    uint8_t has_zgrid;
    uint8_t zgrid_hdr[12];
    uint32_t zgrid_mw, zgrid_mh, zgrid_cw, zgrid_ch;
    uint8_t has_tail_counts;
    uint32_t root_grp_count, root_widget_count;
    int16_t *zgrid_cells;
    struct inq_lgfx_widget *widgets;
    size_t widget_count;
    struct inq_lgfx_group *groups;
    size_t group_count;
    struct inq_lgfx_node *children;
    size_t child_count;
    struct inq_lgfx_zone *zones;
    size_t zone_count;
    size_t total_nodes;
    size_t total_anims;
};

enum inq_fmt_err inq_lgfx_parse(const uint8_t *buf, size_t len,
                               struct inq_lgfx *out);
void inq_lgfx_free(struct inq_lgfx *lgfx);

struct inq_img_cache;

uint64_t inq_img_cache_key_norm(const char *norm_path, size_t len, bool luma_alpha);

/** Create a byte-budgeted image cache, returning NULL on failure. */
struct inq_img_cache *inq_img_cache_create(size_t max_bytes, size_t bucket_hint);

/** Release the cache and all cached pixels. */
void inq_img_cache_destroy(struct inq_img_cache *cache);

/** Remove all cached images. */
void inq_img_cache_clear(struct inq_img_cache *cache);

void inq_img_cache_begin_frame(struct inq_img_cache *c);
void inq_img_cache_end_frame(struct inq_img_cache *c);

/** Copy current LRU usage and counters to out. */
void inq_img_cache_stats(const struct inq_img_cache *cache, struct inq_lru_stats *out);

enum inq_fmt_err inq_img_cache_put_rgba(struct inq_img_cache *cache, uint64_t key,
                                       const struct inq_img_info *info,
                                       const uint8_t *rgba, size_t rgba_bytes);

/** Decode and cache a TGA image under key. */
enum inq_fmt_err inq_img_cache_put_tga(struct inq_img_cache *cache, uint64_t key,
                                     const uint8_t *buf, size_t len);

/** Decode and cache a BMP image under key, optionally deriving alpha from luma. */
enum inq_fmt_err inq_img_cache_put_bmp(struct inq_img_cache *cache, uint64_t key,
                                     const uint8_t *buf, size_t len,
                                     bool luma_alpha);

/** Return borrowed RGBA pixels until the next cache mutation, or NULL on a miss. */
const uint8_t *inq_img_cache_get(struct inq_img_cache *cache, uint64_t key,
                                 struct inq_img_info *info);

/** As inq_img_cache_get, also returning the entry ID or zero on a miss. */
const uint8_t *inq_img_cache_get_id(struct inq_img_cache *cache, uint64_t key,
                                    struct inq_img_info *info, uint64_t *out_id);

/** Read cached image metadata without mutating LRU order or pin epoch. */
bool inq_img_cache_peek_info(const struct inq_img_cache *cache, uint64_t key,
                             struct inq_img_info *info);

#endif /* INQ_FMT_FMT_IMG_H */
