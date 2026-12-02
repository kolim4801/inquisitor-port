/* SPDX-License-Identifier: GPL-3.0-or-later */

#include "core/core.h"
#include "fmt/fmt_map.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "line %d: %s\n", __LINE__, #expr); \
        return EXIT_FAILURE; \
    } \
} while (0)

struct fixture {
    uint8_t bytes[2048];
    size_t len;
    size_t sec5, script_len, script_text, footer;
};

static void put_le(uint8_t *dst, uint32_t value, size_t width)
{
    for (size_t i = 0; i < width; ++i) {
        dst[i] = (uint8_t)value;
        value >>= 8;
    }
}

static void number(struct fixture *f, uint32_t value, size_t width)
{
    put_le(f->bytes + f->len, value, width);
    f->len += width;
}

static void u32(struct fixture *f, uint32_t value)
{
    number(f, value, 4);
}

static void field(struct fixture *f, const char *value, size_t width)
{
    memcpy(f->bytes + f->len, value, strlen(value));
    f->len += width;
}

static void make_fixture(struct fixture *f)
{
    static const uint16_t script[] = {
        'o', 'k', 0x0159, 0xd83d, 0xde00, '!', 0
    };

    field(f, "MAP&", 4);
    u32(f, 2);
    u32(f, 2);
    u32(f, 16);
    u32(f, 20);
    for (uint32_t tile = 1; tile <= 4; ++tile)
        u32(f, tile);

    u32(f, 1);
    put_le(f->bytes + f->len + 6, 0xdeadbeef, 4);
    field(f, "zone0", 40);
    u32(f, 7);
    field(f, "next_zone", 40);
    field(f, "tag0", 40);
    field(f, "extra0", 40);
    u32(f, 1);
    u32(f, 10);
    u32(f, 20);
    u32(f, 30);
    u32(f, 40);
    u32(f, 1);
    for (uint32_t i = 0; i < 48; ++i)
        number(f, i, 1);

    u32(f, 1);
    u32(f, 100);
    u32(f, 200);
    u32(f, 8);
    u32(f, 12);
    field(f, "guard", 40);
    field(f, "on_talk", 40);
    number(f, 96, 1);
    number(f, 97, 1);
    u32(f, 98);
    u32(f, 102);
    u32(f, 1);
    u32(f, 150);
    u32(f, 250);

    u32(f, 1);
    u32(f, 11);
    u32(f, 22);
    u32(f, 33);
    field(f, "crate", 45);
    field(f, "obj_tag", 30);
    field(f, "dum_mestansky_dum_interier_patro", 45);
    u32(f, 1);
    u32(f, 300);
    u32(f, 400);
    u32(f, 310);
    u32(f, 410);
    field(f, "open_a", 40);
    field(f, "close_a", 40);
    field(f, "closed_a", 40);
    field(f, "lock_a", 40);
    u32(f, 44);
    u32(f, 55);
    u32(f, UINT32_C(0xfffffffa));
    number(f, 9, 2);

    u32(f, 1);
    u32(f, 3);
    u32(f, 50);
    u32(f, 60);
    number(f, 2, 1);
    number(f, 1, 1);
    field(f, "tonic", 50);

    u32(f, 1);
    u32(f, 2);
    u32(f, 1);
    f->len += 16;
    u32(f, 1);
    u32(f, 2);
    u32(f, 3);
    u32(f, 4);
    f->len += 168 - 40;

    f->sec5 = f->len;
    u32(f, 0);

    u32(f, 1);
    field(f, "trig0", 30);
    f->script_len = f->len;
    u32(f, 7);
    f->script_text = f->len;
    for (size_t i = 0; i < sizeof(script) / sizeof(script[0]); ++i)
        number(f, script[i], 2);

    f->footer = f->len;
    u32(f, 0);
}

