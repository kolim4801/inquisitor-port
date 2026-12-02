/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/lru.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#define INQ_LRU_ALIGN (_Alignof(max_align_t))

_Static_assert((INQ_LRU_ALIGN & (INQ_LRU_ALIGN - 1u)) == 0u, "pow2 align");
_Static_assert(INQ_LRU_ALIGN >= sizeof(size_t), "align >= size_t");

struct inq_arena_blk {
    size_t blk_size;
    uint64_t key;
    size_t payload_len;
    uint32_t meta;
    uint16_t live;
    uint16_t pin_epoch;
    struct inq_arena_blk *hash_next;
    struct inq_arena_blk *prev;
    struct inq_arena_blk *next;
};

struct inq_lru_cache {
    size_t max_bytes;
    size_t base_bytes;
    size_t used_bytes;
    size_t peak_bytes;
    size_t entry_count;
    uint64_t hits;
    uint64_t misses;
    uint64_t evictions;
    uint16_t busy;
    uint16_t destroy_pending;
    uint16_t pin_epoch;
    uint16_t pinning;
    size_t bucket_count;
    size_t arena_cap;
    struct inq_arena_blk **buckets;
    uint8_t *arena;
    struct inq_arena_blk *free_head;
    struct inq_arena_blk *lru_head;
    struct inq_arena_blk *lru_tail;
};

static const uint8_t g_empty_byte = 0u;

static bool align_up_checked(size_t v, size_t *out)
{
    if (v > SIZE_MAX - (INQ_LRU_ALIGN - 1u)) return false;
    *out = (v + (INQ_LRU_ALIGN - 1u)) & ~(INQ_LRU_ALIGN - 1u);
    return true;
}

static size_t align_down(size_t v)
{
    return v & ~(INQ_LRU_ALIGN - 1u);
}

static size_t blk_hdr_size(void)
{
    return (sizeof(struct inq_arena_blk) + (INQ_LRU_ALIGN - 1u)) & ~(INQ_LRU_ALIGN - 1u);
}

static size_t blk_min_size(void)
{
    size_t raw = blk_hdr_size() + sizeof(size_t);
    return (raw + (INQ_LRU_ALIGN - 1u)) & ~(INQ_LRU_ALIGN - 1u);
}

static bool calc_blk_size(size_t payload_len, size_t *out)
{
    size_t h = blk_hdr_size();
    size_t f = sizeof(size_t);
    if (payload_len > SIZE_MAX - h - f) return false;
    size_t raw = h + payload_len + f;
    size_t min_sz = blk_min_size();
    if (raw < min_sz) raw = min_sz;
    return align_up_checked(raw, out);
}

static uint8_t *blk_payload(struct inq_arena_blk *b)
{
    return (uint8_t *)b + blk_hdr_size();
}

static const uint8_t *blk_payload_const(const struct inq_arena_blk *b)
{
    return (const uint8_t *)b + blk_hdr_size();
}

static void write_footer(struct inq_arena_blk *b)
{
    memcpy((uint8_t *)b + b->blk_size - sizeof(size_t), &b->blk_size, sizeof(size_t));
}

static size_t read_prev_size(const struct inq_arena_blk *b)
{
    size_t sz = 0u;
    memcpy(&sz, (const uint8_t *)b - sizeof(size_t), sizeof(size_t));
    return sz;
}

static size_t key_bucket(const struct inq_lru_cache *c, uint64_t key)
{
    key ^= key >> 30;
    key *= UINT64_C(0xbf58476d1ce4e5b9);
    key ^= key >> 27;
    key *= UINT64_C(0x94d049bb133111eb);
    key ^= key >> 31;
    return (size_t)(key & (uint64_t)(c->bucket_count - 1u));
}

static struct inq_arena_blk *find_node(const struct inq_lru_cache *c,
                                       uint64_t key, size_t *out_bucket)
{
    size_t b = key_bucket(c, key);
    if (out_bucket) *out_bucket = b;
    for (struct inq_arena_blk *n = c->buckets[b]; n; n = n->hash_next) {
        if (n->key == key) return n;
    }
    return NULL;
}

static void list_unlink(struct inq_arena_blk **head, struct inq_arena_blk **tail,
                        struct inq_arena_blk *n)
{
    if (n->prev) n->prev->next = n->next;
    else if (head) *head = n->next;
    if (n->next) n->next->prev = n->prev;
    else if (tail) *tail = n->prev;
    n->prev = NULL;
    n->next = NULL;
}

