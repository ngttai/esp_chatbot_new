#ifndef RADIO_UI_H
#define RADIO_UI_H

#include <stdbool.h>
#include <stddef.h>

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Creates the Radio UI inside `parent`. Station data and playback state come
 * from radio_playback. */
void radio_ui_create(lv_obj_t *parent);
void radio_ui_show_now_playing(void);
void radio_ui_show_list(void);
bool radio_ui_is_list_visible(void);
/* Test hooks: texts currently shown on the now-playing page. */
const char *radio_ui_get_name_text(void);
const char *radio_ui_get_status_text(void);
bool radio_ui_is_empty_hint_visible(void);

#ifdef __cplusplus
}
#endif

#endif /* RADIO_UI_H */
