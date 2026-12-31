#ifdef __APPLE__
#define _DARWIN_C_SOURCE 1
#endif
/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef _WIN32
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#ifndef _FILE_OFFSET_BITS
#define _FILE_OFFSET_BITS 64
#endif
#endif

#include "vfs/vfs.h"
#include "core/core.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifndef _WIN32
#include <dirent.h>
#include <unistd.h>
#define VFS_HOST_SEPARATOR '/'
#endif
#ifdef _WIN32
#include <io.h>
#include <limits.h>
#include <wchar.h>
#include <windows.h>
#define close _close
#define VFS_HOST_SEPARATOR '\\'
#endif

#ifdef _WIN32
static wchar_t *vfs_utf8_to_wide(const char *utf8, enum inq_vfs_error *out_err)
{
    if (!utf8 || !*utf8) { *out_err = INQ_VFS_ERR_IO; return NULL; }
    int chars = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, NULL, 0);
    if (chars <= 0) { *out_err = INQ_VFS_ERR_IO; return NULL; }
    wchar_t *wide = malloc((size_t)chars * sizeof(wchar_t));
    if (!wide) { *out_err = INQ_VFS_ERR_NOMEM; return NULL; }
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, wide, chars) <= 0) {
        free(wide);
        *out_err = INQ_VFS_ERR_IO;
        return NULL;
    }
    return wide;
}

static char *vfs_wide_to_utf8_alloc(const wchar_t *wide, enum inq_vfs_error *out_err)
{
    int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, -1, NULL, 0,
                                    NULL, NULL);
    if (bytes <= 0) { *out_err = INQ_VFS_ERR_IO; return NULL; }
    char *utf8 = malloc((size_t)bytes);
    if (!utf8) { *out_err = INQ_VFS_ERR_NOMEM; return NULL; }
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, -1, utf8, bytes,
                            NULL, NULL) <= 0) {
        free(utf8);
        *out_err = INQ_VFS_ERR_IO;
        return NULL;
    }
    return utf8;
}
#endif

#define INQ_DRPK_MAX_FILES 500000u
#define INQ_DRPK_MAX_TABLE_BYTES ((size_t)16u * 1024u * 1024u)
#define INQ_DRPK_MAX_INDEX_BYTES ((size_t)32u * 1024u * 1024u)
#define INQ_VFS_MAX_ARCHIVES 256u
#define INQ_VFS_MAX_CAND_BYTES ((size_t)256u * 1024u)
#define INQ_VFS_MAX_TOTAL_FILES 500000u
#define INQ_VFS_MAX_INDEX_BYTES ((size_t)48u * 1024u * 1024u)

struct inq_drpk {
    int fd;
    char *path;
    uint32_t file_count;
    uint32_t dir_table_size;
    uint32_t name_table_size;
    uint32_t max_uncompressed_size;
    uint64_t file_size;
    uint64_t entry_table_offset;
    size_t index_bytes;
    struct inq_drpk_entry *entries;
    uint8_t *dir_buf;
    uint8_t *name_buf;
};

static uint64_t vfs_hash_path(const char *p, size_t len)
{
    struct inq_hash64 h;
    inq_hash64_init(&h);
    inq_hash64_bytes(&h, p, len);
    return inq_hash64_finish(&h);
}

struct inq_vfs_entry {
    uint64_t hash;
    uint32_t archive_index;
    uint32_t entry_index;
};

struct inq_vfs {
    struct inq_drpk **archives;
    size_t archive_count;
    size_t archive_cap;
    struct inq_vfs_entry *index;
    size_t index_cap;
    uint32_t *hash_slots;
    size_t hash_mask;
    size_t unique_count;
    size_t override_count;
    size_t total_entries;
    size_t index_bytes;
};

