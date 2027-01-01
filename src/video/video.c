/* SPDX-License-Identifier: GPL-3.0-or-later */
#if INQ_HAVE_FFMPEG
#define INQ_VIDEO_LIBAV 1
#endif
#if (!defined(INQ_USE_FFMPEG) || INQ_USE_FFMPEG) && defined(__linux__)
#if !defined(INQ_VIDEO_LIBAV) && (defined(__x86_64__) || defined(__aarch64__))
#define INQ_VIDEO_LINUX_CLI 1
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#endif
#endif

#include "video/video.h"

#if defined(INQ_VIDEO_LIBAV) || defined(INQ_VIDEO_LINUX_CLI)
#include "vfs/vfs.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#endif

#ifdef INQ_VIDEO_LIBAV
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/channel_layout.h>
#include <libavutil/common.h>
#include <libavutil/mathematics.h>
#include <libavutil/mem.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>

#elif defined(INQ_VIDEO_LINUX_CLI)
#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <glob.h>
#include <inttypes.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stddef.h>
#include <time.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#if defined(__has_include)
#if __has_include(<linux/landlock.h>)
#include <linux/landlock.h>
#define INQ_HAVE_LANDLOCK_HEADER 1
#endif
#endif
#ifndef INQ_HAVE_LANDLOCK_HEADER
#define LANDLOCK_CREATE_RULESET_VERSION (1U << 0)
#define LANDLOCK_RULE_PATH_BENEATH 1
#define LANDLOCK_ACCESS_FS_EXECUTE (1ULL << 0)
#define LANDLOCK_ACCESS_FS_WRITE_FILE (1ULL << 1)
#define LANDLOCK_ACCESS_FS_READ_FILE (1ULL << 2)
#define LANDLOCK_ACCESS_FS_READ_DIR (1ULL << 3)
#define LANDLOCK_ACCESS_FS_REMOVE_DIR (1ULL << 4)
#define LANDLOCK_ACCESS_FS_REMOVE_FILE (1ULL << 5)
#define LANDLOCK_ACCESS_FS_MAKE_CHAR (1ULL << 6)
#define LANDLOCK_ACCESS_FS_MAKE_DIR (1ULL << 7)
#define LANDLOCK_ACCESS_FS_MAKE_REG (1ULL << 8)
#define LANDLOCK_ACCESS_FS_MAKE_SOCK (1ULL << 9)
#define LANDLOCK_ACCESS_FS_MAKE_FIFO (1ULL << 10)
#define LANDLOCK_ACCESS_FS_MAKE_BLOCK (1ULL << 11)
#define LANDLOCK_ACCESS_FS_MAKE_SYM (1ULL << 12)
#define LANDLOCK_ACCESS_FS_REFER (1ULL << 13)
#define LANDLOCK_ACCESS_FS_TRUNCATE (1ULL << 14)
struct landlock_ruleset_attr { uint64_t handled_access_fs; };
struct landlock_path_beneath_attr {
    uint64_t allowed_access;
    int32_t parent_fd;
} __attribute__((packed));
#endif
#ifndef LANDLOCK_ACCESS_FS_REFER
#define LANDLOCK_ACCESS_FS_REFER (1ULL << 13)
#endif
#ifndef LANDLOCK_ACCESS_FS_TRUNCATE
#define LANDLOCK_ACCESS_FS_TRUNCATE (1ULL << 14)
#endif
#include <sys/prctl.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/vfs.h>
#include <sys/wait.h>
#include <unistd.h>
#ifndef SYS_landlock_create_ruleset
#define SYS_landlock_create_ruleset 444
#endif
#ifndef SYS_landlock_add_rule
#define SYS_landlock_add_rule 445
#endif
#ifndef SYS_landlock_restrict_self
#define SYS_landlock_restrict_self 446
#endif
#ifndef SYS_execveat
#if defined(__x86_64__)
#define SYS_execveat 322
#else
#define SYS_execveat 281
#endif
#endif
#ifndef SYS_seccomp
#if defined(__x86_64__)
#define SYS_seccomp 317
#else
#define SYS_seccomp 277
#endif
#endif
#ifndef SYS_close_range
#define SYS_close_range 436
#endif
#ifndef AT_EMPTY_PATH
#define AT_EMPTY_PATH 0x1000
#endif
#endif

const char *inq_video_name(void)
{
    return "video";
}

unsigned int inq_video_api_version(void)
{
    return 1u;
}

#if defined(INQ_VIDEO_LIBAV) || defined(INQ_VIDEO_LINUX_CLI)
#define INQ_VIDEO_AUDIO_RING_FRAMES 65536u
#define INQ_VIDEO_AUDIO_RING_MAX_FRAMES 4194304u
#define INQ_VIDEO_AUDIO_RATE 44100u
#define INQ_VIDEO_AUDIO_MAX_GAP (INQ_VIDEO_AUDIO_RATE * 5u)

static uint64_t add_ns(uint64_t a, uint64_t b)
{
    return b > UINT64_MAX - a ? UINT64_MAX : a + b;
}
#endif

#ifdef INQ_VIDEO_LIBAV
struct inq_asf_source {
    uint8_t *data;
    size_t length, position;
    AVIOContext *io;
    AVFormatContext *format;
};

struct inq_video_player {
    struct inq_asf_source video_source, audio_source;
    uint8_t *rgba;
    bool separate_audio_eof;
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
    size_t audio_read, audio_fill, audio_cap;
    uint64_t audio_out_frames;
    uint64_t audio_played_frames;
    uint64_t last_audio_consumed;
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
    struct inq_asf_source *source = opaque;
    if (source->position >= source->length)
        return AVERROR_EOF;
    if (buf_size <= 0)
        return 0;
    size_t count = source->length - source->position;
    if (count > (size_t)buf_size)
        count = (size_t)buf_size;
    memcpy(buf, source->data + source->position, count);
    source->position += count;
    return (int)count;
}

static int64_t mem_seek(void *opaque, int64_t offset, int whence)
{
    struct inq_asf_source *source = opaque;
    int64_t len = (int64_t)source->length;
    int64_t base;
    switch (whence & ~AVSEEK_FORCE) {
    case AVSEEK_SIZE: return len;
    case SEEK_SET: base = 0; break;
    case SEEK_CUR: base = (int64_t)source->position; break;
    case SEEK_END: base = len; break;
    default: return -1;
    }
    if (offset < -base || offset > len - base)
        return -1;
    source->position = (size_t)(base + offset);
    return base + offset;
}

static bool open_asf_source(struct inq_asf_source *source, uint8_t *data, size_t length)
{
    source->data = data;
    source->length = length;
    uint8_t *buf = av_malloc(32768u);
    if (!buf)
        return false;
    source->io = avio_alloc_context(buf, 32768, 0, source, mem_read_packet, NULL, mem_seek);
    if (!source->io) {
        av_free(buf);
        return false;
    }
    const AVInputFormat *asf = av_find_input_format("asf");
    source->format = avformat_alloc_context();
    if (!asf || !source->format)
        return false;
    source->format->pb = source->io;
    source->format->flags |= AVFMT_FLAG_CUSTOM_IO;
    source->format->io_open = deny_io_open;
    source->format->format_whitelist = av_strdup("asf");
    return source->format->format_whitelist &&
        avformat_open_input(&source->format, NULL, asf, NULL) >= 0;
}

static void close_asf_source(struct inq_asf_source *source)
{
    avformat_close_input(&source->format);
    if (source->io) {
        av_freep(&source->io->buffer);
        avio_context_free(&source->io);
    }
}

