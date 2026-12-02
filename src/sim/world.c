/* SPDX-License-Identifier: GPL-3.0-or-later */

#include "sim/world.h"

#include "core/core.h"
#include "fmt/fmt_textxml.h"
#include "input/input.h"
#include "vfs/vfs.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WORLD_Q16 INT64_C(65536)

enum world_asset { ASSET_GFX, ASSET_MAP, ASSET_MPS, ASSET_FONT, ASSET_CHR };

static bool load_asset(struct inq_vfs *vfs, const char *path,
                       enum world_asset type, void *out)
{
    uint8_t *raw;
    size_t len;
    if (inq_vfs_read_alloc(vfs, path, &raw, &len) != INQ_VFS_OK)
        return false;

    enum inq_fmt_err err = INQ_FMT_ERR_INVALID_ARG;
    switch (type) {
    case ASSET_GFX:  err = inq_lgfx_parse(raw, len, out); break;
    case ASSET_MAP:  err = inq_map_parse(raw, len, out); break;
    case ASSET_MPS:  err = inq_mps_parse(raw, len, out); break;
    case ASSET_FONT: err = inq_bfi_parse(raw, len, out); break;
    case ASSET_CHR:  err = inq_chr_parse(raw, len, out); break;
    }
    free(raw);
    return err == INQ_FMT_OK;
}

static bool load_level_asset(struct inq_world *w, const char *ext,
                             enum world_asset type, void *out)
{
    char path[INQ_FMT_PATH_MAX];
    snprintf(path, sizeof(path), "graphics/%s_pri.%s", w->level_name, ext);
    if (load_asset(w->vfs, path, type, out))
        return true;
    snprintf(path, sizeof(path), "graphics/%s.%s", w->level_name, ext);
    return load_asset(w->vfs, path, type, out);
}

static char ascii_lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + ('a' - 'A')) : c;
}

static bool ascii_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static bool slice_equal(const char *s, size_t len, const char *key)
{
    if (len != strlen(key))
        return false;
    for (size_t i = 0; i < len; ++i) {
        if (ascii_lower(s[i]) != ascii_lower(key[i]))
            return false;
    }
    return true;
}

static bool tag_is(const struct inq_xml_tok *tok, const char *name)
{
    return slice_equal(tok->name, tok->name_len, name);
}

static bool attr_is(const struct inq_xml_tok *tok, const char *name, const char *value)
{
    size_t i = 0;
    const char *attrs = tok->attrs;
    /* The scanner has already validated the attribute delimiters. */
    while (i < tok->attrs_len) {
        while (i < tok->attrs_len && ascii_space(attrs[i]))
            ++i;
        size_t key = i;
        while (i < tok->attrs_len && attrs[i] != '=' && !ascii_space(attrs[i]))
            ++i;
        size_t key_len = i - key;
        while (i < tok->attrs_len && attrs[i] != '=')
            ++i;
        if (i == tok->attrs_len)
            break;
        ++i;
        while (i < tok->attrs_len && ascii_space(attrs[i]))
            ++i;
        if (i == tok->attrs_len)
            break;
        char quote = attrs[i++];
        size_t start = i;
        while (i < tok->attrs_len && attrs[i] != quote)
            ++i;
        if (i == tok->attrs_len)
            break;
        if (slice_equal(attrs + key, key_len, name))
            return slice_equal(attrs + start, i - start, value);
        ++i;
    }
    return false;
}

static char *load_xml(struct inq_world *w, const char *path, size_t *xml_len)
{
    uint8_t *raw;
    size_t len;
    if (inq_vfs_read_alloc(w->vfs, path, &raw, &len) != INQ_VFS_OK)
        return NULL;

    char *xml = NULL;
    enum inq_fmt_err err = inq_textxml_to_utf8(raw, len, &xml, xml_len);
    free(raw);
    if (err != INQ_FMT_OK) {
        free(xml);
        return NULL;
    }
    return xml;
}

static void copy_slice(char *out, size_t cap, const char *text, size_t len)
{
    if (len >= cap) {
        len = cap - 1u;
        while (len > 0u && ((unsigned char)text[len] & 0xc0u) == 0x80u)
            --len;
    }
    memcpy(out, text, len);
    out[len] = '\0';
}

static void lower_string(char *s)
{
    for (; *s; ++s)
        *s = *s == '\\' ? '/' : ascii_lower(*s);
}

struct quest_xml {
    struct inq_world *w;
    bool active;
};

static bool scan_quest_text(const struct inq_xml_tok *tok, void *user)
{
    struct quest_xml *ctx = user;
    if (tok->kind == INQ_XML_TOK_TEXT) {
        if (ctx->active) {
            char *line = ctx->w->str_quest_written;
            size_t used = strlen(line);
            copy_slice(line + used, sizeof(ctx->w->str_quest_written) - used,
                       tok->text, tok->text_len);
        }
    } else if (tag_is(tok, "string")) {
        if (tok->kind == INQ_XML_TOK_OPEN && attr_is(tok, "id", "QuestWritten")) {
            ctx->active = true;
            ctx->w->str_quest_written[0] = '\0';
        } else if (tok->kind == INQ_XML_TOK_CLOSE && ctx->active) {
            ctx->active = false;
            return true;
        }
    }
    return true;
}

struct level_xml {
    const char *name;
    bool active, reading_travel, has_travel, has_script;
    int32_t x, y;
};

static bool parse_travel(const char *text, size_t len, int32_t *x, int32_t *y)
{
    int32_t coords[2];
    const char *end = text + len;
    for (size_t i = 0; i < 2u; ++i) {
        while (text < end && ascii_space(*text))
            ++text;
        if (text == end)
            return false;
        bool negative = *text == '-';
        if (negative || *text == '+')
            ++text;
        if (text == end || *text < '0' || *text > '9')
            return false;
        int64_t value = 0;
        int64_t limit = negative ? -(int64_t)INT32_MIN : INT32_MAX;
        do {
            value = value * 10 + (*text++ - '0');
            if (value > limit)
                return false;
        } while (text < end && *text >= '0' && *text <= '9');
        coords[i] = (int32_t)(negative ? -value : value);
        if (i == 0u && (text == end || !ascii_space(*text)))
            return false;
    }
    while (text < end && ascii_space(*text))
        ++text;
    if (text != end)
        return false;
    *x = coords[0];
    *y = coords[1];
    return true;
}

static bool scan_level(const struct inq_xml_tok *tok, void *user)
{
    struct level_xml *ctx = user;
    if (tok->kind == INQ_XML_TOK_TEXT) {
        if (ctx->active && ctx->reading_travel &&
            parse_travel(tok->text, tok->text_len, &ctx->x, &ctx->y))
            ctx->has_travel = true;
    } else if (tag_is(tok, "level")) {
        if (ctx->active && tok->kind == INQ_XML_TOK_CLOSE) {
            ctx->active = false;
            ctx->reading_travel = false;
            return true;
        }
        ctx->active = tok->kind == INQ_XML_TOK_OPEN && attr_is(tok, "name", ctx->name);
    } else if (ctx->active) {
        if (tag_is(tok, "mapTravelPos"))
            ctx->reading_travel = tok->kind == INQ_XML_TOK_OPEN;
        else if (tag_is(tok, "firstScript") && tok->kind != INQ_XML_TOK_CLOSE)
            ctx->has_script = true;
    }
    return true;
}

static int32_t load_chr(struct inq_world *w, const char *name)
{
    for (size_t i = 0; i < w->chr_count; ++i) {
        if (strcmp(w->chrs[i].name, name) == 0)
            return (int32_t)i;
    }
    if (w->chr_count == INQ_WORLD_MAX_CHRS)
        return -1;

    char path[INQ_FMT_PATH_MAX];
    snprintf(path, sizeof(path), "animations/%s.chr", name);
    struct inq_world_chr_entry *entry = &w->chrs[w->chr_count];
    if (!load_asset(w->vfs, path, ASSET_CHR, &entry->chr))
        return -1;
    copy_slice(entry->name, sizeof(entry->name), name, strlen(name));
    entry->loaded = true;
    return (int32_t)w->chr_count++;
}

struct npc_xml {
    struct inq_world *w;
    bool active;
    enum { NPC_NO_FIELD, NPC_NAME, NPC_LAYER } field;
    char id[41];
    char layer[64];
};

static bool scan_npc(const struct inq_xml_tok *tok, void *user)
{
    struct npc_xml *ctx = user;
    if (tok->kind == INQ_XML_TOK_TEXT) {
        if (!ctx->active || ctx->field == NPC_NO_FIELD)
            return true;
        const char *text = tok->text;
        size_t len = tok->text_len;
        while (len > 0u && ascii_space(*text)) {
            ++text;
            --len;
        }
        while (len > 0u && ascii_space(text[len - 1u]))
            --len;
        if (ctx->field == NPC_NAME && len < sizeof(ctx->id))
            copy_slice(ctx->id, sizeof(ctx->id), text, len);
        else if (ctx->field == NPC_LAYER && len < sizeof(ctx->layer))
            copy_slice(ctx->layer, sizeof(ctx->layer), text, len);
    } else if (tag_is(tok, "CharType")) {
        if (tok->kind == INQ_XML_TOK_CLOSE && ctx->active &&
            ctx->id[0] && ctx->layer[0]) {
            lower_string(ctx->layer);
            int32_t index = -1;
            bool matched = false;
            for (size_t i = 0; i < ctx->w->npc_count; ++i) {
                struct inq_world_npc *npc = &ctx->w->npcs[i];
                if (npc->chr_index < 0 && slice_equal(ctx->id, strlen(ctx->id), npc->id)) {
                    if (!matched) {
                        index = load_chr(ctx->w, ctx->layer);
                        matched = true;
                    }
                    npc->chr_index = index;
                }
            }
        }
        ctx->active = tok->kind == INQ_XML_TOK_OPEN;
        ctx->field = NPC_NO_FIELD;
        ctx->id[0] = '\0';
        ctx->layer[0] = '\0';
    } else if (ctx->active) {
        ctx->field = NPC_NO_FIELD;
        if (tok->kind == INQ_XML_TOK_OPEN) {
            if (tag_is(tok, "name"))
                ctx->field = NPC_NAME;
            else if (tag_is(tok, "MainLayer"))
                ctx->field = NPC_LAYER;
        }
    }
    return true;
}

static void load_npcs(struct inq_world *w)
{
    w->npc_count = w->level_map.npc_count;
    if (w->npc_count > INQ_WORLD_MAX_NPCS)
        w->npc_count = INQ_WORLD_MAX_NPCS;
    for (size_t i = 0; i < w->npc_count; ++i) {
        const struct inq_map_npc *src = &w->level_map.npcs[i];
        struct inq_world_npc *npc = &w->npcs[i];
        npc->x = src->x;
        npc->y = src->y;
        npc->chr_index = -1;
        memcpy(npc->id, src->id, sizeof(npc->id));
        npc->id[sizeof(npc->id) - 1u] = '\0';
    }

    if (w->npc_count > 0u) {
        size_t len;
        char *xml = load_xml(w, "data/main.cht", &len);
        if (xml) {
            struct npc_xml ctx = { .w = w };
            inq_textxml_scan(xml, len, scan_npc, &ctx);
            free(xml);
        }
    }
}