static int verify_map(const struct inq_map *map)
{
    static const char zone_name[41] = "zone0";
    static const char script_text[] = "ok\xc5\x99\xf0\x9f\x98\x80!";
    static const uint8_t trap_raw[168] = {
        [0] = 2, [4] = 1, [24] = 1, [28] = 2, [32] = 3, [36] = 4
    };

    CHECK(map->w == 2 && map->h == 2);
    CHECK(map->tile_w == 16 && map->tile_h == 20);
    CHECK(map->tile_count == 4 && map->tiles != NULL);
    for (size_t i = 0; i < map->tile_count; ++i)
        CHECK(map->tiles[i] == i + 1);

    CHECK(map->region_count == 1 && map->regions != NULL);
    const struct inq_map_region *region = &map->regions[0];
    CHECK(memcmp(region->name, zone_name, sizeof(zone_name)) == 0);
    CHECK(strcmp(region->dst, "next_zone") == 0 && region->flags == 7);
    CHECK(strcmp(region->tag, "tag0") == 0);
    CHECK(strcmp(region->extra, "extra0") == 0);
    CHECK(region->rect_count == 1 && region->rects != NULL);
    CHECK(region->rects[0].x1 == 10 && region->rects[0].y1 == 20);
    CHECK(region->rects[0].x2 == 30 && region->rects[0].y2 == 40);
    CHECK(region->list_b_count == 1 && region->list_b != NULL);
    for (size_t i = 0; i < sizeof(region->list_b[0].raw); ++i)
        CHECK(region->list_b[0].raw[i] == i);

    CHECK(map->npc_count == 1 && map->npcs != NULL);
    const struct inq_map_npc *npc = &map->npcs[0];
    CHECK(npc->x == 100 && npc->y == 200);
    CHECK(npc->f8 == 8 && npc->f12 == 12);
    CHECK(npc->b96 == 96 && npc->b97 == 97);
    CHECK(npc->f98 == 98 && npc->f102 == 102);
    CHECK(strcmp(npc->id, "guard") == 0);
    CHECK(strcmp(npc->script, "on_talk") == 0);
    CHECK(npc->waypoint_count == 1 && npc->waypoints != NULL);
    CHECK(npc->waypoints[0].x == 150 && npc->waypoints[0].y == 250);

    CHECK(map->object_count == 1 && map->objects != NULL);
    const struct inq_map_object *obj = &map->objects[0];
    CHECK(obj->f0 == 11 && obj->f4 == 22 && obj->f8 == 33);
    CHECK(strcmp(obj->name, "crate") == 0);
    CHECK(strcmp(obj->tag, "obj_tag") == 0);
    CHECK(strcmp(obj->extra, "dum_mestansky_dum_interier_patro") == 0);
    CHECK(obj->pos.x == 300 && obj->pos.y == 400);
    CHECK(obj->sub_count == 1 && obj->sub_points != NULL);
    CHECK(obj->sub_points[0].x == 310 && obj->sub_points[0].y == 410);
    CHECK(strcmp(obj->anim_open, "open_a") == 0);
    CHECK(strcmp(obj->anim_close, "close_a") == 0);
    CHECK(strcmp(obj->anim_closed, "closed_a") == 0);
    CHECK(strcmp(obj->anim_lock, "lock_a") == 0);
    CHECK(obj->tail_u0 == 44 && obj->tail_u1 == 55);
    CHECK(obj->tail_i2 == -6 && obj->tail_u3 == 9);

    CHECK(map->item_count == 1 && map->items != NULL);
    const struct inq_map_item *item = &map->items[0];
    CHECK(item->kind == 3 && item->x == 50 && item->y == 60);
    CHECK(item->count == 2 && item->sub == 1);
    CHECK(strcmp(item->item_id, "tonic") == 0);

    CHECK(map->trap_count == 1 && map->traps != NULL);
    const struct inq_map_trap *trap = &map->traps[0];
    CHECK(trap->flags == 2 && trap->kind == 1);
    CHECK(trap->x1 == 1 && trap->y1 == 2 && trap->x2 == 3 && trap->y2 == 4);
    CHECK(memcmp(trap->raw, trap_raw, sizeof(trap_raw)) == 0);

    CHECK(map->script_count == 1 && map->scripts != NULL);
    const struct inq_map_script *script = &map->scripts[0];
    CHECK(strcmp(script->name, "trig0") == 0);
    CHECK(script->utf8 != NULL && script->utf8_len == 9);
    CHECK(memcmp(script->utf8, script_text, sizeof(script_text)) == 0);
    return EXIT_SUCCESS;
}

