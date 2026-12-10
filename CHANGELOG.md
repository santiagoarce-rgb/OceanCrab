# Changelog

## 0.10.0 — first release

SpongeBob's Truth or Square (PSP, `ULUS-10478`) running natively on Linux, playable from New Game to the credits.

This release is **source code only**. A built game contains code translated from the original executable, so it cannot be shared: follow [Getting started](README.md#getting-started) to build it from your own copy.

### The game
- All levels, bosses, minigames, cutscenes and credits, with music, effects and movie audio.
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
- **Progress is not saved.** Closing the game loses it.
- Local co-op: bosses and level events (checkpoints, pits) only react to player 1, and the camera tilts too much when player 2 runs far ahead.
- Not tested in co-op: bosses, minigames and cutscenes.
- Linux only.
