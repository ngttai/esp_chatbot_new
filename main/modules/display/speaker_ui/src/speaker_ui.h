#ifndef SPEAKER_UI_H
#define SPEAKER_UI_H

#include <stdbool.h>
#include "lvgl.h"

typedef struct {
    const char *firmware;
    const char *os;
    const char *os_version;
    const char *ui;
    const char *ui_version;
    const char *manufacturer;
    const char *board;
    const char *resolution;
    const char *flash;
    const char *ram_main;
    const char *ram_minor;
    const char *battery_capacity;
    const char *chip_name;
    const char *chip_version;
    const char *chip_mac;
    const char *chip_features;
} speaker_ui_about_info_t;

typedef enum {
    SPEAKER_UI_SELF_TEST_DISPLAY,
    SPEAKER_UI_SELF_TEST_TOUCH,
    SPEAKER_UI_SELF_TEST_SPEAKER,
    SPEAKER_UI_SELF_TEST_MICROPHONE,
    SPEAKER_UI_SELF_TEST_BMI270,
    SPEAKER_UI_SELF_TEST_BATTERY,
    SPEAKER_UI_SELF_TEST_CHARGING,
    SPEAKER_UI_SELF_TEST_WIFI,
    SPEAKER_UI_SELF_TEST_NTP,
    SPEAKER_UI_SELF_TEST_MEMORY,
    SPEAKER_UI_SELF_TEST_FLASH,
    SPEAKER_UI_SELF_TEST_COUNT,
} speaker_ui_self_test_item_t;

typedef enum {
    SPEAKER_UI_SELF_TEST_NOT_TESTED,
    SPEAKER_UI_SELF_TEST_TESTING,
    SPEAKER_UI_SELF_TEST_PASS,
    SPEAKER_UI_SELF_TEST_FAIL,
} speaker_ui_self_test_status_t;

typedef enum {
    SPEAKER_UI_SCREEN_UNKNOWN,
    SPEAKER_UI_SCREEN_HOME,
    SPEAKER_UI_SCREEN_LAUNCHER,
    SPEAKER_UI_SCREEN_CLOCK,
    SPEAKER_UI_SCREEN_SETTINGS,
    SPEAKER_UI_SCREEN_CRITICAL,
    SPEAKER_UI_SCREEN_AI,
    SPEAKER_UI_SCREEN_QUICK,
    SPEAKER_UI_SCREEN_GAME,
    SPEAKER_UI_SCREEN_MUSIC,
    SPEAKER_UI_SCREEN_RADIO,
} speaker_ui_screen_t;

void speaker_ui_create(void);
void speaker_ui_set_input(lv_indev_t *input);
void speaker_ui_set_wifi_managed_externally(bool managed);
void speaker_ui_set_wifi_connected(bool connected);
void speaker_ui_set_wlan_enabled(bool enabled);
/* Quick status: 0 = WLAN off, 1 = disconnected, 2 = connected. */
int speaker_ui_get_quick_wifi_status(void);
/* Content updates are deferred while dragging or settling Quick Settings. */
bool speaker_ui_is_quick_transitioning(void);
/* Mean CPU busy across all cores, 0..100; -1 means no valid sample yet. */
void speaker_ui_set_cpu_usage(int percent);
bool speaker_ui_is_launcher_active(void);
bool speaker_ui_is_idle_active(void);
bool speaker_ui_is_screen_active(const char *screen_name);
speaker_ui_screen_t speaker_ui_get_active_screen(void);
uint32_t speaker_ui_get_activity_revision(void);
int speaker_ui_launcher_page(void);
bool speaker_ui_show(const char *screen_name);
bool speaker_ui_settings_bar_stays_fixed(void);
bool speaker_ui_get_active_home_bar_geometry(int32_t *center_x, int32_t *width);
int32_t speaker_ui_get_settings_scroll_y(void);
bool speaker_ui_is_wlan_on(void);
bool speaker_ui_is_quick_wifi_on(void);
bool speaker_ui_is_wlan_section_visible(const char *section);
bool speaker_ui_get_wlan_switch_center(int32_t *x, int32_t *y);
bool speaker_ui_get_quick_wifi_button_center(int32_t *x, int32_t *y);
bool speaker_ui_get_quick_volume_button_center(int32_t *x, int32_t *y);
bool speaker_ui_get_quick_brightness_button_center(int32_t *x, int32_t *y);
int speaker_ui_get_quick_volume_level(void);
int speaker_ui_get_quick_brightness_level(void);
bool speaker_ui_set_quick_volume_level(int level);
bool speaker_ui_set_quick_brightness_level(int level);
bool speaker_ui_set_battery_state(bool charging, int percentage);
bool speaker_ui_set_about_info(const speaker_ui_about_info_t *info);
bool speaker_ui_set_about_battery_measurements(int voltage_mv, int current_ma);
bool speaker_ui_set_self_test_status(speaker_ui_self_test_item_t item,
                                     speaker_ui_self_test_status_t status);
bool speaker_ui_reset_self_test_statuses(void);
bool speaker_ui_set_self_test_run_callback(lv_event_cb_t callback, void *user_data);
bool speaker_ui_set_developer_mode_callback(lv_event_cb_t callback, void *user_data);
bool speaker_ui_is_touch_sensor_on(void);
bool speaker_ui_is_lift_to_wake_on(void);
bool speaker_ui_set_lift_to_wake_on(bool enabled);
bool speaker_ui_get_lift_to_wake_switch_center(int32_t *x, int32_t *y);
bool speaker_ui_set_touch_sensor_on(bool enabled);
bool speaker_ui_is_wlan_keyboard_visible(void);
bool speaker_ui_wlan_keyboard_bound(void);
bool speaker_ui_set_wlan_password(const char *text);
const char *speaker_ui_get_wlan_password(void);
bool speaker_ui_press_wlan_password(void);
bool speaker_ui_confirm_wlan_password(void);
bool speaker_ui_set_softap_credentials(const char *ssid, const char *password);

#endif
