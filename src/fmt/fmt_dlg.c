/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "fmt/fmt_dlg.h"
#include "fmt/fmt_textxml.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

enum tag {
    TAG_UNKNOWN = 0, TAG_VARS, TAG_VAR, TAG_NAME, TAG_VALUE, TAG_DEF, TAG_INC,
    TAG_P, TAG_N, TAG_TEXT, TAG_ACTION, TAG_FRIENDATTACK, TAG_PKILLED,
    TAG_KILLED, TAG_STRINGS, TAG_STRING, TAG_QUEST, TAG_NOTE,
    TAG_ID, TAG_ALIGN, TAG_SIZE, TAG_TITLE, TAG_DESC
};

struct slice {
    const char *str;
    size_t len;
};

struct frame {
    enum tag tag;
    struct slice name;
    uint32_t node, speaker;
    size_t item;
    bool record;
    bool skip;
    bool capture;
    char **event_action;
    char *text;
    size_t len, capacity;
};

struct parser {
    struct inq_dlg *dlg;
    struct inq_dlt *dlt;
    struct inq_quest_db *quests;
    struct inq_note_db *notes;
    enum inq_fmt_err err;
    size_t capacity, var_capacity;
    size_t depth;
    bool saw_record;
    enum tag shifted_root_close;
    struct frame frames[INQ_DLG_MAX_DEPTH];
};

static bool ascii_space(char ch)
{
    return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' ||
           ch == '\f' || ch == '\v';
}

static int ascii_lower(unsigned char ch)
{
    if (ch >= 'A' && ch <= 'Z') {
        int lower = tolower(ch);
        return lower >= 'a' && lower <= 'z' ? lower : ch + ('a' - 'A');
    }
    return ch;
}

static bool equal(struct slice a, struct slice b)
{
    if (a.len != b.len) {
        return false;
    }
    for (size_t i = 0; i < a.len; ++i) {
        if (ascii_lower((unsigned char)a.str[i]) != ascii_lower((unsigned char)b.str[i])) {
            return false;
        }
    }
    return true;
}

static bool matches(struct slice a, const char *b)
{
    return equal(a, (struct slice){b, strlen(b)});
}

static enum tag tag_kind(struct slice name)
{
    static const char *const names[] = {
        [TAG_VARS] = "vars", [TAG_VAR] = "var", [TAG_NAME] = "name",
        [TAG_VALUE] = "value", [TAG_DEF] = "def", [TAG_INC] = "inc",
        [TAG_P] = "p", [TAG_N] = "n", [TAG_TEXT] = "text",
        [TAG_ACTION] = "action", [TAG_FRIENDATTACK] = "friendattack",
        [TAG_PKILLED] = "pkilled", [TAG_KILLED] = "killed",
        [TAG_STRINGS] = "strings", [TAG_STRING] = "string",
        [TAG_QUEST] = "quest", [TAG_NOTE] = "note", [TAG_ID] = "id",
        [TAG_ALIGN] = "align", [TAG_SIZE] = "size", [TAG_TITLE] = "title",
        [TAG_DESC] = "desc"
    };
    for (size_t i = 1u; i < sizeof names / sizeof names[0]; ++i) {
        if (matches(name, names[i])) {
            return (enum tag)i;
        }
    }
    return TAG_UNKNOWN;
}

static struct slice extract_attr(const struct inq_xml_tok *tok, const char *key)
{
    if (tok->attrs_len == 0u) {
        return (struct slice){0};
    }

    /* The tokenizer has already validated each attribute's delimiters. */
    const char *p = tok->attrs;
    const char *end = p + tok->attrs_len;
    while (p < end) {
        while (p < end && ascii_space(*p)) {
            ++p;
        }
        if (p == end) {
            break;
        }
        const char *name = p;
        while (*p != '=' && !ascii_space(*p)) {
            ++p;
        }
        struct slice attr = {name, (size_t)(p - name)};
        while (ascii_space(*p)) {
            ++p;
        }
        ++p;
        while (ascii_space(*p)) {
            ++p;
        }
        char quote = *p++;
        const char *value = p;
        while (*p != quote) {
            ++p;
        }
        if (matches(attr, key)) {
            return (struct slice){value, (size_t)(p - value)};
        }
        ++p;
    }
    return (struct slice){0};
}

