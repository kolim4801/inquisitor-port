/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

#include "audio/audio_internal.h"
#include "core/core.h"
#include "sim/world.h"
#include "vfs/vfs.h"

#include <SDL.h>
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum { INQ_TEST_SKIP_RC = 77 };

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); \
        goto cleanup; \
    } \
} while (0)

static void write_le16(uint8_t *dst, uint16_t value)
{
    dst[0] = (uint8_t)value;
    dst[1] = (uint8_t)(value >> 8);
}

static void write_le32(uint8_t *dst, uint32_t value)
{
    write_le16(dst, (uint16_t)value);
    write_le16(dst + 2, (uint16_t)(value >> 16));
}

static void wav_header(uint8_t *wav, uint16_t format, uint16_t channels,
                       uint32_t rate, uint16_t bits, uint32_t data_size)
{
    uint16_t align = (uint16_t)(channels * (bits / 8u));
    memcpy(wav, "RIFF", 4u);
    write_le32(wav + 4, 36u + data_size + (data_size & 1u));
    memcpy(wav + 8, "WAVEfmt ", 8u);
    write_le32(wav + 16, 16u);
    write_le16(wav + 20, format);
    write_le16(wav + 22, channels);
    write_le32(wav + 24, rate);
    write_le32(wav + 28, rate * align);
    write_le16(wav + 32, align);
    write_le16(wav + 34, bits);
    memcpy(wav + 36, "data", 4u);
    write_le32(wav + 40, data_size);
}

static int test_wav(void)
{
    int result = 1;
    struct inq_audio_pcm pcm = {0};
    uint8_t stereo[44u + 8u];
    const int16_t expected[] = {1234, -2345, INT16_MIN, INT16_MAX};
    wav_header(stereo, 1u, 2u, 44100u, 16u, 8u);
    for (size_t i = 0u; i < 4u; ++i)
        write_le16(stereo + 44u + 2u * i, (uint16_t)expected[i]);

    CHECK(inq_audio_decode_wav(stereo, sizeof stereo, &pcm));
    CHECK(pcm.frame_count == 2u);
    for (size_t i = 0u; i < 4u; ++i)
        CHECK(pcm.samples[i] == expected[i]);
    inq_audio_pcm_free(&pcm);
    CHECK(pcm.samples == NULL && pcm.frame_count == 0u);

    uint8_t mono16[44u + 4u];
    const int16_t upsampled[] = {-1000, 0, 1000, 1000};
    wav_header(mono16, 1u, 1u, 22050u, 16u, 4u);
    write_le16(mono16 + 44, (uint16_t)-1000);
    write_le16(mono16 + 46, 1000u);
    CHECK(inq_audio_decode_wav(mono16, sizeof mono16, &pcm));
    CHECK(pcm.frame_count == 4u);
    for (size_t i = 0u; i < pcm.frame_count; ++i) {
        CHECK(pcm.samples[2u * i] == upsampled[i]);
        CHECK(pcm.samples[2u * i + 1u] == pcm.samples[2u * i]);
    }
    inq_audio_pcm_free(&pcm);

    uint8_t mono8[44u + 4u] = {0}; /* Includes the pad byte. */
    wav_header(mono8, 1u, 1u, 11025u, 8u, 3u);
    mono8[44] = 128u;
    mono8[45] = 255u;
    mono8[46] = 0u;
    CHECK(inq_audio_decode_wav(mono8, sizeof mono8, &pcm));
    CHECK(pcm.frame_count == 12u);
    CHECK(pcm.samples[0] == 0);
    CHECK(pcm.samples[2u * 4u] > 0);
    CHECK(pcm.samples[2u * 8u] < 0);
    for (size_t i = 0u; i < pcm.frame_count; ++i)
        CHECK(pcm.samples[2u * i] == pcm.samples[2u * i + 1u]);
    inq_audio_pcm_free(&pcm);

    const float values[] = {0.5f, -0.5f, NAN, INFINITY, -INFINITY, 0.0f, 2.0f, -2.0f};
    const int16_t float_expected[] = {16383, -16383, 0, 0, 0, 0, 32767, -32767};
    uint8_t float_wav[44u + 32u];
    wav_header(float_wav, 3u, 2u, 44100u, 32u, 32u);
    CHECK(sizeof(float) == sizeof(uint32_t));
    for (size_t i = 0u; i < 8u; ++i) {
        uint32_t bits;
        memcpy(&bits, &values[i], sizeof bits);
        write_le32(float_wav + 44u + 4u * i, bits);
    }
    CHECK(inq_audio_decode_wav(float_wav, sizeof float_wav, &pcm));
    CHECK(pcm.frame_count == 4u);
    for (size_t i = 0u; i < 8u; ++i)
        CHECK(pcm.samples[i] == float_expected[i]);
    inq_audio_pcm_free(&pcm);

    CHECK(!inq_audio_decode_wav(NULL, sizeof stereo, &pcm));
    CHECK(!inq_audio_decode_wav(stereo, 43u, &pcm));
    stereo[0] = 'X';
    CHECK(!inq_audio_decode_wav(stereo, sizeof stereo, &pcm));
    stereo[0] = 'R';
    stereo[8] = 'X';
    CHECK(!inq_audio_decode_wav(stereo, sizeof stereo, &pcm));
    stereo[8] = 'W';
    write_le16(stereo + 20, 2u);
    CHECK(!inq_audio_decode_wav(stereo, sizeof stereo, &pcm));
    write_le16(stereo + 20, 1u);
    write_le32(stereo + 40, 10u);
    CHECK(!inq_audio_decode_wav(stereo, sizeof stereo, &pcm));
    write_le32(stereo + 40, 8u);
    memcpy(stereo + 36, "JUNK", 4u);
    CHECK(!inq_audio_decode_wav(stereo, sizeof stereo, &pcm));

    uint8_t partial[44u + 6u] = {0};
    wav_header(partial, 1u, 2u, 44100u, 16u, 6u);
    CHECK(!inq_audio_decode_wav(partial, sizeof partial, &pcm));

    result = 0;
cleanup:
    inq_audio_pcm_free(&pcm);
    return result;
}

static int test_downsample_antialias(void)
{
    int result = 1;
    struct inq_audio_pcm pcm = {0};
    uint8_t wav[44u + 4096u * 2u];
    wav_header(wav, 1u, 1u, 88200u, 16u, 4096u * 2u);
    for (size_t i = 0u; i < 4096u; ++i)
        write_le16(wav + 44u + i * 2u, (uint16_t)(i % 2u == 0u ? 20000 : -20000));

    CHECK(inq_audio_decode_wav_ex(wav, sizeof wav, &pcm) == INQ_AUDIO_LOAD_OK);
    CHECK(pcm.frame_count == 2048u);
    for (size_t frame = 512u; frame < pcm.frame_count; ++frame) {
        CHECK(abs(pcm.samples[frame * 2u]) < 250);
        CHECK(abs(pcm.samples[frame * 2u + 1u]) < 250);
    }
    inq_audio_pcm_free(&pcm);

    for (size_t i = 0u; i < 4096u; ++i) {
        int16_t sample = (int16_t)(20000.0 * sin(2.0 * 3.14159265358979323846 *
                                                1000.0 * (double)i / 88200.0));
        write_le16(wav + 44u + i * 2u, (uint16_t)sample);
    }
    CHECK(inq_audio_decode_wav_ex(wav, sizeof wav, &pcm) == INQ_AUDIO_LOAD_OK);
    CHECK(pcm.frame_count == 2048u);
    int peak = 0;
    for (size_t i = 512u * 2u; i < pcm.frame_count * 2u; ++i) {
        int magnitude = abs(pcm.samples[i]);
        if (magnitude > peak)
            peak = magnitude;
    }
    CHECK(peak >= 18000);

    result = 0;
cleanup:
    inq_audio_pcm_free(&pcm);
    return result;
}

