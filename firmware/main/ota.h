#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void ota_init(void);
bool ota_enqueue(uint16_t conn, uint32_t generation, const uint8_t *frame, size_t size);
void ota_confirm_boot(void);
