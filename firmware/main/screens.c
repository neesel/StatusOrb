#include "ui.h"

#include <string.h>

static const char *const names[UI_SCREEN_COUNT] = {
    "color", "music", "pomo", "clock", "orbit", "radial",
};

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
