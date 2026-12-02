/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef INQ_FMT_MAP_H
#define INQ_FMT_MAP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "fmt/fmt_img.h"

#define INQ_FMT_MAP_MAX_DIM 4096u
#define INQ_FMT_MAP_MAX_TILES (4u * 1024u * 1024u)
#define INQ_FMT_MAP_MAX_RECORDS 65536u
#define INQ_FMT_MAP_MAX_SCRIPT_CHARS 65536u
#define INQ_FMT_MAP_MAX_TOTAL_SUBRECORDS 65536u
#define INQ_FMT_MAP_MAX_TOTAL_SCRIPT_BYTES (4u * 1024u * 1024u)

struct inq_map_point { int32_t x, y; };
struct inq_map_rect { int32_t x1, y1, x2, y2; };
struct inq_map_listb { uint8_t raw[48]; };

struct inq_map_region {
    char name[41], dst[41], tag[41], extra[41];
    uint32_t flags;
    struct inq_map_rect *rects;
    size_t rect_count;
    struct inq_map_listb *list_b;
    size_t list_b_count;
};

struct inq_map_npc {
    int32_t x, y;
    uint32_t f8, f12, f98, f102;
    uint8_t b96, b97;
    char id[41], script[41];
    struct inq_map_point *waypoints;
    size_t waypoint_count;
};

struct inq_map_object {
    uint32_t f0, f4, f8, tail_u0, tail_u1;
    int32_t tail_i2;
    uint16_t tail_u3;
    char name[46], tag[31], extra[46];
    struct inq_map_point pos;
    struct inq_map_point *sub_points;
    size_t sub_count;
    char anim_open[41], anim_close[41], anim_closed[41], anim_lock[41];
};

struct inq_map_item {
    uint32_t kind;
    int32_t x, y;
    uint8_t count, sub;
    char item_id[51];
};

struct inq_map_trap {
    uint32_t flags, kind;
    int32_t x1, y1, x2, y2;
    uint8_t raw[168];
};

struct inq_map_script {
    char name[31];
    char *utf8;
    size_t utf8_len;
};

struct inq_map {
    uint32_t w, h, tile_w, tile_h;
    uint32_t *tiles;
    size_t tile_count;
    struct inq_map_region *regions;
    size_t region_count;
    struct inq_map_npc *npcs;
    size_t npc_count;
    struct inq_map_object *objects;
    size_t object_count;
    struct inq_map_item *items;
    size_t item_count;
    struct inq_map_trap *traps;
    size_t trap_count;
    struct inq_map_script *scripts;
    size_t script_count;
};

enum inq_fmt_err inq_map_parse(const uint8_t *buf, size_t len, struct inq_map *out);
void inq_map_free(struct inq_map *map);

#endif
