/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef INQ_SIM_WORLD_SAVE_IO_H
#define INQ_SIM_WORLD_SAVE_IO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "sim/world.h"

enum { INQ_SAVE_FORMAT_VERSION = 4u };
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
/* Decodes format v1, v2, and v3. V1 always normalizes out_save->player_class and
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

enum { INQ_SAVE_SLOT_NAME_MAX = 256u, INQ_SAVE_SLOT_LIST_MAX = 32u };

struct inq_save_slot_entry {
    char filename[INQ_SAVE_SLOT_NAME_MAX];
    struct inq_save_meta meta;
    struct inq_save_file_id id;
};

struct inq_hash64;
struct inq_save_slot_cache;

void inq_world_save_slot_hash_entry(struct inq_hash64 *hash,
                                    const struct inq_save_slot_entry *slot);
uint64_t inq_world_save_slots_hash(const struct inq_save_slot_entry *slots, size_t count);
void inq_world_save_slot_cache_destroy(struct inq_save_slot_cache *cache);
const struct inq_save_slot_entry *inq_world_save_slot_cache_entries(
    const struct inq_save_slot_cache *cache, size_t *out_count);
uint64_t inq_world_save_slot_cache_hash(const struct inq_save_slot_cache *cache);
bool inq_world_save_slot_cache_find(const struct inq_save_slot_cache *cache,
                                    const char *filename, size_t *out_index);

/* Create missing directories with mode 0700 and verify the private save
 * directory is writable. Reject symlinks, "..", and unsafe ancestors.
 * Creating missing directories requires readable immediate parents for fsync
 * durability. Existing intermediate ancestors need only search permission
 * (opened with O_PATH).
 * Creating missing directories under a restrictive umask that masks owner
 * 0700 bits requires filesystem RENAME_NOREPLACE support. */
bool inq_world_save_ensure_dir(const char *dir_path);

struct inq_save_dir_cache {
    bool valid;
    uint64_t dev;
    uint64_t ino;
    uint64_t nlink;
    int64_t mtime_sec;
    int64_t mtime_nsec;
    int64_t ctime_sec;
    int64_t ctime_nsec;
    uint64_t entries_count;
    uint64_t entries_sum;
    uint64_t entries_xor;
};

/* Snapshot the private 0700 directory metadata and fstatat(..., AT_SYMLINK_NOFOLLOW)
 * metadata of all non-hidden .inqs candidates. Detect in-place edits, truncations,
 * chmod, additions, and deletions without opening or decoding save files.
 * Update *cache when supplied. Return true if metadata changed, the cache was
 * invalid or absent, or the directory is inaccessible. Unsupported builds
 * return false and invalidate the cache. */
bool inq_world_save_dir_changed(const char *dir_path, struct inq_save_dir_cache *cache);

/* O(1) parent-directory metadata check (no directory walk or per-entry stat).
 * Returns true if the directory's own dev/ino/nlink/mtime/ctime changed, the
 * cache is invalid or absent, or the directory is inaccessible; updates the
 * directory fields in *cache on success. Unsupported builds return false
 * and invalidate *cache. */
bool inq_world_save_dir_stat_changed(const char *dir_path, struct inq_save_dir_cache *cache);

struct inq_save_dir_watch;

/* Watch the private save directory for changes. Return NULL on failure or
 * on unsupported builds. */
struct inq_save_dir_watch *inq_world_save_dir_watch_create(const char *dir_path);

/* Release the directory watch. Accepts NULL. */
void inq_world_save_dir_watch_destroy(struct inq_save_dir_watch *watch);

/* Poll for changes without walking the directory. Return true while the watch
 * is usable. Set *out_needs_scan on changes or failure when supplied. */
bool inq_world_save_dir_watch_poll(struct inq_save_dir_watch *watch, const char *dir_path,
                                   bool *out_needs_scan);

/* Scan all raw directory entries in the private save directory (regardless of
 * file type, permissions, validity, or save mode) matching save_<digits>.inqs
 * (ASCII case-insensitive) to choose the next index (1 if none). If both
 * highest indices are occupied, try the lowest free index in 1..1024.
 * On failure, set *out_index to zero if provided. */
bool inq_world_save_next_slot_index(const char *dir_path, uint64_t *out_index);

/* Generate a random save_u<16 hex digits>.inqs basename. */
bool inq_world_save_make_unique_slot_name(char *out_name, size_t out_cap);

/* List valid private, non-hidden .inqs saves of the expected mode, sorted by descending
 * saved_unix_sec, descending tick, then ascending filename. With out_entries,
 * write at most max_entries and report the number written in out_count.
 * With NULL out_entries, report the total matching count. out_count may be NULL. */
bool inq_world_save_list_dir(const char *dir_path, enum inq_save_mode expected_mode,
                             struct inq_save_slot_entry *out_entries, size_t max_entries,
                             size_t *out_count);

/* List all valid private, non-hidden .inqs saves of the expected mode, newest-first
 * with the same ordering as inq_world_save_list_dir. Both output pointers are
 * required. The caller must free() the returned array. An empty list sets
 * *out_entries = NULL and *out_count = 0. */
