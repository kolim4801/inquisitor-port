/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "audio/audio.h"
#include "audio/audio_internal.h"
#include "core/core.h"
#include "vfs/vfs.h"

#include <SDL.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MIX_FRAMES 512u
#define RING_FRAMES 65536u
#define PREFILL_FRAMES 4096u
#define INQ_AUDIO_MAX_ZONE_LOOPS 8u
#define INQ_AUDIO_MAX_MUSIC_BYTES (18u * 1024u * 1024u)
#define INQ_AUDIO_MAX_MUSIC_TRACK_BYTES (9u * 1024u * 1024u)
#define INQ_AUDIO_MAX_ZONE_LOOP_BYTES (14u * 1024u * 1024u)
#define LOOP_KEY_MAX 384u
#define ASYNC_SFX_MAX 32u
#define FAILED_SFX_MAX 128u
#define RESOLVED_SFX_MAX 128u
#define FRAME_BYTES (INQ_AUDIO_CHANNELS * sizeof(int16_t))

_Static_assert(2u * INQ_AUDIO_MAX_MUSIC_TRACK_BYTES <= INQ_AUDIO_MAX_MUSIC_BYTES,
               "Music budget must fit the current and replacement tracks");

struct sfx_block {
    size_t offset;
    size_t size;
    bool used;
    struct sfx_block *next;
};

struct audio_clip {
    struct inq_audio_pcm pcm;
    uint32_t refcount;
    bool cached;
    bool pooled;
    char vpath[256];
    size_t bytes;
    uint64_t use_seq;
    struct audio_clip *next;
};

struct audio_voice {
    struct audio_clip *clip;
    size_t offset;
    uint64_t seq;
    uint8_t volume;
    int8_t pan;
    enum inq_audio_category cat;
    bool active;
    bool finished;
};

struct audio_loop {
    struct inq_audio_pcm pcm;
    size_t offset;
    struct inq_audio_ogg *ogg;
    int16_t *ring;
    size_t ring_read;
    size_t ring_fill;
    bool decoding;
    bool failed;
    bool from_ogg;
    bool from_overlay;
    char name[256];
    char dir[64];
    enum inq_ambient_loop loop_kind;
    uint8_t volume;
};

struct audio_zone_state {
    const struct inq_ambient_zone *zone;
    uint64_t zone_gen;
    uint64_t countdown[INQ_AUDIO_MAX_ZONE_SOUNDS];
    bool oneshot_pending[INQ_AUDIO_MAX_ZONE_SOUNDS];
    bool oneshot_inflight[INQ_AUDIO_MAX_ZONE_SOUNDS];
    uint32_t oneshot_retry_ms[INQ_AUDIO_MAX_ZONE_SOUNDS];
    bool sound_failed[INQ_AUDIO_MAX_ZONE_SOUNDS];
};

struct async_sfx_req {
    char key[256];
    bool named;
    bool env_first;
    uint8_t volume_pct;
    int8_t pan;
    enum inq_audio_category cat;
    uint64_t session_gen;
    uint8_t oneshot_slot;
    uint8_t oneshot_idx;
    uint64_t oneshot_zone_gen;
};

struct async_sfx_done {
    char vpath[256];
    int16_t *samples;
    size_t frame_count;
    size_t alloc_bytes;
    uint8_t volume_pct;
    int8_t pan;
    enum inq_audio_category cat;
    uint64_t session_gen;
    uint8_t oneshot_slot;
    uint8_t oneshot_idx;
    uint64_t oneshot_zone_gen;
    bool loaded;
    bool permanent;
    bool named;
    bool env_first;
    bool cache_resolution;
    char req_key[256];
};

struct async_loop_req {
    char name[256];
    char directory[64];
    enum inq_ambient_loop loop_kind;
    uint8_t volume;
    bool try_ogg;
    bool try_wav;
    bool skip_ogg_failed;
    bool skip_wav_failed;
    bool clear_on_fail;
    size_t max_bytes;
    uint64_t session_gen;
    uint64_t want_gen;
    bool is_upgrade;
    bool released_wav_for_upgrade;
    bool from_overlay;
    int target_slot;
    int replace_ov;
    size_t slot_idx;
    uint64_t gen_at_req;
};

struct async_loop_done {
    struct async_loop_req req;
    struct audio_loop loop;
    bool loaded;
    bool transient;
    bool budget_blocked;
    size_t needed_bytes;
    bool ogg_perm_fail;
    bool wav_perm_fail;
};

struct resolved_sfx_entry {
    bool env_first;
    char name[256];
    char vpath[256];
};

struct inq_audio {
    struct inq_vfs *vfs;
    struct inq_vfs *worker_vfs;
    struct inq_ambient_db ambient_db;
    struct inq_rng rng;
    SDL_AudioDeviceID dev;
    SDL_mutex *refill_mutex;
    SDL_sem *refill_sem;
    SDL_Thread *refill_thread;
    bool refill_stop;
    struct async_sfx_req sfx_reqs[ASYNC_SFX_MAX];
    size_t sfx_req_count;
    struct async_sfx_req val_reqs[ASYNC_SFX_MAX];
    size_t val_req_count;
    struct async_sfx_done sfx_done[ASYNC_SFX_MAX];
    size_t sfx_done_count;
    size_t sfx_done_bytes;
    bool sfx_wait_drain;
    uint64_t sfx_session_gen;
    uint64_t music_want_gen;
    bool music_req_pending;
    bool music_worker_busy;
    struct async_loop_req music_req;
    bool music_done_ready;
    struct async_loop_done music_done;
    uint64_t zone_want_gen;
    bool zone_req_pending;
    bool zone_worker_busy;
    struct async_loop_req zone_req;
    bool zone_done_ready;
    struct async_loop_done zone_done;
    char failed_sfx_keys[FAILED_SFX_MAX][264];
    size_t failed_sfx_count;
    size_t failed_sfx_next;
    char validated_sfx_keys[FAILED_SFX_MAX][264];
    size_t validated_sfx_count;
    size_t validated_sfx_next;
    struct resolved_sfx_entry resolved_sfx[RESOLVED_SFX_MAX];
    size_t resolved_sfx_count;
    size_t resolved_sfx_next;
    bool sdl_audio_init;
    bool paused;
    uint8_t hour;
    uint32_t master_vol;
    uint32_t music_vol;
    uint32_t sfx_vol;
    uint32_t cat_vol[INQ_AUDIO_CAT_COUNT];
    struct audio_voice voices[INQ_AUDIO_MAX_VOICES];
    struct audio_loop music;
    struct audio_loop retiring_music;
    uint64_t music_fade_frame;
    bool music_fade_in;
    bool music_fade_out;
    uint32_t combat_exit_ms;
    char combat_exit_track[256];
    bool retiring_music_done;
    int32_t declick_l;
    int32_t declick_r;
    _Atomic bool refill_needed;
    _Atomic bool refill_sem_posted;
    struct audio_loop zone_loops[INQ_AUDIO_MAX_ZONE_LOOPS];
    struct audio_clip *cache;
    uint8_t *sfx_pool;
    struct sfx_block *sfx_blocks;
    size_t cache_bytes;
    uint64_t use_seq;
    uint64_t voice_seq;
    uint64_t next_zone_gen;
    struct audio_zone_state primary_zone;
    struct audio_zone_state overlay_zone;
    bool zone_loops_dirty;
    bool zone_loops_ok;
    uint64_t loop_gen;
    size_t retiring_music_bytes;
    size_t retiring_zone_bytes;
    bool zone_budget_blocked;
    uint64_t zone_budget_gen;
    uint64_t zone_attempt_gen[2u * INQ_AUDIO_MAX_ZONE_SOUNDS];
    char music_retry_name[256];
    uint32_t music_retry_ms;
    uint32_t zone_retry_ms;
    char music_want_name[256];
    uint8_t music_want_volume;
    bool music_want_clear_on_fail;
    char music_failed_name[256];
    char failed_loop_keys[128][LOOP_KEY_MAX];
    size_t failed_loop_count;
    size_t failed_loop_next;
    bool in_combat;
    unsigned int combat_track;
    int16_t *cutscene_ring;
    size_t cutscene_cap;
    size_t cutscene_read;
    size_t cutscene_fill;
    bool cutscene_active;
};

const char *inq_audio_name(void)
{
    return "audio";
}

unsigned int inq_audio_api_version(void)
{
    return 1u;
}

static uint32_t clamp_volume(uint32_t volume)
{
    return volume > 100u ? 100u : volume;
}

static unsigned char ascii_lower(unsigned char c)
{
    return c >= 'A' && c <= 'Z' ? (unsigned char)(c + ('a' - 'A')) : c;
}

static bool same_name(const char *a, const char *b)
{
    while (ascii_lower((unsigned char)*a) == ascii_lower((unsigned char)*b)) {
        if (*a == '\0')
            return true;
        ++a;
        ++b;
    }
    return false;
}

static void lock_audio(const struct inq_audio *audio)
{
    if (audio->dev != 0u)
        SDL_LockAudioDevice(audio->dev);
}

static void unlock_audio(const struct inq_audio *audio)
{
    if (audio->dev != 0u)
        SDL_UnlockAudioDevice(audio->dev);
}

static uint32_t active_voice_count(const struct inq_audio *audio)
{
    uint32_t count = 0u;
    for (size_t i = 0u; i < INQ_AUDIO_MAX_VOICES; ++i)
        count += audio->voices[i].active;
    return count;
}

static bool loop_loaded(const struct audio_loop *loop)
{
    return loop->ogg != NULL || loop->pcm.samples != NULL;
}

static size_t loop_retained_bytes(const struct audio_loop *loop)
{
    size_t bytes = loop->pcm.frame_count * FRAME_BYTES;
    if (loop->ogg)
        bytes += inq_audio_ogg_mem_bytes(loop->ogg);
    if (loop->ring)
        bytes += RING_FRAMES * FRAME_BYTES;
    return bytes;
}

static size_t zone_loop_budget_available_ex(const struct inq_audio *audio, uint64_t *out_gen,
                                            size_t *out_retiring)
{
    lock_audio(audio);
    if (out_gen)
        *out_gen = audio->loop_gen;
    if (out_retiring)
        *out_retiring = audio->retiring_zone_bytes;
    size_t used = audio->retiring_zone_bytes;
    for (size_t i = 0u; i < INQ_AUDIO_MAX_ZONE_LOOPS; ++i)
        used += loop_retained_bytes(&audio->zone_loops[i]);
    unlock_audio(audio);
    return used < INQ_AUDIO_MAX_ZONE_LOOP_BYTES ? INQ_AUDIO_MAX_ZONE_LOOP_BYTES - used : 0u;
}

static size_t zone_loop_budget_available(const struct inq_audio *audio)
{
    return zone_loop_budget_available_ex(audio, NULL, NULL);
}

static size_t music_loop_budget_available(const struct inq_audio *audio)
{
    lock_audio(audio);
    size_t used = audio->retiring_music_bytes + loop_retained_bytes(&audio->music) +
                  loop_retained_bytes(&audio->retiring_music);
    unlock_audio(audio);
    size_t room = used < INQ_AUDIO_MAX_MUSIC_BYTES ? INQ_AUDIO_MAX_MUSIC_BYTES - used : 0u;
    return room < INQ_AUDIO_MAX_MUSIC_TRACK_BYTES ? room : INQ_AUDIO_MAX_MUSIC_TRACK_BYTES;
}

static size_t slot_retained_bytes_locked(const struct inq_audio *audio,
                                         const struct audio_loop *slot)
{
    if (!slot)
        return 0u;
    lock_audio(audio);
    size_t bytes = loop_retained_bytes(slot);
    unlock_audio(audio);
    return bytes;
}

static bool loop_active(const struct audio_loop *loop)
{
    return (loop->ogg != NULL && (!loop->failed || loop->ring_fill > 0u)) ||
           loop->pcm.samples != NULL;
}

static void sync_device_pause(struct inq_audio *audio)
{
    if (audio->dev == 0u)
        return;

    lock_audio(audio);
    bool active = audio->cutscene_active || loop_active(&audio->music) ||
                  active_voice_count(audio) != 0u;
    for (size_t i = 0u; i < INQ_AUDIO_MAX_ZONE_LOOPS && !active; ++i)
        active = loop_active(&audio->zone_loops[i]);
    bool playing = !audio->paused && active;
    unlock_audio(audio);
    SDL_PauseAudioDevice(audio->dev, playing ? 0 : 1);
}

static void sfx_pool_free(struct inq_audio *audio, int16_t *samples)
{
    size_t offset = (size_t)((uint8_t *)(void *)samples - audio->sfx_pool);
    struct sfx_block *prev = NULL;
    for (struct sfx_block *b = audio->sfx_blocks; b; prev = b, b = b->next) {
        if (!b->used || b->offset != offset)
            continue;
        b->used = false;
        if (b->next && !b->next->used) {
            struct sfx_block *tail = b->next;
            b->size += tail->size;
            b->next = tail->next;
            free(tail);
        }
        if (prev && !prev->used) {
            prev->size += b->size;
            prev->next = b->next;
            free(b);
        }
        return;
    }
}

static void drop_clip_ref(struct inq_audio *audio, struct audio_clip *clip)
{
    if (clip && --clip->refcount == 0u && !clip->cached) {
        if (clip->pooled) {
            sfx_pool_free(audio, clip->pcm.samples);
            clip->pcm = (struct inq_audio_pcm){0};
        } else {
            inq_audio_pcm_free(&clip->pcm);
        }
        free(clip);
    }
}

static void reclaim_finished_voices(struct inq_audio *audio)
{
    struct audio_clip *retired[INQ_AUDIO_MAX_VOICES];
    size_t count = 0u;
    lock_audio(audio);
    for (size_t i = 0u; i < INQ_AUDIO_MAX_VOICES; ++i) {
        struct audio_voice *v = &audio->voices[i];
        if (v->finished) {
            retired[count++] = v->clip;
            v->clip = NULL;
            v->finished = false;
        }
    }
    unlock_audio(audio);

    for (size_t i = 0u; i < count; ++i)
        drop_clip_ref(audio, retired[i]);
}

static void evict_clip(struct inq_audio *audio, struct audio_clip **entry)
{
    struct audio_clip *clip = *entry;
    *entry = clip->next;
    audio->cache_bytes -= clip->bytes;
    clip->cached = false;
    drop_clip_ref(audio, clip);
}

static int16_t *sfx_pool_alloc(struct inq_audio *audio, size_t bytes)
{
    if (bytes == 0u || bytes > INQ_AUDIO_MAX_DECODED_PCM_BYTES)
        return NULL;
    size_t aligned = (bytes + 15u) & ~(size_t)15u;

    if (!audio->sfx_pool) {
        uint8_t *pool = malloc(INQ_AUDIO_MAX_DECODED_PCM_BYTES);
        struct sfx_block *root = malloc(sizeof(*root));
        if (!pool || !root) {
            free(pool);
            free(root);
            return NULL;
        }
        *root = (struct sfx_block){0u, INQ_AUDIO_MAX_DECODED_PCM_BYTES, false, NULL};
        audio->sfx_pool = pool;
        audio->sfx_blocks = root;
    }

    struct sfx_block *spare = malloc(sizeof(*spare));
    if (!spare)
        return NULL;

    reclaim_finished_voices(audio);
    for (;;) {
        for (struct sfx_block *b = audio->sfx_blocks; b; b = b->next) {
            if (b->used || b->size < aligned)
                continue;
            b->used = true;
            if (b->size > aligned) {
                *spare = (struct sfx_block){b->offset + aligned, b->size - aligned, false, b->next};
                b->size = aligned;
                b->next = spare;
                spare = NULL;
            }
            free(spare);
            return (int16_t *)(void *)(audio->sfx_pool + b->offset);
        }

        struct audio_clip **oldest = NULL;
        for (struct audio_clip **entry = &audio->cache; *entry; entry = &(*entry)->next) {
            const struct audio_clip *clip = *entry;
            if (clip->refcount == 1u && (!oldest || clip->use_seq < (*oldest)->use_seq))
                oldest = entry;
        }
        if (oldest) {
            evict_clip(audio, oldest);
            continue;
        }

        lock_audio(audio);
        struct audio_voice *selected = NULL;
        for (size_t i = 0u; i < INQ_AUDIO_MAX_VOICES; ++i) {
            struct audio_voice *v = &audio->voices[i];
            if (v->clip && (!selected || (!v->active && selected->active) ||
                            (v->active == selected->active && v->seq < selected->seq)))
                selected = v;
        }
        if (!selected) {
            unlock_audio(audio);
            free(spare);
            return NULL;
        }

        struct audio_clip *displaced = selected->clip;
        *selected = (struct audio_voice){0};
        unlock_audio(audio);
        drop_clip_ref(audio, displaced);
    }
}

static void cache_clip(struct inq_audio *audio, struct audio_clip *clip)
{
    if (clip->bytes > INQ_AUDIO_SFX_CACHE_BYTES)
        return;

    while (audio->cache_bytes > INQ_AUDIO_SFX_CACHE_BYTES - clip->bytes) {
        struct audio_clip **oldest = &audio->cache;
        for (struct audio_clip **entry = &audio->cache; *entry; entry = &(*entry)->next) {
            if ((*entry)->use_seq < (*oldest)->use_seq)
                oldest = entry;
        }
        evict_clip(audio, oldest);
    }

    ++clip->refcount;
    clip->cached = true;
    clip->use_seq = ++audio->use_seq;
    clip->next = audio->cache;
    audio->cache = clip;
    audio->cache_bytes += clip->bytes;
}

enum asset_read_status {
    ASSET_OK = 0,
    ASSET_PERMANENT_FAIL,
    ASSET_TRANSIENT_FAIL
};

static enum asset_read_status stat_audio_asset(const struct inq_vfs *vfs, const char *path)
{
    struct inq_vfs_stat stat;
    if (!vfs)
        return ASSET_PERMANENT_FAIL;
    enum inq_vfs_error err = inq_vfs_stat(vfs, path, &stat);
    if (err != INQ_VFS_OK) {
        return (err == INQ_VFS_ERR_IO || err == INQ_VFS_ERR_NOMEM)
               ? ASSET_TRANSIENT_FAIL : ASSET_PERMANENT_FAIL;
    }
    if (stat.uncompressed_size > INQ_AUDIO_MAX_RAW_BYTES)
        return ASSET_PERMANENT_FAIL;
    return ASSET_OK;
}

static enum asset_read_status read_asset_status_vfs(const struct inq_vfs *vfs,
                                                    const char *path,
                                                    uint8_t **buf, size_t *len)
{
    enum asset_read_status status = stat_audio_asset(vfs, path);
    if (status != ASSET_OK)
        return status;
    enum inq_vfs_error err = inq_vfs_read_alloc(vfs, path, buf, len);
    if (err != INQ_VFS_OK) {
        return (err == INQ_VFS_ERR_IO || err == INQ_VFS_ERR_NOMEM)
               ? ASSET_TRANSIENT_FAIL : ASSET_PERMANENT_FAIL;
    }
    return ASSET_OK;
}

static bool read_asset(const struct inq_audio *audio, const char *path,
                       uint8_t **buf, size_t *len)
{
    return read_asset_status_vfs(audio->vfs, path, buf, len) == ASSET_OK;
}

static bool load_wav(struct inq_audio *audio, const char *path,
                     struct inq_audio_pcm *pcm, bool *out_pooled, bool *out_permanent)
{
    *out_pooled = false;
    *out_permanent = true;

    uint8_t *buf;
    size_t len;
    enum asset_read_status status = read_asset_status_vfs(audio->vfs, path, &buf, &len);
    if (status != ASSET_OK) {
        *out_permanent = status == ASSET_PERMANENT_FAIL;
        return false;
    }

    size_t pcm_bytes;
    if (inq_audio_wav_decoded_bytes(buf, len, &pcm_bytes) != INQ_AUDIO_LOAD_OK ||
        pcm_bytes > INQ_AUDIO_MAX_DECODED_PCM_BYTES) {
        free(buf);
        return false;
    }

