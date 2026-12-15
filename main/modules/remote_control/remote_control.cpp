/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "remote_control.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_lv_adapter.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "driver/usb_serial_jtag.h"
#include "hal/usb_serial_jtag_ll.h"
#include "lvgl.h"

#include "brookesia/service_display/service_display.hpp"
#include "modules/display/display.hpp"
#include "modules/display/screens/speaker_shell.hpp"
#include "modules/power_manager.hpp"
#include "rc_protocol.hpp"
#include "rc_ui_tree.hpp"

namespace remote_control {
namespace {

using DisplayService = esp_brookesia::service::Display;

constexpr char TAG[] = "remote_control";
constexpr uint32_t TASK_STACK_BYTES = 8 * 1024;
constexpr UBaseType_t TASK_PRIORITY = 1;
constexpr uint32_t POLL_INTERVAL_MS = 30;
constexpr uint32_t TAP_HOLD_MS = 80;
constexpr uint32_t TOUCH_SETTLE_MS = 120;
constexpr uint32_t SWIPE_STEP_MS = 16;
constexpr uint32_t MAX_GESTURE_MS = 5000;
constexpr uint32_t MAX_WAIT_MS = 60000;
constexpr uint32_t PRESS_WATCHDOG_MS = 10000;
constexpr uint32_t LVGL_LOCK_TIMEOUT_MS = 500;
constexpr uint32_t CAPTURE_TIMEOUT_MS = 1500;
constexpr size_t CAPTURE_LINE_BYTES = 192;
constexpr size_t MAX_TREE_NODES = 64;

TaskHandle_t task_handle = nullptr;
bool touch_pressed = false;
int64_t touch_pressed_at_us = 0;

struct Capture {
    std::mutex mutex;
    uint8_t *pixels = nullptr;
    uint8_t *row_done = nullptr;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t rows_done = 0;
    bool armed = false;
};
Capture capture;

uint32_t now_ms()
{
    return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}

void sleep_ms(uint32_t ms)
{
    vTaskDelay(pdMS_TO_TICKS(ms) > 0 ? pdMS_TO_TICKS(ms) : 1);
}

void reply_ok(uint32_t id, const char *text)
{
    ESP_LOGI(TAG, "#%u ok %s", static_cast<unsigned>(id), text);
}

void reply_error(uint32_t id, const char *text)
{
    ESP_LOGI(TAG, "#%u err %s", static_cast<unsigned>(id), text);
}

const char *power_state_name(PowerPolicyState state)
{
    switch (state) {
    case PowerPolicyState::Boot: return "Boot";
    case PowerPolicyState::Active: return "Active";
    case PowerPolicyState::WaitAgentSleep: return "WaitAgentSleep";
    case PowerPolicyState::Dimmed: return "Dimmed";
    case PowerPolicyState::HardwareSleep: return "HardwareSleep";
    case PowerPolicyState::Waking: return "Waking";
    default: return "Unknown";
    }
}

bool equals_ignore_case(std::string_view a, std::string_view b)
{
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
        return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
    });
}

bool parse_point(const Command &command, size_t first, int32_t &x, int32_t &y)
{
    auto &display = ::Display::get_instance();
    return command.args.size() >= first + 2 && parse_int(command.args[first], x) &&
           parse_int(command.args[first + 1], y) && x >= 0 && y >= 0 &&
           x < static_cast<int32_t>(display.width()) && y < static_cast<int32_t>(display.height());
}

bool touch_press(int32_t x, int32_t y)
{
    const auto result = DisplayService::get_instance().inject_touch(::Display::get_instance().output_name(), x, y);
    if (!result) {
        return false;
    }
    if (!touch_pressed) {
        touch_pressed_at_us = esp_timer_get_time();
    }
    touch_pressed = true;
    return true;
}

// Reports a release, then hands the touch input back to the hardware.
bool touch_release()
{
    const auto &output_name = ::Display::get_instance().output_name();
    const auto result = DisplayService::get_instance().inject_touch(
                            output_name, std::vector<DisplayService::TouchPoint> {}
                        );
    touch_pressed = false;
    sleep_ms(TOUCH_SETTLE_MS);
    (void)DisplayService::get_instance().clear_injected_touch(output_name);
    return result.has_value();
}

