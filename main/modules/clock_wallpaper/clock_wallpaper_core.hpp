#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace clock_wallpaper {

inline constexpr unsigned kSize = 360;
inline constexpr size_t kMaxEncoded = 512 * 1024;
inline constexpr unsigned kMaxDimension = 1024;
inline constexpr size_t kMaxFiles = 64;
inline constexpr size_t kMaxFrame = 64 * 1024;

// kSize x kSize RGB565 in native little-endian order.
using Pixels = std::shared_ptr<uint8_t>;

enum class LoadResult : uint8_t {
    Ok,
    Missing,
    TooLarge,
    Unsupported,
    NoMemory,
};

const char *to_string(LoadResult result);

// Identifies one version of a file.
struct FileStamp {
    long long size = -1;
    long long modified = 0;
    bool operator==(const FileStamp &other) const { return size == other.size && modified == other.modified; }
};

// Returns false when the file cannot be inspected.
bool stat_file(const char *path, FileStamp &stamp);

// Reads a baseline JPEG and scales its centred square to kSize x kSize.
LoadResult load_static(const char *path, Pixels &pixels);

// True for a file of JPEG frames one after another, by its name.
bool is_animation(const std::string &name);

// Cuts a stream of JPEG frames into single frames.
class FrameReader {
public:
    enum class Result : uint8_t {
        Frame,     // one frame is ready
        End,       // the stream ended
        TooLarge,  // a frame does not fit in the buffer
    };

    // Fills up to `size` bytes and returns how many it got; 0 at the end.
    using Source = size_t (*)(void *context, uint8_t *data, size_t size);

    FrameReader(uint8_t *buffer, size_t capacity): data_(buffer), capacity_(capacity) {}

    // Forgets buffered bytes, for a source that starts again.
    void reset() { fill_ = 0; frame_ = 0; scan_ = 0; }

    // On Frame, `frame` points at `size` bytes that stay valid until the next call.
    Result next(Source source, void *context, const uint8_t *&frame, size_t &size);

private:
    enum class Parse : uint8_t { Complete, NeedMore, Skip };
    Parse parse(size_t &length, size_t &skip);

    uint8_t *data_;
    size_t capacity_;
    size_t fill_ = 0;
    size_t frame_ = 0;  // bytes of the frame handed out last
    size_t scan_ = 0;   // where the search for the end resumes
};

// Lists the picture and animation file names in a directory, sorted, at most kMaxFiles.
std::vector<std::string> list_files(const char *directory);

// Picks the name `step` places after `current`, wrapping around. With no step it
// keeps `current` when listed, else prefers clock.jpg, else the first name.
std::string pick_file(const std::vector<std::string> &names, const std::string &current, int step);

// Reads and stores the name of the chosen file in the directory.
std::string read_selection(const char *directory);
void write_selection(const char *directory, const std::string &name);

// What the worker does after looking at the file.
enum class Action : uint8_t {
    Keep,   // nothing changed
    Load,   // decode the file
    Clear,  // drop the current wallpaper
};

// Tracks which file version was handled last so a file is decoded once.
class FileTracker {
public:
    // `storage_ok` is false while the card does not answer; the wallpaper then stays.
    Action update(bool storage_ok, bool exists, const FileStamp &stamp)
    {
        if (!storage_ok) return Action::Keep;
        if (!exists) {
            const bool had_file = known_;
            known_ = false;
            return had_file ? Action::Clear : Action::Keep;
        }
        if (known_ && stamp == stamp_) return Action::Keep;
        known_ = true;
        stamp_ = stamp;
        return Action::Load;
    }

    // Makes the next existing file count as new.
    void forget() { stamp_ = FileStamp{}; }

private:
    bool known_ = false;
    FileStamp stamp_;
};

} // namespace clock_wallpaper