bool inq_world_save_list_dir_alloc(const char *dir_path, enum inq_save_mode expected_mode,
                                   struct inq_save_slot_entry **out_entries,
                                   size_t *out_count);

enum inq_save_scan_status {
    INQ_SAVE_SCAN_PENDING = 0,
    INQ_SAVE_SCAN_DONE = 1,
    INQ_SAVE_SCAN_FAILED = 2
};

struct inq_save_dir_scan;

/* Start an incremental scan of the private 0700 save directory for saves of
 * expected_mode. When prev_entries is supplied, unchanged entries matching
 * filename and fstatat metadata are reused without reopening or decoding.
 * Returns NULL on immediate open/allocation failure. */
struct inq_save_dir_scan *inq_world_save_scan_begin(
    const char *dir_path, enum inq_save_mode expected_mode,
    const struct inq_save_slot_entry *prev_entries, size_t prev_count);

/* Keep cache alive until the scan completes or is destroyed. Pass NULL for
 * an initial scan. */
struct inq_save_dir_scan *inq_world_save_scan_begin_cached(
    const char *dir_path, enum inq_save_mode expected_mode,
    const struct inq_save_slot_cache *cache);

/* Like inq_world_save_scan_begin_cached, except revalidate_contents == true
 * re-reads and re-verifies every candidate file under the step budget instead of
 * reusing entries on matching stat metadata alone. When all valid and invalid
 * entries still match cache, inq_world_save_scan_changed(scan) remains false. */
struct inq_save_dir_scan *inq_world_save_scan_begin_cached_ex(
    const char *dir_path, enum inq_save_mode expected_mode,
    const struct inq_save_slot_cache *cache, bool revalidate_contents);

/* A completed unchanged scan leaves the original cache with the caller.
 * A completed changed scan can transfer its results once. */
bool inq_world_save_scan_changed(const struct inq_save_dir_scan *scan);
struct inq_save_slot_cache *inq_world_save_scan_take_cache(struct inq_save_dir_scan *scan);

/* Advance an active scan, decoding at most max_decodes new/changed files.
 * budget_ns is a cooperative soft budget in monotonic nanoseconds (0 = unlimited),
 * checked between directory entries, 16 KiB read/hash chunks, and decode/sort/merge
 * steps. I/O is single-threaded and cooperative. Individual kernel calls and
 * final record validation complete atomically within their step. */
enum inq_save_scan_status inq_world_save_scan_step(
    struct inq_save_dir_scan *scan, size_t max_decodes, uint64_t budget_ns);

/* Use the raw directory names from a completed scan to choose the next index.
 * If both highest indices are occupied, try the lowest free index in 1..1024.
 * On failure, set *out_index to zero if provided. */
bool inq_world_save_scan_next_slot_index(const struct inq_save_dir_scan *scan,
                                        uint64_t *out_index);

/* Transfer ownership of changed, newest-first results after INQ_SAVE_SCAN_DONE.
 * Caller must free(*out_entries). Empty list sets *out_entries = NULL, *out_count = 0. */
bool inq_world_save_scan_take(struct inq_save_dir_scan *scan,
                              struct inq_save_slot_entry **out_entries,
                              size_t *out_count);

/* Release an active or completed scan and any untaken results. */
void inq_world_save_scan_destroy(struct inq_save_dir_scan *scan);

enum inq_save_delete_status {
    INQ_SAVE_DELETE_OK = 0,       /* file verified, unlinked, and parent directory synced */
    INQ_SAVE_DELETE_UNSYNCED = 1, /* file verified and unlinked, but parent sync/close failed */
    INQ_SAVE_DELETE_FAILED = 2    /* failed without removing the target file */
};

/* Under the 0700 directory save lock (.inqs.lock), verify that path is a
 * private save of expected_mode matching expected_existing, then unlink it
 * and fsync the parent directory. Callers must exclude uncooperative external
 * writers from the dedicated 0700 save directory. */
enum inq_save_delete_status inq_world_save_delete_private_file(
    const char *path, enum inq_save_mode expected_mode,
    const struct inq_save_file_id *expected_existing);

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
    INQ_SAVE_READ_FAILED,
    INQ_SAVE_READ_CHANGED
};
/* Same private-file checks. Pass NULL for out_save to validate and optionally
 * read metadata without allocating or modifying a caller-owned snapshot. */
enum inq_save_read_status inq_world_save_read_private_file_status(
    const char *path, enum inq_save_mode expected_mode,
    struct inq_world_save *out_save, struct inq_save_meta *out_meta);

/* With a non-NULL expected_existing, missing targets return INQ_SAVE_READ_MISSING.
 * Non-private, symlink, unreadable, or invalid-size targets return INQ_SAVE_READ_FAILED.
 * A readable private target whose live identity differs returns INQ_SAVE_READ_CHANGED
 * without modifying out_save or out_meta. */
enum inq_save_read_status inq_world_save_read_private_file_id_status(
    const char *path, enum inq_save_mode expected_mode,
    const struct inq_save_file_id *expected_existing,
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