    int16_t *samples = sfx_pool_alloc(audio, pcm_bytes);
    if (!samples) {
        free(buf);
        *out_permanent = false;
        return false;
    }

    size_t frames;
    enum inq_audio_load_err err = inq_audio_decode_wav_into(buf, len, samples, pcm_bytes,
                                                            &frames);
    free(buf);
    if (err != INQ_AUDIO_LOAD_OK) {
        sfx_pool_free(audio, samples);
        return false;
    }
    *pcm = (struct inq_audio_pcm){samples, frames};
    *out_pooled = true;
    return true;
}

static bool refill_stopping(struct inq_audio *audio);

static bool decode_ogg_pcm_raw(uint8_t **buf_inout, size_t len, struct inq_audio *stop_check,
                               size_t max_frames, bool *out_hit_limit, size_t *out_alloc_bytes,
                               int16_t **out_samples, size_t *out_frames, bool *out_permanent)
{
    *out_permanent = true;
    if (out_hit_limit)
        *out_hit_limit = false;
    struct inq_audio_ogg *ogg;
    enum inq_audio_load_err err = inq_audio_ogg_open_take_ex(buf_inout, len, &ogg);
    if (err != INQ_AUDIO_LOAD_OK) {
        *out_permanent = err == INQ_AUDIO_LOAD_INVALID;
        return false;
    }

    int16_t block[MIX_FRAMES * INQ_AUDIO_CHANNELS];
    int16_t *samples = NULL;
    size_t capacity = 0u;
    size_t total_frames = 0u;
    while (total_frames < max_frames) {
        if (stop_check && refill_stopping(stop_check)) {
            *out_permanent = false;
            goto fail;
        }
        size_t chunk = max_frames - total_frames;
        if (chunk > MIX_FRAMES)
            chunk = MIX_FRAMES;
        size_t got = inq_audio_ogg_read_frames(ogg, block, chunk, false);
        if (got == 0u)
            break;
        if (total_frames + got > capacity) {
            size_t next = capacity ? capacity * 2u : 4096u;
            if (next > max_frames)
                next = max_frames;
            int16_t *grown = realloc(samples, next * FRAME_BYTES);
            if (!grown) {
                *out_permanent = false;
                goto fail;
            }
            samples = grown;
            capacity = next;
        }
        memcpy(samples + total_frames * INQ_AUDIO_CHANNELS, block, got * FRAME_BYTES);
        total_frames += got;
        if (got < chunk)
            break;
    }

    bool too_long = total_frames == max_frames &&
                    inq_audio_ogg_read_frames(ogg, block, 1u, false) > 0u;
    if (out_hit_limit)
        *out_hit_limit = too_long;
    if (total_frames == 0u || too_long || inq_audio_ogg_failed(ogg))
        goto fail;
    inq_audio_ogg_close(ogg);
    if (total_frames > 0u && total_frames < capacity) {
        int16_t *shrunk = realloc(samples, total_frames * FRAME_BYTES);
        if (shrunk) {
            samples = shrunk;
            capacity = total_frames;
        }
    }
    if (out_alloc_bytes)
        *out_alloc_bytes = capacity * FRAME_BYTES;
    *out_samples = samples;
    *out_frames = total_frames;
    return true;

fail:
    inq_audio_ogg_close(ogg);
    free(samples);
    return false;
}

static bool load_ogg_pcm(struct inq_audio *audio, const char *path,
                         struct inq_audio_pcm *pcm, bool *out_pooled, bool *out_permanent)
{
    *out_pooled = false;
    *out_permanent = true;
    if (!inq_audio_ogg_supported())
        return false;

    uint8_t *buf;
    size_t len;
    enum asset_read_status status = read_asset_status_vfs(audio->vfs, path, &buf, &len);
    if (status != ASSET_OK) {
        *out_permanent = status == ASSET_PERMANENT_FAIL;
        return false;
    }

    int16_t *decoded;
    size_t frames;
    if (!decode_ogg_pcm_raw(&buf, len, NULL, INQ_AUDIO_MAX_DECODED_PCM_BYTES / FRAME_BYTES,
                            NULL, NULL, &decoded, &frames, out_permanent))
        return false;
    size_t bytes = frames * FRAME_BYTES;
    int16_t *samples = sfx_pool_alloc(audio, bytes);
    if (!samples) {
        free(decoded);
        *out_permanent = false;
        return false;
    }
    memcpy(samples, decoded, bytes);
    free(decoded);
    *pcm = (struct inq_audio_pcm){samples, frames};
    *out_pooled = true;
    return true;
}

static void prefill_ogg_one_pass(struct inq_audio_ogg *ogg, int16_t *ring,
                                 size_t ring_capacity, size_t limit_frames,
                                 size_t *out_fill, bool *out_eof)
{
    int16_t block[MIX_FRAMES * INQ_AUDIO_CHANNELS];
    *out_fill = 0u;
    *out_eof = false;
    while (*out_fill < limit_frames) {
        size_t missing = limit_frames - *out_fill;
        size_t chunk = missing > MIX_FRAMES ? MIX_FRAMES : missing;
        size_t got = inq_audio_ogg_read_frames(ogg, block, chunk, false);
        if (got > 0u) {
            memcpy(ring + *out_fill * INQ_AUDIO_CHANNELS, block, got * FRAME_BYTES);
            *out_fill += got;
        }
        if (got < chunk) {
            *out_eof = true;
            break;
        }
    }
    if (!*out_eof && *out_fill == limit_frames && *out_fill < ring_capacity) {
        size_t extra = inq_audio_ogg_read_frames(ogg, ring + *out_fill * INQ_AUDIO_CHANNELS,
                                                 1u, false);
        if (extra == 0u)
            *out_eof = true;
        else
            *out_fill += extra;
    }
}

static void free_loop(struct audio_loop *loop)
{
    inq_audio_ogg_close(loop->ogg);
    free(loop->ring);
    inq_audio_pcm_free(&loop->pcm);
}

static bool format_asset_key(char *dst, size_t dst_sz, bool is_ogg,
                             const char *directory, const char *name)
{
    int written = snprintf(dst, dst_sz, "%s:%s%s", is_ogg ? "ogg" : "wav",
                           directory, name);
    return written >= 0 && (size_t)written < dst_sz;
}

static bool loop_key_failed(const struct inq_audio *audio, const char *key)
{
    for (size_t i = 0u; i < audio->failed_loop_count; ++i) {
        if (same_name(audio->failed_loop_keys[i], key))
            return true;
    }
    return false;
}

static void mark_loop_key_failed(struct inq_audio *audio, const char *key)
{
    size_t len = strlen(key);
    size_t capacity = sizeof(audio->failed_loop_keys) / sizeof(audio->failed_loop_keys[0]);
    if (len >= sizeof(audio->failed_loop_keys[0]) || loop_key_failed(audio, key))
        return;

    size_t index;
    if (audio->failed_loop_count < capacity) {
        index = audio->failed_loop_count++;
    } else {
        index = audio->failed_loop_next;
        audio->failed_loop_next = (audio->failed_loop_next + 1u) % capacity;
    }
    memcpy(audio->failed_loop_keys[index], key, len + 1u);
}

static void signal_refill_worker(struct inq_audio *audio)
{
    if (!audio->refill_sem)
        return;
    if (!atomic_exchange_explicit(&audio->refill_sem_posted, true, memory_order_seq_cst))
        (void)SDL_SemPost(audio->refill_sem);
}

/* Lock-free RT-safe wakeup for the audio refill worker (zero lost wakeups). */
static void wake_refill(struct inq_audio *audio)
{
    if (!audio->refill_sem)
        return;
    atomic_store_explicit(&audio->refill_needed, true, memory_order_seq_cst);
    signal_refill_worker(audio);
}

static bool refill_stopping(struct inq_audio *audio)
{
    if (!audio->refill_mutex)
        return false;
    SDL_LockMutex(audio->refill_mutex);
    bool stop = audio->refill_stop;
    SDL_UnlockMutex(audio->refill_mutex);
    return stop;
}

static void finish_retired_ogg(struct inq_audio *audio, bool is_zone,
                               struct inq_audio_ogg *ogg, size_t ogg_bytes)
{
    inq_audio_ogg_close(ogg);
    lock_audio(audio);
    size_t *bytes = is_zone ? &audio->retiring_zone_bytes : &audio->retiring_music_bytes;
    *bytes = *bytes >= ogg_bytes ? *bytes - ogg_bytes : 0u;
    ++audio->loop_gen;
    unlock_audio(audio);
}

static void top_up_stream(struct inq_audio *audio, struct audio_loop *slot)
{
    lock_audio(audio);
    struct inq_audio_ogg *ogg = (!slot->failed && !slot->decoding) ? slot->ogg : NULL;
    size_t missing = (ogg && slot->ring) ? RING_FRAMES - slot->ring_fill : 0u;
    if (missing == 0u) {
        unlock_audio(audio);
        return;
    }
    slot->decoding = true;
    bool is_zone = slot != &audio->music;
    size_t ogg_bytes = inq_audio_ogg_mem_bytes(ogg);
    unlock_audio(audio);

    int16_t block[MIX_FRAMES * INQ_AUDIO_CHANNELS];
    bool stream_failed = false;
    while (missing > 0u && !refill_stopping(audio)) {
        size_t chunk = missing > MIX_FRAMES ? MIX_FRAMES : missing;
        size_t got = inq_audio_ogg_read_frames(ogg, block, chunk, true);
        if (got == 0u) {
            stream_failed = true;
            break;
        }

        lock_audio(audio);
        if (slot->ogg != ogg) {
            unlock_audio(audio);
            finish_retired_ogg(audio, is_zone, ogg, ogg_bytes);
            return;
        }
        size_t avail = RING_FRAMES - slot->ring_fill;
        size_t to_write = got < avail ? got : avail;
        size_t write_pos = (slot->ring_read + slot->ring_fill) % RING_FRAMES;
        size_t first = RING_FRAMES - write_pos;
        if (first > to_write)
            first = to_write;
        memcpy(slot->ring + write_pos * INQ_AUDIO_CHANNELS, block, first * FRAME_BYTES);
        memcpy(slot->ring, block + first * INQ_AUDIO_CHANNELS,
               (to_write - first) * FRAME_BYTES);
        slot->ring_fill += to_write;
        unlock_audio(audio);
        missing -= got;
        if (inq_audio_ogg_failed(ogg)) {
            stream_failed = true;
            break;
        }
    }

    lock_audio(audio);
    if (slot->ogg != ogg) {
        unlock_audio(audio);
        finish_retired_ogg(audio, is_zone, ogg, ogg_bytes);
        return;
    }
    slot->decoding = false;
    if (stream_failed)
        slot->failed = true;
    unlock_audio(audio);
}

static void refill_all_streams(struct inq_audio *audio)
{
    top_up_stream(audio, &audio->music);
    top_up_stream(audio, &audio->retiring_music);
    for (size_t i = 0u; i < INQ_AUDIO_MAX_ZONE_LOOPS; ++i)
        top_up_stream(audio, &audio->zone_loops[i]);
}

static void reap_failed_stream(struct inq_audio *audio, struct audio_loop *slot,
                               bool is_zone_slot)
{
    struct inq_audio_ogg *dead_ogg = NULL;
    int16_t *dead_ring = NULL;
    char failed_dir[64] = {0};
    char failed_name[256] = {0};
    lock_audio(audio);
    if (slot->failed && !slot->decoding && slot->ring_fill == 0u) {
        memcpy(failed_dir, slot->dir, sizeof(failed_dir));
        memcpy(failed_name, slot->name, sizeof(failed_name));
        if (!is_zone_slot && failed_name[0] != '\0') {
            size_t name_len = strlen(failed_name);
            if (name_len < sizeof(audio->music_failed_name))
                memcpy(audio->music_failed_name, failed_name, name_len + 1u);
            else
                audio->music_failed_name[0] = '\0';
        }
        dead_ogg = slot->ogg;
        dead_ring = slot->ring;
        slot->ogg = NULL;
        slot->ring = NULL;
        slot->ring_read = 0u;
        slot->ring_fill = 0u;
        slot->name[0] = '\0';
        slot->failed = false;
        ++audio->loop_gen;
    }
    unlock_audio(audio);
    if (dead_ogg || dead_ring) {
        char key[LOOP_KEY_MAX];
        if (failed_name[0] && format_asset_key(key, sizeof(key), true, failed_dir, failed_name))
            mark_loop_key_failed(audio, key);
        if (is_zone_slot)
            audio->zone_loops_dirty = true;
        inq_audio_ogg_close(dead_ogg);
        free(dead_ring);
        sync_device_pause(audio);
    }
}

static bool is_ogg_path(const char *path)
{
    size_t len = strlen(path);
    return len >= 4u && same_name(path + len - 4u, ".ogg");
}

static const char *const sfx_dirs[][6] = {
    {"audio/ui/", "audio/environment/", "audio/characters/",
     "audio/spells/", "audio/weapons/", "audio/"},
    {"audio/environment/", "audio/characters/", "audio/spells/",
     "audio/weapons/", "audio/ui/", "audio/"}
};

static size_t named_sfx_suffixes(const char *name, const char *suffixes[2])
{
    size_t len = strlen(name);
    bool has_suffix = is_ogg_path(name) ||
                      (len >= 4u && same_name(name + len - 4u, ".wav"));
    suffixes[0] = has_suffix ? "" : ".wav";
    suffixes[1] = ".ogg";
    return !has_suffix && inq_audio_ogg_supported() ? 2u : 1u;
}

static bool named_sfx_path(char path[256], const char *dir, const char *name,
                           const char *suffix)
{
    char candidate[256];
    int written = snprintf(candidate, sizeof(candidate), "%s%s%s", dir, name, suffix);
    return written >= 0 && (size_t)written < sizeof(candidate) &&
           inq_vfs_normalize_path(candidate, path, 256u) == INQ_VFS_OK;
}

static void format_sfx_key(char dst[264], bool named, bool env_first, const char *key)
{
    (void)snprintf(dst, 264u, "%c:%s", named ? (env_first ? 'e' : 'u') : 'p', key);
}

static bool sfx_key_in_ring_locked(const char (*keys)[264], size_t count,
                                   const char *fail_key)
{
    for (size_t i = 0u; i < count; ++i) {
        if (same_name(keys[i], fail_key))
            return true;
    }
    return false;
}

static void record_sfx_key_ring_locked(char (*keys)[264], size_t *count, size_t *next,
                                       const char *fail_key)
{
    if (sfx_key_in_ring_locked((const char (*)[264])keys, *count, fail_key))
        return;
    memcpy(keys[*next], fail_key, strlen(fail_key) + 1u);
    *next = (*next + 1u) % FAILED_SFX_MAX;
    if (*count < FAILED_SFX_MAX)
        ++*count;
}

static bool decode_async_sfx(struct inq_audio *audio, struct async_sfx_done *done,
                             size_t budget, bool had_pending_done,
                             bool *permanent, bool *deferred)
{
    *permanent = false;
    *deferred = false;
    if (refill_stopping(audio))
        return false;
    const bool ogg = is_ogg_path(done->vpath);
    if (ogg && !inq_audio_ogg_supported()) {
        *permanent = true;
        return false;
    }

    uint8_t *buf;
    size_t len;
    enum asset_read_status status = read_asset_status_vfs(audio->worker_vfs, done->vpath,
                                                          &buf, &len);
    if (status != ASSET_OK) {
        *permanent = status == ASSET_PERMANENT_FAIL;
        return false;
    }
    if (ogg) {
        bool hit_limit;
        bool ok = decode_ogg_pcm_raw(&buf, len, audio, budget / FRAME_BYTES, &hit_limit,
                                     &done->alloc_bytes, &done->samples, &done->frame_count,
                                     permanent);
        if (!ok && hit_limit && had_pending_done) {
            *deferred = true;
            *permanent = false;
        }
        return ok;
    }

    size_t pcm_bytes;
    enum inq_audio_load_err err = inq_audio_wav_decoded_bytes(buf, len, &pcm_bytes);
    if (err != INQ_AUDIO_LOAD_OK || pcm_bytes > INQ_AUDIO_MAX_DECODED_PCM_BYTES) {
        free(buf);
        *permanent = true;
        return false;
    }
    if (pcm_bytes > budget) {
        free(buf);
        *deferred = had_pending_done;
        *permanent = !had_pending_done;
        return false;
    }

    struct inq_audio_pcm pcm = {0};
    err = inq_audio_decode_wav_ex(buf, len, &pcm);
    free(buf);
    *permanent = err == INQ_AUDIO_LOAD_INVALID;
    if (err != INQ_AUDIO_LOAD_OK)
        return false;
    if (pcm.frame_count * FRAME_BYTES > budget) {
        inq_audio_pcm_free(&pcm);
        *deferred = had_pending_done;
        *permanent = !had_pending_done;
        return false;
    }
    done->samples = pcm.samples;
    done->frame_count = pcm.frame_count;
    done->alloc_bytes = pcm.frame_count * FRAME_BYTES;
    return true;
}

static bool load_async_sfx(struct inq_audio *audio, const struct async_sfx_req *req,
                           size_t budget, bool had_pending_done,
                           struct async_sfx_done *done, bool *permanent, bool *deferred)
{
    if (!req->named) {
        memcpy(done->vpath, req->key, strlen(req->key) + 1u);
        return decode_async_sfx(audio, done, budget, had_pending_done, permanent, deferred);
    }
    done->named = true;
    done->env_first = req->env_first;
    memcpy(done->req_key, req->key, strlen(req->key) + 1u);
    const char *suffixes[2];
    size_t suffix_count = named_sfx_suffixes(req->key, suffixes);
    const char *const *dirs = sfx_dirs[req->env_first];
    bool saw_transient = false;
    *deferred = false;
    for (size_t i = 0u; i < sizeof(sfx_dirs[0]) / sizeof(sfx_dirs[0][0]); ++i) {
        for (size_t j = 0u; j < suffix_count; ++j) {
            if (!named_sfx_path(done->vpath, dirs[i], req->key, suffixes[j]))
                continue;
            bool candidate_permanent;
            bool candidate_deferred;
            if (decode_async_sfx(audio, done, budget, had_pending_done,
                                 &candidate_permanent, &candidate_deferred)) {
                done->cache_resolution = !saw_transient;
                *permanent = false;
                return true;
            }
            if (candidate_deferred) {
                *deferred = true;
                *permanent = false;
                return false;
            }
            if (!candidate_permanent)
                saw_transient = true;
        }
    }
    *permanent = !saw_transient;
    return false;
}

