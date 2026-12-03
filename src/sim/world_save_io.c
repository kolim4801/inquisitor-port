/* SPDX-License-Identifier: GPL-3.0-or-later */
#if defined(__linux__)
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#endif

#include "sim/world_save_io.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__linux__)
#include <errno.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "core/core.h"

enum {
    HEADER_BYTES = 32,
    SAVE_FORMAT_V1 = 1u,
    PREFIX_BYTES_V1 = 320,
    PREFIX_BYTES = 352,
    FLAG_BYTES = 100,
    DELTA_BYTES = 76,
    QUEST_BYTES = 65,
    NOTE_BYTES = 64,
    NPC_BYTES = 258
};

static const uint8_t magic[] = {'I', 'N', 'Q', 'S'};

/* With neither buffer set, the cursor validates and sizes an encoding. */
struct wire {
    const uint8_t *input;
    uint8_t *output;
    size_t len;
    size_t pos;
    bool ok;
};

static size_t available(const struct wire *w)
{
    return w->len - w->pos;
}

static bool advance(struct wire *w, size_t bytes)
{
    if (!w->ok || bytes > available(w)) {
        w->ok = false;
        return false;
    }
    w->pos += bytes;
    return true;
}

static uint64_t get_uint(struct wire *w, size_t bytes)
{
    size_t pos = w->pos;
    uint64_t value = 0;
    if (advance(w, bytes)) {
        for (size_t i = 0; i < bytes; ++i)
            value |= (uint64_t)w->input[pos + i] << (8u * i);
    }
    return value;
}

static void put_uint(struct wire *w, uint64_t value, size_t bytes)
{
    size_t pos = w->pos;
    if (advance(w, bytes) && w->output) {
        for (size_t i = 0; i < bytes; ++i)
            w->output[pos + i] = (uint8_t)(value >> (8u * i));
    }
}

static int32_t signed32(uint32_t value)
{
    return value <= INT32_MAX ? (int32_t)value : -1 - (int32_t)(UINT32_MAX - value);
}

static int64_t signed64(uint64_t value)
{
    return value <= INT64_MAX ? (int64_t)value : -1 - (int64_t)(UINT64_MAX - value);
}

static void wire_string(struct wire *w, char *field, size_t width)
{
    size_t pos = w->pos;
    if (!advance(w, width))
        return;
    const char *src = w->input ? (const char *)(w->input + pos) : field;
    const char *end = memchr(src, '\0', width);
    if (!end) {
        w->ok = false;
        return;
    }
    size_t used = (size_t)(end - src) + 1u;
    if (w->input) {
        for (size_t i = used; i < width; ++i) {
            if (src[i] != '\0') {
                w->ok = false;
                return;
            }
        }
        memcpy(field, src, width);
    } else if (w->output) {
        memcpy(w->output + pos, src, used);
        memset(w->output + pos + used, 0, width - used);
    }
}

static void wire_zero(struct wire *w, size_t bytes)
{
    if (w->input) {
        if (get_uint(w, bytes) != 0u)
            w->ok = false;
    } else {
        put_uint(w, 0, bytes);
    }
}

static void wire_bool(struct wire *w, bool *field)
{
    if (w->input) {
        uint64_t value = get_uint(w, 1);
        if (value > 1u)
            w->ok = false;
        *field = value == 1u;
    } else {
        put_uint(w, *field ? 1u : 0u, 1);
    }
}

static void wire_index(struct wire *w, size_t *field)
{
    if (w->input) {
        uint64_t value = get_uint(w, 8);
        if (value > UINT32_MAX) {
            w->ok = false;
            return;
        }
        *field = (size_t)value;
    } else if ((uint64_t)*field <= UINT32_MAX) {
        put_uint(w, (uint64_t)*field, 8);
    } else {
        w->ok = false;
    }
}

static void wire_count(struct wire *w, size_t *field, size_t max, size_t record_bytes)
{
    if (w->input) {
        uint64_t count = get_uint(w, 4);
        if (count > max || (record_bytes && count > available(w) / record_bytes))
            w->ok = false;
        else
            *field = (size_t)count;
    } else if (*field <= max) {
        put_uint(w, *field, 4);
    } else {
        w->ok = false;
    }
}

/* Keep encoding and decoding in the same field order. */
#define UNSIGNED_FIELD(field, type, bytes) do { \
    if (w->input) (field) = (type)get_uint(w, bytes); \
    else put_uint(w, (field), bytes); \
} while (0)
#define U8(field) UNSIGNED_FIELD(field, uint8_t, 1)
#define U16(field) UNSIGNED_FIELD(field, uint16_t, 2)
#define U32(field) UNSIGNED_FIELD(field, uint32_t, 4)
#define U64(field) UNSIGNED_FIELD(field, uint64_t, 8)
#define I32(field) do { \
    if (w->input) (field) = signed32((uint32_t)get_uint(w, 4)); \
    else put_uint(w, (uint32_t)(field), 4); \
} while (0)
#define I64(field) do { \
    if (w->input) (field) = signed64(get_uint(w, 8)); \
    else put_uint(w, (uint64_t)(field), 8); \
} while (0)
#define STRING(field) wire_string(w, (field), sizeof(field))
#define BOOL(field) wire_bool(w, &(field))
#define ZERO(bytes) wire_zero(w, bytes)

static void wire_prefix(struct wire *w, struct inq_world_save *s, struct inq_save_meta *m,
                        uint32_t version)
{
    I64(m->saved_unix_sec);
    U8(m->player_class);
    U8(m->lang);
    ZERO(2);
    STRING(m->label);
    if (m->player_class > 2u || m->lang > 3u)
        w->ok = false;
    if (w->input) {
        if (version == SAVE_FORMAT_V1) {
            m->player_class = INQ_CLASS_PALADIN;
            s->player_class = INQ_CLASS_PALADIN;
        } else {
            s->player_class = m->player_class;
        }
    }

    STRING(s->level_name);
    /* Selected/focused map NPC index; saves are never captured while dlg.active is true. */
    I32(s->active_npc_index);
    I32(s->player_x);
    I32(s->player_y);
    I64(s->player_x_q16);
    I64(s->player_y_q16);
    U8(s->player_dir);
    BOOL(s->player_moving);
    BOOL(s->has_target);
    uint64_t kind = w->input ? get_uint(w, 1) : (uint64_t)s->pending_kind;
    if (kind > INQ_INTERACT_ITEM)
        w->ok = false;
    else if (w->input)
        s->pending_kind = (enum inq_world_interact_kind)kind;
    else
        put_uint(w, kind, 1);
    I32(s->target_x);
    I32(s->target_y);
    I32(s->move_dir_x);
    I32(s->move_dir_y);
    I32(s->pending_index);
    U32(s->anim_frame);
    U32(s->anim_elapsed_ms);
    I32(s->hp);
    I32(s->max_hp);
    I32(s->stamina);
    I32(s->max_stamina);
    I32(s->mana);
    I32(s->max_mana);
    I32(s->gold);
    I32(s->exp);
    I32(s->reputation);
    I32(s->log_scroll);
    I32(s->journal_detail_scroll);
    U8(s->journal_tab);
    U8(s->selected_spell);
    ZERO(2);
    U32(s->hotbar_slot);
    U32(s->log_seq);
    U64(s->tick);
    I32(s->level);
    I32(s->stat_points);
    I32(s->str);
    I32(s->dex);
    I32(s->con);
    I32(s->intel);
    I32(s->cha);
    I32(s->attack_cd);
    I32(s->hit_ticks);
    U16(s->buff_bless_ticks);
    U16(s->buff_shield_ticks);
    U16(s->buff_fire_ticks);
    ZERO(2);
    U64(s->combat_rng);
    if (version == SAVE_FORMAT_V1) {
        ZERO(4);
        if (w->input) {
            s->portrait_index = 0u;
            s->difficulty = 1u;
            memset(s->player_name, 0, sizeof s->player_name);
        }
    } else {
        U8(s->portrait_index);
        U8(s->difficulty);
        ZERO(2);
        STRING(s->player_name);
    }
}

static void wire_projectile(struct wire *w, struct inq_world_projectile *p)
{
    BOOL(p->active);
    if (!w->ok || !p->active)
        return;
    STRING(p->proj_name);
    U8(p->spell_slot);
    U8(p->dir);
    BOOL(p->impacted);
    ZERO(1);
    I32(p->x);
    I32(p->y);
    I32(p->vx);
    I32(p->vy);
    I32(p->target_x);
    I32(p->target_y);
    I32(p->damage);
    I32(p->aoe_radius);
    I64(p->x_q16);
    I64(p->y_q16);
    I64(p->vx_q16);
    I64(p->vy_q16);
    U32(p->dist_traveled);
    U32(p->max_range);
    U64(p->dist_traveled_q16);
    U16(p->anim_tick);
    U16(p->impact_ticks);
}

static void wire_fixed_tables(struct wire *w, struct inq_world_save *s)
{
    for (size_t i = 0; i < INQ_EQUIP_COUNT; ++i)
        STRING(s->equip[i]);
    wire_count(w, &s->path_count, INQ_WORLD_PATH_MAX, 8);
    wire_count(w, &s->path_index, s->path_count, 0);
    for (size_t i = 0; w->ok && i < s->path_count; ++i) {
        I32(s->path[i].x);
        I32(s->path[i].y);
    }
    wire_count(w, &s->inventory_count, INQ_WORLD_MAX_INVENTORY, 119);
    for (size_t i = 0; w->ok && i < s->inventory_count; ++i) {
        STRING(s->inventory[i].item_id);
        STRING(s->inventory[i].vis_name);
        U32(s->inventory[i].count);
    }
    wire_count(w, &s->log_count, INQ_WORLD_LOG_MAX, INQ_WORLD_LOG_LINE_MAX);
    for (size_t i = 0; w->ok && i < s->log_count; ++i)
        STRING(s->log_lines[i]);
    for (size_t i = 0; w->ok && i < INQ_WORLD_MAX_PROJS; ++i)
        wire_projectile(w, &s->projs[i]);
}

