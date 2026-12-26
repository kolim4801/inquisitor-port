/* SPDX-License-Identifier: GPL-3.0-or-later */

#ifndef INQ_FMT_MPS_H
#define INQ_FMT_MPS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "fmt/fmt_img.h"

#define INQ_FMT_MPS_MAX_POLYS 65536u
#define INQ_FMT_MPS_MAX_VERTS 2000000u

struct inq_mps_vert {
    int32_t x, y;
    uint32_t edge;
};

struct inq_mps_poly {
    uint16_t flags;
    uint32_t vert_start, vert_count;
    uint32_t c0, c1, c2;
    int32_t min_x, min_y, max_x, max_y;
};

struct inq_mps {
    struct inq_mps_poly *polys;
    size_t poly_count;
    struct inq_mps_vert *verts;
    size_t vert_count;
    uint32_t *cell_off, *cell_polys;
    int32_t grid_min_x, grid_min_y, grid_cell_w, grid_cell_h;
};

/* Parse a complete MPSC buffer into an owned mesh. */
enum inq_fmt_err inq_mps_parse(const uint8_t *buf, size_t len,
                              struct inq_mps *out);

/* Release the mesh arrays and clear the mesh. */
void inq_mps_free(struct inq_mps *mps);

/* Test polygon containment, including its boundary. */
bool inq_mps_point_in_poly(const struct inq_mps *mps, size_t poly_idx,
                          int32_t x, int32_t y);

/* Find the first containing polygon and optionally return its index. */
bool inq_mps_point_walkable(const struct inq_mps *mps, int32_t x, int32_t y,
                           size_t *out_poly);

#endif
