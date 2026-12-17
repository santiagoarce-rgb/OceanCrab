#include "media.hpp"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_BMP
#define STBI_NO_STDIO
#include <stb_image.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>

#ifdef OCEANCRAB_MEDIA
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}
#endif

namespace oceancrab {

namespace fs = std::filesystem;

namespace {

// A JPEG's EXIF orientation (1 upright, 3 upside down, 6 turned right, 8 turned left), as phones save photos.
int jpeg_orientation(const std::vector<char> &bytes) {
    const auto byte = [&](std::size_t i) { return i < bytes.size() ? static_cast<unsigned>(static_cast<unsigned char>(bytes[i])) : 0u; };
    if (byte(0) != 0xFFu || byte(1) != 0xD8u) return 1;
    for (std::size_t at = 2u; at + 4u < bytes.size();) {
        if (byte(at) != 0xFFu) return 1;
        const unsigned marker = byte(at + 1u), length = byte(at + 2u) << 8 | byte(at + 3u);
        if (marker == 0xDAu) return 1;  // the picture starts: no EXIF before it
        if (marker == 0xE1u && length > 14u && std::memcmp(bytes.data() + at + 4u, "Exif\0\0", 6u) == 0) {
            const std::size_t tiff = at + 10u;
            const bool little = byte(tiff) == 'I';
            const auto u16 = [&](std::size_t i) { return little ? byte(i) | byte(i + 1u) << 8 : byte(i) << 8 | byte(i + 1u); };
            const auto u32 = [&](std::size_t i) { return little ? u16(i) | u16(i + 2u) << 16 : u16(i) << 16 | u16(i + 2u); };
            const std::size_t ifd = tiff + u32(tiff + 4u);
            const unsigned entries = u16(ifd);
            for (unsigned i = 0u; i < entries && i < 512u; ++i) {
                const std::size_t entry = ifd + 2u + i * 12u;
                if (u16(entry) == 0x0112u) return static_cast<int>(u16(entry + 8u));
            }
            return 1;
        }
        at += 2u + length;
    }
    return 1;
}

// Turns the picture the way its orientation says.
void orient(Image &image, int orientation) {
    if (orientation != 3 && orientation != 6 && orientation != 8) return;
    const int w = image.width, h = image.height;
    std::vector<std::uint8_t> out(image.rgba.size());
    const bool turn = orientation != 3;
    const int ow = turn ? h : w;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            int nx = x, ny = y;
            if (orientation == 3) nx = w - 1 - x, ny = h - 1 - y;
            if (orientation == 6) nx = h - 1 - y, ny = x;
            if (orientation == 8) nx = y, ny = w - 1 - x;
            std::memcpy(&out[(static_cast<std::size_t>(ny) * ow + nx) * 4u], &image.rgba[(static_cast<std::size_t>(y) * w + x) * 4u], 4u);
        }
    image.rgba = std::move(out);
    if (turn) std::swap(image.width, image.height);
}

}  // namespace

std::optional<Image> load_png(const fs::path &file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return std::nullopt;
    const std::vector<char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    int width = 0, height = 0, channels = 0;
    stbi_uc *pixels = stbi_load_from_memory(reinterpret_cast<const stbi_uc *>(bytes.data()),
                                            static_cast<int>(bytes.size()), &width, &height, &channels, 4);
    if (pixels == nullptr) return std::nullopt;
    Image image{width, height, std::vector<std::uint8_t>(pixels, pixels + static_cast<std::size_t>(width) * height * 4u)};
    stbi_image_free(pixels);
    orient(image, jpeg_orientation(bytes));
    return image;
}

// --- the mixer ---

