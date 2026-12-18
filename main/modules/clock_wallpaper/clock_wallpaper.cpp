#include "clock_wallpaper.h"

#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>

#include "clock_wallpaper_core.hpp"
#include "modules/music/music_pthread.hpp"
#include "modules/sd_card/sd_card.hpp"

#ifdef ESP_PLATFORM
#include "esp_log.h"
#define WALLPAPER_LOGI(...) ESP_LOGI("clock_wallpaper", __VA_ARGS__)
#define WALLPAPER_LOGW(...) ESP_LOGW("clock_wallpaper", __VA_ARGS__)
#else
#define WALLPAPER_LOGI(...) ((void)0)
#define WALLPAPER_LOGW(...) ((void)0)
#endif

namespace {

using clock_wallpaper::Pixels;

static_assert(CLOCK_WALLPAPER_SIZE == clock_wallpaper::kSize);

constexpr size_t WORKER_STACK_BYTES = 6144;
constexpr int WORKER_PRIORITY = 3;

struct State {
    std::mutex mutex;
    std::condition_variable wake;
    std::string directory;
    bool started = false;
    bool pending = false;
    int step = 0;
    bool changed = false;
    Pixels ready;
    Pixels shown;
};

// Never destroyed: the detached worker may outlive static destruction.
State &state()
{
    static State *instance = new State;
    return *instance;
}

std::string default_directory()
{
#ifdef ESP_PLATFORM
    return "/sdcard/wallpaper";
#else
    const char *env = std::getenv("ESP_CHATBOT_WALLPAPER_DIR");
    return env != nullptr && env[0] != '\0' ? env : "sdcard/wallpaper";
#endif
}

void publish(State &s, Pixels pixels)
{
    std::lock_guard<std::mutex> lock(s.mutex);
    if (!pixels && !s.ready) return;
    s.ready = std::move(pixels);
    s.changed = true;
}

void run(std::string directory)
{
    State &s = state();
    clock_wallpaper::FileTracker tracker;
    std::string name;
    std::string path;
    for (;;) {
        int step = 0;
        {
            std::unique_lock<std::mutex> lock(s.mutex);
            s.wake.wait(lock, [&s] { return s.pending; });
            s.pending = false;
            step = s.step;
            s.step = 0;
        }
        if (name.empty()) {
            name = clock_wallpaper::read_selection(directory.c_str());
            path = directory + "/" + name;
        }
        clock_wallpaper::FileStamp stamp;
        bool storage_ok = true;
        bool exists = !name.empty() && clock_wallpaper::stat_file(path.c_str(), stamp);
        if (!exists) storage_ok = sd_card::recover();
        if (storage_ok && (!exists || step != 0)) {
            // Choose again when the picture is gone or the user moved on.
            const std::string chosen =
                clock_wallpaper::pick_file(clock_wallpaper::list_files(directory.c_str()), name, step);
            if (!chosen.empty() && chosen != name) {
                name = chosen;
                path = directory + "/" + name;
                tracker.forget();
                if (step != 0) clock_wallpaper::write_selection(directory.c_str(), name);
            }
            exists = !name.empty() && clock_wallpaper::stat_file(path.c_str(), stamp);
        }
        switch (tracker.update(storage_ok, exists, stamp)) {
        case clock_wallpaper::Action::Keep:
            break;
        case clock_wallpaper::Action::Clear:
            WALLPAPER_LOGI("Wallpaper file removed");
            publish(s, {});
            break;
        case clock_wallpaper::Action::Load: {
            const auto begin = std::chrono::steady_clock::now();
            Pixels pixels;
            const auto result = clock_wallpaper::load_static(path.c_str(), pixels);
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now() - begin).count();
            (void)elapsed;
            if (result == clock_wallpaper::LoadResult::Ok) {
                WALLPAPER_LOGI("Loaded %s (%u bytes) in %u ms", path.c_str(),
                               static_cast<unsigned>(stamp.size), static_cast<unsigned>(elapsed));
            } else {
                WALLPAPER_LOGW("Ignored %s (%u bytes): %s", path.c_str(),
                               static_cast<unsigned>(stamp.size), clock_wallpaper::to_string(result));
            }
            publish(s, std::move(pixels));
            break;
        }
        }
    }
}

} // namespace

void clock_wallpaper_set_directory(const char *directory)
{
    State &s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (!s.started) s.directory = directory ? directory : "";
}

namespace {

void wake_worker(int step)
{
    State &s = state();
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        s.pending = true;
        s.step += step;
        if (!s.started) {
            s.started = true;
            const std::string directory = s.directory.empty() ? default_directory() : s.directory;
            music::ScopedThreadConfig config("clock_wallpaper", WORKER_STACK_BYTES, WORKER_PRIORITY);
            std::thread(run, directory).detach();
        }
    }
    s.wake.notify_one();
}

} // namespace

void clock_wallpaper_request(void)
{
    wake_worker(0);
}

void clock_wallpaper_step(int direction)
{
    if (direction != 0) wake_worker(direction > 0 ? 1 : -1);
}

bool clock_wallpaper_has_update(void)
{
    State &s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    return s.changed;
}

const uint8_t *clock_wallpaper_take(void)
{
    State &s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    s.changed = false;
    s.shown = s.ready;
    return s.shown.get();
}
