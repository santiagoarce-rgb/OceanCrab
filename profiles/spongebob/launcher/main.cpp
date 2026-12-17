// OceanCrab: the launcher's window, and the same steps from a terminal:
//   OceanCrab [--disc <iso>] [--eboot <decrypted EBOOT>] [--build] [--play]

#include "archive.hpp"
#include "texts.hpp"
#include "collection.hpp"
#include "unused.hpp"
#include "extract.hpp"
#include "media.hpp"
#include "models.hpp"
#include "export.hpp"
#include "history.hpp"
#include "platform.hpp"
#include "setup.hpp"
#include "update.hpp"

#include <SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl2.h>
#include <imgui_impl_sdlrenderer2.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <atomic>
#include <future>
#include <random>
#include <iostream>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <thread>

namespace {

namespace fs = std::filesystem;
using namespace oceancrab;

// Work off the window's thread, one job at a time.
class Worker {
public:
    ~Worker() {
        progress.cancel = true;
        if (thread_.joinable()) thread_.join();
    }
    void run(std::function<void(Progress &)> job) {
        if (busy_) return;
        if (thread_.joinable()) thread_.join();
        error.clear();
        progress.cancel = false;
        progress.fraction = 0.f;
        progress.say("");
        busy_ = true;
        thread_ = std::thread([this, job = std::move(job)] {
            try {
                job(progress);
            } catch (const std::exception &e) {
                error = e.what();
            }
            busy_ = false;
        });
    }
    [[nodiscard]] bool busy() const { return busy_; }

    Progress progress;
    std::string error;  // read only when not busy

private:
    std::atomic<bool> busy_{false};
    std::thread thread_;
};

int terminal(const Locations &where, int argc, char **argv) {
    Progress progress;
    const auto watch = [&](const std::function<void()> &job) {
        auto done = std::async(std::launch::async, job);
        std::string last;
        while (done.wait_for(std::chrono::milliseconds(500)) != std::future_status::ready)
            if (const std::string text = progress.text(); text != last) std::cout << (last = text) << std::endl;
        done.get();
    };
    try {
        for (int i = 1; i < argc; ++i) {
            const std::string option = argv[i];
            const bool has_value = i + 1 < argc;
            if (option == "--disc" && has_value) {
                const fs::path iso = argv[++i];
                watch([&] { import_disc(where, iso, progress); });
            } else if (option == "--eboot" && has_value) {
                import_executable(where, argv[++i]);
            } else if (option == "--build") {
                if (what_is_missing(where) == Need::Disc) throw std::runtime_error("Give the disc first: --disc <iso>");
                if (what_is_missing(where) == Need::Executable && !find_executable(where))
                    throw std::runtime_error("Give the decrypted EBOOT first: --eboot <file>");
                if (what_is_missing(where) == Need::Build) watch([&] { build_game(where, progress); });
            } else if (option == "--check-update" || option == "--update") {
                Release release;
                watch([&] { release = latest_release(where, progress); });
                if (!is_newer(release.version)) {
                    std::cout << "Ocean Crab " << OCEANCRAB_VERSION << " is the latest version." << std::endl;
                } else if (option == "--check-update" || update_kind() == UpdateKind::Page) {
                    std::cout << "Ocean Crab " << release.version << " is available: " << release.page << std::endl;
                } else {
                    std::filesystem::path package;
                    watch([&] { package = download_update(release, progress); });
                    install_update(package);
                    if (update_kind() == UpdateKind::Installer) start_updated(package);
                    std::cout << "Updated to Ocean Crab " << release.version
                              << (update_kind() == UpdateKind::Installer ? ": follow the installer." : ".") << std::endl;
                }
            } else if (option == "--extract" && has_value) {
                const fs::path out = argv[++i];
                ExtractWhat what;
                for (; i + 1 < argc && std::string(argv[i + 1]).starts_with("--") &&
                       (std::string(argv[i + 1]) == "--models" || std::string(argv[i + 1]) == "--levels" || std::string(argv[i + 1]) == "--raw");
                     ++i) {
                    const std::string flag = argv[i + 1];
                    what.models |= flag == "--models";
                    what.levels |= flag == "--levels";
                    what.raw |= flag == "--raw";
                }
                if (!fs::is_directory(where.game() / "PSP_GAME" / "USRDIR")) throw std::runtime_error("Give the disc first: --disc <iso>");
                watch([&] { extract_everything(where.game() / "PSP_GAME", where.eboot(), out, what, progress); });
                std::cout << progress.text() << std::endl;
            } else if (option == "--play") {
                if (what_is_missing(where) != Need::Nothing) throw std::runtime_error("The game is not ready: --build");
                if (!play(where)) throw std::runtime_error("The game stopped: " + (where.data / "game.log").string());
            } else {
                std::cerr << "OceanCrab [--disc <iso>] [--eboot <decrypted EBOOT>] [--build] [--play]\n"
                             "          [--check-update] [--update]\n"
                             "          [--extract <folder> [--models] [--levels] [--raw]]\n";
                return option == "--help" ? 0 : 2;
            }
        }
        std::cout << "Done." << std::endl;
    } catch (const std::exception &e) {
        std::cerr << e.what() << "\n";
        return 1;
    }
    return 0;
}

#ifdef __linux__
fs::path program_path() {
    const char *image = std::getenv("APPIMAGE");
    return image != nullptr ? fs::path(image) : executable_path();
}

std::string shell_quoted(const std::string &text) {
    std::string quoted = "'";
    for (const char c : text) {
        if (c == '\'') quoted += "'\\''";
        else quoted += c;
    }
    return quoted + "'";
}
#endif

// Null (the first font) when the font file is missing.
ImFont *title_font = nullptr;
ImFont *step_font = nullptr;
ImFont *reading_font = nullptr;  // the History page

void style(float scale, const fs::path &font) {
    ImGuiIO &io = ImGui::GetIO();
    if (fs::exists(font)) {
        // Latin-1 and the punctuation the game's text and these pages use (… ™ “ ” – ’ ›).
        static const ImWchar ranges[] = {0x0020, 0x00FF, 0x2010, 0x203A, 0x2122, 0x2122, 0};
        io.Fonts->AddFontFromFileTTF(font.string().c_str(), std::floor(18.f * scale), nullptr, ranges);
        title_font = io.Fonts->AddFontFromFileTTF(font.string().c_str(), std::floor(44.f * scale));
        step_font = io.Fonts->AddFontFromFileTTF(font.string().c_str(), std::floor(24.f * scale));
        reading_font = io.Fonts->AddFontFromFileTTF(font.string().c_str(), std::floor(20.f * scale), nullptr, ranges);
    }
    ImGui::StyleColorsDark();
    ImGuiStyle &s = ImGui::GetStyle();
    s.WindowPadding = {40, 32};
    s.FramePadding = {18, 10};
    s.ItemSpacing = {12, 12};
    s.FrameRounding = 8;
    s.ScaleAllSizes(scale);
    const ImVec4 red{0.80f, 0.24f, 0.17f, 1.f};
    s.Colors[ImGuiCol_WindowBg] = {0.04f, 0.10f, 0.16f, 1.f};
    s.Colors[ImGuiCol_PopupBg] = {0.04f, 0.10f, 0.16f, 0.96f};
    s.Colors[ImGuiCol_FrameBg] = {0.09f, 0.19f, 0.27f, 1.f};
    s.Colors[ImGuiCol_PlotHistogram] = red;
    s.Colors[ImGuiCol_Button] = red;
    s.Colors[ImGuiCol_ButtonHovered] = {0.90f, 0.33f, 0.24f, 1.f};
    s.Colors[ImGuiCol_ButtonActive] = {0.66f, 0.18f, 0.12f, 1.f};
    s.Colors[ImGuiCol_NavCursor] = {1.f, 0.85f, 0.4f, 1.f};
    s.Colors[ImGuiCol_TextDisabled] = {0.55f, 0.66f, 0.74f, 1.f};
}

class Window {
public:
    explicit Window(const Locations &where) : where_(where), need_(what_is_missing(where)) {}
    int run();

private:
    bool open();
    void close();
    void frame();
    void step(const char *title);
    void terminal_help(const char *arguments);
    // Step by step: the decrypted EBOOT with PPSSPP.
    void eboot_help();
    void browse(const char *title, const char *pattern);
    void accept(const fs::path &file);
    void refresh();
    void check_for_updates();
    void updates();
    void whats_new();
    // The disc's XMB look (media.hpp) and the movie player.
    void load_media();
    void media_frame();
    void background();
    void header();
    void movies_list();
    void movie_player();
    void play_movie(const MovieFile &movie);
    void stop_movie();
    void stop_background_movie();
    // The History page (history.hpp): the game's story, in chapters.
    void history_page();
    void history_paragraph(const char *text, float width);
    bool history_open_{};
    int history_goto_{-1};
    int history_goto_frames_{};
    int history_chapter_{};
    // The sound test and the texture gallery (archive.hpp).
    void sound_page();
    void play_sound(const SoundEntry &entry);
    void stop_sound();
    void texture_page();
    void show_texture(const TextureEntry &entry, std::size_t package = 0u);
    SDL_Texture *thumbnail(const TextureEntry &entry);
    void drop_thumbnails();
    // "Save all": a job of its own; the note says where they went.
    template <typename Save> void save_all(std::size_t count, fs::path folder, Save save);
    void archive_note();
    // The text browser (texts.hpp) and the museum page that leads to every page about the game.
    void text_page();
    void text_lines_tab();
    void text_scripts_tab();
    void rich_text(const std::string &text);
    bool sprite_icon(const std::string &sheet, int index, SDL_Texture *&texture, ImVec2 &uv0, ImVec2 &uv1);
    void museum_page();
    // Unused (unused.hpp).
    void unused_page();
    void unused_levels_tab();
    void unused_sounds_tab();
    void unused_textures_tab();
    void unused_leftovers_tab();
    std::unique_ptr<UnusedLibrary> unused_;
    int unused_tab_{}, leftover_kind_{1};
    bool unused_tab_once_{};
    char leftover_filter_[64]{};
    std::string pending_level_;  // a level to show once the model viewer has read the disc
    // Your collection (collection.hpp): the player's own scans.
    void collection_page();
    void open_collection_item(int index);
    void drop_collection_textures();
    std::unique_ptr<Collection> collection_;
    std::map<std::string, SDL_Texture *> collection_thumbs_;
    SDL_Texture *collection_view_{};
    fs::path collection_view_of_;
    int collection_at_{-1};
    float collection_zoom_{1.f};
    ImVec2 collection_pan_{};
    std::future<std::pair<fs::path, std::optional<Image>>> collection_job_;
    std::unique_ptr<TextLibrary> texts_;
    bool texts_open_{}, museum_open_{}, unused_open_{}, scans_open_{};
    char text_filter_[96]{};
    int text_file_{-1}, text_language_{}, text_script_{-1};
    bool text_voiced_only_{}, text_strings_{}, text_scripts_tab_{}, text_tab_once_{};
    std::string text_line_file_, text_line_key_;
    char script_filter_[64]{};
    std::string script_lines_of_;
    std::vector<std::string> script_lines_;
    std::string text_shot_script_;
    int collection_shot_{-1};
    std::unique_ptr<SoundLibrary> sounds_;
    bool sounds_open_{};
    char sound_filter_[64]{};
    int sound_group_{};
    std::string sound_name_;       // the one picked
    std::string sound_where_;
    bool sound_playing_{};
    bool sound_autoplay_{};
    std::uint64_t sound_frames_{};
    std::unique_ptr<TextureLibrary> textures_;
    bool textures_open_{};
    char texture_filter_[64]{};
    int texture_kind_{};
    bool texture_gallery_{true};
    bool texture_sprites_{true};
    bool texture_actual_size_{};
    std::string texture_name_;
    std::size_t texture_package_{};
    std::optional<ModelTexture> texture_;
    std::string texture_format_;
    SDL_Texture *texture_view_{};
    std::map<std::string, SDL_Texture *> thumbnails_;
    std::future<void> archive_job_;
    std::atomic<std::size_t> archive_done_{0}, archive_total_{0};
    std::string archive_message_;
    fs::path archive_folder_;
    // The model viewer (models.hpp): every mesh on the disc.
    void model_viewer();
    void show_model(const ModelEntry &entry, std::size_t package = 0u);
    void models_tab();
    void levels_tab();
    void show_level(const LevelEntry &level);
    void view_canvas(const Model &model, ModelView &view, const std::vector<Model::Vertex> *posed = nullptr);
    void animation_controls();
    // Export for Blender (export.hpp): to <data>/exports.
    void export_model(const Model &model, const std::string &name, unsigned hidden);
    void export_note();
    std::string export_message_;
    fs::path export_file_;
    [[nodiscard]] fs::path psp_game() const { return where_.game() / "PSP_GAME"; }
    SDL_Texture *texture_of(const Image &image);

    Locations where_;
    Need need_;
    Worker worker_;
    std::future<std::string> dialog_;
    std::string message_;
    bool was_busy_{};
    std::chrono::steady_clock::time_point next_look_{};
    bool play_{};
    bool quit_{};
    float scale_{1.f};
    SDL_Window *window_{};
    SDL_Renderer *renderer_{};
    SDL_Texture *logo_{};  // null when its file is missing
    ImVec2 logo_size_{};

    // Online updates (update.hpp), on a worker of their own.
    enum class UpdateStep { Idle, Checking, Latest, Available, Downloading, Installed, Failed };
    Worker updater_;
    UpdateStep update_step_{UpdateStep::Idle};
    Release release_;          // written by updater_'s job, read once it is done
    fs::path package_;         // likewise
    std::string update_message_;
    bool check_at_start_{};
    bool open_notes_{};

    // The XMB look: decoded once, on a thread; textures made when the window opens.
    std::unique_ptr<Mixer> mixer_;
    std::future<void> media_job_;
    bool media_loaded_{};
    std::optional<Image> background_image_, icon_image_;
    std::optional<Clip> clip_;
    std::vector<float> music_;
    SDL_Texture *background_{};
    SDL_Texture *icon_{};
    SDL_Texture *clip_texture_{};
    std::size_t clip_shown_{~std::size_t{0}};
    std::uint64_t opened_at_{};
    bool music_on_{true};
    // The music to choose from (media.hpp), and the one picked.
    std::vector<MusicTrack> tracks_;
    std::size_t track_{};
    std::future<std::vector<float>> track_job_;
    // Shuffle: a random track after each, played through (several times when short) and faded out.
    bool shuffle_{};
    void play_track(std::size_t index);
    std::size_t random_track() const;
    [[nodiscard]] unsigned music_plays() const;
    // The disc's cutscenes behind the menu: silent, a little faster.
    bool movie_background_{true};
    std::unique_ptr<Movie> background_movie_;
    SDL_Texture *background_movie_texture_{};
    std::vector<std::uint8_t> background_movie_pixels_;
    std::size_t background_movie_at_{~std::size_t{0}};
    std::uint64_t background_movie_started_{};
    void background_movie_frame();
    void music_controls();
    // Movies.
    std::vector<MovieFolder> movies_;
    bool open_movies_{};
    std::unique_ptr<Movie> movie_;
    std::string movie_title_;
    SDL_Texture *movie_texture_{};
    std::vector<std::uint8_t> movie_pixels_;
    std::uint64_t movie_mouse_at_{};
    bool open_eboot_help_{};
    // The model viewer.
    std::unique_ptr<ModelLibrary> models_;
    bool models_open_{};
    char model_filter_[64]{};
    bool model_unnamed_only_{};
    std::string model_name_;  // the one shown
    std::size_t model_package_{};
    std::optional<Model> model_;
    std::string model_error_;
    ModelView model_view_;
    SDL_Texture *model_texture_{};
    int model_texture_size_[2]{};
    std::vector<std::uint8_t> model_pixels_;
    bool model_dirty_{true};
    int model_animation_ = -1;  // into model_->animations, -1 = the bind pose
    float model_animation_time_{};
    bool model_animation_playing_{true};
    float model_animation_speed_{1.f};
    std::vector<Joint> model_joints_;
    std::vector<Model::Vertex> model_posed_;
    std::pair<int, float> model_posed_for_{-2, 0.f};
    // The levels tab.
    struct LevelLoad {
        std::optional<Model> model;
        std::string error;
    };
    bool levels_tab_{}, open_levels_tab_{};
    std::string level_name_, level_error_;
    std::optional<Model> level_;
    std::future<LevelLoad> level_loading_;
    ModelView level_view_;
    bool level_textured_{true}, level_lighting_{true};
};

bool Window::open() {
    SDL_SetMainReady();
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER) != 0) return false;
    SDL_Rect screen{0, 0, 1280, 800};
    SDL_GetDisplayUsableBounds(0, &screen);
    scale_ = std::max(1.f, std::min(static_cast<float>(screen.h) / 900.f, 2.5f));
    window_ = SDL_CreateWindow("Ocean Crab", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                               static_cast<int>(900 * scale_), static_cast<int>(500 * scale_), SDL_WINDOW_RESIZABLE);
    if (window_ != nullptr) renderer_ = SDL_CreateRenderer(window_, -1, SDL_RENDERER_PRESENTVSYNC);
    if (renderer_ == nullptr && window_ != nullptr) renderer_ = SDL_CreateRenderer(window_, -1, SDL_RENDERER_SOFTWARE);
    if (renderer_ == nullptr) return false;
    if (SDL_Surface *icon = SDL_LoadBMP((where_.share / "icon.bmp").string().c_str())) {
        SDL_SetWindowIcon(window_, icon);
        SDL_FreeSurface(icon);
    }
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "best");
    if (SDL_Surface *logo = SDL_LoadBMP((where_.share / "logo.bmp").string().c_str())) {
        logo_ = SDL_CreateTextureFromSurface(renderer_, logo);
        logo_size_ = {static_cast<float>(logo->w), static_cast<float>(logo->h)};
        SDL_FreeSurface(logo);
    }
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    style(scale_, where_.share / "Roboto-Medium.ttf");
    ImGui_ImplSDL2_InitForSDLRenderer(window_, renderer_);
    ImGui_ImplSDLRenderer2_Init(renderer_);
    opened_at_ = SDL_GetTicks64();
    load_media();
    return true;
}

void Window::close() {
    stop_movie();
    stop_background_movie();
    mixer_.reset();
    stop_sound();
    drop_thumbnails();
    drop_collection_textures();
    for (SDL_Texture **texture : {&background_, &icon_, &clip_texture_, &movie_texture_, &model_texture_, &texture_view_}) {
        if (*texture != nullptr) SDL_DestroyTexture(*texture);
        *texture = nullptr;
    }
    clip_shown_ = ~std::size_t{0};
    ImGui_ImplSDLRenderer2_Shutdown();
    ImGui_ImplSDL2_Shutdown();
    ImGui::DestroyContext();
    SDL_DestroyTexture(logo_);
    logo_ = nullptr;
    SDL_DestroyRenderer(renderer_);
    SDL_DestroyWindow(window_);
    SDL_Quit();
}

void Window::refresh() {
    need_ = what_is_missing(where_);
    if (need_ != Need::Executable) return;
    try {
        if (find_executable(where_)) need_ = what_is_missing(where_);
    } catch (const std::exception &e) {
        message_ = e.what();
    }
}

void Window::accept(const fs::path &file) {
    if (worker_.busy()) return;
    message_.clear();
    if (need_ == Need::Disc) {
        worker_.run([this, file](Progress &progress) { import_disc(where_, file, progress); });
    } else if (need_ == Need::Executable) {
        try {
            import_executable(where_, file);
        } catch (const std::exception &e) {
            message_ = e.what();
        }
        refresh();
    }
}

// The desktop's own file dialog; without one, the file can still be dropped.
void Window::browse(const char *title, const char *pattern) {
    if (dialog_.valid()) return;
    message_.clear();
    dialog_ = std::async(std::launch::async, [title = std::string(title), pattern = std::string(pattern)] {
        return choose_file(title, pattern);
    });
}

void Window::step(const char *title) {
    ImGui::PushFont(step_font);
    ImGui::TextUnformatted(title);
    ImGui::PopFont();
}

