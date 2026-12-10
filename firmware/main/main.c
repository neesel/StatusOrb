#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

#include "ble.h"
#include "audio.h"
#include "cJSON.h"
#include "cover.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "protocol.h"
#include "ota.h"
#include "ui.h"

static const char *TAG = "statusorb";

typedef enum {
    MSG_CONNECTION,
    MSG_SUBSCRIBED,
    MSG_TRACK,
    MSG_STATE,
    MSG_CLEAR,
    MSG_IMAGE,
    MSG_GESTURE,
    MSG_BORDER,
    MSG_SETTINGS,
    MSG_TIME,
    MSG_POMO,
    MSG_POMO_CONFIG,
    MSG_NAME,
    MSG_BOOKING,
    MSG_SCREEN,
} msg_kind_t;

typedef struct {
    msg_kind_t kind;
    uint16_t conn; /* sender / affected client */
    union {
        struct {
            bool connected;
            int clients;
        } connection;
        struct {
            char *title;
            char *artist;
            char *album;
            uint32_t duration;
            uint32_t position;
            bool playing;
        } track;
        struct {
            uint32_t position;
            bool playing;
        } state;
        struct {
            uint32_t id;
            uint8_t *jpeg;
            size_t len;
        } image;
        ui_gesture_t gesture;
        ui_border_t border;
        struct {
            int8_t pulse; /* -1 = unchanged */
            int8_t flip;
            int8_t pomo_enabled;
        } settings;
        struct {
            int64_t epoch;
            int32_t offset_min;
        } time;
        struct {
            ui_pomo_cmd_t cmd;
            uint16_t minutes;
        } pomo;
        uint16_t pomo_config[3];
        char name[OC_NAME_MAX_BYTES + 1];
        ui_screen_t screen;
        struct {
            char *title;
            uint32_t remaining;
        } booking;
    };
} msg_t;

static QueueHandle_t s_queue;
/* The client that last sent track/state/clear; it receives the cmd events. */
static uint16_t s_music_conn = BLE_CONN_NONE;
static uint16_t s_booking_conn = BLE_CONN_NONE;
static uint16_t s_saved_pomo_minutes[3];
static char s_name[OC_NAME_MAX_BYTES + 1];

static bool valid_name(const char *name)
{
    const unsigned char *p = (const unsigned char *)name;
    if (strlen(name) > OC_NAME_MAX_BYTES) return false;
    while (*p) {
        unsigned code;
        if (*p >= 32 && *p <= 126) {
            code = *p++;
        } else if (*p >= 0xc2 && *p <= 0xc5 && p[1] >= 0x80 && p[1] <= 0xbf) {
            code = ((unsigned)(p[0] & 0x1f) << 6) | (p[1] & 0x3f);
            p += 2;
        } else {
            return false;
        }
        if (code > 126 && (code < 160 || code == 173 || code > 383)) return false;
    }
    return true;
}

static void post(const msg_t *m)
{
    if (xQueueSend(s_queue, m, pdMS_TO_TICKS(100)) != pdTRUE) {
        ESP_LOGW(TAG, "queue full, dropping message %d", m->kind);
        if (m->kind == MSG_TRACK) {
            free(m->track.title);
            free(m->track.artist);
            free(m->track.album);
        } else if (m->kind == MSG_IMAGE) {
            free(m->image.jpeg);
        } else if (m->kind == MSG_BOOKING) {
            free(m->booking.title);
            ble_notify_conn(m->conn, "{\"type\":\"booking\",\"ok\":false}");
        }
    }
}

/* ---------- persistence (NVS namespace "oc") ---------- */

static uint8_t load_u8(nvs_handle_t h, const char *key, uint8_t def)
{
    uint8_t v = def;
    nvs_get_u8(h, key, &v);
    return v;
}

static uint16_t load_pomo_minutes(nvs_handle_t h, const char *key, uint16_t fallback)
{
    uint16_t minutes = fallback;
    const esp_err_t err = nvs_get_u16(h, key, &minutes);
    if (err == ESP_ERR_NVS_NOT_FOUND) return fallback;
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "could not load %s: %s", key, esp_err_to_name(err));
        return fallback;
    }
    if (!pomo_minutes_valid(minutes)) {
        ESP_LOGE(TAG, "invalid stored Pomodoro duration: %s", key);
        return fallback;
    }
    return minutes;
}

