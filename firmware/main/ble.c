#include "ble.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "protocol.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

static const char *TAG = "ble";

_Static_assert(OC_MAX_CLIENTS <= CONFIG_BT_NIMBLE_MAX_CONNECTIONS, "raise CONFIG_BT_NIMBLE_MAX_CONNECTIONS");

static const ble_uuid128_t s_svc_uuid = OC_SVC_UUID;
static const ble_uuid128_t s_ctrl_uuid = OC_CTRL_UUID;
static const ble_uuid128_t s_image_uuid = OC_IMAGE_UUID;
static const ble_uuid128_t s_event_uuid = OC_EVENT_UUID;

static ble_callbacks_t s_cb;
static uint8_t s_own_addr_type;
static uint16_t s_event_handle;

/* Written by the host task, read by any task under s_lock. */
static struct {
    uint16_t conn;
    bool subscribed;
} s_clients[OC_MAX_CLIENTS];
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

/* One image transfer at a time (from `conn`); only touched from the NimBLE host task. */
static struct {
    uint16_t conn;
    uint8_t *buf;
    size_t size;
    size_t received;
    size_t acked;
    uint32_t id;
} s_img = {.conn = BLE_CONN_NONE};

static void advertise(void);

static int client_index(uint16_t conn)
{
    for (int i = 0; i < OC_MAX_CLIENTS; i++) {
        if (s_clients[i].conn == conn) {
            return i;
        }
    }
    return -1;
}

