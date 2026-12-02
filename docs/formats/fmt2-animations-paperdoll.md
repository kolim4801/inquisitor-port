# FMT-2 — Animations and paperdoll

Tracks OPEN-004 for the GOG v1.10.18 corpus. Archive scope is
`01_anims.dat`, `01_frames.dat`, `01_frames_pal.dat`,
`01_frames_pri.dat`, `01_frames_thi.dat`, and `02_patch.dat`.
Offsets are zero-based and integers are little-endian. Sizes are in bytes.
Resource references are described by layout only.

## Census and limits

The deduplicated VFS overlay resolves exactly **4,876** active winners.

| Resource | Winners | Observed categories |
| --- | ---: | --- |
| `.lp2` | 4,254 | 66 base-character and 4,188 equipment layers |
| `.chr` | 203 | 199 standard `CHAR`, 1 archetype-8 projectile `CHAR`, 3 offset-indexed `C002`/`C003` |
| `.pro` | 226 | Two-phase projectile descriptors |
| `.prj` | 187 | Project XML |
| `.mve` | 6 | Move XML |

Observed LP2 maxima are `max_frames=224`, `max_w=1184`, `max_h=123`,
`max_area=145632`, `max_tail_bytes=9936`, and `max_frame_idx=223`.
Reference kinds are `0..6`. Equipment values are `layer_id=9..73`,
`kind=11`, `tag=93`, `cnt_a=0..8`, `cnt_b=0`, and `cnt_c=0..16`.

Parser caps are 512 frames, 4096 per dimension, 4M pixels (4,194,304) per frame, 64 MiB decoded RGBA+Z bytes per LP2, 1024 tail pairs per list, 512 slots, 8 phases, 16,384 total frames per CHR or PRO, 1 MiB XML/INI input, and 2048 total XML elements per document.
Check offsets, spans, counts, and products before reading or allocating.
Require embedded records to stay within their containing slice.

## LP2 frames

| Offset | Field |
| ---: | --- |
| 0 | `u8` magic `0x12` |
| 1 | `u32 tail_size`, with `tail_off = 5 + tail_size <= len` |
| 5 | `u32 version = 6645` |
| 9 | `u8 = 0` |
| 10 | `u32 frame_count` |

Frame records start at byte 14. Bound the frame region by `tail_off`.
Each record starts with `u32 payload_bytes`.

- `0` consumes only the four-byte size and represents an empty frame.
- `0xfffffffe` represents a final EOF-empty frame in 18 files.
- `0xffffffff` uses the remaining span through `tail_off` as the final
  frame payload in 4,236 files. Both sentinel values require the last frame.
- A nonempty payload begins with `i32 x1, y1, x2, y2` and
  `u32 color_len` (20 bytes total). The following `color_len` bytes
  hold A1R5G5B5 RLE in two-byte units. The rest holds Z RLE in one-byte units.
  Every nonempty frame requires a nonempty Z stream.

Compute dimensions from endpoint differences in a widened signed type.
One observed INT32_MAX-biased bounding box still yields `w=11,h=78`.
Validate the color split before decoding. Color emits exactly `w*h`
pixels. Z normally emits the same count. Six authoring-tool frames
across five files have complete, non-truncated Z streams that emit
`10000` (100×100), `1051392` (1184×888), or `632` (8×79) pixels.
Track decoded Z length separately for these cases and apply the pixel
cap to that length as well.

## LP2 tails and shared character blocks

A `list8` is `u32 count` followed by `count * 8` bytes.
The shared `char_tail` is the following sequence.

```text
192B + list8 + list8 + 56B + list8 + list8 + 8B
```

Base-character LP2 tails start at `tail_off` with `u32 0`,
`u8 0xcf`, `CHAR`, `u32 1`, and `u16 14`. Then come 96 slots,
`char_tail`, and one trailing `0x00` byte. A slot is `u8 0` for
empty or `u8 1` followed by ANIM v1.

The ANIM v1 header is 42 bytes and ends with `u32 frame_count`.
In this tail, each of the following `frame_count` records is 25 bytes.

| Frame offset | Field |
| ---: | --- |
| 0 | `u8 0x02` |
| 1 | `u32 delay_ms` |
| 5, 9 | `i32 dx, dy` |
| 13 | `u16 frame_idx` |
| 15 | `u8 0` |
| 16 | `u8 ref_kind` (0–6) |
| 17, 21 | `u32 w, h` |

The seven-byte footer is `u8 0, u32 0x04049f00, u8 0, u8 0`.
The `ref_kind` values 0–6 identify walk, fight, short-attack 1,
short-attack 2, long-attack, spell 1, and spell 2 action sources in that
order. Validate `frame_idx` against the resolved source's frame count.