static void list_push_front(struct inq_arena_blk **head, struct inq_arena_blk **tail,
                            struct inq_arena_blk *n)
{
    n->prev = NULL;
    n->next = *head;
    if (*head) (*head)->prev = n;
    *head = n;
    if (tail && !*tail) *tail = n;
}

static void arena_reset(struct inq_lru_cache *c)
{
    struct inq_arena_blk *blk = (struct inq_arena_blk *)(void *)c->arena;
    memset(blk, 0, sizeof *blk);
    blk->blk_size = c->arena_cap;
    blk->live = 0u;
    write_footer(blk);
    c->free_head = blk;
    c->lru_head = NULL;
    c->lru_tail = NULL;
    c->entry_count = 0u;
    c->pinning = 0u;
    c->pin_epoch = 0u;
    c->used_bytes = c->base_bytes;
}

static void arena_free_blk(struct inq_lru_cache *c, struct inq_arena_blk *blk)
{
    blk->live = 0u;
    blk->hash_next = NULL;
    blk->prev = NULL;
    blk->next = NULL;

    uint8_t *arena_end = c->arena + c->arena_cap;
    if ((uint8_t *)blk + blk->blk_size < arena_end) {
        struct inq_arena_blk *nxt =
            (struct inq_arena_blk *)(void *)((uint8_t *)blk + blk->blk_size);
        if (!nxt->live) {
            list_unlink(&c->free_head, NULL, nxt);
            blk->blk_size += nxt->blk_size;
        }
    }
    if ((uint8_t *)blk > c->arena) {
        size_t prev_sz = read_prev_size(blk);
        struct inq_arena_blk *prv =
            (struct inq_arena_blk *)(void *)((uint8_t *)blk - prev_sz);
        if (!prv->live) {
            list_unlink(&c->free_head, NULL, prv);
            prv->blk_size += blk->blk_size;
            blk = prv;
        }
    }
    write_footer(blk);
    list_push_front(&c->free_head, NULL, blk);
}

static struct inq_arena_blk *arena_find_free(struct inq_lru_cache *c, size_t need_blk)
{
    for (struct inq_arena_blk *b = c->free_head; b; b = b->next) {
        if (b->blk_size >= need_blk) return b;
    }
    return NULL;
}

static bool arena_can_evict_for(const struct inq_lru_cache *c, size_t need_blk)
{
    if (!c->pinning) return need_blk <= c->arena_cap;
    const uint8_t *p = c->arena;
    const uint8_t *end = c->arena + c->arena_cap;
    size_t run = 0u;
    while (p < end) {
        const struct inq_arena_blk *blk =
            (const struct inq_arena_blk *)(const void *)p;
        if (blk->blk_size == 0u || blk->blk_size > (size_t)(end - p))
            return false;
        if (blk->live && blk->pin_epoch == c->pin_epoch) {
            run = 0u;
        } else {
            run += blk->blk_size;
            if (run >= need_blk) return true;
        }
        p += blk->blk_size;
    }
    return false;
}

static struct inq_arena_blk *arena_carve(struct inq_lru_cache *c,
                                         struct inq_arena_blk *blk,
                                         size_t need_blk)
{
    list_unlink(&c->free_head, NULL, blk);
    size_t rem_sz = blk->blk_size - need_blk;
    if (rem_sz >= blk_min_size()) {
        struct inq_arena_blk *rem =
            (struct inq_arena_blk *)(void *)((uint8_t *)blk + need_blk);
        memset(rem, 0, sizeof *rem);
        rem->blk_size = rem_sz;
        rem->live = 0u;
        write_footer(rem);
        list_push_front(&c->free_head, NULL, rem);
        blk->blk_size = need_blk;
        write_footer(blk);
    }
    blk->live = 1u;
    blk->hash_next = NULL;
    blk->prev = NULL;
    blk->next = NULL;
    return blk;
}

static void destroy_live(struct inq_lru_cache *c, struct inq_arena_blk *n,
                         bool count_eviction)
{
    size_t b = key_bucket(c, n->key);
    struct inq_arena_blk **pp = &c->buckets[b];
    while (*pp && *pp != n) pp = &(*pp)->hash_next;
    if (*pp == n) *pp = n->hash_next;
    list_unlink(&c->lru_head, &c->lru_tail, n);
    c->used_bytes -= n->blk_size;
    c->entry_count--;
    if (count_eviction) c->evictions++;
    arena_free_blk(c, n);
}

