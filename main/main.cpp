/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <cstdint>
#include <utility>

#include "esp_log.h"
#include "private/utils.hpp"
#include "brookesia/lib_utils.hpp"
#include "brookesia/service_manager.hpp"
#include "modules/wifi_provisioning.hpp"
#include "modules/wifi_control.hpp"
#include "modules/ai_agents.hpp"
#include "modules/general_services.hpp"
#include "modules/battery_monitor.hpp"
#include "modules/head_led.hpp"
#include "modules/imu_gesture.hpp"
#include "modules/touch_sensor.hpp"
#include "modules/weather_config.hpp"
#include "modules/weather_service.hpp"
#include "modules/profiler.hpp"
#include "modules/developer_mode.hpp"
#include "modules/display/display.hpp"
#include "modules/power_manager.hpp"
#if defined(CONFIG_EXAMPLE_SD_LOGGER)
#include "modules/sd_logger/sd_logger.hpp"
#endif
#if defined(CONFIG_EXAMPLE_REMOTE_CONTROL)
#include "modules/remote_control/remote_control.hpp"
#endif
#include "esp_heap_caps.h"

using namespace esp_brookesia;

extern "C" void app_main(void)
{
#if defined(CONFIG_EXAMPLE_SD_LOGGER)
    sd_logger::install();
#endif
    BROOKESIA_LOGI("\n\n=== Agent Chatbot Example ===\n");

    // Set log level to warning for some components to reduce log output
    esp_log_level_set("ESP_GMF_TASK", ESP_LOG_WARN);
    esp_log_level_set("ESP_GMF_FILE", ESP_LOG_WARN);
    esp_log_level_set("ESP_GMF_PORT", ESP_LOG_WARN);
    esp_log_level_set("ESP_GMF_POOL", ESP_LOG_WARN);
    esp_log_level_set("ESP_ES_PARSER", ESP_LOG_WARN);
    esp_log_level_set("GMF_AFE", ESP_LOG_WARN);
    esp_log_level_set("ESP_GMF_AENC", ESP_LOG_WARN);
    esp_log_level_set("AFE_MANAGER", ESP_LOG_WARN);
    esp_log_level_set("AUD_RENDER", ESP_LOG_WARN);
    esp_log_level_set("AUDIO_PROCESSOR", ESP_LOG_WARN);
    esp_log_level_set("AUD_SIMP_PLAYER", ESP_LOG_WARN);
    esp_log_level_set("AUD_SDEC", ESP_LOG_WARN);
    esp_log_level_set("AFE_CONFIG", ESP_LOG_WARN);
    esp_log_level_set("NEW_DATA_BUS", ESP_LOG_WARN);
    esp_log_level_set("ESP_XIAOZHI_MQTT", ESP_LOG_WARN);
    esp_log_level_set("ESP_XIAOZHI_CHAT", ESP_LOG_WARN);
    // MCP initialization payloads can contain server-issued tokens.
    esp_log_level_set("esp_mcp_mgr", ESP_LOG_WARN);
    esp_log_level_set("AFE", ESP_LOG_ERROR);

    /* Create a task scheduler for backend usage */
    std::shared_ptr<lib_utils::TaskScheduler> backend_scheduler;
    BROOKESIA_CHECK_EXCEPTION_EXIT(
        backend_scheduler = std::make_shared<lib_utils::TaskScheduler>(), "Failed to create task scheduler"
    );
    auto start_result = backend_scheduler->start({
        .worker_configs = {
            {
                .name = "BackendWorker1",
                .core_id = 0,
                .priority = 1,
                .stack_size = 10 * 1024,
            },
            {
                .name = "BackendWorker2",
                .core_id = 1,
                .priority = 1,
                .stack_size = 10 * 1024,
            },
        }
    });
    BROOKESIA_CHECK_FALSE_EXIT(start_result, "Failed to start task scheduler");

    auto setup_task = [backend_scheduler]() {
        /* Initialize general services */
        GeneralServices::get_instance().init(backend_scheduler);

        /* Start ServiceManager */
        auto &service_manager = service::ServiceManager::get_instance();
        BROOKESIA_CHECK_FALSE_EXIT(service_manager.start(), "Failed to start ServiceManager");

        GeneralServices::get_instance().start_device();
        WifiControl::get_instance().init();

        /* Import an optional one-time weather configuration from the SD card,
         * then use the persisted NVS copy on later boots. */
        WeatherConfig::get_instance().init();
        WeatherService::get_instance().init();

        if (DeveloperMode::is_requested()) {
            if (!HeadLed::get_instance().init()) {
                BROOKESIA_LOGW("VoCat head LED is unavailable in Developer Mode");
            }
            Display::get_instance().start({
                .task_scheduler = backend_scheduler,
                .developer_mode = true,
            });
            DeveloperMode::start();
            return;
        }

#if defined(CONFIG_EXAMPLE_SD_LOGGER)
        /* The SD card belongs to the USB host in Developer Mode, so logging starts only here. */
        sd_logger::start();
#endif

        GeneralServices::get_instance().init_audio();
        GeneralServices::get_instance().start_bt_speaker();

        if (!HeadLed::get_instance().init()) {
            BROOKESIA_LOGW("VoCat head LED is unavailable; continue without Wi-Fi/touch LED feedback");
        }

        if (!BatteryMonitor::get_instance().init()) {
            BROOKESIA_LOGW("BQ27220 battery monitor is unavailable; continue without battery telemetry");
        }

        /* Initialize AI agents */
        AI_Agents::get_instance().init({
            .task_scheduler = backend_scheduler,
        });
        AI_Agents::get_instance().init_coze();
        AI_Agents::get_instance().init_openai();
        AI_Agents::get_instance().init_xiaozhi();

#if defined(CONFIG_EXAMPLE_PWR_MEMORY_DIAGNOSTICS)
        const size_t pwr_internal_before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        const size_t pwr_psram_before = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
#endif
        BROOKESIA_CHECK_FALSE_EXIT(
            service_manager.add_service(PowerManager::get_shared_instance()), "Failed to register Pwr service"
        );
        static service::ServiceBinding pwr_binding;
        pwr_binding = service_manager.bind(PowerManager::SERVICE_NAME);
        BROOKESIA_CHECK_FALSE_EXIT(pwr_binding.is_valid(), "Failed to start Pwr service");
#if defined(CONFIG_EXAMPLE_PWR_MEMORY_DIAGNOSTICS)
        BROOKESIA_LOGI("Pwr heap startup: internal before=%1%, after=%2%; PSRAM before=%3%, after=%4%; no dedicated worker",
            pwr_internal_before, heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
            pwr_psram_before, heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
#endif

        if (!TouchSensor::get_instance().init()) {
            BROOKESIA_LOGW("VoCat touch sensor is unavailable; continue without touch-button input");
        }

        /* Start display UI */
        Display::get_instance().start({
            .task_scheduler = backend_scheduler,
        });

#if defined(CONFIG_EXAMPLE_REMOTE_CONTROL)
        remote_control::start();
#endif

        if (!ImuGesture::get_instance().init()) {
            BROOKESIA_LOGW("BMI270 motion gesture is unavailable; continue without motion-triggered emotes");
        }

        /* Start WiFi provisioning module */
        WifiProvisioning::get_instance().init({
            .task_scheduler = backend_scheduler,
        });
        WifiProvisioning::get_instance().start();

        if (!WeatherService::get_instance().start()) {
            BROOKESIA_LOGW("Weather service is unavailable; continue without live weather");
        }

        /* Start profiler */
        Profiler::get_instance().init({
            .task_scheduler = backend_scheduler,
            .thread_idle_cpu_usage_threshold = 1,
            .thread_stack_usage_threshold = 128,
            .mem_internal_largest_free_threshold = 10 * 1024,
            .mem_internal_free_percent_threshold = 10,
            .mem_external_largest_free_threshold = 500 * 1024,
            .mem_external_free_percent_threshold = 20,
        });
        /* Keep production profiling lightweight. Thread profiling is useful
         * during focused diagnostics, but its periodic full task snapshots
         * add CPU, stack and serial-log pressure to the normal UI workload. */
        Profiler::get_instance().start_memory_profiler(false);
#if defined(CONFIG_EXAMPLE_SYSTEM_STATS)
        Profiler::get_instance().start_system_stats();
#endif
    };
    auto post_result = backend_scheduler->post(std::move(setup_task));
    BROOKESIA_CHECK_FALSE_EXIT(post_result, "Failed to post setup task");
}
