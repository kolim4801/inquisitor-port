/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "fmt/fmt_img_internal.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

struct parse_ctx {
    size_t total_nodes;
    size_t total_anims;
    size_t total_frames;
    size_t total_widgets;
    size_t total_subs;
    size_t total_groups;
    size_t total_ids;
    size_t total_zgrid_cells;
};

static void free_anims(struct inq_ani *anims, size_t count)
{
    for (size_t i = 0; i < count; ++i)
        inq_ani_free(&anims[i]);
    free(anims);
}

static void free_groups(struct inq_lgfx_group *groups, size_t count)
{
    for (size_t i = 0; i < count; ++i)
        free(groups[i].ids);
    free(groups);
}

static void free_widgets(struct inq_lgfx_widget *widgets, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        free(widgets[i].subs);
        free(widgets[i].anim_indices);
    }
    free(widgets);
}

static void free_children(struct inq_lgfx_node *children, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        struct inq_lgfx_node *node = &children[i];
        free_anims(node->anims, node->anim_count);
        free(node->zgrid_cells);
        free_widgets(node->widgets, node->widget_count);
        free_groups(node->groups, node->group_count);
        free_children(node->children, node->child_count);
    }
    free(children);
}

void inq_lgfx_free(struct inq_lgfx *out)
{
    if (!out)
        return;
    free_anims(out->anims, out->anim_count);
    free(out->zgrid_cells);
    free_widgets(out->widgets, out->widget_count);
    free_groups(out->groups, out->group_count);
    free_children(out->children, out->child_count);
    for (size_t i = 0; i < out->zone_count; ++i) {
        free(out->zones[i].layer_ids);
        free(out->zones[i].extra_ids);
    }
    free(out->zones);
    memset(out, 0, sizeof(*out));
}

static enum inq_fmt_err parse_anim_array(
    const uint8_t *buf, size_t len, size_t *pos, uint32_t anim_cnt,
    struct parse_ctx *ctx, struct inq_ani **out, size_t *out_cnt)
{
    if (anim_cnt == 0u)
        return INQ_FMT_OK;
    if (anim_cnt > INQ_FMT_LGFX_MAX_ANIMS ||
        anim_cnt > INQ_FMT_LGFX_MAX_TOTAL_ANIMS - ctx->total_anims)
        return INQ_FMT_ERR_OVERFLOW;
    if (anim_cnt > (len - *pos) / 50u)
        return INQ_FMT_ERR_TRUNCATED;

    struct inq_ani *arr = calloc(anim_cnt, sizeof(*arr));
    if (!arr)
        return INQ_FMT_ERR_OOM;
    ctx->total_anims += anim_cnt;
    *out = arr;

    size_t p = *pos;
    for (uint32_t i = 0; i < anim_cnt; ++i) {
        if (p >= len)
            return INQ_FMT_ERR_TRUNCATED;
        uint8_t en = buf[p++];
        if (en > 1u)
            return INQ_FMT_ERR_BAD_DATA;
        enum inq_fmt_err err =
            inq_ani_parse_lgfx_cursor(buf, len, &p, i + 1u < anim_cnt,
                                      INQ_FMT_LGFX_MAX_TOTAL_FRAMES - ctx->total_frames,
                                      &arr[i]);
        if (err != INQ_FMT_OK) {
            inq_ani_free(&arr[i]);
            return err;
        }
        arr[i].enabled = en;
        ctx->total_frames += arr[i].frame_count;
        *out_cnt = i + 1u;
    }
    *pos = p;
    return INQ_FMT_OK;
}

