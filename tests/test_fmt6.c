/* SPDX-License-Identifier: GPL-3.0-or-later */

#include "core/core.h"
#include "fmt/fmt_textxml.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); \
        exit(EXIT_FAILURE); \
    } \
} while (0)

static void check_conversion(struct inq_hash64 *hash, const uint8_t *input,
                             size_t input_len, const uint8_t *expected,
                             size_t expected_len)
{
    char *output = NULL;
    size_t output_len = 0;

    CHECK(inq_textxml_to_utf8(input, input_len, &output, &output_len) == INQ_FMT_OK);
    CHECK(output != NULL && output_len == expected_len);
    CHECK(memcmp(output, expected, output_len) == 0);
    inq_hash64_u64_le(hash, output_len);
    inq_hash64_bytes(hash, output, output_len);
    free(output);
}

static void check_bad_encoding(const uint8_t *input, size_t len)
{
    char *output = NULL;
    size_t output_len = 0;

    CHECK(inq_textxml_to_utf8(input, len, &output, &output_len) == INQ_FMT_ERR_BAD_DATA);
}

static const struct expected_token {
    enum inq_xml_tok_kind kind;
    const char *name;
    const char *attrs;
    const char *text;
} expected_tokens[] = {
    { INQ_XML_TOK_OPEN,       "first",  "k=\"a>b\"", "" },
    { INQ_XML_TOK_TEXT,       "",       "",          "hi" },
    { INQ_XML_TOK_CLOSE,      "first",  "",          "" },
    { INQ_XML_TOK_SELF_CLOSE, "solo",   "x='1'",     "" },
    { INQ_XML_TOK_OPEN,       "second", "",          "" },
    { INQ_XML_TOK_TEXT,       "",       "",          "bye" },
    { INQ_XML_TOK_CLOSE,      "second", "",          "" },
};

struct scan_state {
    size_t count;
    size_t limit;
    struct inq_hash64 *hash;
};

static void check_slice(struct inq_hash64 *hash, const char *actual, size_t len,
                        const char *expected)
{
    CHECK(len == strlen(expected));
    inq_hash64_u64_le(hash, len);
    if (len != 0) {
        CHECK(actual != NULL && memcmp(actual, expected, len) == 0);
        inq_hash64_bytes(hash, actual, len);
    }
}

static bool check_token(const struct inq_xml_tok *tok, void *user)
{
    struct scan_state *state = user;
    const struct expected_token *expected;

    CHECK(state->count < sizeof(expected_tokens) / sizeof(expected_tokens[0]));
    expected = &expected_tokens[state->count++];
    CHECK(tok->kind == expected->kind);
    inq_hash64_u32_le(state->hash, (uint32_t)tok->kind);
    check_slice(state->hash, tok->name, tok->name_len, expected->name);
    check_slice(state->hash, tok->attrs, tok->attrs_len, expected->attrs);
    check_slice(state->hash, tok->text, tok->text_len, expected->text);
    return state->limit == 0 || state->count < state->limit;
}

static bool unexpected_token(const struct inq_xml_tok *tok, void *user)
{
    (void)tok;
    (void)user;
    CHECK(0);
    return false;
}

