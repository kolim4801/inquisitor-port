/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/core.h"
#include "vfs/vfs.h"

static void print_safe_str(FILE *fp, const char *s)
{
    if (!s) return;
    for (const unsigned char *p = (const unsigned char *)s; *p != '\0'; ++p) {
        if (*p >= 0x20u && *p <= 0x7Eu && *p != '\\') {
            fputc((int)*p, fp);
        } else if (*p == '\\') {
            fputs("\\\\", fp);
        } else {
            fprintf(fp, "\\x%02x", (unsigned)*p);
        }
    }
}

static void print_usage(const char *prog)
{
    fprintf(stderr,
            "usage:\n"
            "  %s info <archive.dat>\n"
            "  %s list <archive.dat>\n"
            "  %s verify <archive.dat> [archive2.dat ...]\n"
            "  %s overlay <gamedata_dir>\n",
            prog, prog, prog, prog);
}

static int cmd_info(const char *path)
{
    struct inq_drpk *arc = NULL;
    enum inq_vfs_error err = inq_drpk_open(path, &arc);
    if (err != INQ_VFS_OK) {
        fputs("drpkdump: ", stderr);
        print_safe_str(stderr, path);
        fprintf(stderr, ": %s\n", inq_vfs_strerror(err));
        return 1;
    }
    printf("INFO entries=%zu dir_table=%u name_table=%u max_uncompressed=%u\n",
           inq_drpk_entry_count(arc),
           inq_drpk_dir_table_size(arc),
           inq_drpk_name_table_size(arc),
           inq_drpk_max_uncompressed(arc));
    inq_drpk_close(arc);
    return 0;
}

static int cmd_list(const char *path)
{
    struct inq_drpk *arc = NULL;
    enum inq_vfs_error err = inq_drpk_open(path, &arc);
    if (err != INQ_VFS_OK) {
        fputs("drpkdump: ", stderr);
        print_safe_str(stderr, path);
        fprintf(stderr, ": %s\n", inq_vfs_strerror(err));
        return 1;
    }
    size_t n = inq_drpk_entry_count(arc);
    char vpath[INQ_VFS_PATH_MAX];
    for (size_t i = 0u; i < n; ++i) {
        struct inq_drpk_entry e;
        if (inq_drpk_entry_info(arc, i, &e) != INQ_VFS_OK ||
            inq_drpk_entry_path(arc, i, vpath, sizeof vpath) != INQ_VFS_OK) {
            fputs("drpkdump: ", stderr);
            print_safe_str(stderr, path);
            fprintf(stderr, ": entry %zu read failed\n", i);
            inq_drpk_close(arc);
            return 1;
        }
        if (printf("%6zu %10u %10u 0x%08x %5u 0x%04x ",
                   i, e.uncompressed_size, e.compressed_size, e.data_offset,
                   (unsigned)e.first_chunk_len, (unsigned)e.reserved) < 0) {
            fprintf(stderr, "drpkdump: stdout write error\n");
            inq_drpk_close(arc);
            return 1;
        }
        print_safe_str(stdout, vpath);
        putchar('\n');
        if (ferror(stdout) != 0) {
            fprintf(stderr, "drpkdump: stdout write error\n");
            inq_drpk_close(arc);
            return 1;
        }
    }
    inq_drpk_close(arc);
    return 0;
}

#define DRPKDUMP_VERIFY_MAX_TOTAL_BYTES (UINT64_C(8) * 1024u * 1024u * 1024u)
#define DRPKDUMP_VERIFY_MAX_TOTAL_COMP_BYTES (UINT64_C(4) * 1024u * 1024u * 1024u)