static enum inq_fmt_err parse_zgrid(
    const uint8_t *buf, size_t len, size_t *pos, struct parse_ctx *ctx,
    uint8_t *has_z, uint8_t out_hdr[12],
    uint32_t *out_mw, uint32_t *out_mh, uint32_t *out_cw, uint32_t *out_ch,
    int16_t **cells)
{
    size_t p = *pos;
    if (p >= len)
        return INQ_FMT_ERR_TRUNCATED;
    if (buf[p] > 1u)
        return INQ_FMT_ERR_BAD_DATA;
    if (buf[p] == 0u) {
        ++*pos;
        return INQ_FMT_OK;
    }
    if (len - p < 29u)
        return INQ_FMT_ERR_TRUNCATED;

    uint32_t mw = inq_u32le(buf + p + 13u);
    uint32_t mh = inq_u32le(buf + p + 17u);
    uint32_t cw = inq_u32le(buf + p + 21u);
    uint32_t ch = inq_u32le(buf + p + 25u);
    if (mw > INQ_FMT_ZGRID_MAX_DIM || mh > INQ_FMT_ZGRID_MAX_DIM)
        return INQ_FMT_ERR_OVERFLOW;
    if ((uint64_t)mw * mh > (len - p - 29u) / 2u)
        return INQ_FMT_ERR_TRUNCATED;
    size_t count = (size_t)mw * (size_t)mh;
    if (count > INQ_FMT_LGFX_MAX_TOTAL_ZGRID_CELLS - ctx->total_zgrid_cells)
        return INQ_FMT_ERR_OVERFLOW;

    *has_z = 1u;
    memcpy(out_hdr, buf + p + 1u, 12u);
    *out_mw = mw;
    *out_mh = mh;
    *out_cw = cw;
    *out_ch = ch;
    if (count != 0u) {
        int16_t *grid = malloc(count * sizeof(*grid));
        if (!grid)
            return INQ_FMT_ERR_OOM;
        for (size_t i = 0; i < count; ++i)
            grid[i] = inq_i16le(buf + p + 29u + i * 2u);
        *cells = grid;
        ctx->total_zgrid_cells += count;
    }
    *pos = p + 29u + count * 2u;
    return INQ_FMT_OK;
}

static enum inq_fmt_err capture_anim(
    uint32_t idx, size_t node_anim_count, struct inq_lgfx_widget *w, size_t *cap,
    struct parse_ctx *ctx)
{
    if (idx >= node_anim_count)
        return INQ_FMT_ERR_BAD_DATA;
    if (w->primary_anim_idx < 0 && idx <= (uint32_t)INT32_MAX)
        w->primary_anim_idx = (int32_t)idx;
    if (ctx->total_ids >= INQ_FMT_LGFX_MAX_TOTAL_IDS)
        return INQ_FMT_ERR_OVERFLOW;
    if (w->anim_index_count == *cap) {
        size_t next_cap = *cap ? (*cap * 2u) : 4u;
        size_t rem = INQ_FMT_LGFX_MAX_TOTAL_IDS - ctx->total_ids;
        if (next_cap - w->anim_index_count > rem)
            next_cap = w->anim_index_count + rem;
        uint32_t *arr = realloc(w->anim_indices, next_cap * sizeof(*arr));
        if (!arr)
            return INQ_FMT_ERR_OOM;
        w->anim_indices = arr;
        *cap = next_cap;
    }
    w->anim_indices[w->anim_index_count++] = idx;
    ++ctx->total_ids;
    return INQ_FMT_OK;
}

static enum inq_fmt_err parse_chain15(
    const uint8_t *buf, size_t len, size_t *pos, size_t node_anim_count,
    struct inq_lgfx_widget *w, size_t *cap, struct parse_ctx *ctx)
{
    size_t p = *pos;
    if (len - p < 4u)
        return INQ_FMT_ERR_TRUNCATED;
    uint32_t hc = inq_u32le(buf + p);
    p += 4u;
    if (hc == 0u) {
        *pos = p;
        return INQ_FMT_OK;
    }
    if (hc > 1u)
        return INQ_FMT_ERR_BAD_DATA;

