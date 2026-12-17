#pragma once
// The launcher's pictures, sounds and movies, from the player's own disc:
//   PSP_GAME/PIC1.PNG   the XMB background      PSP_GAME/ICON0.PNG  the game's icon
//   PSP_GAME/ICON1.PMF  the icon's animation    PSP_GAME/SND0.AT3   its music
//   PSP_GAME/USRDIR/movies*/*.bik               the movie player
// PNGs load with stb_image. The rest needs FFmpeg (OCEANCRAB_MEDIA, CMake
// OCEANCRAB_FFMPEG): without it the launcher shows the pictures and no more.

#include <SDL.h>

#include <atomic>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace oceancrab {

struct Image {
    int width{};
    int height{};
    std::vector<std::uint8_t> rgba;
};

// A PNG, JPEG (turned as its EXIF says) or BMP.
std::optional<Image> load_png(const std::filesystem::path &file);
[[nodiscard]] bool media_available();  // built with FFmpeg

// A short video, every frame decoded (the 10-second icon animation).
struct Clip {
    int width{};
    int height{};
    double fps{30.0};
    std::vector<std::vector<std::uint8_t>> frames;  // RGBA
};
std::optional<Clip> decode_clip(const std::filesystem::path &file, std::size_t max_frames = 600u);

// The launcher's sound: the menu music, looped, and a movie's soundtrack.
// Interleaved stereo float at kMixRate.
constexpr int kMixRate = 48000;
class Mixer {
public:
    Mixer();
    ~Mixer();
    [[nodiscard]] bool open() const { return device_ != 0; }

    // `plays` times through, fading out at the end of the last (then music_ended); 0 = for ever.
    void set_music(std::vector<float> samples, unsigned plays = 0u);
    void set_music_volume(float volume);  // fades towards it
    [[nodiscard]] bool has_music();
    [[nodiscard]] bool music_ended();

    // A movie's audio: pushed as it is decoded.
    void movie_push(const float *samples, std::size_t frames);
    void movie_clear();
    [[nodiscard]] std::size_t movie_queued();
    // Stereo frames of movie audio played since movie_clear (the movie's clock).
    [[nodiscard]] std::uint64_t movie_played() const { return movie_played_; }
    void set_movie_paused(bool paused) { movie_paused_ = paused; }

private:
    static void callback(void *self, Uint8 *stream, int length);
    void mix(float *out, std::size_t frames);

    SDL_AudioDeviceID device_{};
    std::mutex mutex_;
    std::vector<float> music_;
    std::size_t music_at_{};
    unsigned music_plays_{};  // left, counting this one; 0 = for ever
    bool music_ended_{};
    float music_volume_{};
    float music_target_{1.f};
    std::deque<float> movie_;
    std::atomic<std::uint64_t> movie_played_{0};
    std::atomic<bool> movie_paused_{false};
};

// The music, decoded whole. Empty when it cannot be read.
std::vector<float> decode_music(const std::filesystem::path &file);

// The game's level music (USRDIR/sound/music/*.wav): PSP VAG, mono ADPCM
// ("VAGp", big-endian data size @0x0C and rate @0x10, data from 0x30). Needs
// no FFmpeg. Empty when it is not one.
std::vector<float> decode_vag(const std::filesystem::path &file);
struct MusicTrack {
    std::filesystem::path path;  // empty = the menu theme (SND0.AT3)
    std::string title;
};
// The menu theme, then the disc's music.
std::vector<MusicTrack> find_music(const std::filesystem::path &psp_game);

// A movie, decoded on a thread of its own: frames to show, and audio for the mixer.
class Movie {
public:
    // Without sound (the launcher's background), `speed` times as fast.
    Movie(const std::filesystem::path &file, Mixer &mixer, bool sound = true, double speed = 1.0);
    ~Movie();
    [[nodiscard]] bool ok() const { return ok_; }
    [[nodiscard]] const std::string &error() const { return error_; }
    [[nodiscard]] int width() const { return width_; }
    [[nodiscard]] int height() const { return height_; }
    [[nodiscard]] double duration() const { return duration_; }
    [[nodiscard]] double position() const;  // seconds
    [[nodiscard]] bool finished() const;
    void set_paused(bool paused);
    [[nodiscard]] bool paused() const { return paused_; }
    // The frame to show now, if it changed since the last call (RGBA, width x height).
    bool take_frame(std::vector<std::uint8_t> &rgba);

private:
    struct Frame {
        double time{};
        std::vector<std::uint8_t> rgba;
    };
    void decode();

    Mixer &mixer_;
    std::filesystem::path file_;
    bool ok_{};
    std::string error_;
    int width_{};
    int height_{};
    double duration_{};
    bool has_audio_{};
    double speed_{1.0};
    std::atomic<bool> stop_{false};
    std::atomic<bool> done_{false};
    std::atomic<bool> paused_{false};
    std::mutex mutex_;
    std::deque<Frame> frames_;
    double shown_{-1.0};
    // Without audio the clock is the wall clock.
    std::uint64_t start_ticks_{};
    std::uint64_t paused_ticks_{};
    std::uint64_t paused_at_{};
    std::thread thread_;
    struct State;
    std::unique_ptr<State> state_;
};

// The movies on the disc, by folder.
struct MovieFile {
    std::filesystem::path path;
    std::string title;  // from its name
};
struct MovieFolder {
    std::string title;
    std::vector<MovieFile> movies;
};
std::vector<MovieFolder> find_movies(const std::filesystem::path &usrdir);

}  // namespace oceancrab