static void check_lang_tests(void)
{
    static const uint8_t utf16le[] = {
        0xff, 0xfe, '<', 0, 't', 0, '>', 0, 0x0d, 0x01,
        '<', 0, '/', 0, 't', 0, '>', 0
    };
    static const uint8_t utf8_bom[] = "\xEF\xBB\xBF<t>\xC4\x8D</t>";
    static const uint8_t utf8[] = "<t>\xC4\x8D</t>";
    static const uint8_t cp1250[] = "<t>\xE8\xF8\x9A\x9E\xEC\xF9</t>";
    static const uint8_t cp1252[] = "<t>\xE9\xF1\xBF\xA1\x9C</t>";
    static const char cz[] = "<t>\xC4\x8D\xC5\x99\xC5\xA1\xC5\xBE\xC4\x9B\xC5\xAF</t>";
    static const char western[] = "<t>\xC3\xA9\xC3\xB1\xC2\xBF\xC2\xA1\xC5\x93</t>";
    static const struct {
        const uint8_t *input;
        size_t len;
        enum inq_lang lang;
        const char *expected;
    } cases[] = {
        { utf16le, sizeof utf16le, INQ_LANG_EN, "<t>\xC4\x8D</t>" },
        { utf8_bom, sizeof utf8_bom - 1u, INQ_LANG_EN, "<t>\xC4\x8D</t>" },
        { utf8, sizeof utf8 - 1u, INQ_LANG_EN, "<t>\xC4\x8D</t>" },
        { cp1250, sizeof cp1250 - 1u, INQ_LANG_CZ, cz },
        { cp1252, sizeof cp1252 - 1u, INQ_LANG_FR, western },
        { cp1252, sizeof cp1252 - 1u, INQ_LANG_ES, western },
    };
    static const uint8_t nul[] = "<t>a\0b</t>";
    static const uint8_t bad_bom[] = "\xEF\xBB\xBF<t>\xE9</t>";

    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        char *output = NULL;
        size_t len = 0;
        CHECK(inq_textxml_to_utf8_lang(cases[i].input, cases[i].len, cases[i].lang,
                                       &output, &len) == INQ_FMT_OK);
        CHECK(output != NULL && len == strlen(cases[i].expected));
        CHECK(memcmp(output, cases[i].expected, len) == 0);
        free(output);
    }

    char *output = NULL;
    size_t len = 0;
    CHECK(inq_textxml_to_utf8_lang(nul, sizeof nul - 1u, INQ_LANG_CZ,
                                   &output, &len) == INQ_FMT_ERR_BAD_DATA);
    CHECK(inq_textxml_to_utf8_lang(bad_bom, sizeof bad_bom - 1u, INQ_LANG_FR,
                                   &output, &len) == INQ_FMT_ERR_BAD_DATA);
    CHECK(inq_textxml_to_utf8_lang(utf8, sizeof utf8 - 1u, (enum inq_lang)99,
                                   &output, &len) == INQ_FMT_ERR_INVALID_ARG);
}

