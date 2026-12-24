/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/core.h"
#include "fmt/fmt_anim2.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "%d: %s\n", __LINE__, #cond); return 1; } } while (0)
#define U32(value) inq_hash64_u32_le(h, (uint32_t)(value))
#define ERR(call, expected) do { enum inq_fmt_err e = (call); CHECK(e == (expected)); U32(e); } while (0)
#define BYTES(actual, expected) do { CHECK(memcmp(actual, expected, sizeof(expected)) == 0); \
    inq_hash64_bytes(h, actual, sizeof(expected)); } while (0)
#define STR(actual, expected) do { CHECK(strcmp(actual, expected) == 0); \
    inq_hash64_bytes(h, actual, sizeof(expected)); } while (0)

enum { CHAR_TAIL = 192 + 56 + 4 * 4 + 8, EMPTY_ANIM = 49 };

static void put32(uint8_t *dst, uint32_t value)
{
    for (unsigned i = 0; i < 4; ++i)
        dst[i] = (uint8_t)(value >> (8 * i));
}

static int test_lp2(struct inq_hash64 *h)
{
    enum { FIRST = 14, FRAME = 28, FINAL = FIRST + 4 + FRAME + 8 };
    static const uint8_t pixels[] = {255, 0, 0, 255, 0, 255, 0, 255};
    static const uint8_t depths[] = {0x11, 0x22};
    static const uint8_t z_lit[] = {0x55, 0x00};
    uint8_t tail[42] = {12, [4] = 11, [9] = 1, [25] = 93, [30] = 1};
    put32(tail + 13, 0x11223344u);
    put32(tail + 17, 0x55667788u);
    put32(tail + 34, 10u);
    put32(tail + 38, 20u);
    uint8_t equip[FINAL + 4 + FRAME + sizeof(tail)] = {0x12, [5] = 0xf5, 0x19, [10] = 4};
    uint8_t sentinel[FINAL + 4 + sizeof(tail)], rgba[8], z[2];
    struct inq_lp2 lp;
    put32(equip + 1, FINAL + 4 + FRAME - 5);
    put32(equip + FIRST, FRAME);
    uint8_t *frame = equip + FIRST + 4;
    frame[8] = 2; frame[12] = 1; frame[16] = 5;
    memcpy(frame + 20, "\x01\x00\xfc\xe0\x83\x01\x11\x22", 8);
    put32(equip + FINAL, UINT32_MAX);
    memcpy(equip + FINAL + 4, frame, FRAME);
    memcpy(equip + FINAL + 4 + FRAME, tail, sizeof(tail));
    ERR(inq_lp2_parse(equip, sizeof(equip), false, &lp), INQ_FMT_OK);
    CHECK(lp.frame_count == 4 && lp.frames[1].empty && lp.frames[2].empty);
    CHECK(lp.frames[3].implicit_to_tail && !lp.frames[3].empty);
    CHECK(lp.frames[0].w == 2 && lp.frames[0].h == 1 && !lp.frames[0].z_area_mismatch);
    CHECK(lp.equip.layer_id == 12 && lp.equip.kind == 11 && lp.equip.tag == 93);
    CHECK(lp.equip.cnt_a == 1 && lp.equip.cnt_b == 0 && lp.equip.cnt_c == 1);
    CHECK(lp.equip.list_a && lp.equip.list_c);
    CHECK(lp.equip.list_a[0].a == 0x11223344u && lp.equip.list_a[0].b == 0x55667788u);
    CHECK(lp.equip.list_c[0].a == 10u && lp.equip.list_c[0].b == 20u);
    U32(lp.frame_count); U32(lp.frames[3].implicit_to_tail); U32(lp.equip.layer_id);
    U32(lp.equip.kind); U32(lp.equip.tag); U32(lp.equip.cnt_a); U32(lp.equip.cnt_b); U32(lp.equip.cnt_c);
    U32(lp.equip.list_a[0].a); U32(lp.equip.list_a[0].b);
    U32(lp.equip.list_c[0].a); U32(lp.equip.list_c[0].b);
    for (uint32_t i = 0; i < 4; i += 3) {
        ERR(inq_lp2_decode_frame_rgba(equip, sizeof(equip), &lp, i, rgba, sizeof(rgba),
                                     z, sizeof(z)), INQ_FMT_OK);
        BYTES(rgba, pixels); BYTES(z, depths);
    }
    ERR(inq_lp2_decode_frame_rgba(equip, sizeof(equip), &lp, 0, rgba, 7, NULL, 0),
        INQ_FMT_ERR_INVALID_ARG);
    inq_lp2_free(&lp);
    put32(equip + FINAL + 4 + FRAME + 9, INQ_LP2_MAX_TAIL_PAIRS + 1);
    CHECK(inq_lp2_parse(equip, sizeof(equip), false, &lp) == INQ_FMT_ERR_OVERFLOW);
    put32(equip + FINAL + 4 + FRAME + 9, 1);
    memcpy(sentinel, equip, FINAL);
    put32(sentinel + 1, FINAL + 4 - 5);
    put32(sentinel + FINAL, UINT32_MAX - 1);
    memcpy(sentinel + FINAL + 4, tail, sizeof(tail));
    sentinel[FIRST + 4 + 22] = 0x7c;
    ERR(inq_lp2_parse(sentinel, sizeof(sentinel), false, &lp), INQ_FMT_OK);
    CHECK(lp.frames[3].empty && lp.frames[3].eof_sentinel);
    U32(lp.frames[3].eof_sentinel);
    enum inq_fmt_err decode_err = inq_lp2_decode_frame_rgba(
        sentinel, sizeof(sentinel), &lp, 0, rgba, sizeof(rgba), NULL, 0);
    inq_lp2_free(&lp);
    CHECK(decode_err == INQ_FMT_OK);
    CHECK(rgba[0] == 255 && rgba[1] == 0 && rgba[2] == 0 && rgba[3] == 0);
    uint8_t corrupt_tail[sizeof(sentinel)];
    memcpy(corrupt_tail, sentinel, sizeof(sentinel));
    corrupt_tail[FINAL + 4 + 4] = 12;
    ERR(inq_lp2_parse(corrupt_tail, sizeof(corrupt_tail), false, &lp), INQ_FMT_ERR_BAD_DATA);
    corrupt_tail[FINAL + 4 + 4] = 11;
    corrupt_tail[FINAL + 4 + 25] = 94;
    ERR(inq_lp2_parse(corrupt_tail, sizeof(corrupt_tail), false, &lp), INQ_FMT_ERR_BAD_DATA);

    put32(sentinel + FINAL - 4, UINT32_MAX - 1);
    ERR(inq_lp2_parse(sentinel, sizeof(sentinel), false, &lp), INQ_FMT_ERR_BAD_DATA);

    uint8_t z3[sizeof(equip) + 1], z3_out[3];
    static const uint8_t depths3[] = {0x11, 0x22, 0x33};
    memcpy(z3, equip, sizeof(equip));
    z3[FINAL + 4 + 25] = 0x02;
    z3[FINAL + 4 + 26] = 0x11;
    z3[FINAL + 4 + 27] = 0x22;
    z3[FINAL + 4 + 28] = 0x33;
    put32(z3 + 1, FINAL + 4 + FRAME + 1 - 5);
    memcpy(z3 + FINAL + 4 + FRAME + 1, tail, sizeof(tail));
    ERR(inq_lp2_parse(z3, sizeof(z3), false, &lp), INQ_FMT_OK);
    CHECK(lp.frames[3].z_area_mismatch && lp.frames[3].z_pixel_count == 3);
    ERR(inq_lp2_decode_frame_rgba(z3, sizeof(z3), &lp, 3, rgba, sizeof(rgba),
                                 z, sizeof(z)), INQ_FMT_ERR_INVALID_ARG);
    ERR(inq_lp2_decode_frame_rgba(z3, sizeof(z3), &lp, 3, rgba, sizeof(rgba),
                                 z3_out, sizeof(z3_out)), INQ_FMT_OK);
    BYTES(z3_out, depths3);
    ERR(inq_lp2_decode_frame_rgba(z3, sizeof(z3), &lp, 3, rgba, sizeof(rgba),
                                 NULL, 0), INQ_FMT_OK);
    inq_lp2_free(&lp);

    /* Shorten the final payload to a single literal Z sample. */
    equip[FINAL + 4 + 25] = 0x00; equip[FINAL + 4 + 26] = 0x55;
    put32(equip + 1, FINAL + 4 + FRAME - 1 - 5);
    memcpy(equip + FINAL + 4 + FRAME - 1, tail, sizeof(tail));
    ERR(inq_lp2_parse(equip, sizeof(equip) - 1, false, &lp), INQ_FMT_OK);
    CHECK(lp.frames[3].z_area_mismatch && lp.frames[3].z_pixel_count == 1 && lp.frames[3].z_len == 2);
    U32(lp.frames[3].z_area_mismatch); U32(lp.frames[3].z_pixel_count);
    ERR(inq_lp2_decode_frame_rgba(equip, sizeof(equip) - 1, &lp, 3, rgba, sizeof(rgba),
                                 z, sizeof(z)), INQ_FMT_OK);
    BYTES(rgba, pixels); BYTES(z, z_lit);
    inq_lp2_free(&lp);
    uint8_t no_z[sizeof(equip) - 3];
    memcpy(no_z, equip, FINAL + 4 + FRAME - 3);
    put32(no_z + 1, FINAL + 4 + FRAME - 3 - 5);
    memcpy(no_z + FINAL + 4 + FRAME - 3, tail, sizeof(tail));
    ERR(inq_lp2_parse(no_z, sizeof(no_z), false, &lp), INQ_FMT_ERR_BAD_DATA);
    ERR(inq_lp2_parse(equip, sizeof(equip) - 2, false, &lp), INQ_FMT_ERR_TRUNCATED);
    equip[0] = 0;
    ERR(inq_lp2_parse(equip, sizeof(equip) - 1, false, &lp), INQ_FMT_ERR_BAD_MAGIC);
    equip[0] = 0x12; equip[5] = 0;
    ERR(inq_lp2_parse(equip, sizeof(equip) - 1, false, &lp), INQ_FMT_ERR_UNSUPPORTED);
    equip[5] = 0xf5; put32(frame + 8, INQ_LP2_MAX_DIM + 1u);
    ERR(inq_lp2_parse(equip, sizeof(equip) - 1, false, &lp), INQ_FMT_ERR_OVERFLOW);

    enum { BIG_COUNT = 4, RLE_LEN = 32768, BIG_FRAME = 20 + 2 * RLE_LEN,
           BIG_TAIL = FIRST + BIG_COUNT * (4 + BIG_FRAME) };
    static const uint8_t empty_tail[26] = {[4] = 11, [17] = 93};
    size_t big_len = BIG_TAIL + sizeof(empty_tail);
    uint8_t *big = calloc(1, big_len);
    CHECK(big != NULL);
    big[0] = 0x12;
    put32(big + 1, BIG_TAIL - 5);
    put32(big + 5, 6645);
    put32(big + 10, BIG_COUNT);
    for (size_t i = 0; i < BIG_COUNT; ++i) {
        uint8_t *record = big + FIRST + i * (4 + BIG_FRAME);
        put32(record, BIG_FRAME);
        put32(record + 12, 4096);
        put32(record + 16, 1024);
        put32(record + 20, RLE_LEN);
        memset(record + 24, 0xff, 2 * RLE_LEN);
    }
    memcpy(big + BIG_TAIL, empty_tail, sizeof(empty_tail));
    enum inq_fmt_err big_err = inq_lp2_parse(big, big_len, false, &lp);
    free(big);
    ERR(big_err, INQ_FMT_ERR_OVERFLOW);

    enum { SLOT = 14 + 15, ANIM = SLOT + 1, REF = ANIM + 42, SLOT_END = REF + 25 };
    uint8_t base[SLOT_END + 7 + 95 + CHAR_TAIL + 1] = {
        0x12, 9, [5] = 0xf5, 0x19, [18] = 0xcf, 'C', 'H', 'A', 'R', 1, [27] = 14,
        [SLOT] = 1, 'A', 'N', 'I', 'M', 1, [ANIM + 38] = 1,
        [REF] = 2, [REF + 16] = 5
    };
    put32(base + SLOT_END + 1, 0x04049f00u);
    ERR(inq_lp2_parse(base, sizeof(base), true, &lp), INQ_FMT_OK);
    CHECK(lp.is_base_char && lp.base_slot_count == 96 && lp.base_slots[0].present);
    CHECK(lp.base_slots[0].frame_count == 1 && lp.base_slots[0].frames[0].ref_kind == 5);
    for (size_t i = 1; i < lp.base_slot_count; ++i)
        CHECK(!lp.base_slots[i].present);
    U32(lp.base_slot_count); U32(lp.base_slots[0].frames[0].ref_kind);
    uint32_t counts[7] = {[5] = 1};
    ERR(inq_lp2_validate_base_refs(&lp, counts), INQ_FMT_OK);
    counts[5] = 0;
    ERR(inq_lp2_validate_base_refs(&lp, counts), INQ_FMT_ERR_BAD_DATA);
    inq_lp2_free(&lp);
    base[REF + 13] = 2;
    ERR(inq_lp2_parse(base, sizeof(base), true, &lp), INQ_FMT_OK);
    counts[5] = 2;
    ERR(inq_lp2_validate_base_refs(&lp, counts), INQ_FMT_ERR_BAD_DATA);
    counts[5] = 3;
    ERR(inq_lp2_validate_base_refs(&lp, counts), INQ_FMT_OK);
    inq_lp2_free(&lp);
    base[REF + 13] = 0;
    base[REF + 14] = 2;
    ERR(inq_lp2_parse(base, sizeof(base), true, &lp), INQ_FMT_ERR_BAD_DATA);
    base[REF + 13] = 0;
    base[REF + 14] = 0;
    put32(base + REF + 17, INQ_LP2_MAX_DIM + 1u);
    ERR(inq_lp2_parse(base, sizeof(base), true, &lp), INQ_FMT_ERR_OVERFLOW);
    put32(base + REF + 17, 2049u);
    put32(base + REF + 21, 2049u);
    ERR(inq_lp2_parse(base, sizeof(base), true, &lp), INQ_FMT_ERR_OVERFLOW);
    return 0;
}

