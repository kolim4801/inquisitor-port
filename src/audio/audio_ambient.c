/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "audio.h"
#include "fmt/fmt_textxml.h"

#include <stdlib.h>
#include <string.h>

#define AMBIENT_MAX_XML_DEPTH 64u

struct slice {
    const char *data;
    size_t len;
};

static bool ascii_space(char ch)
{
    return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' ||
           ch == '\v' || ch == '\f';
}

static unsigned char ascii_lower(unsigned char ch)
{
    return ch >= 'A' && ch <= 'Z' ? (unsigned char)(ch + ('a' - 'A')) : ch;
}

static bool equals(struct slice value, const char *literal)
{
    if (value.len != strlen(literal))
        return false;
    for (size_t i = 0; i < value.len; ++i) {
        if (ascii_lower((unsigned char)value.data[i]) !=
            ascii_lower((unsigned char)literal[i]))
            return false;
    }
    return true;
}

/* The scanner validates the attribute grammar before emitting the token. */
static struct slice attribute(const struct inq_xml_tok *tok, const char *key)
{
    if (!tok->attrs_len)
        return (struct slice){0};

    const char *p = tok->attrs;
    const char *end = p + tok->attrs_len;
    while (p < end) {
        const char *name = p;
        while (*p != '=' && !ascii_space(*p))
            ++p;
        const struct slice attr_name = {name, (size_t)(p - name)};
        while (*p != '=')
            ++p;
        ++p;
        while (ascii_space(*p))
            ++p;
        const char quote = *p++;
        const char *value = p;
        while (*p != quote)
            ++p;
        if (equals(attr_name, key))
            return (struct slice){value, (size_t)(p - value)};
        ++p;
        while (p < end && ascii_space(*p))
            ++p;
    }
    return (struct slice){0};
}

static bool entity_scalar(struct slice entity, uint32_t *out)
{
    static const char *const names[] = {"amp", "lt", "gt", "quot", "apos"};
    static const char chars[] = "&<>\"'";
    for (size_t i = 0u; i < sizeof names / sizeof names[0]; ++i) {
        if (entity.len == strlen(names[i]) && memcmp(entity.data, names[i], entity.len) == 0) {
            *out = (unsigned char)chars[i];
            return true;
        }
    }
    if (entity.len < 2u || entity.data[0] != '#')
        return false;
    bool hex = entity.data[1] == 'x';
    uint32_t base = hex ? 16u : 10u;
    size_t i = hex ? 2u : 1u;
    if (i == entity.len)
        return false;
    uint32_t code = 0u;
    for (; i < entity.len; ++i) {
        unsigned char ch = ascii_lower((unsigned char)entity.data[i]);
        uint32_t digit;
        if (ch >= '0' && ch <= '9')
            digit = (uint32_t)(ch - '0');
        else if (hex && ch >= 'a' && ch <= 'f')
            digit = (uint32_t)(ch - 'a') + 10u;
        else
            return false;
        code = code * base + digit;
        if (code > 0x10ffffu)
            return false;
    }
    if (code != 0x9u && code != 0xau && code != 0xdu &&
        !(code >= 0x20u && code <= 0xd7ffu) &&
        !(code >= 0xe000u && code <= 0xfffdu) && code < 0x10000u)
        return false;
    *out = code;
    return true;
}

static size_t encode_utf8_scalar(uint32_t code, char out[4])
{
    size_t bytes = code < 0x80u ? 1u : code < 0x800u ? 2u : code < 0x10000u ? 3u : 4u;
    static const uint8_t prefix[] = {0u, 0u, 0xc0u, 0xe0u, 0xf0u};
    for (size_t b = bytes; b > 1u; --b) {
        out[b - 1u] = (char)(0x80u | (code & 0x3fu));
        code >>= 6;
    }
    out[0] = (char)(prefix[bytes] | code);
    return bytes;
}

static bool decode_entities(struct slice src, char *dst, size_t capacity)
{
    size_t used = 0u;
    for (size_t i = 0u; i < src.len;) {
        unsigned char ch = (unsigned char)src.data[i++];
        if (!ch)
            return false;
        if (ch != '&') {
            if (capacity - used <= 1u)
                return false;
            dst[used++] = (char)ch;
            continue;
        }

        size_t start = i;
        while (i < src.len && src.data[i] != ';')
            ++i;
        uint32_t code;
        if (i == src.len || !entity_scalar((struct slice){src.data + start, i - start}, &code))
            return false;
        ++i;

        char utf8[4];
        size_t bytes = encode_utf8_scalar(code, utf8);
        if (capacity - used <= bytes)
            return false;
        memcpy(dst + used, utf8, bytes);
        used += bytes;
    }
    if (used == capacity)
        return false;
    dst[used] = '\0';
    return true;
}

static bool decode_attr(const struct inq_xml_tok *tok, const char *key,
                        char *dst, size_t capacity, struct slice *out)
{
    struct slice raw = attribute(tok, key);
    if (!raw.len) {
        *out = (struct slice){0};
        return true;
    }
    if (!decode_entities(raw, dst, capacity))
        return false;
    *out = (struct slice){dst, strlen(dst)};
    return true;
}