static void wire_npc(struct wire *w, struct inq_world_npc *n)
{
    I32(n->x);
    I32(n->y);
    U8(n->dir);
    BOOL(n->moving);
    U8(n->combat_state);
    BOOL(n->hostile);
    BOOL(n->dead);
    ZERO(3);
    U32(n->anim_tick);
    STRING(n->id);
    STRING(n->vis_name);
    STRING(n->dialogue);
    I32(n->chr_index);
    I64(n->x_q16);
    I64(n->y_q16);
    wire_index(w, &n->wp_index);
    U32(n->wait_ticks);
    wire_index(w, &n->map_index);
    U32(n->ai_flags);
    I32(n->level);
    I32(n->alignment);
    I32(n->hp);
    I32(n->max_hp);
    I32(n->attack_min);
    I32(n->attack_max);
    I32(n->armor);
    I32(n->exp_gain);
    I32(n->min_money);
    I32(n->max_money);
    I32(n->vis_range);
    U16(n->state_ticks);
    U16(n->attack_cd);
}

#define DYNAMIC_TABLE(field, count, max, bytes) do { \
    wire_count(w, &s->count, max, bytes); \
    if (!w->ok) return; \
    if (w->input && s->count) \
        s->field = calloc(s->count, sizeof *s->field); \
    if (s->count && !s->field) { \
        w->ok = false; \
        return; \
    } \
} while (0)

static void wire_dynamic_tables(struct wire *w, struct inq_world_save *s)
{
    DYNAMIC_TABLE(script_flags, script_flag_count, INQ_WORLD_SAVE_MAX_RECORDS, FLAG_BYTES);
    for (size_t i = 0; w->ok && i < s->script_flag_count; ++i) {
        struct inq_world_script_var *flag = &s->script_flags[i];
        STRING(flag->scope);
        STRING(flag->name);
        I32(flag->value);
    }
    DYNAMIC_TABLE(level_deltas, level_delta_count, INQ_WORLD_SAVE_MAX_RECORDS, DELTA_BYTES);
    for (size_t i = 0; w->ok && i < s->level_delta_count; ++i) {
        struct inq_world_level_delta *delta = &s->level_deltas[i];
        STRING(delta->level_name);
        U8(delta->kind);
        U8(delta->val);
        ZERO(2);
        wire_index(w, &delta->map_index);
    }
    DYNAMIC_TABLE(quests, quest_count, INQ_WORLD_SAVE_MAX_RECORDS, QUEST_BYTES);
    for (size_t i = 0; w->ok && i < s->quest_count; ++i) {
        STRING(s->quests[i].id);
        U8(s->quests[i].state);
    }
    DYNAMIC_TABLE(notes, note_count, INQ_WORLD_SAVE_MAX_RECORDS, NOTE_BYTES);
    for (size_t i = 0; w->ok && i < s->note_count; ++i)
        STRING(s->notes[i].id);
    DYNAMIC_TABLE(npcs, npc_count, INQ_WORLD_MAX_NPCS, NPC_BYTES);
    for (size_t i = 0; w->ok && i < s->npc_count; ++i)
        wire_npc(w, &s->npcs[i]);
}

static void wire_payload(struct wire *w, struct inq_world_save *s, struct inq_save_meta *m,
                         uint32_t version)
{
    wire_prefix(w, s, m, version);
    wire_fixed_tables(w, s);
    wire_dynamic_tables(w, s);
}

enum {
    COORD_MAX = 1048576,
    PROJ_VEL_MAX = 256,
    STAT_MAX = 1000000,
    NPC_VIS_RANGE_MAX = 16384,
    NPC_ALIGN_MAX = 100000,
    NPC_LEVEL_MAX = 1000
};

#define Q16_SCALE INT64_C(65536)
#define Q16_MAX ((int64_t)COORD_MAX * Q16_SCALE)
#define PROJ_VEL_Q16_MAX ((int64_t)PROJ_VEL_MAX * Q16_SCALE)

static bool valid_coord(int32_t v)
{
    return v >= -COORD_MAX && v <= COORD_MAX;
}

static bool valid_q16(int64_t q)
{
    return q >= -Q16_MAX && q <= Q16_MAX;
}

static bool valid_pos_pair(int32_t px, int64_t q)
{
    return valid_coord(px) && valid_q16(q) &&
           llabs(q - (int64_t)px * Q16_SCALE) <= Q16_SCALE;
}

static bool valid_projectile(enum inq_player_class cls, const struct inq_world_projectile *p)
{
    if (p->dir >= 8u || !memchr(p->proj_name, '\0', sizeof p->proj_name) ||
        p->spell_slot >= INQ_WORLD_CLASS_SPELLS ||
        !inq_world_combat_valid_proj_for_class_slot(cls, p->spell_slot, p->proj_name) ||
        p->max_range == 0u || p->max_range > 16384u ||
        p->dist_traveled > p->max_range ||
        p->dist_traveled_q16 > ((uint64_t)p->max_range << 16) ||
        (p->dist_traveled_q16 != 0u && (p->dist_traveled_q16 >> 16) != p->dist_traveled) ||
        p->damage < 0 || p->damage > STAT_MAX || p->aoe_radius < 0 || p->aoe_radius > 1024 ||
        !valid_coord(p->x) || !valid_coord(p->y) ||
        !valid_coord(p->target_x) || !valid_coord(p->target_y) ||
        !valid_q16(p->x_q16) || !valid_q16(p->y_q16) ||
        ((p->x_q16 != 0 || p->y_q16 != 0) &&
         (!valid_pos_pair(p->x, p->x_q16) || !valid_pos_pair(p->y, p->y_q16))) ||
        p->vx < -PROJ_VEL_MAX || p->vx > PROJ_VEL_MAX ||
        p->vy < -PROJ_VEL_MAX || p->vy > PROJ_VEL_MAX ||
        p->vx_q16 < -PROJ_VEL_Q16_MAX || p->vx_q16 > PROJ_VEL_Q16_MAX ||
        p->vy_q16 < -PROJ_VEL_Q16_MAX || p->vy_q16 > PROJ_VEL_Q16_MAX)
        return false;

    if (p->impacted)
        return true;
    if (p->vx_q16 == 0 && p->vy_q16 == 0)
        return p->vx != 0 || p->vy != 0;
    uint64_t vx_abs = (uint64_t)llabs(p->vx_q16);
    uint64_t vy_abs = (uint64_t)llabs(p->vy_q16);
    return vx_abs * vx_abs + vy_abs * vy_abs >= UINT64_C(65536) * UINT64_C(65536);
}

static unsigned char ascii_lower_byte(unsigned char c)
{
    return c >= 'A' && c <= 'Z' ? (unsigned char)(c + ('a' - 'A')) : c;
}

static int ascii_icmp(const char *a, const char *b)
{
    for (;;) {
        unsigned char left = ascii_lower_byte((unsigned char)*a++);
        unsigned char right = ascii_lower_byte((unsigned char)*b++);
        if (left != right)
            return left < right ? -1 : 1;
        if (left == 0u)
            return 0;
    }
}

static bool ascii_ieq(const char *a, const char *b)
{
    return ascii_icmp(a, b) == 0;
}

static bool has_nul(const char *s, size_t cap)
{
    return memchr(s, '\0', cap) != NULL;
}

struct save_record_key {
    const char *id;
    const char *scope;
    size_t map_index;
    uint8_t kind;
};

static struct save_record_key quest_key(const void *records, size_t i)
{
    const struct inq_world_quest *quests = records;
    const struct inq_world_quest *quest = &quests[i];
    if (!has_nul(quest->id, sizeof quest->id) || quest->id[0] == '\0' ||
        (quest->state != 1u && quest->state != 2u))
        return (struct save_record_key){0};
    return (struct save_record_key){.id = quest->id, .scope = ""};
}

static struct save_record_key note_key(const void *records, size_t i)
{
    const struct inq_world_note *notes = records;
    const struct inq_world_note *note = &notes[i];
    if (!has_nul(note->id, sizeof note->id) || note->id[0] == '\0')
        return (struct save_record_key){0};
    return (struct save_record_key){.id = note->id, .scope = ""};
}

static struct save_record_key flag_key(const void *records, size_t i)
{
    const struct inq_world_script_var *flags = records;
    const struct inq_world_script_var *flag = &flags[i];
    if (!has_nul(flag->scope, sizeof flag->scope) ||
        !has_nul(flag->name, sizeof flag->name) || flag->name[0] == '\0')
        return (struct save_record_key){0};
    return (struct save_record_key){.id = flag->name, .scope = flag->scope};
}

static struct save_record_key delta_key(const void *records, size_t i)
{
    const struct inq_world_level_delta *deltas = records;
    const struct inq_world_level_delta *delta = &deltas[i];
    if (!inq_world_valid_level_name(delta->level_name, sizeof delta->level_name) ||
        delta->map_index >= INQ_FMT_MAP_MAX_RECORDS ||
        delta->kind > 4u || (delta->kind == 4u && delta->val == 0u))
        return (struct save_record_key){0};
    return (struct save_record_key){
        .id = delta->level_name, .scope = "", .map_index = delta->map_index, .kind = delta->kind
    };
}

static int compare_record_key(const struct save_record_key *a, const struct save_record_key *b)
{
    if (a->kind != b->kind)
        return a->kind < b->kind ? -1 : 1;
    if (a->map_index != b->map_index)
        return a->map_index < b->map_index ? -1 : 1;
    int id_order = ascii_icmp(a->id, b->id);
    return id_order != 0 ? id_order : ascii_icmp(a->scope, b->scope);
}