static bool audio_frame_pts_ns(const struct inq_video_player *p,
                               const AVFrame *frame, int64_t *out_ns)
{
    const AVRational ns_q = { 1, 1000000000 };
    if (!frame || p->audio_stream < 0 ||
        frame->best_effort_timestamp == AV_NOPTS_VALUE)
        return false;
    const AVFormatContext *format = p->audio_source.format ?
        p->audio_source.format : p->video_source.format;
    *out_ns = av_rescale_q(frame->best_effort_timestamp,
                           format->streams[p->audio_stream]->time_base, ns_q);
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

/* The WMA Pro intro interleaves audio in large bursts. Read ahead from a
 * second cursor into the same ASF buffer so the PCM queue does not run dry
 * while the video decoder waits for the audio clock. */
static void fill_separate_audio(struct inq_video_player *p)
{
    if (!p->audio_source.format || p->separate_audio_eof)
        return;
    for (unsigned int i = 0u; i < 128u && p->audio_fill < p->audio_cap / 4u; ++i) {
        if (av_read_frame(p->audio_source.format, p->pkt) < 0) {
            decode_audio(p, NULL);
            p->separate_audio_eof = true;
            return;
        }
        if (p->pkt->stream_index == p->audio_stream)
            decode_audio(p, p->pkt);
        av_packet_unref(p->pkt);
    }
}

static bool decode_video(struct inq_video_player *p)
{
    for (;;) {
        int ret = avcodec_receive_frame(p->vctx, p->vframe);
        if (ret >= 0)
            return true;
        if (ret != AVERROR(EAGAIN) || p->draining)
            return false;

        ret = av_read_frame(p->video_source.format, p->pkt);
        if (ret == AVERROR_EOF) {
            p->draining = true;
            if (p->actx && !p->audio_source.format)
                decode_audio(p, NULL);
            if (avcodec_send_packet(p->vctx, NULL) < 0)
                return false;
        } else if (ret < 0) {
            return false;
        } else {
            if (p->pkt->stream_index == p->video_stream)
                ret = avcodec_send_packet(p->vctx, p->pkt);
            else if (p->actx && !p->audio_source.format &&
                     p->pkt->stream_index == p->audio_stream)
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
                        p->video_source.format->streams[p->video_stream]->time_base,
                        (AVRational){ 1, 1000000000 });
}

static bool present_video_frame(struct inq_video_player *p)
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
    AVFormatContext *format = p->video_source.format;
    p->audio_stream = av_find_best_stream(format, AVMEDIA_TYPE_AUDIO, -1,
                                          p->video_stream, &codec, 0);
    if (p->audio_stream < 0)
        return true;
    AVStream *stream = format->streams[p->audio_stream];
    p->actx = open_decoder(stream, codec);
    if (!p->actx)
        return false;
    if (p->actx->codec_id == AV_CODEC_ID_WMAPRO) {
        if (!open_asf_source(&p->audio_source, p->video_source.data, p->video_source.length))
            return false;
        AVFormatContext *separate = p->audio_source.format;
        if ((unsigned int)p->audio_stream >= separate->nb_streams ||
            separate->streams[p->audio_stream]->codecpar->codec_id != AV_CODEC_ID_WMAPRO)
            return false;
        for (unsigned int i = 0; i < separate->nb_streams; ++i) {
            if (i != (unsigned int)p->audio_stream)
                separate->streams[i]->discard = AVDISCARD_ALL;
        }
        stream->discard = AVDISCARD_ALL;
    }
    AVChannelLayout out_layout;
    av_channel_layout_default(&out_layout, 2);
    int ret = swr_alloc_set_opts2(&p->swr, &out_layout, AV_SAMPLE_FMT_S16, INQ_VIDEO_AUDIO_RATE,
                                 &p->actx->ch_layout, p->actx->sample_fmt,
                                 p->actx->sample_rate, 0, NULL);
    av_channel_layout_uninit(&out_layout);
    if (ret < 0 || !p->swr || swr_init(p->swr) < 0)
        return false;
    p->aframe = av_frame_alloc();
    p->audio_cap = INQ_VIDEO_AUDIO_RING_FRAMES;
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
    if (!open_asf_source(&p->video_source, raw, len))
        goto fail;
    AVFormatContext *format = p->video_source.format;
    bool has_video = false;
    for (unsigned int i = 0; i < format->nb_streams; ++i) {
        const AVCodecParameters *par = format->streams[i]->codecpar;
        if (par && par->codec_type == AVMEDIA_TYPE_VIDEO) {
            if (!valid_video_dimensions(par->width, par->height))
                goto fail;
            has_video = true;
        }
    }
    if (!has_video || avformat_find_stream_info(format, NULL) < 0)
        goto fail;

    const AVCodec *codec = NULL;
    p->video_stream = av_find_best_stream(format, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
    if (p->video_stream < 0)
        goto fail;
    AVStream *stream = format->streams[p->video_stream];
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
    if (!present_video_frame(p))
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
    close_asf_source(&p->audio_source);
    close_asf_source(&p->video_source);
    free(p->video_source.data);
    av_free(p->rgba);
    free(p->audio_ring);
    free(p);
}

/* Match video.h: report full Inquisitor cutscene corpus support (ASF + WMV2/WMV3 + WMAv2/WMAPro). */
bool inq_video_decoder_supported(void)
{
    return av_find_input_format("asf") != NULL &&
           avcodec_find_decoder(AV_CODEC_ID_WMV2) != NULL &&
           avcodec_find_decoder(AV_CODEC_ID_WMV3) != NULL &&
           avcodec_find_decoder(AV_CODEC_ID_WMAV2) != NULL &&
           avcodec_find_decoder(AV_CODEC_ID_WMAPRO) != NULL;
}
static bool player_has_audio(const struct inq_video_player *p) { return p->actx != NULL; }
static bool player_audio_eof(const struct inq_video_player *p)
{
    return p->audio_source.format ? p->separate_audio_eof : p->draining;
}

#elif defined(INQ_VIDEO_LINUX_CLI)
#define INQ_VIDEO_AUDIO_SPILL_MAX_BYTES (256ULL * 1024ULL * 1024ULL)
#define INQ_VIDEO_AUDIO_CHUNK_BYTES 8192u

struct inq_video_player {
    uint8_t *rgba, *next_rgba;
    uint32_t w, h, stride_bytes;
    int vfd, afd, mfd;
    pid_t pid;
    int16_t *audio_ring;
    size_t audio_read, audio_fill, audio_cap;
    int audio_spill_fd;
    uint64_t audio_spill_read_off, audio_spill_fill, audio_spill_cap;
    bool audio_spill_failed;
    uint8_t audio_spill_pending[INQ_VIDEO_AUDIO_CHUNK_BYTES];
    size_t audio_spill_pending_off, audio_spill_pending_len;
    uint8_t audio_rem[4];
    size_t audio_rem_len;
    size_t vrow_index, vrow_offset;
    /* Overall I/O liveness: only five seconds without pipe progress aborts decoding,
       allowing audio tails and sparse video gaps without discarding later frames. */
    uint64_t io_stall_start_ns, exit_wait_start_ns;
    uint64_t audio_played_frames, last_audio_consumed;
    uint64_t frame_dur_ns, frame_seq, play_ns, next_due_ns, cur_pts_ns;
    bool has_audio, has_frame, has_next_frame, paused, eof, draining, has_io_stall, vframe_eof;
    bool has_exit_wait;
    char meta_buf[256];
    size_t meta_len;
    int64_t *pts_ring;
    size_t pts_read, pts_fill, pts_cap;
    int64_t base_pts_ns;
    bool has_base_pts, has_next_pts;
    int64_t next_pts_ns;
};

static bool player_has_audio(const struct inq_video_player *p) { return p->has_audio; }
static bool player_audio_eof(const struct inq_video_player *p) { return p->afd < 0; }

static bool trusted_directory(int fd)
{
    struct stat st;
    return fstat(fd, &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == 0 &&
           (st.st_mode & 0022u) == 0u;
}

static uint16_t read_u16le(const uint8_t *buf);
static bool probe_ffmpeg_sandbox(int exec_fd);

enum trusted_path_kind { TRUSTED_DIRECTORY, TRUSTED_REGULAR, TRUSTED_EXECUTABLE };

static int open_trusted_entry_fd(const char *path, int max_links, enum trusted_path_kind kind)
{
    if (!path || path[0] != '/')
        return -1;
    int dir_fd = open("/", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dir_fd < 0)
        return -1;
    if (!trusted_directory(dir_fd))
        goto fail;
    char cur_path[PATH_MAX] = "/";
    const char *p = path;
    while (*p) {
        while (*p == '/')
            ++p;
        if (!*p)
            break;
        const char *end = strchr(p, '/');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        char comp[PATH_MAX];
        if (len >= sizeof comp)
            goto fail;
        memcpy(comp, p, len);
        comp[len] = '\0';
        const char *suffix = end ? end : p + len;
        if (strcmp(comp, ".") == 0) {
            p = suffix;
            continue;
        }
        if (strcmp(comp, "..") == 0) {
            int next = openat(dir_fd, "..", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (next < 0)
                goto fail;
            if (!trusted_directory(next)) {
                close(next);
                goto fail;
            }
            char *last = strrchr(cur_path, '/');
            if (last == cur_path)
                cur_path[1] = '\0';
            else
                *last = '\0';
            close(dir_fd);
            dir_fd = next;
            p = suffix;
            continue;
        }
        struct stat st;
        if (fstatat(dir_fd, comp, &st, AT_SYMLINK_NOFOLLOW) != 0)
            goto fail;
        if (S_ISLNK(st.st_mode)) {
            char target[PATH_MAX], combined[PATH_MAX];
            if (st.st_uid != 0 || max_links <= 0)
                goto fail;
            ssize_t n = readlinkat(dir_fd, comp, target, sizeof target - 1u);
            if (n <= 0 || (size_t)n >= sizeof target - 1u)
                goto fail;
            target[n] = '\0';
            int written = target[0] == '/' ?
                snprintf(combined, sizeof combined, "%s%s", target, suffix) :
                snprintf(combined, sizeof combined, "%s/%s%s", cur_path, target, suffix);
            if (written < 0 || (size_t)written >= sizeof combined)
                goto fail;
            close(dir_fd);
            return open_trusted_entry_fd(combined, max_links - 1, kind);
        }
        if (*suffix || kind == TRUSTED_DIRECTORY) {
            int next = openat(dir_fd, comp, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (next < 0)
                goto fail;
            if (!trusted_directory(next)) {
                close(next);
                goto fail;
            }
            size_t used = strlen(cur_path);
            int written = snprintf(cur_path + used, sizeof cur_path - used, "%s%s",
                                   used == 1u ? "" : "/", comp);
            if (written < 0 || (size_t)written >= sizeof cur_path - used) {
                close(next);
                goto fail;
            }
            close(dir_fd);
            dir_fd = next;
            p = suffix;
            continue;
        }
        if (!S_ISREG(st.st_mode) || (kind == TRUSTED_EXECUTABLE && strcmp(cur_path, "/") == 0))
            goto fail;
        int fd = openat(dir_fd, comp, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
        if (fd < 0)
            goto fail;
        uint8_t ehdr[20];
#if defined(__x86_64__)
        const uint16_t machine = 62u;
#else
        const uint16_t machine = 183u;
#endif
        bool valid = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == 0 &&
                     (st.st_mode & 0022u) == 0u;
        if (valid && kind == TRUSTED_EXECUTABLE)
            valid = (st.st_mode & 0111u) != 0u &&
                    faccessat(dir_fd, comp, X_OK, AT_SYMLINK_NOFOLLOW) == 0 &&
                    pread(fd, ehdr, sizeof ehdr, 0) == (ssize_t)sizeof ehdr &&
                    memcmp(ehdr, "\x7f" "ELF", 4u) == 0 &&
                    ehdr[4] == 2u && ehdr[5] == 1u && read_u16le(ehdr + 18) == machine;
        close(dir_fd);
        if (!valid) {
            close(fd);
            return -1;
        }
        return fd;
    }
    if (kind == TRUSTED_DIRECTORY)
        return dir_fd;
fail:
    close(dir_fd);
    return -1;
}

static int open_trusted_path_fd(const char *path, int max_links)
{
    return open_trusted_entry_fd(path, max_links, TRUSTED_EXECUTABLE);
}

static int open_trusted_dir_fd(const char *path, int max_links)
{
    return open_trusted_entry_fd(path, max_links, TRUSTED_DIRECTORY);
}

static int open_trusted_regular_fd(const char *path, int max_links)
{
    return open_trusted_entry_fd(path, max_links, TRUSTED_REGULAR);
}

static bool trusted_directory_subtree(int dir_fd, unsigned int depth)
{
    if (depth > 16u || !trusted_directory(dir_fd))
        return false;
    int scan_fd = dup(dir_fd);
    if (scan_fd < 0)
        return false;
    DIR *dir = fdopendir(scan_fd);
    if (!dir) {
        close(scan_fd);
        return false;
    }
    bool trusted = false;
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) {
            trusted = errno == 0;
            break;
        }
        const char *name = entry->d_name;
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
            continue;
        struct stat st;
        if (fstatat(dir_fd, name, &st, AT_SYMLINK_NOFOLLOW) != 0 || st.st_uid != 0)
            break;
        if (S_ISLNK(st.st_mode))
            continue;
        if ((st.st_mode & 0022u) != 0u)
            break;
        if (S_ISREG(st.st_mode))
            continue;
        if (!S_ISDIR(st.st_mode))
            break;
        int child_fd = openat(dir_fd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (child_fd < 0)
            break;
        bool child_trusted = trusted_directory_subtree(child_fd, depth + 1u);
        close(child_fd);
        if (!child_trusted)
            break;
    }
    return closedir(dir) == 0 && trusted;
}

static int open_trusted_ffmpeg_fd(void)
{
    const char *path = getenv("PATH");
    if (!path)
        path = "/usr/local/bin:/usr/bin";

    for (;;) {
        const char *end = strchr(path, ':');
        size_t len = end ? (size_t)(end - path) : strlen(path);
        if (len > 0u && path[0] == '/' && len <= INT_MAX) {
            char cand[PATH_MAX];
            int n = snprintf(cand, sizeof cand, "%.*s/ffmpeg", (int)len, path);
            if (n >= 0 && (size_t)n < sizeof cand) {
                int fd = open_trusted_path_fd(cand, 16);
                if (fd >= 0)
                    return fd;
            }
        }
        if (!end)
            return -1;
        path = end + 1;
    }
}

static int open_temp_dir(void)
{
    const char *dir = getenv("TMPDIR");
    if (!dir || !*dir)
        return -1;
    char *real = realpath(dir, NULL);
    if (!real)
        return -1;
    struct stat st, tmp_st;
    struct statfs sfs;
    char *tmp_real = realpath("/tmp", NULL);
    size_t tmp_len = tmp_real ? strlen(tmp_real) : 0u;
    bool allowed = strcmp(real, "/tmp") != 0 && strncmp(real, "/tmp/", 5u) != 0 &&
                   !(tmp_real && (strcmp(real, tmp_real) == 0 ||
                     (strncmp(real, tmp_real, tmp_len) == 0 && real[tmp_len] == '/')));
    int dfd = allowed ? open(real, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC) : -1;
    free(real);
    if (dfd < 0) {
        free(tmp_real);
        return -1;
    }
    char fdpath[64], actual[PATH_MAX];
    int path_len = snprintf(fdpath, sizeof fdpath, "/proc/self/fd/%d", dfd);
    ssize_t n = path_len > 0 && (size_t)path_len < sizeof fdpath ?
        readlink(fdpath, actual, sizeof actual - 1u) : -1;
    allowed = n > 0 && (size_t)n < sizeof actual - 1u && actual[0] == '/';
    if (allowed) {
        actual[n] = '\0';
        size_t len = (size_t)n;
        allowed = !(len >= 10u && strcmp(actual + len - 10u, " (deleted)") == 0) &&
                  strcmp(actual, "/tmp") != 0 && strncmp(actual, "/tmp/", 5u) != 0 &&
                  !(tmp_real && (strcmp(actual, tmp_real) == 0 ||
                    (strncmp(actual, tmp_real, tmp_len) == 0 && actual[tmp_len] == '/')));
    }
    free(tmp_real);
    if (allowed && fstat(dfd, &st) == 0 && S_ISDIR(st.st_mode) &&
        faccessat(dfd, ".", W_OK | X_OK, 0) == 0 &&
        !(stat("/tmp", &tmp_st) == 0 && st.st_dev == tmp_st.st_dev &&
          st.st_ino == tmp_st.st_ino) &&
        fstatfs(dfd, &sfs) == 0 && sfs.f_type != 0x01021994L &&
        sfs.f_type != 0x858458f6L)
        return dfd;
    close(dfd);
    return -1;
}

static int create_mem_input_fd(const uint8_t *raw, size_t len);

static bool mem_input_supported(void)
{
    static const uint8_t byte = 0u;
    int fd = create_mem_input_fd(&byte, 1u);
    if (fd >= 0) {
        close(fd);
        return true;
    }
    return false;
}

bool inq_video_decoder_supported(void)
{
    long abi = syscall(SYS_landlock_create_ruleset, NULL, 0, LANDLOCK_CREATE_RULESET_VERSION);
    if (abi < 3)
        return false;
    int fd = open_trusted_ffmpeg_fd();
    if (fd < 0)
        return false;
    bool supported = probe_ffmpeg_sandbox(fd);
    close(fd);
    return supported && mem_input_supported();
}

static uint16_t read_u16le(const uint8_t *buf)
{
    return (uint16_t)((uint16_t)buf[0] | ((uint16_t)buf[1] << 8));
}

static uint32_t read_u32le(const uint8_t *buf)
{
    return (uint32_t)read_u16le(buf) | ((uint32_t)read_u16le(buf + 2) << 16);
}

static uint64_t read_u64le(const uint8_t *buf)
{
    return (uint64_t)read_u32le(buf) | ((uint64_t)read_u32le(buf + 4) << 32);
}

static bool parse_asf_stream_props(const uint8_t *obj, uint64_t osz, uint32_t *w,
                                   uint32_t *h, unsigned int *video_stream_num, bool *has_audio)
{
    static const uint8_t video_guid[] = {
        0xc0, 0xef, 0x19, 0xbc, 0x4d, 0x5b, 0xcf, 0x11, 0xa8, 0xfd, 0x00, 0x80, 0x5f, 0x5c, 0x44, 0x2b
    };
    static const uint8_t audio_guid[] = {
        0x40, 0x9e, 0x69, 0xf8, 0x4d, 0x5b, 0xcf, 0x11, 0xa8, 0xfd, 0x00, 0x80, 0x5f, 0x5c, 0x44, 0x2b
    };
    if (osz < 78u)
        return false;
    if (memcmp(obj + 24, video_guid, sizeof video_guid) == 0) {
        uint32_t type_len = read_u32le(obj + 64);
        if (type_len > osz - 78u || type_len < 11u + 40u)
            return false;
        uint16_t fmt_len = read_u16le(obj + 78 + 9);
        if (fmt_len < 40u || (size_t)fmt_len > type_len - 11u)
            return false;
        uint32_t bi_size = read_u32le(obj + 89);
        if (bi_size < 40u || bi_size > fmt_len)
            return false;
        uint32_t enc_w = read_u32le(obj + 78), enc_h = read_u32le(obj + 82);
        uint32_t bi_w = read_u32le(obj + 93), bi_h = read_u32le(obj + 97);
        if (bi_h == 0x80000000u)
            return false;
        if (bi_h > INT32_MAX)
            bi_h = 0u - bi_h;
        if (!enc_w || enc_w > INQ_VIDEO_MAX_W || !enc_h || enc_h > INQ_VIDEO_MAX_H ||
            enc_w != bi_w || enc_h != bi_h)
            return false;
        if (!*w) {
            *w = enc_w;
            *h = enc_h;
            *video_stream_num = read_u16le(obj + 72) & 0x7fu;
        }
    } else if (memcmp(obj + 24, audio_guid, sizeof audio_guid) == 0) {
        *has_audio = true;
    }
    return true;
}

static bool parse_asf_header(const uint8_t *buf, size_t len, uint32_t *out_w,
                             uint32_t *out_h, uint64_t *out_frame_dur_ns,
                             bool *out_has_audio)
{
    static const uint8_t header_guid[] = {
        0x30, 0x26, 0xb2, 0x75, 0x8e, 0x66, 0xcf, 0x11, 0xa6, 0xd9, 0x00, 0xaa, 0x00, 0x62, 0xce, 0x6c
    };
    static const uint8_t stream_guid[] = {
        0x91, 0x07, 0xdc, 0xb7, 0xb7, 0xa9, 0xcf, 0x11, 0x8e, 0xe6, 0x00, 0xc0, 0x0c, 0x20, 0x53, 0x65
    };
    static const uint8_t extension_guid[] = {
        0xb5, 0x03, 0xbf, 0x5f, 0x2e, 0xa9, 0xcf, 0x11, 0x8e, 0xe3, 0x00, 0xc0, 0x0c, 0x20, 0x53, 0x65
    };
    static const uint8_t extended_stream_guid[] = {
        0xcb, 0xa5, 0xe6, 0x14, 0x72, 0xc6, 0x32, 0x43, 0x83, 0x99, 0xa9, 0x69, 0x52, 0x06, 0x5b, 0x5a
    };

    if (len < 30u || memcmp(buf, header_guid, sizeof header_guid) != 0)
        return false;
    uint64_t header_size = read_u64le(buf + 16);
    if (header_size < 30u || header_size > len)
        return false;
    uint32_t obj_count = read_u32le(buf + 24);
    if (obj_count > (header_size - 30u) / 24u)
        return false;

    /* Header extensions can precede the stream properties they describe. */
    uint64_t frame_times[128] = { 0u };
    uint32_t w = 0u, h = 0u;
    unsigned int video_stream_num = 0u;
    bool has_audio = false;
    size_t pos = 30u;
    for (uint32_t i = 0u; i < obj_count; ++i) {
        const uint8_t *obj = buf + pos;
        if (header_size - pos < 24u)
            return false;
        uint64_t osz = read_u64le(obj + 16);
        if (osz < 24u || osz > header_size - pos)
            return false;

        if (memcmp(obj, stream_guid, sizeof stream_guid) == 0) {
            if (!parse_asf_stream_props(obj, osz, &w, &h, &video_stream_num, &has_audio))
                return false;
        } else if (memcmp(obj, extension_guid, sizeof extension_guid) == 0) {
            if (osz < 46u)
                return false;
            size_t remaining = read_u32le(obj + 42);
            if (remaining > osz - 46u)
                return false;
            const uint8_t *ep = obj + 46;
            while (remaining > 0u) {
                if (remaining < 24u)
                    return false;
                uint64_t sub = read_u64le(ep + 16);
                if (sub < 24u || sub > remaining)
                    return false;
                if (sub >= 88u && memcmp(ep, extended_stream_guid, sizeof extended_stream_guid) == 0) {
                    unsigned int stream_num = read_u16le(ep + 72) & 0x7fu;
                    uint64_t atpf = read_u64le(ep + 76);
                    if (atpf > 0u && atpf <= 25000000u)
                        frame_times[stream_num] = atpf;
                    unsigned int names = read_u16le(ep + 84), exts = read_u16le(ep + 86);
                    const uint8_t *sp = ep + 88;
                    size_t left = (size_t)sub - 88u;
                    for (unsigned int j = 0u; j < names; ++j) {
                        if (left < 4u || (size_t)read_u16le(sp + 2) > left - 4u)
                            return false;
                        size_t size = 4u + read_u16le(sp + 2);
                        sp += size; left -= size;
                    }
                    for (unsigned int j = 0u; j < exts; ++j) {
                        if (left < 22u || (uint64_t)read_u32le(sp + 18) > left - 22u)
                            return false;
                        size_t size = 22u + (size_t)read_u32le(sp + 18);
                        sp += size; left -= size;
                    }
                    if (left >= 24u && memcmp(sp, stream_guid, sizeof stream_guid) == 0) {
                        uint64_t nested_osz = read_u64le(sp + 16);
                        if (nested_osz > left || !parse_asf_stream_props(sp, nested_osz, &w, &h,
                                                                        &video_stream_num, &has_audio))
                            return false;
                    }
                }
                ep += (size_t)sub;
                remaining -= (size_t)sub;
            }
        }
        pos += (size_t)osz;
    }
    if (!w || pos != header_size)
        return false;

    uint64_t dur_ns = 40000000u;
    if (frame_times[video_stream_num] > 0u) {
        dur_ns = frame_times[video_stream_num] * 100u;
        if (dur_ns < 8000000u)
            dur_ns = 8000000u;
        if (dur_ns > 250000000u)
            dur_ns = 250000000u;
    }
    *out_w = w;
    *out_h = h;
    *out_frame_dur_ns = dur_ns;
    *out_has_audio = has_audio;
    return true;
}

static int create_mem_input_fd(const uint8_t *raw, size_t len)
{
    struct rlimit fsize_lim;
    if (getrlimit(RLIMIT_FSIZE, &fsize_lim) != 0 ||
        (fsize_lim.rlim_cur != RLIM_INFINITY &&
         (uint64_t)len > (uint64_t)fsize_lim.rlim_cur))
        return -1;
    int fd = -1;
#ifdef SYS_memfd_create
    fd = (int)syscall(SYS_memfd_create, "inq_video", 1u /* MFD_CLOEXEC */);
#endif
    if (fd < 0) {
        int dfd = open_temp_dir();
        if (dfd < 0)
            return -1;
#ifdef O_TMPFILE
        fd = openat(dfd, ".", O_RDWR | O_TMPFILE | O_EXCL | O_CLOEXEC, 0600);
#endif
        if (fd < 0) {
            struct timespec now;
            if (clock_gettime(CLOCK_MONOTONIC, &now) == 0) {
                for (unsigned int attempt = 0u; attempt < 32u; ++attempt) {
                    char name[128];
                    int n = snprintf(name, sizeof name, "inq_video.%ld.%lld.%09ld.%u",
                                     (long)getpid(), (long long)now.tv_sec, now.tv_nsec, attempt);
                    if (n < 0 || (size_t)n >= sizeof name)
                        break;
                    fd = openat(dfd, name, O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW |
                                O_CLOEXEC, 0600);
                    if (fd >= 0) {
                        if (unlinkat(dfd, name, 0) != 0) {
                            close(fd);
                            fd = -1;
                        }
                        break;
                    }
                }
            }
        }
        close(dfd);
        if (fd < 0)
            return -1;
    }

    size_t pos = 0u;
    while (pos < len) {
        ssize_t n = write(fd, raw + pos, len - pos);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            goto fail;
        pos += (size_t)n;
    }
    if (lseek(fd, 0, SEEK_SET) == 0)
        return fd;

fail:
    close(fd);
    return -1;
}

static bool send_fd_and_close(int sock, int fd)
{
    char byte = 0;
    struct iovec iov = { .iov_base = &byte, .iov_len = 1u };
    union { struct cmsghdr align; char buf[CMSG_SPACE(sizeof(int))]; } control = { 0 };
    struct msghdr msg = { .msg_iov = &iov, .msg_iovlen = 1u,
                          .msg_control = control.buf, .msg_controllen = sizeof control.buf };
    struct cmsghdr *cmsg = CMSG_FIRSTHDR(&msg);
    cmsg->cmsg_level = SOL_SOCKET;
    cmsg->cmsg_type = SCM_RIGHTS;
    cmsg->cmsg_len = CMSG_LEN(sizeof fd);
    memcpy(CMSG_DATA(cmsg), &fd, sizeof fd);
    ssize_t sent;
    do { sent = sendmsg(sock, &msg, MSG_NOSIGNAL); } while (sent < 0 && errno == EINTR);
    close(fd);
    return sent == 1;
}

static bool allow_single_execveat(int sock, pid_t child_pid)
{
    struct pollfd pollfd = { .fd = sock, .events = POLLIN };
    int ready;
    do { ready = poll(&pollfd, 1u, 1000); } while (ready < 0 && errno == EINTR);
    int notify_fd = -1;
    if (ready > 0 && (pollfd.revents & POLLIN)) {
        char byte;
        struct iovec iov = { .iov_base = &byte, .iov_len = 1u };
        union { struct cmsghdr align; char buf[CMSG_SPACE(sizeof(int))]; } control = { 0 };
        struct msghdr msg = { .msg_iov = &iov, .msg_iovlen = 1u,
                              .msg_control = control.buf, .msg_controllen = sizeof control.buf };
        ssize_t received;
        do { received = recvmsg(sock, &msg, MSG_CMSG_CLOEXEC); } while (received < 0 && errno == EINTR);
        struct cmsghdr *cmsg = CMSG_FIRSTHDR(&msg);
        if (received == 1 && !(msg.msg_flags & MSG_CTRUNC) && cmsg &&
            cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_RIGHTS &&
            cmsg->cmsg_len == CMSG_LEN(sizeof notify_fd))
            memcpy(&notify_fd, CMSG_DATA(cmsg), sizeof notify_fd);
    }
    close(sock);
    if (notify_fd < 0)
        return false;
    pollfd.fd = notify_fd;
    pollfd.events = POLLIN;
    pollfd.revents = 0;
    do { ready = poll(&pollfd, 1u, 1000); } while (ready < 0 && errno == EINTR);
    struct seccomp_notif req = { 0 };
    struct seccomp_notif_resp resp = { 0 };
    bool ok = ready > 0 && (pollfd.revents & POLLIN) &&
              syscall(SYS_ioctl, notify_fd, (unsigned long)SECCOMP_IOCTL_NOTIF_RECV, &req) == 0;
    if (ok) {
        bool matches = req.pid == (uint32_t)child_pid && req.data.nr == SYS_execveat &&
                       req.data.args[0] == 6u && req.data.args[4] == AT_EMPTY_PATH;
        resp.id = req.id;
        if (matches)
            resp.flags = SECCOMP_USER_NOTIF_FLAG_CONTINUE;
        else
            resp.error = -EPERM;
        ok = syscall(SYS_ioctl, notify_fd, (unsigned long)SECCOMP_IOCTL_NOTIF_SEND, &resp) == 0 && matches;
    }
    close(notify_fd);
    return ok;
}

static bool read_elf_interp(int exec_fd, char *out, size_t cap)
{
    uint8_t ehdr[64], phdr[56];
    if (cap == 0u || pread(exec_fd, ehdr, sizeof ehdr, 0) != (ssize_t)sizeof ehdr ||
        memcmp(ehdr, "\x7f" "ELF", 4u) != 0 || ehdr[4] != 2u || ehdr[5] != 1u)
        return false;
    out[0] = '\0';
    uint64_t phoff = read_u64le(ehdr + 32);
    uint16_t entsize = read_u16le(ehdr + 54), count = read_u16le(ehdr + 56);
    if (count > 64u || (count != 0u && entsize < sizeof phdr))
        return false;
    for (uint16_t i = 0; i < count; ++i) {
        uint64_t offset = (uint64_t)i * entsize;
        if (phoff > (uint64_t)INT64_MAX - offset ||
            pread(exec_fd, phdr, sizeof phdr, (off_t)(phoff + offset)) != (ssize_t)sizeof phdr)
            return false;
        if (read_u32le(phdr) == 3u) {
            uint64_t pos = read_u64le(phdr + 8), size = read_u64le(phdr + 32);
            if (size < 2u || size > cap || pos > (uint64_t)INT64_MAX ||
                pread(exec_fd, out, (size_t)size, (off_t)pos) != (ssize_t)size ||
                out[0] != '/' || out[size - 1u] != '\0' ||
                memchr(out, '\0', (size_t)size - 1u) != NULL)
                return false;
            return true;
        }
    }
    return true;
}

static bool add_landlock_rule(int ruleset_fd, int fd, uint64_t access)
{
    struct landlock_path_beneath_attr rule = { .allowed_access = access, .parent_fd = fd };
    return syscall(SYS_landlock_add_rule, ruleset_fd, LANDLOCK_RULE_PATH_BENEATH, &rule, 0) == 0;
}

static bool add_trusted_lib_files(int ruleset_fd, int dir_fd, const char *dir_path)
{
    int scan_fd = dup(dir_fd);
    if (scan_fd < 0)
        return false;
    DIR *dir = fdopendir(scan_fd);
    if (!dir) {
        close(scan_fd);
        return false;
    }
    rewinddir(dir);
    bool ok = true;
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) {
            ok = errno == 0;
            break;
        }
        struct stat st;
        if (!strstr(entry->d_name, ".so") ||
            fstatat(dir_fd, entry->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0 ||
            st.st_uid != 0 ||
            !(S_ISLNK(st.st_mode) || (S_ISREG(st.st_mode) && (st.st_mode & 0022u) == 0u)))
            continue;
        int fd;
        if (S_ISLNK(st.st_mode)) {
            char full[PATH_MAX];
            int len = snprintf(full, sizeof full, "%s/%s", dir_path, entry->d_name);
            if (len < 0 || (size_t)len >= sizeof full)
                continue;
            fd = open_trusted_regular_fd(full, 16);
        } else {
            fd = openat(dir_fd, entry->d_name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
        }
        if (fd < 0)
            continue;
        bool trusted = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == 0 &&
                       (st.st_mode & 0022u) == 0u;
        bool added = !trusted || add_landlock_rule(ruleset_fd, fd, LANDLOCK_ACCESS_FS_READ_FILE);
        close(fd);
        if (!added) {
            ok = false;
            break;
        }
    }
    return closedir(dir) == 0 && ok;
}

struct ld_conf_id {
    dev_t file_dev;
    ino_t file_ino;
    dev_t dir_dev;
    ino_t dir_ino;
};

struct ld_conf_chain {
    struct ld_conf_id *items;
    size_t len, cap;
};

static bool push_ld_conf(struct ld_conf_chain *chain, struct ld_conf_id id)
{
    if (chain->len == chain->cap) {
        if (chain->cap > SIZE_MAX / 2u / sizeof *chain->items)
            return false;
        size_t cap = chain->cap ? chain->cap * 2u : 16u;
        struct ld_conf_id *items = realloc(chain->items, cap * sizeof *items);
        if (!items)
            return false;
        chain->items = items;
        chain->cap = cap;
    }
    chain->items[chain->len++] = id;
    return true;
}

static bool add_ld_so_conf_dirs(int ruleset_fd, dev_t *seen_dev, ino_t *seen_ino,
                                size_t *seen_count, size_t seen_cap)
{
    struct ld_conf_chain visited = {0};
    char **work = NULL;
    size_t work_len = 0u, work_cap = 0u;
    char *line = NULL;
    size_t line_cap = 0u;
    bool ok = true;
    char *initial = strdup("/etc/ld.so.conf");
    if (!initial)
        return false;
    work = malloc(sizeof *work);
    if (!work) {
        free(initial);
        return false;
    }
    work[work_len++] = initial;
    work_cap = 1u;

    while (work_len > 0u && ok) {
        char *config_path = work[--work_len];
        bool root = strcmp(config_path, "/etc/ld.so.conf") == 0 && visited.len == 0u;
        const char *last_slash = strrchr(config_path, '/');
        size_t dir_len = last_slash == config_path ? 1u : (size_t)(last_slash - config_path);
        char config_dir[PATH_MAX];
        if (dir_len >= sizeof config_dir) {
            free(config_path);
            continue;
        }
        memcpy(config_dir, config_path, dir_len);
        config_dir[dir_len] = '\0';
        int fd = open_trusted_regular_fd(config_path, 16);
        free(config_path);
        if (fd < 0)
            continue;
        int dir_fd = open_trusted_dir_fd(config_dir, 16);
        struct stat st, dir_st;
        if (dir_fd < 0 || fstat(fd, &st) != 0 || fstat(dir_fd, &dir_st) != 0) {
            if (dir_fd >= 0)
                close(dir_fd);
            close(fd);
            if (root)
                ok = false;
            continue;
        }
        close(dir_fd);
        size_t j = 0u;
        while (j < visited.len &&
               (visited.items[j].file_dev != st.st_dev || visited.items[j].file_ino != st.st_ino ||
                visited.items[j].dir_dev != dir_st.st_dev || visited.items[j].dir_ino != dir_st.st_ino))
            ++j;
        if (j < visited.len) {
            close(fd);
            continue;
        }
        FILE *file = fdopen(fd, "r");
        if (!file) {
            close(fd);
            if (root)
                ok = false;
            continue;
        }
        if (!push_ld_conf(&visited, (struct ld_conf_id) { st.st_dev, st.st_ino,
                                                          dir_st.st_dev, dir_st.st_ino }))
            ok = false;
        while (ok && getline(&line, &line_cap, file) != -1) {
            char *path = line;
            while (isspace((unsigned char)*path))
                ++path;
            char *end = strchr(path, '#');
            if (!end)
                end = path + strlen(path);
            while (end > path && isspace((unsigned char)end[-1]))
                --end;
            *end = '\0';
            if (strncmp(path, "include", 7u) == 0 && isspace((unsigned char)path[7])) {
                char *pattern = path + 7;
                while (*pattern && ok) {
                    while (isspace((unsigned char)*pattern))
                        ++pattern;
                    if (!*pattern)
                        break;
                    char *next = pattern;
                    while (*next && !isspace((unsigned char)*next))
                        ++next;
                    if (*next)
                        *next++ = '\0';
                    char full_pattern[PATH_MAX];
                    int len = pattern[0] == '/' ? snprintf(full_pattern, sizeof full_pattern, "%s", pattern) :
                              strcmp(config_dir, "/") == 0 ?
                              snprintf(full_pattern, sizeof full_pattern, "/%s", pattern) :
                              snprintf(full_pattern, sizeof full_pattern, "%s/%s", config_dir, pattern);
                    if (len >= 0 && (size_t)len < sizeof full_pattern && full_pattern[0] == '/') {
                        glob_t gl = {0};
                        int gr = glob(full_pattern, 0, NULL, &gl);
                        if (gr != 0 && gr != GLOB_NOMATCH) {
                            globfree(&gl);
                            ok = false;
                            goto close_file;
                        }
                        if (gr == 0) {
                            for (size_t i = 0u; i < gl.gl_pathc; ++i) {
                                if (gl.gl_pathv[i][0] != '/')
                                    continue;
                                if (work_len == work_cap) {
                                    if (work_cap > SIZE_MAX / 2u / sizeof *work) {
                                        ok = false;
                                        break;
                                    }
                                    size_t cap = work_cap * 2u;
                                    char **items = realloc(work, cap * sizeof *items);
                                    if (!items) {
                                        ok = false;
                                        break;
                                    }
                                    work = items;
                                    work_cap = cap;
                                }
                                work[work_len] = strdup(gl.gl_pathv[i]);
                                if (!work[work_len]) {
                                    ok = false;
                                    break;
                                }
                                ++work_len;
                            }
                        }
                        globfree(&gl);
                    }
                    pattern = next;
                }
                continue;
            }
            char *eq = strchr(path, '=');
            if (eq) {
                *eq = '\0';
                size_t n = strlen(path);
                while (n > 0u && (path[n - 1u] == ' ' || path[n - 1u] == '\t'))
                    path[--n] = '\0';
            }
            if (path[0] != '/' || strlen(path) >= PATH_MAX)
                continue;
            int lib_fd = open_trusted_dir_fd(path, 16);
            if (lib_fd < 0)
                continue;
            struct stat lib_st;
            if (fstat(lib_fd, &lib_st) != 0) {
                close(lib_fd);
                continue;
            }
            size_t i = 0u;
            while (i < *seen_count && (seen_dev[i] != lib_st.st_dev || seen_ino[i] != lib_st.st_ino))
                ++i;
            if (i == *seen_count) {
                if (*seen_count < seen_cap) {
                    seen_dev[i] = lib_st.st_dev;
                    seen_ino[i] = lib_st.st_ino;
                    ++*seen_count;
                }
                ok = add_trusted_lib_files(ruleset_fd, lib_fd, path);
            }
            close(lib_fd);
        }
close_file:
        if (ferror(file))
            ok = false;
        if (fclose(file) != 0)
            ok = false;
    }
    while (work_len > 0u)
        free(work[--work_len]);
    free(work);
    free(visited.items);
    free(line);
    return ok;
}

static int create_ffmpeg_landlock_ruleset(int exec_fd)
{
    if (syscall(SYS_landlock_create_ruleset, NULL, 0, LANDLOCK_CREATE_RULESET_VERSION) < 3)
        return -1;
    struct landlock_ruleset_attr ruleset = {
        .handled_access_fs = LANDLOCK_ACCESS_FS_EXECUTE | LANDLOCK_ACCESS_FS_WRITE_FILE |
            LANDLOCK_ACCESS_FS_READ_FILE | LANDLOCK_ACCESS_FS_READ_DIR |
            LANDLOCK_ACCESS_FS_REMOVE_DIR | LANDLOCK_ACCESS_FS_REMOVE_FILE |
            LANDLOCK_ACCESS_FS_MAKE_CHAR | LANDLOCK_ACCESS_FS_MAKE_DIR |
            LANDLOCK_ACCESS_FS_MAKE_REG | LANDLOCK_ACCESS_FS_MAKE_SOCK |
            LANDLOCK_ACCESS_FS_MAKE_FIFO | LANDLOCK_ACCESS_FS_MAKE_BLOCK |
            LANDLOCK_ACCESS_FS_MAKE_SYM | LANDLOCK_ACCESS_FS_REFER |
            LANDLOCK_ACCESS_FS_TRUNCATE
    };
    int ruleset_fd = (int)syscall(SYS_landlock_create_ruleset, &ruleset, sizeof ruleset, 0);
    if (ruleset_fd < 0)
        return -1;

    const uint64_t exec_access = LANDLOCK_ACCESS_FS_READ_FILE | LANDLOCK_ACCESS_FS_EXECUTE;
    char interp[PATH_MAX];
    if (!add_landlock_rule(ruleset_fd, exec_fd, exec_access) ||
        !read_elf_interp(exec_fd, interp, sizeof interp))
        goto fail;
    if (interp[0] != '\0') {
        int fd = open_trusted_path_fd(interp, 16);
        if (fd < 0)
            goto fail;
        bool added = add_landlock_rule(ruleset_fd, fd, exec_access);
        close(fd);
        if (!added)
            goto fail;
    }

    static const char *const dirs[] = {
#if defined(__x86_64__)
        "/usr/lib/x86_64-linux-gnu", "/lib/x86_64-linux-gnu",
#else
        "/usr/lib/aarch64-linux-gnu", "/lib/aarch64-linux-gnu",
#endif
        "/usr/lib", "/lib",
        "/usr/lib64", "/lib64", "/usr/local/lib", "/usr/local/lib64", "/etc/ld.so.conf.d"
    };
    dev_t seen_dev[256];
    ino_t seen_ino[256];
    size_t seen_count = 0u;
    bool have_multiarch = false;
    for (size_t i = 0u; i < sizeof dirs / sizeof dirs[0]; ++i) {
        int fd = open_trusted_dir_fd(dirs[i], 16);
        if (fd < 0)
            continue;
        struct stat st;
        if (fstat(fd, &st) != 0) {
            close(fd);
            continue;
        }
        if (i < 2u)
            have_multiarch = true;
        size_t j = 0u;
        while (j < seen_count && (seen_dev[j] != st.st_dev || seen_ino[j] != st.st_ino))
            ++j;
        if (j < seen_count) {
            close(fd);
            continue;
        }
        seen_dev[seen_count] = st.st_dev;
        seen_ino[seen_count++] = st.st_ino;
        if ((have_multiarch && (i == 2u || i == 3u)) ||
            !trusted_directory_subtree(fd, 0u)) {
            bool added = add_trusted_lib_files(ruleset_fd, fd, dirs[i]);
            close(fd);
            if (!added)
                goto fail;
            continue;
        }
        bool added = add_landlock_rule(ruleset_fd, fd,
                                       LANDLOCK_ACCESS_FS_READ_FILE | LANDLOCK_ACCESS_FS_READ_DIR);
        close(fd);
        if (!added)
            goto fail;
    }

    if (!add_ld_so_conf_dirs(ruleset_fd, seen_dev, seen_ino, &seen_count,
                             sizeof seen_dev / sizeof seen_dev[0]))
        goto fail;

    static const char *const files[] = { "/etc/ld.so.cache", "/etc/ld.so.conf" };
    for (size_t i = 0u; i < sizeof files / sizeof files[0]; ++i) {
        int fd = open_trusted_regular_fd(files[i], 16);
        if (fd < 0)
            continue;
        bool added = add_landlock_rule(ruleset_fd, fd, LANDLOCK_ACCESS_FS_READ_FILE);
        close(fd);
        if (!added)
            goto fail;
    }
    return ruleset_fd; /* Landlock creates the descriptor with close-on-exec. */

fail:
    close(ruleset_fd);
    return -1;
}

static void apply_ffmpeg_sandbox(int ruleset_fd, int notify_sock, const struct rlimit *as_lim)
{
    if (unshare(CLONE_NEWNET) != 0)
        (void)unshare(CLONE_NEWUSER | CLONE_NEWNET);
    if (syscall(SYS_landlock_restrict_self, ruleset_fd, 0) != 0)
        _exit(127);
    close(ruleset_fd);
    struct sock_filter exec_notif_filter[] = {
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_execveat, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_USER_NOTIF),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW)
    };
    struct sock_fprog exec_notif_prog = {
        .len = (unsigned short)(sizeof exec_notif_filter / sizeof exec_notif_filter[0]),
        .filter = exec_notif_filter
    };
    struct sock_filter filter[384];
    size_t len = 0u;
#define EMIT_STMT(code, value) do { \
    if (len >= sizeof filter / sizeof filter[0]) _exit(127); \
    filter[len++] = (struct sock_filter)BPF_STMT((code), (value)); \
} while (0)
#define EMIT_JUMP(code, value, yes, no) \
    do { \
        if (len >= sizeof filter / sizeof filter[0]) _exit(127); \
        filter[len++] = (struct sock_filter)BPF_JUMP((code), (value), (yes), (no)); \
    } while (0)
#define DENY (SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA))
    const unsigned int allowed[][64] = {
        { 0, 1, 3, 5, 7, 8, 9, 10, 11, 12, 13, 14, 15, 17, 19, 20, 24,
          25, 28, 32, 33, 35, 39, 60, 63, 96, 98, 99, 102, 104, 107, 108,
          131, 138, 158, 186, 202, 204, 217, 218, 219, 228, 230, 231, 257,
          271, 273, 292, 293, 318, 334 },
        { 23, 24, 44, 56, 57, 59, 61, 62, 63, 64, 65, 66, 67, 73,
          80, 93, 94, 96, 98, 99, 101, 113, 115, 123, 124, 128, 132, 134, 135,
          139, 160, 165, 169, 172, 174, 175, 176, 177, 178, 179, 214, 215, 216,
          222, 226, 233, 278, 293 }
    };
    const size_t counts[] = { 51u, 48u };
    const unsigned int arch[] = { AUDIT_ARCH_X86_64, AUDIT_ARCH_AARCH64 };
    EMIT_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch));
    for (size_t a = 0u; a < 2u; ++a) {
        size_t branch = len;
        EMIT_JUMP(BPF_JMP | BPF_JEQ | BPF_K, arch[a], 0, 0);
        EMIT_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr));
        if (a == 0u) {
            EMIT_JUMP(BPF_JMP | BPF_JGE | BPF_K, 0x40000000u, 0, 1);
            EMIT_STMT(BPF_RET | BPF_K, DENY);
        }
        EMIT_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 435, 0, 1);
        EMIT_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (ENOSYS & SECCOMP_RET_DATA));
        EMIT_JUMP(BPF_JMP | BPF_JEQ | BPF_K, a == 0u ? 72 : 25, 0, 14);
        EMIT_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[1]) + 4);
        EMIT_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0, 0, 11);
        EMIT_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[1]));
        EMIT_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0, 8, 0); /* F_DUPFD */
        EMIT_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 1, 7, 0); /* F_GETFD */
        EMIT_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 2, 6, 0); /* F_SETFD */
        EMIT_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 3, 5, 0); /* F_GETFL */
        EMIT_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 1030, 4, 0); /* F_DUPFD_CLOEXEC */
        EMIT_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 4, 0, 4); /* F_SETFL */
        EMIT_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[2]));
        EMIT_JUMP(BPF_JMP | BPF_JSET | BPF_K, 0x2000u, 2, 0); /* O_ASYNC */
        EMIT_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
        EMIT_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
        EMIT_STMT(BPF_RET | BPF_K, DENY);
        EMIT_JUMP(BPF_JMP | BPF_JEQ | BPF_K, a == 0u ? 262 : 79, 0, 4);
        EMIT_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[3]));
        EMIT_JUMP(BPF_JMP | BPF_JSET | BPF_K, AT_EMPTY_PATH, 1, 0);
        EMIT_STMT(BPF_RET | BPF_K, DENY);
        EMIT_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
        EMIT_JUMP(BPF_JMP | BPF_JEQ | BPF_K, a == 0u ? 322 : 281, 0, 10);
        EMIT_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[0]));
        EMIT_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 6, 0, 7);
        EMIT_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[0]) + 4);
        EMIT_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0, 0, 5);
        EMIT_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[4]));
        EMIT_JUMP(BPF_JMP | BPF_JEQ | BPF_K, AT_EMPTY_PATH, 0, 3);
        EMIT_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[4]) + 4);
        EMIT_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0, 0, 1);
        EMIT_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
        EMIT_STMT(BPF_RET | BPF_K, DENY);
        EMIT_JUMP(BPF_JMP | BPF_JEQ | BPF_K, a == 0u ? 56 : 220, 0, 4);
        EMIT_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[0]));
        EMIT_JUMP(BPF_JMP | BPF_JSET | BPF_K, 0x00010000u, 1, 0); /* CLONE_THREAD */
        EMIT_STMT(BPF_RET | BPF_K, DENY);
        EMIT_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
        EMIT_JUMP(BPF_JMP | BPF_JEQ | BPF_K, a == 0u ? 302 : 261, 0, 10);
        EMIT_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[0]));
        EMIT_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0, 0, 7);
        EMIT_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[0]) + 4);
        EMIT_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0, 0, 5);
        EMIT_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[2]));
        EMIT_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0, 0, 3);
        EMIT_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[2]) + 4);
        EMIT_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0, 0, 1);
        EMIT_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
        EMIT_STMT(BPF_RET | BPF_K, DENY);
        EMIT_JUMP(BPF_JMP | BPF_JEQ | BPF_K, a == 0u ? 157 : 167, 0, 8);
        EMIT_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[0]) + 4);
        EMIT_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0, 0, 4);
        EMIT_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[0]));
        EMIT_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 15, 3, 0);
        EMIT_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 16, 2, 0);
        EMIT_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0x53564d41u, 1, 0);
        EMIT_STMT(BPF_RET | BPF_K, DENY);
        EMIT_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
        for (size_t i = 0u; i < counts[a]; ++i) {
            EMIT_JUMP(BPF_JMP | BPF_JEQ | BPF_K, allowed[a][i], 0, 1);
            EMIT_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
        }
        EMIT_STMT(BPF_RET | BPF_K, DENY);
        if (len - branch - 1u > 255u)
            _exit(127);
        filter[branch].jf = (unsigned char)(len - branch - 1u);
    }
    EMIT_STMT(BPF_RET | BPF_K, DENY);
