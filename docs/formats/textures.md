# Textures (`.rtf`), sprite sheets (`.spx`) and `.bmp`

Reference: `launcher/models.cpp` (`decode_texture`), `launcher/archive.cpp` (`decode_picture`, `decode_sheet`).

## `.rtf`

| Offset | Size | |
|---|---|---|
| 0x00 | 4 | size of the texel data |
| 0x04 | 2 | width (at most 1024) |
| 0x06 | 2 | height |
| 0x08 | 2 | kind: low nibble 7 = 8-bit indices, 8 = 4-bit indices, 5 = 16-bit RGBA 4444 |
| 0x0A | 2 | 0 |
| 0x0C | 2 | palette size in bytes (indexed kinds) |
| 0x0E | 2 | palette format: 1 = RGB 565 (2 bytes), otherwise RGBA 8888 (4 bytes) |
| 0x10 | | palette, then texels |

Texels are **swizzled** the PSP way: blocks of 16 bytes × 8 rows, left to right, then down (a texture narrower than 16 bytes
is linear). 4-bit indices put the left pixel in the low nibble. Rows are stored **bottom row first**: flip them to see the
picture upright (the game's quads put v = 0 at the bottom). A few textures use pure magenta (FF00FF) as see-through.
One file, `Arial_8.rtf` in `fonts.pkg`, has kind 14 and no palette: a leftover; the real font is `Arial_8-0.rtf`.

## `.spx`

A sprite sheet: the rectangles the game cuts from one texture (fonts, HUD, menus, the icons inside the text).

| Offset | |
|---|---|
| 0x00 | `u32 0x1000`, `u32 0x28` |
| 0x08 | `"spx\0"` |
| 0x14 | `u32` sprite count |
| 0x30 | chunks: `u32 tag`, `u32 size`, then `size` bytes |

Chunk `0x4001`: one sprite per 16 bytes, `float u0, v0, u1, v1`, with v counted from the **top of the upright picture**.
Chunk `0x4000`: `u32 count`, then the texture's name (`name[0x20]`). Text refers to a sprite as `[[i sheet.spx N]]`, N from 0.

## `.bmp`

Ordinary Windows bitmaps (8-bit with a palette, 24 or 32-bit). Incoming!!'s stickers use magenta as see-through; its terrains
pair each drawn `ter_*.rtf` with a `.bmp` of the same name, the destructible mask (magenta = empty).