static bool copy_field(struct parser *p, char *dest, size_t capacity, struct slice value)
{
    if (capacity == 0u || value.len >= capacity) {
        p->err = INQ_FMT_ERR_OVERFLOW;
        return false;
    }
    if (value.len != 0u) {
        memcpy(dest, value.str, value.len);
    }
    dest[value.len] = '\0';
    return true;
}

static void *reserve(struct parser *p, void *data, size_t *capacity,
                     size_t needed, size_t item_size)
{
    if (needed <= *capacity) {
        return data;
    }
    size_t limit = SIZE_MAX / item_size;
    if (needed > limit) {
        p->err = INQ_FMT_ERR_OVERFLOW;
        return NULL;
    }
    size_t next = *capacity <= limit / 2u ? *capacity * 2u : limit;
    if (next < needed) {
        next = needed;
    }
    void *grown = realloc(data, next * item_size);
    if (!grown) {
        p->err = INQ_FMT_ERR_OOM;
        return NULL;
    }
    *capacity = next;
    return grown;
}

static void *reserve_item(struct parser *p, void *data, size_t *capacity,
                          size_t count, size_t item_size)
{
    if (count == SIZE_MAX) {
        p->err = INQ_FMT_ERR_OVERFLOW;
        return NULL;
    }
    size_t needed = count == 0u ? 8u : count + 1u;
    return reserve(p, data, capacity, needed, item_size);
}

static uint32_t add_node(struct parser *p, enum inq_dlg_node_kind kind, uint32_t parent)
{
    struct inq_dlg *dlg = p->dlg;
    if (dlg->node_count == INQ_DLG_MAX_NODES) {
        p->err = INQ_FMT_ERR_OVERFLOW;
        return INQ_DLG_NONE;
    }
    struct inq_dlg_node *nodes = reserve_item(p, dlg->nodes, &p->capacity,
                                              dlg->node_count, sizeof *nodes);
    if (!nodes) {
        return INQ_DLG_NONE;
    }
    dlg->nodes = nodes;
    uint32_t index = (uint32_t)dlg->node_count++;
    nodes[index] = (struct inq_dlg_node){
        .kind = kind, .parent = parent, .first_child = INQ_DLG_NONE,
        .last_child = INQ_DLG_NONE, .next_sibling = INQ_DLG_NONE
    };
    if (parent != INQ_DLG_NONE) {
        struct inq_dlg_node *owner = &nodes[parent];
        if (owner->last_child == INQ_DLG_NONE) {
            owner->first_child = index;
        } else {
            nodes[owner->last_child].next_sibling = index;
        }
        owner->last_child = index;
    }
    return index;
}

static void open_dialogue(struct parser *p, struct frame *f, const struct frame *parent,
                          const struct inq_xml_tok *tok)
{
    struct inq_dlg *dlg = p->dlg;
    enum inq_dlg_node_kind kind;
    switch (f->tag) {
    case TAG_DEF: kind = INQ_DLG_DEF; break;
    case TAG_INC: kind = INQ_DLG_INC; break;
    case TAG_P: kind = INQ_DLG_PLAYER; break;
    case TAG_N: kind = INQ_DLG_NPC; break;
    case TAG_VAR:
        if (parent && parent->tag == TAG_VARS) {
            struct inq_dlg_var *vars = reserve_item(p, dlg->vars, &p->var_capacity,
                                                    dlg->var_count, sizeof *vars);
            if (vars) {
                dlg->vars = vars;
                f->item = dlg->var_count++;
                vars[f->item] = (struct inq_dlg_var){0};
                f->record = true;
            }
        }
        return;
    case TAG_NAME:
    case TAG_VALUE:
        if (parent && parent->tag == TAG_VAR && parent->record) {
            f->item = parent->item;
            f->capture = true;
        }
        return;
    case TAG_TEXT:
    case TAG_ACTION:
        if (f->tag == TAG_ACTION && parent && parent->event_action) {
            f->event_action = parent->event_action;
            f->capture = true;
            return;
        }
        if (f->speaker != INQ_DLG_NONE) {
            if (f->tag == TAG_TEXT) {
                struct inq_dlg_node *speaker = &dlg->nodes[f->speaker];
                if (!copy_field(p, speaker->text_id, sizeof speaker->text_id,
                                extract_attr(tok, "id"))) {
                    return;
                }
            } else {
                f->capture = true;
            }
        }
        return;
    case TAG_KILLED: f->event_action = &dlg->killed; return;
    case TAG_PKILLED: f->event_action = &dlg->pkilled; return;
    case TAG_FRIENDATTACK: f->event_action = &dlg->friendattack; return;
    default:
        return;
    }

    f->node = add_node(p, kind, kind == INQ_DLG_DEF ? 0u : f->node);
    if (f->node == INQ_DLG_NONE) {
        return;
    }
    struct inq_dlg_node *node = &dlg->nodes[f->node];
    if (kind == INQ_DLG_DEF || kind == INQ_DLG_INC) {
        if (!copy_field(p, node->name, sizeof node->name, extract_attr(tok, "name"))) {
            return;
        }
    } else {
        f->speaker = f->node;
        struct slice cond = extract_attr(tok, "cond");
        if (cond.str) {
            node->cond = malloc(cond.len + 1u);
            if (!node->cond) {
                p->err = INQ_FMT_ERR_OOM;
                return;
            }
            if (!copy_field(p, node->cond, cond.len + 1u, cond)) {
                return;
            }
        }
    }
}

