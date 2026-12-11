#include "radio_ui.h"
#include "radio_ui_layout.h"

#include <stdint.h>
#include <stdio.h>

#include "modules/music/music_playback.h"
#include "modules/radio/radio_playback.h"

#define RADIO_WHITE  lv_color_hex(0xF5F7FA)
#define RADIO_MUTED  lv_color_hex(0x9BA3B3)
#define RADIO_CARD   lv_color_hex(0x242936)
#define RADIO_ACCENT lv_color_hex(0x3CC9B4)
#define RADIO_WARN   lv_color_hex(0xF2A65A)

#define RADIO_SYNC_PERIOD 100
#define RADIO_MAX_ROWS    100

LV_FONT_DECLARE(esp_brookesia_font_maison_neue_book_14)
LV_FONT_DECLARE(esp_brookesia_font_maison_neue_book_16)
LV_FONT_DECLARE(esp_brookesia_font_maison_neue_book_20)

static lv_obj_t *now_playing_page;
static lv_obj_t *list_page;
static lv_obj_t *name_label;
static lv_obj_t *status_label;
static lv_obj_t *position_label;
static lv_obj_t *hint_label;
static lv_obj_t *retry_button;
static lv_obj_t *previous_button;
static lv_obj_t *play_button;
static lv_obj_t *play_symbol;
static lv_obj_t *next_button;
static lv_obj_t *list_button;
static lv_obj_t *list_view;
static lv_obj_t *rows[RADIO_MAX_ROWS];
static size_t row_count;
static uint32_t seen_version;

static lv_obj_t *make_label(lv_obj_t *parent, const char *value, const lv_font_t *font, lv_color_t color)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_label_set_text(label, value);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, color, 0);
    return label;
}

static lv_obj_t *make_centered_label(lv_obj_t *parent, const lv_font_t *font, lv_color_t color,
                                     int32_t width, int32_t y)
{
    lv_obj_t *label = make_label(parent, "", font, color);
    lv_obj_set_width(label, width);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(label, RADIO_UI_CENTER_X(width), y);
    return label;
}

static lv_obj_t *make_page(lv_obj_t *parent)
{
    lv_obj_t *page = lv_obj_create(parent);
    lv_obj_remove_style_all(page);
    lv_obj_set_size(page, RADIO_UI_PROFILE_SIZE, RADIO_UI_PROFILE_SIZE);
    lv_obj_set_pos(page, 0, 0);
    lv_obj_remove_flag(page, LV_OBJ_FLAG_SCROLLABLE);
    return page;
}

