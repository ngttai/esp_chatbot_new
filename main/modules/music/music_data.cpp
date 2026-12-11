#include "music_data.h"

#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

#include "modules/sd_card/sd_card.hpp"
#include "music_pthread.hpp"
#include "music_service.hpp"


namespace {

std::unique_ptr<music::Service> service;
std::string root_override;
// Retains the displayed thumbnail while the worker replaces its single cache.
music::CoverPtr displayed_cover;
music_data_cover_image_t displayed_image{};

std::string default_root()
{
    if (!root_override.empty()) return root_override;
#ifdef ESP_PLATFORM
    return "/sdcard/Music";
#else
    const char *env = std::getenv("ESP_CHATBOT_MUSIC_DIR");
    return env != nullptr && env[0] != '\0' ? env : "sdcard/Music";
#endif
}

std::unique_ptr<music::ScopedThreadConfig> worker_config;
// Keeps the reported version increasing across scanner restarts.
uint32_t version_base = 0;

void setup_worker_thread()
{
    worker_config = std::make_unique<music::ScopedThreadConfig>("music_meta", 6144, 3);
}

void restore_worker_thread()
{
    worker_config.reset();
}

} // namespace

extern "C" {

void music_data_set_root(const char *path)
{
    root_override = path != nullptr ? path : "";
}

void music_data_start(void)
{
    if (service) return;
    music::Service::Config config;
    config.root = default_root();
    config.cover_loader = music::load_cover;
    config.storage_check = [] { return sd_card::recover(); };
    config.thread_setup = setup_worker_thread;
    config.thread_restore = restore_worker_thread;
    service = std::make_unique<music::Service>(std::move(config));
    service->start();
}

void music_data_rescan(void)
{
    if (!service || !service->scan_done() || service->count() != 0) return;
    version_base += service->version() + 1;
    service.reset();
    music_data_start();
}

bool music_data_storage_ready(void)
{
    return !service || service->storage_ready();
}

size_t music_data_count(void)
{
    return service ? service->count() : 0;
}

bool music_data_scan_done(void)
{
    return service && service->scan_done();
}

uint32_t music_data_version(void)
{
    return version_base + (service ? service->version() : 0);
}

bool music_data_get(size_t index, music_data_track_t *out)
{
    if (!service || out == nullptr) return false;
    music::TrackView view;
    if (!service->snapshot(index, view)) return false;
    memset(out, 0, sizeof(*out));
    memcpy(out->title, view.title, sizeof(out->title));
    memcpy(out->artist, view.artist, sizeof(out->artist));
    memcpy(out->album, view.album, sizeof(out->album));
    out->duration_ms = view.duration_ms;
    switch (view.state) {
    case music::MetaState::Ready: out->state = MUSIC_DATA_READY; break;
    case music::MetaState::Failed: out->state = MUSIC_DATA_FAILED; break;
    default: out->state = MUSIC_DATA_PENDING; break;
    }
    return true;
}

bool music_data_get_path(size_t index, char *out, size_t size)
{
    if (!service || out == nullptr || size == 0) return false;
    std::string path;
    if (!service->path_of(index, path) || path.size() >= size) return false;
    memcpy(out, path.c_str(), path.size() + 1);
    return true;
}

music_data_cover_t music_data_get_cover(size_t index)
{
    displayed_cover = service ? service->cover_of(index) : music::CoverPtr{};
    if (!displayed_cover) return nullptr;
    displayed_image = {displayed_cover->pixels.get(), music::CoverImage::kSize, music::CoverImage::kSize};
    return &displayed_image;
}

void music_data_set_ui_idle(bool idle)
{
    if (service) service->set_ui_idle(idle);
}

void music_data_set_pinned(size_t index)
{
    if (service) service->set_pinned(index);
}

void music_data_set_wanted(const size_t *indices, size_t count)
{
    if (service) service->set_wanted(indices, count);
}

} // extern "C"
