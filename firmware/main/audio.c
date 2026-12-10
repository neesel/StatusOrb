#include "audio.h"

#include <string.h>

#include "bsp/esp32_s3_touch_amoled_1_32.h"
#include "esp_codec_dev.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "audio";
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static bool s_active;
static bool s_available;
static audio_status_t s_status;
static audio_frame_t s_frame;
static audio_analysis_t s_analysis;
static int16_t s_samples[AUDIO_SAMPLES];

static void publish(audio_status_t status, const audio_frame_t *frame)
{
    taskENTER_CRITICAL(&s_lock);
    s_status = status;
    if (frame) s_frame = *frame;
    else memset(&s_frame, 0, sizeof(s_frame));
    taskEXIT_CRITICAL(&s_lock);
}

static bool active(void)
{
    taskENTER_CRITICAL(&s_lock);
    const bool value = s_active;
    taskEXIT_CRITICAL(&s_lock);
    return value;
}

static void audio_task(void *arg)
{
    esp_codec_dev_handle_t microphone = NULL;
    bool opened = false, failed = false;
    for (;;) {
        if (!active() || failed) {
            if (opened) {
                const int rc = esp_codec_dev_close(microphone);
                if (rc != ESP_CODEC_DEV_OK) {
                    ESP_LOGE(TAG, "could not close microphone: %d", rc);
                    publish(AUDIO_FAILED, NULL);
                    vTaskDelay(pdMS_TO_TICKS(100));
                    continue;
                }
                opened = false;
                memset(s_samples, 0, sizeof(s_samples));
            }
            if (!active()) {
                failed = false;
                publish(AUDIO_OFF, NULL);
            }
            vTaskDelay(pdMS_TO_TICKS(40));
            continue;
        }
        if (!opened) {
            publish(AUDIO_STARTING, NULL);
            if (!microphone) microphone = bsp_audio_codec_microphone_init();
            esp_codec_dev_sample_info_t format = {
                .sample_rate = AUDIO_SAMPLE_RATE, .channel = 1, .bits_per_sample = 16,
            };
            int rc = microphone ? esp_codec_dev_open(microphone, &format) : ESP_CODEC_DEV_NO_MEM;
            if (rc == ESP_CODEC_DEV_OK) {
                opened = true;
                rc = esp_codec_dev_set_in_gain(microphone, 24.0f);
            }
            if (rc != ESP_CODEC_DEV_OK) {
                ESP_LOGE(TAG, "microphone initialization failed: %d", rc);
                failed = true;
                publish(AUDIO_FAILED, NULL);
                continue;
            }
            audio_analysis_init(&s_analysis);
        }
        const int rc = esp_codec_dev_read(microphone, s_samples, sizeof(s_samples));
        if (rc != ESP_CODEC_DEV_OK) {
            ESP_LOGE(TAG, "microphone capture failed: %d", rc);
            failed = true;
            publish(AUDIO_FAILED, NULL);
            continue;
        }
        if (!active()) continue;
        audio_analysis_process(&s_analysis, s_samples);
        publish(AUDIO_RUNNING, &s_analysis.frame);
    }
}

esp_err_t audio_init(void)
{
    s_available = xTaskCreate(audio_task, "audio", 6144, NULL, 3, NULL) == pdPASS;
    if (!s_available) {
        ESP_LOGE(TAG, "could not create microphone task");
        publish(AUDIO_FAILED, NULL);
    }
    return s_available ? ESP_OK : ESP_ERR_NO_MEM;
}

void audio_set_active(bool enabled)
{
    taskENTER_CRITICAL(&s_lock);
    if (s_active != enabled) {
        s_active = enabled;
        memset(&s_frame, 0, sizeof(s_frame));
        s_status = s_available ? (enabled ? AUDIO_STARTING : AUDIO_OFF) : AUDIO_FAILED;
    }
    taskEXIT_CRITICAL(&s_lock);
}

audio_status_t audio_snapshot(audio_frame_t *frame)
{
    taskENTER_CRITICAL(&s_lock);
    *frame = s_frame;
    const audio_status_t status = s_status;
    taskEXIT_CRITICAL(&s_lock);
    return status;
}
