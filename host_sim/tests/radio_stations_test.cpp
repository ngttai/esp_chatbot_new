#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <boost/json/src.hpp>

#include "modules/radio/radio_stations.hpp"

#define CHECK(condition) do { if (!(condition)) { \
    std::fprintf(stderr, "check failed at line %d: %s\n", __LINE__, #condition); \
    return 1; } } while (false)

namespace {

using radio::LoadResult;
using radio::Station;

LoadResult parse(const std::string &json, std::vector<Station> &out)
{
    return radio::parse_stations(json.data(), json.size(), out);
}

int object_form_loads()
{
    std::vector<Station> out;
    CHECK(parse(R"({"stations":[{"name":"VOV1","url":"https://a/b.m3u8"},{"name":"NPR","url":"http://c/live.mp3"}]})", out) == LoadResult::Ok);
    CHECK(out.size() == 2);
    CHECK(out[0].name == "VOV1" && out[0].url == "https://a/b.m3u8" && out[0].display_name == "VOV1");
    CHECK(out[1].url == "http://c/live.mp3");
    return 0;
}

int bare_array_loads()
{
    std::vector<Station> out;
    CHECK(parse(R"([{"name":"A","url":"http://a"}])", out) == LoadResult::Ok);
    CHECK(out.size() == 1);
    return 0;
}

int skips_bad_entries()
{
    std::vector<Station> out;
    CHECK(parse(R"([{"url":"http://a"},{"name":"B"},{"name":"","url":"http://a"},{"name":"C","url":"ftp://c"},
                    {"name":"D","url":"rtsp://d"},{"name":5,"url":"http://e"},7,{"name":"OK","url":"http://ok"}])", out) == LoadResult::Ok);
    CHECK(out.size() == 1 && out[0].name == "OK");
    return 0;
}

int caps_at_100()
{
    std::string json = "[";
    for (int i = 0; i < 130; ++i) json += std::string(i ? "," : "") + R"({"name":"S","url":"http://s"})";
    json += "]";
    std::vector<Station> out;
    CHECK(parse(json, out) == LoadResult::Ok);
    CHECK(out.size() == 100);
    return 0;
}

int too_large_and_invalid()
{
    std::vector<Station> out{{"x", "x", "x"}};
    CHECK(parse(std::string(radio::kMaxFileBytes + 1, ' '), out) == LoadResult::TooLarge);
    CHECK(out.empty());
    CHECK(parse(R"([{"name":"A","url":"http://a"},])", out) == LoadResult::Invalid);
    CHECK(out.empty());
    CHECK(parse("", out) == LoadResult::Invalid);
    CHECK(parse(R"({"other":[]})", out) == LoadResult::Invalid);
    CHECK(parse("\"text\"", out) == LoadResult::Invalid);
    return 0;
}

int bom_and_crlf_load()
{
    std::vector<Station> out;
    CHECK(parse("\xEF\xBB\xBF{\r\n\"stations\": [\r\n{ \"name\": \"A\", \"url\": \"http://a\" }\r\n]\r\n}\r\n", out) == LoadResult::Ok);
    CHECK(out.size() == 1);
    return 0;
}

int names_fold()
{
    CHECK(radio::to_display_name("Vĩnh Long FM90.2", 0) == "Vinh Long FM90.2");
    CHECK(radio::to_display_name("Đồng Tháp FM98.4", 0) == "Dong Thap FM98.4");
    CHECK(radio::to_display_name("NPR (tin tức, tiếng Anh)", 0) == "NPR (tin tuc, tieng Anh)");
    CHECK(radio::to_display_name("VOV Giao thông Hà Nội", 0) == "VOV Giao thong Ha Noi");
    CHECK(radio::to_display_name("KEXP 90.3 Seattle (nhạc)", 0) == "KEXP 90.3 Seattle (nhac)");
    CHECK(radio::to_display_name("ƯỚC Ự ỹ Ỹ", 0) == "UOC U y Y");
    CHECK(radio::to_display_name("Café  Zürich\t1", 0) == "Cafe Zurich 1");
    return 0;
}

int display_name_fallback()
{
    CHECK(radio::to_display_name("日本語", 4) == "Station 5");
    CHECK(radio::to_display_name("", 0) == "Station 1");
    CHECK(radio::to_display_name("\xC3", 1) == "Station 2");
    CHECK(radio::to_display_name("A\xE1\xBB", 0) == "A");
    std::vector<Station> out;
    CHECK(parse(R"([{"name":"A","url":"http://a"},{"name":"電台","url":"http://b"}])", out) == LoadResult::Ok);
    CHECK(out.size() == 2 && out[1].display_name == "Station 2" && out[1].name == "電台");
    return 0;
}

int file_loading()
{
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "radio_stations_test";
    fs::create_directories(dir);
    std::vector<Station> out{{"x", "x", "x"}};
    CHECK(radio::load_stations((dir / "missing.json").string().c_str(), out) == LoadResult::NoFile);
    CHECK(out.empty());
    const fs::path file = dir / "stations.json";
    std::ofstream(file) << R"({"stations":[{"name":"A","url":"http://a"}]})";
    CHECK(radio::load_stations(file.string().c_str(), out) == LoadResult::Ok && out.size() == 1);
    std::ofstream(file) << std::string(radio::kMaxFileBytes + 10, ' ');
    CHECK(radio::load_stations(file.string().c_str(), out) == LoadResult::TooLarge && out.empty());
    fs::remove_all(dir);
    return 0;
}

} // namespace

int main()
{
    int (*tests[])() = {object_form_loads, bare_array_loads, skips_bad_entries, caps_at_100, too_large_and_invalid,
                        bom_and_crlf_load, names_fold, display_name_fallback, file_loading};
    for (auto *test : tests) {
        if (test() != 0) return 1;
    }
    std::puts("radio_stations: PASS");
    return 0;
}