Mixer::Mixer() {
    if (SDL_WasInit(SDL_INIT_AUDIO) == 0 && SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) return;
    SDL_AudioSpec want{};
    want.freq = kMixRate;
    want.format = AUDIO_F32SYS;
    want.channels = 2;
    want.samples = 1024;
    want.callback = &Mixer::callback;
    want.userdata = this;
    device_ = SDL_OpenAudioDevice(nullptr, 0, &want, nullptr, 0);
    if (device_ != 0) SDL_PauseAudioDevice(device_, 0);
}

Mixer::~Mixer() {
    if (device_ != 0) SDL_CloseAudioDevice(device_);
}

void Mixer::callback(void *self, Uint8 *stream, int length) {
    static_cast<Mixer *>(self)->mix(reinterpret_cast<float *>(stream), static_cast<std::size_t>(length) / (2u * sizeof(float)));
}

void Mixer::mix(float *out, std::size_t frames) {
    const std::lock_guard<std::mutex> lock(mutex_);
    const float step = 1.f / (0.6f * kMixRate);  // a fade takes 0.6 s
    const bool paused = movie_paused_;
    std::size_t played = 0u;
    for (std::size_t i = 0u; i < frames; ++i) {
        float left = 0.f, right = 0.f;
        if (music_volume_ < music_target_) music_volume_ = std::min(music_target_, music_volume_ + step);
        else if (music_volume_ > music_target_) music_volume_ = std::max(music_target_, music_volume_ - step);
        if (!music_.empty() && !music_ended_) {
            float gain = music_volume_;
            if (music_plays_ == 1u) {  // the last time through: fade out over its last seconds
                const float left_frames = static_cast<float>((music_.size() - music_at_) / 2u);
                gain *= std::min(1.f, left_frames / (2.5f * kMixRate));
            }
            if (gain > 0.f) {
                left = music_[music_at_] * gain;
                right = music_[music_at_ + 1u] * gain;
            }
            music_at_ += 2u;
            if (music_at_ >= music_.size()) {
                music_at_ = 0u;
                if (music_plays_ == 1u) music_ended_ = true;
                else if (music_plays_ > 1u) --music_plays_;
            }
        }
        if (!paused && movie_.size() >= 2u) {
            left += movie_.front();
            movie_.pop_front();
            right += movie_.front();
            movie_.pop_front();
            ++played;
        }
        out[i * 2u] = std::clamp(left, -1.f, 1.f);
        out[i * 2u + 1u] = std::clamp(right, -1.f, 1.f);
    }
    movie_played_ += played;
}

void Mixer::set_music(std::vector<float> samples, unsigned plays) {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (samples.size() % 2u != 0u) samples.pop_back();
    music_ = std::move(samples);
    music_at_ = 0u;
    music_plays_ = plays;
    music_ended_ = false;
    music_volume_ = 0.f;  // fade in
}

void Mixer::set_music_volume(float volume) {
    const std::lock_guard<std::mutex> lock(mutex_);
    music_target_ = std::clamp(volume, 0.f, 1.f);
}

bool Mixer::has_music() {
    const std::lock_guard<std::mutex> lock(mutex_);
    return !music_.empty();
}

bool Mixer::music_ended() {
    const std::lock_guard<std::mutex> lock(mutex_);
    return music_ended_;
}

void Mixer::movie_push(const float *samples, std::size_t frames) {
    const std::lock_guard<std::mutex> lock(mutex_);
    movie_.insert(movie_.end(), samples, samples + frames * 2u);
}

void Mixer::movie_clear() {
    const std::lock_guard<std::mutex> lock(mutex_);
    movie_.clear();
    movie_played_ = 0u;
    movie_paused_ = false;
}

std::size_t Mixer::movie_queued() {
    const std::lock_guard<std::mutex> lock(mutex_);
    return movie_.size() / 2u;
}

// --- FFmpeg ---

#ifdef OCEANCRAB_MEDIA
namespace {

struct Input {
    AVFormatContext *format{};
    AVCodecContext *video{};
    AVCodecContext *audio{};
    int video_stream{-1};
    int audio_stream{-1};
    SwsContext *scale{};
    SwrContext *resample{};
    AVPacket *packet{av_packet_alloc()};
    AVFrame *frame{av_frame_alloc()};

