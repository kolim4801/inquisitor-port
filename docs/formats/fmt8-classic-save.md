# FMT-8 — Classic Binary Save Format

*Documentation license: CC BY 4.0 (`LICENSE-docs`). Written strictly from clean-room container observation (`D-001`).*

## Slot layout

Each `Inquisitor_SaveGames/<slot>/` contains `info.dat` and `save.dpk`. Binary integers are little-endian. Offsets are measured in bytes.

`info.dat` is exactly 117 bytes.

| Offset | Size | Field |
| --- | ---: | --- |
| `0x00` | 1 | `uint8_t game_type`. Classic is `0`. |
| `0x01` | 16 | Win32 `SYSTEMTIME`, serialized as eight consecutive little-endian `uint16_t` fields. |
| `0x11` | 100 | NUL-padded lowercase ASCII area or level name. |

The calendar fields are `wYear`, `wMonth`, `wDayOfWeek`, `wDay`, `wHour`, `wMinute`, `wSecond`, and `wMilliseconds`, in that order. `wDayOfWeek` runs from `0` (Sunday) to `6` (Saturday). The timestamp can represent UTC or local wall-clock time. The record carries no timezone indicator.

`save.dpk` is a root-only [FMT-1 DRPK container](drpk.md). Its unmasked header is `DRPK\0\0`. The body, tables, and footer are XOR-masked with `0x4A`. After unmasking, `dir_table_size == 0` and every entry has `dir_offset == 0xFFFFFFFF`. Binary lookup requires entries to be sorted by name in ascending ASCII lexicographical order. Root entries include:

- `main_save_data.dat`
- `being_0.stt`
- `level_.sta`
- `level_<level>[_<suffix>].sta`, where brackets indicate an optional suffix

## `main_save_data.dat`

The document is UTF-16LE XML with the byte-order mark `FF FE`. A permissive importer may also accept BOM-less UTF-8. Use standard XML entity escaping (`&amp;`, `&lt;`, `&gt;`, `&quot;`, and `&apos;`) as appropriate for element text and attributes.

| Child of `<main>` | Contents |
| --- | --- |
| `<Debug_TimerSave>` | Save timer field. |
| `<playerType>` | `1` = Paladin, `0` = Priest, `2` or `3` = Thief. |
| `<gameType>` | `0` = Classic. |
| `<gameDifficulty>` | `0` = Easy, `1` = Normal, `2` = Hard. |
| `<gameShare_Fame>` | Reputation. |
| `<misGameTime>`, `<aiActTime>` | Each counter is encoded as 16 hex digits, one pair per byte of a little-endian `uint64_t`. Accept lowercase and uppercase digits. |
| `<notes>` | `<note id="...">` records containing `<noteTimeWritten>`. |
| `<quests>` | `<quest id="...">` records with `<questTimeWritten>`, `<questTimeCompleted>`, and `<questTimeFailed>`. |
| `<globalVars>` | Integer values in `<gVar name="...">int</gVar>` records. |
| `<playerCharsInfo>` | `<playerChar fileid="0" level="..." levelfile="...">` with `<pcPosX>`, `<pcPosY>`, and `<pcPosDir>`. File ID `0` refers to `being_0.stt`. |

## `being_0.stt`

The stream starts with version byte `0x02`, then tag `0x01` and a NUL-terminated ASCII archetype ID (`player_paladin`, `player_knez`, or `player_zlodej`). Tag `0x05` follows, with a fixed `0x550`-byte (1360-byte) character profile.

| Profile offset | Contents |
| --- | --- |
| `+0x00`–`+0x4f` | 80-byte NUL-padded profile name. |
| `+0x50`–`+0x60` | Five `int32_t` fields, starting at four-byte intervals, for `str`, `dex`, `con`, `intel`, and `cha`. |
| `+0x64` | `uint32_t` ability bitmask. |
| `+0x68`–`+0x70` | Three `int32_t` fields, starting at four-byte intervals, for sight angle, sight range, and hearing range. |
| `+0x74` | `int32_t` character level (`1..99`). |
| `+0x78` | `int32_t` experience points. |
| `+0x8c` | `int32_t` cognizance. |
| `+0x90`–`+0xdf` | Spell flag bytes and words. |
| `+0x0e0`–`+0x4ff` | 33 consecutive `0x20`-byte skill records. The first `u32` of each record is its rank. Export writes `0` at record offset `+0x18` for indices `21..24` and `2` for the other indices. |
| `+0x500`–`+0x54f` | Display name stored as 40 UTF-16LE code units (`uint16_t` each). |

A sequential tag stream follows the profile. The one-byte sentinel `0xFF` terminates the stream at a tag boundary. The widths `i32`, `u32`, and `u8` denote signed 32-bit, unsigned 32-bit, and unsigned 8-bit integers, respectively. A `cstr` ends at the first NUL byte.

