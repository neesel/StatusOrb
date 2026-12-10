#include <assert.h>
#include <stdio.h>

#include "pairing_window.h"

int main(void)
{
    pairing_window_t window = {0};
    uint32_t passkey = 42;
    assert(pairing_slots_available(0, 0));
    assert(pairing_slots_available(3, 1));
    assert(!pairing_slots_available(4, 1));
    assert(!pairing_slots_available(8, 0));
    assert(!pairing_slots_available(3, 2));
    assert(!pairing_slots_available(-1, 0));
    assert(!pairing_window_take(&window, 1, &passkey));
    assert(!pairing_window_allows_repeat(&window, 1, true, true));
    assert(!pairing_window_cancel(&window));

    pairing_window_open(&window, 123456, 100);
    assert(pairing_window_allows_repeat(&window, 99, true, true));
    assert(!pairing_window_allows_repeat(&window, 99, false, true));
    assert(!pairing_window_allows_repeat(&window, 99, true, false));
    assert(!pairing_window_allows_repeat(&window, 100, true, true));
    assert(!pairing_window_expire(&window, 99));
    assert(pairing_window_take(&window, 99, &passkey));
    assert(passkey == 123456);
    assert(!pairing_window_take(&window, 99, &passkey));
    assert(!pairing_window_allows_repeat(&window, 99, true, true));

    pairing_window_open(&window, 0, 100);
    assert(pairing_window_take(&window, 99, &passkey));
    assert(passkey == 0);

    pairing_window_open(&window, 999999, 100);
    assert(!pairing_window_take(&window, 100, &passkey));
    assert(!pairing_window_expire(&window, 100));
    pairing_window_open(&window, 123456, 100);
    assert(pairing_window_expire(&window, 100));
    assert(!pairing_window_take(&window, 100, &passkey));

    pairing_window_open(&window, 123456, 100);
    assert(pairing_window_cancel(&window));
    assert(!pairing_window_allows_repeat(&window, 99, true, true));
    assert(!pairing_window_take(&window, 99, &passkey));
    puts("Pairing window tests passed");
    return 0;
}