void Window::eboot_help() {
    if (open_eboot_help_) {
        ImGui::OpenPopup("Getting the decrypted EBOOT");
        open_eboot_help_ = false;
    }
    const ImGuiViewport *view = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos({view->Pos.x + view->Size.x * 0.5f, view->Pos.y + view->Size.y * 0.5f}, ImGuiCond_Always, {0.5f, 0.5f});
    ImGui::SetNextWindowSize({std::min(720 * scale_, view->Size.x - 40 * scale_), std::min(560 * scale_, view->Size.y - 40 * scale_)});
    if (!ImGui::BeginPopupModal("Getting the decrypted EBOOT", nullptr, ImGuiWindowFlags_NoSavedSettings)) return;
    const auto item = [&](const char *number, const char *text) {
        ImGui::TextUnformatted(number);
        ImGui::SameLine();
        ImGui::TextWrapped("%s", text);
    };
    ImGui::TextWrapped("The EBOOT is the game's program. On the disc it is encrypted; the PPSSPP emulator can save a "
                       "decrypted copy, which is what OceanCrab translates. You only do this once.");
    ImGui::Dummy({0, 4 * scale_});
    item("1.", "Install PPSSPP from ppsspp.org (any recent version) and open it.");
    item("2.", "Open Settings > Tools > Developer tools, and tick \"Dump decrypted EBOOT.BIN on game boot\".");
    item("3.", "Go back to the games list, open the same .iso you gave OceanCrab, and wait until the game's first "
               "screen shows (the THQ logo is enough). Close PPSSPP.");
    item("4.", "Back here, press Look again. OceanCrab copies the file and moves on.");
    ImGui::Dummy({0, 4 * scale_});
    ImGui::TextWrapped("PPSSPP saves it as ULUS10478.BIN in its memory stick folder, under PSP/SYSTEM/DUMP. "
                       "OceanCrab looks in:");
    for (const fs::path &folder : dump_folders()) {
        ImGui::Bullet();
        ImGui::SameLine();
        ImGui::TextWrapped("%s", folder.string().c_str());
    }
    ImGui::TextWrapped("If Look again does not find it, your PPSSPP keeps its memory stick somewhere else (a portable "
                       "copy keeps it in the \"memstick\" folder next to PPSSPP; PPSSPP shows the folder in Settings > "
                       "System). Press Choose file and pick ULUS10478.BIN there.");
    ImGui::Dummy({0, 4 * scale_});
    ImGui::TextWrapped("Already decrypted it another way (an EBOOT.ELF from pspdecrypt, PRXdecrypter on a PSP...)? "
                       "Press Choose file and pick it: the name does not matter, only what is inside.");
    ImGui::TextDisabled("It must be the USA version (ULUS-10478). The EBOOT.BIN inside the .iso does not work: it is "
                        "the encrypted one.");
    ImGui::Dummy({0, 6 * scale_});
    if (ImGui::Button("Get PPSSPP")) open_url("https://www.ppsspp.org/download/");
    ImGui::SameLine();
    if (ImGui::Button("Guide on GitHub")) open_url("https://github.com/santiagoarce-rgb/OceanCrab#getting-the-decrypted-eboot");
    ImGui::SameLine();
    if (ImGui::Button("Close") || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

// Some desktops (niri, for one) do not pass dropped files on.
void Window::terminal_help([[maybe_unused]] const char *arguments) {
#ifdef __linux__
    const fs::path program = program_path();
    ImGui::TextDisabled("If dropping or choosing the file does not work (as on niri), run this in a terminal:");
    ImGui::Text("./%s %s", program.filename().c_str(), arguments);
    ImGui::SameLine();
    if (ImGui::SmallButton("Copy command"))
        SDL_SetClipboardText((shell_quoted(program.string()) + " " + arguments).c_str());
#endif
}

void Window::check_for_updates() {
    if (updater_.busy() || !updates_enabled()) return;
    update_message_.clear();
    update_step_ = UpdateStep::Checking;
    updater_.run([this](Progress &progress) { release_ = latest_release(where_, progress); });
}

// What's new in the release, as written on GitHub (light Markdown cleanup).
void Window::whats_new() {
    if (open_notes_) {
        ImGui::OpenPopup("What's new");
        open_notes_ = false;
    }
    const ImGuiViewport *view = ImGui::GetMainViewport();
    ImGui::SetNextWindowSize({view->Size.x * 0.8f, view->Size.y * 0.8f});
    ImGui::SetNextWindowPos({view->Pos.x + view->Size.x * 0.5f, view->Pos.y + view->Size.y * 0.5f}, ImGuiCond_Always,
                            {0.5f, 0.5f});
    if (!ImGui::BeginPopupModal("What's new", nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove)) return;
    ImGui::PushFont(step_font);
    ImGui::Text("Ocean Crab %s", release_.version.c_str());
    ImGui::PopFont();
    const float footer = ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y;
    ImGui::BeginChild("notes", {0, -footer}, ImGuiChildFlags_Borders);
    std::string notes = release_.notes;
    for (const char *mark : {"**", "`"})
        for (std::size_t at; (at = notes.find(mark)) != std::string::npos;) notes.erase(at, std::strlen(mark));
    std::size_t start = 0u;
    while (start <= notes.size()) {
        std::size_t end = notes.find('\n', start);
        if (end == std::string::npos) end = notes.size();
        std::string line = notes.substr(start, end - start);
        start = end + 1u;
        std::size_t hashes = 0u;
        while (hashes < line.size() && line[hashes] == '#') ++hashes;
        if (hashes > 0u) {
            line.erase(0, line.find_first_not_of(' ', hashes) == std::string::npos ? line.size()
                                                                                   : line.find_first_not_of(' ', hashes));
            ImGui::Dummy({0, 4 * scale_});
            ImGui::PushFont(step_font);
            ImGui::TextWrapped("%s", line.c_str());
            ImGui::PopFont();
        } else {
            ImGui::TextWrapped("%s", line.c_str());
        }
    }
    ImGui::EndChild();
    if (ImGui::Button("Close")) ImGui::CloseCurrentPopup();
    if (!release_.page.empty()) {
        ImGui::SameLine();
        if (ImGui::Button("Open the release page")) open_url(release_.page);
    }
    ImGui::EndPopup();
}

// The line above the data folder: look for, download and install updates.
void Window::updates() {
    if (!updates_enabled()) return;
    const bool busy = updater_.busy();
    switch (update_step_) {
    case UpdateStep::Checking:
        ImGui::TextDisabled("Looking for updates...");
        break;
    case UpdateStep::Downloading:
        ImGui::ProgressBar(updater_.progress.fraction, {260 * scale_, 0}, "");
        ImGui::SameLine();
        ImGui::TextUnformatted(updater_.progress.text().c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton("Cancel##update")) updater_.progress.cancel = true;
        break;
    case UpdateStep::Available: {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.f, 0.85f, 0.4f, 1.f));
        ImGui::Text("Ocean Crab %s is available.", release_.version.c_str());
        ImGui::PopStyleColor();
        ImGui::SameLine();
        if (ImGui::SmallButton("What's new")) open_notes_ = true;
        ImGui::SameLine();
        if (update_kind() == UpdateKind::Page || release_.package_url.empty()) {
            if (ImGui::SmallButton("Open the release page")) open_url(release_.page);
        } else {
            // The installer replaces the launcher's folder, and a new launcher restarts the build.
            ImGui::BeginDisabled(worker_.busy());
            if (ImGui::SmallButton(update_kind() == UpdateKind::Installer ? "Download and install" : "Update")) {
                update_message_.clear();
                update_step_ = UpdateStep::Downloading;
                updater_.run([this](Progress &progress) {
                    package_ = download_update(release_, progress);
                    install_update(package_);
                });
            }
            ImGui::EndDisabled();
            if (worker_.busy()) ImGui::SetItemTooltip("After the current step ends.");
        }
        break;
    }
    case UpdateStep::Installed:
        ImGui::Text("Updated to Ocean Crab %s.", release_.version.c_str());
        ImGui::SameLine();
        ImGui::BeginDisabled(worker_.busy());
        if (ImGui::SmallButton("Restart now")) {
            try {
                start_updated(package_);
                quit_ = true;
            } catch (const std::exception &e) {
                update_message_ = e.what();
            }
        }
        ImGui::EndDisabled();
        break;
    default:
        ImGui::BeginDisabled(busy);
        if (ImGui::SmallButton("Check for updates")) check_for_updates();
        ImGui::EndDisabled();
        if (update_step_ == UpdateStep::Latest) {
            ImGui::SameLine();
            ImGui::TextDisabled("You have the latest version.");
        }
        ImGui::SameLine();
        // As small as the buttons beside it.
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {3 * scale_, ImGui::GetStyle().FramePadding.y * 0.f});
        if (ImGui::Checkbox("Check when Ocean Crab starts", &check_at_start_))
            set_check_updates_at_start(where_, check_at_start_);
        ImGui::PopStyleVar();
        break;
    }
    if (!update_message_.empty()) {
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.f, 0.75f, 0.4f, 1.f));
        ImGui::TextUnformatted(update_message_.c_str());
        ImGui::PopStyleColor();
        if (update_step_ == UpdateStep::Available && !release_.page.empty()) {
            ImGui::SameLine();
            if (ImGui::SmallButton("Release page")) open_url(release_.page);
        }
    }
    whats_new();
}

// --- the XMB look and the movies (media.hpp) ---

SDL_Texture *Window::texture_of(const Image &image) {
    SDL_Texture *texture = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, image.width,
                                             image.height);
    if (texture == nullptr) return nullptr;
    SDL_UpdateTexture(texture, nullptr, image.rgba.data(), image.width * 4);
    SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
    return texture;
}

// Starts decoding (once: it is kept while the game runs), and makes the mixer.
void Window::load_media() {
    if (!mixer_) mixer_ = std::make_unique<Mixer>();
    music_on_ = launcher_setting(where_, "Music", "true") != "false";
    movie_background_ = launcher_setting(where_, "MovieBackground", "true") != "false";
    if (media_loaded_ || media_job_.valid() || !fs::exists(psp_game())) return;
    media_job_ = std::async(std::launch::async, [this, folder = psp_game(), wanted = launcher_setting(where_, "MusicTrack")] {
        background_image_ = load_png(folder / "PIC1.PNG");
        icon_image_ = load_png(folder / "ICON0.PNG");
        clip_ = decode_clip(folder / "ICON1.PMF");
        tracks_ = find_music(folder);
        track_ = 0u;
        shuffle_ = wanted == "shuffle" && tracks_.size() > 1u;
        if (shuffle_) track_ = random_track();
        for (std::size_t i = 1u; i < tracks_.size(); ++i)
            if (tracks_[i].path.filename().string() == wanted) track_ = i;
        if (track_ != 0u) music_ = decode_vag(tracks_[track_].path);
        if (music_.empty()) {
            track_ = 0u;
            music_ = decode_music(folder / "SND0.AT3");
        }
    });
}

// Once a frame: picks up what finished decoding.
void Window::media_frame() {
    if (!media_loaded_ && !media_job_.valid() && fs::exists(psp_game())) load_media();  // the disc just arrived
    if (media_job_.valid() && media_job_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        media_job_.get();
        media_loaded_ = true;
        movies_ = find_movies(psp_game() / "USRDIR");
    }
    if (!media_loaded_) return;
    if (background_ == nullptr && background_image_) background_ = texture_of(*background_image_);
    if (icon_ == nullptr && icon_image_) icon_ = texture_of(*icon_image_);
    if (clip_ && clip_texture_ == nullptr) {
        clip_texture_ = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STREAMING,
                                          clip_->width, clip_->height);
        if (clip_texture_ != nullptr) SDL_SetTextureBlendMode(clip_texture_, SDL_BLENDMODE_BLEND);
    }
    if (clip_texture_ != nullptr) {
        const double seconds = static_cast<double>(SDL_GetTicks64() - opened_at_) / 1000.0;
        const std::size_t frame = static_cast<std::size_t>(seconds * clip_->fps) % clip_->frames.size();
        if (frame != clip_shown_) {
            SDL_UpdateTexture(clip_texture_, nullptr, clip_->frames[frame].data(), clip_->width * 4);
            clip_shown_ = frame;
        }
    }
    if (track_job_.valid() && track_job_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        music_ = track_job_.get();
        if (mixer_ && !music_.empty()) mixer_->set_music(music_, music_plays());
    }
    if (mixer_ && mixer_->open()) {
        if (!music_.empty() && !mixer_->has_music()) mixer_->set_music(music_, music_plays());
        if (shuffle_ && !track_job_.valid() && mixer_->music_ended()) play_track(random_track());
        mixer_->set_music_volume(music_on_ && movie_ == nullptr && !sounds_open_ && !sound_playing_ ? 0.8f : 0.f);
    }
    background_movie_frame();
}

// The disc's cutscenes, one after another in a random order, silent and 1.25x
// as fast, behind the main page (PIC1 shows until the first frame).
void Window::background_movie_frame() {
    const bool wanted = movie_background_ && media_available() && movie_ == nullptr && !models_open_ && !sounds_open_ && !textures_open_ && !texts_open_ &&
                        !movies_.empty() && !movies_.front().movies.empty();
    if (!wanted) {
        stop_background_movie();
        return;
    }
    if (background_movie_ == nullptr || background_movie_->finished()) {
        const auto &list = movies_.front().movies;  // the cutscenes
        static std::mt19937 random{std::random_device{}()};
        std::size_t next = random() % list.size();
        if (list.size() > 1u && next == background_movie_at_) next = (next + 1u) % list.size();
        background_movie_at_ = next;
        background_movie_.reset();
        background_movie_ = std::make_unique<Movie>(list[next].path, *mixer_, false, 1.25);
        if (!background_movie_->ok()) {
            background_movie_.reset();
            movie_background_ = false;  // do not try every frame
            return;
        }
        background_movie_started_ = SDL_GetTicks64();
        if (background_movie_texture_ == nullptr || background_movie_pixels_.size() !=
                static_cast<std::size_t>(background_movie_->width()) * background_movie_->height() * 4u) {
            if (background_movie_texture_ != nullptr) SDL_DestroyTexture(background_movie_texture_);
            background_movie_texture_ = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STREAMING,
                                                          std::max(background_movie_->width(), 1),
                                                          std::max(background_movie_->height(), 1));
            background_movie_pixels_.clear();
        }
    }
    std::vector<std::uint8_t> pixels;
    if (background_movie_->take_frame(pixels) && background_movie_texture_ != nullptr &&
        pixels.size() == static_cast<std::size_t>(background_movie_->width()) * background_movie_->height() * 4u) {
        SDL_UpdateTexture(background_movie_texture_, nullptr, pixels.data(), background_movie_->width() * 4);
        background_movie_pixels_ = std::move(pixels);
    }
}

void Window::stop_background_movie() {
    background_movie_.reset();
    if (background_movie_texture_ != nullptr) SDL_DestroyTexture(background_movie_texture_);
    background_movie_texture_ = nullptr;
    background_movie_pixels_.clear();
}

// PIC1 fills the window (as on the PSP), and fades in; a shade keeps the text readable.
void Window::background() {
    if (background_ == nullptr || !background_image_) return;
    const ImGuiViewport *view = ImGui::GetMainViewport();
    ImDrawList *draw = ImGui::GetBackgroundDrawList();
    const float image_aspect = static_cast<float>(background_image_->width) / static_cast<float>(background_image_->height);
    float width = view->Size.x, height = width / image_aspect;
    if (height < view->Size.y) {
        height = view->Size.y;
        width = height * image_aspect;
    }
    const ImVec2 corner{view->Pos.x + (view->Size.x - width) * 0.5f, view->Pos.y + (view->Size.y - height) * 0.5f};
    const float fade = std::min(1.f, static_cast<float>(SDL_GetTicks64() - opened_at_) / 1200.f);
    draw->AddRectFilled(view->Pos, {view->Pos.x + view->Size.x, view->Pos.y + view->Size.y}, IM_COL32(4, 26, 41, 255));
    draw->AddImage(reinterpret_cast<ImTextureID>(background_), corner, {corner.x + width, corner.y + height}, {0, 0},
                   {1, 1}, IM_COL32(255, 255, 255, static_cast<int>(255 * fade)));
    if (background_movie_ != nullptr && background_movie_texture_ != nullptr && !background_movie_pixels_.empty()) {
        // The movie fills the window too, fading in over PIC1.
        const float aspect = static_cast<float>(background_movie_->width()) / static_cast<float>(background_movie_->height());
        float movie_width = view->Size.x, movie_height = movie_width / aspect;
        if (movie_height < view->Size.y) {
            movie_height = view->Size.y;
            movie_width = movie_height * aspect;
        }
        const ImVec2 at{view->Pos.x + (view->Size.x - movie_width) * 0.5f, view->Pos.y + (view->Size.y - movie_height) * 0.5f};
        const float shown = std::min(1.f, static_cast<float>(SDL_GetTicks64() - background_movie_started_) / 800.f);
        draw->AddImage(reinterpret_cast<ImTextureID>(background_movie_texture_), at, {at.x + movie_width, at.y + movie_height},
                       {0, 0}, {1, 1}, IM_COL32(255, 255, 255, static_cast<int>(255 * shown * fade)));
    }
    const ImU32 dark = IM_COL32(4, 18, 30, 225), clear = IM_COL32(4, 18, 30, 60);
    draw->AddRectFilledMultiColor(view->Pos, {view->Pos.x + view->Size.x * 0.68f, view->Pos.y + view->Size.y}, dark,
                                  clear, clear, dark);
}

void Window::play_track(std::size_t index) {
    track_ = index;
    if (shuffle_) std::cout << "[music] Shuffle: " << tracks_[index].title << std::endl;
    track_job_ = std::async(std::launch::async, [track = tracks_[index], folder = psp_game()] {
        return track.path.empty() ? decode_music(folder / "SND0.AT3") : decode_vag(track.path);
    });
}

// Any but the one playing.
std::size_t Window::random_track() const {
    static std::mt19937 random{std::random_device{}()};
    if (tracks_.size() < 2u) return 0u;
    const std::size_t pick = std::uniform_int_distribution<std::size_t>(0u, tracks_.size() - 2u)(random);
    return pick >= track_ ? pick + 1u : pick;
}

// Shuffled, the level music (made to loop) plays for two minutes or so, and ends where a loop does.
unsigned Window::music_plays() const {
    if (!shuffle_) return 0u;
    const double seconds = static_cast<double>(music_.size() / 2u) / kMixRate;
    return seconds <= 0.0 ? 1u : std::max(1u, static_cast<unsigned>(std::ceil(120.0 / seconds)));
}

// Bottom right, as small as the update buttons: the movies behind, the music
// on or off, and which.
void Window::music_controls() {
    if (tracks_.empty() && music_.empty()) return;
    const ImGuiStyle &style = ImGui::GetStyle();
    const float box = ImGui::GetFrameHeight() + style.ItemInnerSpacing.x;
    const bool movies = media_available() && !movies_.empty();
    const float combo = (shuffle_ ? 290 : 210) * scale_;
    const float width = (movies ? box + ImGui::CalcTextSize("Movies").x + style.ItemSpacing.x : 0.f) + box +
                        ImGui::CalcTextSize("Music").x + (tracks_.size() > 1u ? style.ItemSpacing.x + combo : 0.f);
    ImGui::SameLine(ImGui::GetWindowWidth() - style.WindowPadding.x - width);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {3 * scale_, 0.f});
    if (movies) {
        if (ImGui::Checkbox("Movies##background", &movie_background_))
            set_launcher_setting(where_, "MovieBackground", movie_background_ ? "true" : "false");
        ImGui::SetItemTooltip("The game's cutscenes behind this page, silent.");
        ImGui::SameLine();
    }
    if (ImGui::Checkbox("Music", &music_on_)) set_launcher_setting(where_, "Music", music_on_ ? "true" : "false");
    if (tracks_.size() > 1u) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(combo);
        const std::string shown = shuffle_ ? "Shuffle: " + tracks_[track_].title : tracks_[track_].title;
        if (ImGui::BeginCombo("##track", shown.c_str(), ImGuiComboFlags_HeightLarge)) {
            if (ImGui::Selectable("Shuffle", shuffle_) && !shuffle_ && !track_job_.valid()) {
                shuffle_ = true;
                music_on_ = true;
                set_launcher_setting(where_, "Music", "true");
                set_launcher_setting(where_, "MusicTrack", "shuffle");
                play_track(random_track());
            }
            ImGui::Separator();
            for (std::size_t i = 0u; i < tracks_.size(); ++i)
                if (ImGui::Selectable(tracks_[i].title.c_str(), !shuffle_ && i == track_) && (shuffle_ || i != track_) &&
                    !track_job_.valid()) {
                    shuffle_ = false;
                    music_on_ = true;
                    set_launcher_setting(where_, "Music", "true");
                    set_launcher_setting(where_, "MusicTrack", tracks_[i].path.filename().string());
                    play_track(i);
                }
            ImGui::EndCombo();
        }
        ImGui::SetItemTooltip("The music of this page: the PSP menu's, any from the game, or all of them shuffled.");
    }
    ImGui::PopStyleVar();
}

