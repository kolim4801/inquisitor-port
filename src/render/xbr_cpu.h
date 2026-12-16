/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef INQ_XBR_CPU_H
#define INQ_XBR_CPU_H

#include <stdbool.h>
#include <stdint.h>

/* Source and destination are disjoint, tightly packed RGBA8888 images. */
bool inq_xbr_scale_rgba(const uint8_t *src, int32_t w, int32_t h,
                        uint8_t *dst, int32_t factor);

#endif