static int test_ambient(void)
{
    static const uint8_t xml[] =
        "<infos>"
        "<info name=\"Hillbrandt\">"
        "<musicNormal>Mesto1</musicNormal>"
        "<sound loop=\"ogg\" from=\"05\" to=\"21\" volume=\"80\">day</sound>"
        "<sound loop=\"none\" repeat=\"30000\" reprange=\"5000\" volume=\"140\">bird</sound>"
        "<sound></sound>"
        "</info>"
        "<info name=\"ohen\" exclusive=\"false\">"
        "<sound loop=\"simple\" volume=\"75\">fire</sound>"
        "<sound volume=\"-10\">quiet</sound>"
        "<sound loop=\"ogg\" volume=\"80\">storm</sound>"
        "</info>"
        "</infos>";
    int result = 1;
    struct inq_ambient_db db = {0};

    CHECK(!inq_ambient_db_parse(NULL, sizeof xml, &db));
    CHECK(!inq_ambient_db_parse(xml, 0u, &db));
    CHECK(inq_ambient_db_parse(xml, sizeof xml - 1u, &db));
    CHECK(db.zone_count == 2u);
    const struct inq_ambient_zone *town = inq_ambient_db_find(&db, "hillbrandt");
    CHECK(town != NULL);
    CHECK(strcmp(town->name, "Hillbrandt") == 0 && town->exclusive);
    CHECK(strcmp(town->music_normal, "Mesto1") == 0);
    CHECK(town->sound_count == 2u);
    const struct inq_ambient_sound *day = &town->sounds[0];
    const struct inq_ambient_sound *bird = &town->sounds[1];
    CHECK(strcmp(day->name, "day") == 0 && day->loop == INQ_AMB_LOOP_OGG);
    CHECK(day->from_hour == 5u && day->to_hour == 21u && day->volume == 80u);
    CHECK(strcmp(bird->name, "bird") == 0 && bird->loop == INQ_AMB_LOOP_NONE);
    CHECK(bird->repeat_ms == 30000u && bird->reprange_ms == 5000u);
    CHECK(bird->volume == 100u);

    const struct inq_ambient_zone *fire = inq_ambient_db_find(&db, "ohen");
    CHECK(fire != NULL && !fire->exclusive && fire->sound_count == 3u);
    CHECK(strcmp(fire->sounds[0].name, "fire") == 0);
    CHECK(fire->sounds[0].loop == INQ_AMB_LOOP_SIMPLE && fire->sounds[0].volume == 75u);
    CHECK(fire->sounds[1].volume == 0u);
    CHECK(strcmp(fire->sounds[2].name, "storm") == 0 &&
          fire->sounds[2].loop == INQ_AMB_LOOP_OGG && fire->sounds[2].volume == 80u);
    inq_ambient_db_free(&db);
    CHECK(db.zones == NULL && db.zone_count == 0u);

    static const uint8_t nested_text[] =
        "<infos><info name=\"n\"><musicNormal>track<sub>ignored</sub></musicNormal>"
        "<sound>ok<sub>bad</sub></sound></info></infos>";
    CHECK(inq_ambient_db_parse(nested_text, sizeof nested_text - 1u, &db));
    CHECK(db.zone_count == 1u && db.zones[0].sound_count == 1u);
    CHECK(strcmp(db.zones[0].music_normal, "track") == 0);
    CHECK(strcmp(db.zones[0].sounds[0].name, "ok") == 0);
    inq_ambient_db_free(&db);

    static const uint8_t entities[] =
        "<infos><info name=\"Fire&amp;Ice&#33;&#x23;\">"
        "<musicNormal>a&amp;b</musicNormal><sound>c&amp;d</sound></info></infos>";
    CHECK(inq_ambient_db_parse(entities, sizeof entities - 1u, &db));
    const struct inq_ambient_zone *decoded = inq_ambient_db_find(&db, "Fire&Ice!#");
    CHECK(decoded != NULL && decoded->sound_count == 1u);
    CHECK(strcmp(decoded->music_normal, "a&b") == 0);
    CHECK(strcmp(decoded->sounds[0].name, "c&d") == 0);
    inq_ambient_db_free(&db);

    static const uint8_t encoded_attrs[] =
        "<infos><info name=\"E&#x78;cl\" exclusive=\"&#x66;alse\">"
        "<musicNormal>&#x20;m&#x75;sic&#9;</musicNormal>"
        "<sound loop=\"&#x6f;gg\" from=\"&#49;8\" to=\"&#x36;\" volume=\"&#55;5\""
        " repeat=\"&#49;200\" reprange=\"&#51;00\">&#32;w&#x69;nd&#x0a;</sound>"
        "</info></infos>";
    CHECK(inq_ambient_db_parse(encoded_attrs, sizeof encoded_attrs - 1u, &db));
    decoded = inq_ambient_db_find(&db, "Excl");
    CHECK(decoded != NULL && !decoded->exclusive && decoded->sound_count == 1u);
    CHECK(strcmp(decoded->music_normal, "music") == 0);
    const struct inq_ambient_sound *wind = &decoded->sounds[0];
    CHECK(strcmp(wind->name, "wind") == 0 && wind->loop == INQ_AMB_LOOP_OGG);
    CHECK(wind->from_hour == 18u && wind->to_hour == 6u && wind->volume == 75u);
    CHECK(wind->repeat_ms == 1200u && wind->reprange_ms == 300u);
    inq_ambient_db_free(&db);

    static const uint8_t bad_exclusive[] =
        "<infos><info name=\"n\" exclusive=\"&bogus;\"></info></infos>";
    static const uint8_t bad_volume[] =
        "<infos><info name=\"n\"><sound volume=\"&bogus;\">wind</sound></info></infos>";
    CHECK(!inq_ambient_db_parse(bad_exclusive, sizeof bad_exclusive - 1u, &db));
    CHECK(!inq_ambient_db_parse(bad_volume, sizeof bad_volume - 1u, &db));

    char zone_name[64], music_name[64], sound_name[64];
    memset(zone_name, 'z', 60u);
    memset(music_name, 'm', 60u);
    memset(sound_name, 's', 60u);
    memcpy(zone_name + 60u, "&<>", sizeof "&<>");
    memcpy(music_name + 60u, "&<>", sizeof "&<>");
    memcpy(sound_name + 60u, "&<>", sizeof "&<>");
    char entity_xml[512];
    int entity_len = snprintf(entity_xml, sizeof entity_xml,
                              "<infos><info name=\"%.60s&amp;&lt;&gt;\">"
                              "<musicNormal>%.60s&amp;&lt;&gt;</musicNormal>"
                              "<sound>%.60s&amp;&lt;&gt;</sound></info></infos>",
                              zone_name, music_name, sound_name);
    CHECK(entity_len > 0 && (size_t)entity_len < sizeof entity_xml);
    CHECK(inq_ambient_db_parse((const uint8_t *)entity_xml, (size_t)entity_len, &db));
    decoded = inq_ambient_db_find(&db, zone_name);
    CHECK(decoded != NULL && decoded->sound_count == 1u);
    CHECK(strcmp(decoded->music_normal, music_name) == 0);
    CHECK(strcmp(decoded->sounds[0].name, sound_name) == 0);
    inq_ambient_db_free(&db);

    entity_len = snprintf(entity_xml, sizeof entity_xml,
                          "<infos><info name=\"n\"><sound>"
                          "%.60ss&amp;&lt;&gt;</sound></info></infos>", sound_name);
    CHECK(entity_len > 0 && (size_t)entity_len < sizeof entity_xml);
    CHECK(!inq_ambient_db_parse((const uint8_t *)entity_xml, (size_t)entity_len, &db));

    static const uint8_t bad_entity[] =
        "<infos><info name=\"n\"><sound>Bad&bogus;</sound></info></infos>";
    CHECK(!inq_ambient_db_parse(bad_entity, sizeof bad_entity - 1u, &db));

    static const char name_63[] =
        "012345678901234567890123456789012345678901234567890123456789012";
    static const uint8_t sound_63[] =
        "<infos><info name=\"zone\"><sound>"
        "012345678901234567890123456789012345678901234567890123456789012"
        " \t\n</sound></info></infos>";
    CHECK(sizeof name_63 == 64u);
    CHECK(inq_ambient_db_parse(sound_63, sizeof sound_63 - 1u, &db));
    CHECK(db.zone_count == 1u && db.zones[0].sound_count == 1u);
    CHECK(strcmp(db.zones[0].sounds[0].name, name_63) == 0);
    inq_ambient_db_free(&db);

    static const uint8_t zone_64[] =
        "<infos><info name=\""
        "0123456789012345678901234567890123456789012345678901234567890123"
        "\"></info></infos>";
    static const uint8_t music_64[] =
        "<infos><info name=\"zone\"><musicNormal>"
        "0123456789012345678901234567890123456789012345678901234567890123"
        "</musicNormal></info></infos>";
    static const uint8_t sound_64[] =
        "<infos><info name=\"zone\"><sound>"
        "0123456789012345678901234567890123456789012345678901234567890123"
        "</sound></info></infos>";
    CHECK(!inq_ambient_db_parse(zone_64, sizeof zone_64 - 1u, &db));
    inq_ambient_db_free(&db);
    CHECK(!inq_ambient_db_parse(music_64, sizeof music_64 - 1u, &db));
    inq_ambient_db_free(&db);
    CHECK(!inq_ambient_db_parse(sound_64, sizeof sound_64 - 1u, &db));
    inq_ambient_db_free(&db);

    enum { NESTED_TAGS = 64 };
    char deep_xml[sizeof "<infos></infos>" + NESTED_TAGS * (sizeof "<a></a>" - 1u)];
    size_t pos = sizeof "<infos>" - 1u;
    memcpy(deep_xml, "<infos>", pos);
    for (size_t i = 0u; i < NESTED_TAGS; ++i) {
        memcpy(deep_xml + pos, "<a>", sizeof "<a>" - 1u);
        pos += sizeof "<a>" - 1u;
    }
    for (size_t i = 0u; i < NESTED_TAGS; ++i) {
        memcpy(deep_xml + pos, "</a>", sizeof "</a>" - 1u);
        pos += sizeof "</a>" - 1u;
    }
    memcpy(deep_xml + pos, "</infos>", sizeof "</infos>");
    pos += sizeof "</infos>" - 1u;
    CHECK(!inq_ambient_db_parse((const uint8_t *)deep_xml, pos, &db));
    inq_ambient_db_free(&db);

    static const uint8_t nested_xml[] =
        "<infos><info name=\"z\"><meta><sound>skip</sound><musicNormal>bad</musicNormal>"
        "</meta><musicNormal>good</musicNormal><sound>ok</sound></info></infos>";
    CHECK(inq_ambient_db_parse(nested_xml, sizeof nested_xml - 1u, &db));
    const struct inq_ambient_zone *z = inq_ambient_db_find(&db, "z");
    CHECK(z != NULL);
    CHECK(strcmp(z->music_normal, "good") == 0);
    CHECK(z->sound_count == 1u && strcmp(z->sounds[0].name, "ok") == 0);

    result = 0;
cleanup:
    inq_ambient_db_free(&db);
    return result;
}

static bool has_signal(const int16_t *samples, size_t count)
{
    for (size_t i = 0u; i < count; ++i) {
        if (samples[i] != 0)
            return true;
    }
    return false;
}

static void write_ogg_page_crc(uint8_t *page, size_t page_len)
{
    uint32_t crc = 0u;
    for (size_t i = 0u; i < page_len; ++i) {
        uint32_t byte = (i >= 22u && i < 26u) ? 0u : page[i];
        crc ^= byte << 24;
        for (int bit = 0; bit < 8; ++bit) {
            uint32_t poly = (crc & UINT32_C(0x80000000)) ? UINT32_C(0x04C11DB7) : 0u;
            crc = (crc << 1) ^ poly;
        }
    }
    write_le32(page + 22u, crc);
}

