# L6 — Eternal Inquisition Mode (`D-003d`)

*Documentation license: CC BY 4.0 (`LICENSE-docs`). Clean-room specification of the opt-in L6 endgame system (`F-041`..`F-046`).*

## Overview & Classic Isolation (`D-013`)

Eternal Inquisition Mode is an opt-in endgame progression system (`--eternal`, `--eternal-tier`, `--players`, `--iron-inquisitor`) built exclusively from clean-room integer arithmetic, SplitMix64 streams (`inq_rng_*`), and FNV-1a/64 digests (`inq_hash64_*`), using only the owner's existing `.dat` assets with zero mutation.

Under `D-013`, Eternal Inquisition is strictly isolated from Classic Mode:

- Save streams tag `mode = INQ_SAVE_MODE_ETERNAL (1)` in `INQS` v2 save files. Classic decode rejects Eternal saves, Eternal decode rejects Classic `.inqs` and Classic `.dpk` saves, and `inq_classic_save_export_buf` rejects `INQ_SAVE_MODE_ETERNAL`.
- Default on-disk Eternal saves resolve to `<save_dir>/eternal/` so Classic slot scans never mix modes.
- Classic CLI runs (`--ticks`, `--replay`, `--interactive` without `--eternal`) leave simulation outputs, stdout `RESULT` lines, and save paths completely unchanged.

## Pillars (`F-041`..`F-046`)

1. **NG+ Tiers, 7-School Resistances, & Item Tiers (`F-041`):**
   - Tiers: *Penitent* (HP 150%, DMG 125%, XP 160%, resist penalty `-25`), *Heretic* (HP 240%, DMG 165%, XP 260%, resist penalty `-50`), *Apocalyptic* (HP 380%, DMG 220%, XP 420%, resist penalty `-75`).
   - Seven schools: Divine, True Faith, Miracles, Inquisitorial, Heretical, Pagan, Infernal. Effective resistance is clamped to `[-100, +85]` with overflow-safe mitigation `((raw * (100 - res)) + 50) / 100`.
   - Item tiers: Normal (`100%` power, `+0` req), Exceptional (`135%`, `+15` req), Sacred (`180%`, `+30` req).
2. **Rotating Heresy Zones (`F-042`):**
   - Deterministically selects one of 12 canonical Act I–III maps from `(seed, rotation_epoch, tier)` with bonus monster level, XP%, Magic Find%, and 5-bit mutator flags (*Blood Moon*, *Unholy Aura*, *Cursed Ground*, *Heretic Swarm*, *Arcane Surge*).
3. **Inquisition Warrants & Abyssal Catacombs (`F-043`):**
   - Warrants track kill quotas, deterministic boss names/affixes, gold + Prestige XP payouts, and Uber Key drops (`0..2`).
   - Infinite Abyssal Catacombs floors (`depth >= 1` up to `UINT32_MAX` with saturated `uint32_t` scaling and boss encounter every 5th floor).
4. **Magic Find, Relics, Class Sets, Consecration Seals, & Cube (`F-044`):**
   - Effective Magic Find uses diminishing curve `(mf * 250) / (mf + 250)`.
   - 12 Relics, 3×4-piece Class Sets (with deduplicated 2-piece and 4-piece bonuses), 12 Consecration Seals (`Lux`..`Rex`) forming 6 Runewords, and 6 Alchemical Cube recipes.
5. **Uber Inquisition Trials (`F-045`):**
   - Consumes one of each Uber Key to unlock 3 Uber Trials (*Arch-Judge*, *Seven Scourges*, *Ashen Throne*), awarding the *Inquisitor's Charter* Relic Charm (`INQ_ETERNAL_RELIC_CHARTER = 13u`) on clear, separate from ordinary Relic #12.
   - `INQ_CUBE_OPEN_UBER_TRIAL` accepts an explicit trial index in `in_seals[0]`; NULL auto-selects the first unset bit in `uber_trials_cleared | uber_trials_unlocked` (trials 0..2), failing if none remains. Both paths and `inq_eternal_open_uber_trial` reject already-unlocked or already-cleared trials without consuming `uber_keys`. These fields are bitmasks, not counts. `inq_eternal_complete_uber_trial` rejects repeat completion of cleared trials.
