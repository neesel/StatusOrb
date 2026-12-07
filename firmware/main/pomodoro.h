#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum { POMO_FOCUS, POMO_SHORT_BREAK, POMO_LONG_BREAK } pomo_phase_t;
typedef struct {
    uint16_t minutes[3];
    pomo_phase_t phase;
    uint8_t round;
} pomo_cycle_t;

void pomo_cycle_init(pomo_cycle_t *cycle, uint16_t focus, uint16_t short_break, uint16_t long_break);
void pomo_cycle_advance(pomo_cycle_t *cycle);
bool pomo_minutes_valid(uint16_t minutes);
const char *pomo_phase_name(pomo_phase_t phase);
