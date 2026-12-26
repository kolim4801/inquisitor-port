/* SPDX-License-Identifier: GPL-3.0-or-later */

#include "fmt/fmt_mps.h"
#include "fmt/fmt_img_internal.h"

#include <stdlib.h>
#include <string.h>

#define MPS_GRID_SIDE 32u
#define MPS_GRID_CELLS (MPS_GRID_SIDE * MPS_GRID_SIDE)

static bool build_grid(struct inq_mps *mesh)
{
    if (mesh->poly_count > UINT32_MAX) return false;
    if (mesh->poly_count == 0u)
        return true;
    int32_t min_x = mesh->polys[0].min_x, max_x = mesh->polys[0].max_x;
    int32_t min_y = mesh->polys[0].min_y, max_y = mesh->polys[0].max_y;
    for (size_t i = 1u; i < mesh->poly_count; ++i) {
        const struct inq_mps_poly *p = &mesh->polys[i];
        if (p->min_x < min_x) min_x = p->min_x;
        if (p->max_x > max_x) max_x = p->max_x;
        if (p->min_y < min_y) min_y = p->min_y;
        if (p->max_y > max_y) max_y = p->max_y;
    }
    mesh->grid_min_x = min_x;
    mesh->grid_min_y = min_y;
    mesh->grid_cell_w = (int32_t)(((int64_t)max_x - min_x) / MPS_GRID_SIDE + 1);
    mesh->grid_cell_h = (int32_t)(((int64_t)max_y - min_y) / MPS_GRID_SIDE + 1);
    uint32_t counts[MPS_GRID_CELLS] = {0};
    for (size_t i = 0u; i < mesh->poly_count; ++i) {
        const struct inq_mps_poly *p = &mesh->polys[i];
        uint32_t x0 = (uint32_t)(((int64_t)p->min_x - min_x) / mesh->grid_cell_w);
        uint32_t x1 = (uint32_t)(((int64_t)p->max_x - min_x) / mesh->grid_cell_w);
        uint32_t y0 = (uint32_t)(((int64_t)p->min_y - min_y) / mesh->grid_cell_h);
        uint32_t y1 = (uint32_t)(((int64_t)p->max_y - min_y) / mesh->grid_cell_h);
        if (x0 >= MPS_GRID_SIDE) x0 = MPS_GRID_SIDE - 1u;
        if (x1 >= MPS_GRID_SIDE) x1 = MPS_GRID_SIDE - 1u;
        if (y0 >= MPS_GRID_SIDE) y0 = MPS_GRID_SIDE - 1u;
        if (y1 >= MPS_GRID_SIDE) y1 = MPS_GRID_SIDE - 1u;
        for (uint32_t y = y0; y <= y1; ++y)
            for (uint32_t x = x0; x <= x1; ++x)
            {
                uint32_t c = y * MPS_GRID_SIDE + x;
                if (counts[c] == UINT32_MAX) return false;
                ++counts[c];
            }
    }
    uint64_t total_refs = 0u;
    for (size_t c = 0u; c < MPS_GRID_CELLS; ++c) {
        if (total_refs > (uint64_t)UINT32_MAX - counts[c]) return false;
        total_refs += counts[c];
    }
    if (total_refs > SIZE_MAX / sizeof *mesh->cell_polys) return false;
    mesh->cell_off = calloc(MPS_GRID_CELLS + 1u, sizeof *mesh->cell_off);
    if (!mesh->cell_off) return false;
    mesh->cell_off[0] = 0u;
    for (size_t c = 1u; c <= MPS_GRID_CELLS; ++c)
        mesh->cell_off[c] = mesh->cell_off[c - 1u] + counts[c - 1u];
    if (total_refs > 0u) {
        mesh->cell_polys = malloc((size_t)total_refs * sizeof *mesh->cell_polys);
        if (!mesh->cell_polys) {
            free(mesh->cell_off);
            mesh->cell_off = NULL;
            return false;
        }
    }
    uint32_t cursor[MPS_GRID_CELLS];
    memcpy(cursor, mesh->cell_off, sizeof cursor);
    for (size_t i = 0u; i < mesh->poly_count; ++i) {
        const struct inq_mps_poly *p = &mesh->polys[i];
        uint32_t x0 = (uint32_t)(((int64_t)p->min_x - min_x) / mesh->grid_cell_w);
        uint32_t x1 = (uint32_t)(((int64_t)p->max_x - min_x) / mesh->grid_cell_w);
        uint32_t y0 = (uint32_t)(((int64_t)p->min_y - min_y) / mesh->grid_cell_h);
        uint32_t y1 = (uint32_t)(((int64_t)p->max_y - min_y) / mesh->grid_cell_h);
        if (x0 >= MPS_GRID_SIDE) x0 = MPS_GRID_SIDE - 1u;
        if (x1 >= MPS_GRID_SIDE) x1 = MPS_GRID_SIDE - 1u;
        if (y0 >= MPS_GRID_SIDE) y0 = MPS_GRID_SIDE - 1u;
        if (y1 >= MPS_GRID_SIDE) y1 = MPS_GRID_SIDE - 1u;
        for (uint32_t y = y0; y <= y1; ++y)
            for (uint32_t x = x0; x <= x1; ++x) {
                uint32_t c = y * MPS_GRID_SIDE + x;
                mesh->cell_polys[cursor[c]++] = (uint32_t)i;
            }
    }
    return true;
}

