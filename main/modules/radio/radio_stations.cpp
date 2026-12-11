#include "radio_stations.hpp"

#include <cstdint>
#include <cstdio>

#include "boost/json.hpp"

namespace {

// Base letters for U+00C0..U+00FF; a space marks a character with no base letter.
constexpr char kLatin1[] = "AAAAAA CEEEEIIIIDNOOOOO OUUUUY  aaaaaa ceeeeiiiidnooooo ouuuuy y";

char fold(uint32_t cp)
{
    if (cp < 0x80) return cp >= 0x20 && cp < 0x7F ? char(cp) : ' ';
    if (cp >= 0xC0 && cp <= 0xFF) return kLatin1[cp - 0xC0] == ' ' ? 0 : kLatin1[cp - 0xC0];
    const bool upper = (cp & 1) == 0;
    if (cp == 0x102 || cp == 0x103) return upper ? 'A' : 'a';
    if (cp == 0x110 || cp == 0x111) return upper ? 'D' : 'd';
    if (cp == 0x128 || cp == 0x129) return upper ? 'I' : 'i';
    if (cp == 0x168 || cp == 0x169) return upper ? 'U' : 'u';
    if (cp == 0x1A0 || cp == 0x1A1) return upper ? 'O' : 'o';
    if (cp == 0x1AF) return 'U';
    if (cp == 0x1B0) return 'u';
    if (cp >= 0x1EA0 && cp <= 0x1EB7) return upper ? 'A' : 'a';
    if (cp >= 0x1EB8 && cp <= 0x1EC7) return upper ? 'E' : 'e';
    if (cp >= 0x1EC8 && cp <= 0x1ECB) return upper ? 'I' : 'i';
    if (cp >= 0x1ECC && cp <= 0x1EE3) return upper ? 'O' : 'o';
    if (cp >= 0x1EE4 && cp <= 0x1EF1) return upper ? 'U' : 'u';
    if (cp >= 0x1EF2 && cp <= 0x1EF9) return upper ? 'Y' : 'y';
    return 0;
}

// Decodes one UTF-8 sequence at `at`; malformed bytes are consumed one at a time.
uint32_t next_code_point(const std::string &text, size_t &at)
{
    const auto byte = [&](size_t i) { return uint8_t(text[i]); };
    const uint8_t lead = byte(at);
    size_t extra = lead < 0x80 ? 0 : (lead >> 5) == 0x6 ? 1 : (lead >> 4) == 0xE ? 2 : (lead >> 3) == 0x1E ? 3 : size_t(-1);
    if (extra == size_t(-1) || at + extra >= text.size() + (extra == 0 ? 1 : 0)) {
        at++;
        return 0xFFFD;
    }
    uint32_t cp = extra == 0 ? lead : lead & (0x3F >> extra);
    for (size_t i = 1; i <= extra; ++i) {
        if ((byte(at + i) & 0xC0) != 0x80) {
            at++;
            return 0xFFFD;
        }
        cp = (cp << 6) | (byte(at + i) & 0x3F);
    }
    at += extra + 1;
    return cp;
}

bool is_http_url(const std::string &url)
{
    return url.rfind("http://", 0) == 0 || url.rfind("https://", 0) == 0;
}

const boost::json::string *string_member(const boost::json::object &object, const char *key)
{
    const auto it = object.find(key);
    return it != object.end() && it->value().is_string() ? &it->value().as_string() : nullptr;
}

} // namespace

namespace radio {

std::string to_display_name(const std::string &utf8, size_t index)
{
    std::string out;
    for (size_t at = 0; at < utf8.size();) {
        const char c = fold(next_code_point(utf8, at));
        if (c == 0) continue;
        if (c == ' ' && (out.empty() || out.back() == ' ')) continue;
        out.push_back(c);
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    if (out.empty()) out = "Station " + std::to_string(index + 1);
    return out;
}

LoadResult parse_stations(const char *json, size_t len, std::vector<Station> &out)
{
    out.clear();
    if (len > kMaxFileBytes) return LoadResult::TooLarge;
    if (len >= 3 && uint8_t(json[0]) == 0xEF && uint8_t(json[1]) == 0xBB && uint8_t(json[2]) == 0xBF) {
        json += 3;
        len -= 3;
    }
    boost::system::error_code error;
    const boost::json::value root = boost::json::parse(boost::json::string_view(json, len), error);
    if (error) return LoadResult::Invalid;
    const boost::json::array *list = nullptr;
    if (root.is_array()) {
        list = &root.as_array();
    } else if (root.is_object()) {
        const auto it = root.as_object().find("stations");
        if (it != root.as_object().end() && it->value().is_array()) list = &it->value().as_array();
    }
    if (!list) return LoadResult::Invalid;
    for (const auto &item : *list) {
        if (out.size() >= kMaxStations) break;
        if (!item.is_object()) continue;
        const auto *name = string_member(item.as_object(), "name");
        const auto *url = string_member(item.as_object(), "url");
        if (!name || !url || name->empty()) continue;
        Station station;
        station.name.assign(name->data(), name->size());
        station.url.assign(url->data(), url->size());
        if (!is_http_url(station.url)) continue;
        station.display_name = to_display_name(station.name, out.size());
        out.push_back(std::move(station));
    }
    return LoadResult::Ok;
}

LoadResult load_stations(const char *path, std::vector<Station> &out)
{
    out.clear();
    FILE *file = std::fopen(path, "rb");
    if (!file) return LoadResult::NoFile;
    std::string text;
    char buffer[512];
    size_t got;
    while ((got = std::fread(buffer, 1, sizeof(buffer), file)) > 0) {
        text.append(buffer, got);
        if (text.size() > kMaxFileBytes) break;
    }
    std::fclose(file);
    return parse_stations(text.data(), text.size(), out);
}

} // namespace radio
