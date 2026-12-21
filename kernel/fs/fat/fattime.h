#ifndef FATTIME_H
#define FATTIME_H

#include "rorthox/time.h"
#include "status.h"
#include <stdint.h>

// The time fields of a FAT directory entry (fatgen103 v1.03, p.25):
// date bits 0-4 day (1-31), 5-8 month (1-12), 9-15 years since 1980 (0-127, so 1980-2107);
// time bits 0-4 seconds / 2 (0-29), 5-10 minute (0-59), 11-15 hour (0-23);
// tenths: hundredths of a second added to the creation time (0-199), 100 for an odd second.
struct fat_stamp
{
    uint16_t date;
    uint16_t time;
    uint8_t tenths;
};

// 1980-01-01, the first FAT date: the stamp when the clock can't be read
#define FAT_EPOCH_DATE 0x0021

// Days in a month of the Gregorian calendar (2000 is a leap year, 2100 is not)
static inline int fat_time_days_in_month(uint16_t year, uint8_t month)
{
    static const uint8_t days[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (month == 2 && year % 4 == 0 && (year % 100 != 0 || year % 400 == 0))
    {
        return 29;
    }
    return days[month - 1];
}

// The FAT words of t. 0 and out written; -EINVARG (a date FAT can't hold, a day the month doesn't
// have, or a time out of range) and out untouched. Whole seconds only: tenths is 0 or 100.
static inline int fat_time_encode(const struct rorthox_time *t, struct fat_stamp *out)
{
    if (t->year < 1980 || t->year > 2107 || t->month < 1 || t->month > 12 || t->day < 1 ||
        t->day > fat_time_days_in_month(t->year, t->month) || t->hour > 23 || t->minute > 59 || t->second > 59)
    {
        return -EINVARG;
    }
    out->date = (uint16_t)(((t->year - 1980) << 9) | (t->month << 5) | t->day);
    out->time = (uint16_t)((t->hour << 11) | (t->minute << 5) | (t->second >> 1));
    out->tenths = (t->second & 1) ? 100 : 0;
    return 0;
}

#endif // !FATTIME_H
