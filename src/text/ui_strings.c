/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "text.h"
#include "fmt/fmt_textxml.h"

#include <stdlib.h>
#include <string.h>

#define UI_MAX_ENTRIES 16384u
#define UI_MAX_BYTES ((size_t)4u * 1024u * 1024u)

struct ordered_entry {
    struct inq_ui_string_entry entry;
    size_t order;
};

struct string_buffer {
    char *data;
    size_t len;
    size_t cap;
};

struct scan_context {
    struct ordered_entry *entries;
    size_t count;
    size_t capacity;
    size_t bytes;
    size_t depth;
    char *id;
    size_t id_bytes;
    struct string_buffer text;
    bool failed;
};

static unsigned char ascii_lower(unsigned char ch)
{
    return ch >= 'A' && ch <= 'Z' ? (unsigned char)(ch + ('a' - 'A')) : ch;
}

static int ascii_icmp(const char *a, const char *b)
{
    while (*a && ascii_lower((unsigned char)*a) == ascii_lower((unsigned char)*b)) {
        ++a;
        ++b;
    }
    return (int)ascii_lower((unsigned char)*a) - (int)ascii_lower((unsigned char)*b);
}

static uint64_t id_hash(const char *id)
{
    uint64_t hash = UINT64_C(14695981039346656037);
    while (*id) {
        hash ^= ascii_lower((unsigned char)*id++);
        hash *= UINT64_C(1099511628211);
    }
    return hash;
}

static bool name_is(const char *name, size_t len, const char *lower)
{
    if (len != strlen(lower)) {
        return false;
    }
    for (size_t i = 0u; i < len; ++i) {
        if (ascii_lower((unsigned char)name[i]) != (unsigned char)lower[i]) {
            return false;
        }
    }
    return true;
}

static bool ascii_space(char ch)
{
    return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' ||
           ch == '\v' || ch == '\f';
}

static const char *id_attribute(const struct inq_xml_tok *tok, size_t *len)
{
    if (tok->attrs_len == 0u) {
        return NULL;
    }
    const char *p = tok->attrs;
    const char *end = p + tok->attrs_len;

    /* The scanner has already validated each attribute's delimiters. */
    while (p < end) {
        while (p < end && ascii_space(*p)) {
            ++p;
        }
        if (p == end) {
            break;
        }
        const char *name = p;
        while (!ascii_space(*p) && *p != '=') {
            ++p;
        }
        bool is_id = name_is(name, (size_t)(p - name), "id");
        while (*p++ != '=') {
        }
        while (ascii_space(*p)) {
            ++p;
        }
        char quote = *p++;
        const char *value = p;
        while (*p != quote) {
            ++p;
        }
        if (is_id) {
            *len = (size_t)(p - value);
            return value;
        }
        ++p;
    }
    return NULL;
}

static unsigned int hex_digit(unsigned char ch)
{
    if (ch >= '0' && ch <= '9') {
        return ch - '0';
    }
    ch = ascii_lower(ch);
    return ch >= 'a' && ch <= 'f' ? ch - 'a' + 10u : 16u;
}

static size_t read_entity(const char *p, size_t len, uint32_t *value)
{
    static const struct {
        const char *name;
        uint32_t value;
    } named[] = {
        { "&amp;", '&' }, { "&lt;", '<' }, { "&gt;", '>' },
        { "&quot;", '"' }, { "&apos;", '\'' }
    };

    if (len < 2u || p[1] != '#') {
        for (size_t i = 0u; i < sizeof named / sizeof named[0]; ++i) {
            size_t width = strlen(named[i].name);
            if (len >= width && memcmp(p, named[i].name, width) == 0) {
                *value = named[i].value;
                return width;
            }
        }
        return 0u;
    }

    size_t i = 2u;
    unsigned int base = 10u;
    if (i < len && p[i] == 'x') {
        base = 16u;
        ++i;
    }
    size_t start = i;
    uint32_t cp = 0u;
    for (; i < len && p[i] != ';'; ++i) {
        unsigned int digit = hex_digit((unsigned char)p[i]);
        if (digit >= base || cp > (0x10FFFFu - digit) / base) {
            return 0u;
        }
        cp = cp * base + digit;
    }
    /* U+0000 cannot be stored in a NUL-terminated XML string. */
    if (i == start || i == len || cp == 0u || (cp >= 0xD800u && cp <= 0xDFFFu)) {
        return 0u;
    }
    *value = cp;
    return i + 1u;
}

static size_t encode_utf8(uint32_t cp, unsigned char bytes[4])
{
    if (cp < 0x80u) {
        bytes[0] = (unsigned char)cp;
        return 1u;
    }

    size_t width = cp < 0x800u ? 2u : (cp < 0x10000u ? 3u : 4u);
    static const unsigned char prefix[] = { 0u, 0u, 0xC0u, 0xE0u, 0xF0u };
    for (size_t i = width - 1u; i > 0u; --i) {
        bytes[i] = (unsigned char)(0x80u | (cp & 0x3Fu));
        cp >>= 6;
    }
    bytes[0] = (unsigned char)(prefix[width] | cp);
    return width;
}