enum inq_fmt_err inq_mps_parse(const uint8_t *buf, size_t len,
                              struct inq_mps *out)
{
    struct inq_mps mesh = {0};
    uint32_t total_verts = 0;
    size_t pos = 8u;

    if (buf == NULL || out == NULL)
        return INQ_FMT_ERR_INVALID_ARG;
    memset(out, 0, sizeof *out);

    if (len < 8u)
        return INQ_FMT_ERR_TRUNCATED;
    if (memcmp(buf, "MPSC", 4u) != 0)
        return INQ_FMT_ERR_BAD_MAGIC;

    const uint32_t poly_cnt = inq_u32le(buf + 4u);
    if (poly_cnt > INQ_FMT_MPS_MAX_POLYS)
        return INQ_FMT_ERR_OVERFLOW;

    for (uint32_t i = 0; i < poly_cnt; ++i) {
        if (len - pos < 20u)
            return INQ_FMT_ERR_TRUNCATED;

        const uint16_t rec_bytes = inq_u16le(buf + pos);
        if (rec_bytes < 20u)
            return INQ_FMT_ERR_BAD_DATA;
        if (rec_bytes > len - pos)
            return INQ_FMT_ERR_TRUNCATED;

        const uint32_t c0 = inq_u32le(buf + pos + 4u);
        const uint32_t c1 = inq_u32le(buf + pos + 8u);
        const uint32_t c2 = inq_u32le(buf + pos + 12u);
        const uint32_t c3 = inq_u32le(buf + pos + 16u);
        if (c3 < 3u || c0 > c1 || c1 > c2 || c2 > c3 ||
            (uint64_t)rec_bytes != 20u + (uint64_t)c3 * 12u)
            return INQ_FMT_ERR_BAD_DATA;

        total_verts += c3;
        if (total_verts > INQ_FMT_MPS_MAX_VERTS)
            return INQ_FMT_ERR_OVERFLOW;
        pos += rec_bytes;
    }

    if (pos != len)
        return INQ_FMT_ERR_BAD_DATA;

    if (poly_cnt != 0u) {
        /* Each validated polygon contributes at least three vertices. */
        if (sizeof *mesh.polys > SIZE_MAX / poly_cnt ||
            sizeof *mesh.verts > SIZE_MAX / total_verts)
            return INQ_FMT_ERR_OOM;

        mesh.polys = calloc(poly_cnt, sizeof *mesh.polys);
        mesh.verts = calloc(total_verts, sizeof *mesh.verts);
        if (mesh.polys == NULL || mesh.verts == NULL) {
            inq_mps_free(&mesh);
            return INQ_FMT_ERR_OOM;
        }
    }
    mesh.poly_count = poly_cnt;
    mesh.vert_count = total_verts;

    pos = 8u;
    uint32_t vert_start = 0;
    for (size_t i = 0; i < mesh.poly_count; ++i) {
        const uint8_t *record = buf + pos;
        const uint8_t *data = record + 20u;
        struct inq_mps_poly *poly = &mesh.polys[i];

        poly->flags = inq_u16le(record + 2u);
        poly->vert_start = vert_start;
        poly->c0 = inq_u32le(record + 4u);
        poly->c1 = inq_u32le(record + 8u);
        poly->c2 = inq_u32le(record + 12u);
        poly->vert_count = inq_u32le(record + 16u);

        poly->min_x = poly->max_x = inq_i32le(data);
        poly->min_y = poly->max_y = inq_i32le(data + 4u);
        for (uint32_t j = 0; j < poly->vert_count; ++j, data += 12u) {
            struct inq_mps_vert *vert = &mesh.verts[vert_start + j];

            vert->x = inq_i32le(data);
            vert->y = inq_i32le(data + 4u);
            vert->edge = inq_u32le(data + 8u);
            if (vert->x < poly->min_x)
                poly->min_x = vert->x;
            if (vert->x > poly->max_x)
                poly->max_x = vert->x;
            if (vert->y < poly->min_y)
                poly->min_y = vert->y;
            if (vert->y > poly->max_y)
                poly->max_y = vert->y;
        }
        vert_start += poly->vert_count;
        pos += inq_u16le(record);
    }