/* end is the exclusive heap bound. */
static void sift_down_keys(struct save_record_key *keys, size_t root, size_t end)
{
    struct save_record_key key = keys[root];
    while (root < end / 2u) {
        size_t child = root * 2u + 1u;
        if (child + 1u < end && compare_record_key(&keys[child], &keys[child + 1u]) < 0)
            ++child;
        if (compare_record_key(&key, &keys[child]) >= 0)
            break;
        keys[root] = keys[child];
        root = child;
    }
    keys[root] = key;
}

static void heapsort_record_keys(struct save_record_key *keys, size_t count)
{
    for (size_t start = count / 2u; start > 0u; --start)
        sift_down_keys(keys, start - 1u, count);

    for (size_t end = count; end > 1u;) {
        --end;
        struct save_record_key key = keys[end];
        keys[end] = keys[0];
        keys[0] = key;
        sift_down_keys(keys, 0u, end);
    }
}

static bool valid_unique_records(const void *records, size_t count,
                                 struct save_record_key (*get_key)(const void *, size_t))
{
    if (count == 0u)
        return true;
    if (count == 1u)
        return get_key(records, 0u).id != NULL;

    struct save_record_key *keys = malloc(count * sizeof *keys);
    if (!keys)
        return false;
    for (size_t i = 0u; i < count; ++i) {
        keys[i] = get_key(records, i);
        if (!keys[i].id) {
            free(keys);
            return false;
        }
    }

    heapsort_record_keys(keys, count);
    bool unique = true;
    for (size_t i = 1u; i < count; ++i) {
        if (compare_record_key(&keys[i - 1u], &keys[i]) == 0) {
            unique = false;
            break;
        }
    }
    free(keys);
    return unique;
}

static bool validate_save(const struct inq_world_save *s)
{
    /* s->tick is a free-running modular uint64_t counter (matching sim.c/world.c):
     * all 64-bit values are valid and closed under inq_world_step(). */
    if (!inq_world_valid_level_name(s->level_name, sizeof s->level_name) ||
        !valid_pos_pair(s->player_x, s->player_x_q16) ||
        !valid_pos_pair(s->player_y, s->player_y_q16) ||
        !valid_coord(s->target_x) || !valid_coord(s->target_y) ||
        s->player_dir >= 8u ||
        s->player_class >= INQ_CLASS_COUNT || s->portrait_index >= 4u ||
        s->difficulty > 2u ||
        !inq_world_valid_player_name(s->player_name, sizeof s->player_name) ||
        s->move_dir_x < INT16_MIN || s->move_dir_x > INT16_MAX ||
        s->move_dir_y < INT16_MIN || s->move_dir_y > INT16_MAX ||
        (unsigned int)s->pending_kind > INQ_INTERACT_ITEM ||
        (s->pending_kind == INQ_INTERACT_NONE && s->pending_index != -1) ||
        (s->pending_kind != INQ_INTERACT_NONE && s->pending_index < 0) ||
        ((s->pending_kind == INQ_INTERACT_OBJECT || s->pending_kind == INQ_INTERACT_ITEM) &&
         (size_t)s->pending_index >= INQ_FMT_MAP_MAX_RECORDS) ||
        s->active_npc_index < -1 ||
        (s->active_npc_index >= 0 && (size_t)s->active_npc_index >= s->npc_count) ||
        (s->pending_kind == INQ_INTERACT_NPC && (size_t)s->pending_index >= s->npc_count) ||
        s->hp < 0 || s->max_hp < 0 || s->max_hp > STAT_MAX || s->hp > s->max_hp ||
        s->stamina < 0 || s->max_stamina < 0 || s->max_stamina > STAT_MAX ||
        s->stamina > s->max_stamina ||
        s->mana < 0 || s->max_mana < 0 || s->max_mana > STAT_MAX || s->mana > s->max_mana ||
        s->gold < 0 ||
        s->log_scroll < 0 || s->journal_detail_scroll < 0 ||
        s->journal_tab > 2u || s->selected_spell >= INQ_WORLD_CLASS_SPELLS || s->hotbar_slot >= 10u ||
        s->level < 1 || s->level > 99 || s->stat_points < 0 || s->stat_points > STAT_MAX ||
        s->str < 0 || s->str > STAT_MAX || s->dex < 0 || s->dex > STAT_MAX ||
        s->con < 0 || s->con > STAT_MAX || s->intel < 0 || s->intel > STAT_MAX ||
        s->cha < 0 || s->cha > STAT_MAX ||
        s->attack_cd < 0 || s->attack_cd > STAT_MAX || s->hit_ticks < 0 || s->hit_ticks > STAT_MAX)
        return false;

    /* Check counts and pointers before walking the encoder's dynamic tables. */
    if (s->npc_count > INQ_WORLD_MAX_NPCS || (s->npc_count && !s->npcs) ||
        s->level_delta_count > INQ_WORLD_SAVE_MAX_RECORDS || (s->level_delta_count && !s->level_deltas) ||
        s->quest_count > INQ_WORLD_SAVE_MAX_RECORDS || (s->quest_count && !s->quests) ||
        s->script_flag_count > INQ_WORLD_SAVE_MAX_RECORDS || (s->script_flag_count && !s->script_flags) ||
        s->note_count > INQ_WORLD_SAVE_MAX_RECORDS || (s->note_count && !s->notes))
        return false;

    if (s->inventory_count > INQ_WORLD_MAX_INVENTORY)
        return false;
    for (size_t i = 0; i < s->inventory_count; ++i) {
        const struct inq_world_inv_item *item = &s->inventory[i];
        if (!has_nul(item->item_id, sizeof item->item_id) ||
            item->item_id[0] == '\0' || item->count == 0u)
            return false;
        for (size_t j = 0; j < i; ++j) {
            if (ascii_ieq(item->item_id, s->inventory[j].item_id))
                return false;
        }
    }

    if (s->path_count > INQ_WORLD_PATH_MAX)
        return false;
    for (size_t i = 0; i < s->path_count; ++i) {
        if (!valid_coord(s->path[i].x) || !valid_coord(s->path[i].y))
            return false;
    }
    for (size_t i = 0; i < INQ_WORLD_MAX_PROJS; ++i) {
        const struct inq_world_projectile *p = &s->projs[i];
        if (p->active && !valid_projectile((enum inq_player_class)s->player_class, p))
            return false;
    }
    _Static_assert(INQ_WORLD_MAX_NPCS * 2u <= 512u, "npc table capacity");
    struct {
        size_t map_index;
        bool used;
        bool dead;
        bool has_death_delta;
    } table[512] = {0};
    for (size_t i = 0; i < s->npc_count; ++i) {
        const struct inq_world_npc *n = &s->npcs[i];
        if (!valid_pos_pair(n->x, n->x_q16) || !valid_pos_pair(n->y, n->y_q16) ||
            n->map_index >= INQ_FMT_MAP_MAX_RECORDS ||
            n->wp_index >= INQ_FMT_MAP_MAX_TOTAL_SUBRECORDS ||
            n->dir >= 8u || n->combat_state > INQ_NPC_DEAD ||
            n->chr_index < -1 || n->chr_index >= (int32_t)INQ_WORLD_MAX_CHRS ||
            n->level < 0 || n->level > NPC_LEVEL_MAX ||
            n->alignment < -NPC_ALIGN_MAX || n->alignment > NPC_ALIGN_MAX ||
            n->max_hp < 0 || n->max_hp > STAT_MAX || n->hp < 0 || n->hp > n->max_hp ||
            n->attack_min < 0 || n->attack_max < n->attack_min || n->attack_max > STAT_MAX ||
            n->armor < 0 || n->armor > STAT_MAX ||
            n->exp_gain < 0 || n->exp_gain > STAT_MAX ||
            n->min_money < 0 || n->max_money < n->min_money || n->max_money > STAT_MAX ||
            n->vis_range < 0 || n->vis_range > NPC_VIS_RANGE_MAX ||
            (n->dead && (n->hp != 0 || n->combat_state != INQ_NPC_DEAD ||
                         n->moving || n->state_ticks != 0u)) ||
            (!n->dead && (n->combat_state == INQ_NPC_DEAD || (n->max_hp > 0 && n->hp == 0))))
            return false;

        size_t pos = (size_t)(((uint64_t)n->map_index * UINT64_C(0x9e3779b97f4a7c15)) >> 55) & 511u;
        while (table[pos].used && table[pos].map_index != n->map_index)
            pos = (pos + 1u) & 511u;
        if (table[pos].used)
            return false;
        table[pos].map_index = n->map_index;
        table[pos].used = true;
        table[pos].dead = n->dead;
    }
    if (!valid_unique_records(s->quests, s->quest_count, quest_key) ||
        !valid_unique_records(s->notes, s->note_count, note_key) ||
        !valid_unique_records(s->script_flags, s->script_flag_count, flag_key) ||
        !valid_unique_records(s->level_deltas, s->level_delta_count, delta_key))
        return false;

    for (size_t i = 0; i < s->level_delta_count; ++i) {
        const struct inq_world_level_delta *delta = &s->level_deltas[i];
        if (s->npc_count > 0u && delta->kind == 4u &&
            ascii_ieq(s->level_name, delta->level_name)) {
            size_t pos = (size_t)(((uint64_t)delta->map_index * UINT64_C(0x9e3779b97f4a7c15)) >> 55) & 511u;
            while (table[pos].used && table[pos].map_index != delta->map_index)
                pos = (pos + 1u) & 511u;
            if (table[pos].used)
                table[pos].has_death_delta = true;
        }
    }
    for (size_t i = 0; i < 512u; ++i) {
        if (table[i].used && table[i].dead != table[i].has_death_delta)
            return false;
    }
    return true;
}