static int32_t clamp_coord(int64_t value, int32_t low, int32_t high)
{
    if (value < low)
        return low;
    if (value > high)
        return high;
    return (int32_t)value;
}

static void load_bounds(struct inq_world *w)
{
    const int32_t *rect = w->level_gfx.root_rect;
    if (w->level_gfx.child_count > 0u) {
        const int32_t *child = w->level_gfx.children[0].rect;
        if (child[2] > 0 && child[3] > 0)
            rect = child;
    }

    if (rect[2] > 0 && rect[3] > 0) {
        w->world_min_x = rect[0];
        w->world_min_y = rect[1];
        w->world_max_x = clamp_coord((int64_t)rect[0] + rect[2], INT32_MIN, INT32_MAX);
        w->world_max_y = clamp_coord((int64_t)rect[1] + rect[3], INT32_MIN, INT32_MAX);
    } else {
        w->world_max_x = 9600;
        w->world_max_y = 7000;
    }
}

static int32_t midpoint(int32_t low, int32_t high)
{
    return (int32_t)(((int64_t)low + high) / 2);
}

static double edge_projection(double rx, double ry, double dx, double dy)
{
    double len2 = dx * dx + dy * dy;
    double t = len2 > 0.0 ? (rx * dx + ry * dy) / len2 : 0.0;
    if (t < 0.0) return 0.0;
    if (t > 1.0) return 1.0;
    return t;
}

static void snap_spawn_walkable(const struct inq_world *w, int32_t *x, int32_t *y)
{
    const struct inq_mps *mps = &w->level_mps;
    if (!w->has_level_mps || mps->poly_count == 0u) {
        *x = clamp_coord(*x, w->world_min_x, w->world_max_x);
        *y = clamp_coord(*y, w->world_min_y, w->world_max_y);
        return;
    }
    if (inq_mps_point_walkable(mps, *x, *y, NULL))
        return;

    static const int offsets[] = { 0, -1, 1 };
    bool found = false;
    double best_dist = 0.0;
    int32_t best_x = *x, best_y = *y;
    for (unsigned pass = 0u; pass < 2u && !found; ++pass) {
        for (size_t pi = 0u; pi < mps->poly_count; ++pi) {
            const struct inq_mps_poly *p = &mps->polys[pi];
            size_t start = p->vert_start, count = p->vert_count;
            if (!mps->verts || count < 3u || start > mps->vert_count ||
                count > mps->vert_count - start)
                continue;

            double bx = *x < p->min_x ? (double)p->min_x - *x :
                        *x > p->max_x ? (double)*x - p->max_x : 0.0;
            double by = *y < p->min_y ? (double)p->min_y - *y :
                        *y > p->max_y ? (double)*y - p->max_y : 0.0;
            if (found && bx * bx + by * by >= best_dist)
                continue;

            const struct inq_mps_vert *verts = &mps->verts[start];
            size_t edges = pass == 0u ? count : 1u;
            for (size_t i = 0u; i < edges; ++i) {
                struct inq_world_point candidates[11];
                size_t used = 0u;
                if (pass == 0u) {
                    const struct inq_mps_vert *a = &verts[i];
                    const struct inq_mps_vert *b = &verts[(i + 1u) % count];
                    double dx = (double)b->x - a->x, dy = (double)b->y - a->y;
                    double t = edge_projection((double)*x - a->x, (double)*y - a->y, dx, dy);
                    double px = a->x + t * dx, py = a->y + t * dy;
                    int64_t ix = (int64_t)(px + (px < 0.0 ? -0.5 : 0.5));
                    int64_t iy = (int64_t)(py + (py < 0.0 ? -0.5 : 0.5));
                    for (size_t ox = 0u; ox < 3u; ++ox) {
                        for (size_t oy = 0u; oy < 3u; ++oy) {
                            int64_t cx = ix + offsets[ox], cy = iy + offsets[oy];
                            if (cx >= INT32_MIN && cx <= INT32_MAX &&
                                cy >= INT32_MIN && cy <= INT32_MAX)
                                candidates[used++] = (struct inq_world_point){ (int32_t)cx, (int32_t)cy };
                        }
                    }
                    candidates[used++] = (struct inq_world_point){ a->x, a->y };
                    candidates[used++] = (struct inq_world_point){ b->x, b->y };
                } else {
                    int64_t sx = 0, sy = 0;
                    for (size_t j = 0u; j < count; ++j) {
                        sx += verts[j].x;
                        sy += verts[j].y;
                    }
                    candidates[used++] = (struct inq_world_point){
                        midpoint(p->min_x, p->max_x), midpoint(p->min_y, p->max_y)
                    };
                    candidates[used++] = (struct inq_world_point){
                        (int32_t)(sx / (int64_t)count), (int32_t)(sy / (int64_t)count)
                    };
                }

                for (size_t j = 0u; j < used; ++j) {
                    int32_t cx = candidates[j].x, cy = candidates[j].y;
                    double dx = (double)cx - *x, dy = (double)cy - *y;
                    double dist = dx * dx + dy * dy;
                    if ((!found || dist < best_dist) && inq_mps_point_in_poly(mps, pi, cx, cy)) {
                        found = true;
                        best_dist = dist;
                        best_x = cx;
                        best_y = cy;
                    }
                }
            }
        }
    }
    if (found) {
        *x = best_x;
        *y = best_y;
    }
}

static bool has_valid_tga(const struct inq_vfs *vfs, const char *path)
{
    uint8_t *raw = NULL;
    size_t len = 0u;
    if (inq_vfs_read_alloc(vfs, path, &raw, &len) != INQ_VFS_OK) {
        free(raw);
        return false;
    }
    struct inq_img_rgba img = { 0 };
    bool ok = inq_tga_decode(raw, len, &img) == INQ_FMT_OK &&
              img.w > 0u && img.h > 0u;
    inq_img_rgba_free(&img);
    free(raw);
    return ok;
}

bool inq_world_init(struct inq_world *w, const char *gamedata_dir,
                    const char *level_name, bool has_spawn_override,
                    int32_t spawn_x, int32_t spawn_y, uint32_t vw, uint32_t vh)
{
    if (!w || !gamedata_dir || !gamedata_dir[0])
        return false;
    memset(w, 0, sizeof(*w));
    w->hp = w->max_hp = 100;
    w->stamina = w->max_stamina = 100;
    w->mana = w->max_mana = 100;
    copy_slice(w->gamedata_dir, sizeof(w->gamedata_dir), gamedata_dir, strlen(gamedata_dir));
    if (!level_name || !level_name[0])
        level_name = "hillbrandt";
    if (strlen(level_name) >= sizeof(w->level_name))
        goto fail;
    copy_slice(w->level_name, sizeof(w->level_name), level_name, strlen(level_name));
    lower_string(w->level_name);

    struct inq_vfs_mount_opts opts;
    inq_vfs_mount_opts_default(&opts);
    opts.include_audio = false;
    opts.include_video = false;
    w->vfs = inq_vfs_create();
    if (!w->vfs || inq_vfs_mount_gamedata(w->vfs, gamedata_dir, &opts) != INQ_VFS_OK)
        goto fail;
    w->img_cache = inq_img_cache_create(48u * 1024u * 1024u, 512u);
    if (!w->img_cache)
        goto fail;

    w->has_level_gfx = load_level_asset(w, "gfx", ASSET_GFX, &w->level_gfx);
    if (!w->has_level_gfx)
        goto fail;
    for (size_t c = 0; c < w->level_gfx.child_count && !w->has_multi_fx; ++c) {
        const struct inq_lgfx_node *node = &w->level_gfx.children[c];
        for (size_t a = 0; a < node->anim_count; ++a) {
            const struct inq_ani *ani = &node->anims[a];
            if (ani->enabled && ani->fx_keyframes && ani->fx_keyframe_count > 1u) {
                w->has_multi_fx = true;
                break;
            }
        }
    }
    w->has_level_map = load_level_asset(w, "map", ASSET_MAP, &w->level_map);
    w->has_level_mps = load_level_asset(w, "mps", ASSET_MPS, &w->level_mps);
    if (w->has_level_mps && w->level_mps.verts) {
        for (size_t v = 0u; v < w->level_mps.vert_count; ++v) {
            if ((w->level_mps.verts[v].edge & UINT32_C(0x80000000)) != 0u) {
                w->mps_has_portals = true;
                break;
            }
        }
    }
    load_bounds(w);

    size_t xml_len;
    char *xml = load_xml(w, "local/texts.txt", &xml_len);
    if (xml) {
        struct quest_xml quest = { .w = w };
        inq_textxml_scan(xml, xml_len, scan_quest_text, &quest);
        free(xml);
    }

    struct level_xml level = { .name = w->level_name };
    xml = load_xml(w, "data/levelsinfo.txt", &xml_len);
    if (xml) {
        inq_textxml_scan(xml, xml_len, scan_level, &level);
        free(xml);
    }
    if (level.has_script && w->str_quest_written[0])
        inq_world_push_log(w, w->str_quest_written);

    if (!has_spawn_override) {
        if (strcmp(w->level_name, "hillbrandt") == 0) {
            spawn_x = 7610;
            spawn_y = 6160;
        } else if (level.has_travel) {
            spawn_x = level.x;
            spawn_y = level.y;
        } else if (w->has_level_mps && w->level_mps.poly_count > 0u) {
            const struct inq_mps_poly *poly = &w->level_mps.polys[0];
            spawn_x = midpoint(poly->min_x, poly->max_x);
            spawn_y = midpoint(poly->min_y, poly->max_y);
        } else {
            spawn_x = midpoint(w->world_min_x, w->world_max_x);
            spawn_y = midpoint(w->world_min_y, w->world_max_y);
        }
    }
    snap_spawn_walkable(w, &spawn_x, &spawn_y);
    w->player_x = spawn_x;
    w->player_y = spawn_y;
    w->player_x_q16 = (int64_t)spawn_x * WORLD_Q16;
    w->player_y_q16 = (int64_t)spawn_y * WORLD_Q16;

    w->has_ui_gfx = load_asset(w->vfs, "graphics/ui/paladin.gfx", ASSET_GFX, &w->ui_gfx);
    w->has_portrait = has_valid_tga(w->vfs, "graphics/ui/portraits/portrait_paladin_1.tga");
    w->has_font_main = load_asset(w->vfs, "local/fnt/nosferatu.bfi", ASSET_FONT, &w->font_main);
    w->has_font_small = load_asset(w->vfs, "local/fnt/nosferatus.bfi", ASSET_FONT, &w->font_small);

    static const char *const paths[INQ_WORLD_MAX_LP2_LAYERS] = {
        "animations/hlavni_postavy/paladin/base_char-noweap-walk.lp2",
        "animations/hlavni_postavy/paladin/zasteranormal-noweap-walk.lp2",
        "animations/hlavni_postavy/paladin/tesak_v1_k1-noweap-walk.lp2",
        "animations/hlavni_postavy/paladin/pestnistit_v1_k1-noweap-walk.lp2"
    };
    for (size_t i = 0; i < INQ_WORLD_MAX_LP2_LAYERS; ++i) {
        struct inq_world_lp2_layer *layer = &w->lp2_layers[i];
        if (inq_vfs_read_alloc(w->vfs, paths[i], &layer->raw, &layer->raw_len) == INQ_VFS_OK) {
            layer->loaded = inq_lp2_parse(layer->raw, layer->raw_len, i == 0u,
                                          &layer->lp2) == INQ_FMT_OK;
            if (!layer->loaded) {
                free(layer->raw);
                layer->raw = NULL;
                layer->raw_len = 0;
            }
        }
    }
    load_npcs(w);
    inq_world_update_camera(w, vw, vh);
    inq_world_ensure_player_sprite(w);
    return true;

fail:
    inq_world_destroy(w);
    return false;
}