    if (!build_grid(&mesh)) {
        inq_mps_free(&mesh);
        return INQ_FMT_ERR_OOM;
    }
    *out = mesh;
    return INQ_FMT_OK;
}

void inq_mps_free(struct inq_mps *mps)
{
    if (mps == NULL)
        return;
    free(mps->polys);
    free(mps->verts);
    free(mps->cell_off);
    free(mps->cell_polys);
    *mps = (struct inq_mps){0};
}

/* Each coordinate delta has at most 32 magnitude bits. */
static uint64_t delta_magnitude(int64_t delta)
{
    return (uint64_t)(delta < 0 ? -delta : delta);
}

static inline int cross_sign(int64_t ax, int64_t ay, int64_t bx, int64_t by)
{
    /* Compare signed products by sign and magnitude without subtracting. */
    const uint64_t left = delta_magnitude(ax) * delta_magnitude(by);
    const uint64_t right = delta_magnitude(bx) * delta_magnitude(ay);
    const bool left_negative = left != 0u && ((ax < 0) != (by < 0));
    const bool right_negative = right != 0u && ((bx < 0) != (ay < 0));

    if (left_negative != right_negative)
        return left_negative ? -1 : 1;
    const int magnitude_order = (left > right) - (left < right);
    return left_negative ? -magnitude_order : magnitude_order;
}

bool inq_mps_point_in_poly(const struct inq_mps *mps, size_t poly_idx,
                          int32_t x, int32_t y)
{
    if (mps == NULL || mps->polys == NULL || poly_idx >= mps->poly_count)
        return false;

    const struct inq_mps_poly *poly = &mps->polys[poly_idx];
    if (x < poly->min_x || x > poly->max_x ||
        y < poly->min_y || y > poly->max_y)
        return false;
    if (mps->verts == NULL || poly->vert_count < 3u ||
        poly->vert_start > mps->vert_count ||
        poly->vert_count > mps->vert_count - poly->vert_start)
        return false;

    const struct inq_mps_vert *ring = mps->verts + poly->vert_start;
    const struct inq_mps_vert *a = &ring[poly->vert_count - 1u];
    bool inside = false;
    for (size_t i = 0; i < poly->vert_count; ++i) {
        const struct inq_mps_vert *b = &ring[i];
        const int64_t dx = (int64_t)b->x - a->x;
        const int64_t dy = (int64_t)b->y - a->y;
        int sign = 0;
        const bool ray_cross = (a->y > y) != (b->y > y);
        const bool in_box = x >= (a->x < b->x ? a->x : b->x) &&
                            x <= (a->x > b->x ? a->x : b->x) &&
                            y >= (a->y < b->y ? a->y : b->y) &&
                            y <= (a->y > b->y ? a->y : b->y);
        if (ray_cross || in_box)
            sign = cross_sign(dx, dy, (int64_t)x - a->x,
                              (int64_t)y - a->y);

        if (sign == 0 &&
            ((a->x <= x && x <= b->x) || (b->x <= x && x <= a->x)) &&
            ((a->y <= y && y <= b->y) || (b->y <= y && y <= a->y)))
            return true;

        /* Count a shared ray-height vertex only on its lower endpoint. */
        if ((a->y > y) != (b->y > y) &&
            ((sign > 0 && dy > 0) || (sign < 0 && dy < 0)))
            inside = !inside;
        a = b;
    }
    return inside;
}

bool inq_mps_point_walkable(const struct inq_mps *mps, int32_t x, int32_t y,
                           size_t *out_poly)
{
    if (mps == NULL || mps->polys == NULL)
        return false;

    size_t begin = 0u, end = mps->poly_count;
    if (mps->cell_off != NULL) {
        int64_t gx = ((int64_t)x - mps->grid_min_x) / mps->grid_cell_w;
        int64_t gy = ((int64_t)y - mps->grid_min_y) / mps->grid_cell_h;
        if (x < mps->grid_min_x || y < mps->grid_min_y || gx < 0 || gy < 0 ||
            gx >= MPS_GRID_SIDE || gy >= MPS_GRID_SIDE) return false;
        uint32_t cell = (uint32_t)gy * MPS_GRID_SIDE + (uint32_t)gx;
        begin = mps->cell_off[cell]; end = mps->cell_off[cell + 1u];
    }
    for (size_t j = begin; j < end; ++j) {
        size_t i = mps->cell_off ? mps->cell_polys[j] : j;
        if (inq_mps_point_in_poly(mps, i, x, y)) {
            if (out_poly != NULL)
                *out_poly = i;
            return true;
        }
    }
    return false;
}
