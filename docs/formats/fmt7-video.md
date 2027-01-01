# FMT-7 — Video

Documentation licensed under [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/).
The corpus description reflects observations from the owner's GOG v1.10.18 copy.

## Video corpus

`01_video.dat` contains five ASF movies. Each carries stereo audio at 44100 Hz.

- `video/movie00.wmv` (960×600, WMV3, WMAv2)
- `video/movie01.wmv` (640×364, VC-1, WMAPro)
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
configuration use LGPL-2.1-or-later terms. The Windows installer and ZIP
include replaceable DLLs built with the ASF demuxer and the four required
decoders. Linux static builds have zero static LGPL linkage.
On Linux x86_64 and AArch64, static builds (`INQ_STATIC_LINK=ON`, `INQ_HAVE_FFMPEG=0`) support
WMV/ASF playback with a root-owned, non-group/world-writable system `ffmpeg` on
`PATH` in a root-owned directory hierarchy, and either `memfd_create` support or
a writable non-tmpfs `TMPDIR` outside `/tmp`. It uses a separate `ffmpeg`
child process launched with an empty environment,
`PR_SET_NO_NEW_PRIVS`, `RLIMIT_FSIZE=0`, `RLIMIT_CORE=0`, `RLIMIT_CPU` and
`RLIMIT_AS` caps, best-effort network namespace isolation (`CLONE_NEWNET`),
required Landlock filesystem confinement (Linux 6.2+ / Landlock ABI v3+, `LANDLOCK_ACCESS_FS_EXECUTE` limited
to the validated `ffmpeg` binary and its validated ELF `PT_INTERP` dynamic linker; root-owned standard FHS library directories (`/lib*`, `/usr/lib*`, `/usr/local/lib*`) and `/etc/ld.so.*` configuration paths are read-only), and required default-deny seccomp-BPF syscall allowlist constraining `execveat` to `dirfd=6` and `AT_EMPTY_PATH`, with one-shot `SECCOMP_RET_USER_NOTIF` revocation after launch and permitting read-only, memory, pipe and thread operations, read-only self `prlimit64`, and thread-only `clone`, and allowing `newfstatat` only with `AT_EMPTY_PATH` (which also permits nonempty paths), and denying all other syscalls including sockets, signals and filesystem mutation, `ptrace`, `io_uring`, and child process creation, plus
`-protocol_whitelist pipe`, `-threads 1`, `-max_pixels 4194304`, and `-f asf`.
It uses memfd/pipe I/O and pure-C11 ASF header validation. Linux x86_64 and AArch64 dynamic builds without
FFmpeg libraries use the same runtime fallback.
The capability probe checks all four codecs (`wmv2`, `wmv3`, `wmav2`, `wmapro`).
The parent recursively verifies Landlock ABI v3+ directory subtrees, preferring
architecture multiarch library directories and rejecting writable or non-root descendants.
Unread PCM is drained to bounded spill storage so video-only playback can continue
without stalling or dropping audio while storage remains available.

Player storage is bounded by one RGBA output frame up to 2048×2048 pixels
with a 64-byte-aligned row stride (up to 16 MiB plus 64 bytes of SIMD tail
padding), and a compressed stream buffer up to 64 MiB, plus FFmpeg working
memory and bounded I/O and audio conversion buffers. The dynamic libav backend
uses a fixed 256 KiB (65,536-frame) stereo PCM ring. For WMAPro, a second ASF
reader shares the same compressed buffer and reads audio ahead of the video
cursor. This keeps the PCM ring fed when audio packets arrive in large bursts.
The static Linux x86_64 and AArch64 ffmpeg
subprocess backend starts with a 256 KiB ring and may grow it to 16 MiB
(4,194,304 frames) if audio buffers ahead of video; it also holds a second RGBA
frame.
