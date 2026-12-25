/* SPDX-License-Identifier: GPL-3.0-or-later */

#include "fmt/fmt_dlg.h"
#include "fmt/fmt_itm.h"
#include "text/text.h"
#include "sim/world.h"
#include "sim/world_save_io.h"
#include "ui/world_render.h"
#include "render/render.h"
#include "vfs/vfs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "%s:%d: %s failed\n", __func__, __LINE__, #condition); \
        goto cleanup; \
    } \
} while (0)

enum { WIDTH = 800, HEIGHT = 600 };

static bool streq(const char *actual, const char *expected)
{
    return actual && strcmp(actual, expected) == 0;
}

static int test_ui_strings(void)
{
    static const uint8_t ascii[] =
        "<string id=\"greeting\">Hail &amp; &lt;Well&gt; &#65;&#x42;&quot;&apos;</string>"
        "<String ID=\"DUP\">first</String><string id=\"dup\">second</string>"
        "<string id=\"nested\">Hello <b>brave</b> world</string>"
        "<string id=\"empty\"/>"
        "<string id=\"\">ignored</string><string id=\"\"/>";
    static const uint8_t utf16[] = {
        0xff, 0xfe, '<', 0, 's', 0, 't', 0, 'r', 0, 'i', 0, 'n', 0, 'g', 0,
        ' ', 0, 'i', 0, 'd', 0, '=', 0, '"', 0, 'K', 0, '"', 0, '>', 0,
        'O', 0, 'k', 0, '<', 0, '/', 0, 's', 0, 't', 0, 'r', 0, 'i', 0,
        'n', 0, 'g', 0, '>', 0
    };
    static const uint8_t unclosed[] =
        "<string id=\"done\"/><string id=\"unfinished\">text</string";
    static const uint8_t invalid_utf8[] = "<string id=\"bad\">\xc3\x28</string>";
    struct inq_ui_strings strings = {0};
    struct inq_ui_strings fresh = {0};
    int result = EXIT_FAILURE;

    CHECK(inq_ui_strings_parse(ascii, sizeof ascii - 1u, &strings));
    CHECK(streq(inq_ui_strings_get(&strings, "GREETING", NULL), "Hail & <Well> AB\"'"));
    CHECK(streq(inq_ui_strings_get(&strings, "dup", NULL), "second"));
    CHECK(streq(inq_ui_strings_get(&strings, "nested", NULL), "Hello brave world"));
    CHECK(streq(inq_ui_strings_get(&strings, "empty", NULL), ""));
    CHECK(streq(inq_ui_strings_get(&strings, "missing", "fb"), "fb"));
    CHECK(streq(inq_ui_strings_get(&strings, "", "fb"), "fb"));
    CHECK(streq(inq_ui_strings_get(NULL, "a", "fb"), "fb"));
    CHECK(inq_ui_strings_parse(utf16, sizeof utf16, &strings));
    CHECK(strings.count == 1u);
    CHECK(streq(inq_ui_strings_get(&strings, "k", NULL), "Ok"));
    CHECK(streq(inq_ui_strings_get(&strings, "greeting", "fb"), "fb"));

    CHECK(!inq_ui_strings_parse(unclosed, sizeof unclosed - 1u, &strings));
    CHECK(strings.count == 1u && streq(inq_ui_strings_get(&strings, "k", NULL), "Ok"));
    CHECK(!inq_ui_strings_parse(invalid_utf8, sizeof invalid_utf8 - 1u, &strings));
    CHECK(strings.count == 1u && streq(inq_ui_strings_get(&strings, "k", NULL), "Ok"));
    CHECK(!inq_ui_strings_parse(unclosed, sizeof unclosed - 1u, &fresh));
    CHECK(fresh.entries == NULL && fresh.count == 0u);
    result = EXIT_SUCCESS;

cleanup:
    inq_ui_strings_free(&fresh);
    inq_ui_strings_free(&strings);
    return result;
}

