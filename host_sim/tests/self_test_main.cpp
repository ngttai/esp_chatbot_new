#include <array>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "brookesia/gui_lvgl.hpp"
#include "brookesia/hal_interface.hpp"
#include "brookesia/hal_linux.hpp"
#include "brookesia/hal_interface/interfaces/power/battery.hpp"
#include "brookesia/hal_linux/power/device.hpp"
#include "brookesia/lib_utils.hpp"
#include "brookesia/service_helper.hpp"
#include "input_injector.hpp"
#include "keyboard_adapter.hpp"
#include "persistence_adapter.hpp"
#include "wifi_adapter.hpp"
#include "weather_adapter.hpp"
#include "host_capabilities_config.hpp"
#include "power_policy.hpp"
#include "lift_to_wake_detector.hpp"
#include "wifi_preferences.hpp"
#include "wifi_control_state.hpp"
#include "agent_power_activity.hpp"
#include "ui_idle_coordinator.hpp"

extern "C" {
#include "apps/game_2048/game_2048.h"
#include "apps/music/music_ui.h"
#include "apps/radio/radio_ui.h"
#include "modules/radio/radio_playback.h"
#include "modules/music/music_data.h"
#include "modules/music/music_playback.h"
#include "modules/music/music_spectrum.h"
#include "speaker_ui.h"
#include "ui.h"
}

namespace host_sim::tests {
namespace {

class UiLock {
public:
    UiLock() { esp_brookesia::gui::lvgl::lock_thread(); }
    ~UiLock() { esp_brookesia::gui::lvgl::unlock_thread(); }

