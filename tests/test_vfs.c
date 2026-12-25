/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "core/core.h"
#include "vfs/vfs.h"

#define CHECK(cond)                                             \
    do {                                                        \
        if (!(cond)) {                                          \
            fprintf(stderr, "%s:%d: check failed: %s\n",        \
                    __FILE__, __LINE__, #cond);                 \
            return 1;                                           \
        }                                                       \
    } while (0)

struct synth_file {
    const char *dir;
    const char *name;
    const uint8_t *raw;
    size_t raw_len;
};

static void put_u16_le(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void put_u32_le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static bool write_synth_drpk(const char *path, const struct synth_file *files, size_t n)
{
    FILE *fp = fopen(path, "wb");
    if (!fp) return false;

    static const uint8_t hdr[6] = { 'D', 'R', 'P', 'K', 0u, 0u };
    if (fwrite(hdr, 1u, sizeof hdr, fp) != sizeof hdr) {
        fclose(fp);
        return false;
    }

    uint32_t *dir_offs = n ? calloc(n, sizeof *dir_offs) : NULL;
    uint32_t *name_offs = n ? calloc(n, sizeof *name_offs) : NULL;
    uint32_t *comp_sizes = n ? calloc(n, sizeof *comp_sizes) : NULL;
    uint32_t *data_offs = n ? calloc(n, sizeof *data_offs) : NULL;
    uint16_t *first_chunks = n ? calloc(n, sizeof *first_chunks) : NULL;
    if (n && (!dir_offs || !name_offs || !comp_sizes || !data_offs || !first_chunks)) {
        free(dir_offs); free(name_offs); free(comp_sizes); free(data_offs); free(first_chunks);
        fclose(fp);
        return false;
    }

    uint32_t cur_off = 6u;
    uint32_t max_uncomp = 0u;
    for (size_t i = 0u; i < n; ++i) {
        if (files[i].raw_len > max_uncomp) max_uncomp = (uint32_t)files[i].raw_len;
        data_offs[i] = cur_off;
        size_t clen_sz = (files[i].raw_len > 0u) ? (1u + files[i].raw_len) : 0u;
        size_t total = (files[i].raw_len > 0u) ? (2u + clen_sz + 2u) : 2u;
        uint8_t *pkt = malloc(total);
        if (!pkt) { fclose(fp); free(dir_offs); free(name_offs); free(comp_sizes); free(data_offs); free(first_chunks); return false; }
        if (files[i].raw_len > 0u) {
            put_u16_le(pkt, (uint16_t)clen_sz);
            pkt[2] = INQ_DRPK_CHUNK_RAW;
            memcpy(pkt + 3u, files[i].raw, files[i].raw_len);
            put_u16_le(pkt + 3u + files[i].raw_len, 0u);
        } else {
            put_u16_le(pkt, 0u);
        }
        for (size_t b = 0u; b < total; ++b) pkt[b] ^= INQ_DRPK_XOR_KEY;
        bool ok = fwrite(pkt, 1u, total, fp) == total;
        free(pkt);
        if (!ok) { fclose(fp); free(dir_offs); free(name_offs); free(comp_sizes); free(data_offs); free(first_chunks); return false; }
        comp_sizes[i] = (uint32_t)total;
        first_chunks[i] = (uint16_t)clen_sz;
        cur_off += (uint32_t)total;
    }

    uint32_t dir_sz = 0u;
    uint32_t name_sz = 0u;
    for (size_t i = 0u; i < n; ++i) {
        dir_offs[i] = dir_sz;
        dir_sz += (uint32_t)(strlen(files[i].dir) + 1u);
        name_offs[i] = name_sz;
        name_sz += (uint32_t)(strlen(files[i].name) + 1u);
    }

    for (size_t i = 0u; i < n; ++i) {
        uint8_t rec[24];
        put_u32_le(rec + 0u, dir_offs[i]);
        put_u32_le(rec + 4u, name_offs[i]);
        put_u32_le(rec + 8u, (uint32_t)files[i].raw_len);
        put_u32_le(rec + 12u, comp_sizes[i]);
        put_u32_le(rec + 16u, data_offs[i]);
        put_u16_le(rec + 20u, first_chunks[i]);
        put_u16_le(rec + 22u, 0xBEEFu);
        for (size_t b = 0u; b < 24u; ++b) rec[b] ^= INQ_DRPK_XOR_KEY;
        if (fwrite(rec, 1u, 24u, fp) != 24u) {
            fclose(fp);
            free(dir_offs); free(name_offs); free(comp_sizes); free(data_offs); free(first_chunks);
            return false;
        }
    }

    for (size_t i = 0u; i < n; ++i) {
        size_t dl = strlen(files[i].dir) + 1u;
        for (size_t b = 0u; b < dl; ++b) fputc((uint8_t)files[i].dir[b] ^ INQ_DRPK_XOR_KEY, fp);
    }
    for (size_t i = 0u; i < n; ++i) {
        size_t nl = strlen(files[i].name) + 1u;
        for (size_t b = 0u; b < nl; ++b) fputc((uint8_t)files[i].name[b] ^ INQ_DRPK_XOR_KEY, fp);
    }

    uint8_t ftr[16];
    put_u32_le(ftr + 0u, (uint32_t)n);
    put_u32_le(ftr + 4u, dir_sz);
    put_u32_le(ftr + 8u, name_sz);
    put_u32_le(ftr + 12u, max_uncomp);
    for (size_t b = 0u; b < 16u; ++b) ftr[b] ^= INQ_DRPK_XOR_KEY;
    bool ok = fwrite(ftr, 1u, 16u, fp) == 16u;
    fclose(fp);
    free(dir_offs); free(name_offs); free(comp_sizes); free(data_offs); free(first_chunks);
    return ok;
}

static bool write_raw_blob(const char *path, const uint8_t *data, size_t len)
{
    FILE *fp = fopen(path, "wb");
    if (!fp) return false;
    bool ok = (len == 0u || fwrite(data, 1u, len, fp) == len);
    fclose(fp);
    return ok;
}

static bool is_disallowed_tmp(const char *p)
{
    return !p || !*p || strcmp(p, "/tmp") == 0 || strncmp(p, "/tmp/", 5) == 0;
}

static bool is_writable_dir(const char *p)
{
    struct stat st;
    return p && stat(p, &st) == 0 && S_ISDIR(st.st_mode) && access(p, W_OK | X_OK) == 0;
}

static bool write_overlap_drpk(const char *path)
{
    /* 16-byte compressed stream (RAW 13 bytes + 2B EOS) shared by two entries -> comp_sum=32 > span=16 */
    FILE *fp = fopen(path, "wb");
    if (!fp) return false;
    uint8_t body[6 + 16 + 48 + 2 + 2 + 16];
    memset(body, 0, sizeof body);
    memcpy(body, "DRPK", 4u);
    put_u16_le(body + 6u, 12u);
    body[8] = INQ_DRPK_CHUNK_RAW;
    memset(body + 9u, 'A', 11u);
    put_u16_le(body + 20u, 0u);
    for (size_t e = 0u; e < 2u; ++e) {
        uint8_t *rec = body + 22u + e * 24u;
        put_u32_le(rec + 0u, 0u);
        put_u32_le(rec + 4u, 0u);
        put_u32_le(rec + 8u, 11u);
        put_u32_le(rec + 12u, 16u);
        put_u32_le(rec + 16u, 6u);
        put_u16_le(rec + 20u, 12u);
        put_u16_le(rec + 22u, 0u);
    }
    body[70] = 'd';
    body[72] = 'x';
    uint8_t *ftr = body + 74u;
    put_u32_le(ftr + 0u, 2u);
    put_u32_le(ftr + 4u, 2u);
    put_u32_le(ftr + 8u, 2u);
    put_u32_le(ftr + 12u, 11u);
    for (size_t i = 6u; i < sizeof body; ++i) body[i] ^= INQ_DRPK_XOR_KEY;
    bool ok = fwrite(body, 1u, sizeof body, fp) == sizeof body;
    fclose(fp);
    return ok;
}

static bool write_root_only_drpk(const char *path, const char *name,
                                 const uint8_t *raw, size_t raw_len,
                                 uint32_t dir_off)
{
    const size_t name_sz = strlen(name) + 1u;
    if (raw_len > UINT16_MAX - 1u || name_sz > UINT32_MAX ||
        name_sz > SIZE_MAX - raw_len - 51u) {
        return false;
    }

    const size_t comp = raw_len ? 2u + 1u + raw_len + 2u : 2u;
    const size_t size = 6u + comp + 24u + name_sz + 16u;
    uint8_t *buf = calloc(size, 1u);
    if (!buf) {
        return false;
    }

    memcpy(buf, "DRPK\0\0", 6u);
    if (raw_len) {
        put_u16_le(buf + 6u, (uint16_t)(1u + raw_len));
        buf[8] = INQ_DRPK_CHUNK_RAW;
        memcpy(buf + 9u, raw, raw_len);
    }
    put_u16_le(buf + 6u + comp - 2u, 0u);

    uint8_t *record = buf + 6u + comp;
    put_u32_le(record, dir_off);
    put_u32_le(record + 8u, (uint32_t)raw_len);
    put_u32_le(record + 12u, (uint32_t)comp);
    put_u32_le(record + 16u, 6u);
    put_u16_le(record + 20u, raw_len ? (uint16_t)(1u + raw_len) : 0u);
    memcpy(record + 24u, name, name_sz);

    uint8_t *footer = record + 24u + name_sz;
    put_u32_le(footer, 1u);
    put_u32_le(footer + 8u, (uint32_t)name_sz);
    put_u32_le(footer + 12u, (uint32_t)raw_len);
    for (size_t i = 6u; i < size; ++i) {
        buf[i] ^= INQ_DRPK_XOR_KEY;
    }

    FILE *fp = fopen(path, "wb");
    bool ok = false;
    if (fp) {
        ok = fwrite(buf, 1u, size, fp) == size;
        if (fclose(fp) != 0) {
            ok = false;
        }
    }
    free(buf);
    return ok;
}

static bool write_header_footer_only(const char *path,
                                     uint32_t file_count,
                                     uint32_t dir_sz,
                                     uint32_t name_sz,
                                     uint32_t max_uncomp)
{
    uint8_t buf[22];
    memcpy(buf, "DRPK", 4u);
    buf[4] = 0u;
    buf[5] = 0u;
    put_u32_le(buf + 6u, file_count);
    put_u32_le(buf + 10u, dir_sz);
    put_u32_le(buf + 14u, name_sz);
    put_u32_le(buf + 18u, max_uncomp);
    for (size_t i = 6u; i < sizeof buf; ++i) buf[i] ^= INQ_DRPK_XOR_KEY;
    return write_raw_blob(path, buf, sizeof buf);
}

static bool xor_byte_at(const char *path, long off_from_end, uint8_t mask)
{
    FILE *fp = fopen(path, "r+b");
    if (!fp) return false;
    if (fseek(fp, off_from_end, SEEK_END) != 0) { fclose(fp); return false; }
    int ch = fgetc(fp);
    if (ch == EOF) { fclose(fp); return false; }
    if (fseek(fp, off_from_end, SEEK_END) != 0) { fclose(fp); return false; }
    bool ok = fputc((uint8_t)ch ^ mask, fp) != EOF;
    fclose(fp);
    return ok;
}

int main(void)
{
    CHECK(strcmp(inq_vfs_name(), "vfs") == 0);
    CHECK(inq_vfs_api_version() == 1u);

    /* 1. Pure stream decompressor checks (RAW, LZSS, RLE escape, cross-chunk, malformed) */
    uint8_t out[320];
    bool cross = false;
    static const uint8_t eos_only[2] = { 0u, 0u };
    CHECK(inq_drpk_decompress_stream(NULL, 0u, NULL, 0u, &cross) == INQ_VFS_OK && !cross);
    CHECK(inq_drpk_decompress_stream(eos_only, 2u, NULL, 0u, &cross) == INQ_VFS_OK && !cross);

    static const uint8_t lz_rle[] = {
        0x06u, 0x00u, INQ_DRPK_CHUNK_LZSS, 0x40u, 0x00u, 'A', 0x00u, 0x1Fu, 0x00u, 0x00u
    };
    CHECK(inq_drpk_decompress_stream(lz_rle, sizeof lz_rle, out, 19u, &cross) == INQ_VFS_OK);
    CHECK(!cross);
    for (size_t i = 0u; i < 19u; ++i) CHECK(out[i] == 'A');

    static const uint8_t mixed[] = {
        0x07u, 0x00u, INQ_DRPK_CHUNK_RAW, 'H', 'E', 'L', 'L', 'O', '_',
        0x0Au, 0x00u, INQ_DRPK_CHUNK_LZSS, 0x04u, 0x00u, 'W', 'O', 'R', 'L', 'D', 0x00u, 0xB3u,
        0x00u, 0x00u
    };
    CHECK(inq_drpk_decompress_stream(mixed, sizeof mixed, out, 17u, &cross) == INQ_VFS_OK);
    CHECK(cross && memcmp(out, "HELLO_WORLDHELLO_", 17u) == 0);

    static const uint8_t ext_rle1[] = {
        0x07u, 0x00u, INQ_DRPK_CHUNK_LZSS, 0x80u, 0x00u, 0x00u, 0x00u, 0x04u, 'X',
        0x00u, 0x00u
    };
    CHECK(inq_drpk_decompress_stream(ext_rle1, sizeof ext_rle1, out, 20u, &cross) == INQ_VFS_OK);
    CHECK(!cross);
    for (size_t i = 0u; i < 20u; ++i) CHECK(out[i] == 'X');

    static const uint8_t ext_rle2[] = {
        0x07u, 0x00u, INQ_DRPK_CHUNK_LZSS, 0x80u, 0x00u, 0x00u, 0x01u, 0x00u, 0x5Au,
        0x00u, 0x00u
    };
    CHECK(inq_drpk_decompress_stream(ext_rle2, sizeof ext_rle2, out, 272u, &cross) == INQ_VFS_OK);
    CHECK(!cross);
    for (size_t i = 0u; i < 272u; ++i) CHECK(out[i] == 0x5Au);

    static const uint8_t zero_raw[] = { 0x01u, 0x00u, INQ_DRPK_CHUNK_RAW, 0x00u, 0x00u };
    static const uint8_t bad_trail_ctrl[] = {
        0x15u, 0x00u, INQ_DRPK_CHUNK_LZSS,
        0x00u, 0x00u,
        'A', 'A', 'A', 'A', 'A', 'A', 'A', 'A',
        'A', 'A', 'A', 'A', 'A', 'A', 'A', 'A',
        0x00u, 0x00u,
        0x00u, 0x00u
    };
    static const uint8_t bad_flag[] = { 0x02u, 0x00u, 0x20u, 'x', 0x00u, 0x00u };
    static const uint8_t bad_rle_trunc[] = { 0x06u, 0x00u, INQ_DRPK_CHUNK_LZSS, 0x80u, 0x00u, 0x00u, 0x00u, 0x01u, 0x00u, 0x00u };
    static const uint8_t bad_oob[] = { 0x06u, 0x00u, INQ_DRPK_CHUNK_LZSS, 0x40u, 0x00u, 'Z', 0x00u, 0x20u, 0x00u, 0x00u };
    static const uint8_t bad_tail[] = { 0x00u, 0x00u, 0x01u };
    CHECK(inq_drpk_decompress_stream(zero_raw, sizeof zero_raw, out, 0u, NULL) == INQ_VFS_ERR_BAD_CHUNK);
    CHECK(inq_drpk_decompress_stream(bad_trail_ctrl, sizeof bad_trail_ctrl, out, 16u, NULL) == INQ_VFS_ERR_BAD_CHUNK);
    CHECK(inq_drpk_decompress_stream(bad_flag, sizeof bad_flag, out, 1u, NULL) == INQ_VFS_ERR_BAD_CHUNK);
    CHECK(inq_drpk_decompress_stream(bad_rle_trunc, sizeof bad_rle_trunc, out, 17u, NULL) == INQ_VFS_ERR_BAD_CHUNK);
    CHECK(inq_drpk_decompress_stream(ext_rle1, sizeof ext_rle1, out, 19u, NULL) == INQ_VFS_ERR_SIZE_MISMATCH);
    CHECK(inq_drpk_decompress_stream(bad_oob, sizeof bad_oob, out, 4u, NULL) == INQ_VFS_ERR_BAD_CHUNK);
    CHECK(inq_drpk_decompress_stream(bad_tail, sizeof bad_tail, out, 0u, NULL) == INQ_VFS_ERR_BAD_CHUNK);
    CHECK(inq_drpk_decompress_stream(mixed, sizeof mixed, out, 16u, NULL) == INQ_VFS_ERR_SIZE_MISMATCH);
    CHECK(inq_drpk_decompress_stream(mixed, sizeof mixed, out, 18u, NULL) == INQ_VFS_ERR_SIZE_MISMATCH);

    /* 2. Path normalizer & traversal rejection */
    char pbuf[INQ_VFS_PATH_MAX];
    CHECK(inq_vfs_normalize_path("DATA\\Sub\\File.TXT", pbuf, sizeof pbuf) == INQ_VFS_OK);
    CHECK(strcmp(pbuf, "data/sub/file.txt") == 0);
    static const char *const bad_paths[] = {
        "", "/abs", "\\abs", "a/../b", "../x", "a/./b", "a//b", "C:foo", "trail/", "a\x01b"
    };
    for (size_t i = 0u; i < sizeof bad_paths / sizeof bad_paths[0]; ++i) {
        CHECK(inq_vfs_normalize_path(bad_paths[i], pbuf, sizeof pbuf) == INQ_VFS_ERR_BAD_PATH);
    }

    /* 3. Synthetic DRPK archives, overlay precedence, selective mounting & malformed files */
    const char *env_tmp = getenv("TMPDIR");
    const char *tmp_base = NULL;
    char cwd_buf[512];
    if (env_tmp && *env_tmp && !is_disallowed_tmp(env_tmp) && is_writable_dir(env_tmp)) {
        tmp_base = env_tmp;
    } else if (is_writable_dir("/srv/storage/tmp")) {
        tmp_base = "/srv/storage/tmp";
    } else if (getcwd(cwd_buf, sizeof cwd_buf) &&
               !is_disallowed_tmp(cwd_buf) && is_writable_dir(cwd_buf)) {
        tmp_base = cwd_buf;
    } else if (is_writable_dir("/var/tmp")) {
        tmp_base = "/var/tmp";
    }
    CHECK(tmp_base != NULL);
    char work_dir[512];
    int wn = snprintf(work_dir, sizeof work_dir, "%s/inq-vfs-test-%ld",
                      tmp_base, (long)getpid());
    if (wn < 0 || (size_t)wn >= sizeof work_dir) {
        CHECK(is_writable_dir("/srv/storage/tmp"));
        wn = snprintf(work_dir, sizeof work_dir, "/srv/storage/tmp/inq-vfs-test-%ld",
                      (long)getpid());
        CHECK(wn > 0 && (size_t)wn < sizeof work_dir);
    }
    CHECK(mkdir(work_dir, 0755) == 0);

    char paths[9][640];
    static const char *const arc_names[8] = {
        "01_data.dat", "01_frames_pal.dat", "01_frames_pri.dat", "01_img_a1.dat",
        "01_img_a2.dat", "01_audio_ui.dat", "01_video.dat", "02_patch.dat"
    };
    for (size_t i = 0u; i < 8u; ++i) {
        wn = snprintf(paths[i], sizeof paths[i], "%s/%s", work_dir, arc_names[i]);
        CHECK(wn > 0 && (size_t)wn < sizeof paths[i]);
    }
    wn = snprintf(paths[8], sizeof paths[8], "%s/bad.dat", work_dir);
    CHECK(wn > 0 && (size_t)wn < sizeof paths[8]);

    static const uint8_t d0[] = "base-main";
    static const uint8_t d1[] = "empty-and-root";
    static const uint8_t p_pal[] = "pal-spr";
    static const uint8_t p_pri[] = "pri-spr";
    static const uint8_t p_a1[] = "act1-bg";
    static const uint8_t p_a2[] = "act2-bg";
    static const uint8_t p_aud[] = "click";
    static const uint8_t p_vid[] = "intro";
    static const uint8_t p_patch[] = "patched-main";

    const struct synth_file f_data[] = {
        { "Data", "Main.txt", d0, sizeof d0 - 1u },
        { "", "Empty.bin", NULL, 0u },
        { "", "Root.txt", d1, sizeof d1 - 1u }
    };
    const struct synth_file f_pal[] = { { "anim", "pal.ani", p_pal, sizeof p_pal - 1u } };
    const struct synth_file f_pri[] = { { "anim", "pri.ani", p_pri, sizeof p_pri - 1u } };
    const struct synth_file f_a1[] = { { "img", "a1.tga", p_a1, sizeof p_a1 - 1u } };
    const struct synth_file f_a2[] = { { "img", "a2.tga", p_a2, sizeof p_a2 - 1u } };
    const struct synth_file f_aud[] = { { "audio", "ui.wav", p_aud, sizeof p_aud - 1u } };
    const struct synth_file f_vid[] = { { "", "intro.wmv", p_vid, sizeof p_vid - 1u } };
    const struct synth_file f_patch[] = { { "DATA", "main.TXT", p_patch, sizeof p_patch - 1u } };

    CHECK(write_synth_drpk(paths[0], f_data, 3u));
    CHECK(write_synth_drpk(paths[1], f_pal, 1u));
    CHECK(write_synth_drpk(paths[2], f_pri, 1u));
    CHECK(write_synth_drpk(paths[3], f_a1, 1u));
    CHECK(write_synth_drpk(paths[4], f_a2, 1u));
    CHECK(write_synth_drpk(paths[5], f_aud, 1u));
    CHECK(write_synth_drpk(paths[6], f_vid, 1u));
    CHECK(write_synth_drpk(paths[7], f_patch, 1u));

    struct inq_vfs *vfs = inq_vfs_create();
    CHECK(vfs != NULL);
    CHECK(inq_vfs_mount_gamedata(vfs, work_dir, NULL) == INQ_VFS_OK);
    CHECK(inq_vfs_archive_count(vfs) == 8u);
    CHECK(inq_vfs_archive(vfs, 0u) != NULL);
    CHECK(inq_vfs_archive(vfs, 8u) == NULL);
    CHECK(inq_vfs_override_count(vfs) == 1u);
    CHECK(inq_vfs_file_count(vfs) == 9u);

    uint8_t *rd = NULL;
    size_t rlen = 0u;
    CHECK(inq_vfs_read_alloc(vfs, "DATA\\MAIN.TXT", &rd, &rlen) == INQ_VFS_OK);
    CHECK(rlen == sizeof p_patch - 1u && memcmp(rd, p_patch, rlen) == 0);
    struct inq_hash64 dhash;
    inq_hash64_init(&dhash);
    inq_hash64_bytes(&dhash, rd, rlen);
    free(rd);

    CHECK(inq_vfs_read_alloc(vfs, "empty.bin", &rd, &rlen) == INQ_VFS_OK && rlen == 0u);
    free(rd);
    CHECK(inq_vfs_exists(vfs, "root.txt"));
    CHECK(!inq_vfs_exists(vfs, "../root.txt"));

    /* Selective class/act/media mounting */
    struct inq_vfs *sel = inq_vfs_create();
    CHECK(sel != NULL);
    struct inq_vfs_mount_opts opts;
    inq_vfs_mount_opts_default(&opts);
    opts.class_mask = INQ_VFS_CLASS_PALADIN;
    opts.act_mask = INQ_VFS_ACT_1;
    opts.include_audio = false;
    opts.include_video = false;
    CHECK(inq_vfs_mount_gamedata(sel, work_dir, &opts) == INQ_VFS_OK);
    CHECK(inq_vfs_archive_count(sel) == 4u);
    CHECK(inq_vfs_exists(sel, "anim/pal.ani"));
    CHECK(!inq_vfs_exists(sel, "anim/pri.ani"));
    CHECK(inq_vfs_exists(sel, "img/a1.tga"));
    CHECK(!inq_vfs_exists(sel, "img/a2.tga"));
    CHECK(!inq_vfs_exists(sel, "audio/ui.wav"));
    CHECK(!inq_vfs_exists(sel, "intro.wmv"));
    inq_vfs_destroy(sel);

    /* Malformed archive rejections + atomic rollback */
    struct inq_drpk *bad_arc = NULL;
    static const uint8_t tiny_bad[8] = { 'D', 'R', 'P', 'K', 0, 0, 0, 0 };
    CHECK(write_raw_blob(paths[8], tiny_bad, sizeof tiny_bad));
    CHECK(inq_drpk_open(paths[8], &bad_arc) == INQ_VFS_ERR_BAD_HEADER);
    static const uint8_t wrong_magic[24] = { 'N', 'O', 'P', 'E', 0u };
    CHECK(write_raw_blob(paths[8], wrong_magic, sizeof wrong_magic));
    CHECK(inq_drpk_open(paths[8], &bad_arc) == INQ_VFS_ERR_BAD_MAGIC);

    /* Pre-allocation header budget guards */
    CHECK(write_header_footer_only(paths[8], 500001u, 16u, 16u, 0u));
    CHECK(inq_drpk_open(paths[8], &bad_arc) == INQ_VFS_ERR_TOO_LARGE);
    CHECK(inq_vfs_mount_archive(vfs, paths[8]) == INQ_VFS_ERR_TOO_LARGE);
    CHECK(write_header_footer_only(paths[8], 1u, (16u * 1024u * 1024u) + 1u, 16u, 0u));
    CHECK(inq_drpk_open(paths[8], &bad_arc) == INQ_VFS_ERR_TOO_LARGE);
    CHECK(write_header_footer_only(paths[8], 500000u, 15u * 1024u * 1024u,
                                   16u * 1024u * 1024u, 0u));
    CHECK(inq_drpk_open(paths[8], &bad_arc) == INQ_VFS_ERR_TOO_LARGE);
    CHECK(inq_vfs_mount_archive(vfs, paths[8]) == INQ_VFS_ERR_TOO_LARGE);
    CHECK(write_header_footer_only(paths[8], 499999u, 16u, 16u, 0u));
    CHECK(inq_vfs_mount_archive(vfs, paths[8]) == INQ_VFS_ERR_TOO_LARGE);

    CHECK(write_overlap_drpk(paths[8]));
    CHECK(inq_drpk_open(paths[8], &bad_arc) == INQ_VFS_ERR_BAD_INDEX);
    CHECK(inq_vfs_mount_archive(vfs, paths[8]) == INQ_VFS_ERR_BAD_INDEX);

    const struct synth_file f_trav[] = { { "../escape", "bad.txt", d0, sizeof d0 - 1u } };
    CHECK(write_synth_drpk(paths[8], f_trav, 1u));
    CHECK(inq_drpk_open(paths[8], &bad_arc) == INQ_VFS_ERR_BAD_PATH);
    CHECK(inq_vfs_mount_archive(vfs, paths[8]) == INQ_VFS_ERR_BAD_PATH);
    CHECK(inq_vfs_archive_count(vfs) == 8u);

    /* Non-regular file (FIFO) rejected without blocking, and oversized path rejected cleanly */
    char fifo_path[640];
    wn = snprintf(fifo_path, sizeof fifo_path, "%s/pipe.dat", work_dir);
    CHECK(wn > 0 && (size_t)wn < sizeof fifo_path);
    CHECK(mkfifo(fifo_path, 0600) == 0);
    CHECK(inq_drpk_open(fifo_path, &bad_arc) == INQ_VFS_ERR_IO);
    unlink(fifo_path);

    char long_name[INQ_VFS_PATH_MAX + 32u];
    memset(long_name, 'a', sizeof long_name - 5u);
    memcpy(long_name + sizeof long_name - 5u, ".bin", 5u);
    const struct synth_file f_long[] = {
        { "longdir", long_name, d0, sizeof d0 - 1u },
        { "longdir", long_name, d0, sizeof d0 - 1u }
    };
    CHECK(write_synth_drpk(paths[8], f_long, 2u));
    CHECK(inq_drpk_open(paths[8], &bad_arc) == INQ_VFS_ERR_BAD_PATH);

    /* Inconsistent footer max_uncompressed and entry first_chunk_len */
    const struct synth_file f_one[] = { { "d", "a.bin", d0, sizeof d0 - 1u } };
    CHECK(write_synth_drpk(paths[8], f_one, 1u));
    CHECK(xor_byte_at(paths[8], -4L, (uint8_t)(sizeof d0 - 1u))); /* lower footer max_uncomp to 0 */
    CHECK(inq_drpk_open(paths[8], &bad_arc) == INQ_VFS_ERR_BAD_INDEX);

    CHECK(write_synth_drpk(paths[8], f_one, 1u));
    /* entry(24)+dir(2)+name(6)+footer(16)=48 -> compressed_size=14 at -36, first_chunk_len=10 at -28 */
    CHECK(xor_byte_at(paths[8], -36L, (uint8_t)(sizeof d0 + 4u))); /* compressed_size 14 -> 0 while uncompressed_size=9 */
    CHECK(xor_byte_at(paths[8], -28L, (uint8_t)(sizeof d0)));      /* first_chunk_len 10 -> 0 strictly */
    CHECK(inq_drpk_open(paths[8], &bad_arc) == INQ_VFS_ERR_BAD_INDEX);
    CHECK(inq_vfs_mount_archive(vfs, paths[8]) == INQ_VFS_ERR_BAD_INDEX);

    CHECK(write_synth_drpk(paths[8], f_one, 1u));
    CHECK(xor_byte_at(paths[8], -28L, 10u ^ 13u));
    CHECK(inq_drpk_open(paths[8], &bad_arc) == INQ_VFS_ERR_BAD_INDEX);

    CHECK(write_synth_drpk(paths[8], f_one, 1u));
    /* entry(24)+dir("d\0"=2)+name("a.bin\0"=6)+footer(16)=48 -> first_chunk_len at -48 + 20 = -28 */
    CHECK(xor_byte_at(paths[8], -28L, 0x01u));
    CHECK(inq_drpk_open(paths[8], &bad_arc) == INQ_VFS_OK);
    CHECK(inq_drpk_read_entry(bad_arc, 0u, &rd, &rlen, NULL) == INQ_VFS_ERR_BAD_CHUNK);
    inq_drpk_close(bad_arc);

    CHECK(write_synth_drpk(paths[8], f_one, 1u));
    /* total=68, initial chunk flag at offset 8 (-60 from EOF): corrupt flag 0x80 -> 0xA0 */
    CHECK(xor_byte_at(paths[8], -60L, 0x20u));
    CHECK(inq_drpk_open(paths[8], &bad_arc) == INQ_VFS_OK);
    CHECK(inq_drpk_read_entry(bad_arc, 0u, &rd, &rlen, NULL) == INQ_VFS_ERR_BAD_CHUNK);
    inq_drpk_close(bad_arc);

    /* Deterministic tie-breaker for case-differing archive filenames + broken .dat failure */
    char tie_dir[640], tie_upper[700], tie_lower[700];
    wn = snprintf(tie_dir, sizeof tie_dir, "%s/tie", work_dir);
    CHECK(wn > 0 && (size_t)wn < sizeof tie_dir);
    CHECK(mkdir(tie_dir, 0755) == 0);
    wn = snprintf(tie_upper, sizeof tie_upper, "%s/A_CASE.dat", tie_dir);
    CHECK(wn > 0 && (size_t)wn < sizeof tie_upper);
    wn = snprintf(tie_lower, sizeof tie_lower, "%s/a_case.dat", tie_dir);
    CHECK(wn > 0 && (size_t)wn < sizeof tie_lower);
    static const uint8_t v_up[] = "upper";
    static const uint8_t v_lo[] = "lower";
    const struct synth_file f_tu[] = { { "x", "k.txt", v_up, sizeof v_up - 1u } };
    const struct synth_file f_tl[] = { { "x", "k.txt", v_lo, sizeof v_lo - 1u } };
    CHECK(write_synth_drpk(tie_upper, f_tu, 1u));
    struct stat st_case;
    bool case_sensitive_fs = (lstat(tie_lower, &st_case) != 0 && errno == ENOENT);
    if (case_sensitive_fs) {
        CHECK(write_synth_drpk(tie_lower, f_tl, 1u));
        struct inq_vfs *tvfs = inq_vfs_create();
        CHECK(tvfs != NULL && inq_vfs_mount_gamedata(tvfs, tie_dir, NULL) == INQ_VFS_OK);
        CHECK(inq_vfs_archive_count(tvfs) == 2u);
        CHECK(inq_vfs_read_alloc(tvfs, "x/k.txt", &rd, &rlen) == INQ_VFS_OK);
        CHECK(rlen == sizeof v_lo - 1u && memcmp(rd, v_lo, rlen) == 0);
        free(rd);
        inq_vfs_destroy(tvfs);
        unlink(tie_lower);
    }
    unlink(tie_upper);
    char tie_01[700], tie_00[700];
    wn = snprintf(tie_01, sizeof tie_01, "%s/01_base.dat", tie_dir);
    CHECK(wn > 0 && (size_t)wn < sizeof tie_01);
    wn = snprintf(tie_00, sizeof tie_00, "%s/00_addon.dat", tie_dir);
    CHECK(wn > 0 && (size_t)wn < sizeof tie_00);
    CHECK(write_synth_drpk(tie_01, f_tu, 1u));
    CHECK(write_synth_drpk(tie_00, f_tl, 1u));
    struct inq_vfs *tier_vfs = inq_vfs_create();
    CHECK(tier_vfs != NULL && inq_vfs_mount_gamedata(tier_vfs, tie_dir, NULL) == INQ_VFS_OK);
    CHECK(inq_vfs_read_alloc(tier_vfs, "x/k.txt", &rd, &rlen) == INQ_VFS_OK);
    CHECK(rlen == sizeof v_lo - 1u && memcmp(rd, v_lo, rlen) == 0);
    free(rd);
    inq_vfs_destroy(tier_vfs);
    unlink(tie_00);
    unlink(tie_01);
    /* Each successive localized archive must override the previous tier. */
    static const char *const tier_names[] = {
        "01_local.dat", "02_patch.dat", "03_cz.dat", "03_czpatch.dat"
    };
    static const uint8_t tier_values[][8] = { "base", "patch", "czech", "czpatch" };
    char tier_paths[4][700];
    for (size_t i = 0u; i < 4u; ++i) {
        wn = snprintf(tier_paths[i], sizeof tier_paths[i], "%s/%s", tie_dir, tier_names[i]);
        CHECK(wn > 0 && (size_t)wn < sizeof tier_paths[i]);
        const struct synth_file tier_file[] = {
            { "x", "k.txt", tier_values[i], strlen((const char *)tier_values[i]) }
        };
        CHECK(write_synth_drpk(tier_paths[i], tier_file, 1u));
    }
    for (size_t count = 4u; count > 0u; --count) {
        tier_vfs = inq_vfs_create();
        CHECK(tier_vfs != NULL && inq_vfs_mount_gamedata(tier_vfs, tie_dir, NULL) == INQ_VFS_OK);
        CHECK(inq_vfs_read_alloc(tier_vfs, "x/k.txt", &rd, &rlen) == INQ_VFS_OK);
        CHECK(rlen == strlen((const char *)tier_values[count - 1u]) &&
              memcmp(rd, tier_values[count - 1u], rlen) == 0);
        free(rd);
        inq_vfs_destroy(tier_vfs);
        CHECK(unlink(tier_paths[count - 1u]) == 0);
    }
    char bad_link[700];
    wn = snprintf(bad_link, sizeof bad_link, "%s/02_patch.dat", tie_dir);
    CHECK(wn > 0 && (size_t)wn < sizeof bad_link);
    CHECK(symlink("/nonexistent-inquisitor-target", bad_link) == 0);
    struct inq_vfs *lvfs = inq_vfs_create();
    CHECK(lvfs != NULL && inq_vfs_mount_gamedata(lvfs, tie_dir, NULL) == INQ_VFS_ERR_IO);
    CHECK(unlink(bad_link) == 0);

    char relative_target[640];
    wn = snprintf(relative_target, sizeof relative_target, "../%s", arc_names[0]);
    CHECK(wn > 0 && (size_t)wn < sizeof relative_target);
    CHECK(symlink(paths[0][0] == '/' ? paths[0] : relative_target, bad_link) == 0);
    struct stat target_st;
    CHECK(stat(bad_link, &target_st) == 0 && S_ISREG(target_st.st_mode));
    CHECK(inq_vfs_mount_gamedata(lvfs, tie_dir, NULL) == INQ_VFS_ERR_IO);
    CHECK(unlink(bad_link) == 0);
    inq_vfs_destroy(lvfs);

    const uint8_t save_payload[] = "save-payload";
    wn = snprintf(bad_link, sizeof(bad_link), "%s/save_ok.dat", tie_dir);
    CHECK(wn >= 0 && (size_t)wn < sizeof(bad_link));
    CHECK(write_root_only_drpk(bad_link, "root_entry.bin", save_payload,
                               sizeof(save_payload) - 1u, UINT32_MAX));
    CHECK(inq_drpk_open(bad_link, &bad_arc) == INQ_VFS_OK);
    CHECK(inq_drpk_entry_count(bad_arc) == 1u);
    char root_path[INQ_VFS_PATH_MAX];
    CHECK(inq_drpk_entry_path(bad_arc, 0u, root_path, sizeof(root_path)) == INQ_VFS_OK);
    CHECK(strcmp(root_path, "root_entry.bin") == 0);
    CHECK(inq_drpk_read_entry(bad_arc, 0u, &rd, &rlen, NULL) == INQ_VFS_OK);
    CHECK(rlen == sizeof(save_payload) - 1u);
    CHECK(memcmp(rd, save_payload, rlen) == 0);
    free(rd);
    rd = NULL;
    inq_drpk_close(bad_arc);
    bad_arc = NULL;
    CHECK(unlink(bad_link) == 0);

    wn = snprintf(bad_link, sizeof(bad_link), "%s/save_bad.dat", tie_dir);
    CHECK(wn >= 0 && (size_t)wn < sizeof(bad_link));
    CHECK(write_root_only_drpk(bad_link, "root_entry.bin", save_payload,
                               sizeof(save_payload) - 1u, 1u));
    CHECK(inq_drpk_open(bad_link, &bad_arc) == INQ_VFS_ERR_BAD_INDEX);
    CHECK(unlink(bad_link) == 0);
    rmdir(tie_dir);

    printf("VFS_DIGEST=0x%016" PRIx64 " files=%zu overrides=%zu\n",
           inq_hash64_finish(&dhash), inq_vfs_file_count(vfs), inq_vfs_override_count(vfs));

    inq_vfs_destroy(vfs);
    for (size_t i = 0u; i < 9u; ++i) unlink(paths[i]);
    rmdir(work_dir);
    return 0;
}
