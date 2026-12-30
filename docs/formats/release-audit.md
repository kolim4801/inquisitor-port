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
| `FFmpeg` (`libavformat`, `libavcodec`, `libswscale`, `libswresample`, `libavutil`) (optional) | WMV/ASF cutscene decoding from `01_video.dat` | LGPL-2.1+ | Zero static LGPL linkage; runtime system `ffmpeg` subprocess when available | Optional dynamic system or bundled LGPL-2.1+ shared libraries; minimal VIM1S `asf` + `wmv2/wmv3/wmav2/wmapro` build is `3.2 MiB` with only `libc.so.6` / `libm.so.6` dependencies |

Static Linux x86_64 and AArch64 builds (`INQ_STATIC_LINK=ON`, `INQ_HAVE_FFMPEG=0`) play WMV/ASF
cutscenes with a root-owned, non-group/world-writable system `ffmpeg` on `PATH`
in a root-owned directory hierarchy, and either `memfd_create` support or a
writable non-tmpfs `TMPDIR` outside `/tmp`, using a separate `ffmpeg` child
process launched with an empty environment, `PR_SET_NO_NEW_PRIVS`,
`RLIMIT_FSIZE=0`, `RLIMIT_CORE=0`, `RLIMIT_CPU` and `RLIMIT_AS` caps,
best-effort network namespace isolation (`CLONE_NEWNET`), required Landlock
filesystem confinement (Linux 6.2+ / Landlock ABI v3+, `LANDLOCK_ACCESS_FS_EXECUTE` limited to the validated
`ffmpeg` binary and its validated ELF `PT_INTERP` dynamic linker; root-owned
standard FHS library directories (`/lib*`, `/usr/lib*`, `/usr/local/lib*`) and
`/etc/ld.so.*` configuration paths are read-only),
and required default-deny seccomp-BPF syscall allowlist constraining `execveat` to `dirfd=6` and `AT_EMPTY_PATH`, with one-shot `SECCOMP_RET_USER_NOTIF` revocation after launch and permitting read-only, memory, pipe and thread operations, read-only self `prlimit64`, and thread-only `clone`, and allowing `newfstatat` only with `AT_EMPTY_PATH` (which also permits nonempty paths), and denying all other syscalls including sockets, signals and filesystem mutation, `ptrace`, `io_uring`, and child process creation, plus `-protocol_whitelist pipe`, `-threads 1`,
`-max_pixels 4194304`, and `-f asf`. It uses memfd/pipe I/O and pure-C11 ASF
header validation.

### VIM1S Static Binary Audit

- Toolchain: `cmake/toolchain-aarch64-musl.cmake` with `-DINQ_STATIC_LINK=ON` (`RelWithDebInfo`).
- Dynamic section check (`aarch64-linux-gnu-readelf -d` on stripped `inquisitorport`): zero `NEEDED` entries (fully self-contained static executable; zero static LGPL linkage).
- Stripped executable size: `2,965,416 B` (`2.83 MiB`), cleanly within the `<= 8 MiB` `MASTER-PLAN.md` §6 VIM1S flash budget.

### VIM1S Live Build

- The live `aarch64-linux-gnu` Wayland/Panfrost GLES2 build uses `cmake/toolchain-aarch64-gnu.cmake`, enables `libvorbisfile` and dynamic LGPL-2.1+ FFmpeg 7.1.6 (`INQ_HAVE_FFMPEG=1`), and has a `1,183,720 B` stripped executable. Its five stripped FFmpeg `.so` files total `3.2 MiB` in `lib/`, with only the `asf` demuxer and `wmv2`, `wmv3`, `wmav2`, and `wmapro` decoders enabled.

## 2. Clean-Room & Distributable Audit (`B-020`)

- **Repository Clean Gate:** `sh tools/check-clean.sh --allow-self-check .` and CTest `no_cxx`, `check_clean`, and `perf_budgets_documented` verify pure ISO C11 (zero C++, zero Python), zero external proprietary game data, and zero `.dat`/asset leaks.
- **Required Notices in Release Bundle (`dist/`):** `LICENSE` (GPL-3.0-only), `LICENSE-docs` (CC BY 4.0), `CREDITS.md`, `THIRD_PARTY.md`, and `README.md` alongside corresponding source repository (`git HEAD`). No `.dat`, `.exe`, `.dll`, or `.pdf` owner files are redistributed; users supply their own lawful copy of *Inquisitor*.