static int test_chr(struct inq_hash64 *h)
{
    enum { LAST_SLOT = 10 + 23, TAIL = LAST_SLOT + 1 + EMPTY_ANIM };
    uint8_t standard[TAIL + CHAR_TAIL] = {
        'C', 'H', 'A', 'R', [8] = 5, [LAST_SLOT] = 1, 'A', 'N', 'I', 'M'
    };
    struct inq_chr chr;
    for (uint8_t version = 0; version <= 1; ++version) {
        standard[LAST_SLOT + 5] = version;
        ERR(inq_chr_parse(standard, sizeof(standard), &chr), INQ_FMT_OK);
        CHECK(chr.kind == INQ_CHR_STANDARD && chr.arch == 5 && chr.slot_count == 24);
        CHECK(chr.active_count == 1 && chr.slots[23].present && chr.slots[23].ani.version == version);
        U32(chr.slot_count); U32(chr.active_count); U32(chr.slots[23].ani.version);
        inq_chr_free(&chr);
    }
    standard[TAIL + 64] = 1;
    ERR(inq_chr_parse(standard, sizeof(standard), &chr), INQ_FMT_ERR_BAD_DATA);
    standard[TAIL + 64] = 0;
    memset(standard + LAST_SLOT, 0, 1 + EMPTY_ANIM);
    put32(standard + 10 + 24 + 192, INQ_LP2_MAX_TAIL_PAIRS + 1);
    CHECK(inq_chr_parse(standard, 10 + 24 + CHAR_TAIL, &chr) == INQ_FMT_ERR_OVERFLOW);
    uint8_t projectile[10 + 360 + 32] = {'C', 'H', 'A', 'R', [8] = 8, [370] = 7};
    ERR(inq_chr_parse(projectile, sizeof(projectile), &chr), INQ_FMT_OK);
    CHECK(chr.kind == INQ_CHR_PROJ_ARCH8 && chr.slot_count == 360 && chr.active_count == 0);
    CHECK(chr.has_proj_trailer && chr.proj_trailer[0] == 7 && chr.proj_trailer[7] == 0);
    U32(chr.slot_count); U32(chr.has_proj_trailer); U32(chr.proj_trailer[0]);
    inq_chr_free(&chr);
    static const char path[] = "gfx/a.ani";
    for (size_t table = 18; table <= 22; table += 4) {
        uint8_t indexed[22 + 4 + 48 + 6 + sizeof(path) + 256] = {0};
        size_t slice = table + 4, sub = slice + 48, tail = sub + 6 + sizeof(path);
        memcpy(indexed, table == 18 ? "C002" : "C003", 4);
        put32(indexed + table - 4, (uint32_t)tail);
        put32(indexed + table, (uint32_t)slice);
        memcpy(indexed + slice, "A006", 4);
        put32(indexed + slice + 40, 1);
        put32(indexed + slice + 44, (uint32_t)sub);
        put32(indexed + sub + 2, (uint32_t)(sub + 6));
        memcpy(indexed + sub + 6, path, sizeof(path));
        memcpy(indexed + tail, "T004", 4);
        ERR(inq_chr_parse(indexed, tail + 256, &chr), INQ_FMT_OK);
        CHECK(chr.kind == INQ_CHR_OFFSET_INDEX && chr.slot_count == 1 && chr.active_count == 1);
        CHECK(chr.slots[0].present && chr.slots[0].path_count == 1 && chr.t004_count == 0);
        CHECK(chr.slots[0].ani.kind == INQ_ANI_KIND_A006 && chr.slots[0].ani.frame_count == 1);
        STR(chr.slots[0].paths[0], path); U32(chr.version_or_tag); U32(chr.slots[0].ani.frame_count);
        inq_chr_free(&chr);
        put32(indexed + tail + 4, INQ_LP2_MAX_TAIL_PAIRS + 1);
        CHECK(inq_chr_parse(indexed, tail + 256, &chr) == INQ_FMT_ERR_OVERFLOW);
    }

    enum { INDEX_TABLE = 18, INDEX_SLOTS = 5, SLOT_FRAMES = 3500 };
    const size_t slot_bytes = 44 + SLOT_FRAMES * (4 + 8);
    const size_t first_slot = INDEX_TABLE + INDEX_SLOTS * 4;
    const size_t tail = first_slot + INDEX_SLOTS * slot_bytes;
    uint8_t *indexed = calloc(tail + 256, 1);
    CHECK(indexed != NULL);
    memcpy(indexed, "C002", 4);
    put32(indexed + INDEX_TABLE - 4, (uint32_t)tail);
    memcpy(indexed + tail, "T004", 4);
    for (size_t i = 0; i < INDEX_SLOTS; ++i) {
        size_t slice = first_slot + i * slot_bytes;
        size_t table = slice + 44;
        size_t table_end = table + SLOT_FRAMES * 4;
        put32(indexed + INDEX_TABLE + i * 4, (uint32_t)slice);
        memcpy(indexed + slice, "A006", 4);
        put32(indexed + slice + 40, SLOT_FRAMES);
        for (size_t j = 0; j < SLOT_FRAMES; ++j) {
            size_t sub = table_end + j * 8;
            put32(indexed + table + j * 4, (uint32_t)sub);
            put32(indexed + sub + 2, (uint32_t)(sub + 6));
            memcpy(indexed + sub + 6, "a", sizeof("a"));
        }
    }
    enum inq_fmt_err status = inq_chr_parse(indexed, tail + 256, &chr);
    free(indexed);
    inq_chr_free(&chr);
    CHECK(status == INQ_FMT_ERR_OVERFLOW);
    return 0;
}

