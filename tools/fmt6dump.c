/* SPDX-License-Identifier: GPL-3.0-or-later */

#include "core/core.h"
#include "vfs/vfs.h"
#include "fmt/fmt_img.h"
#include "fmt/fmt_mps.h"
#include "fmt/fmt_textxml.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned char ascii_lower(unsigned char c)
{
    if (c >= 0x41 && c <= 0x5a)
        return (unsigned char)(c + 0x20);
    return c;
}

static bool ends_with_ci(const char *s, const char *suffix)
{
    size_t len = strlen(s);
    size_t suffix_len = strlen(suffix);

    if (len < suffix_len)
        return false;
    s += len - suffix_len;
    while (*suffix != '\0') {
        if (ascii_lower((unsigned char)*s++) !=
            ascii_lower((unsigned char)*suffix++))
            return false;
    }
    return true;
}

static const char *basename_of(const char *path)
{
    const char *base = path;

    for (; *path != '\0'; ++path) {
        if (*path == '/' || *path == '\\')
            base = path + 1;
    }
    return base;
}

static void print_safe(const char *s)
{
    for (; *s != '\0'; ++s) {
        unsigned char c = (unsigned char)*s;

        fputc(c >= 0x20 && c <= 0x7e ? c : '?', stderr);
    }
}

static void diagnostic(const char *action, const char *path, const char *error)
{
    fprintf(stderr, "fmt6dump: %s ", action);
    print_safe(path);
    fputs(": ", stderr);
    print_safe(error);
    fputc('\n', stderr);
}

static void hash_span(struct inq_hash64 *hash, const char *data, size_t len)
{
    inq_hash64_u64_le(hash, len);
    if (len != 0)
        inq_hash64_bytes(hash, data, len);
}

static enum inq_fmt_err hash_mps(struct inq_hash64 *hash, const char *path,
                                  const uint8_t *buf, size_t len)
{
    struct inq_mps mps = {0};
    enum inq_fmt_err err = inq_mps_parse(buf, len, &mps);

    if (err == 0) {
        hash_span(hash, path, strlen(path));
        inq_hash64_u64_le(hash, mps.poly_count);
        inq_hash64_u64_le(hash, mps.vert_count);
        for (size_t i = 0; i < mps.poly_count; ++i) {
            inq_hash64_u32_le(hash, mps.polys[i].flags);
            inq_hash64_u64_le(hash, mps.polys[i].vert_start);
            inq_hash64_u64_le(hash, mps.polys[i].vert_count);
            inq_hash64_u32_le(hash, mps.polys[i].c0);
            inq_hash64_u32_le(hash, mps.polys[i].c1);
            inq_hash64_u32_le(hash, mps.polys[i].c2);
            inq_hash64_i64_le(hash, mps.polys[i].min_x);
            inq_hash64_i64_le(hash, mps.polys[i].min_y);
            inq_hash64_i64_le(hash, mps.polys[i].max_x);
            inq_hash64_i64_le(hash, mps.polys[i].max_y);
        }
        for (size_t i = 0; i < mps.vert_count; ++i) {
            inq_hash64_i64_le(hash, mps.verts[i].x);
            inq_hash64_i64_le(hash, mps.verts[i].y);
            inq_hash64_u32_le(hash, mps.verts[i].edge);
        }
    }
    inq_mps_free(&mps);
    return err;
}

static void hash_token(const struct inq_xml_tok *tok, void *user)
{
    struct inq_hash64 *hash = user;

    inq_hash64_u32_le(hash, tok->kind);
    hash_span(hash, tok->name, tok->name_len);
    hash_span(hash, tok->attrs, tok->attrs_len);
    hash_span(hash, tok->text, tok->text_len);
}

static void hash_token_user_first(void *user, const struct inq_xml_tok *tok)
{
    hash_token(tok, user);
}

static bool hash_token_bool(const struct inq_xml_tok *tok, void *user)
{
    hash_token(tok, user);
    return true;
}

static bool hash_token_bool_user_first(void *user, const struct inq_xml_tok *tok)
{
    return hash_token_bool(tok, user);
}

static int hash_token_int(const struct inq_xml_tok *tok, void *user)
{
    hash_token(tok, user);
    return 0;
}

static int hash_token_int_user_first(void *user, const struct inq_xml_tok *tok)
{
    return hash_token_int(tok, user);
}

/* Verify UTF-16LE/ASCII decoding and flat lexical tag/attribute syntax without
 * enforcing strict DOM nesting (see docs/formats/fmt6-text-xml.md).
 */
static bool archive_in_scope(const char *archive_path, bool is_mps)
{
    const char *base = basename_of(archive_path);

    if (ends_with_ci(base, "_patch.dat"))
        return true;
    if (is_mps)
        return ends_with_ci(base, "_levels.dat");
    return ends_with_ci(base, "_data.dat") || ends_with_ci(base, "_local.dat");
}

struct path_set {
    char **items;
    size_t count;
    size_t cap;
};