static void open_dlt(struct parser *p, struct frame *f, const struct frame *parent,
                     const struct inq_xml_tok *tok)
{
    if (f->tag != TAG_STRING || !parent || parent->tag != TAG_STRINGS) {
        return;
    }
    struct slice id = extract_attr(tok, "id");
    if (id.len == 0u) {
        p->err = INQ_FMT_ERR_BAD_DATA;
        return;
    }
    struct inq_dlt *dlt = p->dlt;
    struct inq_dlt_entry *entries = reserve_item(p, dlt->entries, &p->capacity,
                                                dlt->entry_count, sizeof *entries);
    if (entries) {
        dlt->entries = entries;
        f->item = dlt->entry_count++;
        entries[f->item] = (struct inq_dlt_entry){0};
        f->capture = copy_field(p, entries[f->item].id, sizeof entries[f->item].id, id);
    }
}

static void open_quest(struct parser *p, struct frame *f, const struct frame *parent)
{
    struct inq_quest_db *db = p->quests;
    if (f->tag == TAG_QUEST) {
        struct inq_quest_def *items = reserve_item(p, db->items, &p->capacity,
                                                  db->count, sizeof *items);
        if (items) {
            db->items = items;
            f->item = db->count++;
            items[f->item] = (struct inq_quest_def){0};
            f->record = true;
        }
    } else if (parent && parent->tag == TAG_QUEST && parent->record &&
               (f->tag == TAG_ID || f->tag == TAG_ALIGN || f->tag == TAG_SIZE ||
                f->tag == TAG_TITLE || f->tag == TAG_DESC)) {
        f->item = parent->item;
        f->capture = true;
    }
}

static void open_note(struct parser *p, struct frame *f, const struct frame *parent)
{
    struct inq_note_db *db = p->notes;
    if (f->tag == TAG_NOTE) {
        struct inq_note_def *items = reserve_item(p, db->items, &p->capacity,
                                                 db->count, sizeof *items);
        if (items) {
            db->items = items;
            f->item = db->count++;
            items[f->item] = (struct inq_note_def){0};
            f->record = true;
        }
    } else if (parent && parent->tag == TAG_NOTE && parent->record &&
               (f->tag == TAG_ID || f->tag == TAG_TEXT)) {
        f->item = parent->item;
        f->capture = true;
    }
}

static void append_text(struct parser *p, struct frame *f, const char *text, size_t len)
{
    if (len >= SIZE_MAX - f->len) {
        p->err = INQ_FMT_ERR_OVERFLOW;
        return;
    }
    char *grown = reserve(p, f->text, &f->capacity, f->len + len + 1u, sizeof *grown);
    if (grown) {
        f->text = grown;
        memcpy(grown + f->len, text, len);
        f->len += len;
        grown[f->len] = '\0';
    }
}

static void replace_text(struct parser *p, struct frame *f, char **dest)
{
    if (!f->text) {
        f->text = malloc(1u);
        if (!f->text) {
            p->err = INQ_FMT_ERR_OOM;
            return;
        }
        f->text[0] = '\0';
    }
    free(*dest);
    *dest = f->text;
    f->text = NULL;
}

