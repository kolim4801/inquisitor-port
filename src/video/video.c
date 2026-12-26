/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "video/video.h"

#if INQ_HAVE_FFMPEG
#include "vfs/vfs.h"

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/channel_layout.h>
#include <libavutil/common.h>
#include <libavutil/mathematics.h>
#include <libavutil/mem.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#endif

const char *inq_video_name(void)
{
    return "video";
}

unsigned int inq_video_api_version(void)
{
    return 1u;
}

#if INQ_HAVE_FFMPEG
#define INQ_VIDEO_AUDIO_RING_FRAMES 65536u
#define INQ_VIDEO_AUDIO_RATE 44100u
#define INQ_VIDEO_AUDIO_MAX_GAP (INQ_VIDEO_AUDIO_RATE * 5u)

struct inq_video_player {
    uint8_t *raw, *rgba;
    size_t raw_len, raw_pos;
    AVIOContext *avio;
    AVFormatContext *fmt;
    AVCodecContext *vctx, *actx;
    AVPacket *pkt;
    AVFrame *vframe, *aframe;
    struct SwsContext *sws;
    SwrContext *swr;
    enum AVPixelFormat pixel_format;
    int video_stream, audio_stream;
    uint32_t w, h;
    uint32_t stride_bytes;
    int16_t *audio_ring;
    size_t audio_read, audio_fill;
    uint64_t audio_out_frames;
    uint64_t audio_played_frames;
    int64_t first_audio_pts_ns;
    bool has_first_audio_pts;
    uint64_t frame_dur_ns, frame_seq, play_ns, next_due_ns, cur_pts_ns;
    int64_t base_pts_ns;
    bool has_base_pts, has_frame, has_next_frame, eof_pending, paused, eof, draining;
};

static int deny_io_open(struct AVFormatContext *s, AVIOContext **pb, const char *url,
                       int flags, AVDictionary **options)
{
    (void)s;
    (void)pb;
    (void)url;
    (void)flags;
    (void)options;
    return AVERROR(EPERM);
}

static int mem_read_packet(void *opaque, uint8_t *buf, int buf_size)
{
    struct inq_video_player *p = opaque;
    if (p->raw_pos >= p->raw_len)
        return AVERROR_EOF;
    if (buf_size <= 0)
        return 0;
    size_t count = p->raw_len - p->raw_pos;
    if (count > (size_t)buf_size)
        count = (size_t)buf_size;
    memcpy(buf, p->raw + p->raw_pos, count);
    p->raw_pos += count;
    return (int)count;
}

static int64_t mem_seek(void *opaque, int64_t offset, int whence)
{
    struct inq_video_player *p = opaque;
    int64_t len = (int64_t)p->raw_len;
    int64_t base;
    switch (whence & ~AVSEEK_FORCE) {
    case AVSEEK_SIZE: return len;
    case SEEK_SET: base = 0; break;
    case SEEK_CUR: base = (int64_t)p->raw_pos; break;
    case SEEK_END: base = len; break;
    default: return -1;
    }
    if (offset < -base || offset > len - base)
        return -1;
    p->raw_pos = (size_t)(base + offset);
    return base + offset;
}

static uint64_t add_ns(uint64_t a, uint64_t b)
{
    return b > UINT64_MAX - a ? UINT64_MAX : a + b;
}

static bool audio_frame_pts_ns(const struct inq_video_player *p,
                               const AVFrame *frame, int64_t *out_ns)
{
    const AVRational ns_q = { 1, 1000000000 };
    if (!frame || p->audio_stream < 0 ||
        frame->best_effort_timestamp == AV_NOPTS_VALUE)
        return false;
    *out_ns = av_rescale_q(frame->best_effort_timestamp,
                           p->fmt->streams[p->audio_stream]->time_base, ns_q);
    return true;
}

static size_t audio_frames_from_ns(uint64_t ns, size_t limit)
{
    uint64_t frames = (ns / 1000000000ULL) * INQ_VIDEO_AUDIO_RATE +
                      ((ns % 1000000000ULL) * INQ_VIDEO_AUDIO_RATE) / 1000000000ULL;
    return frames > limit ? limit : (size_t)frames;
}

