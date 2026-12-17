# A guided tour of Ocean Crab's code

This guide is for people who want to read or change Ocean Crab's code. It does
not assume you know anything about recompilation or the PSP. It explains the
ideas in plain words, then shows where each part of the game lives.

If you only want to build and play, the [README](../README.md) is enough.
[`ARCHITECTURE.md`](ARCHITECTURE.md) and [`PROFILE_GUIDE.md`](PROFILE_GUIDE.md)
describe the framework underneath in more formal terms.

---

## 1. The big idea in five sentences

1. A PSP game is a program for the PSP's processor (a MIPS CPU called
   *Allegrex*). Your computer cannot run it directly.
2. An emulator such as PPSSPP reads those instructions one by one *while you
   play* and imitates them.
3. Ocean Crab translates every instruction to C++ *once, before you play*. The
   tool that does it is `psp_recomp`, and its output is a large folder of C++
   files called the **generated corpus**. This is *static recompilation*.
4. The translated game still believes it runs on a PSP: it calls PSP system
   functions to open files, draw, play sound and read buttons. Ocean Crab
   answers those calls itself. This is **HLE** (high-level emulation).
5. Because the game is now ordinary C++ on your computer, we can add things the
   PSP never had: widescreen, 60 fps, online co-op, mods.

```
   the game's EBOOT (MIPS code)
             │  psp_recomp (tools/codegen_main.cpp), run once
             ▼
   profiles/spongebob/generated/*.cpp   (the game, now C++)
             │  compiled together with
             ▼
   the framework (src/, include/)  +  the SpongeBob profile (profiles/spongebob/host/)
             │
             ▼
   SpongeBobNative   (the game you play)
```

The generated corpus is derived from the game, which is copyrighted, so it is
**never committed**. Each player makes their own from their own copy of the
game (the launcher does it for them).

---

## 2. Words you will see everywhere

| Word | Meaning |
|---|---|
| **guest** | The PSP side: the game's code, its memory, its addresses (`0x08A82488`). |
| **host** | Your computer's side: our C++, SDL, Vulkan, files on disk. |
| **guest memory** | The PSP's RAM, imitated as one big byte array. The game's objects live there; we read and write them with `mem.load32(address)` / `mem.store32(address, value)`. |
| **HLE function** | Our C++ version of a PSP system call (for example `sceCtrlReadBufferPositive`, which reads the buttons). Registered with `rt.register_hle(library, nid, function)`. |
| **NID** | The 32-bit number the PSP uses to name a system function instead of a string. |
| **hook / override** | Our C++ standing in for one of *the game's own* functions, at its guest address: `rt.register_function(address, function, name)`. When a hook returns it must set `ctx.pc = ctx.gpr[31]` (jump back to the caller), or it runs again forever. |
| **GE** | The PSP's *Graphics Engine*. The game sends it *display lists* (lists of drawing commands). `ge_renderer.cpp` reads those lists and `ge_gpu_backend_vulkan.cpp` draws them with Vulkan. |
| **SAS** | The PSP's sound mixer library. `spongebob_sas.cpp` plays the game's sounds with it. |
| **VAG** | The PSP's compressed sound format (ADPCM). |
| **vtable** | Each C++ class in the game has a table of function pointers at a fixed address. We recognize a game object by the vtable address in its first word (`kSpongeBobEntVtable`). |
| **tick** | Something we run once per game frame. |
| **lockstep** | How online co-op works: both computers run the same game and only exchange button presses (see section 6). |
| **phase 2 / symbols** | The work of giving names to the game's functions and structures. The names live in `profiles/spongebob/analysis/symbols/`. |

---

## 3. Where things are

```
include/psprecomp/, src/   the framework: decoder, ELF loader, guest memory, runtime (any PSP game)
tools/                     psp_recomp (the code generator) and analysis tools
profiles/spongebob/
  host/                    everything specific to SpongeBob (start here)
    game/                  the game's own structures: player, enemies, camera
    vulkan/                shaders (GLSL)
  launcher/                the OceanCrab launcher: setup, museum, history, viewers
  analysis/                reports and symbols about the EBOOT
  generated/               the generated corpus (ignored by git)
packaging/                 AppImage and Windows installer scripts
server/rooms/              the room-code server for online co-op (Cloudflare Worker)
docs/                      this guide and the file format notes (docs/formats/)
NOTES.md                   the development log (in Spanish): every finding, in order
```

### Inside `profiles/spongebob/host/`

The files group into a few families. Every header starts with a comment that
says what it is for.

**Starting and running the game**