static int test_mixer(void)
{
    int result = 1;
    int16_t *large = NULL;
    struct inq_audio *a = inq_audio_create(NULL, 100u, 100u, 100u, true);
    int16_t samples[] = {32000, -32000};
    const struct inq_audio_pcm clip = {samples, 1u};
    int16_t mixed[4];

    if (inq_audio_ogg_supported()) {
        static const uint8_t truncated_ogg[] = {'O', 'g', 'g', 'S', 0u, 2u};
        struct inq_audio_ogg *ogg = inq_audio_ogg_open_copy(truncated_ogg, sizeof truncated_ogg);
        bool rejected = ogg == NULL;
        if (ogg)
            inq_audio_ogg_close(ogg);
        CHECK(rejected);

        uint8_t five_bos_pages[5u * 27u] = {0};
        for (size_t i = 0u; i < 5u; ++i) {
            uint8_t *page = five_bos_pages + i * 27u;
            memcpy(page, "OggS", 4u);
            page[5] = 0x06u;
            write_le32(page + 14u, (uint32_t)(i + 1u));
            write_ogg_page_crc(page, 27u);
        }
        ogg = inq_audio_ogg_open_copy(five_bos_pages, sizeof five_bos_pages);
        rejected = ogg == NULL;
        if (ogg)
            inq_audio_ogg_close(ogg);
        CHECK(rejected);

        uint8_t multiplexed_bos[2u * 27u];
        memcpy(multiplexed_bos, five_bos_pages, sizeof multiplexed_bos);
        for (size_t i = 0u; i < 2u; ++i) {
            uint8_t *page = multiplexed_bos + i * 27u;
            page[5] = 0x02u;
            write_ogg_page_crc(page, 27u);
        }
        ogg = inq_audio_ogg_open_copy(multiplexed_bos, sizeof multiplexed_bos);
        rejected = ogg == NULL;
        if (ogg)
            inq_audio_ogg_close(ogg);
        CHECK(rejected);

        uint8_t hidden_bos_pages[28u + sizeof five_bos_pages] = {0};
        memcpy(hidden_bos_pages, "OggS", 4u);
        hidden_bos_pages[26] = 1u;
        hidden_bos_pages[27] = (uint8_t)sizeof five_bos_pages;
        memcpy(hidden_bos_pages + 28u, five_bos_pages, sizeof five_bos_pages);
        write_ogg_page_crc(hidden_bos_pages, sizeof hidden_bos_pages);
        hidden_bos_pages[22] ^= 1u;
        ogg = inq_audio_ogg_open_copy(hidden_bos_pages, sizeof hidden_bos_pages);
        rejected = ogg == NULL;
        if (ogg)
            inq_audio_ogg_close(ogg);
        CHECK(rejected);
    }

    CHECK(a != NULL && !inq_audio_device_open(a));
    CHECK(inq_audio_hour(a) == 12u);
    inq_audio_set_hour(a, 23u);
    CHECK(inq_audio_hour(a) == 23u);
    inq_audio_set_hour(a, 27u);
    CHECK(inq_audio_hour(a) == 3u);
    inq_audio_set_hour(a, 12u);
    CHECK(inq_audio_hour(a) == 12u);

    CHECK(inq_audio_play_pcm_copy(a, &clip, 100u));
    inq_audio_mix_frames(a, mixed, 1u);
    CHECK(mixed[0] == 32000 && mixed[1] == -32000);

    CHECK(inq_audio_play_pcm_copy(a, &clip, 50u));
    inq_audio_mix_frames(a, mixed, 1u);
    CHECK(mixed[0] == 16000 && mixed[1] == -16000);

    CHECK(inq_audio_play_pcm_copy(a, &clip, 0u));
    CHECK(inq_audio_active_voice_count(a) == 0u);
    inq_audio_mix_frames(a, mixed, 1u);
    CHECK(!has_signal(mixed, 2u));

    CHECK(inq_audio_play_pcm_copy(a, &clip, 100u));
    CHECK(inq_audio_play_pcm_copy(a, &clip, 100u));
    inq_audio_mix_frames(a, mixed, 1u);
    CHECK(mixed[0] == INT16_MAX && mixed[1] == INT16_MIN);
    inq_audio_update(a, 0u);

    for (size_t i = 0u; i < INQ_AUDIO_MAX_VOICES + 4u; ++i) {
        CHECK(inq_audio_play_pcm_copy(a, &clip, 100u));
        CHECK(inq_audio_active_voice_count(a) <= INQ_AUDIO_MAX_VOICES);
    }
    CHECK(inq_audio_active_voice_count(a) == INQ_AUDIO_MAX_VOICES);
    inq_audio_mix_frames(a, mixed, 2u);
    CHECK(has_signal(mixed, 2u));
    CHECK(!has_signal(mixed + 2, 2u));
    inq_audio_update(a, 0u);
    CHECK(inq_audio_active_voice_count(a) == 0u);

    int16_t quiet_samples[] = {500, 500, 500, 500};
    const struct inq_audio_pcm quiet_clip = {quiet_samples, 2u};
    for (size_t i = 0u; i < INQ_AUDIO_MAX_VOICES; ++i)
        CHECK(inq_audio_play_pcm_copy(a, &quiet_clip, 100u));
    CHECK(inq_audio_play_pcm_copy(a, &clip, 0u));
    CHECK(inq_audio_active_voice_count(a) == INQ_AUDIO_MAX_VOICES);
    inq_audio_mix_frames(a, mixed, 1u);
    CHECK(mixed[0] == INQ_AUDIO_MAX_VOICES * 500 &&
          mixed[1] == INQ_AUDIO_MAX_VOICES * 500);
    inq_audio_mix_frames(a, mixed, 1u);

    CHECK(inq_audio_play_pcm_copy(a, &clip, 100u));
    inq_audio_set_paused(a, true);
    for (size_t i = 0u; i < 4u; ++i)
        mixed[i] = 1;
    inq_audio_mix_frames(a, mixed, 2u);
    CHECK(!has_signal(mixed, 4u));

    inq_audio_set_paused(a, false);
    inq_audio_mix_frames(a, mixed, 2u);
    CHECK(inq_audio_play_pcm_copy(a, &clip, 100u));
    CHECK(inq_audio_active_voice_count(a) == 1u);
    inq_audio_reset_session(a);
    CHECK(inq_audio_active_voice_count(a) == 0u);

    const size_t large_frames = (6u * 1024u * 1024u) /
                                (INQ_AUDIO_CHANNELS * sizeof(*large));
    large = calloc(large_frames * INQ_AUDIO_CHANNELS, sizeof(*large));
    CHECK(large != NULL);
    const struct inq_audio_pcm large_clip = {large, large_frames};
    for (size_t i = 0u; i < 4u; ++i)
        CHECK(inq_audio_play_pcm_copy(a, &large_clip, 100u));
    CHECK(inq_audio_active_voice_count(a) <= 2u);
    uint32_t voices_before = inq_audio_active_voice_count(a);
    const struct inq_audio_pcm oversized = {
        large, (INQ_AUDIO_MAX_DECODED_PCM_BYTES / (INQ_AUDIO_CHANNELS * sizeof(*large))) + 1u
    };
    CHECK(!inq_audio_play_pcm_copy(a, &oversized, 100u));
    CHECK(inq_audio_active_voice_count(a) == voices_before);
    CHECK(inq_audio_play_pcm_copy(a, &clip, 100u));

    result = 0;
cleanup:
    free(large);
    inq_audio_destroy(a);
    return result;
}

struct audio_fixture_file {
    const char *name;
    const uint8_t *data;
    uint32_t size;
    uint32_t dir_offset;
};

static bool write_audio_fixture(const char *path, const struct audio_fixture_file *files,
                                size_t count, const char *dir_prefix)
{
    static const char data_dir[] = "data";
    if (dir_prefix == NULL)
        dir_prefix = "audio/environment";
    const size_t prefix_size = strlen(dir_prefix) + 1u;
    const size_t dirs_size = prefix_size + sizeof data_dir;
    const size_t chunk_payload = 32768u;
    size_t records_offset = INQ_DRPK_HEADER_LEN;
    size_t names_size = 0u;
    for (size_t i = 0u; i < count; ++i) {
        size_t chunks = (files[i].size + chunk_payload - 1u) / chunk_payload;
        records_offset += files[i].size + chunks * 3u + 2u;
        names_size += strlen(files[i].name) + 1u;
    }

    size_t dirs_offset = records_offset + count * INQ_DRPK_ENTRY_LEN;
    size_t archive_size = dirs_offset + dirs_size + names_size + INQ_DRPK_FOOTER_LEN;
    uint8_t *archive = calloc(1u, archive_size);
    if (!archive)
        return false;

    memcpy(archive, "DRPK", 4u);
    memcpy(archive + dirs_offset, dir_prefix, prefix_size);
    memcpy(archive + dirs_offset + prefix_size, data_dir, sizeof data_dir);
    uint8_t *names = archive + dirs_offset + dirs_size;
    size_t offset = INQ_DRPK_HEADER_LEN;
    size_t name_offset = 0u;
    uint32_t max_size = 0u;
    for (size_t i = 0u; i < count; ++i) {
        const struct audio_fixture_file *file = &files[i];
        size_t start = offset;
        for (size_t pos = 0u; pos < file->size;) {
            size_t bytes = file->size - pos;
            if (bytes > chunk_payload)
                bytes = chunk_payload;
            write_le16(archive + offset, (uint16_t)(bytes + 1u));
            archive[offset + 2u] = INQ_DRPK_CHUNK_RAW;
            memcpy(archive + offset + 3u, file->data + pos, bytes);
            offset += bytes + 3u;
            pos += bytes;
        }
        offset += 2u; /* Zero-length chunk terminator. */

        uint8_t *record = archive + records_offset + i * INQ_DRPK_ENTRY_LEN;
        write_le32(record, file->dir_offset);
        write_le32(record + 4u, (uint32_t)name_offset);
        write_le32(record + 8u, file->size);
        write_le32(record + 12u, (uint32_t)(offset - start));
        write_le32(record + 16u, (uint32_t)start);
        memcpy(record + 20u, archive + start, 2u);
        size_t name_len = strlen(file->name) + 1u;
        memcpy(names + name_offset, file->name, name_len);
        name_offset += name_len;
        if (file->size > max_size)
            max_size = file->size;
    }

    uint8_t *footer = names + names_size;
    write_le32(footer, (uint32_t)count);
    write_le32(footer + 4u, (uint32_t)dirs_size);
    write_le32(footer + 8u, (uint32_t)names_size);
    write_le32(footer + 12u, max_size);
    for (size_t i = INQ_DRPK_HEADER_LEN; i < archive_size; ++i)
        archive[i] ^= INQ_DRPK_XOR_KEY;

    FILE *fp = fopen(path, "wb");
    bool ok = false;
    if (fp) {
        ok = fwrite(archive, 1u, archive_size, fp) == archive_size;
        ok = fclose(fp) == 0 && ok;
    }
    free(archive);
    return ok;
}

static char *canonical_writable_dir(const char *path)
{
    if (!path || !*path)
        return NULL;

    char *resolved = realpath(path, NULL);
    struct stat st;
    if (resolved && stat(resolved, &st) == 0 && S_ISDIR(st.st_mode) &&
        access(resolved, W_OK | X_OK) == 0)
        return resolved;
    free(resolved);
    return NULL;
}

static bool is_under_dir(const char *path, const char *base)
{
    size_t len = strlen(base);
    return strcmp(path, base) == 0 || (strncmp(path, base, len) == 0 && path[len] == '/');
}

static char *resolve_audio_temp_root(void)
{
    char *storage = canonical_writable_dir("/srv/storage/tmp");
    if (!storage || strcmp(storage, "/srv/storage/tmp") != 0) {
        free(storage);
        return NULL;
    }
    char *env = canonical_writable_dir(getenv("TMPDIR"));
    if (env && is_under_dir(env, storage)) {
        free(storage);
        return env;
    }
    free(env);
    return storage;
}