static void finish_dialogue(struct parser *p, struct frame *f, struct slice value)
{
    if (f->tag == TAG_ACTION) {
        if (f->len >= 2u && f->text[0] == '"' && f->text[f->len - 1u] == '"') {
            f->len -= 2u;
            memmove(f->text, f->text + 1u, f->len);
            while (f->len > 0u && ascii_space(f->text[f->len - 1u]))
                --f->len;
            f->text[f->len] = '\0';
        }
        replace_text(p, f, f->event_action ? f->event_action :
                     &p->dlg->nodes[f->speaker].action);
    } else if (f->tag == TAG_NAME) {
        struct inq_dlg_var *var = &p->dlg->vars[f->item];
        if (!copy_field(p, var->name, sizeof var->name, value)) {
            return;
        }
    } else {
        const char *number = value.str ? value.str : "";
        char *end;
        errno = 0;
        intmax_t init = strtoimax(number, &end, 10);
        if (end == number || *end != '\0' || errno == ERANGE ||
            init < INT32_MIN || init > INT32_MAX) {
            p->err = INQ_FMT_ERR_BAD_DATA;
        } else {
            p->dlg->vars[f->item].init_value = (int32_t)init;
        }
    }
}

static void finish_frame(struct parser *p, struct frame *f)
{
    if (p->err == INQ_FMT_OK && f->record) {
        if (p->quests && f->tag == TAG_QUEST && p->quests->items[f->item].id[0] == '\0') {
            p->err = INQ_FMT_ERR_BAD_DATA;
        }
        if (p->notes && f->tag == TAG_NOTE && p->notes->items[f->item].id[0] == '\0') {
            p->err = INQ_FMT_ERR_BAD_DATA;
        }
    }
    if (!f->capture || p->err != INQ_FMT_OK) {
        free(f->text);
        return;
    }
    if (f->text) {
        size_t start = 0u;
        while (start < f->len && ascii_space(f->text[start])) {
            ++start;
        }
        while (f->len > start && ascii_space(f->text[f->len - 1u])) {
            --f->len;
        }
        f->len -= start;
        memmove(f->text, f->text + start, f->len);
        f->text[f->len] = '\0';
    }
    struct slice value = {f->text, f->len};
    if (p->dlg) {
        finish_dialogue(p, f, value);
    } else if (p->dlt) {
        replace_text(p, f, &p->dlt->entries[f->item].text);
    } else if (p->quests) {
        struct inq_quest_def *item = &p->quests->items[f->item];
        switch (f->tag) {
        case TAG_ID:
            if (!copy_field(p, item->id, sizeof item->id, value)) {
                goto cleanup;
            }
            break;
        case TAG_ALIGN:
            if (!copy_field(p, item->align, sizeof item->align, value)) {
                goto cleanup;
            }
            break;
        case TAG_SIZE:
            if (!copy_field(p, item->size, sizeof item->size, value)) {
                goto cleanup;
            }
            break;
        case TAG_TITLE: replace_text(p, f, &item->title); break;
        case TAG_DESC: replace_text(p, f, &item->desc); break;
        default: break;
        }
    } else {
        struct inq_note_def *item = &p->notes->items[f->item];
        if (f->tag == TAG_ID) {
            if (!copy_field(p, item->id, sizeof item->id, value)) {
                goto cleanup;
            }
        } else {
            replace_text(p, f, &item->text);
        }
    }
cleanup:
    free(f->text);
}