struct inq_lru_cache *inq_lru_create(size_t max_bytes, size_t bucket_hint)
{
    size_t hdr_sz = 0u;
    size_t min_buckets_sz = 0u;
    const size_t ptr_sz = sizeof(struct inq_arena_blk *);
    if (!align_up_checked(sizeof(struct inq_lru_cache), &hdr_sz) ||
        !align_up_checked(ptr_sz, &min_buckets_sz)) {
        return NULL;
    }
    size_t min_blk = blk_min_size();
    if (max_bytes < hdr_sz + min_buckets_sz + min_blk) return NULL;

    size_t max_bbytes = max_bytes - hdr_sz - min_blk;
    size_t bucket_budget = max_bytes / 8u;
    if (bucket_budget > max_bbytes) bucket_budget = max_bbytes;

    size_t target = (bucket_hint == 0u) ? 64u : bucket_hint;
    if (target > 65536u) target = 65536u;
    size_t nb = 1u;
    while (nb < target && nb <= (SIZE_MAX / 2u) / ptr_sz) {
        size_t next_bytes = 0u;
        if (!align_up_checked((nb * 2u) * ptr_sz, &next_bytes) ||
            next_bytes > bucket_budget) {
            break;
        }
        nb *= 2u;
    }

    size_t buckets_sz = 0u;
    if (!align_up_checked(nb * ptr_sz, &buckets_sz)) return NULL;
    if (max_bytes <= hdr_sz + buckets_sz) return NULL;
    size_t arena_off = hdr_sz + buckets_sz;
    size_t arena_cap = align_down(max_bytes - arena_off);
    if (arena_cap < min_blk) return NULL;

    uint8_t *mem = malloc(max_bytes);
    if (!mem) return NULL;

    struct inq_lru_cache *c = (struct inq_lru_cache *)(void *)mem;
    memset(c, 0, sizeof *c);
    c->buckets = (struct inq_arena_blk **)(void *)(mem + hdr_sz);
    memset(c->buckets, 0, nb * ptr_sz);
    c->arena = mem + arena_off;
    c->arena_cap = arena_cap;
    c->max_bytes = max_bytes;
    c->base_bytes = max_bytes - arena_cap;
    c->bucket_count = nb;
    arena_reset(c);
    c->peak_bytes = c->used_bytes;
    return c;
}

void inq_lru_clear(struct inq_lru_cache *c)
{
    if (!c || c->busy) return;
    memset(c->buckets, 0, c->bucket_count * sizeof c->buckets[0]);
    arena_reset(c);
}

void inq_lru_destroy(struct inq_lru_cache *c)
{
    if (!c) return;
    if (c->busy) {
        c->destroy_pending = 1u;
        return;
    }
    free(c);
}

void inq_lru_begin_pin(struct inq_lru_cache *c)
{
    if (!c || c->busy) return;
    c->pin_epoch++;
    if (c->pin_epoch == 0u) {
        for (struct inq_arena_blk *n = c->lru_head; n; n = n->next) {
            n->pin_epoch = 0u;
        }
        c->pin_epoch = 1u;
    }
    c->pinning = 1u;
}

void inq_lru_end_pin(struct inq_lru_cache *c)
{
    if (!c || c->busy) return;
    c->pinning = 0u;
}

