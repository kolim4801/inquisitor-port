/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef INQ_AUDIO_H
#define INQ_AUDIO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define INQ_AUDIO_SAMPLE_RATE 44100u
#define INQ_AUDIO_CHANNELS 2u
#define INQ_AUDIO_MAX_VOICES 16u
#define INQ_AUDIO_SFX_CACHE_BYTES (8u * 1024u * 1024u)
#define INQ_AUDIO_MAX_RAW_BYTES (16u * 1024u * 1024u)
#define INQ_AUDIO_MAX_DECODED_PCM_BYTES (16u * 1024u * 1024u)
#define INQ_AUDIO_MAX_ZONES 256u
#define INQ_AUDIO_MAX_ZONE_SOUNDS 32u

const char *inq_audio_name(void);
unsigned int inq_audio_api_version(void);

struct inq_audio_pcm {
    int16_t *samples;
    size_t frame_count;
};

bool inq_audio_decode_wav(const uint8_t *buf, size_t len, struct inq_audio_pcm *out);
void inq_audio_pcm_free(struct inq_audio_pcm *pcm);

struct inq_audio_ogg;

bool inq_audio_ogg_supported(void);
struct inq_audio_ogg *inq_audio_ogg_open_copy(const uint8_t *buf, size_t len);
size_t inq_audio_ogg_read_frames(struct inq_audio_ogg *ogg, int16_t *dst_stereo,
                                 size_t max_frames, bool loop);
void inq_audio_ogg_close(struct inq_audio_ogg *ogg);

enum inq_ambient_loop {
    INQ_AMB_LOOP_NONE = 0,
    INQ_AMB_LOOP_SIMPLE,
    INQ_AMB_LOOP_OGG
};

struct inq_ambient_sound {
    char name[64];
    enum inq_ambient_loop loop;
    uint8_t from_hour;
    uint8_t to_hour;
    uint8_t volume;
    uint32_t repeat_ms;
    uint32_t reprange_ms;
};

struct inq_ambient_zone {
    char name[64];
    char music_normal[64];
    bool exclusive;
    struct inq_ambient_sound *sounds;
    size_t sound_count;
};

struct inq_ambient_db {
    struct inq_ambient_zone *zones;
    size_t zone_count;
};

bool inq_ambient_db_parse(const uint8_t *buf, size_t len, struct inq_ambient_db *out);
void inq_ambient_db_free(struct inq_ambient_db *db);
const struct inq_ambient_zone *inq_ambient_db_find(const struct inq_ambient_db *db,
                                                   const char *name);

struct inq_audio;

struct inq_audio *inq_audio_create(const char *gamedata_dir, uint32_t master_vol,
                                    uint32_t music_vol, uint32_t sfx_vol, bool headless);
void inq_audio_destroy(struct inq_audio *audio);

enum inq_audio_category {
    INQ_AUDIO_CAT_AMBIENT = 0,
    INQ_AUDIO_CAT_AMBIENT_OGG,
    INQ_AUDIO_CAT_PLAYER,
    INQ_AUDIO_CAT_NPC,
    INQ_AUDIO_CAT_OTHER,
    INQ_AUDIO_CAT_UI,
    INQ_AUDIO_CAT_COUNT
};

struct inq_audio_mix {
    uint32_t master_vol;
    uint32_t music_vol;
    uint32_t sfx_vol;
    uint32_t ambient_vol;
    uint32_t ambient_ogg_vol;
    uint32_t player_vol;
    uint32_t npc_vol;
    uint32_t other_vol;
    uint32_t ui_vol;
};

void inq_audio_set_mix(struct inq_audio *audio, const struct inq_audio_mix *mix);
bool inq_audio_play_sfx_path_cat(struct inq_audio *audio, const char *vpath,
                                 uint8_t volume_pct, enum inq_audio_category cat);
bool inq_audio_play_named_sfx_cat(struct inq_audio *audio, const char *short_name,
                                  uint8_t volume_pct, enum inq_audio_category cat);
bool inq_audio_play_sfx_path_cat_pan(struct inq_audio *audio, const char *vpath,
                                    uint8_t volume_pct, enum inq_audio_category cat,
                                    int8_t pan);
bool inq_audio_play_named_sfx_cat_pan(struct inq_audio *audio, const char *short_name,
                                     uint8_t volume_pct, enum inq_audio_category cat,
                                     int8_t pan);
void inq_audio_set_volumes(struct inq_audio *audio, uint32_t master_vol,
                           uint32_t music_vol, uint32_t sfx_vol);
void inq_audio_set_paused(struct inq_audio *audio, bool paused);
void inq_audio_reset_session(struct inq_audio *audio);
void inq_audio_set_hour(struct inq_audio *audio, uint8_t hour);
uint8_t inq_audio_hour(const struct inq_audio *audio);
bool inq_audio_has_zone(const struct inq_audio *audio, const char *zone_name);
bool inq_audio_sync_zones(struct inq_audio *audio, const char *const *candidates,
                          size_t candidate_count, bool in_combat);
bool inq_audio_sync_zones_at_hour(struct inq_audio *audio, uint8_t hour,
                                  const char *const *candidates, size_t candidate_count,
                                  bool in_combat);
bool inq_audio_play_music(struct inq_audio *audio, const char *track_name);
void inq_audio_stop_music(struct inq_audio *audio);
bool inq_audio_play_sfx_path(struct inq_audio *audio, const char *vpath, uint8_t volume_pct);
bool inq_audio_play_sfx_spatial(struct inq_audio *audio, const char *path, float pan,
                                float gain_scale);
bool inq_audio_play_named_sfx(struct inq_audio *audio, const char *short_name,
                              uint8_t volume_pct);
bool inq_audio_play_pcm_copy(struct inq_audio *audio, const struct inq_audio_pcm *pcm,
                             uint8_t volume_pct);
void inq_audio_update(struct inq_audio *audio, uint32_t elapsed_ms);
void inq_audio_mix_frames(struct inq_audio *audio, int16_t *dst_stereo, size_t frame_count);
const char *inq_audio_current_music(const struct inq_audio *audio);
const char *inq_audio_current_ambient(const struct inq_audio *audio);
const char *inq_audio_current_overlay(const struct inq_audio *audio);
uint32_t inq_audio_active_voice_count(const struct inq_audio *audio);
bool inq_audio_device_open(const struct inq_audio *audio);

void inq_audio_set_cutscene_active(struct inq_audio *audio, bool active);
size_t inq_audio_push_cutscene_pcm(struct inq_audio *audio, const int16_t *stereo_samples,
                                  size_t frame_count);
size_t inq_audio_cutscene_free_frames(struct inq_audio *audio);
size_t inq_audio_cutscene_queued_frames(struct inq_audio *audio);

#endif
