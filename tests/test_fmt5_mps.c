/* SPDX-License-Identifier: GPL-3.0-or-later */

#include "core/core.h"
#include "fmt/fmt_mps.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); \
        exit(EXIT_FAILURE); \
    } \
} while (0)

enum { HEADER_BYTES = 8, QUAD_BYTES = 20 + 4 * 12 };

static void put_u16(uint8_t *dst, uint16_t value)
{
    dst[0] = (uint8_t)value;
    dst[1] = (uint8_t)(value >> 8);
}

static void put_u32(uint8_t *dst, uint32_t value)
{
    for (unsigned i = 0; i < 4; ++i)
        dst[i] = (uint8_t)(value >> (i * 8));
}

static void write_header(uint8_t *dst, uint32_t count)
{
    memcpy(dst, "MPSC", 4);
    put_u32(dst + 4, count);
}

static void write_quad(uint8_t *dst, int32_t min_x, int32_t min_y,
                       int32_t max_x, int32_t max_y)
{
    const int32_t x[] = { min_x, max_x, max_x, min_x };
    const int32_t y[] = { min_y, min_y, max_y, max_y };

    put_u16(dst, QUAD_BYTES);
    put_u16(dst + 2, 0);
    for (uint32_t i = 0; i < 4; ++i) {
        uint8_t *vert = dst + 20 + 12 * i;

        put_u32(dst + 4 + 4 * i, i + 1);
        put_u32(vert, (uint32_t)x[i]);
        put_u32(vert + 4, (uint32_t)y[i]);
        put_u32(vert + 8, i);
    }
}

static void check_bounds(const struct inq_mps_poly *poly, int32_t min_x,
                         int32_t min_y, int32_t max_x, int32_t max_y)
{
    CHECK(poly->min_x == min_x && poly->min_y == min_y);
    CHECK(poly->max_x == max_x && poly->max_y == max_y);
}

static void hash_mesh(struct inq_hash64 *hash, const struct inq_mps *mesh)
{
    inq_hash64_u64_le(hash, mesh->poly_count);
    inq_hash64_u64_le(hash, mesh->vert_count);
    for (size_t i = 0; i < mesh->poly_count; ++i) {
        const struct inq_mps_poly *poly = &mesh->polys[i];

        inq_hash64_u32_le(hash, poly->flags);
        inq_hash64_u32_le(hash, poly->vert_start);
        inq_hash64_u32_le(hash, poly->vert_count);
        inq_hash64_u32_le(hash, poly->c0);
        inq_hash64_u32_le(hash, poly->c1);
        inq_hash64_u32_le(hash, poly->c2);
        inq_hash64_i64_le(hash, poly->min_x);
        inq_hash64_i64_le(hash, poly->min_y);
        inq_hash64_i64_le(hash, poly->max_x);
        inq_hash64_i64_le(hash, poly->max_y);
    }
    for (size_t i = 0; i < mesh->vert_count; ++i) {
        const struct inq_mps_vert *vert = &mesh->verts[i];

        inq_hash64_i64_le(hash, vert->x);
        inq_hash64_i64_le(hash, vert->y);
        inq_hash64_u32_le(hash, vert->edge);
    }
}

static void check_error(const uint8_t *buf, size_t len, enum inq_fmt_err expected)
{
    struct inq_mps mesh = { 0 };

    CHECK(inq_mps_parse(buf, len, &mesh) == expected);
    inq_mps_free(&mesh);
}

