# Dependency Review (`OPEN-019`) & Release Packaging Audit (`B-020`)

*Documentation license: CC BY 4.0 (`LICENSE-docs`). Clean-room provenance and dependency audit for `inquisitorport` (`L0`–`L6`).*

## 1. Dependency Size & Licence Review (`OPEN-019` / `D-009`)

| Dependency | Role | Licence | Static VIM1S (`INQ_STATIC_LINK=ON`) | Dynamic Native (`INQ_STATIC_LINK=OFF`) |
| --- | --- | --- | --- | --- |
| Core C11 + libc / `libm` / `pthreads` | Engine simulation, VFS, `DRPK`, `FMT-1`..`FMT-8`, UI, C11 rasterizer, L6 Eternal | GPL-3.0-only (project) | Statically linked (`musl` libc on `aarch64`) | Dynamic `glibc` / `libm` / `libpthread` |
| `SDL2` (`libSDL2.a` / `sdl2`) | Windowing, events, audio device, GLES2 / software presentation | zlib License | Statically linked `libSDL2.a` (`INQ_STATIC_LINK=ON`) | Dynamic `pkg-config sdl2` |
| `Shaders/xbr/xbr-lv2-noblend` | Hyllian xBR Lv2 No Blend shader | MIT | GLES3/GL procedures loaded dynamically with `SDL_GL_GetProcAddress`; zero compile-time GL linkage | Same dynamic procedure loading |
| `Threads::Threads` | POSIX pthreads for threaded rendering | POSIX platform threads | Linked through the static toolchain | Platform thread linkage |
| `vorbisfile` / `vorbis` / `ogg` (optional) | Vorbis audio stream decode in `01_audio_*.dat` | BSD-3-Clause | Optional static archive when present | Optional dynamic library |
| `FFmpeg` (`libavformat`, `libavcodec`, `libswscale`, `libswresample`, `libavutil`) (optional) | WMV/ASF cutscene decoding from `01_video.dat` | LGPL-2.1+ | **Disabled** (`if(NOT INQ_STATIC_LINK)` in `CMakeLists.txt`; zero static LGPL linkage) | Optional dynamic system libraries only |

### VIM1S Static Binary Audit

- Toolchain: `cmake/toolchain-aarch64-musl.cmake` with `-DINQ_STATIC_LINK=ON` (`RelWithDebInfo`).
- Dynamic section check (`aarch64-linux-gnu-readelf -d` on stripped `inquisitorport`): zero `NEEDED` entries (fully self-contained static executable; zero static LGPL linkage).
- Stripped executable size: `2,965,416 B` (`2.83 MiB`), cleanly within the `<= 8 MiB` `MASTER-PLAN.md` §6 VIM1S flash budget.

### VIM1S Live Build

- The live `aarch64-linux-gnu` Wayland/Panfrost GLES2 build uses `cmake/toolchain-aarch64-gnu.cmake` and `libvorbisfile`; its stripped executable is `1,183,720 B`.

## 2. Clean-Room & Distributable Audit (`B-020`)

- **Repository Clean Gate:** `sh tools/check-clean.sh --allow-self-check .` and CTest `no_cxx`, `check_clean`, and `perf_budgets_documented` verify pure ISO C11 (zero C++, zero Python), zero external proprietary game data, and zero `.dat`/asset leaks.
- **Required Notices in Release Bundle (`dist/`):** `LICENSE` (GPL-3.0-only), `LICENSE-docs` (CC BY 4.0), `CREDITS.md`, `THIRD_PARTY.md`, and `README.md` alongside corresponding source repository (`git HEAD`). No `.dat`, `.exe`, `.dll`, or `.pdf` owner files are redistributed; users supply their own lawful copy of *Inquisitor*.

## 3. External Hardware & Installer Gates

