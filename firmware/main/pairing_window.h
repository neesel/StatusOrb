#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t passkey;
    int64_t deadline_us;
} pairing_window_t;

bool pairing_slots_available(int bonds, int connections);
void pairing_window_open(pairing_window_t *window, uint32_t passkey, int64_t deadline_us);
bool pairing_window_cancel(pairing_window_t *window);
bool pairing_window_expire(pairing_window_t *window, int64_t now_us);
bool pairing_window_take(pairing_window_t *window, int64_t now_us, uint32_t *passkey);
bool pairing_window_allows_repeat(const pairing_window_t *window, int64_t now_us,
                                  bool authenticated, bool bonding);
