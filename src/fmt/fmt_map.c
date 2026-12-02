/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "fmt/fmt_map.h"

#include <stdlib.h>
#include <string.h>

struct map_reader {
    const uint8_t *buf;
    size_t len, p;
    enum inq_fmt_err err;
    size_t total_subrecords;
    size_t total_script_bytes;
};

static bool reserve_subrecords(struct map_reader *r, size_t count)
{
    if (count > INQ_FMT_MAP_MAX_TOTAL_SUBRECORDS - r->total_subrecords) {
        r->err = INQ_FMT_ERR_OVERFLOW;
        return false;
    }
    r->total_subrecords += count;
    return true;
}

static uint16_t map_u16le(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | (uint16_t)((uint16_t)p[1] << 8));
}

static uint32_t map_u32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int32_t map_i32le(const uint8_t *p)
{
    uint32_t value = map_u32le(p);
    if (value <= INT32_MAX)
        return (int32_t)value;
    return -1 - (int32_t)(UINT32_MAX - value);
}

static void copy_cstr_field(const uint8_t *src, size_t src_cap,
                            char *dst, size_t dst_cap)
{
    const uint8_t *end = memchr(src, '\0', src_cap);
    size_t prefix = end ? (size_t)(end - src) : src_cap;
    size_t n = prefix < dst_cap ? prefix : dst_cap - 1u;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static const uint8_t *take(struct map_reader *r, size_t n)
{
    if (n > r->len - r->p) {
        r->err = INQ_FMT_ERR_TRUNCATED;
        return NULL;
    }
    const uint8_t *p = r->buf + r->p;
    r->p += n;
    return p;
}

static bool check_count(struct map_reader *r, uint32_t count,
                        uint32_t cap, size_t stride)
{
    if (count > cap) {
        r->err = INQ_FMT_ERR_OVERFLOW;
        return false;
    }
    if ((uint64_t)count > (r->len - r->p) / stride) {
        r->err = INQ_FMT_ERR_TRUNCATED;
        return false;
    }
    return true;
}

static bool record_count(struct map_reader *r, size_t stride, size_t *count)
{
    const uint8_t *p = take(r, 4u);
    if (!p)
        return false;
    uint32_t n = map_u32le(p);
    if (!check_count(r, n, INQ_FMT_MAP_MAX_RECORDS, stride))
        return false;
    *count = n;
    return true;
}

static void *alloc_records(struct map_reader *r, size_t count, size_t size)
{
    if (count == 0u)
        return NULL;
    if (count > SIZE_MAX / size) {
        r->err = INQ_FMT_ERR_OVERFLOW;
        return NULL;
    }
    void *p = calloc(count, size);
    if (!p)
        r->err = INQ_FMT_ERR_OOM;
    return p;
}

static struct inq_map_point decode_point(const uint8_t *p)
{
    return (struct inq_map_point){map_i32le(p), map_i32le(p + 4)};
}

static struct inq_map_rect decode_rect(const uint8_t *p)
{
    return (struct inq_map_rect){map_i32le(p), map_i32le(p + 4),
                                 map_i32le(p + 8), map_i32le(p + 12)};
}

static bool parse_regions(struct map_reader *r, struct inq_map *map)
{
    if (!record_count(r, 172u, &map->region_count))
        return false;
    map->regions = alloc_records(r, map->region_count, sizeof *map->regions);
    if (map->region_count && !map->regions)
        return false;

    for (size_t i = 0; i < map->region_count; ++i) {
        struct inq_map_region *region = &map->regions[i];
        const uint8_t *p = take(r, 164u);
        if (!p)
            return false;
        copy_cstr_field(p, 40u, region->name, sizeof region->name);
        region->flags = map_u32le(p + 40);
        copy_cstr_field(p + 44, 40u, region->dst, sizeof region->dst);
        copy_cstr_field(p + 84, 40u, region->tag, sizeof region->tag);
        copy_cstr_field(p + 124, 40u, region->extra, sizeof region->extra);

        if (!record_count(r, 16u, &region->rect_count) ||
            !reserve_subrecords(r, region->rect_count))
            return false;
        region->rects = alloc_records(r, region->rect_count, sizeof *region->rects);
        if (region->rect_count && !region->rects)
            return false;
        for (size_t j = 0; j < region->rect_count; ++j)
            region->rects[j] = decode_rect(take(r, 16u));

        if (!record_count(r, 48u, &region->list_b_count) ||
            !reserve_subrecords(r, region->list_b_count))
            return false;
        region->list_b = alloc_records(r, region->list_b_count, sizeof *region->list_b);
        if (region->list_b_count && !region->list_b)
            return false;
        for (size_t j = 0; j < region->list_b_count; ++j)
            memcpy(region->list_b[j].raw, take(r, 48u), 48u);
    }
    return true;
}

static bool parse_npcs(struct map_reader *r, struct inq_map *map)
{
    if (!record_count(r, 110u, &map->npc_count))
        return false;
    map->npcs = alloc_records(r, map->npc_count, sizeof *map->npcs);
    if (map->npc_count && !map->npcs)
        return false;

    for (size_t i = 0; i < map->npc_count; ++i) {
        struct inq_map_npc *npc = &map->npcs[i];
        const uint8_t *p = take(r, 106u);
        if (!p)
            return false;
        npc->x = map_i32le(p);
        npc->y = map_i32le(p + 4);
        npc->f8 = map_u32le(p + 8);
        npc->f12 = map_u32le(p + 12);
        copy_cstr_field(p + 16, 40u, npc->id, sizeof npc->id);
        copy_cstr_field(p + 56, 40u, npc->script, sizeof npc->script);
        npc->b96 = p[96];
        npc->b97 = p[97];
        npc->f98 = map_u32le(p + 98);
        npc->f102 = map_u32le(p + 102);

        if (!record_count(r, 8u, &npc->waypoint_count) ||
            !reserve_subrecords(r, npc->waypoint_count))
            return false;
        npc->waypoints = alloc_records(r, npc->waypoint_count, sizeof *npc->waypoints);
        if (npc->waypoint_count && !npc->waypoints)
            return false;
        for (size_t j = 0; j < npc->waypoint_count; ++j)
            npc->waypoints[j] = decode_point(take(r, 8u));
    }
    return true;
}

static bool parse_objects(struct map_reader *r, struct inq_map *map)
{
    if (!record_count(r, 318u, &map->object_count))
        return false;
    map->objects = alloc_records(r, map->object_count, sizeof *map->objects);
    if (map->object_count && !map->objects)
        return false;

    for (size_t i = 0; i < map->object_count; ++i) {
        struct inq_map_object *obj = &map->objects[i];
        const uint8_t *p = take(r, 136u);
        if (!p)
            return false;
        obj->f0 = map_u32le(p);
        obj->f4 = map_u32le(p + 4);
        obj->f8 = map_u32le(p + 8);
        copy_cstr_field(p + 12, 40u, obj->name, sizeof obj->name);
        copy_cstr_field(p + 52, 40u, obj->tag, sizeof obj->tag);
        copy_cstr_field(p + 92, 40u, obj->extra, sizeof obj->extra);
        uint32_t count = map_u32le(p + 132);
        if (count > INQ_FMT_MAP_MAX_RECORDS) {
            r->err = INQ_FMT_ERR_OVERFLOW;
            return false;
        }
        p = take(r, 8u);
        if (!p || !check_count(r, count, INQ_FMT_MAP_MAX_RECORDS, 8u))
            return false;
        if (!reserve_subrecords(r, count))
            return false;
        obj->pos = decode_point(p);
        obj->sub_count = count;
        obj->sub_points = alloc_records(r, obj->sub_count, sizeof *obj->sub_points);
        if (obj->sub_count && !obj->sub_points)
            return false;
        for (size_t j = 0; j < obj->sub_count; ++j)
            obj->sub_points[j] = decode_point(take(r, 8u));

        p = take(r, 174u);
        if (!p)
            return false;
        copy_cstr_field(p, 40u, obj->anim_open, sizeof obj->anim_open);
        copy_cstr_field(p + 40, 40u, obj->anim_close, sizeof obj->anim_close);
        copy_cstr_field(p + 80, 40u, obj->anim_closed, sizeof obj->anim_closed);
        copy_cstr_field(p + 120, 40u, obj->anim_lock, sizeof obj->anim_lock);
        obj->tail_u0 = map_u32le(p + 160);
        obj->tail_u1 = map_u32le(p + 164);
        obj->tail_i2 = map_i32le(p + 168);
        obj->tail_u3 = map_u16le(p + 172);
    }
    return true;
}

static bool parse_items(struct map_reader *r, struct inq_map *map)
{
    if (!record_count(r, 64u, &map->item_count))
        return false;
    map->items = alloc_records(r, map->item_count, sizeof *map->items);
    if (map->item_count && !map->items)
        return false;
    for (size_t i = 0; i < map->item_count; ++i) {
        struct inq_map_item *item = &map->items[i];
        const uint8_t *p = take(r, 64u);
        item->kind = map_u32le(p);
        item->x = map_i32le(p + 4);
        item->y = map_i32le(p + 8);
        item->count = p[12];
        item->sub = p[13];
        copy_cstr_field(p + 14, 50u, item->item_id, sizeof item->item_id);
    }
    return true;
}

static bool parse_traps(struct map_reader *r, struct inq_map *map)
{
    if (!record_count(r, 168u, &map->trap_count))
        return false;
    map->traps = alloc_records(r, map->trap_count, sizeof *map->traps);
    if (map->trap_count && !map->traps)
        return false;
    for (size_t i = 0; i < map->trap_count; ++i) {
        struct inq_map_trap *trap = &map->traps[i];
        const uint8_t *p = take(r, 168u);
        memcpy(trap->raw, p, sizeof trap->raw);
        trap->flags = map_u32le(p);
        trap->kind = map_u32le(p + 4);
        trap->x1 = map_i32le(p + 24);
        trap->y1 = map_i32le(p + 28);
        trap->x2 = map_i32le(p + 32);
        trap->y2 = map_i32le(p + 36);
    }
    return true;
}

static size_t encode_utf8(uint32_t cp, unsigned char bytes[4])
{
    if (cp < 0x80u) {
        bytes[0] = (unsigned char)cp;
        return 1u;
    }
    if (cp < 0x800u) {
        bytes[0] = (unsigned char)(0xc0u | (cp >> 6));
        bytes[1] = (unsigned char)(0x80u | (cp & 0x3fu));
        return 2u;
    }
    if (cp < 0x10000u) {
        bytes[0] = (unsigned char)(0xe0u | (cp >> 12));
        bytes[1] = (unsigned char)(0x80u | ((cp >> 6) & 0x3fu));
        bytes[2] = (unsigned char)(0x80u | (cp & 0x3fu));
        return 3u;
    }
    bytes[0] = (unsigned char)(0xf0u | (cp >> 18));
    bytes[1] = (unsigned char)(0x80u | ((cp >> 12) & 0x3fu));
    bytes[2] = (unsigned char)(0x80u | ((cp >> 6) & 0x3fu));
    bytes[3] = (unsigned char)(0x80u | (cp & 0x3fu));
    return 4u;
}

static bool convert_script(const uint8_t *p, size_t units, char *out, size_t *len)
{
    size_t written = 0;
    for (size_t i = 0; i < units; ++i) {
        uint32_t cp = map_u16le(p + 2u * i);
        if (cp == 0u || (cp >= 0xdc00u && cp <= 0xdfffu))
            return false;
        if (cp >= 0xd800u && cp <= 0xdbffu) {
            if (++i == units)
                return false;
            uint32_t low = map_u16le(p + 2u * i);
            if (low < 0xdc00u || low > 0xdfffu)
                return false;
            cp = 0x10000u + ((cp - 0xd800u) << 10) + (low - 0xdc00u);
        }
        unsigned char bytes[4];
        size_t n = encode_utf8(cp, bytes);
        if (out)
            memcpy(out + written, bytes, n);
        written += n;
    }
    if (out)
        out[written] = '\0';
    *len = written;
    return true;
}

static bool parse_scripts(struct map_reader *r, struct inq_map *map)
{
    if (!record_count(r, 34u, &map->script_count))
        return false;
    map->scripts = alloc_records(r, map->script_count, sizeof *map->scripts);
    if (map->script_count && !map->scripts)
        return false;

    for (size_t i = 0; i < map->script_count; ++i) {
        struct inq_map_script *script = &map->scripts[i];
        const uint8_t *p = take(r, 34u);
        if (!p)
            return false;
        copy_cstr_field(p, 30u, script->name, sizeof script->name);
        uint32_t count = map_u32le(p + 30);
        if (!check_count(r, count, INQ_FMT_MAP_MAX_SCRIPT_CHARS, 2u))
            return false;
        size_t units = count;
        p = take(r, 2u * units);
        if (units && map_u16le(p + 2u * (units - 1u)) == 0u)
            --units;
        if (!convert_script(p, units, NULL, &script->utf8_len)) {
            r->err = INQ_FMT_ERR_BAD_DATA;
            return false;
        }
        if (script->utf8_len > INQ_FMT_MAP_MAX_TOTAL_SCRIPT_BYTES - r->total_script_bytes) {
            r->err = INQ_FMT_ERR_OVERFLOW;
            return false;
        }
        r->total_script_bytes += script->utf8_len;
        script->utf8 = malloc(script->utf8_len + 1u);
        if (!script->utf8) {
            r->err = INQ_FMT_ERR_OOM;
            return false;
        }
        convert_script(p, units, script->utf8, &script->utf8_len);
    }
    return true;
}

void inq_map_free(struct inq_map *map)
{
    if (!map)
        return;
    for (size_t i = 0; map->regions && i < map->region_count; ++i) {
        free(map->regions[i].rects);
        free(map->regions[i].list_b);
    }
    for (size_t i = 0; map->npcs && i < map->npc_count; ++i)
        free(map->npcs[i].waypoints);
    for (size_t i = 0; map->objects && i < map->object_count; ++i)
        free(map->objects[i].sub_points);
    for (size_t i = 0; map->scripts && i < map->script_count; ++i)
        free(map->scripts[i].utf8);
    free(map->tiles);
    free(map->regions);
    free(map->npcs);
    free(map->objects);
    free(map->items);
    free(map->traps);
    free(map->scripts);
    *map = (struct inq_map){0};
}

enum inq_fmt_err inq_map_parse(const uint8_t *buf, size_t len, struct inq_map *out)
{
    if (!out)
        return INQ_FMT_ERR_INVALID_ARG;
    *out = (struct inq_map){0};
    if (!buf)
        return INQ_FMT_ERR_INVALID_ARG;
    if (len < 20u)
        return INQ_FMT_ERR_TRUNCATED;
    if (memcmp(buf, "MAP&", 4u) != 0)
        return INQ_FMT_ERR_BAD_MAGIC;

    struct inq_map map = {0};
    struct map_reader r = {buf, len, 20u, INQ_FMT_OK, 0u, 0u};
    map.w = map_u32le(buf + 4);
    map.h = map_u32le(buf + 8);
    map.tile_w = map_u32le(buf + 12);
    map.tile_h = map_u32le(buf + 16);
    if (!map.w || !map.h || !map.tile_w || !map.tile_h)
        return INQ_FMT_ERR_BAD_DATA;
    uint64_t count = (uint64_t)map.w * map.h;
    if (map.w > INQ_FMT_MAP_MAX_DIM || map.h > INQ_FMT_MAP_MAX_DIM ||
        count > INQ_FMT_MAP_MAX_TILES)
        return INQ_FMT_ERR_OVERFLOW;
    if (count > (len - 20u) / 4u)
        return INQ_FMT_ERR_TRUNCATED;
    map.tile_count = (size_t)count;
    map.tiles = alloc_records(&r, map.tile_count, sizeof *map.tiles);
    if (!map.tiles)
        goto fail;
    for (size_t i = 0; i < map.tile_count; ++i)
        map.tiles[i] = map_u32le(take(&r, 4u));

    if (!parse_regions(&r, &map) || !parse_npcs(&r, &map) ||
        !parse_objects(&r, &map) || !parse_items(&r, &map) ||
        !parse_traps(&r, &map))
        goto fail;

    const uint8_t *p = take(&r, 4u);
    if (!p)
        goto fail;
    if (map_u32le(p) != 0u) {
        r.err = INQ_FMT_ERR_UNSUPPORTED;
        goto fail;
    }
    if (!parse_scripts(&r, &map))
        goto fail;
    p = take(&r, 4u);
    if (!p)
        goto fail;
    if (map_u32le(p) != 0u || r.p != len) {
        r.err = INQ_FMT_ERR_BAD_DATA;
        goto fail;
    }
    *out = map;
    return INQ_FMT_OK;

fail:
    inq_map_free(&map);
    return r.err;
}