static ui_config_t load_config(void)
{
    ui_config_t c = {
        .border = UI_BORDER_RED,
        .pulse = true,
        .flip = false,
        .pomo_enabled = true,
        .screen = UI_SCREEN_MUSIC,
        .pomo_minutes = UI_POMO_DEFAULT_MINUTES,
        .short_break_minutes = 5,
        .long_break_minutes = 15,
    };
    nvs_handle_t h;
    if (nvs_open("oc", NVS_READONLY, &h) == ESP_OK) {
        c.border = load_u8(h, "border", UI_BORDER_RED) == UI_BORDER_GREEN ? UI_BORDER_GREEN : UI_BORDER_RED;
        c.pulse = load_u8(h, "pulse", 1) != 0;
        c.flip = load_u8(h, "flip", 0) != 0;
        c.pomo_enabled = load_u8(h, "pomo_enabled", 1) != 0;
        c.screen = ui_screen_from_stored(load_u8(h, "screen", UI_SCREEN_MUSIC));
        c.pomo_minutes = load_pomo_minutes(h, "pomo_min", c.pomo_minutes);
        c.short_break_minutes = load_pomo_minutes(h, "pomo_short", c.short_break_minutes);
        c.long_break_minutes = load_pomo_minutes(h, "pomo_long", c.long_break_minutes);
        size_t name_size = sizeof(c.name);
        const esp_err_t name_err = nvs_get_str(h, "name", c.name, &name_size);
        if (name_err != ESP_OK && name_err != ESP_ERR_NVS_NOT_FOUND) {
            ESP_LOGE(TAG, "could not load orb name: %s", esp_err_to_name(name_err));
            c.name[0] = '\0';
        } else if (!valid_name(c.name)) {
            ESP_LOGE(TAG, "stored orb name is invalid");
            c.name[0] = '\0';
        }
        nvs_close(h);
    }
    s_saved_pomo_minutes[0] = c.pomo_minutes;
    s_saved_pomo_minutes[1] = c.short_break_minutes;
    s_saved_pomo_minutes[2] = c.long_break_minutes;
    return c;
}

static bool save_u8(const char *key, uint8_t v)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open("oc", NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_u8(h, key, v);
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    if (err != ESP_OK) ESP_LOGE(TAG, "could not save %s: %s", key, esp_err_to_name(err));
    return err == ESP_OK;
}

static void save_pomo_minutes(const uint16_t minutes[3])
{
    if (memcmp(minutes, s_saved_pomo_minutes, sizeof(s_saved_pomo_minutes)) == 0) {
        return;
    }
    nvs_handle_t h;
    esp_err_t err = nvs_open("oc", NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_u16(h, "pomo_min", minutes[0]);
        if (err == ESP_OK) err = nvs_set_u16(h, "pomo_short", minutes[1]);
        if (err == ESP_OK) err = nvs_set_u16(h, "pomo_long", minutes[2]);
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    if (err == ESP_OK) memcpy(s_saved_pomo_minutes, minutes, sizeof(s_saved_pomo_minutes));
    else ESP_LOGE(TAG, "could not save Pomodoro durations: %s", esp_err_to_name(err));
}

static const char *border_name(ui_border_t b)
{
    return b == UI_BORDER_GREEN ? "green" : "red";
}

static const char *bool_str(bool b)
{
    return b ? "true" : "false";
}

/* ---------- BLE callbacks (NimBLE host task) ---------- */

static void on_connection(uint16_t conn, bool connected, int clients)
{
    msg_t m = {.kind = MSG_CONNECTION, .conn = conn, .connection = {.connected = connected, .clients = clients}};
    post(&m);
}

static void on_subscribed(uint16_t conn)
{
    msg_t m = {.kind = MSG_SUBSCRIBED, .conn = conn};
    post(&m);
}

static char *dup_str(const cJSON *obj, const char *key)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    return strdup(cJSON_IsString(item) && item->valuestring ? item->valuestring : "");
}

static uint32_t get_u32(const cJSON *obj, const char *key)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (!cJSON_IsNumber(item) || item->valuedouble < 0) {
        return 0;
    }
    return (uint32_t)item->valuedouble;
}

