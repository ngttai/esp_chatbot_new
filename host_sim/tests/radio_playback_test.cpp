#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <boost/json/src.hpp>

#include "modules/radio/radio_playback.h"

#define CHECK(condition) do { if (!(condition)) { \
    std::fprintf(stderr, "check failed at line %d: %s\n", __LINE__, #condition); \
    return 1; } } while (false)

namespace {

namespace fs = std::filesystem;

fs::path station_file;
std::vector<bool> activity;

void on_activity(bool active) { activity.push_back(active); }

void write_stations(int count)
{
    std::ofstream file(station_file);
    file << "{\"stations\":[";
    for (int i = 0; i < count; ++i) {
        file << (i ? "," : "") << "{\"name\":\"S" << i << "\",\"url\":\"http://s" << i << "\"}";
    }
    file << "]}";
}

void restart()
{
    radio_playback_test_reset();
    activity.clear();
    radio_playback_set_activity_cb(on_activity);
    radio_playback_start();
    radio_playback_pump();
}

int list_loads_and_selects()
{
    write_stations(3);
    restart();
    CHECK(radio_playback_list_state() == RADIO_LIST_READY);
    CHECK(radio_playback_count() == 3);
    CHECK(std::string(radio_playback_name(1)) == "S1");
    CHECK(std::string(radio_playback_name(9)).empty());
    CHECK(radio_playback_status() == RADIO_STOPPED);
    const uint32_t version = radio_playback_version();
    radio_playback_select(2, false);
    CHECK(radio_playback_selected() == 2);
    CHECK(radio_playback_version() != version);
    CHECK(radio_playback_status() == RADIO_STOPPED);
    radio_playback_select(7, true);
    CHECK(radio_playback_selected() == 2);
    return 0;
}

int play_stop_and_activity()
{
    write_stations(3);
    restart();
    radio_playback_toggle();
    CHECK(radio_playback_status() == RADIO_CONNECTING);
    CHECK(activity == std::vector<bool>{true});
    radio_playback_pump();
    CHECK(radio_playback_status() == RADIO_PLAYING);
    radio_playback_toggle();
    CHECK(radio_playback_status() == RADIO_STOPPED);
    CHECK((activity == std::vector<bool>{true, false}));
    radio_playback_pump();
    CHECK(radio_playback_status() == RADIO_STOPPED);
    return 0;
}

int step_wraps_and_keeps_playing()
{
    write_stations(3);
    restart();
    radio_playback_select(0, false);
    radio_playback_step(-1);
    CHECK(radio_playback_selected() == 2);
    CHECK(radio_playback_status() == RADIO_STOPPED);
    radio_playback_toggle();
    radio_playback_pump();
    radio_playback_step(1);
    CHECK(radio_playback_selected() == 0);
    CHECK(radio_playback_status() == RADIO_CONNECTING);
    radio_playback_pump();
    CHECK(radio_playback_status() == RADIO_PLAYING);
    return 0;
}

int last_station_restored()
{
    write_stations(4);
    restart();
    radio_playback_select(3, false);
    restart();
    CHECK(radio_playback_selected() == 3);
    CHECK(radio_playback_status() == RADIO_STOPPED);
    // A stored index past the end of a shorter list selects the first station.
    write_stations(2);
    restart();
    CHECK(radio_playback_selected() == 0);
    return 0;
}

int silent_station_fails_after_three_attempts()
{
    write_stations(1);
    restart();
    radio_playback_test_set_sound(false);
    radio_playback_toggle();
    for (int i = 0; i < 3; ++i) {
        CHECK(radio_playback_status() == RADIO_CONNECTING);
        radio_playback_test_advance_ms(15000);
        radio_playback_pump();
        if (i < 2) {
            CHECK(radio_playback_status() == RADIO_RETRYING);
            radio_playback_test_advance_ms(1200);
            radio_playback_pump();
        }
    }
    CHECK(radio_playback_status() == RADIO_FAILED);
    CHECK(!activity.empty() && activity.back() == false);
    return 0;
}

int leave_stops_and_retries_refused_stop()
{
    write_stations(1);
    restart();
    radio_playback_toggle();
    radio_playback_pump();
    radio_playback_test_refuse_stop(true);
    radio_playback_stop();
    CHECK(radio_playback_status() == RADIO_STOPPED);
    CHECK(radio_playback_test_stop_count() == 0);
    // Audio events stay with the radio until its stop went through.
    CHECK(activity.back() == true);
    radio_playback_pump();
    CHECK(radio_playback_test_stop_count() == 0);
    radio_playback_test_refuse_stop(false);
    radio_playback_pump();
    CHECK(radio_playback_test_stop_count() == 1);
    CHECK(activity.back() == false);
    return 0;
}

int no_network_and_missing_file()
{
    write_stations(2);
    restart();
    radio_playback_set_network(false);
    radio_playback_toggle();
    CHECK(radio_playback_status() == RADIO_NO_NETWORK);
    CHECK(activity.empty());
    radio_playback_set_network(true);
    radio_playback_toggle();
    radio_playback_pump();
    CHECK(radio_playback_status() == RADIO_PLAYING);
    // The card disappears: the list empties, the station keeps playing.
    fs::remove(station_file);
    radio_playback_reload();
    radio_playback_pump();
    CHECK(radio_playback_list_state() == RADIO_LIST_EMPTY);
    CHECK(radio_playback_count() == 0);
    CHECK(radio_playback_status() == RADIO_PLAYING);
    radio_playback_toggle();
    CHECK(radio_playback_status() == RADIO_STOPPED);
    radio_playback_toggle();
    radio_playback_step(1);
    CHECK(radio_playback_status() == RADIO_STOPPED);
    // The file comes back.
    write_stations(2);
    radio_playback_reload();
    radio_playback_pump();
    CHECK(radio_playback_list_state() == RADIO_LIST_READY);
    return 0;
}

int reload_keeps_playing_station_selected()
{
    write_stations(3);
    restart();
    radio_playback_select(1, true);
    radio_playback_pump();
    std::ofstream(station_file) << R"([{"name":"New","url":"http://new"},{"name":"A","url":"http://s0"},{"name":"B","url":"http://s1"}])";
    radio_playback_reload();
    radio_playback_pump();
    CHECK(radio_playback_selected() == 2);
    CHECK(std::string(radio_playback_name(2)) == "B");
    CHECK(radio_playback_status() == RADIO_PLAYING);
    return 0;
}

} // namespace

int main()
{
    const fs::path dir = fs::temp_directory_path() / "radio_playback_test_dir";
    fs::create_directories(dir);
    station_file = dir / "stations.json";
    setenv("ESP_CHATBOT_RADIO_FILE", station_file.string().c_str(), 1);
    int (*tests[])() = {list_loads_and_selects, play_stop_and_activity, step_wraps_and_keeps_playing,
                        last_station_restored, silent_station_fails_after_three_attempts,
                        leave_stops_and_retries_refused_stop, no_network_and_missing_file,
                        reload_keeps_playing_station_selected};
    int failed = 0;
    for (auto *test : tests) failed |= test();
    radio_playback_test_reset();
    fs::remove_all(dir);
    if (failed) return 1;
    std::puts("radio_playback: PASS");
    return 0;
}