| File | What it does |
|---|---|
| `main.cpp` | `main()`: reads settings, loads the EBOOT, installs the profile, runs. |
| `spongebob_profile.cpp` | The heart of the profile: the HLE functions (threads, files, memory, display, audio, GE) and the per-frame hook. Long, but split into `register_*_hle` functions by PSP library. |
| `spongebob_render_config.*` | The settings (`SpongebobNative.ini`): one struct per `[Section]`. |
| `spongebob_savedata.cpp` | The memory stick (saving and loading). |
| `spongebob_pkg.cpp` | Reads the game's `.pkg` archives. |

**Picture and sound**

| File | What it does |
|---|---|
| `ge_renderer.*` | Reads the GE display lists, decodes vertices and textures. |
| `ge_gpu_backend.hpp`, `ge_gpu_backend_vulkan.cpp` | Draws with Vulkan; post-processing, split screen, depth effects. |
| `display_window*.{hpp,cpp}` | The SDL window, keyboard, mouse, gamepads. |
| `spongebob_sas.cpp`, `spongebob_audio_*` | Sound: the SAS mixer and the audio output. |
| `spongebob_post_process.*`, `spongebob_accessibility.*`, `spongebob_user_shader.*` | Visual effects, colorblind filters, your own shaders. |
| `spongebob_texture_pack.*`, `spongebob_texture_inspector.*` | Texture packs and the texture debugger. |

**Features added on top of the game**

| File | Feature |
|---|---|
| `spongebob_menu.cpp`, `spongebob_menu_tools.cpp` | The F1 menu (Dear ImGui). |
| `spongebob_cheats.*` | Cheats, and the per-frame tick of the modules below. |
| `spongebob_difficulty.*`, `spongebob_speedrun.*`, `spongebob_achievements.*` | Difficulty, speedrun timer, achievements. |
| `spongebob_gamepad.*`, `spongebob_keymap.*`, `spongebob_camera_stick.*`, `spongebob_mouse.hpp` | Controls. |
| `spongebob_subtitles.*` | Subtitles from the player's own text files. |
| `spongebob_coop.*`, `spongebob_puppet.*`, `spongebob_shared_world.*`, `spongebob_rooms.*` | Co-op: player 2, split screen, online play, room codes. |
| `spongebob_adhoc.*` | The mini games' wireless multiplayer, carried over the internet. |
| `spongebob_cut_levels.*`, `spongebob_level.*` | Cut levels, level select, checkpoints. |
| `spongebob_photo.*`, `spongebob_fly.*`, `spongebob_appearance.*`, `spongebob_music.*`, `spongebob_discord.*` | Photo mode, fly mode, character colors, level music, Discord. |

**Understanding the game**

| File | What it does |
|---|---|
| `game/spongebob_player.hpp` | The player object's layout (`CSpongeBobEnt`): position, health, speed. Each offset says how sure we are. |
| `game/spongebob_enemy.hpp`, `game/spongebob_camera.hpp` | Enemies and the camera. |
| `spongebob_world.*` | Finds live objects: the player, enemies, the current level's name. |
| `spongebob_guest_call.hpp` | Calls one of the game's functions from our C++. |
| `spongebob_symbols.*` | Prints function names in crash reports. |

---

## 4. The life of one frame

The game runs as several PSP threads. One of them draws, and once per frame it
waits for the screen's vertical blank (`sceDisplayWaitVblank`). Our HLE for that
call is where most of our own work happens. It lives in `register_display_hle`
in `spongebob_profile.cpp`:

```
game code runs (generated C++)
   │   ...sends GE display lists → ge_renderer.cpp → Vulkan draw calls
   │   ...plays sounds          → spongebob_sas.cpp → audio output
   ▼
game calls sceDisplayWaitVblank  ──►  our wait_vblank hook:
                                       1. pause / frame advance (F1 › Game)
                                       2. world_tick        (find player, enemies, level)
                                       3. coop_tick          (online inputs, player 2)
                                       4. cheats_tick        (cheats, difficulty, speedrun,
                                                              achievements, rumble)
                                       5. adhoc_tick, puppet_tick, shared_world_tick ...
                                       6. wait until it is time for the next frame
                                       7. spongebob_profile_tick → present the frame
   ▲                                       (the F1 menu is drawn on top here)
   └────────────── the game continues with the next frame
```

Buttons are read the same way: when the game calls `sceCtrlReadBuffer*`, our HLE
asks the window (`display_window_sdl.cpp`) for the keyboard and gamepad state,
turns it into PSP buttons, and writes them where the game expects them. Which
player gets the keyboard and which gamepad is decided by `pad_for_player` and
`keyboard_is_player2` there (F1 › Settings › Controls › Devices).

