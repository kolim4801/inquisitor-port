/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fmt/fmt_itm.h"
#include "vfs/vfs.h"

#define CHECK(cond)                                          \
    do {                                                     \
        if (!(cond)) {                                       \
            fprintf(stderr, "%s:%d: check failed: %s\n",      \
                    __FILE__, __LINE__, #cond);               \
            goto cleanup;                                    \
        }                                                    \
    } while (0)

#define XML(text) (const uint8_t *)(text), sizeof(text) - 1u

#define ITEM_XML \
    "<item type=\"0\"><name>Armor</name><price>12</price>" \
    "<DifOfIdent>4</DifOfIdent><DifOfRepair>3</DifOfRepair></item>" \
    "<item type=\"1\"><name>Shield</name></item>" \
    "<item type=\"2\"><name>Sword</name></item>" \
    "<item type=\"3\"><name>Potion</name></item>"

#define DESC_XML \
    "<item><name>Armor</name><visname>Light <b>armor</b> set</visname>" \
    "<desc>A <i>sturdy</i> coat.</desc></item>"

#define PROJ_XML \
    "<projectile name=\"fireball\"><moveType>1</moveType>" \
    "<speed>12</speed><range>30</range></projectile>"

#define SPELL_XML \
    "<strings><string id=\"SpellName_43\">Fire <b>bolt</b> spell</string>" \
    "<string id=\"SpellName_59\">Ice</string>" \
    "<string id=\"SpellName_69\">Light</string></strings>"

static bool text_equals(const char *actual, const char *expected)
{
    return actual && strcmp(actual, expected) == 0;
}

static bool nonempty(const char *text)
{
    return text && text[0] != '\0';
}

static int test_valid(void)
{
    static const char *const names[] = {"Armor", "Shield", "Sword", "Potion"};
    struct inq_itm_db items = {0};
    struct inq_proj_db projectiles = {0};
    struct inq_spell_names spells = {0};
    int result = 1;

    CHECK(inq_itm_parse(XML("<items>" ITEM_XML "</items>"), &items) == INQ_FMT_OK);
    CHECK(items.count == sizeof names / sizeof names[0]);
    for (size_t i = 0; i < items.count; ++i) {
        const struct inq_item_def *item = inq_itm_find(&items, names[i]);
        CHECK(item && item->type == i);
    }
    CHECK(items.items[0].price == 12);
    const struct inq_item_def *item = inq_itm_find(&items, "Armor");
    CHECK(item && item->dif_of_ident == 4 && item->dif_of_repair == 3);
    CHECK(inq_itm_apply_descs(&items, XML("<items>" DESC_XML
          "<item><name>Shield</name><visname>Round shield</visname>"
          "<desc>A wooden shield.</desc></item></items>")) == INQ_FMT_OK);
    const struct inq_item_def *armor = inq_itm_find(&items, "Armor");
    CHECK(armor && text_equals(armor->vis_name, "Light armor set"));
    CHECK(text_equals(armor->desc, "A sturdy coat."));
    const struct inq_item_def *shield = inq_itm_find(&items, "Shield");
    CHECK(shield && text_equals(shield->vis_name, "Round shield"));
    CHECK(text_equals(shield->desc, "A wooden shield."));
    const struct inq_item_def *sword = inq_itm_find(&items, "Sword");
    CHECK(sword && sword->vis_name == NULL && sword->desc == NULL);

    CHECK(inq_proj_details_parse(XML("<projectiles>" PROJ_XML "</projectiles>"),
                                 &projectiles) == INQ_FMT_OK);
    CHECK(projectiles.count == 1u);
    const struct inq_proj_detail *fireball = inq_proj_details_find(&projectiles, "fireball");
    CHECK(fireball && fireball->move_type == 1 && fireball->speed == 12 && fireball->range == 30);

    CHECK(inq_spell_names_parse(XML(SPELL_XML), &spells) == INQ_FMT_OK);
    CHECK(text_equals(spells.names[43], "Fire bolt spell"));
    CHECK(text_equals(spells.names[59], "Ice"));
    CHECK(text_equals(spells.names[69], "Light"));

    result = 0;
cleanup:
    inq_spell_names_free(&spells);
    inq_proj_details_free(&projectiles);
    inq_itm_free(&items);
    return result;
}

#define OPEN_8 "<x><x><x><x><x><x><x><x>"
#define CLOSE_8 "</x></x></x></x></x></x></x></x>"
#define TOO_DEEP OPEN_8 OPEN_8 OPEN_8 OPEN_8 "<x/>" CLOSE_8 CLOSE_8 CLOSE_8 CLOSE_8
#define RECORDS ITEM_XML PROJ_XML SPELL_XML
#define UPDATE "<item><name>Armor</name><visname>Changed</visname><desc>Changed</desc></item>"

struct bad_document {
    const char *xml;
    enum inq_fmt_err expected;
};

static int test_document_errors(void)
{
    static const struct bad_document cases[] = {
        {NULL, INQ_FMT_ERR_BAD_DATA},
        {"", INQ_FMT_ERR_BAD_DATA},
        {"<root/>", INQ_FMT_ERR_BAD_DATA},
        {"<root>" RECORDS "<x></y></root>", INQ_FMT_ERR_BAD_DATA},
        {"<root>" RECORDS "<x>", INQ_FMT_ERR_TRUNCATED},
        {"<root>" RECORDS TOO_DEEP "</root>", INQ_FMT_ERR_OVERFLOW},
    };
    static const struct bad_document desc_cases[] = {
        {NULL, INQ_FMT_ERR_BAD_DATA},
        {"", INQ_FMT_ERR_BAD_DATA},
        {"<items/>", INQ_FMT_ERR_BAD_DATA},
        {"<items>" UPDATE "<item><desc>No name</desc></item></items>", INQ_FMT_ERR_BAD_DATA},
        {"<items>" UPDATE "<x></y></items>", INQ_FMT_ERR_BAD_DATA},
        {"<items>" UPDATE "<x>", INQ_FMT_ERR_TRUNCATED},
        {"<items>" UPDATE TOO_DEEP "</items>", INQ_FMT_ERR_OVERFLOW},
    };
    struct inq_itm_db items = {0};
    struct inq_itm_db localized = {0};
    struct inq_proj_db projectiles = {0};
    struct inq_spell_names spells = {0};
    int result = 1;

    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        const uint8_t *buf = (const uint8_t *)cases[i].xml;
        size_t len = buf ? strlen(cases[i].xml) : 0u;
        CHECK(inq_itm_parse(buf, len, &items) == cases[i].expected);
        CHECK(items.items == NULL && items.count == 0u);
        CHECK(inq_proj_details_parse(buf, len, &projectiles) == cases[i].expected);
        CHECK(projectiles.items == NULL && projectiles.count == 0u);
        CHECK(inq_spell_names_parse(buf, len, &spells) == cases[i].expected);
        for (size_t j = 0; j < INQ_SPELL_NAME_COUNT; ++j) {
            CHECK(spells.names[j] == NULL);
        }
    }

    CHECK(inq_itm_parse(XML("<items>" ITEM_XML "</items>"), &localized) == INQ_FMT_OK);
    CHECK(inq_itm_apply_descs(&localized, XML("<items>" DESC_XML "</items>")) == INQ_FMT_OK);
    for (size_t i = 0; i < sizeof desc_cases / sizeof desc_cases[0]; ++i) {
        const uint8_t *buf = (const uint8_t *)desc_cases[i].xml;
        size_t len = buf ? strlen(desc_cases[i].xml) : 0u;
        CHECK(inq_itm_apply_descs(&localized, buf, len) == desc_cases[i].expected);
        CHECK(localized.items && localized.count == 4u);
        const struct inq_item_def *armor = inq_itm_find(&localized, "Armor");
        CHECK(armor && armor->price == 12 && text_equals(armor->vis_name, "Light armor set"));
        CHECK(text_equals(armor->desc, "A sturdy coat."));
        const struct inq_item_def *sword = inq_itm_find(&localized, "Sword");
        CHECK(sword && sword->vis_name == NULL && sword->desc == NULL);
    }

    result = 0;
cleanup:
    inq_spell_names_free(&spells);
    inq_proj_details_free(&projectiles);
    inq_itm_free(&localized);
    inq_itm_free(&items);
    return result;
}