void on_present(void *context, const esp_brookesia::service::display::FrameInfo &frame, const uint8_t *data)
{
    auto *target = static_cast<Capture *>(context);
    if (data == nullptr || frame.pixel_format != esp_brookesia::service::display::PixelFormat::RGB565) {
        return;
    }
    std::lock_guard lock(target->mutex);
    if (!target->armed || frame.x >= target->width || frame.y >= target->height) {
        return;
    }
    const uint32_t copy_width = std::min(frame.width, target->width - frame.x);
    const uint32_t copy_height = std::min(frame.height, target->height - frame.y);
    const bool full_row = frame.x == 0 && copy_width == target->width;
    for (uint32_t row = 0; row < copy_height; row++) {
        const uint32_t y = frame.y + row;
        std::memcpy(target->pixels + (static_cast<size_t>(y) * target->width + frame.x) * 2,
                    data + static_cast<size_t>(row) * frame.width * 2, static_cast<size_t>(copy_width) * 2);
        if (full_row && target->row_done[y] == 0) {
            target->row_done[y] = 1;
            target->rows_done++;
        }
    }
}

void request_full_redraw()
{
    if (esp_lv_adapter_lock(LVGL_LOCK_TIMEOUT_MS) != ESP_OK) {
        return;
    }
    if (lv_display_t *display = lv_display_get_default()) {
        lv_obj_invalidate(lv_display_get_screen_active(display));
        lv_obj_invalidate(lv_display_get_layer_top(display));
        lv_obj_invalidate(lv_display_get_layer_sys(display));
    }
    esp_lv_adapter_unlock();
}

