# FMT-6 — Text, Data, and Dialogue XML Fragments

*Documentation license: CC BY 4.0 (`LICENSE-docs`). Written strictly from clean-room container observation (`D-001`).*

## Corpus census

The data, localization, and patch archives contain 1,438 overlay winners:
8 `.txt`, 1 `.itm`, 1 `.cht`, 720 `.dlg`, and 708 `.dlt`.

- 1,435 files are even-length UTF-16LE with an `FF FE` BOM. The census found
  0 odd-length UTF-16LE files and 0 unpaired surrogates.
- 3 files are 7-bit ASCII without a BOM and contain 0 non-ASCII bytes.

`INQ_FMT_TEXTXML_MAX_BYTES` (16 MiB) caps raw input byte length; valid
UTF-16LE inputs may expand up to 1.5x (at most 24 MiB) when decoded to UTF-8,
and `inq_textxml_scan` uses `INQ_FMT_TEXTXML_MAX_UTF8_BYTES` (24 MiB) on the
decoded UTF-8 stream.

## Fragment syntax

Corpus verification with `fmt6dump verify` reported `1438/1438 ok` and 0 failures.

- Input to `inq_textxml_scan` must be valid NUL-free UTF-8 throughout (across
  text, CDATA, comments, processing instructions, tags, and attribute values).
- Multi-root fragments are permitted.
- Shipped dialogue fragments contain intentional case-mismatched and
  unclosed or cross-closed tags, so `inq_textxml_scan` and `fmt6dump verify`
  intentionally validate UTF-16LE/ASCII decoding, UTF-8 tag and attribute
  names, quoted attributes, and tag delimiters as a flat lexical stream
  without enforcing strict XML DOM tag balancing.
- Element and attribute names start with `[A-Za-z_:]` or a valid UTF-8
  codepoint >= `0x80` and continue with `[A-Za-z0-9_.:-]` or valid UTF-8
  codepoints >= `0x80` (rejecting stray continuations, overlongs, and
  surrogates; 0 failures across 1,438 files).
- Attributes follow `name="value"` or `name='value'` separated by ASCII
  whitespace (`0` malformed tags across 1,438 files).
- Whitespace immediately after `<` or `</`, or between `/` and `>` in
  self-closing tags, is rejected; closing tags also reject internal spaces and
  `/` within the tag name or suffix.
- Unquoted `<` inside a tag is rejected; literal angle brackets inside text
  content may be backslash-escaped as `\<` or `\>`.
- Quoted attribute strings allow raw `<` and `>` comparison operators. The
  corpus contained 5,680 quoted `<` occurrences.
