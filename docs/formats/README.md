# SpongeBob's Truth or Square (PSP) — file formats

What Ocean Crab knows about the files on the PSP disc (`ULUS-10478`), written down so they outlive the code. Everything here was
worked out by reading the files and the game's own code, and every format listed is read (and some written) by Ocean Crab:
the reference implementation is named in each page. All integers are little-endian unless stated.

To get every file out in formats other programs open:

```
OceanCrab --extract <folder> [--models] [--levels] [--raw]
```

`sounds/` (WAV), `textures/` (PNG), `text/` (CSV, four languages), `scripts/` (Lua listings) and `unused.txt`; `--models` and
`--levels` add glTF (`.glb`, Blender: *File › Import › glTF 2.0*; animated models with their skeleton and animations) and `--raw` every package's files as they are stored.

| Page | Files |
|---|---|
| [packages.md](packages.md) | `USRDIR/pkg/*.pkg`, and the level manifests `.mnf` |
| [textures.md](textures.md) | `.rtf` textures, `.spx` sprite sheets, `.bmp` |
| [models.md](models.md) | `.msh` meshes, `.ahf` skeletons, `.ang` animations |
| [levels.md](levels.md) | `.bms` scenes, `.ent` entities, collision `.ocs`/`.ocd` and `.cms`/`.cmh` |
| [sound.md](sound.md) | `.wav` (PSP VAG ADPCM), `USRDIR/sound/` |
| [text.md](text.md) | `.str` text databases, `.lua` compiled scripts |

Not documented yet: `.csa`/`.cus`/`.csf` (menu layouts), `.fnt` (font metrics),
`.pvs`, `.mog`, `.ams`, `.fmk`. The videos (`USRDIR/movies/*.bik`) are Bink 1, which FFmpeg reads.

## Layout of the disc

```
PSP_GAME/
  PARAM.SFO, ICON0.PNG, ICON1.PMF, PIC1.PNG, SND0.AT3   the XMB's look and sound
  SYSDIR/EBOOT.BIN                                      the program (encrypted on the disc)
  USRDIR/pkg/*.pkg                                      almost everything, in packages
  USRDIR/sound/<folder>/*.wav                           music, voices and effects (VAG)
  USRDIR/movies/*.bik                                   cutscenes
```

Package names: `slNN` story levels, `sbbN` boss levels, `hub` SpongeBob's house; `<level>_bms.pkg` holds a level's scene and
`<level>.pkg` its entities; `strdb_<language>.pkg` the text; `scripts.pkg` the Lua; `chkpls`, `cnc`, `warnp` the mini games
(Check Please!, Collide & Conch-er, Incoming!!); `st01`, `dkf1`, `dbb1`, `level1`–`level3`, `test_tr1`–`3`, `sl07bms` levels the
game never loads.