static void push_audio_silence(struct inq_video_player *p, size_t frames)
{
    size_t available = INQ_VIDEO_AUDIO_RING_FRAMES - p->audio_fill;
    size_t write = (p->audio_read + p->audio_fill) % INQ_VIDEO_AUDIO_RING_FRAMES;
    if (frames > available)
        frames = available;
    for (size_t i = 0; i < frames; ++i) {
        p->audio_ring[write * 2u] = 0;
        p->audio_ring[write * 2u + 1u] = 0;
        write = (write + 1u) % INQ_VIDEO_AUDIO_RING_FRAMES;
    }
    p->audio_fill += frames;
    p->audio_out_frames += frames;
}

static void prepend_audio_silence_or_trim(struct inq_video_player *p)
{
    if (!p->has_first_audio_pts)
        return;
    p->has_first_audio_pts = false;
    int64_t delta_ns = av_sat_sub64(p->first_audio_pts_ns, p->base_pts_ns);
    if (delta_ns > 20000000LL) {
        size_t gap = audio_frames_from_ns((uint64_t)delta_ns, INQ_VIDEO_AUDIO_MAX_GAP);
        size_t queued = p->audio_fill;
        size_t available = INQ_VIDEO_AUDIO_RING_FRAMES - queued;
        if (gap > available)
            gap = available;
        /* Prepend into free slots before the read cursor. */
        p->audio_read = (p->audio_read + INQ_VIDEO_AUDIO_RING_FRAMES - gap) %
                        INQ_VIDEO_AUDIO_RING_FRAMES;
        p->audio_fill = 0u;
        push_audio_silence(p, gap);
        p->audio_fill += queued;
    } else if (delta_ns < -20000000LL) {
        size_t trim = audio_frames_from_ns(0u - (uint64_t)delta_ns, p->audio_fill);
        p->audio_read = (p->audio_read + trim) % INQ_VIDEO_AUDIO_RING_FRAMES;
        p->audio_fill -= trim;
        p->audio_out_frames = p->audio_out_frames >= trim ? p->audio_out_frames - trim : 0u;
    }
}

static void convert_audio(struct inq_video_player *p, const AVFrame *frame)
{
    int16_t samples[4096 * 2];
    uint8_t *out[] = { (uint8_t *)samples };
    const uint8_t **in = frame ? (const uint8_t **)frame->extended_data : NULL;
    int count = frame ? frame->nb_samples : 0;
    bool first_chunk = true;
    size_t drop_frames = 0u;
    for (;;) {
        if (first_chunk) {
            int64_t pts_ns = 0;
            first_chunk = false;
            if (audio_frame_pts_ns(p, frame, &pts_ns)) {
                if (p->has_base_pts) {
                    int64_t rel_ns = av_sat_sub64(pts_ns, p->base_pts_ns);
                    int64_t expected_ns = p->audio_out_frames <= (uint64_t)INT64_MAX
                        ? av_rescale_rnd((int64_t)p->audio_out_frames, 1000000000,
                                         INQ_VIDEO_AUDIO_RATE, AV_ROUND_DOWN)
                        : INT64_MAX;
                    if (expected_ns < 0)
                        expected_ns = INT64_MAX;
                    int64_t drift_ns = av_sat_sub64(rel_ns, expected_ns);
                    if (drift_ns > 40000000LL) {
                        size_t gap = audio_frames_from_ns((uint64_t)drift_ns,
                                                          INQ_VIDEO_AUDIO_MAX_GAP);
                        push_audio_silence(p, gap);
                    } else if (drift_ns < -40000000LL) {
                        drop_frames = audio_frames_from_ns(0u - (uint64_t)drift_ns, SIZE_MAX);
                    }
                } else if (!p->has_first_audio_pts) {
                    p->first_audio_pts_ns = pts_ns;
                    p->has_first_audio_pts = true;
                }
            }
        }
        int converted = swr_convert(p->swr, out, 4096, in, count);
        if (converted <= 0)
            break;
        size_t skip = drop_frames < (size_t)converted ? drop_frames : (size_t)converted;
        drop_frames -= skip;
        size_t write = (p->audio_read + p->audio_fill) % INQ_VIDEO_AUDIO_RING_FRAMES;
        p->audio_out_frames += (uint64_t)converted;
        for (size_t i = skip; i < (size_t)converted && p->audio_fill < INQ_VIDEO_AUDIO_RING_FRAMES; ++i) {
            memcpy(p->audio_ring + write * 2u, samples + i * 2u, 2u * sizeof(*samples));
            write = (write + 1u) % INQ_VIDEO_AUDIO_RING_FRAMES;
            ++p->audio_fill;
        }
        in = NULL;
        count = 0;
        if (frame && converted < 4096)
            break;
    }
}