static int cmd_verify(int count, char **paths)
{
    struct inq_hash64 digest;
    inq_hash64_init(&digest);

    size_t total_entries = 0u;
    size_t total_ok = 0u;
    size_t total_cross = 0u;
    size_t res_zero = 0u;
    size_t res_efbe = 0u;
    size_t res_other = 0u;
    uint32_t max_uncomp_seen = 0u;
    uint64_t total_uncomp_bytes = 0u;
    uint64_t total_comp_bytes = 0u;

    for (int a = 0; a < count; ++a) {
        const char *path = paths[a];
        struct inq_drpk *arc = NULL;
        enum inq_vfs_error err = inq_drpk_open(path, &arc);
        if (err != INQ_VFS_OK) {
            fputs("VERIFY FAIL open ", stderr);
            print_safe_str(stderr, path);
            fprintf(stderr, ": %s\n", inq_vfs_strerror(err));
            return 1;
        }
        size_t n = inq_drpk_entry_count(arc);
        size_t arc_ok = 0u;
        size_t arc_cross = 0u;
        char vpath[INQ_VFS_PATH_MAX];

        for (size_t i = 0u; i < n; ++i) {
            struct inq_drpk_entry e;
            err = inq_drpk_entry_info(arc, i, &e);
            if (err == INQ_VFS_OK)
                err = inq_drpk_entry_path(arc, i, vpath, sizeof vpath);
            if (err != INQ_VFS_OK) {
                fputs("VERIFY FAIL ", stderr);
                print_safe_str(stderr, path);
                fprintf(stderr, " entry %zu metadata: %s\n", i, inq_vfs_strerror(err));
                inq_drpk_close(arc);
                return 1;
            }
            if (e.reserved == 0x0000u) res_zero++;
            else if (e.reserved == 0xEFBEu) res_efbe++;
            else res_other++;
            if (e.uncompressed_size > max_uncomp_seen)
                max_uncomp_seen = e.uncompressed_size;
            if ((uint64_t)e.uncompressed_size >
                DRPKDUMP_VERIFY_MAX_TOTAL_BYTES - total_uncomp_bytes) {
                fputs("VERIFY FAIL aggregate decoded byte limit exceeded on ", stderr);
                print_safe_str(stderr, path);
                fprintf(stderr, "[%zu]\n", i);
                inq_drpk_close(arc);
                return 1;
            }
            total_uncomp_bytes += (uint64_t)e.uncompressed_size;
            if ((uint64_t)e.compressed_size >
                DRPKDUMP_VERIFY_MAX_TOTAL_COMP_BYTES - total_comp_bytes) {
                fputs("VERIFY FAIL aggregate compressed byte limit exceeded on ", stderr);
                print_safe_str(stderr, path);
                fprintf(stderr, "[%zu]\n", i);
                inq_drpk_close(arc);
                return 1;
            }
            total_comp_bytes += (uint64_t)e.compressed_size;

            uint8_t *buf = NULL;
            size_t len = 0u;
            bool cross = false;
            err = inq_drpk_read_entry(arc, i, &buf, &len, &cross);
            total_entries++;
            if (err != INQ_VFS_OK) {
                fputs("VERIFY FAIL ", stderr);
                print_safe_str(stderr, path);
                fprintf(stderr, "[%zu] (", i);
                print_safe_str(stderr, vpath);
                fprintf(stderr, "): %s\n", inq_vfs_strerror(err));
                free(buf);
                inq_drpk_close(arc);
                return 1;
            }
            inq_hash64_bytes(&digest, vpath, strlen(vpath) + 1u);
            inq_hash64_u64_le(&digest, (uint64_t)len);
            if (len > 0u) inq_hash64_bytes(&digest, buf, len);
            free(buf);
            arc_ok++;
            total_ok++;
            if (cross) {
                arc_cross++;
                total_cross++;
            }
        }
        printf("ARCHIVE entries=%zu ok=%zu cross_chunk=%zu max_hdr=%u path=",
               n, arc_ok, arc_cross, inq_drpk_max_uncompressed(arc));
        print_safe_str(stdout, path);
        putchar('\n');
        inq_drpk_close(arc);
    }

    printf("VERIFY_SUMMARY archives=%d entries=%zu ok=%zu failed=0 "
           "cross_chunk=%zu res_0=%zu res_efbe=%zu res_other=%zu "
           "max_uncomp=%u digest=0x%016" PRIx64 "\n",
           count, total_entries, total_ok,
           total_cross, res_zero, res_efbe, res_other,
           max_uncomp_seen, inq_hash64_finish(&digest));
    return 0;
}

struct overlay_last_rec {
    uint64_t hash;
    uint32_t entry_index;
    bool shadowed;
    size_t base_arc_idx;
    uint32_t base_entry_index;
};

static uint64_t overlay_hash_path(const char *p, size_t len)
{
    struct inq_hash64 h;
    inq_hash64_init(&h);
    inq_hash64_bytes(&h, p, len);
    return inq_hash64_finish(&h);
}