// The game's icon (its XMB animation when there is one), then the title.
void Window::header() {
    SDL_Texture *icon = clip_texture_ != nullptr ? clip_texture_ : icon_;
    if (icon != nullptr) {
        const float height = 80 * scale_;
        ImGui::Image(reinterpret_cast<ImTextureID>(icon), {height * 144.f / 80.f, height});
        ImGui::SameLine();
        ImGui::BeginGroup();
    }
    ImGui::PushFont(title_font);
    ImGui::TextUnformatted("Ocean Crab");
    ImGui::PopFont();
    ImGui::SameLine();
    ImGui::TextDisabled(OCEANCRAB_VERSION);
    ImGui::TextDisabled("SpongeBob's Truth or Square, native on your computer");
    if (icon != nullptr) ImGui::EndGroup();
}

void Window::play_movie(const MovieFile &movie) {
    stop_movie();
    if (!mixer_) mixer_ = std::make_unique<Mixer>();
    movie_ = std::make_unique<Movie>(movie.path, *mixer_);
    if (!movie_->ok()) {
        message_ = movie_->error();
        movie_.reset();
        return;
    }
    movie_title_ = movie.title;
    movie_mouse_at_ = SDL_GetTicks64();
    movie_texture_ = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STREAMING,
                                       std::max(movie_->width(), 1), std::max(movie_->height(), 1));
}

void Window::stop_movie() {
    movie_.reset();
    if (movie_texture_ != nullptr) SDL_DestroyTexture(movie_texture_);
    movie_texture_ = nullptr;
    movie_pixels_.clear();
}

// The movies on the disc, by folder: a popup.
void Window::movies_list() {
    if (open_movies_) {
        ImGui::OpenPopup("Movies");
        open_movies_ = false;
    }
    const ImGuiViewport *view = ImGui::GetMainViewport();
    ImGui::SetNextWindowSize({view->Size.x * 0.7f, view->Size.y * 0.8f});
    ImGui::SetNextWindowPos({view->Pos.x + view->Size.x * 0.5f, view->Pos.y + view->Size.y * 0.5f}, ImGuiCond_Always,
                            {0.5f, 0.5f});
    if (!ImGui::BeginPopupModal("Movies", nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove)) return;
    const float footer = ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y;
    ImGui::BeginChild("list", {0, -footer}, ImGuiChildFlags_Borders);
    const MovieFile *chosen = nullptr;
    for (const MovieFolder &folder : movies_) {
        ImGui::PushID(folder.title.c_str());
        if (ImGui::CollapsingHeader(folder.title.c_str(), &folder == &movies_.front() ? ImGuiTreeNodeFlags_DefaultOpen : 0)) {
            for (const MovieFile &movie : folder.movies) {
                if (ImGui::Selectable(movie.title.c_str())) chosen = &movie;
                ImGui::SetItemTooltip("%s", movie.path.filename().string().c_str());
            }
        }
        ImGui::PopID();
    }
    ImGui::EndChild();
    if (ImGui::Button("Close") || ImGui::IsKeyPressed(ImGuiKey_Escape) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight))
        ImGui::CloseCurrentPopup();
    if (!media_available()) {
        ImGui::SameLine();
        ImGui::TextDisabled("This build cannot play movies (no FFmpeg).");
    }
    if (chosen != nullptr) {
        ImGui::CloseCurrentPopup();
        play_movie(*chosen);
    }
    ImGui::EndPopup();
}

// A movie fills the window; its controls show while the mouse moves.
void Window::movie_player() {
    if (movie_->take_frame(movie_pixels_) && movie_texture_ != nullptr &&
        movie_pixels_.size() >= static_cast<std::size_t>(movie_->width()) * movie_->height() * 4u)
        SDL_UpdateTexture(movie_texture_, nullptr, movie_pixels_.data(), movie_->width() * 4);
    const ImGuiViewport *view = ImGui::GetMainViewport();
    ImDrawList *draw = ImGui::GetBackgroundDrawList();
    draw->AddRectFilled(view->Pos, {view->Pos.x + view->Size.x, view->Pos.y + view->Size.y}, IM_COL32(0, 0, 0, 255));
    if (movie_texture_ != nullptr && !movie_pixels_.empty() && movie_->height() > 0) {
        const float aspect = static_cast<float>(movie_->width()) / static_cast<float>(movie_->height());
        float width = view->Size.x, height = width / aspect;
        if (height > view->Size.y) {
            height = view->Size.y;
            width = height * aspect;
        }
        const ImVec2 corner{view->Pos.x + (view->Size.x - width) * 0.5f, view->Pos.y + (view->Size.y - height) * 0.5f};
        draw->AddImage(reinterpret_cast<ImTextureID>(movie_texture_), corner, {corner.x + width, corner.y + height});
    }
    ImGuiIO &io = ImGui::GetIO();
    if (io.MouseDelta.x != 0.f || io.MouseDelta.y != 0.f) movie_mouse_at_ = SDL_GetTicks64();
    if (ImGui::IsKeyPressed(ImGuiKey_Space) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceDown))
        movie_->set_paused(!movie_->paused());
    bool stop = ImGui::IsKeyPressed(ImGuiKey_Escape) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight) || movie_->finished();
    if (movie_->paused() || SDL_GetTicks64() - movie_mouse_at_ < 2500u) {
        ImGui::SetNextWindowPos({view->Pos.x + view->Size.x * 0.5f, view->Pos.y + view->Size.y - 20 * scale_},
                                ImGuiCond_Always, {0.5f, 1.f});
        ImGui::SetNextWindowBgAlpha(0.75f);
        ImGui::Begin("movie", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                           ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove);
        ImGui::TextUnformatted(movie_title_.c_str());
        const double at = movie_->position(), total = movie_->duration();
        const auto clock = [](double seconds) {
            const int whole = static_cast<int>(std::max(0.0, seconds));
            char text[16];
            std::snprintf(text, sizeof text, "%d:%02d", whole / 60, whole % 60);
            return std::string(text);
        };
        const std::string label = clock(at) + " / " + clock(total);
        ImGui::ProgressBar(total > 0.0 ? static_cast<float>(std::min(1.0, at / total)) : 0.f, {360 * scale_, 0},
                           label.c_str());
        if (ImGui::Button(movie_->paused() ? "Play" : "Pause")) movie_->set_paused(!movie_->paused());
        ImGui::SameLine();
        if (ImGui::Button("Stop")) stop = true;
        ImGui::SameLine();
        ImGui::TextDisabled("Space: pause   Esc: back");
        ImGui::End();
    }
    if (stop) stop_movie();
}

void Window::show_model(const ModelEntry &entry, std::size_t package) {
    model_name_ = entry.name;
    model_package_ = package;
    model_error_.clear();
    model_ = models_->load(entry, package, model_error_);
    model_view_ = ModelView{model_view_.yaw, model_view_.pitch, 1.f, {0.f, 0.f}, model_view_.textured,
                            model_view_.lighting, model_view_.wireframe};
    model_dirty_ = true;
    // Animated: start on its idle one, if it has one.
    model_animation_ = -1;
    model_animation_time_ = 0.f;
    model_animation_playing_ = true;
    model_posed_.clear();
    if (model_ && model_->skeleton && !model_->animations.empty()) {
        model_animation_ = 0;
        for (std::size_t i = model_->animations.size(); i-- > 0u;)
            if (model_->animations[i].name.starts_with("idle")) model_animation_ = static_cast<int>(i);
    }
}

// A skinned model's animations: which one, play / pause, where in it.
void Window::animation_controls() {
    if (!model_ || !model_->skeleton) return;
    const std::vector<Animation> &list = model_->animations;
    if (model_animation_ >= static_cast<int>(list.size())) model_animation_ = -1;
    const Animation *animation = model_animation_ >= 0 ? &list[model_animation_] : nullptr;
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("Animation");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(170 * scale_);
    const std::string current = animation != nullptr ? animation->name : std::string("Bind pose");
    bool changed = false;
    if (ImGui::BeginCombo("##animation", current.c_str(), ImGuiComboFlags_HeightLarge)) {
        if (ImGui::Selectable("Bind pose", animation == nullptr)) model_animation_ = -1, changed = true;
        for (std::size_t i = 0u; i < list.size(); ++i) {
            char label[96];
            std::snprintf(label, sizeof label, "%s  (%.1f s)", list[i].name.c_str(), list[i].seconds());
            if (ImGui::Selectable(label, static_cast<int>(i) == model_animation_)) model_animation_ = static_cast<int>(i), changed = true;
        }
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("%zu animations (%s.ang, from every package that has it); %zu bones (.ahf).", list.size(),
                          model_name_.substr(0u, model_name_.size() - 4u).c_str(), model_->skeleton->bones.size());
    if (changed) {
        model_animation_time_ = 0.f;
        model_animation_playing_ = true;
        animation = model_animation_ >= 0 ? &list[model_animation_] : nullptr;
    }
    if (animation != nullptr) {
        ImGui::SameLine();
        if (ImGui::Button(model_animation_playing_ ? "Pause" : "Play", {60 * scale_, 0})) model_animation_playing_ ^= true;
        ImGui::SameLine();
        ImGui::SetNextItemWidth(std::max(80.f, ImGui::GetContentRegionAvail().x - 100 * scale_));
        const float length = std::max(animation->seconds(), 1.f / animation->rate);
        if (ImGui::SliderFloat("##time", &model_animation_time_, 0.f, length, "%.2f s")) model_animation_playing_ = false;
        ImGui::SetItemTooltip("%u keys at %.1f per second%s", animation->keys, animation->rate, animation->loops ? ", loops" : "");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(80 * scale_);
        ImGui::SliderFloat("##speed", &model_animation_speed_, 0.1f, 2.f, "%.1fx");
        ImGui::SetItemTooltip("Speed");
        if (model_animation_playing_) {
            // Ones that do not loop wait a moment at their end before starting again.
            model_animation_time_ += ImGui::GetIO().DeltaTime * model_animation_speed_;
            const float wait = animation->loops ? 0.f : 0.6f;
            if (model_animation_time_ > length + wait) model_animation_time_ = animation->loops ? std::fmod(model_animation_time_, length) : 0.f;
        }
    } else if (list.empty()) {
        ImGui::SameLine();
        ImGui::TextDisabled("(no animations on the disc)");
    }
    const float time = std::min(model_animation_time_, animation != nullptr ? animation->seconds() : 0.f);
    if (!model_posed_.empty() && model_posed_for_ == std::pair{model_animation_, time}) return;
    model_posed_for_ = {model_animation_, time};
    pose_skeleton(*model_->skeleton, animation, time, model_joints_);
    pose_model(*model_, model_joints_, model_posed_);
    model_dirty_ = true;
}

// The models and levels on the disc: a list on the left, the picked one on the
// right (drag to turn it, right-drag to move it, wheel to zoom).
void Window::model_viewer() {
    if (models_ == nullptr) models_ = std::make_unique<ModelLibrary>(psp_game() / "USRDIR" / "pkg", where_.eboot());
    if (!pending_level_.empty() && models_->ready()) {
        for (const LevelEntry &level : models_->levels())
            if (level.name == pending_level_) show_level(level);
        pending_level_.clear();
    }
    const ImGuiViewport *view = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(view->Pos);
    ImGui::SetNextWindowSize(view->Size);
    ImGui::Begin("Models", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    if (ImGui::Button("Back") || (ImGui::IsKeyPressed(ImGuiKey_Escape) && !ImGui::IsAnyItemActive())) models_open_ = false;
    ImGui::SameLine();
    if (ImGui::BeginTabBar("viewer")) {
        if (ImGui::BeginTabItem("Models", nullptr, open_levels_tab_ ? 0 : ImGuiTabItemFlags_None)) {
            if (levels_tab_) model_dirty_ = true;
            levels_tab_ = false;
            models_tab();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Levels", nullptr, open_levels_tab_ ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None)) {
            if (!levels_tab_) model_dirty_ = true;
            levels_tab_ = true;
            levels_tab();
            ImGui::EndTabItem();
        }
        open_levels_tab_ = false;
        ImGui::EndTabBar();
    }
    ImGui::End();
}

void Window::models_tab() {
    const ImGuiViewport *view = ImGui::GetMainViewport();
    const float list_width = std::max(260 * scale_, view->Size.x * 0.26f);
    ImGui::BeginChild("list", {list_width, 0}, ImGuiChildFlags_Borders);
    if (!models_->ready()) {
        ImGui::TextDisabled("Reading the disc...");
        ImGui::ProgressBar(models_->progress());
    } else {
        ImGui::SetNextItemWidth(-1);
        ImGui::InputTextWithHint("##filter", "Search", model_filter_, sizeof(model_filter_));
        ImGui::Checkbox("Only what nothing names", &model_unnamed_only_);
        ImGui::SetItemTooltip("Models that no scene, object, script or the program mentions: likely\n"
                              "unused, cut or left over from older builds. A hint, not proof: some\n"
                              "are named in ways this check cannot see.");
        const std::string filter = [&] {
            std::string text(model_filter_);
            for (char &c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return text;
        }();
        std::vector<const ModelEntry *> shown;
        for (const ModelEntry &entry : models_->entries()) {
            if (model_unnamed_only_ && entry.named) continue;
            if (!filter.empty() && entry.name.find(filter) == std::string::npos &&
                std::none_of(entry.packages.begin(), entry.packages.end(),
                             [&](const std::string &p) { return p.find(filter) != std::string::npos; }))
                continue;
            shown.push_back(&entry);
        }
        ImGui::TextDisabled("%zu of %zu", shown.size(), models_->entries().size());
        ImGui::BeginChild("names");
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(shown.size()));
        const ModelEntry *chosen = nullptr;
        while (clipper.Step())
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                const ModelEntry &entry = *shown[i];
                if (!entry.named) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.f, 0.75f, 0.4f, 1.f));
                if (ImGui::Selectable(entry.name.c_str(), entry.name == model_name_)) chosen = &entry;
                if (!entry.named) ImGui::PopStyleColor();
                if (ImGui::IsItemHovered()) {
                    std::string where;
                    for (const std::string &p : entry.packages) where += (where.empty() ? "" : ", ") + p;
                    ImGui::SetTooltip("%s%s", where.c_str(), entry.named ? "" : "\nNothing on the disc names it.");
                }
            }
        // Up and down walk the list.
        if (!shown.empty() && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !ImGui::IsAnyItemActive()) {
            const auto at = std::find_if(shown.begin(), shown.end(), [&](const ModelEntry *e) { return e->name == model_name_; });
            if (ImGui::IsKeyPressed(ImGuiKey_DownArrow) && at != shown.end() && at + 1 != shown.end()) chosen = *(at + 1);
            if (ImGui::IsKeyPressed(ImGuiKey_UpArrow) && at != shown.end() && at != shown.begin()) chosen = *(at - 1);
        }
        ImGui::EndChild();
        if (chosen != nullptr) show_model(*chosen);
    }
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("view", {0, 0}, ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    if (model_) {
        bool changed = ImGui::Checkbox("Textures", &model_view_.textured);
        ImGui::SameLine();
        changed |= ImGui::Checkbox("Light", &model_view_.lighting);
        ImGui::SameLine();
        changed |= ImGui::Checkbox("Wireframe", &model_view_.wireframe);
        ImGui::SameLine();
        if (ImGui::Button("Reset view")) {
            model_view_ = ModelView{0.6f, 0.3f, 1.f, {0.f, 0.f}, model_view_.textured, model_view_.lighting, model_view_.wireframe};
            changed = true;
        }
        if (ImGui::Button("Export for Blender")) export_model(*model_, model_name_, 0u);
        ImGui::SetItemTooltip("Saves it as a .glb (glTF) with its textures: in Blender, File > Import > glTF 2.0.");
        if (changed) model_dirty_ = true;
        ImGui::SameLine();
        export_note();
        if (export_message_.empty()) ImGui::NewLine();
        std::size_t triangles = 0u;
        for (const Model::Strip &strip : model_->strips) triangles += strip.count > 2u ? strip.count - 2u : 0u;
        ImGui::TextDisabled("%s   %zu vertices, %zu triangles%s", model_name_.c_str(), model_->vertices.size(), triangles,
                            !model_->skinned ? "" : model_->skeleton ? ", skinned" : ", skinned (no skeleton on the disc)");
        // The same name in several packages: each may be a different build of the model.
        const auto entry = std::find_if(models_->entries().begin(), models_->entries().end(),
                                        [&](const ModelEntry &e) { return e.name == model_name_; });
        if (entry != models_->entries().end() && entry->packages.size() > 1u) {
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("Package");
            ImGui::SameLine();
            ImGui::SetNextItemWidth(160 * scale_);
            if (ImGui::BeginCombo("##package", model_->package.c_str())) {
                for (std::size_t i = 0u; i < entry->packages.size(); ++i)
                    if (ImGui::Selectable(entry->packages[i].c_str(), i == model_package_)) {
                        show_model(*entry, i);
                        break;
                    }
                ImGui::EndCombo();
            }
            ImGui::SetItemTooltip("It is in %zu packages; each may hold another version of it.", entry->packages.size());
            if (!model_) {
                ImGui::EndChild();
                return;
            }
        } else {
            ImGui::SameLine();
            ImGui::TextDisabled("(%s)", model_->package.c_str());
        }
        std::string textures;
        for (const std::string &name : model_->texture_names)
            if (!name.empty() && textures.find(name) == std::string::npos) textures += (textures.empty() ? "" : ", ") + name;
        ImGui::SameLine();
        ImGui::TextDisabled("  Textures: %s", textures.empty() ? "none" : textures.c_str());
        if (!model_->missing.empty()) {
            std::string missing;
            for (const std::string &name : model_->missing) missing += (missing.empty() ? "" : ", ") + name;
            ImGui::TextColored({1.f, 0.6f, 0.4f, 1.f}, "Not on the disc: %s", missing.c_str());
        }
        animation_controls();
        view_canvas(*model_, model_view_, model_posed_.empty() ? nullptr : &model_posed_);
    } else if (!model_error_.empty()) {
        ImGui::TextColored({1.f, 0.6f, 0.4f, 1.f}, "%s: %s", model_name_.c_str(), model_error_.c_str());
    } else {
        ImGui::TextDisabled("Choose a model. Orange ones: nothing on the disc names them.");
    }
    ImGui::EndChild();
}

// The picture of `model`, filling what is left of the window: drag to turn,
// right-drag to move, wheel to zoom.
void Window::view_canvas(const Model &model, ModelView &view, const std::vector<Model::Vertex> *posed) {
    const ImVec2 area = ImGui::GetContentRegionAvail();
    const int width = std::max(16, static_cast<int>(area.x)), height = std::max(16, static_cast<int>(area.y));
    // Drag to turn, right-drag to move, wheel to zoom.
    ImGui::InvisibleButton("canvas", {static_cast<float>(width), static_cast<float>(height)},
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    const ImVec2 corner = ImGui::GetItemRectMin();
    ImGuiIO &io = ImGui::GetIO();
    if (ImGui::IsItemActive() && (io.MouseDelta.x != 0.f || io.MouseDelta.y != 0.f)) {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Right)) {
            view.pan[0] -= io.MouseDelta.x / static_cast<float>(height) * 2.f / view.zoom;
            view.pan[1] += io.MouseDelta.y / static_cast<float>(height) * 2.f / view.zoom;
        } else {
            view.yaw += io.MouseDelta.x * 0.01f;
            view.pitch = std::clamp(view.pitch + io.MouseDelta.y * 0.01f, -1.55f, 1.55f);
        }
        model_dirty_ = true;
    }
    if (ImGui::IsItemHovered() && io.MouseWheel != 0.f) {
        view.zoom = std::clamp(view.zoom * std::pow(1.15f, io.MouseWheel), 0.1f, 40.f);
        model_dirty_ = true;
    }
    if (model_texture_ == nullptr || model_texture_size_[0] != width || model_texture_size_[1] != height) {
        if (model_texture_ != nullptr) SDL_DestroyTexture(model_texture_);
        model_texture_ = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STREAMING, width, height);
        model_texture_size_[0] = width, model_texture_size_[1] = height;
        model_dirty_ = true;
    }
    if (model_dirty_ && model_texture_ != nullptr) {
        render_model(model, view, width, height, model_pixels_, posed);
        SDL_UpdateTexture(model_texture_, nullptr, model_pixels_.data(), width * 4);
        model_dirty_ = false;
    }
    if (model_texture_ != nullptr)
        ImGui::GetWindowDrawList()->AddImage(reinterpret_cast<ImTextureID>(model_texture_), corner,
                                             {corner.x + width, corner.y + height});
}

