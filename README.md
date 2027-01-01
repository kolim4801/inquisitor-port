# Inquisitor Port v1.0.7 (Stable)

**Start Game** now plays the campaign intro before Act I. The Paladin, Priest, and Thief previews move through their original animation frames when focused. The opening cinematic still plays at launch. Press **Esc** or **Enter** to skip either cinematic.

The original dialogue panel now offers a larger bitmap font with dark backing behind each line. Open **Options → Video** to change **Brightness** or turn off **Readable Dialogue**. Press **F8** to switch between HD-2D and Classic rendering.

## Clean-Room & Legal Notice

Inquisitor Port is an independent, clean-room, pure C11 / SDL2 re-implementation of *Inquisitor* (2009/2012). It includes **zero copyrighted game assets** and requires a user-owned GOG installation of *Inquisitor* v1.10.18. It is not affiliated with Cinemax s.r.o., Wooden Dragon, or GOG.com. See [LEGAL.md](LEGAL.md).

[Source repository](https://github.com/kolim4801/inquisitor-port) · [Project website](https://goodoldgames.dev/en/page/inquisitor)

## 1-Click Installation (Windows, macOS, Linux)

- **Windows:** Run the `-win64-setup.exe` installer. It launches the Setup Wizard automatically, detects GOG `GameData`, and lets you choose settings. Select **Finish & Launch**. The installer also creates a Desktop shortcut and includes the playback libraries.
- **macOS:** Open `Inquisitor Setup.app` inside the `.dmg` and follow the Setup Wizard.
- **Linux:** Run the self-extracting `.run` installer to start the Setup Wizard. Use `--cli` for headless systems or VIM1S.

## Overview & Game Features

v1.0.1 maintains Classic FMT-8 played-state interchange with an optional sorted `inq_played.dat` DRPK entry for elapsed `tick`, 30 Hz XML `<misGameTime>`/`<aiActTime>` timer advance, `level_deltas` kinds `0..4`, dead NPC death-delta reconciliation, inactive alternative weapon sets, and a five-slot `quick_belt`. It preserves all original Classic fields and the unplayed three-entry `save.dpk` layout. Static Linux x86_64 and AArch64 builds (`INQ_STATIC_LINK=ON`, zero static LGPL linkage, `NEEDED=0`) play movies through a separate system `ffmpeg` child process launched with an empty environment, `PR_SET_NO_NEW_PRIVS`, `RLIMIT_FSIZE=0`, `RLIMIT_CORE=0`, `RLIMIT_CPU` and `RLIMIT_AS` caps, and best-effort network namespace isolation (`CLONE_NEWNET`). The runtime fallback requires Landlock filesystem confinement (Linux 6.2+ / Landlock ABI v3+, `LANDLOCK_ACCESS_FS_EXECUTE` limited to the validated `ffmpeg` binary and its validated ELF `PT_INTERP` dynamic linker; root-owned standard FHS library directories (`/lib*`, `/usr/lib*`, `/usr/local/lib*`) and `/etc/ld.so.*` configuration paths are read-only) and default-deny seccomp-BPF syscall allowlist constraining `execveat` to `dirfd=6` and `AT_EMPTY_PATH`, with one-shot `SECCOMP_RET_USER_NOTIF` revocation after launch and permitting read-only, memory, pipe and thread operations, read-only self `prlimit64`, and thread-only `clone`, and allowing `newfstatat` only with `AT_EMPTY_PATH` (which also permits nonempty paths), and denying all other syscalls including sockets, signals and filesystem mutation, `ptrace`, `io_uring`, and child process creation, plus `-protocol_whitelist pipe`, `-threads 1`, `-max_pixels 4194304`, and `-f asf`. This requires a root-owned, non-group/world-writable system `ffmpeg` on `PATH` in a root-owned directory hierarchy, and either `memfd_create` support or a writable non-tmpfs `TMPDIR` outside `/tmp`. The fallback uses memfd/pipe I/O and pure-C11 ASF header validation; `inq_video_advance_av` also fixes the cutscene audio-EOF A/V clock hang.

Classic Mode targets 1:1 parity with the original single-player, three-act campaign in Hillbrandt, Glatzburg, and Alvaron, with three classes and seven magic schools. Mouse and keyboard are the reference controls; touch and controllers are also supported across menus and gameplay.

The opt-in L6 **Eternal Inquisition Mode** (`--eternal`) adds an endless endgame with saves isolated from Classic Mode. All four GOG v1.10.18 (16215) installers are verified complete under `OWN-1` (English, EN) and `OWN-3` (Czech, CZ, French, FR, and Spanish, ES).

Inventory includes a second ring slot, three weapon sets (`U`), a spatial 8x11 bag grid, and a five-slot quick-belt (`F1`–`F4` for slots 1–4). V4 `.inqs` saves can load V1–V3 saves. The Classic `FMT-8` adapter supports round trips for representable save data.

## HD-2D Visual Overhaul & Display Styles (v0.2.5)

The v1.0.0 engineering campaign completed 60 rounds: 20 Classic Parity rounds (P01–P20), 20 Smoothness rounds (S01–S20), and 20 Zero-Quality-Loss Performance rounds (F01–F20).

HD-2D lighting and atmosphere can be selected with `--enhanced-gfx` and are enabled by default in interactive play. Headless runs default to Classic. Use `--classic-gfx` at launch or press `F8` anytime during interactive play to switch instantly to bit-exact Classic (`RENDER_DIGEST=0x530fb1027def8ac2`). Quarter-resolution multi-pass GLES2 Gaussian bloom isolates the world from the HUD across Linear, HD, Sharp, Integer, and xBR. The software fallback also isolates the HUD.

Dungeons feature cool-indigo and warm-amber torchlight with drifting embers. Act I Hillbrandt has golden-hour god-rays and pollen, Act II Glatzburg has slate-teal storm overcast and slanted rain, and Act III Alvaron has a crimson-amber volcanic glow and rising embers.

Display options include **Linear**, **Sharp Pixel**, **Integer Sharp**, **HD** (Sharp-Bilinear with 5-tap CAS), **Hyllian xBR Lv2 No Blend**, **CRT Scanlines**, **Curved Screen** (`0.031` barrel distortion with pointer un-curving), and **Stretch Fill**.

**Fitted Gothic 4:3 Side Borders** offer `Touch`, `Art`, and `Off` modes on 16:9, 16:10, and wider viewports. Touch mode provides a lower-left compass rose virtual thumbstick and action, modal, cutscene, and menu controls, with zero duplicate bottom-HUD buttons.

| Hotkey | Action |
| --- | --- |
| Shift+F11 | Cycle display style |
| Ctrl+F11 | Toggle fill / fit |
| Alt+F11 | Cycle border mode |
| F11 / Alt+Enter | Toggle fullscreen |
| F12 | Screenshot |
| F5 / F9 | Quicksave / quickload |
| F7 | Toggle the Eternal hub in Eternal Mode or the Bestiary / Respec screen in Classic Mode |
| Shift+F8 | Toggle the Bestiary / Respec screen |
| F8 | Toggle HD-2D / Classic graphics |
| U | Cycle the three weapon sets |
| F1–F4 | Use quick-belt slots 1–4 |

Interactive launches default to fullscreen (`fullscreen=true`). Use `--window <WxH>` to select a windowed size. Display and mode options include `--fullscreen`, `--window <WxH>`, `--display-style <linear|sharp|integer|xbr|hd|crt|crt-curved|xbr-curved>`, `--enhanced-gfx|--classic-gfx`, `--borders <touch|art|off>`, `--crt`, `--curved`, `--stretch`, `--dump-presented <path.ppm>`, `--dump-frame <path.ppm>`, and `--eternal`. Run `inquisitorport --help` for further options.

## Performance & Multi-Arch Verification (v1.0.0)

The deterministic four-core band rasterizer ([band_pool.h](src/render/band_pool.h), [band_pool.c](src/render/band_pool.c)) uses `INQ_RENDER_THREADS` and exact `div255_round` arithmetic. ARM64 NEON provides eight-pixel Alpha, Colorkey, Shadow, and Premul sprite blitters and a NEON lightmap. The Panfrost GLES3 presenter ([gl_present.c](src/render/gl_present.c)) is designed for zero-stall presentation. Verification reports bit-exact parity across `x86_64`, `aarch64`, one thread, and four threads.

Release verification passed 54/54 `x86_64` Release CTests, including `check_clean`, `no_cxx`, `cli_version` (`inquisitorport 1.0.0`), and `cmake --install`; 15/15 `x86_64` ASan+UBSan checks reported zero leaks and undefined behavior. All four official GOG v1.10.18 (16215) installers (EN, CZ, FR, ES) were verified inside `Install Dir With Spaces` with `digest=0x1fd94d97b55fe6a3`. Classic rendering remains bit-exact at `RENDER_DIGEST=0x530fb1027def8ac2`; `--ticks 30` reports `digest=0x064e16cd43e773a8`.

The stripped static VIM1S `aarch64-musl` binary is `2.97 MiB` (`3,112,968 B`, `NEEDED=0`), well under the `<= 8 MiB` budget. On a physical Khadas VIM1S (`aarch64-gnu`, Wayland/Panfrost Mali-G31 GLES2), live `rcat1` at `1280x720` for `90` ticks with `--no-vsync` produced zero GL errors, `digest=0x11aeb7fd7037e97a`, and `MMCBLK1_RO=1`: `linear_classic` 136 frames (+64% vs v0.2.5's 83), `sharp_crt_art` 66 (+53% vs 43), `hd_enh` 59 (+111% / 2.11x vs 28), `hd_crt_art` 50 (+100% / 2.00x vs 25), and `xbr_enh` 30 (+20% vs 25). A 600-tick `hd_enh` soak produced 454 frames, zero GL errors, and `digest=0x0d9fc41bd46e6121`.

## Build & Run

Install a C11 compiler, CMake, Ninja, and SDL2 development files. From the repository root, build for Linux `x86_64` and launch using your installed game data:

```sh
export TMPDIR=/srv/storage/tmp
cmake -S . -B /srv/storage/tmp/inquisitor-build -G Ninja
cmake --build /srv/storage/tmp/inquisitor-build
/srv/storage/tmp/inquisitor-build/inquisitorport --interactive --gamedata /path/to/inquisitor --menu
```

For ASan+UBSan:

```sh
cmake -S . -B /srv/storage/tmp/inquisitor-build-san -G Ninja -DINQ_SANITIZE=ON
cmake --build /srv/storage/tmp/inquisitor-build-san
ctest --test-dir /srv/storage/tmp/inquisitor-build-san --output-on-failure
```

For an `aarch64-musl` static build with the cross-toolchain installed:

```sh
cmake -S . -B /srv/storage/tmp/inquisitor-build-arm64-musl -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-aarch64-musl.cmake
cmake --build /srv/storage/tmp/inquisitor-build-arm64-musl
```

For the live `aarch64-linux-gnu` build, configure a separate build directory from the musl build:

```sh
cmake -S . -B /srv/storage/tmp/inquisitor-build-arm64-gnu -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-aarch64-gnu.cmake \
  -DCMAKE_SYSROOT=/path/to/aarch64-linux-gnu-sysroot
cmake --build /srv/storage/tmp/inquisitor-build-arm64-gnu
```

## Clean-Room & Governance

[DECISIONS.md](DECISIONS.md) records binding decisions and owner approvals; [the master plan](docs/plan/MASTER-PLAN.md) sets parity and hardware budgets. The repository includes the `no_cxx` and `perf_budgets_documented` checks and a clean-room gate:

```sh
sh tools/check-clean.sh --allow-self-check .
```

Use `--allow-self-check` only for a trusted local checkout. For an untrusted checkout, use an externally built `check_clean_tool` or a trusted external copy of the script.

## Licenses & Credits

Project code is GPL-3.0-or-later ([LICENSE](LICENSE)); documentation is CC BY 4.0 ([LICENSE-docs](LICENSE-docs)). See [THIRD_PARTY.md](THIRD_PARTY.md) for third-party notices, including Hyllian's xBR shader, and [CREDITS.md](CREDITS.md) for credits.