static void path_set_free(struct path_set *set)
{
    for (size_t i = 0; i < set->count; ++i)
        free(set->items[i]);
    free(set->items);
    set->items = NULL;
    set->count = 0;
    set->cap = 0;
}

static int cmp_str_ptr(const void *a, const void *b)
{
    const char *sa = *(const char *const *)a;
    const char *sb = *(const char *const *)b;
    return strcmp(sa, sb);
}

static int cmp_key_ptr(const void *key, const void *elem)
{
    return strcmp((const char *)key, *(const char *const *)elem);
}

static bool path_set_push(struct path_set *set, const char *path)
{
    size_t n = strlen(path);
    char *copy = malloc(n + 1u);

    if (!copy)
        return false;
    memcpy(copy, path, n + 1u);
    if (set->count == set->cap) {
        if (set->cap > SIZE_MAX / 2u) {
            free(copy);
            return false;
        }
        size_t new_cap = set->cap ? set->cap * 2u : 256u;
        if (new_cap > SIZE_MAX / sizeof *set->items) {
            free(copy);
            return false;
        }
        char **next = realloc(set->items, new_cap * sizeof *set->items);
        if (!next) {
            free(copy);
            return false;
        }
        set->items = next;
        set->cap = new_cap;
    }
    set->items[set->count++] = copy;
    return true;
}

static void path_set_sort(struct path_set *set)
{
    if (set->count > 1u)
        qsort(set->items, set->count, sizeof *set->items, cmp_str_ptr);
}

static bool path_set_contains(const struct path_set *set, const char *path)
{
    if (set->count == 0u)
        return false;
    return bsearch(path, set->items, set->count, sizeof *set->items, cmp_key_ptr) != NULL;
}

static enum inq_fmt_err hash_textxml(struct inq_hash64 *hash, const char *path,
                                      const uint8_t *buf, size_t len)
{
    char *utf8 = NULL;
    size_t utf8_len = 0;
    enum inq_fmt_err err = inq_textxml_to_utf8(buf, len, &utf8, &utf8_len);

    if (err == 0) {
        struct inq_hash64 next = *hash;
        inq_xml_tok_cb callback = _Generic((inq_xml_tok_cb)0,
            void (*)(const struct inq_xml_tok *, void *): hash_token,
            void (*)(void *, const struct inq_xml_tok *): hash_token_user_first,
            bool (*)(const struct inq_xml_tok *, void *): hash_token_bool,
            bool (*)(void *, const struct inq_xml_tok *): hash_token_bool_user_first,
            int (*)(const struct inq_xml_tok *, void *): hash_token_int,
            int (*)(void *, const struct inq_xml_tok *): hash_token_int_user_first);

        hash_span(&next, path, strlen(path));
        inq_hash64_u64_le(&next, utf8_len);
        err = inq_textxml_scan(utf8, utf8_len, callback, &next);
        if (err == 0)
            *hash = next;
    }
    free(utf8);
    return err;
}