static void process_one_async_sfx(struct inq_audio *audio)
{
    SDL_LockMutex(audio->refill_mutex);
    if (audio->refill_stop || audio->sfx_wait_drain) {
        SDL_UnlockMutex(audio->refill_mutex);
        return;
    }
    bool can_sfx = audio->sfx_req_count > 0u && audio->sfx_done_count < ASYNC_SFX_MAX;
    bool can_val = audio->val_req_count > 0u;
    if (!can_sfx && !can_val) {
        SDL_UnlockMutex(audio->refill_mutex);
        return;
    }
    if (audio->sfx_done_bytes >= INQ_AUDIO_MAX_DECODED_PCM_BYTES) {
        audio->sfx_wait_drain = true;
        SDL_UnlockMutex(audio->refill_mutex);
        return;
    }
    bool validate_only = !can_sfx;
    struct async_sfx_req req = validate_only ? audio->val_reqs[0] : audio->sfx_reqs[0];
    size_t budget = INQ_AUDIO_MAX_DECODED_PCM_BYTES - audio->sfx_done_bytes;
    bool had_pending_done = audio->sfx_done_count > 0u;
    SDL_UnlockMutex(audio->refill_mutex);

    struct async_sfx_done done = {
        .volume_pct = req.volume_pct,
        .pan = req.pan,
        .cat = req.cat,
        .session_gen = req.session_gen,
        .oneshot_slot = req.oneshot_slot,
        .oneshot_idx = req.oneshot_idx,
        .oneshot_zone_gen = req.oneshot_zone_gen,
    };
    bool permanent;
    bool deferred;
    bool loaded = load_async_sfx(audio, &req, budget, had_pending_done, &done,
                                 &permanent, &deferred);
    done.loaded = loaded;
    done.permanent = permanent;
    SDL_LockMutex(audio->refill_mutex);
    if (audio->refill_stop || req.session_gen != audio->sfx_session_gen) {
        SDL_UnlockMutex(audio->refill_mutex);
        free(done.samples);
        return;
    }
    if (deferred) {
        if (audio->sfx_done_count > 0u)
            audio->sfx_wait_drain = true;
        SDL_UnlockMutex(audio->refill_mutex);
        free(done.samples);
        return;
    }
    if (validate_only) {
        --audio->val_req_count;
        memmove(audio->val_reqs, audio->val_reqs + 1u,
                audio->val_req_count * sizeof(audio->val_reqs[0]));
    } else {
        --audio->sfx_req_count;
        memmove(audio->sfx_reqs, audio->sfx_reqs + 1u,
                audio->sfx_req_count * sizeof(audio->sfx_reqs[0]));
    }
    if (validate_only && loaded) {
        char key[264];
        format_sfx_key(key, req.named, req.env_first, req.key);
        record_sfx_key_ring_locked(audio->validated_sfx_keys, &audio->validated_sfx_count,
                                   &audio->validated_sfx_next, key);
        if (req.named) {
            format_sfx_key(key, false, false, done.vpath);
            record_sfx_key_ring_locked(audio->validated_sfx_keys, &audio->validated_sfx_count,
                                       &audio->validated_sfx_next, key);
        }
    } else if (!loaded && permanent) {
        char key[264];
        format_sfx_key(key, req.named, req.env_first, req.key);
        record_sfx_key_ring_locked(audio->failed_sfx_keys, &audio->failed_sfx_count,
                                   &audio->failed_sfx_next, key);
    }
    if (!validate_only && (loaded || req.oneshot_slot != 0u)) {
        /* The decoder enforces budget and only this worker appends completions. */
        audio->sfx_done[audio->sfx_done_count++] = done;
        if (loaded)
            audio->sfx_done_bytes += done.alloc_bytes;
        done.samples = NULL;
    }
    SDL_UnlockMutex(audio->refill_mutex);
    free(done.samples);
}

static void process_async_loop(struct inq_audio *audio, bool music);

static int SDLCALL refill_worker_main(void *userdata)
{
    struct inq_audio *audio = userdata;
    for (;;) {
        for (;;) {
            (void)SDL_SemTryWait(audio->refill_sem);
            atomic_store_explicit(&audio->refill_sem_posted, false, memory_order_seq_cst);
            SDL_LockMutex(audio->refill_mutex);
            bool stop = audio->refill_stop;
            bool has_work = stop ||
                            atomic_load_explicit(&audio->refill_needed, memory_order_seq_cst) ||
                            (audio->music_req_pending && !audio->music_done_ready) ||
                            (audio->zone_req_pending && !audio->zone_done_ready) ||
                            (!audio->sfx_wait_drain &&
                             ((audio->sfx_req_count > 0u && audio->sfx_done_count < ASYNC_SFX_MAX) ||
                              audio->val_req_count > 0u));
            if (has_work)
                atomic_store_explicit(&audio->refill_needed, false, memory_order_release);
            SDL_UnlockMutex(audio->refill_mutex);
            if (stop)
                return 0;
            if (has_work)
                break;
            (void)SDL_SemWait(audio->refill_sem);
        }

        refill_all_streams(audio);
        process_async_loop(audio, true);
        process_async_loop(audio, false);
        process_one_async_sfx(audio);
    }
    return 0;
}

static void record_needed_bytes(size_t *out_needed, size_t bytes)
{
    if (out_needed && bytes > 0u && (*out_needed == 0u || bytes < *out_needed))
        *out_needed = bytes;
}

static bool load_loop_from_vfs(const struct inq_vfs *vfs, const char *name,
                               const char *directory, bool try_ogg, bool try_wav,
                               bool skip_ogg_failed, bool skip_wav_failed,
                               enum inq_ambient_loop loop_kind, uint8_t volume,
                               size_t max_bytes, struct audio_loop *out, bool *out_transient,
                               bool *out_budget_blocked, size_t *out_needed_bytes,
                               bool *out_ogg_perm_fail, bool *out_wav_perm_fail)
{
    *out_ogg_perm_fail = false;
    *out_wav_perm_fail = false;
    if (out_transient)
        *out_transient = false;
    if (out_budget_blocked)
        *out_budget_blocked = false;
    if (out_needed_bytes)
        *out_needed_bytes = 0u;

    size_t name_len = strlen(name);
    size_t dir_len = strlen(directory);
    *out = (struct audio_loop){0};
    if (name_len >= sizeof(out->name) || dir_len >= sizeof(out->dir))
        return false;

    memcpy(out->name, name, name_len + 1u);
    memcpy(out->dir, directory, dir_len + 1u);
    out->loop_kind = loop_kind;
    out->volume = (uint8_t)clamp_volume(volume);
    if (*name) {
        char path[INQ_VFS_PATH_MAX];
        if (try_ogg && !skip_ogg_failed && inq_audio_ogg_supported()) {
            (void)snprintf(path, sizeof(path), "%s%s.ogg", directory, name);
            uint8_t *buf;
            size_t len;
            enum asset_read_status rerr = read_asset_status_vfs(vfs, path, &buf, &len);
            if (rerr == ASSET_PERMANENT_FAIL) {
                *out_ogg_perm_fail = true;
            } else if (rerr == ASSET_OK) {
                size_t ogg_needed = 0u;
                enum inq_audio_load_err lerr = inq_audio_ogg_open_take_budget_ex(
                    &buf, len, true, max_bytes, RING_FRAMES * FRAME_BYTES, PREFILL_FRAMES,
                    &ogg_needed, &out->ogg);
                if (lerr == INQ_AUDIO_LOAD_INVALID) {
                    *out_ogg_perm_fail = true;
                } else if (lerr == INQ_AUDIO_LOAD_BUDGET) {
                    if (out_budget_blocked)
                        *out_budget_blocked = true;
                    record_needed_bytes(out_needed_bytes, ogg_needed);
                } else if (lerr == INQ_AUDIO_LOAD_NOMEM) {
                    if (out_transient)
                        *out_transient = true;
                } else if (lerr == INQ_AUDIO_LOAD_OK) {
                    out->ring = malloc(RING_FRAMES * FRAME_BYTES);
                    if (!out->ring) {
                        inq_audio_ogg_close(out->ogg);
                        out->ogg = NULL;
                        if (out_transient)
                            *out_transient = true;
                    } else {
                        bool eof = false;
                        out->ring_read = 0u;
                        prefill_ogg_one_pass(out->ogg, out->ring, RING_FRAMES, PREFILL_FRAMES,
                                             &out->ring_fill, &eof);
                        if (out->ring_fill == 0u || inq_audio_ogg_failed(out->ogg)) {
                            inq_audio_ogg_close(out->ogg);
                            free(out->ring);
                            out->ogg = NULL;
                            out->ring = NULL;
                            *out_ogg_perm_fail = true;
                        } else if (eof) {
                            size_t bytes = out->ring_fill * FRAME_BYTES;
                            int16_t *pcm = malloc(bytes);
                            if (pcm) {
                                memcpy(pcm, out->ring, bytes);
                                out->pcm.samples = pcm;
                                out->pcm.frame_count = out->ring_fill;
                                out->from_ogg = true;
                            } else if (out_transient) {
                                *out_transient = true;
                            }
                            inq_audio_ogg_close(out->ogg);
                            free(out->ring);
                            out->ogg = NULL;
                            out->ring = NULL;
                            out->ring_fill = 0u;
                            out->ring_read = 0u;
                        } else {
                            out->from_ogg = true;
                        }
                    }
                }
            } else if (rerr == ASSET_TRANSIENT_FAIL && out_transient) {
                *out_transient = true;
            }
        }
        if (loop_loaded(out) && loop_retained_bytes(out) > max_bytes) {
            record_needed_bytes(out_needed_bytes, loop_retained_bytes(out));
            inq_audio_ogg_close(out->ogg);
            free(out->ring);
            inq_audio_pcm_free(&out->pcm);
            out->ogg = NULL;
            out->ring = NULL;
            out->ring_fill = 0u;
            out->ring_read = 0u;
            out->from_ogg = false;
            if (out_budget_blocked)
                *out_budget_blocked = true;
        }
        if (try_wav && !skip_wav_failed && !loop_loaded(out)) {
            (void)snprintf(path, sizeof(path), "%s%s.wav", directory, name);
            uint8_t *buf;
            size_t len;
            enum asset_read_status rerr = read_asset_status_vfs(vfs, path, &buf, &len);
            if (rerr == ASSET_PERMANENT_FAIL) {
                *out_wav_perm_fail = true;
            } else if (rerr == ASSET_OK) {
                size_t pcm_bytes;
                enum inq_audio_load_err lerr = inq_audio_wav_decoded_bytes(buf, len,
                                                                          &pcm_bytes);
                if (lerr == INQ_AUDIO_LOAD_OK && pcm_bytes > max_bytes) {
                    if (out_budget_blocked)
                        *out_budget_blocked = true;
                    record_needed_bytes(out_needed_bytes, pcm_bytes);
                    free(buf);
                } else {
                    if (lerr == INQ_AUDIO_LOAD_OK)
                        lerr = inq_audio_decode_wav_ex(buf, len, &out->pcm);
                    free(buf);
                    if (lerr == INQ_AUDIO_LOAD_INVALID)
                        *out_wav_perm_fail = true;
                    if (lerr == INQ_AUDIO_LOAD_NOMEM && out_transient)
                        *out_transient = true;
                    if (out->pcm.samples && loop_retained_bytes(out) > max_bytes) {
                        record_needed_bytes(out_needed_bytes, loop_retained_bytes(out));
                        inq_audio_pcm_free(&out->pcm);
                        if (out_budget_blocked)
                            *out_budget_blocked = true;
                    }
                }
            } else if (rerr == ASSET_TRANSIENT_FAIL && out_transient) {
                *out_transient = true;
            }
        }
    }

    return !name[0] || loop_loaded(out);
}

static bool zone_asset_failed(const struct inq_audio *audio, bool is_ogg,
                              const char *directory, const char *name)
{
    char key[LOOP_KEY_MAX];
    return format_asset_key(key, sizeof(key), is_ogg, directory, name) &&
           loop_key_failed(audio, key);
}

static void record_loop_failures(struct inq_audio *audio, const char *directory,
                                 const char *name, bool ogg_failed, bool wav_failed)
{
    char key[LOOP_KEY_MAX];
    if (ogg_failed && format_asset_key(key, sizeof(key), true, directory, name))
        mark_loop_key_failed(audio, key);
    if (wav_failed && format_asset_key(key, sizeof(key), false, directory, name))
        mark_loop_key_failed(audio, key);
}

static bool try_load_loop_into(struct inq_audio *audio, const char *name,
                               const char *directory, bool try_ogg, bool try_wav,
                               enum inq_ambient_loop loop_kind, uint8_t volume,
                               struct audio_loop *out, bool *out_transient,
                               size_t max_bytes, bool *out_budget_blocked,
                               size_t *out_needed_bytes)
{
    bool ogg_failed;
    bool wav_failed;
    bool loaded = load_loop_from_vfs(audio->vfs, name, directory, try_ogg, try_wav,
                                    try_ogg && zone_asset_failed(audio, true, directory, name),
                                    try_wav && zone_asset_failed(audio, false, directory, name),
                                    loop_kind, volume, max_bytes, out, out_transient,
                                    out_budget_blocked, out_needed_bytes, &ogg_failed, &wav_failed);
    record_loop_failures(audio, directory, name, ogg_failed, wav_failed);
    return loaded;
}

static void install_loop(struct inq_audio *audio, struct audio_loop *slot,
                         const struct audio_loop *next)
{
    struct audio_loop old_retiring = {0};
    lock_audio(audio);
    struct audio_loop old = *slot;
    if (slot == &audio->music) {
        if (!loop_loaded(next)) {
            old_retiring = audio->retiring_music;
            audio->retiring_music = (struct audio_loop){0};
            audio->retiring_music_done = false;
            audio->music_fade_frame = 0u;
            audio->music_fade_in = false;
            audio->music_fade_out = false;
        } else if (loop_loaded(&old) && !same_name(old.name, next->name)) {
            /* Replace any in-flight retiring track so interrupted crossfades restart cleanly. */
            old_retiring = audio->retiring_music;
            audio->retiring_music = (struct audio_loop){0};
            audio->retiring_music_done = false;
            audio->music_fade_frame = 0u;
            if (!old.decoding) {
                audio->retiring_music = old;
                audio->music_fade_out = true;
                audio->music_fade_in = true;
                old = (struct audio_loop){0};
            } else {
                audio->music_fade_out = false;
                audio->music_fade_in = true;
            }
        } else if (!loop_loaded(&old)) {
            old_retiring = audio->retiring_music;
            audio->retiring_music = (struct audio_loop){0};
            audio->retiring_music_done = false;
            audio->music_fade_frame = 0u;
            audio->music_fade_in = false;
            audio->music_fade_out = false;
        }
        if (old_retiring.decoding && old_retiring.ogg)
            audio->retiring_music_bytes += inq_audio_ogg_mem_bytes(old_retiring.ogg);
    }
    if (old.decoding && old.ogg) {
        size_t *bytes = slot == &audio->music ? &audio->retiring_music_bytes :
                                               &audio->retiring_zone_bytes;
        *bytes += inq_audio_ogg_mem_bytes(old.ogg);
    }
    *slot = *next;
    ++audio->loop_gen;
    unlock_audio(audio);
    /* A refill holds the decoder until it sees the replacement. */
    if (old_retiring.decoding)
        old_retiring.ogg = NULL;
    free_loop(&old_retiring);
    if (old.decoding)
        old.ogg = NULL;
    free_loop(&old);
    sync_device_pause(audio);
    if (next->ogg && next->ring)
        wake_refill(audio);
}

static void process_async_loop(struct inq_audio *audio, bool music)
{
    bool *pending = music ? &audio->music_req_pending : &audio->zone_req_pending;
    bool *busy = music ? &audio->music_worker_busy : &audio->zone_worker_busy;
    bool *ready = music ? &audio->music_done_ready : &audio->zone_done_ready;
    SDL_LockMutex(audio->refill_mutex);
    if (!*pending || *ready || audio->refill_stop) {
        SDL_UnlockMutex(audio->refill_mutex);
        return;
    }
    struct async_loop_done done = {.req = music ? audio->music_req : audio->zone_req};
    *pending = false;
    *busy = true;
    SDL_UnlockMutex(audio->refill_mutex);

    const struct async_loop_req *req = &done.req;
    done.loaded = load_loop_from_vfs(audio->worker_vfs, req->name, req->directory,
                                    req->try_ogg, req->try_wav, req->skip_ogg_failed,
                                    req->skip_wav_failed, req->loop_kind, req->volume,
                                    req->max_bytes, &done.loop, &done.transient,
                                    &done.budget_blocked, &done.needed_bytes,
                                    &done.ogg_perm_fail, &done.wav_perm_fail);
    SDL_LockMutex(audio->refill_mutex);
    *busy = false;
    uint64_t want_gen = music ? audio->music_want_gen : audio->zone_want_gen;
    if (!audio->refill_stop && req->session_gen == audio->sfx_session_gen &&
        req->want_gen == want_gen) {
        *(music ? &audio->music_done : &audio->zone_done) = done;
        *ready = true;
        SDL_UnlockMutex(audio->refill_mutex);
        return;
    }
    SDL_UnlockMutex(audio->refill_mutex);
    free_loop(&done.loop);
}

static void prepare_loop_request(const struct inq_audio *audio, struct async_loop_req *req)
{
    req->skip_ogg_failed = req->try_ogg &&
        zone_asset_failed(audio, true, req->directory, req->name);
    req->skip_wav_failed = req->try_wav &&
        zone_asset_failed(audio, false, req->directory, req->name);
}

static void retry_music(struct inq_audio *audio, const char *name)
{
    (void)snprintf(audio->music_retry_name, sizeof(audio->music_retry_name), "%s", name);
    audio->music_retry_ms = 500u;
}

static bool music_budget_blocked(size_t max_bytes, bool blocked, size_t needed_bytes)
{
    return blocked && max_bytes < INQ_AUDIO_MAX_MUSIC_TRACK_BYTES &&
           needed_bytes <= INQ_AUDIO_MAX_MUSIC_TRACK_BYTES;
}

static void drain_zone_loop(struct inq_audio *audio, struct async_loop_done *done);

static void drain_music_loop(struct inq_audio *audio, struct async_loop_done *done)
{
    if (done->loaded && loop_loaded(&done->loop)) {
        if (loop_retained_bytes(&done->loop) <= music_loop_budget_available(audio)) {
            done->loop.volume = (uint8_t)clamp_volume(audio->music_want_volume);
            install_loop(audio, &audio->music, &done->loop);
            lock_audio(audio);
            audio->music_failed_name[0] = '\0';
            unlock_audio(audio);
            audio->music_retry_ms = 0u;
            return;
        }
        retry_music(audio, done->req.name);
    } else if (done->transient || music_budget_blocked(done->req.max_bytes, done->budget_blocked,
                                                       done->needed_bytes)) {
        retry_music(audio, done->req.name);
    } else {
        if (done->req.clear_on_fail || audio->music_want_clear_on_fail)
            install_loop(audio, &audio->music, &(const struct audio_loop){0});
        lock_audio(audio);
        memcpy(audio->music_failed_name, done->req.name, sizeof(audio->music_failed_name));
        unlock_audio(audio);
    }
    free_loop(&done->loop);
}

static void drain_async_loops(struct inq_audio *audio)
{
    if (!audio->refill_mutex)
        return;

    struct async_loop_done music;
    struct async_loop_done zone;
    SDL_LockMutex(audio->refill_mutex);
    bool have_music = audio->music_done_ready;
    bool have_zone = audio->zone_done_ready;
    uint64_t session_gen = audio->sfx_session_gen;
    uint64_t music_gen = audio->music_want_gen;
    uint64_t zone_gen = audio->zone_want_gen;
    if (have_music) {
        music = audio->music_done;
        audio->music_done_ready = false;
    }
    if (have_zone) {
        zone = audio->zone_done;
        audio->zone_done_ready = false;
    }
    bool signal_worker = (have_music && audio->music_req_pending) ||
                         (have_zone && audio->zone_req_pending);
    SDL_UnlockMutex(audio->refill_mutex);
    if (signal_worker)
        signal_refill_worker(audio);

    if (have_music) {
        record_loop_failures(audio, music.req.directory, music.req.name,
                             music.ogg_perm_fail, music.wav_perm_fail);
        if (music.req.session_gen == session_gen && music.req.want_gen == music_gen)
            drain_music_loop(audio, &music);
        else
            free_loop(&music.loop);
    }
    if (have_zone) {
        record_loop_failures(audio, zone.req.directory, zone.req.name,
                             zone.ogg_perm_fail, zone.wav_perm_fail);
        if (zone.req.session_gen == session_gen && zone.req.want_gen == zone_gen)
            drain_zone_loop(audio, &zone);
        else
            free_loop(&zone.loop);
    }
}

static void cancel_music_request(struct inq_audio *audio)
{
    SDL_LockMutex(audio->refill_mutex);
    ++audio->music_want_gen;
    audio->music_req_pending = false;
    SDL_UnlockMutex(audio->refill_mutex);
}