void inq_world_destroy(struct inq_world *w)
{
    if (!w)
        return;
    free(w->player_rgba);
    for (size_t i = 0; i < INQ_WORLD_MAX_LP2_LAYERS; ++i) {
        inq_lp2_free(&w->lp2_layers[i].lp2);
        free(w->lp2_layers[i].raw);
    }
    for (size_t i = 0; i < w->chr_count; ++i)
        inq_chr_free(&w->chrs[i].chr);
    inq_bfi_free(&w->font_main);
    inq_bfi_free(&w->font_small);
    inq_lgfx_free(&w->ui_gfx);
    inq_lgfx_free(&w->level_gfx);
    inq_map_free(&w->level_map);
    inq_mps_free(&w->level_mps);
    inq_img_cache_destroy(w->img_cache);
    inq_vfs_destroy(w->vfs);
    memset(w, 0, sizeof(*w));
}

void inq_world_push_log(struct inq_world *w, const char *utf8_line)
{
    if (!w || !utf8_line || !utf8_line[0])
        return;
    if (w->log_count == INQ_WORLD_LOG_MAX) {
        memmove(w->log_lines, w->log_lines + 1,
                (INQ_WORLD_LOG_MAX - 1u) * sizeof(w->log_lines[0]));
        --w->log_count;
    }
    copy_slice(w->log_lines[w->log_count], sizeof(w->log_lines[0]),
               utf8_line, strlen(utf8_line));
    ++w->log_count;
    ++w->log_seq;
}

void inq_world_update_camera(struct inq_world *w, uint32_t vw, uint32_t vh)
{
    if (!w)
        return;
    vw = vw ? vw : 800u;
    vh = vh ? vh : 600u;
    int64_t cx = (int64_t)w->player_x - vw / 2u;
    int64_t cy = (int64_t)w->player_y - vh / 2u;
    int32_t max_x = clamp_coord((int64_t)w->world_max_x - vw,
                                w->world_min_x, w->world_max_x);
    int32_t max_y = clamp_coord((int64_t)w->world_max_y - vh,
                                w->world_min_y, w->world_max_y);
    w->cam_x = clamp_coord(cx, w->world_min_x, max_x);
    w->cam_y = clamp_coord(cy, w->world_min_y, max_y);
}

bool inq_world_ensure_player_sprite(struct inq_world *w)
{
    if (!w || !w->lp2_layers[0].loaded)
        return false;

    bool keep_prev = w->cached_valid && w->player_rgba &&
                     w->player_w > 0u && w->player_h > 0u;
    const struct inq_lp2 *base = &w->lp2_layers[0].lp2;
    uint32_t slot = (w->player_moving ? 8u : 0u) + (uint32_t)(w->player_dir & 7u);
    const struct inq_lp2_base_slot *bs =
        slot < base->base_slot_count ? &base->base_slots[slot] : NULL;
    if (!bs || !bs->present || bs->frame_count == 0u) {
        /* Prefer slots 0–15, then continue through the remaining slots. */
        for (slot = 0; slot < base->base_slot_count; ++slot) {
            bs = &base->base_slots[slot];
            if (bs->present && bs->frame_count > 0u)
                break;
        }
        if (slot == base->base_slot_count)
            return false;
    }

    uint32_t f = w->anim_frame % bs->frame_count;
    uint32_t resolved_f = f;
    uint32_t fidx = bs->frames[f].frame_idx;
    if (fidx >= base->frame_count || base->frames[fidx].empty) {
        for (uint32_t step = 1u; step < bs->frame_count; ++step) {
            uint32_t cand = (uint32_t)(((uint64_t)f + bs->frame_count - step) %
                                       bs->frame_count);
            uint32_t cfidx = bs->frames[cand].frame_idx;
            if (cfidx < base->frame_count && !base->frames[cfidx].empty) {
                resolved_f = cand;
                fidx = cfidx;
                break;
            }
        }
    }
    if (fidx >= base->frame_count || base->frames[fidx].empty)
        return keep_prev;
    if (w->cached_valid && w->cached_slot == slot &&
        w->cached_frame == resolved_f && w->player_rgba)
        return true;

    const struct inq_lp2_frame_desc *base_fd = &base->frames[fidx];
    int32_t ux1 = base_fd->x1, uy1 = base_fd->y1;
    int32_t ux2 = base_fd->x2, uy2 = base_fd->y2;
    const struct inq_lp2_frame_desc *frames[INQ_WORLD_MAX_LP2_LAYERS] = {0};
    for (size_t i = 0; i < INQ_WORLD_MAX_LP2_LAYERS; ++i) {
        const struct inq_world_lp2_layer *layer = &w->lp2_layers[i];
        if (!layer->loaded || fidx >= layer->lp2.frame_count)
            continue;
        const struct inq_lp2_frame_desc *fd = &layer->lp2.frames[fidx];
        if (fd->empty)
            continue;
        frames[i] = fd;
        if (fd->x1 < ux1) ux1 = fd->x1;
        if (fd->y1 < uy1) uy1 = fd->y1;
        if (fd->x2 > ux2) ux2 = fd->x2;
        if (fd->y2 > uy2) uy2 = fd->y2;
    }
    int64_t width = (int64_t)ux2 - ux1, height = (int64_t)uy2 - uy1;
    if (width <= 0 || height <= 0 || width > 1024 || height > 1024)
        return keep_prev;
    uint32_t uw = (uint32_t)width, uh = (uint32_t)height;
    size_t pixels = (size_t)uw * uh;

    if (pixels > SIZE_MAX / 4u)
        return keep_prev;
    uint8_t *out_rgba = calloc(pixels, 4u);
    uint8_t *zbuf = calloc(pixels, 1u);
    if (!out_rgba || !zbuf) {
        free(out_rgba);
        free(zbuf);
        return keep_prev;
    }

    for (size_t i = 0; i < INQ_WORLD_MAX_LP2_LAYERS; ++i) {
        const struct inq_lp2_frame_desc *fd = frames[i];
        if (!fd || fd->w == 0u || fd->h == 0u)
            continue;
        const struct inq_world_lp2_layer *layer = &w->lp2_layers[i];
        size_t area = (size_t)fd->w * fd->h;
        size_t z_need = fd->z_pixel_count > area ? fd->z_pixel_count : area;
        bool has_z = fd->z_len > 0u && fd->z_pixel_count > 0u;
        uint8_t *tmp_rgba = malloc(area * 4u);
        uint8_t *tmp_z = has_z ? calloc(z_need, 1u) : NULL;
        if (!tmp_rgba || (has_z && !tmp_z) ||
            inq_lp2_decode_frame_rgba(layer->raw, layer->raw_len, &layer->lp2,
                                      fidx, tmp_rgba, area * 4u, tmp_z,
                                      has_z ? z_need : 0u) != INQ_FMT_OK) {
            free(tmp_z);
            free(tmp_rgba);
            free(out_rgba);
            free(zbuf);
            return keep_prev;
        }

        size_t x_offset = (size_t)((int64_t)fd->x1 - ux1);
        size_t y_offset = (size_t)((int64_t)fd->y1 - uy1);
        for (uint32_t y = 0; y < fd->h; ++y) {
            for (uint32_t x = 0; x < fd->w; ++x) {
                size_t sidx = (size_t)y * fd->w + x;
                const uint8_t *src = tmp_rgba + sidx * 4u;
                if (src[3] == 0u)
                    continue;
                size_t didx = (y_offset + y) * uw + x_offset + x;
                uint8_t *dst = out_rgba + didx * 4u;
                uint8_t zv = (has_z && sidx < fd->z_pixel_count) ? tmp_z[sidx] : 255u;
                if (i == 0u || dst[3] == 0u || zv >= zbuf[didx]) {
                    memcpy(dst, src, 4u);
                    zbuf[didx] = zv;
                }
            }
        }
        free(tmp_z);
        free(tmp_rgba);
    }
    free(zbuf);
    free(w->player_rgba);
    w->player_rgba = out_rgba;
    w->player_rgba_cap = pixels * 4u;
    w->player_w = uw;
    w->player_h = uh;
    w->player_off_x = (int32_t)((int64_t)ux1 - midpoint(base_fd->x1, base_fd->x2));
    w->player_off_y = (int32_t)((int64_t)uy1 - base_fd->y2 + 9);
    w->cached_slot = slot;
    w->cached_frame = resolved_f;
    w->cached_valid = true;
    return true;
}

const struct inq_lgfx_node *inq_world_find_ui_child(const struct inq_lgfx_node *children,
                                                    size_t count, const char *name)
{
    for (size_t i = 0; i < count; ++i) {
        if (strcmp(children[i].name, name) == 0)
            return &children[i];
    }
    return NULL;
}

const struct inq_lgfx_node *inq_world_main_hud(const struct inq_world *w)
{
    if (!w)
        return NULL;
    const struct inq_lgfx_node *unislots =
        inq_world_find_ui_child(w->ui_gfx.children, w->ui_gfx.child_count, "unislots_uic");
    return unislots ? inq_world_find_ui_child(unislots->children, unislots->child_count,
                                             "main_uic") : NULL;
}

static const char *parse_hud_anchor(const char *start, int32_t *x, int32_t *y)
{
    char *end;
    intmax_t px = strtoimax(start, &end, 10);
    if (end == start || *end != ',' || px < INT32_MIN || px > INT32_MAX)
        return NULL;
    start = end + 1;
    intmax_t py = strtoimax(start, &end, 10);
    if (end == start || *end != ')' || py < INT32_MIN || py > INT32_MAX)
        return NULL;
    *x = (int32_t)px;
    *y = (int32_t)py;
    return end + 1;
}

static bool widget_in_group(const struct inq_lgfx_widget *widget,
                            const struct inq_lgfx_group *group)
{
    if (!group)
        return true;
    for (size_t i = 0; i < group->id_count; ++i) {
        if (group->ids[i] == widget->id)
            return true;
    }
    return false;
}

static int64_t hud_percent(int64_t extent, int32_t percent)
{
    /* Divide first so even the widest animation bounds fit in int64_t. */
    return (extent / 100) * percent + ((extent % 100) * percent) / 100;
}