| Tag | Payload |
| --- | --- |
| `0x07` | `i32` current HP. |
| `0x23` | `i32` current Mana. |
| `0x24` | `i32` current Stamina. |
| `0x17` | 4-byte `u32` position mode followed by the position payload containing `x` and `y`. Mode `1` has an 8-byte payload and mode `2` has a 16-byte payload. |
| `0x03` | `u32` stance/facing. Import skips it and export writes `2`. |
| `0x22` | `u32 blen` followed by `blen` bytes of inventory data. |
| `0x26` | `i32` alignment, clamped to `0..100` on import. Defaults to `50`. |
| `0x27` | `i32` gold, clamped to a minimum of `0`. Defaults to `0`. |
| `0x2e` | `u8` portrait index. The adapter uses the low two bits (`& 3`). Defaults to `0`. |

The inventory block starts with `u8 ver` and `u32 active_set`, followed by 16 equipment slots indexed `0..15`. Slot `1` maps to `INQ_EQUIP_RING`, `2` to `INQ_EQUIP_RING2`, `3` is boots, `4` is amulet, `5` is belt, `6` is helm, `7` is armor, `8` is gloves, `9` is weapon, and `10` is shield.

A 62-byte quickbar follows the equipment slots. Then `u32 backpack_count` gives the number of backpack records. Each record contains `u32 gx`, `u32 gy`, `cstr id`, `u32 cur_dur`, `u32 max_dur`, `u8 flags`, and five consecutive modifier pairs (`u8 mod`, `u32 val`). Potion subtype is distinguished by `mod[0]` values `0xF6`, `0xF7`, and `0xF5`. The identified flag is bit mask `0x10` in `flags`.

Import and export preserve `active_set` values `0..2` and valid backpack coordinates `(gx, gy)` in `0..7` and `0..10`, respectively.

The following skip sizes exclude the tag byte.

| Payload size | Tags |
| --- | --- |
| 1 byte | `0x04`, `0x09`, `0x0c`, `0x13`, `0x14`, `0x16`, `0x2a` |
| 4 bytes | `0x02`, `0x03`, `0x0a`, `0x0d`, `0x10`, `0x11`, `0x12`, `0x15`, `0x18`, `0x1a`, `0x1c`, `0x1d`, `0x1f`, `0x20`, `0x28`, `0x29`, `0x2f` |
| 8 bytes | `0x06`, `0x08`, `0x0b`, `0x0e`, `0x19`, `0x1b`, `0x1e`, `0x2b` |
| `u32 cnt` followed by `cnt * 8` bytes | `0x0f` |
| 20 bytes | `0x2c` |
| 132 bytes | `0x2d` |

## Native Classic mapping

The Classic adapter translates decoded records into `struct inq_world_save`.

Classic export emits `being_0.stt`, `level_.sta`, and `main_save_data.dat` in that order. It omits unpopulated `level_<level>_pri.sta` entries to avoid truncated state records.

| Classic source | Native destination |
| --- | --- |
| `playerType` and the player archetype | `player_class`, translated by class identity. The native enum uses `0` for Paladin. |
| Profile display name and low two bits of tag `0x2e` | UTF-8 `player_name` and `portrait_index`. |
| Tag `0x03` | Stance/facing is skipped. `player_dir` comes from XML. |
| XML difficulty and fame | `difficulty` and `reputation`. |
| Player level reference, position, and direction | `level_name`, `player_x`, `player_y`, their Q16 counterparts, and `player_dir`. The binary position tag also carries coordinates. |
| Profile level, experience, and base attributes | `level`, `exp`, `str`, `dex`, `con`, `intel`, and `cha`. |
| Current HP, Mana, and Stamina tags | `hp`, `mana`, and `stamina`. On Classic import, maximum HP, Stamina, and Mana derive from class defaults, level, and the relevant base attributes (`con` and `intel`). Each cap is set to `max(derived, current)`. |
| Tag `0x26` | `$player` / `alignment` is always present after import. |
| Tag `0x27` | `gold`. |
| Profile `+0x0e0`–`+0x4ff` | Positive ranks populate `$skill`, clamped to `0..99`. A positive rank in one of the first seven slots also sets the corresponding `$ms` flag to `1`. |
| Equipment slots and up to 256 backpack items | `equip` and `inventory` with `inventory_count`. On Classic import, occupied slots without a native equipment mapping (slots `0` and `11..15`) spill into `inventory`. |
| Notes, quests, and unscoped global variables (`<globalVars>`) | `notes`, `quests`, and unscoped `script_flags`, with their corresponding counts. |
| Active `level_.sta` and `level_<level>*.sta` entries | Import validates their headers (`u16 version == 1`) when present. Full world snapshots remain in native `.inqs` saves. |