Settings change while the game runs: the menu writes the new value into the
configuration, and right after each frame is shown `spongebob_profile_tick`
calls `ge_gpu_backend_apply_live_settings()`, which rebuilds the Vulkan render
targets when the resolution, screen shape or antialiasing changed. To restart
the whole game (F1 › Game › Restart) the VBlank hook stops the run and
`main.cpp` launches the program again.

---

## 5. Recipe: adding a feature

Most features follow the same five steps. `spongebob_difficulty.*` is a small,
complete example to copy.

1. **A setting.** Add a struct to `spongebob_render_config.hpp` (for example
   `DifficultyConfiguration`) and a field for it in `SpongebobConfiguration`.
2. **Read it from the `.ini`.** Write `apply_<feature>_key(settings, key, value)`
   in your module and call it from the section parser in
   `spongebob_render_config.cpp` (search for `apply_difficulty_key`).
3. **A menu.** Write `<feature>_menu()` with Dear ImGui and call it from the
   right panel in `spongebob_menu.cpp`. When the player changes something, save
   that one key with `save_spongebob_setting("Section", "Key", value)`.
4. **A tick, if it must run every frame.** Write `<feature>_tick(...)` and call it
   from `cheats_tick` in `spongebob_cheats.cpp` (or from the VBlank hook if it
   has nothing to do with the players).
5. **Add the `.cpp`** to `profiles/spongebob/CMakeLists.txt`, write a line in
   `CHANGELOG.md` under *Unreleased*, and note what you found in `NOTES.md`.

### Reading the game's memory

```cpp
namespace g = spongebob::game;
const std::uint32_t player = g::find_player(mem);            // 0 if there is none
const std::uint32_t controller = mem.load32(player + g::player::kController);
const std::uint32_t health = mem.load32(controller + g::controller::kHealth);  // 4 = full
```

Floats are stored as their 32 bits: copy them with `std::memcpy` (see the
`f32` helper in `spongebob_cheats.cpp`). Always check that a pointer is not 0
before following it: objects come and go when levels load.

**Name your numbers.** An offset such as `0x80` means nothing to the next
reader. Put it in `game/*.hpp` with a name, a comment saying what it is and how
sure we are ("confirmed" = seen working in game, "likely" = consistent but not
tested alone), and where it was found.

---

## 6. The one rule of online co-op

Online co-op is *lockstep*: both computers run the whole game from the start
and only send each other their button presses. As long as both games receive
the same buttons on the same frame, they stay identical.

So **nothing that belongs to one computer may change the game's memory**: not a
setting, not a cheat, not the clock. If a feature writes to guest memory, it
must either:

- be off online (`if (coop_online()) return;`, as difficulty does), or
- travel with the player's controls so both computers apply it on the same
  frame (as cheats do, in `PlayerCheats`), bumping `kProtocol` in
  `spongebob_coop.cpp` when the message changes.

Features that only *read* memory (speedrun timer, achievements, Discord,
subtitles) or only change the picture (filters, texture packs, photo mode) are
always safe.

---

## 7. Finding your way when something breaks

| Want to... | Use |
|---|---|
| See the game's own debug messages | `PSPRECOMP_GAME_LOG=1` |
| Test without opening a window | `SDL_VIDEODRIVER=offscreen` |
| Run faster than real time | `PSPRECOMP_NO_FRAME_PACING=1` |
| Repeat a play session exactly | `PSPRECOMP_INPUT_RECORD=<file>`, then `PSPRECOMP_INPUT_REPLAY=<file>` (the game is deterministic) |
| Save a frame as an image | `PSPRECOMP_DUMP_FRAME=<folder>` with `PSPRECOMP_DUMP_FRAME_AT=<n>` |
| Know where time goes | `PSPRECOMP_FRAME_PROFILE=1` |
| Find who writes an address | `PSPRECOMP_WATCH_WRITE=<address>` |

The full list of variables, with what each one does, is in
[`CLAUDE.md`](../CLAUDE.md) (in Spanish) and in `grep -rn 'getenv("PSPRECOMP_'`.

---

## 8. Things to know before changing the framework

- **The code generator** (`tools/codegen_main.cpp`, `src/program_analysis.cpp`,
  `src/decoder.cpp`) affects every generated file. A change there means
  regenerating the corpus and rebuilding it (about an hour). Describe the change
  in an issue first (see [`CONTRIBUTING.md`](../CONTRIBUTING.md)).
- **Prefer the profile.** A fix that only matters for SpongeBob belongs in
  `profiles/spongebob/host/`, not in `src/`.
- **Workarounds are debt.** A hook that fakes a result to get past a problem
  should say so in a comment, so someone can find the real cause later.
