#include "sd_logger.hpp"

#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "log_ring.hpp"
#include "log_rotation.hpp"
#include "modules/sd_card/sd_card.hpp"

namespace sd_logger {
namespace {

constexpr char TAG[] = "sd_logger";
constexpr char MOUNT_POINT[] = "/sdcard";
constexpr char DIRECTORY[] = "/sdcard/logs";
constexpr size_t RING_BYTES = 64 * 1024;
constexpr size_t LINE_BYTES = 512;
constexpr size_t CHUNK_BYTES = 4096;
constexpr size_t PATH_BYTES = sizeof(DIRECTORY) + 1 + sd_log::NAME_SIZE;
constexpr uint32_t FLUSH_MS = 2000;
constexpr uint32_t SYNC_MS = 5000;
constexpr uint32_t RETRY_MS = 60000;
constexpr uint32_t TASK_STACK_BYTES = 6 * 1024;
constexpr UBaseType_t TASK_PRIORITY = 1;
constexpr int MAX_PRUNE_PASSES = 64;
constexpr time_t WALL_TIME_VALID_AFTER = 1700000000;
constexpr sd_log::Limits LIMITS;

SemaphoreHandle_t lock = nullptr;
LogRing *ring = nullptr;
char *line = nullptr;
vprintf_like_t previous_vprintf = nullptr;
TaskHandle_t writer_task = nullptr;

int capture_vprintf(const char *format, va_list args)
{
    if (!xPortInIsrContext() && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
        va_list copy;
        va_copy(copy, args);
        bool wake = false;
        xSemaphoreTake(lock, portMAX_DELAY);
        const int length = vsnprintf(line, LINE_BYTES, format, copy);
        if (length > 0) {
            size_t stored = static_cast<size_t>(length);
            if (stored >= LINE_BYTES) {
                stored = LINE_BYTES - 1;
                line[stored - 1] = '\n';
            }
            ring->write(line, stored);
            wake = ring->size() >= RING_BYTES / 2;
        }
        xSemaphoreGive(lock);
        va_end(copy);
        if (wake && writer_task != nullptr) xTaskNotifyGive(writer_task);
    }
    return previous_vprintf(format, args);
}

const char *reset_reason_name(esp_reset_reason_t reason)
{
    switch (reason) {
    case ESP_RST_POWERON: return "power-on";
    case ESP_RST_EXT: return "external pin";
    case ESP_RST_SW: return "software restart";
    case ESP_RST_PANIC: return "panic";
    case ESP_RST_INT_WDT: return "interrupt watchdog";
    case ESP_RST_TASK_WDT: return "task watchdog";
    case ESP_RST_WDT: return "other watchdog";
    case ESP_RST_DEEPSLEEP: return "deep sleep wake";
    case ESP_RST_BROWNOUT: return "brownout";
    case ESP_RST_SDIO: return "SDIO";
    case ESP_RST_USB: return "USB";
    case ESP_RST_JTAG: return "JTAG";
    case ESP_RST_EFUSE: return "eFuse error";
    case ESP_RST_PWR_GLITCH: return "power glitch";
    case ESP_RST_CPU_LOCKUP: return "CPU lockup";
    default: return "unknown";
    }
}

uint32_t now_ms()
{
    return static_cast<uint32_t>(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

class Writer {
public:
    void run()
    {
        chunk_ = static_cast<char *>(heap_caps_malloc(CHUNK_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (chunk_ == nullptr) {
            ESP_LOGE(TAG, "No memory for the write buffer");
            return;
        }
        for (;;) {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(FLUSH_MS));
            step();
        }
    }

private:
    void step()
    {
        const uint32_t now = now_ms();
        if (fd_ < 0 && (!retry_pending_ || now - retry_since_ms_ >= RETRY_MS)) {
            if (!card_ready() || !open_file()) fail(now);
        }
        if (fd_ < 0) {
            discard_backlog();
            return;
        }
        if (!write_notices() || !drain()) {
            fail(now);
            return;
        }
        if (dirty_ && now - synced_ms_ >= SYNC_MS) {
            if (fsync(fd_) != 0) {
                fail(now);
                return;
            }
            dirty_ = false;
            synced_ms_ = now;
        }
    }

    static bool card_ready()
    {
        if (sd_card::recover()) return true;
        errno = ENODEV;
        return false;
    }

    void fail(uint32_t now)
    {
        if (fd_ >= 0) {
            close(fd_);
            fd_ = -1;
        }
        if (!retry_pending_) ESP_LOGW(TAG, "Log file is unavailable (errno %d), retry every %u s", errno,
                                          static_cast<unsigned>(RETRY_MS / 1000));
        retry_pending_ = true;
        retry_since_ms_ = now;
    }

    // Keeps the newest output while there is no file to write to.
    void discard_backlog()
    {
        xSemaphoreTake(lock, portMAX_DELAY);
        while (ring->size() > RING_BYTES / 2) discarded_bytes_ += ring->read(chunk_, CHUNK_BYTES);
        xSemaphoreGive(lock);
    }

    bool scan(sd_log::DirectoryUsage &usage)
    {
        DIR *dir = opendir(DIRECTORY);
        if (dir == nullptr) return false;
        char path[PATH_BYTES];
        while (const dirent *entry = readdir(dir)) {
            sd_log::FileId id;
            if (!sd_log::parse_name(entry->d_name, id) || !make_path(path, id)) continue;
            struct stat info;
            if (stat(path, &info) != 0) continue;
            usage.add(id, static_cast<uint32_t>(info.st_size));
        }
        closedir(dir);
        return true;
    }

    static bool make_path(char *path, sd_log::FileId id)
    {
        const int prefix = snprintf(path, PATH_BYTES, "%s/", DIRECTORY);
        return sd_log::format_name(path + prefix, PATH_BYTES - prefix, id);
    }

    // Picks the file for this boot and removes old files until a full new part fits.
    bool prepare_directory()
    {
        struct stat info;
        if (stat(MOUNT_POINT, &info) != 0) return false;
        if (mkdir(DIRECTORY, 0775) != 0 && errno != EEXIST) return false;

        char path[PATH_BYTES];
        for (int pass = 0; pass < MAX_PRUNE_PASSES; ++pass) {
            sd_log::DirectoryUsage usage(id_.boot);
            if (!scan(usage)) return false;
            if (id_.boot == 0) {
                id_.boot = usage.newest_boot() + 1;
                continue;
            }
            if (!usage.over(LIMITS, LIMITS.file_bytes)) return true;
            if (!make_path(path, usage.oldest()) || unlink(path) != 0) return false;
        }
        return true;
    }

    bool open_file()
    {
        char path[PATH_BYTES];
        if (!prepare_directory() || !make_path(path, id_)) return false;
        fd_ = open(path, O_WRONLY | O_CREAT | O_APPEND, 0664);
        if (fd_ < 0) return false;
        const off_t end = lseek(fd_, 0, SEEK_END);
        file_bytes_ = end > 0 ? static_cast<uint32_t>(end) : 0;
        synced_ms_ = now_ms();
        retry_pending_ = false;
        ESP_LOGI(TAG, "Writing log to %s", path);
        if (file_bytes_ != 0) return true;

        const esp_app_desc_t *app = esp_app_get_description();
        char elf_sha[17] = {};
        esp_app_get_elf_sha256(elf_sha, sizeof(elf_sha));
        return write_format("=== boot %u part %u | %s %s | ELF %s | IDF %s | reset: %s ===\n",
                            static_cast<unsigned>(id_.boot), static_cast<unsigned>(id_.part), app->project_name,
                            app->version, elf_sha, esp_get_idf_version(), reset_reason_name(esp_reset_reason()));
    }

    bool write_all(const char *data, size_t length)
    {
        while (length > 0) {
            const ssize_t written = write(fd_, data, length);
            if (written <= 0) return false;
            data += written;
            length -= static_cast<size_t>(written);
            file_bytes_ += static_cast<uint32_t>(written);
        }
        dirty_ = true;
        return true;
    }

    __attribute__((format(printf, 2, 3))) bool write_format(const char *format, ...)
    {
        char text[192];
        va_list args;
        va_start(args, format);
        const int length = vsnprintf(text, sizeof(text), format, args);
        va_end(args);
        if (length <= 0) return true;
        return write_all(text, static_cast<size_t>(length) < sizeof(text) ? static_cast<size_t>(length) : sizeof(text) - 1);
    }

    // Records lost output and, once the clock is set, the wall time of the current tick.
    bool write_notices()
    {
        xSemaphoreTake(lock, portMAX_DELAY);
        const uint32_t dropped = ring->take_dropped();
        xSemaphoreGive(lock);
        if (dropped != 0 && !write_format("[%s] %u log lines lost: buffer full\n", TAG, static_cast<unsigned>(dropped))) {
            return false;
        }
        if (discarded_bytes_ != 0) {
            if (!write_format("[%s] %u bytes lost: no log file\n", TAG, static_cast<unsigned>(discarded_bytes_))) {
                return false;
            }
            discarded_bytes_ = 0;
        }
        if (!wall_time_written_) {
            const time_t wall = time(nullptr);
            if (wall > WALL_TIME_VALID_AFTER) {
                struct tm utc;
                char stamp[24];
                gmtime_r(&wall, &utc);
                strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%SZ", &utc);
                if (!write_format("[%s] wall time %s at log time %u ms\n", TAG, stamp,
                                  static_cast<unsigned>(esp_log_timestamp()))) {
                    return false;
                }
                wall_time_written_ = true;
            }
        }
        return true;
    }

    bool start_next_part()
    {
        fsync(fd_);
        close(fd_);
        fd_ = -1;
        dirty_ = false;
        ++id_.part;
        return open_file();
    }

    bool drain()
    {
        for (;;) {
            xSemaphoreTake(lock, portMAX_DELAY);
            const size_t length = ring->read(chunk_, CHUNK_BYTES);
            xSemaphoreGive(lock);
            if (length == 0) return true;
            if (sd_log::needs_new_part(file_bytes_, static_cast<uint32_t>(length), LIMITS) && !start_next_part()) {
                return false;
            }
            if (!write_all(chunk_, length)) return false;
        }
    }

    char *chunk_ = nullptr;
    int fd_ = -1;
    sd_log::FileId id_;
    uint32_t file_bytes_ = 0;
    uint32_t discarded_bytes_ = 0;
    uint32_t synced_ms_ = 0;
    uint32_t retry_since_ms_ = 0;
    bool retry_pending_ = false;
    bool dirty_ = false;
    bool wall_time_written_ = false;
};

void writer_entry(void *)
{
    static Writer writer;
    writer.run();
    writer_task = nullptr;
    vTaskDeleteWithCaps(nullptr);
}

} // namespace

void install()
{
    if (ring != nullptr) return;
    auto *memory = static_cast<char *>(
                       heap_caps_malloc(RING_BYTES + LINE_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
                   );
    lock = xSemaphoreCreateMutex();
    if (memory == nullptr || lock == nullptr) {
        ESP_LOGE(TAG, "No memory for the log buffer");
        return;
    }
    line = memory + RING_BYTES;
    static LogRing storage(memory, RING_BYTES);
    ring = &storage;
    previous_vprintf = esp_log_set_vprintf(capture_vprintf);
}

void start()
{
    if (ring == nullptr || writer_task != nullptr) return;
    if (xTaskCreateWithCaps(
            writer_entry, "sd_logger", TASK_STACK_BYTES, nullptr, TASK_PRIORITY, &writer_task,
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT
        ) != pdPASS) {
        writer_task = nullptr;
        ESP_LOGE(TAG, "Failed to create the writer task");
    }
}

} // namespace sd_logger
