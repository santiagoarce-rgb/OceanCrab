# Changelog

## 0.80.2

Online co-op and the mini games need this same version on every computer.

### Fixed
- VFPU (the PSP's vector unit): the two instructions that read and write its control registers reached a data register instead, and those registers started at zero instead of the PSP's own start values. Found by checking each of the 744 VFPU instructions the game uses against PPSSPP; in this game the affected code never runs, so nothing visible changes, but the translation is now right for any game.
- `PSPRECOMP_COUNT_PC` (how often a guest address runs) printed nothing; it now prints its counts when the game closes.

## 0.80.1

Online co-op and the mini games need this same version on every computer.

### Added
- *Restart* (F1 › Game › Restart, or Ocean Crab › Restart game): starts the game over from the boot, after asking (anything since your last save is lost). Not in online co-op.
- *Devices* (F1 › Settings › Controls › Devices, `[Controls] Player1Device`, `Player2Device`): pick what each player plays with: automatic (as before), the keyboard and mouse, or controller 1 to 4 (numbered in the order they were plugged in, with their names). Player 2 can take the keyboard in local co-op; player 1 then plays with a controller. Up to four controllers are kept open (was two).

### Changed
- Every graphics setting now applies right away: internal resolution, antialiasing (MSAA) and the screen shape no longer need a restart.
- *Screen shape* offers 16:9 and 21:9. The game leaves out scenery a little past its own view, so 32:9 showed empty strips at the sides; `[Widescreen] AspectRatio` in the `.ini` still takes any shape.

### Fixed
- Turbo (hold Tab) barely sped the game up (about 1.1×): drawing every frame was the limit. It now draws a frame only every 16 ms of real time while held and runs about three times as fast.
- Ultrawide (21:9) stretched SpongeBob and the HUD sideways instead of showing more to the sides.

## 0.80.0

Online co-op and the mini games need this same version on every computer.

### Added
- *Accessibility* (F1 › Settings › Accessibility, `[Accessibility]`): color blindness filters for protanopia, deuteranopia and tritanopia (`ColorFilter`, `ColorFilterStrength`), which shift the colors you cannot tell apart toward ones you can, and a high-contrast mode (`HighContrast = 0–100`) with stronger colors and dark outlines around shapes. They work with the other effects off; Vulkan window only.
- *Difficulty* (F1 › Game › Difficulty, `[Difficulty]`): *Damage* easy (every other hit is free), normal, hard (2 health at most) or very hard (one hit knocks you out); *Enemies* normal, tough (twice the health) or very tough (three times; bosses unchanged); *Keep lives* (a lost life comes back). Local co-op applies them to both players; they are off in online co-op.
- *Speedrun timer* (F1 › Game › Speedrun, `[Speedrun]`): real time and time without menus and movies on screen, a split at every level change and the end at the ending movie. It starts when a level begins (New Game for a full run). With `LiveSplit = localhost:16834` (LiveSplit's TCP server) Ocean Crab starts, splits and resets LiveSplit and sends it the game time.
- *Achievements* (F1 › Game › Achievements): 16 goals of Ocean Crab's own (levels reached, every story level, the ending, score, lives, enemies defeated, a cut level, photo mode, co-op, a timed run), with progress bars and a banner when one unlocks. Kept in `<data>/achievements.txt`.
- *Gamepad* (F1 › Settings › Controls › Gamepad, `[Gamepad]`): remap every PSP button to any gamepad button or trigger (click, then press), rumble when SpongeBob is hurt, knocked out or loses a life and a tap when he hits an enemy (`Rumble = 0–100`), and gyro aiming of the camera on controllers with a gyroscope (`Gyro`, `GyroSpeed`, `GyroInvertY`).
- *Texture packs* (F1 › Settings › Graphics › Texture pack, `[Mods]`): PNGs in `<data>/mods/textures` (any subfolder) replace the game's textures of the same name, at any size, with transparency. *Dump textures* writes each texture the game shows to `<data>/mods/dump/<name>.png` to start a pack from; *Reload* applies changes without restarting. Vulkan renderer only.
- *Screen shape* (F1 › Settings › Graphics › Screen): 21:9 and 32:9 for ultrawide monitors, besides the original 16:9. The game shows more to the sides (the internal resolution grows wider, so it is more pixels and not a stretch) and the HUD keeps its shape. Applies after a restart; `[Widescreen] AspectRatio` still takes any shape.
- *Subtitles* for voice lines (F1 › Settings › Accessibility, `[Accessibility] Subtitles`, `SubtitleSize`). The disc has text for only 46 of its 295 voice lines (the hub's conversations, which the game already shows), so the lines come from your own files: the first voice writes `en.txt` and `de.txt` in `<data>/subtitles` (`PSPRECOMP_SUBTITLES`) listing every line with a guess of who speaks; fill in the text and it shows up right away, for as long as the line plays. Ocean Crab ships no text of its own.
- History: a last chapter, *A note from the developer*.
- [`docs/CODE_GUIDE.md`](docs/CODE_GUIDE.md): a plain-language tour of the code for people who want to read or change it (how the recompiled game runs, what each file does, the life of a frame, how to add a feature). Every header in `profiles/spongebob/host/` now says what it is for.

### Changed
- The cheats and the modules that run with them each frame moved out of `spongebob_profile.cpp` into `spongebob_cheats.cpp`. No change in behavior.

### Fixed
- F1 › Developer › Textures: ticking *Solo*, *Hide* or *Blink* on one row could tick another one too, with a red "conflicting ID" warning.

## 0.50.0 — The Big Preservation

Online co-op and the mini games need this same version on every computer.

### Added
- Launcher: *Shuffle* in the music list (bottom right). A random track follows each one; the game's music is made to loop, so a short track plays a few times (about two minutes) and fades out at the end of a loop.
- *Original experience* (F1 › Settings › Graphics): one button to play it as the PSP showed it. 480×272 with sharp pixels, the original 38.5 fps and draw distance, no effects or custom shader, and the PSP's screen grid. Every option can still be changed afterwards; the resolution applies after a restart.
- *PSP screen grid* (F1 › Settings › Graphics › Screen, `[Display] LcdGrid = 0–100`): each of the PSP's 480×272 pixels is drawn as a cell with a dark gap, like its LCD up close. It shows once the window is at least twice the PSP's size (best with integer scaling), and needs the Vulkan window.
- Cut levels (F1 › Game › Level select › Unused levels): you can walk on the whole level. Their old collision only covered a few paths (in *st01*, about 0.5% of the ground); now everything there is to stand on in the scenery becomes collision too, simplified to fit the game's format. *dbb1* and *level3* gain it as well.
- Launcher: a **Museum** (next to *History*), the door to every page about the game: History, Models, Sounds, Textures, Text and more. It can be visited while the game builds. *Models* moved there from the main page.
- `OceanCrab --extract <folder>` (terminal): every sound as WAV, every picture as PNG, the text as CSV in four languages, the scripts as listings and a report of the unused files, in about 15 seconds; `--models` and `--levels` add every model and level as `.glb` for Blender, `--raw` every package's files as they are. The formats themselves are written down in `docs/formats/`.
- History: a new chapter, *How Ocean Crab was made*: what static recompilation is, the three months from the first try to the museum (with a table of dates), why it needs your own disc, and what the disc turned up along the way.
- Launcher: **Unused** (Museum): what the disc holds but nothing names, found by reading every file and the game's program. The cut levels and test tracks (to look at in the level viewer), about 220 sounds nobody plays (hint lines no one says, older versions of effects), about 80 pictures no model uses, the models no level uses, and the developers' leftovers: the program's error messages, debug switches and source file names (the mini game *Collide & Conch-er* was once "Command and Concher").
- Launcher: **Your collection** (Museum): keep your own scans or photos of the box, the manual and the UMD in a folder (`collection` in Ocean Crab's data folder, PNG, JPEG or BMP, subfolders too) and look at them up close: zoom with the wheel, drag to move, arrows for the next page. Phone photos come out the right way up.
- Launcher: **Text**, every line of the game's text (about 2,500) in English, German, Italian and Dutch: the dialogue, the hints, the menus, the credits. Search in any language, read a line in all four with its pictures (the pickups' icons, drawn), hear its voice when a script plays one, and save a CSV for a spreadsheet. The *Scripts* tab shows the game's 31 Lua scripts (compiled, so as a listing) and the strings they use.
- Launcher: **Sounds**, a sound test with every sound on your disc (864): the levels' music, every line of dialogue in English and German, and the sound effects, the mini games' included. Search by name or place, play one or the whole list through, and save one or all of them as WAV (in `exports/sounds`).
- Launcher: **Textures**, a gallery of every picture on your disc (about 1,450): loading screens, menus, fonts, Incoming!!'s stickers and the levels' textures, upright and with their transparency. A filter by kind, a view of each one with the sprites the game cuts from it, the copy of each package, and *Save as PNG* for one or for everything the list shows (in `exports/textures`, a folder per package).
- **Animations** in the model viewer: the characters and enemies move (about 220 models with a skeleton on the disc). Pick any of their animations (SpongeBob has 47 in the levels, 70 more in the hub's older build), play, pause, scrub and change the speed. *Export for Blender* now takes the skeleton and every animation along, ready to play in Blender (the `.glb` also works in other 3D programs and engines).
- Draw distance, split in two (F1 › Settings › Graphics › Draw distance): *Scenery* (`[Rendering] DrawDistance`) and *Objects* (`ObjectDistance`, default *Same as scenery*) for pickups and enemies. *Distant detail* (`DistantDetail = full | balanced | low`) leaves out the smallest far pieces, for slower graphics cards or processors.

### Changed
- Pictures saved from the launcher (textures, models for Blender) are compressed: a sixth of the size they were.

### Fixed
- A level loaded after a cut level could crash or say "problem reading the disc": each cut level loaded its whole scenery twice and kept 2–3 MB of the game's memory after leaving. The cut levels now leave nothing behind, and *level1*–*level3* (other builds of *st01*, *dkf1* and *dbb1*) load at all.
- Draw distance now draws the level itself farther. Until now it only moved the far plane and the fog, while the engine kept leaving out the scenery past its own distance, so the far ground stayed black. At 64x a whole level is visible (the cut level *st01* from the air, for example).

## 0.20.3 — Windows installer fix

Online co-op and the mini games need this same version on every computer.

### Fixed
- Windows: updating from the launcher could leave Ocean Crab without `OceanCrab.exe` (the shortcut then said the item had been changed or moved): the installer wiped the folder without waiting for the old launcher to close. It now waits for Ocean Crab and the game to close, and asks you to close them if they stay open.
- Windows: if an antivirus blocks or removes `OceanCrab.exe` while installing, the installer now says so and names the folder to add to its exclusions, instead of leaving a shortcut that does not work.


## 0.20.2 — Launcher fix

Online co-op and the mini games need this same version on every computer.

### Fixed
- The launcher showed a "Programmer error: 2 visible items with conflicting ID!" box over its page: the *Movies* button and the *Movies* tick box (bottom right) shared a name.


## 0.20.1 — The game's story

Online co-op and the mini games need this same version on every computer.

### New
- **History** in the launcher: the story of SpongeBob's Truth or Square on the PSP, from its announcement to why the PSP disc matters today, in chapters, with the release dates, a side-by-side of the four versions and the sources. It can be read while the game builds.


## 0.20.0 — Blender, music and movies

Online co-op and the mini games need this same version on every computer.

### New
- **Export models and levels for Blender**: the model viewer's *Export for Blender* saves a `.glb` (glTF 2.0) with the textures and vertex colours inside, in the `exports` folder. Blender opens it with File › Import › glTF 2.0.
- **Music in the levels** (F1 › Settings › Audio): each level's own, shuffle, or any track of the game. The game still loads its own file and Ocean Crab plays the other one in its place, so levels have the same memory as always.
- **The launcher plays the game's cutscenes behind its page**, silent and a little faster, and its music can be any of the game's tracks.


## 0.19.0 — Mini games together

Playing together needs this same version on every computer.

### New
- **The mini games' multiplayer works.** *Mini Games › Host a Game / Join a Game* (Check Please!, Collide & Conch-er and Incoming!!) used to freeze the game. Ocean Crab now stands in for the PSP's ad hoc wireless, so the game's own network code runs: up to four players, each on their own screen, with the same match, scores and turns everywhere.
- **Two players on one computer** (F1 › Co-op › Mini games › *Two players here*): a second window opens for player 2, side by side with the first. Each window reads its own gamepad, even without the focus; player 2's is silent and plays on a copy of your save.
- **Online with a room code** (F1 › Co-op › Mini games › *Host online*): pass the six-letter code; the others type it and press *Join with code or address*. On the same network, the host's address works too.


## 0.18.3 — Windows build of 0.18.2

Online co-op needs this same version on both computers.

### Fixed
- 0.18.2 did not build for Windows (a Vulkan function the new ambient occlusion uses was missing from its import list). This version is 0.18.2 with that fixed: ambient occlusion and light rays, below, now on Windows too.

## 0.18.2 — Ambient occlusion and light rays

Online co-op needs this same version on both computers.

### New
- **Ambient occlusion** (F1 › Settings › Graphics): soft shade in the corners of the rocks, under ledges and where things touch the ground, so the scenery looks solid. It is worked out from the depth of each pixel, like the shaders people add to Minecraft, without ray tracing.
- **Light rays**: sunlight comes down from the surface, and rocks and buildings cast shafts of shadow through the water.
- Both are drawn before the HUD, so it stays clean, and cost about 1 ms of GPU together (GTX 1650). They are off until you move their sliders, and choosing a look leaves them as they are. Not yet in split-screen co-op.

![Jellyfish Fields and SpongeBob's house, without (left) and with ambient occlusion and light rays (right)](https://github.com/santiagoarce-rgb/OceanCrab/raw/v0.18.2/docs/assets/screenshots/ambient-occlusion.jpg)

## 0.18.1 — Shaders of your own

Online co-op needs this same version on both computers.

### New
- **Write your own shaders and see them change while you play.** Put a GLSL fragment shader in the shaders folder (`~/.local/share/oceancrab/shaders`, on Windows `%LOCALAPPDATA%\OceanCrab\shaders`) and choose it in F1 › Settings › Graphics › *Custom shader*. Save the file and the game recompiles it at once. If it has a mistake, the menu shows the error with its line number and the last good version stays on screen.
- A shader gets the picture, what it drew the frame before (for trails and echoes), the time, the resolution and four *Param* sliders from the menu. **Code from Shadertoy works as is** (`mainImage`, `iChannel0`, `iTime`).
- The folder starts with four examples to play with: **crt** (curved glass, scanlines, glow), **comic** (ink outlines, flat colors), **possessed** (red ghosts trail everything, the picture tears and flickers) and **underwater** (written the Shadertoy way: the picture sways under rippling light). Its README explains everything a shader can use.
- Shaders compile with [glslang](https://github.com/KhronosGroup/glslang), built into the game: nothing else to install.

![Four example shaders: crt, comic, possessed and underwater](https://github.com/santiagoarce-rgb/OceanCrab/raw/v0.18.1/docs/assets/screenshots/user-shaders.jpg)

## 0.18.0 — Scary looks and ReShade shaders

Online co-op needs this same version on both computers.

### New
- **Scary looks** (F1 › Settings › Graphics › *Scary*): **Nightmare**, **Haunted VHS**, **Ashen Fog**, **Blood Moon**, **Drowned** and **Night Vision**.
- **Three new effects**, also on their own sliders: **Tint** (washes the picture in a color you pick, keeping its light and shade), **Warp** (the picture wobbles slowly, as if under water or in a fever) and **Heartbeat** (the corners darken with a heartbeat, about 70 a minute). Photo mode has them too.
- **ReShade shaders on top of the game.** The game draws with Vulkan, so [vkBasalt](https://github.com/DadSchoorse/vkBasalt) on Linux loads ReShade's `.fx` effects over it (sharpening, bloom, film looks, glitches…): `ENABLE_VKBASALT=1 ./OceanCrab-x86_64.AppImage`. The README has a sample `vkBasalt.conf`. On Windows, [ReShade](https://reshade.me) on `engine\SpongeBobNative.exe` in Vulkan mode should work the same way (not tried yet).

![Six scary looks: Nightmare, Haunted VHS, Ashen Fog, Blood Moon, Drowned and Night Vision](https://github.com/santiagoarce-rgb/OceanCrab/raw/v0.18.0/docs/assets/screenshots/scary-looks.jpg)

![The post-processing settings with the scary looks, over Blood Moon](https://github.com/santiagoarce-rgb/OceanCrab/raw/v0.18.0/docs/assets/screenshots/post-process-menu.jpg)

![vkBasalt over the game. Left: CAS, MagicBloom and FilmicPass. Right: Glitch.fx](https://github.com/santiagoarce-rgb/OceanCrab/raw/v0.18.0/docs/assets/screenshots/reshade-vkbasalt.jpg)

### Fixes
- When the launcher refuses an EBOOT it now says why: the file has the wrong size, or the right size with different contents (a modified or patched copy of the game).

## 0.17.2 — Rock Bottom beta and a level viewer

Online co-op needs this same version on both computers: 0.17.2 cannot play with 0.17.1.

### New
- **Rock Bottom's beta scenery, playable** (F1 › Game › Level select › *Beta scenery*). The disc holds an older build of level 9's scenery, `sl07bms.pkg`, that the game never loads. Play the level in it: the final level's enemies and goals in the old world, brighter and without the night lighting. Loading any other level goes back to the final scenery.
- **Level viewer in the launcher** (*Models* › *Levels*). Every scene on the disc (28: the story levels, the hub, the cut levels, Rock Bottom's beta scenery, Collide & Conch-er's test tracks, Incoming!!'s maps and the old main menu) built with all the objects and enemies the game places, as a scale model on a stand. Hide scenery, objects, enemies, sky or the stand, and *Cut* the roof off to look inside.
- **Help to get the decrypted EBOOT.** A *How do I get it?* window in the launcher walks through PPSSPP's dump option and says where the file lands; an EBOOT.ELF decrypted with other tools works too. The README has the same guide.

| | |
|:---:|:---:|
| ![Rock Bottom's beta scenery](https://github.com/santiagoarce-rgb/OceanCrab/raw/v0.17.2/docs/assets/screenshots/rock-bottom-beta.jpg) | ![The final Rock Bottom at the same spot](https://github.com/santiagoarce-rgb/OceanCrab/raw/v0.17.2/docs/assets/screenshots/rock-bottom-final.jpg) |
| Rock Bottom, beta scenery | Final |

![Four levels as scale models: st01, SpongeBob's house with the roof cut away, Bikini Bottom and Rock Bottom's beta scenery](https://github.com/santiagoarce-rgb/OceanCrab/raw/v0.17.2/docs/assets/screenshots/level-models.jpg)

![The level viewer in the launcher](https://github.com/santiagoarce-rgb/OceanCrab/raw/v0.17.2/docs/assets/screenshots/level-viewer.png)

### Fixes
- The model viewer draws level meshes as bright as the game does (the PSP doubles their vertex colours).

## 0.17.1 — model viewer and mini games

Online co-op needs this same version on both computers: 0.17.1 cannot play with 0.17.0.

### New
- **Model viewer in the launcher.** The *Models* button lists every 3D model on your disc (13 714) and draws it with its textures: drag to turn, right-drag to move, wheel to zoom, with light and wireframe switches. The **orange** ones are models that nothing on the disc names (no scene, object, script or the executable): most are cut or left over from older builds, such as a blue SpongeBob, Squidward with a hockey stick, the Check Please! crowd's fish and the old main menu's scenery. A model found in several packages can be a different version in each; pick which one to see.
- **Mini games in the level select** (F1 › Game › Level select › *Mini games*): opens the Mini games menu straight away. Not available in co-op.
- **Incoming!! on its prototype terrain.** Tick *Incoming!!: prototype terrain* in the level select to play Incoming!! on the grey rock terrain left on the disc from before its final art.

| | |
|:---:|:---:|
| ![The model viewer, showing a cut Squidward with a hockey stick](https://github.com/santiagoarce-rgb/OceanCrab/raw/v0.17.1/docs/assets/screenshots/model-viewer.png) | ![Incoming!! on its prototype terrain](https://github.com/santiagoarce-rgb/OceanCrab/raw/v0.17.1/docs/assets/screenshots/incoming-prototype.jpg) |
| The model viewer | Incoming!! on its prototype terrain |

![Cut models: a blue SpongeBob, a fish from the Check Please! crowd, and two builds of SpongeBob's head](https://github.com/santiagoarce-rgb/OceanCrab/raw/v0.17.1/docs/assets/screenshots/cut-models.jpg)

### Fixes
- Packages that Ocean Crab builds for the lost levels are now compressed, as the game's own are, so they take far less memory.

## 0.17.0 — lost levels

Online co-op needs this same version on both computers: 0.17.0 cannot play with 0.16.x.

### New
- **Three lost levels, playable.** The disc holds levels that the game never loads: no script, menu or door leads to them. Play them from F1 › Game › Level select › *Unused levels*:
  - **st01**: green hills, purple coral and a sandy path; a test level with enemies, a checkpoint and platforms placed.
  - **dkf1**: a kelp forest with water, rocks and stone ledges.
  - **dbb1**: an early Bikini Bottom street, with Coral Cola signs, a taxi and motorbikes.
  - **level1**, **level2** and **level3**: other builds of those three.

  They are older than the final game's formats, so Ocean Crab makes what they lack from what each level carries: the scenery package, the world collision (converted from the old format, so you can walk on them), a start point and a level script. They have no story, goals or cutscenes; expect rough edges.

| | |
|:---:|:---:|
| ![st01](https://github.com/santiagoarce-rgb/OceanCrab/raw/v0.17.0/docs/assets/screenshots/cut-st01.jpg) | ![dkf1, the kelp forest](https://github.com/santiagoarce-rgb/OceanCrab/raw/v0.17.0/docs/assets/screenshots/cut-dkf1.jpg) |
| st01 | dkf1 |
| ![dbb1, an early Bikini Bottom](https://github.com/santiagoarce-rgb/OceanCrab/raw/v0.17.0/docs/assets/screenshots/cut-dbb1.jpg) | ![dbb1](https://github.com/santiagoarce-rgb/OceanCrab/raw/v0.17.0/docs/assets/screenshots/cut-dbb1-street.jpg) |
| dbb1 | dbb1 |

### Fixes
- The launcher's movies called "commercials" are concept art videos, and are now named that way.

## 0.16.0 — photo mode, level select and a new launcher

Online co-op needs this same version on both computers: 0.16.0 cannot play with 0.15.x.

### New
- **Photo mode (F2, or F1 › Game).** A free camera (left stick / WASD to move, right stick / mouse to look, R / L up and down, D-pad to zoom and tilt), the HUD hidden and the world frozen. It has its own filters, and photos are saved as PNG in the `photos` folder next to your saves. It works in split screen, and online: freezing the world freezes it for both players.
- **Post-processing and motion blur** (F1 › Settings › Graphics): motion blur, bloom, anti-aliasing (FXAA), sharpening, brightness / contrast / saturation / warmth / gamma, vignette, scanlines, film grain and chromatic aberration, with presets (Vivid, Cinematic, Dreamy, Retro TV, Noir).
- **Level select** (F1 › Game): go to any level or the hub, or restart the one you are in.
- **Back to the last checkpoint (F3, or F1 › Game)**, for when SpongeBob gets stuck. It costs no life. In online co-op, either player can use it.
- **The launcher looks like the game on the PSP's home screen.** The game's background picture, the animated icon and the menu music, taken from your own disc. There is a *Music* switch in the bottom right corner.
- **Movies in the launcher.** Watch the game's cutscenes, the German cutscenes and the concept art videos, with sound.

### Packages
- The launcher carries a small build of FFmpeg (LGPL) to play the animation, the music and the movies.

## 0.15.1 — co-op camera fix

Online co-op needs this same version on both computers: 0.15.1 cannot play with 0.15.0.

### Fixed
- **Co-op no longer crashes when a camera move ends** (seen in the first boss fight with split screen and with online co-op). The two players' cameras each kept half of the game's camera state; now each one keeps all of it.

## 0.15.0 — online co-op catches up

Online co-op needs this same version on both computers: 0.15.0 cannot play with 0.14.x.

### New
- **Each player has their own camera in online co-op.** Each computer shows its own player on the whole screen, and each player turns their camera with the right stick, like in split screen. The host can still choose one shared camera (F1 › Co-op › *Camera*, before hosting); the guest gets the host's choice.
- **Cheats work in online co-op.** Each player's cheats change their own SpongeBob: infinite health, moon jump, movement speed and save / load position (F5 / F7). Infinite lives, one-hit kills and the lives and score editor change the whole game. Either player can bring one player to the other (F8 / F9).
- **Reset camera (F10) works online**, from either player, and resets both cameras.

Still on one computer only: turbo (Tab), fly (F6) and the Developer teleport. Trampolines still only work for player 1.

## 0.14.0 — split-screen co-op

Online co-op needs this same version on both computers: 0.14.0 cannot play with 0.13.x.

### New
- **Split-screen co-op.** In local co-op each player now has half of the screen, their own camera (turned with their right stick) and their own HUD. Player 2 walks relative to their own camera. Conversations still fill the whole screen. The old shared camera is still there: F1 › Co-op › *Camera: Shared*. Online co-op keeps one camera for now.
- **Reset camera** (F10, or F1 › Co-op): when a level event leaves a co-op camera stuck, this puts each camera back behind its player.
- **Teleport between players** (F8 / F9, or F1 › Cheats): bring player 2 to player 1, or player 1 to player 2.

### Changed
- **Player 2 takes damage.** When player 2 runs out of health, they fall and come back next to player 1 two seconds later. It costs no lives. *Infinite health* covers both players.
- **The moon jump is now infinite jumps:** press jump again in mid-air as many times as you like, with the game's own jump. **J** turns it on and off.

### Fixed
- **Platforms, lasers, electric arcs, vents, spinning wheels, bungees, bombs and water jets react to player 2** (before, only to player 1). Trampolines still only work for player 1.

## 0.13.0 — camera, updates and Discord

Online co-op needs this same version on both computers: 0.13.0 cannot play with 0.12.x.

**Coming from 0.12.1?** Download this version by hand one last time. From now on the launcher finds and installs updates by itself.

### New
- **Turn the camera with the right stick** (or the mouse) while you play. Left and right orbit around SpongeBob, and the camera stays where you leave it. Up and down tilt the view, which goes back to normal when you let go, like holding R in the original. *Settings › Controls* has the speed and *Invert camera Y*. In online co-op, the host's stick moves the camera on both computers.
- **Online updates.** *Check for updates* in the launcher finds the newest release, checks its download and installs it: on Linux it replaces the AppImage, and on Windows it opens the new installer. It can check every time Ocean Crab starts, and F1 says when a new version is out. Uses the `curl` that comes with Windows 10/11 and most Linux systems.
- **Discord Rich Presence:** Discord shows the level you are on (*Meeting Sandy Cheeks!*, Level 2 of 12), whether you play solo or in co-op, and for how long. It only needs the Discord app open on the same computer. F1 › Ocean Crab turns it off.

### Fixed
- **The original frame rate (F1 › Game, 60 FPS off) no longer feels slow.** The game paused its sound threads while it waited for the next frame, so the audio stuttered, about a third of the time, and the game felt like it was dragging. Sound now plays without gaps at both frame rates.

## 0.12.1 — faster first build

Online co-op needs this same version on both computers: 0.12.1 cannot play with 0.12.0.

### Faster
- **Building the game takes about 40 % less time**, and the game's code runs twice as fast. The launcher now cuts the translated code into 160 small pieces instead of 21 huge ones. The compiler handles small pieces far better, and each one needs less than half the memory, so computers with little RAM compile more of them at once. Measured at the same point of a level: 6.5 → 3.1 ms of game code per frame.
- **Updates no longer compile the whole game again.** Each compiled piece is kept, named after exactly what it was made from, and an update recompiles only the pieces it changes. An update that leaves the game's code alone just links it, which takes seconds. (This version still compiles everything once, since every piece is new.)

## 0.12.0 — faster on laptops

Online co-op needs this same version on both computers: 0.12.0 cannot play with 0.11.x.

### New
- **Anti-aliasing (MSAA) works:** the option in *Settings › Graphics* used to do nothing. 2x, 4x and 8x now smooth the edges (after a restart). It is off by default, since it costs a slow GPU a lot at high resolution; if you had picked a value before, it now applies.

### Fixed
- **Long co-op sessions no longer crash.** Every level loaded with player 2 lost about 230 KB of the game's memory, so after a few levels the game ran out (it crashed when opening the pause menu, for example). Player 2 is now freed with its level.

### Faster
- **The picture goes straight from the GPU to the window** (Vulkan), instead of being copied to the CPU and back. Before, the window scaled every frame and drew the menu on the CPU, which cost a slow laptop more than the whole game. Measured at 1080p on integrated graphics, limited to 2 CPU cores: a frame now takes 2.6 ms instead of 9.0.
- Less CPU on 2-core laptops (one vertex helper thread instead of three), so they run cooler and keep their clock speed.
- The stats overlay (F1 › Developer) shows the GPU time of each frame.

## 0.11.1 — room codes

Online co-op needs this same version on both computers: 0.11.0 and 0.11.1 cannot play together.

### New
- **Room codes for online co-op:** *Host a game* gives a six-letter code; the other player types it in *Join*. No IP addresses, open ports or VPN needed on most networks. When a network does not allow it (mobile data, some schools and offices), the game says so, and joining by address over Tailscale works as before.

### Fixed
- **Linux launcher:** on desktops where dropping the file does nothing (niri), it now shows the terminal command that imports it, and notices by itself when that finishes.

## 0.11.0 — launcher, Windows and online co-op

Nothing to set up by hand anymore: download, choose your own disc image, and play.

| Your computer | Download |
|---|---|
| Windows 10 or 11 | `OceanCrab-Setup.exe` |
| Linux | `OceanCrab-x86_64.AppImage` |

You need **your own copy** of SpongeBob's Truth or Square for PSP (USA, `ULUS-10478`) as an `.iso`, and its decrypted EBOOT, which the PPSSPP emulator can save (the launcher explains how). The game is compiled once on your computer, which can take from 5 to 40 minutes. Nothing from the game is included in these files.

- **Windows:** the installer is not signed. If a blue warning appears: *More info* → *Run anyway*.
- **Linux:** make the AppImage executable before opening it.

### New
- **Launcher** for Linux and Windows.
- **Windows version** (new, and little tested: please report what fails).
- **Online co-op in one shared world:** enemies, pickups and progress are the same for both players. F1 → Co-op → *Host a game* or *Join*. The host's UDP port 27450 must be reachable, and both players need this same version.

### Known issues
- The Windows version has not been played on many computers yet.
- Online co-op has only been tested on one computer. Both players see the same camera.
- Bosses and level events only react to player 1; bosses and minigames are untested in co-op.

## 0.10.0 — first release

SpongeBob's Truth or Square (PSP, `ULUS-10478`) running natively on Linux, playable from New Game to the credits.

This release is **source code only**. A built game contains code translated from the original executable, so it cannot be shared: follow [Getting started](README.md#getting-started) to build it from your own copy.

### The game
- All levels, bosses, minigames, cutscenes and credits, with music, effects and movie audio.
- Progress saves to disk, in the three story slots.
- Vulkan renderer, keyboard and gamepad support.

### Enhancements (F1 menu)
- 60 FPS.
- Up to 6x internal resolution, MSAA, anisotropic filtering and up to 64x draw distance.
- Character colors for each player.
- Separate volume controls, keyboard remapping, game speed and pause.
- Cheats, and developer tools including flying through walls.

### Co-op
- Local co-op: two players on one screen.
- Online: an early two-PC test.

### Known issues
- Local co-op: bosses and level events (checkpoints, pits) only react to player 1, and the camera tilts too much when player 2 runs far ahead.
- Not tested in co-op: bosses, minigames and cutscenes.
- Linux only.
