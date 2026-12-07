/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <algorithm>
#include <cstdint>

namespace esp_brookesia::service::wifi {

// Tracks whether the station keeps searching for a saved AP and how long to
// wait between scan windows.
class RecoveryScan {
public:
    static constexpr uint32_t AP_COUNT = 20;
    static constexpr uint32_t INTERVAL_MS = 15000;
    static constexpr uint32_t TIMEOUT_MS = 90000;
    static constexpr uint32_t DELAY_MIN_MS = 30000;
    static constexpr uint32_t DELAY_MAX_MS = 300000;

    void arm()
    {
        armed_ = true;
    }

    void disarm()
    {
        armed_ = false;
        delay_ms_ = 0;
    }

    bool is_armed() const
    {
        return armed_;
    }

    // Returns the pause before the next scan window, doubling up to the cap.
    uint32_t next_delay_ms()
    {
        delay_ms_ = (delay_ms_ == 0) ? DELAY_MIN_MS : std::min(delay_ms_ * 2, DELAY_MAX_MS);
        return delay_ms_;
    }

private:
    bool armed_ = false;
    uint32_t delay_ms_ = 0;
};

} // namespace esp_brookesia::service::wifi