static void align_hud_widgets(const struct inq_lgfx_node *node,
                              const struct inq_lgfx_widget *widgets, size_t count,
                              const struct inq_lgfx_group *group, const char *name,
                              uint32_t vw, uint32_t vh,
                              struct inq_world_hud_offset offsets[INQ_WORLD_MAX_HUD_OFFSETS])
{
    const char *where = strstr(name, "_where(");
    int32_t px, py;
    if (!where || !parse_hud_anchor(where + sizeof("_where(") - 1u, &px, &py))
        return;

    const char *what = strstr(name, "_what(");
    int32_t wx = 0, wy = 0;
    if (what && parse_hud_anchor(what + sizeof("_what(") - 1u, &wx, &wy) != where)
        return;

    bool matched[INQ_WORLD_MAX_HUD_OFFSETS] = { false };
    int64_t min_x = INT64_MAX, min_y = INT64_MAX;
    int64_t max_x = INT64_MIN, max_y = INT64_MIN;
    for (size_t i = 0; i < count; ++i) {
        const struct inq_lgfx_widget *widget = &widgets[i];
        if (!widget_in_group(widget, group))
            continue;
        for (size_t a = 0; a < widget->anim_index_count; ++a) {
            uint32_t idx = widget->anim_indices[a];
            if (idx >= node->anim_count)
                continue;
            if (idx < INQ_WORLD_MAX_HUD_OFFSETS)
                matched[idx] = true;
            const struct inq_ani *ani = &node->anims[idx];
            if (!what || !ani->enabled || ani->box[2] <= 0 || ani->box[3] <= 0)
                continue;
            int64_t right = (int64_t)ani->box[0] + ani->box[2];
            int64_t bottom = (int64_t)ani->box[1] + ani->box[3];
            if (ani->box[0] < min_x) min_x = ani->box[0];
            if (ani->box[1] < min_y) min_y = ani->box[1];
            if (right > max_x) max_x = right;
            if (bottom > max_y) max_y = bottom;
        }
    }

    int64_t ox, oy;
    if (what) {
        if (min_x == INT64_MAX)
            return;
        int64_t src_x = min_x + hud_percent(max_x - min_x, wx);
        int64_t src_y = min_y + hud_percent(max_y - min_y, wy);
        ox = hud_percent(vw, px) - src_x;
        oy = hud_percent(vh, py) - src_y;
    } else {
        ox = hud_percent((int64_t)vw - 1024, px);
        oy = hud_percent((int64_t)vh - 768, py);
    }
    if (ox < INT32_MIN || ox > INT32_MAX || oy < INT32_MIN || oy > INT32_MAX)
        return;
    for (size_t a = 0; a < INQ_WORLD_MAX_HUD_OFFSETS; ++a) {
        if (matched[a])
            offsets[a] = (struct inq_world_hud_offset){ (int32_t)ox, (int32_t)oy };
    }
}

void inq_world_compute_hud_offsets(const struct inq_lgfx_node *node, uint32_t vw, uint32_t vh,
                                   struct inq_world_hud_offset offsets[INQ_WORLD_MAX_HUD_OFFSETS])
{
    memset(offsets, 0, INQ_WORLD_MAX_HUD_OFFSETS * sizeof(*offsets));
    if (!node)
        return;
    for (size_t i = 0; i < node->widget_count; ++i) {
        const struct inq_lgfx_widget *widget = &node->widgets[i];
        align_hud_widgets(node, widget, 1u, NULL, widget->name, vw, vh, offsets);
    }
    for (size_t i = 0; i < node->group_count; ++i) {
        const struct inq_lgfx_group *group = &node->groups[i];
        align_hud_widgets(node, node->widgets, node->widget_count, group, group->name,
                          vw, vh, offsets);
    }
}

static bool point_in_anim(const struct inq_ani *ani, struct inq_world_hud_offset off,
                          int32_t x, int32_t y)
{
    int64_t left = (int64_t)ani->box[0] + off.x;
    int64_t top = (int64_t)ani->box[1] + off.y;
    return ani->enabled && x >= left && x < left + ani->box[2] &&
           y >= top && y < top + ani->box[3];
}

static bool plan_world_path(struct inq_world *w, int32_t gx, int32_t gy);

bool inq_world_apply_cmd(struct inq_world *w, const struct inq_input_cmd *cmd,
                         uint32_t vw, uint32_t vh)
{
    if (!w || !cmd)
        return false;
    int64_t width = vw ? vw : 800u;
    int64_t height = vh ? vh : 600u;
    int32_t max_s = w->log_count > 1u ? (int32_t)(w->log_count - 1u) : 0;

    if (cmd->kind == INQ_CMD_MOVE_TO ||
        (cmd->kind == INQ_CMD_PRIMARY_ACTION && cmd->param != 0u)) {
        int32_t x = cmd->x, y = cmd->y;
        const struct inq_lgfx_node *hud = inq_world_main_hud(w);
        struct inq_world_hud_offset offsets[INQ_WORLD_MAX_HUD_OFFSETS];
        const struct inq_world_hud_offset zero = { 0, 0 };
        inq_world_compute_hud_offsets(hud, (uint32_t)width, (uint32_t)height, offsets);
        if (hud) {
            for (size_t i = 0; i < hud->widget_count; ++i) {
                const struct inq_lgfx_widget *widget = &hud->widgets[i];
                int32_t delta = 0;
                if (strcmp(widget->name, "consoleinfobox_btnup_sb") == 0)
                    delta = 1;
                else if (strcmp(widget->name, "consoleinfobox_btndn_sb") == 0)
                    delta = -1;
                else if (strcmp(widget->name, "consoleinfobox_shaft_sb") != 0 &&
                         strcmp(widget->name, "consoleinfobox_rider_sb") != 0)
                    continue;

                for (size_t a = 0; a < widget->anim_index_count; ++a) {
                    uint32_t idx = widget->anim_indices[a];
                    if (idx >= hud->anim_count)
                        continue;
                    const struct inq_ani *ani = &hud->anims[idx];
                    struct inq_world_hud_offset off =
                        idx < INQ_WORLD_MAX_HUD_OFFSETS ? offsets[idx] : zero;
                    if (!point_in_anim(ani, off, x, y))
                        continue;
                    if (delta == 0) {
                        int64_t mid_y = (int64_t)ani->box[1] + off.y + ani->box[3] / 2;
                        delta = y < mid_y ? 1 : -1;
                    }
                    w->log_scroll = clamp_coord((int64_t)w->log_scroll + delta, 0, max_s);
                    return true;
                }
            }
            for (size_t idx = 0; idx < hud->anim_count; ++idx) {
                struct inq_world_hud_offset off =
                    idx < INQ_WORLD_MAX_HUD_OFFSETS ? offsets[idx] : zero;
                if (point_in_anim(&hud->anims[idx], off, x, y))
                    return false;
            }
            if (w->has_portrait && x >= 1 && x < 1 + 76 && y >= 7 && y < 7 + 92)
                return false;
        }

        int32_t wx = clamp_coord((int64_t)x + w->cam_x, INT32_MIN, INT32_MAX);
        int32_t wy = clamp_coord((int64_t)y + w->cam_y, INT32_MIN, INT32_MAX);
        for (size_t i = 0; i < w->npc_count; ++i) {
            const struct inq_world_npc *npc = &w->npcs[i];
            int64_t dx = (int64_t)wx - npc->x, dy = (int64_t)wy - npc->y;
            if (llabs(dx) <= 36 && llabs(dy) <= 36 && dx * dx + dy * dy <= 36 * 36)
                inq_world_push_log(w, npc->id);
        }
        w->target_x = wx;
        w->target_y = wy;
        w->move_dir_x = 0;
        w->move_dir_y = 0;
        w->has_target = plan_world_path(w, wx, wy);
        return true;
    }
    switch (cmd->kind) {
    case INQ_CMD_MOVE_DIR:
        w->move_dir_x = cmd->dx;
        w->move_dir_y = cmd->dy;
        w->has_target = false;
        w->path_count = 0u;
        w->path_index = 0u;
        return true;
    case INQ_CMD_STOP_HOLD:
        w->has_target = false;
        w->path_count = 0u;
        w->path_index = 0u;
        w->move_dir_x = 0;
        w->move_dir_y = 0;
        return true;
    case INQ_CMD_SCROLL: {
        int32_t d = cmd->dy != 0 ? cmd->dy : cmd->dx;
        int32_t delta = (d > 0) - (d < 0);
        w->log_scroll = clamp_coord((int64_t)w->log_scroll + delta, 0, max_s);
        return true;
    }
    default:
        return false;
    }
}

static uint64_t isqrt64(uint64_t n)
{
    uint64_t res = 0u;
    uint64_t bit = UINT64_C(1) << 62;
    while (bit > n)
        bit >>= 2;
    while (bit != 0u) {
        if (n >= res + bit) {
            n -= res + bit;
            res = (res >> 1) + bit;
        } else {
            res >>= 1;
        }
        bit >>= 2;
    }
    return res;
}

static int32_t q16_to_px(int64_t q)
{
    int64_t px = q >= 0 ? (q + WORLD_Q16 / 2) / WORLD_Q16
                        : (q - WORLD_Q16 / 2) / WORLD_Q16;
    return clamp_coord(px, INT32_MIN, INT32_MAX);
}

static const struct inq_mps_vert *path_poly_ring(const struct inq_mps *mps,
                                                const struct inq_mps_poly *poly);

static double abs_f64(double v) { return v < 0.0 ? -v : v; }

static bool point_in_poly_f64(const struct inq_mps *mps, size_t pi, double px, double py)
{
    const struct inq_mps_poly *poly = &mps->polys[pi];
    if (px < poly->min_x - 1e-6 || px > poly->max_x + 1e-6 ||
        py < poly->min_y - 1e-6 || py > poly->max_y + 1e-6)
        return false;
    const struct inq_mps_vert *ring = path_poly_ring(mps, poly);
    if (!ring || poly->vert_count < 3u)
        return false;

    bool inside = false;
    for (size_t i = 0u; i < poly->vert_count; ++i) {
        const struct inq_mps_vert *b = &ring[(i + 1u) % poly->vert_count];
        double ax = ring[i].x, ay = ring[i].y, bx = b->x, by = b->y;
        double dx = bx - ax, dy = by - ay;
        double t = edge_projection(px - ax, py - ay, dx, dy);
        double ex = (px - ax) - t * dx, ey = (py - ay) - t * dy;
        if (ex * ex + ey * ey <= 1e-12)
            return true;
        if ((ay > py) != (by > py)) {
            double xi = ax + (py - ay) * dx / dy;
            if (px < xi)
                inside = !inside;
        }
    }
    return inside;
}

static bool point_walkable_f64(const struct inq_mps *mps, double px, double py)
{
    for (size_t pi = 0u; pi < mps->poly_count; ++pi) {
        if (point_in_poly_f64(mps, pi, px, py))
            return true;
    }
    return false;
}

static int cmp_double(const void *pa, const void *pb)
{
    double a = *(const double *)pa, b = *(const double *)pb;
    return (a > b) - (a < b);
}

