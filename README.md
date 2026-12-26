# Inquisitor Port v0.2.5

## Clean-Room & Legal Notice

Inquisitor Port is an independent, clean-room, pure C11 / SDL2 re-implementation of *Inquisitor* (2009/2012). It includes **zero copyrighted game assets** and requires a user-owned GOG installation of *Inquisitor* v1.10.18. It is not affiliated with Cinemax s.r.o., Wooden Dragon, or GOG.com. See [LEGAL.md](LEGAL.md).

[Source repository](https://github.com/kolim4801/inquisitor-port) · [Project website](https://goodoldgames.dev/en/page/inquisitor)

## Overview & Game Features

Classic Mode targets 1:1 parity with the original single-player, three-act campaign in Hillbrandt, Glatzburg, and Alvaron, with three classes and seven magic schools. Mouse and keyboard are the reference controls; touch and controllers are also supported across menus and gameplay.

The opt-in L6 **Eternal Inquisition Mode** (`--eternal`) adds an endless endgame with saves isolated from Classic Mode. All four GOG v1.10.18 (16215) installers are verified complete under `OWN-1` (English, EN) and `OWN-3` (Czech, CZ, French, FR, and Spanish, ES).

Inventory includes a second ring slot, three weapon sets (`U`), a spatial 8x11 bag grid, and a five-slot quick-belt (`F1`–`F4` for slots 1–4). V4 `.inqs` saves can load V1–V3 saves. The Classic `FMT-8` adapter supports round trips for representable save data.

## HD-2D Visual Overhaul & Display Styles (v0.2.5)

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

## Performance & Multi-Arch Verification (v0.2.5)

The deterministic four-core band rasterizer ([band_pool.h](src/render/band_pool.h), [band_pool.c](src/render/band_pool.c)) uses `INQ_RENDER_THREADS` and exact `div255_round` arithmetic. ARM64 NEON provides eight-pixel Alpha, Colorkey, Shadow, and Premul sprite blitters and a NEON lightmap. The Panfrost GLES3 presenter ([gl_present.c](src/render/gl_present.c)) is designed for zero-stall presentation. Verification reports bit-exact parity across `x86_64`, `aarch64`, one thread, and four threads.

The v0.2.5 stripped static VIM1S `aarch64-musl` binary is `3.01 MiB` (`3,153,864 B`, `NEEDED=0`). On a physical Khadas VIM1S, the live `aarch64-gnu` Wayland/Panfrost GLES2 build at `1280x720` rendered 83 frames in `linear_classic`, 43 in `sharp_crt_art`, 28 in `hd_enh`, 25 in `hd_crt_art`, and 25 in `xbr_enh`. Each `90`-tick `--no-vsync` run had zero GL errors, the same simulation digest `0x11aeb7fd7037e97a`, and `MMCBLK1_RO=1`.

Earlier verification covered `x86_64`, ASan+UBSan, and `aarch64-musl` under `qemu-aarch64` and on a Khadas VIM1S Cortex-A35. The VIM1S measured a 0.74 s cold load, 0.39 ms four-thread NEON p99 frame raster versus 0.63 ms one-thread, 0.20% static-menu idle CPU, 79.2 MiB budget peak RSS, and 32.7 MiB RSS with a +0.4°C thermal change in a 600-tick live soak. Live VIM1S Wayland/Panfrost GLES2 verification measured five cold Act I runs at ~3.07 s and 127.2 MiB peak RSS, and 10-minute Classic Hillbrandt and Eternal Heretic p4 Hillbrandt soaks at ~129 MiB peak RSS and <= 46.8°C. MSI Claw verification covered `1920x1200` Wayland GLES3.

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