static int test_locale_xml_parsers(void)
{
    static const uint8_t ui_cz[] = "<string id=\"btn\">\xD8\xE8</string>";
    static const uint8_t ui_fr[] = "<string id=\"fr\">\x9C\xE9</string>";
    static const uint8_t ui_es[] = "<string id=\"es\">\xA1\xF1\xBF</string>";
    static const uint8_t dlg_xml[] =
        "<dlg><vars><var><name>v</name><value>0</value></var></vars>"
        "<def name=\"start\"><n><text id=\"L1\"/><action>\xD8\xE8</action></n></def></dlg>";
    static const uint8_t dlt_xml[] = "<strings><string id=\"L1\">\xD8\xE8</string></strings>";
    static const uint8_t quest_xml[] =
        "<quests><quest><id>q1</id><title>\xD8\xE8</title>"
        "<desc>\xE8</desc></quest></quests>";
    static const uint8_t note_xml[] =
        "<notes><note><id>n1</id><text>\x9C\xE9</text></note></notes>";
    static const uint8_t item_xml[] =
        "<items><item type=\"0\"><name>item-\xE9</name></item></items>";
    static const uint8_t desc_xml[] =
        "<descs><item><name>item-\xE9</name><visname>\x9C\xE9</visname>"
        "<desc>\xA1\xF1\xBF</desc></item></descs>";
    struct inq_ui_strings strings = {0};
    struct inq_dlg dlg = {0};
    struct inq_dlt dlt = {0};
    struct inq_quest_db quests = {0};
    struct inq_note_db notes = {0};
    struct inq_itm_db items = {0};
    int result = EXIT_FAILURE;

    CHECK(inq_ui_strings_parse_lang(ui_cz, sizeof ui_cz - 1u, INQ_LANG_CZ, &strings));
    CHECK(streq(inq_ui_strings_get(&strings, "btn", NULL), "\xC5\x98\xC4\x8D"));
    CHECK(inq_ui_strings_parse_lang(ui_fr, sizeof ui_fr - 1u, INQ_LANG_FR, &strings));
    CHECK(streq(inq_ui_strings_get(&strings, "fr", NULL), "\xC5\x93\xC3\xA9"));
    CHECK(inq_ui_strings_parse_lang(ui_es, sizeof ui_es - 1u, INQ_LANG_ES, &strings));
    CHECK(streq(inq_ui_strings_get(&strings, "es", NULL), "\xC2\xA1\xC3\xB1\xC2\xBF"));

    CHECK(inq_dlg_parse_lang(dlg_xml, sizeof dlg_xml - 1u, INQ_LANG_CZ, &dlg) == INQ_FMT_OK);
    CHECK(dlg.var_count == 1u && streq(dlg.vars[0].name, "v") && dlg.vars[0].init_value == 0);
    int32_t def = inq_dlg_find_def(&dlg, "start");
    CHECK(def >= 0);
    uint32_t child = dlg.nodes[def].first_child;
    CHECK(child < dlg.node_count && dlg.nodes[child].kind == INQ_DLG_NPC);
    CHECK(streq(dlg.nodes[child].text_id, "L1"));
    CHECK(streq(dlg.nodes[child].action, "\xC5\x98\xC4\x8D"));
    CHECK(inq_dlt_parse_lang(dlt_xml, sizeof dlt_xml - 1u, INQ_LANG_CZ, &dlt) == INQ_FMT_OK);
    CHECK(streq(inq_dlt_lookup(&dlt, dlg.nodes[child].text_id), "\xC5\x98\xC4\x8D"));

    CHECK(inq_quests_parse_lang(quest_xml, sizeof quest_xml - 1u, INQ_LANG_CZ, &quests) == INQ_FMT_OK);
    const struct inq_quest_def *quest = inq_quests_find(&quests, "q1");
    CHECK(quest && streq(quest->title, "\xC5\x98\xC4\x8D") && streq(quest->desc, "\xC4\x8D"));
    CHECK(inq_notes_parse_lang(note_xml, sizeof note_xml - 1u, INQ_LANG_FR, &notes) == INQ_FMT_OK);
    const struct inq_note_def *note = inq_notes_find(&notes, "n1");
    CHECK(note && streq(note->text, "\xC5\x93\xC3\xA9"));

    CHECK(inq_itm_parse_lang(item_xml, sizeof item_xml - 1u, INQ_LANG_FR, &items) == INQ_FMT_OK);
    const struct inq_item_def *item = inq_itm_find(&items, "item-\xC3\xA9");
    CHECK(item != NULL);
    CHECK(inq_itm_apply_descs_lang(&items, desc_xml, sizeof desc_xml - 1u, INQ_LANG_ES) == INQ_FMT_OK);
    item = inq_itm_find(&items, "item-\xC3\xA9");
    CHECK(item && streq(item->vis_name, "\xC5\x93\xC3\xA9"));
    CHECK(streq(item->desc, "\xC2\xA1\xC3\xB1\xC2\xBF"));
    result = EXIT_SUCCESS;

cleanup:
    inq_itm_free(&items);
    inq_notes_free(&notes);
    inq_quests_free(&quests);
    inq_dlt_free(&dlt);
    inq_dlg_free(&dlg);
    inq_ui_strings_free(&strings);
    return result;
}