## 3. External Hardware & Installer Gates

| Gate | Status | Verified Coverage | Remaining External Dependency |
| --- | --- | --- | --- |
| `OWN-1` / `OWN-2` (EN GOG `v1.10.18 (16215)`, `D-016` Wine comparison) | **Complete** | `1:1` Classic visuals, timing, walk parity (`0 ms` delta), `D-015` event pacing, bidirectional `FMT-8` saves (`153f80a`) | — |
| `OWN-3` (CZ / FR / ES GOG v1.10.18 `(16215)` installers) | **Complete** | Installer and installed SHA-256 manifests in `manifests/gog-1.10.18-{cz,fr,es}-{installer,installed}.sha256`; locale archives and overlays verified as described below | — |
| `OWN-4` / `OWN-5` (physical VIM1S; MSI Claw presentation) | **Complete** | Live WMV cutscenes, Acts I–III and dungeons, 600-tick software/GLES2 parity, 10-min Classic and Eternal GLES2 soaks, static aarch64-musl benchmarks, and MSI Claw Wayland GLES3 presentation | — |

`OWN-3` verified `03_cz.dat`/`03_czpatch.dat`, `03_fr.dat`/`03_frpatch.dat`, and `03_es.dat`/`03_espatch.dat` 100% using `drpkdump verify`, `drpkdump overlay`, `fmt6dump verify`, `test_video`, `test_audio`, `test_frontend`, `test_multiclass`, and `--lang cz|fr|es` Hillbrandt runs. The locale overlays take precedence over `02_patch.dat` and load localized video; the VFS read cap is `160 MiB` for Czech `movie01.wmv` and `movie03.wmv`. The text scanner tolerates the official `</ string>` and `</</string>` authoring typos.

The VIM1S console OS boots an always-on kiosk Wayland session, `/sbin/vim1s-session`, which holds DRM master. Wayland/Panfrost GLES2 is its supported production presentation path.

`v0.2.3` adds the second ring slot (`INQ_EQUIP_RING2`), V3 `.inqs` saves with V1/V2 compatibility, and `FMT-8` Classic slot 2. Verified bit-exact measurements: `RENDER_DIGEST=0x530fb1027def8ac2`, VIM1S `render_digest=0xce0f16eaf5053341`; CPU quad rasterizer VIM1S `57.57 ms -> 24.54 ms` / `16.6 -> 36.8 FPS` and x86_64 `5.87 ms -> 2.89 ms` / `161.2 -> 313.6 FPS`. Live VIM1S GLES2 produced `linear` 95 fr and `sharp+curved+art` 109 fr per 90 ticks. xBR improvements include a direct GPU pass, low-register shader, and CPU cardinal-luma early-out.

Physical VIM1S `v0.2.1` observations (`OWN-4` / `OWN-5`):

