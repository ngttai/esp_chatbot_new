#include "radio_playback.h"

#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "radio_controller.hpp"
#include "modules/sd_card/sd_card.hpp"
#include "radio_stations.hpp"

#ifdef ESP_PLATFORM
#include "brookesia/service_helper/system/storage.hpp"
#include "modules/music/music_audio_backend.hpp"
#include "modules/music/music_pthread.hpp"
#endif

namespace {

constexpr size_t kMaxQueuedEvents = 32;

struct QueuedEvent {
    radio::BackendEvent event;
    uint64_t seq;
};

using EventSink = std::function<void(radio::BackendEvent, uint64_t)>;

#ifdef ESP_PLATFORM

const char *stations_path()
{
    return "/sdcard/radio/stations.json";
}

int load_last_index()
{
    auto result = esp_brookesia::service::helper::Storage::get_key_value<int>("radio", "last", 3000);
    return result ? result.value() : 0;
}

void save_last_index(int index)
{
    (void)esp_brookesia::service::helper::Storage::save_key_value("radio", "last", index, 3000);
}

// Sends station URLs through the shared Audio Playback backend.
// Opening or closing a network stream takes the service far longer than a local file.
constexpr uint32_t kServiceCallTimeoutMs = 6000;

class ServiceBackend final : public radio::Backend {
public:
    explicit ServiceBackend(EventSink sink)
        : backend_(music::make_audio_backend(
              [sink](music::BackendState state) {
                  if (state == music::BackendState::Playing) sink(radio::BackendEvent::Playing, 0);
                  else if (state == music::BackendState::Idle) sink(radio::BackendEvent::Idle, 0);
              },
              [sink](music::BackendCommand command, uint64_t seq) {
                  if (command == music::BackendCommand::Play) sink(radio::BackendEvent::CommandFailed, seq);
              },
              kServiceCallTimeoutMs))
    {
    }