void Window::export_model(const Model &model, const std::string &name, unsigned hidden) {
    std::string stem = name;
    for (char &c : stem)
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '-') c = '_';
    if (stem.size() > 4u && stem.ends_with("_msh")) stem.resize(stem.size() - 4u);
    const fs::path file = where_.data / "exports" / (stem + ".glb");
    const std::string error = export_glb(model, name, hidden, file);
    export_file_ = error.empty() ? file : fs::path();
    export_message_ = error.empty() ? "Saved " + file.string() : error;
}

// Where the last export went, with a button to open its folder.
void Window::export_note() {
    if (export_message_.empty()) return;
    ImGui::TextColored(export_file_.empty() ? ImVec4(1.f, 0.6f, 0.4f, 1.f) : ImVec4(0.6f, 0.9f, 0.6f, 1.f), "%s",
                       export_message_.c_str());
    if (!export_file_.empty()) {
        ImGui::SameLine();
        if (ImGui::SmallButton("Open folder")) {
#ifdef _WIN32
            open_url(export_file_.parent_path().string());
#else
            open_url("file://" + export_file_.parent_path().string());
#endif
        }
    }
}

// ---- The sound test and the texture gallery (archive.hpp)

namespace {

std::string lower_text(std::string text) {
    for (char &c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

// A name that every file system takes.
std::string file_stem(std::string name) {
    for (char &c : name)
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '-' && c != '.' && c != ' ' && c != '(' && c != ')') c = '_';
    return name;
}

bool write_bytes(const fs::path &file, const void *data, std::size_t size) {
    std::error_code error;
    fs::create_directories(file.parent_path(), error);
    std::ofstream out(file, std::ios::binary);
    out.write(static_cast<const char *>(data), static_cast<std::streamsize>(size));
    return static_cast<bool>(out);
}

// What the packages hold, for the gallery's filter.
const char *const kTextureKinds[] = {"Everything", "Menus, screens and fonts", "Levels", "Mini games", "Cut and test levels"};
int texture_kind(const std::string &package) {
    const std::string p = lower_text(package);
    static const std::set<std::string> menus = {"mm.pkg", "lobby.pkg", "lvlsel.pkg", "loading.pkg", "companim.pkg", "popup.pkg",
                                                "gamopt.pkg", "gampause.pkg", "gamehud.pkg", "gamctrl.pkg", "cheat.pkg",
                                                "menucom.pkg", "mcommon.pkg", "fonts.pkg", "logos.pkg", "psp.pkg",
                                                "wardrobe.pkg", "scripts.pkg", "common.pkg", "conart.pkg", "storymnu.pkg", "summary.pkg",
                                                "subtitle.pkg", "upgrade.pkg"};
    static const std::set<std::string> minigames = {"chkpls.pkg", "cnc.pkg", "warnp.pkg", "bmpnts.pkg"};
    if (menus.contains(p)) return 1;
    if (minigames.contains(p)) return 3;
    if (p.starts_with("st01") || p.starts_with("dkf1") || p.starts_with("dbb1") || p.starts_with("level") ||
        p.starts_with("test_") || p.starts_with("phztst") || p == "sl07bms.pkg")
        return 4;
    return 2;
}

}  // namespace

template <typename Save>
void Window::save_all(std::size_t count, fs::path folder, Save save) {
    if (archive_job_.valid() && archive_job_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
    archive_done_ = 0u;
    archive_total_ = count;
    archive_folder_ = folder;
    archive_message_.clear();
    archive_job_ = std::async(std::launch::async, [this, count, save] {
        for (std::size_t i = 0u; i < count; ++i, ++archive_done_) save(i);
    });
}

// "Saving 12 of 400", then where they went, with a button to open the folder.
void Window::archive_note() {
    if (archive_job_.valid()) {
        if (archive_job_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            ImGui::ProgressBar(static_cast<float>(archive_done_) / static_cast<float>(std::max<std::size_t>(1u, archive_total_)),
                               {200 * scale_, 0}, ("Saving " + std::to_string(archive_done_) + " of " +
                                                    std::to_string(archive_total_)).c_str());
            return;
        }
        archive_job_.get();
        archive_message_ = "Saved " + std::to_string(archive_total_) + " to " + archive_folder_.string();
    }
    if (archive_message_.empty()) return;
    ImGui::TextColored(ImVec4(0.6f, 0.9f, 0.6f, 1.f), "%s", archive_message_.c_str());
    ImGui::SameLine();
    if (ImGui::SmallButton("Open folder")) {
#ifdef _WIN32
        open_url(archive_folder_.string());
#else
        open_url("file://" + archive_folder_.string());
#endif
    }
}

void Window::play_sound(const SoundEntry &entry) {
    sound_name_ = entry.name;
    sound_where_ = entry.where;
    stop_sound();
    if (!mixer_ || !mixer_->open()) return;
    const std::optional<std::string> bytes = read_disc_file(entry.file);
    const std::optional<Sound> sound = bytes ? decode_sound(*bytes) : std::nullopt;
    if (!sound) return;
    const std::vector<float> samples = sound_for_mixer(*sound);
    mixer_->movie_clear();
    mixer_->set_movie_paused(false);
    mixer_->movie_push(samples.data(), samples.size() / 2u);
    sound_frames_ = samples.size() / 2u;
    sound_playing_ = true;
}

void Window::stop_sound() {
    if (!sound_playing_) return;
    sound_playing_ = false;
    if (mixer_) mixer_->movie_clear();
}

// Every sound on the disc: a list on the left (search, kind), the picked one on the right.
void Window::sound_page() {
    if (sounds_ == nullptr) sounds_ = std::make_unique<SoundLibrary>(psp_game());
    const ImGuiViewport *view = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(view->Pos);
    ImGui::SetNextWindowSize(view->Size);
    ImGui::Begin("Sounds", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    if (ImGui::Button("Back") || (ImGui::IsKeyPressed(ImGuiKey_Escape) && !ImGui::IsAnyItemActive())) {
        sounds_open_ = false;
        stop_sound();
    }
    ImGui::SameLine();
    if (step_font != nullptr) ImGui::PushFont(step_font);
    ImGui::TextUnformatted("Sound test");
    if (step_font != nullptr) ImGui::PopFont();
    if (!sounds_->ready()) {
        ImGui::TextDisabled("Reading the disc...");
        ImGui::ProgressBar(sounds_->progress());
        ImGui::End();
        return;
    }
    static const char *const kGroups[] = {"Everything", "Music", "Voices (English)", "Voices (German)", "Effects"};
    const std::string filter = lower_text(sound_filter_);
    std::vector<const SoundEntry *> shown;
    for (const SoundEntry &entry : sounds_->entries()) {
        if (sound_group_ != 0 && entry.group != kGroups[sound_group_]) continue;
        if (!filter.empty() && lower_text(entry.name).find(filter) == std::string::npos &&
            lower_text(entry.where).find(filter) == std::string::npos)
            continue;
        shown.push_back(&entry);
    }
    const auto at = std::find_if(shown.begin(), shown.end(), [&](const SoundEntry *e) {
        return e->name == sound_name_ && e->where == sound_where_;
    });
    // When one ends: the next, if asked.
    if (sound_playing_ && mixer_ && mixer_->movie_queued() == 0u) {
        sound_playing_ = false;
        if (sound_autoplay_ && at != shown.end() && at + 1 != shown.end()) play_sound(**(at + 1));
    }

    const float list_width = std::max(320 * scale_, view->Size.x * 0.34f);
    ImGui::BeginChild("list", {list_width, 0}, ImGuiChildFlags_Borders);
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##filter", "Search (name or place)", sound_filter_, sizeof(sound_filter_));
    ImGui::SetNextItemWidth(-1);
    ImGui::Combo("##group", &sound_group_, kGroups, IM_ARRAYSIZE(kGroups));
    ImGui::TextDisabled("%zu of %zu", shown.size(), sounds_->entries().size());
    ImGui::BeginChild("names");
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(shown.size()));
    const SoundEntry *chosen = nullptr;
    while (clipper.Step())
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
            const SoundEntry &entry = *shown[i];
            ImGui::PushID(i);
            const bool picked = entry.name == sound_name_ && entry.where == sound_where_;
            if (ImGui::Selectable(entry.name.c_str(), picked, ImGuiSelectableFlags_AllowDoubleClick)) chosen = &entry;
            ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - 56 * scale_);
            ImGui::TextDisabled("%5.1f s", entry.seconds);
            if (ImGui::IsItemHovered() || ImGui::IsItemFocused()) ImGui::SetTooltip("%s\n%s", entry.group.c_str(), entry.where.c_str());
            ImGui::PopID();
        }
    if (!shown.empty() && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !ImGui::IsAnyItemActive()) {
        if (ImGui::IsKeyPressed(ImGuiKey_DownArrow) && at != shown.end() && at + 1 != shown.end()) chosen = *(at + 1);
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow) && at != shown.end() && at != shown.begin()) chosen = *(at - 1);
    }
    ImGui::EndChild();
    ImGui::EndChild();
    if (chosen != nullptr) play_sound(*chosen);

    ImGui::SameLine();
    ImGui::BeginChild("sound", {0, 0}, ImGuiChildFlags_Borders);
    const SoundEntry *entry = at != shown.end() ? *at : nullptr;
    if (entry == nullptr)
        for (const SoundEntry &e : sounds_->entries())
            if (e.name == sound_name_ && e.where == sound_where_) entry = &e;
    if (entry == nullptr) {
        ImGui::TextWrapped("Pick a sound to hear it: the levels' music, every line of dialogue in English and German, "
                           "and the sound effects, the mini games' included. Up and down walk the list.");
    } else {
        if (step_font != nullptr) ImGui::PushFont(step_font);
        ImGui::TextUnformatted(entry->name.c_str());
        if (step_font != nullptr) ImGui::PopFont();
        ImGui::TextDisabled("%s  ·  %s", entry->group.c_str(), entry->where.c_str());
        ImGui::TextDisabled("%.1f seconds, %u Hz, mono (PSP ADPCM)", entry->seconds, entry->rate);
        const float progress = sound_playing_ && sound_frames_ != 0u && mixer_
            ? std::min(1.f, static_cast<float>(mixer_->movie_played()) / static_cast<float>(sound_frames_)) : 0.f;
        ImGui::ProgressBar(progress, {-1, 0}, "");
        if (ImGui::Button(sound_playing_ ? "Stop" : "Play")) {
            if (sound_playing_) stop_sound();
            else play_sound(*entry);
        }
        ImGui::SameLine();
        ImGui::Checkbox("Play the list through", &sound_autoplay_);
        ImGui::SetItemTooltip("When one ends, the next in the list plays.");
        const fs::path folder = where_.data / "exports" / "sounds";
        if (ImGui::Button("Save as WAV")) {
            const std::optional<std::string> bytes = read_disc_file(entry->file);
            const std::optional<Sound> sound = bytes ? decode_sound(*bytes) : std::nullopt;
            const fs::path file = folder / file_stem(entry->group) / (file_stem(entry->name) + ".wav");
            if (sound) {
                const std::string wave = wave_file(*sound);
                if (write_bytes(file, wave.data(), wave.size())) {
                    archive_folder_ = file.parent_path();
                    archive_message_ = "Saved " + file.string();
                }
            }
        }
        ImGui::SameLine();
        if (ImGui::Button(("Save all " + std::to_string(shown.size()) + " as WAV").c_str())) {
            std::vector<SoundEntry> list;
            for (const SoundEntry *e : shown) list.push_back(*e);
            save_all(list.size(), folder, [list, folder](std::size_t i) {
                const std::optional<std::string> bytes = read_disc_file(list[i].file);
                const std::optional<Sound> sound = bytes ? decode_sound(*bytes) : std::nullopt;
                if (!sound) return;
                const std::string wave = wave_file(*sound);
                write_bytes(folder / file_stem(list[i].group) / (file_stem(list[i].name) + ".wav"), wave.data(), wave.size());
            });
        }
        ImGui::SetItemTooltip("Every sound the list shows, in %s, a folder per kind.", folder.string().c_str());
    }
    archive_note();
    ImGui::EndChild();
    ImGui::End();
}

void Window::show_texture(const TextureEntry &entry, std::size_t package) {
    texture_name_ = entry.name;
    texture_package_ = std::min(package, entry.files.size() - 1u);
    texture_format_.clear();
    texture_ = decode_picture(entry.files[texture_package_], &texture_format_);
    if (texture_view_ != nullptr) SDL_DestroyTexture(texture_view_);
    texture_view_ = nullptr;
    if (texture_) {
        texture_view_ = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, texture_->width, texture_->height);
        if (texture_view_ != nullptr) {
            SDL_UpdateTexture(texture_view_, nullptr, texture_->rgba.data(), texture_->width * 4);
            SDL_SetTextureBlendMode(texture_view_, SDL_BLENDMODE_BLEND);
            SDL_SetTextureScaleMode(texture_view_, SDL_ScaleModeNearest);
        }
    }
    texture_gallery_ = false;
}

SDL_Texture *Window::thumbnail(const TextureEntry &entry) {
    const auto found = thumbnails_.find(entry.name);
    if (found != thumbnails_.end()) return found->second;
    if (thumbnails_.size() > 600u) drop_thumbnails();
    SDL_Texture *texture = nullptr;
    if (const std::optional<ModelTexture> picture = decode_picture(entry.files.front())) {
        texture = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, picture->width, picture->height);
        if (texture != nullptr) {
            SDL_UpdateTexture(texture, nullptr, picture->rgba.data(), picture->width * 4);
            SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
        }
    }
    thumbnails_[entry.name] = texture;
    return texture;
}

void Window::drop_thumbnails() {
    for (auto &[name, texture] : thumbnails_)
        if (texture != nullptr) SDL_DestroyTexture(texture);
    thumbnails_.clear();
}

namespace {
// A checkerboard behind transparent pixels.
void checkerboard(ImDrawList *draw, ImVec2 a, ImVec2 b, float cell) {
    draw->AddRectFilled(a, b, IM_COL32(70, 70, 78, 255));
    for (float y = a.y; y < b.y; y += cell)
        for (float x = a.x + (static_cast<int>((y - a.y) / cell) % 2 == 0 ? 0.f : cell); x < b.x; x += cell * 2.f)
            draw->AddRectFilled({x, y}, {std::min(x + cell, b.x), std::min(y + cell, b.y)}, IM_COL32(100, 100, 110, 255));
}
}  // namespace