static bool get_bool(const cJSON *obj, const char *key)
{
    return cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(obj, key));
}

/* -1 when the key is missing or not a boolean. */
static int8_t get_opt_bool(const cJSON *obj, const char *key)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    return cJSON_IsBool(item) ? (int8_t)cJSON_IsTrue(item) : -1;
}

static bool str_is(const cJSON *obj, const char *key, const char *value)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    return cJSON_IsString(item) && item->valuestring && strcmp(item->valuestring, value) == 0;
}

static void on_ctrl(uint16_t conn, const char *json, size_t len)
{
    cJSON *root = cJSON_ParseWithLength(json, len);
    if (!root) {
        ESP_LOGW(TAG, "invalid JSON on CTRL");
        return;
    }
    const cJSON *type = cJSON_GetObjectItemCaseSensitive(root, "type");
    const char *t = cJSON_IsString(type) && type->valuestring ? type->valuestring : "";
    msg_t m = {.conn = conn};

    if (strcmp(t, "sync") == 0) {
        m.kind = MSG_SUBSCRIBED;
        post(&m);
    } else if (strcmp(t, "client") == 0) {
        const cJSON *name = cJSON_GetObjectItemCaseSensitive(root, "name");
        if (cJSON_IsString(name) && name->valuestring) {
            ble_set_client_label(conn, name->valuestring);
        } else {
            ESP_LOGW(TAG, "invalid client label");
        }
    } else if (strcmp(t, "forget_others") == 0 || strcmp(t, "forget_device") == 0) {
        const cJSON *id = cJSON_GetObjectItemCaseSensitive(root, "id");
        if (cJSON_IsNumber(id) && id->valuedouble >= 0 && id->valuedouble <= UINT32_MAX &&
            id->valuedouble == (uint32_t)id->valuedouble) {
            const cJSON *key = cJSON_GetObjectItemCaseSensitive(root, "key");
            if (strcmp(t, "forget_others") == 0) ble_forget_other_pairings(conn, (uint32_t)id->valuedouble);
            else if (cJSON_IsString(key) && key->valuestring) {
                ble_forget_pairing(conn, (uint32_t)id->valuedouble, key->valuestring);
            } else ESP_LOGW(TAG, "invalid pairing key");
        } else {
            ESP_LOGW(TAG, "invalid forget pairings request");
        }
    } else if (strcmp(t, "track") == 0) {
        m.kind = MSG_TRACK;
        m.track.title = dup_str(root, "title");
        m.track.artist = dup_str(root, "artist");
        m.track.album = dup_str(root, "album");
        m.track.duration = get_u32(root, "duration");
        m.track.position = get_u32(root, "position");
        m.track.playing = get_bool(root, "playing");
        post(&m);
    } else if (strcmp(t, "state") == 0) {
        m.kind = MSG_STATE;
        m.state.position = get_u32(root, "position");
        m.state.playing = get_bool(root, "playing");
        post(&m);
    } else if (strcmp(t, "clear") == 0) {
        m.kind = MSG_CLEAR;
        post(&m);
    } else if (strcmp(t, "border") == 0) {
        m.kind = MSG_BORDER;
        m.border = str_is(root, "color", "green") ? UI_BORDER_GREEN : UI_BORDER_RED;
        post(&m);
    } else if (strcmp(t, "screen") == 0) {
        const cJSON *screen = cJSON_GetObjectItemCaseSensitive(root, "screen");
        if (cJSON_IsString(screen) && ui_screen_parse(screen->valuestring, &m.screen)) {
            m.kind = MSG_SCREEN;
            post(&m);
        } else {
            ESP_LOGW(TAG, "invalid screen selection");
            ble_notify_conn(conn, "{\"type\":\"screen\",\"ok\":false}");
        }
    } else if (strcmp(t, "settings") == 0) {
        m.kind = MSG_SETTINGS;
        m.settings.pulse = get_opt_bool(root, "pulse");
        m.settings.flip = get_opt_bool(root, "flip");
        m.settings.pomo_enabled = get_opt_bool(root, "pomo_enabled");
        post(&m);
    } else if (strcmp(t, "booking") == 0) {
        const cJSON *remaining = cJSON_GetObjectItemCaseSensitive(root, "remaining");
        const cJSON *title = cJSON_GetObjectItemCaseSensitive(root, "title");
        if (!cJSON_IsNumber(remaining) || remaining->valuedouble < 0 ||
            remaining->valuedouble > UINT32_MAX ||
            remaining->valuedouble != (uint32_t)remaining->valuedouble ||
            (remaining->valuedouble > 0 && (!cJSON_IsString(title) || !title->valuestring || !title->valuestring[0]))) {
            ESP_LOGW(TAG, "invalid booking message");
            ble_notify_conn(conn, "{\"type\":\"booking\",\"ok\":false}");
        } else {
            m.kind = MSG_BOOKING;
            m.booking.remaining = (uint32_t)remaining->valuedouble;
            m.booking.title = dup_str(root, "title");
            if (!m.booking.title) {
                ESP_LOGE(TAG, "could not allocate booking title");
                ble_notify_conn(conn, "{\"type\":\"booking\",\"ok\":false}");
            } else {
                post(&m);
            }
        }
    } else if (strcmp(t, "name") == 0) {
        const cJSON *name = cJSON_GetObjectItemCaseSensitive(root, "name");
        if (!cJSON_IsString(name) || !name->valuestring || !valid_name(name->valuestring)) {
            ble_notify_conn(conn, "{\"type\":\"name\",\"ok\":false}");
            ESP_LOGW(TAG, "invalid orb name");
        } else {
            m.kind = MSG_NAME;
            strcpy(m.name, name->valuestring);
            post(&m);
        }
    } else if (strcmp(t, "time") == 0) {
        const cJSON *epoch = cJSON_GetObjectItemCaseSensitive(root, "epoch");
        const cJSON *offset = cJSON_GetObjectItemCaseSensitive(root, "offset");
        if (cJSON_IsNumber(epoch) && epoch->valuedouble > 1.6e9) {
            m.kind = MSG_TIME;
            m.time.epoch = (int64_t)epoch->valuedouble;
            m.time.offset_min = cJSON_IsNumber(offset) ? (int32_t)offset->valuedouble : 0;
            post(&m);
        }
    } else if (strcmp(t, "pomo") == 0) {
        m.kind = MSG_POMO;
        if (str_is(root, "cmd", "configure")) {
            static const char *const keys[] = {"focus", "short_break", "long_break"};
            bool valid = true;
            for (int i = 0; i < 3; i++) {
                const cJSON *v = cJSON_GetObjectItemCaseSensitive(root, keys[i]);
                if (!cJSON_IsNumber(v) || v->valuedouble < 1 || v->valuedouble > 180 ||
                    v->valuedouble != (uint16_t)v->valuedouble) valid = false;
                else m.pomo_config[i] = (uint16_t)v->valuedouble;
            }
            if (valid) {
                m.kind = MSG_POMO_CONFIG;
                post(&m);
            } else {
                ESP_LOGW(TAG, "invalid Pomodoro durations");
                ble_notify_conn(conn, "{\"type\":\"pomo_config\",\"ok\":false}");
            }
            cJSON_Delete(root);
            return;
        } else if (str_is(root, "cmd", "set")) {
            m.pomo.cmd = UI_POMO_SET;
        } else if (str_is(root, "cmd", "start")) {
            m.pomo.cmd = UI_POMO_START;
        } else if (str_is(root, "cmd", "pause")) {
            m.pomo.cmd = UI_POMO_PAUSE;
        } else if (str_is(root, "cmd", "reset")) {
            m.pomo.cmd = UI_POMO_RESET;
        } else {
            ESP_LOGW(TAG, "unknown pomo command");
            cJSON_Delete(root);
            return;
        }
        const uint32_t minutes = get_u32(root, "minutes");
        m.pomo.minutes = minutes > UI_POMO_MAX_MINUTES ? UI_POMO_MAX_MINUTES : (uint16_t)minutes;
        post(&m);
    } else if (strcmp(t, "image") == 0) {
        const uint32_t id = get_u32(root, "id");
        const uint32_t size = get_u32(root, "size");
        if (!ble_image_expect(conn, id, size)) {
            char buf[64];
            snprintf(buf, sizeof(buf), "{\"type\":\"image\",\"id\":%lu,\"ok\":false}", (unsigned long)id);
            ble_notify_conn(conn, buf);
        }
    } else {
        ESP_LOGW(TAG, "unknown message type '%s'", t);
    }
    cJSON_Delete(root);
}

