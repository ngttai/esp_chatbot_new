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
constexpr uint32_t INIT_TASK_STACK_BYTES = 4096;

struct Context {
    dev_fs_fat_handle_t *device = nullptr;
    sdmmc_card_t fresh = {};
    TaskHandle_t waiter = nullptr;
    bool initialised = false;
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

void init_task(void *arg)
{
    auto *c = static_cast<Context *>(arg);
    // The host configuration is copied first: card initialisation clears the
    // card structure it is given.
    const sdmmc_host_t host = c->device->card->host;
    c->initialised = sdmmc_card_init(&host, &c->fresh) == ESP_OK;
    if (c->initialised) *c->device->card = c->fresh;
    xTaskNotifyGive(c->waiter);
    vTaskDelete(nullptr);
}

// Runs on its own internal-RAM stack so callers with small or external
// stacks can use it.
bool reinitialise(void *ctx)
{
    auto *c = static_cast<Context *>(ctx);
    c->waiter = xTaskGetCurrentTaskHandle();
    c->initialised = false;
    if (xTaskCreate(init_task, "sd_card_init", INIT_TASK_STACK_BYTES, c, uxTaskPriorityGet(nullptr), nullptr) !=
            pdPASS) {
        ESP_LOGE(TAG, "No memory for the card init task");
        return false;
    }
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    return c->initialised;
}

} // namespace

bool recover()
{
    // The USB host owns the card in Developer Mode.
    if (DeveloperMode::is_requested()) return false;

    std::lock_guard<std::mutex> lock(recover_mutex);
    void *handle = nullptr;
    if (esp_board_manager_get_device_handle(ESP_BOARD_DEVICE_NAME_FS_SDCARD, &handle) != ESP_OK || handle == nullptr) {
        return false;
    }
    context.device = static_cast<dev_fs_fat_handle_t *>(handle);
    if (context.device->card == nullptr || context.device->mount_point == nullptr) return false;

    const CardOps ops{responds, invalidate_volume, reinitialise, &context};
    const Outcome outcome = recover_card(ops);
    if (outcome == Outcome::Recovered) ESP_LOGI(TAG, "SD card is available again");
    return outcome != Outcome::Absent;
}

} // namespace sd_card
