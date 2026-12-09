#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace sd_log {

struct FileId {
    uint32_t boot = 0;
    uint32_t part = 0;
};

struct Limits {
    uint32_t file_bytes = 2 * 1024 * 1024;
    uint32_t total_bytes = 32 * 1024 * 1024;
    uint32_t max_files = 200;
};

constexpr size_t NAME_SIZE = 32;

inline bool older(FileId a, FileId b)
{
    return a.boot != b.boot ? a.boot < b.boot : a.part < b.part;
}

// Writes "boot-NNNN.log" or "boot-NNNN-P.log"; returns false when it does not fit.
inline bool format_name(char *out, size_t size, FileId id)
{
    const int length = id.part == 0
                       ? std::snprintf(out, size, "boot-%04u.log", static_cast<unsigned>(id.boot))
                       : std::snprintf(out, size, "boot-%04u-%u.log", static_cast<unsigned>(id.boot),
                                       static_cast<unsigned>(id.part));
    return length > 0 && static_cast<size_t>(length) < size;
}

inline bool parse_number(const char *&cursor, uint32_t &value)
{
    if (*cursor < '0' || *cursor > '9') return false;
    char *end = nullptr;
    const unsigned long parsed = std::strtoul(cursor, &end, 10);
    if (parsed > UINT32_MAX) return false;
    value = static_cast<uint32_t>(parsed);
    cursor = end;
    return true;
}

// Accepts only names produced by format_name, in either letter case.
inline bool parse_name(const char *name, FileId &id)
{
    static constexpr char PREFIX[] = "boot-";
    for (size_t i = 0; i < sizeof(PREFIX) - 1; ++i) {
        if ((name[i] | 0x20) != PREFIX[i] && name[i] != PREFIX[i]) return false;
    }
    const char *cursor = name + sizeof(PREFIX) - 1;
    FileId parsed;
    if (!parse_number(cursor, parsed.boot) || parsed.boot == 0) return false;
    if (*cursor == '-') {
        ++cursor;
        if (!parse_number(cursor, parsed.part) || parsed.part == 0) return false;
    }
    static constexpr char SUFFIX[] = ".log";
    for (size_t i = 0; i < sizeof(SUFFIX); ++i) {
        const char expected = SUFFIX[i];
        const char actual = cursor[i];
        if (expected == '\0' ? actual != '\0' : (actual | 0x20) != expected) return false;
    }
    id = parsed;
    return true;
}

inline bool needs_new_part(uint32_t file_size, uint32_t incoming, const Limits &limits)
{
    return file_size != 0 && incoming > limits.file_bytes - (file_size < limits.file_bytes ? file_size : limits.file_bytes);
}

// Totals of one directory scan and the oldest file that may be removed.
class DirectoryUsage {
public:
    explicit DirectoryUsage(uint32_t protected_boot = 0) : protected_boot_(protected_boot) {}

    void add(FileId id, uint32_t size)
    {
        total_ += size;
        ++count_;
        if (id.boot > newest_boot_) newest_boot_ = id.boot;
        if (id.boot == protected_boot_) return;
        if (!has_oldest_ || older(id, oldest_)) {
            oldest_ = id;
            has_oldest_ = true;
        }
    }

    // True when a file must go so that `reserve` more bytes and one more file still fit.
    bool over(const Limits &limits, uint32_t reserve) const
    {
        return has_oldest_ && (total_ + reserve > limits.total_bytes || count_ >= limits.max_files);
    }

    FileId oldest() const { return oldest_; }
    uint32_t newest_boot() const { return newest_boot_; }
    uint64_t total() const { return total_; }
    uint32_t count() const { return count_; }

private:
    uint32_t protected_boot_;
    uint64_t total_ = 0;
    uint32_t count_ = 0;
    uint32_t newest_boot_ = 0;
    FileId oldest_;
    bool has_oldest_ = false;
};

} // namespace sd_log
