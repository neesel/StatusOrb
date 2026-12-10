#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "audio_analysis.h"
#include "ui.h"

static audio_analysis_t analysis;
static int16_t samples[AUDIO_SAMPLES];

static void tone(int bin)
{
    for (int i = 0; i < AUDIO_SAMPLES; i++)
        samples[i] = (int16_t)(12000 * sin(2 * 3.141592653589793 * bin * i / AUDIO_SAMPLES));
}

static void check_range(void)
{
    assert(isfinite(analysis.frame.level));
    assert(analysis.frame.level >= 0 && analysis.frame.level <= 1);
    for (int i = 0; i < AUDIO_BANDS; i++) {
        assert(isfinite(analysis.frame.bands[i]));
        assert(analysis.frame.bands[i] >= 0 && analysis.frame.bands[i] <= 1);
    }
}

int main(void)
{
    audio_analysis_init(&analysis);
    audio_analysis_process(&analysis, samples);
    assert(analysis.frame.level == 0);
    for (int i = 0; i < AUDIO_BANDS; i++) assert(analysis.frame.bands[i] == 0);

    for (int i = 0; i < AUDIO_SAMPLES; i++) samples[i] = 16000;
    audio_analysis_process(&analysis, samples);
    assert(analysis.frame.level == 0);
    for (int i = 0; i < AUDIO_BANDS; i++) assert(analysis.frame.bands[i] == 0);

    for (int bin = 4; bin < 230; bin *= 2) {
        audio_analysis_init(&analysis);
        tone(bin);
        for (int i = 0; i < 10; i++) audio_analysis_process(&analysis, samples);
        int strongest = 0;
        for (int i = 1; i < AUDIO_BANDS; i++)
            if (analysis.frame.bands[i] > analysis.frame.bands[strongest]) strongest = i;
        assert(bin >= analysis.edges[strongest] && bin < analysis.edges[strongest + 1]);
        assert(analysis.frame.bands[strongest] > 0.9f);
        check_range();
    }
    memset(samples, 0, sizeof(samples));
    for (int i = 0; i < 60; i++) audio_analysis_process(&analysis, samples);
    assert(analysis.frame.level < 0.001f);
    for (int i = 0; i < AUDIO_BANDS; i++) assert(analysis.frame.bands[i] < 0.001f);

    for (int i = 0; i < AUDIO_SAMPLES; i++) samples[i] = i % 2 ? INT16_MAX : INT16_MIN;
    audio_analysis_process(&analysis, samples);
    check_range();

    ui_screen_t screen = UI_SCREEN_MUSIC;
    assert(ui_screen_parse("orbit", &screen) && screen == UI_SCREEN_ORBIT);
    assert(ui_screen_parse("radial", &screen) && screen == UI_SCREEN_RADIAL);
    assert(!ui_screen_parse("waves", &screen) && screen == UI_SCREEN_RADIAL);
    assert(!ui_screen_parse("unknown", &screen) && screen == UI_SCREEN_RADIAL);
    assert(!ui_screen_parse(NULL, &screen));
    assert(strcmp(ui_screen_name(UI_SCREEN_POMO), "pomo") == 0);
    assert(ui_screen_from_stored(5) == UI_SCREEN_RADIAL);
    assert(ui_screen_from_stored(6) == UI_SCREEN_RADIAL);
    assert(ui_screen_from_stored(7) == UI_SCREEN_MUSIC);
    const ui_screen_t order[] = {
        UI_SCREEN_COLOR, UI_SCREEN_CLOCK, UI_SCREEN_POMO, UI_SCREEN_MUSIC, UI_SCREEN_ORBIT, UI_SCREEN_RADIAL,
    };
    for (int i = 0; i < UI_SCREEN_COUNT; i++) {
        ui_screen_t next;
        assert(ui_screen_step(order[i], true, true, &next) && next == order[(i + 1) % UI_SCREEN_COUNT]);
        assert(ui_screen_step(order[i], false, true, &next) &&
               next == order[(i + UI_SCREEN_COUNT - 1) % UI_SCREEN_COUNT]);
    }
    ui_screen_t next;
    assert(ui_screen_step(UI_SCREEN_CLOCK, true, false, &next) && next == UI_SCREEN_MUSIC);
    assert(ui_screen_step(UI_SCREEN_MUSIC, false, false, &next) && next == UI_SCREEN_CLOCK);
    assert(!ui_screen_step(UI_SCREEN_COUNT, true, true, &next));
    puts("Audio analysis and face selection tests passed");
    return 0;
}
