#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CLOCK_WALLPAPER_SIZE 360

/* Directory that holds the pictures. Takes effect only before the first request. */
void clock_wallpaper_set_directory(const char *directory);

/* Asks the worker to look at the wallpaper file again. Returns at once. */
void clock_wallpaper_request(void);

/* Moves to the next (positive) or previous (negative) picture in the directory
 * and remembers the choice. Returns at once. */
void clock_wallpaper_step(int direction);

/* Tells whether Clock is on screen and uncovered. Animations run only then. */
void clock_wallpaper_set_visible(bool visible);

/* True while an animation is running. */
bool clock_wallpaper_is_playing(void);

/* True when a wallpaper other than the one taken last is ready. */
bool clock_wallpaper_has_update(void);

/* Hands over the ready wallpaper: CLOCK_WALLPAPER_SIZE square RGB565 pixels,
 * or NULL for none. The pixels stay valid until the next call. */
const uint8_t *clock_wallpaper_take(void);

#ifdef __cplusplus
}
#endif
