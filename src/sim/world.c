/* SPDX-License-Identifier: GPL-3.0-or-later */

#include "sim/world.h"

#include "core/core.h"
#include "fmt/fmt_textxml.h"
#include "input/input.h"
#include "vfs/vfs.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <math.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WORLD_Q16 INT64_C(65536)

static _Atomic uint64_t g_player_sprite_cache_seq = 1u;

enum world_asset { ASSET_GFX, ASSET_MAP, ASSET_MPS, ASSET_FONT, ASSET_CHR };

static int32_t get_script_var(const struct inq_world *w, const char *scope, const char *name);
static bool has_script_var(const struct inq_world *w, const char *scope, const char *name);
static void remove_script_var(struct inq_world *w, const char *scope, const char *name);
static bool reserve_script_vars(struct inq_world *w, size_t extra);
static void set_script_var(struct inq_world *w, const char *scope, const char *name,
                           int32_t value);
static bool write_dlg_var(struct inq_world *w, const char *scope, const char *name,
                          int32_t value);
static void snap_spawn_walkable(const struct inq_world *w, int32_t *x, int32_t *y);
static bool format_level_scope(char out[48], const char *prefix, const char *lvl_lower);
static bool within_radius(int64_t dx, int64_t dy, int64_t radius);
static bool exec_dlg_actions(struct inq_world *w, const char *action,
                             uint32_t vw, uint32_t vh, bool *out_end, size_t *out_back);
static bool validate_dlg_actions(struct inq_world *w, const char *action);
static bool exec_dlg_actions_tracked(struct inq_world *w, const char *action,
                                     uint32_t vw, uint32_t vh, bool *out_end,
                                     size_t *out_back, bool *out_ran_action);

struct npc_dialogue_actions {
    struct npc_dialogue_actions *next;
    char dlg_id[48];
    struct inq_dlg tree;
};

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

static bool load_level_asset(struct inq_vfs *vfs, const char *level, const char *ext,
                             enum world_asset type, void *out)
{
    char path[INQ_FMT_PATH_MAX];
    snprintf(path, sizeof(path), "graphics/%s_pri.%s", level, ext);
    if (inq_vfs_exists(vfs, path) && load_asset(vfs, path, type, out))
        return true;
    snprintf(path, sizeof(path), "graphics/%s.%s", level, ext);
    return inq_vfs_exists(vfs, path) && load_asset(vfs, path, type, out);
}

static char ascii_lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + ('a' - 'A')) : c;
}

static const char *strstr_ci(const char *hay, const char *needle)
{
    if (!*needle)
        return hay;
    for (; *hay; ++hay) {
        size_t i = 0u;
        while (needle[i] && hay[i] && ascii_lower(hay[i]) == ascii_lower(needle[i]))
            ++i;
        if (!needle[i])
            return hay;
    }
    return NULL;
}

static bool ascii_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static void trim_slice(const char **text, size_t *len)
{
    while (*len > 0u && ascii_space(**text)) {
        ++*text;
        --*len;
    }
    while (*len > 0u && ascii_space((*text)[*len - 1u]))
        --*len;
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

static bool eq_ascii_ci(const char *a, const char *b)
{
    return slice_equal(a, strlen(a), b);
}

static bool world_object_name_matches(const char *obj_name, const char *query)
{
    if (eq_ascii_ci(obj_name, query))
        return true;
    if (!strchr(query, '\\')) {
        const char *slash = strchr(obj_name, '\\');
        if (slash && eq_ascii_ci(slash + 1, query))
            return true;
    }
    return false;
}

static bool tag_is(const struct inq_xml_tok *tok, const char *name)
{
    return slice_equal(tok->name, tok->name_len, name);
}

static bool attr_value(const struct inq_xml_tok *tok, const char *name,
                       const char **value, size_t *len)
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
        if (slice_equal(attrs + key, key_len, name)) {
            *value = attrs + start;
            *len = i - start;
            return true;
        }
        ++i;
    }
    return false;
}

static bool attr_is(const struct inq_xml_tok *tok, const char *name, const char *value)
{
    const char *text;
    size_t len;
    return attr_value(tok, name, &text, &len) && slice_equal(text, len, value);
}

static char *load_xml(const struct inq_world *w, const char *path, size_t *xml_len)
{
    uint8_t *raw;
    size_t len;
    if (inq_vfs_read_alloc(w->vfs, path, &raw, &len) != INQ_VFS_OK)
        return NULL;

    char *xml = NULL;
    enum inq_fmt_err err = inq_textxml_to_utf8_lang(raw, len, w->lang, &xml, xml_len);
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

void inq_world_push_audio_cue(struct inq_world *w, enum inq_world_sfx_event kind,
                              uint32_t param, const char *name)
{
    if (!w || kind == INQ_SFX_NONE)
        return;
    if (w->audio_cue_count == INQ_WORLD_AUDIO_QUEUE_MAX) {
        w->audio_cue_head = (w->audio_cue_head + 1u) % INQ_WORLD_AUDIO_QUEUE_MAX;
        --w->audio_cue_count;
    }
    size_t index = (w->audio_cue_head + w->audio_cue_count) % INQ_WORLD_AUDIO_QUEUE_MAX;
    struct inq_world_audio_cue *cue = &w->audio_cues[index];
    memset(cue, 0, sizeof(*cue));
    cue->kind = kind;
    cue->param = param;
    if (name)
        copy_slice(cue->name, sizeof(cue->name), name, strlen(name));
    ++w->audio_cue_count;
}

bool inq_world_pop_audio_cue(struct inq_world *w, struct inq_world_audio_cue *out)
{
    if (!w || !out || w->audio_cue_count == 0u)
        return false;
    *out = w->audio_cues[w->audio_cue_head];
    w->audio_cue_head = (w->audio_cue_head + 1u) % INQ_WORLD_AUDIO_QUEUE_MAX;
    --w->audio_cue_count;
    return true;
}

static void add_audio_zone(const char **names, size_t max_names, size_t *count,
                           inq_world_zone_filter_fn filter, void *filter_opaque,
                           const char *name)
{
    if (!names || !name || !*name || *count >= max_names)
        return;
    if (filter && !filter(name, filter_opaque))
        return;
    size_t len = strlen(name);
    for (size_t i = 0u; i < *count; ++i) {
        if (slice_equal(name, len, names[i]))
            return;
    }
    names[(*count)++] = name;
}

size_t inq_world_audio_zones(const struct inq_world *w, const char **out_names,
                             size_t max_names, inq_world_zone_filter_fn filter,
                             void *filter_opaque, bool *out_in_combat)
{
    if (out_names && max_names > 0u) {
        for (size_t i = 0u; i < max_names; ++i)
            out_names[i] = NULL;
    }
    if (out_in_combat)
        *out_in_combat = false;
    if (!w)
        return 0u;

    size_t count = 0u;
    if (out_names && max_names > 0u) {
        const char *fallbacks[2];
        size_t fallback_count = 0u;
        if (w->has_level_map && w->level_map.region_count > 0u &&
            w->level_map.regions[0].rect_count == 0u) {
            add_audio_zone(fallbacks, 2u, &fallback_count, filter, filter_opaque,
                           w->level_map.regions[0].name);
        }
        add_audio_zone(fallbacks, 2u, &fallback_count, filter, filter_opaque, w->level_name);

        bool fallback_added[2] = {false, false};
        size_t pending_fallbacks = fallback_count;
        if (w->has_level_map) {
            const struct inq_map *map = &w->level_map;
            for (size_t i = 0u; i < map->region_count && count < max_names; ++i) {
                const struct inq_map_region *region = &map->regions[i];
                for (size_t j = 0u; j < region->rect_count; ++j) {
                    const struct inq_map_rect *rect = &region->rects[j];
                    if (rect->x1 <= w->player_x && w->player_x <= rect->x2 &&
                        rect->y1 <= w->player_y && w->player_y <= rect->y2) {
                        size_t name_len = strlen(region->name);
                        size_t fb_match = fallback_count;
                        for (size_t k = 0u; k < fallback_count; ++k) {
                            if (!fallback_added[k] &&
                                slice_equal(region->name, name_len, fallbacks[k])) {
                                fb_match = k;
                                break;
                            }
                        }
                        size_t reserve_after = fb_match < fallback_count
                            ? pending_fallbacks - 1u : pending_fallbacks;
                        size_t region_cap = max_names > reserve_after
                            ? max_names - reserve_after : 0u;
                        if (count < region_cap) {
                            size_t before = count;
                            add_audio_zone(out_names, region_cap, &count, filter,
                                           filter_opaque, region->name);
                            if (count > before && fb_match < fallback_count) {
                                fallback_added[fb_match] = true;
                                --pending_fallbacks;
                            }
                        }
                        break;
                    }
                }
            }
        }
        for (size_t k = 0u; k < fallback_count; ++k) {
            if (!fallback_added[k])
                add_audio_zone(out_names, max_names, &count, filter, filter_opaque, fallbacks[k]);
        }
    }

    if (out_in_combat) {
        for (size_t i = 0u; i < w->npc_count; ++i) {
            const struct inq_world_npc *npc = &w->npcs[i];
            if (!npc->dead && npc->hostile &&
                (npc->combat_state == INQ_NPC_CHASE || npc->combat_state == INQ_NPC_ATTACK ||
                 npc->combat_state == INQ_NPC_HIT)) {
                *out_in_combat = true;
                break;
            }
        }
    }
    return count;
}

static void lower_string(char *s)
{
    for (; *s; ++s)
        *s = *s == '\\' ? '/' : ascii_lower(*s);
}

static bool lower_copy_token(const char *src, char *dst, size_t cap)
{
    if (!src || cap == 0u)
        return false;
    for (size_t i = 0u; i < cap; ++i) {
        dst[i] = (char)tolower((unsigned char)src[i]);
        if (src[i] == '\0')
            return i > 0u;
    }
    dst[0] = '\0';
    return false;
}

static uint8_t chr_dir_from_delta(int64_t dx, int64_t dy)
{
    if (dx == 0 && dy == 0)
        return 6u;

    uint64_t ax = dx < 0 ? 0u - (uint64_t)dx : (uint64_t)dx;
    uint64_t ay = dy < 0 ? 0u - (uint64_t)dy : (uint64_t)dy;
    /* Scale by tan(22.5 degrees) without overflowing the magnitudes. */
    if (ay <= (ax / 1000u) * 414u + (ax % 1000u) * 414u / 1000u)
        return dx < 0 ? 0u : 4u;
    if (ax <= (ay / 1000u) * 414u + (ay % 1000u) * 414u / 1000u)
        return dy < 0 ? 2u : 6u;
    if (dy < 0)
        return dx < 0 ? 1u : 3u;
    return dx < 0 ? 7u : 5u;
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
    bool active, reading_travel, reading_script, has_travel;
    bool reading_act, reading_outdoor, reading_loading, outdoor;
    bool reading_map1, reading_map2, has_map1, has_map2;
    uint8_t start_act;
    int32_t x, y;
    int32_t map1[4], map2[4];
    char loading_screen[32];
    char *first_script;
    size_t first_script_len;
    size_t first_script_cap;
    bool first_script_oom;
};

static uint8_t parse_start_act(const char *text, size_t len)
{
    trim_slice(&text, &len);
    return len == 1u && text[0] >= '1' && text[0] <= '3' ? (uint8_t)(text[0] - '0') : 0u;
}

static bool parse_i32_tuple(const char *text, size_t len, size_t n, int32_t *out)
{
    int32_t coords[4];
    if (n > sizeof(coords) / sizeof(coords[0]))
        return false;
    const char *end = text + len;
    for (size_t i = 0; i < n; ++i) {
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
        if (i + 1u < n && (text == end || !ascii_space(*text)))
            return false;
    }
    while (text < end && ascii_space(*text))
        ++text;
    if (text != end)
        return false;
    memcpy(out, coords, n * sizeof(coords[0]));
    return true;
}

static bool parse_travel(const char *text, size_t len, int32_t *x, int32_t *y)
{
    int32_t coords[2];
    if (!parse_i32_tuple(text, len, 2u, coords))
        return false;
    *x = coords[0];
    *y = coords[1];
    return true;
}

static bool scan_level(const struct inq_xml_tok *tok, void *user)
{
    struct level_xml *ctx = user;
    if (tok->kind == INQ_XML_TOK_TEXT) {
        if (!ctx->active)
            return true;
        if (ctx->reading_travel &&
            parse_travel(tok->text, tok->text_len, &ctx->x, &ctx->y))
            ctx->has_travel = true;
        if (ctx->reading_act)
            ctx->start_act = parse_start_act(tok->text, tok->text_len);
        if (ctx->reading_map1 && parse_i32_tuple(tok->text, tok->text_len, 4u, ctx->map1))
            ctx->has_map1 = true;
        if (ctx->reading_map2 && parse_i32_tuple(tok->text, tok->text_len, 4u, ctx->map2))
            ctx->has_map2 = true;
        if (ctx->reading_script) {
            if (ctx->first_script_len == SIZE_MAX ||
                tok->text_len > SIZE_MAX - ctx->first_script_len - 1u) {
                ctx->first_script_oom = true;
                return false;
            }
            size_t needed = ctx->first_script_len + tok->text_len + 1u;
            if (needed > ctx->first_script_cap) {
                size_t cap = ctx->first_script_cap ? ctx->first_script_cap : 256u;
                while (cap < needed) {
                    if (cap > SIZE_MAX / 2u) {
                        cap = needed;
                        break;
                    }
                    cap *= 2u;
                }
                char *script = realloc(ctx->first_script, cap);
                if (!script) {
                    ctx->first_script_oom = true;
                    return false;
                }
                ctx->first_script = script;
                ctx->first_script_cap = cap;
            }
            memcpy(ctx->first_script + ctx->first_script_len, tok->text, tok->text_len);
            ctx->first_script_len += tok->text_len;
            ctx->first_script[ctx->first_script_len] = '\0';
        }
        if (ctx->reading_outdoor) {
            const char *text = tok->text;
            size_t len = tok->text_len;
            trim_slice(&text, &len);
            ctx->outdoor = slice_equal(text, len, "1") || slice_equal(text, len, "true");
        }
        if (ctx->reading_loading) {
            const char *text = tok->text;
            size_t len = tok->text_len;
            trim_slice(&text, &len);
            copy_slice(ctx->loading_screen, sizeof(ctx->loading_screen), text, len);
            lower_string(ctx->loading_screen);
        }
    } else if (tag_is(tok, "level")) {
        if (ctx->active && tok->kind == INQ_XML_TOK_CLOSE) {
            ctx->active = false;
            ctx->reading_travel = false;
            ctx->reading_script = false;
            ctx->reading_act = false;
            ctx->reading_map1 = false;
            ctx->reading_map2 = false;
            ctx->reading_outdoor = false;
            ctx->reading_loading = false;
            return true;
        }
        ctx->active = tok->kind == INQ_XML_TOK_OPEN && attr_is(tok, "name", ctx->name);
    } else if (ctx->active) {
        if (tag_is(tok, "mapTravelPos"))
            ctx->reading_travel = tok->kind == INQ_XML_TOK_OPEN;
        else if (tag_is(tok, "firstScript")) {
            ctx->reading_script = tok->kind == INQ_XML_TOK_OPEN;
            if (ctx->reading_script) {
                ctx->first_script_len = 0u;
                if (ctx->first_script)
                    ctx->first_script[0] = '\0';
            }
        }
        else if (tag_is(tok, "startAct"))
            ctx->reading_act = tok->kind == INQ_XML_TOK_OPEN;
        else if (tag_is(tok, "mapMapping1"))
            ctx->reading_map1 = tok->kind == INQ_XML_TOK_OPEN;
        else if (tag_is(tok, "mapMapping2"))
            ctx->reading_map2 = tok->kind == INQ_XML_TOK_OPEN;
        else if (tag_is(tok, "outdoor"))
            ctx->reading_outdoor = tok->kind == INQ_XML_TOK_OPEN;
        else if (tag_is(tok, "loadingScreen"))
            ctx->reading_loading = tok->kind == INQ_XML_TOK_OPEN;
    }
    return true;
}

struct travel_xml {
    const struct inq_world *w;
    struct inq_world_travel_target *out;
    size_t cap, count;
    struct inq_world_travel_target target;
    uint8_t target_act;
    bool outdoor, has_travel;
    enum { TRAVEL_NONE, TRAVEL_OUTDOOR, TRAVEL_VISIBLE, TRAVEL_LOADING,
           TRAVEL_POS, TRAVEL_ACT } field;
};

static bool has_vis_level(const struct inq_world *w, const char *level_lower)
{
    char vis_key[sizeof("_vislevel_") + sizeof(w->level_name) - 1u];
    snprintf(vis_key, sizeof(vis_key), "_vislevel_%s", level_lower);
    return get_script_var(w, "", vis_key) != 0;
}

static uint8_t travel_level_act(const char *level_lower)
{
    if (strncmp(level_lower, "alvaron", 7u) == 0 ||
        strncmp(level_lower, "cs_", 3u) == 0 ||
        strncmp(level_lower, "sch_", 4u) == 0 ||
        strcmp(level_lower, "aex") == 0 ||
        strcmp(level_lower, "rc") == 0)
        return 3u;
    if (strncmp(level_lower, "gatz", 4u) == 0 ||
        strncmp(level_lower, "glatz", 5u) == 0 ||
        strncmp(level_lower, "glat_", 5u) == 0 ||
        strncmp(level_lower, "gln_", 4u) == 0 ||
        strncmp(level_lower, "gos", 3u) == 0 ||
        strncmp(level_lower, "lf_", 3u) == 0 ||
        strcmp(level_lower, "gc") == 0 ||
        strcmp(level_lower, "gpc") == 0)
        return 2u;
    return 1u;
}

static bool scan_travel_levels(const struct inq_xml_tok *tok, void *user)
{
    struct travel_xml *ctx = user;
    struct inq_world_travel_target *target = &ctx->target;
    if (tok->kind == INQ_XML_TOK_TEXT) {
        const char *value = tok->text;
        size_t len = tok->text_len;
        trim_slice(&value, &len);
        switch (ctx->field) {
        case TRAVEL_OUTDOOR:
        case TRAVEL_VISIBLE: {
            bool enabled = slice_equal(value, len, "1") || slice_equal(value, len, "true");
            if (ctx->field == TRAVEL_OUTDOOR)
                ctx->outdoor = enabled;
            else
                target->start_visible = enabled;
            break;
        }
        case TRAVEL_LOADING:
            copy_slice(target->loading_screen, sizeof(target->loading_screen), value, len);
            lower_string(target->loading_screen);
            break;
        case TRAVEL_POS:
            ctx->has_travel = parse_travel(value, len, &target->travel_x, &target->travel_y);
            break;
        case TRAVEL_ACT: {
            uint8_t act = parse_start_act(value, len);
            if (act != 0u)
                ctx->target_act = act;
            break;
        }
        case TRAVEL_NONE:
            break;
        }
    } else if (tag_is(tok, "level")) {
        if (tok->kind == INQ_XML_TOK_CLOSE && target->level_name[0] &&
            ctx->outdoor && ctx->has_travel) {
            if (ctx->count < ctx->cap) {
                target->act = ctx->target_act;
                target->unlocked = target->start_visible || has_vis_level(ctx->w, target->level_name);
                ctx->out[ctx->count] = *target;
            }
            ++ctx->count;
        }
        *target = (struct inq_world_travel_target){0};
        ctx->target_act = 1u;
        ctx->field = TRAVEL_NONE;
        ctx->outdoor = ctx->has_travel = false;
        const char *name;
        size_t len;
        if (tok->kind == INQ_XML_TOK_OPEN && attr_value(tok, "name", &name, &len) &&
            len < sizeof(target->level_name)) {
            copy_slice(target->level_name, sizeof(target->level_name), name, len);
            lower_string(target->level_name);
            ctx->target_act = travel_level_act(target->level_name);
        }
    } else {
        ctx->field = TRAVEL_NONE;
        if (tok->kind != INQ_XML_TOK_OPEN || !target->level_name[0])
            return true;
        if (tag_is(tok, "outdoor"))
            ctx->field = TRAVEL_OUTDOOR;
        else if (tag_is(tok, "startVisibleMap"))
            ctx->field = TRAVEL_VISIBLE;
        else if (tag_is(tok, "loadingScreen"))
            ctx->field = TRAVEL_LOADING;
        else if (tag_is(tok, "mapTravelPos"))
            ctx->field = TRAVEL_POS;
        else if (tag_is(tok, "startAct"))
            ctx->field = TRAVEL_ACT;
    }
    return true;
}

size_t inq_world_list_travel_targets(const struct inq_world *w,
                                     struct inq_world_travel_target *out, size_t cap)
{
    if (!w || !w->vfs)
        return 0u;
    size_t len;
    char *xml = load_xml(w, "data/levelsinfo.txt", &len);
    if (!xml)
        return 0u;
    struct travel_xml ctx = { .w = w, .out = out, .cap = out ? cap : 0u };
    inq_textxml_scan(xml, len, scan_travel_levels, &ctx);
    free(xml);
    return ctx.count;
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

static int32_t clamp_coord(int64_t value, int32_t low, int32_t high);

struct npc_xml {
    struct inq_world *w;
    const char *target_id;
    size_t target_index;
    bool active, in_char_attribs, in_default_weapon, in_default_armour;
    bool in_sounds;
    bool in_items, in_item;
    size_t depth;
    enum {
        NPC_NO_FIELD, NPC_NAME, NPC_LAYER, NPC_DIALOGUE, NPC_LEVEL, NPC_AIFLAGS,
        NPC_ATTS, NPC_IMUNITIES, NPC_ALIGNMENT, NPC_EXPERIENCE, NPC_VIS_RANGE, NPC_VIS_ANGLE,
        NPC_MIN_MONEY, NPC_MAX_MONEY, NPC_WEAPON, NPC_ARMOUR, NPC_SFX_HIT, NPC_SFX_DEATH,
        NPC_SHOP_ITEMS, NPC_ABILITIES, NPC_SHOP_ITEM_NAME,
        NPC_HEAR_RANGE, NPC_ARCH_TYPE, NPC_COWARDICE, NPC_VIS_SPEED, NPC_SPELLS_FLAGS,
        NPC_SFX_CALL_HELP, NPC_SFX_ENEMY_SEEN
    } field;
    char id[41];
    char layer[64];
    char dialogue[41];
    char def_weapon[64], def_armour[64];
    char sfx_hit[64], sfx_death[64];
    char sfx_call_help[64], sfx_enemy_seen[64];
    char raw_sfx[256];
    size_t raw_sfx_len;
    bool raw_sfx_overflow;
    bool raw_sfx_comment;
    int32_t level;
    int32_t str, dex, con, intel, cha;
    int16_t resists[INQ_DMG_TYPE_COUNT];
    int32_t alignment, exp_gain, vis_range, vis_angle, min_money, max_money;
    int32_t hear_range, arch_type, cowardice;
    uint16_t vis_speed_pct;
    uint64_t spell_flags_lo, pending_spell_flags_lo;
    uint16_t spell_flags_hi, pending_spell_flags_hi;
    uint32_t ai_flags;
    uint32_t shop_type_mask;
    uint8_t skill_smith, skill_identify, skill_perception;
    uint8_t skill_melee, skill_armor, skill_defense;
    uint32_t pending_shop_type_mask;
    uint8_t pending_skill_smith, pending_skill_identify, pending_skill_perception;
    uint8_t pending_skill_melee, pending_skill_armor, pending_skill_defense;
    size_t shop_num_idx;
    unsigned shop_num_val;
    bool shop_num_active, shop_num_digits, shop_num_neg, shop_num_bad;
    char shop_items[INQ_WORLD_NPC_MAX_SHOP_ITEMS][51];
    size_t shop_item_count;
    char raw_shop[512];
    size_t raw_shop_len;
    bool raw_shop_overflow;
    bool shop_items_overflow;
    bool *failed;
};

static void normalize_char_sfx(const char *raw, size_t len, char *out, size_t cap)
{
    if (out && cap)
        out[0] = '\0';
    if (!raw || !out || !cap)
        return;

    const char *comment = memchr(raw, ';', len);
    if (comment)
        len = (size_t)(comment - raw);
    trim_slice(&raw, &len);
    if (len == 0u || raw[0] == '/' || raw[0] == '\\')
        return;

    /* Allow the extension and the extra byte in the source "zlodej/" directory. */
    char stem[sizeof(((struct npc_xml *)0)->sfx_hit) + sizeof(".wav")];
    size_t stem_len = 0u;
    for (size_t i = 0u; i < len; ++i) {
        char c = ascii_lower(raw[i]);
        if (c == '.' && i + 1u < len && raw[i + 1u] == '.')
            return;
        if (c == '/' || c == '\\') {
            if (stem_len > 0u && stem[stem_len - 1u] == '/')
                continue;
            c = '/';
        } else if (!(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9') &&
                   c != '_' && c != '.' && c != '-') {
            return;
        }
        if (stem_len == sizeof stem - 1u)
            return;
        stem[stem_len++] = c;
    }
    if (stem_len >= 4u && memcmp(stem + stem_len - 4u, ".wav", 4u) == 0)
        stem_len -= 4u;
    if (stem_len == 0u || stem[stem_len - 1u] == '/')
        return;
    stem[stem_len] = '\0';

    const char *prefix = "";
    size_t skip = 0u;
    if (strncmp(stem, "zlodej/zlodej_", sizeof "zlodej/zlodej_" - 1u) == 0) {
        prefix = "rogue/";
        skip = sizeof "zlodej/" - 1u;
    } else if (strncmp(stem, "zombieprincezna/", sizeof "zombieprincezna/" - 1u) == 0) {
        prefix = "zombie-princezna/";
        skip = sizeof "zombieprincezna/" - 1u;
    }
    size_t prefix_len = strlen(prefix);
    size_t out_len = prefix_len + stem_len - skip;
    if (out_len < cap) {
        memcpy(out, prefix, prefix_len);
        memcpy(out + prefix_len, stem + skip, stem_len - skip + 1u);
    }
}

static void finalize_npc_sfx(struct npc_xml *ctx)
{
    char *dst;
    switch (ctx->field) {
    case NPC_SFX_HIT: dst = ctx->sfx_hit; break;
    case NPC_SFX_DEATH: dst = ctx->sfx_death; break;
    case NPC_SFX_CALL_HELP: dst = ctx->sfx_call_help; break;
    case NPC_SFX_ENEMY_SEEN: dst = ctx->sfx_enemy_seen; break;
    default: return;
    }
    size_t cap = sizeof(ctx->sfx_hit);
    if (ctx->raw_sfx_overflow)
        dst[0] = '\0';
    else
        normalize_char_sfx(ctx->raw_sfx, ctx->raw_sfx_len, dst, cap);
    ctx->raw_sfx_len = 0u;
    ctx->raw_sfx_overflow = false;
    ctx->raw_sfx_comment = false;
}

static void commit_npc_shop_number(struct npc_xml *ctx)
{
    if (!ctx->shop_num_active)
        return;
    if (!ctx->shop_num_digits) {
        ctx->shop_num_bad = true;
        ctx->shop_num_active = false;
        return;
    }
    if (!ctx->shop_num_bad) {
        const bool abilities = ctx->field == NPC_ABILITIES;
        const bool spells = ctx->field == NPC_SPELLS_FLAGS;
        const size_t limit = spells ? 70u : (abilities ? 33u : 17u);
        if (ctx->shop_num_idx < limit) {
            if (spells) {
                if (ctx->shop_num_val != 0u) {
                    if (ctx->shop_num_idx < 64u)
                        ctx->pending_spell_flags_lo |= UINT64_C(1) << ctx->shop_num_idx;
                    else
                        ctx->pending_spell_flags_hi |=
                            (uint16_t)(1u << (ctx->shop_num_idx - 64u));
                }
            } else if (!abilities) {
                if (ctx->shop_num_val != 0u)
                    ctx->pending_shop_type_mask |= UINT32_C(1) << ctx->shop_num_idx;
            } else {
                uint8_t skill = ctx->shop_num_neg ? 0u
                    : (uint8_t)(ctx->shop_num_val > 100u ? 100u : ctx->shop_num_val);
                switch (ctx->shop_num_idx) {
                case 7u: ctx->pending_skill_melee = skill; break;
                case 9u: ctx->pending_skill_armor = skill; break;
                case 10u: ctx->pending_skill_perception = skill; break;
                case 23u: ctx->pending_skill_defense = skill; break;
                case 24u: ctx->pending_skill_smith = skill; break;
                case 32u: ctx->pending_skill_identify = skill; break;
                }
            }
            ++ctx->shop_num_idx;
        }
    }
    ctx->shop_num_active = false;
    ctx->shop_num_digits = false;
    ctx->shop_num_neg = false;
    ctx->shop_num_val = 0u;
}

static void feed_npc_shop_numbers(struct npc_xml *ctx, const char *text, size_t len)
{
    for (size_t i = 0u; i < len && !ctx->shop_num_bad; ++i) {
        char c = text[i];
        if (isspace((unsigned char)c)) {
            commit_npc_shop_number(ctx);
        } else if (!ctx->shop_num_active && (c == '-' || c == '+')) {
            ctx->shop_num_active = true;
            ctx->shop_num_digits = false;
            ctx->shop_num_neg = (c == '-');
            ctx->shop_num_val = 0u;
        } else if (c >= '0' && c <= '9') {
            ctx->shop_num_active = true;
            ctx->shop_num_digits = true;
            if (ctx->shop_num_val < 100u)
                ctx->shop_num_val = ctx->shop_num_val * 10u + (unsigned)(c - '0');
        } else {
            ctx->shop_num_bad = true;
            ctx->shop_num_active = false;
        }
    }
}

static void finalize_npc_shop(struct npc_xml *ctx)
{
    if (ctx->field == NPC_SHOP_ITEMS || ctx->field == NPC_ABILITIES ||
        ctx->field == NPC_SPELLS_FLAGS) {
        commit_npc_shop_number(ctx);
        if (!ctx->shop_num_bad) {
            if (ctx->field == NPC_SHOP_ITEMS) {
                ctx->shop_type_mask = ctx->pending_shop_type_mask;
            } else if (ctx->field == NPC_SPELLS_FLAGS) {
                ctx->spell_flags_lo = ctx->pending_spell_flags_lo;
                ctx->spell_flags_hi = ctx->pending_spell_flags_hi;
            } else {
                ctx->skill_smith = ctx->pending_skill_smith;
                ctx->skill_identify = ctx->pending_skill_identify;
                ctx->skill_perception = ctx->pending_skill_perception;
                ctx->skill_melee = ctx->pending_skill_melee;
                ctx->skill_armor = ctx->pending_skill_armor;
                ctx->skill_defense = ctx->pending_skill_defense;
            }
        }
        ctx->pending_shop_type_mask = 0u;
        ctx->pending_spell_flags_lo = 0u;
        ctx->pending_spell_flags_hi = 0u;
        ctx->pending_skill_smith = 0u;
        ctx->pending_skill_identify = 0u;
        ctx->pending_skill_perception = 0u;
        ctx->pending_skill_melee = 0u;
        ctx->pending_skill_armor = 0u;
        ctx->pending_skill_defense = 0u;
        ctx->shop_num_idx = 0u;
        ctx->shop_num_val = 0u;
        ctx->shop_num_active = ctx->shop_num_digits = ctx->shop_num_neg = ctx->shop_num_bad = false;
    } else if (ctx->field == NPC_SHOP_ITEM_NAME) {
        if (ctx->raw_shop_overflow) {
            ctx->shop_items_overflow = true;
        } else {
            const char *text = ctx->raw_shop;
            size_t len = ctx->raw_shop_len;
            trim_slice(&text, &len);
            if (len >= sizeof(ctx->shop_items[0])) {
                ctx->shop_items_overflow = true;
            } else if (len > 0u) {
                char name[sizeof(ctx->shop_items[0])];
                copy_slice(name, sizeof(name), text, len);
                size_t i = 0u;
                for (; i < ctx->shop_item_count; ++i) {
                    if (eq_ascii_ci(ctx->shop_items[i], name))
                        break;
                }
                if (i == ctx->shop_item_count) {
                    if (i < INQ_WORLD_NPC_MAX_SHOP_ITEMS)
                        copy_slice(ctx->shop_items[ctx->shop_item_count++],
                                   sizeof(ctx->shop_items[0]), text, len);
                    else
                        ctx->shop_items_overflow = true;
                }
            }
        }
    } else {
        return;
    }
    ctx->raw_shop_len = 0u;
    ctx->raw_shop_overflow = false;
}

static enum inq_damage_type npc_attack_damage_type(const char *id, int32_t magic_type)
{
    if (magic_type > 0) {
        switch (magic_type) {
        case 1: return INQ_DMG_FIRE;
        case 2: return INQ_DMG_FROST;
        case 3: return INQ_DMG_LIGHTNING;
        case 4: return INQ_DMG_POISON;
        default: return INQ_DMG_MAGIC;
        }
    }

    if (strstr_ci(id, "_spell") || strstr_ci(id, "mage") || strstr_ci(id, "nekromant"))
        return INQ_DMG_MAGIC;
    if (strstr_ci(id, "fire") || strstr_ci(id, "ohn") ||
        strstr_ci(id, "demon") || strstr_ci(id, "ifrit"))
        return INQ_DMG_FIRE;
    if (strstr_ci(id, "frost") || strstr_ci(id, "led") || strstr_ci(id, "ice"))
        return INQ_DMG_FROST;
    if (strstr_ci(id, "light") || strstr_ci(id, "blesk"))
        return INQ_DMG_LIGHTNING;
    if (strstr_ci(id, "poison") || strstr_ci(id, "jed") ||
        strstr_ci(id, "pavouk") || strstr_ci(id, "spider"))
        return INQ_DMG_POISON;
    return INQ_DMG_PHYSICAL;
}

static bool scan_npc(const struct inq_xml_tok *tok, void *user)
{
    struct npc_xml *ctx = user;
    if (tok->kind == INQ_XML_TOK_TEXT) {
        if (!ctx->active || ctx->field == NPC_NO_FIELD)
            return true;
        if (ctx->field == NPC_SFX_HIT || ctx->field == NPC_SFX_DEATH ||
            ctx->field == NPC_SFX_CALL_HELP || ctx->field == NPC_SFX_ENEMY_SEEN) {
            for (size_t i = 0u; i < tok->text_len; ++i) {
                if (ctx->raw_sfx_comment)
                    break;
                char c = tok->text[i];
                if (c == ';') {
                    ctx->raw_sfx_comment = true;
                    break;
                }
                if (ctx->raw_sfx_len == 0u && isspace((unsigned char)c))
                    continue;
                if (ctx->raw_sfx_len < sizeof(ctx->raw_sfx))
                    ctx->raw_sfx[ctx->raw_sfx_len++] = c;
                else if (!isspace((unsigned char)c))
                    ctx->raw_sfx_overflow = true;
            }
            return true;
        }
        if (ctx->field == NPC_SHOP_ITEMS || ctx->field == NPC_ABILITIES ||
            ctx->field == NPC_SPELLS_FLAGS) {
            feed_npc_shop_numbers(ctx, tok->text, tok->text_len);
            return true;
        }
        if (ctx->field == NPC_SHOP_ITEM_NAME) {
            for (size_t i = 0u; i < tok->text_len; ++i) {
                char c = tok->text[i];
                if (ctx->raw_shop_len == 0u && isspace((unsigned char)c))
                    continue;
                if (ctx->raw_shop_len < sizeof(ctx->raw_shop))
                    ctx->raw_shop[ctx->raw_shop_len++] = c;
                else if (!isspace((unsigned char)c))
                    ctx->raw_shop_overflow = true;
            }
            return true;
        }
        const char *text = tok->text;
        size_t len = tok->text_len;
        trim_slice(&text, &len);
        if (ctx->field == NPC_NAME && len < sizeof(ctx->id))
            copy_slice(ctx->id, sizeof(ctx->id), text, len);
        else if (ctx->field == NPC_LAYER && len < sizeof(ctx->layer))
            copy_slice(ctx->layer, sizeof(ctx->layer), text, len);
        else if (ctx->field == NPC_DIALOGUE)
            copy_slice(ctx->dialogue, sizeof(ctx->dialogue), text, len);
        else if (ctx->field == NPC_WEAPON && len < sizeof(ctx->def_weapon))
            copy_slice(ctx->def_weapon, sizeof(ctx->def_weapon), text, len);
        else if (ctx->field == NPC_ARMOUR && len < sizeof(ctx->def_armour))
            copy_slice(ctx->def_armour, sizeof(ctx->def_armour), text, len);
        else if ((ctx->field >= NPC_LEVEL && ctx->field <= NPC_MAX_MONEY) ||
                 ctx->field == NPC_HEAR_RANGE || ctx->field == NPC_ARCH_TYPE ||
                 ctx->field == NPC_COWARDICE || ctx->field == NPC_VIS_SPEED) {
            char numbers[128];
            if (len >= sizeof(numbers))
                return true;
            copy_slice(numbers, sizeof(numbers), text, len);
            if (ctx->field == NPC_AIFLAGS) {
                ctx->ai_flags = (uint32_t)strtoul(numbers, NULL, 10);
            } else if (ctx->field == NPC_ATTS) {
                int32_t *const attrs[] = {
                    &ctx->str, &ctx->dex, &ctx->con, &ctx->intel, &ctx->cha
                };
                const char *p = numbers;
                for (size_t i = 0; i < sizeof(attrs) / sizeof(attrs[0]); ++i) {
                    char *end;
                    intmax_t value = strtoimax(p, &end, 10);
                    if (end == p || (*end && !isspace((unsigned char)*end)))
                        break;
                    *attrs[i] = clamp_coord(value, INT32_MIN, INT32_MAX);
                    p = end;
                }
            } else if (ctx->field == NPC_IMUNITIES) {
                const char *p = numbers;
                for (size_t i = 0u; i < INQ_DMG_TYPE_COUNT; ++i) {
                    char *end;
                    intmax_t value = strtoimax(p, &end, 10);
                    if (end == p || (*end && !isspace((unsigned char)*end)))
                        break;
                    ctx->resists[i] = (int16_t)clamp_coord(value, -100, 100);
                    p = end;
                }
            } else if (ctx->field == NPC_HEAR_RANGE) {
                ctx->hear_range = clamp_coord(strtoimax(numbers, NULL, 10), 0, INT32_MAX);
            } else if (ctx->field == NPC_ARCH_TYPE) {
                ctx->arch_type = clamp_coord(strtoimax(numbers, NULL, 10), 0, 255);
            } else if (ctx->field == NPC_COWARDICE) {
                ctx->cowardice = clamp_coord(strtoimax(numbers, NULL, 10), 0, 100);
            } else if (ctx->field == NPC_VIS_SPEED) {
                char *end;
                double v = strtod(numbers, &end);
                if (end != numbers && v > 0.0) {
                    double pct = v * 100.0 + 0.5;
                    ctx->vis_speed_pct = pct < 50.0 ? 50u : (pct > 200.0 ? 200u : (uint16_t)pct);
                }
            } else {
                int32_t *const fields[] = {
                    [NPC_LEVEL] = &ctx->level, [NPC_ALIGNMENT] = &ctx->alignment,
                    [NPC_EXPERIENCE] = &ctx->exp_gain, [NPC_VIS_RANGE] = &ctx->vis_range,
                    [NPC_VIS_ANGLE] = &ctx->vis_angle, [NPC_MIN_MONEY] = &ctx->min_money,
                    [NPC_MAX_MONEY] = &ctx->max_money
                };
                *fields[ctx->field] = clamp_coord(strtoimax(numbers, NULL, 10),
                                                  INT32_MIN, INT32_MAX);
            }
        }
        return true;
    }

    finalize_npc_sfx(ctx);
    finalize_npc_shop(ctx);
    if (ctx->active && !tag_is(tok, "CharType")) {
        if (tok->kind == INQ_XML_TOK_OPEN)
            ++ctx->depth;
        else if (tok->kind == INQ_XML_TOK_CLOSE && ctx->depth)
            --ctx->depth;
    }
    if (tag_is(tok, "CharType")) {
        if (tok->kind == INQ_XML_TOK_CLOSE && ctx->active && ctx->id[0] &&
            (!ctx->target_id || eq_ascii_ci(ctx->id, ctx->target_id) ||
             (ctx->dialogue[0] && eq_ascii_ci(ctx->dialogue, ctx->target_id)))) {
            lower_string(ctx->layer);
            int32_t index = -1;
            bool matched = false;
            const struct inq_item_def *weapon = inq_itm_find(&ctx->w->itm_db, ctx->def_weapon);
            const struct inq_item_def *armour = inq_itm_find(&ctx->w->itm_db, ctx->def_armour);
            int32_t level = ctx->level > 0 ? ctx->level : 1;
            size_t start = ctx->target_index == SIZE_MAX ? 0u : ctx->target_index;
            size_t end = ctx->target_index == SIZE_MAX
                ? ctx->w->npc_count
                : (ctx->target_index < ctx->w->npc_count ? ctx->target_index + 1u : start);
            for (size_t i = start; i < end; ++i) {
                struct inq_world_npc *npc = &ctx->w->npcs[i];
                if (npc->is_synthetic) {
                    if (!eq_ascii_ci(ctx->id, npc->id) &&
                        !(ctx->dialogue[0] && eq_ascii_ci(ctx->dialogue, npc->id)))
                        continue;
                } else if (!slice_equal(ctx->id, strlen(ctx->id), npc->id)) {
                    continue;
                }
                if (ctx->shop_items_overflow) {
                    if (ctx->failed)
                        *ctx->failed = true;
                    return false;
                }
                if (npc->is_synthetic)
                    copy_slice(npc->id, sizeof(npc->id), ctx->id, strlen(ctx->id));
                memcpy(npc->dialogue, ctx->dialogue, sizeof(npc->dialogue));
                memcpy(npc->sfx_hit, ctx->sfx_hit, sizeof(npc->sfx_hit));
                memcpy(npc->sfx_death, ctx->sfx_death, sizeof(npc->sfx_death));
                memcpy(npc->sfx_call_help, ctx->sfx_call_help, sizeof(npc->sfx_call_help));
                memcpy(npc->sfx_enemy_seen, ctx->sfx_enemy_seen, sizeof(npc->sfx_enemy_seen));
                npc->spell_flags_lo = ctx->spell_flags_lo;
                npc->spell_flags_hi = ctx->spell_flags_hi;
                npc->shop_type_mask = ctx->shop_type_mask;
                npc->skill_smith = ctx->skill_smith;
                npc->skill_identify = ctx->skill_identify;
                npc->skill_perception = ctx->skill_perception;
                memcpy(npc->resists, ctx->resists, sizeof(npc->resists));
                npc->skill_melee = ctx->skill_melee;
                npc->skill_armor = ctx->skill_armor;
                npc->skill_defense = ctx->skill_defense;
                npc->npc_dex = ctx->dex;
                npc->npc_intel = ctx->intel;
                npc->npc_spd = ctx->cha;
                npc->weapon_accuracy = weapon ? weapon->accuracy : 0;
                npc->attack_dmg_type = npc_attack_damage_type(ctx->id,
                                                              weapon ? weapon->magic_type : 0);
                memcpy(npc->shop_items, ctx->shop_items, sizeof(npc->shop_items));
                npc->shop_item_count = ctx->shop_item_count;
                npc->level = ctx->level;
                npc->ai_flags = ctx->ai_flags;
                npc->max_hp = clamp_coord(20 + (int64_t)ctx->con * 4 + (int64_t)level * 8,
                                          20, INT32_MAX);
                npc->hp = npc->max_hp;
                npc->attack_min = clamp_coord(weapon ? weapon->hit_min : 2 + ctx->str / 4,
                                              1, INT32_MAX);
                npc->attack_max = clamp_coord(weapon ? weapon->hit_max : 5 + ctx->str / 3,
                                              1, INT32_MAX);
                npc->armor = armour ? armour->quality : ctx->dex / 4;
                npc->alignment = ctx->alignment;
                npc->exp_gain = ctx->exp_gain;
                npc->min_money = ctx->min_money;
                npc->max_money = ctx->max_money;
                npc->vis_range = ctx->vis_range > 0 ? ctx->vis_range : 320;
                npc->vis_angle = ctx->vis_angle > 0 ? ctx->vis_angle : 180;
                npc->hear_range = ctx->hear_range > 0 ? ctx->hear_range : 320;
                npc->vis_speed_pct = ctx->vis_speed_pct ? ctx->vis_speed_pct : 100u;
                npc->arch_type = (uint8_t)ctx->arch_type;
                npc->cowardice = (uint8_t)ctx->cowardice;
                npc->hostile = (ctx->ai_flags & 0x02u) != 0u ||
                               ((ctx->ai_flags & 0x40u) != 0u && ctx->alignment <= 0);
                if (npc->chr_index < 0 && ctx->layer[0]) {
                    if (!matched) {
                        index = load_chr(ctx->w, ctx->layer);
                        matched = true;
                    }
                    npc->chr_index = index;
                }
            }
        }
        *ctx = (struct npc_xml){ .w = ctx->w, .target_id = ctx->target_id,
                                 .target_index = ctx->target_index,
                                 .failed = ctx->failed,
                                 .active = tok->kind == INQ_XML_TOK_OPEN,
                                 .level = 1, .vis_speed_pct = 100u };
    } else if (tag_is(tok, "items")) {
        ctx->in_items = tok->kind == INQ_XML_TOK_OPEN;
        ctx->in_item = false;
        ctx->field = NPC_NO_FIELD;
    } else if (ctx->in_items && tag_is(tok, "item")) {
        ctx->in_item = tok->kind == INQ_XML_TOK_OPEN;
        ctx->field = NPC_NO_FIELD;
    } else if (tag_is(tok, "CharAttribs")) {
        ctx->in_char_attribs = tok->kind == INQ_XML_TOK_OPEN;
        ctx->field = NPC_NO_FIELD;
    } else if (tag_is(tok, "DefaultWeapon")) {
        ctx->in_default_weapon = tok->kind == INQ_XML_TOK_OPEN;
        ctx->field = NPC_NO_FIELD;
    } else if (tag_is(tok, "DefaultArmour")) {
        ctx->in_default_armour = tok->kind == INQ_XML_TOK_OPEN;
        ctx->field = NPC_NO_FIELD;
    } else if (tag_is(tok, "sounds")) {
        ctx->in_sounds = tok->kind == INQ_XML_TOK_OPEN;
        ctx->field = NPC_NO_FIELD;
    } else {
        ctx->field = NPC_NO_FIELD;
        if (!ctx->active || tok->kind != INQ_XML_TOK_OPEN)
            return true;
        if (ctx->in_items) {
            if (ctx->in_item && tag_is(tok, "name"))
                ctx->field = NPC_SHOP_ITEM_NAME;
        } else if (ctx->in_sounds) {
            if (tag_is(tok, "hit"))
                ctx->field = NPC_SFX_HIT;
            else if (tag_is(tok, "death"))
                ctx->field = NPC_SFX_DEATH;
            else if (tag_is(tok, "CallHelp"))
                ctx->field = NPC_SFX_CALL_HELP;
            else if (tag_is(tok, "EnemySeen"))
                ctx->field = NPC_SFX_ENEMY_SEEN;
            if (ctx->field != NPC_NO_FIELD) {
                ctx->raw_sfx_len = 0u;
                ctx->raw_sfx_overflow = false;
                ctx->raw_sfx_comment = false;
            }
        } else if (ctx->in_default_weapon || ctx->in_default_armour) {
            if (tag_is(tok, "name"))
                ctx->field = ctx->in_default_weapon ? NPC_WEAPON : NPC_ARMOUR;
        } else if (tag_is(tok, "atts"))
            ctx->field = NPC_ATTS;
        else if (tag_is(tok, "imunities"))
            ctx->field = NPC_IMUNITIES;
        else if (tag_is(tok, "Alignment"))
            ctx->field = NPC_ALIGNMENT;
        else if (tag_is(tok, "ExperienceGain"))
            ctx->field = NPC_EXPERIENCE;
        else if (tag_is(tok, "VisRange"))
            ctx->field = NPC_VIS_RANGE;
        else if (tag_is(tok, "VisAngle"))
            ctx->field = NPC_VIS_ANGLE;
        else if (tag_is(tok, "HearRange"))
            ctx->field = NPC_HEAR_RANGE;
        else if (tag_is(tok, "ArchType"))
            ctx->field = NPC_ARCH_TYPE;
        else if (tag_is(tok, "Cowardice"))
            ctx->field = NPC_COWARDICE;
        else if (tag_is(tok, "VisSpeed"))
            ctx->field = NPC_VIS_SPEED;
        else if (tag_is(tok, "SpellsFlags"))
            ctx->field = NPC_SPELLS_FLAGS;
        else if (tag_is(tok, "MinMoney"))
            ctx->field = NPC_MIN_MONEY;
        else if (tag_is(tok, "MaxMoney"))
            ctx->field = NPC_MAX_MONEY;
        else if (tag_is(tok, "dialogue"))
            ctx->field = NPC_DIALOGUE;
        else if (ctx->in_char_attribs) {
            if (tag_is(tok, "name"))
                ctx->field = NPC_NAME;
            else if (tag_is(tok, "dialogue"))
                ctx->field = NPC_DIALOGUE;
            else if (tag_is(tok, "level"))
                ctx->field = NPC_LEVEL;
            else if (tag_is(tok, "AIFlags"))
                ctx->field = NPC_AIFLAGS;
            else if (tag_is(tok, "Abilities"))
                ctx->field = NPC_ABILITIES;
        } else if (ctx->depth == 1u && tag_is(tok, "ShopItems")) {
            ctx->field = NPC_SHOP_ITEMS;
        } else if (tag_is(tok, "MainLayer"))
            ctx->field = NPC_LAYER;
        if (ctx->field == NPC_SHOP_ITEMS || ctx->field == NPC_ABILITIES ||
            ctx->field == NPC_SPELLS_FLAGS || ctx->field == NPC_SHOP_ITEM_NAME) {
            ctx->pending_shop_type_mask = 0u;
            ctx->pending_spell_flags_lo = 0u;
            ctx->pending_spell_flags_hi = 0u;
            ctx->pending_skill_smith = 0u;
            ctx->pending_skill_identify = 0u;
            ctx->pending_skill_perception = 0u;
            ctx->pending_skill_melee = 0u;
            ctx->pending_skill_armor = 0u;
            ctx->pending_skill_defense = 0u;
            ctx->raw_shop_len = 0u;
            ctx->raw_shop_overflow = false;
            ctx->shop_num_idx = 0u;
            ctx->shop_num_val = 0u;
            ctx->shop_num_active = false;
            ctx->shop_num_digits = false;
            ctx->shop_num_neg = false;
            ctx->shop_num_bad = false;
        }
    }
    return true;
}

struct desc_xml {
    struct inq_world *w;
    const char *entry_tag;
    const char *target_id;
    size_t target_index;
    bool is_npc, active;
    enum { DESC_NONE, DESC_NAME, DESC_VIS } field;
    char id[64], vis[64];
};

static bool scan_desc(const struct inq_xml_tok *tok, void *user)
{
    struct desc_xml *ctx = user;
    if (tok->kind == INQ_XML_TOK_TEXT) {
        if (ctx->active && ctx->field != DESC_NONE) {
            const char *text = tok->text;
            size_t len = tok->text_len;
            trim_slice(&text, &len);
            if (ctx->field == DESC_NAME)
                copy_slice(ctx->id, sizeof(ctx->id), text, len);
            else
                copy_slice(ctx->vis, sizeof(ctx->vis), text, len);
        }
    } else if (tag_is(tok, ctx->entry_tag)) {
        if (tok->kind == INQ_XML_TOK_CLOSE && ctx->active && ctx->id[0] && ctx->vis[0] &&
            (!ctx->target_id || eq_ascii_ci(ctx->id, ctx->target_id))) {
            size_t count = ctx->is_npc ? ctx->w->npc_count : ctx->w->ground_item_count;
            size_t start = ctx->target_index == SIZE_MAX ? 0u : ctx->target_index;
            size_t end = ctx->target_index == SIZE_MAX
                ? count
                : (ctx->target_index < count ? ctx->target_index + 1u : count);
            for (size_t i = start; i < end; ++i) {
                const char *id = ctx->is_npc ? ctx->w->npcs[i].id : ctx->w->ground_items[i].item_id;
                char *vis = ctx->is_npc ? ctx->w->npcs[i].vis_name : ctx->w->ground_items[i].vis_name;
                if (slice_equal(ctx->id, strlen(ctx->id), id))
                    memcpy(vis, ctx->vis, sizeof(ctx->vis));
            }
        }
        ctx->active = tok->kind == INQ_XML_TOK_OPEN;
        ctx->id[0] = ctx->vis[0] = '\0';
        ctx->field = DESC_NONE;
    } else {
        ctx->field = DESC_NONE;
        if (ctx->active && tok->kind == INQ_XML_TOK_OPEN) {
            if (tag_is(tok, "name"))
                ctx->field = DESC_NAME;
            else if (tag_is(tok, "visname"))
                ctx->field = DESC_VIS;
        }
    }
    return true;
}

static void load_desc(struct inq_world *w, const char *path, const char *entry_tag,
                      bool is_npc, const char *target_id, size_t target_index)
{
    size_t len;
    char *xml = load_xml(w, path, &len);
    if (xml) {
        struct desc_xml ctx = {
            .w = w, .entry_tag = entry_tag, .is_npc = is_npc, .target_id = target_id,
            .target_index = target_index
        };
        inq_textxml_scan(xml, len, scan_desc, &ctx);
        free(xml);
    }
}

static bool load_npc_types(struct inq_world *w, const char *target_id, size_t target_index)
{
    bool failed = false;
    size_t len;
    char *xml = load_xml(w, "data/main.cht", &len);
    if (xml) {
        struct npc_xml ctx = {
            .w = w, .target_id = target_id, .target_index = target_index, .failed = &failed,
            .vis_speed_pct = 100u
        };
        inq_textxml_scan(xml, len, scan_npc, &ctx);
        free(xml);
    }
    return !failed;
}


struct player_items_xml {
    struct inq_world *w;
    const char *target;
    bool character, attribs, items, item, name, flags, matched, bag_item, failed;
    char item_id[64];
    uint32_t item_flags;
    bool has_item_flags;
    char text[64];
    size_t text_len;
};

static bool scan_player_items(const struct inq_xml_tok *tok, void *user)
{
    struct player_items_xml *ctx = user;
    if (tok->kind == INQ_XML_TOK_TEXT) {
        if (ctx->name || ctx->flags) {
            const char *text = tok->text;
            size_t len = tok->text_len;
            if (ctx->text_len == 0u) {
                while (len > 0u && (*text == ' ' || *text == '\t' ||
                                    *text == '\r' || *text == '\n')) {
                    ++text;
                    --len;
                }
            }
            size_t fits = sizeof(ctx->text) - 1u - ctx->text_len;
            if (len > fits) {
                for (size_t i = fits; i < len; ++i) {
                    if (text[i] != ' ' && text[i] != '\t' &&
                        text[i] != '\r' && text[i] != '\n') {
                        ctx->failed = true;
                        return false;
                    }
                }
                len = fits;
            }
            if (len > 0u) {
                memcpy(ctx->text + ctx->text_len, text, len);
                ctx->text_len += len;
                ctx->text[ctx->text_len] = '\0';
            }
        }
        return true;
    }
    bool open = tok->kind == INQ_XML_TOK_OPEN;
    if (tag_is(tok, "CharType")) {
        ctx->character = open;
        ctx->matched = false;
    } else if (ctx->character && tag_is(tok, "CharAttribs")) {
        ctx->attribs = open;
    } else if (ctx->character && tag_is(tok, "items")) {
        ctx->items = open;
    } else if (ctx->items && tag_is(tok, "item")) {
        if (open) {
            ctx->item = true;
            ctx->bag_item = attr_is(tok, "cht_flags", "0");
            ctx->item_id[0] = '\0';
            ctx->item_flags = 0u;
            ctx->has_item_flags = false;
        } else {
            if (ctx->matched && !ctx->bag_item && ctx->has_item_flags && ctx->item_id[0]) {
                uint8_t tier = (uint8_t)((ctx->item_flags & 7u) + 1u);
                if (tier > 6u)
                    tier = 6u;
                for (size_t slot = 0u; slot < INQ_EQUIP_COUNT; ++slot) {
                    if (!ctx->w->equip_icon_id[slot][0] &&
                        eq_ascii_ci(ctx->w->equip[slot], ctx->item_id)) {
                        ctx->w->equip_icon_tier[slot] = tier;
                        memcpy(ctx->w->equip_icon_id[slot], ctx->w->equip[slot],
                               sizeof(ctx->w->equip_icon_id[slot]));
                        break;
                    }
                }
            }
            ctx->item = false;
        }
    } else if (tag_is(tok, "name") && (ctx->attribs || ctx->item)) {
        if (open) {
            ctx->name = true;
            ctx->text_len = 0u;
            ctx->text[0] = '\0';
        } else if (ctx->name) {
            const char *text = ctx->text;
            size_t len = ctx->text_len;
            trim_slice(&text, &len);
            if (ctx->attribs) {
                ctx->matched = slice_equal(text, len, ctx->target);
            } else if (ctx->matched && ctx->bag_item && len > 0u && len < sizeof ctx->text) {
                char id[64];
                copy_slice(id, sizeof id, text, len);
                if (!inq_world_add_inventory(ctx->w, id, id, 1u)) {
                    ctx->failed = true;
                    return false;
                }
            } else if (ctx->matched && ctx->item && !ctx->bag_item) {
                copy_slice(ctx->item_id, sizeof ctx->item_id, text, len);
            }
            ctx->name = false;
        }
    } else if (ctx->matched && !ctx->bag_item && ctx->item && tag_is(tok, "item_flags")) {
        if (open) {
            ctx->flags = true;
            ctx->text_len = 0u;
            ctx->text[0] = '\0';
        } else if (ctx->flags) {
            char *end;
            unsigned long value = strtoul(ctx->text, &end, 10);
            if (end != ctx->text) {
                ctx->item_flags = (uint32_t)value;
                ctx->has_item_flags = true;
            }
            ctx->flags = false;
        }
    }
    return true;
}

static bool init_player_items(struct inq_world *w)
{
    static const char *const names[INQ_CLASS_COUNT] = {
        [INQ_CLASS_PALADIN] = "player_paladin",
        [INQ_CLASS_PRIEST] = "player_knez",
        [INQ_CLASS_THIEF] = "player_zlodej"
    };
    size_t len;
    char *xml = load_xml(w, "data/main.cht", &len);
    if (!xml)
        return true;
    memset(w->equip_icon_tier, 0, sizeof(w->equip_icon_tier));
    memset(w->equip_icon_id, 0, sizeof(w->equip_icon_id));
    struct player_items_xml ctx = { .w = w, .target = names[w->player_class] };
    enum inq_fmt_err err = inq_textxml_scan(xml, len, scan_player_items, &ctx);
    free(xml);
    return err == INQ_FMT_OK && !ctx.failed;
}

void inq_world_remove_npc_at(struct inq_world *w, size_t idx)
{
    if (!w || idx >= w->npc_count)
        return;
    --w->npc_count;
    memmove(&w->npcs[idx], &w->npcs[idx + 1u], (w->npc_count - idx) * sizeof(w->npcs[0]));
    int32_t index = (int32_t)idx;
    if (w->active_npc_index == index)
        w->active_npc_index = -1;
    else if (w->active_npc_index > index)
        --w->active_npc_index;
    if (w->trade_npc_index == index)
        inq_world_trade_close(w);
    else if (w->trade_npc_index > index)
        --w->trade_npc_index;
    if (w->pending_kind == INQ_INTERACT_NPC) {
        if (w->pending_index == index) {
            w->pending_kind = INQ_INTERACT_NONE;
            w->pending_index = -1;
        } else if (w->pending_index > index) {
            --w->pending_index;
        }
    }
    if (w->has_party_target) {
        if (w->party_target_npc == index) {
            w->has_party_target = false;
            w->party_target_npc = -1;
        } else if (w->party_target_npc > index) {
            --w->party_target_npc;
        }
    }
}

static void remove_live_npc_at(struct inq_world *w, size_t idx)
{
    inq_world_remove_npc_at(w, idx);
}

static void set_script_npc_position(const struct inq_world *w, struct inq_world_npc *npc,
                                    int32_t x, int32_t y)
{
    snap_spawn_walkable(w, &x, &y);
    npc->x = x;
    npc->y = y;
    npc->x_q16 = (int64_t)x * WORLD_Q16;
    npc->y_q16 = (int64_t)y * WORLD_Q16;
    npc->moving = false;
    npc->wp_index = 0u;
    npc->wait_ticks = 0u;
    npc->state_ticks = 0u;
    if (!npc->dead)
        npc->combat_state = INQ_NPC_IDLE;
}

static void init_synthetic_npc(struct inq_world *w, struct inq_world_npc *npc,
                               const char *npc_id, int32_t x, int32_t y, size_t map_index)
{
    *npc = (struct inq_world_npc){
        .dir = 6u, .chr_index = -1, .map_index = map_index, .is_synthetic = true,
        .level = 1, .max_hp = 40, .hp = 40, .attack_min = 3, .attack_max = 6,
        .vis_range = 320, .vis_speed_pct = 100u, .combat_state = INQ_NPC_IDLE,
        .nav_poly = SIZE_MAX
    };
    set_script_npc_position(w, npc, x, y);
    copy_slice(npc->id, sizeof(npc->id), npc_id, strlen(npc_id));
    copy_slice(npc->vis_name, sizeof(npc->vis_name), npc_id, strlen(npc_id));
}

static struct inq_world_npc *spawn_script_npc(struct inq_world *w, const char *npc_id,
                                             int32_t x, int32_t y, bool force_friendly)
{
    if (!w || !npc_id || !npc_id[0] || strlen(npc_id) >= sizeof(w->npcs[0].id) ||
        w->npc_count >= INQ_WORLD_MAX_NPCS)
        return NULL;
    struct inq_world_npc *npc = &w->npcs[w->npc_count++];
    init_synthetic_npc(w, npc, npc_id, x, y, SIZE_MAX);
    if (w->vfs && !load_npc_types(w, npc_id, w->npc_count - 1u)) {
        --w->npc_count;
        return NULL;
    }
    if (w->vfs)
        load_desc(w, "local/chtdesc.txt", "chtype", true, npc_id, w->npc_count - 1u);
    if (force_friendly)
        npc->hostile = false;
    return npc;
}

static bool has_script_var(const struct inq_world *w, const char *scope, const char *name);
static bool npc_matches_script_id(const struct inq_world_npc *npc, const char *id);
static bool resolve_npc_alias_key(const struct inq_world *w, const char *prefix,
                                  const char *npc_id, char out_lower[48]);
static int32_t npc_party_status(const struct inq_world *w, const struct inq_world_npc *npc);

static int32_t script_npc_var(const struct inq_world *w, const char *scope,
                              const struct inq_world_npc *npc)
{
    char id_lower[48], dlg_lower[48];
    if (lower_copy_token(npc->id, id_lower, sizeof(id_lower)) &&
        has_script_var(w, scope, id_lower))
        return get_script_var(w, scope, id_lower);
    if (npc->dialogue[0] && lower_copy_token(npc->dialogue, dlg_lower, sizeof(dlg_lower)) &&
        has_script_var(w, scope, dlg_lower))
        return get_script_var(w, scope, dlg_lower);
    return 0;
}

static bool apply_script_npc_positions(struct inq_world *w, const char *nh_scope,
                                       const char *nx_scope, const char *ny_scope)
{
    for (size_t i = 0u; i < w->npc_count;) {
        struct inq_world_npc *npc = &w->npcs[i];
        int32_t nh = nh_scope ? script_npc_var(w, nh_scope, npc) : 0;
        int32_t custody = script_npc_var(w, "$custody", npc);
        if (nh == 1 || custody != 0) {
            remove_live_npc_at(w, i);
            continue;
        }
        int32_t nx = nx_scope ? script_npc_var(w, nx_scope, npc) : 0;
        int32_t ny = ny_scope ? script_npc_var(w, ny_scope, npc) : 0;
        if (nx > 0 && ny > 0)
            set_script_npc_position(w, npc, nx - 1, ny - 1);
        ++i;
    }

    if (!nx_scope || !ny_scope || !nh_scope)
        return true;
    for (size_t i = 0u; i < w->script_flag_count && w->npc_count < INQ_WORLD_MAX_NPCS; ++i) {
        const struct inq_world_script_var *var = &w->script_flags[i];
        if (var->value <= 0 || strcmp(var->scope, nx_scope) != 0 || !var->name[0] ||
            strlen(var->name) >= sizeof(w->npcs[0].id) ||
            get_script_var(w, "$custody", var->name) != 0 ||
            get_script_var(w, nh_scope, var->name) == 1)
            continue;
        int32_t ny = get_script_var(w, ny_scope, var->name);
        if (ny <= 0)
            continue;
        size_t j = 0u;
        while (j < w->npc_count && !npc_matches_script_id(&w->npcs[j], var->name))
            ++j;
        if (j == w->npc_count) {
            struct inq_world_npc *npc = &w->npcs[w->npc_count++];
            init_synthetic_npc(w, npc, var->name, var->value - 1, ny - 1, SIZE_MAX);
            if (w->vfs && !load_npc_types(w, npc->id, w->npc_count - 1u)) {
                --w->npc_count;
                return false;
            }
        }
    }
    return true;
}

static bool script_npc_is_friendly(const struct inq_world *w, const char *lf_scope,
                                   const char *id)
{
    char id_lower[48];
    return lower_copy_token(id, id_lower, sizeof(id_lower)) &&
           (get_script_var(w, "$grp_f", id_lower) != 0 ||
            (lf_scope && get_script_var(w, lf_scope, id_lower) != 0));
}

static size_t next_synthetic_map_index(const struct inq_world *w, size_t base)
{
    size_t limit = base == INQ_WORLD_COMPANION_MAP_INDEX_BASE ? (INQ_WORLD_SUMMON_MAP_INDEX_BASE - base) : 256u;
    for (size_t offset = 0u; offset < limit; ++offset) {
        size_t cand = base + offset;
        if (cand >= INQ_FMT_MAP_MAX_RECORDS)
            break;
        if (cand < w->level_map.npc_count)
            continue;
        bool used = false;
        for (size_t i = 0u; i < w->npc_count; ++i) {
            if (w->npcs[i].map_index == cand) {
                used = true;
                break;
            }
        }
        if (!used && !inq_world_combat_npc_is_dead_delta(w, cand))
            return cand;
    }
    return SIZE_MAX;
}

static void companion_spawn_pos(const struct inq_world *w, size_t ord,
                                int32_t *out_x, int32_t *out_y)
{
    static const int32_t offs[8][2] = {
        { 32, 0 }, { -32, 0 }, { 0, 32 }, { 0, -32 },
        { 24, 24 }, { -24, 24 }, { 24, -24 }, { -24, -24 }
    };
    *out_x = clamp_coord((int64_t)w->player_x + offs[ord & 7u][0], INT32_MIN, INT32_MAX);
    *out_y = clamp_coord((int64_t)w->player_y + offs[ord & 7u][1], INT32_MIN, INT32_MAX);
}

static bool load_npcs(struct inq_world *w, bool spawn_party)
{
    w->npc_count = w->level_map.npc_count;
    if (w->npc_count > INQ_WORLD_MAX_NPCS)
        w->npc_count = INQ_WORLD_MAX_NPCS;
    for (size_t i = 0; i < w->npc_count; ++i) {
        const struct inq_map_npc *src = &w->level_map.npcs[i];
        struct inq_world_npc *npc = &w->npcs[i];
        *npc = (struct inq_world_npc){
            .x = src->x, .y = src->y, .dir = 6u, .chr_index = -1,
            .home_x = src->x, .home_y = src->y,
            .x_q16 = (int64_t)src->x * WORLD_Q16, .y_q16 = (int64_t)src->y * WORLD_Q16,
            .map_index = i, .level = 1, .max_hp = 40, .hp = 40,
            .attack_min = 3, .attack_max = 6, .vis_range = 320, .combat_state = INQ_NPC_IDLE,
            .nav_poly = SIZE_MAX
        };
        copy_slice(npc->id, sizeof(npc->id), src->id, strlen(src->id));
        copy_slice(npc->vis_name, sizeof(npc->vis_name), src->id, strlen(src->id));
        if (src->waypoint_count > 0u) {
            const struct inq_map_point *wp = &src->waypoints[0];
            if (src->waypoint_count == 1u && wp->y == 0 && wp->x >= 0 && wp->x < 8)
                npc->dir = (uint8_t)wp->x;
            else
                npc->dir = chr_dir_from_delta((int64_t)wp->x - src->x, (int64_t)wp->y - src->y);
        }
    }

    if (w->npc_count > 0u && !load_npc_types(w, NULL, SIZE_MAX))
        return false;

    char nh_scope[48], nx_scope[48], ny_scope[48], lf_scope[48];
    bool has_level_scopes = false;
    if (w->script_flag_count > 0u) {
        int nh_len = snprintf(nh_scope, sizeof(nh_scope), "$nh:%s", w->level_name);
        int nx_len = snprintf(nx_scope, sizeof(nx_scope), "$nx:%s", w->level_name);
        int ny_len = snprintf(ny_scope, sizeof(ny_scope), "$ny:%s", w->level_name);
        int lf_len = snprintf(lf_scope, sizeof(lf_scope), "$lf:%s", w->level_name);
        has_level_scopes = nh_len >= 0 && (size_t)nh_len < sizeof(nh_scope) &&
                           nx_len >= 0 && (size_t)nx_len < sizeof(nx_scope) &&
                           ny_len >= 0 && (size_t)ny_len < sizeof(ny_scope) &&
                           lf_len >= 0 && (size_t)lf_len < sizeof(lf_scope);
        if (!apply_script_npc_positions(w, has_level_scopes ? nh_scope : NULL,
                                        has_level_scopes ? nx_scope : NULL,
                                        has_level_scopes ? ny_scope : NULL))
            return false;
    }

    if (w->npc_count > 0u) {
        for (size_t i = 0; i < w->npc_count; ++i) {
            struct inq_world_npc *npc = &w->npcs[i];
            if (npc->map_index != SIZE_MAX &&
                inq_world_combat_npc_is_dead_delta(w, npc->map_index)) {
                npc->dead = true;
                npc->hp = 0;
                npc->combat_state = INQ_NPC_DEAD;
                npc->moving = false;
            }
        }
        load_desc(w, "local/chtdesc.txt", "chtype", true, NULL, SIZE_MAX);
    }

    if (w->script_flag_count > 0u) {
        for (size_t i = 0u; i < w->npc_count; ++i) {
            struct inq_world_npc *npc = &w->npcs[i];
            if (has_level_scopes && script_npc_var(w, nh_scope, npc) == 2) {
                npc->dead = true;
                npc->hp = 0;
                npc->combat_state = INQ_NPC_DEAD;
                npc->moving = false;
            }
            if (spawn_party && !npc->dead && npc_party_status(w, npc) == 2 &&
                inq_world_combat_record_death_delta(w, npc->map_index)) {
                npc->dead = true;
                npc->hp = 0;
                npc->combat_state = INQ_NPC_DEAD;
                npc->moving = false;
            }
            if (spawn_party && npc->dead && npc_party_status(w, npc) == 1 &&
                !(has_level_scopes && script_npc_var(w, nh_scope, npc) == 2)) {
                (void)inq_world_combat_clear_death_delta(w, npc->map_index);
                npc->dead = false;
                npc->hp = npc->max_hp > 0 ? npc->max_hp : 1;
                npc->combat_state = INQ_NPC_IDLE;
            }
            const char *local_scope = has_level_scopes ? lf_scope : NULL;
            if (script_npc_is_friendly(w, local_scope, npc->id) ||
                script_npc_is_friendly(w, local_scope, npc->dialogue) ||
                (!npc->dead && npc_party_status(w, npc) == 1))
                npc->hostile = false;
        }
        if (spawn_party) {
            char lvl_lower[sizeof(w->level_name)];
            memcpy(lvl_lower, w->level_name, sizeof(lvl_lower));
            lower_string(lvl_lower);
            char pdd_scope[48], pdx_scope[48], pdy_scope[48];
            bool has_pdd_scopes = format_level_scope(pdd_scope, "$pdd:", lvl_lower) &&
                                  format_level_scope(pdx_scope, "$pdx:", lvl_lower) &&
                                  format_level_scope(pdy_scope, "$pdy:", lvl_lower);
            size_t spawn_ord = 0u;
            for (size_t i = 0u; i < w->script_flag_count; ++i) {
                const struct inq_world_script_var *var = &w->script_flags[i];
                if (strcmp(var->scope, "$party") != 0 || var->value != 1 || !var->name[0] ||
                    strlen(var->name) >= sizeof(w->npcs[0].id) ||
                    get_script_var(w, "$custody", var->name) != 0)
                    continue;
                if (has_pdd_scopes && get_script_var(w, pdd_scope, var->name) != 0 &&
                    has_script_var(w, pdd_scope, var->name))
                    set_script_var(w, pdd_scope, var->name, 0);
                size_t j = 0u;
                while (j < w->npc_count && !npc_matches_script_id(&w->npcs[j], var->name))
                    ++j;
                if (j < w->npc_count || w->npc_count >= INQ_WORLD_MAX_NPCS)
                    continue;
                size_t mi = next_synthetic_map_index(w, INQ_WORLD_COMPANION_MAP_INDEX_BASE);
                if (mi == SIZE_MAX)
                    continue;
                int32_t sx, sy;
                companion_spawn_pos(w, spawn_ord++, &sx, &sy);
                struct inq_world_npc *npc = &w->npcs[w->npc_count++];
                init_synthetic_npc(w, npc, var->name, sx, sy, mi);
                if (w->vfs) {
                    if (!load_npc_types(w, npc->id, w->npc_count - 1u)) {
                        --w->npc_count;
                        return false;
                    }
                    load_desc(w, "local/chtdesc.txt", "chtype", true, npc->id, w->npc_count - 1u);
                }
                npc->hostile = false;
            }
            if (has_pdd_scopes) {
                for (size_t i = 0u; i < w->script_flag_count; ++i) {
                    const struct inq_world_script_var *var = &w->script_flags[i];
                    if (strcmp(var->scope, pdd_scope) != 0 || var->value != 1 ||
                        !var->name[0] || strlen(var->name) >= sizeof(w->npcs[0].id) ||
                        get_script_var(w, "$party", var->name) != 2 ||
                        get_script_var(w, "$custody", var->name) != 0)
                        continue;
                    size_t j = 0u;
                    while (j < w->npc_count && !npc_matches_script_id(&w->npcs[j], var->name))
                        ++j;
                    if (j < w->npc_count || w->npc_count >= INQ_WORLD_MAX_NPCS)
                        continue;
                    size_t mi = next_synthetic_map_index(w, INQ_WORLD_COMPANION_MAP_INDEX_BASE);
                    if (mi == SIZE_MAX)
                        continue;
                    int32_t cx = get_script_var(w, pdx_scope, var->name);
                    int32_t cy = get_script_var(w, pdy_scope, var->name);
                    struct inq_world_npc *npc = &w->npcs[w->npc_count++];
                    init_synthetic_npc(w, npc, var->name, cx, cy, mi);
                    if (w->vfs) {
                        if (!load_npc_types(w, npc->id, w->npc_count - 1u)) {
                            --w->npc_count;
                            return false;
                        }
                        load_desc(w, "local/chtdesc.txt", "chtype", true, npc->id,
                                  w->npc_count - 1u);
                    }
                    if (!inq_world_combat_record_death_delta(w, mi)) {
                        --w->npc_count;
                        return false;
                    }
                    npc->dead = true;
                    npc->hp = 0;
                    npc->combat_state = INQ_NPC_DEAD;
                    npc->moving = false;
                    npc->hostile = false;
                }
            }
        }
    }
    return true;
}

static size_t find_level_delta(const struct inq_world *w, const char *level_lower,
                               uint8_t kind, size_t map_index)
{
    size_t len = strlen(level_lower);
    for (size_t i = 0; i < w->level_delta_count; ++i) {
        const struct inq_world_level_delta *delta = &w->level_deltas[i];
        if (delta->kind == kind && delta->map_index == map_index &&
            slice_equal(level_lower, len, delta->level_name))
            return i;
    }
    return w->level_delta_count;
}

static bool ensure_level_delta_slot(struct inq_world *w, uint8_t kind, size_t map_index)
{
    if (w->level_delta_count == w->level_delta_cap) {
        if (find_level_delta(w, w->level_name, kind, map_index) < w->level_delta_count)
            return true;
        size_t max_cap = SIZE_MAX / sizeof(*w->level_deltas);
        if (w->level_delta_cap > max_cap / 2u)
            return false;
        size_t cap = w->level_delta_cap ? w->level_delta_cap * 2u : 64u;
        if (cap > max_cap)
            return false;
        struct inq_world_level_delta *deltas = realloc(w->level_deltas, cap * sizeof(*deltas));
        if (!deltas)
            return false;
        w->level_deltas = deltas;
        w->level_delta_cap = cap;
    }
    return true;
}

static bool record_level_delta(struct inq_world *w, uint8_t kind, size_t map_index,
                               uint8_t val)
{
    if (!ensure_level_delta_slot(w, kind, map_index))
        return false;
    size_t i = find_level_delta(w, w->level_name, kind, map_index);
    struct inq_world_level_delta *delta = &w->level_deltas[i];
    if (i == w->level_delta_count) {
        copy_slice(delta->level_name, sizeof(delta->level_name),
                   w->level_name, strlen(w->level_name));
        delta->kind = kind;
        delta->map_index = map_index;
        ++w->level_delta_count;
    }
    delta->val = val;
    return true;
}

static bool lookup_level_delta_for_level(const struct inq_world *w, const char *level_lower,
                                         uint8_t kind, size_t map_index, uint8_t *out_val)
{
    size_t i = find_level_delta(w, level_lower, kind, map_index);
    if (i == w->level_delta_count)
        return false;
    *out_val = w->level_deltas[i].val;
    return true;
}

enum {
    INQ_DOOR_DELTA_OPEN = 0x01u,
    INQ_DOOR_DELTA_UNLOCKED = 0x02u,
    INQ_DOOR_DELTA_TRAP_CLEARED = 0x04u,
    INQ_CONT_DELTA_LOOTED = 0x01u,
    INQ_CONT_DELTA_UNLOCKED = 0x02u,
    INQ_CONT_DELTA_TRAP_CLEARED = 0x04u,
    INQ_CONT_DELTA_MATERIALIZED = 0x08u,
    INQ_CONT_DELTA_OPEN = 0x10u
};

static uint8_t parse_muc_device_code(const char *tok);

static enum inq_world_obj_kind classify_map_object(const struct inq_map_object *o)
{
    bool travel = (o->f0 & 0x18u) == 0x18u;
    if (travel && (slice_equal(o->name, strlen(o->name), "do mapy") ||
                   slice_equal(o->extra, strlen(o->extra), "map")))
        return INQ_OBJ_WORLDMAP;
    if (travel && o->extra[0])
        return INQ_OBJ_PORTAL;
    if (o->pos.x >= 0) {
        if (((o->f0 & 0x1cu) == 0x1cu && !o->extra[0]) || (o->f0 & 0x3fu) == 0x14u)
            return INQ_OBJ_HAZARD;
        if (strstr_ci(o->anim_open, "door") || strstr_ci(o->anim_open, "gate") ||
            strstr_ci(o->anim_open, "cell"))
            return INQ_OBJ_DOOR;
        if (o->f0 == 4u || o->f0 == 36u || o->f0 == 0x40000004u)
            return INQ_OBJ_CONTAINER;
        if ((o->f0 & 0x3fu) == 0u) {
            if (strstr_ci(o->anim_open, "mining_car"))
                return INQ_OBJ_SCRIPT;
            if (strstr_ci(o->anim_open, "bars") ||
                strstr_ci(o->anim_open, "secretboulder") ||
                strstr_ci(o->anim_open, "web") ||
                (o->anim_open[0] == '\0' && strncmp(o->name, "Dvere", 5u) == 0))
                return INQ_OBJ_DOOR;
        }
        if ((o->f0 & 0x10u) != 0u)
            return INQ_OBJ_SCRIPT;
        if ((o->f0 & 0x28u) == 0x28u && o->extra[0])
            return INQ_OBJ_DIALOGUE;
    }
    return INQ_OBJ_OTHER;
}

static void decode_object_lock(struct inq_world_object *obj, uint32_t f4)
{
    obj->lock_f4 = f4;
    obj->locked = false;
    obj->key_id = 0u;
    obj->lock_difficulty = 0u;
    obj->script_locked = false;
    if (f4 == 0u)
        return;

    obj->locked = true;
    if (f4 == 1u || f4 == 0x4000u) {
        obj->script_locked = true;
    } else if ((f4 & 0xffffu) == 666u) {
        uint32_t hi = f4 >> 16;
        obj->lock_difficulty = (uint8_t)(hi > 100u ? 100u : (hi > 0u ? hi : 1u));
    } else if (f4 >= 2u && f4 <= 999u) {
        obj->key_id = (uint16_t)f4;
    } else {
        obj->script_locked = true;
    }
}

static void hydrate_object_trap(struct inq_world_object *obj, const struct inq_map *map,
                                int32_t tail_i2)
{
    obj->trap_id = tail_i2;
    obj->trapped = (tail_i2 >= 0);
    obj->trap_difficulty = 0u;
    obj->trap_damage = 0;
    obj->trap_kind = 0u;
    obj->trap_alarm = false;
    if (tail_i2 < 0)
        return;

    obj->trap_difficulty = 10u;
    obj->trap_damage = 25;
    for (size_t i = 0; i < map->trap_count; ++i) {
        const struct inq_map_trap *t = &map->traps[i];
        if (t->flags != (uint32_t)tail_i2)
            continue;
        uint32_t f8 = (uint32_t)t->raw[8] | ((uint32_t)t->raw[9] << 8) |
                      ((uint32_t)t->raw[10] << 16) | ((uint32_t)t->raw[11] << 24);
        uint32_t td = f8 >> 16;
        uint32_t dmg = f8 & 0xffffu;
        obj->trap_difficulty = (uint8_t)(td > 100u ? 100u : (td > 0u ? td : 10u));
        obj->trap_damage = dmg > 0u ? (int32_t)dmg : 25;
        obj->trap_kind = t->kind;
        const char *script = (const char *)t->raw + 40;
        const size_t alarm_len = sizeof("trap_alarm") - 1u;
        for (size_t j = 0; j + alarm_len <= 128u; ++j) {
            if (slice_equal(script + j, alarm_len, "trap_alarm")) {
                obj->trap_alarm = true;
                break;
            }
        }
        break;
    }
}

static void apply_persisted_object_deltas(const struct inq_world *w, const char *level_lower,
                                          struct inq_world_object *obj)
{
    uint8_t val;
    switch (obj->kind) {
    case INQ_OBJ_DOOR:
        if (lookup_level_delta_for_level(w, level_lower, 1u, obj->map_index, &val)) {
            obj->opened = (val & INQ_DOOR_DELTA_OPEN) != 0u;
            if (val & (INQ_DOOR_DELTA_OPEN | INQ_DOOR_DELTA_UNLOCKED))
                obj->locked = false;
            if (val & INQ_DOOR_DELTA_TRAP_CLEARED)
                obj->trapped = false;
        }
        break;
    case INQ_OBJ_CONTAINER:
        if (lookup_level_delta_for_level(w, level_lower, 2u, obj->map_index, &val)) {
            obj->looted = (val & INQ_CONT_DELTA_LOOTED) != 0u;
            obj->opened = (val & (INQ_CONT_DELTA_OPEN | INQ_CONT_DELTA_LOOTED)) != 0u;
            if (val & INQ_CONT_DELTA_UNLOCKED)
                obj->locked = false;
            if (val & INQ_CONT_DELTA_TRAP_CLEARED)
                obj->trapped = false;
        }
        break;
    case INQ_OBJ_PORTAL:
    case INQ_OBJ_SCRIPT:
        if ((obj->kind == INQ_OBJ_PORTAL || obj->is_switch) &&
            lookup_level_delta_for_level(w, level_lower, 1u, obj->map_index, &val))
            obj->opened = (val & INQ_DOOR_DELTA_OPEN) != 0u;
        break;
    case INQ_OBJ_HAZARD:
        break;
    default:
        return;
    }

    if ((obj->kind != INQ_OBJ_HAZARD || obj->is_falling_bridge) &&
        lookup_level_delta_for_level(w, level_lower, 3u, obj->map_index, &val) && val != 0u)
        obj->triggered = true;

    if (obj->kind != INQ_OBJ_DOOR && obj->kind != INQ_OBJ_CONTAINER)
        return;

    char scope[sizeof(w->script_flags[0].scope)], key[sizeof(w->script_flags[0].name)];
    if (format_level_scope(scope, "$trap:", level_lower) &&
        lower_copy_token(obj->name, key, sizeof(key)) &&
        has_script_var(w, scope, key) && get_script_var(w, scope, key) <= 0)
        obj->trapped = false;
}

static bool merge_level_delta_bits(struct inq_world *w, uint8_t kind, size_t map_index,
                                   uint8_t set_bits, uint8_t clear_bits)
{
    uint8_t val = 0u;
    (void)lookup_level_delta_for_level(w, w->level_name, kind, map_index, &val);
    uint8_t next = (uint8_t)((val | set_bits) & ~clear_bits);
    return record_level_delta(w, kind, map_index, next);
}

static bool build_objects_and_items(const struct inq_world *w, const char *level_lower,
                                    const struct inq_map *map,
                                    struct inq_world_object **out_objs, size_t *out_obj_count,
                                    size_t *out_obj_cap, struct inq_world_item **out_items,
                                    size_t *out_item_count, size_t *out_item_cap)
{
    size_t count = 0u;
    for (size_t i = 0; i < map->object_count; ++i) {
        if (classify_map_object(&map->objects[i]) != INQ_OBJ_OTHER)
            ++count;
    }
    struct inq_world_object *objs = count > 0u ? calloc(count, sizeof(*objs)) : NULL;
    if (count > 0u && !objs)
        return false;
    size_t obj_count = 0u;
    for (size_t i = 0; i < map->object_count; ++i) {
        const struct inq_map_object *o = &map->objects[i];
        enum inq_world_obj_kind kind = classify_map_object(o);
        if (kind == INQ_OBJ_OTHER)
            continue;
        struct inq_world_object *obj = &objs[obj_count++];
        struct inq_map_point point = o->pos;
        if (o->sub_count > 0u && o->sub_points[0].x >= 0 && o->sub_points[0].y >= 0)
            point = o->sub_points[0];
        *obj = (struct inq_world_object){ .kind = kind, .x = o->pos.x, .y = o->pos.y,
                                         .interact_x = point.x, .interact_y = point.y,
                                         .map_index = i };
        copy_slice(obj->name, sizeof(obj->name), o->name, strlen(o->name));
        if (o->tag[0])
            copy_slice(obj->script_tag, sizeof(obj->script_tag), o->tag, strlen(o->tag));
        if (kind == INQ_OBJ_PORTAL) {
            copy_slice(obj->dst_level, sizeof(obj->dst_level), o->extra, strlen(o->extra));
            lower_string(obj->dst_level);
            obj->dst_x = (int32_t)(o->f8 & 0xffffu);
            obj->dst_y = (int32_t)(o->f8 >> 16);
            apply_persisted_object_deltas(w, level_lower, obj);
        }
        if (kind == INQ_OBJ_DIALOGUE) {
            copy_slice(obj->dlg_id, sizeof(obj->dlg_id), o->extra, strlen(o->extra));
            if (eq_ascii_ci(o->extra, "muceni") || eq_ascii_ci(o->extra, "popravy")) {
                const char *slash = strchr(o->name, '\\');
                obj->muc_device = parse_muc_device_code(slash ? slash + 1 : o->name);
            }
        }
        if (kind == INQ_OBJ_DOOR || kind == INQ_OBJ_CONTAINER) {
            decode_object_lock(obj, o->f4);
            obj->search_radius_x = o->tail_u0;
            obj->search_radius_y = o->tail_u1;
            hydrate_object_trap(obj, map, o->tail_i2);
            apply_persisted_object_deltas(w, level_lower, obj);
        } else if (kind != INQ_OBJ_HAZARD) {
            obj->trap_id = o->tail_i2;
            obj->trapped = (o->tail_i2 >= 0);
        }
        if (kind == INQ_OBJ_SCRIPT) {
            if (o->extra[0])
                copy_slice(obj->target_name, sizeof(obj->target_name), o->extra, strlen(o->extra));
            obj->is_switch = strstr_ci(o->anim_open, "lever") || strstr_ci(o->anim_open, "button") ||
                             strstr_ci(o->anim_open, "secrettile") || strstr_ci(o->anim_open, "mining_car");
            apply_persisted_object_deltas(w, level_lower, obj);
        } else if (kind == INQ_OBJ_HAZARD) {
            obj->is_falling_bridge = ((o->f0 & 0x3fu) == 0x14u);
            obj->trap_damage = obj->is_falling_bridge ? 80 :
                               (int32_t)((o->f4 & 0xfffu) ? (o->f4 & 0xfffu) : 1u);
            obj->trap_kind = obj->is_falling_bridge ? INQ_DMG_PHYSICAL :
                             (strstr_ci(o->name, "lavov") ? INQ_DMG_FIRE : INQ_DMG_POISON);
            apply_persisted_object_deltas(w, level_lower, obj);
        }
    }
    count = 0u;
    for (size_t i = 0; i < map->item_count; ++i) {
        if (map->items[i].item_id[0])
            ++count;
    }
    struct inq_world_item *items = count > 0u ? calloc(count, sizeof(*items)) : NULL;
    if (count > 0u && !items) {
        free(objs);
        return false;
    }
    size_t item_count = 0u;
    for (size_t i = 0; i < map->item_count; ++i) {
        const struct inq_map_item *src = &map->items[i];
        if (!src->item_id[0])
            continue;
        struct inq_world_item *item = &items[item_count++];
        *item = (struct inq_world_item){ .x = src->x, .y = src->y, .kind = src->kind, .count = src->count };
        item->map_index = i;
        uint8_t val;
        if (lookup_level_delta_for_level(w, level_lower, 0u, i, &val) && val != 0u)
            item->collected = true;
        copy_slice(item->item_id, sizeof(item->item_id), src->item_id, strlen(src->item_id));
        copy_slice(item->vis_name, sizeof(item->vis_name), src->item_id, strlen(src->item_id));
    }
    *out_objs = objs;
    *out_obj_count = *out_obj_cap = obj_count;
    *out_items = items;
    *out_item_count = *out_item_cap = item_count;
    return true;
}

static int32_t clamp_coord(int64_t value, int32_t low, int32_t high)
{
    if (value < low)
        return low;
    if (value > high)
        return high;
    return (int32_t)value;
}

static int32_t read_i32_le(const uint8_t *p)
{
    uint32_t value = (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
                     ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
    if (value <= INT32_MAX)
        return (int32_t)value;
    return (int32_t)((int64_t)value - INT64_C(4294967296));
}

static void load_bounds(struct inq_world *w)
{
    const struct inq_lgfx *gfx = &w->level_gfx;
    int32_t lx = read_i32_le(gfx->root_layout + 1);
    int32_t ly = read_i32_le(gfx->root_layout + 5);
    int32_t lw = read_i32_le(gfx->root_layout + 9);
    int32_t lh = read_i32_le(gfx->root_layout + 13);
    const int32_t layout_rect[4] = { lx, ly, lw, lh };
    const int32_t *rect = gfx->root_rect;
    if (lw > 0 && lh > 0) {
        rect = layout_rect;
    } else if (gfx->anim_count == 0u && gfx->child_count > 0u) {
        const int32_t *child = gfx->children[0].rect;
        if (child[2] > 0 && child[3] > 0)
            rect = child;
    }

    if (rect[2] > 0 && rect[3] > 0) {
        w->world_min_x = rect[0];
        w->world_min_y = rect[1];
        w->world_max_x = clamp_coord((int64_t)rect[0] + rect[2], INT32_MIN, INT32_MAX);
        w->world_max_y = clamp_coord((int64_t)rect[1] + rect[3], INT32_MIN, INT32_MAX);
    } else {
        w->world_min_x = 0;
        w->world_min_y = 0;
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

static void snap_point_walkable(const struct inq_mps *mps, int32_t *x, int32_t *y)
{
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

static void snap_spawn_walkable(const struct inq_world *w, int32_t *x, int32_t *y)
{
    if (w->has_level_mps && w->level_mps.poly_count > 0u) {
        snap_point_walkable(&w->level_mps, x, y);
    } else {
        *x = clamp_coord(*x, w->world_min_x, w->world_max_x);
        *y = clamp_coord(*y, w->world_min_y, w->world_max_y);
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

static void clear_pending_movie(struct inq_world *w)
{
    w->pending_movie[0] = '\0';
    w->pending_movie_timer_sec = 0u;
    w->pending_movie_delay_ticks = 0u;
    w->pending_movie_has_transfer = false;
    w->pending_movie_quit_after = false;
    w->pending_movie_level[0] = '\0';
    w->pending_movie_x = w->pending_movie_y = 0;
}

void inq_world_inv_mode_reset(struct inq_world *w)
{
    if (w) {
        w->inv_mode = 0u;
        w->alchemy_slot_a = -1;
    }
}

static const struct magic_save_field {
    const char *name;
    size_t offset;
    size_t size;
    int32_t max;
} magic_save_fields[] = {
#define MAGIC_SAVE_FIELD(name, field, max) \
    { name, offsetof(struct inq_world, field), sizeof(((struct inq_world *)0)->field), max }
    MAGIC_SAVE_FIELD("sb_tab", spellbook_tab, 7),
    MAGIC_SAVE_FIELD("cat_sp", selected_catalog_spell, INQ_SPELL_NAME_COUNT),
    MAGIC_SAVE_FIELD("seal_cd", seal_cd, UINT16_MAX),
    MAGIC_SAVE_FIELD("end_t", buff_endurance_ticks, UINT16_MAX),
    MAGIC_SAVE_FIELD("sf_t", buff_solid_faith_ticks, UINT16_MAX),
    MAGIC_SAVE_FIELD("prot_t", buff_protection_ticks, UINT16_MAX),
    MAGIC_SAVE_FIELD("sp_sh_t", buff_spiritual_shield_ticks, UINT16_MAX),
    MAGIC_SAVE_FIELD("rf_t", buff_res_fire_ticks, UINT16_MAX),
    MAGIC_SAVE_FIELD("rfr_t", buff_res_frost_ticks, UINT16_MAX),
    MAGIC_SAVE_FIELD("rl_t", buff_res_lightning_ticks, UINT16_MAX),
    MAGIC_SAVE_FIELD("rp_t", buff_res_poison_ticks, UINT16_MAX),
    MAGIC_SAVE_FIELD("ref_t", buff_reflect_ticks, UINT16_MAX),
    MAGIC_SAVE_FIELD("ins_t", buff_insight_ticks, UINT16_MAX),
    MAGIC_SAVE_FIELD("lev_t", buff_levitation_ticks, UINT16_MAX),
    MAGIC_SAVE_FIELD("sal_t", buff_salvation_ticks, UINT16_MAX),
    MAGIC_SAVE_FIELD("hal_t", buff_halo_ticks, UINT16_MAX),
    MAGIC_SAVE_FIELD("arc_t", buff_archangel_ticks, UINT16_MAX),
    MAGIC_SAVE_FIELD("keen_t", buff_keen_ticks, UINT16_MAX),
    MAGIC_SAVE_FIELD("stn_t", buff_stone_skin_ticks, UINT16_MAX),
    MAGIC_SAVE_FIELD("bsk_t", buff_berserk_ticks, UINT16_MAX),
    MAGIC_SAVE_FIELD("reg_t", buff_regen_ticks, UINT16_MAX),
    MAGIC_SAVE_FIELD("dp_t", debuff_poison_ticks, UINT16_MAX),
    MAGIC_SAVE_FIELD("dd_t", debuff_disease_ticks, UINT16_MAX),
    MAGIC_SAVE_FIELD("dc_t", debuff_curse_ticks, UINT16_MAX),
    MAGIC_SAVE_FIELD("ds_t", debuff_slow_ticks, UINT16_MAX),
    MAGIC_SAVE_FIELD("hg_x", holy_ground_x, INT32_MAX),
    MAGIC_SAVE_FIELD("hg_y", holy_ground_y, INT32_MAX),
#undef MAGIC_SAVE_FIELD
};

static void set_magic_save_field(struct inq_world *w, const struct magic_save_field *field,
                                 int32_t value)
{
    unsigned char *dst = (unsigned char *)w + field->offset;
    if (field->size == sizeof(int32_t)) {
        *(int32_t *)dst = value;
        return;
    }
    value = clamp_coord(value, 0, field->max);
    if (field->size == sizeof(uint16_t))
        *(uint16_t *)dst = (uint16_t)value;
    else
        *(uint8_t *)dst = (uint8_t)value;
}

static void reset_runtime_ui_extras(struct inq_world *w)
{
    for (size_t i = 0u; i < sizeof magic_save_fields / sizeof magic_save_fields[0]; ++i)
        set_magic_save_field(w, &magic_save_fields[i], 0);
    w->spellbook_mode = 0u;
    w->spellbook_detail_scroll = 0;
    w->selected_skill_row = 0u;
    w->holy_ground_level[0] = '\0';
    w->combat_stance = 0u;
    w->run_mode = false;
    w->attack_mode = false;
    w->exhausted = false;
    w->defense_skill_ticks = 0u;
    w->divine_strike_ticks = 0u;
    w->party_stance = 0u;
    w->party_forbid_potion = false;
    w->party_spell_cd = 0u;
    w->has_party_target = false;
    w->party_target_npc = -1;
    w->stealth_active = false;
    w->stealth_ticks = 0u;
    w->steal_mode = false;
    w->map_mode = 0u;
    w->act_banner = 0u;
    w->act_banner_pending = false;
    w->act_scroll = 0;
    w->book_open = false;
    w->book_item_id[0] = '\0';
    w->book_scroll = 0;
    inq_world_trade_close(w);
    w->container_obj_index = -1;
    inq_world_inv_mode_reset(w);
    clear_pending_movie(w);
    w->active_movie[0] = '\0';
    w->active_movie_quit_after = false;
    w->muc_timer_level[0] = '\0';
    w->muc_timer_ticks = 0u;
    w->muc_timer_device = 0u;
    w->hazard_tick_cd = 0u;
    w->muc_anim_ticks = 0u;
    w->muc_anim_device = 0u;
    w->muc_anim_kind = 0u;
}

static void rebuild_mps_door_polys(struct inq_world *w)
{
    free(w->mps_door_polys);
    w->mps_door_polys = NULL;
    w->mps_door_poly_count = 0u;
    for (size_t i = 0u; i < w->object_count; ++i)
        w->objects[i].has_mps_polys = false;
    if (!w->has_level_mps || w->level_mps.poly_count == 0u || w->object_count == 0u ||
        w->level_mps.poly_count > UINT32_MAX ||
        w->level_mps.poly_count > SIZE_MAX / sizeof(*w->mps_door_polys))
        return;
    uint32_t *indices = malloc(w->level_mps.poly_count * sizeof(*indices));
    if (!indices)
        return;
    for (size_t pi = 0u; pi < w->level_mps.poly_count; ++pi) {
        const struct inq_mps_poly *poly = &w->level_mps.polys[pi];
        if (poly->flags == 0u || poly->flags >= 0x4000u)
            continue;
        for (size_t i = 0u; i < w->object_count; ++i) {
            struct inq_world_object *obj = &w->objects[i];
            if (obj->kind == INQ_OBJ_DOOR && obj->map_index == (size_t)(poly->flags - 1u)) {
                obj->has_mps_polys = true;
                indices[w->mps_door_poly_count++] = (uint32_t)pi;
                break;
            }
        }
    }
    w->mps_door_polys = indices;
}

static void free_level_content(struct inq_world *w)
{
    w->muc_anim_ticks = 0u;
    w->muc_anim_device = 0u;
    w->muc_anim_kind = 0u;
    w->has_party_target = false;
    w->party_target_npc = -1;
    inq_world_container_close(w);
    inq_lgfx_free(&w->automap_gfx);
    inq_lgfx_free(&w->level_gfx);
    inq_map_free(&w->level_map);
    inq_mps_free(&w->level_mps);
    free(w->mps_door_polys);
    w->mps_door_polys = NULL;
    w->mps_door_poly_count = 0u;
    for (size_t i = 0; i < w->chr_count; ++i)
        inq_chr_free(&w->chrs[i].chr);
    memset(w->dim_cache, 0, sizeof(w->dim_cache));
    memset(w->npcs, 0, sizeof(w->npcs));
    free(w->objects);
    w->objects = NULL;
    w->object_count = w->object_cap = 0u;
    free(w->ground_items);
    w->ground_items = NULL;
    w->ground_item_count = w->ground_item_cap = 0u;
    memset(w->path, 0, sizeof(w->path));
    w->has_level_gfx = w->has_level_map = w->has_level_mps = false;
    w->mps_has_portals = w->has_multi_fx = w->has_automap_gfx = false;
    w->chr_count = w->npc_count = 0u;
    w->path_count = w->path_index = 0u;
    w->has_target = w->player_moving = false;
    w->move_dir_x = w->move_dir_y = 0;
    w->pending_kind = INQ_INTERACT_NONE;
    w->pending_index = w->active_npc_index = -1;
    inq_world_trade_close(w);
}

static bool level_gfx_exists(struct inq_vfs *vfs, const char *level_name)
{
    char path[INQ_FMT_PATH_MAX];
    snprintf(path, sizeof(path), "graphics/%s_pri.gfx", level_name);
    if (inq_vfs_exists(vfs, path))
        return true;
    snprintf(path, sizeof(path), "graphics/%s.gfx", level_name);
    return inq_vfs_exists(vfs, path);
}

static bool load_level_content(struct inq_world *w, const char *level_lower,
                               bool has_spawn_override, int32_t spawn_x, int32_t spawn_y,
                               uint32_t vw, uint32_t vh, bool is_initial_load,
                               bool update_act, char **out_first_script, uint8_t *out_start_act)
{
    if (out_first_script) *out_first_script = NULL;
    if (out_start_act) *out_start_act = 0u;
    if (w->level_name[0] != '\0') {
        size_t slot = 8u;
        for (size_t i = 0u; i < 8u; ++i) {
            if (w->fog_cache[i].valid && strcmp(w->fog_cache[i].level, w->level_name) == 0) {
                slot = i;
                break;
            }
            if (!w->fog_cache[i].valid)
                slot = i;
        }
        if (slot == 8u) {
            slot = 0u;
            for (size_t i = 1u; i < 8u; ++i)
                if (w->fog_cache[i].used < w->fog_cache[slot].used)
                    slot = i;
        }
        w->fog_cache[slot].valid = true;
        copy_slice(w->fog_cache[slot].level, sizeof(w->fog_cache[slot].level),
                   w->level_name, strlen(w->level_name));
        memcpy(w->fog_cache[slot].fog, w->automap_fog, sizeof(w->automap_fog));
        w->fog_cache[slot].used = ++w->fog_cache_clock;
    }
    struct inq_lgfx new_gfx = { 0 };
    if (!load_level_asset(w->vfs, level_lower, "gfx", ASSET_GFX, &new_gfx))
        return false;
    struct inq_map new_map = { 0 };
    struct inq_mps new_mps = { 0 };
    struct inq_lgfx new_automap_gfx = { 0 };
    bool has_map = load_level_asset(w->vfs, level_lower, "map", ASSET_MAP, &new_map);
    bool has_mps = load_level_asset(w->vfs, level_lower, "mps", ASSET_MPS, &new_mps);
    char path[INQ_FMT_PATH_MAX];
    snprintf(path, sizeof(path), "graphics/ui/automap/%s.gfx", level_lower);
    bool has_automap = load_asset(w->vfs, path, ASSET_GFX, &new_automap_gfx);
    struct inq_world_object *objects;
    struct inq_world_item *items;
    size_t object_count, object_cap, item_count, item_cap;
    if (!build_objects_and_items(w, level_lower, &new_map, &objects, &object_count,
                                 &object_cap, &items, &item_count, &item_cap)) {
        inq_lgfx_free(&new_automap_gfx);
        inq_mps_free(&new_mps);
        inq_map_free(&new_map);
        inq_lgfx_free(&new_gfx);
        return false;
    }

    struct level_xml level = { .name = level_lower };
    size_t xml_len;
    char *xml = load_xml(w, "data/levelsinfo.txt", &xml_len);
    bool have_xml = xml != NULL;
    char *script = NULL;
    bool run_first_script = update_act && !has_vis_level(w, level_lower);
    if (xml) {
        enum inq_fmt_err xml_err = inq_textxml_scan(xml, xml_len, scan_level, &level);
        free(xml);
        if (level.first_script_oom || xml_err != INQ_FMT_OK) {
            free(level.first_script);
            free(items);
            free(objects);
            inq_lgfx_free(&new_automap_gfx);
            inq_mps_free(&new_mps);
            inq_map_free(&new_map);
            inq_lgfx_free(&new_gfx);
            return false;
        }
    }
    if (level.first_script) {
        const char *trimmed = level.first_script;
        size_t script_len = level.first_script_len;
        trim_slice(&trimmed, &script_len);
        script = (char *)trimmed;
        script[script_len] = '\0';
    }
    if (run_first_script && script && script[0] && !validate_dlg_actions(w, script)) {
        free(level.first_script);
        free(items);
        free(objects);
        inq_lgfx_free(&new_automap_gfx);
        inq_mps_free(&new_mps);
        inq_map_free(&new_map);
        inq_lgfx_free(&new_gfx);
        return false;
    }

    free_level_content(w);
    copy_slice(w->level_name, sizeof(w->level_name), level_lower, strlen(level_lower));
    w->level_gfx = new_gfx;
    w->has_level_gfx = true;
    w->level_map = new_map;
    w->has_level_map = has_map;
    w->level_mps = new_mps;
    w->has_level_mps = has_mps;
    w->automap_gfx = new_automap_gfx;
    w->has_automap_gfx = has_automap;
    w->objects = objects;
    w->object_count = object_count;
    w->object_cap = object_cap;
    rebuild_mps_door_polys(w);
    w->ground_items = items;
    w->ground_item_count = item_count;
    w->ground_item_cap = item_cap;
    w->floor_trap_count = new_map.trap_count < 64u ? new_map.trap_count : 64u;
    for (size_t i = 0u; i < w->floor_trap_count; ++i) {
        const struct inq_map_trap *src = &w->level_map.traps[i];
        w->floor_traps[i] = (struct inq_world_floor_trap){
            .x1 = src->x1, .y1 = src->y1, .x2 = src->x2, .y2 = src->y2,
            .kind = src->kind, .flags = src->flags, .map_index = i
        };
    }
    for (size_t a = 0; a < w->level_gfx.anim_count; ++a) {
        const struct inq_ani *ani = &w->level_gfx.anims[a];
        if (ani->fx_keyframes && ani->fx_keyframe_count > 1u) {
            w->has_multi_fx = true;
            break;
        }
    }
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
    if (w->has_level_mps && w->level_mps.verts) {
        for (size_t v = 0u; v < w->level_mps.vert_count; ++v) {
            if ((w->level_mps.verts[v].edge & UINT32_C(0x80000000)) != 0u) {
                w->mps_has_portals = true;
                break;
            }
        }
    }
    w->world_min_x = w->world_min_y = 0;
    load_bounds(w);

    w->level_outdoor = false;
    w->level_loading_screen[0] = '\0';
    if (have_xml) {
        w->level_outdoor = level.outdoor;
        snprintf(w->level_loading_screen, sizeof w->level_loading_screen, "%s",
                 level.loading_screen);
    }
    w->has_map_mapping = false;
    if (level.has_map1 && level.has_map2 &&
        level.map1[0] != level.map2[0] && level.map1[1] != level.map2[1]) {
        w->map_w1x = level.map1[0];
        w->map_w1y = level.map1[1];
        w->map_m1x = level.map1[2];
        w->map_m1y = level.map1[3];
        w->map_w2x = level.map2[0];
        w->map_w2y = level.map2[1];
        w->map_m2x = level.map2[2];
        w->map_m2y = level.map2[3];
        w->has_map_mapping = true;
    }
    if (update_act && level.start_act >= 2u && level.start_act <= 3u &&
        (int32_t)level.start_act > get_script_var(w, "$player", "act")) {
        (void)write_dlg_var(w, "$player", "act", (int32_t)level.start_act);
        if (!is_initial_load)
            (void)inq_world_open_act_banner(w, level.start_act);
    }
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
    bool restored_fog = false;
    for (size_t i = 0u; i < 8u; ++i) {
        if (w->fog_cache[i].valid && strcmp(w->fog_cache[i].level, w->level_name) == 0) {
            memcpy(w->automap_fog, w->fog_cache[i].fog, sizeof(w->automap_fog));
            w->fog_cache[i].used = ++w->fog_cache_clock;
            restored_fog = true;
            break;
        }
    }
    if (!restored_fog)
        memset(w->automap_fog, 0, sizeof(w->automap_fog));
    inq_world_reveal_automap(w, w->player_x, w->player_y);

    if (!load_npcs(w, update_act)) {
        free(level.first_script);
        return false;
    }
    if (w->ground_item_count > 0u)
        load_desc(w, "local/itdesc.txt", "item", false, NULL, SIZE_MAX);
    if (run_first_script && out_first_script) {
        if (script && script[0]) {
            if (script != level.first_script)
                memmove(level.first_script, script, strlen(script) + 1u);
            *out_first_script = level.first_script;
            level.first_script = NULL;
        }
        if (out_start_act)
            *out_start_act = level.start_act;
    }
    inq_world_update_camera(w, vw, vh);
    inq_world_reset_presentation_motion(w);
    free(level.first_script);
    return true;
}

static void run_level_first_script(struct inq_world *w, const char *level_lower,
                                   const char *script, uint8_t start_act,
                                   uint32_t vw, uint32_t vh)
{
    if (has_vis_level(w, level_lower))
        return;
    char vis_var[sizeof(w->script_flags[0].name)];
    int len = snprintf(vis_var, sizeof(vis_var), "_vislevel_%s", level_lower);
    if (len < 0 || (size_t)len >= sizeof(vis_var))
        vis_var[0] = '\0';
    if (vis_var[0] && !write_dlg_var(w, "", vis_var, 1))
        return;
    struct npc_dialogue_actions *saved_npc_actions = w->running_npc_actions;
    bool saved_dlg_active = w->dlg.active;
    uint32_t level_gen = w->level_gen;
    bool end = false, ran_action = false;
    size_t back = 0u;
    w->running_npc_actions = NULL;
    w->dlg.active = false;
    bool fs_ok = !script || !script[0] ||
                 exec_dlg_actions_tracked(w, script, vw, vh, &end, &back, &ran_action);
    w->running_npc_actions = saved_npc_actions;
    if (w->level_gen == level_gen && !w->dlg.active)
        w->dlg.active = saved_dlg_active;
    /* Keep _vislevel set if an action already mutated state to avoid re-applying partial side effects. */
    if (!fs_ok && !ran_action && vis_var[0])
        (void)write_dlg_var(w, "", vis_var, 0);
    if (fs_ok && start_act == 1u && vis_var[0] && w->level_gen == level_gen)
        (void)inq_world_open_act_banner(w, 1u);
}

bool inq_world_valid_level_name(const char *name, size_t cap)
{
    if (!name || cap == 0u)
        return false;
    size_t len = 0u;
    while (len < cap && name[len] != '\0') {
        unsigned char c = (unsigned char)name[len];
        if (c < 0x20u || c == 0x7fu || c == '/' || c == '\\')
            return false;
        ++len;
    }
    if (len == 0u || len >= cap)
        return false;
    if ((len == 1u && name[0] == '.') ||
        (len == 2u && name[0] == '.' && name[1] == '.'))
        return false;
    return true;
}

bool inq_world_valid_player_name(const char *name, size_t cap)
{
    if (!name || cap == 0u)
        return false;
    size_t i = 0u;
    while (i < cap) {
        unsigned char c = (unsigned char)name[i];
        if (c == '\0')
            return true;
        if (c < 0x80u) {
            if (c < 0x20u || c == 0x7fu)
                return false;
            ++i;
        } else if (c >= 0xc2u && c <= 0xdfu) {
            if (cap - i < 2u)
                return false;
            unsigned char b1 = (unsigned char)name[i + 1u];
            if ((b1 & 0xc0u) != 0x80u)
                return false;
            uint32_t cp = ((uint32_t)(c & 0x1fu) << 6) | (uint32_t)(b1 & 0x3fu);
            if (cp <= 0x9fu)
                return false;
            i += 2u;
        } else if (c >= 0xe0u && c <= 0xefu) {
            if (cap - i < 3u)
                return false;
            unsigned char b1 = (unsigned char)name[i + 1u];
            if ((b1 & 0xc0u) != 0x80u)
                return false;
            unsigned char b2 = (unsigned char)name[i + 2u];
            if ((b2 & 0xc0u) != 0x80u ||
                (c == 0xe0u && b1 < 0xa0u) || (c == 0xedu && b1 > 0x9fu))
                return false;
            i += 3u;
        } else if (c >= 0xf0u && c <= 0xf4u) {
            if (cap - i < 4u)
                return false;
            unsigned char b1 = (unsigned char)name[i + 1u];
            if ((b1 & 0xc0u) != 0x80u)
                return false;
            unsigned char b2 = (unsigned char)name[i + 2u];
            if ((b2 & 0xc0u) != 0x80u)
                return false;
            unsigned char b3 = (unsigned char)name[i + 3u];
            if ((b3 & 0xc0u) != 0x80u ||
                (c == 0xf0u && b1 < 0x90u) || (c == 0xf4u && b1 > 0x8fu))
                return false;
            i += 4u;
        } else {
            return false;
        }
    }
    return false;
}

static void clear_level_synthetic_death_deltas(struct inq_world *w, const char *level_name,
                                               size_t native_npc_count)
{
    if (!w || !w->level_deltas || !level_name || !level_name[0])
        return;
    bool same_level = eq_ascii_ci(level_name, w->level_name);
    size_t kept = 0u;
    for (size_t i = 0u; i < w->level_delta_count; ++i) {
        const struct inq_world_level_delta *delta = &w->level_deltas[i];
        if (delta->kind == 4u && delta->map_index >= INQ_WORLD_COMPANION_MAP_INDEX_BASE &&
            delta->map_index >= native_npc_count && eq_ascii_ci(delta->level_name, level_name)) {
            size_t k = 0u;
            while (same_level && k < w->npc_count &&
                   !(w->npcs[k].dead && w->npcs[k].map_index == delta->map_index))
                ++k;
            if (!same_level || k == w->npc_count)
                continue;
        }
        w->level_deltas[kept++] = *delta;
    }
    w->level_delta_count = kept;
}

static bool change_level_ex(struct inq_world *w, const char *level_name,
                            bool has_spawn_override, int32_t spawn_x, int32_t spawn_y,
                            uint32_t vw, uint32_t vh, bool update_act)
{
    if (!w || !w->vfs || !inq_world_valid_level_name(level_name, sizeof(w->level_name)))
        return false;
    char next_name[64];
    copy_slice(next_name, sizeof(next_name), level_name, strlen(level_name));
    lower_string(next_name);
    if (!level_gfx_exists(w->vfs, next_name))
        return false;
    char prev_level[sizeof(w->level_name)];
    memcpy(prev_level, w->level_name, sizeof(prev_level));
    const size_t prev_native_npcs = w->level_map.npc_count;
    struct companion_carry {
        char id[sizeof(w->npcs[0].id)];
        char dialogue[sizeof(w->npcs[0].dialogue)];
        int32_t hp;
        int32_t x, y;
        uint16_t potion_cd;
        bool dead;
        bool is_synthetic;
        char party_key[48];
    } *companions = NULL;
    size_t companion_count = 0u;
    size_t dead_synth_count = 0u;
    if (update_act && w->script_flag_count > 0u) {
        for (size_t i = 0u; i < w->npc_count; ++i) {
            const struct inq_world_npc *npc = &w->npcs[i];
            if (npc->is_summon)
                continue;
            bool joined = npc_party_status(w, npc) == 1;
            if (joined)
                ++companion_count;
        }
    }
    if (companion_count > 0u) {
        companions = calloc(companion_count, sizeof(*companions));
        if (!companions)
            return false;
        size_t k = 0u;
        for (size_t i = 0u; i < w->npc_count; ++i) {
            const struct inq_world_npc *npc = &w->npcs[i];
            if (npc->is_summon)
                continue;
            bool joined = npc_party_status(w, npc) == 1;
            if (!joined)
                continue;
            memcpy(companions[k].id, npc->id, sizeof(npc->id));
            memcpy(companions[k].dialogue, npc->dialogue, sizeof(npc->dialogue));
            companions[k].hp = npc->hp;
            companions[k].potion_cd = npc->potion_cd;
            companions[k].dead = npc->dead;
            companions[k].x = npc->x;
            companions[k].y = npc->y;
            companions[k].is_synthetic = npc->is_synthetic;
            if (npc->dead) {
                char id_lower[48] = {0};
                if ((lower_copy_token(npc->id, id_lower, sizeof(id_lower)) &&
                     has_script_var(w, "$party", id_lower)) ||
                    (resolve_npc_alias_key(w, "$pa:", npc->id, id_lower) &&
                     has_script_var(w, "$party", id_lower)) ||
                    (npc->dialogue[0] && resolve_npc_alias_key(w, "$pa:", npc->dialogue, id_lower) &&
                     has_script_var(w, "$party", id_lower)))
                    memcpy(companions[k].party_key, id_lower, sizeof(id_lower));
                if (companions[k].is_synthetic && companions[k].party_key[0])
                    ++dead_synth_count;
            }
            ++k;
        }
    }
    char prev_lower[sizeof(prev_level)];
    memcpy(prev_lower, prev_level, sizeof(prev_lower));
    lower_string(prev_lower);
    char pdd_scope[48], pdx_scope[48], pdy_scope[48];
    bool has_pdd_scopes = format_level_scope(pdd_scope, "$pdd:", prev_lower) &&
                          format_level_scope(pdx_scope, "$pdx:", prev_lower) &&
                          format_level_scope(pdy_scope, "$pdy:", prev_lower);
    if (update_act && dead_synth_count > 0u &&
        (!has_pdd_scopes || !reserve_script_vars(w, dead_synth_count * 3u))) {
        free(companions);
        return false;
    }
    if (update_act) {
        for (size_t k = 0u; k < companion_count; ++k) {
            if (companions[k].dead && companions[k].party_key[0]) {
                set_script_var(w, "$party", companions[k].party_key, 2);
                if (has_pdd_scopes && companions[k].is_synthetic) {
                    set_script_var(w, pdd_scope, companions[k].party_key, 1);
                    set_script_var(w, pdx_scope, companions[k].party_key, companions[k].x);
                    set_script_var(w, pdy_scope, companions[k].party_key, companions[k].y);
                }
            }
        }
    }
    char *first_script = NULL;
    uint8_t start_act = 0u;
    if (!load_level_content(w, next_name, has_spawn_override, spawn_x, spawn_y,
                            vw, vh, false, update_act, &first_script, &start_act)) {
        if (update_act) {
            for (size_t k = 0u; k < companion_count; ++k) {
                if (companions[k].dead && companions[k].party_key[0]) {
                    set_script_var(w, "$party", companions[k].party_key, 1);
                    if (has_pdd_scopes && companions[k].is_synthetic)
                        set_script_var(w, pdd_scope, companions[k].party_key, 0);
                }
            }
        }
        free(companions);
        return false;
    }
    if (update_act)
        clear_level_synthetic_death_deltas(w, prev_level, prev_native_npcs);
    size_t live_ord = 0u;
    for (size_t k = 0u; k < companion_count; ++k) {
        if (companions[k].dead)
            continue;
        for (size_t j = 0u; j < w->npc_count; ++j) {
            struct inq_world_npc *npc = &w->npcs[j];
            if (!npc_matches_script_id(npc, companions[k].id) &&
                !(companions[k].dialogue[0] && npc_matches_script_id(npc, companions[k].dialogue)))
                continue;
            if (!npc->dead) {
                int32_t hp = companions[k].hp;
                npc->hp = hp > npc->max_hp ? npc->max_hp : (hp < 1 ? 1 : hp);
                npc->potion_cd = companions[k].potion_cd;
                npc->hostile = false;
                npc->has_stay_anchor = false;
                npc->stay_x = 0;
                npc->stay_y = 0;
                int32_t sx, sy;
                companion_spawn_pos(w, live_ord++, &sx, &sy);
                set_script_npc_position(w, npc, sx, sy);
            }
            break;
        }
    }
    free(companions);
    inq_world_dialogue_close(w);
    inq_world_close_book(w);
    w->hover_npc_idx = -1;
    memset(w->npc_hit_flash_s, 0, sizeof(w->npc_hit_flash_s));
    memset(w->float_texts, 0, sizeof w->float_texts);
    w->float_text_cursor = 0u;
    w->player_hit_flash_s = 0.0f;
    w->cam_shake_s = 0.0f;
    w->cam_shake_mag = 0.0f;
    w->drop_chime_kind = 0u;
    w->last_combat_sfx_has_wx = false;
    w->radial_wheel_open = false;
    w->map_mode = 0u;
    memset(w->projs, 0, sizeof(w->projs));
    ++w->level_gen;
    w->step_sfx_ticks = 0u;
    w->hazard_tick_cd = 0u;
    w->muc_anim_ticks = 0u;
    w->muc_anim_device = 0u;
    w->muc_anim_kind = 0u;
    inq_world_reset_presentation_motion(w);
    if (update_act)
        run_level_first_script(w, next_name, first_script, start_act, vw, vh);
    free(first_script);
    return true;
}

bool inq_world_change_level(struct inq_world *w, const char *level_name,
                            bool has_spawn_override, int32_t spawn_x, int32_t spawn_y,
                            uint32_t vw, uint32_t vh)
{
    return change_level_ex(w, level_name, has_spawn_override, spawn_x, spawn_y, vw, vh, true);
}

const char *inq_player_class_name(enum inq_player_class cls)
{
    switch (cls) {
    case INQ_CLASS_PRIEST: return "Priest";
    case INQ_CLASS_THIEF: return "Thief";
    default: return "Paladin";
    }
}

const char *inq_player_class_ui_gfx(enum inq_player_class cls)
{
    switch (cls) {
    case INQ_CLASS_PRIEST: return "graphics/ui/priest.gfx";
    case INQ_CLASS_THIEF: return "graphics/ui/thief.gfx";
    default: return "graphics/ui/paladin.gfx";
    }
}

const char *inq_player_class_lp2_dir(enum inq_player_class cls)
{
    switch (cls) {
    case INQ_CLASS_PRIEST: return "knez";
    case INQ_CLASS_THIEF: return "zlodej";
    default: return "paladin";
    }
}

const char *inq_player_class_dlg_suffix(enum inq_player_class cls)
{
    switch (cls) {
    case INQ_CLASS_PRIEST: return "pri";
    case INQ_CLASS_THIEF: return "thi";
    default: return "pal";
    }
}

void inq_player_class_portrait_path(enum inq_player_class cls, uint8_t portrait_idx,
                                    bool creation_large, char *out, size_t cap)
{
    if (!out || cap == 0u)
        return;
    unsigned idx = (portrait_idx & 3u) + 1u;
    const char *slug = "paladin";
    if (cls == INQ_CLASS_PRIEST)
        slug = "priest";
    else if (cls == INQ_CLASS_THIEF)
        slug = "thief";
    if (creation_large)
        snprintf(out, cap, "graphics/ui/menu/attribute/portrait_%s_%u.tga", slug, idx);
    else
        snprintf(out, cap, "graphics/ui/portraits/portrait_%s_%u.tga", slug, idx);
}

const char *inq_world_ui_text(const struct inq_world *w, const char *id, const char *fallback)
{
    return w && w->has_ui_strings ? inq_ui_strings_get(&w->ui_strings, id, fallback) : fallback;
}

const char *inq_world_skill_localized_name(const struct inq_world *w, int32_t skill_id,
                                           const char *fallback)
{
    const char *default_name = fallback ? fallback : "";
    if (!w || skill_id < 0 || skill_id > 32)
        return default_name;
    char key[sizeof("SkillName_32")];
    snprintf(key, sizeof(key), "SkillName_%d", (int)skill_id);
    return inq_world_ui_text(w, key, default_name);
}

const char *inq_world_skill_localized_desc(const struct inq_world *w, int32_t skill_id,
                                           const char *fallback)
{
    const char *default_desc = fallback ? fallback : "";
    if (!w || skill_id < 0 || skill_id > 32)
        return default_desc;
    char key[sizeof("SkillDesc_32")];
    snprintf(key, sizeof(key), "SkillDesc_%d", (int)skill_id);
    return inq_world_ui_text(w, key, default_desc);
}

size_t inq_world_format_desc(const char *raw, int32_t x_value, char *out, size_t out_cap)
{
    if (!out || out_cap == 0u)
        return 0u;
    out[0] = '\0';
    if (!raw)
        return 0u;

    size_t used = 0u;
    for (size_t i = 0u; raw[i] && used < out_cap - 1u;) {
        if (strncmp(&raw[i], "$$X$$", 5u) == 0) {
            char value[sizeof("-2147483648")];
            snprintf(value, sizeof(value), "%d", (int)x_value);
            size_t len = strlen(value);
            size_t available = out_cap - 1u - used;
            if (len > available)
                len = available;
            memcpy(out + used, value, len);
            used += len;
            i += 5u;
        } else if (raw[i] == '\\' && raw[i + 1u] == '\\' && raw[i + 2u] == 'n') {
            out[used++] = '\n';
            i += 3u;
        } else if (raw[i] == '\\' && raw[i + 1u] == 'n') {
            out[used++] = '\n';
            i += 2u;
        } else if (raw[i] == '\r') {
            i += 1u;
        } else {
            out[used++] = raw[i++];
        }
    }
    out[used] = '\0';
    return used;
}

static bool copy_icon_path(const char *path, size_t len, char *out_path, size_t out_cap)
{
    if (len >= out_cap)
        return false;
    memcpy(out_path, path, len + 1u);
    return true;
}

bool inq_world_item_icon_path_tier(const struct inq_world *w, const char *item_id,
                                   uint8_t tier, char *out_path, size_t out_cap)
{
    if (!out_path || out_cap == 0u)
        return false;
    out_path[0] = '\0';
    if (!w || !w->vfs || !item_id || !item_id[0])
        return false;

    char cand[160];
    if (strlen(item_id) >= 4u && slice_equal(item_id, 4u, "pot_")) {
        char slug[64] = "";
        if (!item_id[4] || lower_copy_token(item_id + 4, slug, sizeof(slug))) {
            int len = snprintf(cand, sizeof(cand), "graphics/items/potions/i_itempot_%s.tga", slug);
            if (len >= 0 && (size_t)len < sizeof(cand) && inq_vfs_exists(w->vfs, cand))
                return copy_icon_path(cand, (size_t)len, out_path, out_cap);
        }
    }

    const struct inq_item_def *def = w->has_itm_db ? inq_itm_find(&w->itm_db, item_id) : NULL;
    if (!def)
        return false;
    if (def->type == 3u) {
        const char *suffix = def->potion_type == 1 ? "man" : def->potion_type == 2 ? "sta" : "hea";
        int len = snprintf(cand, sizeof(cand), "graphics/items/potions/i_itempot_%s_k1.tga", suffix);
        if (len >= 0 && (size_t)len < sizeof(cand) && inq_vfs_exists(w->vfs, cand))
            return copy_icon_path(cand, (size_t)len, out_path, out_cap);
    }
    if (def->type == 16u && !def->picture1[0]) {
        static const char path[] = "graphics/items/various/i_svitekmagicky1_v1_k1.tga";
        return inq_vfs_exists(w->vfs, path) &&
               copy_icon_path(path, sizeof(path) - 1u, out_path, out_cap);
    }

    char pic[64];
    if (!lower_copy_token(def->picture1, pic, sizeof(pic)))
        return false;

    static const char dirs[][8] = {"weapons", "armours", "various", "quests", "potions"};
    static const char suffixes[][11] = {"_v1_k1.tga", "_k1.tga", ".tga"};
    size_t priority = 2u;
    if (def->type == 1u || def->type == 2u)
        priority = 0u;
    else if (def->type == 3u)
        priority = 4u;
    else if (def->type >= 4u && def->type <= 10u)
        priority = 1u;
    else if (def->type >= 12u && def->type <= 15u)
        priority = 3u;

    for (size_t i = 0u; i <= sizeof(dirs) / sizeof(dirs[0]); ++i) {
        size_t dir = i == 0u ? priority : i - 1u;
        if (i != 0u && dir == priority)
            continue;
        if (tier >= 2u && tier <= 6u) {
            static const char *const tier_suffixes[] = {"_v1_k%u.tga", "_k%u.tga"};
            for (size_t j = 0u; j < sizeof(tier_suffixes) / sizeof(tier_suffixes[0]); ++j) {
                char suffix[16];
                snprintf(suffix, sizeof suffix, tier_suffixes[j], (unsigned)tier);
                int len = snprintf(cand, sizeof(cand), "graphics/items/%s/%s%s",
                                   dirs[dir], pic, suffix);
                if (len >= 0 && (size_t)len < sizeof(cand) && inq_vfs_exists(w->vfs, cand))
                    return copy_icon_path(cand, (size_t)len, out_path, out_cap);
            }
        }
        for (size_t j = 0u; j < sizeof(suffixes) / sizeof(suffixes[0]); ++j) {
            int len = snprintf(cand, sizeof(cand), "graphics/items/%s/%s%s",
                               dirs[dir], pic, suffixes[j]);
            if (len >= 0 && (size_t)len < sizeof(cand) && inq_vfs_exists(w->vfs, cand))
                return copy_icon_path(cand, (size_t)len, out_path, out_cap);
        }
    }
    return false;
}

bool inq_world_item_icon_path(const struct inq_world *w, const char *item_id,
                              char *out_path, size_t out_cap)
{
    return inq_world_item_icon_path_tier(w, item_id, 1u, out_path, out_cap);
}

static bool world_init_vfs_and_dbs(struct inq_world *w, const char *gamedata_dir,
                                   enum inq_player_class cls, uint8_t portrait_idx,
                                   uint8_t difficulty, const char *player_name,
                                   enum inq_lang lang)
{
    memset(w, 0, sizeof(*w));
    reset_runtime_ui_extras(w);
    w->hover_npc_idx = -1;
    w->player_class = ((unsigned)cls < INQ_CLASS_COUNT) ? cls : INQ_CLASS_PALADIN;
    w->lang = ((unsigned int)lang <= INQ_LANG_ES) ? lang : INQ_LANG_EN;
    w->portrait_index = portrait_idx & 3u;
    w->difficulty = (difficulty <= 2u) ? difficulty : 1u;
    const char *name = (player_name && player_name[0]) ? player_name :
                       inq_player_class_name(w->player_class);
    copy_slice(w->player_name, sizeof(w->player_name), name, strlen(name));
    w->active_npc_index = -1;
    copy_slice(w->gamedata_dir, sizeof(w->gamedata_dir), gamedata_dir, strlen(gamedata_dir));
    inq_gfx_ini_defaults(&w->gfx_ini);
    w->has_gfx_ini = false;
    char ini_path[sizeof(w->gamedata_dir) + sizeof("/gfx.ini")];
    int ini_len = snprintf(ini_path, sizeof(ini_path), "%s/gfx.ini", gamedata_dir);
    if (ini_len >= 0 && (size_t)ini_len < sizeof(ini_path))
        (void)inq_world_load_gfx_ini(w, ini_path);

    struct inq_vfs_mount_opts opts;
    inq_vfs_mount_opts_default(&opts);
    opts.include_audio = false;
    opts.include_video = false;
    w->vfs = inq_vfs_create();
    if (!w->vfs || inq_vfs_mount_gamedata(w->vfs, gamedata_dir, &opts) != INQ_VFS_OK)
        return false;
    w->img_cache = inq_img_cache_create(48u * 1024u * 1024u, 512u);
    if (!w->img_cache)
        return false;

    uint8_t *raw = NULL;
    size_t raw_len;
    if (inq_vfs_read_alloc(w->vfs, "local/texts.txt", &raw, &raw_len) == INQ_VFS_OK) {
        char *xml = NULL;
        size_t xml_len;
        if (inq_textxml_to_utf8_lang(raw, raw_len, w->lang, &xml, &xml_len) == INQ_FMT_OK) {
            struct quest_xml quest = { .w = w };
            inq_textxml_scan(xml, xml_len, scan_quest_text, &quest);
        }
        free(xml);
        w->has_ui_strings = inq_ui_strings_parse_lang(raw, raw_len, w->lang, &w->ui_strings);
    }
    free(raw);
    raw = NULL;
    if (inq_vfs_read_alloc(w->vfs, "local/quests.txt", &raw, &raw_len) == INQ_VFS_OK)
        w->has_quest_db = inq_quests_parse_lang(raw, raw_len, w->lang, &w->quest_db) == INQ_FMT_OK;
    free(raw);
    raw = NULL;
    if (inq_vfs_read_alloc(w->vfs, "local/notes.txt", &raw, &raw_len) == INQ_VFS_OK)
        w->has_note_db = inq_notes_parse_lang(raw, raw_len, w->lang, &w->note_db) == INQ_FMT_OK;
    free(raw);
    inq_world_combat_init_data(w);
    inq_world_combat_default_vitals(w->player_class, &w->max_hp, &w->max_stamina, &w->max_mana);
    w->hp = w->max_hp;
    w->stamina = w->max_stamina;
    w->mana = w->max_mana;
    inq_world_combat_reset_player(w);
    return true;
}

static bool load_player_base_lp2(struct inq_vfs *vfs, enum inq_player_class cls,
                                 struct inq_world_lp2_layer *base)
{
    char path[INQ_VFS_PATH_MAX];
    snprintf(path, sizeof(path), "animations/hlavni_postavy/%s/base_char-noweap-walk.lp2",
             inq_player_class_lp2_dir(cls));
    enum inq_vfs_error err = inq_vfs_read_alloc(vfs, path, &base->raw, &base->raw_len);
    if (err == INQ_VFS_ERR_NOT_FOUND)
        return true;
    if (err == INQ_VFS_OK &&
        inq_lp2_parse(base->raw, base->raw_len, true, &base->lp2) == INQ_FMT_OK) {
        base->loaded = true;
        return true;
    }
    inq_lp2_free(&base->lp2);
    free(base->raw);
    *base = (struct inq_world_lp2_layer){0};
    return false;
}

static void world_init_ui_and_base_lp2(struct inq_world *w)
{
    char portrait_path[INQ_VFS_PATH_MAX];
    w->has_ui_gfx = load_asset(w->vfs, inq_player_class_ui_gfx(w->player_class),
                               ASSET_GFX, &w->ui_gfx);
    inq_player_class_portrait_path(w->player_class, w->portrait_index, false,
                                  portrait_path, sizeof portrait_path);
    w->has_portrait = has_valid_tga(w->vfs, portrait_path);
    w->has_font_main = load_asset(w->vfs, "local/fnt/nosferatu.bfi", ASSET_FONT, &w->font_main);
    w->has_font_small = load_asset(w->vfs, "local/fnt/nosferatus.bfi", ASSET_FONT, &w->font_small);
    (void)load_player_base_lp2(w->vfs, w->player_class, &w->lp2_layers[0]);
}

bool inq_world_init(struct inq_world *w, const char *gamedata_dir,
                    const char *level_name, bool has_spawn_override,
                    int32_t spawn_x, int32_t spawn_y, uint32_t vw, uint32_t vh)
{
    const struct inq_world_create_opts opts = {
        .level_name = level_name,
        .player_class = INQ_CLASS_PALADIN,
        .portrait_index = 0u,
        .difficulty = 1u,
        .has_spawn_override = has_spawn_override,
        .spawn_x = spawn_x,
        .spawn_y = spawn_y
    };
    return inq_world_init_ex(w, gamedata_dir, &opts, vw, vh);
}

bool inq_world_init_ex(struct inq_world *w, const char *gamedata_dir,
                       const struct inq_world_create_opts *opts, uint32_t vw, uint32_t vh)
{
    if (!w || !gamedata_dir || !gamedata_dir[0])
        return false;
    const struct inq_world_create_opts defaults = {
        .player_class = INQ_CLASS_PALADIN,
        .difficulty = 1u
    };
    if (!opts)
        opts = &defaults;
    if ((unsigned)opts->player_class >= INQ_CLASS_COUNT ||
        (unsigned int)opts->lang > INQ_LANG_ES ||
        opts->portrait_index >= 4u || opts->difficulty > 2u ||
        (opts->magic_school_mask & ~0x3fu) != 0u ||
        (opts->player_name != NULL &&
         !inq_world_valid_player_name(opts->player_name, sizeof(w->player_name)))) {
        memset(w, 0, sizeof(*w));
        return false;
    }
    const char *level_name = opts->level_name;
    if (!level_name || !level_name[0])
        level_name = "hillbrandt";
    char init_level[sizeof(w->level_name)];
    if (!inq_world_valid_level_name(level_name, sizeof(init_level))) {
        memset(w, 0, sizeof(*w));
        return false;
    }
    copy_slice(init_level, sizeof(init_level), level_name, strlen(level_name));
    lower_string(init_level);

    if (!world_init_vfs_and_dbs(w, gamedata_dir, opts->player_class, opts->portrait_index,
                                opts->difficulty, opts->player_name, opts->lang))
        goto fail;
    if (!init_player_items(w))
        goto fail;
    for (size_t i = 0u; i < inq_world_class_skill_count(w); ++i) {
        const char *key = inq_world_class_skill_key(w, i);
        if (key && (strcmp(key, "traps") == 0 ||
                    (w->player_class != INQ_CLASS_THIEF && strcmp(key, "lockpicking") == 0)))
            continue;
        if (!key || !write_dlg_var(w, "$skill", key, 1))
            goto fail;
    }
    w->smooth_camera_enabled = false;
    w->camera_lookahead_enabled = false;
    w->world_subpan_enabled = false;
    w->cached_anim_src = UINT8_MAX;
    w->player_anim_mode = INQ_PANIM_IDLE;
    if (opts->has_custom_stats) {
        if (opts->str < 1 || opts->str > 99 || opts->dex < 1 || opts->dex > 99 ||
            opts->con < 1 || opts->con > 99 || opts->intel < 1 || opts->intel > 99 ||
            opts->cha < 1 || opts->cha > 99)
            goto fail;
        inq_world_combat_calc_max_vitals(w->player_class, w->level,
                                         opts->str, opts->dex, opts->con, opts->intel,
                                         &w->max_hp, &w->max_stamina, &w->max_mana);
        w->hp = w->max_hp;
        w->stamina = w->max_stamina;
        w->mana = w->max_mana;
        w->str = opts->str;
        w->dex = opts->dex;
        w->con = opts->con;
        w->intel = opts->intel;
        w->cha = opts->cha;
    }
    if (opts->magic_school_mask != 0u) {
        for (uint8_t s = 0u; s < 6u; ++s) {
            if ((opts->magic_school_mask & (uint8_t)(1u << s)) != 0u &&
                !inq_world_learn_magic_school(w, (enum inq_magic_school)s))
                goto fail;
        }
        w->log_count = 0u;
        w->log_seq = 0u;
        w->audio_cue_head = 0u;
        w->audio_cue_count = 0u;
    }
    char *first_script = NULL;
    uint8_t start_act = 0u;
    if (!load_level_content(w, init_level, opts->has_spawn_override,
                            opts->spawn_x, opts->spawn_y, vw, vh, true, true,
                            &first_script, &start_act))
        goto fail;
    run_level_first_script(w, init_level, first_script, start_act, vw, vh);
    free(first_script);
    world_init_ui_and_base_lp2(w);
    if (w->lp2_layers[0].loaded) {
        struct inq_world_lp2_layer staged[3];
        if (inq_world_combat_stage_player_lp2(w->vfs, w->has_itm_db ? &w->itm_db : NULL,
                                             w->player_class,
                                             (const char (*)[64])w->equip, staged))
            inq_world_combat_commit_player_lp2(w, staged);
        inq_world_combat_reload_extra_lp2(w);
    }
    inq_world_ensure_player_sprite(w);
    return true;

fail:
    inq_world_destroy(w);
    return false;
}

bool inq_world_init_from_save(struct inq_world *w, const char *gamedata_dir,
                              const struct inq_world_save *save,
                              uint32_t vw, uint32_t vh)
{
    return inq_world_init_from_save_lang(w, gamedata_dir, save, INQ_LANG_EN, vw, vh);
}

bool inq_world_init_from_save_lang(struct inq_world *w, const char *gamedata_dir,
                                   const struct inq_world_save *save,
                                   enum inq_lang lang, uint32_t vw, uint32_t vh)
{
    if (!w || !gamedata_dir || !gamedata_dir[0] || !save ||
        save->player_class >= INQ_CLASS_COUNT ||
        (unsigned int)lang > INQ_LANG_ES ||
        save->portrait_index >= 4u || save->difficulty > 2u ||
        !inq_world_valid_player_name(save->player_name, sizeof(save->player_name)) ||
        !inq_world_valid_level_name(save->level_name, sizeof(save->level_name)) ||
        strlen(save->level_name) >= sizeof(w->level_name))
        return false;

    char init_level[sizeof(w->level_name)];
    copy_slice(init_level, sizeof(init_level), save->level_name, strlen(save->level_name));
    lower_string(init_level);

    if (!world_init_vfs_and_dbs(w, gamedata_dir, (enum inq_player_class)save->player_class,
                                save->portrait_index, save->difficulty, save->player_name, lang))
        goto fail;
    if (!level_gfx_exists(w->vfs, init_level))
        goto fail;
    world_init_ui_and_base_lp2(w);
    if (!inq_world_save_restore(w, save, vw, vh))
        goto fail;
    return true;

fail:
    inq_world_destroy(w);
    return false;
}

void inq_world_destroy(struct inq_world *w)
{
    if (!w)
        return;
    inq_world_dialogue_close(w);
    while (w->npc_dialogue_actions) {
        struct npc_dialogue_actions *entry = w->npc_dialogue_actions;
        w->npc_dialogue_actions = entry->next;
        inq_dlg_free(&entry->tree);
        free(entry);
    }
    inq_world_combat_free_data(w);
    if (w->has_quest_db)
        inq_quests_free(&w->quest_db);
    if (w->has_note_db)
        inq_notes_free(&w->note_db);
    free(w->quests);
    free(w->notes);
    w->player_rgba = NULL;
    for (size_t i = 0u; i < INQ_PLAYER_SPRITE_LRU_CAP; ++i)
        free(w->player_lru[i].rgba);
    free(w->lp2_zbuf);
    free(w->lp2_tmp_rgba);
    free(w->lp2_tmp_z);
    for (size_t i = 0u; i < sizeof(w->cursor_anis) / sizeof(w->cursor_anis[0]); ++i) {
        if (w->cursor_ani_loaded[i])
            inq_ani_free(&w->cursor_anis[i]);
    }
    if (w->fg_scratch && w->fg_scratch_free)
        w->fg_scratch_free(w->fg_scratch);
    w->fg_scratch = NULL;
    w->fg_scratch_free = NULL;
    if (w->prewarm_worker && w->prewarm_worker_free)
        w->prewarm_worker_free(w->prewarm_worker);
    w->prewarm_worker = NULL;
    w->prewarm_worker_free = NULL;
    for (size_t i = 0; i < INQ_WORLD_MAX_LP2_LAYERS; ++i) {
        inq_lp2_free(&w->lp2_layers[i].lp2);
        free(w->lp2_layers[i].raw);
    }
    inq_world_combat_free_player_lp2_extras(w);
    free_level_content(w);
    free(w->script_flag_hash);
    w->script_flag_hash = NULL;
    w->script_flag_hash_cap = 0u;
    w->script_flag_hash_count = 0u;
    free(w->script_flags);
    free(w->level_deltas);
    inq_bfi_free(&w->font_main);
    inq_bfi_free(&w->font_small);
    inq_lgfx_free(&w->ui_gfx);
    inq_lgfx_free(&w->worldmap_gfx);
    inq_lgfx_free(&w->automap_back_gfx);
    inq_lgfx_free(&w->automap_player_gfx);
    inq_lgfx_free(&w->act_gfx);
    inq_ui_strings_free(&w->ui_strings);
    inq_img_cache_destroy(w->img_cache);
    inq_vfs_destroy(w->vfs);
    memset(w, 0, sizeof(*w));
}

static const struct inq_item_def *inv_item_def(const struct inq_world *w,
                                              const struct inq_world_inv_item *item)
{
    return w->has_itm_db ? inq_itm_find(&w->itm_db, item->item_id) : NULL;
}

uint32_t inq_world_inv_unidentified_count(const struct inq_world_inv_item *item)
{
    if (!item || item->count == 0u)
        return 0u;
    uint32_t u = item->unidentified_count;
    if (u == 0u && item->unidentified)
        u = item->count;
    return u > item->count ? item->count : u;
}

uint32_t inq_world_inv_worn_unid_count(const struct inq_world_inv_item *item)
{
    if (!item || item->count == 0u || item->max_durability <= 0)
        return 0u;
    const uint32_t u = inq_world_inv_unidentified_count(item);
    if (u == 0u)
        return 0u;
    if (item->worn_unid_count > 0u)
        return item->worn_unid_durability < item->max_durability
            ? (item->worn_unid_count > u ? u : item->worn_unid_count) : 0u;
    if (item->worn_count == 0u && item->durability < item->max_durability)
        return u;
    return 0u;
}

uint32_t inq_world_inv_worn_id_count(const struct inq_world_inv_item *item)
{
    if (!item || item->count == 0u || item->max_durability <= 0)
        return 0u;
    const uint32_t id_cap = item->count - inq_world_inv_unidentified_count(item);
    const uint32_t wu = inq_world_inv_worn_unid_count(item);
    if (id_cap == 0u || item->durability >= item->max_durability)
        return 0u;
    if (item->worn_count == 0u && wu == 0u)
        return id_cap;
    if (item->worn_count <= wu)
        return 0u;
    const uint32_t wid = item->worn_count - wu;
    return wid > id_cap ? id_cap : wid;
}

uint32_t inq_world_inv_worn_count(const struct inq_world_inv_item *item)
{
    return inq_world_inv_worn_id_count(item) + inq_world_inv_worn_unid_count(item);
}

static uint32_t worn_pool_remainder(uint32_t n, int32_t q, uint32_t r, int32_t max_dur)
{
    return q < max_dur - 1 && r < n ? r : 0u;
}

int32_t inq_world_inv_next_worn_durability(const struct inq_world_inv_item *item)
{
    if (!item || item->max_durability <= 0)
        return 0;
    const uint32_t worn = inq_world_inv_worn_id_count(item);
    if (worn == 0u)
        return item->max_durability;
    const int32_t q = clamp_coord(item->durability, 0, item->max_durability - 1);
    return q + (worn_pool_remainder(worn, q, item->durability_rem,
                                    item->max_durability) > 0u ? 1 : 0);
}

int32_t inq_world_inv_min_worn_durability(const struct inq_world_inv_item *item, uint32_t count)
{
    if (!item || item->max_durability <= 0)
        return 0;
    const uint32_t worn = inq_world_inv_worn_id_count(item);
    if (worn == 0u || count == 0u)
        return item->max_durability;
    const uint32_t take = count < worn ? count : worn;
    const int32_t q = clamp_coord(item->durability, 0, item->max_durability - 1);
    const uint32_t rem = worn_pool_remainder(worn, q, item->durability_rem,
                                             item->max_durability);
    return (rem > 0u && take <= rem) ? q + 1 : q;
}

static void worn_pool_push(uint32_t cur_n, int32_t cur_q, uint32_t cur_r,
                           int32_t add_dur, int32_t max_dur,
                           uint32_t *out_n, int32_t *out_q, uint32_t *out_r)
{
    add_dur = clamp_coord(add_dur, 0, max_dur - 1);
    if (cur_n == 0u) {
        *out_n = 1u;
        *out_q = add_dur;
        *out_r = 0u;
        return;
    }
    cur_q = clamp_coord(cur_q, 0, max_dur - 1);
    cur_r = worn_pool_remainder(cur_n, cur_q, cur_r, max_dur);

    const uint64_t next_n = (uint64_t)cur_n + 1u;
    const uint64_t sum = (uint64_t)(uint32_t)cur_q * cur_n + cur_r + (uint32_t)add_dur;
    *out_n = (uint32_t)next_n;
    *out_q = (int32_t)(sum / next_n);
    *out_r = (uint32_t)(sum % next_n);
}

static void worn_pool_merge(uint32_t n1, int32_t q1, uint32_t r1,
                            uint32_t n2, int32_t q2, uint32_t r2, int32_t max_dur,
                            uint32_t *out_n, int32_t *out_q, uint32_t *out_r)
{
    q1 = clamp_coord(q1, 0, max_dur - 1);
    q2 = clamp_coord(q2, 0, max_dur - 1);
    r1 = worn_pool_remainder(n1, q1, r1, max_dur);
    r2 = worn_pool_remainder(n2, q2, r2, max_dur);
    if (n1 == 0u) {
        *out_n = n2;
        *out_q = q2;
        *out_r = r2;
    } else if (n2 == 0u) {
        *out_n = n1;
        *out_q = q1;
        *out_r = r1;
    } else {
        const uint64_t total_n = (uint64_t)n1 + n2;
        const uint64_t sum = (uint64_t)(uint32_t)q1 * n1 + r1 +
                             (uint64_t)(uint32_t)q2 * n2 + r2;
        *out_n = (uint32_t)total_n;
        *out_q = (int32_t)(sum / total_n);
        *out_r = (uint32_t)(sum % total_n);
    }
}

static uint32_t inv_identified_count(const struct inq_world_inv_item *item)
{
    return item->count - inq_world_inv_unidentified_count(item);
}

static void sync_inv_item_meta(const struct inq_world *w, struct inq_world_inv_item *item)
{
    const struct inq_item_def *def = inv_item_def(w, item);
    if (def)
        item->max_durability = def->max_durability;

    char item_lower[sizeof(w->script_flags[0].name)];
    const bool has_key = lower_copy_token(item->item_id, item_lower, sizeof item_lower);
    int32_t uid = has_key && has_script_var(w, "$inv_uid", item_lower)
        ? get_script_var(w, "$inv_uid", item_lower) : 0;
    item->unidentified_count = uid > 0
        ? ((uint32_t)uid > item->count ? item->count : (uint32_t)uid) : 0u;
    item->unidentified = item->unidentified_count > 0u;
    const uint32_t u = item->unidentified_count;
    const uint32_t id_cap = item->count - u;
    const int32_t max_dur = item->max_durability;
    if (max_dur <= 0) {
        item->worn_count = 0u;
        item->durability = 0;
        item->durability_rem = 0u;
        item->worn_unid_count = 0u;
        item->worn_unid_durability = 0;
        item->worn_unid_rem = 0u;
        return;
    }

    const int32_t v_id = has_key ? get_script_var(w, "$inv_dur", item_lower) : 0;
    const int32_t wu_var = u > 0u && has_key ? get_script_var(w, "$inv_wu", item_lower) : 0;
    uint32_t w_unid = wu_var > 0 ? ((uint32_t)wu_var > u ? u : (uint32_t)wu_var) : 0u;
    const int32_t v_unid = w_unid > 0u && has_key ? get_script_var(w, "$inv_wud", item_lower) : 0;
    /* Legacy saves stored the combined worn count in $inv_w. */
    const bool legacy_shared_pool = v_unid <= 0 && wu_var > 0;
    uint32_t w_id = 0u;
    int32_t q_id = max_dur;
    uint32_t r_id = 0u;
    int32_t q_unid = max_dur;
    uint32_t r_unid = 0u;
    if (legacy_shared_pool) {
        if (v_id <= 0) {
            w_unid = 0u;
        } else {
            const int32_t q = clamp_coord(v_id - 1, 0, max_dur - 1);
            const int32_t w_var = id_cap > 0u && has_key ? get_script_var(w, "$inv_w", item_lower) : 0;
            if (id_cap > 0u && w_var > 0) {
                w_id = (uint32_t)w_var > w_unid ? (uint32_t)w_var - w_unid : 0u;
                if (w_id > id_cap)
                    w_id = id_cap;
            }
            const uint32_t w_total = w_id + w_unid;
            const int32_t dr = has_key ? get_script_var(w, "$inv_dr", item_lower) : 0;
            const uint32_t rem = worn_pool_remainder(w_total, q, dr > 0 ? (uint32_t)dr : 0u, max_dur);
            const uint32_t give_id = rem < w_id ? rem : w_id;
            const uint32_t give_unid = rem - give_id;
            if (w_id > 0u) {
                if (give_id == w_id) {
                    q_id = q + 1;
                    r_id = 0u;
                } else {
                    q_id = q;
                    r_id = give_id;
                }
            }
            if (w_unid > 0u) {
                q_unid = q;
                r_unid = give_unid;
            }
        }
    } else {
        if (w_unid > 0u && v_unid > 0) {
            q_unid = clamp_coord(v_unid - 1, 0, max_dur - 1);
            const int32_t wur = get_script_var(w, "$inv_wur", item_lower);
            r_unid = worn_pool_remainder(w_unid, q_unid, wur > 0 ? (uint32_t)wur : 0u, max_dur);
        } else {
            w_unid = 0u;
        }

        const int32_t w_var = id_cap > 0u && has_key ? get_script_var(w, "$inv_w", item_lower) : 0;
        if (v_id > 0 && id_cap > 0u) {
            if (w_var > 0) {
                w_id = (uint32_t)w_var;
            } else if (w_unid == 0u) {
                w_id = id_cap;
            }
            if (w_id > id_cap)
                w_id = id_cap;
        }
        if (w_id > 0u) {
            q_id = clamp_coord(v_id - 1, 0, max_dur - 1);
            const int32_t dr = get_script_var(w, "$inv_dr", item_lower);
            r_id = worn_pool_remainder(w_id, q_id, dr > 0 ? (uint32_t)dr : 0u, max_dur);
        }
    }

    item->worn_count = w_id + w_unid;
    item->durability = w_id > 0u ? q_id : q_unid;
    item->durability_rem = r_id;
    item->worn_unid_count = w_unid;
    item->worn_unid_durability = q_unid;
    item->worn_unid_rem = r_unid;
}

void inq_world_clear_inv_item_meta(struct inq_world *w, const char *item_id)
{
    if (!w || !item_id || !item_id[0])
        return;
    char item_lower[sizeof(w->script_flags[0].name)];
    if (!lower_copy_token(item_id, item_lower, sizeof item_lower))
        return;
    if (has_script_var(w, "$inv_dur", item_lower))
        set_script_var(w, "$inv_dur", item_lower, 0);
    if (has_script_var(w, "$inv_w", item_lower))
        set_script_var(w, "$inv_w", item_lower, 0);
    if (has_script_var(w, "$inv_dr", item_lower))
        set_script_var(w, "$inv_dr", item_lower, 0);
    if (has_script_var(w, "$inv_wu", item_lower))
        set_script_var(w, "$inv_wu", item_lower, 0);
    if (has_script_var(w, "$inv_uid", item_lower))
        set_script_var(w, "$inv_uid", item_lower, 0);
    if (has_script_var(w, "$inv_wud", item_lower))
        set_script_var(w, "$inv_wud", item_lower, 0);
    if (has_script_var(w, "$inv_wur", item_lower))
        set_script_var(w, "$inv_wur", item_lower, 0);
}

bool inq_world_equip_durability_reserve(struct inq_world *w)
{
    return w && reserve_script_vars(w, 10u);
}

bool inq_world_get_equip_durability(const struct inq_world *w, enum inq_equip_slot slot,
                                    int32_t *out_durability, int32_t *out_max_durability)
{
    if (out_durability)
        *out_durability = 0;
    if (out_max_durability)
        *out_max_durability = 0;
    if (!w || (unsigned)slot >= INQ_EQUIP_COUNT || !w->equip[slot][0])
        return false;
    const struct inq_item_def *def = w->has_itm_db ? inq_itm_find(&w->itm_db, w->equip[slot]) : NULL;
    int32_t max_dur = def ? def->max_durability : 0;
    if (slot == INQ_EQUIP_WEAPON || slot == INQ_EQUIP_SHIELD) {
        size_t hand = (size_t)(slot - INQ_EQUIP_WEAPON);
        size_t set = w->active_weapon_set;
        if (set < 3u && w->weapon_set_max_dur[set][hand] > 0 &&
            strcmp(w->equip[slot], w->weapon_set_equip[set][hand]) == 0)
            max_dur = w->weapon_set_max_dur[set][hand];
    }
    if (out_max_durability)
        *out_max_durability = max_dur;
    if (out_durability)
        *out_durability = max_dur;
    if (max_dur <= 0)
        return false;
    char slot_key[2] = { (char)('0' + (int)slot), '\0' };
    int32_t v = has_script_var(w, "$eq_dur", slot_key) ? get_script_var(w, "$eq_dur", slot_key) : 0;
    if (v <= 0)
        return false;
    int32_t dur = clamp_coord(v - 1, 0, max_dur - 1);
    if (out_durability)
        *out_durability = dur;
    return true;
}

static void sync_active_weapon_set(struct inq_world *w)
{
    size_t set = w->active_weapon_set;
    for (size_t hand = 0; hand < 2u; ++hand) {
        enum inq_equip_slot slot = (enum inq_equip_slot)(INQ_EQUIP_WEAPON + hand);
        int32_t dur = 0, max_dur = 0;
        if (!inq_world_get_equip_durability(w, slot, &dur, &max_dur))
            dur = max_dur = 0;
        w->weapon_set_dur[set][hand] = dur;
        w->weapon_set_max_dur[set][hand] = max_dur;
        memcpy(w->weapon_set_equip[set][hand], w->equip[slot], sizeof w->equip[slot]);
    }
}

bool inq_world_set_equip_durability(struct inq_world *w, enum inq_equip_slot slot,
                                    int32_t durability, int32_t max_durability)
{
    if (!w || (unsigned)slot >= INQ_EQUIP_COUNT)
        return false;
    if (!w->equip[slot][0] && max_durability > 0)
        return false;
    char slot_key[2] = { (char)('0' + (int)slot), '\0' };
    bool need_dur = max_durability > 0 && durability < max_durability &&
                    !has_script_var(w, "$eq_dur", slot_key);
    bool need_max = max_durability > 0 && !has_script_var(w, "$eq_max", slot_key);
    size_t need = (size_t)need_dur + (size_t)need_max;
    if (need > 0u && !reserve_script_vars(w, need))
        return false;
    if (max_durability <= 0 || durability >= max_durability) {
        if (has_script_var(w, "$eq_dur", slot_key))
            set_script_var(w, "$eq_dur", slot_key, 0);
        if (max_durability > 0) {
            if (!write_dlg_var(w, "$eq_max", slot_key, max_durability))
                return false;
        } else
            remove_script_var(w, "$eq_max", slot_key);
    } else {
        durability = clamp_coord(durability, 0, max_durability - 1);
        if (!write_dlg_var(w, "$eq_dur", slot_key, durability + 1))
            return false;
        if (!write_dlg_var(w, "$eq_max", slot_key, max_durability))
            return false;
    }
    if (slot == INQ_EQUIP_WEAPON || slot == INQ_EQUIP_SHIELD) {
        size_t set = w->active_weapon_set;
        size_t hand = (size_t)(slot - INQ_EQUIP_WEAPON);
        memcpy(w->weapon_set_equip[set][hand], w->equip[slot], sizeof w->equip[slot]);
        w->weapon_set_max_dur[set][hand] = max_durability > 0 ? max_durability : 0;
        sync_active_weapon_set(w);
    }
    return true;
}

bool inq_world_set_weapon_set(struct inq_world *w, uint8_t set_idx)
{
    if (!w || set_idx >= 3u)
        return false;
    uint8_t previous = w->active_weapon_set;
    if (set_idx == previous)
        return true;
    size_t need = 0u;
    for (size_t hand = 0u; hand < 2u; ++hand) {
        char slot_key[2] = { (char)('0' + INQ_EQUIP_WEAPON + (int)hand), '\0' };
        int32_t max_dur = w->weapon_set_max_dur[set_idx][hand];
        need += (size_t)(max_dur > 0 && w->weapon_set_dur[set_idx][hand] < max_dur &&
                         !has_script_var(w, "$eq_dur", slot_key));
        need += (size_t)(max_dur > 0 && !has_script_var(w, "$eq_max", slot_key));
    }
    if (need > 0u && !reserve_script_vars(w, need))
        return false;

    sync_active_weapon_set(w);
    int32_t dur[2], max_dur[2];
    memcpy(dur, w->weapon_set_dur[set_idx], sizeof dur);
    memcpy(max_dur, w->weapon_set_max_dur[set_idx], sizeof max_dur);
    w->active_weapon_set = set_idx;
    memcpy(&w->equip[INQ_EQUIP_WEAPON], w->weapon_set_equip[set_idx],
           sizeof w->weapon_set_equip[set_idx]);
    if (!inq_world_combat_reload_player_lp2(w)) {
        w->active_weapon_set = previous;
        memcpy(&w->equip[INQ_EQUIP_WEAPON], w->weapon_set_equip[previous],
               sizeof w->weapon_set_equip[previous]);
        return false;
    }
    if (!w->vfs || !w->lp2_layers[0].loaded)
        inq_world_combat_reload_extra_lp2(w);
    for (size_t hand = 0; hand < 2u; ++hand)
        (void)inq_world_set_equip_durability(w, (enum inq_equip_slot)(INQ_EQUIP_WEAPON + hand),
                                            dur[hand], max_dur[hand]);
    static const char *const labels[] = {"Weapon set 1", "Weapon set 2", "Weapon set 3"};
    inq_world_push_audio_cue(w, INQ_SFX_EQUIP, 0u, NULL);
    inq_world_push_log(w, labels[set_idx]);
    return true;
}

bool inq_world_cycle_weapon_set(struct inq_world *w)
{
    return w && inq_world_set_weapon_set(w, (uint8_t)((w->active_weapon_set + 1u) % 3u));
}

bool inq_world_wear_equip_slot(struct inq_world *w, enum inq_equip_slot slot, int32_t amount)
{
    if (!w || (unsigned)slot >= INQ_EQUIP_COUNT || amount <= 0 || !w->equip[slot][0])
        return false;
    int32_t dur = 0, max_dur = 0;
    (void)inq_world_get_equip_durability(w, slot, &dur, &max_dur);
    if (max_dur <= 0 || dur <= 0)
        return false;
    const int32_t next = clamp_coord((int64_t)dur - amount, 0, max_dur - 1);
    if (!inq_world_set_equip_durability(w, slot, next, max_dur))
        return false;
    if (next == 0) {
        const struct inq_item_def *def = w->has_itm_db ? inq_itm_find(&w->itm_db, w->equip[slot]) : NULL;
        const char *name = def ? def->vis_name : NULL;
        const char *label = name && name[0] ? name : w->equip[slot];
        char line[INQ_WORLD_LOG_LINE_MAX];
        snprintf(line, sizeof line, "Broken: %.48s", label);
        inq_world_push_log(w, line);
    }
    return true;
}

const char *inq_world_item_unidentified_label(const struct inq_world *w, const char *item_id)
{
    static const char *const unid_by_type[] = {
        "Unidentified Armor",  "Unidentified Shield", "Unidentified Weapon",
        "Unidentified Potion", "Unidentified Seal",   "Unidentified Ammo",
        "Unidentified Key",    "Unidentified Helm",   "Unidentified Boots",
        "Unidentified Gloves", "Unidentified Amulet", "Unidentified Ring",
        "Unidentified Belt",   "Unidentified Gold",   "Unidentified Item",
        "Unidentified Tome",   "Unidentified Scroll"
    };
    if (w && w->has_itm_db && item_id && item_id[0]) {
        const struct inq_item_def *def = inq_itm_find(&w->itm_db, item_id);
        if (def && def->type < sizeof unid_by_type / sizeof unid_by_type[0])
            return unid_by_type[def->type];
    }
    return "Unidentified Item";
}

static int32_t inv_max_durability(const struct inq_world *w,
                                  const struct inq_world_inv_item *item);
static bool set_inv_worn_pools(struct inq_world *w, size_t inv_idx,
                               uint32_t w_id, int32_t q_id, uint32_t r_id,
                               uint32_t w_unid, int32_t q_unid, uint32_t r_unid);
static void extract_inv_pools(const struct inq_world_inv_item *item, int32_t max_dur,
                              uint32_t *out_wid, int32_t *out_qid, uint32_t *out_rid,
                              uint32_t *out_wu, int32_t *out_qu, uint32_t *out_ru);

bool inq_world_add_inventory(struct inq_world *w, const char *item_id,
                             const char *vis_name, uint32_t count)
{
    if (!w || !item_id || !item_id[0])
        return false;
    size_t len = strlen(item_id);
    if (len >= sizeof(w->inventory[0].item_id))
        return false;
    count = count ? count : 1u;
    for (size_t i = 0; i < w->inventory_count; ++i) {
        struct inq_world_inv_item *item = &w->inventory[i];
        if (slice_equal(item_id, len, item->item_id)) {
            if (count > UINT32_MAX - item->count)
                return false;
            const int32_t max_dur = inv_max_durability(w, item);
            uint32_t wid = 0u, rid = 0u, wu = 0u, ru = 0u;
            int32_t qid = max_dur, qu = max_dur;
            if (max_dur > 0)
                extract_inv_pools(item, max_dur, &wid, &qid, &rid, &wu, &qu, &ru);
            if (wid > 0u || wu > 0u) {
                if (!set_inv_worn_pools(w, i, wid, qid, rid, wu, qu, ru))
                    return false;
            }
            item->unidentified_count = inq_world_inv_unidentified_count(item);
            item->count += count;
            return true;
        }
    }
    if (w->inventory_count >= INQ_WORLD_MAX_INVENTORY)
        return false;
    struct inq_world_inv_item *item = &w->inventory[w->inventory_count++];
    *item = (struct inq_world_inv_item){ .bag_x = -1, .bag_y = -1 };
    if (!vis_name || !vis_name[0])
        vis_name = item_id;
    copy_slice(item->item_id, sizeof(item->item_id), item_id, len);
    copy_slice(item->vis_name, sizeof(item->vis_name), vis_name, strlen(vis_name));
    item->count = count;
    const struct inq_item_def *def = inv_item_def(w, item);
    if (def) {
        item->max_durability = def->max_durability;
        item->durability = def->max_durability;
        item->worn_unid_durability = def->max_durability;
    }
    inq_world_clear_inv_item_meta(w, item->item_id);
    return true;
}

static int32_t inv_max_durability(const struct inq_world *w,
                                  const struct inq_world_inv_item *item)
{
    if (item->max_durability > 0)
        return item->max_durability;
    const struct inq_item_def *def = inv_item_def(w, item);
    return def ? def->max_durability : 0;
}

static const char *const inv_id_pool_keys[] = { "$inv_w", "$inv_dur", "$inv_dr" };
static const char *const inv_unid_pool_keys[] = { "$inv_wu", "$inv_wud", "$inv_wur" };

static size_t inv_pool_missing_keys(const struct inq_world *w, const char *item_lower,
                                    const char *const keys[], uint32_t n, uint32_t r)
{
    size_t need = 0u;
    if (n > 0u) {
        const size_t key_count = r > 0u ? 3u : 2u;
        for (size_t i = 0u; i < key_count; ++i)
            if (!has_script_var(w, keys[i], item_lower))
                ++need;
    }
    return need;
}

static void write_inv_pool_meta(struct inq_world *w, const char *item_lower,
                                const char *const keys[], uint32_t n, int32_t q,
                                uint32_t r, bool existing_only)
{
    const int32_t values[] = { (int32_t)n, n > 0u ? q + 1 : 0, (int32_t)r };
    for (size_t i = 0u; i < sizeof values / sizeof values[0]; ++i) {
        if ((!existing_only && values[i] > 0) || has_script_var(w, keys[i], item_lower))
            set_script_var(w, keys[i], item_lower, values[i]);
    }
}

static bool set_inv_worn_pools(struct inq_world *w, size_t inv_idx,
                               uint32_t w_id, int32_t q_id, uint32_t r_id,
                               uint32_t w_unid, int32_t q_unid, uint32_t r_unid)
{
    if (!w || inv_idx >= w->inventory_count)
        return false;
    struct inq_world_inv_item *item = &w->inventory[inv_idx];
    const int32_t max_dur = inv_max_durability(w, item);
    char item_lower[sizeof(w->script_flags[0].name)];
    if (max_dur <= 0 || !lower_copy_token(item->item_id, item_lower, sizeof item_lower))
        return false;

    const uint32_t u = inq_world_inv_unidentified_count(item);
    const uint32_t id_cap = item->count - u;
    if (w_id == 0u || q_id >= max_dur) {
        w_id = 0u;
        q_id = max_dur;
        r_id = 0u;
    } else {
        if (w_id > id_cap)
            return false;
        q_id = clamp_coord(q_id, 0, max_dur - 1);
        r_id = worn_pool_remainder(w_id, q_id, r_id, max_dur);
    }
    if (w_unid == 0u || q_unid >= max_dur) {
        w_unid = 0u;
        q_unid = max_dur;
        r_unid = 0u;
    } else {
        if (w_unid > u)
            return false;
        q_unid = clamp_coord(q_unid, 0, max_dur - 1);
        r_unid = worn_pool_remainder(w_unid, q_unid, r_unid, max_dur);
    }
    if ((uint64_t)w_id + w_unid > (uint64_t)INT32_MAX)
        return false;

    const size_t need = inv_pool_missing_keys(w, item_lower, inv_id_pool_keys, w_id, r_id) +
                        inv_pool_missing_keys(w, item_lower, inv_unid_pool_keys, w_unid, r_unid);
    if (need > 0u && !reserve_script_vars(w, need))
        return false;
    write_inv_pool_meta(w, item_lower, inv_id_pool_keys, w_id, q_id, r_id, false);
    write_inv_pool_meta(w, item_lower, inv_unid_pool_keys, w_unid, q_unid, r_unid, false);

    item->max_durability = max_dur;
    item->worn_count = w_id + w_unid;
    item->durability = w_id > 0u ? q_id : q_unid;
    item->durability_rem = r_id;
    item->worn_unid_count = w_unid;
    item->worn_unid_durability = q_unid;
    item->worn_unid_rem = r_unid;
    return true;
}

static void extract_inv_pools(const struct inq_world_inv_item *item, int32_t max_dur,
                              uint32_t *out_wid, int32_t *out_qid, uint32_t *out_rid,
                              uint32_t *out_wu, int32_t *out_qu, uint32_t *out_ru)
{
    *out_wid = inq_world_inv_worn_id_count(item);
    *out_wu = inq_world_inv_worn_unid_count(item);
    *out_qid = *out_wid > 0u ? item->durability : max_dur;
    *out_rid = *out_wid > 0u ? item->durability_rem : 0u;
    *out_qu = max_dur;
    *out_ru = 0u;
    if (*out_wu > 0u) {
        if (item->worn_unid_count > 0u) {
            *out_qu = item->worn_unid_durability;
            *out_ru = item->worn_unid_rem;
        } else {
            *out_qu = item->durability;
        }
    }
}

bool inq_world_set_inv_id_worn_pool(struct inq_world *w, size_t inv_idx,
                                     uint32_t worn_id_count, int32_t durability,
                                     uint32_t durability_rem)
{
    if (!w || inv_idx >= w->inventory_count)
        return false;
    const struct inq_world_inv_item *item = &w->inventory[inv_idx];
    uint32_t wid, rid, wu, ru;
    int32_t qid, qu;
    extract_inv_pools(item, inv_max_durability(w, item), &wid, &qid, &rid, &wu, &qu, &ru);
    return set_inv_worn_pools(w, inv_idx, worn_id_count, durability, durability_rem, wu, qu, ru);
}

bool inq_world_restore_inv_worn_pools(struct inq_world *w, size_t inv_idx,
                                       const struct inq_world_inv_item *saved)
{
    if (!w || inv_idx >= w->inventory_count || !saved)
        return false;
    uint32_t wid, rid, wu, ru;
    int32_t qid, qu;
    extract_inv_pools(saved, saved->max_durability, &wid, &qid, &rid, &wu, &qu, &ru);
    return set_inv_worn_pools(w, inv_idx, wid, qid, rid, wu, qu, ru);
}

bool inq_world_set_inv_worn(struct inq_world *w, size_t inv_idx,
                            uint32_t worn_count, int32_t durability)
{
    if (!w || inv_idx >= w->inventory_count)
        return false;
    const struct inq_world_inv_item *item = &w->inventory[inv_idx];
    const int32_t max_dur = inv_max_durability(w, item);
    if (worn_count == 0u || durability >= max_dur)
        return set_inv_worn_pools(w, inv_idx, 0u, max_dur, 0u, 0u, max_dur, 0u);

    uint32_t wid, rid, wu, ru;
    int32_t qid, qu;
    extract_inv_pools(item, max_dur, &wid, &qid, &rid, &wu, &qu, &ru);
    if (wu > worn_count)
        wu = worn_count;
    return set_inv_worn_pools(w, inv_idx, worn_count - wu, durability, 0u, wu, qu, ru);
}

bool inq_world_push_inv_worn(struct inq_world *w, size_t inv_idx, int32_t durability)
{
    if (!w || inv_idx >= w->inventory_count)
        return false;
    const struct inq_world_inv_item *item = &w->inventory[inv_idx];
    const int32_t max_dur = inv_max_durability(w, item);
    uint32_t wid, rid, wu, ru;
    int32_t qid, qu;
    extract_inv_pools(item, max_dur, &wid, &qid, &rid, &wu, &qu, &ru);
    if (max_dur <= 0 || wid >= inv_identified_count(item) ||
        wid + wu >= (uint32_t)INT32_MAX)
        return false;

    worn_pool_push(wid, qid, rid, durability, max_dur, &wid, &qid, &rid);
    return set_inv_worn_pools(w, inv_idx, wid, qid, rid, wu, qu, ru);
}

bool inq_world_pop_inv_worn(struct inq_world *w, size_t inv_idx)
{
    if (!w || inv_idx >= w->inventory_count)
        return false;
    const struct inq_world_inv_item *item = &w->inventory[inv_idx];
    const int32_t max_dur = inv_max_durability(w, item);
    uint32_t wid, rid, wu, ru;
    int32_t qid, qu;
    extract_inv_pools(item, max_dur, &wid, &qid, &rid, &wu, &qu, &ru);
    if (wid == 0u)
        return false;

    qid = clamp_coord(qid, 0, max_dur - 1);
    rid = worn_pool_remainder(wid, qid, rid, max_dur);
    --wid;
    rid = wid > 0u && rid > 0u ? rid - 1u : 0u;
    return set_inv_worn_pools(w, inv_idx, wid, qid, rid, wu, qu, ru);
}

bool inq_world_set_inv_durability(struct inq_world *w, size_t inv_idx, int32_t durability)
{
    if (!w || inv_idx >= w->inventory_count)
        return false;
    const struct inq_world_inv_item *item = &w->inventory[inv_idx];
    const int32_t max_dur = inv_max_durability(w, item);
    if (durability >= max_dur)
        return set_inv_worn_pools(w, inv_idx, 0u, max_dur, 0u, 0u, max_dur, 0u);
    if (item->count == 0u)
        return false;

    const uint32_t u = inq_world_inv_unidentified_count(item);
    return set_inv_worn_pools(w, inv_idx, item->count - u, durability, 0u, u, durability, 0u);
}

bool inq_world_set_inv_unidentified(struct inq_world *w, size_t inv_idx, bool unidentified)
{
    if (!w || inv_idx >= w->inventory_count)
        return false;
    struct inq_world_inv_item *item = &w->inventory[inv_idx];
    if (unidentified && (item->count == 0u || item->count > (uint32_t)INT32_MAX))
        return false;
    char item_lower[sizeof(w->script_flags[0].name)];
    if (!lower_copy_token(item->item_id, item_lower, sizeof item_lower))
        return false;

    const int32_t max_dur = inv_max_durability(w, item);
    uint32_t m_n = 0u, m_r = 0u;
    int32_t m_q = max_dur;
    if (max_dur > 0) {
        uint32_t wid, rid, wu, ru;
        int32_t qid, qu;
        extract_inv_pools(item, max_dur, &wid, &qid, &rid, &wu, &qu, &ru);
        worn_pool_merge(wid, qid, rid, wu, qu, ru, max_dur, &m_n, &m_q, &m_r);
        if (m_n > (uint32_t)INT32_MAX)
            return false;
    }

    const bool has_uid = has_script_var(w, "$inv_uid", item_lower);
    const size_t need = (unidentified && !has_uid ? 1u : 0u) +
        inv_pool_missing_keys(w, item_lower, unidentified ? inv_unid_pool_keys : inv_id_pool_keys,
                              m_n, m_r);
    if (need > 0u && !reserve_script_vars(w, need))
        return false;

    const uint32_t target = unidentified ? item->count : 0u;
    if (unidentified || has_uid)
        set_script_var(w, "$inv_uid", item_lower, (int32_t)target);
    item->unidentified_count = target;
    item->unidentified = unidentified;
    if (max_dur > 0)
        (void)set_inv_worn_pools(w, inv_idx, unidentified ? 0u : m_n, m_q, m_r,
                                 unidentified ? m_n : 0u, m_q, m_r);
    return true;
}

enum inq_world_ui_action inq_world_take_ui_action(struct inq_world *w)
{
    if (!w)
        return INQ_WORLD_UI_NONE;
    enum inq_world_ui_action action = w->pending_ui_action;
    w->pending_ui_action = INQ_WORLD_UI_NONE;
    return action;
}

int32_t inq_world_skill_points(const struct inq_world *w)
{
    return w ? get_script_var(w, "$player", "skill_points") : 0;
}

bool inq_world_npc_in_custody(const struct inq_world *w, const char *npc_id)
{
    char id_lower[48];
    return w && resolve_npc_alias_key(w, "$ca:", npc_id, id_lower) &&
           get_script_var(w, "$custody", id_lower) != 0;
}

static bool world_has_any_party_flag(const struct inq_world *w)
{
    if (!w)
        return false;
    for (size_t i = 0u; i < w->script_flag_count; ++i) {
        const struct inq_world_script_var *var = &w->script_flags[i];
        if (var->value != 0 && strcmp(var->scope, "$party") == 0)
            return true;
    }
    return false;
}

static int32_t npc_party_status(const struct inq_world *w, const struct inq_world_npc *npc)
{
    if (!w || !npc || npc->is_summon || !world_has_any_party_flag(w))
        return 0;
    char id_lower[48];
    if (lower_copy_token(npc->id, id_lower, sizeof(id_lower)) &&
        has_script_var(w, "$party", id_lower))
        return get_script_var(w, "$party", id_lower);
    if (resolve_npc_alias_key(w, "$pa:", npc->id, id_lower) &&
        has_script_var(w, "$party", id_lower))
        return get_script_var(w, "$party", id_lower);
    if (npc->dialogue[0] && resolve_npc_alias_key(w, "$pa:", npc->dialogue, id_lower) &&
        has_script_var(w, "$party", id_lower))
        return get_script_var(w, "$party", id_lower);
    return 0;
}

bool inq_world_companion_joined(const struct inq_world *w, const char *npc_id)
{
    char id_lower[48];
    return w && resolve_npc_alias_key(w, "$pa:", npc_id, id_lower) &&
           get_script_var(w, "$party", id_lower) == 1;
}

static void format_ui_s1(char *out, size_t cap, const char *tpl, const char *arg)
{
    if (!out || cap == 0u)
        return;
    const char *a = arg ? arg : "";
    if (!tpl) {
        copy_slice(out, cap, a, strlen(a));
        return;
    }
    const char *slot = strstr(tpl, "%s");
    if (!slot) {
        copy_slice(out, cap, tpl, strlen(tpl));
        return;
    }

    copy_slice(out, cap, tpl, (size_t)(slot - tpl));
    size_t used = strlen(out);
    if (used + 1u < cap)
        copy_slice(out + used, cap - used, a, strlen(a));
    used = strlen(out);
    if (used + 1u < cap)
        copy_slice(out + used, cap - used, slot + 2, strlen(slot + 2));
}

bool inq_world_npc_is_companion(const struct inq_world *w, size_t npc_index)
{
    return w && npc_index < w->npc_count && npc_party_status(w, &w->npcs[npc_index]) == 1;
}

bool inq_world_npc_is_fallen_companion(const struct inq_world *w, size_t npc_index)
{
    if (!w || npc_index >= w->npc_count || !w->npcs[npc_index].dead)
        return false;
    int32_t st = npc_party_status(w, &w->npcs[npc_index]);
    return st == 1 || st == 2;
}

size_t inq_world_find_resurrect_target(const struct inq_world *w,
                                       int32_t target_x, int32_t target_y,
                                       bool *out_clicked_unreachable)
{
    if (out_clicked_unreachable)
        *out_clicked_unreachable = false;
    if (!w)
        return SIZE_MAX;
    size_t best = SIZE_MAX;
    int64_t best_d2 = INT64_MAX;
    bool clicked_unreachable = false;
    for (size_t i = 0u; i < w->npc_count; ++i) {
        if (!inq_world_npc_is_fallen_companion(w, i))
            continue;
        const struct inq_world_npc *npc = &w->npcs[i];
        int64_t tdx = (int64_t)npc->x - target_x;
        int64_t tdy = (int64_t)npc->y - target_y;
        if (!within_radius(tdx, tdy, 64))
            continue;
        int64_t pdx = (int64_t)npc->x - w->player_x;
        int64_t pdy = (int64_t)npc->y - w->player_y;
        if (!within_radius(pdx, pdy, 160) ||
            !inq_world_segment_walkable(w, w->player_x, w->player_y, npc->x, npc->y)) {
            clicked_unreachable = true;
            continue;
        }
        int64_t d2 = tdx * tdx + tdy * tdy;
        if (d2 < best_d2) {
            best_d2 = d2;
            best = i;
        }
    }
    if (best == SIZE_MAX && out_clicked_unreachable)
        *out_clicked_unreachable = clicked_unreachable;
    return best;
}

bool inq_world_npc_is_summon(const struct inq_world *w, size_t npc_index)
{
    return w && npc_index < w->npc_count && w->npcs[npc_index].is_summon;
}

bool inq_world_is_party_member(const struct inq_world *w, size_t npc_index)
{
    return inq_world_npc_is_summon(w, npc_index) || inq_world_npc_is_companion(w, npc_index);
}

size_t inq_world_party_count(const struct inq_world *w)
{
    size_t count = 0u;
    const bool any_party = world_has_any_party_flag(w);
    for (size_t i = 0u; w && i < w->npc_count; ++i)
        count += (size_t)(!w->npcs[i].dead && w->npcs[i].hp > 0 && (w->npcs[i].is_summon ||
                          (any_party && npc_party_status(w, &w->npcs[i]) == 1)));
    return count;
}

bool inq_world_player_is_dead(const struct inq_world *w)
{
    return w && w->max_hp > 0 && w->hp <= 0;
}

size_t inq_world_summon_count(const struct inq_world *w)
{
    size_t count = 0u;
    for (size_t i = 0u; w && i < w->npc_count; ++i)
        count += !w->npcs[i].dead && w->npcs[i].is_summon;
    return count;
}

bool inq_world_party_join_npc(struct inq_world *w, size_t npc_index)
{
    if (!w || npc_index >= w->npc_count || w->npcs[npc_index].dead ||
        w->npcs[npc_index].is_summon)
        return false;

    struct inq_world_npc *npc = &w->npcs[npc_index];
    size_t assigned_mi = npc->map_index;
    if (assigned_mi >= INQ_FMT_MAP_MAX_RECORDS) {
        assigned_mi = next_synthetic_map_index(w, INQ_WORLD_COMPANION_MAP_INDEX_BASE);
        if (assigned_mi == SIZE_MAX)
            return false;
    }
    char id_lower[48], dlg_lower[48], alias_scope[48];
    if (!lower_copy_token(npc->id, id_lower, sizeof(id_lower)))
        return false;
    bool has_alias = false;
    if (npc->dialogue[0]) {
        if (!lower_copy_token(npc->dialogue, dlg_lower, sizeof(dlg_lower)))
            return false;
        has_alias = strcmp(dlg_lower, id_lower) != 0;
        if (has_alias && !format_level_scope(alias_scope, "$pa:", dlg_lower))
            return false;
    }
    size_t extra = (size_t)!has_script_var(w, "$party", id_lower) +
                   (size_t)(has_alias && !has_script_var(w, alias_scope, id_lower));
    if (!reserve_script_vars(w, extra))
        return false;

    set_script_var(w, "$party", id_lower, 1);
    npc->map_index = assigned_mi;
    if (has_alias)
        set_script_var(w, alias_scope, id_lower, 1);
    npc->hostile = false;
    npc->has_stay_anchor = false;
    npc->stay_x = 0;
    npc->stay_y = 0;
    npc->combat_state = INQ_NPC_IDLE;

    char line[INQ_WORLD_LOG_LINE_MAX];
    format_ui_s1(line, sizeof(line),
                 inq_world_ui_text(w, "Lang_NPCJoinedYou", "%s has joined your party."),
                 npc->vis_name[0] ? npc->vis_name : npc->id);
    inq_world_push_log(w, line);
    return true;
}

bool inq_world_party_unjoin_npc(struct inq_world *w, const char *npc_id)
{
    char id_lower[48];
    if (!w || !resolve_npc_alias_key(w, "$pa:", npc_id, id_lower) ||
        !write_dlg_var(w, "$party", id_lower, 0))
        return false;
    for (size_t i = 0u; i < w->npc_count; ++i) {
        if (npc_matches_script_id(&w->npcs[i], id_lower)) {
            w->npcs[i].has_stay_anchor = false;
            w->npcs[i].stay_x = 0;
            w->npcs[i].stay_y = 0;
        }
    }
    inq_world_push_log(w, "Left party");
    return true;
}

uint8_t inq_world_party_stance(const struct inq_world *w)
{
    return w ? w->party_stance : 0u;
}

const char *inq_world_party_stance_label(const struct inq_world *w, uint8_t stance)
{
    switch (stance) {
    case INQ_PARTY_STANCE_HOLD_WEAPONS:
        return inq_world_ui_text(w, "PCB_HoldWeapons", "Hold your weapons!");
    case INQ_PARTY_STANCE_STAY_HERE:
        return inq_world_ui_text(w, "PCB_StayHere", "Stay here!");
    case INQ_PARTY_STANCE_ATTACK_TARGET:
        return inq_world_ui_text(w, "PCB_AttackThis", "Attack the target!");
    case INQ_PARTY_STANCE_HELP_ME:
        return inq_world_ui_text(w, "PCB_HelpMe", "Help me!");
    default:
        return inq_world_ui_text(w, "PCB_Charge", "Charge!");
    }
}

bool inq_world_party_issue_command(struct inq_world *w, uint8_t stance, int32_t target_npc)
{
    if (!w || stance > INQ_PARTY_STANCE_HELP_ME)
        return false;
    w->party_stance = stance;
    w->has_party_target = false;
    w->party_target_npc = -1;
    for (size_t i = 0u; i < w->npc_count; ++i) {
        if (!inq_world_is_party_member(w, i))
            continue;
        struct inq_world_npc *npc = &w->npcs[i];
        if (stance == INQ_PARTY_STANCE_STAY_HERE) {
            if (!npc->dead) {
                npc->stay_x = npc->x;
                npc->stay_y = npc->y;
                npc->has_stay_anchor = true;
            }
        } else {
            npc->has_stay_anchor = false;
            npc->stay_x = 0;
            npc->stay_y = 0;
            if (stance == INQ_PARTY_STANCE_HOLD_WEAPONS && !npc->dead &&
                (npc->combat_state == INQ_NPC_CHASE || npc->combat_state == INQ_NPC_ATTACK)) {
                npc->combat_state = INQ_NPC_IDLE;
                npc->moving = false;
            }
        }
    }

    if (stance == INQ_PARTY_STANCE_ATTACK_TARGET) {
        if (target_npc >= 0 && (size_t)target_npc < w->npc_count &&
            !w->npcs[target_npc].dead && !inq_world_is_party_member(w, (size_t)target_npc)) {
            w->npcs[target_npc].hostile = true;
        } else {
            int64_t best_d2 = INT64_MAX;
            target_npc = -1;
            for (size_t i = 0u; i < w->npc_count; ++i) {
                const struct inq_world_npc *npc = &w->npcs[i];
                int64_t dx = (int64_t)npc->x - w->player_x;
                int64_t dy = (int64_t)npc->y - w->player_y;
                if (npc->dead || !npc->hostile || !within_radius(dx, dy, 600) ||
                    inq_world_is_party_member(w, i))
                    continue;
                int64_t d2 = dx * dx + dy * dy;
                if (d2 < best_d2) {
                    best_d2 = d2;
                    target_npc = (int32_t)i;
                }
            }
        }
        w->has_party_target = target_npc >= 0;
        w->party_target_npc = target_npc;
    }

    const char *tpl = inq_world_party_count(w) > 1u
        ? inq_world_ui_text(w, "PCB_Msg_Many", "Order to the characters in your party: %s")
        : inq_world_ui_text(w, "PCB_Msg_One", "Order to a character in your party: %s");
    char line[INQ_WORLD_LOG_LINE_MAX];
    format_ui_s1(line, sizeof(line), tpl, inq_world_party_stance_label(w, stance));
    inq_world_push_log(w, line);
    return true;
}

bool inq_world_party_auto_potion(const struct inq_world *w)
{
    return w ? !w->party_forbid_potion : true;
}

bool inq_world_toggle_party_auto_potion(struct inq_world *w)
{
    if (!w)
        return false;
    w->party_forbid_potion = !w->party_forbid_potion;
    inq_world_push_log(w, w->party_forbid_potion ? "Party auto-potion: OFF" : "Party auto-potion: ON");
    return true;
}

bool inq_world_party_is_gathered(const struct inq_world *w, int32_t max_dist)
{
    int32_t limit = max_dist > 0 ? max_dist : 320;
    for (size_t i = 0u; w && i < w->npc_count; ++i) {
        const struct inq_world_npc *npc = &w->npcs[i];
        if (!npc->dead && inq_world_npc_is_companion(w, i) &&
            !within_radius((int64_t)npc->x - w->player_x, (int64_t)npc->y - w->player_y, limit))
            return false;
    }
    return true;
}

int32_t inq_world_summon_ally(struct inq_world *w, const char *chtype_id,
                            int32_t x, int32_t y, uint16_t duration_ticks)
{
    if (!w || !chtype_id || !chtype_id[0] || strlen(chtype_id) >= sizeof(w->npcs[0].id) ||
        inq_world_summon_count(w) >= INQ_WORLD_MAX_SUMMONS || w->npc_count >= INQ_WORLD_MAX_NPCS)
        return -1;

    snap_spawn_walkable(w, &x, &y);
    if ((w->has_level_mps && w->level_mps.poly_count > 0u &&
         !inq_mps_point_walkable(&w->level_mps, x, y, NULL)) ||
        !inq_world_segment_walkable(w, w->player_x, w->player_y, x, y))
        return -1;

    size_t mi = next_synthetic_map_index(w, INQ_WORLD_SUMMON_MAP_INDEX_BASE);
    if (mi == SIZE_MAX)
        return -1;
    struct inq_world_npc *npc = &w->npcs[w->npc_count++];
    init_synthetic_npc(w, npc, chtype_id, x, y, mi);
    if (w->vfs) {
        if (!load_npc_types(w, npc->id, w->npc_count - 1u)) {
            --w->npc_count;
            return -1;
        }
        load_desc(w, "local/chtdesc.txt", "chtype", true, npc->id, w->npc_count - 1u);
    } else {
        npc->level = w->level > 0 ? w->level : 1;
        npc->max_hp = npc->hp = clamp_coord(45 + (w->intel > 0 ? w->intel / 4 : 0) * INT64_C(5),
                                            1, INT32_MAX);
        npc->attack_min = 5;
        npc->attack_max = 9;
    }

    npc->hostile = false;
    npc->is_summon = true;
    npc->summon_ticks = duration_ticks > 0u ? duration_ticks : 600u;
    npc->exp_gain = 0;
    npc->min_money = 0;
    npc->max_money = 0;
    npc->has_stay_anchor = false;
    npc->stay_x = 0;
    npc->stay_y = 0;
    npc->potion_cd = 0u;
    if (w->party_stance == INQ_PARTY_STANCE_STAY_HERE) {
        npc->stay_x = npc->x;
        npc->stay_y = npc->y;
        npc->has_stay_anchor = true;
    }
    return (int32_t)(w->npc_count - 1u);
}

int32_t inq_world_spawn_hostile_summon(struct inq_world *w, const char *chtype_id,
                                     int32_t x, int32_t y)
{
    if (!w || !chtype_id || !chtype_id[0] || strlen(chtype_id) >= sizeof(w->npcs[0].id) ||
        w->npc_count >= INQ_WORLD_MAX_NPCS)
        return -1;

    size_t active = 0u;
    for (size_t i = 0u; i < w->npc_count; ++i) {
        const struct inq_world_npc *npc = &w->npcs[i];
        if (npc->hostile && npc->is_synthetic && !npc->dead)
            ++active;
    }
    if (active >= 4u)
        return -1;

    snap_spawn_walkable(w, &x, &y);
    if (w->has_level_mps && w->level_mps.poly_count > 0u &&
        !inq_mps_point_walkable(&w->level_mps, x, y, NULL))
        return -1;

    size_t mi = next_synthetic_map_index(w, INQ_WORLD_SUMMON_MAP_INDEX_BASE);
    if (mi == SIZE_MAX)
        return -1;
    struct inq_world_npc *npc = &w->npcs[w->npc_count++];
    init_synthetic_npc(w, npc, chtype_id, x, y, mi);
    if (w->vfs) {
        if (!load_npc_types(w, npc->id, w->npc_count - 1u)) {
            --w->npc_count;
            return -1;
        }
        load_desc(w, "local/chtdesc.txt", "chtype", true, npc->id, w->npc_count - 1u);
    } else {
        npc->level = w->level > 0 ? w->level : 1;
        npc->max_hp = npc->hp = 50;
        npc->attack_min = 5;
        npc->attack_max = 9;
    }

    npc->hostile = true;
    npc->is_summon = false;
    npc->exp_gain = 0;
    npc->min_money = npc->max_money = 0;
    npc->shop_item_count = 0u;
    return (int32_t)(w->npc_count - 1u);
}

uint8_t inq_world_current_act(const struct inq_world *w)
{
    int32_t act = w ? get_script_var(w, "$player", "act") : 0;
    return (act >= 1 && act <= 3) ? (uint8_t)act : 1u;
}

bool inq_world_take_pending_movie(struct inq_world *w, char *out_movie,
                                  size_t movie_cap, uint32_t *out_timer_sec)
{
    if (out_movie && movie_cap > 0u)
        out_movie[0] = '\0';
    if (out_timer_sec)
        *out_timer_sec = 0u;
    if (!w || w->pending_movie_delay_ticks > 0u || w->pending_movie[0] == '\0')
        return false;
    if (out_movie && movie_cap > 0u)
        copy_slice(out_movie, movie_cap, w->pending_movie, strlen(w->pending_movie));
    if (out_timer_sec)
        *out_timer_sec = w->pending_movie_timer_sec;
    clear_pending_movie(w);
    return true;
}

static int32_t clamp_dlg_value(int64_t value);

static int32_t trade_item_base_price(const struct inq_item_def *item)
{
    return item->price > 0 ? item->price :
           clamp_coord((int64_t)(item->quality > 0 ? item->quality : 1) * 25,
                       1, INT32_MAX);
}

static const struct inq_world_npc *trade_npc(const struct inq_world *w)
{
    if (!w || w->trade_npc_index < 0 || (size_t)w->trade_npc_index >= w->npc_count)
        return NULL;
    return &w->npcs[w->trade_npc_index];
}

bool inq_world_trade_can_repair(const struct inq_world *w)
{
    const struct inq_world_npc *npc = trade_npc(w);
    return npc && (npc->skill_smith > 0u || (npc->shop_type_mask & 0x7u) != 0u);
}

bool inq_world_trade_can_identify(const struct inq_world *w)
{
    const struct inq_world_npc *npc = trade_npc(w);
    return npc && (npc->skill_identify > 0u || npc->shop_type_mask != 0u);
}

static int32_t trade_repair_unit_cost(int32_t base, int32_t dur, int32_t max_dur, int32_t factor)
{
    const int64_t weighted = (int64_t)base * (max_dur - clamp_coord(dur, 0, max_dur));
    const int64_t scaled = (weighted / max_dur) * factor +
                           (weighted % max_dur) * factor / max_dur;
    return clamp_coord(scaled / 100, 1, INT32_MAX);
}

static inline bool player_is_dead(const struct inq_world *w)
{
    return w->max_hp > 0 && w->hp <= 0;
}

int64_t inq_world_trade_repair_cost(const struct inq_world *w, size_t inv_idx)
{
    if (!inq_world_trade_can_repair(w) || inv_idx >= w->inventory_count)
        return 0;
    const struct inq_world_inv_item *item = &w->inventory[inv_idx];
    const uint32_t repair_n = inq_world_inv_worn_id_count(item);
    if (repair_n == 0u)
        return 0;
    const struct inq_item_def *def = inv_item_def(w, item);
    if (def && def->dif_of_repair <= 0 &&
        def->type != 0u && def->type != 1u && def->type != 2u &&
        def->type != 7u && def->type != 8u && def->type != 9u)
        return 0;

    const int32_t base = def ? trade_item_base_price(def) : 20;
    const int32_t max_dur = item->max_durability;
    const int32_t factor = clamp_coord(60 - w->cha / 2 - inq_world_eloquence_skill(w) -
                                       (w->reputation - 50) / 10, 10, 100);
    const int32_t q = clamp_coord(item->durability, 0, max_dur - 1);
    const uint32_t rem = worn_pool_remainder(repair_n, q, item->durability_rem, max_dur);
    const uint32_t q_take = repair_n - rem;
    const uint64_t total =
        (uint64_t)(uint32_t)trade_repair_unit_cost(base, q, max_dur, factor) * (uint64_t)q_take +
        (uint64_t)(uint32_t)trade_repair_unit_cost(base, q + 1, max_dur, factor) * (uint64_t)rem;
    return total == 0u ? 1 : (int64_t)total;
}

int64_t inq_world_trade_identify_cost(const struct inq_world *w, size_t inv_idx)
{
    if (!inq_world_trade_can_identify(w) || inv_idx >= w->inventory_count)
        return 0;
    const uint32_t unid_count = inq_world_inv_unidentified_count(&w->inventory[inv_idx]);
    if (unid_count == 0u)
        return 0;
    const struct inq_item_def *def = inv_item_def(w, &w->inventory[inv_idx]);
    const int32_t base = def ? trade_item_base_price(def) : 20;
    const int32_t dif = def && def->dif_of_ident > 0 ? def->dif_of_ident : 1;
    int64_t unit_cost = (int64_t)base * 15 / 100 + (int64_t)dif * 10;
    if (unit_cost < 10)
        unit_cost = 10;
    if ((uint64_t)unit_cost > (uint64_t)INT64_MAX / (uint64_t)unid_count)
        return INT64_MAX;
    return unit_cost * (int64_t)unid_count;
}

struct trade_entry {
    size_t itm_idx;
    uint32_t qty;
};

static bool trade_has_entry(const struct trade_entry *entries, size_t count, size_t idx)
{
    for (size_t i = 0u; i < count; ++i) {
        if (entries[i].itm_idx == idx)
            return true;
    }
    return false;
}

static void trade_append_entry(struct trade_entry *out, size_t *count, size_t idx, uint32_t qty)
{
    if (qty && !trade_has_entry(out, *count, idx))
        out[(*count)++] = (struct trade_entry){ .itm_idx = idx, .qty = qty };
}

static bool trade_relic(const char *id)
{
    const char prefix[] = "relikvie_";
    for (size_t i = 0u; i < sizeof(prefix) - 1u; ++i) {
        if (ascii_lower(id[i]) != prefix[i])
            return false;
    }
    return true;
}

static bool trade_protected_item(const struct inq_item_def *item)
{
    return item->price <= 0 || item->type == 6u || item->type == 13u ||
           trade_relic(item->name);
}

static bool trade_typed_item(const struct inq_world_npc *npc,
                             const struct inq_item_def *item)
{
    if (item->type >= 17u || ((npc->shop_type_mask >> item->type) & 1u) == 0u ||
        trade_protected_item(item) ||
        eq_ascii_ci(item->name, "NoWeapon") || eq_ascii_ci(item->name, "NoArmour") ||
        eq_ascii_ci(item->name, "Gold") || eq_ascii_ci(item->name, "Zlato"))
        return false;
    return true;
}

static uint32_t trade_default_qty(const struct inq_world_npc *npc,
                                  const struct inq_item_def *item)
{
    for (size_t i = 0u; i < npc->shop_item_count; ++i) {
        if (eq_ascii_ci(npc->shop_items[i], item->name))
            return 1u;
    }
    if (npc->shop_type_mask == 0u && npc->shop_item_count == 0u)
        return 3u;
    if (!trade_typed_item(npc, item))
        return 0u;
    return item->type == 3u || item->type == 5u || item->type == 16u ? 5u : 2u;
}

static void hash_lower_cstr(struct inq_hash64 *h, const char *s)
{
    for (; *s != '\0'; ++s) {
        uint8_t c = (uint8_t)ascii_lower(*s);
        inq_hash64_bytes(h, &c, 1u);
    }
    uint8_t nul = 0u;
    inq_hash64_bytes(h, &nul, 1u);
}

bool inq_world_trade_npc_scope(const struct inq_world *w,
                               const struct inq_world_npc *npc,
                               const char *prefix, char *scope, size_t cap)
{
    if (!w || !npc || !npc->id[0] || !prefix || !scope || cap == 0u)
        return false;
    struct inq_hash64 h;
    inq_hash64_init(&h);
    hash_lower_cstr(&h, w->level_name);
    hash_lower_cstr(&h, npc->id);
    uint8_t kind = npc->map_index == SIZE_MAX ? (uint8_t)'s' : (uint8_t)'m';
    inq_hash64_bytes(&h, &kind, 1u);
    if (npc->map_index != SIZE_MAX)
        inq_hash64_u64_le(&h, (uint64_t)npc->map_index);
    int n = snprintf(scope, cap, "%s%016" PRIx64, prefix, inq_hash64_finish(&h));
    return n > 0 && (size_t)n < cap;
}

static bool trade_shop_scope(const struct inq_world *w, const struct inq_world_npc *npc,
                             char *scope, size_t cap)
{
    return inq_world_trade_npc_scope(w, npc, "$sh:", scope, cap);
}

static bool trade_worn_count_scope(const struct inq_world *w, const struct inq_world_npc *npc,
                                   char *scope, size_t cap)
{
    return inq_world_trade_npc_scope(w, npc, "$sw:", scope, cap);
}

static bool trade_dur_scope(const struct inq_world *w, const struct inq_world_npc *npc,
                            char *scope, size_t cap)
{
    return inq_world_trade_npc_scope(w, npc, "$sd:", scope, cap);
}

static bool trade_rem_scope(const struct inq_world *w, const struct inq_world_npc *npc,
                            char *scope, size_t cap)
{
    return inq_world_trade_npc_scope(w, npc, "$sr:", scope, cap);
}

static uint32_t trade_effective_qty(const struct inq_world *w, const char *sh_scope,
                                    const char *item_name, uint32_t def_qty)
{
    char item_lower[sizeof(w->script_flags[0].name)];
    if (sh_scope && lower_copy_token(item_name, item_lower, sizeof item_lower) &&
        has_script_var(w, sh_scope, item_lower)) {
        int32_t v = get_script_var(w, sh_scope, item_lower);
        return v > 0 ? (uint32_t)v : 0u;
    }
    return def_qty;
}

static size_t trade_collect_buybacks(const struct inq_world *w, const char *scope,
                                     const struct trade_entry *shop, size_t shop_count,
                                     const struct trade_entry *fnv, size_t fnv_count,
                                     struct trade_entry *extras, size_t cap)
{
    size_t extra_count = 0u;
    for (size_t k = 0u; scope && k < w->script_flag_count && extra_count < cap; ++k) {
        const struct inq_world_script_var *var = &w->script_flags[k];
        if (var->value <= 0 || strcmp(var->scope, scope) != 0)
            continue;
        const struct inq_item_def *item = inq_itm_find(&w->itm_db, var->name);
        if (!item)
            continue;
        const size_t idx = (size_t)(item - w->itm_db.items);
        if (!trade_has_entry(shop, shop_count, idx) && !trade_has_entry(fnv, fnv_count, idx))
            trade_append_entry(extras, &extra_count, idx, (uint32_t)var->value);
    }
    return extra_count;
}

static bool trade_has_idx(const size_t *idxs, size_t count, size_t idx)
{
    for (size_t i = 0u; i < count; ++i) {
        if (idxs[i] == idx)
            return true;
    }
    return false;
}

static void trade_build_base_stock(const struct inq_world *w, const struct inq_world_npc *npc,
                                   const char *scope,
                                   struct trade_entry shop_out[INQ_WORLD_TRADE_MAX_STOCK],
                                   size_t *out_shop_count,
                                   struct trade_entry fnv_out[24], size_t *out_fnv_count)
{
    const bool typed = npc->shop_type_mask != 0u || npc->shop_item_count > 0u;
    size_t explicit_idxs[INQ_WORLD_TRADE_MAX_STOCK];
    size_t explicit_total = 0u;
    size_t shop_count = 0u;
    for (size_t k = 0u; k < npc->shop_item_count &&
                        explicit_total < INQ_WORLD_TRADE_MAX_STOCK; ++k) {
        const struct inq_item_def *item = inq_itm_find(&w->itm_db, npc->shop_items[k]);
        if (!item)
            continue;
        const size_t idx = (size_t)(item - w->itm_db.items);
        if (trade_has_idx(explicit_idxs, explicit_total, idx))
            continue;
        explicit_idxs[explicit_total++] = idx;
        trade_append_entry(shop_out, &shop_count, idx,
                           trade_effective_qty(w, scope, item->name, 1u));
    }
    const size_t base_cap = typed ? 24u : 16u;
    const size_t fnv_cap = base_cap > explicit_total ? base_cap - explicit_total : 0u;
    size_t fnv_idxs[24];
    size_t fnv_slots = 0u;
    size_t fnv_count = 0u;
    struct inq_hash64 hash;
    inq_hash64_init(&hash);
    inq_hash64_bytes(&hash, npc->id, strlen(npc->id));
    const size_t count = w->itm_db.count;
    const size_t start = (size_t)(inq_hash64_finish(&hash) % count);
    const unsigned passes = typed ? 1u : 2u;
    for (unsigned pass = 0u; pass < passes && fnv_slots < fnv_cap; ++pass) {
        size_t idx = start;
        for (size_t visited = 0u; visited < count && fnv_slots < fnv_cap; ++visited) {
            const struct inq_item_def *item = &w->itm_db.items[idx];
            const bool preferred = item->price > 0 ||
                                   (item->type >= 1u && item->type <= 14u);
            if ((typed ? trade_typed_item(npc, item)
                       : item->name[0] != '\0' && preferred == (pass == 0u)) &&
                !trade_has_idx(explicit_idxs, explicit_total, idx) &&
                !trade_has_idx(fnv_idxs, fnv_slots, idx) &&
                inq_itm_find(&w->itm_db, item->name) == item) {
                fnv_idxs[fnv_slots++] = idx;
                uint32_t def_qty = typed ? trade_default_qty(npc, item) : 3u;
                trade_append_entry(fnv_out, &fnv_count, idx,
                                   trade_effective_qty(w, scope, item->name, def_qty));
            }
            if (++idx == count)
                idx = 0u;
        }
    }
    *out_shop_count = shop_count;
    *out_fnv_count = fnv_count;
}

static size_t trade_build_catalog(const struct inq_world *w,
                                  struct trade_entry out[INQ_WORLD_TRADE_MAX_STOCK])
{
    const struct inq_world_npc *npc = trade_npc(w);
    if (!npc || !w->has_itm_db || w->itm_db.count == 0u)
        return 0u;

    char sh_scope[sizeof(w->script_flags[0].scope)];
    const char *scope = trade_shop_scope(w, npc, sh_scope, sizeof sh_scope) ? sh_scope : NULL;
    struct trade_entry fnv[24];
    size_t shop_count, fnv_count;
    trade_build_base_stock(w, npc, scope, out, &shop_count, fnv, &fnv_count);
    struct trade_entry extras[INQ_WORLD_TRADE_MAX_STOCK];
    size_t extra_count = trade_collect_buybacks(w, scope, out, shop_count, fnv, fnv_count,
                                               extras, INQ_WORLD_TRADE_MAX_STOCK);
    for (size_t i = fnv_count; i > 0u &&
         shop_count + fnv_count + extra_count > INQ_WORLD_TRADE_MAX_STOCK; --i) {
        const char *name = w->itm_db.items[fnv[i - 1u].itm_idx].name;
        if (trade_effective_qty(w, scope, name, 0u) > 0u)
            continue;
        memmove(fnv + i - 1u, fnv + i, (fnv_count - i) * sizeof fnv[0]);
        --fnv_count;
    }
    if (shop_count + fnv_count > INQ_WORLD_TRADE_MAX_STOCK)
        fnv_count = INQ_WORLD_TRADE_MAX_STOCK - shop_count;
    if (shop_count + fnv_count + extra_count > INQ_WORLD_TRADE_MAX_STOCK)
        extra_count = INQ_WORLD_TRADE_MAX_STOCK - shop_count - fnv_count;

    memcpy(out + shop_count, fnv, fnv_count * sizeof fnv[0]);
    memcpy(out + shop_count + fnv_count, extras, extra_count * sizeof extras[0]);
    return shop_count + fnv_count + extra_count;
}

size_t inq_world_trade_stock_count(const struct inq_world *w)
{
    struct trade_entry entries[INQ_WORLD_TRADE_MAX_STOCK];
    return trade_build_catalog(w, entries);
}

uint32_t inq_world_trade_stock_qty(const struct inq_world *w, size_t stock_idx)
{
    struct trade_entry entries[INQ_WORLD_TRADE_MAX_STOCK];
    return stock_idx < trade_build_catalog(w, entries) ? entries[stock_idx].qty : 0u;
}

static bool trade_next_copy_durability(const struct inq_world *w, const struct inq_world_npc *npc,
                                      const struct inq_item_def *item, int32_t *out_dur,
                                      uint32_t *out_worn_count, uint32_t *out_rem)
{
    if (out_rem)
        *out_rem = 0u;
    const int32_t max_dur = item->max_durability;
    if (out_dur)
        *out_dur = max_dur;
    if (out_worn_count)
        *out_worn_count = 0u;
    if (max_dur <= 0)
        return false;

    char sw_scope[sizeof(w->script_flags[0].scope)];
    char sd_scope[sizeof(w->script_flags[0].scope)];
    char sr_scope[sizeof(w->script_flags[0].scope)];
    char item_lower[sizeof(w->script_flags[0].name)];
    if (!lower_copy_token(item->name, item_lower, sizeof item_lower) ||
        !trade_worn_count_scope(w, npc, sw_scope, sizeof sw_scope) ||
        !trade_dur_scope(w, npc, sd_scope, sizeof sd_scope) ||
        !trade_rem_scope(w, npc, sr_scope, sizeof sr_scope))
        return false;
    const int32_t worn = get_script_var(w, sw_scope, item_lower);
    const int32_t sd = get_script_var(w, sd_scope, item_lower);
    if (worn <= 0 || sd <= 0)
        return false;

    const int32_t q = clamp_coord(sd - 1, 0, max_dur - 1);
    const int32_t sr = has_script_var(w, sr_scope, item_lower)
        ? get_script_var(w, sr_scope, item_lower) : 0;
    const uint32_t rem = worn_pool_remainder((uint32_t)worn, q,
                                              sr > 0 ? (uint32_t)sr : 0u, max_dur);
    if (out_dur)
        *out_dur = rem > 0u ? q + 1 : q;
    if (out_worn_count)
        *out_worn_count = (uint32_t)worn;
    if (out_rem)
        *out_rem = rem;
    return true;
}

static int32_t trade_buy_price(const struct inq_world *w, const struct inq_item_def *item,
                              bool worn, int32_t dur)
{
    int32_t base = trade_item_base_price(item);
    int32_t min_price = 5;
    if (worn) {
        const int64_t percent = 25 + (int64_t)75 * dur / item->max_durability;
        base = (int32_t)((int64_t)base * percent / 100);
        /* Integer rounding can tie the worn sell price at maximum charisma. */
        min_price = clamp_coord((int64_t)base * 70 / 100 + 1, 5, INT32_MAX);
    }
    const int32_t social = clamp_coord(inq_world_eloquence_skill(w) + w->reputation / 5,
                                       -20, 40);
    const int32_t cha_bonus = clamp_coord(w->cha, 0, 40);
    return clamp_coord((int64_t)base * (115 - cha_bonus - social) / 100, min_price, INT32_MAX);
}

const struct inq_item_def *inq_world_trade_stock_item(const struct inq_world *w,
                                                     size_t stock_idx,
                                                     int32_t *out_buy_price)
{
    struct trade_entry entries[INQ_WORLD_TRADE_MAX_STOCK];
    if (stock_idx >= trade_build_catalog(w, entries))
        return NULL;

    const struct inq_item_def *entry = &w->itm_db.items[entries[stock_idx].itm_idx];
    if (out_buy_price) {
        int32_t dur;
        const bool worn = trade_next_copy_durability(w, trade_npc(w), entry, &dur, NULL, NULL);
        *out_buy_price = trade_buy_price(w, entry, worn, dur);
    }
    return entry;
}

static bool trade_stock_condition(const struct inq_world *w, const struct inq_world_npc *npc,
                                  const struct inq_item_def *item, uint32_t qty,
                                  int32_t *out_dur, int32_t *out_min_dur,
                                  uint32_t *out_worn_qty)
{
    uint32_t worn_qty;
    uint32_t rem;
    const bool worn = trade_next_copy_durability(w, npc, item, out_dur, &worn_qty, &rem);
    *out_worn_qty = worn_qty > qty ? qty : worn_qty;
    const bool result = worn && *out_worn_qty > 0u;
    if (out_min_dur)
        *out_min_dur = result ? *out_dur - (rem > 0u && *out_worn_qty > rem ? 1 : 0)
                              : item->max_durability;
    return result;
}

size_t inq_world_trade_list_stock(const struct inq_world *w,
                                  struct inq_world_trade_row *out,
                                  size_t cap)
{
    if (!out || cap == 0u)
        return 0u;
    struct trade_entry entries[INQ_WORLD_TRADE_MAX_STOCK];
    const size_t count = trade_build_catalog(w, entries);
    const size_t written = count < cap ? count : cap;
    const struct inq_world_npc *npc = trade_npc(w);
    for (size_t i = 0u; i < written; ++i) {
        struct inq_world_trade_row *row = &out[i];
        row->item = &w->itm_db.items[entries[i].itm_idx];
        row->qty = entries[i].qty;
        row->max_durability = row->item->max_durability;
        row->worn = trade_stock_condition(w, npc, row->item, row->qty,
                                          &row->durability, &row->min_durability, &row->worn_qty);
        row->buy_price = trade_buy_price(w, row->item, row->worn, row->durability);
    }
    return written;
}

bool inq_world_trade_stock_condition(const struct inq_world *w, size_t stock_idx,
                                     int32_t *out_durability,
                                     int32_t *out_max_durability,
                                     uint32_t *out_worn_qty)
{
    if (out_worn_qty)
        *out_worn_qty = 0u;
    struct trade_entry entries[INQ_WORLD_TRADE_MAX_STOCK];
    const size_t count = trade_build_catalog(w, entries);
    if (stock_idx >= count)
        return false;
    const struct inq_world_npc *npc = trade_npc(w);
    const struct inq_item_def *item = &w->itm_db.items[entries[stock_idx].itm_idx];
    const uint32_t qty = entries[stock_idx].qty;
    int32_t dur;
    uint32_t worn_qty;
    if (!trade_stock_condition(w, npc, item, qty, &dur, NULL, &worn_qty))
        return false;

    if (out_durability)
        *out_durability = dur;
    if (out_max_durability)
        *out_max_durability = item->max_durability;
    if (out_worn_qty)
        *out_worn_qty = worn_qty;
    return true;
}

int32_t inq_world_trade_sell_price(const struct inq_world *w, size_t inv_idx)
{
    if (!trade_npc(w) || inv_idx >= w->inventory_count ||
        inv_identified_count(&w->inventory[inv_idx]) == 0u)
        return 0;

    const struct inq_world_inv_item *item = &w->inventory[inv_idx];
    const struct inq_item_def *entry = inv_item_def(w, item);
    if (entry ? trade_protected_item(entry) : trade_relic(item->item_id))
        return 0;
    int32_t base = entry ? trade_item_base_price(entry) : 20;
    if (inq_world_inv_worn_id_count(item) > 0u) {
        const int32_t dur = clamp_coord(inq_world_inv_next_worn_durability(item),
                                        0, item->max_durability);
        const int64_t percent = 25 + (int64_t)75 * dur / item->max_durability;
        base = clamp_coord((int64_t)base * percent / 100, 1, INT32_MAX);
    }
    const int32_t cha_bonus = clamp_coord(w->cha + inq_world_eloquence_skill(w) +
                                           w->reputation / 5, 0, 30);
    return clamp_coord(((int64_t)base * (40 + cha_bonus)) / 100, 1, INT32_MAX);
}

static bool trade_prepare_stock_vars(struct inq_world *w, const struct inq_world_npc *npc,
                                     const struct inq_item_def *entry, char *sh_scope,
                                     char *item_lower)
{
    return trade_shop_scope(w, npc, sh_scope, sizeof(w->script_flags[0].scope)) &&
           lower_copy_token(entry->name, item_lower, sizeof(w->script_flags[0].name)) &&
           reserve_script_vars(w, 8u);
}

static size_t trade_inventory_slot(const struct inq_world *w, const char *id)
{
    const size_t len = strlen(id);
    for (size_t i = 0u; i < w->inventory_count; ++i) {
        if (slice_equal(id, len, w->inventory[i].item_id))
            return i;
    }
    return w->inventory_count;
}

static bool trade_stock_fits(const struct inq_world *w, size_t slot, bool worn)
{
    if (slot >= w->inventory_count)
        return w->inventory_count < INQ_WORLD_MAX_INVENTORY;

    const struct inq_world_inv_item *item = &w->inventory[slot];
    return item->count < UINT32_MAX &&
           (!worn || inq_world_inv_worn_count(item) < (uint32_t)INT32_MAX);
}

static bool trade_transfer_stock_copy(struct inq_world *w, const struct inq_world_npc *npc,
                                      const struct trade_entry *stock, bool charge_gold,
                                      int32_t buy_price, const char *log_verb)
{
    if (stock->qty == 0u || (charge_gold && w->gold < buy_price))
        return false;

    const struct inq_item_def *entry = &w->itm_db.items[stock->itm_idx];
    int32_t bought_dur;
    const bool bought_worn = trade_next_copy_durability(w, npc, entry, &bought_dur, NULL, NULL);
    const size_t slot = trade_inventory_slot(w, entry->name);
    if (!trade_stock_fits(w, slot, bought_worn))
        return false;

    char sh_scope[sizeof(w->script_flags[0].scope)];
    char sw_scope[sizeof(w->script_flags[0].scope)];
    char sd_scope[sizeof(w->script_flags[0].scope)];
    char sr_scope[sizeof(w->script_flags[0].scope)];
    char item_lower[sizeof(w->script_flags[0].name)];
    if (!trade_prepare_stock_vars(w, npc, entry, sh_scope, item_lower))
        return false;

    const bool has_sw = trade_worn_count_scope(w, npc, sw_scope, sizeof sw_scope);
    const bool has_sd = trade_dur_scope(w, npc, sd_scope, sizeof sd_scope);
    const bool has_sr = trade_rem_scope(w, npc, sr_scope, sizeof sr_scope);
    const int32_t worn_n = has_sw && has_script_var(w, sw_scope, item_lower)
        ? get_script_var(w, sw_scope, item_lower) : 0;

    const char *label = entry->vis_name && entry->vis_name[0] ? entry->vis_name : entry->name;
    if (!inq_world_add_inventory(w, entry->name, label, 1u))
        return false;
    if (bought_worn)
        (void)inq_world_push_inv_worn(w, slot, bought_dur);

    if (charge_gold)
        w->gold -= buy_price;
    set_script_var(w, sh_scope, item_lower, stock->qty > 1u ? (int32_t)(stock->qty - 1u) : -1);
    if (worn_n > 0 && has_sw) {
        const int32_t next_worn = stock->qty == 1u ? 0 : worn_n - 1;
        set_script_var(w, sw_scope, item_lower, next_worn);
        if (next_worn == 0) {
            if (has_sd && has_script_var(w, sd_scope, item_lower))
                set_script_var(w, sd_scope, item_lower, 0);
            if (has_sr && has_script_var(w, sr_scope, item_lower))
                set_script_var(w, sr_scope, item_lower, 0);
        } else if (has_sr && has_script_var(w, sr_scope, item_lower)) {
            const int32_t sr = get_script_var(w, sr_scope, item_lower);
            set_script_var(w, sr_scope, item_lower,
                           clamp_coord(sr > 0 ? sr - 1 : 0, 0, next_worn - 1));
        }
    }
    if (!bought_worn && stock->qty == 1u && has_sd && has_script_var(w, sd_scope, item_lower))
        set_script_var(w, sd_scope, item_lower, 0);
    if (!bought_worn && stock->qty == 1u && has_sr && has_script_var(w, sr_scope, item_lower))
        set_script_var(w, sr_scope, item_lower, 0);
    inq_world_push_audio_cue(w, INQ_SFX_GOLD_GAIN, 0u, NULL);
    char line[INQ_WORLD_LOG_LINE_MAX];
    snprintf(line, sizeof line, "%s %.48s", log_verb, label);
    inq_world_push_log(w, line);
    return true;
}

static uint64_t world_next_combat_rng(struct inq_world *w)
{
    struct inq_rng rng = { .state = w->combat_rng };
    uint64_t v = inq_rng_next_u64(&rng);
    w->combat_rng = rng.state;
    return v;
}

bool inq_world_trade_buy(struct inq_world *w, size_t stock_idx)
{
    const struct inq_world_npc *npc = trade_npc(w);
    struct trade_entry entries[INQ_WORLD_TRADE_MAX_STOCK];
    if (!npc || stock_idx >= trade_build_catalog(w, entries))
        return false;

    const struct trade_entry stock = entries[stock_idx];
    const struct inq_item_def *entry = &w->itm_db.items[stock.itm_idx];
    int32_t bought_dur;
    const bool bought_worn = trade_next_copy_durability(w, npc, entry, &bought_dur, NULL, NULL);
    const int32_t buy_price = trade_buy_price(w, entry, bought_worn, bought_dur);
    return trade_transfer_stock_copy(w, npc, &stock, true, buy_price, "Bought");
}

bool inq_world_trade_can_steal(const struct inq_world *w)
{
    return w && w->hp > 0 && trade_npc(w) != NULL && inq_world_stealing_skill(w) >= 6;
}

bool inq_world_trade_steal(struct inq_world *w, size_t stock_idx)
{
    const struct inq_world_npc *npc = trade_npc(w);
    if (!w || w->hp <= 0 || !npc)
        return false;

    const int32_t skill = inq_world_stealing_skill(w);
    if (skill < 6) {
        inq_world_push_log(w, "Stealing skill too low");
        return false;
    }

    struct trade_entry entries[INQ_WORLD_TRADE_MAX_STOCK];
    const size_t count = trade_build_catalog(w, entries);
    if (stock_idx >= count || entries[stock_idx].qty == 0u)
        return false;

    const struct trade_entry stock = entries[stock_idx];
    const struct inq_item_def *entry = &w->itm_db.items[stock.itm_idx];
    int32_t bought_dur;
    const bool bought_worn = trade_next_copy_durability(w, npc, entry, &bought_dur, NULL, NULL);
    const int32_t buy_price = trade_buy_price(w, entry, bought_worn, bought_dur);
    if (!trade_stock_fits(w, trade_inventory_slot(w, entry->name), bought_worn)) {
        inq_world_push_log(w, "Inventory full");
        return false;
    }

    char sh_scope[sizeof(w->script_flags[0].scope)];
    char item_lower[sizeof(w->script_flags[0].name)];
    if (!trade_prepare_stock_vars(w, npc, entry, sh_scope, item_lower))
        return false;
    if (w->stamina < 8) {
        inq_world_push_log(w, inq_world_ui_text(w, "InsuffStamina", "Not enough Stamina"));
        return false;
    }

    w->stamina -= 8;
    const int32_t price_pen = clamp_coord(buy_price / 25, 0, 45);
    const int32_t success_pct = clamp_coord(30 + skill * 4 + w->dex / 2 +
                                           (w->stealth_active ? 15 : 0) - price_pen -
                                           (int32_t)npc->skill_perception * 2, 5, 92);
    if (world_next_combat_rng(w) % 100u < (uint64_t)success_pct)
        return trade_transfer_stock_copy(w, npc, &stock, false, 0, "Stole");

    const uint8_t m = inq_world_skill_mastery(skill);
    const int32_t avoid_pct = clamp_coord(10 + (int32_t)m * 15 + skill -
                                         (int32_t)npc->skill_perception * 2, 5, 80);
    if (world_next_combat_rng(w) % 100u < (uint64_t)avoid_pct) {
        inq_world_push_log(w, inq_world_ui_text(w, "Steal_Fail_Good",
                                              "Theft unsuccessful but not discovered"));
        return false;
    }

    const size_t merchant_idx = (size_t)w->trade_npc_index;
    inq_world_break_stealth(w, true);
    w->reputation = clamp_coord((int64_t)w->reputation - 10, -100, 100);
    inq_world_trade_close(w);
    inq_world_combat_set_hostile(w, merchant_idx, true);
    inq_world_push_log(w, inq_world_ui_text(w, "Steal_Fail_Bad", "Theft discovered"));
    return false;
}

bool inq_world_trade_sell(struct inq_world *w, size_t inv_idx)
{
    const struct inq_world_npc *npc = trade_npc(w);
    if (!npc || inv_idx >= w->inventory_count || w->inventory[inv_idx].count == 0u)
        return false;
    struct inq_world_inv_item *item = &w->inventory[inv_idx];
    if (inv_identified_count(item) == 0u) {
        inq_world_push_log(w, "Item cannot be sold, it is not identified.");
        return false;
    }
    const int32_t sell_price = inq_world_trade_sell_price(w, inv_idx);
    if (sell_price <= 0)
        return false;
    if (w->gold > INT32_MAX - sell_price) {
        inq_world_push_log(w, "Cannot carry more gold.");
        return false;
    }

    const struct inq_item_def *def = inv_item_def(w, item);
    char sh_scope[sizeof(w->script_flags[0].scope)];
    char sw_scope[sizeof(w->script_flags[0].scope)];
    char sd_scope[sizeof(w->script_flags[0].scope)];
    char sr_scope[sizeof(w->script_flags[0].scope)];
    char item_lower[sizeof(w->script_flags[0].name)];
    const bool has_key = lower_copy_token(item->item_id, item_lower, sizeof item_lower);
    const bool track_stock = def && has_key && trade_shop_scope(w, npc, sh_scope, sizeof sh_scope);
    const bool has_sw = trade_worn_count_scope(w, npc, sw_scope, sizeof sw_scope);
    const bool has_sd = trade_dur_scope(w, npc, sd_scope, sizeof sd_scope);
    const bool has_sr = trade_rem_scope(w, npc, sr_scope, sizeof sr_scope);
    const int32_t max_dur = item->max_durability;
    const uint32_t worn_id = inq_world_inv_worn_id_count(item);
    uint32_t cur_qty = 0u;
    const bool save_dur = worn_id > 0u;
    const int32_t sold_dur = save_dur ? inq_world_inv_next_worn_durability(item) : 0;
    if (track_stock) {
        const uint32_t sh_qty = trade_effective_qty(w, sh_scope, item->item_id, 0u);
        cur_qty = sh_qty;
        struct trade_entry committed[INQ_WORLD_TRADE_MAX_STOCK];
        struct trade_entry fnv[24];
        size_t shop_count, fnv_count;
        trade_build_base_stock(w, npc, sh_scope, committed, &shop_count, fnv, &fnv_count);
        const size_t itm_idx = (size_t)(def - w->itm_db.items);
        size_t i;
        for (i = 0u; i < shop_count; ++i) {
            if (committed[i].itm_idx == itm_idx) {
                cur_qty = committed[i].qty;
                break;
            }
        }
        if (i == shop_count) {
            for (size_t j = 0u; j < fnv_count; ++j) {
                if (fnv[j].itm_idx == itm_idx) {
                    cur_qty = fnv[j].qty;
                    break;
                }
            }
        }
        if (cur_qty >= (uint32_t)INT32_MAX) {
            inq_world_push_log(w, "Merchant cannot carry more of this item.");
            return false;
        }
        const bool in_shop = trade_has_entry(committed, shop_count, itm_idx);
        if (!in_shop && sh_qty == 0u) {
            const size_t remaining = INQ_WORLD_TRADE_MAX_STOCK - shop_count;
            if (trade_collect_buybacks(w, sh_scope, committed, shop_count, NULL, 0u,
                                       committed + shop_count, remaining) == remaining) {
                inq_world_push_log(w, "Merchant cannot carry more item types.");
                return false;
            }
        }
        if (save_dur && has_sw && has_sd && has_script_var(w, sw_scope, item_lower) &&
            get_script_var(w, sw_scope, item_lower) >= INT32_MAX) {
            inq_world_push_log(w, "Merchant cannot carry more of this item.");
            return false;
        }
    }
    if ((track_stock || save_dur) && !reserve_script_vars(w, 8u))
        return false;

    const char *label = item->vis_name[0] ? item->vis_name : item->item_id;
    char line[INQ_WORLD_LOG_LINE_MAX];
    snprintf(line, sizeof line, "Sold %.48s", label);
    if (item->count == 1u) {
        item->count = 0u;
        inq_world_clear_inv_item_meta(w, item->item_id);
        --w->inventory_count;
        if (inv_idx < w->inventory_count)
            memmove(item, item + 1, (w->inventory_count - inv_idx) * sizeof *item);
    } else {
        if (save_dur)
            (void)inq_world_pop_inv_worn(w, inv_idx);
        --item->count;
        item->unidentified = inq_world_inv_unidentified_count(item) > 0u;
    }
    w->gold = clamp_dlg_value((int64_t)w->gold + sell_price);
    if (track_stock) {
        set_script_var(w, sh_scope, item_lower,
                       cur_qty < INT32_MAX ? (int32_t)cur_qty + 1 : INT32_MAX);
        if (save_dur && has_sw && has_sd) {
            int32_t worn_n = has_script_var(w, sw_scope, item_lower)
                ? get_script_var(w, sw_scope, item_lower) : 0;
            if (worn_n < 0)
                worn_n = 0;
            const int32_t prev_sd = worn_n > 0 && has_script_var(w, sd_scope, item_lower)
                ? get_script_var(w, sd_scope, item_lower) : 0;
            const int32_t prev_sr = worn_n > 0 && prev_sd > 0 && has_sr &&
                has_script_var(w, sr_scope, item_lower)
                ? get_script_var(w, sr_scope, item_lower) : 0;
            uint32_t next_n, next_r;
            int32_t next_q;
            worn_pool_push((uint32_t)worn_n, worn_n > 0 && prev_sd > 0 ? prev_sd - 1 : 0,
                           prev_sr > 0 ? (uint32_t)prev_sr : 0u, sold_dur, max_dur,
                           &next_n, &next_q, &next_r);
            set_script_var(w, sw_scope, item_lower, (int32_t)next_n);
            set_script_var(w, sd_scope, item_lower, next_q + 1);
            if (has_sr && (next_r > 0u || has_script_var(w, sr_scope, item_lower)))
                set_script_var(w, sr_scope, item_lower, (int32_t)next_r);
        }
    }
    inq_world_push_audio_cue(w, INQ_SFX_GOLD_GAIN, 0u, NULL);
    inq_world_push_log(w, line);
    return true;
}

bool inq_world_trade_repair(struct inq_world *w, size_t inv_idx)
{
    const int64_t cost = inq_world_trade_repair_cost(w, inv_idx);
    if (cost <= 0)
        return false;
    if ((int64_t)w->gold < cost) {
        inq_world_push_log(w, "Not enough money.");
        return false;
    }
    const struct inq_world_inv_item *item = &w->inventory[inv_idx];
    if (!inq_world_set_inv_id_worn_pool(w, inv_idx, 0u, item->max_durability, 0u))
        return false;
    w->gold -= (int32_t)cost;
    inq_world_push_audio_cue(w, INQ_SFX_GOLD_GAIN, 0u, NULL);
    char line[INQ_WORLD_LOG_LINE_MAX];
    snprintf(line, sizeof line, "Repaired %.48s", item->vis_name[0] ? item->vis_name : item->item_id);
    inq_world_push_log(w, line);
    return true;
}

bool inq_world_trade_repair_equip(struct inq_world *w, size_t slot)
{
    int32_t durability = 0, max_durability = 0;
    if (!w || slot >= INQ_EQUIP_COUNT || !inq_world_trade_can_repair(w) ||
        !inq_world_get_equip_durability(w, (enum inq_equip_slot)slot,
                                        &durability, &max_durability))
        return false;
    const struct inq_item_def *def = w->has_itm_db ? inq_itm_find(&w->itm_db, w->equip[slot]) : NULL;
    const int32_t base = def ? trade_item_base_price(def) : 20;
    const int32_t factor = clamp_coord(60 - w->cha / 2 - inq_world_eloquence_skill(w) -
                                       (w->reputation - 50) / 10, 10, 100);
    const int64_t cost = trade_repair_unit_cost(base, durability, max_durability, factor);
    if (cost <= 0 || (int64_t)w->gold < cost ||
        !inq_world_set_equip_durability(w, (enum inq_equip_slot)slot, max_durability,
                                        max_durability))
        return false;
    w->gold -= (int32_t)cost;
    inq_world_push_audio_cue(w, INQ_SFX_GOLD_GAIN, 0u, NULL);
    inq_world_push_log(w, "Repaired equipped item");
    return true;
}

bool inq_world_trade_identify(struct inq_world *w, size_t inv_idx)
{
    const int64_t cost = inq_world_trade_identify_cost(w, inv_idx);
    if (cost <= 0)
        return false;
    if ((int64_t)w->gold < cost) {
        inq_world_push_log(w, "Not enough money.");
        return false;
    }
    if (!inq_world_set_inv_unidentified(w, inv_idx, false))
        return false;
    w->gold -= (int32_t)cost;
    inq_world_push_audio_cue(w, INQ_SFX_GOLD_GAIN, 0u, NULL);
    const struct inq_world_inv_item *item = &w->inventory[inv_idx];
    char line[INQ_WORLD_LOG_LINE_MAX];
    snprintf(line, sizeof line, "Identified %.48s", item->vis_name[0] ? item->vis_name : item->item_id);
    inq_world_push_log(w, line);
    return true;
}

static bool item_is_self_repairable(const struct inq_item_def *def)
{
    return !def || (def->type != 4u && def->type != 13u &&
                    (def->dif_of_repair > 0 || def->type == 0u || def->type == 1u ||
                     def->type == 2u || def->type == 7u || def->type == 8u || def->type == 9u));
}

static int32_t self_repair_requirements(const struct inq_item_def *def, int32_t *cost)
{
    const int32_t req = def && def->dif_of_repair > 0 ? def->dif_of_repair : 1;
    *cost = clamp_coord((int64_t)req * 4, 4, 30);
    return req;
}

static const char *self_repair_error(const struct inq_world *w,
                                     const struct inq_item_def *def, int32_t *cost)
{
    if (!item_is_self_repairable(def))
        return "Cannot be repaired";
    const int32_t req = self_repair_requirements(def, cost);
    if (inq_world_smithing_skill(w) < req)
        return "Repair skill too low";
    if (w->stamina < *cost)
        return "Not enough Stamina";
    return NULL;
}

static void finish_self_repair(struct inq_world *w, int32_t cost, const char *label)
{
    w->stamina -= cost;
    inq_world_push_audio_cue(w, INQ_SFX_EQUIP, 0u, NULL);
    char line[INQ_WORLD_LOG_LINE_MAX];
    snprintf(line, sizeof line, "Repaired %.48s", label);
    inq_world_push_log(w, line);
}

bool inq_world_self_can_repair_inv(const struct inq_world *w, size_t inv_idx)
{
    if (!w || w->hp <= 0 || inv_idx >= w->inventory_count)
        return false;
    const struct inq_world_inv_item *item = &w->inventory[inv_idx];
    int32_t cost;
    return inq_world_inv_worn_id_count(item) > 0u &&
           !self_repair_error(w, inv_item_def(w, item), &cost);
}

bool inq_world_self_repair_inv(struct inq_world *w, size_t inv_idx)
{
    if (!w || w->hp <= 0 || inv_idx >= w->inventory_count)
        return false;
    const struct inq_world_inv_item *item = &w->inventory[inv_idx];
    if (inq_world_inv_worn_id_count(item) == 0u)
        return false;
    int32_t cost;
    const char *error = self_repair_error(w, inv_item_def(w, item), &cost);
    if (error) {
        inq_world_push_log(w, error);
        return false;
    }
    if (!inq_world_pop_inv_worn(w, inv_idx))
        return false;
    finish_self_repair(w, cost, item->vis_name[0] ? item->vis_name : item->item_id);
    return true;
}

bool inq_world_self_can_repair_equip(const struct inq_world *w, enum inq_equip_slot slot)
{
    if (!w || w->hp <= 0 || !inq_world_get_equip_durability(w, slot, NULL, NULL))
        return false;
    const struct inq_item_def *def = w->has_itm_db ? inq_itm_find(&w->itm_db, w->equip[slot]) : NULL;
    int32_t cost;
    return !self_repair_error(w, def, &cost);
}

bool inq_world_self_repair_equip(struct inq_world *w, enum inq_equip_slot slot)
{
    int32_t max_dur;
    if (!w || w->hp <= 0 || !inq_world_get_equip_durability(w, slot, NULL, &max_dur))
        return false;
    const struct inq_item_def *def = w->has_itm_db ? inq_itm_find(&w->itm_db, w->equip[slot]) : NULL;
    int32_t cost;
    const char *error = self_repair_error(w, def, &cost);
    if (error) {
        inq_world_push_log(w, error);
        return false;
    }
    if (!inq_world_set_equip_durability(w, slot, max_dur, max_dur))
        return false;
    const char *name = def ? def->vis_name : NULL;
    const char *label = name && name[0] ? name : w->equip[slot];
    finish_self_repair(w, cost, label);
    return true;
}

static int32_t self_identify_requirements(const struct inq_item_def *def, int32_t *cost)
{
    const int32_t req = def && def->dif_of_ident > 0 ? def->dif_of_ident : 1;
    *cost = clamp_coord((int64_t)req * 3, 3, 25);
    return req;
}

bool inq_world_self_can_identify_inv(const struct inq_world *w, size_t inv_idx)
{
    if (!w || w->hp <= 0 || inv_idx >= w->inventory_count)
        return false;
    const struct inq_world_inv_item *item = &w->inventory[inv_idx];
    if (inq_world_inv_unidentified_count(item) == 0u)
        return false;
    int32_t cost;
    const int32_t req = self_identify_requirements(inv_item_def(w, item), &cost);
    return inq_world_identify_skill(w) >= req && w->stamina >= cost;
}

bool inq_world_self_identify_inv(struct inq_world *w, size_t inv_idx)
{
    if (!w || w->hp <= 0 || inv_idx >= w->inventory_count)
        return false;
    const struct inq_world_inv_item *item = &w->inventory[inv_idx];
    if (inq_world_inv_unidentified_count(item) == 0u)
        return false;
    const struct inq_item_def *def = inv_item_def(w, item);
    int32_t cost;
    const int32_t req = self_identify_requirements(def, &cost);
    if (inq_world_identify_skill(w) < req) {
        inq_world_push_log(w, "Identification skill too low");
        return false;
    }
    if (w->stamina < cost) {
        inq_world_push_log(w, "Not enough Stamina");
        return false;
    }
    if (!inq_world_set_inv_unidentified(w, inv_idx, false))
        return false;
    w->stamina -= cost;
    inq_world_push_audio_cue(w, INQ_SFX_DIALOG_CLICK, 0u, NULL);
    const char *label = item->vis_name[0] ? item->vis_name : item->item_id;
    const char *name = def ? def->vis_name : NULL;
    if (name && name[0])
        label = name;
    char line[INQ_WORLD_LOG_LINE_MAX];
    snprintf(line, sizeof line, "Identified %.48s", label);
    inq_world_push_log(w, line);
    return true;
}

static size_t find_inventory_item(const struct inq_world *w, const char *id);

struct alchemy_recipe {
    uint16_t mask;
    const char *key;
    const char *fallback_name;
};

static const struct alchemy_recipe alchemy_recipes[] = {
    { INQ_ALCH_STR, "Str", "Potion of Strength" },
    { INQ_ALCH_DEX, "Dex", "Potion of Dexterity" },
    { INQ_ALCH_CON, "Con", "Potion of Constitution" },
    { INQ_ALCH_INT, "Int", "Potion of Intelligence" },
    { INQ_ALCH_SPD, "Spd", "Potion of Speed" },
    { INQ_ALCH_HEA, "Hea", "Potion of Healing" },
    { INQ_ALCH_MAN, "Man", "Potion of Mana" },
    { INQ_ALCH_STA, "Sta", "Potion of Stamina" },
    { INQ_ALCH_CLE, "Cle", "Purifying Potion" },

    { INQ_ALCH_STR | INQ_ALCH_DEX, "StrDex", "Potion of Accuracy" },
    { INQ_ALCH_STR | INQ_ALCH_CON, "StrCon", "Potion of Frost Protection" },
    { INQ_ALCH_STR | INQ_ALCH_INT, "StrInt", "Potion of Mind" },
    { INQ_ALCH_STR | INQ_ALCH_SPD, "StrSpd", "Potion of Tirelessness" },
    { INQ_ALCH_DEX | INQ_ALCH_CON, "DexCon", "Potion of Poison Protection" },
    { INQ_ALCH_DEX | INQ_ALCH_INT, "DexInt", "Potion of Perception" },
    { INQ_ALCH_DEX | INQ_ALCH_SPD, "DexSpd", "Potion of Defense" },
    { INQ_ALCH_CON | INQ_ALCH_INT, "ConInt", "Potion of Fire Protection" },
    { INQ_ALCH_CON | INQ_ALCH_SPD, "ConSpd", "Potion of Lightning Protection" },
    { INQ_ALCH_INT | INQ_ALCH_SPD, "IntSpd", "Potion of Witchcraft" },

    { INQ_ALCH_STR | INQ_ALCH_DEX | INQ_ALCH_CON, "StrDexCon", "Potion of Invulnerability" },
    { INQ_ALCH_STR | INQ_ALCH_DEX | INQ_ALCH_INT, "StrDexInt", "Potion of Wizardry" },
    { INQ_ALCH_STR | INQ_ALCH_DEX | INQ_ALCH_SPD, "StrDexSpd", "Potion of Blood" },
    { INQ_ALCH_STR | INQ_ALCH_CON | INQ_ALCH_INT, "StrConInt", "Potion of Endurance" },
    { INQ_ALCH_STR | INQ_ALCH_CON | INQ_ALCH_SPD, "StrConSpd", "Potion of Regeneration" },
    { INQ_ALCH_STR | INQ_ALCH_INT | INQ_ALCH_SPD, "StrIntSpd", "Potion of Mana Restoration" },
    { INQ_ALCH_DEX | INQ_ALCH_CON | INQ_ALCH_INT, "DexConInt", "Potion of Magic Resistance" },
    { INQ_ALCH_DEX | INQ_ALCH_CON | INQ_ALCH_SPD, "DexConSpd", "Potion of Invincibility" },
    { INQ_ALCH_DEX | INQ_ALCH_INT | INQ_ALCH_SPD, "DexIntSpd", "Potion of Mastery" },
    { INQ_ALCH_CON | INQ_ALCH_INT | INQ_ALCH_SPD, "ConIntSpd", "Potion of Elements" },

    { INQ_ALCH_STR | INQ_ALCH_DEX | INQ_ALCH_CON | INQ_ALCH_INT, "StrDexConInt", "Elixir of Strength" },
    { INQ_ALCH_STR | INQ_ALCH_DEX | INQ_ALCH_CON | INQ_ALCH_SPD, "StrDexConSpd", "Elixir of Constitution" },
    { INQ_ALCH_STR | INQ_ALCH_CON | INQ_ALCH_INT | INQ_ALCH_SPD, "StrConIntSpd", "Elixir of Intelligence" },
    { INQ_ALCH_STR | INQ_ALCH_DEX | INQ_ALCH_INT | INQ_ALCH_SPD, "StrDexIntSpd", "Elixir of Speed" },
    { INQ_ALCH_DEX | INQ_ALCH_CON | INQ_ALCH_INT | INQ_ALCH_SPD, "DexConIntSpd", "Elixir of Dexterity" },

    { INQ_ALCH_STR | INQ_ALCH_HEA, "StrHea", "Potion of Treatment" },
    { INQ_ALCH_STR | INQ_ALCH_MAN, "StrMan", "Potion of Concentration" },
    { INQ_ALCH_STR | INQ_ALCH_STA, "StrSta", "Potion of Courage" },
    { INQ_ALCH_DEX | INQ_ALCH_HEA, "DexHea", "Potion of Antidote" },
    { INQ_ALCH_DEX | INQ_ALCH_MAN, "DexMan", "Potion of Freedom" },
    { INQ_ALCH_DEX | INQ_ALCH_STA, "DexSta", "Potion of Resting" },
    { INQ_ALCH_CON | INQ_ALCH_HEA, "ConHea", "Potion of Cure Disease" },
    { INQ_ALCH_CON | INQ_ALCH_MAN, "ConMan", "Potion of Remove Curse" },
    { INQ_ALCH_CON | INQ_ALCH_STA, "ConSta", "Potion of Sobriety" },
    { INQ_ALCH_INT | INQ_ALCH_HEA, "IntHea", "Potion of Sanity" },
    { INQ_ALCH_INT | INQ_ALCH_MAN, "IntMan", "Potion of Resolution" },
    { INQ_ALCH_INT | INQ_ALCH_STA, "IntSta", "Potion of Sight" },
    { INQ_ALCH_SPD | INQ_ALCH_HEA, "SpdHea", "Potion of Survival" },
    { INQ_ALCH_SPD | INQ_ALCH_MAN, "SpdMan", "Potion of Magic" },
    { INQ_ALCH_SPD | INQ_ALCH_STA, "SpdSta", "Potion of Energy" },
};

static const struct alchemy_recipe *alchemy_recipe_by_mask(uint16_t mask)
{
    for (size_t i = 0; i < sizeof alchemy_recipes / sizeof alchemy_recipes[0]; ++i) {
        if (alchemy_recipes[i].mask == mask)
            return &alchemy_recipes[i];
    }
    return NULL;
}

static void alchemy_format_title(const struct inq_world *w, const struct alchemy_recipe *r,
                                 uint8_t quality, char *out, size_t cap)
{
    static const char *const prefixes[] = { "Bad", "Acceptable", "Efficient",
                                            "Perfect", "Miraculous" };
    const char *prefix = prefixes[quality - 1u];
    const char *name = r->fallback_name;
    if (w) {
        char pre_key[16];
        char name_key[32];
        snprintf(pre_key, sizeof pre_key, "ItemPotPre_%u", (unsigned)quality);
        snprintf(name_key, sizeof name_key, "ItemPot_%s", r->key);
        prefix = inq_world_ui_text(w, pre_key, prefix);
        name = inq_world_ui_text(w, name_key, name);
    }
    snprintf(out, cap, "%s %s", prefix, name);
}

static void alchemy_fill_info(const struct inq_world *w, const struct alchemy_recipe *recipe,
                              uint8_t quality, struct inq_alchemy_potion_info *out)
{
    if (!out)
        return;

    out->mask = recipe->mask;
    out->quality = quality;
    snprintf(out->key, sizeof out->key, "%s", recipe->key);
    alchemy_format_title(w, recipe, quality, out->title, sizeof out->title);
}

bool inq_world_alchemy_parse_potion(const struct inq_world *w, const char *item_id,
                                    struct inq_alchemy_potion_info *out)
{
    char id[32];
    if (!item_id || !item_id[0] || !lower_copy_token(item_id, id, sizeof id))
        return false;

    const struct alchemy_recipe *recipe = NULL;
    uint8_t quality = 1u;
    if (strcmp(id, "lektvar") == 0 || strcmp(id, "lektvarzivota") == 0) {
        recipe = alchemy_recipe_by_mask(INQ_ALCH_HEA);
    } else if (strcmp(id, "lektvarmany") == 0) {
        recipe = alchemy_recipe_by_mask(INQ_ALCH_MAN);
    } else if (strcmp(id, "lektvarstaminy") == 0) {
        recipe = alchemy_recipe_by_mask(INQ_ALCH_STA);
    } else {
        const size_t len = strlen(id);
        if (len < 8u || strncmp(id, "pot_", 4u) != 0 ||
            id[len - 3u] != '_' || id[len - 2u] != 'k' ||
            id[len - 1u] < '1' || id[len - 1u] > '5')
            return false;

        quality = (uint8_t)(id[len - 1u] - '0');
        id[len - 3u] = '\0';
        for (size_t i = 0; i < sizeof alchemy_recipes / sizeof alchemy_recipes[0]; ++i) {
            char key[sizeof out->key];
            if (lower_copy_token(alchemy_recipes[i].key, key, sizeof key) &&
                strcmp(id + 4, key) == 0) {
                recipe = &alchemy_recipes[i];
                break;
            }
        }
    }

    if (!recipe)
        return false;

    alchemy_fill_info(w, recipe, quality, out);
    return true;
}

bool inq_world_alchemy_is_potion(const struct inq_world *w, size_t inv_idx)
{
    return w && inv_idx < w->inventory_count &&
           w->inventory[inv_idx].count > inq_world_inv_unidentified_count(&w->inventory[inv_idx]) &&
           inq_world_alchemy_parse_potion(w, w->inventory[inv_idx].item_id, NULL);
}

static void alchemy_item_id(char *out, size_t cap, const char *key, uint8_t quality)
{
    snprintf(out, cap, "Pot_%s_k%u", key, (unsigned)quality);
}

static bool validate_alchemy_mix(const struct inq_world *w, size_t idx_a, size_t idx_b,
                                 struct inq_alchemy_potion_info *out_result,
                                 int32_t *out_stam_cost, const char **out_err)
{
    if (out_err)
        *out_err = "Cannot mix these potions";
    if (!w || w->hp <= 0 || idx_a >= w->inventory_count || idx_b >= w->inventory_count)
        return false;

    const struct inq_world_inv_item *item_a = &w->inventory[idx_a];
    const struct inq_world_inv_item *item_b = &w->inventory[idx_b];
    const uint32_t unidentified_a = inq_world_inv_unidentified_count(item_a);
    const uint32_t unidentified_b = inq_world_inv_unidentified_count(item_b);
    if (item_a->count <= unidentified_a || item_b->count <= unidentified_b ||
        (idx_a == idx_b && item_a->count - unidentified_a < 2u))
        return false;

    struct inq_alchemy_potion_info a, b;
    if (!inq_world_alchemy_parse_potion(NULL, item_a->item_id, &a) ||
        !inq_world_alchemy_parse_potion(NULL, item_b->item_id, &b))
        return false;

    const int32_t skill = inq_world_alchemy_skill(w);
    const int32_t mastery = (int32_t)inq_world_skill_mastery(skill);
    if (skill < 1) {
        if (out_err)
            *out_err = "Alchemy skill too low";
        return false;
    }

    const struct alchemy_recipe *recipe;
    uint8_t target_q;
    int32_t req_skill;
    if (a.mask == b.mask) {
        if (a.quality != b.quality || a.quality >= 5u)
            return false;
        recipe = alchemy_recipe_by_mask(a.mask);
        target_q = (uint8_t)(a.quality + 1u);
        req_skill = 1 + 5 * (a.quality - 1);
    } else {
        if ((a.mask & b.mask) != 0u)
            return false;

        const uint16_t comb = (uint16_t)(a.mask | b.mask);
        recipe = alchemy_recipe_by_mask(comb);
        if (!recipe)
            return false;

        int ess = 0;
        for (uint16_t bits = comb; bits != 0u; bits = (uint16_t)(bits & (bits - 1u)))
            ++ess;
        req_skill = ess <= 2 ? 1 : ess == 3 ? 6 : 11;

        const uint8_t avg_q = (uint8_t)((a.quality + b.quality) / 2u);
        const uint8_t max_q = (uint8_t)(mastery + 1 <= 5 ? mastery + 1 : 5);
        target_q = avg_q > max_q ? max_q : avg_q;
    }

    if (skill < req_skill) {
        if (out_err)
            *out_err = "Alchemy skill too low";
        return false;
    }

    const int32_t cost = 5 * (int32_t)(target_q < 4u ? target_q : 4u);
    if (w->stamina < cost) {
        if (out_err)
            *out_err = "Not enough Stamina";
        return false;
    }

    char out_id[32];
    alchemy_item_id(out_id, sizeof out_id, recipe->key, target_q);
    const size_t existing = find_inventory_item(w, out_id);
    const bool frees_slot = idx_a == idx_b ? item_a->count == 2u :
                            (item_a->count == 1u || item_b->count == 1u);
    if (existing < w->inventory_count ? w->inventory[existing].count == UINT32_MAX :
        (!frees_slot && w->inventory_count >= INQ_WORLD_MAX_INVENTORY)) {
        if (out_err)
            *out_err = "Inventory full";
        return false;
    }

    alchemy_fill_info(w, recipe, target_q, out_result);
    if (out_stam_cost)
        *out_stam_cost = cost;
    if (out_err)
        *out_err = NULL;
    return true;
}

bool inq_world_alchemy_can_mix(const struct inq_world *w, size_t idx_a, size_t idx_b,
                               struct inq_alchemy_potion_info *out_result)
{
    return validate_alchemy_mix(w, idx_a, idx_b, out_result, NULL, NULL);
}

static void alchemy_consume(struct inq_world *w, size_t idx, uint32_t count)
{
    struct inq_world_inv_item *item = &w->inventory[idx];
    item->count -= count;
    if (item->count == 0u) {
        inq_world_clear_inv_item_meta(w, item->item_id);
        --w->inventory_count;
        if (idx < w->inventory_count)
            memmove(item, item + 1, (w->inventory_count - idx) * sizeof *item);
    } else {
        item->unidentified = inq_world_inv_unidentified_count(item) > 0u;
    }
}

bool inq_world_alchemy_mix(struct inq_world *w, size_t idx_a, size_t idx_b)
{
    struct inq_alchemy_potion_info result;
    int32_t stam_cost;
    const char *err;
    if (!validate_alchemy_mix(w, idx_a, idx_b, &result, &stam_cost, &err)) {
        if (w && err)
            inq_world_push_log(w, err);
        return false;
    }

    if (idx_a == idx_b) {
        alchemy_consume(w, idx_a, 2u);
    } else {
        alchemy_consume(w, idx_a > idx_b ? idx_a : idx_b, 1u);
        alchemy_consume(w, idx_a < idx_b ? idx_a : idx_b, 1u);
    }

    w->stamina -= stam_cost;
    w->alchemy_slot_a = -1;
    char out_id[32];
    alchemy_item_id(out_id, sizeof out_id, result.key, result.quality);
    inq_world_add_inventory(w, out_id, result.title, 1u);
    inq_world_push_audio_cue(w, INQ_SFX_POTION, 0u, NULL);

    char line[INQ_WORLD_LOG_LINE_MAX];
    snprintf(line, sizeof line, "Mixed %.48s", result.title);
    inq_world_push_log(w, line);
    return true;
}

int32_t inq_world_potion_buff_ticks(const struct inq_world *w, const char *buff_key)
{
    if (!w || w->script_flag_count == 0u || !buff_key || !buff_key[0])
        return 0;

    char key[sizeof w->script_flags[0].name];
    if (!lower_copy_token(buff_key, key, sizeof key))
        return 0;
    return get_script_var(w, "$pot_buff", key);
}

bool inq_world_set_potion_buff(struct inq_world *w, const char *buff_key, int32_t ticks)
{
    if (!w || !buff_key || !buff_key[0])
        return false;

    char key[sizeof w->script_flags[0].name];
    if (!lower_copy_token(buff_key, key, sizeof key))
        return false;
    return write_dlg_var(w, "$pot_buff", key, ticks >= 0 ? ticks : 0);
}

void inq_world_tick_potion_buffs(struct inq_world *w)
{
    if (!w || w->script_flag_count == 0u)
        return;

    for (size_t i = 0; i < w->script_flag_count; ++i) {
        if (strcmp(w->script_flags[i].scope, "$pot_buff") == 0 && w->script_flags[i].value > 0)
            --w->script_flags[i].value;
    }
}

void inq_world_trade_close(struct inq_world *w)
{
    if (w) {
        w->trade_npc_index = -1;
        w->trade_mode = 0u;
    }
}

static int32_t find_item_owner_container_xy(const struct inq_world *w, int32_t ix, int32_t iy);
static int32_t find_item_owner_container(const struct inq_world *w,
                                         const struct inq_world_item *item);
static bool item_loot_unidentified(const struct inq_item_def *def);
static int award_ground_item(struct inq_world *w, struct inq_world_item *item,
                             bool *out_unidentified);

bool inq_world_container_scope(const struct inq_world *w, const struct inq_world_object *obj,
                               const char *prefix, char *out, size_t cap)
{
    if (!w || !obj || !prefix || !out || cap < 21u || !w->level_name[0])
        return false;
    struct inq_hash64 hash;
    inq_hash64_init(&hash);
    hash_lower_cstr(&hash, w->level_name);
    hash_lower_cstr(&hash, obj->name);
    inq_hash64_u64_le(&hash, (uint64_t)obj->map_index);
    int n = snprintf(out, cap, "%s%016" PRIx64, prefix, inq_hash64_finish(&hash));
    return n > 0 && (size_t)n < cap;
}

static const struct inq_world_object *container_obj(const struct inq_world *w)
{
    if (!w || w->container_obj_index < 0 || (size_t)w->container_obj_index >= w->object_count)
        return NULL;
    const struct inq_world_object *obj = &w->objects[w->container_obj_index];
    return obj->kind == INQ_OBJ_CONTAINER ? obj : NULL;
}

static struct inq_world_object *container_obj_mut(struct inq_world *w)
{
    return container_obj(w) ? &w->objects[w->container_obj_index] : NULL;
}

bool inq_world_container_is_open(const struct inq_world *w)
{
    return container_obj(w) != NULL;
}

void inq_world_container_close(struct inq_world *w)
{
    if (w)
        w->container_obj_index = -1;
}

enum container_scope_key {
    CONT_COUNT, CONT_WORN, CONT_DUR, CONT_REM,
    CONT_UNID, CONT_UNID_WORN, CONT_UNID_DUR, CONT_UNID_REM, CONT_SCOPE_COUNT
};

struct container_scopes {
    char keys[CONT_SCOPE_COUNT][22];
};

static bool container_scopes_init(const struct inq_world *w, const struct inq_world_object *obj,
                                   struct container_scopes *scopes)
{
    static const char *const prefixes[CONT_SCOPE_COUNT] = {
        "$ci:", "$cw:", "$cd:", "$cr:", "$cu:", "$cuw:", "$cud:", "$cur:"
    };
    for (size_t i = 0u; i < CONT_SCOPE_COUNT; ++i)
        if (!inq_world_container_scope(w, obj, prefixes[i], scopes->keys[i],
                                       sizeof(scopes->keys[i])))
            return false;
    return true;
}

static bool is_container_random_slot(const struct inq_world *w, const struct inq_map_item *mi,
                                     int32_t owner)
{
    return mi->kind == 1u && !mi->item_id[0] && mi->sub < 7u &&
           find_item_owner_container_xy(w, mi->x, mi->y) == owner;
}

static size_t container_candidate_rank(const struct inq_item_def *def, uint8_t category,
                                       uint8_t tier)
{
    static const uint32_t types[] = {
        (1u << 0) | (1u << 7) | (1u << 8) | (1u << 9) | (1u << 12),
        (1u << 1) | (1u << 2),
        1u << 2,
        1u << 3,
        (1u << 4) | (1u << 10) | (1u << 11),
        (1u << 5) | (1u << 15) | (1u << 16),
        (1u << 13) | (1u << 14)
    };
    if (def->type >= 32u || !(types[category] & (UINT32_C(1) << def->type)))
        return 2u;
    return tier <= 5u && def->price <= (int32_t)tier * 250 ? 0u : 1u;
}

static bool materialize_container_random_slots(struct inq_world *w, const struct inq_world_object *obj)
{
    if (!w || !obj || !w->has_level_map || !w->has_itm_db || w->itm_db.count == 0u)
        return true;
    uint8_t val;
    if (lookup_level_delta_for_level(w, w->level_name, 2u, obj->map_index, &val) &&
        (val & INQ_CONT_DELTA_MATERIALIZED) != 0u)
        return true;

    const int32_t owner = (int32_t)(obj - w->objects);
    size_t match_count = 0u;
    for (size_t m = 0u; m < w->level_map.item_count; ++m)
        if (is_container_random_slot(w, &w->level_map.items[m], owner))
            ++match_count;
    if (match_count == 0u)
        return true;

    char count_scope[21], unid_scope[21];
    if (!inq_world_container_scope(w, obj, "$ci:", count_scope, sizeof(count_scope)) ||
        !inq_world_container_scope(w, obj, "$cu:", unid_scope, sizeof(unid_scope)) ||
        match_count > SIZE_MAX / 2u ||
        !ensure_level_delta_slot(w, 2u, obj->map_index) ||
        !reserve_script_vars(w, match_count * 2u))
        return false;

    struct inq_hash64 base_hash;
    inq_hash64_init(&base_hash);
    hash_lower_cstr(&base_hash, w->level_name);
    inq_hash64_u64_le(&base_hash, (uint64_t)obj->map_index);
    for (size_t m = 0u; m < w->level_map.item_count; ++m) {
        const struct inq_map_item *mi = &w->level_map.items[m];
        if (!is_container_random_slot(w, mi, owner))
            continue;
        struct inq_hash64 hash = base_hash;
        inq_hash64_u64_le(&hash, (uint64_t)m);

        char item_lower[sizeof(((struct inq_world_container_row *)0)->item_id)];
        size_t counts[3] = { 0u };
        for (size_t i = 0u; i < w->itm_db.count; ++i) {
            const struct inq_item_def *def = &w->itm_db.items[i];
            if (lower_copy_token(def->name, item_lower, sizeof(item_lower)))
                ++counts[container_candidate_rank(def, mi->sub, mi->count)];
        }
        size_t rank = counts[0] ? 0u : counts[1] ? 1u : 2u;
        if (counts[rank] == 0u)
            continue;
        size_t pick = (size_t)(inq_hash64_finish(&hash) % counts[rank]);
        for (size_t i = 0u; i < w->itm_db.count; ++i) {
            const struct inq_item_def *def = &w->itm_db.items[i];
            if (container_candidate_rank(def, mi->sub, mi->count) != rank ||
                !lower_copy_token(def->name, item_lower, sizeof(item_lower)))
                continue;
            if (pick > 0u) {
                --pick;
                continue;
            }
            int32_t count = clamp_coord((int64_t)get_script_var(w, count_scope, item_lower) + 1,
                                        1, INT32_MAX);
            set_script_var(w, count_scope, item_lower, count);
            if (item_loot_unidentified(def)) {
                int32_t unid = clamp_coord((int64_t)get_script_var(w, unid_scope, item_lower) + 1,
                                           1, count);
                set_script_var(w, unid_scope, item_lower, unid);
            }
            break;
        }
    }
    return merge_level_delta_bits(w, 2u, obj->map_index, INQ_CONT_DELTA_MATERIALIZED, 0u);
}

struct container_worn_pool {
    uint32_t count, rem;
    int32_t dur;
};

static struct container_worn_pool container_read_pool(const struct inq_world *w,
    const struct container_scopes *scopes, size_t key, const char *id, uint32_t cap,
    int32_t max_dur)
{
    struct container_worn_pool pool = { .dur = max_dur };
    if (cap == 0u || max_dur <= 0)
        return pool;
    int32_t dur = get_script_var(w, scopes->keys[key + 1u], id);
    if (dur <= 0)
        return pool;
    pool.count = (uint32_t)clamp_coord(get_script_var(w, scopes->keys[key], id), 0, (int32_t)cap);
    if (pool.count > 0u) {
        pool.dur = clamp_coord(dur - 1, 0, max_dur - 1);
        int32_t rem = get_script_var(w, scopes->keys[key + 2u], id);
        pool.rem = worn_pool_remainder(pool.count, pool.dur, rem > 0 ? (uint32_t)rem : 0u,
                                       max_dur);
    }
    return pool;
}

static void container_write_pool(struct inq_world *w, const struct container_scopes *scopes,
                                 size_t key, const char *id, struct container_worn_pool pool)
{
    const char *keys[] = { scopes->keys[key], scopes->keys[key + 1u], scopes->keys[key + 2u] };
    write_inv_pool_meta(w, id, keys, pool.count, pool.dur, pool.rem, false);
}

static void container_row_label(struct inq_world_container_row *row, const struct inq_item_def *def,
                                const char *id, const char *fallback)
{
    const char *label = def && def->vis_name && def->vis_name[0] ? def->vis_name : fallback;
    copy_slice(row->item_id, sizeof(row->item_id), id, strlen(id));
    copy_slice(row->vis_name, sizeof(row->vis_name), label, strlen(label));
    row->max_durability = def ? def->max_durability : 0;
}

size_t inq_world_container_list(const struct inq_world *w, struct inq_world_container_row *out,
                                size_t cap)
{
    const struct inq_world_object *obj = container_obj(w);
    if (!obj)
        return 0u;
    size_t count = 0u;
    for (size_t j = 0u; j < w->ground_item_count && count < INQ_WORLD_CONTAINER_MAX_ROWS; ++j) {
        const struct inq_world_item *item = &w->ground_items[j];
        if (item->collected || item->kind != 1u || !item->item_id[0] ||
            find_item_owner_container(w, item) != w->container_obj_index)
            continue;
        if (out && count < cap) {
            const struct inq_item_def *def = w->has_itm_db ? inq_itm_find(&w->itm_db, item->item_id) : NULL;
            struct inq_world_container_row *row = &out[count];
            *row = (struct inq_world_container_row){
                .is_map_item = true, .map_item_idx = j, .count = item->count ? item->count : 1u
            };
            container_row_label(row, def, item->item_id, item->vis_name[0] ? item->vis_name : item->item_id);
            row->unidentified_count = item_loot_unidentified(def) ? row->count : 0u;
            row->durability = row->min_durability = row->max_durability;
        }
        ++count;
    }

    struct container_scopes scopes;
    if (count == INQ_WORLD_CONTAINER_MAX_ROWS || !container_scopes_init(w, obj, &scopes))
        return count;
    for (size_t j = 0u; j < w->script_flag_count && count < INQ_WORLD_CONTAINER_MAX_ROWS; ++j) {
        const struct inq_world_script_var *var = &w->script_flags[j];
        if (var->value <= 0 || strcmp(var->scope, scopes.keys[CONT_COUNT]) != 0)
            continue;
        if (out && count < cap) {
            const struct inq_item_def *def = w->has_itm_db ? inq_itm_find(&w->itm_db, var->name) : NULL;
            struct inq_world_container_row *row = &out[count];
            *row = (struct inq_world_container_row){ .count = (uint32_t)var->value };
            container_row_label(row, def, def ? def->name : var->name, var->name);
            row->unidentified_count = (uint32_t)clamp_coord(
                get_script_var(w, scopes.keys[CONT_UNID], var->name), 0, var->value);
            const struct container_worn_pool pool = container_read_pool(
                w, &scopes, CONT_WORN, var->name, row->count - row->unidentified_count,
                row->max_durability);
            row->worn_id_count = pool.count;
            row->min_durability = pool.dur;
            row->durability = pool.dur + (pool.rem > 0u ? 1 : 0);
        }
        ++count;
    }
    return count;
}

size_t inq_world_container_item_count(const struct inq_world *w)
{
    return inq_world_container_list(w, NULL, 0u);
}

static void update_container_looted_flag(struct inq_world *w, struct inq_world_object *obj)
{
    obj->looted = inq_world_container_item_count(w) == 0u;
    (void)merge_level_delta_bits(w, 2u, obj->map_index,
                                 obj->looted ? INQ_CONT_DELTA_LOOTED : 0u,
                                 obj->looted ? 0u : INQ_CONT_DELTA_LOOTED);
}

static void container_log_transfer(struct inq_world *w, const char *action, const char *id,
                                   const char *label, bool unidentified)
{
    char line[INQ_WORLD_LOG_LINE_MAX];
    snprintf(line, sizeof(line), "%s %s", action,
             unidentified ? inq_world_item_unidentified_label(w, id) : label);
    inq_world_push_log(w, line);
}

static bool container_take_row(struct inq_world *w, size_t row_idx, bool batch)
{
    struct inq_world_object *obj = container_obj_mut(w);
    struct inq_world_container_row rows[INQ_WORLD_CONTAINER_MAX_ROWS];
    if (!obj || row_idx >= inq_world_container_list(w, rows, INQ_WORLD_CONTAINER_MAX_ROWS) ||
        !ensure_level_delta_slot(w, 2u, obj->map_index))
        return false;
    const struct inq_world_container_row *row = &rows[row_idx];
    const char *id = row->item_id;
    if (row->is_map_item) {
        bool unid;
        int result = award_ground_item(w, &w->ground_items[row->map_item_idx], &unid);
        if (result <= 0) {
            if (result == 0)
                inq_world_push_log(w, "Inventory full");
            return false;
        }
        container_log_transfer(w, "Picked up", id, row->vis_name, unid);
        update_container_looted_flag(w, obj);
        return true;
    }

    struct container_scopes scopes;
    if (!container_scopes_init(w, obj, &scopes))
        return false;
    char item_lower[sizeof(w->script_flags[0].name)];
    if (!lower_copy_token(id, item_lower, sizeof(item_lower)))
        return false;
    if (eq_ascii_ci(id, "Zlato")) {
        int64_t cur_gold = w->gold < 0 ? 0 : w->gold;
        uint32_t max_units = cur_gold >= INT32_MAX ? 0u : (uint32_t)((INT32_MAX - cur_gold) / 10);
        uint32_t take_n = batch ? (row->count < max_units ? row->count : max_units)
                                : (max_units >= 1u ? 1u : 0u);
        if (take_n == 0u) {
            inq_world_push_log(w, "Cannot carry more gold.");
            return false;
        }
        int32_t gain = (int32_t)(take_n * 10u);
        w->gold += gain;
        set_script_var(w, scopes.keys[CONT_COUNT], item_lower, (int32_t)(row->count - take_n));
        inq_world_push_audio_cue(w, INQ_SFX_GOLD_GAIN, 0u, NULL);
        char line[INQ_WORLD_LOG_LINE_MAX];
        snprintf(line, sizeof(line), "Found %" PRId32 " gold", gain);
        inq_world_push_log(w, line);
        update_container_looted_flag(w, obj);
        return true;
    }

    const uint32_t id_cap = row->count - row->unidentified_count;
    const bool taking_unid = id_cap == 0u;
    const uint32_t avail = taking_unid ? row->unidentified_count : id_cap;
    const uint32_t want = batch ? avail : 1u;
    const size_t key = taking_unid ? CONT_UNID_WORN : CONT_WORN;
    const int32_t max_dur = row->max_durability;
    struct container_worn_pool pool = container_read_pool(w, &scopes, key, item_lower, avail, max_dur);
    size_t slot = find_inventory_item(w, id);
    if (slot == w->inventory_count && w->inventory_count >= INQ_WORLD_MAX_INVENTORY) {
        inq_world_push_log(w, "Inventory full");
        return false;
    }
    const struct inq_world_inv_item *existing = slot < w->inventory_count ? &w->inventory[slot] : NULL;
    const uint32_t inv_room = existing ? (UINT32_MAX - existing->count) : UINT32_MAX;
    const uint32_t cur_uid = inq_world_inv_unidentified_count(existing);
    const uint32_t uid_room = cur_uid >= (uint32_t)INT32_MAX ? 0u : (uint32_t)INT32_MAX - cur_uid;
    uint32_t e_wid = 0u, e_rid = 0u, e_wu = 0u, e_ru = 0u;
    int32_t e_qid = max_dur, e_qu = max_dur;
    if (existing && max_dur > 0)
        extract_inv_pools(existing, max_dur, &e_wid, &e_qid, &e_rid, &e_wu, &e_qu, &e_ru);
    const uint64_t cur_worn = (uint64_t)e_wid + e_wu;
    const uint32_t worn_room = cur_worn >= (uint64_t)INT32_MAX
        ? 0u : (uint32_t)((uint64_t)INT32_MAX - cur_worn);

    uint32_t take_n = want;
    if (take_n > inv_room)
        take_n = inv_room;
    if (taking_unid && take_n > uid_room)
        take_n = uid_room;
    if (pool.count > 0u && worn_room < pool.count && take_n > worn_room)
        take_n = worn_room;
    if (take_n == 0u || !reserve_script_vars(w, 16u) ||
        !inq_world_add_inventory(w, id, row->vis_name, take_n))
        return false;
    slot = find_inventory_item(w, id);
    struct inq_world_inv_item *item = &w->inventory[slot];
    if (taking_unid) {
        (void)write_dlg_var(w, "$inv_uid", item_lower, (int32_t)(cur_uid + take_n));
        item->unidentified_count = cur_uid + take_n;
        item->unidentified = true;
        set_script_var(w, scopes.keys[CONT_UNID], item_lower, (int32_t)(row->unidentified_count - take_n));
    }
    const uint32_t take_worn = pool.count < take_n ? pool.count : take_n;
    if (take_worn > 0u && max_dur > 0) {
        const uint32_t hi_taken = pool.rem < take_worn ? pool.rem : take_worn;
        const int32_t took_dur = hi_taken == take_worn ? pool.dur + 1 : pool.dur;
        const uint32_t took_rem = hi_taken == take_worn ? 0u : hi_taken;
        uint32_t wid = 0u, rid = 0u, wu = 0u, ru = 0u;
        int32_t qid = max_dur, qu = max_dur;
        extract_inv_pools(item, max_dur, &wid, &qid, &rid, &wu, &qu, &ru);
        if (taking_unid)
            worn_pool_merge(wu, qu, ru, take_worn, took_dur, took_rem, max_dur, &wu, &qu, &ru);
        else
            worn_pool_merge(wid, qid, rid, take_worn, took_dur, took_rem, max_dur, &wid, &qid, &rid);
        (void)set_inv_worn_pools(w, slot, wid, qid, rid, wu, qu, ru);
        pool.count -= take_worn;
        pool.rem = pool.count > 0u ? pool.rem - hi_taken : 0u;
        container_write_pool(w, &scopes, key, item_lower, pool);
    }
    set_script_var(w, scopes.keys[CONT_COUNT], item_lower, (int32_t)(row->count - take_n));
    inq_world_push_audio_cue(w, INQ_SFX_ITEM_PICKUP, 0u, NULL);
    container_log_transfer(w, "Picked up", id, row->vis_name, taking_unid);
    update_container_looted_flag(w, obj);
    return true;
}

bool inq_world_container_take(struct inq_world *w, size_t row_idx)
{
    return container_take_row(w, row_idx, false);
}

bool inq_world_container_take_all(struct inq_world *w)
{
    bool any_taken = false;
    size_t i = 0u, steps = 0u;
    const size_t max_steps = INQ_WORLD_CONTAINER_MAX_ROWS * 3u;
    while (i < inq_world_container_item_count(w) && steps < max_steps) {
        if (container_take_row(w, i, true))
            any_taken = true;
        else
            ++i;
        ++steps;
    }
    return any_taken;
}

bool inq_world_container_store(struct inq_world *w, size_t inv_idx)
{
    struct inq_world_object *obj = container_obj_mut(w);
    if (!obj || inv_idx >= w->inventory_count)
        return false;
    struct inq_world_inv_item *item = &w->inventory[inv_idx];
    struct container_scopes scopes;
    char item_lower[sizeof(item->item_id)];
    if (item->count == 0u || !container_scopes_init(w, obj, &scopes) ||
        !lower_copy_token(item->item_id, item_lower, sizeof(item_lower)))
        return false;
    const int32_t count = clamp_coord(get_script_var(w, scopes.keys[CONT_COUNT], item_lower),
                                     0, INT32_MAX);
    if (count == INT32_MAX ||
        (count == 0 && inq_world_container_item_count(w) >= INQ_WORLD_CONTAINER_MAX_ROWS) ||
        !ensure_level_delta_slot(w, 2u, obj->map_index) ||
        !reserve_script_vars(w, 16u))
        return false;

    const int32_t max_dur = inv_max_durability(w, item);
    uint32_t wid, rid, wu, ru;
    int32_t qid, qu;
    extract_inv_pools(item, max_dur, &wid, &qid, &rid, &wu, &qu, &ru);
    const uint32_t uid = inq_world_inv_unidentified_count(item);
    const bool storing_unid = item->count == uid;
    const bool worn_unid = storing_unid && wu > 0u && max_dur > 0;
    int32_t durability = max_dur;
    if (wid > 0u) {
        durability = inq_world_inv_next_worn_durability(item);
    } else if (worn_unid) {
        qu = clamp_coord(qu, 0, max_dur - 1);
        ru = worn_pool_remainder(wu, qu, ru, max_dur);
        durability = qu + (ru > 0u ? 1 : 0);
    }
    if (storing_unid && uid - 1u > (uint32_t)INT32_MAX)
        return false;
    char line[INQ_WORLD_LOG_LINE_MAX];
    const char *label = storing_unid ? inq_world_item_unidentified_label(w, item->item_id) :
                        item->vis_name[0] ? item->vis_name : item->item_id;
    snprintf(line, sizeof(line), "Stored %s", label);

    if (item->count == 1u) {
        inq_world_clear_inv_item_meta(w, item->item_id);
        --w->inventory_count;
        if (inv_idx < w->inventory_count)
            memmove(item, item + 1, (w->inventory_count - inv_idx) * sizeof(*item));
    } else {
        if (wid > 0u && !inq_world_pop_inv_worn(w, inv_idx))
            return false;
        if (storing_unid) {
            (void)write_dlg_var(w, "$inv_uid", item_lower, (int32_t)(uid - 1u));
            item->unidentified_count = uid - 1u;
            item->unidentified = uid > 1u;
        }
        --item->count;
        if (worn_unid) {
            --wu;
            ru = wu > 0u && ru > 0u ? ru - 1u : 0u;
            (void)set_inv_worn_pools(w, inv_idx, wid, qid, rid, wu, qu, ru);
        }
    }

    const uint32_t unid = (uint32_t)clamp_coord(
        get_script_var(w, scopes.keys[CONT_UNID], item_lower), 0, count);
    if (durability < max_dur) {
        const size_t key = storing_unid ? CONT_UNID_WORN : CONT_WORN;
        struct container_worn_pool pool = container_read_pool(
            w, &scopes, key, item_lower, storing_unid ? unid : (uint32_t)count - unid, max_dur);
        worn_pool_push(pool.count, pool.dur, pool.rem, durability, max_dur,
                       &pool.count, &pool.dur, &pool.rem);
        container_write_pool(w, &scopes, key, item_lower, pool);
    }
    if (storing_unid)
        set_script_var(w, scopes.keys[CONT_UNID], item_lower, (int32_t)(unid + 1u));
    set_script_var(w, scopes.keys[CONT_COUNT], item_lower, count + 1);
    (void)merge_level_delta_bits(w, 2u, obj->map_index, 0u, INQ_CONT_DELTA_LOOTED);
    obj->looted = false;
    inq_world_push_audio_cue(w, INQ_SFX_ITEM_PICKUP, 0u, NULL);
    inq_world_push_log(w, line);
    return true;
}

uint64_t inq_world_visible_npc_hash(const struct inq_world *w, uint32_t vw, uint32_t vh)
{
    struct inq_hash64 h;
    inq_hash64_init(&h);
    if (w) {
        int64_t left = (int64_t)w->cam_x - 160, top = (int64_t)w->cam_y - 160;
        int64_t right = (int64_t)w->cam_x + (vw ? vw : 800u) + 160;
        int64_t bottom = (int64_t)w->cam_y + (vh ? vh : 600u) + 160;
        for (size_t i = 0; i < w->npc_count; ++i) {
            const struct inq_world_npc *npc = &w->npcs[i];
            if (npc->x < left || npc->x > right || npc->y < top || npc->y > bottom)
                continue;
            inq_hash64_u32_le(&h, (uint32_t)i);
            inq_hash64_u32_le(&h, (uint32_t)npc->x);
            inq_hash64_u32_le(&h, (uint32_t)npc->y);
            inq_hash64_u32_le(&h, npc->dir);
            inq_hash64_u32_le(&h, npc->moving ? 1u : 0u);
        }
    }
    return inq_hash64_finish(&h);
}

uint64_t inq_world_object_state_hash(const struct inq_world *w)
{
    struct inq_hash64 h;
    inq_hash64_init(&h);
    if (w) {
        for (size_t i = 0; i < w->object_count; ++i) {
            const struct inq_world_object *obj = &w->objects[i];
            inq_hash64_u32_le(&h, obj->opened ? 1u : 0u);
            inq_hash64_u32_le(&h, obj->locked ? 1u : 0u);
            inq_hash64_u32_le(&h, obj->looted ? 1u : 0u);
            inq_hash64_u32_le(&h, obj->triggered ? 1u : 0u);
        }
        for (size_t i = 0; i < w->ground_item_count; ++i)
            inq_hash64_u32_le(&h, w->ground_items[i].collected ? 1u : 0u);
    }
    return inq_hash64_finish(&h);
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
    w->view_width = vw;
    w->view_height = vh;
    int64_t cx = (int64_t)w->player_x - vw / 2u;
    int64_t cy = (int64_t)w->player_y - vh / 2u;
    int32_t max_x = clamp_coord((int64_t)w->world_max_x - vw,
                                w->world_min_x, w->world_max_x);
    int32_t max_y = clamp_coord((int64_t)w->world_max_y - vh,
                                w->world_min_y, w->world_max_y);
    w->cam_x = clamp_coord(cx, w->world_min_x, max_x);
    w->cam_y = clamp_coord(cy, w->world_min_y, max_y);
}

static void snapshot_presentation_motion(struct inq_world *w)
{
    w->prev_player_x = w->player_x;
    w->prev_player_y = w->player_y;
    w->prev_cam_x = w->cam_x;
    w->prev_cam_y = w->cam_y;
    size_t n = w->npc_count < INQ_WORLD_MAX_NPCS ? w->npc_count : INQ_WORLD_MAX_NPCS;
    for (size_t i = 0u; i < n; ++i) {
        w->prev_npc_x[i] = w->npcs[i].x;
        w->prev_npc_y[i] = w->npcs[i].y;
    }
    for (size_t i = 0u; i < INQ_WORLD_MAX_PROJS; ++i) {
        w->prev_proj_x[i] = w->projs[i].x;
        w->prev_proj_y[i] = w->projs[i].y;
        w->prev_proj_active[i] = w->projs[i].active;
        w->prev_proj_gen[i] = w->proj_gen[i];
    }
}

void inq_world_reset_presentation_motion(struct inq_world *w)
{
    if (!w)
        return;
    snapshot_presentation_motion(w);
    w->interp_valid = false;
    w->render_alpha_q16 = 65536u;
    w->smooth_cam_x = (double)w->cam_x;
    w->smooth_cam_y = (double)w->cam_y;
    w->smooth_cam_vx = 0.0;
    w->smooth_cam_vy = 0.0;
    w->smooth_cam_valid = false;
    w->lookahead_x = w->lookahead_y = 0.0;
}

bool inq_world_has_interpolated_motion(const struct inq_world *w)
{
    if (!w)
        return false;
    if (w->fx_interp_enabled &&
        (w->cam_shake_s > 0.0f || w->player_hit_flash_s > 0.0f || w->enhanced_gfx))
        return true;
    if (w->fx_interp_enabled) {
        for (size_t i = 0u; i < INQ_FLOAT_TEXT_MAX; ++i) {
            if (w->float_texts[i].active)
                return true;
        }
        size_t fx_n = w->npc_count < INQ_WORLD_MAX_NPCS ? w->npc_count : INQ_WORLD_MAX_NPCS;
        for (size_t i = 0u; i < fx_n; ++i) {
            if (w->npc_hit_flash_s[i] > 0.0f)
                return true;
        }
    }
    if (w->smooth_camera_enabled && w->smooth_cam_valid &&
        (fabs((double)w->cam_x - w->smooth_cam_x) >= 0.05 ||
         fabs((double)w->cam_y - w->smooth_cam_y) >= 0.05 ||
         fabs(w->smooth_cam_vx) >= 0.5 || fabs(w->smooth_cam_vy) >= 0.5))
        return true;
    if (!w->interp_valid)
        return false;
    if (w->player_x != w->prev_player_x || w->player_y != w->prev_player_y ||
        w->cam_x != w->prev_cam_x || w->cam_y != w->prev_cam_y)
        return true;
    size_t n = w->npc_count < INQ_WORLD_MAX_NPCS ? w->npc_count : INQ_WORLD_MAX_NPCS;
    for (size_t i = 0u; i < n; ++i) {
        if (w->npcs[i].x != w->prev_npc_x[i] || w->npcs[i].y != w->prev_npc_y[i])
            return true;
    }
    for (size_t i = 0u; i < INQ_WORLD_MAX_PROJS; ++i) {
        if (w->projs[i].active && w->prev_proj_active[i] &&
            w->proj_gen[i] == w->prev_proj_gen[i] &&
            (w->projs[i].x != w->prev_proj_x[i] || w->projs[i].y != w->prev_proj_y[i]))
            return true;
    }
    return false;
}

static int32_t round_camera_coord(double v)
{
    if (v <= (double)INT32_MIN)
        return INT32_MIN;
    if (v >= (double)INT32_MAX)
        return INT32_MAX;
    return (int32_t)(int64_t)(v >= 0.0 ? v + 0.5 : v - 0.5);
}

void inq_world_render_cam(const struct inq_world *w, int32_t *out_x, int32_t *out_y)
{
    int32_t cx = 0, cy = 0;
    if (w) {
        if (w->smooth_camera_enabled && w->smooth_cam_valid) {
            cx = round_camera_coord(w->smooth_cam_x);
            cy = round_camera_coord(w->smooth_cam_y);
        } else if (!w->interp_valid || w->render_alpha_q16 >= 65536u) {
            cx = w->cam_x;
            cy = w->cam_y;
        } else {
            cx = (int32_t)((int64_t)w->prev_cam_x +
                (((int64_t)w->cam_x - (int64_t)w->prev_cam_x) *
                 (int64_t)w->render_alpha_q16) / 65536);
            cy = (int32_t)((int64_t)w->prev_cam_y +
                (((int64_t)w->cam_y - (int64_t)w->prev_cam_y) *
                 (int64_t)w->render_alpha_q16) / 65536);
        }
    }
    if (out_x)
        *out_x = cx;
    if (out_y)
        *out_y = cy;
}

void inq_world_render_cam_f(const struct inq_world *w, double *out_x, double *out_y)
{
    double cx = 0.0, cy = 0.0;
    if (w) {
        if (w->smooth_camera_enabled && w->smooth_cam_valid) {
            cx = w->smooth_cam_x;
            cy = w->smooth_cam_y;
        } else if (!w->interp_valid || w->render_alpha_q16 >= 65536u) {
            cx = (double)w->cam_x;
            cy = (double)w->cam_y;
        } else {
            double a = (double)w->render_alpha_q16 / 65536.0;
            cx = (double)w->prev_cam_x + ((double)w->cam_x - (double)w->prev_cam_x) * a;
            cy = (double)w->prev_cam_y + ((double)w->cam_y - (double)w->prev_cam_y) * a;
        }
    }
    if (out_x) *out_x = cx;
    if (out_y) *out_y = cy;
}

void inq_world_update_presentation(struct inq_world *w, uint32_t alpha_q16,
                                   double dt_sec, uint32_t vw, uint32_t vh)
{
    if (!w)
        return;
    if (w->interp_valid &&
        (llabs((int64_t)w->player_x - w->prev_player_x) > 256 ||
         llabs((int64_t)w->player_y - w->prev_player_y) > 256))
        inq_world_reset_presentation_motion(w);

    if (alpha_q16 > 65536u)
        alpha_q16 = 65536u;
    w->render_alpha_q16 = w->interp_valid ? alpha_q16 : 65536u;
    if (!w->camera_lookahead_enabled || !w->smooth_camera_enabled)
        w->lookahead_x = w->lookahead_y = 0.0;
    if (!w->smooth_camera_enabled) {
        w->smooth_cam_valid = false;
        w->smooth_cam_x = (double)w->cam_x;
        w->smooth_cam_y = (double)w->cam_y;
        w->smooth_cam_vx = 0.0;
        w->smooth_cam_vy = 0.0;
        return;
    }

    double target_x = (double)w->cam_x;
    double target_y = (double)w->cam_y;
    if (w->render_alpha_q16 < 65536u) {
        double alpha = (double)w->render_alpha_q16 / 65536.0;
        target_x = (double)w->prev_cam_x + (target_x - (double)w->prev_cam_x) * alpha;
        target_y = (double)w->prev_cam_y + (target_y - (double)w->prev_cam_y) * alpha;
    }
    vw = vw ? vw : 800u;
    vh = vh ? vh : 600u;
    int32_t max_x = clamp_coord((int64_t)w->world_max_x - vw,
                                w->world_min_x, w->world_max_x);
    int32_t max_y = clamp_coord((int64_t)w->world_max_y - vh,
                                w->world_min_y, w->world_max_y);
    if (w->camera_lookahead_enabled) {
        static const double dir_x[8] = { -1.0, -0.7071067811865476, 0.0, 0.7071067811865476,
                                          1.0,  0.7071067811865476, 0.0, -0.7071067811865476 };
        static const double dir_y[8] = { 0.0, -0.7071067811865476, -1.0, -0.7071067811865476,
                                         0.0,  0.7071067811865476,  1.0,  0.7071067811865476 };
        bool moving = w->player_moving || w->path_count > w->path_index ||
            w->player_anim_mode == INQ_PANIM_WALK_START ||
            w->player_anim_mode == INQ_PANIM_WALK_A || w->player_anim_mode == INQ_PANIM_WALK_B;
        double alpha = dt_sec > 0.0 ? 1.0 - exp(-dt_sec * (moving ? 4.5 : 3.0)) : 0.0;
        unsigned dir = w->player_dir & 7u;
        w->lookahead_x += ((moving ? 28.0 * dir_x[dir] : 0.0) - w->lookahead_x) * alpha;
        w->lookahead_y += ((moving ? 28.0 * dir_y[dir] : 0.0) - w->lookahead_y) * alpha;
        target_x = fmax((double)w->world_min_x, fmin(target_x + w->lookahead_x, (double)max_x));
        target_y = fmax((double)w->world_min_y, fmin(target_y + w->lookahead_y, (double)max_y));
    }
    if (!w->smooth_cam_valid || dt_sec >= 1.0 ||
        fabs(target_x - w->smooth_cam_x) > 256.0 ||
        fabs(target_y - w->smooth_cam_y) > 256.0) {
        w->smooth_cam_x = target_x;
        w->smooth_cam_y = target_y;
        w->smooth_cam_vx = 0.0;
        w->smooth_cam_vy = 0.0;
        w->smooth_cam_valid = true;
    } else if (dt_sec > 0.0 && dt_sec < 1.0) {
        double e = exp(-16.0 * dt_sec);
        double dx = w->smooth_cam_x - target_x;
        double dy = w->smooth_cam_y - target_y;
        double c2x = w->smooth_cam_vx + 16.0 * dx;
        double c2y = w->smooth_cam_vy + 16.0 * dy;
        w->smooth_cam_x = target_x + (dx + c2x * dt_sec) * e;
        w->smooth_cam_y = target_y + (dy + c2y * dt_sec) * e;
        w->smooth_cam_vx = (c2x - 16.0 * (dx + c2x * dt_sec)) * e;
        w->smooth_cam_vy = (c2y - 16.0 * (dy + c2y * dt_sec)) * e;
    }
    if (fabs(target_x - w->smooth_cam_x) < 0.05 &&
        fabs(w->smooth_cam_vx) < 0.5) {
        w->smooth_cam_x = target_x;
        w->smooth_cam_vx = 0.0;
    }
    if (fabs(target_y - w->smooth_cam_y) < 0.05 &&
        fabs(w->smooth_cam_vy) < 0.5) {
        w->smooth_cam_y = target_y;
        w->smooth_cam_vy = 0.0;
    }

    double clamped_x = fmax((double)w->world_min_x, fmin(w->smooth_cam_x, (double)max_x));
    double clamped_y = fmax((double)w->world_min_y, fmin(w->smooth_cam_y, (double)max_y));
    if (clamped_x != w->smooth_cam_x)
        w->smooth_cam_vx = 0.0;
    if (clamped_y != w->smooth_cam_y)
        w->smooth_cam_vy = 0.0;
    w->smooth_cam_x = clamped_x;
    w->smooth_cam_y = clamped_y;
}

void inq_world_invalidate_player_sprite_cache(struct inq_world *w)
{
    for (size_t i = 0u; i < INQ_PLAYER_SPRITE_LRU_CAP; ++i)
        w->player_lru[i].valid = false;
    w->cached_valid = false;
    w->player_rgba = NULL;
    w->player_rgba_cap = 0u;
    w->player_w = w->player_h = 0u;
    w->player_cache_id = 0u;
}

struct inq_lp2_compose_scratch {
    uint8_t *zbuf, *tmp_rgba, *tmp_z;
    size_t zbuf_cap, tmp_rgba_cap, tmp_z_cap;
};

enum { TOTAL_LAYERS = INQ_WORLD_MAX_LP2_LAYERS + INQ_LP2_EXTRA_LAYERS };

static enum inq_player_anim_mode effective_player_anim_mode(const struct inq_world *w)
{
    enum inq_player_anim_mode mode = (enum inq_player_anim_mode)w->player_anim_mode;
    if (w->hp > 0 && mode == INQ_PANIM_DEATH) return w->player_moving ? INQ_PANIM_WALK_A : (w->attack_mode ? INQ_PANIM_FIGHT_IDLE : INQ_PANIM_IDLE);
    if (w->player_moving && (mode == INQ_PANIM_IDLE || mode == INQ_PANIM_FIGHT_IDLE ||
                             mode == INQ_PANIM_FIGHT_DRAW))
        return INQ_PANIM_WALK_START;
    if (!w->player_moving && (mode == INQ_PANIM_WALK_START || mode == INQ_PANIM_WALK_A ||
                              mode == INQ_PANIM_WALK_B))
        return w->attack_mode ? INQ_PANIM_FIGHT_IDLE : INQ_PANIM_IDLE;
    return mode;
}

static void player_anim_slot(enum inq_player_anim_mode mode, uint8_t *rk, uint32_t *group)
{
    *rk = 0u;
    switch (mode) {
    case INQ_PANIM_WALK_START:   *group = 0u; break;
    case INQ_PANIM_WALK_A:      *group = 1u; break;
    case INQ_PANIM_WALK_B:      *group = 2u; break;
    case INQ_PANIM_WALK_STOP_A: *group = 3u; break;
    case INQ_PANIM_WALK_STOP_B: *group = 4u; break;
    case INQ_PANIM_FIGHT_DRAW:  *rk = 1u; *group = 5u; break;
    case INQ_PANIM_FIGHT_IDLE:  *rk = 1u; *group = 11u; break;
    case INQ_PANIM_ATTACK1:     *rk = 2u; *group = 6u; break;
    case INQ_PANIM_ATTACK2:     *rk = 3u; *group = 7u; break;
    case INQ_PANIM_LATTACK:     *rk = 4u; *group = 6u; break;
    case INQ_PANIM_SPELL1:      *rk = 5u; *group = 6u; break;
    case INQ_PANIM_SPELL2:      *rk = 6u; *group = 7u; break;
    case INQ_PANIM_HIT:         *rk = 1u; *group = 8u; break;
    case INQ_PANIM_DEATH:       *rk = 1u; *group = 9u; break;
    case INQ_PANIM_IDLE:
    default:                   *group = 10u; break;
    }
}

static bool select_base_lp2_slot(const struct inq_lp2 *base, bool moving, uint8_t dir,
                                 uint32_t *out_slot)
{
    uint32_t slot = (moving ? 8u : 80u) + (uint32_t)(dir & 7u);
    const struct inq_lp2_base_slot *bs =
        slot < base->base_slot_count ? &base->base_slots[slot] : NULL;
    if (!bs || !bs->present || bs->frame_count == 0u) {
        /* Retain the first populated slot for incomplete LP2 files. */
        for (slot = 0; slot < base->base_slot_count; ++slot) {
            bs = &base->base_slots[slot];
            if (bs->present && bs->frame_count > 0u)
                break;
        }
        if (slot == base->base_slot_count)
            return false;
    }

    *out_slot = slot;
    return true;
}

static const struct inq_lp2_base_slot *select_player_lp2_slot(
    struct inq_world *w, enum inq_player_anim_mode mode, uint8_t *slot_src_rk,
    uint32_t *out_slot)
{
    uint32_t group;
    player_anim_slot(mode, slot_src_rk, &group);
    const struct inq_lp2 *base = &w->lp2_layers[0].lp2;
    if (*slot_src_rk > 0u) {
        const struct inq_world_lp2_action *action =
            inq_world_combat_ensure_lp2_action(w, *slot_src_rk);
        base = action && action->layers[0].loaded ? &action->layers[0].lp2 : NULL;
    }
    uint32_t slot = group * 8u + (uint32_t)(w->player_dir & 7u);
    if (!base || slot >= base->base_slot_count || !base->base_slots[slot].present ||
        base->base_slots[slot].frame_count == 0u) {
        *slot_src_rk = 0u;
        base = &w->lp2_layers[0].lp2;
        if (!w->lp2_layers[0].loaded ||
            !select_base_lp2_slot(base, w->player_moving, w->player_dir, &slot))
            return NULL;
    }
    *out_slot = slot;
    return &base->base_slots[slot];
}

static void player_walk_idle_layers(
    const struct inq_world *w, const struct inq_world_lp2_layer *layers[TOTAL_LAYERS])
{
    for (size_t i = 0u; i < INQ_WORLD_MAX_LP2_LAYERS; ++i)
        layers[i] = &w->lp2_layers[i];
    for (size_t i = 0u; i < INQ_LP2_EXTRA_LAYERS; ++i)
        layers[INQ_WORLD_MAX_LP2_LAYERS + i] = &w->lp2_extra[i];
}

static void player_frame_layers(
    struct inq_world *w, uint8_t slot_src_rk, uint8_t frame_rk,
    const struct inq_world_lp2_layer *layers[TOTAL_LAYERS])
{
    const struct inq_world_lp2_action *action = NULL;
    if (frame_rk > 0u && frame_rk < INQ_LP2_REF_COUNT)
        action = inq_world_combat_ensure_lp2_action(w, frame_rk);
    if (frame_rk != 0u && (!action || !action->layers[0].loaded) && slot_src_rk > 0u)
        action = inq_world_combat_ensure_lp2_action(w, slot_src_rk);
    if (action && action->layers[0].loaded) {
        for (size_t i = 0u; i < TOTAL_LAYERS; ++i)
            layers[i] = &action->layers[i];
    } else {
        player_walk_idle_layers(w, layers);
    }
}

static bool resolve_base_lp2_frame(const struct inq_lp2 *base, bool moving, uint8_t dir,
                                   uint32_t anim_frame, uint32_t *out_slot,
                                   uint32_t *out_resolved_f, uint32_t *out_fidx)
{
    uint32_t slot;
    if (!select_base_lp2_slot(base, moving, dir, &slot))
        return false;
    const struct inq_lp2_base_slot *bs = &base->base_slots[slot];
    uint32_t f = anim_frame % bs->frame_count;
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
        return false;
    *out_slot = slot;
    *out_resolved_f = resolved_f;
    *out_fidx = fidx;
    return true;
}

static bool reserve_lp2_buffer(uint8_t **buf, size_t *cap, size_t need)
{
    if (need <= *cap)
        return true;
    uint8_t *grown = realloc(*buf, need);
    if (!grown)
        return false;
    *buf = grown;
    *cap = need;
    return true;
}

static bool compose_player_sprite_frame_into(
    const struct inq_world_lp2_layer *const layers[TOTAL_LAYERS],
    const struct inq_lp2_base_slot *bs,
    uint32_t slot, uint32_t resolved_f, uint32_t fidx,
    struct inq_lp2_compose_scratch *scratch, struct inq_player_sprite_entry *out)
{
    const struct inq_lp2 *base = &layers[0]->lp2;
    const struct inq_lp2_frame_desc *base_fd = &base->frames[fidx];
    int32_t ux1 = base_fd->x1, uy1 = base_fd->y1;
    int32_t ux2 = base_fd->x2, uy2 = base_fd->y2;
    const struct inq_lp2_frame_desc *frames[TOTAL_LAYERS] = {0};
    for (size_t i = 0; i < TOTAL_LAYERS; ++i) {
        const struct inq_world_lp2_layer *layer = layers[i];
        if (!layer)
            continue;
        if (!layer->loaded || fidx >= layer->lp2.frame_count)
            continue;
        const struct inq_lp2_frame_desc *fd = &layer->lp2.frames[fidx];
        if (fd->empty)
            continue;
        if (fd->w == 0u || fd->h == 0u ||
            (int64_t)fd->x2 - fd->x1 != fd->w ||
            (int64_t)fd->y2 - fd->y1 != fd->h)
            return false;
        frames[i] = fd;
        if (fd->x1 < ux1) ux1 = fd->x1;
        if (fd->y1 < uy1) uy1 = fd->y1;
        if (fd->x2 > ux2) ux2 = fd->x2;
        if (fd->y2 > uy2) uy2 = fd->y2;
    }
    int64_t width = (int64_t)ux2 - ux1, height = (int64_t)uy2 - uy1;
    if (width <= 0 || height <= 0 || width > 1024 || height > 1024)
        return false;
    uint32_t uw = (uint32_t)width, uh = (uint32_t)height;
    size_t pixels = (size_t)uw * uh;

    if (pixels > SIZE_MAX / 4u)
        return false;
    if (!reserve_lp2_buffer(&out->rgba, &out->rgba_cap, pixels * 4u) ||
        !reserve_lp2_buffer(&scratch->zbuf, &scratch->zbuf_cap, pixels))
        return false;
    memset(out->rgba, 0, pixels * 4u);
    memset(scratch->zbuf, 0, pixels);

    for (size_t i = 0; i < TOTAL_LAYERS; ++i) {
        const struct inq_lp2_frame_desc *fd = frames[i];
        if (!fd)
            continue;
        const struct inq_world_lp2_layer *layer = layers[i];
        size_t area = (size_t)fd->w * fd->h;
        size_t z_need = fd->z_pixel_count > area ? fd->z_pixel_count : area;
        bool has_z = fd->z_len > 0u && fd->z_pixel_count > 0u;
        if (!reserve_lp2_buffer(&scratch->tmp_rgba, &scratch->tmp_rgba_cap, area * 4u) ||
            (has_z && !reserve_lp2_buffer(&scratch->tmp_z, &scratch->tmp_z_cap, z_need)))
            return false;
        uint8_t *tmp_z = has_z ? scratch->tmp_z : NULL;
        if (tmp_z)
            memset(tmp_z, 0, z_need);
        if (inq_lp2_decode_frame_rgba(layer->raw, layer->raw_len, &layer->lp2,
                                     fidx, scratch->tmp_rgba, area * 4u, tmp_z,
                                     has_z ? z_need : 0u) != INQ_FMT_OK)
            return false;

        size_t x_offset = (size_t)((int64_t)fd->x1 - ux1);
        size_t y_offset = (size_t)((int64_t)fd->y1 - uy1);
        for (uint32_t y = 0; y < fd->h; ++y) {
            for (uint32_t x = 0; x < fd->w; ++x) {
                size_t sidx = (size_t)y * fd->w + x;
                const uint8_t *src = scratch->tmp_rgba + sidx * 4u;
                if (src[3] == 0u)
                    continue;
                size_t didx = (y_offset + y) * uw + x_offset + x;
                uint8_t *dst = out->rgba + didx * 4u;
                uint8_t zv = (has_z && sidx < fd->z_pixel_count) ? tmp_z[sidx] : 255u;
                if (i == 0u || dst[3] == 0u || zv >= scratch->zbuf[didx]) {
                    memcpy(dst, src, 4u);
                    scratch->zbuf[didx] = zv;
                }
            }
        }
    }
    const struct inq_lp2_base_frame *bf = &bs->frames[resolved_f];
    int32_t off_x = (int32_t)((int64_t)ux1 - midpoint(base_fd->x1, base_fd->x2));
    int64_t foot_y = (slot < 40u && bs->box_h > 0) ?
        (int64_t)bs->box_y + bs->box_h : 9;
    int32_t off_y = clamp_coord((int64_t)uy1 - base_fd->y2 + foot_y, INT32_MIN, INT32_MAX);
    if (slot >= 40u && (bs->box_w != 0 || bs->box_h != 0)) {
        off_x = clamp_coord((int64_t)bs->box_x + bf->dx + ux1, INT32_MIN, INT32_MAX);
        off_y = clamp_coord((int64_t)bs->box_y + bf->dy + uy1, INT32_MIN, INT32_MAX);
    }
    out->w = uw;
    out->h = uh;
    out->off_x = off_x;
    out->off_y = off_y;
    out->slot = slot;
    out->frame = resolved_f;
    return true;
}

static bool compose_player_sprite_frame(
    struct inq_world *w, const struct inq_world_lp2_layer *const layers[TOTAL_LAYERS],
    const struct inq_lp2_base_slot *bs, uint32_t slot, uint32_t resolved_f, uint32_t fidx,
    struct inq_player_sprite_entry *dst)
{
    struct inq_lp2_compose_scratch scratch = {
        .zbuf = w->lp2_zbuf, .zbuf_cap = w->lp2_zbuf_cap,
        .tmp_rgba = w->lp2_tmp_rgba, .tmp_rgba_cap = w->lp2_tmp_rgba_cap,
        .tmp_z = w->lp2_tmp_z, .tmp_z_cap = w->lp2_tmp_z_cap
    };
    bool ok = compose_player_sprite_frame_into(layers, bs, slot, resolved_f, fidx,
                                               &scratch, dst);
    w->lp2_zbuf = scratch.zbuf;
    w->lp2_zbuf_cap = scratch.zbuf_cap;
    w->lp2_tmp_rgba = scratch.tmp_rgba;
    w->lp2_tmp_rgba_cap = scratch.tmp_rgba_cap;
    w->lp2_tmp_z = scratch.tmp_z;
    w->lp2_tmp_z_cap = scratch.tmp_z_cap;
    return ok;
}

static bool compose_walk_idle(
    const struct inq_world_lp2_layer *const layers[TOTAL_LAYERS],
    bool moving, uint8_t dir, uint32_t anim_frame)
{
    const struct inq_lp2 *base = &layers[0]->lp2;
    uint32_t slot;
    if (!layers[0]->loaded || !select_base_lp2_slot(base, moving, dir, &slot))
        return false;

    const struct inq_lp2_base_slot *bs = &base->base_slots[slot];
    uint32_t f = anim_frame % bs->frame_count;
    struct inq_lp2_compose_scratch scratch = {0};
    struct inq_player_sprite_entry probe = {0};
    bool ok = false;
    for (uint32_t step = 0u; step < bs->frame_count; ++step) {
        uint32_t cand = (uint32_t)(((uint64_t)f + bs->frame_count - step) % bs->frame_count);
        uint32_t fidx = bs->frames[cand].frame_idx;
        if (fidx < base->frame_count && !base->frames[fidx].empty &&
            compose_player_sprite_frame_into(layers, bs, slot, cand, fidx, &scratch, &probe)) {
            ok = true;
            break;
        }
    }
    free(probe.rgba);
    free(scratch.zbuf);
    free(scratch.tmp_rgba);
    free(scratch.tmp_z);
    return ok;
}

static void select_cached_player_sprite(struct inq_world *w, struct inq_player_sprite_entry *entry)
{
    entry->lru_stamp = ++w->player_lru_clock;
    w->player_rgba = entry->rgba;
    w->player_rgba_cap = entry->rgba_cap;
    w->player_w = entry->w;
    w->player_h = entry->h;
    w->player_off_x = entry->off_x;
    w->player_off_y = entry->off_y;
    w->cached_slot = entry->slot;
    w->cached_frame = entry->frame;
    w->cached_anim_src = entry->anim_src;
    w->player_cache_id = entry->cache_id;
    w->cached_valid = true;
}

bool inq_world_ensure_player_sprite(struct inq_world *w)
{
    if (!w || !w->lp2_layers[0].loaded)
        return false;

    bool keep_prev = w->cached_valid && w->player_rgba &&
                     w->player_w > 0u && w->player_h > 0u;
    uint8_t slot_src_rk;
    uint32_t slot;
    const struct inq_lp2_base_slot *bs = select_player_lp2_slot(
        w, effective_player_anim_mode(w), &slot_src_rk, &slot);
    if (!bs)
        return keep_prev;
    uint32_t f = w->anim_frame % bs->frame_count;
    for (uint32_t step = 0u; step < bs->frame_count; ++step) {
        uint32_t cand = (uint32_t)(((uint64_t)f + bs->frame_count - step) % bs->frame_count);
        struct inq_player_sprite_entry *unused = NULL;
        struct inq_player_sprite_entry *oldest = NULL;
        for (size_t i = 0u; i < INQ_PLAYER_SPRITE_LRU_CAP; ++i) {
            struct inq_player_sprite_entry *entry = &w->player_lru[i];
            if (!entry->valid) {
                if (!unused)
                    unused = entry;
                continue;
            }
            if (entry->anim_src == slot_src_rk && entry->slot == slot && entry->frame == cand) {
                select_cached_player_sprite(w, entry);
                return true;
            }
            /* Keep the displayed frame available if composition fails. */
            if (entry->rgba != w->player_rgba && (!oldest || entry->lru_stamp < oldest->lru_stamp))
                oldest = entry;
        }
        uint8_t frame_rk = bs->frames[cand].ref_kind;
        const struct inq_world_lp2_layer *frame_layers[TOTAL_LAYERS];
        player_frame_layers(w, slot_src_rk, frame_rk, frame_layers);
        uint32_t fidx = bs->frames[cand].frame_idx;
        const struct inq_lp2 *frame_base = &frame_layers[0]->lp2;
        if (fidx >= frame_base->frame_count || frame_base->frames[fidx].empty)
            continue;
        struct inq_player_sprite_entry *entry = unused ? unused : oldest;
        entry->valid = false;
        if (compose_player_sprite_frame(w, frame_layers, bs, slot, cand, fidx, entry)) {
            entry->anim_src = slot_src_rk;
            uint64_t seq = atomic_fetch_add_explicit(&g_player_sprite_cache_seq, 1u,
                                                     memory_order_relaxed);
            seq &= (UINT64_C(1) << 62) - 1u;
            if (seq == 0u) seq = 1u;
            entry->cache_id = (UINT64_C(1) << 62) | seq;
            entry->valid = true;
            select_cached_player_sprite(w, entry);
            return true;
        }
    }
    return keep_prev;
}

static uint32_t player_anim_timing(struct inq_world *w, uint32_t *delay_ms)
{
    uint8_t slot_src_rk;
    uint32_t slot;
    const struct inq_lp2_base_slot *bs = select_player_lp2_slot(
        w, (enum inq_player_anim_mode)w->player_anim_mode, &slot_src_rk, &slot);
    *delay_ms = 80u;
    if (!bs)
        return 1u;
    uint32_t delay = bs->frames[w->anim_frame % bs->frame_count].delay_ms;
    if (delay != 0u)
        *delay_ms = delay < 33u ? 33u : (delay > 250u ? 250u : delay);
    return bs->frame_count;
}

static bool advance_player_anim(struct inq_world *w, uint32_t frame_ms, uint32_t fc)
{
    w->anim_elapsed_ms += 33u;
    if (w->anim_elapsed_ms >= frame_ms) {
        w->anim_elapsed_ms -= frame_ms;
        if (w->anim_frame < fc)
            ++w->anim_frame;
    }
    return w->anim_frame >= fc;
}

static void step_player_animation(struct inq_world *w)
{
    uint32_t delay_ms;
    if (w->hp <= 0) {
        if (w->player_anim_mode != INQ_PANIM_DEATH)
            inq_world_trigger_player_anim(w, INQ_PANIM_DEATH);
        uint32_t fc = player_anim_timing(w, &delay_ms);
        (void)advance_player_anim(w, delay_ms, fc);
        if (w->anim_frame >= fc)
            w->anim_frame = fc - 1u;
        return;
    }

    if (w->player_anim_mode == INQ_PANIM_DEATH) {
        w->player_anim_mode = w->attack_mode ? INQ_PANIM_FIGHT_IDLE : INQ_PANIM_IDLE;
        w->anim_frame = 0u;
        w->anim_elapsed_ms = 0u;
        w->player_idle_wait_ms = 0u;
        inq_world_invalidate_player_sprite_cache(w);
    }

    switch (w->player_anim_mode) {
    case INQ_PANIM_ATTACK1:
    case INQ_PANIM_ATTACK2:
    case INQ_PANIM_LATTACK:
    case INQ_PANIM_SPELL1:
    case INQ_PANIM_SPELL2:
    case INQ_PANIM_HIT:
    case INQ_PANIM_FIGHT_DRAW: {
        uint32_t fc = player_anim_timing(w, &delay_ms);
        if (advance_player_anim(w, delay_ms, fc)) {
            w->player_anim_mode = w->player_moving ? INQ_PANIM_WALK_START :
                (w->attack_mode ? INQ_PANIM_FIGHT_IDLE : INQ_PANIM_IDLE);
            w->anim_frame = 0u;
            w->anim_elapsed_ms = 0u;
            w->player_idle_wait_ms = 0u;
        }
        return;
    }
    default:
        break;
    }

    if (w->player_moving) {
        if (w->player_anim_mode != INQ_PANIM_WALK_START &&
            w->player_anim_mode != INQ_PANIM_WALK_A &&
            w->player_anim_mode != INQ_PANIM_WALK_B) {
            w->player_anim_mode = INQ_PANIM_WALK_START;
            w->anim_frame = 0u;
            w->anim_elapsed_ms = 0u;
            w->player_walk_leg = 0u;
        }
        uint32_t fc = player_anim_timing(w, &delay_ms);
        uint32_t frame_ms = w->stealth_active ? 100u : (w->run_mode ? 50u : 65u);
        if (advance_player_anim(w, frame_ms, fc)) {
            if (w->player_anim_mode == INQ_PANIM_WALK_A) {
                w->player_anim_mode = INQ_PANIM_WALK_B;
                w->player_walk_leg = 1u;
            } else {
                w->player_anim_mode = INQ_PANIM_WALK_A;
                w->player_walk_leg = 0u;
            }
            w->anim_frame = 0u;
        }
        return;
    }

    if (w->player_anim_mode == INQ_PANIM_WALK_START ||
        w->player_anim_mode == INQ_PANIM_WALK_A || w->player_anim_mode == INQ_PANIM_WALK_B) {
        w->player_anim_mode = w->player_walk_leg ? INQ_PANIM_WALK_STOP_B : INQ_PANIM_WALK_STOP_A;
        w->anim_frame = 0u;
        w->anim_elapsed_ms = 0u;
    }
    if (w->player_anim_mode == INQ_PANIM_WALK_STOP_A ||
        w->player_anim_mode == INQ_PANIM_WALK_STOP_B) {
        uint32_t fc = player_anim_timing(w, &delay_ms);
        if (advance_player_anim(w, delay_ms, fc)) {
            w->player_anim_mode = w->attack_mode ? INQ_PANIM_FIGHT_IDLE : INQ_PANIM_IDLE;
            w->anim_frame = 0u;
            w->anim_elapsed_ms = 0u;
            w->player_idle_wait_ms = 0u;
        }
    } else if (w->attack_mode && w->player_anim_mode == INQ_PANIM_IDLE) {
        w->player_anim_mode = INQ_PANIM_FIGHT_DRAW;
        w->anim_frame = 0u;
        w->anim_elapsed_ms = 0u;
    } else if (!w->attack_mode && w->player_anim_mode == INQ_PANIM_FIGHT_IDLE) {
        w->player_anim_mode = INQ_PANIM_IDLE;
        w->anim_frame = 0u;
        w->anim_elapsed_ms = 0u;
        w->player_idle_wait_ms = 0u;
    } else if (w->player_idle_wait_ms < 3200u) {
        w->player_idle_wait_ms += 33u;
        w->anim_frame = 0u;
    } else {
        uint32_t fc = player_anim_timing(w, &delay_ms);
        if (advance_player_anim(w, delay_ms, fc)) {
            w->anim_frame = 0u;
            w->anim_elapsed_ms = 0u;
            w->player_idle_wait_ms = 0u;
        }
    }
}

const struct inq_lgfx_node *inq_world_find_ui_child(const struct inq_lgfx_node *children,
                                                    size_t count, const char *name)
{
    for (size_t i = 0; i < count; ++i) {
        if (strcmp(children[i].name, name) == 0)
            return &children[i];
        const struct inq_lgfx_node *found =
            inq_world_find_ui_child(children[i].children, children[i].child_count, name);
        if (found)
            return found;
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

static bool within_radius(int64_t dx, int64_t dy, int64_t radius)
{
    return llabs(dx) <= radius && llabs(dy) <= radius &&
           dx * dx + dy * dy <= radius * radius;
}

static bool point_in_hud_widget(const struct inq_lgfx_node *hud,
                                const struct inq_lgfx_widget *widget,
                                const struct inq_world_hud_offset *offsets,
                                int32_t x, int32_t y)
{
    const struct inq_world_hud_offset zero = { 0, 0 };
    for (size_t a = 0; a < widget->anim_index_count; ++a) {
        uint32_t idx = widget->anim_indices[a];
        if (idx < hud->anim_count &&
            point_in_anim(&hud->anims[idx],
                          idx < INQ_WORLD_MAX_HUD_OFFSETS ? offsets[idx] : zero, x, y))
            return true;
    }
    return false;
}

static bool find_nearest_hostile(const struct inq_world *w, int32_t radius,
                                 int32_t *out_x, int32_t *out_y)
{
    if (!w || radius <= 0)
        return false;
    int64_t best_d2 = INT64_MAX;
    bool found = false;
    for (size_t i = 0u; i < w->npc_count; ++i) {
        const struct inq_world_npc *npc = &w->npcs[i];
        if (npc->dead || !npc->hostile || inq_world_is_party_member(w, i))
            continue;
        int64_t dx = (int64_t)npc->x - w->player_x;
        int64_t dy = (int64_t)npc->y - w->player_y;
        if (!within_radius(dx, dy, radius))
            continue;
        int64_t d2 = dx * dx + dy * dy;
        if (d2 < best_d2) {
            best_d2 = d2;
            if (out_x)
                *out_x = npc->x;
            if (out_y)
                *out_y = npc->y;
            found = true;
        }
    }
    return found;
}

static bool cast_selected_at(struct inq_world *w, int32_t wx, int32_t wy)
{
    if (w->selected_catalog_spell >= 1u &&
        w->selected_catalog_spell <= INQ_SPELL_NAME_COUNT)
        return inq_world_cast_spell_by_id(w, (uint32_t)(w->selected_catalog_spell - 1u), wx, wy);
    if (w->hotbar_slot == 9u) {
        bool clicked_unreachable = false;
        size_t rev_idx = inq_world_find_resurrect_target(w, wx, wy, &clicked_unreachable);
        if (clicked_unreachable && inq_world_spell_is_available(w, 49u))
            return false;
        uint32_t spell_id = (rev_idx < w->npc_count && inq_world_spell_is_available(w, 49u)) ? 49u : 17u;
        if (!inq_world_spell_is_available(w, spell_id))
            return false;
        return inq_world_cast_spell_by_id(w, spell_id, wx, wy);
    }
    return inq_world_cast_spell(w, w->selected_spell, wx, wy);
}

static void clear_player_movement(struct inq_world *w)
{
    w->pending_kind = INQ_INTERACT_NONE;
    w->pending_index = -1;
    w->has_target = false;
    w->path_count = 0u;
    w->path_index = 0u;
    w->move_dir_x = 0;
    w->move_dir_y = 0;
}

bool inq_world_apply_cmd(struct inq_world *w, const struct inq_input_cmd *cmd,
                         uint32_t vw, uint32_t vh)
{
    if (!w) return false;
    return inq_world_apply_cmd_at_cam(w, cmd, vw, vh, w->cam_x, w->cam_y);
}

bool inq_world_apply_cmd_at_cam(struct inq_world *w, const struct inq_input_cmd *cmd,
                                uint32_t vw, uint32_t vh, int32_t pick_cam_x, int32_t pick_cam_y)
{
    if (!w || !cmd)
        return false;
    int64_t width = vw ? vw : 800u;
    int64_t height = vh ? vh : 600u;
    int32_t max_s = w->log_count > 1u ? (int32_t)(w->log_count - 1u) : 0;

    if (cmd->kind == INQ_CMD_MOVE_TO || cmd->kind == INQ_CMD_PRIMARY_ACTION) {
        int32_t x = cmd->x, y = cmd->y;
        const struct inq_lgfx_node *hud = inq_world_main_hud(w);
        struct inq_world_hud_offset offsets[INQ_WORLD_MAX_HUD_OFFSETS];
        const struct inq_world_hud_offset zero = { 0, 0 };
        inq_world_compute_hud_offsets(hud, (uint32_t)width, (uint32_t)height, offsets);
        if (w->has_portrait && x >= 1 && x < 77 && y >= 7 && y < 99) {
            w->pending_ui_action = INQ_WORLD_UI_CHARACTER;
            return true;
        }
        if (hud) {
            for (size_t i = 0; i < hud->widget_count; ++i) {
                const struct inq_lgfx_widget *widget = &hud->widgets[i];
                if (strcmp(widget->name, "portrait_lct") == 0 &&
                    point_in_hud_widget(hud, widget, offsets, x, y)) {
                    w->pending_ui_action = INQ_WORLD_UI_CHARACTER;
                    return true;
                }
            }
            for (size_t i = 0; i < hud->widget_count; ++i) {
                const struct inq_lgfx_widget *widget = &hud->widgets[i];
                enum inq_world_ui_action action = INQ_WORLD_UI_NONE;
                unsigned int slot = 0u;
                if (strcmp(widget->name, "maintop_bt2") == 0 ||
                    strcmp(widget->name, "mainmiddle_bt2") == 0)
                    action = INQ_WORLD_UI_JOURNAL;
                else if (strcmp(widget->name, "mainbottom_bt2") == 0)
                    action = INQ_WORLD_UI_INVENTORY;
                else if (strncmp(widget->name, "unislot", 7u) == 0) {
                    const char *suffix = widget->name + 7;
                    if (strcmp(suffix, "10_ia") == 0)
                        slot = 10u;
                    else if (suffix[0] >= '1' && suffix[0] <= '9' &&
                             strcmp(suffix + 1, "_ia") == 0)
                        slot = (unsigned int)(suffix[0] - '0');
                }
                if ((action == INQ_WORLD_UI_NONE && slot == 0u) ||
                    !point_in_hud_widget(hud, widget, offsets, x, y))
                    continue;
                if (slot != 0u) {
                    bool quick_cast = cmd->source == INQ_INPUT_TOUCH &&
                                      w->hotbar_slot == slot - 1u;
                    w->hotbar_slot = slot - 1u;
                    w->selected_catalog_spell = 0u;
                    if (slot - 1u < INQ_WORLD_CLASS_SPELLS)
                        w->selected_spell = (uint8_t)(slot - 1u);
                    if (quick_cast) {
                        (void)inq_world_quick_cast_selected(w);
                    } else {
                        char line[32];
                        snprintf(line, sizeof(line), "Quickslot %u", slot);
                        inq_world_push_log(w, line);
                    }
                } else {
                    w->pending_ui_action = action;
                }
                return true;
            }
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
        }

        if (player_is_dead(w))
            return false;
        int32_t wx = clamp_coord((int64_t)x + pick_cam_x, INT32_MIN, INT32_MAX);
        int32_t wy = clamp_coord((int64_t)y + pick_cam_y, INT32_MIN, INT32_MAX);
        if (cmd->kind == INQ_CMD_PRIMARY_ACTION && (cmd->param & 2u) != 0u) {
            w->pending_kind = INQ_INTERACT_NONE;
            w->pending_index = -1;
            w->has_target = false;
            w->path_count = 0u;
            w->player_moving = false;
            return inq_world_combat_attack_in_place(w, wx, wy);
        }
        int32_t tx = wx, ty = wy;
        w->pending_kind = INQ_INTERACT_NONE;
        w->pending_index = -1;
        int64_t best_d2 = INT64_MAX;
        for (size_t i = 0; i < w->ground_item_count; ++i) {
            const struct inq_world_item *item = &w->ground_items[i];
            int64_t dx = (int64_t)wx - item->x, dy = (int64_t)wy - item->y;
            if (item->collected || item->kind != 0u || !within_radius(dx, dy, 24))
                continue;
            int64_t d2 = dx * dx + dy * dy;
            if (d2 >= best_d2)
                continue;
            best_d2 = d2;
            w->pending_kind = INQ_INTERACT_ITEM;
            w->pending_index = (int32_t)i;
            tx = item->x;
            ty = item->y;
        }
        for (size_t i = 0; i < w->npc_count; ++i) {
            const struct inq_world_npc *npc = &w->npcs[i];
            if (npc->dead)
                continue;
            int64_t dx = (int64_t)wx - npc->x, dy = (int64_t)wy - npc->y;
            if (!(within_radius(dx, dy, 36) ||
                  (dx >= -22 && dx <= 22 && dy >= -84 && dy <= 8)))
                continue;
            int64_t d2 = dx * dx + dy * dy;
            if (d2 >= best_d2)
                continue;
            best_d2 = d2;
            w->pending_kind = INQ_INTERACT_NPC;
            w->pending_index = (int32_t)i;
            tx = npc->x;
            ty = npc->y;
        }
        for (size_t i = 0; i < w->object_count; ++i) {
            const struct inq_world_object *obj = &w->objects[i];
            bool worldmap = obj->kind == INQ_OBJ_WORLDMAP;
            if (obj->kind != INQ_OBJ_PORTAL && obj->kind != INQ_OBJ_DOOR &&
                obj->kind != INQ_OBJ_CONTAINER && obj->kind != INQ_OBJ_SCRIPT &&
                !(obj->kind == INQ_OBJ_DIALOGUE && inq_world_object_is_active(w, obj)) &&
                !(worldmap && (obj->x >= 0 || obj->interact_x >= 0)))
                continue;
            int64_t dx = (int64_t)wx - obj->x, dy = (int64_t)wy - obj->y;
            int64_t ix = (int64_t)wx - obj->interact_x;
            int64_t iy = (int64_t)wy - obj->interact_y;
            /* An out-of-radius point cannot be closer than an in-radius point. */
            int64_t origin_d2 = (!worldmap || obj->x >= 0) && within_radius(dx, dy, 48)
                ? dx * dx + dy * dy : INT64_MAX;
            int64_t interact_d2 = (!worldmap || obj->interact_x >= 0) && within_radius(ix, iy, 48)
                ? ix * ix + iy * iy : INT64_MAX;
            int64_t d2 = origin_d2 < interact_d2 ? origin_d2 : interact_d2;
            if (d2 >= best_d2)
                continue;
            best_d2 = d2;
            w->pending_kind = INQ_INTERACT_OBJECT;
            w->pending_index = (int32_t)i;
            tx = obj->interact_x;
            ty = obj->interact_y;
        }
        if (cmd->kind == INQ_CMD_PRIMARY_ACTION &&
            cmd->source == INQ_INPUT_CONTROLLER && best_d2 == INT64_MAX &&
            within_radius((int64_t)wx - w->player_x, (int64_t)wy - w->player_y, 48)) {
            for (size_t i = 0; i < w->ground_item_count; ++i) {
                const struct inq_world_item *item = &w->ground_items[i];
                int64_t dx = (int64_t)w->player_x - item->x;
                int64_t dy = (int64_t)w->player_y - item->y;
                if (item->collected || item->kind != 0u || !within_radius(dx, dy, 96))
                    continue;
                int64_t d2 = dx * dx + dy * dy;
                if (d2 >= best_d2)
                    continue;
                best_d2 = d2;
                w->pending_kind = INQ_INTERACT_ITEM;
                w->pending_index = (int32_t)i;
                tx = item->x;
                ty = item->y;
            }
            for (size_t i = 0; i < w->npc_count; ++i) {
                const struct inq_world_npc *npc = &w->npcs[i];
                if (npc->dead || inq_world_is_party_member(w, i))
                    continue;
                int64_t dx = (int64_t)w->player_x - npc->x;
                int64_t dy = (int64_t)w->player_y - npc->y;
                if (!within_radius(dx, dy, 96))
                    continue;
                int64_t d2 = dx * dx + dy * dy;
                if (d2 >= best_d2)
                    continue;
                best_d2 = d2;
                w->pending_kind = INQ_INTERACT_NPC;
                w->pending_index = (int32_t)i;
                tx = npc->x;
                ty = npc->y;
            }
            for (size_t i = 0; i < w->object_count; ++i) {
                const struct inq_world_object *obj = &w->objects[i];
                bool worldmap = obj->kind == INQ_OBJ_WORLDMAP;
                if (obj->kind != INQ_OBJ_PORTAL && obj->kind != INQ_OBJ_DOOR &&
                    obj->kind != INQ_OBJ_CONTAINER && obj->kind != INQ_OBJ_SCRIPT &&
                    !(obj->kind == INQ_OBJ_DIALOGUE && inq_world_object_is_active(w, obj)) &&
                    !(worldmap && (obj->x >= 0 || obj->interact_x >= 0)))
                    continue;
                int64_t dx = (int64_t)w->player_x - obj->x;
                int64_t dy = (int64_t)w->player_y - obj->y;
                int64_t ix = (int64_t)w->player_x - obj->interact_x;
                int64_t iy = (int64_t)w->player_y - obj->interact_y;
                int64_t origin_d2 = (!worldmap || obj->x >= 0) && within_radius(dx, dy, 96)
                    ? dx * dx + dy * dy : INT64_MAX;
                int64_t interact_d2 = (!worldmap || obj->interact_x >= 0) && within_radius(ix, iy, 96)
                    ? ix * ix + iy * iy : INT64_MAX;
                int64_t d2 = origin_d2 < interact_d2 ? origin_d2 : interact_d2;
                if (d2 >= best_d2)
                    continue;
                best_d2 = d2;
                w->pending_kind = INQ_INTERACT_OBJECT;
                w->pending_index = (int32_t)i;
                tx = obj->interact_x;
                ty = obj->interact_y;
            }
        }
        w->target_x = tx;
        w->target_y = ty;
        w->move_dir_x = 0;
        w->move_dir_y = 0;
        w->has_target = plan_world_path(w, tx, ty);
        return true;
    }
    switch (cmd->kind) {
    case INQ_CMD_SECONDARY_ACTION: {
        if (w->dlg.active || player_is_dead(w))
            return false;
        int32_t wx = clamp_coord((int64_t)cmd->x + pick_cam_x, INT32_MIN, INT32_MAX);
        int32_t wy = clamp_coord((int64_t)cmd->y + pick_cam_y, INT32_MIN, INT32_MAX);
        if (cmd->source == INQ_INPUT_CONTROLLER &&
            within_radius((int64_t)wx - w->player_x, (int64_t)wy - w->player_y, 48)) {
            int32_t hx, hy;
            if (find_nearest_hostile(w, 320, &hx, &hy)) {
                wx = hx;
                wy = hy;
            }
        }
        return cast_selected_at(w, wx, wy);
    }
    case INQ_CMD_MOVE_DIR:
        if (player_is_dead(w))
            return false;
        w->pending_kind = INQ_INTERACT_NONE;
        w->pending_index = -1;
        w->move_dir_x = cmd->dx;
        w->move_dir_y = cmd->dy;
        w->has_target = false;
        w->path_count = 0u;
        w->path_index = 0u;
        return true;
    case INQ_CMD_STOP_HOLD:
        clear_player_movement(w);
        return true;
    case INQ_CMD_HOTBAR_SLOT:
        w->hotbar_slot = cmd->param % 10u;
        w->selected_catalog_spell = 0u;
        if (w->hotbar_slot < INQ_WORLD_CLASS_SPELLS)
            w->selected_spell = (uint8_t)w->hotbar_slot;
        return true;
    case INQ_CMD_SCROLL: {
        int32_t d = cmd->dy != 0 ? cmd->dy : cmd->dx;
        int32_t delta = (d > 0) - (d < 0);
        w->log_scroll = clamp_coord((int64_t)w->log_scroll + delta, 0, max_s);
        return true;
    }
    case INQ_CMD_PARTY_ATTACK:
        return !w->dlg.active && inq_world_party_issue_command(w, INQ_PARTY_STANCE_CHARGE, -1);
    case INQ_CMD_PARTY_FOLLOW:
        return !w->dlg.active && inq_world_party_issue_command(w, INQ_PARTY_STANCE_HOLD_WEAPONS, -1);
    case INQ_CMD_PARTY_GUARD:
        return !w->dlg.active && inq_world_party_issue_command(w, INQ_PARTY_STANCE_STAY_HERE, -1);
    case INQ_CMD_PARTY_HOLD: {
        if (w->dlg.active)
            return false;
        int32_t wx = clamp_coord((int64_t)cmd->x + pick_cam_x, INT32_MIN, INT32_MAX);
        int32_t wy = clamp_coord((int64_t)cmd->y + pick_cam_y, INT32_MIN, INT32_MAX);
        int32_t target = -1;
        int64_t best_d2 = INT64_MAX;
        for (size_t i = 0u; i < w->npc_count; ++i) {
            const struct inq_world_npc *npc = &w->npcs[i];
            int64_t dx = (int64_t)wx - npc->x;
            int64_t dy = (int64_t)wy - npc->y;
            if (npc->dead || !(within_radius(dx, dy, 44) ||
                (dx >= -24 && dx <= 24 && dy >= -84 && dy <= 10)) ||
                inq_world_is_party_member(w, i))
                continue;
            int64_t d2 = dx * dx + dy * dy;
            if (d2 < best_d2) {
                best_d2 = d2;
                target = (int32_t)i;
            }
        }
        return inq_world_party_issue_command(w, INQ_PARTY_STANCE_ATTACK_TARGET, target);
    }
    case INQ_CMD_PARTY_HELP:
        return !w->dlg.active && inq_world_party_issue_command(w, INQ_PARTY_STANCE_HELP_ME, -1);
    case INQ_CMD_IDENTIFY:
        return !w->dlg.active && inq_world_toggle_party_auto_potion(w);
    case INQ_CMD_REPAIR:
        return !w->dlg.active && inq_world_toggle_run_mode(w);
    case INQ_CMD_COMBAT_STANCE:
        return !w->dlg.active && inq_world_cycle_combat_stance(w);
    case INQ_CMD_ATTACK_MODE:
        return !w->dlg.active && inq_world_toggle_attack_mode(w);
    case INQ_CMD_SKILL_DEFENSE:
        return !w->dlg.active && inq_world_activate_combat_skill(w, 0u);
    case INQ_CMD_SKILL_STRIKE:
        return !w->dlg.active && inq_world_activate_combat_skill(w, 1u);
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
    int64_t min_x = x0 < x1 ? x0 : x1, max_x = x0 > x1 ? x0 : x1;
    int64_t min_y = y0 < y1 ? y0 : y1, max_y = y0 > y1 ? y0 : y1;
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

    if (cnt > 2u) {
        if (cnt <= 16u) {
            for (size_t i = 1u; i < cnt; ++i) {
                double value = ts[i];
                size_t j = i;
                while (j > 0u && ts[j - 1u] > value) {
                    ts[j] = ts[j - 1u];
                    --j;
                }
                ts[j] = value;
            }
        } else {
            qsort(ts, cnt, sizeof ts[0], cmp_double);
        }
    }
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

static bool segment_walkable_hint(const struct inq_mps *mps, int32_t x0, int32_t y0,
                                  int32_t x1, int32_t y1, size_t *io_poly_hint)
{
    size_t p0 = SIZE_MAX;
    if (io_poly_hint && *io_poly_hint < mps->poly_count &&
        inq_mps_point_in_poly(mps, *io_poly_hint, x0, y0)) {
        p0 = *io_poly_hint;
    } else if (!inq_mps_point_walkable(mps, x0, y0, &p0)) {
        return false;
    }
    if (io_poly_hint)
        *io_poly_hint = p0;
    if (x0 == x1 && y0 == y1)
        return true;
    if (inq_mps_point_in_poly(mps, p0, x1, y1) &&
        segment_walkable_range(mps, p0, p0 + 1u, true, x0, y0, x1, y1)) {
        return true;
    }
    return segment_walkable_range(mps, 0u, mps->poly_count, false, x0, y0, x1, y1);
}

static bool segment_walkable(const struct inq_mps *mps, int32_t x0, int32_t y0,
                             int32_t x1, int32_t y1)
{
    return segment_walkable_hint(mps, x0, y0, x1, y1, NULL);
}

static double door_orientation(double ax, double ay, double bx, double by,
                               double cx, double cy)
{
    return (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
}

static bool door_on_segment(double ax, double ay, double bx, double by,
                            double px, double py)
{
    return px >= (ax < bx ? ax : bx) && px <= (ax > bx ? ax : bx) &&
           py >= (ay < by ? ay : by) && py <= (ay > by ? ay : by);
}

static bool segment_intersects_segment(double ax, double ay, double bx, double by,
                                       double cx, double cy, double dx, double dy)
{
    double o1 = door_orientation(ax, ay, bx, by, cx, cy);
    double o2 = door_orientation(ax, ay, bx, by, dx, dy);
    double o3 = door_orientation(cx, cy, dx, dy, ax, ay);
    double o4 = door_orientation(cx, cy, dx, dy, bx, by);
    if (((o1 < 0.0 && o2 > 0.0) || (o1 > 0.0 && o2 < 0.0)) &&
        ((o3 < 0.0 && o4 > 0.0) || (o3 > 0.0 && o4 < 0.0)))
        return true;
    return (o1 == 0.0 && door_on_segment(ax, ay, bx, by, cx, cy)) ||
        (o2 == 0.0 && door_on_segment(ax, ay, bx, by, dx, dy)) ||
        (o3 == 0.0 && door_on_segment(cx, cy, dx, dy, ax, ay)) ||
        (o4 == 0.0 && door_on_segment(cx, cy, dx, dy, bx, by));
}

static bool segment_blocked_by_door(const struct inq_world *w, int32_t x0, int32_t y0,
                                    int32_t x1, int32_t y1, int32_t ignore_obj_idx)
{
    const double rad_sq = 36.0 * 36.0;
    double dx = (double)x1 - x0, dy = (double)y1 - y0;
    int32_t min_x = x0 < x1 ? x0 : x1, max_x = x0 > x1 ? x0 : x1;
    int32_t min_y = y0 < y1 ? y0 : y1, max_y = y0 > y1 ? y0 : y1;
    if (w->has_level_mps) {
        const struct inq_mps *mps = &w->level_mps;
        for (size_t k = 0u; k < w->mps_door_poly_count; ++k) {
            uint32_t pi = w->mps_door_polys[k];
            const struct inq_mps_poly *poly = &mps->polys[pi];
            if (poly->max_x < min_x || poly->min_x > max_x ||
                poly->max_y < min_y || poly->min_y > max_y)
                continue;
            size_t i;
            for (i = 0u; i < w->object_count; ++i) {
                const struct inq_world_object *obj = &w->objects[i];
                if (obj->kind == INQ_OBJ_DOOR && obj->map_index == (size_t)(poly->flags - 1u))
                    break;
            }
            if (i == w->object_count || w->objects[i].opened ||
                (ignore_obj_idx >= 0 && i == (size_t)ignore_obj_idx))
                continue;
            bool start_inside = inq_mps_point_in_poly(mps, pi, x0, y0);
            bool end_inside = inq_mps_point_in_poly(mps, pi, x1, y1);
            if (!start_inside && end_inside)
                return true;
            const struct inq_mps_vert *ring = path_poly_ring(mps, poly);
            if (!ring)
                continue;
            bool has_exit = false;
            double exit_t = 0.0;
            for (size_t j = 0u; j < poly->vert_count; ++j) {
                const struct inq_mps_vert *a = &ring[j];
                const struct inq_mps_vert *b = &ring[(j + 1u) % poly->vert_count];
                if (!segment_intersects_segment(x0, y0, x1, y1, a->x, a->y, b->x, b->y))
                    continue;
                if (!start_inside || end_inside)
                    return true;
                double sdx = (double)x1 - x0, sdy = (double)y1 - y0;
                double edx = (double)b->x - a->x, edy = (double)b->y - a->y;
                double denom = sdx * edy - sdy * edx;
                if (denom == 0.0)
                    return true;
                double t = (((double)a->x - x0) * edy - ((double)a->y - y0) * edx) / denom;
                if (!has_exit) {
                    has_exit = true;
                    exit_t = t;
                } else if (fabs(t - exit_t) > 1e-6) {
                    return true;
                }
            }
        }
    }
    for (size_t i = 0; i < w->object_count; ++i) {
        const struct inq_world_object *obj = &w->objects[i];
        if (obj->kind != INQ_OBJ_DOOR || obj->opened || obj->has_mps_polys ||
            (ignore_obj_idx >= 0 && i == (size_t)ignore_obj_idx))
            continue;
        if ((int64_t)obj->x < (int64_t)min_x - 36 ||
            (int64_t)obj->x > (int64_t)max_x + 36 ||
            (int64_t)obj->y < (int64_t)min_y - 36 ||
            (int64_t)obj->y > (int64_t)max_y + 36)
            continue;
        double rx = (double)obj->x - x0, ry = (double)obj->y - y0;
        double t = edge_projection(rx, ry, dx, dy);
        double bx = rx - t * dx, by = ry - t * dy;
        double ex = rx - dx, ey = ry - dy;
        double best_d2 = bx * bx + by * by;
        double start_d2 = rx * rx + ry * ry;
        double end_d2 = ex * ex + ey * ey;
        if (best_d2 <= rad_sq && (start_d2 > rad_sq || end_d2 < start_d2 || best_d2 < start_d2))
            return true;
    }
    return false;
}

static bool world_segment_walkable_hint(const struct inq_world *w, int32_t x0, int32_t y0,
                                        int32_t x1, int32_t y1, int32_t ignore_obj_idx,
                                        size_t *io_poly_hint)
{
    return (!w->has_level_mps || w->level_mps.poly_count == 0u ||
            segment_walkable_hint(&w->level_mps, x0, y0, x1, y1, io_poly_hint)) &&
           !segment_blocked_by_door(w, x0, y0, x1, y1, ignore_obj_idx);
}

static bool world_segment_walkable(const struct inq_world *w, int32_t x0, int32_t y0,
                                   int32_t x1, int32_t y1, int32_t ignore_obj_idx)
{
    return world_segment_walkable_hint(w, x0, y0, x1, y1, ignore_obj_idx, NULL);
}

bool inq_world_segment_walkable(const struct inq_world *w, int32_t x0, int32_t y0,
                                int32_t x1, int32_t y1)
{
    return world_segment_walkable(w, x0, y0, x1, y1, -1);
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

static bool world_segment_in_poly(const struct inq_world *w, size_t poly_idx,
                                  int32_t x0, int32_t y0, int32_t x1, int32_t y1)
{
    return segment_in_poly(&w->level_mps, poly_idx, x0, y0, x1, y1) &&
           !segment_blocked_by_door(w, x0, y0, x1, y1, -1);
}

static bool poly_boundary_route(const struct inq_world *w, size_t poly_idx,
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
        if (ds < start_cost && world_segment_in_poly(w, poly_idx, sx, sy, x, y)) {
            vs = i;
            start_cost = ds;
        }
        if (dg < goal_cost && world_segment_in_poly(w, poly_idx, x, y, gx, gy)) {
            vg = i;
            goal_cost = dg;
        }
    }
    if (vs == SIZE_MAX || vg == SIZE_MAX)
        return false;

    uint64_t forward = 0u, backward = 0u;
    bool fwd_ok = true, bwd_ok = true;
    for (size_t i = vs; i != vg;) {
        size_t next = (i + 1u) % vc;
        if (segment_blocked_by_door(w, ring[i].x, ring[i].y, ring[next].x, ring[next].y, -1)) {
            fwd_ok = false;
            break;
        }
        forward += dist_i64(ring[i].x, ring[i].y, ring[next].x, ring[next].y);
        i = next;
    }
    for (size_t i = vs; i != vg;) {
        size_t next = i == 0u ? vc - 1u : i - 1u;
        if (segment_blocked_by_door(w, ring[i].x, ring[i].y, ring[next].x, ring[next].y, -1)) {
            bwd_ok = false;
            break;
        }
        backward += dist_i64(ring[i].x, ring[i].y, ring[next].x, ring[next].y);
        i = next;
    }
    if (!fwd_ok && !bwd_ok)
        return false;
    bool use_forward = fwd_ok && (!bwd_ok || forward <= backward);
    if (out_cost)
        *out_cost = start_cost + (use_forward ? forward : backward) + goal_cost;
    if (out_pts) {
        size_t count = 0u;
        for (size_t i = vs; count < out_cap;) {
            out_pts[count++] = (struct inq_world_point){ ring[i].x, ring[i].y };
            if (i == vg) {
                if (count < out_cap)
                    out_pts[count++] = (struct inq_world_point){ gx, gy };
                break;
            }
            i = use_forward ? (i + 1u) % vc : (i == 0u ? vc - 1u : i - 1u);
        }
        if (out_count)
            *out_count = count;
    }
    return true;
}

static bool poly_route_points(const struct inq_world *w, size_t poly_idx,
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

    const struct inq_mps *mps = &w->level_mps;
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
            return poly_boundary_route(w, poly_idx, ring, vc, sx, sy, gx, gy,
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
                world_segment_in_poly(w, poly_idx, pts[u].x, pts[u].y, pts[v].x, pts[v].y)) {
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
    return poly_route_points(w, poly_idx, w->player_x, w->player_y, gx, gy,
                             w->path, INQ_WORLD_PATH_MAX, &w->path_count, NULL);
}

static void path_relax(const struct inq_world *w, struct path_search *s, uint32_t u, size_t nbr,
                       struct inq_world_point portal, int32_t gx, int32_t gy)
{
    uint64_t step_cost = 0u;
    if (world_segment_in_poly(w, u, s->entry_x[u], s->entry_y[u], portal.x, portal.y)) {
        step_cost = dist_i64(s->entry_x[u], s->entry_y[u], portal.x, portal.y);
    } else if (!poly_route_points(w, u, s->entry_x[u], s->entry_y[u],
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
    bool direct = world_segment_walkable(w, w->player_x, w->player_y, gx, gy, -1);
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
            (world_segment_in_poly(w, u, s.entry_x[u], s.entry_y[u], gx, gy) ||
             poly_route_points(w, goal_poly, s.entry_x[u], s.entry_y[u],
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
                    path_relax(w, &s, u, nbr, portal, gx, gy);
            }
        } else {
            for (size_t nbr = 0u; nbr < n; ++nbr) {
                struct inq_world_point portal;
                if (!s.closed[nbr] && path_overlap_portal(mps, u, nbr, &portal))
                    path_relax(w, &s, u, nbr, portal, gx, gy);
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
        if (!world_segment_walkable(w, cur_pt.x, cur_pt.y, next.x, next.y, -1)) {
            size_t vc = mps->polys[raw_poly[leg]].vert_count;
            if (vc > limit - 2u) {
                exp_complete = false;
                break;
            }
            size_t sub_cap = vc + 2u;
            sub = malloc(sub_cap * sizeof *sub);
            if (!sub || !poly_route_points(w, raw_poly[leg], cur_pt.x, cur_pt.y,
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
            if (world_segment_walkable(w, cur_x, cur_y, exp_pts[j].x, exp_pts[j].y, -1)) {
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

static uint8_t player_dir_from_delta(int64_t dx, int64_t dy)
{
    return chr_dir_from_delta(dx, dy);
}

static uint64_t script_flag_key_hash(const char *scope, const char *name)
{
    uint64_t hash = UINT64_C(14695981039346656037);
    const unsigned char *p = (const unsigned char *)scope;
    while (*p) {
        hash ^= (unsigned char)ascii_lower((char)*p++);
        hash *= UINT64_C(1099511628211);
    }
    hash ^= 0x1fu;
    hash *= UINT64_C(1099511628211);
    p = (const unsigned char *)name;
    while (*p) {
        hash ^= (unsigned char)ascii_lower((char)*p++);
        hash *= UINT64_C(1099511628211);
    }
    return hash;
}

static uint64_t script_flag_var_hash(const struct inq_world_script_var *var)
{
    return script_flag_key_hash(var->scope, var->name);
}

static bool script_flag_hash_rebuild(struct inq_world *w)
{
    size_t cap = 8u;
    while (cap < w->script_flag_count * 2u) {
        if (cap > SIZE_MAX / 2u)
            return false;
        cap *= 2u;
    }
    uint32_t *slots = malloc(cap * sizeof(*slots));
    if (!slots)
        return false;
    for (size_t i = 0u; i < cap; ++i)
        slots[i] = UINT32_MAX;
    for (size_t i = 0u; i < w->script_flag_count; ++i) {
        size_t slot = (size_t)script_flag_var_hash(&w->script_flags[i]) & (cap - 1u);
        while (slots[slot] != UINT32_MAX)
            slot = (slot + 1u) & (cap - 1u);
        slots[slot] = (uint32_t)i;
    }
    free(w->script_flag_hash);
    w->script_flag_hash = slots;
    w->script_flag_hash_cap = cap;
    w->script_flag_hash_count = w->script_flag_count;
    w->script_flag_hash_dirty = false;
    w->active_pot_buff_hint = 0u;
    for (size_t i = 0u; i < w->script_flag_count; ++i) {
        if (eq_ascii_ci(w->script_flags[i].scope, "$pot_buff") &&
            w->script_flags[i].value > 0)
            ++w->active_pot_buff_hint;
    }
    return true;
}

static struct inq_world_script_var *find_script_var(struct inq_world *w,
                                                     const char *scope, const char *name)
{
    if (!w || !scope || !name)
        return NULL;
    if (w->vfs != NULL && w->script_flag_count >= 16u &&
        (w->script_flag_hash_dirty ||
         w->script_flag_hash_count != w->script_flag_count ||
         !w->script_flag_hash))
        (void)script_flag_hash_rebuild(w);
    if (!w->script_flag_hash_dirty &&
        w->script_flag_hash_count == w->script_flag_count &&
        w->script_flag_hash && w->script_flag_hash_cap) {
        size_t slot = (size_t)script_flag_key_hash(scope, name) & (w->script_flag_hash_cap - 1u);
        size_t scope_len = strlen(scope), name_len = strlen(name);
        for (size_t probes = 0u; probes < w->script_flag_hash_cap; ++probes) {
            uint32_t index = w->script_flag_hash[slot];
            if (index == UINT32_MAX)
                return NULL;
            if ((size_t)index < w->script_flag_count) {
                struct inq_world_script_var *var = &w->script_flags[index];
                if (slice_equal(scope, scope_len, var->scope) &&
                    slice_equal(name, name_len, var->name))
                    return var;
            }
            slot = (slot + 1u) & (w->script_flag_hash_cap - 1u);
        }
        return NULL;
    }
    size_t scope_len = strlen(scope), name_len = strlen(name);
    for (size_t i = 0u; i < w->script_flag_count; ++i) {
        struct inq_world_script_var *var = &w->script_flags[i];
        if (slice_equal(scope, scope_len, var->scope) && slice_equal(name, name_len, var->name))
            return var;
    }
    return NULL;
}

static const struct inq_world_script_var *find_script_var_const(const struct inq_world *w,
                                                                 const char *scope,
                                                                 const char *name)
{
    return find_script_var((struct inq_world *)w, scope, name);
}

static int32_t get_script_var(const struct inq_world *w, const char *scope, const char *name)
{
    const struct inq_world_script_var *var = find_script_var_const(w, scope, name);
    return var ? var->value : 0;
}

int32_t inq_world_player_alignment(const struct inq_world *w)
{
    if (!w)
        return 50;
    for (size_t i = 0u; i < w->script_flag_count; ++i) {
        const struct inq_world_script_var *var = &w->script_flags[i];
        if (eq_ascii_ci(var->scope, "$player") && eq_ascii_ci(var->name, "alignment"))
            return clamp_coord(var->value, 0, 100);
    }
    return 50;
}

static bool has_script_var(const struct inq_world *w, const char *scope, const char *name)
{
    return find_script_var_const(w, scope, name) != NULL;
}

static void remove_script_var(struct inq_world *w, const char *scope, const char *name)
{
    for (size_t i = 0u; i < w->script_flag_count; ++i) {
        if (strcmp(w->script_flags[i].scope, scope) == 0 &&
            strcmp(w->script_flags[i].name, name) == 0) {
            memmove(&w->script_flags[i], &w->script_flags[i + 1u],
                    (w->script_flag_count - i - 1u) * sizeof(*w->script_flags));
            --w->script_flag_count;
            return;
        }
    }
}

static bool reserve_script_vars(struct inq_world *w, size_t extra)
{
    if (extra <= w->script_flag_cap - w->script_flag_count)
        return true;
    size_t max_cap = SIZE_MAX / sizeof(*w->script_flags);
    if (extra > max_cap - w->script_flag_count)
        return false;
    size_t needed = w->script_flag_count + extra;
    size_t cap = w->script_flag_cap <= max_cap / 2u
        ? w->script_flag_cap * 2u : max_cap;
    if (cap == 0u)
        cap = max_cap < 64u ? max_cap : 64u;
    if (cap < needed)
        cap = needed;
    struct inq_world_script_var *vars = realloc(w->script_flags, cap * sizeof(*vars));
    if (!vars)
        return false;
    w->script_flags = vars;
    w->script_flag_cap = cap;
    return true;
}

static void set_script_var(struct inq_world *w, const char *scope, const char *name, int32_t value)
{
    if (!w || !scope || !name)
        return;
    size_t scope_len = strlen(scope);
    size_t name_len = strlen(name);
    struct inq_world_script_var *existing = find_script_var(w, scope, name);
    if (existing) {
        int32_t old_value = existing->value;
        existing->value = value;
        if (eq_ascii_ci(scope, "$pot_buff") && old_value <= 0 && value > 0)
            ++w->active_pot_buff_hint;
        else if (eq_ascii_ci(scope, "$pot_buff") && old_value > 0 && value <= 0 &&
                 w->active_pot_buff_hint > 0u)
            --w->active_pot_buff_hint;
        return;
    }
    if (!reserve_script_vars(w, 1u))
        return;
    struct inq_world_script_var *var = &w->script_flags[w->script_flag_count++];
    copy_slice(var->scope, sizeof(var->scope), scope, scope_len);
    copy_slice(var->name, sizeof(var->name), name, name_len);
    var->value = value;
    if (eq_ascii_ci(scope, "$pot_buff") && value > 0)
        ++w->active_pot_buff_hint;
    if (!w->script_flag_hash_dirty && w->script_flag_hash &&
        w->script_flag_hash_cap && w->script_flag_count * 2u <= w->script_flag_hash_cap &&
        w->script_flag_hash_count + 1u == w->script_flag_count) {
        size_t slot = (size_t)script_flag_var_hash(var) & (w->script_flag_hash_cap - 1u);
        while (w->script_flag_hash[slot] != UINT32_MAX)
            slot = (slot + 1u) & (w->script_flag_hash_cap - 1u);
        w->script_flag_hash[slot] = (uint32_t)(w->script_flag_count - 1u);
        ++w->script_flag_hash_count;
    } else {
        w->script_flag_hash_dirty = true;
    }
}

static bool script_word_char(char c)
{
    return isalnum((unsigned char)c) || c == '_';
}

static const char *skip_script_comment(const char *p)
{
    if (*p == '#' || (p[0] == '/' && p[1] == '/')) {
        while (*p && *p != '\n' && *p != '\r')
            ++p;
    } else if (p[0] == '/' && p[1] == '*') {
        const char *end = strstr(p + 2, "*/");
        p = end ? end + 2 : p + strlen(p);
    }
    return p;
}

static const char *skip_script_space(const char *p, bool separators)
{
    for (;;) {
        if (isspace((unsigned char)*p) || (separators && *p == ';')) {
            ++p;
        } else {
            const char *next = skip_script_comment(p);
            if (next == p)
                return p;
            p = next;
        }
    }
}

static const char *take_script_word(const char *p, const char *word)
{
    size_t len = strlen(word);
    return strncmp(p, word, len) == 0 && !script_word_char(p[len]) ? p + len : p;
}

static const char *take_script_ident(const char *p, char *ident, size_t capacity)
{
    if (!isalpha((unsigned char)*p) && *p != '_')
        return p;
    const char *end = p + 1;
    while (script_word_char(*end))
        ++end;
    size_t len = (size_t)(end - p);
    ident[0] = '\0';
    if (len < capacity)
        copy_slice(ident, capacity, p, len);
    return end;
}

static const char *take_script_arg_token(const char *p, char *out, size_t cap)
{
    const char *start = p;
    size_t len = 0u;
    if (cap > 0u)
        out[0] = '\0';
    if (*p == '"') {
        ++p;
        while (*p && *p != '"') {
            char ch = *p++;
            if (ch == '\\' && *p)
                ch = *p++;
            if (len < cap)
                out[len] = ch;
            ++len;
        }
        if (*p != '"' || len >= cap) {
            if (cap > 0u)
                out[0] = '\0';
            return start;
        }
        out[len] = '\0';
        return p + 1;
    }
    while (*p && !isspace((unsigned char)*p) && !strchr("|&!()=<>;\r\n", *p)) {
        char ch = *p++;
        if (ch == '\\' && *p == ' ') {
            ch = ' ';
            ++p;
        }
        if (len < cap)
            out[len] = ch;
        ++len;
    }
    if (len >= cap) {
        if (cap > 0u)
            out[0] = '\0';
        return start;
    }
    out[len] = '\0';
    return p;
}

static uint8_t get_quest_state(const struct inq_world *w, const char *id)
{
    size_t len = strlen(id);
    for (size_t i = 0; i < w->quest_count; ++i) {
        if (slice_equal(id, len, w->quests[i].id))
            return w->quests[i].state;
    }
    return 0u;
}

static bool reserve_quests(struct inq_world *w, size_t extra)
{
    if (extra <= w->quest_cap - w->quest_count)
        return true;
    size_t max_cap = SIZE_MAX / sizeof(*w->quests);
    if (extra > max_cap - w->quest_count)
        return false;
    size_t needed = w->quest_count + extra;
    size_t cap = w->quest_cap <= max_cap / 2u ? w->quest_cap * 2u : max_cap;
    if (!cap)
        cap = 32u;
    if (cap < needed)
        cap = needed;
    struct inq_world_quest *quests = realloc(w->quests, cap * sizeof(*quests));
    if (!quests)
        return false;
    w->quests = quests;
    w->quest_cap = cap;
    return true;
}

static bool set_quest_state(struct inq_world *w, const char *id, uint8_t state)
{
    size_t len = strlen(id);
    if (!len || len >= sizeof(w->quests[0].id))
        return false;
    for (size_t i = 0; i < w->quest_count; ++i) {
        if (slice_equal(id, len, w->quests[i].id)) {
            if (state > w->quests[i].state)
                w->quests[i].state = state;
            return true;
        }
    }
    if (!reserve_quests(w, 1u))
        return false;
    struct inq_world_quest *quest = &w->quests[w->quest_count++];
    copy_slice(quest->id, sizeof(quest->id), id, len);
    quest->state = state;
    return true;
}

static void unset_quest(struct inq_world *w, const char *id)
{
    size_t len = strlen(id);
    for (size_t i = 0; i < w->quest_count; ++i) {
        if (slice_equal(id, len, w->quests[i].id)) {
            --w->quest_count;
            memmove(&w->quests[i], &w->quests[i + 1u],
                    (w->quest_count - i) * sizeof(*w->quests));
            return;
        }
    }
}

static bool has_note_entry(const struct inq_world *w, const char *id)
{
    size_t len = strlen(id);
    for (size_t i = 0; i < w->note_count; ++i) {
        if (slice_equal(id, len, w->notes[i].id))
            return true;
    }
    return false;
}

static bool reserve_notes(struct inq_world *w, size_t extra)
{
    if (extra <= w->note_cap - w->note_count)
        return true;
    size_t max_cap = SIZE_MAX / sizeof(*w->notes);
    if (extra > max_cap - w->note_count)
        return false;
    size_t needed = w->note_count + extra;
    size_t cap = w->note_cap <= max_cap / 2u ? w->note_cap * 2u : max_cap;
    if (!cap)
        cap = 32u;
    if (cap < needed)
        cap = needed;
    struct inq_world_note *notes = realloc(w->notes, cap * sizeof(*notes));
    if (!notes)
        return false;
    w->notes = notes;
    w->note_cap = cap;
    return true;
}

static bool add_note_entry(struct inq_world *w, const char *id)
{
    size_t len = strlen(id);
    if (!len || len >= sizeof(w->notes[0].id))
        return false;
    if (has_note_entry(w, id))
        return true;
    if (!reserve_notes(w, 1u))
        return false;
    copy_slice(w->notes[w->note_count++].id, sizeof(w->notes[0].id), id, len);
    return true;
}

static size_t find_inventory_item(const struct inq_world *w, const char *id)
{
    size_t len = strlen(id);
    for (size_t i = 0; i < w->inventory_count; ++i) {
        if (w->inventory[i].count && slice_equal(id, len, w->inventory[i].item_id))
            return i;
    }
    return w->inventory_count;
}

static bool item_loot_unidentified(const struct inq_item_def *def)
{
    return def && def->dif_of_ident > 0 && (def->flags & 4u) == 0u;
}

static bool add_loot_inventory(struct inq_world *w, const char *item_id,
                               const char *vis_name, uint32_t count, bool *out_unidentified)
{
    const uint32_t add_count = count ? count : 1u;
    const size_t existing = find_inventory_item(w, item_id);
    const struct inq_item_def *def = w->has_itm_db ? inq_itm_find(&w->itm_db, item_id) : NULL;
    const bool loot_unid = item_loot_unidentified(def);
    const uint32_t cur_unid = existing < w->inventory_count
        ? inq_world_inv_unidentified_count(&w->inventory[existing]) : 0u;
    char item_lower[sizeof(w->script_flags[0].name)];
    if (loot_unid &&
        (cur_unid > (uint32_t)INT32_MAX || add_count > (uint32_t)INT32_MAX - cur_unid ||
         !lower_copy_token(item_id, item_lower, sizeof item_lower)))
        return false;
    if (loot_unid && !reserve_script_vars(w, existing < w->inventory_count ? 7u : 1u))
        return false;
    if (!inq_world_add_inventory(w, item_id, vis_name, add_count))
        return false;
    if (loot_unid) {
        const size_t idx = existing < w->inventory_count ? existing : w->inventory_count - 1u;
        if (!write_dlg_var(w, "$inv_uid", item_lower, (int32_t)(cur_unid + add_count)))
            return false;
        w->inventory[idx].unidentified_count = cur_unid + add_count;
        w->inventory[idx].unidentified = true;
    }
    if (out_unidentified)
        *out_unidentified = loot_unid;
    return true;
}

static bool has_inventory_item(const struct inq_world *w, const char *id)
{
    return find_inventory_item(w, id) < w->inventory_count;
}

static bool consume_inventory_item(struct inq_world *w, const char *id)
{
    size_t i = find_inventory_item(w, id);
    if (i == w->inventory_count)
        return false;
    struct inq_world_inv_item *item = &w->inventory[i];
    if (item->count == 1u) {
        item->count = 0u;
        inq_world_clear_inv_item_meta(w, item->item_id);
        --w->inventory_count;
        memmove(&w->inventory[i], &w->inventory[i + 1u],
                (w->inventory_count - i) * sizeof(*w->inventory));
        return true;
    }

    const int32_t max_dur = item->max_durability;
    uint32_t wid, rid, wu, ru;
    int32_t qid, qu;
    extract_inv_pools(item, max_dur, &wid, &qid, &rid, &wu, &qu, &ru);
    uint32_t u = inq_world_inv_unidentified_count(item);
    const uint32_t pristine_id = item->count - u - wid;
    const uint32_t pristine_unid = u - wu;
    --item->count;
    if (pristine_id > 0u)
        return true;

    char item_lower[sizeof(w->script_flags[0].name)];
    const bool has_key = lower_copy_token(item->item_id, item_lower, sizeof item_lower);
    if (wid > 0u) {
        qid = clamp_coord(qid, 0, max_dur - 1);
        rid = worn_pool_remainder(wid, qid, rid, max_dur);
        const uint32_t next_wid = wid - 1u;
        const uint32_t next_rid = next_wid > 0u && rid > 0u ? rid - 1u : 0u;
        if (has_key) {
            if (wu > 0u && get_script_var(w, "$inv_wud", item_lower) <= 0) {
                uint32_t m_n, m_r;
                int32_t m_q;
                worn_pool_merge(next_wid, qid, next_rid, wu, qu, ru, max_dur,
                                &m_n, &m_q, &m_r);
                write_inv_pool_meta(w, item_lower, inv_id_pool_keys, m_n, m_q, m_r, true);
            } else {
                write_inv_pool_meta(w, item_lower, inv_id_pool_keys, next_wid, qid, next_rid, true);
            }
        }
        item->worn_count = next_wid + wu;
        item->durability = next_wid > 0u ? qid : qu;
        item->durability_rem = next_rid;
        return true;
    }

    --u;
    item->unidentified_count = u;
    item->unidentified = u > 0u;
    if (has_key && has_script_var(w, "$inv_uid", item_lower))
        set_script_var(w, "$inv_uid", item_lower, (int32_t)u);
    if (pristine_unid > 0u)
        return true;

    qu = clamp_coord(qu, 0, max_dur - 1);
    ru = worn_pool_remainder(wu, qu, ru, max_dur);
    const uint32_t next_wu = wu - 1u;
    const uint32_t next_ru = next_wu > 0u && ru > 0u ? ru - 1u : 0u;
    if (has_key) {
        write_inv_pool_meta(w, item_lower, inv_unid_pool_keys, next_wu, qu, next_ru, true);
        if (get_script_var(w, "$inv_wud", item_lower) <= 0)
            write_inv_pool_meta(w, item_lower, inv_id_pool_keys, next_wu, qu, next_ru, true);
    }
    item->worn_unid_count = next_wu;
    item->worn_unid_durability = next_wu > 0u ? qu : max_dur;
    item->worn_unid_rem = next_ru;
    item->worn_count = next_wu;
    item->durability = item->worn_unid_durability;
    item->durability_rem = 0u;
    return true;
}

static bool dlg_var_declared(const struct inq_dlg *tree, const char *name)
{
    size_t len = strlen(name);
    for (size_t i = 0; i < tree->var_count; ++i) {
        if (slice_equal(name, len, tree->vars[i].name))
            return true;
    }
    return false;
}

static const char *resolve_dlg_scope(const struct inq_world *w, const char *name)
{
    if (w->running_npc_actions) {
        return dlg_var_declared(&w->running_npc_actions->tree, name) ?
            w->running_npc_actions->dlg_id : "";
    }
    if (!w->dlg.active)
        return "";
    if (dlg_var_declared(&w->dlg.tree, name))
        return w->dlg.dlg_id;
    if (slice_equal(name, strlen(name), "random") &&
        has_script_var(w, w->dlg.dlg_id, name))
        return w->dlg.dlg_id;
    return "";
}

static const char *skip_dlg_space(const char *p)
{
    while (isspace((unsigned char)*p))
        ++p;
    return p;
}

static bool dlg_integer(const char **p, int32_t *value)
{
    char *end;
    const char *start = skip_dlg_space(*p);
    errno = 0;
    intmax_t n = strtoimax(start, &end, 10);
    if (end == start || errno == ERANGE || n < INT32_MIN || n > INT32_MAX)
        return false;
    *value = (int32_t)n;
    *p = end;
    return true;
}

static bool active_npc_dlg_key(const struct inq_world *w, char key[48])
{
    if (w->dlg.active && w->dlg.dlg_id[0])
        return lower_copy_token(w->dlg.dlg_id, key, 48u);
    if (w->active_npc_index >= 0 && (size_t)w->active_npc_index < w->npc_count) {
        const struct inq_world_npc *npc = &w->npcs[w->active_npc_index];
        const char *id = npc->dialogue[0] ? npc->dialogue : npc->id;
        return lower_copy_token(id, key, 48u);
    }
    return false;
}

static int32_t npc_popularity(const struct inq_world *w)
{
    char key[48];
    if (active_npc_dlg_key(w, key) && has_script_var(w, "$pop", key))
        return clamp_coord(get_script_var(w, "$pop", key), 0, 100);
    return clamp_coord(50 + (int64_t)w->reputation / 4, 0, 100);
}

static int32_t npc_target_pop(const struct inq_world *w)
{
    if (w->active_npc_index >= 0 && (size_t)w->active_npc_index < w->npc_count &&
        w->npcs[w->active_npc_index].level > 0)
        return clamp_coord(50 + (int64_t)w->npcs[w->active_npc_index].level * 2, 50, 90);
    return 60;
}

static bool eval_builtin_dlg_macro(const struct inq_world *w, const char *name, size_t len,
                                   int32_t *out)
{
    if (slice_equal(name, len, "TargetPop")) {
        *out = npc_target_pop(w);
        return true;
    }
    if (slice_equal(name, len, "moneypopTargetPop")) {
        int32_t pop = npc_popularity(w);
        int32_t target = npc_target_pop(w);
        int32_t deficit = target > pop ? target - pop : 1;
        int64_t cost = (int64_t)deficit * 5;
        *out = (int32_t)(cost < 10 ? 10 : cost);
        return true;
    }
    size_t prefix = 0u;
    if (len > 8u && slice_equal(name, 8u, "getmoney"))
        prefix = 8u;
    else if (len > 9u && slice_equal(name, 9u, "givemoney"))
        prefix = 9u;
    if (prefix) {
        const char *digits = name + prefix;
        if (strspn(digits, "0123456789") == len - prefix) {
            char *end;
            errno = 0;
            intmax_t amount = strtoimax(digits, &end, 10);
            if (errno != ERANGE && end == name + len && amount >= 0 && amount <= INT32_MAX) {
                *out = (int32_t)amount;
                return true;
            }
        }
    }
    return false;
}

static bool eval_dlg_macro(const struct inq_world *w, const char *name, int32_t *out)
{
    if (strncmp(name, "var:", 4u) == 0 && name[4] != '\0') {
        const char *var = name + 4;
        *out = get_script_var(w, resolve_dlg_scope(w, var), var);
    } else if (!eval_builtin_dlg_macro(w, name, strlen(name), out)) {
        *out = get_script_var(w, resolve_dlg_scope(w, name), name);
    }
    return true;
}

static bool dlg_operand(const struct inq_world *w, const char **p, int32_t *value)
{
    const char *s = skip_dlg_space(*p);
    if (s[0] == '$' && s[1] == '$') {
        const char *close = strstr(s + 2, "$$");
        char macro[48];
        if (!close || close == s + 2 || (size_t)(close - (s + 2)) >= sizeof(macro))
            return false;
        copy_slice(macro, sizeof(macro), s + 2, (size_t)(close - (s + 2)));
        *p = close + 2;
        return eval_dlg_macro(w, macro, value);
    }
    if (dlg_integer(p, value))
        return true;
    char name[sizeof(w->script_flags[0].name)] = "";
    *p = take_script_ident(skip_dlg_space(*p), name, sizeof(name));
    if (!name[0])
        return false;
    size_t len = strlen(name);
    const char *scope = resolve_dlg_scope(w, name);
    if (*scope)
        *value = get_script_var(w, scope, name);
    else if (has_script_var(w, "", name))
        *value = get_script_var(w, "", name);
    else if (slice_equal(name, len, "pmoney"))
        *value = w->gold;
    else if (slice_equal(name, len, "targetpop"))
        *value = npc_target_pop(w);
    else if (slice_equal(name, len, "prep"))
        *value = w->reputation;
    else if (slice_equal(name, len, "popularity"))
        *value = npc_popularity(w);
    else if (slice_equal(name, len, "plevel"))
        *value = w->level;
    else if (slice_equal(name, len, "pclass"))
        *value = (int32_t)w->player_class;
    else if (slice_equal(name, len, "pstr"))
        *value = w->str;
    else if (slice_equal(name, len, "pdex"))
        *value = w->dex;
    else if (slice_equal(name, len, "pcon"))
        *value = w->con;
    else if (slice_equal(name, len, "pint"))
        *value = w->intel;
    else if (slice_equal(name, len, "pcha"))
        *value = w->cha;
    else
        *value = 0;
    return true;
}

struct dlg_cond_parser {
    const struct inq_world *w;
    const char *p;
    bool valid;
};

static bool parse_dlg_or(struct dlg_cond_parser *parser, unsigned depth);

static bool parse_dlg_predicate(struct dlg_cond_parser *parser)
{
    const char *start = skip_dlg_space(parser->p);
    const char *end = start;
    while (script_word_char(*end))
        ++end;
    size_t len = (size_t)(end - start);
    bool hasquest = slice_equal(start, len, "hasquest");
    bool didquest = slice_equal(start, len, "didquest");
    bool noted = slice_equal(start, len, "noted");
    bool playerhasnpc = slice_equal(start, len, "playerhasnpc");
    bool joinedbeing = slice_equal(start, len, "joinedbeing");
    bool isopen = slice_equal(start, len, "isopen");
    bool istrapped = slice_equal(start, len, "istrapped");
    if (hasquest || didquest || noted || playerhasnpc || joinedbeing || isopen || istrapped ||
        slice_equal(start, len, "playerhasitem") ||
        slice_equal(start, len, "playerhaspotion")) {
        const struct inq_world *w = parser->w;
        char id[64];
        parser->p = take_script_arg_token(skip_dlg_space(end), id, sizeof(id));
        if (!id[0]) {
            parser->valid = false;
            return false;
        }
        if (hasquest || didquest) {
            uint8_t state = get_quest_state(w, id);
            return didquest ? state == 2u : state != 0u;
        }
        if (playerhasnpc)
            return inq_world_npc_in_custody(w, id);
        if (joinedbeing)
            return inq_world_companion_joined(w, id);
        if (isopen || istrapped) {
            bool obj_trapped = false;
            for (size_t i = 0u; i < w->object_count; ++i) {
                if (world_object_name_matches(w->objects[i].name, id)) {
                    if (isopen)
                        return w->objects[i].opened;
                    obj_trapped = w->objects[i].trapped;
                    break;
                }
            }
            char obj_lower[sizeof(id)];
            char scope[sizeof(w->level_name) + sizeof("$trap:") - 1u];
            int n = snprintf(scope, sizeof(scope), isopen ? "$obj:%s" : "$trap:%s", w->level_name);
            if (n < 0 || (size_t)n >= sizeof(scope) ||
                !lower_copy_token(id, obj_lower, sizeof(obj_lower)))
                return false;
            if (isopen)
                return get_script_var(w, scope, obj_lower) != 0;
            if (obj_trapped)
                return true;
            if (has_script_var(w, scope, obj_lower))
                return get_script_var(w, scope, obj_lower) > 0;
            return false;
        }
        return noted ? has_note_entry(w, id) : has_inventory_item(w, id);
    }

    int32_t lhs, rhs;
    if (!dlg_operand(parser->w, &parser->p, &lhs)) {
        parser->valid = false;
        return false;
    }
    static const char *const ops[] = {"==", "!=", "<=", ">=", "<", ">"};
    start = skip_dlg_space(parser->p);
    for (size_t i = 0; i < sizeof(ops) / sizeof(*ops); ++i) {
        len = strlen(ops[i]);
        if (strncmp(start, ops[i], len) != 0)
            continue;
        parser->p = start + len;
        if (!dlg_operand(parser->w, &parser->p, &rhs)) {
            parser->valid = false;
            return false;
        }
        switch (i) {
        case 0: return lhs == rhs;
        case 1: return lhs != rhs;
        case 2: return lhs <= rhs;
        case 3: return lhs >= rhs;
        case 4: return lhs < rhs;
        default: return lhs > rhs;
        }
    }
    return lhs != 0;
}

static bool parse_dlg_unary(struct dlg_cond_parser *parser, unsigned depth)
{
    if (depth >= INQ_DLG_MAX_DEPTH) {
        parser->valid = false;
        return false;
    }
    parser->p = skip_dlg_space(parser->p);
    if (*parser->p == '!') {
        ++parser->p;
        return !parse_dlg_unary(parser, depth + 1u);
    }
    if (*parser->p == '(') {
        ++parser->p;
        bool value = parse_dlg_or(parser, depth + 1u);
        parser->p = skip_dlg_space(parser->p);
        if (*parser->p == ')')
            ++parser->p;
        else
            parser->valid = false;
        return value;
    }
    return parse_dlg_predicate(parser);
}

static bool parse_dlg_and(struct dlg_cond_parser *parser, unsigned depth)
{
    bool value = parse_dlg_unary(parser, depth);
    while (parser->valid && *(parser->p = skip_dlg_space(parser->p)) == '&') {
        ++parser->p;
        bool rhs = parse_dlg_unary(parser, depth);
        value = value && rhs;
    }
    return value;
}

static bool parse_dlg_or(struct dlg_cond_parser *parser, unsigned depth)
{
    bool value = parse_dlg_and(parser, depth);
    while (parser->valid && *(parser->p = skip_dlg_space(parser->p)) == '|') {
        ++parser->p;
        bool rhs = parse_dlg_and(parser, depth);
        value = value || rhs;
    }
    return value;
}

static bool parse_dlg_cond(const struct inq_world *w, const char *cond, bool *value)
{
    *value = true;
    if (!cond || !*skip_dlg_space(cond))
        return true;
    struct dlg_cond_parser parser = {w, cond, true};
    *value = parse_dlg_or(&parser, 0u);
    return parser.valid && !*skip_dlg_space(parser.p);
}

static bool eval_dlg_cond(const struct inq_world *w, const char *cond)
{
    bool value;
    return parse_dlg_cond(w, cond, &value) && value;
}

static int32_t clamp_dlg_value(int64_t value)
{
    if (value > INT32_MAX)
        return INT32_MAX;
    if (value < INT32_MIN)
        return INT32_MIN;
    return (int32_t)value;
}

static bool write_dlg_var(struct inq_world *w, const char *scope, const char *name,
                          int32_t value)
{
    if (!has_script_var(w, scope, name) && !reserve_script_vars(w, 1u))
        return false;
    set_script_var(w, scope, name, value);
    return true;
}

static bool assign_dlg_var(struct inq_world *w, const char *name, const char *expr)
{
    const char *scope = resolve_dlg_scope(w, name);
    char op = *expr++;
    if (op != '=')
        ++expr;
    int32_t lhs;
    if (!dlg_operand(w, &expr, &lhs))
        return false;
    int64_t value = lhs;
    expr = skip_dlg_space(expr);
    while (*expr == '+' || *expr == '-') {
        char sign = *expr++;
        int32_t rhs;
        if (!dlg_operand(w, &expr, &rhs))
            return false;
        value += sign == '+' ? (int64_t)rhs : -(int64_t)rhs;
        expr = skip_dlg_space(expr);
    }
    if (*skip_dlg_space(expr))
        return false;
    if (op != '=') {
        int32_t current = get_script_var(w, scope, name);
        value = op == '+' ? current + value : current - value;
    }
    return write_dlg_var(w, scope, name, clamp_dlg_value(value));
}

static bool update_dlg_quest(struct inq_world *w, const char *id, uint8_t state)
{
    uint8_t old_state = get_quest_state(w, id);
    if (old_state >= state)
        return true;
    if (!set_quest_state(w, id, state))
        return false;
    if (state == 1u && w->str_quest_written[0]) {
        inq_world_push_log(w, w->str_quest_written);
    } else {
        const struct inq_quest_def *quest = w->has_quest_db ? inq_quests_find(&w->quest_db, id) : NULL;
        const char *title = quest && quest->title && quest->title[0] ? quest->title : id;
        char line[INQ_WORLD_LOG_LINE_MAX];
        snprintf(line, sizeof(line), "%s%.*s", state == 2u ? "Completed: " : "Quest: ",
                 (int)sizeof(line) - 12, title);
        inq_world_push_log(w, line);
    }
    inq_world_push_audio_cue(w, state == 2u ? INQ_SFX_QUEST_DONE : INQ_SFX_QUEST_NEW,
                             0u, NULL);
    return true;
}

bool inq_world_fail_quest(struct inq_world *w, const char *id)
{
    if (!w || !id || !id[0] || strlen(id) >= sizeof(w->quests[0].id))
        return false;
    return set_quest_state(w, id, 3u);
}

static bool resolve_script_level(const struct inq_world *w, const char *tok, char out[64])
{
    if (strcmp(tok, "-") == 0) {
        copy_slice(out, 64u, w->level_name, strlen(w->level_name));
        return true;
    }
    return lower_copy_token(tok, out, 64u) && inq_world_valid_level_name(out, 64u);
}

static bool format_level_scope(char out[48], const char *prefix, const char *lvl_lower)
{
    int len = snprintf(out, 48u, "%s%s", prefix, lvl_lower);
    return len >= 0 && (size_t)len < 48u;
}

static void mark_npc_dead_now(struct inq_world *w, struct inq_world_npc *npc)
{
    npc->dead = true;
    npc->hp = 0;
    npc->combat_state = INQ_NPC_DEAD;
    npc->moving = false;
    if (npc->map_index < w->level_map.npc_count)
        (void)inq_world_combat_record_death_delta(w, npc->map_index);
}

static bool npc_matches_script_id(const struct inq_world_npc *npc, const char *id)
{
    return eq_ascii_ci(npc->id, id) ||
           (npc->dialogue[0] != '\0' && eq_ascii_ci(npc->dialogue, id));
}

static bool canonical_script_npc_key(const struct inq_world *w, const char *npc_id,
                                    char out_lower[48])
{
    for (size_t i = 0u; i < w->npc_count; ++i) {
        if (npc_matches_script_id(&w->npcs[i], npc_id))
            return lower_copy_token(w->npcs[i].id, out_lower, 48u);
    }
    return lower_copy_token(npc_id, out_lower, 48u);
}

static bool resolve_npc_alias_key(const struct inq_world *w, const char *prefix,
                                  const char *npc_id, char out_lower[48])
{
    char raw_lower[48], alias_scope[48];
    if (!lower_copy_token(npc_id, raw_lower, sizeof(raw_lower)))
        return false;
    if (format_level_scope(alias_scope, prefix, raw_lower)) {
        for (size_t i = 0u; i < w->script_flag_count; ++i) {
            const struct inq_world_script_var *var = &w->script_flags[i];
            if (strcmp(var->scope, alias_scope) == 0 && var->value != 0 && var->name[0]) {
                copy_slice(out_lower, 48u, var->name, strlen(var->name));
                return true;
            }
        }
    }
    return canonical_script_npc_key(w, npc_id, out_lower);
}

static const char *script_stmt_end(const char *p);

static bool finish_script_args(const char *args, const char **tail)
{
    if (!tail)
        return !*skip_dlg_space(args);
    *tail = script_stmt_end(args);
    return *tail != NULL;
}

static bool clear_other_npc_locations(struct inq_world *w, const char *npc_lower,
                                      const char *keep_level)
{
    bool cleared_current = false;
    for (size_t i = 0u; i < w->script_flag_count; ++i) {
        struct inq_world_script_var *var = &w->script_flags[i];
        if (strcmp(var->name, npc_lower) != 0)
            continue;
        if (strncmp(var->scope, "$nx:", 4u) == 0 || strncmp(var->scope, "$ny:", 4u) == 0) {
            const char *lvl = var->scope + 4;
            if (!keep_level || strcmp(lvl, keep_level) != 0) {
                if (var->value > 0 && strcmp(lvl, w->level_name) == 0)
                    cleared_current = true;
                var->value = 0;
            }
        } else if (strncmp(var->scope, "$nh:", 4u) == 0) {
            const char *lvl = var->scope + 4;
            if (!keep_level || strcmp(lvl, keep_level) != 0) {
                if (var->value != 1 && strcmp(lvl, w->level_name) == 0)
                    cleared_current = true;
                var->value = 1;
            }
        }
    }
    return cleared_current;
}

static bool script_transfer_npc(struct inq_world *w, const char *args, bool kill_npc,
                                bool execute, const char **tail)
{
    char src[64], dst[64], npc_id[48], src_lower[64], dst_lower[64], npc_lower[48];
    int32_t x, y;
    args = take_script_arg_token(args, src, sizeof(src));
    args = take_script_arg_token(skip_dlg_space(args), npc_id, sizeof(npc_id));
    args = take_script_arg_token(skip_dlg_space(args), dst, sizeof(dst));
    if (!src[0] || !npc_id[0] || !dst[0] || !isspace((unsigned char)*args) ||
        !dlg_integer(&args, &x) || !isspace((unsigned char)*args) ||
        !dlg_integer(&args, &y) || !finish_script_args(args, tail) ||
        !resolve_script_level(w, src, src_lower) ||
        !canonical_script_npc_key(w, npc_id, npc_lower) ||
        !lower_copy_token(dst, dst_lower, sizeof(dst_lower)))
        return false;

    bool to_temp = strcmp(dst_lower, "temp") == 0;
    if (!to_temp && !inq_world_valid_level_name(dst_lower, sizeof(dst_lower)))
        return false;
    bool same_level = strcmp(src_lower, dst_lower) == 0;
    bool write_source = !same_level;
    char src_h[48], dst_h[48], dst_x[48], dst_y[48];
    if ((write_source && !format_level_scope(src_h, "$nh:", src_lower)) ||
        (!to_temp && (!format_level_scope(dst_h, "$nh:", dst_lower) ||
                     !format_level_scope(dst_x, "$nx:", dst_lower) ||
                     !format_level_scope(dst_y, "$ny:", dst_lower))))
        return false;

    if (!execute)
        return true;
    size_t extra = 0u;
    if (write_source && !has_script_var(w, src_h, npc_lower))
        ++extra;
    if (!to_temp) {
        extra += !has_script_var(w, dst_h, npc_lower);
        extra += !has_script_var(w, dst_x, npc_lower);
        extra += !has_script_var(w, dst_y, npc_lower);
    }
    if (!reserve_script_vars(w, extra))
        return false;
    if (!to_temp && strcmp(dst_lower, w->level_name) == 0) {
        struct inq_world_npc *npc = NULL;
        for (size_t i = 0u; i < w->npc_count; ++i) {
            if (npc_matches_script_id(&w->npcs[i], npc_id)) {
                npc = &w->npcs[i];
                break;
            }
        }
        if (npc)
            set_script_npc_position(w, npc, x, y);
        else {
            npc = spawn_script_npc(w, npc_id, x, y, false);
            if (!npc)
                return false;
        }
        clear_other_npc_locations(w, npc_lower, dst_lower);
        if (kill_npc)
            mark_npc_dead_now(w, npc);
    } else {
        bool cleared_current = clear_other_npc_locations(w, npc_lower, to_temp ? NULL : dst_lower);
        if (strcmp(src_lower, w->level_name) == 0 || cleared_current) {
            for (size_t i = w->npc_count; i > 0u; --i) {
                struct inq_world_npc *npc = &w->npcs[i - 1u];
                if (npc_matches_script_id(npc, npc_id) || npc_matches_script_id(npc, npc_lower))
                    remove_live_npc_at(w, i - 1u);
            }
        }
    }
    if (write_source)
        set_script_var(w, src_h, npc_lower, 1);
    if (!to_temp) {
        set_script_var(w, dst_x, npc_lower, x < 0 ? 1 : clamp_dlg_value((int64_t)x + 1));
        set_script_var(w, dst_y, npc_lower, y < 0 ? 1 : clamp_dlg_value((int64_t)y + 1));
        set_script_var(w, dst_h, npc_lower, kill_npc ? 2 : 0);
    }
    return true;
}

static bool script_kill_npc(struct inq_world *w, const char *args, bool execute,
                            const char **tail)
{
    char src[64], npc_id[48], src_lower[64], npc_lower[48], scope[48];
    args = take_script_arg_token(args, src, sizeof(src));
    args = take_script_arg_token(skip_dlg_space(args), npc_id, sizeof(npc_id));
    if (!finish_script_args(args, tail) || !resolve_script_level(w, src, src_lower) ||
        !canonical_script_npc_key(w, npc_id, npc_lower) ||
        !format_level_scope(scope, "$nh:", src_lower))
        return false;
    if (!execute)
        return true;
    if (!write_dlg_var(w, scope, npc_lower, 2))
        return false;
    if (strcmp(src_lower, w->level_name) == 0) {
        for (size_t i = 0u; i < w->npc_count; ++i) {
            if (npc_matches_script_id(&w->npcs[i], npc_id))
                mark_npc_dead_now(w, &w->npcs[i]);
        }
    }
    return true;
}

static bool script_add_being(struct inq_world *w, const char *args, bool friendly,
                             bool execute, const char **tail)
{
    char chr_id[sizeof(w->npcs[0].id)];
    int32_t x, y;
    args = take_script_arg_token(args, chr_id, sizeof(chr_id));
    if (!chr_id[0] || !isspace((unsigned char)*args) || !dlg_integer(&args, &x) ||
        !isspace((unsigned char)*args) || !dlg_integer(&args, &y) ||
        !finish_script_args(args, tail))
        return false;
    if (!execute)
        return true;
    if (x < 0 && y < 0) {
        x = clamp_dlg_value((int64_t)w->player_x + 48);
        y = w->player_y;
    }
    char nx_scope[48], ny_scope[48], nh_scope[48], lf_scope[48];
    char npc_lower[sizeof(chr_id)];
    if (!lower_copy_token(chr_id, npc_lower, sizeof(npc_lower)) ||
        !format_level_scope(nx_scope, "$nx:", w->level_name) ||
        !format_level_scope(ny_scope, "$ny:", w->level_name) ||
        !format_level_scope(nh_scope, "$nh:", w->level_name) ||
        (friendly && !format_level_scope(lf_scope, "$lf:", w->level_name)) ||
        !reserve_script_vars(w, 4u))
        return false;
    struct inq_world_npc *npc = spawn_script_npc(w, chr_id, x, y, friendly);
    if (!npc)
        return false;

    /* Location flags store coordinates plus one and use zero for cleared locations. */
    set_script_var(w, nx_scope, npc_lower, npc->x < 0 ? 1 : clamp_dlg_value((int64_t)npc->x + 1));
    set_script_var(w, ny_scope, npc_lower, npc->y < 0 ? 1 : clamp_dlg_value((int64_t)npc->y + 1));
    set_script_var(w, nh_scope, npc_lower, 0);
    if (friendly)
        set_script_var(w, lf_scope, npc_lower, 1);
    return true;
}

static bool write_object_open_var(struct inq_world *w, const char *obj_name, bool opening)
{
    char obj_lower[sizeof(w->script_flags[0].name)];
    char scope[sizeof(w->script_flags[0].scope)];
    return !lower_copy_token(obj_name, obj_lower, sizeof(obj_lower)) ||
           !format_level_scope(scope, "$obj:", w->level_name) ||
           write_dlg_var(w, scope, obj_lower, opening ? 1 : 0);
}

static bool open_named_object(struct inq_world *w, const char *obj_name, bool opening)
{
    if (!write_object_open_var(w, obj_name, opening))
        return false;
    for (size_t i = 0u; i < w->object_count; ++i) {
        struct inq_world_object *obj = &w->objects[i];
        if (!world_object_name_matches(obj->name, obj_name))
            continue;
        bool door = obj->kind == INQ_OBJ_DOOR;
        bool container = obj->kind == INQ_OBJ_CONTAINER;
        if (!door && !container && obj->kind != INQ_OBJ_PORTAL &&
            !(obj->kind == INQ_OBJ_SCRIPT && obj->is_switch))
            continue;
        uint8_t open_bit = container ? INQ_CONT_DELTA_OPEN : INQ_DOOR_DELTA_OPEN;
        uint8_t unlocked_bit = door ? INQ_DOOR_DELTA_UNLOCKED :
                               container ? INQ_CONT_DELTA_UNLOCKED : 0u;
        if (!merge_level_delta_bits(w, container ? 2u : 1u, obj->map_index,
                                    opening ? (open_bit | unlocked_bit) : 0u,
                                    opening ? 0u : open_bit))
            return false;
        obj->opened = opening;
        if (opening && unlocked_bit)
            obj->locked = false;
        inq_world_push_audio_cue(w, opening ? INQ_SFX_DOOR_OPEN : INQ_SFX_DOOR_CLOSE,
                                 0u, NULL);
    }
    return true;
}

static bool script_open_object(struct inq_world *w, const char *args, bool opening,
                               bool execute, const char **tail)
{
    char obj_name[64];
    args = take_script_arg_token(args, obj_name, sizeof(obj_name));
    if (!obj_name[0] || !finish_script_args(args, tail))
        return false;
    return !execute || open_named_object(w, obj_name, opening);
}

static bool open_switch_targets(struct inq_world *w, const char *spec, bool opening)
{
    for (size_t i = 0u; i < w->object_count; ++i) {
        if (world_object_name_matches(w->objects[i].name, spec))
            return open_named_object(w, spec, opening);
    }
    const char *prefix = NULL;
    size_t prefix_len = 0u;
    while (*spec) {
        const char *comma = strchr(spec, ',');
        const char *end = comma ? comma : spec + strlen(spec);
        while (spec < end && (*spec == ' ' || *spec == '\t'))
            ++spec;
        while (end > spec && (end[-1] == ' ' || end[-1] == '\t'))
            --end;
        if (spec < end) {
            size_t len = (size_t)(end - spec);
            const char *space = memchr(spec, ' ', len);
            if (!prefix) {
                prefix = spec;
                for (const char *p = spec; p < end; ++p) {
                    if (*p == ' ')
                        prefix_len = (size_t)(p + 1 - spec);
                }
            }
            size_t prepend = space ? 0u : prefix_len;
            char resolved_name[sizeof(w->objects[0].target_name)];
            if (prepend + len >= sizeof(resolved_name))
                return false;
            memcpy(resolved_name, prefix, prepend);
            copy_slice(resolved_name + prepend, sizeof(resolved_name) - prepend, spec, len);
            if (!open_named_object(w, resolved_name, opening))
                return false;
        }
        if (!comma)
            break;
        spec = comma + 1;
    }
    return true;
}

static bool script_start_im1_vozik(struct inq_world *w, bool execute)
{
    if (!execute)
        return true;
    if (!open_named_object(w, "pruraz voziku", true) ||
        !open_named_object(w, "vozik", true))
        return false;
    inq_world_push_audio_cue(w, INQ_SFX_DOOR_OPEN, 0u, NULL);
    inq_world_push_log(w, "Minecart smashed through the barrier!");
    return true;
}

static bool script_set_group_friend(struct inq_world *w, const char *lvl_or_null, const char *grp)
{
    char grp_lower[48], lvl_lower[64], scope[48] = "$grp_f";
    if (!lower_copy_token(grp, grp_lower, sizeof(grp_lower)) ||
        (lvl_or_null && (!resolve_script_level(w, lvl_or_null, lvl_lower) ||
                         !format_level_scope(scope, "$lf:", lvl_lower))) ||
        !write_dlg_var(w, scope, grp_lower, 1))
        return false;
    if (!lvl_or_null || strcmp(lvl_lower, w->level_name) == 0) {
        for (size_t i = 0u; i < w->npc_count; ++i) {
            if (npc_matches_script_id(&w->npcs[i], grp))
                w->npcs[i].hostile = false;
        }
    }
    return true;
}

static bool script_persuade(struct inq_world *w, int stat_val)
{
    char dlg_key[48] = "";
    (void)active_npc_dlg_key(w, dlg_key);
    uint32_t next_rng = w->dlg.rng_state * UINT32_C(1664525) + UINT32_C(1013904223);
    int32_t roll = (int32_t)((next_rng >> 16) % 20u) + stat_val / 2 +
                   w->reputation / 5;
    int32_t cur = npc_popularity(w);
    int32_t delta = roll >= 12 ? 6 + roll % 10 : (roll >= 8 ? 2 : -2);
    int32_t next = clamp_coord((int64_t)cur + delta, 0, 100);
    if (dlg_key[0] && !write_dlg_var(w, "$pop", dlg_key, next))
        return false;
    w->dlg.rng_state = next_rng;
    inq_world_push_log(w, "Persuasion check");
    return true;
}

static bool script_pers_money(struct inq_world *w, const char *args)
{
    int32_t n;
    if (!dlg_operand(w, &args, &n) || *skip_dlg_space(args) ||
        n < 0 || (int64_t)w->gold < n)
        return false;
    char dlg_key[48];
    if (active_npc_dlg_key(w, dlg_key)) {
        int32_t cur = npc_popularity(w), target = npc_target_pop(w);
        if (!write_dlg_var(w, "$pop", dlg_key, cur < target ? target : cur))
            return false;
    }
    w->gold -= n;
    inq_world_push_audio_cue(w, INQ_SFX_GOLD_GAIN, 0u, NULL);
    return true;
}

static bool script_custody_get(struct inq_world *w, const char *args)
{
    char id[48], id_lower[48], raw_lower[48], scope[48];
    args = take_script_arg_token(args, id, sizeof(id));
    if (*skip_dlg_space(args) || !resolve_npc_alias_key(w, "$ca:", id, id_lower) ||
        !lower_copy_token(id, raw_lower, sizeof(raw_lower)) ||
        !format_level_scope(scope, "$nh:", w->level_name))
        return false;

    char alias_scopes[INQ_WORLD_MAX_NPCS + 1u][48];
    size_t alias_count = 0u;
    if (strcmp(raw_lower, id_lower) != 0) {
        if (!format_level_scope(alias_scopes[alias_count], "$ca:", raw_lower))
            return false;
        ++alias_count;
    }
    for (size_t i = 0u; i < w->npc_count; ++i) {
        const struct inq_world_npc *npc = &w->npcs[i];
        char dlg_lower[48];
        if ((!npc_matches_script_id(npc, id) && !npc_matches_script_id(npc, id_lower)) || !npc->dialogue[0] ||
            !lower_copy_token(npc->dialogue, dlg_lower, sizeof(dlg_lower)) ||
            strcmp(dlg_lower, id_lower) == 0 || strcmp(dlg_lower, raw_lower) == 0)
            continue;
        char alias_scope[48];
        if (!format_level_scope(alias_scope, "$ca:", dlg_lower))
            return false;
        size_t j = 0u;
        while (j < alias_count && strcmp(alias_scopes[j], alias_scope) != 0)
            ++j;
        if (j == alias_count) {
            copy_slice(alias_scopes[alias_count], sizeof(alias_scopes[0]),
                       alias_scope, strlen(alias_scope));
            ++alias_count;
        }
    }
    size_t extra = (size_t)!has_script_var(w, "$custody", id_lower) +
                   (size_t)!has_script_var(w, scope, id_lower);
    for (size_t i = 0u; i < alias_count; ++i)
        extra += !has_script_var(w, alias_scopes[i], id_lower);
    if (!reserve_script_vars(w, extra))
        return false;
    (void)clear_other_npc_locations(w, id_lower, NULL);
    set_script_var(w, "$custody", id_lower, 1);
    set_script_var(w, scope, id_lower, 1);
    for (size_t i = 0u; i < alias_count; ++i)
        set_script_var(w, alias_scopes[i], id_lower, 1);
    for (size_t i = w->npc_count; i > 0u; --i) {
        if (npc_matches_script_id(&w->npcs[i - 1u], id) || npc_matches_script_id(&w->npcs[i - 1u], id_lower))
            remove_live_npc_at(w, i - 1u);
    }
    char line[sizeof("Arrested ") + 40u];
    snprintf(line, sizeof(line), "Arrested %.40s", id);
    inq_world_push_log(w, line);
    return true;
}

static bool script_custody_put(struct inq_world *w, const char *args, bool to_level)
{
    char id[48], id_lower[48], level[64], lvl_lower[64];
    char hidden[48], stored_x[48], stored_y[48];
    int32_t x = clamp_dlg_value((int64_t)w->player_x + 48), y = w->player_y;
    args = take_script_arg_token(args, id, sizeof(id));
    if (!resolve_npc_alias_key(w, "$ca:", id, id_lower))
        return false;
    if (to_level) {
        args = take_script_arg_token(skip_dlg_space(args), level, sizeof(level));
        if (!resolve_script_level(w, level, lvl_lower) || !isspace((unsigned char)*args) ||
            !dlg_integer(&args, &x) || !isspace((unsigned char)*args) ||
            !dlg_integer(&args, &y))
            return false;
    } else {
        copy_slice(lvl_lower, sizeof(lvl_lower), w->level_name, strlen(w->level_name));
    }
    if (*skip_dlg_space(args) || !format_level_scope(hidden, "$nh:", lvl_lower) ||
        !format_level_scope(stored_x, "$nx:", lvl_lower) ||
        !format_level_scope(stored_y, "$ny:", lvl_lower))
        return false;
    size_t extra = (size_t)!has_script_var(w, "$custody", id_lower) +
                   (size_t)!has_script_var(w, hidden, id_lower) +
                   (size_t)!has_script_var(w, stored_x, id_lower) +
                   (size_t)!has_script_var(w, stored_y, id_lower);
    if (!reserve_script_vars(w, extra))
        return false;
    if (!to_level || strcmp(lvl_lower, w->level_name) == 0) {
        size_t i = 0u;
        while (i < w->npc_count && !npc_matches_script_id(&w->npcs[i], id_lower))
            ++i;
        if (i < w->npc_count)
            set_script_npc_position(w, &w->npcs[i], x, y);
        else if (!spawn_script_npc(w, id_lower, x, y, false))
            return false;
    }
    bool cleared_current = clear_other_npc_locations(w, id_lower, lvl_lower);
    if (to_level && strcmp(lvl_lower, w->level_name) != 0 && cleared_current) {
        for (size_t i = w->npc_count; i > 0u; --i) {
            if (npc_matches_script_id(&w->npcs[i - 1u], id_lower))
                remove_live_npc_at(w, i - 1u);
        }
    }
    set_script_var(w, "$custody", id_lower, 0);
    set_script_var(w, stored_x, id_lower, clamp_coord((int64_t)x + 1, 1, INT32_MAX));
    set_script_var(w, stored_y, id_lower, clamp_coord((int64_t)y + 1, 1, INT32_MAX));
    set_script_var(w, hidden, id_lower, 0);
    return true;
}

static int muc_level_chamber(const char *level)
{
    if (strncmp(level, "muc", 3u) == 0 &&
        level[3] >= '1' && level[3] <= '3' && level[4] == '\0')
        return level[3] - '0';
    return 0;
}

static uint8_t decode_legacy_muc_chamber(int32_t legacy)
{
    switch (legacy) {
    case 1: return INQ_MUC_SKRIPEC_MALE;
    case 2: return INQ_MUC_KLADA_MALE;
    case 3: return INQ_MUC_PANNA_MALE;
    case 4: return INQ_MUC_STUL_MALE;
    default: return INQ_MUC_NONE;
    }
}

static bool parse_muc_target_level(const char *tok, char out[64])
{
    out[0] = '\0';
    if (!tok || !tok[0])
        return false;
    if (tok[0] >= '1' && tok[0] <= '3' && tok[1] == '\0') {
        memcpy(out, "muc1", sizeof("muc1"));
        out[3] = tok[0];
        return true;
    }
    if (!inq_world_valid_level_name(tok, 48u))
        return false;
    copy_slice(out, 64u, tok, strlen(tok));
    lower_string(out);
    return true;
}

static uint8_t parse_muc_device_code(const char *tok)
{
    char dev[64];
    if (!lower_copy_token(tok, dev, sizeof(dev)))
        return INQ_MUC_NONE;
    if (strcmp(dev, "nic") == 0 || strcmp(dev, "hranice_nic") == 0)
        return INQ_MUC_NONE;
    if (strcmp(dev, "klada_zena") == 0)
        return INQ_MUC_KLADA_FEMALE;
    if (strncmp(dev, "klada", 5u) == 0)
        return INQ_MUC_KLADA_MALE;
    if (strcmp(dev, "stul_zena") == 0)
        return INQ_MUC_STUL_FEMALE;
    if (strncmp(dev, "stul", 4u) == 0)
        return INQ_MUC_STUL_MALE;
    if (strcmp(dev, "skripec_zena") == 0)
        return INQ_MUC_SKRIPEC_FEMALE;
    if (strncmp(dev, "skripec", 7u) == 0)
        return INQ_MUC_SKRIPEC_MALE;
    if (strcmp(dev, "panna_zena") == 0 || strcmp(dev, "zeleznapanna_zena") == 0)
        return INQ_MUC_PANNA_FEMALE;
    if (strncmp(dev, "panna", 5u) == 0 || strncmp(dev, "zeleznapanna", 12u) == 0)
        return INQ_MUC_PANNA_MALE;
    if (strcmp(dev, "hranice_zena") == 0)
        return INQ_MUC_PYRE_FEMALE;
    if (strncmp(dev, "hranice", 7u) == 0)
        return INQ_MUC_PYRE_MALE;
    return INQ_MUC_NONE;
}

static bool apply_muc_level_device(struct inq_world *w, const char *level_lower,
                                   uint8_t code)
{
    if (!reserve_script_vars(w, 1u) || !write_dlg_var(w, "$muc", level_lower, code))
        return false;
    if (strcmp(level_lower, w->level_name) == 0) {
        w->muc_anim_ticks = 0u;
        w->muc_anim_kind = 0u;
        w->muc_anim_device = code;
    }
    return true;
}

uint8_t inq_world_muc_level_device(const struct inq_world *w, const char *level_name)
{
    char lvl[64];
    if (!w || !inq_world_valid_level_name(level_name, sizeof(w->script_flags[0].name)) ||
        !lower_copy_token(level_name, lvl, sizeof(lvl)))
        return INQ_MUC_NONE;
    if (has_script_var(w, "$muc", lvl))
        return (uint8_t)clamp_coord(get_script_var(w, "$muc", lvl), 0, INQ_MUC_PYRE_FEMALE);
    int chamber = muc_level_chamber(lvl);
    if (chamber != 0) {
        char cname[16];
        snprintf(cname, sizeof(cname), "chamber_%d", chamber);
        return decode_legacy_muc_chamber(get_script_var(w, "$muc", cname));
    }
    return INQ_MUC_NONE;
}

bool inq_world_object_is_active(const struct inq_world *w, const struct inq_world_object *obj)
{
    if (!w || !obj)
        return false;
    if (obj->kind == INQ_OBJ_DIALOGUE && obj->muc_device != 0u)
        return obj->muc_device == inq_world_muc_level_device(w, w->level_name);
    /* Dialogue objects with muc_device == 0 gate availability through their .dlg conditions. */
    return true;
}

static void cancel_muc_level_timer(struct inq_world *w, const char *level)
{
    if (w->muc_timer_ticks > 0u && strcmp(w->muc_timer_level, level) == 0) {
        w->muc_timer_ticks = 0u;
        w->muc_timer_level[0] = '\0';
        w->muc_timer_device = 0u;
    }
}

static bool script_muc_init(struct inq_world *w, const char *args)
{
    char target[64], device[64], level[64];
    args = take_script_arg_token(args, target, sizeof(target));
    args = take_script_arg_token(skip_dlg_space(args), device, sizeof(device));
    if (*skip_dlg_space(args) || !parse_muc_target_level(target, level) ||
        !device[0])
        return false;
    uint8_t code = parse_muc_device_code(device);
    if (!apply_muc_level_device(w, level, code))
        return false;
    cancel_muc_level_timer(w, level);
    return true;
}

static bool script_muc_inittimer(struct inq_world *w, const char *args)
{
    int32_t sec;
    char target[64], device[64], level[64];
    if (!dlg_integer(&args, &sec) || sec < 0 || !isspace((unsigned char)*args))
        return false;
    args = take_script_arg_token(skip_dlg_space(args), target, sizeof(target));
    args = take_script_arg_token(skip_dlg_space(args), device, sizeof(device));
    if (*skip_dlg_space(args) || !parse_muc_target_level(target, level) ||
        !device[0])
        return false;
    uint8_t code = parse_muc_device_code(device);
    if (!reserve_script_vars(w, 2u) || !write_dlg_var(w, "$muc", "exec_timer", sec))
        return false;
    if (sec == 0) {
        if (!apply_muc_level_device(w, level, code))
            return false;
        cancel_muc_level_timer(w, level);
    } else {
        copy_slice(w->muc_timer_level, sizeof(w->muc_timer_level), level, strlen(level));
        w->muc_timer_device = code;
        w->muc_timer_ticks = (uint32_t)(sec > 3600 ? 3600 : sec) * 30u;
    }
    return true;
}

static bool transfer_for_movie(struct inq_world *w, const char *level,
                               int32_t x, int32_t y, uint32_t vw, uint32_t vh)
{
    if (w->has_level_gfx || strcmp(w->level_name, level) != 0)
        return inq_world_change_level(w, level, true, x, y, vw, vh);
    w->player_x = x;
    w->player_y = y;
    w->player_x_q16 = (int64_t)x * WORLD_Q16;
    w->player_y_q16 = (int64_t)y * WORLD_Q16;
    inq_world_reset_presentation_motion(w);
    return true;
}

static bool script_movie(struct inq_world *w, const char *args, bool transfer,
                         uint32_t vw, uint32_t vh)
{
    char movie[sizeof(w->pending_movie)], level[64], lvl_lower[64] = "";
    int32_t sec = 0, x = 0, y = 0;
    const char *movie_end = take_script_arg_token(args, movie, sizeof(movie));
    if (!movie[0] || strchr(movie, '/') || strstr(movie, "..") ||
        strlen(movie) >= sizeof(w->script_flags[0].name) ||
        memchr(args, '\\', (size_t)(movie_end - args)))
        return false;
    args = movie_end;
    if (transfer) {
        if (!isspace((unsigned char)*args) || !dlg_integer(&args, &sec) || sec < 0 ||
            !isspace((unsigned char)*args))
            return false;
        args = take_script_arg_token(skip_dlg_space(args), level, sizeof(level));
        if (!resolve_script_level(w, level, lvl_lower) || !isspace((unsigned char)*args) ||
            !dlg_integer(&args, &x) || !isspace((unsigned char)*args) ||
            !dlg_integer(&args, &y) ||
            strlen(lvl_lower) >= sizeof(w->script_flags[0].name) ||
            (w->has_level_gfx && !level_gfx_exists(w->vfs, lvl_lower)))
            return false;
    }
    if (*skip_dlg_space(args))
        return false;
    if (transfer && sec > 0) {
        copy_slice(w->pending_movie, sizeof(w->pending_movie), movie, strlen(movie));
        w->pending_movie_timer_sec = (uint32_t)sec;
        w->pending_movie_delay_ticks = (uint32_t)(sec > 3600 ? 3600 : sec) * 30u;
        w->pending_movie_has_transfer = true;
        w->pending_movie_quit_after = false;
        copy_slice(w->pending_movie_level, sizeof(w->pending_movie_level), lvl_lower,
                   strlen(lvl_lower));
        w->pending_movie_x = x;
        w->pending_movie_y = y;
        if (w->pending_ui_action == INQ_WORLD_UI_PLAY_MOVIE)
            w->pending_ui_action = INQ_WORLD_UI_NONE;
        return true;
    }
    if (transfer && !transfer_for_movie(w, lvl_lower, x, y, vw, vh))
        return false;
    copy_slice(w->pending_movie, sizeof(w->pending_movie), movie, strlen(movie));
    w->pending_movie_timer_sec = 0u;
    w->pending_movie_delay_ticks = 0u;
    w->pending_movie_has_transfer = false;
    w->pending_movie_quit_after = false;
    w->pending_movie_level[0] = '\0';
    w->pending_movie_x = w->pending_movie_y = 0;
    w->pending_ui_action = INQ_WORLD_UI_PLAY_MOVIE;
    return true;
}

static bool script_add_note(struct inq_world *w, const char *id)
{
    if (!has_note_entry(w, id)) {
        if (!add_note_entry(w, id))
            return false;
        inq_world_push_log(w, "Journal note added");
    }
    return true;
}

static bool give_script_item(struct inq_world *w, const char *id)
{
    if (!w || !id || !id[0]) return false;
    const struct inq_item_def *def = inq_itm_find(&w->itm_db, id);
    const char *vis = (def && def->vis_name[0]) ? def->vis_name : NULL;
    return inq_world_add_inventory(w, id, vis, 1u);
}

static bool run_dlg_action(struct inq_world *w, const char *statement, uint32_t vw, uint32_t vh,
                           bool *out_end, bool *out_stop, size_t *out_back)
{
    const char *start = skip_dlg_space(statement);
    char verb[sizeof(w->script_flags[0].name)] = "";
    const char *args = take_script_ident(start, verb, sizeof(verb));
    if (!verb[0])
        return !*start || *start == ')';
    size_t len = strlen(verb);
    bool separated = isspace((unsigned char)*args) || !*args;
    args = skip_dlg_space(args);
    if (*args == '=' || ((*args == '+' || *args == '-') && args[1] == '='))
        return assign_dlg_var(w, verb, args);
    if (!separated && !(slice_equal(verb, len, "trade") && *args == ','))
        return false;

    int32_t n;
    if (slice_equal(verb, len, "eod") || slice_equal(verb, len, "playerattack")) {
        if (*args)
            return false;
        *out_end = true;
        if (slice_equal(verb, len, "eod"))
            *out_stop = true;
    } else if (slice_equal(verb, len, "befriend")) {
        if (*args)
            return false;
        if (w->active_npc_index >= 0 && (size_t)w->active_npc_index < w->npc_count)
            w->npcs[w->active_npc_index].hostile = false;
    } else if (slice_equal(verb, len, "grpfriend") || slice_equal(verb, len, "grplvlfriend")) {
        char level[64], group[48];
        const char *level_arg = NULL;
        if (slice_equal(verb, len, "grplvlfriend")) {
            args = take_script_arg_token(args, level, sizeof(level));
            level_arg = level;
        }
        args = take_script_arg_token(skip_dlg_space(args), group, sizeof(group));
        return !*skip_dlg_space(args) && script_set_group_friend(w, level_arg, group);
    } else if (slice_equal(verb, len, "transfer") || slice_equal(verb, len, "transferkill")) {
        return script_transfer_npc(w, args, slice_equal(verb, len, "transferkill"), true, NULL);
    } else if (slice_equal(verb, len, "kill")) {
        return script_kill_npc(w, args, true, NULL);
    } else if (slice_equal(verb, len, "addbeing") || slice_equal(verb, len, "addbeing_afriend") ||
               slice_equal(verb, len, "addbeing_pfriend")) {
        return script_add_being(w, args, !slice_equal(verb, len, "addbeing"), true, NULL);
    } else if (slice_equal(verb, len, "open") || slice_equal(verb, len, "close")) {
        return script_open_object(w, args, slice_equal(verb, len, "open"), true, NULL);
    } else if (slice_equal(verb, len, "start_im1_vozik")) {
        return !*args && script_start_im1_vozik(w, true);
    } else if (slice_equal(verb, len, "pers_threat")) {
        return !*args && script_persuade(w, w->str);
    } else if (slice_equal(verb, len, "pers_fair")) {
        return !*args && script_persuade(w, w->intel);
    } else if (slice_equal(verb, len, "pers_flatter")) {
        return !*args && script_persuade(w, w->cha);
    } else if (slice_equal(verb, len, "pers_money")) {
        return script_pers_money(w, args);
    } else if (slice_equal(verb, len, "player_getnpc")) {
        return script_custody_get(w, args);
    } else if (slice_equal(verb, len, "player_putnpc") ||
               slice_equal(verb, len, "player_putnpcto")) {
        return script_custody_put(w, args, slice_equal(verb, len, "player_putnpcto"));
    } else if (slice_equal(verb, len, "muc_init")) {
        return script_muc_init(w, args);
    } else if (slice_equal(verb, len, "muc_inittimer")) {
        return script_muc_inittimer(w, args);
    } else if (slice_equal(verb, len, "muc_torture") || slice_equal(verb, len, "muc_execute")) {
        if (*args)
            return false;
        bool torture = slice_equal(verb, len, "muc_torture");
        uint8_t dev = inq_world_muc_level_device(w, w->level_name);
        const char *counter = torture ? "tortures" : "executions";
        int64_t next = (int64_t)get_script_var(w, "$muc", counter) + 1;
        if (!write_dlg_var(w, "$muc", counter, clamp_dlg_value(next)))
            return false;
        if (torture) {
            if (dev >= INQ_MUC_KLADA_MALE && dev <= INQ_MUC_PANNA_FEMALE) {
                char snd[16];
                snprintf(snd, sizeof(snd), "muc_%u", (unsigned)dev);
                inq_world_push_audio_cue(w, INQ_SFX_SCRIPT_SOUND, 0u, snd);
            } else {
                inq_world_push_audio_cue(w, INQ_SFX_MELEE_HIT, 0u, NULL);
            }
            w->muc_anim_kind = 1u;
            w->muc_anim_device = dev;
            w->muc_anim_ticks = 90u;
            inq_world_push_log(w, "Torture applied");
        } else {
            if (dev != INQ_MUC_PYRE_MALE && dev != INQ_MUC_PYRE_FEMALE)
                dev = INQ_MUC_PYRE_MALE;
            inq_world_push_audio_cue(w, INQ_SFX_SCRIPT_SOUND, 0u,
                                     dev == INQ_MUC_PYRE_FEMALE ? "poprava_zena" : "poprava_muz");
            w->muc_anim_kind = 2u;
            w->muc_anim_device = dev;
            w->muc_anim_ticks = 450u;
            inq_world_push_log(w, "Sentence executed");
        }
    } else if (slice_equal(verb, len, "join")) {
        if (*args)
            return false;
        if (w->active_npc_index >= 0 && (size_t)w->active_npc_index < w->npc_count &&
            !inq_world_party_join_npc(w, (size_t)w->active_npc_index))
            return false;
    } else if (slice_equal(verb, len, "unjoin")) {
        char id[48];
        args = take_script_arg_token(args, id, sizeof(id));
        if (*skip_dlg_space(args) || !inq_world_party_unjoin_npc(w, id))
            return false;
    } else if (slice_equal(verb, len, "trade")) {
        bool stop = *args == ',' && strcmp(skip_dlg_space(args + 1), "eod") == 0;
        if (*args && !stop)
            return false;
        w->trade_npc_index = w->active_npc_index;
        w->trade_mode = 0u;
        w->pending_ui_action = INQ_WORLD_UI_TRADE;
        *out_end = true;
        if (stop)
            *out_stop = true;
    } else if (slice_equal(verb, len, "addskillpts")) {
        if (!dlg_integer(&args, &n) || *skip_dlg_space(args))
            return false;
        int64_t next = (int64_t)get_script_var(w, "$player", "skill_points") + n;
        return write_dlg_var(w, "$player", "skill_points", clamp_coord(next, 0, INT32_MAX));
    } else if (slice_equal(verb, len, "addattribpts")) {
        if (!dlg_integer(&args, &n) || *skip_dlg_space(args))
            return false;
        w->stat_points = clamp_coord((int64_t)w->stat_points + n, 0, INT32_MAX);
    } else if (slice_equal(verb, len, "giverandomitem")) {
        if (!dlg_integer(&args, &n) || *skip_dlg_space(args))
            return false;
        const uint32_t next_rng =
            w->dlg.rng_state * UINT32_C(1664525) + UINT32_C(1013904223);
        if (w->has_itm_db && w->itm_db.count > 0u) {
            size_t idx = (size_t)((next_rng >> 16) % w->itm_db.count);
            if (!add_loot_inventory(w, w->itm_db.items[idx].name,
                                    w->itm_db.items[idx].vis_name, 1u, NULL))
                return false;
            w->dlg.rng_state = next_rng;
            inq_world_push_log(w, "Received item");
        } else {
            w->dlg.rng_state = next_rng;
        }
    } else if (slice_equal(verb, len, "giveallitems")) {
        if (*args)
            return false;
        if (w->active_npc_index >= 0 && (size_t)w->active_npc_index < w->npc_count) {
            const struct inq_world_npc *npc = &w->npcs[w->active_npc_index];
            int32_t gold = npc->max_money > 0 ? npc->max_money :
                           (npc->min_money > 0 ? npc->min_money : 25);
            w->gold = clamp_dlg_value((int64_t)w->gold + gold);
            for (size_t i = 0u; i < npc->shop_item_count; ++i) {
                const char *id = npc->shop_items[i];
                if (id[0] && trade_stock_fits(w, trade_inventory_slot(w, id), false))
                    (void)give_script_item(w, id);
            }
        }
    } else if (slice_equal(verb, len, "playmovie") ||
               slice_equal(verb, len, "transferplayertimervideo")) {
        bool transfer = slice_equal(verb, len, "transferplayertimervideo");
        if (!script_movie(w, args, transfer, vw, vh))
            return false;
        *out_end = true;
    } else if (slice_equal(verb, len, "quitgame")) {
        if (*args)
            return false;
        w->request_credits = true;
        if (w->pending_movie_delay_ticks > 0u && w->pending_movie[0] != '\0')
            w->pending_movie_quit_after = true;
        else
            w->pending_ui_action = INQ_WORLD_UI_QUIT_GAME;
        *out_end = true;
    } else if (slice_equal(verb, len, "attack") || slice_equal(verb, len, "grpattack")) {
        bool group_attack = slice_equal(verb, len, "grpattack");
        if (*args) {
            char group[48];
            const char *tail = take_script_arg_token(args, group, sizeof(group));
            if (!group_attack || !group[0] || *skip_dlg_space(tail))
                return false;
            for (size_t i = 0u; i < w->npc_count; ++i) {
                if (!w->npcs[i].dead && npc_matches_script_id(&w->npcs[i], group))
                    w->npcs[i].hostile = true;
            }
        }
        if (w->active_npc_index >= 0)
            inq_world_combat_set_hostile(w, (size_t)w->active_npc_index, group_attack);
        *out_end = true;
    } else if (slice_equal(verb, len, "back")) {
        if (!*args)
            *out_back = 1u;
        else if (dlg_integer(&args, &n) && !*skip_dlg_space(args) && n > 0)
            *out_back = (size_t)n;
        else
            return false;
    } else if (slice_equal(verb, len, "playsound")) {
        char snd[sizeof(w->audio_cues[0].name)] = "";
        const char *tail = take_script_arg_token(args, snd, sizeof(snd));
        if (!snd[0] || *skip_dlg_space(tail))
            return false;
        inq_world_push_audio_cue(w, INQ_SFX_SCRIPT_SOUND, 0u, snd);
    } else if (slice_equal(verb, len, "transferplayer")) {
        const char *end = args;
        while (*end && !isspace((unsigned char)*end))
            ++end;
        char level[sizeof(w->level_name)];
        size_t level_len = (size_t)(end - args);
        int32_t x, y;
        const char *coords = end;
        if (!level_len || level_len >= sizeof(level) || !dlg_integer(&coords, &x) ||
            !isspace((unsigned char)*coords) || !dlg_integer(&coords, &y) ||
            *skip_dlg_space(coords))
            return false;
        copy_slice(level, sizeof(level), args, level_len);
        lower_string(level);
        return inq_world_change_level(w, level, true, x, y, vw, vh);
    } else if (slice_equal(verb, len, "random")) {
        char var[sizeof(w->script_flags[0].name)] = "random";
        uint32_t rng = w->dlg.rng_state * UINT32_C(1664525) + UINT32_C(1013904223);
        int32_t value;
        if (dlg_integer(&args, &n)) {
            value = n > 0 ? (int32_t)(rng % (uint32_t)n) : 0;
        } else {
            int32_t min, max;
            args = take_script_ident(args, var, sizeof(var));
            if (!var[0] || !isspace((unsigned char)*args) || !dlg_integer(&args, &min) ||
                !isspace((unsigned char)*args) || !dlg_integer(&args, &max) || max < min)
                return false;
            uint64_t span = (uint64_t)((int64_t)max - (int64_t)min) + 1u;
            value = (int32_t)((int64_t)min + (int64_t)(rng % span));
        }
        const char *scope = (slice_equal(var, strlen(var), "random") &&
                             w->dlg.active && !w->running_npc_actions) ?
            w->dlg.dlg_id : resolve_dlg_scope(w, var);
        if (*skip_dlg_space(args) || !write_dlg_var(w, scope, var, value))
            return false;
        w->dlg.rng_state = rng;
    } else if (slice_equal(verb, len, "givemoney") ||
               slice_equal(verb, len, "getmoney") || slice_equal(verb, len, "addexp") ||
               slice_equal(verb, len, "addrep")) {
        if (!dlg_operand(w, &args, &n) || *skip_dlg_space(args))
            return false;
        if (slice_equal(verb, len, "givemoney")) {
            if (n > 0)
                w->gold = clamp_dlg_value((int64_t)w->gold + n);
        } else if (slice_equal(verb, len, "getmoney")) {
            if (n < 0 || (int64_t)w->gold < n)
                return false;
            w->gold -= n;
        } else if (slice_equal(verb, len, "addexp")) {
            inq_world_combat_gain_exp(w, n);
        } else {
            w->reputation = clamp_dlg_value((int64_t)w->reputation + n);
        }
    } else if (slice_equal(verb, len, "failquest")) {
        if (!*args || strlen(args) >= sizeof(w->quests[0].id))
            return false;
        return inq_world_fail_quest(w, args);
    } else if (slice_equal(verb, len, "setquest") || slice_equal(verb, len, "donequest") ||
               slice_equal(verb, len, "unsetquest")) {
        if (!*args || strlen(args) >= sizeof(w->quests[0].id))
            return false;
        if (slice_equal(verb, len, "unsetquest")) {
            unset_quest(w, args);
        } else {
            return update_dlg_quest(w, args, slice_equal(verb, len, "donequest") ? 2u : 1u);
        }
    } else if (slice_equal(verb, len, "note")) {
        if (!*args || strlen(args) >= sizeof(w->notes[0].id))
            return false;
        return script_add_note(w, args);
    } else if (slice_equal(verb, len, "givenewitem") ||
               slice_equal(verb, len, "givenewpotion") ||
               slice_equal(verb, len, "givepotion") || slice_equal(verb, len, "giveitem")) {
        if (!*args || strlen(args) >= sizeof(w->inventory[0].item_id))
            return false;
        if (!give_script_item(w, args))
            return false;
    } else if (slice_equal(verb, len, "getitem") || slice_equal(verb, len, "destroyitem") ||
               slice_equal(verb, len, "getpotion") || slice_equal(verb, len, "destroyplayeritem")) {
        if (!*args || strlen(args) >= sizeof(w->inventory[0].item_id))
            return false;
        return consume_inventory_item(w, args);
    } else if (slice_equal(verb, len, "destroyallplayeritems")) {
        if (*args)
            return false;
        for (size_t i = 0u; i < w->inventory_count; ++i)
            inq_world_clear_inv_item_meta(w, w->inventory[i].item_id);
        w->inventory_count = 0u;
    } else if (slice_equal(verb, len, "givemoney500")) {
        if (*args)
            return false;
        w->gold = clamp_dlg_value((int64_t)w->gold + 500);
    } else if (slice_equal(verb, len, "heal")) {
        if (!*args) {
            w->hp = w->max_hp;
            w->stamina = w->max_stamina;
            w->mana = w->max_mana;
        } else {
            if (!dlg_operand(w, &args, &n) || *skip_dlg_space(args) || n < 0)
                return false;
            w->hp = clamp_coord((int64_t)w->hp + n, INT32_MIN, w->max_hp);
            w->stamina = clamp_coord((int64_t)w->stamina + n, INT32_MIN, w->max_stamina);
            w->mana = clamp_coord((int64_t)w->mana + n, INT32_MIN, w->max_mana);
        }
    } else {
        return false;
    }
    return true;
}

static const char *skip_script_statement(const char *p);

static void blank_dlg_comments(char *p)
{
    while (*p) {
        const char *end = skip_script_comment(p);
        if (end != p) {
            memset(p, ' ', (size_t)(end - p));
            p = (char *)end;
        } else if (*p == '"' || *p == '\'') {
            char quote = *p++;
            while (*p && *p != quote) {
                if (*p == '\\' && p[1])
                    ++p;
                ++p;
            }
            if (*p)
                ++p;
        } else {
            ++p;
        }
    }
}

static bool run_dlg_block(struct inq_world *w, const char **cursor, bool active, unsigned depth,
                          uint32_t vw, uint32_t vh, bool *out_end, bool *out_stop,
                          size_t *out_back, bool *out_ran_action)
{
    const char *p = *cursor;
    bool had_dialogue = w->dlg.active;
    uint32_t level_gen = w->level_gen;
    while (*(p = skip_script_space(p, true)) && *p != ')') {
        const char *arg = take_script_word(p, "if");
        if (arg != p) {
            const char *open = skip_script_space(arg, false);
            if (*open != '(' || depth >= 64u)
                return false;
            const char *cond = open + 1;
            char *end = (char *)skip_script_statement(cond);
            while (*end == '\r' || *end == '\n')
                end = (char *)skip_script_statement(end + 1);
            if (*end != ')')
                return false;
            bool cond_true = false;
            if (active) {
                *end = '\0';
                blank_dlg_comments((char *)cond);
                bool valid = parse_dlg_cond(w, cond, &cond_true);
                *end = ')';
                if (!valid)
                    return false;
            }

            p = skip_script_space(end + 1, false);
            p = skip_script_space(take_script_word(p, "then"), false);
            if (*p != '(')
                return false;
            ++p;
            if (!run_dlg_block(w, &p, active && cond_true, depth + 1u, vw, vh,
                               out_end, out_stop, out_back, out_ran_action))
                return false;
            if (active && ((had_dialogue && !w->dlg.active) || w->level_gen != level_gen))
                return true;
            if (active && *out_stop)
                break;
            if (*p++ != ')')
                return false;

            p = skip_script_space(p, true);
            arg = take_script_word(p, "else");
            if (arg != p) {
                p = skip_script_space(arg, false);
                if (*p != '(')
                    return false;
                ++p;
                if (!run_dlg_block(w, &p, active && !cond_true, depth + 1u, vw, vh,
                                   out_end, out_stop, out_back, out_ran_action))
                    return false;
                if (active && ((had_dialogue && !w->dlg.active) || w->level_gen != level_gen))
                    return true;
                if (active && *out_stop)
                    break;
                if (*p++ != ')')
                    return false;
            }
        } else {
            const char *statement = p;
            p = skip_script_statement(p);
            if (active) {
                char *end = (char *)p;
                char delimiter = *end;
                *end = '\0';
                blank_dlg_comments((char *)statement);
                while (end > statement && isspace((unsigned char)end[-1]))
                    *--end = '\0';
                bool ok = run_dlg_action(w, statement, vw, vh, out_end, out_stop, out_back);
                *(char *)p = delimiter;
                if (!ok)
                    return false;
                if (out_ran_action)
                    *out_ran_action = true;
                /* A successful transfer has already closed and freed the dialogue. */
                if ((had_dialogue && !w->dlg.active) || w->level_gen != level_gen)
                    return true;
            }
        }
        if (active && *out_stop)
            break;
    }
    *cursor = p;
    return true;
}

static bool run_dlg_actions(struct inq_world *w, const char *action, uint32_t vw, uint32_t vh,
                            bool *out_end, size_t *out_back, bool *out_ran_action)
{
    const char *p = action;
    bool stop = false;
    bool had_dialogue = w->dlg.active;
    uint32_t level_gen = w->level_gen;
    return run_dlg_block(w, &p, true, 0u, vw, vh, out_end, &stop, out_back, out_ran_action) &&
           (stop || (had_dialogue && !w->dlg.active) || w->level_gen != level_gen || !*p);
}

static char *clone_dlg_str(const char *s)
{
    size_t len = strlen(s);
    char *copy = malloc(len + 1u);
    if (copy)
        memcpy(copy, s, len + 1u);
    return copy;
}

static bool validate_dlg_actions(struct inq_world *w, const char *action)
{
    if (!action || !*action)
        return true;
    char *copy = clone_dlg_str(action);
    if (!copy)
        return false;
    const char *p = copy;
    bool end = false, stop = false;
    size_t back = 0u;
    bool ok = run_dlg_block(w, &p, false, 0u, 0u, 0u, &end, &stop, &back, NULL) &&
              !*skip_script_space(p, true);
    free(copy);
    return ok;
}

static bool exec_dlg_actions_tracked(struct inq_world *w, const char *action,
                                     uint32_t vw, uint32_t vh, bool *out_end,
                                     size_t *out_back, bool *out_ran_action)
{
    *out_end = false;
    *out_back = 0u;
    if (out_ran_action)
        *out_ran_action = false;
    if (!action || !*action)
        return true;

    char *copy = clone_dlg_str(action);
    if (!copy)
        return false;
    bool ok = run_dlg_actions(w, copy, vw, vh, out_end, out_back, out_ran_action);
    free(copy);
    return ok;
}

static bool exec_dlg_actions(struct inq_world *w, const char *action,
                             uint32_t vw, uint32_t vh, bool *out_end, size_t *out_back)
{
    return exec_dlg_actions_tracked(w, action, vw, vh, out_end, out_back, NULL);
}

static void clear_dlg_history(struct inq_world_dialogue *d)
{
    for (size_t i = 0u; i < d->history_count; ++i) {
        free(d->history[i].text);
        d->history[i] = (struct inq_world_dlg_line){0};
    }
    d->history_count = 0u;
}

static void clear_dlg_choices(struct inq_world_dialogue *d)
{
    for (size_t i = 0u; i < d->choice_count; ++i) {
        free(d->choices[i].text);
        d->choices[i] = (struct inq_world_dlg_choice){0};
    }
    d->choice_count = 0u;
}

void inq_world_dialogue_close(struct inq_world *w)
{
    if (!w)
        return;
    inq_dlg_free(&w->dlg.tree);
    inq_dlt_free(&w->dlg.strings);
    clear_dlg_history(&w->dlg);
    clear_dlg_choices(&w->dlg);
    free(w->dlg.choices);
    memset(&w->dlg, 0, sizeof(w->dlg));
    if (w->pending_ui_action == INQ_WORLD_UI_DIALOGUE)
        w->pending_ui_action = INQ_WORLD_UI_NONE;
}

uint64_t inq_world_dialogue_hash(const struct inq_world *w)
{
    struct inq_hash64 h;
    inq_hash64_init(&h);
    if (w) {
        const struct inq_world_dialogue *d = &w->dlg;
        inq_hash64_u32_le(&h, d->active ? 1u : 0u);
        inq_hash64_bytes(&h, d->dlg_id, strlen(d->dlg_id) + 1u);
        inq_hash64_bytes(&h, d->npc_name, strlen(d->npc_name) + 1u);
        inq_hash64_u32_le(&h, d->rng_state);
        inq_hash64_u64_le(&h, (uint64_t)d->stack_depth);
        for (size_t i = 0u; i < d->stack_depth; ++i)
            inq_hash64_u32_le(&h, d->stack[i]);
        inq_hash64_u64_le(&h, (uint64_t)d->history_count);
        for (size_t i = 0u; i < d->history_count; ++i) {
            const struct inq_world_dlg_line *line = &d->history[i];
            inq_hash64_u32_le(&h, line->is_player ? 1u : 0u);
            const char *text = line->text ? line->text : "";
            inq_hash64_bytes(&h, text, strlen(text) + 1u);
        }
        inq_hash64_u64_le(&h, (uint64_t)d->choice_count);
        for (size_t i = 0u; i < d->choice_count; ++i) {
            const struct inq_world_dlg_choice *choice = &d->choices[i];
            inq_hash64_u32_le(&h, choice->node_idx);
            inq_hash64_u32_le(&h, choice->synthetic_close ? 1u : 0u);
            const char *text = choice->text ? choice->text : "";
            inq_hash64_bytes(&h, text, strlen(text) + 1u);
        }
        inq_hash64_u32_le(&h, (uint32_t)d->selected_choice);
        inq_hash64_u32_le(&h, (uint32_t)d->scroll_offset);
    }
    return inq_hash64_finish(&h);
}

static bool push_dlg_line(struct inq_world_dialogue *d, bool is_player, const char *text)
{
    if (!text || !text[0])
        return true;
    char *copy = clone_dlg_str(text);
    if (!copy)
        return false;
    if (d->history_count == INQ_WORLD_DLG_HISTORY_MAX) {
        free(d->history[0].text);
        memmove(d->history, d->history + 1,
                (INQ_WORLD_DLG_HISTORY_MAX - 1u) * sizeof(d->history[0]));
        --d->history_count;
    }
    struct inq_world_dlg_line *line = &d->history[d->history_count++];
    line->is_player = is_player;
    line->text = copy;
    return true;
}

static const char *lookup_dlg_text(const struct inq_world_dialogue *d, const char *id)
{
    return id[0] ? inq_dlt_lookup(&d->strings, id) : NULL;
}

static const unsigned inc_max_depth = 16u;

static bool visit_dlg_def_depth(const struct inq_dlg *tree, int32_t def,
                                unsigned depth, uint8_t *best_depth)
{
    if (def < 0 || (size_t)def >= tree->node_count || (size_t)def >= INQ_DLG_MAX_NODES ||
        depth >= best_depth[def])
        return false;
    best_depth[def] = (uint8_t)depth;
    return true;
}

static bool push_dlg_choice(struct inq_world_dialogue *d, uint32_t node_idx,
                            bool synthetic_close, const char *text)
{
    char *copy = clone_dlg_str(text ? text : "");
    if (!copy)
        return false;
    if (d->choice_count == d->choice_cap) {
        if (d->choice_cap > SIZE_MAX / 2u)
            goto fail;
        size_t cap = d->choice_cap ? d->choice_cap * 2u : 16u;
        if (cap > SIZE_MAX / sizeof(*d->choices))
            goto fail;
        struct inq_world_dlg_choice *choices = realloc(d->choices, cap * sizeof(*choices));
        if (!choices)
            goto fail;
        d->choices = choices;
        d->choice_cap = cap;
    }
    struct inq_world_dlg_choice *choice = &d->choices[d->choice_count++];
    choice->node_idx = node_idx;
    choice->synthetic_close = synthetic_close;
    choice->text = copy;
    return true;

fail:
    free(copy);
    return false;
}

static char *alloc_expand_dlg_text(const struct inq_world *w, const char *text)
{
    const char *open = text ? strstr(text, "$$") : NULL;
    if (!open)
        return NULL;

    const char *tail = text + strlen(text);
    const char *pending = text;
    char *expanded = NULL;
    size_t used = 0u;
    size_t cap = 0u;
    while (open) {
        const char *name = open + 2;
        const char *close = strstr(name, "$$");
        if (!close)
            break;
        const char *next = close + 2;
        int32_t value;
        size_t len = (size_t)(close - name);
        char macro[4u + sizeof(w->script_flags[0].name)];
        bool matched = eval_builtin_dlg_macro(w, name, len, &value);
        if (len > 4u && len < sizeof(macro) && strncmp(name, "var:", 4u) == 0) {
            copy_slice(macro, sizeof(macro), name, len);
            matched = eval_dlg_macro(w, macro, &value);
        }
        if (matched) {
            char number[sizeof("-2147483648")];
            int n = snprintf(number, sizeof(number), "%" PRId32, value);
            if (n < 0 || (size_t)n >= sizeof(number))
                goto fail;
            size_t prefix = (size_t)(open - pending);
            size_t remaining = prefix + (size_t)(tail - next);
            if (used > SIZE_MAX - remaining - 1u ||
                (size_t)n > SIZE_MAX - remaining - 1u - used)
                goto fail;
            size_t needed = used + remaining + (size_t)n + 1u;
            if (needed > cap) {
                size_t new_cap = cap <= SIZE_MAX / 2u ? cap * 2u : cap;
                if (new_cap < needed)
                    new_cap = needed;
                char *grown = realloc(expanded, new_cap);
                if (!grown)
                    goto fail;
                expanded = grown;
                cap = new_cap;
            }
            memcpy(expanded + used, pending, prefix);
            used += prefix;
            memcpy(expanded + used, number, (size_t)n);
            used += (size_t)n;
            pending = next;
        }
        open = strstr(next, "$$");
    }
    if (expanded)
        memcpy(expanded + used, pending, (size_t)(tail - pending) + 1u);
    return expanded;

fail:
    free(expanded);
    return NULL;
}

static bool collect_player_choices_walk(struct inq_world *w, uint32_t parent_idx,
                                        unsigned depth, uint8_t *best_depth)
{
    if (depth >= inc_max_depth)
        return true;
    struct inq_world_dialogue *d = &w->dlg;
    const struct inq_dlg_node *nodes = d->tree.nodes;
    for (uint32_t idx = nodes[parent_idx].first_child;
         idx != INQ_DLG_NONE;
         idx = nodes[idx].next_sibling) {
        const struct inq_dlg_node *child = &nodes[idx];
        if (child->kind == INQ_DLG_INC) {
            int32_t def = inq_dlg_find_def(&d->tree, child->name);
            if (visit_dlg_def_depth(&d->tree, def, depth + 1u, best_depth) &&
                !collect_player_choices_walk(w, (uint32_t)def, depth + 1u, best_depth))
                return false;
        } else if (child->kind == INQ_DLG_PLAYER && eval_dlg_cond(w, child->cond)) {
            size_t c;
            for (c = 0u; c < d->choice_count; ++c) {
                if (d->choices[c].node_idx == idx)
                    break;
            }
            if (c < d->choice_count)
                continue;
            const char *text = lookup_dlg_text(d, child->text_id);
            if (!text || !text[0])
                text = "...";
            char *expanded = alloc_expand_dlg_text(w, text);
            bool pushed = push_dlg_choice(d, idx, false, expanded ? expanded : text);
            free(expanded);
            if (!pushed)
                return false;
        }
    }
    return true;
}

static bool collect_player_choices(struct inq_world *w, uint32_t parent_idx)
{
    uint8_t best_depth[INQ_DLG_MAX_NODES];
    memset(best_depth, 16u, sizeof best_depth);
    return collect_player_choices_walk(w, parent_idx, 0u, best_depth);
}

static uint32_t find_first_dlg_entry_walk(const struct inq_world *w, uint32_t parent_idx,
                                          unsigned depth, enum inq_dlg_node_kind kind,
                                          uint8_t *best_depth)
{
    if (depth >= inc_max_depth)
        return INQ_DLG_NONE;
    const struct inq_dlg *tree = &w->dlg.tree;
    for (uint32_t idx = tree->nodes[parent_idx].first_child; idx != INQ_DLG_NONE;
         idx = tree->nodes[idx].next_sibling) {
        const struct inq_dlg_node *child = &tree->nodes[idx];
        if (child->kind == INQ_DLG_INC) {
            int32_t def = inq_dlg_find_def(tree, child->name);
            if (visit_dlg_def_depth(tree, def, depth + 1u, best_depth)) {
                uint32_t found = find_first_dlg_entry_walk(w, (uint32_t)def, depth + 1u,
                                                          kind, best_depth);
                if (found != INQ_DLG_NONE)
                    return found;
            }
        } else if (child->kind == kind &&
                   (kind != INQ_DLG_PLAYER || child->text_id[0] == '\0') &&
                   eval_dlg_cond(w, child->cond)) {
            return idx;
        }
    }
    return INQ_DLG_NONE;
}

static uint32_t find_first_dlg_entry(const struct inq_world *w, uint32_t parent_idx,
                                     unsigned depth, enum inq_dlg_node_kind kind)
{
    uint8_t best_depth[INQ_DLG_MAX_NODES];
    memset(best_depth, 16u, sizeof best_depth);
    return find_first_dlg_entry_walk(w, parent_idx, depth, kind, best_depth);
}

static uint32_t find_first_npc_reply(const struct inq_world *w, uint32_t parent_idx,
                                     unsigned depth)
{
    return find_first_dlg_entry(w, parent_idx, depth, INQ_DLG_NPC);
}

static uint32_t find_first_auto_root_player(const struct inq_world *w, uint32_t parent_idx,
                                            unsigned depth)
{
    return find_first_dlg_entry(w, parent_idx, depth, INQ_DLG_PLAYER);
}

static bool finalize_choices_or_farewell(struct inq_world_dialogue *d)
{
    if (d->choice_count == 0u && !push_dlg_choice(d, INQ_DLG_NONE, true, "Farewell."))
        return false;
    d->selected_choice = 0;
    d->scroll_offset = 0;
    return true;
}

static bool refresh_dlg_choices(struct inq_world *w, size_t back)
{
    struct inq_world_dialogue *d = &w->dlg;
    while (back > 0u && d->stack_depth > 1u) {
        --d->stack_depth;
        --back;
    }
    clear_dlg_choices(d);
    return collect_player_choices(w, d->stack[d->stack_depth - 1u]) &&
           finalize_choices_or_farewell(d);
}

struct dlg_world_snapshot {
    int32_t gold, exp, reputation;
    int32_t hp, stamina, mana;
    int32_t level, stat_points, max_hp, max_mana;
    uint64_t combat_rng;
    size_t log_count, inventory_count;
    size_t audio_cue_head, audio_cue_count;
    /* A full queue can overwrite older cues during dialogue. */
    struct inq_world_audio_cue audio_cues[INQ_WORLD_AUDIO_QUEUE_MAX];
    uint32_t log_seq;
    int32_t log_scroll;
    char log_lines[INQ_WORLD_LOG_MAX][INQ_WORLD_LOG_LINE_MAX];
    struct inq_world_inv_item inventory[INQ_WORLD_MAX_INVENTORY];
    struct inq_world_dialogue dlg;
    enum inq_world_ui_action pending_ui_action;
    enum inq_world_interact_kind pending_kind;
    int32_t pending_index, active_npc_index, trade_npc_index, container_obj_index;
    uint8_t inv_mode;
    int32_t alchemy_slot_a;
    bool stealth_active;
    uint16_t stealth_ticks;
    bool steal_mode;
    char pending_movie[64], pending_movie_level[64];
    uint32_t pending_movie_timer_sec;
    uint32_t pending_movie_delay_ticks;
    bool pending_movie_has_transfer;
    bool pending_movie_quit_after;
    int32_t pending_movie_x, pending_movie_y;
    char muc_timer_level[64];
    uint32_t muc_timer_ticks;
    uint16_t muc_anim_ticks;
    uint8_t muc_timer_device, muc_anim_device, muc_anim_kind;
    char level_name[64];
    size_t npc_count, object_count, level_delta_count;
    struct inq_world_npc *npcs;
    struct inq_world_object *objects;
    struct inq_world_level_delta *level_deltas;
    size_t script_flag_count, quest_count, note_count;
    struct inq_world_script_var *script_flags;
    struct inq_world_quest *quests;
    struct inq_world_note *notes;
};

static void free_dlg_snapshot(struct dlg_world_snapshot *snap)
{
    clear_dlg_history(&snap->dlg);
    clear_dlg_choices(&snap->dlg);
    free(snap->dlg.choices);
    free(snap->npcs);
    free(snap->objects);
    free(snap->level_deltas);
    free(snap->script_flags);
    free(snap->quests);
    free(snap->notes);
}

static void *copy_dlg_entries(const void *entries, size_t size)
{
    if (!size)
        return NULL;
    void *copy = malloc(size);
    if (copy)
        memcpy(copy, entries, size);
    return copy;
}

static bool copy_save_array(const void *src, size_t count, size_t elem_size,
                            size_t max_count, void **out)
{
    if (count == 0u) {
        *out = NULL;
        return true;
    }
    if (!src || count > max_count || elem_size == 0u || count > SIZE_MAX / elem_size) {
        *out = NULL;
        return false;
    }
    void *copy = malloc(count * elem_size);
    if (!copy) {
        *out = NULL;
        return false;
    }
    memcpy(copy, src, count * elem_size);
    *out = copy;
    return true;
}

void inq_world_save_free(struct inq_world_save *save)
{
    if (!save)
        return;
    free(save->script_flags);
    free(save->level_deltas);
    free(save->quests);
    free(save->notes);
    free(save->npcs);
    memset(save, 0, sizeof *save);
}

static bool has_nul(const char *s, size_t n)
{
    return memchr(s, '\0', n) != NULL;
}

static bool valid_saved_equip(const struct inq_world *w, const char equip[INQ_EQUIP_COUNT][64])
{
    for (size_t i = 0; i < INQ_EQUIP_COUNT; ++i) {
        if (!has_nul(equip[i], sizeof equip[i]) ||
            !inq_world_combat_valid_equip_slot(w, (enum inq_equip_slot)i, equip[i]))
            return false;
    }
    if (w->has_itm_db && equip[INQ_EQUIP_WEAPON][0] && equip[INQ_EQUIP_SHIELD][0]) {
        const struct inq_item_def *wdef = inq_itm_find(&w->itm_db, equip[INQ_EQUIP_WEAPON]);
        if (wdef && wdef->two_handed)
            return false;
    }
    return true;
}

static bool valid_saved_projectile(enum inq_player_class cls, const struct inq_world_projectile *p)
{
    /* A pixel-only projectile is synchronized on its next combat tick. */
    if (!has_nul(p->proj_name, sizeof p->proj_name) ||
        !inq_world_combat_valid_asset_segment(p->proj_name) ||
        !inq_world_combat_valid_proj_for_class_slot(cls, p->spell_slot, p->proj_name) ||
        p->dir >= 8u || p->max_range == 0u || p->max_range > 16384u ||
        p->dist_traveled > p->max_range ||
        p->dist_traveled_q16 > ((uint64_t)p->max_range << 16) ||
        (p->dist_traveled_q16 != 0u && (p->dist_traveled_q16 >> 16) != p->dist_traveled) ||
        p->aoe_radius < 0 || p->aoe_radius > 1024)
        return false;

    if (p->impacted)
        return true;

    /* Check signed bounds before taking absolute values of saved velocities. */
    const int64_t max_q16 = 256LL * 65536;
    if (p->vx < -256 || p->vx > 256 || p->vy < -256 || p->vy > 256 ||
        p->vx_q16 < -max_q16 || p->vx_q16 > max_q16 ||
        p->vy_q16 < -max_q16 || p->vy_q16 > max_q16)
        return false;
    if (p->vx_q16 == 0 && p->vy_q16 == 0)
        return p->vx != 0 || p->vy != 0;
    uint64_t vx_abs = (uint64_t)llabs(p->vx_q16);
    uint64_t vy_abs = (uint64_t)llabs(p->vy_q16);
    return vx_abs * vx_abs + vy_abs * vy_abs >= UINT64_C(65536) * UINT64_C(65536);
}

static bool valid_saved_npcs(const struct inq_world_npc *npcs, size_t npc_count,
                              const struct inq_world_level_delta *deltas, size_t delta_count,
                              const char level_name[64])
{
    if (!has_nul(level_name, sizeof(((struct inq_world_save *)0)->level_name)) ||
        npc_count > INQ_WORLD_MAX_NPCS)
        return false;

    _Static_assert(INQ_WORLD_MAX_NPCS * 2u <= 512u, "npc table capacity");
    struct {
        size_t map_index;
        bool used;
        bool dead;
        bool has_death_delta;
    } table[512] = {0};
    for (size_t i = 0; i < npc_count; ++i) {
        const struct inq_world_npc *npc = &npcs[i];
        if (!has_nul(npc->id, sizeof npc->id) ||
            !has_nul(npc->vis_name, sizeof npc->vis_name) ||
            !has_nul(npc->dialogue, sizeof npc->dialogue) ||
            npc->combat_state > INQ_NPC_DEAD || npc->max_hp < 0 ||
            npc->hp < 0 || npc->hp > npc->max_hp ||
            (npc->dead && (npc->hp != 0 || npc->combat_state != INQ_NPC_DEAD ||
                           npc->moving || npc->state_ticks != 0u)) ||
            (!npc->dead && (npc->combat_state == INQ_NPC_DEAD ||
                            (npc->max_hp > 0 && npc->hp == 0))))
            return false;
        if (npc->map_index == SIZE_MAX)
            continue;

        size_t pos = (size_t)(((uint64_t)npc->map_index * UINT64_C(0x9e3779b97f4a7c15)) >> 55) & 511u;
        while (table[pos].used && table[pos].map_index != npc->map_index)
            pos = (pos + 1u) & 511u;
        if (table[pos].used)
            return false;
        table[pos].map_index = npc->map_index;
        table[pos].used = true;
        table[pos].dead = npc->dead;
    }

    size_t level_len = strlen(level_name);
    for (size_t i = 0; i < delta_count; ++i) {
        const struct inq_world_level_delta *delta = &deltas[i];
        if (!has_nul(delta->level_name, sizeof delta->level_name) ||
            (delta->kind == 4u && delta->val == 0u))
            return false;
        if (npc_count > 0u && delta->kind == 4u && delta->val != 0u &&
            slice_equal(level_name, level_len, delta->level_name)) {
            size_t pos = (size_t)(((uint64_t)delta->map_index * UINT64_C(0x9e3779b97f4a7c15)) >> 55) & 511u;
            while (table[pos].used && table[pos].map_index != delta->map_index)
                pos = (pos + 1u) & 511u;
            if (table[pos].used)
                table[pos].has_death_delta = true;
        }
    }
    for (size_t i = 0; i < 512u; ++i) {
        if (table[i].used && table[i].dead != table[i].has_death_delta)
            return false;
    }
    return true;
}

static bool valid_saved_records(const struct inq_world *w, const struct inq_world_save *save)
{
    if (save->script_flag_count > INQ_WORLD_SAVE_MAX_RECORDS ||
        save->level_delta_count > INQ_WORLD_SAVE_MAX_RECORDS ||
        save->quest_count > INQ_WORLD_SAVE_MAX_RECORDS ||
        save->note_count > INQ_WORLD_SAVE_MAX_RECORDS ||
        (save->script_flag_count && !save->script_flags) ||
        (save->level_delta_count && !save->level_deltas) ||
        (save->quest_count && !save->quests) || (save->note_count && !save->notes) ||
        (save->npc_count && !save->npcs) ||
        !valid_saved_equip(w, save->equip) ||
        !valid_saved_npcs(save->npcs, save->npc_count, save->level_deltas,
                          save->level_delta_count, save->level_name))
        return false;

    for (size_t s = 0; s < 3u; ++s) {
        for (size_t h = 0; h < 2u; ++h) {
            if (!has_nul(save->weapon_set_equip[s][h], sizeof save->weapon_set_equip[s][h]) ||
                !inq_world_combat_valid_equip_slot(w, (enum inq_equip_slot)(INQ_EQUIP_WEAPON + h),
                                                   save->weapon_set_equip[s][h]) ||
                save->weapon_set_dur[s][h] < 0 || save->weapon_set_max_dur[s][h] < 0 ||
                save->weapon_set_dur[s][h] > save->weapon_set_max_dur[s][h] ||
                (save->weapon_set_equip[s][h][0] == '\0' &&
                 (save->weapon_set_dur[s][h] != 0 || save->weapon_set_max_dur[s][h] != 0)))
                return false;
        }
        if (w->has_itm_db && save->weapon_set_equip[s][0][0] &&
            save->weapon_set_equip[s][1][0] &&
            inq_itm_find(&w->itm_db, save->weapon_set_equip[s][0])->two_handed)
            return false;
    }
    for (size_t i = 0; i < 5u; ++i) {
        if (!has_nul(save->quick_belt[i], sizeof save->quick_belt[i]) ||
            (save->quick_belt[i][0] &&
             (!inq_world_combat_valid_asset_segment(save->quick_belt[i]) ||
              (w->has_itm_db && !inq_itm_find(&w->itm_db, save->quick_belt[i])))))
            return false;
    }
    for (size_t i = 0; i < INQ_WORLD_MAX_PROJS; ++i) {
        if (save->projs[i].active &&
            !valid_saved_projectile((enum inq_player_class)save->player_class, &save->projs[i]))
            return false;
    }
    for (size_t i = 0; i < save->inventory_count; ++i) {
        if (save->inventory[i].item_id[0] == '\0' || save->inventory[i].count == 0u ||
            !has_nul(save->inventory[i].item_id, sizeof save->inventory[i].item_id) ||
            !has_nul(save->inventory[i].vis_name, sizeof save->inventory[i].vis_name))
            return false;
    }
    for (size_t i = 0; i < save->log_count; ++i) {
        if (!has_nul(save->log_lines[i], sizeof save->log_lines[i]))
            return false;
    }
    for (size_t i = 0; i < save->script_flag_count; ++i) {
        const struct inq_world_script_var *flag = &save->script_flags[i];
        /* Movie sentinels use the same string bounds as ordinary flags. */
        if (!has_nul(flag->scope, sizeof flag->scope) || !has_nul(flag->name, sizeof flag->name))
            return false;
    }
    for (size_t i = 0; i < save->quest_count; ++i) {
        if (!has_nul(save->quests[i].id, sizeof save->quests[i].id))
            return false;
    }
    for (size_t i = 0; i < save->note_count; ++i) {
        if (!has_nul(save->notes[i].id, sizeof save->notes[i].id))
            return false;
    }
    return true;
}

static void capture_party_flag(const struct inq_world *w, struct inq_world_script_var *out,
                               size_t *count, const char *scope, const char *name, int32_t value)
{
    if (has_script_var(w, scope, name))
        return;
    if (out) {
        struct inq_world_script_var *flag = &out[*count];
        copy_slice(flag->scope, sizeof(flag->scope), scope, strlen(scope));
        copy_slice(flag->name, sizeof(flag->name), name, strlen(name));
        flag->value = value;
    }
    ++*count;
}

static void reveal_automap_bits(const struct inq_world *w, int32_t wx, int32_t wy,
                                uint8_t fog[INQ_AUTOMAP_FOG_BYTES]);

static size_t capture_party_flags(const struct inq_world *w, struct inq_world_script_var *out)
{
    size_t count = 0u;
    for (size_t i = 0u; i < sizeof magic_save_fields / sizeof magic_save_fields[0]; ++i) {
        const struct magic_save_field *field = &magic_save_fields[i];
        const unsigned char *src = (const unsigned char *)w + field->offset;
        int32_t value;
        if (field->size == sizeof(int32_t))
            value = *(const int32_t *)src;
        else if (field->size == sizeof(uint16_t))
            value = *(const uint16_t *)src;
        else
            value = *(const uint8_t *)src;
        if (value != 0)
            capture_party_flag(w, out, &count, "$mg", field->name, value);
    }
    if (w->holy_ground_level[0] != '\0')
        capture_party_flag(w, out, &count, "$mg_hg", w->holy_ground_level, 1);
    if (w->muc_timer_ticks > 0u && w->muc_timer_level[0] != '\0') {
        int32_t ticks = (int32_t)(w->muc_timer_ticks <= (uint32_t)INT32_MAX ?
                                  w->muc_timer_ticks : (uint32_t)INT32_MAX);
        capture_party_flag(w, out, &count, "$muc_tm", "ticks", ticks);
        capture_party_flag(w, out, &count, "$muc_tm", "dev", w->muc_timer_device);
        capture_party_flag(w, out, &count, "$muc_tl", w->muc_timer_level, 1);
    }
    if (w->hazard_tick_cd > 0u)
        capture_party_flag(w, out, &count, "$haz", "cd", w->hazard_tick_cd);
    if (w->combat_stance != 0u)
        capture_party_flag(w, out, &count, "$cs", "stance", w->combat_stance);
    if (w->run_mode)
        capture_party_flag(w, out, &count, "$cs", "run", 1);
    if (w->attack_mode)
        capture_party_flag(w, out, &count, "$cs", "atkmode", 1);
    if (w->exhausted)
        capture_party_flag(w, out, &count, "$cs", "exhaust", 1);
    if (w->defense_skill_ticks > 0u)
        capture_party_flag(w, out, &count, "$cs", "def_t", w->defense_skill_ticks);
    if (w->divine_strike_ticks > 0u)
        capture_party_flag(w, out, &count, "$cs", "div_t", w->divine_strike_ticks);
    if (w->party_stance != 0u)
        capture_party_flag(w, out, &count, "$pt", "stance", w->party_stance);
    if (w->party_forbid_potion)
        capture_party_flag(w, out, &count, "$pt", "nopot", 1);
    if (w->party_spell_cd > 0u)
        capture_party_flag(w, out, &count, "$pt", "cast_cd", w->party_spell_cd);
    if (w->has_party_target && w->party_target_npc >= 0 &&
        (size_t)w->party_target_npc < w->npc_count) {
        size_t mi = w->npcs[w->party_target_npc].map_index;
        if (mi < INQ_FMT_MAP_MAX_RECORDS)
            capture_party_flag(w, out, &count, "$pt", "tgt_mi", (int32_t)mi);
    }
    for (size_t i = 0u; i < w->npc_count; ++i) {
        const struct inq_world_npc *npc = &w->npcs[i];
        bool timed_summon = npc->is_summon && npc->summon_ticks > 0u;
        bool has_pcd = npc->potion_cd > 0u;
        if (npc->map_index >= INQ_FMT_MAP_MAX_RECORDS ||
            (!timed_summon && !npc->has_stay_anchor && !has_pcd && !npc->is_synthetic))
            continue;
        char mi_key[48];
        snprintf(mi_key, sizeof(mi_key), "%zu", npc->map_index);
        if (timed_summon)
            capture_party_flag(w, out, &count, "$pt_sum", mi_key, npc->summon_ticks);
        if (has_pcd)
            capture_party_flag(w, out, &count, "$pt_pcd", mi_key, npc->potion_cd);
        if (npc->is_synthetic)
            capture_party_flag(w, out, &count, "$pt_syn", mi_key, 1);
        if (npc->has_stay_anchor) {
            capture_party_flag(w, out, &count, "$pt_sx", mi_key, npc->stay_x);
            capture_party_flag(w, out, &count, "$pt_sy", mi_key, npc->stay_y);
        }
    }
    uint8_t default_fog[INQ_AUTOMAP_FOG_BYTES] = {0};
    reveal_automap_bits(w, w->player_x, w->player_y, default_fog);
    for (size_t gy = 0u; gy < INQ_AUTOMAP_FOG_H; ++gy) {
        size_t base = gy * 4u;
        uint32_t row = (uint32_t)(w->automap_fog[base + 0u] & (uint8_t)~default_fog[base + 0u]) |
                       ((uint32_t)(w->automap_fog[base + 1u] & (uint8_t)~default_fog[base + 1u]) << 8) |
                       ((uint32_t)(w->automap_fog[base + 2u] & (uint8_t)~default_fog[base + 2u]) << 16) |
                       ((uint32_t)(w->automap_fog[base + 3u] & (uint8_t)~default_fog[base + 3u]) << 24);
        if (row == 0u)
            continue;
        char row_key[8];
        snprintf(row_key, sizeof(row_key), "%zu", gy);
        int32_t val = row <= (uint32_t)INT32_MAX ? (int32_t)row : -1 - (int32_t)(UINT32_MAX - row);
        capture_party_flag(w, out, &count, "$fog", row_key, val);
    }
    return count;
}

bool inq_world_save_capture(const struct inq_world *w, struct inq_world_save *out)
{
    if (!w || !out || w->dlg.active ||
        (unsigned)w->player_class >= INQ_CLASS_COUNT ||
        w->portrait_index >= 4u || w->difficulty > 2u ||
        !inq_world_valid_player_name(w->player_name, sizeof(w->player_name)) ||
        w->str < 0 || w->dex < 0 || w->con < 0 || w->intel < 0 || w->cha < 0 ||
        w->hp < 0 || w->stamina < 0 || w->mana < 0 ||
        w->level < 1 || w->level > 99 || w->stat_points < 0 ||
        w->max_hp < 0 || w->max_stamina < 0 || w->max_mana < 0 ||
        w->hp > w->max_hp || w->stamina > w->max_stamina || w->mana > w->max_mana ||
        w->attack_cd < 0 || w->hit_ticks < 0 ||
        w->inventory_count > INQ_WORLD_MAX_INVENTORY ||
        w->log_count > INQ_WORLD_LOG_MAX ||
        w->npc_count > INQ_WORLD_MAX_NPCS ||
        w->active_npc_index < -1 ||
        (w->active_npc_index >= 0 && (size_t)w->active_npc_index >= w->npc_count) ||
        w->path_count > INQ_WORLD_PATH_MAX || w->path_index > w->path_count)
        return false;

    struct inq_world_save snap = {0};
    snap.active_npc_index = w->active_npc_index;
    memcpy(snap.level_name, w->level_name, sizeof(snap.level_name));
    snap.player_x = w->player_x;
    snap.player_y = w->player_y;
    snap.player_x_q16 = w->player_x_q16;
    snap.player_y_q16 = w->player_y_q16;
    snap.player_dir = w->player_dir;
    snap.player_moving = w->player_moving;
    snap.player_class = (uint8_t)w->player_class;
    snap.portrait_index = w->portrait_index;
    snap.difficulty = w->difficulty;
    copy_slice(snap.player_name, sizeof(snap.player_name), w->player_name, strlen(w->player_name));
    snap.has_target = w->has_target;
    snap.target_x = w->target_x;
    snap.target_y = w->target_y;
    memcpy(snap.path, w->path, w->path_count * sizeof(snap.path[0]));
    snap.path_count = w->path_count;
    snap.path_index = w->path_index;
    snap.move_dir_x = w->move_dir_x;
    snap.move_dir_y = w->move_dir_y;
    snap.pending_kind = w->pending_kind;
    snap.pending_index = w->pending_index;
    snap.anim_frame = w->anim_frame;
    snap.anim_elapsed_ms = w->anim_elapsed_ms;
    snap.hp = w->hp;
    snap.max_hp = w->max_hp;
    snap.stamina = w->stamina;
    snap.max_stamina = w->max_stamina;
    snap.mana = w->mana;
    snap.max_mana = w->max_mana;
    snap.level = w->level;
    snap.stat_points = w->stat_points;
    snap.str = w->str;
    snap.dex = w->dex;
    snap.con = w->con;
    snap.intel = w->intel;
    snap.cha = w->cha;
    snap.attack_cd = w->attack_cd;
    snap.hit_ticks = w->hit_ticks;
    snap.buff_bless_ticks = w->buff_bless_ticks;
    snap.buff_shield_ticks = w->buff_shield_ticks;
    snap.buff_fire_ticks = w->buff_fire_ticks;
    snap.selected_spell = w->selected_spell;
    snap.combat_rng = w->combat_rng;
    for (size_t i = 0; i < INQ_WORLD_MAX_PROJS; ++i) {
        if (w->projs[i].active)
            snap.projs[i] = w->projs[i];
    }
    memcpy(snap.equip, w->equip, sizeof(snap.equip));
    snap.active_weapon_set = w->active_weapon_set;
    memcpy(snap.weapon_set_equip, w->weapon_set_equip, sizeof snap.weapon_set_equip);
    memcpy(snap.weapon_set_dur, w->weapon_set_dur, sizeof snap.weapon_set_dur);
    memcpy(snap.weapon_set_max_dur, w->weapon_set_max_dur, sizeof snap.weapon_set_max_dur);
    if (snap.active_weapon_set < 3u) {
        size_t set = snap.active_weapon_set;
        for (size_t hand = 0; hand < 2u; ++hand) {
            enum inq_equip_slot slot = (enum inq_equip_slot)(INQ_EQUIP_WEAPON + hand);
            int32_t dur = 0, max_dur = 0;
            if (!inq_world_get_equip_durability(w, slot, &dur, &max_dur))
                dur = max_dur = 0;
            snap.weapon_set_dur[set][hand] = dur;
            snap.weapon_set_max_dur[set][hand] = max_dur;
            memcpy(snap.weapon_set_equip[set][hand], w->equip[slot], sizeof w->equip[slot]);
        }
    }
    memcpy(snap.quick_belt, w->quick_belt, sizeof snap.quick_belt);
    snap.gold = w->gold;
    snap.exp = w->exp;
    snap.reputation = w->reputation;
    snap.log_scroll = w->log_scroll;
    snap.journal_tab = w->journal_tab;
    snap.journal_detail_scroll = w->journal_detail_scroll;
    snap.hotbar_slot = w->hotbar_slot;
    snap.tick = w->tick;
    snap.inventory_count = w->inventory_count;
    snap.log_count = w->log_count;
    snap.log_seq = w->log_seq;
    memcpy(snap.inventory, w->inventory, sizeof(snap.inventory));
    memcpy(snap.log_lines, w->log_lines, sizeof(snap.log_lines));

    void *tmp_ptr;
    if (w->script_flag_count > INQ_WORLD_SAVE_MAX_RECORDS ||
        (w->script_flag_count && !w->script_flags) || w->npc_count > INQ_WORLD_MAX_NPCS)
        goto fail;
    if (strlen(w->holy_ground_level) >= sizeof(snap.script_flags[0].name) ||
        strlen(w->muc_timer_level) >= sizeof(snap.script_flags[0].name))
        goto fail;
    bool has_lvl = w->pending_movie_has_transfer && w->pending_movie_level[0] != '\0';
    size_t movie_extra = w->pending_movie[0]
        ? (has_lvl ? 7u : 6u) + (size_t)w->pending_movie_quit_after : 0u;
    size_t party_extra = capture_party_flags(w, NULL);
    size_t extra = movie_extra + party_extra;
    if (extra > 0u) {
        if (extra > INQ_WORLD_SAVE_MAX_RECORDS ||
            w->script_flag_count > INQ_WORLD_SAVE_MAX_RECORDS - extra)
            goto fail;

        snap.script_flag_count = w->script_flag_count + extra;
        snap.script_flags = calloc(snap.script_flag_count, sizeof(*snap.script_flags));
        if (!snap.script_flags)
            goto fail;
        if (w->script_flag_count)
            memcpy(snap.script_flags, w->script_flags,
                   w->script_flag_count * sizeof(*snap.script_flags));

        struct inq_world_script_var *movie = snap.script_flags + w->script_flag_count;
        if (movie_extra > 0u) {
            size_t movie_len = strlen(w->pending_movie);
            size_t level_len = has_lvl ? strlen(w->pending_movie_level) : 0u;
            if (movie_len >= sizeof(movie[0].name) || level_len >= sizeof(movie[0].name))
                goto fail;
        movie[0] = (struct inq_world_script_var){.scope = "$mv", .name = "ticks",
            .value = (int32_t)(w->pending_movie_delay_ticks <= INT32_MAX ?
                              w->pending_movie_delay_ticks : INT32_MAX)};
        movie[1] = (struct inq_world_script_var){.scope = "$mv", .name = "sec",
            .value = (int32_t)(w->pending_movie_timer_sec <= INT32_MAX ?
                              w->pending_movie_timer_sec : INT32_MAX)};
        movie[2] = (struct inq_world_script_var){.scope = "$mv", .name = "xfer",
            .value = has_lvl ? 1 : 0};
        movie[3] = (struct inq_world_script_var){.scope = "$mv", .name = "x",
            .value = w->pending_movie_x};
        movie[4] = (struct inq_world_script_var){.scope = "$mv", .name = "y",
            .value = w->pending_movie_y};
        movie[5] = (struct inq_world_script_var){.scope = "$mv_file", .value = 1};
        copy_slice(movie[5].name, sizeof(movie[5].name), w->pending_movie, movie_len);
        if (has_lvl) {
            movie[6] = (struct inq_world_script_var){.scope = "$mv_lvl", .value = 1};
            copy_slice(movie[6].name, sizeof(movie[6].name), w->pending_movie_level, level_len);
        }
        if (w->pending_movie_quit_after)
            movie[movie_extra - 1u] = (struct inq_world_script_var){.scope = "$mv", .name = "quit", .value = 1};
        }
        if (party_extra > 0u)
            capture_party_flags(w, movie + movie_extra);
    } else {
        if (!copy_save_array(w->script_flags, w->script_flag_count, sizeof(*w->script_flags),
                             INQ_WORLD_SAVE_MAX_RECORDS, &tmp_ptr))
            goto fail;
        snap.script_flags = tmp_ptr;
        snap.script_flag_count = w->script_flag_count;
    }
    if (!copy_save_array(w->level_deltas, w->level_delta_count, sizeof(*w->level_deltas),
                         INQ_WORLD_SAVE_MAX_RECORDS, &tmp_ptr))
        goto fail;
    snap.level_deltas = tmp_ptr;
    snap.level_delta_count = w->level_delta_count;
    if (!copy_save_array(w->quests, w->quest_count, sizeof(*w->quests),
                         INQ_WORLD_SAVE_MAX_RECORDS, &tmp_ptr))
        goto fail;
    snap.quests = tmp_ptr;
    snap.quest_count = w->quest_count;
    if (!copy_save_array(w->notes, w->note_count, sizeof(*w->notes),
                         INQ_WORLD_SAVE_MAX_RECORDS, &tmp_ptr))
        goto fail;
    snap.notes = tmp_ptr;
    snap.note_count = w->note_count;
    if (!copy_save_array(w->npcs, w->npc_count, sizeof(*w->npcs),
                         INQ_WORLD_MAX_NPCS, &tmp_ptr))
        goto fail;
    snap.npcs = tmp_ptr;
    snap.npc_count = w->npc_count;
    if (!valid_saved_records(w, &snap))
        goto fail;

    if (w->lp2_layers[0].loaded) {
        const struct inq_world_lp2_layer *layers[TOTAL_LAYERS];
        player_walk_idle_layers(w, layers);
        uint32_t c_slot, c_rf, c_fidx;
        bool on_cached = w->cached_valid && w->player_rgba && w->cached_anim_src == 0u &&
            resolve_base_lp2_frame(&w->lp2_layers[0].lp2, snap.player_moving,
                                   snap.player_dir, snap.anim_frame, &c_slot, &c_rf, &c_fidx) &&
            w->cached_slot == c_slot && w->cached_frame == c_rf;
        if (!on_cached && !compose_walk_idle(layers, snap.player_moving,
                                             snap.player_dir, snap.anim_frame)) {
            bool cached_moving = w->cached_slot >= 8u && w->cached_slot < 40u;
            if (!w->cached_valid || !w->player_rgba || w->cached_anim_src != 0u ||
                (w->cached_slot >= 40u && (w->cached_slot < 80u || w->cached_slot >= 88u)) ||
                !compose_walk_idle(layers, cached_moving, (uint8_t)(w->cached_slot & 7u),
                                   w->cached_frame))
                goto fail;
            snap.player_moving = cached_moving;
            snap.player_dir = (uint8_t)(w->cached_slot & 7u);
            snap.anim_frame = w->cached_frame;
        }
    }

    inq_world_save_free(out);
    *out = snap;
    return true;

fail:
    inq_world_save_free(&snap);
    return false;
}

static bool is_legacy_combat_save(const struct inq_world_save *save)
{
    if (save->level != 0 || save->stat_points != 0 ||
        save->str != 0 || save->dex != 0 || save->con != 0 ||
        save->intel != 0 || save->cha != 0 ||
        save->attack_cd != 0 || save->hit_ticks != 0 ||
        save->buff_bless_ticks != 0u || save->buff_shield_ticks != 0u ||
        save->buff_fire_ticks != 0u || save->selected_spell != 0u || save->combat_rng != 0u)
        return false;
    for (size_t i = 0; i < INQ_EQUIP_COUNT; ++i) {
        if (save->equip[i][0] != '\0')
            return false;
    }
    for (size_t i = 0; i < sizeof save->projs / sizeof save->projs[0]; ++i) {
        if (save->projs[i].active)
            return false;
    }
    return true;
}

static bool parse_decimal_size(const char *s, size_t *out)
{
    if (!s || s[0] < '0' || s[0] > '9')
        return false;
    size_t v = 0u;
    for (size_t i = 0u; s[i] != '\0'; ++i) {
        if (s[i] < '0' || s[i] > '9')
            return false;
        size_t d = (size_t)(s[i] - '0');
        if (v > (SIZE_MAX - d) / 10u)
            return false;
        v = v * 10u + d;
    }
    *out = v;
    return true;
}

bool inq_world_save_restore(struct inq_world *w, const struct inq_world_save *save,
                            uint32_t vw, uint32_t vh)
{
    if (!w || !save || save->player_class >= INQ_CLASS_COUNT ||
        save->portrait_index >= 4u || save->difficulty > 2u ||
        !inq_world_valid_player_name(save->player_name, sizeof(save->player_name)))
        return false;

    struct inq_world_save norm;
    bool legacy_save = is_legacy_combat_save(save);
    if (legacy_save) {
        norm = *save;
        norm.difficulty = 1u;
        norm.level = 1;
        norm.str = 14;
        norm.dex = 12;
        norm.con = 14;
        norm.intel = 10;
        norm.cha = 10;
        norm.combat_rng = 1u;
        inq_world_combat_default_equip_for_class(w, (enum inq_player_class)norm.player_class,
                                                  norm.equip);
        save = &norm;
    }

    if (save->portrait_index >= 4u || save->difficulty > 2u ||
        !inq_world_valid_player_name(save->player_name, sizeof(save->player_name)) ||
        save->str < 0 || save->dex < 0 || save->con < 0 || save->intel < 0 ||
        save->cha < 0 || save->hp < 0 || save->stamina < 0 || save->mana < 0 ||
        save->level < 1 || save->level > 99 || save->stat_points < 0 ||
        save->max_hp < 0 || save->max_stamina < 0 || save->max_mana < 0 ||
        save->hp > save->max_hp || save->stamina > save->max_stamina ||
        save->mana > save->max_mana ||
        save->attack_cd < 0 || save->hit_ticks < 0 ||
        save->inventory_count > INQ_WORLD_MAX_INVENTORY || save->active_weapon_set >= 3u ||
        save->log_count > INQ_WORLD_LOG_MAX ||
        save->npc_count > INQ_WORLD_MAX_NPCS ||
        save->active_npc_index < -1 ||
        (save->active_npc_index >= 0 &&
         (size_t)save->active_npc_index >= save->npc_count) ||
        save->path_count > INQ_WORLD_PATH_MAX || save->path_index > save->path_count ||
        (unsigned int)save->pending_kind > INQ_INTERACT_ITEM ||
        save->selected_spell >= INQ_WORLD_CLASS_SPELLS ||
        (save->pending_kind != INQ_INTERACT_NONE && save->pending_index < 0))
        return false;
    if (!valid_saved_records(w, save))
        return false;

    struct inq_world_script_var *flags = NULL;
    struct inq_world_level_delta *deltas = NULL;
    struct inq_world_quest *quests = NULL;
    struct inq_world_note *notes = NULL;
    struct inq_world_npc *npcs = NULL;
    struct inq_world_lp2_layer staged_lp2[3];
    struct inq_world_lp2_layer staged_base = {0};
    struct inq_lgfx staged_ui_gfx = {0};
    enum inq_player_class target_cls = (enum inq_player_class)save->player_class;
    bool switching = target_cls != w->player_class;
    bool portrait_changed = switching || save->portrait_index != w->portrait_index;
    bool has_staged_lp2 = false;
    bool staged_has_ui_gfx = false;
    bool staged_has_portrait = false;
    void *tmp_ptr;

    if (!copy_save_array(save->script_flags, save->script_flag_count, sizeof(*save->script_flags),
                         INQ_WORLD_SAVE_MAX_RECORDS, &tmp_ptr))
        goto fail;
    flags = tmp_ptr;
    if (!copy_save_array(save->level_deltas, save->level_delta_count, sizeof(*save->level_deltas),
                         INQ_WORLD_SAVE_MAX_RECORDS, &tmp_ptr))
        goto fail;
    deltas = tmp_ptr;
    if (!copy_save_array(save->quests, save->quest_count, sizeof(*save->quests),
                         INQ_WORLD_SAVE_MAX_RECORDS, &tmp_ptr))
        goto fail;
    quests = tmp_ptr;
    if (!copy_save_array(save->notes, save->note_count, sizeof(*save->notes),
                         INQ_WORLD_SAVE_MAX_RECORDS, &tmp_ptr))
        goto fail;
    notes = tmp_ptr;
    if (!copy_save_array(save->npcs, save->npc_count, sizeof(*save->npcs),
                         INQ_WORLD_MAX_NPCS, &tmp_ptr))
        goto fail;
    npcs = tmp_ptr;

    if (save->pending_kind == INQ_INTERACT_NPC &&
        (save->pending_index < 0 || (size_t)save->pending_index >= save->npc_count))
        goto fail;

    if (w->vfs && switching) {
        if (!load_player_base_lp2(w->vfs, target_cls, &staged_base))
            goto fail;
        staged_has_ui_gfx = load_asset(w->vfs, inq_player_class_ui_gfx(target_cls),
                                       ASSET_GFX, &staged_ui_gfx);
    }
    if (w->vfs && portrait_changed) {
        char portrait_path[INQ_VFS_PATH_MAX];
        inq_player_class_portrait_path(target_cls, save->portrait_index, false,
                                      portrait_path, sizeof portrait_path);
        staged_has_portrait = has_valid_tga(w->vfs, portrait_path);
    }

    const struct inq_world_lp2_layer *base = switching ? &staged_base : &w->lp2_layers[0];
    if (w->vfs && (switching || base->loaded)) {
        if (!inq_world_combat_stage_player_lp2(w->vfs, w->has_itm_db ? &w->itm_db : NULL,
                                              target_cls, save->equip, staged_lp2))
            goto fail;
        has_staged_lp2 = true;
        const struct inq_world_lp2_layer *trial[TOTAL_LAYERS] = {
            base, &staged_lp2[0], &staged_lp2[1], &staged_lp2[2]
        };
        if (base->loaded &&
            !compose_walk_idle(trial, save->player_moving, save->player_dir,
                               save->anim_frame))
            goto fail;
    }

    int32_t restored_active_npc = -1;
    int32_t restored_pending_npc = -1;
    if (w->vfs && (w->has_level_gfx || strcmp(w->level_name, save->level_name) != 0)) {
        struct inq_world_level_delta *old_deltas = w->level_deltas;
        size_t old_count = w->level_delta_count;
        size_t old_cap = w->level_delta_cap;
        struct inq_world_script_var *old_flags = w->script_flags;
        size_t old_flag_count = w->script_flag_count;
        size_t old_flag_cap = w->script_flag_cap;
        w->level_deltas = deltas;
        w->level_delta_count = w->level_delta_cap = save->level_delta_count;
        w->script_flags = flags;
        w->script_flag_count = w->script_flag_cap = save->script_flag_count;
        if (!change_level_ex(w, save->level_name, true,
                             save->player_x, save->player_y, vw, vh, false)) {
            w->level_deltas = old_deltas;
            w->level_delta_count = old_count;
            w->level_delta_cap = old_cap;
            flags = w->script_flags;
            w->script_flags = old_flags;
            w->script_flag_count = old_flag_count;
            w->script_flag_cap = old_flag_cap;
            goto fail;
        }
        free(old_deltas);
        free(old_flags);
        for (size_t i = 0; i < save->npc_count; ++i) {
            size_t j = i;
            if (j >= w->npc_count || w->npcs[j].map_index != npcs[i].map_index ||
                strcmp(w->npcs[j].id, npcs[i].id) != 0) {
                for (j = 0; j < w->npc_count; ++j) {
                    if (w->npcs[j].map_index == npcs[i].map_index &&
                        strcmp(w->npcs[j].id, npcs[i].id) == 0)
                        break;
                }
            }
            if (j == w->npc_count && npcs[i].map_index >= w->level_map.npc_count &&
                npcs[i].map_index >= INQ_WORLD_COMPANION_MAP_INDEX_BASE &&
                npcs[i].map_index < INQ_FMT_MAP_MAX_RECORDS && w->npc_count < INQ_WORLD_MAX_NPCS) {
                struct inq_world_npc *dst = &w->npcs[w->npc_count++];
                init_synthetic_npc(w, dst, npcs[i].id, npcs[i].x, npcs[i].y, npcs[i].map_index);
                if (!load_npc_types(w, dst->id, w->npc_count - 1u)) {
                    --w->npc_count;
                    continue;
                }
                load_desc(w, "local/chtdesc.txt", "chtype", true, dst->id, w->npc_count - 1u);
                j = w->npc_count - 1u;
            }
            if (j == w->npc_count)
                continue;
            if ((int32_t)i == save->active_npc_index)
                restored_active_npc = (int32_t)j;
            if (save->pending_kind == INQ_INTERACT_NPC && (int32_t)i == save->pending_index)
                restored_pending_npc = (int32_t)j;
            w->npcs[j].x = npcs[i].x;
            w->npcs[j].y = npcs[i].y;
            w->npcs[j].x_q16 = npcs[i].x_q16;
            w->npcs[j].y_q16 = npcs[i].y_q16;
            w->npcs[j].dir = npcs[i].dir;
            w->npcs[j].anim_tick = npcs[i].anim_tick;
            w->npcs[j].moving = npcs[i].moving;
            w->npcs[j].wp_index = npcs[i].wp_index;
            w->npcs[j].wait_ticks = npcs[i].wait_ticks;
            if (legacy_save && npcs[i].max_hp == 0 && npcs[i].hp == 0 && !npcs[i].dead &&
                npcs[i].attack_min == 0 && npcs[i].attack_max == 0 &&
                npcs[i].vis_range == 0) {
                if (npcs[i].level > 0)
                    w->npcs[j].level = npcs[i].level;
                continue;
            }
            w->npcs[j].alignment = npcs[i].alignment;
            w->npcs[j].hp = npcs[i].hp;
            w->npcs[j].max_hp = npcs[i].max_hp;
            w->npcs[j].attack_min = npcs[i].attack_min;
            w->npcs[j].attack_max = npcs[i].attack_max;
            w->npcs[j].armor = npcs[i].armor;
            w->npcs[j].exp_gain = npcs[i].exp_gain;
            w->npcs[j].min_money = npcs[i].min_money;
            w->npcs[j].max_money = npcs[i].max_money;
            w->npcs[j].vis_range = npcs[i].vis_range;
            w->npcs[j].level = npcs[i].level;
            w->npcs[j].state_ticks = npcs[i].state_ticks;
            w->npcs[j].attack_cd = npcs[i].attack_cd;
            w->npcs[j].combat_state = npcs[i].combat_state;
            w->npcs[j].hostile = npcs[i].hostile;
            w->npcs[j].dead = npcs[i].dead;
        }
    } else {
        if (strcmp(w->level_name, save->level_name) != 0)
            goto fail;
        inq_world_dialogue_close(w);
        inq_world_container_close(w);
        free(w->level_deltas);
        w->level_deltas = deltas;
        w->level_delta_count = w->level_delta_cap = save->level_delta_count;
        free(w->script_flags);
        w->script_flags = flags;
        w->script_flag_count = w->script_flag_cap = save->script_flag_count;
        for (size_t i = 0; i < w->object_count; ++i) {
            struct inq_world_object *obj = &w->objects[i];
            if (obj->kind != INQ_OBJ_DOOR && obj->kind != INQ_OBJ_CONTAINER &&
                obj->kind != INQ_OBJ_PORTAL && obj->kind != INQ_OBJ_SCRIPT &&
                obj->kind != INQ_OBJ_HAZARD)
                continue;
            obj->opened = false;
            obj->looted = false;
            obj->triggered = false;
            if (obj->kind == INQ_OBJ_DOOR || obj->kind == INQ_OBJ_CONTAINER) {
                obj->locked = obj->lock_f4 >= 1u;
                obj->trapped = obj->trap_id >= 0;
            }
            apply_persisted_object_deltas(w, w->level_name, obj);
        }
        w->npc_count = save->npc_count;
        if (save->npc_count > 0u)
            memcpy(w->npcs, npcs, save->npc_count * sizeof(*npcs));
        restored_active_npc = save->active_npc_index;
        restored_pending_npc = (save->pending_kind == INQ_INTERACT_NPC) ? save->pending_index : -1;
    }

    free(w->quests);
    w->quests = quests;
    w->quest_count = w->quest_cap = save->quest_count;
    free(w->notes);
    w->notes = notes;
    w->note_count = w->note_cap = save->note_count;

    w->player_x = save->player_x;
    w->player_y = save->player_y;
    w->player_x_q16 = save->player_x_q16;
    w->player_y_q16 = save->player_y_q16;
    w->player_dir = save->player_dir;
    w->anim_frame = save->anim_frame;
    w->anim_elapsed_ms = save->anim_elapsed_ms;
    w->hp = save->hp;
    w->max_hp = save->max_hp;
    w->stamina = save->stamina;
    w->max_stamina = save->max_stamina;
    w->mana = save->mana;
    w->max_mana = save->max_mana;
    w->level = save->level;
    w->stat_points = save->stat_points;
    w->str = save->str;
    w->dex = save->dex;
    w->con = save->con;
    w->intel = save->intel;
    w->cha = save->cha;
    w->attack_cd = save->attack_cd;
    w->hit_ticks = save->hit_ticks;
    w->buff_bless_ticks = save->buff_bless_ticks;
    w->buff_shield_ticks = save->buff_shield_ticks;
    w->buff_fire_ticks = save->buff_fire_ticks;
    w->selected_spell = save->selected_spell;
    w->combat_rng = save->combat_rng;
    memcpy(w->equip, save->equip, sizeof(w->equip));
    w->active_weapon_set = save->active_weapon_set;
    memcpy(w->weapon_set_equip, save->weapon_set_equip, sizeof w->weapon_set_equip);
    memcpy(w->weapon_set_dur, save->weapon_set_dur, sizeof w->weapon_set_dur);
    memcpy(w->weapon_set_max_dur, save->weapon_set_max_dur, sizeof w->weapon_set_max_dur);
    memcpy(w->quick_belt, save->quick_belt, sizeof w->quick_belt);
    memset(w->projs, 0, sizeof(w->projs));
    for (size_t i = 0; i < INQ_WORLD_MAX_PROJS; ++i) {
        if (!save->projs[i].active)
            continue;
        w->projs[i] = save->projs[i];
        if (w->vfs != NULL)
            (void)inq_world_load_pro(w, w->projs[i].proj_name, w->projs[i].dir);
    }
    w->gold = save->gold;
    w->exp = save->exp;
    w->reputation = save->reputation;
    w->log_scroll = save->log_scroll;
    w->journal_tab = save->journal_tab;
    w->journal_detail_scroll = save->journal_detail_scroll;
    w->hotbar_slot = save->hotbar_slot;
    w->tick = save->tick;
    w->inventory_count = save->inventory_count;
    w->log_count = save->log_count;
    w->log_seq = save->log_seq;
    memcpy(w->inventory, save->inventory, sizeof(w->inventory));
    for (size_t i = 0u; i < w->inventory_count; ++i)
        sync_inv_item_meta(w, &w->inventory[i]);
    memcpy(w->log_lines, save->log_lines, sizeof(w->log_lines));

    w->player_moving = save->player_moving;
    w->has_target = save->has_target;
    w->target_x = save->target_x;
    w->target_y = save->target_y;
    w->path_count = save->path_count;
    w->path_index = save->path_index;
    memset(w->path, 0, sizeof(w->path));
    memcpy(w->path, save->path, save->path_count * sizeof(w->path[0]));
    w->move_dir_x = save->move_dir_x;
    w->move_dir_y = save->move_dir_y;
    w->pending_kind = save->pending_kind;
    w->pending_index = (save->pending_kind == INQ_INTERACT_NPC) ?
                       restored_pending_npc : save->pending_index;
    size_t pending_index = (size_t)w->pending_index;
    if (w->pending_index < 0 ||
        (w->pending_kind == INQ_INTERACT_NPC && pending_index >= w->npc_count) ||
        (w->pending_kind == INQ_INTERACT_OBJECT && pending_index >= w->object_count) ||
        (w->pending_kind == INQ_INTERACT_ITEM && pending_index >= w->ground_item_count)) {
        w->pending_kind = INQ_INTERACT_NONE;
        w->pending_index = -1;
    }
    w->active_npc_index = restored_active_npc;
    w->pending_ui_action = INQ_WORLD_UI_NONE;

    if (w->vfs && switching) {
        inq_world_combat_free_player_lp2_extras(w);
        inq_lp2_free(&w->lp2_layers[0].lp2);
        free(w->lp2_layers[0].raw);
        w->lp2_layers[0] = staged_base;
        inq_lgfx_free(&w->ui_gfx);
        w->ui_gfx = staged_ui_gfx;
        w->has_ui_gfx = staged_has_ui_gfx;
    }
    if (w->vfs && portrait_changed)
        w->has_portrait = staged_has_portrait;
    w->player_class = target_cls;
    w->portrait_index = save->portrait_index;
    w->difficulty = save->difficulty;
    const char *restored_name = save->player_name[0] ? save->player_name :
                                inq_player_class_name(target_cls);
    copy_slice(w->player_name, sizeof(w->player_name), restored_name, strlen(restored_name));
    if (has_staged_lp2) {
        inq_world_combat_commit_player_lp2(w, staged_lp2);
        inq_world_combat_reload_extra_lp2(w);
    }
    inq_world_update_camera(w, vw, vh);
    inq_world_reset_presentation_motion(w);
    free(npcs);
    w->audio_cue_head = w->audio_cue_count = 0u;
    ++w->audio_reset_seq;
    w->step_sfx_ticks = 0u;
    reset_runtime_ui_extras(w);
    memset(w->automap_fog, 0, sizeof(w->automap_fog));
    for (size_t i = 0u; i < w->npc_count; ++i) {
        w->npcs[i].is_summon = false;
        w->npcs[i].summon_ticks = 0u;
        w->npcs[i].potion_cd = 0u;
        w->npcs[i].has_stay_anchor = false;
        w->npcs[i].stay_x = 0;
        w->npcs[i].stay_y = 0;
    }

    char mv_file[sizeof(w->pending_movie)] = "";
    char mv_lvl[sizeof(w->pending_movie_level)] = "";
    int32_t delay_ticks = 0, sec = 0, has_xfer = 0, x = 0, y = 0;
    int32_t quit_after = 0;
    char muc_level[sizeof(w->muc_timer_level)] = "";
    int32_t muc_ticks = 0, muc_dev = 0;
    bool has_tgt_mi = false;
    size_t tgt_mi = 0u;
    size_t keep = 0;
    for (size_t i = 0; i < w->script_flag_count; ++i) {
        const struct inq_world_script_var *flag = &w->script_flags[i];
        if (strcmp(flag->scope, "$mv") == 0) {
            if (strcmp(flag->name, "ticks") == 0)
                delay_ticks = flag->value;
            else if (strcmp(flag->name, "sec") == 0)
                sec = flag->value;
            else if (strcmp(flag->name, "xfer") == 0)
                has_xfer = flag->value;
            else if (strcmp(flag->name, "x") == 0)
                x = flag->value;
            else if (strcmp(flag->name, "y") == 0)
                y = flag->value;
            else if (strcmp(flag->name, "quit") == 0)
                quit_after = flag->value;
        } else if (strcmp(flag->scope, "$mv_file") == 0) {
            size_t len = strlen(flag->name);
            mv_file[0] = '\0';
            if (len < sizeof(mv_file))
                copy_slice(mv_file, sizeof(mv_file), flag->name, len);
        } else if (strcmp(flag->scope, "$mv_lvl") == 0) {
            size_t len = strlen(flag->name);
            mv_lvl[0] = '\0';
            if (len < sizeof(mv_lvl))
                copy_slice(mv_lvl, sizeof(mv_lvl), flag->name, len);
        } else if (strcmp(flag->scope, "$cs") == 0) {
            int32_t value = flag->value;
            if (strcmp(flag->name, "stance") == 0)
                w->combat_stance = (uint8_t)(value < 0 ? 0 : (value > 2 ? 2 : value));
            else if (strcmp(flag->name, "run") == 0)
                w->run_mode = value != 0;
            else if (strcmp(flag->name, "atkmode") == 0)
                w->attack_mode = value != 0;
            else if (strcmp(flag->name, "exhaust") == 0)
                w->exhausted = value != 0;
            else if (strcmp(flag->name, "def_t") == 0)
                w->defense_skill_ticks = (uint16_t)(value < 0 ? 0 : (value > UINT16_MAX ? UINT16_MAX : value));
            else if (strcmp(flag->name, "div_t") == 0)
                w->divine_strike_ticks = (uint16_t)(value < 0 ? 0 : (value > UINT16_MAX ? UINT16_MAX : value));
        } else if (strcmp(flag->scope, "$mg") == 0) {
            for (size_t j = 0u; j < sizeof magic_save_fields / sizeof magic_save_fields[0]; ++j) {
                const struct magic_save_field *field = &magic_save_fields[j];
                if (strcmp(flag->name, field->name) == 0) {
                    set_magic_save_field(w, field, flag->value);
                    break;
                }
            }
        } else if (strcmp(flag->scope, "$mg_hg") == 0) {
            size_t len = strlen(flag->name);
            if (len < sizeof(w->holy_ground_level))
                copy_slice(w->holy_ground_level, sizeof(w->holy_ground_level), flag->name, len);
        } else if (strcmp(flag->scope, "$muc_tm") == 0) {
            if (strcmp(flag->name, "ticks") == 0)
                muc_ticks = flag->value;
            else if (strcmp(flag->name, "dev") == 0)
                muc_dev = flag->value;
        } else if (strcmp(flag->scope, "$muc_tl") == 0) {
            if (inq_world_valid_level_name(flag->name, sizeof(flag->name)))
                (void)lower_copy_token(flag->name, muc_level, sizeof(muc_level));
        } else if (strcmp(flag->scope, "$haz") == 0) {
            if (strcmp(flag->name, "cd") == 0 && flag->value > 0)
                w->hazard_tick_cd = (uint16_t)(flag->value > UINT16_MAX ? UINT16_MAX : flag->value);
        } else if (strcmp(flag->scope, "$pt") == 0) {
            if (strcmp(flag->name, "stance") == 0 &&
                flag->value >= 0 && flag->value <= INQ_PARTY_STANCE_HELP_ME)
                w->party_stance = (uint8_t)flag->value;
            else if (strcmp(flag->name, "nopot") == 0)
                w->party_forbid_potion = (flag->value != 0);
            else if (strcmp(flag->name, "cast_cd") == 0 && flag->value > 0)
                w->party_spell_cd = (uint16_t)(flag->value > UINT16_MAX ? UINT16_MAX : flag->value);
            else if (strcmp(flag->name, "tgt_mi") == 0 && flag->value >= 0) {
                has_tgt_mi = true;
                tgt_mi = (size_t)flag->value;
            }
        } else if (strcmp(flag->scope, "$pt_sum") == 0 ||
                   strcmp(flag->scope, "$pt_sx") == 0 ||
                   strcmp(flag->scope, "$pt_sy") == 0 ||
                   strcmp(flag->scope, "$pt_pcd") == 0 ||
                   strcmp(flag->scope, "$pt_syn") == 0) {
            size_t mi;
            if (!parse_decimal_size(flag->name, &mi))
                continue;
            for (size_t j = 0u; j < w->npc_count; ++j) {
                struct inq_world_npc *npc = &w->npcs[j];
                if (npc->map_index != mi)
                    continue;
                if (strcmp(flag->scope, "$pt_sum") == 0) {
                    if (flag->value > 0) {
                        npc->is_summon = true;
                        npc->summon_ticks = (uint16_t)(flag->value > UINT16_MAX ?
                                                      UINT16_MAX : flag->value);
                        npc->hostile = false;
                        npc->exp_gain = 0;
                        npc->min_money = 0;
                        npc->max_money = 0;
                    }
                } else if (strcmp(flag->scope, "$pt_pcd") == 0) {
                    if (flag->value > 0)
                        npc->potion_cd = (uint16_t)(flag->value > UINT16_MAX ?
                                                    UINT16_MAX : flag->value);
                } else if (strcmp(flag->scope, "$pt_syn") == 0) {
                    if (flag->value != 0)
                        npc->is_synthetic = true;
                } else {
                    if (strcmp(flag->scope, "$pt_sx") == 0)
                        npc->stay_x = flag->value;
                    else
                        npc->stay_y = flag->value;
                    npc->has_stay_anchor = true;
                }
                break;
            }
        } else if (strcmp(flag->scope, "$fog") == 0) {
            size_t gy = 0u;
            if (parse_decimal_size(flag->name, &gy) && gy < INQ_AUTOMAP_FOG_H) {
                uint32_t row = (uint32_t)flag->value;
                size_t base = gy * 4u;
                w->automap_fog[base + 0u] |= (uint8_t)(row & 0xffu);
                w->automap_fog[base + 1u] |= (uint8_t)((row >> 8) & 0xffu);
                w->automap_fog[base + 2u] |= (uint8_t)((row >> 16) & 0xffu);
                w->automap_fog[base + 3u] |= (uint8_t)((row >> 24) & 0xffu);
            }
        } else {
            w->script_flags[keep++] = *flag;
        }
    }
    w->script_flag_count = keep;
    /* Sync active weapon set after saved script_flags ($eq_dur) are finalized. */
    sync_active_weapon_set(w);
    inq_world_reveal_automap(w, w->player_x, w->player_y);
    if (muc_level[0] && muc_ticks > 0) {
        copy_slice(w->muc_timer_level, sizeof(w->muc_timer_level), muc_level,
                   strlen(muc_level));
        w->muc_timer_ticks = (uint32_t)clamp_coord(muc_ticks, 0, 3600 * 30);
        w->muc_timer_device = (uint8_t)clamp_coord(muc_dev, 0, INQ_MUC_PYRE_FEMALE);
    }
    if (w->exhausted)
        w->run_mode = false;

    if (has_tgt_mi) {
        for (size_t j = 0u; j < w->npc_count; ++j) {
            if (w->npcs[j].map_index == tgt_mi && !w->npcs[j].dead &&
                !inq_world_is_party_member(w, j)) {
                w->has_party_target = true;
                w->party_target_npc = (int32_t)j;
                break;
            }
        }
    }

    if (mv_file[0] && !strchr(mv_file, '/') && !strstr(mv_file, "..") &&
        !strchr(mv_file, '\\') && delay_ticks >= 0 && sec >= 0 &&
        (!has_xfer || (mv_lvl[0] && inq_world_valid_level_name(mv_lvl, sizeof(mv_lvl)) &&
                       (!w->has_level_gfx || level_gfx_exists(w->vfs, mv_lvl))))) {
        copy_slice(w->pending_movie, sizeof(w->pending_movie), mv_file, strlen(mv_file));
        w->pending_movie_delay_ticks = (uint32_t)delay_ticks;
        w->pending_movie_timer_sec = (uint32_t)sec;
        w->pending_movie_has_transfer = has_xfer != 0;
        w->pending_movie_quit_after = (quit_after != 0);
        if (has_xfer)
            copy_slice(w->pending_movie_level, sizeof(w->pending_movie_level), mv_lvl,
                       strlen(mv_lvl));
        w->pending_movie_x = x;
        w->pending_movie_y = y;
        if (w->pending_movie_delay_ticks == 0u)
            w->pending_ui_action = w->pending_movie_quit_after ?
                                   INQ_WORLD_UI_QUIT_GAME : INQ_WORLD_UI_PLAY_MOVIE;
    }
    /* Combat stance is restored from the existing save flags above. */
    w->player_anim_mode = w->hp <= 0 ? INQ_PANIM_DEATH :
        (w->player_moving ? INQ_PANIM_WALK_A :
         (w->attack_mode ? INQ_PANIM_FIGHT_IDLE : INQ_PANIM_IDLE));
    w->player_idle_wait_ms = 0u;
    w->player_anim_next_atk = 0u;
    w->player_walk_leg = 0u;
    w->cached_anim_src = UINT8_MAX;
    inq_world_invalidate_player_sprite_cache(w);
    (void)inq_world_ensure_player_sprite(w);
    return true;

fail:
    if (has_staged_lp2)
        inq_world_combat_free_staged_lp2(staged_lp2);
    inq_lp2_free(&staged_base.lp2);
    free(staged_base.raw);
    inq_lgfx_free(&staged_ui_gfx);
    free(flags);
    free(deltas);
    free(quests);
    free(notes);
    free(npcs);
    return false;
}

static bool capture_dlg_snapshot(const struct inq_world *w, struct dlg_world_snapshot *snap)
{
    snap->gold = w->gold;
    snap->exp = w->exp;
    snap->reputation = w->reputation;
    snap->hp = w->hp;
    snap->stamina = w->stamina;
    snap->mana = w->mana;
    snap->level = w->level;
    snap->stat_points = w->stat_points;
    snap->max_hp = w->max_hp;
    snap->max_mana = w->max_mana;
    snap->combat_rng = w->combat_rng;
    snap->audio_cue_head = w->audio_cue_head;
    snap->audio_cue_count = w->audio_cue_count;
    memcpy(snap->audio_cues, w->audio_cues, sizeof(snap->audio_cues));
    snap->log_count = w->log_count;
    snap->log_seq = w->log_seq;
    snap->log_scroll = w->log_scroll;
    memcpy(snap->log_lines, w->log_lines, sizeof(snap->log_lines));
    snap->inventory_count = w->inventory_count;
    memcpy(snap->inventory, w->inventory, sizeof(snap->inventory));
    /* Borrow the tree and string table. History and choices are cloned below. */
    snap->dlg = w->dlg;
    memset(snap->dlg.history, 0, sizeof(snap->dlg.history));
    snap->dlg.history_count = 0u;
    snap->dlg.choices = NULL;
    snap->dlg.choice_count = 0u;
    snap->dlg.choice_cap = 0u;
    snap->pending_ui_action = w->pending_ui_action;
    snap->pending_kind = w->pending_kind;
    snap->pending_index = w->pending_index;
    snap->active_npc_index = w->active_npc_index;
    snap->trade_npc_index = w->trade_npc_index;
    snap->container_obj_index = w->container_obj_index;
    snap->inv_mode = w->inv_mode;
    snap->alchemy_slot_a = w->alchemy_slot_a;
    snap->stealth_active = w->stealth_active;
    snap->stealth_ticks = w->stealth_ticks;
    snap->steal_mode = w->steal_mode;
    memcpy(snap->pending_movie, w->pending_movie, sizeof(snap->pending_movie));
    memcpy(snap->pending_movie_level, w->pending_movie_level, sizeof(snap->pending_movie_level));
    snap->pending_movie_timer_sec = w->pending_movie_timer_sec;
    snap->pending_movie_delay_ticks = w->pending_movie_delay_ticks;
    snap->pending_movie_has_transfer = w->pending_movie_has_transfer;
    snap->pending_movie_quit_after = w->pending_movie_quit_after;
    snap->pending_movie_x = w->pending_movie_x;
    snap->pending_movie_y = w->pending_movie_y;
    memcpy(snap->muc_timer_level, w->muc_timer_level, sizeof(snap->muc_timer_level));
    snap->muc_timer_ticks = w->muc_timer_ticks;
    snap->muc_timer_device = w->muc_timer_device;
    snap->muc_anim_ticks = w->muc_anim_ticks;
    snap->muc_anim_device = w->muc_anim_device;
    snap->muc_anim_kind = w->muc_anim_kind;
    memcpy(snap->level_name, w->level_name, sizeof(snap->level_name));
    snap->npc_count = w->npc_count;
    snap->object_count = w->object_count;
    snap->level_delta_count = w->level_delta_count;
    snap->npcs = copy_dlg_entries(w->npcs, snap->npc_count * sizeof(*snap->npcs));
    snap->objects = copy_dlg_entries(w->objects, snap->object_count * sizeof(*snap->objects));
    snap->level_deltas = copy_dlg_entries(w->level_deltas,
                                        snap->level_delta_count * sizeof(*snap->level_deltas));
    snap->script_flag_count = w->script_flag_count;
    snap->quest_count = w->quest_count;
    snap->note_count = w->note_count;
    snap->script_flags = copy_dlg_entries(w->script_flags,
                                         w->script_flag_count * sizeof(*w->script_flags));
    snap->quests = copy_dlg_entries(w->quests, w->quest_count * sizeof(*w->quests));
    snap->notes = copy_dlg_entries(w->notes, w->note_count * sizeof(*w->notes));
    if ((snap->npc_count && !snap->npcs) ||
        (snap->object_count && !snap->objects) ||
        (snap->level_delta_count && !snap->level_deltas) ||
        (snap->script_flag_count && !snap->script_flags) ||
        (snap->quest_count && !snap->quests) || (snap->note_count && !snap->notes))
        goto fail;
    for (size_t i = 0u; i < w->dlg.history_count; ++i) {
        struct inq_world_dlg_line line = w->dlg.history[i];
        if (line.text) {
            line.text = clone_dlg_str(line.text);
            if (!line.text)
                goto fail;
        }
        snap->dlg.history[snap->dlg.history_count++] = line;
    }
    if (w->dlg.choice_count) {
        snap->dlg.choices = malloc(w->dlg.choice_count * sizeof(*snap->dlg.choices));
        if (!snap->dlg.choices)
            goto fail;
        snap->dlg.choice_cap = w->dlg.choice_count;
    }
    for (size_t i = 0u; i < w->dlg.choice_count; ++i) {
        struct inq_world_dlg_choice choice = w->dlg.choices[i];
        if (choice.text) {
            choice.text = clone_dlg_str(choice.text);
            if (!choice.text)
                goto fail;
        }
        snap->dlg.choices[snap->dlg.choice_count++] = choice;
    }
    return true;

fail:
    free_dlg_snapshot(snap);
    return false;
}

static void restore_dlg_snapshot(struct inq_world *w, struct dlg_world_snapshot *snap)
{
    w->gold = snap->gold;
    w->exp = snap->exp;
    w->reputation = snap->reputation;
    w->hp = snap->hp;
    w->stamina = snap->stamina;
    w->mana = snap->mana;
    w->level = snap->level;
    w->stat_points = snap->stat_points;
    w->max_hp = snap->max_hp;
    w->max_mana = snap->max_mana;
    w->combat_rng = snap->combat_rng;
    w->audio_cue_head = snap->audio_cue_head;
    w->audio_cue_count = snap->audio_cue_count;
    memcpy(w->audio_cues, snap->audio_cues, sizeof(w->audio_cues));
    w->log_count = snap->log_count;
    w->log_seq = snap->log_seq;
    w->log_scroll = snap->log_scroll;
    memcpy(w->log_lines, snap->log_lines, sizeof(w->log_lines));
    w->inventory_count = snap->inventory_count;
    memcpy(w->inventory, snap->inventory, sizeof(w->inventory));
    clear_dlg_history(&w->dlg);
    clear_dlg_choices(&w->dlg);
    free(w->dlg.choices);
    w->dlg = snap->dlg;
    snap->dlg = (struct inq_world_dialogue){0};
    w->pending_ui_action = snap->pending_ui_action;
    w->pending_kind = snap->pending_kind;
    w->pending_index = snap->pending_index;
    w->active_npc_index = snap->active_npc_index;
    w->trade_npc_index = snap->trade_npc_index;
    w->container_obj_index = snap->container_obj_index;
    w->inv_mode = snap->inv_mode;
    w->alchemy_slot_a = snap->alchemy_slot_a;
    w->stealth_active = snap->stealth_active;
    w->stealth_ticks = snap->stealth_ticks;
    w->steal_mode = snap->steal_mode;
    memcpy(w->pending_movie, snap->pending_movie, sizeof(w->pending_movie));
    memcpy(w->pending_movie_level, snap->pending_movie_level, sizeof(w->pending_movie_level));
    w->pending_movie_timer_sec = snap->pending_movie_timer_sec;
    w->pending_movie_delay_ticks = snap->pending_movie_delay_ticks;
    w->pending_movie_has_transfer = snap->pending_movie_has_transfer;
    w->pending_movie_quit_after = snap->pending_movie_quit_after;
    w->pending_movie_x = snap->pending_movie_x;
    w->pending_movie_y = snap->pending_movie_y;
    memcpy(w->muc_timer_level, snap->muc_timer_level, sizeof(w->muc_timer_level));
    w->muc_timer_ticks = snap->muc_timer_ticks;
    w->muc_timer_device = snap->muc_timer_device;
    w->muc_anim_ticks = snap->muc_anim_ticks;
    w->muc_anim_device = snap->muc_anim_device;
    w->muc_anim_kind = snap->muc_anim_kind;
    if (snap->npc_count <= INQ_WORLD_MAX_NPCS) {
        if (snap->npc_count)
            memcpy(w->npcs, snap->npcs, snap->npc_count * sizeof(*w->npcs));
        w->npc_count = snap->npc_count;
    }
    if (snap->object_count && strcmp(w->level_name, snap->level_name) == 0 &&
        snap->object_count == w->object_count && snap->object_count <= w->object_cap)
        memcpy(w->objects, snap->objects, snap->object_count * sizeof(*w->objects));
    size_t delta_size = snap->level_delta_count * sizeof(*w->level_deltas);
    if (snap->level_delta_count > w->level_delta_cap) {
        struct inq_world_level_delta *deltas = realloc(w->level_deltas, delta_size);
        if (deltas) {
            w->level_deltas = deltas;
        } else {
            /* The snapshot already owns a buffer large enough for rollback. */
            free(w->level_deltas);
            w->level_deltas = snap->level_deltas;
            snap->level_deltas = NULL;
        }
        w->level_delta_cap = snap->level_delta_count;
    }
    if (delta_size && snap->level_deltas)
        memcpy(w->level_deltas, snap->level_deltas, delta_size);
    w->level_delta_count = snap->level_delta_count;
    w->script_flag_count = snap->script_flag_count;
    w->quest_count = snap->quest_count;
    w->note_count = snap->note_count;
    if (snap->script_flag_count)
        memcpy(w->script_flags, snap->script_flags, snap->script_flag_count * sizeof(*w->script_flags));
    if (snap->quest_count)
        memcpy(w->quests, snap->quests, snap->quest_count * sizeof(*w->quests));
    if (snap->note_count)
        memcpy(w->notes, snap->notes, snap->note_count * sizeof(*w->notes));
}

static void push_dlg_node(struct inq_world_dialogue *d, uint32_t node_idx)
{
    if (d->stack_depth == INQ_WORLD_DLG_STACK_MAX) {
        memmove(d->stack, d->stack + 1, (INQ_WORLD_DLG_STACK_MAX - 1u) * sizeof(d->stack[0]));
        --d->stack_depth;
    }
    d->stack[d->stack_depth++] = node_idx;
}

static bool enter_npc_node(struct inq_world *w, uint32_t npc_node_idx, size_t extra_back,
                           uint32_t vw, uint32_t vh)
{
    struct inq_world_dialogue *d = &w->dlg;
    const struct inq_dlg_node *node = &d->tree.nodes[npc_node_idx];
    const char *text = lookup_dlg_text(d, node->text_id);
    bool has_text = text && text[0];
    bool end;
    size_t back;
    if (!exec_dlg_actions(w, node->action, vw, vh, &end, &back))
        return false;
    if (!d->active)
        return true;

    char *expanded = alloc_expand_dlg_text(w, text);
    bool pushed = push_dlg_line(d, false, expanded ? expanded : text);
    free(expanded);
    if (!pushed)
        return false;
    push_dlg_node(d, npc_node_idx);

    if (end) {
        if (has_text) {
            clear_dlg_choices(d);
            return finalize_choices_or_farewell(d);
        } else {
            inq_world_dialogue_close(w);
        }
    } else {
        size_t total_back = extra_back > 0u ? ((back > 0u ? back : 1u) + extra_back) : back;
        return refresh_dlg_choices(w, total_back);
    }
    return true;
}

static bool start_dialogue_by_id(struct inq_world *w, const char *raw_dlg_id,
                                 const char *display_name, int32_t npc_index,
                                 uint32_t vw, uint32_t vh, bool require_npc_reply)
{
    if (npc_index >= 0 && (size_t)npc_index >= w->npc_count)
        return false;
    struct inq_world_dialogue *d = &w->dlg;
    char dlg_id[sizeof(d->dlg_id)];
    copy_slice(dlg_id, sizeof(dlg_id), raw_dlg_id, strlen(raw_dlg_id));
    for (char *p = dlg_id; *p; ++p)
        *p = ascii_lower(*p);

    struct inq_dlg tree = {0};
    struct inq_dlt strings = {0};
    char path[sizeof(dlg_id) + sizeof("local/dlg/_pal.dlg")];
    const char *suffixes[3];
    size_t suffix_count = 0u;
    suffixes[suffix_count++] = inq_player_class_dlg_suffix(w->player_class);
    if (w->player_class != INQ_CLASS_PRIEST)
        suffixes[suffix_count++] = "pri";
    if (w->player_class != INQ_CLASS_PALADIN)
        suffixes[suffix_count++] = "pal";

    bool loaded = false;
    for (size_t i = 0u; i < suffix_count; ++i) {
        uint8_t *dlg_raw = NULL;
        uint8_t *dlt_raw = NULL;
        size_t dlg_len = 0u;
        size_t dlt_len = 0u;
        snprintf(path, sizeof(path), "local/dlg/%s_%s.dlg", dlg_id, suffixes[i]);
        enum inq_vfs_error dlg_err = inq_vfs_read_alloc(w->vfs, path, &dlg_raw, &dlg_len);
        snprintf(path, sizeof(path), "local/dlg/%s_%s.dlt", dlg_id, suffixes[i]);
        enum inq_vfs_error dlt_err = inq_vfs_read_alloc(w->vfs, path, &dlt_raw, &dlt_len);
        if (dlg_err != INQ_VFS_OK || dlt_err != INQ_VFS_OK) {
            free(dlg_raw);
            free(dlt_raw);
            if (i + 1u < suffix_count &&
                (dlg_err == INQ_VFS_OK || dlg_err == INQ_VFS_ERR_NOT_FOUND) &&
                (dlt_err == INQ_VFS_OK || dlt_err == INQ_VFS_ERR_NOT_FOUND))
                continue;
            goto load_failed;
        }

        enum inq_fmt_err err = inq_dlg_parse_lang(dlg_raw, dlg_len, w->lang, &tree);
        free(dlg_raw);
        if (err != INQ_FMT_OK) {
            free(dlt_raw);
            goto load_failed;
        }
        err = inq_dlt_parse_lang(dlt_raw, dlt_len, w->lang, &strings);
        free(dlt_raw);
        if (err != INQ_FMT_OK)
            goto load_failed;
        loaded = true;
        break;
    }
    if (!loaded)
        goto load_failed;

    struct dlg_world_snapshot snap;
    if (!capture_dlg_snapshot(w, &snap))
        goto load_failed;
    /* Keep the previous dialogue assets alive until the new dialogue commits. */
    clear_dlg_history(d);
    clear_dlg_choices(d);
    free(d->choices);
    memset(d, 0, sizeof(*d));
    d->tree = tree;
    d->strings = strings;
    d->active = true;
    copy_slice(d->dlg_id, sizeof(d->dlg_id), dlg_id, strlen(dlg_id));
    const char *name = (display_name && display_name[0]) ? display_name : raw_dlg_id;
    copy_slice(d->npc_name, sizeof(d->npc_name), name, strlen(name));
    d->rng_state = ((uint32_t)(w->tick + 1u) * UINT32_C(2654435761)) | 1u;
    d->stack[0] = 0u;
    d->stack_depth = 1u;
    w->active_npc_index = npc_index;

    for (size_t i = 0u; i < d->tree.var_count; ++i) {
        const struct inq_dlg_var *var = &d->tree.vars[i];
        if (!has_script_var(w, d->dlg_id, var->name)) {
            if (!reserve_script_vars(w, 1u))
                goto action_failed;
            set_script_var(w, d->dlg_id, var->name, var->init_value);
        }
    }

    uint32_t reply = find_first_npc_reply(w, 0u, 0u);
    if (require_npc_reply && reply == INQ_DLG_NONE)
        goto action_failed;
    if (reply != INQ_DLG_NONE) {
        if (!enter_npc_node(w, reply, 0u, vw, vh))
            goto action_failed;
    } else {
        uint32_t entry = find_first_auto_root_player(w, 0u, 0u);
        if (entry == INQ_DLG_NONE) {
            if (!refresh_dlg_choices(w, 0u))
                goto action_failed;
        } else {
            d->stack[d->stack_depth++] = entry;
            bool end;
            size_t back;
            if (!exec_dlg_actions(w, d->tree.nodes[entry].action, vw, vh, &end, &back))
                goto action_failed;
            if (d->active) {
                if (end) {
                    inq_world_dialogue_close(w);
                } else {
                    reply = find_first_npc_reply(w, entry, 0u);
                    if (reply != INQ_DLG_NONE) {
                        if (!enter_npc_node(w, reply, back, vw, vh))
                            goto action_failed;
                    } else if (!refresh_dlg_choices(w, back)) {
                        goto action_failed;
                    }
                }
            }
        }
    }
    if (d->active) {
        w->pending_ui_action = INQ_WORLD_UI_DIALOGUE;
        inq_world_push_log(w, d->npc_name);
    } else if (npc_index >= 0 && w->active_npc_index == npc_index) {
        w->active_npc_index = -1;
    }
    inq_dlg_free(&snap.dlg.tree);
    inq_dlt_free(&snap.dlg.strings);
    free_dlg_snapshot(&snap);
    return true;

action_failed:
    inq_world_dialogue_close(w);
    restore_dlg_snapshot(w, &snap);
    free_dlg_snapshot(&snap);
    return false;

load_failed:
    inq_dlg_free(&tree);
    inq_dlt_free(&strings);
    return false;
}

bool inq_world_start_dialogue(struct inq_world *w, size_t npc_index, uint32_t vw, uint32_t vh)
{
    if (!w || !w->vfs || npc_index >= w->npc_count || npc_index > INT32_MAX)
        return false;
    const struct inq_world_npc *npc = &w->npcs[npc_index];
    const char *id = npc->dialogue[0] ? npc->dialogue : npc->id;
    const char *name = npc->vis_name[0] ? npc->vis_name : npc->id;
    return start_dialogue_by_id(w, id, name, (int32_t)npc_index, vw, vh, false);
}

bool inq_world_run_npc_dlg_event(struct inq_world *w, size_t npc_idx, enum inq_npc_dlg_event ev)
{
    if (!w || !w->vfs || npc_idx >= w->npc_count ||
        (unsigned)ev > INQ_NPC_EV_FRIENDATTACK)
        return false;
    const struct inq_world_npc *npc = &w->npcs[npc_idx];
    const char *id = npc->dialogue[0] ? npc->dialogue : npc->id;
    char key[48];
    if (!lower_copy_token(id, key, sizeof(key)))
        return false;
    struct npc_dialogue_actions *entry = w->npc_dialogue_actions;
    while (entry && strcmp(entry->dlg_id, key) != 0)
        entry = entry->next;
    if (!entry) {
        entry = calloc(1u, sizeof(*entry));
        if (!entry)
            return false;
        const char *suffixes[3];
        size_t count = 0u;
        suffixes[count++] = inq_player_class_dlg_suffix(w->player_class);
        if (w->player_class != INQ_CLASS_PRIEST) suffixes[count++] = "pri";
        if (w->player_class != INQ_CLASS_PALADIN) suffixes[count++] = "pal";
        bool loaded = false;
        for (size_t i = 0u; i < count * 2u; ++i) {
            char path[sizeof(key) + sizeof("local/dlg/_pal.dlg")];
            uint8_t *raw = NULL;
            size_t len = 0u;
            size_t suffix = i % count;
            if (i < count) {
                snprintf(path, sizeof(path), "local/dlg/%s_%s.dlt", key, suffixes[suffix]);
                if (!inq_vfs_exists(w->vfs, path))
                    continue;
            }
            snprintf(path, sizeof(path), "local/dlg/%s_%s.dlg", key, suffixes[suffix]);
            if (inq_vfs_read_alloc(w->vfs, path, &raw, &len) != INQ_VFS_OK)
                continue;
            loaded = inq_dlg_parse_lang(raw, len, w->lang, &entry->tree) == INQ_FMT_OK;
            free(raw);
            if (loaded) break;
        }
        if (!loaded) { free(entry); return false; }
        memcpy(entry->dlg_id, key, strlen(key) + 1u);
        entry->next = w->npc_dialogue_actions;
        w->npc_dialogue_actions = entry;
    }
    const char *action = ev == INQ_NPC_EV_KILLED ? entry->tree.killed :
        ev == INQ_NPC_EV_PKILLED ? entry->tree.pkilled : entry->tree.friendattack;
    if (!action || !*action)
        return true;
    for (size_t i = 0u; i < entry->tree.var_count; ++i) {
        const struct inq_dlg_var *var = &entry->tree.vars[i];
        if (!has_script_var(w, key, var->name) && !write_dlg_var(w, key, var->name, var->init_value))
            return false;
    }
    int32_t previous = w->active_npc_index;
    struct npc_dialogue_actions *previous_actions = w->running_npc_actions;
    uint32_t generation = w->level_gen;
    w->active_npc_index = (int32_t)npc_idx;
    w->running_npc_actions = entry;
    bool end;
    size_t back;
    bool ok = exec_dlg_actions(w, action, w->view_width, w->view_height, &end, &back);
    w->running_npc_actions = previous_actions;
    if (w->level_gen == generation && w->active_npc_index == (int32_t)npc_idx)
        w->active_npc_index = previous;
    return ok;
}

bool inq_world_start_object_dialogue(struct inq_world *w, const char *dlg_id,
                                     const char *display_name, uint32_t vw, uint32_t vh)
{
    if (!w || !w->vfs || !dlg_id || !dlg_id[0] ||
        strlen(dlg_id) >= sizeof(w->dlg.dlg_id) ||
        strchr(dlg_id, '/') || strchr(dlg_id, '\\') || strstr(dlg_id, ".."))
        return false;
    return start_dialogue_by_id(w, dlg_id,
                                (display_name && display_name[0]) ? display_name : dlg_id,
                                -1, vw, vh, false);
}

bool inq_world_dialogue_choose(struct inq_world *w, size_t choice_idx, uint32_t vw, uint32_t vh)
{
    if (!w || !w->dlg.active || choice_idx >= w->dlg.choice_count)
        return false;
    struct inq_world_dialogue *d = &w->dlg;
    const struct inq_world_dlg_choice *choice = &d->choices[choice_idx];
    if (choice->synthetic_close) {
        inq_world_dialogue_close(w);
        return true;
    }

    uint32_t node_idx = choice->node_idx;
    const char *action = d->tree.nodes[node_idx].action;
    struct dlg_world_snapshot snap;
    if (!capture_dlg_snapshot(w, &snap))
        return false;
    bool end;
    size_t back;
    if (!exec_dlg_actions(w, action, vw, vh, &end, &back))
        goto action_failed;
    if (d->active) {
        if (!push_dlg_line(d, true, choice->text))
            goto action_failed;
        if (end) {
            inq_world_dialogue_close(w);
        } else {
            uint32_t next_n = find_first_npc_reply(w, node_idx, 0u);
            if (next_n != INQ_DLG_NONE) {
                if (!enter_npc_node(w, next_n, back, vw, vh))
                    goto action_failed;
            } else {
                if (back == 0u)
                    push_dlg_node(d, node_idx);
                if (!refresh_dlg_choices(w, back))
                    goto action_failed;
            }
        }
    }
    free_dlg_snapshot(&snap);
    inq_world_push_audio_cue(w, INQ_SFX_DIALOG_CLICK, 0u, NULL);
    return true;

action_failed:
    restore_dlg_snapshot(w, &snap);
    inq_world_push_log(w, "Cannot apply dialogue action");
    free_dlg_snapshot(&snap);
    return false;
}

static const char *skip_script_statement(const char *p)
{
    size_t depth = 0u;
    while (*p) {
        const char *next = skip_script_comment(p);
        if (next != p) {
            p = next;
        } else if (*p == '"' || *p == '\'') {
            char quote = *p++;
            while (*p && *p != quote) {
                if (*p == '\\' && p[1])
                    ++p;
                ++p;
            }
            if (*p)
                ++p;
        } else if (*p == '(') {
            ++depth;
            ++p;
        } else if (depth == 0u && (*p == ')' || *p == ';' || *p == '\r' || *p == '\n')) {
            break;
        } else {
            if (*p == ')')
                --depth;
            ++p;
        }
    }
    return p;
}

static const char *script_stmt_end(const char *p)
{
    for (;;) {
        while (*p == ' ' || *p == '\t')
            ++p;
        const char *next = skip_script_comment(p);
        if (next == p)
            break;
        p = next;
    }
    return *p == '\0' || *p == ';' || *p == ')' || *p == '\r' || *p == '\n' ? p : NULL;
}

struct map_script_transfer { bool active; char level[64]; int32_t x, y; };

static const char *execute_script_block(struct inq_world *w, const char *p,
                                        bool execute, unsigned depth, int32_t *gold,
                                        size_t *assign_count, struct map_script_transfer *xfer)
{
    while (*(p = skip_script_space(p, true)) && *p != ')') {
        const char *arg = take_script_word(p, "if");
        if (arg != p) {
            if (depth >= 128u)
                return NULL;
            p = skip_script_space(arg, false);
            if (*p != '(')
                return NULL;
            const char *cond = p + 1;
            const char *end = skip_script_statement(cond);
            while (*end == '\r' || *end == '\n')
                end = skip_script_statement(end + 1);
            if (*end != ')')
                return NULL;

            size_t len = (size_t)(end - cond);
            char *cond_buf = malloc(len + 1u);
            if (!cond_buf)
                return NULL;
            copy_slice(cond_buf, len + 1u, cond, len);
            blank_dlg_comments(cond_buf);
            bool matches;
            bool valid = parse_dlg_cond(w, cond_buf, &matches);
            free(cond_buf);
            if (!valid)
                return NULL;

            p = skip_script_space(end + 1, false);
            p = skip_script_space(take_script_word(p, "then"), false);
            if (*p != '(')
                return NULL;
            p = execute_script_block(w, p + 1, execute && matches, depth + 1u, gold,
                                     assign_count, xfer);
            if (!p)
                return NULL;
            p = skip_script_space(p, true);
            arg = take_script_word(p, "else");
            if (arg != p) {
                p = skip_script_space(arg, false);
                if (*p != '(')
                    return NULL;
                p = execute_script_block(w, p + 1, execute && !matches, depth + 1u, gold,
                                         assign_count, xfer);
                if (!p)
                    return NULL;
            }
            continue;
        }

        char verb[sizeof(w->script_flags[0].name)] = "";
        arg = take_script_ident(p, verb, sizeof(verb));
        const char *args = script_stmt_end(arg);
        if (!args)
            args = skip_script_space(arg, false);
        const char *tail = NULL;
        int32_t value;
        char op = *args;
        if (arg != p && (op == '=' || ((op == '+' || op == '-') && args[1] == '='))) {
            const char *expr = skip_script_space(args + (op == '=' ? 1 : 2), false);
            int32_t lhs;
            if (!dlg_operand(w, &expr, &lhs))
                return NULL;
            int64_t val64 = lhs;
            for (;;) {
                const char *end = expr;
                expr = skip_script_space(expr, false);
                if (*expr != '+' && *expr != '-') {
                    expr = end;
                    break;
                }
                char sign = *expr++;
                expr = skip_script_space(expr, false);
                int32_t rhs;
                if (!dlg_operand(w, &expr, &rhs))
                    return NULL;
                val64 += sign == '+' ? (int64_t)rhs : -(int64_t)rhs;
            }
            if (!verb[0] || !(tail = script_stmt_end(expr)))
                return NULL;
            if (assign_count)
                ++*assign_count;
            if (execute) {
                if (op != '=') {
                    int32_t current = get_script_var(w, "", verb);
                    val64 = op == '+' ? current + val64 : current - val64;
                }
                if (!write_dlg_var(w, "", verb, clamp_dlg_value(val64)))
                    return NULL;
            }
            p = tail;
            continue;
        }

        if (args == arg && !isspace((unsigned char)*arg))
            args = "";
        if (strcmp(verb, "givemoney") == 0 || strcmp(verb, "addexp") == 0) {
            bool give_money = strcmp(verb, "givemoney") == 0;
            if (!isspace((unsigned char)*arg) || script_stmt_end(args) ||
                !dlg_integer(&args, &value) || !(tail = script_stmt_end(args)) ||
                (give_money && value <= 0))
                return NULL;
            if (execute && give_money) {
                w->gold = clamp_dlg_value((int64_t)w->gold + value);
                *gold = clamp_dlg_value((int64_t)*gold + value);
            } else if (execute) {
                inq_world_combat_gain_exp(w, value);
            }
        } else if (strcmp(verb, "getmoney") == 0) {
            if (!dlg_integer(&args, &value) || value < 0 || !(tail = script_stmt_end(args)))
                return NULL;
            if (execute) {
                if ((int64_t)w->gold < value)
                    return NULL;
                w->gold -= value;
            }
        } else if (strcmp(verb, "addskillpts") == 0) {
            if (!dlg_integer(&args, &value) || !(tail = script_stmt_end(args)))
                return NULL;
            if (assign_count)
                ++*assign_count;
            if (execute) {
                int64_t points = (int64_t)get_script_var(w, "$player", "skill_points") + value;
                if (!write_dlg_var(w, "$player", "skill_points", clamp_coord(points, 0, INT32_MAX)))
                    return NULL;
            }
        } else if (strcmp(verb, "addattribpts") == 0) {
            if (!dlg_integer(&args, &value) || !(tail = script_stmt_end(args)))
                return NULL;
            if (execute)
                w->stat_points = clamp_coord((int64_t)w->stat_points + value, 0, INT32_MAX);
        } else if (strcmp(verb, "heal") == 0) {
            tail = script_stmt_end(arg);
            bool full = tail != NULL;
            value = 0;
            if (!full &&
                (!dlg_integer(&args, &value) || !(tail = script_stmt_end(args))))
                return NULL;
            if (execute && (full || value >= 0)) {
                w->hp = full ? w->max_hp : clamp_coord((int64_t)w->hp + value, 0, w->max_hp);
                w->stamina = full ? w->max_stamina :
                    clamp_coord((int64_t)w->stamina + value, 0, w->max_stamina);
                w->mana = full ? w->max_mana :
                    clamp_coord((int64_t)w->mana + value, 0, w->max_mana);
            } else if (execute) {
                int32_t prev = w->hp;
                w->hp = clamp_coord((int64_t)w->hp + value, 0, w->max_hp);
                if (w->hp < prev)
                    inq_world_push_audio_cue(w, INQ_SFX_PLAYER_HURT, 0u, NULL);
            }
        } else if (strcmp(verb, "giverandomitem") == 0) {
            if (!dlg_integer(&args, &value) || !(tail = script_stmt_end(args)))
                return NULL;
            if (!execute) {
                if (assign_count)
                    ++*assign_count;
            } else {
                const uint64_t next_rng =
                    w->combat_rng * UINT64_C(6364136223846793005) + UINT64_C(1);
                if (w->has_itm_db && w->itm_db.count > 0u) {
                    size_t idx = (size_t)((next_rng >> 32) % w->itm_db.count);
                    if (!add_loot_inventory(w, w->itm_db.items[idx].name,
                                            w->itm_db.items[idx].vis_name, 1u, NULL))
                        return NULL;
                }
                w->combat_rng = next_rng;
            }
        } else if (strcmp(verb, "grpattack") == 0) {
            char group[64] = "";
            tail = script_stmt_end(arg);
            if (!tail) {
                args = take_script_arg_token(args, group, sizeof(group));
                if (!group[0] || !(tail = script_stmt_end(args)))
                    return NULL;
            }
            if (execute && group[0]) {
                for (size_t i = 0; i < w->npc_count; ++i) {
                    if (w->npcs[i].hp > 0 && npc_matches_script_id(&w->npcs[i], group))
                        w->npcs[i].hostile = true;
                }
            }
        } else if (strcmp(verb, "transferplayer") == 0) {
            char level[64], lvl_lower[64];
            int32_t x, y;
            args = take_script_arg_token(args, level, sizeof(level));
            if (!level[0] || !resolve_script_level(w, level, lvl_lower) ||
                !isspace((unsigned char)*args))
                return NULL;
            args = skip_script_space(args, false);
            if (!dlg_integer(&args, &x) || !isspace((unsigned char)*args))
                return NULL;
            args = skip_script_space(args, false);
            if (!dlg_integer(&args, &y) || !(tail = script_stmt_end(args)))
                return NULL;
            if (execute && w->has_level_gfx && !level_gfx_exists(w->vfs, lvl_lower))
                return NULL;
            if (execute && xfer) {
                xfer->active = true;
                copy_slice(xfer->level, sizeof(xfer->level), lvl_lower, strlen(lvl_lower));
                xfer->x = x;
                xfer->y = y;
            }
        } else if (strcmp(verb, "playsound") == 0) {
            char sound[sizeof(w->audio_cues[0].name)];
            args = take_script_arg_token(args, sound, sizeof(sound));
            if (!sound[0] || !(tail = script_stmt_end(args)))
                return NULL;
            if (execute)
                inq_world_push_audio_cue(w, INQ_SFX_SCRIPT_SOUND, 0u, sound);
        } else if (strcmp(verb, "open") == 0 || strcmp(verb, "close") == 0) {
            if (!script_open_object(w, args, strcmp(verb, "open") == 0, execute, &tail))
                return NULL;
        } else if (strcmp(verb, "start_im1_vozik") == 0) {
            if (!(tail = script_stmt_end(arg)) || !script_start_im1_vozik(w, execute))
                return NULL;
        } else if (strcmp(verb, "addbeing") == 0 || strcmp(verb, "addbeing_afriend") == 0 ||
                   strcmp(verb, "addbeing_pfriend") == 0) {
            if (!script_add_being(w, args, strcmp(verb, "addbeing") != 0, execute, &tail))
                return NULL;
        } else if (strcmp(verb, "kill") == 0) {
            if (!script_kill_npc(w, args, execute, &tail))
                return NULL;
        } else if (strcmp(verb, "transfer") == 0 || strcmp(verb, "transferkill") == 0) {
            if (!script_transfer_npc(w, args, strcmp(verb, "transferkill") == 0, execute, &tail))
                return NULL;
        } else if (strcmp(verb, "setquest") == 0 || strcmp(verb, "donequest") == 0 ||
                   strcmp(verb, "failquest") == 0) {
            char id[sizeof(w->quests[0].id)];
            args = take_script_arg_token(args, id, sizeof(id));
            if (!id[0] || !(tail = script_stmt_end(args)))
                return NULL;
            if (execute && !(strcmp(verb, "failquest") == 0 ? inq_world_fail_quest(w, id) :
                             update_dlg_quest(w, id, strcmp(verb, "donequest") == 0 ? 2u : 1u)))
                return NULL;
        } else if (strcmp(verb, "note") == 0) {
            char id[sizeof(w->notes[0].id)];
            args = take_script_arg_token(args, id, sizeof(id));
            if (!id[0] || !(tail = script_stmt_end(args)) || (execute && !script_add_note(w, id)))
                return NULL;
        } else if (strcmp(verb, "givenewitem") == 0) {
            char id[sizeof(w->inventory[0].item_id)];
            args = take_script_arg_token(args, id, sizeof(id));
            if (!id[0] || !(tail = script_stmt_end(args)) ||
                (execute && !give_script_item(w, id)))
                return NULL;
        } else {
            p = skip_script_statement(p);
            continue;
        }
        p = tail;
    }
    if (depth == 0u)
        return p;
    return *p == ')' ? p + 1 : NULL;
}

static bool execute_map_script(struct inq_world *w, const char *script, int32_t *out_gold_gained,
                               struct map_script_transfer *xfer)
{
    *out_gold_gained = 0;
    if (!script)
        return true;
    int32_t dry_gold = 0;
    size_t assign_count = 0u;
    const char *end = execute_script_block(w, script, false, 0u, &dry_gold, &assign_count, NULL);
    if (!end || *end != '\0')
        return false;
    struct dlg_world_snapshot snap;
    if (!capture_dlg_snapshot(w, &snap))
        return false;
    struct map_script_transfer local_xfer = {0};
    end = reserve_script_vars(w, assign_count) ?
          execute_script_block(w, script, true, 0u, out_gold_gained, NULL, &local_xfer) : NULL;
    if (!end || *end != '\0') {
        restore_dlg_snapshot(w, &snap);
        free_dlg_snapshot(&snap);
        *out_gold_gained = 0;
        return false;
    }
    if (xfer)
        *xfer = local_xfer;
    free_dlg_snapshot(&snap);
    return true;
}

static int award_ground_item(struct inq_world *w, struct inq_world_item *item,
                             bool *out_unidentified)
{
    if (out_unidentified)
        *out_unidentified = false;
    if (item->map_index != SIZE_MAX && !ensure_level_delta_slot(w, 0u, item->map_index))
        return -1;
    bool gold = slice_equal(item->item_id, strlen(item->item_id), "Zlato");
    if (gold) {
        int32_t amount = (int32_t)(item->count ? (uint32_t)item->count * 10u : 25u);
        w->gold = clamp_coord((int64_t)w->gold + amount, INT32_MIN, INT32_MAX);
    } else if (!add_loot_inventory(w, item->item_id, item->vis_name,
                                   item->count ? item->count : 1u, out_unidentified))
        return 0;
    item->collected = true;
    if (item->map_index != SIZE_MAX)
        record_level_delta(w, 0u, item->map_index, 1u);
    inq_world_push_audio_cue(w, gold ? INQ_SFX_GOLD_GAIN : INQ_SFX_ITEM_PICKUP, 0u, NULL);
    return gold ? 2 : 1;
}

bool inq_world_drop_npc_loot(struct inq_world *w, const struct inq_world_npc *npc)
{
    if (!w || !npc || npc->is_summon || npc->shop_type_mask != 0u || npc->shop_item_count == 0u)
        return true;

    static const int32_t offsets[8][2] = {
        {0, 0}, {14, 0}, {-14, 0}, {0, 14}, {0, -14}, {12, 12}, {-12, 12}, {12, -12}
    };
    size_t dropped = 0u;
    for (size_t i = 0u; i < npc->shop_item_count && w->ground_item_count < 2048u; ++i) {
        const char *id = npc->shop_items[i];
        if (!id[0])
            continue;
        if (w->ground_item_count >= w->ground_item_cap) {
            size_t cap = w->ground_item_cap >= 1024u ? 2048u : w->ground_item_cap * 2u;
            if (cap == 0u)
                cap = 32u;
            struct inq_world_item *items = realloc(w->ground_items, cap * sizeof(*items));
            if (!items)
                return false;
            w->ground_items = items;
            w->ground_item_cap = cap;
        }

        const int32_t *offset = offsets[dropped % 8u];
        struct inq_world_item *item = &w->ground_items[w->ground_item_count++];
        *item = (struct inq_world_item){ .map_index = SIZE_MAX, .count = 1u };
        item->x = clamp_coord((int64_t)npc->x + offset[0], INT32_MIN, INT32_MAX);
        item->y = clamp_coord((int64_t)npc->y + offset[1], INT32_MIN, INT32_MAX);
        if (w->world_max_x > w->world_min_x)
            item->x = clamp_coord(item->x, w->world_min_x, w->world_max_x);
        if (w->world_max_y > w->world_min_y)
            item->y = clamp_coord(item->y, w->world_min_y, w->world_max_y);
        copy_slice(item->item_id, sizeof(item->item_id), id, strlen(id));
        if (w->has_itm_db) {
            const struct inq_item_def *def = inq_itm_find(&w->itm_db, item->item_id);
            if (def && def->vis_name)
                copy_slice(item->vis_name, sizeof(item->vis_name),
                           def->vis_name, strlen(def->vis_name));
        }
        inq_world_push_float_text(w, item->x, item->y, INQ_FTXT_LOOT, 1,
                                  item->vis_name[0] ? item->vis_name : item->item_id);
        ++dropped;
    }
    return true;
}

static int32_t find_item_owner_container_xy(const struct inq_world *w, int32_t ix, int32_t iy)
{
    int32_t owner = -1;
    uint64_t best_dist_sq = UINT64_MAX;
    bool best_overflow = true;
    size_t best_map_index = SIZE_MAX;
    for (size_t i = 0; i < w->object_count; ++i) {
        const struct inq_world_object *obj = &w->objects[i];
        if (obj->kind != INQ_OBJ_CONTAINER)
            continue;
        int64_t dx = (int64_t)ix - obj->x;
        int64_t dy = (int64_t)iy - obj->y;
        int64_t adx = dx < 0 ? -dx : dx;
        int64_t ady = dy < 0 ? -dy : dy;
        int64_t rx = obj->search_radius_x > 384u ? (int64_t)obj->search_radius_x : 384;
        int64_t ry = obj->search_radius_y > 384u ? (int64_t)obj->search_radius_y : 384;
        if (!(within_radius(dx, dy, 384) || (adx <= rx && ady <= ry)))
            continue;
        uint64_t x_sq = (uint64_t)adx * (uint64_t)adx;
        uint64_t dist_sq = x_sq + (uint64_t)ady * (uint64_t)ady;
        bool overflow = dist_sq < x_sq;
        if (owner < 0 || overflow < best_overflow ||
            (overflow == best_overflow && (dist_sq < best_dist_sq ||
             (dist_sq == best_dist_sq && obj->map_index < best_map_index)))) {
            best_overflow = overflow;
            best_dist_sq = dist_sq;
            best_map_index = obj->map_index;
            owner = (int32_t)i;
        }
    }
    return owner;
}

static int32_t find_item_owner_container(const struct inq_world *w,
                                         const struct inq_world_item *item)
{
    return find_item_owner_container_xy(w, item->x, item->y);
}

int32_t inq_world_lockpick_skill(const struct inq_world *w)
{
    if (!w)
        return 0;
    if (has_script_var(w, "$skill", "lockpicking"))
        return clamp_coord(get_script_var(w, "$skill", "lockpicking"), 0, 100);
    if (w->player_class == INQ_CLASS_THIEF)
        return clamp_coord(6 + w->dex / 3 + (int64_t)w->level, 1, 100);
    return clamp_coord(w->dex / 4 + w->level / 2, 0, 100);
}

int32_t inq_world_trap_skill(const struct inq_world *w)
{
    if (!w)
        return 0;
    if (has_script_var(w, "$skill", "traps"))
        return clamp_coord(get_script_var(w, "$skill", "traps"), 0, 100);
    int64_t stats = (int64_t)w->dex + w->intel;
    if (w->player_class == INQ_CLASS_THIEF)
        return clamp_coord(6 + stats / 6 + w->level, 1, 100);
    return clamp_coord(stats / 8 + w->level / 2, 0, 100);
}

uint8_t inq_world_skill_mastery(int32_t rank)
{
    if (rank <= 0)
        return 0u;
    if (rank >= 16)
        return 4u;
    return (uint8_t)(1 + (rank - 1) / 5);
}

int32_t inq_world_smithing_skill(const struct inq_world *w)
{
    if (!w)
        return 0;
    if (has_script_var(w, "$skill", "smithing"))
        return clamp_coord(get_script_var(w, "$skill", "smithing"), 0, 50);
    if (w->player_class == INQ_CLASS_PALADIN)
        return clamp_coord(1 + w->con / 8 + (w->level > 1 ? (w->level - 1) / 2 : 0), 1, 50);
    return 0;
}

int32_t inq_world_identify_skill(const struct inq_world *w)
{
    if (!w)
        return 0;
    if (has_script_var(w, "$skill", "identification"))
        return clamp_coord(get_script_var(w, "$skill", "identification"), 0, 50);
    return clamp_coord(1 + w->intel / 6 + (w->level > 1 ? (w->level - 1) / 2 : 0), 1, 50);
}

int32_t inq_world_alchemy_skill(const struct inq_world *w)
{
    if (!w)
        return 0;
    if (has_script_var(w, "$skill", "alchemy"))
        return clamp_coord(get_script_var(w, "$skill", "alchemy"), 0, 50);
    if (w->player_class == INQ_CLASS_PRIEST)
        return clamp_coord(1 + ((int64_t)w->con + w->intel) / 10 +
                           (w->level > 1 ? (w->level - 1) / 2 : 0), 1, 50);
    return 0;
}

static int32_t thief_skill(const struct inq_world *w, const char *name)
{
    if (!w)
        return 0;
    if (has_script_var(w, "$skill", name))
        return clamp_coord(get_script_var(w, "$skill", name), 0, 50);
    if (w->player_class == INQ_CLASS_THIEF)
        return clamp_coord(1 + w->dex / 6 + (w->level > 1 ? (w->level - 1) / 2 : 0), 1, 50);
    return 0;
}

int32_t inq_world_ambush_skill(const struct inq_world *w)
{
    return thief_skill(w, "ambush");
}

int32_t inq_world_stealth_skill(const struct inq_world *w)
{
    return thief_skill(w, "stealth");
}

int32_t inq_world_stealing_skill(const struct inq_world *w)
{
    return thief_skill(w, "stealing");
}

int32_t inq_world_perception_skill(const struct inq_world *w)
{
    if (!w)
        return 0;
    int32_t bonus = (w->buff_keen_ticks > 0u ? 6 : 0) +
                    (w->buff_insight_ticks > 0u ? 6 : 0);
    if (has_script_var(w, "$skill", "perception"))
        return clamp_coord((int64_t)get_script_var(w, "$skill", "perception") + bonus, 0, 50);
    return clamp_coord(1 + (int64_t)w->intel / 6 + (w->level > 1 ? (w->level - 1) / 2 : 0) +
                       bonus, 1, 50);
}

static int32_t script_skill_rank(const struct inq_world *w, const char *key)
{
    return w && has_script_var(w, "$skill", key)
        ? clamp_coord(get_script_var(w, "$skill", key), 0, 50) : 0;
}

int32_t inq_world_melee_skill(const struct inq_world *w)
{
    return script_skill_rank(w, "melee");
}

int32_t inq_world_ranged_skill(const struct inq_world *w)
{
    return script_skill_rank(w, "ranged");
}

int32_t inq_world_eloquence_skill(const struct inq_world *w)
{
    return script_skill_rank(w, "eloquence");
}

int32_t inq_world_authority_skill(const struct inq_world *w)
{
    return script_skill_rank(w, "authority");
}

int32_t inq_world_mana_restore_skill(const struct inq_world *w)
{
    return script_skill_rank(w, "mana_restore");
}

int32_t inq_world_insight_skill(const struct inq_world *w)
{
    return script_skill_rank(w, "insight");
}

int32_t inq_world_armor_skill(const struct inq_world *w)
{
    return script_skill_rank(w, "armor");
}

int32_t inq_world_shield_skill(const struct inq_world *w)
{
    return script_skill_rank(w, "shield");
}

int32_t inq_world_sturdiness_skill(const struct inq_world *w)
{
    return script_skill_rank(w, "sturdiness");
}

int32_t inq_world_holy_protection_skill(const struct inq_world *w)
{
    return script_skill_rank(w, "holy_protection");
}

int32_t inq_world_enemy_estimation_skill(const struct inq_world *w)
{
    return script_skill_rank(w, "enemy_estimation");
}

int32_t inq_world_defense_skill(const struct inq_world *w)
{
    return script_skill_rank(w, "defense");
}

int32_t inq_world_divine_strike_skill(const struct inq_world *w)
{
    return script_skill_rank(w, "divine_strike");
}

int32_t inq_world_agility_skill(const struct inq_world *w)
{
    return script_skill_rank(w, "agility");
}

int32_t inq_world_magical_attack_skill(const struct inq_world *w)
{
    return script_skill_rank(w, "magical_attack");
}

int32_t inq_world_flagellant_skill(const struct inq_world *w)
{
    return script_skill_rank(w, "flagellant");
}

int32_t inq_world_holy_aura_skill(const struct inq_world *w)
{
    return script_skill_rank(w, "holy_aura");
}

int32_t inq_world_wisdom_skill(const struct inq_world *w)
{
    return script_skill_rank(w, "wisdom");
}

struct skill_entry {
    const char *key;
    const char *alias;
    enum inq_player_class player_class;
    const char *label;
};

static const struct skill_entry skill_entries[] = {
    { "melee", NULL, INQ_CLASS_COUNT, "Melee" },
    { "ranged", NULL, INQ_CLASS_COUNT, "Ranged" },
    { "armor", NULL, INQ_CLASS_COUNT, "Armor" },
    { "perception", NULL, INQ_CLASS_COUNT, "Perception" },
    { "identification", NULL, INQ_CLASS_COUNT, "Identify" },
    { "lockpicking", "thieving", INQ_CLASS_COUNT, "Lockpick" },
    { "traps", NULL, INQ_CLASS_COUNT, "Traps" },
    { "shield", NULL, INQ_CLASS_PALADIN, "Shield" },
    { "sturdiness", "persistence", INQ_CLASS_PALADIN, "Sturdiness" },
    { "holy_protection", NULL, INQ_CLASS_PALADIN, "Holy Prot" },
    { "enemy_estimation", NULL, INQ_CLASS_PALADIN, "Estimation" },
    { "divine_strike", NULL, INQ_CLASS_PALADIN, "Div Strike" },
    { "defense", NULL, INQ_CLASS_PALADIN, "Defense" },
    { "smithing", NULL, INQ_CLASS_PALADIN, "Smithing" },
    { "holy_aura", "saint", INQ_CLASS_PRIEST, "Holy Aura" },
    { "flagellant", "flagellantism", INQ_CLASS_PRIEST, "Flagellant" },
    { "authority", NULL, INQ_CLASS_PRIEST, "Authority" },
    { "wisdom", NULL, INQ_CLASS_PRIEST, "Wisdom" },
    { "alchemy", NULL, INQ_CLASS_PRIEST, "Alchemy" },
    { "mana_restore", NULL, INQ_CLASS_PRIEST, "Mana Regen" },
    { "insight", NULL, INQ_CLASS_PRIEST, "Insight" },
    { "eloquence", NULL, INQ_CLASS_THIEF, "Eloquence" },
    { "agility", "swiftness", INQ_CLASS_THIEF, "Agility" },
    { "ambush", NULL, INQ_CLASS_THIEF, "Ambush" },
    { "stealth", NULL, INQ_CLASS_THIEF, "Stealth" },
    { "stealing", NULL, INQ_CLASS_THIEF, "Stealing" },
    { "magical_attack", NULL, INQ_CLASS_THIEF, "Magic Atk" },
};

static bool skill_entry_matches_class(const struct skill_entry *entry, const struct inq_world *w)
{
    return w && (entry->player_class == INQ_CLASS_COUNT || entry->player_class == w->player_class);
}

size_t inq_world_class_skill_count(const struct inq_world *w)
{
    size_t count = 0u;
    if (!w)
        return 0u;
    for (size_t i = 0u; i < sizeof(skill_entries) / sizeof(skill_entries[0]); ++i) {
        if (skill_entry_matches_class(&skill_entries[i], w))
            ++count;
    }
    return count;
}

static const struct skill_entry *class_skill_entry_at(const struct inq_world *w, size_t index)
{
    if (!w)
        return NULL;
    for (size_t i = 0u; i < sizeof(skill_entries) / sizeof(skill_entries[0]); ++i) {
        const struct skill_entry *entry = &skill_entries[i];
        if (skill_entry_matches_class(entry, w)) {
            if (index == 0u)
                return entry;
            --index;
        }
    }
    return NULL;
}

const char *inq_world_class_skill_key(const struct inq_world *w, size_t index)
{
    const struct skill_entry *entry = class_skill_entry_at(w, index);
    return entry ? entry->key : NULL;
}

const char *inq_world_class_skill_label(const struct inq_world *w, size_t index)
{
    const struct skill_entry *entry = class_skill_entry_at(w, index);
    return entry ? entry->label : NULL;
}

static const struct skill_entry *find_skill_entry(const char *name)
{
    if (!name)
        return NULL;
    for (size_t i = 0u; i < sizeof(skill_entries) / sizeof(skill_entries[0]); ++i) {
        const struct skill_entry *entry = &skill_entries[i];
        if (eq_ascii_ci(name, entry->key) || (entry->alias && eq_ascii_ci(name, entry->alias)))
            return entry;
    }
    return NULL;
}

int32_t inq_world_skill_rank(const struct inq_world *w, const char *skill_name)
{
    const struct skill_entry *entry = find_skill_entry(skill_name);
    return entry ? script_skill_rank(w, entry->key) : 0;
}

int32_t inq_world_skill_upgrade_cost(int32_t current_rank)
{
    return current_rank < 0 || current_rank >= 20 ? 0 : 1 + current_rank / 5;
}

bool inq_world_add_skill_points(struct inq_world *w, int32_t delta)
{
    if (!w)
        return false;
    const int64_t points = (int64_t)get_script_var(w, "$player", "skill_points") + delta;
    return write_dlg_var(w, "$player", "skill_points", clamp_coord(points, 0, INT32_MAX));
}

bool inq_world_spend_skill(struct inq_world *w, const char *skill_name)
{
    if (!w || w->hp <= 0)
        return false;
    const struct skill_entry *entry = find_skill_entry(skill_name);
    if (!entry || !skill_entry_matches_class(entry, w))
        return false;

    const int32_t rank = script_skill_rank(w, entry->key);
    const int32_t cost = inq_world_skill_upgrade_cost(rank);
    if (cost <= 0 || inq_world_skill_points(w) < cost || !reserve_script_vars(w, 2u))
        return false;

    (void)inq_world_add_skill_points(w, -cost);
    (void)write_dlg_var(w, "$skill", entry->key, rank + 1);
    if (strcmp(entry->key, "sturdiness") == 0) {
        w->max_hp = clamp_coord((int64_t)w->max_hp + 8, 0, INT32_MAX);
        w->hp = clamp_coord((int64_t)w->hp + 8, 0, w->max_hp);
        if (rank == 10) {
            w->max_stamina = clamp_coord((int64_t)w->max_stamina + 5, 0, INT32_MAX);
            w->stamina = clamp_coord((int64_t)w->stamina + 5, 0, w->max_stamina);
        }
    }
    inq_world_push_audio_cue(w, INQ_SFX_STAT_SPEND, 0u, NULL);
    return true;
}

bool inq_world_spend_class_skill(struct inq_world *w, size_t index)
{
    const char *key = inq_world_class_skill_key(w, index);
    return key && inq_world_spend_skill(w, key);
}

uint8_t inq_world_player_rank_tier(const struct inq_world *w)
{
    if (!w)
        return 0u;
    int32_t tier = get_script_var(w, "$player", "rank");
    if (tier < 1 || tier > 4)
        tier = w->level < 10 ? 1 : (w->level < 20 ? 2 : (w->level < 30 ? 3 : 4));
    return (uint8_t)tier;
}

bool inq_world_set_player_rank_tier(struct inq_world *w, uint8_t tier)
{
    return w && write_dlg_var(w, "$player", "rank", clamp_coord(tier, 1, 4));
}

const char *inq_world_player_rank_title(const struct inq_world *w)
{
    static const char *const suffixes[INQ_CLASS_COUNT] = {
        [INQ_CLASS_PALADIN] = "pal", [INQ_CLASS_PRIEST] = "pri", [INQ_CLASS_THIEF] = "thi"
    };
    static const char *const titles[INQ_CLASS_COUNT][4] = {
        [INQ_CLASS_PALADIN] = { "Knight", "Commander", "Master", "Seneschal" },
        [INQ_CLASS_PRIEST] = { "Investigator", "Prosecutor", "Judge", "Curial Inquisitor" },
        [INQ_CLASS_THIEF] = { "Squire", "Baron", "Duke", "Grand Duke" }
    };
    if (!w)
        return "";

    const enum inq_player_class cls = (unsigned)w->player_class < INQ_CLASS_COUNT
        ? w->player_class : INQ_CLASS_PALADIN;
    uint8_t tier = inq_world_player_rank_tier(w);
    char key[sizeof("rank1_pal")];
    (void)snprintf(key, sizeof key, "rank%d_%s", (int)tier, suffixes[cls]);
    return inq_world_ui_text(w, key, titles[cls][tier - 1]);
}

bool inq_world_has_note(const struct inq_world *w, const char *note_id)
{
    return w && note_id && note_id[0] && has_note_entry(w, note_id);
}

int32_t inq_world_inquisition_evidence_count(const struct inq_world *w)
{
    if (!w)
        return 0;
    return w->note_count > INT32_MAX ? INT32_MAX : (int32_t)w->note_count;
}

int32_t inq_world_inquisition_torture_count(const struct inq_world *w)
{
    return w ? get_script_var(w, "$muc", "tortures") : 0;
}

int32_t inq_world_inquisition_execution_count(const struct inq_world *w)
{
    return w ? get_script_var(w, "$muc", "executions") : 0;
}

bool inq_world_inquisition_session_active(const struct inq_world *w)
{
    return w && (get_script_var(w, "", "_PraveSeMuci") != 0 ||
                 get_script_var(w, "", "_PraveSeMuciG") != 0 ||
                 get_script_var(w, "", "_PraveSeMuciA") != 0);
}

uint8_t inq_world_combat_stance(const struct inq_world *w)
{
    return w ? w->combat_stance : 0u;
}

const char *inq_world_combat_stance_label(uint8_t stance)
{
    static const char *const labels[] = { "Balanced", "Aggressive", "Defensive" };
    return labels[stance <= 2u ? stance : 0u];
}

bool inq_world_set_combat_stance(struct inq_world *w, uint8_t stance)
{
    if (!w || stance > 2u)
        return false;
    w->combat_stance = stance;
    inq_world_push_log(w, inq_world_combat_stance_label(stance));
    return true;
}

bool inq_world_cycle_combat_stance(struct inq_world *w)
{
    return inq_world_set_combat_stance(w, (uint8_t)((inq_world_combat_stance(w) + 1u) % 3u));
}

bool inq_world_toggle_run_mode(struct inq_world *w)
{
    if (!w)
        return false;
    if (!w->run_mode && (w->exhausted || w->stamina <= 0)) {
        inq_world_push_log(w, inq_world_ui_text(w, "InsuffStamina", "Not enough Stamina"));
        return false;
    }
    w->run_mode = !w->run_mode;
    inq_world_push_log(w, w->run_mode ? "Run mode" : "Walk mode");
    return true;
}

bool inq_world_toggle_attack_mode(struct inq_world *w)
{
    if (!w)
        return false;
    w->attack_mode = !w->attack_mode;
    inq_world_push_log(w, w->attack_mode ? "Attack mode ON" : "Attack mode OFF");
    return true;
}

bool inq_world_activate_combat_skill(struct inq_world *w, uint8_t skill_kind)
{
    if (!w || w->dlg.active || w->hp <= 0)
        return false;

    const char *label;
    if (skill_kind == 0u) {
        const int32_t rank = inq_world_defense_skill(w);
        if (w->player_class != INQ_CLASS_PALADIN || rank < 1 || w->stamina < 12)
            return false;
        const uint8_t m = inq_world_skill_mastery(rank);
        w->stamina -= 12;
        w->defense_skill_ticks = (uint16_t)(180u + m * 60u);
        label = "Defense active";
    } else if (skill_kind == 1u) {
        int32_t rank = 0;
        if (w->player_class == INQ_CLASS_PALADIN)
            rank = inq_world_divine_strike_skill(w);
        else if (w->player_class == INQ_CLASS_THIEF)
            rank = inq_world_magical_attack_skill(w);
        if (rank < 1 || w->stamina < 10)
            return false;
        const uint8_t m = inq_world_skill_mastery(rank);
        w->stamina -= 10;
        w->divine_strike_ticks = (uint16_t)(150u + m * 45u);
        label = "Combat strike charged";
    } else {
        return false;
    }

    if (w->stamina == 0) {
        w->exhausted = true;
        w->run_mode = false;
    }
    inq_world_push_log(w, label);
    return true;
}

bool inq_world_is_stealth_active(const struct inq_world *w)
{
    return w && w->stealth_active && w->hp > 0;
}

static const int32_t npc_facing_x[8] = { -1, -1, 0, 1, 1, 1, 0, -1 };
static const int32_t npc_facing_y[8] = { 0, -1, -1, -1, 0, 1, 1, 1 };

bool inq_world_is_behind_npc(const struct inq_world *w, const struct inq_world_npc *npc)
{
    if (!w || !npc)
        return false;
    const int64_t dx = (int64_t)w->player_x - npc->x;
    const int64_t dy = (int64_t)w->player_y - npc->y;
    const unsigned dir = npc->dir & 7u;
    return (dx != 0 || dy != 0) && dx * npc_facing_x[dir] + dy * npc_facing_y[dir] < 0;
}

void inq_world_break_stealth(struct inq_world *w, bool detected)
{
    if (!w || !w->stealth_active)
        return;
    w->stealth_active = false;
    w->stealth_ticks = 0u;
    if (detected)
        inq_world_push_log(w, inq_world_ui_text(w, "Discreet_Discovered", "You were detected!"));
}

static bool npc_in_vis_cone(const struct inq_world_npc *npc, int64_t dx, int64_t dy)
{
    const int32_t angle = npc->vis_angle > 0 ? clamp_coord(npc->vis_angle, 1, 360) : 180;
    if (angle >= 360 || (dx == 0 && dy == 0))
        return true;
    while (llabs(dx) > 4096 || llabs(dy) > 4096) {
        dx /= 2;
        dy /= 2;
    }
    const unsigned dir = npc->dir & 7u;
    const int64_t dot = dx * npc_facing_x[dir] + dy * npc_facing_y[dir];
    if (angle == 180)
        return dot >= 0;

    static const int32_t cos_q12[10] = { 4096, 4034, 3849, 3547, 3138, 2633, 2048, 1401, 711, 0 };
    const int32_t a = angle < 180 ? angle : 360 - angle;
    const int32_t idx = a / 20;
    const int32_t rem = a % 20;
    const int64_t c = cos_q12[idx] + ((int64_t)cos_q12[idx + 1] - cos_q12[idx]) * rem / 20;
    const uint64_t d_sq = (uint64_t)(dx * dx + dy * dy);
    const uint64_t f_sq = (dir & 1u) ? 2u : 1u;
    const uint64_t lhs = (uint64_t)(dot * dot) * UINT64_C(16777216);
    const uint64_t rhs = (uint64_t)(c * c) * d_sq * f_sq;
    return angle < 180 ? (dot >= 0 && lhs >= rhs) : (dot >= 0 || lhs <= rhs);
}

bool inq_world_npc_can_detect_player(const struct inq_world *w, const struct inq_world_npc *npc)
{
    if (!w || !npc || npc->dead || w->hp <= 0)
        return false;
    const int64_t dx = (int64_t)w->player_x - npc->x;
    const int64_t dy = (int64_t)w->player_y - npc->y;
    const int32_t vis = npc->vis_range > 0 ? npc->vis_range : 320;
    if (!w->stealth_active)
        return within_radius(dx, dy, vis);
    if (!npc_in_vis_cone(npc, dx, dy))
        return false;

    const int32_t skill = inq_world_stealth_skill(w);
    const bool behind = inq_world_is_behind_npc(w, npc);
    const int32_t pct = clamp_coord(75 - skill * 3 - (behind ? 30 : 0) +
                                   (int32_t)npc->skill_perception * 2, 20, 100);
    const int32_t eff_vis = clamp_coord((int64_t)vis * pct / 100, 48, vis);
    return within_radius(dx, dy, eff_vis) &&
           world_segment_walkable(w, npc->x, npc->y, w->player_x, w->player_y, -1);
}

bool inq_world_toggle_stealth(struct inq_world *w)
{
    if (!w || w->hp <= 0 || w->dlg.active)
        return false;
    if (w->stealth_active) {
        inq_world_break_stealth(w, false);
        inq_world_push_log(w, "Left stealth");
        return true;
    }

    const int32_t skill = inq_world_stealth_skill(w);
    if (skill < 1) {
        inq_world_push_log(w, "Stealth skill too low");
        return false;
    }
    const uint8_t m = inq_world_skill_mastery(skill);
    const int32_t init_cost = clamp_coord(10 - 2 * ((int32_t)m - 1), 4, 10);
    if (w->stamina < init_cost) {
        inq_world_push_log(w, inq_world_ui_text(w, "InsuffStamina", "Not enough Stamina"));
        return false;
    }
    if (m < 3u) {
        for (size_t i = 0u; i < w->npc_count; ++i) {
            const struct inq_world_npc *npc = &w->npcs[i];
            if (!npc->dead && npc->hostile && npc->combat_state == INQ_NPC_CHASE &&
                within_radius((int64_t)w->player_x - npc->x, (int64_t)w->player_y - npc->y, 120)) {
                inq_world_push_log(w, inq_world_ui_text(w, "Discreet_Discovered", "You were detected!"));
                return false;
            }
        }
    }

    w->stamina -= init_cost;
    w->stealth_active = true;
    w->stealth_ticks = (uint16_t)(300u + 150u * m);
    inq_world_push_audio_cue(w, INQ_SFX_DIALOG_CLICK, 0u, NULL);
    inq_world_push_log(w, "Entered stealth");
    return true;
}

bool inq_world_can_pickpocket_npc(const struct inq_world *w, size_t npc_index)
{
    if (!w || w->hp <= 0 || w->dlg.active || npc_index >= w->npc_count)
        return false;
    const struct inq_world_npc *npc = &w->npcs[npc_index];
    return !npc->dead && !npc->hostile && inq_world_stealing_skill(w) >= 1 &&
           within_radius((int64_t)npc->x - w->player_x, (int64_t)npc->y - w->player_y, 88) &&
           world_segment_walkable(w, w->player_x, w->player_y, npc->x, npc->y, -1);
}

bool inq_world_pickpocket_npc(struct inq_world *w, size_t npc_index)
{
    if (!w || w->hp <= 0 || w->dlg.active || npc_index >= w->npc_count)
        return false;
    struct inq_world_npc *npc = &w->npcs[npc_index];
    if (npc->dead || npc->hostile ||
        !within_radius((int64_t)npc->x - w->player_x, (int64_t)npc->y - w->player_y, 88) ||
        !world_segment_walkable(w, w->player_x, w->player_y, npc->x, npc->y, -1))
        return false;

    const int32_t skill = inq_world_stealing_skill(w);
    if (skill < 1) {
        inq_world_push_log(w, "Stealing skill too low");
        return false;
    }

    char pk_scope[sizeof w->script_flags[0].scope];
    char npc_key[sizeof w->script_flags[0].name];
    if (!format_level_scope(pk_scope, "$pk:", w->level_name))
        return false;
    if (npc->map_index != SIZE_MAX) {
        (void)snprintf(npc_key, sizeof npc_key, "n%zu", npc->map_index);
    } else if (!lower_copy_token(npc->id, npc_key, sizeof npc_key)) {
        return false;
    }
    const bool robbed = has_script_var(w, pk_scope, npc_key) &&
                        get_script_var(w, pk_scope, npc_key) > 0;
    const char *pocket_item = NULL;
    for (size_t i = 0u; i < npc->shop_item_count; ++i) {
        if (npc->shop_items[i][0] && !eq_ascii_ci(npc->shop_items[i], "Zlato")) {
            pocket_item = npc->shop_items[i];
            break;
        }
    }
    const bool has_gold = npc->max_money > 0;
    if (robbed || (!pocket_item && !has_gold)) {
        inq_world_push_log(w, inq_world_ui_text(w, "Steal_Nothing", "Nothing to steal"));
        return false;
    }

    const bool take_item = pocket_item &&
                           trade_stock_fits(w, trade_inventory_slot(w, pocket_item), false);
    if (pocket_item && !take_item && !has_gold) {
        inq_world_push_log(w, "Inventory full");
        return false;
    }
    if (w->stamina < 6) {
        inq_world_push_log(w, inq_world_ui_text(w, "InsuffStamina", "Not enough Stamina"));
        return false;
    }
    if (!reserve_script_vars(w, 2u))
        return false;

    w->stamina -= 6;
    const int32_t success_pct = clamp_coord(35 + skill * 4 + w->dex / 2 +
                                           (w->stealth_active ? 20 : 0) +
                                           (inq_world_is_behind_npc(w, npc) ? 15 : 0) -
                                           (int32_t)npc->skill_perception * 2 -
                                           (int64_t)npc->level * 2, 10, 95);
    if ((world_next_combat_rng(w) % 100u) < (uint64_t)success_pct) {
        char line[64];
        if (take_item) {
            const struct inq_item_def *def = w->has_itm_db ? inq_itm_find(&w->itm_db, pocket_item) : NULL;
            const char *label = def && def->vis_name && def->vis_name[0] ? def->vis_name : pocket_item;
            if (!inq_world_add_inventory(w, pocket_item, label, 1u)) {
                inq_world_push_log(w, "Inventory full");
                return false;
            }
            (void)snprintf(line, sizeof line, "Stole %.48s", label);
        } else {
            const int32_t max_g = npc->max_money;
            const int32_t min_g = clamp_coord(npc->min_money, 1, max_g);
            const int32_t gold = min_g + (int32_t)(world_next_combat_rng(w) %
                                                  (uint64_t)((int64_t)max_g - min_g + 1));
            w->gold = clamp_coord((int64_t)w->gold + gold, 0, INT32_MAX);
            (void)snprintf(line, sizeof line, "Stole %" PRId32 " gp", gold);
        }
        (void)write_dlg_var(w, pk_scope, npc_key, 1);
        inq_world_push_log(w, line);
        inq_world_push_audio_cue(w, INQ_SFX_GOLD_GAIN, 0u, NULL);
        return true;
    }

    const uint8_t m = inq_world_skill_mastery(skill);
    const int32_t avoid_pct = clamp_coord(15 + (int32_t)m * 15 + skill +
                                         (w->stealth_active ? 20 : 0) -
                                         (int32_t)npc->skill_perception * 2, 5, 85);
    if ((world_next_combat_rng(w) % 100u) < (uint64_t)avoid_pct) {
        inq_world_push_log(w, inq_world_ui_text(w, "Steal_Fail_Good",
                                              "Theft unsuccessful but not discovered"));
        return false;
    }

    inq_world_break_stealth(w, true);
    w->reputation = clamp_coord((int64_t)w->reputation - 5, -100, 100);
    npc->dir = chr_dir_from_delta((int64_t)w->player_x - npc->x, (int64_t)w->player_y - npc->y);
    inq_world_combat_set_hostile(w, npc_index, true);
    inq_world_push_log(w, inq_world_ui_text(w, "Steal_Fail_Bad", "Theft discovered"));
    return false;
}

bool inq_world_set_skill(struct inq_world *w, const char *skill_name, int32_t rank)
{
    if (!w || !skill_name || !skill_name[0])
        return false;
    char key[sizeof(w->script_flags[0].name)];
    if (!lower_copy_token(skill_name, key, sizeof key))
        return false;
    return write_dlg_var(w, "$skill", key, clamp_coord(rank, 0, 50));
}

static void clear_object_trap_state(struct inq_world *w, struct inq_world_object *obj)
{
    if (obj->kind == INQ_OBJ_DOOR || obj->kind == INQ_OBJ_CONTAINER) {
        const bool door = obj->kind == INQ_OBJ_DOOR;
        (void)merge_level_delta_bits(
            w, door ? 1u : 2u, obj->map_index,
            door ? INQ_DOOR_DELTA_TRAP_CLEARED : INQ_CONT_DELTA_TRAP_CLEARED, 0u);
    }

    char scope[sizeof(w->script_flags[0].scope)], key[sizeof(w->script_flags[0].name)];
    if (format_level_scope(scope, "$trap:", w->level_name) &&
        lower_copy_token(obj->name, key, sizeof(key)))
        (void)write_dlg_var(w, scope, key, 0);
    obj->trapped = false;
}

bool inq_world_unlock_object(struct inq_world *w, size_t obj_idx, bool open_door)
{
    if (!w || obj_idx >= w->object_count)
        return false;

    struct inq_world_object *obj = &w->objects[obj_idx];
    if (obj->kind == INQ_OBJ_DOOR) {
        uint8_t bits = INQ_DOOR_DELTA_UNLOCKED | (open_door ? INQ_DOOR_DELTA_OPEN : 0u);
        if (!merge_level_delta_bits(w, 1u, obj->map_index, bits, 0u))
            return false;
        if (open_door)
            obj->opened = true;
    } else if (obj->kind == INQ_OBJ_CONTAINER) {
        if (!merge_level_delta_bits(w, 2u, obj->map_index, INQ_CONT_DELTA_UNLOCKED, 0u))
            return false;
    }
    obj->locked = false;
    return true;
}

static void apply_object_trap_trigger(struct inq_world *w, struct inq_world_object *obj)
{
    clear_object_trap_state(w, obj);
    int32_t base_damage = obj->trap_damage > 0 ? obj->trap_damage : 25;
    enum inq_damage_type dmg_type = obj->trap_kind < INQ_DMG_TYPE_COUNT
        ? (enum inq_damage_type)obj->trap_kind : INQ_DMG_PHYSICAL;
    int32_t damage = inq_world_combat_damage_player(w, base_damage, dmg_type, false, obj->map_index);
    char line[INQ_WORLD_LOG_LINE_MAX];
    snprintf(line, sizeof(line), "Trap triggered! Took %" PRId32 " damage", damage);
    inq_world_push_log(w, line);

    if (!obj->trap_alarm)
        return;
    for (size_t i = 0; i < w->npc_count; ++i) {
        const struct inq_world_npc *npc = &w->npcs[i];
        if (!npc->dead && within_radius((int64_t)npc->x - obj->x, (int64_t)npc->y - obj->y, 400))
            inq_world_combat_set_hostile(w, i, true);
    }
}

static int32_t object_trap_difficulty(const struct inq_world_object *obj)
{
    return obj->trap_difficulty > 0u ? (int32_t)obj->trap_difficulty : 10;
}

static void disarm_object_trap(struct inq_world *w, struct inq_world_object *obj, int32_t diff)
{
    clear_object_trap_state(w, obj);
    inq_world_combat_gain_exp(w, diff * 5);
    inq_world_push_log(w, "Disarmed trap");
}

bool inq_world_disarm_object_trap(struct inq_world *w, size_t obj_idx)
{
    if (!w || obj_idx >= w->object_count || !w->objects[obj_idx].trapped)
        return false;

    struct inq_world_object *obj = &w->objects[obj_idx];
    int32_t diff = object_trap_difficulty(obj);
    if (inq_world_trap_skill(w) + 4 >= diff) {
        disarm_object_trap(w, obj, diff);
        return true;
    }
    apply_object_trap_trigger(w, obj);
    return false;
}

static bool can_pick_object_lock(struct inq_world *w, int32_t diff)
{
    int32_t skill = inq_world_lockpick_skill(w);
    if (skill >= diff)
        return true;
    if (skill + 4 < diff)
        return false;

    struct inq_rng rng = { .state = w->combat_rng };
    int32_t bonus = (int32_t)inq_rng_range_u32(&rng, 5u);
    w->combat_rng = rng.state;
    return skill + bonus >= diff;
}

static bool try_unlock_object(struct inq_world *w, struct inq_world_object *obj)
{
    if (!obj->locked)
        return true;

    bool unlocked = false;
    if (obj->key_id != 0u) {
        char key[sizeof("Klic65535")];
        snprintf(key, sizeof(key), "Klic%03u", (unsigned)obj->key_id);
        unlocked = has_inventory_item(w, key);
    } else if (!obj->script_locked && obj->lock_difficulty > 0u) {
        unlocked = can_pick_object_lock(w, obj->lock_difficulty);
    }
    if (!unlocked) {
        inq_world_push_log(w, "Locked");
        return false;
    }

    bool door = obj->kind == INQ_OBJ_DOOR;
    if (!merge_level_delta_bits(w, door ? 1u : 2u, obj->map_index,
                                door ? INQ_DOOR_DELTA_UNLOCKED : INQ_CONT_DELTA_UNLOCKED, 0u))
        return false;
    obj->locked = false;
    return true;
}

static bool resolve_object_trap_on_open(struct inq_world *w, struct inq_world_object *obj)
{
    if (!obj->trapped)
        return true;
    int32_t diff = object_trap_difficulty(obj);
    if (inq_world_trap_skill(w) >= diff) {
        disarm_object_trap(w, obj, diff);
        return true;
    }
    apply_object_trap_trigger(w, obj);
    return w->hp > 0;
}

static bool try_bash_locked_object(struct inq_world *w, struct inq_world_object *obj)
{
    if (!w->attack_mode || (obj->kind != INQ_OBJ_DOOR && obj->kind != INQ_OBJ_CONTAINER) ||
        !obj->locked || obj->script_locked)
        return false;
    if (w->stamina < 4) {
        inq_world_push_log(w, inq_world_ui_text(w, "InsuffStamina", "Not enough Stamina"));
        return false;
    }

    w->stamina -= 4;
    if (w->stamina == 0) {
        w->exhausted = true;
        w->run_mode = false;
    }
    inq_world_push_audio_cue(w, INQ_SFX_MELEE_SWING, 0u, NULL);
    (void)inq_world_wear_equip_slot(w, INQ_EQUIP_WEAPON, 1);

    const int32_t diff = obj->lock_difficulty > 0u ? (int32_t)obj->lock_difficulty : 3;
    const int64_t power = (int64_t)w->str + (int64_t)inq_world_melee_skill(w) * 2;
    if (power >= (int64_t)diff * 4) {
        const bool door = obj->kind == INQ_OBJ_DOOR;
        if (!merge_level_delta_bits(w, door ? 1u : 2u, obj->map_index,
                                    door ? INQ_DOOR_DELTA_UNLOCKED : INQ_CONT_DELTA_UNLOCKED, 0u))
            return false;
        obj->locked = false;
        inq_world_push_log(w, "Shattered lock!");
        return true;
    }
    inq_world_push_log(w, "Lock held!");
    return false;
}

static const struct inq_map_script *find_map_script_for_object(
    const struct inq_world *w, const struct inq_world_object *obj)
{
    const struct inq_map_script *name_match = NULL;
    for (size_t s = 0; s < w->level_map.script_count; ++s) {
        const struct inq_map_script *script = &w->level_map.scripts[s];
        if (obj->script_tag[0] && eq_ascii_ci(script->name, obj->script_tag))
            return script;
        if (obj->kind != INQ_OBJ_PORTAL && !name_match && eq_ascii_ci(script->name, obj->name))
            name_match = script;
    }
    return name_match;
}

static bool map_script_is_reusable(const char *utf8)
{
    if (strpbrk(utf8, "<>"))
        return true;
    for (const char *p = strstr(utf8, "heal"); p; p = strstr(p + 4, "heal")) {
        if ((p == utf8 || !script_word_char(p[-1])) && !script_word_char(p[4]))
            return true;
    }
    return false;
}

static bool interact_with_object(struct inq_world *w, struct inq_world_object *obj,
                                 uint32_t vw, uint32_t vh)
{
    char line[INQ_WORLD_LOG_LINE_MAX];
    switch (obj->kind) {
    case INQ_OBJ_WORLDMAP:
        w->map_mode = 1u;
        w->pending_ui_action = INQ_WORLD_UI_MAP;
        break;
    case INQ_OBJ_PORTAL: {
        const struct inq_map_script *script = find_map_script_for_object(w, obj);
        struct map_script_transfer xfer = {0};
        if (script) {
            int32_t amount = 0;
            bool ok = execute_map_script(w, script->utf8, &amount, &xfer);
            if (!ok || (!xfer.active && !obj->opened)) {
                inq_world_push_log(w, "Way is blocked");
                break;
            }
        }
        const char *level = xfer.active ? xfer.level : obj->dst_level;
        int32_t x = xfer.active ? xfer.x : obj->dst_x;
        int32_t y = xfer.active ? xfer.y : obj->dst_y;
        if (inq_world_change_level(w, level, true, x, y, vw, vh)) {
            snprintf(line, sizeof(line), "Entered %s", w->level_name);
            inq_world_push_log(w, line);
            return true;
        }
        inq_world_push_log(w, "Cannot travel there");
        break;
    }
    case INQ_OBJ_DIALOGUE: {
        if (!inq_world_object_is_active(w, obj))
            break;
        char prev_level[sizeof(w->level_name)];
        memcpy(prev_level, w->level_name, sizeof(prev_level));
        const char *slash = strchr(obj->name, '\\');
        const char *label = (slash && slash[1]) ? slash + 1 :
                            (obj->name[0] ? obj->name : obj->dlg_id);
        (void)inq_world_start_object_dialogue(w, obj->dlg_id, label, vw, vh);
        return strcmp(w->level_name, prev_level) != 0;
    }
    case INQ_OBJ_DOOR: {
        if (w->attack_mode && obj->locked && !obj->script_locked &&
            !try_bash_locked_object(w, obj))
            break;
        if (!try_unlock_object(w, obj))
            break;
        bool opened = !obj->opened;
        if (opened && !resolve_object_trap_on_open(w, obj))
            return false;
        if (!merge_level_delta_bits(w, 1u, obj->map_index,
                                    opened ? INQ_DOOR_DELTA_OPEN : 0u,
                                    opened ? 0u : INQ_DOOR_DELTA_OPEN))
            break;
        obj->opened = opened;
        if (opened && !obj->triggered) {
            const struct inq_map_script *script = find_map_script_for_object(w, obj);
            int32_t amount = 0;
            if (script && execute_map_script(w, script->utf8, &amount, NULL)) {
                obj->triggered = true;
                (void)record_level_delta(w, 3u, obj->map_index, 1u);
            }
        }
        inq_world_push_audio_cue(w, opened ? INQ_SFX_DOOR_OPEN : INQ_SFX_DOOR_CLOSE, 0u, NULL);
        snprintf(line, sizeof(line), "%s %s", opened ? "Opened" : "Closed", obj->name);
        inq_world_push_log(w, line);
        break;
    }
    case INQ_OBJ_CONTAINER: {
        if (w->attack_mode && obj->locked && !obj->script_locked &&
            !try_bash_locked_object(w, obj))
            break;
        if (!try_unlock_object(w, obj))
            break;
        bool was_trapped = obj->trapped;
        bool will_trigger_trap = was_trapped &&
            inq_world_trap_skill(w) < object_trap_difficulty(obj);
        if (!resolve_object_trap_on_open(w, obj))
            return false;
        obj->opened = true;
        (void)merge_level_delta_bits(w, 2u, obj->map_index, INQ_CONT_DELTA_OPEN, 0u);
        if (!obj->triggered) {
            const struct inq_map_script *script = find_map_script_for_object(w, obj);
            if (script) {
                int32_t amount = 0;
                struct map_script_transfer xfer = {0};
                obj->trapped = will_trigger_trap;
                bool ok = execute_map_script(w, script->utf8, &amount, &xfer);
                obj->trapped = false;
                if (ok) {
                    obj->triggered = true;
                    (void)record_level_delta(w, 3u, obj->map_index, 1u);
                }
            }
        }
        (void)materialize_container_random_slots(w, obj);
        w->container_obj_index = (int32_t)(obj - w->objects);
        w->pending_ui_action = INQ_WORLD_UI_CONTAINER;
        inq_world_push_audio_cue(w, INQ_SFX_CONTAINER_OPEN, 0u, NULL);
        if (inq_world_container_item_count(w) == 0u) {
            obj->looted = true;
            (void)merge_level_delta_bits(w, 2u, obj->map_index, INQ_CONT_DELTA_LOOTED, 0u);
            inq_world_push_log(w, "Empty");
        }
        break;
    }
    case INQ_OBJ_SCRIPT: {
        const struct inq_map_script *script = find_map_script_for_object(w, obj);
        bool reusable = obj->is_switch || (script && map_script_is_reusable(script->utf8));
        if (!reusable && obj->triggered) {
            inq_world_push_log(w, "Nothing more here");
            break;
        }
        if (!reusable && !ensure_level_delta_slot(w, 3u, obj->map_index))
            break;
        struct dlg_world_snapshot snap;
        if (!capture_dlg_snapshot(w, &snap))
            break;
        bool ok = true;
        int32_t amount = 0;
        struct map_script_transfer xfer = {0};
        bool next_open = false;
        if (obj->is_switch) {
            next_open = strstr_ci(obj->name, "vozik") || !obj->opened;
            /* Let the script see the new switch state through isopen().
               restore_dlg_snapshot() restores objects, script_flags, and level_deltas. */
            obj->opened = next_open;
            ok = write_object_open_var(w, obj->name, next_open);
        }
        if (ok && script)
            ok = execute_map_script(w, script->utf8, &amount, &xfer);
        if (ok && obj->is_switch) {
            ok = merge_level_delta_bits(w, 1u, obj->map_index,
                                        next_open ? INQ_DOOR_DELTA_OPEN : 0u,
                                        next_open ? 0u : INQ_DOOR_DELTA_OPEN) &&
                 (!obj->target_name[0] || open_switch_targets(w, obj->target_name, next_open));
        }
        if (!ok || (!reusable && !record_level_delta(w, 3u, obj->map_index, 1u))) {
            restore_dlg_snapshot(w, &snap);
            free_dlg_snapshot(&snap);
            break;
        }
        if (!reusable)
            obj->triggered = true;
        if (obj->is_switch) {
            inq_world_push_audio_cue(w, next_open ? INQ_SFX_DOOR_OPEN : INQ_SFX_DOOR_CLOSE,
                                     0u, NULL);
            inq_world_push_log(w, obj->name);
        }
        if (xfer.active) {
            if (!inq_world_change_level(w, xfer.level, true, xfer.x, xfer.y, vw, vh)) {
                restore_dlg_snapshot(w, &snap);
                free_dlg_snapshot(&snap);
                inq_world_push_log(w, "Cannot travel there");
                break;
            }
            free_dlg_snapshot(&snap);
            snprintf(line, sizeof(line), "Entered %s", w->level_name);
            inq_world_push_log(w, line);
            return true;
        }
        free_dlg_snapshot(&snap);
        if (obj->is_switch)
            break;
        if (amount > 0) {
            snprintf(line, sizeof(line), "Found %" PRId32 " gold", amount);
            inq_world_push_log(w, line);
        } else {
            inq_world_push_log(w, obj->name);
        }
        break;
    }
    default:
        break;
    }
    return false;
}

static bool can_interact_reach(const struct inq_world *w, int32_t tx, int32_t ty,
                               int32_t ignore_obj_idx)
{
    if (!within_radius((int64_t)tx - w->player_x, (int64_t)ty - w->player_y, 88) ||
        segment_blocked_by_door(w, w->player_x, w->player_y, tx, ty, ignore_obj_idx))
        return false;
    const struct inq_mps *mps = &w->level_mps;
    if (!w->has_level_mps || mps->poly_count == 0u)
        return true;
    if (segment_walkable(mps, w->player_x, w->player_y, tx, ty))
        return true;
    if (!inq_mps_point_walkable(mps, tx, ty, NULL)) {
        int32_t sx = tx, sy = ty;
        snap_point_walkable(mps, &sx, &sy);
        return inq_mps_point_walkable(mps, sx, sy, NULL) &&
               within_radius((int64_t)sx - tx, (int64_t)sy - ty, 48) &&
               within_radius((int64_t)sx - w->player_x, (int64_t)sy - w->player_y, 88) &&
               world_segment_walkable(w, w->player_x, w->player_y, sx, sy, ignore_obj_idx);
    }
    return false;
}

static bool step_pending_interaction(struct inq_world *w, uint32_t vw, uint32_t vh)
{
    if (w->pending_kind == INQ_INTERACT_NONE)
        return false;
    if (w->pending_index < 0) {
        w->pending_kind = INQ_INTERACT_NONE;
        w->pending_index = -1;
        return false;
    }

    size_t idx = (size_t)w->pending_index;
    struct inq_world_npc *npc = NULL;
    struct inq_world_item *item = NULL;
    struct inq_world_object *obj = NULL;
    bool reached = false;
    if (w->pending_kind == INQ_INTERACT_NPC && idx < w->npc_count) {
        npc = &w->npcs[idx];
        reached = can_interact_reach(w, npc->x, npc->y, -1);
    } else if (w->pending_kind == INQ_INTERACT_ITEM && idx < w->ground_item_count &&
               !w->ground_items[idx].collected) {
        item = &w->ground_items[idx];
        reached = can_interact_reach(w, item->x, item->y, -1);
    } else if (w->pending_kind == INQ_INTERACT_OBJECT && idx < w->object_count) {
        obj = &w->objects[idx];
        reached = can_interact_reach(w, obj->interact_x, obj->interact_y, (int32_t)idx) ||
                  can_interact_reach(w, obj->x, obj->y, (int32_t)idx);
    }
    if (reached || !w->has_target || (!npc && !item && !obj)) {
        w->pending_kind = INQ_INTERACT_NONE;
        w->pending_index = -1;
    }
    if (!reached)
        return false;

    w->has_target = false;
    w->path_count = 0u;
    w->path_index = 0u;
    w->player_moving = false;
    w->player_x_q16 = (int64_t)w->player_x * WORLD_Q16;
    w->player_y_q16 = (int64_t)w->player_y * WORLD_Q16;
    if (npc) {
        if (npc->dead)
            return false;
        if (npc->is_summon) {
            char line[INQ_WORLD_LOG_LINE_MAX];
            snprintf(line, sizeof(line), "%s (%" PRId32 "/%" PRId32 " HP)",
                     npc->vis_name[0] ? npc->vis_name : npc->id, npc->hp, npc->max_hp);
            inq_world_push_log(w, line);
            return false;
        }
        int64_t dx = (int64_t)npc->x - w->player_x;
        int64_t dy = (int64_t)npc->y - w->player_y;
        w->player_dir = player_dir_from_delta(dx, dy);
        if (npc->hostile || (w->attack_mode && !inq_world_is_party_member(w, idx))) {
            (void)inq_world_combat_attack_npc(w, idx);
            if (!npc->dead && !w->stealth_active)
                npc->dir = chr_dir_from_delta(-dx, -dy);
            return false;
        }
        if (w->steal_mode) {
            if (inq_world_npc_is_companion(w, idx)) {
                inq_world_push_log(w, "Cannot pickpocket a party member.");
                return false;
            }
            (void)inq_world_pickpocket_npc(w, idx);
            return false;
        }
        npc->dir = chr_dir_from_delta(-dx, -dy);
        w->active_npc_index = (int32_t)idx;
        if (!inq_world_start_dialogue(w, idx, vw, vh))
            inq_world_push_log(w, npc->vis_name[0] ? npc->vis_name : npc->id);
    } else if (item) {
        bool unid = false;
        int result = award_ground_item(w, item, &unid);
        if (result == 0) {
            inq_world_push_log(w, "Inventory full");
        } else if (result == 2) {
            inq_world_push_log(w, "Picked up Gold");
        } else if (result == 1) {
            char line[INQ_WORLD_LOG_LINE_MAX];
            snprintf(line, sizeof(line), "Picked up %s",
                     unid ? inq_world_item_unidentified_label(w, item->item_id) : item->vis_name);
            inq_world_push_log(w, line);
        }
    } else {
        return interact_with_object(w, obj, vw, vh);
    }
    return false;
}

static void step_npcs(struct inq_world *w)
{
    char nx_scope[48];
    bool has_nx_scope = false;
    if (w->script_flag_count > 0u && format_level_scope(nx_scope, "$nx:", w->level_name)) {
        for (size_t i = 0u; i < w->script_flag_count; ++i) {
            const struct inq_world_script_var *var = &w->script_flags[i];
            if (var->value > 0 && strcmp(var->scope, nx_scope) == 0) {
                has_nx_scope = true;
                break;
            }
        }
    }
    const bool any_party = world_has_any_party_flag(w);
    for (size_t i = 0; i < w->npc_count; ++i) {
        struct inq_world_npc *npc = &w->npcs[i];
        if (npc->is_summon || (any_party && npc_party_status(w, npc) == 1))
            continue;
        if (npc->dead || (npc->hostile &&
            (npc->combat_state == INQ_NPC_CHASE || npc->combat_state == INQ_NPC_ATTACK ||
             npc->combat_state == INQ_NPC_HIT)))
            continue;
        if (!w->has_level_map || npc->map_index >= w->level_map.npc_count)
            continue;
        const struct inq_map_npc *src = &w->level_map.npcs[npc->map_index];
        npc->moving = false;
        if (w->active_npc_index >= 0 && i == (size_t)w->active_npc_index) {
            if (w->dlg.active || (!w->player_moving &&
                within_radius((int64_t)w->player_x - npc->x, (int64_t)w->player_y - npc->y, 128)))
                continue;
            w->active_npc_index = -1;
        }
        if (src->waypoint_count < 2u)
            continue;
        if (has_nx_scope && script_npc_var(w, nx_scope, npc) > 0)
            continue;
        if (npc->wait_ticks > 0u) {
            --npc->wait_ticks;
            continue;
        }
        struct inq_map_point wp = src->waypoints[npc->wp_index % src->waypoint_count];
        int64_t dx = (int64_t)wp.x - npc->x, dy = (int64_t)wp.y - npc->y;
        if (within_radius(dx, dy, 4)) {
            if (world_segment_walkable_hint(w, npc->x, npc->y, wp.x, wp.y, -1,
                                            &npc->nav_poly)) {
                npc->x = wp.x;
                npc->y = wp.y;
                npc->x_q16 = (int64_t)wp.x * WORLD_Q16;
                npc->y_q16 = (int64_t)wp.y * WORLD_Q16;
            }
        } else {
            const int64_t axis_limit = INT64_C(1) << 18;
            while (llabs(dx) > axis_limit || llabs(dy) > axis_limit) {
                dx /= 2;
                dy /= 2;
            }
            uint64_t scaled_sq = (uint64_t)(dx * dx + dy * dy) << 24;
            uint64_t len_q12 = isqrt64(scaled_sq);
            if (len_q12 < UINT32_MAX && scaled_sq - len_q12 * len_q12 > len_q12)
                ++len_q12;
            if (len_q12 == 0u)
                len_q12 = 1u;
            const int64_t speed_q28 = INT64_C(2) * WORLD_Q16 * INT64_C(4096);
            int64_t prev_qx = q16_to_px(npc->x_q16) == npc->x
                ? npc->x_q16 : (int64_t)npc->x * WORLD_Q16;
            int64_t prev_qy = q16_to_px(npc->y_q16) == npc->y
                ? npc->y_q16 : (int64_t)npc->y * WORLD_Q16;
            int64_t nqx = prev_qx + dx * speed_q28 / (int64_t)len_q12;
            int64_t nqy = prev_qy + dy * speed_q28 / (int64_t)len_q12;
            const int64_t lim_lo = (int64_t)INT32_MIN * WORLD_Q16;
            const int64_t lim_hi = (int64_t)INT32_MAX * WORLD_Q16;
            if (nqx < lim_lo) nqx = lim_lo;
            if (nqx > lim_hi) nqx = lim_hi;
            if (nqy < lim_lo) nqy = lim_lo;
            if (nqy > lim_hi) nqy = lim_hi;
            npc->dir = chr_dir_from_delta(dx, dy);
            int32_t nx = q16_to_px(nqx), ny = q16_to_px(nqy);
            if (world_segment_walkable_hint(w, npc->x, npc->y, nx, ny, -1,
                                            &npc->nav_poly)) {
                npc->x_q16 = nqx;
                npc->y_q16 = nqy;
                npc->x = nx;
                npc->y = ny;
                npc->moving = true;
                continue;
            }
        }
        npc->wp_index = (npc->wp_index + 1u) % src->waypoint_count;
        npc->wait_ticks = 45u;
    }
}

static void step_hazards(struct inq_world *w)
{
    if (w->hazard_tick_cd > 0u)
        --w->hazard_tick_cd;
    if (w->hp <= 0 || w->hazard_tick_cd != 0u)
        return;
    for (size_t i = 0u; i < w->object_count; ++i) {
        struct inq_world_object *obj = &w->objects[i];
        if (obj->kind != INQ_OBJ_HAZARD || (obj->is_falling_bridge && obj->triggered))
            continue;
        if (!within_radius((int64_t)w->player_x - obj->x, (int64_t)w->player_y - obj->y, 64))
            continue;

        if (w->buff_levitation_ticks > 0u) {
            w->hazard_tick_cd = 30u;
            break;
        }
        if (obj->is_falling_bridge) {
            obj->triggered = true;
            (void)record_level_delta(w, 3u, obj->map_index, 1u);
        }
        enum inq_damage_type kind = obj->is_falling_bridge ? INQ_DMG_PHYSICAL :
                                    (enum inq_damage_type)obj->trap_kind;
        int32_t dmg = inq_world_combat_damage_player(w, obj->trap_damage, kind, false,
                                                    obj->map_index);
        char line[INQ_WORLD_LOG_LINE_MAX];
        snprintf(line, sizeof(line), obj->is_falling_bridge ?
                 "Bridge collapsed! Took %" PRId32 " damage" :
                 "Hazard! Took %" PRId32 " damage", dmg);
        inq_world_push_log(w, line);
        w->hazard_tick_cd = 30u;
        break;
    }
}

void inq_world_step(struct inq_world *w, uint32_t vw, uint32_t vh)
{
    if (!w)
        return;
    snapshot_presentation_motion(w);
    w->interp_valid = true;
    ++w->tick;
    if (w->muc_anim_ticks > 0u && --w->muc_anim_ticks == 0u)
        w->muc_anim_kind = 0u;
    if (w->muc_timer_ticks > 0u && --w->muc_timer_ticks == 0u) {
        char lvl[sizeof(w->muc_timer_level)];
        memcpy(lvl, w->muc_timer_level, sizeof(lvl));
        uint8_t dev = w->muc_timer_device;
        w->muc_timer_level[0] = '\0';
        w->muc_timer_device = 0u;
        (void)apply_muc_level_device(w, lvl, dev);
        if (has_script_var(w, "$muc", "exec_timer"))
            (void)write_dlg_var(w, "$muc", "exec_timer", 0);
    }
    if (w->pending_movie_delay_ticks > 0u && --w->pending_movie_delay_ticks == 0u) {
        char movie[sizeof(w->pending_movie)], level[sizeof(w->pending_movie_level)];
        memcpy(movie, w->pending_movie, sizeof(movie));
        memcpy(level, w->pending_movie_level, sizeof(level));
        int32_t x = w->pending_movie_x, y = w->pending_movie_y;
        bool has_transfer = w->pending_movie_has_transfer;
        bool quit_after = w->pending_movie_quit_after;
        clear_pending_movie(w);
        if (!has_transfer || transfer_for_movie(w, level, x, y, vw, vh)) {
            memcpy(w->pending_movie, movie, sizeof(w->pending_movie));
            w->pending_movie_timer_sec = 0u;
            w->pending_ui_action = quit_after ? INQ_WORLD_UI_QUIT_GAME : INQ_WORLD_UI_PLAY_MOVIE;
        } else if (quit_after) {
            w->pending_ui_action = INQ_WORLD_UI_QUIT_GAME;
        }
    }
    if (player_is_dead(w))
        clear_player_movement(w);
    if (w->debuff_stun_ticks > 0u)
        clear_player_movement(w);
    if (w->debuff_slow_ticks > 0u)
        w->run_mode = false;
    if (w->pending_kind == INQ_INTERACT_NPC && w->pending_index >= 0 &&
        (size_t)w->pending_index < w->npc_count && w->move_dir_x == 0 && w->move_dir_y == 0) {
        const struct inq_world_npc *npc = &w->npcs[w->pending_index];
        if (!can_interact_reach(w, npc->x, npc->y, -1) &&
            (!w->has_target ||
             !within_radius((int64_t)w->target_x - npc->x, (int64_t)w->target_y - npc->y, 24))) {
            w->target_x = npc->x;
            w->target_y = npc->y;
            w->has_target = plan_world_path(w, npc->x, npc->y);
        }
    }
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
                    !world_segment_walkable(w, w->player_x, w->player_y, next.x, next.y, -1)) {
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
        const int32_t step_speed = (w->stealth_active || w->exhausted ||
                                    w->debuff_slow_ticks > 0u) ? 3 :
                                   (w->run_mode ? (w->cha >= 25 ? 8 : 7) : 5);
        const int64_t speed_q28 = (int64_t)step_speed * WORLD_Q16 * INT64_C(4096);
        int64_t step_qx = (dx * speed_q28) / (int64_t)len_q12;
        int64_t step_qy = (dy * speed_q28) / (int64_t)len_q12;
        w->player_dir = player_dir_from_delta(dx, dy);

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
            if (world_segment_walkable(w, prev_x, prev_y, x, y, -1)) {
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
                        world_segment_walkable(w, prev_x, prev_y, sx, sy, -1)) {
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
                        world_segment_walkable(w, prev_x, prev_y, x, prev_y, -1)) {
                        w->player_x_q16 = next_qx;
                        w->player_x = x;
                        w->player_y_q16 = (int64_t)prev_y * WORLD_Q16;
                        moved = true;
                    } else if (y != prev_y &&
                               world_segment_walkable(w, prev_x, prev_y, prev_x, y, -1)) {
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
                    int64_t max_s = max_d > step_speed ? step_speed : max_d;
                    /* A zero-length vector leaves the loop empty. */
                    for (int64_t s = max_s; s >= 1; --s) {
                        int32_t sx = (int32_t)(prev_x + (wdx * s) / max_d);
                        int32_t sy = (int32_t)(prev_y + (wdy * s) / max_d);
                        if ((sx != prev_x || sy != prev_y) &&
                            world_segment_walkable(w, prev_x, prev_y, sx, sy, -1)) {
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
            int32_t x = q16_to_px(next_qx);
            int32_t y = q16_to_px(next_qy);
            if (segment_blocked_by_door(w, prev_x, prev_y, x, y, -1)) {
                if (x != prev_x && !segment_blocked_by_door(w, prev_x, prev_y, x, prev_y, -1)) {
                    y = prev_y;
                    next_qy = (int64_t)prev_y * WORLD_Q16;
                } else if (y != prev_y &&
                           !segment_blocked_by_door(w, prev_x, prev_y, prev_x, y, -1)) {
                    x = prev_x;
                    next_qx = (int64_t)prev_x * WORLD_Q16;
                } else {
                    x = prev_x;
                    y = prev_y;
                    next_qx = prev_qx;
                    next_qy = prev_qy;
                }
            }
            w->player_x_q16 = next_qx;
            w->player_y_q16 = next_qy;
            w->player_x = x;
            w->player_y = y;
        }
        if (w->player_x != prev_x || w->player_y != prev_y) {
            inq_world_reveal_automap(w, w->player_x, w->player_y);
        } else {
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

    if (step_pending_interaction(w, vw, vh)) {
        inq_world_update_camera(w, vw, vh);
        return;
    }
    if (w->player_moving) {
        if (w->run_mode && !w->stealth_active && (w->tick % 10u == 0u)) {
            const struct inq_item_def *armor = w->has_itm_db ?
                inq_itm_find(&w->itm_db, w->equip[INQ_EQUIP_ARMOR]) : NULL;
            const struct inq_item_def *shield = w->has_itm_db ?
                inq_itm_find(&w->itm_db, w->equip[INQ_EQUIP_SHIELD]) : NULL;
            int64_t total_rzo = 0;
            if (armor && armor->rzo_milli > 0)
                total_rzo += armor->rzo_milli;
            if (shield && shield->rzo_milli > 0)
                total_rzo += shield->rzo_milli;
            int32_t red = inq_world_armor_skill(w) * 3;
            if (red > 60)
                red = 60;
            int32_t armor_pen = (int32_t)(total_rzo * (100 - red) / 100 / 500);
            if (armor_pen < 0)
                armor_pen = 0;
            else if (armor_pen > 2)
                armor_pen = 2;
            w->stamina -= 1 + armor_pen;
            if (w->stamina <= 0) {
                w->stamina = 0;
                w->exhausted = true;
                w->run_mode = false;
                inq_world_push_log(w, inq_world_ui_text(w, "NegEff_Weak", "Exhaustion"));
            }
        }
        if (++w->step_sfx_ticks >= 12u) {
            w->step_sfx_ticks = 0u;
            inq_world_push_audio_cue(w, INQ_SFX_STEP, 0u, NULL);
        }
    } else {
        w->step_sfx_ticks = 0u;
    }
    if (w->lp2_layers[0].loaded) {
        step_player_animation(w);
    } else {
        if (w->player_moving) {
            w->anim_elapsed_ms += 33u;
            const uint32_t frame_ms = 80u;
            if (w->anim_elapsed_ms >= frame_ms) {
                w->anim_elapsed_ms -= frame_ms;
                ++w->anim_frame;
            }
        } else {
            w->anim_elapsed_ms = 0u;
            w->anim_frame = 0u;
        }
    }
    step_npcs(w);
    inq_world_combat_tick(w);
    if (!w->dlg.active && w->act_banner == 0u) {
        for (size_t i = 0u; i < w->npc_count; ++i) {
            struct inq_world_npc *npc = &w->npcs[i];
            if (npc->dead || npc->hostile || npc->auto_talk_done ||
                (npc->ai_flags & 0x04u) == 0u ||
                !within_radius((int64_t)npc->x - w->player_x,
                               (int64_t)npc->y - w->player_y, 260))
                continue;
            const char *id = npc->dialogue[0] ? npc->dialogue : npc->id;
            const char *name = npc->vis_name[0] ? npc->vis_name : npc->id;
            uint32_t level_gen = w->level_gen;
            if (start_dialogue_by_id(w, id, name, (int32_t)i, vw, vh, true)) {
                if (w->level_gen == level_gen && i < w->npc_count)
                    w->npcs[i].auto_talk_done = true;
                break;
            }
            if (w->level_gen != level_gen)
                break;
            if (w->level_gen == level_gen && i < w->npc_count)
                w->npcs[i].auto_talk_done = true;
        }
    }
    if (w->queued_action_ticks > 0u) {
        --w->queued_action_ticks;
        if (w->attack_cd == 0u) {
            uint8_t kind = w->queued_action_kind;
            size_t npc_idx = w->queued_npc_idx;
            int32_t x = w->queued_x, y = w->queued_y;
            w->queued_action_ticks = 0u;
            w->queued_action_kind = 0u;
            if (kind == 1u)
                (void)inq_world_combat_attack_npc(w, npc_idx);
            else if (kind == 2u)
                (void)inq_world_combat_attack_in_place(w, x, y);
        } else if (w->queued_action_ticks == 0u) {
            w->queued_action_kind = 0u;
        }
    }
    step_hazards(w);
    inq_world_update_camera(w, vw, vh);
}

bool inq_world_load_gfx_ini(struct inq_world *w, const char *path)
{
    if (!w || !path)
        return false;
    FILE *fp = fopen(path, "rb");
    if (!fp)
        return false;
    const size_t cap = INQ_XML2_MAX_BYTES + 1u;
    uint8_t *buf = malloc(cap);
    if (!buf) {
        fclose(fp);
        return false;
    }
    size_t used = fread(buf, 1u, cap, fp);
    bool read_ok = !ferror(fp) && used < cap;
    fclose(fp);
    struct inq_gfx_ini parsed;
    bool ok = read_ok && inq_gfx_ini_parse(buf, used, &parsed) == INQ_FMT_OK;
    free(buf);
    if (ok) {
        w->gfx_ini = parsed;
        w->has_gfx_ini = true;
    }
    return ok;
}

int32_t inq_world_tree_sway_px(const struct inq_world *w, uint64_t instance_seed, uint64_t time_ms)
{
    return inq_tree_sway_offset_px(w ? &w->gfx_ini : NULL, instance_seed, time_ms);
}

bool inq_world_item_is_readable(const struct inq_world *w, size_t inv_idx)
{
    if (!w || inv_idx >= w->inventory_count)
        return false;
    const struct inq_world_inv_item *item = &w->inventory[inv_idx];
    if (item->count == 0u || item->count <= inq_world_inv_unidentified_count(item))
        return false;
    const struct inq_item_def *def = inv_item_def(w, item);
    return def && def->desc && def->desc[0];
}

bool inq_world_open_book(struct inq_world *w, size_t inv_idx)
{
    if (!inq_world_item_is_readable(w, inv_idx))
        return false;
    const char *id = w->inventory[inv_idx].item_id;
    copy_slice(w->book_item_id, sizeof(w->book_item_id), id, strlen(id));
    w->book_open = true;
    w->book_scroll = 0;
    w->pending_ui_action = INQ_WORLD_UI_BOOK;
    return true;
}

void inq_world_close_book(struct inq_world *w)
{
    if (!w)
        return;
    w->book_open = false;
    w->book_item_id[0] = '\0';
    w->book_scroll = 0;
}

const char *inq_world_book_title(const struct inq_world *w)
{
    if (!w || !w->book_open || !w->book_item_id[0])
        return "";
    const struct inq_item_def *def = inq_itm_find(&w->itm_db, w->book_item_id);
    return def && def->vis_name && def->vis_name[0] ? def->vis_name : w->book_item_id;
}

const char *inq_world_book_body(const struct inq_world *w)
{
    if (!w || !w->book_open || !w->book_item_id[0])
        return "";
    const struct inq_item_def *def = inq_itm_find(&w->itm_db, w->book_item_id);
    return def && def->desc ? def->desc : "";
}

static int32_t automap_axis(int32_t world, int32_t world_first, int32_t world_last,
                            int32_t map_first, int64_t map_span, int32_t map_limit)
{
    int64_t world_span = (int64_t)world_last - world_first;
    if (world_span == 0)
        return clamp_coord((int64_t)map_first + map_span / 2, 0, map_limit);

    int64_t offset = (int64_t)world - world_first;
    bool negative = ((offset < 0) != (map_span < 0)) != (world_span < 0);
    /* Two int32_t differences can exceed INT64_MAX when multiplied. */
    uint64_t magnitude = (uint64_t)llabs(offset) * (uint64_t)llabs(map_span) /
                         (uint64_t)llabs(world_span);
    if (magnitude > UINT32_MAX)
        return negative ? 0 : map_limit;
    int64_t delta = (int64_t)magnitude;
    return clamp_coord((int64_t)map_first + (negative ? -delta : delta), 0, map_limit);
}

void inq_world_automap_world_to_uv(const struct inq_world *w, int32_t wx, int32_t wy,
                                   int32_t *out_mx, int32_t *out_my)
{
    if (!w || !out_mx || !out_my) {
        if (out_mx)
            *out_mx = 0;
        if (out_my)
            *out_my = 0;
        return;
    }
    if (w->has_map_mapping) {
        *out_mx = automap_axis(wx, w->map_w1x, w->map_w2x, w->map_m1x,
                              (int64_t)w->map_m2x - w->map_m1x, 1023);
        *out_my = automap_axis(wy, w->map_w1y, w->map_w2y, w->map_m1y,
                              (int64_t)w->map_m2y - w->map_m1y, 767);
        return;
    }

    const int32_t default_box[4] = {0, 0, 1024, 768};
    const int32_t *box = default_box;
    if (w->has_automap_gfx && w->automap_gfx.anims && w->automap_gfx.anim_count >= 2u) {
        const int32_t *anim_box = w->automap_gfx.anims[1].box;
        if (anim_box[2] > 0 && anim_box[3] > 0)
            box = anim_box;
    }
    int32_t max_x = w->world_max_x > w->world_min_x ? w->world_max_x : w->world_min_x;
    int32_t max_y = w->world_max_y > w->world_min_y ? w->world_max_y : w->world_min_y;
    *out_mx = automap_axis(wx, w->world_min_x, max_x, box[0], box[2] - 1, 1023);
    *out_my = automap_axis(wy, w->world_min_y, max_y, box[1], box[3] - 1, 767);
}

static void reveal_automap_bits(const struct inq_world *w, int32_t wx, int32_t wy,
                                uint8_t fog[INQ_AUTOMAP_FOG_BYTES])
{
    int32_t mx, my;
    inq_world_automap_world_to_uv(w, wx, wy, &mx, &my);
    int32_t cx = mx * (int32_t)INQ_AUTOMAP_FOG_W / 1024;
    int32_t cy = my * (int32_t)INQ_AUTOMAP_FOG_H / 768;
    for (int32_t dy = -2; dy <= 2; ++dy) {
        for (int32_t dx = -2; dx <= 2; ++dx) {
            uint32_t gx = (uint32_t)(cx + dx);
            uint32_t gy = (uint32_t)(cy + dy);
            if (dx * dx + dy * dy <= 5 && gx < INQ_AUTOMAP_FOG_W && gy < INQ_AUTOMAP_FOG_H) {
                uint32_t bit = gy * INQ_AUTOMAP_FOG_W + gx;
                fog[bit / 8u] |= (uint8_t)(1u << (bit % 8u));
            }
        }
    }
}

void inq_world_reveal_automap(struct inq_world *w, int32_t wx, int32_t wy)
{
    if (!w)
        return;
    reveal_automap_bits(w, wx, wy, w->automap_fog);
}

bool inq_world_automap_cell_revealed(const struct inq_world *w, uint32_t gx, uint32_t gy)
{
    if (!w || gx >= INQ_AUTOMAP_FOG_W || gy >= INQ_AUTOMAP_FOG_H)
        return false;
    uint32_t bit = gy * INQ_AUTOMAP_FOG_W + gx;
    return (w->automap_fog[bit / 8u] & (1u << (bit % 8u))) != 0u;
}

void inq_world_ensure_automap_ui_gfx(struct inq_world *w)
{
    if (!w || !w->vfs || w->automap_ui_gfx_tried)
        return;
    w->automap_ui_gfx_tried = true;
    if (!w->has_automap_back_gfx)
        w->has_automap_back_gfx = load_asset(w->vfs, "graphics/ui/automap/automap_back.gfx",
                                            ASSET_GFX, &w->automap_back_gfx);
    w->has_automap_player_gfx = load_asset(w->vfs, "graphics/ui/automap/hrac.gfx",
                                          ASSET_GFX, &w->automap_player_gfx);
}

bool inq_world_ensure_worldmap_gfx(struct inq_world *w)
{
    if (!w || !w->vfs)
        return false;
    if (!w->worldmap_gfx_tried) {
        w->worldmap_gfx_tried = true;
        w->has_worldmap_gfx = load_asset(w->vfs, "graphics/map_pri.gfx",
                                         ASSET_GFX, &w->worldmap_gfx);
        inq_world_ensure_automap_ui_gfx(w);
    }
    return w->has_worldmap_gfx;
}

bool inq_world_ensure_act_gfx(struct inq_world *w, uint8_t act)
{
    if (!w || !w->vfs || act < 1u || act > 3u)
        return false;
    if (w->has_act_gfx && w->act_gfx_act == act)
        return true;
    char path[sizeof("graphics/ui/act/act1.gfx")];
    snprintf(path, sizeof(path), "graphics/ui/act/act%u.gfx", (unsigned)act);
    struct inq_lgfx gfx = {0};
    if (!load_asset(w->vfs, path, ASSET_GFX, &gfx))
        return false;
    inq_lgfx_free(&w->act_gfx);
    w->act_gfx = gfx;
    w->act_gfx_act = act;
    w->has_act_gfx = true;
    return true;
}

bool inq_world_open_act_banner(struct inq_world *w, uint8_t act)
{
    if (!w || act < 1u || act > 3u)
        return false;
    w->act_banner = act;
    w->act_banner_pending = true;
    w->act_scroll = 0;
    return true;
}

uint8_t inq_world_take_act_banner(struct inq_world *w)
{
    if (!w || !w->act_banner_pending)
        return 0u;
    w->act_banner_pending = false;
    return w->act_banner;
}

void inq_world_close_act_banner(struct inq_world *w)
{
    if (!w)
        return;
    w->act_banner = 0u;
    w->act_banner_pending = false;
    w->act_scroll = 0;
}

const char *inq_world_level_display_name(const struct inq_world *w, const char *level_name)
{
    char id[sizeof("level_") + sizeof(w->level_name) - 1u] = "level_";
    const size_t prefix_len = sizeof("level_") - 1u;
    if (!level_name)
        return "";
    if (!lower_copy_token(level_name, id + prefix_len, sizeof(id) - prefix_len))
        return level_name;
    return inq_world_ui_text(w, id, level_name);
}

bool inq_world_travel_to_target(struct inq_world *w, const char *level_name,
                                uint32_t vw, uint32_t vh)
{
    if (!w || !level_name || !level_name[0] || w->hp <= 0)
        return false;
    struct inq_world_travel_target targets[64];
    size_t count = inq_world_list_travel_targets(w, targets, 64u);
    for (size_t i = 0; i < count && i < 64u; ++i) {
        const struct inq_world_travel_target *target = &targets[i];
        if (!target->unlocked || !eq_ascii_ci(level_name, target->level_name))
            continue;
        if (!inq_world_change_level(w, target->level_name, true,
                                    target->travel_x, target->travel_y, vw, vh))
            return false;
        w->map_mode = 0u;
        char line[INQ_WORLD_LOG_LINE_MAX];
        snprintf(line, sizeof(line), "Traveled to %.64s",
                 inq_world_level_display_name(w, target->level_name));
        inq_world_push_log(w, line);
        return true;
    }
    return false;
}

bool inq_world_swap_inventory(struct inq_world *w, size_t a, size_t b)
{
    if (!w || a >= w->inventory_count || b >= w->inventory_count || a == b)
        return false;
    struct inq_world_inv_item tmp = w->inventory[a];
    w->inventory[a] = w->inventory[b];
    w->inventory[b] = tmp;
    if (w->alchemy_slot_a == (int32_t)a)
        w->alchemy_slot_a = (int32_t)b;
    else if (w->alchemy_slot_a == (int32_t)b)
        w->alchemy_slot_a = (int32_t)a;
    return true;
}

_Static_assert(INQ_WORLD_MAX_INVENTORY <= 88u, "8x11 bag grid fits every inventory stack");
static void resolve_all_bag_cells(const struct inq_world *w,
                                  int32_t out_cells[INQ_WORLD_MAX_INVENTORY])
{
    bool used[88] = {false};
    size_t count = w->inventory_count <= INQ_WORLD_MAX_INVENTORY ? w->inventory_count : INQ_WORLD_MAX_INVENTORY;
    for (size_t i = 0; i < count; ++i) {
        int32_t x = w->inventory[i].bag_x, y = w->inventory[i].bag_y;
        out_cells[i] = -1;
        if (x >= 0 && x < 8 && y >= 0 && y < 11 && !used[y * 8 + x]) {
            out_cells[i] = y * 8 + x;
            used[out_cells[i]] = true;
        }
    }
    for (size_t i = 0; i < count; ++i) {
        if (out_cells[i] >= 0)
            continue;
        for (int32_t cell = 0; cell < 88; ++cell) {
            if (!used[cell]) {
                out_cells[i] = cell;
                used[cell] = true;
                break;
            }
        }
    }
}

int32_t inq_world_inv_cell_of(const struct inq_world *w, size_t inv_idx)
{
    if (!w || inv_idx >= w->inventory_count)
        return -1;
    int32_t cells[INQ_WORLD_MAX_INVENTORY];
    resolve_all_bag_cells(w, cells);
    return cells[inv_idx];
}

static void set_bag_cell(struct inq_world_inv_item *item, int32_t cell)
{
    item->bag_x = (int8_t)(cell % 8);
    item->bag_y = (int8_t)(cell / 8);
}

bool inq_world_move_inventory_cell(struct inq_world *w, size_t inv_idx, int32_t target_cell)
{
    if (!w || inv_idx >= w->inventory_count || target_cell < 0 || target_cell >= 88)
        return false;
    int32_t cells[INQ_WORLD_MAX_INVENTORY];
    resolve_all_bag_cells(w, cells);
    size_t other = w->inventory_count;
    for (size_t i = 0; i < w->inventory_count; ++i) {
        if (cells[i] < 0)
            return false;
        if (cells[i] == target_cell)
            other = i;
    }
    if (other < w->inventory_count && other != inv_idx) {
        cells[other] = cells[inv_idx];
    }
    cells[inv_idx] = target_cell;
    for (size_t i = 0; i < w->inventory_count; ++i)
        set_bag_cell(&w->inventory[i], cells[i]);
    return true;
}

bool inq_world_quick_belt_assign(struct inq_world *w, size_t belt_slot, size_t inv_idx)
{
    if (!w || belt_slot >= 5u || inv_idx >= w->inventory_count)
        return false;
    copy_slice(w->quick_belt[belt_slot], sizeof w->quick_belt[belt_slot],
               w->inventory[inv_idx].item_id, strlen(w->inventory[inv_idx].item_id));
    return true;
}

bool inq_world_quick_belt_use(struct inq_world *w, size_t belt_slot)
{
    static const char *const fallback[] = {"LektvarZivota", "LektvarMany", "LektvarStaminy"};
    if (!w || belt_slot >= 5u)
        return false;
    const char *id = w->quick_belt[belt_slot];
    if (!id[0]) {
        if (belt_slot >= sizeof fallback / sizeof fallback[0])
            return false;
        id = fallback[belt_slot];
    }
    size_t idx = find_inventory_item(w, id);
    return idx < w->inventory_count && inq_world_use_or_equip_inv(w, idx);
}

bool inq_world_quick_cast_selected(struct inq_world *w)
{
    if (!w || w->dlg.active || w->hp <= 0)
        return false;
    int32_t wx = w->player_x, wy = w->player_y;
    (void)find_nearest_hostile(w, 320, &wx, &wy);
    return cast_selected_at(w, wx, wy);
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
        inq_hash64_u32_le(&h, w->level_gen);
        inq_hash64_u32_le(&h, (uint32_t)w->gold);
        inq_hash64_u32_le(&h, w->hotbar_slot);
        inq_hash64_u32_le(&h, (uint32_t)w->pending_kind);
        inq_hash64_u32_le(&h, (uint32_t)w->pending_index);
        inq_hash64_u32_le(&h, (uint32_t)w->active_npc_index);
        inq_hash64_u32_le(&h, (uint32_t)w->pending_ui_action);
        inq_hash64_u64_le(&h, (uint64_t)w->inventory_count);
        for (size_t i = 0; i < w->inventory_count; ++i) {
            const struct inq_world_inv_item *item = &w->inventory[i];
            inq_hash64_bytes(&h, item->item_id, strlen(item->item_id) + 1u);
            inq_hash64_u32_le(&h, item->count);
        }
        inq_hash64_u64_le(&h, (uint64_t)w->script_flag_count);
        for (size_t i = 0; i < w->script_flag_count; ++i) {
            const struct inq_world_script_var *var = &w->script_flags[i];
            inq_hash64_bytes(&h, var->scope, strlen(var->scope) + 1u);
            inq_hash64_bytes(&h, var->name, strlen(var->name) + 1u);
            inq_hash64_u32_le(&h, (uint32_t)var->value);
        }
        inq_hash64_u64_le(&h, (uint64_t)w->level_delta_count);
        for (size_t i = 0; i < w->level_delta_count; ++i) {
            const struct inq_world_level_delta *delta = &w->level_deltas[i];
            inq_hash64_bytes(&h, delta->level_name, strlen(delta->level_name) + 1u);
            inq_hash64_bytes(&h, &delta->kind, sizeof(delta->kind));
            inq_hash64_u64_le(&h, (uint64_t)delta->map_index);
            inq_hash64_bytes(&h, &delta->val, sizeof(delta->val));
        }
        inq_hash64_u64_le(&h, (uint64_t)w->npc_count);
        for (size_t i = 0; i < w->npc_count; ++i) {
            const struct inq_world_npc *npc = &w->npcs[i];
            inq_hash64_u32_le(&h, (uint32_t)npc->x);
            inq_hash64_u32_le(&h, (uint32_t)npc->y);
            inq_hash64_u64_le(&h, (uint64_t)npc->x_q16);
            inq_hash64_u64_le(&h, (uint64_t)npc->y_q16);
            inq_hash64_u32_le(&h, npc->dir);
            inq_hash64_u32_le(&h, npc->moving ? 1u : 0u);
            inq_hash64_u64_le(&h, (uint64_t)npc->wp_index);
            inq_hash64_u32_le(&h, npc->wait_ticks);
        }
        size_t hashed_objs = 0u;
        for (size_t i = 0; i < w->object_count; ++i) {
            if (w->objects[i].kind != INQ_OBJ_DIALOGUE && w->objects[i].kind != INQ_OBJ_HAZARD)
                ++hashed_objs;
        }
        inq_hash64_u64_le(&h, (uint64_t)hashed_objs);
        for (size_t i = 0; i < w->object_count; ++i) {
            const struct inq_world_object *obj = &w->objects[i];
            if (obj->kind == INQ_OBJ_DIALOGUE || obj->kind == INQ_OBJ_HAZARD)
                continue;
            inq_hash64_u32_le(&h, obj->opened ? 1u : 0u);
            inq_hash64_u32_le(&h, obj->locked ? 1u : 0u);
            inq_hash64_u32_le(&h, obj->looted ? 1u : 0u);
            inq_hash64_u32_le(&h, obj->triggered ? 1u : 0u);
        }
        inq_hash64_u64_le(&h, (uint64_t)w->ground_item_count);
        for (size_t i = 0; i < w->ground_item_count; ++i)
            inq_hash64_u32_le(&h, w->ground_items[i].collected ? 1u : 0u);
        inq_hash64_u32_le(&h, (uint32_t)w->exp);
        inq_hash64_u32_le(&h, (uint32_t)w->reputation);
        inq_hash64_u32_le(&h, (uint32_t)w->journal_tab);
        inq_hash64_u32_le(&h, (uint32_t)w->journal_detail_scroll);
        inq_hash64_u64_le(&h, (uint64_t)w->quest_count);
        for (size_t i = 0u; i < w->quest_count; ++i) {
            const struct inq_world_quest *quest = &w->quests[i];
            inq_hash64_bytes(&h, quest->id, strlen(quest->id) + 1u);
            inq_hash64_u32_le(&h, quest->state);
        }
        inq_hash64_u64_le(&h, (uint64_t)w->note_count);
        for (size_t i = 0u; i < w->note_count; ++i)
            inq_hash64_bytes(&h, w->notes[i].id, strlen(w->notes[i].id) + 1u);
        inq_hash64_u64_le(&h, inq_world_dialogue_hash(w));
        if (inq_world_combat_has_nondefault_state(w))
            inq_hash64_u64_le(&h, inq_world_combat_hash(w));
        if (w->muc_timer_ticks > 0u && w->muc_timer_level[0] != '\0') {
            inq_hash64_u32_le(&h, UINT32_C(0x4d554354));
            inq_hash64_u32_le(&h, w->muc_timer_ticks);
            inq_hash64_u32_le(&h, w->muc_timer_device);
            inq_hash64_bytes(&h, w->muc_timer_level, strlen(w->muc_timer_level) + 1u);
        }
        if (w->hazard_tick_cd > 0u) {
            inq_hash64_u32_le(&h, UINT32_C(0x48415a44));
            inq_hash64_u32_le(&h, w->hazard_tick_cd);
        }
    }
    return inq_hash64_finish(&h);
}

void inq_world_push_float_text(struct inq_world *w, double wx, double wy,
                               enum inq_float_text_kind kind, int32_t value, const char *label)
{
    if (!w || (!w->floating_combat_text_enabled && kind != INQ_FTXT_LOOT))
        return;
    struct inq_float_text *t = &w->float_texts[w->float_text_cursor++ % INQ_FLOAT_TEXT_MAX];
    *t = (struct inq_float_text){.wx = wx, .wy = wy, .vy = -34.0,
        .max_s = kind == INQ_FTXT_CRIT ? 1.1f : 0.85f,
        .value = value, .kind = kind, .active = true};
    if (label)
        copy_slice(t->label, sizeof(t->label), label, strlen(label));
}

void inq_world_step_visual_fx(struct inq_world *w, double dt_s)
{
    if (!w) return;
    if (!(dt_s >= 0.0)) dt_s = 0.0;
    if (dt_s > 0.1) dt_s = 0.1;
    float dt = (float)dt_s;
    for (size_t i = 0; i < INQ_FLOAT_TEXT_MAX; ++i) {
        struct inq_float_text *t = &w->float_texts[i];
        if (!t->active) continue;
        t->wy += t->vy * dt_s;
        t->age_s += dt;
        if (t->age_s >= t->max_s) t->active = false;
    }
    w->player_hit_flash_s = w->player_hit_flash_s > dt ? w->player_hit_flash_s - dt : 0.0f;
    for (size_t i = 0; i < INQ_WORLD_MAX_NPCS; ++i)
        w->npc_hit_flash_s[i] = w->npc_hit_flash_s[i] > dt ? w->npc_hit_flash_s[i] - dt : 0.0f;
    w->cam_shake_s = w->cam_shake_s > dt ? w->cam_shake_s - dt : 0.0f;
    if (w->cam_shake_s == 0.0f) w->cam_shake_mag = 0.0f;
}

uint32_t inq_world_pickup_nearby(struct inq_world *w, int32_t radius_px)
{
    if (!w) return 0u;
    if (radius_px <= 0) radius_px = 140;
    uint32_t picked = 0u;
    for (size_t i = 0; i < w->ground_item_count; ++i) {
        struct inq_world_item *item = &w->ground_items[i];
        if (item->collected || item->kind != 0u ||
            !within_radius((int64_t)item->x - w->player_x, (int64_t)item->y - w->player_y, radius_px))
            continue;
        if (!inq_world_segment_walkable(w, w->player_x, w->player_y, item->x, item->y))
            continue;
        int result = award_ground_item(w, item, NULL);
        if (result <= 0) continue;
        ++picked;
        if (w->drop_chime_kind < 1u) w->drop_chime_kind = 1u;
        inq_world_push_float_text(w, item->x, item->y,
            result == 2 ? INQ_FTXT_GOLD : INQ_FTXT_LOOT,
            result == 2 ? (item->count ? item->count * 10 : 25) : item->count,
            result == 2 ? NULL : (item->vis_name[0] ? item->vis_name : item->item_id));
    }
    return picked;
}

static int feedback_item_category(const struct inq_world *w, const struct inq_world_inv_item *item)
{
    const struct inq_item_def *def = inv_item_def(w, item);
    if (!item->count || !item->item_id[0]) return 4;
    if (!def) return 3;
    /* Equipment types follow slot_for_type in src/sim/world_combat.c. */
    switch (def->type) {
    case 0: case 7: case 8: case 9: case 10: case 11: case 12: return 0;
    case 1: case 2: return 1;
    case 3: return 2;
    default: return 3;
    }
}

static int feedback_item_compare(const struct inq_world *w, const struct inq_world_inv_item *a,
                                 const struct inq_world_inv_item *b)
{
    int ca = feedback_item_category(w, a), cb = feedback_item_category(w, b);
    if (ca != cb) return ca - cb;
    const char *x = a->vis_name[0] ? a->vis_name : a->item_id;
    const char *y = b->vis_name[0] ? b->vis_name : b->item_id;
    while (*x && *y && ascii_lower(*x) == ascii_lower(*y)) { ++x; ++y; }
    return (unsigned char)ascii_lower(*x) - (unsigned char)ascii_lower(*y);
}

bool inq_world_sort_inventory(struct inq_world *w)
{
    if (!w) return false;
    bool changed = false;
    for (size_t i = 0; i < w->inventory_count; ++i) {
        struct inq_world_inv_item *a = &w->inventory[i];
        changed |= a->bag_x != -1 || a->bag_y != -1;
        a->bag_x = a->bag_y = -1;
        if (feedback_item_category(w, a) != 2 || a->max_durability > 0 ||
            a->unidentified || a->unidentified_count || a->worn_count) continue;
        for (size_t j = i + 1; j < w->inventory_count;) {
            struct inq_world_inv_item *b = &w->inventory[j];
            if (eq_ascii_ci(a->item_id, b->item_id) && b->count && b->max_durability <= 0 &&
                !b->unidentified && !b->unidentified_count && !b->worn_count &&
                UINT32_MAX - a->count >= b->count) {
                a->count += b->count;
                --w->inventory_count;
                memmove(b, b + 1, (w->inventory_count - j) * sizeof(*b));
                w->inventory[w->inventory_count] = (struct inq_world_inv_item){0};
                changed = true;
            } else ++j;
        }
    }
    for (size_t i = 1; i < w->inventory_count; ++i) {
        struct inq_world_inv_item item = w->inventory[i];
        size_t j = i;
        while (j && feedback_item_compare(w, &item, &w->inventory[j - 1]) < 0) {
            w->inventory[j] = w->inventory[j - 1]; --j; changed = true;
        }
        w->inventory[j] = item;
    }
    return changed;
}