struct save_header {
    uint32_t version;
    enum inq_save_mode mode;
    size_t payload_bytes;
    uint64_t checksum;
};

static bool valid_mode(enum inq_save_mode mode)
{
    return mode == INQ_SAVE_MODE_CLASSIC || mode == INQ_SAVE_MODE_ETERNAL;
}

static uint64_t save_hash(const uint8_t *buf, size_t payload_bytes)
{
    struct inq_hash64 hash;
    inq_hash64_init(&hash);
    inq_hash64_bytes(&hash, buf, HEADER_BYTES - 8u);
    inq_hash64_bytes(&hash, buf + HEADER_BYTES, payload_bytes);
    return inq_hash64_finish(&hash);
}

static bool parse_header(const uint8_t *buf, size_t file_bytes, struct save_header *header)
{
    if (file_bytes < HEADER_BYTES || file_bytes > INQ_SAVE_MAX_FILE_BYTES ||
        memcmp(buf, magic, sizeof magic) != 0)
        return false;

    struct wire w = {.input = buf, .len = HEADER_BYTES, .pos = sizeof magic, .ok = true};
    uint64_t version = get_uint(&w, 4);
    uint64_t mode = get_uint(&w, 4);
    uint64_t flags = get_uint(&w, 4);
    uint64_t payload_bytes = get_uint(&w, 8);
    uint64_t checksum = get_uint(&w, 8);
    size_t min_prefix = (version == SAVE_FORMAT_V1) ? PREFIX_BYTES_V1 : PREFIX_BYTES;
    if (!w.ok || (version != SAVE_FORMAT_V1 && version != INQ_SAVE_FORMAT_VERSION) ||
        mode > INQ_SAVE_MODE_ETERNAL || flags != 0u || payload_bytes < min_prefix ||
        payload_bytes != file_bytes - HEADER_BYTES)
        return false;

    header->version = (uint32_t)version;
    header->mode = (enum inq_save_mode)mode;
    header->payload_bytes = (size_t)payload_bytes;
    header->checksum = checksum;
    return true;
}

static void fill_meta(struct inq_save_meta *meta, const struct inq_world_save *save)
{
    memcpy(meta->level_name, save->level_name, sizeof meta->level_name);
    meta->level = save->level;
    meta->hp = save->hp;
    meta->max_hp = save->max_hp;
    meta->gold = save->gold;
    meta->tick = save->tick;
}

bool inq_world_save_encode(const struct inq_world_save *save, const struct inq_save_meta *meta,
                           uint8_t **out_buf, size_t *out_len)
{
    if (!save || !out_buf || !out_len || !validate_save(save))
        return false;

    struct inq_save_meta metadata = meta ? *meta : (struct inq_save_meta){
        .mode = INQ_SAVE_MODE_CLASSIC,
        .player_class = save->player_class,
    };
    if (!valid_mode(metadata.mode) || metadata.player_class != save->player_class)
        return false;

    struct inq_world_save snapshot = *save;
    struct wire sizing = {.len = INQ_SAVE_MAX_FILE_BYTES - HEADER_BYTES, .ok = true};
    wire_payload(&sizing, &snapshot, &metadata, INQ_SAVE_FORMAT_VERSION);
    if (!sizing.ok)
        return false;

    size_t file_bytes = HEADER_BYTES + sizing.pos;
    uint8_t *buf = malloc(file_bytes);
    if (!buf)
        return false;

    uint8_t *payload = buf + HEADER_BYTES;
    struct wire w = {.output = payload, .len = sizing.pos, .ok = true};
    wire_payload(&w, &snapshot, &metadata, INQ_SAVE_FORMAT_VERSION);
    if (!w.ok || w.pos != sizing.pos) {
        free(buf);
        return false;
    }

    memcpy(buf, magic, sizeof magic);
    struct wire header = {.output = buf, .len = HEADER_BYTES, .pos = sizeof magic, .ok = true};
    put_uint(&header, INQ_SAVE_FORMAT_VERSION, 4);
    put_uint(&header, metadata.mode, 4);
    put_uint(&header, 0, 4);
    put_uint(&header, w.pos, 8);
    put_uint(&header, save_hash(buf, w.pos), 8);

    *out_buf = buf;
    *out_len = file_bytes;
    return true;
}

static bool decode_payload(const uint8_t *buf, size_t len, bool check_mode,
                           enum inq_save_mode expected_mode, struct inq_world_save *out_save,
                           struct inq_save_meta *out_meta)
{
    struct save_header header;
    if (!parse_header(buf, len, &header) || (check_mode && header.mode != expected_mode))
        return false;

    const uint8_t *payload = buf + HEADER_BYTES;
    if (save_hash(buf, header.payload_bytes) != header.checksum)
        return false;

    struct inq_world_save tmp = {0};
    struct inq_save_meta meta = {.mode = header.mode};
    struct wire w = {.input = payload, .len = header.payload_bytes, .ok = true};
    wire_payload(&w, &tmp, &meta, header.version);
    if (!w.ok || available(&w) != 0u || !validate_save(&tmp)) {
        inq_world_save_free(&tmp);
        return false;
    }

    fill_meta(&meta, &tmp);
    if (out_save) {
        inq_world_save_free(out_save);
        *out_save = tmp;
    } else {
        inq_world_save_free(&tmp);
    }
    if (out_meta)
        *out_meta = meta;
    return true;
}

bool inq_world_save_decode(const uint8_t *buf, size_t len, enum inq_save_mode expected_mode,
                           struct inq_world_save *out_save, struct inq_save_meta *out_meta)
{
    if (!buf || !out_save || !valid_mode(expected_mode))
        return false;
    return decode_payload(buf, len, true, expected_mode, out_save, out_meta);
}

bool inq_world_save_read_private_file(const char *path, enum inq_save_mode expected_mode,
                                      struct inq_world_save *out_save,
                                      struct inq_save_meta *out_meta)
{
    if (!out_save)
        return false;
    return inq_world_save_read_private_file_status(path, expected_mode, out_save, out_meta)
        == INQ_SAVE_READ_OK;
}

#if defined(__linux__) && defined(O_PATH)
static const char lock_name[] = ".inqs.lock";
static const char staging_name[] = ".inqs.tmp";

static bool clear_nonblock(int fd)
{
    int flags = fcntl(fd, F_GETFL);
    return flags >= 0 && fcntl(fd, F_SETFL, flags & ~O_NONBLOCK) == 0;
}

static bool private_nlink_ok(int dir_fd, int pin_fd, const struct stat *st)
{
    if (st->st_nlink <= 1)
        return true;
    if (dir_fd == AT_FDCWD || st->st_nlink > 2)
        return false;

    struct stat ent_st;
    if (fstatat(dir_fd, staging_name, &ent_st, AT_SYMLINK_NOFOLLOW) == 0 &&
        S_ISREG(ent_st.st_mode) && ent_st.st_dev == st->st_dev && ent_st.st_ino == st->st_ino)
        return true;

    struct stat cur_st;
    if (fstat(pin_fd, &cur_st) != 0 || !S_ISREG(cur_st.st_mode) ||
        cur_st.st_dev != st->st_dev || cur_st.st_ino != st->st_ino)
        return false;
    return cur_st.st_nlink <= 1;
}

/*
 * Pin the target with O_PATH | O_NOFOLLOW and verify S_ISREG before opening
 * via /proc/self/fd/<pfd>. Linux 6.x has no O_REGULAR open flag, so failing
 * closed when procfs is unavailable is intentional: re-traversing path after
 * fstat would allow a concurrent swap to open a device node.
 */
static int open_pinned_reg_at(int dir_fd, const char *path, int access_flags,
                              bool require_owner_0600, bool check_save_size,
                              size_t *out_len, bool *out_missing)
{
    if (out_missing)
        *out_missing = false;

    int pfd;
    do {
        pfd = openat(dir_fd, path, O_PATH | O_NOFOLLOW | O_CLOEXEC);
    } while (pfd < 0 && errno == EINTR);
    if (pfd < 0) {
        if (errno == ENOENT && out_missing)
            *out_missing = true;
        return -1;
    }

    struct stat pre_st;
    if (fstat(pfd, &pre_st) != 0 || !S_ISREG(pre_st.st_mode) ||
        (require_owner_0600 &&
         (pre_st.st_uid != geteuid() || (pre_st.st_mode & 0777) != (S_IRUSR | S_IWUSR) ||
          !private_nlink_ok(dir_fd, pfd, &pre_st))) ||
        (check_save_size && (pre_st.st_size < HEADER_BYTES ||
                             (uintmax_t)pre_st.st_size > INQ_SAVE_MAX_FILE_BYTES))) {
        (void)close(pfd);
        return -1;
    }

    char fd_path[32];
    int n = snprintf(fd_path, sizeof fd_path, "/proc/self/fd/%d", pfd);
    int fd = -1;
    if (n > 0 && (size_t)n < sizeof fd_path) {
        do {
            fd = open(fd_path, access_flags | O_CLOEXEC | O_NONBLOCK | O_NOCTTY);
        } while (fd < 0 && errno == EINTR);
    }
    (void)close(pfd);
    if (fd < 0)
        return -1;

    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) ||
        st.st_dev != pre_st.st_dev || st.st_ino != pre_st.st_ino ||
        (require_owner_0600 &&
         (st.st_uid != geteuid() || (st.st_mode & 0777) != (S_IRUSR | S_IWUSR) ||
          !private_nlink_ok(dir_fd, fd, &st))) ||
        (check_save_size && (st.st_size < HEADER_BYTES ||
                             (uintmax_t)st.st_size > INQ_SAVE_MAX_FILE_BYTES)) ||
        !clear_nonblock(fd)) {
        (void)close(fd);
        return -1;
    }

    if (out_len)
        *out_len = (size_t)st.st_size;
    return fd;
}

