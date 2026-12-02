/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fmt/fmt_dlg.h"
#include "vfs/vfs.h"

#define CHECK(cond)                                          \
    do {                                                     \
        if (!(cond)) {                                       \
            fprintf(stderr, "%s:%d: check failed: %s\n",      \
                    __FILE__, __LINE__, #cond);               \
            goto cleanup;                                    \
        }                                                    \
    } while (0)

static bool text_equals(const char *actual, const char *expected)
{
    return actual && strcmp(actual, expected) == 0;
}

static int test_dlg(void)
{
    static const uint8_t skip_close_input[] =
        "<P><text id=\"000\"/><friendattack></P></friendattack><N><text id=\"001\"/></N></P>";
    static const uint8_t input[] =
        "# Synthetic dialogue\n"
        "<vars>\n"
        "<var><name>PrvniDialog</name><value>0</value></var>\n"
        "<var><name>Offset</name><value>-5</value></var>\n"
        "</vars>\n"
        "<def name=\"Sub01\">\n"
        "<P cond=\"PrvniDialog == 0\"><text id=\"000\"/><action>player_action</action>\n"
        "<friendattack><action>ignored_player</action><N/></friendattack>\n"
        "<N><action>npc_action</action>\n"
        "<pkilled><action>ignored_npc_1</action></pkilled>\n"
        "<killed><action>ignored_npc_2</action></killed>\n"
        "<inc name=\"Sub01\"/>\n"
        "</P></N>\n"
        "<P><text id=\"001\"/></P>\n"
        "</def>";
    static const uint8_t overlong[] =
        "<def name=\"Short\"><P cond=\"Flag == 0\"/></def>"
        "<vars><var><name>"
        "0123456789012345678901234567890123456789012345678901234567890123456789"
        "</name><value>1</value></var></vars>";
    static const uint8_t truncated[] = "<P><action>eod";
    static const uint8_t unclosed[] = "<N><text id=\"000\"/><P><text id=\"001\"/>";
    static const uint8_t wrong_format[] = "<strings><string id=\"000\">Hi</string></strings>";
    static const uint8_t plain_text[] = "hello";
    static const uint8_t killed[] = "<KILLED><action>eod</action></KILLED>";
    struct inq_dlg dlg = {0};
    int result = 1;

    CHECK(inq_dlg_parse(NULL, sizeof input - 1u, &dlg) != INQ_FMT_OK);
    CHECK(inq_dlg_parse(input, 0u, &dlg) != INQ_FMT_OK);
    CHECK(inq_dlg_parse(input, sizeof input - 1u, NULL) != INQ_FMT_OK);
    CHECK(inq_dlg_parse(wrong_format, sizeof wrong_format - 1u, &dlg) == INQ_FMT_ERR_BAD_DATA);
    CHECK(dlg.nodes == NULL && dlg.node_count == 0u);
    CHECK(inq_dlg_parse(plain_text, sizeof plain_text - 1u, &dlg) == INQ_FMT_ERR_BAD_DATA);
    CHECK(dlg.nodes == NULL && dlg.node_count == 0u);
    CHECK(inq_dlg_parse(killed, sizeof killed - 1u, &dlg) == INQ_FMT_OK);
    inq_dlg_free(&dlg);
    CHECK(inq_dlg_parse(overlong, sizeof overlong - 1u, &dlg) == INQ_FMT_ERR_OVERFLOW);
    CHECK(dlg.nodes == NULL && dlg.node_count == 0u);
    CHECK(dlg.vars == NULL && dlg.var_count == 0u);
    CHECK(inq_dlg_parse(truncated, sizeof truncated - 1u, &dlg) == INQ_FMT_ERR_TRUNCATED);
    CHECK(dlg.nodes == NULL && dlg.node_count == 0u);
    CHECK(dlg.vars == NULL && dlg.var_count == 0u);
    CHECK(inq_dlg_parse(unclosed, sizeof unclosed - 1u, &dlg) == INQ_FMT_ERR_TRUNCATED);
    CHECK(dlg.nodes == NULL && dlg.node_count == 0u);
    CHECK(inq_dlg_parse(input, sizeof input - 1u, &dlg) == INQ_FMT_OK);
    CHECK(dlg.var_count == 2u);
    CHECK(text_equals(dlg.vars[0].name, "PrvniDialog") && dlg.vars[0].init_value == 0);
    CHECK(text_equals(dlg.vars[1].name, "Offset") && dlg.vars[1].init_value == -5);
    CHECK(dlg.node_count == 6u);

    int32_t def_index = inq_dlg_find_def(&dlg, "Sub01");
    CHECK(def_index > 0 && (size_t)def_index < dlg.node_count);
    CHECK(inq_dlg_find_def(&dlg, "missing") == -1);
    const struct inq_dlg_node *def = &dlg.nodes[def_index];
    CHECK(def->kind == INQ_DLG_DEF && def->parent == 0u);
    CHECK(dlg.nodes[0].kind == INQ_DLG_ROOT &&
          dlg.nodes[0].first_child == (uint32_t)def_index);

    uint32_t player_index = def->first_child;
    CHECK(player_index < dlg.node_count);
    const struct inq_dlg_node *player = &dlg.nodes[player_index];
    CHECK(player->kind == INQ_DLG_PLAYER && player->parent == (uint32_t)def_index);
    CHECK(text_equals(player->cond, "PrvniDialog == 0"));
    CHECK(text_equals(player->text_id, "000"));
    CHECK(text_equals(player->action, "player_action"));

    uint32_t npc_index = player->first_child;
    CHECK(npc_index < dlg.node_count);
    const struct inq_dlg_node *npc = &dlg.nodes[npc_index];
    CHECK(npc->kind == INQ_DLG_NPC && npc->parent == player_index);
    CHECK(text_equals(npc->action, "npc_action"));

    CHECK(npc->first_child < dlg.node_count);
    const struct inq_dlg_node *inc = &dlg.nodes[npc->first_child];
    CHECK(inc->kind == INQ_DLG_INC && inc->parent == npc_index);
    CHECK(text_equals(inc->name, "Sub01"));

    CHECK(player->next_sibling < dlg.node_count);
    const struct inq_dlg_node *next = &dlg.nodes[player->next_sibling];
    CHECK(next->kind == INQ_DLG_PLAYER && next->parent == (uint32_t)def_index);
    CHECK(text_equals(next->text_id, "001") && next->action == NULL);

    inq_dlg_free(&dlg);
    CHECK(inq_dlg_parse(skip_close_input, sizeof skip_close_input - 1u, &dlg) ==
          INQ_FMT_OK);
    CHECK(dlg.node_count == 3u && dlg.nodes[0].first_child == 1u);
    CHECK(dlg.nodes[1].kind == INQ_DLG_PLAYER && dlg.nodes[1].first_child == 2u);
    CHECK(dlg.nodes[2].kind == INQ_DLG_NPC && dlg.nodes[2].parent == 1u);
    CHECK(text_equals(dlg.nodes[2].text_id, "001"));

    static const uint8_t unmatched_bogus[] = "<P><text id=\"000\"/></P></bogus>";
    static const uint8_t unmatched_n[] = "<P><text id=\"000\"/></P></N>";
    static const uint8_t cross_close_extra_n[] = "<P><N><text id=\"000\"/></P></N></N>";
    static const uint8_t cross_close_extra_p[] =
        "<P><N><text id=\"000\"/></P></N><P><text id=\"001\"/></P></P>";
    static const uint8_t repeated_shifted_close[] = "<P><N><text id=\"000\"/></P></N></P></P>";
    static const uint8_t missing_shifted_close[] = "<P><text id=\"000\"/></N>";
    static const uint8_t interrupted_shifted_close[] =
        "<P><text id=\"000\"/></N><P><text id=\"001\"/></P>";
    static const uint8_t nested_shifted_close[] = "<N><P><N><text id=\"000\"/></P></N></P></N>";
    inq_dlg_free(&dlg);
    CHECK(inq_dlg_parse(unmatched_bogus, sizeof unmatched_bogus - 1u, &dlg) ==
          INQ_FMT_ERR_BAD_DATA);
    CHECK(dlg.nodes == NULL && dlg.node_count == 0u);
    CHECK(inq_dlg_parse(unmatched_n, sizeof unmatched_n - 1u, &dlg) ==
          INQ_FMT_ERR_BAD_DATA);
    CHECK(dlg.nodes == NULL && dlg.node_count == 0u);
    CHECK(inq_dlg_parse(cross_close_extra_n, sizeof cross_close_extra_n - 1u, &dlg) ==
          INQ_FMT_ERR_BAD_DATA);
    CHECK(dlg.nodes == NULL && dlg.node_count == 0u);
    CHECK(inq_dlg_parse(cross_close_extra_p, sizeof cross_close_extra_p - 1u, &dlg) ==
          INQ_FMT_ERR_BAD_DATA);
    CHECK(dlg.nodes == NULL && dlg.node_count == 0u);
    CHECK(inq_dlg_parse(repeated_shifted_close, sizeof repeated_shifted_close - 1u, &dlg) ==
          INQ_FMT_ERR_BAD_DATA);
    CHECK(dlg.nodes == NULL && dlg.node_count == 0u);
    CHECK(inq_dlg_parse(missing_shifted_close, sizeof missing_shifted_close - 1u, &dlg) ==
          INQ_FMT_ERR_BAD_DATA);
    CHECK(dlg.nodes == NULL && dlg.node_count == 0u);
    CHECK(inq_dlg_parse(interrupted_shifted_close, sizeof interrupted_shifted_close - 1u, &dlg) ==
          INQ_FMT_ERR_BAD_DATA);
    CHECK(dlg.nodes == NULL && dlg.node_count == 0u);
    CHECK(inq_dlg_parse(nested_shifted_close, sizeof nested_shifted_close - 1u, &dlg) ==
          INQ_FMT_OK);

    result = 0;
cleanup:
    inq_dlg_free(&dlg);
    return result;
}

static int test_dlt(void)
{
    static const uint8_t empty[] = "<strings/>";
    static const uint8_t missing_id[] = "<strings><string>NoId</string></strings>";
    static const uint8_t empty_id[] = "<strings><string id=\"\">Empty</string></strings>";
    static const uint8_t input[] =
        "# Synthetic strings\n"
        "<strings>\n"
        "# The next two strings have distinct IDs\n"
        "<string id=\"000\">Hello <b>brave</b> world</string>\n"
        "<string id=\"AbC\">World</string>\n"
        "</strings>";
    static const uint8_t truncated[] = "<strings><string id=\"000\">Cut off";
    static const uint8_t unmatched[] =
        "<strings><string id=\"000\">Ok</string></bogus></strings>";
    static const uint8_t cross_closed[] = "<strings><string id=\"000\">Cut</strings>";
    struct inq_dlt dlt = {0};
    int result = 1;

    CHECK(inq_dlt_parse(empty, sizeof empty - 1u, &dlt) == INQ_FMT_ERR_BAD_DATA);
    CHECK(dlt.entries == NULL && dlt.entry_count == 0u);
    CHECK(inq_dlt_parse(missing_id, sizeof missing_id - 1u, &dlt) == INQ_FMT_ERR_BAD_DATA);
    CHECK(dlt.entries == NULL && dlt.entry_count == 0u);
    CHECK(inq_dlt_parse(empty_id, sizeof empty_id - 1u, &dlt) == INQ_FMT_ERR_BAD_DATA);
    CHECK(dlt.entries == NULL && dlt.entry_count == 0u);
    CHECK(inq_dlt_parse(truncated, sizeof truncated - 1u, &dlt) == INQ_FMT_ERR_TRUNCATED);
    CHECK(dlt.entries == NULL && dlt.entry_count == 0u);
    CHECK(inq_dlt_parse(unmatched, sizeof unmatched - 1u, &dlt) == INQ_FMT_ERR_BAD_DATA);
    CHECK(dlt.entries == NULL && dlt.entry_count == 0u);
    CHECK(inq_dlt_parse(cross_closed, sizeof cross_closed - 1u, &dlt) == INQ_FMT_ERR_BAD_DATA);
    CHECK(dlt.entries == NULL && dlt.entry_count == 0u);
    CHECK(inq_dlt_parse(input, sizeof input - 1u, &dlt) == INQ_FMT_OK);
    CHECK(dlt.entry_count == 2u);
    CHECK(text_equals(inq_dlt_lookup(&dlt, "000"), "Hello brave world"));
    CHECK(text_equals(inq_dlt_lookup(&dlt, "aBc"), "World"));
    CHECK(inq_dlt_lookup(&dlt, "missing") == NULL);

    result = 0;
cleanup:
    inq_dlt_free(&dlt);
    return result;
}

static int test_quests(void)
{
    static const uint8_t empty[] = "<quests/>";
    static const uint8_t missing_id[] = "<quests><quest><title>NoId</title></quest></quests>";
    static const uint8_t empty_id[] = "<quests><quest><id>  </id><title>Blank</title></quest></quests>";
    static const uint8_t input[] =
        "<quests>"
        "<quest><id>first</id><align>left</align><size>small</size>"
        "<title>First title</title><desc>Find <i>Jullian</i> soon</desc></quest>"
        "<quest><id>second</id><align>right</align><size>large</size>"
        "<title>Second title</title><desc>Second description</desc></quest>"
        "</quests>";
    static const uint8_t truncated[] = "<quests><quest><id>Q1</id><title>Cut";
    static const uint8_t unmatched[] =
        "<quests><quest><id>Q1</id><title>Ok</title></bogus></quest></quests>";
    static const uint8_t cross_closed[] = "<quests><quest><id>Q1</id><title>Cut</quests>";
    struct inq_quest_db quests = {0};
    int result = 1;

    CHECK(inq_quests_parse(empty, sizeof empty - 1u, &quests) == INQ_FMT_ERR_BAD_DATA);
    CHECK(quests.items == NULL && quests.count == 0u);
    CHECK(inq_quests_parse(missing_id, sizeof missing_id - 1u, &quests) == INQ_FMT_ERR_BAD_DATA);
    CHECK(quests.items == NULL && quests.count == 0u);
    CHECK(inq_quests_parse(empty_id, sizeof empty_id - 1u, &quests) == INQ_FMT_ERR_BAD_DATA);
    CHECK(quests.items == NULL && quests.count == 0u);
    CHECK(inq_quests_parse(truncated, sizeof truncated - 1u, &quests) == INQ_FMT_ERR_TRUNCATED);
    CHECK(quests.items == NULL && quests.count == 0u);
    CHECK(inq_quests_parse(unmatched, sizeof unmatched - 1u, &quests) == INQ_FMT_ERR_BAD_DATA);
    CHECK(quests.items == NULL && quests.count == 0u);
    CHECK(inq_quests_parse(cross_closed, sizeof cross_closed - 1u, &quests) == INQ_FMT_ERR_BAD_DATA);
    CHECK(quests.items == NULL && quests.count == 0u);
    CHECK(inq_quests_parse(input, sizeof input - 1u, &quests) == INQ_FMT_OK);
    CHECK(quests.count == 2u);
    const struct inq_quest_def *first = inq_quests_find(&quests, "first");
    CHECK(first && text_equals(first->align, "left") && text_equals(first->size, "small"));
    CHECK(text_equals(first->title, "First title"));
    CHECK(text_equals(first->desc, "Find Jullian soon"));
    const struct inq_quest_def *second = inq_quests_find(&quests, "second");
    CHECK(second && text_equals(second->align, "right") && text_equals(second->size, "large"));
    CHECK(text_equals(second->title, "Second title"));
    CHECK(text_equals(second->desc, "Second description"));
    CHECK(inq_quests_find(&quests, "missing") == NULL);

    result = 0;
cleanup:
    inq_quests_free(&quests);
    return result;
}

static int test_notes(void)
{
    static const uint8_t empty[] = "<notes/>";
    static const uint8_t missing_id[] = "<notes><note><text>NoId</text></note></notes>";
    static const uint8_t empty_id[] = "<notes><note><id></id><text>Blank</text></note></notes>";
    static const uint8_t input[] =
        "<notes>"
        "<note><id>first</id><text>First note</text></note>"
        "<note><id>second</id><text>Second note</text></note>"
        "</notes>";
    static const uint8_t truncated[] = "<notes><note><id>N1</id><text>Cut";
    static const uint8_t unmatched[] =
        "<notes><note><id>N1</id><text>Ok</text></bogus></note></notes>";
    static const uint8_t cross_closed[] = "<notes><note><id>N1</id><text>Cut</notes>";
    struct inq_note_db notes = {0};
    int result = 1;

    CHECK(inq_notes_parse(empty, sizeof empty - 1u, &notes) == INQ_FMT_ERR_BAD_DATA);
    CHECK(notes.items == NULL && notes.count == 0u);
    CHECK(inq_notes_parse(missing_id, sizeof missing_id - 1u, &notes) == INQ_FMT_ERR_BAD_DATA);
    CHECK(notes.items == NULL && notes.count == 0u);
    CHECK(inq_notes_parse(empty_id, sizeof empty_id - 1u, &notes) == INQ_FMT_ERR_BAD_DATA);
    CHECK(notes.items == NULL && notes.count == 0u);
    CHECK(inq_notes_parse(truncated, sizeof truncated - 1u, &notes) == INQ_FMT_ERR_TRUNCATED);
    CHECK(notes.items == NULL && notes.count == 0u);
    CHECK(inq_notes_parse(unmatched, sizeof unmatched - 1u, &notes) == INQ_FMT_ERR_BAD_DATA);
    CHECK(notes.items == NULL && notes.count == 0u);
    CHECK(inq_notes_parse(cross_closed, sizeof cross_closed - 1u, &notes) == INQ_FMT_ERR_BAD_DATA);
    CHECK(notes.items == NULL && notes.count == 0u);
    CHECK(inq_notes_parse(input, sizeof input - 1u, &notes) == INQ_FMT_OK);
    CHECK(notes.count == 2u);
    const struct inq_note_def *first = inq_notes_find(&notes, "first");
    CHECK(first && text_equals(first->text, "First note"));
    const struct inq_note_def *second = inq_notes_find(&notes, "second");
    CHECK(second && text_equals(second->text, "Second note"));
    CHECK(inq_notes_find(&notes, "missing") == NULL);

    result = 0;
cleanup:
    inq_notes_free(&notes);
    return result;
}

static bool has_suffix(const char *path, const char *suffix)
{
    size_t path_len = strlen(path);
    size_t suffix_len = strlen(suffix);
    return path_len >= suffix_len && strcmp(path + path_len - suffix_len, suffix) == 0;
}

static bool parse_entry(const struct inq_drpk *archive, size_t index, const char *path,
                        bool is_dlg)
{
    uint8_t *buf = NULL;
    size_t len = 0u;
    enum inq_vfs_error read_err = inq_drpk_read_entry(archive, index, &buf, &len, NULL);
    if (read_err != INQ_VFS_OK) {
        fprintf(stderr, "%s: %s\n", path, inq_vfs_strerror(read_err));
        free(buf);
        return false;
    }

    enum inq_fmt_err parse_err;
    if (is_dlg) {
        struct inq_dlg dlg = {0};
        parse_err = inq_dlg_parse(buf, len, &dlg);
        inq_dlg_free(&dlg);
    } else {
        struct inq_dlt dlt = {0};
        parse_err = inq_dlt_parse(buf, len, &dlt);
        inq_dlt_free(&dlt);
    }
    free(buf);
    if (parse_err != INQ_FMT_OK) {
        fprintf(stderr, "%s: parse error %d\n", path, (int)parse_err);
    }
    return parse_err == INQ_FMT_OK;
}

static int test_archive_entries(const struct inq_vfs *vfs)
{
    size_t paladin_count = 0u;
    size_t failures = 0u;
    for (size_t a = 0u; a < inq_vfs_archive_count(vfs); ++a) {
        const struct inq_drpk *archive = inq_vfs_archive(vfs, a);
        for (size_t i = 0u; i < inq_drpk_entry_count(archive); ++i) {
            char path[INQ_VFS_PATH_MAX];
            CHECK(inq_drpk_entry_path(archive, i, path, sizeof path) == INQ_VFS_OK);
            bool is_dlg = has_suffix(path, ".dlg");
            if (!is_dlg && !has_suffix(path, ".dlt")) {
                continue;
            }
            if (strncmp(path, "local/dlg/", sizeof "local/dlg/" - 1u) == 0 &&
                has_suffix(path, "_pal.dlg")) {
                ++paladin_count;
            }
            if (!parse_entry(archive, i, path, is_dlg)) {
                ++failures;
            }
        }
    }
    CHECK(failures == 0u);
    CHECK(paladin_count >= 225u);
    return 0;
cleanup:
    return 1;
}

static int test_archive_dlt(const struct inq_vfs *vfs, const char *path)
{
    uint8_t *buf = NULL;
    size_t len = 0u;
    struct inq_dlt dlt = {0};
    int result = 1;

    CHECK(inq_vfs_read_alloc(vfs, path, &buf, &len) == INQ_VFS_OK);
    CHECK(inq_dlt_parse(buf, len, &dlt) == INQ_FMT_OK);
    for (size_t i = 0u; i < dlt.entry_count; ++i) {
        const struct inq_dlt_entry *entry = &dlt.entries[i];
        if (entry->id[0] && entry->text && entry->text[0]) {
            CHECK(text_equals(inq_dlt_lookup(&dlt, entry->id), entry->text));
            result = 0;
            break;
        }
    }
    CHECK(result == 0);

cleanup:
    if (result != 0) {
        fprintf(stderr, "%s: string lookup verification failed\n", path);
    }
    inq_dlt_free(&dlt);
    free(buf);
    return result;
}

static int test_archive_journal(const struct inq_vfs *vfs)
{
    uint8_t *quest_buf = NULL;
    uint8_t *note_buf = NULL;
    size_t len = 0u;
    struct inq_quest_db quests = {0};
    struct inq_note_db notes = {0};
    int result = 1;

    CHECK(inq_vfs_read_alloc(vfs, "local/quests.txt", &quest_buf, &len) == INQ_VFS_OK);
    CHECK(inq_quests_parse(quest_buf, len, &quests) == INQ_FMT_OK);
    CHECK(quests.count >= 100u);
    const struct inq_quest_def *quest = NULL;
    for (size_t i = 0u; i < quests.count; ++i) {
        const struct inq_quest_def *item = &quests.items[i];
        if (item->id[0] && item->title && item->title[0] && item->desc && item->desc[0]) {
            quest = inq_quests_find(&quests, item->id);
            break;
        }
    }
    CHECK(quest && quest->title && quest->title[0] && quest->desc && quest->desc[0]);

    CHECK(inq_vfs_read_alloc(vfs, "local/notes.txt", &note_buf, &len) == INQ_VFS_OK);
    CHECK(inq_notes_parse(note_buf, len, &notes) == INQ_FMT_OK);
    CHECK(notes.count >= 300u);

    result = 0;
cleanup:
    inq_quests_free(&quests);
    inq_notes_free(&notes);
    free(quest_buf);
    free(note_buf);
    return result;
}

#define GAMEDATA "/srv/storage/games/inquisitor-port/installed/app/GameData"

static int test_mounted(void)
{
    FILE *probe = fopen(GAMEDATA "/01_local.dat", "rb");
    if (!probe) {
        return 0;
    }
    fclose(probe);

    int result = 1;
    struct inq_vfs *vfs = inq_vfs_create();
    CHECK(vfs);
    CHECK(inq_vfs_mount_gamedata(vfs, GAMEDATA, NULL) == INQ_VFS_OK);
    CHECK(test_archive_entries(vfs) == 0);
    CHECK(test_archive_dlt(vfs, "local/dlg/adeleida_pal.dlt") == 0);
    CHECK(test_archive_dlt(vfs, "local/dlg/truthorn_pal.dlt") == 0);
    CHECK(test_archive_dlt(vfs, "local/dlg/contemburry_pal.dlt") == 0);
    CHECK(test_archive_journal(vfs) == 0);

    result = 0;
cleanup:
    inq_vfs_destroy(vfs);
    return result;
}

int main(void)
{
    return test_dlg() || test_dlt() || test_quests() || test_notes() || test_mounted();
}