static void on_image(uint16_t conn, uint32_t id, uint8_t *jpeg, size_t len)
{
    msg_t m = {.kind = MSG_IMAGE, .conn = conn, .image = {.id = id, .jpeg = jpeg, .len = len}};
    post(&m);
}

/* ---------- UI callback (LVGL task) ---------- */

static void on_gesture(ui_gesture_t g)
{
    msg_t m = {.kind = MSG_GESTURE, .conn = BLE_CONN_NONE, .gesture = g};
    if (xQueueSend(s_queue, &m, 0) != pdTRUE) {
        ESP_LOGW(TAG, "queue full, gesture %d dropped", g);
    }
}

/* ---------- app task ---------- */

/* Sends to one client, or to all of them when conn is BLE_CONN_NONE. */
static void send_to(uint16_t conn, const char *msg)
{
    if (conn == BLE_CONN_NONE) {
        ble_notify(msg);
    } else {
        ble_notify_conn(conn, msg);
    }
}

static void send_pomo(uint16_t conn)
{
    static const char *const states[] = {"idle", "running", "paused", "done"};
    ui_pomo_state_t state;
    uint32_t duration, remaining;
    pomo_cycle_t cycle;
    ui_pomo_get(&state, &duration, &remaining, &cycle);
    save_pomo_minutes(cycle.minutes);
    char buf[256];
    snprintf(buf, sizeof(buf), "{\"type\":\"pomo\",\"state\":\"%s\",\"duration\":%lu,\"remaining\":%lu,"
             "\"phase\":\"%s\",\"round\":%u,\"focus\":%u,\"short_break\":%u,\"long_break\":%u}",
             states[state], (unsigned long)duration, (unsigned long)remaining,
             pomo_phase_name(cycle.phase), cycle.round, cycle.minutes[0], cycle.minutes[1], cycle.minutes[2]);
    send_to(conn, buf);
}