#undef DENY
#undef EMIT_JUMP
#undef EMIT_STMT
    struct sock_fprog prog = { .len = (unsigned short)len, .filter = filter };
    int notify_fd = (int)syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER,
                                 SECCOMP_FILTER_FLAG_NEW_LISTENER, &exec_notif_prog);
    if (notify_fd < 0 || !send_fd_and_close(notify_sock, notify_fd))
        _exit(127);
    close(notify_sock);
    if (setrlimit(RLIMIT_AS, as_lim) != 0)
        _exit(127);
    if (prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &prog) != 0)
        _exit(127);
}

static void exec_ffmpeg(int exec_fd, int ruleset_fd, int null_fd, int in_fd, int video_out,
                        int audio_out, int meta_out, int notify_sock, char *argv[], int close_limit,
                        bool proc_fd_scanned, const struct rlimit *cpu_lim, const struct rlimit *as_lim)
{
    (void)setpgid(0, 0);
    int in = fcntl(in_fd, F_DUPFD_CLOEXEC, 9);
    int video = fcntl(video_out, F_DUPFD_CLOEXEC, 9);
    int audio = audio_out >= 0 ? fcntl(audio_out, F_DUPFD_CLOEXEC, 9) : -1;
    int meta = meta_out >= 0 ? fcntl(meta_out, F_DUPFD_CLOEXEC, 9) : -1;
    int executable = fcntl(exec_fd, F_DUPFD_CLOEXEC, 9);
    int notification = fcntl(notify_sock, F_DUPFD_CLOEXEC, 9);
    int rules = fcntl(ruleset_fd, F_DUPFD_CLOEXEC, 9);
    int null_out = fcntl(null_fd, F_DUPFD_CLOEXEC, 9);
    if (in < 0 || video < 0 || executable < 0 || notification < 0 || rules < 0 || null_out < 0 ||
        (audio_out >= 0 && audio < 0) || (meta_out >= 0 && meta < 0) ||
        dup2(in, STDIN_FILENO) < 0 || dup2(null_out, STDOUT_FILENO) < 0 ||
        dup2(null_out, STDERR_FILENO) < 0 || dup2(video, 3) < 0 ||
        (audio >= 0 && dup2(audio, 4) < 0) || (meta >= 0 && dup2(meta, 5) < 0) ||
        dup2(executable, 6) < 0 || fcntl(6, F_SETFD, FD_CLOEXEC) < 0 ||
        dup2(notification, 7) < 0 || fcntl(7, F_SETFD, FD_CLOEXEC) < 0 ||
        dup2(rules, 8) < 0 || fcntl(8, F_SETFD, FD_CLOEXEC) < 0)
        _exit(127);
    if (audio < 0)
        (void)close(4);
    if (meta < 0)
        (void)close(5);

    unsigned int first_unused = 9u;
#ifdef SYS_close_range
    if (syscall(SYS_close_range, first_unused, ~0u, 0u) != 0)
#endif
    {
        if (!proc_fd_scanned)
            _exit(127);
        for (int fd = (int)first_unused; fd < close_limit; ++fd)
            (void)close(fd);
    }
    if (chdir("/") != 0 || prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0)
        _exit(127);
    struct rlimit zero_lim = { 0, 0 };
    if (setrlimit(RLIMIT_FSIZE, &zero_lim) != 0 ||
        setrlimit(RLIMIT_CORE, &zero_lim) != 0 ||
        setrlimit(RLIMIT_CPU, cpu_lim) != 0)
        _exit(127);
    apply_ffmpeg_sandbox(8, 7, as_lim);
    char *empty_env[] = { NULL };
    (void)syscall(SYS_execveat, 6, "", argv, empty_env, AT_EMPTY_PATH);
    _exit(127);
}