    UiLock(const UiLock &) = delete;
    UiLock &operator=(const UiLock &) = delete;
};

template <typename Function>
decltype(auto) with_ui_lock(Function &&function)
{
    UiLock lock;
    return std::forward<Function>(function)();
}

bool show(const char *name)
{
    return with_ui_lock([&]() { return speaker_ui_show(name); });
}

bool active(const char *name)
{
    return with_ui_lock([&]() { return speaker_ui_is_screen_active(name); });
}

speaker_ui_screen_t active_screen()
{
    return with_ui_lock([]() { return speaker_ui_get_active_screen(); });
}

uint32_t activity_revision()
{
    return with_ui_lock([]() { return speaker_ui_get_activity_revision(); });
}

bool input_ok(bool result, const InputInjector &input)
{
    if (result) {
        return true;
    }
    std::fprintf(stderr, "Brookesia touch injection failed: %s\n", input.last_error().c_str());
    return false;
}

lv_obj_t *find_first_slider(lv_obj_t *object)
{
    if (object == nullptr) return nullptr;
    if (lv_obj_check_type(object, &lv_slider_class)) return object;
    const uint32_t child_count = lv_obj_get_child_count(object);
    for (uint32_t index = 0; index < child_count; ++index) {
        if (auto *slider = find_first_slider(lv_obj_get_child(object, index))) return slider;
    }
    return nullptr;
}

lv_obj_t *find_label(lv_obj_t *object, std::string_view text)
{
    if (object == nullptr) return nullptr;
    if (lv_obj_check_type(object, &lv_label_class)) {
        const char *value = lv_label_get_text(object);
        if (value != nullptr && text == value) return object;
    }
    const uint32_t child_count = lv_obj_get_child_count(object);
    for (uint32_t index = 0; index < child_count; ++index) {
        if (auto *match = find_label(lv_obj_get_child(object, index), text)) return match;
    }
    return nullptr;
}

lv_obj_t *find_clickable_with_label(lv_obj_t *object, std::string_view text)
{
    if (object == nullptr) return nullptr;
    lv_obj_t *match = nullptr;
    if (lv_obj_has_flag(object, LV_OBJ_FLAG_CLICKABLE)) {
        const uint32_t child_count = lv_obj_get_child_count(object);
        for (uint32_t index = 0; index < child_count; ++index) {
            auto *child = lv_obj_get_child(object, index);
            if (!lv_obj_check_type(child, &lv_label_class)) continue;
            const char *value = lv_label_get_text(child);
            if (value != nullptr && text == value) match = object;
        }
    }
    const uint32_t child_count = lv_obj_get_child_count(object);
    for (uint32_t index = 0; index < child_count; ++index) {
        if (auto *child_match = find_clickable_with_label(lv_obj_get_child(object, index), text)) {
            match = child_match;
        }
    }
    return match;
}

auto get_backlight_brightness(uint32_t output_id)
{
    using DisplayHelper = esp_brookesia::service::helper::Display;
    return DisplayHelper::call_function_sync<double>(
        DisplayHelper::FunctionId::GetBacklightBrightness,
        static_cast<double>(output_id),
        esp_brookesia::service::helper::Timeout(1000)
    );
}

auto get_backlight_on_off(uint32_t output_id)
{
    using DisplayHelper = esp_brookesia::service::helper::Display;
    return DisplayHelper::call_function_sync<bool>(
        DisplayHelper::FunctionId::GetBacklightOnOff,
        static_cast<double>(output_id),
        esp_brookesia::service::helper::Timeout(1000)
    );
}

int test_ui_observability(InputInjector &input)
{
    struct ScreenCase {
        const char *name;
        speaker_ui_screen_t expected;
    };
    static constexpr std::array<ScreenCase, 18> screen_cases{{
        {"idle", SPEAKER_UI_SCREEN_HOME},
        {"launcher", SPEAKER_UI_SCREEN_LAUNCHER},
        {"timer", SPEAKER_UI_SCREEN_CLOCK},
        {"settings", SPEAKER_UI_SCREEN_SETTINGS},
        {"wlan", SPEAKER_UI_SCREEN_SETTINGS},
        {"sound", SPEAKER_UI_SCREEN_SETTINGS},
        {"display", SPEAKER_UI_SCREEN_SETTINGS},
        {"about", SPEAKER_UI_SCREEN_SETTINGS},
        {"developer", SPEAKER_UI_SCREEN_CRITICAL},
        {"wlan-connect", SPEAKER_UI_SCREEN_CRITICAL},
        {"softap", SPEAKER_UI_SCREEN_CRITICAL},
        {"self-test", SPEAKER_UI_SCREEN_CRITICAL},
        {"restore", SPEAKER_UI_SCREEN_CRITICAL},
        {"ai", SPEAKER_UI_SCREEN_AI},
        {"quick", SPEAKER_UI_SCREEN_QUICK},
        {"2048", SPEAKER_UI_SCREEN_GAME},
        {"music", SPEAKER_UI_SCREEN_MUSIC},
        {"radio", SPEAKER_UI_SCREEN_RADIO},
    }};

    const uint32_t initial_revision = activity_revision();
    for (const auto &screen_case : screen_cases) {
        if (!show(screen_case.name) || active_screen() != screen_case.expected) {
            std::fprintf(stderr, "Typed screen query failed: %s\n", screen_case.name);
            return 94;
        }
        if (activity_revision() != initial_revision) {
            std::fprintf(stderr, "Programmatic screen change counted as human activity\n");
            return 95;
        }
    }

    show("timer");
    input.pump(1100);
    if (activity_revision() != initial_revision) {
        std::fprintf(stderr, "Clock background updates counted as human activity\n");
        return 96;
    }
    if (!active("timer") || !input_ok(input.click(180, 120), input)) return 97;
    if (activity_revision() == initial_revision) {
        std::fprintf(stderr, "Physical input did not update the activity revision\n");
        return 98;
    }

    std::puts("UI idle observability passed");
    return 0;
}

int test_lift_to_wake(InputInjector &input)
{
    using Vector = LiftToWakeDetector::Vector;
    constexpr Vector flat{0, 0, 1};
    constexpr Vector tilted{0.5F, 0, 0.8660254F};
    LiftToWakeDetector detector(25, 200, 3000);
    for (uint32_t now = 0; now <= 1000; now += 50) {
        if (detector.update(now, flat)) return 120;
    }
    // Small alternating vibrations and a brief acceleration spike cannot wake.
    for (uint32_t now = 1050; now <= 1400; now += 50) {
        if (detector.update(now, {now % 100 == 0 ? 0.05F : -0.05F, 0, 1})) return 121;
    }
    if (detector.update(1450, {0, 0, 1.8F}) ||
            detector.update(1500, flat) || detector.update(1550, flat) ||
            detector.update(1600, tilted) || detector.update(1750, tilted) ||
            !detector.update(1800, tilted)) {
        std::fprintf(stderr, "Lift threshold/stable-pose filter failed\n");
        return 122;
    }
    for (uint32_t now = 1850; now <= 4900; now += 50) {
        if (detector.update(now, tilted)) return 123;
    }
    if (detector.update(5000, flat) || !detector.update(5200, flat)) return 124;
    for (uint32_t now = 5250; now <= 8000; now += 50) {
        const Vector pose = (now / 250) % 2 == 0 ? flat : tilted;
        if (detector.update(now, pose)) {
            std::fprintf(stderr, "Repeated movement bypassed lift cooldown\n");
            return 131;
        }
    }
    detector.reset();
    if (detector.update(8050, tilted) || detector.update(8200, tilted)) return 125;

    LiftToWakeDetector wrapped(25, 200, 3000);
    const uint32_t start = UINT32_MAX - 1000;
    for (uint32_t delta = 0; delta <= 800; delta += 50) {
        if (wrapped.update(start + delta, flat)) return 126;
    }
    if (wrapped.update(start + 900, tilted) ||
            !wrapped.update(start + 1100, tilted)) return 127;

    if (!show("display")) return 128;
    input.pump(100);
    int32_t x = 0, y = 0;
    if (!with_ui_lock([&]() { return speaker_ui_get_lift_to_wake_switch_center(&x, &y); }) ||
            x < 0 || x >= 360 || y < 0 || y >= 340 ||
            !with_ui_lock([]() { return speaker_ui_is_lift_to_wake_on(); }) ||
            !input_ok(input.click(x, y), input) ||
            with_ui_lock([]() { return speaker_ui_is_lift_to_wake_on(); })) {
        std::fprintf(stderr, "Lift to wake switch is not visible or does not toggle\n");
        return 129;
    }
    const uint32_t before = activity_revision();
    if (!with_ui_lock([]() { return speaker_ui_set_lift_to_wake_on(true); }) ||
            activity_revision() != before) return 130;
    using StorageHelper = esp_brookesia::service::helper::Storage;
    for (bool enabled : {false, true, false}) {
        auto saved = StorageHelper::save_key_value("lift_test", "lift_enabled", enabled, 1000);
        auto loaded = StorageHelper::get_key_value<bool>("lift_test", "lift_enabled", 1000);
        if (!saved || !loaded || loaded.value() != enabled) {
            std::fprintf(stderr, "StorageService lift-setting round trip failed\n");
            return 132;
        }
    }
    if (!StorageHelper::erase_keys("lift_test", {"lift_enabled"}, 1000)) return 133;
    std::puts("Lift to wake detector, UI and StorageService setting passed");
    return 0;
}

int test_idle_coordinator()
{
    constexpr uint32_t timeout_ms = 100;
    constexpr uint8_t launcher_key = 1;
    constexpr uint8_t settings_key = 2;
    constexpr uint8_t home_key = 3;
    constexpr uint8_t clock_key = 4;
    constexpr uint8_t application_key = 5;

    auto initialize = [](UiIdleCoordinator &coordinator, uint8_t screen_key,
                         UiIdleScreenRole role) {
        return coordinator.update(0, 0, screen_key, role, false);
    };

    for (const auto &[name, key] : std::array<std::pair<const char *, uint8_t>, 2>{{
             {"Launcher", launcher_key}, {"Settings", settings_key}
         }}) {
        UiIdleCoordinator coordinator(timeout_ms);
        if (initialize(coordinator, key, UiIdleScreenRole::Navigation) != UiIdleDecision::Hold ||
                coordinator.update(timeout_ms - 1, 0, key, UiIdleScreenRole::Navigation,
                                   false) !=
                    UiIdleDecision::Hold ||
                coordinator.update(timeout_ms, 0, key, UiIdleScreenRole::Navigation,
                                   false) !=
                    UiIdleDecision::NavigateHome ||
                coordinator.update(timeout_ms + 1, 0, key, UiIdleScreenRole::Navigation,
                                   false) !=
                    UiIdleDecision::Hold) {
            std::fprintf(stderr, "%s timeout did not emit exactly one Home action\n", name);
            return 103;
        }
    }

    UiIdleCoordinator touched(timeout_ms);
    initialize(touched, settings_key, UiIdleScreenRole::Navigation);
    touched.update(timeout_ms - 1, 1, settings_key, UiIdleScreenRole::Navigation,
                   false);
    if (touched.update((2 * timeout_ms) - 2, 1, settings_key, UiIdleScreenRole::Navigation,
                       false) != UiIdleDecision::Hold ||
            touched.update((2 * timeout_ms) - 1, 1, settings_key,
                           UiIdleScreenRole::Navigation, false) !=
                UiIdleDecision::NavigateHome) {
        std::fprintf(stderr, "Human input did not reset the UI timeout\n");
        return 105;
    }

    UiIdleCoordinator background(timeout_ms);
    initialize(background, settings_key, UiIdleScreenRole::Navigation);
    if (background.update(timeout_ms, 0, settings_key, UiIdleScreenRole::Navigation,
                          false) != UiIdleDecision::NavigateHome) {
        std::fprintf(stderr, "Background updates incorrectly reset the UI timeout\n");
        return 106;
    }

    for (bool critical_operation : {false, true}) {
        UiIdleCoordinator critical(timeout_ms);
        const UiIdleScreenRole role = critical_operation ? UiIdleScreenRole::Navigation :
                                          UiIdleScreenRole::Critical;
        initialize(critical, settings_key, role);
        if (critical.update(timeout_ms, 0, settings_key, role, critical_operation) !=
                UiIdleDecision::Hold) {
            std::fprintf(stderr, "Critical screen or operation did not block timeout\n");
            return 107;
        }
    }

    UiIdleCoordinator clock(timeout_ms);
    initialize(clock, clock_key, UiIdleScreenRole::Clock);
    if (clock.update(timeout_ms, 0, clock_key, UiIdleScreenRole::Clock, false) !=
            UiIdleDecision::Hold) {
        std::fprintf(stderr, "Clock unexpectedly emitted a UI navigation action\n");
        return 108;
    }

    UiIdleCoordinator application(timeout_ms);
    initialize(application, application_key, UiIdleScreenRole::Application);
    if (application.update(timeout_ms, 0, application_key,
                           UiIdleScreenRole::Application, false) != UiIdleDecision::Hold) {
        std::fprintf(stderr, "Foreground app unexpectedly emitted a UI navigation action\n");
        return 108;
    }

    UiIdleCoordinator home(timeout_ms);
    initialize(home, home_key, UiIdleScreenRole::Home);
    home.update(timeout_ms + 1, 1, home_key, UiIdleScreenRole::Home, false);
    if (home.update((2 * timeout_ms) + 1, 1, home_key, UiIdleScreenRole::Home,
                    false) !=
            UiIdleDecision::Hold) {
        std::fprintf(stderr, "Home input unexpectedly navigated\n");
        return 109;
    }

    UiIdleCoordinator screen_change(timeout_ms);
    initialize(screen_change, launcher_key, UiIdleScreenRole::Navigation);
    if (screen_change.update(timeout_ms - 1, 0, settings_key,
                             UiIdleScreenRole::Navigation, false) != UiIdleDecision::Hold ||
            screen_change.update((2 * timeout_ms) - 2, 0, settings_key,
                                 UiIdleScreenRole::Navigation, false) != UiIdleDecision::Hold ||
            screen_change.update((2 * timeout_ms) - 1, 0, settings_key,
                                 UiIdleScreenRole::Navigation, false) !=
                UiIdleDecision::NavigateHome) {
        std::fprintf(stderr, "New screen entry did not start a fresh UI timeout\n");
        return 110;
    }

    std::puts("UI idle coordinator policy passed");
    return 0;
}

int test_power_policy()
{
    if (agent_blocks_power_idle({.stopped = true}) ||
            agent_blocks_power_idle({.session_requested = true, .error = true}) ||
            agent_blocks_power_idle({.slept = true}) ||
            agent_blocks_power_idle({}) ||
            !agent_blocks_power_idle({.starting = true}) ||
            !agent_blocks_power_idle({.session_requested = true}) ||
            !agent_blocks_power_idle({.listening = true, .error = true}) ||
            !agent_blocks_power_idle({.thinking = true, .error = true}) ||
            !agent_blocks_power_idle({.speaking = true, .error = true})) {
        std::fprintf(stderr, "Agent power activity classification failed\n");
        return 119;
    }
    constexpr uint32_t dim_timeout_ms = 60;
    constexpr uint32_t hardware_sleep_timeout_ms = 300;

    auto input = [](uint32_t now_ms, uint32_t revision, bool agent_slept = true,
                    bool blocked = false, bool display_ready = true) {
        return PowerPolicyInput{
            .now_ms = now_ms,
            .activity_revision = revision,
            .agent_idle_allowed = agent_slept,
            .blocked = blocked,
            .display_ready = display_ready,
        };
    };

    PowerPolicy basic(dim_timeout_ms, hardware_sleep_timeout_ms, false);
    if (basic.update(input(0, 0, true, false, false)) != PowerPolicyAction::None ||
            basic.state() != PowerPolicyState::Boot ||
            basic.update(input(10, 0)) != PowerPolicyAction::None ||
            basic.state() != PowerPolicyState::Active ||
            basic.update(input(69, 0)) != PowerPolicyAction::None ||
            basic.update(input(70, 0)) != PowerPolicyAction::EnterDim ||
            basic.state() != PowerPolicyState::Dimmed ||
            basic.update(input(370, 0)) != PowerPolicyAction::None ||
            basic.state() != PowerPolicyState::Dimmed) {
        std::fprintf(stderr, "Basic power dim policy or Phase 4 sleep disable failed\n");
        return 111;
    }
    if (basic.update(input(371, 1)) != PowerPolicyAction::ExitDim ||
            basic.state() != PowerPolicyState::Active ||
            basic.update(input(430, 1)) != PowerPolicyAction::None ||
            basic.update(input(431, 1)) != PowerPolicyAction::EnterDim) {
        std::fprintf(stderr, "Physical activity did not restore and restart the dim timer\n");
        return 112;
    }

    PowerPolicy wait_agent(dim_timeout_ms, hardware_sleep_timeout_ms, false);
    wait_agent.update(input(0, 0, false));
    if (wait_agent.update(input(60, 0, false)) != PowerPolicyAction::None ||
            wait_agent.state() != PowerPolicyState::WaitAgentSleep ||
            wait_agent.update(input(120, 0, false)) != PowerPolicyAction::None ||
            wait_agent.update(input(121, 0, true)) != PowerPolicyAction::EnterDim ||
            wait_agent.state() != PowerPolicyState::Dimmed) {
        std::fprintf(stderr, "Agent-active deferral did not enter Dimmed when the agent slept\n");
        return 113;
    }
    if (wait_agent.update(input(122, 0, false)) != PowerPolicyAction::ExitDim ||
            wait_agent.state() != PowerPolicyState::Active) {
        std::fprintf(stderr, "Agent wake did not restore an already dimmed display\n");
        return 114;
    }

    PowerPolicy blocked(dim_timeout_ms, hardware_sleep_timeout_ms, false);
    blocked.update(input(0, 0));
    blocked.update(input(60, 0));
    if (blocked.update(input(61, 0, true, true)) != PowerPolicyAction::ExitDim ||
            blocked.update(input(120, 0, true, true)) != PowerPolicyAction::None ||
            blocked.update(input(179, 0)) != PowerPolicyAction::None ||
            blocked.update(input(180, 0)) != PowerPolicyAction::EnterDim) {
        std::fprintf(stderr, "Power blocker did not restore and restart the dim timer\n");
        return 115;
    }

    PowerPolicy hardware(dim_timeout_ms, hardware_sleep_timeout_ms, true);
    hardware.update(input(1000, 0));
    if (hardware.update(input(1060, 0)) != PowerPolicyAction::EnterDim ||
            hardware.update(input(1359, 0)) != PowerPolicyAction::None ||
            hardware.update(input(1360, 0)) != PowerPolicyAction::EnterHardwareSleep ||
            hardware.state() != PowerPolicyState::HardwareSleep ||
            hardware.update(input(1361, 0, false)) != PowerPolicyAction::WakeHardware ||
            hardware.state() != PowerPolicyState::Waking ||
            hardware.update(input(1362, 0, false)) != PowerPolicyAction::None ||
            hardware.state() != PowerPolicyState::Active) {
        std::fprintf(stderr, "Hardware sleep timer was not measured from Dimmed entry\n");
        return 116;
    }

    PowerPolicy wrapped(dim_timeout_ms, hardware_sleep_timeout_ms, false);
    wrapped.update(input(UINT32_MAX - 20, 0));
    if (wrapped.update(input(38, 0)) != PowerPolicyAction::None ||
            wrapped.update(input(39, 0)) != PowerPolicyAction::EnterDim) {
        std::fprintf(stderr, "Power dim timer did not handle tick wraparound\n");
        return 117;
    }

    PowerPolicy cancel(dim_timeout_ms, hardware_sleep_timeout_ms, true);
    cancel.update(input(0, 0));
    cancel.update(input(60, 0));
    if (cancel.update(input(360, 0, true, true)) != PowerPolicyAction::ExitDim ||
            cancel.state() != PowerPolicyState::Active ||
            cancel.update(input(420, 0)) != PowerPolicyAction::EnterDim ||
            cancel.update(input(719, 0)) != PowerPolicyAction::None ||
            cancel.update(input(720, 0)) != PowerPolicyAction::EnterHardwareSleep ||
            cancel.update(input(721, 1)) != PowerPolicyAction::WakeHardware) {
        std::fprintf(stderr, "Sleep boundary blocker or touch wake failed\n");
        return 118;
    }

    std::puts("Power manager policy passed");
    return 0;
}

int test_settings_pages(InputInjector &input)
{
    struct Case {
        const char *start;
        int y;
        const char *expected;
    };
    static constexpr std::array<Case, 7> cases{{
        {"settings", 126, "wlan"},
        {"settings", 226, "sound"},
        {"settings", 274, "display"},
        {"settings-bottom", 112, "about"},
        {"settings-bottom", 160, "self-test"},
        {"settings-bottom", 210, "developer"},
        {"settings-bottom", 258, "restore"},
    }};

    for (const auto &test_case : cases) {
        show("idle");
        show(test_case.start);
        input.pump(30);
        if (!input_ok(input.click(180, test_case.y), input)) return 1;
        if (!active(test_case.expected)) {
            std::fprintf(stderr, "Settings page navigation failed: %s\n", test_case.expected);
            return 9;
        }
        if (!input_ok(input.click(180, 38), input)) return 1;
        if (!active("settings")) {
            std::fprintf(stderr, "Settings child back navigation failed: %s\n", test_case.expected);
            return 10;
        }
    }

    static constexpr std::array<const char *, 2> nested_cases{{"wlan-connect", "softap"}};
    for (const char *nested_case : nested_cases) {
        show(nested_case);
        input.pump(30);
        if (!input_ok(input.click(180, 38), input)) return 1;
        if (!active("wlan")) {
            std::fprintf(stderr, "Nested WLAN back navigation failed: %s\n", nested_case);
            return 11;
        }
    }
    std::puts("Settings child-page navigation passed");
    return 0;
}

int drag(InputInjector &input, int start_x, int start_y, int end_x, int end_y,
         int step, int pump_per_step, int settle);

int test_wifi_control_state()
{
    WifiControlState state;
    state.init(true);
    state.request(false);
    const auto first = state.snapshot();
    if (!state.pending() || !first.confirmed) return 141;
    if (!state.is_request_current(first.revision, false)) return 155;
    // A newer request survives an older completion and needs its own confirmation.
    state.request(true);
    if (state.is_request_current(first.revision, false)) return 156;
    state.transition_done(first.revision, false, true);
    if (!state.snapshot().requested || state.snapshot().confirmed || !state.pending()) return 142;
    const auto second = state.snapshot();
    state.transition_done(second.revision, true, true);
    if (state.pending() || state.snapshot().dirty) return 143;
    // A failed/timeout transition restores confirmed state, without radio retry.
    state.request(false);
    state.transition_done(state.snapshot().revision, true, false);
    if (!state.snapshot().requested || state.pending()) return 144;
    // An older failure cannot erase the latest user request.
    state.request(false);
    const auto stale = state.snapshot();
    state.request(false);
    state.transition_done(stale.revision, true, false);
    if (state.snapshot().requested || !state.pending()) return 145;
    state.transition_done(state.snapshot().revision, false, true);
    if (!state.snapshot().dirty) return 146;
    for (unsigned attempt = 0; attempt < 3; ++attempt) state.save_done(false, false);
    if (state.pending() || !state.snapshot().dirty || state.snapshot().confirmed) return 147;
    // Same-state requests retry storage, not the already-confirmed radio.
    state.request(false);
    auto retry = state.snapshot();
    if (!state.pending() || retry.requested != retry.confirmed || retry.save_attempts != 0) return 148;
    state.save_done(false, true);
    if (state.pending() || state.snapshot().dirty) return 149;
    // Failed persistence followed by recovery clears dirty without a radio command.
    state.request(true);
    state.transition_done(state.snapshot().revision, true, true);
    state.save_done(true, false);
    if (!state.pending() || !state.snapshot().confirmed) return 150;
    state.save_done(true, true);
    if (state.pending()) return 151;
    for (const char *transient : {"Initing", "Starting", "Stopping", "Deiniting", "Max"}) {
        if (wifi_confirmed_state(transient).has_value()) return 152;
    }
    for (const char *off : {"Idle", "Inited"}) if (wifi_confirmed_state(off) != false) return 153;
    for (const char *on : {"Started", "Connected", "Connecting", "Disconnecting"}) {
        if (wifi_confirmed_state(on) != true) return 154;
    }
    std::puts("WiFi request ordering, confirmation and persistence retries passed");
    return 0;
}

int test_home_scroll_reset(InputInjector &input)
{
    auto scroll_state = [](bool move_to_bottom) {
        auto visit = [&](auto &&self, lv_obj_t *obj) -> int32_t {
            int32_t total = 0;
            if (lv_obj_has_flag(obj, LV_OBJ_FLAG_SCROLLABLE)) {
                if (move_to_bottom) {
                    lv_obj_update_layout(obj);
                    lv_obj_scroll_to_y(obj, lv_obj_get_scroll_y(obj) + lv_obj_get_scroll_bottom(obj), LV_ANIM_OFF);
                }
                total += std::abs(lv_obj_get_scroll_y(obj));
            }
            for (uint32_t i = 0; i < lv_obj_get_child_count(obj); ++i) total += self(self, lv_obj_get_child(obj, i));
            return total;
        };
        return visit(visit, lv_screen_active());
    };
    show("settings-bottom");
    input.pump(30);
    const int32_t parent_scroll = with_ui_lock([]() { return speaker_ui_get_settings_scroll_y(); });
    if (parent_scroll <= 0 || !input_ok(input.click(180, 112), input) || !active("about")) return 131;
    if (with_ui_lock([&]() { return scroll_state(true); }) <= 0) return 132;
    if (!input_ok(input.click(180, 38), input) || !active("settings")) return 133;
    if (with_ui_lock([]() { return speaker_ui_get_settings_scroll_y(); }) != parent_scroll) return 134;
    // Leaving for Launcher does not end the navigation session.
    if (drag(input, 180, 350, 180, 210, -10, 2, 30)) return 1;
    input.pump(30);
    if (!with_ui_lock([]() { return speaker_ui_is_launcher_active(); })) return 135;
    show("settings");
    if (with_ui_lock([]() { return speaker_ui_get_settings_scroll_y(); }) != parent_scroll) return 136;
    show("launcher");
    if (drag(input, 180, 350, 180, 210, -10, 2, 30)) return 1;
    input.pump(30);
    if (!with_ui_lock([]() { return speaker_ui_is_idle_active(); })) return 137;
    for (const char *screen : {"settings", "about"}) {
        show(screen);
        if (with_ui_lock([&]() { return scroll_state(false); }) != 0) return 138;
    }
    // Programmatic Home is the same entry point used by UI timeout.
    for (const char *screen : {"settings", "wlan", "about", "self-test", "developer", "restore", "sound", "display", "softap", "wlan-connect"}) {
        show(screen);
        with_ui_lock([&]() { scroll_state(true); });
    }
    const int brightness = with_ui_lock([]() { return speaker_ui_get_quick_brightness_level(); });
    const int volume = with_ui_lock([]() { return speaker_ui_get_quick_volume_level(); });
    const bool wlan = with_ui_lock([]() { return speaker_ui_is_wlan_on(); });
    show("idle");
    for (const char *screen : {"settings", "wlan", "about", "self-test", "developer", "restore", "sound", "display", "softap", "wlan-connect"}) {
        show(screen);
        if (with_ui_lock([&]() { return scroll_state(false); }) != 0) return 139;
    }
    if (!with_ui_lock([&]() {
        return speaker_ui_launcher_page() == 0 && speaker_ui_get_quick_brightness_level() == brightness &&
            speaker_ui_get_quick_volume_level() == volume && speaker_ui_is_wlan_on() == wlan;
    })) return 140;
    std::puts("Home scroll reset and Back position preservation passed");
    return 0;
}

int self_test_run_callback_count;

void self_test_run_callback(lv_event_t *)
{
    ++self_test_run_callback_count;
}

int test_hardware_test_ui()
{
    if (!show("self-test")) return 1;

    const bool updated = with_ui_lock([]() {
        return speaker_ui_set_self_test_status(
                   SPEAKER_UI_SELF_TEST_DISPLAY, SPEAKER_UI_SELF_TEST_TESTING) &&
               speaker_ui_set_self_test_status(
                   SPEAKER_UI_SELF_TEST_TOUCH, SPEAKER_UI_SELF_TEST_PASS) &&
               speaker_ui_set_self_test_status(
                   SPEAKER_UI_SELF_TEST_SPEAKER, SPEAKER_UI_SELF_TEST_FAIL);
    });
    if (!updated) {
        std::fprintf(stderr, "Could not update hardware self-test status labels\n");
        return 1;
    }

    const bool labels_updated = with_ui_lock([]() {
        auto *screen = lv_screen_active();
        return find_label(screen, "Testing") != nullptr &&
               find_label(screen, "Pass") != nullptr &&
               find_label(screen, "Fail") != nullptr;
    });
    if (!labels_updated) {
        std::fprintf(stderr, "Hardware self-test status labels did not update\n");
        return 2;
    }

    self_test_run_callback_count = 0;
    const bool callback_ran = with_ui_lock([]() {
        if (!speaker_ui_set_self_test_run_callback(self_test_run_callback, nullptr)) return false;
        auto *button = find_clickable_with_label(lv_screen_active(), "Run all tests");
        if (button == nullptr) return false;
        lv_obj_send_event(button, LV_EVENT_CLICKED, nullptr);
        return self_test_run_callback_count == 1;
    });
    if (!callback_ran) {
        std::fprintf(stderr, "Hardware self-test Run all callback did not run\n");
        return 3;
    }

    const bool reset = with_ui_lock([]() {
        return speaker_ui_reset_self_test_statuses() &&
               find_label(lv_screen_active(), "Testing") == nullptr &&
               find_label(lv_screen_active(), "Pass") == nullptr &&
               find_label(lv_screen_active(), "Fail") == nullptr;
    });
    if (!reset) {
        std::fprintf(stderr, "Hardware self-test statuses did not reset\n");
        return 4;
    }

    std::puts("Hardware self-test UI status API and Run all callback passed");
    return 0;
}

int test_settings_bar()
{
    if (!with_ui_lock([]() { return speaker_ui_settings_bar_stays_fixed(); })) {
        std::fprintf(stderr, "Settings bottom bar moved while scrolling\n");
        return 6;
    }
    std::puts("Settings bottom bar remained fixed while scrolling");
    return 0;
}

int test_idle(InputInjector &input)
{
    input.pump(20);
    if (!input_ok(input.press(180, 180), input)) return 1;
    input.pump(120);
    if (!input_ok(input.release(), input)) return 1;
    input.pump(30);

    if (!with_ui_lock([]() { return speaker_ui_is_launcher_active(); })) {
        std::fprintf(stderr, "Black-screen long press failed\n");
        return 5;
    }
    std::puts("Black-screen long press passed");
    return 0;
}

int test_launcher(InputInjector &input)
{
    show("launcher");
    input.pump(20);
    if (!input_ok(input.press(260, 165), input)) return 1;
    input.pump(5);
    if (!input_ok(input.release(), input)) return 1;
    input.pump(20);
    if (!active("settings")) {
        std::fprintf(stderr, "Launcher Settings icon did not open Settings\n");
        return 5;
    }

    show("launcher");
    input.pump(20);
    if (!input_ok(input.press(260, 165), input)) return 1;
    input.pump(5);
    for (int x = 220; x >= 100; x -= 40) {
        if (!input_ok(input.move(x, 165), input)) return 1;
        input.pump(5);
    }
    if (!input_ok(input.move(80, 165), input)) return 1;
    input.pump(5);
    if (!input_ok(input.release(), input)) return 1;
    input.pump(10);

    if (with_ui_lock([]() { return speaker_ui_launcher_page(); }) != 1) {
        std::fprintf(stderr, "Launcher did not reach the 2048 page\n");
        return 4;
    }

    if (!input_ok(input.press(96, 165), input)) return 1;
    input.pump(5);
    if (!input_ok(input.release(), input)) return 1;
    input.pump(20);
    if (!active("2048")) {
        std::fprintf(stderr, "Launcher 2048 icon did not open the game\n");
        return 5;
    }

    std::puts("Two-page launcher and 2048 icon passed");
    return 0;
}

int test_game_2048(InputInjector &input)
{
    game_2048_model_t model{};
    model.cells[0][0] = 2;
    model.cells[0][2] = 2;
    model.cells[0][3] = 2;
    if (!game_2048_model_move(&model, GAME_2048_DIRECTION_LEFT) ||
            model.cells[0][0] != 4 || model.cells[0][1] != 2 ||
            model.cells[0][2] != 0 || model.cells[0][3] != 0 ||
            model.score != 4 || model.best_score != 4) {
        std::fprintf(stderr, "2048 left move or score calculation failed\n");
        return 140;
    }

    game_2048_model_reset(&model);
    model.cells[0][0] = 2;
    model.cells[0][1] = 2;
    model.cells[0][2] = 2;
    model.cells[0][3] = 2;
    if (!game_2048_model_move(&model, GAME_2048_DIRECTION_RIGHT) ||
            model.cells[0][0] != 0 || model.cells[0][1] != 0 ||
            model.cells[0][2] != 4 || model.cells[0][3] != 4 || model.score != 8) {
        std::fprintf(stderr, "2048 right move merged a tile more than once\n");
        return 141;
    }

    game_2048_model_reset(&model);
    model.cells[0][0] = 2;
    model.cells[2][0] = 2;
    model.cells[3][0] = 2;
    if (!game_2048_model_move(&model, GAME_2048_DIRECTION_UP) ||
            model.cells[0][0] != 4 || model.cells[1][0] != 2 || model.score != 4) {
        std::fprintf(stderr, "2048 upward move failed\n");
        return 142;
    }

    game_2048_model_reset(&model);
    model.cells[0][0] = 2;
    model.cells[2][0] = 2;
    model.cells[3][0] = 2;
    if (!game_2048_model_move(&model, GAME_2048_DIRECTION_DOWN) ||
            model.cells[2][0] != 2 || model.cells[3][0] != 4 || model.score != 4) {
        std::fprintf(stderr, "2048 downward move failed\n");
        return 143;
    }

    const uint32_t full_board[4][4] = {
        {2, 4, 2, 4},
        {4, 2, 4, 2},
        {2, 4, 2, 4},
        {4, 2, 4, 2},
    };
    std::memcpy(model.cells, full_board, sizeof(full_board));
    if (!game_2048_model_is_game_over(&model)) {
        std::fprintf(stderr, "2048 failed to detect a full game-over board\n");
        return 144;
    }
    model.cells[0][0] = 0;
    if (game_2048_model_is_game_over(&model)) {
        std::fprintf(stderr, "2048 game-over check missed the top-left empty cell\n");
        return 145;
    }

    if (!show("2048") || !active("2048") || active_screen() != SPEAKER_UI_SCREEN_GAME) {
        std::fprintf(stderr, "2048 screen could not be opened\n");
        return 146;
    }
    input.pump(20);

    if (!input_ok(input.press(180, 5), input)) {
        std::fprintf(stderr, "2048 Quick Settings gesture press failed\n");
        return 1;
    }
    input.pump(5);
    for (int y = 20; y <= 100; y += 20) {
        if (!input_ok(input.move(180, y), input)) return 1;
        input.pump(5);
    }
    if (!input_ok(input.release(), input)) return 1;
    input.pump(30);
    if (!active("quick")) {
        std::fprintf(stderr, "2048 blocked the top-edge Quick Settings gesture\n");
        return 147;
    }
    show("2048");
    input.pump(20);

    game_2048_model_t before = with_ui_lock([]() { return *game_2048_get_model(); });
    if (!input_ok(input.press(260, 200), input)) {
        std::fprintf(stderr, "2048 left swipe press failed\n");
        return 1;
    }
    input.pump(5);
    for (int x = 220; x >= 100; x -= 40) {
        if (!input_ok(input.move(x, 200), input)) return 1;
        input.pump(5);
    }
    if (!input_ok(input.release(), input)) return 1;
    input.pump(50);
    game_2048_model_t after = with_ui_lock([]() { return *game_2048_get_model(); });
    if (std::memcmp(before.cells, after.cells, sizeof(before.cells)) == 0) {
        if (!input_ok(input.press(100, 200), input)) {
            std::fprintf(stderr, "2048 right swipe press failed\n");
            return 1;
        }
        input.pump(5);
        for (int x = 140; x <= 260; x += 40) {
            if (!input_ok(input.move(x, 200), input)) return 1;
            input.pump(5);
        }
        if (!input_ok(input.release(), input)) return 1;
        input.pump(50);
        after = with_ui_lock([]() { return *game_2048_get_model(); });
    }
    if (std::memcmp(before.cells, after.cells, sizeof(before.cells)) == 0) {
        std::fprintf(stderr, "2048 swipe gesture did not move the board\n");
        return 148;
    }

    show("launcher");
    show("2048");
    game_2048_model_t restored = with_ui_lock([]() { return *game_2048_get_model(); });
    if (std::memcmp(after.cells, restored.cells, sizeof(after.cells)) != 0 ||
            after.score != restored.score) {
        std::fprintf(stderr, "2048 board was not preserved while leaving the app\n");
        return 149;
    }

    if (!input_ok(input.click(180, 60), input)) return 1;
    game_2048_model_t restarted = with_ui_lock([]() { return *game_2048_get_model(); });
    int occupied = 0;
    for (const auto &row : restarted.cells) {
        for (uint32_t value : row) occupied += value != 0;
    }
    if (restarted.score != 0 || occupied != 2) {
        std::fprintf(stderr, "2048 New Game did not reset to two tiles\n");
        return 150;
    }

    if (!input_ok(input.press(180, 350), input)) {
        std::fprintf(stderr, "2048 Home gesture press failed\n");
        return 1;
    }
    input.pump(5);
    if (!input_ok(input.move(180, 340), input)) return 1;
    input.pump(5);
    if (!input_ok(input.move(180, 330), input) || !input_ok(input.release(), input)) return 1;
    input.pump(30);
    if (!with_ui_lock([]() { return speaker_ui_is_launcher_active(); })) {
        std::fprintf(stderr, "2048 blocked the bottom-edge Home gesture\n");
        return 151;
    }

    std::puts("2048 model, launcher, gestures and state lifecycle passed");
    return 0;
}

int test_music_ui(InputInjector &input)
{
    if (!show("music") || !active("music") || active_screen() != SPEAKER_UI_SCREEN_MUSIC) {
        std::fprintf(stderr, "Music screen could not be opened\n");
        return 152;
    }
    input.pump(20);

    if (!input_ok(input.click(180, 75), input)) return 1;
    if (!with_ui_lock([]() { return music_ui_is_spectrum_visible(); })) return 182;
    if (!input_ok(input.click(180, 75), input)) return 1;
    if (with_ui_lock([]() { return music_ui_is_spectrum_visible(); })) return 183;

    if (with_ui_lock([]() { return music_ui_is_playing(); })) {
        std::fprintf(stderr, "Music unexpectedly started in the playing state\n");
        return 153;
    }
    if (!input_ok(input.click(180, 257), input)) return 1;
    if (!with_ui_lock([]() { return music_ui_is_playing(); })) {
        std::fprintf(stderr, "Music Play button did not update UI state\n");
        return 154;
    }

    if (!input_ok(input.click(180, 75), input)) return 1;
    input.pump(30);
    if (!music_spectrum_is_enabled()) return 184;
    with_ui_lock([]() { music_ui_set_output_state(60, true); return 0; });
    input.pump(30);
    if (music_spectrum_is_enabled() || !with_ui_lock([]() { return music_ui_is_mute_visible(); })) return 194;
    if (!input_ok(input.click(180, 75), input)) return 1;
    if (with_ui_lock([]() { return music_ui_is_spectrum_visible(); })) return 195;
    if (!with_ui_lock([]() { return music_ui_is_mute_visible(); })) return 196;
    with_ui_lock([]() { music_ui_set_output_state(0, false); return 0; });
    input.pump(30);
    if (!with_ui_lock([]() { return music_ui_is_mute_visible(); })) return 197;
    with_ui_lock([]() { music_ui_set_output_state(60, false); return 0; });
    input.pump(30);
    if (with_ui_lock([]() { return music_ui_is_mute_visible(); })) return 198;
    if (!input_ok(input.click(180, 75), input)) return 1;
    input.pump(30);
    if (!music_spectrum_is_enabled()) return 199;
    if (!input_ok(input.press(180, 5), input)) return 1;
    input.pump(5);
    if (!input_ok(input.move(180, 25), input)) return 1;
    input.pump(20);
    if (music_spectrum_is_enabled()) return 185;
    if (!input_ok(input.release(), input)) return 1;
    input.pump(50);
    if (!show("music")) return 186;
    input.pump(30);
    if (!music_spectrum_is_enabled()) return 187;
    if (!input_ok(input.click(180, 257), input)) return 1;
    input.pump(30);
    if (music_spectrum_is_enabled()) return 188;
    if (!input_ok(input.click(180, 257), input)) return 1;
    input.pump(30);
    if (!music_spectrum_is_enabled()) return 189;
    if (!input_ok(input.click(180, 75), input)) return 1;
    input.pump(20);
    if (music_spectrum_is_enabled()) return 190;

    const size_t first_track = with_ui_lock([]() { return music_ui_get_track_index(); });
    if (!input_ok(input.click(250, 257), input)) return 1;
    if (with_ui_lock([]() { return music_ui_get_track_index(); }) == first_track) {
        std::fprintf(stderr, "Music Next button did not change tracks\n");
        return 155;
    }

    if (!input_ok(input.click(180, 75), input)) return 1;
    input.pump(20);
    if (!music_spectrum_is_enabled()) return 191;
    if (!input_ok(input.click(180, 308), input)) return 1;
    input.pump(20);
    if (music_spectrum_is_enabled()) return 192;
    if (!with_ui_lock([]() { return music_ui_is_playlist_visible(); })) {
        std::fprintf(stderr, "Music Playlist button did not open the track list\n");
        return 156;
    }

    if (!input_ok(input.click(180, 107), input)) return 1;
    if (with_ui_lock([]() { return music_ui_is_playlist_visible(); }) ||
            with_ui_lock([]() { return music_ui_get_track_index(); }) != 0) {
        std::fprintf(stderr, "Music track selection did not return to Now Playing\n");
        return 157;
    }

    if (!input_ok(input.click(180, 308), input)) return 1;
    if (!input_ok(input.press(180, 270), input)) return 1;
    input.pump(5);
    if (!input_ok(input.move(180, 245), input)) return 1;
    input.pump(5);
    if (!input_ok(input.move(180, 220), input) || !input_ok(input.release(), input)) return 1;
    input.pump(120);
    const int32_t playlist_scroll_y = with_ui_lock([]() { return music_ui_get_playlist_scroll_y(); });
    if (playlist_scroll_y <= 0 || (playlist_scroll_y - 28) % 57 != 0) {
        std::fprintf(stderr, "Music Playlist did not settle on a half-row snap point: y=%d\n",
                     static_cast<int>(playlist_scroll_y));
        return 159;
    }

    if (!input_ok(input.press(180, 350), input)) return 1;
    input.pump(5);
    if (!input_ok(input.move(180, 340), input)) return 1;
    input.pump(5);
    if (!input_ok(input.move(180, 330), input) || !input_ok(input.release(), input)) return 1;
    input.pump(30);
    if (!with_ui_lock([]() { return speaker_ui_is_launcher_active(); })) {
        std::fprintf(stderr, "Music blocked the bottom-edge Home gesture\n");
        return 158;
    }

    if (music_spectrum_is_enabled()) return 193;
    std::puts("Music controls, playlist and Home gesture passed");
    return 0;
}

int test_radio_ui(InputInjector &input)
{
    auto status = []() { return with_ui_lock([]() { return radio_playback_status(); }); };
    auto selected = []() { return with_ui_lock([]() { return radio_playback_selected(); }); };
    auto name_text = []() { return with_ui_lock([]() { return std::string(radio_ui_get_name_text()); }); };
    auto status_text = []() { return with_ui_lock([]() { return std::string(radio_ui_get_status_text()); }); };
    auto hint_visible = []() { return with_ui_lock([]() { return radio_ui_is_empty_hint_visible(); }); };
    auto wait_for = [&](const std::function<bool()> &condition) {
        for (int i = 0; i < 200; i++) {
            input.pump(5);
            if (condition()) return true;
        }
        return false;
    };

    if (!show("radio") || !active("radio") || active_screen() != SPEAKER_UI_SCREEN_RADIO) {
        std::fprintf(stderr, "Radio screen could not be opened\n");
        return 200;
    }
    // The stub Wi-Fi reports its state during startup; the radio is told afterwards.
    input.pump(20);
    with_ui_lock([]() { radio_playback_set_network(true); return 0; });
    if (!wait_for([&]() { return name_text() == "Morning News"; }) || status_text() != "Stopped") {
        std::fprintf(stderr, "Radio did not show the first station: '%s' / '%s'\n",
                     name_text().c_str(), status_text().c_str());
        return 201;
    }
    if (status() != RADIO_STOPPED) return 202;

    if (!input_ok(input.click(180, 245), input)) return 1;
    if (!wait_for([&]() { return status() == RADIO_PLAYING && status_text() == "Playing"; })) {
        std::fprintf(stderr, "Radio Play button did not start the station: '%s'\n", status_text().c_str());
        return 203;
    }
    if (!input_ok(input.click(250, 245), input)) return 1;
    if (!wait_for([&]() { return selected() == 1 && status() == RADIO_PLAYING; }) ||
            name_text() != "Vinh Long FM90.2") {
        std::fprintf(stderr, "Radio Next button did not switch stations: '%s'\n", name_text().c_str());
        return 204;
    }
    if (!input_ok(input.click(110, 245), input)) return 1;
    if (!wait_for([&]() { return selected() == 0 && status() == RADIO_PLAYING; })) return 205;

    if (!input_ok(input.click(180, 304), input)) return 1;
    input.pump(20);
    if (!active("radio-list")) {
        std::fprintf(stderr, "Radio Stations button did not open the list\n");
        return 206;
    }
    if (!input_ok(input.click(180, 138), input)) return 1;
    if (!wait_for([&]() { return !active("radio-list") && selected() == 1 && status() == RADIO_PLAYING; })) {
        std::fprintf(stderr, "Radio list selection did not play the station\n");
        return 207;
    }

    // Quick Settings covers Radio without stopping it; leaving the screen stops it.
    if (!show("quick")) return 208;
    input.pump(20);
    if (status() != RADIO_PLAYING) return 209;
    if (!show("radio")) return 210;
    if (!show("launcher") || !wait_for([&]() { return status() == RADIO_STOPPED; })) {
        std::fprintf(stderr, "Leaving Radio did not stop playback\n");
        return 211;
    }
    if (!show("radio")) return 212;
    input.pump(20);
    if (status() != RADIO_STOPPED || selected() != 1) {
        std::fprintf(stderr, "Radio started by itself or lost its station on return\n");
        return 213;
    }

    // Without a station file the screen shows the hint and Retry reads the card again.
    const std::string file = std::getenv("ESP_CHATBOT_RADIO_FILE");
    const std::string hidden = file + ".away";
    if (std::rename(file.c_str(), hidden.c_str()) != 0) return 214;
    if (!show("launcher") || !show("radio") || !wait_for(hint_visible)) {
        std::rename(hidden.c_str(), file.c_str());
        std::fprintf(stderr, "Radio did not show the empty hint without a station file\n");
        return 215;
    }
    if (!input_ok(input.click(180, 212), input)) return 1;
    input.pump(20);
    if (!hint_visible()) {
        std::rename(hidden.c_str(), file.c_str());
        return 216;
    }
    if (std::rename(hidden.c_str(), file.c_str()) != 0) return 217;
    if (!input_ok(input.click(180, 212), input)) return 1;
    if (!wait_for([&]() { return !hint_visible(); }) ||
            with_ui_lock([]() { return radio_playback_count(); }) != 5) {
        std::fprintf(stderr, "Radio Retry did not load the station file\n");
        return 218;
    }

    with_ui_lock([]() { radio_playback_set_network(false); return 0; });
    if (!input_ok(input.click(180, 245), input)) return 1;
    if (!wait_for([&]() { return status_text() == "No network"; })) {
        std::fprintf(stderr, "Radio did not report the missing network\n");
        return 219;
    }
    with_ui_lock([]() { radio_playback_set_network(true); return 0; });
    std::puts("Radio controls, station list, leave and retry passed");
    return 0;
}

int test_music_playback(InputInjector &input)
{
    using AudioPlaybackHelper = esp_brookesia::service::helper::AudioPlayback;
    std::mutex events_mutex;
    std::vector<std::string> events;
    auto connection = AudioPlaybackHelper::subscribe_event(
        AudioPlaybackHelper::EventId::PlayStateChanged,
        [&](const std::string &, const std::string &state) {
            std::lock_guard<std::mutex> lock(events_mutex);
            events.push_back(state);
        });
    auto count = [&](const char *name) {
        std::lock_guard<std::mutex> lock(events_mutex);
        return static_cast<int>(std::count(events.begin(), events.end(), std::string(name)));
    };
    auto last_event = [&]() {
        std::lock_guard<std::mutex> lock(events_mutex);
        return events.empty() ? std::string() : events.back();
    };
    auto wait_state = [&](music_playback_state_t state, size_t index) {
        for (int i = 0; i < 200; i++) {
            input.pump(5);
            music_playback_info_t info;
            with_ui_lock([&]() { music_playback_get_info(&info); return 0; });
            if (info.state == state && info.index == index) return true;
        }
        return false;
    };

    if (!show("music") || !active("music")) return 160;
    input.pump(20);

    if (!input_ok(input.click(180, 257), input)) return 1;
    if (!wait_state(MUSIC_PLAYBACK_PLAYING, 0) || count("Playing") != 1) {
        std::fprintf(stderr, "Play did not start audio on track 0\n");
        return 161;
    }
    if (!input_ok(input.click(250, 257), input)) return 1;
    if (!wait_state(MUSIC_PLAYBACK_PLAYING, 1) || count("Playing") != 2 || count("Idle") < 1) {
        std::fprintf(stderr, "Next did not stop track 0 and start track 1\n");
        return 162;
    }
    if (!input_ok(input.click(180, 257), input)) return 1;
    if (!wait_state(MUSIC_PLAYBACK_PAUSED, 1) || last_event() != "Paused") {
        std::fprintf(stderr, "Pause did not pause the audio\n");
        return 163;
    }
    if (!input_ok(input.click(180, 257), input)) return 1;
    if (!wait_state(MUSIC_PLAYBACK_PLAYING, 1) || last_event() != "Playing") {
        std::fprintf(stderr, "Resume did not resume the audio\n");
        return 164;
    }
    if (!input_ok(input.click(180, 308), input) || !input_ok(input.click(180, 107), input)) return 1;
    if (!wait_state(MUSIC_PLAYBACK_PLAYING, 0) || count("Playing") != 4) {
        std::fprintf(stderr, "Playlist selection did not play track 0\n");
        return 165;
    }
    if (!show("quick")) return 166;
    input.pump(30);
    if (!wait_state(MUSIC_PLAYBACK_PLAYING, 0)) return 167;
    if (!show("launcher") || !wait_state(MUSIC_PLAYBACK_STOPPED, 0)) return 168;
    input.pump(100);
    if (!show("music")) return 169;
    input.pump(30);
    music_playback_info_t after_return;
    with_ui_lock([&]() { music_playback_get_info(&after_return); return 0; });
    if (after_return.state != MUSIC_PLAYBACK_STOPPED) return 170;
    std::puts("Music playback stops on app exit; Quick overlay preserves playback; reentry stays stopped");
    return 0;
}

int test_music_autonext(InputInjector &input)
{
    using AudioPlaybackHelper = esp_brookesia::service::helper::AudioPlayback;
    auto info_now = [&]() {
        music_playback_info_t info;
        with_ui_lock([&]() { music_playback_get_info(&info); return 0; });
        return info;
    };
    auto wait_state = [&](music_playback_state_t state, size_t index, int steps = 200) {
        for (int i = 0; i < steps; i++) {
            input.pump(5);
            const music_playback_info_t info = info_now();
            if (info.state == state && info.index == index) return true;
        }
        return false;
    };
    // Same effect as a track finishing: the service goes Idle without a Music stop.
    auto finish_track = [&]() {
        input.pump(260);
        const auto result = AudioPlaybackHelper::call_function_sync(
            AudioPlaybackHelper::FunctionId::Stop, esp_brookesia::service::helper::Timeout(500));
        return static_cast<bool>(result);
    };
    // Stays in `state` on `index` for about 600 ms (nothing started by itself).
    auto stays = [&](music_playback_state_t state, size_t index) {
        for (int i = 0; i < 30; i++) {
            input.pump(4);
            const music_playback_info_t info = info_now();
            if (info.state != state || info.index != index) return false;
        }
        return true;
    };
    const size_t total = with_ui_lock([]() { return music_data_count(); });
    if (total < 2) {
        std::fprintf(stderr, "Auto-next needs at least two tracks\n");
        return 170;
    }

    if (!show("music") || !active("music")) return 171;
    input.pump(20);
    if (!input_ok(input.click(180, 257), input)) return 1;
    if (!wait_state(MUSIC_PLAYBACK_PLAYING, 0)) return 172;

    // Progress runs with Player time, holds on Pause, continues on Resume.
    input.pump(240);
    const music_playback_info_t running = info_now();
    if (running.elapsed_ms < 700) {
        std::fprintf(stderr, "Player time did not advance: %u ms\n", running.elapsed_ms);
        return 173;
    }
    if (!input_ok(input.click(180, 257), input) || !wait_state(MUSIC_PLAYBACK_PAUSED, 0)) return 174;
    const music_playback_info_t paused = info_now();
    const int32_t paused_progress = with_ui_lock([]() { return music_ui_get_progress(); });
    input.pump(150);
    if (info_now().elapsed_ms != paused.elapsed_ms ||
            with_ui_lock([]() { return music_ui_get_progress(); }) != paused_progress) {
        std::fprintf(stderr, "Progress moved while paused\n");
        return 175;
    }
    if (!input_ok(input.click(180, 257), input) || !wait_state(MUSIC_PLAYBACK_PLAYING, 0)) return 176;
    input.pump(120);
    if (info_now().elapsed_ms <= paused.elapsed_ms) {
        std::fprintf(stderr, "Progress did not continue after Resume\n");
        return 177;
    }

    // A new track resets the time.
    if (!input_ok(input.click(250, 257), input) || !wait_state(MUSIC_PLAYBACK_PLAYING, 1)) return 178;
    if (info_now().elapsed_ms > 500) {
        std::fprintf(stderr, "Elapsed time was not reset by the track change\n");
        return 179;
    }

    // Ended -> next track; Now Playing follows the Player.
    if (!finish_track() || !wait_state(MUSIC_PLAYBACK_PLAYING, total > 2 ? 2 : 0)) {
        std::fprintf(stderr, "Ended did not start the next track\n");
        return 180;
    }
    input.pump(10);
    if (with_ui_lock([]() { return music_ui_get_track_index(); }) != info_now().index) {
        std::fprintf(stderr, "Now Playing did not follow the auto-next track\n");
        return 181;
    }

    // User stop never advances.
    with_ui_lock([]() { music_playback_stop(); return 0; });
    if (!wait_state(MUSIC_PLAYBACK_STOPPED, info_now().index) || !stays(MUSIC_PLAYBACK_STOPPED, info_now().index)) {
        std::fprintf(stderr, "Stop advanced to another track\n");
        return 182;
    }

    // Last track, Repeat off: stay Ended on the last track.
    const size_t last = total - 1;
    with_ui_lock([&]() { music_playback_play(last); return 0; });
    if (!wait_state(MUSIC_PLAYBACK_PLAYING, last)) return 183;
    if (!finish_track() || !wait_state(MUSIC_PLAYBACK_ENDED, last) || !stays(MUSIC_PLAYBACK_ENDED, last)) {
        std::fprintf(stderr, "End of list with Repeat off did not stay Ended\n");
        return 184;
    }

    // Repeat on: the end of the list wraps to the first track.
    if (!input_ok(input.click(61, 257), input)) return 1;
    with_ui_lock([&]() { music_playback_play(last); return 0; });
    if (!wait_state(MUSIC_PLAYBACK_PLAYING, last)) return 185;
    if (!finish_track() || !wait_state(MUSIC_PLAYBACK_PLAYING, 0)) {
        std::fprintf(stderr, "Repeat did not wrap to the first track\n");
        return 186;
    }
    // Repeat on, but every track ends right after it starts: stop after 3 hops.
    auto stop_now = [&]() {
        return static_cast<bool>(AudioPlaybackHelper::call_function_sync(
            AudioPlaybackHelper::FunctionId::Stop, esp_brookesia::service::helper::Timeout(500)));
    };
    with_ui_lock([]() { music_playback_play(0); return 0; });
    if (!wait_state(MUSIC_PLAYBACK_PLAYING, 0)) return 187;
    for (size_t hop = 1; hop <= 2; hop++) {
        if (!stop_now() || !wait_state(MUSIC_PLAYBACK_PLAYING, hop)) {
            std::fprintf(stderr, "Quick end %zu did not advance\n", hop);
            return 188;
        }
    }
    if (!stop_now() || !wait_state(MUSIC_PLAYBACK_ENDED, 2) || !stays(MUSIC_PLAYBACK_ENDED, 2)) {
        std::fprintf(stderr, "Failing tracks were chained without limit\n");
        return 189;
    }
    // A metadata refresh while the Player is in Error keeps the error text.
    with_ui_lock([]() {
        music_playback_play(3);
        music_playback_test_report_open_failure();
        return 0;
    });
    if (!wait_state(MUSIC_PLAYBACK_ERROR, 3, 600)) {
        std::fprintf(stderr, "Open failure did not end in Error\n");
        return 192;
    }
    input.pump(30);
    auto artist = [&]() { return std::string(with_ui_lock([]() { return std::string(music_ui_get_artist_text()); })); };
    const std::string error_text = "Can't play this file";
    if (artist() != error_text) {
        std::fprintf(stderr, "Error text missing: '%s'\n", artist().c_str());
        return 193;
    }
    with_ui_lock([]() { music_ui_refresh_track(); return 0; });
    input.pump(30);
    if (artist() != error_text) {
        std::fprintf(stderr, "Metadata refresh hid the error\n");
        return 194;
    }
    // Another track plays: the artist line comes back.
    with_ui_lock([]() { music_playback_play(0); return 0; });
    if (!wait_state(MUSIC_PLAYBACK_PLAYING, 0)) return 195;
    input.pump(30);
    music_data_track_t first;
    with_ui_lock([&]() { return music_data_get(0, &first); });
    const std::string expected = first.state == MUSIC_DATA_READY ? first.artist : "";
    if (artist() == error_text || artist() != expected) {
        std::fprintf(stderr, "Artist not restored: '%s'\n", artist().c_str());
        return 196;
    }
    std::puts("Music progress, auto-next and repeat passed");
    return 0;
}

int test_home(InputInjector &input)
{
    show("launcher");
    input.pump(20);
    if (!input_ok(input.press(180, 350), input)) return 1;
    input.pump(5);
    if (!input_ok(input.move(180, 340), input)) return 1;
    input.pump(12);

    int32_t bar_center = 0;
    int32_t bar_width = 0;
    bool geometry_ok = with_ui_lock([&]() {
        return speaker_ui_get_active_home_bar_geometry(&bar_center, &bar_width);
    });
    if (!geometry_ok || bar_center != 180 || bar_width < 53 || bar_width > 55) {
        std::fprintf(stderr,
                     "Bottom bar did not shrink symmetrically at half travel: center=%d width=%d\n",
                     static_cast<int>(bar_center), static_cast<int>(bar_width));
        return 7;
    }

    if (!input_ok(input.move(180, 330), input)) return 1;
    input.pump(12);
    geometry_ok = with_ui_lock([&]() {
        return speaker_ui_get_active_home_bar_geometry(&bar_center, &bar_width);
    });
    if (!geometry_ok || bar_center != 180 || bar_width > 6) {
        std::fprintf(stderr,
                     "Bottom bar did not converge on its center: center=%d width=%d\n",
                     static_cast<int>(bar_center), static_cast<int>(bar_width));
        return 8;
    }

    if (!input_ok(input.release(), input)) return 1;
    input.pump(30);
    if (!with_ui_lock([]() { return speaker_ui_is_idle_active(); })) {
        std::fprintf(stderr, "Bottom-edge upward black-screen gesture failed\n");
        return 3;
    }
    std::puts("Bottom-edge upward black-screen gesture passed");
    return 0;
}

int test_settings_no_scroll(InputInjector &input)
{
    show("settings");
    input.pump(20);
    int32_t scroll_before = with_ui_lock([]() { return speaker_ui_get_settings_scroll_y(); });

    if (!input_ok(input.press(180, 355), input)) return 1;
    input.pump(5);
    for (int y = 350; y >= 260; y -= 10) {
        if (!input_ok(input.move(180, y), input)) return 1;
        input.pump(5);
    }
    int32_t scroll_during = with_ui_lock([]() { return speaker_ui_get_settings_scroll_y(); });
    if (!input_ok(input.release(), input)) return 1;
    input.pump(20);

    if (scroll_during != scroll_before) {
        std::fprintf(stderr,
                     "Settings list scrolled during a bottom-edge Home gesture: before=%d during=%d\n",
                     static_cast<int>(scroll_before), static_cast<int>(scroll_during));
        return 10;
    }
    std::puts("Settings list stayed put during a bottom-edge Home gesture");
    return 0;
}

int drag(InputInjector &input, int start_x, int start_y, int end_x, int end_y,
         int step, int pump_per_step, int settle)
{
    if (!input_ok(input.press(start_x, start_y), input)) return 1;
    input.pump(5);
    if (step > 0) {
        for (int y = start_y; y <= end_y; y += step) {
            if (!input_ok(input.move(end_x, y), input)) return 1;
            input.pump(pump_per_step);
        }
    } else {
        for (int y = start_y; y >= end_y; y += step) {
            if (!input_ok(input.move(end_x, y), input)) return 1;
            input.pump(pump_per_step);
        }
    }
    if (!input_ok(input.release(), input)) return 1;
    input.pump(settle);
    return 0;
}

int test_quick_status_freeze(InputInjector &input)
{
    std::function<lv_obj_t *(lv_obj_t *, const char *)> find_label = [&](lv_obj_t *obj, const char *text) -> lv_obj_t * {
        if(lv_obj_check_type(obj, &lv_label_class) && std::strcmp(lv_label_get_text(obj), text) == 0) return obj;
        for(uint32_t i = 0; i < lv_obj_get_child_count(obj); ++i) {
            if(auto *found = find_label(lv_obj_get_child(obj, i), text)) return found;
        }
        return nullptr;
    };
    lv_obj_t *panel = with_ui_lock([&]() {
        auto *obj = find_label(lv_layer_top(), "  SRAM:");
        while(obj && lv_obj_get_parent(obj) != lv_layer_top()) obj = lv_obj_get_parent(obj);
        return obj;
    });
    if(!panel) return 71;
    auto content = [&]() {
        return with_ui_lock([&]() {
            std::string result;
            std::function<void(lv_obj_t *)> walk = [&](lv_obj_t *obj) {
                if(lv_obj_check_type(obj, &lv_label_class)) result += std::string("L:") + lv_label_get_text(obj);
                if(lv_obj_check_type(obj, &lv_image_class)) result += "I:" + std::to_string(reinterpret_cast<uintptr_t>(lv_image_get_src(obj)));
                if(lv_obj_check_type(obj, &lv_bar_class)) result += "B:" + std::to_string(lv_bar_get_value(obj));
                result += "S:" + std::to_string(reinterpret_cast<uintptr_t>(lv_obj_get_style_bg_image_src(obj, LV_PART_MAIN)));
                result += lv_obj_has_state(obj, LV_STATE_CHECKED) ? ":checked" : ":unchecked";
                if(obj != panel) result += lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN) ? ":hidden" : ":visible";
                for(uint32_t i = 0; i < lv_obj_get_child_count(obj); ++i) walk(lv_obj_get_child(obj, i));
            };
            walk(panel);
            return result;
        });
    };
    if(!show("launcher")) return 72;
    input.pump(20);
    with_ui_lock([]() {
        speaker_ui_set_battery_state(false, 55);
        speaker_ui_set_cpu_usage(0);
        speaker_ui_set_quick_volume_level(0);
        speaker_ui_set_quick_brightness_level(0);
        speaker_ui_set_wlan_enabled(true);
        speaker_ui_set_wifi_connected(true);
        return 0;
    });
    if(!input_ok(input.press(180, 5), input)) { std::fprintf(stderr, "freeze: opening press failed\n"); return 1; }
    input.pump(5);
    for(int y = 20; y <= 180; y += 10) {
        if(!input_ok(input.move(180, y), input)) { std::fprintf(stderr, "freeze: opening move %d failed\n", y); return 1; }
        input.pump(5);
    }
    if(!with_ui_lock([]() { return speaker_ui_is_quick_transitioning(); })) return 73;
    const std::string frozen = content();
    with_ui_lock([]() {
        speaker_ui_set_cpu_usage(100);
        speaker_ui_set_cpu_usage(37);
        speaker_ui_set_battery_state(true, 19);
        speaker_ui_set_battery_state(false, 22);
        speaker_ui_set_quick_volume_level(2);
        speaker_ui_set_quick_brightness_level(2);
        speaker_ui_set_wlan_enabled(false);
        speaker_ui_set_wifi_connected(false);
        return 0;
    });
    input.pump(250); // Hold long enough for the periodic status timers to run.
    if(content() != frozen) { std::fprintf(stderr, "Quick content changed while dragging\n"); return 74; }
    if(!input_ok(input.release(), input)) return 1;
    input.pump(1);
    if(!with_ui_lock([]() { return speaker_ui_is_quick_transitioning(); }) || content() != frozen) return 75;
    input.pump(50);
    if(with_ui_lock([]() { return speaker_ui_is_quick_transitioning(); })) return 76;
    if(!with_ui_lock([&]() { return find_label(panel, "22%") != nullptr; }) || content() == frozen) return 77;
    if(!with_ui_lock([&]() { return find_label(panel, "37%") != nullptr; })) return 81;
    // Navigation that cancels a drag must not leave status updates frozen.
    if(!input_ok(input.press(180, 355), input)) { std::fprintf(stderr, "freeze: closing press failed\n"); return 1; }
    input.pump(5);
    if(!with_ui_lock([]() { return speaker_ui_is_quick_transitioning(); })) return 78;
    if(!show("settings")) return 79;
    if(with_ui_lock([]() { return speaker_ui_is_quick_transitioning(); })) return 80;
    if(!input_ok(input.release(), input)) return 1;
    input.pump(30);
    return 0;
}

int test_quick_gesture(InputInjector &input)
{
    show("launcher");
    input.pump(20);
    if (int result = drag(input, 180, 5, 180, 260, 15, 5, 30); result != 0) return result;
    if (!active("quick")) {
        std::fprintf(stderr, "Top-edge drag past the threshold did not open Quick Settings\n");
        return 11;
    }

    show("launcher");
    input.pump(20);
    if (!input_ok(input.press(180, 5), input)) return 1;
    input.pump(5);
    if (!input_ok(input.move(180, 40), input)) return 1;
    input.pump(5);
    if (!input_ok(input.release(), input)) return 1;
    input.pump(30);
    if (active("quick") || !with_ui_lock([]() { return speaker_ui_is_launcher_active(); })) {
        std::fprintf(stderr,
                     "A short top-edge drag under the threshold should cancel, not open Quick Settings\n");
        return 12;
    }

    show("settings");
    input.pump(20);
    if (int result = drag(input, 180, 5, 180, 260, 15, 5, 30); result != 0) return result;
    if (!active("quick")) {
        std::fprintf(stderr, "Top-edge drag from a non-launcher screen did not open Quick Settings\n");
        return 13;
    }

    if(int result = test_quick_status_freeze(input); result != 0) return result;
    std::puts("Quick Settings top-edge drag gesture passed");
    return 0;
}

int test_quick_close_gesture(InputInjector &input)
{
    show("quick");
    input.pump(20);
    if (!active("quick")) {
        std::fprintf(stderr, "Quick Settings did not open for the close-gesture test setup\n");
        return 14;
    }

    if (int result = drag(input, 180, 355, 180, 320, -10, 5, 30); result != 0) return result;
    if (!active("quick")) {
        std::fprintf(stderr,
                     "A short bottom-edge drag on Quick Settings should spring back open, not close\n");
        return 15;
    }

    if (int result = drag(input, 180, 355, 180, 200, -15, 5, 30); result != 0) return result;
    if (active("quick")) {
        std::fprintf(stderr,
                     "A bottom-edge drag past the close threshold should close Quick Settings\n");
        return 16;
    }

    std::puts("Quick Settings bottom-edge drag-to-close gesture passed");
    return 0;
}

int test_wlan_toggle(InputInjector &input)
{
    show("wlan");
    input.pump(1100);

    bool initial_ok = with_ui_lock([]() {
        return speaker_ui_is_wlan_on() &&
               speaker_ui_is_wlan_section_visible("connected") &&
               speaker_ui_is_wlan_section_visible("available") &&
               speaker_ui_is_wlan_section_visible("softap");
    });
    if (!initial_ok) {
        std::fprintf(stderr, "WLAN should start on with all sections visible once settled\n");
        return 17;
    }

    int32_t x = 0;
    int32_t y = 0;
    if (!with_ui_lock([&]() { return speaker_ui_get_wlan_switch_center(&x, &y); })) {
        std::fprintf(stderr, "Could not locate the WLAN switch\n");
        return 18;
    }
    if (!input_ok(input.click(x, y), input)) return 1;

    bool disabled_ok = with_ui_lock([]() {
        return !speaker_ui_is_wlan_on() &&
               !speaker_ui_is_wlan_section_visible("connected") &&
               !speaker_ui_is_wlan_section_visible("available") &&
               !speaker_ui_is_wlan_section_visible("softap");
    });
    if (!disabled_ok) {
        std::fprintf(stderr, "Turning the WLAN switch off should hide all three WLAN sections\n");
        return 19;
    }

    show("quick");
    input.pump(20);
    if (with_ui_lock([]() { return speaker_ui_is_quick_wifi_on(); })) {
        std::fprintf(stderr, "Quick Settings Wi-Fi button should turn off in sync with the WLAN switch\n");
        return 20;
    }
    if (with_ui_lock([]() { speaker_ui_set_wifi_connected(true); return speaker_ui_get_quick_wifi_status(); }) != 0) return 41;
    if (!with_ui_lock([&]() { return speaker_ui_get_quick_wifi_button_center(&x, &y); })) {
        std::fprintf(stderr, "Could not locate the Quick Settings Wi-Fi button\n");
        return 21;
    }
    if (!input_ok(input.click(x, y), input)) return 1;
    bool enabled = with_ui_lock([]() {
        return speaker_ui_is_wlan_on() && speaker_ui_is_quick_wifi_on();
    });
    if (!enabled) {
        std::fprintf(stderr, "Clicking the Quick Settings Wi-Fi button should turn WLAN back on\n");
        return 22;
    }
    if (with_ui_lock([]() { return speaker_ui_get_quick_wifi_status(); }) != 1) return 42;
    if (with_ui_lock([]() { speaker_ui_set_wifi_connected(true); return speaker_ui_get_quick_wifi_status(); }) != 2) return 43;
    if (!with_ui_lock([]() { return speaker_ui_is_quick_wifi_on(); })) return 44;
    if (with_ui_lock([]() { speaker_ui_set_wifi_connected(false); return speaker_ui_get_quick_wifi_status(); }) != 1) return 45;

    show("wlan");
    input.pump(1100);
    bool restored = with_ui_lock([]() {
        return speaker_ui_is_wlan_section_visible("connected") &&
               speaker_ui_is_wlan_section_visible("available") &&
               speaker_ui_is_wlan_section_visible("softap");
    });
    if (!restored) {
        std::fprintf(stderr,
                     "Turning WLAN back on from Quick Settings should restore all three WLAN sections once settled\n");
        return 23;
    }

    std::puts("WLAN on/off toggle sync passed");
    return 0;
}

int test_wlan_keyboard(InputInjector &input)
{
    show("wlan");
    input.pump(20);
    if (with_ui_lock([]() { return speaker_ui_is_wlan_keyboard_visible(); })) {
        std::fprintf(stderr, "The WLAN keyboard should stay hidden outside the password screen\n");
        return 24;
    }

    show("wlan-connect");
    input.pump(20);
    bool keyboard_open = with_ui_lock([]() {
        return speaker_ui_is_screen_active("wlan-connect") &&
               speaker_ui_is_wlan_keyboard_visible() && speaker_ui_wlan_keyboard_bound();
    });
    if (!keyboard_open) {
        std::fprintf(stderr,
                     "Opening the WLAN password screen should show a keyboard bound to the password field\n");
        return 25;
    }

    if (!with_ui_lock([]() { return keyboard_layout_tweaks_are_active(); })) {
        std::fprintf(stderr,
                     "Number/special keyboard layouts do not match the requested key set\n");
        return 94;
    }

    with_ui_lock([]() {
        speaker_ui_set_wlan_password("short");
        speaker_ui_confirm_wlan_password();
    });
    input.pump(20);
    bool short_rejected = with_ui_lock([]() {
        return speaker_ui_is_screen_active("wlan-connect") && speaker_ui_is_wlan_keyboard_visible();
    });
    if (!short_rejected) {
        std::fprintf(stderr, "A password under 8 characters should not confirm\n");
        return 26;
    }

    // Pressing the field keeps the typed text and brings the keyboard back.
    const bool text_kept = with_ui_lock([]() {
        speaker_ui_set_wlan_password("partial");
        speaker_ui_press_wlan_password();
        return std::strcmp(speaker_ui_get_wlan_password(), "partial") == 0 &&
               speaker_ui_is_wlan_keyboard_visible() && speaker_ui_wlan_keyboard_bound();
    });
    if (!text_kept) {
        std::fprintf(stderr, "Pressing the password field should keep the typed text\n");
        return 97;
    }

    with_ui_lock([]() {
        speaker_ui_set_wlan_password("longenoughpassword");
        speaker_ui_confirm_wlan_password();
    });
    input.pump(20);
    bool long_accepted = with_ui_lock([]() {
        return speaker_ui_is_screen_active("wlan") && !speaker_ui_is_wlan_keyboard_visible();
    });
    if (!long_accepted) {
        std::fprintf(stderr, "A password of 8+ characters should confirm and hide the keyboard\n");
        return 27;
    }

    std::puts("WLAN password keyboard passed");
    return 0;
}

int test_quick_buttons(InputInjector &input)
{
    using StorageHelper = esp_brookesia::service::helper::Storage;
    auto previous = StorageHelper::get_key_value<bool>("wifi_ui", "enabled", 1000);
    for (bool enabled : {false, true, false}) {
        if (!wifi_preferences::save_enabled(enabled) || wifi_preferences::load_enabled() != enabled) {
            std::fprintf(stderr, "WLAN preference persistence failed\n");
            return 46;
        }
        with_ui_lock([&]() { speaker_ui_set_wlan_enabled(wifi_preferences::load_enabled()); });
        if (with_ui_lock([]() { return speaker_ui_is_wlan_on(); }) != enabled ||
            with_ui_lock([]() { return speaker_ui_is_quick_wifi_on(); }) != enabled) return 47;
    }
    if (previous) {
        if (!wifi_preferences::save_enabled(previous.value())) return 48;
    } else {
        if (!StorageHelper::erase_keys("wifi_ui", {"enabled"}, 1000)) return 49;
        if (!wifi_preferences::load_enabled()) return 50;
    }
    show("quick");
    input.pump(20);
    bool initial_levels = with_ui_lock([]() {
        return speaker_ui_get_quick_volume_level() == -1 &&
               speaker_ui_get_quick_brightness_level() == 0;
    });
    if (!initial_levels) {
        std::fprintf(stderr, "Volume/Brightness should start at MUTE/LEVEL_1\n");
        return 28;
    }

    int32_t x = 0;
    int32_t y = 0;
    if (!with_ui_lock([&]() { return speaker_ui_get_quick_volume_button_center(&x, &y); })) {
        std::fprintf(stderr, "Could not locate the Quick Settings Volume button\n");
        return 29;
    }
    static constexpr std::array<int, 4> expect_volume{{0, 1, 2, -1}};
    for (size_t i = 0; i < expect_volume.size(); ++i) {
        if (!input_ok(input.click(x, y), input)) return 1;
        int actual = with_ui_lock([]() { return speaker_ui_get_quick_volume_level(); });
        if (actual != expect_volume[i]) {
            std::fprintf(stderr, "Volume level after click %zu expected %d, got %d\n",
                         i, expect_volume[i], actual);
            return 30;
        }
    }

    if (!with_ui_lock([&]() { return speaker_ui_get_quick_brightness_button_center(&x, &y); })) {
        std::fprintf(stderr, "Could not locate the Quick Settings Brightness button\n");
        return 31;
    }
    static constexpr std::array<int, 3> expect_brightness{{1, 2, 0}};
    for (size_t i = 0; i < expect_brightness.size(); ++i) {
        if (!input_ok(input.click(x, y), input)) return 1;
        int actual = with_ui_lock([]() { return speaker_ui_get_quick_brightness_level(); });
        if (actual != expect_brightness[i]) {
            std::fprintf(stderr, "Brightness level after click %zu expected %d, got %d\n",
                         i, expect_brightness[i], actual);
            return 32;
        }
    }

    if (!with_ui_lock([&]() { return speaker_ui_get_quick_volume_button_center(&x, &y); })) {
        std::fprintf(stderr, "Could not locate the Quick Settings Volume button\n");
        return 33;
    }
    const int volume_before_hold = with_ui_lock([]() { return speaker_ui_get_quick_volume_level(); });
    if (!input_ok(input.press(x, y), input)) return 1;
    input.pump(120);
    if (!input_ok(input.release(), input)) return 1;
    input.pump(20);
    if (!active("sound") || active("quick")) {
        std::fprintf(stderr,
                     "Long-pressing Volume should close Quick Settings and open Settings > Sound\n");
        return 34;
    }

    show("quick");
    input.pump(20);
    if (!with_ui_lock([&]() { return speaker_ui_get_quick_brightness_button_center(&x, &y); })) {
        std::fprintf(stderr, "Could not locate the Quick Settings Brightness button\n");
        return 35;
    }
    if (!input_ok(input.press(x, y), input)) return 1;
    input.pump(120);
    if (!input_ok(input.release(), input)) return 1;
    input.pump(20);
    if (!active("display") || active("quick")) {
        std::fprintf(stderr,
                     "Long-pressing Brightness should close Quick Settings and open Settings > Display\n");
        return 36;
    }

    if (with_ui_lock([]() { return speaker_ui_get_quick_volume_level(); }) != volume_before_hold) return 37;
    if (with_ui_lock([]() { return speaker_ui_get_quick_brightness_level(); }) != expect_brightness[sizeof(expect_brightness) / sizeof(expect_brightness[0]) - 1]) return 38;
    for (bool enabled : {false, true}) {
        show("quick");
        input.pump(20);
        if (!with_ui_lock([&]() { return speaker_ui_get_quick_wifi_button_center(&x, &y); })) return 39;
        if (with_ui_lock([]() { return speaker_ui_is_quick_wifi_on(); }) != enabled) {
            if (!input_ok(input.click(x, y), input)) return 1;
            input.pump(20);
        }
        if (!input_ok(input.press(x, y), input)) return 1;
        input.pump(120);
        if (!input_ok(input.release(), input)) return 1;
        input.pump(20);
        if (!active("wlan") || active("quick") ||
            with_ui_lock([]() { return speaker_ui_is_wlan_on(); }) != enabled ||
            with_ui_lock([]() { return speaker_ui_is_quick_wifi_on(); }) != enabled) return 40;
    }
    std::puts("Quick Settings short-click and long-press passed");
    return 0;
}

int test_brightness_simulation(InputInjector &input, uint32_t output_id)
{
    using DisplayHelper = esp_brookesia::service::helper::Display;
    auto initial_result = get_backlight_brightness(output_id);
    if (!initial_result) {
        std::fprintf(stderr, "Could not read initial simulated brightness: %s\n",
                     initial_result.error().c_str());
        return 37;
    }
    const double initial_brightness = initial_result.value();
    esp_brookesia::lib_utils::FunctionGuard restore_brightness([=]() {
        (void)DisplayHelper::call_function_sync(
            DisplayHelper::FunctionId::SetBacklightBrightness,
            static_cast<double>(output_id), initial_brightness,
            esp_brookesia::service::helper::Timeout(1000)
        );
    });

    show("quick");
    input.pump(20);
    int32_t x = 0;
    int32_t y = 0;
    if (!with_ui_lock([&]() { return speaker_ui_get_quick_brightness_button_center(&x, &y); })) {
        std::fprintf(stderr, "Could not locate the Quick Settings Brightness button\n");
        return 38;
    }
    if (!input_ok(input.click(x, y), input)) return 1;
    input.pump(20);

    auto quick_result = get_backlight_brightness(output_id);
    if (!quick_result || static_cast<int>(quick_result.value()) != 70) {
        std::fprintf(stderr, "Quick Settings brightness expected 70%%, got %.0f%%\n",
                     quick_result ? quick_result.value() : -1.0);
        return 39;
    }

    show("display");
    input.pump(20);
    lv_area_t slider_area{};
    bool found_slider = with_ui_lock([&]() {
        lv_obj_update_layout(lv_screen_active());
        auto *slider = find_first_slider(lv_screen_active());
        if (slider == nullptr) return false;
        lv_obj_get_coords(slider, &slider_area);
        return true;
    });
    if (!found_slider) {
        std::fprintf(stderr, "Could not locate the Settings > Display brightness slider\n");
        return 40;
    }

    const int32_t slider_y = (slider_area.y1 + slider_area.y2) / 2;
    const int32_t target_x = slider_area.x1 + (slider_area.x2 - slider_area.x1) / 4;
    if (!input_ok(input.click(target_x, slider_y), input)) return 1;
    input.pump(20);

    const int slider_value = with_ui_lock([]() {
        auto *slider = find_first_slider(lv_screen_active());
        return slider == nullptr ? -1 : static_cast<int>(lv_slider_get_value(slider));
    });
    auto slider_result = get_backlight_brightness(output_id);
    if (slider_value < 0 || !slider_result ||
            static_cast<int>(slider_result.value()) != slider_value) {
        std::fprintf(stderr, "Display slider expected simulated brightness %d%%, got %.0f%%\n",
                     slider_value, slider_result ? slider_result.value() : -1.0);
        return 41;
    }

    std::printf("Brightness simulation passed: Quick Settings=70%%, Display slider=%d%%\n",
                slider_value);
    return 0;
}

int test_volume_simulation(InputInjector &input)
{
    using AudioPlaybackHelper = esp_brookesia::service::helper::AudioPlayback;
    constexpr auto timeout = esp_brookesia::service::helper::Timeout(1000);

    auto initial_volume_result = AudioPlaybackHelper::call_function_sync<double>(
        AudioPlaybackHelper::FunctionId::GetVolume, timeout
    );
    auto initial_mute_result = AudioPlaybackHelper::call_function_sync<bool>(
        AudioPlaybackHelper::FunctionId::GetMute, timeout
    );
    if (!initial_volume_result || !initial_mute_result) {
        std::fprintf(stderr, "Could not read initial simulated audio state\n");
        return 42;
    }
    const double initial_volume = initial_volume_result.value();
    const bool initial_mute = initial_mute_result.value();
    esp_brookesia::lib_utils::FunctionGuard restore_audio([=]() {
        (void)AudioPlaybackHelper::call_function_sync(
            AudioPlaybackHelper::FunctionId::SetVolume, initial_volume, timeout
        );
        (void)AudioPlaybackHelper::call_function_sync(
            AudioPlaybackHelper::FunctionId::SetMute, initial_mute, timeout
        );
    });

    show("quick");
    input.pump(40);
    const int initial_level = with_ui_lock([]() {
        return speaker_ui_get_quick_volume_level();
    });
    int32_t x = 0;
    int32_t y = 0;
    if (!with_ui_lock([&]() { return speaker_ui_get_quick_volume_button_center(&x, &y); })) {
        std::fprintf(stderr, "Could not locate the Quick Settings Volume button\n");
        return 43;
    }
    if (!input_ok(input.click(x, y), input)) return 1;
    input.pump(30);

    const int expected_level = initial_level == 2 ? -1 : initial_level + 1;
    const int actual_level = with_ui_lock([]() {
        return speaker_ui_get_quick_volume_level();
    });
    auto quick_volume_result = AudioPlaybackHelper::call_function_sync<double>(
        AudioPlaybackHelper::FunctionId::GetVolume, timeout
    );
    auto quick_mute_result = AudioPlaybackHelper::call_function_sync<bool>(
        AudioPlaybackHelper::FunctionId::GetMute, timeout
    );
    static constexpr std::array<int, 3> quick_volume{{30, 60, 90}};
    const bool quick_state_ok = actual_level == expected_level && quick_volume_result &&
        quick_mute_result && (expected_level == -1
            ? quick_mute_result.value()
            : !quick_mute_result.value() &&
              static_cast<int>(quick_volume_result.value()) == quick_volume[expected_level]);
    if (!quick_state_ok) {
        std::fprintf(stderr,
                     "Quick volume simulation mismatch: level=%d volume=%.0f mute=%d\n",
                     actual_level, quick_volume_result ? quick_volume_result.value() : -1.0,
                     quick_mute_result ? static_cast<int>(quick_mute_result.value()) : -1);
        return 44;
    }

    show("sound");
    input.pump(40);
    lv_area_t slider_area{};
    bool found_slider = with_ui_lock([&]() {
        lv_obj_update_layout(lv_screen_active());
        auto *slider = find_first_slider(lv_screen_active());
        if (slider == nullptr) return false;
        lv_obj_get_coords(slider, &slider_area);
        return true;
    });
    if (!found_slider) {
        std::fprintf(stderr, "Could not locate the Settings > Sound volume slider\n");
        return 45;
    }

    const int32_t slider_y = (slider_area.y1 + slider_area.y2) / 2;
    const int32_t target_x = slider_area.x1 + (slider_area.x2 - slider_area.x1) / 4;
    if (!input_ok(input.click(target_x, slider_y), input)) return 1;
    input.pump(30);

    const int slider_value = with_ui_lock([]() {
        auto *slider = find_first_slider(lv_screen_active());
        return slider == nullptr ? -1 : static_cast<int>(lv_slider_get_value(slider));
    });
    auto slider_volume_result = AudioPlaybackHelper::call_function_sync<double>(
        AudioPlaybackHelper::FunctionId::GetVolume, timeout
    );
    auto slider_mute_result = AudioPlaybackHelper::call_function_sync<bool>(
        AudioPlaybackHelper::FunctionId::GetMute, timeout
    );
    if (slider_value < 0 || !slider_volume_result || !slider_mute_result ||
            static_cast<int>(slider_volume_result.value()) != slider_value ||
            slider_mute_result.value() != (slider_value == 0)) {
        std::fprintf(stderr, "Sound slider expected volume %d%%, got %.0f%% mute=%d\n",
                     slider_value, slider_volume_result ? slider_volume_result.value() : -1.0,
                     slider_mute_result ? static_cast<int>(slider_mute_result.value()) : -1);
        return 46;
    }

    std::printf("Volume simulation passed: Quick Settings level=%d, Sound slider=%d%%\n",
                expected_level, slider_value);
    return 0;
}

bool run_audio_playback_controls(const std::string &url, bool real_backend)
{
    using AudioPlaybackHelper = esp_brookesia::service::helper::AudioPlayback;
    constexpr auto timeout = esp_brookesia::service::helper::Timeout(3000);

    auto play_result = AudioPlaybackHelper::call_function_sync(
        AudioPlaybackHelper::FunctionId::Play, url, timeout
    );
    if (!play_result) {
        std::fprintf(stderr, "Audio Play failed: %s\n", play_result.error().c_str());
        return false;
    }
    if (real_backend) std::this_thread::sleep_for(std::chrono::milliseconds(250));

    auto pause_result = AudioPlaybackHelper::call_function_sync(
        AudioPlaybackHelper::FunctionId::Pause, timeout
    );
    if (!pause_result) {
        std::fprintf(stderr, "Audio Pause failed: %s\n", pause_result.error().c_str());
        return false;
    }
    if (real_backend) std::this_thread::sleep_for(std::chrono::milliseconds(100));

    auto resume_result = AudioPlaybackHelper::call_function_sync(
        AudioPlaybackHelper::FunctionId::Resume, timeout
    );
    if (!resume_result) {
        std::fprintf(stderr, "Audio Resume failed: %s\n", resume_result.error().c_str());
        return false;
    }
    if (real_backend) std::this_thread::sleep_for(std::chrono::milliseconds(250));

    auto stop_result = AudioPlaybackHelper::call_function_sync(
        AudioPlaybackHelper::FunctionId::Stop, timeout
    );
    if (!stop_result) {
        std::fprintf(stderr, "Audio Stop failed: %s\n", stop_result.error().c_str());
        return false;
    }
    return true;
}

auto acquire_audio_recorder()
{
    return esp_brookesia::hal::acquire_interface<
        esp_brookesia::hal::audio::CodecRecorderIface
    >(esp_brookesia::hal::AudioLinuxDevice::RECORDER_IFACE_NAME);
}

int test_audio_stub()
{
    if (HOST_SIM_MEDIA_BACKEND_FFMPEG_PORTAUDIO_ENABLED) {
        std::fprintf(stderr, "Stub audio self-test is unavailable with the real media backend\n");
        return 71;
    }
    if (!run_audio_playback_controls("file:///deterministic-stub.wav", false)) return 72;

    auto recorder = acquire_audio_recorder();
    if (!recorder || !recorder->open()) {
        std::fprintf(stderr, "Could not open deterministic microphone stub\n");
        return 73;
    }
    esp_brookesia::lib_utils::FunctionGuard close_recorder([&recorder]() {
        recorder->close();
    });
    std::array<uint8_t, 640> samples{};
    if (!recorder->read_data(samples.data(), samples.size()) ||
        !std::all_of(samples.begin(), samples.end(), [](uint8_t value) {
            return value == 0x5A;
        })) {
        std::fprintf(stderr, "Microphone stub did not return its deterministic sample pattern\n");
        return 74;
    }
    std::puts("Deterministic audio passed: play/pause/resume/stop + microphone samples");
    return 0;
}

void write_u16_le(std::ofstream &stream, uint16_t value)
{
    const std::array<char, 2> bytes{{
        static_cast<char>(value & 0xFFU),
        static_cast<char>((value >> 8U) & 0xFFU),
    }};
    stream.write(bytes.data(), bytes.size());
}

void write_u32_le(std::ofstream &stream, uint32_t value)
{
    write_u16_le(stream, static_cast<uint16_t>(value & 0xFFFFU));
    write_u16_le(stream, static_cast<uint16_t>((value >> 16U) & 0xFFFFU));
}

bool write_audio_test_tone(const char *path)
{
    constexpr uint32_t sample_rate = 16000;
    constexpr uint32_t duration_seconds = 3;
    constexpr uint32_t sample_count = sample_rate * duration_seconds;
    constexpr uint32_t data_size = sample_count * sizeof(int16_t);
    constexpr double pi = 3.14159265358979323846;

    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    if (!stream) return false;
    stream.write("RIFF", 4);
    write_u32_le(stream, 36U + data_size);
    stream.write("WAVEfmt ", 8);
    write_u32_le(stream, 16);
    write_u16_le(stream, 1);
    write_u16_le(stream, 1);
    write_u32_le(stream, sample_rate);
    write_u32_le(stream, sample_rate * sizeof(int16_t));
    write_u16_le(stream, sizeof(int16_t));
    write_u16_le(stream, 16);
    stream.write("data", 4);
    write_u32_le(stream, data_size);
    for (uint32_t index = 0; index < sample_count; ++index) {
        const double phase = 2.0 * pi * 440.0 * static_cast<double>(index) /
            static_cast<double>(sample_rate);
        const auto sample = static_cast<int16_t>(std::sin(phase) * 5000.0);
        write_u16_le(stream, static_cast<uint16_t>(sample));
    }
    return stream.good();
}

int test_audio_real()
{
    if (!HOST_SIM_MEDIA_BACKEND_FFMPEG_PORTAUDIO_ENABLED) {
        std::fprintf(stderr,
                     "Real audio backend is not resolved; configure "
                     "HOST_SIM_MEDIA_BACKEND=ffmpeg_portaudio\n");
        return 75;
    }
    constexpr const char *tone_path = "/tmp/esp_chatbot_host_audio_test.wav";
    if (!write_audio_test_tone(tone_path)) {
        std::fprintf(stderr, "Could not create the temporary audio test tone\n");
        return 76;
    }
    esp_brookesia::lib_utils::FunctionGuard remove_tone([tone_path]() {
        std::remove(tone_path);
    });
    if (!run_audio_playback_controls(tone_path, true)) return 77;

    auto recorder = acquire_audio_recorder();
    if (!recorder || !recorder->open()) {
        std::fprintf(stderr, "Could not open the host's default microphone\n");
        return 78;
    }
    esp_brookesia::lib_utils::FunctionGuard close_recorder([&recorder]() {
        recorder->close();
    });
    const auto &info = recorder->get_info();
    const size_t bytes_per_frame = info.channels * sizeof(int16_t);
    const size_t frame_count = std::max<size_t>(1, info.sample_rate / 5U);
    std::vector<uint8_t> samples(frame_count * bytes_per_frame);
    if (!recorder->read_data(samples.data(), samples.size())) {
        std::fprintf(stderr, "Could not capture samples from the host's default microphone\n");
        return 79;
    }
    std::printf("Real audio passed: playback controls + %zu microphone bytes (%u Hz, %u ch)\n",
                samples.size(), info.sample_rate, info.channels);
    return 0;
}

int test_power_simulation(InputInjector &input)
{
    using BatteryIface = esp_brookesia::hal::power::BatteryIface;
    auto battery = esp_brookesia::hal::acquire_interface<BatteryIface>(
        esp_brookesia::hal::PowerLinuxDevice::BATTERY_IFACE_NAME
    );
    BatteryIface::State state;
    if (!battery || !battery->get_state(state) || !state.is_present ||
            !state.percentage.has_value() || state.percentage.value() != 67 ||
            state.power_source != BatteryIface::PowerSource::External ||
            state.charge_state != BatteryIface::ChargeState::ConstantCurrent) {
        std::fprintf(stderr, "Deterministic battery stub did not report 67%% charging\n");
        return 53;
    }

    show("quick");
    input.pump(40);
    const bool ui_matches = with_ui_lock([]() {
        auto *label = find_label(lv_layer_top(), "67%");
        if (label == nullptr) return false;
        auto *parent = lv_obj_get_parent(label);
        if (parent == nullptr || lv_obj_get_child_count(parent) < 3) return false;
        auto *icon = lv_obj_get_child(parent, 1);
        return icon != nullptr && lv_obj_check_type(icon, &lv_image_class) &&
               !lv_obj_has_flag(icon, LV_OBJ_FLAG_HIDDEN);
    });
    if (!ui_matches) {
        std::fprintf(stderr, "Quick Settings did not show the 67%% charging stub state\n");
        return 54;
    }

    std::puts("Power simulation passed: battery=67%, source=external, charging=yes");
    return 0;
}

int test_wifi_mock(InputInjector &input, WifiAdapter &wifi)
{
    show("wlan");
    input.pump(20);
    int32_t switch_x = 0;
    int32_t switch_y = 0;
    if (!with_ui_lock([&]() {
            return speaker_ui_get_wlan_switch_center(&switch_x, &switch_y);
        }) || !input_ok(input.click(switch_x, switch_y), input)) {
        std::fprintf(stderr, "Could not toggle WLAN off through the original UI\n");
        return 55;
    }
    input.pump(20);
    if (wifi.enabled()) {
        std::fprintf(stderr, "WLAN off did not stop the mock backend\n");
        return 56;
    }
    if (!input_ok(input.click(switch_x, switch_y), input)) return 1;
    input.pump(20);
    if (!wifi.enabled()) {
        std::fprintf(stderr, "WLAN on did not start the mock backend\n");
        return 57;
    }

    const bool lifecycle_ok = with_ui_lock([&]() {
        return wifi.set_enabled(false) && !wifi.enabled() && !wifi.connected() &&
               wifi.set_enabled(true) && wifi.enabled() && wifi.scan();
    });
    if (!lifecycle_ok) {
        std::fprintf(stderr, "Wi-Fi mock lifecycle or scan failed\n");
        return 58;
    }

    const auto &aps = wifi.scan_results();
    const bool scan_ok = aps.size() == 3 && aps[0].ssid == "ESP-Lab" && aps[0].is_locked &&
                         aps[1].ssid == "NTT_Office" && aps[1].is_locked &&
                         aps[2].ssid == "Guest" && !aps[2].is_locked;
    if (!scan_ok) {
        std::fprintf(stderr, "Wi-Fi mock scan did not return locked/open deterministic APs\n");
        return 59;
    }

    if (!with_ui_lock([&]() { return wifi.disconnect(); })) {
        std::fprintf(stderr, "Wi-Fi mock could not leave the restored profile before testing AP selection\n");
        return 60;
    }

    show("wlan");
    input.pump(10);
    const bool selected_wrong = with_ui_lock([]() {
        auto *row = find_clickable_with_label(lv_screen_active(), "ESP-Lab");
        if (row == nullptr) return false;
        lv_obj_send_event(row, LV_EVENT_CLICKED, nullptr);
        return true;
    });
    input.pump(20);
    const bool password_screen_active = active("wlan-connect");
    bool password_set = false;
    bool password_confirmed = false;
    with_ui_lock([&]() {
        password_set = speaker_ui_set_wlan_password("wrong-password");
        password_confirmed = speaker_ui_confirm_wlan_password();
    });
    if (!selected_wrong || !password_screen_active || !password_set || !password_confirmed) {
        std::fprintf(stderr,
                     "Could not submit a password through the original WLAN UI: selected=%d screen=%d set=%d confirm=%d\n",
                     static_cast<int>(selected_wrong), static_cast<int>(password_screen_active),
                     static_cast<int>(password_set), static_cast<int>(password_confirmed));
        return 61;
    }
    input.pump(20);
    if (wifi.last_result() != WifiAdapter::ConnectionResult::AuthenticationFailed ||
            wifi.connected()) {
        std::fprintf(stderr, "Wi-Fi mock accepted an incorrect UI password\n");
        return 62;
    }

    const bool selected_correct = with_ui_lock([]() {
        auto *row = find_clickable_with_label(lv_screen_active(), "ESP-Lab");
        if (row == nullptr) return false;
        lv_obj_send_event(row, LV_EVENT_CLICKED, nullptr);
        return true;
    });
    input.pump(20);
    if (!selected_correct || !active("wlan-connect") || !with_ui_lock([]() {
            return speaker_ui_set_wlan_password("esp123456") &&
                   speaker_ui_confirm_wlan_password();
        })) return 63;
    input.pump(20);

    if (wifi.last_result() != WifiAdapter::ConnectionResult::Connected || !wifi.connected()) {
        std::fprintf(stderr, "Wi-Fi mock failed a correct locked-AP connection\n");
        return 64;
    }
    if (!with_ui_lock([&]() { return wifi.disconnect(); }) || wifi.connected()) {
        std::fprintf(stderr, "Wi-Fi mock disconnect failed\n");
        return 65;
    }

    const bool guest_selected = with_ui_lock([]() {
        auto *row = find_clickable_with_label(lv_screen_active(), "Guest");
        if (row == nullptr) return false;
        lv_obj_send_event(row, LV_EVENT_CLICKED, nullptr);
        return true;
    });
    input.pump(80);
    if (!guest_selected || wifi.last_result() != WifiAdapter::ConnectionResult::Connected ||
            !wifi.connected() || !active("wlan") ||
            !with_ui_lock([&]() { return wifi.disconnect(); })) {
        std::fprintf(stderr,
                     "Wi-Fi mock open-AP UI connection failed: selected=%d result=%d connected=%d wlan=%d\n",
                     static_cast<int>(guest_selected), static_cast<int>(wifi.last_result()),
                     static_cast<int>(wifi.connected()), static_cast<int>(active("wlan")));
        return 66;
    }

    auto timeout = with_ui_lock([&]() {
        return wifi.connect("NTT_Office", "ntt123456");
    });
    auto retry = with_ui_lock([&]() { return wifi.retry(); });
    if (timeout != WifiAdapter::ConnectionResult::TimedOut ||
            retry != WifiAdapter::ConnectionResult::Connected || !wifi.connected()) {
        std::fprintf(stderr, "Wi-Fi mock timeout/retry scenario failed\n");
        return 67;
    }

    show("softap");
    input.pump(20);
    if (!wifi.soft_ap_started()) {
        std::fprintf(stderr, "Opening the original SoftAP screen did not start the mock AP\n");
        return 68;
    }
    show("wlan");
    input.pump(20);
    if (wifi.soft_ap_started()) {
        std::fprintf(stderr, "Leaving the original SoftAP screen did not stop the mock AP\n");
        return 69;
    }

    with_ui_lock([&]() { return wifi.set_enabled(true); });
    std::puts("Wi-Fi mock passed: on/off, scan, auth, connect/disconnect, timeout/retry, SoftAP");
    return 0;
}

int test_wifi_real_readonly(InputInjector &input, WifiAdapter &wifi)
{
    if (!wifi.real_backend_enabled()) {
        std::fprintf(stderr, "Real Wi-Fi self-test requires a resolved NetworkManager backend\n");
        return 71;
    }
    if (!wifi.enabled()) {
        std::fprintf(stderr, "NetworkManager Wi-Fi backend did not start\n");
        return 72;
    }
    if (wifi.scan_results().empty()) {
        std::fprintf(stderr, "NetworkManager scan returned no access points\n");
        return 73;
    }
    show("wlan");
    input.pump(40);
    const bool scan_is_bound_to_original_ui = with_ui_lock([&]() {
        const size_t visible_count = std::min<size_t>(wifi.scan_results().size(), 3);
        for (size_t index = 0; index < visible_count; ++index) {
            if (find_label(lv_screen_active(), wifi.scan_results()[index].ssid) == nullptr) {
                return false;
            }
        }
        return true;
    });
    if (!scan_is_bound_to_original_ui) {
        std::fprintf(stderr, "NetworkManager scan results were not bound to the original WLAN rows\n");
        return 74;
    }
    std::printf(
        "NetworkManager read-only check passed: access_points=%zu connected=%s\n",
        wifi.scan_results().size(), wifi.connected() ? "yes" : "no"
    );
    return 0;
}

int test_persistence_write(InputInjector &input, uint32_t output_id)
{
    using AudioPlaybackHelper = esp_brookesia::service::helper::AudioPlayback;
    using DisplayHelper = esp_brookesia::service::helper::Display;
    using StorageHelper = esp_brookesia::service::helper::Storage;
    constexpr auto timeout = esp_brookesia::service::helper::Timeout(2000);

    auto brightness_result = DisplayHelper::call_function_sync(
        DisplayHelper::FunctionId::SetBacklightBrightness,
        static_cast<double>(output_id), 37.0, timeout
    );
    auto volume_result = AudioPlaybackHelper::call_function_sync(
        AudioPlaybackHelper::FunctionId::SetVolume, 42.0, timeout
    );
    auto mute_result = AudioPlaybackHelper::call_function_sync(
        AudioPlaybackHelper::FunctionId::SetMute, true, timeout
    );
    auto ui_result = host_sim::PersistenceAdapter::save_ui_state({
        .wlan_enabled = false,
        .ai_profile = 1,
    });
    const auto probe_path = host_sim::PersistenceAdapter::sandbox_file_path(
        "/littlefs", "p4_3_probe.txt"
    );
    auto file_result = StorageHelper::fs_write_text(probe_path, "simulator sandbox", 2000);
    input.pump(100);

    if (!brightness_result || !volume_result || !mute_result || !ui_result || !file_result) {
        std::fprintf(stderr,
                     "Could not write persistence fixture: brightness=%s volume=%s mute=%s ui=%s file=%s\n",
                     brightness_result ? "ok" : brightness_result.error().c_str(),
                     volume_result ? "ok" : volume_result.error().c_str(),
                     mute_result ? "ok" : mute_result.error().c_str(),
                     ui_result ? "ok" : ui_result.error().c_str(),
                     file_result ? "ok" : file_result.error().c_str());
        return 47;
    }
    std::puts("Persistence fixture written");
    return 0;
}

int test_persistence_read(uint32_t output_id)
{
    using AudioPlaybackHelper = esp_brookesia::service::helper::AudioPlayback;
    using StorageHelper = esp_brookesia::service::helper::Storage;
    constexpr auto timeout = esp_brookesia::service::helper::Timeout(2000);

    auto brightness_result = get_backlight_brightness(output_id);
    auto volume_result = AudioPlaybackHelper::call_function_sync<double>(
        AudioPlaybackHelper::FunctionId::GetVolume, timeout
    );
    auto mute_result = AudioPlaybackHelper::call_function_sync<bool>(
        AudioPlaybackHelper::FunctionId::GetMute, timeout
    );
    auto ui_result = host_sim::PersistenceAdapter::load_ui_state();
    const auto probe_path = host_sim::PersistenceAdapter::sandbox_file_path(
        "/littlefs", "p4_3_probe.txt"
    );
    auto file_result = StorageHelper::fs_read_text(probe_path, 2000);

    if (!brightness_result || static_cast<int>(brightness_result.value()) != 37 ||
            !volume_result || static_cast<int>(volume_result.value()) != 42 ||
            !mute_result || !mute_result.value() || !ui_result ||
            ui_result->wlan_enabled || ui_result->ai_profile != 1 ||
            !file_result || file_result.value() != "simulator sandbox") {
        std::fprintf(stderr,
                     "Persistence read mismatch: brightness=%.0f volume=%.0f mute=%d wlan=%d profile=%d file=%s\n",
                     brightness_result ? brightness_result.value() : -1.0,
                     volume_result ? volume_result.value() : -1.0,
                     mute_result ? static_cast<int>(mute_result.value()) : -1,
                     ui_result ? static_cast<int>(ui_result->wlan_enabled) : -1,
                     ui_result ? ui_result->ai_profile : -1,
                     file_result ? file_result->c_str() : file_result.error().c_str());
        return 48;
    }
    std::puts("Cross-process persistence passed");
    return 0;
}

bool simulator_defaults_are_loaded(uint32_t output_id)
{
    using AudioPlaybackHelper = esp_brookesia::service::helper::AudioPlayback;
    using StorageHelper = esp_brookesia::service::helper::Storage;
    constexpr auto timeout = esp_brookesia::service::helper::Timeout(2000);

    auto brightness_result = get_backlight_brightness(output_id);
    auto backlight_on_result = get_backlight_on_off(output_id);
    auto volume_result = AudioPlaybackHelper::call_function_sync<double>(
        AudioPlaybackHelper::FunctionId::GetVolume, timeout
    );
    auto mute_result = AudioPlaybackHelper::call_function_sync<bool>(
        AudioPlaybackHelper::FunctionId::GetMute, timeout
    );
    auto ui_result = host_sim::PersistenceAdapter::load_ui_state();
    auto host_entries = StorageHelper::kv_list(
        host_sim::PersistenceAdapter::storage_namespace(), 2000
    );
    const auto probe_path = host_sim::PersistenceAdapter::sandbox_file_path(
        "/littlefs", "p4_3_probe.txt"
    );
    auto file_result = StorageHelper::fs_stat(probe_path, 2000);

    return brightness_result && static_cast<int>(brightness_result.value()) == 90 &&
           backlight_on_result && backlight_on_result.value() &&
           volume_result && static_cast<int>(volume_result.value()) == 75 &&
           mute_result && !mute_result.value() && ui_result &&
           ui_result->wlan_enabled && ui_result->ai_profile == 0 &&
           host_entries && host_entries->empty() && file_result && !file_result->exists;
}

int test_factory_reset(InputInjector &input, uint32_t output_id)
{
    const bool restored_ui_state = with_ui_lock([]() {
        return !speaker_ui_is_wlan_on() && ui_ScreenAIProfileTabviewTabView != nullptr &&
               lv_tabview_get_tab_active(ui_ScreenAIProfileTabviewTabView) == 1;
    });
    if (!restored_ui_state) {
        std::fprintf(stderr, "Persisted WLAN/AI Profile state was not applied to the UI\n");
        return 49;
    }

    show("restore");
    input.pump(20);
    if (!input_ok(input.click(180, 216), input)) return 1;
    input.pump(100);

    const bool reset_ui_state = with_ui_lock([]() {
        return speaker_ui_is_wlan_on() && ui_ScreenAIProfileTabviewTabView != nullptr &&
               lv_tabview_get_tab_active(ui_ScreenAIProfileTabviewTabView) == 0;
    });
    if (!reset_ui_state || !simulator_defaults_are_loaded(output_id)) {
        std::fprintf(stderr, "Factory Reset did not restore the isolated simulator defaults\n");
        return 50;
    }

    show("idle");
    input.pump(20);
    if (!input_ok(input.press(180, 180), input)) return 1;
    input.pump(120);
    if (!input_ok(input.release(), input)) return 1;
    input.pump(30);
    if (!with_ui_lock([]() { return speaker_ui_is_launcher_active(); })) {
        std::fprintf(stderr, "Launcher long-press stopped working after Factory Reset\n");
        return 51;
    }
    std::puts("Factory Reset sandbox passed");
    return 0;
}

int test_persistence_defaults(uint32_t output_id)
{
    if (!simulator_defaults_are_loaded(output_id)) {
        std::fprintf(stderr, "Factory Reset defaults did not survive the next process\n");
        return 52;
    }
    std::puts("Post-reset cross-process defaults passed");
    return 0;
}

int test_clock_weather(InputInjector &input, WeatherAdapter &weather_adapter)
{
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    if (now <= 0 || localtime_r(&now, &local) == nullptr || local.tm_year < 120) {
        std::fprintf(stderr, "Host system time is unavailable or invalid\n");
        return 80;
    }

    weather_data_t weather{};
    weather_client_get(&weather);
    if (std::string_view(weather.city) != "Ho Chi Minh City" ||
        weather.current_temp != 34 || weather_adapter.state() != WeatherAdapter::State::Mock) {
        std::fprintf(stderr, "Default weather provider is not the deterministic mock\n");
        return 81;
    }
    show("timer");
    input.pump(30);
    if (!with_ui_lock([]() {
            return find_label(lv_screen_active(), "Ho Chi Minh City") != nullptr;
        })) {
        std::fprintf(stderr, "Mock weather did not bind to the unchanged Clock UI\n");
        return 82;
    }

    weather_adapter.mark_offline_for_test("deterministic offline test");
    weather_client_get(&weather);
    if (weather_adapter.state() != WeatherAdapter::State::Offline ||
        std::string_view(weather.city) != "Weather Offline") {
        std::fprintf(stderr, "Weather offline state was not exposed\n");
        return 83;
    }

    static constexpr std::string_view forecast_fixture = R"json({
      "city":{"name":"Test City","timezone":0,"sunrise":1704088800,"sunset":1704132000},
      "list":[
        {"dt":1704067200,"main":{"temp":27.4,"temp_min":25.2,"temp_max":29.6},"weather":[{"id":801,"description":"few clouds","icon":"02d"}],"wind":{"speed":3.5,"deg":225}},
        {"dt":1704196800,"main":{"temp":28,"temp_min":24,"temp_max":31},"weather":[{"id":800,"description":"clear sky","icon":"01d"}]},
        {"dt":1704283200,"main":{"temp":26,"temp_min":23,"temp_max":30},"weather":[{"id":500,"description":"light rain","icon":"10d"}]},
        {"dt":1704369600,"main":{"temp":25,"temp_min":22,"temp_max":29},"weather":[{"id":200,"description":"thunderstorm","icon":"11d"}]},
        {"dt":1704456000,"main":{"temp":24,"temp_min":21,"temp_max":28},"weather":[{"id":741,"description":"fog","icon":"50d"}]}
      ]
    })json";
    if (!weather_adapter.apply_forecast_payload_for_test(std::string(forecast_fixture))) {
        std::fprintf(stderr, "Deterministic OpenWeather payload did not parse: %s\n",
                     weather_adapter.last_error().c_str());
        return 84;
    }
    weather_client_get(&weather);
    if (weather_adapter.state() != WeatherAdapter::State::Live ||
        std::string_view(weather.city) != "Test City" || weather.current_temp != 27 ||
        weather.wind_kmh != 13 || std::string_view(weather.wind_dir) != "SW" ||
        weather.forecast[0].icon != WEATHER_ICON_SUNNY ||
        weather.forecast[1].icon != WEATHER_ICON_RAIN) {
        std::fprintf(stderr, "Parsed OpenWeather fields do not match the fixture\n");
        return 85;
    }
    weather_adapter.mark_offline_for_test("deterministic cached fallback test");
    weather_client_get(&weather);
    if (weather_adapter.state() != WeatherAdapter::State::Cached ||
        std::string_view(weather.city) != "Test City") {
        std::fprintf(stderr, "Last-success weather cache was not retained offline\n");
        return 86;
    }

    std::puts("Clock/weather passed: system time + mock UI + parser + offline cache");
    return 0;
}