    for (size_t step = 0; step < INQ_FMT_LGFX_MAX_CHAIN; ++step) {
        if (len - p < 16u)
            return INQ_FMT_ERR_TRUNCATED;
        enum inq_fmt_err err = capture_anim(inq_u32le(buf + p), node_anim_count,
                                           w, cap, ctx);
        if (err != INQ_FMT_OK)
            return err;
        p += 15u;
        uint8_t next = buf[p++];
        if (next == 0u) {
            if (len - p < 8u)
                return INQ_FMT_ERR_TRUNCATED;
            *pos = p + 8u;
            return INQ_FMT_OK;
        }
        if (next != 1u)
            return INQ_FMT_ERR_BAD_DATA;
    }
    return INQ_FMT_ERR_OVERFLOW;
}

static enum inq_fmt_err parse_widget_sub1(
    const uint8_t *buf, size_t len, size_t *pos, size_t node_anim_count,
    struct inq_lgfx_widget *w, size_t *cap, struct parse_ctx *ctx)
{
    size_t p = *pos;
    for (size_t step = 0; step < INQ_FMT_LGFX_MAX_CHAIN; ++step) {
        if (len - p < 6u)
            return INQ_FMT_ERR_TRUNCATED;
        enum inq_fmt_err err = capture_anim(inq_u32le(buf + p), node_anim_count,
                                           w, cap, ctx);
        if (err != INQ_FMT_OK)
            return err;
        p += 4u;
        uint8_t has10 = buf[p++];
        if (has10 > 1u)
            return INQ_FMT_ERR_BAD_DATA;
        if (has10 != 0u) {
            if (len - p < 10u)
                return INQ_FMT_ERR_TRUNCATED;
            p += 10u;
        }
        if (p >= len)
            return INQ_FMT_ERR_TRUNCATED;
        uint8_t more = buf[p++];
        if (more == 0u) {
            if (len - p < 8u)
                return INQ_FMT_ERR_TRUNCATED;
            uint32_t has_tail = inq_u32le(buf + p + 4u);
            p += 8u;
            if (has_tail == 1u) {
                err = parse_chain15(buf, len, &p, node_anim_count, w, cap, ctx);
                if (err != INQ_FMT_OK)
                    return err;
            } else if (has_tail == 0u) {
                if (len - p < 4u)
                    return INQ_FMT_ERR_TRUNCATED;
                if (inq_u32le(buf + p) != 0u)
                    return INQ_FMT_ERR_BAD_DATA;
                p += 4u;
            } else {
                return INQ_FMT_ERR_BAD_DATA;
            }
            *pos = p;
            return INQ_FMT_OK;
        }
        if (more != 1u)
            return INQ_FMT_ERR_BAD_DATA;
    }
    return INQ_FMT_ERR_OVERFLOW;
}

/* Item headers share a name length and name at offsets 5 and 9. */
static enum inq_fmt_err parse_item_name(
    const uint8_t *buf, size_t avail, size_t fixed_size,
    char name[INQ_FMT_PATH_MAX], size_t *name_len)
{
    if (avail < fixed_size)
        return INQ_FMT_ERR_TRUNCATED;
    uint32_t nlen = inq_u32le(buf + 5u);
    if (nlen >= INQ_FMT_PATH_MAX)
        return INQ_FMT_ERR_BAD_DATA;
    if ((size_t)nlen > avail - fixed_size)
        return INQ_FMT_ERR_TRUNCATED;
    if (nlen != 0u) {
        if (memchr(buf + 9u, '\0', nlen))
            return INQ_FMT_ERR_BAD_DATA;
        memcpy(name, buf + 9u, nlen);
    }
    name[nlen] = '\0';
    *name_len = nlen;
    return INQ_FMT_OK;
}