struct ffmpeg_query {
    char *option;
    char flag;
    const char *names[4];
};

static bool ffmpeg_query_matches(char *output, const struct ffmpeg_query *query)
{
    const char whitespace[] = " \t\r";
    unsigned int found = 0u, required = 0u;
    for (size_t i = 0u; i < sizeof query->names / sizeof query->names[0] && query->names[i]; ++i)
        required |= 1u << i;
    bool protocols = strcmp(query->option, "-protocols") == 0;
    unsigned int section = 0u;
    char *next;
    for (char *line = strtok_r(output, "\n", &next); line; line = strtok_r(NULL, "\n", &next)) {
        size_t indent = strspn(line, whitespace);
        if (protocols) {
            if (indent == 0u) {
                size_t len = strcspn(line, whitespace);
                section = len == 6u && memcmp(line, "Input:", 6u) == 0 ? 1u :
                          len == 7u && memcmp(line, "Output:", 7u) == 0 ? 2u : 0u;
            } else if (section != 0u) {
                const char *name = line + indent;
                size_t len = strcspn(name, whitespace);
                if (len == 4u && memcmp(name, "pipe", 4u) == 0 &&
                    name[len + strspn(name + len, whitespace)] == '\0')
                    found |= section;
                if (found == 3u)
                    return true;
            }
            continue;
        }
        if (indent == 0u)
            continue;
        const char *flags = line + indent;
        size_t flags_len = strcspn(flags, whitespace);
        if (query->flag && !memchr(flags, query->flag, flags_len))
            continue;
        const char *name = flags + flags_len;
        name += strspn(name, whitespace);
        size_t name_len = strcspn(name, whitespace);
        for (size_t i = 0u; i < sizeof query->names / sizeof query->names[0] && query->names[i]; ++i) {
            if (strlen(query->names[i]) == name_len && memcmp(name, query->names[i], name_len) == 0)
                found |= 1u << i;
        }
        if (found == required)
            return true;
    }
    return false;
}