// Every picture on the disc: a list on the left, a gallery or the picked one on the right.
void Window::texture_page() {
    if (textures_ == nullptr) textures_ = std::make_unique<TextureLibrary>(psp_game() / "USRDIR" / "pkg");
    const ImGuiViewport *view = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(view->Pos);
    ImGui::SetNextWindowSize(view->Size);
    ImGui::Begin("Textures", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    if (ImGui::Button("Back") || (ImGui::IsKeyPressed(ImGuiKey_Escape) && !ImGui::IsAnyItemActive())) {
        textures_open_ = false;
        drop_thumbnails();
    }
    ImGui::SameLine();
    if (step_font != nullptr) ImGui::PushFont(step_font);
    ImGui::TextUnformatted("Textures");
    if (step_font != nullptr) ImGui::PopFont();
    if (!textures_->ready()) {
        ImGui::TextDisabled("Reading the disc...");
        ImGui::ProgressBar(textures_->progress());
        ImGui::End();
        return;
    }
    const std::string filter = lower_text(texture_filter_);
    std::vector<const TextureEntry *> shown;
    for (const TextureEntry &entry : textures_->entries()) {
        const bool kind = texture_kind_ == 0 || std::any_of(entry.files.begin(), entry.files.end(), [&](const DiscFile &f) {
            return texture_kind(f.path.filename().string()) == texture_kind_;
        });
        if (!kind) continue;
        if (!filter.empty() && entry.name.find(filter) == std::string::npos &&
            std::none_of(entry.files.begin(), entry.files.end(), [&](const DiscFile &f) {
                return lower_text(f.path.filename().string()).find(filter) != std::string::npos;
            }))
            continue;
        shown.push_back(&entry);
    }
    const auto at = std::find_if(shown.begin(), shown.end(), [&](const TextureEntry *e) { return e->name == texture_name_; });

    const float list_width = std::max(260 * scale_, view->Size.x * 0.24f);
    ImGui::BeginChild("list", {list_width, 0}, ImGuiChildFlags_Borders);
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##filter", "Search (name or package)", texture_filter_, sizeof(texture_filter_));
    ImGui::SetNextItemWidth(-1);
    if (ImGui::Combo("##kind", &texture_kind_, kTextureKinds, IM_ARRAYSIZE(kTextureKinds))) texture_gallery_ = true;
    ImGui::TextDisabled("%zu of %zu", shown.size(), textures_->entries().size());
    ImGui::BeginChild("names");
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(shown.size()));
    const TextureEntry *chosen = nullptr;
    while (clipper.Step())
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
            const TextureEntry &entry = *shown[i];
            if (ImGui::Selectable(entry.name.c_str(), entry.name == texture_name_ && !texture_gallery_)) chosen = &entry;
            if (ImGui::IsItemHovered()) {
                std::string where;
                for (const DiscFile &f : entry.files) where += (where.empty() ? "" : ", ") + f.path.filename().string();
                ImGui::SetTooltip("%s", where.c_str());
            }
        }
    if (!shown.empty() && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !ImGui::IsAnyItemActive()) {
        if (ImGui::IsKeyPressed(ImGuiKey_DownArrow) && at != shown.end() && at + 1 != shown.end()) chosen = *(at + 1);
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow) && at != shown.end() && at != shown.begin()) chosen = *(at - 1);
    }
    ImGui::EndChild();
    ImGui::EndChild();
    if (chosen != nullptr) show_texture(*chosen);

    ImGui::SameLine();
    ImGui::BeginChild("picture", {0, 0}, ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    const fs::path folder = where_.data / "exports" / "textures";
    if (ImGui::RadioButton("Gallery", texture_gallery_)) texture_gallery_ = true;
    ImGui::SameLine();
    ImGui::BeginDisabled(texture_name_.empty());
    if (ImGui::RadioButton("Picture", !texture_gallery_)) texture_gallery_ = false;
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button(("Save all " + std::to_string(shown.size()) + " as PNG").c_str())) {
        std::vector<TextureEntry> list;
        for (const TextureEntry *e : shown) list.push_back(*e);
        save_all(list.size(), folder, [list, folder](std::size_t i) {
            for (const DiscFile &file : list[i].files) {
                const std::optional<ModelTexture> picture = decode_picture(file);
                if (!picture) continue;
                const std::vector<std::uint8_t> png = encode_png(*picture);
                const std::string stem = list[i].name.substr(0u, list[i].name.rfind('.'));
                write_bytes(folder / file_stem(file.path.stem().string()) / (file_stem(stem) + ".png"), png.data(), png.size());
            }
        });
    }
    ImGui::SetItemTooltip("Every picture the list shows (each package's copy), in %s, a folder per package.", folder.string().c_str());
    archive_note();
    if (texture_gallery_) {
        // Thumbnails, a few new ones a frame.
        ImGui::BeginChild("gallery");
        const float cell = 120.f * scale_, pad = ImGui::GetStyle().ItemSpacing.x;
        const int columns = std::max(1, static_cast<int>((ImGui::GetContentRegionAvail().x + pad) / (cell + pad)));
        const int rows = (static_cast<int>(shown.size()) + columns - 1) / columns;
        int made = 0;
        ImGuiListClipper grid;
        grid.Begin(rows, cell + ImGui::GetTextLineHeightWithSpacing() + pad);
        while (grid.Step())
            for (int row = grid.DisplayStart; row < grid.DisplayEnd; ++row)
                for (int column = 0; column < columns; ++column) {
                    const std::size_t index = static_cast<std::size_t>(row * columns + column);
                    if (index >= shown.size()) break;
                    const TextureEntry &entry = *shown[index];
                    if (column > 0) ImGui::SameLine();
                    ImGui::BeginGroup();
                    const ImVec2 corner = ImGui::GetCursorScreenPos();
                    ImGui::PushID(static_cast<int>(index));
                    if (ImGui::InvisibleButton("thumb", {cell, cell})) chosen = &entry;
                    ImGui::PopID();
                    ImDrawList *draw = ImGui::GetWindowDrawList();
                    const bool known = thumbnails_.contains(entry.name);
                    SDL_Texture *texture = known || made < 12 ? (known ? thumbnails_[entry.name] : (++made, thumbnail(entry))) : nullptr;
                    int w = 0, h = 0;
                    if (texture != nullptr) SDL_QueryTexture(texture, nullptr, nullptr, &w, &h);
                    if (w > 0 && h > 0) {
                        const float fit = std::min(cell / w, cell / h);
                        const ImVec2 a{corner.x + (cell - w * fit) / 2.f, corner.y + (cell - h * fit) / 2.f};
                        const ImVec2 b{a.x + w * fit, a.y + h * fit};
                        checkerboard(draw, a, b, 8.f * scale_);
                        draw->AddImage(reinterpret_cast<ImTextureID>(texture), a, b);
                    } else {
                        draw->AddRect(corner, {corner.x + cell, corner.y + cell}, IM_COL32(80, 100, 120, 255));
                    }
                    if (ImGui::IsItemHovered()) {
                        draw->AddRect(corner, {corner.x + cell, corner.y + cell}, IM_COL32(255, 215, 100, 255), 0.f, 0, 2.f);
                        ImGui::SetTooltip("%s  %dx%d", entry.name.c_str(), w, h);
                    }
                    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + cell);
                    std::string label = entry.name.substr(0u, entry.name.rfind('.'));
                    if (label.size() > 16u) label = label.substr(0u, 15u) + "~";
                    ImGui::TextDisabled("%s", label.c_str());
                    ImGui::PopTextWrapPos();
                    ImGui::EndGroup();
                }
        ImGui::EndChild();
        if (chosen != nullptr) show_texture(*chosen);
    } else if (texture_ && texture_view_ != nullptr) {
        const auto entry = std::find_if(textures_->entries().begin(), textures_->entries().end(),
                                        [&](const TextureEntry &e) { return e.name == texture_name_; });
        ImGui::TextDisabled("%s   %dx%d, %s", texture_name_.c_str(), texture_->width, texture_->height, texture_format_.c_str());
        if (entry != textures_->entries().end() && entry->files.size() > 1u) {
            ImGui::SameLine();
            ImGui::SetNextItemWidth(170 * scale_);
            if (ImGui::BeginCombo("##package", entry->files[texture_package_].path.filename().string().c_str())) {
                for (std::size_t i = 0u; i < entry->files.size(); ++i)
                    if (ImGui::Selectable(entry->files[i].path.filename().string().c_str(), i == texture_package_)) {
                        show_texture(*entry, i);
                        break;
                    }
                ImGui::EndCombo();
            }
            ImGui::SetItemTooltip("It is in %zu packages; each may hold another version of it.", entry->files.size());
        } else if (entry != textures_->entries().end()) {
            ImGui::SameLine();
            ImGui::TextDisabled("in %s", entry->files.front().path.filename().string().c_str());
        }
        if (ImGui::Button("Save as PNG") && entry != textures_->entries().end()) {
            const std::vector<std::uint8_t> png = encode_png(*texture_);
            const DiscFile &file = entry->files[texture_package_];
            const fs::path out = folder / file_stem(file.path.stem().string()) /
                                 (file_stem(texture_name_.substr(0u, texture_name_.rfind('.'))) + ".png");
            if (write_bytes(out, png.data(), png.size())) {
                archive_folder_ = out.parent_path();
                archive_message_ = "Saved " + out.string();
            }
        }
        ImGui::SameLine();
        ImGui::Checkbox("Actual size", &texture_actual_size_);
        const bool has_sheets = entry != textures_->entries().end() && !entry->sheets.empty();
        if (has_sheets) {
            ImGui::SameLine();
            ImGui::Checkbox("Sprites", &texture_sprites_);
            std::string names;
            std::size_t count = 0u;
            for (const SpriteSheet &sheet : entry->sheets) {
                names += (names.empty() ? "" : ", ") + sheet.name;
                count += sheet.sprites.size();
            }
            ImGui::SetItemTooltip("The %zu sprites the game cuts from it (%s).", count, names.c_str());
        }
        // The picture, fitted (whole pixels when it is small) or at its size, on a checkerboard.
        const ImVec2 room = ImGui::GetContentRegionAvail();
        float fit = std::min(room.x / texture_->width, room.y / texture_->height);
        if (fit >= 1.f) fit = std::floor(fit);
        if (texture_actual_size_) fit = 1.f;
        const ImVec2 size{texture_->width * fit, texture_->height * fit};
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        const ImVec2 a{origin.x + std::max(0.f, (room.x - size.x) / 2.f), origin.y + std::max(0.f, (room.y - size.y) / 2.f)};
        const ImVec2 b{a.x + size.x, a.y + size.y};
        ImDrawList *draw = ImGui::GetWindowDrawList();
        draw->PushClipRect(origin, {origin.x + room.x, origin.y + room.y}, true);
        checkerboard(draw, a, b, 12.f * scale_);
        draw->AddImage(reinterpret_cast<ImTextureID>(texture_view_), a, b);
        if (has_sheets && texture_sprites_)
            for (const SpriteSheet &sheet : entry->sheets)
                for (const auto &uv : sheet.sprites)
                    draw->AddRect({a.x + uv[0] * size.x, a.y + uv[1] * size.y}, {a.x + uv[2] * size.x, a.y + uv[3] * size.y},
                                  IM_COL32(255, 215, 100, 200));
        draw->PopClipRect();
    } else if (!texture_name_.empty()) {
        ImGui::TextDisabled("%s cannot be shown.", texture_name_.c_str());
    }
    ImGui::EndChild();
    ImGui::End();
}

// ---- The text browser (texts.hpp)

namespace {

// What a text file holds, for people.
std::string text_file_title(const std::string &name) {
    static const std::map<std::string, std::string> titles = {
        {"cine", "Cutscenes"}, {"credits", "Credits"}, {"global", "Everywhere (hints, pickups)"}, {"hub", "SpongeBob's house"},
        {"mnu", "Menus"}, {"strmenus", "Menus and mini games"}, {"nam", "Names"}, {"sl01", "Jellyfish Fields"},
        {"sl02", "Sandy's treedome"}, {"sl03", "Bikini Bottom"}, {"sl04", "Becoming a fry cook"},
        {"sl05", "Santa! Santa!! SANTA!!!"}, {"sl06", "Mermaidman and Barnacleboy"}, {"sl07", "Rock Bottom"},
        {"sl08", "Kara-TAY with Sandy"}, {"sl09", "Krusty Krab"}, {"sbb1", "Boss: pretending to be tuff"},
        {"sbb2", "Boss: Squidward's patty"}, {"sbb3", "Boss: Plankton"}};
    const auto found = titles.find(name);
    return found != titles.end() ? found->second + " (" + name + ")" : name;
}

std::string csv_field(const std::string &text) {
    std::string out = "\"";
    for (const char c : text) out += c == '"' ? std::string("\"\"") : std::string(1, c);
    return out + "\"";
}

}  // namespace

// The sprite a text names ([[i sheet.spx N]]), from the texture gallery's sheets.
bool Window::sprite_icon(const std::string &sheet, int index, SDL_Texture *&texture, ImVec2 &uv0, ImVec2 &uv1) {
    if (textures_ == nullptr || !textures_->ready()) return false;
    const std::string wanted = lower_text(sheet);
    for (const TextureEntry &entry : textures_->entries())
        for (const SpriteSheet &s : entry.sheets) {
            if (lower_text(s.name) != wanted || index < 0 || static_cast<std::size_t>(index) >= s.sprites.size()) continue;
            texture = thumbnail(entry);
            if (texture == nullptr) return false;
            const auto &uv = s.sprites[static_cast<std::size_t>(index)];
            uv0 = {uv[0], uv[1]};  // v counts from the top of the upright picture
            uv1 = {uv[2], uv[3]};
            return true;
        }
    return false;
}

// A line of the game's text with its markup: {n} breaks the line, {i:NAME} is a button's
// picture (shown by name), [[i sheet.spx N]] a sprite (drawn).
void Window::rich_text(const std::string &text) {
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 3 * scale_));
    const float avail = ImGui::GetContentRegionAvail().x, space = ImGui::CalcTextSize(" ").x;
    const float height = ImGui::GetTextLineHeight();
    float x = 0.f;
    bool first = true;
    const auto place = [&](float width) {
        if (!first && x + space + width <= avail) {
            ImGui::SameLine(0.f, space);
            x += space + width;
        } else {
            x = width;
        }
        first = false;
    };
    std::size_t at = 0u;
    std::string word;
    const auto flush = [&] {
        if (word.empty()) return;
        place(ImGui::CalcTextSize(word.c_str()).x);
        ImGui::TextUnformatted(word.c_str());
        word.clear();
    };
    while (at < text.size()) {
        if (text.compare(at, 3u, "{n}") == 0) {
            flush();
            if (first) ImGui::Dummy({0.f, height});
            first = true;
            at += 3u;
        } else if (text.compare(at, 3u, "{i:") == 0 && text.find('}', at) != std::string::npos) {
            flush();
            const std::size_t end = text.find('}', at);
            std::string name = text.substr(at + 3u, end - at - 3u);
            if (const std::size_t cut = name.rfind("NAVHELP_"); cut != std::string::npos) name = name.substr(cut + 8u);
            name = "[" + name + "]";
            place(ImGui::CalcTextSize(name.c_str()).x);
            ImGui::TextColored({1.f, 0.8f, 0.4f, 1.f}, "%s", name.c_str());
            at = end + 1u;
        } else if (text.compare(at, 4u, "[[i ") == 0 && text.find("]]", at) != std::string::npos) {
            flush();
            const std::size_t end = text.find("]]", at);
            const std::string inside = text.substr(at + 4u, end - at - 4u);
            const std::size_t gap = inside.find(' ');
            SDL_Texture *texture = nullptr;
            ImVec2 uv0, uv1;
            const std::string sheet = inside.substr(0u, gap);
            const int index = gap == std::string::npos ? 0 : std::atoi(inside.c_str() + gap + 1u);
            if (sprite_icon(sheet, index, texture, uv0, uv1)) {
                int w = 0, h = 0;
                SDL_QueryTexture(texture, nullptr, nullptr, &w, &h);
                const float sw = std::abs(uv1.x - uv0.x) * w, sh = std::abs(uv1.y - uv0.y) * h;
                const float size = height * 1.6f, width = sh > 0.f ? size * sw / sh : size;
                place(width);
                ImGui::Image(reinterpret_cast<ImTextureID>(texture), {width, size}, uv0, uv1);
                ImGui::SetItemTooltip("%s, sprite %d", sheet.c_str(), index);
            } else {
                place(ImGui::CalcTextSize("[icon]").x);
                ImGui::TextColored({1.f, 0.8f, 0.4f, 1.f}, "[icon]");
            }
            at = end + 2u;
        } else if (text[at] == ' ') {
            flush();
            ++at;
        } else {
            word += text[at++];
        }
    }
    flush();
    if (first && text.empty()) ImGui::TextDisabled("(none)");
    ImGui::PopStyleVar();
}

void Window::text_page() {
    if (texts_ == nullptr) texts_ = std::make_unique<TextLibrary>(psp_game() / "USRDIR" / "pkg");
    if (textures_ == nullptr) textures_ = std::make_unique<TextureLibrary>(psp_game() / "USRDIR" / "pkg");  // for the sprites
    if (sounds_ == nullptr) sounds_ = std::make_unique<SoundLibrary>(psp_game());  // for the voices
    const ImGuiViewport *view = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(view->Pos);
    ImGui::SetNextWindowSize(view->Size);
    ImGui::Begin("Text", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    if (ImGui::Button("Back") || (ImGui::IsKeyPressed(ImGuiKey_Escape) && !ImGui::IsAnyItemActive())) {
        texts_open_ = false;
        stop_sound();
    }
    ImGui::SameLine();
    if (step_font != nullptr) ImGui::PushFont(step_font);
    ImGui::TextUnformatted("Text and scripts");
    if (step_font != nullptr) ImGui::PopFont();
    if (!texts_->ready()) {
        ImGui::TextDisabled("Reading the disc...");
        ImGui::End();
        return;
    }
    if (sound_playing_ && mixer_ && mixer_->movie_queued() == 0u) sound_playing_ = false;
    if (ImGui::BeginTabBar("kind")) {
        if (ImGui::BeginTabItem("Text", nullptr, text_scripts_tab_ ? 0 : (text_tab_once_ ? ImGuiTabItemFlags_SetSelected : 0))) {
            text_lines_tab();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Scripts", nullptr, text_scripts_tab_ ? (text_tab_once_ ? ImGuiTabItemFlags_SetSelected : 0) : 0)) {
            text_scripts_tab();
            ImGui::EndTabItem();
        }
        text_tab_once_ = false;
        ImGui::EndTabBar();
    }
    ImGui::End();
}

void Window::text_lines_tab() {
    const std::vector<TextFile> &files = texts_->files();
    std::size_t total = 0u;
    for (const TextFile &file : files) total += file.lines.size();

    // What the list shows.
    const std::string filter = lower_text(text_filter_);
    std::vector<std::pair<const TextFile *, const TextLine *>> shown;
    for (std::size_t i = 0u; i < files.size(); ++i) {
        if (text_file_ >= 0 && static_cast<int>(i) != text_file_) continue;
        for (const TextLine &line : files[i].lines) {
            if (text_voiced_only_ && line.voice.empty()) continue;
            if (!filter.empty()) {
                bool hit = lower_text(line.key).find(filter) != std::string::npos;
                for (const std::string &t : line.text) hit = hit || lower_text(t).find(filter) != std::string::npos;
                if (!hit) continue;
            }
            shown.emplace_back(&files[i], &line);
        }
    }
    const auto at = std::find_if(shown.begin(), shown.end(), [&](const auto &p) {
        return p.first->name == text_line_file_ && p.second->key == text_line_key_;
    });

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16 * scale_, 12 * scale_));
    ImGui::BeginChild("lines", {ImGui::GetContentRegionAvail().x * 0.45f, 0}, ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::SetNextItemWidth(-1);
    const std::string all = "All the text (" + std::to_string(total) + " lines)";
    if (ImGui::BeginCombo("##file", text_file_ < 0 ? all.c_str() : text_file_title(files[static_cast<std::size_t>(text_file_)].name).c_str())) {
        if (ImGui::Selectable(all.c_str(), text_file_ < 0)) text_file_ = -1;
        for (std::size_t i = 0u; i < files.size(); ++i)
            if (ImGui::Selectable((text_file_title(files[i].name) + " (" + std::to_string(files[i].lines.size()) + ")").c_str(),
                                  text_file_ == static_cast<int>(i)))
                text_file_ = static_cast<int>(i);
        ImGui::EndCombo();
    }
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##filter", "Search (any language, or a key)", text_filter_, sizeof(text_filter_));
    ImGui::SetNextItemWidth(160 * scale_);
    ImGui::Combo("##language", &text_language_, kTextLanguageNames.data(), static_cast<int>(kTextLanguageNames.size()));
    ImGui::SameLine();
    ImGui::Checkbox("With a voice", &text_voiced_only_);
    ImGui::SetItemTooltip("Only the lines a script plays a recording for.");
    ImGui::TextDisabled("%zu lines", shown.size());
    ImGui::SameLine();
    const fs::path folder = where_.data / "exports" / "text";
    if (ImGui::SmallButton("Save as CSV")) {
        const fs::path file = folder / ((text_file_ >= 0 ? files[static_cast<std::size_t>(text_file_)].name : std::string("all")) +
                                        (filter.empty() ? "" : "-search") + ".csv");
        std::string csv = "\xEF\xBB\xBF" "file,key";  // a BOM, for spreadsheets
        for (const char *language : kTextLanguages) csv += std::string(",") + language;
        csv += ",voice\n";
        for (const auto &[f, line] : shown) {
            csv += csv_field(f->name) + "," + csv_field(line->key);
            for (const std::string &t : line->text) csv += "," + csv_field(t);
            csv += "," + csv_field(line->voice) + "\n";
        }
        if (write_bytes(file, csv.data(), csv.size())) {
            archive_folder_ = folder;
            archive_message_ = "Saved " + file.string();
        }
    }
    ImGui::SetItemTooltip("The lines the list shows, in every language, to open in a spreadsheet (in %s).", folder.string().c_str());
    ImGui::BeginChild("names");
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(shown.size()));
    const std::pair<const TextFile *, const TextLine *> *chosen = nullptr;
    while (clipper.Step())
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
            const auto &[f, line] = shown[static_cast<std::size_t>(i)];
            ImGui::PushID(i);
            const bool picked = f->name == text_line_file_ && line->key == text_line_key_;
            const std::string &t = line->text[static_cast<std::size_t>(text_language_)];
            std::string label = t.empty() ? line->key : t;
            for (std::size_t p; (p = label.find("{n}")) != std::string::npos;) label.replace(p, 3u, " ");
            if (label.size() > 160u) label = label.substr(0u, 157u) + "...";
            if (ImGui::Selectable(((line->voice.empty() ? "" : "\xE2\x80\xA2 ") + label).c_str(), picked)) chosen = &shown[static_cast<std::size_t>(i)];
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", line->key.c_str());
            ImGui::PopID();
        }
    if (!shown.empty() && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !ImGui::IsAnyItemActive()) {
        if (ImGui::IsKeyPressed(ImGuiKey_DownArrow) && at != shown.end() && at + 1 != shown.end()) chosen = &*(at + 1);
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow) && at != shown.end() && at != shown.begin()) chosen = &*(at - 1);
    }
    ImGui::EndChild();
    ImGui::EndChild();
    if (chosen != nullptr) {
        text_line_file_ = chosen->first->name;
        text_line_key_ = chosen->second->key;
    }

    ImGui::SameLine();
    ImGui::BeginChild("line", {0, 0}, ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
    const TextLine *line = nullptr;
    for (const TextFile &f : files)
        if (f.name == text_line_file_)
            for (const TextLine &l : f.lines)
                if (l.key == text_line_key_) line = &l;
    if (line == nullptr) {
        ImGui::TextWrapped("Every line of text in the game, in its four languages: the dialogue, the hints, the menus, the "
                           "credits. Pick one to read it in all of them; the lines with a dot have a voice to hear.");
    } else {
        ImGui::TextDisabled("%s  ·  %s", text_file_title(text_line_file_).c_str(), line->key.c_str());
        // Its voice: the one a script pairs with it, else a sound named like it.
        const SoundEntry *voice = nullptr;
        if (sounds_ != nullptr && sounds_->ready()) {
            const std::string wanted = line->voice.empty() ? voice_key(line->key) : lower_text(line->voice);
            for (const SoundEntry &e : sounds_->entries()) {
                if (e.group != "Voices (English)") continue;
                if (line->voice.empty() ? voice_key(e.name) == wanted : lower_text(e.name) == wanted) voice = &e;
            }
        }
        if (voice != nullptr) {
            if (ImGui::Button(sound_playing_ && sound_name_ == voice->name ? "Stop" : "Hear it")) {
                if (sound_playing_ && sound_name_ == voice->name) stop_sound();
                else play_sound(*voice);
            }
            ImGui::SameLine();
            ImGui::TextDisabled("%s.wav, %.1f s", voice->name.c_str(), voice->seconds);
        }
        if (!line->scripts.empty()) {
            std::string list;
            for (const std::string &s : line->scripts) list += (list.empty() ? "" : ", ") + s;
            ImGui::TextDisabled("Used by %s", list.c_str());
        }
        for (std::size_t i = 0u; i < kTextLanguages.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            ImGui::SeparatorText(kTextLanguageNames[i]);
            if (reading_font != nullptr) ImGui::PushFont(reading_font);
            rich_text(line->text[i]);
            if (reading_font != nullptr) ImGui::PopFont();
            if (!line->text[i].empty() && ImGui::SmallButton("Copy")) ImGui::SetClipboardText(line->text[i].c_str());
            ImGui::PopID();
        }
    }
    archive_note();
    ImGui::EndChild();
    ImGui::PopStyleVar();
}