static void decode_audio(struct inq_video_player *p, const AVPacket *pkt)
{
    if (avcodec_send_packet(p->actx, pkt) >= 0) {
        while (avcodec_receive_frame(p->actx, p->aframe) >= 0) {
            convert_audio(p, p->aframe);
            av_frame_unref(p->aframe);
        }
    }
    if (!pkt)
        convert_audio(p, NULL);
}

static bool decode_video(struct inq_video_player *p)
{
    for (;;) {
        int ret = avcodec_receive_frame(p->vctx, p->vframe);
        if (ret >= 0)
            return true;
        if (ret != AVERROR(EAGAIN) || p->draining)
            return false;

        ret = av_read_frame(p->fmt, p->pkt);
        if (ret == AVERROR_EOF) {
            p->draining = true;
            if (p->actx)
                decode_audio(p, NULL);
            if (avcodec_send_packet(p->vctx, NULL) < 0)
                return false;
        } else if (ret < 0) {
            return false;
        } else {
            if (p->pkt->stream_index == p->video_stream)
                ret = avcodec_send_packet(p->vctx, p->pkt);
            else if (p->actx && p->pkt->stream_index == p->audio_stream)
                decode_audio(p, p->pkt);
            av_packet_unref(p->pkt);
            if (ret < 0)
                return false;
        }
    }
}

static int64_t frame_pts_ns(const struct inq_video_player *p, const AVFrame *frame)
{
    if (frame->best_effort_timestamp == AV_NOPTS_VALUE)
        return AV_NOPTS_VALUE;
    return av_rescale_q(frame->best_effort_timestamp,
                        p->fmt->streams[p->video_stream]->time_base,
                        (AVRational){ 1, 1000000000 });
}

static bool scale_vframe_to_rgba(struct inq_video_player *p)
{
    AVFrame *frame = p->vframe;
    bool scaled = false;
    if (frame->width == (int)p->w && frame->height == (int)p->h &&
        frame->format == p->pixel_format) {
        const uint8_t *src_data[4] = { frame->data[0], frame->data[1],
                                      frame->data[2], frame->data[3] };
        uint8_t *dst_data[4] = { p->rgba, NULL, NULL, NULL };
        int dst_stride[4] = { (int)p->stride_bytes, 0, 0, 0 };
        scaled = sws_scale(p->sws, src_data, frame->linesize, 0, (int)p->h,
                           dst_data, dst_stride) == (int)p->h;
    }
    av_frame_unref(frame);
    return scaled;
}

static uint64_t compute_next_due_ns(const struct inq_video_player *p, int64_t next_pts_ns)
{
    if (p->has_base_pts && next_pts_ns != AV_NOPTS_VALUE && next_pts_ns >= p->base_pts_ns) {
        uint64_t rel = (uint64_t)next_pts_ns - (uint64_t)p->base_pts_ns;
        if (rel > p->cur_pts_ns) {
            uint64_t delta = rel - p->cur_pts_ns;
            if (delta < 1000000u)
                delta = 1000000u;
            if (delta > 5000000000u)
                delta = 5000000000u;
            return add_ns(p->cur_pts_ns, delta);
        }
    }
    return add_ns(p->cur_pts_ns, p->frame_dur_ns);
}

static void queue_next_frame(struct inq_video_player *p)
{
    if (decode_video(p)) {
        int64_t pts_ns = frame_pts_ns(p, p->vframe);
        if (!p->has_base_pts && pts_ns != AV_NOPTS_VALUE) {
            p->base_pts_ns = pts_ns;
            p->has_base_pts = true;
            prepend_audio_silence_or_trim(p);
        }
        p->has_next_frame = true;
        p->eof_pending = false;
        p->next_due_ns = compute_next_due_ns(p, pts_ns);
    } else {
        p->has_next_frame = false;
        p->eof_pending = true;
        p->next_due_ns = add_ns(p->cur_pts_ns, p->frame_dur_ns);
    }
}

static bool valid_video_dimensions(int width, int height)
{
    return width >= 1 && width <= (int)INQ_VIDEO_MAX_W &&
           height >= 1 && height <= (int)INQ_VIDEO_MAX_H;
}

