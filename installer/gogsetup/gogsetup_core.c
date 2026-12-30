/* SPDX-License-Identifier: GPL-3.0-or-later */

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef COBJMACROS
#define COBJMACROS
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#include <windows.h>
#include <objbase.h>
#include <shlobj.h>
#include <io.h>
#include <fcntl.h>
#else
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#if defined(__linux__) && !defined(_XOPEN_SOURCE)
#define _XOPEN_SOURCE 700
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#include <dirent.h>
#include <fcntl.h>
#include <pwd.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#endif

#include "gogsetup_core.h"

#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <wchar.h>
#endif

#define CONFIG_NAME ".gogsetup-launcher.ini"

static bool copy_bytes(char *out, size_t cap, const char *s, size_t len)
{
    if (len >= cap)
        return false;
    memmove(out, s, len);
    out[len] = '\0';
    return true;
}

static bool copy_string(char *out, size_t cap, const char *s)
{
    return copy_bytes(out, cap, s, strlen(s));
}

static int ascii_lower(unsigned char c)
{
    return c >= 'A' && c <= 'Z' ? c + 'a' - 'A' : c;
}

int gog_strncasecmp(const char *a, const char *b, size_t n)
{
    for (; n; --n, ++a, ++b) {
        int diff = ascii_lower((unsigned char)*a) - ascii_lower((unsigned char)*b);
        if (diff || !*a)
            return diff;
    }
    return 0;
}

int gog_strcasecmp(const char *a, const char *b)
{
    return gog_strncasecmp(a, b, SIZE_MAX);
}

char *gog_strcasestr(const char *haystack, const char *needle)
{
    size_t n = strlen(needle);
    do {
        if (!gog_strncasecmp(haystack, needle, n))
            return (char *)haystack;
    } while (*haystack++);
    return NULL;
}

#ifdef _WIN32
#define PATH_SEP '\\'
#else
#define PATH_SEP '/'
#endif

static bool is_sep(char c)
{
#ifdef _WIN32
    return c == '/' || c == '\\';
#else
    return c == '/';
#endif
}

static size_t root_length(const char *path)
{
#ifdef _WIN32
    if (ascii_lower((unsigned char)path[0]) >= 'a' &&
        ascii_lower((unsigned char)path[0]) <= 'z' && path[1] == ':')
        return is_sep(path[2]) ? 3 : 2;
    if (is_sep(path[0]) && is_sep(path[1])) {
        size_t i = 2;
        while (path[i] && !is_sep(path[i]))
            ++i;
        if (is_sep(path[i]))
            ++i;
        while (path[i] && !is_sep(path[i]))
            ++i;
        return i;
    }
#endif
    return is_sep(path[0]) ? 1 : 0;
}

static bool absolute_path(const char *path)
{
#ifdef _WIN32
    size_t n = root_length(path);
    return n >= 3;
#else
    return path[0] == '/';
#endif
}

static size_t trimmed_length(const char *path)
{
    size_t len = strlen(path), root = root_length(path);
    while (len > root && is_sep(path[len - 1]))
        --len;
    return len;
}

bool gog_path_join(char *out, size_t cap, const char *base, const char *child)
{
    char path[GOG_MAX_PATH];
    size_t len = trimmed_length(base);
    if (!len)
        return copy_string(out, cap, child);
    if (!copy_bytes(path, sizeof(path), base, len))
        return false;
    while (is_sep(*child))
        ++child;
    if (*child) {
        if (!is_sep(path[len - 1])) {
            if (len + 1 >= sizeof(path))
                return false;
            path[len++] = PATH_SEP;
        }
        if (!copy_string(path + len, sizeof(path) - len, child))
            return false;
    }
    return copy_string(out, cap, path);
}

bool gog_parent_dir(char *out, size_t cap, const char *path)
{
    size_t len = trimmed_length(path), root = root_length(path);
    while (len > root && !is_sep(path[len - 1]))
        --len;
    while (len > root && is_sep(path[len - 1]))
        --len;
    return len ? copy_bytes(out, cap, path, len) : copy_string(out, cap, ".");
}

const char *gog_basename(const char *path)
{
    const char *base = path + root_length(path);
    for (const char *p = base; *p; ++p)
        if (is_sep(*p))
            base = p + 1;
    return base;
}

#ifdef _WIN32
#define WIDE_PATH_CAP (GOG_MAX_PATH + 8)

static bool utf16(const char *s, wchar_t *out, size_t cap)
{
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1,
                               out, (int)cap) != 0;
}

static bool utf8(const wchar_t *s, char *out, size_t cap)
{
    return cap <= INT_MAX &&
           WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, s, -1,
                               out, (int)cap, NULL, NULL) != 0;
}

static bool wide_path(const char *path, wchar_t out[WIDE_PATH_CAP])
{
    wchar_t input[GOG_MAX_PATH], full[GOG_MAX_PATH];
    if (!*path || !utf16(path, input, GOG_MAX_PATH))
        return false;
    for (wchar_t *p = input; *p; ++p)
        if (*p == L'/')
            *p = L'\\';
    if (!wcsncmp(input, L"\\\\?\\", 4) || !wcsncmp(input, L"\\\\.\\", 4))
        return false;
    DWORD n = GetFullPathNameW(input, GOG_MAX_PATH, full, NULL);
    if (!n || n >= GOG_MAX_PATH)
        return false;
    if (!wcsncmp(full, L"\\\\", 2)) {
        wcscpy(out, L"\\\\?\\UNC\\");
        wcscpy(out + 8, full + 2);
    } else {
        wcscpy(out, L"\\\\?\\");
        wcscpy(out + 4, full);
    }
    return true;
}

static bool plain_final_path(wchar_t *path, char *out, size_t cap)
{
    if (!wcsncmp(path, L"\\\\?\\UNC\\", 8)) {
        path[6] = L'\\';
        path[7] = L'\\';
        return utf8(path + 6, out, cap);
    }
    const wchar_t *plain = !wcsncmp(path, L"\\\\?\\", 4) ? path + 4 : path;
    return utf8(plain, out, cap);
}

static DWORD file_attributes(const char *path)
{
    wchar_t w[WIDE_PATH_CAP];
    return wide_path(path, w) ? GetFileAttributesW(w) : INVALID_FILE_ATTRIBUTES;
}

static bool canonical_path(const char *path, char *out, size_t cap)
{
    wchar_t w[WIDE_PATH_CAP], final[WIDE_PATH_CAP];
    if (!wide_path(path, w))
        return false;
    HANDLE h = CreateFileW(w, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                          NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    DWORD n = GetFinalPathNameByHandleW(h, final, WIDE_PATH_CAP, FILE_NAME_NORMALIZED);
    CloseHandle(h);
    return n && n < WIDE_PATH_CAP && plain_final_path(final, out, cap);
}

static bool get_env(const char *key, char *out, size_t cap)
{
    wchar_t name[64], value[GOG_MAX_PATH];
    if (!utf16(key, name, sizeof(name) / sizeof(*name)))
        return false;
    DWORD n = GetEnvironmentVariableW(name, value, GOG_MAX_PATH);
    return n && n < GOG_MAX_PATH && utf8(value, out, cap);
}
#else
static bool canonical_path(const char *path, char *out, size_t cap)
{
    char *resolved = realpath(path, NULL);
    if (!resolved)
        return false;
    bool ok = copy_string(out, cap, resolved);
    free(resolved);
    return ok;
}

static bool get_env(const char *key, char *out, size_t cap)
{
    const char *s = getenv(key);
    return s && *s && copy_string(out, cap, s);
}
#endif

bool gog_is_dir(const char *path)
{
#ifdef _WIN32
    DWORD attrs = file_attributes(path);
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
#else
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
#endif
}

bool gog_is_file(const char *path)
{
#ifdef _WIN32
    DWORD attrs = file_attributes(path);
    return attrs != INVALID_FILE_ATTRIBUTES &&
           !(attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_DEVICE));
#else
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
#endif
}

bool gog_chmod_exec(const char *path)
{
#ifdef _WIN32
    return gog_is_file(path);
#else
    return chmod(path, 0755) == 0;
#endif
}

bool gog_is_symlink(const char *path)
{
    char clean[GOG_MAX_PATH];
    if (!copy_bytes(clean, sizeof(clean), path, trimmed_length(path)))
        return false;
#ifdef _WIN32
    DWORD attrs = file_attributes(clean);
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
#else
    struct stat st;
    return lstat(clean, &st) == 0 && S_ISLNK(st.st_mode);
#endif
}

bool gog_canonical_dir(const char *path, char *out, size_t cap)
{
    return gog_is_dir(path) && canonical_path(path, out, cap);
}

static bool make_dir(const char *path)
{
#ifdef _WIN32
    wchar_t w[WIDE_PATH_CAP];
    return wide_path(path, w) && CreateDirectoryW(w, NULL);
#else
    return mkdir(path, 0777) == 0;
#endif
}