    ~Input() {
        av_frame_free(&frame);
        av_packet_free(&packet);
        sws_freeContext(scale);
        swr_free(&resample);
        avcodec_free_context(&video);
        avcodec_free_context(&audio);
        avformat_close_input(&format);
    }

    AVCodecContext *open_stream(int index) {
        const AVCodecParameters *parameters = format->streams[index]->codecpar;
        const AVCodec *codec = avcodec_find_decoder(parameters->codec_id);
        if (codec == nullptr) return nullptr;
        AVCodecContext *context = avcodec_alloc_context3(codec);
        if (context == nullptr) return nullptr;
        context->thread_count = 2;
        if (avcodec_parameters_to_context(context, parameters) < 0 || avcodec_open2(context, codec, nullptr) < 0) {
            avcodec_free_context(&context);
            return nullptr;
        }
        return context;
    }

    // Empty when it opened.
    std::string open(const fs::path &file, bool want_video, bool want_audio) {
        av_log_set_level(AV_LOG_QUIET);
        if (avformat_open_input(&format, file.string().c_str(), nullptr, nullptr) < 0) return "Cannot open the file.";
        if (avformat_find_stream_info(format, nullptr) < 0) return "Cannot read the file.";
        if (want_video) {
            video_stream = av_find_best_stream(format, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
            if (video_stream >= 0) video = open_stream(video_stream);
            if (video == nullptr) video_stream = -1;
        }
        if (want_audio) {
            audio_stream = av_find_best_stream(format, AVMEDIA_TYPE_AUDIO, -1, video_stream, nullptr, 0);
            if (audio_stream >= 0) audio = open_stream(audio_stream);
            if (audio == nullptr) audio_stream = -1;
            if (audio != nullptr) {
                AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
                if (swr_alloc_set_opts2(&resample, &stereo, AV_SAMPLE_FMT_FLT, kMixRate, &audio->ch_layout,
                                        audio->sample_fmt, audio->sample_rate, 0, nullptr) < 0 ||
                    swr_init(resample) < 0) {
                    avcodec_free_context(&audio);
                    audio_stream = -1;
                }
            }
        }
        if (video == nullptr && audio == nullptr) return "Nothing in the file can be played.";
        return {};
    }

    std::vector<std::uint8_t> to_rgba(const AVFrame *picture) {
        scale = sws_getCachedContext(scale, picture->width, picture->height, static_cast<AVPixelFormat>(picture->format),
                                     picture->width, picture->height, AV_PIX_FMT_RGBA, SWS_BILINEAR, nullptr, nullptr,
                                     nullptr);
        std::vector<std::uint8_t> rgba(static_cast<std::size_t>(picture->width) * picture->height * 4u);
        if (scale == nullptr) return rgba;
        std::uint8_t *planes[1] = {rgba.data()};
        const int pitch[1] = {picture->width * 4};
        sws_scale(scale, picture->data, picture->linesize, 0, picture->height, planes, pitch);
        return rgba;
    }

    std::vector<float> to_stereo(const AVFrame *sound) {
        const int most = swr_get_out_samples(resample, sound->nb_samples);
        std::vector<float> out(static_cast<std::size_t>(std::max(most, 0)) * 2u);
        std::uint8_t *planes[1] = {reinterpret_cast<std::uint8_t *>(out.data())};
        const int made = swr_convert(resample, planes, most, const_cast<const std::uint8_t **>(sound->extended_data),
                                     sound->nb_samples);
        out.resize(static_cast<std::size_t>(std::max(made, 0)) * 2u);
        return out;
    }

    double seconds(const AVFrame *picture, int stream) const {
        const std::int64_t pts = picture->best_effort_timestamp;
        if (pts == AV_NOPTS_VALUE) return -1.0;
        return static_cast<double>(pts) * av_q2d(format->streams[stream]->time_base);
    }

    // Reads on until a decoder gives a frame; calls on_video / on_audio. False at the end.
    template <typename Video, typename Audio>
    bool step(Video &&on_video, Audio &&on_audio) {
        const auto drain = [&](AVCodecContext *context, int stream) {
            bool any = false;
            while (avcodec_receive_frame(context, frame) == 0) {
                if (stream == video_stream) on_video(frame);
                else on_audio(frame);
                av_frame_unref(frame);
                any = true;
            }
            return any;
        };
        const int read = av_read_frame(format, packet);
        if (read < 0) {
            // The end: flush the decoders.
            bool any = false;
            for (auto [context, stream] : {std::pair{video, video_stream}, std::pair{audio, audio_stream}}) {
                if (context == nullptr) continue;
                avcodec_send_packet(context, nullptr);
                any = drain(context, stream) || any;
            }
            return false;
        }
        AVCodecContext *context = packet->stream_index == video_stream   ? video
                                  : packet->stream_index == audio_stream ? audio
                                                                         : nullptr;
        if (context != nullptr && avcodec_send_packet(context, packet) == 0) drain(context, packet->stream_index);
        av_packet_unref(packet);
        return true;
    }
};

}  // namespace
#endif

bool media_available() {
#ifdef OCEANCRAB_MEDIA
    return true;
#else
    return false;
#endif
}

std::optional<Clip> decode_clip([[maybe_unused]] const fs::path &file, [[maybe_unused]] std::size_t max_frames) {
#ifdef OCEANCRAB_MEDIA
    Input input;
    if (!input.open(file, true, false).empty() || input.video == nullptr) return std::nullopt;
    Clip clip;
    const AVRational rate = av_guess_frame_rate(input.format, input.format->streams[input.video_stream], nullptr);
    if (rate.num > 0 && rate.den > 0) clip.fps = av_q2d(rate);
    const auto take = [&](AVFrame *picture) {
        if (clip.frames.size() >= max_frames) return;
        clip.width = picture->width;
        clip.height = picture->height;
        clip.frames.push_back(input.to_rgba(picture));
    };
    while (input.step(take, [](AVFrame *) {}) && clip.frames.size() < max_frames) {
    }
    if (clip.frames.empty()) return std::nullopt;
    return clip;
#else
    return std::nullopt;
#endif
}

std::vector<float> decode_music([[maybe_unused]] const fs::path &file) {
    std::vector<float> samples;
#ifdef OCEANCRAB_MEDIA
    Input input;
    if (!input.open(file, false, true).empty() || input.audio == nullptr) return samples;
    const auto take = [&](AVFrame *sound) {
        const std::vector<float> part = input.to_stereo(sound);
        samples.insert(samples.end(), part.begin(), part.end());
    };
    while (input.step([](AVFrame *) {}, take)) {
    }
#endif
    return samples;
}

// --- the level music (VAG) ---

std::vector<float> decode_vag(const fs::path &file) {
    std::vector<float> out;
    std::ifstream in(file, std::ios::binary);
    const std::string data((std::istreambuf_iterator<char>(in)), {});
    if (data.size() < 0x40u || data.compare(0u, 4u, "VAGp") != 0) return out;
    const auto be32 = [&](std::size_t at) {
        return (static_cast<std::uint32_t>(static_cast<unsigned char>(data[at])) << 24u) |
               (static_cast<std::uint32_t>(static_cast<unsigned char>(data[at + 1u])) << 16u) |
               (static_cast<std::uint32_t>(static_cast<unsigned char>(data[at + 2u])) << 8u) |
               static_cast<unsigned char>(data[at + 3u]);
    };
    const std::uint32_t rate = std::clamp<std::uint32_t>(be32(0x10u), 4000u, 96000u);
    const std::size_t end = std::min<std::size_t>(data.size(), 0x30u + be32(0x0Cu));
    static constexpr int kFilter0[5] = {0, 60, 115, 98, 122}, kFilter1[5] = {0, 0, -52, -55, -60};
    std::vector<float> mono;
    int history1 = 0, history2 = 0;
    for (std::size_t block = 0x30u; block + 16u <= end; block += 16u) {
        const unsigned header = static_cast<unsigned char>(data[block]);
        const unsigned flags = static_cast<unsigned char>(data[block + 1u]);
        if (flags == 7u) break;
        const int shift = static_cast<int>(header & 0x0Fu), filter = std::min(4, static_cast<int>(header >> 4u));
        for (int i = 0; i < 28; ++i) {
            const unsigned byte = static_cast<unsigned char>(data[block + 2u + static_cast<std::size_t>(i / 2)]);
            int sample = static_cast<std::int16_t>(static_cast<std::uint16_t>(((i & 1) != 0 ? byte >> 4u : byte & 0x0Fu) << 12u));
            sample >>= shift;
            sample += (history1 * kFilter0[filter] + history2 * kFilter1[filter] + 32) / 64;
            sample = std::clamp(sample, -32768, 32767);
            history2 = history1;
            history1 = sample;
            mono.push_back(static_cast<float>(sample) / 32768.f);
        }
        if (flags == 1u) break;
    }
    if (mono.size() < 2u) return out;
    const double step = static_cast<double>(rate) / kMixRate;
    const std::size_t frames = static_cast<std::size_t>(static_cast<double>(mono.size() - 1u) / step);
    out.reserve(frames * 2u);
    for (std::size_t i = 0; i < frames; ++i) {
        const double at = static_cast<double>(i) * step;
        const std::size_t index = static_cast<std::size_t>(at);
        const float t = static_cast<float>(at - static_cast<double>(index));
        const float value = mono[index] + (mono[index + 1u] - mono[index]) * t;
        out.push_back(value);
        out.push_back(value);
    }
    return out;
}

std::vector<MusicTrack> find_music(const fs::path &psp_game) {
    static const std::map<std::string, std::string> known = {
        {"hub_bgm2", "SpongeBob's house"},
        {"memobj_music", "Memory objects"},
        {"sl01_bgm", "Main menu"},
        {"sl01_bgm2", "Jellyfish Fields"},
        {"sl02_bgm2", "Sandy's treedome"},
        {"sl03_bgm2", "Bikini Bottom"},
        {"sbb1_bgm_16b", "Pretending to be tuff (boss)"},
        {"sl04_bgm2", "Becoming a fry cook"},
        {"sl05_bgm2", "Santa! Santa!! SANTA!!!"},
        {"sl06_bgm2", "Mermaidman and Barnacleboy"},
        {"sbb2_bgm2", "Squidward's patty (boss)"},
        {"sl07_bgm2", "Rock Bottom"},
        {"sl08_bgm2", "Kara-TAY with Sandy"},
        {"sl09_bgm2", "Krusty Krab"},
        {"sbb3_bgm2", "Plankton (final boss)"},
    };
    std::vector<MusicTrack> tracks{{fs::path(), "Menu theme (the PSP's)"}};
    std::vector<MusicTrack> found;
    std::error_code error;
    for (const auto &entry : fs::directory_iterator(psp_game / "USRDIR" / "sound" / "music", error)) {
        std::string stem = entry.path().stem().string();
        std::transform(stem.begin(), stem.end(), stem.begin(), [](unsigned char c) { return std::tolower(c); });
        std::string extension = entry.path().extension().string();
        std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return std::tolower(c); });
        if (!entry.is_regular_file(error) || extension != ".wav") continue;
        const auto it = known.find(stem);
        found.push_back({entry.path(), it != known.end() ? it->second : entry.path().stem().string()});
    }
    // In the order of the story.
    static const char *order[] = {"sl01_bgm", "hub_bgm2", "sl01_bgm2", "sl02_bgm2", "sl03_bgm2", "sbb1_bgm_16b",
                                  "sl04_bgm2", "sl05_bgm2", "sl06_bgm2", "sbb2_bgm2", "sl07_bgm2", "sl08_bgm2",
                                  "sl09_bgm2", "sbb3_bgm2", "memobj_music"};
    const auto rank = [](const MusicTrack &track) {
        std::string stem = track.path.stem().string();
        std::transform(stem.begin(), stem.end(), stem.begin(), [](unsigned char c) { return std::tolower(c); });
        for (std::size_t i = 0; i < std::size(order); ++i)
            if (stem == order[i]) return i;
        return std::size(order);
    };
    std::sort(found.begin(), found.end(), [&](const MusicTrack &a, const MusicTrack &b) { return rank(a) < rank(b); });
    tracks.insert(tracks.end(), found.begin(), found.end());
    return tracks;
}

