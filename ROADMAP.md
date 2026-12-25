# Roadmap — Bounded Implementation Slices

Baseline 2026-11-26

## v0.2.3 Status

- **Complete — v0.2.1 Release:** always-fullscreen default (`fullscreen=true`, `--fullscreen`, `--window <WxH>`), proportionally scaled GL/CPU presented-frame dumps, stateless Linux no-udev SDL wait handling, and strict `CMAKE_SYSROOT` mode in `cmake/toolchain-aarch64-gnu.cmake`.
- **Complete — v0.2.2:** OWN-3 CZ/FR/ES installers, manifests, localized overlays and media verified; all L0–L6 gates are complete. See `docs/formats/release-audit.md`.
- **Complete — v0.2.3:** `INQ_EQUIP_RING2` adds a second ring slot with paperdoll `#l_#2_mapchar_ring2_ia`, V3 `.inqs` saves with V1/V2 compatibility, and `FMT-8` Classic slot 2. The bit-exact CPU quad rasterizer is 2.35× faster on VIM1S (57.57 ms → 24.54 ms; 16.6 → 36.8 FPS) and improves x86_64 from 5.87 ms → 2.89 ms (161.2 → 313.6 FPS); xBR gains a direct live GPU pass, low-register shader, and CPU cardinal-luma early-out.

- **Complete — Display Styles:** `Linear`, `Sharp`, `Integer`, Hyllian `xbr-lv2-noblend` GPU and CPU, `CRT` scanlines, `Curved` (0.031 screen curvature and pointer uncurving), and `Stretch`. Fitted Gothic 4:3 Side Borders offer `Touch`, `Art`, and `Off`, with a lower-left compass stick and strictly zero duplicate HUD buttons.
- **Complete — Performance Optimization:** deterministic 4-core `band_pool` rasterizer, exact `div255_round` arithmetic, ARM64 NEON lightmap and four NEON sprite blitters (`Alpha`, `Colorkey`, `Shadow`, `Premul`), and zero-stall Panfrost `gl_present.c`.
- **Complete (Live VIM1S) — `OWN-4` / `OWN-5`:** Dynamic LGPL-2.1+ FFmpeg WMV cutscenes, Acts I–III and dungeons, and 600-tick bit-exact Classic software/GLES2 soak parity are verified alongside the earlier 10-minute GLES2 soaks and MSI Claw presentation. `FMT-8` preserves quickbar, stance, and spell flags. The VIM1S console uses Wayland/Panfrost GLES2; see `docs/formats/release-audit.md`.
- `cmake/toolchain-aarch64-musl.cmake` remains the portable static build with the `dummy` video driver.

## Dispatch Rules

- One repo, one writer. Limit each slice to `<= 35` tool calls and `<= 45` minutes.
- Instantiate `[*]` templates per named variant, module, or area before dispatch.
- Use pure C11 only, with no Python. Build in `build/` or `/srv/storage/tmp` with `TMPDIR=/srv/storage/tmp`. Keep `tools/check-clean.sh` and `aio-review-gate` green.

## L0 — Asset-Free Pure-C11 Foundation & VIM1S Bring-Up

| Slice | Prerequisites | Output & Verification Gate |
| --- | --- | --- |
| `L0-01` | — | Pure-C11 `tools/check_clean.c` + `tools/check-clean.sh`, 13-library CMake/Ninja skeleton, and CLI. Verify `no_cxx`, `check_clean`, and `perf_budgets_documented` across x86_64, ASan/UBSan, and `aarch64-musl` VIM1S builds. |
| `L0-02` | `L0-01` | `core` logging, checked math, and INI settings. SDL2 window, events, and paths. Fixed-tick loop with `RESULT` smoke test. |
| `L0-03` | `L0-02` | SDL-free scene API, provisional `800x600` default (`D-014` / `OPEN-015`), aspect-fit GLES2, and bit-exact C11 software rasterizer with AUTO fallback. |
| `L0-04` | `L0-02` | Unified `input` router for keyboard and mouse reference input, full controller, and full touch with `SDL_TOUCH_MOUSEID` deduplication. Emit tick-stamped commands. |
| `L0-05` | `L0-01` | Named SplitMix64 RNG streams, canonical little-endian FNV-1a/64 state digest, and `--replay N` determinism gate. |
| `L0-06` | `L0-03/05` | Bounded LRU sprite/tile cache (`<= 64 MiB`) and indexed text cache (`<= 8 MiB`). Verify with a synthetic harness and RSS/frame instrumentation. |
| `L0-07` | `L0-06` | Native `aarch64-linux-musl` build and cross-CTest under `qemu-aarch64` in a cgroup (`memory.max=512 MiB`, no swap). Require bit-exact digest `MATCH` vs `x86_64`. |
| `L0-08` | `L0-07` | Real Khadas VIM1S smoke with `--ticks`/`--replay` digest `MATCH` and KMSDRM/Wayland GLES2 probe. |

