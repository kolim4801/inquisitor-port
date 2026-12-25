/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "video/video.h"
#include "core/core.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); \
        goto cleanup; \
    } \
} while (0)

#if INQ_HAVE_FFMPEG
static void put_le32(uint8_t *dst, uint32_t value)
{
    for (unsigned int i = 0u; i < 4u; ++i)
        dst[i] = (uint8_t)(value >> (8u * i));
}

static struct inq_video_player *open_oversize_asf(void)
{
    enum {
        FILE_PROPS = 30,
        STREAM_PROPS = FILE_PROPS + 104,
        VIDEO_DATA = STREAM_PROPS + 78,
        BITMAP_INFO = VIDEO_DATA + 11,
        DATA = BITMAP_INFO + 40,
        ASF_SIZE = DATA + 50
    };
    /* GUIDs use ASF's little-endian wire order. Omitted fields are zero. */
    uint8_t asf[ASF_SIZE] = {
        /* Header Object */
        0x30, 0x26, 0xb2, 0x75, 0x8e, 0x66, 0xcf, 0x11,
        0xa6, 0xd9, 0x00, 0xaa, 0x00, 0x62, 0xce, 0x6c,
        [24] = 2, [28] = 1, [29] = 2,
        /* File Properties Object and a synthetic File ID */
        [FILE_PROPS] = 0xa1, 0xdc, 0xab, 0x8c, 0x47, 0xa9, 0xcf, 0x11,
        0x8e, 0xe4, 0x00, 0xc0, 0x0c, 0x20, 0x53, 0x65,
        [FILE_PROPS + 24] = 1,
        [FILE_PROPS + 88] = 2, /* Seekable */
        /* Stream Properties Object, Video Media, No Error Correction */
        [STREAM_PROPS] = 0x91, 0x07, 0xdc, 0xb7, 0xb7, 0xa9, 0xcf, 0x11,
        0x8e, 0xe6, 0x00, 0xc0, 0x0c, 0x20, 0x53, 0x65,
        [STREAM_PROPS + 24] = 0xc0, 0xef, 0x19, 0xbc, 0x4d, 0x5b, 0xcf, 0x11,
        0xa8, 0xfd, 0x00, 0x80, 0x5f, 0x5c, 0x44, 0x2b,
        0x00, 0x57, 0xfb, 0x20, 0x55, 0x5b, 0xcf, 0x11,
        0xa8, 0xfd, 0x00, 0x80, 0x5f, 0x5c, 0x44, 0x2b,
        [STREAM_PROPS + 72] = 1, /* Stream number */
        [VIDEO_DATA + 8] = 2, [VIDEO_DATA + 9] = 40,
        [BITMAP_INFO + 12] = 1, [BITMAP_INFO + 14] = 24,
        [BITMAP_INFO + 16] = 'W', 'M', 'V', '2',
        /* Data Object with the same File ID and zero packets */
        [DATA] = 0x36, 0x26, 0xb2, 0x75, 0x8e, 0x66, 0xcf, 0x11,
        0xa6, 0xd9, 0x00, 0xaa, 0x00, 0x62, 0xce, 0x6c,
        [DATA + 24] = 1, [DATA + 48] = 1, [DATA + 49] = 1,
    };
    put_le32(asf + 16, DATA);
    put_le32(asf + FILE_PROPS + 16, STREAM_PROPS - FILE_PROPS);
    put_le32(asf + FILE_PROPS + 40, ASF_SIZE);
    put_le32(asf + FILE_PROPS + 92, 1024u);
    put_le32(asf + FILE_PROPS + 96, 1024u);
    put_le32(asf + STREAM_PROPS + 16, DATA - STREAM_PROPS);
    put_le32(asf + STREAM_PROPS + 64, DATA - VIDEO_DATA);
    put_le32(asf + VIDEO_DATA, 4096u);
    put_le32(asf + VIDEO_DATA + 4, 2048u);
    put_le32(asf + BITMAP_INFO, DATA - BITMAP_INFO);
    put_le32(asf + BITMAP_INFO + 4, 4096u);
    put_le32(asf + BITMAP_INFO + 8, 2048u);
    put_le32(asf + DATA + 16, ASF_SIZE - DATA);
    return inq_video_open_memory(asf, sizeof asf);
}
#endif

static bool frame_has_pixel_content(const struct inq_video_frame *vf)
{
    for (uint32_t y = 0u; y < vf->h; ++y) {
        const uint8_t *row = vf->rgba + (size_t)y * vf->stride_bytes;
        for (uint32_t x = 0u; x < vf->w; ++x) {
            const uint8_t *px = row + x * 4u;
            if (px[0] || px[1] || px[2])
                return true;
        }
    }
    return false;
}

