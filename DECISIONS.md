# Decision log

| ID | Status | Decision |
| --- | --- | --- |
| D-001 | Binding | Implement in a clean room from prose specifications in `docs/formats/*.md`. |
| D-002 | Binding | Preserve strict 1:1 Classic Mode parity against the owner's GOG v1.10.18 EN baseline. OWN-1 EN was fulfilled on 2026-11-26. CZ, FR, and ES are tracked under OWN-3. |
| D-003 | Binding, owner-approved 2026-11-26 | Approved additions are limited to D-003a through D-003g below. Record prior owner approval here for any further addition. |
| D-004 | Binding | Single-player only, with no networking stack. |
| D-005 | Binding | Pure C11, SDL2, CMake with Ninja, and Linux `x86_64` and `aarch64`. No C++ or Python. |
| D-006 | Binding | Use storage-backed builds in `build/` or `/srv/storage/tmp`. Set `TMPDIR=/srv/storage/tmp` and never build in `/tmp`. |
| D-007 | Binding | Khadas VIM1S budgets in `docs/plan/MASTER-PLAN.md` §6 are hard acceptance gates. |
| D-008 | Binding | Code is GPL-3.0-or-later under `LICENSE`. Docs are CC BY 4.0 under `LICENSE-docs`. |
| D-009 | Binding | Record a written size and licence review before adding any dependency beyond libc, libm, and SDL2. This tracks `DRPK` compression if present, OGG/WAV/MP3 audio, and WMV/`WMVCore` video. |
| D-010 | Binding | Use a deterministic fixed-tick simulation, named SplitMix64 RNG streams, and cross-architecture canonical FNV-1a/64 digests. |
| D-011 | Planning baseline | Fit VIM1S 2 GB RAM with a streaming VFS (`01_*.dat` → `02_patch.dat`), an LRU sprite/atlas cache capped at 64 MiB, and an indexed text/dialogue page cache capped at 8 MiB. |
| D-012 | Binding workflow | One repo, one writer. Use at most 35 tool calls per slice and run `check-clean` and the `aio-review-gate` pre-commit hook. |
| D-013 | Planning baseline | Preserve Classic 1:1 save integrity with the `FMT-8` binary save adapter and Classic native snapshots. Eternal Mode has an isolated namespace for saves, stash, grail, and martyrs. |
| D-014 | Binding, owner-approved 2026-11-26 | Default logical presentation resolution is `800x600`, the lowest HUD-safe original resolution confirmed by OWN-2 (`OPEN-015`) in Act I Hillbrandt under Wine32+Xvfb. `Options -> Video` lists only `800x600` and `1024x768` in that setup. Forcing `640x480` via `d3dparams.ini` clips fixed-pixel quick-slots 7–9, overlaps the mana orb vine frame with the message log, and clips the bottom log frame. Aspect-fit scaling keeps figures as large as possible and reduces VIM1S pixel fill demand by about 40% compared with `1024x768`. Higher original resolutions (`1024x768`, etc.) remain selectable in Video Options. |

## D-003 approved additions

- **D-003a** — Full touch support across menus and isometric gameplay (tap-to-move/interact/attack, drag-and-drop inventory, touch hotbar/quick-cast, long-press/two-finger secondary action, touch scrolling/pause, and strict `SDL_TOUCH_MOUSEID` deduplication so touch never double-fires mouse events).
- **D-003b** — Controllers support full navigation and all gameplay actions. Mouse and keyboard remain the 1:1 reference input.
- **D-003c** — Load EN, original CZ, FR, and ES from the owner's original GOG v1.10.18 installers. Convert Win-1250/1252 to UTF-8 with zero invented translations.
- **D-003d** — Milestone L6 adds Eternal Inquisition Mode, an opt-in Diablo II-style endless endgame strictly isolated from Classic 1:1 Mode. It reuses the owner's `.dat` assets exclusively, with zero new external art.
  1. Three-tier NG+ (*Penitent / Heretic / Apocalyptic*) with seven-school magic affinities and resistances and Exceptional/Sacred tiers.
  2. Deterministic rotating *Heresy Zones* (Terror Zones).
  3. *Inquisition Warrants* and an infinite *Abyssal Catacombs* depth ladder.
  4. Magic Find, Relics, Class Sets, socketed *Consecration Seals* (Runewords via Smithing), and *Alchemical Cube* transmutation.
  5. *Uber Inquisition Trials*, with Sealed Indictments and multi-boss Pinnacle Trials.
  6. Cross-class Shared Stash, Holy Grail Codex, a `/players 1..8` scaling knob, Hardcore *Iron Inquisitor* with Hall of Martyrs, Prestige Ranks, and deterministic shareable seeds (`seed=0x...`).
- **D-003e** — Binding, owner-approved 2026-12-16: JA2-matching display styles Linear, Sharp Pixel, Integer Sharp, Hyllian xBR Lv2 No Blend, CRT Scanlines, and Curved CRT monitor curvature; Aspect Fit and Stretch Fill; fitted gothic 4:3 side borders with ergonomic zero-duplicate touch controls; and a public open-source GitHub release at `kolim4801/inquisitor-port`.
- **D-003f** — Binding, owner-approved 2026-12-25: HD Sharp-Bilinear+CAS display filter and Enhanced Graphics atmosphere/lighting mode, enabled by default in interactive sessions with a Classic 1:1 override and explicit headless opt-in.
- **D-003g** — Owner-approved v0.2.5 HD-2D gothic visual overhaul: quarter-resolution Gaussian bloom; cool-indigo and warm-amber dungeon lightmap with sconce firelight halos; Forest god-rays, Rain storm overcast and slanted rain, and Ash crimson horizon and embers; HUD isolation; and an instant `F8` Classic toggle preserving bit-exact `RENDER_DIGEST=0x530fb1027def8ac2`.
- **D-003h** — v1.0.0 Stable milestone: complete 60 engineering rounds (20 Classic Parity P01–P20, 20 Smoothness S01–S20, and 20 Zero-Quality-Loss Performance F01–F20). Retain the pure C11 commitment over Ada or Pascal. Performance work uses specialized GLES2 shaders, two-pass Dual-Kawase bloom, scalar-green CAS, and O(1) VFS, item, script, and UI hash indices while preserving bit-exact Classic `RENDER_DIGEST=0x530fb1027def8ac2`.

- **D-003i** — Owner-approved 2026-12-31 based on Windows player feedback. Display readability is configurable through the existing video options, with optional readable text and dark backing behind each line in the original dialogue panel. The opening cinematic uses the owner's installed game data and the existing movie player.

## D-009 addendum

Readable dialogue uses an embedded subset of Spleen 8x16 v2.3.0 under BSD-2-Clause. Bitmap rows add approximately 5.3 KiB plus glyph identifiers to the binary. The renderer expands the atlas once and uses its existing text renderer, with no external font loader.

Hyllian's `xbr-lv2-noblend.glsl` is MIT licensed, Copyright 2011-2016 Hyllian, approximately 8.5 KiB of text source, and GPL-3.0-compatible. It introduces no external runtime library or static LGPL linkage. SDL2 uses the zlib license. Ogg/Vorbis/Vorbisfile use BSD-3-Clause. FFmpeg libraries use LGPL-2.1-or-later and are linked dynamically when `INQ_STATIC_LINK=OFF`. The Windows and macOS packages bundle these media dependencies so users can play their own data without installing codecs. The FFmpeg build limits format and codec support to the ASF demuxer and WMV2, WMV3, WMAv2 and WMAPro decoders. The five Windows DLLs total about 5.2 MiB uncompressed. The shared libraries are replaceable and ship with licence notices and matching source.
