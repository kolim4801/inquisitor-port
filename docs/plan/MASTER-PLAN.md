# Inquisitor Port — Master Plan

## 0. Scope & Evidence Rules

Build a clean-room, pure C11 and SDL2 port for Linux `x86_64` and `aarch64`, with the Khadas VIM1S as the minimum hardware target. Preserve strict 1:1 Classic Mode parity with the owner's GOG v1.10.18 copy. Owner-approved decisions are `D-003a..d`, `D-014`, `D-015` (event-driven, dirty-tracked engine pacing), and `D-016` (1:1 original VM/Wine visual and behavioral comparison rounds). Default to **`800x600`**, the lowest HUD-safe original resolution confirmed in OWN-2 under `OPEN-015` and `D-014`, so figures render at their largest relative to the viewport. Single-player only. Zero C++, Python, or networking.

| Tag | Evidence |
| --- | --- |
| `O` | Observed in OWN-1 |
| `W` | Web-supported |
| `Q` | Requires an OWN-2/3 probe |
| `A` | Owner-approved under D-003 or D-014 |

## 1. Feature Parity Inventory (`F-001`..`F-046`)

| ID | Scope / Parity Obligation | Tag | Gate |
| --- | --- | --- | --- |
| `F-001` | Three Acts (Hillbrandt, Glatzburg, Alvaron), all dungeons and endings | `W/Q` | L3/L5 |
| `F-002` | Paladin, Priest, and Thief, with unique class storylines and caps | `W/Q` | L3 |
| `F-003` | Attributes, XP, and leveling | `W/Q` | L3 |
| `F-004` | Skills and ranks | `W/Q` | L3 |
| `F-005` | NPCs, factions, enemies, and bosses | `W/Q` | L3 |
| `F-006` | Inquisition investigations, clues, and evidence | `W/Q` | L3 |
| `F-007` | Inquisition ranks, authority, and arrests | `W/Q` | L3 |
| `F-008` | Trials and verdict branches | `W/Q` | L3 |
| `F-009` | Rack, strappado, pillory, and iron maiden, including consequences | `W/Q` | L3 |
| `F-010` | Dialogue, lore books, and quest journal | `W/Q` | L3 |
| `F-011` | Real-time combat and stances | `W/Q` | L2/L3 |
| `F-012` | Stamina bar and drain | `W/Q` | L2/L3 |
| `F-013` | Damage, resistances, and formulas | `W/Q` | L3 |
| `F-014` | Durability and Smithing repair | `W/Q` | L3 |
| `F-015` | Alchemy potion mixing | `W/Q` | L3 |
| `F-016` | Seven magic schools (Divine, True Faith, Miracles, Inquisitorial, Heretical, Pagan, Infernal), ~80 spells, four tiers | `W/Q` | L3 |
| `F-017` | Stealth, ambush, pickpocketing, lockpicking, and traps | `W/Q` | L3 |
| `F-018` | Companions and summons | `W/Q` | L3 |
| `F-019` | Global party commands (`A`/`F`/`G`/`Z` and auto-potion) | `W/Q` | L3 |
| `F-020` | Inventory, equipment, and paperdoll layers | `W/Q` | L3 |
| `F-021` | Merchants, economy, and loot | `W/Q` | L3 |
| `F-022` | Doors, chests, switches, and hazards | `W/Q` | L3 |
| `F-023` | Difficulty and options | `W/Q` | L3 |
| `F-024` | Startup, main menu, and quit | `Q` | L2 |
| `F-025` | HUD, status, skills, spellbook, map, journal, and save/load UI | `W/Q` | L3 |
| `F-026` | `d3dparams.ini` and `gfx.ini` settings parity | `O/Q` | L3 |
| `F-027` | Isometric Y-sort, roof cutaways, tree sway, lightmaps, and VFX | `O/Q` | L2/L4 |
| `F-028` | GLES2 and bit-exact C11 software rasterizer | `A/O` | L0/L4 |
| `F-029` | Seven `01_audio_*.dat` archives and audio cues | `O/Q` | L4 |
| `F-030` | `01_video.dat` cutscenes, skip, and pause | `O/Q` | L4 |
| `F-031` | Fonts and credits | `Q` | L4 |
| `F-032` | Classic `FMT-8` binary save adapter and atomic native snapshots | `Q` | L3/L5 |
| `F-033` | Reserved coverage for `d3dparams.ini` batching | `O/A` | L0/L5 |
| `F-034` | Reserved coverage for error recovery | `O/A` | L0/L5 |
| `F-035` | Reserved coverage for deterministic replay state checks | `O/A` | L0/L5 |
| `F-036` | Keyboard and mouse as the 1:1 reference input | `O/Q` | L2/L3 |
| `F-037` | Default display scaling at **`800x600`**, the lowest HUD-safe original resolution confirmed by OWN-2 under `D-014` and `OPEN-015`, for the largest figures, with higher resolutions selectable | `A/O` | L2/L4 |
| `F-038` | All four GOG v1.10.18 languages (`EN`, `CZ`, `FR`, `ES`), Windows-1250/1252 to UTF-8 | `A/D-003c` | L1/L4 |
| `F-039` | Full controller navigation and gameplay actions | `A/D-003b` | L0/L3 |
| `F-040` | Full touch across menus and isometric gameplay with `SDL_TOUCH_MOUSEID` deduplication | `A/D-003a` | L0/L3 |
| `F-041` | Three NG+ tiers (*Penitent/Heretic/Apocalyptic*), seven-school resistances, and Exceptional/Sacred tiers | `A/D-003d` | L6 |
| `F-042` | Rotating *Heresy Zones* | `A/D-003d` | L6 |
| `F-043` | *Inquisition Warrants* and infinite-depth *Abyssal Catacombs* | `A/D-003d` | L6 |
| `F-044` | Magic Find, Relics, Class Sets, Consecration Seals (Runewords), and Alchemical Cube | `A/D-003d` | L6 |
| `F-045` | *Uber Inquisition Trials* | `A/D-003d` | L6 |
| `F-046` | Shared Stash, Holy Grail Codex, `/players 1..8`, Hardcore *Iron Inquisitor*, Hall of Martyrs, Prestige Ranks, and deterministic shareable seeds (`seed=0x...`) | `A/D-003d` | L6 |

