#include "ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "bsp/esp32_s3_touch_amoled_1_32.h"
#include "bsp/touch.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "lvgl.h"
#include "protocol.h"
#include "visualizer.h"

LV_FONT_DECLARE(oc_font_title);
LV_FONT_DECLARE(oc_font_body);
LV_FONT_DECLARE(oc_font_small);
LV_FONT_DECLARE(oc_font_clock);

static const char *TAG = "ui";
static lv_indev_t *s_input;

#define N OC_SCREEN_SIZE
#define BORDER_WIDTH 15
#define PULSE_MS 900
#define PULSE_MIN_OPA LV_OPA_20
#define STARTUP_MS 5000
#define STARTUP_FADE_MS 1000
#define LOGO_GLOW_PAD 16
#define LOGO_TEXT "STATUSORB"
#define RESET_PAIRING_HOLD_MS 3000
#define TOUCH_POLL_MS 15
#define DISPLAY_BUFFER_ROWS 20

/* Touch gesture thresholds (pixels / milliseconds). */
#define SWIPE_MIN 70
#define TAP_MAX_MOVE 35
#define TAP_MAX_MS 450
#define DOUBLE_TAP_MS 600 /* first release -> second release */
#define DOUBLE_TAP_MAX_DIST 90
#define LONG_PRESS_MS 700

/* On the music screen, after this long without playback the info is replaced by the full-screen colour. */
#define IDLE_AFTER_US (10 * 1000 * 1000LL)
/* The full-screen colour is static; it pulses via the panel's own brightness (no redraw, no tearing). */
#define FILL_PULSE_MIN_PCT 20

#define COLOR_RED lv_color_hex(0xE0161E)
#define COLOR_GREEN lv_color_hex(0x16C84A)
#define COLOR_BG lv_color_hex(0x0B0B0F)
#define COLOR_DIM lv_color_hex(0xA8A8B0)

static struct {
    /* Screen containers (transparent, not clickable: touches reach the screen object). */
    lv_obj_t *music;
    lv_obj_t *pomo;
    lv_obj_t *clock;
    lv_obj_t *startup;
    lv_obj_t *waiting;
    lv_obj_t *logo_title;
    lv_obj_t *logo_glow;
    lv_draw_buf_t *logo_glow_buf;
    lv_obj_t *startup_hint;
    lv_obj_t *pairing;
    lv_obj_t *pairing_code;
    lv_obj_t *pairing_hint;
    lv_obj_t *info;
    lv_obj_t *info_devices;
    lv_obj_t *info_pair;
    lv_obj_t *info_pair_notice;
    bool info_visible;
    bool pairing_available;
    uint32_t info_tick;
    bool info_hold;
    bool pairing_visible;
    bool pairing_waiting;
    bool startup_pressed;
    bool startup_reset_sent;
    bool startup_reset_done;

    /* music */
    lv_obj_t *cover;
    lv_obj_t *placeholder;
    lv_obj_t *title;
    lv_obj_t *artist;
    lv_obj_t *album;
    lv_obj_t *bar;
    lv_obj_t *elapsed;
    lv_obj_t *remaining;

    /* pomodoro */
    lv_obj_t *pomo_arc;
    lv_obj_t *pomo_state;
    lv_obj_t *pomo_time;
    lv_obj_t *pomo_hint;

    /* clock */
    lv_obj_t *clock_time;
    lv_obj_t *clock_date;

    lv_obj_t *icon; /* pause / gesture feedback, top-most */
    lv_obj_t *ota;
    lv_obj_t *ota_progress;
    bool ota_visible;
    lv_obj_t *ring;
    lv_obj_t *fill; /* full-screen colour */
    lv_obj_t *booking;
    lv_obj_t *booking_title;
    lv_obj_t *booking_time;
    int64_t booking_end_us;
    int64_t booking_expires_us;
    uint32_t booking_shown_s;

    uint16_t *cover_buf[2];
    lv_image_dsc_t cover_dsc[2];
    int cover_front; /* index shown, -1 = none */

    bool connected;
    bool has_track;
    bool playing;
    uint32_t duration_ms;
    uint32_t position_ms;
    int64_t position_at_us;
    uint32_t shown_elapsed_s;
    uint32_t shown_remaining_s;

    ui_border_t border;
    bool pulse;
    bool flip;
    bool pomo_enabled;
    ui_screen_t screen;
    ui_gesture_cb_t gesture_cb;
    int64_t not_playing_since_us; /* 0 while playing or disconnected */
    bool idle;

    struct {
        ui_pomo_state_t state;
        uint32_t duration_s;
        uint32_t remaining_s; /* while not running */
        int64_t end_at_us;    /* while running */
        uint32_t shown_s;
    } pomodoro;
    pomo_cycle_t cycle;

    bool time_synced;
    int32_t offset_min;
    int64_t clock_shown_minute;

    lv_point_t press_point;
    uint32_t press_tick;
    bool long_pressed; /* current touch already handled as a long hold */
    uint32_t last_tap_tick;
    lv_point_t last_tap_point;
    lv_timer_t *tap_timer;
    bool tap_pending;
    ui_screen_t tap_screen;
} s;

/* ---------- helpers ---------- */

static void format_time(char *buf, size_t len, uint32_t seconds, bool negative)
{
    const uint32_t h = seconds / 3600;
    const uint32_t m = (seconds / 60) % 60;
    const uint32_t sec = seconds % 60;
    if (h > 0) {
        snprintf(buf, len, "%s%lu:%02lu:%02lu", negative ? "-" : "", (unsigned long)h, (unsigned long)m,
                 (unsigned long)sec);
    } else {
        snprintf(buf, len, "%s%lu:%02lu", negative ? "-" : "", (unsigned long)m, (unsigned long)sec);
    }
}

static uint32_t current_position_ms(void)
{
    uint64_t pos = s.position_ms;
    if (s.playing) {
        pos += (uint64_t)(esp_timer_get_time() - s.position_at_us) / 1000;
    }
    if (s.duration_ms && pos > s.duration_ms) {
        pos = s.duration_ms;
    }
    return (uint32_t)pos;
}

