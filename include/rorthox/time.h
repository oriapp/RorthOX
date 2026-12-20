#ifndef RORTHOX_TIME_H
#define RORTHOX_TIME_H

#include <stdint.h>
#include <stddef.h>

// Timer ticks per second counted by syscall 19 (get_ticks); the kernel's PIT driver asserts its rate against it
#define RORTHOX_TICKS_PER_SECOND 100

// Date and time of the CMOS clock as it keeps them (no time zone), written by syscall 32 (get_time)
struct rorthox_time
{
    uint16_t year;    // 2000-2099
    uint8_t month;    // 1-12
    uint8_t day;      // 1-31
    uint8_t hour;     // 0-23
    uint8_t minute;   // 0-59
    uint8_t second;   // 0-59
    uint8_t reserved; // 0
};

_Static_assert(sizeof(struct rorthox_time) == 8, "time must be 8 bytes");
_Static_assert(offsetof(struct rorthox_time, year) == 0, "time year must be at 0");
_Static_assert(offsetof(struct rorthox_time, month) == 2, "time month must be at 2");
_Static_assert(offsetof(struct rorthox_time, second) == 6, "time second must be at 6");

#endif
