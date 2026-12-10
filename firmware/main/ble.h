#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Connection handle meaning "no client" (same value as NimBLE's BLE_HS_CONN_HANDLE_NONE). */
#define BLE_CONN_NONE 0xFFFF

typedef struct {
    /* All callbacks run in the NimBLE host task: keep them short. */
    /* `clients` is the number of connections left after this event. */
    void (*on_connection)(uint16_t conn, bool connected, int clients);
    void (*on_subscribed)(uint16_t conn);
    /* `json` is NUL-terminated and only valid during the call. */
    void (*on_ctrl)(uint16_t conn, const char *json, size_t len);
    /* Ownership of `jpeg` (heap) passes to the callee, who must free() it. */
    void (*on_image)(uint16_t conn, uint32_t id, uint8_t *jpeg, size_t len);
} ble_callbacks_t;

void ble_init(const ble_callbacks_t *callbacks, const char *name);
void ble_set_name(const char *name);
void ble_reset_pairing(void);
void ble_pair_new_device(void);
void ble_cancel_pair_new_device(void);

/* These functions are called from the NimBLE host task by on_ctrl. */
void ble_set_client_label(uint16_t conn, const char *name);
void ble_forget_other_pairings(uint16_t conn, uint32_t id);
void ble_forget_pairing(uint16_t conn, uint32_t id, const char *key);

/* Prepare to receive `size` bytes from `conn` on the IMAGE characteristic. Drops any transfer in progress. */
bool ble_image_expect(uint16_t conn, uint32_t id, size_t size);

/* Sends a NUL-terminated string as an EVENT notification to every subscribed client. */
void ble_notify(const char *msg);
/* Same, to one client only. No-op when it isn't connected or subscribed. */
void ble_notify_conn(uint16_t conn, const char *msg);

/* ATT MTU of a connection (23 when unknown). */
uint16_t ble_mtu(uint16_t conn);
uint32_t ble_client_generation(uint16_t conn);