static int test_pro(struct inq_hash64 *h)
{
    enum { PHASE = 9 + 1 + EMPTY_ANIM + 4, PDC_HEADER = 24, PDC_TAIL = 14 };
    static const uint8_t phase[PHASE] = {[5] = 1, [10] = 'A', 'N', 'I', 'M', [PHASE - 4] = 7};
    uint8_t data[32 + 2 * PHASE + PDC_HEADER + PDC_TAIL] = {[28] = 2};
    size_t len = 32 + 2 * PHASE;
    struct inq_pro pro;
    memcpy(data + 32, phase, sizeof(phase));
    memcpy(data + 32 + PHASE, phase, sizeof(phase));
    ERR(inq_pro_parse(data, len, &pro), INQ_FMT_OK);
    CHECK(pro.phase_count == 2 && !pro.used_pdc14_fallback);
    for (size_t i = 0; i < pro.phase_count; ++i) {
        CHECK(pro.phases[i].entry_count == 1 && pro.phases[i].tail_u32 == 7);
        CHECK(pro.phases[i].entries[0].ani.frame_count == 0);
        U32(pro.phases[i].entry_count); U32(pro.phases[i].tail_u32);
    }
    inq_pro_free(&pro);
    ERR(inq_pro_parse(data, len - 1, &pro), INQ_FMT_ERR_TRUNCATED);
    data[28] = 0;
    ERR(inq_pro_parse(data, len, &pro), INQ_FMT_ERR_BAD_DATA);
    data[28] = 1;
    ERR(inq_pro_parse(data, len, &pro), INQ_FMT_ERR_BAD_DATA);
    data[28] = 3;
    ERR(inq_pro_parse(data, len, &pro), INQ_FMT_ERR_BAD_DATA);
    data[28] = INQ_PRO_MAX_PHASES + 1;
    ERR(inq_pro_parse(data, len, &pro), INQ_FMT_ERR_OVERFLOW);
    data[28] = 2; data[42] = 'X';
    ERR(inq_pro_parse(data, len, &pro), INQ_FMT_ERR_BAD_MAGIC);
    data[42] = 'A';
    uint8_t *pdc = data + 32 + PHASE - 4;
    pdc[-1] = 1;
    memset(pdc, 0, PDC_HEADER + PDC_TAIL + 4);
    pdc[PDC_HEADER + PDC_TAIL] = 9;
    /* A zero byte after the apparent short trailer makes ANIM consume only six bytes. */
    memcpy(data + 32 + PHASE + PDC_HEADER + PDC_TAIL, phase, sizeof(phase));
    ERR(inq_pro_parse(data, sizeof(data), &pro), INQ_FMT_OK);
    CHECK(pro.used_pdc14_fallback && pro.phases[0].entries[0].ani.has_pdc == 1);
    CHECK(pro.phases[0].tail_u32 == 9);
    CHECK(pro.phases[1].entry_count == 1 && pro.phases[1].tail_u32 == 7);
    U32(pro.used_pdc14_fallback); U32(pro.phases[0].entries[0].ani.has_pdc);
    U32(pro.phases[0].tail_u32);
    inq_pro_free(&pro);
    pdc[PDC_HEADER + 6] = 1;
    ERR(inq_pro_parse(data, sizeof(data), &pro), INQ_FMT_ERR_BAD_DATA);
    pdc[PDC_HEADER + 6] = 0;
    pdc[PDC_HEADER + 10] = 1;
    ERR(inq_pro_parse(data, sizeof(data), &pro), INQ_FMT_ERR_BAD_DATA);
    pdc[PDC_HEADER + 10] = 0;
    return 0;
}