static AVCodecContext *open_decoder(AVStream *stream, const AVCodec *codec)
{
    const AVCodecParameters *par = stream->codecpar;
    if (!par)
        return NULL;
    AVCodecContext *ctx = avcodec_alloc_context3(codec);
    if (!ctx)
        return NULL;
    if ((par->codec_type == AVMEDIA_TYPE_VIDEO &&
         !valid_video_dimensions(par->width, par->height)) ||
        avcodec_parameters_to_context(ctx, par) < 0) {
        avcodec_free_context(&ctx);
        return NULL;
    }
    if (par->codec_type == AVMEDIA_TYPE_VIDEO)
        ctx->max_pixels = (int64_t)INQ_VIDEO_MAX_W * (int64_t)INQ_VIDEO_MAX_H;
    if (avcodec_open2(ctx, codec, NULL) < 0)
        avcodec_free_context(&ctx);
    return ctx;
}

static bool open_audio(struct inq_video_player *p)
{
    const AVCodec *codec = NULL;
    p->audio_stream = av_find_best_stream(p->fmt, AVMEDIA_TYPE_AUDIO, -1,
                                          p->video_stream, &codec, 0);
    if (p->audio_stream < 0)
        return true;
    p->actx = open_decoder(p->fmt->streams[p->audio_stream], codec);
    if (!p->actx)
        return false;
    AVChannelLayout out_layout;
    av_channel_layout_default(&out_layout, 2);
    int ret = swr_alloc_set_opts2(&p->swr, &out_layout, AV_SAMPLE_FMT_S16, INQ_VIDEO_AUDIO_RATE,
                                 &p->actx->ch_layout, p->actx->sample_fmt,
                                 p->actx->sample_rate, 0, NULL);
    av_channel_layout_uninit(&out_layout);
    if (ret < 0 || !p->swr || swr_init(p->swr) < 0)
        return false;
    p->aframe = av_frame_alloc();
    p->audio_ring = malloc(INQ_VIDEO_AUDIO_RING_FRAMES * 2u * sizeof(*p->audio_ring));
    return p->aframe && p->audio_ring;
}

static struct inq_video_player *open_owned_buffer(uint8_t *raw, size_t len)
{
    av_log_set_level(AV_LOG_QUIET);
    struct inq_video_player *p = calloc(1u, sizeof(*p));
    if (!p) {
        free(raw);
        return NULL;
    }
    p->raw = raw;
    p->raw_len = len;

    uint8_t *avio_buf = av_malloc(32768u);
    if (!avio_buf)
        goto fail;
    p->avio = avio_alloc_context(avio_buf, 32768, 0, p, mem_read_packet, NULL, mem_seek);
    if (!p->avio) {
        av_free(avio_buf);
        goto fail;
    }
    const AVInputFormat *asf = av_find_input_format("asf");
    if (!asf)
        goto fail;
    p->fmt = avformat_alloc_context();
    if (!p->fmt)
        goto fail;
    p->fmt->pb = p->avio;
    p->fmt->flags |= AVFMT_FLAG_CUSTOM_IO;
    p->fmt->io_open = deny_io_open;
    p->fmt->format_whitelist = av_strdup("asf");
    if (!p->fmt->format_whitelist ||
        avformat_open_input(&p->fmt, NULL, asf, NULL) < 0)
        goto fail;
    bool has_video = false;
    for (unsigned int i = 0; i < p->fmt->nb_streams; ++i) {
        const AVCodecParameters *par = p->fmt->streams[i]->codecpar;
        if (par && par->codec_type == AVMEDIA_TYPE_VIDEO) {
            if (!valid_video_dimensions(par->width, par->height))
                goto fail;
            has_video = true;
        }
    }
    if (!has_video || avformat_find_stream_info(p->fmt, NULL) < 0)
        goto fail;