bool gog_mkdir_p(const char *path)
{
    char buf[GOG_MAX_PATH];
    size_t n = trimmed_length(path);
    if (!n || !copy_bytes(buf, sizeof(buf), path, n))
        return false;
    size_t root = root_length(buf);
    for (char *p = buf + root; *p; ++p) {
        if (!is_sep(*p) || p == buf || is_sep(p[-1]))
            continue;
#ifdef _WIN32
        if (p == buf + 2 && buf[1] == ':')
            continue;
#endif
        char sep = *p;
        *p = '\0';
        if (!gog_is_dir(buf) && !make_dir(buf) && !gog_is_dir(buf))
            return false;
        *p = sep;
    }
    return gog_is_dir(buf) || (n > root && (make_dir(buf) || gog_is_dir(buf)));
}

static bool unlink_file(const char *path)
{
#ifdef _WIN32
    wchar_t w[WIDE_PATH_CAP];
    return wide_path(path, w) && DeleteFileW(w);
#else
    return unlink(path) == 0;
#endif
}

#ifdef _WIN32
static bool unlink_dir(const char *path)
{
    wchar_t w[WIDE_PATH_CAP];
    return wide_path(path, w) && RemoveDirectoryW(w);
}
#endif

static bool move_path(const char *src, const char *dst, bool replace)
{
#ifdef _WIN32
    wchar_t a[WIDE_PATH_CAP], b[WIDE_PATH_CAP];
    return wide_path(src, a) && wide_path(dst, b) &&
           MoveFileExW(a, b, replace ? MOVEFILE_REPLACE_EXISTING : 0);
#else
    if (!replace) {
        struct stat st;
        if (lstat(dst, &st) == 0 || errno != ENOENT)
            return false;
    }
    return rename(src, dst) == 0;
#endif
}

static FILE *open_read(const char *path)
{
#ifdef _WIN32
    wchar_t w[WIDE_PATH_CAP];
    return wide_path(path, w) ? _wfopen(w, L"rb") : NULL;
#else
    return fopen(path, "rb");
#endif
}

static FILE *open_temporary(const char *path, char tmp[GOG_MAX_PATH])
{
    char parent[GOG_MAX_PATH];
    if (!gog_parent_dir(parent, sizeof(parent), path))
        return NULL;
#ifdef _WIN32
    static LONG sequence;
    for (unsigned attempt = 0; attempt < 128; ++attempt) {
        char name[64];
        wchar_t w[WIDE_PATH_CAP];
        int n = snprintf(name, sizeof(name), ".gogsetup-%lu-%lu.tmp",
                         (unsigned long)GetCurrentProcessId(),
                         (unsigned long)InterlockedIncrement(&sequence));
        if (n < 0 || (size_t)n >= sizeof(name) ||
            !gog_path_join(tmp, GOG_MAX_PATH, parent, name) || !wide_path(tmp, w))
            return NULL;
        HANDLE h = CreateFileW(w, GENERIC_WRITE, 0, NULL, CREATE_NEW,
                               FILE_ATTRIBUTE_NORMAL, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            int fd = _open_osfhandle((intptr_t)h, _O_BINARY | _O_WRONLY);
            if (fd < 0) {
                CloseHandle(h);
                DeleteFileW(w);
                return NULL;
            }
            FILE *f = _fdopen(fd, "wb");
            if (!f) {
                _close(fd);
                DeleteFileW(w);
            }
            return f;
        }
        if (GetLastError() != ERROR_FILE_EXISTS)
            return NULL;
    }
    return NULL;
#else
    if (!gog_path_join(tmp, GOG_MAX_PATH, parent, ".gogsetup-XXXXXX"))
        return NULL;
    int fd = mkstemp(tmp);
    if (fd < 0)
        return NULL;
    FILE *f = fdopen(fd, "wb");
    if (!f) {
        close(fd);
        unlink(tmp);
    }
    return f;
#endif
}

bool gog_dir_writable(const char *path)
{
    char target[GOG_MAX_PATH], tmp[GOG_MAX_PATH];
    if (!gog_is_dir(path) || !gog_path_join(target, sizeof(target), path, ".probe"))
        return false;
    FILE *f = open_temporary(target, tmp);
    if (!f)
        return false;
    bool ok = fclose(f) == 0;
    return unlink_file(tmp) && ok;
}

static bool finish_write(FILE *f, const char *tmp, const char *path, bool ok)
{
    if (fclose(f) != 0)
        ok = false;
    if (ok && move_path(tmp, path, true))
        return true;
    unlink_file(tmp);
    return false;
}

bool gog_write_file_atomic(const char *path, const void *data, size_t len)
{
    char tmp[GOG_MAX_PATH];
    FILE *f = open_temporary(path, tmp);
    return f && finish_write(f, tmp, path, !len || fwrite(data, 1, len, f) == len);
}

bool gog_copy_file_atomic(const char *src, const char *dst)
{
    char tmp[GOG_MAX_PATH];
    unsigned char buf[32768];
    if (!gog_is_file(src))
        return false;
    FILE *in = open_read(src);
    if (!in)
        return false;
    FILE *out = open_temporary(dst, tmp);
    if (!out) {
        fclose(in);
        return false;
    }
    bool ok = true;
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), in)) != 0) {
        if (fwrite(buf, 1, n, out) != n) {
            ok = false;
            break;
        }
    }
    if (ferror(in))
        ok = false;
#ifndef _WIN32
    struct stat st;
    if (fstat(fileno(in), &st) != 0 || fchmod(fileno(out), st.st_mode & 0777) != 0)
        ok = false;
#endif
    if (fclose(in) != 0)
        ok = false;
    return finish_write(out, tmp, dst, ok);
}

typedef struct {
#ifdef _WIN32
    HANDLE handle;
    WIN32_FIND_DATAW entry;
    bool pending;
#else
    DIR *handle;
#endif
    bool failed;
} DirIter;

static bool dir_open(DirIter *it, const char *path)
{
    it->failed = false;
#ifdef _WIN32
    wchar_t w[WIDE_PATH_CAP];
    char glob[GOG_MAX_PATH];
    if (!gog_path_join(glob, sizeof(glob), path, "*") || !wide_path(glob, w))
        return false;
    it->handle = FindFirstFileW(w, &it->entry);
    it->pending = it->handle != INVALID_HANDLE_VALUE;
    return it->pending || GetLastError() == ERROR_FILE_NOT_FOUND;
#else
    it->handle = opendir(path);
    return it->handle != NULL;
#endif
}

static bool dir_next(DirIter *it, char name[GOG_MAX_PATH])
{
    for (;;) {
#ifdef _WIN32
        if (it->handle == INVALID_HANDLE_VALUE)
            return false;
        if (!it->pending && !FindNextFileW(it->handle, &it->entry)) {
            it->failed = GetLastError() != ERROR_NO_MORE_FILES;
            return false;
        }
        it->pending = false;
        if (!utf8(it->entry.cFileName, name, GOG_MAX_PATH)) {
            it->failed = true;
            return false;
        }
#else
        errno = 0;
        struct dirent *entry = readdir(it->handle);
        if (!entry) {
            it->failed = errno != 0;
            return false;
        }
        if (!copy_string(name, GOG_MAX_PATH, entry->d_name)) {
            it->failed = true;
            return false;
        }
#endif
        if (strcmp(name, ".") && strcmp(name, ".."))
            return true;
    }
}

static bool dir_close(DirIter *it)
{
#ifdef _WIN32
    return (it->handle == INVALID_HANDLE_VALUE || FindClose(it->handle)) && !it->failed;
#else
    return closedir(it->handle) == 0 && !it->failed;
#endif
}

static bool leaf_name(const char *name)
{
    if (!*name || !strcmp(name, ".") || !strcmp(name, ".."))
        return false;
    for (; *name; ++name) {
        if (is_sep(*name))
            return false;
#ifdef _WIN32
        if (*name == ':')
            return false;
#endif
    }
    return true;
}

static bool paths_equal(const char *a, const char *b)
{
#ifdef _WIN32
    wchar_t wa[GOG_MAX_PATH], wb[GOG_MAX_PATH];
    return utf16(a, wa, GOG_MAX_PATH) && utf16(b, wb, GOG_MAX_PATH) &&
           CompareStringOrdinal(wa, -1, wb, -1, TRUE) == CSTR_EQUAL;
#else
    return !strcmp(a, b);
#endif
}

static bool path_within(const char *root, const char *path)
{
    size_t n = strlen(root);
    char head[GOG_MAX_PATH];
    return n && strlen(path) >= n &&
           (is_sep(root[n - 1]) || !path[n] || is_sep(path[n])) &&
           copy_bytes(head, sizeof(head), path, n) && paths_equal(root, head);
}

/* Resolve the existing ancestor before creating anything below it. */
static bool prospective_dir(const char *path, char out[GOG_MAX_PATH])
{
    if (gog_is_symlink(path))
        return false;
    if (gog_canonical_dir(path, out, GOG_MAX_PATH))
        return true;
    char parent[GOG_MAX_PATH], base[GOG_MAX_PATH];
    return leaf_name(gog_basename(path)) &&
           copy_string(base, sizeof(base), gog_basename(path)) &&
           gog_parent_dir(parent, sizeof(parent), path) && strcmp(parent, path) &&
           prospective_dir(parent, out) &&
           gog_path_join(out, GOG_MAX_PATH, out, base);
}

