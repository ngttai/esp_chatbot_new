#include <cstdio>
#include <string>
#include <vector>

#include "modules/radio/radio_controller.hpp"

#define CHECK(condition) do { if (!(condition)) { \
    std::fprintf(stderr, "check failed at line %d: %s\n", __LINE__, #condition); \
    return 1; } } while (false)

namespace {

using radio::BackendEvent;
using radio::Status;

struct FakeBackend : radio::Backend {
    std::vector<std::string> log;
    uint64_t last_play_seq = 0;
    bool accept_play = true;
    bool accept_stop = true;

    bool play(const std::string &url, uint64_t seq) override
    {
        if (!accept_play) return false;
        log.push_back("play " + url);
        last_play_seq = seq;
        return true;
    }
    bool stop(uint64_t) override
    {
        if (!accept_stop) return false;
        log.push_back("stop");
        return true;
    }
    int count(const std::string &entry) const
    {
        int n = 0;
        for (const auto &item : log) n += item == entry;
        return n;
    }
};

struct Rig {
    FakeBackend backend;
    bool network = true;
    radio::Controller controller{backend, radio::Timing{}, [this] { return network; }};
};

int play_goes_connecting_then_playing()
{
    Rig rig;
    CHECK(rig.controller.status() == Status::Stopped);
    rig.controller.play("http://a", 0);
    CHECK(rig.controller.status() == Status::Connecting);
    CHECK(rig.backend.log == std::vector<std::string>{"play http://a"});
    rig.controller.tick(14999);
    CHECK(rig.controller.status() == Status::Connecting);
    rig.controller.on_backend_event(BackendEvent::Playing, 0, 3500);
    CHECK(rig.controller.status() == Status::Playing);
    rig.controller.tick(60000);
    CHECK(rig.controller.status() == Status::Playing);
    return 0;
}

int three_silent_attempts_fail()
{
    Rig rig;
    rig.controller.play("http://a", 0);
    rig.controller.tick(15000);
    CHECK(rig.controller.status() == Status::Retrying);
    rig.controller.tick(16199);
    CHECK(rig.controller.status() == Status::Retrying);
    rig.controller.tick(16200);
    CHECK(rig.controller.status() == Status::Connecting);
    rig.controller.tick(31200);
    CHECK(rig.controller.status() == Status::Retrying);
    rig.controller.tick(32400);
    CHECK(rig.controller.status() == Status::Connecting);
    rig.controller.tick(47400);
    CHECK(rig.controller.status() == Status::Failed);
    CHECK(rig.backend.count("play http://a") == 3);
    CHECK(rig.backend.log.back() == "stop");
    rig.controller.tick(200000);
    CHECK(rig.controller.status() == Status::Failed);
    CHECK(rig.backend.count("play http://a") == 3);
    return 0;
}

int drop_while_playing_retries_after_1200ms()
{
    Rig rig;
    rig.controller.play("http://a", 0);
    rig.controller.on_backend_event(BackendEvent::Playing, 0, 2000);
    rig.controller.on_backend_event(BackendEvent::Idle, 0, 50000);
    CHECK(rig.controller.status() == Status::Retrying);
    rig.controller.tick(51199);
    CHECK(rig.controller.status() == Status::Retrying);
    rig.controller.tick(51200);
    CHECK(rig.controller.status() == Status::Connecting);
    CHECK(rig.backend.count("play http://a") == 2);
    rig.controller.on_backend_event(BackendEvent::Playing, 0, 53000);
    CHECK(rig.controller.status() == Status::Playing);
    // Sound resets the attempt count: three more silent attempts are allowed.
    rig.controller.on_backend_event(BackendEvent::Idle, 0, 60000);
    rig.controller.tick(61200);
    rig.controller.tick(76200);
    CHECK(rig.controller.status() == Status::Retrying);
    return 0;
}

int switch_station_while_connecting_newest_wins()
{
    Rig rig;
    rig.controller.play("http://a", 0);
    rig.controller.play("http://b", 500);
    CHECK(rig.controller.status() == Status::Connecting);
    CHECK((rig.backend.log == std::vector<std::string>{"play http://a", "stop", "play http://b"}));
    // Idle answering the stop of the first station is not a failure.
    rig.controller.on_backend_event(BackendEvent::Idle, 0, 900);
    CHECK(rig.controller.status() == Status::Connecting);
    // The timeout runs from the second command.
    rig.controller.tick(15400);
    CHECK(rig.controller.status() == Status::Connecting);
    rig.controller.on_backend_event(BackendEvent::Playing, 0, 15450);
    CHECK(rig.controller.status() == Status::Playing);
    return 0;
}

int stop_while_retrying_stays_stopped()
{
    Rig rig;
    rig.controller.play("http://a", 0);
    rig.controller.tick(15000);
    CHECK(rig.controller.status() == Status::Retrying);
    rig.controller.stop(15100);
    CHECK(rig.controller.status() == Status::Stopped);
    rig.controller.tick(100000);
    CHECK(rig.controller.status() == Status::Stopped);
    CHECK(rig.backend.count("play http://a") == 1);
    return 0;
}

int stop_during_connect_ignores_late_playing()
{
    Rig rig;
    rig.controller.play("http://a", 0);
    rig.controller.stop(1000);
    CHECK(rig.backend.log.back() == "stop");
    rig.controller.on_backend_event(BackendEvent::Playing, 0, 1100);
    CHECK(rig.controller.status() == Status::Stopped);
    rig.controller.on_backend_event(BackendEvent::Idle, 0, 1200);
    rig.controller.tick(90000);
    CHECK(rig.controller.status() == Status::Stopped);
    return 0;
}

int no_network_reports_without_backend_call()
{
    Rig rig;
    rig.network = false;
    rig.controller.play("http://a", 0);
    CHECK(rig.controller.status() == Status::NoNetwork);
    CHECK(rig.backend.log.empty());
    rig.controller.tick(60000);
    CHECK(rig.controller.status() == Status::NoNetwork);
    rig.network = true;
    rig.controller.play("http://a", 61000);
    CHECK(rig.controller.status() == Status::Connecting);
    // Network lost before a retry: playback is stopped and reported.
    rig.controller.on_backend_event(BackendEvent::Playing, 0, 62000);
    rig.network = false;
    rig.controller.on_backend_event(BackendEvent::Idle, 0, 70000);
    rig.controller.tick(71200);
    CHECK(rig.controller.status() == Status::NoNetwork);
    return 0;
}

int command_refused_counts_as_attempt()
{
    Rig rig;
    rig.backend.accept_play = false;
    rig.controller.play("http://a", 0);
    CHECK(rig.controller.status() == Status::Retrying);
    rig.backend.accept_play = true;
    rig.controller.tick(1200);
    CHECK(rig.controller.status() == Status::Connecting);
    // A stale failure report is ignored; the current one fails the attempt.
    rig.controller.on_backend_event(BackendEvent::CommandFailed, rig.backend.last_play_seq - 1, 1300);
    CHECK(rig.controller.status() == Status::Connecting);
    rig.controller.on_backend_event(BackendEvent::CommandFailed, rig.backend.last_play_seq, 1400);
    CHECK(rig.controller.status() == Status::Retrying);
    rig.controller.tick(2600);
    rig.controller.on_backend_event(BackendEvent::CommandFailed, rig.backend.last_play_seq, 2700);
    CHECK(rig.controller.status() == Status::Failed);
    return 0;
}

int refused_stop_is_retried()
{
    Rig rig;
    rig.controller.play("http://a", 0);
    rig.controller.on_backend_event(BackendEvent::Playing, 0, 1000);
    rig.backend.accept_stop = false;
    rig.controller.stop(2000);
    CHECK(rig.controller.status() == Status::Stopped);
    CHECK(rig.controller.stop_pending());
    CHECK(rig.backend.count("stop") == 0);
    rig.controller.tick(2100);
    CHECK(rig.controller.stop_pending());
    rig.backend.accept_stop = true;
    rig.controller.tick(2200);
    CHECK(!rig.controller.stop_pending());
    CHECK(rig.backend.count("stop") == 1);
    rig.controller.tick(2300);
    CHECK(rig.backend.count("stop") == 1);
    return 0;
}

int stop_when_idle_sends_nothing()
{
    Rig rig;
    rig.controller.stop(0);
    CHECK(rig.backend.log.empty());
    return 0;
}

int timer_wraparound()
{
    Rig rig;
    rig.controller.play("http://a", 0xFFFFF000u);
    rig.controller.tick(0xFFFFFFF0u);
    CHECK(rig.controller.status() == Status::Connecting);
    rig.controller.tick(0x00002A98u);
    CHECK(rig.controller.status() == Status::Retrying);
    return 0;
}

} // namespace

int main()
{
    int (*tests[])() = {play_goes_connecting_then_playing, three_silent_attempts_fail,
                        drop_while_playing_retries_after_1200ms, switch_station_while_connecting_newest_wins,
                        stop_while_retrying_stays_stopped, stop_during_connect_ignores_late_playing,
                        no_network_reports_without_backend_call, command_refused_counts_as_attempt,
                        refused_stop_is_retried, stop_when_idle_sends_nothing, timer_wraparound};
    for (auto *test : tests) {
        if (test() != 0) return 1;
    }
    std::puts("radio_controller: PASS");
    return 0;
}
