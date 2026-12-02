# FMT-5 level formats

License for these clean-room format notes is [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/).

## `.map` level data

The file begins with the four bytes `MAP&` and four little-endian
`u32` values in order: `w`, `h`, `tile_w`, and `tile_h`. The
header is followed by `w * h` little-endian `u32` tile entries.

The tile grid is followed by seven sections in this order. Each section
starts with a little-endian `u32` record count.

| Section | Contents |
| --- | --- |
| 0 | Regions with names, destination and other text fields, flags, a counted rectangle list, and a counted list of 48-byte records. |
| 1 | NPCs with coordinates, identifier and script fields, and a counted list of waypoint coordinate pairs. |
| 2 | Interactive objects with names, coordinates, a counted list of sub-points, and names for opening, closing, closed, and locking animations. |
| 3 | Ground items with kind, coordinates, count, subtype, and item identifier. |
| 4 | Traps with flags, kind, and rectangle coordinates in 168-byte records. |
| 5 | A reserved count that must be zero. |
| 6 | Trigger scripts with a name and a counted UTF-16LE payload. The length counts 16-bit code units, including a final NUL when present. Interior NULs and unpaired surrogates are invalid. |

A trailing little-endian zero `u32` must end the file exactly.

`fmt5dump verify` verified 162/162 observed physical `.map` entries.
The maximum observed dimensions were
667 × 750. The largest observed section counts were 195 NPCs, 87 objects,
100 items, 13 traps, and 10 scripts.

## `.mps` navigation mesh

The file begins with the four bytes `MPSC`. Its polygon records contain
vertex coordinates and edge flags. Each polygon requires at least three
vertices. The final record must end at EOF.

`fmt5dump verify` verified exact EOF in 145/145 observed physical `.mps`
entries.

## Related graphics

The same `fmt5dump verify` run verified 322/322 observed physical `.gfx`
LGFX containers. See
[FMT-3 images, UI, and fonts](fmt3-images-ui-fonts.md).