static void send_settings(void)
{
    char buf[96];
    snprintf(buf, sizeof(buf), "{\"type\":\"settings\",\"pulse\":%s,\"flip\":%s,\"pomo_enabled\":%s}",
             bool_str(ui_get_pulse()), bool_str(ui_get_flip()), bool_str(ui_get_pomo_enabled()));
    ble_notify(buf);
}

static void send_hello(uint16_t conn)
{
    cJSON *hello = cJSON_CreateObject();
    if (!hello) {
        ESP_LOGE(TAG, "could not allocate hello message");
        return;
    }
    cJSON_AddStringToObject(hello, "type", "hello");
    cJSON_AddStringToObject(hello, "fw", esp_app_get_description()->version);
    cJSON_AddStringToObject(hello, "name", s_name);
    cJSON_AddStringToObject(hello, "border", border_name(ui_get_border()));
    cJSON_AddBoolToObject(hello, "pulse", ui_get_pulse());
    cJSON_AddBoolToObject(hello, "flip", ui_get_flip());
    cJSON_AddBoolToObject(hello, "pomo_enabled", ui_get_pomo_enabled());
    cJSON_AddBoolToObject(hello, "booking_supported", true);
    cJSON_AddStringToObject(hello, "screen", ui_screen_name(ui_get_screen()));
    cJSON_AddNumberToObject(hello, "mtu", ble_mtu(conn));
    char *json = cJSON_PrintUnformatted(hello);
    cJSON_Delete(hello);
    if (!json) {
        ESP_LOGE(TAG, "could not serialize hello message");
        return;
    }
    ble_notify_conn(conn, json);
    free(json);
    char faces[64];
    snprintf(faces, sizeof(faces), "{\"type\":\"faces\",\"supported\":true,\"screen\":\"%s\"}",
             ui_screen_name(ui_get_screen()));
    ble_notify_conn(conn, faces);
    ble_notify_conn(conn, "{\"type\":\"ota_info\",\"protocol\":1,\"hardware\":\"waveshare-esp32s3-touch-amoled-1.32\"}");
    send_pomo(conn);
}

/* Persists the current border and reports it to every client. */
static void border_changed(bool from_device)
{
    char buf[72];
    const ui_border_t b = ui_get_border();
    save_u8("border", (uint8_t)b);
    snprintf(buf, sizeof(buf), "{\"type\":\"border\",\"color\":\"%s\",\"source\":\"%s\"}", border_name(b),
             from_device ? "device" : "remote");
    ble_notify(buf);
}