static int test_category_mix(void)
{
    static const uint8_t corrupt_wav[] = "RIFF\x04\x00\x00\x00WAVEjunk";
    static const uint8_t corrupt_ogg[] = "OggS\x00\x02" "corrupt-vorbis-payload";
    static const uint8_t ambient[] =
        "<infos><info name=\"category_mix\">"
        "<sound loop=\"simple\" volume=\"100\">simple_mix</sound>"
        "<sound loop=\"ogg\" volume=\"100\">ogg_mix</sound>"
        "</info>"
        "<info name=\"oneshot_zone\"><sound loop=\"none\" volume=\"100\">simple_mix</sound></info>"
        "</infos>";
    char *root = resolve_audio_temp_root();
    if (!root) {
        fputs("SKIP audio category mix test: /srv/storage/tmp unavailable\n", stderr);
        return 0;
    }

    int result = 1;
    struct inq_audio *audio = NULL;
    struct inq_audio *live = NULL;
    size_t dir_cap = strlen(root) + sizeof "/inq-audio-XXXXXX";
    size_t path_cap = dir_cap + sizeof "/01_audio_environment.dat" - 1u;
    char *dir = malloc(dir_cap);
    char *path = malloc(path_cap);
    bool has_fixture_dir = false;
    enum { FRAMES = 8, BURST_COUNT = 40 };
    uint8_t simple_wav[44u + FRAMES * 4u];
    uint8_t ogg_fallback_wav[sizeof simple_wav];
    int16_t output[FRAMES * INQ_AUDIO_CHANNELS];

    CHECK(dir != NULL && path != NULL);
    wav_header(simple_wav, 1u, 2u, INQ_AUDIO_SAMPLE_RATE, 16u, FRAMES * 4u);
    wav_header(ogg_fallback_wav, 1u, 2u, INQ_AUDIO_SAMPLE_RATE, 16u, FRAMES * 4u);
    for (size_t i = 0u; i < FRAMES; ++i) {
        write_le16(simple_wav + 44u + i * 4u, (uint16_t)(1000u + i));
        write_le16(simple_wav + 46u + i * 4u, (uint16_t)(-1000 - (int)i));
        write_le16(ogg_fallback_wav + 44u + i * 4u, 2000u);
        write_le16(ogg_fallback_wav + 46u + i * 4u, (uint16_t)-2000);
    }
    char burst_names[BURST_COUNT][16];
    struct audio_fixture_file files[5u + BURST_COUNT] = {
        {"simple_mix.wav", simple_wav, sizeof simple_wav, 0u},
        {"ogg_mix.wav", ogg_fallback_wav, sizeof ogg_fallback_wav, 0u},
        {"corrupt.wav", corrupt_wav, sizeof corrupt_wav - 1u, 0u},
        {"corrupt.ogg", corrupt_ogg, sizeof corrupt_ogg - 1u, 0u},
        {"ambientaudioinfo.txt", ambient, sizeof ambient - 1u, sizeof "audio/environment"},
    };
    for (unsigned int i = 0u; i < BURST_COUNT; ++i) {
        (void)snprintf(burst_names[i], sizeof burst_names[i], "burst_%02u.wav", i);
        files[5u + i] = (struct audio_fixture_file){
            burst_names[i], simple_wav, sizeof simple_wav, 0u,
        };
    }
    (void)snprintf(dir, dir_cap, "%s/inq-audio-XXXXXX", root);
    has_fixture_dir = mkdtemp(dir) != NULL;
    CHECK(has_fixture_dir);
    (void)snprintf(path, path_cap, "%s/01_audio_environment.dat", dir);
    CHECK(write_audio_fixture(path, files, sizeof files / sizeof files[0], NULL));
    audio = inq_audio_create(dir, 100u, 100u, 100u, true);
    CHECK(audio != NULL);

    struct inq_audio_mix mix = {
        .master_vol = UINT32_MAX, .music_vol = 100u, .sfx_vol = UINT32_MAX,
        .ambient_vol = 100u, .ambient_ogg_vol = 100u, .other_vol = UINT32_MAX,
    };
    inq_audio_set_mix(audio, &mix);
    CHECK(inq_audio_play_sfx_path_cat(audio, "audio/environment/simple_mix.wav",
                                     100u, INQ_AUDIO_CAT_UI));
    CHECK(inq_audio_active_voice_count(audio) == 0u);
    inq_audio_mix_frames(audio, output, 1u);
    CHECK(output[0] == 0 && output[1] == 0);
    CHECK(!inq_audio_play_sfx_path_cat(audio, "audio/environment/missing.wav",
                                      100u, INQ_AUDIO_CAT_UI));
    CHECK(!inq_audio_play_named_sfx_cat(audio, "missing", 100u, INQ_AUDIO_CAT_UI));
    CHECK(!inq_audio_play_sfx_path_cat(audio, "audio/environment/corrupt.wav",
                                      100u, INQ_AUDIO_CAT_UI));
    CHECK(!inq_audio_play_named_sfx_cat(audio, "corrupt", 100u, INQ_AUDIO_CAT_UI));
    CHECK(!inq_audio_play_sfx_path_cat(audio, "audio/environment/corrupt.ogg",
                                      100u, INQ_AUDIO_CAT_UI));

    inq_audio_set_volumes(audio, 100u, 100u, 100u);
    for (int pan = -100; pan <= 100; pan += 100) {
        uint64_t left_energy = 0u, right_energy = 0u;
        CHECK(inq_audio_play_sfx_path_cat_pan(audio, "audio/environment/simple_mix.wav",
                                             100u, INQ_AUDIO_CAT_OTHER, (int8_t)pan));
        inq_audio_mix_frames(audio, output, FRAMES);
        for (size_t i = 0u; i < FRAMES; ++i) {
            int32_t l = output[2u * i], r = output[2u * i + 1u];
            left_energy += (uint64_t)(l * l);
            right_energy += (uint64_t)(r * r);
        }
        CHECK(left_energy > 0u && right_energy > 0u);
        CHECK(pan < 0 ? left_energy > right_energy :
              pan > 0 ? right_energy > left_energy : left_energy == right_energy);
    }
    for (size_t i = 0u; i < INQ_AUDIO_MAX_VOICES; ++i)
        CHECK(inq_audio_play_named_sfx_cat(audio, "ogg_mix", 10u, INQ_AUDIO_CAT_OTHER));
    CHECK(inq_audio_active_voice_count(audio) == INQ_AUDIO_MAX_VOICES);
    CHECK(inq_audio_play_sfx_path_cat(audio, "audio/environment/simple_mix.wav",
                                     100u, INQ_AUDIO_CAT_UI));
    CHECK(inq_audio_active_voice_count(audio) == INQ_AUDIO_MAX_VOICES);
    inq_audio_mix_frames(audio, output, 1u);
    CHECK(output[0] == (int16_t)(INQ_AUDIO_MAX_VOICES * 200) &&
          output[1] == (int16_t)(-(int)INQ_AUDIO_MAX_VOICES * 200));
    inq_audio_mix_frames(audio, output, FRAMES);
    CHECK(inq_audio_active_voice_count(audio) == 0u);

    mix.ui_vol = 50u;
    inq_audio_set_mix(audio, &mix);
    CHECK(inq_audio_play_sfx_path_cat(audio, "audio/environment/simple_mix.wav",
                                     100u, INQ_AUDIO_CAT_UI));
    CHECK(inq_audio_play_named_sfx_cat(audio, "ogg_mix", 100u, INQ_AUDIO_CAT_OTHER));
    inq_audio_mix_frames(audio, output, 1u);
    CHECK(output[0] == 2500 && output[1] == -2500);

    mix.ui_vol = 0u;
    inq_audio_set_mix(audio, &mix);
    inq_audio_mix_frames(audio, output, 1u);
    CHECK(output[0] == 2000 && output[1] == -2000);

    mix.ui_vol = 50u;
    inq_audio_set_mix(audio, &mix);
    inq_audio_mix_frames(audio, output, 1u);
    CHECK(output[0] == 2501 && output[1] == -2501);
    inq_audio_mix_frames(audio, output, FRAMES);
    CHECK(inq_audio_active_voice_count(audio) == 0u);

    const char *zones[] = {"category_mix"};
    CHECK(inq_audio_sync_zones(audio, zones, 1u, false));
    mix.ambient_ogg_vol = 0u;
    inq_audio_set_mix(audio, &mix);
    inq_audio_mix_frames(audio, output, 1u);
    CHECK(output[0] == 1000 && output[1] == -1000);

    mix.ambient_vol = 0u;
    mix.ambient_ogg_vol = 100u;
    inq_audio_set_mix(audio, &mix);
    inq_audio_mix_frames(audio, output, 1u);
    CHECK(output[0] == 2000 && output[1] == -2000);

    mix.ambient_vol = 0u;
    inq_audio_set_mix(audio, &mix);
    const char *oneshot_zones[] = {"oneshot_zone"};
    CHECK(inq_audio_sync_zones(audio, oneshot_zones, 1u, false));
    inq_audio_update(audio, 100u);
    CHECK(inq_audio_active_voice_count(audio) == 0u);

    mix.ambient_vol = 100u;
    inq_audio_set_mix(audio, &mix);
    inq_audio_update(audio, 100u);
    CHECK(inq_audio_active_voice_count(audio) == 1u);
    inq_audio_mix_frames(audio, output, 1u);
    CHECK(output[0] == 1000 && output[1] == -1000);
    inq_audio_mix_frames(audio, output, FRAMES);
    CHECK(inq_audio_active_voice_count(audio) == 0u);

    SDL_setenv("SDL_AUDIODRIVER", "dummy", 0);
    live = inq_audio_create(dir, 100u, 100u, 100u, false);
    CHECK(live != NULL);
    inq_audio_set_paused(live, true);

    mix = (struct inq_audio_mix){
        .master_vol = 100u, .music_vol = 100u, .sfx_vol = 100u,
        .other_vol = 100u, .ui_vol = 0u,
    };
    inq_audio_set_mix(live, &mix);
    CHECK(inq_audio_play_sfx_path_cat(live, "audio/environment/simple_mix.wav",
                                     100u, INQ_AUDIO_CAT_UI));
    CHECK(inq_audio_play_named_sfx_cat(live, "ogg_mix", 100u, INQ_AUDIO_CAT_UI));
    CHECK(!inq_audio_play_sfx_path_cat(live, "audio/environment/missing.wav",
                                      100u, INQ_AUDIO_CAT_UI));
    CHECK(!inq_audio_play_named_sfx_cat(live, "missing", 100u, INQ_AUDIO_CAT_UI));

    /* Queue the named cue before recording the direct path failure. */
    CHECK(inq_audio_play_named_sfx_cat(live, "corrupt", 100u, INQ_AUDIO_CAT_UI));
    bool observed_failure = false;
    for (unsigned int i = 0u; i < 200u; ++i) {
        inq_audio_update(live, 10u);
        SDL_Delay(10u);
        if (!inq_audio_play_named_sfx_cat(live, "corrupt", 100u, INQ_AUDIO_CAT_UI)) {
            observed_failure = true;
            break;
        }
    }
    CHECK(observed_failure);

    CHECK(inq_audio_play_sfx_path_cat(live, "audio/environment/corrupt.wav",
                                     100u, INQ_AUDIO_CAT_UI));
    observed_failure = false;
    for (unsigned int i = 0u; i < 200u; ++i) {
        inq_audio_update(live, 10u);
        SDL_Delay(10u);
        if (!inq_audio_play_sfx_path_cat(live, "audio/environment/corrupt.wav",
                                        100u, INQ_AUDIO_CAT_UI)) {
            observed_failure = true;
            break;
        }
    }
    CHECK(observed_failure);

    CHECK(inq_audio_play_sfx_path_cat(live, "audio/environment/corrupt.ogg",
                                     100u, INQ_AUDIO_CAT_UI) == inq_audio_ogg_supported());
    observed_failure = false;
    for (unsigned int i = 0u; i < 200u; ++i) {
        inq_audio_update(live, 10u);
        SDL_Delay(10u);
        if (!inq_audio_play_sfx_path_cat(live, "audio/environment/corrupt.ogg",
                                        100u, INQ_AUDIO_CAT_UI)) {
            observed_failure = true;
            break;
        }
    }
    CHECK(observed_failure);

    for (unsigned int i = 0u; i < BURST_COUNT; ++i) {
        char vpath[sizeof "audio/environment/" + sizeof burst_names[0] - 1u];
        (void)snprintf(vpath, sizeof vpath, "audio/environment/%.15s", burst_names[i]);
        CHECK(inq_audio_play_sfx_path_cat(live, vpath, 100u, INQ_AUDIO_CAT_UI));
    }
    for (unsigned int i = 0u; i < 4u; ++i)
        CHECK(inq_audio_play_sfx_path_cat(live, "audio/environment/ogg_mix.wav",
                                         100u, INQ_AUDIO_CAT_OTHER));
    for (unsigned int i = 0u; i < 200u && inq_audio_active_voice_count(live) != 4u; ++i) {
        inq_audio_update(live, 10u);
        SDL_Delay(10u);
    }
    CHECK(inq_audio_active_voice_count(live) == 4u);
    inq_audio_reset_session(live);
    CHECK(inq_audio_active_voice_count(live) == 0u);

    mix.ui_vol = 100u;
    inq_audio_set_mix(live, &mix);
    for (unsigned int i = 0u; i < 5u; ++i) {
        SDL_Delay(10u);
        inq_audio_update(live, 10u);
    }
    CHECK(inq_audio_active_voice_count(live) == 0u);

    CHECK(inq_audio_play_sfx_path_cat(live, "audio/environment/simple_mix.wav",
                                     100u, INQ_AUDIO_CAT_UI));
    for (unsigned int i = 0u; i < 200u; ++i) {
        SDL_Delay(10u);
        inq_audio_update(live, 10u);
        if (inq_audio_active_voice_count(live) == 1u)
            break;
    }
    CHECK(inq_audio_active_voice_count(live) == 1u);

    result = 0;
cleanup:
    inq_audio_destroy(live);
    inq_audio_destroy(audio);
    if (has_fixture_dir) {
        (void)remove(path);
        (void)rmdir(dir);
    }
    free(path);
    free(dir);
    free(root);
    return result;
}

