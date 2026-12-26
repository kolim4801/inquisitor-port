/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "fmt/fmt_textxml.h"
#include "fmt/fmt_img_internal.h"

#include <stdlib.h>
#include <string.h>

static bool read_utf16le(const uint8_t *buf, size_t len, size_t *pos,
                        uint32_t *codepoint)
{
    uint32_t high = inq_u16le(buf + *pos);
    *pos += 2u;
    if (high == 0u || (high >= 0xDC00u && high <= 0xDFFFu)) {
        return false;
    }
    if (high >= 0xD800u && high <= 0xDBFFu) {
        if (len - *pos < 2u) {
            return false;
        }
        uint32_t low = inq_u16le(buf + *pos);
        if (low < 0xDC00u || low > 0xDFFFu) {
            return false;
        }
        *pos += 2u;
        high = 0x10000u + ((high - 0xD800u) << 10u) + (low - 0xDC00u);
    }
    *codepoint = high;
    return true;
}

static size_t utf8_width(uint32_t codepoint)
{
    if (codepoint < 0x80u) {
        return 1u;
    }
    if (codepoint < 0x800u) {
        return 2u;
    }
    if (codepoint < 0x10000u) {
        return 3u;
    }
    return 4u;
}

static void write_utf8(unsigned char *dst, uint32_t codepoint, size_t width)
{
    static const unsigned char prefix[] = {0u, 0u, 0xC0u, 0xE0u, 0xF0u};
    for (size_t i = width; i > 1u; --i) {
        dst[i - 1u] = (unsigned char)(0x80u | (codepoint & 0x3Fu));
        codepoint >>= 6u;
    }
    dst[0] = (unsigned char)(prefix[width] | codepoint);
}

static enum inq_fmt_err convert_utf16le(const uint8_t *buf, size_t len,
                                       char **out_utf8, size_t *out_len)
{
    if (((len - 2u) & 1u) != 0u) {
        return INQ_FMT_ERR_BAD_DATA;
    }
    size_t utf8_len = 0u;
    for (size_t pos = 2u; pos < len;) {
        uint32_t codepoint;
        if (!read_utf16le(buf, len, &pos, &codepoint)) {
            return INQ_FMT_ERR_BAD_DATA;
        }
        size_t width = utf8_width(codepoint);
        if (width > INQ_FMT_TEXTXML_MAX_UTF8_BYTES - utf8_len) {
            return INQ_FMT_ERR_OVERFLOW;
        }
        utf8_len += width;
    }

    char *result = malloc(utf8_len + 1u);
    if (!result) {
        return INQ_FMT_ERR_OOM;
    }
    size_t offset = 0u;
    for (size_t pos = 2u; pos < len;) {
        uint32_t codepoint;
        if (!read_utf16le(buf, len, &pos, &codepoint)) {
            free(result);
            return INQ_FMT_ERR_BAD_DATA;
        }
        size_t width = utf8_width(codepoint);
        write_utf8((unsigned char *)result + offset, codepoint, width);
        offset += width;
    }
    result[utf8_len] = '\0';
    *out_utf8 = result;
    if (out_len) {
        *out_len = utf8_len;
    }
    return INQ_FMT_OK;
}

static enum inq_fmt_err convert_windows_text(const uint8_t *buf, size_t len,
                                              enum inq_lang lang,
                                              char **out_utf8, size_t *out_len);
static bool valid_nul_free_utf8(const uint8_t *buf, size_t len);
static enum inq_fmt_err copy_utf8(const uint8_t *buf, size_t len,
                                  char **out_utf8, size_t *out_len);

enum inq_fmt_err inq_textxml_to_utf8(const uint8_t *buf, size_t len,
                                     char **out_utf8, size_t *out_len)
{
    if (!buf || !out_utf8) {
        return INQ_FMT_ERR_INVALID_ARG;
    }
    *out_utf8 = NULL;
    if (out_len) {
        *out_len = 0u;
    }
    if (len > INQ_FMT_TEXTXML_MAX_BYTES) {
        return INQ_FMT_ERR_OVERFLOW;
    }
    if (len >= 2u && buf[0] == 0xFFu && buf[1] == 0xFEu) {
        return convert_utf16le(buf, len, out_utf8, out_len);
    }
    for (size_t i = 0u; i < len; ++i)
        if (buf[i] == 0u) return INQ_FMT_ERR_BAD_DATA;
    if (valid_nul_free_utf8(buf, len)) return copy_utf8(buf, len, out_utf8, out_len);
    return INQ_FMT_ERR_BAD_DATA;
}