static uint16_t read_u16_le(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t read_u32_le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static unsigned char ascii_lower_byte(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') ? (unsigned char)(c + ('a' - 'A')) : c;
}

static int ascii_strcasecmp_vfs(const char *a, const char *b)
{
    while (*a && *b) {
        unsigned char ca = ascii_lower_byte((unsigned char)*a);
        unsigned char cb = ascii_lower_byte((unsigned char)*b);
        if (ca != cb) return (int)ca - (int)cb;
        ++a;
        ++b;
    }
    return (int)ascii_lower_byte((unsigned char)*a) -
           (int)ascii_lower_byte((unsigned char)*b);
}

static bool pread_all(int fd, uint8_t *buf, size_t len, uint64_t off)
{
#ifdef _WIN32
    // CRT descriptors use a shared cursor. Hold the lock through its restoration.
    static SRWLOCK read_lock = SRWLOCK_INIT;
    if (len == 0u) return true;
    if (off > INT64_MAX || len - 1u > (uint64_t)INT64_MAX - off) return false;

    AcquireSRWLockExclusive(&read_lock);
    int64_t cursor = _lseeki64(fd, 0, SEEK_CUR);
    size_t done = 0u;
    bool ok = cursor >= 0 && _lseeki64(fd, (int64_t)off, SEEK_SET) >= 0;
    if (ok) {
        while (done < len) {
            size_t remaining = len - done;
            unsigned int chunk = remaining > INT_MAX ? INT_MAX : (unsigned int)remaining;
            int n = _read(fd, buf + done, chunk);
            if (n <= 0) break;
            done += (size_t)n;
        }
        bool restored = _lseeki64(fd, cursor, SEEK_SET) >= 0;
        ok = done == len && restored;
    }
    ReleaseSRWLockExclusive(&read_lock);
    return ok;
#endif
#ifndef _WIN32
    size_t done = 0u;
    while (done < len) {
        ssize_t n = pread(fd, buf + done, len - done, (off_t)(off + done));
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        done += (size_t)n;
    }
    return true;
#endif
}

static char *vfs_strdup(const char *s)
{
    size_t n = strlen(s);
    char *out = malloc(n + 1u);
    if (!out) return NULL;
    memcpy(out, s, n + 1u);
    return out;
}

const char *inq_vfs_name(void)
{
    return "vfs";
}

unsigned int inq_vfs_api_version(void)
{
    return 1u;
}

void inq_vfs_mount_opts_default(struct inq_vfs_mount_opts *opts)
{
    if (!opts) return;
    opts->class_mask = INQ_VFS_CLASS_ALL;
    opts->act_mask = INQ_VFS_ACT_ALL;
    opts->include_audio = true;
    opts->include_video = true;
}

const char *inq_vfs_strerror(enum inq_vfs_error err)
{
    switch (err) {
    case INQ_VFS_OK: return "ok";
    case INQ_VFS_ERR_INVALID_ARG: return "invalid argument";
    case INQ_VFS_ERR_IO: return "I/O error";
    case INQ_VFS_ERR_NOMEM: return "out of memory";
    case INQ_VFS_ERR_BAD_MAGIC: return "bad DRPK magic";
    case INQ_VFS_ERR_BAD_HEADER: return "corrupt DRPK header or footer";
    case INQ_VFS_ERR_BAD_INDEX: return "corrupt DRPK index table";
    case INQ_VFS_ERR_BAD_PATH: return "invalid or unsafe archive path";
    case INQ_VFS_ERR_BAD_CHUNK: return "corrupt DRPK chunk stream";
    case INQ_VFS_ERR_SIZE_MISMATCH: return "uncompressed size mismatch";
    case INQ_VFS_ERR_NOT_FOUND: return "virtual path or archive not found";
    case INQ_VFS_ERR_TOO_LARGE: return "archive or entry exceeds size bound";
    default: return "unknown error";
    }
}

enum inq_vfs_error inq_vfs_normalize_path(const char *raw_path, char *out, size_t out_cap)
{
    if (!raw_path || !out || out_cap == 0u) return INQ_VFS_ERR_INVALID_ARG;
    if (raw_path[0] == '\0') return INQ_VFS_ERR_BAD_PATH;
    if (raw_path[0] == '/' || raw_path[0] == '\\') return INQ_VFS_ERR_BAD_PATH;
    if (((raw_path[0] >= 'a' && raw_path[0] <= 'z') ||
         (raw_path[0] >= 'A' && raw_path[0] <= 'Z')) && raw_path[1] == ':') {
        return INQ_VFS_ERR_BAD_PATH;
    }

    size_t out_len = 0u;
    size_t seg_start = 0u;
    for (size_t i = 0u; ; ++i) {
        unsigned char c = (unsigned char)raw_path[i];
        bool at_end = (c == '\0');
        bool is_sep = (c == '/' || c == '\\');
        if (!at_end && !is_sep) {
            if (c < 0x20u || c == 0x7Fu) return INQ_VFS_ERR_BAD_PATH;
            if (out_len + 1u >= out_cap || out_len + 1u >= INQ_VFS_PATH_MAX)
                return INQ_VFS_ERR_TOO_LARGE;
            out[out_len++] = (char)ascii_lower_byte(c);
            continue;
        }
        size_t seg_len = out_len - seg_start;
        if (seg_len == 0u) return INQ_VFS_ERR_BAD_PATH;
        if ((seg_len == 1u && out[seg_start] == '.') ||
            (seg_len == 2u && out[seg_start] == '.' && out[seg_start + 1u] == '.')) {
            return INQ_VFS_ERR_BAD_PATH;
        }
        if (at_end) break;
        if (out_len + 1u >= out_cap || out_len + 1u >= INQ_VFS_PATH_MAX)
            return INQ_VFS_ERR_TOO_LARGE;
        out[out_len++] = '/';
        seg_start = out_len;
    }
    out[out_len] = '\0';
    return INQ_VFS_OK;
}

static enum inq_vfs_error drpk_decode_chunk(const uint8_t *chunk, size_t chunk_len,
                                            uint8_t *dst, size_t expected_len,
                                            size_t *io_out_pos,
                                            bool *used_cross_chunk_dist)
{
    if (chunk_len < 1u) return INQ_VFS_ERR_BAD_CHUNK;
    size_t pos = 1u;
    uint8_t flag = chunk[0];
    size_t out_pos = *io_out_pos;
    size_t chunk_out_start = out_pos;

    if (flag == INQ_DRPK_CHUNK_RAW) {
        if (chunk_len < 2u) return INQ_VFS_ERR_BAD_CHUNK;
        size_t raw_len = chunk_len - pos;
        if (raw_len > expected_len - out_pos) return INQ_VFS_ERR_SIZE_MISMATCH;
        memcpy(dst + out_pos, chunk + pos, raw_len);
        *io_out_pos = out_pos + raw_len;
        return INQ_VFS_OK;
    }
    if (flag != INQ_DRPK_CHUNK_LZSS || chunk_len < 4u) return INQ_VFS_ERR_BAD_CHUNK;

    while (pos < chunk_len) {
        if (chunk_len - pos < 2u) return INQ_VFS_ERR_BAD_CHUNK;
        uint16_t ctrl = (uint16_t)(((uint16_t)chunk[pos] << 8) | chunk[pos + 1u]);
        pos += 2u;
        if (pos >= chunk_len) return INQ_VFS_ERR_BAD_CHUNK;
        for (unsigned k = 0u; k < 16u && pos < chunk_len; ++k) {
            if ((ctrl & (uint16_t)(0x8000u >> k)) == 0u) {
                if (out_pos >= expected_len) return INQ_VFS_ERR_SIZE_MISMATCH;
                dst[out_pos++] = chunk[pos++];
            } else {
                if (chunk_len - pos < 2u) return INQ_VFS_ERR_BAD_CHUNK;
                uint8_t b0 = chunk[pos++];
                uint8_t b1 = chunk[pos++];
                size_t dist = ((size_t)b0 << 4) | ((size_t)b1 >> 4);
                if (dist == 0u) {
                    if (chunk_len - pos < 2u) return INQ_VFS_ERR_BAD_CHUNK;
                    uint8_t b2 = chunk[pos++];
                    uint8_t b3 = chunk[pos++];
                    size_t rlen = (((size_t)b1 & 0x0Fu) << 8) + (size_t)b2 + 16u;
                    if (rlen > expected_len - out_pos)
                        return INQ_VFS_ERR_SIZE_MISMATCH;
                    memset(dst + out_pos, (int)b3, rlen);
                    out_pos += rlen;
                } else {
                    size_t mlen = ((size_t)b1 & 0x0Fu) + 3u;
                    if (dist > out_pos) return INQ_VFS_ERR_BAD_CHUNK;
                    if (mlen > expected_len - out_pos)
                        return INQ_VFS_ERR_SIZE_MISMATCH;
                    if (used_cross_chunk_dist && dist > (out_pos - chunk_out_start))
                        *used_cross_chunk_dist = true;
                    if (dist >= mlen) {
                        memcpy(dst + out_pos, dst + out_pos - dist, mlen);
                    } else if (dist == 1u) {
                        memset(dst + out_pos, dst[out_pos - 1u], mlen);
                    } else {
                        for (size_t m = 0u; m < mlen; ++m)
                            dst[out_pos + m] = dst[out_pos + m - dist];
                    }
                    out_pos += mlen;
                }
            }
        }
    }

    if (out_pos == chunk_out_start) return INQ_VFS_ERR_BAD_CHUNK;
    *io_out_pos = out_pos;
    return INQ_VFS_OK;
}

enum inq_vfs_error inq_drpk_decompress_stream(const uint8_t *src, size_t src_len,
                                              uint8_t *dst, size_t expected_len,
                                              bool *used_cross_chunk_dist)
{
    if (used_cross_chunk_dist) *used_cross_chunk_dist = false;
    if ((src_len > 0u && !src) || (expected_len > 0u && !dst))
        return INQ_VFS_ERR_INVALID_ARG;
    if (expected_len == 0u && src_len == 0u) return INQ_VFS_OK;

    size_t pos = 0u;
    size_t out_pos = 0u;
    while (pos < src_len) {
        if (src_len - pos < 2u) return INQ_VFS_ERR_BAD_CHUNK;
        uint16_t clen = read_u16_le(src + pos);
        pos += 2u;
        if (clen == 0u) {
            if (pos != src_len) return INQ_VFS_ERR_BAD_CHUNK;
            break;
        }
        if ((size_t)clen > src_len - pos) return INQ_VFS_ERR_BAD_CHUNK;
        enum inq_vfs_error err = drpk_decode_chunk(src + pos, (size_t)clen, dst, expected_len,
                                                   &out_pos, used_cross_chunk_dist);
        if (err != INQ_VFS_OK) return err;
        pos += (size_t)clen;
    }

    if (out_pos != expected_len) return INQ_VFS_ERR_SIZE_MISMATCH;
    return INQ_VFS_OK;
}

static void xor_decode_buf(uint8_t *buf, size_t len)
{
    const uint64_t key = (uint64_t)(uint8_t)INQ_DRPK_XOR_KEY * UINT64_C(0x0101010101010101);
    size_t i = 0u;
    for (; len - i >= sizeof key; i += sizeof key) {
        uint64_t word = 0u;
        memcpy(&word, buf + i, sizeof word);
        word ^= key;
        memcpy(buf + i, &word, sizeof word);
    }
    for (; i < len; ++i) buf[i] ^= INQ_DRPK_XOR_KEY;
}

static enum inq_vfs_error join_and_normalize_entry(const char *dir, const char *name,
                                                 char *out, size_t out_cap)
{
    if (!name || name[0] == '\0') return INQ_VFS_ERR_BAD_PATH;
    size_t dl = strnlen(dir, INQ_VFS_PATH_MAX);
    size_t nl = strnlen(name, INQ_VFS_PATH_MAX);
    if (dl >= INQ_VFS_PATH_MAX || nl >= INQ_VFS_PATH_MAX)
        return INQ_VFS_ERR_BAD_PATH;
    if (dl == 0u) return inq_vfs_normalize_path(name, out, out_cap);
    if (dl + 1u + nl >= INQ_VFS_PATH_MAX) return INQ_VFS_ERR_BAD_PATH;
    char joined[INQ_VFS_PATH_MAX];
    memcpy(joined, dir, dl);
    joined[dl] = '/';
    memcpy(joined + dl + 1u, name, nl + 1u);
    return inq_vfs_normalize_path(joined, out, out_cap);
}

static bool drpk_checked_index_bytes(size_t path_len,
                                     uint32_t file_count,
                                     uint32_t dir_sz,
                                     uint32_t name_sz,
                                     size_t *out_bytes)
{
    size_t entry_bytes = 0u;
    if (!inq_mul_size((size_t)file_count, sizeof(struct inq_drpk_entry), &entry_bytes))
        return false;
    size_t sum = sizeof(struct inq_drpk);
    if (path_len + 1u > SIZE_MAX - sum) return false;
    sum += path_len + 1u;
    if (entry_bytes > SIZE_MAX - sum) return false;
    sum += entry_bytes;
    if ((size_t)dir_sz > SIZE_MAX - sum) return false;
    sum += (size_t)dir_sz;
    if ((size_t)name_sz > SIZE_MAX - sum) return false;
    sum += (size_t)name_sz;
    *out_bytes = sum;
    return true;
}

#ifndef _WIN32
static int open_pinned_file(int dir_fd, const char *name, int flags)
{
    return (dir_fd >= 0) ? openat(dir_fd, name, flags | O_NOFOLLOW) : open(name, flags);
}
#endif

static enum inq_vfs_error drpk_open_at_bounded(int dir_fd,
                                               const char *open_name,
                                               const char *display_path,
                                               size_t max_files,
                                               size_t max_total_bytes,
                                               size_t extra_per_entry_bytes,
                                               struct inq_drpk **out_arc)
{
    if (!open_name || !*open_name || !display_path || !*display_path || !out_arc)
        return INQ_VFS_ERR_INVALID_ARG;
    *out_arc = NULL;

    size_t path_len = strlen(display_path);
#ifdef _WIN32
    (void)dir_fd;
    enum inq_vfs_error werr;
    wchar_t *wpath = vfs_utf8_to_wide(display_path, &werr);
    if (!wpath) return werr;
    HANDLE file = CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              NULL, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    DWORD open_error = file == INVALID_HANDLE_VALUE ? GetLastError() : ERROR_SUCCESS;
    free(wpath);
    if (file == INVALID_HANDLE_VALUE) {
        return open_error == ERROR_FILE_NOT_FOUND || open_error == ERROR_PATH_NOT_FOUND
            ? INQ_VFS_ERR_NOT_FOUND : INQ_VFS_ERR_IO;
    }
    BY_HANDLE_FILE_INFORMATION info;
    if (!GetFileInformationByHandle(file, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
        CloseHandle(file);
        return INQ_VFS_ERR_IO;
    }
    int fd = _open_osfhandle((intptr_t)file, _O_RDONLY | _O_BINARY | _O_NOINHERIT);
    if (fd < 0) {
        CloseHandle(file);
        return INQ_VFS_ERR_IO;
    }
#ifdef _MSC_VER
    struct __stat64 st;
#else
    struct _stat64 st;
#endif
    if (_fstat64(fd, &st) != 0 || (st.st_mode & _S_IFMT) != _S_IFREG || st.st_size < 0) {
        close(fd);
        return INQ_VFS_ERR_IO;
    }
#endif
#ifndef _WIN32
    struct stat pre_st;
    int fd = -1;
#if defined(__linux__) && defined(O_PATH)
    int pfd = open_pinned_file(dir_fd, open_name, O_PATH | O_CLOEXEC);
    if (pfd < 0) return errno == ENOENT ? INQ_VFS_ERR_NOT_FOUND : INQ_VFS_ERR_IO;
    if (fstat(pfd, &pre_st) != 0 || !S_ISREG(pre_st.st_mode) || pre_st.st_size < 0) {
        close(pfd);
        return INQ_VFS_ERR_IO;
    }
    char proc_fd[64];
    int pn = snprintf(proc_fd, sizeof proc_fd, "/proc/self/fd/%d", pfd);
    if (pn > 0 && (size_t)pn < sizeof proc_fd)
        fd = open(proc_fd, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY);
    if (fd < 0 && (errno == ENOENT || errno == ENOTDIR || errno == EACCES ||
                   errno == EPERM || errno == ENOSYS)) {
        fd = open_pinned_file(dir_fd, open_name,
                              O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY);
    }
    close(pfd);
#else
    if (((dir_fd >= 0) ? fstatat(dir_fd, open_name, &pre_st, AT_SYMLINK_NOFOLLOW) :
         stat(open_name, &pre_st)) != 0)
        return errno == ENOENT ? INQ_VFS_ERR_NOT_FOUND : INQ_VFS_ERR_IO;
    if (!S_ISREG(pre_st.st_mode) || pre_st.st_size < 0) {
        return INQ_VFS_ERR_IO;
    }
    fd = open_pinned_file(dir_fd, open_name, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY);
#endif
    if (fd < 0) return INQ_VFS_ERR_IO;

    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0 ||
        st.st_dev != pre_st.st_dev || st.st_ino != pre_st.st_ino) {
        close(fd);
        return INQ_VFS_ERR_IO;
    }
#endif
    uint64_t fsz = (uint64_t)st.st_size;
    if (fsz < INQ_DRPK_HEADER_LEN + INQ_DRPK_FOOTER_LEN) {
        close(fd);
        return INQ_VFS_ERR_BAD_HEADER;
    }

    uint8_t hdr[INQ_DRPK_HEADER_LEN];
    if (!pread_all(fd, hdr, sizeof hdr, 0u)) {
        close(fd);
        return INQ_VFS_ERR_IO;
    }
    if (memcmp(hdr, "DRPK", 4u) != 0) {
        close(fd);
        return INQ_VFS_ERR_BAD_MAGIC;
    }
    if (hdr[4] != 0u || hdr[5] != 0u) {
        close(fd);
        return INQ_VFS_ERR_BAD_HEADER;
    }

    uint8_t ftr[INQ_DRPK_FOOTER_LEN];
    uint64_t ftr_off = fsz - INQ_DRPK_FOOTER_LEN;
    if (!pread_all(fd, ftr, sizeof ftr, ftr_off)) {
        close(fd);
        return INQ_VFS_ERR_IO;
    }
    xor_decode_buf(ftr, sizeof ftr);

    uint32_t file_count = read_u32_le(ftr + 0u);
    uint32_t dir_sz = read_u32_le(ftr + 4u);
    uint32_t name_sz = read_u32_le(ftr + 8u);
    uint32_t max_uncomp = read_u32_le(ftr + 12u);
    if ((size_t)file_count > max_files || file_count > INQ_DRPK_MAX_FILES ||
        dir_sz > INQ_DRPK_MAX_TABLE_BYTES || name_sz > INQ_DRPK_MAX_TABLE_BYTES) {
        close(fd);
        return INQ_VFS_ERR_TOO_LARGE;
    }

    size_t arc_bytes = 0u;
    size_t extra_bytes = 0u;
    if (!drpk_checked_index_bytes(path_len, file_count, dir_sz, name_sz, &arc_bytes) ||
        !inq_mul_size((size_t)file_count, extra_per_entry_bytes, &extra_bytes) ||
        extra_bytes > SIZE_MAX - arc_bytes ||
        arc_bytes + extra_bytes > max_total_bytes ||
        arc_bytes > INQ_DRPK_MAX_INDEX_BYTES) {
        close(fd);
        return INQ_VFS_ERR_TOO_LARGE;
    }

    uint64_t avail = ftr_off - INQ_DRPK_HEADER_LEN;
    if ((uint64_t)name_sz > avail) {
        close(fd);
        return INQ_VFS_ERR_BAD_HEADER;
    }
    avail -= name_sz;
    if ((uint64_t)dir_sz > avail) {
        close(fd);
        return INQ_VFS_ERR_BAD_HEADER;
    }
    avail -= dir_sz;
    uint64_t entry_bytes_u64 = (uint64_t)file_count * INQ_DRPK_ENTRY_LEN;
    if (entry_bytes_u64 > avail) {
        close(fd);
        return INQ_VFS_ERR_BAD_HEADER;
    }

    uint64_t entry_off = INQ_DRPK_HEADER_LEN + (avail - entry_bytes_u64);
    uint64_t dir_off = entry_off + entry_bytes_u64;
    uint64_t name_off = dir_off + dir_sz;

    uint8_t *dir_buf = (dir_sz > 0u) ? malloc(dir_sz) : NULL;
    uint8_t *name_buf = (name_sz > 0u) ? malloc(name_sz) : NULL;
    struct inq_drpk_entry *entries = (file_count > 0u) ? calloc(file_count, sizeof *entries) : NULL;
    if ((dir_sz > 0u && !dir_buf) || (name_sz > 0u && !name_buf) ||
        (file_count > 0u && !entries)) {
        free(dir_buf);
        free(name_buf);
        free(entries);
        close(fd);
        return INQ_VFS_ERR_NOMEM;
    }

    if ((dir_sz > 0u && !pread_all(fd, dir_buf, dir_sz, dir_off)) ||
        (name_sz > 0u && !pread_all(fd, name_buf, name_sz, name_off))) {
        free(dir_buf);
        free(name_buf);
        free(entries);
        close(fd);
        return INQ_VFS_ERR_IO;
    }
    if (dir_sz > 0u) xor_decode_buf(dir_buf, dir_sz);
    if (name_sz > 0u) xor_decode_buf(name_buf, name_sz);

    enum inq_vfs_error err = INQ_VFS_OK;
    if ((dir_sz > 0u && dir_buf[dir_sz - 1u] != '\0') ||
        (name_sz > 0u && name_buf[name_sz - 1u] != '\0')) {
        err = INQ_VFS_ERR_BAD_INDEX;
    }

    char norm_tmp[INQ_VFS_PATH_MAX];
    uint8_t raw_chunk[256u * INQ_DRPK_ENTRY_LEN];
    uint64_t comp_sum = 0u;
    for (uint32_t base = 0u; err == INQ_VFS_OK && base < file_count; base += 256u) {
        uint32_t chunk_n = file_count - base;
        if (chunk_n > 256u) chunk_n = 256u;
        size_t chunk_bytes = (size_t)chunk_n * INQ_DRPK_ENTRY_LEN;
        if (!pread_all(fd, raw_chunk, chunk_bytes,
                       entry_off + (uint64_t)base * INQ_DRPK_ENTRY_LEN)) {
            err = INQ_VFS_ERR_IO;
            break;
        }
        xor_decode_buf(raw_chunk, chunk_bytes);
        for (uint32_t j = 0u; j < chunk_n; ++j) {
            const uint8_t *p = raw_chunk + (size_t)j * INQ_DRPK_ENTRY_LEN;
            struct inq_drpk_entry *e = &entries[base + j];
            e->dir_offset = read_u32_le(p + 0u);
            e->name_offset = read_u32_le(p + 4u);
            e->uncompressed_size = read_u32_le(p + 8u);
            e->compressed_size = read_u32_le(p + 12u);
            e->data_offset = read_u32_le(p + 16u);
            e->first_chunk_len = read_u16_le(p + 20u);
            e->reserved = read_u16_le(p + 22u);

            if ((dir_sz > 0u ? e->dir_offset >= dir_sz : (e->dir_offset != 0u && e->dir_offset != UINT32_MAX)) ||
                name_sz == 0u || e->name_offset >= name_sz ||
                e->uncompressed_size > max_uncomp ||
                (e->compressed_size == 0u ?
                 (e->uncompressed_size != 0u || e->first_chunk_len != 0u) :
                 (e->compressed_size < 2u ||
                  (e->first_chunk_len == 0u ?
                   (e->compressed_size != 2u || e->uncompressed_size != 0u) :
                   (e->first_chunk_len < 2u ||
                    (uint64_t)e->first_chunk_len > (uint64_t)e->compressed_size - 2u ||
                    e->uncompressed_size == 0u))))) {
                err = INQ_VFS_ERR_BAD_INDEX;
                break;
            }
            if ((uint64_t)e->data_offset < INQ_DRPK_HEADER_LEN ||
                (uint64_t)e->data_offset > entry_off ||
                (uint64_t)e->compressed_size > entry_off - (uint64_t)e->data_offset ||
                (uint64_t)e->compressed_size > (entry_off - INQ_DRPK_HEADER_LEN) - comp_sum) {
                err = INQ_VFS_ERR_BAD_INDEX;
                break;
            }
            comp_sum += (uint64_t)e->compressed_size;
            const char *dstr = (dir_sz > 0u) ? (const char *)(dir_buf + e->dir_offset) : "";
            const char *nstr = (const char *)(name_buf + e->name_offset);
            err = join_and_normalize_entry(dstr, nstr, norm_tmp, sizeof norm_tmp);
            if (err != INQ_VFS_OK) break;
        }
    }

    if (err != INQ_VFS_OK) {
        free(dir_buf);
        free(name_buf);
        free(entries);
        close(fd);
        return err;
    }

    struct inq_drpk *arc = calloc(1u, sizeof *arc);
    char *path_copy = vfs_strdup(display_path);
    if (!arc || !path_copy) {
        free(path_copy);
        free(arc);
        free(dir_buf);
        free(name_buf);
        free(entries);
        close(fd);
        return INQ_VFS_ERR_NOMEM;
    }

    arc->fd = fd;
    arc->path = path_copy;
    arc->file_count = file_count;
    arc->dir_table_size = dir_sz;
    arc->name_table_size = name_sz;
    arc->max_uncompressed_size = max_uncomp;
    arc->file_size = fsz;
    arc->entry_table_offset = entry_off;
    arc->index_bytes = arc_bytes;
    arc->entries = entries;
    arc->dir_buf = dir_buf;
    arc->name_buf = name_buf;
    *out_arc = arc;
    return INQ_VFS_OK;
}

static enum inq_vfs_error drpk_open_bounded(const char *path,
                                            size_t max_files,
                                            size_t max_total_bytes,
                                            size_t extra_per_entry_bytes,
                                            struct inq_drpk **out_arc)
{
    return drpk_open_at_bounded(-1, path, path, max_files, max_total_bytes,
                                extra_per_entry_bytes, out_arc);
}

enum inq_vfs_error inq_drpk_open(const char *path, struct inq_drpk **out_arc)
{
    return drpk_open_bounded(path, INQ_DRPK_MAX_FILES, INQ_DRPK_MAX_INDEX_BYTES, 0u, out_arc);
}

void inq_drpk_close(struct inq_drpk *arc)
{
    if (!arc) return;
    if (arc->fd >= 0) close(arc->fd);
    free(arc->path);
    free(arc->entries);
    free(arc->dir_buf);
    free(arc->name_buf);
    free(arc);
}

size_t inq_drpk_entry_count(const struct inq_drpk *arc)
{
    return arc ? (size_t)arc->file_count : 0u;
}

uint32_t inq_drpk_max_uncompressed(const struct inq_drpk *arc)
{
    return arc ? arc->max_uncompressed_size : 0u;
}

uint32_t inq_drpk_dir_table_size(const struct inq_drpk *arc)
{
    return arc ? arc->dir_table_size : 0u;
}

uint32_t inq_drpk_name_table_size(const struct inq_drpk *arc)
{
    return arc ? arc->name_table_size : 0u;
}

enum inq_vfs_error inq_drpk_entry_info(const struct inq_drpk *arc, size_t index,
                                       struct inq_drpk_entry *out)
{
    if (!arc || !out) return INQ_VFS_ERR_INVALID_ARG;
    if (index >= (size_t)arc->file_count) return INQ_VFS_ERR_BAD_INDEX;
    *out = arc->entries[index];
    return INQ_VFS_OK;
}

enum inq_vfs_error inq_drpk_entry_path(const struct inq_drpk *arc, size_t index,
                                       char *out, size_t out_cap)
{
    if (!arc || !out || out_cap == 0u) return INQ_VFS_ERR_INVALID_ARG;
    if (index >= (size_t)arc->file_count) return INQ_VFS_ERR_BAD_INDEX;
    const struct inq_drpk_entry *e = &arc->entries[index];
    const char *dstr = (arc->dir_table_size > 0u) ? (const char *)(arc->dir_buf + e->dir_offset) : "";
    const char *nstr = (const char *)(arc->name_buf + e->name_offset);
    return join_and_normalize_entry(dstr, nstr, out, out_cap);
}

static enum inq_vfs_error drpk_fill_window(int fd, uint8_t *io_buf, size_t io_cap,
                                           size_t *buf_pos, size_t *buf_len,
                                           uint64_t *f_off, size_t *f_rem,
                                           size_t need)
{
    size_t avail = *buf_len - *buf_pos;
    if (avail >= need) return INQ_VFS_OK;
    if (avail + *f_rem < need) return INQ_VFS_ERR_BAD_CHUNK;
    if (avail > 0u && *buf_pos > 0u) memmove(io_buf, io_buf + *buf_pos, avail);
    *buf_pos = 0u;
    size_t space = io_cap - avail;
    size_t rd = (*f_rem < space) ? *f_rem : space;
    if (rd > 0u) {
        if (!pread_all(fd, io_buf + avail, rd, *f_off)) return INQ_VFS_ERR_IO;
        xor_decode_buf(io_buf + avail, rd);
        *f_off += (uint64_t)rd;
        *f_rem -= rd;
        avail += rd;
    }
    *buf_len = avail;
    return (avail >= need) ? INQ_VFS_OK : INQ_VFS_ERR_BAD_CHUNK;
}

enum inq_vfs_error inq_drpk_read_entry(const struct inq_drpk *arc, size_t index,
                                       uint8_t **out_buf, size_t *out_len,
                                       bool *used_cross_chunk_dist)
{
    if (used_cross_chunk_dist) *used_cross_chunk_dist = false;
    if (!arc || !out_buf || !out_len) return INQ_VFS_ERR_INVALID_ARG;
    *out_buf = NULL;
    *out_len = 0u;
    if (index >= (size_t)arc->file_count) return INQ_VFS_ERR_BAD_INDEX;

    const struct inq_drpk_entry *e = &arc->entries[index];
    if ((size_t)e->uncompressed_size > INQ_VFS_MAX_SINGLE_READ ||
        (size_t)e->compressed_size > INQ_VFS_MAX_SINGLE_READ) {
        return INQ_VFS_ERR_TOO_LARGE;
    }

    size_t ulen = (size_t)e->uncompressed_size;
    size_t clen = (size_t)e->compressed_size;
    if (clen == 0u) {
        if (ulen != 0u) return INQ_VFS_ERR_BAD_INDEX;
        uint8_t *dst = malloc(1u);
        if (!dst) return INQ_VFS_ERR_NOMEM;
        dst[0] = 0u;
        *out_buf = dst;
        *out_len = 0u;
        return INQ_VFS_OK;
    }

    if (clen < 2u) return INQ_VFS_ERR_BAD_CHUNK;
    size_t io_cap = (clen < 131072u) ? clen : 131072u;
    uint8_t stack_io[16384];
    bool io_heap = io_cap > sizeof stack_io;
    uint8_t *io_buf = io_heap ? malloc(io_cap) : stack_io;
    if (!io_buf) return INQ_VFS_ERR_NOMEM;

    if (!pread_all(arc->fd, io_buf, io_cap, (uint64_t)e->data_offset)) {
        if (io_heap) free(io_buf);
        return INQ_VFS_ERR_IO;
    }
    xor_decode_buf(io_buf, io_cap);

    uint16_t first_clen = read_u16_le(io_buf);
    if (first_clen != e->first_chunk_len) {
        if (io_heap) free(io_buf);
        return INQ_VFS_ERR_BAD_CHUNK;
    }
    if (first_clen == 0u) {
        if (io_heap) free(io_buf);
        if (clen != 2u) return INQ_VFS_ERR_BAD_CHUNK;
        if (ulen != 0u) return INQ_VFS_ERR_SIZE_MISMATCH;
        uint8_t *dst = malloc(1u);
        if (!dst) return INQ_VFS_ERR_NOMEM;
        dst[0] = 0u;
        *out_buf = dst;
        *out_len = 0u;
        return INQ_VFS_OK;
    }
    if ((size_t)first_clen > clen - 2u) {
        if (io_heap) free(io_buf);
        return INQ_VFS_ERR_BAD_CHUNK;
    }
    uint8_t first_flag = io_buf[2];
    if (first_flag == INQ_DRPK_CHUNK_RAW) {
        if (first_clen < 2u) {
            if (io_heap) free(io_buf);
            return INQ_VFS_ERR_BAD_CHUNK;
        }
        if ((size_t)first_clen - 1u > ulen) {
            if (io_heap) free(io_buf);
            return INQ_VFS_ERR_SIZE_MISMATCH;
        }
    } else if (first_flag == INQ_DRPK_CHUNK_LZSS) {
        if (first_clen < 4u) {
            if (io_heap) free(io_buf);
            return INQ_VFS_ERR_BAD_CHUNK;
        }
    } else {
        if (io_heap) free(io_buf);
        return INQ_VFS_ERR_BAD_CHUNK;
    }

    uint8_t *dst = malloc(ulen > 0u ? ulen : 1u);
    if (!dst) {
        if (io_heap) free(io_buf);
        return INQ_VFS_ERR_NOMEM;
    }
    if (ulen == 0u) dst[0] = 0u;

    enum inq_vfs_error err = INQ_VFS_OK;
    uint64_t f_off = (uint64_t)e->data_offset + (uint64_t)io_cap;
    size_t f_rem = clen - io_cap;
    size_t buf_pos = 0u;
    size_t buf_len = io_cap;
    size_t out_pos = 0u;

    while ((buf_len - buf_pos) + f_rem > 0u) {
        err = drpk_fill_window(arc->fd, io_buf, io_cap, &buf_pos, &buf_len,
                               &f_off, &f_rem, 2u);
        if (err != INQ_VFS_OK) break;
        uint16_t chunk_len = read_u16_le(io_buf + buf_pos);
        buf_pos += 2u;
        if (chunk_len == 0u) {
            if ((buf_len - buf_pos) + f_rem != 0u) err = INQ_VFS_ERR_BAD_CHUNK;
            break;
        }
        err = drpk_fill_window(arc->fd, io_buf, io_cap, &buf_pos, &buf_len,
                               &f_off, &f_rem, (size_t)chunk_len);
        if (err != INQ_VFS_OK) break;
        err = drpk_decode_chunk(io_buf + buf_pos, (size_t)chunk_len, dst, ulen,
                                &out_pos, used_cross_chunk_dist);
        buf_pos += (size_t)chunk_len;
        if (err != INQ_VFS_OK) break;
    }
    if (io_heap) free(io_buf);

    if (err == INQ_VFS_OK && out_pos != ulen) err = INQ_VFS_ERR_SIZE_MISMATCH;
    if (err != INQ_VFS_OK) {
        free(dst);
        return err;
    }
    *out_buf = dst;
    *out_len = ulen;
    return INQ_VFS_OK;
}

static const struct inq_drpk *vfs_get_archive(const struct inq_vfs *vfs,
                                              struct inq_drpk *const *batch_arcs,
                                              uint32_t archive_index)
{
    if ((size_t)archive_index < vfs->archive_count)
        return vfs->archives[archive_index];
    return batch_arcs[(size_t)archive_index - vfs->archive_count];
}

static int vfs_cmp_entries(const struct inq_vfs *vfs,
                           struct inq_drpk *const *batch_arcs,
                           const struct inq_vfs_entry *a,
                           const struct inq_vfs_entry *b,
                           bool compare_order)
{
    if (a->hash != b->hash) return (a->hash < b->hash) ? -1 : 1;

    char pa[INQ_VFS_PATH_MAX];
    char pb[INQ_VFS_PATH_MAX];
    const struct inq_drpk *arca = vfs_get_archive(vfs, batch_arcs, a->archive_index);
    const struct inq_drpk *arcb = vfs_get_archive(vfs, batch_arcs, b->archive_index);
    (void)inq_drpk_entry_path(arca, (size_t)a->entry_index, pa, sizeof pa);
    (void)inq_drpk_entry_path(arcb, (size_t)b->entry_index, pb, sizeof pb);
    int c = strcmp(pa, pb);
    if (c != 0 || !compare_order) return c;
    if (a->archive_index != b->archive_index)
        return (a->archive_index < b->archive_index) ? -1 : 1;
    if (a->entry_index != b->entry_index)
        return (a->entry_index < b->entry_index) ? -1 : 1;
    return 0;
}

static void vfs_mergesort_entries(struct inq_vfs_entry *arr,
                                  struct inq_vfs_entry *tmp,
                                  size_t n,
                                  const struct inq_vfs *vfs,
                                  struct inq_drpk *const *batch_arcs)
{
    if (n < 2u) return;
    struct inq_vfs_entry *src = arr;
    struct inq_vfs_entry *dst = tmp;

    for (size_t width = 1u; width < n; width *= 2u) {
        for (size_t lo = 0u; lo < n; lo += 2u * width) {
            size_t mid = lo + width;
            if (mid > n) mid = n;
            size_t hi = lo + 2u * width;
            if (hi > n) hi = n;

            size_t i = lo;
            size_t j = mid;
            size_t k = lo;
            while (i < mid && j < hi) {
                if (vfs_cmp_entries(vfs, batch_arcs, &src[i], &src[j], true) <= 0)
                    dst[k++] = src[i++];
                else
                    dst[k++] = src[j++];
            }
            while (i < mid) dst[k++] = src[i++];
            while (j < hi) dst[k++] = src[j++];
        }
        struct inq_vfs_entry *swap = src;
        src = dst;
        dst = swap;
    }
    if (src != arr) memcpy(arr, src, n * sizeof *arr);
}

static const struct inq_vfs_entry *vfs_lookup_entry(const struct inq_vfs *vfs,
                                                    const char *norm)
{
    if (!vfs || vfs->unique_count == 0u || !vfs->index || !vfs->hash_slots)
        return NULL;
    uint64_t h = vfs_hash_path(norm, strlen(norm));
    char tmp[INQ_VFS_PATH_MAX];
    size_t slot = (size_t)h & vfs->hash_mask;
    for (;;) {
        uint32_t idx = vfs->hash_slots[slot];
        if (idx == UINT32_MAX) return NULL;
        const struct inq_vfs_entry *e = &vfs->index[idx];
        if (h == e->hash) {
            if (inq_drpk_entry_path(vfs->archives[e->archive_index],
                                    (size_t)e->entry_index, tmp, sizeof tmp) != INQ_VFS_OK)
                return NULL;
            if (strcmp(norm, tmp) == 0) return e;
        }
        slot = (slot + 1u) & vfs->hash_mask;
    }
}

static enum inq_vfs_error vfs_reserve_archives(struct inq_vfs *vfs, size_t add_count)
{
    if (add_count > SIZE_MAX - vfs->archive_count) return INQ_VFS_ERR_TOO_LARGE;
    size_t need = vfs->archive_count + add_count;
    if (need <= vfs->archive_cap) return INQ_VFS_OK;

    size_t cap = (vfs->archive_cap > 0u) ? vfs->archive_cap : 16u;
    while (cap < need) {
        if (cap > SIZE_MAX / 2u) return INQ_VFS_ERR_TOO_LARGE;
        cap *= 2u;
    }
    size_t bytes = 0u;
    if (!inq_mul_size(cap, sizeof(struct inq_drpk *), &bytes))
        return INQ_VFS_ERR_TOO_LARGE;
    struct inq_drpk **narr = realloc(vfs->archives, bytes);
    if (!narr) return INQ_VFS_ERR_NOMEM;
    vfs->archives = narr;
    vfs->archive_cap = cap;
    return INQ_VFS_OK;
}

static bool vfs_remaining_budget(const struct inq_vfs *vfs,
                                 size_t pending_entries,
                                 size_t pending_bytes,
                                 size_t *out_rem_files,
                                 size_t *out_rem_bytes)
{
    if (pending_entries > INQ_VFS_MAX_TOTAL_FILES ||
        vfs->total_entries > INQ_VFS_MAX_TOTAL_FILES - pending_entries) {
        return false;
    }
    size_t active_entries = 0u;
    if (vfs->unique_count > SIZE_MAX - pending_entries) return false;
    active_entries = vfs->unique_count + pending_entries;

    size_t scratch_bytes = 0u;
    size_t existing_index_bytes = 0u;
    if (!inq_mul_size(active_entries, 2u * sizeof(struct inq_vfs_entry), &scratch_bytes) ||
        !inq_mul_size(vfs->index_cap, sizeof(struct inq_vfs_entry), &existing_index_bytes)) {
        return false;
    }

    size_t used = vfs->index_bytes;
    if (pending_bytes > SIZE_MAX - used) return false;
    used += pending_bytes;
    if (scratch_bytes > SIZE_MAX - used) return false;
    used += scratch_bytes;
    if (existing_index_bytes > SIZE_MAX - used) return false;
    used += existing_index_bytes;
    if (used > INQ_VFS_MAX_INDEX_BYTES) return false;

    *out_rem_files = INQ_VFS_MAX_TOTAL_FILES - (vfs->total_entries + pending_entries);
    *out_rem_bytes = INQ_VFS_MAX_INDEX_BYTES - used;
    return true;
}

static enum inq_vfs_error vfs_attach_batch(struct inq_vfs *vfs,
                                           struct inq_drpk **arcs,
                                           size_t count)
{
    if (count > INQ_VFS_MAX_ARCHIVES ||
        vfs->archive_count > INQ_VFS_MAX_ARCHIVES - count) {
        return INQ_VFS_ERR_TOO_LARGE;
    }

    size_t batch_entries = 0u;
    size_t batch_bytes = 0u;
    for (size_t k = 0u; k < count; ++k) {
        if ((size_t)arcs[k]->file_count > SIZE_MAX - batch_entries ||
            arcs[k]->index_bytes > SIZE_MAX - batch_bytes) {
            return INQ_VFS_ERR_TOO_LARGE;
        }
        batch_entries += (size_t)arcs[k]->file_count;
        batch_bytes += arcs[k]->index_bytes;
    }

    size_t rem_files = 0u;
    size_t rem_bytes = 0u;
    size_t new_merge_bytes = 0u;
    if (!vfs_remaining_budget(vfs, 0u, 0u, &rem_files, &rem_bytes) ||
        batch_entries > rem_files ||
        !inq_mul_size(batch_entries, 2u * sizeof(struct inq_vfs_entry), &new_merge_bytes) ||
        new_merge_bytes > SIZE_MAX - batch_bytes ||
        batch_bytes + new_merge_bytes > rem_bytes) {
        return INQ_VFS_ERR_TOO_LARGE;
    }

    enum inq_vfs_error err = vfs_reserve_archives(vfs, count);
    if (err != INQ_VFS_OK) return err;

    size_t merged_cap = vfs->unique_count + batch_entries;
    if (merged_cap == 0u) {
        for (size_t k = 0u; k < count; ++k)
            vfs->archives[vfs->archive_count++] = arcs[k];
        vfs->index_bytes += batch_bytes;
        return INQ_VFS_OK;
    }

    size_t arr_bytes = 0u;
    if (!inq_mul_size(merged_cap, sizeof(struct inq_vfs_entry), &arr_bytes))
        return INQ_VFS_ERR_TOO_LARGE;

    struct inq_vfs_entry *merged = malloc(arr_bytes);
    struct inq_vfs_entry *tmp = malloc(arr_bytes);
    if (!merged || !tmp) {
        free(merged);
        free(tmp);
        return INQ_VFS_ERR_NOMEM;
    }

    if (vfs->unique_count > 0u)
        memcpy(merged, vfs->index, vfs->unique_count * sizeof *merged);

    size_t pos = vfs->unique_count;
    char norm[INQ_VFS_PATH_MAX];
    for (size_t k = 0u; k < count; ++k) {
        struct inq_drpk *arc = arcs[k];
        uint32_t arc_idx = (uint32_t)(vfs->archive_count + k);
        for (uint32_t ei = 0u; ei < arc->file_count; ++ei) {
            if (inq_drpk_entry_path(arc, (size_t)ei, norm, sizeof norm) != INQ_VFS_OK) {
                free(merged);
                free(tmp);
                return INQ_VFS_ERR_BAD_PATH;
            }
            merged[pos].hash = vfs_hash_path(norm, strlen(norm));
            merged[pos].archive_index = arc_idx;
            merged[pos].entry_index = ei;
            pos++;
        }
    }

    vfs_mergesort_entries(merged, tmp, pos, vfs, arcs);
    free(tmp);

    size_t unique = 0u;
    size_t batch_overrides = 0u;
    for (size_t i = 0u; i < pos; ++i) {
        if (i + 1u < pos &&
            vfs_cmp_entries(vfs, arcs, &merged[i], &merged[i + 1u], false) == 0) {
            batch_overrides++;
            continue;
        }
        merged[unique++] = merged[i];
    }

    size_t merged_alloc_cap = pos;
    if (unique == 0u) {
        free(merged);
        merged = NULL;
        merged_alloc_cap = 0u;
    } else if (unique < pos) {
        struct inq_vfs_entry *shrunk = realloc(merged, unique * sizeof *merged);
        if (shrunk) {
            merged = shrunk;
            merged_alloc_cap = unique;
        }
    }

    size_t hash_cap = 0u;
    uint32_t *hash_slots = NULL;
    if (unique > 0u) {
        hash_cap = 2u;
        while (hash_cap < unique * 2u) {
            if (hash_cap > SIZE_MAX / 2u) {
                free(merged);
                return INQ_VFS_ERR_TOO_LARGE;
            }
            hash_cap *= 2u;
        }
        if (hash_cap > SIZE_MAX / sizeof *hash_slots) {
            free(merged);
            return INQ_VFS_ERR_TOO_LARGE;
        }
        hash_slots = malloc(hash_cap * sizeof *hash_slots);
        if (!hash_slots) {
            free(merged);
            return INQ_VFS_ERR_NOMEM;
        }
        for (size_t i = 0u; i < hash_cap; ++i) hash_slots[i] = UINT32_MAX;
        for (size_t i = 0u; i < unique; ++i) {
            size_t slot = (size_t)merged[i].hash & (hash_cap - 1u);
            while (hash_slots[slot] != UINT32_MAX)
                slot = (slot + 1u) & (hash_cap - 1u);
            hash_slots[slot] = (uint32_t)i;
        }
    }

    for (size_t k = 0u; k < count; ++k)
        vfs->archives[vfs->archive_count++] = arcs[k];
    free(vfs->index);
    free(vfs->hash_slots);
    vfs->index = merged;
    vfs->hash_slots = hash_slots;
    vfs->hash_mask = hash_cap ? hash_cap - 1u : 0u;
    vfs->index_cap = merged_alloc_cap;
    vfs->unique_count = unique;
    vfs->override_count += batch_overrides;
    vfs->total_entries += batch_entries;
    vfs->index_bytes += batch_bytes;
    return INQ_VFS_OK;
}

struct vfs_cand {
    char *name;
    char *full_path;
};

static bool vfs_is_dat_filename(const char *name)
{
    size_t n = strlen(name);
    return n > 4u && ascii_strcasecmp_vfs(name + n - 4u, ".dat") == 0;
}

static bool vfs_language_selected(const char *name, const char *lang_code)
{
    if (!lang_code || !*lang_code) return true;
    if (ascii_lower_byte((unsigned char)name[0]) != '0' ||
        ascii_lower_byte((unsigned char)name[1]) != '3' || name[2] != '_')
        return true;
    static const char *const codes[] = {"en", "cz", "fr", "es"};
    const char *archive_code = NULL;
    for (size_t i = 0u; i < sizeof codes / sizeof codes[0]; ++i) {
        if (ascii_lower_byte((unsigned char)name[3]) == codes[i][0] &&
            ascii_lower_byte((unsigned char)name[4]) == codes[i][1]) {
            archive_code = codes[i];
            break;
        }
    }
    if (!archive_code) return true;
    return ascii_lower_byte((unsigned char)lang_code[0]) == archive_code[0] &&
           ascii_lower_byte((unsigned char)lang_code[1]) == archive_code[1] &&
           lang_code[2] == '\0';
}

static bool vfs_archive_selected(const char *name, const struct inq_vfs_mount_opts *opts)
{
    size_t n = strlen(name);
    char low[256];
    if (n == 0u || n >= sizeof low) return false;
    for (size_t i = 0u; i <= n; ++i)
        low[i] = (char)ascii_lower_byte((unsigned char)name[i]);

    if (strcmp(low, "01_frames_pal.dat") == 0)
        return (opts->class_mask & INQ_VFS_CLASS_PALADIN) != 0u;
    if (strcmp(low, "01_frames_pri.dat") == 0)
        return (opts->class_mask & INQ_VFS_CLASS_PRIEST) != 0u;
    if (strcmp(low, "01_frames_thi.dat") == 0)
        return (opts->class_mask & INQ_VFS_CLASS_THIEF) != 0u;
    if (strcmp(low, "01_img_a1.dat") == 0)
        return (opts->act_mask & INQ_VFS_ACT_1) != 0u;
    if (strcmp(low, "01_img_a2.dat") == 0)
        return (opts->act_mask & INQ_VFS_ACT_2) != 0u;
    if (strcmp(low, "01_img_a3.dat") == 0)
        return (opts->act_mask & INQ_VFS_ACT_3) != 0u;
    if (strncmp(low, "01_audio_", 9u) == 0)
        return opts->include_audio;
    if (strcmp(low, "01_video.dat") == 0)
        return opts->include_video;
    return true;
}

static int vfs_cand_tier(const char *name)
{
    if (name[0] == '0' && name[1] == '1' && name[2] == '_') return 0;
    if (name[0] == '0' && name[1] == '2' && name[2] == '_')
        return ascii_strcasecmp_vfs(name, "02_patch.dat") == 0 ? 3 : 2;
    if (name[0] >= '0' && name[0] <= '9' && name[1] >= '0' &&
        name[1] <= '9' && name[2] == '_') {
        int nn = (name[0] - '0') * 10 + (name[1] - '0');
        size_t len = strlen(name);
        if (nn >= 3)
            return nn * 2 + (len >= 9u &&
                ascii_strcasecmp_vfs(name + len - 9u, "patch.dat") == 0);
    }
    return 1;
}

static int cmp_cand_ptr(const void *a, const void *b)
{
    const struct vfs_cand *ca = (const struct vfs_cand *)a;
    const struct vfs_cand *cb = (const struct vfs_cand *)b;
    int tier_a = vfs_cand_tier(ca->name);
    int tier_b = vfs_cand_tier(cb->name);
    if (tier_a != tier_b) return tier_a - tier_b;
    int cmp = ascii_strcasecmp_vfs(ca->name, cb->name);
    if (cmp != 0) return cmp;
    return strcmp(ca->name, cb->name);
}

static void free_cands(struct vfs_cand *cands, size_t count)
{
    if (!cands) return;
    for (size_t i = 0u; i < count; ++i) {
        free(cands[i].name);
        free(cands[i].full_path);
    }
    free(cands);
}

#ifdef _WIN32
struct vfs_win_scan {
    HANDLE handle;
    HANDLE dir_handle;
    char *final_path;
    WIN32_FIND_DATAW entry;
    char entry_name[MAX_PATH * 4u];
    DWORD error;
    bool first;
    bool name_invalid_utf16;
};

static bool win_path_separator(char c)
{
    return c == '/' || c == '\\';
}

static bool win_is_unc_share_root(const char *path, size_t len)
{
    if (len < 5u || !win_path_separator(path[0]) || !win_path_separator(path[1]))
        return false;
    size_t server = 2u;
    if (path[2] == '?' && win_path_separator(path[3]) &&
        _strnicmp(path + 4u, "UNC\\", 4u) == 0) server = 8u;
    size_t i = server;
    while (i < len && !win_path_separator(path[i])) ++i;
    if (i == server || i + 1u >= len || (i == 3u && (path[2] == '?' || path[2] == '.')))
        return false;
    for (++i; i < len; ++i) {
        if (win_path_separator(path[i])) return false;
    }
    return true;
}

static bool win_is_volume_guid_root(const char *path, size_t len)
{
    if (len < 13u || !win_path_separator(path[0]) || !win_path_separator(path[1]) ||
        (path[2] != '?' && path[2] != '.') || !win_path_separator(path[3]) ||
        _strnicmp(path + 4u, "Volume{", 7u) != 0 || path[len - 1u] != '}')
        return false;
    for (size_t i = 11u; i < len - 1u; ++i) {
        if (win_path_separator(path[i]) || path[i] == '{' || path[i] == '}') return false;
    }
    return true;
}

static wchar_t *win_final_path_alloc(HANDLE handle, enum inq_vfs_error *out_err,
                                     DWORD *out_len)
{
    const DWORD flags_list[] = {
        FILE_NAME_NORMALIZED | VOLUME_NAME_GUID,
        FILE_NAME_OPENED | VOLUME_NAME_GUID,
        FILE_NAME_NORMALIZED | VOLUME_NAME_DOS,
        FILE_NAME_OPENED | VOLUME_NAME_DOS
    };
    bool access_denied = false;
    for (size_t i = 0; i < sizeof(flags_list) / sizeof(flags_list[0]); ++i) {
        if ((i & 1u) && !access_denied) continue;
        DWORD flags = flags_list[i];
        DWORD cap = GetFinalPathNameByHandleW(handle, NULL, 0, flags);
        if (!cap) {
            access_denied = GetLastError() == ERROR_ACCESS_DENIED;
            continue;
        }
        const size_t max_chars = SIZE_MAX / sizeof(wchar_t) - 2u;
        if (cap > MAXDWORD - 2u || (size_t)cap > max_chars) return NULL;
        wchar_t *path = malloc(((size_t)cap + 2u) * sizeof(wchar_t));
        if (!path) { *out_err = INQ_VFS_ERR_NOMEM; return NULL; }
        DWORD final_len = GetFinalPathNameByHandleW(handle, path, cap, flags);
        if (final_len > 0 && final_len < cap) {
            path[final_len] = L'\0';
            *out_len = final_len;
            return path;
        }
        access_denied = final_len == 0 && GetLastError() == ERROR_ACCESS_DENIED;
        free(path);
    }
    *out_err = INQ_VFS_ERR_IO;
    return NULL;
}

static enum inq_vfs_error win_scan_open(struct vfs_win_scan *scan, const char *path,
                                       size_t len)
{
    scan->dir_handle = INVALID_HANDLE_VALUE;
    scan->final_path = NULL;
    scan->name_invalid_utf16 = false;
    if (len > SIZE_MAX - 2u) return INQ_VFS_ERR_TOO_LARGE;
    char *open_path = malloc(len + 2u);
    if (!open_path) return INQ_VFS_ERR_NOMEM;
    size_t end = len;
    size_t drive_root_len = (strncmp(path, "\\\\?\\", 4u) == 0 ||
                             strncmp(path, "\\\\.\\", 4u) == 0) ? 7u : 3u;
    while (end > 1u && win_path_separator(path[end - 1u]) &&
           !(end == drive_root_len && path[end - 2u] == ':')) {
        --end;
    }
    memcpy(open_path, path, end);
    if (win_is_unc_share_root(path, end) || win_is_volume_guid_root(path, end))
        open_path[end++] = VFS_HOST_SEPARATOR;
    open_path[end] = '\0';
    enum inq_vfs_error werr;
    wchar_t *wopen = vfs_utf8_to_wide(open_path, &werr);
    free(open_path);
    if (!wopen) return werr;
    /* Omit FILE_SHARE_DELETE so the directory and its ancestors stay pinned during mount. */
    scan->dir_handle = CreateFileW(wopen, FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                                   FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
                                   NULL);
    free(wopen);
    if (scan->dir_handle == INVALID_HANDLE_VALUE) return INQ_VFS_ERR_IO;

    enum inq_vfs_error err = INQ_VFS_ERR_IO;
    BY_HANDLE_FILE_INFORMATION info;
    if (!GetFileInformationByHandle(scan->dir_handle, &info) ||
        !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) goto fail;

    DWORD final_len;
    wchar_t *wpattern = win_final_path_alloc(scan->dir_handle, &err, &final_len);
    if (!wpattern) goto fail;
    scan->final_path = vfs_wide_to_utf8_alloc(wpattern, &err);
    if (!scan->final_path) { free(wpattern); goto fail; }
    DWORD end_pattern = final_len;
    if (wpattern[final_len - 1u] != L'/' && wpattern[final_len - 1u] != L'\\')
        wpattern[end_pattern++] = L'\\';
    wpattern[end_pattern++] = L'*';
    wpattern[end_pattern] = L'\0';
    scan->handle = FindFirstFileW(wpattern, &scan->entry);
    scan->error = scan->handle == INVALID_HANDLE_VALUE ? GetLastError() : ERROR_SUCCESS;
    free(wpattern);
    scan->first = true;
    if (scan->handle != INVALID_HANDLE_VALUE || scan->error == ERROR_FILE_NOT_FOUND)
        return INQ_VFS_OK;

fail:
    free(scan->final_path);
    CloseHandle(scan->dir_handle);
    scan->dir_handle = INVALID_HANDLE_VALUE;
    return err;
}

static const char *win_scan_next(struct vfs_win_scan *scan)
{
    if (scan->handle == INVALID_HANDLE_VALUE) return NULL;
    for (;;) {
        scan->name_invalid_utf16 = false;
        if (scan->first) scan->first = false;
        else if (!FindNextFileW(scan->handle, &scan->entry)) {
            scan->error = GetLastError();
            return NULL;
        }
        if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, scan->entry.cFileName, -1,
                                scan->entry_name, (int)sizeof(scan->entry_name), NULL, NULL) <= 0)
        {
            if (WideCharToMultiByte(CP_UTF8, 0, scan->entry.cFileName, -1,
                                    scan->entry_name, (int)sizeof(scan->entry_name), NULL, NULL) > 0) {
                scan->name_invalid_utf16 = true;
                return scan->entry_name;
            }
            DWORD werr = GetLastError();
            scan->error = werr ? werr : ERROR_NO_UNICODE_TRANSLATION;
            return NULL;
        }
        return scan->entry_name;
    }
}