bool inq_lru_put_fill(struct inq_lru_cache *c, uint64_t key, size_t len,
                      uint32_t meta, inq_lru_fill_fn fill, void *ctx)
{
    if (!c || c->busy || (!fill && len > 0u)) return false;

    size_t need_blk = 0u;
    if (!calc_blk_size(len, &need_blk) || need_blk > c->arena_cap)
        return false;

    size_t b = 0u;
    struct inq_arena_blk *existing = find_node(c, key, &b);
    if (existing) {
        if (c->pinning && existing->pin_epoch == c->pin_epoch) return false;
        if (existing->blk_size >= need_blk) {
            size_t rem_sz = existing->blk_size - need_blk;
            if (rem_sz >= blk_min_size()) {
                struct inq_arena_blk *tail =
                    (struct inq_arena_blk *)(void *)((uint8_t *)existing + need_blk);
                memset(tail, 0, sizeof *tail);
                tail->blk_size = rem_sz;
                tail->live = 0u;
                existing->blk_size = need_blk;
                write_footer(existing);
                c->used_bytes -= rem_sz;
                arena_free_blk(c, tail);
            }
            existing->payload_len = len;
            existing->meta = meta;
            if (c->lru_head != existing) {
                list_unlink(&c->lru_head, &c->lru_tail, existing);
                list_push_front(&c->lru_head, &c->lru_tail, existing);
            }
            if (c->used_bytes > c->peak_bytes) c->peak_bytes = c->used_bytes;
            existing->pin_epoch = c->pinning ? c->pin_epoch : 0u;
            if (fill) {
                c->busy = 1u;
                fill(blk_payload(existing), len, ctx);
                c->busy = 0u;
                if (c->destroy_pending) {
                    free(c);
                    return false;
                }
            }
            return true;
        }
        if (!arena_can_evict_for(c, need_blk)) return false;
        destroy_live(c, existing, false);
    }

    struct inq_arena_blk *slot = arena_find_free(c, need_blk);
    if (!slot && !arena_can_evict_for(c, need_blk)) return false;
    while (!slot) {
        struct inq_arena_blk *victim = c->lru_tail;
        while (victim && c->pinning && victim->pin_epoch == c->pin_epoch) {
            victim = victim->prev;
        }
        if (!victim) return false;
        destroy_live(c, victim, true);
        slot = arena_find_free(c, need_blk);
    }

    slot = arena_carve(c, slot, need_blk);
    slot->key = key;
    slot->payload_len = len;
    slot->meta = meta;
    slot->pin_epoch = c->pinning ? c->pin_epoch : 0u;
    slot->hash_next = c->buckets[b];
    c->buckets[b] = slot;
    c->entry_count++;
    c->used_bytes += slot->blk_size;
    list_push_front(&c->lru_head, &c->lru_tail, slot);
    if (c->used_bytes > c->peak_bytes) c->peak_bytes = c->used_bytes;
    if (fill) {
        c->busy = 1u;
        fill(blk_payload(slot), len, ctx);
        c->busy = 0u;
        if (c->destroy_pending) {
            free(c);
            return false;
        }
    }
    return true;
}

struct lru_copy_ctx {
    const void *src;
};

static void lru_copy_fill(uint8_t *dst, size_t len, void *vctx)
{
    const struct lru_copy_ctx *ctx = (const struct lru_copy_ctx *)vctx;
    memcpy(dst, ctx->src, len);
}

bool inq_lru_put(struct inq_lru_cache *c, uint64_t key, const void *data,
                 size_t len, uint32_t meta)
{
    if (!data && len > 0u) return false;
    struct lru_copy_ctx ctx = { data };
    return inq_lru_put_fill(c, key, len, meta,
                            (len > 0u) ? lru_copy_fill : NULL, &ctx);
}

const void *inq_lru_get(struct inq_lru_cache *c, uint64_t key,
                        size_t *out_len, uint32_t *out_meta)
{
    if (out_len) *out_len = 0u;
    if (out_meta) *out_meta = 0u;
    if (!c || c->busy) return NULL;
    struct inq_arena_blk *n = find_node(c, key, NULL);
    if (!n) {
        c->misses++;
        return NULL;
    }
    if (c->pinning) n->pin_epoch = c->pin_epoch;
    if (c->lru_head != n) {
        list_unlink(&c->lru_head, &c->lru_tail, n);
        list_push_front(&c->lru_head, &c->lru_tail, n);
    }
    c->hits++;
    if (out_len) *out_len = n->payload_len;
    if (out_meta) *out_meta = n->meta;
    return (n->payload_len > 0u) ? (const void *)blk_payload(n)
                                 : (const void *)&g_empty_byte;
}

const void *inq_lru_peek(const struct inq_lru_cache *c, uint64_t key,
                         size_t *out_len, uint32_t *out_meta)
{
    if (out_len) *out_len = 0u;
    if (out_meta) *out_meta = 0u;
    if (!c || c->busy) return NULL;
    const struct inq_arena_blk *n = find_node(c, key, NULL);
    if (!n) return NULL;
    if (out_len) *out_len = n->payload_len;
    if (out_meta) *out_meta = n->meta;
    return (n->payload_len > 0u) ? (const void *)blk_payload_const(n)
                                 : (const void *)&g_empty_byte;
}

bool inq_lru_remove(struct inq_lru_cache *c, uint64_t key)
{
    if (!c || c->busy) return false;
    struct inq_arena_blk *n = find_node(c, key, NULL);
    if (!n) return false;
    destroy_live(c, n, false);
    return true;
}

void inq_lru_get_stats(const struct inq_lru_cache *c, struct inq_lru_stats *out)
{
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!c) return;
    out->max_bytes = c->max_bytes;
    out->used_bytes = c->used_bytes;
    out->peak_bytes = c->peak_bytes;
    out->entry_count = c->entry_count;
    out->hits = c->hits;
    out->misses = c->misses;
    out->evictions = c->evictions;
}