static int test_class_helpers_and_spells(void)
{
    static const struct {
        const char *name, *slug, *lp2, *suffix, *description;
        uint32_t spell_id;
        int32_t mana_cost;
    } classes[] = {
        { "Paladin", "paladin", "paladin", "pal", "Strikes one enemy.", 36u, 22 },
        { "Priest", "priest", "knez", "pri", "Strikes one enemy with frost.", 15u, 18 },
        { "Thief", "thief", "zlodej", "thi", "Strikes one enemy with venom.", 12u, 18 }
    };
    struct inq_world *w = calloc(1u, sizeof *w);
    char path[96], expected[96];
    int result = EXIT_FAILURE;

    CHECK(w);
    CHECK(inq_world_valid_player_name("", 32u));
    CHECK(inq_world_valid_player_name("Aldric", 32u));
    CHECK(inq_world_valid_player_name("Tom\xc3\xa1\xc5\xa1", 32u));
    CHECK(inq_world_valid_player_name("1234567890123456789012345678901", 32u));
    CHECK(!inq_world_valid_player_name(NULL, 32u));
    CHECK(!inq_world_valid_player_name("", 0u));
    CHECK(!inq_world_valid_player_name("12345678901234567890123456789012", 32u));
    CHECK(!inq_world_valid_player_name("123456789012345678901234567890\xc3\xa1", 32u));
    CHECK(!inq_world_valid_player_name("A\xc3", 32u));
    CHECK(!inq_world_valid_player_name("A\xe2", 32u));
    CHECK(!inq_world_valid_player_name("bad\xc3\x28", 32u));
    CHECK(!inq_world_valid_player_name("\xc0\xaf", 32u));
    CHECK(!inq_world_valid_player_name("\xed\xa0\x80", 32u));
    CHECK(!inq_world_valid_player_name("bad\nname", 32u));
    CHECK(!inq_world_valid_player_name("bad\xc2\x85", 32u));
    CHECK(!inq_world_valid_player_name("bad\x7f", 32u));

    inq_world_combat_default_vitals(INQ_CLASS_PRIEST, NULL, NULL, NULL);
    for (size_t i = 0u; i <= INQ_CLASS_COUNT; ++i) {
        size_t index = i == INQ_CLASS_COUNT ? INQ_CLASS_PALADIN : i;
        enum inq_player_class cls = i == INQ_CLASS_COUNT ? (enum inq_player_class)99
                                                         : (enum inq_player_class)i;
        CHECK(streq(inq_player_class_name(cls), classes[index].name));
        snprintf(expected, sizeof expected, "graphics/ui/%s.gfx", classes[index].slug);
        CHECK(streq(inq_player_class_ui_gfx(cls), expected));
        CHECK(streq(inq_player_class_lp2_dir(cls), classes[index].lp2));
        CHECK(streq(inq_player_class_dlg_suffix(cls), classes[index].suffix));
        snprintf(expected, sizeof expected, "graphics/ui/portraits/portrait_%s_1.tga",
                 classes[index].slug);
        inq_player_class_portrait_path(cls, 0u, false, path, sizeof path);
        CHECK(streq(path, expected));
        snprintf(expected, sizeof expected, "graphics/ui/menu/attribute/portrait_%s_4.tga",
                 classes[index].slug);
        inq_player_class_portrait_path(cls, 3u, true, path, sizeof path);
        CHECK(streq(path, expected));
        if (i < INQ_CLASS_COUNT) {
            w->player_class = cls;
            inq_world_combat_default_vitals(cls, &w->max_hp, &w->max_stamina, &w->max_mana);
            inq_world_combat_reset_player(w);
            w->hp = w->max_hp;
            w->stamina = w->max_stamina;
            w->mana = w->max_mana;
            CHECK(!inq_world_combat_has_nondefault_state(w));
            w->hp -= 1;
            CHECK(inq_world_combat_has_nondefault_state(w));
            CHECK(inq_world_spell_id_for_world(w, 5u) == classes[index].spell_id);
            CHECK(inq_world_spell_mana_cost_for_world(w, 5u) == classes[index].mana_cost);
            CHECK(streq(inq_world_spell_desc(w, 5u), classes[index].description));
        }
    }
    inq_player_class_portrait_path(INQ_CLASS_PALADIN, 0u, false, NULL, sizeof path);
    strcpy(path, "guard");
    inq_player_class_portrait_path(INQ_CLASS_PALADIN, 0u, false, path, 0u);
    CHECK(streq(path, "guard"));

    w->player_class = INQ_CLASS_PRIEST;
    inq_world_combat_default_vitals(w->player_class, &w->max_hp, &w->max_stamina, &w->max_mana);
    inq_world_combat_reset_player(w);
    w->hp = w->max_hp - 10;
    w->stamina = w->max_stamina - 10;
    w->mana = w->max_mana;
    CHECK(streq(inq_world_spell_name(w, 1u), "Regeneration"));
    CHECK(inq_world_spell_id_for_world(w, 1u) == 57u);
    CHECK(inq_world_spell_mana_cost_for_world(w, 1u) == 12);
    CHECK(streq(inq_world_spell_desc(w, 1u), "Restores health and stamina."));
    CHECK(inq_world_cast_spell(w, 1u, 0, 0));
    CHECK(w->hp == w->max_hp && w->stamina == w->max_stamina && w->mana == w->max_mana - 12);

    CHECK(inq_world_combat_valid_proj_for_class_slot(INQ_CLASS_PALADIN, 5u, "azriah-lightning"));
    CHECK(inq_world_combat_valid_proj_for_class_slot(INQ_CLASS_PRIEST, 5u, "ziraliah-iceball"));
    CHECK(inq_world_combat_valid_proj_for_class_slot(INQ_CLASS_PRIEST, 8u, "goraphiel"));
    CHECK(inq_world_combat_valid_proj_for_class_slot(INQ_CLASS_THIEF, 5u, "poison-trap"));
    CHECK(inq_world_combat_valid_proj_for_class_slot(INQ_CLASS_THIEF, 8u, "morath-megafireball"));
    CHECK(!inq_world_combat_valid_proj_for_class_slot(INQ_CLASS_PRIEST, 5u, "azriah-lightning"));
    CHECK(!inq_world_combat_valid_proj_for_class_slot(INQ_CLASS_PALADIN, 5u, "ziraliah-iceball"));
    CHECK(!inq_world_combat_valid_proj_for_class_slot(INQ_CLASS_THIEF, 8u, "goraphiel"));
    CHECK(!inq_world_combat_valid_proj_for_class_slot(INQ_CLASS_PALADIN, 5u, "bogus"));
    CHECK(!inq_world_combat_valid_proj_for_class_slot(INQ_CLASS_PRIEST, INQ_WORLD_CLASS_SPELLS,
                                                     "goraphiel"));
    CHECK(!inq_world_combat_valid_proj_for_class_slot(INQ_CLASS_PALADIN, 255u, "azriah-lightning"));
    CHECK(!inq_world_combat_valid_proj_for_class_slot((enum inq_player_class)99, 5u,
                                                     "azriah-lightning"));
    result = EXIT_SUCCESS;

cleanup:
    inq_world_destroy(w);
    free(w);
    return result;
}