// --- movies ---

struct Movie::State {
#ifdef OCEANCRAB_MEDIA
    Input input;
#endif
};

Movie::Movie(const fs::path &file, Mixer &mixer, bool sound, double speed)
    : mixer_(mixer), file_(file), speed_(speed), state_(std::make_unique<State>()) {
#ifdef OCEANCRAB_MEDIA
    error_ = state_->input.open(file, true, sound && mixer.open());
    if (!error_.empty()) return;
    Input &input = state_->input;
    if (input.video != nullptr) {
        width_ = input.video->width;
        height_ = input.video->height;
    }
    if (input.format->duration > 0) duration_ = static_cast<double>(input.format->duration) / AV_TIME_BASE;
    has_audio_ = input.audio != nullptr;
    ok_ = true;
    if (has_audio_) mixer_.movie_clear();
    start_ticks_ = SDL_GetTicks64();
    thread_ = std::thread([this] { decode(); });
#else
    error_ = "This build of Ocean Crab cannot play movies (it was built without FFmpeg).";
#endif
}

Movie::~Movie() {
    stop_ = true;
    if (thread_.joinable()) thread_.join();
    if (has_audio_) mixer_.movie_clear();
}

void Movie::decode() {
#ifdef OCEANCRAB_MEDIA
    Input &input = state_->input;
    double last_time = 0.0;
    const double frame_time = [&] {
        if (input.video == nullptr) return 1.0 / 30.0;
        const AVRational rate = av_guess_frame_rate(input.format, input.format->streams[input.video_stream], nullptr);
        return rate.num > 0 ? av_q2d(av_inv_q(rate)) : 1.0 / 30.0;
    }();
    const auto on_video = [&](AVFrame *picture) {
        double time = input.seconds(picture, input.video_stream);
        if (time < 0.0) time = last_time + frame_time;
        last_time = time;
        Frame frame{time, input.to_rgba(picture)};
        const std::lock_guard<std::mutex> lock(mutex_);
        frames_.push_back(std::move(frame));
    };
    const auto on_audio = [&](AVFrame *sound) {
        const std::vector<float> part = input.to_stereo(sound);
        mixer_.movie_push(part.data(), part.size() / 2u);
    };
    while (!stop_) {
        // Stay a little ahead of the clock.
        bool full;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            full = frames_.size() >= 12u;
        }
        if (has_audio_ && mixer_.movie_queued() > static_cast<std::size_t>(kMixRate)) full = true;
        if (has_audio_ && mixer_.movie_queued() < static_cast<std::size_t>(kMixRate / 4)) full = false;
        if (full) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            continue;
        }
        if (!input.step(on_video, on_audio)) break;
    }
