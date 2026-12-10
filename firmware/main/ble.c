#include "ble.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "host/ble_hs.h"
#include "host/ble_sm.h"
#include "host/ble_store.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "nvs.h"
#include "ota.h"
#include "pairing_window.h"
#include "protocol.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "ui.h"

void ble_store_config_init(void);

static const char *TAG = "ble";

_Static_assert(OC_MAX_CLIENTS <= CONFIG_BT_NIMBLE_MAX_CONNECTIONS, "raise CONFIG_BT_NIMBLE_MAX_CONNECTIONS");
_Static_assert(OC_MAX_BONDS <= CONFIG_BT_NIMBLE_MAX_BONDS, "raise CONFIG_BT_NIMBLE_MAX_BONDS");

static const ble_uuid128_t s_svc_uuid = OC_SVC_UUID;
static const ble_uuid128_t s_ctrl_uuid = OC_CTRL_UUID;
static const ble_uuid128_t s_image_uuid = OC_IMAGE_UUID;
static const ble_uuid128_t s_event_uuid = OC_EVENT_UUID;
static const ble_uuid128_t s_ota_uuid = OC_OTA_UUID;

static ble_callbacks_t s_cb;
static uint8_t s_own_addr_type;
static uint16_t s_event_handle;
static uint16_t s_pairing_conn = BLE_CONN_NONE;
static pairing_window_t s_pairing_window;
static bool s_bond_write_failed;
static bool s_bond_delete_failed;
static int (*s_store_write)(int type, const union ble_store_value *value);
static int (*s_store_delete)(int type, const union ble_store_key *key);
static bool s_recovering;
static struct ble_npl_event s_reset_event;
static struct ble_npl_event s_name_event;
static struct ble_npl_event s_notify_event;
static struct ble_npl_event s_pair_new_event;
static struct ble_npl_event s_pair_cancel_event;
static struct ble_npl_callout s_auth_timer;
static bool s_auth_timer_running;
static TaskHandle_t s_host_task;
static char s_pending_name[OC_DEVICE_NAME_MAX_BYTES + 1];

/* Written by the host task, read by any task under s_lock. */
static struct {
    uint16_t conn;
    bool subscribed;
    bool authorized;
    uint32_t generation;
    int64_t auth_deadline_us;
    char name[OC_CLIENT_NAME_MAX_BYTES + 1];
} s_clients[OC_MAX_CLIENTS];
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

#define NOTIFY_QUEUE_SIZE 16
typedef struct {
    uint16_t conn;
    uint32_t generation;
    char msg[OC_CTRL_MAX_LEN + 1];
} notification_t;
static notification_t s_notifications[NOTIFY_QUEUE_SIZE];
static unsigned s_notify_head, s_notify_count;

/* One image transfer at a time (from `conn`); only touched from the NimBLE host task. */
static struct {
    uint16_t conn;
    uint8_t *buf;
    size_t size;
    size_t received;
    size_t acked;
    uint32_t id;
} s_img = {.conn = BLE_CONN_NONE};

static bool advertise(void);

static int store_write(int type, const union ble_store_value *value)
{
    const int rc = s_store_write(type, value);
    if (rc != 0 && (type == BLE_STORE_OBJ_TYPE_OUR_SEC || type == BLE_STORE_OBJ_TYPE_PEER_SEC)) {
        s_bond_write_failed = true;
        ESP_LOGE(TAG, "Bluetooth bond storage failed: %d", rc);
    }
    return rc;
}

static int store_delete(int type, const union ble_store_key *key)
{
    const int rc = s_store_delete(type, key);
    if (rc != 0 && rc != BLE_HS_ENOENT) {
        s_bond_delete_failed = true;
        ESP_LOGE(TAG, "Bluetooth bond deletion failed: %d", rc);
    }
    return rc;
}

static int client_index(uint16_t conn)
{
    for (int i = 0; i < OC_MAX_CLIENTS; i++) {
        if (s_clients[i].conn == conn) {
            return i;
        }
    }
    return -1;
}

uint32_t ble_client_generation(uint16_t conn)
{
    uint32_t generation = 0;
    portENTER_CRITICAL(&s_lock);
    for (int i = 0; i < OC_MAX_CLIENTS; i++) {
        if (s_clients[i].conn == conn && s_clients[i].authorized) generation = s_clients[i].generation;
    }
    portEXIT_CRITICAL(&s_lock);
    return generation;
}

static int client_count(void)
{
    int n = 0;
    for (int i = 0; i < OC_MAX_CLIENTS; i++) {
        n += s_clients[i].conn != BLE_CONN_NONE;
    }
    return n;
}

static int authorized_count(void)
{
    int n = 0;
    for (int i = 0; i < OC_MAX_CLIENTS; i++) {
        n += s_clients[i].conn != BLE_CONN_NONE && s_clients[i].authorized;
    }
    return n;
}

static void update_pairing_availability(void)
{
    ble_addr_t peers[CONFIG_BT_NIMBLE_MAX_BONDS];
    int count = 0;
    const int rc = ble_store_util_bonded_peers(peers, &count, CONFIG_BT_NIMBLE_MAX_BONDS);
    if (rc != 0) ESP_LOGE(TAG, "could not check pairing slots: %d", rc);
    ui_set_pairing_available(rc == 0 && s_auth_timer_running && !s_recovering &&
                             s_pairing_conn == BLE_CONN_NONE && pairing_slots_available(count, client_count()));
}

static uint32_t new_passkey(void)
{
    uint32_t random;
    do {
        random = esp_random();
    } while (random >= UINT32_MAX - (UINT32_MAX % 1000000u));
    return random % 1000000u;
}

static void image_reset(void)
{
    free(s_img.buf);
    memset(&s_img, 0, sizeof(s_img));
    s_img.conn = BLE_CONN_NONE;
}