static bool segment_walkable_range(const struct inq_mps *mps, size_t start_pi,
                                   size_t end_pi, bool single_poly,
                                   int32_t x0, int32_t y0, int32_t x1, int32_t y1)
{
    bool endpoints_walkable = single_poly
        ? inq_mps_point_in_poly(mps, start_pi, x0, y0) &&
          inq_mps_point_in_poly(mps, start_pi, x1, y1)
        : inq_mps_point_walkable(mps, x0, y0, NULL) &&
          inq_mps_point_walkable(mps, x1, y1, NULL);
    if (!endpoints_walkable)
        return false;
    if (x0 == x1 && y0 == y1)
        return true;

    double stack_t[256], *heap_t = NULL, *ts = stack_t;
    size_t cap = 256u, cnt = 2u;
    ts[0] = 0.0;
    ts[1] = 1.0;
    double d1x = (double)x1 - x0, d1y = (double)y1 - y0;
    double d1_len2 = d1x * d1x + d1y * d1y;
    int32_t min_x = x0 < x1 ? x0 : x1, max_x = x0 > x1 ? x0 : x1;
    int32_t min_y = y0 < y1 ? y0 : y1, max_y = y0 > y1 ? y0 : y1;
    bool walkable = false;

    for (size_t pi = start_pi; pi < end_pi; ++pi) {
        const struct inq_mps_poly *poly = &mps->polys[pi];
        if (poly->max_x < min_x || poly->min_x > max_x ||
            poly->max_y < min_y || poly->min_y > max_y)
            continue;
        const struct inq_mps_vert *ring = path_poly_ring(mps, poly);
        if (!ring || poly->vert_count < 3u)
            continue;

        for (size_t i = 0u; i < poly->vert_count; ++i) {
            const struct inq_mps_vert *a = &ring[i];
            const struct inq_mps_vert *b = &ring[(i + 1u) % poly->vert_count];
            if ((a->x < min_x && b->x < min_x) || (a->x > max_x && b->x > max_x) ||
                (a->y < min_y && b->y < min_y) || (a->y > max_y && b->y > max_y))
                continue;
            double d2x = (double)b->x - a->x, d2y = (double)b->y - a->y;
            double rx = (double)a->x - x0, ry = (double)a->y - y0;
            double denom = d1x * d2y - d1y * d2x;
            double cross = d1x * ry - d1y * rx;
            double hits[2];
            size_t hit_count = 0u;
            if (abs_f64(denom) > 1e-9) {
                double u = -cross / denom;
                if (u >= -1e-9 && u <= 1.0 + 1e-9)
                    hits[hit_count++] = (rx * d2y - ry * d2x) / denom;
            } else if (cross * cross / d1_len2 <= 1e-12) {
                hits[hit_count++] = (rx * d1x + ry * d1y) / d1_len2;
                hits[hit_count++] = (((double)b->x - x0) * d1x +
                                     ((double)b->y - y0) * d1y) / d1_len2;
            }
            for (size_t j = 0u; j < hit_count; ++j) {
                double t = hits[j];
                if (t <= 0.0 || t >= 1.0)
                    continue;
                if (cnt == cap) {
                    if (cap > SIZE_MAX / sizeof *ts / 2u)
                        goto cleanup;
                    size_t new_cap = cap * 2u;
                    double *grown = heap_t ? realloc(heap_t, new_cap * sizeof *ts)
                                           : malloc(new_cap * sizeof *ts);
                    if (!grown)
                        goto cleanup;
                    if (!heap_t)
                        memcpy(grown, stack_t, cnt * sizeof *ts);
                    ts = heap_t = grown;
                    cap = new_cap;
                }
                ts[cnt++] = t;
            }
        }
    }

    qsort(ts, cnt, sizeof ts[0], cmp_double);
    for (size_t i = 0u; i + 1u < cnt; ++i) {
        if (ts[i + 1u] - ts[i] <= 1e-12)
            continue;
        double tm = 0.5 * (ts[i] + ts[i + 1u]);
        double mx = x0 + tm * d1x, my = y0 + tm * d1y;
        if (!(single_poly ? point_in_poly_f64(mps, start_pi, mx, my)
                          : point_walkable_f64(mps, mx, my)))
            goto cleanup;
    }
    walkable = true;

cleanup:
    free(heap_t);
    return walkable;
}

static bool segment_walkable(const struct inq_mps *mps, int32_t x0, int32_t y0,
                             int32_t x1, int32_t y1)
{
    return segment_walkable_range(mps, 0u, mps->poly_count, false, x0, y0, x1, y1);
}

static bool segment_in_poly(const struct inq_mps *mps, size_t pi,
                            int32_t x0, int32_t y0, int32_t x1, int32_t y1)
{
    return pi < mps->poly_count &&
           segment_walkable_range(mps, pi, pi + 1u, true, x0, y0, x1, y1);
}

static uint64_t dist_i64(int64_t x0, int64_t y0, int64_t x1, int64_t y1)
{
    int64_t dx = x1 - x0;
    int64_t dy = y1 - y0;
    uint64_t ax = dx < 0 ? (uint64_t)(-(dx + 1)) + 1u : (uint64_t)dx;
    uint64_t ay = dy < 0 ? (uint64_t)(-(dy + 1)) + 1u : (uint64_t)dy;
    unsigned shift = 0u;
    while ((ax > UINT64_C(0x3fffffff) || ay > UINT64_C(0x3fffffff)) && shift < 32u) {
        ax >>= 1;
        ay >>= 1;
        ++shift;
    }
    return isqrt64(ax * ax + ay * ay) << shift;
}

struct path_search {
    uint64_t *g_score;
    uint32_t *parent;
    int32_t *entry_x;
    int32_t *entry_y;
    uint8_t *closed;
    uint32_t *heap_node;
    uint64_t *heap_f;
    uint32_t *heap_pos;
    size_t heap_sz;
};

static void path_heap_place(struct path_search *s, size_t pos, uint32_t node)
{
    s->heap_node[pos] = node;
    s->heap_pos[node] = (uint32_t)pos;
}

static void path_heap_update(struct path_search *s, uint32_t node, uint64_t score)
{
    size_t pos = s->heap_pos[node];
    if (pos == UINT32_MAX)
        pos = s->heap_sz++;
    uint64_t previous = s->heap_f[node];
    s->heap_f[node] = score;
    /* A different portal can lower g while raising the heuristic. */
    if (score > previous) {
        while (pos < s->heap_sz / 2u) {
            size_t child = pos * 2u + 1u;
            if (child + 1u < s->heap_sz &&
                s->heap_f[s->heap_node[child + 1u]] < s->heap_f[s->heap_node[child]])
                ++child;
            if (score <= s->heap_f[s->heap_node[child]])
                break;
            path_heap_place(s, pos, s->heap_node[child]);
            pos = child;
        }
    } else {
        while (pos > 0u) {
            size_t up = (pos - 1u) / 2u;
            if (s->heap_f[s->heap_node[up]] <= score)
                break;
            path_heap_place(s, pos, s->heap_node[up]);
            pos = up;
        }
    }
    path_heap_place(s, pos, node);
}

static uint32_t path_heap_pop(struct path_search *s)
{
    uint32_t node = s->heap_node[0];
    uint32_t tail = s->heap_node[--s->heap_sz];
    s->heap_pos[node] = UINT32_MAX;
    if (s->heap_sz > 0u) {
        uint64_t score = s->heap_f[tail];
        path_heap_place(s, 0u, tail);
        s->heap_f[tail] = 0u;
        path_heap_update(s, tail, score);
    }
    return node;
}

static const struct inq_mps_vert *path_poly_ring(const struct inq_mps *mps,
                                                const struct inq_mps_poly *poly)
{
    size_t start = poly->vert_start;
    if (!mps->verts || poly->vert_count == 0u || start >= mps->vert_count ||
        poly->vert_count > mps->vert_count - start)
        return NULL;
    return mps->verts + start;
}

static uint64_t path_uabs64(int64_t v)
{
    return v < 0 ? (uint64_t)(-(v + 1)) + 1u : (uint64_t)v;
}

static int path_orient(const struct inq_mps_vert *a,
                       const struct inq_mps_vert *b,
                       const struct inq_mps_vert *c)
{
    int64_t ax = (int64_t)b->x - a->x, ay = (int64_t)b->y - a->y;
    int64_t bx = (int64_t)c->x - a->x, by = (int64_t)c->y - a->y;
    uint64_t left = path_uabs64(ax) * path_uabs64(by);
    uint64_t right = path_uabs64(bx) * path_uabs64(ay);
    bool lneg = left != 0u && ((ax < 0) != (by < 0));
    bool rneg = right != 0u && ((bx < 0) != (ay < 0));
    if (lneg != rneg) return lneg ? -1 : 1;
    int ord = (left > right) - (left < right);
    return lneg ? -ord : ord;
}

static bool path_overlap_portal(const struct inq_mps *mps, size_t u, size_t nbr,
                                struct inq_world_point *portal)
{
    const struct inq_mps_poly *a = &mps->polys[u], *b = &mps->polys[nbr];
    if (a->min_x > b->max_x || b->min_x > a->max_x ||
        a->min_y > b->max_y || b->min_y > a->max_y)
        return false;
    const struct inq_mps_vert *ring_a = path_poly_ring(mps, a);
    const struct inq_mps_vert *ring_b = path_poly_ring(mps, b);
    if (!ring_a || !ring_b)
        return false;

    for (size_t k = 0u; k < a->vert_count; ++k) {
        const struct inq_mps_vert *next = &ring_a[(k + 1u) % a->vert_count];
        int32_t mx = midpoint(ring_a[k].x, next->x);
        int32_t my = midpoint(ring_a[k].y, next->y);
        if (inq_mps_point_in_poly(mps, nbr, mx, my)) {
            *portal = (struct inq_world_point){ mx, my };
            return true;
        }
    }
    for (size_t k = 0u; k < a->vert_count; ++k) {
        if (inq_mps_point_in_poly(mps, nbr, ring_a[k].x, ring_a[k].y)) {
            *portal = (struct inq_world_point){ ring_a[k].x, ring_a[k].y };
            return true;
        }
    }
    for (size_t k = 0u; k < b->vert_count; ++k) {
        if (inq_mps_point_in_poly(mps, u, ring_b[k].x, ring_b[k].y)) {
            *portal = (struct inq_world_point){ ring_b[k].x, ring_b[k].y };
            return true;
        }
    }
    for (size_t k = 0u; k < b->vert_count; ++k) {
        const struct inq_mps_vert *next = &ring_b[(k + 1u) % b->vert_count];
        int32_t mx = midpoint(ring_b[k].x, next->x);
        int32_t my = midpoint(ring_b[k].y, next->y);
        if (inq_mps_point_in_poly(mps, u, mx, my)) {
            *portal = (struct inq_world_point){ mx, my };
            return true;
        }
    }

