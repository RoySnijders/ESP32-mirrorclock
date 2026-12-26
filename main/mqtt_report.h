#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

typedef struct {
    bool wifi_rssi_valid;
    int8_t wifi_rssi_dbm;
    const int8_t *ble_rssi_dbm;
    size_t ble_rssi_count;
    bool temperature_valid;
    uint8_t temperature_fahrenheit;
    bool clock_updated;
    time_t sync_epoch;
} mqtt_report_t;

bool mqtt_publish_report(const mqtt_report_t *report, int64_t deadline_us);