bool ble_image_expect(uint16_t conn, uint32_t id, size_t size)
{
    image_reset();
    if (size == 0 || size > OC_IMAGE_MAX_BYTES) {
        ESP_LOGW(TAG, "rejecting image %lu of %u bytes", (unsigned long)id, (unsigned)size);
        return false;
    }
    s_img.buf = heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
    if (!s_img.buf) {
        ESP_LOGE(TAG, "no memory for image of %u bytes", (unsigned)size);
        return false;
    }
    s_img.conn = conn;
    s_img.size = size;
    s_img.id = id;
    return true;
}

static void send_ack(void)
{
    char msg[80];
    snprintf(msg, sizeof(msg), "{\"type\":\"ack\",\"id\":%lu,\"received\":%u}", (unsigned long)s_img.id,
             (unsigned)s_img.received);
    ble_notify_conn(s_img.conn, msg);
    s_img.acked = s_img.received;
}

static int on_image_write(uint16_t conn, struct os_mbuf *om)
{
    const uint16_t len = OS_MBUF_PKTLEN(om);
    if (!s_img.buf || conn != s_img.conn) {
        return 0; /* stale chunk from a cancelled transfer, or another client's */
    }
    if (s_img.received + len > s_img.size) {
        ESP_LOGW(TAG, "image %lu overflow, dropping transfer", (unsigned long)s_img.id);
        image_reset();
        return 0;
    }
    uint16_t copied = 0;
    ble_hs_mbuf_to_flat(om, s_img.buf + s_img.received, len, &copied);
    s_img.received += copied;

    if (s_img.received == s_img.size) {
        send_ack();
        uint8_t *buf = s_img.buf;
        const size_t size = s_img.size;
        const uint32_t id = s_img.id;
        s_img.buf = NULL;
        image_reset();
        if (s_cb.on_image) {
            s_cb.on_image(conn, id, buf, size);
        } else {
            free(buf);
        }
    } else if (s_img.received - s_img.acked >= OC_ACK_STEP) {
        send_ack();
    }
    return 0;
}

static int gatt_access(uint16_t conn_handle, uint16_t attr_handle, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    struct ble_gap_conn_desc desc;
    const int client = client_index(conn_handle);
    if (s_recovering || client < 0 || !s_clients[client].authorized || ble_gap_conn_find(conn_handle, &desc) != 0 ||
        !desc.sec_state.encrypted || !desc.sec_state.authenticated || !desc.sec_state.bonded) {
        return BLE_ATT_ERR_INSUFFICIENT_AUTHEN;
    }
    const ble_uuid_t *uuid = ctxt->chr->uuid;

    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        char status[24];
        const int len = snprintf(status, sizeof(status), "{\"mtu\":%u}", ble_mtu(conn_handle));
        return os_mbuf_append(ctxt->om, status, len) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) {
        return BLE_ATT_ERR_UNLIKELY;
    }

    if (ble_uuid_cmp(uuid, &s_ota_uuid.u) == 0) {
        const uint16_t len = OS_MBUF_PKTLEN(ctxt->om);
        if (len < 9 || len > 512) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        uint8_t frame[512];
        uint16_t copied = 0;
        if (ble_hs_mbuf_to_flat(ctxt->om, frame, sizeof(frame), &copied) != 0 ||
            !ota_enqueue(conn_handle, ble_client_generation(conn_handle), frame, copied)) {
            return BLE_ATT_ERR_INSUFFICIENT_RES;
        }
        return 0;
    }

    if (ble_uuid_cmp(uuid, &s_image_uuid.u) == 0) {
        return on_image_write(conn_handle, ctxt->om);
    }

    if (ble_uuid_cmp(uuid, &s_ctrl_uuid.u) == 0) {
        const uint16_t len = OS_MBUF_PKTLEN(ctxt->om);
        if (len > OC_CTRL_MAX_LEN) {
            return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        }
        char buf[OC_CTRL_MAX_LEN + 1];
        uint16_t copied = 0;
        ble_hs_mbuf_to_flat(ctxt->om, buf, len, &copied);
        buf[copied] = '\0';
        if (s_cb.on_ctrl) {
            s_cb.on_ctrl(conn_handle, buf, copied);
        }
        return 0;
    }
    return BLE_ATT_ERR_UNLIKELY;
}

static const struct ble_gatt_svc_def s_services[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &s_svc_uuid.u,
        .characteristics =
            (struct ble_gatt_chr_def[]){
                {
                    .uuid = &s_ctrl_uuid.u,
                    .access_cb = gatt_access,
                    .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_AUTHEN,
                },
                {
                    .uuid = &s_image_uuid.u,
                    .access_cb = gatt_access,
                    .flags = BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_AUTHEN,
                },
                {
                    .uuid = &s_ota_uuid.u,
                    .access_cb = gatt_access,
                    .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_AUTHEN,
                },
                {
                    .uuid = &s_event_uuid.u,
                    .access_cb = gatt_access,
                    .flags = BLE_GATT_CHR_F_NOTIFY | BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_AUTHEN,
                    .val_handle = &s_event_handle,
                },
                {0},
            },
    },
    {0},
};

static void notify_one(uint16_t conn, const char *msg)
{
    struct os_mbuf *om = ble_hs_mbuf_from_flat(msg, strlen(msg));
    if (!om) {
        ESP_LOGW(TAG, "notify: out of mbufs");
        return;
    }
    const int rc = ble_gatts_notify_custom(conn, s_event_handle, om);
    if (rc != 0) {
        ESP_LOGW(TAG, "notify to %u failed: %d", conn, rc);
    }
}