static uint32_t number(struct slice value, uint32_t maximum,
                       uint32_t fallback, bool clamp)
{
    while (value.len && ascii_space(*value.data)) {
        ++value.data;
        --value.len;
    }
    while (value.len && ascii_space(value.data[value.len - 1u]))
        --value.len;
    if (!value.len)
        return fallback;

    const bool negative = *value.data == '-';
    if (negative || *value.data == '+') {
        ++value.data;
        --value.len;
    }
    if (!value.len)
        return fallback;

    uint32_t result = 0;
    bool above_maximum = false;
    for (size_t i = 0; i < value.len; ++i) {
        const char ch = value.data[i];
        if (ch < '0' || ch > '9')
            return fallback;
        const uint32_t digit = (uint32_t)(ch - '0');
        if (result > maximum / 10u ||
            (result == maximum / 10u && digit > maximum % 10u)) {
            above_maximum = true;
        } else if (!above_maximum) {
            result = result * 10u + digit;
        }
    }
    if (negative)
        return clamp ? 0u : fallback;
    if (above_maximum)
        return clamp ? maximum : fallback;
    return result;
}

static bool parse_sound(const struct inq_xml_tok *tok, struct inq_ambient_sound *out)
{
    char buf[128];
    struct slice value;
    *out = (struct inq_ambient_sound){0};
    if (!decode_attr(tok, "loop", buf, sizeof buf, &value))
        return false;
    if (equals(value, "ogg"))
        out->loop = INQ_AMB_LOOP_OGG;
    else if (equals(value, "simple"))
        out->loop = INQ_AMB_LOOP_SIMPLE;
    if (!decode_attr(tok, "from", buf, sizeof buf, &value))
        return false;
    out->from_hour = (uint8_t)number(value, 23u, 255u, false);
    if (!decode_attr(tok, "to", buf, sizeof buf, &value))
        return false;
    out->to_hour = (uint8_t)number(value, 23u, 255u, false);
    if (!decode_attr(tok, "volume", buf, sizeof buf, &value))
        return false;
    out->volume = (uint8_t)number(value, 100u, 100u, true);
    if (!decode_attr(tok, "repeat", buf, sizeof buf, &value))
        return false;
    out->repeat_ms = number(value, UINT32_MAX, 0u, false);
    if (!decode_attr(tok, "reprange", buf, sizeof buf, &value))
        return false;
    out->reprange_ms = number(value, UINT32_MAX, 0u, false);
    return true;
}

struct parser {
    struct inq_ambient_db *db;
    struct inq_ambient_zone *zone;
    struct inq_ambient_sound sound;
    struct slice stack[AMBIENT_MAX_XML_DEPTH];
    size_t depth;
    bool seen_root;
    bool failed;
    char *text;
    size_t text_capacity;
    size_t text_depth;
    size_t text_used;
    size_t text_trimmed;
    bool text_overflow;
};

static void begin_text(struct parser *p, char *dst, size_t capacity)
{
    p->text = dst;
    p->text_capacity = capacity;
    p->text_depth = p->depth;
    p->text_used = 0;
    p->text_trimmed = 0;
    p->text_overflow = false;
}

static void append_text_bytes(struct parser *p, const char *bytes, size_t n, bool is_space)
{
    if (is_space && !p->text_used)
        return;
    if (!p->text_overflow && p->text_capacity > 0u && p->text_used < p->text_capacity - 1u &&
        n <= (p->text_capacity - 1u) - p->text_used) {
        memcpy(p->text + p->text_used, bytes, n);
        p->text_used += n;
        if (!is_space)
            p->text_trimmed = p->text_used;
    } else if (!is_space) {
        p->text_overflow = true;
    }
}

static bool append_text(struct parser *p, const char *text, size_t len)
{
    for (size_t i = 0u; i < len;) {
        unsigned char ch = (unsigned char)text[i++];
        if (!ch)
            return false;
        if (ch != '&') {
            append_text_bytes(p, &(char){(char)ch}, 1u, ascii_space((char)ch));
            continue;
        }
        size_t start = i;
        while (i < len && text[i] != ';')
            ++i;
        uint32_t code;
        if (i == len || !entity_scalar((struct slice){text + start, i - start}, &code))
            return false;
        ++i;
        char utf8[4];
        size_t n = encode_utf8_scalar(code, utf8);
        append_text_bytes(p, utf8, n, n == 1u && ascii_space(utf8[0]));
    }
    return true;
}

static bool append_sound(struct inq_ambient_zone *zone,
                         const struct inq_ambient_sound *sound)
{
    if (!sound->name[0])
        return true;
    if (zone->sound_count == INQ_AUDIO_MAX_ZONE_SOUNDS)
        return false;
    struct inq_ambient_sound *sounds =
        realloc(zone->sounds, (zone->sound_count + 1u) * sizeof(*sounds));
    if (!sounds)
        return false;
    zone->sounds = sounds;
    zone->sounds[zone->sound_count++] = *sound;
    return true;
}

