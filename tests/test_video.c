/* SPDX-License-Identifier: GPL-3.0-or-later */
#if INQ_USE_FFMPEG && defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__))
#define _POSIX_C_SOURCE 200809L
#endif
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

static void put_le32(uint8_t *dst, uint32_t value)
{
    for (unsigned int i = 0u; i < 4u; ++i)
        dst[i] = (uint8_t)(value >> (8u * i));
}

static struct inq_video_player *open_synthetic_asf(bool oversize)
{
    enum {
        FILE_PROPS = 30,
        STREAM_PROPS = FILE_PROPS + 104,
        VIDEO_DATA = STREAM_PROPS + 78,
        BITMAP_INFO = VIDEO_DATA + 11,
        HEADER_EXT = BITMAP_INFO + 44,
        EXT_STREAM = HEADER_EXT + 46,
        DATA = EXT_STREAM + 88,
        PACKET = DATA + 50,
        PACKET_SIZE = 1024,
        PIXELS = PACKET + 28,
        PIXEL_BYTES = 10,
        PADDING_BYTES = PACKET_SIZE - (PIXELS - PACKET) - PIXEL_BYTES,
        FRAME_TIME = 400000, /* 40 ms in 100 ns units */
        ASF_SIZE = PACKET + PACKET_SIZE
    };
    /* GUIDs use ASF's little-endian wire order. Omitted fields are zero. */
    uint8_t asf[ASF_SIZE] = {
        /* Header Object */
        0x30, 0x26, 0xb2, 0x75, 0x8e, 0x66, 0xcf, 0x11,
        0xa6, 0xd9, 0x00, 0xaa, 0x00, 0x62, 0xce, 0x6c,
        [24] = 3, [28] = 1, [29] = 2,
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
        [VIDEO_DATA + 8] = 2, [VIDEO_DATA + 9] = 44,
        [BITMAP_INFO + 12] = 1, [BITMAP_INFO + 14] = 24,
        [BITMAP_INFO + 40] = 0xc8, 0xc3, 0xb4, 0x80,
        /* Header Extension, reserved GUID, and Extended Stream Properties */
        [HEADER_EXT] = 0xb5, 0x03, 0xbf, 0x5f, 0x2e, 0xa9, 0xcf, 0x11,
        0x8e, 0xe3, 0x00, 0xc0, 0x0c, 0x20, 0x53, 0x65,
        [HEADER_EXT + 24] = 0x11, 0xd2, 0xd3, 0xab, 0xba, 0xa9, 0xcf, 0x11,
        0x8e, 0xe6, 0x00, 0xc0, 0x0c, 0x20, 0x53, 0x65,
        [HEADER_EXT + 40] = 6,
        [EXT_STREAM] = 0xcb, 0xa5, 0xe6, 0x14, 0x72, 0xc6, 0x32, 0x43,
        0x83, 0x99, 0xa9, 0x69, 0x52, 0x06, 0x5b, 0x5a,
        [EXT_STREAM + 72] = 1,
        /* Data Object with the same File ID */
        [DATA] = 0x36, 0x26, 0xb2, 0x75, 0x8e, 0x66, 0xcf, 0x11,
        0xa6, 0xd9, 0x00, 0xaa, 0x00, 0x62, 0xce, 0x6c,
        [DATA + 24] = 1, [DATA + 48] = 1, [DATA + 49] = 1,
        /* Error correction, single payload, and a two-byte padding length */
        [PACKET] = 0x82, 0, 0, 0x10, 0x5d,
        PADDING_BYTES & 0xff, PADDING_BYTES >> 8,
        [PACKET + 11] = 40, /* Packet duration in milliseconds */
        /* Key frame on stream 1, object 1, offset 0, eight replicated bytes */
        [PACKET + 13] = 0x81, 1, 0, 0, 0, 0, 8,
        [PACKET + 20] = PIXEL_BYTES, /* Object size, then presentation time 0 */
    };
    size_t len = oversize ? PACKET : sizeof asf;
    uint32_t w = oversize ? 4096u : 16u;
    uint32_t h = oversize ? 2048u : 16u;
    put_le32(asf + 16, DATA);
    put_le32(asf + FILE_PROPS + 16, STREAM_PROPS - FILE_PROPS);
    put_le32(asf + FILE_PROPS + 40, (uint32_t)len);
    put_le32(asf + FILE_PROPS + 56, oversize ? 0u : 1u);
    put_le32(asf + FILE_PROPS + 64, FRAME_TIME);
    put_le32(asf + FILE_PROPS + 72, FRAME_TIME);
    put_le32(asf + FILE_PROPS + 92, PACKET_SIZE);
    put_le32(asf + FILE_PROPS + 96, PACKET_SIZE);
    put_le32(asf + STREAM_PROPS + 16, HEADER_EXT - STREAM_PROPS);
    put_le32(asf + STREAM_PROPS + 64, HEADER_EXT - VIDEO_DATA);
    put_le32(asf + VIDEO_DATA, w);
    put_le32(asf + VIDEO_DATA + 4, h);
    put_le32(asf + BITMAP_INFO, HEADER_EXT - BITMAP_INFO);
    put_le32(asf + BITMAP_INFO + 4, w);
    put_le32(asf + BITMAP_INFO + 8, h);
    put_le32(asf + BITMAP_INFO + 16, 0x32564d57u);
    put_le32(asf + HEADER_EXT + 16, DATA - HEADER_EXT);
    put_le32(asf + HEADER_EXT + 42, DATA - EXT_STREAM);
    put_le32(asf + EXT_STREAM + 16, DATA - EXT_STREAM);
    put_le32(asf + EXT_STREAM + 76, FRAME_TIME);
    put_le32(asf + DATA + 16, (uint32_t)(len - DATA));
    if (!oversize) {
        static const uint8_t frame[PIXEL_BYTES] = {
            0x00u, 0x10u, 0x63u, 0x3fu, 0xabu,
            0x1eu, 0xc9u, 0x31u, 0x9du, 0xccu
        };
        asf[DATA + 40] = 1;
        memcpy(asf + PIXELS, frame, sizeof frame);
    }
    return inq_video_open_memory(asf, len);
}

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

