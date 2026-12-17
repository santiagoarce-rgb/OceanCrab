#pragma once
// game.log: a copy of the console output in the data folder, so a player can
// send it after a crash.

#include <filesystem>
#include <string>
#include <string_view>

namespace spongebob {

struct SpongebobConfiguration;

void runtime_log_initialize(const SpongebobConfiguration &configuration);
void runtime_log_shutdown() noexcept;
[[nodiscard]] bool runtime_log_enabled() noexcept;
[[nodiscard]] std::filesystem::path runtime_log_path();
void runtime_log_line(std::string_view line);
void runtime_log_error(std::string_view category, std::string_view message);

}