static int open_save(const char *path, size_t *len)
{
    if (!path || !path[0])
        return -1;
    return open_pinned_reg_at(AT_FDCWD, path, O_RDONLY, false, true, len, NULL);
}

static ssize_t read_retry(int fd, uint8_t *buf, size_t len)
{
    ssize_t got;
    do {
        got = read(fd, buf, len);
    } while (got < 0 && errno == EINTR);
    return got;
}

static bool read_exact(int fd, uint8_t *buf, size_t len)
{
    while (len) {
        ssize_t got = read_retry(fd, buf, len);
        if (got <= 0)
            return false;
        buf += (size_t)got;
        len -= (size_t)got;
    }
    return true;
}

static bool at_eof(int fd)
{
    uint8_t extra;
    return read_retry(fd, &extra, sizeof extra) == 0;
}

static bool read_fd_bytes(int fd, size_t len, uint8_t **out_buf)
{
    uint8_t *buf = malloc(len);
    bool ok = buf && read_exact(fd, buf, len) && at_eof(fd);
    if (close(fd) != 0)
        ok = false;
    if (!ok) {
        free(buf);
        return false;
    }

    *out_buf = buf;
    return true;
}

static bool read_file_bytes(const char *path, uint8_t **out_buf, size_t *out_len)
{
    size_t len;
    int fd = open_save(path, &len);
    if (fd < 0 || !read_fd_bytes(fd, len, out_buf))
        return false;

    *out_len = len;
    return true;
}

bool inq_world_save_read_file(const char *path, enum inq_save_mode expected_mode,
                              struct inq_world_save *out_save, struct inq_save_meta *out_meta)
{
    if (!out_save || !valid_mode(expected_mode))
        return false;
    uint8_t *buf;
    size_t len;
    if (!read_file_bytes(path, &buf, &len))
        return false;
    bool ok = inq_world_save_decode(buf, len, expected_mode, out_save, out_meta);
    free(buf);
    return ok;
}

bool inq_world_save_read_meta(const char *path, struct inq_save_meta *out_meta)
{
    if (!out_meta)
        return false;
    uint8_t *buf;
    size_t len;
    if (!read_file_bytes(path, &buf, &len))
        return false;
    bool ok = decode_payload(buf, len, false, INQ_SAVE_MODE_CLASSIC, NULL, out_meta);
    free(buf);
    return ok;
}

static bool write_exact(int fd, const uint8_t *buf, size_t len)
{
    while (len) {
        ssize_t written = write(fd, buf, len);
        if (written < 0 && errno == EINTR)
            continue;
        if (written <= 0)
            return false;
        buf += (size_t)written;
        len -= (size_t)written;
    }
    return true;
}

static bool sync_fd(int fd)
{
    int result;
    do {
        result = fsync(fd);
    } while (result < 0 && errno == EINTR);
    return result == 0;
}

#ifdef O_TMPFILE
static int link_tmpfile_fd(int tmp_fd, int parent_fd, const char *dst_name, int *out_err)
{
    char fd_path[32];
    int n = snprintf(fd_path, sizeof fd_path, "/proc/self/fd/%d", tmp_fd);
    if (!(n > 0 && (size_t)n < sizeof fd_path)) {
        if (out_err)
            *out_err = EIO;
        return -1;
    }
    if (linkat(AT_FDCWD, fd_path, parent_fd, dst_name, AT_SYMLINK_FOLLOW) == 0)
        return 0;
    if (out_err)
        *out_err = errno;
    return -1;
}
#endif

static bool entry_matches(int parent_fd, const char *name, const struct stat *pinned_st)
{
    struct stat st;
    return fstatat(parent_fd, name, &st, AT_SYMLINK_NOFOLLOW) == 0 &&
           st.st_dev == pinned_st->st_dev && st.st_ino == pinned_st->st_ino;
}

static bool publish_noreplace(int parent_fd, const char *tmp_name, const char *dst_name,
                              const struct stat *tmp_st, bool *out_staging_unlinked, int *out_err)
{
    if (out_staging_unlinked)
        *out_staging_unlinked = true;
#ifdef RENAME_NOREPLACE
    if (renameat2(parent_fd, tmp_name, parent_fd, dst_name, RENAME_NOREPLACE) == 0)
        return true;

    int rename_err = errno;
    if (rename_err != EINVAL && rename_err != ENOSYS && rename_err != EOPNOTSUPP) {
        if (out_err)
            *out_err = rename_err;
        if (entry_matches(parent_fd, tmp_name, tmp_st))
            (void)unlinkat(parent_fd, tmp_name, 0);
        return false;
    }
#endif

    if (linkat(parent_fd, tmp_name, parent_fd, dst_name, 0) != 0) {
        if (out_err != NULL)
            *out_err = errno;
        if (entry_matches(parent_fd, tmp_name, tmp_st))
            (void)unlinkat(parent_fd, tmp_name, 0);
        return false;
    }
    if (unlinkat(parent_fd, tmp_name, 0) != 0 && errno != ENOENT &&
        out_staging_unlinked != NULL)
        *out_staging_unlinked = false;
    return true;
}

static bool flock_nb_ex(int fd)
{
    int rc;
    do {
        rc = flock(fd, LOCK_EX | LOCK_NB);
    } while (rc < 0 && errno == EINTR);
    return rc == 0;
}

static int open_lock_pinned(int parent_fd, bool heal_mode, bool *out_missing,
                            bool *out_readonly_valid)
{
    if (out_missing != NULL)
        *out_missing = false;
    if (out_readonly_valid != NULL)
        *out_readonly_valid = false;

    int pfd;
    do {
        pfd = openat(parent_fd, lock_name, O_PATH | O_NOFOLLOW | O_CLOEXEC);
    } while (pfd < 0 && errno == EINTR);
    if (pfd < 0) {
        if (out_missing != NULL)
            *out_missing = errno == ENOENT;
        return -1;
    }

    struct stat pre_st;
    if (fstat(pfd, &pre_st) != 0 || !S_ISREG(pre_st.st_mode) ||
        pre_st.st_uid != geteuid() || !private_nlink_ok(parent_fd, pfd, &pre_st)) {
        (void)close(pfd);
        return -1;
    }

    char fd_path[32];
    int n = snprintf(fd_path, sizeof fd_path, "/proc/self/fd/%d", pfd);
    if (n <= 0 || (size_t)n >= sizeof fd_path) {
        (void)close(pfd);
        return -1;
    }

    if ((pre_st.st_mode & 0777) != (S_IRUSR | S_IWUSR)) {
        if ((pre_st.st_mode & 0177) != 0 || pre_st.st_size != 0) {
            (void)close(pfd);
            return -1;
        }
        if (!heal_mode) {
            (void)close(pfd);
            if (out_readonly_valid != NULL)
                *out_readonly_valid = true;
            return -1;
        }
        if (chmod(fd_path, (mode_t)0600) != 0 || fstat(pfd, &pre_st) != 0 ||
            !S_ISREG(pre_st.st_mode) || pre_st.st_uid != geteuid() ||
            (pre_st.st_mode & 0777) != (S_IRUSR | S_IWUSR) ||
            !private_nlink_ok(parent_fd, pfd, &pre_st)) {
            (void)close(pfd);
            return -1;
        }
    }

    int fd;
    do {
        fd = open(fd_path, O_RDWR | O_CLOEXEC | O_NONBLOCK | O_NOCTTY);
    } while (fd < 0 && errno == EINTR);
    (void)close(pfd);
    if (fd < 0)
        return -1;

    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_dev != pre_st.st_dev ||
        st.st_ino != pre_st.st_ino || st.st_uid != geteuid() ||
        (st.st_mode & 0777) != (S_IRUSR | S_IWUSR) ||
        !private_nlink_ok(parent_fd, fd, &st) || !clear_nonblock(fd)) {
        (void)close(fd);
        return -1;
    }
    return fd;
}

static int open_and_lock_save_lock(int parent_fd)
{
    bool missing = false;
    int lock_fd = open_lock_pinned(parent_fd, true, &missing, NULL);
    if (lock_fd >= 0) {
        if (flock_nb_ex(lock_fd))
            return lock_fd;
        (void)close(lock_fd);
        return -1;
    }
    if (!missing)
        return -1;

#ifdef O_TMPFILE
    int tmp_fd;
    do {
        tmp_fd = openat(parent_fd, ".", O_TMPFILE | O_RDWR | O_CLOEXEC, (mode_t)0600);
    } while (tmp_fd < 0 && errno == EINTR);
    if (tmp_fd >= 0) {
        if (fchmod(tmp_fd, (mode_t)0600) != 0 || !flock_nb_ex(tmp_fd)) {
            (void)close(tmp_fd);
            return -1;
        }
        int link_err = 0;
        if (link_tmpfile_fd(tmp_fd, parent_fd, lock_name, &link_err) == 0)
            return tmp_fd;
        (void)close(tmp_fd);
        if (link_err == EEXIST) {
            lock_fd = open_lock_pinned(parent_fd, true, NULL, NULL);
            if (lock_fd >= 0 && flock_nb_ex(lock_fd))
                return lock_fd;
            if (lock_fd >= 0)
                (void)close(lock_fd);
            return -1;
        }
    }
#endif

    do {
        lock_fd = openat(parent_fd, lock_name, O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
                         (mode_t)0600);
    } while (lock_fd < 0 && errno == EINTR);
    if (lock_fd >= 0) {
        if (fchmod(lock_fd, (mode_t)0600) == 0 && flock_nb_ex(lock_fd))
            return lock_fd;
        (void)close(lock_fd);
        return -1;
    }
    if (errno == EEXIST) {
        lock_fd = open_lock_pinned(parent_fd, true, NULL, NULL);
        if (lock_fd >= 0 && flock_nb_ex(lock_fd))
            return lock_fd;
        if (lock_fd >= 0)
            (void)close(lock_fd);
    }
    return -1;
}