static enum inq_fmt_err parse_list1(
    const uint8_t *buf, size_t len, size_t *pos, uint32_t cnt,
    size_t node_anim_count, struct parse_ctx *ctx,
    struct inq_lgfx_widget **out, size_t *out_cnt)
{
    if (cnt == 0u)
        return INQ_FMT_OK;
    if (cnt > INQ_FMT_LGFX_MAX_LIST_ITEMS ||
        cnt > INQ_FMT_LGFX_MAX_TOTAL_WIDGETS - ctx->total_widgets)
        return INQ_FMT_ERR_OVERFLOW;
    if (cnt > (len - *pos) / 24u)
        return INQ_FMT_ERR_TRUNCATED;
    struct inq_lgfx_widget *widgets = calloc(cnt, sizeof(*widgets));
    if (!widgets)
        return INQ_FMT_ERR_OOM;
    ctx->total_widgets += cnt;
    *out = widgets;

    size_t p = *pos;
    for (uint32_t i = 0; i < cnt; ++i) {
        size_t widget_start = p;
        struct inq_lgfx_widget *w = &widgets[i];
        *out_cnt = i + 1u;
        size_t anim_cap = 0u;
        size_t nlen;
        enum inq_fmt_err err =
            parse_item_name(buf + p, len - p, 24u, w->name, &nlen);
        if (err != INQ_FMT_OK)
            return err;
        w->id = inq_u32le(buf + p);
        w->flag = buf[p + 4u];
        w->sub_count = inq_u32le(buf + p + 20u + nlen);
        if (w->sub_count > INQ_FMT_LGFX_MAX_SUB ||
            w->sub_count > INQ_FMT_LGFX_MAX_TOTAL_SUBS - ctx->total_subs)
            return INQ_FMT_ERR_OVERFLOW;
        p += 24u + nlen;
        w->primary_anim_idx = -1;
        if (w->sub_count > 0u) {
            if (w->sub_count > (len - p) / 6u)
                return INQ_FMT_ERR_TRUNCATED;
            w->subs = calloc(w->sub_count, sizeof(*w->subs));
            if (!w->subs)
                return INQ_FMT_ERR_OOM;
            ctx->total_subs += w->sub_count;
        }

        for (uint32_t s = 0; s < w->sub_count; ++s) {
            size_t anim_start = w->anim_index_count;
            if (len - p < 2u)
                return INQ_FMT_ERR_TRUNCATED;
            if (buf[p] != 1u)
                return INQ_FMT_ERR_BAD_DATA;
            uint8_t skind = buf[p + 1u];
            p += 2u;
            if (skind == 0u)
                err = parse_chain15(buf, len, &p, node_anim_count,
                                    w, &anim_cap, ctx);
            else if (skind == 1u)
                err = parse_widget_sub1(buf, len, &p, node_anim_count,
                                        w, &anim_cap, ctx);
            else
                return INQ_FMT_ERR_BAD_DATA;
            if (err != INQ_FMT_OK)
                return err;
            w->subs[s].kind = skind;
            w->subs[s].anim_start = anim_start;
            w->subs[s].anim_count = w->anim_index_count - anim_start;
        }
        struct inq_hash64 wh;
        inq_hash64_init(&wh);
        inq_hash64_bytes(&wh, buf + widget_start, p - widget_start);
        w->payload_hash = inq_hash64_finish(&wh);
    }
    *pos = p;
    return INQ_FMT_OK;
}

static enum inq_fmt_err parse_ids(
    const uint8_t *buf, size_t len, size_t *pos, uint32_t cnt,
    struct parse_ctx *ctx, uint32_t **out, size_t *out_cnt)
{
    if (cnt == 0u)
        return INQ_FMT_OK;
    if (cnt > INQ_FMT_LGFX_MAX_IDS ||
        cnt > INQ_FMT_LGFX_MAX_TOTAL_IDS - ctx->total_ids)
        return INQ_FMT_ERR_OVERFLOW;
    if (cnt > (len - *pos) / 4u)
        return INQ_FMT_ERR_TRUNCATED;
    uint32_t *ids = malloc((size_t)cnt * sizeof(*ids));
    if (!ids)
        return INQ_FMT_ERR_OOM;
    ctx->total_ids += cnt;
    for (size_t i = 0; i < cnt; ++i)
        ids[i] = inq_u32le(buf + *pos + i * 4u);
    *out = ids;
    *out_cnt = cnt;
    *pos += (size_t)cnt * 4u;
    return INQ_FMT_OK;
}

