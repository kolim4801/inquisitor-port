# Inquisitor Port

A clean-room, native pure-C11 and SDL2 port of *Inquisitor* (2009/2012, Cinemax s.r.o. / Wooden Dragon), based on the owner's GOG v1.10.18 copy. It targets Linux on `x86_64` and `aarch64`, with the Khadas VIM1S as the minimum hardware target.

## Modes and input

- **Classic Mode (L0–L5)** preserves strict **1:1 parity** with the original. Mouse and keyboard are the 1:1 reference input.
- **Eternal Inquisition Mode (L6)** is an opt-in, Diablo II-style endless endgame with saves isolated from Classic Mode. It reuses the owner's `.dat` assets exclusively.

The owner-approved D-003 additions also include full touch support across menus and gameplay, full controller support across all screens and gameplay actions, and all four original GOG v1.10.18 languages (`EN`, `CZ`, `FR`, `ES`). Both modes are strictly single-player and have no networking.

- **Display default (D-014):** Launches at the lowest HUD-safe original supported resolution (provisional `800×600` baseline, exact lowest HUD-safe floor confirmed in OWN-2 / `OPEN-015`), aspect-fit scaled so figures render largest; higher original resolutions remain selectable in Video Options.

## Status

Milestones **L0–L6** are implemented in pure ISO C11 + SDL2:
- **Classic 1:1 Mode (`L0`–`L5`)**: full 3-Act campaign (`Hillbrandt`, `Glatzburg`, `Alvaron`), `800x600` lowest HUD-safe default (`D-014`), event-driven adaptive pacing (`D-015`), bidirectional Classic `.dpk` saves (`FMT-8`), Wine reference parity (`D-016`), and full controller/touch/4-locale Win-1250/1252 support.
- **Eternal Inquisition Mode (`L6`, `--eternal`)**: opt-in NG+ tiers (*Penitent*, *Heretic*, *Apocalyptic*), rotating *Heresy Zones* across canonical `.dat` maps, *Inquisition Warrants*, *Abyssal Catacombs*, loot chase + *Consecration Seals* + *Alchemical Cube* + *Uber Trials*, transactional Shared Stash (`128` slots) + 31-entry Holy Grail, Hall of Martyrs / durable Iron Inquisitor permadeath, `/players 1..8` (`F8`), and `/seed` (`F7`).
- **Verification & Audit**: `54/54` mounted CTests passing, performance/RSS budgets enforced, clean-room `check-clean` green, `OPEN-019`/`B-020` documented in [docs/formats/release-audit.md](docs/formats/release-audit.md), and `aarch64-linux-musl` static build (`2.6 MiB` stripped) verified bit-exact against `x86_64` under `qemu-aarch64`. Externally gated: `OWN-3` (CZ/FR/ES GOG installers) and `OWN-4`/`OWN-5` on-device runs once the physical Khadas VIM1S board is online.

## Build and test

The build, test, and clean-gate commands (`CMakeLists.txt` and `tools/check-clean.sh`) apply once `L0-01` lands. Run commands from the repository root.

```sh
export TMPDIR=/srv/storage/tmp
cmake -S . -B /srv/storage/tmp/inquisitor-build -G Ninja
cmake --build /srv/storage/tmp/inquisitor-build
ctest --test-dir /srv/storage/tmp/inquisitor-build --output-on-failure
```

Configure a separate build for ASan and UBSan.

```sh
cmake -S . -B /srv/storage/tmp/inquisitor-build-san -G Ninja -DINQ_SANITIZE=ON
cmake --build /srv/storage/tmp/inquisitor-build-san
ctest --test-dir /srv/storage/tmp/inquisitor-build-san --output-on-failure
```

Cross-build for the Khadas VIM1S with the AArch64 musl toolchain once it is available.

```sh
cmake -S . -B /srv/storage/tmp/inquisitor-build-arm64-musl -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-aarch64-musl.cmake
cmake --build /srv/storage/tmp/inquisitor-build-arm64-musl
```

Run the repository clean gate (`--allow-self-check` is only for a trusted local checkout; to scan an untrusted checkout, run an externally built `check_clean_tool` binary or an external trusted copy of `check-clean.sh` directly, never any script inside the untrusted checkout).

```sh
sh tools/check-clean.sh --allow-self-check .
```

## Repository layout

Paths include planned implementation and documentation.

| Path | Purpose |
| --- | --- |
| `AGENTS.md` | Repository working rules and acceptance criteria |
| `LEGAL.md` | Clean-room and asset ownership boundaries |
| `DECISIONS.md` | Binding decisions and owner approvals |
| `ARCHITECTURE.md` | Engine design and subsystem boundaries |
| `ROADMAP.md` | Milestones and delivery sequence |
| `BACKLOG.md` | Work items and completion conditions |
| `docs/plan/MASTER-PLAN.md` | Parity scope, milestone plan, and VIM1S budgets |
| `docs/formats/research-notes.md` | Prose notes on original formats |
| `manifests/` | SHA-256 records for owner-supplied GOG files |
| `tools/` | Project tooling and repository gates |
| `src/` | Native C11 engine and game code |
| `tests/` | Automated tests and replay checks |
