#include "ota_version.h"

#include <stdint.h>

static bool parse(const char *text, uint32_t parts[3])
{
    for (int i = 0; i < 3; i++) {
        if (*text < '0' || *text > '9') return false;
        if (*text == '0' && text[1] >= '0' && text[1] <= '9') return false;
        uint32_t value = 0;
        do {
            const uint32_t digit = (uint32_t)(*text++ - '0');
            if (value > (999999 - digit) / 10) return false;
            value = value * 10 + digit;
        } while (*text >= '0' && *text <= '9');
        parts[i] = value;
        if (i < 2 && *text++ != '.') return false;
    }
    return *text == '\0';
}

bool ota_version_newer(const char *candidate, const char *running)
{
    uint32_t next[3], current[3];
    if (!parse(candidate, next) || !parse(running, current)) return false;
    for (int i = 0; i < 3; i++) {
        if (next[i] != current[i]) return next[i] > current[i];
    }
    return false;
}
