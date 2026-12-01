# FMT-3 — Images, UI, and fonts

Tracks OPEN-005 for the GOG v1.10.18 corpus. Archive scope is
`01_img_a1..a3.dat`, `01_img_other.dat`, `01_img_ui.dat`, `01_frames.dat`,
`01_anims.dat`, `01_local.dat`, and `02_patch.dat`. Resource references are
described by layout only. Byte offsets are zero-based, and binary integers
are little-endian. Sizes below are in bytes unless otherwise specified.

## Census and limits

The table counts physical entries across the base and patch archives, while the deduplicated VFS overlay (`fmt3dump verify`) resolves 104,613 UI/base FMT-3 winners (94,666 TGA, 1 TGA-named ANIM, 2 BMP, 3 BFI, 7,613 FPF, 2,168 ANI, and 160 UI LGFX) plus 143 non-UI LGFX winners (`fmt3dump verify --include-deferred-lgfx` reports 104,756 ok, 303 UI and level `.gfx` files, 0 failures, and 0 deferred).

| Resource | Observed count |
| --- | ---: |
| Valid TGA | 94,693 |
| TGA-named ANIM descriptor | 1 |
| BMP | 4 |
| BFI | 6 |
| FPF | 7,613 |
| ANI | 2,168 |
| UI LGFX in `01_img_ui.dat` | 160 |

The signature breakdown is 1,073 `.ani` ANIM plus one TGA-named ANIM
(1,074 ANIM total) and 1,095 A002–A006, matching 2,168 `.ani` files
plus one TGA-named descriptor (2,169 descriptors total). The 162 level
and patch LGFX resources are deferred to FMT-5.

Apply `max_dim=4096`, `max_pixels=16M` (16,777,216), and
`max_bytes=64 MiB` to image decoding. Apply `max_glyphs=65536`,
`max_frames=4096`, `max_fpf_recs=4096`, `max_fpf_points=65536`,
`max_lgfx_anims=16384`, `zgrid_max_dim=1024`, and `fx_max_keyframes=1024`
to the corresponding counts and dimensions.
`INQ_SPRITE_CACHE_MAX_BYTES=64 MiB` bounds the sprite cache. Check spans,
products, and offsets before reading or allocating.

## TGA

Dispatch a leading `ANIM` signature as `INQ_FMT_ERR_IS_ANIM` before
interpreting the TGA header. The observed TGA set uses `cmap == 0` and
contains 94,663 type 2 (uncompressed) and 30 type 10 (RLE) images. The
maximum observed width and height are 1467 and 1381, respectively. The
largest observed pixel count is 1,023,700.

Skip the image ID before decoding pixel data. For type 10, the packet
count is the low seven bits plus one. The high bit selects a repeated
pixel, with a literal run otherwise. Bound both input reads and emitted
pixels. Descriptor values observed are `0x00`, `0x01`, `0x08`, and
`0x20`. Bit `0x20` selects top-down ordering and bit `0x10` selects
horizontal reversal. Normalize both axes in the RGBA output.

- 16-bit (89,088) uses A1R5G5B5 with `0x8000` as the alpha bit and
  `0x7C1F` as the transparent magenta key. Zero `0x0000` pixels were
  observed. Expand each 5-bit color channel with `(v*255+15)/31`.
- 24-bit (73) converts BGR to RGBA with opaque alpha.
- 32-bit (5,532) converts BGRA to RGBA, preserving straight alpha for
  descriptors `0x08`, `0x20`, and `0x00`.

## BMP and BFI

The four BMPs are at most 512×512. Decode 24- or 32-bit BI_RGB with
`planes == 1` and `comp == 0`. Reject `INT32_MIN` before taking the
absolute height. Negative height selects top-down rows. Round row stride
up to four bytes and require `offBits + stride*h <= len`, where `h`
is the absolute height. Glyph sheets may use optional luma-derived alpha.

All six BFI files start with the UTF-16LE BOM `FF FE`. The key=value
header includes `FileVersion`, `FontName`, `FontSize`, `LineGap`,
`DefaultChar`, `BreakChar`, `SrcBlendFactor`, `DestBlendFactor`,
`TextScaleX`, and `TextScaleY`. `FileVersion` is a decimal value
(`1.0` observed). The observed D3D blend pairs are 3/2 and 1/4, with 1/4
used for black shadow fonts.

Per-glyph lines carry `Character='...'`, including a literal apostrophe
as a character value. Read the value between the outer quotes. UV fields
`u1`, `v1`, `u2`, and `v2` lie in [0,1], with `-1.0` marking
non-printing glyphs. Metrics include `WidthA/B/C`, `ScreenRect*`, and
`CharAscent`.

## FPFB frame points

The header is four bytes `FPFB`, `u32 ver == 0`, and `u32 payload_size`.
Walk successive chunks in the half-open range `[12, 12 + payload_size)`.
The observed tag layouts give the following spans.