**Milestone L6 — Eternal Inquisition Mode** is opt-in, isolated from Classic Mode, and uses only the owner's `.dat` assets.

**Census & Closure Contract.** Track evidence, specification, implementation, and gate results per feature. Advance each entry through `open -> observed -> specified -> implemented -> parity-verified`. Close `Q` items with recorded OWN-2/3 probe results. Verify approved additions against their decision and check Classic Mode for regressions.

## 2. Clean-Room RE Methodology & Threat Model

Use the owner's GOG v1.10.18 installation under Wine on `aio-rs` as a black-box reference rig. Record edition, language, settings, initial state, inputs, and observable results so probes can be repeated. Reverse engineering may inform only prose format notes in `docs/formats/*.md`. Describe layouts, encodings, bounds, observed behavior, and unresolved fields in original wording. Keep original code, disassembly, decompiler output, pseudocode, dialogue, script text, and game assets out of implementation materials and commits.

**`D-016` — 1:1 VM/Wine Visual & Behavioral Differential Parity Loop.** Across `L2`–`L5`, run systematic rounds of side-by-side screenshot diffs and behavior/timing probes against GOG v1.10.18 `Inquisitor.exe` under Wine+Xvfb (`L1-03` / `OWN-2`, with a Windows VM fallback if needed). Capture aligned checkpoints (identical static menu states, save-load anchors, or synchronized scripted input ticks) as unscaled `WxH` viewport frames without window-manager chrome, saved as PNGs normalized to matching RGB888 bit depth before diffing layout geometry, glyphs, colors, and alpha (exact `0` channel delta on the software backend and `<= 1` LSB per channel for GLES2 rounding). Measure timing parity by logical animation step counts, cooldown ticks, and event-to-effect intervals across `N >= 5` repeated runs, requiring exact deterministic logical-tick parity in our port and `abs(port_median_ms - ref_median_ms) <= max(1 sim tick, 5% of ref_median_ms)` against the Wine/VM reference so host scheduling jitter never flakes the gate. Repeat rounds until visuals, behavior, and timing satisfy these bounds. Keep all reference captures strictly outside the repository under `/srv/storage/tmp/inq-ref-captures/` for clean-room isolation.

