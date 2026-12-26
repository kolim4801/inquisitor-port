/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "fmt/fmt_itm.h"
#include "fmt/fmt_textxml.h"

#include <errno.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

enum { INQ_ITM_MAX_DEPTH = 32 };

enum mode { ITEMS, DESCS, PROJECTILES, SPELLS };
enum field_kind { NAME, FIXED_TEXT, OWNED_TEXT, SIGNED, FIXED_MILLI, FLAGS, BOOLEAN };

struct slice {
    const char *str;
    size_t len;
};

struct field {
    const char *tag;
    enum field_kind kind;
    size_t offset;
};

#define ITEM(tag, kind, member) {tag, kind, offsetof(struct inq_item_def, member)}
#define PROJ(tag, member) {tag, SIGNED, offsetof(struct inq_proj_detail, member)}

static const struct field item_fields[] = {
    ITEM("name", NAME, name),
    ITEM("picture1", FIXED_TEXT, picture1),
    ITEM("picture2", FIXED_TEXT, picture2),
    ITEM("MaxDurability", SIGNED, max_durability),
    ITEM("DifOfIdent", SIGNED, dif_of_ident),
    ITEM("DifOfRepair", SIGNED, dif_of_repair),
    ITEM("price", SIGNED, price),
    ITEM("flags", FLAGS, flags),
};

static const struct field type_fields[] = {
    ITEM("quality", SIGNED, quality),
    ITEM("ReqLevel", SIGNED, req_level),
    ITEM("HitMin", SIGNED, hit_min),
    ITEM("HitMax", SIGNED, hit_max),
    ITEM("accuracy", SIGNED, accuracy),
    ITEM("RZO", FIXED_MILLI, rzo_milli),
    ITEM("RZA", FIXED_MILLI, rza_milli),
    ITEM("TwoHandedness", BOOLEAN, two_handed),
    ITEM("type", SIGNED, potion_type),
    ITEM("MagicType", SIGNED, magic_type),
    ITEM("RestTime", SIGNED, rest_time),
};

static const struct field desc_fields[] = {
    ITEM("name", NAME, name),
    ITEM("visname", OWNED_TEXT, vis_name),
    ITEM("desc", OWNED_TEXT, desc),
};

static const struct field proj_fields[] = {
    PROJ("moveType", move_type),
    PROJ("speed", speed),
    PROJ("range", range),
};

struct parser {
    enum mode mode;
    enum inq_fmt_err err;
    struct inq_itm_db items;
    struct inq_proj_db projectiles;
    struct inq_spell_names spells;
    size_t capacity;
    size_t depth, record_depth, capture_depth;
    struct slice stack[INQ_ITM_MAX_DEPTH];
    const struct field *field;
    void *record;
    char **spell;
    char *text;
    size_t text_len, text_capacity;
};

static bool ascii_space(char ch)
{
    return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' ||
           ch == '\f' || ch == '\v';
}

static unsigned char ascii_lower(unsigned char ch)
{
    return ch >= 'A' && ch <= 'Z' ? (unsigned char)(ch + ('a' - 'A')) : ch;
}

static bool matches(struct slice a, const char *b)
{
    if (a.len != strlen(b)) {
        return false;
    }
    for (size_t i = 0; i < a.len; ++i) {
        if (ascii_lower((unsigned char)a.str[i]) != ascii_lower((unsigned char)b[i])) {
            return false;
        }
    }
    return true;
}

static bool name_equals(const char *a, const char *b)
{
    return matches((struct slice){a, strlen(a)}, b);
}

static uint64_t hash_name(const char *name)
{
    uint64_t hash = UINT64_C(14695981039346656037);
    for (; *name; ++name) {
        hash ^= ascii_lower((unsigned char)*name);
        hash *= UINT64_C(1099511628211);
    }
    return hash;
}

static struct slice trim(struct slice value)
{
    while (value.len && ascii_space(*value.str)) {
        ++value.str;
        --value.len;
    }
    while (value.len && ascii_space(value.str[value.len - 1u])) {
        --value.len;
    }
    return value;
}

