#pragma once

#include <stdbool.h>
#include <stdint.h>

#define MIRROR_BLE_MAX_ATTEMPTS 3

typedef struct {
    uint32_t attempts;
    uint8_t rssi_count;
    int8_t rssi_dbm[MIRROR_BLE_MAX_ATTEMPTS];
} ble_sync_result_t;

bool mirror_ble_sync(int64_t deadline_us, ble_sync_result_t *result);