static enum inq_vfs_error win_scan_result(const struct vfs_win_scan *scan, enum inq_vfs_error err)
{
    if (err == INQ_VFS_OK && scan->error != ERROR_FILE_NOT_FOUND &&
        scan->error != ERROR_NO_MORE_FILES) return INQ_VFS_ERR_IO;
    return err;
}

static void win_scan_close(struct vfs_win_scan *scan)
{
    if (scan->handle != INVALID_HANDLE_VALUE) FindClose(scan->handle);
    if (scan->dir_handle != INVALID_HANDLE_VALUE) CloseHandle(scan->dir_handle);
    free(scan->final_path);
}
#endif

struct inq_vfs *inq_vfs_create(void)
{
    return calloc(1u, sizeof(struct inq_vfs));
}

void inq_vfs_destroy(struct inq_vfs *vfs)
{
    if (!vfs) return;
    for (size_t i = 0u; i < vfs->archive_count; ++i)
        inq_drpk_close(vfs->archives[i]);
    free(vfs->archives);
    free(vfs->index);
    free(vfs->hash_slots);
    free(vfs);
}

enum inq_vfs_error inq_vfs_mount_archive(struct inq_vfs *vfs, const char *path)
{
    if (!vfs || !path || !*path) return INQ_VFS_ERR_INVALID_ARG;
    if (vfs->archive_count >= INQ_VFS_MAX_ARCHIVES) return INQ_VFS_ERR_TOO_LARGE;

