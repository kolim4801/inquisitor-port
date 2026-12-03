# FMT-4 — Audio and ambient zones

Documentation licensed under [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/).
The census and schema describe observations from the owner's GOG v1.10.18 copy.

## Audio corpus

All 959/959 audio files across the seven `01_audio_*.dat` archives were verified.

| Files | Verified | Encoding |
|---|---:|---|
| `.wav` | 895/895 | 894 RIFF/WAVE PCM (`fmt=1`), 8-bit or 16-bit, mono or stereo, 11025–48000 Hz. One IEEE float32 (`fmt=3`) stereo file at 44100 Hz. |
| `.ogg` | 64/64 | Ogg Vorbis, all stereo at 44100 Hz. |

WAV stores sample parameters in the `fmt ` chunk and interleaved samples in
`data`. RIFF chunk lengths exclude the padding byte following odd-length
payloads. The port converts WAV and Vorbis output to signed 16-bit stereo at
44100 Hz.

## Ambient zones

`data/ambientaudioinfo.txt` is UTF-16LE XML. Its `<infos>` root contains
`<info name="…" exclusive="…">` entries. The entry name identifies a zone
referenced by ambient region bindings in `.map` files. An omitted `exclusive`
attribute defaults to true.

- `<musicNormal>` contains the track name for normal play. All 42/42 music
  tracks referenced by the ambient data are present.
- Each `<sound>` contains an environmental sound name. The `loop` attribute
  accepts `ogg`, `simple`, or `none`. The `from` and `to` attributes
  specify hours from 0 to 23. The `repeat` and `reprange` values are
  milliseconds, and `volume` is a percentage from 0 to 100.
- The environmental references resolve to 65/67 OGG and 142/145 WAV files in
  their respective formats. A WAV fallback is available for `howlingwind`.

## D-009 dependency review

Xiph's `libvorbisfile` provides seekable Vorbis streaming and links against
`libvorbis` and `libogg`. All three use BSD-3-Clause terms and introduce zero
LGPL linkage. Distributions must retain the applicable notices and disclaimers.
[Vorbis COPYING](https://github.com/xiph/vorbis/blob/master/COPYING) ·
[Ogg COPYING](https://github.com/xiph/ogg/blob/master/COPYING)

The estimated static footprint for the three libraries is approximately
350 KiB, varying by target and toolchain. Dynamic builds use the system
libraries. Both link modes discover the codec through optional `pkg-config`
metadata. VIM1S cross-sysroots without `vorbisfile.pc` configure with
`INQ_HAVE_VORBISFILE=0`. The WAV decoder and ambient metadata parser remain
available in that configuration.
