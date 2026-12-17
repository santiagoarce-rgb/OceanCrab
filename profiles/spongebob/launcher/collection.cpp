#include "collection.hpp"

#include <algorithm>
#include <cctype>

namespace fs = std::filesystem;

namespace oceancrab {

namespace {

std::string lower(std::string text) {
    for (char &c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

// "manual_page_3" -> "Manual page 3".
std::string title_of(const fs::path &file) {
    std::string title = file.stem().string();
    for (char &c : title)
        if (c == '_' || c == '-') c = ' ';
    if (!title.empty()) title[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(title[0])));
    return title;
}

// Names compared with their numbers as numbers: "page 2" before "page 10".
bool natural_less(const std::string &a, const std::string &b) {
    std::size_t i = 0u, j = 0u;
    while (i < a.size() && j < b.size()) {
        if (std::isdigit(static_cast<unsigned char>(a[i])) && std::isdigit(static_cast<unsigned char>(b[j]))) {
            std::size_t ei = i, ej = j;
            while (ei < a.size() && std::isdigit(static_cast<unsigned char>(a[ei]))) ++ei;
            while (ej < b.size() && std::isdigit(static_cast<unsigned char>(b[ej]))) ++ej;
            const std::string na = a.substr(i, ei - i), nb = b.substr(j, ej - j);
            const std::size_t za = na.find_first_not_of('0'), zb = nb.find_first_not_of('0');
            const std::string ta = za == std::string::npos ? "" : na.substr(za), tb = zb == std::string::npos ? "" : nb.substr(zb);
            if (ta.size() != tb.size()) return ta.size() < tb.size();
            if (ta != tb) return ta < tb;
            i = ei;
            j = ej;
            continue;
        }
        const int ca = std::tolower(static_cast<unsigned char>(a[i])), cb = std::tolower(static_cast<unsigned char>(b[j]));
        if (ca != cb) return ca < cb;
        ++i;
        ++j;
    }
    return a.size() - i < b.size() - j;
}

}  // namespace

Image shrink(const Image &image, int longest) {
    const int big = std::max(image.width, image.height);
    if (big <= longest || big == 0) return image;
    const int w = std::max(1, image.width * longest / big), h = std::max(1, image.height * longest / big);
    Image out{w, h, std::vector<std::uint8_t>(static_cast<std::size_t>(w) * h * 4u)};
    for (int y = 0; y < h; ++y) {
        const int y0 = y * image.height / h, y1 = std::max(y0 + 1, (y + 1) * image.height / h);
        for (int x = 0; x < w; ++x) {
            const int x0 = x * image.width / w, x1 = std::max(x0 + 1, (x + 1) * image.width / w);
            unsigned sum[4]{};
            for (int sy = y0; sy < y1; ++sy)
                for (int sx = x0; sx < x1; ++sx)
                    for (int c = 0; c < 4; ++c) sum[c] += image.rgba[(static_cast<std::size_t>(sy) * image.width + sx) * 4u + c];
            const unsigned n = static_cast<unsigned>((y1 - y0) * (x1 - x0));
            for (int c = 0; c < 4; ++c) out.rgba[(static_cast<std::size_t>(y) * w + x) * 4u + c] = static_cast<std::uint8_t>(sum[c] / n);
        }
    }
    return out;
}

Collection::Collection(fs::path folder) : folder_(std::move(folder)) {
    std::error_code error;
    fs::create_directories(folder_, error);
    thread_ = std::thread([this] { scan(); });
}

Collection::~Collection() {
    stop_ = true;
    if (thread_.joinable()) thread_.join();
}

void Collection::scan() {
    std::vector<fs::path> files;
    std::error_code error;
    for (const auto &entry : fs::recursive_directory_iterator(folder_, fs::directory_options::skip_permission_denied, error)) {
        const std::string extension = lower(entry.path().extension().string());
        if (entry.is_regular_file(error) && (extension == ".png" || extension == ".jpg" || extension == ".jpeg" || extension == ".bmp"))
            files.push_back(entry.path());
    }
    std::sort(files.begin(), files.end(), [&](const fs::path &a, const fs::path &b) {
        return natural_less(fs::relative(a, folder_, error).string(), fs::relative(b, folder_, error).string());
    });
    std::vector<CollectionItem> items;
    for (std::size_t i = 0u; i < files.size() && !stop_; ++i) {
        CollectionItem item{files[i], title_of(files[i])};
        if (std::optional<Image> picture = load_png(files[i])) {
            item.width = picture->width;
            item.height = picture->height;
            item.thumbnail = shrink(*picture, 320);
        }
        items.push_back(std::move(item));
        progress_ = static_cast<float>(i + 1u) / static_cast<float>(files.size());
    }
    items_ = std::move(items);
    ready_ = true;
}

}  // namespace oceancrab
