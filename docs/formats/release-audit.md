# Dependency Review (`OPEN-019`) & Release Packaging Audit (`B-020`)

*Documentation license: CC BY 4.0 (`LICENSE-docs`). Clean-room provenance and dependency audit for `inquisitorport` (`L0`–`L6`).*

## 1. Dependency Size & Licence Review (`OPEN-019` / `D-009`)

| Dependency | Role | Licence | Static VIM1S (`INQ_STATIC_LINK=ON`) | Dynamic Native (`INQ_STATIC_LINK=OFF`) |
| --- | --- | --- | --- | --- |
| Core C11 + libc / `libm` / `pthreads` | Engine simulation, VFS, `DRPK`, `FMT-1`..`FMT-8`, UI, C11 rasterizer, L6 Eternal | GPL-3.0-only (project) | Statically linked (`musl` libc on `aarch64`) | Dynamic `glibc` / `libm` / `libpthread` |
| `SDL2` (`libSDL2.a` / `sdl2`) | Windowing, events, audio device, GLES2 / software presentation | zlib License | Statically linked `libSDL2.a` (`INQ_STATIC_LINK=ON`) | Dynamic `pkg-config sdl2` |
| `vorbisfile` / `vorbis` / `ogg` (optional) | Vorbis audio stream decode in `01_audio_*.dat` | BSD-3-Clause | Optional static archive when present | Optional dynamic library |
| `FFmpeg` (`libavformat`, `libavcodec`, `libswscale`, `libswresample`, `libavutil`) (optional) | WMV/ASF cutscene decoding from `01_video.dat` | LGPL-2.1+ | **Disabled** (`if(NOT INQ_STATIC_LINK)` in `CMakeLists.txt`; zero static LGPL linkage) | Optional dynamic system libraries only |

### VIM1S Static Binary Audit

- Toolchain: `cmake/toolchain-aarch64-musl.cmake` with `-DINQ_STATIC_LINK=ON` (`RelWithDebInfo`).
- Dynamic section check (`aarch64-linux-gnu-readelf -d` on stripped `inquisitorport`): zero `NEEDED` entries (fully self-contained static executable; zero static LGPL linkage).
- Stripped executable size: `2,637,488` bytes (`2.6 MiB`), cleanly within the `<= 8 MiB` `MASTER-PLAN.md` §6 VIM1S flash budget.

## 2. Clean-Room & Distributable Audit (`B-020`)

- **Repository Clean Gate:** `sh tools/check-clean.sh --allow-self-check .` and CTest `no_cxx`, `check_clean`, and `perf_budgets_documented` verify pure ISO C11 (zero C++, zero Python), zero external proprietary game data, and zero `.dat`/asset leaks.
- **Required Notices in Release Bundle (`dist/`):** `LICENSE` (GPL-3.0-only), `LICENSE-docs` (CC BY 4.0), and `README.md` alongside corresponding source repository (`git HEAD`). No `.dat`, `.exe`, `.dll`, or `.pdf` owner files are redistributed; users supply their own lawful copy of *Inquisitor*.

## 3. External Hardware & Installer Gates

| Gate | Status | Verified Coverage | Remaining External Dependency |
| --- | --- | --- | --- |
| `OWN-1` / `OWN-2` (EN GOG `v1.10.18 (16215)`, `D-016` Wine comparison) | **Complete** | `1:1` Classic visuals, timing, walk parity (`0 ms` delta), `D-015` event pacing, bidirectional `FMT-8` saves (`153f80a`) | — |
| `OWN-3` (CZ / FR / ES GOG installers) | **Externally Blocked** | All Win-1250/Win-1252 lookup tables, UTF-8 transcoding, `--lang cz\|fr\|es` CLI, and UI bounds verified in unit/mounted tests | Owner CZ/FR/ES GOG installers not present on host |
| `OWN-4` / `OWN-5` (Khadas VIM1S physical SBC) | **Cross-Arch Verified; Hardware Pending** | `aarch64-linux-musl` static build (`-Werror`, `2.6 MiB`), `qemu-aarch64` bit-exact parity across Classic & L6 Eternal modes (`834f83d`) | Physical `vim1s` peer currently `[OFFLINE]` via `aio-remote status` |