6. **Shared Stash, Grail, `/players 1..8`, Iron Inquisitor, Prestige, & Seeds (`F-046`):**
   - 4×32 Shared Stash (`128` slots) + shared gold, 31-entry Holy Grail Codex (`INQ_ETERNAL_GRAIL_TOTAL = 31u`): bits 0..11 ordinary Relics 1..12, bits 12..23 Set pieces, bits 24..29 Runewords, and bit 30 Inquisitor's Charter. Also `/players 1..8` & `/seed` command execution, Hardcore *Iron Inquisitor* permadeath recording into the 32-slot Hall of Martyrs, Prestige Ranks & allocation stats, and shareable `seed=0x<hex64>` identifiers.

## Live world bridge

`inq_eternal_world_store` persists encoded character state in reserved `$eternal` scope script flags (`len` and packed `wNNN` words), preserving unrelated flags. These travel inside `.inqs` saves tagged `INQ_SAVE_MODE_ETERNAL`; load rejects malformed reserved flags and distinguishes absent state from corruption. `inq_eternal_world_begin_save` stores state and temporarily exposes unscaled base NPC stats, preserving the current HP fraction for capture. Pair it with `inq_eternal_world_end_save` to restore exact live stats after capture, including failure paths. Shared stash, Grail and Hall of Martyrs persist atomically as `<save_dir>/eternal_vault.inqv` using the INQV codec.

Vault persistence is transactional: uncommitted drops remain in memory until an explicit character save via `commit_eternal_character_save` or the in-memory F5 `quicksave_eternal_vault` snapshot. Loading rolls back uncommitted drops; quitting without saving discards them. Iron Inquisitor death atomically commits the martyr to the disk vault and overwrites `active_save_path` with the fallen character state.

Live scaling applies tier, player count and active Heresy Zone modifiers to hostile non-party NPCs. Cached base HP, attacks and XP prevent compounding across repeated commands; friendly and party NPCs remain unchanged. Each hostile death transition advances total kills and the active warrant once, grants Prestige XP and loot, and automatically claims completed warrants, awards gold to the live world and character state, and generates the next warrant.

At `128/128` stash occupancy, drops are skipped without advancing `loot_seq` or changing the Grail. Each skipped drop logs an `Eternal stash full` warning until a slot is freed. Per-hero committed drop watermarks suppress duplicate deposits when replaying kills from an older character save.

Iron Inquisitor death sets `fallen`, records one martyr, clears movement and targeting, and locks subsequent progression and commands. Further ticks enforce zero HP without adding duplicate memorials. Interactive F7 executes `/seed` (derives a new seed and refreshes an unstarted warrant); F8 cycles `/players 1..8`, wrapping 8 to 1 and immediately rescaling monsters. The bridge accepts exact commands only, with no surrounding whitespace, and stores state before applying command changes.

## Binary Formats (`INQE` v1 and `INQV` v1)

Both codecs write explicit little-endian integers and fixed NUL-padded strings, ending with an 8-byte FNV-1a/64 checksum over all preceding bytes:

- **`INQE` v1** (`0x45514E49`): Encodes `struct inq_eternal_state` (seed, persistent `hero_id`, tier, players, Iron Inquisitor / fallen status, class, name, Prestige counters, Heresy epoch, Catacomb record, Warrant state, Uber Keys/trials, loot sequence, gold, MF, base resists).
- **`INQV` v1** (`0x56514E49`): Encodes `struct inq_eternal_vault` (shared gold, 31-entry Grail mask, 128 occupancy-tagged stash slots, up to 32 Hall of Martyrs `inq_martyr_entry` records including `hero_id`, hero allocation sequence, durable `fallen_heroes` IDs with capacity `256`, and per-hero committed drop `watermarks` with capacity `64`, each storing `hero_id` and `loot_seq`). The durable fallen registry enforces permadeath even when loading a living character snapshot.

Decoders validate exact magic/version, field enums/bounds, NUL-terminated string tails, exact trailing checksum, and zero trailing bytes into a temporary buffer before committing output.
