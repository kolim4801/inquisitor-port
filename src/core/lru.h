/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef INQ_CORE_LRU_H
#define INQ_CORE_LRU_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define INQ_SPRITE_CACHE_MAX_BYTES ((size_t)64u * 1024u * 1024u)
#define INQ_TEXT_CACHE_MAX_BYTES   ((size_t)8u * 1024u * 1024u)

struct inq_lru_stats {
    size_t max_bytes;
    size_t used_bytes;
    size_t peak_bytes;
    size_t entry_count;
    uint64_t hits;
    uint64_t misses;
    uint64_t evictions;
};

struct inq_lru_cache;

/** Callback that writes exactly len payload bytes directly into reserved arena storage. */
typedef void (*inq_lru_fill_fn)(uint8_t *dst, size_t len, void *ctx);

/** Allocate a single contiguous <= max_bytes arena covering cache header, buckets, and blocks;
 * returns NULL if max_bytes cannot fit header + 1 bucket + 1 minimum block. */
struct inq_lru_cache *inq_lru_create(size_t max_bytes, size_t bucket_hint);

/** Free the cache arena handle. */
void inq_lru_destroy(struct inq_lru_cache *c);

/** Remove all entries and reset used_bytes to fixed cache/bucket metadata overhead. */
void inq_lru_clear(struct inq_lru_cache *c);

/** Start a new pin epoch for successful lookups and inserts. */
void inq_lru_begin_pin(struct inq_lru_cache *c);

/** End the current pin epoch and allow normal eviction. */
void inq_lru_end_pin(struct inq_lru_cache *c);

/** Reserve an arena slot in-place and populate it via fill(dst, len, ctx).
 * Performs zero heap allocations during put; source data must not alias cache storage.
 * Callbacks must not re-enter c; reentrant mutating/lookup calls fail while busy, and
 * destroying c inside a callback defers the actual free until put returns false.
 * Returns false without mutating the cache if arguments are invalid or entry cannot fit. */
bool inq_lru_put_fill(struct inq_lru_cache *c, uint64_t key, size_t len,
                      uint32_t meta, inq_lru_fill_fn fill, void *ctx);

/** Insert or replace a non-aliasing cached payload inside the preallocated arena. */
bool inq_lru_put(struct inq_lru_cache *c, uint64_t key, const void *data,
                 size_t len, uint32_t meta);

/** Fetch key and move to MRU head. During pinning, puts preserve the entry
 * until the current epoch ends. Explicit removal, clear and destroy still invalidate it. */
const void *inq_lru_get(struct inq_lru_cache *c, uint64_t key,
                        size_t *out_len, uint32_t *out_meta);

/** Read-only lookup without updating LRU order, pin epoch, or hit/miss stats. */
const void *inq_lru_peek(const struct inq_lru_cache *c, uint64_t key,
                         size_t *out_len, uint32_t *out_meta);

/** Explicitly remove a cached entry without counting an eviction. */
bool inq_lru_remove(struct inq_lru_cache *c, uint64_t key);

/** Copy current cache usage and hit/miss/eviction counters. */
void inq_lru_get_stats(const struct inq_lru_cache *c, struct inq_lru_stats *out);

#endif /* INQ_CORE_LRU_H */
