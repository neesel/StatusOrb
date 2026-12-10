#include "ui.h"

#include <string.h>

static const char *const names[UI_SCREEN_COUNT] = {
    "color", "music", "pomo", "clock", "orbit", "radial",
};

static const ui_screen_t swipe_order[UI_SCREEN_COUNT] = {
    UI_SCREEN_COLOR, UI_SCREEN_CLOCK, UI_SCREEN_POMO, UI_SCREEN_MUSIC, UI_SCREEN_ORBIT, UI_SCREEN_RADIAL,
};

bool ui_screen_step(ui_screen_t current, bool forward, bool pomo_enabled, ui_screen_t *next)
{
    int index = 0;
    while (index < UI_SCREEN_COUNT && swipe_order[index] != current) index++;
    if (index == UI_SCREEN_COUNT || !next) return false;
    do {
        index = (index + (forward ? 1 : UI_SCREEN_COUNT - 1)) % UI_SCREEN_COUNT;
    } while (!pomo_enabled && swipe_order[index] == UI_SCREEN_POMO);
    *next = swipe_order[index];
    return true;
}

ui_screen_t ui_screen_from_stored(uint8_t value)
{
    /* The former waves and radial values both restore to radial. */
    if (value == 6) return UI_SCREEN_RADIAL;
    return value < UI_SCREEN_COUNT ? (ui_screen_t)value : UI_SCREEN_MUSIC;
}

const char *ui_screen_name(ui_screen_t screen)
{
    return (unsigned)screen < UI_SCREEN_COUNT ? names[screen] : "music";
}

bool ui_screen_parse(const char *name, ui_screen_t *screen)
{
    if (!name) return false;
    for (int i = 0; i < UI_SCREEN_COUNT; i++) {
        if (strcmp(name, names[i]) == 0) {
            *screen = (ui_screen_t)i;
            return true;
        }
    }
    return false;
}