static bool copy_tree_entries(const char *src, const char *dst, const char *root,
                              GogProgressFn prog, void *ud)
{
    char actual[GOG_MAX_PATH];
    if (gog_is_symlink(src) || gog_is_symlink(dst) ||
        !gog_canonical_dir(dst, actual, sizeof(actual)) ||
        !paths_equal(actual, dst) || !path_within(root, actual))
        return false;

    DirIter it;
    if (!dir_open(&it, src))
        return false;
    char name[GOG_MAX_PATH], from[GOG_MAX_PATH], to[GOG_MAX_PATH];
    bool ok = true;
    while (dir_next(&it, name)) {
        if (!leaf_name(name) ||
            !gog_path_join(from, sizeof(from), src, name) ||
            !gog_path_join(to, sizeof(to), dst, name)) {
            ok = false;
            break;
        }
        if (gog_is_symlink(from))
            continue;
        if (prog)
            prog(-1, from, ud);
        if (gog_is_symlink(from))
            continue;
        if (gog_is_symlink(dst) || !gog_canonical_dir(dst, actual, sizeof(actual)) ||
            !paths_equal(actual, dst) || gog_is_symlink(to)) {
            ok = false;
            break;
        }
        if (gog_is_dir(from)) {
            ok = (make_dir(to) || gog_is_dir(to)) &&
                 copy_tree_entries(from, to, root, prog, ud);
        } else if (gog_is_file(from)) {
            ok = gog_copy_file_atomic(from, to);
        }
        if (!ok)
            break;
    }
    return dir_close(&it) && ok;
}

bool gog_copy_tree(const char *src, const char *dst, GogProgressFn prog, void *ud)
{
    char from[GOG_MAX_PATH], to[GOG_MAX_PATH], clean[GOG_MAX_PATH], actual[GOG_MAX_PATH];
    if (gog_is_symlink(src))
        return true;
    if (!gog_canonical_dir(src, from, sizeof(from)) ||
        !copy_bytes(clean, sizeof(clean), dst, trimmed_length(dst)) || !*clean ||
        !prospective_dir(clean, to) || path_within(from, to) || path_within(to, from))
        return false;
    if (prog)
        prog(0, "Copying game files", ud);
    if (!prospective_dir(clean, actual) || !paths_equal(actual, to) ||
        !gog_mkdir_p(to) || !copy_tree_entries(from, to, to, prog, ud))
        return false;
    if (prog)
        prog(100, "Game files copied", ud);
    return true;
}

#ifdef _WIN32
static bool remove_tree_entry(const char *path)
{
    DWORD attrs = file_attributes(path);
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        DWORD code = GetLastError();
        return code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND;
    }
    if (!(attrs & FILE_ATTRIBUTE_DIRECTORY))
        return unlink_file(path);
    if (attrs & FILE_ATTRIBUTE_REPARSE_POINT)
        return unlink_dir(path);
    DirIter it;
    if (!dir_open(&it, path))
        return false;
    char name[GOG_MAX_PATH], child[GOG_MAX_PATH];
    bool ok = true;
    while (dir_next(&it, name)) {
        if (!leaf_name(name) || !gog_path_join(child, sizeof(child), path, name) ||
            !remove_tree_entry(child)) {
            ok = false;
            break;
        }
    }
    return dir_close(&it) && ok && unlink_dir(path);
}
#else
static bool remove_tree_at(int parent, const char *name)
{
    struct stat st;
    if (fstatat(parent, name, &st, AT_SYMLINK_NOFOLLOW) != 0)
        return errno == ENOENT;
    if (!S_ISDIR(st.st_mode))
        return unlinkat(parent, name, 0) == 0 || errno == ENOENT;
    int fd = openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return false;
    DIR *dir = fdopendir(fd);
    if (!dir) {
        close(fd);
        return false;
    }
    bool ok = true;
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) {
            ok = errno == 0;
            break;
        }
        if (leaf_name(entry->d_name) && !remove_tree_at(fd, entry->d_name)) {
            ok = false;
            break;
        }
    }
    return closedir(dir) == 0 && ok && unlinkat(parent, name, AT_REMOVEDIR) == 0;
}
#endif

bool gog_remove_tree(const char *path)
{
    char clean[GOG_MAX_PATH];
    if (!copy_bytes(clean, sizeof(clean), path, trimmed_length(path)) ||
        !leaf_name(gog_basename(clean)))
        return false;
#ifdef _WIN32
    return remove_tree_entry(clean);
#else
    char parent[GOG_MAX_PATH];
    if (!gog_parent_dir(parent, sizeof(parent), clean))
        return false;
    int fd = open(parent, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
        return errno == ENOENT;
    bool ok = remove_tree_at(fd, gog_basename(clean));
    close(fd);
    return ok;
#endif
}

bool gog_home_dir(char *out, size_t cap)
{
    char home[GOG_MAX_PATH];
#ifdef _WIN32
    wchar_t profile[MAX_PATH];
    if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_PROFILE, NULL, SHGFP_TYPE_CURRENT, profile)) &&
        utf8(profile, home, sizeof(home)))
        return copy_string(out, cap, home);
    return get_env("USERPROFILE", out, cap);
#else
    if (get_env("HOME", home, sizeof(home)) && absolute_path(home))
        return copy_string(out, cap, home);
    struct passwd entry, *result;
    char buf[16384];
    return getpwuid_r(getuid(), &entry, buf, sizeof(buf), &result) == 0 &&
           result && result->pw_dir && *result->pw_dir &&
           copy_string(out, cap, result->pw_dir);
#endif
}

bool gog_exe_dir(char *out, size_t cap)
{
    char exe[GOG_MAX_PATH];
#ifdef _WIN32
    wchar_t w[WIDE_PATH_CAP];
    DWORD n = GetModuleFileNameW(NULL, w, WIDE_PATH_CAP);
    if (!n || n >= WIDE_PATH_CAP || !plain_final_path(w, exe, sizeof(exe)))
        return false;
#elif defined(__APPLE__)
    char path[GOG_MAX_PATH];
    uint32_t size = sizeof(path);
    if (_NSGetExecutablePath(path, &size) != 0 || !canonical_path(path, exe, sizeof(exe)))
        return false;
#else
    if (!canonical_path("/proc/self/exe", exe, sizeof(exe)) &&
        !canonical_path("/proc/curproc/file", exe, sizeof(exe)) &&
        !canonical_path("/proc/curproc/exe", exe, sizeof(exe)))
        return false;
#endif
    return gog_parent_dir(out, cap, exe);
}

bool gog_default_prefix(const GogPortSpec *spec, char *out, size_t cap)
{
#ifdef _WIN32
    const char *path = spec->default_win_dir;
#else
    const char *path = spec->default_unix_dir;
#endif
    if (!path || !*path)
        path = spec->port_id;
    if (!path || !*path)
        return false;
    if (absolute_path(path))
        return copy_string(out, cap, path);
    if (path[0] == '~' && is_sep(path[1]))
        path += 2;
    char home[GOG_MAX_PATH];
#ifdef _WIN32
    const wchar_t *local = _wgetenv(L"LOCALAPPDATA");
    if (local && *local && utf8(local, home, sizeof(home)))
        return gog_path_join(out, cap, home, path);
    return gog_home_dir(home, sizeof(home)) && gog_path_join(out, cap, home, path);
#else
    char base[GOG_MAX_PATH];
#ifdef __APPLE__
    return gog_home_dir(home, sizeof(home)) &&
           gog_path_join(base, sizeof(base), home, "Library/Application Support") &&
           gog_path_join(out, cap, base, path);
#else
    const char *xdg = getenv("XDG_DATA_HOME");
    if (xdg && *xdg && absolute_path(xdg))
        return gog_path_join(out, cap, xdg, path);
    return gog_home_dir(home, sizeof(home)) &&
           gog_path_join(base, sizeof(base), home, ".local/share") &&
           gog_path_join(out, cap, base, path);
#endif
#endif
}

static bool relative_sep(char c)
{
    return c == '/' || c == '\\';
}

static bool ci_child(const char *dir, const char *part, char out[GOG_MAX_PATH])
{
    DirIter it;
    if (!dir_open(&it, dir))
        return false;
    char name[GOG_MAX_PATH], match[GOG_MAX_PATH] = "";
    while (dir_next(&it, name)) {
        if (!strcmp(name, part)) {
            copy_string(match, sizeof(match), name);
            break;
        }
#ifdef _WIN32
        bool equal = paths_equal(name, part);
#else
        bool equal = !gog_strcasecmp(name, part);
#endif
        if (equal && (!*match || strcmp(name, match) < 0))
            copy_string(match, sizeof(match), name);
    }
    return dir_close(&it) && *match && gog_path_join(out, GOG_MAX_PATH, dir, match);
}

bool gog_ci_find(const char *dir, const char *relative, char *out, size_t cap)
{
    char path[GOG_MAX_PATH];
    if (!*relative || relative_sep(*relative) ||
        !copy_string(path, sizeof(path), dir) || !gog_is_dir(path))
        return false;
    while (*relative) {
        const char *end = relative;
        while (*end && !relative_sep(*end))
            ++end;
        char part[GOG_MAX_PATH];
        if (!copy_bytes(part, sizeof(part), relative, (size_t)(end - relative)) ||
            !leaf_name(part) || !ci_child(path, part, path))
            return false;
        while (relative_sep(*end))
            ++end;
        if (*end && !gog_is_dir(path))
            return false;
        relative = end;
    }
    return copy_string(out, cap, path);
}