static enum inq_fmt_err parse_error(const uint8_t *bytes, size_t len)
{
    struct inq_map map = {0};
    enum inq_fmt_err err = inq_map_parse(bytes, len, &map);

    inq_map_free(&map);
    return err;
}

static enum inq_fmt_err changed(const struct fixture *f, size_t offset,
                                uint32_t value, size_t width)
{
    struct fixture copy = *f;

    put_le(copy.bytes + offset, value, width);
    return parse_error(copy.bytes, copy.len);
}

int main(void)
{
    struct fixture f = {0};
    struct inq_map map = {0};
    struct fixture large;
    char summary[256];
    int verified, summary_len;

    make_fixture(&f);
    CHECK(inq_map_parse(f.bytes, f.len, &map) == INQ_FMT_OK);
    verified = verify_map(&map);
    if (verified == EXIT_SUCCESS) {
        summary_len = snprintf(
            summary, sizeof(summary),
            "%" PRIu32 "x%" PRIu32 "/%" PRIu32 "x%" PRIu32
            " %zu %zu %zu %zu %zu %zu %zu %s %s %s %s %s %s",
            map.w, map.h, map.tile_w, map.tile_h, map.tile_count,
            map.region_count, map.npc_count, map.object_count,
            map.item_count, map.trap_count, map.script_count,
            map.regions[0].name, map.npcs[0].id, map.objects[0].name,
            map.items[0].item_id, map.scripts[0].name, map.scripts[0].utf8);
    } else {
        summary_len = -1;
    }
    inq_map_free(&map);
    CHECK(verified == EXIT_SUCCESS);
    CHECK(summary_len >= 0 && (size_t)summary_len < sizeof(summary));

    CHECK(parse_error(NULL, f.len) == INQ_FMT_ERR_INVALID_ARG);
    CHECK(inq_map_parse(f.bytes, f.len, NULL) == INQ_FMT_ERR_INVALID_ARG);
    CHECK(parse_error(f.bytes, 19) == INQ_FMT_ERR_TRUNCATED);
    CHECK(parse_error(f.bytes, f.len - 1u) == INQ_FMT_ERR_TRUNCATED);
    CHECK(changed(&f, 0, UINT32_C(0x21444142), 4) == INQ_FMT_ERR_BAD_MAGIC);
    CHECK(changed(&f, 4, 0, 4) == INQ_FMT_ERR_BAD_DATA);
    CHECK(changed(&f, 12, 0, 4) == INQ_FMT_ERR_BAD_DATA);
    CHECK(changed(&f, 4, INQ_FMT_MAP_MAX_DIM + 1u, 4) == INQ_FMT_ERR_OVERFLOW);
    large = f;
    put_le(large.bytes + 4, INQ_FMT_MAP_MAX_DIM, 4);
    put_le(large.bytes + 8, INQ_FMT_MAP_MAX_TILES / INQ_FMT_MAP_MAX_DIM + 1u, 4);
    CHECK(parse_error(large.bytes, large.len) == INQ_FMT_ERR_OVERFLOW);
    CHECK(changed(&f, f.sec5, 1, 4) == INQ_FMT_ERR_UNSUPPORTED);
    CHECK(changed(&f, f.footer, 1, 4) == INQ_FMT_ERR_BAD_DATA);
    CHECK(parse_error(f.bytes, f.len + 1u) == INQ_FMT_ERR_BAD_DATA);
    CHECK(changed(&f, f.script_text + 2, 0, 2) == INQ_FMT_ERR_BAD_DATA);
    CHECK(changed(&f, f.script_text + 8, 'x', 2) == INQ_FMT_ERR_BAD_DATA);
    CHECK(changed(&f, f.script_len, INQ_FMT_MAP_MAX_SCRIPT_CHARS + 1u, 4)
          == INQ_FMT_ERR_OVERFLOW);

    struct inq_hash64 hash;
    inq_hash64_init(&hash);
    inq_hash64_bytes(&hash, summary, (size_t)summary_len);
    printf("FMT5_MAP_DIGEST=0x%016" PRIx64 "\n", inq_hash64_finish(&hash));
    return EXIT_SUCCESS;
}
