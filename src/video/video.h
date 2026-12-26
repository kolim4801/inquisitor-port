/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef INQ_VIDEO_H
#define INQ_VIDEO_H

#include "core/core.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define INQ_VIDEO_MAX_W 2048u
#define INQ_VIDEO_MAX_H 2048u

struct inq_video_frame {
    const uint8_t *rgba;
    uint32_t w;
    uint32_t h;
    uint32_t stride_bytes;
};

struct inq_video_player;
struct inq_vfs;

const char *inq_video_name(void);
unsigned int inq_video_api_version(void);
/* Reports full Inquisitor cutscene corpus support: ASF, WMV2/WMV3 and WMAv2/WMAPro decoded to 44.1 kHz stereo PCM. */
bool inq_video_decoder_supported(void);
struct inq_video_player *inq_video_open_memory(const uint8_t *buf, size_t len);
struct inq_video_player *inq_video_open_vfs(const struct inq_vfs *vfs, const char *movie_name,
                                           enum inq_lang lang);
struct inq_video_player *inq_video_open_gamedata_lang(const char *gamedata_dir, const char *movie_name,
                                                      enum inq_lang lang);
struct inq_video_player *inq_video_open_gamedata(const char *gamedata_dir, const char *movie_name);
void inq_video_destroy(struct inq_video_player *p);
bool inq_video_has_frame(const struct inq_video_player *p);
bool inq_video_current_frame(const struct inq_video_player *p, struct inq_video_frame *out);
uint64_t inq_video_frame_seq(const struct inq_video_player *p);
bool inq_video_finished(const struct inq_video_player *p);
bool inq_video_is_paused(const struct inq_video_player *p);
void inq_video_set_paused(struct inq_video_player *p, bool paused);
bool inq_video_advance(struct inq_video_player *p, uint64_t dt_ns);
bool inq_video_advance_av(struct inq_video_player *p, uint64_t dt_ns, uint64_t queued_audio_frames);
uint64_t inq_video_next_deadline_ns(const struct inq_video_player *p, uint64_t now_ns);
size_t inq_video_pop_audio(struct inq_video_player *p, int16_t *dst_stereo, size_t max_frames);
size_t inq_video_pending_audio(const struct inq_video_player *p);

#endif