    static const int offsets[] = { 0, -1, 1 };
    for (size_t i = 0u; i < a->vert_count; ++i) {
        const struct inq_mps_vert *a0 = &ring_a[i];
        const struct inq_mps_vert *a1 = &ring_a[(i + 1u) % a->vert_count];
        int32_t amin_x = a0->x < a1->x ? a0->x : a1->x;
        int32_t amax_x = a0->x > a1->x ? a0->x : a1->x;
        int32_t amin_y = a0->y < a1->y ? a0->y : a1->y;
        int32_t amax_y = a0->y > a1->y ? a0->y : a1->y;
        for (size_t j = 0u; j < b->vert_count; ++j) {
            const struct inq_mps_vert *b0 = &ring_b[j];
            const struct inq_mps_vert *b1 = &ring_b[(j + 1u) % b->vert_count];
            if ((b0->x < amin_x && b1->x < amin_x) ||
                (b0->x > amax_x && b1->x > amax_x) ||
                (b0->y < amin_y && b1->y < amin_y) ||
                (b0->y > amax_y && b1->y > amax_y))
                continue;
            int o1 = path_orient(a0, a1, b0);
            int o2 = path_orient(a0, a1, b1);
            int o3 = path_orient(b0, b1, a0);
            int o4 = path_orient(b0, b1, a1);
            if (o1 * o2 != -1 || o3 * o4 != -1)
                continue;

            double d1x = (double)a1->x - a0->x, d1y = (double)a1->y - a0->y;
            double d2x = (double)b1->x - b0->x, d2y = (double)b1->y - b0->y;
            double denom = d1x * d2y - d1y * d2x;
            if (denom == 0.0)
                continue;
            double t = (((double)b0->x - a0->x) * d2y -
                        ((double)b0->y - a0->y) * d2x) / denom;
            if (t < 0.0) t = 0.0;
            if (t > 1.0) t = 1.0;
            double x = a0->x + t * d1x;
            double y = a0->y + t * d1y;
            int32_t ix = clamp_coord((int64_t)(x + (x < 0.0 ? -0.5 : 0.5)),
                                     INT32_MIN, INT32_MAX);
            int32_t iy = clamp_coord((int64_t)(y + (y < 0.0 ? -0.5 : 0.5)),
                                     INT32_MIN, INT32_MAX);
            for (size_t dx = 0u; dx < sizeof offsets / sizeof offsets[0]; ++dx) {
                for (size_t dy = 0u; dy < sizeof offsets / sizeof offsets[0]; ++dy) {
                    int64_t cx = (int64_t)ix + offsets[dx];
                    int64_t cy = (int64_t)iy + offsets[dy];
                    if (cx < INT32_MIN || cx > INT32_MAX ||
                        cy < INT32_MIN || cy > INT32_MAX)
                        continue;
                    if (inq_mps_point_in_poly(mps, u, (int32_t)cx, (int32_t)cy) &&
                        inq_mps_point_in_poly(mps, nbr, (int32_t)cx, (int32_t)cy)) {
                        *portal = (struct inq_world_point){ (int32_t)cx, (int32_t)cy };
                        return true;
                    }
                }
            }
        }
    }
    return false;
}

static bool poly_boundary_route(const struct inq_mps *mps, size_t poly_idx,
                                const struct inq_mps_vert *ring, size_t vc,
                                int32_t sx, int32_t sy, int32_t gx, int32_t gy,
                                struct inq_world_point *out_pts, size_t out_cap,
                                size_t *out_count, uint64_t *out_cost)
{
    size_t vs = SIZE_MAX, vg = SIZE_MAX;
    uint64_t start_cost = UINT64_MAX, goal_cost = UINT64_MAX;
    for (size_t i = 0u; i < vc; ++i) {
        int32_t x = ring[i].x, y = ring[i].y;
        uint64_t ds = dist_i64(sx, sy, x, y);
        uint64_t dg = dist_i64(x, y, gx, gy);
        if (ds < start_cost && segment_in_poly(mps, poly_idx, sx, sy, x, y)) {
            vs = i;
            start_cost = ds;
        }
        if (dg < goal_cost && segment_in_poly(mps, poly_idx, x, y, gx, gy)) {
            vg = i;
            goal_cost = dg;
        }
    }
    if (vs == SIZE_MAX || vg == SIZE_MAX)
        return false;

    uint64_t forward = 0u, backward = 0u;
    for (size_t i = vs; i != vg;) {
        size_t next = (i + 1u) % vc;
        forward += dist_i64(ring[i].x, ring[i].y, ring[next].x, ring[next].y);
        i = next;
    }
    for (size_t i = vg; i != vs;) {
        size_t next = (i + 1u) % vc;
        backward += dist_i64(ring[i].x, ring[i].y, ring[next].x, ring[next].y);
        i = next;
    }
    if (out_cost)
        *out_cost = start_cost + (forward <= backward ? forward : backward) + goal_cost;
    if (out_pts) {
        size_t count = 0u;
        for (size_t i = vs; count < out_cap;) {
            out_pts[count++] = (struct inq_world_point){ ring[i].x, ring[i].y };
            if (i == vg) {
                if (count < out_cap)
                    out_pts[count++] = (struct inq_world_point){ gx, gy };
                break;
            }
            i = forward <= backward ? (i + 1u) % vc : (i == 0u ? vc - 1u : i - 1u);
        }
        if (out_count)
            *out_count = count;
    }
    return true;
}

static bool poly_route_points(const struct inq_mps *mps, size_t poly_idx,
                              int32_t sx, int32_t sy, int32_t gx, int32_t gy,
                              struct inq_world_point *out_pts, size_t out_cap,
                              size_t *out_count, uint64_t *out_cost)
{
    if (out_count)
        *out_count = 0u;
    if (out_cost)
        *out_cost = 0u;
    if (out_pts && out_cap == 0u)
        return false;

    const struct inq_mps_poly *poly = &mps->polys[poly_idx];
    const struct inq_mps_vert *ring = path_poly_ring(mps, poly);
    if (!ring || poly->vert_count < 3u)
        return false;

    size_t vc = poly->vert_count;
    double area2 = 0.0, x0 = ring[0].x, y0 = ring[0].y;
    for (size_t i = 1u; i + 1u < vc; ++i) {
        area2 += (ring[i].x - x0) * (ring[i + 1u].y - y0) -
                 (ring[i].y - y0) * (ring[i + 1u].x - x0);
    }

    enum { REFLEX_LIMIT = 128 };
    size_t reflex[REFLEX_LIMIT], reflex_count = 0u;
    for (size_t i = 0u; i < vc; ++i) {
        if (area2 != 0.0) {
            size_t prev_i = i == 0u ? vc - 1u : i - 1u;
            if (ring[prev_i].x == ring[i].x && ring[prev_i].y == ring[i].y)
                continue;
            size_t next_i = (i + 1u) % vc;
            while (ring[next_i].x == ring[i].x && ring[next_i].y == ring[i].y)
                next_i = (next_i + 1u) % vc;
            int turn = path_orient(&ring[prev_i], &ring[i], &ring[next_i]);
            if (area2 > 0.0 ? turn >= 0 : turn <= 0)
                continue;
        }
        if (reflex_count == REFLEX_LIMIT)
            return poly_boundary_route(mps, poly_idx, ring, vc, sx, sy, gx, gy,
                                       out_pts, out_cap, out_count, out_cost);
        reflex[reflex_count++] = i;
    }

    size_t m = reflex_count + 2u;
    size_t start_node = reflex_count, goal_node = reflex_count + 1u;
    struct inq_world_point *pts = malloc(m * sizeof *pts);
    uint64_t *dist = malloc(m * sizeof *dist);
    uint64_t *h_arr = malloc(m * sizeof *h_arr);
    uint32_t *prev = malloc(m * sizeof *prev);
    unsigned char *used = calloc(m, sizeof *used);
    uint32_t *rev = malloc(m * sizeof *rev);
    bool reachable = false;
    if (!pts || !dist || !h_arr || !prev || !used || !rev)
        goto cleanup;

    for (size_t i = 0u; i < reflex_count; ++i)
        pts[i] = (struct inq_world_point){ ring[reflex[i]].x, ring[reflex[i]].y };
    pts[start_node] = (struct inq_world_point){ sx, sy };
    pts[goal_node] = (struct inq_world_point){ gx, gy };
    for (size_t i = 0u; i < m; ++i) {
        dist[i] = UINT64_MAX;
        h_arr[i] = dist_i64(pts[i].x, pts[i].y, gx, gy);
        prev[i] = UINT32_MAX;
    }
    dist[start_node] = 0u;

    for (;;) {
        size_t u = SIZE_MAX;
        for (size_t i = 0u; i < m; ++i) {
            if (!used[i] && dist[i] != UINT64_MAX &&
                (u == SIZE_MAX || dist[i] + h_arr[i] < dist[u] + h_arr[u]))
                u = i;
        }
        if (u == SIZE_MAX || dist[u] == UINT64_MAX || u == goal_node)
            break;
        used[u] = 1u;
        for (size_t v = 0u; v < m; ++v) {
            if (used[v])
                continue;
            uint64_t cand = dist[u] + dist_i64(pts[u].x, pts[u].y, pts[v].x, pts[v].y);
            if (cand < dist[v] &&
                segment_in_poly(mps, poly_idx, pts[u].x, pts[u].y, pts[v].x, pts[v].y)) {
                dist[v] = cand;
                prev[v] = (uint32_t)u;
            }
        }
    }

    if (prev[goal_node] == UINT32_MAX)
        goto cleanup;
    if (out_cost)
        *out_cost = dist[goal_node];
    if (out_pts) {
        size_t rev_count = 0u;
        for (size_t cur = goal_node; cur != start_node; cur = prev[cur])
            rev[rev_count++] = (uint32_t)cur;
        size_t count = rev_count < out_cap ? rev_count : out_cap;
        for (size_t i = 0u; i < count; ++i)
            out_pts[i] = pts[rev[rev_count - 1u - i]];
        if (out_count)
            *out_count = count;
    }
    reachable = true;

cleanup:
    free(rev);
    free(used);
    free(prev);
    free(h_arr);
    free(dist);
    free(pts);
    return reachable;
}

static bool plan_single_poly_path(struct inq_world *w, size_t poly_idx, int32_t gx, int32_t gy)
{
    return poly_route_points(&w->level_mps, poly_idx, w->player_x, w->player_y, gx, gy,
                             w->path, INQ_WORLD_PATH_MAX, &w->path_count, NULL);
}

static void path_relax(const struct inq_mps *mps, struct path_search *s, uint32_t u, size_t nbr,
                       struct inq_world_point portal, int32_t gx, int32_t gy)
{
    uint64_t step_cost = 0u;
    if (segment_in_poly(mps, u, s->entry_x[u], s->entry_y[u], portal.x, portal.y)) {
        step_cost = dist_i64(s->entry_x[u], s->entry_y[u], portal.x, portal.y);
    } else if (!poly_route_points(mps, u, s->entry_x[u], s->entry_y[u],
                                  portal.x, portal.y, NULL, 0u, NULL, &step_cost)) {
        return;
    }
    uint64_t cand_g = step_cost <= UINT64_MAX - s->g_score[u]
        ? s->g_score[u] + step_cost : UINT64_MAX;
    if (cand_g >= s->g_score[nbr])
        return;
    s->g_score[nbr] = cand_g;
    s->parent[nbr] = u;
    s->entry_x[nbr] = portal.x;
    s->entry_y[nbr] = portal.y;
    uint64_t h = dist_i64(portal.x, portal.y, gx, gy);
    path_heap_update(s, (uint32_t)nbr, h <= UINT64_MAX - cand_g ? cand_g + h : UINT64_MAX);
}