    bool play(const std::string &url, uint64_t seq) override { return backend_->play(url, seq); }
    bool stop(uint64_t seq) override { return backend_->stop(seq); }

private:
    std::unique_ptr<music::PlayerBackend> backend_;
};

uint32_t now_ms()
{
    using namespace std::chrono;
    return uint32_t(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

#else

int host_last_index = 0;
bool host_sound = true;
bool host_refuse_stop = false;
int host_stop_count = 0;
uint32_t host_now_ms = 0;

const char *stations_path()
{
    const char *env = std::getenv("ESP_CHATBOT_RADIO_FILE");
    return env != nullptr && env[0] != '\0' ? env : "sdcard/radio/stations.json";
}

int load_last_index() { return host_last_index; }
void save_last_index(int index) { host_last_index = index; }
// Real time plus the offset added by the test hook.
uint32_t now_ms()
{
    using namespace std::chrono;
    return host_now_ms + uint32_t(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

// Silent stand-in: reports sound right after a play command.
class ServiceBackend final : public radio::Backend {
public:
    explicit ServiceBackend(EventSink sink) : sink_(std::move(sink)) {}

    bool play(const std::string &, uint64_t) override
    {
        if (host_sound) sink_(radio::BackendEvent::Playing, 0);
        return true;
    }
    bool stop(uint64_t) override
    {
        if (host_refuse_stop) return false;
        host_stop_count++;
        sink_(radio::BackendEvent::Idle, 0);
        return true;
    }

private:
    EventSink sink_;
};

#endif

struct LoadedList {
    std::vector<radio::Station> stations;
    int last_index = 0;
};

struct Context {
    Context()
        : backend([this](radio::BackendEvent event, uint64_t seq) { push_event(event, seq); }),
          controller(backend, radio::Timing{}, [this] { return network_up; })
    {
    }

    ~Context()
    {
        {
            std::lock_guard<std::mutex> lock(io_mutex);
            io_quit = true;
        }
        io_cv.notify_all();
        if (io_thread.joinable()) io_thread.join();
    }

    void push_event(radio::BackendEvent event, uint64_t seq)
    {
        std::lock_guard<std::mutex> lock(event_mutex);
        if (events.size() >= kMaxQueuedEvents) events.pop_front();
        events.push_back({event, seq});
    }

    // Runs `job` off the UI thread; on the host it runs at once.
    void post_io(std::function<void()> job)
    {
#ifdef ESP_PLATFORM
        {
            std::lock_guard<std::mutex> lock(io_mutex);
            if (!io_thread.joinable()) {
                music::ScopedThreadConfig config("radio_io", 8192);
                io_thread = std::thread([this] { run_io(); });
            }
            io_jobs.push_back(std::move(job));
        }
        io_cv.notify_one();
#else
        job();
#endif
    }

    void run_io()
    {
        for (;;) {
            std::function<void()> job;
            {
                std::unique_lock<std::mutex> lock(io_mutex);
                io_cv.wait(lock, [this] { return io_quit || !io_jobs.empty(); });
                if (io_quit) return;
                job = std::move(io_jobs.front());
                io_jobs.pop_front();
            }
            job();
        }
    }

    ServiceBackend backend;
    radio::Controller controller;
    bool network_up = true;

    std::mutex event_mutex;
    std::deque<QueuedEvent> events;

    std::mutex io_mutex;
    std::condition_variable io_cv;
    std::deque<std::function<void()>> io_jobs;
    std::thread io_thread;
    bool io_quit = false;

    std::mutex loaded_mutex;
    std::unique_ptr<LoadedList> loaded;

    std::vector<radio::Station> stations;
    radio_list_state_t list_state = RADIO_LIST_LOADING;
    size_t selected = 0;
    std::string playing_url;
    bool first_load = true;
    bool reported_active = false;
    radio::Status reported_status = radio::Status::Stopped;
    uint32_t version = 1;
};

std::unique_ptr<Context> ctx;
void (*activity_cb)(bool) = nullptr;

bool is_active(radio::Status status)
{
    return status == radio::Status::Connecting || status == radio::Status::Playing ||
           status == radio::Status::Retrying;
}

void report_changes()
{
    const radio::Status status = ctx->controller.status();
    if (status != ctx->reported_status) {
        ctx->reported_status = status;
        ctx->version++;
    }
    const bool active = is_active(status) || ctx->controller.stop_pending();
    if (active != ctx->reported_active) {
        ctx->reported_active = active;
        if (activity_cb) activity_cb(active);
    }
}

void play_selected()
{
    if (ctx->selected >= ctx->stations.size()) return;
    ctx->playing_url = ctx->stations[ctx->selected].url;
    // The radio owns audio events before its first command is queued.
    if (!ctx->reported_active && ctx->network_up) {
        ctx->reported_active = true;
        if (activity_cb) activity_cb(true);
    }
    ctx->controller.play(ctx->playing_url, now_ms());
    report_changes();
}

void set_selected(size_t index)
{
    if (index == ctx->selected) return;
    ctx->selected = index;
    ctx->version++;
    const int stored = int(index);
    ctx->post_io([stored] { save_last_index(stored); });
}

void apply_loaded(LoadedList &loaded)
{
    const bool active = is_active(ctx->controller.status());
    ctx->stations = std::move(loaded.stations);
    ctx->list_state = ctx->stations.empty() ? RADIO_LIST_EMPTY : RADIO_LIST_READY;
    size_t selected = ctx->first_load && loaded.last_index >= 0 ? size_t(loaded.last_index) : ctx->selected;
    if (active) {
        // Keep the playing station selected when it is still listed.
        for (size_t i = 0; i < ctx->stations.size(); ++i) {
            if (ctx->stations[i].url == ctx->playing_url) selected = i;
        }
    }
    if (selected >= ctx->stations.size()) selected = 0;
    ctx->selected = selected;
    ctx->first_load = false;
    ctx->version++;
}

} // namespace

extern "C" {

void radio_playback_start(void)
{
    if (ctx) return;
    ctx = std::make_unique<Context>();
    radio_playback_reload();
}

void radio_playback_reload(void)
{
    if (!ctx) return;
    Context *c = ctx.get();
    c->post_io([c] {
        auto loaded = std::make_unique<LoadedList>();
        (void)sd_card::recover();
        (void)radio::load_stations(stations_path(), loaded->stations);
        loaded->last_index = load_last_index();
        std::lock_guard<std::mutex> lock(c->loaded_mutex);
        c->loaded = std::move(loaded);
    });
}

void radio_playback_pump(void)
{
    if (!ctx) return;
    std::unique_ptr<LoadedList> loaded;
    {
        std::lock_guard<std::mutex> lock(ctx->loaded_mutex);
        loaded = std::move(ctx->loaded);
    }
    if (loaded) apply_loaded(*loaded);
    std::vector<QueuedEvent> events;
    {
        std::lock_guard<std::mutex> lock(ctx->event_mutex);
        events.assign(ctx->events.begin(), ctx->events.end());
        ctx->events.clear();
    }
    const uint32_t now = now_ms();
    for (const QueuedEvent &event : events) ctx->controller.on_backend_event(event.event, event.seq, now);
    ctx->controller.tick(now);
    report_changes();
}

uint32_t radio_playback_version(void) { return ctx ? ctx->version : 0; }

radio_list_state_t radio_playback_list_state(void) { return ctx ? ctx->list_state : RADIO_LIST_LOADING; }

size_t radio_playback_count(void) { return ctx ? ctx->stations.size() : 0; }

const char *radio_playback_name(size_t index)
{
    return ctx && index < ctx->stations.size() ? ctx->stations[index].display_name.c_str() : "";
}

size_t radio_playback_selected(void) { return ctx ? ctx->selected : 0; }

void radio_playback_select(size_t index, bool play)
{
    if (!ctx || index >= ctx->stations.size()) return;
    set_selected(index);
    if (play) play_selected();
}

void radio_playback_step(int delta)
{
    if (!ctx || ctx->stations.empty()) return;
    const int count = int(ctx->stations.size());
    const int next = ((int(ctx->selected) + delta) % count + count) % count;
    radio_playback_select(size_t(next), is_active(ctx->controller.status()));
}

void radio_playback_toggle(void)
{
    if (!ctx) return;
    if (is_active(ctx->controller.status())) radio_playback_stop();
    else play_selected();
}

void radio_playback_stop(void)
{
    if (!ctx) return;
    ctx->controller.stop(now_ms());
    report_changes();
}

radio_status_t radio_playback_status(void)
{
    return ctx ? static_cast<radio_status_t>(ctx->controller.status()) : RADIO_STOPPED;
}

void radio_playback_set_network(bool up)
{
    if (ctx) ctx->network_up = up;
}

void radio_playback_set_activity_cb(void (*cb)(bool active)) { activity_cb = cb; }

#ifndef ESP_PLATFORM
void radio_playback_test_reset(void)
{
    ctx.reset();
    host_sound = true;
    host_refuse_stop = false;
    host_stop_count = 0;
}

void radio_playback_test_set_sound(bool produces_sound) { host_sound = produces_sound; }
void radio_playback_test_refuse_stop(bool refuse) { host_refuse_stop = refuse; }
void radio_playback_test_advance_ms(uint32_t ms) { host_now_ms += ms; }
int radio_playback_test_stop_count(void) { return host_stop_count; }
#endif

} // extern "C"