static struct slice attr(const struct inq_xml_tok *tok, const char *key)
{
    if (tok->attrs_len == 0u) {
        return (struct slice){0};
    }
    /* The scanner validates the attribute delimiters before calling us. */
    const char *p = tok->attrs;
    const char *end = p + tok->attrs_len;
    while (p < end) {
        while (p < end && ascii_space(*p)) {
            ++p;
        }
        if (p == end) {
            break;
        }
        const char *start = p;
        while (*p != '=' && !ascii_space(*p)) {
            ++p;
        }
        struct slice name = {start, (size_t)(p - start)};
        while (ascii_space(*p)) {
            ++p;
        }
        ++p;
        while (ascii_space(*p)) {
            ++p;
        }
        char quote = *p++;
        start = p;
        while (*p != quote) {
            ++p;
        }
        if (matches(name, key)) {
            return (struct slice){start, (size_t)(p - start)};
        }
        ++p;
    }
    return (struct slice){0};
}

static bool decimal_index(struct slice value, unsigned max, unsigned *out)
{
    unsigned number = 0;
    if (!value.len) {
        return false;
    }
    for (size_t i = 0; i < value.len; ++i) {
        char ch = value.str[i];
        if (ch < '0' || ch > '9') {
            return false;
        }
        number = number * 10u + (unsigned)(ch - '0');
        if (number > max) {
            return false;
        }
    }
    *out = number;
    return true;
}

static enum inq_fmt_err copy_fixed(char dest[64], struct slice value, bool required)
{
    if (required && !value.len) {
        return INQ_FMT_ERR_BAD_DATA;
    }
    if (value.len >= 64u) {
        return INQ_FMT_ERR_OVERFLOW;
    }
    if (value.len) {
        memcpy(dest, value.str, value.len);
    }
    dest[value.len] = '\0';
    return INQ_FMT_OK;
}

static void *grow(struct parser *p, void *data, size_t count, size_t size,
                  size_t *capacity)
{
    if (count <= *capacity) {
        return data;
    }
    if (count > SIZE_MAX / size) {
        p->err = INQ_FMT_ERR_OVERFLOW;
        return NULL;
    }
    size_t next = *capacity <= SIZE_MAX / size / 2u ? *capacity * 2u : count;
    if (next < count) {
        next = count;
    }
    void *allocated = realloc(data, next * size);
    if (!allocated) {
        p->err = INQ_FMT_ERR_OOM;
        return NULL;
    }
    *capacity = next;
    return allocated;
}

static void start_item(struct parser *p, const struct inq_xml_tok *tok)
{
    unsigned type = 0;
    if (p->mode == ITEMS && !decimal_index(trim(attr(tok, "type")), UINT8_MAX, &type)) {
        p->err = INQ_FMT_ERR_BAD_DATA;
        return;
    }
    struct inq_itm_db *db = &p->items;
    struct inq_item_def *items = grow(p, db->items, db->count + 1u,
                                     sizeof *items, &p->capacity);
    if (items) {
        db->items = items;
        struct inq_item_def *item = &items[db->count++];
        *item = (struct inq_item_def){.type = (uint8_t)type};
        p->record = item;
        p->record_depth = p->depth;
    }
}

static void start_projectile(struct parser *p, const struct inq_xml_tok *tok)
{
    struct inq_proj_detail projectile = {0};
    p->err = copy_fixed(projectile.name, trim(attr(tok, "name")), true);
    if (p->err != INQ_FMT_OK) {
        return;
    }
    struct inq_proj_db *db = &p->projectiles;
    struct inq_proj_detail *items = grow(p, db->items, db->count + 1u,
                                        sizeof *items, &p->capacity);
    if (items) {
        db->items = items;
        items[db->count] = projectile;
        p->record = &items[db->count++];
        p->record_depth = p->depth;
    }
}

static void start_spell(struct parser *p, const struct inq_xml_tok *tok)
{
    struct slice id = attr(tok, "id");
    p->record_depth = p->depth;
    if (!id.len) {
        p->err = INQ_FMT_ERR_BAD_DATA;
        return;
    }
    static const char prefix[] = "SpellName_";
    size_t prefix_len = sizeof prefix - 1u;
    unsigned index;
    if (id.len > prefix_len && memcmp(id.str, prefix, prefix_len) == 0 &&
        decimal_index((struct slice){id.str + prefix_len, id.len - prefix_len},
                      INQ_SPELL_NAME_COUNT - 1u, &index)) {
        p->spell = &p->spells.names[index];
        p->capture_depth = p->depth;
    }
}

static void select_field(struct parser *p, struct slice tag,
                         const struct field *fields, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        if (matches(tag, fields[i].tag)) {
            p->field = &fields[i];
            p->capture_depth = p->depth;
            return;
        }
    }
}

