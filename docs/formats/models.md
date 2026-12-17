# Meshes (`.msh`)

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

Positions are `s16 / 32768 × scale`. Skinned meshes (format 6) are stored in their bind pose; their bones are in the `.ahf`
of the same name (not documented yet).