int main(int argc, char **argv)
{
    static const char *const extensions[] = {".txt", ".itm", ".cht", ".dlg", ".dlt"};
    enum { EXT_COUNT = sizeof extensions / sizeof extensions[0] };
    size_t counts[EXT_COUNT] = {0};
    size_t mps_ok = 0, mps_total = 0, fmt6_ok = 0, fmt6_total = 0, fail = 0;
    struct inq_hash64 mps_hash, fmt6_hash;
    struct path_set mps_paths = {0}, fmt6_paths = {0};
    struct inq_vfs *vfs;
    enum inq_vfs_error vfs_err;
    int flush_status;

    if (argc != 3 || strcmp(argv[1], "verify") != 0) {
        fputs("Usage: fmt6dump verify <gamedata_dir>\n", stderr);
        return 2;
    }

    inq_hash64_init(&mps_hash);
    inq_hash64_init(&fmt6_hash);
    vfs = inq_vfs_create();
    if (vfs == NULL) {
        diagnostic("create VFS for", argv[2], "allocation failed");
        ++fail;
        goto summary;
    }
    vfs_err = inq_vfs_mount_gamedata(vfs, argv[2], NULL);
    if (vfs_err != INQ_VFS_OK) {
        diagnostic("mount", argv[2], inq_vfs_strerror(vfs_err));
        ++fail;
        goto destroy;
    }

    for (size_t a = 0; a < inq_vfs_archive_count(vfs); ++a) {
        const char *archive_path = inq_vfs_archive_path(vfs, a);
        const struct inq_drpk *arc = inq_vfs_archive(vfs, a);
        bool scope_mps = archive_in_scope(archive_path, true);
        bool scope_fmt6 = archive_in_scope(archive_path, false);

        if (!scope_mps && !scope_fmt6)
            continue;
        for (size_t i = 0; i < inq_drpk_entry_count(arc); ++i) {
            char path[INQ_VFS_PATH_MAX];
            size_t ext = 0;
            bool is_mps;

            vfs_err = inq_drpk_entry_path(arc, i, path, sizeof path);
            if (vfs_err != INQ_VFS_OK) {
                diagnostic("get entry path from", archive_path, inq_vfs_strerror(vfs_err));
                ++fail;
                goto destroy;
            }
            is_mps = ends_with_ci(path, ".mps");
            if (is_mps) {
                if (scope_mps && !path_set_push(&mps_paths, path)) {
                    diagnostic("index", path, "out of memory");
                    ++fail;
                    goto destroy;
                }
            } else if (scope_fmt6) {
                while (ext < EXT_COUNT && !ends_with_ci(path, extensions[ext]))
                    ++ext;
                if (ext < EXT_COUNT && !path_set_push(&fmt6_paths, path)) {
                    diagnostic("index", path, "out of memory");
                    ++fail;
                    goto destroy;
                }
            }
        }
    }
    path_set_sort(&mps_paths);
    path_set_sort(&fmt6_paths);
    for (size_t a = 0; a < inq_vfs_archive_count(vfs); ++a) {
        const char *archive_path = inq_vfs_archive_path(vfs, a);
        const struct inq_drpk *arc = inq_vfs_archive(vfs, a);

        for (size_t i = 0; i < inq_drpk_entry_count(arc); ++i) {
            char path[INQ_VFS_PATH_MAX];
            struct inq_vfs_stat st;
            size_t ext = 0;
            bool is_mps;
            size_t max_bytes;
            uint8_t *buf = NULL;
            size_t len = 0;
            enum inq_fmt_err fmt_err;

            vfs_err = inq_drpk_entry_path(arc, i, path, sizeof path);
            if (vfs_err != INQ_VFS_OK) {
                diagnostic("get entry path from", archive_path, inq_vfs_strerror(vfs_err));
                ++fail;
                goto destroy;
            }
            is_mps = ends_with_ci(path, ".mps");
            if (!is_mps) {
                while (ext < EXT_COUNT && !ends_with_ci(path, extensions[ext]))
                    ++ext;
                if (ext == EXT_COUNT)
                    continue;
            }
            vfs_err = inq_vfs_stat(vfs, path, &st);
            if (vfs_err != INQ_VFS_OK) {
                diagnostic("stat", path, inq_vfs_strerror(vfs_err));
                ++fail;
                goto destroy;
            }
            if (st.archive_index != a || st.entry_index != i)
                continue;
            if (!archive_in_scope(archive_path, is_mps) &&
                !path_set_contains(is_mps ? &mps_paths : &fmt6_paths, path))
                continue;

            if (is_mps)
                ++mps_total;
            else {
                ++fmt6_total;
                ++counts[ext];
            }
            max_bytes = is_mps
                ? (8u + (size_t)INQ_FMT_MPS_MAX_POLYS * 20u +
                   (size_t)INQ_FMT_MPS_MAX_VERTS * 12u)
                : INQ_FMT_TEXTXML_MAX_BYTES;
            if ((size_t)st.uncompressed_size > max_bytes) {
                diagnostic("decode", path, inq_fmt_err_str(INQ_FMT_ERR_OVERFLOW));
                ++fail;
                goto destroy;
            }
            vfs_err = inq_vfs_read_alloc(vfs, path, &buf, &len);
            if (vfs_err != INQ_VFS_OK) {
                diagnostic("read", path, inq_vfs_strerror(vfs_err));
                free(buf);
                ++fail;
                goto destroy;
            }
            fmt_err = is_mps ? hash_mps(&mps_hash, path, buf, len)
                             : hash_textxml(&fmt6_hash, path, buf, len);
            free(buf);
            if (fmt_err != 0) {
                diagnostic("decode", path, inq_fmt_err_str(fmt_err));
                ++fail;
                goto destroy;
            }
            if (is_mps)
                ++mps_ok;
            else
                ++fmt6_ok;
        }
    }
    if (fail == 0u && (mps_total == 0u || fmt6_total == 0u)) {
        diagnostic("verify", argv[2], "no matching archives or entries found");
        ++fail;
    }

destroy:
    path_set_free(&mps_paths);
    path_set_free(&fmt6_paths);
    inq_vfs_destroy(vfs);
summary:
    printf("FMT6_VERIFY_SUMMARY mps=%zu/%zu txt=%zu itm=%zu cht=%zu dlg=%zu "
           "dlt=%zu fmt6_ok=%zu/%zu fail=%zu mps_digest=0x%016" PRIx64
           " fmt6_digest=0x%016" PRIx64 "\n",
           mps_ok, mps_total, counts[0], counts[1], counts[2], counts[3], counts[4],
           fmt6_ok, fmt6_total, fail, inq_hash64_finish(&mps_hash),
           inq_hash64_finish(&fmt6_hash));
    flush_status = fflush(stdout);
    if (ferror(stdout) || flush_status == EOF) {
        fputs("fmt6dump: cannot write summary\n", stderr);
        ++fail;
    }
    return fail != 0;
}