static int test_zone_budget_no_thrash(bool skip_on_unsupported)
{
    static const uint8_t ambient[] =
        "<infos>"
        "<info name=\"big_pri\"><sound loop=\"simple\" volume=\"100\">pri_big</sound></info>"
        "<info name=\"ov_keep\" exclusive=\"false\">"
        "<sound loop=\"simple\" volume=\"100\">ov_ramp</sound>"
        "<sound loop=\"none\" repeat=\"100\" volume=\"100\">missing_periodic</sound></info>"
        "</infos>";
    const char *const zones[] = {"ov_keep", "big_pri"};
    char *root = resolve_audio_temp_root();
    if (!root) {
        fputs("SKIP audio zone budget test: /srv/storage/tmp unavailable\n", stderr);
        return skip_on_unsupported ? INQ_TEST_SKIP_RC : 0;
    }
    int result = 1;
    struct inq_audio *audio = NULL;
    size_t dir_cap = strlen(root) + sizeof "/inq-audio-XXXXXX";
    size_t path_cap = dir_cap + sizeof "/01_audio_environment.dat" - 1u;
    char *dir = malloc(dir_cap);
    char *path = malloc(path_cap);
    bool has_fixture_dir = false;
    uint8_t *big = malloc(44u + 680000u);
    uint8_t ramp[44u + 8192u * 4u];
    int16_t mix_1[1024u * 2u], mix_2[1024u * 2u];

    CHECK(big != NULL && dir != NULL && path != NULL);
    wav_header(big, 1u, 1u, 8000u, 8u, 680000u);
    memset(big + 44u, 0x80, 680000u);
    wav_header(ramp, 1u, 2u, 44100u, 16u, 8192u * 4u);
    for (size_t i = 0u; i < 8192u; ++i) {
        uint16_t sample = (uint16_t)(1000u + i);
        write_le16(ramp + 44u + i * 4u, sample);
        write_le16(ramp + 46u + i * 4u, sample);
    }
    const struct audio_fixture_file files[] = {
        {"pri_big.wav", big, 44u + 680000u, 0u},
        {"ov_ramp.wav", ramp, sizeof ramp, 0u},
        {"ambientaudioinfo.txt", ambient, sizeof ambient - 1u, sizeof "audio/environment"},
    };
    (void)snprintf(dir, dir_cap, "%s/inq-audio-XXXXXX", root);
    has_fixture_dir = mkdtemp(dir) != NULL;
    CHECK(has_fixture_dir);
    (void)snprintf(path, path_cap, "%s/01_audio_environment.dat", dir);
    CHECK(write_audio_fixture(path, files, sizeof files / sizeof files[0], NULL));
    audio = inq_audio_create(dir, 100u, 100u, 100u, true);
    CHECK(audio != NULL);

    CHECK(!inq_audio_sync_zones(audio, zones, 2u, false));
    inq_audio_mix_frames(audio, mix_1, 1024u);
    for (size_t i = 0u; i < 2u; ++i) {
        CHECK(!inq_audio_sync_zones(audio, zones, 2u, false));
        inq_audio_update(audio, 16u);
    }
    for (size_t i = 0u; i < 2u; ++i) {
        inq_audio_update(audio, UINT32_MAX);
        CHECK(inq_audio_active_voice_count(audio) == 0u);
    }
    inq_audio_mix_frames(audio, mix_2, 1024u);
    CHECK(mix_1[0] >= 900 && mix_1[0] <= 1100);
    CHECK(mix_1[2046] >= 1923 && mix_1[2046] <= 2123);
    CHECK(mix_2[0] >= 1900 && mix_2[0] <= 2150 && mix_2[0] > mix_1[0] + 900);

    result = 0;
cleanup:
    inq_audio_destroy(audio);
    if (has_fixture_dir) {
        (void)remove(path);
        (void)rmdir(dir);
    }
    free(big);
    free(path);
    free(dir);
    free(root);
    return result;
}

static int test_live_patch_and_priority(bool skip_on_unsupported)
{
    char *root = resolve_audio_temp_root();
    if (!root) {
        fputs("SKIP audio live patch test: /srv/storage/tmp unavailable\n", stderr);
        return skip_on_unsupported ? INQ_TEST_SKIP_RC : 0;
    }

    static const char *const archives[] = {
        "01_audio_environment.dat", "01_audio_ui.dat", "02_patch.dat",
    };
    static const int16_t samples[] = {-4000, -2000, 1000, 4000};
    enum { wav_bytes = 44100u * 4u, wav_size = 44u + wav_bytes };
    int result = 1;
    struct inq_audio *live = NULL;
    size_t dir_cap = strlen(root) + sizeof "/inq-audio-XXXXXX";
    size_t path_cap = dir_cap + sizeof "/01_audio_environment.dat" - 1u;
    char *dir = malloc(dir_cap);
    char *path = malloc(path_cap);
    uint8_t (*wavs)[wav_size] = malloc(sizeof samples / sizeof samples[0] * sizeof *wavs);
    bool has_fixture_dir = false;
    int16_t mix[64u * 2u];

    CHECK(dir != NULL && path != NULL && wavs != NULL);
    for (size_t i = 0u; i < sizeof samples / sizeof samples[0]; ++i) {
        wav_header(wavs[i], 1u, 2u, 44100u, 16u, wav_bytes);
        for (size_t pos = 0u; pos < wav_bytes; pos += 2u)
            write_le16(wavs[i] + 44u + pos, (uint16_t)samples[i]);
    }
    const struct audio_fixture_file environment[] = {
        {"same.wav", wavs[0], wav_size, 0u},
    };
    const struct audio_fixture_file ui[] = {
        {"same.wav", wavs[1], wav_size, 0u},
        {"cold.wav", wavs[2], wav_size, 0u},
    };
    const struct audio_fixture_file patch[] = {
        {"same.wav", wavs[3], wav_size, 0u},
    };
    (void)snprintf(dir, dir_cap, "%s/inq-audio-XXXXXX", root);
    has_fixture_dir = mkdtemp(dir) != NULL;
    CHECK(has_fixture_dir);
    (void)snprintf(path, path_cap, "%s/%s", dir, archives[0]);
    CHECK(write_audio_fixture(path, environment, 1u, NULL));
    (void)snprintf(path, path_cap, "%s/%s", dir, archives[1]);
    CHECK(write_audio_fixture(path, ui, 2u, "audio/ui"));
    (void)snprintf(path, path_cap, "%s/%s", dir, archives[2]);
    CHECK(write_audio_fixture(path, patch, 1u, "audio/ui"));

    SDL_setenv("SDL_AUDIODRIVER", "dummy", 0);
    live = inq_audio_create(dir, 100u, 100u, 100u, false);
    CHECK(live != NULL);
    inq_audio_set_paused(live, true);
    CHECK(inq_audio_play_sfx_path(live, "audio/environment/same.wav", 100u));
    for (unsigned int i = 0u; i < 200u; ++i) {
        inq_audio_update(live, 0u);
        if (inq_audio_active_voice_count(live) == 1u)
            break;
        SDL_Delay(10u);
    }
    CHECK(inq_audio_active_voice_count(live) == 1u);

    inq_audio_reset_session(live);
    CHECK(inq_audio_play_named_sfx(live, "same", 100u));
    for (unsigned int i = 0u; i < 200u; ++i) {
        inq_audio_update(live, 0u);
        if (inq_audio_active_voice_count(live) == 1u)
            break;
        SDL_Delay(10u);
    }
    CHECK(inq_audio_active_voice_count(live) == 1u);
    inq_audio_set_paused(live, false);
    inq_audio_mix_frames(live, mix, 64u);
    CHECK(mix[0] == 4000 && mix[1] == 4000);

    inq_audio_reset_session(live);
    inq_audio_set_paused(live, true);
    CHECK(inq_audio_play_sfx_path(live, "audio/ui/cold.wav", 50u));
    CHECK(inq_audio_play_sfx_path(live, "audio/ui/cold.wav", 100u));
    for (unsigned int i = 0u; i < 200u; ++i) {
        inq_audio_update(live, 0u);
        if (inq_audio_active_voice_count(live) == 2u)
            break;
        SDL_Delay(10u);
    }
    CHECK(inq_audio_active_voice_count(live) == 2u);
    inq_audio_set_paused(live, false);
    inq_audio_mix_frames(live, mix, 64u);
    CHECK(mix[0] == 1500 && mix[1] == 1500);

    result = 0;
cleanup:
    inq_audio_destroy(live);
    if (has_fixture_dir) {
        for (size_t i = 0u; i < sizeof archives / sizeof archives[0]; ++i) {
            (void)snprintf(path, path_cap, "%s/%s", dir, archives[i]);
            (void)remove(path);
        }
        (void)rmdir(dir);
    }
    free(wavs);
    free(path);
    free(dir);
    free(root);
    return result;
}