static int test_save_player_class_roundtrip(void)
{
    static const char utf8_name[] = "Tom\xc3\xa1\xc5\xa1";
    struct inq_world *src = calloc(1u, sizeof *src);
    struct inq_world *dst = calloc(1u, sizeof *dst);
    struct inq_world_save snap = {0}, decoded = {0}, rejected = {0};
    struct inq_save_meta meta = {0};
    struct inq_save_meta bad_meta = {
        .mode = INQ_SAVE_MODE_CLASSIC,
        .player_class = INQ_CLASS_PALADIN,
    };
    uint8_t *bytes = NULL;
    size_t len = 0u;
    int result = EXIT_FAILURE;

    CHECK(src && dst);
    src->player_class = INQ_CLASS_THIEF;
    src->portrait_index = 3u;
    src->difficulty = 2u;
    src->active_npc_index = -1;
    src->pending_index = -1;
    inq_world_combat_default_vitals(src->player_class, &src->max_hp,
                                    &src->max_stamina, &src->max_mana);
    inq_world_combat_reset_player(src);
    src->hp = src->max_hp;
    src->stamina = src->max_stamina;
    src->mana = src->max_mana;
    strcpy(src->level_name, "testarea");
    strcpy(src->player_name, utf8_name);
    CHECK(inq_world_save_capture(src, &snap));
    CHECK(!inq_world_save_encode(&snap, &bad_meta, &bytes, &len));
    CHECK(bytes == NULL);
    CHECK(inq_world_save_encode(&snap, NULL, &bytes, &len));
    CHECK(inq_world_save_decode(bytes, len, INQ_SAVE_MODE_CLASSIC, &decoded, &meta));
    CHECK(meta.player_class == INQ_CLASS_THIEF);

    dst->player_class = INQ_CLASS_PALADIN;
    dst->portrait_index = 1u;
    dst->difficulty = 0u;
    dst->active_npc_index = -1;
    dst->pending_index = -1;
    strcpy(dst->level_name, "testarea");
    strcpy(dst->player_name, "Shadow");
    CHECK(inq_world_save_restore(dst, &decoded, WIDTH, HEIGHT));
    CHECK(dst->player_class == INQ_CLASS_THIEF && dst->portrait_index == 3u &&
          dst->difficulty == 2u && streq(dst->player_name, utf8_name));

    strcpy(src->player_name, "bad\xc3\x28");
    CHECK(!inq_world_save_capture(src, &rejected));
    strcpy(src->player_name, "bad\n");
    CHECK(!inq_world_save_capture(src, &rejected));
    strcpy(src->player_name, utf8_name);

    struct inq_world_save bad_name = decoded;
    strcpy(bad_name.player_name, "bad\xc3\x28");
    CHECK(!inq_world_save_restore(dst, &bad_name, WIDTH, HEIGHT));
    strcpy(bad_name.player_name, "bad\n");
    CHECK(!inq_world_save_restore(dst, &bad_name, WIDTH, HEIGHT));

    struct inq_world_save decoded_empty = decoded;
    decoded_empty.player_name[0] = '\0';
    strcpy(dst->player_name, "Shadow");
    CHECK(inq_world_save_restore(dst, &decoded_empty, WIDTH, HEIGHT));
    CHECK(dst->player_class == INQ_CLASS_THIEF && streq(dst->player_name, "Thief"));

    struct inq_world_save bad_proj = decoded;
    bad_proj.projs[0] = (struct inq_world_projectile){
        .active = true,
        .proj_name = "azriah-lightning",
        .spell_slot = 5u,
        .max_range = 100u,
        .vx = 8,
        .vx_q16 = 8 * INT64_C(65536),
    };
    CHECK(!inq_world_save_restore(dst, &bad_proj, WIDTH, HEIGHT));
    bad_proj.player_class = INQ_CLASS_PRIEST;
    CHECK(!inq_world_save_restore(dst, &bad_proj, WIDTH, HEIGHT));
    result = EXIT_SUCCESS;

cleanup:
    free(bytes);
    inq_world_save_free(&rejected);
    inq_world_save_free(&decoded);
    inq_world_save_free(&snap);
    inq_world_destroy(dst);
    inq_world_destroy(src);
    free(dst);
    free(src);
    return result;
}

