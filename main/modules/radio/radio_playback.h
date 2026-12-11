#ifndef RADIO_PLAYBACK_H
#define RADIO_PLAYBACK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    RADIO_STOPPED,
    RADIO_CONNECTING,
    RADIO_PLAYING,
    RADIO_RETRYING,
    RADIO_FAILED,
    RADIO_NO_NETWORK,
} radio_status_t;

typedef enum {
    RADIO_LIST_LOADING,
    RADIO_LIST_READY,
    /* No card, no file, a broken file or a file without usable stations. */
    RADIO_LIST_EMPTY,
} radio_list_state_t;

/* All functions are called on the UI thread and never wait for the card,
 * the network or the audio service. */

/* Creates the radio once. Safe to call repeatedly. */
void radio_playback_start(void);
/* Reads the station file again in the background. */
void radio_playback_reload(void);
/* Applies loaded lists, audio events and timeouts. Call periodically. */
void radio_playback_pump(void);
/* Changes whenever the list, the selection or the status changes. */
uint32_t radio_playback_version(void);

radio_list_state_t radio_playback_list_state(void);
size_t radio_playback_count(void);
/* Display name, valid until the next radio_playback_pump(). */
const char *radio_playback_name(size_t index);
size_t radio_playback_selected(void);
void radio_playback_select(size_t index, bool play);
/* Moves the selection by `delta` with wrap-around; keeps playing if it was. */
void radio_playback_step(int delta);
/* Starts the selected station, or stops it. */
void radio_playback_toggle(void);
/* A stop the audio service refuses is retried by radio_playback_pump(). */
void radio_playback_stop(void);
radio_status_t radio_playback_status(void);

void radio_playback_set_network(bool up);
/* Called with true while the radio drives the audio service. */
void radio_playback_set_activity_cb(void (*cb)(bool active));

#ifndef ESP_PLATFORM
/* Test hooks. */
void radio_playback_test_reset(void);
void radio_playback_test_set_sound(bool produces_sound);
void radio_playback_test_refuse_stop(bool refuse);
void radio_playback_test_advance_ms(uint32_t ms);
int radio_playback_test_stop_count(void);
#endif

#ifdef __cplusplus
}
#endif

#endif /* RADIO_PLAYBACK_H */