static void send_cmd(const char *cmd)
{
    char buf[48];
    snprintf(buf, sizeof(buf), "{\"type\":\"cmd\",\"cmd\":\"%s\"}", cmd);
    send_to(s_music_conn, buf);
}

static void handle_gesture(ui_gesture_t g)
{
    char buf[48];
    switch (g) {
    case UI_GESTURE_NEXT:
        send_cmd("next");
        break;
    case UI_GESTURE_PREV:
        send_cmd("prev");
        break;
    case UI_GESTURE_TOGGLE:
        send_cmd("toggle");
        break;
    case UI_GESTURE_BORDER:
        border_changed(true);
        break;
    case UI_GESTURE_SCREEN: {
        const ui_screen_t screen = ui_get_screen();
        save_u8("screen", (uint8_t)screen);
        snprintf(buf, sizeof(buf), "{\"type\":\"screen\",\"screen\":\"%s\"}", ui_screen_name(screen));
        ble_notify(buf);
        break;
    }
    case UI_GESTURE_POMO:
        send_pomo(BLE_CONN_NONE);
        break;
    case UI_GESTURE_SETTINGS:
        save_u8("pulse", (uint8_t)ui_get_pulse());
        send_settings();
        break;
    case UI_GESTURE_RESET_PAIRING:
        ble_reset_pairing();
        break;
    case UI_GESTURE_PAIR_NEW:
        ble_pair_new_device();
        break;
    case UI_GESTURE_CANCEL_PAIRING:
        ble_cancel_pair_new_device();
        break;
    }
}