static void overlay_hash_payload(const uint8_t *buf, size_t len,
                                 uint64_t *out_h1, uint64_t *out_h2)
{
    struct inq_hash64 h;
    inq_hash64_init(&h);
    if (len > 0u) inq_hash64_bytes(&h, buf, len);
    *out_h1 = inq_hash64_finish(&h);

    uint64_t h2 = UINT64_C(0x9e3779b97f4a7c15);
    for (size_t i = 0u; i < len; ++i) {
        h2 ^= (uint64_t)buf[i];
        h2 *= UINT64_C(0xbf58476d1ce4e5b9);
        h2 ^= h2 >> 29;
    }
    *out_h2 = h2;
}

static int overlay_cmp_rec(const struct inq_drpk *last,
                           const struct overlay_last_rec *a,
                           const struct overlay_last_rec *b,
                           bool tie_idx)
{
    if (a->hash != b->hash) return (a->hash < b->hash) ? -1 : 1;
    char pa[INQ_VFS_PATH_MAX], pb[INQ_VFS_PATH_MAX];
    (void)inq_drpk_entry_path(last, (size_t)a->entry_index, pa, sizeof pa);
    (void)inq_drpk_entry_path(last, (size_t)b->entry_index, pb, sizeof pb);
    int c = strcmp(pa, pb);
    if (c != 0 || !tie_idx) return c;
    if (a->entry_index != b->entry_index)
        return (a->entry_index < b->entry_index) ? -1 : 1;
    return 0;
}

static void overlay_sort_recs(struct overlay_last_rec *arr,
                              struct overlay_last_rec *tmp,
                              size_t n,
                              const struct inq_drpk *last)
{
    if (n < 2u) return;
    struct overlay_last_rec *src = arr;
    struct overlay_last_rec *dst = tmp;
    for (size_t width = 1u; width < n; width *= 2u) {
        for (size_t lo = 0u; lo < n; lo += 2u * width) {
            size_t mid = (lo + width < n) ? (lo + width) : n;
            size_t hi = (lo + 2u * width < n) ? (lo + 2u * width) : n;
            size_t i = lo, j = mid, k = lo;
            while (i < mid && j < hi) {
                if (overlay_cmp_rec(last, &src[i], &src[j], true) <= 0)
                    dst[k++] = src[i++];
                else
                    dst[k++] = src[j++];
            }
            while (i < mid) dst[k++] = src[i++];
            while (j < hi) dst[k++] = src[j++];
        }
        struct overlay_last_rec *sw = src;
        src = dst;
        dst = sw;
    }
    if (src != arr) memcpy(arr, src, n * sizeof *arr);
}

static struct overlay_last_rec *overlay_find_rec(const struct inq_drpk *last,
                                                 struct overlay_last_rec *recs,
                                                 size_t n,
                                                 uint64_t h,
                                                 const char *vpath)
{
    size_t lo = 0u, hi = n;
    char tmp[INQ_VFS_PATH_MAX];
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2u;
        int cmp = 0;
        if (h != recs[mid].hash) {
            cmp = (h < recs[mid].hash) ? -1 : 1;
        } else {
            if (inq_drpk_entry_path(last, (size_t)recs[mid].entry_index,
                                    tmp, sizeof tmp) != INQ_VFS_OK) {
                return NULL;
            }
            cmp = strcmp(vpath, tmp);
        }
        if (cmp == 0) return &recs[mid];
        if (cmp < 0) hi = mid;
        else lo = mid + 1u;
    }
    return NULL;
}

