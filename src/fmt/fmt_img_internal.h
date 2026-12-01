/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef INQ_FMT_FMT_IMG_INTERNAL_H
#define INQ_FMT_FMT_IMG_INTERNAL_H

#include "fmt/fmt_img.h"

static inline uint16_t inq_u16le(const uint8_t *p)
{
    return (uint16_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8));
}

static inline int16_t inq_i16le(const uint8_t *p)
{
    return (int16_t)inq_u16le(p);
}

static inline uint32_t inq_u32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline int32_t inq_i32le(const uint8_t *p)
{
    return (int32_t)inq_u32le(p);
}

/** Convert backslashes to slashes and lowercase ASCII. Reject empty input,
 * embedded NULs, and paths that exceed the format limit or destination capacity. */
bool inq_fmt_norm_path(const char *src, size_t src_len, char *dst, size_t dst_cap);

enum inq_fmt_err inq_ani_parse_cursor(const uint8_t *buf, size_t len, size_t *pos,
                                     bool embedded, bool has_more_siblings,
                                     struct inq_ani *out);
enum inq_fmt_err inq_ani_parse_lgfx_cursor(const uint8_t *buf, size_t len, size_t *pos,
                                          bool has_more_siblings,
                                          struct inq_ani *out);
enum inq_fmt_err inq_lgfx_validate_root_tail(const uint8_t *buf, size_t len,
                                             size_t pos, struct inq_lgfx *out);

#endif /* INQ_FMT_FMT_IMG_INTERNAL_H */