int test_weather_real(InputInjector &input, WeatherAdapter &weather_adapter)
{
    if (std::string_view(HOST_SIM_WEATHER_BACKEND) != "openweathermap") {
        std::fprintf(stderr,
                     "Real weather backend is not selected; configure "
                     "HOST_SIM_WEATHER_BACKEND=openweathermap\n");
        return 87;
    }
    if (weather_adapter.state() != WeatherAdapter::State::Live) {
        std::fprintf(stderr, "OpenWeather fetch failed: %s\n",
                     weather_adapter.last_error().c_str());
        return 88;
    }
    weather_data_t weather{};
    weather_client_get(&weather);
    if (weather.city[0] == '\0' || weather.condition[0] == '\0') {
        std::fprintf(stderr, "OpenWeather returned empty display fields\n");
        return 89;
    }
    show("timer");
    input.pump(30);
    if (!with_ui_lock([&weather]() {
            return find_label(lv_screen_active(), weather.city) != nullptr;
        })) {
        std::fprintf(stderr, "Live weather did not bind to the unchanged Clock UI\n");
        return 90;
    }
    std::printf("Real weather passed: %s, %d C, %s\n",
                weather.city, weather.current_temp, weather.condition);
    return 0;
}

int test_sntp_real()
{
    std::string error;
    if (!sync_sntp_once(5000, error)) {
        std::fprintf(stderr, "SNTP sync failed: %s\n", error.c_str());
        return 91;
    }
    if (std::time(nullptr) < 1704067200) {
        std::fprintf(stderr, "System clock remains outside the accepted range\n");
        return 92;
    }
    std::puts("Real SNTP synchronization check passed");
    return 0;
}

} // namespace