static void remember_music_request(struct inq_audio *audio, const char *name,
                                   uint8_t volume, bool clear_on_fail)
{
    if (!same_name(name, audio->music_want_name)) {
        memcpy(audio->music_want_name, name, strlen(name) + 1u);
        audio->music_want_clear_on_fail = false;
    }
    audio->music_want_volume = (uint8_t)clamp_volume(volume);
    audio->music_want_clear_on_fail |= clear_on_fail;
}

static bool set_loop_ex(struct inq_audio *audio, struct audio_loop *slot, const char *name,
                        const char *directory, bool try_ogg, bool try_wav, uint8_t volume,
                        bool clear_on_fail)
{
    reap_failed_stream(audio, slot, slot != &audio->music);
    drain_async_loops(audio);
    if (!name)
        name = "";
    if (strlen(name) >= sizeof(slot->name) || strlen(directory) >= sizeof(slot->dir))
        return false;
    bool use_worker = audio->refill_thread && audio->worker_vfs && slot == &audio->music;
    const struct audio_loop empty = {0};
    lock_audio(audio);
    if (name[0] && same_name(name, audio->music_failed_name)) {
        bool clear_slot = loop_loaded(slot) || slot->name[0] != '\0';
        unlock_audio(audio);
        if (use_worker)
            cancel_music_request(audio);
        audio->music_want_name[0] = '\0';
        audio->music_want_clear_on_fail = false;
        audio->music_retry_ms = 0u;
        if (clear_slot)
            install_loop(audio, slot, &empty);
        return false;
    }
    if (name[0] && same_name(slot->name, name) && loop_active(slot)) {
        slot->volume = (uint8_t)clamp_volume(volume);
        unlock_audio(audio);
        if (use_worker)
            cancel_music_request(audio);
        remember_music_request(audio, name, volume, false);
        audio->music_want_clear_on_fail = false;
        audio->music_retry_ms = 0u;
        return true;
    }
    bool clear_slot = loop_loaded(slot) || slot->name[0] != '\0';
    unlock_audio(audio);

    if (!name[0]) {
        if (use_worker)
            cancel_music_request(audio);
        audio->music_want_name[0] = '\0';
        audio->music_want_clear_on_fail = false;
        audio->music_retry_ms = 0u;
        if (clear_slot)
            install_loop(audio, slot, &empty);
        lock_audio(audio);
        audio->music_failed_name[0] = '\0';
        unlock_audio(audio);
        return true;
    }

    bool same_want = same_name(name, audio->music_want_name);
    if (audio->music_retry_ms > 0u && same_name(name, audio->music_retry_name)) {
        if (use_worker && !same_want)
            cancel_music_request(audio);
        remember_music_request(audio, name, volume, clear_on_fail);
        return false;
    }
    if (!same_want)
        audio->music_retry_ms = 0u;
    remember_music_request(audio, name, volume, clear_on_fail);

    size_t max_bytes = music_loop_budget_available(audio);
    if (use_worker) {
        SDL_LockMutex(audio->refill_mutex);
        bool pending = same_want && audio->music_req.want_gen == audio->music_want_gen &&
            (audio->music_req_pending || audio->music_worker_busy || audio->music_done_ready);
        SDL_UnlockMutex(audio->refill_mutex);
        if (pending)
            return true;

        struct async_loop_req req = {
            .try_ogg = try_ogg, .try_wav = try_wav, .volume = audio->music_want_volume,
            .clear_on_fail = audio->music_want_clear_on_fail, .max_bytes = max_bytes,
        };
        memcpy(req.name, name, strlen(name) + 1u);
        memcpy(req.directory, directory, strlen(directory) + 1u);
        prepare_loop_request(audio, &req);
        SDL_LockMutex(audio->refill_mutex);
        req.session_gen = audio->sfx_session_gen;
        req.want_gen = ++audio->music_want_gen;
        audio->music_req = req;
        audio->music_req_pending = true;
        SDL_UnlockMutex(audio->refill_mutex);
        signal_refill_worker(audio);
        return true;
    }

    struct audio_loop next;
    bool transient = false;
    bool budget_blocked = false;
    size_t needed_bytes = 0u;
    bool loaded = try_load_loop_into(audio, name, directory, try_ogg, try_wav,
                                    INQ_AMB_LOOP_NONE, volume, &next, &transient,
                                    max_bytes, &budget_blocked, &needed_bytes);
    if (loaded && loop_loaded(&next)) {
        install_loop(audio, slot, &next);
        lock_audio(audio);
        audio->music_failed_name[0] = '\0';
        unlock_audio(audio);
        audio->music_retry_ms = 0u;
        return true;
    }

    free_loop(&next);
    if (transient || music_budget_blocked(max_bytes, budget_blocked, needed_bytes)) {
        retry_music(audio, name);
        return false;
    }

    if (clear_slot)
        install_loop(audio, slot, &empty);

    if (slot == &audio->music) {
        size_t name_len = strlen(name);
        lock_audio(audio);
        if (name_len < sizeof(audio->music_failed_name))
            memcpy(audio->music_failed_name, name, name_len + 1u);
        else
            audio->music_failed_name[0] = '\0';
        unlock_audio(audio);
    }
    return false;
}

static bool set_loop(struct inq_audio *audio, struct audio_loop *slot, const char *name,
                     const char *directory, bool try_ogg, bool try_wav, uint8_t volume)
{
    return set_loop_ex(audio, slot, name, directory, try_ogg, try_wav, volume, false);
}

static void mix_samples_cat(int32_t *mix, const int16_t *samples, size_t frames,
                             int64_t scale_num, int64_t scale_denom)
{
    if (scale_num <= 0 || frames == 0u)
        return;
    if (scale_num == scale_denom) {
        for (size_t i = 0u; i < frames * INQ_AUDIO_CHANNELS; ++i)
            mix[i] += samples[i];
        return;
    }
    double ratio = (double)scale_num / (double)scale_denom;
    int64_t gain_q24 = ratio >= 1.0 ? (INT64_C(1) << 24) :
                      (int64_t)(ratio * 16777216.0 + 0.5);
    for (size_t i = 0u; i < frames * INQ_AUDIO_CHANNELS; ++i) {
        int64_t p = (int64_t)samples[i] * gain_q24;
        int32_t scaled = (int32_t)(p >= 0
            ? (p + (INT64_C(1) << 23)) / (INT64_C(1) << 24)
            : (p - (INT64_C(1) << 23)) / (INT64_C(1) << 24));
        mix[i] += scaled;
    }
}

static void mix_loop(struct audio_loop *loop, int32_t *mix, size_t frames,
                     int64_t scale_num, int64_t scale_denom)
{
    if (loop->ogg && loop->ring) {
        size_t count = frames < loop->ring_fill ? frames : loop->ring_fill;
        size_t first = RING_FRAMES - loop->ring_read;
        if (first > count)
            first = count;
        mix_samples_cat(mix, loop->ring + loop->ring_read * INQ_AUDIO_CHANNELS,
                        first, scale_num, scale_denom);
        mix_samples_cat(mix + first * INQ_AUDIO_CHANNELS, loop->ring,
                        count - first, scale_num, scale_denom);
        loop->ring_read = (loop->ring_read + count) % RING_FRAMES;
        loop->ring_fill -= count;
        return;
    }

    if (!loop->pcm.samples)
        return;

    for (size_t done = 0u; done < frames;) {
        size_t count = loop->pcm.frame_count - loop->offset;
        if (count > frames - done)
            count = frames - done;

        const size_t loop_frames = loop->pcm.frame_count;
        const size_t fade_frames = loop_frames >= 64u ? 32u : 0u;
        size_t fade_start = loop_frames - fade_frames;
        size_t chunk_done = 0u;
        while (chunk_done < count) {
            size_t pos = loop->offset + chunk_done;
            size_t part = count - chunk_done;
            if (pos < fade_start && pos + part > fade_start) {
                part = fade_start - pos;
                mix_samples_cat(mix + (done + chunk_done) * INQ_AUDIO_CHANNELS,
                                loop->pcm.samples + pos * INQ_AUDIO_CHANNELS,
                                part, scale_num, scale_denom);
            } else if (pos >= fade_start && fade_frames > 0u && pos < loop_frames) {
                size_t seam_left = loop_frames - pos;
                if (part > seam_left)
                    part = seam_left;
                for (size_t j = 0u; j < part; ++j) {
                    size_t fade_pos = pos + j - fade_start;
                    int32_t tail_w = (int32_t)(fade_frames - fade_pos);
                    int32_t head_w = (int32_t)(fade_pos + 1u);
                    for (size_t ch = 0u; ch < INQ_AUDIO_CHANNELS; ++ch) {
                        int32_t tail = loop->pcm.samples[(pos + j) * INQ_AUDIO_CHANNELS + ch];
                        int32_t head = loop->pcm.samples[fade_pos * INQ_AUDIO_CHANNELS + ch];
                        int32_t blended = (tail * tail_w + head * head_w) / (int32_t)(fade_frames + 1u);
                        double ratio = (double)scale_num / (double)scale_denom;
                        if (ratio > 1.0)
                            ratio = 1.0;
                        int64_t gain_q24 = (int64_t)(ratio * 16777216.0 + 0.5);
                        int64_t scaled = scale_num == scale_denom ? blended :
                            (int64_t)blended * gain_q24 >> 24;
                        mix[(done + chunk_done + j) * INQ_AUDIO_CHANNELS + ch] += (int32_t)scaled;
                    }
                }
            } else {
                if (part > loop_frames - pos)
                    part = loop_frames - pos;
                mix_samples_cat(mix + (done + chunk_done) * INQ_AUDIO_CHANNELS,
                                loop->pcm.samples + pos * INQ_AUDIO_CHANNELS,
                                part, scale_num, scale_denom);
            }
            chunk_done += part;
        }
        loop->offset += count;
        if (loop->offset == loop->pcm.frame_count)
            loop->offset = fade_frames > 0u ? fade_frames : 0u;
        done += count;
    }
}

static bool stream_needs_frames(const struct audio_loop *loop, size_t frames)
{
    return loop->ogg && loop->ring && !loop->failed && loop->ring_fill < frames;
}

static bool stream_needs_refill(const struct audio_loop *loop)
{
    return stream_needs_frames(loop, RING_FRAMES / 2u + 1u);
}

static void mix_frames_locked(struct inq_audio *audio, int16_t *dst_stereo, size_t frame_count)
{
    memset(dst_stereo, 0, frame_count * FRAME_BYTES);
    if (audio->paused)
        return;
    if (audio->cutscene_active) {
        size_t avail = frame_count < audio->cutscene_fill ? frame_count : audio->cutscene_fill;
        size_t read = audio->cutscene_read;
        for (size_t i = 0u; i < avail; ++i) {
            for (size_t channel = 0u; channel < INQ_AUDIO_CHANNELS; ++channel) {
                int32_t sample = audio->cutscene_ring[read * INQ_AUDIO_CHANNELS + channel];
                sample = sample * (int32_t)audio->master_vol / 100;
                if (sample < INT16_MIN)
                    sample = INT16_MIN;
                if (sample > INT16_MAX)
                    sample = INT16_MAX;
                dst_stereo[i * INQ_AUDIO_CHANNELS + channel] = (int16_t)sample;
            }
            if (++read == audio->cutscene_cap)
                read = 0u;
        }
        audio->cutscene_read = read;
        audio->cutscene_fill -= avail;
        return;
    }

    uint32_t music_gain = audio->master_vol * audio->music_vol;
    uint32_t sfx_gain = audio->master_vol * audio->sfx_vol;
    for (size_t done = 0u; done < frame_count;) {
        size_t frames = frame_count - done;
        if (frames > MIX_FRAMES)
            frames = MIX_FRAMES;

        int32_t mix[MIX_FRAMES * INQ_AUDIO_CHANNELS] = {0};
        if (audio->music_fade_in || audio->music_fade_out) {
            uint64_t fade_frames = (uint64_t)INQ_AUDIO_SAMPLE_RATE * 8u / 10u;
            for (size_t f = 0u; f < frames; ++f) {
                uint64_t pos = audio->music_fade_frame;
                uint64_t in_gain = audio->music_fade_in ? (pos >= fade_frames ? 1000000u : pos * 1000000u / fade_frames) : 1000000u;
                uint64_t out_gain = audio->music_fade_out ? (pos >= fade_frames ? 0u : (fade_frames - pos) * 1000000u / fade_frames) : 0u;
                int32_t one_mix[INQ_AUDIO_CHANNELS] = {0};
                mix_loop(&audio->music, one_mix, 1u,
                         (int64_t)music_gain * audio->music.volume * (int64_t)in_gain, 1000000000000LL);
                mix_loop(&audio->retiring_music, one_mix, 1u,
                         (int64_t)music_gain * audio->retiring_music.volume * (int64_t)out_gain, 1000000000000LL);
                mix[f * INQ_AUDIO_CHANNELS] += one_mix[0];
                mix[f * INQ_AUDIO_CHANNELS + 1u] += one_mix[1];
                ++audio->music_fade_frame;
            }
            if (audio->music_fade_frame >= fade_frames) {
                audio->music_fade_in = false;
                if (audio->music_fade_out) {
                    audio->retiring_music_done = true;
                    audio->music_fade_out = false;
                }
            }
        } else {
            mix_loop(&audio->music, mix, frames, (int64_t)music_gain * audio->music.volume,
                     1000000);
        }

        if (audio->declick_l != 0 || audio->declick_r != 0) {
            for (size_t f = 0u; f < frames; ++f) {
                mix[f * 2u] += audio->declick_l;
                mix[f * 2u + 1u] += audio->declick_r;
                audio->declick_l = (int32_t)(((int64_t)audio->declick_l * 63) / 64);
                audio->declick_r = (int32_t)(((int64_t)audio->declick_r * 63) / 64);
            }
        }
        for (size_t i = 0u; i < INQ_AUDIO_MAX_ZONE_LOOPS; ++i) {
            struct audio_loop *loop = &audio->zone_loops[i];
            enum inq_audio_category cat = loop->loop_kind == INQ_AMB_LOOP_OGG
                                          ? INQ_AUDIO_CAT_AMBIENT_OGG : INQ_AUDIO_CAT_AMBIENT;
            int64_t scale_num = (int64_t)sfx_gain * audio->cat_vol[cat] * loop->volume;
            mix_loop(loop, mix, frames, scale_num, 100000000);
        }

        for (size_t i = 0u; i < INQ_AUDIO_MAX_VOICES; ++i) {
            struct audio_voice *v = &audio->voices[i];
            if (!v->active)
                continue;

            const struct inq_audio_pcm *pcm = &v->clip->pcm;
            size_t count = pcm->frame_count - v->offset;
            if (count > frames)
                count = frames;

            enum inq_audio_category cat = (unsigned)v->cat < INQ_AUDIO_CAT_COUNT
                                          ? v->cat : INQ_AUDIO_CAT_OTHER;
            int64_t scale_num = (int64_t)sfx_gain * audio->cat_vol[cat] * v->volume;
            const int16_t *samples = pcm->samples + v->offset * INQ_AUDIO_CHANNELS;
            if (v->pan == 0) {
                mix_samples_cat(mix, samples, count, scale_num, 100000000);
            } else {
                int left_pct = v->pan > 0 ? 100 - (v->pan * 75) / 100 : 100;
                int right_pct = v->pan < 0 ? 100 - ((-v->pan) * 75) / 100 : 100;
                for (size_t j = 0u; j < count; ++j) {
                    mix[j * 2u] += (int32_t)(((int64_t)samples[j * 2u] * scale_num * left_pct) / 10000000000LL);
                    mix[j * 2u + 1u] += (int32_t)(((int64_t)samples[j * 2u + 1u] * scale_num * right_pct) / 10000000000LL);
                }
            }
            v->offset += count;
            if (v->offset == pcm->frame_count) {
                v->active = false;
                v->finished = true;
            }
        }

        for (size_t i = 0u; i < frames * INQ_AUDIO_CHANNELS; ++i) {
            int32_t sample = mix[i];
            if (sample < INT16_MIN)
                sample = INT16_MIN;
            if (sample > INT16_MAX)
                sample = INT16_MAX;
            dst_stereo[done * INQ_AUDIO_CHANNELS + i] = (int16_t)sample;
        }
        done += frames;
    }

    bool needs_refill = stream_needs_refill(&audio->music) || stream_needs_refill(&audio->retiring_music);
    for (size_t i = 0u; i < INQ_AUDIO_MAX_ZONE_LOOPS && !needs_refill; ++i)
        needs_refill = stream_needs_refill(&audio->zone_loops[i]);
    if (needs_refill)
        atomic_store_explicit(&audio->refill_needed, true, memory_order_seq_cst);
    if (atomic_load_explicit(&audio->refill_needed, memory_order_seq_cst))
        signal_refill_worker(audio);
}

void inq_audio_mix_frames(struct inq_audio *audio, int16_t *dst_stereo, size_t frame_count)
{
    if (!dst_stereo || frame_count > SIZE_MAX / FRAME_BYTES)
        return;
    if (!audio) {
        memset(dst_stereo, 0, frame_count * FRAME_BYTES);
        return;
    }

    if (audio->refill_thread) {
        lock_audio(audio);
        mix_frames_locked(audio, dst_stereo, frame_count);
        unlock_audio(audio);
        return;
    }

    for (size_t done = 0u; done < frame_count;) {
        size_t chunk = frame_count - done;
        if (chunk > RING_FRAMES / 2u)
            chunk = RING_FRAMES / 2u;

        lock_audio(audio);
        if (audio->paused) {
            memset(dst_stereo + done * INQ_AUDIO_CHANNELS, 0,
                   (frame_count - done) * FRAME_BYTES);
            unlock_audio(audio);
            return;
        }

        bool need_top_up = stream_needs_frames(&audio->music, chunk);
        for (size_t i = 0u; i < INQ_AUDIO_MAX_ZONE_LOOPS && !need_top_up; ++i)
            need_top_up = stream_needs_frames(&audio->zone_loops[i], chunk);
        if (need_top_up) {
            unlock_audio(audio);
            refill_all_streams(audio);
            lock_audio(audio);
        }
        mix_frames_locked(audio, dst_stereo + done * INQ_AUDIO_CHANNELS, chunk);
        unlock_audio(audio);
        done += chunk;
    }
}

static void SDLCALL sdl_audio_cb(void *userdata, Uint8 *stream, int len)
{
    if (len <= 0)
        return;

    size_t frames = (size_t)len / FRAME_BYTES;
    mix_frames_locked(userdata, (int16_t *)stream, frames);
    memset(stream + frames * FRAME_BYTES, 0, (size_t)len % FRAME_BYTES);
}

static void mount_audio_archives(struct inq_vfs *vfs, const char *directory,
                                 const char *const *archives, size_t count)
{
    size_t dir_len = strlen(directory);
    if (dir_len <= SIZE_MAX - 32u) {
        char *path = malloc(dir_len + 32u);
        if (path) {
            for (size_t i = 0u; i < count; ++i) {
                (void)snprintf(path, dir_len + 32u, "%s/%s", directory, archives[i]);
                FILE *file = fopen(path, "rb");
                if (file) {
                    fclose(file);
                    (void)inq_vfs_mount_archive(vfs, path);
                }
            }
            free(path);
        }
    }
}

static struct inq_vfs *mount_audio_vfs(const char *directory)
{
    static const char *const archives[] = {
        "01_audio_characters.dat", "01_audio_environment.dat", "01_audio_music.dat",
        "01_audio_plain.dat", "01_audio_spells.dat", "01_audio_ui.dat",
        "01_audio_weapons.dat", "01_data.dat", "02_patch.dat"
    };
    struct inq_vfs *vfs = inq_vfs_create();
    if (vfs)
        mount_audio_archives(vfs, directory, archives, sizeof(archives) / sizeof(archives[0]));
    return vfs;
}

static void mount_audio_data(struct inq_audio *audio, const char *directory)
{
    audio->vfs = mount_audio_vfs(directory);

    uint8_t *buf;
    size_t len;
    if (read_asset(audio, "data/ambientaudioinfo.txt", &buf, &len)) {
        (void)inq_ambient_db_parse(buf, len, &audio->ambient_db);
        free(buf);
    }
}

