#include "radio_controller.hpp"

#include <utility>

namespace radio {

namespace {

bool reached(uint32_t now_ms, uint32_t deadline_ms)
{
    return int32_t(now_ms - deadline_ms) >= 0;
}

} // namespace

Controller::Controller(Backend &backend, Timing timing, std::function<bool()> network_up)
    : backend_(backend), timing_(timing), network_up_(std::move(network_up))
{
}

void Controller::play(const std::string &url, uint32_t now_ms)
{
    url_ = url;
    attempts_ = 0;
    start_attempt(now_ms);
}

void Controller::stop(uint32_t now_ms)
{
    (void)now_ms;
    status_ = Status::Stopped;
    send_stop();
}

void Controller::on_backend_event(BackendEvent event, uint64_t seq, uint32_t now_ms)
{
    switch (event) {
    case BackendEvent::Playing:
        if (status_ == Status::Connecting) {
            status_ = Status::Playing;
            attempts_ = 0;
        }
        break;
    case BackendEvent::Idle:
        // The stream ended on its own; an Idle that answers a stop is ignored.
        if (status_ == Status::Playing) {
            engaged_ = false;
            status_ = Status::Retrying;
            deadline_ms_ = now_ms + timing_.retry_delay_ms;
        }
        break;
    case BackendEvent::CommandFailed:
        if (status_ == Status::Connecting && seq == play_seq_) attempt_failed(now_ms);
        break;
    }
}

void Controller::tick(uint32_t now_ms)
{
    if (stop_pending_) send_stop();
    if (status_ == Status::Connecting && reached(now_ms, deadline_ms_)) {
        attempt_failed(now_ms);
    } else if (status_ == Status::Retrying && reached(now_ms, deadline_ms_)) {
        start_attempt(now_ms);
    }
}

void Controller::start_attempt(uint32_t now_ms)
{
    if (network_up_ && !network_up_()) {
        status_ = Status::NoNetwork;
        send_stop();
        return;
    }
    send_stop();
    attempts_++;
    status_ = Status::Connecting;
    deadline_ms_ = now_ms + timing_.connect_timeout_ms;
    play_seq_ = ++seq_;
    engaged_ = true;
    if (!backend_.play(url_, play_seq_)) attempt_failed(now_ms);
}

void Controller::attempt_failed(uint32_t now_ms)
{
    send_stop();
    if (attempts_ >= timing_.max_attempts) {
        status_ = Status::Failed;
        return;
    }
    status_ = Status::Retrying;
    deadline_ms_ = now_ms + timing_.retry_delay_ms;
}

void Controller::send_stop()
{
    if (!engaged_ && !stop_pending_) return;
    if (backend_.stop(++seq_)) {
        engaged_ = false;
        stop_pending_ = false;
    } else {
        stop_pending_ = true;
    }
}

} // namespace radio