static void notify_event_cb(struct ble_npl_event *event)
{
    for (;;) {
        notification_t item;
        bool ok;
        taskENTER_CRITICAL(&s_lock);
        if (!s_notify_count) {
            taskEXIT_CRITICAL(&s_lock);
            return;
        }
        item = s_notifications[s_notify_head];
        s_notify_head = (s_notify_head + 1) % NOTIFY_QUEUE_SIZE;
        s_notify_count--;
        const int i = client_index(item.conn);
        ok = i >= 0 && s_clients[i].generation == item.generation &&
             s_clients[i].subscribed && s_clients[i].authorized;
        taskEXIT_CRITICAL(&s_lock);
        if (ok && !s_recovering) notify_one(item.conn, item.msg);
    }
}

static void queue_notification(uint16_t conn, uint32_t generation, const char *msg)
{
    const size_t len = strlen(msg);
    if (len > OC_CTRL_MAX_LEN) {
        ESP_LOGE(TAG, "notification too long");
        return;
    }
    if (xTaskGetCurrentTaskHandle() == s_host_task) {
        const int i = client_index(conn);
        if (!s_recovering && i >= 0 && s_clients[i].generation == generation &&
            s_clients[i].subscribed && s_clients[i].authorized) notify_one(conn, msg);
        return;
    }
    taskENTER_CRITICAL(&s_lock);
    if (s_notify_count == NOTIFY_QUEUE_SIZE) {
        taskEXIT_CRITICAL(&s_lock);
        ESP_LOGW(TAG, "notification queue full");
        return;
    }
    notification_t *item = &s_notifications[(s_notify_head + s_notify_count) % NOTIFY_QUEUE_SIZE];
    item->conn = conn;
    item->generation = generation;
    memcpy(item->msg, msg, len + 1);
    s_notify_count++;
    taskEXIT_CRITICAL(&s_lock);
    ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &s_notify_event);
}

void ble_notify_conn(uint16_t conn, const char *msg)
{
    uint32_t generation = 0;
    bool ok = false;
    taskENTER_CRITICAL(&s_lock);
    const int i = conn == BLE_CONN_NONE ? -1 : client_index(conn);
    if (i >= 0 && s_clients[i].subscribed && s_clients[i].authorized) {
        generation = s_clients[i].generation;
        ok = true;
    }
    taskEXIT_CRITICAL(&s_lock);
    if (ok) queue_notification(conn, generation, msg);
}

void ble_notify(const char *msg)
{
    struct { uint16_t conn; uint32_t generation; } targets[OC_MAX_CLIENTS];
    int n = 0;
    taskENTER_CRITICAL(&s_lock);
    for (int i = 0; i < OC_MAX_CLIENTS; i++) {
        if (s_clients[i].conn != BLE_CONN_NONE && s_clients[i].subscribed && s_clients[i].authorized) {
            targets[n].conn = s_clients[i].conn;
            targets[n++].generation = s_clients[i].generation;
        }
    }
    taskEXIT_CRITICAL(&s_lock);
    for (int i = 0; i < n; i++) {
        queue_notification(targets[i].conn, targets[i].generation, msg);
    }
}

uint16_t ble_mtu(uint16_t conn)
{
    const uint16_t mtu = ble_att_mtu(conn);
    return mtu ? mtu : 23;
}

static void set_client(int i, uint16_t conn, bool subscribed, bool authorized)
{
    taskENTER_CRITICAL(&s_lock);
    if (s_clients[i].conn != conn) {
        s_clients[i].generation++;
        s_clients[i].auth_deadline_us = conn == BLE_CONN_NONE ? 0 : esp_timer_get_time() + 45000000;
        s_clients[i].name[0] = '\0';
    }
    s_clients[i].conn = conn;
    s_clients[i].subscribed = subscribed;
    s_clients[i].authorized = authorized;
    taskEXIT_CRITICAL(&s_lock);
}

static void peer_key(const ble_addr_t *peer, char key[15])
{
    snprintf(key, 15, "%02x%02x%02x%02x%02x%02x%02x", peer->type, peer->val[0], peer->val[1],
             peer->val[2], peer->val[3], peer->val[4], peer->val[5]);
}

static void peer_label(const ble_addr_t *peer, char name[OC_CLIENT_NAME_MAX_BYTES + 1])
{
    char key[15];
    peer_key(peer, key);
    snprintf(name, OC_CLIENT_NAME_MAX_BYTES + 1, "Device %s", key + 8);
    nvs_handle_t h;
    esp_err_t err = nvs_open("peers", NVS_READONLY, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND) return;
    if (err == ESP_OK) {
        size_t size = OC_CLIENT_NAME_MAX_BYTES + 1;
        err = nvs_get_str(h, key, name, &size);
        nvs_close(h);
    }
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) ESP_LOGE(TAG, "could not load device label: %s", esp_err_to_name(err));
}