struct inq_audio *inq_audio_create(const char *gamedata_dir, uint32_t master_vol,
                                   uint32_t music_vol, uint32_t sfx_vol, bool headless)
{
    struct inq_audio *audio = calloc(1u, sizeof(*audio));
    if (!audio)
        return NULL;
    atomic_init(&audio->refill_needed, false);
    atomic_init(&audio->refill_sem_posted, false);

    audio->hour = 12u;
    audio->loop_gen = 1u;
    audio->zone_loops_dirty = true;
    audio->zone_loops_ok = true;
    inq_rng_seed_stream(&audio->rng, UINT64_C(0x415544494f34), INQ_RNG_UI);
    for (size_t i = 0u; i < INQ_AUDIO_CAT_COUNT; ++i)
        audio->cat_vol[i] = 100u;
    inq_audio_set_volumes(audio, master_vol, music_vol, sfx_vol);
    if (!headless) {
        if (SDL_InitSubSystem(SDL_INIT_AUDIO) == 0) {
            audio->sdl_audio_init = true;
            SDL_AudioSpec want = {0};
            SDL_AudioSpec have;
            want.freq = INQ_AUDIO_SAMPLE_RATE;
            want.format = AUDIO_S16SYS;
            want.channels = INQ_AUDIO_CHANNELS;
            want.samples = 1024u;
            want.callback = sdl_audio_cb;
            want.userdata = audio;
            audio->dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
        }
        if (audio->dev == 0u) {
            inq_logf(INQ_LOG_WARN, "audio", "SDL audio unavailable: %s", SDL_GetError());
            inq_audio_destroy(audio);
            return NULL;
        }
        audio->refill_mutex = SDL_CreateMutex();
        audio->refill_sem = SDL_CreateSemaphore(0u);
        bool has_gamedata = gamedata_dir && *gamedata_dir;
        if (has_gamedata)
            audio->worker_vfs = mount_audio_vfs(gamedata_dir);
        if (audio->refill_mutex && audio->refill_sem &&
            (!has_gamedata || audio->worker_vfs != NULL))
            audio->refill_thread = SDL_CreateThread(refill_worker_main, "inq_audio", audio);
        if (!audio->refill_thread) {
            inq_logf(INQ_LOG_WARN, "audio", "SDL audio worker unavailable: %s", SDL_GetError());
            inq_audio_destroy(audio);
            return NULL;
        }
    }
    if (gamedata_dir && *gamedata_dir)
        mount_audio_data(audio, gamedata_dir);
    return audio;
}

void inq_audio_destroy(struct inq_audio *audio)
{
    if (!audio)
        return;

    if (audio->refill_thread) {
        SDL_LockMutex(audio->refill_mutex);
        audio->refill_stop = true;
        signal_refill_worker(audio);
        SDL_UnlockMutex(audio->refill_mutex);
        SDL_WaitThread(audio->refill_thread, NULL);
        if (audio->music_done_ready) {
            free_loop(&audio->music_done.loop);
            audio->music_done_ready = false;
        }
        if (audio->zone_done_ready) {
            free_loop(&audio->zone_done.loop);
            audio->zone_done_ready = false;
        }
        audio->refill_thread = NULL;
    }
    for (size_t i = 0u; i < audio->sfx_done_count; ++i)
        free(audio->sfx_done[i].samples);
    inq_vfs_destroy(audio->worker_vfs);
    if (audio->dev != 0u)
        SDL_CloseAudioDevice(audio->dev);
    if (audio->refill_sem)
        SDL_DestroySemaphore(audio->refill_sem);
    if (audio->refill_mutex)
        SDL_DestroyMutex(audio->refill_mutex);

    for (size_t i = 0u; i < INQ_AUDIO_MAX_VOICES; ++i)
        drop_clip_ref(audio, audio->voices[i].clip);

    free_loop(&audio->music);
    free_loop(&audio->retiring_music);
    for (size_t i = 0u; i < INQ_AUDIO_MAX_ZONE_LOOPS; ++i)
        free_loop(&audio->zone_loops[i]);
    while (audio->cache)
        evict_clip(audio, &audio->cache);
    while (audio->sfx_blocks) {
        struct sfx_block *block = audio->sfx_blocks;
        audio->sfx_blocks = block->next;
        free(block);
    }
    free(audio->sfx_pool);
    audio->sfx_pool = NULL;
    free(audio->cutscene_ring);
    audio->cutscene_ring = NULL;

    inq_ambient_db_free(&audio->ambient_db);
    if (audio->vfs)
        inq_vfs_destroy(audio->vfs);
    if (audio->sdl_audio_init)
        SDL_QuitSubSystem(SDL_INIT_AUDIO);

    free(audio);
}

void inq_audio_set_mix(struct inq_audio *audio, const struct inq_audio_mix *mix)
{
    if (!audio || !mix)
        return;

    lock_audio(audio);
    audio->master_vol = clamp_volume(mix->master_vol);
    audio->music_vol = clamp_volume(mix->music_vol);
    audio->sfx_vol = clamp_volume(mix->sfx_vol);
    audio->cat_vol[INQ_AUDIO_CAT_AMBIENT] = clamp_volume(mix->ambient_vol);
    audio->cat_vol[INQ_AUDIO_CAT_AMBIENT_OGG] = clamp_volume(mix->ambient_ogg_vol);
    audio->cat_vol[INQ_AUDIO_CAT_PLAYER] = clamp_volume(mix->player_vol);
    audio->cat_vol[INQ_AUDIO_CAT_NPC] = clamp_volume(mix->npc_vol);
    audio->cat_vol[INQ_AUDIO_CAT_OTHER] = clamp_volume(mix->other_vol);
    audio->cat_vol[INQ_AUDIO_CAT_UI] = clamp_volume(mix->ui_vol);
    unlock_audio(audio);
}

void inq_audio_set_volumes(struct inq_audio *audio, uint32_t master_vol,
                           uint32_t music_vol, uint32_t sfx_vol)
{
    if (!audio)
        return;

    lock_audio(audio);
    audio->master_vol = clamp_volume(master_vol);
    audio->music_vol = clamp_volume(music_vol);
    audio->sfx_vol = clamp_volume(sfx_vol);
    unlock_audio(audio);
}

void inq_audio_set_paused(struct inq_audio *audio, bool paused)
{
    if (!audio)
        return;

    lock_audio(audio);
    audio->paused = paused;
    unlock_audio(audio);
    sync_device_pause(audio);
    if (!paused)
        wake_refill(audio);
}

void inq_audio_reset_session(struct inq_audio *audio)
{
    if (!audio)
        return;

    if (audio->refill_mutex) {
        int16_t *discarded[ASYNC_SFX_MAX];
        struct audio_loop discarded_music = {0};
        struct audio_loop discarded_zone = {0};
        SDL_LockMutex(audio->refill_mutex);
        ++audio->sfx_session_gen;
        ++audio->music_want_gen;
        ++audio->zone_want_gen;
        audio->music_req_pending = false;
        audio->zone_req_pending = false;
        if (audio->music_done_ready)
            discarded_music = audio->music_done.loop;
        if (audio->zone_done_ready)
            discarded_zone = audio->zone_done.loop;
        audio->music_done_ready = false;
        audio->zone_done_ready = false;
        audio->sfx_req_count = 0u;
        audio->val_req_count = 0u;
        size_t count = audio->sfx_done_count;
        for (size_t i = 0u; i < count; ++i)
            discarded[i] = audio->sfx_done[i].samples;
        audio->sfx_done_count = 0u;
        audio->sfx_done_bytes = 0u;
        audio->sfx_wait_drain = false;
        SDL_UnlockMutex(audio->refill_mutex);
        free_loop(&discarded_music);
        free_loop(&discarded_zone);
        for (size_t i = 0u; i < count; ++i)
            free(discarded[i]);
    }

    audio->music_want_name[0] = '\0';
    audio->music_want_clear_on_fail = false;
    audio->music_retry_ms = 0u;
    audio->zone_retry_ms = 0u;
    memset(audio->zone_attempt_gen, 0, sizeof(audio->zone_attempt_gen));

    struct audio_clip *retired[INQ_AUDIO_MAX_VOICES];
    size_t retired_count = 0u;
    struct audio_loop old_zones[INQ_AUDIO_MAX_ZONE_LOOPS];

    lock_audio(audio);
    audio->declick_l = 0;
    audio->declick_r = 0;
    for (size_t i = 0u; i < INQ_AUDIO_MAX_VOICES; ++i) {
        if (audio->voices[i].clip)
            retired[retired_count++] = audio->voices[i].clip;
        audio->voices[i] = (struct audio_voice){0};
    }
    struct audio_loop old_music = audio->music;
    struct audio_loop old_retiring_music = audio->retiring_music;
    audio->retiring_music = (struct audio_loop){0};
    audio->retiring_music_done = false;
    audio->music_fade_frame = 0u;
    audio->music_fade_in = false;
    audio->music_fade_out = false;
    if (old_music.decoding && old_music.ogg)
        audio->retiring_music_bytes += inq_audio_ogg_mem_bytes(old_music.ogg);
    if (old_retiring_music.decoding && old_retiring_music.ogg)
        audio->retiring_music_bytes += inq_audio_ogg_mem_bytes(old_retiring_music.ogg);
    audio->music = (struct audio_loop){0};
    memcpy(old_zones, audio->zone_loops, sizeof(old_zones));
    for (size_t i = 0u; i < INQ_AUDIO_MAX_ZONE_LOOPS; ++i) {
        if (old_zones[i].decoding && old_zones[i].ogg)
            audio->retiring_zone_bytes += inq_audio_ogg_mem_bytes(old_zones[i].ogg);
        audio->zone_loops[i] = (struct audio_loop){0};
    }
    ++audio->loop_gen;
    audio->zone_budget_blocked = false;
    audio->zone_budget_gen = 0u;
    audio->music_failed_name[0] = '\0';
    unlock_audio(audio);

    for (size_t i = 0u; i < retired_count; ++i)
        drop_clip_ref(audio, retired[i]);
    if (old_music.decoding)
        old_music.ogg = NULL;
    free_loop(&old_music);
    if (old_retiring_music.decoding)
        old_retiring_music.ogg = NULL;
    free_loop(&old_retiring_music);
    for (size_t i = 0u; i < INQ_AUDIO_MAX_ZONE_LOOPS; ++i) {
        if (old_zones[i].decoding)
            old_zones[i].ogg = NULL;
        free_loop(&old_zones[i]);
    }

    audio->primary_zone = (struct audio_zone_state){.zone_gen = ++audio->next_zone_gen};
    audio->overlay_zone = (struct audio_zone_state){.zone_gen = ++audio->next_zone_gen};
    audio->in_combat = false;
    audio->combat_track = 0u;
    audio->combat_exit_ms = 0u;
    audio->combat_exit_track[0] = '\0';
    audio->zone_loops_dirty = true;
    audio->zone_loops_ok = true;
    sync_device_pause(audio);
}

bool inq_audio_play_music(struct inq_audio *audio, const char *track_name)
{
    return audio && track_name &&
           set_loop(audio, &audio->music, track_name, "audio/music/", true, false, 100u);
}

void inq_audio_stop_music(struct inq_audio *audio)
{
    if (!audio)
        return;
    (void)inq_audio_play_music(audio, "");
    struct audio_loop old_retiring = {0};
    lock_audio(audio);
    old_retiring = audio->retiring_music;
    audio->retiring_music = (struct audio_loop){0};
    audio->retiring_music_done = false;
    audio->music_fade_frame = 0u;
    audio->music_fade_in = false;
    audio->music_fade_out = false;
    audio->combat_exit_ms = 0u;
    audio->combat_exit_track[0] = '\0';
    if (old_retiring.decoding && old_retiring.ogg)
        audio->retiring_music_bytes += inq_audio_ogg_mem_bytes(old_retiring.ogg);
    unlock_audio(audio);
    if (old_retiring.decoding)
        old_retiring.ogg = NULL;
    free_loop(&old_retiring);
}

static bool sfx_playback_muted(struct inq_audio *audio, uint8_t volume_pct,
                               enum inq_audio_category cat)
{
    enum inq_audio_category eff_cat =
        (unsigned)cat < INQ_AUDIO_CAT_COUNT ? cat : INQ_AUDIO_CAT_OTHER;
    if (volume_pct == 0u)
        return true;
    lock_audio(audio);
    bool muted = audio->master_vol == 0u || audio->sfx_vol == 0u ||
                 audio->cat_vol[eff_cat] == 0u;
    unlock_audio(audio);
    return muted;
}

static int8_t clamp_pan(int8_t pan)
{
    return pan < -100 ? -100 : pan > 100 ? 100 : pan;
}

static bool start_voice(struct inq_audio *audio, struct audio_clip *clip, uint8_t volume,
                        enum inq_audio_category cat, int8_t pan)
{
    enum inq_audio_category eff_cat = (unsigned)cat < INQ_AUDIO_CAT_COUNT ? cat : INQ_AUDIO_CAT_OTHER;
    if (volume == 0u)
        return true;
    reclaim_finished_voices(audio);
    lock_audio(audio);
    if (audio->master_vol == 0u || audio->sfx_vol == 0u || audio->cat_vol[eff_cat] == 0u) {
        unlock_audio(audio);
        return true;
    }
    struct audio_voice *selected = &audio->voices[0];
    unsigned selected_tier = 3u;
    for (size_t i = 0u; i < INQ_AUDIO_MAX_VOICES; ++i) {
        struct audio_voice *v = &audio->voices[i];
        if (!v->clip) {
            selected = v;
            break;
        }
        unsigned tier = 0u;
        if (v->active) {
            enum inq_audio_category v_cat =
                (unsigned)v->cat < INQ_AUDIO_CAT_COUNT ? v->cat : INQ_AUDIO_CAT_OTHER;
            tier = audio->cat_vol[v_cat] == 0u ? 1u : 2u;
        }
        if (tier < selected_tier || (tier == selected_tier && v->seq < selected->seq)) {
            selected = v;
            selected_tier = tier;
        }
    }
    struct audio_clip *displaced = selected->clip;
    if (selected->active && displaced && selected->offset > 0u &&
        selected->offset < displaced->pcm.frame_count) {
        size_t last = selected->offset < displaced->pcm.frame_count ? selected->offset : displaced->pcm.frame_count - 1u;
        int64_t gain = (int64_t)audio->master_vol * audio->sfx_vol *
                       audio->cat_vol[(unsigned)selected->cat < INQ_AUDIO_CAT_COUNT ? selected->cat : INQ_AUDIO_CAT_OTHER] *
                       selected->volume;
        int64_t left = ((int64_t)displaced->pcm.samples[last * 2u] * gain) / 100000000LL;
        int64_t right = ((int64_t)displaced->pcm.samples[last * 2u + 1u] * gain) / 100000000LL;
        int64_t sum_l = (int64_t)audio->declick_l + left;
        int64_t sum_r = (int64_t)audio->declick_r + right;
        if (sum_l > 65536) sum_l = 65536; else if (sum_l < -65536) sum_l = -65536;
        if (sum_r > 65536) sum_r = 65536; else if (sum_r < -65536) sum_r = -65536;
        audio->declick_l = (int32_t)sum_l;
        audio->declick_r = (int32_t)sum_r;
    }
    ++clip->refcount;
    *selected = (struct audio_voice){
        .clip = clip, .seq = ++audio->voice_seq,
        .volume = (uint8_t)clamp_volume(volume),
        .pan = clamp_pan(pan),
        .cat = eff_cat,
        .active = true
    };
    unlock_audio(audio);
    drop_clip_ref(audio, displaced);
    sync_device_pause(audio);

    return true;
}

static struct audio_clip *find_cached_clip(struct inq_audio *audio, const char *vpath)
{
    for (struct audio_clip *clip = audio->cache; clip; clip = clip->next) {
        if (same_name(clip->vpath, vpath))
            return clip;
    }
    return NULL;
}

static struct resolved_sfx_entry *find_resolved_sfx(struct inq_audio *audio,
                                                   bool env_first, const char *name)
{
    for (size_t i = 0u; i < audio->resolved_sfx_count; ++i) {
        struct resolved_sfx_entry *entry = &audio->resolved_sfx[i];
        if (entry->env_first == env_first && same_name(entry->name, name))
            return entry;
    }
    return NULL;
}

static void drain_async_sfx(struct inq_audio *audio)
{
    if (!audio->refill_mutex)
        return;

    struct async_sfx_done ready[ASYNC_SFX_MAX];
    SDL_LockMutex(audio->refill_mutex);
    size_t count = audio->sfx_done_count;
    memcpy(ready, audio->sfx_done, count * sizeof(ready[0]));
    uint64_t cur_gen = audio->sfx_session_gen;
    bool wake = (count == ASYNC_SFX_MAX && audio->sfx_req_count > 0u) ||
                (audio->sfx_wait_drain &&
                 (audio->sfx_req_count > 0u || audio->val_req_count > 0u));
    audio->sfx_wait_drain = false;
    audio->sfx_done_count = 0u;
    audio->sfx_done_bytes = 0u;
    SDL_UnlockMutex(audio->refill_mutex);
    if (wake)
        signal_refill_worker(audio);

    for (size_t i = 0u; i < count; ++i) {
        if (ready[i].session_gen != cur_gen) {
            free(ready[i].samples);
            continue;
        }

        struct audio_zone_state *zstate = NULL;
        if (ready[i].oneshot_slot == 1u)
            zstate = &audio->primary_zone;
        else if (ready[i].oneshot_slot == 2u)
            zstate = &audio->overlay_zone;
        size_t idx = ready[i].oneshot_idx;
        if (zstate && (!zstate->zone || zstate->zone_gen != ready[i].oneshot_zone_gen ||
                       idx >= zstate->zone->sound_count || idx >= INQ_AUDIO_MAX_ZONE_SOUNDS))
            zstate = NULL;
        if (zstate)
            zstate->oneshot_inflight[idx] = false;

        if (!ready[i].loaded) {
            if (zstate) {
                if (ready[i].permanent) {
                    zstate->oneshot_pending[idx] = false;
                    zstate->sound_failed[idx] = true;
                } else {
                    zstate->oneshot_retry_ms[idx] = 500u;
                }
            }
            free(ready[i].samples);
            continue;
        }

        if (ready[i].named && ready[i].cache_resolution) {
            struct resolved_sfx_entry *entry = find_resolved_sfx(audio, ready[i].env_first,
                                                                ready[i].req_key);
            if (!entry) {
                entry = &audio->resolved_sfx[audio->resolved_sfx_next];
                audio->resolved_sfx_next = (audio->resolved_sfx_next + 1u) % RESOLVED_SFX_MAX;
                if (audio->resolved_sfx_count < RESOLVED_SFX_MAX)
                    ++audio->resolved_sfx_count;
                entry->env_first = ready[i].env_first;
                memcpy(entry->name, ready[i].req_key, strlen(ready[i].req_key) + 1u);
            }
            memcpy(entry->vpath, ready[i].vpath, strlen(ready[i].vpath) + 1u);
        }

        bool delivered = false;
        bool muted = sfx_playback_muted(audio, ready[i].volume_pct, ready[i].cat);
        bool deferred_muted = zstate && ready[i].volume_pct > 0u && muted;
        if (muted) {
            free(ready[i].samples);
            if (zstate && !deferred_muted)
                zstate->oneshot_pending[idx] = false;
            continue;
        }
        struct audio_clip *cached = find_cached_clip(audio, ready[i].vpath);
        if (cached) {
            cached->use_seq = ++audio->use_seq;
            (void)start_voice(audio, cached, ready[i].volume_pct, ready[i].cat, ready[i].pan);
            delivered = true;
        } else {
            struct audio_clip *clip = calloc(1u, sizeof(*clip));
            size_t bytes = ready[i].frame_count * FRAME_BYTES;
            int16_t *samples = clip ? sfx_pool_alloc(audio, bytes) : NULL;
            if (samples) {
                memcpy(samples, ready[i].samples, bytes);
                clip->pcm.samples = samples;
                clip->pcm.frame_count = ready[i].frame_count;
                memcpy(clip->vpath, ready[i].vpath, strlen(ready[i].vpath) + 1u);
                clip->bytes = bytes;
                clip->pooled = true;
                clip->refcount = 1u;
                cache_clip(audio, clip);
                (void)start_voice(audio, clip, ready[i].volume_pct, ready[i].cat, ready[i].pan);
                delivered = true;
                drop_clip_ref(audio, clip);
            } else {
                free(clip);
            }
        }
        free(ready[i].samples);
        if (zstate) {
            if (delivered)
                zstate->oneshot_pending[idx] = false;
            else
                zstate->oneshot_retry_ms[idx] = 500u;
        }
    }
}