/* A negative result indicates a probe without a definitive child status. */
static int run_ffmpeg_query(int exec_fd, int ruleset_fd, int null_fd, const struct ffmpeg_query *query,
                            const struct rlimit *cpu_lim, const struct rlimit *as_lim)
{
    struct timespec start, now;
    if (clock_gettime(CLOCK_MONOTONIC, &start) != 0)
        return -1;
    int out[2];
    if (pipe2(out, O_CLOEXEC) != 0)
        return -1;
    int sp[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sp) != 0) {
        close(out[0]); close(out[1]);
        return -1;
    }
    const size_t output_cap = 256u * 1024u;
    char *output = malloc(output_cap);
    if (!output) {
        close(out[0]); close(out[1]);
        close(sp[0]); close(sp[1]);
        return -1;
    }
    pid_t pid = fork();
    if (pid == 0) {
        int executable = fcntl(exec_fd, F_DUPFD_CLOEXEC, 9);
        int output = fcntl(out[1], F_DUPFD_CLOEXEC, 9);
        int notification = fcntl(sp[1], F_DUPFD_CLOEXEC, 9);
        int rules = fcntl(ruleset_fd, F_DUPFD_CLOEXEC, 9);
        int null_io = fcntl(null_fd, F_DUPFD_CLOEXEC, 9);
        if (executable < 0 || output < 0 || notification < 0 || rules < 0 || null_io < 0 ||
            dup2(null_io, 0) < 0 || dup2(null_io, 2) < 0 || dup2(output, 1) < 0 ||
            dup2(executable, 6) < 0 || fcntl(6, F_SETFD, FD_CLOEXEC) < 0 ||
            dup2(notification, 7) < 0 || fcntl(7, F_SETFD, FD_CLOEXEC) < 0 ||
            dup2(rules, 8) < 0 || fcntl(8, F_SETFD, FD_CLOEXEC) < 0)
            _exit(127);
        (void)close(3); (void)close(4); (void)close(5);
#ifdef SYS_close_range
        if (syscall(SYS_close_range, 9u, ~0u, 0u) != 0)
            _exit(127);
#else
        _exit(127);
#endif
        struct rlimit zero_lim = { 0, 0 };
        if (chdir("/") != 0 || prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0 ||
            setrlimit(RLIMIT_FSIZE, &zero_lim) != 0 || setrlimit(RLIMIT_CORE, &zero_lim) != 0 ||
            setrlimit(RLIMIT_CPU, cpu_lim) != 0)
            _exit(127);
        apply_ffmpeg_sandbox(8, 7, as_lim);
        char *argv[] = { "ffmpeg", "-hide_banner", query->option, NULL };
        char *empty_env[] = { NULL };
        (void)syscall(SYS_execveat, 6, "", argv, empty_env, AT_EMPTY_PATH);
        _exit(127);
    }
    close(out[1]);
    close(sp[1]);
    if (pid < 0) {
        close(sp[0]);
        close(out[0]);
        free(output);
        return -1;
    }
    if (!allow_single_execveat(sp[0], pid)) {
        close(out[0]);
        (void)kill(pid, SIGKILL);
        while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
        free(output);
        return -1;
    }
    size_t len = 0u;
    struct pollfd fd = { .fd = out[0], .events = POLLIN };
    for (;;) {
        if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
            break;
        int64_t remaining = 2000000000LL - ((int64_t)(now.tv_sec - start.tv_sec) * 1000000000LL +
                                            now.tv_nsec - start.tv_nsec);
        if (remaining <= 0)
            break;
        if (fd.fd < 0) {
            int status;
            pid_t waited = waitpid(pid, &status, WNOHANG);
            if (waited == pid) {
                output[len] = '\0';
                int result = WIFEXITED(status) && WEXITSTATUS(status) == 0 &&
                             ffmpeg_query_matches(output, query);
                free(output);
                return result;
            }
            if (waited < 0 && errno != EINTR) {
                free(output);
                return -1;
            }
        }
        int wait_ms = (int)((remaining + 999999LL) / 1000000LL);
        if (fd.fd < 0 && wait_ms > 10)
            wait_ms = 10;
        int ready = poll(&fd, 1u, wait_ms);
        if (ready < 0 && errno != EINTR)
            break;
        if (ready <= 0)
            continue;
        ssize_t n = read(fd.fd, output + len, output_cap - 1u - len);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0)
            break;
        if (n == 0) {
            close(fd.fd);
            fd.fd = -1;
        } else {
            len += (size_t)n;
            if (len == output_cap - 1u)
                break;
        }
    }
    if (fd.fd >= 0)
        close(fd.fd);
    (void)kill(pid, SIGKILL);
    while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
    free(output);
    return -1;
}

static bool probe_ffmpeg_sandbox(int exec_fd)
{
    static const struct ffmpeg_query queries[] = {
        { "-protocols", 0, { "pipe" } },
        { "-demuxers", 'D', { "asf" } },
        { "-decoders", 0, { "wmv2", "wmv3", "wmav2", "wmapro" } },
        { "-filters", 0, { "scale", "aresample" } },
        { "-muxers", 'E', { "rawvideo", "mkvtimestamp_v2", "s16le" } },
        { "-encoders", 0, { "rawvideo", "wrapped_avframe", "pcm_s16le" } },
    };
    static pthread_mutex_t probe_mu = PTHREAD_MUTEX_INITIALIZER;
    static bool cached;
    static uint64_t fail_until_ns;
    static struct stat previous;
    struct stat st;
    if (fstat(exec_fd, &st) != 0)
        return false;
    pthread_mutex_lock(&probe_mu);
    bool same = st.st_dev == previous.st_dev && st.st_ino == previous.st_ino &&
        st.st_size == previous.st_size && st.st_mtim.tv_sec == previous.st_mtim.tv_sec &&
        st.st_mtim.tv_nsec == previous.st_mtim.tv_nsec;
    if (cached && same) {
        pthread_mutex_unlock(&probe_mu);
        return true;
    }
    struct timespec now;
    if (same && fail_until_ns != 0u && clock_gettime(CLOCK_MONOTONIC, &now) == 0 &&
        (uint64_t)now.tv_sec * 1000000000ULL + (uint64_t)now.tv_nsec < fail_until_ns) {
        pthread_mutex_unlock(&probe_mu);
        return false;
    }
    pthread_mutex_unlock(&probe_mu);
    struct rlimit cpu_lim, as_lim;
    if (getrlimit(RLIMIT_CPU, &cpu_lim) != 0 || getrlimit(RLIMIT_AS, &as_lim) != 0)
        goto transient_failure;
    const rlim_t cpu_cap = 600;
    const rlim_t as_cap = (rlim_t)1536u * 1024u * 1024u;
    if (cpu_lim.rlim_cur == RLIM_INFINITY || cpu_lim.rlim_cur > cpu_cap) cpu_lim.rlim_cur = cpu_cap;
    if (cpu_lim.rlim_max == RLIM_INFINITY || cpu_lim.rlim_max > cpu_cap) cpu_lim.rlim_max = cpu_cap;
    if (as_lim.rlim_cur == RLIM_INFINITY || as_lim.rlim_cur > as_cap) as_lim.rlim_cur = as_cap;
    if (as_lim.rlim_max == RLIM_INFINITY || as_lim.rlim_max > as_cap) as_lim.rlim_max = as_cap;
    int ruleset_fd = create_ffmpeg_landlock_ruleset(exec_fd);
    if (ruleset_fd < 0)
        goto transient_failure;
    int null_fd = open("/dev/null", O_RDWR | O_CLOEXEC);
    if (null_fd < 0) {
        close(ruleset_fd);
        goto transient_failure;
    }
    bool supported = true;
    for (size_t i = 0u; i < sizeof queries / sizeof queries[0]; ++i) {
        int probe = run_ffmpeg_query(exec_fd, ruleset_fd, null_fd, &queries[i], &cpu_lim, &as_lim);
        if (probe <= 0)
            supported = false;
        if (probe < 0)
            break;
    }
    close(null_fd);
    close(ruleset_fd);
    if (supported) {
        pthread_mutex_lock(&probe_mu);
        previous = st;
        cached = true;
        fail_until_ns = 0u;
        pthread_mutex_unlock(&probe_mu);
        return true;
    }

transient_failure:
    pthread_mutex_lock(&probe_mu);
    previous = st;
    cached = false;
    fail_until_ns = 0u;
    if (clock_gettime(CLOCK_MONOTONIC, &now) == 0)
        fail_until_ns = (uint64_t)now.tv_sec * 1000000000ULL + (uint64_t)now.tv_nsec + 5000000000ULL;
    pthread_mutex_unlock(&probe_mu);
    return false;
}