char *gog_read_file_text(const char *path, size_t max_bytes, size_t *out_len)
{
    if (out_len)
        *out_len = 0;
    if (!gog_is_file(path))
        return NULL;
    FILE *f = open_read(path);
    if (!f)
        return NULL;
    size_t limit = max_bytes == SIZE_MAX ? SIZE_MAX - 1 : max_bytes;
    size_t size = limit < 4096 ? limit : 4096;
    size_t len = 0;
    char *data = malloc(size + 1);
    bool ok = data != NULL;
    while (ok) {
        len += fread(data + len, 1, size - len, f);
        if (ferror(f)) {
            ok = false;
            break;
        }
        if (len < size)
            break;
        int next = fgetc(f);
        if (next == EOF) {
            ok = !ferror(f);
            break;
        }
        if (len == limit) {
            ok = false;
            break;
        }
        size += size && size <= (limit - size) / 2 ? size : limit - size;
        char *larger = realloc(data, size + 1);
        if (!larger) {
            ok = false;
            break;
        }
        data = larger;
        data[len++] = (char)next;
    }
    if (fclose(f) != 0)
        ok = false;
    if (!ok) {
        free(data);
        return NULL;
    }
    data[len] = '\0';
    if (out_len)
        *out_len = len;
    return data;
}

const char *gog_cfg_get(const GogLauncherConfig *cfg, const char *key)
{
    for (size_t i = 0; i < cfg->opt_count && i < GOG_MAX_OPTS; ++i)
        if (!strcmp(cfg->opts[i].key, key))
            return cfg->opts[i].value;
    return NULL;
}

bool gog_cfg_set(GogLauncherConfig *cfg, const char *key, const char *value)
{
    if (!*key || strlen(key) >= sizeof(cfg->opts[0].key) ||
        strlen(value) >= sizeof(cfg->opts[0].value) || cfg->opt_count > GOG_MAX_OPTS)
        return false;
    size_t i = 0;
    while (i < cfg->opt_count && strcmp(cfg->opts[i].key, key))
        ++i;
    if (i == cfg->opt_count && i == GOG_MAX_OPTS)
        return false;
    copy_string(cfg->opts[i].key, sizeof(cfg->opts[i].key), key);
    copy_string(cfg->opts[i].value, sizeof(cfg->opts[i].value), value);
    if (i == cfg->opt_count)
        ++cfg->opt_count;
    return true;
}

static bool parse_bool(const char *value, bool fallback)
{
    if (!value)
        return fallback;
    if (!strcmp(value, "1") || !gog_strcasecmp(value, "true") ||
        !gog_strcasecmp(value, "yes") || !gog_strcasecmp(value, "on"))
        return true;
    if (!strcmp(value, "0") || !gog_strcasecmp(value, "false") ||
        !gog_strcasecmp(value, "no") || !gog_strcasecmp(value, "off"))
        return false;
    return fallback;
}

bool gog_cfg_get_bool(const GogLauncherConfig *cfg, const char *key, bool fallback)
{
    return parse_bool(gog_cfg_get(cfg, key), fallback);
}

void gog_cfg_defaults(const GogPortSpec *spec, GogLauncherConfig *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->copy_data = false;
    for (size_t i = 0; spec->options && i < spec->option_count && i < GOG_MAX_OPTS; ++i) {
        const GogOptionSpec *opt = &spec->options[i];
        if (opt->key && opt->default_val)
            gog_cfg_set(cfg, opt->key, opt->default_val);
    }
}

bool gog_save_launcher_config(const char *prefix, const GogLauncherConfig *cfg)
{
    char path[GOG_MAX_PATH], tmp[GOG_MAX_PATH];
    if (cfg->opt_count > GOG_MAX_OPTS ||
        strpbrk(cfg->data_dir, "\r\n") || strpbrk(cfg->secondary_dir, "\r\n") ||
        !gog_path_join(path, sizeof(path), prefix, CONFIG_NAME))
        return false;
    for (size_t i = 0; i < cfg->opt_count; ++i) {
        const GogOptValue *opt = &cfg->opts[i];
        if (!*opt->key || strpbrk(opt->key, "=\r\n") || strpbrk(opt->value, "\r\n"))
            return false;
    }
    FILE *f = open_temporary(path, tmp);
    if (!f)
        return false;
    bool ok = fprintf(f, "[launcher]\ndata_dir=%s\nsecondary_dir=%s\ncopy_data=%d\n\n[options]\n",
                      cfg->data_dir, cfg->secondary_dir, cfg->copy_data ? 1 : 0) >= 0;
    for (size_t i = 0; ok && i < cfg->opt_count; ++i)
        ok = fprintf(f, "%s=%s\n", cfg->opts[i].key, cfg->opts[i].value) >= 0;
    return finish_write(f, tmp, path, ok);
}

bool gog_load_launcher_config(const char *prefix, GogLauncherConfig *cfg)
{
    char path[GOG_MAX_PATH];
    if (!gog_path_join(path, sizeof(path), prefix, CONFIG_NAME))
        return false;
    size_t len;
    char *data = gog_read_file_text(path, 64 * 1024, &len);
    if (!data)
        return false;
    GogLauncherConfig parsed = {0};
    parsed.copy_data = false;
    bool ok = memchr(data, '\0', len) == NULL;
    enum { LAUNCHER, OPTIONS, OTHER } section = LAUNCHER;
    char *line = data;
    if (len >= 3 && !memcmp(data, "\xef\xbb\xbf", 3))
        line += 3;
    while (ok && *line) {
        char *end = strchr(line, '\n');
        if (end)
            *end = '\0';
        size_t n = strlen(line);
        if (n && line[n - 1] == '\r')
            line[n - 1] = '\0';
        if (!strcmp(line, "[launcher]"))
            section = LAUNCHER;
        else if (!strcmp(line, "[options]"))
            section = OPTIONS;
        else if (*line == '[' && !strchr(line, '='))
            section = OTHER;
        else if (section != OTHER) {
            char *value = strchr(line, '=');
            if (value) {
                *value++ = '\0';
                if (section == LAUNCHER && !strcmp(line, "data_dir"))
                    ok = copy_string(parsed.data_dir, sizeof(parsed.data_dir), value);
                else if (section == LAUNCHER && !strcmp(line, "secondary_dir"))
                    ok = copy_string(parsed.secondary_dir, sizeof(parsed.secondary_dir), value);
                else if (section == LAUNCHER && !strcmp(line, "copy_data"))
                    parsed.copy_data = parse_bool(value, parsed.copy_data);
                else if (*line && (section == OPTIONS || (*line != '#' && *line != ';')))
                    ok = gog_cfg_set(&parsed, section == LAUNCHER && !strncmp(line, "opt.", 4)
                                     ? line + 4 : line, value);
            }
        }
        if (!end)
            break;
        line = end + 1;
    }
    free(data);
    if (ok)
        *cfg = parsed;
    return ok;
}

static bool launcher_ancestor(const char *dir)
{
    char path[GOG_MAX_PATH], parent[GOG_MAX_PATH], config[GOG_MAX_PATH];
    if (!copy_string(path, sizeof(path), dir))
        return true;
    do {
        if (gog_path_join(config, sizeof(config), path, CONFIG_NAME) && gog_is_file(config))
            return true;
        if (!gog_parent_dir(parent, sizeof(parent), path) || paths_equal(parent, path))
            break;
    } while (copy_string(path, sizeof(path), parent));
    return false;
}

static void detected_add(char paths[][GOG_MAX_PATH], size_t *count, const char *path)
{
    for (size_t i = 0; i < *count; ++i)
        if (paths_equal(paths[i], path))
            return;
    if (*count < GOG_MAX_DETECTED && copy_string(paths[*count], GOG_MAX_PATH, path))
        ++*count;
}

static void detect_data(const char *dir, GogResolveDirFn resolve,
                        char paths[][GOG_MAX_PATH], size_t *count)
{
    char found[GOG_MAX_PATH] = "", canonical[GOG_MAX_PATH];
    if (*count < GOG_MAX_DETECTED && resolve && resolve(dir, found, sizeof(found)) &&
        gog_canonical_dir(found, canonical, sizeof(canonical)) &&
        !launcher_ancestor(found) && !launcher_ancestor(canonical))
        detected_add(paths, count, canonical);
}

static bool installer_name(const char *name, const char *const *prefixes)
{
    size_t n = strlen(name);
    if (!prefixes || n <= 10 || gog_strncasecmp(name, "setup_", 6) ||
        gog_strcasecmp(name + n - 4, ".exe"))
        return false;
    for (; *prefixes; ++prefixes) {
        const char *prefix = *prefixes;
        if (!gog_strncasecmp(prefix, "setup_", 6))
            prefix += 6;
        size_t len = strlen(prefix);
        if (len && len <= n - 10 && !gog_strncasecmp(name + 6, prefix, len))
            return true;
    }
    return false;
}