static void set_visible(lv_obj_t *obj, bool visible)
{
    if (visible) {
        lv_obj_remove_flag(obj, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
    }
}

static void emit(ui_gesture_t g)
{
    if (s.gesture_cb) {
        s.gesture_cb(g);
    }
}

/* ---------- music ---------- */

static void update_time(bool force)
{
    const bool show = s.has_track && s.duration_ms > 0;
    set_visible(s.bar, show);
    set_visible(s.elapsed, show);
    set_visible(s.remaining, show);
    if (!show) {
        return;
    }

    const uint32_t pos = current_position_ms();
    const uint32_t elapsed_s = pos / 1000;
    const uint32_t remaining_s = (s.duration_ms - pos + 999) / 1000;
    if (!force && elapsed_s == s.shown_elapsed_s && remaining_s == s.shown_remaining_s) {
        return;
    }
    s.shown_elapsed_s = elapsed_s;
    s.shown_remaining_s = remaining_s;

    char buf[16];
    format_time(buf, sizeof(buf), elapsed_s, false);
    lv_label_set_text(s.elapsed, buf);
    format_time(buf, sizeof(buf), remaining_s, true);
    lv_label_set_text(s.remaining, buf);
    lv_bar_set_value(s.bar, (int32_t)((uint64_t)pos * 1000 / s.duration_ms), LV_ANIM_OFF);
}

static void update_icon(void)
{
    lv_anim_delete(s.icon, NULL);
    const bool paused = !s.ota_visible && s.screen == UI_SCREEN_MUSIC && s.has_track && !s.playing && !s.idle;
    lv_label_set_text(s.icon, LV_SYMBOL_PAUSE);
    lv_obj_set_style_opa(s.icon, LV_OPA_70, 0);
    set_visible(s.icon, paused);
}

static void refresh_texts(void)
{
    if (!s.connected) {
        lv_label_set_text(s.title, OC_DEVICE_NAME);
        lv_label_set_text(s.artist, "Waiting for connection...");
        lv_label_set_text(s.album, "");
    } else if (!s.has_track) {
        lv_label_set_text(s.title, "Nothing playing");
        lv_label_set_text(s.artist, "Start Spotify on your phone");
        lv_label_set_text(s.album, "");
    }
    set_visible(s.placeholder, s.cover_front < 0 || !s.has_track);
    set_visible(s.cover, s.cover_front >= 0 && s.has_track);
    update_icon();
    update_time(true);
}

/* ---------- pomodoro ---------- */

static uint32_t pomo_remaining(void)
{
    if (s.pomodoro.state != UI_POMO_RUNNING) {
        return s.pomodoro.remaining_s;
    }
    const int64_t left = s.pomodoro.end_at_us - esp_timer_get_time();
    return left <= 0 ? 0 : (uint32_t)((left + 999999) / 1000000);
}

static void pomo_show_time(uint32_t rem)
{
    char buf[16];
    snprintf(buf, sizeof(buf), "%lu:%02lu", (unsigned long)(rem / 60), (unsigned long)(rem % 60));
    lv_label_set_text(s.pomo_time, buf);
    const uint32_t d = s.pomodoro.duration_s;
    lv_arc_set_value(s.pomo_arc, d ? (int32_t)((uint64_t)rem * 1000 / d) : 0);
    s.pomodoro.shown_s = rem;
}

static void pomo_show_state(void)
{
    static const char *const phases[] = {"Focus", "Short break", "Long break"};
    static const char *const hints[] = {"Swipe left to start", "Hold to pause", "Swipe left to resume",
                                        "Swipe left for next"};
    lv_label_set_text_fmt(s.pomo_state, "%s%s %u/4", s.pomodoro.state == UI_POMO_DONE ? "Next: " : "",
                         phases[s.cycle.phase], s.cycle.round);
    lv_label_set_text(s.pomo_hint, hints[s.pomodoro.state]);
    lv_obj_set_style_text_color(s.pomo_time, s.pomodoro.state == UI_POMO_PAUSED ? COLOR_DIM : lv_color_white(), 0);
    pomo_show_time(pomo_remaining());
}

static void set_screen(ui_screen_t screen);
static void apply_border(void);

/* Called from the tick: redraws the countdown each second and detects the end. */
static void update_pomo(void)
{
    const uint32_t rem = pomo_remaining();
    if (s.pomodoro.state == UI_POMO_RUNNING && rem == 0) {
        ESP_LOGI(TAG, "pomodoro done");
        const bool completed = pomo_cycle_advance(&s.cycle);
        s.pomodoro.state = completed ? UI_POMO_DONE : UI_POMO_RUNNING;
        s.pomodoro.duration_s = s.cycle.minutes[s.cycle.phase] * 60u;
        s.pomodoro.remaining_s = s.pomodoro.duration_s;
        if (!completed) s.pomodoro.end_at_us = esp_timer_get_time() + (int64_t)s.pomodoro.duration_s * 1000000;
        pomo_show_state();
        apply_border();
        set_screen(UI_SCREEN_POMO);
        emit(UI_GESTURE_POMO);
        return;
    }
    if (rem != s.pomodoro.shown_s) {
        pomo_show_time(rem);
    }
}

static void pomo_do(ui_pomo_cmd_t cmd, uint16_t minutes)
{
    if (minutes) {
        minutes = LV_CLAMP(UI_POMO_MIN_MINUTES, minutes, UI_POMO_MAX_MINUTES);
    }
    const int64_t now = esp_timer_get_time();
    switch (cmd) {
    case UI_POMO_SET:
        if (minutes) {
            s.cycle.minutes[s.cycle.phase] = minutes;
            s.pomodoro.duration_s = minutes * 60u;
        }
        s.pomodoro.state = UI_POMO_IDLE;
        s.pomodoro.remaining_s = s.pomodoro.duration_s;
        break;
    case UI_POMO_START:
        if (s.pomodoro.state == UI_POMO_RUNNING) {
            break;
        }
        if (s.pomodoro.state != UI_POMO_PAUSED) {
            if (minutes) {
                s.cycle.minutes[s.cycle.phase] = minutes;
                s.pomodoro.duration_s = minutes * 60u;
            }
            s.pomodoro.remaining_s = s.pomodoro.duration_s;
        }
        s.pomodoro.end_at_us = now + (int64_t)s.pomodoro.remaining_s * 1000000;
        s.pomodoro.state = UI_POMO_RUNNING;
        break;
    case UI_POMO_PAUSE:
        if (s.pomodoro.state == UI_POMO_RUNNING) {
            s.pomodoro.remaining_s = pomo_remaining();
            s.pomodoro.state = UI_POMO_PAUSED;
        }
        break;
    case UI_POMO_RESET:
        s.cycle.phase = POMO_FOCUS;
        s.cycle.round = 1;
        s.pomodoro.duration_s = s.cycle.minutes[POMO_FOCUS] * 60u;
        s.pomodoro.state = UI_POMO_IDLE;
        s.pomodoro.remaining_s = s.pomodoro.duration_s;
        break;
    }
    pomo_show_state();
    apply_border();
}

/* ---------- clock ---------- */

static void update_clock(bool force)
{
    if (!s.time_synced) {
        if (force) {
            lv_label_set_text(s.clock_time, "--:--");
            lv_label_set_text(s.clock_date, "Connect to set the time");
        }
        return;
    }
    const time_t local = time(NULL) + (time_t)s.offset_min * 60;
    const int64_t minute = (int64_t)local / 60;
    if (!force && minute == s.clock_shown_minute) {
        return;
    }
    s.clock_shown_minute = minute;

    static const char *const days[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    static const char *const months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                         "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    struct tm tm;
    gmtime_r(&local, &tm);
    char buf[32];
    snprintf(buf, sizeof(buf), "%02d:%02d", tm.tm_hour, tm.tm_min);
    lv_label_set_text(s.clock_time, buf);
    snprintf(buf, sizeof(buf), "%s %d %s", days[tm.tm_wday % 7], tm.tm_mday, months[tm.tm_mon % 12]);
    lv_label_set_text(s.clock_date, buf);
}

/* ---------- colour, pulse, screens ---------- */

static bool fill_shown(void)
{
    return s.connected && !s.startup && !s.pairing_visible && !s.info_visible && !s.ota_visible &&
           (s.screen == UI_SCREEN_COLOR || (s.screen == UI_SCREEN_MUSIC && s.idle));
}

static void ring_opa_cb(void *obj, int32_t v)
{
    lv_obj_set_style_border_opa(obj, (lv_opa_t)v, 0);
}

static void brightness_cb(void *var, int32_t pct)
{
    static int32_t last = -1;
    if (pct != last) {
        last = pct;
        bsp_display_brightness_set((int)pct);
    }
}

static void start_pulse(lv_obj_t *obj, lv_anim_exec_xcb_t cb, int32_t from, int32_t to)
{
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, obj);
    lv_anim_set_exec_cb(&a, cb);
    lv_anim_set_values(&a, from, to);
    lv_anim_set_duration(&a, PULSE_MS);
    lv_anim_set_playback_duration(&a, PULSE_MS);
    lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
    lv_anim_start(&a);
}

/* Pulses the panel brightness only while the full-screen colour is showing; otherwise restores it. */
static void update_fill_pulse(void)
{
    const bool pulse = s.pulse && fill_shown();
    const bool running = lv_anim_get(s.fill, brightness_cb) != NULL;
    if (pulse == running) {
        return;
    }
    if (!pulse) {
        lv_anim_delete(s.fill, brightness_cb);
        brightness_cb(NULL, UI_BRIGHTNESS_PCT);
        return;
    }
    start_pulse(s.fill, brightness_cb, UI_BRIGHTNESS_PCT, FILL_PULSE_MIN_PCT);
}

static ui_border_t displayed_border(void)
{
    const pomo_color_t color = pomo_color(s.cycle.phase, s.pomodoro.state == UI_POMO_RUNNING);
    if (color == POMO_COLOR_RED) return UI_BORDER_RED;
    if (color == POMO_COLOR_GREEN) return UI_BORDER_GREEN;
    return s.border;
}

static void update_booking(void);

static void apply_border(void)
{
    const lv_color_t c = displayed_border() == UI_BORDER_GREEN ? COLOR_GREEN : COLOR_RED;
    lv_obj_set_style_bg_color(s.fill, c, 0);
    lv_obj_set_style_border_color(s.ring, c, 0);
    lv_anim_delete(s.ring, ring_opa_cb);
    lv_obj_set_style_border_opa(s.ring, LV_OPA_COVER, 0);
    if (s.pulse) {
        start_pulse(s.ring, ring_opa_cb, LV_OPA_COVER, PULSE_MIN_OPA);
    }
    update_fill_pulse();
    update_booking();
}

static void update_booking(void)
{
    const int64_t now = esp_timer_get_time();
    const bool active = s.connected && displayed_border() == UI_BORDER_RED &&
        now < s.booking_end_us && now < s.booking_expires_us;
    set_visible(s.booking, active && fill_shown());
    if (!active) return;
    const uint32_t remaining = (uint32_t)((s.booking_end_us - now + 999999) / 1000000);
    if (remaining != s.booking_shown_s) {
        char text[24];
        snprintf(text, sizeof(text), "%02lu:%02lu:%02lu", (unsigned long)(remaining / 3600),
                 (unsigned long)(remaining / 60 % 60), (unsigned long)(remaining % 60));
        lv_label_set_text(s.booking_time, text);
        s.booking_shown_s = remaining;
    }
}

static void logo_anim_cb(void *obj, int32_t elapsed)
{
    const lv_color_t red = lv_color_hex(0xFF3038);
    const lv_color_t green = lv_color_hex(0x30FF70);
    lv_color_t color;
    if (elapsed <= 1000) {
        color = red;
    } else if (elapsed <= 2500) {
        color = lv_color_mix(green, red, (elapsed - 1000) * LV_OPA_COVER / 1500);
    } else if (elapsed <= STARTUP_MS - STARTUP_FADE_MS) {
        color = lv_color_mix(lv_color_white(), green, (elapsed - 2500) * LV_OPA_COVER / 1500);
    } else {
        color = lv_color_white();
    }

    lv_opa_t opa = LV_OPA_COVER;
    if (elapsed > STARTUP_MS - STARTUP_FADE_MS) {
        opa = (STARTUP_MS - elapsed) * LV_OPA_COVER / STARTUP_FADE_MS;
    }
    if (s.startup && (s.startup_pressed || s.startup_reset_sent)) {
        color = lv_color_white();
        opa = LV_OPA_COVER;
    }
    lv_obj_set_style_text_color(s.logo_title, color, 0);
    lv_obj_set_style_text_opa(s.logo_title, opa, 0);
    if (s.logo_glow) {
        lv_obj_set_style_image_recolor(s.logo_glow, color, 0);
        lv_obj_set_style_image_opa(s.logo_glow, opa * LV_OPA_80 / LV_OPA_COVER, 0);
    }
}

static void start_logo_anim(lv_obj_t *page, bool repeat)
{
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, page);
    lv_anim_set_exec_cb(&a, logo_anim_cb);
    lv_anim_set_values(&a, 0, STARTUP_MS);
    lv_anim_set_duration(&a, STARTUP_MS);
    lv_anim_set_path_cb(&a, lv_anim_path_linear);
    if (repeat) lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    lv_anim_start(&a);
}

