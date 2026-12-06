/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef INQ_SIM_CLASSIC_SAVE_H
#define INQ_SIM_CLASSIC_SAVE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "sim/world_save_io.h"

enum { INQ_CLASSIC_INFO_SIZE = 117u, INQ_CLASSIC_SAVE_MAX_BYTES = 16u * 1024u * 1024u };

struct inq_classic_info {
    uint8_t game_type;
    int64_t saved_unix_sec;
    char level_name[100];
};

/* Decode a Classic info record. */
bool inq_classic_info_decode(const uint8_t *buf, size_t len, struct inq_classic_info *out);
/* Encode a Classic info record. */
bool inq_classic_info_encode(const struct inq_classic_info *info,
                             uint8_t out[INQ_CLASSIC_INFO_SIZE]);

/* Import a Classic save from memory.
 * Requires explicit <gameType>0</gameType> and validates active level_*.sta
 * headers when present in save.dpk. Derives max_hp, max_stamina, and max_mana
 * from class, level, con, and intel, using max(derived, current) for each cap.
 * Normalizes Classic potion IDs case-insensitively (Lektvar subtypes
 * 0xf5..0xf7 and named potion IDs). Sets native tick to 0 because the clocks
 * use different units. Preserves raw 64-bit <misGameTime> and <aiActTime>
 * counters as $cl_time 16-bit word flags (mis0..3 and ai0..3, respectively).
 * Rejects unidentified items in directly mapped equipment slots and preserves
 * mapped equipment durability via $eq_max and $eq_dur metadata flags.
 * Preserves an occupied second ring (slot 2) and occupied non-native equipment
 * slots (0, 11..15) by spilling them into inventory. Represents per-ID worn
 * durability losslessly with exact (q, q+1) pools per identification group,
 * failing closed on conflicting max_durability, invalid durability bounds,
 * or worn durability spread > 1. Emits matching $inv_* metadata flags for
 * live-world restore.
 * Also preserves all five (type, value) modifier pairs for mapped equipment
 * and backpack items via $eq_mt0..4/$eq_mv0..4 and $inv_mt0..4/$inv_mv0..4
 * metadata flags. Fails closed on non-zero unused 0xff modifier slots or
 * conflicting modifiers within a merged item stack.
 * out_save must be zero-initialized or hold an owned snapshot and is replaced
 * only on success. info_buf may be NULL with info_len == 0 when metadata
 * comes solely from save.dpk. out_meta may be NULL. */
bool inq_classic_save_import_buf(const uint8_t *dpk_buf, size_t dpk_len,
                                 const uint8_t *info_buf, size_t info_len,
                                 struct inq_world_save *out_save, struct inq_save_meta *out_meta);
/* Export a Classic save to memory.
 * Validates and encodes $eq_max and $eq_dur equipment durability alongside
 * $inv_* inventory metadata in being_0.stt. Both export functions fail closed
 * on orphaned or mismatched $eq_* flags, worn $eq_dur without $eq_max, all
 * unsupported scoped script_flags, malformed inventory pools, INQ_SAVE_MODE_ETERNAL,
 * level_delta_count > 0, dead NPCs, more than 256 expanded backpack items,
 * or non-derived custom resource caps.
 * Fails closed on non-zero save->tick (an untranslatable native fixed-tick
 * clock) or invalid or partial $cl_time flags. Re-emits validated $cl_time
 * counters to <misGameTime> and <aiActTime>.
 * Also validates and emits all five (type, value) modifier pairs from
 * $eq_mt0..4/$eq_mv0..4 and $inv_mt0..4/$inv_mv0..4. Fails closed on unpaired,
 * duplicate, out-of-range, orphaned, or potion-subtype-mismatched modifier
 * flags, or non-zero unused 0xff modifier slots.
 * On success the caller owns *out_dpk_buf and must free it. */
bool inq_classic_save_export_buf(const struct inq_world_save *save,
                                 const struct inq_save_meta *meta, uint8_t **out_dpk_buf,
                                 size_t *out_dpk_len, uint8_t out_info[INQ_CLASSIC_INFO_SIZE]);

/* Check whether path identifies a Classic save. */
bool inq_classic_save_probe_path(const char *path);
/* Import a Classic save from path. */
bool inq_classic_save_import_path(const char *path, struct inq_world_save *out_save,
                                  struct inq_save_meta *out_meta);
/* Export a Classic save to dir_path.
 * Atomically publishes info.dat and save.dpk from a staged sibling directory
 * with a single renameat2 directory swap (RENAME_NOREPLACE or RENAME_EXCHANGE).
 * Refuses symlinks, non-directories, or target directories with unexpected
 * entries. After RENAME_EXCHANGE, pins the exchanged old directory by fd and
 * verifies it contains no unexpected entries before deleting its info.dat and
 * save.dpk. Rolls back the exchange on mismatch. */
bool inq_classic_save_export_dir(const char *dir_path, const struct inq_world_save *save,
                                 const struct inq_save_meta *meta);

#endif /* INQ_SIM_CLASSIC_SAVE_H */