static int test_xml_and_sway(struct inq_hash64 *h)
{
    static const char xml[] = "<version>1.1</version>"
        "<char approx=\"1\" name=\"c1\"><item approx=\"2\" name=\"i1\">"
        "<proj approx=\"3\" name=\"p1\"><move approx=\"1\" name=\"m1\" move=\"2\" "
        "sprite=\"s1\" dx=\"-4\" dy=\"7\"/></proj></item></char>"
        "<char name=\"c2\"><item name=\"i2\"><proj name=\"p2\">"
        "<move approx=\"4\" name=\"m2\" move=\"5\" sprite=\"s2\" dx=\"1\" dy=\"-2\"/>"
        "</proj></item></char>";
    uint8_t wide[2 * sizeof(xml)] = {0xff, 0xfe};
    struct inq_prj prj;
    for (size_t i = 0; i < sizeof(xml) - 1; ++i)
        wide[2 + 2 * i] = (uint8_t)xml[i];
    ERR(inq_prj_parse(wide, sizeof(wide), &prj), INQ_FMT_OK);
    CHECK(prj.version == 1 && prj.version_minor == 1);
    CHECK(prj.char_count == 2 && prj.item_count == 2 && prj.proj_count == 2 && prj.move_count == 2);
    CHECK(prj.chars[0].approx == 1 && prj.chars[0].parent_id == 0);
    CHECK(prj.items[0].approx == 2 && prj.items[0].parent_id == 1);
    CHECK(prj.projs[0].approx == 3 && prj.projs[0].parent_id == 1);
    CHECK(prj.items[1].parent_id == 2 && prj.projs[1].parent_id == 2);
    STR(prj.chars[0].name, "c1"); STR(prj.items[0].name, "i1"); STR(prj.projs[0].name, "p1");
    STR(prj.chars[1].name, "c2"); STR(prj.items[1].name, "i2"); STR(prj.projs[1].name, "p2");
    U32(prj.chars[0].approx); U32(prj.chars[0].parent_id);
    U32(prj.items[0].approx); U32(prj.items[0].parent_id);
    U32(prj.projs[0].approx); U32(prj.projs[0].parent_id);
    U32(prj.items[1].parent_id); U32(prj.projs[1].parent_id);
    const struct inq_prj_move *move = &prj.moves[0];
    CHECK(move->char_id == 1 && move->item_id == 1 && move->proj_id == 1);
    CHECK(move->approx == 1 && move->move_idx == 2 && move->dx == -4 && move->dy == 7);
    STR(move->name, "m1"); STR(move->sprite, "s1");
    U32(prj.version);
    U32(prj.version_minor);
    U32(prj.char_count); U32(prj.item_count); U32(prj.proj_count); U32(prj.move_count);
    U32(move->approx); U32(move->move_idx); U32(move->dx); U32(move->dy);
    U32(move->char_id); U32(move->item_id); U32(move->proj_id);
    move = &prj.moves[1];
    CHECK(move->char_id == 2 && move->item_id == 2 && move->proj_id == 2);
    CHECK(move->approx == 4 && move->move_idx == 5 && move->dx == 1 && move->dy == -2);
    STR(move->name, "m2"); STR(move->sprite, "s2");
    U32(move->approx); U32(move->move_idx); U32(move->dx); U32(move->dy);
    U32(move->char_id); U32(move->item_id); U32(move->proj_id);
    inq_prj_free(&prj);
    static const char version19[] = "<version>1.9</version>";
    uint8_t ver19[2 * sizeof(version19)] = {0xff, 0xfe};
    for (size_t i = 0; i < sizeof(version19) - 1; ++i)
        ver19[2 + 2 * i] = (uint8_t)version19[i];
    ERR(inq_prj_parse(ver19, sizeof(ver19), &prj), INQ_FMT_OK);
    CHECK(prj.version == 1 && prj.version_minor == 9 && prj.char_count == 0);
    inq_prj_free(&prj);
    static const char prj_utf16le[] =
        "<?xml version=\"1.0\" encoding=\"UTF-16LE\"?><version>1.0</version>";
    for (size_t i = 0; i < sizeof(prj_utf16le) - 1; ++i)
        wide[2 + 2 * i] = (uint8_t)prj_utf16le[i];
    ERR(inq_prj_parse(wide, 2 * sizeof(prj_utf16le), &prj), INQ_FMT_OK);
    inq_prj_free(&prj);
    static const char prj_whitespace[] = "<version>1.0</version><char><item><proj>"
        "<move name=\"m\t1\n2\" sprite=\"s\r\n1\" dx=\"1\" dy=\"2\"/>"
        "</proj></item></char>";
    for (size_t i = 0; i < sizeof(prj_whitespace) - 1; ++i)
        wide[2 + 2 * i] = (uint8_t)prj_whitespace[i];
    ERR(inq_prj_parse(wide, 2 * sizeof(prj_whitespace), &prj), INQ_FMT_OK);
    CHECK(prj.move_count == 1);
    STR(prj.moves[0].name, "m 1 2");
    STR(prj.moves[0].sprite, "s 1");
    inq_prj_free(&prj);
    static const char prj_whitespace_refs[] =
        "<version>1.0</version><char name=\"c\">&#10;&#x20;</char>";
    for (size_t i = 0; i < sizeof(prj_whitespace_refs) - 1; ++i)
        wide[2 + 2 * i] = (uint8_t)prj_whitespace_refs[i];
    ERR(inq_prj_parse(wide, 2 * sizeof(prj_whitespace_refs), &prj), INQ_FMT_OK);
    CHECK(prj.char_count == 1);
    inq_prj_free(&prj);
    ERR(inq_prj_parse(wide + 2, sizeof(wide) - 2, &prj), INQ_FMT_ERR_BAD_MAGIC);
    wide[2] = 0x80;
    ERR(inq_prj_parse(wide, sizeof(wide), &prj), INQ_FMT_ERR_BAD_DATA);
    static const char char_only[] = "<char/>";
    static const char other[] = "<version>1.0</version><other/>";
    for (size_t i = 0; i < sizeof(char_only) - 1; ++i)
        wide[2 + 2 * i] = (uint8_t)char_only[i];
    ERR(inq_prj_parse(wide, 2 * sizeof(char_only), &prj), INQ_FMT_ERR_BAD_DATA);
    for (size_t i = 0; i < sizeof(other) - 1; ++i)
        wide[2 + 2 * i] = (uint8_t)other[i];
    ERR(inq_prj_parse(wide, 2 * sizeof(other), &prj), INQ_FMT_ERR_BAD_DATA);
    static const char *const bad_prj[] = {
        "<version>1 .0</version>",
        "<version>1. 0</version>",
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?><version>1.0</version>",
        "<version>1.0</version><char name=\"c\">stray</char>",
        "<version>1.0</version><char name=\"c\"><![CDATA[x]]></char>",
        "<version>1.0</version><char><version>2.0</version></char>",
        "<version>1.0</version><char><move/></char>",
        "<version>1.0</version><char name=\"a\" name=\"b\"/>",
        "<version>1.0</version><char><item><proj><move dx=\"1\" dx=\"2\"/></proj></item></char>"
    };
    for (size_t i = 0; i < sizeof(bad_prj) / sizeof(bad_prj[0]); ++i) {
        size_t len = strlen(bad_prj[i]);
        for (size_t j = 0; j < len; ++j)
            wide[2 + 2 * j] = (uint8_t)bad_prj[i][j];
        ERR(inq_prj_parse(wide, 2 + 2 * len, &prj), INQ_FMT_ERR_BAD_DATA);
    }
    uint8_t moves[] = "<moves><version>1</version><weapon name=\"w1\"><move name=\"a\">"
                      "<index>3</index><sound>s1</sound></move></weapon><spell name=\"sp1\">"
                      "<move name=\"b\"><index>4</index><sound>s2</sound>"
                      "<effectBack>fx_back</effectBack></move></spell>"
                      "<abilSound name=\"Abil15\">ab1</abilSound></moves>";
    static const uint8_t spell_effect[] = "<moves><version>1</version><spell name=\"sp1\">"
        "<effectBack>fx_back</effectBack></spell></moves>";
    static const uint8_t spell_abil_sound[] = "<moves><version>1</version><spell name=\"sp1\">"
        "<abilSound name=\"Abil15\">ab1</abilSound></spell></moves>";
    struct inq_mve mve;
    ERR(inq_mve_parse(moves, sizeof(moves) - 1, &mve), INQ_FMT_OK);
    CHECK(mve.version == 1 && mve.weapon_count == 1 && mve.spell_count == 1 &&
          mve.move_count == 2 && mve.abil_sound_count == 1);
    CHECK(mve.moves[0].weapon_id == 1 && mve.moves[0].spell_id == 0 && mve.moves[0].index == 3);
    CHECK(mve.moves[1].spell_id == 1 && mve.moves[1].index == 4);
    STR(mve.weapons[0].name, "w1"); STR(mve.spells[0].name, "sp1");
    STR(mve.moves[0].name, "a"); STR(mve.moves[0].sound, "s1");
    U32(mve.version); U32(mve.weapon_count); U32(mve.spell_count); U32(mve.move_count);
    U32(mve.moves[0].weapon_id); U32(mve.moves[0].index);
    U32(mve.moves[1].spell_id); U32(mve.moves[1].index); U32(mve.abil_sound_count);
    STR(mve.moves[1].sound, "s2"); STR(mve.moves[1].effect_back, "fx_back");
    STR(mve.abil_sounds[0].name, "Abil15"); STR(mve.abil_sounds[0].sound, "ab1");
    inq_mve_free(&mve);
    static const uint8_t cdata_mve[] = "<moves><version>1</version><spell name=\"sp1\"><move>"
        "<index>2</index><sound><![CDATA[s&1]]></sound>"
        "<effectBack><![CDATA[fx_back]]></effectBack></move></spell></moves>";
    ERR(inq_mve_parse(cdata_mve, sizeof(cdata_mve) - 1, &mve), INQ_FMT_OK);
    CHECK(mve.move_count == 1);
    STR(mve.moves[0].sound, "s&1");
    STR(mve.moves[0].effect_back, "fx_back");
    inq_mve_free(&mve);
    static const uint8_t mve_whitespace[] =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?><?note ok?>"
        "<moves><version>1</version><weapon name=\"w\t1\r\n2\n3\r4\"/>"
        "<weapon name=\"w&#9;1\"/></moves>";
    ERR(inq_mve_parse(mve_whitespace, sizeof(mve_whitespace) - 1, &mve), INQ_FMT_OK);
    CHECK(mve.weapon_count == 2);
    STR(mve.weapons[0].name, "w 1 2 3 4");
    STR(mve.weapons[1].name, "w\t1");
    inq_mve_free(&mve);
    static const uint8_t mve_line_endings[] =
        "<moves><version>1</version><spell name=\"sp1\"><move>"
        "<index>1</index><sound>a\r\nb\rc\nd</sound>"
        "<effectBack><![CDATA[x\r\ny\rz\nw]]></effectBack></move></spell></moves>";
    ERR(inq_mve_parse(mve_line_endings, sizeof(mve_line_endings) - 1, &mve), INQ_FMT_OK);
    CHECK(mve.move_count == 1);
    STR(mve.moves[0].sound, "a\nb\nc\nd");
    STR(mve.moves[0].effect_back, "x\ny\nz\nw");
    inq_mve_free(&mve);

    char padded_xml[1024];
    char weapon_name[64], sound[98], effect_back[96];
    memset(weapon_name, 'w', sizeof weapon_name - 1);
    weapon_name[sizeof weapon_name - 1] = '\0';
    memset(sound, 's', 95);
    sound[95] = '\0';
    memset(effect_back, 'e', sizeof effect_back - 1);
    effect_back[sizeof effect_back - 1] = '\0';
    int xml_len = snprintf(padded_xml, sizeof padded_xml,
        "<moves><version>1</version><weapon name=\"   %s   \"><move>"
        "<index>%120s7%120s</index><sound>%60s%s%60s</sound>"
        "<effectBack>   <![CDATA[   %s   ]]>   </effectBack></move></weapon></moves>",
        weapon_name, "", "", "", sound, "", effect_back);
    CHECK(xml_len > 0 && (size_t)xml_len < sizeof padded_xml);
    ERR(inq_mve_parse((const uint8_t *)padded_xml, (size_t)xml_len, &mve), INQ_FMT_OK);
    CHECK(mve.weapon_count == 1 && mve.move_count == 1);
    CHECK(strlen(mve.weapons[0].name) == 63);
    CHECK(mve.moves[0].index == 7);
    CHECK(strlen(mve.moves[0].sound) == 95);
    CHECK(strlen(mve.moves[0].effect_back) == 95);
    inq_mve_free(&mve);

    static const char sound_xml[] =
        "<moves><version>1</version><weapon name=\"w\"><move>"
        "<index>7</index><sound>%s</sound></move></weapon></moves>";
    sound[95] = 's';
    sound[96] = '\0';
    xml_len = snprintf(padded_xml, sizeof padded_xml, sound_xml, sound);
    CHECK(xml_len > 0 && (size_t)xml_len < sizeof padded_xml);
    ERR(inq_mve_parse((const uint8_t *)padded_xml, (size_t)xml_len, &mve), INQ_FMT_ERR_BAD_DATA);
    sound[0] = 'a';
    memset(sound + 1, ' ', 95);
    sound[96] = 'b';
    sound[97] = '\0';
    xml_len = snprintf(padded_xml, sizeof padded_xml, sound_xml, sound);
    CHECK(xml_len > 0 && (size_t)xml_len < sizeof padded_xml);
    ERR(inq_mve_parse((const uint8_t *)padded_xml, (size_t)xml_len, &mve), INQ_FMT_ERR_BAD_DATA);

    ERR(inq_mve_parse(spell_effect, sizeof(spell_effect) - 1, &mve), INQ_FMT_ERR_BAD_DATA);
    ERR(inq_mve_parse(spell_abil_sound, sizeof(spell_abil_sound) - 1, &mve), INQ_FMT_ERR_BAD_DATA);
    ERR(inq_mve_parse((const uint8_t *)"<other/>", 8, &mve), INQ_FMT_ERR_BAD_DATA);
    static const uint8_t whitespace_cdata[] =
        "<moves><version>1</version><![CDATA[ ]]><weapon name=\"w1\"/></moves>";
    ERR(inq_mve_parse(whitespace_cdata, sizeof(whitespace_cdata) - 1, &mve), INQ_FMT_OK);
    CHECK(mve.weapon_count == 1);
    inq_mve_free(&mve);

    static const uint8_t mve_whitespace_refs[] =
        "<moves>&#x20;<version>1</version>&#9;<weapon name=\"w1\">&#10;</weapon></moves>";
    ERR(inq_mve_parse(mve_whitespace_refs, sizeof(mve_whitespace_refs) - 1, &mve), INQ_FMT_OK);
    CHECK(mve.weapon_count == 1);
    inq_mve_free(&mve);

    static const uint8_t hex_name[] =
        "<moves><version>1</version><weapon name=\"&#x41;&#x61;\"/></moves>";
    ERR(inq_mve_parse(hex_name, sizeof(hex_name) - 1, &mve), INQ_FMT_OK);
    STR(mve.weapons[0].name, "Aa");
    inq_mve_free(&mve);

    static const char *const bad_moves[] = {
        "<moves><version>1 .0</version></moves>",
        "<moves><version>1. 0</version></moves>",
        "<moves><version>+1</version></moves>",
        "<?xml version=\"1.0\" encoding=\"UTF-16\"?><moves><version>1</version></moves>",
        "<moves><version>1</version>stray<weapon name=\"w1\"/></moves>",
        "<moves><version>1</version>&#65;<weapon name=\"w1\"/></moves>",
        "<moves><version>1</version>&bogus;<weapon name=\"w1\"/></moves>",
        "<moves><version>1</version><![CDATA[stray]]><weapon name=\"w1\"/></moves>",
        "<moves><version>1</version><![CDATA[   ",
        "<moves><version>1</version><weapon name=\"w&#x3:;\"/></moves>",
        "<moves><version>1</version><weapon name=\"w&#x?;\"/></moves>",
        "<?" "?><moves><version>1</version></moves>",
        "<? foo?><moves><version>1</version></moves>",
        "<?foo=bar?><moves><version>1</version></moves>",
        "<?xml?><moves><version>1</version></moves>",
        "<?xml ?><moves><version>1</version></moves>",
        "<?xml version=\"2.0\"?><moves><version>1</version></moves>",
        "<?xml version=\"1.0\" bad=\"1\"?><moves><version>1</version></moves>",
        "<?xml encoding=\"UTF-8\"?><moves><version>1</version></moves>",
        "<?xml version=\"1.0\" standalone=\"maybe\"?><moves><version>1</version></moves>",
        " <?xml version=\"1.0\"?><moves><version>1</version></moves>",
        "<?XML version=\"1.0\"?><moves><version>1</version></moves>",
        "<moves><?xml version=\"1.0\"?><version>1</version></moves>",
        "<moves><version>1</version><move><index>1</index><sound>s</sound></move></moves>",
        "<moves><version>1</version><weapon name=\"w1\"><move><sound>s</sound></move></weapon></moves>",
        "<moves><version>1</version><spell name=\"sp1\"><move><index>1</index></move></spell></moves>",
        "<moves><version>1</version><weapon name=\"w1\"><move><index>1</index><sound/></move></weapon></moves>",
        "<moves><weapon name=\"w1\"><move><index>1</index><sound>s1</sound></move></weapon></moves>",
        "<moves><version>1</version><version>2</version></moves>",
        "<moves><version>1</version><abilSound>ab1</abilSound></moves>",
        "<moves><version>1</version><abilSound name=\" \">ab1</abilSound></moves>",
        "<moves><version>1</version><weapon/></moves>",
        "<moves><version>1</version><spell/></moves>",
        "<moves><version>1</version><weapon name=\" \"/></moves>",
        "<moves><version>1</version><weapon name=\"w1\" name=\"w2\"/></moves>",
        "<moves><version>1</version><weapon name=\"w1\"><move>"
        "<index>1</index><index>2</index><sound>s</sound></move></weapon></moves>",
        "<moves><version>1</version><weapon name=\"w1\"><move>"
        "<index>1</index><sound>s1</sound><sound>s2</sound></move></weapon></moves>",
        "<moves><version>1</version><spell name=\"sp1\"><move><index>1</index><sound>s</sound>"
        "<effectBack>fx1</effectBack><effectBack>fx2</effectBack></move></spell></moves>",
        "<moves><version>1</version><weapon name=\"w1\"><move><index>1</index>"
        "<sound><![CDATA[s1</sound></move></weapon></moves>",
        "<moves><version>1</version><weapon name=\"w1\"><move><index>1</index>"
        "<sound>s]]>1</sound></move></weapon></moves>",
        "<moves><version>1</version>]]><weapon name=\"w1\"/></moves>"
    };
    for (size_t i = 0; i < sizeof(bad_moves) / sizeof(bad_moves[0]); ++i)
        ERR(inq_mve_parse((const uint8_t *)bad_moves[i], strlen(bad_moves[i]), &mve),
            INQ_FMT_ERR_BAD_DATA);

    static const char moves_open[] = "<moves><version>1</version>", moves_close[] = "</moves>";
    static const char weapon[] = "<weapon name=\"w\"/>", version[] = "<version>1.0</version>";
    const size_t over_count = INQ_XML2_MAX_ITEMS + 1u;
    const size_t mve_len = sizeof(moves_open) - 1 + over_count * (sizeof(weapon) - 1) +
                           sizeof(moves_close) - 1;
    uint8_t *many_weapons = malloc(mve_len);
    CHECK(many_weapons);
    memcpy(many_weapons, moves_open, sizeof(moves_open) - 1);
    size_t pos = sizeof(moves_open) - 1;
    for (size_t i = 0; i < over_count; ++i, pos += sizeof(weapon) - 1)
        memcpy(many_weapons + pos, weapon, sizeof(weapon) - 1);
    memcpy(many_weapons + pos, moves_close, sizeof(moves_close) - 1);
    enum inq_fmt_err overflow = inq_mve_parse(many_weapons, mve_len, &mve);
    free(many_weapons);
    ERR(overflow, INQ_FMT_ERR_OVERFLOW);

    static const char spell[] = "<spell name=\"s\"/>";
    const size_t weapon_count = 1025, spell_count = 1024;
    const size_t mixed_len = sizeof(moves_open) - 1 + weapon_count * (sizeof(weapon) - 1) +
                             spell_count * (sizeof(spell) - 1) + sizeof(moves_close) - 1;
    uint8_t *mixed = malloc(mixed_len);
    CHECK(mixed);
    memcpy(mixed, moves_open, sizeof(moves_open) - 1);
    pos = sizeof(moves_open) - 1;
    for (size_t i = 0; i < weapon_count; ++i, pos += sizeof(weapon) - 1)
        memcpy(mixed + pos, weapon, sizeof(weapon) - 1);
    for (size_t i = 0; i < spell_count; ++i, pos += sizeof(spell) - 1)
        memcpy(mixed + pos, spell, sizeof(spell) - 1);
    memcpy(mixed + pos, moves_close, sizeof(moves_close) - 1);
    overflow = inq_mve_parse(mixed, mixed_len, &mve);
    free(mixed);
    ERR(overflow, INQ_FMT_ERR_OVERFLOW);

    static const char leaf_open[] = "<moves><version>1</version><weapon name=\"w\">";
    static const char leaf_move[] = "<move><index>1</index><sound>s</sound></move>";
    static const char leaf_close[] = "</weapon></moves>";
    const size_t leaf_move_count = 682;
    const size_t leaf_len = sizeof(leaf_open) - 1 + leaf_move_count * (sizeof(leaf_move) - 1) +
                            sizeof(leaf_close) - 1;
    uint8_t *many_leaves = malloc(leaf_len);
    CHECK(many_leaves);
    memcpy(many_leaves, leaf_open, sizeof(leaf_open) - 1);
    pos = sizeof(leaf_open) - 1;
    for (size_t i = 0; i < leaf_move_count; ++i, pos += sizeof(leaf_move) - 1)
        memcpy(many_leaves + pos, leaf_move, sizeof(leaf_move) - 1);
    memcpy(many_leaves + pos, leaf_close, sizeof(leaf_close) - 1);
    overflow = inq_mve_parse(many_leaves, leaf_len, &mve);
    free(many_leaves);
    ERR(overflow, INQ_FMT_ERR_OVERFLOW);

    const size_t prj_len = 2 * (sizeof(version) + over_count * (sizeof(char_only) - 1));
    uint8_t *many_chars = calloc(prj_len, 1);
    CHECK(many_chars);
    many_chars[0] = 0xff;
    many_chars[1] = 0xfe;
    pos = 2;
    for (size_t i = 0; i < sizeof(version) - 1; ++i, pos += 2)
        many_chars[pos] = (uint8_t)version[i];
    for (size_t i = 0; i < over_count; ++i) {
        for (size_t j = 0; j < sizeof(char_only) - 1; ++j, pos += 2)
            many_chars[pos] = (uint8_t)char_only[j];
    }
    overflow = inq_prj_parse(many_chars, prj_len, &prj);
    free(many_chars);
    ERR(overflow, INQ_FMT_ERR_OVERFLOW);

    moves[1] = 0x80;
    ERR(inq_mve_parse(moves, sizeof(moves) - 1, &mve), INQ_FMT_ERR_BAD_DATA);
    static const uint8_t ini[] = "# settings\r\n[Graphics]\r\nBatchLoadCharacterGfx=0\r\n"
        "CreateLogFile=0\r\nTreeAnimationBasicSwing=12000 ; swing\r\n"
        "TreeAnimationMaxRndDelta=5000 # delta\r\nTreeAnimationPeriodMs=5000\r\n"
        "TreeAnimationMaxRndPeriodDeltaMS=2000\r\n"
        "Renderer=Software\r\nLogPath=logs/gfx.log\r\nEmptyOpt=\r\n";
    static const uint8_t bad_ini[] = "TreeAnimationBasicSwing=12x\n";
    struct inq_gfx_ini gfx;
    const size_t oversized_len = INQ_XML2_MAX_BYTES + 2;
    uint8_t *oversized = calloc(oversized_len, 1);
    CHECK(oversized != NULL);
    oversized[0] = 0xff;
    oversized[1] = 0xfe;
    enum inq_fmt_err prj_status = inq_prj_parse(oversized, oversized_len, &prj);
    enum inq_fmt_err mve_status = inq_mve_parse(oversized, oversized_len, &mve);
    enum inq_fmt_err gfx_status = inq_gfx_ini_parse(oversized, oversized_len, &gfx);
    free(oversized);
    inq_prj_free(&prj);
    inq_mve_free(&mve);
    CHECK(prj_status == INQ_FMT_ERR_OVERFLOW);
    CHECK(mve_status == INQ_FMT_ERR_OVERFLOW);
    CHECK(gfx_status == INQ_FMT_ERR_OVERFLOW);
    static const uint8_t cr_ini[] =
        "# comment\rBatchLoadCharacterGfx=0\rTreeAnimationBasicSwing=9000\r";
    ERR(inq_gfx_ini_parse(cr_ini, sizeof(cr_ini) - 1, &gfx), INQ_FMT_OK);
    CHECK(gfx.batch_load_character_gfx == 0 && gfx.tree_anim_basic_swing == 9000);
    static const uint8_t mixed_case_ini[] =
        "batchloadcharactergfx=0\nCREATELOGFILE=0\n"
        "treeanimationbasicswing=11000\ntreeanimationmaxrndperioddeltams=3000\n";
    ERR(inq_gfx_ini_parse(mixed_case_ini, sizeof(mixed_case_ini) - 1, &gfx), INQ_FMT_OK);
    CHECK(gfx.batch_load_character_gfx == 0 && gfx.create_log_file == 0 &&
          gfx.tree_anim_basic_swing == 11000 && gfx.tree_anim_max_rnd_period_delta_ms == 3000);
    static const uint8_t scoped_ini[] =
        "[Graphics]\nTreeAnimationBasicSwing=12000\n"
        "[Other]\nbare_directive_without_eq\nTreeAnimationBasicSwing=99999\nCreateLogFile=ignored\n"
        "[GRAPHICS]\nCreateLogFile=0\n";
    CHECK(inq_gfx_ini_parse(scoped_ini, sizeof(scoped_ini) - 1, &gfx) == INQ_FMT_OK);
    CHECK(gfx.tree_anim_basic_swing == 12000 && gfx.create_log_file == 0);
    inq_gfx_ini_defaults(&gfx);
    CHECK(gfx.batch_load_character_gfx == 1 && gfx.create_log_file == 1);
    CHECK(gfx.tree_anim_basic_swing == 14000 && gfx.tree_anim_max_rnd_delta == 8000);
    CHECK(gfx.tree_anim_period_ms == 7000 && gfx.tree_anim_max_rnd_period_delta_ms == 10000);
    ERR(inq_gfx_ini_parse(ini, sizeof(ini) - 1, &gfx), INQ_FMT_OK);
    CHECK(gfx.batch_load_character_gfx == 0 && gfx.create_log_file == 0);
    CHECK(gfx.tree_anim_basic_swing == 12000 && gfx.tree_anim_max_rnd_delta == 5000);
    CHECK(gfx.tree_anim_period_ms == 5000 && gfx.tree_anim_max_rnd_period_delta_ms == 2000);
    U32(gfx.tree_anim_basic_swing); U32(gfx.tree_anim_max_rnd_delta);
    U32(gfx.tree_anim_period_ms); U32(gfx.tree_anim_max_rnd_period_delta_ms);
    for (uint64_t seed = 0; seed < 8; ++seed) {
        for (uint64_t time = 0; time < 15000; time += 317) {
            int32_t offset = inq_tree_sway_offset_px(&gfx, seed, time);
            CHECK(offset >= -25 && offset <= 25);
            CHECK(offset == inq_tree_sway_offset_px(&gfx, seed, time));
            U32(offset);
        }
    }
    struct inq_gfx_ini large = {
        .tree_anim_basic_swing = 0, .tree_anim_max_rnd_delta = INT32_MAX,
        .tree_anim_period_ms = 4, .tree_anim_max_rnd_period_delta_ms = 0
    };
    bool saw_over_million = false;
    for (uint64_t seed = 0; seed < 64; ++seed) {
        for (uint64_t time = 0; time < 4; ++time) {
            int32_t offset = inq_tree_sway_offset_px(&large, seed, time);
            CHECK(offset >= -2147484 && offset <= 2147484);
            if (offset > 1000000 || offset < -1000000)
                saw_over_million = true;
        }
    }
    CHECK(saw_over_million);
    struct inq_gfx_ini zero = {
        .tree_anim_basic_swing = 0, .tree_anim_max_rnd_delta = 0,
        .tree_anim_period_ms = 500, .tree_anim_max_rnd_period_delta_ms = 0
    };
    for (uint64_t seed = 0; seed <= 3; ++seed) {
        for (uint64_t time = 0; time <= 500; ++time)
            CHECK(inq_tree_sway_offset_px(&zero, seed, time) == 0);
    }
    struct inq_gfx_ini sub = {
        .tree_anim_basic_swing = 10000, .tree_anim_max_rnd_delta = 0,
        .tree_anim_period_ms = 200, .tree_anim_max_rnd_period_delta_ms = 0
    };
    int32_t at_50 = inq_tree_sway_offset_px(&sub, 1, 50);
    int32_t at_250 = inq_tree_sway_offset_px(&sub, 1, 250);
    int32_t at_150 = inq_tree_sway_offset_px(&sub, 1, 150);
    CHECK(at_50 == at_250);
    CHECK(at_50 == -at_150);
    U32(at_50); U32(at_250); U32(at_150);
    ERR(inq_gfx_ini_parse(bad_ini, sizeof(bad_ini) - 1, &gfx), INQ_FMT_ERR_BAD_DATA);
    CHECK(gfx.batch_load_character_gfx == 1 && gfx.tree_anim_basic_swing == 14000);
    return 0;
}

