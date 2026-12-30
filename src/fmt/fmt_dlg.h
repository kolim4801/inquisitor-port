/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef INQ_FMT_DLG_H
#define INQ_FMT_DLG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "core/core.h"
#include "fmt/fmt_img.h"

#define INQ_DLG_MAX_NODES 16384u
#define INQ_DLG_MAX_DEPTH 256u
#define INQ_DLG_NONE UINT32_MAX

struct inq_dlg_var {
    char name[48];
    int32_t init_value;
};

enum inq_dlg_node_kind {
    INQ_DLG_ROOT = 0,
    INQ_DLG_PLAYER,
    INQ_DLG_NPC,
    INQ_DLG_INC,
    INQ_DLG_DEF
};

struct inq_dlg_node {
    enum inq_dlg_node_kind kind;
    uint32_t parent, first_child, last_child, next_sibling;
    char *cond;
    char *action;
    char text_id[16];
    char name[48];
};

struct inq_dlg {
    struct inq_dlg_var *vars;
    size_t var_count;
    struct inq_dlg_node *nodes;
    size_t node_count;
    char *killed, *pkilled, *friendattack;
};

enum inq_fmt_err inq_dlg_parse(const uint8_t *buf, size_t len, struct inq_dlg *out);
enum inq_fmt_err inq_dlg_parse_lang(const uint8_t *buf, size_t len, enum inq_lang lang, struct inq_dlg *out);
void inq_dlg_free(struct inq_dlg *dlg);
int32_t inq_dlg_find_def(const struct inq_dlg *dlg, const char *name);

struct inq_dlt_entry {
    char id[16];
    char *text;
};

struct inq_dlt {
    struct inq_dlt_entry *entries;
    size_t entry_count;
};

enum inq_fmt_err inq_dlt_parse(const uint8_t *buf, size_t len, struct inq_dlt *out);
enum inq_fmt_err inq_dlt_parse_lang(const uint8_t *buf, size_t len, enum inq_lang lang, struct inq_dlt *out);
const char *inq_dlt_lookup(const struct inq_dlt *dlt, const char *id);
void inq_dlt_free(struct inq_dlt *dlt);

struct inq_quest_def {
    char id[64];
    char align[24];
    char size[24];
    char *title;
    char *desc;
};

struct inq_quest_db {
    struct inq_quest_def *items;
    size_t count;
};

enum inq_fmt_err inq_quests_parse(const uint8_t *buf, size_t len, struct inq_quest_db *out);
enum inq_fmt_err inq_quests_parse_lang(const uint8_t *buf, size_t len, enum inq_lang lang, struct inq_quest_db *out);
const struct inq_quest_def *inq_quests_find(const struct inq_quest_db *db, const char *id);
void inq_quests_free(struct inq_quest_db *db);

struct inq_note_def {
    char id[64];
    char *text;
};

struct inq_note_db {
    struct inq_note_def *items;
    size_t count;
};

enum inq_fmt_err inq_notes_parse(const uint8_t *buf, size_t len, struct inq_note_db *out);
enum inq_fmt_err inq_notes_parse_lang(const uint8_t *buf, size_t len, enum inq_lang lang, struct inq_note_db *out);
const struct inq_note_def *inq_notes_find(const struct inq_note_db *db, const char *id);
void inq_notes_free(struct inq_note_db *db);

#endif
