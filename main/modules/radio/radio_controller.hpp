#pragma once

#include <cstdint>
#include <functional>
#include <string>

namespace radio {

enum class Status { Stopped, Connecting, Playing, Retrying, Failed, NoNetwork };
enum class BackendEvent { Idle, Playing, CommandFailed };

// Playback commands. Both return false when the command could not be queued.
struct Backend {
    virtual ~Backend() = default;
    virtual bool play(const std::string &url, uint64_t seq) = 0;
    virtual bool stop(uint64_t seq) = 0;
};

struct Timing {
    // Longest wait for sound after a play command.
    uint32_t connect_timeout_ms = 15000;
    uint32_t retry_delay_ms = 1200;
    // Consecutive attempts without sound before giving up.
    uint8_t max_attempts = 3;
};

// Turns play/stop requests and backend events into a station status.
// All methods must be called from one thread.
class Controller {
public:
    Controller(Backend &backend, Timing timing, std::function<bool()> network_up);

    // Starts a station, or switches to another one.
    void play(const std::string &url, uint32_t now_ms);
    void stop(uint32_t now_ms);
    // `seq` is only meaningful for CommandFailed.
    void on_backend_event(BackendEvent event, uint64_t seq, uint32_t now_ms);
    // Drives timeouts, retries and a stop the backend refused earlier.
    void tick(uint32_t now_ms);

    Status status() const { return status_; }
    bool stop_pending() const { return stop_pending_; }

private:
    void start_attempt(uint32_t now_ms);
    void attempt_failed(uint32_t now_ms);
    void send_stop();

    Backend &backend_;
    Timing timing_;
    std::function<bool()> network_up_;
    Status status_ = Status::Stopped;
    std::string url_;
    uint64_t seq_ = 0;
    uint64_t play_seq_ = 0;
    uint32_t deadline_ms_ = 0;
    uint8_t attempts_ = 0;
    // A play command was sent and no stop has been accepted since.
    bool engaged_ = false;
    bool stop_pending_ = false;
};

} // namespace radio