static int cmd_overlay(const char *dir_path)
{
    struct inq_vfs *vfs = inq_vfs_create();
    if (!vfs) {
        fprintf(stderr, "drpkdump: out of memory\n");
        return 1;
    }
    struct inq_vfs_mount_opts opts;
    inq_vfs_mount_opts_default(&opts);
    enum inq_vfs_error err = inq_vfs_mount_gamedata(vfs, dir_path, &opts);
    if (err != INQ_VFS_OK) {
        fputs("drpkdump: mount ", stderr);
        print_safe_str(stderr, dir_path);
        fprintf(stderr, ": %s\n", inq_vfs_strerror(err));
        inq_vfs_destroy(vfs);
        return 1;
    }

    size_t arc_n = inq_vfs_archive_count(vfs);
    for (size_t a = 0u; a < arc_n; ++a) {
        printf("MOUNTED[%zu]=", a);
        print_safe_str(stdout, inq_vfs_archive_path(vfs, a));
        putchar('\n');
    }
    printf("OVERLAY archives=%zu unique_files=%zu overrides=%zu\n",
           arc_n, inq_vfs_file_count(vfs), inq_vfs_override_count(vfs));

    if (arc_n >= 2u) {
        const struct inq_drpk *last = inq_vfs_archive(vfs, arc_n - 1u);
        if (!last) {
            fprintf(stderr, "drpkdump: missing last archive handle\n");
            inq_vfs_destroy(vfs);
            return 1;
        }
        size_t last_n = inq_drpk_entry_count(last);
        size_t alloc_n = (last_n > 0u) ? last_n : 1u;
        struct overlay_last_rec *recs = calloc(alloc_n, sizeof *recs);
        struct overlay_last_rec *tmp = calloc(alloc_n, sizeof *tmp);
        if (!recs || !tmp) {
            free(tmp);
            free(recs);
            inq_vfs_destroy(vfs);
            fprintf(stderr, "drpkdump: out of memory\n");
            return 1;
        }

        size_t rec_n = 0u;
        char vpath[INQ_VFS_PATH_MAX];
        for (size_t i = 0u; i < last_n; ++i) {
            if (inq_drpk_entry_path(last, i, vpath, sizeof vpath) != INQ_VFS_OK) {
                free(tmp);
                free(recs);
                inq_vfs_destroy(vfs);
                return 1;
            }
            struct inq_vfs_stat st;
            if (inq_vfs_stat(vfs, vpath, &st) != INQ_VFS_OK ||
                st.archive_index != arc_n - 1u) {
                fputs("drpkdump: overlay override check failed on ", stderr);
                print_safe_str(stderr, vpath);
                fputc('\n', stderr);
                free(tmp);
                free(recs);
                inq_vfs_destroy(vfs);
                return 1;
            }
            if (st.entry_index != i)
                continue;
            recs[rec_n].hash = overlay_hash_path(vpath, strlen(vpath));
            recs[rec_n].entry_index = (uint32_t)i;
            rec_n++;
        }
        overlay_sort_recs(recs, tmp, rec_n, last);
        free(tmp);

        for (size_t a = 0u; a + 1u < arc_n; ++a) {
            const struct inq_drpk *early = inq_vfs_archive(vfs, a);
            if (!early) {
                free(recs);
                inq_vfs_destroy(vfs);
                return 1;
            }
            size_t en = inq_drpk_entry_count(early);
            for (size_t j = 0u; j < en; ++j) {
                if (inq_drpk_entry_path(early, j, vpath, sizeof vpath) != INQ_VFS_OK) {
                    free(recs);
                    inq_vfs_destroy(vfs);
                    return 1;
                }
                uint64_t h = overlay_hash_path(vpath, strlen(vpath));
                struct overlay_last_rec *r =
                    overlay_find_rec(last, recs, rec_n, h, vpath);
                if (r) {
                    r->shadowed = true;
                    r->base_arc_idx = a;
                    r->base_entry_index = (uint32_t)j;
                }
            }
        }

        size_t last_overrides = 0u;
        size_t verified_samples = 0u;
        size_t content_changed = 0u;
        for (size_t k = 0u; k < rec_n; ++k) {
            const struct overlay_last_rec *r = &recs[k];
            if (!r->shadowed) continue;
            last_overrides++;
            if (verified_samples >= 16u) continue;
            if (inq_drpk_entry_path(last, (size_t)r->entry_index,
                                    vpath, sizeof vpath) != INQ_VFS_OK) {
                free(recs);
                inq_vfs_destroy(vfs);
                return 1;
            }

            uint8_t *buf = NULL;
            size_t len = 0u, v_len = 0u, l_len = 0u, b_len = 0u;
            uint64_t v_h1 = 0u, v_h2 = 0u, l_h1 = 0u, l_h2 = 0u, b_h1 = 0u, b_h2 = 0u;
            if (inq_vfs_read_alloc(vfs, vpath, &buf, &len) != INQ_VFS_OK) {
                fputs("drpkdump: vfs read failed on ", stderr);
                print_safe_str(stderr, vpath);
                fputc('\n', stderr);
                free(buf);
                free(recs);
                inq_vfs_destroy(vfs);
                return 1;
            }
            v_len = len;
            overlay_hash_payload(buf, len, &v_h1, &v_h2);
            free(buf);
            buf = NULL;

            if (inq_drpk_read_entry(last, (size_t)r->entry_index,
                                    &buf, &len, NULL) != INQ_VFS_OK) {
                fputs("drpkdump: last read failed on ", stderr);
                print_safe_str(stderr, vpath);
                fputc('\n', stderr);
                free(buf);
                free(recs);
                inq_vfs_destroy(vfs);
                return 1;
            }
            l_len = len;
            overlay_hash_payload(buf, len, &l_h1, &l_h2);
            free(buf);
            buf = NULL;

            if (v_len != l_len || v_h1 != l_h1 || v_h2 != l_h2) {
                fputs("drpkdump: override payload mismatch on ", stderr);
                print_safe_str(stderr, vpath);
                fputc('\n', stderr);
                free(recs);
                inq_vfs_destroy(vfs);
                return 1;
            }

            const struct inq_drpk *early = inq_vfs_archive(vfs, r->base_arc_idx);
            if (!early ||
                inq_drpk_read_entry(early, (size_t)r->base_entry_index,
                                    &buf, &len, NULL) != INQ_VFS_OK) {
                fputs("drpkdump: base read failed on ", stderr);
                print_safe_str(stderr, vpath);
                fputc('\n', stderr);
                free(buf);
                free(recs);
                inq_vfs_destroy(vfs);
                return 1;
            }
            b_len = len;
            overlay_hash_payload(buf, len, &b_h1, &b_h2);
            free(buf);

            if (b_len != l_len || b_h1 != l_h1 || b_h2 != l_h2)
                content_changed++;
            verified_samples++;
        }
        if (last_overrides > 0u) {
            printf("OVERLAY_OVERRIDES_OK last_overrides=%zu verified_samples=%zu content_changed=%zu last_archive_index=%zu\n",
                   last_overrides, verified_samples, content_changed, arc_n - 1u);
        } else {
            printf("OVERLAY_OVERRIDES_NONE last_overrides=0 total_overrides=%zu last_archive_index=%zu\n",
                   inq_vfs_override_count(vfs), arc_n - 1u);
        }
        free(recs);
    }

    inq_vfs_destroy(vfs);
    vfs = NULL;

    struct inq_vfs *sel = inq_vfs_create();
    if (!sel) {
        return 1;
    }
    opts.class_mask = INQ_VFS_CLASS_PALADIN;
    opts.act_mask = INQ_VFS_ACT_1;
    opts.include_audio = false;
    opts.include_video = false;
    err = inq_vfs_mount_gamedata(sel, dir_path, &opts);
    if (err == INQ_VFS_ERR_NOT_FOUND) {
        printf("SELECTIVE archives=0 unique_files=0 overrides=0\n");
    } else if (err != INQ_VFS_OK) {
        fprintf(stderr, "drpkdump: selective mount failed: %s\n", inq_vfs_strerror(err));
        inq_vfs_destroy(sel);
        return 1;
    } else {
        printf("SELECTIVE archives=%zu unique_files=%zu overrides=%zu\n",
               inq_vfs_archive_count(sel), inq_vfs_file_count(sel),
               inq_vfs_override_count(sel));
    }
    inq_vfs_destroy(sel);
    return 0;
}

int main(int argc, char **argv)
{
    const char *prog = (argc > 0 && argv[0]) ? argv[0] : "drpkdump";
    if (argc < 3) {
        print_usage(prog);
        return 2;
    }
    const char *cmd = argv[1];
    int rc = 2;
    if (strcmp(cmd, "info") == 0 && argc == 3)
        rc = cmd_info(argv[2]);
    else if (strcmp(cmd, "list") == 0 && argc == 3)
        rc = cmd_list(argv[2]);
    else if (strcmp(cmd, "verify") == 0 && argc >= 3)
        rc = cmd_verify(argc - 2, argv + 2);
    else if (strcmp(cmd, "overlay") == 0 && argc == 3)
        rc = cmd_overlay(argv[2]);
    else
        print_usage(prog);

    if (fflush(stdout) != 0 || ferror(stdout) != 0) {
        fprintf(stderr, "drpkdump: stdout write error\n");
        return 1;
    }
    return rc;
}