static bool hinted_folder(const char *name, const char *const *hints)
{
    for (; hints && *hints; ++hints)
        if (**hints && gog_strcasestr(name, *hints))
            return true;
    return false;
}

static void detect_scan(const GogPortSpec *spec, GogDetected *out, const char *path,
                        unsigned depth, bool installers)
{
    char dir[GOG_MAX_PATH], name[GOG_MAX_PATH], child[GOG_MAX_PATH];
    if (!gog_canonical_dir(path, dir, sizeof(dir)) ||
        launcher_ancestor(path) || launcher_ancestor(dir))
        return;
    detect_data(dir, spec->resolve_data_dir, out->paths, &out->count);
    if (spec->has_secondary_source)
        detect_data(dir, spec->resolve_secondary_dir, out->secondary_paths,
                    &out->secondary_count);

    /* Give hinted folders priority when the result arrays fill up. */
    bool scan_exes = installers && spec->gog_exe_prefixes;
    bool prioritize = depth && (spec->folder_hints ||
                                (spec->has_secondary_source && spec->secondary_folder_hints));
    for (unsigned pass = prioritize ? 0u : 1u; pass < 2; ++pass) {
        DirIter it;
        if ((!depth && (!scan_exes || out->gog_exe_count == GOG_MAX_DETECTED)) ||
            !dir_open(&it, dir))
            break;
        while (dir_next(&it, name)) {
            if (!leaf_name(name) || !gog_path_join(child, sizeof(child), dir, name))
                continue;
            bool hinted = prioritize && (hinted_folder(name, spec->folder_hints) ||
                          (spec->has_secondary_source &&
                           hinted_folder(name, spec->secondary_folder_hints)));
            if (depth && (hinted == (pass == 0)) && gog_is_dir(child))
                detect_scan(spec, out, child, depth - 1, installers);
            if (pass == 1 && scan_exes && out->gog_exe_count < GOG_MAX_DETECTED &&
                installer_name(name, spec->gog_exe_prefixes) && gog_is_file(child)) {
                char canonical[GOG_MAX_PATH];
                if (canonical_path(child, canonical, sizeof(canonical)) &&
                    !launcher_ancestor(canonical))
                    detected_add(out->gog_exes, &out->gog_exe_count, canonical);
            }
        }
        dir_close(&it);
    }
}

static const char *vdf_skip(const char *p)
{
    for (;;) {
        p += strspn(p, " \t\r\n");
        if (p[0] != '/' || p[1] != '/')
            return p;
        p += strcspn(p, "\n");
    }
}

static bool vdf_quoted(const char **cursor, char *out, size_t cap)
{
    const char *p = *cursor + 1;
    size_t n = 0;
    while (*p && *p != '"') {
        if (*p == '\\' && (p[1] == '\\' || p[1] == '"'))
            ++p;
        if (n < cap - 1)
            out[n] = *p;
        ++n;
        ++p;
    }
    *cursor = *p ? p + 1 : p;
    if (!*p || n >= cap)
        return false;
    out[n] = '\0';
    return true;
}

static void detect_steam_library(const GogPortSpec *spec, GogDetected *out, const char *root)
{
    char common[GOG_MAX_PATH];
    if (absolute_path(root) && gog_path_join(common, sizeof(common), root, "steamapps/common"))
        detect_scan(spec, out, common, 2, false);
}

static void detect_steam(const GogPortSpec *spec, GogDetected *out, const char *root)
{
    char path[GOG_MAX_PATH], key[GOG_MAX_PATH], value[GOG_MAX_PATH];
    detect_steam_library(spec, out, root);
    if (!absolute_path(root) ||
        !gog_path_join(path, sizeof(path), root, "steamapps/libraryfolders.vdf"))
        return;
    char *data = gog_read_file_text(path, 1024 * 1024, NULL);
    if (!data)
        return;
    const char *p = data;
    if (!strncmp(p, "\xef\xbb\xbf", 3))
        p += 3;
    while (*(p = vdf_skip(p))) {
        if (*p != '"') {
            ++p;
            continue;
        }
        bool is_path = vdf_quoted(&p, key, sizeof(key)) && !gog_strcasecmp(key, "path");
        p = vdf_skip(p);
        if (*p == '"' && vdf_quoted(&p, value, sizeof(value)) && is_path)
            detect_steam_library(spec, out, value);
    }
    free(data);
}

#ifdef _WIN32
static bool registry_dir(HKEY key, const wchar_t *name, char path[GOG_MAX_PATH])
{
    wchar_t value[GOG_MAX_PATH] = {0}, expanded[GOG_MAX_PATH];
    DWORD type, bytes = (DWORD)(sizeof(value) - sizeof(*value));
    if (RegQueryValueExW(key, name, NULL, &type, (BYTE *)value, &bytes) != ERROR_SUCCESS ||
        bytes % sizeof(*value))
        return false;
    if (type == REG_EXPAND_SZ) {
        DWORD n = ExpandEnvironmentStringsW(value, expanded, GOG_MAX_PATH);
        return n && n <= GOG_MAX_PATH && utf8(expanded, path, GOG_MAX_PATH);
    }
    return type == REG_SZ && utf8(value, path, GOG_MAX_PATH);
}

static void detect_gog_key(const GogPortSpec *spec, GogDetected *out, HKEY games,
                           const wchar_t *name)
{
    HKEY game;
    if (RegOpenKeyExW(games, name, 0, KEY_QUERY_VALUE, &game) != ERROR_SUCCESS)
        return;
    char path[GOG_MAX_PATH];
    if (registry_dir(game, L"path", path) && absolute_path(path))
        detect_scan(spec, out, path, 2, false);
    RegCloseKey(game);
}

static void detect_gog_registry(const GogPortSpec *spec, GogDetected *out)
{
    static const wchar_t *const keys[] = {
        L"SOFTWARE\\WOW6432Node\\GOG.com\\Games", L"SOFTWARE\\GOG.com\\Games"
    };
    static const REGSAM views[] = { KEY_WOW64_64KEY, KEY_WOW64_32KEY };
    for (size_t i = 0; i < sizeof(keys) / sizeof(*keys); ++i) {
        for (size_t j = 0; j < sizeof(views) / sizeof(*views); ++j) {
            HKEY games;
            if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, keys[i], 0,
                              KEY_READ | views[j], &games) != ERROR_SUCCESS)
                continue;
            wchar_t name[GOG_MAX_PATH];
            for (const char *const *id = spec->gog_ids; id && *id; ++id)
                if (leaf_name(*id) && utf16(*id, name, GOG_MAX_PATH))
                    detect_gog_key(spec, out, games, name);
            for (DWORD k = 0; ; ++k) {
                DWORD n = GOG_MAX_PATH;
                LONG rc = RegEnumKeyExW(games, k, name, &n, NULL, NULL, NULL, NULL);
                if (rc != ERROR_SUCCESS)
                    break;
                detect_gog_key(spec, out, games, name);
            }
            RegCloseKey(games);
        }
    }
}

static void detect_steam_registry(const GogPortSpec *spec, GogDetected *out, HKEY hive,
                                  const wchar_t *subkey, const wchar_t *name, REGSAM view)
{
    HKEY key;
    if (RegOpenKeyExW(hive, subkey, 0, KEY_QUERY_VALUE | view, &key) != ERROR_SUCCESS)
        return;
    char path[GOG_MAX_PATH];
    if (registry_dir(key, name, path))
        detect_steam(spec, out, path);
    RegCloseKey(key);
}
#endif

void gog_auto_detect(const GogPortSpec *spec, GogDetected *out)
{
    if (!out)
        return;
    memset(out, 0, sizeof(*out));
    if (!spec)
        return;
    char home[GOG_MAX_PATH], path[GOG_MAX_PATH];
#ifdef _WIN32
    detect_gog_registry(spec, out);
    detect_steam_registry(spec, out, HKEY_CURRENT_USER, L"SOFTWARE\\Valve\\Steam", L"SteamPath", 0);
    detect_steam_registry(spec, out, HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Valve\\Steam",
                          L"InstallPath", KEY_WOW64_64KEY);
    detect_steam_registry(spec, out, HKEY_LOCAL_MACHINE, L"SOFTWARE\\Valve\\Steam",
                          L"InstallPath", KEY_WOW64_32KEY);
    detect_scan(spec, out, "C:\\GOG Games", 2, true);
    detect_scan(spec, out, "D:\\GOG Games", 2, true);
    detect_scan(spec, out, "C:\\Games", 2, false);
    detect_scan(spec, out, "D:\\Games", 2, false);
    detect_scan(spec, out, "C:\\Program Files (x86)\\GOG Galaxy\\Games", 2, true);
    detect_steam(spec, out, "C:\\Program Files (x86)\\Steam");
    if (get_env("USERPROFILE", home, sizeof(home)) &&
        gog_path_join(path, sizeof(path), home, "Downloads"))
        detect_scan(spec, out, path, 2, true);
#else
    if (gog_home_dir(home, sizeof(home))) {
        static const char *const roots[] = {
            "Downloads", "Games/GOG", "Games/GOG/installers", "GOG Games"
        };
        for (size_t i = 0; i < sizeof(roots) / sizeof(*roots); ++i)
            if (gog_path_join(path, sizeof(path), home, roots[i]))
                detect_scan(spec, out, path, 2, true);
        if (gog_path_join(path, sizeof(path), home, "Games"))
            detect_scan(spec, out, path, 2, false);
        if (gog_path_join(path, sizeof(path), home, ".local/share/Steam"))
            detect_steam(spec, out, path);
        if (gog_path_join(path, sizeof(path), home, "Library/Application Support/Steam"))
            detect_steam(spec, out, path);
    }
    detect_scan(spec, out, "/Applications", 2, false);
    detect_scan(spec, out, "/opt/GOG Games", 2, true);
#endif
}

