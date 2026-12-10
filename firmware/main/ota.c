#include "ota.h"

#include <stdio.h>
#include <string.h>

#include "ble.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "ota_version.h"
#include "ui.h"

#define FRAME_MAX 512
#define HEADER_SIZE 9

typedef struct {
    uint16_t conn;
    uint32_t generation;
    size_t size;
    uint8_t frame[FRAME_MAX];
} request_t;

static QueueHandle_t s_queue;
static const char *TAG = "ota";

static uint32_t read_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void reply(const request_t *request, uint32_t id, const char *state, size_t received, const char *error)
{
    if (ble_client_generation(request->conn) != request->generation) return;
    char msg[160];
    snprintf(msg, sizeof(msg), "{\"type\":\"ota\",\"id\":%lu,\"state\":\"%s\",\"received\":%u,\"error\":\"%s\"}",
             (unsigned long)id, state, (unsigned)received, error ? error : "");
    ble_notify_conn(request->conn, msg);
}

static void worker(void *arg)
{
    request_t request;
    esp_ota_handle_t handle = 0;
    const esp_partition_t *partition = NULL;
    uint16_t owner = BLE_CONN_NONE;
    uint32_t generation = 0, id = 0;
    size_t total = 0, received = 0;
    int shown_percent = -1;
    int64_t deadline = 0;
    for (;;) {
        const bool got = xQueueReceive(s_queue, &request, pdMS_TO_TICKS(1000)) == pdTRUE;
        if (handle && (esp_timer_get_time() >= deadline || ble_client_generation(owner) != generation)) {
            ESP_LOGW(TAG, "transfer interrupted; keeping current firmware");
            esp_ota_abort(handle);
            handle = 0;
            ui_show_ota(-1);
        }
        if (!got || ble_client_generation(request.conn) != request.generation) continue;
        const uint8_t op = request.frame[0];
        const uint32_t request_id = read_u32(request.frame + 1);
        const uint32_t value = read_u32(request.frame + 5);
        const size_t data_size = request.size - HEADER_SIZE;
        if (op == 1) {
            if (handle) {
                reply(&request, request_id, "error", 0, "busy");
                continue;
            }
            partition = esp_ota_get_next_update_partition(NULL);
            if (data_size || !partition || value < 1024 || value > partition->size) {
                reply(&request, request_id, "error", 0, "size");
                continue;
            }
            esp_err_t err = esp_ota_begin(partition, OTA_WITH_SEQUENTIAL_WRITES, &handle);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "begin failed: %s", esp_err_to_name(err));
                handle = 0;
                reply(&request, request_id, "error", 0, "begin");
                continue;
            }
            owner = request.conn;
            generation = request.generation;
            id = request_id;
            total = value;
            received = 0;
            shown_percent = 0;
            deadline = esp_timer_get_time() + 30000000LL;
            ui_show_ota(0);
            reply(&request, id, "ready", 0, NULL);
            continue;
        }
        if (!handle || owner != request.conn || generation != request.generation || id != request_id) {
            reply(&request, request_id, "error", 0, "session");
            continue;
        }
        deadline = esp_timer_get_time() + 30000000LL;
        const char *error = NULL;
        if (op == 2 && data_size && value == received && data_size <= total - received) {
            esp_err_t err = esp_ota_write(handle, request.frame + HEADER_SIZE, data_size);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "write failed: %s", esp_err_to_name(err));
                error = "write";
            } else {
                received += data_size;
                int percent = (int)(received * 100 / total);
                if (percent != shown_percent) {
                    shown_percent = percent;
                    ui_show_ota(percent);
                }
                reply(&request, id, "data", received, NULL);
                continue;
            }
        } else if (op == 3 && !data_size && value == total && received == total) {
            esp_err_t err = esp_ota_end(handle);
            handle = 0;
            esp_app_desc_t candidate;
            const esp_app_desc_t *running = esp_app_get_description();
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "image/signature verification failed: %s", esp_err_to_name(err));
                error = "signature";
            } else if (esp_ota_get_partition_description(partition, &candidate) != ESP_OK ||
                       memchr(candidate.version, 0, sizeof(candidate.version)) == NULL ||
                       memchr(candidate.project_name, 0, sizeof(candidate.project_name)) == NULL ||
                       strcmp(candidate.project_name, running->project_name) != 0 ||
                       !ota_version_newer(candidate.version, running->version)) {
                error = "version_or_model";
            } else if (esp_ota_set_boot_partition(partition) != ESP_OK) {
                error = "boot_partition";
            } else {
                reply(&request, id, "verified", received, NULL);
                ESP_LOGI(TAG, "signed update verified; restarting");
                vTaskDelay(pdMS_TO_TICKS(1500));
                esp_restart();
            }
        } else {
            error = op == 4 ? "cancelled" : "offset_or_size";
        }
        ESP_LOGW(TAG, "update rejected: %s", error);
        if (handle) esp_ota_abort(handle);
        handle = 0;
        ui_show_ota(-1);
        reply(&request, request_id, "error", received, error);
    }
}

void ota_init(void)
{
    s_queue = xQueueCreate(4, sizeof(request_t));
    ESP_ERROR_CHECK(s_queue ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(xTaskCreate(worker, "ota", 6144, NULL, 4, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
}

bool ota_enqueue(uint16_t conn, uint32_t generation, const uint8_t *frame, size_t size)
{
    if (generation == 0 || size < HEADER_SIZE || size > FRAME_MAX || read_u32(frame + 1) == 0) return false;
    request_t request = {.conn = conn, .generation = generation, .size = size};
    memcpy(request.frame, frame, size);
    return xQueueSend(s_queue, &request, 0) == pdTRUE;
}

void ota_confirm_boot(void)
{
    esp_ota_img_states_t state;
    if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK &&
        state == ESP_OTA_IMG_PENDING_VERIFY) {
        ESP_ERROR_CHECK(esp_ota_mark_app_valid_cancel_rollback());
        ESP_LOGI(TAG, "startup and BLE ready; update confirmed");
    }
}