static bool append_bytes(struct string_buffer *buf, const void *data, size_t len,
                         size_t limit)
{
    if (buf->len >= limit || len >= limit - buf->len) {
        return false;
    }
    size_t needed = buf->len + len + 1u;
    if (needed > buf->cap) {
        size_t cap = buf->cap ? buf->cap * 2u : 32u;
        if (cap < needed) {
            cap = needed;
        }
        if (cap > limit) {
            cap = limit;
        }
        char *grown = realloc(buf->data, cap);
        if (!grown) {
            return false;
        }
        buf->data = grown;
        buf->cap = cap;
    }
    memcpy(buf->data + buf->len, data, len);
    buf->len += len;
    buf->data[buf->len] = '\0';
    return true;
}

static bool append_decoded(struct string_buffer *buf, const char *p, size_t len,
                           size_t limit)
{
    while (len > 0u) {
        const char *amp = memchr(p, '&', len);
        size_t literal = amp ? (size_t)(amp - p) : len;
        if (literal > 0u) {
            if (!append_bytes(buf, p, literal, limit)) {
                return false;
            }
            p += literal;
            len -= literal;
        }
        if (amp) {
            uint32_t cp;
            size_t consumed = read_entity(p, len, &cp);
            unsigned char bytes[4];
            size_t width;
            if (consumed > 0u) {
                width = encode_utf8(cp, bytes);
            } else {
                bytes[0] = '&';
                width = 1u;
                consumed = 1u;
            }
            if (!append_bytes(buf, bytes, width, limit)) {
                return false;
            }
            p += consumed;
            len -= consumed;
        }
    }
    return true;
}

static bool finish_string(struct scan_context *ctx)
{
    if (!ctx->id) {
        return true;
    }
    if (!ctx->text.data &&
        !append_bytes(&ctx->text, "", 0u, UI_MAX_BYTES - ctx->bytes - ctx->id_bytes)) {
        return false;
    }
    if (ctx->count == ctx->capacity) {
        size_t cap = ctx->capacity ? ctx->capacity * 2u : 32u;
        struct ordered_entry *grown = realloc(ctx->entries, cap * sizeof *grown);
        if (!grown) {
            return false;
        }
        ctx->entries = grown;
        ctx->capacity = cap;
    }

    ctx->entries[ctx->count] = (struct ordered_entry){
        .entry = { ctx->id, ctx->text.data },
        .order = ctx->count
    };
    ++ctx->count;
    ctx->bytes += ctx->id_bytes + ctx->text.len + 1u;
    ctx->id = NULL;
    ctx->id_bytes = 0u;
    ctx->text = (struct string_buffer){0};
    return true;
}

static bool collect_token(struct scan_context *ctx, const struct inq_xml_tok *tok)
{
    if (tok->kind == INQ_XML_TOK_TEXT) {
        return ctx->depth == 0u || !ctx->id ||
               append_decoded(&ctx->text, tok->text, tok->text_len,
                              UI_MAX_BYTES - ctx->bytes - ctx->id_bytes);
    }

    bool is_string = name_is(tok->name, tok->name_len, "string");
    if (ctx->depth > 0u) {
        if (tok->kind == INQ_XML_TOK_OPEN) {
            ++ctx->depth;
        } else if (tok->kind == INQ_XML_TOK_CLOSE) {
            if (ctx->depth > 1u) {
                --ctx->depth;
            } else if (is_string) {
                ctx->depth = 0u;
                return finish_string(ctx);
            }
        }
        return true;
    }
    if (!is_string || tok->kind == INQ_XML_TOK_CLOSE) {
        return true;
    }

    size_t len;
    const char *value = id_attribute(tok, &len);
    if (value && len > 0u) {
        if (ctx->count == UI_MAX_ENTRIES) {
            return false;
        }
        struct string_buffer id = {0};
        if (!append_decoded(&id, value, len, UI_MAX_BYTES - ctx->bytes)) {
            free(id.data);
            return false;
        }
        ctx->id = id.data;
        ctx->id_bytes = id.len + 1u;
    }
    if (tok->kind == INQ_XML_TOK_SELF_CLOSE) {
        return finish_string(ctx);
    }
    ctx->depth = 1u;
    return true;
}

static bool scan_cb(const struct inq_xml_tok *tok, void *user)
{
    struct scan_context *ctx = user;
    ctx->failed = !collect_token(ctx, tok);
    return !ctx->failed;
}

static int compare_entries(const void *lhs, const void *rhs)
{
    const struct ordered_entry *a = lhs;
    const struct ordered_entry *b = rhs;
    int cmp = ascii_icmp(a->entry.id, b->entry.id);
    if (cmp != 0) {
        return cmp;
    }
    /* Put the last occurrence first within each group. */
    return (a->order < b->order) - (a->order > b->order);
}

