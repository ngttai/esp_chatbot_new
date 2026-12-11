#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace radio {

struct Station {
    std::string name;
    // Name limited to the ASCII range of the UI font.
    std::string display_name;
    std::string url;
};

enum class LoadResult { Ok, NoFile, TooLarge, Invalid };

constexpr size_t kMaxStations = 100;
constexpr size_t kMaxFileBytes = 64 * 1024;

// Reads a station list file. `out` is cleared first.
LoadResult load_stations(const char *path, std::vector<Station> &out);

// Accepts {"stations": [...]} or a bare array of {"name", "url"} objects.
// Entries without a name or an http(s) URL are skipped.
LoadResult parse_stations(const char *json, size_t len, std::vector<Station> &out);

// Replaces accented Latin letters by their base letter and drops other
// non-ASCII characters. Returns "Station N" (1-based) when nothing is left.
std::string to_display_name(const std::string &utf8, size_t index);

} // namespace radio