static bool start_ffmpeg(struct inq_video_player *p, int in_fd, int exec_fd)
{
    char vf[224];
    int vf_len = snprintf(vf, sizeof vf, "scale=%" PRIu32 ":%" PRIu32 ":flags=bilinear", p->w, p->h);
    if (vf_len < 0 || (size_t)vf_len >= sizeof vf) {
        close(in_fd);
        close(exec_fd);
        return false;
    }
    char *argv[64];
    size_t argc = 0u;
    argv[argc++] = "ffmpeg"; argv[argc++] = "-nostdin"; argv[argc++] = "-hide_banner";
    argv[argc++] = "-loglevel"; argv[argc++] = "quiet";
    argv[argc++] = "-protocol_whitelist"; argv[argc++] = "pipe";
    argv[argc++] = "-threads"; argv[argc++] = "1";
    argv[argc++] = "-filter_threads"; argv[argc++] = "1";
    argv[argc++] = "-max_pixels"; argv[argc++] = "4194304";
    argv[argc++] = "-start_at_zero";
    argv[argc++] = "-f"; argv[argc++] = "asf"; argv[argc++] = "-i"; argv[argc++] = "pipe:0";
    argv[argc++] = "-map"; argv[argc++] = "0:v:0"; argv[argc++] = "-vf"; argv[argc++] = vf;
    argv[argc++] = "-vsync"; argv[argc++] = "0";
    argv[argc++] = "-threads"; argv[argc++] = "1";
    argv[argc++] = "-f"; argv[argc++] = "rawvideo"; argv[argc++] = "-pix_fmt";
    argv[argc++] = "rgba"; argv[argc++] = "pipe:3";
    if (p->has_audio) {
        argv[argc++] = "-map"; argv[argc++] = "0:a:0?";
        argv[argc++] = "-af"; argv[argc++] = "aresample=async=1:first_pts=0";
        argv[argc++] = "-f";
        argv[argc++] = "s16le"; argv[argc++] = "-ac"; argv[argc++] = "2";
        argv[argc++] = "-ar"; argv[argc++] = "44100"; argv[argc++] = "pipe:4";
    }
    argv[argc++] = "-map"; argv[argc++] = "0:v:0";
    argv[argc++] = "-c:v"; argv[argc++] = "wrapped_avframe";
    argv[argc++] = "-vsync"; argv[argc++] = "0";
    argv[argc++] = "-f"; argv[argc++] = "mkvtimestamp_v2"; argv[argc++] = "pipe:5";
    argv[argc] = NULL;
    struct rlimit cpu_lim, as_lim;
    if (getrlimit(RLIMIT_CPU, &cpu_lim) != 0 || getrlimit(RLIMIT_AS, &as_lim) != 0) {
        close(in_fd);
        close(exec_fd);
        return false;
    }
    const rlim_t cpu_cap = 600;
    const rlim_t as_cap = (rlim_t)1536u * 1024u * 1024u;
    cpu_lim.rlim_cur = cpu_lim.rlim_cur == RLIM_INFINITY || cpu_lim.rlim_cur > cpu_cap ? cpu_cap : cpu_lim.rlim_cur;
    cpu_lim.rlim_max = cpu_lim.rlim_max == RLIM_INFINITY || cpu_lim.rlim_max > cpu_cap ? cpu_cap : cpu_lim.rlim_max;
    as_lim.rlim_cur = as_lim.rlim_cur == RLIM_INFINITY || as_lim.rlim_cur > as_cap ? as_cap : as_lim.rlim_cur;
    as_lim.rlim_max = as_lim.rlim_max == RLIM_INFINITY || as_lim.rlim_max > as_cap ? as_cap : as_lim.rlim_max;
    int close_limit = 1048576;
    struct rlimit rl;
    if (getrlimit(RLIMIT_NOFILE, &rl) == 0) {
        rlim_t lim = rl.rlim_max != RLIM_INFINITY && rl.rlim_max > rl.rlim_cur
                         ? rl.rlim_max : rl.rlim_cur;
        close_limit = lim == RLIM_INFINITY || lim > (rlim_t)INT_MAX ? INT_MAX : (int)lim;
    } else {
        long limit = sysconf(_SC_OPEN_MAX);
        close_limit = limit < 0 ? 1048576 : limit > INT_MAX ? INT_MAX : (int)limit;
    }
    bool proc_fd_scanned = false;
    DIR *fd_dir = opendir("/proc/self/fd");
    if (fd_dir) {
        struct dirent *ent;
        for (;;) {
            errno = 0;
            ent = readdir(fd_dir);
            if (!ent) {
                proc_fd_scanned = errno == 0;
                break;
            }
            if (ent->d_name[0] < '0' || ent->d_name[0] > '9')
                continue;
            char *endp = NULL;
            long fd_num = strtol(ent->d_name, &endp, 10);
            if (endp && *endp == '\0' && fd_num >= 0 && fd_num < INT_MAX &&
                (int)fd_num + 1 > close_limit)
                close_limit = (int)fd_num + 1;
        }
        closedir(fd_dir);
    }
    int vp[2] = { -1, -1 }, ap[2] = { -1, -1 }, mp[2] = { -1, -1 }, sp[2] = { -1, -1 };
    bool launch_allowed = false;
    int ruleset_fd = create_ffmpeg_landlock_ruleset(exec_fd);
    int null_fd = ruleset_fd >= 0 ? open("/dev/null", O_WRONLY | O_CLOEXEC) : -1;
    if (null_fd >= 0 && pipe2(vp, O_CLOEXEC) == 0 && (!p->has_audio || pipe2(ap, O_CLOEXEC) == 0) &&
        pipe2(mp, O_CLOEXEC) == 0 && socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sp) == 0) {
        p->pid = fork();
        if (p->pid == 0)
            exec_ffmpeg(exec_fd, ruleset_fd, null_fd, in_fd, vp[1], ap[1], mp[1], sp[1],
                        argv, close_limit, proc_fd_scanned, &cpu_lim, &as_lim);
    }
    if (null_fd >= 0) close(null_fd);
    if (ruleset_fd >= 0) close(ruleset_fd);
    if (sp[1] >= 0) {
        close(sp[1]);
        sp[1] = -1;
        if (p->pid > 0) {
            (void)setpgid(p->pid, p->pid);
            launch_allowed = allow_single_execveat(sp[0], p->pid);
            sp[0] = -1;
            if (!launch_allowed) {
                (void)kill(p->pid, SIGKILL);
                while (waitpid(p->pid, NULL, 0) < 0 && errno == EINTR) {}
                p->pid = 0;
            }
        }
    }
    if (sp[0] >= 0) close(sp[0]);
    if (sp[1] >= 0) close(sp[1]);
    close(exec_fd);
    close(in_fd);
    if (vp[1] >= 0)
        close(vp[1]);
    if (ap[1] >= 0)
        close(ap[1]);
    if (mp[1] >= 0)
        close(mp[1]);
    p->vfd = vp[0];
    p->afd = ap[0];
    p->mfd = mp[0];
    return launch_allowed && fcntl(p->vfd, F_SETFL, O_NONBLOCK) == 0 &&
           (p->afd < 0 || fcntl(p->afd, F_SETFL, O_NONBLOCK) == 0) &&
           (p->mfd < 0 || fcntl(p->mfd, F_SETFL, O_NONBLOCK) == 0);
}

static void close_pipe(int *fd)
{
    if (*fd >= 0) {
        close(*fd);
        *fd = -1;
    }
}

static void drain_pts(struct inq_video_player *p)
{
    while (p->mfd >= 0) {
        char *newline = memchr(p->meta_buf, '\n', p->meta_len);
        if (newline) {
            size_t len = (size_t)(newline - p->meta_buf);
            p->meta_buf[len] = '\0';
            if (len > 0u && p->meta_buf[0] != '#') {
                if (p->pts_fill == p->pts_cap) {
                    if (p->pts_cap >= 131072u) {
                        *newline = '\n';
                        return;
                    }
                    size_t cap = p->pts_cap ? p->pts_cap * 2u : 256u;
                    int64_t *ring = malloc(cap * sizeof(*ring));
                    if (!ring) {
                        close_pipe(&p->mfd);
                        return;
                    }
                    for (size_t i = 0u; i < p->pts_fill; ++i)
                        ring[i] = p->pts_ring[(p->pts_read + i) % p->pts_cap];
                    free(p->pts_ring);
                    p->pts_ring = ring;
                    p->pts_read = 0u;
                    p->pts_cap = cap;
                }
                char *end;
                errno = 0;
                long long ms = strtoll(p->meta_buf, &end, 10);
                if (end == p->meta_buf || (*end != '\0' && !(*end == '\r' && end[1] == '\0'))) {
                    close_pipe(&p->mfd);
                    return;
                }
                int64_t ns;
                if (ms > INT64_MAX / 1000000LL)
                    ns = INT64_MAX;
                else if (ms < INT64_MIN / 1000000LL)
                    ns = INT64_MIN;
                else
                    ns = (int64_t)ms * 1000000LL;
                p->pts_ring[(p->pts_read + p->pts_fill) % p->pts_cap] = ns;
                ++p->pts_fill;
            }
            size_t used = len + 1u;
            p->meta_len -= used;
            memmove(p->meta_buf, p->meta_buf + used, p->meta_len);
            continue;
        }
        if (p->meta_len == sizeof p->meta_buf) {
            close_pipe(&p->mfd);
            return;
        }
        ssize_t n = read(p->mfd, p->meta_buf + p->meta_len,
                         sizeof p->meta_buf - p->meta_len);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            return;
        if (n <= 0) {
            close_pipe(&p->mfd);
            return;
        }
        p->has_io_stall = false;
        p->meta_len += (size_t)n;
    }
}

static void close_audio_spill(struct inq_video_player *p)
{
    if (p->audio_spill_fd >= 0)
        close(p->audio_spill_fd);
    p->audio_spill_fd = -1;
    p->audio_spill_read_off = p->audio_spill_fill = p->audio_spill_cap = 0u;
    p->audio_spill_pending_off = p->audio_spill_pending_len = 0u;
    p->audio_spill_failed = false;
}

static void push_s16le_to_ring(struct inq_video_player *p, const uint8_t *buf, size_t frames)
{
    size_t pos = (p->audio_read + p->audio_fill) % p->audio_cap;
    for (size_t i = 0u; i < frames; ++i) {
        uint16_t left = read_u16le(buf + i * 4u);
        uint16_t right = read_u16le(buf + i * 4u + 2u);
        p->audio_ring[pos * 2u] = (int16_t)(left > INT16_MAX ? (int32_t)left - 65536 : left);
        p->audio_ring[pos * 2u + 1u] = (int16_t)(right > INT16_MAX ? (int32_t)right - 65536 : right);
        pos = (pos + 1u) % p->audio_cap;
    }
    p->audio_fill += frames;
}

static uint64_t audio_spill_available_bytes(struct inq_video_player *p)
{
    struct rlimit lim;
    uint64_t cap = INQ_VIDEO_AUDIO_SPILL_MAX_BYTES;
    if (p->audio_spill_failed)
        return 0u;
    if (getrlimit(RLIMIT_FSIZE, &lim) != 0) {
        p->audio_spill_failed = true;
        return 0u;
    }
    if (lim.rlim_cur != RLIM_INFINITY && (uint64_t)lim.rlim_cur < cap)
        cap = (uint64_t)lim.rlim_cur;
    cap &= ~UINT64_C(3);
    if (p->audio_spill_fd < 0) {
        if (cap < 4u || (p->audio_spill_fd = create_mem_input_fd(NULL, 0u)) < 0) {
            p->audio_spill_failed = true;
            return 0u;
        }
        p->audio_spill_cap = cap;
        p->audio_spill_read_off = p->audio_spill_fill = 0u;
    }
    if (p->audio_spill_fill >= p->audio_spill_cap)
        return 0u;
    uint64_t woff = (p->audio_spill_read_off + p->audio_spill_fill) % p->audio_spill_cap;
    if (woff >= cap)
        return 0u;
    uint64_t available = p->audio_spill_cap - p->audio_spill_fill;
    if (cap < p->audio_spill_cap && available > cap - woff)
        available = cap - woff;
    return available & ~UINT64_C(3);
}

static ssize_t pwrite_no_sigxfsz(int fd, const void *buf, size_t len, off_t off)
{
    sigset_t pending, mask, old_mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGXFSZ);
    bool masked = pthread_sigmask(SIG_BLOCK, &mask, &old_mask) == 0;
    if (!masked) {
        errno = EPERM;
        return -1;
    }
    bool was_pending = sigpending(&pending) == 0 && sigismember(&pending, SIGXFSZ) == 1;
    ssize_t n;
    do {
        n = pwrite(fd, buf, len, off);
    } while (n < 0 && errno == EINTR);
    int saved_errno = errno;
    if (n < 0 && saved_errno == EFBIG && !was_pending) {
        struct timespec zero = { 0, 0 };
        while (sigtimedwait(&mask, NULL, &zero) < 0 && errno == EINTR) {}
    }
    (void)pthread_sigmask(SIG_SETMASK, &old_mask, NULL);
    errno = saved_errno;
    return n;
}

static bool spill_audio_bytes(struct inq_video_player *p, const uint8_t *buf, size_t bytes)
{
    if (bytes == 0u)
        return false;
    if (p->audio_spill_failed || bytes > audio_spill_available_bytes(p))
        goto failed;
    uint64_t woff = (p->audio_spill_read_off + p->audio_spill_fill) % p->audio_spill_cap;
    size_t first = bytes;
    if ((uint64_t)first > p->audio_spill_cap - woff)
        first = (size_t)(p->audio_spill_cap - woff);
    size_t written = 0u;
    while (written < bytes) {
        size_t end = written < first ? first : bytes;
        off_t off = written < first ? (off_t)(woff + written) : (off_t)(written - first);
        ssize_t n = pwrite_no_sigxfsz(p->audio_spill_fd, buf + written, end - written, off);
        if (n <= 0)
            goto failed;
        written += (size_t)n;
    }
    p->audio_spill_fill += bytes;
    return true;
failed:
    memcpy(p->audio_spill_pending, buf, bytes);
    p->audio_spill_pending_off = 0u;
    p->audio_spill_pending_len = bytes;
    p->audio_spill_failed = true;
    return false;
}

static void refill_audio_ring_from_spill(struct inq_video_player *p)
{
    uint8_t buf[INQ_VIDEO_AUDIO_CHUNK_BYTES];
    while (p->audio_spill_fd >= 0 && p->audio_spill_fill > 0u &&
           p->audio_fill < p->audio_cap) {
        size_t want = (p->audio_cap - p->audio_fill) * 4u;
        uint64_t remaining = p->audio_spill_fill;
        if (remaining > p->audio_spill_cap - p->audio_spill_read_off)
            remaining = p->audio_spill_cap - p->audio_spill_read_off;
        if (want > sizeof buf)
            want = sizeof buf;
        if ((uint64_t)want > remaining)
            want = (size_t)remaining;
        want &= ~(size_t)3u;
        size_t got = 0u;
        do {
            ssize_t n = pread(p->audio_spill_fd, buf + got, want - got,
                              (off_t)(p->audio_spill_read_off + got));
            if (n < 0 && errno == EINTR)
                continue;
            if (n <= 0) {
                close_audio_spill(p);
                close_pipe(&p->vfd);
                close_pipe(&p->afd);
                close_pipe(&p->mfd);
                p->draining = true;
                p->has_frame = false;
                return;
            }
            got += (size_t)n;
        } while ((got & 3u) != 0u);
        if (p->audio_spill_fd < 0)
            break;
        push_s16le_to_ring(p, buf, got / 4u);
        p->audio_spill_read_off = (p->audio_spill_read_off + got) % p->audio_spill_cap;
        p->audio_spill_fill -= got;
    }
    if (p->audio_spill_fill == 0u &&
        p->audio_spill_pending_off < p->audio_spill_pending_len && p->audio_fill < p->audio_cap) {
        size_t frames = (p->audio_spill_pending_len - p->audio_spill_pending_off) / 4u;
        if (frames > p->audio_cap - p->audio_fill)
            frames = p->audio_cap - p->audio_fill;
        push_s16le_to_ring(p, p->audio_spill_pending + p->audio_spill_pending_off, frames);
        p->audio_spill_pending_off += frames * 4u;
        if (p->audio_spill_pending_off == p->audio_spill_pending_len) {
            p->audio_spill_pending_off = p->audio_spill_pending_len = 0u;
        }
    }
    if (p->audio_spill_fd >= 0 && p->audio_spill_fill == 0u) {
        p->audio_spill_read_off = 0u;
        (void)ftruncate(p->audio_spill_fd, 0);
    }
    if (p->audio_spill_pending_off == p->audio_spill_pending_len &&
        (p->audio_spill_fd < 0 || p->audio_spill_fill < p->audio_spill_cap))
        p->audio_spill_failed = false;
}