| Threat | Control |
| --- | --- |
| Source contamination | Implement from prose notes and observable behavior. Review changes for copied material. |
| Asset leakage | Read assets from the owner's local installation at runtime. Use synthetic fixtures for committed tests. |
| Malformed archives or saves | Check lengths, counts, offsets, and arithmetic before allocating or reading. Reject invalid inputs and preserve existing saves on failure. |
| Edition drift | Record version, language, and file hashes for reference runs. Tie parity findings to GOG v1.10.18. |

## 3. Engine Architecture & Format Workstreams (`FMT-0`..`FMT-8`)

Use SDL2 for platform services and input. Run simulation at a fixed tick with seeded SplitMix64 and canonical FNV-1a/64 state digests. Compare replay digests across `x86_64`, `qemu-aarch64`, and VIM1S. Feed GLES2 and the bit-exact C11 software rasterizer from the same scene state. Keep format readers separate from simulation and presentation.

**`D-015` — Event-Driven, Dirty-Tracked Adaptive Engine Loop.** All three modes preserve exact fixed-tick SplitMix64 simulation determinism, use zero busy spin, and meet the VIM1S thermal and idle budgets in §6, including static-menu idle CPU `<= 1%` of one core. Wait timeout precedence is strictly ordered: (1) if the frame is dirty, do not sleep (`0 ms`, render immediately before waiting); (2) on a clean frame with no armed deadline, block indefinitely (`-1`, `SDL_WaitEvent`); (3) on a clean frame with `deadline_ns <= now_ns`, poll non-blocking (`0 ms`); (4) on a clean frame with `deadline_ns > now_ns`, wait via `SDL_WaitEventTimeout` for `ceil((deadline_ns - now_ns) / 1e6)` clamped to `[1, INT32_MAX]` ms so sub-millisecond remainders never truncate to `0 ms` busy-spin. When an armed deadline is overdue (`deadline_ns <= now_ns`), clamp elapsed frame delta to `INQ_SIM_MAX_FRAME_NS` (`250 ms`), discard excess stall backlog beyond `250 ms`, step at most `INQ_SIM_MAX_STEPS_PER_FRAME` (`8`) fixed ticks chronologically while flushing due input timers at or before each tick, and advance any remaining armed deadlines strictly past `now_ns` (or disarm completed one-shot timers) before re-entering the wait. All modes wake immediately on SDL input/window events and mark dirty on state changes or window damage (`EXPOSED`, `RESIZED`, `SIZE_CHANGED`, `RESTORED`, `SHOWN`).

- `INQ_PACE_EVENT_ONLY` arms only active input-timer deadlines on static screens, menus, and dialogs, blocking indefinitely when idle and redrawing only on state changes or window damage.
- `INQ_PACE_ADAPTIVE` sets `deadline_ns = min(next_sim_tick_ns, next_timer_ns)` and skips rendering and presentation on clean frames.
- `INQ_PACE_ACTIVE` sets `deadline_ns = min(next_sim_tick_ns, next_timer_ns)` at fixed-tick cadence for active combat, movement, and cutscenes, redrawing on state changes, active ticks, or window damage.

| ID | Inputs | Workstream |
| --- | --- | --- |
| `FMT-0` | Owner's GOG v1.10.18 installers | Inventory editions, languages, file identities, and data roots. |
| `FMT-1` | `DRPK`, `02_patch.dat` | Parse archive indexes and establish patch precedence. |
| `FMT-2` | `01_anims.dat`, `01_frames*.dat` | Decode frame data, animation timing, anchors, and layers. |
| `FMT-3` | `01_img_*.dat` | Decode image resources, transparency, and palette data where present. |
| `FMT-4` | Seven `01_audio_*.dat` archives | Decode streams and resolve music, effects, and voice cues. |
| `FMT-5` | `01_levels.dat` | Load map geometry, collision, layers, objects, and triggers. |
| `FMT-6` | `01_data.dat`, `01_local.dat` | Decode game records and load original strings in all four languages, converting Windows-1250/1252 to UTF-8. |
| `FMT-7` | `01_video.dat` | Decode cutscenes and preserve playback timing, skip, and pause behavior. |
| `FMT-8` | `d3dparams.ini`, `gfx.ini`, Classic saves | Match settings, implement the Classic binary save adapter, and write native snapshots atomically. |

## 4. Input Workstreams

