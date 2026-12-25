# FMT-1 — `DRPK` Archive Container & VFS Overlay Specification

*Documentation license: CC BY 4.0 (`LICENSE-docs`). Written strictly from clean-room container observation (`D-001`).*

## 1. Overview & `D-009` Dependency Decision

Each game archive (`.dat`) is a read-only `DRPK` container storing path-indexed files compressed with a simple native chunk codec (raw blocks plus LZSS sliding-window matches and byte-fill RLE runs) masked by a fixed byte XOR key (`0x4A`).

- **`D-009` Review Conclusion:** Zero external decompression libraries (such as `zlib` or third-party compressors) are required. The entire `DRPK` parser, overlay VFS, and stream decoder are implemented in standalone ISO C11 inside `src/vfs/vfs.c`.

## 2. File Layout & `0x4A` Masking

Every `DRPK` file has a minimum size of 22 bytes (`6`-byte header + `16`-byte footer):

1. **Header (`[0x00 .. 0x05]`, unmasked):**
   - Bytes `0..3`: ASCII signature `DRPK` (`44 52 50 4B`).
   - Bytes `4..5`: two-byte version/flags field, observed as `0x00, 0x00` across all 22 verified GOG v1.10.18 EN archives. Readers reject any non-zero value.
2. **XOR-Masked Body (`[0x06 .. EOF - 1]`):**
   - Every byte from offset `6` through `EOF - 1` is XORed with `0x4A` before integer or text decoding.
3. **Trailer Order (from offset `6` upward to `EOF`):**
   - `[0x06 .. entry_table_offset)` — compressed entry chunk streams (`data` region).
   - `entry_table` — `file_count * 24` bytes.
   - `dir_table` — `dir_table_size` bytes (NUL-terminated directory strings).
   - `name_table` — `name_table_size` bytes (NUL-terminated base filenames).
   - `footer` — last `16` bytes (`[EOF - 16 .. EOF)`).

## 3. Footer Layout (16 Bytes, LE, Unmasked via XOR `0x4A`)

| Offset | Type | Field | Contract / Constraint |
| --- | --- | --- | --- |
| `0x00` | `uint32_t` | `file_count` | Number of 24-byte directory records (`<= 500,000`). |
| `0x04` | `uint32_t` | `dir_table_size` | Byte length of `dir_table` (`<= 16 MiB`). |
| `0x08` | `uint32_t` | `name_table_size` | Byte length of `name_table` (`<= 16 MiB`). |
| `0x0C` | `uint32_t` | `max_uncompressed` | Largest uncompressed entry size across the archive (bytes); verified `>= entry.uncompressed_size` across all 112,752 entries (0 mismatches). |

Section offsets are computed backwards from `footer_offset = file_size - 16` using checked subtraction (`payload_avail = footer_offset - 6`):
- `name_table_size <= payload_avail`, `dir_table_size <= remaining`, `file_count * 24 <= remaining`.
- Any violation of total file bounds or individual table bounds is rejected on archive open.

## 4. Directory Entry Table (24 Bytes per Entry, LE, XOR `0x4A`)

| Offset | Type | Field | Description |
| --- | --- | --- | --- |
| `0x00` | `uint32_t` | `dir_offset` | Byte offset into `dir_table` (`0` or `0xFFFFFFFF`/`UINT32_MAX`, used in root-only save containers, when `dir_table_size == 0`; `< dir_table_size` otherwise). |
| `0x04` | `uint32_t` | `name_offset` | Byte offset into `name_table` (`< name_table_size`, must point to a non-empty string). |
| `0x08` | `uint32_t` | `uncompressed_size` | Expected output size in bytes after chunk decoding. |
| `0x0C` | `uint32_t` | `compressed_size` | Compressed stream size in bytes starting at `data_offset`. |
| `0x10` | `uint32_t` | `data_offset` | Absolute file offset (`6 <= data_offset <= entry_table_offset`, `data_offset + compressed_size <= entry_table_offset`; total `sum(compressed_size) <= entry_table_offset - 6` across all entries). |
| `0x14` | `uint16_t` | `first_chunk_len` | Stored `clen` of the first compressed chunk for the entry; verified exact match across all 112,752 entries (0 mismatches). |
| `0x16` | `uint16_t` | `reserved` | Observed values across 112,752 entries: `0x0000` (84,665 entries) and `0xEFBE` (28,087 entries; 0 others). |

Archive open validates the entry sizes and first chunk length.

- With `compressed_size == 0`, both `first_chunk_len` and `uncompressed_size` must be zero.
- A nonzero `compressed_size` must be at least 2 bytes. If `first_chunk_len == 0`, the stream must be exactly 2 bytes and `uncompressed_size` must be zero.
- For a nonzero `first_chunk_len`, require `2 <= first_chunk_len <= compressed_size - 2` and `uncompressed_size > 0`.

## 5. String Pools & Virtual Path Normalization

- When `dir_table_size > 0`, `dir_table[dir_table_size - 1]` must be `'\0'`. When `name_table_size > 0`, `name_table[name_table_size - 1]` must be `'\0'`.
- An entry's raw virtual path is `name` when `dir[0] == '\0'`, or `dir + "/" + name` when `dir` is non-empty.
- Normalized VFS paths convert `'\'` to `'/'` and ASCII `'A'..'Z'` to `'a'..'z'`, reject empty paths, leading/trailing separators, drive prefixes (`X:`), control bytes (`< 0x20` or `0x7F`), duplicate separators, `.` / `..` segments, and lengths `>= 512`.