static void update_waiting(void)
{
    const bool waiting = !s.startup && !s.connected && !s.pairing_visible && !s.info_visible && !s.ota_visible;
    if (waiting == !lv_obj_has_flag(s.waiting, LV_OBJ_FLAG_HIDDEN)) return;
    set_visible(s.waiting, waiting);
    lv_anim_delete(s.waiting, logo_anim_cb);
    if (waiting) start_logo_anim(s.waiting, true);
    ESP_LOGI(TAG, "Waiting glow %s", waiting ? "started" : "stopped");
}

static void cancel_pending_tap(void)
{
    s.last_tap_tick = 0;
    s.tap_pending = false;
    if (s.tap_timer) lv_timer_pause(s.tap_timer);
}

/* The fill is opaque and above the screen containers, so hidden pages cost nothing to render. */
static void apply_screen(void)
{
    const bool ready = !s.startup && s.connected && !s.pairing_visible && !s.info_visible && !s.ota_visible;
    if (!ready) cancel_pending_tap();
    const bool fill = fill_shown();
    update_waiting();
    set_visible(s.fill, fill);
    set_visible(s.ring, ready && !fill);
    set_visible(s.music, ready && s.screen == UI_SCREEN_MUSIC && !s.idle);
    set_visible(s.pomo, ready && s.screen == UI_SCREEN_POMO);
    set_visible(s.clock, ready && s.screen == UI_SCREEN_CLOCK);
    visualizer_show(s.screen, ready && s.screen >= UI_SCREEN_ORBIT);
    update_icon();
    update_booking();
    update_fill_pulse();
    if (s.screen == UI_SCREEN_CLOCK) {
        update_clock(true);
    }
}

static void set_screen(ui_screen_t screen)
{
    if (screen == s.screen) {
        return;
    }
    cancel_pending_tap();
    ESP_LOGI(TAG, "screen %s", ui_screen_name(screen));
    s.screen = screen;
    if (screen == UI_SCREEN_MUSIC && s.connected && !s.playing) {
        s.idle = false;
        s.not_playing_since_us = esp_timer_get_time();
    }
    apply_screen();
    emit(UI_GESTURE_SCREEN);
}

static void apply_flip(void)
{
    /* Default (desk) orientation is upside down; LVGL rotates the touch coordinates accordingly. */
    bsp_display_rotate(lv_display_get_default(), s.flip ? LV_DISPLAY_ROTATION_0 : LV_DISPLAY_ROTATION_180);
    lv_obj_invalidate(lv_screen_active());
}

/* Idle = client connected but nothing playing (paused or no track) for IDLE_AFTER_US. Call with the lock held. */
static void update_idle(void)
{
    const int64_t now = esp_timer_get_time();
    if (s.connected && !s.playing) {
        if (!s.not_playing_since_us) {
            s.not_playing_since_us = now;
        }
    } else {
        s.not_playing_since_us = 0;
    }
    const bool idle = s.not_playing_since_us && now - s.not_playing_since_us >= IDLE_AFTER_US;
    if (idle == s.idle) {
        return;
    }
    s.idle = idle;
    ESP_LOGI(TAG, "%s idle", idle ? "entering" : "leaving");
    apply_screen();
}

/* ---------- gestures ---------- */

static void icon_opa_cb(void *obj, int32_t v)
{
    lv_obj_set_style_opa(obj, (lv_opa_t)v, 0);
}

static void icon_done_cb(lv_anim_t *a)
{
    update_icon();
}

static void flash_icon(const char *symbol)
{
    lv_anim_delete(s.icon, NULL);
    lv_label_set_text(s.icon, symbol);
    set_visible(s.icon, true);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s.icon);
    lv_anim_set_exec_cb(&a, icon_opa_cb);
    lv_anim_set_values(&a, LV_OPA_COVER, LV_OPA_TRANSP);
    lv_anim_set_duration(&a, 700);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_in);
    lv_anim_set_completed_cb(&a, icon_done_cb);
    lv_anim_start(&a);
}

