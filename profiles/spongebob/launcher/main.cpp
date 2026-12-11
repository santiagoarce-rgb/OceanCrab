// OceanCrab: the launcher's window, and the same steps from a terminal:
//   OceanCrab [--disc <iso>] [--eboot <decrypted EBOOT>] [--build] [--play]

#include "platform.hpp"
#include "setup.hpp"

#include <SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl2.h>
#include <imgui_impl_sdlrenderer2.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <functional>
#include <future>
#include <iostream>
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
            } else if (option == "--play") {
                if (what_is_missing(where) != Need::Nothing) throw std::runtime_error("The game is not ready: --build");
                if (!play(where)) throw std::runtime_error("The game stopped: " + (where.data / "game.log").string());
            } else {
                std::cerr << "OceanCrab [--disc <iso>] [--eboot <decrypted EBOOT>] [--build] [--play]\n";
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

void style(float scale, const fs::path &font) {
    ImGuiIO &io = ImGui::GetIO();
    if (fs::exists(font)) {
        io.Fonts->AddFontFromFileTTF(font.string().c_str(), std::floor(18.f * scale));
        title_font = io.Fonts->AddFontFromFileTTF(font.string().c_str(), std::floor(44.f * scale));
        step_font = io.Fonts->AddFontFromFileTTF(font.string().c_str(), std::floor(24.f * scale));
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
    void browse(const char *title, const char *pattern);
    void accept(const fs::path &file);
    void refresh();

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
    return true;
}

void Window::close() {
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

// Some desktops (niri, for one) do not pass dropped files on.
void Window::terminal_help([[maybe_unused]] const char *arguments) {
#ifdef __linux__
    const fs::path program = program_path();
    ImGui::TextDisabled("If dropping or choosing the file does not work (as on niri), run this in a terminal "
                        "with the path of your file:");
    ImGui::TextWrapped("./%s %s", program.filename().c_str(), arguments);
    if (ImGui::SmallButton("Copy command"))
        SDL_SetClipboardText((shell_quoted(program.string()) + " " + arguments).c_str());
#endif
}

void Window::frame() {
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

    const ImGuiViewport *view = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(view->Pos);
    ImGui::SetNextWindowSize(view->Size);
    ImGui::Begin("OceanCrab", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PushFont(title_font);
    ImGui::TextUnformatted("Ocean Crab");
    ImGui::PopFont();
    ImGui::SameLine();
    ImGui::TextDisabled(OCEANCRAB_VERSION);
    ImGui::TextDisabled("SpongeBob's Truth or Square, native on your computer");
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
        ImGui::TextWrapped("The program on your disc is encrypted. The PPSSPP emulator can save it decrypted: in its "
                           "developer tools turn on \"Dump decrypted EBOOT.BIN on game boot\", start the game there once, "
                           "then press Look again.");
        ImGui::BeginDisabled(picking);
        if (ImGui::Button("Look again", button)) {
            message_.clear();
            refresh();
            if (need_ == Need::Executable) message_ = "PPSSPP has not saved it yet.";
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
        ImGui::TextDisabled("In the game, F1 opens the settings.");
    }
    if (!message_.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.f, 0.75f, 0.4f, 1.f));
        ImGui::TextWrapped("%s", message_.c_str());
        ImGui::PopStyleColor();
    }
    ImGui::PopTextWrapPos();
    ImGui::SetCursorPosY(ImGui::GetWindowHeight() - 32 * scale_ - ImGui::GetTextLineHeight());
    ImGui::TextDisabled("%s", where_.data.string().c_str());
    ImGui::End();
}

int Window::run() {
    if (!open()) {
        std::cerr << "Cannot open a window: " << SDL_GetError() << "\n";
        return 1;
    }
    refresh();
    // OCEANCRAB_SHOT=<bmp>: draw a few frames, save the window and leave (tests).
    const char *shot = std::getenv("OCEANCRAB_SHOT");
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
        frame();
        ImGui::Render();
        SDL_RenderClear(renderer_);
        ImGui_ImplSDLRenderer2_RenderDrawData(ImGui::GetDrawData(), renderer_);
        if (shot != nullptr && frames == 30) {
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