bool is_self_test_option(std::string_view option)
{
    static constexpr std::array<std::string_view, 37> options{{
        "--self-test-home",
        "--self-test-launcher",
        "--self-test-2048",
        "--self-test-music",
        "--self-test-radio",
        "--self-test-music-playback",
        "--self-test-music-autonext",
        "--self-test-idle",
        "--self-test-ui-observability",
        "--self-test-idle-coordinator",
        "--self-test-power-policy",
        "--self-test-lift-to-wake",
        "--self-test-settings-bar",
        "--self-test-settings-no-scroll",
        "--self-test-settings-pages",
        "--self-test-home-scroll-reset",
        "--self-test-wifi-control-state",
        "--self-test-quick-gesture",
        "--self-test-quick-close-gesture",
        "--self-test-wlan-toggle",
        "--self-test-wlan-keyboard",
        "--self-test-quick-buttons",
        "--self-test-brightness-simulation",
        "--self-test-volume-simulation",
        "--self-test-audio-stub",
        "--self-test-audio-real",
        "--self-test-power-simulation",
        "--self-test-clock-weather",
        "--self-test-weather-real",
        "--self-test-sntp-real",
        "--self-test-wifi-mock",
        "--self-test-wifi-real-readonly",
        "--self-test-persistence-write",
        "--self-test-persistence-read",
        "--self-test-factory-reset",
        "--self-test-persistence-defaults",
        "--self-test-hardware-test-ui",
    }};
    for (auto known : options) {
        if (option == known) return true;
    }
    return false;
}