static int test_sdl_device(void)
{
    int result = 1;
    struct inq_audio *a = NULL;
    int16_t samples[128] = {1000, -1000};
    const struct inq_audio_pcm clip = {samples, 64u};

    SDL_setenv("SDL_AUDIODRIVER", "dummy", 0);
    a = inq_audio_create(NULL, 100u, 100u, 100u, false);
    CHECK(a != NULL && inq_audio_device_open(a));

    inq_audio_set_paused(a, true);
    CHECK(inq_audio_play_pcm_copy(a, &clip, 100u));
    SDL_Delay(50u);
    inq_audio_update(a, 0u);
    CHECK(inq_audio_active_voice_count(a) == 1u);

    inq_audio_set_paused(a, false);
    for (unsigned int i = 0u; i < 80u; ++i) {
        SDL_Delay(10u);
        inq_audio_update(a, 0u);
        if (inq_audio_active_voice_count(a) == 0u)
            break;
    }
    CHECK(inq_audio_active_voice_count(a) == 0u);

    inq_audio_set_cutscene_active(a, true);
    CHECK(inq_audio_push_cutscene_pcm(a, samples, 64u) == 64u);
    for (unsigned int i = 0u; i < 80u && inq_audio_cutscene_queued_frames(a) > 0u; ++i)
        SDL_Delay(10u);
    CHECK(inq_audio_cutscene_queued_frames(a) == 0u);

    result = 0;
cleanup:
    inq_audio_destroy(a);
    return result;
}

static bool only_town_and_fire(const char *zone_name, void *opaque)
{
    (void)opaque;
    return strcmp(zone_name, "ohen") == 0 || strcmp(zone_name, "Hillbrandt") == 0;
}

static bool only_town_fire_lava(const char *zone_name, void *opaque)
{
    return only_town_and_fire(zone_name, opaque) || strcmp(zone_name, "lava") == 0;
}

static int test_world_audio(void)
{
    int result = 1;
    struct inq_world *w = calloc(1u, sizeof *w);
    struct inq_world_audio_cue cue;
    const char *zones[4];
    bool in_combat = true;

    CHECK(w != NULL);
    const uint64_t digest = inq_world_digest(w);
    for (uint32_t i = 0u; i < 40u; ++i)
        inq_world_push_audio_cue(w, INQ_SFX_SCRIPT_SOUND, i, "cue");
    CHECK(inq_world_digest(w) == digest);
    CHECK(w->audio_cue_count == INQ_WORLD_AUDIO_QUEUE_MAX);
    for (uint32_t i = 8u; i < 40u; ++i) {
        CHECK(inq_world_pop_audio_cue(w, &cue));
        CHECK(cue.kind == INQ_SFX_SCRIPT_SOUND && cue.param == i);
        CHECK(strcmp(cue.name, "cue") == 0);
    }
    CHECK(!inq_world_pop_audio_cue(w, &cue));
    CHECK(inq_world_audio_zones(w, zones, 4u, NULL, NULL, &in_combat) == 0u && !in_combat);
    memcpy(w->level_name, "town", sizeof "town");
    CHECK(inq_world_audio_zones(w, zones, 4u, NULL, NULL, &in_combat) == 1u);
    CHECK(strcmp(zones[0], "town") == 0 && !in_combat);

    struct inq_map_rect inside_rect = {0, 0, 200, 200};
    struct inq_map_region regs[6] = {
        {.name = "Hillbrandt"},
        {.name = "trig1", .rects = &inside_rect, .rect_count = 1u},
        {.name = "trig2", .rects = &inside_rect, .rect_count = 1u},
        {.name = "trig3", .rects = &inside_rect, .rect_count = 1u},
        {.name = "trig4", .rects = &inside_rect, .rect_count = 1u},
        {.name = "ohen", .rects = &inside_rect, .rect_count = 1u},
    };
    w->player_x = 100;
    w->player_y = 100;
    w->has_level_map = true;
    w->level_map.regions = regs;
    w->level_map.region_count = 6u;
    CHECK(inq_world_audio_zones(w, zones, 4u, only_town_and_fire, NULL, NULL) == 2u);
    CHECK(strcmp(zones[0], "ohen") == 0 && strcmp(zones[1], "Hillbrandt") == 0);

    struct inq_map_region regs_tight[3] = {
        {.name = "Hillbrandt"},
        {.name = "ohen", .rects = &inside_rect, .rect_count = 1u},
        {.name = "lava", .rects = &inside_rect, .rect_count = 1u},
    };
    w->level_map.regions = regs_tight;
    w->level_map.region_count = 3u;
    CHECK(inq_world_audio_zones(w, zones, 2u, only_town_fire_lava, NULL, NULL) == 2u);
    CHECK(strcmp(zones[0], "ohen") == 0 && strcmp(zones[1], "Hillbrandt") == 0);

    struct inq_map_region regs_order[2] = {
        {.name = "town", .rects = &inside_rect, .rect_count = 1u},
        {.name = "ohen", .rects = &inside_rect, .rect_count = 1u},
    };
    w->level_map.regions = regs_order;
    w->level_map.region_count = 2u;
    CHECK(inq_world_audio_zones(w, zones, 2u, NULL, NULL, NULL) == 2u);
    CHECK(strcmp(zones[0], "town") == 0 && strcmp(zones[1], "ohen") == 0);

    w->has_level_map = false;
    w->level_map = (struct inq_map){0};
    w->hp = 100;
    w->max_hp = 100;
    w->combat_rng = 1u;
    w->str = 20;
    w->npc_count = 2u;
    w->npcs[0] = (struct inq_world_npc){
        .x = 120, .y = 100, .hp = 500, .max_hp = 500, .map_index = 10u,
        .id = "bat01", .sfx_hit = "bat/hit", .sfx_death = "bat/death"
    };
    w->npcs[1] = (struct inq_world_npc){
        .x = 120, .y = 100, .hp = 500, .max_hp = 500, .map_index = 11u,
        .id = "empty"
    };
    CHECK(inq_world_segment_walkable(w, w->player_x, w->player_y, 120, 100));
    w->attack_cd = 0;
    CHECK(inq_world_combat_attack_npc(w, 0u));
    CHECK(inq_world_pop_audio_cue(w, &cue) && cue.kind == INQ_SFX_MELEE_SWING);
    CHECK(inq_world_pop_audio_cue(w, &cue) && cue.kind == INQ_SFX_MELEE_HIT &&
          strcmp(cue.name, "bat/hit") == 0);

    w->attack_cd = 0;
    w->npcs[0].hp = 1;
    CHECK(inq_world_combat_attack_npc(w, 0u));
    CHECK(inq_world_pop_audio_cue(w, &cue) && cue.kind == INQ_SFX_MELEE_SWING);
    CHECK(inq_world_pop_audio_cue(w, &cue) && cue.kind == INQ_SFX_NPC_DEATH &&
          strcmp(cue.name, "bat/death") == 0);

    w->attack_cd = 0;
    CHECK(inq_world_combat_attack_npc(w, 1u));
    CHECK(inq_world_pop_audio_cue(w, &cue) && cue.kind == INQ_SFX_MELEE_SWING);
    CHECK(inq_world_pop_audio_cue(w, &cue) && cue.kind == INQ_SFX_MELEE_HIT &&
          cue.name[0] == '\0');

    w->attack_cd = 0;
    w->npcs[1].hp = 1;
    CHECK(inq_world_combat_attack_npc(w, 1u));
    CHECK(inq_world_pop_audio_cue(w, &cue) && cue.kind == INQ_SFX_MELEE_SWING);
    CHECK(inq_world_pop_audio_cue(w, &cue) && cue.kind == INQ_SFX_NPC_DEATH &&
          cue.name[0] == '\0');

    result = 0;
cleanup:
    if (w)
        free(w->level_deltas);
    free(w);
    return result;
}

static bool same_name(const char *a, const char *b)
{
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b))
            return false;
        ++a;
        ++b;
    }
    return *a == *b;
}

static bool mounted_zone_filter(const char *zone_name, void *opaque)
{
    return inq_audio_has_zone((const struct inq_audio *)opaque, zone_name);
}

static bool world_has_zone(const struct inq_world *w, const struct inq_audio *a,
                           const char *name)
{
    const char *zones[32];
    size_t count = inq_world_audio_zones(w, zones, sizeof zones / sizeof zones[0],
                                        mounted_zone_filter, (void *)a, NULL);
    for (size_t i = 0u; i < count; ++i) {
        if (same_name(zones[i], name))
            return true;
    }
    return false;
}

