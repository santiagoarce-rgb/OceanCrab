# Levels: scenes (`.bms`), entities (`.ent`) and collision

Reference: `launcher/models.cpp` (`load_level`), `host/spongebob_cut_levels.cpp` (reads and writes all of these).

A level is two packages: `<level>_bms.pkg` (the scene, its meshes and textures, the world collision), which the engine builds
the scene from and then frees, and `<level>.pkg` (its entities, their meshes and textures, and the manifest `<level>.mnf`).

## `.bms` (scene)

`u32 0x01000000`, `name[0x10]` at 4, `u32 count` at 0x14, then from 0x18 one 0xB4-byte record per piece:
`u32 flags`, `u32`, `float position[3]` at 8, `name[0x20]` at 0x4C, `mesh[0x20]` at 0x6C, world box (`float[6]`) at 0x8C.
Pieces are only moved, never turned or scaled.

## `.ent` (entity)

Two words, `float position[3]` at 8, `rotation[3]` at 0x14 (x, y, z, radians), `scale[3]` at 0x20, `class[0x20]` at 0x2C
(`"StdEnemyEnt"`, `"SpawnPoint"`...), `name[0x20]` at 0x4C, `mesh` at 0x84 (a `.msh`, or an `.ahf` whose mesh has the same
name). The player starts at the `SpawnPoint` named `sb_spawn01`.

## Collision: `.ocd` + `.ocs` (the final game's)

`<level>.ocd` is the vertices (`float[3]` each). `<level>.ocs` is an octree over the triangles
(`CSPPhysicsMgr::LoadCollisionScene`):

- header (0x44): `0`, tag `0x9A2B5F66`, node count, `0`, `0`, vertex count, `0`, reference count, triangle count, zeros;
- nodes of 0x30, depth first: `u16 first reference`, `u8 leaf`, `u8 octant in the parent` (bit 0 +x, bit 1 +y, bit 2 +z),
  `u16 reference count`, `u16 parent`, `u16 children[8]` (0xFFFF = none), `float min[3], max[3]`. The root is a cube, halved
  at each level, with only the octants that hold triangles; references only in the leaves (at most 25 in the game's files);
- triangles of 8 bytes: `u16 0xFACE`, `u16 vertex[3]`. Floors face up (`cross(v1 − v0, v2 − v0).y > 0`);
- references: `u16 triangle`, each leaf's in a row.

At most 65 535 vertices and triangles.

## Collision: `.cms` + `.cmh` (the older form, in the cut levels)

`<level>_scene.cms` places `col_*.cmh` meshes. `.cms`: `u32 version` (big-endian 1), `name[0x10]`, `u32 count`, then 0xD8-byte
records: `1`, `0`, `float position[3]`, 0x38 zero bytes (nothing is rotated), `name[0x20]`, `file[0x20]`, world box
`min[3], max[3]`, zeros. `.cmh`: 0x1C zero bytes, `8`, index count, vertex count, zeros up to 0x68, `float vertex[3]` (local:
add the record's position), `u32 index` (3 per face). Faces keep the octree's winding.
