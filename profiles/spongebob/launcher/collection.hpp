#pragma once
// "Your collection" in the launcher's museum: the player's own scans and photos
// of the box, the manual and the UMD, from <data>/collection (PNG, JPEG, BMP).

#include "media.hpp"

#include <atomic>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace oceancrab {

struct CollectionItem {
    std::filesystem::path file;
    std::string title;  // "Manual page 3" from manual_page_3.jpg
    int width{}, height{};
    std::optional<Image> thumbnail;  // at most 320 pixels on its long side
};

class Collection {
public:
    explicit Collection(std::filesystem::path folder);
    ~Collection();
    [[nodiscard]] const std::filesystem::path &folder() const { return folder_; }
    [[nodiscard]] bool ready() const { return ready_; }
    [[nodiscard]] float progress() const { return progress_; }
    // Once ready: sorted by file name (numbers in order).
    [[nodiscard]] std::vector<CollectionItem> &items() { return items_; }

private:
    void scan();
    std::filesystem::path folder_;
    std::vector<CollectionItem> items_;
    std::atomic<bool> ready_{false}, stop_{false};
    std::atomic<float> progress_{0.f};
    std::thread thread_;
};

// A smaller copy, `longest` pixels on its long side at most (box filter).
[[nodiscard]] Image shrink(const Image &image, int longest);

}  // namespace oceancrab
