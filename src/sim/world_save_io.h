/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef INQ_SIM_WORLD_SAVE_IO_H
#define INQ_SIM_WORLD_SAVE_IO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "sim/world.h"

enum { INQ_SAVE_FORMAT_VERSION = 2u };
#define INQ_SAVE_MAX_FILE_BYTES ((size_t)16u * 1024u * 1024u)

enum inq_save_mode { INQ_SAVE_MODE_CLASSIC = 0u, INQ_SAVE_MODE_ETERNAL = 1u };

enum inq_save_write_status {
    INQ_SAVE_WRITE_OK = 0,       /* file written, synced, published, and parent directory synced */
    INQ_SAVE_WRITE_UNSYNCED = 1, /* file written, synced, and published, but parent sync/close failed */
    INQ_SAVE_WRITE_FAILED = 2,   /* failed without modifying the target path */
    INQ_SAVE_WRITE_UNKNOWN = 3,  /* publication failed and its outcome is uncertain */
    INQ_SAVE_WRITE_EXISTS = 4   /* no-overwrite write refused an existing target */
};

struct inq_save_meta {
    enum inq_save_mode mode;
    int64_t saved_unix_sec;
    uint8_t player_class; /* 0 = Paladin, 1 = Priest, 2 = Thief */
    uint8_t lang;         /* enum inq_lang, 0..3 */
    char label[64];
    char level_name[64];
    int32_t level, hp, max_hp, gold;
    uint64_t tick;
};

/* The encode/decode memory codec is portable C11.
 * meta may be NULL to use INQ_SAVE_MODE_CLASSIC with metadata populated from the save.
 * When meta is non-NULL, meta->player_class must equal save->player_class.
 * On success the caller owns *out_buf and must free it. */
bool inq_world_save_encode(const struct inq_world_save *save, const struct inq_save_meta *meta,
                           uint8_t **out_buf, size_t *out_len);
/* Decodes format v1 and v2. V1 always normalizes out_save->player_class and
 * out_meta->player_class (when provided) to INQ_CLASS_PALADIN (0). V1 also sets
 * portrait_index = 0, difficulty = 1, and an empty player_name, which resolves
 * to "Paladin" on restore.
 * out_save must be zero-initialized or hold an owned snapshot. out_meta may be NULL. */
bool inq_world_save_decode(const uint8_t *buf, size_t len, enum inq_save_mode expected_mode,
                           struct inq_world_save *out_save, struct inq_save_meta *out_meta);
/* Checks compile-time O_PATH support and runtime /proc/self/fd accessibility. */
bool inq_world_save_disk_supported(void);

/* meta may be NULL to use INQ_SAVE_MODE_CLASSIC with metadata populated from the save.
 * Requires accessible /proc/self/fd and an existing writable, user-owned, private
 * (0700) parent directory reached via safe non-symlink ancestors.
 * The dedicated 0700 save directory reserves .inqs.lock and .inqs.tmp for internal atomic save I/O.
 * Serializes cooperating writers via flock(LOCK_EX | LOCK_NB) on a persistent
 * 0600 user-owned .inqs.lock file in the parent directory. Callers must exclude
 * uncooperative external writers from the save directory.
 * Rejects reserved names (., .., .inqs.lock, .inqs.tmp, .inqs.tmp.*), non-regular entries,
 * unrelated or corrupt files, opposite-mode saves, and different-class saves
 * with INQ_SAVE_WRITE_FAILED
 * (preserving damaged files for manual inspection rather than silently overwriting them).
 * Publishes atomically after file fsync, then fsyncs the parent directory. */
enum inq_save_write_status inq_world_save_write_file(const char *path,
                                                     const struct inq_world_save *save,
                                                     const struct inq_save_meta *meta);
struct inq_save_file_id {
    bool valid;
    uint64_t parent_dev, parent_ino, dev, ino, nlink, size;
    uint32_t file_mode, uid;
    int64_t mtime_sec, mtime_nsec, ctime_sec, ctime_nsec;
    uint64_t content_hash;
};