static bool scan_token(const struct inq_xml_tok *tok, void *user)
{
    struct parser *p = user;
    const struct frame *parent = p->depth ? &p->frames[p->depth - 1u] : NULL;
    if (tok->kind == INQ_XML_TOK_TEXT) {
        for (size_t i = p->depth; i > 0u; --i) {
            struct frame *f = &p->frames[i - 1u];
            if (f->skip) {
                break;
            }
            if (f->capture) {
                append_text(p, f, tok->text, tok->text_len);
                break;
            }
        }
        return p->err == INQ_FMT_OK;
    }

    struct slice name = {tok->name, tok->name_len};
    enum tag tag = tag_kind(name);
    bool in_skip = (parent && parent->skip);
    if (tok->kind == INQ_XML_TOK_CLOSE) {
        if (!p->dlg) {
            if (p->depth > 0u) {
                const struct frame *f = &p->frames[p->depth - 1u];
                if (f->tag == tag && (tag != TAG_UNKNOWN || equal(f->name, name))) {
                    finish_frame(p, &p->frames[--p->depth]);
                    return p->err == INQ_FMT_OK;
                }
            }
            p->err = INQ_FMT_ERR_BAD_DATA;
            return false;
        }

        if (in_skip) {
            for (size_t i = p->depth; i > 0u; --i) {
                const struct frame *f = &p->frames[i - 1u];
                if (!f->skip) {
                    break;
                }
                if (f->tag == tag && (tag != TAG_UNKNOWN || equal(f->name, name))) {
                    while (p->depth >= i) {
                        finish_frame(p, &p->frames[--p->depth]);
                    }
                    break;
                }
            }
            return p->err == INQ_FMT_OK;
        }
        if (parent && parent->event_action && parent->tag != TAG_ACTION && tag != parent->tag)
            return p->err == INQ_FMT_OK;
        if (p->depth > 0u) {
            const struct frame *f = &p->frames[p->depth - 1u];
            if (f->tag == tag && (tag != TAG_UNKNOWN || equal(f->name, name))) {
                p->shifted_root_close = TAG_UNKNOWN;
                finish_frame(p, &p->frames[--p->depth]);
                return p->err == INQ_FMT_OK;
            }
            if ((tag == TAG_P || tag == TAG_N) && (f->tag == TAG_P || f->tag == TAG_N)) {
                enum tag closed = f->tag;
                finish_frame(p, &p->frames[--p->depth]);
                p->shifted_root_close = (p->depth == 0u) ? closed : TAG_UNKNOWN;
                return p->err == INQ_FMT_OK;
            }
            if ((f->tag == TAG_ACTION && matches(name, "actino")) ||
                (tag == TAG_DEF && p->depth == 1u && f->tag == TAG_N)) {
                p->shifted_root_close = TAG_UNKNOWN;
                finish_frame(p, &p->frames[--p->depth]);
                return p->err == INQ_FMT_OK;
            }
        } else if (p->shifted_root_close != TAG_UNKNOWN && tag == p->shifted_root_close) {
            p->shifted_root_close = TAG_UNKNOWN;
            return p->err == INQ_FMT_OK;
        }
        p->err = INQ_FMT_ERR_BAD_DATA;
        return false;
    }

    if (p->dlg && !in_skip &&
        (tok->kind == INQ_XML_TOK_OPEN || tok->kind == INQ_XML_TOK_SELF_CLOSE) &&
        p->shifted_root_close != TAG_UNKNOWN) {
        p->err = INQ_FMT_ERR_BAD_DATA;
        return false;
    }

    if (tok->kind == INQ_XML_TOK_OPEN && p->depth == INQ_DLG_MAX_DEPTH) {
        p->err = INQ_FMT_ERR_OVERFLOW;
        return false;
    }

    if ((tok->kind == INQ_XML_TOK_OPEN || tok->kind == INQ_XML_TOK_SELF_CLOSE) &&
        p->dlg &&
        (tag == TAG_VARS || tag == TAG_VAR || tag == TAG_DEF || tag == TAG_P ||
         tag == TAG_N || tag == TAG_INC || tag == TAG_FRIENDATTACK ||
         tag == TAG_PKILLED || tag == TAG_KILLED)) {
        p->saw_record = true;
    }

    struct frame f = {
        .tag = tag, .name = name, .node = parent ? parent->node : 0u,
        .speaker = parent ? parent->speaker : INQ_DLG_NONE,
        .skip = in_skip
    };
    if (p->dlg && parent && parent->event_action && tag != TAG_ACTION) {
        f.skip = true;
    }
    if (!f.skip) {
        if (p->dlg) {
            open_dialogue(p, &f, parent, tok);
        } else if (p->dlt) {
            open_dlt(p, &f, parent, tok);
        } else if (p->quests) {
            open_quest(p, &f, parent);
        } else {
            open_note(p, &f, parent);
        }
    }
    if (tok->kind == INQ_XML_TOK_SELF_CLOSE) {
        finish_frame(p, &f);
    } else {
        p->frames[p->depth++] = f;
    }
    return p->err == INQ_FMT_OK;
}