static bool publish_entries(struct scan_context *ctx, struct inq_ui_strings *out)
{
    if (ctx->count == 0u) {
        return true;
    }
    struct inq_ui_string_entry *entries = malloc(ctx->count * sizeof *entries);
    if (!entries) {
        return false;
    }
    qsort(ctx->entries, ctx->count, sizeof *ctx->entries, compare_entries);
    size_t count = 0u;
    for (size_t i = 0u; i < ctx->count; ++i) {
        struct inq_ui_string_entry *entry = &ctx->entries[i].entry;
        if (count == 0u || ascii_icmp(entries[count - 1u].id, entry->id) != 0) {
            entries[count++] = *entry;
            *entry = (struct inq_ui_string_entry){0};
        }
    }
    size_t slots = 1u;
    while (slots < count * 2u) slots <<= 1u;
    uint32_t *hash_slots = malloc(slots * sizeof *hash_slots);
    if (!hash_slots) {
        for (size_t i = 0u; i < count; ++i) {
            free(entries[i].id); free(entries[i].text);
        }
        free(entries);
        return false;
    }
    for (size_t i = 0u; i < slots; ++i) hash_slots[i] = UINT32_MAX;
    for (size_t i = 0u; i < count; ++i) {
        size_t slot = (size_t)id_hash(entries[i].id) & (slots - 1u);
        while (hash_slots[slot] != UINT32_MAX) slot = (slot + 1u) & (slots - 1u);
        hash_slots[slot] = (uint32_t)i;
    }
    *out = (struct inq_ui_strings){ entries, count, hash_slots, slots - 1u };
    return true;
}

static bool ui_strings_parse_impl(const uint8_t *raw, size_t len, bool use_lang,
                                  enum inq_lang lang, struct inq_ui_strings *out)
{
    if (!out || (!raw && len > 0u)) {
        return false;
    }

    const uint8_t empty = 0u;
    char *utf8 = NULL;
    size_t utf8_len;
    if ((use_lang ? inq_textxml_to_utf8_lang(raw ? raw : &empty, len, lang, &utf8, &utf8_len)
                  : inq_textxml_to_utf8(raw ? raw : &empty, len, &utf8, &utf8_len)) != INQ_FMT_OK) {
        return false;
    }

    struct scan_context ctx = {0};
    struct inq_ui_strings parsed = {0};
    bool ok = inq_textxml_scan(utf8, utf8_len, scan_cb, &ctx) == INQ_FMT_OK &&
              !ctx.failed && publish_entries(&ctx, &parsed);
    free(utf8);
    free(ctx.id);
    free(ctx.text.data);
    for (size_t i = 0u; i < ctx.count; ++i) {
        free(ctx.entries[i].entry.id);
        free(ctx.entries[i].entry.text);
    }
    free(ctx.entries);
    if (ok) {
        inq_ui_strings_free(out);
        *out = parsed;
    }
    return ok;
}

bool inq_ui_strings_parse(const uint8_t *raw, size_t len, struct inq_ui_strings *out)
{
    return ui_strings_parse_impl(raw, len, false, INQ_LANG_EN, out);
}

bool inq_ui_strings_parse_lang(const uint8_t *raw, size_t len, enum inq_lang lang,
                               struct inq_ui_strings *out)
{
    return ui_strings_parse_impl(raw, len, true, lang, out);
}

void inq_ui_strings_free(struct inq_ui_strings *tbl)
{
    if (!tbl) {
        return;
    }
    for (size_t i = 0u; i < tbl->count; ++i) {
        free(tbl->entries[i].id);
        free(tbl->entries[i].text);
    }
    free(tbl->entries);
    free(tbl->hash_slots);
    *tbl = (struct inq_ui_strings){0};
}

const char *inq_ui_strings_get(const struct inq_ui_strings *tbl, const char *id,
                              const char *fallback)
{
    if (!tbl || !id || !id[0] || tbl->count == 0u || !tbl->entries) {
        return fallback;
    }
    if (!tbl->hash_slots) {
        size_t lo = 0u, hi = tbl->count;
        while (lo < hi) {
            size_t mid = lo + (hi - lo) / 2u;
            int cmp = ascii_icmp(id, tbl->entries[mid].id);
            if (cmp == 0) return tbl->entries[mid].text;
            if (cmp < 0) hi = mid;
            else lo = mid + 1u;
        }
        return fallback;
    }
    size_t slot = (size_t)id_hash(id) & tbl->hash_mask;
    while (tbl->hash_slots[slot] != UINT32_MAX) {
        uint32_t index = tbl->hash_slots[slot];
        if (ascii_icmp(id, tbl->entries[index].id) == 0)
            return tbl->entries[index].text;
        slot = (slot + 1u) & tbl->hash_mask;
    }
    return fallback;
}