#endif
    done_ = true;
}

double Movie::position() const {
    if (has_audio_) return static_cast<double>(mixer_.movie_played()) / kMixRate;
    const std::uint64_t now = paused_ ? paused_at_ : SDL_GetTicks64();
    return static_cast<double>(now - start_ticks_ - paused_ticks_) / 1000.0 * speed_;
}

void Movie::set_paused(bool paused) {
    if (paused == paused_) return;
    if (paused) paused_at_ = SDL_GetTicks64();
    else paused_ticks_ += SDL_GetTicks64() - paused_at_;
    paused_ = paused;
    mixer_.set_movie_paused(paused);
}

bool Movie::finished() const {
    if (!ok_) return true;
    if (!done_) return false;
    auto &self = const_cast<Movie &>(*this);
    const std::lock_guard<std::mutex> lock(self.mutex_);
    return frames_.empty() && (!has_audio_ || self.mixer_.movie_queued() == 0u);
}

bool Movie::take_frame(std::vector<std::uint8_t> &rgba) {
    const double now = position();
    const std::lock_guard<std::mutex> lock(mutex_);
    bool changed = false;
    // The latest frame that is due; late ones are dropped.
    while (!frames_.empty() && frames_.front().time <= now + 0.005) {
        rgba = std::move(frames_.front().rgba);
        shown_ = frames_.front().time;
        frames_.pop_front();
        changed = true;
    }
    // Audio ran out first (or there is none left): show what remains at its pace.
    if (!changed && done_ && has_audio_ && !frames_.empty() && mixer_.movie_queued() == 0u) {
        rgba = std::move(frames_.front().rgba);
        frames_.pop_front();
        changed = true;
    }
    return changed;
}

