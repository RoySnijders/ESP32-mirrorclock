#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "schedule.h"

static time_t instant(int year, int month, int day, int hour, int minute,
                      int second, int isdst)
{
    struct tm tm = {
        .tm_year = year - 1900, .tm_mon = month - 1, .tm_mday = day,
        .tm_hour = hour, .tm_min = minute, .tm_sec = second, .tm_isdst = isdst,
    };
    return mktime(&tm);
}

int main(void)
{
    assert(schedule_init_timezone());
    assert(schedule_next(instant(2026, 3, 28, 4, 0, 0, -1)) ==
           instant(2026, 3, 29, 1, 45, 0, 0));
    assert(schedule_next(instant(2026, 3, 29, 1, 45, 1, 0)) ==
           instant(2026, 3, 29, 3, 0, 0, 1));
    assert(schedule_next(instant(2026, 3, 29, 3, 0, 1, 1)) ==
           instant(2026, 3, 30, 3, 15, 0, 1));
    assert(schedule_next(instant(2026, 10, 25, 1, 45, 1, 1)) ==
           instant(2026, 10, 25, 2, 0, 0, 0));
    assert(schedule_next(instant(2026, 10, 25, 2, 59, 0, 1)) ==
           instant(2026, 10, 25, 2, 0, 0, 0));
    assert(schedule_next(instant(2026, 10, 25, 2, 0, 1, 0)) ==
           instant(2026, 10, 26, 3, 15, 0, 0));
    assert(schedule_next(instant(2028, 2, 29, 4, 0, 0, 0)) ==
           instant(2028, 3, 1, 3, 15, 0, 0));
    assert(schedule_next(instant(2026, 12, 31, 4, 0, 0, 0)) ==
           instant(2027, 1, 1, 3, 15, 0, 0));

    char payload[64];
    assert(schedule_payload(instant(2026, 3, 29, 3, 0, 0, 1), payload, sizeof(payload)));
    assert(strcmp(payload, "#;7,2026,03,29,03,00,00;$") == 0);
    assert(schedule_payload(instant(2026, 3, 30, 4, 5, 6, 1), payload, sizeof(payload)));
    assert(strcmp(payload, "#;1,2026,03,30,04,05,06;$") == 0);
    assert(schedule_payload(instant(2026, 12, 25, 14, 6, 22, 0), payload, sizeof(payload)));
    assert(strcmp(payload, "#;5,2026,12,25,14,06,22;$") == 0);
    assert(schedule_payload(instant(2028, 2, 29, 23, 59, 59, 0), payload, sizeof(payload)));
    assert(strcmp(payload, "#;2,2028,02,29,23,59,59;$") == 0);
    size_t exact = strlen(payload) + 1;
    assert(schedule_payload(instant(2028, 2, 29, 23, 59, 59, 0), payload, exact));
    assert(!schedule_payload(instant(2028, 2, 29, 23, 59, 59, 0), payload, exact - 1));
    assert(payload[0] == '\0');
    char small[8] = "invalid";
    assert(!schedule_payload(instant(2026, 3, 29, 3, 0, 0, 1), small, sizeof(small)));
    assert(small[0] == '\0');
    assert(!schedule_payload(0, payload, sizeof(payload)));
    puts("Schedule and payload tests passed");
    return 0;
}
