#include "sd_card.hpp"

#include <cstdint>
#include <mutex>

#include "dev_fs_fat.h"
#include "diskio_impl.h"
#include "diskio_sdmmc.h"
#include "esp_board_manager.h"
#include "esp_board_manager_defs.h"
#include "esp_board_manager_includes.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdmmc_cmd.h"

#include "modules/developer_mode.hpp"
#include "sd_card_recovery.hpp"

namespace sd_card {
namespace {

constexpr char TAG[] = "sd_card";
constexpr uint32_t WORK_TASK_STACK_BYTES = 6144;

struct Context {
    dev_fs_fat_handle_t *device = nullptr;
    sdmmc_card_t fresh = {};
    TaskHandle_t waiter = nullptr;
    void (*work)(Context *) = nullptr;
    bool succeeded = false;
};

std::mutex recover_mutex;
Context context;

bool responds(void *ctx)
{
    return sdmmc_get_status(static_cast<Context *>(ctx)->device->card) == ESP_OK;
}

// A filesystem access while the drive reports "not initialised" drops the
// mounted volume, so the next access after the card is back mounts it again.
void invalidate_volume(void *ctx)
{
    auto *c = static_cast<Context *>(ctx);
    const BYTE drive = ff_diskio_get_pdrv_card(c->device->card);
    if (drive == 0xff) return;
    ff_sdmmc_set_disk_status_check(drive, true);
    uint64_t total = 0;
    uint64_t free_bytes = 0;
    (void)esp_vfs_fat_info(c->device->mount_point, &total, &free_bytes);
    ff_sdmmc_set_disk_status_check(drive, false);
}

void work_task(void *arg)
{
    auto *c = static_cast<Context *>(arg);
    c->work(c);
    xTaskNotifyGive(c->waiter);
    vTaskDelete(nullptr);
}

// Runs the work on its own internal-RAM stack so callers with small or
// external stacks can use it.
bool run_work(Context *c, void (*work)(Context *))
{
    c->work = work;
    c->waiter = xTaskGetCurrentTaskHandle();
    c->succeeded = false;
    if (xTaskCreate(work_task, "sd_card_work", WORK_TASK_STACK_BYTES, c, uxTaskPriorityGet(nullptr), nullptr) !=
            pdPASS) {
        ESP_LOGE(TAG, "No memory for the card task");
        return false;
    }
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    return c->succeeded;
}

void init_card(Context *c)
{
    // The host configuration is copied first: card initialisation clears the
    // card structure it is given.
    const sdmmc_host_t host = c->device->card->host;
    c->succeeded = sdmmc_card_init(&host, &c->fresh) == ESP_OK;
    if (c->succeeded) *c->device->card = c->fresh;
}

bool reinitialise(void *ctx)
{
    return run_work(static_cast<Context *>(ctx), init_card);
}

void mount_card(Context *c)
{
    c->succeeded = esp_board_manager_init_device_by_name(ESP_BOARD_DEVICE_NAME_FS_SDCARD) == ESP_OK;
}

dev_fs_fat_handle_t *mounted_device()
{
    void *handle = nullptr;
    if (esp_board_manager_get_device_handle(ESP_BOARD_DEVICE_NAME_FS_SDCARD, &handle) != ESP_OK) return nullptr;
    auto *device = static_cast<dev_fs_fat_handle_t *>(handle);
    if (device == nullptr || device->card == nullptr || device->mount_point == nullptr) return nullptr;
    return device;
}

} // namespace

bool recover()
{
    // The USB host owns the card in Developer Mode.
    if (DeveloperMode::is_requested()) return false;

    std::lock_guard<std::mutex> lock(recover_mutex);
    context.device = mounted_device();
    if (context.device == nullptr) {
        // No card was mounted at boot: mount one that has been inserted since.
        if (!run_work(&context, mount_card) || mounted_device() == nullptr) return false;
        ESP_LOGI(TAG, "SD card is mounted");
        return true;
    }

    const CardOps ops{responds, invalidate_volume, reinitialise, &context};
    const Outcome outcome = recover_card(ops);
    if (outcome == Outcome::Recovered) ESP_LOGI(TAG, "SD card is available again");
    return outcome != Outcome::Absent;
}

} // namespace sd_card