| Skill record indices | `$skill` keys in record order |
| --- | --- |
| `0..6` | `magic_divine`, `magic_true_faith`, `magic_miracles`, `magic_inquisitorial`, `magic_heretical`, `magic_pagan`, `magic_infernal` |
| `7..17` | `melee`, `ranged`, `armor`, `perception`, `holy_aura`, `flagellant`, `authority`, `wisdom`, `alchemy`, `mana_restore`, `insight` |
| `18..24` | `shield`, `sturdiness`, `holy_protection`, `enemy_estimation`, `divine_strike`, `defense`, `smithing` |
| `25..32` | `eloquence`, `agility`, `ambush`, `stealth`, `stealing`, `lockpicking`, `magical_attack`, `identification` |

The `$ms` keys for indices `0..6` are `divine`, `true_faith`, `miracles`, `inquisitorial`, `heretical`, `pagan`, and `infernal`, in record order. Export uses the `$skill` rank if present. An absent or zero rank is written as `1` for a school with `$ms == 1` and as `0` otherwise. Export rejects duplicate keys, unknown keys, and values outside the supported ranges for `$player`, `$ms` (`0..1`), and `$skill`.

Classic import matches backpack item IDs case-insensitively and requires a uniform `max_dur` for each ID. Within each identification group, an exact `(q, q+1)` durability pool records the count of worn items at each durability and stays synchronized with the native `$inv_*` metadata flags. Import fails closed on invalid durability bounds, conflicting `max_dur` values for the same ID, or a worn durability spread greater than `1` within an identification group.

Classic import maps an identified item in slot `2` directly to `INQ_EQUIP_RING2`, but spills an unidentified item in that slot into backpack inventory for compatibility. Import rejects unidentified items in the other directly mapped equipment slots. Import and export preserve equipment durability through native `$eq_max` (maximum durability) and `$eq_dur` (current durability encoded as `dur + 1`) metadata flags. Export fails closed on orphaned or mismatched `$eq_*` flags or a worn `$eq_dur` without `$eq_max`.

Import and export preserve all five `(mod, val)` pairs for mapped equipment via `$eq_mt0..4` and `$eq_mv0..4`, and for backpack items via `$inv_mt0..4` and `$inv_mv0..4`. An unused modifier slot has `mod == 0xff` and `val == 0`. `Lektvar*` potions default to subtype modifiers `0xf5..0xf7` with `val == 1`.

Classic import matches potion IDs case-insensitively and normalizes them to `LektvarZivota`, `LektvarMany`, or `LektvarStaminy`. The generic `Lektvar` ID selects those names by subtype `0xf5`, `0xf6`, or `0xf7`, respectively.

Import fails closed if an unused modifier slot has a nonzero value or items in a merged stack have conflicting modifiers. Export fails closed on unpaired, duplicate, out-of-range, orphaned, or subtype-mismatched modifier flags.

The native fixed-tick clock uses `tick`. Because Classic `<misGameTime>` and `<aiActTime>` use timer units that differ from native ticks, Classic import sets native `tick` to `0` and preserves each nonzero 64-bit Classic counter losslessly as four 16-bit words (`0..65535`) under `$cl_time` (`mis0..3` and `ai0..3`, respectively). Export fails closed if native `tick != 0` or if either `$cl_time` word group is partial or contains an out-of-range value. Otherwise, export re-emits the preserved counters to `<misGameTime>` and `<aiActTime>`. The 62-byte quickbar and 80-byte profile spell flags are preserved as nonzero little-endian 16-bit words in `$cl_qb` (`q0..q30`) and `$cl_sp` (`s0..s39`); omitted words default to zero. Tag `0x03` is preserved as `$cl_meta` `stance` when non-default, with a default of 2. Export rejects invalid, duplicate, or out-of-range keys and values; non-default stance values above `INT32_MAX` cannot be imported. The detailed equipment encodings and internal `.sta` layouts remain unspecified.

Under `D-013`, the FMT-8 adapter and native Classic snapshots belong to the Classic save namespace. Classic import requires an explicit `<gameType>0</gameType>` in `main_save_data.dat` and requires `game_type == 0` when `info.dat` is present. Classic export accepts the scoped `script_flags` described above and rejects unsupported scopes and malformed inventory pools. Export also rejects `INQ_SAVE_MODE_ETERNAL` and fails closed if native state has `level_delta_count > 0`, dead NPCs, more than 88 expanded backpack items (the 8x11 bag; import still accepts up to 256), or non-derived custom resource caps. Eternal Inquisition Mode uses its isolated namespace for saves, stash, grail, and martyrs.

Slot directory export stages `info.dat` and `save.dpk` together and commits the directory atomically with `renameat2`, using `RENAME_NOREPLACE` for a new slot or `RENAME_EXCHANGE` to replace an existing slot. Export refuses target directories containing unexpected entries. After `RENAME_EXCHANGE`, export pins and verifies the exchanged old directory descriptor before unlinking `info.dat` and `save.dpk`, and rolls back the exchange if it finds unexpected entries. A partial failure or crash cannot mix save generations.
