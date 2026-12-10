#pragma once

#include <stdbool.h>

#include "audio_analysis.h"
#include "esp_err.h"

typedef enum {
    AUDIO_OFF,
    AUDIO_STARTING,
    AUDIO_RUNNING,
    AUDIO_FAILED,
} audio_status_t;

esp_err_t audio_init(void);
void audio_set_active(bool active);
audio_status_t audio_snapshot(audio_frame_t *frame);
