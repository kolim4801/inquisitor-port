/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "text.h"

#include <stdlib.h>
#include <string.h>

const char *inq_text_name(void)
{
    return "text";
}

unsigned int inq_text_api_version(void)
{
    return 1u;
}

enum inq_codepage inq_lang_codepage(enum inq_lang lang)
{
    return (lang == INQ_LANG_CZ) ? INQ_CP_1250 : INQ_CP_1252;
}

static uint16_t decode_cp_byte(enum inq_codepage cp, uint8_t b)
{
    static const uint16_t cp1252_hi[32] = {
        0x20ACu, 0xFFFDu, 0x201Au, 0x0192u, 0x201Eu, 0x2026u, 0x2020u, 0x2021u,
        0x02C6u, 0x2030u, 0x0160u, 0x2039u, 0x0152u, 0xFFFDu, 0x017Du, 0xFFFDu,
        0xFFFDu, 0x2018u, 0x2019u, 0x201Cu, 0x201Du, 0x2022u, 0x2013u, 0x2014u,
        0x02DCu, 0x2122u, 0x0161u, 0x203Au, 0x0153u, 0xFFFDu, 0x017Eu, 0x0178u
    };
    static const uint16_t cp1250_tbl[128] = {
        0x20ACu, 0xFFFDu, 0x201Au, 0xFFFDu, 0x201Eu, 0x2026u, 0x2020u, 0x2021u,
        0xFFFDu, 0x2030u, 0x0160u, 0x2039u, 0x015Au, 0x0164u, 0x017Du, 0x0179u,
        0xFFFDu, 0x2018u, 0x2019u, 0x201Cu, 0x201Du, 0x2022u, 0x2013u, 0x2014u,
        0xFFFDu, 0x2122u, 0x0161u, 0x203Au, 0x015Bu, 0x0165u, 0x017Eu, 0x017Au,
        0x00A0u, 0x02C7u, 0x02D8u, 0x0141u, 0x00A4u, 0x0104u, 0x00A6u, 0x00A7u,
        0x00A8u, 0x00A9u, 0x015Eu, 0x00ABu, 0x00ACu, 0x00ADu, 0x00AEu, 0x017Bu,
        0x00B0u, 0x00B1u, 0x02DBu, 0x0142u, 0x00B4u, 0x00B5u, 0x00B6u, 0x00B7u,
        0x00B8u, 0x0105u, 0x015Fu, 0x00BBu, 0x013Du, 0x02DDu, 0x013Eu, 0x017Cu,
        0x0154u, 0x00C1u, 0x00C2u, 0x0102u, 0x00C4u, 0x0139u, 0x0106u, 0x00C7u,
        0x010Cu, 0x00C9u, 0x0118u, 0x00CBu, 0x011Au, 0x00CDu, 0x00CEu, 0x010Eu,
        0x0110u, 0x0143u, 0x0147u, 0x00D3u, 0x00D4u, 0x0150u, 0x00D6u, 0x00D7u,
        0x0158u, 0x016Eu, 0x00DAu, 0x0170u, 0x00DCu, 0x00DDu, 0x0162u, 0x00DFu,
        0x0155u, 0x00E1u, 0x00E2u, 0x0103u, 0x00E4u, 0x013Au, 0x0107u, 0x00E7u,
        0x010Du, 0x00E9u, 0x0119u, 0x00EBu, 0x011Bu, 0x00EDu, 0x00EEu, 0x010Fu,
        0x0111u, 0x0144u, 0x0148u, 0x00F3u, 0x00F4u, 0x0151u, 0x00F6u, 0x00F7u,
        0x0159u, 0x016Fu, 0x00FAu, 0x0171u, 0x00FCu, 0x00FDu, 0x0163u, 0x02D9u
    };
    if (b < 0x80u) return (uint16_t)b;
    if (cp == INQ_CP_1250) return cp1250_tbl[b - 0x80u];
    return (b < 0xA0u) ? cp1252_hi[b - 0x80u] : (uint16_t)b;
}

static bool measure_utf8(enum inq_codepage cp, const uint8_t *src, size_t src_len,
                         size_t *out_len)
{
    if ((cp != INQ_CP_1252 && cp != INQ_CP_1250) || (!src && src_len > 0u)) {
        if (out_len) *out_len = 0u;
        return false;
    }
    size_t need = 0u;
    for (size_t i = 0u; i < src_len; ++i) {
        uint16_t u = decode_cp_byte(cp, src[i]);
        size_t step = (u < 0x80u) ? 1u : (u < 0x800u ? 2u : 3u);
        if (need > SIZE_MAX - step) {
            if (out_len) *out_len = 0u;
            return false;
        }
        need += step;
    }
    if (out_len) *out_len = need;
    return true;
}

