/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "audio_internal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static const double INQ_AUDIO_PI = 3.14159265358979323846;

struct aa_biquad {
    double b0, b1, b2, a1, a2;
    double z1[INQ_AUDIO_CHANNELS], z2[INQ_AUDIO_CHANNELS];
};

struct aa_lowpass {
    struct aa_biquad stages[2];
    uint32_t rate;
    bool active;
};

static void aa_lowpass_init(struct aa_lowpass *lp, uint32_t src_rate)
{
    *lp = (struct aa_lowpass){0};
    lp->rate = src_rate;
    if (src_rate <= INQ_AUDIO_SAMPLE_RATE)
        return;

    lp->active = true;
    double fc = 0.42 * (double)INQ_AUDIO_SAMPLE_RATE;
    double k = tan(INQ_AUDIO_PI * fc / (double)src_rate);
    double k2 = k * k;
    static const double q[2] = {0.541196100146197, 1.3065629648763766};
    for (size_t s = 0u; s < 2u; ++s) {
        struct aa_biquad *st = &lp->stages[s];
        double norm = 1.0 / (1.0 + k / q[s] + k2);
        st->b0 = k2 * norm;
        st->b1 = 2.0 * st->b0;
        st->b2 = st->b0;
        st->a1 = 2.0 * (k2 - 1.0) * norm;
        st->a2 = (1.0 - k / q[s] + k2) * norm;
    }
}

static int16_t clamp_double_to_i16(double x)
{
    if (x >= 32767.0)
        return 32767;
    if (x <= -32768.0)
        return -32768;
    return (int16_t)(x >= 0.0 ? x + 0.5 : x - 0.5);
}

static void aa_lowpass_step(struct aa_lowpass *lp, int16_t frame[INQ_AUDIO_CHANNELS])
{
    if (!lp->active)
        return;

    for (size_t c = 0u; c < INQ_AUDIO_CHANNELS; ++c) {
        double x = (double)frame[c];
        for (size_t s = 0u; s < 2u; ++s) {
            struct aa_biquad *st = &lp->stages[s];
            double y = st->b0 * x + st->z1[c];
            st->z1[c] = st->b1 * x - st->a1 * y + st->z2[c];
            st->z2[c] = st->b2 * x - st->a2 * y;
            x = y;
        }
        frame[c] = clamp_double_to_i16(x);
    }
}

static uint16_t read_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | (uint16_t)p[1] << 8);
}

