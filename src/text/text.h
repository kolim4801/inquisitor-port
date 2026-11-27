/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef INQ_TEXT_H
#define INQ_TEXT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "core/core.h"
#include "core/lru.h"

/** Return the text module name. */
const char *inq_text_name(void);

/** Return the text API version. */
unsigned int inq_text_api_version(void);

enum inq_codepage {
    INQ_CP_1252 = 0,
    INQ_CP_1250 = 1
};

/** Map GOG language identifier to original Windows ANSI codepage (D-003c). */
enum inq_codepage inq_lang_codepage(enum inq_lang lang);

/** Convert Windows-1250/1252 bytes to NUL-terminated UTF-8 in dst[0..dst_cap-1].
 * Always writes to *out_len when non-NULL (0 on invalid input, or required UTF-8
 * byte count excluding NUL when input is valid). src and dst may overlap; when
 * non-NULL, out_len must not alias src or dst. Leaves dst untouched on false return. */
bool inq_text_cp_to_utf8(enum inq_codepage cp, const uint8_t *src, size_t src_len,
                         char *dst, size_t dst_cap, size_t *restrict out_len);

struct inq_text_cache;

/** Create an indexed UTF-8 page cache clamped to <= INQ_TEXT_CACHE_MAX_BYTES (8 MiB). */
struct inq_text_cache *inq_text_cache_create(size_t max_bytes);

/** Destroy a text page cache. */
void inq_text_cache_destroy(struct inq_text_cache *tc);

/** Transcode raw codepage bytes directly into the bounded LRU arena under page_id
 * with zero temporary UTF-8 heap staging; raw must not alias cache-returned storage. */
bool inq_text_cache_put_cp(struct inq_text_cache *tc, uint64_t page_id,
                           enum inq_codepage cp, const uint8_t *raw, size_t raw_len);

/** Fetch NUL-terminated UTF-8 string for page_id (valid until next mutation). */
const char *inq_text_cache_get(struct inq_text_cache *tc, uint64_t page_id, size_t *out_len);

/** Copy LRU usage statistics from the underlying text cache. */
void inq_text_cache_stats(const struct inq_text_cache *tc, struct inq_lru_stats *out);

#endif /* INQ_TEXT_H */
