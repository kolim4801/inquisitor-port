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
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <sys/file.h>
#include <sys/inotify.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#endif

#include "core/core.h"

enum {
    HEADER_BYTES = 32,
    SAVE_FORMAT_V1 = 1u,
    SAVE_FORMAT_V2 = 2u,
    SAVE_FORMAT_V3 = 3u,
    EQUIP_COUNT_V12 = 9u,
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

static void wire_fixed_tables(struct wire *w, struct inq_world_save *s, uint32_t version)
{
    size_t equip_count = version < SAVE_FORMAT_V3 ? EQUIP_COUNT_V12 : INQ_EQUIP_COUNT;
    if (version < SAVE_FORMAT_V3)
        memset(s->equip[INQ_EQUIP_RING2], 0, sizeof s->equip[INQ_EQUIP_RING2]);
    for (size_t i = 0; i < equip_count; ++i)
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
    wire_fixed_tables(w, s, version);
    wire_dynamic_tables(w, s);
    if (!w->ok)
        return;
    if (version < INQ_SAVE_FORMAT_VERSION) {
        memcpy(s->weapon_set_equip[0], &s->equip[INQ_EQUIP_WEAPON],
               sizeof s->weapon_set_equip[0]);
        for (size_t i = 0; i < s->inventory_count; ++i)
            s->inventory[i].bag_x = s->inventory[i].bag_y = -1;
        return;
    }

    U8(s->active_weapon_set);
    for (size_t i = 0; i < 3u; ++i) {
        for (size_t j = 0; j < 2u; ++j) {
            STRING(s->weapon_set_equip[i][j]);
            I32(s->weapon_set_dur[i][j]);
            I32(s->weapon_set_max_dur[i][j]);
        }
    }
    for (size_t i = 0; i < 5u; ++i)
        STRING(s->quick_belt[i]);
    for (size_t i = 0; w->ok && i < s->inventory_count; ++i) {
        struct inq_world_inv_item *item = &s->inventory[i];
        if (w->input) {
            uint64_t x = get_uint(w, 1), y = get_uint(w, 1);
            if ((x != UINT8_MAX && x >= 8u) || (y != UINT8_MAX && y >= 11u))
                w->ok = false;
            else {
                item->bag_x = x == UINT8_MAX ? -1 : (int8_t)x;
                item->bag_y = y == UINT8_MAX ? -1 : (int8_t)y;
            }
        } else {
            put_uint(w, (uint8_t)item->bag_x, 1);
            put_uint(w, (uint8_t)item->bag_y, 1);
        }
    }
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

    if (s->inventory_count > INQ_WORLD_MAX_INVENTORY || s->active_weapon_set >= 3u)
        return false;
    for (size_t i = 0; i < 3u; ++i) {
        for (size_t j = 0; j < 2u; ++j) {
            if (!has_nul(s->weapon_set_equip[i][j], sizeof s->weapon_set_equip[i][j]) ||
                s->weapon_set_dur[i][j] < 0 || s->weapon_set_max_dur[i][j] < 0 ||
                s->weapon_set_dur[i][j] > s->weapon_set_max_dur[i][j] ||
                (s->weapon_set_equip[i][j][0] == '\0' &&
                 (s->weapon_set_dur[i][j] != 0 || s->weapon_set_max_dur[i][j] != 0)))
                return false;
        }
    }
    for (size_t i = 0; i < 5u; ++i)
        if (!has_nul(s->quick_belt[i], sizeof s->quick_belt[i])) return false;
    for (size_t i = 0; i < s->inventory_count; ++i) {
        const struct inq_world_inv_item *item = &s->inventory[i];
        if (!has_nul(item->item_id, sizeof item->item_id) ||
            item->item_id[0] == '\0' || item->count == 0u ||
            item->bag_x < -1 || item->bag_x >= 8 || item->bag_y < -1 || item->bag_y >= 11)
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
    if (!w.ok || (version != SAVE_FORMAT_V1 && version != SAVE_FORMAT_V2 &&
                  version != SAVE_FORMAT_V3 && version != INQ_SAVE_FORMAT_VERSION) ||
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

static bool decode_payload_ex(const uint8_t *buf, size_t len, bool check_mode,
                              enum inq_save_mode expected_mode, bool has_prehashed,
                              uint64_t prehashed_checksum, struct inq_world_save *out_save,
                              struct inq_save_meta *out_meta)
{
    struct save_header header;
    if (!parse_header(buf, len, &header) || (check_mode && header.mode != expected_mode))
        return false;

    uint64_t checksum = has_prehashed ? prehashed_checksum : save_hash(buf, header.payload_bytes);
    if (checksum != header.checksum)
        return false;

    const uint8_t *payload = buf + HEADER_BYTES;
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

static bool decode_payload(const uint8_t *buf, size_t len, bool check_mode,
                           enum inq_save_mode expected_mode, struct inq_world_save *out_save,
                           struct inq_save_meta *out_meta)
{
    return decode_payload_ex(buf, len, check_mode, expected_mode, false, 0u, out_save, out_meta);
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

enum inq_save_read_status inq_world_save_read_private_file_status(
    const char *path, enum inq_save_mode expected_mode,
    struct inq_world_save *out_save, struct inq_save_meta *out_meta)
{
    return inq_world_save_read_private_file_id_status(path, expected_mode, NULL,
                                                     out_save, out_meta);
}

static void hash_slot_string(struct inq_hash64 *hash, const char *value, size_t capacity)
{
    const char *end = memchr(value, '\0', capacity);
    inq_hash64_bytes(hash, value, end ? (size_t)(end - value) + 1u : capacity);
}

void inq_world_save_slot_hash_entry(struct inq_hash64 *hash,
                                    const struct inq_save_slot_entry *slot)
{
    hash_slot_string(hash, slot->filename, sizeof slot->filename);
    inq_hash64_u64_le(hash, (uint64_t)slot->meta.saved_unix_sec);
    inq_hash64_u64_le(hash, slot->meta.tick);
    inq_hash64_u32_le(hash, (uint32_t)slot->meta.level);
    inq_hash64_u32_le(hash, slot->meta.player_class);
    hash_slot_string(hash, slot->meta.label, sizeof slot->meta.label);
    hash_slot_string(hash, slot->meta.level_name, sizeof slot->meta.level_name);
    inq_hash64_u64_le(hash, slot->id.ino);
    inq_hash64_u64_le(hash, slot->id.content_hash);
}

uint64_t inq_world_save_slots_hash(const struct inq_save_slot_entry *slots, size_t count)
{
    struct inq_hash64 h;
    inq_hash64_init(&h);
    inq_hash64_u64_le(&h, (uint64_t)count);
    for (size_t i = 0u; i < count; ++i)
        inq_world_save_slot_hash_entry(&h, &slots[i]);
    return inq_hash64_finish(&h);
}

#if defined(__linux__) && defined(O_PATH)
static const char lock_name[] = ".inqs.lock";
static const char staging_name[] = ".inqs.tmp";

static bool clear_nonblock(int fd)
{
    int flags = fcntl(fd, F_GETFL);
    return flags >= 0 && fcntl(fd, F_SETFL, flags & ~O_NONBLOCK) == 0;
}

static bool staging_aliases_inode(int dir_fd, const struct stat *st)
{
    if (dir_fd == AT_FDCWD)
        return false;
    struct stat ent_st;
    return fstatat(dir_fd, staging_name, &ent_st, AT_SYMLINK_NOFOLLOW) == 0 &&
           S_ISREG(ent_st.st_mode) && ent_st.st_dev == st->st_dev &&
           ent_st.st_ino == st->st_ino;
}

static bool private_nlink_ok(int dir_fd, int pin_fd, const struct stat *st)
{
    struct stat cur_st;
    return st->st_nlink <= 1 ||
           (dir_fd != AT_FDCWD && st->st_nlink == 2 &&
            (staging_aliases_inode(dir_fd, st) ||
             (fstat(pin_fd, &cur_st) == 0 && S_ISREG(cur_st.st_mode) &&
              cur_st.st_dev == st->st_dev && cur_st.st_ino == st->st_ino &&
              cur_st.st_nlink <= 1)));
}

static bool is_fatal_scan_errno(int err)
{
    return err == EMFILE || err == ENFILE || err == ENOMEM || err == EIO || err == ESTALE;
}

static bool procfs_reopen_available(int dir_fd);

/*
 * Pin the target with O_PATH | O_NOFOLLOW and verify S_ISREG before opening
 * via /proc/self/fd/<pfd>. Linux 6.x has no O_REGULAR open flag, so failing
 * closed when procfs is unavailable is intentional: re-traversing path after
 * fstat would allow a concurrent swap to open a device node.
 */
static int open_pinned_reg_at_ex(int dir_fd, const char *path, int access_flags,
                                 bool require_owner_0600, bool check_save_size,
                                 size_t *out_len, struct stat *out_st, bool *out_missing,
                                 int *out_io_err,
                                 struct stat *out_rejected_st, bool *out_has_rejected_st)
{
    if (out_io_err)
        *out_io_err = 0;
    if (out_missing)
        *out_missing = false;
    if (out_has_rejected_st)
        *out_has_rejected_st = false;

    int pfd;
    do {
        pfd = openat(dir_fd, path, O_PATH | O_NOFOLLOW | O_CLOEXEC);
    } while (pfd < 0 && errno == EINTR);
    if (pfd < 0) {
        int err = errno;
        if (out_io_err && err != ENOENT && err != ELOOP && err != ENAMETOOLONG)
            *out_io_err = err ? err : EIO;
        if (err == ENOENT && out_missing)
            *out_missing = true;
        return -1;
    }

    struct stat pre_st;
    if (fstat(pfd, &pre_st) != 0) {
        int err = errno;
        if (out_io_err)
            *out_io_err = err ? err : EIO;
        (void)close(pfd);
        return -1;
    }
    if (!S_ISREG(pre_st.st_mode) ||
        (require_owner_0600 &&
         (pre_st.st_uid != geteuid() || (pre_st.st_mode & 0777) != (S_IRUSR | S_IWUSR) ||
          !private_nlink_ok(dir_fd, pfd, &pre_st))) ||
        (check_save_size && (pre_st.st_size < HEADER_BYTES ||
                             (uintmax_t)pre_st.st_size > INQ_SAVE_MAX_FILE_BYTES))) {
        if (out_rejected_st && out_has_rejected_st) {
            *out_rejected_st = pre_st;
            *out_has_rejected_st = true;
        }
        (void)close(pfd);
        return -1;
    }

    char fd_path[32];
    int n = snprintf(fd_path, sizeof fd_path, "/proc/self/fd/%d", pfd);
    if (n <= 0 || (size_t)n >= sizeof fd_path) {
        if (out_io_err)
            *out_io_err = EIO;
        (void)close(pfd);
        return -1;
    }
    int fd;
    do {
        fd = open(fd_path, access_flags | O_CLOEXEC | O_NONBLOCK | O_NOCTTY);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        int open_err = errno;
        (void)close(pfd);
        if (out_io_err &&
            (is_fatal_scan_errno(open_err) || open_err == ENOENT || open_err == ENOTDIR ||
             (dir_fd >= 0 && !procfs_reopen_available(dir_fd))))
            *out_io_err = open_err ? open_err : EIO;
        return -1;
    }
    (void)close(pfd);

    struct stat st;
    if (fstat(fd, &st) != 0) {
        int err = errno;
        if (out_io_err)
            *out_io_err = err ? err : EIO;
        (void)close(fd);
        return -1;
    }
    if (st.st_dev != pre_st.st_dev || st.st_ino != pre_st.st_ino) {
        (void)close(fd);
        return -1;
    }
    if (!S_ISREG(st.st_mode) ||
        (require_owner_0600 &&
         (st.st_uid != geteuid() || (st.st_mode & 0777) != (S_IRUSR | S_IWUSR) ||
          !private_nlink_ok(dir_fd, fd, &st))) ||
        (check_save_size && (st.st_size < HEADER_BYTES ||
                             (uintmax_t)st.st_size > INQ_SAVE_MAX_FILE_BYTES))) {
        if (out_rejected_st && out_has_rejected_st) {
            *out_rejected_st = st;
            *out_has_rejected_st = true;
        }
        (void)close(fd);
        return -1;
    }
    if (!clear_nonblock(fd)) {
        int fc_err = errno;
        if (out_io_err)
            *out_io_err = fc_err ? fc_err : EIO;
        (void)close(fd);
        return -1;
    }

    if (out_len)
        *out_len = (size_t)st.st_size;
    if (out_st)
        *out_st = st;
    return fd;
}

static int open_pinned_reg_at(int dir_fd, const char *path, int access_flags,
                              bool require_owner_0600, bool check_save_size,
                              size_t *out_len, struct stat *out_st, bool *out_missing)
{
    return open_pinned_reg_at_ex(dir_fd, path, access_flags, require_owner_0600,
                                 check_save_size, out_len, out_st, out_missing, NULL, NULL, NULL);
}

static int open_save(const char *path, size_t *len)
{
    if (!path || !path[0])
        return -1;
    return open_pinned_reg_at(AT_FDCWD, path, O_RDONLY, false, true, len, NULL, NULL);
}

static ssize_t read_retry(int fd, uint8_t *buf, size_t len)
{
    ssize_t got;
    do {
        got = read(fd, buf, len);
    } while (got < 0 && errno == EINTR);
    return got;
}

static bool read_exact(int fd, uint8_t *buf, size_t len, int *out_read_err)
{
    while (len) {
        ssize_t got = read_retry(fd, buf, len);
        if (got < 0)
            *out_read_err = errno ? errno : EIO;
        if (got <= 0)
            return false;
        buf += (size_t)got;
        len -= (size_t)got;
    }
    return true;
}

static bool at_eof(int fd, int *out_read_err)
{
    uint8_t extra;
    ssize_t got = read_retry(fd, &extra, sizeof extra);
    if (got < 0)
        *out_read_err = errno ? errno : EIO;
    return got == 0;
}

static bool read_fd_bytes_ex(int fd, size_t len, uint8_t **out_buf, int *out_io_err)
{
    if (out_io_err)
        *out_io_err = 0;
    uint8_t *buf = malloc(len);
    if (!buf) {
        (void)close(fd);
        errno = ENOMEM;
        if (out_io_err)
            *out_io_err = ENOMEM;
        return false;
    }
    int io_err = 0;
    bool ok = read_exact(fd, buf, len, &io_err) && at_eof(fd, &io_err);
    if (close(fd) != 0) {
        if (io_err == 0)
            io_err = errno ? errno : EIO;
        ok = false;
    }
    if (!ok) {
        free(buf);
        if (out_io_err)
            *out_io_err = io_err;
        return false;
    }

    *out_buf = buf;
    return true;
}

static bool read_fd_bytes(int fd, size_t len, uint8_t **out_buf)
{
    return read_fd_bytes_ex(fd, len, out_buf, NULL);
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
    int fd = open_pinned_reg_at(parent_fd, base, O_RDONLY, true, true, &len, out_st, &missing);
    if (fd < 0) {
        if (missing && out_missing) *out_missing = true;
        return missing;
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

static bool entry_matches_file_id(int parent_fd, const struct stat *parent_st,
                                  const char *name, uint64_t content_hash,
                                  const struct inq_save_file_id *expected)
{
    struct stat st;
    if (fstatat(parent_fd, name, &st, AT_SYMLINK_NOFOLLOW) != 0)
        return false;
    struct inq_save_file_id live_id = make_save_file_id(parent_st, &st, content_hash);
    return save_file_id_equal(&live_id, expected);
}

static bool entry_matches_for_overwrite(int parent_fd, const char *name,
                                        const struct stat *existing_st,
                                        bool dropped_staging_alias)
{
    struct stat st;
    if (fstatat(parent_fd, name, &st, AT_SYMLINK_NOFOLLOW) != 0)
        return false;
    if (st.st_dev != existing_st->st_dev || st.st_ino != existing_st->st_ino ||
        st.st_size != existing_st->st_size || st.st_mode != existing_st->st_mode ||
        st.st_uid != existing_st->st_uid ||
        st.st_mtim.tv_sec != existing_st->st_mtim.tv_sec ||
        st.st_mtim.tv_nsec != existing_st->st_mtim.tv_nsec)
        return false;
    if (dropped_staging_alias)
        return st.st_nlink == 1;
    return st.st_nlink == existing_st->st_nlink &&
           st.st_ctim.tv_sec == existing_st->st_ctim.tv_sec &&
           st.st_ctim.tv_nsec == existing_st->st_ctim.tv_nsec;
}

static bool save_meta_equal(const struct inq_save_meta *a, const struct inq_save_meta *b)
{
    return a->mode == b->mode && a->saved_unix_sec == b->saved_unix_sec &&
           a->player_class == b->player_class && a->lang == b->lang &&
           a->level == b->level && a->hp == b->hp && a->max_hp == b->max_hp &&
           a->gold == b->gold && a->tick == b->tick &&
           strncmp(a->label, b->label, sizeof a->label) == 0 &&
           strncmp(a->level_name, b->level_name, sizeof a->level_name) == 0;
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

static bool set_created_dir_mode(int fd, uid_t euid, struct stat *out_st)
{
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != euid ||
        (st.st_mode & 0077) != 0)
        return false;

    char fd_path[32];
    int n = snprintf(fd_path, sizeof fd_path, "/proc/self/fd/%d", fd);
    if (n <= 0 || (size_t)n >= sizeof fd_path)
        return false;
    int rw_fd;
    do {
        rw_fd = open(fd_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    } while (rw_fd < 0 && errno == EINTR);
    if (rw_fd < 0 && errno == EACCES) {
        /* An all-masking umask can prevent even the owner from reopening it.
         * Restore access through the pinned path without changing the umask. */
        struct stat proc_st;
        if (stat(fd_path, &proc_st) != 0 || !S_ISDIR(proc_st.st_mode) ||
            proc_st.st_dev != st.st_dev || proc_st.st_ino != st.st_ino ||
            proc_st.st_uid != euid || (proc_st.st_mode & 0077) != 0)
            return false;
        if (chmod(fd_path, (mode_t)0700) != 0)
            return false;
        do {
            rw_fd = open(fd_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        } while (rw_fd < 0 && errno == EINTR);
    }
    if (rw_fd < 0)
        return false;
    struct stat rw_st;
    bool ok = fstat(rw_fd, &rw_st) == 0 && S_ISDIR(rw_st.st_mode) &&
              rw_st.st_dev == st.st_dev && rw_st.st_ino == st.st_ino &&
              rw_st.st_uid == euid && fchmod(rw_fd, (mode_t)0700) == 0 &&
              sync_fd(rw_fd) && fstat(rw_fd, &rw_st) == 0 &&
              S_ISDIR(rw_st.st_mode) && (rw_st.st_mode & 0777) == S_IRWXU;
    (void)close(rw_fd);
    if (ok && out_st)
        *out_st = rw_st;
    return ok;
}

static bool random_u64(uint64_t *out)
{
    unsigned char bytes[sizeof *out];
    size_t filled = 0u;
    while (filled < sizeof bytes) {
        ssize_t got = getrandom(bytes + filled, sizeof bytes - filled, 0u);
        if (got < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        if (got == 0)
            return false;
        filled += (size_t)got;
    }
    uint64_t val = 0u;
    for (size_t i = 0u; i < sizeof bytes; ++i)
        val = (val << 8) | (uint64_t)bytes[i];
    *out = val;
    return true;
}

bool inq_world_save_make_unique_slot_name(char *out_name, size_t out_cap)
{
    uint64_t salt;
    if (!out_name || out_cap == 0u || !random_u64(&salt))
        return false;
    int n = snprintf(out_name, out_cap, "save_u%016" PRIx64 ".inqs", salt);
    return n > 0 && (size_t)n < out_cap;
}

static bool make_unique_temp_name(const char *prefix, unsigned attempt, char *buf, size_t cap)
{
    uint64_t salt = 0u;
    if (!random_u64(&salt))
        return false;
    int n = snprintf(buf, cap, "%s%jd.%016" PRIx64 ".%u",
                     prefix, (intmax_t)getpid(), salt, attempt);
    return n > 0 && (size_t)n < cap;
}

static int open_pinned_dir_at(int dir_fd, const char *name)
{
    int fd;
    do {
        fd = openat(dir_fd, name, O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    } while (fd < 0 && errno == EINTR);
    return fd;
}

static int renameat2_noreplace(int olddirfd, const char *oldpath,
                              int newdirfd, const char *newpath)
{
#if defined(SYS_renameat2)
    enum { INQ_RENAME_NOREPLACE = 1u };
    return (int)syscall(SYS_renameat2, olddirfd, oldpath, newdirfd, newpath,
                        (unsigned int)INQ_RENAME_NOREPLACE);
#else
    (void)olddirfd;
    (void)oldpath;
    (void)newdirfd;
    (void)newpath;
    errno = ENOSYS;
    return -1;
#endif
}

static bool sync_parent_dir_path_fd(int cur_fd)
{
    char fd_path[32];
    int n = snprintf(fd_path, sizeof fd_path, "/proc/self/fd/%d", cur_fd);
    if (n <= 0 || (size_t)n >= sizeof fd_path)
        return false;
    int sync_h;
    do {
        sync_h = open(fd_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    } while (sync_h < 0 && errno == EINTR);
    if (sync_h < 0)
        return false;

    bool synced = sync_fd(sync_h);
    if (close(sync_h) != 0)
        return false;
    return synced;
}

static int create_private_dir_at(int cur_fd, const char *comp, uid_t euid)
{
    if (!procfs_reopen_available(cur_fd))
        return -1;

    int fd_a = fcntl(cur_fd, F_DUPFD_CLOEXEC, 0);
    int fd_b = (fd_a >= 0) ? fcntl(cur_fd, F_DUPFD_CLOEXEC, 0) : -1;
    if (fd_b >= 0)
        (void)close(fd_b);
    if (fd_a >= 0)
        (void)close(fd_a);
    if (fd_a < 0 || fd_b < 0)
        return -1;

    for (unsigned attempt = 0u; attempt < 32u; ++attempt) {
        char stage_name[64];
        if (!make_unique_temp_name(".inqs.dir.", attempt, stage_name, sizeof stage_name))
            return -1;
        if (mkdirat(cur_fd, stage_name, (mode_t)0700) < 0) {
            if (errno == EEXIST)
                continue;
            return -1;
        }

        int stage_fd = open_pinned_dir_at(cur_fd, stage_name);
        if (stage_fd < 0) {
            struct stat fail_st;
            if (fstatat(cur_fd, stage_name, &fail_st, AT_SYMLINK_NOFOLLOW) == 0 &&
                S_ISDIR(fail_st.st_mode) && fail_st.st_uid == euid &&
                (fail_st.st_mode & 0077) == 0)
                (void)unlinkat(cur_fd, stage_name, AT_REMOVEDIR);
            return -1;
        }
        struct stat stage_st;
        if (!set_created_dir_mode(stage_fd, euid, &stage_st) ||
            !entry_matches(cur_fd, stage_name, &stage_st)) {
            if (fstat(stage_fd, &stage_st) == 0 && entry_matches(cur_fd, stage_name, &stage_st))
                (void)unlinkat(cur_fd, stage_name, AT_REMOVEDIR);
            (void)close(stage_fd);
            return -1;
        }
        /* 0700 directories with safe/sticky ancestors exclude other users.
         * Linux/POSIX offers no atomic source-inode CAS for renameat2, so the
         * save tree assumes cooperating same-UID processes. */
        if (renameat2_noreplace(cur_fd, stage_name, cur_fd, comp) == 0) {
            if (!entry_matches(cur_fd, comp, &stage_st) ||
                !sync_parent_dir_path_fd(cur_fd)) {
                if (entry_matches(cur_fd, comp, &stage_st))
                    (void)unlinkat(cur_fd, comp, AT_REMOVEDIR);
                (void)close(stage_fd);
                return -1;
            }
            return stage_fd;
        }

        int rerr = errno;
        if (entry_matches(cur_fd, stage_name, &stage_st))
            (void)unlinkat(cur_fd, stage_name, AT_REMOVEDIR);
        (void)close(stage_fd);
        if (rerr == EEXIST)
            return open_pinned_dir_at(cur_fd, comp);
        if (rerr == EINVAL || rerr == ENOSYS || rerr == EOPNOTSUPP) {
            bool created = mkdirat(cur_fd, comp, (mode_t)0700) == 0;
            if (!created && errno != EEXIST)
                return -1;
            int next_fd = open_pinned_dir_at(cur_fd, comp);
            if (next_fd >= 0 && created) {
                struct stat created_st;
                if (!set_created_dir_mode(next_fd, euid, &created_st) ||
                    !sync_parent_dir_path_fd(cur_fd)) {
                    if (fstat(next_fd, &created_st) == 0 && entry_matches(cur_fd, comp, &created_st))
                        (void)unlinkat(cur_fd, comp, AT_REMOVEDIR);
                    (void)close(next_fd);
                    return -1;
                }
            }
            return next_fd;
        }
        return -1;
    }
    return -1;
}

static bool valid_dir_components(const char *path)
{
    if (!path || !*path)
        return false;

    while (*path) {
        path += strspn(path, "/");
        size_t len = strcspn(path, "/");
        if (len >= 256u || (len == 2u && path[0] == '.' && path[1] == '.'))
            return false;
        path += len;
    }
    return true;
}

static bool walk_parent_components(int *cur_fd_io, uid_t euid, const char *path, bool create)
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
            !is_safe_ancestor(*cur_fd_io, euid))
            goto failed;
        memcpy(comp, start, len);
        comp[len] = '\0';

        int next_fd = open_pinned_dir_at(*cur_fd_io, comp);
        if (create && next_fd < 0 && errno == ENOENT)
            next_fd = create_private_dir_at(*cur_fd_io, comp, euid);
        if (next_fd < 0)
            goto failed;
        (void)close(*cur_fd_io);
        *cur_fd_io = next_fd;
    }
    return true;

failed:
    (void)close(*cur_fd_io);
    *cur_fd_io = -1;
    return false;
}

static int pin_parent_path(const char *parent_path, bool create)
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
        bool cwd_ok = walk_parent_components(&cur_fd, euid, cwd, false);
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
    if (!walk_parent_components(&cur_fd, euid, parent_path, create))
        return -1;
    return cur_fd;
}

static int open_private_parent_fd(int cur_fd, bool require_write)
{
    if (cur_fd < 0)
        return -1;

    uid_t euid = geteuid();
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

static int open_private_parent(const char *parent_path, bool require_write)
{
    return open_private_parent_fd(pin_parent_path(parent_path, false), require_write);
}

enum inq_save_read_status inq_world_save_read_private_file_id_status(
    const char *path, enum inq_save_mode expected_mode,
    const struct inq_save_file_id *expected_existing,
    struct inq_world_save *out_save, struct inq_save_meta *out_meta)
{
    if (!valid_mode(expected_mode) || (expected_existing && !expected_existing->valid))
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

    struct stat parent_st;
    if (fstat(parent_fd, &parent_st) != 0) {
        (void)close(parent_fd);
        return INQ_SAVE_READ_FAILED;
    }

    size_t len = 0u;
    bool missing = false;
    struct stat st;
    int fd = open_pinned_reg_at(parent_fd, base, O_RDONLY, true, true, &len, &st, &missing);
    (void)close(parent_fd);
    if (fd < 0)
        return missing ? INQ_SAVE_READ_MISSING : INQ_SAVE_READ_FAILED;

    uint8_t *buf = NULL;
    if (!read_fd_bytes(fd, len, &buf))
        return INQ_SAVE_READ_FAILED;

    if (expected_existing) {
        struct inq_hash64 hash;
        inq_hash64_init(&hash);
        inq_hash64_bytes(&hash, buf, len);
        struct inq_save_file_id live_id = make_save_file_id(&parent_st, &st,
                                                           inq_hash64_finish(&hash));
        if (!save_file_id_equal(&live_id, expected_existing)) {
            free(buf);
            return INQ_SAVE_READ_CHANGED;
        }
    }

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
    struct stat pinned_st;
    int fd = open_pinned_reg_at(parent_fd, base, O_RDONLY, true, true, &len, &pinned_st, &missing);
    (void)close(parent_fd);
    if (fd < 0) {
        if (missing)
            goto missing_file;
        goto failed;
    }

    uint8_t *buf = NULL;
    if (!read_fd_bytes(fd, len, &buf))
        goto failed;

    errno = 0;
    bool ok = decode_payload(buf, len, true, expected_mode, NULL, NULL);
    free(buf);
    if (!ok && errno == ENOMEM)
        goto failed;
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

static bool procfs_dir_reopen_available(int dir_fd, int flags)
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
        probe = open(fd_path, flags | O_DIRECTORY | O_CLOEXEC);
    } while (probe < 0 && errno == EINTR);
    if (probe < 0)
        return false;

    struct stat probe_st;
    bool ok = fstat(probe, &probe_st) == 0 && S_ISDIR(probe_st.st_mode) &&
              probe_st.st_dev == dir_st.st_dev && probe_st.st_ino == dir_st.st_ino;
    (void)close(probe);
    return ok;
}

static bool procfs_reopen_available(int dir_fd)
{
    return procfs_dir_reopen_available(dir_fd, O_RDONLY);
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

    bool aliased_staging = !target_missing && staging_aliases_inode(parent_fd, &existing_st);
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
    } else if (!(has_expected ? entry_matches_for_overwrite(parent_fd, base, &existing_st,
                                                             aliased_staging)
                              : entry_matches(parent_fd, base, &existing_st))) {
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
bool inq_world_save_ensure_dir(const char *dir_path)
{
    if (!valid_dir_components(dir_path) || !inq_world_save_disk_supported())
        return false;

    int fd = open_private_parent_fd(pin_parent_path(dir_path, true), true);
    if (fd < 0)
        return false;
    bool ok = procfs_reopen_available(fd) && sync_fd(fd);
    (void)close(fd);
    return ok;
}

static bool is_save_candidate(const char *name, size_t len)
{
    return name[0] != '.' && len >= 5u && len < INQ_SAVE_SLOT_NAME_MAX &&
           ascii_ieq(name + len - 5u, ".inqs") && valid_save_basename(name);
}

static struct inq_save_dir_cache make_dir_cache_meta(const struct stat *st, uint64_t entries_count,
                                                     uint64_t entries_sum, uint64_t entries_xor)
{
    return (struct inq_save_dir_cache){
        .valid = true,
        .dev = (uint64_t)st->st_dev,
        .ino = (uint64_t)st->st_ino,
        .nlink = (uint64_t)st->st_nlink,
        .mtime_sec = (int64_t)st->st_mtim.tv_sec,
        .mtime_nsec = (int64_t)st->st_mtim.tv_nsec,
        .ctime_sec = (int64_t)st->st_ctim.tv_sec,
        .ctime_nsec = (int64_t)st->st_ctim.tv_nsec,
        .entries_count = entries_count,
        .entries_sum = entries_sum,
        .entries_xor = entries_xor
    };
}

static bool dir_cache_parent_equal(const struct inq_save_dir_cache *a,
                                   const struct inq_save_dir_cache *b)
{
    return a->valid && b->valid && a->dev == b->dev && a->ino == b->ino &&
           a->nlink == b->nlink && a->mtime_sec == b->mtime_sec &&
           a->mtime_nsec == b->mtime_nsec && a->ctime_sec == b->ctime_sec &&
           a->ctime_nsec == b->ctime_nsec;
}

bool inq_world_save_dir_stat_changed(const char *dir_path, struct inq_save_dir_cache *cache)
{
    int dir_fd = open_private_parent(dir_path, false);
    struct stat st;
    bool ok = dir_fd >= 0 && procfs_reopen_available(dir_fd) && fstat(dir_fd, &st) == 0;
    if (dir_fd >= 0)
        (void)close(dir_fd);
    if (!ok) {
        if (cache)
            cache->valid = false;
        return true;
    }
    if (!cache)
        return true;

    const struct inq_save_dir_cache current =
        make_dir_cache_meta(&st, cache->valid ? cache->entries_count : 0u,
                            cache->valid ? cache->entries_sum : 0u,
                            cache->valid ? cache->entries_xor : 0u);
    if (dir_cache_parent_equal(cache, &current))
        return false;

    *cache = current;
    return true;
}

struct inq_save_dir_watch {
    int ifd;
    int wd;
    struct inq_save_dir_cache dir_meta;
};

struct inq_save_dir_watch *inq_world_save_dir_watch_create(const char *dir_path)
{
    if (!dir_path || !dir_path[0])
        return NULL;

    int dir_fd = open_private_parent(dir_path, false);
    struct stat st;
    if (dir_fd < 0 || !procfs_reopen_available(dir_fd) ||
        fstat(dir_fd, &st) != 0 || !S_ISDIR(st.st_mode)) {
        if (dir_fd >= 0)
            (void)close(dir_fd);
        return NULL;
    }

    int ifd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (ifd < 0) {
        (void)close(dir_fd);
        return NULL;
    }

    char fd_path[32];
    int n = snprintf(fd_path, sizeof fd_path, "/proc/self/fd/%d", dir_fd);
    int wd = -1;
    if (n > 0 && (size_t)n < sizeof fd_path)
        wd = inotify_add_watch(ifd, fd_path, IN_CREATE | IN_DELETE | IN_MOVED_FROM |
                              IN_MOVED_TO | IN_CLOSE_WRITE | IN_MODIFY | IN_ATTRIB |
                              IN_DELETE_SELF | IN_MOVE_SELF | IN_ONLYDIR | IN_EXCL_UNLINK);
    (void)close(dir_fd);
    if (wd < 0) {
        (void)close(ifd);
        return NULL;
    }

    struct inq_save_dir_watch *watch = calloc(1u, sizeof *watch);
    if (!watch) {
        (void)close(ifd);
        return NULL;
    }
    watch->ifd = ifd;
    watch->wd = wd;
    watch->dir_meta = make_dir_cache_meta(&st, 0u, 0u, 0u);
    return watch;
}

void inq_world_save_dir_watch_destroy(struct inq_save_dir_watch *watch)
{
    if (!watch)
        return;
    if (watch->ifd >= 0)
        (void)close(watch->ifd);
    free(watch);
}

bool inq_world_save_dir_watch_poll(struct inq_save_dir_watch *watch, const char *dir_path,
                                   bool *out_needs_scan)
{
    if (out_needs_scan)
        *out_needs_scan = true;
    if (!watch || watch->ifd < 0 || !dir_path || !dir_path[0])
        return false;

    bool needs_scan = false;
    bool watch_alive = true;
    _Alignas(struct inotify_event) unsigned char buf[4096];
    unsigned int reads;
    for (reads = 0u; reads < 16u; ++reads) {
        ssize_t got = read(watch->ifd, buf, sizeof buf);
        if (got < 0) {
            if (errno == EINTR)
                continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK)
                break;
            watch_alive = false;
            needs_scan = true;
            break;
        }
        if (got == 0) {
            watch_alive = false;
            needs_scan = true;
            break;
        }

        size_t off = 0u, total = (size_t)got;
        while (off < total) {
            if (total - off < sizeof(struct inotify_event)) {
                watch_alive = false;
                needs_scan = true;
                break;
            }
            struct inotify_event ev;
            memcpy(&ev, buf + off, sizeof ev);
            size_t name_bytes = (size_t)ev.len;
            if (name_bytes > total - off - sizeof ev) {
                watch_alive = false;
                needs_scan = true;
                break;
            }
            size_t step = sizeof ev + name_bytes;
            needs_scan = true;
            if ((ev.mask & (IN_IGNORED | IN_UNMOUNT | IN_DELETE_SELF | IN_MOVE_SELF)) != 0u)
                watch_alive = false;
            off += step;
        }
        if (!watch_alive)
            break;
    }
    if (reads == 16u)
        needs_scan = true;

    int dir_fd = open_private_parent(dir_path, false);
    struct stat st;
    bool dir_ok = dir_fd >= 0 && procfs_reopen_available(dir_fd) &&
                  fstat(dir_fd, &st) == 0 && S_ISDIR(st.st_mode);
    if (dir_fd >= 0)
        (void)close(dir_fd);
    if (!dir_ok) {
        watch_alive = false;
        needs_scan = true;
    } else {
        struct inq_save_dir_cache cur = make_dir_cache_meta(&st, 0u, 0u, 0u);
        if (!watch->dir_meta.valid || cur.dev != watch->dir_meta.dev ||
            cur.ino != watch->dir_meta.ino) {
            watch_alive = false;
            needs_scan = true;
        } else if (!dir_cache_parent_equal(&watch->dir_meta, &cur)) {
            needs_scan = true;
            watch->dir_meta = cur;
        }
    }
    if (out_needs_scan)
        *out_needs_scan = needs_scan || !watch_alive;
    return watch_alive;
}

bool inq_world_save_dir_changed(const char *dir_path, struct inq_save_dir_cache *cache)
{
    int dir_fd = open_private_parent(dir_path, false);
    struct stat st;
    DIR *dp = NULL;
    if (dir_fd >= 0 && procfs_reopen_available(dir_fd) && fstat(dir_fd, &st) == 0)
        dp = fdopendir(dir_fd);
    if (!dp) {
        if (dir_fd >= 0)
            (void)close(dir_fd);
        if (cache)
            cache->valid = false;
        return true;
    }

    bool ok = false;
    uint64_t entries_count = 0u, entries_sum = 0u, entries_xor = 0u;
    for (;;) {
        errno = 0;
        const struct dirent *de = readdir(dp);
        if (!de) {
            ok = errno == 0;
            break;
        }
        size_t name_len = strlen(de->d_name);
        if (!is_save_candidate(de->d_name, name_len))
            continue;

        struct stat est;
        int err = fstatat(dirfd(dp), de->d_name, &est, AT_SYMLINK_NOFOLLOW) == 0 ? 0 : errno;
        if (err == ENOENT)
            continue;
        if (is_fatal_scan_errno(err))
            break;

        struct inq_hash64 eh;
        inq_hash64_init(&eh);
        inq_hash64_bytes(&eh, de->d_name, name_len);
        inq_hash64_u64_le(&eh, (uint64_t)name_len);
        const uint8_t has_stat = err == 0;
        inq_hash64_bytes(&eh, &has_stat, sizeof has_stat);
        if (err != 0) {
            inq_hash64_u64_le(&eh, (uint64_t)err);
        } else {
            inq_hash64_u64_le(&eh, (uint64_t)est.st_dev);
            inq_hash64_u64_le(&eh, (uint64_t)est.st_ino);
            inq_hash64_u64_le(&eh, (uint64_t)est.st_nlink);
            inq_hash64_u64_le(&eh, (uint64_t)est.st_size);
            inq_hash64_u32_le(&eh, (uint32_t)est.st_mode);
            inq_hash64_u32_le(&eh, (uint32_t)est.st_uid);
            inq_hash64_i64_le(&eh, (int64_t)est.st_mtim.tv_sec);
            inq_hash64_i64_le(&eh, (int64_t)est.st_mtim.tv_nsec);
            inq_hash64_i64_le(&eh, (int64_t)est.st_ctim.tv_sec);
            inq_hash64_i64_le(&eh, (int64_t)est.st_ctim.tv_nsec);
        }
        uint64_t h = inq_hash64_finish(&eh);
        h ^= h >> 30;
        h *= UINT64_C(0xbf58476d1ce4e5b9);
        h ^= h >> 27;
        h *= UINT64_C(0x94d049bb133111eb);
        h ^= h >> 31;
        entries_count += 1u;
        entries_sum += h;
        entries_xor ^= h;
    }
    if (closedir(dp) != 0)
        ok = false;
    if (!ok) {
        if (cache)
            cache->valid = false;
        return true;
    }
    if (!cache)
        return true;

    const struct inq_save_dir_cache current =
        make_dir_cache_meta(&st, entries_count, entries_sum, entries_xor);
    if (dir_cache_parent_equal(cache, &current) && cache->entries_count == current.entries_count &&
        cache->entries_sum == current.entries_sum && cache->entries_xor == current.entries_xor)
        return false;

    *cache = current;
    return true;
}

static bool save_slot_precedes(const struct inq_save_slot_entry *a,
                               const struct inq_save_slot_entry *b)
{
    if (a->meta.saved_unix_sec != b->meta.saved_unix_sec)
        return a->meta.saved_unix_sec > b->meta.saved_unix_sec;
    if (a->meta.tick != b->meta.tick)
        return a->meta.tick > b->meta.tick;
    return strcmp(a->filename, b->filename) < 0;
}

static bool scan_append_slot(struct inq_save_slot_entry **entries, size_t *count,
                             size_t *cap, const struct inq_save_slot_entry *entry)
{
    if (*count == *cap) {
        if (*cap > (SIZE_MAX / sizeof **entries) / 2u)
            return false;
        size_t next_cap = *cap ? *cap * 2u : 32u;
        if (next_cap > SIZE_MAX / sizeof **entries)
            return false;
        struct inq_save_slot_entry *grown = realloc(*entries, next_cap * sizeof *grown);
        if (!grown)
            return false;
        *entries = grown;
        *cap = next_cap;
    }
    (*entries)[(*count)++] = *entry;
    return true;
}

/* A NULL parent_st skips hashing for the count-only listing. */
static bool read_slot_entry_at(int dir_fd, const struct stat *parent_st, const char *name,
                               size_t name_len, enum inq_save_mode expected_mode,
                               struct inq_save_slot_entry *out_entry, bool *out_valid,
                               bool *out_fatal)
{
    *out_valid = false;
    *out_fatal = false;

    size_t len;
    int io_err;
    struct stat st;
    int fd = open_pinned_reg_at_ex(dir_fd, name, O_RDONLY, true, true, &len, &st, NULL,
                                   &io_err, NULL, NULL);
    if (fd < 0) {
        *out_fatal = io_err != 0;
        return false;
    }

    uint8_t *buf;
    if (!read_fd_bytes_ex(fd, len, &buf, &io_err)) {
        *out_fatal = io_err != 0;
        return false;
    }

    *out_entry = (struct inq_save_slot_entry){0};
    errno = 0;
    *out_valid = decode_payload(buf, len, true, expected_mode, NULL, &out_entry->meta);
    *out_fatal = !*out_valid && errno == ENOMEM;
    if (*out_valid) {
        if (parent_st) {
            struct inq_hash64 hash;
            inq_hash64_init(&hash);
            inq_hash64_bytes(&hash, buf, len);
            out_entry->id = make_save_file_id(parent_st, &st, inq_hash64_finish(&hash));
        }
        memcpy(out_entry->filename, name, name_len + 1u);
    }
    free(buf);
    return !*out_fatal;
}

static bool scan_save_dir(const char *dir_path, enum inq_save_mode expected_mode,
                          struct inq_save_slot_entry *out_entries, size_t max_entries,
                          size_t *out_count)
{
    if (out_count)
        *out_count = 0u;
    if (!dir_path || !valid_mode(expected_mode))
        return false;

    int parent_fd = open_private_parent(dir_path, false);
    if (parent_fd < 0)
        return false;
    struct stat parent_st;
    DIR *dp = NULL;
    if (procfs_reopen_available(parent_fd) && fstat(parent_fd, &parent_st) == 0)
        dp = fdopendir(parent_fd);
    if (!dp) {
        (void)close(parent_fd);
        return false;
    }

    bool ok = false;
    bool fatal_err = false;
    size_t count = 0u;
    for (;;) {
        errno = 0;
        const struct dirent *de = readdir(dp);
        if (!de) {
            ok = errno == 0;
            break;
        }
        size_t name_len = strlen(de->d_name);
        if (!is_save_candidate(de->d_name, name_len))
            continue;

        struct inq_save_slot_entry entry;
        bool valid;
        if (!read_slot_entry_at(dirfd(dp), out_entries && max_entries ? &parent_st : NULL,
                                de->d_name, name_len, expected_mode, &entry, &valid,
                                &fatal_err) && fatal_err)
            break;
        if (!valid)
            continue;
        if (!out_entries) {
            ++count;
            continue;
        }
        if (max_entries == 0u)
            continue;

        size_t pos = count;
        while (pos > 0u && save_slot_precedes(&entry, &out_entries[pos - 1u]))
            --pos;
        if (pos == max_entries)
            continue;
        if (count < max_entries)
            ++count;
        memmove(&out_entries[pos + 1u], &out_entries[pos],
                (count - pos - 1u) * sizeof entry);
        out_entries[pos] = entry;
    }
    if (closedir(dp) != 0)
        ok = false;
    if (fatal_err)
        ok = false;
    if (ok && out_count)
        *out_count = count;
    return ok;
}

bool inq_world_save_list_dir(const char *dir_path, enum inq_save_mode expected_mode,
                             struct inq_save_slot_entry *out_entries, size_t max_entries,
                             size_t *out_count)
{
    return scan_save_dir(dir_path, expected_mode, out_entries, max_entries, out_count);
}

static bool parse_numbered_save_index(const char *name, uint64_t *out_val)
{
    if (!ascii_iprefix(name, "save_"))
        return false;

    const char *p = name + 5;
    uint64_t val = 0u;
    while (*p >= '0' && *p <= '9') {
        uint64_t digit = (uint64_t)(*p - '0');
        if (val > (UINT64_MAX - digit) / 10u)
            return false;
        val = val * 10u + digit;
        ++p;
    }
    if (val == 0u || !ascii_ieq(p, ".inqs"))
        return false;
    *out_val = val;
    return true;
}

struct cached_invalid_slot {
    char filename[INQ_SAVE_SLOT_NAME_MAX];
    struct inq_save_file_id id;
    bool staging_alias;
};

struct inq_save_slot_cache {
    struct inq_save_slot_entry *entries;
    size_t count;
    size_t *buckets;
    size_t bucket_cap;
    uint64_t hash;
    struct cached_invalid_slot *invalid_entries;
    size_t invalid_count;
    size_t *invalid_buckets;
    size_t invalid_bucket_cap;
    enum inq_save_mode expected_mode;
};

enum scan_phase {
    SCAN_PHASE_PREP,
    SCAN_PHASE_READDIR,
    SCAN_PHASE_SORT_FRESH,
    SCAN_PHASE_MERGE
};

struct slot_index_tracker {
    uint64_t max_below_max;
    bool saw_max;
    uint64_t low_bits[16];
};

static void slot_tracker_note(struct slot_index_tracker *tracker, const char *name)
{
    uint64_t val;
    if (!parse_numbered_save_index(name, &val))
        return;
    if (val == UINT64_MAX) {
        tracker->saw_max = true;
        return;
    }
    if (val > tracker->max_below_max)
        tracker->max_below_max = val;
    if (val <= 1024u) {
        uint64_t bit = val - 1u;
        tracker->low_bits[bit / 64u] |= UINT64_C(1) << (bit % 64u);
    }
}

static bool slot_tracker_next(const struct slot_index_tracker *tracker, uint64_t *out_index)
{
    if (!out_index)
        return false;
    *out_index = 0u;
    if (!tracker)
        return false;
    if (!tracker->saw_max || tracker->max_below_max < UINT64_MAX - 1u) {
        *out_index = tracker->max_below_max + 1u;
        return true;
    }
    for (uint64_t bit = 0u; bit < 1024u; ++bit) {
        if ((tracker->low_bits[bit / 64u] & (UINT64_C(1) << (bit % 64u))) == 0u) {
            *out_index = bit + 1u;
            return true;
        }
    }
    return false;
}

struct inq_save_dir_scan {
    DIR *dp;
    char *dir_path;
    struct stat parent_st;
    int read_fd;
    bool read_ready;
    char read_name[INQ_SAVE_SLOT_NAME_MAX];
    size_t read_name_len;
    struct stat read_st;
    uint8_t *read_buf;
    size_t read_len;
    size_t read_off;
    struct inq_hash64 read_hash;
    bool read_header_checked;
    struct save_header read_header;
    struct inq_hash64 read_payload_hash;
    uid_t euid;
    enum inq_save_mode expected_mode;
    enum inq_save_scan_status status;
    enum scan_phase phase;
    bool has_prev_cache;
    bool revalidate_contents;
    bool prev_unsorted;
    bool changed;
    bool results_taken;
    struct slot_index_tracker slot_tracker;
    const struct inq_save_slot_entry *prev;
    const size_t *prev_buckets;
    struct inq_save_slot_entry *prev_owned;
    size_t *prev_buckets_owned;
    uint8_t *prev_seen;
    size_t prev_count;
    size_t prev_bucket_cap;
    size_t prep_index;
    size_t matched_prev_count;
    struct inq_save_slot_entry *fresh;
    size_t fresh_count;
    size_t fresh_cap;
    struct inq_save_slot_entry *sort_tmp;
    size_t sort_width;
    size_t sort_out, sort_left, sort_mid, sort_right, sort_end;
    struct inq_save_slot_entry *entries;
    size_t count;
    size_t total_count;
    size_t merge_prev, merge_fresh;
    size_t *buckets;
    size_t bucket_cap;
    struct inq_hash64 slots_hash_state;
    uint64_t slots_hash;
    const struct cached_invalid_slot *prev_invalid;
    const size_t *prev_invalid_buckets;
    uint8_t *prev_invalid_seen;
    size_t prev_invalid_count, prev_invalid_bucket_cap, matched_invalid_count;
    struct cached_invalid_slot *fresh_invalid;
    size_t fresh_invalid_count, fresh_invalid_cap;
    struct cached_invalid_slot *invalid_entries;
    size_t invalid_count, invalid_total, merge_invalid_prev, merge_invalid_fresh;
    size_t *invalid_buckets;
    size_t invalid_bucket_cap;
    bool merge_initialized;
};

static uint64_t scan_monotonic_ns(void)
{
    struct timespec ts = {0};
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0 || ts.tv_sec < 0)
        return 0u;
    return (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
}

static bool slot_bucket_capacity(size_t count, size_t *out_cap)
{
    if (count > SIZE_MAX / sizeof(size_t) / 2u)
        return false;
    size_t cap = count ? 16u : 0u;
    while (cap / 2u < count) {
        if (cap > SIZE_MAX / sizeof(size_t) / 2u)
            return false;
        cap *= 2u;
    }
    if (cap > SIZE_MAX / sizeof(size_t))
        return false;
    *out_cap = cap;
    return true;
}

/* Each bucket stores the entry index plus one. Zero marks an empty bucket. */
static size_t slot_bucket(const struct inq_save_slot_entry *entries,
                          const size_t *buckets, size_t cap, const char *name)
{
    size_t len = 0u;
    while (len < INQ_SAVE_SLOT_NAME_MAX && name[len] != '\0')
        ++len;
    struct inq_hash64 h;
    inq_hash64_init(&h);
    inq_hash64_bytes(&h, name, len);
    size_t bucket = (size_t)inq_hash64_finish(&h) & (cap - 1u);
    while (buckets[bucket] &&
           strncmp(entries[buckets[bucket] - 1u].filename, name, INQ_SAVE_SLOT_NAME_MAX) != 0)
        bucket = (bucket + 1u) & (cap - 1u);
    return bucket;
}

static size_t invalid_slot_bucket(const struct cached_invalid_slot *entries,
                                  const size_t *buckets, size_t cap, const char *name)
{
    size_t len = 0u;
    while (len < INQ_SAVE_SLOT_NAME_MAX && name[len] != '\0')
        ++len;
    struct inq_hash64 h;
    inq_hash64_init(&h);
    inq_hash64_bytes(&h, name, len);
    size_t bucket = (size_t)inq_hash64_finish(&h) & (cap - 1u);
    while (buckets[bucket] &&
           strncmp(entries[buckets[bucket] - 1u].filename, name, INQ_SAVE_SLOT_NAME_MAX) != 0)
        bucket = (bucket + 1u) & (cap - 1u);
    return bucket;
}

void inq_world_save_slot_cache_destroy(struct inq_save_slot_cache *cache)
{
    if (!cache)
        return;
    free(cache->entries);
    free(cache->buckets);
    free(cache->invalid_entries);
    free(cache->invalid_buckets);
    free(cache);
}

const struct inq_save_slot_entry *inq_world_save_slot_cache_entries(
    const struct inq_save_slot_cache *cache, size_t *out_count)
{
    if (out_count)
        *out_count = cache ? cache->count : 0u;
    return cache ? cache->entries : NULL;
}

uint64_t inq_world_save_slot_cache_hash(const struct inq_save_slot_cache *cache)
{
    return cache ? cache->hash : inq_world_save_slots_hash(NULL, 0u);
}

bool inq_world_save_slot_cache_find(const struct inq_save_slot_cache *cache,
                                    const char *filename, size_t *out_index)
{
    if (!cache || !cache->bucket_cap || !filename)
        return false;
    size_t index = cache->buckets[slot_bucket(cache->entries, cache->buckets,
                                              cache->bucket_cap, filename)];
    if (!index)
        return false;
    if (out_index)
        *out_index = index - 1u;
    return true;
}

static struct inq_save_dir_scan *scan_begin(const char *dir_path,
                                           enum inq_save_mode expected_mode)
{
    if (!dir_path || !valid_mode(expected_mode))
        return NULL;

    int parent_fd = open_private_parent(dir_path, false);
    if (parent_fd < 0)
        return NULL;
    struct stat parent_st;
    DIR *dp = NULL;
    if (procfs_reopen_available(parent_fd) && fstat(parent_fd, &parent_st) == 0)
        dp = fdopendir(parent_fd);
    if (!dp) {
        (void)close(parent_fd);
        return NULL;
    }

    struct inq_save_dir_scan *scan = calloc(1u, sizeof *scan);
    if (!scan) {
        (void)closedir(dp);
        return NULL;
    }
    size_t dlen = strlen(dir_path);
    scan->dir_path = malloc(dlen + 1u);
    if (!scan->dir_path) {
        (void)closedir(dp);
        free(scan);
        return NULL;
    }
    memcpy(scan->dir_path, dir_path, dlen + 1u);
    scan->read_fd = -1;
    scan->dp = dp;
    scan->parent_st = parent_st;
    scan->euid = geteuid();
    scan->expected_mode = expected_mode;
    scan->status = INQ_SAVE_SCAN_PENDING;

    return scan;
}

static bool scan_alloc_prev_seen(struct inq_save_dir_scan *scan)
{
    if (scan->prev_count == 0u)
        return true;
    scan->prev_seen = calloc((scan->prev_count + 7u) / 8u, sizeof *scan->prev_seen);
    return scan->prev_seen != NULL;
}

struct inq_save_dir_scan *inq_world_save_scan_begin_cached(
    const char *dir_path, enum inq_save_mode expected_mode,
    const struct inq_save_slot_cache *cache)
{
    return inq_world_save_scan_begin_cached_ex(dir_path, expected_mode, cache, false);
}

struct inq_save_dir_scan *inq_world_save_scan_begin_cached_ex(
    const char *dir_path, enum inq_save_mode expected_mode,
    const struct inq_save_slot_cache *cache, bool revalidate_contents)
{
    struct inq_save_dir_scan *scan = scan_begin(dir_path, expected_mode);
    if (!scan)
        return NULL;
    scan->phase = SCAN_PHASE_READDIR;
    scan->revalidate_contents = revalidate_contents;
    scan->has_prev_cache = cache && cache->expected_mode == expected_mode;
    if (cache) {
        scan->prev = cache->entries;
        scan->prev_count = cache->count;
        scan->prev_buckets = cache->buckets;
        scan->prev_bucket_cap = cache->bucket_cap;
        if (!scan_alloc_prev_seen(scan)) {
            inq_world_save_scan_destroy(scan);
            return NULL;
        }
        if (scan->has_prev_cache) {
            scan->prev_invalid = cache->invalid_entries;
            scan->prev_invalid_count = cache->invalid_count;
            scan->prev_invalid_buckets = cache->invalid_buckets;
            scan->prev_invalid_bucket_cap = cache->invalid_bucket_cap;
            if (scan->prev_invalid_count > 0u) {
                scan->prev_invalid_seen = calloc((scan->prev_invalid_count + 7u) / 8u,
                                                 sizeof *scan->prev_invalid_seen);
                if (!scan->prev_invalid_seen) {
                    inq_world_save_scan_destroy(scan);
                    return NULL;
                }
            }
        }
    }
    return scan;
}

struct inq_save_dir_scan *inq_world_save_scan_begin(
    const char *dir_path, enum inq_save_mode expected_mode,
    const struct inq_save_slot_entry *prev_entries, size_t prev_count)
{
    struct inq_save_dir_scan *scan = scan_begin(dir_path, expected_mode);
    if (!scan)
        return NULL;
    scan->phase = SCAN_PHASE_PREP;
    if (!prev_entries || prev_count == 0u)
        return scan;
    if (prev_count > SIZE_MAX / sizeof *prev_entries ||
        !slot_bucket_capacity(prev_count, &scan->prev_bucket_cap)) {
        inq_world_save_scan_destroy(scan);
        return NULL;
    }
    scan->prev_count = prev_count;
    scan->prev_owned = malloc(prev_count * sizeof *prev_entries);
    scan->prev_buckets_owned = calloc(scan->prev_bucket_cap, sizeof *scan->prev_buckets_owned);
    if (!scan->prev_owned || !scan->prev_buckets_owned || !scan_alloc_prev_seen(scan)) {
        inq_world_save_scan_destroy(scan);
        return NULL;
    }
    memcpy(scan->prev_owned, prev_entries, prev_count * sizeof *prev_entries);
    scan->prev = scan->prev_owned;
    scan->prev_buckets = scan->prev_buckets_owned;
    return scan;
}

static bool cached_slot_matches(const struct inq_save_dir_scan *scan, int dir_fd,
                                const char *name, const struct inq_save_slot_entry *cached)
{
    if (!cached || !cached->id.valid || cached->meta.mode != scan->expected_mode ||
        cached->id.parent_dev != (uint64_t)scan->parent_st.st_dev ||
        cached->id.parent_ino != (uint64_t)scan->parent_st.st_ino)
        return false;

    struct stat st;
    if (fstatat(dir_fd, name, &st, AT_SYMLINK_NOFOLLOW) != 0 ||
        !S_ISREG(st.st_mode) || st.st_uid != scan->euid ||
        (st.st_mode & 0777) != (S_IRUSR | S_IWUSR) ||
        !(st.st_nlink <= 1 || (st.st_nlink == 2 && staging_aliases_inode(dir_fd, &st))))
        return false;

    struct inq_save_file_id id = make_save_file_id(&scan->parent_st, &st,
                                                   cached->id.content_hash);
    return save_file_id_equal(&id, &cached->id);
}

static bool invalid_staging_alias(int dir_fd, const struct stat *st)
{
    return st->st_nlink == 2 && S_ISREG(st->st_mode) && staging_aliases_inode(dir_fd, st);
}

static bool cached_invalid_matches(const struct inq_save_dir_scan *scan, int dir_fd,
                                   const char *name, const struct cached_invalid_slot *cached)
{
    struct stat st;
    if (fstatat(dir_fd, name, &st, AT_SYMLINK_NOFOLLOW) != 0)
        return false;
    struct inq_save_file_id live_id = make_save_file_id(&scan->parent_st, &st, 0u);
    return save_file_id_equal(&live_id, &cached->id) &&
           invalid_staging_alias(dir_fd, &st) == cached->staging_alias;
}

static bool scan_append_invalid(struct cached_invalid_slot **entries, size_t *count,
                                size_t *cap, const struct cached_invalid_slot *entry)
{
    if (*count == *cap) {
        if (*cap > (SIZE_MAX / sizeof **entries) / 2u)
            return false;
        size_t next_cap = *cap ? *cap * 2u : 32u;
        if (next_cap > SIZE_MAX / sizeof **entries)
            return false;
        struct cached_invalid_slot *grown = realloc(*entries, next_cap * sizeof *grown);
        if (!grown)
            return false;
        *entries = grown;
        *cap = next_cap;
    }
    (*entries)[(*count)++] = *entry;
    return true;
}

static bool scan_record_invalid_stat(struct inq_save_dir_scan *scan, const char *name,
                                     size_t name_len, const struct stat *st)
{
    struct cached_invalid_slot entry = {
        .id = make_save_file_id(&scan->parent_st, st, 0u),
        .staging_alias = scan->dp ? invalid_staging_alias(dirfd(scan->dp), st) : false
    };
    memcpy(entry.filename, name, name_len + 1u);
    if (scan->revalidate_contents && scan->has_prev_cache && scan->prev_invalid_bucket_cap > 0u) {
        size_t bucket = invalid_slot_bucket(scan->prev_invalid, scan->prev_invalid_buckets,
                                            scan->prev_invalid_bucket_cap, name);
        size_t index = scan->prev_invalid_buckets[bucket];
        if (index != 0u) {
            --index;
            uint8_t mask = (uint8_t)(1u << (index & 7u));
            if ((scan->prev_invalid_seen[index >> 3] & mask) != 0u)
                return true;
            if (save_file_id_equal(&entry.id, &scan->prev_invalid[index].id) &&
                entry.staging_alias == scan->prev_invalid[index].staging_alias) {
                scan->prev_invalid_seen[index >> 3] |= mask;
                ++scan->matched_invalid_count;
                return true;
            }
        }
    }
    return scan_append_invalid(&scan->fresh_invalid, &scan->fresh_invalid_count,
                               &scan->fresh_invalid_cap, &entry);
}

static void scan_record_inflight_invalid(struct inq_save_dir_scan *scan, bool *out_fatal)
{
    struct cached_invalid_slot cached = {
        .id = make_save_file_id(&scan->parent_st, &scan->read_st, 0u),
        .staging_alias = scan->dp ? invalid_staging_alias(dirfd(scan->dp), &scan->read_st) : false
    };
    if (scan->dp && cached_invalid_matches(scan, dirfd(scan->dp), scan->read_name, &cached) &&
        !scan_record_invalid_stat(scan, scan->read_name, scan->read_name_len, &scan->read_st))
        *out_fatal = true;
}

static void scan_clear_inflight_file(struct inq_save_dir_scan *scan)
{
    if (scan->read_fd >= 0) {
        (void)close(scan->read_fd);
        scan->read_fd = -1;
    }
    free(scan->read_buf);
    scan->read_buf = NULL;
    scan->read_ready = false;
    scan->read_header_checked = false;
}

static void scan_free_temps(struct inq_save_dir_scan *scan)
{
    scan_clear_inflight_file(scan);
    free(scan->dir_path);
    scan->dir_path = NULL;
    free(scan->prev_owned);
    free(scan->prev_buckets_owned);
    free(scan->prev_seen);
    free(scan->fresh);
    free(scan->sort_tmp);
    free(scan->prev_invalid_seen);
    free(scan->fresh_invalid);
    scan->prev = NULL;
    scan->prev_buckets = NULL;
    scan->prev_owned = NULL;
    scan->prev_buckets_owned = NULL;
    scan->prev_seen = NULL;
    scan->fresh = NULL;
    scan->sort_tmp = NULL;
    scan->prev_invalid = NULL;
    scan->prev_invalid_buckets = NULL;
    scan->prev_invalid_seen = NULL;
    scan->fresh_invalid = NULL;
}

static void scan_free_invalid_results(struct inq_save_dir_scan *scan)
{
    free(scan->invalid_entries);
    free(scan->invalid_buckets);
    scan->invalid_entries = NULL;
    scan->invalid_buckets = NULL;
    scan->invalid_count = 0u;
    scan->invalid_bucket_cap = 0u;
}

static bool scan_dir_still_valid(const struct inq_save_dir_scan *scan)
{
    if (!scan || !scan->dir_path)
        return false;
    int check_fd = open_private_parent(scan->dir_path, false);
    if (check_fd < 0)
        return false;
    struct stat cur_st;
    bool ok = procfs_reopen_available(check_fd) && fstat(check_fd, &cur_st) == 0 &&
              S_ISDIR(cur_st.st_mode) &&
              (uint64_t)cur_st.st_dev == (uint64_t)scan->parent_st.st_dev &&
              (uint64_t)cur_st.st_ino == (uint64_t)scan->parent_st.st_ino;
    (void)close(check_fd);
    return ok;
}

static void scan_finish(struct inq_save_dir_scan *scan, enum inq_save_scan_status status)
{
    if (status == INQ_SAVE_SCAN_DONE && !scan_dir_still_valid(scan))
        status = INQ_SAVE_SCAN_FAILED;
    scan_free_temps(scan);
    if (status == INQ_SAVE_SCAN_FAILED) {
        scan_free_invalid_results(scan);
        free(scan->entries);
        free(scan->buckets);
        scan->entries = NULL;
        scan->buckets = NULL;
        scan->count = 0u;
        scan->bucket_cap = 0u;
    }
    scan->status = status;
}

static bool scan_budget_expired(uint64_t start_ns, uint64_t budget_ns)
{
    return budget_ns > 0u && scan_monotonic_ns() - start_ns >= budget_ns;
}

static void scan_prep(struct inq_save_dir_scan *scan, uint64_t start_ns, uint64_t budget_ns)
{
    while (scan->prep_index < scan->prev_count) {
        size_t index = scan->prep_index;
        size_t bucket = slot_bucket(scan->prev, scan->prev_buckets_owned,
                                    scan->prev_bucket_cap, scan->prev[index].filename);
        if (!scan->prev_buckets_owned[bucket])
            scan->prev_buckets_owned[bucket] = index + 1u;
        if (!scan->prev_unsorted && index > 0u &&
            save_slot_precedes(&scan->prev[index], &scan->prev[index - 1u]))
            scan->prev_unsorted = true;
        ++scan->prep_index;
        if ((scan->prep_index & 63u) == 0u && scan_budget_expired(start_ns, budget_ns))
            return;
    }
    scan->phase = SCAN_PHASE_READDIR;
}

static void scan_hash_payload_span(struct inq_hash64 *h, const uint8_t *chunk,
                                   size_t prev_off, size_t new_off)
{
    const size_t checksum_off = HEADER_BYTES - 8u;
    if (prev_off < checksum_off) {
        size_t end = new_off < checksum_off ? new_off : checksum_off;
        inq_hash64_bytes(h, chunk, end - prev_off);
    }
    if (new_off > HEADER_BYTES) {
        size_t start = prev_off > HEADER_BYTES ? prev_off : HEADER_BYTES;
        inq_hash64_bytes(h, chunk + (start - prev_off), new_off - start);
    }
}

static bool scan_step_inflight_file(struct inq_save_dir_scan *scan, uint64_t start_ns,
                                    uint64_t budget_ns, size_t *decodes,
                                    bool *out_yielded, bool *out_fatal)
{
    enum { INQ_SCAN_READ_CHUNK = 16384u };
    *out_yielded = false;
    *out_fatal = false;

    while (scan->read_fd >= 0) {
        if (scan->read_off < scan->read_len) {
            size_t nbytes = scan->read_len - scan->read_off;
            if (nbytes > INQ_SCAN_READ_CHUNK)
                nbytes = INQ_SCAN_READ_CHUNK;
            ssize_t got = read_retry(scan->read_fd, scan->read_buf + scan->read_off, nbytes);
            if (got < 0) {
                scan_clear_inflight_file(scan);
                *out_fatal = true;
                return false;
            }
            if (got == 0) {
                scan_clear_inflight_file(scan);
                ++(*decodes);
                return true;
            }
            inq_hash64_bytes(&scan->read_hash, scan->read_buf + scan->read_off, (size_t)got);
            scan_hash_payload_span(&scan->read_payload_hash, scan->read_buf + scan->read_off,
                                   scan->read_off, scan->read_off + (size_t)got);
            scan->read_off += (size_t)got;
            if (!scan->read_header_checked && scan->read_off >= HEADER_BYTES) {
                if (!parse_header(scan->read_buf, scan->read_len, &scan->read_header) ||
                    scan->read_header.mode != scan->expected_mode) {
                    scan_record_inflight_invalid(scan, out_fatal);
                    scan_clear_inflight_file(scan);
                    ++(*decodes);
                    return !*out_fatal;
                }
                scan->read_header_checked = true;
            }
            if (scan->read_off < scan->read_len) {
                if (scan_budget_expired(start_ns, budget_ns)) {
                    *out_yielded = true;
                    return true;
                }
                continue;
            }
        }

        int io_err = 0;
        bool eof_ok = at_eof(scan->read_fd, &io_err);
        if (close(scan->read_fd) != 0 && io_err == 0)
            io_err = errno ? errno : EIO;
        scan->read_fd = -1;
        if (io_err != 0) {
            scan_clear_inflight_file(scan);
            *out_fatal = true;
            return false;
        }
        if (!eof_ok) {
            scan_clear_inflight_file(scan);
            ++(*decodes);
            return true;
        }
        scan->read_ready = true;
        if (scan_budget_expired(start_ns, budget_ns)) {
            *out_yielded = true;
            return true;
        }
    }

    if (scan->read_ready) {
        if (!scan->read_header_checked ||
            inq_hash64_finish(&scan->read_payload_hash) != scan->read_header.checksum) {
            scan_record_inflight_invalid(scan, out_fatal);
            scan_clear_inflight_file(scan);
            ++(*decodes);
            return !*out_fatal;
        }
        struct inq_save_slot_entry entry = {0};
        errno = 0;
        bool valid = decode_payload_ex(scan->read_buf, scan->read_len, true, scan->expected_mode,
                                       true, scan->read_header.checksum, NULL, &entry.meta);
        *out_fatal = !valid && errno == ENOMEM;
        if (valid) {
            entry.id = make_save_file_id(&scan->parent_st, &scan->read_st,
                                         inq_hash64_finish(&scan->read_hash));
            struct stat live_st;
            if (!scan->dp) {
                valid = false;
            } else if (fstatat(dirfd(scan->dp), scan->read_name, &live_st, AT_SYMLINK_NOFOLLOW) != 0) {
                *out_fatal = is_fatal_scan_errno(errno);
                valid = false;
            } else {
                valid = S_ISREG(live_st.st_mode) && live_st.st_uid == scan->euid &&
                        (live_st.st_mode & 0777) == (S_IRUSR | S_IWUSR) &&
                        (live_st.st_nlink <= 1 ||
                         (live_st.st_nlink == 2 && staging_aliases_inode(dirfd(scan->dp), &live_st)));
            }
            if (valid) {
                struct inq_save_file_id live_id =
                    make_save_file_id(&scan->parent_st, &live_st, entry.id.content_hash);
                valid = save_file_id_equal(&live_id, &entry.id);
            }
        } else if (!*out_fatal) {
            scan_record_inflight_invalid(scan, out_fatal);
        }
        if (valid) {
            memcpy(entry.filename, scan->read_name, scan->read_name_len + 1u);
            bool matched_prev = false;
            if (scan->revalidate_contents && scan->has_prev_cache && !scan->prev_unsorted &&
                scan->prev_bucket_cap > 0u) {
                size_t bucket = scan->prev_buckets[slot_bucket(scan->prev, scan->prev_buckets,
                                                              scan->prev_bucket_cap, entry.filename)];
                if (bucket != 0u) {
                    size_t index = bucket - 1u;
                    uint8_t mask = (uint8_t)(1u << (index & 7u));
                    if ((scan->prev_seen[index >> 3] & mask) != 0u) {
                        matched_prev = true;
                    } else if (save_file_id_equal(&entry.id, &scan->prev[index].id) &&
                               save_meta_equal(&entry.meta, &scan->prev[index].meta)) {
                        scan->prev_seen[index >> 3] |= mask;
                        ++scan->matched_prev_count;
                        matched_prev = true;
                    }
                }
            }
            if (!matched_prev)
                *out_fatal = !scan_append_slot(&scan->fresh, &scan->fresh_count, &scan->fresh_cap,
                                               &entry);
        }
        scan_clear_inflight_file(scan);
        ++(*decodes);
    }
    return !*out_fatal;
}

static void scan_read_dir(struct inq_save_dir_scan *scan, size_t max_decodes,
                          uint64_t start_ns, uint64_t budget_ns)
{
    size_t decodes = 0u;
    size_t inspected = 0u;
    int dir_fd = dirfd(scan->dp);
    bool ok = false;
    for (;;) {
        if (scan->read_fd >= 0 || scan->read_ready) {
            bool yielded;
            bool fatal;
            (void)scan_step_inflight_file(scan, start_ns, budget_ns, &decodes, &yielded, &fatal);
            if (fatal) {
                ok = false;
                break;
            }
            if (yielded)
                return;
        }
        if ((max_decodes > 0u && decodes >= max_decodes) ||
            ((decodes > 0u || (inspected > 0u && (inspected & 15u) == 0u)) &&
             scan_budget_expired(start_ns, budget_ns)))
            return;

        errno = 0;
        const struct dirent *de = readdir(scan->dp);
        if (!de) {
            ok = errno == 0;
            break;
        }
        ++inspected;
        slot_tracker_note(&scan->slot_tracker, de->d_name);
        size_t name_len = strlen(de->d_name);
        if (!is_save_candidate(de->d_name, name_len))
            continue;

        if (!scan->revalidate_contents && scan->prev_bucket_cap > 0u) {
            size_t bucket = scan->prev_buckets[slot_bucket(scan->prev, scan->prev_buckets,
                                                          scan->prev_bucket_cap, de->d_name)];
            if (bucket && cached_slot_matches(scan, dir_fd, de->d_name, &scan->prev[bucket - 1u])) {
                size_t index = bucket - 1u;
                uint8_t mask = (uint8_t)(1u << (index & 7u));
                if ((scan->prev_seen[index >> 3] & mask) != 0u)
                    continue;
                scan->prev_seen[index >> 3] |= mask;
                if (!scan->prev_unsorted) {
                    ++scan->matched_prev_count;
                } else if (!scan_append_slot(&scan->fresh, &scan->fresh_count, &scan->fresh_cap,
                                             &scan->prev[index])) {
                    break;
                }
                continue;
            }
        }

        if (!scan->revalidate_contents && scan->prev_invalid_bucket_cap > 0u) {
            size_t bucket = invalid_slot_bucket(scan->prev_invalid, scan->prev_invalid_buckets,
                                                scan->prev_invalid_bucket_cap, de->d_name);
            size_t index = scan->prev_invalid_buckets[bucket];
            if (index && cached_invalid_matches(scan, dir_fd, de->d_name,
                                                &scan->prev_invalid[index - 1u])) {
                --index;
                uint8_t mask = (uint8_t)(1u << (index & 7u));
                if ((scan->prev_invalid_seen[index >> 3] & mask) == 0u) {
                    scan->prev_invalid_seen[index >> 3] |= mask;
                    ++scan->matched_invalid_count;
                }
                continue;
            }
        }

        size_t len;
        int io_err;
        struct stat st;
        struct stat rejected_st;
        bool has_rejected_st;
        int fd = open_pinned_reg_at_ex(dir_fd, de->d_name, O_RDONLY, true, true, &len, &st, NULL,
                                       &io_err, &rejected_st, &has_rejected_st);
        if (fd < 0) {
            if (io_err != 0)
                break;
            if (has_rejected_st &&
                !scan_record_invalid_stat(scan, de->d_name, name_len, &rejected_st))
                break;
            continue;
        }
        uint8_t *buf = malloc(len);
        if (!buf) {
            (void)close(fd);
            break;
        }
        scan->read_fd = fd;
        scan->read_ready = false;
        scan->read_header_checked = false;
        scan->read_st = st;
        memcpy(scan->read_name, de->d_name, name_len + 1u);
        scan->read_name_len = name_len;
        scan->read_buf = buf;
        scan->read_len = len;
        scan->read_off = 0u;
        inq_hash64_init(&scan->read_hash);
        inq_hash64_init(&scan->read_payload_hash);
        continue;
    }

    if (closedir(scan->dp) != 0)
        ok = false;
    scan->dp = NULL;
    if (!ok) {
        scan_finish(scan, INQ_SAVE_SCAN_FAILED);
        return;
    }

    scan->changed = !scan->has_prev_cache || scan->fresh_count > 0u ||
                    scan->matched_prev_count != scan->prev_count || scan->fresh_invalid_count > 0u ||
                    scan->matched_invalid_count != scan->prev_invalid_count;
    if (!scan->changed) {
        scan_finish(scan, INQ_SAVE_SCAN_DONE);
        return;
    }
    if (scan->fresh_count > 1u) {
        scan->sort_tmp = malloc(scan->fresh_count * sizeof *scan->sort_tmp);
        if (!scan->sort_tmp) {
            scan_finish(scan, INQ_SAVE_SCAN_FAILED);
            return;
        }
        scan->sort_width = 1u;
        scan->sort_out = 0u;
        scan->sort_left = 0u;
        scan->sort_mid = 0u;
        scan->sort_right = 0u;
        scan->sort_end = 0u;
        scan->phase = SCAN_PHASE_SORT_FRESH;
    } else {
        scan->phase = SCAN_PHASE_MERGE;
    }
}

static void scan_sort_fresh(struct inq_save_dir_scan *scan, uint64_t start_ns, uint64_t budget_ns)
{
    size_t copies = 0u;
    while (scan->sort_width < scan->fresh_count) {
        if (scan->sort_out == scan->fresh_count) {
            struct inq_save_slot_entry *sorted = scan->sort_tmp;
            scan->sort_tmp = scan->fresh;
            scan->fresh = sorted;
            scan->sort_width *= 2u;
            scan->sort_out = 0u;
            scan->sort_end = 0u;
            continue;
        }
        if (scan->sort_out == scan->sort_end) {
            size_t base = scan->sort_end;
            size_t left_count = scan->fresh_count - base;
            if (left_count > scan->sort_width)
                left_count = scan->sort_width;
            scan->sort_left = base;
            scan->sort_mid = base + left_count;
            scan->sort_right = scan->sort_mid;
            size_t right_count = scan->fresh_count - scan->sort_mid;
            if (right_count > scan->sort_width)
                right_count = scan->sort_width;
            scan->sort_end = scan->sort_mid + right_count;
        }
        if (scan->sort_left < scan->sort_mid &&
            (scan->sort_right == scan->sort_end ||
             !save_slot_precedes(&scan->fresh[scan->sort_right], &scan->fresh[scan->sort_left])))
            scan->sort_tmp[scan->sort_out++] = scan->fresh[scan->sort_left++];
        else
            scan->sort_tmp[scan->sort_out++] = scan->fresh[scan->sort_right++];
        ++copies;
        if ((copies & 63u) == 0u && scan_budget_expired(start_ns, budget_ns))
            return;
    }
    free(scan->sort_tmp);
    scan->sort_tmp = NULL;
    scan->phase = SCAN_PHASE_MERGE;
}

static void scan_merge(struct inq_save_dir_scan *scan, uint64_t start_ns, uint64_t budget_ns)
{
    if (!scan->merge_initialized) {
        size_t matched = scan->prev_unsorted ? 0u : scan->matched_prev_count;
        if (matched > SIZE_MAX / sizeof *scan->entries - scan->fresh_count) {
            scan_finish(scan, INQ_SAVE_SCAN_FAILED);
            return;
        }
        size_t total = matched + scan->fresh_count;
        if (total > 0u) {
            if (!slot_bucket_capacity(total, &scan->bucket_cap)) {
                scan_finish(scan, INQ_SAVE_SCAN_FAILED);
                return;
            }
            scan->entries = malloc(total * sizeof *scan->entries);
            scan->buckets = calloc(scan->bucket_cap, sizeof *scan->buckets);
            if (!scan->entries || !scan->buckets) {
                scan_finish(scan, INQ_SAVE_SCAN_FAILED);
                return;
            }
            inq_hash64_init(&scan->slots_hash_state);
            inq_hash64_u64_le(&scan->slots_hash_state, (uint64_t)total);
        } else {
            scan->slots_hash = inq_world_save_slots_hash(NULL, 0u);
        }
        if (scan->matched_invalid_count >
            SIZE_MAX / sizeof *scan->invalid_entries - scan->fresh_invalid_count) {
            scan_finish(scan, INQ_SAVE_SCAN_FAILED);
            return;
        }
        scan->invalid_total = scan->matched_invalid_count + scan->fresh_invalid_count;
        if (scan->invalid_total > 0u) {
            if (!slot_bucket_capacity(scan->invalid_total, &scan->invalid_bucket_cap)) {
                scan_finish(scan, INQ_SAVE_SCAN_FAILED);
                return;
            }
            scan->invalid_entries = malloc(scan->invalid_total * sizeof *scan->invalid_entries);
            scan->invalid_buckets = calloc(scan->invalid_bucket_cap, sizeof *scan->invalid_buckets);
            if (!scan->invalid_entries || !scan->invalid_buckets) {
                scan_finish(scan, INQ_SAVE_SCAN_FAILED);
                return;
            }
        }
        scan->total_count = total;
        scan->merge_prev = scan->prev_unsorted ? scan->prev_count : 0u;
        scan->merge_initialized = true;
    }

    while (scan->count < scan->total_count) {
        while (scan->merge_prev < scan->prev_count &&
               (scan->prev_seen[scan->merge_prev >> 3] & (1u << (scan->merge_prev & 7u))) == 0u) {
            ++scan->merge_prev;
            if ((scan->merge_prev & 63u) == 0u && scan_budget_expired(start_ns, budget_ns))
                return;
        }

        const struct inq_save_slot_entry *entry;
        if (scan->merge_prev < scan->prev_count &&
            (scan->merge_fresh == scan->fresh_count ||
             !save_slot_precedes(&scan->fresh[scan->merge_fresh], &scan->prev[scan->merge_prev])))
            entry = &scan->prev[scan->merge_prev++];
        else
            entry = &scan->fresh[scan->merge_fresh++];
        scan->entries[scan->count] = *entry;
        size_t bucket = slot_bucket(scan->entries, scan->buckets, scan->bucket_cap, entry->filename);
        scan->buckets[bucket] = scan->count + 1u;
        inq_world_save_slot_hash_entry(&scan->slots_hash_state, &scan->entries[scan->count]);
        ++scan->count;
        if ((scan->count & 63u) == 0u && scan_budget_expired(start_ns, budget_ns))
            return;
    }

    if (scan->total_count > 0u)
        scan->slots_hash = inq_hash64_finish(&scan->slots_hash_state);
    scan->total_count = scan->count;

    size_t inspected = 0u;
    while (scan->merge_invalid_prev < scan->prev_invalid_count ||
           scan->merge_invalid_fresh < scan->fresh_invalid_count) {
        const struct cached_invalid_slot *entry = NULL;
        if (scan->merge_invalid_prev < scan->prev_invalid_count) {
            size_t index = scan->merge_invalid_prev++;
            if ((scan->prev_invalid_seen[index >> 3] & (1u << (index & 7u))) != 0u)
                entry = &scan->prev_invalid[index];
        } else {
            entry = &scan->fresh_invalid[scan->merge_invalid_fresh++];
        }
        if (entry) {
            size_t bucket = invalid_slot_bucket(scan->invalid_entries, scan->invalid_buckets,
                                                scan->invalid_bucket_cap, entry->filename);
            if (!scan->invalid_buckets[bucket]) {
                scan->invalid_entries[scan->invalid_count] = *entry;
                scan->invalid_buckets[bucket] = ++scan->invalid_count;
            }
        }
        ++inspected;
        if ((inspected & 63u) == 0u && scan_budget_expired(start_ns, budget_ns))
            return;
    }

    scan_finish(scan, INQ_SAVE_SCAN_DONE);
}

enum inq_save_scan_status inq_world_save_scan_step(
    struct inq_save_dir_scan *scan, size_t max_decodes, uint64_t budget_ns)
{
    if (!scan)
        return INQ_SAVE_SCAN_FAILED;

    uint64_t start_ns = budget_ns ? scan_monotonic_ns() : 0u;
    while (scan->status == INQ_SAVE_SCAN_PENDING) {
        enum scan_phase phase = scan->phase;
        switch (phase) {
        case SCAN_PHASE_PREP:
            scan_prep(scan, start_ns, budget_ns);
            break;
        case SCAN_PHASE_READDIR:
            scan_read_dir(scan, max_decodes, start_ns, budget_ns);
            break;
        case SCAN_PHASE_SORT_FRESH:
            scan_sort_fresh(scan, start_ns, budget_ns);
            break;
        case SCAN_PHASE_MERGE:
            scan_merge(scan, start_ns, budget_ns);
            break;
        }
        if (scan->phase == phase)
            break;
    }
    return scan->status;
}

bool inq_world_save_scan_next_slot_index(const struct inq_save_dir_scan *scan, uint64_t *out_index)
{
    if (!out_index)
        return false;
    *out_index = 0u;
    if (!scan || scan->status != INQ_SAVE_SCAN_DONE)
        return false;
    return slot_tracker_next(&scan->slot_tracker, out_index);
}

bool inq_world_save_scan_changed(const struct inq_save_dir_scan *scan)
{
    return scan && scan->status == INQ_SAVE_SCAN_DONE && scan->changed;
}

bool inq_world_save_scan_take(struct inq_save_dir_scan *scan,
                              struct inq_save_slot_entry **out_entries, size_t *out_count)
{
    if (!inq_world_save_scan_changed(scan) || scan->results_taken || !out_entries || !out_count)
        return false;

    *out_entries = scan->entries;
    *out_count = scan->count;
    scan->results_taken = true;
    free(scan->buckets);
    scan_free_invalid_results(scan);
    scan->buckets = NULL;
    scan->entries = NULL;
    scan->count = 0u;
    scan->bucket_cap = 0u;
    return true;
}

struct inq_save_slot_cache *inq_world_save_scan_take_cache(struct inq_save_dir_scan *scan)
{
    if (!inq_world_save_scan_changed(scan) || scan->results_taken)
        return NULL;

    struct inq_save_slot_cache *cache = malloc(sizeof *cache);
    if (!cache)
        return NULL;
    *cache = (struct inq_save_slot_cache){
        .entries = scan->entries,
        .count = scan->count,
        .buckets = scan->buckets,
        .bucket_cap = scan->bucket_cap,
        .hash = scan->slots_hash,
        .invalid_entries = scan->invalid_entries,
        .invalid_count = scan->invalid_count,
        .invalid_buckets = scan->invalid_buckets,
        .invalid_bucket_cap = scan->invalid_bucket_cap,
        .expected_mode = scan->expected_mode
    };
    scan->results_taken = true;
    scan->entries = NULL;
    scan->count = 0u;
    scan->buckets = NULL;
    scan->bucket_cap = 0u;
    scan->slots_hash = 0u;
    scan->invalid_entries = NULL;
    scan->invalid_count = 0u;
    scan->invalid_buckets = NULL;
    scan->invalid_bucket_cap = 0u;
    return cache;
}

void inq_world_save_scan_destroy(struct inq_save_dir_scan *scan)
{
    if (!scan)
        return;
    if (scan->dp)
        (void)closedir(scan->dp);
    scan_free_temps(scan);
    free(scan->entries);
    free(scan->buckets);
    scan_free_invalid_results(scan);
    free(scan);
}

bool inq_world_save_list_dir_alloc(const char *dir_path, enum inq_save_mode expected_mode,
                                   struct inq_save_slot_entry **out_entries, size_t *out_count)
{
    if (out_entries)
        *out_entries = NULL;
    if (out_count)
        *out_count = 0u;
    if (!out_entries || !out_count)
        return false;

    struct inq_save_dir_scan *scan = inq_world_save_scan_begin(dir_path, expected_mode, NULL, 0u);
    if (!scan)
        return false;
    bool ok = inq_world_save_scan_step(scan, 0u, 0u) == INQ_SAVE_SCAN_DONE &&
              inq_world_save_scan_take(scan, out_entries, out_count);
    inq_world_save_scan_destroy(scan);
    return ok;
}

enum inq_save_delete_status inq_world_save_delete_private_file(
    const char *path, enum inq_save_mode expected_mode,
    const struct inq_save_file_id *expected_existing)
{
    if (!valid_mode(expected_mode) || !expected_existing || !expected_existing->valid)
        return INQ_SAVE_DELETE_FAILED;
    const char *base;
    char *parent_path = split_save_path(path, &base);
    int parent_fd = -1;
    if (parent_path && valid_save_basename(base))
        parent_fd = open_private_parent(parent_path, true);
    free(parent_path);
    if (parent_fd < 0)
        return INQ_SAVE_DELETE_FAILED;

    int lock_fd = -1;
    if (procfs_reopen_available(parent_fd))
        lock_fd = open_and_lock_save_lock(parent_fd);
    bool verified = false;
    struct stat parent_st, existing_st;
    bool missing;
    uint64_t existing_hash;
    if (lock_fd >= 0 && fstat(parent_fd, &parent_st) == 0 &&
        verify_existing_save(parent_fd, base, expected_mode, false, 0u,
                             &missing, &existing_st, &existing_hash) && !missing) {
        struct inq_save_file_id live_id = make_save_file_id(&parent_st, &existing_st, existing_hash);
        verified = save_file_id_equal(&live_id, expected_existing) &&
                   entry_matches_file_id(parent_fd, &parent_st, base, existing_hash,
                                         expected_existing);
    }
    /* 0700 excludes other users and .inqs.lock serializes cooperating writers.
     * Linux/POSIX lacks atomic inode-CAS unlink against uncooperative same-UID
     * writers, so callers keep the 0700 save directory dedicated to cooperating writers. */
    if (!verified || unlinkat(parent_fd, base, 0) != 0) {
        if (lock_fd >= 0)
            (void)close(lock_fd);
        (void)close(parent_fd);
        return INQ_SAVE_DELETE_FAILED;
    }
    bool synced = sync_fd(parent_fd);
    if (close(lock_fd) != 0)
        synced = false;
    if (close(parent_fd) != 0)
        synced = false;
    return synced ? INQ_SAVE_DELETE_OK : INQ_SAVE_DELETE_UNSYNCED;
}

bool inq_world_save_next_slot_index(const char *dir_path, uint64_t *out_index)
{
    if (out_index)
        *out_index = 0u;
    if (!dir_path || !out_index)
        return false;

    int parent_fd = open_private_parent(dir_path, false);
    DIR *dp = NULL;
    if (parent_fd >= 0 && procfs_reopen_available(parent_fd))
        dp = fdopendir(parent_fd);
    if (!dp) {
        if (parent_fd >= 0)
            (void)close(parent_fd);
        return false;
    }

    bool ok = false;
    struct slot_index_tracker tracker = {0};
    for (;;) {
        errno = 0;
        const struct dirent *de = readdir(dp);
        if (!de) {
            ok = (errno == 0);
            break;
        }
        slot_tracker_note(&tracker, de->d_name);
    }
    if (closedir(dp) != 0)
        ok = false;
    if (!ok)
        return false;
    return slot_tracker_next(&tracker, out_index);
}
#else
bool inq_world_save_disk_supported(void) { return false; }

void inq_world_save_slot_cache_destroy(struct inq_save_slot_cache *cache)
{
    (void)cache;
}

const struct inq_save_slot_entry *inq_world_save_slot_cache_entries(
    const struct inq_save_slot_cache *cache, size_t *out_count)
{
    (void)cache;
    if (out_count)
        *out_count = 0u;
    return NULL;
}

uint64_t inq_world_save_slot_cache_hash(const struct inq_save_slot_cache *cache)
{
    (void)cache;
    return inq_world_save_slots_hash(NULL, 0u);
}

bool inq_world_save_slot_cache_find(const struct inq_save_slot_cache *cache,
                                    const char *filename, size_t *out_index)
{
    (void)cache;
    (void)filename;
    (void)out_index;
    return false;
}

struct inq_save_dir_scan *inq_world_save_scan_begin_cached(
    const char *dir_path, enum inq_save_mode expected_mode,
    const struct inq_save_slot_cache *cache)
{
    (void)dir_path;
    (void)expected_mode;
    (void)cache;
    return NULL;
}

struct inq_save_dir_scan *inq_world_save_scan_begin_cached_ex(
    const char *dir_path, enum inq_save_mode expected_mode,
    const struct inq_save_slot_cache *cache, bool revalidate_contents)
{
    (void)dir_path;
    (void)expected_mode;
    (void)cache;
    (void)revalidate_contents;
    return NULL;
}

bool inq_world_save_scan_changed(const struct inq_save_dir_scan *scan)
{
    (void)scan;
    return false;
}

struct inq_save_slot_cache *inq_world_save_scan_take_cache(struct inq_save_dir_scan *scan)
{
    (void)scan;
    return NULL;
}

bool inq_world_save_scan_next_slot_index(const struct inq_save_dir_scan *scan, uint64_t *out_index)
{
    (void)scan;
    if (out_index)
        *out_index = 0u;
    return false;
}

bool inq_world_save_make_unique_slot_name(char *out_name, size_t out_cap)
{
    (void)out_name;
    (void)out_cap;
    return false;
}

bool inq_world_save_dir_stat_changed(const char *dir_path, struct inq_save_dir_cache *cache)
{
    (void)dir_path;
    if (cache)
        cache->valid = false;
    return false;
}

struct inq_save_dir_watch *inq_world_save_dir_watch_create(const char *dir_path)
{
    (void)dir_path;
    return NULL;
}

void inq_world_save_dir_watch_destroy(struct inq_save_dir_watch *watch)
{
    (void)watch;
}

bool inq_world_save_dir_watch_poll(struct inq_save_dir_watch *watch, const char *dir_path,
                                   bool *out_needs_scan)
{
    (void)watch;
    (void)dir_path;
    if (out_needs_scan)
        *out_needs_scan = true;
    return false;
}

bool inq_world_save_dir_changed(const char *dir_path, struct inq_save_dir_cache *cache)
{
    (void)dir_path;
    if (cache)
        cache->valid = false;
    return false;
}

bool inq_world_save_ensure_dir(const char *dir_path)
{
    (void)dir_path;
    return false;
}

bool inq_world_save_list_dir(const char *dir_path, enum inq_save_mode expected_mode,
                             struct inq_save_slot_entry *out_entries, size_t max_entries,
                             size_t *out_count)
{
    (void)dir_path;
    (void)expected_mode;
    (void)out_entries;
    (void)max_entries;
    if (out_count)
        *out_count = 0u;
    return false;
}

bool inq_world_save_list_dir_alloc(const char *dir_path, enum inq_save_mode expected_mode,
                                   struct inq_save_slot_entry **out_entries, size_t *out_count)
{
    (void)dir_path;
    (void)expected_mode;
    if (out_entries)
        *out_entries = NULL;
    if (out_count)
        *out_count = 0u;
    return false;
}

struct inq_save_dir_scan *inq_world_save_scan_begin(
    const char *dir_path, enum inq_save_mode expected_mode,
    const struct inq_save_slot_entry *prev_entries, size_t prev_count)
{
    (void)dir_path;
    (void)expected_mode;
    (void)prev_entries;
    (void)prev_count;
    return NULL;
}

enum inq_save_scan_status inq_world_save_scan_step(
    struct inq_save_dir_scan *scan, size_t max_decodes, uint64_t budget_ns)
{
    (void)scan;
    (void)max_decodes;
    (void)budget_ns;
    return INQ_SAVE_SCAN_FAILED;
}

bool inq_world_save_scan_take(struct inq_save_dir_scan *scan,
                              struct inq_save_slot_entry **out_entries, size_t *out_count)
{
    (void)scan;
    (void)out_entries;
    (void)out_count;
    return false;
}

void inq_world_save_scan_destroy(struct inq_save_dir_scan *scan)
{
    (void)scan;
}

enum inq_save_delete_status inq_world_save_delete_private_file(
    const char *path, enum inq_save_mode expected_mode,
    const struct inq_save_file_id *expected_existing)
{
    (void)path;
    (void)expected_mode;
    (void)expected_existing;
    return INQ_SAVE_DELETE_FAILED;
}

bool inq_world_save_next_slot_index(const char *dir_path, uint64_t *out_index)
{
    (void)dir_path;
    if (out_index)
        *out_index = 0u;
    return false;
}

enum inq_save_read_status inq_world_save_read_private_file_id_status(
    const char *path, enum inq_save_mode expected_mode,
    const struct inq_save_file_id *expected_existing,
    struct inq_world_save *out_save, struct inq_save_meta *out_meta)
{
    (void)path;
    (void)expected_mode;
    (void)expected_existing;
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