static bool ascii_space(char ch)
{
    return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' ||
           ch == '\v' || ch == '\f';
}

static void trim_space(const char **begin, const char **end)
{
    while (*begin < *end && ascii_space(**begin)) {
        ++*begin;
    }
    while (*begin < *end && ascii_space((*end)[-1])) {
        --*end;
    }
}

static enum inq_fmt_err find_tag_end(const char *pos, const char *end,
                                     const char **out_end)
{
    char quote = '\0';
    for (; pos < end; ++pos) {
        if (quote) {
            /* Quoted script attributes contain raw '<' comparison operators. */
            if (*pos == quote) {
                quote = '\0';
            }
        } else if (*pos == '>') {
            *out_end = pos;
            return INQ_FMT_OK;
        } else if (*pos == '<') {
            return INQ_FMT_ERR_BAD_DATA;
        } else if (*pos == '"' || *pos == '\'') {
            quote = *pos;
        }
    }
    return INQ_FMT_ERR_TRUNCATED;
}

static bool decode_utf8_cp(const char **pos, const char *end, uint32_t *out_cp)
{
    const char *p = *pos;
    if (p >= end) {
        return false;
    }
    uint32_t lead = (unsigned char)*p++;
    uint32_t cp;
    uint32_t minimum;
    size_t continuation_count;
    if (lead < 0x80u) {
        cp = lead;
        minimum = 0u;
        continuation_count = 0u;
    } else if (lead >= 0xC2u && lead <= 0xDFu) {
        cp = lead & 0x1Fu;
        minimum = 0x80u;
        continuation_count = 1u;
    } else if (lead >= 0xE0u && lead <= 0xEFu) {
        cp = lead & 0x0Fu;
        minimum = 0x800u;
        continuation_count = 2u;
    } else if (lead >= 0xF0u && lead <= 0xF4u) {
        cp = lead & 0x07u;
        minimum = 0x10000u;
        continuation_count = 3u;
    } else {
        return false;
    }
    if ((size_t)(end - p) < continuation_count) {
        return false;
    }
    for (size_t i = 0; i < continuation_count; ++i) {
        uint32_t byte = (unsigned char)*p++;
        if ((byte & 0xC0u) != 0x80u) {
            return false;
        }
        cp = (cp << 6) | (byte & 0x3Fu);
    }
    if (cp < minimum || (cp >= 0xD800u && cp <= 0xDFFFu) || cp > 0x10FFFFu) {
        return false;
    }
    *pos = p;
    *out_cp = cp;
    return true;
}

static bool valid_nul_free_utf8(const uint8_t *buf, size_t len)
{
    const char *pos = (const char *)buf;
    const char *end = pos + len;
    while (pos < end) {
        uint32_t cp;
        if (!decode_utf8_cp(&pos, end, &cp) || cp == 0u) {
            return false;
        }
    }
    return true;
}

static enum inq_fmt_err copy_utf8(const uint8_t *buf, size_t len,
                                  char **out_utf8, size_t *out_len)
{
    if (len > INQ_FMT_TEXTXML_MAX_UTF8_BYTES) {
        return INQ_FMT_ERR_OVERFLOW;
    }
    char *result = malloc(len + 1u);
    if (!result) {
        return INQ_FMT_ERR_OOM;
    }
    memcpy(result, buf, len);
    result[len] = '\0';
    *out_utf8 = result;
    if (out_len) {
        *out_len = len;
    }
    return INQ_FMT_OK;
}