/* The legacy wrapper (true, NULL, NULL) also rejects different-class saves.
 * All forms return INQ_SAVE_WRITE_FAILED for non-private, unrelated or corrupt
 * targets and opposite-mode saves.
 * With (false, NULL), atomically create if absent. For an existing private
 * same-mode save of any valid class, return INQ_SAVE_WRITE_EXISTS and report
 * its identity in out_existing if provided.
 * A non-NULL expected_existing requires allow_overwrite and a valid identity,
 * otherwise return INQ_SAVE_WRITE_FAILED. Overwrite a private same-mode save
 * of any valid class only when its live identity matches. On a valid mismatch,
 * return INQ_SAVE_WRITE_EXISTS and report the live identity without modifying
 * the file. If absent, publish without replacement and re-verify on EEXIST.
 * out_existing, when provided, is cleared unless an identity is reported.
 * expected_existing and out_existing may safely alias the same struct inq_save_file_id. */
enum inq_save_write_status inq_world_save_write_file_ex(const char *path,
                                                        const struct inq_world_save *save,
                                                        const struct inq_save_meta *meta,
                                                        bool allow_overwrite,
                                                        const struct inq_save_file_id *expected_existing,
                                                        struct inq_save_file_id *out_existing);
/* Read-only preflight for inq_world_save_write_file. Verifies the parent directory,
 * /proc/self/fd, any existing .inqs.lock or .inqs.tmp, and any existing target save without
 * creating files or acquiring locks. On failure, writes a short reason to err_buf
 * if supplied with a nonzero err_cap. inq_world_save_check_path forwards with
 * require_same_class = true. With require_same_class = false, any valid private
 * same-mode save is accepted regardless of class. Parent, procfs, lock, staging,
 * corrupt-save and opposite-mode errors are still reported. */
bool inq_world_save_check_path(const char *path, enum inq_save_mode mode,
                              uint8_t player_class,
                              char *err_buf, size_t err_cap);
bool inq_world_save_check_path_ex(const char *path, enum inq_save_mode mode,
                                 bool require_same_class, uint8_t player_class,
                                 char *err_buf, size_t err_cap);
/* Decodes format v1 and v2 with the same v1 defaults as inq_world_save_decode.
 * Requires accessible /proc/self/fd and a non-symlink regular file.
 * out_save must be zero-initialized or hold an owned snapshot. out_meta may be NULL. */
bool inq_world_save_read_file(const char *path, enum inq_save_mode expected_mode,
                              struct inq_world_save *out_save, struct inq_save_meta *out_meta);
/* Decodes format v1 and v2 like inq_world_save_read_file. Also requires a user-owned private (0700)
 * parent directory with R_OK | X_OK access and a non-reserved save basename
 * (for F9 --save-file quickload). Read-only mounts are supported. */
bool inq_world_save_read_private_file(const char *path, enum inq_save_mode expected_mode,
                                      struct inq_world_save *out_save,
                                      struct inq_save_meta *out_meta);
enum inq_save_read_status {
    INQ_SAVE_READ_OK = 0,
    INQ_SAVE_READ_MISSING,
    INQ_SAVE_READ_FAILED
};
/* Same private-file checks. Pass NULL for out_save to validate and optionally
 * read metadata without allocating or modifying a caller-owned snapshot. */
enum inq_save_read_status inq_world_save_read_private_file_status(
    const char *path, enum inq_save_mode expected_mode,
    struct inq_world_save *out_save, struct inq_save_meta *out_meta);

struct inq_save_probe_cache {
    bool valid;
    bool exists;
    enum inq_save_mode mode;
    enum inq_save_read_status status;
    uint64_t parent_dev;
    uint64_t parent_ino;
    uint64_t dev;
    uint64_t ino;
    uint64_t nlink;
    uint64_t size;
    uint32_t file_mode;
    uint32_t uid;
    int64_t mtime_sec;
    int64_t mtime_nsec;
    int64_t ctime_sec;
    int64_t ctime_nsec;
};

enum inq_save_read_status inq_world_save_probe_private_file_cached(
    const char *path, enum inq_save_mode expected_mode,
    struct inq_save_probe_cache *cache);
/* Reads metadata from format v1 and v2 saves.
 * Requires accessible /proc/self/fd, a non-symlink regular file, and a non-NULL out_meta. */
bool inq_world_save_read_meta(const char *path, struct inq_save_meta *out_meta);

#endif
