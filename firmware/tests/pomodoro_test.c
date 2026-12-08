#include <assert.h>
#include <stdio.h>

#include "pomodoro.h"

int main(void)
{
    pomo_cycle_t cycle;
    pomo_cycle_init(&cycle, 25, 5, 15);
    for (int repeat = 0; repeat < 2; repeat++) {
        for (int round = 1; round <= 4; round++) {
            assert(cycle.phase == POMO_FOCUS && cycle.round == round);
            assert(cycle.minutes[cycle.phase] == 25);
            assert(!pomo_cycle_advance(&cycle));
            assert(cycle.round == round);
            assert(cycle.phase == (round == 4 ? POMO_LONG_BREAK : POMO_SHORT_BREAK));
            assert(cycle.minutes[cycle.phase] == (round == 4 ? 15 : 5));
            assert(pomo_cycle_advance(&cycle) == (round == 4));
        }
    }
    assert(cycle.phase == POMO_FOCUS && cycle.round == 1);
    pomo_cycle_init(&cycle, 40, 7, 20);
    pomo_cycle_advance(&cycle);
    assert(cycle.minutes[cycle.phase] == 7);
    assert(!pomo_minutes_valid(0));
    assert(pomo_minutes_valid(1));
    assert(pomo_minutes_valid(180));
    assert(!pomo_minutes_valid(181));
    assert(pomo_color(POMO_FOCUS, true) == POMO_COLOR_RED);
    assert(pomo_color(POMO_SHORT_BREAK, true) == POMO_COLOR_GREEN);
    assert(pomo_color(POMO_LONG_BREAK, true) == POMO_COLOR_GREEN);
    assert(pomo_color(POMO_FOCUS, false) == POMO_COLOR_NONE);
    assert(pomo_color(POMO_SHORT_BREAK, false) == POMO_COLOR_NONE);
    assert(pomo_color(POMO_LONG_BREAK, false) == POMO_COLOR_NONE);
    puts("Pomodoro cycle tests passed");
    return 0;
}