#define SELECT(p, tag, fields) select_field(p, tag, fields, sizeof fields / sizeof fields[0])

static void start_element(struct parser *p, const struct inq_xml_tok *tok)
{
    struct slice tag = p->stack[p->depth - 1u];
    struct slice parent = p->depth > 1u ? p->stack[p->depth - 2u] : (struct slice){0};

    if (!p->record_depth) {
        if ((p->mode == ITEMS || p->mode == DESCS) && matches(tag, "item")) {
            start_item(p, tok);
        } else if (p->mode == PROJECTILES && matches(tag, "projectile")) {
            start_projectile(p, tok);
        } else if (p->mode == SPELLS && matches(tag, "string") && (p->depth == 1u || matches(parent, "strings"))) {
            start_spell(p, tok);
        }
    } else if (!p->capture_depth) {
        if (p->depth == p->record_depth + 1u) {
            switch (p->mode) {
            case ITEMS: SELECT(p, tag, item_fields); break;
            case DESCS: SELECT(p, tag, desc_fields); break;
            case PROJECTILES: SELECT(p, tag, proj_fields); break;
            case SPELLS: break;
            }
        } else if (p->mode == ITEMS && p->depth == p->record_depth + 2u &&
                   matches(parent, "typedata")) {
            SELECT(p, tag, type_fields);
        }
    }
}

static enum inq_fmt_err replace_text(char **dest, struct slice value)
{
    char *text = malloc(value.len + 1u);
    if (!text) {
        return INQ_FMT_ERR_OOM;
    }
    memcpy(text, value.str, value.len);
    text[value.len] = '\0';
    free(*dest);
    *dest = text;
    return INQ_FMT_OK;
}

static enum inq_fmt_err store_field(const struct field *field, void *record,
                                    struct slice value)
{
    void *dest = (unsigned char *)record + field->offset;
    switch (field->kind) {
    case NAME:
    case FIXED_TEXT:
        return copy_fixed(dest, value, field->kind == NAME);
    case OWNED_TEXT:
        return replace_text(dest, value);
    case FIXED_MILLI: {
        if (!value.len) {
            return INQ_FMT_ERR_BAD_DATA;
        }
        const char *p = value.str;
        const char *end = p + value.len;
        bool neg = (*p == '-');
        if (neg || *p == '+') {
            ++p;
        }

        bool has_digits = false;
        int64_t whole = 0;
        while (p != end && *p >= '0' && *p <= '9') {
            has_digits = true;
            if (whole < 1000) {
                whole = whole * 10 + (*p - '0');
                if (whole > 1000) {
                    whole = 1000;
                }
            }
            ++p;
        }

        int64_t frac = 0;
        if (p != end && *p == '.') {
            ++p;
            int weight = 100;
            while (p != end && *p >= '0' && *p <= '9') {
                has_digits = true;
                frac += (*p - '0') * weight;
                weight /= 10;
                ++p;
            }
        }
        if (!has_digits || p != end) {
            return INQ_FMT_ERR_BAD_DATA;
        }

        int64_t milli = whole * 1000 + frac;
        if (neg) {
            milli = -milli;
        }
        if (milli < -1000000) {
            milli = -1000000;
        } else if (milli > 1000000) {
            milli = 1000000;
        }
        *(int32_t *)dest = (int32_t)milli;
        return INQ_FMT_OK;
    }
    case FLAGS: {
        char *end;
        int base = value.len > 2u && value.str[0] == '0' &&
                   ascii_lower((unsigned char)value.str[1]) == 'x' ? 16 : 10;
        errno = 0;
        uintmax_t number = strtoumax(value.str, &end, base);
        if (!value.len || *value.str == '-' || end != value.str + value.len ||
            errno == ERANGE || number > UINT32_MAX) {
            return INQ_FMT_ERR_BAD_DATA;
        }
        *(uint32_t *)dest = (uint32_t)number;
        return INQ_FMT_OK;
    }
    case BOOLEAN:
        if (matches(value, "true") || matches(value, "false")) {
            *(bool *)dest = matches(value, "true");
            return INQ_FMT_OK;
        }
        /* Numeric booleans use the same signed conversion as other fields. */
        /* fall through */
    case SIGNED: {
        char *end;
        errno = 0;
        intmax_t number = strtoimax(value.str, &end, 10);
        if (!value.len || end != value.str + value.len ||
            errno == ERANGE || number < INT32_MIN || number > INT32_MAX) {
            return INQ_FMT_ERR_BAD_DATA;
        }
        if (field->kind == BOOLEAN) {
            *(bool *)dest = number != 0;
        } else {
            *(int32_t *)dest = (int32_t)number;
        }
        return INQ_FMT_OK;
    }
    }
    return INQ_FMT_ERR_BAD_DATA;
}