int main(void)
{
    static const uint8_t utf16[] = {
        0xff, 0xfe, 0x59, 0x01, 0x0d, 0x01, 0x3d, 0xd8, 0x00, 0xde
    };
    static const uint8_t utf8[] = {
        0xc5, 0x99, 0xc4, 0x8d, 0xf0, 0x9f, 0x98, 0x80
    };
    static const uint8_t ascii[] = { 'A', 'b', '7', '\n' };
    static const uint8_t high_surrogate[] = { 0xff, 0xfe, 0x3d, 0xd8 };
    static const uint8_t low_surrogate[] = { 0xff, 0xfe, 0x00, 0xde };
    static const uint8_t utf16_nul[] = {
        0xff, 0xfe, 'a', 0x00, 0x00, 0x00, 'b', 0x00
    };
    static const uint8_t ascii_nul[] = { 'a', 0x00, 'b' };
    static const uint8_t high_byte[] = { 'a', 0x80 };
    static const char xml[] =
        "<?xml version=\"1.0\"?><!-- ignore --><first k=\"a>b\">hi</first>"
        "<solo x='1'/><second>bye</second>";
    struct inq_hash64 hash;
    struct scan_state full = { 0, 0, &hash };
    struct scan_state early = { 0, 2, &hash };

    inq_hash64_init(&hash);
    check_conversion(&hash, utf16, sizeof(utf16), utf8, sizeof(utf8));
    check_conversion(&hash, ascii, sizeof(ascii), ascii, sizeof(ascii));
    check_bad_encoding(utf16, sizeof(utf16) - 1);
    check_bad_encoding(high_surrogate, sizeof(high_surrogate));
    check_bad_encoding(low_surrogate, sizeof(low_surrogate));
    check_bad_encoding(utf16_nul, sizeof(utf16_nul));
    check_bad_encoding(ascii_nul, sizeof(ascii_nul));
    check_bad_encoding(high_byte, sizeof(high_byte));

    CHECK(inq_textxml_scan(xml, sizeof(xml) - 1, check_token, &full) == INQ_FMT_OK);
    CHECK(full.count == 7);
    CHECK(inq_textxml_scan(xml, sizeof(xml) - 1, check_token, &early) == INQ_FMT_OK);
    CHECK(early.count == 2);
    CHECK(inq_textxml_scan("<tag", 4, unexpected_token, NULL) == INQ_FMT_ERR_TRUNCATED);
    CHECK(inq_textxml_scan("<!--", 4, unexpected_token, NULL) == INQ_FMT_ERR_TRUNCATED);
    CHECK(inq_textxml_scan("</>", sizeof "</>" - 1u, unexpected_token, NULL) == INQ_FMT_ERR_BAD_DATA);
    CHECK(inq_textxml_scan("</foo bar>", sizeof "</foo bar>" - 1u, unexpected_token, NULL) == INQ_FMT_ERR_BAD_DATA);
    CHECK(inq_textxml_scan("</a/b>", sizeof "</a/b>" - 1u, unexpected_token, NULL) == INQ_FMT_ERR_BAD_DATA);
    CHECK(inq_textxml_scan("</foo >", sizeof "</foo >" - 1u, NULL, NULL) == INQ_FMT_OK);
    static const char bad_lt[] = "<open <next/>";
    /* Quoted comparison expressions may contain raw angle brackets. */
    static const char ok_attr_lt[] = "<ok attr=\"a<b\"/>";
    static const char ok_attr_gt[] = "<ok attr=\"a>b\"/>";
    static const char bad_name_start[] = "<1bad/>";
    static const char bad_name_char[] = "<bad=x/>";
    CHECK(inq_textxml_scan(bad_lt, sizeof bad_lt - 1u, NULL, NULL) == INQ_FMT_ERR_BAD_DATA);
    CHECK(inq_textxml_scan(ok_attr_lt, sizeof ok_attr_lt - 1u, NULL, NULL) == INQ_FMT_OK);
    CHECK(inq_textxml_scan(ok_attr_gt, sizeof ok_attr_gt - 1u, NULL, NULL) == INQ_FMT_OK);
    CHECK(inq_textxml_scan(bad_name_start, sizeof bad_name_start - 1u, NULL, NULL) == INQ_FMT_ERR_BAD_DATA);
    CHECK(inq_textxml_scan(bad_name_char, sizeof bad_name_char - 1u, NULL, NULL) == INQ_FMT_ERR_BAD_DATA);

    static const char utf8_name[] = "<\xC5\x99/>";
    static const char stray_continuation[] = "<\x80/>";
    static const char invalid_utf8_lead[] = "<\xFF/>";
    static const char escaped_text[] = "<t>\\<label\\></t>";
    static const char bare_attr[] = "<t bad/>";
    static const char unquoted_attr[] = "<t a=1/>";
    static const char adjacent_attrs[] = "<t a=\"1\"b=\"2\"/>";
    static const char trailing_bare_attr[] = "<t a=\"1\" junk/>";
    CHECK(inq_textxml_scan(utf8_name, sizeof utf8_name - 1u, NULL, NULL) == INQ_FMT_OK);
    CHECK(inq_textxml_scan(stray_continuation, sizeof stray_continuation - 1u, NULL, NULL) == INQ_FMT_ERR_BAD_DATA);
    CHECK(inq_textxml_scan(invalid_utf8_lead, sizeof invalid_utf8_lead - 1u, NULL, NULL) == INQ_FMT_ERR_BAD_DATA);
    CHECK(inq_textxml_scan(escaped_text, sizeof escaped_text - 1u, NULL, NULL) == INQ_FMT_OK);
    CHECK(inq_textxml_scan(bare_attr, sizeof bare_attr - 1u, NULL, NULL) == INQ_FMT_ERR_BAD_DATA);
    CHECK(inq_textxml_scan(unquoted_attr, sizeof unquoted_attr - 1u, NULL, NULL) == INQ_FMT_ERR_BAD_DATA);
    CHECK(inq_textxml_scan(adjacent_attrs, sizeof adjacent_attrs - 1u, NULL, NULL) == INQ_FMT_ERR_BAD_DATA);
    CHECK(inq_textxml_scan(trailing_bare_attr, sizeof trailing_bare_attr - 1u, NULL, NULL) == INQ_FMT_ERR_BAD_DATA);
    CHECK(inq_textxml_scan("< bad>", 6u, NULL, NULL) == INQ_FMT_ERR_BAD_DATA);
    CHECK(inq_textxml_scan("</ string>", sizeof "</ string>" - 1u, NULL, NULL) == INQ_FMT_OK);
    CHECK(inq_textxml_scan("<string id=\"1\">x</</string>", sizeof "<string id=\"1\">x</</string>" - 1u, NULL, NULL) == INQ_FMT_OK);
    CHECK(inq_textxml_scan("<bad / >", 8u, NULL, NULL) == INQ_FMT_ERR_BAD_DATA);
    CHECK(inq_textxml_scan("<ok >", 5u, NULL, NULL) == INQ_FMT_OK);
    CHECK(inq_textxml_scan("<ok a=\"1\" />", 12u, NULL, NULL) == INQ_FMT_OK);
    CHECK(inq_textxml_scan("", INQ_FMT_TEXTXML_MAX_UTF8_BYTES + 1u, NULL, NULL) == INQ_FMT_ERR_OVERFLOW);

    size_t big_len = INQ_FMT_TEXTXML_MAX_BYTES + 4u;
    char *big = malloc(big_len);
    CHECK(big != NULL);
    memset(big, ' ', INQ_FMT_TEXTXML_MAX_BYTES);
    memcpy(big + INQ_FMT_TEXTXML_MAX_BYTES, "<a/>", 4u);
    CHECK(inq_textxml_scan(big, big_len, NULL, NULL) == INQ_FMT_OK);
    free(big);

    static const char nul_text[] = "<t>a\0b</t>";
    static const char bad_utf8_text[] = "<t>\x80</t>";
    static const char bad_utf8_cdata[] = "<![CDATA[\xFF]]>";
    static const char nul_attr[] = "<t a=\"x\0y\"/>";
    static const char bad_utf8_attr[] = "<t a=\"\xC0\xAF\"/>";
    static const char ok_utf8_all[] = "<t a=\"\xC5\x99\">\xC4\x8D<![CDATA[\xF0\x9F\x98\x80]]></t>";
    CHECK(inq_textxml_scan(nul_text, sizeof nul_text - 1u, NULL, NULL) == INQ_FMT_ERR_BAD_DATA);
    CHECK(inq_textxml_scan(bad_utf8_text, sizeof bad_utf8_text - 1u, NULL, NULL) == INQ_FMT_ERR_BAD_DATA);
    CHECK(inq_textxml_scan(bad_utf8_cdata, sizeof bad_utf8_cdata - 1u, NULL, NULL) == INQ_FMT_ERR_BAD_DATA);
    CHECK(inq_textxml_scan(nul_attr, sizeof nul_attr - 1u, NULL, NULL) == INQ_FMT_ERR_BAD_DATA);
    CHECK(inq_textxml_scan(bad_utf8_attr, sizeof bad_utf8_attr - 1u, NULL, NULL) == INQ_FMT_ERR_BAD_DATA);
    CHECK(inq_textxml_scan(ok_utf8_all, sizeof ok_utf8_all - 1u, NULL, NULL) == INQ_FMT_OK);

    check_lang_tests();
    printf("FMT6_DIGEST=0x%016" PRIx64 "\n", inq_hash64_finish(&hash));
    return EXIT_SUCCESS;
}