#if INQ_HAVE_FFMPEG
static bool intro_keeps_audio_time(struct inq_video_player *player)
{
    /* Simulate a 44.1 kHz device consuming 10 ms of PCM on each callback. */
    enum { callback_frames = 441u, queue_capacity = 8192u };
    int16_t pcm[queue_capacity * 2u];
    size_t queued = 0u, played = 0u;
    for (unsigned int step = 0u; step < 13000u && !inq_video_finished(player); ++step) {
        size_t consumed = queued < callback_frames ? queued : callback_frames;
        queued -= consumed;
        played += consumed;
        inq_video_advance_av(player, UINT64_C(10000000), queued);
        queued += inq_video_pop_audio(player, pcm, queue_capacity - queued);
    }
    return inq_video_finished(player) && inq_video_frame_seq(player) > 2800u &&
           played > 4900000u && played < 5300000u;
}
#endif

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

#if INQ_HAVE_FFMPEG
    CHECK(inq_video_decoder_supported());
#elif INQ_USE_FFMPEG && defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__))
    const char *expect_decoder = getenv("INQ_EXPECT_VIDEO_DECODER");
    const char *path = getenv("PATH");
    char *saved_path = path ? strdup(path) : NULL;
    CHECK(!path || saved_path);
    int path_set = setenv("PATH", "/nonexistent", 1);
    bool supported_without_path = inq_video_decoder_supported();
    int path_restored = saved_path ? setenv("PATH", saved_path, 1) : unsetenv("PATH");
    free(saved_path);
    CHECK(path_set == 0);
    CHECK(path_restored == 0);
    CHECK(!supported_without_path);
    if (expect_decoder && strcmp(expect_decoder, "1") == 0)
        CHECK(inq_video_decoder_supported());
#else
    CHECK(!inq_video_decoder_supported());
#endif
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

    p = open_synthetic_asf(true);
    CHECK(p == NULL);

    bool decoder_supported = inq_video_decoder_supported();
    if (decoder_supported) {
        p = open_synthetic_asf(false);
        CHECK(p != NULL);
        if (p != NULL) {
            CHECK(inq_video_has_frame(p));
            CHECK(inq_video_current_frame(p, &vf));
            CHECK(vf.w == 16u && vf.h == 16u && frame_has_pixel_content(&vf));
            for (unsigned int step = 0u; step < 60u && !inq_video_finished(p); ++step)
                inq_video_advance(p, 100000000u);
            CHECK(inq_video_finished(p));
            CHECK(inq_video_has_frame(p));
            CHECK(inq_video_frame_seq(p) == 1u);
            inq_video_destroy(p);
            p = NULL;
        }
    }
    if (!gd || !*gd || !decoder_supported)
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
#if INQ_HAVE_FFMPEG
        if (strcmp(other_movies[i].name, "movie01.wmv") == 0)
            CHECK(intro_keeps_audio_time(p));
#endif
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
