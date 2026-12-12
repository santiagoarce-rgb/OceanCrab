#include "update.hpp"

#include "platform.hpp"
#include "psprecomp/sha256.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <vector>

namespace oceancrab {
namespace {

namespace fs = std::filesystem;

#ifdef _WIN32
constexpr const char *kPackageName = "OceanCrab-Setup.exe";
constexpr const char *kCurl = "curl.exe";  // in System32 since Windows 10 1803
#else
constexpr const char *kPackageName = "OceanCrab-x86_64.AppImage";
constexpr const char *kCurl = "curl";
#endif

[[noreturn]] void fail(const std::string &message) { throw std::runtime_error(message); }

const char *test_url() {
    const char *url = std::getenv("OCEANCRAB_UPDATE_URL");
    return url != nullptr && *url != '\0' ? url : nullptr;
}

std::string release_url() {
    if (const char *url = test_url()) return url;
    return std::string("https://api.github.com/repos/") + OCEANCRAB_UPDATE_REPO + "/releases/latest";
}

// --- A small JSON reader: enough for GitHub's release object. ---------------

struct Json {
    enum class Type { Null, Bool, Number, String, Array, Object } type{Type::Null};
    std::string text;  // String, or a Number as written
    bool boolean{};
    std::vector<Json> items;
    std::vector<std::pair<std::string, Json>> fields;  // a map cannot hold its own (incomplete) type

    [[nodiscard]] const Json &operator[](const std::string &key) const {
        static const Json none;
        for (const auto &[name, value] : fields)
            if (name == key) return value;
        return none;
    }
};

class JsonReader {
public:
    explicit JsonReader(const std::string &text) : text_(text) {}

    Json document() {
        Json value = read();
        skip_space();
        if (at_ != text_.size()) bad();
        return value;
    }

private:
    [[noreturn]] void bad() { fail("The update server sent something unexpected."); }
    void skip_space() {
        while (at_ < text_.size() && std::isspace(static_cast<unsigned char>(text_[at_]))) ++at_;
    }
    char next() {
        if (at_ >= text_.size()) bad();
        return text_[at_++];
    }
    void expect(const char *word) {
        for (; *word != '\0'; ++word)
            if (next() != *word) bad();
    }

    Json read(int depth = 0) {
        if (depth > 64) bad();
        skip_space();
        Json value;
        const char c = next();
        if (c == '{') {
            value.type = Json::Type::Object;
            skip_space();
            if (at_ < text_.size() && text_[at_] == '}') { ++at_; return value; }
            for (;;) {
                skip_space();
                if (next() != '"') bad();
                std::string key = string_body();
                skip_space();
                if (next() != ':') bad();
                Json field = read(depth + 1);
                value.fields.emplace_back(std::move(key), std::move(field));
                skip_space();
                const char end = next();
                if (end == '}') return value;
                if (end != ',') bad();
            }
        }
        if (c == '[') {
            value.type = Json::Type::Array;
            skip_space();
            if (at_ < text_.size() && text_[at_] == ']') { ++at_; return value; }
            for (;;) {
                value.items.push_back(read(depth + 1));
                skip_space();
                const char end = next();
                if (end == ']') return value;
                if (end != ',') bad();
            }
        }
        if (c == '"') {
            value.type = Json::Type::String;
            value.text = string_body();
            return value;
        }
        if (c == 't') { expect("rue"); value.type = Json::Type::Bool; value.boolean = true; return value; }
        if (c == 'f') { expect("alse"); value.type = Json::Type::Bool; return value; }
        if (c == 'n') { expect("ull"); return value; }
        if (c == '-' || std::isdigit(static_cast<unsigned char>(c))) {
            value.type = Json::Type::Number;
            value.text = c;
            while (at_ < text_.size() && std::strchr("0123456789.eE+-", text_[at_]) != nullptr) value.text += text_[at_++];
            return value;
        }
        bad();
    }

    void append_utf8(std::string &out, std::uint32_t code) {
        if (code < 0x80u) {
            out += static_cast<char>(code);
        } else if (code < 0x800u) {
            out += static_cast<char>(0xC0u | (code >> 6u));
            out += static_cast<char>(0x80u | (code & 0x3Fu));
        } else if (code < 0x10000u) {
            out += static_cast<char>(0xE0u | (code >> 12u));
            out += static_cast<char>(0x80u | ((code >> 6u) & 0x3Fu));
            out += static_cast<char>(0x80u | (code & 0x3Fu));
        } else {
            out += static_cast<char>(0xF0u | (code >> 18u));
            out += static_cast<char>(0x80u | ((code >> 12u) & 0x3Fu));
            out += static_cast<char>(0x80u | ((code >> 6u) & 0x3Fu));
            out += static_cast<char>(0x80u | (code & 0x3Fu));
        }
    }

