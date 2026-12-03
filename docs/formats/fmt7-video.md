# FMT-7 — Video

Documentation licensed under [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/).
The corpus description reflects observations from the owner's GOG v1.10.18 copy.

## Video corpus

`01_video.dat` contains five ASF movies. Each carries stereo audio at 44100 Hz.

- `video/movie00.wmv` (960×600, WMV3, WMAv2)
- `video/movie01.wmv` (640×364, WMV2, WMAPro)
- `video/movie02.wmv` (650×370, WMV3, WMAv2)
- `video/movie02a.wmv` (650×370, WMV3, WMAv2)
- `video/movie03.wmv` (720×410, WMV3, WMAv2)

The largest stream after archive decompression is approximately 57.1 MiB,
within the 64 MiB `INQ_VFS_MAX_SINGLE_READ` limit. The ASF payload still
contains compressed video and audio. The player outputs RGBA video and
signed 16-bit stereo PCM at 44100 Hz.

## D-009 dependency review

Dynamic builds optionally discover system FFmpeg 5.1 or later via `pkg-config`
only when `INQ_STATIC_LINK=OFF`. The minimum module versions are
`libavformat >= 59.27`, `libavcodec >= 59.37`, `libswscale >= 6.7`,
`libswresample >= 4.7`, and `libavutil >= 57.28`. FFmpeg libraries built in their LGPL
configuration use LGPL-2.1-or-later terms. The port bundles zero codec
libraries and static builds have zero static LGPL linkage.

Player storage is bounded by one RGBA output frame up to 2048×2048 pixels
with a 64-byte-aligned row stride (up to 16 MiB plus 64 bytes of SIMD tail
padding), a 65536-frame stereo PCM ring (256 KiB), and a compressed stream
buffer up to 64 MiB, plus FFmpeg working memory and bounded I/O and audio
conversion buffers. Static builds, including static VIM1S cross-builds,
compile with `INQ_HAVE_FFMPEG=0`. Dynamic builds without the required system
libraries use the same fallback, which reports video decoding as unavailable.
