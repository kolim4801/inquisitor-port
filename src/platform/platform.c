/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include "platform.h"
#include "core/core.h"

#include <SDL.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/syscall.h>
#ifndef RENAME_NOREPLACE
#define RENAME_NOREPLACE 1u
#endif
#endif

static pthread_mutex_t g_private_update_mutex = PTHREAD_MUTEX_INITIALIZER;

static void private_file_error(char *buf, size_t cap, const char *op, int error)
{
    if (buf && cap > 0u) snprintf(buf, cap, "%s: %s", op, strerror(error));
}

/* Some libc headers expose the sticky bit only with XSI extensions. */
#ifndef S_ISVTX
#define S_ISVTX 01000
#endif

static bool private_path_valid(const char *path)
{
    if (!path || path[0] != '/') return false;
    for (const char *part = path + 1; ; ) {
        const char *slash = strchr(part, '/');
        size_t len = slash ? (size_t)(slash - part) : strlen(part);
        if (len == 0u || (len == 1u && part[0] == '.') ||
            (len == 2u && part[0] == '.' && part[1] == '.')) return false;
        if (!slash) return true;
        part = slash + 1;
    }
}

static bool safe_directory(const struct stat *st, uid_t euid)
{
    return S_ISDIR(st->st_mode) && (st->st_uid == 0 || st->st_uid == euid) &&
           !((st->st_mode & (S_IWGRP | S_IWOTH)) && !(st->st_mode & S_ISVTX));
}

static bool safe_ancestor_fd(int dir_fd, uid_t euid)
{
    struct stat st;
    return fstat(dir_fd, &st) == 0 && safe_directory(&st, euid);
}

#if !(defined(__linux__) && defined(O_PATH)) && !defined(O_SEARCH)
struct skipped_ancestors {
    char rel[PATH_MAX];
    struct {
        size_t end_len;
        dev_t dev;
        ino_t ino;
    } skipped[32];
    size_t count;
};

static bool skipped_subpath(const struct skipped_ancestors *ancestors, const char *part,
                            char sub[PATH_MAX])
{
    const char *sep = ancestors->count ? "/" : "";
    int len = snprintf(sub, PATH_MAX, "%s%s%s", ancestors->rel, sep, part);
    if (len >= 0 && (size_t)len < PATH_MAX) return true;
    errno = ENAMETOOLONG;
    return false;
}

static bool skipped_ancestors_valid(int dir, struct skipped_ancestors *ancestors, uid_t euid)
{
    for (size_t i = 0u; i < ancestors->count; ++i) {
        size_t end = ancestors->skipped[i].end_len;
        char saved = ancestors->rel[end];
        ancestors->rel[end] = '\0';
        struct stat st;
        bool valid = fstatat(dir, ancestors->rel, &st, AT_SYMLINK_NOFOLLOW) == 0 &&
                     safe_directory(&st, euid) && st.st_dev == ancestors->skipped[i].dev &&
                     st.st_ino == ancestors->skipped[i].ino;
        ancestors->rel[end] = saved;
        if (!valid) {
            errno = EACCES;
            return false;
        }
    }
    return true;
}

static bool skip_search_only_ancestor(int dir, const char *sub, uid_t euid,
                                      struct skipped_ancestors *ancestors)
{
    struct stat st;
    size_t i = ancestors->count;
    if (i == sizeof ancestors->skipped / sizeof ancestors->skipped[0] ||
        fstatat(dir, sub, &st, AT_SYMLINK_NOFOLLOW) != 0 || !safe_directory(&st, euid)) {
        errno = EACCES;
        return false;
    }
    size_t len = strlen(sub);
    memcpy(ancestors->rel, sub, len + 1u);
    ancestors->skipped[i].end_len = len;
    ancestors->skipped[i].dev = st.st_dev;
    ancestors->skipped[i].ino = st.st_ino;
    ++ancestors->count;
    return true;
}
#endif

static int open_retry(const char *path, int flags)
{
    int fd;
    do {
        fd = open(path, flags);
    } while (fd < 0 && errno == EINTR);
    return fd;
}

static int openat_retry(int dir_fd, const char *path, int flags)
{
    int fd;
    do {
        fd = openat(dir_fd, path, flags);
    } while (fd < 0 && errno == EINTR);
    return fd;
}

static int openat_mode_retry(int dir_fd, const char *path, int flags, mode_t mode)
{
    int fd;
    do {
        fd = openat(dir_fd, path, flags, mode);
    } while (fd < 0 && errno == EINTR);
    return fd;
}

#if defined(__linux__) && defined(O_PATH)
static bool proc_fd_path(char *path, size_t cap, int fd)
{
    int n = snprintf(path, cap, "/proc/self/fd/%d", fd);
    if (n > 0 && (size_t)n < cap) return true;
    if (n >= 0) errno = ENAMETOOLONG;
    return false;
}

static bool proc_fd_available(int fd, char *path, size_t cap)
{
    struct stat a, b;
    return proc_fd_path(path, cap, fd) && fstat(fd, &a) == 0 &&
           stat(path, &b) == 0 && a.st_dev == b.st_dev && a.st_ino == b.st_ino;
}
#endif

static int fsync_retry(int fd)
{
    int result;
    do {
        result = fsync(fd);
    } while (result < 0 && errno == EINTR);
    return result;
}

