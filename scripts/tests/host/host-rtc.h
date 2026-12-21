/*
 * Host stand-in for the CMOS clock (kernel/time/rtc/rtc.c), in scripts/tests/host/kalloc.c.
 * rtc_read returns host_rtc_result and, when that is 0, writes host_rtc_time; every call adds one
 * to host_rtc_reads. Checks set the first two and read the third.
 */
#ifndef HOST_RTC_H
#define HOST_RTC_H

#include "../../../include/rorthox/time.h"

extern struct rorthox_time host_rtc_time;
extern int host_rtc_result;
extern int host_rtc_reads;

#endif