static bool sfx_key_in_ring(struct inq_audio *audio, bool validated_ring,
                            bool named, bool env_first, const char *key)
{
    if (!key || strlen(key) >= 256u)
        return false;
    char ring_key[264];
    format_sfx_key(ring_key, named, env_first, key);
    if (audio->refill_mutex)
        SDL_LockMutex(audio->refill_mutex);
    char (*keys)[264] = validated_ring ? audio->validated_sfx_keys : audio->failed_sfx_keys;
    size_t count = validated_ring ? audio->validated_sfx_count : audio->failed_sfx_count;
    bool found = sfx_key_in_ring_locked((const char (*)[264])keys, count, ring_key);
    if (audio->refill_mutex)
        SDL_UnlockMutex(audio->refill_mutex);
    return found;
}

static void record_sfx_key(struct inq_audio *audio, bool validated_ring,
                           bool named, bool env_first, const char *key)
{
    char ring_key[264];
    format_sfx_key(ring_key, named, env_first, key);
    if (audio->refill_mutex)
        SDL_LockMutex(audio->refill_mutex);
    if (validated_ring)
        record_sfx_key_ring_locked(audio->validated_sfx_keys, &audio->validated_sfx_count,
                                   &audio->validated_sfx_next, ring_key);
    else
        record_sfx_key_ring_locked(audio->failed_sfx_keys, &audio->failed_sfx_count,
                                   &audio->failed_sfx_next, ring_key);
    if (audio->refill_mutex)
        SDL_UnlockMutex(audio->refill_mutex);
}

static bool queue_async_sfx(struct inq_audio *audio, const char *key, bool named,
                            bool env_first, uint8_t volume_pct, enum inq_audio_category cat,
                            int8_t pan, bool *out_permanent,
                            uint8_t oneshot_slot, uint8_t oneshot_idx,
                            uint64_t oneshot_zone_gen, bool *out_queued, bool validate_only)
{
    if (out_queued)
        *out_queued = false;
    if (out_permanent)
        *out_permanent = true;
    if (!audio->refill_mutex || !key || strlen(key) >= 256u)
        return false;

    char ring_key[264];
    format_sfx_key(ring_key, named, env_first, key);
    SDL_LockMutex(audio->refill_mutex);
    if (sfx_key_in_ring_locked((const char (*)[264])audio->failed_sfx_keys,
                               audio->failed_sfx_count, ring_key)) {
        SDL_UnlockMutex(audio->refill_mutex);
        return false;
    }
    struct async_sfx_req *req;
    if (validate_only) {
        if (sfx_key_in_ring_locked((const char (*)[264])audio->validated_sfx_keys,
                                   audio->validated_sfx_count, ring_key)) {
            SDL_UnlockMutex(audio->refill_mutex);
            return true;
        }
        for (size_t i = 0u; i < audio->val_req_count; ++i) {
            const struct async_sfx_req *pending = &audio->val_reqs[i];
            if (pending->named == named && pending->env_first == env_first &&
                same_name(pending->key, key)) {
                SDL_UnlockMutex(audio->refill_mutex);
                return true;
            }
        }
        if (audio->val_req_count == ASYNC_SFX_MAX) {
            SDL_UnlockMutex(audio->refill_mutex);
            return true;
        }
        req = &audio->val_reqs[audio->val_req_count++];
    } else {
        if (audio->sfx_req_count == ASYNC_SFX_MAX) {
            SDL_UnlockMutex(audio->refill_mutex);
            if (out_permanent)
                *out_permanent = false;
            return false;
        }
        req = &audio->sfx_reqs[audio->sfx_req_count++];
    }

    memcpy(req->key, key, strlen(key) + 1u);
    req->named = named;
    req->env_first = env_first;
    req->volume_pct = volume_pct;
    req->pan = clamp_pan(pan);
    req->cat = cat;
    req->session_gen = audio->sfx_session_gen;
    req->oneshot_slot = oneshot_slot;
    req->oneshot_idx = oneshot_idx;
    req->oneshot_zone_gen = oneshot_zone_gen;
    if (out_queued)
        *out_queued = true;
    SDL_UnlockMutex(audio->refill_mutex);
    signal_refill_worker(audio);
    return true;
}

static bool validate_sfx_asset(struct inq_audio *audio, const char *path, bool *out_permanent)
{
    if (out_permanent)
        *out_permanent = true;
    bool ogg = is_ogg_path(path);
    if (ogg && !inq_audio_ogg_supported())
        return false;

    uint8_t *buf;
    size_t len;
    enum asset_read_status status = read_asset_status_vfs(audio->vfs, path, &buf, &len);
    if (status != ASSET_OK) {
        if (out_permanent)
            *out_permanent = (status == ASSET_PERMANENT_FAIL);
        return false;
    }

    if (ogg) {
        int16_t *decoded = NULL;
        size_t frames = 0u;
        bool permanent = true;
        bool ok = decode_ogg_pcm_raw(&buf, len, NULL, INQ_AUDIO_MAX_DECODED_PCM_BYTES / FRAME_BYTES,
                                     NULL, NULL, &decoded, &frames, &permanent);
        /* decode_ogg_pcm_raw takes ownership of buf and frees it. */
        if (!ok) {
            if (out_permanent)
                *out_permanent = permanent;
            return false;
        }
        free(decoded);
        return true;
    }

    size_t pcm_bytes;
    if (inq_audio_wav_decoded_bytes(buf, len, &pcm_bytes) != INQ_AUDIO_LOAD_OK ||
        pcm_bytes > INQ_AUDIO_MAX_DECODED_PCM_BYTES) {
        free(buf);
        return false;
    }
    struct inq_audio_pcm pcm = {0};
    enum inq_audio_load_err err = inq_audio_decode_wav_ex(buf, len, &pcm);
    free(buf);
    if (err != INQ_AUDIO_LOAD_OK) {
        if (out_permanent)
            *out_permanent = (err == INQ_AUDIO_LOAD_INVALID);
        return false;
    }
    bool ok = pcm.frame_count > 0u && pcm.frame_count <= INQ_AUDIO_MAX_DECODED_PCM_BYTES / FRAME_BYTES;
    inq_audio_pcm_free(&pcm);
    return ok;
}

static bool play_sfx_path_ex(struct inq_audio *audio, const char *vpath,
                             uint8_t volume_pct, enum inq_audio_category cat,
                             int8_t pan, bool *out_permanent)
{
    if (out_permanent)
        *out_permanent = true;

    char path[sizeof(((struct audio_clip *)0)->vpath)];
    if (!audio || !audio->vfs ||
        inq_vfs_normalize_path(vpath, path, sizeof(path)) != INQ_VFS_OK)
        return false;

    drain_async_sfx(audio);
    bool muted = sfx_playback_muted(audio, volume_pct, cat);
    struct audio_clip *cached = find_cached_clip(audio, path);
    if (cached) {
        if (muted)
            return true;
        cached->use_seq = ++audio->use_seq;
        return start_voice(audio, cached, volume_pct, cat, pan);
    }
    bool use_worker = audio->refill_thread && audio->worker_vfs;
    if (muted) {
        /* Avoid synchronous full decode on the interactive thread when a worker is available;
         * fast-fail missing or known-bad assets in memory and validate uncached muted cues once
         * off-thread without caching PCM or starting voices. */
        if (sfx_key_in_ring(audio, false, false, false, path))
            return false;
        if (sfx_key_in_ring(audio, true, false, false, path))
            return true;
        if (!use_worker) {
            bool permanent = true;
            bool ok = validate_sfx_asset(audio, path, &permanent);
            if (ok) {
                record_sfx_key(audio, true, false, false, path);
                return true;
            }
            if (permanent)
                record_sfx_key(audio, false, false, false, path);
            if (out_permanent)
                *out_permanent = permanent;
            return false;
        }
        if (is_ogg_path(path) && !inq_audio_ogg_supported())
            return false;
        enum asset_read_status status = stat_audio_asset(audio->vfs, path);
        if (status != ASSET_OK) {
            if (out_permanent)
                *out_permanent = (status == ASSET_PERMANENT_FAIL);
            return false;
        }
        return queue_async_sfx(audio, path, false, false, 0u, cat, pan, out_permanent,
                               0u, 0u, 0u, NULL, true);
    }
    if (use_worker)
        return queue_async_sfx(audio, path, false, false, volume_pct, cat, pan, out_permanent,
                               0u, 0u, 0u, NULL, false);

    struct audio_clip *clip = calloc(1u, sizeof(*clip));
    if (!clip) {
        if (out_permanent)
            *out_permanent = false;
        return false;
    }
    clip->refcount = 1u;
    bool permanent;
    bool loaded = is_ogg_path(path)
                  ? load_ogg_pcm(audio, path, &clip->pcm, &clip->pooled, &permanent)
                  : load_wav(audio, path, &clip->pcm, &clip->pooled, &permanent);
    if (!loaded) {
        if (out_permanent)
            *out_permanent = permanent;
        drop_clip_ref(audio, clip);
        return false;
    }

    memcpy(clip->vpath, path, strlen(path) + 1u);
    clip->bytes = clip->pcm.frame_count * FRAME_BYTES;
    if (clip->bytes > INQ_AUDIO_MAX_DECODED_PCM_BYTES) {
        drop_clip_ref(audio, clip);
        return false;
    }
    cache_clip(audio, clip);
    bool started = start_voice(audio, clip, volume_pct, cat, pan);
    drop_clip_ref(audio, clip);
    return started;
}

bool inq_audio_play_sfx_path_cat(struct inq_audio *audio, const char *vpath,
                                 uint8_t volume_pct, enum inq_audio_category cat)
{
    return inq_audio_play_sfx_path_cat_pan(audio, vpath, volume_pct, cat, 0);
}

bool inq_audio_play_sfx_path_cat_pan(struct inq_audio *audio, const char *vpath,
                                    uint8_t volume_pct, enum inq_audio_category cat, int8_t pan)
{
    return play_sfx_path_ex(audio, vpath, volume_pct, cat, pan, NULL);
}

bool inq_audio_play_sfx_path(struct inq_audio *audio, const char *vpath, uint8_t volume_pct)
{
    return inq_audio_play_sfx_path_cat(audio, vpath, volume_pct, INQ_AUDIO_CAT_OTHER);
}

bool inq_audio_play_sfx_spatial(struct inq_audio *audio, const char *path, float pan,
                                float gain_scale)
{
    if (!isfinite(pan))
        pan = 0.0f;
    if (!isfinite(gain_scale))
        gain_scale = 0.0f;
    if (pan < -1.0f)
        pan = -1.0f;
    else if (pan > 1.0f)
        pan = 1.0f;
    if (gain_scale < 0.0f)
        gain_scale = 0.0f;
    else if (gain_scale > 1.0f)
        gain_scale = 1.0f;
    int8_t pan_pct = (int8_t)(pan * 100.0f);
    uint8_t volume_pct = (uint8_t)(gain_scale * 100.0f);
    return audio && path && play_sfx_path_ex(audio, path, volume_pct,
                                             INQ_AUDIO_CAT_OTHER, pan_pct, NULL);
}

static bool play_named_sfx_in_dirs_ex(struct inq_audio *audio, const char *short_name,
                                      uint8_t volume_pct, enum inq_audio_category cat,
                                      int8_t pan, bool env_first, bool *out_permanent,
                                      uint8_t oneshot_slot, uint8_t oneshot_idx,
                                      uint64_t oneshot_zone_gen, bool *out_queued)
{
    if (out_queued)
        *out_queued = false;
    if (out_permanent)
        *out_permanent = true;
    if (!audio || !audio->vfs || !short_name || !*short_name)
        return false;

    drain_async_sfx(audio);
    bool muted = sfx_playback_muted(audio, volume_pct, cat);
    bool use_worker = audio->refill_thread && audio->worker_vfs;
    if (use_worker) {
        if (muted) {
            if (sfx_key_in_ring(audio, false, true, env_first, short_name))
                return false;
            if (sfx_key_in_ring(audio, true, true, env_first, short_name))
                return true;
        }
        const struct resolved_sfx_entry *entry = find_resolved_sfx(audio, env_first,
                                                                  short_name);
        if (entry) {
            struct audio_clip *cached = find_cached_clip(audio, entry->vpath);
            if (muted) {
                if (cached || sfx_key_in_ring(audio, true, false, false, entry->vpath))
                    return true;
                return play_sfx_path_ex(audio, entry->vpath, volume_pct, cat, pan, out_permanent);
            }
            if (cached) {
                cached->use_seq = ++audio->use_seq;
                return start_voice(audio, cached, volume_pct, cat, pan);
            }
            return queue_async_sfx(audio, entry->vpath, false, false, volume_pct, cat,
                                   pan, out_permanent, oneshot_slot, oneshot_idx,
                                   oneshot_zone_gen, out_queued, false);
        }
        if (!muted)
            return queue_async_sfx(audio, short_name, true, env_first, volume_pct, cat,
                                   pan, out_permanent, oneshot_slot, oneshot_idx,
                                   oneshot_zone_gen, out_queued, false);
    }
    const char *const *dirs = sfx_dirs[env_first];
    const char *suffixes[2];
    size_t suffix_count = named_sfx_suffixes(short_name, suffixes);
    char path[256];
    bool saw_transient = false;
    for (size_t i = 0u; i < sizeof(sfx_dirs[0]) / sizeof(sfx_dirs[0][0]); ++i) {
        for (size_t j = 0u; j < suffix_count; ++j) {
            if (!named_sfx_path(path, dirs[i], short_name, suffixes[j]))
                continue;
            if (use_worker) {
                if (sfx_key_in_ring(audio, false, false, false, path) ||
                    (is_ogg_path(path) && !inq_audio_ogg_supported()))
                    continue;
                enum asset_read_status status = stat_audio_asset(audio->vfs, path);
                if (status == ASSET_OK)
                    return queue_async_sfx(audio, short_name, true, env_first, 0u, cat,
                                           pan, out_permanent, 0u, 0u, 0u, NULL, true);
                if (status == ASSET_TRANSIENT_FAIL)
                    saw_transient = true;
                continue;
            }
            bool permanent;
            if (play_sfx_path_ex(audio, path, volume_pct, cat, pan, &permanent))
                return true;
            if (!permanent)
                saw_transient = true;
        }
    }
    if (out_permanent)
        *out_permanent = !saw_transient;
    return false;
}

bool inq_audio_play_named_sfx_cat(struct inq_audio *audio, const char *short_name,
                                  uint8_t volume_pct, enum inq_audio_category cat)
{
    return inq_audio_play_named_sfx_cat_pan(audio, short_name, volume_pct, cat, 0);
}

bool inq_audio_play_named_sfx_cat_pan(struct inq_audio *audio, const char *short_name,
                                     uint8_t volume_pct, enum inq_audio_category cat, int8_t pan)
{
    return play_named_sfx_in_dirs_ex(audio, short_name, volume_pct, cat, pan, false, NULL,
                                     0u, 0u, 0u, NULL);
}

bool inq_audio_play_named_sfx(struct inq_audio *audio, const char *short_name,
                              uint8_t volume_pct)
{
    return inq_audio_play_named_sfx_cat(audio, short_name, volume_pct, INQ_AUDIO_CAT_OTHER);
}

bool inq_audio_play_pcm_copy(struct inq_audio *audio, const struct inq_audio_pcm *pcm,
                             uint8_t volume_pct)
{
    if (!audio || !pcm || !pcm->samples || pcm->frame_count == 0u ||
        pcm->frame_count > INQ_AUDIO_MAX_DECODED_PCM_BYTES / FRAME_BYTES)
        return false;
    if (sfx_playback_muted(audio, volume_pct, INQ_AUDIO_CAT_OTHER))
        return true;

    size_t bytes = pcm->frame_count * FRAME_BYTES;
    struct audio_clip *clip = calloc(1u, sizeof(*clip));
    if (!clip)
        return false;

    int16_t *samples = sfx_pool_alloc(audio, bytes);
    if (!samples) {
        free(clip);
        return false;
    }

    memcpy(samples, pcm->samples, bytes);
    clip->pcm.samples = samples;
    clip->pcm.frame_count = pcm->frame_count;
    clip->bytes = bytes;
    clip->pooled = true;
    clip->refcount = 1u;
    bool started = start_voice(audio, clip, volume_pct, INQ_AUDIO_CAT_OTHER, 0);
    drop_clip_ref(audio, clip);
    return started;
}

static bool active_at_hour(const struct inq_ambient_sound *sound, uint8_t hour)
{
    unsigned int from = sound->from_hour;
    unsigned int to = sound->to_hour;
    if (from == 255u || to == 255u || from == to)
        return true;
    if (from < to)
        return from <= hour && hour < to;
    return from <= hour || hour < to;
}

static int keep_active_zone_loop(struct inq_audio *audio,
                                 const struct inq_ambient_sound *sound,
                                 bool from_overlay, bool *slot_kept)
{
    for (size_t s = 0u; s < INQ_AUDIO_MAX_ZONE_LOOPS; ++s) {
        if (slot_kept[s])
            continue;
        struct audio_loop *slot = &audio->zone_loops[s];
        lock_audio(audio);
        bool matches = same_name(slot->name, sound->name) &&
                       slot->loop_kind == sound->loop && loop_active(slot);
        if (matches) {
            slot->volume = (uint8_t)clamp_volume(sound->volume);
            slot->from_overlay = from_overlay;
        }
        unlock_audio(audio);
        if (matches) {
            slot_kept[s] = true;
            return (int)s;
        }
    }
    return -1;
}

static bool zone_loop_unplayable(const struct inq_audio *audio, bool can_try_ogg,
                                 const char *directory, const char *name)
{
    bool ogg_failed = !can_try_ogg || zone_asset_failed(audio, true, directory, name);
    bool wav_failed = zone_asset_failed(audio, false, directory, name);
    return ogg_failed && wav_failed;
}

struct desired_loop {
    const struct inq_ambient_sound *sound;
    bool from_overlay;
};

static int find_last_kept_overlay_desired(const struct desired_loop *desired,
                                         const int *desired_slot, size_t desired_count)
{
    for (size_t d = desired_count; d > 0u;) {
        --d;
        if (desired[d].from_overlay && desired_slot[d] >= 0)
            return (int)d;
    }
    return -1;
}

static bool evict_kept_overlay_loop(struct inq_audio *audio,
                                    const struct desired_loop *desired,
                                    int *desired_slot, size_t desired_count,
                                    bool *slot_kept, const struct audio_loop *exclude_slot)
{
    for (size_t ov = desired_count; ov > 0u;) {
        --ov;
        if (!desired[ov].from_overlay || desired_slot[ov] < 0)
            continue;

        size_t s = (size_t)desired_slot[ov];
        if (&audio->zone_loops[s] == exclude_slot)
            continue;
        const struct audio_loop empty = {0};
        install_loop(audio, &audio->zone_loops[s], &empty);
        slot_kept[s] = false;
        desired_slot[ov] = -1;
        return true;
    }
    return false;
}

