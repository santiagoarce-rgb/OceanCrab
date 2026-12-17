<div align="center">

<img src="docs/assets/banner.png" alt="Ocean Crab — hand-drawn smiling red crab logo" width="420">

**SpongeBob's Truth or Square** (PSP · `ULUS-10478`), running natively on PC.<br>
The game's MIPS code is translated to C++ ahead of time and compiled for your CPU. No emulator, no JIT.

[![CI](https://github.com/santiagoarce-rgb/OceanCrab/actions/workflows/ci.yml/badge.svg)](https://github.com/santiagoarce-rgb/OceanCrab/actions/workflows/ci.yml)
![Version](https://img.shields.io/badge/version-0.80.0-blue)
![Status](https://img.shields.io/badge/status-completable-brightgreen)
![Platform](https://img.shields.io/badge/platform-Linux%20%7C%20Windows-informational)
![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C?logo=cplusplus&logoColor=white)
![Vulkan](https://img.shields.io/badge/graphics-Vulkan-AC162C?logo=vulkan&logoColor=white)
[![License: MIT](https://img.shields.io/badge/license-MIT-green)](LICENSE)

[Screenshots](#screenshots) · [Lost levels](#lost-levels) · [Status](#status) · [Enhancements](#enhancements) · [Co-op](#co-op) · [How it works](#how-it-works) · [Getting started](#getting-started) · [Controls](#controls) · [Roadmap](#roadmap) · [Changelog](CHANGELOG.md) · [Contributing](CONTRIBUTING.md)

</div>

---

## Download

Get it from the [**latest release**](https://github.com/santiagoarce-rgb/OceanCrab/releases/latest): `OceanCrab-Setup.exe` for Windows, `OceanCrab-x86_64.AppImage` for Linux. You need your own copy of the game (an `.iso` of the USA version and its [decrypted EBOOT](#getting-the-decrypted-eboot)); the launcher guides you and compiles it once for your computer (a few minutes on a recent desktop, under an hour on a 2-core laptop). *Check for updates* in the launcher installs new versions; they keep what is already compiled and only rebuild what changed. To build from source instead, see [Getting started](#getting-started).

On Linux, make the AppImage executable first (`chmod +x OceanCrab-x86_64.AppImage`). If dropping the files on the launcher does nothing (some desktops, such as niri, do not pass dropped files on), give them from a terminal; the launcher's window moves on by itself:

```bash
./OceanCrab-x86_64.AppImage --disc /path/to/game.iso
./OceanCrab-x86_64.AppImage --eboot /path/to/EBOOT.BIN
```

`--build` and `--play` do the remaining steps from the terminal too.

### Getting the decrypted EBOOT

The EBOOT is the game's program. On the disc it is encrypted, and OceanCrab needs the decrypted copy that the free [PPSSPP](https://www.ppsspp.org/download/) emulator saves. You do this once:

1. Install PPSSPP (any recent version) and open it.
2. Go to **Settings → Tools → Developer tools** and tick **Dump decrypted EBOOT.BIN on game boot**.
3. Go back, open the same `.iso` you gave OceanCrab, and wait until the game's first screen shows (the THQ logo is enough). Close PPSSPP.
4. In the launcher, press **Look again**: it finds the file by itself and moves on.

PPSSPP saves it as `ULUS10478.BIN` in its memory stick folder, under `PSP/SYSTEM/DUMP`. The launcher looks in:

| System | Folder |
|---|---|
| Windows | `Documents\PPSSPP\PSP\SYSTEM\DUMP` (or `PPSSPP\PSP\SYSTEM\DUMP` in your user folder) |
| Linux | `~/.config/ppsspp/PSP/SYSTEM/DUMP`, `~/.ppsspp/PSP/SYSTEM/DUMP`, or `~/.var/app/org.ppsspp.PPSSPP/config/ppsspp/PSP/SYSTEM/DUMP` (Flatpak) |

If *Look again* does not find it, your PPSSPP keeps its memory stick elsewhere. A portable copy keeps it in the `memstick` folder next to `PPSSPP.exe`, and PPSSPP shows the folder in **Settings → System**. Press **Choose file** in the launcher and pick `ULUS10478.BIN`.

Already have it decrypted another way, for example an `EBOOT.ELF` from pspdecrypt or PRXdecrypter on a PSP? Press **Choose file** (or use `--eboot`) and pick it. The name does not matter: the launcher checks what is inside (SHA-256 `89339ba4…72f4aa`, 3 566 388 bytes).

Common problems:
- *"This EBOOT is still encrypted"*: that is the `EBOOT.BIN` from inside the `.iso`. Use the `ULUS10478.BIN` that PPSSPP saves.
- *"This is not the decrypted EBOOT of SpongeBob's Truth or Square"*: it must be the USA version, ULUS-10478. European and other copies have a different program.
- No file appears in `DUMP`: the option was not ticked before the game started. Tick it and start the game again.

## Screenshots

| | |
|:---:|:---:|
| ![A late level at 1080p and 60 FPS, with the frame statistics overlay](docs/assets/screenshots/level.jpg) | ![Local co-op: two SpongeBobs in one world](docs/assets/screenshots/coop.jpg) |
| 1080p, 60 FPS | Co-op: two SpongeBobs in one world |
| ![The F1 menu's graphics settings over SpongeBob's house](docs/assets/screenshots/menu.jpg) | ![The launcher asking for the disc image](docs/assets/screenshots/launcher.png) |
| The F1 menu | The launcher |

## Lost levels

The disc holds three levels that the game never loads: no script, menu or door leads to them, and the executable never names them. They are older than the final game's formats, so they lack files the loader asks for. Ocean Crab fills those gaps from what each level does carry, and you can play them from **F1 → Game → Level select → Unused levels**:

- **st01**: green hills, purple coral and a sandy path. A test level, with enemies, a checkpoint and platforms placed.
- **dkf1**: a kelp forest with water, rocks and stone ledges.
- **dbb1**: an early Bikini Bottom street, with Coral Cola signs, a taxi and motorbikes.
- **level1**, **level2**, **level3**: other builds of those three.

They have no story, goals or cutscenes. Their old collision is converted to the final game's format, so you can walk around them, but expect rough edges.

| | |
|:---:|:---:|
| ![SpongeBob on the sandy path of the cut level st01, among green hills and purple coral](docs/assets/screenshots/cut-st01.jpg) | ![SpongeBob on a rock in the cut level dkf1, a kelp forest with water](docs/assets/screenshots/cut-dkf1.jpg) |
| st01 | dkf1, the kelp forest |
| ![SpongeBob in the cut level dbb1, an early Bikini Bottom street with Coral Cola signs](docs/assets/screenshots/cut-dbb1.jpg) | ![SpongeBob running down the street of dbb1, past motorbikes](docs/assets/screenshots/cut-dbb1-street.jpg) |
| dbb1, an early Bikini Bottom | dbb1 |

### Rock Bottom's beta scenery

`sl07bms.pkg` is an older build of Rock Bottom's scenery (level 9) that the game never loads: it asks for `sl07_bms.pkg`. **F1 → Game → Level select → Beta scenery** plays the level in it: the final level's enemies and goals in the old world, brighter and without the night lighting it got later. Loading any other level goes back to the final scenery.

| | |
|:---:|:---:|
| ![SpongeBob in Rock Bottom's beta scenery, bright and without night lighting](docs/assets/screenshots/rock-bottom-beta.jpg) | ![The same spot in the final Rock Bottom, dark blue at night](docs/assets/screenshots/rock-bottom-final.jpg) |
| Beta scenery | Final |

### Mini games and Incoming!!'s prototype terrain

The level select also opens the **Mini games** menu (Check Please!, Collide & Conch-er and Incoming!!), outside co-op. Tick **Incoming!!: prototype terrain** there to play Incoming!! on the grey rock terrain its scene was built on before the final art (`test.rtf`, still on the disc).

| | |
|:---:|:---:|
| ![SpongeBob on the grey prototype terrain of Incoming!!](docs/assets/screenshots/incoming-prototype.jpg) | ![Squidward and Sandy on the prototype terrain of Incoming!!](docs/assets/screenshots/incoming-prototype-2.jpg) |

### Model viewer

The launcher's **Models** button shows every 3D model on your disc (13 714 of them), with their textures: drag to turn, right-drag to move, wheel to zoom. Models that no scene, object, script or the executable names are shown in orange: most are cut or left over from older builds. When a model is in several packages you can pick which one, since they can be different versions.

![The model viewer in the launcher, showing a cut Squidward with a hockey stick](docs/assets/screenshots/model-viewer.png)

![Cut models: a blue SpongeBob, a fish from the Check Please! crowd, and two builds of SpongeBob's head](docs/assets/screenshots/cut-models.jpg)

Its **Levels** tab builds every scene on the disc (28: the story levels, the hub, the cut levels, Rock Bottom's beta scenery, Collide & Conch-er's test tracks, Incoming!!'s maps and the old main menu) with all the objects and enemies the game places, as a scale model on a stand. Scenery, objects, enemies, sky and stand can be hidden, and *Cut* lifts the roof off to look inside.

![Four levels as scale models: the cut level st01, SpongeBob's house with the roof cut away, Bikini Bottom and Rock Bottom's beta scenery](docs/assets/screenshots/level-models.jpg)

**Export for Blender** saves the model, or the level as shown, as a `.glb` (glTF 2.0) with its textures and vertex colours, in the `exports` folder next to your game files. In Blender: File › Import › glTF 2.0. Skinned characters come out in their bind pose, without bones.

### The launcher's look

Its **History** page tells the story of SpongeBob's Truth or Square on the PSP: how three studios made four different games, the working title *Happiness Squared*, the two story levels only the handhelds kept, how the versions compare, how it was received, and why the PSP disc matters to preservation today. It can be read while the game builds.

The game's cutscenes play behind the launcher, silent and a little faster (untick **Movies**, bottom right, for the XMB picture). Next to **Music**, a list plays the PSP menu theme or any of the game's level tracks.

## Why

Ocean Crab takes your own decrypted copy of the game and turns its executable into a standalone native program. A small runtime stands in for the PSP's operating system and hardware. Graphics go through Vulkan, input and audio through SDL2.

The long-term goal is a full PC port in the spirit of community projects such as Ship of Harkinian: enhancements, quality-of-life options, mod support and **co-op**.

> [!IMPORTANT]
> This repository contains **no game code or assets**. You need a legally obtained copy of the game and must decrypt the EBOOT yourself. See [Legal](#legal).

## Status

> [!NOTE]
> **Completable and enhanced.** The game boots, plays its Bink videos natively with sound and can be played from New Game to the ending credits, minigames included. On top of that it already renders well beyond the PSP: up to 6x internal resolution (1080p and more), MSAA, anisotropic filtering, a draw distance up to 64x the original and **60 FPS** (the PSP version is capped at about 38), all from an in-game **F1 menu**. A second player can join on the same screen, or online with a room code.

| Area | | Notes |
|---|:---:|---|
| Boot | ✅ | EBOOT loading and relocation, `module_start`, worker threads |
| Threading | ✅ | Virtual scheduler with cooperative yield, kernel mutexes with timeouts; game threads switch without deadlocks |
| Rendering | ✅ | GE display lists translated to Vulkan; 2D and 3D, texture-matrix animation (water, lava, skies), soft alpha blending, high internal resolutions |
| Performance | ✅ | Pipelined GPU frames and cached readback: steady 60 FPS at 1080p with 8x MSAA on a GTX 1650 laptop |
| Audio | ✅ | Music and sound effects through `sceAudio` + SAS mixer; movie audio through `sceAudioOutput2` |
| Input | ✅ | Keyboard (remappable) and up to two gamepads (SDL2) |
| File I/O | ✅ | `sceIo*` streaming from your extracted `PSP_GAME/USRDIR` |
| Menus | ✅ | Main menu, Story Mode, Credits, Options |
| Gameplay | ✅ | Playable start to finish (levels, boss, ending, minigames) |
| VFPU | 🚧 | Translated by the code generator; the instructions the Bink decoder uses all run. Remaining unlowered sites are being audited |
| Bink videos | ✅ | Decoded natively, with correct colors and audio |
| Local co-op | 🚧 | Playable in split screen; bosses, trampolines and level events still follow player 1 only |
| Online co-op | 🚧 | One shared world, joined with a six-letter room code (or an address); Linux and Windows play together |
| Saving | ✅ | The three story slots, with autosave |

### Current investigation

- **Co-op.** Room codes connect the two games directly; they still need testing between two different home networks.

## Enhancements

Progress is saved in `~/.local/share/oceancrab/memstick/PSP/SAVEDATA/`.

Press **F1** in game. Settings are saved to `SpongebobNative.ini` next to the executable.

| Option | | What it does |
|---|:---:|---|
| Internal resolution | restart | 1x (480x272, PSP) up to 6x (2880x1632) |
| Anti-aliasing (MSAA) | restart | Off, 2x, 4x, 8x |
| Anisotropic filtering | restart | Off up to 16x |
| **Draw distance** | live | 1x (original) up to **64x**. Pushes out the far plane, the fog and the engine's entity culling, so distant scenery, objects and enemies stay visible. The PSP hid a lot of level detail behind fog |
| Smooth scaling, aspect ratio, integer scaling | live | How the image is fitted to the window |
| Fullscreen (F11) | live | |
| **60 FPS** | live | Lifts the engine's own cap of about 38 FPS. Game speed is unchanged |
| **Character colors** | live | F1 → Character: skin, spots, pants, tie and eyes of each player's SpongeBob, with presets |
| **Right-stick camera** | live | Orbit the camera with the right stick or the mouse; speed and inverted Y in *Settings › Controls* |
| Discord Rich Presence | live | Shows your level and co-op on Discord (F1 → Ocean Crab) |
| Volume, keyboard mapping, game speed, pause | live | |
| **Music in the levels** | next level | Each level's own, shuffle, or any track of the game (Settings › Audio) |
| **Ambient occlusion and light rays** | live | F1 → Settings → Graphics: soft shade in corners and where things touch, and shafts of light from the surface. Worked out from the depth of each pixel, under the HUD, for about 1 ms of GPU |
| **Post-processing** | live | F1 → Settings → Graphics: bloom, motion blur, FXAA, color, vignette, scanlines, tint, warp, heartbeat… with looks (Vivid, Cinematic, Retro TV, Noir) and **scary ones** (Nightmare, Haunted VHS, Ashen Fog, Blood Moon, Drowned, Night Vision) |

The menu also shows which GPU is in use (a discrete GPU is preferred on hybrid laptops).

**Cheats** (F1 → Cheats), handy for testing (online too: each player's cheats change their own SpongeBob): infinite health, infinite lives, moon jump (**J**: jump again in mid-air, as many times as you like), bring player 2 to player 1 or player 1 to player 2 (**F8** / **F9**), turbo (hold **Tab** to run unthrottled), and save / load position (**F5** / **F7**).

### Ambient occlusion and light rays

Not ray tracing, but close in spirit to the shaders people add to Minecraft: **Ambient occlusion** shades the corners of the rocks, the underside of ledges and where things meet the ground, and **Light rays** brings sunlight down from the surface, with the scenery casting shafts of shadow through it. Both come from the frame's depth buffer, at half size, before the HUD is drawn (the HUD stays clean); together they cost about 1 ms on a GTX 1650. Each is a slider in **F1 → Settings → Graphics**, and the looks leave them as they are. Not yet in split-screen co-op.

![Jellyfish Fields and SpongeBob's house, without (left) and with ambient occlusion and light rays (right)](docs/assets/screenshots/ambient-occlusion.jpg)

### Scary looks

![Six scary looks in Jellyfish Fields and SpongeBob's house: Nightmare, Haunted VHS, Ashen Fog, Blood Moon, Drowned and Night Vision](docs/assets/screenshots/scary-looks.jpg)

### Your own shaders

Write a GLSL fragment shader, drop it in the shaders folder (`~/.local/share/oceancrab/shaders`, on Windows `%LOCALAPPDATA%\OceanCrab\shaders`) and pick it in **F1 → Settings → Graphics → Custom shader**. It runs after the effects above. **Save the file and the game recompiles it while you play**; if it does not compile, the menu shows the error with its line number and the last good version stays on screen. Four *Param* sliders reach the shader as `oc.params`, and `u_previous` holds what it drew the frame before (for trails and echoes).

```glsl
void main() {
    vec3 c = texture(u_frame, v_uv).rgb;
    o_color = vec4(c.bgr, 1.0);   // swap red and blue
}
```

**Shadertoy code works as is** (`mainImage`, `iChannel0`, `iTime`, `iResolution`). The folder starts with four examples, `crt.frag`, `comic.frag`, `possessed.frag` and `underwater.frag`, and a README with everything a shader can use. Shaders are compiled with [glslang](https://github.com/KhronosGroup/glslang), built into the game: nothing else to install.

![Four example shaders: crt, comic, possessed and underwater (here edited while the game ran)](docs/assets/screenshots/user-shaders.jpg)

### ReShade shaders

The game draws with Vulkan, so the usual shader injectors work on top of it, with ReShade's whole library of effects (sharpening, bloom, film looks, CRT, glitches…). They apply to everything shown in the window, the F1 menu included, but not to photo mode's pictures.

- **Linux: [vkBasalt](https://github.com/DadSchoorse/vkBasalt)** (packaged as `vkbasalt` in most distributions). Write a `vkBasalt.conf` and start the AppImage with it on:
  ```ini
  # ~/.config/vkBasalt/vkBasalt.conf
  effects = cas:magicbloom
  magicbloom = /path/to/reshade-shaders/Shaders/MagicBloom.fx
  reshadeTexturePath = /path/to/reshade-shaders/Textures
  reshadeIncludePath = /path/to/reshade-shaders/Shaders
  casSharpness = 0.6
  toggleKey = Home
  ```
  ```sh
  ENABLE_VKBASALT=1 ./OceanCrab-x86_64.AppImage
  ```
  *Home* turns the effects on and off. Built in, with no `.fx` files: `cas` (sharpening), `fxaa`, `smaa`, `dls` and `lut`. The `.fx` files come from [reshade-shaders](https://github.com/crosire/reshade-shaders) (branches `slim` and `legacy`) or any other ReShade collection.

  ![vkBasalt over the game. Left: CAS, MagicBloom and FilmicPass. Right: Glitch.fx](docs/assets/screenshots/reshade-vkbasalt.jpg)
- **Windows: [ReShade](https://reshade.me)**. In its installer pick `engine\SpongeBobNative.exe` inside the Ocean Crab folder (not `OceanCrab.exe`, which is only the launcher) and choose **Vulkan**. Not tried yet: tell us how it goes.

**Developer tools** (F1 → Developer): fly through walls to explore the levels (**F6**), frame statistics, player and enemy inspectors, texture viewer, engine log and memory viewer.

## Co-op

**Same screen.** Turn on F1 → Co-op → *Local co-op*; player 2 joins at the next level load. With one gamepad, player 2 gets it and player 1 uses the keyboard; with two, the first one connected is player 1. The screen is split in two, each player with their own camera (right stick) and HUD; F1 → Co-op → *Camera* switches to one shared camera that keeps both in view. Both players move, fight and collect on their own, and platforms, lasers, electric arcs and other gadgets react to both (trampolines still only to player 1). Player 2 takes damage too: knocked out, they come back next to player 1 two seconds later, without costing a life. They also return to player 1 if left far behind. If a level event leaves a camera stuck, F1 → Co-op → *Reset camera* (**F10**) puts it back behind its player.

**Mini games together.** The game's own *Mini Games › Host a Game / Join a Game* (Check Please!, Collide & Conch-er and Incoming!!, up to four players) works: Ocean Crab stands in for the PSP's ad hoc wireless. In F1 → Co-op → *Mini games*:
- **Two players here** opens a second window for player 2, side by side with the first. Each window reads its own gamepad, even without the focus (with one gamepad, player 1 uses the keyboard). Player 2's window is silent and plays on a copy of your save.
- **Host online** gives a room code; the others type it and press *Join with code or address*. Up to four players; the host passes everyone's packets along.
- Then, in the game, the host picks *Host a Game* and the others *Join a Game*. Nothing restarts, and each player sees their own screen, as on separate PSPs.

**Online (story).** Both players share one world: enemies, pickups and progress are the same on both PCs. The host presses F1 → Co-op → *Host a game* and gets a six-letter room code; the guest types it and presses *Join* (both games restart). The two games then connect directly, with no port to open ([how](server/rooms/README.md)). Some networks (mobile data, some schools and offices) do not allow that: then join with the host's address instead, over a VPN such as Tailscale (UDP port 27450). The host is player 1 and the guest plays on a copy of the host's save, without touching its own. Both need the same version of Ocean Crab. Each player sees their own camera on the whole screen and turns it with the right stick; the host can pick one shared camera instead (F1 → Co-op → *Camera*, before hosting).

## How it works

```mermaid
flowchart LR
    A[Your decrypted<br/>EBOOT.ELF] --> B[psp_analyze<br/>find functions,<br/>jump tables, imports]
    B --> C[psp_recomp<br/>Allegrex MIPS → C++]
    C --> D[Generated units<br/>~20 × C++ files]
    D --> E[Native compiler<br/>GCC / Clang]
    R[PSPRecomp runtime<br/>memory · threads · HLE] --> E
    H[Host layer<br/>Vulkan · SDL2 · SAS] --> E
    E --> F[SpongeBobNative]
```

- **Static recompilation, not emulation.** The analyzer discovers about 118,000 functions in the full corpus, including jump-table targets and functions reached only through pointers. The code generator emits them as C++ functions registered at their guest addresses.
- **Indirect control flow.** Jump tables and function pointers resolve at run time through a dispatcher. Generated units chain directly to each other when it is safe.
- **HLE kernel.** PSP system calls (`sceKernel*`, `sceIo*`, `sceDisplay*`, `sceGe*`, `sceAudio*`, `sceCtrl*`, `sceUmd*`, …) are implemented natively by NID.
- **Native overrides.** Any guest function can be replaced with hand-written C++ via `Runtime::register_function`. This is how fixes, enhancements and, gradually, understood game code enter the port.
- **Understanding the game.** [`tools/symbolize`](tools/symbolize/README.md) names functions and classes from the binary alone (GCC RTTI, vtables, debug strings, Lua binding tables): 399 classes and over 3,000 functions so far. Crash dumps and the engine log print these names. The player, camera and enemy layouts live in [`profiles/spongebob/host/game/`](profiles/spongebob/host/game/), mapped by recording live play sessions.

Read more in [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md).

## Getting started

### Requirements

- CMake 3.20+, Ninja, and a C++20 compiler (GCC 12+ or Clang 15+)
- Vulkan headers and loader, SDL2, `glslangValidator`

<details>
<summary><b>Arch Linux</b></summary>

```bash
sudo pacman -S base-devel cmake ninja vulkan-devel glslang sdl2-compat spirv-tools
```
</details>

<details>
<summary><b>Debian / Ubuntu</b></summary>

```bash
sudo apt install build-essential cmake ninja-build glslang-tools spirv-tools \
    libvulkan-dev vulkan-tools libsdl2-dev
```
</details>

### 1. Prepare your game files

```
profiles/spongebob/original/
├── ULUS10478_EBOOT.ELF      ← your decrypted EBOOT
└── PSP_GAME/                ← extracted from your UMD image
    └── USRDIR/ …
```

### 2. Build the tools

```bash
git clone https://github.com/santiagoarce-rgb/OceanCrab.git
cd OceanCrab
cmake -S . -B out/crab -G Ninja -DCMAKE_BUILD_TYPE=Release -DPSPRECOMP_PROFILE=spongebob -DPSPRECOMP_NATIVE_CPU=ON
cmake --build out/crab -j"$(nproc)"
```

### 3. Generate the AOT corpus from your EBOOT

```bash
./out/crab/psp_recomp profiles/spongebob/original/ULUS10478_EBOOT.ELF \
    --auto profiles/spongebob/generated 0x08804000 0x4000
```

The corpus is about 56 MB of C++ in 20 units. It is derived from your game binary, so it is git-ignored and every user generates their own.

### 4. Build the game

```bash
cmake --build out/crab -j"$(nproc)"
```

The first build of the generated units takes a while (about 6 minutes on a 16-thread CPU: 160 units of 16 KB of guest code each). `PSPRECOMP_NATIVE_CPU=ON` tunes the build for your CPU; leave it off if you want to share the binary.

### 5. Play

```bash
PSPRECOMP_AUDIO=1 ./out/crab/profiles/spongebob/SpongeBobNative
```

| Variable | Purpose |
|---|---|
| `PSPRECOMP_AUDIO=1` | Enable audio output |

Press **F1** in game to open the [enhancements menu](#enhancements). **F11** toggles fullscreen. Closing the window quits cleanly.

Display, rendering and timing options live in [`profiles/spongebob/config/SpongeBobNative.ini`](profiles/spongebob/config/SpongeBobNative.ini) (copy it next to the executable as `SpongebobNative.ini`, or point `PSPRECOMP_CONFIG` at it). Every CMake option and environment variable, including the debugging ones, is documented in [`docs/ENVIRONMENT.md`](docs/ENVIRONMENT.md).

## Controls

| PSP | Keyboard / mouse | Gamepad |
|---|---|---|
| Stick | W A S D (Left Alt = walk) | Left stick |
| D-pad | Arrow keys | D-pad |
| ✕ (jump) | Space | A |
| □ (spin slap) | Shift | X |
| △ (spatula) | F or Enter | Y |
| ○ (water balloon) | Left mouse button | B |
| L (recenter camera) | H or middle mouse button | LB / LT |
| R (hold + stick: orbit camera) | Right mouse button | RB / RT |
| — (camera) | Mouse | Right stick |
| Start / Select | Esc / V | Start / Back |

Host keys: **F1** menu, **F5** / **F7** save / load position, **F6** fly, **F11** fullscreen, **J** moon jump, **F8** / **F9** player 2 to player 1 / player 1 to player 2, **F10** reset the co-op camera, **Tab** turbo.

## Roadmap

| Phase | | Goal |
|---|:---:|---|
| Bring-up | ✅ | Boot, scheduler, timers, file I/O, rendering, audio, input, **playable start to finish** |
| **1 · Correctness** | 🚧 | Done: VFPU translation, native Bink video and audio, real heap sizing, texture matrices, soft alpha, no workarounds. Left: audit the remaining unlowered VFPU sites, last texture glitches |
| 2 · Understanding | 🚧 | Done: automatic symbol map, Lua API of the level scripts (39 libraries), player/camera/enemy/boss structures. Left: level loader, AI, moving logic into native C++ overrides |
| 3 · Enhancements | 🚧 | Done: F1 menu, high-resolution rendering, MSAA, draw distance up to 64x, 60 FPS, keyboard remapping, character colors, right-stick camera, online updates, Discord Rich Presence. Left: texture packs (`mods/` folder), gamepad remapping with rumble and gyro, difficulty options, first-person mode, ultrawide, post-processing, Lua mods, randomizer |
| 4 · Co-op | 🚧 | In this order: **(a)** local co-op, two controllers on one screen; **(b)** online co-op with a shared world (progress, then enemies and bosses); **(c)** the original ad hoc multiplayer of the minigames. Done: local co-op in split screen (bosses, trampolines and level events left), online co-op with a shared world, room codes and a camera per player (bosses left) |
| 5 · Platforms | 🚧 | Done: a launcher that builds the game from your own disc image, for Linux (`packaging/appimage`) and Windows (`packaging/windows`). Left: macOS |

## Project layout

```
include/psprecomp/, src/     PSPRecomp framework (decoder, ELF, memory, runtime, analysis)
tools/                       psp_analyze, psp_recomp (code generator), dump_function, dump_image, Ghidra scripts
tools/symbolize/             Automatic symbolization and play-session analysis (phase 2)
profiles/spongebob/host/     Game profile: HLE, Vulkan GE renderer, SDL2, audio, F1 menu
profiles/spongebob/host/game/ Reverse-engineered game structures (player, camera, enemies)
profiles/spongebob/launcher/ Launcher: imports the disc, compiles the game, starts it
profiles/spongebob/config/   Runtime configuration
profiles/spongebob/analysis/ Function, seed and import reports and the symbol map for ULUS-10478
tests/                       Framework test suite
packaging/appimage/          AppImage build
packaging/windows/           Windows installer build (cross-compiled from Linux)
server/rooms/                Room server for online co-op codes (a Cloudflare Worker)
docs/                        Code guide, architecture, profile guide, configuration reference, file formats
```

New to the code? Start with [`docs/CODE_GUIDE.md`](docs/CODE_GUIDE.md): a plain-language tour of how the recompiled game runs, where each part lives, and how to add a feature.

## Contributing

Contributions are welcome, especially **auditing the remaining unlowered VFPU sites** in the generated corpus, CPU performance, the last rendering glitches, and reverse engineering game structures (phase 2). The debugging tools are listed in [`docs/ENVIRONMENT.md`](docs/ENVIRONMENT.md): frame profiler, texture skip/dump, object recording, and **input record/replay** (the game is deterministic, so a recorded play session replays exactly in a headless run, reaching any level). Read [`docs/CODE_GUIDE.md`](docs/CODE_GUIDE.md) and [`CONTRIBUTING.md`](CONTRIBUTING.md) first. It covers the commit style, the rule about never committing generated code or game data, and how to propose code generator changes.

General-purpose fixes to the framework are intended to go back upstream to PSPRecomp.

## Legal

Ocean Crab does **not** include any copyrighted game code, assets, ISOs or executables, and it contains no decryption code. You must own the game and prepare its files yourself. The generated AOT corpus is derived from your own executable and is never distributed.

*SpongeBob SquarePants* and all related properties are trademarks of their respective owners. This is an unofficial fan project made for preservation and education. It is not affiliated with or endorsed by the rights holders.

## Credits

Ocean Crab stands on the shoulders of:

- [**PSPRecomp**](https://github.com/jessicanataliagta/PSPRecomp): the recompilation framework
- [**lcs-recomp**](https://github.com/elmasas/lcs-recomp): Vulkan, SDL2 and SAS host layer
- [**Yakumo**](https://github.com/TeamGDB/Yakumo): reference for PSP static recompilation
- [**Dear ImGui**](https://github.com/ocornut/imgui): the F1 menu
- [**Ship of Harkinian**](https://github.com/HarbourMasters/Shipwright), [**Dusklight**](https://github.com/TwilitRealm/dusklight), Crests of Courage and Anchor: inspiration for the menu and the co-op design

See [`THIRD_PARTY.md`](THIRD_PARTY.md) for licenses.

## License

[MIT](LICENSE)