static enum inq_fmt_err parse_list3(
    const uint8_t *buf, size_t len, size_t *pos, uint32_t cnt,
    struct parse_ctx *ctx, struct inq_lgfx_group **out, size_t *out_cnt)
{
    if (cnt == 0u)
        return INQ_FMT_OK;
    if (cnt > INQ_FMT_LGFX_MAX_LIST_ITEMS ||
        cnt > INQ_FMT_LGFX_MAX_TOTAL_GROUPS - ctx->total_groups)
        return INQ_FMT_ERR_OVERFLOW;
    if (cnt > (len - *pos) / 17u)
        return INQ_FMT_ERR_TRUNCATED;
    struct inq_lgfx_group *groups = calloc(cnt, sizeof(*groups));
    if (!groups)
        return INQ_FMT_ERR_OOM;
    ctx->total_groups += cnt;
    *out = groups;

    size_t p = *pos;
    for (uint32_t i = 0; i < cnt; ++i) {
        struct inq_lgfx_group *g = &groups[i];
        *out_cnt = i + 1u;
        size_t nlen;
        enum inq_fmt_err err =
            parse_item_name(buf + p, len - p, 17u, g->name, &nlen);
        if (err != INQ_FMT_OK)
            return err;
        g->id = inq_u32le(buf + p);
        g->flag = buf[p + 4u];
        g->tag = inq_u32le(buf + p + 9u + nlen);
        uint32_t id_cnt = inq_u32le(buf + p + 13u + nlen);
        p += 17u + nlen;
        err = parse_ids(buf, len, &p, id_cnt, ctx, &g->ids, &g->id_count);
        if (err != INQ_FMT_OK)
            return err;
    }
    *pos = p;
    return INQ_FMT_OK;
}

static enum inq_fmt_err parse_list6(
    const uint8_t *buf, size_t len, size_t *pos, uint32_t cnt,
    struct parse_ctx *ctx, struct inq_lgfx_zone **out, size_t *out_cnt)
{
    if (cnt == 0u)
        return INQ_FMT_OK;
    if (cnt > INQ_FMT_LGFX_MAX_LIST_ITEMS)
        return INQ_FMT_ERR_OVERFLOW;
    /* 29B fixed + 4B extra_cnt; empty-ID zones are valid in shipped files (33B min). */
    if (cnt > (len - *pos) / 33u)
        return INQ_FMT_ERR_TRUNCATED;
    struct inq_lgfx_zone *zones = calloc(cnt, sizeof(*zones));
    if (!zones)
        return INQ_FMT_ERR_OOM;
    *out = zones;

    size_t p = *pos;
    for (uint32_t i = 0; i < cnt; ++i) {
        struct inq_lgfx_zone *z = &zones[i];
        *out_cnt = i + 1u;
        if (len - p < 33u)
            return INQ_FMT_ERR_TRUNCATED;
        z->flags = inq_u32le(buf + p);
        for (size_t j = 0; j < 4u; ++j)
            z->rect[j] = inq_i32le(buf + p + 4u + j * 4u);
        z->tag = inq_u32le(buf + p + 20u);
        z->sub_flag = buf[p + 24u];
        uint32_t id_cnt = inq_u32le(buf + p + 25u);
        p += 29u;
        enum inq_fmt_err err =
            parse_ids(buf, len - 4u, &p, id_cnt, ctx,
                      &z->layer_ids, &z->layer_id_count);
        if (err != INQ_FMT_OK)
            return err;
        uint32_t extra_cnt = inq_u32le(buf + p);
        p += 4u;
        err = parse_ids(buf, len, &p, extra_cnt, ctx,
                        &z->extra_ids, &z->extra_id_count);
        if (err != INQ_FMT_OK)
            return err;
    }
    *pos = p;
    return INQ_FMT_OK;
}

