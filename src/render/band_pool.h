/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef INQ_RENDER_BAND_POOL_H
#define INQ_RENDER_BAND_POOL_H

#include <stddef.h>
#include <stdint.h>

typedef void (*inq_band_fn)(int32_t y0, int32_t y1, void *ctx);

void inq_band_pool_set_threads(int32_t n);
int32_t inq_band_pool_threads(void);
void inq_band_pool_run(int32_t total_rows, int32_t min_rows_per_band,
                       inq_band_fn fn, void *ctx);
uint8_t *inq_band_pool_scratch(size_t bytes);

#endif