static bool save_peer_label(const ble_addr_t *peer, const char *name)
{
    char key[15];
    peer_key(peer, key);
    nvs_handle_t h;
    esp_err_t err = nvs_open("peers", NVS_READWRITE, &h);
    if (err == ESP_OK) {
        if (name) err = nvs_set_str(h, key, name);
        else {
            err = nvs_erase_key(h, key);
            if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;
        }
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    if (err != ESP_OK) ESP_LOGE(TAG, "could not save device label: %s", esp_err_to_name(err));
    return err == ESP_OK;
}

static void send_pairings(uint16_t conn)
{
    ble_addr_t peers[CONFIG_BT_NIMBLE_MAX_BONDS];
    struct ble_gap_conn_desc self;
    int count = 0;
    if (ble_gap_conn_find(conn, &self) != 0 ||
        ble_store_util_bonded_peers(peers, &count, CONFIG_BT_NIMBLE_MAX_BONDS) != 0) {
        ESP_LOGE(TAG, "could not list paired devices");
        ble_notify_conn(conn, "{\"type\":\"pairing\"}");
        return;
    }
    for (int i = 0; i < count; i++) {
        char key[15], name[OC_CLIENT_NAME_MAX_BYTES + 1];
        peer_key(&peers[i], key);
        peer_label(&peers[i], name);
        bool connected = false;
        for (int j = 0; j < OC_MAX_CLIENTS; j++) {
            struct ble_gap_conn_desc desc;
            if (s_clients[j].authorized && ble_gap_conn_find(s_clients[j].conn, &desc) == 0 &&
                ble_addr_cmp(&peers[i], &desc.peer_id_addr) == 0) connected = true;
        }
        cJSON *root = cJSON_CreateObject();
        bool ok = root && cJSON_AddStringToObject(root, "type", "pairing") &&
            cJSON_AddNumberToObject(root, "index", i) && cJSON_AddNumberToObject(root, "total", count) &&
            cJSON_AddStringToObject(root, "key", key) && cJSON_AddStringToObject(root, "name", name) &&
            cJSON_AddBoolToObject(root, "connected", connected) &&
            cJSON_AddBoolToObject(root, "self", ble_addr_cmp(&peers[i], &self.peer_id_addr) == 0);
        char *json = ok ? cJSON_PrintUnformatted(root) : NULL;
        if (json && strlen(json) <= ble_mtu(conn) - 3) ble_notify_conn(conn, json);
        else {
            ESP_LOGE(TAG, "could not send paired devices");
            ble_notify_conn(conn, "{\"type\":\"pairing\"}");
        }
        free(json);
        cJSON_Delete(root);
    }
}

static void send_clients(void)
{
    char connected[2 * (OC_CLIENT_NAME_MAX_BYTES + 2) + 1] = "";
    for (int i = 0; i < OC_MAX_CLIENTS; i++) {
        if (!s_clients[i].authorized) continue;
        if (connected[0]) strcat(connected, "\n");
        strcat(connected, s_clients[i].name[0] ? s_clients[i].name : "Unknown device");
    }
    ui_set_devices(connected);
    update_pairing_availability();
    for (int target = 0; target < OC_MAX_CLIENTS; target++) {
        if (!s_clients[target].authorized || !s_clients[target].subscribed) continue;
        cJSON *root = cJSON_CreateObject();
        cJSON *devices = root ? cJSON_AddArrayToObject(root, "devices") : NULL;
        bool ok = devices && cJSON_AddStringToObject(root, "type", "clients");
        for (int i = 0; ok && i < OC_MAX_CLIENTS; i++) {
            if (!s_clients[i].authorized) continue;
            cJSON *device = cJSON_CreateObject();
            if (!device) {
                ok = false;
                break;
            }
            cJSON_AddItemToArray(devices, device);
            ok = cJSON_AddStringToObject(device, "name", s_clients[i].name[0] ? s_clients[i].name : "Unknown device") &&
                 cJSON_AddBoolToObject(device, "self", i == target);
        }
        char *json = ok ? cJSON_PrintUnformatted(root) : NULL;
        if (json && strlen(json) <= ble_mtu(s_clients[target].conn) - 3) {
            ble_notify_conn(s_clients[target].conn, json);
        } else {
            ESP_LOGW(TAG, "could not send connected devices to client %u", s_clients[target].conn);
            ble_notify_conn(s_clients[target].conn, "{\"type\":\"clients\"}");
        }
        free(json);
        cJSON_Delete(root);
        send_pairings(s_clients[target].conn);
    }
}

void ble_set_client_label(uint16_t conn, const char *name)
{
    const int i = client_index(conn);
    const size_t len = strlen(name);
    if (i < 0 || !s_clients[i].authorized || len == 0 || len > OC_CLIENT_NAME_MAX_BYTES) {
        ESP_LOGW(TAG, "invalid client label");
        return;
    }
    for (size_t j = 0; j < len; j++) {
        if ((unsigned char)name[j] < 32 || (unsigned char)name[j] == 127) {
            ESP_LOGW(TAG, "invalid client label");
            return;
        }
    }
    memcpy(s_clients[i].name, name, len + 1);
    struct ble_gap_conn_desc desc;
    if (ble_gap_conn_find(conn, &desc) == 0) {
        char saved[OC_CLIENT_NAME_MAX_BYTES + 1];
        peer_label(&desc.peer_id_addr, saved);
        if (strcmp(saved, name) != 0) save_peer_label(&desc.peer_id_addr, name);
    } else ESP_LOGE(TAG, "could not identify device for label");
    send_clients();
}

static void forget_pairings(uint16_t conn, uint32_t id, const char *selected)
{
    struct ble_gap_conn_desc desc;
    ble_addr_t peers[CONFIG_BT_NIMBLE_MAX_BONDS];
    int count = 0;
    const int requester = client_index(conn);
    bool ok = requester >= 0 && s_clients[requester].authorized &&
              ble_gap_conn_find(conn, &desc) == 0 && desc.sec_state.bonded;
    for (int i = 0; ok && i < OC_MAX_CLIENTS; i++) {
        if (s_clients[i].conn != BLE_CONN_NONE && i != requester && !s_clients[i].authorized) {
            ESP_LOGW(TAG, "cannot forget pairings while another device is pairing");
            ok = false;
        }
    }
    if (ok) {
        const int rc = ble_store_util_bonded_peers(peers, &count, CONFIG_BT_NIMBLE_MAX_BONDS);
        if (rc != 0) {
            ESP_LOGE(TAG, "could not list Bluetooth bonds: %d", rc);
            ok = false;
        }
    }
    bool requester_found = false;
    for (int i = 0; ok && i < count; i++) {
        if (ble_addr_cmp(&peers[i], &desc.peer_id_addr) == 0) requester_found = true;
    }
    if (ok && !requester_found) {
        ESP_LOGE(TAG, "requester's Bluetooth bond was not found");
        ok = false;
    }
    bool selected_found = selected == NULL;
    for (int i = 0; ok && i < count; i++) {
        char key[15];
        peer_key(&peers[i], key);
        if (selected && strcmp(selected, key) == 0 && ble_addr_cmp(&peers[i], &desc.peer_id_addr) != 0) {
            selected_found = true;
        }
    }
    if (ok && !selected_found) {
        ESP_LOGW(TAG, "pairing not found or requester attempted to forget itself");
        ok = false;
    }
    for (int i = 0; ok && i < count; i++) {
        if (ble_addr_cmp(&peers[i], &desc.peer_id_addr) == 0) continue;
        char peer_id[15];
        peer_key(&peers[i], peer_id);
        if (selected && strcmp(selected, peer_id) != 0) continue;
        for (int j = 0; ok && j < OC_MAX_CLIENTS; j++) {
            if (j == requester || s_clients[j].conn == BLE_CONN_NONE) continue;
            struct ble_gap_conn_desc other;
            const int find_rc = ble_gap_conn_find(s_clients[j].conn, &other);
            if (find_rc != 0) {
                ESP_LOGE(TAG, "could not identify connected client: %d", find_rc);
                ok = false;
            } else if (ble_addr_cmp(&peers[i], &other.peer_id_addr) == 0) {
                const uint16_t other_conn = s_clients[j].conn;
                const int term_rc = ble_gap_terminate(other_conn, BLE_ERR_REM_USER_CONN_TERM);
                if (term_rc != 0) {
                    ESP_LOGE(TAG, "could not disconnect client %u: %d", other_conn, term_rc);
                    ok = false;
                } else {
                    set_client(j, other_conn, false, false);
                    if (s_cb.on_connection) s_cb.on_connection(other_conn, false, authorized_count());
                    send_clients();
                }
            }
        }
        if (!ok) break;
        s_bond_delete_failed = false;
        const int rc = ble_gap_unpair(&peers[i]);
        struct ble_store_key_sec key = {.peer_addr = peers[i]};
        struct ble_store_value_sec value;
        if (rc != 0 || s_bond_delete_failed || ble_store_read_our_sec(&key, &value) != BLE_HS_ENOENT ||
            ble_store_read_peer_sec(&key, &value) != BLE_HS_ENOENT) {
            ESP_LOGE(TAG, "could not forget Bluetooth bond: %d", rc);
            ok = false;
        }
        if (ok && !save_peer_label(&peers[i], NULL)) ok = false;
    }
    char result[96];
    snprintf(result, sizeof(result), "{\"type\":\"%s\",\"id\":%lu,\"ok\":%s}",
             selected ? "forget_device" : "forget_others", (unsigned long)id, ok ? "true" : "false");
    ble_notify_conn(conn, result);
    send_clients();
}

void ble_forget_other_pairings(uint16_t conn, uint32_t id)
{
    forget_pairings(conn, id, NULL);
}

void ble_forget_pairing(uint16_t conn, uint32_t id, const char *key)
{
    forget_pairings(conn, id, key);
}

static void auth_timer_cb(struct ble_npl_event *event)
{
    const int64_t now = esp_timer_get_time();
    if (pairing_window_expire(&s_pairing_window, now)) {
        ui_hide_pairing();
        update_pairing_availability();
    }
    for (int i = 0; i < OC_MAX_CLIENTS; i++) {
        if (s_clients[i].conn != BLE_CONN_NONE && !s_clients[i].authorized &&
            s_clients[i].auth_deadline_us && now >= s_clients[i].auth_deadline_us) {
            ESP_LOGW(TAG, "client %u authentication timed out", s_clients[i].conn);
            s_clients[i].auth_deadline_us = 0;
            ble_gap_terminate(s_clients[i].conn, BLE_ERR_REM_USER_CONN_TERM);
        }
    }
    const int rc = ble_npl_callout_reset(&s_auth_timer, ble_npl_time_ms_to_ticks32(1000));
    s_auth_timer_running = rc == 0;
    if (rc != 0) {
        ESP_LOGE(TAG, "authentication timer failed: %d", rc);
        if (pairing_window_cancel(&s_pairing_window)) ui_hide_pairing();
        update_pairing_availability();
    }
}

static void finish_recovery(void)
{
    if (!s_recovering || client_count() != 0) {
        return;
    }
    const int rc = ble_store_clear();
    if (rc != 0) {
        ESP_LOGE(TAG, "could not clear Bluetooth bonds: %d; advertising remains disabled", rc);
        ui_pairing_reset_result(false);
        return;
    }
    s_recovering = false;
    ESP_LOGI(TAG, "Bluetooth bonds cleared");
    nvs_handle_t h;
    esp_err_t err = nvs_open("peers", NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_erase_all(h);
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    if (err != ESP_OK) ESP_LOGE(TAG, "could not clear device labels: %s", esp_err_to_name(err));
    ui_pairing_reset_result(true);
    update_pairing_availability();
    advertise();
}

static void reset_event_cb(struct ble_npl_event *event)
{
    s_recovering = true;
    if (pairing_window_cancel(&s_pairing_window)) ui_hide_pairing();
    update_pairing_availability();
    ble_gap_adv_stop();
    for (int i = 0; i < OC_MAX_CLIENTS; i++) {
        if (s_clients[i].conn != BLE_CONN_NONE) {
            ble_gap_terminate(s_clients[i].conn, BLE_ERR_REM_USER_CONN_TERM);
        }
    }
    finish_recovery();
}

static int mtu_exchange_cb(uint16_t conn, const struct ble_gatt_error *error, uint16_t mtu, void *arg)
{
    if (error->status != 0) ESP_LOGW(TAG, "client %u MTU exchange failed: %d", conn, error->status);
    return 0;
}

void ble_reset_pairing(void)
{
    ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &s_reset_event);
}

static void pair_new_event_cb(struct ble_npl_event *event)
{
    if (s_pairing_conn != BLE_CONN_NONE) {
        ESP_LOGW(TAG, "pairing already in progress");
        return;
    }
    ble_addr_t peers[CONFIG_BT_NIMBLE_MAX_BONDS];
    int count = 0;
    const int rc = ble_store_util_bonded_peers(peers, &count, CONFIG_BT_NIMBLE_MAX_BONDS);
    if (rc != 0 || !s_auth_timer_running || s_recovering || !pairing_slots_available(count, client_count())) {
        ESP_LOGW(TAG, "cannot prepare pairing: %d bonds, %d connections, error %d",
                 count, client_count(), rc);
        ui_pairing_unavailable();
        return;
    }
    if (!advertise()) {
        ui_pairing_unavailable();
        return;
    }
    const uint32_t passkey = new_passkey();
    pairing_window_open(&s_pairing_window, passkey, esp_timer_get_time() + 120000000LL);
    ui_show_pairing(passkey, true);
}

static void pair_cancel_event_cb(struct ble_npl_event *event)
{
    if (pairing_window_cancel(&s_pairing_window)) {
        ui_hide_pairing();
        update_pairing_availability();
    }
}

void ble_pair_new_device(void)
{
    ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &s_pair_new_event);
}

