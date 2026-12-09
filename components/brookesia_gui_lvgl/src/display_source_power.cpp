/* SPDX-License-Identifier: Apache-2.0 */
#include "brookesia/gui_lvgl/display_source.hpp"
#include "brookesia/gui_lvgl/backend.hpp"
#include "port/private/threading.hpp"
#include "private/types.hpp"

namespace esp_brookesia::gui::lvgl {
namespace {
// Both are only touched with the LVGL lock held.
bool render_paused = false;
lv_display_t *hooked_display = nullptr;

// Keeps the refresh timer paused when an invalidation asks for a redraw.
void refresh_request_cb(lv_event_t *event)
{
    auto *disp = static_cast<lv_display_t *>(lv_event_get_user_data(event));
    auto *timer = render_paused ? lv_display_get_refr_timer(disp) : nullptr;
    if (timer) lv_timer_pause(timer);
}

void display_delete_cb(lv_event_t *)
{
    hooked_display = nullptr;
    render_paused = false;
}

void hook_display(lv_display_t *disp)
{
    if (disp == hooked_display) return;
    lv_display_add_event_cb(disp, refresh_request_cb, LV_EVENT_REFR_REQUEST, disp);
    lv_display_add_event_cb(disp, display_delete_cb, LV_EVENT_DELETE, nullptr);
    hooked_display = disp;
}
}

bool DisplaySource::try_set_render_paused(bool paused)
{
    if (!try_lock_thread()) return false;
    auto *disp = display();
    auto *timer = disp ? lv_display_get_refr_timer(disp) : nullptr;
    if (timer) {
        hook_display(disp);
        render_paused = paused;
        if (paused) {
            lv_timer_pause(timer);
        } else {
            // Always redraw every layer; an earlier invalidation may have resumed the timer already.
            // Do not pause the worker that reads touch input.
            for (auto *layer : {lv_display_get_screen_active(disp), lv_display_get_layer_bottom(disp),
                               lv_display_get_layer_top(disp), lv_display_get_layer_sys(disp)}) {
                if (layer) lv_obj_invalidate(layer);
            }
            lv_timer_resume(timer);
            lv_timer_ready(timer);
        }
    }
    unlock_thread();
    return timer != nullptr;
}
}