    const AVCodec *codec = NULL;
    p->video_stream = av_find_best_stream(p->fmt, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
    if (p->video_stream < 0)
        goto fail;
    AVStream *stream = p->fmt->streams[p->video_stream];
    p->vctx = open_decoder(stream, codec);
    if (!p->vctx || !valid_video_dimensions(p->vctx->width, p->vctx->height))
        goto fail;
    p->w = (uint32_t)p->vctx->width;
    p->h = (uint32_t)p->vctx->height;
    p->pixel_format = p->vctx->pix_fmt;
    p->stride_bytes = ((p->w * 4u) + 63u) & ~(uint32_t)63u;
    p->rgba = av_mallocz((size_t)p->stride_bytes * (size_t)p->h + 64u);
    p->sws = sws_getContext((int)p->w, (int)p->h, p->pixel_format,
                            (int)p->w, (int)p->h, AV_PIX_FMT_RGBA,
                            SWS_BILINEAR, NULL, NULL, NULL);
    p->pkt = av_packet_alloc();
    p->vframe = av_frame_alloc();
    if (!p->rgba || !p->sws || !p->pkt || !p->vframe || !open_audio(p))
        goto fail;

    AVRational rate = stream->avg_frame_rate;
    if (rate.num <= 0 || rate.den <= 0)
        rate = stream->r_frame_rate;
    int64_t duration = 40000000;
    if (rate.num > 0 && rate.den > 0)
        duration = av_rescale(rate.den, 1000000000, rate.num);
    if (duration < 8000000)
        duration = 8000000;
    if (duration > 250000000)
        duration = 250000000;
    p->frame_dur_ns = (uint64_t)duration;
    if (!decode_video(p))
        goto fail;
    int64_t pts0 = frame_pts_ns(p, p->vframe);
    if (pts0 != AV_NOPTS_VALUE) {
        p->base_pts_ns = pts0;
        p->has_base_pts = true;
        prepend_audio_silence_or_trim(p);
    }
    p->cur_pts_ns = 0u;
    if (!scale_vframe_to_rgba(p))
        goto fail;
    p->has_frame = true;
    p->frame_seq = 1u;
    p->play_ns = 0u;
    queue_next_frame(p);
    return p;

fail:
    inq_video_destroy(p);
    return NULL;
}

struct inq_video_player *inq_video_open_memory(const uint8_t *buf, size_t len)
{
    if (!buf || !len || len > INQ_VFS_MAX_SINGLE_READ)
        return NULL;
    uint8_t *raw = malloc(len);
    if (!raw)
        return NULL;
    memcpy(raw, buf, len);
    return open_owned_buffer(raw, len);
}

struct inq_video_player *inq_video_open_vfs(const struct inq_vfs *vfs, const char *movie_name,
                                           enum inq_lang lang)
{
    if (!vfs || (unsigned)lang > INQ_LANG_ES || !movie_name || !*movie_name ||
        strlen(movie_name) >= 64u || strchr(movie_name, '/') || strchr(movie_name, '\\') ||
        strstr(movie_name, ".."))
        return NULL;
    char vpath[64u + sizeof("video/") - 1u];
    (void)snprintf(vpath, sizeof vpath, "video/%s", movie_name);
    uint8_t *raw = NULL;
    size_t len = 0u;
    if (inq_vfs_read_alloc(vfs, vpath, &raw, &len) != INQ_VFS_OK || !raw || !len ||
        len > INQ_VFS_MAX_SINGLE_READ) {
        free(raw);
        return NULL;
    }
    return open_owned_buffer(raw, len);
}

struct inq_video_player *inq_video_open_gamedata_lang(const char *gamedata_dir, const char *movie_name,
                                                      enum inq_lang lang)
{
    if ((unsigned)lang > INQ_LANG_ES || !gamedata_dir || !*gamedata_dir || strlen(gamedata_dir) > 512u ||
        !movie_name || !*movie_name || strlen(movie_name) >= 64u ||
        strchr(movie_name, '/') || strchr(movie_name, '\\') || strstr(movie_name, ".."))
        return NULL;

    struct inq_vfs *vfs = inq_vfs_create();
    if (!vfs)
        return NULL;
    char archive[512u + 32u];
    snprintf(archive, sizeof(archive), "%s/01_video.dat", gamedata_dir);
    enum inq_vfs_error err = inq_vfs_mount_archive(vfs, archive);
    if (err == INQ_VFS_OK) {
        snprintf(archive, sizeof(archive), "%s/02_patch.dat", gamedata_dir);
        FILE *patch = fopen(archive, "rb");
        if (patch) {
            fclose(patch);
            err = inq_vfs_mount_archive(vfs, archive);
        } else if (errno != ENOENT) {
            err = INQ_VFS_ERR_IO;
        }
    }
    static const char *const overlays[][2] = {
        [INQ_LANG_EN] = { NULL, NULL },
        [INQ_LANG_CZ] = { "03_cz.dat", "03_czpatch.dat" },
        [INQ_LANG_FR] = { "03_fr.dat", "03_frpatch.dat" },
        [INQ_LANG_ES] = { "03_es.dat", "03_espatch.dat" }
    };
    for (size_t i = 0u; err == INQ_VFS_OK && i < 2u && overlays[lang][i]; ++i) {
        snprintf(archive, sizeof archive, "%s/%s", gamedata_dir, overlays[lang][i]);
        FILE *overlay = fopen(archive, "rb");
        if (overlay) {
            fclose(overlay);
            err = inq_vfs_mount_archive(vfs, archive);
        } else if (errno != ENOENT) {
            err = INQ_VFS_ERR_IO;
        }
    }