static uint32_t decode_windows_byte(enum inq_lang lang, uint8_t byte)
{
    static const uint16_t cp1252_hi[32] = {
        0x20ACu, 0xFFFDu, 0x201Au, 0x0192u, 0x201Eu, 0x2026u, 0x2020u, 0x2021u,
        0x02C6u, 0x2030u, 0x0160u, 0x2039u, 0x0152u, 0xFFFDu, 0x017Du, 0xFFFDu,
        0xFFFDu, 0x2018u, 0x2019u, 0x201Cu, 0x201Du, 0x2022u, 0x2013u, 0x2014u,
        0x02DCu, 0x2122u, 0x0161u, 0x203Au, 0x0153u, 0xFFFDu, 0x017Eu, 0x0178u
    };
    static const uint16_t cp1250_tbl[128] = {
        0x20ACu, 0xFFFDu, 0x201Au, 0xFFFDu, 0x201Eu, 0x2026u, 0x2020u, 0x2021u,
        0xFFFDu, 0x2030u, 0x0160u, 0x2039u, 0x015Au, 0x0164u, 0x017Du, 0x0179u,
        0xFFFDu, 0x2018u, 0x2019u, 0x201Cu, 0x201Du, 0x2022u, 0x2013u, 0x2014u,
        0xFFFDu, 0x2122u, 0x0161u, 0x203Au, 0x015Bu, 0x0165u, 0x017Eu, 0x017Au,
        0x00A0u, 0x02C7u, 0x02D8u, 0x0141u, 0x00A4u, 0x0104u, 0x00A6u, 0x00A7u,
        0x00A8u, 0x00A9u, 0x015Eu, 0x00ABu, 0x00ACu, 0x00ADu, 0x00AEu, 0x017Bu,
        0x00B0u, 0x00B1u, 0x02DBu, 0x0142u, 0x00B4u, 0x00B5u, 0x00B6u, 0x00B7u,
        0x00B8u, 0x0105u, 0x015Fu, 0x00BBu, 0x013Du, 0x02DDu, 0x013Eu, 0x017Cu,
        0x0154u, 0x00C1u, 0x00C2u, 0x0102u, 0x00C4u, 0x0139u, 0x0106u, 0x00C7u,
        0x010Cu, 0x00C9u, 0x0118u, 0x00CBu, 0x011Au, 0x00CDu, 0x00CEu, 0x010Eu,
        0x0110u, 0x0143u, 0x0147u, 0x00D3u, 0x00D4u, 0x0150u, 0x00D6u, 0x00D7u,
        0x0158u, 0x016Eu, 0x00DAu, 0x0170u, 0x00DCu, 0x00DDu, 0x0162u, 0x00DFu,
        0x0155u, 0x00E1u, 0x00E2u, 0x0103u, 0x00E4u, 0x013Au, 0x0107u, 0x00E7u,
        0x010Du, 0x00E9u, 0x0119u, 0x00EBu, 0x011Bu, 0x00EDu, 0x00EEu, 0x010Fu,
        0x0111u, 0x0144u, 0x0148u, 0x00F3u, 0x00F4u, 0x0151u, 0x00F6u, 0x00F7u,
        0x0159u, 0x016Fu, 0x00FAu, 0x0171u, 0x00FCu, 0x00FDu, 0x0163u, 0x02D9u
    };
    if (byte < 0x80u) {
        return byte;
    }
    if (lang == INQ_LANG_CZ) {
        return cp1250_tbl[byte - 0x80u];
    }
    return (byte < 0xA0u) ? cp1252_hi[byte - 0x80u] : byte;
}

static enum inq_fmt_err convert_windows_text(const uint8_t *buf, size_t len,
                                              enum inq_lang lang,
                                              char **out_utf8, size_t *out_len)
{
    size_t utf8_len = 0u;
    for (size_t i = 0u; i < len; ++i) {
        size_t width = utf8_width(decode_windows_byte(lang, buf[i]));
        if (width > INQ_FMT_TEXTXML_MAX_UTF8_BYTES - utf8_len) {
            return INQ_FMT_ERR_OVERFLOW;
        }
        utf8_len += width;
    }
    char *result = malloc(utf8_len + 1u);
    if (!result) {
        return INQ_FMT_ERR_OOM;
    }
    size_t offset = 0u;
    for (size_t i = 0u; i < len; ++i) {
        uint32_t cp = decode_windows_byte(lang, buf[i]);
        size_t width = utf8_width(cp);
        write_utf8((unsigned char *)result + offset, cp, width);
        offset += width;
    }
    result[utf8_len] = '\0';
    *out_utf8 = result;
    if (out_len) {
        *out_len = utf8_len;
    }
    return INQ_FMT_OK;
}