**Gate.** Asset-free builds, dual renderers, all three input modes wired, deterministic cross-arch digest `MATCH`, and `check-clean` green.

## L1 — Evidence, Manifests & Format Contracts (`FMT-1`..`FMT-8`)

| Slice | Prerequisites | Output & Verification Gate |
| --- | --- | --- |
| `L1-01a` | — | **DONE 2026-11-26** — OWN-1 EN GOG v1.10.18 `(16215)` verified and manifested (`manifests/gog-1.10.18-en-*.sha256`). |
| `L1-01b` | `L1-01a` | Download, verify, and manifest OWN-3 CZ/FR/ES GOG v1.10.18 installers and bonus PDFs (`OPEN-002`). |
| `L1-02` | `L1-01a` | Clean-room C11 dumper `tools/drpkdump.c` and `docs/formats/drpk.md` covering `FMT-1` header, index, compression, `02_patch.dat` overlay, and malformed-input checks. |
| `L1-03` | `L1-01a` | Wine black-box reference rig on `aio-rs` (`OWN-2`). Verify lowest HUD-safe resolution (`800x600` vs lower, `OPEN-015`) and tick rate (`OPEN-011`). Capture baseline saves and establish the `D-016` reference rig. |
| `L1-04[*]` | `L1-02/03` | `FMT-2` (`01_anims.dat`, `01_frames*.dat`) sprite, anchor, and layer prose spec with bounds fixture. |
| `L1-05[*]` | `L1-02` | `FMT-3` (`01_img_*.dat`) image, UI, palette, and font prose spec with bounds fixture. |
| `L1-06[*]` | `L1-02` | `FMT-4` audio container, codec, and cue census for seven `01_audio_*.dat` archives (`OPEN-006`/`D-009`). |
| `L1-07[*]` | `L1-02/03` | `FMT-5` (`01_levels.dat`) tile, collision, roof cutaway, lightmap, and trigger prose spec. |
| `L1-08[*]` | `L1-02/03` | `FMT-6` (`01_data.dat`, `01_local.dat`) schema, scripting, and Win-1250/1252 string table notes. |
| `L1-09` | `L1-02/03` | `FMT-7` (`01_video.dat`) WMV/ASF stream inventory and `D-009` decoder review. |
| `L1-10[*]` | `L1-03` | `FMT-8` Classic binary save layout (`OPEN-010`) and `d3dparams.ini`/`gfx.ini` probes. |
| `L1-11[*]` | `L1-03/08` | Named census of acts/areas, classes, ~80 spells, NPCs, enemies, bosses, items, and Inquisition trials/tortures (`OPEN-012`/`013`). |
| `L1-12` | `L1-01a..11` | Reconcile format notes, `OPEN` gaps, and census registry. Block unverified claims. |

## L2 — Vertical Slice (Act I Hillbrandt Playable)

| Slice | Prerequisites | Output & Verification Gate |
| --- | --- | --- |
| `L2-01` | `L1-02` | `DRPK` VFS with `02_patch.dat` overlay and selective class/act mounting. |
| `L2-02` | `L1-05[*]`, `L0-06`, `L2-01` | `FMT-3` image/UI decoder with `<= 64 MiB` LRU cache. |
| `L2-03` | `L1-04[*]`, `L2-01` | `FMT-2` character/paperdoll sprite decoder and `gfx.ini` tree sway. |
| `L2-04` | `L1-07[*]`, `L2-01` | `FMT-5` Act I Hillbrandt map with collision, roof cutaways, and lightmaps. |
| `L2-05` | `L0-03`, `L1-03`, `L2-02/03/04` | Render the lowest HUD-safe scene confirmed in `L1-03` / `OPEN-015` (provisional `800x600` baseline, `D-014`) on GLES2 and software backends with `D-015` adaptive pacing. Start `D-016` comparison rounds. |
| `L2-06` | `L0-04`, `L2-05` | Title, New Game, and HUD with keyboard/mouse, controller, and touch input. Use the `D-015` event-wait loop on static menus. |
| `L2-07` | `L0-05`, `L2-06` | Basic movement, combat, stamina, and enemy probe in Hillbrandt. |
| `L2-08` | `L0-07`, `L2-07` | ARM64 cgroup proxy budget check (`<= 512 MiB`). |

