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

bool is_jpeg_name(const std::string &name)
{
    if (name.empty() || name[0] == '.') return false;
    const std::string text = lower(name);
    const auto ends_with = [&text](const char *suffix) {
        const size_t length = strlen(suffix);
        return text.size() > length && text.compare(text.size() - length, length, suffix) == 0;
    };
    return ends_with(".jpg") || ends_with(".jpeg");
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

std::vector<std::string> list_files(const char *directory)
{
    std::vector<std::string> names;
    DIR *dir = directory ? opendir(directory) : nullptr;
    if (!dir) return names;
    while (names.size() < kMaxFiles) {
        const dirent *entry = readdir(dir);
        if (!entry) break;
        if (entry->d_type != DT_DIR && is_jpeg_name(entry->d_name)) names.emplace_back(entry->d_name);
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
    return is_jpeg_name(name) && name.find('/') == std::string::npos ? name : std::string();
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