static bool check_staging_slot(int parent_fd)
{
    struct stat st;
    if (fstatat(parent_fd, staging_name, &st, AT_SYMLINK_NOFOLLOW) != 0)
        return errno == ENOENT;
    return S_ISREG(st.st_mode) && st.st_uid == geteuid() && (st.st_mode & 0177) == 0;
}

static int open_staging_file(int parent_fd)
{
    int fd;
    do {
        fd = openat(parent_fd, staging_name, O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
                    (mode_t)0600);
    } while (fd < 0 && errno == EINTR);
    if (fd >= 0 || errno != EEXIST)
        return fd;

    if (!check_staging_slot(parent_fd) || unlinkat(parent_fd, staging_name, 0) != 0)
        return -1;
    do {
        fd = openat(parent_fd, staging_name, O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
                    (mode_t)0600);
    } while (fd < 0 && errno == EINTR);
    return fd;
}

static bool check_save_lock(int parent_fd)
{
    bool missing = false;
    bool ro_valid = false;
    int lock_fd = open_lock_pinned(parent_fd, false, &missing, &ro_valid);
    if (lock_fd >= 0) {
        (void)close(lock_fd);
        return true;
    }
    return missing || ro_valid;
}

static bool verify_existing_save(int parent_fd, const char *base, enum inq_save_mode expected_mode,
                                 bool require_same_class, uint8_t expected_class,
                                 bool *out_missing, struct stat *out_st,
                                 uint64_t *out_content_hash)
{
    if (out_missing) *out_missing = false;
    if (out_content_hash) *out_content_hash = 0u;
    size_t len;
    bool missing;
    int fd = open_pinned_reg_at(parent_fd, base, O_RDONLY, true, true, &len, &missing);
    if (fd < 0) {
        if (missing && out_missing) *out_missing = true;
        return missing;
    }

    if (out_st && fstat(fd, out_st) != 0) {
        (void)close(fd);
        return false;
    }

    /* Fail-closed: only overwrite a valid same-mode INQS save; preserve unrelated or corrupt files. */
    uint8_t *buf;
    if (!read_fd_bytes(fd, len, &buf))
        return false;
    struct inq_save_meta existing_meta = {0};
    bool ok = decode_payload(buf, len, true, expected_mode, NULL, &existing_meta);
    if (ok && out_content_hash) {
        struct inq_hash64 hash;
        inq_hash64_init(&hash);
        inq_hash64_bytes(&hash, buf, len);
        *out_content_hash = inq_hash64_finish(&hash);
    }
    free(buf);
    return ok && (!require_same_class || existing_meta.player_class == expected_class);
}

static struct inq_save_file_id make_save_file_id(const struct stat *parent_st,
                                                 const struct stat *st, uint64_t content_hash)
{
    return (struct inq_save_file_id){
        .valid = true,
        .parent_dev = (uint64_t)parent_st->st_dev,
        .parent_ino = (uint64_t)parent_st->st_ino,
        .dev = (uint64_t)st->st_dev,
        .ino = (uint64_t)st->st_ino,
        .nlink = (uint64_t)st->st_nlink,
        .size = (uint64_t)st->st_size,
        .file_mode = (uint32_t)st->st_mode,
        .uid = (uint32_t)st->st_uid,
        .mtime_sec = (int64_t)st->st_mtim.tv_sec,
        .mtime_nsec = (int64_t)st->st_mtim.tv_nsec,
        .ctime_sec = (int64_t)st->st_ctim.tv_sec,
        .ctime_nsec = (int64_t)st->st_ctim.tv_nsec,
        .content_hash = content_hash
    };
}

static bool save_file_id_equal(const struct inq_save_file_id *a,
                               const struct inq_save_file_id *b)
{
    return a->valid && b->valid && a->parent_dev == b->parent_dev &&
           a->parent_ino == b->parent_ino && a->dev == b->dev && a->ino == b->ino &&
           a->nlink == b->nlink && a->size == b->size && a->file_mode == b->file_mode &&
           a->uid == b->uid && a->mtime_sec == b->mtime_sec && a->mtime_nsec == b->mtime_nsec &&
           a->ctime_sec == b->ctime_sec && a->ctime_nsec == b->ctime_nsec &&
           a->content_hash == b->content_hash;
}

static bool probe_raced_existing_save(int parent_fd, const struct stat *parent_st,
                                      const char *base, enum inq_save_mode write_mode,
                                      uint8_t write_class, struct inq_save_file_id *out_existing)
{
    bool missing;
    struct stat st;
    uint64_t content_hash;
    if (!verify_existing_save(parent_fd, base, write_mode, false, write_class,
                              &missing, &st, &content_hash) || missing)
        return false;
    if (out_existing)
        *out_existing = make_save_file_id(parent_st, &st, content_hash);
    return true;
}

static char *split_save_path(const char *path, const char **base)
{
    if (!path || !path[0])
        return NULL;
    const char *slash = strrchr(path, '/');
    *base = slash ? slash + 1 : path;
    if (!**base)
        return NULL;

    size_t dir_len = slash && slash != path ? (size_t)(slash - path) : 1u;
    while (dir_len > 1u && path[dir_len - 1u] == '/')
        --dir_len;
    char *parent_path = malloc(dir_len + 1u);
    if (!parent_path)
        return NULL;
    memcpy(parent_path, slash ? path : ".", dir_len);
    parent_path[dir_len] = '\0';
    return parent_path;
}

static bool ascii_iprefix(const char *s, const char *prefix)
{
    while (*prefix != '\0') {
        if (ascii_lower_byte((unsigned char)*s) != ascii_lower_byte((unsigned char)*prefix))
            return false;
        ++s;
        ++prefix;
    }
    return true;
}

static bool valid_save_basename(const char *base)
{
    return strcmp(base, ".") != 0 && strcmp(base, "..") != 0 &&
           !ascii_ieq(base, lock_name) && !ascii_ieq(base, staging_name) &&
           !ascii_iprefix(base, ".inqs.tmp.");
}

static bool is_safe_ancestor(int dir_fd, uid_t euid)
{
    struct stat st;
    return fstat(dir_fd, &st) == 0 && S_ISDIR(st.st_mode) &&
           (st.st_uid == 0 || st.st_uid == euid) &&
           !((st.st_mode & (S_IWGRP | S_IWOTH)) && !(st.st_mode & S_ISVTX));
}

static char *alloc_cwd(void)
{
    for (size_t cap = 256u; cap <= 65536u; cap *= 2u) {
        char *buf = malloc(cap);
        if (!buf)
            return NULL;
        if (getcwd(buf, cap) != NULL)
            return buf;
        int err = errno;
        free(buf);
        if (err != ERANGE)
            return NULL;
    }
    return NULL;
}

