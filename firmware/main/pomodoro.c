#include "pomodoro.h"

bool pomo_minutes_valid(uint16_t minutes)
{
    return minutes >= 1 && minutes <= 180;
}

void pomo_cycle_init(pomo_cycle_t *cycle, uint16_t focus, uint16_t short_break, uint16_t long_break)
{
    *cycle = (pomo_cycle_t){.minutes = {focus, short_break, long_break}, .round = 1};
}

bool pomo_cycle_advance(pomo_cycle_t *cycle)
{
    const bool completed = cycle->phase == POMO_LONG_BREAK;
    if (cycle->phase == POMO_FOCUS) {
        cycle->phase = cycle->round == 4 ? POMO_LONG_BREAK : POMO_SHORT_BREAK;
    } else {
        cycle->round = cycle->phase == POMO_LONG_BREAK ? 1 : cycle->round + 1;
        cycle->phase = POMO_FOCUS;
    }
    return completed;
}

const char *pomo_phase_name(pomo_phase_t phase)
{
    static const char *const names[] = {"focus", "short_break", "long_break"};
    return names[phase];
}

pomo_color_t pomo_color(pomo_phase_t phase, bool running)
{
    if (!running) return POMO_COLOR_NONE;
    return phase == POMO_FOCUS ? POMO_COLOR_RED : POMO_COLOR_GREEN;
}
