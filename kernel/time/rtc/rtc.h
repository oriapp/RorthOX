#pragma once
#include "include/kernel/time/rtc.h"
#include "include/kernel/tty.h"
#include "string/string.h"
#include "include/kernel/sys.h"
#include "memory/heap/kheap.h"
#include <stdint.h>

unsigned char second;
unsigned char minute;
unsigned char hour;
unsigned char day;
unsigned char month;
unsigned int year;

// Reads the CMOS clock into the variables above: 0, or -EIO and they keep their values
static inline int read_rtc(void)
{
    struct rorthox_time now;
    int res = rtc_read(&now);
    if (res < 0)
    {
        return res;
    }
    second = now.second;
    minute = now.minute;
    hour = now.hour;
    day = now.day;
    month = now.month;
    year = now.year;
    return 0;
}

static int rtc_format_token(char *buffer, size_t capacity, char token)
{
    int value;
    switch (token)
    {
    case 'h':
    case 'H':
        value = hour;
        break;
    case 'm':
    case 'M':
        value = minute;
        break;
    case 's':
    case 'S':
        value = second;
        break;
    default:
        return snprintf(buffer, capacity, "%c", token);
    }

    if (token == 'h' || token == 'm' || token == 's')
        return snprintf(buffer, capacity, "%02d", value);
    return snprintf(buffer, capacity, "%s%d", value < 10 ? " " : "", value);
}

static inline char *getformattedtime(const char *format)
{
    if (!format)
        return NULL;

    size_t capacity = 1;
    for (const char *p = format; *p; p++)
    {
        char token[4]; // An unsigned RTC byte needs at most three digits.
        int length = rtc_format_token(token, sizeof(token), *p);
        if (length < 0 || (size_t)length >= sizeof(token) ||
            (size_t)length > SIZE_MAX - capacity)
            return NULL;
        capacity += length;
    }

    char *result = kmalloc(capacity);
    if (!result)
        return NULL;
    result[0] = '\0';

    size_t used = 0;
    for (const char *p = format; *p; p++)
    {
        int length = rtc_format_token(result + used, capacity - used, *p);
        if (length < 0 || (size_t)length >= capacity - used)
        {
            kfree(result);
            return NULL;
        }
        used += length;
    }
    return result;
}

static inline char *gettime(void)
{
    size_t capacity = sizeof("255:255:255");
    char *result = kmalloc(capacity);
    if (!result)
        return NULL;
    int length = snprintf(result, capacity, "%d:%d:%d", hour, minute, second);
    if (length < 0 || (size_t)length >= capacity)
    {
        kfree(result);
        return NULL;
    }
    return result;
}

static inline void printtime(void)
{
    char time[sizeof("255:255:255\n")];
    const char *text = "unavailable\n";
    if (read_rtc() == 0)
    {
        int length = snprintf(time, sizeof(time), "%02d:%02d:%02d\n", hour, minute, second);
        if (length < 0 || (size_t)length >= sizeof(time))
            return;
        text = time;
    }
    printc("System Time: ", VGA_COLOR_LIGHT_GREEN);
    print(text);
}