static bool sync_dir_fd(int dir_fd, int *out_err)
{
#if defined(__linux__) && defined(O_PATH)
    char fd_path[32];
    int sfd = proc_fd_path(fd_path, sizeof fd_path, dir_fd)
                  ? open_retry(fd_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC)
                  : -1;
    if (sfd < 0 && (errno == ENOENT || errno == ENOTDIR || errno == EACCES))
        sfd = openat_retry(dir_fd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
#else
    if (fsync_retry(dir_fd) == 0) return true;
    int sfd = -1;
    if (errno == EBADF || errno == EINVAL)
        sfd = openat_retry(dir_fd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
#endif
    if (sfd >= 0) {
        struct stat st1, st2;
        if (fstat(dir_fd, &st1) != 0 || fstat(sfd, &st2) != 0 ||
            st1.st_dev != st2.st_dev || st1.st_ino != st2.st_ino) {
            close(sfd);
            errno = EACCES;
        } else {
            int error = fsync_retry(sfd) == 0 ? 0 : errno;
            if (close(sfd) != 0 && error == 0) error = errno;
            if (error == 0) return true;
            errno = error;
        }
    }
    if (out_err) *out_err = errno;
    return false;
}

static int open_private_parent(char *path, bool create, const char **base, int *out_sync_err)
{
#if defined(__linux__) && defined(O_PATH)
    const int flags = O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
#elif defined(O_SEARCH)
    const int flags = O_SEARCH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
#else
    const int flags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
    struct skipped_ancestors ancestors = {0};
#endif
    uid_t euid = geteuid();
    int dir = open_retry("/", flags);
    if (dir < 0) return -1;
    if (!safe_ancestor_fd(dir, euid)) {
        errno = EACCES;
        goto fail;
    }
    char *part = path + 1;
    char *slash;
    while ((slash = strchr(part, '/')) != NULL) {
        *slash = '\0';
#if !(defined(__linux__) && defined(O_PATH)) && !defined(O_SEARCH)
        char sub[PATH_MAX];
        if (!skipped_ancestors_valid(dir, &ancestors, euid) ||
            !skipped_subpath(&ancestors, part, sub)) goto fail;
#else
        const char *sub = part;
#endif
        bool created = false;
        int child = openat_retry(dir, sub, flags);
        if (child < 0 && errno == ENOENT && create) {
            created = mkdirat(dir, sub, 0700) == 0;
            if (!created && errno != EEXIST) goto fail;
            int sync_err = 0;
#if !(defined(__linux__) && defined(O_PATH)) && !defined(O_SEARCH)
            if (ancestors.count > 0u)
                sync_err = EACCES;
            else
#endif
                (void)sync_dir_fd(dir, &sync_err);
            if (sync_err != 0 && out_sync_err && *out_sync_err == 0)
                *out_sync_err = sync_err;
            child = openat_retry(dir, sub, flags);
#if !(defined(__linux__) && defined(O_PATH))
            if (child < 0 && errno == EACCES && created) {
                struct stat cst;
                if (fstatat(dir, sub, &cst, AT_SYMLINK_NOFOLLOW) == 0) {
                    if (!S_ISDIR(cst.st_mode) || cst.st_uid != euid ||
                        (cst.st_mode & 0077) != 0)
                        errno = EACCES;
                    else if (fchmodat(dir, sub, 0700, 0) == 0)
                        child = openat_retry(dir, sub, flags);
                }
            }
#endif
        }
#if !(defined(__linux__) && defined(O_PATH)) && !defined(O_SEARCH)
        if (child < 0 && errno == EACCES && !created &&
            skip_search_only_ancestor(dir, sub, euid, &ancestors)) {
            part = slash + 1;
            continue;
        }
#endif
        if (child < 0) goto fail;
#if !(defined(__linux__) && defined(O_PATH)) && !defined(O_SEARCH)
        if (!skipped_ancestors_valid(dir, &ancestors, euid)) {
            close(child);
            errno = EACCES;
            goto fail;
        }
#endif

        if (created) {
            struct stat cst;
            int error = 0;
            if (fstat(child, &cst) != 0 || !S_ISDIR(cst.st_mode) ||
                cst.st_uid != euid || (cst.st_mode & 0077) != 0) {
                error = EACCES;
            } else {
#if defined(__linux__) && defined(O_PATH)
                char fd_path[32];
                if (proc_fd_available(child, fd_path, sizeof fd_path)) {
                    if (chmod(fd_path, 0700) != 0) error = errno;
                } else {
                    struct stat nst;
                    if (fstatat(dir, sub, &nst, AT_SYMLINK_NOFOLLOW) != 0 ||
                        nst.st_dev != cst.st_dev || nst.st_ino != cst.st_ino)
                        error = EACCES;
                    else if (fchmodat(dir, sub, 0700, 0) != 0)
                        error = errno;
                    else if (fstat(child, &cst) != 0)
                        error = errno;
                    else if ((cst.st_mode & 0777) != 0700)
                        error = EACCES;
                }
#else
                if (fchmod(child, 0700) != 0) error = errno;
#endif
            }
            if (error) {
                close(child);
                errno = error;
                goto fail;
            }
        }
        if (!safe_ancestor_fd(child, euid)) {
            close(child);
            errno = EACCES;
            goto fail;
        }
        close(dir);
        dir = child;
#if !(defined(__linux__) && defined(O_PATH)) && !defined(O_SEARCH)
        ancestors.rel[0] = '\0';
        ancestors.count = 0u;
#endif
        part = slash + 1;
    }

#if !(defined(__linux__) && defined(O_PATH)) && !defined(O_SEARCH)
    if (ancestors.count > 0u) {
        errno = EACCES;
        goto fail;
    }
#endif
    struct stat st;
    if (fstat(dir, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != euid ||
        (st.st_mode & 0022) != 0) {
        errno = EACCES;
        goto fail;
    }
    *base = part;
    return dir;

fail: {
        int error = errno;
        close(dir);
        errno = error;
        return -1;
    }
}

static bool private_file_owned(const struct stat *st, uid_t euid)
{
    return S_ISREG(st->st_mode) && st->st_uid == euid && (st->st_mode & 0022) == 0;
}

static bool private_target_allowed(int dir, const char *base)
{
    struct stat st;
    if (fstatat(dir, base, &st, AT_SYMLINK_NOFOLLOW) != 0) return errno == ENOENT;
    if (private_file_owned(&st, geteuid()) && st.st_nlink == 1) return true;
    errno = EACCES;
    return false;
}

static bool read_private_file_at(int dir, const char *base, uid_t euid, char *buf, size_t cap,
                                 size_t *out_len, bool *out_found, int *out_err)
{
    int fd = -1;
    *out_found = false;
    *out_len = 0u;
    *out_err = 0;
    for (unsigned int attempt = 0u; attempt < 8u; ++attempt) {
        fd = -1;
        struct stat pre;
#if defined(__linux__) && defined(O_PATH)
        int pfd = openat_retry(dir, base, O_PATH | O_NOFOLLOW | O_CLOEXEC);
        if (pfd < 0) {
            if (errno == ENOENT) return true;
            *out_err = errno;
            return false;
        }
        if (fstat(pfd, &pre) != 0) {
            int err = errno;
            close(pfd);
            *out_err = err;
            return false;
        }
#else
        if (fstatat(dir, base, &pre, AT_SYMLINK_NOFOLLOW) != 0) {
            if (errno == ENOENT) return true;
            *out_err = errno;
            return false;
        }
#endif
        if (!private_file_owned(&pre, euid) || pre.st_nlink > 1) {
#if defined(__linux__) && defined(O_PATH)
            close(pfd);
#endif
            *out_err = EACCES;
            return false;
        }
        if (pre.st_nlink == 0) {
#if defined(__linux__) && defined(O_PATH)
            close(pfd);
#endif
            continue;
        }
#if defined(__linux__) && defined(O_PATH)
        char fd_path[32];
        if (proc_fd_path(fd_path, sizeof fd_path, pfd))
            fd = open_retry(fd_path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
        if (fd < 0 && (errno == ENOENT || errno == ENOTDIR))
            fd = openat_retry(dir, base, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
        int open_err = fd < 0 ? errno : 0;
        close(pfd);
#else
        fd = openat_retry(dir, base, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
        int open_err = fd < 0 ? errno : 0;
#endif
        if (fd < 0) {
            if (open_err == ENOENT) continue;
            *out_err = open_err;
            return false;
        }
        struct stat st;
        if (fstat(fd, &st) != 0) {
            int error = errno;
            close(fd);
            *out_err = error;
            return false;
        }
        if (!private_file_owned(&st, euid) || st.st_nlink > 1) {
            close(fd);
            *out_err = EACCES;
            return false;
        }
        if (st.st_dev != pre.st_dev || st.st_ino != pre.st_ino) {
            close(fd);
            fd = -1;
            continue;
        }
        break;
    }
    if (fd < 0) {
        *out_err = EAGAIN;
        return false;
    }

    int error = 0;
    size_t used = 0u;
    char extra;
    for (;;) {
        size_t count = cap - used;
        if (count > (size_t)SSIZE_MAX) count = (size_t)SSIZE_MAX;
        ssize_t n = count ? read(fd, buf + used, count) : read(fd, &extra, 1u);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) error = errno;
        else if (n > 0 && count == 0u) error = EFBIG;
        if (error || n == 0) break;
        used += (size_t)n;
    }
    if (close(fd) != 0 && !error) error = errno;
    if (error) {
        *out_err = error;
        return false;
    }
    *out_len = used;
    *out_found = true;
    return true;
}

bool inq_platform_read_private_file_optional(const char *path, char *buf, size_t cap,
                                             size_t *out_len, bool *out_found,
                                             char *err_buf, size_t err_cap)
{
    if (out_found) *out_found = false;
    if (out_len) *out_len = 0u;
    if (err_buf && err_cap > 0u) err_buf[0] = '\0';
    if (!private_path_valid(path) || (!buf && cap > 0u)) {
        private_file_error(err_buf, err_cap, "read private file", EINVAL);
        errno = EINVAL;
        return false;
    }
    char *copy = strdup(path);
    if (!copy) {
        int error = errno;
        private_file_error(err_buf, err_cap, "copy private file path", error);
        errno = error;
        return false;
    }
    const char *base;
    int dir = open_private_parent(copy, false, &base, NULL);
    int error = 0;
    size_t len = 0u;
    bool found = false;
    bool ok;
    if (dir < 0) {
        error = errno;
        ok = error == ENOENT;
    } else {
        ok = read_private_file_at(dir, base, geteuid(), buf, cap, &len, &found, &error);
        close(dir);
    }
    free(copy);
    if (!ok) {
        private_file_error(err_buf, err_cap, "read private file", error);
        errno = error;
        return false;
    }
    if (out_len) *out_len = len;
    if (out_found) *out_found = found;
    return true;
}

static enum inq_file_write_status write_private_file_at(
    int dir, const char *base, const char *log_path, const void *data, size_t len,
    int ancestor_sync_err, char *err_buf, size_t err_cap, int *out_err)
{
    bool used_tmpfile = false;
    bool temp_exists = false;
    bool have_fst = false;
    char temp[80];
    struct stat fst, tst;
    int fd = -1;
    int error = 0;
    enum inq_file_write_status status = INQ_FILE_WRITE_FAILED;
    if (!private_target_allowed(dir, base)) goto fail;

#if defined(__linux__) && defined(O_PATH) && defined(O_TMPFILE)
    char dir_proc_path[32];
    bool have_proc = proc_fd_available(dir, dir_proc_path, sizeof dir_proc_path);
    if (have_proc) {
        fd = openat_mode_retry(dir, ".", O_TMPFILE | O_WRONLY | O_CLOEXEC, 0600);
        if (fd >= 0) {
            used_tmpfile = true;
            if (fchmod(fd, 0600) != 0) goto fail;
        } else if (errno != EOPNOTSUPP && errno != EISDIR && errno != EINVAL && errno != ENOENT) {
            goto fail;
        }
    }
#endif

    uint64_t tag = inq_monotonic_ns();
    if (!used_tmpfile) {
        for (unsigned int attempt = 0u; attempt < 64u; ++attempt) {
            snprintf(temp, sizeof temp, ".inqc.%jd.%08x.%u.tmp", (intmax_t)getpid(),
                     (unsigned)(tag ^ (tag >> 32)), attempt);
            if (strcmp(temp, base) == 0) {
                errno = EEXIST;
                continue;
            }
            fd = openat_mode_retry(dir, temp,
                                   O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
            if (fd >= 0 || errno != EEXIST) break;
        }
        if (fd < 0) goto fail;
        temp_exists = true;
        if (fchmod(fd, 0600) != 0) goto fail;
    }

    const unsigned char *bytes = data;
    size_t written = 0u;
    while (written < len) {
        size_t count = len - written;
        if (count > (size_t)SSIZE_MAX) count = (size_t)SSIZE_MAX;
        ssize_t n = write(fd, bytes + written, count);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            if (n == 0) errno = EIO;
            goto fail;
        }
        written += (size_t)n;
    }
    if (fsync_retry(fd) != 0 || fstat(fd, &fst) != 0) goto fail;
    have_fst = true;

    if (!S_ISREG(fst.st_mode) || fst.st_uid != geteuid() || (fst.st_mode & 0777) != 0600 ||
        fst.st_nlink != (used_tmpfile ? 0u : 1u)) {
        errno = EACCES;
        goto fail;
    }
#if defined(__linux__) && defined(O_PATH) && defined(O_TMPFILE)
    if (used_tmpfile) {
        char fd_path[32];
        if (!proc_fd_path(fd_path, sizeof fd_path, fd)) goto fail;
        for (unsigned int attempt = 0u; attempt < 64u; ++attempt) {
            snprintf(temp, sizeof temp, ".inqc.%jd.%08x.%u.tmp", (intmax_t)getpid(),
                     (unsigned)(tag ^ (tag >> 32)), attempt);
            if (strcmp(temp, base) == 0) {
                errno = EEXIST;
                continue;
            }
            if (linkat(AT_FDCWD, fd_path, dir, temp, AT_SYMLINK_FOLLOW) == 0) {
                temp_exists = true;
                break;
            }
            if (errno != EEXIST) goto fail;
        }
        if (!temp_exists || fstat(fd, &tst) != 0) goto fail;
        if (tst.st_nlink != 1) {
            errno = EACCES;
            goto fail;
        }
    }
#endif
    if (fstatat(dir, temp, &tst, AT_SYMLINK_NOFOLLOW) != 0) goto fail;
    if (fst.st_dev != tst.st_dev || fst.st_ino != tst.st_ino || tst.st_nlink != 1) {
        errno = EACCES;
        goto fail;
    }
    if (!private_target_allowed(dir, base) || renameat(dir, temp, dir, base) != 0) goto fail;
    temp_exists = false;
    if (close(fd) != 0)
        inq_logf(INQ_LOG_WARN, "platform", "close private file %s: %s", log_path, strerror(errno));
    fd = -1;

    int leaf_sync_err = 0;
    (void)sync_dir_fd(dir, &leaf_sync_err);
    if (leaf_sync_err != 0 || ancestor_sync_err != 0) {
        error = leaf_sync_err ? leaf_sync_err : ancestor_sync_err;
        private_file_error(err_buf, err_cap, "sync private file directory", error);
        status = INQ_FILE_WRITE_UNSYNCED;
    } else {
        status = INQ_FILE_WRITE_OK;
    }
    goto done;

fail:
    error = errno;
    if (fd >= 0) {
        if (temp_exists && !have_fst) have_fst = fstat(fd, &fst) == 0;
        if (temp_exists && have_fst && fstatat(dir, temp, &tst, AT_SYMLINK_NOFOLLOW) == 0 &&
            tst.st_dev == fst.st_dev && tst.st_ino == fst.st_ino &&
            unlinkat(dir, temp, 0) != 0 && errno != ENOENT)
            inq_logf(INQ_LOG_WARN, "platform", "remove temporary private file %s: %s",
                     temp, strerror(errno));
        close(fd);
    }
    private_file_error(err_buf, err_cap, "write private file", error);
done:
    *out_err = error;
    return status;
}

enum inq_file_write_status inq_platform_write_private_file_atomic(
    const char *path, const void *data, size_t len, bool create_parent_dirs,
    char *err_buf, size_t err_cap)
{
    if (err_buf && err_cap > 0u) err_buf[0] = '\0';
    if (!private_path_valid(path) || (!data && len > 0u)) {
        private_file_error(err_buf, err_cap, "write private file", EINVAL);
        errno = EINVAL;
        return INQ_FILE_WRITE_FAILED;
    }

    char *copy = strdup(path);
    if (!copy) {
        int error = errno;
        private_file_error(err_buf, err_cap, "copy private file path", error);
        errno = error;
        return INQ_FILE_WRITE_FAILED;
    }

    const char *base;
    int ancestor_sync_err = 0;
    int error = 0;
    enum inq_file_write_status status = INQ_FILE_WRITE_FAILED;
    int dir = open_private_parent(copy, create_parent_dirs, &base, &ancestor_sync_err);
    if (dir >= 0) {
        status = write_private_file_at(dir, base, path, data, len, ancestor_sync_err,
                                       err_buf, err_cap, &error);
        close(dir);
    } else {
        error = errno;
        private_file_error(err_buf, err_cap, "write private file", error);
    }
    free(copy);
    if (error) errno = error;
    return status;
}

static bool lock_private_update_mutex(uint64_t deadline_ns, int *out_err)
{
    for (;;) {
        int rc = pthread_mutex_trylock(&g_private_update_mutex);
        if (rc == 0) return true;
        if (rc != EBUSY) {
            *out_err = rc;
            return false;
        }
        if (inq_monotonic_ns() >= deadline_ns) {
            *out_err = EAGAIN;
            return false;
        }
        inq_sleep_ms(2u);
    }
}

static int lock_private_file_at(int dir, const char *base, uid_t euid, uint64_t deadline_ns,
                                int *out_err)
{
    struct inq_hash64 h;
    inq_hash64_init(&h);
    inq_hash64_bytes(&h, base, strlen(base));
    uint64_t digest = inq_hash64_finish(&h);
    char lock_name[32];
    (void)snprintf(lock_name, sizeof lock_name, ".inql.%016" PRIx64 ".lock", digest);

    for (unsigned int attempt = 0u; attempt < 16u; ++attempt) {
        int lfd = -1;
        bool exists = false;
        struct stat pre = {0};
#if defined(__linux__) && defined(O_PATH)
        int pfd = openat_retry(dir, lock_name, O_PATH | O_NOFOLLOW | O_CLOEXEC);
        if (pfd >= 0) {
            exists = true;
            if (fstat(pfd, &pre) != 0) {
                int err = errno;
                close(pfd);
                *out_err = err;
                return -1;
            }
            if (!S_ISREG(pre.st_mode) || pre.st_uid != euid ||
                (pre.st_mode & 0777) != 0600 || pre.st_nlink != 1) {
                close(pfd);
                *out_err = EACCES;
                return -1;
            }
            char fd_path[32];
            if (proc_fd_path(fd_path, sizeof fd_path, pfd))
                lfd = open_retry(fd_path, O_RDWR | O_CLOEXEC | O_NONBLOCK);
            if (lfd < 0 && (errno == ENOENT || errno == ENOTDIR))
                lfd = openat_retry(dir, lock_name, O_RDWR | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
            int open_err = lfd < 0 ? errno : 0;
            close(pfd);
            if (lfd < 0) {
                if (open_err == ENOENT) continue;
                *out_err = open_err;
                return -1;
            }
        } else if (errno != ENOENT) {
            *out_err = errno;
            return -1;
        }
#else
        if (fstatat(dir, lock_name, &pre, AT_SYMLINK_NOFOLLOW) == 0) {
            exists = true;
            if (!S_ISREG(pre.st_mode) || pre.st_uid != euid ||
                (pre.st_mode & 0777) != 0600 || pre.st_nlink != 1) {
                *out_err = EACCES;
                return -1;
            }
            lfd = openat_retry(dir, lock_name, O_RDWR | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
            if (lfd < 0) {
                if (errno == ENOENT) continue;
                *out_err = errno;
                return -1;
            }
        } else if (errno != ENOENT) {
            *out_err = errno;
            return -1;
        }
#endif

        if (!exists) {
#if defined(__linux__) && defined(O_PATH) && defined(O_TMPFILE)
            char dir_proc_path[32];
            if (proc_fd_available(dir, dir_proc_path, sizeof dir_proc_path)) {
                int tfd = openat_mode_retry(dir, ".", O_TMPFILE | O_RDWR | O_CLOEXEC, 0600);
                if (tfd >= 0) {
                    struct stat tfst;
                    char fd_path[32];
                    if (fchmod(tfd, 0600) != 0 || fstat(tfd, &tfst) != 0 ||
                        !proc_fd_path(fd_path, sizeof fd_path, tfd)) {
                        *out_err = errno;
                        close(tfd);
                        return -1;
                    }
                    if (!S_ISREG(tfst.st_mode) || tfst.st_uid != euid ||
                        (tfst.st_mode & 0777) != 0600 || tfst.st_nlink != 0) {
                        *out_err = EACCES;
                        close(tfd);
                        return -1;
                    }
                    if (linkat(AT_FDCWD, fd_path, dir, lock_name, AT_SYMLINK_FOLLOW) == 0) {
                        lfd = tfd;
                    } else {
                        int link_err = errno;
                        close(tfd);
                        if (link_err == EEXIST) continue;
                        if (link_err != EOPNOTSUPP && link_err != EINVAL && link_err != ENOENT) {
                            *out_err = link_err;
                            return -1;
                        }
                    }
                } else if (errno != EOPNOTSUPP && errno != EISDIR && errno != EINVAL &&
                           errno != ENOENT) {
                    *out_err = errno;
                    return -1;
                }
            }
#endif

#if defined(__linux__) && defined(SYS_renameat2)
            if (lfd < 0) {
                char tmp[80];
                uint64_t tag = inq_monotonic_ns();
                int tfd = -1;
                for (unsigned int temp_attempt = 0u; temp_attempt < 64u; ++temp_attempt) {
                    (void)snprintf(tmp, sizeof tmp, ".inql.%jd.%08x.%u.%u.tmp",
                                   (intmax_t)getpid(), (unsigned)(tag ^ (tag >> 32)),
                                   attempt, temp_attempt);
                    if (strcmp(tmp, base) == 0 || strcmp(tmp, lock_name) == 0) {
                        errno = EEXIST;
                        continue;
                    }
                    tfd = openat_mode_retry(dir, tmp,
                                            O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
                                            0600);
                    if (tfd >= 0 || errno != EEXIST) break;
                }
                if (tfd < 0) {
                    *out_err = errno;
                    return -1;
                }

                int temp_err = fchmod(tfd, 0600) == 0 ? 0 : errno;
                struct stat tfst;
                if (fstat(tfd, &tfst) != 0) {
                    int fst_err = errno;
                    close(tfd);
                    *out_err = temp_err ? temp_err : fst_err;
                    return -1;
                }
                if (temp_err == 0 &&
                    (!S_ISREG(tfst.st_mode) || tfst.st_uid != euid ||
                     (tfst.st_mode & 0777) != 0600 || tfst.st_nlink != 1))
                    temp_err = EACCES;

                struct stat tst;
                if (temp_err == 0) {
                    if (fstatat(dir, tmp, &tst, AT_SYMLINK_NOFOLLOW) != 0)
                        temp_err = errno;
                    else if (tst.st_dev != tfst.st_dev || tst.st_ino != tfst.st_ino ||
                             tst.st_nlink != 1)
                        temp_err = EACCES;
                }

                long rrc = -1;
                int rename_err = 0;
                if (temp_err == 0) {
                    rrc = syscall(SYS_renameat2, dir, tmp, dir, lock_name,
                                  (unsigned int)RENAME_NOREPLACE);
                    rename_err = rrc < 0 ? errno : 0;
                }
                if (temp_err == 0 && rrc == 0) {
                    lfd = tfd;
                } else {
                    if (fstatat(dir, tmp, &tst, AT_SYMLINK_NOFOLLOW) == 0 &&
                        tst.st_dev == tfst.st_dev && tst.st_ino == tfst.st_ino)
                        (void)unlinkat(dir, tmp, 0);
                    close(tfd);
                    if (temp_err != 0) {
                        *out_err = temp_err;
                        return -1;
                    }
                    if (rename_err == EEXIST) continue;
                    if (rename_err != ENOSYS && rename_err != EINVAL && rename_err != EOPNOTSUPP) {
                        *out_err = rename_err;
                        return -1;
                    }
                }
            }
#endif

            if (lfd < 0) {
                int tfd = openat_mode_retry(dir, lock_name,
                                            O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
                                            0600);
                if (tfd < 0) {
                    if (errno == EEXIST) continue;
                    *out_err = errno;
                    return -1;
                }
                if (fchmod(tfd, 0600) != 0) {
                    *out_err = errno;
                    close(tfd);
                    return -1;
                }
                lfd = tfd;
            }
        }

        struct stat lst;
        if (fstat(lfd, &lst) != 0) {
            *out_err = errno;
            close(lfd);
            return -1;
        }
        if (!S_ISREG(lst.st_mode) || lst.st_uid != euid || (lst.st_mode & 0777) != 0600 ||
            lst.st_nlink != 1) {
            close(lfd);
            *out_err = EACCES;
            return -1;
        }
        if (exists && (lst.st_dev != pre.st_dev || lst.st_ino != pre.st_ino)) {
            close(lfd);
            continue;
        }

        struct flock fl = { .l_type = F_WRLCK, .l_whence = SEEK_SET, .l_start = 0, .l_len = 0 };
        for (;;) {
            int lrc = -1;
#ifdef F_OFD_SETLK
            do {
                lrc = fcntl(lfd, F_OFD_SETLK, &fl);
            } while (lrc < 0 && errno == EINTR);
            if (lrc < 0 && errno == EINVAL)
#endif
                do {
                    lrc = fcntl(lfd, F_SETLK, &fl);
                } while (lrc < 0 && errno == EINTR);
            if (lrc == 0) break;
            int lerr = errno;
            if (lerr != EAGAIN && lerr != EACCES) {
                *out_err = lerr;
                close(lfd);
                return -1;
            }
            if (inq_monotonic_ns() >= deadline_ns) {
                *out_err = EAGAIN;
                close(lfd);
                return -1;
            }
            inq_sleep_ms(2u);
        }

        struct stat cst;
        if (fstatat(dir, lock_name, &cst, AT_SYMLINK_NOFOLLOW) == 0 &&
            cst.st_dev == lst.st_dev && cst.st_ino == lst.st_ino)
            return lfd;
        close(lfd);
    }

    *out_err = EACCES;
    return -1;
}

enum inq_file_write_status inq_platform_update_private_file_atomic(
    const char *path, size_t max_read_bytes, size_t max_write_bytes,
    bool create_parent_dirs, uint32_t lock_timeout_ms,
    inq_private_file_transform_fn transform, void *opaque,
    char *err_buf, size_t err_cap)
{
    if (err_buf && err_cap > 0u) err_buf[0] = '\0';
    if (!private_path_valid(path) || !transform || max_write_bytes == 0u) {
        private_file_error(err_buf, err_cap, "write private file", EINVAL);
        errno = EINVAL;
        return INQ_FILE_WRITE_FAILED;
    }

    uint64_t now_ns = inq_monotonic_ns();
    uint64_t wait_ns = (uint64_t)lock_timeout_ms * UINT64_C(1000000);
    uint64_t deadline_ns = (now_ns > UINT64_MAX - wait_ns) ? UINT64_MAX : (now_ns + wait_ns);
    bool mutex_locked = false;
    char *copy = strdup(path);
    char *in_buf = max_read_bytes ? malloc(max_read_bytes) : NULL;
    char *out_buf = malloc(max_write_bytes);
    int dir = -1;
    int lock_fd = -1;
    int error = 0;
    enum inq_file_write_status status = INQ_FILE_WRITE_FAILED;
    if (!copy || (max_read_bytes && !in_buf) || !out_buf) {
        error = ENOMEM;
        private_file_error(err_buf, err_cap, "allocate private file buffers", error);
        goto done;
    }

    mutex_locked = lock_private_update_mutex(deadline_ns, &error);
    if (!mutex_locked) {
        private_file_error(err_buf, err_cap, "lock private file", error);
        goto done;
    }

    const char *base;
    int ancestor_sync_err = 0;
    dir = open_private_parent(copy, create_parent_dirs, &base, &ancestor_sync_err);
    if (dir < 0) {
        error = errno;
        private_file_error(err_buf, err_cap, "write private file", error);
        goto done;
    }

    uid_t euid = geteuid();
    lock_fd = lock_private_file_at(dir, base, euid, deadline_ns, &error);
    if (lock_fd < 0) {
        private_file_error(err_buf, err_cap, "lock private file", error);
        goto done;
    }

    size_t in_len;
    bool found;
    if (!read_private_file_at(dir, base, euid, in_buf, max_read_bytes, &in_len, &found, &error)) {
        private_file_error(err_buf, err_cap, "read private file", error);
        goto done;
    }

    size_t out_len = 0u;
    bool xform_ok = transform(found ? in_buf : NULL, found ? in_len : 0u, found,
                              out_buf, max_write_bytes, &out_len, err_buf, err_cap, opaque);
    if (!xform_ok || out_len > max_write_bytes) {
        error = out_len > max_write_bytes ? EFBIG : EINVAL;
        if (err_buf && err_cap > 0u && err_buf[0] == '\0')
            private_file_error(err_buf, err_cap, "transform private file", error);
        goto done;
    }

    status = write_private_file_at(dir, base, path, out_buf, out_len, ancestor_sync_err,
                                   err_buf, err_cap, &error);

done:
    if (lock_fd >= 0) close(lock_fd);
    if (dir >= 0) close(dir);
    if (mutex_locked) pthread_mutex_unlock(&g_private_update_mutex);
    free(out_buf);
    free(in_buf);
    free(copy);
    if (error) errno = error;
    return status;
}

const char *inq_platform_name(void)
{
    return "platform";
}

unsigned int inq_platform_api_version(void)
{
    return 1u;
}

static bool clean_abs_dir(const char *raw, char *dst, size_t cap)
{
    if (!raw || raw[0] != '/' || cap < 2u) return false;

    size_t used = 0u;
    const char *part = raw;
    while (*part != '\0') {
        while (*part == '/') ++part;
        size_t len = strcspn(part, "/");
        if (len == 0u) break;
        if (len == 2u && part[0] == '.' && part[1] == '.') return false;
        if (len != 1u || part[0] != '.') {
            if (len >= cap - used - 1u) return false;
            dst[used++] = '/';
            memcpy(dst + used, part, len);
            used += len;
        }
        part += len;
    }
    if (used == 0u) dst[used++] = '/';
    dst[used] = '\0';
    return true;
}

static bool join_path(const char *base, const char *sub, char *out, size_t cap)
{
    const char *sep = (strcmp(base, "/") == 0) ? "" : "/";
    int n = snprintf(out, cap, "%s%s%s", base, sep, sub);
    return n > 0 && (size_t)n < cap;
}

bool inq_platform_resolve_paths(struct inq_platform_paths *out)
{
    if (!out) return false;
    memset(out, 0, sizeof *out);

    char home[512];
    bool have_home = clean_abs_dir(getenv("HOME"), home, sizeof home);

    char cfg_base[512];
    if (clean_abs_dir(getenv("XDG_CONFIG_HOME"), cfg_base, sizeof cfg_base)) {
        if (!join_path(cfg_base, "inquisitorport", out->config_dir, sizeof out->config_dir))
            return false;
    } else if (!have_home ||
               !join_path(home, ".config/inquisitorport", out->config_dir, sizeof out->config_dir)) {
        return false;
    }

    char data_base[512];
    if (clean_abs_dir(getenv("XDG_DATA_HOME"), data_base, sizeof data_base)) {
        if (!join_path(data_base, "inquisitorport", out->data_dir, sizeof out->data_dir))
            return false;
    } else if (!have_home ||
               !join_path(home, ".local/share/inquisitorport", out->data_dir, sizeof out->data_dir)) {
        return false;
    }

    if (!join_path(out->data_dir, "saves", out->save_dir, sizeof out->save_dir)) {
        memset(out, 0, sizeof *out);
        return false;
    }
    return true;
}

bool inq_platform_canonicalize_existing_dir(const char *dir, char *out, size_t cap)
{
    if (out && cap > 0u) out[0] = '\0';
    if (!dir || !out || cap < 2u || dir[0] != '/') return false;

    size_t clean_cap = strlen(dir) + 2u;
    char *clean = malloc(clean_cap);
    if (!clean || !clean_abs_dir(dir, clean, clean_cap)) {
        free(clean);
        return false;
    }

    enum { CANON_PATH_MAX = 16384u };
    char *resolved = malloc(CANON_PATH_MAX);
    char *pending = malloc(CANON_PATH_MAX);
    char *next_pending = malloc(CANON_PATH_MAX);
    int dir_fd = -1;
#if !(defined(__linux__) && defined(O_PATH)) && !defined(O_SEARCH)
    struct skipped_ancestors ancestors = {0};
#endif
    if (!resolved || !pending || !next_pending || strlen(clean) >= CANON_PATH_MAX)
        goto fail;

    resolved[0] = '/';
    resolved[1] = '\0';
    size_t resolved_len = 1u;
    size_t pending_len = strlen(clean + 1);
    memcpy(pending, clean + 1, pending_len + 1u);
    free(clean);
    clean = NULL;
    size_t pos = 0u, symlink_end = 0u;
    unsigned symlinks_left = 16u;

#if defined(__linux__) && defined(O_PATH)
    const int flags = O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
#elif defined(O_SEARCH)
    const int flags = O_SEARCH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
#else
    const int flags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
#endif
    uid_t euid = geteuid();
    dir_fd = open_retry("/", flags);
    if (dir_fd < 0 || !safe_ancestor_fd(dir_fd, euid)) goto fail;

    while (pos < pending_len) {
        while (pos < pending_len && pending[pos] == '/') ++pos;
        if (pos >= pending_len) break;

        size_t comp_start = pos;
        size_t comp_len = strcspn(pending + pos, "/");
        if (comp_len == 0u) goto fail;
        size_t comp_end = comp_start + comp_len;
        size_t next_pos = comp_end;
        while (next_pos < pending_len && pending[next_pos] == '/') ++next_pos;
        bool from_symlink = comp_start < symlink_end;

        char saved_ch = pending[comp_end];
        pending[comp_end] = '\0';
        const char *comp = pending + comp_start;
        if (comp_len == 1u && comp[0] == '.') {
            pending[comp_end] = saved_ch;
            pos = next_pos;
            continue;
        }
        if (comp_len == 2u && comp[0] == '.' && comp[1] == '.') {
            pending[comp_end] = saved_ch;
            if (!from_symlink) goto fail;
#if !(defined(__linux__) && defined(O_PATH)) && !defined(O_SEARCH)
            if (ancestors.count > 0u) {
                --ancestors.count;
                if (ancestors.count == 0u)
                    ancestors.rel[0] = '\0';
                else
                    ancestors.rel[ancestors.skipped[ancestors.count - 1u].end_len] = '\0';
                if (!skipped_ancestors_valid(dir_fd, &ancestors, euid)) goto fail;
            } else
#endif
            {
                int pfd = openat_retry(dir_fd, "..", flags);
                if (pfd < 0 || !safe_ancestor_fd(pfd, euid)) {
                    if (pfd >= 0) close(pfd);
                    goto fail;
                }
                close(dir_fd);
                dir_fd = pfd;
            }
            while (resolved_len > 1u && resolved[resolved_len - 1u] != '/')
                --resolved_len;
            if (resolved_len > 1u) --resolved_len;
            resolved[resolved_len] = '\0';
            pos = next_pos;
            continue;
        }

#if !(defined(__linux__) && defined(O_PATH)) && !defined(O_SEARCH)
        char sub[PATH_MAX];
        if (!skipped_ancestors_valid(dir_fd, &ancestors, euid) ||
            !skipped_subpath(&ancestors, comp, sub)) {
            pending[comp_end] = saved_ch;
            goto fail;
        }
#else
        const char *sub = comp;
#endif
        int child = openat_retry(dir_fd, sub, flags);
        int open_err = errno;
        pending[comp_end] = saved_ch;
        bool descended = child >= 0;
        if (descended) {
#if !(defined(__linux__) && defined(O_PATH)) && !defined(O_SEARCH)
            if (!skipped_ancestors_valid(dir_fd, &ancestors, euid)) {
                close(child);
                goto fail;
            }
#endif
            if (!safe_ancestor_fd(child, euid)) {
                close(child);
                goto fail;
            }
            close(dir_fd);
            dir_fd = child;
#if !(defined(__linux__) && defined(O_PATH)) && !defined(O_SEARCH)
            ancestors.rel[0] = '\0';
            ancestors.count = 0u;
        } else if (open_err == EACCES) {
            descended = skip_search_only_ancestor(dir_fd, sub, euid, &ancestors);
#endif
        }
        if (descended) {
            size_t need_slash = (resolved_len > 1u) ? 1u : 0u;
            if (resolved_len + need_slash + comp_len >= CANON_PATH_MAX) goto fail;
            if (need_slash) resolved[resolved_len++] = '/';
            memcpy(resolved + resolved_len, pending + comp_start, comp_len);
            resolved_len += comp_len;
            resolved[resolved_len] = '\0';
            pos = next_pos;
            continue;
        }
        if (open_err == ENOENT) {
            if (from_symlink) goto fail;
            size_t tail_len = pending_len - comp_start;
            size_t need_slash = (resolved_len > 1u) ? 1u : 0u;
            if (resolved_len + need_slash + tail_len >= CANON_PATH_MAX) goto fail;
            if (need_slash) resolved[resolved_len++] = '/';
            memcpy(resolved + resolved_len, pending + comp_start, tail_len + 1u);
            resolved_len += tail_len;
            break;
        }
        if (open_err != ELOOP && open_err != ENOTDIR && open_err != EMLINK) goto fail;

        struct stat lst;
        char target[4096];
        ssize_t tlen = -1;
        pending[comp_end] = '\0';
#if defined(__linux__) && defined(O_PATH)
        int lfd = openat_retry(dir_fd, sub, O_PATH | O_NOFOLLOW | O_CLOEXEC);
        bool link_ok = false;
        if (lfd >= 0) {
            link_ok = fstat(lfd, &lst) == 0 && S_ISLNK(lst.st_mode) &&
                      (lst.st_uid == 0 || lst.st_uid == euid);
            if (link_ok) tlen = readlinkat(lfd, "", target, sizeof target);
            close(lfd);
        }
#else
        bool link_ok = fstatat(dir_fd, sub, &lst, AT_SYMLINK_NOFOLLOW) == 0 &&
                       S_ISLNK(lst.st_mode) && (lst.st_uid == 0 || lst.st_uid == euid);
        if (link_ok) tlen = readlinkat(dir_fd, sub, target, sizeof target);
#endif
        pending[comp_end] = saved_ch;
        if (!link_ok || tlen <= 0 || (size_t)tlen >= sizeof target ||
            memchr(target, '\0', (size_t)tlen) != NULL || symlinks_left == 0u)
            goto fail;
        --symlinks_left;

        const char *tstart = target;
        size_t t_eff_len = (size_t)tlen;
        if (tstart[0] == '/') {
            int rfd = open_retry("/", flags);
            if (rfd < 0 || !safe_ancestor_fd(rfd, euid)) {
                if (rfd >= 0) close(rfd);
                goto fail;
            }
            close(dir_fd);
            dir_fd = rfd;
#if !(defined(__linux__) && defined(O_PATH)) && !defined(O_SEARCH)
            ancestors.rel[0] = '\0';
            ancestors.count = 0u;
#endif
            resolved[0] = '/';
            resolved[1] = '\0';
            resolved_len = 1u;
            while (t_eff_len > 0u && *tstart == '/') {
                ++tstart;
                --t_eff_len;
            }
        }
        while (t_eff_len > 0u && tstart[t_eff_len - 1u] == '/') --t_eff_len;

        size_t rest_len = pending_len - next_pos;
        size_t rest_sym = (symlink_end > next_pos) ? (symlink_end - next_pos) : 0u;
        size_t need_sep = (t_eff_len > 0u && rest_len > 0u) ? 1u : 0u;
        size_t next_len = t_eff_len + need_sep + rest_len;
        if (next_len >= CANON_PATH_MAX) goto fail;
        if (t_eff_len > 0u) memcpy(next_pending, tstart, t_eff_len);
        if (need_sep) next_pending[t_eff_len] = '/';
        if (rest_len > 0u)
            memcpy(next_pending + t_eff_len + need_sep, pending + next_pos, rest_len);
        next_pending[next_len] = '\0';
        memcpy(pending, next_pending, next_len + 1u);
        pending_len = next_len;
        symlink_end = t_eff_len + (rest_sym > 0u ? need_sep + rest_sym : 0u);
        pos = 0u;
    }

    if (resolved_len >= cap) goto fail;
    memcpy(out, resolved, resolved_len + 1u);
    close(dir_fd);
    free(next_pending);
    free(pending);
    free(resolved);
    return true;

fail:
    if (dir_fd >= 0) close(dir_fd);
    free(next_pending);
    free(pending);
    free(resolved);
    free(clean);
    out[0] = '\0';
    return false;
}

uint64_t inq_monotonic_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0 || ts.tv_sec < 0 || ts.tv_nsec < 0)
        return 0u;
    return (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
}

void inq_sleep_ms(uint32_t ms)
{
    if (ms == 0u) return;
    struct timespec req;
    req.tv_sec = (time_t)(ms / 1000u);
    req.tv_nsec = (long)(ms % 1000u) * 1000000L;
    while (nanosleep(&req, &req) != 0 && errno == EINTR) {}
}

void inq_sleep_ns(uint64_t ns)
{
    while (ns > 0u) {
        uint64_t chunk = ns > UINT64_C(1000000000000000000)
                       ? UINT64_C(1000000000000000000) : ns;
        struct timespec req = { (time_t)(chunk / UINT64_C(1000000000)),
                                (long)(chunk % UINT64_C(1000000000)) };
        while (nanosleep(&req, &req) != 0) {
            if (errno != EINTR) return;
        }
        ns -= chunk;
    }
}

void inq_sleep_until_ns(uint64_t deadline_ns)
{
    if (deadline_ns == 0u) return;
    uint64_t now = inq_monotonic_ns();
    if (now >= deadline_ns) return;
#if defined(CLOCK_MONOTONIC) && !defined(__APPLE__)
    uint64_t secs = deadline_ns / UINT64_C(1000000000);
    uint64_t rem = deadline_ns - now;
    if (rem > UINT64_C(86400000000000) || secs > (uint64_t)INT32_MAX) {
        inq_sleep_ns(rem);
        return;
    }
    uint64_t sleep_deadline_ns = deadline_ns;
    if (rem > UINT64_C(300000))
        sleep_deadline_ns -= UINT64_C(300000);
    struct timespec ts = { .tv_sec = (time_t)(sleep_deadline_ns / UINT64_C(1000000000)),
                           .tv_nsec = (long)(sleep_deadline_ns % UINT64_C(1000000000)) };
    int rc;
    while ((rc = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL)) == EINTR) {}
    if (rem > UINT64_C(300000)) {
        now = inq_monotonic_ns();
        while (now < deadline_ns) {
            (void)sched_yield();
            now = inq_monotonic_ns();
        }
    }
#else
    uint64_t rem = deadline_ns - now;
    if (rem > UINT64_C(300000)) {
        inq_sleep_ns(rem - UINT64_C(300000));
        now = inq_monotonic_ns();
        while (now < deadline_ns) {
            (void)sched_yield();
            now = inq_monotonic_ns();
        }
    } else {
        inq_sleep_ns(rem);
    }
#endif
}

static bool g_plat_init = false;
static bool g_sdl_init = false;
static bool g_app_quit = false;
static struct inq_window *g_win_head = NULL;
static uint64_t g_sdl_anchor_ns = 0u;
static uint64_t g_sdl_anchor_ms = 0u;
static uint64_t g_sdl_epoch = 0u;

struct inq_window {
    SDL_Window *sdl_win;
    Uint32 sdl_id;
    bool has_gl;
    bool close_requested;
    bool damaged;
    bool destroy_pending;
    bool linked;
    uint32_t busy;
    struct inq_window *prev;
    struct inq_window *next;
};

static void unlink_window(struct inq_window *win)
{
    if (!win || !win->linked) return;
    if (win->prev) win->prev->next = win->next;
    else if (g_win_head == win) g_win_head = win->next;
    if (win->next) win->next->prev = win->prev;
    win->prev = NULL;
    win->next = NULL;
    win->linked = false;
}

static void free_event_payload(SDL_Event *ev)
{
    if (!ev) return;
    if ((ev->type == SDL_DROPFILE || ev->type == SDL_DROPTEXT) && ev->drop.file) {
        SDL_free(ev->drop.file);
        ev->drop.file = NULL;
    }
#if SDL_VERSION_ATLEAST(2, 0, 22)
    if (ev->type == SDL_TEXTEDITING_EXT && ev->editExt.text) {
        SDL_free(ev->editExt.text);
        ev->editExt.text = NULL;
    }
#endif
}

static bool init_sdl_once(void)
{
#if SDL_VERSION_ATLEAST(2, 0, 22) && defined(SDL_HINT_IME_SUPPORT_EXTENDED_TEXT)
    (void)SDL_SetHint(SDL_HINT_IME_SUPPORT_EXTENDED_TEXT, "1");
#endif
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_GAMECONTROLLER) != 0)
        return false;
    uint64_t ns0 = inq_monotonic_ns();
    uint64_t ms0 = (uint64_t)SDL_GetTicks();
    uint64_t ns1 = inq_monotonic_ns();
    g_sdl_anchor_ns = (ns1 >= ns0) ? (ns0 + (ns1 - ns0) / 2u) : ns0;
    g_sdl_anchor_ms = ms0;
    g_sdl_init = true;
    SDL_StopTextInput();
    g_app_quit = false;
    g_sdl_epoch++;
    return true;
}

bool inq_platform_init(bool headless)
{
    if (g_plat_init) {
        if (!headless && !g_sdl_init)
            return init_sdl_once();
        return true;
    }
    if (!headless) {
        if (!init_sdl_once())
            return false;
    }
    g_plat_init = true;
    return true;
}

void inq_platform_shutdown(void)
{
    struct inq_window *w = g_win_head;
    while (w) {
        struct inq_window *next = w->next;
        if (w->sdl_win) {
            SDL_DestroyWindow(w->sdl_win);
            w->sdl_win = NULL;
        }
        w->sdl_id = 0u;
        w->prev = NULL;
        w->next = NULL;
        w->linked = false;
        /* Do not free(w) here (even if w->busy > 0u); callers own struct inq_window until inq_window_destroy(). */
        w = next;
    }
    g_win_head = NULL;
    g_app_quit = false;
    g_sdl_anchor_ns = 0u;
    g_sdl_anchor_ms = 0u;
    inq_platform_set_text_input(false);
    if (g_sdl_init) {
        SDL_Quit();
        g_sdl_init = false;
    }
    g_sdl_epoch++;
    g_plat_init = false;
}

void inq_platform_set_text_input(bool enabled)
{
    if (!g_sdl_init)
        return;
    bool active = SDL_IsTextInputActive() != SDL_FALSE;
    if (enabled == active)
        return;
    if (enabled)
        SDL_StartTextInput();
    else
        SDL_StopTextInput();
}

struct inq_window *inq_window_create(const char *title, uint32_t width,
                                     uint32_t height, bool fullscreen)
{
    if (!g_plat_init || !g_sdl_init || width == 0u || height == 0u ||
        width > (uint32_t)INT_MAX || height > (uint32_t)INT_MAX)
        return NULL;
    Uint32 flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI |
                   (fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0u);
    const char *drv = SDL_GetCurrentVideoDriver();
    bool dummy = drv && strcmp(drv, "dummy") == 0;
    bool has_gl = false;
    SDL_Window *sw = NULL;
    if (!dummy) {
        int i;
        for (i = 0; i < 3 && !sw; ++i) {
            SDL_GL_ResetAttributes();
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, i < 2 ? SDL_GL_CONTEXT_PROFILE_ES : 0);
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, i == 0 ? 3 : 2);
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, i == 2 ? 1 : 0);
            SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
            sw = SDL_CreateWindow(title ? title : "Inquisitor", SDL_WINDOWPOS_CENTERED,
                                  SDL_WINDOWPOS_CENTERED, (int)width, (int)height,
                                  flags | SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
            if (sw) {
                SDL_GLContext ctx = SDL_GL_CreateContext(sw);
                if (ctx) SDL_GL_DeleteContext(ctx);
                else { SDL_DestroyWindow(sw); sw = NULL; }
            }
        }
        has_gl = sw != NULL;
    }
    if (!sw) {
        SDL_GL_ResetAttributes();
        sw = SDL_CreateWindow(title ? title : "Inquisitor", SDL_WINDOWPOS_CENTERED,
                              SDL_WINDOWPOS_CENTERED, (int)width, (int)height,
                              flags | SDL_WINDOW_SHOWN);
    }
    if (!sw) return NULL;
    if (!fullscreen) SDL_SetWindowMinimumSize(sw, 640, 480);
    struct inq_window *win = calloc(1u, sizeof *win);
    if (!win) {
        SDL_DestroyWindow(sw);
        return NULL;
    }
    win->sdl_win = sw;
    win->has_gl = has_gl;
    win->sdl_id = SDL_GetWindowID(sw);
    win->prev = NULL;
    win->next = g_win_head;
    win->linked = true;
    if (g_win_head) g_win_head->prev = win;
    g_win_head = win;
    if (has_gl) SDL_ShowWindow(sw);
    return win;
}

void inq_window_destroy(struct inq_window *win)
{
    if (!win) return;
    unlink_window(win);
    if (win->sdl_win) {
        SDL_DestroyWindow(win->sdl_win);
        win->sdl_win = NULL;
    }
    win->sdl_id = 0u;
    if (win->busy > 0u) {
        win->destroy_pending = true;
        return;
    }
    free(win);
}

uint32_t inq_window_id(const struct inq_window *win)
{
    return (win && !win->destroy_pending && win->sdl_win) ? (uint32_t)win->sdl_id : 0u;
}

uint32_t inq_window_refresh_hz(const struct inq_window *win)
{
    SDL_DisplayMode mode;
    if (!win || win->destroy_pending || !win->sdl_win ||
        SDL_GetWindowDisplayMode(win->sdl_win, &mode) != 0 || mode.refresh_rate <= 0)
        return 60u;
    if (mode.refresh_rate < 30) return 30u;
    if (mode.refresh_rate > 120) return 120u;
    return (uint32_t)mode.refresh_rate;
}

bool inq_window_set_mode(struct inq_window *win, uint32_t width, uint32_t height, bool fullscreen)
{
    if (!win || win->destroy_pending || !win->sdl_win ||
        width < 640u || width > 7680u || height < 480u || height > 4320u) return false;
    if (SDL_SetWindowFullscreen(win->sdl_win, fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0u) != 0)
        return false;
    if (!fullscreen) {
        int disp = SDL_GetWindowDisplayIndex(win->sdl_win);
        int center = disp < 0 ? (int)SDL_WINDOWPOS_CENTERED
                              : (int)SDL_WINDOWPOS_CENTERED_DISPLAY((unsigned int)disp);
        SDL_SetWindowSize(win->sdl_win, (int)width, (int)height);
        SDL_SetWindowPosition(win->sdl_win, center, center);
    }
    win->damaged = true;
    return true;
}

bool inq_window_get_size(const struct inq_window *win, uint32_t *out_w, uint32_t *out_h)
{
    if (!win || win->destroy_pending || !win->sdl_win || !out_w || !out_h) return false;
    int w, h;
    SDL_GetWindowSize(win->sdl_win, &w, &h);
    if (w <= 0 || h <= 0) return false;
    *out_w = (uint32_t)w;
    *out_h = (uint32_t)h;
    return true;
}

bool inq_window_has_gl(const struct inq_window *win)
{
    return win && !win->destroy_pending && win->sdl_win && win->has_gl;
}

bool inq_window_get_drawable_size(const struct inq_window *win, uint32_t *out_w, uint32_t *out_h)
{
    int w, h;
    if (!win || win->destroy_pending || !win->sdl_win || !out_w || !out_h) return false;
    if (win->has_gl) SDL_GL_GetDrawableSize(win->sdl_win, &w, &h);
    else SDL_GetWindowSize(win->sdl_win, &w, &h);
    if (w <= 0 || h <= 0) return false;
    *out_w = (uint32_t)w; *out_h = (uint32_t)h;
    return true;
}

bool inq_platform_extract_pointer_event(const void *sdl_event_ptr,
                                        struct inq_pointer_ev *out)
{
    const SDL_Event *ev = sdl_event_ptr;
    if (!out) return false;
    *out = (struct inq_pointer_ev){0};
    if (!ev) return false;
    switch (ev->type) {
    case SDL_MOUSEMOTION:
        out->kind = INQ_PTR_MOUSE_MOVE;
        out->is_synthetic = ev->motion.which == SDL_TOUCH_MOUSEID;
        out->x = ev->motion.x;
        out->y = ev->motion.y;
        break;
    case SDL_MOUSEBUTTONDOWN:
    case SDL_MOUSEBUTTONUP:
        out->kind = ev->type == SDL_MOUSEBUTTONDOWN ? INQ_PTR_MOUSE_DOWN : INQ_PTR_MOUSE_UP;
        out->is_synthetic = ev->button.which == SDL_TOUCH_MOUSEID;
        out->button = ev->button.button;
        out->shift = (SDL_GetModState() & KMOD_SHIFT) != 0;
        out->x = ev->button.x;
        out->y = ev->button.y;
        break;
    case SDL_FINGERDOWN:
    case SDL_FINGERMOTION:
    case SDL_FINGERUP:
        out->kind = ev->type == SDL_FINGERDOWN ? INQ_PTR_TOUCH_DOWN :
                    ev->type == SDL_FINGERMOTION ? INQ_PTR_TOUCH_MOVE : INQ_PTR_TOUCH_UP;
        out->is_synthetic = ev->tfinger.touchId == SDL_MOUSE_TOUCHID;
        out->nx = ev->tfinger.x;
        out->ny = ev->tfinger.y;
        out->touch_id = (int64_t)ev->tfinger.touchId;
        out->finger_id = (int64_t)ev->tfinger.fingerId;
        break;
    case SDL_WINDOWEVENT:
        if (ev->window.event == SDL_WINDOWEVENT_FOCUS_LOST ||
            ev->window.event == SDL_WINDOWEVENT_MINIMIZED ||
            ev->window.event == SDL_WINDOWEVENT_HIDDEN)
            out->kind = INQ_PTR_FOCUS_LOST;
        break;
    default:
        break;
    }
    return out->kind != INQ_PTR_NONE;
}

enum inq_display_hotkey inq_platform_display_hotkey(const void *sdl_event_ptr)
{
    const SDL_Event *ev = sdl_event_ptr;
    SDL_Keymod mod;
    SDL_Keycode key;
    if (!ev || ev->type != SDL_KEYDOWN || ev->key.repeat) return INQ_HOTKEY_NONE;
    mod = (SDL_Keymod)(ev->key.keysym.mod & (KMOD_SHIFT | KMOD_CTRL | KMOD_ALT));
    key = ev->key.keysym.sym;
    if (key == SDLK_F11) {
        if (mod == KMOD_NONE) return INQ_HOTKEY_TOGGLE_FULLSCREEN;
        if ((mod & KMOD_SHIFT) && !(mod & (KMOD_CTRL | KMOD_ALT))) return INQ_HOTKEY_CYCLE_STYLE;
        if ((mod & KMOD_CTRL) && !(mod & (KMOD_SHIFT | KMOD_ALT))) return INQ_HOTKEY_TOGGLE_STRETCH;
        if ((mod & KMOD_ALT) && !(mod & (KMOD_SHIFT | KMOD_CTRL))) return INQ_HOTKEY_CYCLE_BORDERS;
    }
    if ((mod & KMOD_ALT) && (key == SDLK_RETURN || key == SDLK_KP_ENTER)) return INQ_HOTKEY_TOGGLE_FULLSCREEN;
    if (key == SDLK_F12 && mod == KMOD_NONE) return INQ_HOTKEY_SCREENSHOT;
    return INQ_HOTKEY_NONE;
}

void *inq_window_native_handle(struct inq_window *win)
{
    return (win && !win->destroy_pending) ? win->sdl_win : NULL;
}

static void handle_sdl_event(const SDL_Event *ev, bool *any_damaged)
{
    if (ev->type == SDL_QUIT) {
        g_app_quit = true;
    }
    if (ev->type != SDL_WINDOWEVENT) return;

    switch (ev->window.event) {
    case SDL_WINDOWEVENT_CLOSE:
        for (struct inq_window *w = g_win_head; w; w = w->next) {
            if (w->sdl_win && w->sdl_id != 0u && w->sdl_id == ev->window.windowID) {
                w->close_requested = true;
                break;
            }
        }
        break;
    case SDL_WINDOWEVENT_EXPOSED:
    case SDL_WINDOWEVENT_RESIZED:
    case SDL_WINDOWEVENT_SIZE_CHANGED:
    case SDL_WINDOWEVENT_DISPLAY_CHANGED:
    case SDL_WINDOWEVENT_RESTORED:
    case SDL_WINDOWEVENT_SHOWN:
        for (struct inq_window *w = g_win_head; w; w = w->next) {
            if (w->sdl_win && w->sdl_id != 0u && w->sdl_id == ev->window.windowID) {
                w->damaged = true;
                *any_damaged = true;
                break;
            }
        }
        break;
    default:
        break;
    }
}

uint64_t inq_platform_event_time_ns(const void *sdl_event_ptr, uint64_t fallback_now_ns)
{
    if (!sdl_event_ptr || !g_sdl_init) return fallback_now_ns;
    const SDL_Event *ev = (const SDL_Event *)sdl_event_ptr;
    Uint32 ev_ts = ev->common.timestamp;
    uint64_t ref_ms = g_sdl_anchor_ms;
    if (fallback_now_ns >= g_sdl_anchor_ns) {
        uint64_t elapsed_ms = (fallback_now_ns - g_sdl_anchor_ns) / UINT64_C(1000000);
        ref_ms = (elapsed_ms <= UINT64_MAX - g_sdl_anchor_ms)
            ? (g_sdl_anchor_ms + elapsed_ms) : UINT64_MAX;
    }
    int32_t delta32 = (int32_t)(ev_ts - (Uint32)ref_ms);
    uint64_t ev_ms;
    if (delta32 >= 0) {
        ev_ms = (ref_ms <= UINT64_MAX - (uint64_t)delta32)
            ? (ref_ms + (uint64_t)delta32) : UINT64_MAX;
    } else {
        uint64_t back = (uint64_t)(-(int64_t)delta32);
        ev_ms = (ref_ms >= back) ? (ref_ms - back) : 0u;
    }
    uint64_t mapped_ns;
    if (ev_ms >= g_sdl_anchor_ms) {
        uint64_t diff_ms = ev_ms - g_sdl_anchor_ms;
        mapped_ns = (diff_ms > (UINT64_MAX - g_sdl_anchor_ns) / UINT64_C(1000000))
            ? UINT64_MAX : (g_sdl_anchor_ns + diff_ms * UINT64_C(1000000));
    } else {
        uint64_t diff_ms = g_sdl_anchor_ms - ev_ms;
        uint64_t diff_ns = (diff_ms <= g_sdl_anchor_ns / UINT64_C(1000000))
            ? (diff_ms * UINT64_C(1000000)) : g_sdl_anchor_ns;
        mapped_ns = g_sdl_anchor_ns - diff_ns;
    }
    return (mapped_ns <= fallback_now_ns) ? mapped_ns : fallback_now_ns;
}

int inq_platform_keydown_fkey(const void *sdl_event_ptr)
{
    if (!sdl_event_ptr || !g_sdl_init) return 0;
    const SDL_Event *ev = (const SDL_Event *)sdl_event_ptr;
    if (ev->type != SDL_KEYDOWN || ev->key.repeat != 0) return 0;
    switch (ev->key.keysym.sym) {
    case SDLK_F1: return 1;
    case SDLK_F2: return 2;
    case SDLK_F3: return 3;
    case SDLK_F4: return 4;
    case SDLK_F5: return 5;
    case SDLK_F6: return 6;
    case SDLK_F7: return 7;
    case SDLK_F8: return 8;
    case SDLK_F9: return 9;
    case SDLK_F10: return 10;
    case SDLK_F11: return 11;
    case SDLK_F12: return 12;
    default: return 0;
    }
}

#if defined(__linux__)
static bool is_linux_no_udev_error(const char *err)
{
    return err != NULL &&
           (strcmp(err, "Could not initialize UDEV") == 0 ||
            strcmp(err, "UDEV not initialized") == 0 ||
            strcmp(err, "Can't create udev") == 0);
}
#endif

static bool window_wait_events_impl(struct inq_window *win, int32_t timeout_ms,
                                    inq_platform_event_fn on_event, void *event_ctx,
                                    struct inq_event_wait_result *out,
                                    bool consume_damage)
{
    struct inq_event_wait_result result = {0};
    if (!g_plat_init || (win && (!win->sdl_win || win->destroy_pending))) return false;
    if (win) win->busy++;
    bool ok = true;
    bool any_damaged = false;
    if (g_sdl_init) {
        uint64_t start_epoch = g_sdl_epoch;
        SDL_Event ev;
        int received = 0;
        bool nonblocking = (timeout_ms == 0) || g_app_quit ||
                           (win && (win->close_requested || win->damaged));
        if (nonblocking) {
            received = SDL_PollEvent(&ev);
        } else if (timeout_ms < 0) {
            received = SDL_WaitEvent(&ev);
            if (!received) ok = false;
        } else {
#if INT_MAX < INT32_MAX
            if (timeout_ms > INT_MAX) timeout_ms = INT_MAX;
#endif
            SDL_ClearError();
            received = SDL_WaitEventTimeout(&ev, (int)timeout_ms);
            if (!received) {
                if (SDL_WasInit(SDL_INIT_EVENTS) == 0u) {
                    ok = false;
                } else {
                    const char *err = SDL_GetError();
                    if (err[0] != '\0') {
#if defined(__linux__)
                        if (is_linux_no_udev_error(err)) {
                            SDL_ClearError();
                        } else
#endif
                        {
                            ok = false;
                        }
                    }
                }
            }
        }
        if (ok && received) {
            do {
                if (ev.type == SDL_MOUSEMOTION) {
                    SDL_Event next;
                    while (SDL_PeepEvents(&next, 1, SDL_PEEKEVENT, SDL_FIRSTEVENT, SDL_LASTEVENT) == 1 &&
                           next.type == SDL_MOUSEMOTION &&
                           next.motion.windowID == ev.motion.windowID &&
                           next.motion.which == ev.motion.which &&
                           next.motion.state == ev.motion.state) {
                        if (!SDL_PollEvent(&next)) break;
                        int64_t rx = (int64_t)ev.motion.xrel + (int64_t)next.motion.xrel;
                        int64_t ry = (int64_t)ev.motion.yrel + (int64_t)next.motion.yrel;
                        if (rx > INT32_MAX) rx = INT32_MAX;
                        else if (rx < INT32_MIN) rx = INT32_MIN;
                        if (ry > INT32_MAX) ry = INT32_MAX;
                        else if (ry < INT32_MIN) ry = INT32_MIN;
                        ev.motion.timestamp = next.motion.timestamp;
                        ev.motion.x = next.motion.x;
                        ev.motion.y = next.motion.y;
                        ev.motion.xrel = (Sint32)rx;
                        ev.motion.yrel = (Sint32)ry;
                    }
                }
                handle_sdl_event(&ev, &any_damaged);
                result.received_event = true;
                if (on_event) on_event(&ev, event_ctx);
                free_event_payload(&ev);
                if (!g_plat_init || !g_sdl_init || g_sdl_epoch != start_epoch ||
                    (win && (!win->sdl_win || win->destroy_pending))) {
                    if (g_sdl_init && g_sdl_epoch == start_epoch) {
#if SDL_VERSION_ATLEAST(2, 0, 18)
                        /* Early break leaves SDL's poll sentinel ahead of events pushed during callback teardown. */
                        SDL_FlushEvent(SDL_POLLSENTINEL);
#endif
                    }
                    break;
                }
            } while (SDL_PollEvent(&ev));
        }
        if (ok) {
            bool session_ended = !g_plat_init || !g_sdl_init || g_sdl_epoch != start_epoch;
            result.quit_requested = g_app_quit || session_ended ||
                (win && (win->close_requested || win->destroy_pending || !win->sdl_win));
            if (win && !session_ended && consume_damage && win->sdl_win && !win->destroy_pending) {
                result.window_damaged = win->damaged;
                win->damaged = false;
            } else if (!win && !session_ended) {
                result.window_damaged = any_damaged;
            }
        }
    } else if (timeout_ms < 0) {
        ok = false;
    } else if (timeout_ms > 0) {
        inq_sleep_ms((uint32_t)timeout_ms);
    }
    if (win) {
        win->busy--;
        if (win->busy == 0u && win->destroy_pending) {
            free(win);
        }
    }
    if (ok && out) *out = result;
    return ok;
}

bool inq_window_wait_events(struct inq_window *win, int32_t timeout_ms,
                            inq_platform_event_fn on_event, void *event_ctx,
                            struct inq_event_wait_result *out)
{
    return window_wait_events_impl(win, timeout_ms, on_event, event_ctx, out, true);
}

bool inq_window_pump_events(struct inq_window *win, bool *quit_requested)
{
    if (quit_requested) *quit_requested = false;
    struct inq_event_wait_result res = {0};
    if (!window_wait_events_impl(win, 0, NULL, NULL, &res, false)) return false;
    if (quit_requested) *quit_requested = res.quit_requested;
    return true;
}

static bool parse_proc_kb_line(const char *line, const char *prefix, uint64_t *out_bytes)
{
    size_t plen = strlen(prefix);
    if (strncmp(line, prefix, plen) != 0) return false;
    const char *p = line + plen;
    while (*p == ' ' || *p == '\t') ++p;
    if (*p < '0' || *p > '9') return false;
    uint64_t kib = 0u;
    while (*p >= '0' && *p <= '9') {
        uint64_t d = (uint64_t)(*p - '0');
        if (kib > (UINT64_MAX / 1024u - d) / 10u) return false;
        kib = kib * 10u + d;
        ++p;
    }
    while (*p == ' ' || *p == '\t') ++p;
    if (*p != '\0' && *p != '\n' && *p != 'k' && *p != 'K')
        return false;
    *out_bytes = kib * UINT64_C(1024);
    return true;
}

bool inq_platform_rss_bytes(uint64_t *out_current_bytes, uint64_t *out_peak_bytes)
{
    if (out_current_bytes) *out_current_bytes = 0u;
    if (out_peak_bytes) *out_peak_bytes = 0u;
    if (!out_current_bytes && !out_peak_bytes) return false;

    FILE *fp = fopen("/proc/self/status", "rb");
    if (!fp) return false;

    bool have_cur = false, have_peak = false;
    uint64_t cur = 0u, peak = 0u;
    char line[256];
    while (fgets(line, sizeof line, fp)) {
        if (!strchr(line, '\n')) {
            int ch;
            while ((ch = fgetc(fp)) != '\n' && ch != EOF) {}
        }
        uint64_t v = 0u;
        if (parse_proc_kb_line(line, "VmRSS:", &v)) {
            cur = v;
            have_cur = true;
        } else if (parse_proc_kb_line(line, "VmHWM:", &v)) {
            peak = v;
            have_peak = true;
        }
    }
    fclose(fp);

    if ((out_current_bytes && !have_cur) || (out_peak_bytes && !have_peak))
        return false;
    if (out_current_bytes) *out_current_bytes = cur;
    if (out_peak_bytes) *out_peak_bytes = peak;
    return true;
}
