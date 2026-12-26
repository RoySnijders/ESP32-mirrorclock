#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#include "ble_client.h"

bool sync_network_time(int64_t deadline_us);
bool publish_ble_report(int64_t deadline_us, const ble_sync_result_t *ble,
                        bool clock_updated, time_t sync_epoch);