    std::uint32_t hex4() {
        std::uint32_t code = 0u;
        for (int i = 0; i < 4; ++i) {
            const char h = next();
            code <<= 4u;
            if (h >= '0' && h <= '9') code |= static_cast<std::uint32_t>(h - '0');
            else if (h >= 'a' && h <= 'f') code |= static_cast<std::uint32_t>(h - 'a' + 10);
            else if (h >= 'A' && h <= 'F') code |= static_cast<std::uint32_t>(h - 'A' + 10);
            else bad();
        }
        return code;
    }

    std::string string_body() {
        std::string out;
        for (;;) {
            const char c = next();
            if (c == '"') return out;
            if (c != '\\') { out += c; continue; }
            switch (next()) {
            case '"': out += '"'; break;
            case '\\': out += '\\'; break;
            case '/': out += '/'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'n': out += '\n'; break;
            case 'r': break;  // GitHub's notes come with \r\n
            case 't': out += '\t'; break;
            case 'u': {
                std::uint32_t code = hex4();
                if (code >= 0xD800u && code < 0xDC00u && at_ + 1 < text_.size() && text_[at_] == '\\' &&
                    text_[at_ + 1] == 'u') {
                    at_ += 2;
                    const std::uint32_t low = hex4();
                    code = 0x10000u + ((code - 0xD800u) << 10u) + (low - 0xDC00u);
                }
                append_utf8(out, code);
                break;
            }
            default: bad();
            }
        }
    }