| Input | Coverage |
| --- | --- |
| Keyboard and mouse (`F-036`) | Preserve 1:1 Classic bindings, focus, pointer targeting, clicks, and drag behavior. Use these inputs as the parity reference. |
| Controller (`F-039`, `D-003b`) | Make every screen and gameplay action reachable, including inventory, targeting, quick-cast, and secondary actions. |
| Touch (`F-040`, `D-003a`) | Cover all menus and isometric gameplay with tap-to-move/interact/attack, inventory drag-and-drop, touch hotbar and quick-cast, and long-press or two-finger secondary actions. Ignore SDL mouse events marked `SDL_TOUCH_MOUSEID` when handling native touch so each gesture dispatches once. |

## 5. Media, Fonts & 4-Language Localization (`EN`/`CZ`/`FR`/`ES`)

- Stream audio from the seven `01_audio_*.dat` containers through a bounded, non-blocking PCM mixer.
- Stream WMV from `01_video.dat` through a clean-room WMV/ASF decoder outside simulation. Require a written size and licence review (`D-009`), zero static LGPL linkage, and zero bundled optional codec libraries.
- Load the original fonts and all four GOG v1.10.18 languages (`EN`, original `CZ`, `FR`, `ES`). Convert Windows-1250/1252 text to UTF-8 and preserve the original translations (`D-003c`).

## 6. Khadas VIM1S budgets — hard acceptance criteria

The VIM1S budgets apply to the Amlogic S905Y4 with 4× Cortex-A35 @ 2 GHz, Mali-G31 MP2, 2 GB LPDDR4, and 16 GB eMMC. Measure at the lowest HUD-safe logical default, **`800x600`** (confirmed by OWN-2 under `OPEN-015` and `D-014`), and at `1024x768`.

| Metric | Budget |
| --- | --- |
| Gameplay process RSS, steady / peak | `<= 256 MiB / <= 448 MiB` |
| Cgroup memory limit / swap | `<= 512 MiB` / no swap |
| Sprite/tile LRU cache | `<= 64 MiB` (selective class/act mounting) |
| Indexed text/dialogue cache | `<= 8 MiB` |
| GLES2 gameplay | `>= 30 fps` (target 60), p95 `<= 33.4 ms`, p99 `<= 50 ms` |
| Software fallback gameplay | `>= 25 fps`, p95 `<= 40 ms`, p99 `<= 66.7 ms` |
| Sim + AI + scripts | p95 `<= 8 ms/tick`, p99 `<= 12 ms/tick`, zero skipped sim ticks |
| CPU gameplay (60s avg) | `<= 1.5` cores GLES2, `<= 2.0` cores software |
| Cold launch / area load on eMMC | `<= 5 s / <= 5 s` |
| Atomic save write | `<= 1 s` |
| Stripped engine binary (SDL2 dynamic) | `<= 8 MiB` |
| Static-menu idle CPU | `<= 1%` of one core |

Run the ARM64 cgroup proxy first. On real VIM1S hardware, perform five cold runs and a 10-minute busy combat/town thermal soak (`OWN-4` at L4, `OWN-5` at L5 and L6).

## 7. Eternal Inquisition Mode (L6) & Classic 1:1 Isolation Contract

Eternal Inquisition is opt-in and implements the six approved `D-003d` pillars.

1. Three NG+ tiers (*Penitent*, *Heretic*, and *Apocalyptic*), seven-school resistances, and Exceptional and Sacred item tiers.
2. Rotating *Heresy Zones*.
3. *Inquisition Warrants* and infinite *Abyssal Catacombs*.
4. Magic Find, Relics, Class Sets, socketed *Consecration Seals* (Runewords), and the Alchemical Cube.
5. *Uber Inquisition Trials*.
6. Shared Stash, Holy Grail Codex, `/players 1..8`, Hardcore *Iron Inquisitor* with the Hall of Martyrs, Prestige Ranks, and deterministic shareable seeds (`seed=0x...`).

Preserve Classic 1:1 parity through strict save and namespace isolation (`D-013`). Use the owner's original `.dat` assets with zero mutation and zero new external art assets.

## 8. Roadmap L0–L6 Overview & Dispatch Contract

| Milestone | Scope |
| --- | --- |
| L0 | Asset-free C11/VIM1S foundation |
| L1 | `OWN-1`/2/3 and `FMT-1` through `FMT-8` contracts |
| L2 | Act I Hillbrandt vertical slice at the confirmed lowest HUD-safe default (provisional `800x600`, `D-014`) |
| L3 | Full 1:1 single-player systems and all three Acts, with keyboard/mouse, controller, and full touch |
| L4 | Audio, video, four locales, and real VIM1S gate (`OWN-4`) |
| L5 | 1:1 parity closure and packaging |
| L6 | Eternal Inquisition Mode (`D-003d`) and real VIM1S sign-off (`OWN-5`) |