int main(void)
{
    uint8_t buf[HEADER_BYTES + 2 * QUAD_BYTES + 1] = { 0 };
    const size_t len = sizeof(buf) - 1;
    struct inq_mps mesh = { 0 };
    struct inq_hash64 hash;
    size_t index = 2;

    inq_hash64_init(&hash);
    write_header(buf, 2);
    write_quad(buf + HEADER_BYTES, 0, 0, 100, 80);
    write_quad(buf + HEADER_BYTES + QUAD_BYTES, 200, 200, 300, 300);
    CHECK(inq_mps_parse(buf, len, &mesh) == INQ_FMT_OK);
    CHECK(mesh.poly_count == 2 && mesh.vert_count == 8);
    check_bounds(&mesh.polys[0], 0, 0, 100, 80);
    check_bounds(&mesh.polys[1], 200, 200, 300, 300);
    CHECK(inq_mps_point_in_poly(&mesh, 0, 50, 40));
    CHECK(inq_mps_point_in_poly(&mesh, 0, 100, 80));
    CHECK(inq_mps_point_in_poly(&mesh, 0, 100, 40));
    CHECK(inq_mps_point_in_poly(&mesh, 1, 250, 250));
    CHECK(!inq_mps_point_in_poly(&mesh, 0, 101, 40));
    CHECK(!inq_mps_point_in_poly(&mesh, 1, 50, 40));
    CHECK(inq_mps_point_walkable(&mesh, 50, 40, &index) && index == 0);
    CHECK(inq_mps_point_walkable(&mesh, 250, 250, &index) && index == 1);
    CHECK(!inq_mps_point_walkable(&mesh, 150, 150, &index));
    hash_mesh(&hash, &mesh);
    inq_mps_free(&mesh);

    buf[0] = 'X';
    check_error(buf, len, INQ_FMT_ERR_BAD_MAGIC);
    buf[0] = 'M';
    check_error(buf, HEADER_BYTES - 1, INQ_FMT_ERR_TRUNCATED);
    check_error(buf, len - 1, INQ_FMT_ERR_TRUNCATED);
    put_u16(buf + HEADER_BYTES, QUAD_BYTES - 1);
    check_error(buf, len, INQ_FMT_ERR_BAD_DATA);
    put_u16(buf + HEADER_BYTES, QUAD_BYTES);
    put_u32(buf + HEADER_BYTES + 4, 3);
    check_error(buf, len, INQ_FMT_ERR_BAD_DATA);
    put_u32(buf + HEADER_BYTES + 4, 1);
    check_error(buf, sizeof(buf), INQ_FMT_ERR_BAD_DATA);
    write_header(buf, INQ_FMT_MPS_MAX_POLYS + 1u);
    check_error(buf, HEADER_BYTES, INQ_FMT_ERR_OVERFLOW);

    uint8_t deg[HEADER_BYTES + 20 + 2 * 12] = { 0 };
    write_header(deg, 1);
    put_u16(deg + HEADER_BYTES, 20 + 12);
    put_u32(deg + HEADER_BYTES + 4, 1);
    put_u32(deg + HEADER_BYTES + 8, 1);
    put_u32(deg + HEADER_BYTES + 12, 1);
    put_u32(deg + HEADER_BYTES + 16, 1);
    check_error(deg, HEADER_BYTES + 20 + 12, INQ_FMT_ERR_BAD_DATA);
    put_u16(deg + HEADER_BYTES, 20 + 24);
    put_u32(deg + HEADER_BYTES + 8, 2);
    put_u32(deg + HEADER_BYTES + 12, 2);
    put_u32(deg + HEADER_BYTES + 16, 2);
    check_error(deg, sizeof(deg), INQ_FMT_ERR_BAD_DATA);

    struct inq_mps_vert seg_verts[2] = { { 0, 0, 0 }, { 20, 20, 1 } };
    struct inq_mps_poly seg_poly = { 0, 0, 2, 1, 2, 2, 0, 0, 20, 20 };
    struct inq_mps seg_mesh = { &seg_poly, 1, seg_verts, 2 };
    CHECK(!inq_mps_point_in_poly(&seg_mesh, 0, 10, 10));
    CHECK(!inq_mps_point_walkable(&seg_mesh, 10, 10, &index));
    seg_poly.vert_count = 1;
    CHECK(!inq_mps_point_in_poly(&seg_mesh, 0, 0, 0));
    CHECK(!inq_mps_point_walkable(&seg_mesh, 0, 0, &index));

    write_header(buf, 1);
    write_quad(buf + HEADER_BYTES, -1000000000, -1000000000,
               1000000000, 1000000000);
    mesh = (struct inq_mps){ 0 };
    CHECK(inq_mps_parse(buf, HEADER_BYTES + QUAD_BYTES, &mesh) == INQ_FMT_OK);
    CHECK(inq_mps_point_in_poly(&mesh, 0, 0, 0));
    CHECK(inq_mps_point_in_poly(&mesh, 0, 999999999, 999999999));
    CHECK(inq_mps_point_in_poly(&mesh, 0, -1000000000, 0));
    CHECK(!inq_mps_point_in_poly(&mesh, 0, 1000000001, 0));
    hash_mesh(&hash, &mesh);
    inq_mps_free(&mesh);

    printf("FMT5_MPS_DIGEST=0x%016" PRIx64 "\n", inq_hash64_finish(&hash));
    return EXIT_SUCCESS;
}
