# Inquisitor research notes

## Identity and GOG edition

*Inquisitor* (2009 CZ / 2012 EN), Cinemax s.r.o. / Wooden Dragon. GOG product ID `1207659095`, build `v1.10.18 (16215)`.

| Installer | Approximate size |
| --- | ---: |
| EN | 1.84 GiB |
| CZ | 2.06 GiB |
| FR | 1.96 GiB |
| ES | 1.96 GiB |

The GOG edition also includes 12 bonus extras. The EN base install contains `app/inquisitor - Manual.pdf` (35 pages, 13,962,303 B) and `app/inquisitor-book-of-magic-en.pdf` (30 pages, 5,665,229 B).

`OWN-1 (EN)` completed on 2026-11-26. Hash manifests are recorded under `manifests/gog-1.10.18-en-*.sha256`. `OWN-3 (CZ/FR/ES)` is pending.

## OWN-1 installed-tree census

The reported EN installation contains 518 files totaling 2,420,995,346 B (2.3 GiB). The reported `app/GameData/` census is 25 files totaling 2,324,992,021 B, including 22 `.dat` archives with a reported subtotal of 2,321,841,673 B. The aggregate and per-file figures are recorded as supplied.

| Archive in `app/GameData/` | Bytes |
| --- | ---: |
| `01_anims.dat` | 2,966,821 |
| `01_audio_characters.dat` | 106,071,046 |
| `01_audio_environment.dat` | 191,712,032 |
| `01_audio_music.dat` | 130,085,197 |
| `01_audio_plain.dat` | 3,706,713 |
| `01_audio_spells.dat` | 48,756,980 |
| `01_audio_ui.dat` | 7,232,977 |
| `01_audio_weapons.dat` | 754,839 |
| `01_data.dat` | 1,021,739 |
| `01_frames.dat` | 444,121,934 |
| `01_frames_pal.dat` | 230,352,922 |
| `01_frames_pri.dat` | 242,817,524 |
| `01_frames_thi.dat` | 160,891,470 |
| `01_img_a1.dat` | 82,523,994 |
| `01_img_a2.dat` | 77,662,182 |
| `01_img_a3.dat` | 130,982,279 |
| `01_img_other.dat` | 129,411,603 |
| `01_img_ui.dat` | 104,757,774 |
| `01_levels.dat` | 30,591,420 |
| `01_local.dat` | 12,459,909 |
| `01_video.dat` | 162,532,798 |
| `02_patch.dat` | 20,427,520 |

All 12 sampled `.dat` files start with ASCII `DRPK` (`44 52 50 4b`), then `00 00`, then non-plaintext directory bytes (`OPEN-003` / `FMT-1`). The `01_*` archives form the base and `02_patch.dat` is the overlay.

`Inquisitor.exe` is a 3,149,824 B PE32 i386 executable dated 2010-04-21. Its import table lists `d3d8.dll`, `DSOUND.dll`, `WMVCore.DLL`, `DINPUT8.dll`, `WINMM.dll`, `USER32.dll`, `GDI32.dll`, `ADVAPI32.dll`, `SHELL32.dll`, `COMCTL32.dll`, `ole32.dll`, `OLEAUT32.dll`, and `KERNEL32.dll`. The import table has no `ws2_32.dll` or third-party middleware DLL entries.

| INI file | Key schema |
| --- | --- |
| `d3dparams.ini` | `StartWindowed`, `InitialScreenWidth` (ships as `1024`), `InitialScreenHeight` (ships as `768`), `MaxRefreshRate`, `AllowNonPow2Textures`, `WantMotionBlur`, `VertexBufferFlushNumVertices`, `MaxPointPrimitiveCount`, `MaxLinePrimitiveCount`, `MaxTrianglePrimitiveCount`, `FullScreenPresentationInterval` |
| `gfx.ini` | `BatchLoadCharacterGfx`, `CreateLogFile`, `TreeAnimationBasicSwing`, `TreeAnimationMaxRndDelta`, `TreeAnimationPeriodMs`, `TreeAnimationMaxRndPeriodDeltaMS` |