Dispatch one repo and one writer per slice. Allow `<= 35` tool calls and target `<= 45` min per slice. Require `tools/check-clean.sh` and `aio-review-gate`.

## 9. Risks, OPEN Register & Owner-Copy Gates

| Gate | Evidence or acceptance criterion |
| --- | --- |
| `OWN-1` | **Closed** — EN GOG v1.10.18 `(16215)` verified and manifested. |
| `OWN-2` | **Closed** — Wine black-box reference probes, including the lowest HUD-safe resolution. |
| `OWN-3` | **Closed / Complete** — CZ/FR/ES GOG v1.10.18 `(16215)` installers, manifests and locale verification; see `docs/formats/release-audit.md`. |
| `OWN-4` | **Closed** — physical VIM1S measurements and cross-architecture parity recorded in `docs/formats/release-audit.md`. The always-on kiosk Wayland session `/sbin/vim1s-session` holds DRM master; Wayland/Panfrost GLES2 is the supported production presentation path on the VIM1S console OS. |
| `OWN-5` | **Closed** — physical VIM1S Classic and L6 sign-off recorded in `docs/formats/release-audit.md`. |

| ID | Open item |
| --- | --- |
| `OPEN-001` | **Closed** — attribution, including Hyllian xBR Lv2 No Blend, recorded in `CREDITS.md` and `THIRD_PARTY.md`. |
| `OPEN-002` | **Closed** — EN and CZ/FR/ES installers verified and manifested under `OWN-1` and `OWN-3`. |
| `OPEN-003` | **Closed** — `DRPK` archive index, offsets, and compression (`FMT-1`) |
| `OPEN-004` | **Closed** — `01_anims.dat` and `01_frames*.dat` frames, anchors, and layers (`FMT-2`) |
| `OPEN-005` | **Closed** — `01_img_*.dat` images, palettes, UI, and fonts (`FMT-3`) |
| `OPEN-006` | **Closed** — Seven `01_audio_*.dat` containers, codecs, and cues (`FMT-4`) |
| `OPEN-007` | **Closed** — `01_levels.dat` geometry, collision, cutaways, lighting, and triggers (`FMT-5`) |
| `OPEN-008` | **Closed** — `01_data.dat` and `01_local.dat` schemas, rules, and scripts (`FMT-6`) |
| `OPEN-009` | **Closed** — `01_video.dat` WMV/ASF streams and `D-009` decoder (`FMT-7`) |
| `OPEN-010` | **Closed** — Classic binary save layout and portability (`FMT-8`) |
| `OPEN-011` | **Closed** — Original tick rate and combat, stamina, durability, and magic formulas (`OWN-2`) |
| `OPEN-012` | **Closed** — Exhaustive named census of acts, quests, NPCs, items, and spells (`OWN-2`) |
| `OPEN-013` | **Closed** — Inquisition trial and evidence state machine, including four torture devices (`OWN-2`) |
| `OPEN-014` | **Closed** — Companion AI and global party commands (`A`/`F`/`G`/`Z`/auto-potion) (`OWN-2`) |
| `OPEN-015` | **Closed** — OWN-2 confirmed `800x600` as the lowest HUD-safe resolution under `D-014`; the always-on `/sbin/vim1s-session` kiosk Wayland session holds DRM master, and Wayland/Panfrost GLES2 is the supported production presentation path on the VIM1S console OS. |
| `OPEN-016` | **Closed** — Complete screen/options/`d3dparams.ini`/`gfx.ini` graph (`OWN-2`) |
| `OPEN-017` | **Closed** — EN/CZ/FR/ES Win-1250/1252 font and glyph parity (`OWN-3`) |
| `OPEN-018` | **Closed** — Controller and full-touch ergonomic mapping (`D-003a`/`D-003b`) |
| `OPEN-019` | **Closed** — Written `D-009` size and licence reviews for compression, audio, and video dependencies |
| `OPEN-020` | **Closed** — L6 Eternal Mode scaling, drop balance, seed determinism, and Classic save isolation (`D-003d`/`D-013`) |
