#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <time.h>

bool schedule_init_timezone(void);
time_t schedule_next(time_t now);
bool schedule_payload(time_t now, char *out, size_t capacity);