static lv_obj_t *make_control(lv_obj_t *parent, int32_t size, int32_t x, int32_t y, const char *symbol,
                              lv_color_t background, lv_opa_t opacity, lv_event_cb_t callback)
{
    lv_obj_t *button = lv_obj_create(parent);
    lv_obj_remove_style_all(button);
    lv_obj_set_size(button, size, size);
    lv_obj_set_pos(button, x, y);
    lv_obj_set_style_radius(button, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(button, background, 0);
    lv_obj_set_style_bg_opa(button, opacity, 0);
    lv_obj_set_style_bg_color(button, lv_color_lighten(background, 24), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(button, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_add_flag(button, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(button, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(button, callback, LV_EVENT_CLICKED, NULL);

    lv_obj_t *label = make_label(button, symbol, &lv_font_montserrat_24, RADIO_WHITE);
    lv_obj_center(label);
    return button;
}

static lv_obj_t *make_pill(lv_obj_t *parent, int32_t y, const char *text, lv_event_cb_t callback)
{
    lv_obj_t *pill = lv_obj_create(parent);
    lv_obj_remove_style_all(pill);
    lv_obj_set_size(pill, RADIO_UI_PILL_WIDTH, RADIO_UI_PILL_HEIGHT);
    lv_obj_set_pos(pill, RADIO_UI_CENTER_X(RADIO_UI_PILL_WIDTH), y);
    lv_obj_set_style_radius(pill, RADIO_UI_PILL_HEIGHT / 2, 0);
    lv_obj_set_style_bg_color(pill, RADIO_CARD, 0);
    lv_obj_set_style_bg_opa(pill, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(pill, lv_color_hex(0x303746), LV_STATE_PRESSED);
    lv_obj_add_flag(pill, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(pill, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(pill, callback, LV_EVENT_CLICKED, NULL);
    lv_obj_center(make_label(pill, text, &lv_font_montserrat_14, RADIO_MUTED));
    return pill;
}

static void set_hidden(lv_obj_t *object, bool hidden)
{
    if(hidden) lv_obj_add_flag(object, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_remove_flag(object, LV_OBJ_FLAG_HIDDEN);
}

static void set_text(lv_obj_t *label, const char *text)
{
    if(lv_strcmp(lv_label_get_text(label), text) != 0) lv_label_set_text(label, text);
}

static bool is_active(radio_status_t status)
{
    return status == RADIO_CONNECTING || status == RADIO_PLAYING || status == RADIO_RETRYING;
}

static const char *status_text(radio_status_t status)
{
    switch(status) {
    case RADIO_CONNECTING: return "Connecting...";
    case RADIO_PLAYING: return "Playing";
    case RADIO_RETRYING: return "Retrying...";
    case RADIO_FAILED: return "Can't play";
    case RADIO_NO_NETWORK: return "No network";
    case RADIO_STOPPED: break;
    }
    return "Stopped";
}

static void select_station_cb(lv_event_t *event)
{
    radio_playback_select((size_t)(uintptr_t)lv_event_get_user_data(event), true);
    radio_ui_show_now_playing();
}

/* Rebuilds the station rows; only called while the list page is shown. */
static void rebuild_rows(void)
{
    lv_obj_clean(list_view);
    row_count = radio_playback_count();
    if(row_count > RADIO_MAX_ROWS) row_count = RADIO_MAX_ROWS;
    const size_t selected = radio_playback_selected();
    for(size_t i = 0; i < row_count; i++) {
        lv_obj_t *row = lv_obj_create(list_view);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, RADIO_UI_ROW_WIDTH, RADIO_UI_ROW_HEIGHT);
        lv_obj_set_pos(row, (RADIO_UI_LIST_VIEW_WIDTH - RADIO_UI_ROW_WIDTH) / 2,
                       RADIO_UI_SCALE(2) + (int32_t)i * (RADIO_UI_ROW_HEIGHT + RADIO_UI_ROW_GAP));
        lv_obj_set_style_radius(row, RADIO_UI_SCALE(12), 0);
        lv_obj_set_style_bg_color(row, RADIO_CARD, 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(row, lv_color_hex(0x303746), LV_STATE_PRESSED);
        lv_obj_set_style_border_width(row, RADIO_UI_SCALE(1), 0);
        lv_obj_set_style_border_color(row, RADIO_ACCENT, 0);
        lv_obj_set_style_border_opa(row, i == selected ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_event_cb(row, select_station_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)i);
        rows[i] = row;

        lv_obj_t *name = make_label(row, radio_playback_name(i), &esp_brookesia_font_maison_neue_book_16,
                                    i == selected ? RADIO_ACCENT : RADIO_WHITE);
        lv_obj_set_width(name, RADIO_UI_ROW_WIDTH - RADIO_UI_SCALE(28));
        lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
        lv_obj_align(name, LV_ALIGN_LEFT_MID, RADIO_UI_SCALE(14), 0);
    }
    if(selected < row_count) lv_obj_scroll_to_view(rows[selected], LV_ANIM_OFF);
}

static void refresh(void)
{
    const radio_list_state_t list_state = radio_playback_list_state();
    const radio_status_t status = radio_playback_status();
    const size_t count = radio_playback_count();
    const bool has_stations = list_state == RADIO_LIST_READY && count > 0;
    const bool show_hint = list_state == RADIO_LIST_EMPTY && !is_active(status);

    set_hidden(hint_label, !show_hint);
    set_hidden(retry_button, !show_hint);
    set_hidden(name_label, show_hint);
    set_hidden(status_label, show_hint);
    set_hidden(position_label, !has_stations);
    set_hidden(previous_button, !has_stations);
    set_hidden(next_button, !has_stations);
    set_hidden(list_button, !has_stations);
    set_hidden(play_button, show_hint || (!has_stations && !is_active(status)));

    if(has_stations) {
        char position[24];
        const size_t selected = radio_playback_selected();
        set_text(name_label, radio_playback_name(selected));
        snprintf(position, sizeof(position), "%u / %u", (unsigned)(selected + 1), (unsigned)count);
        set_text(position_label, position);
    } else if(list_state == RADIO_LIST_LOADING) {
        set_text(name_label, "Radio");
    }
    set_text(status_label, list_state == RADIO_LIST_LOADING ? "Loading..." : status_text(status));
    lv_obj_set_style_text_color(status_label,
                                status == RADIO_FAILED || status == RADIO_NO_NETWORK ? RADIO_WARN :
                                status == RADIO_PLAYING ? RADIO_ACCENT : RADIO_MUTED, 0);
    set_text(play_symbol, is_active(status) ? LV_SYMBOL_STOP : LV_SYMBOL_PLAY);

    if(radio_ui_is_list_visible()) {
        if(has_stations) rebuild_rows();
        else radio_ui_show_now_playing();
    }
}

static void sync_timer_cb(lv_timer_t *timer)
{
    LV_UNUSED(timer);
    radio_playback_pump();
    /* Rows are only kept while the list is shown; they are freed here, outside their own events. */
    if(row_count > 0 && !radio_ui_is_list_visible()) {
        lv_obj_clean(list_view);
        row_count = 0;
    }
    const uint32_t version = radio_playback_version();
    if(version == seen_version) return;
    seen_version = version;
    refresh();
}

static void toggle_cb(lv_event_t *event)
{
    LV_UNUSED(event);
    radio_playback_toggle();
}

static void previous_cb(lv_event_t *event)
{
    LV_UNUSED(event);
    radio_playback_step(-1);
}

static void next_cb(lv_event_t *event)
{
    LV_UNUSED(event);
    radio_playback_step(1);
}

static void retry_cb(lv_event_t *event)
{
    LV_UNUSED(event);
    radio_playback_reload();
}

static void show_list_cb(lv_event_t *event)
{
    LV_UNUSED(event);
    radio_ui_show_list();
}

static void show_now_playing_cb(lv_event_t *event)
{
    LV_UNUSED(event);
    radio_ui_show_now_playing();
}

static void screen_loaded_cb(lv_event_t *event)
{
    LV_UNUSED(event);
    radio_playback_reload();
}

static void screen_unload_cb(lv_event_t *event)
{
    LV_UNUSED(event);
    radio_playback_stop();
}

/* Music must not react to audio events caused by the radio. */
static void activity_cb(bool active)
{
    music_playback_set_events_enabled(!active);
}

static void build_now_playing_page(lv_obj_t *parent)
{
    lv_obj_t *title = make_centered_label(parent, &esp_brookesia_font_maison_neue_book_20, RADIO_ACCENT,
                                          RADIO_UI_STATUS_WIDTH, RADIO_UI_TITLE_Y);
    lv_label_set_text(title, "Radio");

    name_label = make_centered_label(parent, &esp_brookesia_font_maison_neue_book_20, RADIO_WHITE,
                                     RADIO_UI_NAME_WIDTH, RADIO_UI_NAME_Y);
    lv_label_set_long_mode(name_label, LV_LABEL_LONG_SCROLL_CIRCULAR);
    status_label = make_centered_label(parent, &esp_brookesia_font_maison_neue_book_16, RADIO_MUTED,
                                       RADIO_UI_STATUS_WIDTH, RADIO_UI_STATUS_Y);
    position_label = make_centered_label(parent, &esp_brookesia_font_maison_neue_book_14, RADIO_MUTED,
                                         RADIO_UI_STATUS_WIDTH, RADIO_UI_POSITION_Y);
    hint_label = make_centered_label(parent, &esp_brookesia_font_maison_neue_book_16, RADIO_MUTED,
                                     RADIO_UI_HINT_WIDTH, RADIO_UI_HINT_Y);
    lv_label_set_text(hint_label, "No stations found.\nCopy stations.json\nto /sdcard/radio");

    previous_button = make_control(parent, RADIO_UI_STEP_BUTTON_SIZE, RADIO_UI_PREVIOUS_X, RADIO_UI_STEP_BUTTON_Y,
                                   LV_SYMBOL_PREV, RADIO_CARD, LV_OPA_TRANSP, previous_cb);
    play_button = make_control(parent, RADIO_UI_PLAY_BUTTON_SIZE, RADIO_UI_PLAY_X, RADIO_UI_PLAY_BUTTON_Y,
                               LV_SYMBOL_PLAY, RADIO_ACCENT, LV_OPA_COVER, toggle_cb);
    play_symbol = lv_obj_get_child(play_button, 0);
    next_button = make_control(parent, RADIO_UI_STEP_BUTTON_SIZE, RADIO_UI_NEXT_X, RADIO_UI_STEP_BUTTON_Y,
                               LV_SYMBOL_NEXT, RADIO_CARD, LV_OPA_TRANSP, next_cb);
    list_button = make_pill(parent, RADIO_UI_PILL_Y, "Stations  " LV_SYMBOL_LIST, show_list_cb);
    retry_button = make_pill(parent, RADIO_UI_RETRY_Y, "Retry  " LV_SYMBOL_REFRESH, retry_cb);
}

static void build_list_page(lv_obj_t *parent)
{
    lv_obj_t *navigation = lv_obj_create(parent);
    lv_obj_remove_style_all(navigation);
    lv_obj_set_size(navigation, RADIO_UI_LIST_NAV_WIDTH, RADIO_UI_LIST_NAV_HEIGHT);
    lv_obj_set_pos(navigation, RADIO_UI_CENTER_X(RADIO_UI_LIST_NAV_WIDTH), RADIO_UI_LIST_NAV_Y);
    lv_obj_set_flex_flow(navigation, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(navigation, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(navigation, RADIO_UI_SCALE(7), 0);
    lv_obj_set_style_opa(navigation, LV_OPA_60, LV_STATE_PRESSED);
    lv_obj_add_flag(navigation, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(navigation, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(navigation, show_now_playing_cb, LV_EVENT_CLICKED, NULL);
    make_label(navigation, LV_SYMBOL_LEFT, &lv_font_montserrat_24, RADIO_ACCENT);
    make_label(navigation, "Radio", &esp_brookesia_font_maison_neue_book_20, RADIO_ACCENT);

    list_view = lv_obj_create(parent);
    lv_obj_remove_style_all(list_view);
    lv_obj_set_size(list_view, RADIO_UI_LIST_VIEW_WIDTH, RADIO_UI_LIST_VIEW_HEIGHT);
    lv_obj_set_pos(list_view, RADIO_UI_CENTER_X(RADIO_UI_LIST_VIEW_WIDTH), RADIO_UI_LIST_VIEW_Y);
    lv_obj_set_scroll_dir(list_view, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(list_view, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(list_view, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_pad_bottom(list_view, RADIO_UI_SCALE(60), 0);
}

void radio_ui_create(lv_obj_t *parent)
{
    row_count = 0;
    seen_version = 0;

    radio_playback_set_activity_cb(activity_cb);
    radio_playback_start();

    now_playing_page = make_page(parent);
    list_page = make_page(parent);
    build_now_playing_page(now_playing_page);
    build_list_page(list_page);
    lv_obj_add_flag(list_page, LV_OBJ_FLAG_HIDDEN);
    refresh();
    /* Quick Settings is an overlay and does not unload the underlying screen. */
    lv_obj_add_event_cb(lv_obj_get_screen(parent), screen_loaded_cb, LV_EVENT_SCREEN_LOAD_START, NULL);
    lv_obj_add_event_cb(lv_obj_get_screen(parent), screen_unload_cb, LV_EVENT_SCREEN_UNLOAD_START, NULL);
    lv_timer_create(sync_timer_cb, RADIO_SYNC_PERIOD, NULL);
}

void radio_ui_show_now_playing(void)
{
    lv_obj_add_flag(list_page, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(now_playing_page, LV_OBJ_FLAG_HIDDEN);
}

void radio_ui_show_list(void)
{
    /* A list that finished loading is applied before it is shown. */
    radio_playback_pump();
    if(radio_playback_list_state() != RADIO_LIST_READY || radio_playback_count() == 0) return;
    lv_obj_add_flag(now_playing_page, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(list_page, LV_OBJ_FLAG_HIDDEN);
    rebuild_rows();
}

bool radio_ui_is_list_visible(void)
{
    return list_page != NULL && !lv_obj_has_flag(list_page, LV_OBJ_FLAG_HIDDEN);
}

const char *radio_ui_get_name_text(void)
{
    return lv_label_get_text(name_label);
}

const char *radio_ui_get_status_text(void)
{
    return lv_label_get_text(status_label);
}

bool radio_ui_is_empty_hint_visible(void)
{
    return !lv_obj_has_flag(hint_label, LV_OBJ_FLAG_HIDDEN);
}