## 6. Compressed Chunk Stream Framing & Codec

After reading `compressed_size` bytes at `data_offset` and unmasking with `0x4A`:

- An empty entry (`uncompressed_size == 0`) succeeds immediately if `compressed_size == 0` or via an end-of-stream marker `0x0000`.
- Otherwise, repeat while input remains:
  1. Read `clen` (`uint16_t` LE).
  2. If `clen == 0`, require end of compressed buffer (`pos == src_len`) and stop.
  3. Require `clen <= remaining_input`, set `cend = pos + clen`, and read `flag = src[pos++]`.
  4. **RAW chunk (`flag == 0x80`):** Require `clen >= 2` (at least 1 literal payload byte; flag-only `clen == 1` is invalid) and copy `cend - pos` literal bytes to output (typically up to `32,750` uncompressed chunk size). Reject if output exceeds `expected_len`.
  5. **LZSS + RLE chunk (`flag == 0x40`):** Require `clen >= 4`. While `pos < cend`:
     - Read 16-bit big-endian control word `ctrl = (src[pos] << 8) | src[pos + 1]` and require `pos < cend` (at least 1 item follows every control word).
     - Iterate bit index `k = 0..15` while `pos < cend` (`mask = 0x8000 >> k`):
       - **`(ctrl & mask) == 0` (Literal):** Emit 1 byte `src[pos++]`.
       - **`(ctrl & mask) != 0` (Back-reference or RLE fill):** Read 2 bytes `(b0, b1)` and compute `dist = ((size_t)b0 << 4) | ((size_t)b1 >> 4)`:
         - If `dist > 0` (**LZSS match**): `mlen = (b1 & 0x0F) + 3` (`3..18`). Require `dist <= out_pos` and `out_pos + mlen <= expected_len`. Copy `mlen` bytes sequentially byte-by-byte from `dst[out_pos - dist]` (supporting overlapping RLE expansion). Observed cross-chunk back-references (`dist > out_pos - chunk_out_start`) across all 112,752 verified GOG EN entries: `0`.
         - If `dist == 0` (**4-byte RLE fill escape**): Require 2 additional payload bytes `(b2, b3)` inside `[pos .. cend)`. Compute `rlen = (((size_t)b1 & 0x0F) << 8) + (size_t)b2 + 16` (`16..4111`). Require `out_pos + rlen <= expected_len`. Fill `rlen` bytes with byte value `b3`.
     - Require non-zero decoded output (`out_pos > chunk_out_start`) for every non-EOS chunk.
  6. Require final `out_pos == expected_len`; otherwise return `INQ_VFS_ERR_SIZE_MISMATCH`.

## 7. Overlay Precedence & VIM1S Selective Mounting (`D-011`)

- Archives mount atomically in deterministic tier order: `01_*.dat` base packs, unnumbered and `00_*` add-ons, other `02_*` packs, then `02_patch.dat`. Numbered `03_*` through `99_*` packs follow in numeric order, with names ending in `patch.dat` after other packs at the same number. Thus `03_<lang>.dat` overlays the English patch and `03_<lang>patch.dat` overlays the language pack. Ties use ASCII case-insensitive lexical order with a case-sensitive tie-breaker. Later mounts override earlier entries sharing the same normalized virtual path.
- Single-entry reads are capped at `160 MiB` to accommodate localized movies while bounding allocations.
- Selective mounting (`struct inq_vfs_mount_opts`) lets the runtime mount only active class frame packs (`INQ_VFS_CLASS_{PALADIN,PRIEST,THIEF}`), active act image packs (`INQ_VFS_ACT_{1,2,3}`), audio packs (`include_audio`), and video pack (`include_video`) to respect Khadas VIM1S memory budgets.

## 8. GOG v1.10.18 EN Empirical Verification Summary

Verified read-only across all 22 archives via `drpkdump verify` and `drpkdump overlay`:
- **Reader / VFS safety caps:** Pre-allocation footer validation rejects any single archive exceeding `500,000` entries, `16 MiB` per string table, or `32 MiB` retained index memory before allocation; `inq_vfs` bounds directory scans (`<= 256` archives, `<= 256 KiB` path list) and keeps aggregate mounted index + mergesort scratch memory under `48 MiB`, with deterministic `O(N log N)` mergesort deduplication and `O(log N)` binary-search lookup.
- **Archives verified:** 22 (`22/22` opened cleanly, `0` malformed paths or headers)
- **Total archive entries decompressed:** `112,752` (`112,752` passed, `0` failed; `3,886,507,977` uncompressed bytes from `2,316,143,594` compressed bytes under an `8 GiB` cumulative verification ceiling; `reserved=0x0000` on `84,665`, `0xEFBE` on `28,087`; canonical FNV-1a digest `0x7566f1d31bde959c`)
- **Full overlay namespace (`drpkdump overlay`):** `112,321` unique normalized files, `431` shadowed overrides; all `431` overridden paths in `02_patch.dat` (`last_archive_index=21`) verified against earlier archives `0..20`, and `16/16` sampled overrides matched `02_patch.dat` payload hashes cleanly (`content_changed=16`)
- **Selective baseline (`Paladin` + `Act 1`, audio/video off):** `10` archives mounted, `101,264` unique files, `431` overrides
- **Largest single entry (`max_uncomp`):** `59,877,006` bytes (under the `160 MiB` single-read safety cap)
