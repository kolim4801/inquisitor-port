/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef INQ_FMT_ITM_H
#define INQ_FMT_ITM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "core/core.h"
#include "fmt/fmt_img.h"

struct inq_item_def {
    char name[64];
    char *vis_name;
    char *desc;
    char picture1[64];
    char picture2[64];
    uint8_t type;
    int32_t price, max_durability, quality, hit_min, hit_max, accuracy;
    int32_t req_level, potion_type, magic_type, rest_time;
    int32_t dif_of_ident, dif_of_repair;
    int32_t rzo_milli, rza_milli;
    uint32_t flags;
    bool two_handed;
};

struct inq_itm_db {
    struct inq_item_def *items;
    size_t count;
    uint32_t *buckets;
    size_t bucket_mask;
};

struct inq_proj_detail {
    char name[64];
    int32_t move_type, speed, range;
};

struct inq_proj_db {
    struct inq_proj_detail *items;
    size_t count;
};

enum { INQ_SPELL_NAME_COUNT = 70 };

struct inq_spell_names {
    char *names[INQ_SPELL_NAME_COUNT];
};

enum inq_fmt_err inq_itm_parse(const uint8_t *buf, size_t len, struct inq_itm_db *out);
enum inq_fmt_err inq_itm_parse_lang(const uint8_t *buf, size_t len, enum inq_lang lang, struct inq_itm_db *out);
enum inq_fmt_err inq_itm_apply_descs(struct inq_itm_db *db, const uint8_t *buf, size_t len);
enum inq_fmt_err inq_itm_apply_descs_lang(struct inq_itm_db *db, const uint8_t *buf, size_t len, enum inq_lang lang);
const struct inq_item_def *inq_itm_find(const struct inq_itm_db *db, const char *name);
void inq_itm_free(struct inq_itm_db *db);
enum inq_fmt_err inq_proj_details_parse(const uint8_t *buf, size_t len, struct inq_proj_db *out);
enum inq_fmt_err inq_proj_details_parse_lang(const uint8_t *buf, size_t len, enum inq_lang lang, struct inq_proj_db *out);
const struct inq_proj_detail *inq_proj_details_find(const struct inq_proj_db *db, const char *name);
void inq_proj_details_free(struct inq_proj_db *db);
enum inq_fmt_err inq_spell_names_parse(const uint8_t *buf, size_t len, struct inq_spell_names *out);
enum inq_fmt_err inq_spell_names_parse_lang(const uint8_t *buf, size_t len, enum inq_lang lang, struct inq_spell_names *out);
void inq_spell_names_free(struct inq_spell_names *out);

#endif