**Gate.** Real Act I Hillbrandt playable on both backends with deterministic state and bounded RSS.

## L3 — Full 1:1 Single-Player Systems & 3-Act Campaign

| Slice | Prerequisites | Output & Verification Gate |
| --- | --- | --- |
| `L3-01[*]` | `L2-07` | Combat formulas, stances, damage, resistances, and stamina drain (`OPEN-011`). |
| `L3-02[*]` | `L2-07`, `L1-08` | All 7 magic schools (~80 spells), 4 mastery tiers, and class caps. |
| `L3-03[*]` | `L2-07`, `L1-11` | Item durability, Smithing repair, Alchemy potion mixing, stealth, ambush, pickpocketing, lockpicking, and traps. |
| `L3-04[*]` | `L2-07`, `L1-11` | Companions, summons, global party commands (`A`/`F`/`G`/`Z`, auto-potion), and enemy AI (`OPEN-014`). |
| `L3-05` | `L1-08`, `L1-11` | Inquisition investigations, evidence, ranks, arrest, trials, and 4 torture devices (`OPEN-013`). |
| `L3-06` | `L3-01..05` | Unique questlines for `Paladin`, `Priest`, and `Thief`, plus dialogue, merchants, and economy. |
| `L3-07[*]` | `L3-05/06` | Script and trigger interpreter, all regions and dungeons in Acts I–III (`Hillbrandt`, `Glatzburg`, `Alvaron`), and all endings. |
| `L3-08` | `L1-10`, `L3-07` | Classic binary save (`FMT-8`) import/export, atomic native snapshots, and cross-architecture round trips. |
| `L3-09` | `L2-06` | Complete UI screen graph, journal, automap, and `d3dparams.ini`/`gfx.ini` parity (`OPEN-016`). |
| `L3-10` | `L0-04`, `L3-07`, `L3-09` | Full 1:1 keyboard and mouse reference, full controller reachability (`D-003b`), and full touch across menus, campaign actions, scripted triggers, and isometric gameplay with `SDL_TOUCH_MOUSEID` deduplication (`D-003a`). |
| `L3-11` | `L3-07..10` | End-to-end campaign walkthroughs for all 3 classes and deterministic replay closure. |

**Gate** — The full single-player 3-Act campaign is finishable in Classic Mode with all three input methods and deterministic saves.

## L4 — Media, 4-Language Localization & Real VIM1S Acceptance

| Slice | Prerequisites | Output & Verification Gate |
| --- | --- | --- |
| `L4-01[*]` | `L1-06`, `D-009` | Audio playback and cue mapping across all 7 `01_audio_*.dat` containers. |
| `L4-02` | `L1-09`, `D-009` | Clean-room WMV/ASF cutscene streaming from `01_video.dat` with timing, skip, and pause. |
| `L4-03[*]` | `L2-05`, `L3-07` | Visual, cutaway, tree-sway, lighting, and VFX parity between GLES2 and the bit-exact C11 software fallback. Continue `D-016` comparisons against the original. |
| `L4-04[*]` | `L1-01b`, `L1-05`, `L1-08`, `L3-09` | All 4 GOG languages (`EN`, `CZ`, `FR`, `ES`), Win-1250/1252 to UTF-8 conversion, fonts, and full UI layout fit (`D-003c`, `OPEN-017`). |
| `L4-05` | `L0-08`, `L1-03`, `L4-01..04` | Real Khadas VIM1S `OWN-4` bring-up at the confirmed lowest HUD-safe default (`L1-03` / `OPEN-015`; provisional `800x600` baseline, `D-014`) and `1024x768`, with 5-run cold launch and load benchmarks. |
| `L4-06` | `L4-05` | 10-minute busy combat/town thermal soak on real VIM1S with both GLES2 and software backends, passing all §6 budgets. Verify the `D-015` adaptive event-wait loop and static-menu idle CPU `<= 1%` of one core. |