#ifdef _WIN32
#define INNOEXTRACT_NAME "innoextract.exe"
#else
#define INNOEXTRACT_NAME "innoextract"
#endif

static bool innoextract_in(const char *dir, char tool[GOG_MAX_PATH])
{
    char path[GOG_MAX_PATH];
    if (!gog_path_join(path, sizeof(path), dir, INNOEXTRACT_NAME) || !gog_is_file(path))
        return false;
#ifndef _WIN32
    if (access(path, X_OK) != 0)
        return false;
#endif
    return canonical_path(path, tool, GOG_MAX_PATH);
}

#ifdef _WIN32
static char *innoextract_search_path(void)
{
    DWORD cap = GetEnvironmentVariableW(L"PATH", NULL, 0);
    if (!cap || cap > 32767)
        return NULL;
    wchar_t *wide = malloc((size_t)cap * sizeof(*wide));
    char *path = malloc((size_t)cap * 4);
    DWORD n = wide ? GetEnvironmentVariableW(L"PATH", wide, cap) : 0;
    bool ok = path && n && n < cap && utf8(wide, path, (size_t)cap * 4);
    free(wide);
    if (ok)
        return path;
    free(path);
    return NULL;
}
#endif

static bool find_innoextract(char tool[GOG_MAX_PATH])
{
    char dir[GOG_MAX_PATH], bin[GOG_MAX_PATH];
    if (gog_exe_dir(dir, sizeof(dir)) &&
        (innoextract_in(dir, tool) ||
         (gog_path_join(bin, sizeof(bin), dir, "bin") && innoextract_in(bin, tool))))
        return true;
#ifdef _WIN32
    const char sep = ';';
    char *search = innoextract_search_path();
#else
    if (innoextract_in("/opt/homebrew/bin", tool) || innoextract_in("/usr/local/bin", tool) ||
        innoextract_in("/usr/bin", tool))
        return true;
    const char sep = ':';
    const char *search = getenv("PATH");
#endif
    bool found = false;
    for (const char *p = search; p; ) {
        const char *end = strchr(p, sep);
        size_t len = end ? (size_t)(end - p) : strlen(p);
        const char *entry = p;
#ifdef _WIN32
        if (len >= 2 && p[0] == '"' && p[len - 1] == '"') {
            ++entry;
            len -= 2;
        }
#endif
        if ((len ? copy_bytes(dir, sizeof(dir), entry, len) :
                   copy_string(dir, sizeof(dir), ".")) && innoextract_in(dir, tool)) {
            found = true;
            break;
        }
        p = end ? end + 1 : NULL;
    }
#ifdef _WIN32
    free(search);
#endif
    return found;
}

#ifdef _WIN32
static wchar_t *quote_wide_arg(wchar_t *out, const wchar_t *arg)
{
    *out++ = L'"';
    for (;;) {
        size_t slashes = 0;
        while (*arg == L'\\') {
            ++slashes;
            ++arg;
        }
        if (!*arg || *arg == L'"')
            slashes *= 2;
        while (slashes) {
            *out++ = L'\\';
            --slashes;
        }
        if (!*arg)
            break;
        if (*arg == L'"')
            *out++ = L'\\';
        *out++ = *arg++;
    }
    *out++ = L'"';
    *out = L'\0';
    return out;
}
#endif

static bool run_innoextract(char *tool, char *installer, char *tmp)
{
#ifdef _WIN32
    wchar_t app[WIDE_PATH_CAP], exe[WIDE_PATH_CAP], dir[WIDE_PATH_CAP];
    wchar_t cmd[6 * WIDE_PATH_CAP + 32];
    if (!wide_path(tool, app) || !wide_path(installer, exe) || !wide_path(tmp, dir))
        return false;
    wchar_t *p = quote_wide_arg(cmd, app);
    static const wchar_t flags[] = L" -s -d ";
    wcscpy(p, flags);
    p = quote_wide_arg(p + sizeof(flags) / sizeof(*flags) - 1, dir);
    *p++ = L' ';
    quote_wide_arg(p, exe);

    STARTUPINFOW startup = {0};
    PROCESS_INFORMATION process;
    startup.cb = sizeof(startup);
    if (!CreateProcessW(app, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL,
                        &startup, &process))
        return false;
    CloseHandle(process.hThread);
    DWORD code;
    bool ok = WaitForSingleObject(process.hProcess, INFINITE) == WAIT_OBJECT_0 &&
              GetExitCodeProcess(process.hProcess, &code) && code == 0;
    CloseHandle(process.hProcess);
    return ok;
#else
    char silent[] = "-s", dest[] = "-d";
    char *const argv[] = {tool, silent, dest, tmp, installer, NULL};
    pid_t pid = fork();
    if (pid < 0)
        return false;
    if (pid == 0) {
        execv(tool, argv);
        _exit(127);
    }
    int status;
    pid_t result;
    do {
        result = waitpid(pid, &status, 0);
    } while (result < 0 && errno == EINTR);
    return result == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0;
#endif
}

static bool resolve_extracted(GogResolveDirFn resolve, const char *root, const char *dir,
                              unsigned depth, char data[GOG_MAX_PATH])
{
    char found[GOG_MAX_PATH] = "", name[GOG_MAX_PATH], child[GOG_MAX_PATH];
    if (resolve(dir, found, sizeof(found)) && gog_canonical_dir(found, data, GOG_MAX_PATH) &&
        path_within(root, data))
        return true;
    DirIter it;
    if (!depth || !dir_open(&it, dir))
        return false;
    bool ok = false;
    while (!ok && dir_next(&it, name))
        if (leaf_name(name) && gog_path_join(child, sizeof(child), dir, name) &&
            !gog_is_symlink(child) && gog_is_dir(child))
            ok = resolve_extracted(resolve, root, child, depth - 1, data);
    dir_close(&it);
    return ok;
}

static const char *install_extracted(const char *prefix, const char *data, const char *dest)
{
    char previous[GOG_MAX_PATH];
    bool replace = gog_is_dir(dest);
    if (replace &&
        (!gog_path_join(previous, sizeof(previous), prefix, ".gogsetup-extract-backup") ||
         !move_path(dest, previous, false)))
        return "Could not back up the existing game data directory.";
    if (!move_path(data, dest, false)) {
        if (replace && !move_path(previous, dest, false))
            return "Could not restore the previous game data. It is in .gogsetup-extract-backup.";
        return "Could not move extracted game data into place.";
    }
    if (replace && !gog_remove_tree(previous))
        return "Game data was installed, but the previous game data backup could not be removed.";
    return NULL;
}

bool gog_extract_gog_exe(const GogPortSpec *spec, const char *exe_path,
                         const char *prefix, bool is_secondary,
                         char *out_data_dir, size_t out_cap, GogProgressFn prog,
                         void *ud, char *err, size_t err_cap)
{
    char tool[GOG_MAX_PATH], installer[GOG_MAX_PATH], dir[GOG_MAX_PATH];
    char tmp[GOG_MAX_PATH], dest[GOG_MAX_PATH], data[GOG_MAX_PATH];
    const char *error = NULL;
    GogResolveDirFn resolve = spec ? (is_secondary ? spec->resolve_secondary_dir :
                                      spec->resolve_data_dir) : NULL;
    const char *target = is_secondary ? "gamedata_secondary" : "gamedata";
    if (err && err_cap)
        *err = '\0';
    if (!resolve || !out_data_dir || !out_cap || !exe_path || !prefix || !*prefix ||
        !gog_is_file(exe_path) || !canonical_path(exe_path, installer, sizeof(installer))) {
        error = "Invalid GOG installer or game data destination.";
    } else if (!find_innoextract(tool)) {
        error = "innoextract not found. Run your GOG installer once, then select the installed game folder.";
    } else if (!gog_mkdir_p(prefix) || !gog_canonical_dir(prefix, dir, sizeof(dir)) ||
               !gog_path_join(dest, sizeof(dest), dir, target) || strlen(dest) >= out_cap ||
               !gog_path_join(tmp, sizeof(tmp), dir, ".gogsetup-extract-tmp") ||
               path_within(tmp, installer) || path_within(tmp, tool) ||
               !gog_remove_tree(tmp) || !make_dir(tmp)) {
        error = "Could not prepare the GOG extraction directory.";
    } else {
        if (prog)
            prog(0, "Extracting GOG installer", ud);
        if (!run_innoextract(tool, installer, tmp))
            error = "innoextract failed to extract the GOG installer.";
        else if (gog_is_symlink(tmp) || !resolve_extracted(resolve, tmp, tmp, 2, data))
            error = "Could not find game data in the extracted GOG installer.";
        else
            error = install_extracted(dir, data, dest);
        if (!gog_remove_tree(tmp) && !error)
            error = "Game data was installed, but the extraction directory could not be removed.";
    }
    if (error) {
        if (err && err_cap)
            snprintf(err, err_cap, "%s", error);
        return false;
    }
    copy_string(out_data_dir, out_cap, dest);
    if (prog)
        prog(100, "Game data installed", ud);
    return true;
}