static bool has_class_assets(const struct inq_world *w)
{
    return w->has_ui_gfx && w->has_portrait && w->lp2_layers[0].loaded;
}

static bool open_and_close_dialogue(struct inq_world *w, size_t index)
{
    bool opened = inq_world_start_dialogue(w, index, WIDTH, HEIGHT) && w->dlg.active;
    inq_world_dialogue_close(w);
    return opened && !w->dlg.active;
}

static size_t class_dialogue_npc(const struct inq_world *w, const char *suffix)
{
    for (size_t i = 0u; i < w->npc_count; ++i) {
        const struct inq_world_npc *npc = &w->npcs[i];
        const char *id = npc->dialogue[0] ? npc->dialogue : npc->id;
        char path[sizeof npc->id + sizeof "local/dlg/_pal.dlg"];
        int len = snprintf(path, sizeof path, "local/dlg/%s_%s.dlg", id, suffix);
        if (len < 0 || (size_t)len >= sizeof path || !inq_vfs_exists(w->vfs, path))
            continue;
        len = snprintf(path, sizeof path, "local/dlg/%s_%s.dlt", id, suffix);
        if (len >= 0 && (size_t)len < sizeof path && inq_vfs_exists(w->vfs, path))
            return i;
    }
    return w->npc_count;
}