**Gate** — All media, 4 GOG locales, visual parity, and real VIM1S `OWN-4` budgets pass.

## L5 — 1:1 Vanilla Parity Closure & Packaging

| Slice | Prerequisites | Output & Verification Gate |
| --- | --- | --- |
| `L5-01` | `L3-11`, `L4-06` | Close the `F-001`..`F-040` census with every row `parity-verified`. Close `D-016` once visual, behavioral, and median timing parity pass the `MASTER-PLAN.md` `D-016` bounds. |
| `L5-02` | `L5-01`, `L4-06` | Full-campaign replay digests and Classic save round-trip matrix across `x86_64`, `qemu-aarch64`, and the `OWN-4` VIM1S board (feeds `L5-04` / `OWN-5`). |
| `L5-03` | `L5-02` | Clean-room and release packaging audit: run `tools/check-clean.sh` on the repo plus a dedicated `dist/` release-artifact scan verifying zero game data, zero optional codecs, zero static LGPL linkage, GPL/CC notices, GPL-3.0 corresponding-source delivery, and stripped binary `<= 8 MiB`. |
| `L5-04` | `L5-03`, `L4-06` | Verify the final Classic 1:1 release candidate on Linux `x86_64` and real VIM1S with five cold runs and a 10-minute busy combat/town thermal soak on both GLES2 and software backends under `MASTER-PLAN.md` §6 budgets; fulfills the `OWN-5` Classic sign-off. |

**Gate** — Complete 1:1 Classic parity release on `x86_64` and VIM1S.

## L6 — Eternal Inquisition Mode (Diablo II-Style Endless Endgame, D-003d)

| Slice | Prerequisites | Output & Verification Gate |
| --- | --- | --- |
| `L6-01` | `L5-01`, `D-013` | Isolated `inq_endgame` rules and save namespace, `/players 1..8`, cross-class Shared Stash, Holy Grail Codex, and shareable seeds (`seed=0x...`). |
| `L6-02` | `L6-01` | Three-tier NG+ cycle (*Penitent → Heretic → Apocalyptic*), 7-school enemy resistances, and Exceptional/Sacred item tiers. |
| `L6-03` | `L6-01` | Rotating *Heresy Zones* (`Player Level +2/+4/+5`, Diablo II-style Champion/Unique affixes, crimson lightmap tint). |
| `L6-04` | `L6-01` | *Inquisition Warrants* with Arch-Heretic contracts and Tribunal reward choices, plus the infinite *Abyssal Catacombs* depth ladder using `01_levels.dat`. |
| `L6-05` | `L6-01/02` | Diablo II-style loot chase (Magic Find, Relics, Class Sets), socketed *Consecration Seals* (Runewords via Smithing), and *Alchemical Cube* transmutation. |
| `L6-06` | `L6-03/04/05` | *Uber Inquisition Trials* with Act I–III Sealed Indictments unlocking multi-boss Pinnacle Trials and pinnacle charms/relics. |
| `L6-07` | `L6-01..06` | Hardcore *Iron Inquisitor*, Hall of Martyrs, endless Inquisition Prestige Ranks, and cross-architecture replay verification. |
| `L6-08` | `L6-07`, `L5-04`, `L4-06` | Real VIM1S Eternal Mode verification with five cold runs and a 10-minute busy Eternal Mode thermal soak under `MASTER-PLAN.md` §6 budgets, Classic 1:1 zero-regression gate, and full L6 `dist/` release-artifact audit repeating all `L5-03` checks (`tools/check-clean.sh`, zero game data/optional codecs, zero static LGPL linkage, GPL-3.0 and CC BY 4.0 notices, GPL-3.0 corresponding-source delivery, binary `<= 8 MiB`); fulfills the `OWN-5` Eternal Mode sign-off. |

**Gate** — Eternal Inquisition Mode supports endless play using existing `.dat` assets, preserves Classic 1:1 parity, and passes VIM1S budgets.

## Next Dispatch

Release v0.2.3; all L0–L6 gates are complete.