    size_t rem_files = 0u;
    size_t rem_bytes = 0u;
    if (!vfs_remaining_budget(vfs, 0u, 0u, &rem_files, &rem_bytes))
        return INQ_VFS_ERR_TOO_LARGE;

    struct inq_drpk *arc = NULL;
    enum inq_vfs_error err = drpk_open_bounded(
        path, rem_files, rem_bytes, 2u * sizeof(struct inq_vfs_entry), &arc);
    if (err != INQ_VFS_OK) return err;
    err = vfs_attach_batch(vfs, &arc, 1u);
    if (err != INQ_VFS_OK) {
        inq_drpk_close(arc);
        return err;
    }
    return INQ_VFS_OK;
}

enum inq_vfs_error inq_vfs_mount_gamedata(struct inq_vfs *vfs, const char *gamedata_dir,
                                          const struct inq_vfs_mount_opts *opts)
{
    if (!vfs || !gamedata_dir || !*gamedata_dir) return INQ_VFS_ERR_INVALID_ARG;
    struct inq_vfs_mount_opts eff;
    if (opts) eff = *opts;
    else inq_vfs_mount_opts_default(&eff);

#ifdef _WIN32
    struct vfs_win_scan scan;
    enum inq_vfs_error scan_err = win_scan_open(&scan, gamedata_dir, strlen(gamedata_dir));
    if (scan_err != INQ_VFS_OK) return scan_err;
    gamedata_dir = scan.final_path;
    size_t dlen = strlen(gamedata_dir);
    bool need_slash = !win_path_separator(gamedata_dir[dlen - 1u]);
    int dir_fd = -1;
#endif
#ifndef _WIN32
    int dir_fd = open(gamedata_dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (dir_fd < 0) return INQ_VFS_ERR_IO;
    int scan_fd = fcntl(dir_fd, F_DUPFD_CLOEXEC, 0);
    if (scan_fd < 0) {
        close(dir_fd);
        return INQ_VFS_ERR_IO;
    }
    DIR *dir = fdopendir(scan_fd);
    if (!dir) {
        close(scan_fd);
        close(dir_fd);
        return INQ_VFS_ERR_IO;
    }

    size_t dlen = strlen(gamedata_dir);
    bool need_slash = gamedata_dir[dlen - 1u] != '/';
#endif

    struct vfs_cand *cands = NULL;
    size_t count = 0u;
    size_t cap = 0u;
    size_t cand_bytes = 0u;
    enum inq_vfs_error err = INQ_VFS_OK;
#ifdef _WIN32
    for (const char *name = win_scan_next(&scan); name; name = win_scan_next(&scan)) {
#endif
#ifndef _WIN32
    struct dirent *ent = NULL;
    for (errno = 0; (ent = readdir(dir)) != NULL; errno = 0) {
        const char *name = ent->d_name;
#endif
        if (!vfs_is_dat_filename(name) ||
            !vfs_archive_selected(name, &eff)) {
            continue;
        }
#ifdef _WIN32
        if (scan.entry.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
            err = INQ_VFS_ERR_IO;
            break;
        }
        if (scan.entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (scan.name_invalid_utf16) {
            err = INQ_VFS_ERR_IO;
            break;
        }
#endif
#ifndef _WIN32
        struct stat st;
        if (fstatat(dir_fd, ent->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0 ||
            S_ISLNK(st.st_mode)) {
            err = INQ_VFS_ERR_IO;
            break;
        }
        if (!S_ISREG(st.st_mode))
            continue;
#endif
        size_t nlen = strlen(name);
        if (dlen > SIZE_MAX - 2u - nlen) {
            err = INQ_VFS_ERR_TOO_LARGE;
            break;
        }
        size_t flen = dlen + (need_slash ? 1u : 0u) + nlen + 1u;
        if (vfs->archive_count + count >= INQ_VFS_MAX_ARCHIVES ||
            flen > SIZE_MAX - (nlen + 1u) ||
            flen + nlen + 1u > INQ_VFS_MAX_CAND_BYTES - cand_bytes) {
            err = INQ_VFS_ERR_TOO_LARGE;
            break;
        }
        char *full_heap = malloc(flen);
        if (!full_heap) {
            err = INQ_VFS_ERR_NOMEM;
            break;
        }
        memcpy(full_heap, gamedata_dir, dlen);
        size_t pos = dlen;
        if (need_slash) full_heap[pos++] = VFS_HOST_SEPARATOR;
        memcpy(full_heap + pos, name, nlen + 1u);

        if (count == cap) {
            if (cap > SIZE_MAX / 2u) {
                free(full_heap);
                err = INQ_VFS_ERR_TOO_LARGE;
                break;
            }
            size_t ncap = (cap > 0u) ? cap * 2u : 32u;
            size_t cbytes = 0u;
            if (!inq_mul_size(ncap, sizeof *cands, &cbytes)) {
                free(full_heap);
                err = INQ_VFS_ERR_TOO_LARGE;
                break;
            }
            struct vfs_cand *nc = realloc(cands, cbytes);
            if (!nc) {
                free(full_heap);
                err = INQ_VFS_ERR_NOMEM;
                break;
            }
            cands = nc;
            cap = ncap;
        }
        char *ncopy = vfs_strdup(name);
        if (!ncopy) {
            free(full_heap);
            err = INQ_VFS_ERR_NOMEM;
            break;
        }
        cands[count].name = ncopy;
        cands[count].full_path = full_heap;
        cand_bytes += flen + nlen + 1u;
        count++;
    }
#ifdef _WIN32
    err = win_scan_result(&scan, err);
#endif
#ifndef _WIN32
    if (err == INQ_VFS_OK && errno != 0) err = INQ_VFS_ERR_IO;
    closedir(dir);
#endif

    if (err != INQ_VFS_OK) {
#ifdef _WIN32
        win_scan_close(&scan);
#endif
#ifndef _WIN32
        close(dir_fd);
#endif
        free_cands(cands, count);
        return err;
    }
    if (count == 0u) {
#ifdef _WIN32
        win_scan_close(&scan);
#endif
#ifndef _WIN32
        close(dir_fd);
#endif
        free_cands(cands, count);
        return INQ_VFS_ERR_NOT_FOUND;
    }

    qsort(cands, count, sizeof *cands, cmp_cand_ptr);

    struct inq_drpk **arcs = calloc(count, sizeof *arcs);
    if (!arcs) {
#ifdef _WIN32
        win_scan_close(&scan);
#endif
#ifndef _WIN32
        close(dir_fd);
#endif
        free_cands(cands, count);
        return INQ_VFS_ERR_NOMEM;
    }

    size_t opened = 0u;
    size_t pending_entries = 0u;
    size_t pending_bytes = 0u;
    for (size_t i = 0u; i < count; ++i) {
        size_t rem_files = 0u;
        size_t rem_bytes = 0u;
        if (!vfs_remaining_budget(vfs, pending_entries, pending_bytes,
                                  &rem_files, &rem_bytes)) {
            err = INQ_VFS_ERR_TOO_LARGE;
            break;
        }
        err = drpk_open_at_bounded(dir_fd, cands[i].name, cands[i].full_path,
                                   rem_files, rem_bytes,
                                   2u * sizeof(struct inq_vfs_entry), &arcs[i]);
        if (err != INQ_VFS_OK) break;
        opened++;
        pending_entries += (size_t)arcs[i]->file_count;
        pending_bytes += arcs[i]->index_bytes;
    }
#ifdef _WIN32
    win_scan_close(&scan);
#else
    close(dir_fd);
#endif
    free_cands(cands, count);

    if (err == INQ_VFS_OK)
        err = vfs_attach_batch(vfs, arcs, opened);

    if (err != INQ_VFS_OK) {
        for (size_t i = 0u; i < opened; ++i) inq_drpk_close(arcs[i]);
    }
    free(arcs);
    return err;
}

enum inq_vfs_error inq_vfs_mount_dir_lang(struct inq_vfs *vfs, const char *dir,
                                          const char *lang_code)
{
    if (!vfs || !dir || !*dir) return INQ_VFS_ERR_INVALID_ARG;
#ifdef _WIN32
    struct vfs_win_scan scan;
    enum inq_vfs_error scan_err = win_scan_open(&scan, dir, strlen(dir));
    if (scan_err != INQ_VFS_OK) return scan_err;
    dir = scan.final_path;
    size_t dlen = strlen(dir);
    bool slash = !win_path_separator(dir[dlen - 1u]);
#endif
#ifndef _WIN32
    int dir_fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (dir_fd < 0) return INQ_VFS_ERR_IO;
    int scan_fd = fcntl(dir_fd, F_DUPFD_CLOEXEC, 0);
    if (scan_fd < 0) { close(dir_fd); return INQ_VFS_ERR_IO; }
    DIR *scan = fdopendir(scan_fd);
    if (!scan) { close(scan_fd); close(dir_fd); return INQ_VFS_ERR_IO; }
    size_t dlen = strlen(dir);
    bool slash = dir[dlen - 1u] != '/';
#endif
    struct vfs_cand *cands = NULL;
    size_t count = 0u, cap = 0u;
    enum inq_vfs_error err = INQ_VFS_OK;
#ifdef _WIN32
    for (const char *entry_name = win_scan_next(&scan); entry_name;
         entry_name = win_scan_next(&scan)) {
#endif
#ifndef _WIN32
    struct dirent *ent;
    for (errno = 0; (ent = readdir(scan)) != NULL; errno = 0) {
        const char *entry_name = ent->d_name;
#endif
        if (!vfs_is_dat_filename(entry_name) ||
            !vfs_language_selected(entry_name, lang_code)) continue;
#ifdef _WIN32
        if (scan.entry.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
            err = INQ_VFS_ERR_IO; break;
        }
        if (scan.entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (scan.name_invalid_utf16) {
            err = INQ_VFS_ERR_IO;
            break;
        }
#endif
#ifndef _WIN32
        struct stat st;
        if (fstatat(dir_fd, ent->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0 || S_ISLNK(st.st_mode)) {
            err = INQ_VFS_ERR_IO; break;
        }
        if (!S_ISREG(st.st_mode)) continue;
#endif
        size_t nlen = strlen(entry_name), flen = dlen + (slash ? 1u : 0u) + nlen + 1u;
#ifdef _WIN32
        char *full = malloc(flen), *name = vfs_strdup(entry_name);
#endif
#ifndef _WIN32
        char *full = malloc(flen), *name = strdup(entry_name);
#endif
        if (!full || !name) { free(full); free(name); err = INQ_VFS_ERR_NOMEM; break; }
        memcpy(full, dir, dlen); size_t off = dlen;
        if (slash) full[off++] = VFS_HOST_SEPARATOR;
        memcpy(full + off, entry_name, nlen + 1u);
        if (count == cap) {
            size_t next = cap ? cap * 2u : 16u;
            struct vfs_cand *grown = realloc(cands, next * sizeof *cands);
            if (!grown) { free(full); free(name); err = INQ_VFS_ERR_NOMEM; break; }
            cands = grown; cap = next;
        }
        cands[count++] = (struct vfs_cand){name, full};
    }
#ifdef _WIN32
    err = win_scan_result(&scan, err);
#endif
#ifndef _WIN32
    if (errno != 0 && err == INQ_VFS_OK) err = INQ_VFS_ERR_IO;
    closedir(scan); close(dir_fd);
#endif
    if (err == INQ_VFS_OK) {
        qsort(cands, count, sizeof *cands, cmp_cand_ptr);
        for (size_t i = 0u; i < count; ++i) {
            err = inq_vfs_mount_archive(vfs, cands[i].full_path);
            if (err != INQ_VFS_OK) break;
        }
    }
#ifdef _WIN32
    win_scan_close(&scan);
#endif
    free_cands(cands, count);
    return err;
}

enum inq_vfs_error inq_vfs_mount_dir(struct inq_vfs *vfs, const char *dir)
{
    return inq_vfs_mount_dir_lang(vfs, dir, NULL);
}

size_t inq_vfs_archive_count(const struct inq_vfs *vfs)
{
    return vfs ? vfs->archive_count : 0u;
}

const char *inq_vfs_archive_path(const struct inq_vfs *vfs, size_t archive_index)
{
    if (!vfs || archive_index >= vfs->archive_count) return NULL;
    return vfs->archives[archive_index]->path;
}

const struct inq_drpk *inq_vfs_archive(const struct inq_vfs *vfs, size_t archive_index)
{
    if (!vfs || archive_index >= vfs->archive_count) return NULL;
    return vfs->archives[archive_index];
}

size_t inq_vfs_file_count(const struct inq_vfs *vfs)
{
    return vfs ? vfs->unique_count : 0u;
}

size_t inq_vfs_override_count(const struct inq_vfs *vfs)
{
    return vfs ? vfs->override_count : 0u;
}

bool inq_vfs_exists(const struct inq_vfs *vfs, const char *vpath)
{
    if (!vfs || !vpath) return false;
    char norm[INQ_VFS_PATH_MAX];
    if (inq_vfs_normalize_path(vpath, norm, sizeof norm) != INQ_VFS_OK)
        return false;
    return vfs_lookup_entry(vfs, norm) != NULL;
}

enum inq_vfs_error inq_vfs_stat(const struct inq_vfs *vfs, const char *vpath,
                                struct inq_vfs_stat *out)
{
    if (!vfs || !vpath || !out) return INQ_VFS_ERR_INVALID_ARG;
    char norm[INQ_VFS_PATH_MAX];
    enum inq_vfs_error err = inq_vfs_normalize_path(vpath, norm, sizeof norm);
    if (err != INQ_VFS_OK) return err;

    const struct inq_vfs_entry *entry = vfs_lookup_entry(vfs, norm);
    if (!entry) return INQ_VFS_ERR_NOT_FOUND;

    const struct inq_drpk_entry *e =
        &vfs->archives[entry->archive_index]->entries[entry->entry_index];
    out->uncompressed_size = e->uncompressed_size;
    out->compressed_size = e->compressed_size;
    out->archive_index = (size_t)entry->archive_index;
    out->entry_index = (size_t)entry->entry_index;
    return INQ_VFS_OK;
}

enum inq_vfs_error inq_vfs_read_alloc(const struct inq_vfs *vfs, const char *vpath,
                                      uint8_t **out_buf, size_t *out_len)
{
    if (out_buf) *out_buf = NULL;
    if (out_len) *out_len = 0u;
    if (!vfs || !vpath || !out_buf || !out_len) return INQ_VFS_ERR_INVALID_ARG;

    char norm[INQ_VFS_PATH_MAX];
    enum inq_vfs_error err = inq_vfs_normalize_path(vpath, norm, sizeof norm);
    if (err != INQ_VFS_OK) return err;

    const struct inq_vfs_entry *entry = vfs_lookup_entry(vfs, norm);
    if (!entry) return INQ_VFS_ERR_NOT_FOUND;

    return inq_drpk_read_entry(vfs->archives[entry->archive_index],
                               (size_t)entry->entry_index, out_buf, out_len, NULL);
}
