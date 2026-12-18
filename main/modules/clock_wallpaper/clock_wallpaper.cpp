#include "clock_wallpaper.h"

#include <chrono>
#include <cstdio>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>

#include "clock_wallpaper_core.hpp"
#include "modules/image/jpeg_rgb565.hpp"
#include "modules/music/music_pthread.hpp"
#include "modules/sd_card/sd_card.hpp"

#ifdef ESP_PLATFORM
#include "esp_log.h"
#include "modules/power_manager.hpp"
#include "sdkconfig.h"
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
#ifdef CONFIG_CLOCK_WALLPAPER_FPS
constexpr int ANIMATION_FPS = CONFIG_CLOCK_WALLPAPER_FPS;
#else
constexpr int ANIMATION_FPS = 10;
#endif
constexpr auto FRAME_PERIOD = std::chrono::microseconds(1000000 / ANIMATION_FPS);

using Clock = std::chrono::steady_clock;

struct State {
    std::mutex mutex;
    std::condition_variable wake;
    std::string directory;
    bool started = false;
    bool pending = false;
    int step = 0;
    bool visible = false;
    bool playing = false;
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

// Plays a file of JPEG frames, one frame for each call of advance().
class Player {
public:
    ~Player() { stop(); }

    bool active() const { return file_ != nullptr; }
    const std::string &path() const { return path_; }
    Clock::time_point deadline() const { return deadline_; }

    bool start(const std::string &path)
    {
        stop();
        file_ = fopen(path.c_str(), "rb");
        input_ = image::allocate(clock_wallpaper::kMaxFrame);
        for (Pixels &frame : frames_) frame = image::allocate(size_t(clock_wallpaper::kSize) * clock_wallpaper::kSize * 2);
        if (!file_ || !input_ || !frames_[0] || !frames_[1]) {
            stop();
            return false;
        }
        // Frames are read in large pieces, so the stream needs no buffer of its own.
        setvbuf(file_, nullptr, _IONBF, 0);
        reader_ = std::make_unique<clock_wallpaper::FrameReader>(input_.get(), clock_wallpaper::kMaxFrame);
        decoder_ = std::make_unique<image::FrameDecoder>();
        path_ = path;
        deadline_ = Clock::now();
        report_at_ = deadline_ + std::chrono::seconds(10);
        shown_frames_ = dropped_frames_ = 0;
        decode_total_us_ = decode_max_us_ = 0;
        return true;
    }

    void stop()
    {
        if (file_) fclose(file_);
        file_ = nullptr;
        reader_.reset();
        decoder_.reset();
        input_.reset();
        for (Pixels &frame : frames_) frame.reset();
        path_.clear();
    }

    // Takes the next frame from the file. With `target` empty the frame is
    // skipped. Returns false when the file cannot be played any further.
    bool advance(const Pixels &target)
    {
        deadline_ += FRAME_PERIOD;
        const auto now = Clock::now();
        if (deadline_ < now) deadline_ = now;

        const uint8_t *frame = nullptr;
        size_t size = 0;
        auto result = reader_->next(read, file_, frame, size);
        if (result == clock_wallpaper::FrameReader::Result::End) {
            // Start again from the first frame.
            if (fseek(file_, 0, SEEK_SET) != 0) return false;
            result = reader_->next(read, file_, frame, size);
        }
        if (result != clock_wallpaper::FrameReader::Result::Frame) return false;
        if (!target) {
            ++dropped_frames_;
            return true;
        }
        const auto begin = Clock::now();
        if (!decoder_->decode(frame, size, clock_wallpaper::kSize, clock_wallpaper::kSize, target.get())) return false;
        const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - begin).count();
        decode_total_us_ += elapsed;
        if (elapsed > decode_max_us_) decode_max_us_ = elapsed;
        ++shown_frames_;
        return true;
    }

    // The frame buffer that is not `busy`.
    Pixels spare(const Pixels &busy) const { return frames_[0] == busy ? frames_[1] : frames_[0]; }