static enum inq_fmt_err parse_node_lists(
    const uint8_t *buf, size_t len, size_t *pos, bool is_root, size_t depth,
    struct parse_ctx *ctx, struct inq_lgfx *root, struct inq_lgfx_node *node);

static enum inq_fmt_err parse_list4(
    const uint8_t *buf, size_t len, size_t *pos, uint32_t cnt, size_t depth,
    struct parse_ctx *ctx, struct inq_lgfx_node **out, size_t *out_child_cnt)
{
    if (cnt == 0u)
        return INQ_FMT_OK;
    if (depth + 1u > INQ_FMT_LGFX_MAX_DEPTH ||
        cnt > INQ_FMT_LGFX_MAX_LIST_ITEMS ||
        cnt > INQ_FMT_LGFX_MAX_NODES - ctx->total_nodes)
        return INQ_FMT_ERR_OVERFLOW;
    if (cnt > (len - *pos) / 55u)
        return INQ_FMT_ERR_TRUNCATED;
    struct inq_lgfx_node *children = calloc(cnt, sizeof(*children));
    if (!children)
        return INQ_FMT_ERR_OOM;
    ctx->total_nodes += cnt;
    *out = children;

    size_t p = *pos;
    for (uint32_t i = 0; i < cnt; ++i) {
        struct inq_lgfx_node *child = &children[i];
        *out_child_cnt = i + 1u;
        size_t nlen;
        enum inq_fmt_err err =
            parse_item_name(buf + p, len - p, 34u, child->name, &nlen);
        if (err != INQ_FMT_OK)
            return err;
        child->id = inq_u32le(buf + p);
        child->flag = buf[p + 4u];
        child->node_type = buf[p + 9u + nlen];
        for (size_t j = 0; j < 4u; ++j)
            child->rect[j] = inq_i32le(buf + p + 10u + nlen + j * 4u);
        child->visible_anim_count = inq_u32le(buf + p + 26u + nlen);
        uint32_t anim_cnt = inq_u32le(buf + p + 30u + nlen);
        if (child->visible_anim_count > anim_cnt)
            return INQ_FMT_ERR_BAD_DATA;
        p += 34u + nlen;
        err = parse_anim_array(buf, len, &p, anim_cnt, ctx,
                               &child->anims, &child->anim_count);
        if (err != INQ_FMT_OK)
            return err;
        err = parse_zgrid(buf, len, &p, ctx, &child->has_zgrid,
                          child->zgrid_hdr,
                          &child->zgrid_mw, &child->zgrid_mh,
                          &child->zgrid_cw, &child->zgrid_ch, &child->zgrid_cells);
        if (err != INQ_FMT_OK)
            return err;
        err = parse_node_lists(buf, len, &p, false, depth + 1u, ctx, NULL, child);
        if (err != INQ_FMT_OK)
            return err;
    }
    *pos = p;
    return INQ_FMT_OK;
}