static size_t kept_overlay_loop_bytes(const struct inq_audio *audio,
                                      const struct desired_loop *desired,
                                      const int *desired_slot, size_t desired_count,
                                      const struct audio_loop *exclude_slot)
{
    size_t bytes = 0u;
    lock_audio(audio);
    for (size_t d = 0u; d < desired_count; ++d) {
        if (!desired[d].from_overlay || desired_slot[d] < 0)
            continue;
        const struct audio_loop *slot = &audio->zone_loops[desired_slot[d]];
        if (slot != exclude_slot)
            bytes += loop_retained_bytes(slot);
    }
    unlock_audio(audio);
    return bytes;
}

static bool load_desired_zone_loop(struct inq_audio *audio, const char *directory,
                                   const struct desired_loop *desired, int *desired_slot,
                                   size_t desired_count, bool *slot_kept, size_t d,
                                   bool try_ogg, bool try_wav,
                                   int replace_desired_idx, struct audio_loop *out,
                                   bool *transient, bool *budget_blocked, uint64_t *out_block_gen)
{
    const struct inq_ambient_sound *sound = desired[d].sound;
    int active_replace = replace_desired_idx;
    size_t retiring = 0u;
    size_t avail = zone_loop_budget_available_ex(audio, out_block_gen, &retiring);
    size_t needed_bytes;
    bool loaded = try_load_loop_into(audio, sound->name, directory, try_ogg, try_wav,
                                     sound->loop, sound->volume, out, transient, avail,
                                     budget_blocked, &needed_bytes);
    while ((!loaded || !loop_loaded(out)) && *budget_blocked && !*transient &&
           needed_bytes > 0u) {
        const struct audio_loop *rep = (active_replace >= 0 && desired_slot[active_replace] >= 0) ?
            &audio->zone_loops[desired_slot[active_replace]] : NULL;
        avail = zone_loop_budget_available_ex(audio, NULL, &retiring);
        if (avail < needed_bytes && needed_bytes <= avail + retiring)
            break;
        size_t rep_bytes = slot_retained_bytes_locked(audio, rep);
        size_t ov_bytes = !desired[d].from_overlay ?
            kept_overlay_loop_bytes(audio, desired, desired_slot, desired_count, rep) : 0u;
        if (needed_bytes > avail + rep_bytes + ov_bytes)
            break;

        if (!desired[d].from_overlay) {
            while (avail < needed_bytes && needed_bytes > avail + retiring &&
                   evict_kept_overlay_loop(audio, desired, desired_slot, desired_count, slot_kept,
                                           rep))
                avail = zone_loop_budget_available_ex(audio, NULL, &retiring);
        }
        if (avail < needed_bytes && needed_bytes <= avail + retiring)
            break;
        if (avail < needed_bytes && rep != NULL) {
            size_t rs = (size_t)desired_slot[active_replace];
            const struct audio_loop empty = {0};
            install_loop(audio, &audio->zone_loops[rs], &empty);
            slot_kept[rs] = false;
            desired_slot[active_replace] = -1;
            active_replace = -1;
            avail = zone_loop_budget_available_ex(audio, NULL, &retiring);
        }
        if (avail < needed_bytes)
            break;

        free_loop(out);
        avail = zone_loop_budget_available_ex(audio, out_block_gen, &retiring);
        loaded = try_load_loop_into(audio, sound->name, directory, try_ogg, try_wav,
                                    sound->loop, sound->volume, out, transient, avail,
                                    budget_blocked, &needed_bytes);
    }
    return loaded;
}

static size_t match_zone_loops(struct inq_audio *audio, struct desired_loop *desired,
                               int *desired_slot, bool *slot_kept, bool *all_ok)
{
    for (size_t d = 0u; d < 2u * INQ_AUDIO_MAX_ZONE_SOUNDS; ++d)
        desired_slot[d] = -1;
    size_t desired_count = 0u;
    const struct inq_ambient_zone *const zones[] = {
        audio->primary_zone.zone, audio->overlay_zone.zone
    };

    for (size_t z = 0u; z < sizeof(zones) / sizeof(zones[0]); ++z) {
        const struct inq_ambient_zone *zone = zones[z];
        if (!zone)
            continue;
        for (size_t i = 0u; i < zone->sound_count; ++i) {
            const struct inq_ambient_sound *sound = &zone->sounds[i];
            if (sound->loop == INQ_AMB_LOOP_NONE || !active_at_hour(sound, audio->hour))
                continue;

            size_t d = 0u;
            for (; d < desired_count; ++d) {
                if (desired[d].sound->loop == sound->loop &&
                    same_name(desired[d].sound->name, sound->name))
                    break;
            }
            if (d < desired_count)
                continue;
            if (desired_count == 2u * INQ_AUDIO_MAX_ZONE_SOUNDS) {
                *all_ok = false;
                continue;
            }
            desired[desired_count++] = (struct desired_loop){sound, z != 0u};
        }
    }

    for (size_t d = 0u; d < desired_count; ++d) {
        if (desired[d].from_overlay)
            continue;
        desired_slot[d] = keep_active_zone_loop(audio, desired[d].sound, false, slot_kept);
    }

    for (size_t d = 0u; d < desired_count; ++d) {
        if (!desired[d].from_overlay)
            continue;
        desired_slot[d] = keep_active_zone_loop(audio, desired[d].sound, true, slot_kept);
    }

    for (size_t s = 0u; s < INQ_AUDIO_MAX_ZONE_LOOPS; ++s) {
        if (slot_kept[s])
            continue;
        struct audio_loop *slot = &audio->zone_loops[s];
        lock_audio(audio);
        bool stale = loop_loaded(slot) || slot->name[0] != '\0';
        unlock_audio(audio);
        if (stale) {
            const struct audio_loop empty = {0};
            install_loop(audio, slot, &empty);
        }
    }
    return desired_count;
}

static void enqueue_zone_req(struct inq_audio *audio, const char *name,
                             const char *directory, enum inq_ambient_loop loop_kind,
                             uint8_t volume, bool try_ogg, bool try_wav, size_t max_bytes,
                             bool is_upgrade, bool released_wav, bool from_overlay,
                             int target_slot, int replace_ov, size_t desired_idx,
                             uint64_t gen_at_req)
{
    struct async_loop_req req = {
        .loop_kind = loop_kind, .volume = volume, .try_ogg = try_ogg, .try_wav = try_wav,
        .max_bytes = max_bytes, .is_upgrade = is_upgrade,
        .released_wav_for_upgrade = released_wav, .from_overlay = from_overlay,
        .target_slot = target_slot, .replace_ov = replace_ov, .slot_idx = desired_idx,
        .gen_at_req = gen_at_req,
    };
    (void)snprintf(req.name, sizeof(req.name), "%s", name);
    (void)snprintf(req.directory, sizeof(req.directory), "%s", directory);
    prepare_loop_request(audio, &req);
    SDL_LockMutex(audio->refill_mutex);
    req.session_gen = audio->sfx_session_gen;
    req.want_gen = audio->zone_want_gen;
    audio->zone_req = req;
    audio->zone_req_pending = true;
    SDL_UnlockMutex(audio->refill_mutex);
    signal_refill_worker(audio);
}

static void record_zone_budget_block(struct inq_audio *audio, size_t desired_idx,
                                     uint64_t attempt_gen)
{
    audio->zone_attempt_gen[desired_idx] = attempt_gen;
    if (!audio->zone_budget_blocked || audio->zone_budget_gen == 0u ||
        attempt_gen < audio->zone_budget_gen)
        audio->zone_budget_gen = attempt_gen;
    audio->zone_budget_blocked = true;
}

static void drain_zone_loop(struct inq_audio *audio, struct async_loop_done *done)
{
    const struct async_loop_req *req = &done->req;
    audio->zone_loops_dirty = true;
    size_t target_s = (size_t)req->target_slot;
    struct audio_loop *slot = &audio->zone_loops[target_s];
    bool loaded = done->loaded && loop_loaded(&done->loop);
    size_t needed = loaded ? loop_retained_bytes(&done->loop) : done->needed_bytes;
    uint64_t attempt_gen;
    size_t retiring;

    if (req->is_upgrade) {
        lock_audio(audio);
        bool same_slot = same_name(slot->name, req->name);
        bool valid = !slot->from_ogg &&
            (same_slot || (req->released_wav_for_upgrade && slot->name[0] == '\0'));
        unlock_audio(audio);
        if (!valid) {
            free_loop(&done->loop);
            return;
        }

        size_t avail = zone_loop_budget_available_ex(audio, &attempt_gen, &retiring);
        if (loaded && needed <= avail) {
            done->loop.from_overlay = req->from_overlay;
            install_loop(audio, slot, &done->loop);
            audio->zone_attempt_gen[req->slot_idx] = 0u;
            return;
        }
        free_loop(&done->loop);
        if (done->transient) {
            audio->zone_retry_ms = 500u;
            return;
        }
        if (req->released_wav_for_upgrade) {
            enqueue_zone_req(audio, req->name, req->directory, req->loop_kind, req->volume,
                             false, true, avail, false, false, req->from_overlay,
                             req->target_slot, -1, req->slot_idx, attempt_gen);
            return;
        }
        if ((loaded || done->budget_blocked) && needed > 0u) {
            size_t wav_bytes = slot_retained_bytes_locked(audio, slot);
            if (same_slot && needed > avail + retiring && needed <= avail + wav_bytes) {
                install_loop(audio, slot, &(const struct audio_loop){0});
                avail = zone_loop_budget_available_ex(audio, &attempt_gen, NULL);
                enqueue_zone_req(audio, req->name, req->directory, req->loop_kind, req->volume,
                                 true, false, avail, true, true, req->from_overlay,
                                 req->target_slot, -1, req->slot_idx, attempt_gen);
                return;
            }
            if (needed <= avail && avail > req->max_bytes) {
                enqueue_zone_req(audio, req->name, req->directory, req->loop_kind, req->volume,
                                 true, false, avail, true, false, req->from_overlay,
                                 req->target_slot, -1, req->slot_idx, attempt_gen);
                return;
            }
            record_zone_budget_block(audio, req->slot_idx, attempt_gen);
        }
        return;
    }

    struct desired_loop desired[2u * INQ_AUDIO_MAX_ZONE_SOUNDS];
    int desired_slot[2u * INQ_AUDIO_MAX_ZONE_SOUNDS];
    bool slot_kept[INQ_AUDIO_MAX_ZONE_LOOPS] = {0};
    bool all_ok = true;
    size_t desired_count = match_zone_loops(audio, desired, desired_slot, slot_kept, &all_ok);
    int replace_ov = req->replace_ov;
    bool replacing = replace_ov >= 0 && (size_t)replace_ov < desired_count &&
                     desired[replace_ov].from_overlay && desired_slot[replace_ov] == (int)target_s;
    size_t cur_d = 0u;
    while (cur_d < desired_count &&
           (desired[cur_d].sound->loop != req->loop_kind ||
            !same_name(desired[cur_d].sound->name, req->name)))
        ++cur_d;
    if ((slot_kept[target_s] && !replacing) || cur_d == desired_count ||
        desired_slot[cur_d] >= 0) {
        free_loop(&done->loop);
        return;
    }

    size_t avail = zone_loop_budget_available_ex(audio, &attempt_gen, &retiring);
    bool budget_limited = loaded || (done->budget_blocked && !done->transient);
    /* A WAV-only request for an OGG loop restores a released slot. */
    bool can_evict = !req->from_overlay && (req->try_ogg || req->loop_kind != INQ_AMB_LOOP_OGG);
    if (budget_limited && needed > avail + retiring) {
        const struct audio_loop *rep = replacing ? slot : NULL;
        size_t rep_bytes = slot_retained_bytes_locked(audio, rep);
        size_t ov_bytes = can_evict ?
            kept_overlay_loop_bytes(audio, desired, desired_slot, desired_count, rep) : 0u;
        if (needed <= avail + ov_bytes + rep_bytes) {
            while (can_evict && needed > avail + retiring &&
                   evict_kept_overlay_loop(audio, desired, desired_slot, desired_count,
                                           slot_kept, rep))
                avail = zone_loop_budget_available_ex(audio, &attempt_gen, &retiring);
            if (replacing && needed > avail + retiring) {
                install_loop(audio, slot, &(const struct audio_loop){0});
                replacing = false;
            }
        }
    }
    avail = zone_loop_budget_available_ex(audio, &attempt_gen, NULL);
    if (loaded && needed <= avail) {
        done->loop.from_overlay = req->from_overlay;
        install_loop(audio, slot, &done->loop);
        audio->zone_attempt_gen[req->slot_idx] = 0u;
        return;
    }
    free_loop(&done->loop);

    if (budget_limited && !done->transient && needed > 0u) {
        if (needed <= avail && avail > req->max_bytes) {
            enqueue_zone_req(audio, req->name, req->directory, req->loop_kind, req->volume,
                             req->try_ogg, req->try_wav, avail, false, false, req->from_overlay,
                             req->target_slot, replacing ? replace_ov : -1,
                             req->slot_idx, attempt_gen);
            return;
        }
        record_zone_budget_block(audio, req->slot_idx, attempt_gen);
        audio->zone_loops_ok = false;
    } else if (done->transient) {
        audio->zone_retry_ms = 500u;
    } else {
        audio->zone_loops_ok = false;
    }
}

static bool sync_zone_loops(struct inq_audio *audio)
{
    static const char directory[] = "audio/environment/";
    drain_async_loops(audio);
    bool use_worker = audio->refill_thread && audio->worker_vfs;
    lock_audio(audio);
    uint64_t start_gen = audio->loop_gen;
    bool budget_retry = audio->zone_budget_blocked && audio->zone_budget_gen != start_gen;
    unlock_audio(audio);
    if (!audio->zone_loops_dirty && !budget_retry)
        return audio->zone_loops_ok;

    struct desired_loop desired[2u * INQ_AUDIO_MAX_ZONE_SOUNDS];
    int desired_slot[2u * INQ_AUDIO_MAX_ZONE_SOUNDS];
    bool slot_kept[INQ_AUDIO_MAX_ZONE_LOOPS] = {0};
    bool any_transient = false;
    bool all_ok = true;
    size_t desired_count = match_zone_loops(audio, desired, desired_slot, slot_kept, &all_ok);
    bool ogg_supported = inq_audio_ogg_supported();
    if (use_worker) {
        SDL_LockMutex(audio->refill_mutex);
        bool busy = audio->zone_req_pending || audio->zone_worker_busy || audio->zone_done_ready;
        SDL_UnlockMutex(audio->refill_mutex);
        if (busy || audio->zone_retry_ms > 0u) {
            audio->zone_loops_dirty = true;
            return audio->zone_loops_ok;
        }
    } else if (audio->zone_retry_ms > 0u) {
        return audio->zone_loops_ok;
    }

    bool any_budget_blocked = false;
    uint64_t block_gen = 0u;
    if (use_worker) {
        lock_audio(audio);
        uint64_t cur_gen = audio->loop_gen;
        unlock_audio(audio);
        for (size_t d = 0u; d < desired_count; ++d) {
            const struct inq_ambient_sound *sound = desired[d].sound;
            if (desired_slot[d] < 0 || sound->loop != INQ_AMB_LOOP_OGG || !ogg_supported ||
                zone_asset_failed(audio, true, directory, sound->name))
                continue;

            struct audio_loop *slot = &audio->zone_loops[desired_slot[d]];
            lock_audio(audio);
            bool want_upgrade = loop_active(slot) && !slot->from_ogg;
            unlock_audio(audio);
            if (!want_upgrade)
                continue;
            if (audio->zone_attempt_gen[d] == cur_gen) {
                any_budget_blocked = true;
                block_gen = cur_gen;
                continue;
            }

            uint64_t attempt_gen;
            size_t avail = zone_loop_budget_available_ex(audio, &attempt_gen, NULL);
            enqueue_zone_req(audio, sound->name, directory, sound->loop, sound->volume,
                             true, false, avail, true, false, desired[d].from_overlay,
                             desired_slot[d], -1, d, attempt_gen);
            audio->zone_loops_dirty = true;
            return audio->zone_loops_ok;
        }

        for (size_t d = 0u; d < desired_count; ++d) {
            if (desired_slot[d] >= 0)
                continue;
            const struct inq_ambient_sound *sound = desired[d].sound;
            bool try_ogg = sound->loop == INQ_AMB_LOOP_OGG;
            if (zone_loop_unplayable(audio, try_ogg && ogg_supported, directory, sound->name)) {
                all_ok = false;
                continue;
            }

            size_t target_s = 0u;
            while (target_s < INQ_AUDIO_MAX_ZONE_LOOPS && slot_kept[target_s])
                ++target_s;
            int replace_ov = -1;
            if (target_s == INQ_AUDIO_MAX_ZONE_LOOPS) {
                if (!desired[d].from_overlay)
                    replace_ov = find_last_kept_overlay_desired(desired, desired_slot,
                                                               desired_count);
                if (replace_ov < 0) {
                    all_ok = false;
                    break;
                }
                target_s = (size_t)desired_slot[replace_ov];
            }
            if (audio->zone_attempt_gen[d] == cur_gen) {
                any_budget_blocked = true;
                block_gen = cur_gen;
                all_ok = false;
                continue;
            }

            uint64_t attempt_gen;
            size_t avail = zone_loop_budget_available_ex(audio, &attempt_gen, NULL);
            enqueue_zone_req(audio, sound->name, directory, sound->loop, sound->volume,
                             try_ogg, true, avail, false, false, desired[d].from_overlay,
                             (int)target_s, replace_ov, d, attempt_gen);
            audio->zone_loops_dirty = true;
            return audio->zone_loops_ok;
        }

        audio->zone_loops_ok = all_ok;
        audio->zone_loops_dirty = false;
        audio->zone_budget_blocked = any_budget_blocked;
        audio->zone_budget_gen = any_budget_blocked ? block_gen : 0u;
        return audio->zone_loops_ok;
    }

    for (size_t d = 0u; d < desired_count; ++d) {
        if (desired_slot[d] < 0)
            continue;
        const struct inq_ambient_sound *sound = desired[d].sound;
        bool can_upgrade = sound->loop == INQ_AMB_LOOP_OGG && ogg_supported &&
                           !zone_asset_failed(audio, true, directory, sound->name);
        if (!can_upgrade)
            continue;

        size_t orig_s = (size_t)desired_slot[d];
        struct audio_loop *slot = &audio->zone_loops[orig_s];
        lock_audio(audio);
        bool want_ogg_upgrade = loop_active(slot) && !slot->from_ogg;
        unlock_audio(audio);
        if (!want_ogg_upgrade)
            continue;

        struct audio_loop upgraded = {0};
        bool upgrade_transient = false;
        bool budget_blocked = false;
        uint64_t attempt_gen = 0u;
        size_t retiring = 0u;
        size_t avail = zone_loop_budget_available_ex(audio, &attempt_gen, &retiring);
        size_t needed_bytes = 0u;
        bool loaded = try_load_loop_into(audio, sound->name, directory, true, false,
                                         sound->loop, sound->volume, &upgraded, &upgrade_transient,
                                         avail, &budget_blocked, &needed_bytes);
        bool released_wav = false;
        if (!loaded && budget_blocked && !upgrade_transient && needed_bytes > 0u) {
            avail = zone_loop_budget_available_ex(audio, NULL, &retiring);
            size_t wav_bytes = slot_retained_bytes_locked(audio, slot);
            if (needed_bytes > avail + retiring && needed_bytes <= avail + wav_bytes) {
                const struct audio_loop empty = {0};
                install_loop(audio, slot, &empty);
                released_wav = true;
                avail = zone_loop_budget_available_ex(audio, &attempt_gen, NULL);
                free_loop(&upgraded);
                loaded = try_load_loop_into(audio, sound->name, directory, true, false,
                                            sound->loop, sound->volume, &upgraded,
                                            &upgrade_transient, avail, &budget_blocked, NULL);
            }
        }
        if (loaded && loop_loaded(&upgraded)) {
            upgraded.from_overlay = desired[d].from_overlay;
            install_loop(audio, slot, &upgraded);
        } else {
            free_loop(&upgraded);
            any_transient = any_transient || upgrade_transient;
            if (released_wav) {
                struct audio_loop restored = {0};
                bool restore_transient = false;
                bool restore_budget = false;
                bool restored_wav = try_load_loop_into(audio, sound->name, directory, false, true,
                                                       sound->loop, sound->volume, &restored,
                                                       &restore_transient,
                                                       zone_loop_budget_available(audio),
                                                       &restore_budget, NULL);
                if (restored_wav && loop_loaded(&restored)) {
                    restored.from_overlay = desired[d].from_overlay;
                    install_loop(audio, slot, &restored);
                } else {
                    free_loop(&restored);
                    slot_kept[orig_s] = false;
                    desired_slot[d] = -1;
                    any_transient = any_transient || restore_transient;
                    if (restore_budget && !any_budget_blocked) {
                        block_gen = attempt_gen;
                        any_budget_blocked = true;
                    }
                    if (!restore_transient)
                        all_ok = false;
                }
            }
        }
        if (budget_blocked && !any_budget_blocked) {
            block_gen = attempt_gen;
            any_budget_blocked = true;
        }
    }

    for (size_t d = 0u; d < desired_count; ++d) {
        if (desired_slot[d] >= 0)
            continue;

        const struct inq_ambient_sound *sound = desired[d].sound;
        bool try_ogg = sound->loop == INQ_AMB_LOOP_OGG;
        if (zone_loop_unplayable(audio, try_ogg && ogg_supported, directory, sound->name)) {
            all_ok = false;
            continue;
        }

        size_t s = 0u;
        while (s < INQ_AUDIO_MAX_ZONE_LOOPS && slot_kept[s])
            ++s;
        int replace_ov = -1;
        size_t target_s = s;
        if (s == INQ_AUDIO_MAX_ZONE_LOOPS) {
            if (desired[d].from_overlay) {
                all_ok = false;
                break;
            }
            replace_ov = find_last_kept_overlay_desired(desired, desired_slot, desired_count);
            if (replace_ov < 0) {
                all_ok = false;
                break;
            }
            target_s = (size_t)desired_slot[replace_ov];
        }

        struct audio_loop next;
        bool transient = false;
        bool budget_blocked = false;
        uint64_t attempt_gen = 0u;
        bool loaded = load_desired_zone_loop(audio, directory, desired, desired_slot,
                                             desired_count, slot_kept, d, try_ogg, true,
                                             replace_ov, &next, &transient, &budget_blocked,
                                             &attempt_gen);
        any_transient = any_transient || transient;
        if (loaded && loop_loaded(&next)) {
            if (replace_ov >= 0 && desired_slot[replace_ov] >= 0)
                desired_slot[replace_ov] = -1;
            next.from_overlay = desired[d].from_overlay;
            install_loop(audio, &audio->zone_loops[target_s], &next);
            slot_kept[target_s] = true;
            desired_slot[d] = (int)target_s;
        } else {
            free_loop(&next);
            all_ok = false;
        }
        if (budget_blocked && !any_budget_blocked) {
            block_gen = attempt_gen;
            any_budget_blocked = true;
        }
    }

    audio->zone_loops_ok = all_ok;
    audio->zone_loops_dirty = any_transient;
    audio->zone_budget_blocked = any_budget_blocked;
    audio->zone_budget_gen = any_budget_blocked ? block_gen : 0u;
    return audio->zone_loops_ok;
}