static int test_mounted_wav_to_ogg_upgrade(const char *gamedata_dir)
{
    static const char prefix[] = "audio/environment/";
    static const uint8_t ambient[] =
        "<infos><info name=\"upgrade_zone\">"
        "<sound loop=\"simple\" volume=\"100\">fill_a1</sound>"
        "<sound loop=\"simple\" volume=\"100\">fill_a2</sound>"
        "<sound loop=\"simple\" from=\"0\" to=\"12\" volume=\"100\">fill_b</sound>"
        "<sound loop=\"ogg\" volume=\"100\">target</sound></info></infos>";
    char *root = resolve_audio_temp_root();
    if (!root) {
        fputs("SKIP mounted WAV-to-Ogg upgrade test: /srv/storage/tmp unavailable\n", stderr);
        return 0;
    }

    int result = 1;
    struct inq_vfs *vfs = inq_vfs_create();
    struct inq_audio *audio = NULL;
    uint8_t *ogg_data = NULL;
    size_t ogg_size = 0u, ogg_needed = 0u;
    uint8_t *fillers[3] = {NULL};
    uint8_t *target_wav = NULL;
    size_t dir_cap = strlen(root) + sizeof "/inq-audio-XXXXXX";
    size_t path_cap = dir_cap + sizeof "/01_audio_environment.dat" - 1u;
    char *dir = malloc(dir_cap);
    char *path = malloc(path_cap);
    bool has_fixture_dir = false;
    int16_t tmp_buf[4097u * INQ_AUDIO_CHANNELS];
    int16_t mix[1024u * INQ_AUDIO_CHANNELS];

    CHECK(vfs != NULL && dir != NULL && path != NULL);
    CHECK(inq_vfs_mount_gamedata(vfs, gamedata_dir, NULL) == INQ_VFS_OK);
    for (size_t a = 0u; a < inq_vfs_archive_count(vfs) && !ogg_data; ++a) {
        const struct inq_drpk *archive = inq_vfs_archive(vfs, a);
        for (size_t i = 0u; i < inq_drpk_entry_count(archive); ++i) {
            char candidate[INQ_VFS_PATH_MAX];
            if (inq_drpk_entry_path(archive, i, candidate, sizeof candidate) != INQ_VFS_OK ||
                strncmp(candidate, prefix, sizeof prefix - 1u) != 0)
                continue;
            size_t len = strlen(candidate);
            if (len < sizeof prefix + 4u || strcmp(candidate + len - 4u, ".ogg") != 0)
                continue;
            if (inq_vfs_read_alloc(vfs, candidate, &ogg_data, &ogg_size) != INQ_VFS_OK)
                continue;
            struct inq_audio_ogg *ogg = inq_audio_ogg_open_copy(ogg_data, ogg_size);
            if (ogg && inq_audio_ogg_read_frames(ogg, tmp_buf, 4097u, false) == 4097u)
                ogg_needed = inq_audio_ogg_mem_bytes(ogg) + 65536u * 4u;
            inq_audio_ogg_close(ogg);
            if (ogg_needed >= 640u * 1024u && ogg_needed <= 11u * 1024u * 1024u)
                break;
            ogg_needed = 0u;
            free(ogg_data);
            ogg_data = NULL;
        }
    }
    CHECK(ogg_data != NULL);
    inq_vfs_destroy(vfs);
    vfs = NULL;

    const size_t budget = 14u * 1024u * 1024u;
    const size_t headroom = 64u * 1024u;
    /* At hour 12 the Ogg fits only after releasing the target WAV slot. */
    const size_t target_free_at_12 = (ogg_needed + headroom) & ~(size_t)3u;
    const size_t a_decoded = budget - target_free_at_12;
    const size_t a1_decoded = (a_decoded / 2u) & ~(size_t)3u;
    const size_t a2_decoded = a_decoded - a1_decoded;
    const uint32_t filler_frames[] = {
        (uint32_t)(a1_decoded / 4u), (uint32_t)(a2_decoded / 4u), 32768u
    };
    const uint32_t wav_bytes = 65536u * 4u;
    CHECK(wav_bytes < ogg_needed - headroom);
    CHECK(a_decoded + filler_frames[2] * 4u > budget - ogg_needed);
    CHECK(a_decoded + wav_bytes > budget - ogg_needed);

    for (size_t i = 0u; i < sizeof fillers / sizeof fillers[0]; ++i) {
        uint32_t frames = filler_frames[i];
        fillers[i] = calloc(1u, 44u + frames + (frames & 1u));
        CHECK(fillers[i] != NULL);
        wav_header(fillers[i], 1u, 1u, 44100u, 8u, frames);
        memset(fillers[i] + 44u, 0x80, frames);
    }
    target_wav = malloc(44u + wav_bytes);
    CHECK(target_wav != NULL);
    wav_header(target_wav, 1u, 2u, 44100u, 16u, wav_bytes);
    for (size_t i = 0u; i < wav_bytes; i += 2u)
        write_le16(target_wav + 44u + i, 12000u);

    const struct audio_fixture_file files[] = {
        {"fill_a1.wav", fillers[0], 44u + filler_frames[0] + (filler_frames[0] & 1u), 0u},
        {"fill_a2.wav", fillers[1], 44u + filler_frames[1] + (filler_frames[1] & 1u), 0u},
        {"fill_b.wav", fillers[2], 44u + filler_frames[2], 0u},
        {"target.wav", target_wav, 44u + wav_bytes, 0u},
        {"target.ogg", ogg_data, (uint32_t)ogg_size, 0u},
        {"ambientaudioinfo.txt", ambient, sizeof ambient - 1u, sizeof "audio/environment"},
    };
    (void)snprintf(dir, dir_cap, "%s/inq-audio-XXXXXX", root);
    has_fixture_dir = mkdtemp(dir) != NULL;
    CHECK(has_fixture_dir);
    (void)snprintf(path, path_cap, "%s/01_audio_environment.dat", dir);
    CHECK(write_audio_fixture(path, files, sizeof files / sizeof files[0], NULL));
    audio = inq_audio_create(dir, 100u, 100u, 100u, true);
    CHECK(audio != NULL);

    const char *zones[] = {"upgrade_zone"};
    CHECK(inq_audio_sync_zones_at_hour(audio, 0u, zones, 1u, false));
    CHECK(strcmp(inq_audio_current_ambient(audio), "target") == 0);
    inq_audio_mix_frames(audio, mix, 1024u);
    for (size_t i = 0u; i < sizeof mix / sizeof mix[0]; ++i)
        CHECK(mix[i] == 12000);

    inq_audio_set_hour(audio, 12u);
    CHECK(strcmp(inq_audio_current_ambient(audio), "target") == 0);
    bool changed = false;
    for (size_t block = 0u; block < 4u && !changed; ++block) {
        inq_audio_update(audio, 0u);
        inq_audio_mix_frames(audio, mix, 1024u);
        for (size_t i = 0u; i < sizeof mix / sizeof mix[0]; ++i) {
            if (mix[i] != 12000) {
                changed = true;
                break;
            }
        }
    }
    CHECK(changed);
    CHECK(strcmp(inq_audio_current_ambient(audio), "target") == 0);

    result = 0;
cleanup:
    inq_audio_destroy(audio);
    inq_vfs_destroy(vfs);
    if (has_fixture_dir) {
        (void)remove(path);
        (void)rmdir(dir);
    }
    free(ogg_data);
    free(target_wav);
    for (size_t i = 0u; i < sizeof fillers / sizeof fillers[0]; ++i)
        free(fillers[i]);
    free(path);
    free(dir);
    free(root);
    return result;
}

