#include "cover.h"

#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "jpeg_decoder.h"
#include "protocol.h"

static const char *TAG = "cover";

#define N OC_SCREEN_SIZE

/* Brightness per row in 1/256 steps: slightly dimmed on top, fading to dark behind the text block. */
static uint16_t row_factor(int y)
{
    const int top = N * 30 / 100;
    const int bottom = N * 62 / 100;
    const int hi = 215;
    const int lo = 80;
    if (y <= top) {
        return hi;
    }
    if (y >= bottom) {
        return lo;
    }
    return hi - (hi - lo) * (y - top) / (bottom - top);
}

static void darken(uint16_t *px)
{
    for (int y = 0; y < N; y++) {
        const uint32_t f = row_factor(y);
        uint16_t *row = px + y * N;
        for (int x = 0; x < N; x++) {
            const uint16_t c = row[x];
            const uint32_t r = (((c >> 11) & 0x1F) * f) >> 8;
            const uint32_t g = (((c >> 5) & 0x3F) * f) >> 8;
            const uint32_t b = ((c & 0x1F) * f) >> 8;
            row[x] = (uint16_t)((r << 11) | (g << 5) | b);
        }
    }
}

esp_err_t cover_decode(const uint8_t *jpeg, size_t len, uint16_t *out)
{
    esp_jpeg_image_cfg_t cfg = {
        .indata = (uint8_t *)jpeg,
        .indata_size = len,
        .out_format = JPEG_IMAGE_FORMAT_RGB565,
        .out_scale = JPEG_IMAGE_SCALE_0,
        .flags.swap_color_bytes = 0,
    };
    esp_jpeg_image_output_t info;
    esp_err_t err;
    for (cfg.out_scale = JPEG_IMAGE_SCALE_0; cfg.out_scale <= JPEG_IMAGE_SCALE_1_8; cfg.out_scale++) {
        err = esp_jpeg_get_image_info(&cfg, &info);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "not a decodable JPEG (%s)", esp_err_to_name(err));
            return err;
        }
        if (info.width <= N && info.height <= N) {
            break;
        }
    }
    if (info.width > N || info.height > N) {
        ESP_LOGW(TAG, "cover %ux%u larger than %dx%d", info.width, info.height, N, N);
        return ESP_ERR_INVALID_SIZE;
    }

    const bool exact = info.width == N && info.height == N;
    uint16_t *dst = out;
    if (!exact) {
        dst = heap_caps_malloc(info.output_len, MALLOC_CAP_SPIRAM);
        if (!dst) {
            return ESP_ERR_NO_MEM;
        }
    }
    cfg.outbuf = (uint8_t *)dst;
    cfg.outbuf_size = info.output_len;
    err = esp_jpeg_decode(&cfg, &info);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "decode failed (%s)", esp_err_to_name(err));
        if (!exact) {
            free(dst);
        }
        return err;
    }

    if (!exact) {
        memset(out, 0, N * N * sizeof(uint16_t));
        const int ox = (N - info.width) / 2;
        const int oy = (N - info.height) / 2;
        for (int y = 0; y < info.height; y++) {
            memcpy(out + (oy + y) * N + ox, dst + y * info.width, info.width * sizeof(uint16_t));
        }
        free(dst);
    }

    darken(out);
    return ESP_OK;
}
