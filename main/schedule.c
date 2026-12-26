#include "schedule.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool schedule_init_timezone(void)
{
    if (setenv("TZ", "CET-1CEST,M3.5.0,M10.5.0/3", 1) != 0) {
        return false;
    }
    tzset();
    return true;
}

static time_t local_slot(int year, int month, int day, int hour, int minute,
                         int isdst)
{
    struct tm tm = {
        .tm_year = year, .tm_mon = month, .tm_mday = day,
        .tm_hour = hour, .tm_min = minute, .tm_isdst = isdst,
    };
    return mktime(&tm);
}

time_t schedule_next(time_t now)
{
    struct tm today;
    if (!localtime_r(&now, &today)) {
        return (time_t)-1;
    }

    time_t best = (time_t)-1;
    for (int offset = 0; offset <= 2; ++offset) {
        time_t noon = local_slot(today.tm_year, today.tm_mon,
                                 today.tm_mday + offset, 12, 0, -1);
        struct tm date;
        if (noon == (time_t)-1 || !localtime_r(&noon, &date)) {
            return (time_t)-1;
        }
        bool transition = (date.tm_mon == 2 || date.tm_mon == 9) &&
                          date.tm_wday == 0 && date.tm_mday >= 25;
        time_t slots[2];
        size_t count = 1;
        slots[0] = local_slot(date.tm_year, date.tm_mon, date.tm_mday,
                              transition ? 1 : 3, transition ? 45 : 15, -1);
        if (transition) {
            /* Fall's second 02:00 is standard time; spring starts at 03:00. */
            slots[count++] = local_slot(date.tm_year, date.tm_mon, date.tm_mday,
                                        date.tm_mon == 2 ? 3 : 2, 0,
                                        date.tm_mon == 2 ? 1 : 0);
        }
        for (size_t i = 0; i < count; ++i) {
            if (slots[i] != (time_t)-1 && slots[i] > now &&
                (best == (time_t)-1 || slots[i] < best)) {
                best = slots[i];
            }
        }
    }
    return best;
}

bool schedule_payload(time_t now, char *out, size_t capacity)
{
    struct tm tm;
    if (!out || !localtime_r(&now, &tm) ||
        tm.tm_year + 1900 < 2024 || tm.tm_year + 1900 > 9999 ||
        tm.tm_wday < 0 || tm.tm_wday > 6 ||
        tm.tm_mon < 0 || tm.tm_mon > 11 || tm.tm_mday < 1 ||
        tm.tm_mday > 31 || tm.tm_hour < 0 || tm.tm_hour > 23 ||
        tm.tm_min < 0 || tm.tm_min > 59 || tm.tm_sec < 0 || tm.tm_sec > 59) {
        return false;
    }
    int n = snprintf(out, capacity, "#;%d,%d,%02d,%02d,%02d,%02d,%02d;$",
                     tm.tm_wday == 0 ? 7 : tm.tm_wday,
                     tm.tm_year + 1900, tm.tm_mon + 1,
                     tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
    if (n < 0 || (size_t)n >= capacity) {
        if (capacity) {
            out[0] = '\0';
        }
        return false;
    }
    return true;
}
