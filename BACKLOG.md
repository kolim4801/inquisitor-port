# Backlog

| ID / tags | Item and completion condition | Dependencies / target |
| --- | --- | --- |
| B-001 [PARITY] [RE] | Complete the named content census across all acts, locations, quests, NPCs, enemies, bosses, items, spells, and other named content. Reconcile counts and identifiers against the owner’s baseline and record discrepancies. | B-002, B-003, B-004 / Classic |
| B-002 [PARITY] [GATE] | Reconcile the GOG v1.10.18 EN, CZ, FR, and ES installer parts, installed files, and extras against SHA-256 manifests. OWN-1 and OWN-3 are complete; Win-1250/1252 lookup and UI bounds have been tested. | OWN-1, OWN-3 / Classic |
| B-003 [RE] | Document the `DRPK` archive format and compression contract in prose. Verify directory entries, offsets, sizes, and decoding against owner archives, including bounds checks for malformed entries. | B-002 / Classic |
| B-004 [PARITY] [RE] | Run reproducible Wine black-box probes for behavior, combat, formulas, and script triggers and outcomes. Record starting conditions, inputs, and observed results for parity checks. | OWN-2 / Classic |
| B-005 [PARITY] [RE] | Document level, collision, roof-cutaway, lighting, and tree-sway formats and verify decoded behavior against representative original scenes. | B-003, B-004 / Classic |
| B-006 [PARITY] [RE] | Decode multi-layer character and equipment sprites and animation frames. Verify layering, directions, frame timing, and equipment changes against the original. | B-003, B-004 / Classic |
| B-007 [PARITY] | Implement all three classes and seven magic schools, covering roughly 80 spells across four tiers. Verify availability, requirements, costs, and effects against the census and probes. | B-001, B-004 / Classic |
| B-008 [PARITY] | Reproduce the Inquisition loop from investigation and evidence through arrest and trial, including all four torture instruments. Verify prerequisites, branches, and outcomes. | B-001, B-004 / Classic |
| B-009 [PARITY] | Reproduce companion behavior, global party commands, and auto-potion behavior. Verify command scope, trigger conditions, and potion consumption. | B-001, B-004 / Classic |
| B-010 [PARITY] | Reproduce stamina, durability, smithing, alchemy, stealth, thieving, and merchant behavior. Verify formulas, eligibility, and state changes against probes. | B-001, B-004 / Classic |
| B-011 [PARITY] | Match original screens, HUD, maps, and journal, including supported `d3dparams.ini` and `gfx.ini` settings. Verify defaults, navigation, and visible behavior. | B-004, B-013 / Classic |
| B-012 [PARITY] [RE] | Implement the original binary save adapter and atomic native snapshots. Verify original save import, native round trips, and recovery of the last complete snapshot after an interrupted write. | B-003, B-004 / Classic |
| B-013 [ADDITION] [PARITY] | Load EN, original CZ, FR, and ES from the owner’s installers. Verify Windows-1250/1252 to UTF-8 conversion, font coverage, and text caching with original localized strings. | D-003c, B-002, B-003 / Classic |
| B-014 [PARITY] [RE] | Identify and support the seven audio `.dat` containers and the video codecs used through `WMVCore` in `01_video.dat`. Verify playback across the original media and document the size and licence of any new dependency. | D-009, B-003 / Classic |
| B-015 [PARITY] [ADDITION] | Verify mouse and keyboard against the 1:1 reference and demonstrate controller reachability across every screen and gameplay action. | D-003b, B-004, B-011 / Classic |
| B-016 [ADDITION] | Implement full touch support across menus and isometric gameplay (tap-to-move/interact/attack, drag-and-drop inventory, touch hotbar/quick-cast, long-press/two-finger secondary action) with strict `SDL_TOUCH_MOUSEID` deduplication. Verify touch transitions, drag/drop, and no double-fired mouse actions. | D-003a, B-011 / Classic |
| B-017 [PARITY] | Implement the GLES2 renderer and bit-exact C11 software fallback. Verify software output against reference pixel fixtures and check GLES2 rendering in representative scenes. | B-005, B-006 / Classic |
| B-018 [GATE] | Bound VFS usage and LRU sprite and text caches. Demonstrate compliance with the VIM1S budgets through the ARM64 cgroup proxy and confirm on real hardware at L4 (`OWN-4`), then at L5 and L6 (`OWN-5`). | OWN-4, B-013, B-017, B-019 / L4–L6 |
| B-019 [GATE] | Verify fixed-tick simulation and seeded SplitMix64 replays through matching canonical FNV-1a/64 digests on `x86_64`, `qemu-aarch64`, and the brought-up VIM1S (`OWN-4`). | OWN-4, B-012, B-017 / Classic and L6 |
| B-020 [GATE] | Audit clean-room provenance and release packaging. Pass the clean gate and verify that distributable artifacts exclude original materials and include required licence notices. | B-002, B-018, B-019 / Release |
| B-021 [ADDITION] [ENDGAME] | Implement three-tier NG+ and Magic School resistances. Verify tier progression and resistance behavior with L6 fixtures. | D-003d, B-007, B-019 / L6 |
| B-022 [ADDITION] [ENDGAME] | Implement rotating Heresy Zones, Inquisition Warrants, and Abyssal Catacombs. Verify rotation, warrant completion, and seeded Catacomb generation. | D-003d, B-005, B-019 / L6 |
| B-023 [ADDITION] [ENDGAME] | Implement the D2 Loot Chase, Consecration Seals Runewords, Alchemical Cube, and Uber Trials. Verify loot rules, seal combinations, recipes, and trial progression. | D-003d, B-010, B-021 / L6 |
| B-024 [ADDITION] [ENDGAME] | Implement Shared Stash, Holy Grail Codex, `/players 1..8`, Hardcore Iron Inquisitor and Hall of Martyrs, Prestige Ranks, and deterministic shareable seeds. Verify persistence and seed reproducibility and confirm that L6 saves and shared state are strictly isolated from Classic 1:1 saves. | D-003d, B-012, B-019, B-021–B-023 / L6 |

`OWN-1`–`OWN-5`, `OPEN-001`–`OPEN-020`, and all L0–L6 gates are closed. CZ/FR/ES installers and localized overlays are verified and manifested. Live VIM1S verification covers WMV cutscenes, Acts I–III and dungeons, and Classic software/GLES2 parity; Wayland/Panfrost GLES2 is the supported console presentation path. See `docs/formats/release-audit.md` for measurements and prior soaks.

Owner approval excludes online play and networking, split-screen, balance changes inside Classic 1:1 Mode, and unapproved external art packs.