| Gate | Status | Verified Coverage | Remaining External Dependency |
| --- | --- | --- | --- |
| `OWN-1` / `OWN-2` (EN GOG `v1.10.18 (16215)`, `D-016` Wine comparison) | **Complete** | `1:1` Classic visuals, timing, walk parity (`0 ms` delta), `D-015` event pacing, bidirectional `FMT-8` saves (`153f80a`) | — |
| `OWN-3` (CZ / FR / ES GOG installers) | **Externally Blocked** | All Win-1250/Win-1252 lookup tables, UTF-8 transcoding, `--lang cz\|fr\|es` CLI, and UI bounds verified in unit/mounted tests | Owner CZ/FR/ES GOG installers not present on host |
| `OWN-4` / `OWN-5` (physical VIM1S; MSI Claw presentation) | **Verified (Live GLES2 Soaks); Full L4–L6 Matrix Noted** | Live Khadas VIM1S Wayland/Panfrost GLES2 + ALSA Vorbis (1024x768 fullscreen HDMI, 5 cold Act I runs, 10-min Classic Hillbrandt soak, 10-min Eternal Heretic p4 Hillbrandt soak), static aarch64-musl 4T-NEON/idle/1080p-CPU benchmarks, and MSI Claw 1920x1200 Wayland GLES3 (xbr-curved + borders=art) and strict private 0700 save-dir support | Live VIM1S KMSDRM presentation, software-backend 10-min soak, and active combat/town soak (L4-06/L5-04/L6-08) |

Physical VIM1S `v0.2.0` observations (`OWN-4` / `OWN-5`):

- The stripped static `aarch64-musl` binary is `2,965,416 B` (`2.83 MiB`), with zero `NEEDED` entries.
- `x86_64`, `qemu-aarch64`, and physical VIM1S Cortex-A35 match bit-exactly: `test_render` `0x530fb1027def8ac2` (1T/4T, NEON lightmap, and four NEON sprite blitters), Classic `0x6a3681f3ff9c4ffc`, and Eternal `0xedb01c8015cb8bea`.
- `test_budgets` p99 fell from `0.626 ms` (1T) to `0.386 ms` (4T NEON, `1.62x` faster). Peak RSS was `79.16 MiB` (`83,005,440 B`), sprite cache peak `63.82 MiB`, and text cache peak `8.00 MiB`.
- Act I CLI cold load was `0.74 s`; static-menu `--pace event` idle CPU was `0.20%`. A 600-tick Act I soak took `21.35 s`, with `32.73 MiB` peak RSS and thermal readings `45.5 C -> 45.9 C`. The 1080p CPU-xBR + curved + gothic touch borders measurement was `1.24 s`.
- Live Khadas VIM1S `aarch64-linux-gnu` Wayland/Panfrost GLES2 + ALSA Vorbis used the `1,183,720 B` stripped binary at `1024x768` fullscreen HDMI with `xbr-curved` + `borders=art`. `window_wait_events_impl()` clears non-fatal Linux no-udev errors left in `SDL_GetError()` by SDL2's `SDL_PumpEvents()` joystick probe on finite timeouts while keeping strict error checking for event-subsystem shutdown and all other SDL errors.
- Five cold runs took `3.06–3.07 s` wall, with `127.2 MiB` / `130,264–130,280 KiB` peak RSS and bit-identical `0x1fd94d97b55fe6a3` / `0xce0f16eaf5053341` digests.
- The 10-min Classic soak ran `18,000` ticks in `10m 2.13s`, with `132,144 KiB` / `129.05 MiB` peak RSS, `45.5 -> 46.8 C peak -> 46.3 C`, `54%` CPU, `0` major faults, and digest `0xa911be86e6df231a`.
- The 10-min Eternal Heretic p4 soak ran `18,000` ticks in `10m 2.10s`, with `131,948 KiB` / `128.86 MiB` peak RSS, `45.9 -> 46.8 C peak -> 45.8 C`, `55%` CPU, `0` major faults, and digests `0xe2919777841d3829` / `0x7d737a2951a1ff17`.
- MSI Claw 1920x1200 Wayland GLES3 (xbr-curved + borders=art) and strict private 0700 save-dir support were verified. Interactive launches default to fullscreen (`fullscreen=true`, `--fullscreen`); `--window <WxH>` selects a windowed size.
