# Sound (`.wav` = PSP VAG)

Reference: `launcher/archive.cpp` (`decode_sound`, `wave_file`), `launcher/media.cpp` (`decode_vag`).

Despite the extension, every sound is a PSP **VAG** file (Sony's ADPCM), big-endian header:

| Offset | Size | |
|---|---|---|
| 0x00 | 4 | `"VAGp"` |
| 0x0C | 4 | size of the data (big-endian) |
| 0x10 | 4 | sample rate (big-endian): 16000 for voices, 22050 for music and effects |
| 0x20 | 16 | name |
| 0x30 | | 16-byte blocks |

Block: byte 0 = `shift | filter << 4`, byte 1 = flags (7 = end, 1 = last block), then 14 bytes = 28 samples, low nibble first.
Each sample: `s = (nibble << 12 as s16) >> shift`, plus the prediction `(h1 × f0[filter] + h2 × f1[filter] + 32) / 64` with
`f0 = {0, 60, 115, 98, 122}` and `f1 = {0, 0, -52, -55, -60}`; mono.

`USRDIR/sound/<folder>/`: `music` (the levels' music, made to loop), `common` (effects), `common_sb` (SpongeBob's lines),
`<level>` (the level's effects), `<level>_en` / `<level>_de` (its voices in English and German); the mini games keep theirs
inside their packages. Seven files in `sl06` are not VAG (junk). The level scripts play a line with
`Sound.PlayLocalized("<NAME>.wav")` right before showing its subtitle (see [text.md](text.md)).