    struct inq_video_player *player = err == INQ_VFS_OK ? inq_video_open_vfs(vfs, movie_name, lang) : NULL;
    inq_vfs_destroy(vfs);
    return player;
}

struct inq_video_player *inq_video_open_gamedata(const char *gamedata_dir, const char *movie_name)
{
    return inq_video_open_gamedata_lang(gamedata_dir, movie_name, INQ_LANG_EN);
}

void inq_video_destroy(struct inq_video_player *p)
{
    if (!p)
        return;
    swr_free(&p->swr);
    sws_freeContext(p->sws);
    av_packet_free(&p->pkt);
    av_frame_free(&p->vframe);
    av_frame_free(&p->aframe);
    avcodec_free_context(&p->vctx);
    avcodec_free_context(&p->actx);
    avformat_close_input(&p->fmt);
    if (p->avio) {
        av_freep(&p->avio->buffer);
        avio_context_free(&p->avio);
    }
    free(p->raw);
    av_free(p->rgba);
    free(p->audio_ring);
    free(p);
}

bool inq_video_decoder_supported(void) { return true; }
bool inq_video_has_frame(const struct inq_video_player *p) { return p && p->has_frame; }
uint64_t inq_video_frame_seq(const struct inq_video_player *p) { return p ? p->frame_seq : 0u; }
bool inq_video_finished(const struct inq_video_player *p) { return p && p->eof; }
bool inq_video_is_paused(const struct inq_video_player *p) { return p && p->paused; }

bool inq_video_current_frame(const struct inq_video_player *p, struct inq_video_frame *out)
{
    if (!out || !inq_video_has_frame(p))
        return false;
    *out = (struct inq_video_frame){ p->rgba, p->w, p->h, p->stride_bytes };
    return true;
}

void inq_video_set_paused(struct inq_video_player *p, bool paused)
{
    if (p)
        p->paused = paused;
}

bool inq_video_advance_av(struct inq_video_player *p, uint64_t dt_ns, uint64_t queued_audio_frames)
{
    if (!p || p->paused || p->eof)
        return false;
    if (dt_ns > 250000000u)
        dt_ns = 250000000u;
    if (p->actx) {
        uint64_t consumed_frames = p->audio_played_frames > queued_audio_frames ?
            p->audio_played_frames - queued_audio_frames : 0u;
        if (consumed_frames > 0u) {
            uint64_t audio_clock_ns = (consumed_frames / INQ_VIDEO_AUDIO_RATE) * 1000000000ULL +
                ((consumed_frames % INQ_VIDEO_AUDIO_RATE) * 1000000000ULL) / INQ_VIDEO_AUDIO_RATE;
            if (audio_clock_ns > p->play_ns) {
                uint64_t drift = audio_clock_ns - p->play_ns;
                if (drift > 150000000u)
                    p->play_ns = audio_clock_ns;
                else {
                    uint64_t nudge = dt_ns / 4u;
                    if (nudge > drift)
                        nudge = drift;
                    p->play_ns = add_ns(p->play_ns, add_ns(dt_ns, nudge));
                }
            } else {
                uint64_t drift = p->play_ns - audio_clock_ns;
                if (drift > 150000000u)
                    p->play_ns = audio_clock_ns;
                else {
                    uint64_t nudge = dt_ns / 4u;
                    if (nudge > drift)
                        nudge = drift;
                    uint64_t advance = dt_ns > nudge ? dt_ns - nudge : 0u;
                    p->play_ns = add_ns(p->play_ns, advance);
                }
            }
        } else {
            p->play_ns = add_ns(p->play_ns, dt_ns);
        }
    } else {
        p->play_ns = add_ns(p->play_ns, dt_ns);
    }
    uint64_t previous_seq = p->frame_seq;
    while (!p->eof && p->play_ns >= p->next_due_ns) {
        if (!p->has_next_frame) {
            p->eof = true;
            break;
        }
        uint64_t presented_pts = p->next_due_ns;
        p->has_next_frame = false;
        if (!scale_vframe_to_rgba(p)) {
            p->eof = true;
            break;
        }
        p->cur_pts_ns = presented_pts;
        ++p->frame_seq;
        queue_next_frame(p);
    }
    return p->frame_seq != previous_seq || p->eof;
}

bool inq_video_advance(struct inq_video_player *p, uint64_t dt_ns)
{
    return inq_video_advance_av(p, dt_ns, 0u);
}

uint64_t inq_video_next_deadline_ns(const struct inq_video_player *p, uint64_t now_ns)
{
    if (!p || p->paused || p->eof)
        return UINT64_MAX;
    if (p->next_due_ns <= p->play_ns)
        return now_ns;
    return add_ns(now_ns, p->next_due_ns - p->play_ns);
}

size_t inq_video_pop_audio(struct inq_video_player *p, int16_t *dst_stereo, size_t max_frames)
{
    if (!p || !dst_stereo)
        return 0u;
    size_t count = max_frames < p->audio_fill ? max_frames : p->audio_fill;
    for (size_t i = 0; i < count; ++i) {
        memcpy(dst_stereo + i * 2u, p->audio_ring + p->audio_read * 2u,
               2u * sizeof(*dst_stereo));
        p->audio_read = (p->audio_read + 1u) % INQ_VIDEO_AUDIO_RING_FRAMES;
    }
    p->audio_fill -= count;
    p->audio_played_frames += count;
    return count;
}

size_t inq_video_pending_audio(const struct inq_video_player *p)
{
    return p ? p->audio_fill : 0u;
}

#else
bool inq_video_decoder_supported(void) { return false; }

struct inq_video_player *inq_video_open_memory(const uint8_t *buf, size_t len)
{
    (void)buf;
    (void)len;
    return NULL;
}

struct inq_video_player *inq_video_open_vfs(const struct inq_vfs *vfs, const char *movie_name,
                                           enum inq_lang lang)
{
    (void)vfs;
    (void)movie_name;
    (void)lang;
    return NULL;
}

struct inq_video_player *inq_video_open_gamedata_lang(const char *gamedata_dir, const char *movie_name,
                                                      enum inq_lang lang)
{
    (void)gamedata_dir;
    (void)movie_name;
    (void)lang;
    return NULL;
}

struct inq_video_player *inq_video_open_gamedata(const char *gamedata_dir, const char *movie_name)
{
    return inq_video_open_gamedata_lang(gamedata_dir, movie_name, INQ_LANG_EN);
}

void inq_video_destroy(struct inq_video_player *p) { (void)p; }
bool inq_video_has_frame(const struct inq_video_player *p) { (void)p; return false; }
uint64_t inq_video_frame_seq(const struct inq_video_player *p) { (void)p; return 0u; }
bool inq_video_finished(const struct inq_video_player *p) { (void)p; return false; }
bool inq_video_is_paused(const struct inq_video_player *p) { (void)p; return false; }

bool inq_video_current_frame(const struct inq_video_player *p, struct inq_video_frame *out)
{
    (void)p;
    (void)out;
    return false;
}

void inq_video_set_paused(struct inq_video_player *p, bool paused)
{
    (void)p;
    (void)paused;
}

bool inq_video_advance_av(struct inq_video_player *p, uint64_t dt_ns, uint64_t queued_audio_frames)
{
    (void)p;
    (void)dt_ns;
    (void)queued_audio_frames;
    return false;
}

bool inq_video_advance(struct inq_video_player *p, uint64_t dt_ns)
{
    return inq_video_advance_av(p, dt_ns, 0u);
}

uint64_t inq_video_next_deadline_ns(const struct inq_video_player *p, uint64_t now_ns)
{
    (void)p;
    (void)now_ns;
    return UINT64_MAX;
}

size_t inq_video_pop_audio(struct inq_video_player *p, int16_t *dst_stereo, size_t max_frames)
{
    (void)p;
    (void)dst_stereo;
    (void)max_frames;
    return 0u;
}

size_t inq_video_pending_audio(const struct inq_video_player *p)
{
    (void)p;
    return 0u;
}
#endif