static void finish_element(struct parser *p)
{
    if (p->depth == p->capture_depth) {
        if (p->text) {
            p->text[p->text_len] = '\0';
        }
        struct slice value = trim((struct slice){p->text ? p->text : "", p->text_len});
        p->err = p->spell ? replace_text(p->spell, value)
                          : store_field(p->field, p->record, value);
        p->spell = NULL;
        p->field = NULL;
        p->capture_depth = 0u;
        p->text_len = 0u;
    }
    if (p->depth == p->record_depth) {
        if ((p->mode == ITEMS || p->mode == DESCS) &&
            !((struct inq_item_def *)p->record)->name[0]) {
            p->err = INQ_FMT_ERR_BAD_DATA;
        }
        p->record_depth = 0u;
        p->record = NULL;
    }
    --p->depth;
}

static bool token(const struct inq_xml_tok *tok, void *user)
{
    struct parser *p = user;
    struct slice tag = {tok->name, tok->name_len};
    switch (tok->kind) {
    case INQ_XML_TOK_TEXT:
        if (p->capture_depth && tok->text_len) {
            char *text = grow(p, p->text, p->text_len + tok->text_len + 1u,
                              sizeof *text, &p->text_capacity);
            if (text) {
                p->text = text;
                memcpy(text + p->text_len, tok->text, tok->text_len);
                p->text_len += tok->text_len;
            }
        }
        break;
    case INQ_XML_TOK_CLOSE:
        if (!p->depth || p->stack[p->depth - 1u].len != tag.len ||
            memcmp(p->stack[p->depth - 1u].str, tag.str, tag.len) != 0) {
            p->err = INQ_FMT_ERR_BAD_DATA;
        } else {
            finish_element(p);
        }
        break;
    case INQ_XML_TOK_OPEN:
    case INQ_XML_TOK_SELF_CLOSE:
        if (p->depth == INQ_ITM_MAX_DEPTH) {
            p->err = INQ_FMT_ERR_OVERFLOW;
            break;
        }
        p->stack[p->depth++] = tag;
        start_element(p, tok);
        if (p->err == INQ_FMT_OK && tok->kind == INQ_XML_TOK_SELF_CLOSE) {
            finish_element(p);
        }
        break;
    }
    return p->err == INQ_FMT_OK;
}

static enum inq_fmt_err parse(struct parser *p, const uint8_t *buf, size_t len,
                              bool use_lang, enum inq_lang lang)
{
    char *utf8;
    size_t utf8_len;
    if (!len) {
        return INQ_FMT_ERR_BAD_DATA;
    }
    enum inq_fmt_err err = use_lang
        ? inq_textxml_to_utf8_lang(buf, len, lang, &utf8, &utf8_len)
        : inq_textxml_to_utf8(buf, len, &utf8, &utf8_len);
    if (err != INQ_FMT_OK) {
        return err;
    }
    err = inq_textxml_scan(utf8, utf8_len, token, p);
    free(utf8);
    free(p->text);
    if (err != INQ_FMT_OK) {
        return err;
    }
    if (p->err != INQ_FMT_OK) {
        return p->err;
    }
    if (p->depth) {
        return INQ_FMT_ERR_TRUNCATED;
    }
    if (p->items.count || p->projectiles.count) {
        return INQ_FMT_OK;
    }
    for (size_t i = 0; i < INQ_SPELL_NAME_COUNT; ++i) {
        if (p->spells.names[i]) {
            return INQ_FMT_OK;
        }
    }
    return INQ_FMT_ERR_BAD_DATA;
}

void inq_itm_free(struct inq_itm_db *db)
{
    if (db) {
        for (size_t i = 0; i < db->count; ++i) {
            free(db->items[i].vis_name);
            free(db->items[i].desc);
        }
        free(db->items);
        free(db->buckets);
        *db = (struct inq_itm_db){0};
    }
}

