#pragma once
// Online updates: asks GitHub for the latest release, downloads this system's
// package with the system's curl (HTTPS without a TLS library of our own),
// checks its SHA-256 against the one GitHub publishes and puts it in place.
//   Linux:   replaces the AppImage that is running ($APPIMAGE) and starts it again.
//   Windows: starts OceanCrab-Setup.exe; the launcher then quits.
//   Elsewhere (a build from source): only points to the release page.
// Nothing is looked up unless the player asks, or turns on the check at start.
// OCEANCRAB_UPDATE_URL=<url> replaces the release's address (tests: a file:// JSON).

#include "setup.hpp"

#include <cstdint>
#include <filesystem>
#include <string>

namespace oceancrab {

struct Release {
    std::string version;  // "0.13.0"
    std::string notes;    // Markdown, as written on GitHub
    std::string page;     // the release's web page
    std::string package_url;  // empty: nothing to install on this system
    std::uint64_t package_size{};
    std::string package_sha256;
};

enum class UpdateKind { AppImage, Installer, Page };
UpdateKind update_kind();
bool updates_enabled();  // false when built with OCEANCRAB_UPDATE_REPO=off

// These throw std::runtime_error with a message for the player.
Release latest_release(const Locations &where, Progress &progress);
bool is_newer(const std::string &version);  // than this build
// Downloads and checks the package; returns where it is.
std::filesystem::path download_update(const Release &release, Progress &progress);
// AppImage: puts it in place of the running one. Installer: nothing to do yet.
void install_update(const std::filesystem::path &package);
// Starts the new version (AppImage) or the installer. The caller then quits.
void start_updated(const std::filesystem::path &package);

// The launcher's own settings, <data>/launcher.ini.
bool check_updates_at_start(const Locations &where);
void set_check_updates_at_start(const Locations &where, bool check);

}  // namespace oceancrab