static bool audio_pipe_blocked(const struct inq_video_player *p)
{
    return p->afd >= 0 && (p->audio_spill_pending_off < p->audio_spill_pending_len ||
           (p->audio_spill_failed && (p->audio_spill_fill > 0u ||
                                      p->audio_fill >= p->audio_cap)));
}

static void drain_audio(struct inq_video_player *p)
{
    if (p->audio_spill_pending_off < p->audio_spill_pending_len)
        return;
    uint8_t buf[8192];
    for (unsigned int i = 0u; p->afd >= 0 && i < 32u; ++i) {
        while (p->audio_fill + sizeof buf / 4u > p->audio_cap &&
               p->audio_cap < INQ_VIDEO_AUDIO_RING_MAX_FRAMES) {
            size_t new_cap = p->audio_cap * 2u;
            if (new_cap > INQ_VIDEO_AUDIO_RING_MAX_FRAMES)
                new_cap = INQ_VIDEO_AUDIO_RING_MAX_FRAMES;
            int16_t *ring = malloc(new_cap * 2u * sizeof(*ring));
            if (!ring)
                break;
            size_t first = p->audio_cap - p->audio_read;
            if (first > p->audio_fill)
                first = p->audio_fill;
            memcpy(ring, p->audio_ring + p->audio_read * 2u, first * 2u * sizeof(*ring));
            memcpy(ring + first * 2u, p->audio_ring, (p->audio_fill - first) * 2u * sizeof(*ring));
            free(p->audio_ring);
            p->audio_ring = ring;
            p->audio_read = 0u;
            p->audio_cap = new_cap;
        }
        size_t cap = sizeof buf - p->audio_rem_len;
        if (audio_pipe_blocked(p))
            return;
        uint64_t room;
        if (p->audio_spill_fill > 0u) {
            room = audio_spill_available_bytes(p);
        } else {
            room = (uint64_t)(p->audio_cap - p->audio_fill) * 4u;
            if (room < sizeof buf)
                room += audio_spill_available_bytes(p);
        }
        if (room < 4u || room <= p->audio_rem_len) {
            if (p->audio_spill_fill > 0u || p->audio_fill >= p->audio_cap)
                p->audio_spill_failed = true;
            return;
        }
        if ((uint64_t)cap > room - p->audio_rem_len)
            cap = (size_t)(room - p->audio_rem_len);
        memcpy(buf, p->audio_rem, p->audio_rem_len);
        ssize_t n = read(p->afd, buf + p->audio_rem_len, cap);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            return;
        if (n <= 0) {
            close_pipe(&p->afd);
            return;
        }
        p->has_io_stall = false;

        size_t len = p->audio_rem_len + (size_t)n;
        size_t frames = len / 4u;
        p->audio_rem_len = len % 4u;
        memcpy(p->audio_rem, buf + frames * 4u, p->audio_rem_len);
        if (p->audio_spill_fill > 0u) {
            if (frames > 0u)
                (void)spill_audio_bytes(p, buf, frames * 4u);
        } else {
            size_t fit = p->audio_cap - p->audio_fill;
            if (fit > frames)
                fit = frames;
            push_s16le_to_ring(p, buf, fit);
            if (frames > fit)
                (void)spill_audio_bytes(p, buf + fit * 4u, (frames - fit) * 4u);
        }
    }
}

static void finish_video_pipe(struct inq_video_player *p)
{
    struct timespec start, now;
    if (clock_gettime(CLOCK_MONOTONIC, &start) != 0)
        return;
    while (p->afd >= 0) {
        if (audio_pipe_blocked(p)) {
            drain_audio(p);
            if (p->afd < 0 || audio_pipe_blocked(p))
                break;
        }
        if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
            break;
        int64_t elapsed = (int64_t)(now.tv_sec - start.tv_sec) * 1000000000LL +
                          now.tv_nsec - start.tv_nsec;
        if (elapsed >= 16000000LL)
            break;
        struct pollfd audio = { p->afd, POLLIN, 0 };
        int timeout = (int)((16000000LL - elapsed + 999999LL) / 1000000LL);
        int ready = poll(&audio, 1u, timeout);
        if (ready > 0) {
            drain_audio(p);
        } else if (ready < 0 && errno != EINTR) {
            break;
        }
    }
}

static bool poll_video_frame(struct inq_video_player *p, uint32_t wait_ms)
{
    if (p->vfd < 0)
        return false;
    size_t row_bytes = p->w * 4u;
    struct timespec start, now;
    if (clock_gettime(CLOCK_MONOTONIC, &start) != 0)
        goto failed;
    while (p->vfd >= 0) {
        ssize_t n = -1;
        bool video_progress = false;
        if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
            goto failed;
        uint64_t now_ns = (uint64_t)now.tv_sec * 1000000000u + (uint64_t)now.tv_nsec;
        if (p->afd >= 0 && p->audio_fill >= p->audio_cap &&
            p->audio_cap < INQ_VIDEO_AUDIO_RING_MAX_FRAMES)
            drain_audio(p);
        drain_pts(p);
        if (p->vrow_index == p->h && (p->pts_fill > 0u || p->mfd < 0))
            goto frame_ready;
        bool audio_blocked = audio_pipe_blocked(p);
        if (!p->has_io_stall) {
            p->io_stall_start_ns = now_ns;
            p->has_io_stall = true;
        }
        int64_t elapsed_ns = (int64_t)(now.tv_sec - start.tv_sec) * 1000000000LL +
                             now.tv_nsec - start.tv_nsec;
        int64_t limit_ns = (int64_t)wait_ms * 1000000LL;
        if (wait_ms > 0u && elapsed_ns >= limit_ns) {
            if (p->has_io_stall && now_ns - p->io_stall_start_ns >= 5000000000ULL)
                goto failed;
            return false;
        }
        int timeout = wait_ms > 0u ? (int)((limit_ns - elapsed_ns + 999999LL) / 1000000LL) : 0;
        if (timeout > 50)
            timeout = 50;
        struct pollfd fds[3] = { { p->vrow_index == p->h ? -1 : p->vfd, POLLIN, 0 },
            { audio_blocked ? -1 : p->afd, POLLIN, 0 },
            { p->pts_fill < 131072u ? p->mfd : -1, POLLIN, 0 } };
        int ready = poll(fds, 3u, timeout);
        if (ready < 0 && errno == EINTR)
            continue;
        if (ready < 0)
            goto failed;
        if (ready == 0) {
            if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
                goto failed;
            now_ns = (uint64_t)now.tv_sec * 1000000000u + (uint64_t)now.tv_nsec;
            if (p->has_io_stall && now_ns - p->io_stall_start_ns >= 5000000000ULL)
                goto failed;
            if (wait_ms == 0u)
                return false;
            continue;
        }
        if (fds[1].revents)
            drain_audio(p);
        if (fds[2].revents)
            drain_pts(p);
        uint8_t chunk[8192];
        while (fds[0].revents && p->vrow_index < p->h) {
            size_t remaining = (p->h - p->vrow_index) * row_bytes - p->vrow_offset;
            n = read(p->vfd, chunk, remaining < sizeof chunk ? remaining : sizeof chunk);
            if (n < 0 && errno == EINTR)
                continue;
            if (n <= 0)
                break;
            video_progress = true;
            size_t offset = 0u;
            while (offset < (size_t)n) {
                size_t copy = row_bytes - p->vrow_offset;
                if (copy > (size_t)n - offset)
                    copy = (size_t)n - offset;
                memcpy(p->next_rgba + p->vrow_index * p->stride_bytes + p->vrow_offset,
                       chunk + offset, copy);
                offset += copy;
                p->vrow_offset += copy;
                if (p->vrow_offset == row_bytes) {
                    p->vrow_offset = 0u;
                    ++p->vrow_index;
                }
            }
        }
        if (video_progress)
            p->has_io_stall = false;
frame_ready:
        if (p->vrow_index == p->h) {
            if (p->pts_fill > 0u) {
                p->next_pts_ns = p->pts_ring[p->pts_read];
                p->pts_read = (p->pts_read + 1u) % p->pts_cap;
                --p->pts_fill;
                p->has_next_pts = true;
            } else if (p->mfd >= 0) {
                if (wait_ms == 0u)
                    return false;
                continue;
            } else {
                p->has_next_pts = false;
            }
            p->vrow_index = 0u;
            p->has_next_frame = true;
            return true;
        }
        if (!fds[0].revents || (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))) {
            if (!video_progress) {
                if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
                    goto failed;
                now_ns = (uint64_t)now.tv_sec * 1000000000u + (uint64_t)now.tv_nsec;
                if (p->has_io_stall && now_ns - p->io_stall_start_ns >= 5000000000ULL)
                    goto failed;
            }
            if (wait_ms == 0u)
                return false;
            continue;
        }
        if (n == 0 && p->vrow_index == 0u && p->vrow_offset == 0u) {
            p->vframe_eof = true;
            close_pipe(&p->vfd);
            p->has_io_stall = false;
            p->draining = true;
            return false;
        }
        if (n <= 0)
            goto failed;
    }
failed:
    p->vrow_index = 0u;
    p->vrow_offset = 0u;
    p->has_next_frame = false;
    close_pipe(&p->vfd);
    close_pipe(&p->afd);
    p->draining = true;
    p->has_frame = false;
    return false;
}

static bool present_video_frame(struct inq_video_player *p)
{
    uint8_t *previous = p->rgba;
    p->rgba = p->next_rgba;
    p->next_rgba = previous;
    return true;
}

static void fill_opaque_black(uint8_t *rgba, uint32_t w, uint32_t h, uint32_t stride_bytes)
{
    for (uint32_t y = 0u; y < h; ++y) {
        uint8_t *row = rgba + (size_t)y * stride_bytes;
        for (uint32_t x = 0u; x < w; ++x) {
            uint8_t *px = row + (size_t)x * 4u;
            px[0] = px[1] = px[2] = 0u;
            px[3] = 255u;
        }
    }
}

static uint64_t compute_subproc_next_due_ns(const struct inq_video_player *p, int64_t next_pts_ns)
{
    if (p->has_base_pts && p->has_next_pts && next_pts_ns >= p->base_pts_ns) {
        uint64_t rel = (uint64_t)next_pts_ns - (uint64_t)p->base_pts_ns;
        return rel > p->cur_pts_ns ? rel : p->cur_pts_ns;
    }
    return add_ns(p->cur_pts_ns, p->frame_dur_ns);
}

static void queue_next_frame(struct inq_video_player *p)
{
    if (!p->has_next_frame && !p->draining)
        (void)poll_video_frame(p, 0u);
    p->next_due_ns = p->has_next_frame ? compute_subproc_next_due_ns(p, p->next_pts_ns) :
        add_ns(p->cur_pts_ns, p->frame_dur_ns);
}

static void stop_ffmpeg(struct inq_video_player *p);

static bool prepend_subproc_audio_silence(struct inq_video_player *p, uint64_t ns)
{
    uint64_t seconds = ns / 1000000000ULL;
    size_t gap = seconds >= 5u ? INQ_VIDEO_AUDIO_MAX_GAP :
        (size_t)(seconds * INQ_VIDEO_AUDIO_RATE +
                 (ns % 1000000000ULL) * INQ_VIDEO_AUDIO_RATE / 1000000000ULL);
    size_t needed = p->audio_fill + gap;
    if (needed > p->audio_cap) {
        size_t cap = p->audio_cap;
        while (cap < needed && cap < INQ_VIDEO_AUDIO_RING_MAX_FRAMES)
            cap *= 2u;
        if (cap > INQ_VIDEO_AUDIO_RING_MAX_FRAMES)
            cap = INQ_VIDEO_AUDIO_RING_MAX_FRAMES;
        if (cap < needed)
            return false;
        int16_t *ring = malloc(cap * 2u * sizeof(*ring));
        if (!ring)
            return false;
        size_t first = p->audio_cap - p->audio_read;
        if (first > p->audio_fill)
            first = p->audio_fill;
        memcpy(ring + gap * 2u, p->audio_ring + p->audio_read * 2u, first * 2u * sizeof(*ring));
        memcpy(ring + (gap + first) * 2u, p->audio_ring,
               (p->audio_fill - first) * 2u * sizeof(*ring));
        free(p->audio_ring);
        p->audio_ring = ring;
        p->audio_cap = cap;
        p->audio_read = 0u;
        memset(ring, 0, gap * 2u * sizeof(*ring));
    } else {
        p->audio_read = (p->audio_read + p->audio_cap - gap) % p->audio_cap;
        for (size_t i = 0u; i < gap; ++i) {
            size_t pos = (p->audio_read + i) % p->audio_cap;
            p->audio_ring[pos * 2u] = 0;
            p->audio_ring[pos * 2u + 1u] = 0;
        }
    }
    p->audio_fill += gap;
    return true;
}

static struct inq_video_player *open_owned_buffer(uint8_t *raw, size_t len)
{
    struct inq_video_player *p = calloc(1u, sizeof(*p));
    if (!p) {
        free(raw);
        return NULL;
    }
    p->vfd = -1;
    p->afd = -1;
    p->mfd = -1;
    p->audio_spill_fd = -1;
    p->audio_cap = INQ_VIDEO_AUDIO_RING_FRAMES;

    int in_fd = -1;
    int exec_fd = -1;
    if (parse_asf_header(raw, len, &p->w, &p->h, &p->frame_dur_ns,
                         &p->has_audio) &&
        (exec_fd = open_trusted_ffmpeg_fd()) >= 0)
        in_fd = create_mem_input_fd(raw, len);
    if (in_fd < 0) {
        if (exec_fd >= 0)
            close(exec_fd);
        goto fail;
    }

