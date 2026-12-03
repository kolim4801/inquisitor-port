/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef INQ_AUDIO_INTERNAL_H
#define INQ_AUDIO_INTERNAL_H

#include "audio.h"

enum inq_audio_load_err {
    INQ_AUDIO_LOAD_OK = 0,
    INQ_AUDIO_LOAD_INVALID,
    INQ_AUDIO_LOAD_NOMEM,
    INQ_AUDIO_LOAD_BUDGET
};

enum inq_audio_load_err inq_audio_decode_wav_ex(const uint8_t *buf, size_t len,
                                               struct inq_audio_pcm *out);
enum inq_audio_load_err inq_audio_wav_decoded_bytes(const uint8_t *buf, size_t len,
                                                   size_t *out_bytes);
enum inq_audio_load_err inq_audio_decode_wav_into(const uint8_t *buf, size_t len,
                                                 int16_t *dst_samples, size_t dst_bytes,
                                                 size_t *out_frames);
enum inq_audio_load_err inq_audio_ogg_open_copy_ex(const uint8_t *buf, size_t len,
                                                  struct inq_audio_ogg **out);
enum inq_audio_load_err inq_audio_ogg_open_take_ex(uint8_t **buf_inout, size_t len,
                                                  struct inq_audio_ogg **out);
enum inq_audio_load_err inq_audio_ogg_open_take_budget_ex(
    uint8_t **buf_inout, size_t len, bool enforce_budget, size_t max_stream_bytes, size_t ring_bytes,
    size_t short_prefill_frames, size_t *out_needed_bytes,
    struct inq_audio_ogg **out);
bool inq_audio_ogg_failed(const struct inq_audio_ogg *ogg);
bool inq_audio_ogg_rewind(struct inq_audio_ogg *ogg);
size_t inq_audio_ogg_mem_bytes(const struct inq_audio_ogg *ogg);

#endif