static void itm_build_index(struct inq_itm_db *db)
{
    if (!db || !db->count || db->count > UINT32_MAX)
        return;
    size_t cap = 8u;
    while (cap / 2u < db->count) {
        if (cap > SIZE_MAX / 2u)
            return;
        cap *= 2u;
    }
    if (cap > SIZE_MAX / sizeof *db->buckets)
        return;
    uint32_t *buckets = malloc(cap * sizeof *buckets);
    if (!buckets)
        return;
    for (size_t i = 0; i < cap; ++i)
        buckets[i] = UINT32_MAX;
    for (size_t i = 0; i < db->count; ++i) {
        size_t slot = (size_t)hash_name(db->items[i].name) & (cap - 1u);
        while (buckets[slot] != UINT32_MAX)
            slot = (slot + 1u) & (cap - 1u);
        buckets[slot] = (uint32_t)i;
    }
    db->buckets = buckets;
    db->bucket_mask = cap - 1u;
}

void inq_proj_details_free(struct inq_proj_db *db)
{
    if (db) {
        free(db->items);
        *db = (struct inq_proj_db){0};
    }
}

void inq_spell_names_free(struct inq_spell_names *out)
{
    if (out) {
        for (size_t i = 0; i < INQ_SPELL_NAME_COUNT; ++i) {
            free(out->names[i]);
        }
        *out = (struct inq_spell_names){0};
    }
}

static enum inq_fmt_err itm_parse_impl(const uint8_t *buf, size_t len, struct inq_itm_db *out,
                                       bool use_lang, enum inq_lang lang)
{
    if (!out) {
        return INQ_FMT_ERR_INVALID_ARG;
    }
    *out = (struct inq_itm_db){0};
    struct parser p = {.mode = ITEMS};
    enum inq_fmt_err err = parse(&p, buf, len, use_lang, lang);
    if (err == INQ_FMT_OK) {
        *out = p.items;
        itm_build_index(out);
    } else {
        inq_itm_free(&p.items);
    }
    return err;
}

enum inq_fmt_err inq_itm_parse(const uint8_t *buf, size_t len, struct inq_itm_db *out)
{
    return itm_parse_impl(buf, len, out, false, INQ_LANG_EN);
}

enum inq_fmt_err inq_itm_parse_lang(const uint8_t *buf, size_t len, enum inq_lang lang, struct inq_itm_db *out)
{
    return itm_parse_impl(buf, len, out, true, lang);
}

static enum inq_fmt_err proj_details_parse_impl(const uint8_t *buf, size_t len, struct inq_proj_db *out,
                                                bool use_lang, enum inq_lang lang)
{
    if (!out) {
        return INQ_FMT_ERR_INVALID_ARG;
    }
    *out = (struct inq_proj_db){0};
    struct parser p = {.mode = PROJECTILES};
    enum inq_fmt_err err = parse(&p, buf, len, use_lang, lang);
    if (err == INQ_FMT_OK) {
        *out = p.projectiles;
    } else {
        inq_proj_details_free(&p.projectiles);
    }
    return err;
}

enum inq_fmt_err inq_proj_details_parse(const uint8_t *buf, size_t len, struct inq_proj_db *out)
{
    return proj_details_parse_impl(buf, len, out, false, INQ_LANG_EN);
}

enum inq_fmt_err inq_proj_details_parse_lang(const uint8_t *buf, size_t len, enum inq_lang lang, struct inq_proj_db *out)
{
    return proj_details_parse_impl(buf, len, out, true, lang);
}

static enum inq_fmt_err spell_names_parse_impl(const uint8_t *buf, size_t len, struct inq_spell_names *out,
                                               bool use_lang, enum inq_lang lang)
{
    if (!out) {
        return INQ_FMT_ERR_INVALID_ARG;
    }
    *out = (struct inq_spell_names){0};
    struct parser p = {.mode = SPELLS};
    enum inq_fmt_err err = parse(&p, buf, len, use_lang, lang);
    if (err == INQ_FMT_OK) {
        *out = p.spells;
    } else {
        inq_spell_names_free(&p.spells);
    }
    return err;
}

enum inq_fmt_err inq_spell_names_parse(const uint8_t *buf, size_t len, struct inq_spell_names *out)
{
    return spell_names_parse_impl(buf, len, out, false, INQ_LANG_EN);
}

enum inq_fmt_err inq_spell_names_parse_lang(const uint8_t *buf, size_t len, enum inq_lang lang, struct inq_spell_names *out)
{
    return spell_names_parse_impl(buf, len, out, true, lang);
}

