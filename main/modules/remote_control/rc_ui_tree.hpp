/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "lvgl.h"

// Walks the LVGL object tree. Callers hold the LVGL lock.
namespace remote_control {

struct UiNode {
    int32_t x = 0; // Centre of the visible part of the object.
    int32_t y = 0;
    int32_t width = 0;
    int32_t height = 0;
    std::string label;
};

namespace detail {

inline bool is_visible(lv_obj_t *object, lv_area_t &visible)
{
    if (!lv_obj_is_visible(object)) return false;
    lv_obj_get_coords(object, &visible);
    lv_display_t *display = lv_obj_get_display(object);
    if (display == nullptr) return false;
    // Keep only the part that lies on the screen.
    visible.x1 = LV_MAX(visible.x1, 0);
    visible.y1 = LV_MAX(visible.y1, 0);
    visible.x2 = LV_MIN(visible.x2, lv_display_get_horizontal_resolution(display) - 1);
    visible.y2 = LV_MIN(visible.y2, lv_display_get_vertical_resolution(display) - 1);
    return visible.x1 <= visible.x2 && visible.y1 <= visible.y2;
}

// Text of the first label found under the object, depth first.
inline const char *first_label_text(lv_obj_t *object, int depth)
{
    if (lv_obj_check_type(object, &lv_label_class)) {
        const char *text = lv_label_get_text(object);
        return (text != nullptr && text[0] != '\0') ? text : nullptr;
    }
    if (depth <= 0) return nullptr;
    const uint32_t child_count = lv_obj_get_child_count(object);
    for (uint32_t index = 0; index < child_count; index++) {
        lv_obj_t *child = lv_obj_get_child(object, index);
        if (lv_obj_has_flag(child, LV_OBJ_FLAG_HIDDEN)) continue;
        if (const char *text = first_label_text(child, depth - 1)) return text;
    }
    return nullptr;
}

// Text of the closest label placed next to the object, such as an icon caption. The caption
// may sit beside the object or beside one of its two nearest containers.
inline const char *nearby_label_text(lv_obj_t *object)
{
    lv_area_t own;
    lv_obj_get_coords(object, &own);
    const int32_t own_x = (own.x1 + own.x2) / 2;
    const int32_t own_y = (own.y1 + own.y2) / 2;
    const int32_t reach = LV_MAX(own.x2 - own.x1, own.y2 - own.y1) + 1;
    lv_obj_t *node = object;
    for (int level = 0; level < 3; level++) {
        lv_obj_t *parent = lv_obj_get_parent(node);
        if (parent == nullptr) return nullptr;
        const char *best = nullptr;
        int32_t best_distance = reach;
        const uint32_t child_count = lv_obj_get_child_count(parent);
        for (uint32_t index = 0; index < child_count; index++) {
            lv_obj_t *child = lv_obj_get_child(parent, index);
            if (child == node || !lv_obj_check_type(child, &lv_label_class) ||
                    lv_obj_has_flag(child, LV_OBJ_FLAG_HIDDEN)) {
                continue;
            }
            const char *text = lv_label_get_text(child);
            if (text == nullptr || text[0] == '\0') continue;
            lv_area_t area;
            lv_obj_get_coords(child, &area);
            const int32_t distance =
                LV_ABS((area.x1 + area.x2) / 2 - own_x) + LV_ABS((area.y1 + area.y2) / 2 - own_y);
            if (distance < best_distance) {
                best_distance = distance;
                best = text;
            }
        }
        if (best != nullptr) return best;
        node = parent;
    }
    return nullptr;
}

inline void collect(lv_obj_t *object, std::vector<UiNode> &nodes, size_t max_nodes, int depth)
{
    if (object == nullptr || depth <= 0 || nodes.size() >= max_nodes) return;
    if (lv_obj_has_flag(object, LV_OBJ_FLAG_HIDDEN)) return;

    lv_area_t visible;
    if (lv_obj_has_flag(object, LV_OBJ_FLAG_CLICKABLE) && lv_obj_get_event_count(object) > 0 &&
            is_visible(object, visible)) {
        UiNode node;
        node.x = (visible.x1 + visible.x2) / 2;
        node.y = (visible.y1 + visible.y2) / 2;
        node.width = visible.x2 - visible.x1 + 1;
        node.height = visible.y2 - visible.y1 + 1;
        const char *text = first_label_text(object, 3);
        if (text == nullptr) text = nearby_label_text(object);
        if (text != nullptr) node.label = text;
        nodes.push_back(std::move(node));
    }

    const uint32_t child_count = lv_obj_get_child_count(object);
    for (uint32_t index = 0; index < child_count; index++) {
        collect(lv_obj_get_child(object, index), nodes, max_nodes, depth - 1);
    }
}

} // namespace detail

// Lists visible objects that react to clicks on the active screen and the top layers.
inline std::vector<UiNode> collect_clickable(lv_display_t *display, size_t max_nodes)
{
    std::vector<UiNode> nodes;
    if (display == nullptr) return nodes;
    detail::collect(lv_display_get_screen_active(display), nodes, max_nodes, 16);
    detail::collect(lv_display_get_layer_top(display), nodes, max_nodes, 16);
    detail::collect(lv_display_get_layer_sys(display), nodes, max_nodes, 16);
    return nodes;
}

// Finds the last listed object with exactly this label; later objects are drawn on top.
inline bool find_by_label(const std::vector<UiNode> &nodes, std::string_view label, UiNode &match)
{
    bool found = false;
    for (const auto &node : nodes) {
        if (node.label == label) {
            match = node;
            found = true;
        }
    }
    return found;
}

} // namespace remote_control
