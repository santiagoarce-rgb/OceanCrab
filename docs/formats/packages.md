# Packages (`.pkg`) and manifests (`.mnf`)

Reference: `profiles/spongebob/host/spongebob_pkg.cpp` (read and write), `launcher/archive.cpp` (`package_table`).

## `.pkg`

| Offset | Size | |
|---|---|---|
| 0x00 | 4 | `"pkg\0"` |
| 0x04 | 4 | 0 |
| 0x08 | 4 | entry count |
| 0x0C | 4 | 1 |
| 0x10 | 4 | total unpacked size |
| 0x14 | 4 | total stored size |
| 0x18 | 4 | largest unpacked size |
| 0x1C | 4 | largest stored size |
| 0x20 | 4 | 3 |
| 0x24 | 12 | zeros |
| 0x30 | 0x34 × count | entries |

Entry (0x34 bytes): `name[0x20]` (NUL-padded), `u32 index | 0x10000 when gzip`, `u32 unpacked size`, `u32 stored size`,
`u32 offset` (from the start of the package), `u32 0`.

The data is gzip (RFC 1952, one member) or raw. **The entries must be sorted by name in upper case**: the game finds a file by
binary search in that order (`"JLYFSH" < "JLY_"` because `F` < `_`), so a package sorted any other way loses files.
The game reads a whole package into memory, so packed size matters: its own packages use real deflate, and so does
`pkg_pack`.

## `.mnf`

A level's manifest, inside `<level>.pkg` and named exactly `<level>.mnf` (the engine asks for that name). Plain text, one file
name per line: the entities (`.ent`) the level places. `#` starts a comment. A manifest that names the level's scene (`.bms`)
makes the engine load it a second time (the cut levels did: Ocean Crab comments those lines out).