static int test_d3dparams_ini(void)
{
    static const uint8_t ini[] =
        "\xEF\xBB\xBF"
        "/** Header\r\n"
        "InitialScreenWidth=1500\r\n"
        "*/\r\n"
        "[D3DParams]\r\n"
        "InitialScreenWidth=1024 // width\r\n"
        "InitialScreenHeight=768 ; height\r\n"
        "StartWindowed=0 # fullscreen\r\n"
        "FullScreenPresentationInterval=2147483648\r\n"
        "/* Disabled settings\r\n"
        "InitialScreenHeight=900\r\n"
        "*/\r\n"
        "[Other]\r\n"
        "StartWindowed=1\r\n"
        "InitialScreenWidth=1280\r\n";
    static const uint8_t hex_ini[] = "FullScreenPresentationInterval=0x00000001\n";
    static const uint8_t hash_comment[] = "# comment /*\n";
    static const uint8_t semicolon_comment[] = "; comment /*\n";
    static const uint8_t slash_comment[] = "// comment /*\n";
    static const uint8_t mixed_comments[] =
        "// start /*\n"
        "MaxRefreshRate=120\n"
        "# end */\n"
        "WantMotionBlur=0\n";
    static const uint8_t open_comment[] = "StartWindowed=0\n/* unterminated";
    static const uint8_t negative[] = "StartWindowed=0\nInitialScreenWidth=-1\n";
    static const uint8_t overflow[] = "StartWindowed=0\nFullScreenPresentationInterval=4294967296\n";
    static const uint8_t missing_eq[] = "StartWindowed=0\nInitialScreenWidth 1024\n";
    const size_t cap = INQ_XML2_MAX_BYTES + 1u;
    struct inq_d3dparams_ini defaults = {0}, d3d;
    inq_d3dparams_ini_defaults(&defaults);
    CHECK(defaults.start_windowed == 1);
    CHECK(defaults.initial_screen_width == 800u && defaults.initial_screen_height == 600u);
    CHECK(defaults.max_refresh_rate == 100u);
    CHECK(defaults.allow_non_pow2_textures == 1 && defaults.want_motion_blur == 1);
    CHECK(defaults.vertex_buffer_flush_num_vertices == 32u);
    CHECK(defaults.max_point_primitive_count == 32u);
    CHECK(defaults.max_line_primitive_count == 16u);
    CHECK(defaults.max_triangle_primitive_count == 8u);
    CHECK(defaults.fullscreen_presentation_interval == UINT32_C(0x80000000));

    CHECK(inq_d3dparams_ini_parse(ini, sizeof(ini) - 1u, &d3d) == INQ_FMT_OK);
    CHECK(d3d.start_windowed == 0);
    CHECK(d3d.initial_screen_width == 1024u && d3d.initial_screen_height == 768u);
    CHECK(d3d.fullscreen_presentation_interval == UINT32_C(0x80000000));
    CHECK(!inq_d3dparams_wants_vsync(&d3d));
    CHECK(!inq_d3dparams_wants_vsync(NULL));

    struct inq_settings cfg;
    inq_settings_defaults(&cfg);
    cfg.width = 1280u;
    cfg.height = 720u;
    cfg.fullscreen = false;
    unsigned char cfg_before[sizeof(cfg)];
    memcpy(cfg_before, &cfg, sizeof(cfg));
    inq_settings_apply_d3dparams(&cfg, &d3d, false);
    CHECK(memcmp(cfg_before, &cfg, sizeof(cfg)) == 0);
    inq_settings_apply_d3dparams(&cfg, &d3d, true);
    CHECK(cfg.width == 1024u && cfg.height == 768u && cfg.fullscreen);
    d3d.initial_screen_width = 640u;
    d3d.initial_screen_height = 480u;
    inq_settings_apply_d3dparams(&cfg, &d3d, true);
    CHECK(cfg.width == 800u && cfg.height == 600u);
    d3d.initial_screen_width = 9999u;
    d3d.initial_screen_height = 5000u;
    inq_settings_apply_d3dparams(&cfg, &d3d, true);
    CHECK(cfg.width == 7680u && cfg.height == 4320u);

    CHECK(inq_d3dparams_ini_parse(hex_ini, sizeof(hex_ini) - 1u, &d3d) == INQ_FMT_OK);
    CHECK(d3d.fullscreen_presentation_interval == 1u && inq_d3dparams_wants_vsync(&d3d));
    d3d.fullscreen_presentation_interval = 2u;
    CHECK(inq_d3dparams_wants_vsync(&d3d));
    d3d.fullscreen_presentation_interval = 0u;
    CHECK(!inq_d3dparams_wants_vsync(&d3d));

    CHECK(inq_d3dparams_ini_parse(hash_comment, sizeof(hash_comment) - 1u, &d3d) == INQ_FMT_OK);
    CHECK(inq_d3dparams_ini_parse(semicolon_comment, sizeof(semicolon_comment) - 1u, &d3d) == INQ_FMT_OK);
    CHECK(inq_d3dparams_ini_parse(slash_comment, sizeof(slash_comment) - 1u, &d3d) == INQ_FMT_OK);
    CHECK(inq_d3dparams_ini_parse(mixed_comments, sizeof(mixed_comments) - 1u, &d3d) == INQ_FMT_OK);
    CHECK(d3d.max_refresh_rate == 120u && d3d.want_motion_blur == 0);

    CHECK(inq_d3dparams_ini_parse(ini, sizeof(ini) - 1u, NULL) == INQ_FMT_ERR_INVALID_ARG);
    CHECK(inq_d3dparams_ini_parse(NULL, 0, NULL) == INQ_FMT_ERR_INVALID_ARG);
    const struct {
        const uint8_t *buf;
        size_t len;
        enum inq_fmt_err expected;
    } errors[] = {
        {NULL, 0, INQ_FMT_ERR_INVALID_ARG},
        {NULL, cap, INQ_FMT_ERR_OVERFLOW},
        {open_comment, sizeof(open_comment) - 1u, INQ_FMT_ERR_BAD_DATA},
        {negative, sizeof(negative) - 1u, INQ_FMT_ERR_BAD_DATA},
        {overflow, sizeof(overflow) - 1u, INQ_FMT_ERR_BAD_DATA},
        {missing_eq, sizeof(missing_eq) - 1u, INQ_FMT_ERR_BAD_DATA}
    };
    for (size_t i = 0; i < sizeof(errors) / sizeof(errors[0]); ++i) {
        uint8_t *oversized = NULL;
        const uint8_t *buf = errors[i].buf;
        if (errors[i].expected == INQ_FMT_ERR_OVERFLOW) {
            oversized = calloc(cap, 1u);
            CHECK(oversized != NULL);
            buf = oversized;
        }
        d3d = (struct inq_d3dparams_ini){0};
        enum inq_fmt_err status = inq_d3dparams_ini_parse(buf, errors[i].len, &d3d);
        free(oversized);
        CHECK(status == errors[i].expected);
        CHECK(d3d.start_windowed == defaults.start_windowed);
        CHECK(d3d.initial_screen_width == defaults.initial_screen_width);
        CHECK(d3d.initial_screen_height == defaults.initial_screen_height);
        CHECK(d3d.max_refresh_rate == defaults.max_refresh_rate);
        CHECK(d3d.allow_non_pow2_textures == defaults.allow_non_pow2_textures);
        CHECK(d3d.want_motion_blur == defaults.want_motion_blur);
        CHECK(d3d.vertex_buffer_flush_num_vertices == defaults.vertex_buffer_flush_num_vertices);
        CHECK(d3d.max_point_primitive_count == defaults.max_point_primitive_count);
        CHECK(d3d.max_line_primitive_count == defaults.max_line_primitive_count);
        CHECK(d3d.max_triangle_primitive_count == defaults.max_triangle_primitive_count);
        CHECK(d3d.fullscreen_presentation_interval == defaults.fullscreen_presentation_interval);
    }

    const char *dir = getenv("INQ_GAMEDATA");
    if (!dir || !*dir)
        dir = getenv("INQUISITOR_GAMEDATA");
    if (!dir || !*dir)
        return 0;

    size_t dir_len = strlen(dir);
    CHECK(dir_len <= SIZE_MAX - sizeof("/d3dparams.ini"));
    char *path = malloc(dir_len + sizeof("/d3dparams.ini"));
    CHECK(path != NULL);
    memcpy(path, dir, dir_len);
    memcpy(path + dir_len, "/d3dparams.ini", sizeof("/d3dparams.ini"));
    FILE *d3d_file = fopen(path, "rb");
    memcpy(path + dir_len, "/gfx.ini", sizeof("/gfx.ini"));
    FILE *gfx_file = fopen(path, "rb");
    free(path);
    if (!d3d_file || !gfx_file) {
        if (d3d_file)
            fclose(d3d_file);
        if (gfx_file)
            fclose(gfx_file);
        return 0;
    }

    uint8_t *buf = malloc(cap);
    if (!buf) {
        fclose(d3d_file);
        fclose(gfx_file);
        CHECK(buf != NULL);
    }
    struct inq_gfx_ini gfx;
    size_t len = fread(buf, 1u, cap, d3d_file);
    bool d3d_ok = !ferror(d3d_file) && len < cap &&
                  inq_d3dparams_ini_parse(buf, len, &d3d) == INQ_FMT_OK;
    int d3d_close = fclose(d3d_file);
    len = fread(buf, 1u, cap, gfx_file);
    bool gfx_ok = !ferror(gfx_file) && len < cap &&
                  inq_gfx_ini_parse(buf, len, &gfx) == INQ_FMT_OK;
    int gfx_close = fclose(gfx_file);
    free(buf);
    CHECK(d3d_ok && d3d_close == 0);
    CHECK(gfx_ok && gfx_close == 0);
    CHECK(d3d.start_windowed == 0);
    CHECK(d3d.initial_screen_width == 1024u && d3d.initial_screen_height == 768u);
    CHECK(d3d.fullscreen_presentation_interval == UINT32_C(0x80000000));
    CHECK(gfx.tree_anim_basic_swing == 14000 && gfx.create_log_file == 0);
    return 0;
}