static bool is_oneshot(const struct inq_ambient_sound *sound)
{
    return sound->loop == INQ_AMB_LOOP_NONE && sound->repeat_ms == 0u;
}

static bool is_periodic(const struct inq_ambient_sound *sound, uint8_t hour)
{
    return sound->loop == INQ_AMB_LOOP_NONE && sound->repeat_ms > 0u &&
           active_at_hour(sound, hour);
}

static uint64_t repeat_delay(struct inq_audio *audio, const struct inq_ambient_sound *sound)
{
    uint64_t range = sound->reprange_ms;
    uint64_t offset = inq_rng_next_u64(&audio->rng) % (2u * range + 1u);
    uint64_t delay = (uint64_t)sound->repeat_ms + offset;
    return delay > range ? delay - range : 1u;
}

static void refresh_zone_timers(struct inq_audio *audio, struct audio_zone_state *state)
{
    if (!state->zone)
        return;

    for (size_t i = 0u; i < state->zone->sound_count; ++i) {
        const struct inq_ambient_sound *sound = &state->zone->sounds[i];
        if (state->sound_failed[i]) {
            state->countdown[i] = 0u;
            state->oneshot_pending[i] = false;
            continue;
        }
        if (!is_periodic(sound, audio->hour))
            state->countdown[i] = 0u;
        else if (state->countdown[i] == 0u)
            state->countdown[i] = repeat_delay(audio, sound);
    }
}

static void invalidate_zone_requests(struct inq_audio *audio)
{
    if (audio->refill_mutex)
        SDL_LockMutex(audio->refill_mutex);
    ++audio->zone_want_gen;
    audio->zone_req_pending = false;
    if (audio->refill_mutex)
        SDL_UnlockMutex(audio->refill_mutex);
    audio->zone_retry_ms = 0u;
    audio->zone_budget_blocked = false;
    audio->zone_budget_gen = 0u;
    memset(audio->zone_attempt_gen, 0, sizeof(audio->zone_attempt_gen));
    audio->zone_loops_dirty = true;
}

static void set_zone(struct inq_audio *audio, struct audio_zone_state *state,
                     const struct inq_ambient_zone *zone)
{
    if (state->zone == zone)
        return;

    *state = (struct audio_zone_state){.zone = zone};
    state->zone_gen = ++audio->next_zone_gen;
    invalidate_zone_requests(audio);
    if (zone != NULL) {
        for (size_t i = 0u; i < zone->sound_count; ++i)
            state->oneshot_pending[i] = is_oneshot(&zone->sounds[i]);
    }
    refresh_zone_timers(audio, state);
}

uint8_t inq_audio_hour(const struct inq_audio *audio)
{
    return audio ? audio->hour : 12u;
}

void inq_audio_set_hour(struct inq_audio *audio, uint8_t hour)
{
    if (!audio)
        return;
    for (size_t i = 0u; i < INQ_AUDIO_MAX_ZONE_LOOPS; ++i)
        reap_failed_stream(audio, &audio->zone_loops[i], true);

    uint8_t next_hour = (uint8_t)(hour % 24u);
    if (audio->hour == next_hour)
        return;

    audio->hour = next_hour;
    invalidate_zone_requests(audio);
    refresh_zone_timers(audio, &audio->primary_zone);
    refresh_zone_timers(audio, &audio->overlay_zone);
    (void)sync_zone_loops(audio);
}

bool inq_audio_has_zone(const struct inq_audio *audio, const char *zone_name)
{
    return audio != NULL && zone_name != NULL &&
           inq_ambient_db_find(&audio->ambient_db, zone_name) != NULL;
}

static bool sync_zones_impl(struct inq_audio *audio, bool update_hour, uint8_t hour,
                            const char *const *candidates, size_t candidate_count,
                            bool in_combat)
{
    if (!audio || (!candidates && candidate_count != 0u))
        return false;

    reap_failed_stream(audio, &audio->music, false);
    for (size_t i = 0u; i < INQ_AUDIO_MAX_ZONE_LOOPS; ++i)
        reap_failed_stream(audio, &audio->zone_loops[i], true);

    const struct inq_ambient_zone *primary = NULL;
    const struct inq_ambient_zone *overlay = NULL;
    for (size_t i = 0u; i < candidate_count && (!primary || !overlay); ++i) {
        const struct inq_ambient_zone *zone =
            inq_ambient_db_find(&audio->ambient_db, candidates[i]);
        if (zone) {
            if (zone->exclusive && !primary)
                primary = zone;
            if (!zone->exclusive && !overlay)
                overlay = zone;
        }
    }

    const struct inq_ambient_zone *prev_pri = audio->primary_zone.zone;
    const struct inq_ambient_zone *prev_ov = audio->overlay_zone.zone;
    uint8_t next_hour = (uint8_t)(hour % 24u);
    bool hour_changed = update_hour && audio->hour != next_hour;
    if (hour_changed) {
        audio->hour = next_hour;
        invalidate_zone_requests(audio);
    }

    set_zone(audio, &audio->primary_zone, primary);
    set_zone(audio, &audio->overlay_zone, overlay);
    if (hour_changed && audio->primary_zone.zone == prev_pri)
        refresh_zone_timers(audio, &audio->primary_zone);
    if (hour_changed && audio->overlay_zone.zone == prev_ov)
        refresh_zone_timers(audio, &audio->overlay_zone);

    static const char *const combat_music[] = {"boj1", "boj2", "boj3", "boj4", "boj5"};
    const char *track = "";
    if (primary && primary->music_normal[0] != '\0')
        track = primary->music_normal;
    else if (overlay && overlay->music_normal[0] != '\0')
        track = overlay->music_normal;
    bool was_combat = audio->in_combat;
    if (in_combat) {
        if (!was_combat)
            audio->combat_track = audio->combat_track % 5u + 1u;
        track = combat_music[audio->combat_track - 1u];
    }
    if (was_combat && !in_combat) {
        (void)snprintf(audio->combat_exit_track, sizeof(audio->combat_exit_track), "%s", track);
        audio->combat_exit_ms = 6000u;
        track = combat_music[audio->combat_track - 1u];
    } else if (in_combat) {
        audio->combat_exit_ms = 0u;
        audio->combat_exit_track[0] = '\0';
    } else if (audio->combat_exit_ms > 0u) {
        (void)snprintf(audio->combat_exit_track, sizeof(audio->combat_exit_track), "%s", track);
    }
    audio->in_combat = in_combat;
    bool effective_in_combat = in_combat || audio->combat_exit_ms > 0u;
    if (effective_in_combat)
        track = combat_music[audio->combat_track - 1u];
    bool music_ok = set_loop_ex(audio, &audio->music, track, "audio/music/", true, false,
                                100u, false);

    bool loops_ok = sync_zone_loops(audio);
    return music_ok && loops_ok;
}

bool inq_audio_sync_zones(struct inq_audio *audio, const char *const *candidates,
                          size_t candidate_count, bool in_combat)
{
    return sync_zones_impl(audio, false, 0u, candidates, candidate_count, in_combat);
}

bool inq_audio_sync_zones_at_hour(struct inq_audio *audio, uint8_t hour,
                                  const char *const *candidates, size_t candidate_count,
                                  bool in_combat)
{
    return sync_zones_impl(audio, true, hour, candidates, candidate_count, in_combat);
}

static void update_zone(struct inq_audio *audio, struct audio_zone_state *state,
                        uint32_t elapsed_ms)
{
    if (!state->zone)
        return;

    for (size_t i = 0u; i < state->zone->sound_count; ++i) {
        if (state->oneshot_retry_ms[i] > elapsed_ms)
            state->oneshot_retry_ms[i] -= elapsed_ms;
        else
            state->oneshot_retry_ms[i] = 0u;
        const struct inq_ambient_sound *sound = &state->zone->sounds[i];
        uint64_t *countdown = &state->countdown[i];
        if (state->sound_failed[i]) {
            state->oneshot_pending[i] = false;
            *countdown = 0u;
            continue;
        }
        if (state->oneshot_pending[i]) {
            if (state->oneshot_inflight[i] || state->oneshot_retry_ms[i] > 0u ||
                !active_at_hour(sound, audio->hour))
                continue;
            if (sound->volume > 0u &&
                sfx_playback_muted(audio, sound->volume, INQ_AUDIO_CAT_AMBIENT))
                continue;
            bool permanent = false;
            bool queued;
            uint8_t oneshot_slot = (state == &audio->primary_zone) ? 1u : 2u;
            bool played = play_named_sfx_in_dirs_ex(audio, sound->name, sound->volume,
                                                    INQ_AUDIO_CAT_AMBIENT, 0, true,
                                                    &permanent, oneshot_slot,
                                                    (uint8_t)i, state->zone_gen, &queued);
            if (played && !queued) {
                state->oneshot_pending[i] = false;
            } else if (played && queued) {
                state->oneshot_inflight[i] = true;
            } else if (permanent) {
                state->oneshot_pending[i] = false;
                state->sound_failed[i] = true;
            } else {
                state->oneshot_retry_ms[i] = 500u;
            }
            continue;
        }
        if (!is_periodic(sound, audio->hour)) {
            *countdown = 0u;
            continue;
        }
        if (*countdown == 0u)
            continue;
        uint64_t pending_ms = elapsed_ms;
        unsigned int triggers = 0u;
        while (pending_ms >= *countdown && triggers < 16u) {
            pending_ms -= *countdown;
            *countdown = repeat_delay(audio, sound);
            bool permanent = false;
            if (!play_named_sfx_in_dirs_ex(audio, sound->name, sound->volume,
                                          INQ_AUDIO_CAT_AMBIENT, 0, true,
                                          &permanent, 0u, 0u, 0u, NULL)) {
                if (permanent) {
                    state->sound_failed[i] = true;
                    *countdown = 0u;
                }
                break;
            }
            ++triggers;
        }
        if (*countdown > pending_ms)
            *countdown -= pending_ms;
        else if (*countdown > 0u)
            *countdown = 1u;
    }
}

void inq_audio_update(struct inq_audio *audio, uint32_t elapsed_ms)
{
    if (!audio)
        return;

    reclaim_finished_voices(audio);
    drain_async_sfx(audio);
    drain_async_loops(audio);
    struct audio_loop done = {0};
    lock_audio(audio);
    if (audio->retiring_music_done && !audio->retiring_music.decoding) {
        done = audio->retiring_music;
        audio->retiring_music = (struct audio_loop){0};
        audio->retiring_music_done = false;
    }
    unlock_audio(audio);
    free_loop(&done);
    if (audio->combat_exit_ms > 0u) {
        if (elapsed_ms >= audio->combat_exit_ms) {
            char exit_track[256];
            memcpy(exit_track, audio->combat_exit_track, sizeof(exit_track));
            audio->combat_exit_ms = 0u;
            audio->combat_exit_track[0] = '\0';
            if (exit_track[0])
                (void)set_loop(audio, &audio->music, exit_track,
                               "audio/music/", true, false, 100u);
            else
                inq_audio_stop_music(audio);
        } else {
            audio->combat_exit_ms -= elapsed_ms;
        }
    }
    bool music_retry_due = audio->music_retry_ms > 0u && audio->music_retry_ms <= elapsed_ms;
    bool zone_retry_due = audio->zone_retry_ms > 0u && audio->zone_retry_ms <= elapsed_ms;
    audio->music_retry_ms = audio->music_retry_ms > elapsed_ms ?
        audio->music_retry_ms - elapsed_ms : 0u;
    audio->zone_retry_ms = audio->zone_retry_ms > elapsed_ms ?
        audio->zone_retry_ms - elapsed_ms : 0u;
    if (music_retry_due && audio->music_want_name[0] && !loop_loaded(&audio->music)) {
        (void)set_loop_ex(audio, &audio->music, audio->music_want_name, "audio/music/",
                          true, false, audio->music_want_volume, audio->music_want_clear_on_fail);
    }
    if (zone_retry_due)
        audio->zone_loops_dirty = true;
    if (audio->refill_thread) {
        wake_refill(audio);
    } else {
        refill_all_streams(audio);
    }
    reap_failed_stream(audio, &audio->music, false);
    for (size_t i = 0u; i < INQ_AUDIO_MAX_ZONE_LOOPS; ++i)
        reap_failed_stream(audio, &audio->zone_loops[i], true);
    if (!audio->paused) {
        (void)sync_zone_loops(audio);
        update_zone(audio, &audio->primary_zone, elapsed_ms);
        update_zone(audio, &audio->overlay_zone, elapsed_ms);
    }
    sync_device_pause(audio);
}

const char *inq_audio_current_music(const struct inq_audio *audio)
{
    return audio && loop_loaded(&audio->music) ? audio->music.name : "";
}

const char *inq_audio_current_ambient(const struct inq_audio *audio)
{
    if (!audio)
        return "";
    for (size_t i = 0u; i < INQ_AUDIO_MAX_ZONE_LOOPS; ++i) {
        const struct audio_loop *slot = &audio->zone_loops[i];
        if (!slot->from_overlay && slot->loop_kind == INQ_AMB_LOOP_OGG && loop_loaded(slot))
            return slot->name;
    }
    return "";
}

const char *inq_audio_current_overlay(const struct inq_audio *audio)
{
    if (!audio)
        return "";
    const char *primary_simple = "";
    for (size_t i = 0u; i < INQ_AUDIO_MAX_ZONE_LOOPS; ++i) {
        const struct audio_loop *slot = &audio->zone_loops[i];
        if (!loop_loaded(slot))
            continue;
        if (slot->from_overlay)
            return slot->name;
        if (!*primary_simple && slot->loop_kind == INQ_AMB_LOOP_SIMPLE)
            primary_simple = slot->name;
    }
    return primary_simple;
}

uint32_t inq_audio_active_voice_count(const struct inq_audio *audio)
{
    if (!audio)
        return 0u;

    lock_audio(audio);
    uint32_t count = active_voice_count(audio);
    unlock_audio(audio);
    return count;
}

bool inq_audio_device_open(const struct inq_audio *audio)
{
    return audio && audio->dev != 0u;
}

void inq_audio_set_cutscene_active(struct inq_audio *audio, bool active)
{
    if (!audio)
        return;

    lock_audio(audio);
    if (active && !audio->cutscene_ring) {
        size_t cap = RING_FRAMES * 2u;
        audio->cutscene_ring = calloc(cap * INQ_AUDIO_CHANNELS, sizeof(int16_t));
        audio->cutscene_cap = audio->cutscene_ring ? cap : 0u;
    }
    audio->cutscene_active = active;
    audio->cutscene_read = 0u;
    audio->cutscene_fill = 0u;
    unlock_audio(audio);
    sync_device_pause(audio);
}

size_t inq_audio_cutscene_free_frames(struct inq_audio *audio)
{
    if (!audio)
        return 0u;

    lock_audio(audio);
    size_t free_frames = (audio->cutscene_active && audio->cutscene_ring) ?
                         (audio->cutscene_cap - audio->cutscene_fill) : 0u;
    unlock_audio(audio);
    return free_frames;
}

size_t inq_audio_cutscene_queued_frames(struct inq_audio *audio)
{
    if (!audio)
        return 0u;

    lock_audio(audio);
    size_t queued = audio->cutscene_active ? audio->cutscene_fill : 0u;
    unlock_audio(audio);
    return queued;
}

size_t inq_audio_push_cutscene_pcm(struct inq_audio *audio, const int16_t *stereo_samples,
                                  size_t frame_count)
{
    if (!audio || !stereo_samples || frame_count == 0u)
        return 0u;

    lock_audio(audio);
    if (!audio->cutscene_ring) {
        size_t cap = RING_FRAMES * 2u;
        audio->cutscene_ring = calloc(cap * INQ_AUDIO_CHANNELS, sizeof(int16_t));
        if (!audio->cutscene_ring) {
            unlock_audio(audio);
            return 0u;
        }
        audio->cutscene_cap = cap;
    }

    size_t space = audio->cutscene_cap - audio->cutscene_fill;
    size_t pushed = frame_count < space ? frame_count : space;
    size_t write = (audio->cutscene_read + audio->cutscene_fill) % audio->cutscene_cap;
    size_t tail = audio->cutscene_cap - write;
    size_t first = pushed < tail ? pushed : tail;
    memcpy(audio->cutscene_ring + write * INQ_AUDIO_CHANNELS, stereo_samples,
           first * FRAME_BYTES);
    if (pushed > first) {
        memcpy(audio->cutscene_ring, stereo_samples + first * INQ_AUDIO_CHANNELS,
               (pushed - first) * FRAME_BYTES);
    }
    audio->cutscene_fill += pushed;
    unlock_audio(audio);
    return pushed;
}
