// CMOS clock reader (MC146818A data sheet; QEMU's hw/rtc/mc146818rtc.c behaves the same). Called with
// interrupts off; it never waits for anything but a bounded number of status reads.
#include "include/kernel/time/rtc.h"
#include "include/kernel/assert.h"
#include "io/io.h"
#include "status.h"
#include <stdint.h>

// What one read takes, in this order; status B is in it because it says how to decode the rest
static const uint8_t rtc_registers[] = {RTC_SECOND, RTC_MINUTE, RTC_HOUR, RTC_DAY, RTC_MONTH, RTC_YEAR, RTC_STATUS_B};
#define RTC_REGISTERS (sizeof(rtc_registers) / sizeof(rtc_registers[0]))

static uint8_t rtc_register(uint8_t reg)
{
    outb(RTC_INDEX_PORT, reg);
    return insb(RTC_DATA_PORT);
}

// Waits until no update is in progress, then reads every register of rtc_registers
static int rtc_read_registers(uint8_t *values)
{
    int polls = 0;
    while (rtc_register(RTC_STATUS_A) & RTC_STATUS_A_UPDATE)
    {
        if (++polls == RTC_UIP_POLLS)
        {
            return -EIO;
        }
    }
    for (unsigned int i = 0; i < RTC_REGISTERS; i++)
    {
        values[i] = rtc_register(rtc_registers[i]);
    }
    return 0;
}

// A BCD (both digits 0-9) or binary byte as a number, -1 for a bad BCD digit
static int rtc_decode(uint8_t value, int binary)
{
    if (binary)
    {
        return value;
    }
    if ((value >> 4) > 9 || (value & 0x0F) > 9)
    {
        return -1;
    }
    return (value >> 4) * 10 + (value & 0x0F);
}

// 0-23 from the hour byte, -1 if it is invalid. A 12-hour clock counts 12, 1, ..., 11 with PM in bit 7,
// so 12 AM is 0 and 12 PM is 12.
static int rtc_decode_hour(uint8_t value, uint8_t status_b)
{
    int pm = value & RTC_HOUR_PM;
    int hour = rtc_decode((uint8_t)(value & ~RTC_HOUR_PM), status_b & RTC_STATUS_B_BINARY);
    if (status_b & RTC_STATUS_B_24_HOUR)
    {
        return pm || hour > 23 ? -1 : hour;
    }
    if (hour < 1 || hour > 12)
    {
        return -1;
    }
    return hour % 12 + (pm ? 12 : 0);
}

int rtc_read(struct rorthox_time *out)
{
    KASSERT(irqs_disabled()); // the index/data port pair is atomic only with IF=0
    if (!(rtc_register(RTC_STATUS_D) & RTC_STATUS_D_VALID))
    {
        return -EIO;
    }

    uint8_t first[RTC_REGISTERS];
    uint8_t again[RTC_REGISTERS];
    for (int tries = 0; tries < RTC_READ_TRIES; tries++)
    {
        int res = rtc_read_registers(first);
        if (res < 0)
        {
            return res;
        }
        res = rtc_read_registers(again);
        if (res < 0)
        {
            return res;
        }
        unsigned int same = 0;
        while (same < RTC_REGISTERS && first[same] == again[same])
        {
            same++;
        }
        if (same < RTC_REGISTERS)
        {
            continue; // an update came between the two reads
        }

        uint8_t status_b = again[RTC_REGISTERS - 1];
        int binary = status_b & RTC_STATUS_B_BINARY;
        int s = rtc_decode(again[0], binary);
        int m = rtc_decode(again[1], binary);
        int h = rtc_decode_hour(again[2], status_b);
        int day = rtc_decode(again[3], binary);
        int month = rtc_decode(again[4], binary);
        int year = rtc_decode(again[5], binary);
        if (s < 0 || s > 59 || m < 0 || m > 59 || h < 0 || day < 1 || day > 31 || month < 1 || month > 12 ||
            year < 0 || year > 99)
        {
            return -EIO;
        }
        // The century register isn't read: years 2000-2099
        out->year = 2000 + year;
        out->month = month;
        out->day = day;
        out->hour = h;
        out->minute = m;
        out->second = s;
        out->reserved = 0;
        return 0;
    }
    return -EIO;
}