static int test_chr_slot_cache(void)
{
    static const struct { size_t slot; const char *path; } entries[] = {
        { 0u, "x/loiter_0.tga" }, { 8u, "x/loiterfp_0.tga" },
        { 16u, "x/utok_0.tga" }, { 24u, "x/zasah_0.tga" },
        { 33u, "x/smrt_1.tga" },
    };
    inq_chr_build_slot_cache(NULL);
    struct inq_chr chr = { .slot_count = 48u };
    chr.slots = calloc(chr.slot_count, sizeof *chr.slots);
    CHECK(chr.slots != NULL);
    for (size_t i = 0u; i < sizeof entries / sizeof entries[0]; ++i) {
        struct inq_chr_slot *slot = &chr.slots[entries[i].slot];
        slot->present = true;
        slot->ani.frame_count = 1u;
        slot->ani.frames = calloc(1u, sizeof *slot->ani.frames);
        if (!slot->ani.frames) {
            inq_chr_free(&chr);
            return 1;
        }
        strcpy(slot->ani.frames[0].path, entries[i].path);
    }
    inq_chr_build_slot_cache(&chr);
    CHECK(chr.slot_cache.valid);
    CHECK(chr.slot_cache.first_nonempty == 0);
    CHECK(chr.slot_cache.idle[0] == 0 && chr.slot_cache.combat_idle[0] == 8);
    CHECK(chr.slot_cache.attack[0] == 16 && chr.slot_cache.hit[0] == 24);
    CHECK(chr.slot_cache.death[0] == 33 && chr.slot_cache.death[1] == 33 &&
          chr.slot_cache.death[2] == 33);
    CHECK(chr.slot_cache.idle[1] == -1 && chr.slot_cache.hit[1] == -1 &&
          chr.slot_cache.attack[1] == -1 && chr.slot_cache.combat_idle[1] == -1);
    inq_chr_free(&chr);
    return 0;
}

int main(void)
{
    struct inq_hash64 hash;
    inq_hash64_init(&hash);
    if (test_lp2(&hash) || test_chr(&hash) || test_pro(&hash) || test_xml_and_sway(&hash))
        return 1;
    uint64_t digest = inq_hash64_finish(&hash);
    CHECK(digest != 0);
    if (test_d3dparams_ini() || test_chr_slot_cache()) return 1;
    printf("FMT2_DIGEST=0x%016llx\n", (unsigned long long)digest);
    return 0;
}
