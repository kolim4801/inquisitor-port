# Inquisitor Port v0.2.0

## Clean-Room & Legal Notice

Inquisitor Port is an independent, clean-room, pure C11 / SDL2 re-implementation of *Inquisitor* (2009/2012). It includes **zero copyrighted game assets** and requires a user-owned GOG installation of *Inquisitor* v1.10.18. It is not affiliated with Cinemax s.r.o., Wooden Dragon, or GOG.com. See [LEGAL.md](LEGAL.md).

[Source repository](https://github.com/kolim4801/inquisitor-port) · [Project website](https://goodoldgames.dev/en/page/inquisitor)

## Overview & Game Features

Classic Mode targets 1:1 parity with the original single-player, three-act campaign in Hillbrandt, Glatzburg, and Alvaron, with three classes and seven magic schools. Mouse and keyboard are the reference controls; touch and controllers are also supported across menus and gameplay.

The opt-in L6 **Eternal Inquisition Mode** (`--eternal`) adds an endless endgame with saves isolated from Classic Mode. English, Czech, French, and Spanish are supported using the original GOG data; user testing of the Czech, French, and Spanish installers remains pending under `OWN-3`.

## Display Styles & Gothic 4:3 Borders (v0.2.0)

Display options include **Linear**, **Sharp Pixel**, **Integer Sharp**, **Hyllian xBR Lv2 No Blend** (GLES3 / GL 2.1 shader with a deterministic C11 CPU 2x fallback), **CRT Scanlines**, **Curved Screen** (0.031 barrel distortion with pointer un-curving), and **Stretch Fill**.

**Fitted Gothic 4:3 Side Borders** offer `Touch`, `Art`, and `Off` modes on 16:9, 16:10, and wider viewports. Touch mode provides a lower-left compass rose virtual thumbstick and non-HUD action, modal, cutscene, and menu controls. It has strictly zero duplicate bottom-HUD buttons: Portrait, Journal, Inventory, Quickslots 1–10, and Log Scroll remain on the original 800x600 HUD.

| Hotkey | Action |
| --- | --- |
| Shift+F11 | Cycle display style |
| Ctrl+F11 | Toggle fill / fit |
| Alt+F11 | Cycle border mode |
| F11 / Alt+Enter | Toggle fullscreen |
| F12 | Screenshot |
| F5 / F9 | Quicksave / quickload |
| F7 / F8 | Eternal seed / players controls |

Interactive launches default to fullscreen (`fullscreen=true`); `--fullscreen` selects fullscreen and `--window <WxH>` selects a windowed size. Display and mode options include `--fullscreen`, `--window <WxH>`, `--display-style <linear|sharp|integer|xbr|crt|crt-curved|xbr-curved>`, `--borders <touch|art|off>`, `--crt`, `--curved`, `--stretch`, `--dump-presented <path.ppm>`, `--dump-frame <path.ppm>`, and `--eternal`. Run `inquisitorport --help` for further options.

## Performance & Multi-Arch Verification (v0.2.0)

The deterministic four-core band rasterizer ([band_pool.h](src/render/band_pool.h), [band_pool.c](src/render/band_pool.c)) uses `INQ_RENDER_THREADS` and exact `div255_round` arithmetic. ARM64 NEON provides eight-pixel Alpha, Colorkey, Shadow, and Premul sprite blitters and a NEON lightmap. The Panfrost GLES3 presenter ([gl_present.c](src/render/gl_present.c)) is designed for zero-stall presentation. Verification reports bit-exact parity across `x86_64`, `aarch64`, one thread, and four threads.

Reported verification covers `x86_64`, ASan+UBSan, and `aarch64-musl` under `qemu-aarch64` and on a Khadas VIM1S Cortex-A35: a 2.83 MiB stripped static binary, 0.74 s cold load, 0.39 ms four-thread NEON p99 frame raster versus 0.63 ms one-thread, 0.20% static-menu idle CPU, 79.2 MiB budget peak RSS, 32.7 MiB RSS in a 600-tick live soak, and +0.4°C thermal change. Live Khadas VIM1S `aarch64-linux-gnu` Wayland/Panfrost GLES2 verification (`cmake/toolchain-aarch64-gnu.cmake`) measured five cold Act I runs at ~3.07 s and 127.2 MiB peak RSS, and 10-minute Classic Hillbrandt and Eternal Heretic p4 Hillbrandt soaks at ~129 MiB peak RSS and <= 46.8°C. MSI Claw verification covered `1920x1200` Wayland GLES3. The live VIM1S KMSDRM presentation, software-backend, and active combat/town matrix (`L4-06`/`L5-04`/`L6-08`) and `OWN-3` CZ/FR/ES GOG installer testing remain open.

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