bool gog_launch_process(const char *exe, const char *const *argv, const char *workdir,
                        bool no_window, char *err, size_t err_cap)
{
    if (!exe || !*exe || !argv || !argv[0]) {
        if (err && err_cap) snprintf(err, err_cap, "Invalid process arguments.");
        return false;
    }
#ifdef _WIN32
    wchar_t app[WIDE_PATH_CAP], dir[WIDE_PATH_CAP];
    wchar_t *cmd = NULL, *p;
    size_t cap = 1;
    STARTUPINFOW si = {0};
    PROCESS_INFORMATION pi = {0};
    bool ok = false;
    if (!wide_path(exe, app) || (workdir && !wide_path(workdir, dir)))
        goto done;
    for (size_t i = 0; argv[i]; ++i) {
        int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, argv[i], -1, NULL, 0);
        if (!n || (size_t)n > (SIZE_MAX - cap - 3) / 2)
            goto done;
        cap += (size_t)n * 2 + 3;
    }
    if (cap > SIZE_MAX / sizeof(*cmd) || !(cmd = malloc(cap * sizeof(*cmd))))
        goto done;
    p = cmd;
    for (size_t i = 0; argv[i]; ++i) {
        int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, argv[i], -1, NULL, 0);
        wchar_t *arg = malloc((size_t)n * sizeof(*arg));
        if (!arg) goto done;
        if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, argv[i], -1, arg, n)) {
            free(arg);
            goto done;
        }
        if (i) *p++ = L' ';
        p = quote_wide_arg(p, arg);
        free(arg);
    }
    si.cb = sizeof(si);
    if (CreateProcessW(app, cmd, NULL, NULL, FALSE, no_window ? CREATE_NO_WINDOW : 0,
                       NULL, workdir ? dir : NULL, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        ok = true;
    }
done:
    free(cmd);
    if (!ok && err && err_cap) snprintf(err, err_cap, "Could not launch process.");
    return ok;
#else
    char abs_exe[GOG_MAX_PATH];
    int pfd[2], code = 0;
    size_t n = 0;
    ssize_t got;
    pid_t pid;
    (void)no_window;
    if (exe[0] != '/') {
        if (canonical_path(exe, abs_exe, sizeof(abs_exe))) exe = abs_exe;
        else if (workdir) {
            if (err && err_cap) snprintf(err, err_cap, "Could not resolve process: %s", strerror(errno));
            return false;
        }
    }
    if (pipe(pfd) != 0) {
        if (err && err_cap) snprintf(err, err_cap, "Could not create process pipe: %s", strerror(errno));
        return false;
    }
    if (fcntl(pfd[0], F_SETFD, FD_CLOEXEC) < 0 || fcntl(pfd[1], F_SETFD, FD_CLOEXEC) < 0) {
        int saved = errno;
        close(pfd[0]); close(pfd[1]);
        if (err && err_cap) snprintf(err, err_cap, "Could not configure process pipe: %s", strerror(saved));
        return false;
    }
    pid = fork();
    if (pid < 0) {
        int saved = errno;
        close(pfd[0]); close(pfd[1]);
        if (err && err_cap) snprintf(err, err_cap, "Could not fork process: %s", strerror(saved));
        return false;
    }
    if (pid == 0) {
        close(pfd[0]);
        if (setsid() >= 0 && (!workdir || chdir(workdir) == 0))
            execv(exe, (char *const *)argv);
        code = errno;
        (void)write(pfd[1], &code, sizeof(code));
        close(pfd[1]);
        _exit(127);
    }
    close(pfd[1]);
    while (n < sizeof(code)) {
        got = read(pfd[0], (char *)&code + n, sizeof(code) - n);
        if (got > 0) n += (size_t)got;
        else if (got < 0 && errno == EINTR) continue;
        else break;
    }
    close(pfd[0]);
    if (n > 0) {
        while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
        if (err && err_cap) {
            if (n == sizeof(code)) snprintf(err, err_cap, "Could not launch process: %s", strerror(code));
            else snprintf(err, err_cap, "Could not read process status.");
        }
        return false;
    }
    if (got < 0) {
        if (err && err_cap) snprintf(err, err_cap, "Could not read process status.");
        return false;
    }
    return true;
#endif
}

/* Shortcut data is bounded; reject names that cannot safely be file components. */
static bool shortcut_component(const char *s, bool id)
{
    const unsigned char *p = (const unsigned char *)s;
    if (!p || !*p || !strcmp(s, ".") || !strcmp(s, "..")) return false;
    for (; *p; ++p) {
        if (*p < 32 || *p == 127 || strchr("/\\<>:\"|?*", *p)) return false;
        if (id && !((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
                    (*p >= '0' && *p <= '9') || *p == '-' || *p == '_' || *p == '.')) return false;
    }
    return p[-1] != '.' && p[-1] != ' ';
}

static bool shortcut_format(char *out, size_t cap, const char *fmt, const char *a, const char *b)
{
    int n = snprintf(out, cap, fmt, a, b);
    return n >= 0 && (size_t)n < cap;
}

#ifndef _WIN32
static bool shortcut_quote(char *out, size_t cap, const char *s)
{
    size_t n = 0;
    if (cap < 3) return false;
    out[n++] = '\'';
    for (; *s; ++s) {
        const char *v = *s == '\'' ? "'\\''" : NULL;
        size_t k = v ? 4 : 1;
        if (n + k + 2 > cap) return false;
        if (v) memcpy(out + n, v, k); else out[n] = *s;
        n += k;
    }
    out[n++] = '\''; out[n] = 0;
    return true;
}

static bool shortcut_script(const char *path, const char *exe, const char *prefix, bool settings)
{
    char a[GOG_MAX_PATH * 4 + 8], b[GOG_MAX_PATH * 4 + 8], text[GOG_MAX_PATH * 8 + 128];
    int n;
    if (!shortcut_quote(a, sizeof(a), exe) || !shortcut_quote(b, sizeof(b), prefix)) return false;
    n = snprintf(text, sizeof(text), "#!/bin/sh\nexec %s %s --prefix %s\n", a,
                 settings ? "--settings" : "--auto-launch", b);
    return n >= 0 && (size_t)n < sizeof(text) && gog_write_file_atomic(path, text, (size_t)n) && chmod(path, 0755) == 0;
}
#endif

#ifdef _WIN32
static bool shortcut_link(const char *file, const char *exe, const char *prefix,
                          const char *icon, bool settings)
{
    wchar_t wf[WIDE_PATH_CAP], we[WIDE_PATH_CAP], wp[WIDE_PATH_CAP], wi[WIDE_PATH_CAP];
    wchar_t args[WIDE_PATH_CAP + 64];
    IShellLinkW *link = NULL;
    IPersistFile *persist = NULL;
    HRESULT hr;
    bool ok = false;
    if (!wide_path(file, wf) || !wide_path(exe, we) || !wide_path(prefix, wp) || !wide_path(icon, wi) ||
        swprintf(args, sizeof(args) / sizeof(args[0]), L"%ls --prefix \"%ls\"",
                 settings ? L"--settings" : L"--auto-launch", wp) < 0) return false;
    hr = CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW, (void **)&link);
    if (FAILED(hr)) return false;
    if (SUCCEEDED(IShellLinkW_SetPath(link, we)) && SUCCEEDED(IShellLinkW_SetArguments(link, args)) &&
        SUCCEEDED(IShellLinkW_SetWorkingDirectory(link, wp)) && SUCCEEDED(IShellLinkW_SetIconLocation(link, wi, 0)) &&
        SUCCEEDED(IShellLinkW_QueryInterface(link, &IID_IPersistFile, (void **)&persist))) {
        ok = SUCCEEDED(IPersistFile_Save(persist, wf, TRUE));
        IPersistFile_Release(persist);
    }
    IShellLinkW_Release(link);
    return ok;
}

static bool shortcut_folder(int csidl, char *out, size_t cap)
{
    wchar_t path[MAX_PATH];
    return cap <= INT_MAX && SUCCEEDED(SHGetFolderPathW(NULL, csidl, NULL, SHGFP_TYPE_CURRENT, path)) &&
           WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path, -1, out, (int)cap, NULL, NULL) != 0;
}

static bool shortcut_batch(const char *file, const char *exe, const char *prefix, bool settings)
{
    char text[GOG_MAX_PATH * 4 + 128];
    size_t n = 0;
    const char *parts[] = { "@echo off\r\nstart \"\" \"", exe, "\" ", settings ? "--settings" : "--auto-launch", " --prefix \"", prefix, "\"\r\n", NULL };
    for (size_t i = 0; parts[i]; ++i) for (const char *p = parts[i]; *p; ++p) {
        if (n + (*p == '%' ? 2u : 1u) >= sizeof(text)) return false;
        text[n++] = *p;
        if (*p == '%') text[n++] = '%';
    }
    return gog_write_file_atomic(file, text, n);
}
#endif