void ble_cancel_pair_new_device(void)
{
    ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &s_pair_cancel_event);
}

static void name_event_cb(struct ble_npl_event *event)
{
    char name[sizeof(s_pending_name)];
    taskENTER_CRITICAL(&s_lock);
    memcpy(name, s_pending_name, sizeof(name));
    taskEXIT_CRITICAL(&s_lock);
    int rc = ble_svc_gap_device_name_set(name);
    if (rc != 0) {
        ESP_LOGE(TAG, "could not set Bluetooth name: %d", rc);
        return;
    }
    ble_gap_adv_stop();
    advertise();
}

void ble_set_name(const char *name)
{
    taskENTER_CRITICAL(&s_lock);
    snprintf(s_pending_name, sizeof(s_pending_name), name[0] ? OC_DEVICE_NAME " - %s" : OC_DEVICE_NAME, name);
    taskEXIT_CRITICAL(&s_lock);
    ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &s_name_event);
}

static int gap_event(struct ble_gap_event *event, void *arg)
{
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT: {
        if (event->connect.status != 0) {
            advertise();
            break;
        }
        const uint16_t conn = event->connect.conn_handle;
        const int i = client_index(BLE_CONN_NONE);
        if (i < 0) {
            ble_gap_terminate(conn, BLE_ERR_CONN_LIMIT);
            break;
        }
        set_client(i, conn, false, false);
        update_pairing_availability();
        ESP_LOGI(TAG, "client %u connected (%d/%d)", conn, client_count(), OC_MAX_CLIENTS);
        /* Faster transfers: 2M PHY and maximum LL data length (both are best effort). */
        ble_gap_set_prefered_le_phy(conn, BLE_GAP_LE_PHY_2M_MASK, BLE_GAP_LE_PHY_2M_MASK, BLE_GAP_LE_PHY_CODED_ANY);
        ble_gap_set_data_len(conn, 251, 2120);
        advertise(); /* stays connectable for a second client */
        /* Some centrals wait for encryption before completing service discovery. */
        const int rc = ble_gap_security_initiate(conn);
        if (rc != 0 && rc != BLE_HS_EALREADY) {
            ESP_LOGE(TAG, "client %u could not start authentication: %d", conn, rc);
            ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
        } else {
            ESP_LOGI(TAG, "client %u requested authenticated encryption", conn);
        }
        break;
    }

    case BLE_GAP_EVENT_DISCONNECT: {
        const uint16_t conn = event->disconnect.conn.conn_handle;
        const int i = client_index(conn);
        const bool was_authorized = i >= 0 && s_clients[i].authorized;
        if (i >= 0) {
            set_client(i, BLE_CONN_NONE, false, false);
        }
        if (s_pairing_conn == conn) {
            s_pairing_conn = BLE_CONN_NONE;
            pairing_window_cancel(&s_pairing_window);
            ui_hide_pairing();
        }
        if (s_img.conn == conn) {
            image_reset();
        }
        ESP_LOGI(TAG, "client %u disconnected (reason 0x%x)", conn, event->disconnect.reason);
        if (was_authorized && s_cb.on_connection) {
            s_cb.on_connection(conn, false, authorized_count());
        }
        if (was_authorized) send_clients();
        else update_pairing_availability();
        if (s_recovering) finish_recovery(); else advertise();
        break;
    }

    case BLE_GAP_EVENT_SUBSCRIBE:
        if (event->subscribe.attr_handle == s_event_handle) {
            const uint16_t conn = event->subscribe.conn_handle;
            const int i = client_index(conn);
            if (i < 0) {
                break;
            }
            const bool authorized = s_clients[i].authorized;
            set_client(i, conn, event->subscribe.cur_notify, authorized);
            if (authorized && event->subscribe.cur_notify && s_cb.on_subscribed) {
                char status[24];
                snprintf(status, sizeof(status), "{\"mtu\":%u}", ble_mtu(conn));
                ble_notify_conn(conn, status);
                if (ble_mtu(conn) == BLE_ATT_MTU_DFLT) {
                    const int rc = ble_gattc_exchange_mtu(conn, mtu_exchange_cb, NULL);
                    if (rc != 0 && rc != BLE_HS_EALREADY) {
                        ESP_LOGW(TAG, "client %u could not start MTU exchange: %d", conn, rc);
                    }
                }
                s_cb.on_subscribed(conn);
                send_clients();
            }
        }
        break;

    case BLE_GAP_EVENT_REPEAT_PAIRING: {
        const struct ble_gap_repeat_pairing *repeat = &event->repeat_pairing;
        const uint16_t conn = repeat->conn_handle;
        const int client = client_index(conn);
        if (s_recovering || s_pairing_conn != BLE_CONN_NONE || client < 0 || s_clients[client].authorized ||
            !pairing_window_allows_repeat(&s_pairing_window, esp_timer_get_time(),
                                          repeat->new_authenticated, repeat->new_bonding)) {
            ESP_LOGW(TAG, "client %u requested repeat pairing; use Pair new device on the orb "
                     "to replace its stale bond with an authenticated pairing", conn);
            return BLE_GAP_REPEAT_PAIRING_IGNORE;
        }
        struct ble_gap_conn_desc desc;
        int rc = ble_gap_conn_find(conn, &desc);
        for (int i = 0; rc == 0 && i < OC_MAX_CLIENTS; i++) {
            if (i == client || !s_clients[i].authorized) continue;
            struct ble_gap_conn_desc other;
            rc = ble_gap_conn_find(s_clients[i].conn, &other);
            if (rc == 0 && ble_addr_cmp(&desc.peer_id_addr, &other.peer_id_addr) == 0) {
                ESP_LOGW(TAG, "cannot replace a bond used by another connected client");
                return BLE_GAP_REPEAT_PAIRING_IGNORE;
            }
        }
        if (rc != 0) {
            ESP_LOGE(TAG, "cannot identify clients for repeat pairing: %d", rc);
            return BLE_GAP_REPEAT_PAIRING_IGNORE;
        }
        s_bond_delete_failed = false;
        rc = ble_store_util_delete_peer(&desc.peer_id_addr);
        struct ble_store_key_sec key = {.peer_addr = desc.peer_id_addr};
        struct ble_store_value_sec value;
        const int own_rc = ble_store_read_our_sec(&key, &value);
        const int peer_rc = ble_store_read_peer_sec(&key, &value);
        if (rc != 0 || s_bond_delete_failed || own_rc != BLE_HS_ENOENT || peer_rc != BLE_HS_ENOENT) {
            ESP_LOGE(TAG, "could not replace stale bond for client %u: delete %d, own %d, peer %d",
                     conn, rc, own_rc, peer_rc);
            pairing_window_cancel(&s_pairing_window);
            ui_hide_pairing();
            update_pairing_availability();
            ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
            return BLE_GAP_REPEAT_PAIRING_IGNORE;
        }
        s_pairing_conn = conn;
        ESP_LOGI(TAG, "removed stale bond for client %u; retrying authenticated pairing", conn);
        send_clients();
        return BLE_GAP_REPEAT_PAIRING_RETRY;
    }

    case BLE_GAP_EVENT_PASSKEY_ACTION: {
        const uint16_t conn = event->passkey.conn_handle;
        ESP_LOGI(TAG, "pairing action %u for client %u", event->passkey.params.action, conn);
        if (s_recovering || event->passkey.params.action != BLE_SM_IOACT_DISP ||
            (s_pairing_conn != BLE_CONN_NONE && s_pairing_conn != conn)) {
            ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
            break;
        }
        struct ble_gap_conn_desc desc;
        ble_addr_t peers[CONFIG_BT_NIMBLE_MAX_BONDS];
        int count = 0;
        int rc = ble_gap_conn_find(conn, &desc);
        if (rc == 0) rc = ble_store_util_bonded_peers(peers, &count, CONFIG_BT_NIMBLE_MAX_BONDS);
        bool known = false;
        for (int i = 0; rc == 0 && i < count; i++) {
            if (ble_addr_cmp(&peers[i], &desc.peer_id_addr) == 0) known = true;
        }
        if (rc != 0 || (!known && count >= OC_MAX_BONDS)) {
            ESP_LOGW(TAG, "cannot pair client %u: %s (%d bonds, error %d)", conn,
                     rc ? "bond lookup failed" : "pairing limit reached", count, rc);
            ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
            break;
        }
        struct ble_sm_io io = {.action = BLE_SM_IOACT_DISP};
        if (!pairing_window_take(&s_pairing_window, esp_timer_get_time(), &io.passkey))
            io.passkey = new_passkey();
        s_pairing_conn = conn;
        s_bond_write_failed = false;
        const int i = client_index(conn);
        if (i >= 0) s_clients[i].auth_deadline_us = esp_timer_get_time() + 45000000;
        ui_show_pairing(io.passkey, false);
        rc = ble_sm_inject_io(conn, &io);
        if (rc != 0) {
            ESP_LOGW(TAG, "pairing failed: %d", rc);
            s_pairing_conn = BLE_CONN_NONE;
            ui_hide_pairing();
            ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
        }
        break;
    }

    case BLE_GAP_EVENT_ENC_CHANGE: {
        const uint16_t conn = event->enc_change.conn_handle;
        const int i = client_index(conn);
        const bool was_pairing = s_pairing_conn == conn;
        if (s_pairing_conn == conn) {
            s_pairing_conn = BLE_CONN_NONE;
            pairing_window_cancel(&s_pairing_window);
            ui_hide_pairing();
        }
        struct ble_gap_conn_desc desc;
        if (i < 0 || s_recovering || event->enc_change.status != 0 ||
            ble_gap_conn_find(conn, &desc) != 0 || !desc.sec_state.encrypted ||
            !desc.sec_state.authenticated || !desc.sec_state.bonded) {
            ESP_LOGW(TAG, "client %u did not establish authenticated bonded security (status %d)",
                     conn, event->enc_change.status);
            ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
            break;
        }
        struct ble_store_key_sec key = {.peer_addr = desc.peer_id_addr};
        struct ble_store_value_sec own, peer;
        if ((was_pairing && s_bond_write_failed) ||
            ble_store_read_our_sec(&key, &own) != 0 || !own.authenticated ||
            ble_store_read_peer_sec(&key, &peer) != 0 || !peer.authenticated) {
            ESP_LOGE(TAG, "client %u bond could not be stored (bond storage may be full)", conn);
            ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
            break;
        }
        const bool first = !s_clients[i].authorized;
        set_client(i, conn, s_clients[i].subscribed, true);
        if (first) ESP_LOGI(TAG, "client %u authenticated and bonded", conn);
        peer_label(&desc.peer_id_addr, s_clients[i].name);
        if (first && s_cb.on_connection) s_cb.on_connection(conn, true, authorized_count());
        if (first && s_clients[i].subscribed && s_cb.on_subscribed) s_cb.on_subscribed(conn);
        if (first) send_clients();
        break;
    }

    case BLE_GAP_EVENT_MTU: {
        char msg[40];
        ESP_LOGI(TAG, "client %u MTU %d", event->mtu.conn_handle, event->mtu.value);
        const int len = snprintf(msg, sizeof(msg), "{\"type\":\"mtu\",\"mtu\":%d}", event->mtu.value);
        if (len > event->mtu.value - 3) snprintf(msg, sizeof(msg), "{\"mtu\":%d}", event->mtu.value);
        ble_notify_conn(event->mtu.conn_handle, msg);
        const int i = client_index(event->mtu.conn_handle);
        if (i >= 0 && s_clients[i].authorized && s_clients[i].subscribed && s_cb.on_subscribed) {
            s_cb.on_subscribed(event->mtu.conn_handle);
            send_clients();
        }
        break;
    }

    case BLE_GAP_EVENT_ADV_COMPLETE:
        advertise();
        break;

    default:
        break;
    }
    return 0;
}

