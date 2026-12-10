#include "pairing_window.h"

#include "protocol.h"

bool pairing_slots_available(int bonds, int connections)
{
    return bonds >= 0 && bonds < OC_MAX_BONDS && connections >= 0 && connections < OC_MAX_CLIENTS;
}

void pairing_window_open(pairing_window_t *window, uint32_t passkey, int64_t deadline_us)
{
    window->passkey = passkey;
    window->deadline_us = deadline_us;
}

bool pairing_window_cancel(pairing_window_t *window)
{
    const bool active = window->deadline_us != 0;
    window->passkey = 0;
    window->deadline_us = 0;
    return active;
}

bool pairing_window_expire(pairing_window_t *window, int64_t now_us)
{
    return window->deadline_us != 0 && now_us >= window->deadline_us && pairing_window_cancel(window);
}

bool pairing_window_take(pairing_window_t *window, int64_t now_us, uint32_t *passkey)
{
    if (!window->deadline_us || pairing_window_expire(window, now_us)) return false;
    *passkey = window->passkey;
    pairing_window_cancel(window);
    return true;
}

bool pairing_window_allows_repeat(const pairing_window_t *window, int64_t now_us,
                                  bool authenticated, bool bonding)
{
    return window->deadline_us != 0 && now_us < window->deadline_us && authenticated && bonding;
}