static bool edge_portal_point(const struct inq_mps *mps, size_t u, size_t nbr,
                              const struct inq_mps_vert *a,
                              const struct inq_mps_vert *b,
                              struct inq_world_point *out)
{
    int32_t mx = midpoint(a->x, b->x), my = midpoint(a->y, b->y);
    static const int offsets[] = { 0, -1, 1 };
    for (size_t i = 0u; i < sizeof offsets / sizeof offsets[0]; ++i) {
        for (size_t j = 0u; j < sizeof offsets / sizeof offsets[0]; ++j) {
            int64_t cx = (int64_t)mx + offsets[i], cy = (int64_t)my + offsets[j];
            if (cx < INT32_MIN || cx > INT32_MAX || cy < INT32_MIN || cy > INT32_MAX)
                continue;
            int32_t x = (int32_t)cx, y = (int32_t)cy;
            if (inq_mps_point_in_poly(mps, u, x, y) &&
                inq_mps_point_in_poly(mps, nbr, x, y)) {
                *out = (struct inq_world_point){ x, y };
                return true;
            }
        }
    }
    const struct inq_mps_vert *ends[] = { a, b };
    for (size_t i = 0u; i < sizeof ends / sizeof ends[0]; ++i) {
        int32_t x = ends[i]->x, y = ends[i]->y;
        if (inq_mps_point_in_poly(mps, u, x, y) &&
            inq_mps_point_in_poly(mps, nbr, x, y)) {
            *out = (struct inq_world_point){ x, y };
            return true;
        }
    }
    return false;
}

static bool plan_world_path(struct inq_world *w, int32_t gx, int32_t gy)
{
    const struct inq_mps *mps = &w->level_mps;
    size_t n = mps->poly_count;
    w->path_count = 0u;
    w->path_index = 0u;
    if (!w->has_level_mps || n == 0u) {
        if (w->world_min_x <= w->world_max_x)
            gx = clamp_coord(gx, w->world_min_x, w->world_max_x);
        if (w->world_min_y <= w->world_max_y)
            gy = clamp_coord(gy, w->world_min_y, w->world_max_y);
        w->target_x = gx;
        w->target_y = gy;
        w->path[0] = (struct inq_world_point){ gx, gy };
        w->path_count = 1u;
        return true;
    }

    size_t goal_poly = 0u;
    if (!inq_mps_point_walkable(mps, gx, gy, &goal_poly)) {
        snap_spawn_walkable(w, &gx, &gy);
        if (!inq_mps_point_walkable(mps, gx, gy, &goal_poly))
            return false;
    }
    w->target_x = gx;
    w->target_y = gy;
    bool direct = segment_walkable(mps, w->player_x, w->player_y, gx, gy);
    size_t start_poly = 0u;
    if (!direct && !inq_mps_point_walkable(mps, w->player_x, w->player_y, &start_poly))
        return false;
    if (direct) {
        w->path[0] = (struct inq_world_point){ gx, gy };
        w->path_count = 1u;
        return true;
    }
    if (start_poly == goal_poly)
        return plan_single_poly_path(w, start_poly, gx, gy);

    if (n > SIZE_MAX / sizeof(uint64_t) || n > UINT32_MAX - 1u ||
        n >= SIZE_MAX / sizeof(struct inq_world_point))
        return false;
    struct path_search s = {
        .g_score = calloc(n, sizeof *s.g_score),
        .parent = calloc(n, sizeof *s.parent),
        .entry_x = calloc(n, sizeof *s.entry_x),
        .entry_y = calloc(n, sizeof *s.entry_y),
        .closed = calloc(n, 1u),
        .heap_node = calloc(n, sizeof *s.heap_node),
        .heap_f = calloc(n, sizeof *s.heap_f),
        .heap_pos = calloc(n, sizeof *s.heap_pos),
    };
    struct inq_world_point *raw_pts = calloc(n + 1u, sizeof *raw_pts);
    uint32_t *raw_poly = calloc(n + 1u, sizeof *raw_poly);
    struct inq_world_point *exp_pts = NULL;
    if (!s.g_score || !s.parent || !s.entry_x || !s.entry_y || !s.closed ||
        !s.heap_node || !s.heap_f || !s.heap_pos || !raw_pts || !raw_poly)
        goto cleanup;

    for (size_t i = 0u; i < n; ++i) {
        s.g_score[i] = UINT64_MAX;
        s.parent[i] = UINT32_MAX;
        s.heap_pos[i] = UINT32_MAX;
        s.heap_f[i] = UINT64_MAX;
    }
    s.g_score[start_poly] = 0u;
    s.entry_x[start_poly] = w->player_x;
    s.entry_y[start_poly] = w->player_y;
    size_t best_poly = start_poly;
    uint64_t best_h = dist_i64(w->player_x, w->player_y, gx, gy);
    path_heap_update(&s, (uint32_t)start_poly, best_h);
    bool goal_reached = false;
    while (s.heap_sz > 0u) {
        uint32_t u = path_heap_pop(&s);
        if (u == goal_poly &&
            (segment_in_poly(mps, u, s.entry_x[u], s.entry_y[u], gx, gy) ||
             poly_route_points(mps, goal_poly, s.entry_x[u], s.entry_y[u],
                               gx, gy, NULL, 0u, NULL, NULL))) {
            goal_reached = true;
            break;
        }
        s.closed[u] = 1u;
        uint64_t h_u = dist_i64(s.entry_x[u], s.entry_y[u], gx, gy);
        if (h_u < best_h) {
            best_h = h_u;
            best_poly = u;
        }
        if (w->mps_has_portals) {
            const struct inq_mps_poly *pu = &mps->polys[u];
            const struct inq_mps_vert *ring = path_poly_ring(mps, pu);
            if (!ring)
                continue;
            for (size_t k = 0u; k < pu->vert_count; ++k) {
                const struct inq_mps_vert *a = &ring[k];
                size_t nbr = a->edge & UINT32_C(0x7fffffff);
                if ((a->edge & UINT32_C(0x80000000)) == 0u || nbr >= n || s.closed[nbr])
                    continue;
                const struct inq_mps_vert *b = &ring[(k + 1u) % pu->vert_count];
                struct inq_world_point portal;
                if (edge_portal_point(mps, u, nbr, a, b, &portal))
                    path_relax(mps, &s, u, nbr, portal, gx, gy);
            }
        } else {
            for (size_t nbr = 0u; nbr < n; ++nbr) {
                struct inq_world_point portal;
                if (!s.closed[nbr] && path_overlap_portal(mps, u, nbr, &portal))
                    path_relax(mps, &s, u, nbr, portal, gx, gy);
            }
        }
    }

    size_t end_poly = goal_reached ? goal_poly : best_poly;
    size_t rev_count = 0u;
    if (goal_reached) {
        raw_poly[rev_count] = (uint32_t)end_poly;
        raw_pts[rev_count++] = (struct inq_world_point){ gx, gy };
    }
    for (size_t cur = end_poly;
         cur != start_poly && s.parent[cur] != UINT32_MAX && rev_count <= n;
         cur = s.parent[cur]) {
        raw_poly[rev_count] = s.parent[cur];
        raw_pts[rev_count++] = (struct inq_world_point){ s.entry_x[cur], s.entry_y[cur] };
    }

    size_t exp_count = 0u, exp_cap = 0u;
    struct inq_world_point cur_pt = { w->player_x, w->player_y };
    bool exp_complete = true;
    struct inq_world_point *sub = NULL;
    /* Each reversed waypoint carries the polygon for its incoming leg. */
    while (rev_count > 0u) {
        size_t leg = --rev_count;
        struct inq_world_point next = raw_pts[leg];
        const struct inq_world_point *leg_pts = &next;
        size_t sub_count = 1u;
        size_t limit = SIZE_MAX / sizeof *exp_pts;
        if (!segment_walkable(mps, cur_pt.x, cur_pt.y, next.x, next.y)) {
            size_t vc = mps->polys[raw_poly[leg]].vert_count;
            if (vc > limit - 2u) {
                exp_complete = false;
                break;
            }
            size_t sub_cap = vc + 2u;
            sub = malloc(sub_cap * sizeof *sub);
            if (!sub || !poly_route_points(mps, raw_poly[leg], cur_pt.x, cur_pt.y,
                                           next.x, next.y, sub, sub_cap, &sub_count, NULL)) {
                exp_complete = false;
                break;
            }
            leg_pts = sub;
        }

        if (sub_count > limit - exp_count) {
            exp_complete = false;
            break;
        }
        size_t needed = exp_count + sub_count;
        if (needed > exp_cap) {
            size_t new_cap = exp_cap <= limit / 2u ? exp_cap * 2u : limit;
            if (new_cap < needed)
                new_cap = needed;
            struct inq_world_point *grown = realloc(exp_pts, new_cap * sizeof *exp_pts);
            if (!grown) {
                exp_complete = false;
                break;
            }
            exp_pts = grown;
            exp_cap = new_cap;
        }
        memcpy(exp_pts + exp_count, leg_pts, sub_count * sizeof *leg_pts);
        free(sub);
        sub = NULL;
        exp_count = needed;
        cur_pt = next;
    }
    free(sub);

    int32_t cur_x = w->player_x, cur_y = w->player_y;
    bool smooth_blocked = false;
    for (size_t idx = 0u; idx < exp_count && w->path_count < INQ_WORLD_PATH_MAX;) {
        size_t max_j = exp_count - idx > 65u ? idx + 64u : exp_count - 1u;
        bool found_vis = false;
        size_t best_j = idx;
        for (size_t j = max_j + 1u; j-- > idx;) {
            if (segment_walkable(mps, cur_x, cur_y, exp_pts[j].x, exp_pts[j].y)) {
                best_j = j;
                found_vis = true;
                break;
            }
        }
        if (!found_vis) {
            smooth_blocked = true;
            break;
        }
        w->path[w->path_count++] = exp_pts[best_j];
        cur_x = exp_pts[best_j].x;
        cur_y = exp_pts[best_j].y;
        idx = best_j + 1u;
    }
    if (w->path_count > 0u && (!goal_reached || !exp_complete || smooth_blocked)) {
        w->target_x = cur_x;
        w->target_y = cur_y;
    }

cleanup:
    free(exp_pts);
    free(raw_poly);
    free(raw_pts);
    free(s.heap_pos);
    free(s.heap_f);
    free(s.heap_node);
    free(s.closed);
    free(s.entry_y);
    free(s.entry_x);
    free(s.parent);
    free(s.g_score);
    return w->path_count > 0u;
}