static enum inq_fmt_err parse_node_lists(
    const uint8_t *buf, size_t len, size_t *pos, bool is_root, size_t depth,
    struct parse_ctx *ctx, struct inq_lgfx *root, struct inq_lgfx_node *node)
{
    size_t p = *pos;
    size_t nlists = is_root ? 7u : 5u;
    for (size_t k = 0; k < nlists; ++k) {
        if (len - p < 4u)
            return INQ_FMT_ERR_TRUNCATED;
        uint32_t cnt = inq_u32le(buf + p);
        p += 4u;
        enum inq_fmt_err err = INQ_FMT_OK;
        switch (k) {
        case 0u:
        case 2u:
        case 5u:
            if (cnt > 0u)
                return INQ_FMT_ERR_UNSUPPORTED;
            if (is_root && k == 0u) {
                root->has_tail_counts = 1u;
                root->root_grp_count = 0u;
            }
            break;
        case 1u:
            if (is_root)
                root->root_widget_count = cnt;
            err = parse_list1(buf, len, &p, cnt,
                              is_root ? root->anim_count : node->anim_count, ctx,
                              is_root ? &root->widgets : &node->widgets,
                              is_root ? &root->widget_count : &node->widget_count);
            break;
        case 3u:
            err = parse_list3(buf, len, &p, cnt, ctx,
                              is_root ? &root->groups : &node->groups,
                              is_root ? &root->group_count : &node->group_count);
            break;
        case 4u:
            err = parse_list4(buf, len, &p, cnt, depth, ctx,
                              is_root ? &root->children : &node->children,
                              is_root ? &root->child_count : &node->child_count);
            break;
        case 6u:
            err = parse_list6(buf, len, &p, cnt, ctx,
                              &root->zones, &root->zone_count);
            break;
        }
        if (err != INQ_FMT_OK)
            return err;
    }
    *pos = p;
    return INQ_FMT_OK;
}

enum inq_fmt_err inq_lgfx_parse(const uint8_t *buf, size_t len, struct inq_lgfx *out)
{
    if (!buf || !out)
        return INQ_FMT_ERR_INVALID_ARG;
    memset(out, 0, sizeof(*out));
    if (len < 59u)
        return INQ_FMT_ERR_TRUNCATED;
    if (memcmp(buf, "LGFX", 4u) != 0)
        return INQ_FMT_ERR_BAD_MAGIC;
    uint32_t version = inq_u32le(buf + 4u);
    if (version != 1u)
        return INQ_FMT_ERR_UNSUPPORTED;

    uint32_t nlen = inq_u32le(buf + 30u);
    if (nlen >= INQ_FMT_PATH_MAX)
        return INQ_FMT_ERR_BAD_DATA;
    if ((size_t)nlen > len - 59u)
        return INQ_FMT_ERR_TRUNCATED;
    if (nlen != 0u && memchr(buf + 34u, '\0', nlen))
        return INQ_FMT_ERR_BAD_DATA;

    size_t p = 55u + (size_t)nlen;
    uint32_t anim_cnt = inq_u32le(buf + p);
    p += 4u;
    if (anim_cnt > INQ_FMT_LGFX_MAX_ANIMS)
        return INQ_FMT_ERR_OVERFLOW;

    out->version = version;
    out->root_tag = buf[8];
    for (size_t i = 0; i < 4u; ++i)
        out->root_rect[i] = inq_i32le(buf + 9u + i * 4u);
    out->root_id = inq_u32le(buf + 25u);
    out->root_flag = buf[29];
    if (nlen != 0u)
        memcpy(out->root_name, buf + 34u, nlen);
    out->root_name[nlen] = '\0';
    memcpy(out->root_layout, buf + 34u + nlen, sizeof out->root_layout);

    struct parse_ctx ctx = { .total_nodes = 1u };
    enum inq_fmt_err err =
        parse_anim_array(buf, len, &p, anim_cnt, &ctx, &out->anims, &out->anim_count);
    if (err != INQ_FMT_OK)
        goto fail;
    out->tail_offset = p;
    out->tail_bytes = len - p;

    err = parse_zgrid(buf, len, &p, &ctx, &out->has_zgrid,
                      out->zgrid_hdr,
                      &out->zgrid_mw, &out->zgrid_mh,
                      &out->zgrid_cw, &out->zgrid_ch, &out->zgrid_cells);
    if (err != INQ_FMT_OK)
        goto fail;
    err = parse_node_lists(buf, len, &p, true, 0u, &ctx, out, NULL);
    if (err != INQ_FMT_OK)
        goto fail;
    if (p != len) {
        err = INQ_FMT_ERR_BAD_DATA;
        goto fail;
    }

    out->total_nodes = ctx.total_nodes;
    out->total_anims = ctx.total_anims;
    return INQ_FMT_OK;

fail:
    inq_lgfx_free(out);
    return err;
}