    p->stride_bytes = (p->w * 4u + 63u) & ~(uint32_t)63u;
    size_t frame_bytes = (size_t)p->stride_bytes * p->h + 64u;
    p->rgba = calloc(1u, frame_bytes);
    p->next_rgba = calloc(1u, frame_bytes);
    if (p->has_audio)
        p->audio_ring = malloc(INQ_VIDEO_AUDIO_RING_FRAMES * 2u * sizeof(*p->audio_ring));
    if (!p->rgba || !p->next_rgba || (p->has_audio && !p->audio_ring)) {
        close(in_fd);
        close(exec_fd);
        goto fail;
    }
    struct timespec start, now;
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (!start_ffmpeg(p, in_fd, exec_fd))
            goto fail;
        if (clock_gettime(CLOCK_MONOTONIC, &start) != 0)
            goto fail;
        while (!p->has_next_frame && !p->draining) {
            if (audio_pipe_blocked(p))
                break;
            if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
                goto fail;
            int64_t elapsed = (int64_t)(now.tv_sec - start.tv_sec) * 1000000000LL +
                              now.tv_nsec - start.tv_nsec;
            if (elapsed >= 10000000000LL)
                break;
            uint32_t wait_ms = (uint32_t)((10000000000LL - elapsed + 999999LL) / 1000000LL);
            (void)poll_video_frame(p, wait_ms < 50u ? wait_ms : 50u);
        }
        if (p->has_next_frame || (audio_pipe_blocked(p) && !p->draining))
            break;
        if (attempt != 0 || !p->has_audio || !p->draining)
            goto fail;
        stop_ffmpeg(p);
        close_audio_spill(p);
        p->audio_fill = p->audio_read = p->audio_rem_len = 0u;
        free(p->audio_ring);
        p->audio_ring = NULL;
        p->vrow_index = p->vrow_offset = 0u;
        p->meta_len = 0u;
        p->pts_read = p->pts_fill = 0u;
        p->has_base_pts = p->has_next_pts = false;
        p->draining = p->vframe_eof = p->has_io_stall = false;
        p->has_audio = false;
        exec_fd = open_trusted_ffmpeg_fd();
        if (exec_fd < 0)
            goto fail;
        in_fd = create_mem_input_fd(raw, len);
        if (in_fd < 0) {
            close(exec_fd);
            goto fail;
        }
    }
    if (!p->has_next_frame && audio_pipe_blocked(p) && !p->draining) {
        fill_opaque_black(p->rgba, p->w, p->h, p->stride_bytes);
        p->has_frame = true;
        p->frame_seq = 1u;
        p->cur_pts_ns = 0u;
        p->base_pts_ns = 0;
        p->has_base_pts = true;
        p->next_due_ns = 0u;
        free(raw);
        return p;
    }
    if (!p->has_next_frame)
        goto fail;
    if (p->has_audio && p->has_next_pts && p->next_pts_ns > 0) {
        fill_opaque_black(p->rgba, p->w, p->h, p->stride_bytes);
        p->has_frame = true;
        p->frame_seq = 1u;
        p->cur_pts_ns = 0u;
        p->base_pts_ns = 0;
        p->has_base_pts = true;
        p->next_due_ns = (uint64_t)p->next_pts_ns;
        p->has_next_pts = false;
        free(raw);
        return p;
    }
    if (p->has_next_pts) {
        p->base_pts_ns = p->has_audio && p->next_pts_ns >= 0 ? 0 : p->next_pts_ns;
        p->has_base_pts = true;
        if (p->has_audio && p->next_pts_ns < 0 &&
            !prepend_subproc_audio_silence(p, 0u - (uint64_t)p->next_pts_ns))
            goto fail;
        p->has_next_pts = false;
    }
    p->cur_pts_ns = 0u;
    present_video_frame(p);
    p->has_next_frame = false;
    p->has_frame = true;
    p->frame_seq = 1u;
    queue_next_frame(p);
    if (!p->has_next_frame && !p->draining && clock_gettime(CLOCK_MONOTONIC, &now) == 0) {
        int64_t elapsed = (int64_t)(now.tv_sec - start.tv_sec) * 1000000000LL +
                          now.tv_nsec - start.tv_nsec;
        if (elapsed < 5000000000LL) {
            uint32_t wait_ms = (uint32_t)((5000000000LL - elapsed) / 1000000LL);
            if (wait_ms > 0u && poll_video_frame(p, wait_ms < 200u ? wait_ms : 200u))
                p->next_due_ns = compute_subproc_next_due_ns(p, p->next_pts_ns);
        }
    }
    if (!p->has_frame)
        goto fail;
    free(raw);
    return p;

fail:
    free(raw);
    inq_video_destroy(p);
    return NULL;
}

static pid_t wait_for_ffmpeg(pid_t pid, int *out_status, int flags)
{
    pid_t result;
    do {
        result = waitpid(pid, out_status, flags);
    } while (result < 0 && errno == EINTR);
    return result;
}

static void signal_ffmpeg_group(pid_t pid, int sig)
{
    if (kill(-pid, sig) != 0 && (errno == ESRCH || errno == EPERM))
        (void)kill(pid, sig);
}

static void stop_ffmpeg(struct inq_video_player *p)
{
    close_pipe(&p->vfd);
    close_pipe(&p->afd);
    close_pipe(&p->mfd);
    if (p->pid > 0 && wait_for_ffmpeg(p->pid, NULL, WNOHANG) == 0) {
        signal_ffmpeg_group(p->pid, SIGTERM);
        bool running = true;
        for (unsigned int i = 0u; i < 20u && running; ++i) {
            (void)poll(NULL, 0u, 10);
            running = wait_for_ffmpeg(p->pid, NULL, WNOHANG) == 0;
        }
        if (running) {
            signal_ffmpeg_group(p->pid, SIGKILL);
            (void)wait_for_ffmpeg(p->pid, NULL, 0);
        }
    }
    p->pid = 0;
}

void inq_video_destroy(struct inq_video_player *p)
{
    if (!p)
        return;
    stop_ffmpeg(p);
    close_audio_spill(p);
    free(p->rgba);
    free(p->next_rgba);
    free(p->pts_ring);
    free(p->audio_ring);
    free(p);
}
#endif

#if defined(INQ_VIDEO_LIBAV) || defined(INQ_VIDEO_LINUX_CLI)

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
    if ((unsigned)lang > INQ_LANG_ES || !gamedata_dir || !*gamedata_dir ||
        !movie_name || !*movie_name || strlen(movie_name) >= 64u ||
        strchr(movie_name, '/') || strchr(movie_name, '\\') || strstr(movie_name, ".."))
        return NULL;

    struct inq_vfs *vfs = inq_vfs_create();
    if (!vfs)
        return NULL;
    size_t dir_len = strlen(gamedata_dir);
    if (dir_len > SIZE_MAX - 32u) {
        inq_vfs_destroy(vfs);
        return NULL;
    }
    size_t archive_cap = dir_len + 32u;
    char *archive = malloc(archive_cap);
    if (!archive) {
        inq_vfs_destroy(vfs);
        return NULL;
    }
#ifdef _WIN32
    const char sep = '\\';
#else
    const char sep = '/';
#endif
    snprintf(archive, archive_cap, "%s%c01_video.dat", gamedata_dir, sep);
    enum inq_vfs_error err = inq_vfs_mount_archive(vfs, archive);
    if (err == INQ_VFS_OK) {
        snprintf(archive, archive_cap, "%s%c02_patch.dat", gamedata_dir, sep);
        err = inq_vfs_mount_archive(vfs, archive);
        if (err == INQ_VFS_ERR_NOT_FOUND) err = INQ_VFS_OK;
    }
    static const char *const overlays[][2] = {
        [INQ_LANG_EN] = { NULL, NULL },
        [INQ_LANG_CZ] = { "03_cz.dat", "03_czpatch.dat" },
        [INQ_LANG_FR] = { "03_fr.dat", "03_frpatch.dat" },
        [INQ_LANG_ES] = { "03_es.dat", "03_espatch.dat" }
    };
    for (size_t i = 0u; err == INQ_VFS_OK && i < 2u && overlays[lang][i]; ++i) {
        snprintf(archive, archive_cap, "%s%c%s", gamedata_dir, sep, overlays[lang][i]);
        err = inq_vfs_mount_archive(vfs, archive);
        if (err == INQ_VFS_ERR_NOT_FOUND) err = INQ_VFS_OK;
    }

    struct inq_video_player *player = err == INQ_VFS_OK ? inq_video_open_vfs(vfs, movie_name, lang) : NULL;
    free(archive);
    inq_vfs_destroy(vfs);
    return player;
}

struct inq_video_player *inq_video_open_gamedata(const char *gamedata_dir, const char *movie_name)
{
    return inq_video_open_gamedata_lang(gamedata_dir, movie_name, INQ_LANG_EN);
}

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
    if (!p || p->paused == paused)
        return;
    p->paused = paused;
#ifdef INQ_VIDEO_LINUX_CLI
    p->has_io_stall = false;
    p->has_exit_wait = false;
#endif
}

bool inq_video_advance_av(struct inq_video_player *p, uint64_t dt_ns, uint64_t queued_audio_frames)
{
    if (!p || p->paused || p->eof)
        return false;
    if (dt_ns > 250000000u)
        dt_ns = 250000000u;
    uint64_t consumed_frames = p->audio_played_frames > queued_audio_frames ?
        p->audio_played_frames - queued_audio_frames : 0u;
    bool audio_active = player_has_audio(p) &&
        !(player_audio_eof(p) && inq_video_pending_audio(p) == 0u && queued_audio_frames == 0u);
    if (audio_active && consumed_frames > 0u) {
        uint64_t clock_frames = consumed_frames;
        uint64_t audio_clock_ns = (clock_frames / INQ_VIDEO_AUDIO_RATE) * 1000000000ULL +
            ((clock_frames % INQ_VIDEO_AUDIO_RATE) * 1000000000ULL) / INQ_VIDEO_AUDIO_RATE;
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
            if (drift > 150000000u && (consumed_frames > p->last_audio_consumed || queued_audio_frames > 0u)) {
                /* Hold video clock without jumping backwards while audio catches up. */
            } else if (consumed_frames == p->last_audio_consumed &&
                       queued_audio_frames == 0u) {
                p->play_ns = add_ns(p->play_ns, dt_ns);
            } else {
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
    p->last_audio_consumed = consumed_frames;
    uint64_t previous_seq = p->frame_seq;
    while (!p->eof && p->play_ns >= p->next_due_ns) {
#ifdef INQ_VIDEO_LINUX_CLI
        if (!p->has_next_frame && !p->draining && poll_video_frame(p, 16u)) {
            p->next_due_ns = compute_subproc_next_due_ns(p, p->next_pts_ns);
            if (p->play_ns < p->next_due_ns)
                break;
        }
        if (!p->has_next_frame && !p->draining) {
            p->play_ns = p->next_due_ns;
            break;
        }
#endif
        if (!p->has_next_frame) {
#ifdef INQ_VIDEO_LINUX_CLI
            finish_video_pipe(p);
            if (p->afd >= 0) {
                struct timespec now;
                if (clock_gettime(CLOCK_MONOTONIC, &now) == 0) {
                    uint64_t now_ns = (uint64_t)now.tv_sec * 1000000000ULL + (uint64_t)now.tv_nsec;
                    if (!p->has_io_stall) {
                        p->io_stall_start_ns = now_ns;
                        p->has_io_stall = true;
                    } else if (now_ns - p->io_stall_start_ns >= 5000000000ULL) {
                        close_pipe(&p->afd);
                    }
                }
            }
            if (p->afd >= 0) {
                p->play_ns = p->next_due_ns;
                break;
            }
            /* Match libav EOF: buffered PCM remains available to drain after video finishes. */
            if (p->draining && p->pid > 0) {
                int status;
                pid_t result = wait_for_ffmpeg(p->pid, &status, WNOHANG);
                if (result == 0) {
                    (void)poll(NULL, 0u, 1);
                    result = wait_for_ffmpeg(p->pid, &status, WNOHANG);
                }
                if (result == 0) {
                    struct timespec now;
                    if (clock_gettime(CLOCK_MONOTONIC, &now) == 0) {
                        uint64_t now_ns = (uint64_t)now.tv_sec * 1000000000ULL + (uint64_t)now.tv_nsec;
                        if (!p->has_exit_wait) {
                            p->exit_wait_start_ns = now_ns;
                            p->has_exit_wait = true;
                        }
                        if (now_ns - p->exit_wait_start_ns < 500000000ULL) {
                            p->play_ns = p->next_due_ns;
                            break;
                        }
                    }
                    signal_ffmpeg_group(p->pid, SIGKILL);
                    if (wait_for_ffmpeg(p->pid, NULL, WNOHANG) == p->pid)
                        p->pid = 0;
                    p->has_exit_wait = false;
                    p->has_frame = false;
                } else if (result == p->pid) {
                    p->pid = 0;
                    p->has_exit_wait = false;
                    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
                        p->has_frame = false;
                } else {
                    p->pid = 0;
                    p->has_exit_wait = false;
                    p->has_frame = false;
                }
            }
#endif
            p->eof = true;
            break;
        }
        uint64_t presented_pts = p->next_due_ns;
        p->has_next_frame = false;
        if (!present_video_frame(p)) {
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
#ifdef INQ_VIDEO_LIBAV
    if (max_frames)
        fill_separate_audio(p);
#endif
    size_t popped = 0u;
    while (popped < max_frames) {
#ifdef INQ_VIDEO_LINUX_CLI
        if (p->audio_fill == 0u) {
            refill_audio_ring_from_spill(p);
            if (p->audio_spill_fill == 0u && p->afd >= 0)
                drain_audio(p);
        }
#endif
        size_t count = max_frames - popped;
        if (count > p->audio_fill)
            count = p->audio_fill;
        if (count == 0u)
            break;
        for (size_t i = 0u; i < count; ++i) {
            memcpy(dst_stereo + (popped + i) * 2u, p->audio_ring + p->audio_read * 2u,
                   2u * sizeof(*dst_stereo));
            p->audio_read = (p->audio_read + 1u) % p->audio_cap;
        }
        p->audio_fill -= count;
        popped += count;
    }
    p->audio_played_frames += popped;
#ifdef INQ_VIDEO_LINUX_CLI
    refill_audio_ring_from_spill(p);
    if (p->audio_spill_fill == 0u &&
        p->afd >= 0 && p->audio_fill < p->audio_cap / 2u)
        drain_audio(p);
#endif
    return popped;
}

size_t inq_video_pending_audio(const struct inq_video_player *p)
{
    if (!p)
        return 0u;
#ifdef INQ_VIDEO_LINUX_CLI
    uint64_t spill_frames = p->audio_spill_fill / 4u;
    spill_frames += (p->audio_spill_pending_len - p->audio_spill_pending_off) / 4u;
    if (spill_frames > SIZE_MAX - p->audio_fill)
        return SIZE_MAX;
    return p->audio_fill + (size_t)spill_frames;
#else
    return p->audio_fill;
#endif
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
