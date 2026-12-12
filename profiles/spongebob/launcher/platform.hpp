#pragma once
// What the launcher needs from the operating system: platform_linux.cpp and
// platform_windows.cpp.

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace oceancrab {

// A running program; 0 = it could not start. It dies with the launcher.
using ProcessId = std::intptr_t;

constexpr int kProcessKilled = -9;  // exit code of a program the system stopped

// What it prints goes to the end of `log`.
ProcessId start_process(const std::vector<std::string> &command, const std::filesystem::path &log);
std::optional<int> poll_process(ProcessId process);  // the exit code, once it ended
int wait_process(ProcessId process);
void kill_process(ProcessId process);
// Outlives the launcher (an installer, the updated launcher). False if it did not start.
bool start_detached(const std::vector<std::string> &command);
// The desktop's browser.
bool open_url(const std::string &url);

// The desktop's own file dialog. Empty: the player chose nothing; "?": there is none.
// `patterns` looks like "*.iso *.ISO".
std::string choose_file(const std::string &title, const std::string &patterns);

// Sets it for the programs started from now on, unless the player already did.
void set_default_environment(const char *name, const char *value);

std::filesystem::path executable_path();
std::filesystem::path default_data_folder();  // empty = unknown
// Where PPSSPP leaves decrypted executables.
std::vector<std::filesystem::path> dump_folders();

std::string processor_identity();  // changes when -march=native would
std::uint64_t available_memory();  // bytes
bool on_path(const std::string &program);

}  // namespace oceancrab