The equipment tail starts with a nine-byte prefix (`u32 layer_id`,
`u32 kind=11`, `u8 0`). Two `list8` blocks follow, with counts
`cnt_a` and `cnt_b`. A five-byte separator (`u32 tag=93`, `u8 0`)
precedes the third `list8` block, whose count is `cnt_c`. The third
block ends exactly at EOF.

## CHR

Standard files begin with `CHAR`, `u32 reserved == 0`, and `u16 arch`.
Walk the archetype's ANIM slots, then parse `char_tail`. Within the
initial 192-byte tail block, require `reserved[64..192)` to be zero.

| Archetype | 5 | 7 | 9 | 10 | 12 | 13 | 14 | 16 | 18 | 19 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Slots | 24 | 40 | 72 | 64 | 32 | 48 | 96 | 88 | 48 | 88 |

The projectile `CHAR` uses archetype 8 with 360 slots, of which 56
contain ANIMs. Its trailer is 32 bytes containing eight `i32` fields.

For offset-indexed files, the table starts at byte 18 for `C002` and
byte 22 for `C003`. Read `u16 arch` at `table-14` and `u32 tail_off`
at `table-4`. Table entries resolve to file-relative `A006` slices.
Each slice holds `u32 count` at +40 and its sub-record offsets at +44.
For each file-relative sub-record offset `sub`, require
`u32(sub+2) == sub+6`. Bound the reference terminator within the slice.
At `tail_off`, parse `T004`, `u32 tcnt`, `tcnt * 8` bytes, and
248 trailing bytes.

## PRO

The 32-byte header has `u32 phase_cnt == 2` at +28.
Each phase starts with a nine-byte header containing `u32 acnt` at +5.
Then read `acnt` records, each containing `u8 flag <= 1` and an
embedded ANIM, followed by `u32 phase_tail` for the phase.
See FMT-3 for the common ANIM and PDC layouts. For one spell projectile,
the last PDC in phase 0 has an extended 14-byte trailer with eight zero bytes beyond the six-byte
trailer, shifting the next field by eight bytes.

## PRJ and MVE XML

PRJ starts with the UTF-16LE BOM `FF FE` and uses ASCII-only XML code
points. The first top-level element is `<version>`, which holds an
integer or an `M.N` value. PRJ preserves both the major and minor
version numbers. After `<version>`, zero or more `<char>` siblings
follow. PRJ enforces and preserves the `char → item → proj → move`
hierarchy links and preserves the `approx`, `name`, `move`, `sprite`,
`dx`, and `dy` attributes. It rejects duplicate attributes.
Observed element counts are `char 0..2`, `item 0..2`, `proj 0..16`,
and `move 0..16`.

MVE uses ASCII XML with root `<moves>` and requires a `<version>`
element. The root also contains `<weapon>` and `<spell>` blocks and
top-level `<abilSound>` entries that hold sound references. All three
elements require a non-empty `name` attribute. MVE rejects duplicate
attributes. Each weapon or spell block contains
`<move>` elements with `<index>`, `<sound>`, and an optional
`<effectBack>` animation reference. MVE rejects repeated `<index>`,
`<sound>`, or `<effectBack>` elements within a move. Counts are
`weapon 1..95`, `spell 2..80`, and `move 4..260`.
MVE permits ASCII `<![CDATA[...]]>` sections and rejects literal `]]>`
outside CDATA.

## Foliage sway

The six `gfx.ini` keys are `BatchLoadCharacterGfx`, `CreateLogFile`,
`TreeAnimationBasicSwing`, `TreeAnimationMaxRndDelta`,
`TreeAnimationPeriodMs`, and `TreeAnimationMaxRndPeriodDeltaMS`.
Keys are matched case-insensitively at top level or inside `[Graphics]`.
Other INI sections are ignored.

A bounded periodic model uses per-instance amplitude and period deltas.
The base swing `S` (`TreeAnimationBasicSwing`) and the swing delta `dS`,
whose maximum is set by `TreeAnimationMaxRndDelta`, are expressed in
milli-pixels (1/1000 px).
For base swing `S` and base period `T`, clamp `abs(dS)` and `abs(dT)`
to their respective configured random-delta maxima, taken as nonnegative
bounds. Explicit zero values are used as configured. A zero random-delta
maximum disables that variation. Set `A = max(0, S + dS)` in milli-pixels and
`P = max(1 ms, T + dT)`. A zero amplitude produces zero displacement,
and periods below one second are supported down to 1 ms.
The pixel displacement is
`sway_px(t) = round((A / 1000) * sin(2*pi*((t mod P)/P) + phase))`.
It repeats every `P` and stays within
`[-round(A / 1000), round(A / 1000)]`. The original waveform and
random-delta distribution remain unverified.