enum inq_fmt_err inq_textxml_to_utf8_lang(const uint8_t *buf, size_t len,
                                          enum inq_lang lang,
                                          char **out_utf8, size_t *out_len)
{
    if (out_utf8) {
        *out_utf8 = NULL;
    }
    if (out_len) {
        *out_len = 0u;
    }
    if (!buf || !out_utf8 || (unsigned int)lang > INQ_LANG_ES) {
        return INQ_FMT_ERR_INVALID_ARG;
    }
    if (len > INQ_FMT_TEXTXML_MAX_BYTES) {
        return INQ_FMT_ERR_OVERFLOW;
    }
    if (len >= 2u && buf[0] == 0xFFu && buf[1] == 0xFEu) {
        return convert_utf16le(buf, len, out_utf8, out_len);
    }
    if (len >= 3u && buf[0] == 0xEFu && buf[1] == 0xBBu && buf[2] == 0xBFu) {
        if (!valid_nul_free_utf8(buf + 3u, len - 3u)) {
            return INQ_FMT_ERR_BAD_DATA;
        }
        return copy_utf8(buf + 3u, len - 3u, out_utf8, out_len);
    }

    bool ascii = true;
    for (size_t i = 0u; i < len; ++i) {
        if (buf[i] == 0u) {
            return INQ_FMT_ERR_BAD_DATA;
        }
        ascii = ascii && buf[i] < 0x80u;
    }
    if (ascii || valid_nul_free_utf8(buf, len)) {
        return copy_utf8(buf, len, out_utf8, out_len);
    }
    return convert_windows_text(buf, len, lang, out_utf8, out_len);
}

static bool valid_xml_name(const char *begin, const char *end)
{
    bool first = true;
    while (begin < end) {
        uint32_t cp;
        if (!decode_utf8_cp(&begin, end, &cp)) {
            return false;
        }
        if (!(cp >= 0x80u || (cp >= 'A' && cp <= 'Z') ||
              (cp >= 'a' && cp <= 'z') || cp == '_' || cp == ':' ||
              (!first && ((cp >= '0' && cp <= '9') || cp == '-' || cp == '.')))) {
            return false;
        }
        first = false;
    }
    return !first;
}

static bool valid_xml_attrs(const char *p, const char *end)
{
    while (p < end) {
        while (p < end && ascii_space(*p)) {
            ++p;
        }
        if (p == end) {
            break;
        }
        const char *name_b = p;
        while (p < end && !ascii_space(*p) && *p != '=') {
            ++p;
        }
        if (!valid_xml_name(name_b, p)) {
            return false;
        }
        while (p < end && ascii_space(*p)) {
            ++p;
        }
        if (p == end || *p != '=') {
            return false;
        }
        ++p;
        while (p < end && ascii_space(*p)) {
            ++p;
        }
        if (p == end || (*p != '"' && *p != '\'')) {
            return false;
        }
        char q = *p++;
        while (p < end && *p != q) {
            ++p;
        }
        if (p == end) {
            return false;
        }
        ++p;
        if (p < end && !ascii_space(*p)) {
            return false;
        }
    }
    return true;
}

static bool parse_tag(const char *begin, const char *end, struct inq_xml_tok *tok)
{
    if (begin < end && *begin == '/') {
        ++begin;
        while (begin < end && ascii_space(*begin)) {
            ++begin;
        }
        while (begin < end && ascii_space(end[-1])) {
            --end;
        }
        if (!valid_xml_name(begin, end)) {
            return false;
        }
        tok->kind = INQ_XML_TOK_CLOSE;
        tok->name = begin;
        tok->name_len = (size_t)(end - begin);
        return true;
    }

    tok->kind = INQ_XML_TOK_OPEN;
    if (begin < end && end[-1] == '/') {
        --end;
        tok->kind = INQ_XML_TOK_SELF_CLOSE;
    }
    const char *name_end = begin;
    while (name_end < end && !ascii_space(*name_end)) {
        ++name_end;
    }
    tok->name = begin;
    tok->name_len = (size_t)(name_end - begin);
    if (!valid_xml_name(tok->name, name_end)) {
        return false;
    }
    trim_space(&name_end, &end);
    if (name_end < end) {
        tok->attrs = name_end;
        tok->attrs_len = (size_t)(end - name_end);
        if (!valid_xml_attrs(tok->attrs, tok->attrs + tok->attrs_len)) {
            return false;
        }
    }
    return true;
}