- All five real WMV cutscenes in `01_video.dat` were decoded and verified via `test_video` in `4 s`: `movie00.wmv` (960x600, synced 44.1 kHz stereo audio), `movie01.wmv`, `movie02.wmv`, `movie02a.wmv`, and `movie03.wmv`.
- Live Act I (`hillbrandt`), Act II (`glat_altan`), Act III (`alvaron_jv`), and dungeons (`kes1a`, `rcat1`) were verified against `01_levels.dat` (`142` maps).
- The 600-tick live software/GLES2 soak produced bit-exact Classic simulation and render digests: software `22 s`, `571` frames, `151.4 MiB` RSS, `41.9->42.1 C`, `digest=0xb4dbbf5d9c680217`, `render_digest=0xce0f16eaf5053341`; GLES2 Classic `21 s`, `587` frames, `166.8 MiB` RSS, `42.1->42.3 C`, with the same digests. GLES2 Eternal took `22 s`, `588` frames, `167.3 MiB` RSS, `42.3->42.7 C`, `digest=0x7001f2776e57f153`, `render_digest=0x7d737a2951a1ff17`.
- The `INQ_KMSDRM=1` probe fails cleanly (`rc=1`) while the kiosk compositor holds DRM master on `/dev/dri/card0`.
- `FMT-8` Classic binary saves preserve quickbar (`$cl_qb`), spell flags (`$cl_sp`), and stance (`$cl_meta`) losslessly through round trips; expanded Win-1250/Win-1252 CZ/FR/ES localization unit tests also pass.
- The stripped static `aarch64-musl` binary is `2,965,416 B` (`2.83 MiB`), with zero `NEEDED` entries.
- `x86_64`, `qemu-aarch64`, and physical VIM1S Cortex-A35 match bit-exactly: `test_render` `0x530fb1027def8ac2` (1T/4T, NEON lightmap, and four NEON sprite blitters), Classic `0x6a3681f3ff9c4ffc`, and Eternal `0xedb01c8015cb8bea`.
- `test_budgets` p99 fell from `0.626 ms` (1T) to `0.386 ms` (4T NEON, `1.62x` faster). Peak RSS was `79.16 MiB` (`83,005,440 B`), sprite cache peak `63.82 MiB`, and text cache peak `8.00 MiB`.
- Act I CLI cold load was `0.74 s`; static-menu `--pace event` idle CPU was `0.20%`. A 600-tick Act I soak took `21.35 s`, with `32.73 MiB` peak RSS and thermal readings `45.5 C -> 45.9 C`. The 1080p CPU-xBR + curved + gothic touch borders measurement was `1.24 s`.
- Live Khadas VIM1S `aarch64-linux-gnu` Wayland/Panfrost GLES2 + ALSA Vorbis used the `1,183,720 B` stripped binary at `1024x768` fullscreen HDMI with `xbr-curved` + `borders=art`. `window_wait_events_impl()` clears non-fatal Linux no-udev errors left in `SDL_GetError()` by SDL2's `SDL_PumpEvents()` joystick probe on finite timeouts while keeping strict error checking for event-subsystem shutdown and all other SDL errors.
- Five cold runs took `3.06–3.07 s` wall, with `127.2 MiB` / `130,264–130,280 KiB` peak RSS and bit-identical `0x1fd94d97b55fe6a3` / `0xce0f16eaf5053341` digests.
- The 10-min Classic soak ran `18,000` ticks in `10m 2.13s`, with `132,144 KiB` / `129.05 MiB` peak RSS, `45.5 -> 46.8 C peak -> 46.3 C`, `54%` CPU, `0` major faults, and digest `0xa911be86e6df231a`.
- The 10-min Eternal Heretic p4 soak ran `18,000` ticks in `10m 2.10s`, with `131,948 KiB` / `128.86 MiB` peak RSS, `45.9 -> 46.8 C peak -> 45.8 C`, `55%` CPU, `0` major faults, and digests `0xe2919777841d3829` / `0x7d737a2951a1ff17`.
- MSI Claw 1920x1200 Wayland GLES3 (xbr-curved + borders=art) and strict private 0700 save-dir support were verified. Interactive launches default to fullscreen (`fullscreen=true`, `--fullscreen`); `--window <WxH>` selects a windowed size.

`v0.2.4` adds three quick-weapon sets (`lqweapon1/2/3_btn`, `U`), spatial 8x11 bag grid placement, and a five-slot interactive quick-belt (`F1`–`F4`). V4 `.inqs` saves retain V1/V2/V3 backwards compatibility. Classic `FMT-8` round-trips `active_set` and `(gx, gy)`, and fails closed on unrepresentable inactive weapon sets or quick-belt state.

Presentation additions include `INQ_FILTER_HD` (sharp-bilinear and five-tap CAS), `enhanced_gfx` (interactive default `true`, `--classic-gfx` / `F8` toggle, headless default `false`), warm/cool RGB dungeon lightmaps (`lightmap_warm_tint`), dual-harmonic torch flicker, contact shadows, spell and portal glows, 24 ambient motes, aperture-grille CRT lift, and stone/bronze border polish.

## v0.2.5