static bool advertise(void)
{
    if (s_recovering || client_count() >= OC_MAX_CLIENTS) return false;
    if (ble_gap_adv_active()) return true;
    struct ble_hs_adv_fields fields = {0};
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.uuids128 = (ble_uuid128_t *)&s_svc_uuid;
    fields.num_uuids128 = 1;
    fields.uuids128_is_complete = 1;
    int rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0) {
        ESP_LOGE(TAG, "adv fields: %d", rc);
        return false;
    }

    struct ble_hs_adv_fields rsp = {0};
    const char *name = ble_svc_gap_device_name();
    rsp.name = (const uint8_t *)name;
    rsp.name_len = strlen(name);
    rsp.name_is_complete = 1;
    rc = ble_gap_adv_rsp_set_fields(&rsp);
    if (rc != 0) {
        ESP_LOGE(TAG, "scan rsp fields: %d", rc);
        return false;
    }

    struct ble_gap_adv_params params = {0};
    params.conn_mode = BLE_GAP_CONN_MODE_UND;
    params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    rc = ble_gap_adv_start(s_own_addr_type, NULL, BLE_HS_FOREVER, &params, gap_event, NULL);
    if (rc != 0 && rc != BLE_HS_EALREADY) {
        ESP_LOGE(TAG, "adv start: %d", rc);
        return false;
    }
    return true;
}