static enum inq_fmt_err parse(const uint8_t *buf, size_t len, struct parser *p,
                              bool use_lang, enum inq_lang lang)
{
    if (!buf || len == 0u) {
        return INQ_FMT_ERR_BAD_DATA;
    }
    char *utf8;
    size_t utf8_len;
    enum inq_fmt_err err = use_lang
        ? inq_textxml_to_utf8_lang(buf, len, lang, &utf8, &utf8_len)
        : inq_textxml_to_utf8(buf, len, &utf8, &utf8_len);
    if (err != INQ_FMT_OK) {
        return err;
    }
    if (!p->dlg || add_node(p, INQ_DLG_ROOT, INQ_DLG_NONE) != INQ_DLG_NONE) {
        err = inq_textxml_scan(utf8, utf8_len, scan_token, p);
    }
    bool unclosed = p->depth != 0u;
    for (size_t i = 0u; i < p->depth; ++i) {
        free(p->frames[i].text);
    }
    free(utf8);
    if (p->err == INQ_FMT_OK && err == INQ_FMT_OK && unclosed) {
        return INQ_FMT_ERR_TRUNCATED;
    }
    if (p->err == INQ_FMT_OK && err == INQ_FMT_OK && p->shifted_root_close != TAG_UNKNOWN) {
        return INQ_FMT_ERR_BAD_DATA;
    }
    bool has_records = p->dlg ? p->saw_record :
                       p->dlt ? p->dlt->entry_count > 0u :
                       p->quests ? p->quests->count > 0u :
                       p->notes ? p->notes->count > 0u : false;
    if (p->err == INQ_FMT_OK && err == INQ_FMT_OK && !unclosed && !has_records) {
        return INQ_FMT_ERR_BAD_DATA;
    }
    return p->err != INQ_FMT_OK ? p->err : err;
}

static enum inq_fmt_err dlg_parse_impl(const uint8_t *buf, size_t len, struct inq_dlg *out,
                                       bool use_lang, enum inq_lang lang)
{
    if (!out) {
        return INQ_FMT_ERR_BAD_DATA;
    }
    *out = (struct inq_dlg){0};
    struct parser p = {.dlg = out};
    enum inq_fmt_err err = parse(buf, len, &p, use_lang, lang);
    if (err != INQ_FMT_OK) {
        inq_dlg_free(out);
    }
    return err;
}

enum inq_fmt_err inq_dlg_parse(const uint8_t *buf, size_t len, struct inq_dlg *out)
{
    return dlg_parse_impl(buf, len, out, false, INQ_LANG_EN);
}

enum inq_fmt_err inq_dlg_parse_lang(const uint8_t *buf, size_t len, enum inq_lang lang, struct inq_dlg *out)
{
    return dlg_parse_impl(buf, len, out, true, lang);
}

void inq_dlg_free(struct inq_dlg *dlg)
{
    if (!dlg) {
        return;
    }
    for (size_t i = 0u; i < dlg->node_count; ++i) {
        free(dlg->nodes[i].cond);
        free(dlg->nodes[i].action);
    }
    free(dlg->nodes);
    free(dlg->vars);
    free(dlg->killed);
    free(dlg->pkilled);
    free(dlg->friendattack);
    *dlg = (struct inq_dlg){0};
}

int32_t inq_dlg_find_def(const struct inq_dlg *dlg, const char *name)
{
    if (dlg && name) {
        struct slice key = {name, strlen(name)};
        for (size_t i = 0u; i < dlg->node_count; ++i) {
            if (dlg->nodes[i].kind == INQ_DLG_DEF && matches(key, dlg->nodes[i].name)) {
                return (int32_t)i;
            }
        }
    }
    return -1;
}

static enum inq_fmt_err dlt_parse_impl(const uint8_t *buf, size_t len, struct inq_dlt *out,
                                       bool use_lang, enum inq_lang lang)
{
    if (!out) {
        return INQ_FMT_ERR_BAD_DATA;
    }
    *out = (struct inq_dlt){0};
    struct parser p = {.dlt = out};
    enum inq_fmt_err err = parse(buf, len, &p, use_lang, lang);
    if (err != INQ_FMT_OK) {
        inq_dlt_free(out);
    }
    return err;
}