| Tag | Span |
| --- | --- |
| `0x0e` | `5 + cnt*6` |
| `0x2e` | `5 + cnt*9` |
| `0x28` | `11 + cnt*4` |
| `0x08` | `8 + cnt*7` |
| `0x20` | Four-byte prefix followed by a nested chunk |

Require chunks to consume the payload exactly and cap the accumulated
point count. The following fields are `i32 bbox[4]`, `u32`, `u8`,
and `u32 rec_count`. The observed record count is at most 413. The
`rec_count * 41` record bytes extend to exact EOF.

## ANI descriptors

`ANIM` versions 0 and 1 share a 42-byte header comprising the signature
and version, followed by `i32 box[4]`, three `u32`, two `u8`, and
`u32 frame_count`. A v0 frame is `u32 slen`, `slen` reference bytes,
and 36 trailing bytes. A v1 frame is `u8 has_quad`, four delay bytes,
32 geometry bytes if `has_quad` is set or eight otherwise, then
`u32 slen`, `slen` reference bytes, and eight trailing bytes.
On `.pdc`-driven FX animations, `ANIM` frames may have `slen == 0`
(an empty sprite path).

The seven-byte footer is `[u8, u32, u8 f5, u8 f6]`. On 143 standalone
FX files, a trailing .pdc section has a 20-byte prefix, then `pdc_cnt`
records of 13 bytes, `u32 slen`, and `slen` reference bytes each. The
section ends in a six- or 14-byte trailer. Embedded UI extensions are
described below.

For A002–A006, the count and offset-table positions are as follows.

| Signature | Count / offsets |
| --- | --- |
| A002 | 57 / 61 |
| A003, A005 | 45 / 49 |
| A004, version 0 | 45 / 49 |
| A004, other versions | 65 / 69 |
| A006 | 40 / 44 |

Each offset `off` points to `u16 colorkey`, then `u32 str_off` equal
to `off + 6`, followed by a NUL-terminated resource reference. Check
that the entire record and its terminator fall within the input span.

## LGFX (UI and Level Roots)

The header is `LGFX`, `u32 ver == 1`, `u8 tag`, and
`i32 root_rect[4]`. Observed root box widths are 800–1680 and heights
are 600–1005. Eighteen boxes are 800×600.

The root node starts with `u32 id`, `u8 flag`, `u32 nlen`,
`name[nlen]`, 21 layout bytes, and `u32 anim_cnt`. Embedded ANIM v1
entries follow.

The embedded ANIM footer starts with `u8 has_zgrid` (0 or 1). A value
of 1 adds a 28-byte header with `u32 mw, mh, cw, ch` at offsets
`+12..+27`, followed by `mw * mh * 2` cell bytes. The remaining fields
are `u32 flags`, `u8 has_fx`, and `u8 has_pdc`, with the corresponding
payloads when present.

Kind 1 FX stores `u32 kf_cnt` at offset `+17` and spans
`25 + kf_cnt * 20` bytes. Across all 303 files, observed counts range
from 0 to 27. A count of 1 matches the 45-byte UI observation, and a
count of 0 spans 25 bytes. Kind 2 spans 23 bytes.

Each `.pdc` header starts with `u32 pdc_ver` at offset 0. Across the
verified corpus, `pdc_ver == 0` always carries a 6-byte trailer
(42/42 standalone `.ani`), and `pdc_ver == 1` carries a 14-byte trailer
(101/101 standalone `.ani` and 3,006/3,006 `.gfx` `.pdc` streams,
0 exceptions). In LGFX, trailer length is deterministic from `pdc_ver`
with no fallback (`pdc_ver == 0` -> 6 bytes, `pdc_ver == 1` -> 14 bytes).
Every valid LGFX root requires `u8 has_zgrid` (with a valid z-grid payload
when set), followed sequentially by seven `[u32 count][items]` sections
(`List 0..List 6`, 28 bytes total when all seven are empty). Unobserved
nonzero `List 0` (`root_grp_cnt`), `List 2`, and `List 5` counts are rejected
as unsupported; the first nonzero deferred list requires minimum per-record
bytes beyond the 28 empty-count baseline (`List 1` / `root_widget_cnt`: 25 B,
`List 3`: 18 B, `List 4`: 56 B, `List 6`: exact 37 B per record), and
empty roots require exact EOF after 28 bytes.

Observed widget tails depend on the control subtype. The `_btn` and
`_btr` tails span 35 bytes, `_vpb` tails span 45 bytes, and automap
tails span 45 bytes. Some controls contain multiple tail records. Nested
`*_uic` sub-panels form a recursive LGFX child tree. Full subtype
dispatch, tail field semantics, multi-record control layouts, embedded
.pdc layouts, and child-tree traversal are deferred to L3.