// --- the movie list ---

namespace {

std::string title_of(const fs::path &file) {
    static const std::map<std::string, std::string> known = {
        {"mainintro", "Opening"},          {"gameintro04s", "Game intro"},   {"gameoutro", "Ending"},
        {"thq", "THQ logo"},               {"nick", "Nickelodeon logo"},     {"blt", "Blitz Games logo"},
        {"instruct_cnc", "How to play: Cook 'n' Cram"}, {"instruct_cp", "How to play: Cooking pot"},
        {"instruct_wp", "How to play: Whack-a-plankton"},
    };
    std::string name = file.stem().string();
    std::string lower = name;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return std::tolower(c); });
    if (const auto it = known.find(lower); it != known.end()) return it->second;
    if (lower.starts_with("new_v9") && lower.size() == 8u) return "Concept art " + lower.substr(6);
    if (lower.size() > 7u && lower.starts_with("sl") && lower.ends_with("_ending"))
        return "Level " + std::to_string(std::atoi(lower.c_str() + 2)) + " ending";
    std::replace(name.begin(), name.end(), '_', ' ');
    if (!name.empty()) name[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(name[0])));
    return name;
}

}  // namespace

std::vector<MovieFolder> find_movies(const fs::path &usrdir) {
    std::vector<MovieFolder> folders;
    for (const auto &[folder, title] : {std::pair{"movies", "Cutscenes"}, std::pair{"movies_de", "Cutscenes (German)"},
                                        std::pair{"moviescom", "Concept art and logos"}}) {
        std::error_code error;
        MovieFolder found{title, {}};
        for (const auto &entry : fs::directory_iterator(usrdir / folder, error)) {
            std::string extension = entry.path().extension().string();
            std::transform(extension.begin(), extension.end(), extension.begin(),
                           [](unsigned char c) { return std::tolower(c); });
            if (entry.is_regular_file() && extension == ".bik") found.movies.push_back({entry.path(), title_of(entry.path())});
        }
        const auto lower = [](const MovieFile &movie) {
            std::string name = movie.path.filename().string();
            std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return std::tolower(c); });
            return name;
        };
        std::sort(found.movies.begin(), found.movies.end(),
                  [&](const MovieFile &a, const MovieFile &b) { return lower(a) < lower(b); });
        if (!found.movies.empty()) folders.push_back(std::move(found));
    }
    return folders;
}

}  // namespace oceancrab
