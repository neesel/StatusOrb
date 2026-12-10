#pragma once

#include <stdint.h>

#define AUDIO_SAMPLE_RATE 16000
#define AUDIO_SAMPLES 512
#define AUDIO_BANDS 24

typedef struct {
    float bands[AUDIO_BANDS];
    float level;
} audio_frame_t;

typedef struct {
    float window[AUDIO_SAMPLES];
    float real[AUDIO_SAMPLES];
    float imag[AUDIO_SAMPLES];
    float cosines[AUDIO_SAMPLES / 2];
    float sines[AUDIO_SAMPLES / 2];
    uint16_t edges[AUDIO_BANDS + 1];
    float peak;
    audio_frame_t frame;
} audio_analysis_t;

void audio_analysis_init(audio_analysis_t *analysis);
void audio_analysis_process(audio_analysis_t *analysis, const int16_t samples[AUDIO_SAMPLES]);
