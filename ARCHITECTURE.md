# Architecture

The clean-room port uses pure C11 and SDL2 for single-player play on Linux `x86_64` and `aarch64`. Original assets are read at runtime from the owner's GOG v1.10.18 installation. The project contains zero C++, zero Python, and zero networking.

## 1. Module Map (13 Static Libraries + Executable + Tools)

| Source | Target | Responsibility & Boundary |
| --- | --- | --- |
| `src/core` | `inq_core` | SDL-free checked math, resource budgets, clock, SplitMix64 RNG, canonical FNV-1a/64 hashing, logging, and INI parsing. |
| `src/platform` | `inq_platform` | SDL2 window, event pump, paths, and platform capabilities. |
| `src/input` | `inq_input` | Unified router for the 1:1 keyboard and mouse reference, full controller support across screens and gameplay, and full touch support across menus and isometric gameplay. Deduplicates `SDL_TOUCH_MOUSEID` events and emits tick-stamped logical commands. |
| `src/vfs` | `inq_vfs` | Read-only `DRPK` mounts in `01_*` → `02_patch.dat` overlay order, with selective class and act mounts and path-traversal guards. |
| `src/fmt` | `inq_fmt` | Checked readers for `DRPK`, levels, images, animations, fonts, and saves. |
| `src/text` | `inq_text` | Indexed dialogue and lore page cache capped at 8 MiB. Converts Win-1250 Czech and Win-1252 English, French, and Spanish to UTF-8 per D-003c. |
| `src/sim` | `inq_sim` | Authoritative fixed-tick Classic 1:1 world, combat, stamina, durability, seven magic schools, Inquisition evidence, trial and torture, smithing, alchemy, and stealth. |
| `src/ai` | `inq_ai` | Companion global party commands (`A`/`F`/`G`/`Z`) and auto-potion use, plus enemy perception and combat. Runs within the simulation tick. |
| `src/render` | `inq_render` | Isometric layered composition from immutable snapshots, with GLES2 and bit-exact C11 software backends. |
| `src/ui` | `inq_ui` | Screens, HUD, map, journal, drag-and-drop inventory, controller focus graph, and touch controls. Routes gameplay actions through logical commands. |
| `src/audio` | `inq_audio` | Streams from seven `01_audio_*.dat` containers through a bounded, non-blocking PCM mixer outside simulation. |
| `src/video` | `inq_video` | Streams WMV from `01_video.dat` through a clean-room WMV/ASF streaming decoder outside simulation (D-009). |
| `src/endgame` | `inq_endgame` | Opt-in Milestone L6 Eternal Inquisition ruleset, strictly isolated from Classic 1:1 simulation and persistence. |
| `src/` | `inquisitorport` | Executable entry point that wires modules, selects the ruleset, and runs the main loop. |
| `tools/` | C11 tools | Standalone development and verification utilities. |

## 2. Runtime Data Flow

```mermaid
flowchart LR
    GOG["Owner GOG .dat files"] --> VFS["DRPK VFS"]
    VFS --> FMT["fmt"] & TEXT["text"]
    FMT & TEXT --> SIM["sim · Classic 1:1"]
    FMT & TEXT --> END["endgame · isolated opt-in L6"]
    INPUT["Tick-stamped logical commands"] --> SIM & END
    SIM & END --> SNAP["Immutable snapshots"]
    SNAP --> RENDER["render · GLES2 / Software"] & UI["ui"] & AV["audio / video"]
    TEXT --> UI
    VFS --> AV
    DATA["$XDG_DATA_HOME/inquisitor-port/"] <-->|Classic saves| SIM
    DATA <-->|Isolated Eternal saves| END
    CONFIG["$XDG_CONFIG_HOME/inquisitor-port/"] <--> APP["inquisitorport"]
    CACHE["$XDG_CACHE_HOME/inquisitor-port/"] <--> APP
    UI --> INPUT
```

## 3. VIM1S Streaming VFS & Bounded Caches (D-011)

Among class and act packs, mount only the active class frame pack (`01_frames_{pal,pri,thi}.dat`) and active act image pack (`01_img_a{1,2,3}.dat`). Stream entries on demand. Cap the sprite and tile LRU cache at 64 MiB and the indexed text page cache at 8 MiB.

## 4. Dual Render Path & Lowest-Resolution Default (D-014)

Default to the lowest original supported resolution, using an `800x600` baseline with the exact HUD floor confirmed in OWN-2. Aspect-fit the output to the display to preserve proportions and make figures as large as possible at the default resolution. Higher original resolutions such as `1024x768` remain selectable.

The isometric composer handles Y-sort, roof cutaways, procedural tree sway driven by `gfx.ini`, and lightmaps. L6 adds Heresy Zone tint and rarity borders. GLES2 draws batched quads on Mali-G31 with Panfrost. The fallback is a bit-exact C11 software renderer.

## 5. Deterministic Fixed-Tick Sim & Save Isolation (D-010, D-013)

A fixed-tick accumulator advances the simulation. Each tick consumes logical commands stamped for that tick and uses integer or fixed-point arithmetic and named, seeded SplitMix64 streams. Serialize authoritative state in canonical little-endian order for FNV-1a/64 digests that must match across `x86_64`, `qemu-aarch64`, and VIM1S.

Classic uses the `FMT-8` binary save adapter and publishes Classic save snapshots atomically. Eternal Inquisition uses a separate save namespace for its runs, cross-class Shared Stash, Holy Grail Codex, and Hardcore Hall of Martyrs.

## 6. Audio, Video & Khadas VIM1S Cross-Build Architecture

Audio and video streaming run outside the simulation tick. Audio queues decoded PCM within a fixed memory budget and the mixer callback never blocks on I/O or decoding. Video playback uses a presentation clock. D-009 requires written size and licence justification in `DECISIONS.md` for any new dependency.

Use `/srv/storage/tools/vim1s-cross` for the static `aarch64-linux-musl` build and the cgroup-constrained `qemu-aarch64` proxy. Use `/srv/storage/sysroots/vim1s` for the dynamically linked board build with SDL2 KMSDRM or Wayland and GLES2. Confirm proxy results on VIM1S hardware at L4, L5, and L6.