static int test_mounted(const char *gd)
{
    int result = 1;
    struct inq_audio *a = NULL;
    struct inq_audio *live = NULL;
    struct inq_vfs *vfs = NULL;
    char *music_archive = NULL;
    int16_t *long_mix = NULL;
    uint8_t *ogg_buf = NULL;
    struct inq_audio_ogg *ogg = NULL;
    struct inq_world *w = NULL;
    struct inq_world_save snap = {0};
    const char *const zones[] = {"ohen", "Hillbrandt"};
    int16_t mixed[512u * INQ_AUDIO_CHANNELS];

#if defined(INQ_HAVE_VORBISFILE) && INQ_HAVE_VORBISFILE
    CHECK(inq_audio_ogg_supported());
    CHECK(SDL_setenv("SDL_AUDIODRIVER", "dummy", 1) == 0);
    live = inq_audio_create(gd, 100u, 100u, 100u, false);
    CHECK(live != NULL);
    CHECK(inq_audio_play_music(live, "schwarzwald"));
    CHECK(inq_audio_current_music(live)[0] == '\0');
    for (size_t i = 0u; i < 200u && inq_audio_current_music(live)[0] == '\0'; ++i) {
        inq_audio_update(live, 16u);
        SDL_Delay(10u);
    }
    SDL_Delay(120u);
    CHECK(inq_audio_device_open(live));
    CHECK(same_name(inq_audio_current_music(live), "schwarzwald"));
    inq_audio_set_paused(live, true);
    CHECK(inq_audio_play_named_sfx(live, "priroda_den", 100u));
    CHECK(inq_audio_active_voice_count(live) == 0u);
    for (size_t i = 0u; i < 200u; ++i) {
        inq_audio_update(live, 0u);
        if (inq_audio_active_voice_count(live) > 0u)
            break;
        SDL_Delay(10u);
    }
    CHECK(inq_audio_active_voice_count(live) > 0u);
    inq_audio_reset_session(live);
    inq_audio_set_paused(live, false);
    CHECK(inq_audio_sync_zones(live, zones, 2u, false));
    for (size_t i = 0u; i < 200u &&
         (inq_audio_current_ambient(live)[0] == '\0' ||
          inq_audio_current_overlay(live)[0] == '\0'); ++i) {
        inq_audio_update(live, 16u);
        SDL_Delay(10u);
    }
    CHECK(inq_audio_current_ambient(live)[0] != '\0' &&
          inq_audio_current_overlay(live)[0] != '\0');
    inq_audio_destroy(live);
    live = NULL;
#else
    CHECK(!inq_audio_ogg_supported());
#endif
    a = inq_audio_create(gd, 80u, 80u, 80u, true);
    CHECK(a != NULL);
    CHECK(inq_audio_has_zone(a, "Hillbrandt"));
    CHECK(inq_audio_has_zone(a, "ohen"));
    CHECK(!inq_audio_has_zone(a, "no_such_zone"));
    bool ogg_supported = inq_audio_ogg_supported();
    bool synced = inq_audio_sync_zones(a, zones, 2u, false);
    CHECK(synced == ogg_supported);
    const char *expected_music = ogg_supported ? "Mesto1" : "";
    const char *expected_ambient = ogg_supported ? "vesnice_den" : "";
    CHECK(same_name(inq_audio_current_music(a), expected_music));
    CHECK(same_name(inq_audio_current_ambient(a), expected_ambient));
    CHECK(same_name(inq_audio_current_overlay(a), "fire"));
    CHECK(inq_audio_sync_zones(a, zones, 2u, false) == synced);
    CHECK(same_name(inq_audio_current_music(a), expected_music));
    CHECK(same_name(inq_audio_current_ambient(a), expected_ambient));
    CHECK(same_name(inq_audio_current_overlay(a), "fire"));
    if (ogg_supported) {
        inq_audio_set_hour(a, 7u);
        CHECK(same_name(inq_audio_current_ambient(a), "vesnice_rano"));
        inq_audio_set_hour(a, 20u);
        CHECK(same_name(inq_audio_current_ambient(a), "vesnice_vecer"));
        inq_audio_set_hour(a, 23u);
        CHECK(same_name(inq_audio_current_ambient(a), "vesnice_noc"));
        inq_audio_set_hour(a, 24u);
        CHECK(inq_audio_hour(a) == 0u);
        CHECK(same_name(inq_audio_current_ambient(a), "vesnice_noc"));
        inq_audio_set_hour(a, 12u);
        CHECK(same_name(inq_audio_current_ambient(a), "vesnice_den"));
    } else {
        inq_audio_set_hour(a, 23u);
        CHECK(inq_audio_current_ambient(a)[0] == '\0');
        CHECK(same_name(inq_audio_current_overlay(a), "fire"));
        inq_audio_set_hour(a, 12u);
    }

    CHECK(same_name(inq_audio_current_overlay(a), "fire"));
    inq_audio_mix_frames(a, mixed, 512u);
    CHECK(has_signal(mixed, 512u * INQ_AUDIO_CHANNELS));
    inq_audio_update(a, 50u);
    inq_audio_mix_frames(a, mixed, 512u);
    CHECK(has_signal(mixed, 512u * INQ_AUDIO_CHANNELS));

    if (ogg_supported) {
        CHECK(test_mounted_wav_to_ogg_upgrade(gd) == 0);
        CHECK(inq_audio_sync_zones(a, zones, 2u, true));
        CHECK(same_name(inq_audio_current_music(a), "boj1"));
        long_mix = malloc(40000u * INQ_AUDIO_CHANNELS * sizeof *long_mix);
        CHECK(long_mix != NULL);
        /* Isolate the music stream from looping ambient samples. */
        inq_audio_set_volumes(a, 80u, 80u, 0u);
        inq_audio_mix_frames(a, long_mix, 40000u);
        CHECK(has_signal(long_mix + 32768u * INQ_AUDIO_CHANNELS,
                         (40000u - 32768u) * INQ_AUDIO_CHANNELS));
        inq_audio_set_volumes(a, 80u, 80u, 80u);

        static const char archive_suffix[] = "/01_audio_music.dat";
        size_t gd_len = strlen(gd);
        CHECK(gd_len <= SIZE_MAX - sizeof archive_suffix);
        music_archive = malloc(gd_len + sizeof archive_suffix);
        CHECK(music_archive != NULL);
        memcpy(music_archive, gd, gd_len);
        memcpy(music_archive + gd_len, archive_suffix, sizeof archive_suffix);
        vfs = inq_vfs_create();
        CHECK(vfs != NULL);
        CHECK(inq_vfs_mount_archive(vfs, music_archive) == INQ_VFS_OK);
        size_t ogg_len = 0u;
        size_t needed = 0u;
        CHECK(inq_vfs_read_alloc(vfs, "audio/music/schwarzwald.ogg",
                                 &ogg_buf, &ogg_len) == INQ_VFS_OK);
        CHECK(inq_audio_ogg_open_take_budget_ex(&ogg_buf, ogg_len, true, 0u,
                                               32768u * 4u, 4096u, &needed,
                                               &ogg) == INQ_AUDIO_LOAD_BUDGET);
        CHECK(needed > 0u && ogg == NULL && ogg_buf == NULL);
    }

    const char *const forest_only[] = {"les2"};
    const char *const fire_forest[] = {"ohen", "les2"};
    if (ogg_supported) {
        CHECK(inq_audio_sync_zones_at_hour(a, 7u, fire_forest, 2u, false));
        CHECK(inq_audio_hour(a) == 7u);
        CHECK(same_name(inq_audio_current_overlay(a), "fire"));
    }
    CHECK(inq_audio_sync_zones(a, forest_only, 1u, false) == ogg_supported);
    CHECK(same_name(inq_audio_current_overlay(a), "trees"));
    CHECK(inq_audio_sync_zones(a, fire_forest, 2u, false) == ogg_supported);
    CHECK(same_name(inq_audio_current_overlay(a), "fire"));
    inq_audio_mix_frames(a, mixed, 512u);
    CHECK(has_signal(mixed, 512u * INQ_AUDIO_CHANNELS));

    while (inq_audio_active_voice_count(a) > 0u)
        inq_audio_mix_frames(a, mixed, 512u);

    const char *const cursed[] = {"ProkletyDum"};
    (void)inq_audio_sync_zones(a, cursed, 1u, false);
    inq_audio_update(a, 16u);
    CHECK(inq_audio_active_voice_count(a) > 0u);

    /* Clear the background tracks so only voices contribute to this mix. */
    CHECK(inq_audio_sync_zones(a, NULL, 0u, false));
    while (inq_audio_active_voice_count(a) > 0u)
        inq_audio_mix_frames(a, mixed, 512u);
    CHECK(inq_audio_play_sfx_path(a, "audio/ui/default_sound.wav", 100u));
    CHECK(inq_audio_play_sfx_path(a, "audio/environment/bars1_close.wav", 100u));
    CHECK(inq_audio_play_sfx_path(a, "audio/spells/blesk.wav", 100u));
    CHECK(inq_audio_play_sfx_path(a, "audio/weapons/long_blade1.wav", 100u));
    CHECK(inq_audio_play_named_sfx(a, "default_sound", 100u));
    inq_audio_mix_frames(a, mixed, 512u);
    CHECK(has_signal(mixed, 512u * INQ_AUDIO_CHANNELS));

    if (ogg_supported) {
        while (inq_audio_active_voice_count(a) > 0u)
            inq_audio_mix_frames(a, mixed, 512u);
        CHECK(inq_audio_play_named_sfx(a, "priroda_den", 100u));
        CHECK(inq_audio_active_voice_count(a) > 0u);
        inq_audio_mix_frames(a, mixed, 512u);
        CHECK(has_signal(mixed, 512u * INQ_AUDIO_CHANNELS));
        CHECK(inq_audio_sync_zones(a, zones, 2u, false));
        inq_audio_reset_session(a);
        CHECK(inq_audio_active_voice_count(a) == 0u);
        CHECK(inq_audio_current_music(a)[0] == '\0');
        CHECK(inq_audio_current_ambient(a)[0] == '\0');
        CHECK(inq_audio_current_overlay(a)[0] == '\0');
    }

    w = calloc(1u, sizeof *w);
    CHECK(w != NULL);
    CHECK(inq_world_init(w, gd, "hillbrandt", false, 0, 0, 800u, 600u));
    const struct inq_world_npc *npc = NULL;
    for (size_t i = 0u; i < w->npc_count; ++i) {
        const struct inq_world_npc *candidate = &w->npcs[i];
        if (candidate->sfx_hit[0] && candidate->sfx_death[0] &&
            strstr(candidate->sfx_hit, "bandit") == NULL &&
            strstr(candidate->sfx_death, "bandit") == NULL) {
            npc = candidate;
            break;
        }
    }
    CHECK(npc != NULL);
    size_t map_index = npc->map_index;
    char sfx_hit[sizeof npc->sfx_hit];
    char sfx_death[sizeof npc->sfx_death];
    memcpy(sfx_hit, npc->sfx_hit, sizeof sfx_hit);
    memcpy(sfx_death, npc->sfx_death, sizeof sfx_death);
    char path[256];
    int written = snprintf(path, sizeof path, "audio/characters/%s.wav", sfx_hit);
    CHECK(written >= 0 && (size_t)written < sizeof path);
    CHECK(inq_audio_play_sfx_path(a, path, 100u));
    written = snprintf(path, sizeof path, "audio/characters/%s.wav", sfx_death);
    CHECK(written >= 0 && (size_t)written < sizeof path);
    CHECK(inq_audio_play_sfx_path(a, path, 100u));

    CHECK(world_has_zone(w, a, "Hillbrandt"));
    w->player_x = 8400;
    w->player_y = 1050;
    CHECK(world_has_zone(w, a, "ohen"));
    w->player_x = 100;
    w->player_y = 100;
    CHECK(world_has_zone(w, a, "les2"));

    struct inq_world_audio_cue cue;
    while (inq_world_pop_audio_cue(w, &cue)) {
    }
    inq_world_push_audio_cue(w, INQ_SFX_SCRIPT_SOUND, 0u, "default_sound");
    CHECK(inq_world_change_level(w, "hillbrandt", false, 0, 0, 800u, 600u));
    CHECK(inq_world_pop_audio_cue(w, &cue) && cue.kind == INQ_SFX_SCRIPT_SOUND &&
          strcmp(cue.name, "default_sound") == 0);

    uint32_t seq_before = w->audio_reset_seq;
    CHECK(inq_world_save_capture(w, &snap));
    CHECK(inq_world_save_restore(w, &snap, 800u, 600u));
    CHECK(w->audio_reset_seq == seq_before + 1u);
    npc = NULL;
    for (size_t i = 0u; i < w->npc_count; ++i) {
        if (w->npcs[i].map_index == map_index) {
            npc = &w->npcs[i];
            break;
        }
    }
    CHECK(npc != NULL);
    CHECK(strcmp(npc->sfx_hit, sfx_hit) == 0);
    CHECK(strcmp(npc->sfx_death, sfx_death) == 0);

    result = 0;
cleanup:
    inq_audio_ogg_close(ogg);
    free(long_mix);
    free(ogg_buf);
    inq_vfs_destroy(vfs);
    free(music_archive);
    inq_world_save_free(&snap);
    inq_world_destroy(w);
    free(w);
    inq_audio_destroy(a);
    inq_audio_destroy(live);
    return result;
}

static int test_cutscene_pcm(void)
{
    int result = 1;
    struct inq_audio *a = inq_audio_create(NULL, 50u, 100u, 100u, true);
    int16_t world_samples[] = {30000, 30000, 30000, 30000};
    const struct inq_audio_pcm clip = {world_samples, 2u};
    const int16_t cutscene_samples[] = {
        20000, -20000, 20000, -20000, 20000, -20000, 20000, -20000
    };
    int16_t mixed[8];

    CHECK(a != NULL);
    CHECK(inq_audio_play_pcm_copy(a, &clip, 100u));
    CHECK(inq_audio_cutscene_free_frames(a) == 0u && inq_audio_cutscene_queued_frames(a) == 0u);
    inq_audio_set_cutscene_active(a, true);
    const size_t free0 = inq_audio_cutscene_free_frames(a);
    CHECK(free0 > 4u && inq_audio_cutscene_queued_frames(a) == 0u);
    CHECK(inq_audio_push_cutscene_pcm(a, cutscene_samples, 4u) == 4u);
    CHECK(inq_audio_cutscene_queued_frames(a) == 4u && inq_audio_cutscene_free_frames(a) == free0 - 4u);
    inq_audio_mix_frames(a, mixed, 4u);
    CHECK(inq_audio_cutscene_queued_frames(a) == 0u && inq_audio_cutscene_free_frames(a) == free0);
    for (size_t i = 0u; i < 8u; i += 2u)
        CHECK(mixed[i] == 10000 && mixed[i + 1u] == -10000);

    inq_audio_mix_frames(a, mixed, 2u);
    for (size_t i = 0u; i < 4u; ++i)
        CHECK(mixed[i] == 0);

    CHECK(inq_audio_push_cutscene_pcm(a, cutscene_samples, 2u) == 2u);
    inq_audio_set_paused(a, true);
    inq_audio_mix_frames(a, mixed, 2u);
    for (size_t i = 0u; i < 4u; ++i)
        CHECK(mixed[i] == 0);

    inq_audio_set_paused(a, false);
    inq_audio_set_cutscene_active(a, false);
    CHECK(inq_audio_cutscene_free_frames(a) == 0u && inq_audio_cutscene_queued_frames(a) == 0u);
    inq_audio_set_cutscene_active(a, true);
    inq_audio_mix_frames(a, mixed, 2u);
    for (size_t i = 0u; i < 4u; ++i)
        CHECK(mixed[i] == 0);

    result = 0;
cleanup:
    inq_audio_destroy(a);
    return result;
}

static int run_unit_tests(void)
{
    if (test_wav() || test_downsample_antialias() || test_ambient() || test_mixer() ||
        test_sdl_device() || test_world_audio() || test_category_mix() || test_cutscene_pcm())
        return 1;
    return 0;
}

static int run_mounted_tests(bool skip_if_unset)
{
    const char *gd = getenv("INQ_GAMEDATA");
    if (gd && *gd)
        return test_mounted(gd);
    printf("SKIP mounted audio checks (INQ_GAMEDATA not set)\n");
    return skip_if_unset ? INQ_TEST_SKIP_RC : 0;
}

int main(int argc, char **argv)
{
    if (argc == 1) {
        int result = run_unit_tests();
        if (result != 0)
            return result;
        result = test_zone_budget_no_thrash(false);
        if (result != 0)
            return result;
        result = test_live_patch_and_priority(false);
        if (result != 0)
            return result;
        return run_mounted_tests(false);
    }
    if (argc == 2 && strcmp(argv[1], "--unit-only") == 0)
        return run_unit_tests();
    if (argc == 2 && strcmp(argv[1], "--disk-only") == 0) {
        int result = test_zone_budget_no_thrash(true);
        if (result != 0)
            return result;
        return test_live_patch_and_priority(true);
    }
    if (argc == 2 && strcmp(argv[1], "--mounted-only") == 0)
        return run_mounted_tests(true);

    fputs("usage: test_audio [--unit-only|--disk-only|--mounted-only]\n", stderr);
    return 2;
}
