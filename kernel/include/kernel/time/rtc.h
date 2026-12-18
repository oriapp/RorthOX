#ifndef _KERNEL_TIME_RTC
#define _KERNEL_TIME_RTC
#include "rorthox/time.h"

// CMOS clock (MC146818A): write the register number to the index port (bit 7 disables NMI and is
// always 0 here), then read the register from the data port.
#define RTC_INDEX_PORT 0x70
#define RTC_DATA_PORT 0x71
#define RTC_SECOND 0x00
#define RTC_MINUTE 0x02
#define RTC_HOUR 0x04
#define RTC_DAY 0x07
#define RTC_MONTH 0x08
#define RTC_YEAR 0x09
// Status A bit 7: an update is in progress (or starts within 244 us); the time bytes are undefined
// while it runs. Clear means no update starts for at least 244 us.
#define RTC_STATUS_A 0x0A
#define RTC_STATUS_A_UPDATE 0x80
// Status B bit 1: 24-hour clock (else 12-hour, PM in hour bit 7); bit 2: binary (else BCD)
#define RTC_STATUS_B 0x0B
#define RTC_STATUS_B_24_HOUR 0x02
#define RTC_STATUS_B_BINARY 0x04
#define RTC_HOUR_PM 0x80
// Status D bit 7 (valid RAM and time): clear after a power loss, the clock holds garbage
#define RTC_STATUS_D 0x0D
#define RTC_STATUS_D_VALID 0x80

// Pairs of reads that disagree before the reader gives up
#define RTC_READ_TRIES 5
// Status A reads to wait for an update to end before giving up (one takes at most 2228 us)
#define RTC_UIP_POLLS 100000

// Reads the date and time. Two reads, each after an update ended, must agree, so a read never
// mixes values from both sides of an update. Bounded, with interrupts off: an update flag that stays
// set costs 1 + RTC_UIP_POLLS register reads, then -EIO; no read takes more than 1 + RTC_READ_TRIES *
// 2 * (RTC_UIP_POLLS + 7). 0 and out written; -EIO (a clock that
// lost power, an update that never ends, reads that never agree, a bad BCD digit or a value out of
// range) and out untouched.
int rtc_read(struct rorthox_time *out);

#endif // !_KERNEL_TIME_RTC