static bool start_zone(struct parser *p, const struct inq_xml_tok *tok)
{
    char decoded[sizeof(p->zone->name)];
    struct slice name_val;
    if (!decode_attr(tok, "name", decoded, sizeof decoded, &name_val))
        return false;
    if (!name_val.len)
        return true;
    char excl_buf[128];
    struct slice excl_val;
    if (!decode_attr(tok, "exclusive", excl_buf, sizeof excl_buf, &excl_val))
        return false;
    if (p->db->zone_count == INQ_AUDIO_MAX_ZONES)
        return false;
    struct inq_ambient_zone *zones =
        realloc(p->db->zones, (p->db->zone_count + 1u) * sizeof(*zones));
    if (!zones)
        return false;
    p->db->zones = zones;
    p->zone = &zones[p->db->zone_count++];
    *p->zone = (struct inq_ambient_zone){0};
    memcpy(p->zone->name, decoded, name_val.len + 1u);
    p->zone->exclusive = !equals(excl_val, "false");
    return true;
}

static bool push_tag(struct parser *p, struct slice tag)
{
    if (p->depth >= AMBIENT_MAX_XML_DEPTH)
        return false;
    p->stack[p->depth++] = tag;
    return true;
}

static bool parse_token(struct parser *p, const struct inq_xml_tok *tok)
{
    if (tok->kind == INQ_XML_TOK_TEXT) {
        if (p->text && p->depth == p->text_depth && !append_text(p, tok->text, tok->text_len))
            return false;
        if (!p->depth) {
            for (size_t i = 0; i < tok->text_len; ++i) {
                if (!ascii_space(tok->text[i]))
                    return false;
            }
        }
        return true;
    }

    const struct slice tag = {tok->name, tok->name_len};
    if (tok->kind == INQ_XML_TOK_CLOSE) {
        if (!p->depth)
            return false;
        const struct slice open = p->stack[p->depth - 1u];
        if (open.len != tag.len || memcmp(open.data, tag.data, tag.len) != 0)
            return false;
        if (p->text && p->text_depth == p->depth) {
            if (p->text_overflow)
                return false;
            p->text[p->text_trimmed] = '\0';
            p->text = NULL;
            if (equals(tag, "sound") && !append_sound(p->zone, &p->sound))
                return false;
        }
        if (p->depth == 2u)
            p->zone = NULL;
        --p->depth;
        return true;
    }

    const bool opens = tok->kind == INQ_XML_TOK_OPEN;
    if (!p->depth) {
        if (p->seen_root || !equals(tag, "infos"))
            return false;
        p->seen_root = true;
    } else if (p->depth == 1u && equals(tag, "info")) {
        if (!start_zone(p, tok))
            return false;
        if (!opens)
            p->zone = NULL;
    }

    if (!opens)
        return true;
    if (!push_tag(p, tag))
        return false;
    if (p->zone && !p->text && p->depth == 3u) {
        if (equals(tag, "musicNormal")) {
            begin_text(p, p->zone->music_normal, sizeof(p->zone->music_normal));
        } else if (equals(tag, "sound")) {
            if (!parse_sound(tok, &p->sound))
                return false;
            begin_text(p, p->sound.name, sizeof(p->sound.name));
        }
    }
    return true;
}

static bool scan_token(const struct inq_xml_tok *tok, void *user)
{
    struct parser *p = user;
    p->failed = !parse_token(p, tok);
    return !p->failed;
}

bool inq_ambient_db_parse(const uint8_t *buf, size_t len, struct inq_ambient_db *out)
{
    if (!out)
        return false;
    *out = (struct inq_ambient_db){0};
    if (!buf || !len)
        return false;

    char *utf8;
    size_t utf8_len;
    if (inq_textxml_to_utf8(buf, len, &utf8, &utf8_len) != INQ_FMT_OK)
        return false;

    struct parser p = {.db = out};
    const enum inq_fmt_err err = inq_textxml_scan(utf8, utf8_len, scan_token, &p);
    free(utf8);
    if (err != INQ_FMT_OK || p.failed || p.depth || !p.seen_root) {
        inq_ambient_db_free(out);
        return false;
    }
    return true;
}

void inq_ambient_db_free(struct inq_ambient_db *db)
{
    if (!db)
        return;
    for (size_t i = 0; i < db->zone_count; ++i)
        free(db->zones[i].sounds);
    free(db->zones);
    *db = (struct inq_ambient_db){0};
}

const struct inq_ambient_zone *inq_ambient_db_find(const struct inq_ambient_db *db,
                                                   const char *name)
{
    if (!db || !name)
        return NULL;
    for (size_t i = 0; i < db->zone_count; ++i) {
        const char *zone_name = db->zones[i].name;
        if (equals((struct slice){zone_name, strlen(zone_name)}, name))
            return &db->zones[i];
    }
    return NULL;
}