static const char *scan_text_end(const char *pos, const char *end)
{
    const char *next = pos;
    while (next < end) {
        if (next[0] == '\\' && next + 1 < end &&
            (next[1] == '<' || next[1] == '>' || next[1] == '\\')) {
            next += 2;
            continue;
        }
        if (*next == '<') {
            break;
        }
        ++next;
    }
    return next;
}

static bool starts_with(const char *pos, const char *end,
                        const char *marker, size_t width)
{
    return (size_t)(end - pos) >= width && memcmp(pos, marker, width) == 0;
}

static const char *find_marker(const char *pos, const char *end,
                               const char *marker, size_t width)
{
    for (; (size_t)(end - pos) >= width; ++pos) {
        if (memcmp(pos, marker, width) == 0) {
            return pos;
        }
    }
    return NULL;
}

static bool emit_text(const char *begin, const char *end,
                      inq_xml_tok_cb cb, void *user)
{
    if (!cb || begin == end) {
        return true;
    }
    const struct inq_xml_tok tok = {
        .kind = INQ_XML_TOK_TEXT,
        .text = begin,
        .text_len = (size_t)(end - begin)
    };
    return cb(&tok, user);
}

enum inq_fmt_err inq_textxml_scan(const char *utf8, size_t len,
                                 inq_xml_tok_cb cb, void *user)
{
    if (!utf8) {
        return INQ_FMT_ERR_INVALID_ARG;
    }
    if (len > INQ_FMT_TEXTXML_MAX_UTF8_BYTES) {
        return INQ_FMT_ERR_OVERFLOW;
    }

    const char *end = utf8 + len;
    for (const char *check = utf8; check < end;) {
        uint32_t cp;
        if (!decode_utf8_cp(&check, end, &cp) || cp == 0u) {
            return INQ_FMT_ERR_BAD_DATA;
        }
    }
    const char *pos = utf8;
    while (pos < end) {
        if (*pos != '<') {
            const char *next = scan_text_end(pos, end);
            if (!emit_text(pos, next, cb, user)) {
                return INQ_FMT_OK;
            }
            pos = next;
            continue;
        }

        const char *marker = NULL;
        size_t marker_width = 3u;
        bool cdata = false;
        if (starts_with(pos, end, "<!--", 4u)) {
            pos += 4u;
            marker = "-->";
        } else if (starts_with(pos, end, "<?", 2u)) {
            pos += 2u;
            marker = "?>";
            marker_width = 2u;
        } else if (starts_with(pos, end, "<![CDATA[", 9u)) {
            pos += 9u;
            marker = "]]>";
            cdata = true;
        }
        if (marker) {
            const char *next = find_marker(pos, end, marker, marker_width);
            if (!next) {
                return INQ_FMT_ERR_TRUNCATED;
            }
            if (cdata && !emit_text(pos, next, cb, user)) {
                return INQ_FMT_OK;
            }
            pos = next + marker_width;
            continue;
        }

        if (starts_with(pos, end, "</</", 4u)) {
            pos += 2u;
        }
        ++pos;
        const char *next;
        enum inq_fmt_err tag_err = find_tag_end(pos, end, &next);
        if (tag_err != INQ_FMT_OK) {
            return tag_err;
        }
        struct inq_xml_tok tok = {0};
        if (!parse_tag(pos, next, &tok)) {
            return INQ_FMT_ERR_BAD_DATA;
        }
        if (cb && !cb(&tok, user)) {
            return INQ_FMT_OK;
        }
        pos = next + 1;
    }
    return INQ_FMT_OK;
}