static void toggle_playback(void)
{
    flash_icon(s.playing ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
    emit(UI_GESTURE_TOGGLE);
}

static void finish_pending_tap(void)
{
    const bool toggle = s.tap_pending && s.connected && !s.startup && !s.pairing_visible &&
        !s.info_visible && s.screen == s.tap_screen;
    cancel_pending_tap();
    if (toggle) {
        ESP_LOGI(TAG, "tap -> play/pause");
        toggle_playback();
    }
}

static void tap_timer_cb(lv_timer_t *timer)
{
    finish_pending_tap();
}

static void long_hold(void)
{
    if (s.screen == UI_SCREEN_MUSIC || s.screen >= UI_SCREEN_ORBIT) {
        ESP_LOGI(TAG, "long hold -> play/pause");
        toggle_playback();
    } else if (s.screen == UI_SCREEN_POMO && s.pomodoro.state == UI_POMO_RUNNING) {
        pomo_do(UI_POMO_PAUSE, 0);
        flash_icon(LV_SYMBOL_PAUSE);
        ESP_LOGI(TAG, "long hold -> pomodoro state %d", s.pomodoro.state);
        emit(UI_GESTURE_POMO);
    } else if (s.screen == UI_SCREEN_COLOR) {
        s.pulse = !s.pulse;
        apply_border();
        ESP_LOGI(TAG, "long hold -> pulse %d", s.pulse);
        emit(UI_GESTURE_SETTINGS);
    }
}

static void touch_event_cb(lv_event_t *e)
{
    if (s.ota_visible) return;
    const lv_event_code_t code = lv_event_get_code(e);
    if (s.startup) {
        if (code == LV_EVENT_PRESSED) {
            s.startup_pressed = true;
            s.press_tick = lv_tick_get();
            logo_anim_cb(s.startup, 0);
        } else if (code == LV_EVENT_RELEASED) {
            s.startup_pressed = false;
        } else if (code == LV_EVENT_PRESSING && s.startup_pressed && !s.startup_reset_sent &&
                   lv_tick_elaps(s.press_tick) >= RESET_PAIRING_HOLD_MS) {
            s.startup_reset_sent = true;
            lv_label_set_text(s.startup_hint, "Clearing paired devices...");
            emit(UI_GESTURE_RESET_PAIRING);
        }
        return;
    }
    if (s.pairing_visible) {
        if (s.pairing_waiting && code == LV_EVENT_RELEASED) {
            s.pairing_waiting = false;
            emit(UI_GESTURE_CANCEL_PAIRING);
        }
        return;
    }
    lv_indev_t *indev = lv_indev_active();
    if (!indev) {
        return;
    }
    lv_point_t p;
    lv_indev_get_point(indev, &p);

    if (s.info_visible) {
        if (code == LV_EVENT_PRESSED) {
            s.press_point = p;
            s.press_tick = lv_tick_get();
        }
        if (code == LV_EVENT_RELEASED && !s.long_pressed) {
            lv_area_t area;
            lv_obj_get_coords(s.info_pair, &area);
            lv_area_increase(&area, 12, 12);
            const bool pair_tap = s.pairing_available && lv_tick_elaps(s.press_tick) <= TAP_MAX_MS &&
                s.press_point.x >= area.x1 && s.press_point.x <= area.x2 &&
                s.press_point.y >= area.y1 && s.press_point.y <= area.y2 &&
                p.x >= area.x1 && p.x <= area.x2 && p.y >= area.y1 && p.y <= area.y2;
            if (pair_tap) {
                lv_label_set_text(s.info_pair_notice, "Preparing pairing...");
                set_visible(s.info_pair_notice, true);
                set_visible(s.info_pair, false);
                s.pairing_available = false;
                emit(UI_GESTURE_PAIR_NEW);
            } else {
                s.info_visible = false;
                set_visible(s.info, false);
                cancel_pending_tap();
                apply_screen();
            }
        }
        if (code == LV_EVENT_RELEASED) s.long_pressed = false;
        return;
    }
    if (code == LV_EVENT_PRESSED) {
        s.press_point = p;
        s.press_tick = lv_tick_get();
        s.long_pressed = false;
        s.info_hold = p.y < 25;
        return;
    }
    if (s.info_hold) {
        if (!s.long_pressed && code == LV_EVENT_PRESSING && p.y < 25 &&
            LV_ABS(p.x - s.press_point.x) <= TAP_MAX_MOVE && lv_tick_elaps(s.press_tick) >= 3000) {
            s.info_visible = true;
            s.info_tick = lv_tick_get();
            s.long_pressed = true;
            cancel_pending_tap();
            set_visible(s.info, true);
            apply_screen();
            return;
        }
        if (p.y >= 25 || LV_ABS(p.x - s.press_point.x) > TAP_MAX_MOVE) s.info_hold = false;
    }
    if (code == LV_EVENT_LONG_PRESSED && s.press_point.y < 25) return;
    if (!s.connected) return;
    if (code == LV_EVENT_LONG_PRESSED) {
        /* The screen isn't scrollable, so LVGL fires this even while dragging; only accept a still finger. */
        if (LV_ABS(p.x - s.press_point.x) > TAP_MAX_MOVE || LV_ABS(p.y - s.press_point.y) > TAP_MAX_MOVE) {
            return;
        }
        s.long_pressed = true;
        cancel_pending_tap();
        long_hold();
        return;
    }
    if (code != LV_EVENT_RELEASED) {
        return;
    }
    if (s.long_pressed) {
        s.long_pressed = false;
        return;
    }

    const int32_t dx = p.x - s.press_point.x;
    const int32_t dy = p.y - s.press_point.y;
    const uint32_t held = lv_tick_elaps(s.press_tick);
    ESP_LOGI(TAG, "touch (%d,%d)->(%d,%d) held %u ms", (int)s.press_point.x, (int)s.press_point.y, (int)p.x,
             (int)p.y, (unsigned)held);

    if (LV_ABS(dy) >= SWIPE_MIN && LV_ABS(dy) * 2 > LV_ABS(dx) * 3) {
        cancel_pending_tap();
        /* Swipe up (finger moves towards the top) shows the next screen. */
        ui_screen_t next;
        if (!ui_screen_step(s.screen, dy < 0, s.pomo_enabled, &next)) {
            ESP_LOGE(TAG, "cannot swipe from invalid screen %d", (int)s.screen);
            return;
        }
        set_screen(next);
        return;
    }

    if (LV_ABS(dx) >= SWIPE_MIN && LV_ABS(dx) * 2 > LV_ABS(dy) * 3) {
        cancel_pending_tap();
        if (s.screen == UI_SCREEN_POMO && dx < 0 && s.pomodoro.state != UI_POMO_RUNNING) {
            pomo_do(UI_POMO_START, 0);
            flash_icon(LV_SYMBOL_PLAY);
            ESP_LOGI(TAG, "swipe left -> pomodoro state %d", s.pomodoro.state);
            emit(UI_GESTURE_POMO);
            return;
        }
        if (s.screen != UI_SCREEN_MUSIC && s.screen < UI_SCREEN_ORBIT) {
            return;
        }
        if (dx < 0) {
            ESP_LOGI(TAG, "swipe left -> next");
            flash_icon(LV_SYMBOL_NEXT);
            emit(UI_GESTURE_NEXT);
        } else {
            ESP_LOGI(TAG, "swipe right -> previous");
            flash_icon(LV_SYMBOL_PREV);
            emit(UI_GESTURE_PREV);
        }
        return;
    }

    if (LV_ABS(dx) > TAP_MAX_MOVE || LV_ABS(dy) > TAP_MAX_MOVE || held > TAP_MAX_MS) {
        cancel_pending_tap();
        return;
    }

    const uint32_t now = lv_tick_get();
    const bool near = LV_ABS(p.x - s.last_tap_point.x) < DOUBLE_TAP_MAX_DIST &&
                      LV_ABS(p.y - s.last_tap_point.y) < DOUBLE_TAP_MAX_DIST;
    if (s.last_tap_tick && now - s.last_tap_tick <= DOUBLE_TAP_MS && near) {
        cancel_pending_tap();
        s.border = s.border == UI_BORDER_RED ? UI_BORDER_GREEN : UI_BORDER_RED;
        ESP_LOGI(TAG, "double tap -> border %s", s.border == UI_BORDER_GREEN ? "green" : "red");
        apply_border();
        emit(UI_GESTURE_BORDER);
    } else {
        if (s.tap_pending) finish_pending_tap();
        s.last_tap_tick = now ? now : 1;
        s.last_tap_point = p;
        if (s.screen == UI_SCREEN_MUSIC || s.screen >= UI_SCREEN_ORBIT) {
            s.tap_pending = true;
            s.tap_screen = s.screen;
            lv_timer_reset(s.tap_timer);
            lv_timer_resume(s.tap_timer);
        }
    }
}

/* ---------- construction ---------- */

static void startup_timer_cb(lv_timer_t *t)
{
    if ((s.startup_pressed && !s.startup_reset_sent) || (s.startup_reset_sent && !s.startup_reset_done)) {
        return;
    }
    lv_timer_delete(t);
    lv_anim_delete(s.startup, logo_anim_cb);
    if (s.logo_glow) {
        lv_obj_set_parent(s.logo_glow, s.waiting);
        lv_obj_center(s.logo_glow);
    }
    lv_obj_set_parent(s.logo_title, s.waiting);
    lv_obj_center(s.logo_title);
    lv_obj_delete(s.startup);
    s.startup = NULL;
    s.startup_hint = NULL;
    cancel_pending_tap();
    lv_indev_wait_release(s_input);
    apply_screen();
}

static void tick_timer_cb(lv_timer_t *t)
{
    if (s.info_visible && lv_tick_elaps(s.info_tick) >= 15000) {
        s.info_visible = false;
        set_visible(s.info, false);
        cancel_pending_tap();
        apply_screen();
    }
    update_time(false);
    update_idle();
    update_pomo();
    update_booking();
    if (s.screen == UI_SCREEN_CLOCK) {
        update_clock(false);
    }
}

static lv_obj_t *make_page(lv_obj_t *parent)
{
    lv_obj_t *p = lv_obj_create(parent);
    lv_obj_remove_style_all(p);
    lv_obj_set_size(p, N, N);
    lv_obj_center(p);
    lv_obj_remove_flag(p, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(p, LV_OBJ_FLAG_HIDDEN);
    return p;
}

static lv_obj_t *make_label(lv_obj_t *parent, const lv_font_t *font, lv_color_t color, int32_t width, int32_t y)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, color, 0);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(l, width);
    lv_label_set_long_mode(l, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_align(l, LV_ALIGN_CENTER, 0, y);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
    lv_label_set_text(l, "");
    return l;
}

static void blur_logo_glow(lv_draw_buf_t *buf, uint8_t *scratch)
{
    const int32_t radius = 4;
    const uint32_t divisor = radius * 2 + 1;
    const int32_t width = buf->header.w;
    const int32_t height = buf->header.h;
    const uint32_t stride = buf->header.stride;
    /* Three separable box passes approximate a Gaussian; only run at startup. */
    for (int pass = 0; pass < 3; pass++) {
        for (int32_t y = 0; y < height; y++) {
            uint32_t sum = 0;
            for (int32_t x = 0; x <= radius && x < width; x++) {
                sum += buf->data[y * stride + x];
            }
            for (int32_t x = 0; x < width; x++) {
                scratch[y * stride + x] = sum / divisor;
                if (x >= radius) sum -= buf->data[y * stride + x - radius];
                if (x + radius + 1 < width) sum += buf->data[y * stride + x + radius + 1];
            }
        }
        for (int32_t x = 0; x < width; x++) {
            uint32_t sum = 0;
            for (int32_t y = 0; y <= radius && y < height; y++) {
                sum += scratch[y * stride + x];
            }
            for (int32_t y = 0; y < height; y++) {
                buf->data[y * stride + x] = sum / divisor;
                if (y >= radius) sum -= scratch[(y - radius) * stride + x];
                if (y + radius + 1 < height) sum += scratch[(y + radius + 1) * stride + x];
            }
        }
    }
    for (int32_t y = 0; y < height; y++) {
        for (int32_t x = 0; x < width; x++) {
            const uint32_t offset = y * stride + x;
            buf->data[offset] = LV_MIN(255, buf->data[offset] * 3);
        }
    }
}

static void make_logo_glow(lv_obj_t *parent)
{
    lv_point_t size;
    lv_text_get_size(&size, LOGO_TEXT, &oc_font_title, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    const uint32_t width = size.x + LOGO_GLOW_PAD * 2;
    const uint32_t height = size.y + LOGO_GLOW_PAD * 2;
    lv_draw_buf_t *render = lv_draw_buf_create(width, height, LV_COLOR_FORMAT_ARGB8888, 0);
    lv_draw_buf_t *mask = lv_draw_buf_create(width, height, LV_COLOR_FORMAT_A8, 0);
    if (!render || !mask) {
        ESP_LOGE(TAG, "Cannot allocate startup glow buffers");
        if (render) lv_draw_buf_destroy(render);
        if (mask) lv_draw_buf_destroy(mask);
        return;
    }

    lv_obj_t *canvas = lv_canvas_create(parent);
    lv_obj_remove_flag(canvas, LV_OBJ_FLAG_CLICKABLE);
    lv_canvas_set_draw_buf(canvas, render);
    lv_draw_buf_clear(render, NULL);
    lv_layer_t layer;
    lv_canvas_init_layer(canvas, &layer);
    lv_draw_label_dsc_t label;
    lv_draw_label_dsc_init(&label);
    label.font = &oc_font_title;
    label.color = lv_color_white();
    label.text = LOGO_TEXT;
    const lv_area_t area = {LOGO_GLOW_PAD, LOGO_GLOW_PAD,
                           LOGO_GLOW_PAD + size.x - 1, LOGO_GLOW_PAD + size.y - 1};
    lv_draw_label(&layer, &label, &area);
    lv_canvas_finish_layer(canvas, &layer);

    lv_draw_buf_clear(mask, NULL);
    uint8_t max_alpha = 0;
    for (uint32_t y = 0; y < height; y++) {
        for (uint32_t x = 0; x < width; x++) {
            const uint8_t alpha = render->data[y * render->header.stride + x * 4 + 3];
            mask->data[y * mask->header.stride + x] = alpha;
            max_alpha = LV_MAX(max_alpha, alpha);
        }
    }
    if (!max_alpha) {
        ESP_LOGE(TAG, "Startup glow text rendering produced an empty mask");
        lv_obj_delete(canvas);
        lv_draw_buf_destroy(render);
        lv_draw_buf_destroy(mask);
        return;
    }
    blur_logo_glow(mask, render->data);
    lv_canvas_set_draw_buf(canvas, mask);
    lv_draw_buf_destroy(render);
    lv_obj_set_style_image_recolor_opa(canvas, LV_OPA_COVER, 0);
    lv_obj_align(canvas, LV_ALIGN_CENTER, 0, -45);
    s.logo_glow = canvas;
    s.logo_glow_buf = mask;
    ESP_LOGI(TAG, "Startup glow ready (%lu x %lu)", (unsigned long)width, (unsigned long)height);
}

static void uppercase_name(const char *name, char *out)
{
    const unsigned char *p = (const unsigned char *)name;
    while (*p) {
        unsigned code = *p++;
        if (code >= 0xc2 && code <= 0xc5 && *p) {
            code = ((code & 0x1f) << 6) | (*p++ & 0x3f);
        }
        if (code == 0xdf) {
            *out++ = 'S';
            *out++ = 'S';
            continue;
        }
        if ((code >= 'a' && code <= 'z') || (code >= 0xe0 && code <= 0xf6) ||
            (code >= 0xf8 && code <= 0xfe)) code -= 32;
        else if (code == 0xff) code = 0x178;
        else if (code == 0x131) code = 'I';
        else if (code == 0x17f) code = 'S';
        else if (((code >= 0x101 && code <= 0x12f) || (code >= 0x133 && code <= 0x137) ||
                  (code >= 0x14b && code <= 0x177)) && (code & 1)) code--;
        else if (((code >= 0x13a && code <= 0x148) || (code >= 0x17a && code <= 0x17e)) &&
                 !(code & 1)) code--;
        if (code < 0x80) *out++ = (char)code;
        else {
            *out++ = (char)(0xc0 | (code >> 6));
            *out++ = (char)(0x80 | (code & 0x3f));
        }
    }
    *out = '\0';
}

static void init_cover_buffers(void)
{
    for (int i = 0; i < 2; i++) {
        s.cover_buf[i] = heap_caps_calloc(N * N, sizeof(uint16_t), MALLOC_CAP_SPIRAM);
        assert(s.cover_buf[i]);
        lv_image_dsc_t *d = &s.cover_dsc[i];
        memset(d, 0, sizeof(*d));
        d->header.magic = LV_IMAGE_HEADER_MAGIC;
        d->header.cf = LV_COLOR_FORMAT_RGB565;
        d->header.w = N;
        d->header.h = N;
        d->header.stride = N * sizeof(uint16_t);
        d->data_size = N * N * sizeof(uint16_t);
        d->data = (const uint8_t *)s.cover_buf[i];
    }
    s.cover_front = -1;
}

static void build_music(lv_obj_t *page)
{
    s.cover = lv_image_create(page);
    lv_obj_set_size(s.cover, N, N);
    lv_obj_center(s.cover);
    lv_obj_remove_flag(s.cover, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s.cover, LV_OBJ_FLAG_HIDDEN);

    s.placeholder = lv_label_create(page);
    lv_obj_set_style_text_font(s.placeholder, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(s.placeholder, lv_color_hex(0x3A3A44), 0);
    lv_label_set_text(s.placeholder, LV_SYMBOL_AUDIO);
    lv_obj_align(s.placeholder, LV_ALIGN_CENTER, 0, -80);
    lv_obj_remove_flag(s.placeholder, LV_OBJ_FLAG_CLICKABLE);

    s.title = make_label(page, &oc_font_title, lv_color_white(), 340, 40);
    s.artist = make_label(page, &oc_font_body, lv_color_hex(0xEDEDED), 320, 82);
    s.album = make_label(page, &oc_font_small, COLOR_DIM, 290, 112);

    s.bar = lv_bar_create(page);
    lv_obj_set_size(s.bar, 220, 6);
    lv_obj_align(s.bar, LV_ALIGN_CENTER, 0, 145);
    lv_bar_set_range(s.bar, 0, 1000);
    lv_obj_set_style_bg_color(s.bar, lv_color_white(), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s.bar, LV_OPA_30, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s.bar, lv_color_white(), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(s.bar, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_remove_flag(s.bar, LV_OBJ_FLAG_CLICKABLE);

    /* Fixed-width labels with stored alignment so they stay flush with the bar edges as the text changes. */
    s.elapsed = lv_label_create(page);
    lv_obj_set_style_text_font(s.elapsed, &oc_font_small, 0);
    lv_obj_set_style_text_color(s.elapsed, lv_color_hex(0xD0D0D6), 0);
    lv_obj_set_style_text_align(s.elapsed, LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_set_width(s.elapsed, 100);
    lv_obj_align(s.elapsed, LV_ALIGN_CENTER, -110 + 50, 166);
    lv_obj_remove_flag(s.elapsed, LV_OBJ_FLAG_CLICKABLE);

    s.remaining = lv_label_create(page);
    lv_obj_set_style_text_font(s.remaining, &oc_font_small, 0);
    lv_obj_set_style_text_color(s.remaining, lv_color_hex(0xD0D0D6), 0);
    lv_obj_set_style_text_align(s.remaining, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_width(s.remaining, 100);
    lv_obj_align(s.remaining, LV_ALIGN_CENTER, 110 - 50, 166);
    lv_obj_remove_flag(s.remaining, LV_OBJ_FLAG_CLICKABLE);
}

static void build_pomo(lv_obj_t *page)
{
    s.pomo_arc = lv_arc_create(page);
    lv_obj_set_size(s.pomo_arc, N - 62, N - 62);
    lv_obj_center(s.pomo_arc);
    lv_arc_set_rotation(s.pomo_arc, 270);
    lv_arc_set_bg_angles(s.pomo_arc, 0, 360);
    lv_arc_set_range(s.pomo_arc, 0, 1000);
    lv_obj_remove_style(s.pomo_arc, NULL, LV_PART_KNOB);
    lv_obj_remove_flag(s.pomo_arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_width(s.pomo_arc, 10, LV_PART_MAIN);
    lv_obj_set_style_arc_color(s.pomo_arc, lv_color_hex(0x26262E), LV_PART_MAIN);
    lv_obj_set_style_arc_width(s.pomo_arc, 10, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(s.pomo_arc, lv_color_white(), LV_PART_INDICATOR);

    s.pomo_state = make_label(page, &oc_font_body, COLOR_DIM, 260, -95);
    s.pomo_time = make_label(page, &oc_font_clock, lv_color_white(), 380, 0);
    s.pomo_hint = make_label(page, &oc_font_small, lv_color_hex(0x6E6E78), 240, 100);
}

static void build_clock(lv_obj_t *page)
{
    s.clock_time = make_label(page, &oc_font_clock, lv_color_white(), 400, -15);
    s.clock_date = make_label(page, &oc_font_body, COLOR_DIM, 320, 75);
}

static void round_display_area(lv_area_t *area)
{
    area->x1 &= ~1;
    area->y1 &= ~1;
    area->x2 |= 1;
    area->y2 |= 1;
}

void ui_display_start(void)
{
    const lvgl_port_cfg_t port_config = ESP_LVGL_PORT_INIT_CONFIG();
    ESP_ERROR_CHECK(lvgl_port_init(&port_config));
    esp_lcd_panel_handle_t panel;
    esp_lcd_panel_io_handle_t io;
    const bsp_display_config_t panel_config = {0};
    ESP_ERROR_CHECK(bsp_display_new(&panel_config, &panel, &io));

    /* The BSP ignores its buffer flags. PSRAM buffers require fallible DMA bounce
     * allocations on every flush; a failed transfer leaves LVGL waiting forever. */
    const lvgl_port_display_cfg_t display_config = {
        .io_handle = io,
        .panel_handle = panel,
        .buffer_size = BSP_LCD_H_RES * DISPLAY_BUFFER_ROWS,
        .hres = BSP_LCD_H_RES,
        .vres = BSP_LCD_V_RES,
        .color_format = LV_COLOR_FORMAT_RGB565,
        .rounder_cb = round_display_area,
        .flags = {.buff_dma = true, .sw_rotate = true, .swap_bytes = true},
    };
    lv_display_t *display = lvgl_port_add_disp(&display_config);
    ESP_ERROR_CHECK(display ? ESP_OK : ESP_ERR_NO_MEM);

    esp_lcd_touch_handle_t touch;
    ESP_ERROR_CHECK(bsp_touch_new(NULL, &touch));
    const lvgl_port_touch_cfg_t touch_config = {.disp = display, .handle = touch};
    s_input = lvgl_port_add_touch(&touch_config);
    ESP_ERROR_CHECK(s_input ? ESP_OK : ESP_ERR_NO_MEM);
    bsp_display_lock(0);
    /* Poll the CST820: its interrupt-driven mode misses short taps. */
    lv_indev_set_mode(s_input, LV_INDEV_MODE_TIMER);
    lv_timer_set_period(lv_indev_get_read_timer(s_input), TOUCH_POLL_MS);
    bsp_display_unlock();
    ESP_ERROR_CHECK(bsp_display_brightness_init());
    ESP_ERROR_CHECK(bsp_display_brightness_set(UI_BRIGHTNESS_PCT));
    ESP_LOGI(TAG, "display using %d-row DMA draw and rotation buffers", DISPLAY_BUFFER_ROWS);
}

void ui_init(const ui_config_t *config, ui_gesture_cb_t cb)
{
    init_cover_buffers();
    s.border = config->border;
    s.pulse = config->pulse;
    s.flip = config->flip;
    s.pomo_enabled = config->pomo_enabled;
    s.screen = config->screen < UI_SCREEN_COUNT && (s.pomo_enabled || config->screen != UI_SCREEN_POMO)
        ? config->screen : UI_SCREEN_MUSIC;
    s.pomodoro.duration_s = LV_CLAMP(UI_POMO_MIN_MINUTES, config->pomo_minutes, UI_POMO_MAX_MINUTES) * 60u;
    pomo_cycle_init(&s.cycle, config->pomo_minutes, config->short_break_minutes, config->long_break_minutes);
    s.pomodoro.remaining_s = s.pomodoro.duration_s;
    s.gesture_cb = cb;

    bsp_display_lock(0);

    apply_flip();
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, COLOR_BG, 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(scr, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(scr, touch_event_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(scr, touch_event_cb, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(scr, touch_event_cb, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(scr, touch_event_cb, LV_EVENT_LONG_PRESSED, NULL);
    lv_indev_set_long_press_time(s_input, LONG_PRESS_MS);

    s.music = make_page(scr);
    build_music(s.music);
    s.pomo = make_page(scr);
    build_pomo(s.pomo);
    s.clock = make_page(scr);
    build_clock(s.clock);
    visualizer_create(scr);

    /* The ring is drawn over the pages; it must not swallow touches. */
    s.ring = lv_obj_create(scr);
    lv_obj_remove_style_all(s.ring);
    lv_obj_set_size(s.ring, N, N);
    lv_obj_center(s.ring);
    lv_obj_set_style_radius(s.ring, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(s.ring, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s.ring, BORDER_WIDTH, 0);
    lv_obj_set_style_border_side(s.ring, LV_BORDER_SIDE_FULL, 0);
    lv_obj_remove_flag(s.ring, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

    s.fill = lv_obj_create(scr);
    lv_obj_remove_style_all(s.fill);
    lv_obj_set_size(s.fill, N, N);
    lv_obj_center(s.fill);
    lv_obj_set_style_radius(s.fill, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(s.fill, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s.fill, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s.fill, LV_OBJ_FLAG_HIDDEN);

    s.booking = make_page(scr);
    s.booking_title = make_label(s.booking, &oc_font_title, lv_color_white(), 340, -75);
    s.booking_time = make_label(s.booking, &lv_font_montserrat_48, lv_color_white(), 380, 20);
    lv_label_set_long_mode(s.booking_time, LV_LABEL_LONG_CLIP);

    /* Gesture feedback stays visible on top of everything, including the fill. */
    s.icon = lv_label_create(scr);
    lv_obj_set_style_text_font(s.icon, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(s.icon, lv_color_white(), 0);
    lv_obj_center(s.icon);
    lv_obj_remove_flag(s.icon, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s.icon, LV_OBJ_FLAG_HIDDEN);

    s.waiting = make_page(scr);
    lv_obj_set_style_bg_color(s.waiting, COLOR_BG, 0);
    lv_obj_set_style_bg_opa(s.waiting, LV_OPA_COVER, 0);
    s.startup = make_page(scr);
    lv_obj_set_style_bg_color(s.startup, COLOR_BG, 0);
    lv_obj_set_style_bg_opa(s.startup, LV_OPA_COVER, 0);
    make_logo_glow(s.startup);
    s.logo_title = make_label(s.startup, &oc_font_title, lv_color_white(), 380, -45);
    lv_label_set_long_mode(s.logo_title, LV_LABEL_LONG_CLIP);
    lv_label_set_text(s.logo_title, LOGO_TEXT);
    if (config->name[0]) {
        char name[OC_NAME_MAX_BYTES + 1];
        uppercase_name(config->name, name);
        lv_obj_t *startup_name = make_label(s.startup, &oc_font_body, lv_color_white(), 380, 15);
        lv_label_set_long_mode(startup_name, LV_LABEL_LONG_WRAP);
        lv_label_set_text(startup_name, name);
    }
    lv_obj_t *startup_version = make_label(s.startup, &oc_font_small, COLOR_DIM, 260, 155);
    lv_label_set_long_mode(startup_version, LV_LABEL_LONG_CLIP);
    lv_label_set_text_fmt(startup_version, "v%s", esp_app_get_description()->version);
    s.startup_hint = make_label(s.startup, &oc_font_small, COLOR_DIM, 320, 120);
    lv_label_set_long_mode(s.startup_hint, LV_LABEL_LONG_CLIP);
    lv_label_set_text(s.startup_hint, "Hold to reset device");
    set_visible(s.startup, true);

    s.info = make_page(scr);
    lv_obj_set_style_bg_color(s.info, COLOR_BG, 0);
    lv_obj_set_style_bg_opa(s.info, LV_OPA_COVER, 0);
    lv_obj_t *info_title = make_label(s.info, &oc_font_body, COLOR_DIM, 300, -130);
    lv_label_set_text(info_title, "STATUSORB");
    s.info_devices = make_label(s.info, &oc_font_body, lv_color_white(), 340, -20);
    lv_obj_set_width(s.info_devices, LV_SIZE_CONTENT);
    lv_obj_set_style_max_width(s.info_devices, 340, 0);
    lv_obj_set_style_text_align(s.info_devices, LV_TEXT_ALIGN_LEFT, 0);
    lv_label_set_long_mode(s.info_devices, LV_LABEL_LONG_WRAP);
    lv_label_set_text(s.info_devices, "CONNECTED DEVICES\nNone");
    s.info_pair = lv_obj_create(s.info);
    lv_obj_remove_style_all(s.info_pair);
    lv_obj_set_size(s.info_pair, 320, 68);
    lv_obj_align(s.info_pair, LV_ALIGN_CENTER, 0, 90);
    lv_obj_set_style_radius(s.info_pair, 16, 0);
    lv_obj_set_style_bg_color(s.info_pair, lv_color_hex(0x30333C), 0);
    lv_obj_set_style_bg_opa(s.info_pair, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s.info_pair, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *pair_label = make_label(s.info_pair, &oc_font_body, lv_color_white(), 300, 0);
    lv_label_set_text(pair_label, "Pair new device");
    set_visible(s.info_pair, false);
    s.info_pair_notice = make_label(s.info, &oc_font_small, COLOR_DIM, 300, 85);
    lv_label_set_text(s.info_pair_notice, "Pairing unavailable");
    lv_obj_t *info_version = make_label(s.info, &oc_font_body, COLOR_DIM, 300, 155);
    lv_label_set_long_mode(info_version, LV_LABEL_LONG_CLIP);
    lv_label_set_text_fmt(info_version, "v%s", esp_app_get_description()->version);

    s.pairing = make_page(scr);
    lv_obj_set_style_bg_color(s.pairing, COLOR_BG, 0);
    lv_obj_set_style_bg_opa(s.pairing, LV_OPA_COVER, 0);
    lv_obj_t *pairing_title = make_label(s.pairing, &oc_font_body, lv_color_white(), 380, -70);
    lv_label_set_text(pairing_title, "Bluetooth pairing");
    s.pairing_code = make_label(s.pairing, &lv_font_montserrat_48, lv_color_white(), 380, 0);
    lv_label_set_long_mode(s.pairing_code, LV_LABEL_LONG_CLIP);
    s.pairing_hint = make_label(s.pairing, &oc_font_small, COLOR_DIM, 380, 75);
    lv_label_set_text(s.pairing_hint, "Enter this code on your device");
    set_visible(s.pairing, false);

    s.ota = make_page(scr);
    lv_obj_set_style_bg_color(s.ota, COLOR_BG, 0);
    lv_obj_set_style_bg_opa(s.ota, LV_OPA_COVER, 0);
    lv_label_set_text(make_label(s.ota, &oc_font_body, lv_color_white(), 340, -65), "Updating firmware");
    s.ota_progress = make_label(s.ota, &lv_font_montserrat_48, lv_color_white(), 340, 0);
    lv_label_set_text(make_label(s.ota, &oc_font_small, COLOR_DIM, 340, 75), "Keep power connected");
    set_visible(s.ota, false);

    s.tap_timer = lv_timer_create(tap_timer_cb, DOUBLE_TAP_MS, NULL);
    lv_timer_pause(s.tap_timer);
    apply_border();
    refresh_texts();
    pomo_show_state();
    apply_screen();
    lv_timer_create(tick_timer_cb, 250, NULL);
    start_logo_anim(s.startup, false);
    lv_timer_create(startup_timer_cb, STARTUP_MS, NULL);

    bsp_display_unlock();
}

/* ---------- public API ---------- */

void ui_show_ota(int percent)
{
    bsp_display_lock(0);
    s.ota_visible = percent >= 0;
    if (s.ota_visible) {
        lv_label_set_text_fmt(s.ota_progress, "%d%%", percent);
        lv_obj_move_foreground(s.ota);
    }
    set_visible(s.ota, s.ota_visible);
    apply_screen();
    bsp_display_unlock();
}

void ui_show_pairing(uint32_t passkey, bool waiting)
{
    bsp_display_lock(0);
    s.info_visible = false;
    set_visible(s.info, false);
    lv_label_set_text_fmt(s.pairing_code, "%06lu", (unsigned long)passkey);
    lv_label_set_text(s.pairing_hint, waiting
        ? "Connect from your device\nTap to cancel"
        : "Enter this code on your device");
    s.pairing_visible = true;
    s.pairing_waiting = waiting;
    set_visible(s.pairing, true);
    apply_screen();
    bsp_display_unlock();
}

void ui_hide_pairing(void)
{
    bsp_display_lock(0);
    s.pairing_visible = false;
    s.pairing_waiting = false;
    set_visible(s.pairing, false);
    apply_screen();
    bsp_display_unlock();
}

void ui_pairing_unavailable(void)
{
    bsp_display_lock(0);
    lv_label_set_text(s.info_pair_notice, "Pairing unavailable");
    set_visible(s.info_pair_notice, true);
    set_visible(s.info_pair, false);
    s.pairing_available = false;
    s.info_visible = true;
    s.info_tick = lv_tick_get();
    set_visible(s.info, true);
    apply_screen();
    bsp_display_unlock();
}

void ui_pairing_reset_result(bool success)
{
    bsp_display_lock(0);
    if (s.startup) {
        lv_label_set_text(s.startup_hint, success ? "Pairing cleared" : "Pairing reset failed");
        s.startup_reset_done = true;
    }
    bsp_display_unlock();
}

void ui_set_connected(bool connected)
{
    bsp_display_lock(0);
    s.connected = connected;
    if (!connected) {
        s.has_track = false;
        s.playing = false;
    }
    refresh_texts();
    update_idle();
    apply_screen();
    bsp_display_unlock();
}

void ui_set_devices(const char *devices)
{
    bsp_display_lock(0);
    lv_label_set_text_fmt(s.info_devices, "CONNECTED DEVICES\n%s", devices[0] ? devices : "None");
    bsp_display_unlock();
}

void ui_set_pairing_available(bool available)
{
    bsp_display_lock(0);
    s.pairing_available = available;
    set_visible(s.info_pair, available);
    lv_label_set_text(s.info_pair_notice, "Pairing unavailable");
    set_visible(s.info_pair_notice, !available);
    bsp_display_unlock();
}

void ui_pomo_configure(uint16_t focus, uint16_t short_break, uint16_t long_break)
{
    bsp_display_lock(0);
    s.cycle.minutes[0] = focus;
    s.cycle.minutes[1] = short_break;
    s.cycle.minutes[2] = long_break;
    if (s.pomodoro.state == UI_POMO_IDLE || s.pomodoro.state == UI_POMO_DONE) {
        s.pomodoro.duration_s = s.cycle.minutes[s.cycle.phase] * 60u;
        s.pomodoro.remaining_s = s.pomodoro.duration_s;
        pomo_show_state();
    }
    bsp_display_unlock();
}

void ui_set_booking(const char *title, uint32_t remaining_s)
{
    bsp_display_lock(0);
    const int64_t now = esp_timer_get_time();
    if (strcmp(lv_label_get_text(s.booking_title), title ? title : "") != 0) {
        lv_label_set_text(s.booking_title, title ? title : "");
    }
    s.booking_end_us = now + (int64_t)remaining_s * 1000000;
    s.booking_expires_us = now + 90000000;
    update_booking();
    bsp_display_unlock();
}

void ui_set_track(const char *title, const char *artist, const char *album, uint32_t duration_ms)
{
    bsp_display_lock(0);
    s.connected = true;
    s.has_track = true;
    s.duration_ms = duration_ms;
    lv_label_set_text(s.title, title ? title : "");
    lv_label_set_text(s.artist, artist ? artist : "");
    lv_label_set_text(s.album, album ? album : "");
    refresh_texts();
    bsp_display_unlock();
}

void ui_set_position(uint32_t position_ms, bool playing)
{
    bsp_display_lock(0);
    s.position_ms = position_ms;
    s.position_at_us = esp_timer_get_time();
    s.playing = playing;
    update_icon();
    update_time(true);
    update_idle();
    bsp_display_unlock();
}

void ui_clear_track(void)
{
    bsp_display_lock(0);
    s.has_track = false;
    s.playing = false;
    s.duration_ms = 0;
    refresh_texts();
    update_idle();
    bsp_display_unlock();
}

uint16_t *ui_cover_back_buffer(void)
{
    return s.cover_buf[s.cover_front == 0 ? 1 : 0];
}

void ui_cover_commit(void)
{
    bsp_display_lock(0);
    const int back = s.cover_front == 0 ? 1 : 0;
    lv_image_cache_drop(&s.cover_dsc[back]);
    lv_image_set_src(s.cover, &s.cover_dsc[back]);
    s.cover_front = back;
    refresh_texts();
    lv_obj_invalidate(s.cover);
    bsp_display_unlock();
}

ui_border_t ui_get_border(void)
{
    return s.border;
}

void ui_set_border(ui_border_t border)
{
    bsp_display_lock(0);
    if (border != s.border) {
        s.border = border;
        apply_border();
    }
    update_booking();
    bsp_display_unlock();
}

bool ui_get_pulse(void)
{
    return s.pulse;
}

void ui_set_pulse(bool pulse)
{
    bsp_display_lock(0);
    if (pulse != s.pulse) {
        s.pulse = pulse;
        apply_border();
    }
    bsp_display_unlock();
}

bool ui_get_flip(void)
{
    return s.flip;
}

void ui_set_flip(bool flip)
{
    bsp_display_lock(0);
    if (flip != s.flip) {
        s.flip = flip;
        apply_flip();
    }
    bsp_display_unlock();
}

bool ui_get_pomo_enabled(void)
{
    return s.pomo_enabled;
}

void ui_set_pomo_enabled(bool enabled)
{
    bsp_display_lock(0);
    if (s.pomo_enabled != enabled) {
        s.pomo_enabled = enabled;
        if (!enabled) {
            if (s.pomodoro.state == UI_POMO_RUNNING) {
                pomo_do(UI_POMO_PAUSE, 0);
                emit(UI_GESTURE_POMO);
            }
            if (s.screen == UI_SCREEN_POMO) set_screen(UI_SCREEN_MUSIC);
        }
    }
    bsp_display_unlock();
}

ui_screen_t ui_get_screen(void)
{
    return s.screen;
}

bool ui_select_screen(ui_screen_t screen)
{
    bsp_display_lock(0);
    const bool valid = (unsigned)screen < UI_SCREEN_COUNT && (screen != UI_SCREEN_POMO || s.pomo_enabled);
    if (valid) {
        if (screen == s.screen) emit(UI_GESTURE_SCREEN);
        else set_screen(screen);
    }
    bsp_display_unlock();
    return valid;
}

void ui_set_time_offset(int32_t offset_min)
{
    bsp_display_lock(0);
    s.time_synced = true;
    s.offset_min = offset_min;
    update_clock(true);
    bsp_display_unlock();
}

void ui_pomo_command(ui_pomo_cmd_t cmd, uint16_t minutes)
{
    bsp_display_lock(0);
    if (s.pomo_enabled) {
        pomo_do(cmd, minutes);
        if (cmd == UI_POMO_START) {
            set_screen(UI_SCREEN_POMO);
        }
    }
    bsp_display_unlock();
}

void ui_pomo_get(ui_pomo_state_t *state, uint32_t *duration_s, uint32_t *remaining_s, pomo_cycle_t *cycle)
{
    bsp_display_lock(0);
    *state = s.pomodoro.state;
    *duration_s = s.pomodoro.duration_s;
    *remaining_s = pomo_remaining();
    *cycle = s.cycle;
    bsp_display_unlock();
}