void Window::text_scripts_tab() {
    const std::vector<Script> &scripts = texts_->scripts();
    const ImGuiViewport *view = ImGui::GetMainViewport();
    ImGui::BeginChild("scripts", {std::max(220 * scale_, view->Size.x * 0.2f), 0}, ImGuiChildFlags_Borders);
    for (std::size_t i = 0u; i < scripts.size(); ++i) {
        if (ImGui::Selectable(scripts[i].name.c_str(), text_script_ == static_cast<int>(i))) text_script_ = static_cast<int>(i);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%zu functions, %zu instructions, %zu strings", scripts[i].functions, scripts[i].instructions,
                              scripts[i].strings.size());
    }
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("script", {0, 0}, ImGuiChildFlags_Borders);
    if (text_script_ < 0 || static_cast<std::size_t>(text_script_) >= scripts.size()) {
        ImGui::TextWrapped("The game's Lua scripts: what each level does, its cutscenes, its dialogue and when the voices "
                           "play. They are compiled, without their names or line numbers, so they show as a listing; "
                           "the strings they use are a quicker read.");
        archive_note();
        ImGui::EndChild();
        return;
    }
    const Script &script = scripts[static_cast<std::size_t>(text_script_)];
    if (ImGui::RadioButton("Listing", !text_strings_)) text_strings_ = false;
    ImGui::SameLine();
    if (ImGui::RadioButton("Strings", text_strings_)) text_strings_ = true;
    ImGui::SameLine();
    ImGui::SetNextItemWidth(220 * scale_);
    ImGui::InputTextWithHint("##find", "Only lines with...", script_filter_, sizeof(script_filter_));
    ImGui::SameLine();
    const fs::path folder = where_.data / "exports" / "scripts";
    if (ImGui::Button("Save all")) {
        std::error_code error;
        fs::create_directories(folder, error);
        for (const Script &s : scripts) write_bytes(folder / (s.name + ".txt"), s.listing.data(), s.listing.size());
        archive_folder_ = folder;
        archive_message_ = "Saved " + std::to_string(scripts.size()) + " listings to " + folder.string();
    }
    ImGui::SetItemTooltip("Every script's listing as text, in %s.", folder.string().c_str());
    archive_note();
    // The lines, split once per script.
    if (script_lines_of_ != script.name) {
        script_lines_.clear();
        for (std::size_t a = 0u; a < script.listing.size();) {
            std::size_t b = script.listing.find('\n', a);
            if (b == std::string::npos) b = script.listing.size();
            script_lines_.push_back(script.listing.substr(a, b - a));
            a = b + 1u;
        }
        script_lines_of_ = script.name;
    }
    const std::vector<std::string> &source = text_strings_ ? script.strings : script_lines_;
    const std::string filter = lower_text(script_filter_);
    std::vector<const std::string *> lines;
    for (const std::string &l : source)
        if (filter.empty() || lower_text(l).find(filter) != std::string::npos) lines.push_back(&l);
    ImGui::TextDisabled("%s: %zu functions, %zu instructions, %zu strings", script.name.c_str(), script.functions,
                        script.instructions, script.strings.size());
    ImGui::BeginChild("lines", {0, 0}, ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(lines.size()));
    while (clipper.Step())
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
            const std::string &l = *lines[static_cast<std::size_t>(i)];
            if (l.starts_with("function ")) ImGui::TextColored({1.f, 0.8f, 0.4f, 1.f}, "%s", l.c_str());
            else if (l.starts_with("--")) ImGui::TextDisabled("%s", l.c_str());
            else ImGui::TextUnformatted(l.c_str());
        }
    ImGui::EndChild();
    ImGui::EndChild();
}

// ---- The museum: every page about the game itself, in one place.

void Window::museum_page() {
    background();
    const ImGuiViewport *view = ImGui::GetMainViewport();
    ImGui::GetBackgroundDrawList()->AddRectFilled(view->Pos, {view->Pos.x + view->Size.x, view->Pos.y + view->Size.y},
                                                  IM_COL32(4, 16, 27, 210));
    ImGui::SetNextWindowPos(view->Pos);
    ImGui::SetNextWindowSize(view->Size);
    ImGui::SetNextWindowBgAlpha(0.f);
    ImGui::Begin("Museum", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    if (ImGui::Button("Back") || (ImGui::IsKeyPressed(ImGuiKey_Escape) && !ImGui::IsAnyItemActive())) museum_open_ = false;
    ImGui::SameLine();
    if (step_font != nullptr) ImGui::PushFont(step_font);
    ImGui::TextUnformatted("Museum");
    if (step_font != nullptr) ImGui::PopFont();
    ImGui::TextDisabled("Everything on your disc, to look at, listen to, read and keep.");
    struct Room {
        const char *name, *about;
        bool *open;
        bool shown;
    };
    const bool disc = fs::exists(psp_game() / "USRDIR" / "pkg");
    const Room rooms[] = {
        {"History", "The game's story on the PSP: how it was made, what it lost, what it kept, and how Ocean Crab came to be.", &history_open_, true},
        {"Models", "Every 3D model and level, cut ones included, to turn around and export for Blender.", &models_open_, disc},
        {"Sounds", "A sound test: the music, every line of dialogue in English and German, the sound effects.", &sounds_open_, disc},
        {"Textures", "Every picture: loading screens, menus, fonts, stickers, the levels' textures.", &textures_open_, disc},
        {"Text", "Every line of text in four languages, with its voice, and the game's Lua scripts.", &texts_open_, disc},
        {"Unused", "What the game ships but never shows: cut levels, sounds, pictures, text and the developers' leftovers.", &unused_open_, disc},
        {"Your collection", "Your own scans or photos of the box, the manual and the UMD, kept here.", &scans_open_, true},
    };
    const float pad = ImGui::GetStyle().ItemSpacing.x;
    const float width = ImGui::GetContentRegionAvail().x;
    const int columns = width > 900 * scale_ ? 3 : 2;
    const float card_w = (width - pad * static_cast<float>(columns - 1)) / static_cast<float>(columns), card_h = 96 * scale_;
    int column = 0;
    for (const Room &room : rooms) {
        if (!room.shown) continue;
        if (column > 0) ImGui::SameLine();
        ImGui::PushID(room.name);
        const ImVec2 corner = ImGui::GetCursorScreenPos();
        if (ImGui::InvisibleButton("room", {card_w, card_h})) *room.open = true;
        const bool hot = ImGui::IsItemHovered() || ImGui::IsItemFocused();
        ImDrawList *draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(corner, {corner.x + card_w, corner.y + card_h}, hot ? IM_COL32(32, 62, 86, 240) : IM_COL32(18, 40, 58, 230), 10.f * scale_);
        if (hot) draw->AddRect(corner, {corner.x + card_w, corner.y + card_h}, IM_COL32(255, 215, 100, 255), 10.f * scale_, 0, 2.f);
        const float inset = 16 * scale_;
        if (step_font != nullptr) ImGui::PushFont(step_font);
        draw->AddText(ImGui::GetFont(), ImGui::GetFontSize(), {corner.x + inset, corner.y + inset * 0.7f}, IM_COL32(255, 255, 255, 255), room.name);
        const float title_h = ImGui::GetFontSize();
        if (step_font != nullptr) ImGui::PopFont();
        draw->AddText(ImGui::GetFont(), ImGui::GetFontSize(), {corner.x + inset, corner.y + inset * 0.7f + title_h + 6 * scale_},
                      IM_COL32(170, 190, 205, 255), room.about, nullptr, card_w - inset * 2.f);
        ImGui::PopID();
        column = (column + 1) % columns;
    }
    ImGui::End();
}

// ---- Your collection (collection.hpp)

void Window::drop_collection_textures() {
    for (auto &[file, texture] : collection_thumbs_)
        if (texture != nullptr) SDL_DestroyTexture(texture);
    collection_thumbs_.clear();
    if (collection_view_ != nullptr) SDL_DestroyTexture(collection_view_);
    collection_view_ = nullptr;
    collection_view_of_.clear();
}

void Window::open_collection_item(int index) {
    collection_at_ = index;
    collection_zoom_ = 1.f;
    collection_pan_ = {0.f, 0.f};
    if (collection_view_ != nullptr) SDL_DestroyTexture(collection_view_);
    collection_view_ = nullptr;
    collection_view_of_.clear();
    if (index < 0) return;
    const fs::path file = collection_->items()[static_cast<std::size_t>(index)].file;
    collection_job_ = std::async(std::launch::async, [file] { return std::make_pair(file, load_png(file)); });
}

void Window::collection_page() {
    if (collection_ == nullptr) collection_ = std::make_unique<Collection>(where_.data / "collection");
    const ImGuiViewport *view = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(view->Pos);
    ImGui::SetNextWindowSize(view->Size);
    ImGui::Begin("Collection", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    const bool escape = ImGui::IsKeyPressed(ImGuiKey_Escape) && !ImGui::IsAnyItemActive();
    if (ImGui::Button("Back") || escape) {
        if (collection_at_ >= 0) {
            open_collection_item(-1);
        } else {
            scans_open_ = false;
            drop_collection_textures();
            collection_.reset();  // read again next time: the folder may have changed
            ImGui::End();
            return;
        }
    }
    ImGui::SameLine();
    if (step_font != nullptr) ImGui::PushFont(step_font);
    ImGui::TextUnformatted("Your collection");
    if (step_font != nullptr) ImGui::PopFont();
    ImGui::SameLine();
    if (ImGui::Button("Open folder")) {
#ifdef _WIN32
        open_url(collection_->folder().string());
#else
        open_url("file://" + collection_->folder().string());
#endif
    }
    ImGui::SameLine();
    if (ImGui::Button("Refresh")) {
        open_collection_item(-1);
        drop_collection_textures();
        collection_ = std::make_unique<Collection>(where_.data / "collection");
    }
    if (!collection_->ready()) {
        ImGui::TextDisabled("Reading your pictures...");
        ImGui::ProgressBar(collection_->progress());
        ImGui::End();
        return;
    }
    std::vector<CollectionItem> &items = collection_->items();
    if (items.empty()) {
        ImGui::Spacing();
        ImGui::PushTextWrapPos(std::min(view->Size.x - 80 * scale_, 720 * scale_));
        ImGui::TextUnformatted("Keep your own copy of the game here: scans or photos of the box, the manual, the UMD and "
                               "anything else that came with it. Put the pictures (PNG, JPEG or BMP) in this folder, in "
                               "subfolders if you like, and press Refresh:");
        ImGui::TextColored({1.f, 0.85f, 0.5f, 1.f}, "%s", collection_->folder().string().c_str());
        ImGui::TextDisabled("They are named by their file names (manual_page_2.jpg shows as \"Manual page 2\") and sorted by "
                            "them, so number the pages. Nothing leaves your computer.");
        ImGui::PopTextWrapPos();
        ImGui::End();
        return;
    }
    if (collection_job_.valid() && collection_job_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        auto [file, picture] = collection_job_.get();
        if (picture && collection_at_ >= 0 && items[static_cast<std::size_t>(collection_at_)].file == file) {
            const Image fitted = shrink(*picture, 8192);  // what a renderer takes
            collection_view_ = texture_of(fitted);
            collection_view_of_ = file;
        }
    }
    if (collection_at_ < 0) {
        ImGui::TextDisabled("%zu pictures. Click one to look at it closely.", items.size());
        ImGui::BeginChild("grid");
        const float cell = 180.f * scale_, pad = ImGui::GetStyle().ItemSpacing.x;
        const int columns = std::max(1, static_cast<int>((ImGui::GetContentRegionAvail().x + pad) / (cell + pad)));
        for (std::size_t i = 0u; i < items.size(); ++i) {
            CollectionItem &item = items[i];
            if (i % static_cast<std::size_t>(columns) != 0u) ImGui::SameLine();
            ImGui::BeginGroup();
            const ImVec2 corner = ImGui::GetCursorScreenPos();
            ImGui::PushID(static_cast<int>(i));
            if (ImGui::InvisibleButton("item", {cell, cell})) open_collection_item(static_cast<int>(i));
            ImGui::PopID();
            const bool hot = ImGui::IsItemHovered();
            ImDrawList *draw = ImGui::GetWindowDrawList();
            draw->AddRectFilled(corner, {corner.x + cell, corner.y + cell}, IM_COL32(18, 40, 58, 255), 6.f * scale_);
            SDL_Texture *&thumb = collection_thumbs_[item.file.string()];
            if (thumb == nullptr && item.thumbnail) thumb = texture_of(*item.thumbnail);
            if (thumb != nullptr && item.thumbnail) {
                const float fit = std::min(cell / item.thumbnail->width, cell / item.thumbnail->height);
                const ImVec2 a{corner.x + (cell - item.thumbnail->width * fit) / 2.f, corner.y + (cell - item.thumbnail->height * fit) / 2.f};
                draw->AddImage(reinterpret_cast<ImTextureID>(thumb), a, {a.x + item.thumbnail->width * fit, a.y + item.thumbnail->height * fit});
            } else {
                draw->AddText({corner.x + 10 * scale_, corner.y + cell / 2.f}, IM_COL32(200, 120, 100, 255), "Cannot be read");
            }
            if (hot) {
                draw->AddRect(corner, {corner.x + cell, corner.y + cell}, IM_COL32(255, 215, 100, 255), 6.f * scale_, 0, 2.f);
                ImGui::SetTooltip("%s\n%d x %d", item.file.filename().string().c_str(), item.width, item.height);
            }
            std::string label = item.title;
            if (label.size() > 24u) label = label.substr(0u, 23u) + "~";
            ImGui::TextDisabled("%s", label.c_str());
            ImGui::EndGroup();
        }
        ImGui::EndChild();
        ImGui::End();
        return;
    }
    // One picture: fitted, the wheel zooms where the mouse is, dragging moves it, arrows go to the next one.
    CollectionItem &item = items[static_cast<std::size_t>(collection_at_)];
    ImGui::Text("%s", item.title.c_str());
    ImGui::SameLine();
    ImGui::TextDisabled("%d of %zu  ·  %d x %d  ·  wheel: zoom, drag: move, double click: fit, arrows: next",
                        collection_at_ + 1, items.size(), item.width, item.height);
    if (!ImGui::IsAnyItemActive()) {
        if (ImGui::IsKeyPressed(ImGuiKey_RightArrow) && collection_at_ + 1 < static_cast<int>(items.size())) open_collection_item(collection_at_ + 1);
        else if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) && collection_at_ > 0) open_collection_item(collection_at_ - 1);
    }
    const ImVec2 origin = ImGui::GetCursorScreenPos(), room = ImGui::GetContentRegionAvail();
    ImGui::InvisibleButton("picture", room);
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList *draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(origin, {origin.x + room.x, origin.y + room.y}, IM_COL32(8, 20, 30, 255));
    SDL_Texture *texture = collection_view_of_ == item.file ? collection_view_ : nullptr;
    if (texture == nullptr) {
        // The thumbnail until the full picture is read.
        texture = collection_thumbs_[item.file.string()];
        if (collection_job_.valid()) draw->AddText({origin.x + 12 * scale_, origin.y + 12 * scale_}, IM_COL32(200, 200, 200, 255), "Loading...");
    }
    if (texture != nullptr && item.width > 0) {
        const float fit = std::min(room.x / item.width, room.y / item.height);
        const float scale = fit * collection_zoom_;
        const ImVec2 centre{origin.x + room.x / 2.f + collection_pan_.x, origin.y + room.y / 2.f + collection_pan_.y};
        if (hovered && ImGui::GetIO().MouseWheel != 0.f) {
            const float zoom = std::clamp(collection_zoom_ * std::pow(1.2f, ImGui::GetIO().MouseWheel), 1.f, 40.f);
            const ImVec2 mouse = ImGui::GetIO().MousePos;
            // Keep the point under the mouse where it is.
            const float k = zoom / collection_zoom_;
            collection_pan_.x = (centre.x - mouse.x) * k + mouse.x - (origin.x + room.x / 2.f);
            collection_pan_.y = (centre.y - mouse.y) * k + mouse.y - (origin.y + room.y / 2.f);
            collection_zoom_ = zoom;
            if (zoom <= 1.f) collection_pan_ = {0.f, 0.f};
        }
        if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
            collection_pan_.x += ImGui::GetIO().MouseDelta.x;
            collection_pan_.y += ImGui::GetIO().MouseDelta.y;
        }
        if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            collection_zoom_ = 1.f;
            collection_pan_ = {0.f, 0.f};
        }
        const float w = item.width * scale, h = item.height * scale;
        const ImVec2 c{origin.x + room.x / 2.f + collection_pan_.x, origin.y + room.y / 2.f + collection_pan_.y};
        draw->PushClipRect(origin, {origin.x + room.x, origin.y + room.y}, true);
        draw->AddImage(reinterpret_cast<ImTextureID>(texture), {c.x - w / 2.f, c.y - h / 2.f}, {c.x + w / 2.f, c.y + h / 2.f});
        draw->PopClipRect();
    } else if (!collection_job_.valid()) {
        draw->AddText({origin.x + 12 * scale_, origin.y + 12 * scale_}, IM_COL32(220, 140, 120, 255), "This picture cannot be read.");
    }
    ImGui::End();
}

// ---- Unused (unused.hpp): what the disc holds but nothing names.

static const char *level_note(const std::string &name);