- The HD-2D overhaul (`D-003g`) adds quarter-resolution multi-pass GLES2 Gaussian bloom with world/HUD isolation across Linear, HD, Sharp, Integer, and xBR (`gl_scene.{h,c}`, `gl_present.c`). The software fallback also isolates the HUD (`render.c`, `test_sw_biome_hud_isolation`). Lighting adds a cool-indigo and warm-amber dungeon lightmap with sconce halos and embers, plus outdoor god-rays, storm rain, and volcanic ash by biome. `F8` switches instantly to Classic with `RENDER_DIGEST=0x530fb1027def8ac2`.
- The stripped static `aarch64-musl` binary is `3,153,864 B` (`3.01 MiB`, `NEEDED=0`), within the `<= 8 MiB` budget. The stripped VIM1S `aarch64-gnu` binary is `1,642,968 B` (`1.57 MiB`). CTest passed `54/54`, including `check_clean`, `no_cxx`, and `perf_budgets_documented`. The `--ticks 30` digest was `0x064e16cd43e773a8`.
- Live `rcat1` benchmarks on a physical Khadas VIM1S used Panfrost Mali-G31 Wayland GLES2 at `1280x720` for `90` ticks with `--no-vsync`. All runs had zero GL errors and the same simulation digest `0x11aeb7fd7037e97a`. Frame counts were 83 for `linear_classic`, 43 for `sharp_crt_art`, 28 for `hd_enh`, 25 for `hd_crt_art`, and 25 for `xbr_enh`.

## v1.0.0

- **Toolchain and release QA:** `x86_64` Release CTests passed `54/54`, including `check_clean`, `no_cxx`, `cli_version` (`inquisitorport 1.0.0`), and `cmake --install`. `x86_64` ASan+UBSan passed `15/15`, with zero leaks or undefined behavior. The stripped static VIM1S `aarch64-musl` executable is `3,112,968 B` (`2.97 MiB`, `NEEDED=0`), within the `<= 8 MiB` budget.
- **GOG installer and visual QA:** All four official GOG v1.10.18 (16215) installers (EN, CZ, FR, ES) were verified inside `Install Dir With Spaces`; the digest was `0x1fd94d97b55fe6a3`. Classic rendering verified bit-exact `RENDER_DIGEST=0x530fb1027def8ac2`; `--ticks 30` produced `digest=0x064e16cd43e773a8`.
- **Live VIM1S Panfrost benchmark:** Physical Khadas VIM1S, `aarch64-gnu` Wayland/Panfrost Mali-G31 GLES2, `rcat1`, `1280x720`, `90` ticks, `--no-vsync`; zero GL errors, `digest=0x11aeb7fd7037e97a`, `MMCBLK1_RO=1`. Results: `linear_classic` 136 frames (+64% vs v0.2.5's 83), `sharp_crt_art` 66 (+53% vs 43), `hd_enh` 59 (+111% / 2.11x vs 28), `hd_crt_art` 50 (+100% / 2.00x vs 25), `xbr_enh` 30 (+20% vs 25). A 600-tick `hd_enh` soak delivered 454 frames with zero GL errors and `digest=0x0d9fc41bd46e6121`.

## v1.0.1

- Classic `FMT-8` played-state interchange preserves original fields and the unplayed three-entry `save.dpk` layout, with an optional sorted `inq_played.dat` entry for elapsed ticks, 30 Hz XML timer advance, level deltas, dead NPC reconciliation, inactive weapon sets, and the five-slot quick belt.
- Static Linux x86_64 and AArch64 builds use the separate runtime system `ffmpeg` child process described above for cutscene decoding, with zero static LGPL linkage and `NEEDED=0`. `inq_video_advance_av` fixes the audio-EOF A/V clock hang.

## v1.0.3

- Aligns Act I intro banner rendering, starting item icons, `<firstScript>`/`_vislevel_` execution, script-locked (`f4=1`) doors and MPS door-polygon collision, NPC dialogue event actions (`killed`/`pkilled`/`friendattack`), one-shot auto-dialogue (`AIFlags & 0x04`), journal hotkeys (`Q`/`J`), frontend bare-backslash unescaping, and the `--display-style` override.
- Packaging targets Linux x86_64/aarch64, Windows x64, and macOS arm64; release verification targets clean-room checks and platform builds.

## v1.0.4

- The JA2-standard pure-C11 `gogsetup` 1-click Setup Wizard and Settings GUI cover Windows x64, macOS arm64, Linux x86_64, and Linux aarch64/VIM1S. Packages provide a Windows setup executable, macOS Setup.app DMG, and Linux self-extracting installer with a headless `--cli` option.
