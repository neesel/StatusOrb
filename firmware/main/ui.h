#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "protocol.h"
#include "pomodoro.h"

typedef enum {
    UI_BORDER_RED = 0,
    UI_BORDER_GREEN = 1,
} ui_border_t;

/* Values are persisted; swipe order is defined separately. */
typedef enum {
    UI_SCREEN_COLOR = 0, /* full-screen red / green */
    UI_SCREEN_MUSIC,     /* Spotify now playing */
    UI_SCREEN_POMO,      /* pomodoro countdown */
    UI_SCREEN_CLOCK,     /* time and date */
    UI_SCREEN_ORBIT,
    UI_SCREEN_RADIAL,
    UI_SCREEN_COUNT,
} ui_screen_t;

typedef enum {
    UI_POMO_IDLE,
    UI_POMO_RUNNING,
    UI_POMO_PAUSED,
    UI_POMO_DONE,
} ui_pomo_state_t;

typedef enum {
    UI_POMO_SET,   /* set the duration and reset */
    UI_POMO_START, /* start from full (idle/done) or resume (paused) */
    UI_POMO_PAUSE,
    UI_POMO_RESET,
} ui_pomo_cmd_t;

/* Events reported by the UI (from the LVGL task). */
typedef enum {
    UI_GESTURE_NEXT,   /* swipe left on the music screen */
    UI_GESTURE_PREV,   /* swipe right on the music screen */
    UI_GESTURE_BORDER, /* double tap, border already toggled */
    UI_GESTURE_TOGGLE, /* tap or long hold on music/visualizer: play / pause */
    UI_GESTURE_SCREEN, /* the visible screen changed (swipe or automatic) */
    UI_GESTURE_POMO,   /* the pomodoro state changed (swipe, long hold or finished) */
    UI_GESTURE_SETTINGS, /* long hold on the colour screen, pulse already toggled */
    UI_GESTURE_RESET_PAIRING,
    UI_GESTURE_PAIR_NEW,
    UI_GESTURE_CANCEL_PAIRING,
} ui_gesture_t;

typedef void (*ui_gesture_cb_t)(ui_gesture_t gesture);

typedef struct {
    ui_border_t border;
    bool pulse;
    bool flip;
    bool pomo_enabled;
    ui_screen_t screen;
    uint16_t pomo_minutes;
    uint16_t short_break_minutes;
    uint16_t long_break_minutes;
    char name[OC_NAME_MAX_BYTES + 1];
} ui_config_t;

/* Normal panel brightness; the UI dims below this only for the full-screen pulse. */
#define UI_BRIGHTNESS_PCT 80
#define UI_POMO_MIN_MINUTES 1
#define UI_POMO_MAX_MINUTES 180
#define UI_POMO_DEFAULT_MINUTES 25

/* Starts the panel and touch input with preallocated DMA-capable draw buffers. */
void ui_display_start(void);

/* Builds the screens and applies the rotation. Must be called once after ui_display_start(). */
void ui_init(const ui_config_t *config, ui_gesture_cb_t cb);
void ui_show_pairing(uint32_t passkey, bool waiting);
void ui_hide_pairing(void);
void ui_pairing_reset_result(bool success);
void ui_pairing_unavailable(void);
/* percent < 0 closes the updater overlay. */
void ui_show_ota(int percent);

/* All functions below take the LVGL lock themselves; call them from any task except LVGL callbacks. */
void ui_set_connected(bool connected);
void ui_set_devices(const char *devices);
void ui_set_pairing_available(bool available);
void ui_set_track(const char *title, const char *artist, const char *album, uint32_t duration_ms);
void ui_set_position(uint32_t position_ms, bool playing);
void ui_clear_track(void);
void ui_set_booking(const char *title, uint32_t remaining_s);

/* Returns a free RGB565 buffer (OC_SCREEN_SIZE^2) to decode the next cover into. */
uint16_t *ui_cover_back_buffer(void);
/* Shows the back buffer as the new cover and swaps buffers. */
void ui_cover_commit(void);

ui_border_t ui_get_border(void);
void ui_set_border(ui_border_t border);
bool ui_get_pulse(void);
void ui_set_pulse(bool pulse);
bool ui_get_flip(void);
void ui_set_flip(bool flip);
bool ui_get_pomo_enabled(void);
void ui_set_pomo_enabled(bool enabled);
ui_screen_t ui_get_screen(void);
const char *ui_screen_name(ui_screen_t screen);
bool ui_screen_parse(const char *name, ui_screen_t *screen);
ui_screen_t ui_screen_from_stored(uint8_t value);
bool ui_screen_step(ui_screen_t current, bool forward, bool pomo_enabled, ui_screen_t *next);
bool ui_select_screen(ui_screen_t screen);

/* The system clock must already be set (settimeofday); `offset_min` is the local offset from UTC. */
void ui_set_time_offset(int32_t offset_min);

/* `minutes` (0 = keep) is used by SET and by START from idle/done. Starting switches to the pomodoro screen. */
void ui_pomo_command(ui_pomo_cmd_t cmd, uint16_t minutes);
void ui_pomo_get(ui_pomo_state_t *state, uint32_t *duration_s, uint32_t *remaining_s, pomo_cycle_t *cycle);
void ui_pomo_configure(uint16_t focus, uint16_t short_break, uint16_t long_break);
