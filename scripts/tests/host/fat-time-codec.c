/*
 * Host check for scripts/tests/fat-time.sh: fat_time_encode (kernel/fs/fat/fattime.h) alone.
 * The oracle is hand-computed FAT words (fatgen103 v1.03, p.25) and the host's own calendar
 * (timegm), never the function under test.
 */
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "fs/fat/fattime.h"

static int checks, failures;

#define CHECK(x)                                        \
    do                                                  \
    {                                                   \
        checks++;                                       \
        if (!(x))                                       \
        {                                               \
            printf("FAIL line %d: %s\n", __LINE__, #x); \
            failures++;                                 \
        }                                               \
    } while (0)

static struct rorthox_time at(int y, int mo, int d, int h, int mi, int s)
{
    struct rorthox_time t = {y, mo, d, h, mi, s, 0};
    return t;
}

// One input that must encode to exactly these words.
static void good(struct rorthox_time t, unsigned date, unsigned time, unsigned tenths)
{
    struct fat_stamp out = {0xAAAA, 0xAAAA, 0xAA};
    int r = fat_time_encode(&t, &out);
    if (r != 0 || out.date != date || out.time != time || out.tenths != tenths)
        printf("FAIL %d-%d-%d %d:%d:%d gave %d %04x %04x %u, want %04x %04x %u\n", t.year, t.month, t.day, t.hour,
               t.minute, t.second, r, out.date, out.time, out.tenths, date, time, tenths);
    CHECK(r == 0 && out.date == date && out.time == time && out.tenths == tenths);
}

// One input that must be refused with -EINVARG and leave the output alone.
static void bad(struct rorthox_time t)
{
    struct fat_stamp out = {0xAAAA, 0xAAAA, 0xAA};
    int r = fat_time_encode(&t, &out);
    if (r != -EINVARG || out.date != 0xAAAA || out.time != 0xAAAA || out.tenths != 0xAA)
        printf("FAIL %d-%d-%d %d:%d:%d gave %d\n", t.year, t.month, t.day, t.hour, t.minute, t.second, r);
    CHECK(r == -EINVARG && out.date == 0xAAAA && out.time == 0xAAAA && out.tenths == 0xAA);
}

// Is day d of month mo in year y a real date? The host's calendar decides: timegm normalizes 31 April to 1 May.
static int real_day(int y, int mo, int d)
{
    struct tm tm;
    memset(&tm, 0, sizeof(tm));
    tm.tm_year = y - 1900;
    tm.tm_mon = mo - 1;
    tm.tm_mday = d;
    time_t t = timegm(&tm);
    struct tm back;
    gmtime_r(&t, &back);
    return back.tm_year == y - 1900 && back.tm_mon == mo - 1 && back.tm_mday == d;
}

int main(void)
{
    // The table of the spec: hand-computed words.
    good(at(1980, 1, 1, 0, 0, 0), 0x0021, 0x0000, 0);
    good(at(2000, 1, 1, 0, 0, 0), 0x2821, 0x0000, 0);
    good(at(2024, 2, 29, 12, 34, 56), 0x585D, 0x645C, 0);
    good(at(2024, 2, 29, 12, 34, 57), 0x585D, 0x645C, 100);
    good(at(2026, 12, 31, 23, 59, 59), 0x5D9F, 0xBF7D, 100);
    good(at(2027, 1, 1, 0, 0, 0), 0x5E21, 0x0000, 0);
    good(at(2099, 12, 31, 23, 59, 59), 0xEF9F, 0xBF7D, 100);
    good(at(2107, 12, 31, 23, 59, 58), 0xFF9F, 0xBF7D, 0);
    // Leap days under the full Gregorian rule: 2000 and 2104 have one, 2026 and 2100 do not.
    good(at(2000, 2, 29, 0, 0, 0), 0x285D, 0x0000, 0);
    good(at(2104, 2, 29, 0, 0, 0), 0xF85D, 0x0000, 0);
    bad(at(2026, 2, 29, 0, 0, 0));
    bad(at(2100, 2, 29, 0, 0, 0));
    bad(at(2026, 4, 31, 0, 0, 0));
    bad(at(2024, 2, 30, 0, 0, 0));
    // Each field one past its range, and the first year FAT can't hold on either side.
    bad(at(1979, 12, 31, 0, 0, 0));
    bad(at(2108, 1, 1, 0, 0, 0));
    bad(at(2026, 0, 1, 0, 0, 0));
    bad(at(2026, 13, 1, 0, 0, 0));
    bad(at(2026, 1, 0, 0, 0, 0));
    bad(at(2026, 1, 32, 0, 0, 0));
    bad(at(2026, 1, 1, 24, 0, 0));
    bad(at(2026, 1, 1, 0, 60, 0));
    bad(at(2026, 1, 1, 0, 0, 60));
    bad(at(0, 0, 0, 0, 0, 0));

    // Every date: valid exactly when the host's calendar says so, and then the words hold the fields.
    for (int y = 1970; y <= 2120; y++)
    {
        for (int mo = 0; mo <= 13; mo++)
        {
            for (int d = 0; d <= 32; d++)
            {
                struct rorthox_time t = at(y, mo, d, 7, 8, 9);
                struct fat_stamp s = {0, 0, 0};
                int r = fat_time_encode(&t, &s);
                int want = y >= 1980 && y <= 2107 && mo >= 1 && mo <= 12 && d >= 1 && real_day(y, mo, d);
                CHECK((r == 0) == want);
                if (r == 0)
                {
                    CHECK((s.date & 31) == d && ((s.date >> 5) & 15) == mo && (s.date >> 9) + 1980 == y);
                }
            }
        }
    }
    // Every time of day: valid exactly inside the ranges, and then the words hold the fields.
    for (int h = 0; h <= 25; h++)
    {
        for (int mi = 0; mi <= 61; mi++)
        {
            for (int sec = 0; sec <= 61; sec++)
            {
                struct rorthox_time t = at(2026, 5, 6, h, mi, sec);
                struct fat_stamp s = {0, 0, 0};
                int r = fat_time_encode(&t, &s);
                CHECK((r == 0) == (h < 24 && mi < 60 && sec < 60));
                if (r == 0)
                {
                    CHECK((s.time >> 11) == h && ((s.time >> 5) & 63) == mi);
                    CHECK(2 * (s.time & 31) + s.tenths / 100 == sec && (s.tenths == 0 || s.tenths == 100));
                }
            }
        }
    }
    printf("fat-time codec: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