static int client_count(void)
{
    int n = 0;
    for (int i = 0; i < OC_MAX_CLIENTS; i++) {
        n += s_clients[i].conn != BLE_CONN_NONE;
    }
    return n;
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
    const ble_uuid_t *uuid = ctxt->chr->uuid;

    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        static const char hello[] = "{}";
        return os_mbuf_append(ctxt->om, hello, sizeof(hello) - 1) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) {
        return BLE_ATT_ERR_UNLIKELY;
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
                    .flags = BLE_GATT_CHR_F_WRITE,
                },
                {
                    .uuid = &s_image_uuid.u,
                    .access_cb = gatt_access,
                    .flags = BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_WRITE,
                },
                {
                    .uuid = &s_event_uuid.u,
                    .access_cb = gatt_access,
                    .flags = BLE_GATT_CHR_F_NOTIFY | BLE_GATT_CHR_F_READ,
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

void ble_notify_conn(uint16_t conn, const char *msg)
{
    bool ok = false;
    taskENTER_CRITICAL(&s_lock);
    const int i = conn == BLE_CONN_NONE ? -1 : client_index(conn);
    ok = i >= 0 && s_clients[i].subscribed;
    taskEXIT_CRITICAL(&s_lock);
    if (ok) {
        notify_one(conn, msg);
    }
}

void ble_notify(const char *msg)
{
    uint16_t targets[OC_MAX_CLIENTS];
    int n = 0;
    taskENTER_CRITICAL(&s_lock);
    for (int i = 0; i < OC_MAX_CLIENTS; i++) {
        if (s_clients[i].conn != BLE_CONN_NONE && s_clients[i].subscribed) {
            targets[n++] = s_clients[i].conn;
        }
    }
    taskEXIT_CRITICAL(&s_lock);
    for (int i = 0; i < n; i++) {
        notify_one(targets[i], msg);
    }
}

uint16_t ble_mtu(uint16_t conn)
{
    const uint16_t mtu = ble_att_mtu(conn);
    return mtu ? mtu : 23;
}

static void set_client(int i, uint16_t conn, bool subscribed)
{
    taskENTER_CRITICAL(&s_lock);
    s_clients[i].conn = conn;
    s_clients[i].subscribed = subscribed;
    taskEXIT_CRITICAL(&s_lock);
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
        set_client(i, conn, false);
        ESP_LOGI(TAG, "client %u connected (%d/%d)", conn, client_count(), OC_MAX_CLIENTS);
        /* Faster transfers: 2M PHY and maximum LL data length (both are best effort). */
        ble_gap_set_prefered_le_phy(conn, BLE_GAP_LE_PHY_2M_MASK, BLE_GAP_LE_PHY_2M_MASK, BLE_GAP_LE_PHY_CODED_ANY);
        ble_gap_set_data_len(conn, 251, 2120);
        if (s_cb.on_connection) {
            s_cb.on_connection(conn, true, client_count());
        }
        advertise(); /* stays connectable for a second client */
        break;
    }

    case BLE_GAP_EVENT_DISCONNECT: {
        const uint16_t conn = event->disconnect.conn.conn_handle;
        const int i = client_index(conn);
        if (i >= 0) {
            set_client(i, BLE_CONN_NONE, false);
        }
        if (s_img.conn == conn) {
            image_reset();
        }
        ESP_LOGI(TAG, "client %u disconnected (reason 0x%x)", conn, event->disconnect.reason);
        if (s_cb.on_connection) {
            s_cb.on_connection(conn, false, client_count());
        }
        advertise();
        break;
    }

    case BLE_GAP_EVENT_SUBSCRIBE:
        if (event->subscribe.attr_handle == s_event_handle) {
            const uint16_t conn = event->subscribe.conn_handle;
            const int i = client_index(conn);
            if (i < 0) {
                break;
            }
            set_client(i, conn, event->subscribe.cur_notify);
            if (event->subscribe.cur_notify && s_cb.on_subscribed) {
                s_cb.on_subscribed(conn);
            }
        }
        break;

    case BLE_GAP_EVENT_MTU: {
        char msg[40];
        ESP_LOGI(TAG, "client %u MTU %d", event->mtu.conn_handle, event->mtu.value);
        snprintf(msg, sizeof(msg), "{\"type\":\"mtu\",\"mtu\":%d}", event->mtu.value);
        ble_notify_conn(event->mtu.conn_handle, msg);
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

static void advertise(void)
{
    if (client_count() >= OC_MAX_CLIENTS || ble_gap_adv_active()) {
        return;
    }
    struct ble_hs_adv_fields fields = {0};
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.uuids128 = (ble_uuid128_t *)&s_svc_uuid;
    fields.num_uuids128 = 1;
    fields.uuids128_is_complete = 1;
    int rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0) {
        ESP_LOGE(TAG, "adv fields: %d", rc);
        return;
    }

    struct ble_hs_adv_fields rsp = {0};
    const char *name = ble_svc_gap_device_name();
    rsp.name = (const uint8_t *)name;
    rsp.name_len = strlen(name);
    rsp.name_is_complete = 1;
    rc = ble_gap_adv_rsp_set_fields(&rsp);
    if (rc != 0) {
        ESP_LOGE(TAG, "scan rsp fields: %d", rc);
        return;
    }

    struct ble_gap_adv_params params = {0};
    params.conn_mode = BLE_GAP_CONN_MODE_UND;
    params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    rc = ble_gap_adv_start(s_own_addr_type, NULL, BLE_HS_FOREVER, &params, gap_event, NULL);
    if (rc != 0 && rc != BLE_HS_EALREADY) {
        ESP_LOGE(TAG, "adv start: %d", rc);
    }
}

static void on_sync(void)
{
    ble_hs_util_ensure_addr(0);
    ble_hs_id_infer_auto(0, &s_own_addr_type);
    advertise();
    ESP_LOGI(TAG, "advertising as %s", OC_DEVICE_NAME);
}

static void on_reset(int reason)
{
    ESP_LOGW(TAG, "host reset: %d", reason);
}

static void host_task(void *param)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

void ble_init(const ble_callbacks_t *callbacks)
{
    s_cb = *callbacks;
    for (int i = 0; i < OC_MAX_CLIENTS; i++) {
        s_clients[i].conn = BLE_CONN_NONE;
    }
    ESP_ERROR_CHECK(nimble_port_init());

    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;

    ble_svc_gap_init();
    ble_svc_gatt_init();
    ESP_ERROR_CHECK(ble_gatts_count_cfg(s_services));
    ESP_ERROR_CHECK(ble_gatts_add_svcs(s_services));
    ble_svc_gap_device_name_set(OC_DEVICE_NAME);
    ble_att_set_preferred_mtu(517);

    nimble_port_freertos_init(host_task);
}