int run_self_test(std::string_view option, const std::string &output_name,
                  lv_indev_t *input_device, uint32_t backlight_output_id,
                  WifiAdapter *wifi_adapter, WeatherAdapter *weather_adapter)
{
    InputInjector input(output_name, input_device);
    if (option == "--self-test-lift-to-wake") return test_lift_to_wake(input);
    if (option == "--self-test-settings-pages") return test_settings_pages(input);
    if (option == "--self-test-home-scroll-reset") return test_home_scroll_reset(input);
    if (option == "--self-test-wifi-control-state") return test_wifi_control_state();
    if (option == "--self-test-hardware-test-ui") return test_hardware_test_ui();
    if (option == "--self-test-settings-bar") return test_settings_bar();
    if (option == "--self-test-idle") return test_idle(input);
    if (option == "--self-test-ui-observability") return test_ui_observability(input);
    if (option == "--self-test-idle-coordinator") return test_idle_coordinator();
    if (option == "--self-test-power-policy") return test_power_policy();
    if (option == "--self-test-launcher") return test_launcher(input);
    if (option == "--self-test-2048") return test_game_2048(input);
    if (option == "--self-test-music") return test_music_ui(input);
    if (option == "--self-test-radio") return test_radio_ui(input);
    if (option == "--self-test-music-playback") return test_music_playback(input);
    if (option == "--self-test-music-autonext") return test_music_autonext(input);
    if (option == "--self-test-home") return test_home(input);
    if (option == "--self-test-settings-no-scroll") return test_settings_no_scroll(input);
    if (option == "--self-test-quick-gesture") return test_quick_gesture(input);
    if (option == "--self-test-quick-close-gesture") return test_quick_close_gesture(input);
    if (option == "--self-test-wlan-toggle") return test_wlan_toggle(input);
    if (option == "--self-test-wlan-keyboard") return test_wlan_keyboard(input);
    if (option == "--self-test-quick-buttons") return test_quick_buttons(input);
    if (option == "--self-test-brightness-simulation") {
        return test_brightness_simulation(input, backlight_output_id);
    }
    if (option == "--self-test-volume-simulation") return test_volume_simulation(input);
    if (option == "--self-test-audio-stub") return test_audio_stub();
    if (option == "--self-test-audio-real") return test_audio_real();
    if (option == "--self-test-power-simulation") return test_power_simulation(input);
    if (option == "--self-test-clock-weather") {
        if (weather_adapter == nullptr) return 93;
        return test_clock_weather(input, *weather_adapter);
    }
    if (option == "--self-test-weather-real") {
        if (weather_adapter == nullptr) return 93;
        return test_weather_real(input, *weather_adapter);
    }
    if (option == "--self-test-sntp-real") return test_sntp_real();
    if (option == "--self-test-wifi-mock") {
        if (wifi_adapter == nullptr) return 70;
        return test_wifi_mock(input, *wifi_adapter);
    }
    if (option == "--self-test-wifi-real-readonly") {
        if (wifi_adapter == nullptr) return 70;
        return test_wifi_real_readonly(input, *wifi_adapter);
    }
    if (option == "--self-test-persistence-write") {
        return test_persistence_write(input, backlight_output_id);
    }
    if (option == "--self-test-persistence-read") {
        return test_persistence_read(backlight_output_id);
    }
    if (option == "--self-test-factory-reset") {
        return test_factory_reset(input, backlight_output_id);
    }
    if (option == "--self-test-persistence-defaults") {
        return test_persistence_defaults(backlight_output_id);
    }
    return 2;
}

} // namespace host_sim::tests