static int test_record_errors(void)
{
    static const char *const bad_items[] = {
        "<item type=\"0\"/>",
        "<item><name>MissingType</name></item>",
        "<item type=\"bad\"><name>BadType</name></item>",
        "<item type=\"0\"><name>BadPrice</name><price>12x</price></item>",
    };
    struct inq_itm_db items = {0};
    struct inq_proj_db projectiles = {0};
    struct inq_spell_names spells = {0};
    int result = 1;

    for (size_t i = 0; i < sizeof bad_items / sizeof bad_items[0]; ++i) {
        char xml[512];
        int len = snprintf(xml, sizeof xml, "<items>" ITEM_XML "%s</items>", bad_items[i]);
        CHECK(len >= 0 && (size_t)len < sizeof xml);
        CHECK(inq_itm_parse((const uint8_t *)xml, (size_t)len, &items) == INQ_FMT_ERR_BAD_DATA);
        CHECK(items.items == NULL && items.count == 0u);
    }

    CHECK(inq_proj_details_parse(XML("<root>" PROJ_XML "<projectile/></root>"),
                                 &projectiles) == INQ_FMT_ERR_BAD_DATA);
    CHECK(projectiles.items == NULL && projectiles.count == 0u);
    CHECK(inq_proj_details_parse(XML("<root>" PROJ_XML
                                     "<projectile name=\"invalid\"><speed>fast</speed>"
                                     "</projectile></root>"),
                                 &projectiles) == INQ_FMT_ERR_BAD_DATA);
    CHECK(projectiles.items == NULL && projectiles.count == 0u);

    CHECK(inq_spell_names_parse(XML("<root>" SPELL_XML "<strings><string>Missing ID</string>"
                                    "</strings></root>"),
                                &spells) == INQ_FMT_ERR_BAD_DATA);
    for (size_t i = 0; i < INQ_SPELL_NAME_COUNT; ++i) {
        CHECK(spells.names[i] == NULL);
    }

    result = 0;
cleanup:
    inq_spell_names_free(&spells);
    inq_proj_details_free(&projectiles);
    inq_itm_free(&items);
    return result;
}

