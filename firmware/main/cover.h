#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

/*
 * Decodes a baseline JPEG into `out` (OC_SCREEN_SIZE x OC_SCREEN_SIZE, native RGB565 as LVGL expects),
 * centring it if it is smaller than the screen, then darkens the lower part so text stays readable.
 */
esp_err_t cover_decode(const uint8_t *jpeg, size_t len, uint16_t *out);
