# Meshes (`.msh`), skeletons (`.ahf`) and animations (`.ang`)

Reference: `launcher/models.cpp` (`decode_model`), `launcher/export.cpp` (to glTF).

| Offset | Size | |
|---|---|---|
| 0x00 | 2 | 0x4000 |
| 0x02 | 2 | flags |
| 0x08 | 4 | vertex count |
| 0x10 | 4 | size of the material block (from 0x84) |
| 0x14 | 2 | vertex format |
| 0x1C | 24 | bounding box (float min[3], max[3]) |
| 0x38 | 12 | scale of the positions (float[3]) |
| 0x7C | 4 | material count |
| 0x84 | | materials: named parameters (`"diffuseMap"` = `"<texture>.rtf"`, ...) |

Then one 0x3C-byte record per material, found at `0x8C + [0x10] + i × 0x3C` by its 4 bytes `<index> FF FF FF` (its name,
`name[0x14]`, just before): `u16 first vertex`, `u16 vertex count` (skinned meshes: the number of its bone batches).
Skinned meshes then list every batch, 24 bytes each: `u16 first vertex, count, bones, material; u16 bones[8]`.
The vertices follow; each record (or batch) is drawn as one triangle strip.

| Format | Vertex | Size |
|---|---|---|
| 5 | `float u, v; u16 colour (RGBA 4444); s16 x, y, z` | 16 |
| 2 | `float u, v; u32 colour (RGBA 8888); s16 x, y, z; pad` | 20 |
| 6 | `u8 weights[5]; u8 u, v (/128); pad; u16; s16 x, y, z` | 16 |

Positions are `s16 / 32768 × scale`. Skinned meshes (format 6) are stored in their bind pose. Weight `j` of a vertex
(`/128`, as the GE reads them) goes to `bones[j]` of its batch, an index into the skeleton: the `.ahf` of the same name.

# Skeletons (`.ahf`)

Reference: `launcher/animation.cpp` (`decode_skeleton`).

`u32 0x01000000`, `u32 bone count`, then 0x48 bytes per bone (the file is exactly `8 + count × 0x48`):

| Offset | Size | |
|---|---|---|
| 0x00 | 4 | flags (0x20, 0x21, 0x22) |
| 0x04 | 12 | position in the bind pose (float[3], in the mesh's space) |
| 0x10 | 2 | index |
| 0x12 | 2 | parent (0xFFFF = none) |
| 0x14 | 2 | ? |
| 0x16 | 2 | child count |
| 0x18 | 32 | children (u16[16]) |
| 0x38 | 16 | name (`joint1`, `neck`, `l_Eye`...) |

The bind pose has no rotations: a bone's place relative to its parent is the difference of their positions.

# Animations (`.ang`)

Reference: `launcher/animation.cpp` (`decode_animations`, `pose_skeleton`); in the engine `0x08975A74` (one animation) and
`0x08976ECC` (one track), sampled at `0x08977C2C`.

`u16 0x0B`, `u16 0x0100`, `u32 animation count`, then `name[0x10]` + `u32 offset` per animation. Each animation:

| Offset | Size | |
|---|---|---|
| 0x00 | 4 | flags (bit 0: it loops; 0x1A15, 0x1A16, 0x1A55...) |
| 0x04 | 2 | bone count (that of the `.ahf`) |
| 0x06 | 2 | shift of the moves (1–5) |
| 0x08 | 4 | keys per second (float) |
| 0x0C | 4 | 30.0 |

Then one track per bone: `u16 channels`, `u16 key count`, and every key of each channel present, channel after channel:

| Bit | Channel | Key |
|---|---|---|
| 0x40 | rotation | `s16 x, y, z, w`, `/ 4096` |
| 0x80 | scale | `s16 x, y, z`, `/ 4096` |
| 0x100 | move | `s16 x, y, z`, `/ 2^(15 − shift)` |

(Bits 1, 2 and 4 say that a rotation, scale or move is there. The engine also knows 4-byte and 16-byte rotations (0x08,
0x200), float scales and moves (0x400, 0x800) and 3-byte ones (0x10, 0x20); no file on the disc uses them.) The disc uses
the channel sets 0x41, 0x145, 0x1C7 and 0xC3. A move is added to the bone's bind place relative to its parent; each bone is
then `parent × T(move) × R(rotation) × S(scale)`. Keys are evenly spaced; the engine blends them linearly, a rotation along
the shorter way (it flips the second key when their dot product is negative). Each animation ends with 2 or 4 bytes of padding (the table of offsets is what to follow).

The same name can hold different skeletons: `sb01` has 89 bones in the levels (`dbb1.pkg`...) and 38 in `lobby.pkg`, each
with its own animations. Each level's package keeps only the animations it needs.
