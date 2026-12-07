/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef INQ_FMT_TEXTXML_H
#define INQ_FMT_TEXTXML_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "core/core.h"
#include "fmt/fmt_img.h"

#define INQ_FMT_TEXTXML_MAX_BYTES ((size_t)16u * 1024u * 1024u)
#define INQ_FMT_TEXTXML_MAX_UTF8_BYTES ((INQ_FMT_TEXTXML_MAX_BYTES / 2u) * 3u)

enum inq_xml_tok_kind {
    INQ_XML_TOK_OPEN = 0,
    INQ_XML_TOK_CLOSE,
    INQ_XML_TOK_SELF_CLOSE,
    INQ_XML_TOK_TEXT
};

struct inq_xml_tok {
    enum inq_xml_tok_kind kind;
    const char *name;
    size_t name_len;
    const char *attrs;
    size_t attrs_len;
    const char *text;
    size_t text_len;
};

typedef bool (*inq_xml_tok_cb)(const struct inq_xml_tok *tok, void *user);

/** Convert BOM-marked UTF-16LE or ASCII to a caller-owned UTF-8 string.
 *  INQ_FMT_TEXTXML_MAX_BYTES caps the raw input byte count (UTF-16LE may
 *  expand up to 1.5x in UTF-8). The optional output length excludes the
 *  terminating NUL.
 */
enum inq_fmt_err inq_textxml_to_utf8(const uint8_t *buf, size_t len,
                                     char **out_utf8, size_t *out_len);

enum inq_fmt_err inq_textxml_to_utf8_lang(const uint8_t *buf, size_t len,
                                          enum inq_lang lang,
                                          char **out_utf8, size_t *out_len);

/** Scan an XML fragment with token slices borrowed from the input buffer.
 *  INQ_FMT_TEXTXML_MAX_UTF8_BYTES (24 MiB) caps the decoded UTF-8 input length,
 *  and the input buffer must contain valid NUL-free UTF-8 throughout.
 *  Intentional flat lexical fragment tokenizer: validates element tag names,
 *  quoted attributes, and delimiters while permitting case-mismatched and
 *  unclosed or cross-closed tags per docs/formats/fmt6-text-xml.md. Quoted
 *  attribute strings allow raw '<' and '>'. A NULL callback scans without
 *  emitting. Returning false stops successfully.
 */
enum inq_fmt_err inq_textxml_scan(const char *utf8, size_t len,
                                 inq_xml_tok_cb cb, void *user);

#endif
