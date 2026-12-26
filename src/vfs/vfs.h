/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef INQ_VFS_H
#define INQ_VFS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** Return the VFS component name. */
const char *inq_vfs_name(void);

/** Return the VFS API version. */
unsigned int inq_vfs_api_version(void);

#define INQ_DRPK_HEADER_LEN 6u
#define INQ_DRPK_FOOTER_LEN 16u
#define INQ_DRPK_ENTRY_LEN 24u
#define INQ_DRPK_XOR_KEY 0x4Au
#define INQ_DRPK_CHUNK_LZSS 0x40u
#define INQ_DRPK_CHUNK_RAW 0x80u
#define INQ_VFS_PATH_MAX 512u
/* Accommodates the largest localized GOG movie while bounding allocations. */
#define INQ_VFS_MAX_SINGLE_READ ((size_t)160u * 1024u * 1024u)

enum inq_vfs_error {
    INQ_VFS_OK = 0,
    INQ_VFS_ERR_INVALID_ARG,
    INQ_VFS_ERR_IO,
    INQ_VFS_ERR_NOMEM,
    INQ_VFS_ERR_BAD_MAGIC,
    INQ_VFS_ERR_BAD_HEADER,
    INQ_VFS_ERR_BAD_INDEX,
    INQ_VFS_ERR_BAD_PATH,
    INQ_VFS_ERR_BAD_CHUNK,
    INQ_VFS_ERR_SIZE_MISMATCH,
    INQ_VFS_ERR_NOT_FOUND,
    INQ_VFS_ERR_TOO_LARGE
};

enum inq_vfs_class_mask {
    INQ_VFS_CLASS_NONE = 0u,
    INQ_VFS_CLASS_PALADIN = 1u << 0,
    INQ_VFS_CLASS_PRIEST = 1u << 1,
    INQ_VFS_CLASS_THIEF = 1u << 2,
    INQ_VFS_CLASS_ALL = (1u << 0) | (1u << 1) | (1u << 2)
};

enum inq_vfs_act_mask {
    INQ_VFS_ACT_NONE = 0u,
    INQ_VFS_ACT_1 = 1u << 0,
    INQ_VFS_ACT_2 = 1u << 1,
    INQ_VFS_ACT_3 = 1u << 2,
    INQ_VFS_ACT_ALL = (1u << 0) | (1u << 1) | (1u << 2)
};

struct inq_vfs_mount_opts {
    unsigned int class_mask;
    unsigned int act_mask;
    bool include_audio;
    bool include_video;
};

struct inq_drpk_entry {
    uint32_t dir_offset;
    uint32_t name_offset;
    uint32_t uncompressed_size;
    uint32_t compressed_size;
    uint32_t data_offset;
    uint16_t first_chunk_len;
    uint16_t reserved;
};

struct inq_vfs_stat {
    uint32_t uncompressed_size;
    uint32_t compressed_size;
    size_t archive_index;
    size_t entry_index;
};

struct inq_drpk;
struct inq_vfs;

/** Fill opts with defaults (all classes, all acts, audio and video included). */
void inq_vfs_mount_opts_default(struct inq_vfs_mount_opts *opts);

/** Return a static human-readable string for an inq_vfs_error value. */
const char *inq_vfs_strerror(enum inq_vfs_error err);

/** Normalize raw_path ('\' -> '/', ASCII lowercase) and reject traversal or absolute paths. */
enum inq_vfs_error inq_vfs_normalize_path(const char *raw_path, char *out, size_t out_cap);

/** Decode an unmasked DRPK chunk stream from src[0..src_len) into dst[0..expected_len). */
enum inq_vfs_error inq_drpk_decompress_stream(const uint8_t *src, size_t src_len,
                                              uint8_t *dst, size_t expected_len,
                                              bool *used_cross_chunk_dist);

/** Open and validate a read-only DRPK archive. */
enum inq_vfs_error inq_drpk_open(const char *path, struct inq_drpk **out_arc);

/** Close an open DRPK archive and free all index resources. */
void inq_drpk_close(struct inq_drpk *arc);

/** Query archive header/footer counts and metadata. */
size_t inq_drpk_entry_count(const struct inq_drpk *arc);
uint32_t inq_drpk_max_uncompressed(const struct inq_drpk *arc);
uint32_t inq_drpk_dir_table_size(const struct inq_drpk *arc);
uint32_t inq_drpk_name_table_size(const struct inq_drpk *arc);

/** Retrieve validated raw entry metadata or normalized path by index. */
enum inq_vfs_error inq_drpk_entry_info(const struct inq_drpk *arc, size_t index,
                                       struct inq_drpk_entry *out);
enum inq_vfs_error inq_drpk_entry_path(const struct inq_drpk *arc, size_t index,
                                       char *out, size_t out_cap);

/** Read and decompress entry index into a newly malloc'd buffer (*out_buf). */
enum inq_vfs_error inq_drpk_read_entry(const struct inq_drpk *arc, size_t index,
                                       uint8_t **out_buf, size_t *out_len,
                                       bool *used_cross_chunk_dist);

/** Create/destroy an overlay VFS handle. */
struct inq_vfs *inq_vfs_create(void);
void inq_vfs_destroy(struct inq_vfs *vfs);

/** Mount a single archive atomically with later mounts overriding identical paths. */
enum inq_vfs_error inq_vfs_mount_archive(struct inq_vfs *vfs, const char *path);

/** Mount all *.dat archives in dir, optionally selecting a language archive set. */
enum inq_vfs_error inq_vfs_mount_dir_lang(struct inq_vfs *vfs, const char *dir,
                                          const char *lang_code);
/** Mount all *.dat archives in dir without language filtering. */
enum inq_vfs_error inq_vfs_mount_dir(struct inq_vfs *vfs, const char *dir);

/** Selectively scan gamedata_dir for *.dat archives in overlay precedence order. */
enum inq_vfs_error inq_vfs_mount_gamedata(struct inq_vfs *vfs, const char *gamedata_dir,
                                          const struct inq_vfs_mount_opts *opts);

/** Query mounted archive paths, unique normalized files, and override count. */
size_t inq_vfs_archive_count(const struct inq_vfs *vfs);
const char *inq_vfs_archive_path(const struct inq_vfs *vfs, size_t archive_index);
/** Borrow a read-only handle to a mounted archive (owned by vfs until inq_vfs_destroy). */
const struct inq_drpk *inq_vfs_archive(const struct inq_vfs *vfs, size_t archive_index);
size_t inq_vfs_file_count(const struct inq_vfs *vfs);
size_t inq_vfs_override_count(const struct inq_vfs *vfs);

/** Lookup, stat, and read normalized virtual paths with overlay precedence. */
bool inq_vfs_exists(const struct inq_vfs *vfs, const char *vpath);
enum inq_vfs_error inq_vfs_stat(const struct inq_vfs *vfs, const char *vpath,
                                struct inq_vfs_stat *out);
enum inq_vfs_error inq_vfs_read_alloc(const struct inq_vfs *vfs, const char *vpath,
                                      uint8_t **out_buf, size_t *out_len);

#endif /* INQ_VFS_H */