OWN-2 (`L1-03`) confirmed `800x600` as the lowest HUD-safe original resolution under `D-014` and `OPEN-015`. In Act I Hillbrandt under Wine32+Xvfb, `Options -> Video` lists `800x600` and `1024x768` at 32 bpp and 60 Hz. Forcing `640x480` via `d3dparams.ini` clips fixed-pixel quick-slots 7–9, overlaps the mana orb vine frame with the log box, and clips the bottom log frame.

The OWN-2 save persistence observation (`L1-03` / `L1-10`) found a 117-byte `Documents/Inquisitor_SaveGames/<slot>/info.dat` with `u8(0)`, a 16-byte Win32 `SYSTEMTIME`, and a 100-byte NUL-padded area name. The slot also contains `save.dpk`, a `DRPK`-prefixed archive. Temporary session data uses `Local/Temp/Inquisitor_CurrentGame`. The full `FMT-8` layout is tracked under `L1-10`.

## Community leads and clean-room boundary

QuickBMS (`inquisitor.bms`) and Game Extractor are recorded as existence leads only. Zero scripts or code were copied. No existing clean-room Linux C11 port is known.

The register records observable behavior, filenames, sizes, signatures, and format hypotheses in prose. Executable internals, third-party extractor implementations, original dialogue and scripts, and game assets remain outside the clean-room record.

## Format register

`FMT-1` covers the common `DRPK` container and `02_patch.dat` overlay, and `FMT-2` through `FMT-8` align one-to-one with `OPEN-004` through `OPEN-010` in `docs/plan/MASTER-PLAN.md` §3 and §9.

| Format | Scope and mapped inputs | OPEN ID |
| --- | --- | --- |
| `FMT-1` | DRPK headers and directory for all 22 `.dat` files above, plus overlay resolution for `02_patch.dat` | `OPEN-003` |
| `FMT-2` | Animation and sprite frames in `01_anims.dat`, `01_frames.dat`, `01_frames_pal.dat`, `01_frames_pri.dat`, `01_frames_thi.dat` | `OPEN-004` |
| `FMT-3` | Images in `01_img_a1.dat`, `01_img_a2.dat`, `01_img_a3.dat`, `01_img_other.dat`, `01_img_ui.dat` | `OPEN-005` |
| `FMT-4` | Audio in `01_audio_characters.dat`, `01_audio_environment.dat`, `01_audio_music.dat`, `01_audio_plain.dat`, `01_audio_spells.dat`, `01_audio_ui.dat`, `01_audio_weapons.dat` | `OPEN-006` |
| `FMT-5` | Level data in `01_levels.dat` | `OPEN-007` |
| `FMT-6` | Game data and localization in `01_data.dat`, `01_local.dat` | `OPEN-008` |
| `FMT-7` | Video in `01_video.dat` | `OPEN-009` |
| `FMT-8` | Configuration in `d3dparams.ini` and `gfx.ini`, and saved-game persistence | `OPEN-010`, `OPEN-016` |

## Observable gameplay baseline

- Three classes (Paladin, Priest, Thief) and three acts (Hillbrandt, Glatzburg, Alvaron), with multiple endings.
- Seven magic schools (four Permitted and three Forbidden), approximately 80 spells, and four mastery tiers.
- Inquisition investigation, evidence, arrest, and trial, with four in-game torture devices (rack, strappado, pillory, iron maiden).
- Companions and global party commands (`A`, `F`, `G`, `Z`, and auto-potion), plus stamina, durability, Smithing, Alchemy, and stealth and thieving.

## Source and licence register

| Source | Role and licence boundary |
| --- | --- |
| Owner's GOG `v1.10.18 (16215)` installers, installed tree, and bonus extras | Proprietary reference material. Record identity and observed metadata. Keep installer and game contents outside the repository. |
| Installed English manual and book of magic | Proprietary documentation. Record bibliographic metadata and describe observable mechanics in original prose. |
| OWN-1 SHA-256 manifests | Project-generated provenance metadata for identifying the observed English edition. |
| `docs/plan/MASTER-PLAN.md` §1 and `DECISIONS.md` (`D-014`) | Project parity and resolution references. |
| QuickBMS (`inquisitor.bms`) and Game Extractor | Third-party existence leads. Licence terms have not been assessed and no material is incorporated. |