int main(void)
{
    const uint8_t corrupt[] = "not_asf";
    const char *gd = getenv("INQ_GAMEDATA");
    const struct {
        const char *name;
        uint32_t w, h;
    } other_movies[] = {
        { "movie01.wmv", 640u, 364u },
        { "movie02.wmv", 650u, 370u },
        { "movie02a.wmv", 650u, 370u },
        { "movie03.wmv", 720u, 410u },
    };
    struct inq_video_player *p = NULL;
    struct inq_video_frame vf;
    int result = 1;

    CHECK(inq_video_decoder_supported() == (INQ_HAVE_FFMPEG != 0));
    p = inq_video_open_memory(NULL, 0u);
    CHECK(p == NULL);
    p = inq_video_open_memory(corrupt, 0u);
    CHECK(p == NULL);
    p = inq_video_open_memory(corrupt, sizeof corrupt - 1u);
    CHECK(p == NULL);
    p = inq_video_open_gamedata(gd ? gd : "/nonexistent", "../movie00.wmv");
    CHECK(p == NULL);
    CHECK(inq_video_open_gamedata_lang(gd ? gd : "/nonexistent", "movie00.wmv",
                                       (enum inq_lang)99) == NULL);
    CHECK(inq_video_next_deadline_ns(NULL, 1000u) == UINT64_MAX);
    static const uint8_t concat_txt[] = "ffconcat version 1.0\nfile '/etc/passwd'\n";
    p = inq_video_open_memory(concat_txt, sizeof concat_txt - 1u);
    CHECK(p == NULL);
    CHECK(inq_video_pending_audio(NULL) == 0u);

#if INQ_HAVE_FFMPEG
    p = open_oversize_asf();
    CHECK(p == NULL);
#endif

    if (!gd || !*gd || !inq_video_decoder_supported())
        return 0;

    p = inq_video_open_gamedata(gd, "movie00.wmv");
    CHECK(p != NULL);
    CHECK(inq_video_has_frame(p));
    CHECK(inq_video_current_frame(p, &vf));
    CHECK(vf.w == 960u && vf.h == 600u && vf.stride_bytes >= vf.w * 4u &&
          (vf.stride_bytes % 64u) == 0u && vf.rgba != NULL);
    bool has_pixel_content = false;
    has_pixel_content = frame_has_pixel_content(&vf);

    const uint64_t seq0 = inq_video_frame_seq(p);
    inq_video_set_paused(p, true);
    CHECK(inq_video_is_paused(p));
    CHECK(inq_video_next_deadline_ns(p, 1000u) == UINT64_MAX);
    CHECK(!inq_video_advance(p, 200000000u));
    CHECK(inq_video_frame_seq(p) == seq0);
    inq_video_set_paused(p, false);
    CHECK(inq_video_next_deadline_ns(p, 1000u) != UINT64_MAX);
    uint64_t d0 = inq_video_next_deadline_ns(p, 1000u);
    CHECK(d0 > 1000u && d0 != UINT64_MAX);
    uint64_t half = (d0 - 1000u) / 2u;
    uint64_t rem = (d0 - 1000u) - half;
    CHECK(!inq_video_advance(p, half));
    CHECK(inq_video_frame_seq(p) == seq0);
    CHECK(inq_video_advance(p, rem));
    CHECK(inq_video_frame_seq(p) == seq0 + 1u);

    int16_t stereo[1024u * 2u];
    size_t total_audio_frames = 0u;
    for (unsigned int step = 0u; step < 200u && !inq_video_finished(p); ++step) {
        inq_video_advance(p, 100000000u);
        if (!has_pixel_content) {
            CHECK(inq_video_current_frame(p, &vf));
            has_pixel_content = frame_has_pixel_content(&vf);
        }
        size_t frames;
        while ((frames = inq_video_pop_audio(p, stereo, 1024u)) != 0u)
            total_audio_frames += frames;
    }
    CHECK(has_pixel_content);
    CHECK(inq_video_frame_seq(p) > seq0);
    CHECK(inq_video_finished(p));
    /* movie00 decodes roughly six seconds of synced 44.1 kHz audio. */
    CHECK(total_audio_frames > 200000u && total_audio_frames < 350000u);
    CHECK(inq_video_pending_audio(p) == 0u);
    inq_video_destroy(p);

    for (size_t i = 0u; i < sizeof other_movies / sizeof other_movies[0]; ++i) {
        p = inq_video_open_gamedata(gd, other_movies[i].name);
        CHECK(p != NULL);
        CHECK(inq_video_has_frame(p));
        CHECK(inq_video_current_frame(p, &vf));
        CHECK(vf.w == other_movies[i].w && vf.h == other_movies[i].h &&
              vf.stride_bytes >= vf.w * 4u && (vf.stride_bytes % 64u) == 0u &&
              vf.rgba != NULL);
        if (strcmp(other_movies[i].name, "movie02.wmv") == 0) {
            for (unsigned int step = 0u; step < 5u; ++step) {
                inq_video_advance(p, 100000000u);
                while (inq_video_pop_audio(p, stereo, 1024u) != 0u) {
                }
            }
        }
        inq_video_destroy(p);
    }
    p = NULL;
    result = 0;
cleanup:
    inq_video_destroy(p);
    return result;
}
