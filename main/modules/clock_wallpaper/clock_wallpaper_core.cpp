#include "clock_wallpaper_core.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <sys/stat.h>

#include "modules/image/jpeg_rgb565.hpp"

namespace clock_wallpaper {
namespace {

struct File {
    FILE *f;
    explicit File(const char *path, const char *mode = "rb"): f(fopen(path, mode)) {}
    ~File() { if (f) fclose(f); }
};

constexpr char kSelectionFile[] = "selected.txt";

std::string lower(std::string text)
{
    for (char &c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

bool ends_with(const std::string &name, const char *suffix)
{
    const std::string text = lower(name);
    const size_t length = strlen(suffix);
    return text.size() > length && text.compare(text.size() - length, length, suffix) == 0;
}

bool is_wallpaper_name(const std::string &name)
{
    if (name.empty() || name[0] == '.') return false;
    return ends_with(name, ".jpg") || ends_with(name, ".jpeg") || is_animation(name);
}

} // namespace

const char *to_string(LoadResult result)
{
    switch (result) {
    case LoadResult::Ok: return "ok";
    case LoadResult::Missing: return "missing";
    case LoadResult::TooLarge: return "too large";
    case LoadResult::Unsupported: return "unsupported";
    case LoadResult::NoMemory: return "no memory";
    }
    return "unknown";
}

bool stat_file(const char *path, FileStamp &stamp)
{
    struct stat info {};
    if (!path || stat(path, &info) != 0 || !S_ISREG(info.st_mode)) return false;
    stamp.size = static_cast<long long>(info.st_size);
    stamp.modified = static_cast<long long>(info.st_mtime);
    return true;
}

bool is_animation(const std::string &name)
{
    return ends_with(name, ".mjpeg") || ends_with(name, ".mjpg");
}

FrameReader::Parse FrameReader::parse(size_t &length, size_t &skip)
{
    // Drop anything before the start marker.
    size_t start = 0;
    while (start + 1 < fill_ && !(data_[start] == 0xFF && data_[start + 1] == 0xD8)) ++start;
    if (start > 0) {
        skip = start;
        return Parse::Skip;
    }
    if (fill_ < 2) return Parse::NeedMore;

    size_t pos = scan_ > 2 ? scan_ : 2;
    bool in_scan = scan_ > 2;
    for (;;) {
        if (in_scan) {
            // Entropy data: a marker other than a stuffed zero or a restart ends it.
            while (pos + 1 < fill_) {
                if (data_[pos] != 0xFF) { ++pos; continue; }
                const uint8_t code = data_[pos + 1];
                if (code == 0x00 || (code >= 0xD0 && code <= 0xD7)) { pos += 2; continue; }
                if (code == 0xFF) { ++pos; continue; }
                break;
            }
            if (pos + 1 >= fill_) {
                scan_ = pos;
                return Parse::NeedMore;
            }
            in_scan = false;
        }
        if (pos + 1 >= fill_) return Parse::NeedMore;
        if (data_[pos] != 0xFF) {
            skip = 2;
            return Parse::Skip;
        }
        const uint8_t code = data_[pos + 1];
        if (code == 0xFF) { ++pos; continue; }
        if (code == 0xD9) {
            length = pos + 2;
            return Parse::Complete;
        }
        if (code == 0xD8 || code == 0x01 || (code >= 0xD0 && code <= 0xD7)) { pos += 2; continue; }
        if (pos + 3 >= fill_) return Parse::NeedMore;
        const size_t segment = size_t(data_[pos + 2]) << 8 | data_[pos + 3];
        if (segment < 2) {
            skip = 2;
            return Parse::Skip;
        }
        if (pos + 2 + segment > fill_) return Parse::NeedMore;
        pos += 2 + segment;
        if (code == 0xDA) {
            in_scan = true;
            scan_ = pos;
        }
    }
}

FrameReader::Result FrameReader::next(Source source, void *context, const uint8_t *&frame, size_t &size)
{
    const auto drop = [this](size_t count) {
        memmove(data_, data_ + count, fill_ - count);
        fill_ -= count;
        scan_ = 0;
    };
    if (frame_ > 0) {
        drop(frame_);
        frame_ = 0;
    }
    for (;;) {
        size_t length = 0;
        size_t skip = 0;
        switch (parse(length, skip)) {
        case Parse::Complete:
            frame = data_;
            size = length;
            frame_ = length;
            return Result::Frame;
        case Parse::Skip:
            drop(skip);
            continue;
        case Parse::NeedMore:
            break;
        }
        if (fill_ == capacity_) {
            reset();
            return Result::TooLarge;
        }
        const size_t count = source(context, data_ + fill_, capacity_ - fill_);
        if (count == 0) {
            reset();
            return Result::End;
        }
        fill_ += count;
    }
}

std::vector<std::string> list_files(const char *directory)
{
    std::vector<std::string> names;
    DIR *dir = directory ? opendir(directory) : nullptr;
    if (!dir) return names;
    while (names.size() < kMaxFiles) {
        const dirent *entry = readdir(dir);
        if (!entry) break;
        if (entry->d_type != DT_DIR && is_wallpaper_name(entry->d_name)) names.emplace_back(entry->d_name);
    }
    closedir(dir);
    std::sort(names.begin(), names.end(), [](const std::string &a, const std::string &b) {
        const std::string la = lower(a);
        const std::string lb = lower(b);
        return la != lb ? la < lb : a < b;
    });
    return names;
}

std::string pick_file(const std::vector<std::string> &names, const std::string &current, int step)
{
    if (names.empty()) return {};
    const auto found = std::find(names.begin(), names.end(), current);
    const long count = static_cast<long>(names.size());
    if (found == names.end()) {
        if (step > 0) return names.front();
        if (step < 0) return names.back();
        for (const std::string &name : names) {
            if (lower(name) == "clock.jpg") return name;
        }
        return names.front();
    }
    const long index = ((found - names.begin() + step) % count + count) % count;
    return names[static_cast<size_t>(index)];
}

std::string read_selection(const char *directory)
{
    const std::string path = std::string(directory ? directory : "") + "/" + kSelectionFile;
    File file(path.c_str());
    char text[256] = {};
    if (!file.f || !fgets(text, sizeof(text), file.f)) return {};
    std::string name(text);
    while (!name.empty() && (name.back() == '\n' || name.back() == '\r')) name.pop_back();
    return is_wallpaper_name(name) && name.find('/') == std::string::npos ? name : std::string();
}

void write_selection(const char *directory, const std::string &name)
{
    const std::string path = std::string(directory ? directory : "") + "/" + kSelectionFile;
    File file(path.c_str(), "wb");
    if (file.f) fputs(name.c_str(), file.f);
}

LoadResult load_static(const char *path, Pixels &pixels)
{
    pixels.reset();
    FileStamp stamp;
    if (!stat_file(path, stamp)) return LoadResult::Missing;
    if (stamp.size > static_cast<long long>(kMaxEncoded)) return LoadResult::TooLarge;
    if (stamp.size < 4) return LoadResult::Unsupported;
    const size_t size = static_cast<size_t>(stamp.size);

    image::Buffer encoded = image::allocate(size);
    if (!encoded) return LoadResult::NoMemory;
    {
        File file(path);
        if (!file.f) return LoadResult::Missing;
        for (size_t pos = 0; pos < size;) {
            const size_t count = fread(encoded.get() + pos, 1, std::min<size_t>(4096, size - pos), file.f);
            if (count == 0) return LoadResult::Unsupported;
            pos += count;
        }
    }
    if (encoded.get()[0] != 0xFF || encoded.get()[1] != 0xD8) return LoadResult::Unsupported;

    unsigned width = 0;
    unsigned height = 0;
    const image::Buffer decoded = image::decode_jpeg_rgb565(encoded, size, kMaxDimension, width, height);
    if (!decoded || width == 0 || height == 0) return LoadResult::Unsupported;
    if (width == kSize && height == kSize) {
        pixels = decoded;
        return LoadResult::Ok;
    }
    encoded.reset();

    Pixels scaled = image::allocate(size_t(kSize) * kSize * 2);
    if (!scaled) return LoadResult::NoMemory;
    const unsigned side = std::min(width, height);
    const unsigned left = (width - side) / 2;
    const unsigned top = (height - side) / 2;
    for (unsigned y = 0; y < kSize; ++y) {
        const uint8_t *row = decoded.get() + size_t(top + y * side / kSize) * width * 2;
        uint8_t *out = scaled.get() + size_t(y) * kSize * 2;
        for (unsigned x = 0; x < kSize; ++x) {
            memcpy(out + x * 2, row + size_t(left + x * side / kSize) * 2, 2);
        }
    }
    pixels = std::move(scaled);
    return LoadResult::Ok;
}

} // namespace clock_wallpaper