static int test_mounted_multiclass(void)
{
    const char *gamedata = getenv("INQ_GAMEDATA");
    if (!gamedata || !*gamedata)
        return 77;

    static const struct {
        int32_t hp, stamina, mana;
        const char *weapon;
    } expected[] = {
        { 35, 28, 15, "Tesak" }, { 13, 23, 50, "BojovaHul" }, { 19, 25, 15, "Dyka" }
    };
    static const char *const desc_keys[INQ_CLASS_COUNT] = {
        "SpellDesc_36", "SpellDesc_15", "SpellDesc_12"
    };
    static const int32_t screens[] = { 0, 4, 5 };
    uint64_t digests[INQ_CLASS_COUNT][sizeof screens / sizeof screens[0]];
    const struct inq_world_create_opts paladin_opts = {
        .level_name = "hillbrandt", .player_class = INQ_CLASS_PALADIN, .difficulty = 1u
    };
    struct inq_world_create_opts opts;
    struct inq_world_save priest = {0}, thief = {0};
    struct inq_world *w = calloc(1u, sizeof *w);
    struct inq_scene *scene = malloc(sizeof *scene);
    struct inq_sw_fb *fb = calloc(1u, sizeof *fb);
    int result = EXIT_FAILURE;

    CHECK(w && scene && fb);
    CHECK(inq_sw_fb_create(fb, WIDTH, HEIGHT));
    for (size_t i = 0u; i < INQ_CLASS_COUNT; ++i) {
        opts = paladin_opts;
        opts.player_class = (enum inq_player_class)i;
        if (i == INQ_CLASS_PRIEST) {
            opts.portrait_index = 2u;
            opts.difficulty = 2u;
            opts.player_name = "Father Tomas";
        } else if (i == INQ_CLASS_THIEF) {
            opts.portrait_index = 1u;
            opts.difficulty = 0u;
            opts.player_name = "Corvus";
        }
        CHECK(inq_world_init_ex(w, gamedata, &opts, WIDTH, HEIGHT));
        CHECK(!inq_world_combat_has_nondefault_state(w));
        CHECK(w->player_class == opts.player_class && has_class_assets(w) && w->has_ui_strings);
        CHECK(inq_world_ui_text(w, "Video", "")[0] != '\0');
        CHECK(inq_world_ui_text(w, "Audio", "")[0] != '\0');
        CHECK(inq_world_ui_text(w, "SaveSuccessful", "")[0] != '\0');
        if (streq(inq_world_ui_text(w, "SaveSuccessful", ""), "Save succesful")) {
            CHECK(streq(inq_world_ui_text(w, "Video", ""), "Video"));
            CHECK(streq(inq_world_ui_text(w, "Audio", ""), "Audio"));
            CHECK(streq(inq_world_ui_text(w, "SaveSuccessful", ""), "Save succesful"));
        }
        CHECK(inq_world_spell_desc(w, 5u)[0] != '\0' &&
              streq(inq_world_spell_desc(w, 5u), inq_world_ui_text(w, desc_keys[i], "")));
        CHECK(w->hp == expected[i].hp && w->max_hp == expected[i].hp);
        CHECK(w->stamina == expected[i].stamina && w->max_stamina == expected[i].stamina);
        CHECK(w->mana == expected[i].mana && w->max_mana == expected[i].mana);
        CHECK(streq(w->equip[INQ_EQUIP_WEAPON], expected[i].weapon));

        for (size_t j = 0u; j < sizeof screens / sizeof screens[0]; ++j) {
            inq_world_render_scene(scene, w, WIDTH, HEIGHT, 0, 0, screens[j], false, 0, NULL, NULL);
            CHECK(scene->overflow_count == 0u);
            CHECK(inq_sw_fb_render_scene(fb, scene));
            digests[i][j] = inq_sw_fb_digest(fb);
            CHECK(digests[i][j] != 0u);
            for (size_t earlier = 0u; earlier < i; ++earlier)
                CHECK(digests[i][j] != digests[earlier][j]);
        }
        if (i == INQ_CLASS_PRIEST)
            CHECK(inq_world_save_capture(w, &priest));
        if (i == INQ_CLASS_THIEF)
            CHECK(inq_world_save_capture(w, &thief));
        CHECK(open_and_close_dialogue(w, 0u));
        if (i != INQ_CLASS_PALADIN) {
            size_t index = class_dialogue_npc(w, inq_player_class_dlg_suffix(opts.player_class));
            CHECK(index < w->npc_count && open_and_close_dialogue(w, index));
        }
        inq_world_destroy(w);
    }

    opts = paladin_opts;
    CHECK(inq_world_init_ex(w, gamedata, &opts, WIDTH, HEIGHT));
    CHECK(inq_world_save_restore(w, &priest, WIDTH, HEIGHT));
    CHECK(w->player_class == INQ_CLASS_PRIEST && w->max_mana == 50 && has_class_assets(w));
    CHECK(w->portrait_index == 2u && w->difficulty == 2u && streq(w->player_name, "Father Tomas"));
    CHECK(streq(w->equip[INQ_EQUIP_WEAPON], "BojovaHul"));
    inq_world_destroy(w);

    CHECK(inq_world_init_from_save(w, gamedata, &thief, WIDTH, HEIGHT));
    CHECK(w->player_class == INQ_CLASS_THIEF && w->max_stamina == 25);
    CHECK(w->portrait_index == 1u && w->difficulty == 0u &&
          streq(w->player_name, "Corvus") && has_class_assets(w));
    CHECK(streq(w->equip[INQ_EQUIP_WEAPON], "Dyka"));
    inq_world_destroy(w);

    opts.has_custom_stats = true;
    opts.str = 16;
    opts.dex = 12;
    opts.con = 14;
    opts.intel = 11;
    opts.cha = 10;
    CHECK(inq_world_init_ex(w, gamedata, &opts, WIDTH, HEIGHT));
    CHECK(w->max_hp == 74 && w->max_stamina == 67 && w->max_mana == 55);

    bool had_ui_gfx = w->has_ui_gfx;
    w->has_ui_gfx = false;
    strcpy(w->player_name, "Paladin");
    inq_world_render_scene(scene, w, WIDTH, HEIGHT, 0, 0, 4, false, 0, NULL, NULL);
    CHECK(scene->overflow_count == 0u);
    CHECK(inq_sw_fb_render_scene(fb, scene));
    uint64_t paladin_digest = inq_sw_fb_digest(fb);
    strcpy(w->player_name, "Aldric");
    inq_world_render_scene(scene, w, WIDTH, HEIGHT, 0, 0, 4, false, 0, NULL, NULL);
    CHECK(scene->overflow_count == 0u);
    CHECK(inq_sw_fb_render_scene(fb, scene));
    uint64_t aldric_digest = inq_sw_fb_digest(fb);
    strcpy(w->player_name, "ALDRIC");
    inq_world_render_scene(scene, w, WIDTH, HEIGHT, 0, 0, 4, false, 0, NULL, NULL);
    CHECK(scene->overflow_count == 0u);
    CHECK(inq_sw_fb_render_scene(fb, scene));
    uint64_t upper_digest = inq_sw_fb_digest(fb);
    w->has_ui_gfx = had_ui_gfx;
    CHECK(aldric_digest != paladin_digest && upper_digest != paladin_digest &&
          upper_digest != aldric_digest);
    inq_world_destroy(w);

    opts.player_name = "bad\xc3\x28";
    CHECK(!inq_world_init_ex(w, gamedata, &opts, WIDTH, HEIGHT));
    CHECK(!w->vfs);
    opts.player_name = "123456789012345678901234567890\xc3\xa1";
    CHECK(!inq_world_init_ex(w, gamedata, &opts, WIDTH, HEIGHT));
    CHECK(!w->vfs);
    opts.player_name = NULL;
    opts.player_class = (enum inq_player_class)99;
    CHECK(!inq_world_init_ex(w, gamedata, &opts, WIDTH, HEIGHT));
    CHECK(!w->vfs && !w->img_cache && !w->has_ui_gfx && !w->lp2_layers[0].loaded);
    result = EXIT_SUCCESS;

cleanup:
    inq_world_save_free(&thief);
    inq_world_save_free(&priest);
    if (fb)
        inq_sw_fb_destroy(fb);
    free(fb);
    free(scene);
    inq_world_destroy(w);
    free(w);
    return result;
}

int main(int argc, char **argv)
{
    if (argc == 2 && streq(argv[1], "--mounted-only"))
        return test_mounted_multiclass();
    if (argc != 1 && (argc != 2 || !streq(argv[1], "--unit-only"))) {
        fprintf(stderr, "Usage: %s [--unit-only | --mounted-only]\n", argv[0]);
        return EXIT_FAILURE;
    }
    if (test_ui_strings() || test_class_helpers_and_spells() || test_save_player_class_roundtrip())
        return EXIT_FAILURE;
    if (test_locale_xml_parsers())
        return EXIT_FAILURE;
    if (argc == 1) {
        int status = test_mounted_multiclass();
        if (status != 77)
            return status;
    }
    return EXIT_SUCCESS;
}