static int probe_gamedata(const char **dir)
{
    const char *env_dir = getenv("INQ_GAMEDATA");
    const bool configured = env_dir && env_dir[0];
    const char *candidate = configured ? env_dir :
        "/srv/storage/games/inquisitor-port/installed/app/GameData";
    const int len = snprintf(NULL, 0, "%s/01_local.dat", candidate);
    const size_t path_size = len < 0 ? 0u : (size_t)len + 1u;
    char *path = path_size ? malloc(path_size) : NULL;

    *dir = NULL;
    if (!path) {
        fprintf(stderr, "ERROR: cannot allocate GameData probe path\n");
        return 1;
    }
    snprintf(path, path_size, "%s/01_local.dat", candidate);
    FILE *probe = fopen(path, "rb");
    if (!probe) {
        fprintf(stderr, "%s cannot open %s\n", configured ? "ERROR:" : "SKIP", path);
        free(path);
        return configured ? 1 : 0;
    }
    free(path);
    fclose(probe);
    *dir = candidate;
    return 0;
}

static int test_mounted(void)
{
    const char *dir;
    const int probe_result = probe_gamedata(&dir);
    if (!dir)
        return probe_result;

    static const char *const item_names[] = {
        "KozenaZbroj", "PlatovaZbroj", "Tesak", "PestniStit",
    };
    static const char *const projectile_names[] = {"fireball", "kulovy blesk multi"};
    struct inq_itm_db items = {0};
    struct inq_proj_db projectiles = {0};
    struct inq_spell_names spells = {0};
    struct inq_vfs *vfs = inq_vfs_create();
    uint8_t *buf = NULL;
    size_t len = 0u;
    int result = 1;

    CHECK(vfs);
    CHECK(inq_vfs_mount_gamedata(vfs, dir, NULL) == INQ_VFS_OK);
    CHECK(inq_vfs_read_alloc(vfs, "data/main.itm", &buf, &len) == INQ_VFS_OK);
    CHECK(inq_itm_parse(buf, len, &items) == INQ_FMT_OK);
    free(buf);
    buf = NULL;

    CHECK(inq_vfs_read_alloc(vfs, "local/itdesc.txt", &buf, &len) == INQ_VFS_OK);
    CHECK(inq_itm_apply_descs(&items, buf, len) == INQ_FMT_OK);
    for (size_t i = 0; i < sizeof item_names / sizeof item_names[0]; ++i) {
        const struct inq_item_def *item = inq_itm_find(&items, item_names[i]);
        CHECK(item && nonempty(item->vis_name) && nonempty(item->desc));
    }
    const struct inq_item_def *armor = inq_itm_find(&items, "KozenaZbroj");
    const struct inq_item_def *shield = inq_itm_find(&items, "PestniStit");
    const struct inq_item_def *sword = inq_itm_find(&items, "Tesak");
    const struct inq_item_def *potion = inq_itm_find(&items, "Lektvar");
    const struct inq_item_def *boty = inq_itm_find(&items, "Boty");
    CHECK(armor && armor->type == 0u);
    CHECK(shield && shield->type == 1u);
    CHECK(sword && sword->type == 2u);
    CHECK(potion && potion->type == 3u);
    CHECK(boty && boty->max_durability == 30 &&
          boty->dif_of_ident == 1 && boty->dif_of_repair == 1);
    free(buf);
    buf = NULL;

    CHECK(inq_vfs_read_alloc(vfs, "data/projdetails.txt", &buf, &len) == INQ_VFS_OK);
    CHECK(inq_proj_details_parse(buf, len, &projectiles) == INQ_FMT_OK);
    for (size_t i = 0; i < sizeof projectile_names / sizeof projectile_names[0]; ++i) {
        const struct inq_proj_detail *proj = inq_proj_details_find(&projectiles, projectile_names[i]);
        CHECK(proj && proj->speed > 0 && proj->range > 0);
    }
    free(buf);
    buf = NULL;

    CHECK(inq_vfs_read_alloc(vfs, "local/texts.txt", &buf, &len) == INQ_VFS_OK);
    CHECK(inq_spell_names_parse(buf, len, &spells) == INQ_FMT_OK);
    CHECK(nonempty(spells.names[43]));
    CHECK(nonempty(spells.names[59]));
    CHECK(nonempty(spells.names[69]));

    result = 0;
cleanup:
    free(buf);
    inq_spell_names_free(&spells);
    inq_proj_details_free(&projectiles);
    inq_itm_free(&items);
    inq_vfs_destroy(vfs);
    return result;
}

int main(void)
{
    return test_valid() || test_document_errors() || test_record_errors() || test_mounted();
}