static bool walk_parent_components(int *cur_fd_io, uid_t euid, const char *path)
{
    const char *p = path;
    for (;;) {
        while (*p == '/')
            ++p;
        if (*p == '\0')
            break;
        const char *start = p;
        while (*p && *p != '/')
            ++p;
        size_t len = (size_t)(p - start);
        if (len == 1u && start[0] == '.')
            continue;
        char comp[256];
        if ((len == 2u && start[0] == '.' && start[1] == '.') || len >= sizeof comp ||
            !is_safe_ancestor(*cur_fd_io, euid)) {
            (void)close(*cur_fd_io);
            *cur_fd_io = -1;
            return false;
        }
        memcpy(comp, start, len);
        comp[len] = '\0';

        int next_fd;
        do {
            next_fd = openat(*cur_fd_io, comp, O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        } while (next_fd < 0 && errno == EINTR);
        (void)close(*cur_fd_io);
        if (next_fd < 0) {
            *cur_fd_io = -1;
            return false;
        }
        *cur_fd_io = next_fd;
    }
    return true;
}

static int open_private_parent(const char *parent_path, bool require_write)
{
    if (!parent_path || !parent_path[0])
        return -1;

    uid_t euid = geteuid();
    int cur_fd;
    do {
        cur_fd = open("/", O_PATH | O_DIRECTORY | O_CLOEXEC);
    } while (cur_fd < 0 && errno == EINTR);
    if (cur_fd < 0)
        return -1;

    if (parent_path[0] != '/') {
        int dot_fd;
        do {
            dot_fd = open(".", O_PATH | O_DIRECTORY | O_CLOEXEC);
        } while (dot_fd < 0 && errno == EINTR);
        struct stat dot_st;
        bool dot_ok = dot_fd >= 0 && fstat(dot_fd, &dot_st) == 0 && S_ISDIR(dot_st.st_mode);
        if (dot_fd >= 0)
            (void)close(dot_fd);
        if (!dot_ok) {
            (void)close(cur_fd);
            return -1;
        }

        char *cwd = alloc_cwd();
        if (!cwd || cwd[0] != '/') {
            free(cwd);
            (void)close(cur_fd);
            return -1;
        }
        bool cwd_ok = walk_parent_components(&cur_fd, euid, cwd);
        free(cwd);
        if (!cwd_ok)
            return -1;

        struct stat cwd_st;
        if (fstat(cur_fd, &cwd_st) != 0 || !S_ISDIR(cwd_st.st_mode) ||
            cwd_st.st_dev != dot_st.st_dev || cwd_st.st_ino != dot_st.st_ino) {
            (void)close(cur_fd);
            return -1;
        }
    }
    if (!walk_parent_components(&cur_fd, euid, parent_path))
        return -1;

    struct stat cur_st;
    if (fstat(cur_fd, &cur_st) != 0 || !S_ISDIR(cur_st.st_mode) ||
        cur_st.st_uid != euid || (cur_st.st_mode & 0777) != S_IRWXU) {
        (void)close(cur_fd);
        return -1;
    }

    int parent_fd;
    do {
        parent_fd = openat(cur_fd, ".", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    } while (parent_fd < 0 && errno == EINTR);
    (void)close(cur_fd);
    if (parent_fd < 0)
        return -1;

    struct stat st;
    int want_access = require_write ? (R_OK | W_OK | X_OK) : (R_OK | X_OK);
    if (fstat(parent_fd, &st) != 0 || !S_ISDIR(st.st_mode) ||
        st.st_dev != cur_st.st_dev || st.st_ino != cur_st.st_ino ||
        st.st_uid != euid || (st.st_mode & 0777) != S_IRWXU ||
        faccessat(parent_fd, ".", want_access, AT_EACCESS) != 0) {
        (void)close(parent_fd);
        return -1;
    }
    return parent_fd;
}

enum inq_save_read_status inq_world_save_read_private_file_status(
    const char *path, enum inq_save_mode expected_mode,
    struct inq_world_save *out_save, struct inq_save_meta *out_meta)
{
    if (!valid_mode(expected_mode))
        return INQ_SAVE_READ_FAILED;

    const char *base;
    char *parent_path = split_save_path(path, &base);
    if (!parent_path || !valid_save_basename(base)) {
        free(parent_path);
        return INQ_SAVE_READ_FAILED;
    }

    int parent_fd = open_private_parent(parent_path, false);
    free(parent_path);
    if (parent_fd < 0)
        return INQ_SAVE_READ_FAILED;

    size_t len = 0u;
    bool missing = false;
    int fd = open_pinned_reg_at(parent_fd, base, O_RDONLY, true, true, &len, &missing);
    (void)close(parent_fd);
    if (fd < 0)
        return missing ? INQ_SAVE_READ_MISSING : INQ_SAVE_READ_FAILED;

    uint8_t *buf = NULL;
    if (!read_fd_bytes(fd, len, &buf))
        return INQ_SAVE_READ_FAILED;

    bool ok = decode_payload(buf, len, true, expected_mode, out_save, out_meta);
    free(buf);
    return ok ? INQ_SAVE_READ_OK : INQ_SAVE_READ_FAILED;
}

static void fill_probe_cache(struct inq_save_probe_cache *cache,
                             enum inq_save_mode mode, enum inq_save_read_status status,
                             const struct stat *parent_st, const struct stat *st)
{
    if (!cache)
        return;

    *cache = (struct inq_save_probe_cache){
        .valid = true,
        .exists = st != NULL,
        .mode = mode,
        .status = status,
        .parent_dev = (uint64_t)parent_st->st_dev,
        .parent_ino = (uint64_t)parent_st->st_ino
    };
    if (st) {
        cache->dev = (uint64_t)st->st_dev;
        cache->ino = (uint64_t)st->st_ino;
        cache->nlink = (uint64_t)st->st_nlink;
        cache->size = (uint64_t)st->st_size;
        cache->file_mode = (uint32_t)st->st_mode;
        cache->uid = (uint32_t)st->st_uid;
        cache->mtime_sec = (int64_t)st->st_mtim.tv_sec;
        cache->mtime_nsec = (int64_t)st->st_mtim.tv_nsec;
        cache->ctime_sec = (int64_t)st->st_ctim.tv_sec;
        cache->ctime_nsec = (int64_t)st->st_ctim.tv_nsec;
    }
}

enum inq_save_read_status inq_world_save_probe_private_file_cached(
    const char *path, enum inq_save_mode expected_mode,
    struct inq_save_probe_cache *cache)
{
    if (!valid_mode(expected_mode))
        goto failed;

    const char *base;
    char *parent_path = split_save_path(path, &base);
    if (!parent_path || !valid_save_basename(base)) {
        free(parent_path);
        goto failed;
    }

    int parent_fd = open_private_parent(parent_path, false);
    free(parent_path);
    if (parent_fd < 0)
        goto failed;

    struct stat parent_st;
    if (fstat(parent_fd, &parent_st) < 0) {
        (void)close(parent_fd);
        goto failed;
    }

    struct stat st;
    int stat_result = fstatat(parent_fd, base, &st, AT_SYMLINK_NOFOLLOW);
    if (stat_result < 0 && errno == ENOENT) {
        (void)close(parent_fd);
        goto missing_file;
    }
    if (stat_result < 0 || !S_ISREG(st.st_mode) || st.st_uid != geteuid() ||
        (st.st_mode & 0777) != (S_IRUSR | S_IWUSR) ||
        st.st_size < (intmax_t)HEADER_BYTES ||
        (uintmax_t)st.st_size > INQ_SAVE_MAX_FILE_BYTES) {
        (void)close(parent_fd);
        goto failed;
    }

    if (cache && cache->valid && cache->exists && cache->mode == expected_mode &&
        st.st_nlink <= 1 &&
        cache->parent_dev == (uint64_t)parent_st.st_dev &&
        cache->parent_ino == (uint64_t)parent_st.st_ino &&
        cache->dev == (uint64_t)st.st_dev && cache->ino == (uint64_t)st.st_ino &&
        cache->nlink == (uint64_t)st.st_nlink && cache->size == (uint64_t)st.st_size &&
        cache->file_mode == (uint32_t)st.st_mode && cache->uid == (uint32_t)st.st_uid &&
        cache->mtime_sec == (int64_t)st.st_mtim.tv_sec &&
        cache->mtime_nsec == (int64_t)st.st_mtim.tv_nsec &&
        cache->ctime_sec == (int64_t)st.st_ctim.tv_sec &&
        cache->ctime_nsec == (int64_t)st.st_ctim.tv_nsec) {
        (void)close(parent_fd);
        return cache->status;
    }

    size_t len = 0u;
    bool missing = false;
    int fd = open_pinned_reg_at(parent_fd, base, O_RDONLY, true, true, &len, &missing);
    (void)close(parent_fd);
    if (fd < 0) {
        if (missing)
            goto missing_file;
        goto failed;
    }

    struct stat pinned_st;
    if (fstat(fd, &pinned_st) < 0) {
        (void)close(fd);
        goto failed;
    }

    uint8_t *buf = NULL;
    if (!read_fd_bytes(fd, len, &buf))
        goto failed;

    bool ok = decode_payload(buf, len, true, expected_mode, NULL, NULL);
    free(buf);
    enum inq_save_read_status status = ok ? INQ_SAVE_READ_OK : INQ_SAVE_READ_FAILED;
    fill_probe_cache(cache, expected_mode, status, &parent_st, &pinned_st);
    return status;

missing_file:
    fill_probe_cache(cache, expected_mode, INQ_SAVE_READ_MISSING, &parent_st, NULL);
    return INQ_SAVE_READ_MISSING;

failed:
    if (cache)
        cache->valid = false;
    return INQ_SAVE_READ_FAILED;
}

static bool procfs_reopen_available(int dir_fd)
{
    struct stat dir_st;
    if (fstat(dir_fd, &dir_st) != 0 || !S_ISDIR(dir_st.st_mode))
        return false;

    char fd_path[32];
    int n = snprintf(fd_path, sizeof fd_path, "/proc/self/fd/%d", dir_fd);
    if (n <= 0 || (size_t)n >= sizeof fd_path)
        return false;

    int probe;
    do {
        probe = open(fd_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    } while (probe < 0 && errno == EINTR);
    if (probe < 0)
        return false;

    struct stat probe_st;
    bool ok = fstat(probe, &probe_st) == 0 && S_ISDIR(probe_st.st_mode) &&
              probe_st.st_dev == dir_st.st_dev && probe_st.st_ino == dir_st.st_ino;
    (void)close(probe);
    return ok;
}

static bool try_procfs_probe_dir(const char *path)
{
    int fd;
    do {
        fd = open(path, O_PATH | O_DIRECTORY | O_CLOEXEC);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0)
        return false;
    bool ok = procfs_reopen_available(fd);
    (void)close(fd);
    return ok;
}

bool inq_world_save_disk_supported(void)
{
    static const char *const probe_dirs[] = { "/", ".", "/proc/self/fd" };
    for (size_t i = 0u; i < sizeof probe_dirs / sizeof probe_dirs[0]; ++i) {
        if (try_procfs_probe_dir(probe_dirs[i]))
            return true;
    }
    return false;
}

bool inq_world_save_check_path_ex(const char *path, enum inq_save_mode mode,
                                 bool require_same_class, uint8_t player_class,
                                 char *err_buf, size_t err_cap)
{
    const char *err = NULL;
    const char *base;
    char *parent_path = NULL;
    if (!valid_mode(mode)) {
        err = "invalid save mode";
    } else if (player_class > 2u) {
        err = "invalid player class";
    } else if (!(parent_path = split_save_path(path, &base)) || !valid_save_basename(base)) {
        err = "invalid or reserved save path";
    } else {
        int parent_fd = open_private_parent(parent_path, true);
        if (parent_fd < 0) {
            err = "save directory must be an existing user-owned 0700 dir with safe non-symlink ancestors";
        } else {
            if (!procfs_reopen_available(parent_fd))
                err = "procfs (/proc/self/fd) is required for safe save I/O";
            else if (!check_save_lock(parent_fd))
                err = "existing lock file must be a user-owned 0600 regular file";
            else if (!check_staging_slot(parent_fd))
                err = "existing staging file .inqs.tmp must be a user-owned private regular file";
            else if (!verify_existing_save(parent_fd, base, mode, require_same_class, player_class,
                                           NULL, NULL, NULL))
                err = require_same_class
                    ? "existing file is not a valid private (0600) save for this mode and class"
                    : "existing file is not a valid private (0600) save for this mode";
            (void)close(parent_fd);
        }
    }
    free(parent_path);
    if (err_buf && err_cap > 0)
        (void)snprintf(err_buf, err_cap, "%s", err ? err : "");
    return err == NULL;
}

enum inq_save_write_status inq_world_save_write_file_ex(const char *path,
                                                        const struct inq_world_save *save,
                                                        const struct inq_save_meta *meta,
                                                        bool allow_overwrite,
                                                        const struct inq_save_file_id *expected_existing,
                                                        struct inq_save_file_id *out_existing)
{
    bool has_expected = expected_existing != NULL;
    struct inq_save_file_id expected_copy = {0};
    if (has_expected)
        expected_copy = *expected_existing;
    if (out_existing)
        *out_existing = (struct inq_save_file_id){0};
    if (has_expected && (!allow_overwrite || !expected_copy.valid))
        return INQ_SAVE_WRITE_FAILED;

    const char *base;
    char *parent_path = split_save_path(path, &base);
    if (!parent_path || !valid_save_basename(base)) {
        free(parent_path);
        return INQ_SAVE_WRITE_FAILED;
    }

    uint8_t *buf;
    size_t len;
    if (!inq_world_save_encode(save, meta, &buf, &len)) {
        free(parent_path);
        return INQ_SAVE_WRITE_FAILED;
    }
    enum inq_save_mode write_mode = meta ? meta->mode : INQ_SAVE_MODE_CLASSIC;
    uint8_t write_class = save->player_class;

    int parent_fd = open_private_parent(parent_path, true);
    int lock_fd = -1;
    free(parent_path);
    if (parent_fd < 0) {
        free(buf);
        return INQ_SAVE_WRITE_FAILED;
    }

    if (!procfs_reopen_available(parent_fd))
        goto failed;
    lock_fd = open_and_lock_save_lock(parent_fd);
    if (lock_fd < 0)
        goto failed;
    struct stat parent_st;
    if (fstat(parent_fd, &parent_st) != 0)
        goto failed;

    bool require_same_class = allow_overwrite && !has_expected;
    bool target_missing = false;
    struct stat existing_st = {0};
    uint64_t existing_hash;
    if (!verify_existing_save(parent_fd, base, write_mode, require_same_class, write_class,
                              &target_missing, &existing_st, &existing_hash))
        goto failed;
    if (!target_missing) {
        struct inq_save_file_id live_id = make_save_file_id(&parent_st, &existing_st, existing_hash);
        if (!allow_overwrite ||
            (has_expected && !save_file_id_equal(&live_id, &expected_copy))) {
            if (out_existing)
                *out_existing = live_id;
            goto exists;
        }
    }
    if (!check_staging_slot(parent_fd))
        goto failed;

#ifdef O_TMPFILE
    if (target_missing) {
        int tmp_fd;
        do {
            tmp_fd = openat(parent_fd, ".", O_TMPFILE | O_RDWR | O_CLOEXEC, (mode_t)0600);
        } while (tmp_fd < 0 && errno == EINTR);
        if (tmp_fd >= 0) {
            bool ready = fchmod(tmp_fd, (mode_t)0600) == 0 &&
                         write_exact(tmp_fd, buf, len) && sync_fd(tmp_fd);
            if (!ready) {
                (void)close(tmp_fd);
                goto failed;
            }
            int link_err = 0;
            if (link_tmpfile_fd(tmp_fd, parent_fd, base, &link_err) == 0) {
                bool synced = sync_fd(parent_fd);
                if (close(tmp_fd) != 0)
                    synced = false;
                if (close(lock_fd) != 0)
                    synced = false;
                if (close(parent_fd) != 0)
                    synced = false;
                free(buf);
                return synced ? INQ_SAVE_WRITE_OK : INQ_SAVE_WRITE_UNSYNCED;
            }
            (void)close(tmp_fd);
            if (link_err == EEXIST) {
                if ((!allow_overwrite || has_expected) &&
                    probe_raced_existing_save(parent_fd, &parent_st, base, write_mode,
                                              write_class, out_existing))
                    goto exists;
                goto failed;
            }
            if (link_err != EOPNOTSUPP && link_err != EXDEV &&
                link_err != EINVAL && link_err != ENOSYS &&
                link_err != EPERM && link_err != EACCES && link_err != ENOENT) {
                (void)close(lock_fd);
                (void)close(parent_fd);
                free(buf);
                return INQ_SAVE_WRITE_UNKNOWN;
            }
        }
    }
#endif

    int tmp_fd = open_staging_file(parent_fd);
    if (tmp_fd < 0)
        goto failed;

    bool ready = fchmod(tmp_fd, (mode_t)0600) == 0 && write_exact(tmp_fd, buf, len) && sync_fd(tmp_fd);
    struct stat tmp_st;
    bool staging_matches = fstat(tmp_fd, &tmp_st) == 0 &&
                           entry_matches(parent_fd, staging_name, &tmp_st);
    if (!ready || !staging_matches) {
        if (staging_matches)
            (void)unlinkat(parent_fd, staging_name, 0);
        (void)close(tmp_fd);
        goto failed;
    }

    /* 0700 excludes other users and .inqs.lock serializes cooperating writers.
     * No-replace publication protects initial creation against racing files. Linux/POSIX
     * lacks atomic inode-CAS overwrite against uncooperative same-UID writers, so
     * callers must keep the 0700 save directory dedicated to cooperating writers. */
    bool staging_unlinked = true;
    if (target_missing) {
        int pub_err = 0;
        if (!publish_noreplace(parent_fd, staging_name, base, &tmp_st, &staging_unlinked,
                               &pub_err)) {
            (void)close(tmp_fd);
            if (pub_err == EEXIST) {
                if ((!allow_overwrite || has_expected) &&
                    probe_raced_existing_save(parent_fd, &parent_st, base, write_mode,
                                              write_class, out_existing))
                    goto exists;
                goto failed;
            }
            (void)close(lock_fd);
            (void)close(parent_fd);
            free(buf);
            return INQ_SAVE_WRITE_UNKNOWN;
        }
    } else if (!entry_matches(parent_fd, base, &existing_st)) {
        if (entry_matches(parent_fd, staging_name, &tmp_st))
            (void)unlinkat(parent_fd, staging_name, 0);
        (void)close(tmp_fd);
        goto failed;
    } else if (renameat(parent_fd, staging_name, parent_fd, base) != 0) {
        if (entry_matches(parent_fd, staging_name, &tmp_st))
            (void)unlinkat(parent_fd, staging_name, 0);
        (void)close(tmp_fd);
        (void)close(lock_fd);
        (void)close(parent_fd);
        free(buf);
        return INQ_SAVE_WRITE_UNKNOWN;
    }

    bool synced = sync_fd(parent_fd);
    if (close(tmp_fd) != 0)
        synced = false;
    if (close(lock_fd) != 0)
        synced = false;
    if (close(parent_fd) != 0)
        synced = false;
    free(buf);
    return (synced && staging_unlinked) ? INQ_SAVE_WRITE_OK : INQ_SAVE_WRITE_UNSYNCED;

exists:
    (void)close(lock_fd);
    (void)close(parent_fd);
    free(buf);
    return INQ_SAVE_WRITE_EXISTS;

failed:
    if (lock_fd >= 0)
        (void)close(lock_fd);
    (void)close(parent_fd);
    free(buf);
    return INQ_SAVE_WRITE_FAILED;
}
#else
bool inq_world_save_disk_supported(void) { return false; }

enum inq_save_read_status inq_world_save_read_private_file_status(
    const char *path, enum inq_save_mode expected_mode,
    struct inq_world_save *out_save, struct inq_save_meta *out_meta)
{
    (void)path;
    (void)expected_mode;
    (void)out_save;
    (void)out_meta;
    return INQ_SAVE_READ_FAILED;
}

enum inq_save_read_status inq_world_save_probe_private_file_cached(
    const char *path, enum inq_save_mode expected_mode,
    struct inq_save_probe_cache *cache)
{
    (void)path;
    (void)expected_mode;
    if (cache)
        cache->valid = false;
    return INQ_SAVE_READ_FAILED;
}

bool inq_world_save_read_file(const char *path, enum inq_save_mode expected_mode,
                              struct inq_world_save *out_save, struct inq_save_meta *out_meta)
{
    (void)path;
    (void)expected_mode;
    (void)out_save;
    (void)out_meta;
    return false;
}

bool inq_world_save_read_meta(const char *path, struct inq_save_meta *out_meta)
{
    (void)path;
    (void)out_meta;
    return false;
}

bool inq_world_save_check_path_ex(const char *path, enum inq_save_mode mode,
                                 bool require_same_class, uint8_t player_class,
                                 char *err_buf, size_t err_cap)
{
    (void)path;
    (void)mode;
    (void)require_same_class;
    (void)player_class;
    if (err_buf && err_cap > 0)
        (void)snprintf(err_buf, err_cap, "disk save I/O requires Linux with O_PATH");
    return false;
}

enum inq_save_write_status inq_world_save_write_file_ex(const char *path,
                                                        const struct inq_world_save *save,
                                                        const struct inq_save_meta *meta,
                                                        bool allow_overwrite,
                                                        const struct inq_save_file_id *expected_existing,
                                                        struct inq_save_file_id *out_existing)
{
    (void)path;
    (void)save;
    (void)meta;
    (void)allow_overwrite;
    (void)expected_existing;
    if (out_existing)
        *out_existing = (struct inq_save_file_id){0};
    return INQ_SAVE_WRITE_FAILED;
}
#endif

bool inq_world_save_check_path(const char *path, enum inq_save_mode mode,
                              uint8_t player_class,
                              char *err_buf, size_t err_cap)
{
    return inq_world_save_check_path_ex(path, mode, true, player_class, err_buf, err_cap);
}

enum inq_save_write_status inq_world_save_write_file(const char *path,
                                                     const struct inq_world_save *save,
                                                     const struct inq_save_meta *meta)
{
    return inq_world_save_write_file_ex(path, save, meta, true, NULL, NULL);
}
