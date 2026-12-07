# FMT8 — INI configuration

Documentation licensed under [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/).
The corpus description reflects observations from the owner's GOG v1.10.18 copy.

## `GameData/d3dparams.ini`

This text INI configures the Direct3D runtime and display. It accepts CR, LF,
and CRLF line endings and an optional leading UTF-8 BOM. Recognized section
names are `[D3D]`, `[D3DParams]`, `[Display]`, and `[Graphics]`. Line comments
use `#`, `;`, or `//`. Block comments use `/* ... */`, including the
`/** ... */` form. An unterminated block comment causes the parse to fail.
Numeric values accept decimal or `0x` hexadecimal notation.

| Key | Type | GOG default | Meaning |
| --- | --- | ---: | --- |
| `StartWindowed` | `int` | `0` | `0` starts fullscreen and `1` starts windowed. |
| `InitialScreenWidth` | `int` | `1024` | Initial width in pixels. |
| `InitialScreenHeight` | `int` | `768` | Initial height in pixels. |
| `MaxRefreshRate` | `int` | `100` | Maximum refresh rate in Hz. |
| `AllowNonPow2Textures` | `int` | `1` | Allows textures with non-power-of-two dimensions. |
| `WantMotionBlur` | `int` | `1` | Requests motion blur. |
| `VertexBufferFlushNumVertices` | `int` | `32` | Vertex count for flushing the vertex buffer. |
| `MaxPointPrimitiveCount` | `int` | `32` | Point primitive limit. |
| `MaxLinePrimitiveCount` | `int` | `16` | Line primitive limit. |
| `MaxTrianglePrimitiveCount` | `int` | `8` | Triangle primitive limit. |
| `FullScreenPresentationInterval` | `uint32_t` | `2147483648` | `0x80000000` means immediate presentation with VSync off. Other nonzero values, such as `1`, enable VSync. |

`FullScreenPresentationInterval` requires an unsigned 32-bit type because
`0x80000000` exceeds `INT32_MAX`. The port defaults to 800 × 600 under D-014.
`--d3dparams` or the user's `settings.ini` can override those dimensions.
Under D-014 and OPEN-015, the port clamps width to `[800, 7680]` and height
to `[600, 4320]` to keep the HUD usable.

## `GameData/gfx.ini`

`inq_gfx_ini_parse` reads graphics and foliage animation settings from
`[Graphics]` or from unsectioned entries. The port loads `GameData/gfx.ini`
automatically. `--gfx-ini` selects a different file.

| Key | GOG default | Meaning |
| --- | ---: | --- |
| `BatchLoadCharacterGfx` | `1` | Enables batch loading of character graphics. |
| `CreateLogFile` | `0` | Controls graphics log creation, disabled in the GOG retail build. |
| `TreeAnimationBasicSwing` | `14000` | Base sway amplitude. |
| `TreeAnimationMaxRndDelta` | `8000` | Maximum random variation in sway amplitude. |
| `TreeAnimationPeriodMs` | `7000` | Base sway period in milliseconds. |
| `TreeAnimationMaxRndPeriodDeltaMS` | `10000` | Maximum random variation in the period, in milliseconds. |

At a high level, the foliage displacement is the per-tree amplitude scaled
by the periodic sway waveform at the tree's current phase, then converted to
pixels. Amplitude and period derive from their configured base values and
deterministic per-tree variation. The same tree, settings, and simulation
time yield the same displacement. `inq_tree_sway_offset_px` evaluates the
pixel offset, and `inq_world_tree_sway_px` exposes it to the world renderer.