static uint32_t read_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
           (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static int16_t read_pcm16(const uint8_t *p)
{
    int32_t value = read_le16(p);
    if (value > INT16_MAX)
        value -= 65536;
    return (int16_t)value;
}

static int16_t interpolate(int16_t first, int16_t second, uint32_t frac)
{
    int64_t value = (int64_t)first * (INQ_AUDIO_SAMPLE_RATE - frac) +
                    (int64_t)second * frac;
    return (int16_t)(value / INQ_AUDIO_SAMPLE_RATE);
}

static int16_t read_wav_sample(const uint8_t *p, uint16_t bits)
{
    if (bits == 8u)
        return (int16_t)(((int32_t)p[0] - 128) * 256);
    if (bits == 16u)
        return read_pcm16(p);

    uint32_t raw = read_le32(p);
    float value;
    memcpy(&value, &raw, sizeof(raw));
    if (!isfinite(value))
        return 0;
    if (value >= 1.0f)
        return 32767;
    if (value <= -1.0f)
        return -32767;
    return (int16_t)(value * 32767.0f);
}

struct wav_info {
    const uint8_t *data;
    size_t in_frames, out_frames;
    size_t sample_bytes, frame_bytes;
    uint32_t rate;
    uint16_t encoding, channels, bits;
};

static enum inq_audio_load_err parse_wav_header(const uint8_t *buf, size_t len,
                                                struct wav_info *info)
{
    if (buf == NULL || len < 44u || len > INQ_AUDIO_MAX_RAW_BYTES ||
        memcmp(buf, "RIFF", 4u) != 0 || memcmp(buf + 8u, "WAVE", 4u) != 0)
        return INQ_AUDIO_LOAD_INVALID;

    uint32_t riff_size = read_le32(buf + 4u);
    if (riff_size < 4u || riff_size > len - 8u)
        return INQ_AUDIO_LOAD_INVALID;
    size_t end = (size_t)riff_size + 8u;
    const uint8_t *format = NULL;
    const uint8_t *data = NULL;
    size_t data_len = 0u;

    for (size_t off = 12u; off < end;) {
        if (end - off < 8u)
            return INQ_AUDIO_LOAD_INVALID;
        uint32_t csz = read_le32(buf + off + 4u);
        size_t available = end - off - 8u;
        size_t pad = csz & 1u;
        if (csz > available || pad > available - csz)
            return INQ_AUDIO_LOAD_INVALID;

        const uint8_t *payload = buf + off + 8u;
        if (format == NULL && csz >= 16u && memcmp(buf + off, "fmt ", 4u) == 0)
            format = payload;
        if (data == NULL && csz > 0u && memcmp(buf + off, "data", 4u) == 0) {
            data = payload;
            data_len = csz;
        }
        off += 8u + (size_t)csz + pad;
    }
    if (format == NULL || data == NULL)
        return INQ_AUDIO_LOAD_INVALID;

    uint16_t encoding = read_le16(format);
    uint16_t channels = read_le16(format + 2u);
    uint32_t rate = read_le32(format + 4u);
    uint16_t block_align = read_le16(format + 12u);
    uint16_t bits = read_le16(format + 14u);
    if (channels < 1u || channels > 2u || rate < 4000u || rate > 192000u ||
        !((encoding == 1u && (bits == 8u || bits == 16u)) ||
          (encoding == 3u && bits == 32u && sizeof(float) == sizeof(uint32_t))))
        return INQ_AUDIO_LOAD_INVALID;

    size_t sample_bytes = bits / 8u;
    size_t frame_bytes = channels * sample_bytes;
    if (block_align != frame_bytes || data_len % frame_bytes != 0u)
        return INQ_AUDIO_LOAD_INVALID;
    size_t in_frames = data_len / frame_bytes;
    if (in_frames == 0u)
        return INQ_AUDIO_LOAD_INVALID;

    uint64_t frame_count = ((uint64_t)in_frames * INQ_AUDIO_SAMPLE_RATE + rate - 1u) / rate;
    size_t output_frame_bytes = INQ_AUDIO_CHANNELS * sizeof(int16_t);
    if (frame_count > INQ_AUDIO_MAX_DECODED_PCM_BYTES / output_frame_bytes ||
        frame_count > SIZE_MAX / output_frame_bytes)
        return INQ_AUDIO_LOAD_INVALID;

    *info = (struct wav_info){
        .data = data, .in_frames = in_frames, .out_frames = (size_t)frame_count,
        .sample_bytes = sample_bytes, .frame_bytes = frame_bytes, .rate = rate,
        .encoding = encoding, .channels = channels, .bits = bits
    };
    return INQ_AUDIO_LOAD_OK;
}

enum inq_audio_load_err inq_audio_wav_decoded_bytes(const uint8_t *buf, size_t len,
                                                   size_t *out_bytes)
{
    if (!out_bytes)
        return INQ_AUDIO_LOAD_INVALID;
    *out_bytes = 0u;
    struct wav_info info;
    enum inq_audio_load_err err = parse_wav_header(buf, len, &info);
    if (err == INQ_AUDIO_LOAD_OK)
        *out_bytes = info.out_frames * INQ_AUDIO_CHANNELS * sizeof(int16_t);
    return err;
}

static void decode_wav_samples(const struct wav_info *info, int16_t *samples)
{
    size_t out_frames = info->out_frames;
    if (info->encoding == 1u && info->bits == 16u && info->channels == 2u &&
        info->rate == INQ_AUDIO_SAMPLE_RATE) {
        for (size_t i = 0u; i < out_frames * INQ_AUDIO_CHANNELS; ++i)
            samples[i] = read_pcm16(info->data + i * 2u);
    } else if (info->rate > INQ_AUDIO_SAMPLE_RATE) {
        struct aa_lowpass lp;
        aa_lowpass_init(&lp, info->rate);
        size_t fed = 0u;
        int16_t hist[2][INQ_AUDIO_CHANNELS] = {{0}};
        for (size_t i = 0u; i < out_frames; ++i) {
            uint64_t position = (uint64_t)i * info->rate;
            size_t index = (size_t)(position / INQ_AUDIO_SAMPLE_RATE);
            uint32_t frac = (uint32_t)(position % INQ_AUDIO_SAMPLE_RATE);
            size_t next = index + 1u < info->in_frames ? index + 1u : index;
            while (fed <= next) {
                const uint8_t *p = info->data + fed * info->frame_bytes;
                int16_t cur[INQ_AUDIO_CHANNELS];
                cur[0] = read_wav_sample(p, info->bits);
                cur[1] = info->channels == 1u ? cur[0] :
                         read_wav_sample(p + info->sample_bytes, info->bits);
                aa_lowpass_step(&lp, cur);
                memcpy(hist[0], hist[1], sizeof(hist[0]));
                memcpy(hist[1], cur, sizeof(hist[1]));
                ++fed;
            }
            const int16_t *first = next > index ? hist[0] : hist[1];
            const int16_t *second = hist[1];
            for (size_t c = 0u; c < INQ_AUDIO_CHANNELS; ++c)
                samples[i * INQ_AUDIO_CHANNELS + c] = interpolate(first[c], second[c], frac);
        }
    } else {
        for (size_t i = 0u; i < out_frames; ++i) {
            uint64_t position = (uint64_t)i * info->rate;
            size_t index = (size_t)(position / INQ_AUDIO_SAMPLE_RATE);
            uint32_t frac = (uint32_t)(position % INQ_AUDIO_SAMPLE_RATE);
            size_t next = index + 1u < info->in_frames ? index + 1u : index;
            for (size_t channel = 0u; channel < info->channels; ++channel) {
                size_t offset = channel * info->sample_bytes;
                int16_t first = read_wav_sample(info->data + index * info->frame_bytes + offset,
                                                info->bits);
                int16_t second = read_wav_sample(info->data + next * info->frame_bytes + offset,
                                                 info->bits);
                samples[i * INQ_AUDIO_CHANNELS + channel] = interpolate(first, second, frac);
            }
            if (info->channels == 1u)
                samples[i * INQ_AUDIO_CHANNELS + 1u] = samples[i * INQ_AUDIO_CHANNELS];
        }
    }
}

enum inq_audio_load_err inq_audio_decode_wav_into(const uint8_t *buf, size_t len,
                                                 int16_t *dst_samples, size_t dst_bytes,
                                                 size_t *out_frames)
{
    if (out_frames)
        *out_frames = 0u;
    if (!dst_samples)
        return INQ_AUDIO_LOAD_INVALID;

    struct wav_info info;
    enum inq_audio_load_err err = parse_wav_header(buf, len, &info);
    if (err != INQ_AUDIO_LOAD_OK)
        return err;
    if (dst_bytes < info.out_frames * INQ_AUDIO_CHANNELS * sizeof(int16_t))
        return INQ_AUDIO_LOAD_INVALID;

    decode_wav_samples(&info, dst_samples);
    if (out_frames)
        *out_frames = info.out_frames;
    return INQ_AUDIO_LOAD_OK;
}

enum inq_audio_load_err inq_audio_decode_wav_ex(const uint8_t *buf, size_t len,
                                               struct inq_audio_pcm *out)
{
    if (!out)
        return INQ_AUDIO_LOAD_INVALID;
    *out = (struct inq_audio_pcm){0};
    struct wav_info info;
    enum inq_audio_load_err err = parse_wav_header(buf, len, &info);
    if (err != INQ_AUDIO_LOAD_OK)
        return err;

    size_t output_frame_bytes = INQ_AUDIO_CHANNELS * sizeof(int16_t);
    size_t out_frames = info.out_frames;
    int16_t *samples = malloc(out_frames * output_frame_bytes);
    if (samples == NULL)
        return INQ_AUDIO_LOAD_NOMEM;

    decode_wav_samples(&info, samples);

    out->samples = samples;
    out->frame_count = out_frames;
    return INQ_AUDIO_LOAD_OK;
}

bool inq_audio_decode_wav(const uint8_t *buf, size_t len, struct inq_audio_pcm *out)
{
    return inq_audio_decode_wav_ex(buf, len, out) == INQ_AUDIO_LOAD_OK;
}

void inq_audio_pcm_free(struct inq_audio_pcm *pcm)
{
    if (pcm != NULL) {
        free(pcm->samples);
        *pcm = (struct inq_audio_pcm){0};
    }
}

#if defined(INQ_HAVE_VORBISFILE) && INQ_HAVE_VORBISFILE
#include <limits.h>
#include <stdio.h>
#include <vorbis/vorbisfile.h>

#define INQ_AUDIO_OGG_MAX_LINKS 4u
#define INQ_AUDIO_OGG_LINK_OVERHEAD_BYTES (512u * 1024u)

struct ogg_frame {
    int16_t samples[INQ_AUDIO_CHANNELS];
    uint32_t rate;
    int link;
    bool starts_loop;
};

struct inq_audio_ogg {
    OggVorbis_File vf;
    uint8_t *buf;
    size_t len;
    size_t link_count;
    size_t offset;
    uint8_t decoded[4096];
    size_t decoded_offset;
    size_t decoded_len;
    size_t frame_bytes;
    uint32_t rate;
    int link;
    uint32_t phase;
    struct ogg_frame current;
    struct ogg_frame next;
    struct aa_lowpass aa;
    int aa_link;
    bool aa_ready;
    bool has_current;
    bool has_next;
    bool eof;
    bool failed;
};

static uint64_t read_le64(const uint8_t *p)
{
    return (uint64_t)read_le32(p) | ((uint64_t)read_le32(p + 4u) << 32);
}

static bool ogg_page_crc_valid(const uint32_t crc_table[256], const uint8_t *page,
                               size_t page_len)
{
    uint32_t crc = 0u;
    for (size_t i = 0u; i < page_len; ++i) {
        uint32_t byte = (i >= 22u && i < 26u) ? 0u : page[i];
        crc = (crc << 8) ^ crc_table[((crc >> 24) ^ byte) & 0xffu];
    }
    return crc == read_le32(page + 22u);
}

static bool ogg_scan_pages(const uint8_t *buf, size_t len, size_t *out_links,
                           uint64_t *out_max_granule, bool *out_have_granule,
                           bool *out_short_safe)
{
    uint32_t crc_table[256];
    for (uint32_t i = 0u; i < 256u; ++i) {
        uint32_t r = i << 24;
        for (int b = 0; b < 8; ++b)
            r = (r & UINT32_C(0x80000000)) ? ((r << 1) ^ UINT32_C(0x04C11DB7)) : (r << 1);
        crc_table[i] = r;
    }

    size_t links = 0u;
    bool in_stream = false;
    uint32_t cur_serial = 0u;
    size_t stream_pages = 0u;
    bool clean_short = true;
    bool have_stream_granule = false;
    uint64_t prev_granule = 0u;
    *out_links = 0u;
    *out_max_granule = 0u;
    *out_have_granule = false;
    *out_short_safe = false;
    size_t pos = 0u;
    while (pos < len) {
        const uint8_t *page = buf + pos;
        if (len - pos < 27u || memcmp(page, "OggS", 4u) != 0 || page[4] != 0u)
            return false;

        size_t segs = page[26];
        size_t header_bytes = 27u + segs;
        if (header_bytes > len - pos)
            return false;
        size_t payload = 0u;
        for (size_t i = 0u; i < segs; ++i)
            payload += page[27u + i];
        if (payload > len - pos - header_bytes)
            return false;
        if (!ogg_page_crc_valid(crc_table, page, header_bytes + payload))
            return false;

        uint8_t flags = page[5];
        uint32_t serial = read_le32(page + 14u);
        if (!in_stream) {
            if ((flags & 0x02u) == 0u || (flags & 0x01u) != 0u ||
                ++links > INQ_AUDIO_OGG_MAX_LINKS)
                return false;
            in_stream = true;
            cur_serial = serial;
            stream_pages = 1u;
            have_stream_granule = false;
            prev_granule = 0u;
        } else {
            if ((flags & 0x02u) != 0u || serial != cur_serial)
                return false;
            ++stream_pages;
        }
        uint64_t granule = read_le64(page + 6u);
        if (granule == UINT64_MAX) {
            if (stream_pages >= 2u)
                clean_short = false;
        } else {
            if (have_stream_granule && granule < prev_granule)
                clean_short = false;
            prev_granule = granule;
            have_stream_granule = true;
            if (granule > *out_max_granule) {
                *out_max_granule = granule;
                *out_have_granule = true;
            }
        }
        if ((flags & 0x04u) != 0u)
            in_stream = false;
        pos += header_bytes + payload;
    }

    *out_links = links;
    *out_short_safe = links == 1u && !in_stream && clean_short && *out_have_granule &&
                      *out_max_granule > 0u && len <= 64u * 1024u;
    return links > 0u;
}

static size_t size_add_saturating(size_t a, size_t b)
{
    return b > SIZE_MAX - a ? SIZE_MAX : a + b;
}

static size_t ogg_est_mem_bytes(size_t raw_len, size_t links)
{
    if (links > SIZE_MAX / INQ_AUDIO_OGG_LINK_OVERHEAD_BYTES)
        return SIZE_MAX;
    size_t overhead = links * INQ_AUDIO_OGG_LINK_OVERHEAD_BYTES;
    return size_add_saturating(raw_len, size_add_saturating(sizeof(struct inq_audio_ogg),
                                                          overhead));
}

static size_t ogg_mem_read(void *dst, size_t size, size_t count, void *source)
{
    struct inq_audio_ogg *ogg = source;
    if (size == 0u)
        return 0u;
    size_t available = (ogg->len - ogg->offset) / size;
    if (count > available)
        count = available;
    if (count != 0u) {
        size_t bytes = count * size;
        memcpy(dst, ogg->buf + ogg->offset, bytes);
        ogg->offset += bytes;
    }
    return count;
}

static int ogg_mem_seek(void *source, ogg_int64_t offset, int whence)
{
    struct inq_audio_ogg *ogg = source;
    size_t base;
    switch (whence) {
    case SEEK_SET:
        base = 0u;
        break;
    case SEEK_CUR:
        base = ogg->offset;
        break;
    case SEEK_END:
        base = ogg->len;
        break;
    default:
        return -1;
    }
    if (offset < 0) {
        uintmax_t magnitude = (uintmax_t)(-(offset + 1)) + 1u;
        if (magnitude > base)
            return -1;
        ogg->offset = base - (size_t)magnitude;
    } else {
        if ((uintmax_t)offset > ogg->len - base)
            return -1;
        ogg->offset = base + (size_t)offset;
    }
    return 0;
}

static long ogg_mem_tell(void *source)
{
    const struct inq_audio_ogg *ogg = source;
    return (uintmax_t)ogg->offset <= (uintmax_t)LONG_MAX ? (long)ogg->offset : -1L;
}

static bool ogg_valid_info(const vorbis_info *vi)
{
    return vi != NULL && (vi->channels == 1 || vi->channels == 2) &&
           vi->rate >= 4000L && vi->rate <= 192000L;
}

bool inq_audio_ogg_supported(void)
{
    return true;
}

enum inq_audio_load_err inq_audio_ogg_open_take_budget_ex(
    uint8_t **buf_inout, size_t len, bool enforce_budget, size_t max_stream_bytes, size_t ring_bytes,
    size_t short_prefill_frames, size_t *out_needed_bytes,
    struct inq_audio_ogg **out)
{
    uint8_t *buf = buf_inout ? *buf_inout : NULL;
    if (buf_inout)
        *buf_inout = NULL;
    if (out_needed_bytes)
        *out_needed_bytes = 0u;
    if (out == NULL) {
        free(buf);
        return INQ_AUDIO_LOAD_INVALID;
    }
    *out = NULL;
    if (buf == NULL || len == 0u || len > INQ_AUDIO_MAX_RAW_BYTES) {
        free(buf);
        return INQ_AUDIO_LOAD_INVALID;
    }

    size_t bos_links;
    uint64_t max_granule;
    bool have_granule;
    bool short_safe;
    if (!ogg_scan_pages(buf, len, &bos_links, &max_granule, &have_granule, &short_safe)) {
        free(buf);
        return INQ_AUDIO_LOAD_INVALID;
    }

    struct inq_audio_ogg *ogg = calloc(1u, sizeof(*ogg));
    if (ogg == NULL) {
        free(buf);
        return INQ_AUDIO_LOAD_NOMEM;
    }
    ogg->buf = buf;
    ogg->len = len;

    const ov_callbacks callbacks = {ogg_mem_read, ogg_mem_seek, NULL, ogg_mem_tell};
    if (ov_test_callbacks(ogg, &ogg->vf, NULL, 0L, callbacks) != 0) {
        free(ogg->buf);
        free(ogg);
        return INQ_AUDIO_LOAD_INVALID;
    }
    const vorbis_info *vi0 = ov_info(&ogg->vf, 0);
    if (!ogg_valid_info(vi0)) {
        inq_audio_ogg_close(ogg);
        return INQ_AUDIO_LOAD_INVALID;
    }

    size_t est_mem = ogg_est_mem_bytes(len, bos_links);
    size_t est_total = size_add_saturating(est_mem, ring_bytes);
    uint64_t est_out_frames = 0u;
    if (have_granule && max_granule <= UINT64_MAX / INQ_AUDIO_SAMPLE_RATE) {
        uint64_t scaled = max_granule * INQ_AUDIO_SAMPLE_RATE;
        uint64_t rate = (uint64_t)vi0->rate;
        est_out_frames = scaled / rate + (scaled % rate != 0u);
    }
    bool proven_short = short_safe && short_prefill_frames > 0u && est_out_frames > 0u &&
                        est_out_frames <= short_prefill_frames;
    size_t min_needed = est_total;
    bool needed_overflow = ring_bytes > SIZE_MAX - est_mem;
    if (proven_short && est_out_frames <= SIZE_MAX / (INQ_AUDIO_CHANNELS * sizeof(int16_t))) {
        min_needed = (size_t)est_out_frames * INQ_AUDIO_CHANNELS * sizeof(int16_t);
        needed_overflow = false;
    }
    if (enforce_budget && (needed_overflow || min_needed > max_stream_bytes)) {
        if (out_needed_bytes)
            *out_needed_bytes = min_needed;
        inq_audio_ogg_close(ogg);
        return INQ_AUDIO_LOAD_BUDGET;
    }

    if (ov_test_open(&ogg->vf) != 0) {
        inq_audio_ogg_close(ogg);
        return INQ_AUDIO_LOAD_INVALID;
    }

    long stream_count = ov_streams(&ogg->vf);
    if (stream_count <= 0L || stream_count > (long)INQ_AUDIO_OGG_MAX_LINKS) {
        inq_audio_ogg_close(ogg);
        return INQ_AUDIO_LOAD_INVALID;
    }
    for (long s = 0L; s < stream_count; ++s) {
        if (!ogg_valid_info(ov_info(&ogg->vf, (int)s))) {
            inq_audio_ogg_close(ogg);
            return INQ_AUDIO_LOAD_INVALID;
        }
    }
    ogg->link_count = (size_t)stream_count;
    *out = ogg;
    return INQ_AUDIO_LOAD_OK;
}

enum inq_audio_load_err inq_audio_ogg_open_copy_ex(const uint8_t *buf, size_t len,
                                                  struct inq_audio_ogg **out)
{
    if (!out)
        return INQ_AUDIO_LOAD_INVALID;
    *out = NULL;
    if (!buf || len == 0u || len > INQ_AUDIO_MAX_RAW_BYTES)
        return INQ_AUDIO_LOAD_INVALID;

    uint8_t *copy = malloc(len);
    if (!copy)
        return INQ_AUDIO_LOAD_NOMEM;
    memcpy(copy, buf, len);
    return inq_audio_ogg_open_take_ex(&copy, len, out);
}

static bool ogg_pull_frame(struct inq_audio_ogg *ogg, struct ogg_frame *frame, bool loop)
{
    bool rewound = false;
    unsigned int holes = 0u;
    if (ogg->failed)
        return false;

    while (ogg->decoded_offset == ogg->decoded_len) {
        if (ogg->eof) {
            if (!loop)
                return false;
            if (rewound) {
                ogg->failed = true;
                return false;
            }
            if (ov_pcm_seek(&ogg->vf, 0) != 0) {
                ogg->failed = true;
                return false;
            }
            rewound = true;
            ogg->eof = false;
        }

        int bitstream = 0;
        long bytes = ov_read(&ogg->vf, (char *)ogg->decoded, (int)sizeof(ogg->decoded),
                             0, 2, 1, &bitstream);
        if (bytes == 0) {
            ogg->eof = true;
            continue;
        }
        if (bytes == OV_HOLE) {
            if (++holes > 64u) {
                ogg->failed = true;
                return false;
            }
            continue;
        }
        const vorbis_info *vi = bytes > 0 ? ov_info(&ogg->vf, bitstream) : NULL;
        if (!ogg_valid_info(vi)) {
            ogg->failed = true;
            return false;
        }
        ogg->frame_bytes = (size_t)vi->channels * 2u;
        if ((size_t)bytes % ogg->frame_bytes != 0u) {
            ogg->failed = true;
            return false;
        }
        ogg->decoded_offset = 0u;
        ogg->decoded_len = (size_t)bytes;
        ogg->rate = (uint32_t)vi->rate;
        ogg->link = bitstream;
    }

    const uint8_t *p = ogg->decoded + ogg->decoded_offset;
    frame->samples[0] = read_pcm16(p);
    frame->samples[1] = ogg->frame_bytes == 4u ? read_pcm16(p + 2u) : frame->samples[0];
    frame->rate = ogg->rate;
    frame->link = ogg->link;
    frame->starts_loop = rewound || holes > 0u;
    if (!ogg->aa_ready || frame->starts_loop || ogg->aa_link != frame->link ||
        ogg->aa.rate != frame->rate) {
        aa_lowpass_init(&ogg->aa, frame->rate);
        ogg->aa_link = frame->link;
        ogg->aa_ready = true;
    }
    aa_lowpass_step(&ogg->aa, frame->samples);
    ogg->decoded_offset += ogg->frame_bytes;
    return true;
}

size_t inq_audio_ogg_read_frames(struct inq_audio_ogg *ogg, int16_t *dst_stereo,
                                 size_t max_frames, bool loop)
{
    if (ogg == NULL || dst_stereo == NULL ||
        max_frames > SIZE_MAX / (INQ_AUDIO_CHANNELS * sizeof(*dst_stereo)))
        return 0u;

    size_t written = 0u;
    while (written < max_frames) {
        if (!ogg->has_current) {
            if (!ogg_pull_frame(ogg, &ogg->current, loop))
                break;
            ogg->has_current = true;
        }

        /* Keep fractional position and lookahead across calls. */
        while (ogg->phase >= INQ_AUDIO_SAMPLE_RATE) {
            if (!ogg->has_next)
                ogg->has_next = ogg_pull_frame(ogg, &ogg->next, loop);
            if (!ogg->has_next) {
                ogg->has_current = false;
                ogg->phase = 0u;
                return written;
            }
            if (ogg->next.starts_loop || ogg->next.link != ogg->current.link)
                ogg->phase = 0u;
            else
                ogg->phase -= INQ_AUDIO_SAMPLE_RATE;
            ogg->current = ogg->next;
            ogg->has_next = false;
        }

        if (ogg->phase != 0u && !ogg->has_next)
            ogg->has_next = ogg_pull_frame(ogg, &ogg->next, loop);
        bool interpolate_next = ogg->phase != 0u && ogg->has_next &&
                                !ogg->next.starts_loop && ogg->next.link == ogg->current.link;

        for (size_t channel = 0u; channel < INQ_AUDIO_CHANNELS; ++channel) {
            int16_t first = ogg->current.samples[channel];
            dst_stereo[written * INQ_AUDIO_CHANNELS + channel] =
                interpolate_next ? interpolate(first, ogg->next.samples[channel], ogg->phase)
                                 : first;
        }
        ogg->phase += ogg->current.rate;
        ++written;
    }
    return written;
}

bool inq_audio_ogg_rewind(struct inq_audio_ogg *ogg)
{
    if (!ogg || ov_raw_seek(&ogg->vf, 0) != 0)
        return false;

    ogg->decoded_offset = 0u;
    ogg->decoded_len = 0u;
    ogg->frame_bytes = 0u;
    ogg->rate = 0u;
    ogg->link = 0;
    ogg->phase = 0u;
    ogg->has_current = false;
    ogg->has_next = false;
    ogg->eof = false;
    ogg->failed = false;
    ogg->current = (struct ogg_frame){0};
    ogg->next = (struct ogg_frame){0};
    ogg->aa = (struct aa_lowpass){0};
    ogg->aa_link = 0;
    ogg->aa_ready = false;
    return true;
}

bool inq_audio_ogg_failed(const struct inq_audio_ogg *ogg)
{
    return ogg != NULL && ogg->failed;
}

size_t inq_audio_ogg_mem_bytes(const struct inq_audio_ogg *ogg)
{
    if (!ogg)
        return 0u;
    size_t links = ogg->link_count > 0u ? ogg->link_count : 1u;
    return ogg_est_mem_bytes(ogg->len, links);
}

void inq_audio_ogg_close(struct inq_audio_ogg *ogg)
{
    if (ogg != NULL) {
        ov_clear(&ogg->vf);
        free(ogg->buf);
        free(ogg);
    }
}

#else

bool inq_audio_ogg_rewind(struct inq_audio_ogg *ogg)
{
    (void)ogg;
    return false;
}

bool inq_audio_ogg_failed(const struct inq_audio_ogg *ogg)
{
    return ogg != NULL;
}

size_t inq_audio_ogg_mem_bytes(const struct inq_audio_ogg *ogg)
{
    (void)ogg;
    return 0u;
}

bool inq_audio_ogg_supported(void)
{
    return false;
}

enum inq_audio_load_err inq_audio_ogg_open_take_budget_ex(
    uint8_t **buf_inout, size_t len, bool enforce_budget, size_t max_stream_bytes, size_t ring_bytes,
    size_t short_prefill_frames, size_t *out_needed_bytes,
    struct inq_audio_ogg **out)
{
    if (buf_inout) {
        free(*buf_inout);
        *buf_inout = NULL;
    }
    if (out)
        *out = NULL;
    if (out_needed_bytes)
        *out_needed_bytes = 0u;
    (void)len;
    (void)enforce_budget;
    (void)max_stream_bytes;
    (void)ring_bytes;
    (void)short_prefill_frames;
    return INQ_AUDIO_LOAD_INVALID;
}

enum inq_audio_load_err inq_audio_ogg_open_copy_ex(const uint8_t *buf, size_t len,
                                                  struct inq_audio_ogg **out)
{
    (void)buf;
    (void)len;
    if (out)
        *out = NULL;
    return INQ_AUDIO_LOAD_INVALID;
}

size_t inq_audio_ogg_read_frames(struct inq_audio_ogg *ogg, int16_t *dst_stereo,
                                 size_t max_frames, bool loop)
{
    (void)ogg;
    (void)dst_stereo;
    (void)max_frames;
    (void)loop;
    return 0u;
}

void inq_audio_ogg_close(struct inq_audio_ogg *ogg)
{
    (void)ogg;
}

#endif

enum inq_audio_load_err inq_audio_ogg_open_take_ex(uint8_t **buf_inout, size_t len,
                                                  struct inq_audio_ogg **out)
{
    return inq_audio_ogg_open_take_budget_ex(buf_inout, len, false, 0u, 0u, 0u, NULL, out);
}

struct inq_audio_ogg *inq_audio_ogg_open_copy(const uint8_t *buf, size_t len)
{
    struct inq_audio_ogg *ogg;
    inq_audio_ogg_open_copy_ex(buf, len, &ogg);
    return ogg;
}