const struct inq_item_def *inq_itm_find(const struct inq_itm_db *db, const char *name)
{
    if (db && name && db->buckets) {
        size_t slot = (size_t)hash_name(name) & db->bucket_mask;
        for (size_t probes = 0; probes <= db->bucket_mask; ++probes) {
            uint32_t index = db->buckets[slot];
            if (index == UINT32_MAX)
                return NULL;
            if ((size_t)index < db->count && name_equals(db->items[index].name, name))
                return &db->items[index];
            slot = (slot + 1u) & db->bucket_mask;
        }
        return NULL;
    }
    for (size_t i = 0; db && name && i < db->count; ++i) {
        if (name_equals(db->items[i].name, name)) {
            return &db->items[i];
        }
    }
    return NULL;
}

const struct inq_proj_detail *inq_proj_details_find(const struct inq_proj_db *db, const char *name)
{
    for (size_t i = 0; db && name && i < db->count; ++i) {
        if (name_equals(db->items[i].name, name)) {
            return &db->items[i];
        }
    }
    return NULL;
}

static enum inq_fmt_err apply_descs_impl(struct inq_itm_db *db, const uint8_t *buf, size_t len,
                                         bool use_lang, enum inq_lang lang)
{
    if (!db || (db->count && !db->items)) {
        return INQ_FMT_ERR_INVALID_ARG;
    }
    struct parser p = {.mode = DESCS};
    enum inq_fmt_err err = parse(&p, buf, len, use_lang, lang);
    struct inq_itm_db updates = {0};
    size_t *buckets = NULL;
    size_t *next = NULL;
    size_t cap = 16u;
    if (err == INQ_FMT_OK && db->count > 0u) {
        const size_t max_cap = SIZE_MAX / sizeof *buckets;
        while (db->count > cap / 2u && cap <= max_cap / 2u) {
            cap *= 2u;
        }
        if (cap > max_cap || db->count > cap / 2u) {
            err = INQ_FMT_ERR_OOM;
        } else {
            buckets = malloc(cap * sizeof *buckets);
            next = malloc(db->count * sizeof *next);
            updates.items = calloc(db->count, sizeof *updates.items);
            if (!buckets || !next || !updates.items) {
                err = INQ_FMT_ERR_OOM;
            } else {
                updates.count = db->count;
            }
        }
    }
    if (err == INQ_FMT_OK && buckets) {
        for (size_t b = 0; b < cap; ++b) {
            buckets[b] = SIZE_MAX;
        }
        for (size_t j = 0; j < db->count; ++j) {
            size_t b = hash_name(db->items[j].name) & (cap - 1u);
            next[j] = buckets[b];
            buckets[b] = j;
        }
    }
    for (size_t i = 0; err == INQ_FMT_OK && buckets && i < p.items.count; ++i) {
        const struct inq_item_def *src = &p.items.items[i];
        for (size_t j = buckets[hash_name(src->name) & (cap - 1u)];
             err == INQ_FMT_OK && j != SIZE_MAX; j = next[j]) {
            if (!name_equals(db->items[j].name, src->name)) {
                continue;
            }
            struct inq_item_def *dest = &updates.items[j];
            if (src->vis_name) {
                err = replace_text(&dest->vis_name, (struct slice){src->vis_name, strlen(src->vis_name)});
            }
            if (err == INQ_FMT_OK && src->desc) {
                err = replace_text(&dest->desc, (struct slice){src->desc, strlen(src->desc)});
            }
        }
    }
    for (size_t i = 0; err == INQ_FMT_OK && i < updates.count; ++i) {
        struct inq_item_def *dest = &db->items[i];
        struct inq_item_def *src = &updates.items[i];
        if (src->vis_name) {
            free(dest->vis_name);
            dest->vis_name = src->vis_name;
            src->vis_name = NULL;
        }
        if (src->desc) {
            free(dest->desc);
            dest->desc = src->desc;
            src->desc = NULL;
        }
    }
    free(buckets);
    free(next);
    inq_itm_free(&updates);
    inq_itm_free(&p.items);
    return err;
}

enum inq_fmt_err inq_itm_apply_descs(struct inq_itm_db *db, const uint8_t *buf, size_t len)
{
    return apply_descs_impl(db, buf, len, false, INQ_LANG_EN);
}

enum inq_fmt_err inq_itm_apply_descs_lang(struct inq_itm_db *db, const uint8_t *buf, size_t len, enum inq_lang lang)
{
    return apply_descs_impl(db, buf, len, true, lang);
}
