/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "fmt/fmt_anim2.h"
#include "core/core.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

struct span {
    const char *ptr;
    size_t len;
};

static bool space(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

static bool ascii(uint32_t c)
{
    return c <= 127 && (c >= 32 || c == 9 || c == 10 || c == 13);
}

static struct span trim(struct span s)
{
    while (s.len && space(*s.ptr)) {
        ++s.ptr;
        --s.len;
    }
    while (s.len && space(s.ptr[s.len - 1]))
        --s.len;
    return s;
}

static bool equals(struct span s, const char *str)
{
    return s.len == strlen(str) && memcmp(s.ptr, str, s.len) == 0;
}

static bool equals_ci(struct span s, const char *str)
{
    if (s.len != strlen(str))
        return false;
    for (size_t i = 0; i < s.len; ++i) {
        if (tolower((unsigned char)s.ptr[i]) != tolower((unsigned char)str[i]))
            return false;
    }
    return true;
}

static bool integer(struct span s, int64_t min, uint32_t max, int64_t *out)
{
    s = trim(s);
    bool neg = s.len && *s.ptr == '-';
    if (s.len && (neg || *s.ptr == '+')) {
        ++s.ptr;
        --s.len;
    }
    if (!s.len || (neg && min >= 0))
        return false;
    uint32_t limit = neg ? (uint32_t)-min : max;
    uint32_t value = 0;
    for (size_t i = 0; i < s.len; ++i) {
        unsigned digit = (unsigned char)s.ptr[i] - (unsigned)'0';
        if (digit > 9 || value > limit / 10 ||
            (value == limit / 10 && digit > limit % 10))
            return false;
        value = value * 10 + digit;
    }
    *out = neg ? -(int64_t)value : value;
    return true;
}

static bool signed_field(struct span s, int32_t *out)
{
    int64_t value;
    if (!integer(s, INT32_MIN, INT32_MAX, &value))
        return false;
    *out = (int32_t)value;
    return true;
}

static bool unsigned_field(struct span s, uint32_t *out)
{
    int64_t value;
    if (!integer(s, 0, UINT32_MAX, &value))
        return false;
    *out = (uint32_t)value;
    return true;
}

static bool version_field(struct span s, uint32_t *major_out, uint32_t *minor_out)
{
    s = trim(s);
    size_t dot = 0;
    while (dot < s.len && s.ptr[dot] != '.')
        ++dot;
    if (dot == s.len) {
        for (size_t i = 0; i < s.len; ++i) {
            if (s.ptr[i] < '0' || s.ptr[i] > '9')
                return false;
        }
        *minor_out = 0;
        return unsigned_field(s, major_out);
    }
    if (dot == 0 || dot + 1 == s.len)
        return false;
    for (size_t i = 0; i < s.len; ++i) {
        if (i != dot && (s.ptr[i] < '0' || s.ptr[i] > '9'))
            return false;
    }
    return unsigned_field((struct span){s.ptr, dot}, major_out) &&
           unsigned_field((struct span){s.ptr + dot + 1, s.len - dot - 1}, minor_out);
}

static bool entity(struct span s, char *out)
{
    static const char *const names[] = {"amp", "lt", "gt", "quot", "apos"};
    static const char chars[] = "&<>\"'";
    for (size_t i = 0; i < sizeof names / sizeof *names; ++i) {
        if (equals(s, names[i])) {
            *out = chars[i];
            return true;
        }
    }
    if (s.len < 2 || *s.ptr != '#')
        return false;
    size_t i = 1;
    unsigned base = 10;
    if (s.ptr[i] == 'x') {
        base = 16;
        ++i;
    }
    if (i == s.len)
        return false;
    unsigned code = 0;
    for (; i < s.len; ++i) {
        char c = s.ptr[i];
        unsigned digit;
        if (c >= '0' && c <= '9')
            digit = (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f')
            digit = (unsigned)(c - 'a') + 10u;
        else if (c >= 'A' && c <= 'F')
            digit = (unsigned)(c - 'A') + 10u;
        else
            return false;
        if (digit >= base)
            return false;
        code = code * base + digit;
        if (code > 127)
            return false;
    }
    if (!ascii(code))
        return false;
    *out = (char)code;
    return true;
}

struct text_buf {
    char *dst;
    size_t cap;
    size_t used;
    size_t trimmed;
    bool trim_ws;
    bool ws_overflow;
    bool ws_only;
};

static bool text_buf_push(struct text_buf *tb, char c)
{
    if (!tb)
        return true;
    if (tb->ws_only)
        return space(c);
    if (!tb->dst)
        return true;
    if (!tb->cap)
        return false;
    if (tb->trim_ws && space(c)) {
        if (tb->trimmed == 0)
            return true;
        if (tb->used + 1 < tb->cap) {
            tb->dst[tb->used++] = c;
            return true;
        }
        tb->ws_overflow = true;
        return true;
    }
    if (tb->ws_overflow || tb->used + 1 >= tb->cap)
        return false;
    tb->dst[tb->used++] = c;
    tb->trimmed = tb->used;
    return true;
}

static struct span text_buf_finish(struct text_buf *tb)
{
    if (tb->dst && tb->cap)
        tb->dst[tb->trimmed] = '\0';
    return (struct span){tb->dst, tb->trimmed};
}

/* A NULL buffer validates text that has no corresponding output field. */
static bool xml_text(struct span s, struct text_buf *tb, bool is_attr)
{
    bool forbid_cdata_end = !is_attr;
    if (forbid_cdata_end) {
        for (size_t i = 0; i + 2 < s.len; ++i) {
            if (s.ptr[i] == ']' && s.ptr[i + 1] == ']' && s.ptr[i + 2] == '>')
                return false;
        }
    }
    for (size_t i = 0; i < s.len; ++i) {
        char c = s.ptr[i];
        if (c == '\r') {
            if (i + 1 < s.len && s.ptr[i + 1] == '\n')
                ++i;
            c = '\n';
        }
        if (is_attr && (c == '\n' || c == '\t'))
            c = ' ';
        if (c == '&') {
            size_t start = ++i;
            while (i < s.len && s.ptr[i] != ';')
                ++i;
            if (i == s.len || !entity((struct span){s.ptr + start, i - start}, &c))
                return false;
        }
        if (!text_buf_push(tb, c))
            return false;
    }
    return true;
}

struct xml {
    const char *p, *end;
    struct inq_prj *prj;
    struct inq_mve *mve;
    size_t char_cap, item_cap, proj_cap, weapon_cap, spell_cap;
    size_t move_cap;
    size_t abil_cap;
    size_t total_items;
    bool has_version;
};

struct scope {
    uint32_t weapon, spell, move;
    uint32_t abil_sound;
    uint32_t prj_char, prj_item, prj_proj;
    unsigned *move_fields;
};

enum field { FIELD_NONE, FIELD_VERSION, FIELD_INDEX, FIELD_SOUND,
             FIELD_EFFECT_BACK, FIELD_ABIL_SOUND };

static bool take(struct xml *xml, const char *s)
{
    size_t len = strlen(s);
    if ((size_t)(xml->end - xml->p) < len || memcmp(xml->p, s, len))
        return false;
    xml->p += len;
    return true;
}

static bool skip_space(struct xml *xml)
{
    const char *start = xml->p;
    while (xml->p < xml->end && space(*xml->p))
        ++xml->p;
    return xml->p != start;
}

static bool ascii_letter(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

static bool name_start(char c)
{
    return ascii_letter(c) || c == '_' || c == ':';
}

static struct span read_name(struct xml *xml)
{
    const char *start = xml->p;
    if (start < xml->end && name_start(*start)) {
        ++xml->p;
        while (xml->p < xml->end) {
            char c = *xml->p;
            if (!name_start(c) && !(c >= '0' && c <= '9') && c != '-' && c != '.')
                break;
            ++xml->p;
        }
    }
    return (struct span){start, (size_t)(xml->p - start)};
}

static bool read_quoted(struct xml *xml, struct span *value)
{
    skip_space(xml);
    if (xml->p == xml->end || (*xml->p != '"' && *xml->p != '\''))
        return false;
    char quote = *xml->p++;
    const char *start = xml->p;
    while (xml->p < xml->end && *xml->p != quote && *xml->p != '<')
        ++xml->p;
    if (xml->p == xml->end || *xml->p != quote)
        return false;
    *value = (struct span){start, (size_t)(xml->p - start)};
    ++xml->p;
    return true;
}

static bool read_decl_value(struct xml *xml, struct span *value)
{
    skip_space(xml);
    return take(xml, "=") && read_quoted(xml, value);
}

/* XML 1.0 §2.8 */
static bool parse_xml_decl(struct xml *xml)
{
    struct span value;
    if (!skip_space(xml) || !take(xml, "version") || !read_decl_value(xml, &value) ||
        value.len < 3 || memcmp(value.ptr, "1.", 2))
        return false;
    for (size_t i = 2; i < value.len; ++i) {
        if (value.ptr[i] < '0' || value.ptr[i] > '9')
            return false;
    }

    bool had_space = skip_space(xml);
    if (had_space && take(xml, "encoding")) {
        if (!read_decl_value(xml, &value) || !value.len || !ascii_letter(value.ptr[0]))
            return false;
        for (size_t i = 1; i < value.len; ++i) {
            char c = value.ptr[i];
            if (!ascii_letter(c) && !(c >= '0' && c <= '9') &&
                c != '.' && c != '_' && c != '-')
                return false;
        }
        if (xml->prj != NULL && !equals_ci(value, "UTF-16") && !equals_ci(value, "UTF-16LE"))
            return false;
        if (xml->mve != NULL && !equals_ci(value, "UTF-8") &&
            !equals_ci(value, "US-ASCII") && !equals_ci(value, "ASCII"))
            return false;
        had_space = skip_space(xml);
    }
    if (had_space && take(xml, "standalone")) {
        if (!read_decl_value(xml, &value) || (!equals(value, "yes") && !equals(value, "no")))
            return false;
        skip_space(xml);
    }
    return take(xml, "?>");
}

static bool skip_misc(struct xml *xml, bool allow_xml_decl, bool *found)
{
    *found = true;
    if (take(xml, "<!--")) {
        while (xml->p < xml->end) {
            if (take(xml, "--"))
                return take(xml, ">");
            ++xml->p;
        }
        return false;
    }
    if (take(xml, "<?")) {
        struct span target = read_name(xml);
        if (!target.len)
            return false;
        if (target.len == 3 && (target.ptr[0] == 'x' || target.ptr[0] == 'X') &&
            (target.ptr[1] == 'm' || target.ptr[1] == 'M') &&
            (target.ptr[2] == 'l' || target.ptr[2] == 'L'))
            return allow_xml_decl && equals(target, "xml") && parse_xml_decl(xml);
        if (take(xml, "?>"))
            return true;
        if (xml->p == xml->end || !space(*xml->p))
            return false;
        while (xml->p < xml->end) {
            if (take(xml, "?>"))
                return true;
            ++xml->p;
        }
        return false;
    }
    *found = false;
    return true;
}

static void *grow_array(void *ptr, size_t *cap, uint32_t *count, size_t elem_size,
                        enum inq_fmt_err *err)
{
    if (*count >= INQ_XML2_MAX_ITEMS) {
        *err = INQ_FMT_ERR_OVERFLOW;
        return NULL;
    }
    if (*count == *cap) {
        size_t next_cap = *cap ? *cap * 2 : 16;
        if (next_cap > INQ_XML2_MAX_ITEMS)
            next_cap = INQ_XML2_MAX_ITEMS;
        void *grown = realloc(ptr, next_cap * elem_size);
        if (!grown) {
            *err = INQ_FMT_ERR_OOM;
            return NULL;
        }
        ptr = grown;
        *cap = next_cap;
    }
    memset((unsigned char *)ptr + *count * elem_size, 0, elem_size);
    ++*count;
    *err = INQ_FMT_OK;
    return ptr;
}

static enum inq_fmt_err begin_element(struct xml *xml, struct span tag, struct scope *scope,
                                      unsigned depth)
{
    enum inq_fmt_err err;
    if (xml->prj) {
        struct inq_prj *prj = xml->prj;
        if (depth == 0 && equals(tag, "version"))
            return xml->has_version ? INQ_FMT_ERR_BAD_DATA : INQ_FMT_OK;
        if (depth == 3 && equals(tag, "move")) {
            struct inq_prj_move *moves = grow_array(prj->moves, &xml->move_cap,
                                                   &prj->move_count, sizeof *moves, &err);
            if (!moves)
                return err;
            prj->moves = moves;
            scope->move = prj->move_count;
            struct inq_prj_move *move = &moves[scope->move - 1];
            move->char_id = scope->prj_char;
            move->item_id = scope->prj_item;
            move->proj_id = scope->prj_proj;
            return INQ_FMT_OK;
        }
        struct inq_prj_node **nodes;
        size_t *cap;
        uint32_t *count, *id, parent_id;
        if (depth == 0 && equals(tag, "char")) {
            nodes = &prj->chars;
            cap = &xml->char_cap;
            count = &prj->char_count;
            id = &scope->prj_char;
            parent_id = 0;
        } else if (depth == 1 && equals(tag, "item")) {
            nodes = &prj->items;
            cap = &xml->item_cap;
            count = &prj->item_count;
            id = &scope->prj_item;
            parent_id = scope->prj_char;
        } else if (depth == 2 && equals(tag, "proj")) {
            nodes = &prj->projs;
            cap = &xml->proj_cap;
            count = &prj->proj_count;
            id = &scope->prj_proj;
            parent_id = scope->prj_item;
        } else {
            return INQ_FMT_ERR_BAD_DATA;
        }
        struct inq_prj_node *grown = grow_array(*nodes, cap, count, sizeof *grown, &err);
        if (!grown)
            return err;
        *nodes = grown;
        *id = *count;
        grown[*id - 1].parent_id = parent_id;
        return INQ_FMT_OK;
    }

    struct inq_mve *mve = xml->mve;
    if (depth == 0)
        return INQ_FMT_OK;
    if (depth == 1) {
        if (equals(tag, "version"))
            return xml->has_version ? INQ_FMT_ERR_BAD_DATA : INQ_FMT_OK;
        if (equals(tag, "weapon")) {
            struct inq_mve_named *weapons = grow_array(mve->weapons, &xml->weapon_cap,
                                                      &mve->weapon_count, sizeof *weapons, &err);
            if (!weapons)
                return err;
            mve->weapons = weapons;
            scope->weapon = mve->weapon_count;
            scope->spell = 0;
            return INQ_FMT_OK;
        }
        if (equals(tag, "spell")) {
            struct inq_mve_named *spells = grow_array(mve->spells, &xml->spell_cap,
                                                     &mve->spell_count, sizeof *spells, &err);
            if (!spells)
                return err;
            mve->spells = spells;
            scope->spell = mve->spell_count;
            scope->weapon = 0;
            return INQ_FMT_OK;
        }
        if (equals(tag, "abilSound")) {
            struct inq_mve_abil_sound *sounds = grow_array(mve->abil_sounds, &xml->abil_cap,
                                                          &mve->abil_sound_count,
                                                          sizeof *sounds, &err);
            if (!sounds)
                return err;
            mve->abil_sounds = sounds;
            scope->abil_sound = mve->abil_sound_count;
            return INQ_FMT_OK;
        }
    } else if (depth == 2 && equals(tag, "move") && (scope->weapon || scope->spell)) {
        struct inq_mve_move *moves = grow_array(mve->moves, &xml->move_cap,
                                               &mve->move_count, sizeof *moves, &err);
        if (!moves)
            return err;
        mve->moves = moves;
        scope->move = mve->move_count;
        moves[scope->move - 1].weapon_id = scope->weapon;
        moves[scope->move - 1].spell_id = scope->spell;
        return INQ_FMT_OK;
    } else if (depth == 3 && scope->move &&
               (equals(tag, "index") || equals(tag, "sound") || equals(tag, "effectBack"))) {
        return INQ_FMT_OK;
    }
    return INQ_FMT_ERR_BAD_DATA;
}

static bool trimmed_name(struct span value, char *dst, size_t cap)
{
    struct text_buf tb = {.dst = dst, .cap = cap, .trim_ws = true};
    if (!xml_text(value, &tb, true))
        return false;
    struct span decoded = text_buf_finish(&tb);
    return decoded.len != 0;
}

static bool node_attr(struct inq_prj_node *node, struct span attr, struct span value)
{
    if (equals(attr, "name")) {
        struct text_buf tb = {.dst = node->name, .cap = sizeof node->name};
        if (!xml_text(value, &tb, true))
            return false;
        text_buf_finish(&tb);
        return true;
    }
    if (equals(attr, "approx")) {
        char number[96];
        struct text_buf tb = {.dst = number, .cap = sizeof number, .trim_ws = true};
        return xml_text(value, &tb, true) &&
               unsigned_field(text_buf_finish(&tb), &node->approx);
    }
    return xml_text(value, NULL, true);
}

static bool move_attr(struct xml *xml, struct scope scope, struct span attr, struct span value)
{
    if (equals(attr, "name")) {
        char *name = xml->prj ? xml->prj->moves[scope.move - 1].name
                              : xml->mve->moves[scope.move - 1].name;
        size_t cap = xml->prj ? sizeof xml->prj->moves[0].name
                              : sizeof xml->mve->moves[0].name;
        struct text_buf tb = {.dst = name, .cap = cap, .trim_ws = false};
        if (!xml_text(value, &tb, true))
            return false;
        text_buf_finish(&tb);
        return true;
    }
    if (!xml->prj)
        return xml_text(value, NULL, true);
    struct inq_prj_move *move = &xml->prj->moves[scope.move - 1];
    if (equals(attr, "sprite")) {
        struct text_buf tb = {.dst = move->sprite, .cap = sizeof move->sprite, .trim_ws = false};
        if (!xml_text(value, &tb, true))
            return false;
        text_buf_finish(&tb);
        return true;
    }
    if (!equals(attr, "approx") && !equals(attr, "move") &&
        !equals(attr, "dx") && !equals(attr, "dy"))
        return xml_text(value, NULL, true);
    char number[96];
    struct text_buf tb = {.dst = number, .cap = sizeof number, .trim_ws = true};
    if (!xml_text(value, &tb, true))
        return false;
    struct span decoded = text_buf_finish(&tb);
    if (equals(attr, "approx"))
        return unsigned_field(decoded, &move->approx);
    if (equals(attr, "move"))
        return signed_field(decoded, &move->move_idx);
    return signed_field(decoded, equals(attr, "dx") ? &move->dx : &move->dy);
}

static enum field text_field(struct xml *xml, struct span tag, struct scope scope,
                             unsigned depth)
{
    if (equals(tag, "version") && ((xml->prj && depth == 0) || (xml->mve && depth == 1)))
        return FIELD_VERSION;
    if (xml->mve && scope.abil_sound && equals(tag, "abilSound"))
        return FIELD_ABIL_SOUND;
    if (!xml->mve || !scope.move)
        return FIELD_NONE;
    if (equals(tag, "index"))
        return FIELD_INDEX;
    if (equals(tag, "sound"))
        return FIELD_SOUND;
    if (equals(tag, "effectBack"))
        return FIELD_EFFECT_BACK;
    return FIELD_NONE;
}

static bool store_text(struct xml *xml, enum field field, struct scope scope, struct span s)
{
    if (field == FIELD_NONE)
        return true;
    if (field == FIELD_VERSION) {
        if (xml->has_version ||
            !version_field(s, xml->prj ? &xml->prj->version : &xml->mve->version,
                           xml->prj ? &xml->prj->version_minor : &xml->mve->version_minor))
            return false;
        xml->has_version = true;
        return true;
    }
    if (field == FIELD_INDEX) {
        if ((*scope.move_fields & 1u) ||
            !signed_field(s, &xml->mve->moves[scope.move - 1].index))
            return false;
        *scope.move_fields |= 1u;
        return true;
    }
    s = trim(s);
    if (!s.len)
        return false;
    char *dst;
    size_t cap;
    unsigned move_bit = 0;
    if (field == FIELD_ABIL_SOUND) {
        dst = xml->mve->abil_sounds[scope.abil_sound - 1].sound;
        cap = sizeof xml->mve->abil_sounds[0].sound;
    } else {
        struct inq_mve_move *move = &xml->mve->moves[scope.move - 1];
        move_bit = field == FIELD_SOUND ? 2u : 4u;
        if (*scope.move_fields & move_bit)
            return false;
        dst = field == FIELD_SOUND ? move->sound : move->effect_back;
        cap = field == FIELD_SOUND ? sizeof move->sound : sizeof move->effect_back;
    }
    if (s.len >= cap)
        return false;
    memcpy(dst, s.ptr, s.len);
    dst[s.len] = '\0';
    if (move_bit)
        *scope.move_fields |= move_bit;
    return true;
}

static enum inq_fmt_err read_element(struct xml *xml, struct scope scope, unsigned depth,
                                     size_t root_idx)
{
    if (depth == 128)
        return INQ_FMT_ERR_OVERFLOW;
    if (xml->total_items >= INQ_XML2_MAX_ITEMS)
        return INQ_FMT_ERR_OVERFLOW;
    ++xml->total_items;
    if (!take(xml, "<"))
        return INQ_FMT_ERR_BAD_DATA;
    struct span tag = read_name(xml);
    if (!tag.len)
        return INQ_FMT_ERR_BAD_DATA;
    if (depth == 0 && xml->prj && !equals(tag, root_idx == 0 ? "version" : "char"))
        return INQ_FMT_ERR_BAD_DATA;
    if (depth == 0 && xml->mve && !equals(tag, "moves"))
        return INQ_FMT_ERR_BAD_DATA;
    enum inq_fmt_err err = begin_element(xml, tag, &scope, depth);
    if (err != INQ_FMT_OK)
        return err;
    unsigned move_fields = 0;
    bool check_mve_move = xml->mve && equals(tag, "move");
    if (check_mve_move)
        scope.move_fields = &move_fields;
    enum field field = text_field(xml, tag, scope, depth);
    struct inq_prj_node *node = NULL;
    char *name = NULL;
    size_t name_cap = 0;
    if (xml->prj) {
        if (equals(tag, "char"))
            node = &xml->prj->chars[scope.prj_char - 1];
        else if (equals(tag, "item"))
            node = &xml->prj->items[scope.prj_item - 1];
        else if (equals(tag, "proj"))
            node = &xml->prj->projs[scope.prj_proj - 1];
    } else if (equals(tag, "weapon")) {
        name = xml->mve->weapons[scope.weapon - 1].name;
        name_cap = sizeof xml->mve->weapons[0].name;
    } else if (equals(tag, "spell")) {
        name = xml->mve->spells[scope.spell - 1].name;
        name_cap = sizeof xml->mve->spells[0].name;
    } else if (field == FIELD_ABIL_SOUND) {
        name = xml->mve->abil_sounds[scope.abil_sound - 1].name;
        name_cap = sizeof xml->mve->abil_sounds[0].name;
    }
    struct span seen_attrs[16];
    size_t seen_count = 0;
    for (;;) {
        const char *before_space = xml->p;
        skip_space(xml);
        bool self_closing = take(xml, "/>");
        if (self_closing || take(xml, ">")) {
            if (name && !name[0])
                return INQ_FMT_ERR_BAD_DATA;
            if (self_closing) {
                if (!store_text(xml, field, scope, (struct span){"", 0}) ||
                    (check_mve_move && (move_fields & 3u) != 3u))
                    return INQ_FMT_ERR_BAD_DATA;
                return INQ_FMT_OK;
            }
            break;
        }
        if (xml->p == before_space)
            return INQ_FMT_ERR_BAD_DATA;
        struct span attr = read_name(xml);
        skip_space(xml);
        if (!attr.len || !take(xml, "="))
            return INQ_FMT_ERR_BAD_DATA;
        for (size_t i = 0; i < seen_count; ++i) {
            if (seen_attrs[i].len == attr.len && !memcmp(seen_attrs[i].ptr, attr.ptr, attr.len))
                return INQ_FMT_ERR_BAD_DATA;
        }
        if (seen_count == sizeof seen_attrs / sizeof seen_attrs[0])
            return INQ_FMT_ERR_OVERFLOW;
        seen_attrs[seen_count++] = attr;
        struct span value;
        if (!read_quoted(xml, &value))
            return INQ_FMT_ERR_BAD_DATA;
        bool ok;
        if (node) {
            ok = node_attr(node, attr, value);
        } else if (equals(tag, "move")) {
            ok = move_attr(xml, scope, attr, value);
        } else if (name && equals(attr, "name")) {
            ok = trimmed_name(value, name, name_cap);
        } else {
            ok = xml_text(value, NULL, true);
        }
        if (!ok)
            return INQ_FMT_ERR_BAD_DATA;
    }

    char content[96];
    struct text_buf tb = field == FIELD_NONE
        ? (struct text_buf){.ws_only = true}
        : (struct text_buf){.dst = content, .cap = sizeof content, .trim_ws = true};
    while (xml->p < xml->end) {
        if (take(xml, "</")) {
            struct span closing = read_name(xml);
            skip_space(xml);
            if (!take(xml, ">") || closing.len != tag.len ||
                memcmp(closing.ptr, tag.ptr, tag.len) ||
                !store_text(xml, field, scope, text_buf_finish(&tb)) ||
                (check_mve_move && (move_fields & 3u) != 3u))
                return INQ_FMT_ERR_BAD_DATA;
            return INQ_FMT_OK;
        }
        if (*xml->p == '<') {
            if (take(xml, "<![CDATA[")) {
                while (!take(xml, "]]>")) {
                    if (xml->p == xml->end)
                        return INQ_FMT_ERR_BAD_DATA;
                    char c = *xml->p;
                    if (c == '\r') {
                        if (xml->p + 1 < xml->end && xml->p[1] == '\n')
                            ++xml->p;
                        c = '\n';
                    }
                    if (!text_buf_push(&tb, c))
                        return INQ_FMT_ERR_BAD_DATA;
                    ++xml->p;
                }
                continue;
            }
            bool found;
            if (!skip_misc(xml, false, &found))
                return INQ_FMT_ERR_BAD_DATA;
            if (!found) {
                if (field != FIELD_NONE)
                    return INQ_FMT_ERR_BAD_DATA;
                err = read_element(xml, scope, depth + 1, 0);
                if (err != INQ_FMT_OK)
                    return err;
            }
        } else {
            const char *start = xml->p;
            while (xml->p < xml->end && *xml->p != '<')
                ++xml->p;
            struct span s = {start, (size_t)(xml->p - start)};
            if (!xml_text(s, &tb, false))
                return INQ_FMT_ERR_BAD_DATA;
        }
    }
    return INQ_FMT_ERR_BAD_DATA;
}

static enum inq_fmt_err read_document(struct xml *xml)
{
    if ((size_t)(xml->end - xml->p) >= 2 && xml->p[0] == '<' && xml->p[1] == '?') {
        bool decl_found;
        if (!skip_misc(xml, true, &decl_found))
            return INQ_FMT_ERR_BAD_DATA;
    }
    size_t roots = 0;
    for (;;) {
        bool found;
        do {
            skip_space(xml);
            if (!skip_misc(xml, false, &found))
                return INQ_FMT_ERR_BAD_DATA;
        } while (found);
        if (xml->p == xml->end || (!xml->prj && roots > 0))
            break;
        enum inq_fmt_err err = read_element(xml, (struct scope){0}, 0, roots);
        if (err != INQ_FMT_OK)
            return err;
        ++roots;
    }
    return roots > 0 && xml->has_version && xml->p == xml->end ? INQ_FMT_OK : INQ_FMT_ERR_BAD_DATA;
}

void inq_prj_free(struct inq_prj *prj)
{
    if (prj) {
        free(prj->chars);
        free(prj->items);
        free(prj->projs);
        free(prj->moves);
        *prj = (struct inq_prj){0};
    }
}

enum inq_fmt_err inq_prj_parse(const uint8_t *buf, size_t len, struct inq_prj *out)
{
    if (!out)
        return INQ_FMT_ERR_INVALID_ARG;
    *out = (struct inq_prj){0};
    if (!buf)
        return INQ_FMT_ERR_INVALID_ARG;
    if (len > INQ_XML2_MAX_BYTES)
        return INQ_FMT_ERR_OVERFLOW;
    if (len < 2)
        return INQ_FMT_ERR_TRUNCATED;
    if (buf[0] != 0xff || buf[1] != 0xfe)
        return INQ_FMT_ERR_BAD_MAGIC;
    if (len % 2)
        return INQ_FMT_ERR_BAD_DATA;

    size_t count = (len - 2) / 2;
    char *text = malloc(count + 1);
    if (!text)
        return INQ_FMT_ERR_OOM;
    for (size_t i = 0; i < count; ++i) {
        uint32_t code = (uint32_t)buf[2 + i * 2] | ((uint32_t)buf[3 + i * 2] << 8);
        if (!ascii(code)) {
            free(text);
            return INQ_FMT_ERR_BAD_DATA;
        }
        text[i] = (char)code;
    }
    struct xml xml = {.p = text, .end = text + count, .prj = out};
    enum inq_fmt_err err = read_document(&xml);
    free(text);
    if (err != INQ_FMT_OK)
        inq_prj_free(out);
    return err;
}

void inq_mve_free(struct inq_mve *mve)
{
    if (mve) {
        free(mve->weapons);
        free(mve->spells);
        free(mve->moves);
        free(mve->abil_sounds);
        *mve = (struct inq_mve){0};
    }
}

enum inq_fmt_err inq_mve_parse(const uint8_t *buf, size_t len, struct inq_mve *out)
{
    if (!out)
        return INQ_FMT_ERR_INVALID_ARG;
    *out = (struct inq_mve){0};
    if (!buf)
        return INQ_FMT_ERR_INVALID_ARG;
    if (len > INQ_XML2_MAX_BYTES)
        return INQ_FMT_ERR_OVERFLOW;
    for (size_t i = 0; i < len; ++i)
        if (!ascii(buf[i]))
            return INQ_FMT_ERR_BAD_DATA;
    const char *text = (const char *)buf;
    struct xml xml = {.p = text, .end = text + len, .mve = out};
    enum inq_fmt_err err = read_document(&xml);
    if (err != INQ_FMT_OK)
        inq_mve_free(out);
    return err;
}

void inq_gfx_ini_defaults(struct inq_gfx_ini *out)
{
    if (out)
        *out = (struct inq_gfx_ini){
            .batch_load_character_gfx = 1,
            .create_log_file = 1,
            .tree_anim_basic_swing = 14000,
            .tree_anim_max_rnd_delta = 8000,
            .tree_anim_period_ms = 7000,
            .tree_anim_max_rnd_period_delta_ms = 10000
        };
}

static bool ini_line(struct span line, struct inq_gfx_ini *gfx, bool *in_graphics)
{
    for (size_t i = 0; i < line.len; ++i) {
        char c = line.ptr[i];
        if (c == '#' || c == ';' || (c == '/' && i + 1 < line.len && line.ptr[i + 1] == '/')) {
            line.len = i;
            break;
        }
    }
    line = trim(line);
    if (!line.len)
        return true;
    if (*line.ptr == '[') {
        if (line.len <= 2 || line.ptr[line.len - 1] != ']')
            return false;
        struct span section = trim((struct span){line.ptr + 1, line.len - 2});
        if (!section.len)
            return false;
        *in_graphics = equals_ci(section, "Graphics");
        return true;
    }
    if (!*in_graphics)
        return true;
    const char *eq = memchr(line.ptr, '=', line.len);
    if (!eq)
        return false;
    struct span key = trim((struct span){line.ptr, (size_t)(eq - line.ptr)});
    if (!key.len)
        return false;
    enum {
        INI_NONE, INI_BATCH_LOAD, INI_CREATE_LOG, INI_SWING, INI_SWING_DELTA,
        INI_PERIOD, INI_PERIOD_DELTA
    } setting = INI_NONE;
    if (equals_ci(key, "BatchLoadCharacterGfx"))
        setting = INI_BATCH_LOAD;
    else if (equals_ci(key, "CreateLogFile"))
        setting = INI_CREATE_LOG;
    else if (equals_ci(key, "TreeAnimationBasicSwing"))
        setting = INI_SWING;
    else if (equals_ci(key, "TreeAnimationMaxRndDelta"))
        setting = INI_SWING_DELTA;
    else if (equals_ci(key, "TreeAnimationPeriodMs"))
        setting = INI_PERIOD;
    else if (equals_ci(key, "TreeAnimationMaxRndPeriodDeltaMS"))
        setting = INI_PERIOD_DELTA;
    if (setting == INI_NONE)
        return true;

    struct span value = {eq + 1, line.len - (size_t)(eq - line.ptr) - 1};
    int32_t n;
    if (!signed_field(value, &n))
        return false;
    switch (setting) {
    case INI_NONE:
        break;
    case INI_BATCH_LOAD:
        gfx->batch_load_character_gfx = n;
        break;
    case INI_CREATE_LOG:
        gfx->create_log_file = n;
        break;
    case INI_SWING:
        gfx->tree_anim_basic_swing = n;
        break;
    case INI_SWING_DELTA:
        gfx->tree_anim_max_rnd_delta = n;
        break;
    case INI_PERIOD:
        gfx->tree_anim_period_ms = n;
        break;
    case INI_PERIOD_DELTA:
        gfx->tree_anim_max_rnd_period_delta_ms = n;
        break;
    }
    return true;
}

enum inq_fmt_err inq_gfx_ini_parse(const uint8_t *buf, size_t len, struct inq_gfx_ini *out)
{
    if (!out)
        return INQ_FMT_ERR_INVALID_ARG;
    inq_gfx_ini_defaults(out);
    if (!buf)
        return INQ_FMT_ERR_INVALID_ARG;
    if (len > INQ_XML2_MAX_BYTES)
        return INQ_FMT_ERR_OVERFLOW;

    struct inq_gfx_ini parsed = *out;
    bool in_graphics = true;
    for (size_t pos = 0; pos < len;) {
        size_t start = pos;
        while (pos < len && buf[pos] != '\n' && buf[pos] != '\r')
            ++pos;
        struct span line = {(const char *)buf + start, pos - start};
        if (!ini_line(line, &parsed, &in_graphics))
            return INQ_FMT_ERR_BAD_DATA;
        if (pos < len) {
            if (buf[pos] == '\r' && pos + 1 < len && buf[pos + 1] == '\n')
                pos += 2;
            else
                ++pos;
        }
    }
    *out = parsed;
    return INQ_FMT_OK;
}

static int64_t variation(struct inq_rng *rng, int32_t bound)
{
    if (bound <= 0)
        return 0;
    uint64_t span = (uint64_t)(uint32_t)bound * 2u + 1u;
    uint64_t threshold = (UINT64_MAX - span + 1u) % span;
    uint64_t draw;
    do {
        draw = inq_rng_next_u64(rng);
    } while (draw < threshold);
    return (int64_t)(draw % span) - (int64_t)bound;
}

int32_t inq_tree_sway_offset_px(const struct inq_gfx_ini *gfx, uint64_t instance_seed,
                               uint64_t time_ms)
{
    struct inq_gfx_ini defaults;
    if (!gfx) {
        inq_gfx_ini_defaults(&defaults);
        gfx = &defaults;
    }
    int32_t swing = gfx->tree_anim_basic_swing;
    int32_t swing_delta = gfx->tree_anim_max_rnd_delta > 0 ? gfx->tree_anim_max_rnd_delta : 0;
    int32_t period_ms = gfx->tree_anim_period_ms;
    int32_t period_delta = gfx->tree_anim_max_rnd_period_delta_ms > 0
                         ? gfx->tree_anim_max_rnd_period_delta_ms : 0;

    struct inq_rng rng;
    inq_rng_seed_stream(&rng, instance_seed, INQ_RNG_WORLD);
    const uint32_t phase_steps = 65536u;
    double phase = (2.0 * M_PI) * inq_rng_range_u32(&rng, phase_steps) / phase_steps;
    int64_t period = (int64_t)period_ms + variation(&rng, period_delta);
    if (period < 1)
        period = 1;
    int64_t amplitude = (int64_t)swing + variation(&rng, swing_delta);
    if (amplitude < 0)
        amplitude = 0;
    double elapsed = (double)(time_ms % (uint64_t)period) / (double)period;
    return (int32_t)lround(((double)amplitude / 1000.0) * sin(phase + 2.0 * M_PI * elapsed));
}

void inq_d3dparams_ini_defaults(struct inq_d3dparams_ini *out)
{
    if (out)
        *out = (struct inq_d3dparams_ini){
            .start_windowed = 1,
            .initial_screen_width = 800u,
            .initial_screen_height = 600u,
            .max_refresh_rate = 100u,
            .allow_non_pow2_textures = 1,
            .want_motion_blur = 1,
            .vertex_buffer_flush_num_vertices = 32u,
            .max_point_primitive_count = 32u,
            .max_line_primitive_count = 16u,
            .max_triangle_primitive_count = 8u,
            .fullscreen_presentation_interval = UINT32_C(0x80000000)
        };
}

static bool d3d_u32_field(struct span s, uint32_t *out)
{
    s = trim(s);
    if (!s.len || s.ptr[0] == '+' || s.ptr[0] == '-')
        return false;
    if (s.len < 2 || s.ptr[0] != '0' || (s.ptr[1] != 'x' && s.ptr[1] != 'X'))
        return unsigned_field(s, out);
    if (s.len == 2)
        return false;

    uint32_t value = 0;
    for (size_t i = 2; i < s.len; ++i) {
        char c = s.ptr[i];
        uint32_t digit;
        if (c >= '0' && c <= '9')
            digit = (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f')
            digit = (uint32_t)(c - 'a') + 10u;
        else if (c >= 'A' && c <= 'F')
            digit = (uint32_t)(c - 'A') + 10u;
        else
            return false;
        if (value > (UINT32_MAX - digit) / 16u)
            return false;
        value = value * 16u + digit;
    }
    *out = value;
    return true;
}

static bool d3d_ini_line(struct span line, struct inq_d3dparams_ini *parsed, bool *in_section)
{
    for (size_t i = 0; i < line.len; ++i) {
        char c = line.ptr[i];
        if (c == '#' || c == ';' || (c == '/' && i + 1 < line.len && line.ptr[i + 1] == '/')) {
            line.len = i;
            break;
        }
    }
    line = trim(line);
    if (!line.len)
        return true;
    if (line.ptr[0] == '[') {
        if (line.len <= 2 || line.ptr[line.len - 1] != ']')
            return false;
        struct span section = trim((struct span){line.ptr + 1, line.len - 2});
        if (!section.len)
            return false;
        *in_section = equals_ci(section, "D3D") || equals_ci(section, "D3DParams") ||
                      equals_ci(section, "Display") || equals_ci(section, "Graphics");
        return true;
    }
    if (!*in_section)
        return true;

    const char *eq = memchr(line.ptr, '=', line.len);
    if (!eq)
        return false;
    size_t key_len = (size_t)(eq - line.ptr);
    struct span key = trim((struct span){line.ptr, key_len});
    if (!key.len)
        return false;
    struct span value = {eq + 1, line.len - key_len - 1};

    const struct {
        const char *name;
        int *field;
    } signed_keys[] = {
        {"StartWindowed", &parsed->start_windowed},
        {"AllowNonPow2Textures", &parsed->allow_non_pow2_textures},
        {"WantMotionBlur", &parsed->want_motion_blur}
    };
    for (size_t i = 0; i < sizeof signed_keys / sizeof signed_keys[0]; ++i) {
        if (equals_ci(key, signed_keys[i].name)) {
            int32_t n;
            if (!signed_field(value, &n))
                return false;
            *signed_keys[i].field = n;
            return true;
        }
    }

    const struct {
        const char *name;
        uint32_t *field;
    } unsigned_keys[] = {
        {"InitialScreenWidth", &parsed->initial_screen_width},
        {"InitialScreenHeight", &parsed->initial_screen_height},
        {"MaxRefreshRate", &parsed->max_refresh_rate},
        {"VertexBufferFlushNumVertices", &parsed->vertex_buffer_flush_num_vertices},
        {"MaxPointPrimitiveCount", &parsed->max_point_primitive_count},
        {"MaxLinePrimitiveCount", &parsed->max_line_primitive_count},
        {"MaxTrianglePrimitiveCount", &parsed->max_triangle_primitive_count},
        {"FullScreenPresentationInterval", &parsed->fullscreen_presentation_interval}
    };
    for (size_t i = 0; i < sizeof unsigned_keys / sizeof unsigned_keys[0]; ++i) {
        if (equals_ci(key, unsigned_keys[i].name))
            return d3d_u32_field(value, unsigned_keys[i].field);
    }
    return true;
}

enum inq_fmt_err inq_d3dparams_ini_parse(const uint8_t *buf, size_t len,
                                        struct inq_d3dparams_ini *out)
{
    if (!out)
        return INQ_FMT_ERR_INVALID_ARG;
    inq_d3dparams_ini_defaults(out);
    if (!buf)
        return INQ_FMT_ERR_INVALID_ARG;
    if (len > INQ_XML2_MAX_BYTES)
        return INQ_FMT_ERR_OVERFLOW;
    if (len >= 3 && buf[0] == 0xef && buf[1] == 0xbb && buf[2] == 0xbf) {
        buf += 3;
        len -= 3;
    }

    char *clean = malloc(len + 1u);
    if (!clean)
        return INQ_FMT_ERR_OOM;

    bool in_block = false;
    bool in_line = false;
    for (size_t i = 0; i < len; ++i) {
        uint8_t c = buf[i];
        if (c == 0)
            goto bad_data;
        if (in_block) {
            if (i + 1 < len && c == '*' && buf[i + 1] == '/') {
                clean[i] = ' ';
                clean[++i] = ' ';
                in_block = false;
            } else {
                clean[i] = (c == '\r' || c == '\n') ? (char)c : ' ';
            }
        } else if (in_line) {
            if (c == '\r' || c == '\n') {
                in_line = false;
                clean[i] = (char)c;
            } else {
                clean[i] = ' ';
            }
        } else if (i + 1 < len && c == '/' && buf[i + 1] == '*') {
            clean[i] = ' ';
            clean[++i] = ' ';
            in_block = true;
        } else if (c == '#' || c == ';' ||
                   (i + 1 < len && c == '/' && buf[i + 1] == '/')) {
            clean[i] = ' ';
            if (c == '/')
                clean[++i] = ' ';
            in_line = true;
        } else {
            clean[i] = (char)c;
        }
    }
    if (in_block)
        goto bad_data;
    clean[len] = '\0';

    struct inq_d3dparams_ini parsed = *out;
    bool in_section = true;
    for (size_t pos = 0; pos < len;) {
        size_t start = pos;
        while (pos < len && clean[pos] != '\n' && clean[pos] != '\r')
            ++pos;
        struct span line = {clean + start, pos - start};
        if (!d3d_ini_line(line, &parsed, &in_section))
            goto bad_data;
        if (pos < len) {
            if (clean[pos] == '\r' && pos + 1 < len && clean[pos + 1] == '\n')
                pos += 2;
            else
                ++pos;
        }
    }

    free(clean);
    *out = parsed;
    return INQ_FMT_OK;

bad_data:
    free(clean);
    return INQ_FMT_ERR_BAD_DATA;
}

bool inq_d3dparams_wants_vsync(const struct inq_d3dparams_ini *d3d)
{
    return d3d != NULL && d3d->fullscreen_presentation_interval != 0u &&
           d3d->fullscreen_presentation_interval != UINT32_C(0x80000000);
}

void inq_settings_apply_d3dparams(struct inq_settings *cfg,
                                 const struct inq_d3dparams_ini *d3d,
                                 bool apply_display)
{
    if (!cfg || !d3d || !apply_display)
        return;

    cfg->fullscreen = (d3d->start_windowed == 0);
    if (d3d->initial_screen_width > 0u || d3d->initial_screen_height > 0u) {
        uint32_t w = d3d->initial_screen_width > 0u ? d3d->initial_screen_width : cfg->width;
        uint32_t h = d3d->initial_screen_height > 0u ? d3d->initial_screen_height : cfg->height;
        if (w < 800u)
            w = 800u;
        else if (w > 7680u)
            w = 7680u;
        if (h < 600u)
            h = 600u;
        else if (h > 4320u)
            h = 4320u;
        cfg->width = w;
        cfg->height = h;
    }
}
