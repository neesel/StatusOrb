#include "audio_analysis.h"

#include <math.h>
#include <string.h>

#define PI 3.14159265358979323846f
#define NOISE_FLOOR 0.001f

static float smooth(float previous, float next)
{
    return previous + (next - previous) * (next > previous ? 0.65f : 0.18f);
}

void audio_analysis_init(audio_analysis_t *a)
{
    memset(a, 0, sizeof(*a));
    a->peak = 0.02f;
    for (int i = 0; i < AUDIO_SAMPLES; i++)
        a->window[i] = 0.5f - 0.5f * cosf(2 * PI * i / (AUDIO_SAMPLES - 1));
    for (int i = 0; i < AUDIO_SAMPLES / 2; i++) {
        a->cosines[i] = cosf(-2 * PI * i / AUDIO_SAMPLES);
        a->sines[i] = sinf(-2 * PI * i / AUDIO_SAMPLES);
    }
    for (int i = 0; i <= AUDIO_BANDS; i++) {
        int bin = (int)lroundf(80.0f * powf(7500.0f / 80.0f, (float)i / AUDIO_BANDS) *
                              AUDIO_SAMPLES / AUDIO_SAMPLE_RATE);
        if (i && bin <= a->edges[i - 1]) bin = a->edges[i - 1] + 1;
        a->edges[i] = (uint16_t)bin;
    }
}

void audio_analysis_process(audio_analysis_t *a, const int16_t samples[AUDIO_SAMPLES])
{
    float mean = 0;
    for (int i = 0; i < AUDIO_SAMPLES; i++) mean += samples[i] / 32768.0f;
    mean /= AUDIO_SAMPLES;
    float energy = 0;
    for (int i = 0; i < AUDIO_SAMPLES; i++) {
        const float sample = samples[i] / 32768.0f - mean;
        energy += sample * sample;
        a->real[i] = sample * a->window[i];
        a->imag[i] = 0;
    }

    for (unsigned i = 1, j = 0; i < AUDIO_SAMPLES; i++) {
        unsigned bit = AUDIO_SAMPLES >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            const float tmp = a->real[i];
            a->real[i] = a->real[j];
            a->real[j] = tmp;
        }
    }
    for (int length = 2; length <= AUDIO_SAMPLES; length *= 2) {
        const int half = length / 2, step = AUDIO_SAMPLES / length;
        for (int start = 0; start < AUDIO_SAMPLES; start += length) {
            for (int j = 0; j < half; j++) {
                const int even = start + j, odd = even + half, k = j * step;
                const float re = a->real[odd] * a->cosines[k] - a->imag[odd] * a->sines[k];
                const float im = a->real[odd] * a->sines[k] + a->imag[odd] * a->cosines[k];
                a->real[odd] = a->real[even] - re;
                a->imag[odd] = a->imag[even] - im;
                a->real[even] += re;
                a->imag[even] += im;
            }
        }
    }

    const float rms = sqrtf(energy / AUDIO_SAMPLES);
    float magnitudes[AUDIO_BANDS];
    float peak = 0;
    for (int band = 0; band < AUDIO_BANDS; band++) {
        float magnitude = 0;
        for (int bin = a->edges[band]; bin < a->edges[band + 1]; bin++) {
            const float value = hypotf(a->real[bin], a->imag[bin]) * 4 / AUDIO_SAMPLES;
            if (value > magnitude) magnitude = value;
        }
        magnitudes[band] = magnitude;
        if (magnitude > peak) peak = magnitude;
    }
    a->peak = fmaxf(0.02f, fmaxf(peak, a->peak * 0.99f));
    for (int band = 0; band < AUDIO_BANDS; band++) {
        const float normalized = rms < NOISE_FLOOR ? 0 :
            sqrtf(fminf(1, fmaxf(0, magnitudes[band] - NOISE_FLOOR) / a->peak));
        a->frame.bands[band] = smooth(a->frame.bands[band], normalized);
    }
    a->frame.level = smooth(a->frame.level, rms < NOISE_FLOOR ? 0 : fminf(1, rms / a->peak));
}