static void encode_utf8_raw(enum inq_codepage cp, const uint8_t *src, size_t src_len,
                            char *dst)
{
    size_t pos = 0u;
    for (size_t i = 0u; i < src_len; ++i) {
        uint16_t u = decode_cp_byte(cp, src[i]);
        if (u < 0x80u) {
            dst[pos++] = (char)(uint8_t)u;
        } else if (u < 0x800u) {
            dst[pos++] = (char)(uint8_t)(0xC0u | (u >> 6));
            dst[pos++] = (char)(uint8_t)(0x80u | (u & 0x3Fu));
        } else {
            dst[pos++] = (char)(uint8_t)(0xE0u | (u >> 12));
            dst[pos++] = (char)(uint8_t)(0x80u | ((u >> 6) & 0x3Fu));
            dst[pos++] = (char)(uint8_t)(0x80u | (u & 0x3Fu));
        }
    }
    dst[pos] = '\0';
}

bool inq_text_cp_to_utf8(enum inq_codepage cp, const uint8_t *src, size_t src_len,
                         char *dst, size_t dst_cap, size_t *restrict out_len)
{
    size_t need = 0u;
    if (!measure_utf8(cp, src, src_len, &need)) {
        if (out_len) *out_len = 0u;
        return false;
    }
    if (!dst || need >= dst_cap) {
        if (out_len) *out_len = need;
        return false;
    }
    if (src_len == 0u) {
        dst[0] = '\0';
        if (out_len) *out_len = 0u;
        return true;
    }
    uint8_t sbuf[512];
    uint8_t *heap = NULL;
    const uint8_t *in_ptr = sbuf;
    if (src_len <= sizeof sbuf) {
        memcpy(sbuf, src, src_len);
    } else {
        heap = malloc(src_len);
        if (!heap) {
            if (out_len) *out_len = need;
            return false;
        }
        memcpy(heap, src, src_len);
        in_ptr = heap;
    }
    encode_utf8_raw(cp, in_ptr, src_len, dst);
    free(heap);
    if (out_len) *out_len = need;
    return true;
}

struct inq_text_cache {
    size_t max_bytes;
    struct inq_lru_cache *lru;
};

struct inq_text_cache *inq_text_cache_create(size_t max_bytes)
{
    size_t cap = (max_bytes == 0u || max_bytes > INQ_TEXT_CACHE_MAX_BYTES)
               ? INQ_TEXT_CACHE_MAX_BYTES : max_bytes;
    if (cap <= sizeof(struct inq_text_cache)) return NULL;
    struct inq_text_cache *tc = calloc(1u, sizeof *tc);
    if (!tc) return NULL;
    tc->lru = inq_lru_create(cap - sizeof *tc, 256u);
    if (!tc->lru) {
        free(tc);
        return NULL;
    }
    tc->max_bytes = cap;
    return tc;
}

void inq_text_cache_destroy(struct inq_text_cache *tc)
{
    if (!tc) return;
    inq_lru_destroy(tc->lru);
    free(tc);
}

struct cp_fill_ctx {
    enum inq_codepage cp;
    const uint8_t *raw;
    size_t raw_len;
};

static void fill_cp_utf8(uint8_t *dst, size_t len, void *vctx)
{
    (void)len;
    const struct cp_fill_ctx *ctx = (const struct cp_fill_ctx *)vctx;
    if (ctx->raw_len > 0u) encode_utf8_raw(ctx->cp, ctx->raw, ctx->raw_len, (char *)dst);
    else dst[0] = '\0';
}

bool inq_text_cache_put_cp(struct inq_text_cache *tc, uint64_t page_id,
                           enum inq_codepage cp, const uint8_t *raw, size_t raw_len)
{
    size_t need = 0u;
    if (!tc || !measure_utf8(cp, raw, raw_len, &need) || need == SIZE_MAX)
        return false;
    struct cp_fill_ctx ctx = { cp, raw, raw_len };
    return inq_lru_put_fill(tc->lru, page_id, need + 1u, (uint32_t)cp,
                            fill_cp_utf8, &ctx);
}

const char *inq_text_cache_get(struct inq_text_cache *tc, uint64_t page_id, size_t *out_len)
{
    if (out_len) *out_len = 0u;
    if (!tc) return NULL;
    size_t stored = 0u;
    const void *p = inq_lru_get(tc->lru, page_id, &stored, NULL);
    if (!p || stored == 0u) return NULL;
    if (out_len) *out_len = stored - 1u;
    return (const char *)p;
}

void inq_text_cache_stats(const struct inq_text_cache *tc, struct inq_lru_stats *out)
{
    if (!out) return;
    if (!tc) {
        inq_lru_get_stats(NULL, out);
        return;
    }
    inq_lru_get_stats(tc->lru, out);
    out->max_bytes += sizeof *tc;
    out->used_bytes += sizeof *tc;
    out->peak_bytes += sizeof *tc;
}