    const std::string &text_;
    std::size_t at_{};
};

// --- curl -------------------------------------------------------------------

std::string read_file(const fs::path &path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

// Runs curl into `out`; `expected` bytes (0 = unknown) drive the progress bar.
// curl prints to its standard output, which the launcher opens itself: curl.exe
// gets its arguments in the system's code page, and would mangle a user folder
// with an accent (C:\Users\José) passed as --output.
void curl(std::vector<std::string> arguments, const fs::path &out, std::uint64_t expected, Progress &progress) {
    std::error_code ignored;
    fs::remove(out, ignored);  // start_process appends
    std::vector<std::string> command{kCurl, "--fail", "--location", "--silent", "--connect-timeout", "15",
                                     "--user-agent", "OceanCrab-updater"};
    // The real server only over HTTPS, redirects included. Tests may use file://.
    if (test_url() == nullptr) command.insert(command.end(), {"--proto", "=https", "--proto-redir", "=https"});
    command.insert(command.end(), arguments.begin(), arguments.end());
    const ProcessId process = start_process(command, out);
    if (process == 0)
        fail("Could not run curl, which looks for updates. Download the new version from the release page.");
    for (;;) {
        if (const auto code = poll_process(process)) {
            if (*code == 0) return;
            fs::remove(out, ignored);
            if (*code == 127)
                fail("curl is not installed, and it is needed to look for updates. "
                     "Download the new version from the release page.");
            if (*code == 6 || *code == 7 || *code == 28) fail("Could not reach GitHub. Check your internet connection.");
            if (*code == 22) fail("GitHub did not answer with the release (it allows 60 checks an hour). Try again later.");
            fail("The download failed (curl error " + std::to_string(*code) + ").");
        }
        if (progress.cancel) {
            kill_process(process);
            fs::remove(out, ignored);
            fail("Cancelled.");
        }
        if (expected != 0u) {
            const auto size = fs::file_size(out, ignored);
            if (!ignored) progress.fraction = std::min(1.f, static_cast<float>(size) / static_cast<float>(expected));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
}

std::vector<int> version_numbers(std::string version) {
    if (!version.empty() && (version[0] == 'v' || version[0] == 'V')) version.erase(0, 1);
    std::vector<int> numbers;
    std::istringstream parts(version);
    for (std::string part; std::getline(parts, part, '.');) numbers.push_back(std::atoi(part.c_str()));
    while (numbers.size() < 3u) numbers.push_back(0);
    return numbers;
}

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return std::tolower(c); });
    return text;
}

fs::path running_appimage() {
    const char *image = std::getenv("APPIMAGE");
    return image != nullptr && *image != '\0' ? fs::path(image) : fs::path{};
}

}  // namespace

bool updates_enabled() { return std::string(OCEANCRAB_UPDATE_REPO) != "off" || test_url() != nullptr; }

UpdateKind update_kind() {
#ifdef _WIN32
    return UpdateKind::Installer;
#else
    return running_appimage().empty() ? UpdateKind::Page : UpdateKind::AppImage;
#endif
}

Release latest_release(const Locations &where, Progress &progress) {
    progress.say("Looking for updates...");
    fs::create_directories(where.data);
    const fs::path answer = where.data / "update-release.json";
    curl({"--max-time", "30", "--header", "Accept: application/vnd.github+json", release_url()}, answer, 0u, progress);
    const std::string text = read_file(answer);
    std::error_code ignored;
    fs::remove(answer, ignored);
    const Json release = JsonReader(text).document();
    Release found;
    found.version = release["tag_name"].text;
    if (!found.version.empty() && (found.version[0] == 'v' || found.version[0] == 'V')) found.version.erase(0, 1);
    if (found.version.empty()) fail("The update server sent something unexpected.");
    found.notes = release["body"].text;
    found.page = release["html_url"].text;
    for (const Json &asset : release["assets"].items) {
        if (asset["name"].text != kPackageName) continue;
        const std::string digest = lower(asset["digest"].text);
        if (!digest.starts_with("sha256:")) continue;  // nothing to check it against: not offered
        found.package_url = asset["browser_download_url"].text;
        found.package_size = std::strtoull(asset["size"].text.c_str(), nullptr, 10);
        found.package_sha256 = digest.substr(7);
    }
    return found;
}

bool is_newer(const std::string &version) { return version_numbers(version) > version_numbers(OCEANCRAB_VERSION); }

fs::path download_update(const Release &release, Progress &progress) {
    if (release.package_url.empty()) fail("This release has no package for this system. Download it from its page.");
    fs::path package;
    if (update_kind() == UpdateKind::AppImage) {
        // Next to the running one: renaming within a folder replaces it in one step.
        const fs::path image = running_appimage();
        package = image.parent_path() / ("." + image.filename().string() + ".update");
    } else {
        package = fs::temp_directory_path() / ("OceanCrab-Setup-" + release.version + ".exe");
    }
    if (std::ofstream probe(package); !probe)
        fail("Cannot write in " + package.parent_path().string() +
             ". Move Ocean Crab to a folder of yours, or download the update from its page.");
    progress.say("Downloading Ocean Crab " + release.version + "...");
    progress.fraction = 0.f;
    curl({release.package_url}, package, release.package_size, progress);
    progress.say("Checking the download...");
    const std::string sum = lower(psprecomp::sha256_file(package));
    std::error_code ignored;
    if ((release.package_size != 0u && fs::file_size(package, ignored) != release.package_size) ||
        sum != release.package_sha256) {
        fs::remove(package, ignored);
        fail("The download is damaged (its SHA-256 does not match GitHub's). Try again.");
    }
    progress.fraction = 1.f;
    return package;
}

void install_update(const fs::path &package) {
    if (update_kind() != UpdateKind::AppImage) return;
    const fs::path image = running_appimage();
    std::error_code error;
    fs::permissions(package,
                    fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec | fs::perms::others_read |
                        fs::perms::others_exec,
                    error);
    // The running launcher keeps the old file open: replacing it is safe.
    if (!error) fs::rename(package, image, error);
    if (error) {
        fs::remove(package, error);
        fail("Could not replace " + image.string() + ": " + error.message());
    }
}

void start_updated(const fs::path &package) {
    const fs::path program = update_kind() == UpdateKind::AppImage ? running_appimage() : package;
    if (!start_detached({program.string()}))
        fail("Could not start " + program.string() + ". Start it yourself.");
}

bool check_updates_at_start(const Locations &where) {
    std::ifstream in(where.data / "launcher.ini");
    for (std::string line; std::getline(in, line);)
        if (line.starts_with("CheckForUpdates")) return line.find("true") != std::string::npos;
    return false;
}

void set_check_updates_at_start(const Locations &where, bool check) {
    std::error_code ignored;
    fs::create_directories(where.data, ignored);
    std::ofstream(where.data / "launcher.ini", std::ios::trunc)
        << "; Ocean Crab's launcher\nCheckForUpdates = " << (check ? "true" : "false") << "\n";
}

}  // namespace oceancrab