static void handle(msg_t *m)
{
    char buf[96];
    switch (m->kind) {
    case MSG_CONNECTION:
        ESP_LOGI(TAG, "client %u %s, %d connected", m->conn, m->connection.connected ? "connected" : "disconnected",
                 m->connection.clients);
        if (!m->connection.connected && m->conn == s_music_conn) {
            s_music_conn = BLE_CONN_NONE;
            ui_clear_track();
        }
        if (!m->connection.connected && m->conn == s_booking_conn) {
            s_booking_conn = BLE_CONN_NONE;
            ui_set_booking(NULL, 0);
        }
        ui_set_connected(m->connection.clients > 0);
        break;
    case MSG_SUBSCRIBED:
        send_hello(m->conn);
        break;
    case MSG_TRACK:
        s_music_conn = m->conn;
        ui_set_track(m->track.title, m->track.artist, m->track.album, m->track.duration);
        ui_set_position(m->track.position, m->track.playing);
        free(m->track.title);
        free(m->track.artist);
        free(m->track.album);
        break;
    case MSG_STATE:
        s_music_conn = m->conn;
        ui_set_position(m->state.position, m->state.playing);
        break;
    case MSG_CLEAR:
        /* A client with nothing to play must not wipe the track another client is relaying. */
        if (s_music_conn != BLE_CONN_NONE && m->conn != s_music_conn) {
            break;
        }
        s_music_conn = m->conn;
        ui_clear_track();
        break;
    case MSG_IMAGE: {
        const int64_t t0 = esp_timer_get_time();
        const esp_err_t err = cover_decode(m->image.jpeg, m->image.len, ui_cover_back_buffer());
        free(m->image.jpeg);
        if (err == ESP_OK) {
            ui_cover_commit();
            ESP_LOGI(TAG, "cover %lu (%u bytes) shown in %lld ms", (unsigned long)m->image.id,
                     (unsigned)m->image.len, (esp_timer_get_time() - t0) / 1000);
        }
        snprintf(buf, sizeof(buf), "{\"type\":\"image\",\"id\":%lu,\"ok\":%s}", (unsigned long)m->image.id,
                 bool_str(err == ESP_OK));
        ble_notify_conn(m->conn, buf);
        break;
    }
    case MSG_GESTURE:
        handle_gesture(m->gesture);
        break;
    case MSG_SCREEN:
        if (!ui_select_screen(m->screen)) {
            ESP_LOGW(TAG, "screen selection unavailable: %s", ui_screen_name(m->screen));
            ble_notify_conn(m->conn, "{\"type\":\"screen\",\"ok\":false}");
        }
        break;
    case MSG_BORDER:
        ESP_LOGI(TAG, "client %u set border %s", m->conn, border_name(m->border));
        ui_set_border(m->border);
        border_changed(false);
        break;
    case MSG_SETTINGS:
        if (m->settings.pulse >= 0) {
            ui_set_pulse(m->settings.pulse);
            save_u8("pulse", (uint8_t)m->settings.pulse);
        }
        if (m->settings.flip >= 0) {
            ui_set_flip(m->settings.flip);
            save_u8("flip", (uint8_t)m->settings.flip);
        }
        if (m->settings.pomo_enabled >= 0) {
            if (save_u8("pomo_enabled", (uint8_t)m->settings.pomo_enabled)) {
                ui_set_pomo_enabled(m->settings.pomo_enabled);
            }
        }
        ESP_LOGI(TAG, "settings: pulse %d, flip %d", ui_get_pulse(), ui_get_flip());
        send_settings();
        break;
    case MSG_TIME: {
        const struct timeval tv = {.tv_sec = (time_t)m->time.epoch};
        settimeofday(&tv, NULL);
        const int32_t offset = m->time.offset_min;
        ui_set_time_offset(offset < -14 * 60 || offset > 14 * 60 ? 0 : offset);
        ESP_LOGI(TAG, "time set to %lld (UTC%+ld min)", (long long)m->time.epoch, (long)offset);
        break;
    }
    case MSG_POMO:
        ui_pomo_command(m->pomo.cmd, m->pomo.minutes);
        send_pomo(BLE_CONN_NONE);
        break;
    case MSG_POMO_CONFIG:
        ui_pomo_configure(m->pomo_config[0], m->pomo_config[1], m->pomo_config[2]);
        send_pomo(BLE_CONN_NONE);
        break;
    case MSG_BOOKING:
        if (m->booking.remaining > 0 || s_booking_conn == m->conn || s_booking_conn == BLE_CONN_NONE) {
            s_booking_conn = m->booking.remaining > 0 ? m->conn : BLE_CONN_NONE;
            ui_set_booking(m->booking.title, m->booking.remaining);
        }
        free(m->booking.title);
        ble_notify_conn(m->conn, "{\"type\":\"booking\",\"ok\":true}");
        break;
    case MSG_NAME: {
        nvs_handle_t h;
        esp_err_t err = nvs_open("oc", NVS_READWRITE, &h);
        if (err == ESP_OK) {
            err = nvs_set_str(h, "name", m->name);
            if (err == ESP_OK) err = nvs_commit(h);
            nvs_close(h);
        }
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "could not save orb name: %s", esp_err_to_name(err));
            ble_notify_conn(m->conn, "{\"type\":\"name\",\"ok\":false}");
        } else {
            strcpy(s_name, m->name);
            ble_set_name(m->name);
            ble_notify_conn(m->conn, "{\"type\":\"name\",\"ok\":true}");
        }
        break;
    }
    }
}

static void app_task(void *arg)
{
    msg_t m;
    for (;;) {
        if (xQueueReceive(s_queue, &m, portMAX_DELAY) == pdTRUE) {
            handle(&m);
        }
    }
}

void app_main(void)
{
    ESP_ERROR_CHECK(nvs_flash_init());

    s_queue = xQueueCreate(16, sizeof(msg_t));
    assert(s_queue);

    ui_display_start();
    const ui_config_t config = load_config();
    strcpy(s_name, config.name);
    const esp_err_t audio_err = audio_init();
    if (audio_err != ESP_OK) ESP_LOGE(TAG, "audio visualizers unavailable: %s", esp_err_to_name(audio_err));
    ui_init(&config, on_gesture);

    /* JPEG decoding needs a few KB of stack. */
    xTaskCreatePinnedToCore(app_task, "app", 8192, NULL, 5, NULL, 1);

    static const ble_callbacks_t callbacks = {
        .on_connection = on_connection,
        .on_subscribed = on_subscribed,
        .on_ctrl = on_ctrl,
        .on_image = on_image,
    };
    ota_init();
    ble_init(&callbacks, config.name);
    ESP_LOGI(TAG, "StatusOrb %s ready", esp_app_get_description()->version);
}