void inq_world_step(struct inq_world *w, uint32_t vw, uint32_t vh)
{
    if (!w)
        return;
    ++w->tick;
    int64_t dx = w->move_dir_x, dy = w->move_dir_y;
    bool reach_portal = false;
    if (dx == 0 && dy == 0 && w->has_target) {
        if (w->path_count == 0u)
            w->has_target = plan_world_path(w, w->target_x, w->target_y);
        bool replanned = false;
        while (w->has_target) {
            bool on_path = w->path_index < w->path_count;
            int32_t wp_x = on_path ? w->path[w->path_index].x : w->target_x;
            int32_t wp_y = on_path ? w->path[w->path_index].y : w->target_y;
            dx = (int64_t)wp_x - w->player_x;
            dy = (int64_t)wp_y - w->player_y;
            if (llabs(dx) > 6 || llabs(dy) > 6 || dx * dx + dy * dy > 36)
                break;
            if (w->path_index + 1u < w->path_count) {
                struct inq_world_point next = w->path[w->path_index + 1u];
                /* Reach the portal itself if turning early would cross a wall. */
                if ((dx != 0 || dy != 0) &&
                    !segment_walkable(&w->level_mps, w->player_x, w->player_y, next.x, next.y)) {
                    reach_portal = dx * dx + dy * dy <= 25;
                    break;
                }
                ++w->path_index;
                continue;
            }
            if (on_path && (wp_x != w->target_x || wp_y != w->target_y) &&
                !replanned && plan_world_path(w, w->target_x, w->target_y)) {
                replanned = true;
                continue;
            }
            w->has_target = false;
            w->path_count = 0u;
            w->path_index = 0u;
            dx = 0;
            dy = 0;
            break;
        }
    }

    w->player_moving = dx != 0 || dy != 0;
    if (w->player_moving) {
        int32_t prev_x = w->player_x, prev_y = w->player_y;
        const int64_t axis_limit = INT64_C(1) << 18;
        while (llabs(dx) > axis_limit || llabs(dy) > axis_limit) {
            dx /= 2;
            dy /= 2;
        }
        uint64_t len_sq = (uint64_t)(dx * dx + dy * dy);
        uint64_t scaled_sq = len_sq << 24;
        uint64_t len_q12 = isqrt64(scaled_sq);
        if (len_q12 < UINT32_MAX && scaled_sq - len_q12 * len_q12 > len_q12)
            ++len_q12;
        if (len_q12 == 0u)
            len_q12 = 1u;
        const int64_t speed_q28 = INT64_C(5) * WORLD_Q16 * INT64_C(4096);
        int64_t step_qx = (dx * speed_q28) / (int64_t)len_q12;
        int64_t step_qy = (dy * speed_q28) / (int64_t)len_q12;
        int64_t ax = llabs(dx), ay = llabs(dy);
        /* tan(22.5 degrees) is approximately 414/1000. */
        if (ax * 1000 <= ay * 414)
            w->player_dir = dy > 0 ? 0u : 4u;
        else if (ay * 1000 <= ax * 414)
            w->player_dir = dx < 0 ? 2u : 6u;
        else if (dy > 0)
            w->player_dir = dx < 0 ? 1u : 7u;
        else
            w->player_dir = dx < 0 ? 3u : 5u;

        int64_t prev_qx = q16_to_px(w->player_x_q16) == prev_x
            ? w->player_x_q16 : (int64_t)prev_x * WORLD_Q16;
        int64_t prev_qy = q16_to_px(w->player_y_q16) == prev_y
            ? w->player_y_q16 : (int64_t)prev_y * WORLD_Q16;
        int64_t next_qx = prev_qx + step_qx;
        int64_t next_qy = prev_qy + step_qy;
        if (reach_portal) {
            next_qx = (int64_t)w->path[w->path_index].x * WORLD_Q16;
            next_qy = (int64_t)w->path[w->path_index].y * WORLD_Q16;
        }
        if (w->has_level_mps && w->level_mps.poly_count > 0u) {
            const int64_t lim_lo = (int64_t)INT32_MIN * WORLD_Q16;
            const int64_t lim_hi = (int64_t)INT32_MAX * WORLD_Q16;
            if (next_qx < lim_lo) next_qx = lim_lo;
            else if (next_qx > lim_hi) next_qx = lim_hi;
            if (next_qy < lim_lo) next_qy = lim_lo;
            else if (next_qy > lim_hi) next_qy = lim_hi;
            int32_t x = q16_to_px(next_qx);
            int32_t y = q16_to_px(next_qy);
            if (segment_walkable(&w->level_mps, prev_x, prev_y, x, y)) {
                w->player_x_q16 = next_qx;
                w->player_y_q16 = next_qy;
                w->player_x = x;
                w->player_y = y;
            } else {
                bool moved = false;
                for (int frac = 4; frac >= 1; --frac) {
                    int64_t fq_x = prev_qx + ((next_qx - prev_qx) * frac) / 5;
                    int64_t fq_y = prev_qy + ((next_qy - prev_qy) * frac) / 5;
                    int32_t sx = q16_to_px(fq_x);
                    int32_t sy = q16_to_px(fq_y);
                    if ((sx != prev_x || sy != prev_y) &&
                        segment_walkable(&w->level_mps, prev_x, prev_y, sx, sy)) {
                        w->player_x_q16 = fq_x;
                        w->player_y_q16 = fq_y;
                        w->player_x = sx;
                        w->player_y = sy;
                        moved = true;
                        break;
                    }
                }
                if (!moved) {
                    if (x != prev_x &&
                        segment_walkable(&w->level_mps, prev_x, prev_y, x, prev_y)) {
                        w->player_x_q16 = next_qx;
                        w->player_x = x;
                        w->player_y_q16 = (int64_t)prev_y * WORLD_Q16;
                        moved = true;
                    } else if (y != prev_y &&
                               segment_walkable(&w->level_mps, prev_x, prev_y, prev_x, y)) {
                        w->player_y_q16 = next_qy;
                        w->player_y = y;
                        w->player_x_q16 = (int64_t)prev_x * WORLD_Q16;
                        moved = true;
                    }
                }
                if (!moved && w->has_target && w->move_dir_x == 0 &&
                    w->move_dir_y == 0 && w->path_index < w->path_count) {
                    int64_t wdx = (int64_t)w->path[w->path_index].x - prev_x;
                    int64_t wdy = (int64_t)w->path[w->path_index].y - prev_y;
                    int64_t abs_x = llabs(wdx), abs_y = llabs(wdy);
                    int64_t max_d = abs_x > abs_y ? abs_x : abs_y;
                    int64_t max_s = max_d > 5 ? 5 : max_d;
                    /* A zero-length vector leaves the loop empty. */
                    for (int64_t s = max_s; s >= 1; --s) {
                        int32_t sx = (int32_t)(prev_x + (wdx * s) / max_d);
                        int32_t sy = (int32_t)(prev_y + (wdy * s) / max_d);
                        if ((sx != prev_x || sy != prev_y) &&
                            segment_walkable(&w->level_mps, prev_x, prev_y, sx, sy)) {
                            w->player_x = sx;
                            w->player_y = sy;
                            w->player_x_q16 = (int64_t)sx * WORLD_Q16;
                            w->player_y_q16 = (int64_t)sy * WORLD_Q16;
                            break;
                        }
                    }
                }
            }
        } else {
            int64_t min_qx = (int64_t)w->world_min_x * WORLD_Q16;
            int64_t max_qx = (int64_t)w->world_max_x * WORLD_Q16;
            int64_t min_qy = (int64_t)w->world_min_y * WORLD_Q16;
            int64_t max_qy = (int64_t)w->world_max_y * WORLD_Q16;
            if (next_qx < min_qx) next_qx = min_qx;
            else if (next_qx > max_qx) next_qx = max_qx;
            if (next_qy < min_qy) next_qy = min_qy;
            else if (next_qy > max_qy) next_qy = max_qy;
            w->player_x_q16 = next_qx;
            w->player_y_q16 = next_qy;
            w->player_x = q16_to_px(next_qx);
            w->player_y = q16_to_px(next_qy);
        }
        if (w->player_x == prev_x && w->player_y == prev_y) {
            w->player_moving = false;
            if (w->has_target && w->move_dir_x == 0 && w->move_dir_y == 0) {
                w->has_target = false;
                w->path_count = 0u;
                w->path_index = 0u;
            }
        }
    }
    if (!w->player_moving) {
        w->player_x_q16 = (int64_t)w->player_x * WORLD_Q16;
        w->player_y_q16 = (int64_t)w->player_y * WORLD_Q16;
    }

    w->anim_elapsed_ms += 33u;
    uint32_t frame_ms = w->player_moving ? 80u : 160u;
    if (w->anim_elapsed_ms >= frame_ms) {
        w->anim_elapsed_ms -= frame_ms;
        ++w->anim_frame;
    }
    inq_world_update_camera(w, vw, vh);
}

uint64_t inq_world_digest(const struct inq_world *w)
{
    struct inq_hash64 h;
    inq_hash64_init(&h);
    if (w) {
        inq_hash64_u32_le(&h, (uint32_t)w->player_x);
        inq_hash64_u32_le(&h, (uint32_t)w->player_y);
        inq_hash64_u64_le(&h, (uint64_t)w->player_x_q16);
        inq_hash64_u64_le(&h, (uint64_t)w->player_y_q16);
        inq_hash64_u32_le(&h, w->player_dir);
        inq_hash64_u32_le(&h, w->player_moving ? 1u : 0u);
        inq_hash64_u32_le(&h, w->has_target ? 1u : 0u);
        inq_hash64_u32_le(&h, (uint32_t)w->target_x);
        inq_hash64_u32_le(&h, (uint32_t)w->target_y);
        inq_hash64_u64_le(&h, (uint64_t)w->path_count);
        inq_hash64_u64_le(&h, (uint64_t)w->path_index);
        size_t pcount = w->path_count <= INQ_WORLD_PATH_MAX ? w->path_count : INQ_WORLD_PATH_MAX;
        for (size_t i = 0u; i < pcount; ++i) {
            inq_hash64_u32_le(&h, (uint32_t)w->path[i].x);
            inq_hash64_u32_le(&h, (uint32_t)w->path[i].y);
        }
        inq_hash64_u32_le(&h, (uint32_t)w->move_dir_x);
        inq_hash64_u32_le(&h, (uint32_t)w->move_dir_y);
        inq_hash64_u32_le(&h, w->anim_frame);
        inq_hash64_u32_le(&h, w->anim_elapsed_ms);
        inq_hash64_u32_le(&h, (uint32_t)w->hp);
        inq_hash64_u32_le(&h, (uint32_t)w->stamina);
        inq_hash64_u32_le(&h, (uint32_t)w->mana);
        inq_hash64_u32_le(&h, (uint32_t)w->cam_x);
        inq_hash64_u32_le(&h, (uint32_t)w->cam_y);
        inq_hash64_u32_le(&h, w->log_seq);
        inq_hash64_u32_le(&h, (uint32_t)w->log_scroll);
        inq_hash64_u64_le(&h, w->tick);
    }
    return inq_hash64_finish(&h);
}