bool gog_write_shortcuts(const GogPortSpec *spec, const char *prefix, char *err, size_t err_cap)
{
    char root[GOG_MAX_PATH], bin[GOG_MAX_PATH], setup[GOG_MAX_PATH], engine[GOG_MAX_PATH];
    char name[GOG_MAX_PATH], path[GOG_MAX_PATH], dir[GOG_MAX_PATH];
    bool ok = false;
    if (!spec || !prefix || !shortcut_component(spec->port_id, true) ||
        !shortcut_component(spec->display_name, false) || !shortcut_component(spec->setup_exe_name, false) ||
        !shortcut_component(spec->engine_exe_name, false) || !gog_canonical_dir(prefix, root, sizeof(root)) ||
        !gog_path_join(bin, sizeof(bin), root, "bin")) goto done;
#ifdef _WIN32
    if (!shortcut_format(name, sizeof(name), "%s%s", spec->setup_exe_name,
                         strlen(spec->setup_exe_name) >= 4 && !gog_strcasecmp(spec->setup_exe_name + strlen(spec->setup_exe_name) - 4, ".exe") ? "" : ".exe")) goto done;
#else
    if (!copy_string(name, sizeof(name), spec->setup_exe_name)) goto done;
#endif
    if (!gog_path_join(setup, sizeof(setup), bin, name)) goto done;
    if (!gog_is_file(setup) && (!gog_path_join(setup, sizeof(setup), root, name) || !gog_is_file(setup))) goto done;
#ifdef _WIN32
    if (!shortcut_format(name, sizeof(name), "%s%s", spec->engine_exe_name,
                         strlen(spec->engine_exe_name) >= 4 && !gog_strcasecmp(spec->engine_exe_name + strlen(spec->engine_exe_name) - 4, ".exe") ? "" : ".exe")) goto done;
#else
    if (!copy_string(name, sizeof(name), spec->engine_exe_name)) goto done;
#endif
    if (!gog_path_join(engine, sizeof(engine), bin, name)) goto done;
    if (!gog_is_file(engine) && !copy_string(engine, sizeof(engine), setup)) goto done;
#ifdef _WIN32
    {
        HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
        bool uninit = SUCCEEDED(hr);
        if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) goto done;
        if (!shortcut_format(name, sizeof(name), "Play %s%s", spec->display_name, ".bat") ||
            !gog_path_join(path, sizeof(path), root, name) || !shortcut_batch(path, setup, root, false) ||
            !shortcut_format(name, sizeof(name), "%s%s", spec->display_name, " Setup.bat") ||
            !gog_path_join(path, sizeof(path), root, name) || !shortcut_batch(path, setup, root, true) ||
            !shortcut_folder(CSIDL_DESKTOPDIRECTORY, dir, sizeof(dir)) ||
            !shortcut_format(name, sizeof(name), "%s%s", spec->display_name, ".lnk") ||
            !gog_path_join(path, sizeof(path), dir, name) || !shortcut_link(path, setup, root, engine, false) ||
            !shortcut_folder(CSIDL_PROGRAMS, dir, sizeof(dir)) ||
            !gog_path_join(path, sizeof(path), dir, spec->display_name) || !gog_mkdir_p(path) ||
            !copy_string(dir, sizeof(dir), path) || !gog_path_join(path, sizeof(path), dir, name) ||
            !shortcut_link(path, setup, root, engine, false) ||
            !shortcut_format(name, sizeof(name), "%s%s", spec->display_name, " Setup & Settings.lnk") ||
            !gog_path_join(path, sizeof(path), dir, name) || !shortcut_link(path, setup, root, engine, true)) {
            if (uninit) CoUninitialize();
            goto done;
        }
        if (uninit) CoUninitialize();
        ok = true;
    }
#else
    if (!shortcut_format(name, sizeof(name), "play-%s%s", spec->port_id, "") ||
        !gog_path_join(path, sizeof(path), root, name) || !shortcut_script(path, setup, root, false) ||
        !shortcut_format(name, sizeof(name), "%s%s", spec->port_id, "-settings") ||
        !gog_path_join(path, sizeof(path), root, name) || !shortcut_script(path, setup, root, true) ||
        !gog_home_dir(dir, sizeof(dir))) goto done;
#if defined(__APPLE__)
    {
        char home[GOG_MAX_PATH], contents[GOG_MAX_PATH], macos[GOG_MAX_PATH];
        if (!copy_string(home, sizeof(home), dir) || !gog_path_join(dir, sizeof(dir), home, "Applications") || !gog_mkdir_p(dir)) goto done;
        for (int i = 0; i < 2; ++i) {
            char xml[GOG_MAX_PATH * 12], escaped[GOG_MAX_PATH * 6];
            size_t j = 0;
            const char *s = spec->display_name;
            for (; *s; ++s) {
                const char *v = *s == '&' ? "&amp;" : *s == '<' ? "&lt;" : *s == '>' ? "&gt;" : *s == '\"' ? "&quot;" : *s == '\'' ? "&apos;" : NULL;
                size_t k = v ? strlen(v) : 1;
                if (j + k >= sizeof(escaped)) goto done;
                if (v) memcpy(escaped + j, v, k); else escaped[j] = *s;
                j += k;
            }
            escaped[j] = 0;
            if (!shortcut_format(name, sizeof(name), "%s%s", spec->display_name, i ? " Settings.app" : ".app") ||
                !gog_path_join(path, sizeof(path), dir, name) || !gog_path_join(contents, sizeof(contents), path, "Contents") ||
                !gog_path_join(macos, sizeof(macos), contents, "MacOS") || !gog_mkdir_p(macos) ||
                !gog_path_join(path, sizeof(path), macos, "launch") || !shortcut_script(path, setup, root, i != 0)) goto done;
            int n = snprintf(xml, sizeof(xml), "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n<plist version=\"1.0\"><dict><key>CFBundleName</key><string>%s%s</string><key>CFBundleIdentifier</key><string>%s%s</string><key>CFBundleExecutable</key><string>launch</string><key>CFBundlePackageType</key><string>APPL</string><key>NSHighResolutionCapable</key><true/></dict></plist>\n", escaped, i ? " Settings" : "", spec->port_id, i ? ".settings" : "");
            if (n < 0 || (size_t)n >= sizeof(xml) || !gog_path_join(path, sizeof(path), contents, "Info.plist") || !gog_write_file_atomic(path, xml, (size_t)n)) goto done;
        }
        ok = true;
    }
#else
    {
        char home[GOG_MAX_PATH], applications[GOG_MAX_PATH], qexe[GOG_MAX_PATH * 4], qroot[GOG_MAX_PATH * 4], text[GOG_MAX_PATH * 10];
        const char *xdg = getenv("XDG_DATA_HOME");
        size_t n = 0;
        if (!copy_string(home, sizeof(home), dir) || !gog_path_join(dir, sizeof(dir), home, ".local/bin") || !gog_mkdir_p(dir) ||
            !gog_path_join(path, sizeof(path), dir, spec->port_id) || !shortcut_script(path, setup, root, false)) goto done;
        if (xdg && *xdg == '/') { if (!copy_string(dir, sizeof(dir), xdg)) goto done; }
        else if (!gog_path_join(dir, sizeof(dir), home, ".local/share")) goto done;
        if (!gog_path_join(applications, sizeof(applications), dir, "applications") || !gog_mkdir_p(applications) ||
            !shortcut_format(name, sizeof(name), "%s%s", spec->port_id, ".desktop") || !gog_path_join(path, sizeof(path), applications, name)) goto done;
        /* Desktop Exec quoting differs from shell quoting; escape its reserved characters and field codes. */
        const char *srcs[] = { setup, root };
        char *dsts[] = { qexe, qroot };
        for (size_t i = 0; i < 2; ++i) {
            size_t j = 0; dsts[i][j++] = '"';
            for (const char *s = srcs[i]; *s; ++s) {
                if (j + 4 >= sizeof(qexe)) goto done;
                if (*s == '\\' || *s == '"' || *s == '`' || *s == '$') {
                    dsts[i][j++] = '\\'; dsts[i][j++] = '\\'; dsts[i][j++] = '\\';
                }
                if (*s == '%') dsts[i][j++] = '%';
                dsts[i][j++] = *s;
            }
            dsts[i][j++] = '"'; dsts[i][j] = 0;
        }
        int count = snprintf(text, sizeof(text), "[Desktop Entry]\nType=Application\nName=%s\nExec=%s --auto-launch --prefix %s\nTerminal=false\nCategories=Game;\nActions=Settings;\n\n[Desktop Action Settings]\nName=Setup & Settings\nExec=%s --settings --prefix %s\n", spec->display_name, qexe, qroot, qexe, qroot);
        if (count < 0 || (n = (size_t)count) >= sizeof(text) || !gog_write_file_atomic(path, text, n)) goto done;
        ok = true;
    }
#endif
#endif
 done:
    if (!ok && err && err_cap) snprintf(err, err_cap, "Could not write shortcuts (invalid input, missing executable, or filesystem error).");
    return ok;
}