enum inq_fmt_err inq_dlt_parse(const uint8_t *buf, size_t len, struct inq_dlt *out)
{
    return dlt_parse_impl(buf, len, out, false, INQ_LANG_EN);
}

enum inq_fmt_err inq_dlt_parse_lang(const uint8_t *buf, size_t len, enum inq_lang lang, struct inq_dlt *out)
{
    return dlt_parse_impl(buf, len, out, true, lang);
}

const char *inq_dlt_lookup(const struct inq_dlt *dlt, const char *id)
{
    if (dlt && id) {
        struct slice key = {id, strlen(id)};
        for (size_t i = 0u; i < dlt->entry_count; ++i) {
            if (matches(key, dlt->entries[i].id)) {
                return dlt->entries[i].text;
            }
        }
    }
    return NULL;
}

void inq_dlt_free(struct inq_dlt *dlt)
{
    if (!dlt) {
        return;
    }
    for (size_t i = 0u; i < dlt->entry_count; ++i) {
        free(dlt->entries[i].text);
    }
    free(dlt->entries);
    *dlt = (struct inq_dlt){0};
}

static enum inq_fmt_err quests_parse_impl(const uint8_t *buf, size_t len, struct inq_quest_db *out,
                                          bool use_lang, enum inq_lang lang)
{
    if (!out) {
        return INQ_FMT_ERR_BAD_DATA;
    }
    *out = (struct inq_quest_db){0};
    struct parser p = {.quests = out};
    enum inq_fmt_err err = parse(buf, len, &p, use_lang, lang);
    if (err != INQ_FMT_OK) {
        inq_quests_free(out);
    }
    return err;
}

enum inq_fmt_err inq_quests_parse(const uint8_t *buf, size_t len, struct inq_quest_db *out)
{
    return quests_parse_impl(buf, len, out, false, INQ_LANG_EN);
}

enum inq_fmt_err inq_quests_parse_lang(const uint8_t *buf, size_t len, enum inq_lang lang, struct inq_quest_db *out)
{
    return quests_parse_impl(buf, len, out, true, lang);
}

const struct inq_quest_def *inq_quests_find(const struct inq_quest_db *db, const char *id)
{
    if (db && id) {
        struct slice key = {id, strlen(id)};
        for (size_t i = 0u; i < db->count; ++i) {
            if (matches(key, db->items[i].id)) {
                return &db->items[i];
            }
        }
    }
    return NULL;
}

void inq_quests_free(struct inq_quest_db *db)
{
    if (!db) {
        return;
    }
    for (size_t i = 0u; i < db->count; ++i) {
        free(db->items[i].title);
        free(db->items[i].desc);
    }
    free(db->items);
    *db = (struct inq_quest_db){0};
}

static enum inq_fmt_err notes_parse_impl(const uint8_t *buf, size_t len, struct inq_note_db *out,
                                         bool use_lang, enum inq_lang lang)
{
    if (!out) {
        return INQ_FMT_ERR_BAD_DATA;
    }
    *out = (struct inq_note_db){0};
    struct parser p = {.notes = out};
    enum inq_fmt_err err = parse(buf, len, &p, use_lang, lang);
    if (err != INQ_FMT_OK) {
        inq_notes_free(out);
    }
    return err;
}

enum inq_fmt_err inq_notes_parse(const uint8_t *buf, size_t len, struct inq_note_db *out)
{
    return notes_parse_impl(buf, len, out, false, INQ_LANG_EN);
}

enum inq_fmt_err inq_notes_parse_lang(const uint8_t *buf, size_t len, enum inq_lang lang, struct inq_note_db *out)
{
    return notes_parse_impl(buf, len, out, true, lang);
}

const struct inq_note_def *inq_notes_find(const struct inq_note_db *db, const char *id)
{
    if (db && id) {
        struct slice key = {id, strlen(id)};
        for (size_t i = 0u; i < db->count; ++i) {
            if (matches(key, db->items[i].id)) {
                return &db->items[i];
            }
        }
    }
    return NULL;
}

void inq_notes_free(struct inq_note_db *db)
{
    if (!db) {
        return;
    }
    for (size_t i = 0u; i < db->count; ++i) {
        free(db->items[i].text);
    }
    free(db->items);
    *db = (struct inq_note_db){0};
}