void Window::unused_page() {
    if (unused_ == nullptr) unused_ = std::make_unique<UnusedLibrary>(psp_game(), where_.eboot());
    if (sounds_ == nullptr) sounds_ = std::make_unique<SoundLibrary>(psp_game());
    if (textures_ == nullptr) textures_ = std::make_unique<TextureLibrary>(psp_game() / "USRDIR" / "pkg");
    if (models_ == nullptr) models_ = std::make_unique<ModelLibrary>(psp_game() / "USRDIR" / "pkg", where_.eboot());
    const ImGuiViewport *view = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(view->Pos);
    ImGui::SetNextWindowSize(view->Size);
    ImGui::Begin("Unused", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    if (ImGui::Button("Back") || (ImGui::IsKeyPressed(ImGuiKey_Escape) && !ImGui::IsAnyItemActive())) {
        unused_open_ = false;
        stop_sound();
    }
    ImGui::SameLine();
    if (step_font != nullptr) ImGui::PushFont(step_font);
    ImGui::TextUnformatted("Unused");
    if (step_font != nullptr) ImGui::PopFont();
    if (!unused_->ready() || !sounds_->ready() || !textures_->ready() || !models_->ready()) {
        ImGui::TextDisabled("Reading the whole disc and the game's program, looking for what nothing names...");
        ImGui::ProgressBar(unused_->progress());
        ImGui::End();
        return;
    }
    if (sound_playing_ && mixer_ && mixer_->movie_queued() == 0u) sound_playing_ = false;
    ImGui::PushTextWrapPos(0.f);
    ImGui::TextDisabled("Found by reading every file and the game's program: these are named nowhere on the disc. The game "
                        "could still build a name as it runs, so a few may play after all.");
    ImGui::PopTextWrapPos();
    if (ImGui::BeginTabBar("unused")) {
        const ImGuiTabItemFlags pick = unused_tab_once_ ? ImGuiTabItemFlags_SetSelected : 0;
        if (ImGui::BeginTabItem("Levels", nullptr, unused_tab_ == 0 ? pick : 0)) {
            unused_levels_tab();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Sounds", nullptr, unused_tab_ == 1 ? pick : 0)) {
            unused_sounds_tab();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Textures", nullptr, unused_tab_ == 2 ? pick : 0)) {
            unused_textures_tab();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Models", nullptr, unused_tab_ == 3 ? pick : 0)) {
            std::size_t count = 0u;
            for (const ModelEntry &entry : models_->entries()) count += entry.named ? 0u : 1u;
            ImGui::PushTextWrapPos(std::min(ImGui::GetContentRegionAvail().x, 760 * scale_));
            ImGui::Text("%zu of the %zu models on the disc are named by no level, entity or the program.", count,
                        models_->entries().size());
            ImGui::TextDisabled("Many are pieces of the cut levels or older versions of a prop; some are whole characters "
                                "or objects the game never shows.");
            ImGui::PopTextWrapPos();
            if (ImGui::Button("Show them in Models")) {
                model_unnamed_only_ = true;
                models_open_ = true;
            }
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Developers' leftovers", nullptr, unused_tab_ == 4 ? pick : 0)) {
            unused_leftovers_tab();
            ImGui::EndTabItem();
        }
        unused_tab_once_ = false;
        ImGui::EndTabBar();
    }
    ImGui::End();
}

void Window::unused_levels_tab() {
    ImGui::PushTextWrapPos(0.f);
    ImGui::TextDisabled("Levels on the disc that the game never loads. The cut levels and Rock Bottom's beta scenery can "
                        "also be played: in the game, F1 › Game › Level select › Unused levels.");
    ImGui::PopTextWrapPos();
    ImGui::BeginChild("levels");
    // The playable ones first.
    std::vector<const LevelEntry *> levels;
    for (const LevelEntry &level : models_->levels()) levels.push_back(&level);
    std::stable_sort(levels.begin(), levels.end(), [](const LevelEntry *a, const LevelEntry *b) {
        const auto playable = [](const LevelEntry *l) {
            const std::string text = level_note(l->name);
            return text.starts_with("Cut level") || text.find("beta") != std::string::npos;
        };
        return playable(a) && !playable(b);
    });
    for (const LevelEntry *entry : levels) {
        const LevelEntry &level = *entry;
        const char *note = level_note(level.name);
        const std::string text = note != nullptr ? note : "";
        const bool unused = text.starts_with("Cut level") || text.find("unused") != std::string::npos ||
                            text.find("test track") != std::string::npos || text.find("prototype") != std::string::npos ||
                            text.find("old main menu") != std::string::npos;
        if (!unused) continue;
        ImGui::PushID(level.name.c_str());
        if (ImGui::Button("Look at it")) {
            pending_level_ = level.name;
            open_levels_tab_ = true;
            models_open_ = true;
        }
        ImGui::SameLine();
        ImGui::Text("%s", text.c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("%s, %u pieces", level.name.c_str(), level.pieces);
        ImGui::PopID();
    }
    ImGui::EndChild();
}

void Window::unused_sounds_tab() {
    std::vector<const SoundEntry *> shown;
    for (const SoundEntry &entry : sounds_->entries())
        if (entry.file.stored == 0u && unused_->sounds().contains(lower_text(entry.name))) shown.push_back(&entry);
    ImGui::Text("%zu sounds", shown.size());
    ImGui::SameLine();
    ImGui::TextDisabled("among them hint lines nobody says (HM_...) and older versions (..._old)");
    const fs::path folder = where_.data / "exports" / "unused" / "sounds";
    ImGui::SameLine();
    if (ImGui::SmallButton("Save all as WAV")) {
        std::vector<SoundEntry> list;
        for (const SoundEntry *e : shown) list.push_back(*e);
        save_all(list.size(), folder, [list, folder](std::size_t i) {
            const std::optional<std::string> bytes = read_disc_file(list[i].file);
            const std::optional<Sound> sound = bytes ? decode_sound(*bytes) : std::nullopt;
            if (!sound) return;
            const std::string wave = wave_file(*sound);
            write_bytes(folder / (file_stem(list[i].name) + " (" + file_stem(list[i].file.path.parent_path().filename().string()) + ").wav"),
                        wave.data(), wave.size());
        });
    }
    archive_note();
    ImGui::BeginChild("sounds");
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(shown.size()));
    while (clipper.Step())
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
            const SoundEntry &entry = *shown[static_cast<std::size_t>(i)];
            ImGui::PushID(i);
            const bool playing = sound_playing_ && sound_name_ == entry.name && sound_where_ == entry.where;
            if (ImGui::SmallButton(playing ? "Stop" : "Play")) {
                if (playing) stop_sound();
                else play_sound(entry);
            }
            ImGui::SameLine();
            ImGui::TextUnformatted(entry.name.c_str());
            ImGui::SameLine();
            ImGui::TextDisabled("%s  ·  %s  ·  %.1f s", entry.group.c_str(), entry.where.c_str(), entry.seconds);
            ImGui::PopID();
        }
    ImGui::EndChild();
}

void Window::unused_textures_tab() {
    std::vector<const TextureEntry *> shown;
    for (const TextureEntry &entry : textures_->entries())
        if (unused_->textures().contains(entry.name)) shown.push_back(&entry);
    ImGui::Text("%zu pictures no mesh, sprite sheet or script uses", shown.size());
    ImGui::SameLine();
    ImGui::TextDisabled("Click one to open it in Textures.");
    ImGui::BeginChild("gallery");
    const float cell = 110.f * scale_, pad = ImGui::GetStyle().ItemSpacing.x;
    const int columns = std::max(1, static_cast<int>((ImGui::GetContentRegionAvail().x + pad) / (cell + pad)));
    int made = 0;
    for (std::size_t i = 0u; i < shown.size(); ++i) {
        const TextureEntry &entry = *shown[i];
        if (i % static_cast<std::size_t>(columns) != 0u) ImGui::SameLine();
        ImGui::BeginGroup();
        const ImVec2 corner = ImGui::GetCursorScreenPos();
        ImGui::PushID(static_cast<int>(i));
        if (ImGui::InvisibleButton("thumb", {cell, cell})) {
            show_texture(entry);
            textures_open_ = true;
        }
        ImGui::PopID();
        const bool known = thumbnails_.contains(entry.name);
        SDL_Texture *texture = known ? thumbnails_[entry.name] : made < 12 ? (++made, thumbnail(entry)) : nullptr;
        int w = 0, h = 0;
        if (texture != nullptr) SDL_QueryTexture(texture, nullptr, nullptr, &w, &h);
        ImDrawList *draw = ImGui::GetWindowDrawList();
        if (w > 0 && h > 0) {
            const float fit = std::min(cell / w, cell / h);
            const ImVec2 a{corner.x + (cell - w * fit) / 2.f, corner.y + (cell - h * fit) / 2.f};
            draw->AddImage(reinterpret_cast<ImTextureID>(texture), a, {a.x + w * fit, a.y + h * fit});
        }
        if (ImGui::IsItemHovered()) {
            std::string where;
            for (const DiscFile &f : entry.files) where += (where.empty() ? "" : ", ") + f.path.filename().string();
            ImGui::SetTooltip("%s  %dx%d\nin %s", entry.name.c_str(), w, h, where.c_str());
        }
        std::string label = entry.name.substr(0u, entry.name.rfind('.'));
        if (label.size() > 14u) label = label.substr(0u, 13u) + "~";
        ImGui::TextDisabled("%s", label.c_str());
        ImGui::EndGroup();
    }
    ImGui::EndChild();
}

void Window::unused_leftovers_tab() {
    static const char *const kKinds[] = {"Everything", "Messages for the developers", "Source files", "Debug and cheats"};
    ImGui::SetNextItemWidth(240 * scale_);
    ImGui::Combo("##kind", &leftover_kind_, kKinds, IM_ARRAYSIZE(kKinds));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(240 * scale_);
    ImGui::InputTextWithHint("##find", "Search", leftover_filter_, sizeof(leftover_filter_));
    const std::string filter = lower_text(leftover_filter_);
    std::vector<const std::string *> shown;
    for (const std::string &s : unused_->executable_strings()) {
        if (leftover_kind_ != 0 && executable_string_kind(s) != leftover_kind_) continue;
        if (!filter.empty() && lower_text(s).find(filter) == std::string::npos) continue;
        shown.push_back(&s);
    }
    ImGui::SameLine();
    const fs::path folder = where_.data / "exports" / "unused";
    if (ImGui::Button("Save as text")) {
        std::string text;
        for (const std::string *s : shown) text += *s + "\n";
        const fs::path file = folder / "program strings.txt";
        if (write_bytes(file, text.data(), text.size())) {
            archive_folder_ = folder;
            archive_message_ = "Saved " + file.string();
        }
    }
    ImGui::PushTextWrapPos(0.f);
    ImGui::TextDisabled("%zu lines of text from the game's program: its error messages, the names of its parts, its debug "
                        "switches. The mini game Collide & Conch-er was once \"Command and Concher\".", shown.size());
    ImGui::PopTextWrapPos();
    archive_note();
    ImGui::BeginChild("strings", {0, 0}, ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(shown.size()));
    while (clipper.Step())
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) ImGui::TextUnformatted(shown[static_cast<std::size_t>(i)]->c_str());
    ImGui::EndChild();
}

// The game's story to read: chapters on the left, the text on the right in a
// column of comfortable width, over the dimmed background.
void Window::history_page() {
    background();
    const ImGuiViewport *view = ImGui::GetMainViewport();
    ImGui::GetBackgroundDrawList()->AddRectFilled(view->Pos, {view->Pos.x + view->Size.x, view->Pos.y + view->Size.y},
                                                  IM_COL32(4, 16, 27, 200));
    ImGui::SetNextWindowPos(view->Pos);
    ImGui::SetNextWindowSize(view->Size);
    ImGui::SetNextWindowBgAlpha(0.f);
    ImGui::Begin("History", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    if (ImGui::Button("Back") || (ImGui::IsKeyPressed(ImGuiKey_Escape) && !ImGui::IsAnyItemActive())) history_open_ = false;
    ImGui::SameLine();
    if (step_font != nullptr) ImGui::PushFont(step_font);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("SpongeBob's Truth or Square on the PSP");
    if (step_font != nullptr) ImGui::PopFont();
    const auto &chapters = history_chapters();

    const float list_width = std::clamp(view->Size.x * 0.24f, 200 * scale_, 300 * scale_);
    ImGui::BeginChild("chapters", {list_width, 0}, ImGuiChildFlags_None);
    ImGui::TextDisabled("Chapters");
    for (int i = 0; i < static_cast<int>(chapters.size()); ++i) {
        const bool here = i == history_chapter_;
        if (here) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.f, 0.85f, 0.35f, 1.f));
        const std::string label = (i + 1 < static_cast<int>(chapters.size()) ? std::to_string(i + 1) + ".  " : std::string("    ")) +
                                  chapters[i].title;
        if (ImGui::Selectable(label.c_str(), here)) history_goto_ = i, history_goto_frames_ = 0;
        if (here) ImGui::PopStyleColor();
    }
    ImGui::EndChild();
    ImGui::SameLine();

    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.02f, 0.07f, 0.12f, 0.72f));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 10 * scale_);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 24 * scale_});
    ImGui::BeginChild("text", {0, 0}, ImGuiChildFlags_AlwaysUseWindowPadding);
    const float avail = ImGui::GetContentRegionAvail().x;
    const float width = std::min(avail - 48 * scale_, 720 * scale_);
    const float left = (avail - width) * 0.5f;
    if (reading_font != nullptr) ImGui::PushFont(reading_font);
    const float top = ImGui::GetScrollY();
    int current = 0;
    for (int i = 0; i < static_cast<int>(chapters.size()); ++i) {
        const HistoryChapter &chapter = chapters[i];
        if (i > 0) ImGui::Dummy({0, 28 * scale_});
        ImGui::SetCursorPosX(left);
        if (ImGui::GetCursorPosY() <= top + ImGui::GetWindowHeight() * 0.3f) current = i;
        if (history_goto_ == i) {
            // Again for a few frames: the scrollbar appearing rewraps the text above.
            ImGui::SetScrollY(std::max(0.f, ImGui::GetCursorPosY() - 24 * scale_));
            if (++history_goto_frames_ >= 4) history_goto_ = -1, history_goto_frames_ = 0;
        }
        // The chapter's number and title, and a line under them.
        if (step_font != nullptr) ImGui::PushFont(step_font);
        if (i + 1 < static_cast<int>(chapters.size())) {
            ImGui::TextColored({0.80f, 0.35f, 0.27f, 1.f}, "%d", i + 1);
            ImGui::SameLine();
        }
        ImGui::TextColored({1.f, 0.88f, 0.45f, 1.f}, "%s", chapter.title);
        if (step_font != nullptr) ImGui::PopFont();
        const ImVec2 at = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddLine({at.x + left, at.y}, {at.x + left + width, at.y}, IM_COL32(255, 225, 115, 70),
                                            1.5f * scale_);
        ImGui::Dummy({0, 6 * scale_});
        const bool sources = std::strcmp(chapter.title, "Sources") == 0;
        for (const char *paragraph : chapter.paragraphs) {
            ImGui::SetCursorPosX(left);
            if (sources) {
                // Hanging indent, quieter.
                ImGui::PushTextWrapPos(left + width);
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.70f, 0.76f, 0.82f, 1.f));
                ImGui::TextWrapped("%s", paragraph);
                ImGui::PopStyleColor();
                ImGui::PopTextWrapPos();
                continue;
            }
            history_paragraph(paragraph, width);
        }
    }
    ImGui::Dummy({0, ImGui::GetWindowHeight() * 0.5f});
    if (reading_font != nullptr) ImGui::PopFont();
    history_chapter_ = current;
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
    ImGui::End();
}

void Window::history_paragraph(const char *text, float width) {
    const float left = ImGui::GetCursorPosX();
    if (text[0] == '@') {
        const HistoryTable *table = history_table(text);
        if (table == nullptr) return;
        const int columns = static_cast<int>(table->header.size());
        ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, {8 * scale_, 6 * scale_});
        if (ImGui::BeginTable(text, columns, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp,
                              {width, 0})) {
            for (int c = 0; c < columns; ++c)
                ImGui::TableSetupColumn(table->header[c], ImGuiTableColumnFlags_WidthStretch, c == 0 ? 0.8f : 1.f);
            ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
            for (int c = 0; c < columns; ++c) {
                ImGui::TableSetColumnIndex(c);
                ImGui::TextColored({1.f, 0.88f, 0.45f, 1.f}, "%s", table->header[c]);
            }
            for (const auto &row : table->rows) {
                ImGui::TableNextRow();
                for (int c = 0; c < columns && c < static_cast<int>(row.size()); ++c) {
                    ImGui::TableSetColumnIndex(c);
                    if (c == 0) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.75f, 0.82f, 0.90f, 1.f));
                    ImGui::TextWrapped("%s", row[c]);
                    if (c == 0) ImGui::PopStyleColor();
                }
            }
            ImGui::EndTable();
        }
        ImGui::PopStyleVar();
        return;
    }
    if (text[0] == '#') {
        ImGui::Dummy({0, 4 * scale_});
        ImGui::SetCursorPosX(left);
        ImGui::TextColored({0.55f, 0.82f, 1.f, 1.f}, "%s", text + 2);
        return;
    }
    if (text[0] == '>') {
        // A quotation: indented, in its own colour, with a bar on the left.
        const float indent = 22 * scale_;
        ImGui::SetCursorPosX(left + indent);
        const ImVec2 start = ImGui::GetCursorScreenPos();
        ImGui::PushTextWrapPos(left + width - indent);
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.80f, 0.90f, 1.f, 1.f));
        ImGui::TextWrapped("%s", text + 2);
        ImGui::PopStyleColor();
        ImGui::PopTextWrapPos();
        const float end = ImGui::GetItemRectMax().y;
        ImGui::GetWindowDrawList()->AddRectFilled({start.x - indent * 0.6f, start.y}, {start.x - indent * 0.6f + 3 * scale_, end},
                                                  IM_COL32(255, 225, 115, 160));
        return;
    }
    if (text[0] == '-') {
        ImGui::SetCursorPosX(left + 24 * scale_);
        const ImVec2 at = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddCircleFilled({at.x - 12 * scale_, at.y + ImGui::GetTextLineHeight() * 0.5f},
                                                    3 * scale_, IM_COL32(255, 225, 115, 255));
        ImGui::PushTextWrapPos(left + width);
        ImGui::TextWrapped("%s", text + 2);
        ImGui::PopTextWrapPos();
        return;
    }
    ImGui::PushTextWrapPos(left + width);
    ImGui::TextWrapped("%s", text);
    ImGui::PopTextWrapPos();
}

void Window::show_level(const LevelEntry &level) {
    level_name_ = level.name;
    level_error_.clear();
    level_.reset();
    const ModelLibrary *library = models_.get();
    level_loading_ = std::async(std::launch::async, [library, level] {
        LevelLoad result;
        result.model = library->load_level(level, result.error);
        return result;
    });
}

// What the levels are, for the list.
static const char *level_note(const std::string &name) {
    static const std::pair<const char *, const char *> notes[] = {
        {"hub", "SpongeBob's house (the hub)"},
        {"sl01", "1. Fun times jellyfishing with Patrick"},
        {"sl02", "2. Meeting Sandy Cheeks!"},
        {"sl03", "3. Bikini Bottom"},
        {"sbb1", "4. Pretending to be tuff with Patrick"},
        {"sl04", "5. Becoming a FRY COOK!!!"},
        {"sl05", "6. Santa! Santa!! SANTA!!!"},
        {"sl06", "7. Meeting Mermaidman and Barnacleboy!"},
        {"sbb2", "8. Squidward's first yummy Krabby Patty"},
        {"sl07", "9. Rock Bottom"},
        {"sl07 (sl07bms)", "Rock Bottom, beta scenery (unused)"},
        {"sl08", "10. Kara-TAY with Sandy!"},
        {"sl09", "11. Krusty Krab"},
        {"sbb3", "12. Hey that's not your formula, Plankton!"},
        {"st01", "Cut level: grass and bubbles"},
        {"st01 (level1)", "Cut level: another build of st01"},
        {"dkf1", "Cut level: kelp forest"},
        {"dkf1 (level2)", "Cut level: another build of dkf1"},
        {"dbb1", "Cut level: city streets"},
        {"dbb1 (level3)", "Cut level: another build of dbb1"},
        {"cnc_trk01 (test_tr1)", "Collide & Conch-er test track 1"},
        {"cnc_trk02 (test_tr2)", "Collide & Conch-er test track 2"},
        {"cnc_trk03 (test_tr3)", "Collide & Conch-er test track 3"},
        {"rink (chkpls)", "Check Please! rink"},
        {"menu_bkg (mm)", "The old main menu's scene"},
        {"test_terrain (warnp)", "Incoming!!'s prototype terrain"},
        {"warnp_ext01 (warnp)", "Incoming!!, outdoor map"},
        {"warnp_int01 (warnp)", "Incoming!!, indoor map"},
    };
    for (const auto &[code, note] : notes)
        if (name == code) return note;
    return "";
}

