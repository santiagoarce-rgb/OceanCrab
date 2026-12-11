#pragma once
// The PSP Memory Stick: save data (sceUtilitySavedata*), the stick's presence
// (the insert callback and sceIoDevctl) and directory listing (sceIoDopen).
//
// Saves live outside the build tree, laid out like a real stick:
//   <stick>/PSP/SAVEDATA/<gameName><saveName>/<fileName>
// <stick> defaults to $XDG_DATA_HOME/oceancrab/memstick (on Windows,
// %LOCALAPPDATA%\OceanCrab\memstick). PSPRECOMP_MEMORY_STICK
// picks another folder, or "off" for a console with no stick. Scripted and
// replayed runs (PSPRECOMP_INPUT_*) have no stick unless they name one: a save
// would change what the recording sees, and a test must not touch real saves.

#include "psprecomp/runtime.hpp"

#include <filesystem>

namespace spongebob {

void savedata_install(psprecomp::Runtime &rt);

// Empty when no stick is inserted.
[[nodiscard]] const std::filesystem::path &memory_stick_root();

// Online co-op: the guest plays on a copy of the host's stick (empty = none).
void set_memory_stick_root(const std::filesystem::path &root);

}  // namespace spongebob