static void on_sync(void)
{
    ble_hs_util_ensure_addr(0);
    ble_hs_id_infer_auto(0, &s_own_addr_type);
    const int rc = ble_npl_callout_reset(&s_auth_timer, ble_npl_time_ms_to_ticks32(1000));
    s_auth_timer_running = rc == 0;
    if (rc != 0) ESP_LOGE(TAG, "authentication timer failed: %d", rc);
    update_pairing_availability();
    if (advertise() && s_auth_timer_running) ota_confirm_boot();
    ESP_LOGI(TAG, "advertising as %s", ble_svc_gap_device_name());
}

static void on_reset(int reason)
{
    ESP_LOGW(TAG, "host reset: %d", reason);
    ble_npl_callout_stop(&s_auth_timer);
    s_auth_timer_running = false;
    if (pairing_window_cancel(&s_pairing_window)) ui_hide_pairing();
    ui_set_pairing_available(false);
}

static void host_task(void *param)
{
    s_host_task = xTaskGetCurrentTaskHandle();
    nimble_port_run();
    nimble_port_freertos_deinit();
}

void ble_init(const ble_callbacks_t *callbacks, const char *name)
{
    s_cb = *callbacks;
    for (int i = 0; i < OC_MAX_CLIENTS; i++) {
        s_clients[i].conn = BLE_CONN_NONE;
    }
    ESP_ERROR_CHECK(nimble_port_init());

    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.sm_io_cap = BLE_HS_IO_DISPLAY_ONLY;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 1;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_store_config_init();
    s_store_write = ble_hs_cfg.store_write_cb;
    ble_hs_cfg.store_write_cb = store_write;
    s_store_delete = ble_hs_cfg.store_delete_cb;
    ble_hs_cfg.store_delete_cb = store_delete;
    ble_npl_event_init(&s_reset_event, reset_event_cb, NULL);
    ble_npl_event_init(&s_name_event, name_event_cb, NULL);
    ble_npl_event_init(&s_notify_event, notify_event_cb, NULL);
    ble_npl_event_init(&s_pair_new_event, pair_new_event_cb, NULL);
    ble_npl_event_init(&s_pair_cancel_event, pair_cancel_event_cb, NULL);
    ble_npl_callout_init(&s_auth_timer, nimble_port_get_dflt_eventq(), auth_timer_cb, NULL);

    ble_svc_gap_init();
    ble_svc_gatt_init();
    ESP_ERROR_CHECK(ble_gatts_count_cfg(s_services));
    ESP_ERROR_CHECK(ble_gatts_add_svcs(s_services));
    snprintf(s_pending_name, sizeof(s_pending_name), name[0] ? OC_DEVICE_NAME " - %s" : OC_DEVICE_NAME, name);
    ESP_ERROR_CHECK(ble_svc_gap_device_name_set(s_pending_name));
    ble_att_set_preferred_mtu(517);

    nimble_port_freertos_init(host_task);
}