void Window::levels_tab() {
    if (level_loading_.valid() && level_loading_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        LevelLoad result = level_loading_.get();
        level_ = std::move(result.model);
        level_error_ = result.error;
        level_view_ = ModelView{};
        level_view_.pitch = 0.75f, level_view_.zoom = 1.25f, level_view_.stand = true, level_view_.hidden = 1u << 4;
        level_view_.textured = level_textured_, level_view_.lighting = level_lighting_;
        model_dirty_ = true;
    }
    const ImGuiViewport *view = ImGui::GetMainViewport();
    const float list_width = std::max(260 * scale_, view->Size.x * 0.26f);
    ImGui::BeginChild("levels", {list_width, 0}, ImGuiChildFlags_Borders);
    if (!models_->ready()) {
        ImGui::TextDisabled("Reading the disc...");
        ImGui::ProgressBar(models_->progress());
    } else {
        for (const LevelEntry &level : models_->levels()) {
            const char *note = level_note(level.name);
            const bool unused = std::strncmp(note, "Cut", 3) == 0 || std::strstr(note, "unused") != nullptr ||
                                std::strstr(note, "test track") != nullptr || std::strstr(note, "old main") != nullptr ||
                                std::strstr(note, "prototype") != nullptr;
            if (unused) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.f, 0.75f, 0.4f, 1.f));
            if (ImGui::Selectable(level.name.c_str(), level.name == level_name_, 0, {0, 0})) show_level(level);
            if (unused) ImGui::PopStyleColor();
            ImGui::SetItemTooltip("%s%s%u scenery pieces (%s)%s%s", note, *note != '\0' ? "\n" : "", level.pieces,
                                  level.scene_pkg.c_str(), level.entity_pkg.empty() ? "" : ", objects from ",
                                  level.entity_pkg.c_str());
            if (*note != '\0') {
                ImGui::SameLine();
                ImGui::TextDisabled("%s", note);
            }
        }
    }
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("level view", {0, 0}, ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    if (level_loading_.valid()) {
        ImGui::TextDisabled("Building %s...", level_name_.c_str());
    } else if (level_) {
        bool changed = false;
        const auto group = [&](const char *label, int bit) {
            bool shown = ((level_view_.hidden >> bit) & 1u) == 0u;
            if (ImGui::Checkbox(label, &shown)) {
                level_view_.hidden ^= 1u << bit;
                changed = true;
            }
            ImGui::SameLine();
        };
        group("Scenery", 0);
        group("Objects", 1);
        group("Enemies", 2);
        group("Sky", 4);
        group("Stand", 3);
        ImGui::NewLine();
        changed |= ImGui::Checkbox("Textures", &level_view_.textured);
        ImGui::SameLine();
        changed |= ImGui::Checkbox("Light", &level_view_.lighting);
        level_textured_ = level_view_.textured, level_lighting_ = level_view_.lighting;
        ImGui::SameLine();
        ImGui::SetNextItemWidth(150 * scale_);
        changed |= ImGui::SliderFloat("##cut", &level_view_.cut, 0.05f, 1.f, level_view_.cut >= 1.f ? "Cut: off" : "Cut: %.2f");
        ImGui::SetItemTooltip("Cut away the top: leaves out what is above that height, like a roof\nlifted off a model.");
        ImGui::SameLine();
        if (ImGui::Button("Reset view")) {
            const ModelView kept = level_view_;
            level_view_ = ModelView{};
            level_view_.pitch = 0.75f, level_view_.zoom = 1.25f, level_view_.stand = true;
            level_view_.hidden = kept.hidden, level_view_.textured = kept.textured, level_view_.lighting = kept.lighting;
            changed = true;
        }
        if (ImGui::Button("Export for Blender")) export_model(*level_, level_name_, level_view_.hidden | (1u << 3));  // never the stand
        ImGui::SetItemTooltip("Saves the level as shown (the groups ticked above) as a .glb with its textures:\n"
                              "in Blender, File > Import > glTF 2.0. Big levels take a few seconds.");
        if (changed) model_dirty_ = true;
        ImGui::SameLine();
        export_note();
        if (export_message_.empty()) ImGui::NewLine();
        ImGui::TextDisabled("%s   %zu scenery pieces, %zu objects, %zu enemies%s", level_name_.c_str(), level_->pieces,
                            level_->objects, level_->enemies,
                            level_->skipped != 0u ? (", " + std::to_string(level_->skipped) + " not drawn").c_str() : "");
        view_canvas(*level_, level_view_);
    } else if (!level_error_.empty()) {
        ImGui::TextColored({1.f, 0.6f, 0.4f, 1.f}, "%s: %s", level_name_.c_str(), level_error_.c_str());
    } else {
        ImGui::TextWrapped("Choose a level: it is built from its scenery and every object its manifest places, "
                           "on a stand. Orange ones were cut or are tests.");
    }
    ImGui::EndChild();
}

void Window::frame() {
    if (!updater_.busy() && (update_step_ == UpdateStep::Checking || update_step_ == UpdateStep::Downloading)) {
        const bool downloading = update_step_ == UpdateStep::Downloading;
        update_message_ = updater_.error;
        if (!update_message_.empty()) {
            update_step_ = downloading ? UpdateStep::Available : UpdateStep::Failed;
            if (update_message_ == "Cancelled.") update_message_.clear();
        } else if (!downloading) {
            update_step_ = is_newer(release_.version) ? UpdateStep::Available : UpdateStep::Latest;
        } else if (update_kind() == UpdateKind::Installer) {
            // The installer replaces this folder: get out of its way.
            try {
                start_updated(package_);
                quit_ = true;
            } catch (const std::exception &e) {
                update_message_ = e.what();
                update_step_ = UpdateStep::Available;
            }
        } else {
            update_step_ = UpdateStep::Installed;
        }
        // OCEANCRAB_SHOT_NOTES: open "What's new" at once (tests, with OCEANCRAB_SHOT).
        if (update_step_ == UpdateStep::Available && std::getenv("OCEANCRAB_SHOT_NOTES") != nullptr) open_notes_ = true;
        // The game's F1 menu tells the player too.
        if (update_step_ == UpdateStep::Available) set_default_environment("OCEANCRAB_UPDATE_AVAILABLE", release_.version.c_str());
    }
    if (was_busy_ && !worker_.busy()) {
        message_ = worker_.error;
        refresh();
        // The disc was the last thing to ask for: carry on.
        if (message_.empty() && need_ == Need::Build) worker_.run([this](Progress &p) { build_game(where_, p); });
    }
    was_busy_ = worker_.busy();
    // Imported from a terminal meanwhile?
    if (const auto now = std::chrono::steady_clock::now();
        !worker_.busy() && (need_ == Need::Disc || need_ == Need::Executable) && now >= next_look_) {
        next_look_ = now + std::chrono::seconds(1);
        if (const Need need = what_is_missing(where_); need != need_) {
            need_ = need;
            message_.clear();
        }
    }
    if (dialog_.valid() && dialog_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        const std::string file = dialog_.get();
        if (file == "?") message_ = "To choose a file here, install zenity or kdialog.";
        else if (!file.empty()) accept(file);
    }

    media_frame();
    if (movie_ != nullptr) {
        movie_player();
        return;
    }
    if (models_open_) {
        model_viewer();
        return;
    }
    if (sounds_open_) {
        sound_page();
        return;
    }
    if (texts_open_) {
        text_page();
        return;
    }
    if (!unused_open_ || textures_open_ || models_open_) stop_sound();
    if (textures_open_) {
        texture_page();
        return;
    }
    if (history_open_) {
        history_page();
        return;
    }
    if (unused_open_) {
        unused_page();
        return;
    }
    if (scans_open_) {
        collection_page();
        return;
    }
    if (museum_open_) {
        museum_page();
        return;
    }
    background();
    const ImGuiViewport *view = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(view->Pos);
    ImGui::SetNextWindowSize(view->Size);
    if (background_ != nullptr) ImGui::SetNextWindowBgAlpha(0.f);
    ImGui::Begin("OceanCrab", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    header();
    ImGui::Dummy({0, 14 * scale_});

    // The logo on the right; the text wraps beside it.
    const float margin = 40 * scale_;
    float column = view->Size.x - 2 * margin;
    if (logo_ != nullptr) {
        const float width = std::min(290 * scale_, view->Size.x * 0.36f);
        const float height = width * logo_size_.y / logo_size_.x;
        const ImVec2 corner{view->Pos.x + view->Size.x - margin - width, view->Pos.y + (view->Size.y - height) * 0.5f};
        ImGui::GetWindowDrawList()->AddImage(reinterpret_cast<ImTextureID>(logo_), corner,
                                             {corner.x + width, corner.y + height});
        column -= width + margin;
    }
    ImGui::PushTextWrapPos(margin + column);

    const ImVec2 button{std::min(220 * scale_, (column - 12 * scale_) * 0.5f), 52 * scale_};
    const bool picking = dialog_.valid();
    if (worker_.busy()) {
        const bool compiling = need_ == Need::Build;
        step(compiling ? "Building your copy of the game" : "Importing your game");
        ImGui::ProgressBar(worker_.progress.fraction, {column, 30 * scale_}, "");
        ImGui::TextUnformatted(worker_.progress.text().c_str());
        if (compiling)
            ImGui::TextDisabled("This happens once, and can take from 5 to 40 minutes. "
                                "You can close this window and continue later.");
        if (ImGui::Button("Cancel")) worker_.progress.cancel = true;
    } else if (need_ == Need::Disc) {
        step("1. Choose your game");
        ImGui::TextWrapped("The disc image (.iso) of your own copy of SpongeBob's Truth or Square for PSP, "
                           "USA version (ULUS-10478). You can also drop it on this window.");
        ImGui::BeginDisabled(picking);
        if (ImGui::Button("Choose .iso", button)) browse("Choose your game", "*.iso *.ISO");
        ImGui::EndDisabled();
        terminal_help("--disc /path/to/game.iso");
    } else if (need_ == Need::Executable) {
        step("2. Choose the decrypted EBOOT");
        ImGui::TextWrapped("The program on your disc is encrypted; the free PPSSPP emulator saves a decrypted copy "
                           "that OceanCrab finds by itself.");
        if (ImGui::SmallButton("How do I get it?")) open_eboot_help_ = true;
        eboot_help();
        ImGui::BeginDisabled(picking);
        if (ImGui::Button("Look again", button)) {
            message_.clear();
            refresh();
            if (need_ == Need::Executable)
                message_ = "Not found yet. Did the game start in PPSSPP with the option ticked? If PPSSPP keeps its "
                           "memory stick elsewhere, use Choose file.";
        }
        ImGui::SameLine();
        if (ImGui::Button("Choose file", button)) browse("Choose the decrypted EBOOT", "*.BIN *.ELF *.bin *.elf");
        ImGui::EndDisabled();
        terminal_help("--eboot /path/to/EBOOT.BIN");
    } else if (need_ == Need::Build) {
        step("Ready to build");
        ImGui::TextWrapped("Your game will be translated and compiled for this computer. This happens once, "
                           "and can take from 5 to 40 minutes.");
        ImGui::SetItemDefaultFocus();
        if (ImGui::Button("Build", button)) {
            message_.clear();
            worker_.run([this](Progress &progress) { build_game(where_, progress); });
        }
    } else {
        if (ImGui::Button("Play", button)) play_ = true;
        ImGui::SetItemDefaultFocus();
        if (!movies_.empty()) {
            ImGui::SameLine();
            if (ImGui::Button("Movies", button)) open_movies_ = true;
        }
        if (ImGui::Button("History", {button.x, 0})) history_open_ = true;
        ImGui::SetItemTooltip("The story of SpongeBob's Truth or Square on the PSP: how it was made, what it lost, what it kept.");
        ImGui::SameLine();
        if (ImGui::Button("Museum", {button.x, 0})) museum_open_ = true;
        ImGui::SetItemTooltip("Everything on your disc: models, sounds, pictures, text, what was cut, and your own scans.");
        ImGui::TextDisabled("In the game, F1 opens the settings.");
    }
    if (need_ != Need::Nothing && ImGui::SmallButton("Read the game's story meanwhile")) history_open_ = true;
    if (need_ == Need::Build) {
        ImGui::SameLine();
        if (ImGui::SmallButton("Visit the museum meanwhile")) museum_open_ = true;
    }
    movies_list();
    if (!message_.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.f, 0.75f, 0.4f, 1.f));
        ImGui::TextWrapped("%s", message_.c_str());
        ImGui::PopStyleColor();
    }
    ImGui::PopTextWrapPos();
    const float bottom = ImGui::GetWindowHeight() - 32 * scale_ - ImGui::GetTextLineHeight();
    ImGui::SetCursorPosY(bottom - ImGui::GetFrameHeightWithSpacing());
    updates();
    ImGui::SetCursorPosY(bottom);
    ImGui::TextDisabled("%s", where_.data.string().c_str());
    music_controls();
    ImGui::End();
}

int Window::run() {
    if (!open()) {
        std::cerr << "Cannot open a window: " << SDL_GetError() << "\n";
        return 1;
    }
    refresh();
    check_at_start_ = check_updates_at_start(where_);
    if (check_at_start_) check_for_updates();
    // Tests: OCEANCRAB_MOVIE=<file> plays it at once; OCEANCRAB_SHOT_MOVIES opens the movie list.
    if (const char *movie = std::getenv("OCEANCRAB_MOVIE")) play_movie({movie, fs::path(movie).stem().string()});
    if (std::getenv("OCEANCRAB_SHOT_MOVIES") != nullptr) open_movies_ = true;
    if (std::getenv("OCEANCRAB_SHOT_EBOOT_HELP") != nullptr) open_eboot_help_ = true;
    // OCEANCRAB_SHOT_HISTORY=<chapter>: the History page at that chapter (from 1).
    if (const char *chapter = std::getenv("OCEANCRAB_SHOT_HISTORY")) {
        history_open_ = true;
        history_goto_ = std::max(0, std::atoi(chapter) - 1);
    }
    // OCEANCRAB_SHOT_SOUNDS=<name>: the sound test, playing it; OCEANCRAB_SHOT_TEXTURES=<name.rtf>|gallery[:<filter>].
    const char *shot_sound = std::getenv("OCEANCRAB_SHOT_SOUNDS");
    const char *shot_texture = std::getenv("OCEANCRAB_SHOT_TEXTURES");
    if (shot_sound != nullptr) sounds_open_ = true;
    // OCEANCRAB_SHOT_TEXT=<file>:<KEY> | scripts:<name.lua>[:<find>] | museum | collection[:<n>] | unused[:<tab>].
    if (const char *shot_text = std::getenv("OCEANCRAB_SHOT_TEXT")) {
        const std::string what = shot_text;
        if (what == "museum") {
            museum_open_ = true;
        } else if (what.starts_with("unused")) {
            unused_open_ = true;
            unused_tab_once_ = true;
            if (what.size() > 7u) unused_tab_ = std::atoi(what.c_str() + 7);
        } else if (what.starts_with("collection")) {
            scans_open_ = true;
            if (what.size() > 11u) collection_shot_ = std::atoi(what.c_str() + 11);
        } else {
            texts_open_ = true;
            text_tab_once_ = true;
            const std::size_t colon = what.find(':');
            const std::string head = what.substr(0u, colon), tail = colon == std::string::npos ? "" : what.substr(colon + 1u);
            if (head == "scripts") {
                text_scripts_tab_ = true;
                const std::size_t more = tail.find(':');
                text_shot_script_ = tail.substr(0u, more);
                if (more != std::string::npos) std::snprintf(script_filter_, sizeof script_filter_, "%s", tail.c_str() + more + 1u);
            } else {
                text_line_file_ = head;
                text_line_key_ = tail;
                for (char &ch : text_line_file_) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            }
        }
    }
    if (shot_texture != nullptr) {
        textures_open_ = true;
        if (const char *colon = std::strchr(shot_texture, ':')) std::snprintf(texture_filter_, sizeof texture_filter_, "%s", colon + 1);
    }
    // OCEANCRAB_SHOT_MODEL=<name.msh>[,unnamed]: the model viewer, showing it once the disc is read.
    const char *shot_model = std::getenv("OCEANCRAB_SHOT_MODEL");
    // OCEANCRAB_SHOT_LEVEL=<name>[@<cut>]: the levels tab, showing it.
    const char *shot_level = std::getenv("OCEANCRAB_SHOT_LEVEL");
    if (shot_level != nullptr) models_open_ = open_levels_tab_ = true;
    bool shot_level_asked = false, shot_level_cut = false;
    if (shot_model != nullptr) {
        models_open_ = true;
        model_unnamed_only_ = std::strstr(shot_model, ",unnamed") != nullptr;
    }
    // OCEANCRAB_SHOT=<bmp>: draw a few frames (OCEANCRAB_SHOT_AT, default 30), save the window and leave (tests).
    const char *shot = std::getenv("OCEANCRAB_SHOT");
    const int shot_at = std::getenv("OCEANCRAB_SHOT_AT") != nullptr ? std::atoi(std::getenv("OCEANCRAB_SHOT_AT")) : 30;
    for (int frames = 0; !quit_; ++frames) {
        for (SDL_Event event; SDL_PollEvent(&event) != 0;) {
            ImGui_ImplSDL2_ProcessEvent(&event);
            if (event.type == SDL_QUIT) quit_ = true;
            if (event.type == SDL_DROPFILE) {
                accept(event.drop.file);
                SDL_free(event.drop.file);
            }
        }
        ImGui_ImplSDLRenderer2_NewFrame();
        ImGui_ImplSDL2_NewFrame();
        ImGui::NewFrame();
        if (shot_level != nullptr && models_ != nullptr && models_->ready() && !shot_level_asked) {
            shot_level_asked = true;
            const std::string wanted(shot_level, std::strcspn(shot_level, "@"));
            for (const LevelEntry &level : models_->levels())
                if (level.name == wanted) show_level(level);
        }
        if (shot_level != nullptr && level_ && !shot_level_cut) {
            shot_level_cut = true;
            if (const char *at = std::strchr(shot_level, '@')) level_view_.cut = std::strtof(at + 1, nullptr);
            model_dirty_ = true;
        }
        if (shot_model != nullptr && models_ != nullptr && models_->ready() && model_name_.empty()) {
            const std::string wanted(shot_model, std::strcspn(shot_model, ","));
            for (const ModelEntry &entry : models_->entries())
                if (entry.name == wanted) show_model(entry);
            if (model_name_.empty()) model_name_ = wanted;
            // ",anim=<name>[@<seconds>]": that animation, stopped there.
            if (const char *anim = std::strstr(shot_model, ",anim="); anim != nullptr && model_) {
                const std::string spec(anim + 6, std::strcspn(anim + 6, ","));
                const std::string name = spec.substr(0u, spec.find('@'));
                for (std::size_t i = 0u; i < model_->animations.size(); ++i)
                    if (model_->animations[i].name == name) model_animation_ = static_cast<int>(i);
                if (name == "bind") model_animation_ = -1;
                model_animation_playing_ = false;
                model_animation_time_ = spec.find('@') != std::string::npos ? std::strtof(spec.c_str() + spec.find('@') + 1, nullptr) : 0.f;
            }
        }
        if (shot_sound != nullptr && sounds_ != nullptr && sounds_->ready() && sound_name_.empty()) {
            for (const SoundEntry &entry : sounds_->entries())
                if (entry.name == shot_sound) play_sound(entry);
            if (sound_name_.empty()) sound_name_ = shot_sound;
        }
        if (collection_shot_ >= 0 && collection_ != nullptr && collection_->ready()) {
            if (collection_shot_ < static_cast<int>(collection_->items().size())) open_collection_item(collection_shot_);
            collection_shot_ = -1;
        }
        if (!text_shot_script_.empty() && texts_ != nullptr && texts_->ready()) {
            for (std::size_t i = 0u; i < texts_->scripts().size(); ++i)
                if (texts_->scripts()[i].name == text_shot_script_) text_script_ = static_cast<int>(i);
            text_shot_script_.clear();
        }
        if (shot_texture != nullptr && textures_ != nullptr && textures_->ready() && texture_name_.empty()) {
            const std::string wanted(shot_texture, std::strcspn(shot_texture, ":"));
            texture_gallery_ = wanted == "gallery";
            for (const TextureEntry &entry : textures_->entries())
                if (entry.name == wanted) show_texture(entry);
            if (texture_name_.empty()) texture_name_ = wanted;
        }
        // OCEANCRAB_SHOT_EXPORT: export what OCEANCRAB_SHOT_MODEL / _LEVEL shows (tests).
        if (static bool exported = false; !exported && std::getenv("OCEANCRAB_SHOT_EXPORT") != nullptr) {
            if (shot_model != nullptr && model_) export_model(*model_, model_name_, 0u), exported = true;
            if (shot_level != nullptr && level_) export_model(*level_, level_name_, level_view_.hidden | (1u << 3)), exported = true;
        }
        frame();
        ImGui::Render();
        SDL_RenderClear(renderer_);
        ImGui_ImplSDLRenderer2_RenderDrawData(ImGui::GetDrawData(), renderer_);
        if (shot != nullptr && frames == shot_at) {
            int w = 0, h = 0;
            SDL_GetRendererOutputSize(renderer_, &w, &h);
            SDL_Surface *surface = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
            SDL_RenderReadPixels(renderer_, nullptr, SDL_PIXELFORMAT_ARGB8888, surface->pixels, surface->pitch);
            SDL_SaveBMP(surface, shot);
            SDL_FreeSurface(surface);
            quit_ = true;
        }
        SDL_RenderPresent(renderer_);
        SDL_Delay(8);
        if (play_) {
            play_ = false;
            close();
            const bool ok = play(where_);
            if (ok) return 0;
            message_ = "The game stopped unexpectedly. Details: " + (where_.data / "game.log").string();
            if (!open()) return 1;
        }
    }
    close();
    return 0;
}

}  // namespace

int main(int argc, char **argv) {
    try {
        const Locations where = find_locations();
        if (argc > 1) return terminal(where, argc, argv);
        return Window(where).run();
    } catch (const std::exception &e) {
        std::cerr << "OceanCrab: " << e.what() << "\n";
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Ocean Crab", e.what(), nullptr);
        return 1;
    }
}