    // Logs the frame rate of the last ten seconds in diagnostic builds.
    void report()
    {
        const auto now = Clock::now();
        if (now < report_at_) return;
        report_at_ = now + std::chrono::seconds(10);
#if defined(ESP_PLATFORM) && defined(CONFIG_EXAMPLE_SYSTEM_STATS)
        WALLPAPER_LOGI("Animation target=%d fps shown=%u dropped=%u decode_avg_us=%u decode_max_us=%u",
                       ANIMATION_FPS, static_cast<unsigned>(shown_frames_), static_cast<unsigned>(dropped_frames_),
                       static_cast<unsigned>(shown_frames_ ? decode_total_us_ / shown_frames_ : 0),
                       static_cast<unsigned>(decode_max_us_));
#endif
        shown_frames_ = dropped_frames_ = 0;
        decode_total_us_ = decode_max_us_ = 0;
    }

private:
    static size_t read(void *context, uint8_t *data, size_t size)
    {
        return fread(data, 1, size, static_cast<FILE *>(context));
    }

    FILE *file_ = nullptr;
    std::string path_;
    image::Buffer input_;
    Pixels frames_[2];
    std::unique_ptr<clock_wallpaper::FrameReader> reader_;
    std::unique_ptr<image::FrameDecoder> decoder_;
    Clock::time_point deadline_;
    Clock::time_point report_at_;
    long long shown_frames_ = 0;
    long long dropped_frames_ = 0;
    long long decode_total_us_ = 0;
    long long decode_max_us_ = 0;
};

void set_playing(State &s, bool playing)
{
    std::lock_guard<std::mutex> lock(s.mutex);
    s.playing = playing;
}

// Shows the next frame, or skips it while the last one is still waiting.
bool play_frame(State &s, Player &player)
{
    Pixels target;
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        if (!s.changed) target = player.spare(s.shown);
    }
    if (!player.advance(target)) return false;
    if (target) publish(s, std::move(target));
    player.report();
    return true;
}

void run(std::string directory)
{
    State &s = state();
    clock_wallpaper::FileTracker tracker;
    Player player;
    std::string name;
    std::string path;
    for (;;) {
        int step = 0;
        bool visible = false;
        {
            std::unique_lock<std::mutex> lock(s.mutex);
            const auto requested = [&s] { return s.pending; };
            if (player.active()) s.wake.wait_until(lock, player.deadline(), requested);
            else s.wake.wait(lock, requested);
            if (!s.pending) {
                lock.unlock();
                if (!play_frame(s, player)) {
                    WALLPAPER_LOGW("Animation %s stopped at an unusable frame", player.path().c_str());
                    player.stop();
                    set_playing(s, false);
                }
                continue;
            }
            s.pending = false;
            step = s.step;
            s.step = 0;
            visible = s.visible;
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
        if (exists && clock_wallpaper::is_animation(name)) {
            // Remember the file so its removal clears the picture later.
            (void)tracker.update(true, true, stamp);
            tracker.forget();
            if (!visible) {
                player.stop();
            } else if (!player.active() || player.path() != path) {
                if (player.start(path) && play_frame(s, player)) {
                    WALLPAPER_LOGI("Playing %s (%u bytes) at %d fps", path.c_str(),
                                   static_cast<unsigned>(stamp.size), ANIMATION_FPS);
                } else {
                    WALLPAPER_LOGW("Ignored %s (%u bytes): no usable first frame", path.c_str(),
                                   static_cast<unsigned>(stamp.size));
                    player.stop();
                    publish(s, {});
                }
            }
            set_playing(s, player.active());
            continue;
        }
        player.stop();
        set_playing(s, false);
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

void clock_wallpaper_set_visible(bool visible)
{
#ifdef ESP_PLATFORM
    visible = visible && PowerManager::get_instance().state() == PowerPolicyState::Active;
#endif
    State &s = state();
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        if (s.visible == visible) return;
        s.visible = visible;
        if (!s.started) return;
        s.pending = true;
    }
    s.wake.notify_one();
}

bool clock_wallpaper_is_playing(void)
{
    State &s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    return s.playing;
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