void handle_shot(const Command &command)
{
    auto &display = ::Display::get_instance();
    const uint32_t width = display.width();
    const uint32_t height = display.height();
    if (width == 0 || height == 0) {
        reply_error(command.id, "display-not-ready");
        return;
    }
    const size_t pixel_bytes = static_cast<size_t>(width) * height * 2;
    {
        std::lock_guard lock(capture.mutex);
        if (capture.pixels == nullptr || capture.width != width || capture.height != height) {
            heap_caps_free(capture.pixels);
            heap_caps_free(capture.row_done);
            capture.pixels = static_cast<uint8_t *>(heap_caps_malloc(pixel_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            capture.row_done = static_cast<uint8_t *>(heap_caps_malloc(height, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            capture.width = width;
            capture.height = height;
            if (capture.pixels == nullptr || capture.row_done == nullptr) {
                heap_caps_free(capture.pixels);
                heap_caps_free(capture.row_done);
                capture.pixels = nullptr;
                capture.row_done = nullptr;
                reply_error(command.id, "no-memory");
                return;
            }
        }
        std::memset(capture.pixels, 0, pixel_bytes);
        std::memset(capture.row_done, 0, height);
        capture.rows_done = 0;
        capture.armed = true;
    }

    DisplayService::get_instance().set_present_observer(on_present, &capture);
    request_full_redraw();
    const uint32_t started = now_ms();
    uint32_t rows_done = 0;
    while (now_ms() - started < CAPTURE_TIMEOUT_MS) {
        sleep_ms(20);
        std::lock_guard lock(capture.mutex);
        rows_done = capture.rows_done;
        if (rows_done >= height) {
            break;
        }
    }
    DisplayService::get_instance().set_present_observer(nullptr, nullptr);
    {
        std::lock_guard lock(capture.mutex);
        capture.armed = false;
        rows_done = capture.rows_done;
    }

    // Pixels are sent as presented to the panel, high byte first.
    std::printf("@rc %u shot w=%u h=%u fmt=rle565be\n", static_cast<unsigned>(command.id),
                static_cast<unsigned>(width), static_cast<unsigned>(height));
    uint8_t pending[CAPTURE_LINE_BYTES];
    size_t pending_size = 0;
    uint32_t line_count = 0;
    uint32_t encoded_bytes = 0;
    uint32_t crc = 0;
    std::string text;
    text.reserve(CAPTURE_LINE_BYTES * 4 / 3 + 8);
    const auto flush_line = [&]() {
        if (pending_size == 0) {
            return;
        }
        crc = crc32_update(crc, pending, pending_size);
        encoded_bytes += pending_size;
        text.clear();
        base64_append(pending, pending_size, text);
        std::printf("@rc %u d %u %s\n", static_cast<unsigned>(command.id), static_cast<unsigned>(line_count),
                    text.c_str());
        pending_size = 0;
        line_count++;
        // Give the host time to drain each line.
        vTaskDelay(1);
    };
    rle16_encode(capture.pixels, static_cast<size_t>(width) * height, [&](const uint8_t *data, size_t size) {
        while (size > 0) {
            const size_t chunk = std::min(size, CAPTURE_LINE_BYTES - pending_size);
            std::memcpy(pending + pending_size, data, chunk);
            pending_size += chunk;
            data += chunk;
            size -= chunk;
            if (pending_size == CAPTURE_LINE_BYTES) {
                flush_line();
            }
        }
    });
    flush_line();
    std::fflush(stdout);

    char summary[96];
    std::snprintf(summary, sizeof(summary), "shot lines=%u bytes=%u crc=%08x rows=%u/%u",
                  static_cast<unsigned>(line_count), static_cast<unsigned>(encoded_bytes),
                  static_cast<unsigned>(crc), static_cast<unsigned>(rows_done), static_cast<unsigned>(height));
    reply_ok(command.id, summary);
}

bool collect_nodes(std::vector<UiNode> &nodes)
{
    if (esp_lv_adapter_lock(LVGL_LOCK_TIMEOUT_MS) != ESP_OK) {
        return false;
    }
    nodes = collect_clickable(lv_display_get_default(), MAX_TREE_NODES);
    esp_lv_adapter_unlock();
    return true;
}

void handle_tree(const Command &command)
{
    std::vector<UiNode> nodes;
    if (!collect_nodes(nodes)) {
        reply_error(command.id, "ui-busy");
        return;
    }
    for (auto &node : nodes) {
        std::replace(node.label.begin(), node.label.end(), '\n', ' ');
        std::printf("@rc %u n %d %d %d %d %s\n", static_cast<unsigned>(command.id), static_cast<int>(node.x),
                    static_cast<int>(node.y), static_cast<int>(node.width), static_cast<int>(node.height),
                    node.label.c_str());
    }
    std::fflush(stdout);
    char summary[32];
    std::snprintf(summary, sizeof(summary), "tree nodes=%u", static_cast<unsigned>(nodes.size()));
    reply_ok(command.id, summary);
}

bool do_tap(int32_t x, int32_t y, uint32_t hold_ms)
{
    if (!touch_press(x, y)) {
        return false;
    }
    sleep_ms(hold_ms);
    return touch_release();
}

void handle_command(const Command &command)
{
    const auto &name = command.name;
    char text[160];

    if (name == "ping") {
        char sha[10] = {};
        esp_app_get_elf_sha256(sha, sizeof(sha));
        std::snprintf(text, sizeof(text), "ping version=%s elf=%s uptime_ms=%u", esp_app_get_description()->version,
                      sha, static_cast<unsigned>(now_ms()));
        reply_ok(command.id, text);
    } else if (name == "state") {
        std::snprintf(text, sizeof(text), "state screen=%s power=%s internal_free=%u internal_min=%u psram_free=%u",
                      ScreenSpeakerShell::active_screen_name(),
                      power_state_name(PowerManager::get_instance().state()),
                      static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
                      static_cast<unsigned>(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
                      static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)));
        reply_ok(command.id, text);
    } else if (name == "wake") {
        PowerManager::get_instance().notify_user_activity();
        reply_ok(command.id, "wake");
    } else if (name == "press" || name == "move") {
        int32_t x = 0;
        int32_t y = 0;
        if (!parse_point(command, 0, x, y)) {
            reply_error(command.id, "bad-args");
        } else if (!touch_press(x, y)) {
            reply_error(command.id, "touch-unavailable");
        } else {
            reply_ok(command.id, name.c_str());
        }
    } else if (name == "release") {
        if (touch_release()) {
            reply_ok(command.id, "release");
        } else {
            reply_error(command.id, "touch-unavailable");
        }
    } else if (name == "tap") {
        int32_t x = 0;
        int32_t y = 0;
        uint32_t hold_ms = TAP_HOLD_MS;
        if (!parse_point(command, 0, x, y) ||
                (command.args.size() > 2 && (!parse_uint(command.args[2], hold_ms) || hold_ms > MAX_GESTURE_MS))) {
            reply_error(command.id, "bad-args");
        } else if (!do_tap(x, y, hold_ms)) {
            reply_error(command.id, "touch-unavailable");
        } else {
            std::snprintf(text, sizeof(text), "tap x=%d y=%d", static_cast<int>(x), static_cast<int>(y));
            reply_ok(command.id, text);
        }
    } else if (name == "swipe") {
        int32_t x1 = 0;
        int32_t y1 = 0;
        int32_t x2 = 0;
        int32_t y2 = 0;
        uint32_t duration_ms = 300;
        if (!parse_point(command, 0, x1, y1) || !parse_point(command, 2, x2, y2) ||
                (command.args.size() > 4 && (!parse_uint(command.args[4], duration_ms) || duration_ms > MAX_GESTURE_MS))) {
            reply_error(command.id, "bad-args");
            return;
        }
        const int32_t steps = std::max<int32_t>(1, static_cast<int32_t>(duration_ms / SWIPE_STEP_MS));
        bool ok = touch_press(x1, y1);
        // Let the input reader see the start point before it moves.
        sleep_ms(TAP_HOLD_MS);
        for (int32_t step = 1; ok && step <= steps; step++) {
            sleep_ms(SWIPE_STEP_MS);
            ok = touch_press(x1 + (x2 - x1) * step / steps, y1 + (y2 - y1) * step / steps);
        }
        sleep_ms(SWIPE_STEP_MS);
        ok = touch_release() && ok;
        if (ok) {
            reply_ok(command.id, "swipe");
        } else {
            reply_error(command.id, "touch-unavailable");
        }
    } else if (name == "wait-screen") {
        uint32_t timeout_ms = 5000;
        if (command.args.empty() || (command.args.size() > 1 &&
                                     (!parse_uint(command.args[1], timeout_ms) || timeout_ms > MAX_WAIT_MS))) {
            reply_error(command.id, "bad-args");
            return;
        }
        const uint32_t started = now_ms();
        while (true) {
            const char *screen = ScreenSpeakerShell::active_screen_name();
            if (equals_ignore_case(screen, command.args[0])) {
                std::snprintf(text, sizeof(text), "wait-screen screen=%s waited_ms=%u", screen,
                              static_cast<unsigned>(now_ms() - started));
                reply_ok(command.id, text);
                return;
            }
            if (now_ms() - started >= timeout_ms) {
                std::snprintf(text, sizeof(text), "timeout screen=%s", screen);
                reply_error(command.id, text);
                return;
            }
            sleep_ms(50);
        }
    } else if (name == "tree") {
        handle_tree(command);
    } else if (name == "tap-label") {
        std::vector<UiNode> nodes;
        UiNode match;
        if (command.args.empty()) {
            reply_error(command.id, "bad-args");
        } else if (!collect_nodes(nodes)) {
            reply_error(command.id, "ui-busy");
        } else if (!find_by_label(nodes, command.args[0], match)) {
            reply_error(command.id, "label-not-found");
        } else if (!do_tap(match.x, match.y, TAP_HOLD_MS)) {
            reply_error(command.id, "touch-unavailable");
        } else {
            std::snprintf(text, sizeof(text), "tap-label x=%d y=%d", static_cast<int>(match.x),
                          static_cast<int>(match.y));
            reply_ok(command.id, text);
        }
    } else if (name == "shot") {
        handle_shot(command);
    } else {
        reply_error(command.id, "unknown-command");
    }
}

// Reads pending bytes without blocking; the driver owns the receive channel once installed.
int read_input(uint8_t *buffer, size_t size)
{
    if (usb_serial_jtag_is_driver_installed()) {
        return usb_serial_jtag_read_bytes(buffer, size, 0);
    }
    return usb_serial_jtag_ll_read_rxfifo(buffer, size);
}

void task_entry(void *)
{
    LineAssembler assembler;
    uint8_t buffer[64];
    while (true) {
        int received = 0;
        while ((received = read_input(buffer, sizeof(buffer))) > 0) {
            for (int i = 0; i < received; i++) {
                if (!assembler.feed(static_cast<char>(buffer[i]))) {
                    continue;
                }
                Command command;
                const ParseResult result = parse_line(assembler.line(), command);
                if (result == ParseResult::Ok) {
                    handle_command(command);
                } else if (result != ParseResult::NotCommand) {
                    reply_error(command.id, "bad-command");
                }
            }
        }
        // A press left without a release would block the real touch panel.
        if (touch_pressed && (esp_timer_get_time() - touch_pressed_at_us) / 1000 > PRESS_WATCHDOG_MS) {
            ESP_LOGW(TAG, "Releasing a touch held for too long");
            (void)touch_release();
        }
        vTaskDelay(pdMS_TO_TICKS(POLL_INTERVAL_MS));
    }
}

} // namespace

void start()
{
    if (task_handle != nullptr) {
        return;
    }
    if (xTaskCreateWithCaps(
                task_entry, "remote_control", TASK_STACK_BYTES, nullptr, TASK_PRIORITY, &task_handle,
                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT
            ) != pdPASS) {
        task_handle = nullptr;
        ESP_LOGE(TAG, "Failed to create the command task");
    }
}

} // namespace remote_control
