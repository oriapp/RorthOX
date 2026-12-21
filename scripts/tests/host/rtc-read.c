/*
 * Host check for scripts/tests/rtc-read.sh: rtc_read() of kernel/time/rtc/rtc.c against a fake
 * CMOS clock (cmos-model.h) that can run in BCD or binary and in 24 or 12 hours, show the update
 * flag for a while or for good, change between two passes, tick over in the middle of a pass and
 * report a dead battery. The expected values are written down or encoded here, not taken from
 * the reader.
 *
 * rtc_read(out): 0 with every field of <out> set (year 2000 + the year register, reserved byte
 * 0), or -EIO with <out> untouched. A success needs two equal passes over the registers, each after
 * the update flag was seen clear; it gives up with -EIO after a bounded number of tries and polls.
 * Error results write to a read-only page (a store there stops the case with SIGSEGV), success
 * results to the last 8 bytes of a writable page with an unmapped page after it.
 *
 * Usage: rtc-read [case...]   (no argument: every case)
 * Prints "  <case>: <n> checks, <k> failed" per case and
 * "rtc-read host check: <failed> cases failed".
 */
#include <stdint.h>
#include <stddef.h>

#include "rorthox/time.h"
#include "rorthox/status.h"
#include "host.h"

void *mmap(void *addr, unsigned long length, int prot, int flags, int fd, long offset);
int mprotect(void *addr, unsigned long length, int prot);
int strcmp(const char *a, const char *b);
void *memset(void *s, int c, unsigned long n);
int memcmp(const void *a, const void *b, unsigned long n);
int host_snprintf(char *str, unsigned long size, const char *format, ...) __asm__("snprintf");
#define sprintf_host_what(buf, name, v, b) host_snprintf(buf, sizeof(buf), "%s %d, status B %#x", name, (int)(v), (unsigned)(b))

#include "time/rtc/rtc.c"
#include "cmos-model.h"

// rtc.c asserts that interrupts are off, as they are in the kernel.
int irqs_disabled(void)
{
    return 1;
}
void PANIC(const char *msg, const char *file, int line)
{
    printf("PANIC: %s at %s:%d\n", msg, file, line);
    _exit(70);
}

#define PAGE 4096UL
#define STUCK_LIMIT (2L * RTC_READ_TRIES * (RTC_UIP_POLLS + 8) + 10)

static int checks, failed;

static void expect(int ok, const char *what)
{
    checks++;
    if (!ok)
    {
        failed++;
        if (failed <= 12)
        {
            printf("  not ok: %s\n", what);
        }
    }
}

// --- the clock the cases set ---------------------------------------------------------------------

struct when
{
    int year, month, day, hour, minute, second; // year 2000..2099
};

static unsigned enc(int value, int binary)
{
    return binary ? (unsigned)value : (unsigned)(value / 10) * 16 + (unsigned)(value % 10);
}

// The hour register for hour <h> (0-23) in the mode of status B <b>.
static unsigned enc_hour(int h, unsigned b)
{
    int binary = (b & 4) != 0;
    if (b & 2)
    {
        return enc(h, binary);
    }
    return enc(h % 12 ? h % 12 : 12, binary) | (h >= 12 ? 0x80 : 0);
}

static void set_clock(const struct when *w, unsigned b)
{
    int binary = (b & 4) != 0;
    cmos_reset(0);
    cmos.reg[CMOS_SECOND] = enc(w->second, binary);
    cmos.reg[CMOS_MINUTE] = enc(w->minute, binary);
    cmos.reg[CMOS_HOUR] = enc_hour(w->hour, b);
    cmos.reg[CMOS_DAY] = enc(w->day, binary);
    cmos.reg[CMOS_MONTH] = enc(w->month, binary);
    cmos.reg[CMOS_YEAR] = enc(w->year - 2000, binary);
    cmos.reg[CMOS_A] = 0x26;
    cmos.reg[CMOS_B] = b;
    cmos.reg[CMOS_D] = 0x80;
}

// --- result buffers: the end of a writable page, the end of a read-only page -------------------

static unsigned char *rw_end, *ro_end;

static void make_pages(void)
{
    unsigned char *m = mmap(0, 4 * PAGE, 3, 0x22, -1, 0);
    if (m == (unsigned char *)-1)
    {
        printf("  mmap failed\n");
        _exit(3);
    }
    mprotect(m + PAGE, PAGE, 0); // the page after the writable one
    rw_end = m + PAGE - sizeof(struct rorthox_time);
    memset(m + 2 * PAGE, 0xA5, PAGE);
    mprotect(m + 2 * PAGE, PAGE, 1); // read-only
    mprotect(m + 3 * PAGE, PAGE, 0);
    ro_end = m + 3 * PAGE - sizeof(struct rorthox_time);
}

static int hit(const struct rorthox_time *t, const struct when *w)
{
    return t->year == w->year && t->month == w->month && t->day == w->day && t->hour == w->hour &&
           t->minute == w->minute && t->second == w->second && t->reserved == 0;
}

static void rules(const char *what)
{
    if (!cmos_rules_kept())
    {
        failed++;
        checks++;
        printf("  not ok: %s: port rules broken (bad access %d, bytes read during an update %d, "
               "passes not after a clear update flag %d)\n",
               what, cmos.bad_access, cmos.update_read, cmos.run_unchecked);
    }
}

// rtc_read with the clock as set: the result and the model's rules. Returns the result.
static int read_ok(const char *what, const struct when *w)
{
    struct rorthox_time *t = (struct rorthox_time *)rw_end;
    memset(t, 0xA5, sizeof(*t));
    int r = rtc_read(t);
    rules(what);
    if (r != 0)
    {
        checks++;
        failed++;
        printf("  not ok: %s: returned %d\n", what, r);
        return r;
    }
    int good = hit(t, w);
    expect(good, what);
    if (!good)
    {
        printf("    got %d-%d-%d %d:%d:%d reserved %d, expected %d-%d-%d %d:%d:%d\n", t->year, t->month, t->day, t->hour,
               t->minute, t->second, t->reserved, w->year, w->month, w->day, w->hour, w->minute, w->second);
    }
    return r;
}

// -EIO with the result buffer (read-only, 0xA5 all over) untouched
static void read_eio(const char *what)
{
    int r = rtc_read((struct rorthox_time *)ro_end);
    rules(what);
    int untouched = 1;
    for (unsigned i = 0; i < sizeof(struct rorthox_time); i++)
    {
        untouched &= ro_end[i] == 0xA5;
    }
    checks++;
    if (r != -EIO || !untouched)
    {
        failed++;
        if (failed <= 12)
        {
            printf("  not ok: %s: returned %d, expected %d\n", what, r, -EIO);
        }
    }
}

// --- cases ---------------------------------------------------------------------------------------

static const unsigned modes[] = {0x02, 0x06, 0x00, 0x04}; // 24 h BCD, 24 h binary, 12 h BCD, 12 h binary

// Status B bits that don't change how the bytes are read: DSE (0), SQWE (3), UIE, AIE, PIE (4-6)
static const unsigned noise[] = {0x00, 0x01, 0x08, 0x10, 0x20, 0x40, 0x79};

static const struct when noon = {2026, 6, 17, 12, 34, 56};

// Every mode: hours, minutes, seconds, days, months and years, one at a time
static void c_modes(void)
{
    make_pages();
    for (unsigned m = 0; m < 4; m++)
    {
        for (unsigned n = 0; n < sizeof(noise) / sizeof(noise[0]); n++)
        {
            unsigned b = modes[m] | noise[n];
            char what[64];
            struct when w = noon;
            for (int h = 0; h < 24; h++)
            {
                w = noon;
                w.hour = h;
                set_clock(&w, b);
                sprintf_host_what(what, "hour", h, b);
                read_ok(what, &w);
            }
            if (n)
            {
                continue; // the other fields don't depend on the noise bits
            }
            for (int v = 0; v < 60; v++)
            {
                w = noon;
                w.minute = v;
                set_clock(&w, b);
                sprintf_host_what(what, "minute", v, b);
                read_ok(what, &w);
                w = noon;
                w.second = v;
                set_clock(&w, b);
                sprintf_host_what(what, "second", v, b);
                read_ok(what, &w);
            }
            for (int v = 1; v <= 31; v++)
            {
                w = noon;
                w.day = v;
                set_clock(&w, b);
                sprintf_host_what(what, "day", v, b);
                read_ok(what, &w);
            }
            for (int v = 1; v <= 12; v++)
            {
                w = noon;
                w.month = v;
                set_clock(&w, b);
                sprintf_host_what(what, "month", v, b);
                read_ok(what, &w);
            }
            for (int v = 0; v < 100; v++)
            {
                w = noon;
                w.year = 2000 + v;
                set_clock(&w, b);
                sprintf_host_what(what, "year", v, b);
                read_ok(what, &w);
            }
        }
    }
}

// The hour registers written down by hand (not from enc_hour): midnight is 12 AM, noon is 12 PM
static void c_hours(void)
{
    // clang-format off
    static const struct { unsigned b, raw; int hour; } t[] = {
        // 24 hours, BCD
        {0x02, 0x00, 0}, {0x02, 0x09, 9}, {0x02, 0x10, 10}, {0x02, 0x12, 12}, {0x02, 0x19, 19}, {0x02, 0x20, 20}, {0x02, 0x23, 23},
        // 24 hours, binary
        {0x06, 0, 0}, {0x06, 9, 9}, {0x06, 10, 10}, {0x06, 12, 12}, {0x06, 19, 19}, {0x06, 23, 23},
        // 12 hours, BCD, bit 7 = PM
        {0x00, 0x12, 0}, {0x00, 0x01, 1}, {0x00, 0x09, 9}, {0x00, 0x10, 10}, {0x00, 0x11, 11},
        {0x00, 0x92, 12}, {0x00, 0x81, 13}, {0x00, 0x89, 21}, {0x00, 0x90, 22}, {0x00, 0x91, 23},
        // 12 hours, binary
        {0x04, 12, 0}, {0x04, 1, 1}, {0x04, 11, 11}, {0x04, 0x80 | 12, 12}, {0x04, 0x80 | 1, 13}, {0x04, 0x80 | 11, 23},
    };
    // clang-format on
    make_pages();
    for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++)
    {
        struct when w = noon;
        char what[64];
        w.hour = t[i].hour;
        set_clock(&noon, t[i].b);
        cmos.reg[CMOS_HOUR] = t[i].raw;
        sprintf_host_what(what, "hour register", (int)t[i].raw, t[i].b);
        read_ok(what, &w);
    }
}

// Registers a reader must refuse: -EIO, the result untouched
static void bad(unsigned b, int reg, unsigned raw, const char *name)
{
    char what[80];
    set_clock(&noon, b);
    cmos.reg[reg] = raw;
    sprintf_host_what(what, name, (int)raw, b);
    read_eio(what);
}

static void c_invalid(void)
{
    static const unsigned bcd_sm[] = {0x0A, 0x0F, 0x1A, 0x5A, 0x60, 0x61, 0x6F, 0x70, 0x99, 0xA0, 0xFF};
    static const unsigned bin_sm[] = {60, 61, 99, 100, 127, 128, 255};
    static const unsigned bcd_hour24[] = {0x0A, 0x1A, 0x24, 0x29, 0x2A, 0x30, 0x80, 0x85, 0x92, 0x99, 0xFF};
    static const unsigned bin_hour24[] = {24, 25, 31, 32, 100, 0x80, 0x85, 0x8C, 255};
    static const unsigned bcd_hour12[] = {0x00, 0x80, 0x0A, 0x13, 0x19, 0x20, 0x1A, 0x8A, 0x93, 0x99, 0xFF};
    static const unsigned bin_hour12[] = {0, 0x80, 13, 14, 0x8D, 31, 0x7F, 0xFF};
    static const unsigned bcd_day[] = {0x00, 0x0A, 0x32, 0x3A, 0x40, 0x99, 0xFF};
    static const unsigned bin_day[] = {0, 32, 33, 100, 255};
    static const unsigned bcd_month[] = {0x00, 0x0A, 0x13, 0x19, 0x1A, 0x20, 0x99, 0xFF};
    static const unsigned bin_month[] = {0, 13, 14, 32, 255};
    static const unsigned bcd_year[] = {0x0A, 0x1F, 0x9A, 0xA0, 0xFF};
    static const unsigned bin_year[] = {100, 101, 127, 128, 255};
    static const struct
    {
        unsigned b;
        int reg;
        const char *name;
        const unsigned *v;
        int n;
    } t[] = {
#define L(a) a, (int)(sizeof(a) / sizeof(a[0]))
        {0x02, CMOS_SECOND, "BCD second", L(bcd_sm)},
        {0x00, CMOS_SECOND, "12 h BCD second", L(bcd_sm)},
        {0x06, CMOS_SECOND, "binary second", L(bin_sm)},
        {0x04, CMOS_SECOND, "12 h binary second", L(bin_sm)},
        {0x02, CMOS_MINUTE, "BCD minute", L(bcd_sm)},
        {0x00, CMOS_MINUTE, "12 h BCD minute", L(bcd_sm)},
        {0x06, CMOS_MINUTE, "binary minute", L(bin_sm)},
        {0x04, CMOS_MINUTE, "12 h binary minute", L(bin_sm)},
        {0x02, CMOS_HOUR, "BCD hour", L(bcd_hour24)},
        {0x06, CMOS_HOUR, "binary hour", L(bin_hour24)},
        {0x00, CMOS_HOUR, "12 h BCD hour", L(bcd_hour12)},
        {0x04, CMOS_HOUR, "12 h binary hour", L(bin_hour12)},
        {0x02, CMOS_DAY, "BCD day", L(bcd_day)},
        {0x06, CMOS_DAY, "binary day", L(bin_day)},
        {0x00, CMOS_DAY, "12 h BCD day", L(bcd_day)},
        {0x04, CMOS_DAY, "12 h binary day", L(bin_day)},
        {0x02, CMOS_MONTH, "BCD month", L(bcd_month)},
        {0x06, CMOS_MONTH, "binary month", L(bin_month)},
        {0x00, CMOS_MONTH, "12 h BCD month", L(bcd_month)},
        {0x04, CMOS_MONTH, "12 h binary month", L(bin_month)},
        {0x02, CMOS_YEAR, "BCD year", L(bcd_year)},
        {0x06, CMOS_YEAR, "binary year", L(bin_year)},
        {0x00, CMOS_YEAR, "12 h BCD year", L(bcd_year)},
        {0x04, CMOS_YEAR, "12 h binary year", L(bin_year)},
#undef L
    };
    make_pages();
    for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++)
    {
        for (int k = 0; k < t[i].n; k++)
        {
            bad(t[i].b, t[i].reg, t[i].v[k], t[i].name);
        }
    }
}

// Status D: bit 7 (valid RAM and time) clear means the battery is dead and the bytes are garbage
static void c_vrt(void)
{
    static const unsigned bad_d[] = {0x00, 0x01, 0x40, 0x7F};
    static const unsigned good_d[] = {0x80, 0xFF};
    make_pages();
    for (unsigned i = 0; i < sizeof(bad_d) / sizeof(bad_d[0]); i++)
    {
        char what[64];
        set_clock(&noon, 0x02);
        cmos.reg[CMOS_D] = bad_d[i];
        sprintf_host_what(what, "status D", (int)bad_d[i], 0x02);
        read_eio(what);
    }
    for (unsigned i = 0; i < sizeof(good_d) / sizeof(good_d[0]); i++)
    {
        char what[64];
        set_clock(&noon, 0x02);
        cmos.reg[CMOS_D] = good_d[i];
        sprintf_host_what(what, "status D", (int)good_d[i], 0x02);
        read_ok(what, &noon);
    }
}

// The update flag: waited for (before every pass), never trusted, and given up on
static void c_uip(void)
{
    static const int waits[] = {1, 2, 3, 100, 1000, 50000};
    make_pages();
    for (unsigned i = 0; i < sizeof(waits) / sizeof(waits[0]); i++)
    {
        char what[64];
        // set at the start
        set_clock(&noon, 0x02);
        cmos.uip_left = waits[i];
        sprintf_host_what(what, "update flag set at the start for reads", waits[i], 0x02);
        cmos.limit = 200000;
        read_ok(what, &noon);
        // rises after the first pass: the second pass has to wait as well
        set_clock(&noon, 0x02);
        cmos.rise_at = 6;
        cmos.rise_polls = waits[i];
        cmos.limit = 200000;
        sprintf_host_what(what, "update flag rising after the first pass for reads", waits[i], 0x02);
        read_ok(what, &noon);
        // in the other modes too
        set_clock(&noon, 0x04);
        cmos.rise_at = 6;
        cmos.rise_polls = waits[i];
        cmos.limit = 200000;
        sprintf_host_what(what, "12 h binary, flag rising after the first pass for reads", waits[i], 0x04);
        read_ok(what, &noon);
    }
    // Never clear: -EIO after a bounded number of reads of the flag, no time byte read at all
    set_clock(&noon, 0x02);
    cmos.uip_stuck = 1;
    cmos.limit = STUCK_LIMIT;
    read_eio("update flag stuck at the start");
    expect(cmos.time_reads == 0, "stuck at the start: no time byte read");
    expect(cmos.a_reads >= 10, "stuck at the start: the flag was polled");
    set_clock(&noon, 0x02);
    cmos.rise_at = 6;
    cmos.rise_polls = -1;
    cmos.limit = STUCK_LIMIT;
    read_eio("update flag stuck after the first pass");
    expect(cmos.time_reads <= 6 * 2 * 5, "stuck after the first pass: no more passes");
}

// Passes that differ are read again; the result is the first pair that is equal
static long change_from;
static int change_base;

static void change_hook(int reg)
{
    if (reg == CMOS_SECOND)
    {
        long pass = cmos.sec_reads;
        long step = change_from && pass > change_from ? change_from : pass;
        cmos.reg[CMOS_SECOND] = enc(change_base + (int)step % 5 + (change_from ? 0 : (int)(pass % 5)), 0);
    }
}

// Passes that differ are read again. Pass p (one per read of the second) shows the second
// base + min(p, stable), or base + p without end when stable is 0, so passes p and p + 1 are
// equal from <stable> on.
static long hook_stable;
static int hook_base;
static unsigned hook_b;

static void second_hook(int reg)
{
    if (reg == CMOS_SECOND)
    {
        long p = cmos.sec_reads;
        long v = hook_stable && p > hook_stable ? hook_stable : p;
        cmos.reg[CMOS_SECOND] = enc(hook_base + (int)v, (hook_b & 4) != 0);
    }
}

static void c_changing(void)
{
    make_pages();
    for (int stable = 1; stable <= 4; stable++)
    {
        for (unsigned m = 0; m < 4; m++)
        {
            struct when w = noon;
            char what[64];
            w.second = 10 + stable;
            set_clock(&w, modes[m]);
            hook_stable = stable;
            hook_base = 10;
            hook_b = modes[m];
            cmos.hook = second_hook;
            sprintf_host_what(what, "passes differ until pass", stable, modes[m]);
            read_ok(what, &w);
        }
    }
    // Never two equal passes: gives up with -EIO after a few tries
    for (unsigned m = 0; m < 4; m++)
    {
        char what[64];
        set_clock(&noon, modes[m]);
        hook_stable = 0;
        hook_base = 10;
        hook_b = modes[m];
        cmos.hook = second_hook;
        sprintf_host_what(what, "every pass differs", 0, modes[m]);
        read_eio(what);
        expect(cmos.sec_reads >= 2, "every pass differs: it read two passes at least");
        expect(cmos.sec_reads <= 10, "every pass differs: it gave up after at most 5 tries of 2 passes");
    }
}

// The clock ticks over to a new year in the middle of a pass: the result is the old or the new
// instant whole, never a mix, and once the second pass shows the new time it is the new one.
static uint8_t torn_new[128];
static long torn_at;

static void torn_hook(int reg)
{
    if (cmos.time_reads == torn_at && cmos_is_time(reg))
    {
        for (unsigned i = 0; i < sizeof(cmos.reg); i++)
        {
            if (cmos_is_time(i))
            {
                cmos.reg[i] = torn_new[i];
            }
        }
    }
}

static void c_torn(void)
{
    static const struct when before = {2026, 12, 31, 23, 59, 59};
    static const struct when after = {2027, 1, 1, 0, 0, 0};
    make_pages();
    for (unsigned m = 0; m < 4; m++)
    {
        set_clock(&after, modes[m]);
        for (unsigned i = 0; i < sizeof(torn_new); i++)
        {
            torn_new[i] = cmos.reg[i];
        }
        for (long at = 1; at <= 30; at++)
        {
            char what[96];
            struct rorthox_time *t = (struct rorthox_time *)rw_end;
            set_clock(&before, modes[m]);
            torn_at = at;
            cmos.hook = torn_hook;
            memset(t, 0xA5, sizeof(*t));
            int r = rtc_read(t);
            rules("ticking over");
            sprintf_host_what(what, "the clock ticks over at time byte", at, modes[m]);
            expect(r == 0, what);
            if (r != 0)
            {
                continue;
            }
            int is_new = hit(t, &after), is_old = hit(t, &before);
            expect(is_new || (is_old && at > 12), what);
            if (!is_new && !is_old)
            {
                printf("    mixed result %d-%d-%d %d:%d:%d\n", t->year, t->month, t->day, t->hour, t->minute, t->second);
            }
        }
    }
}

// Status B shows binary in the second pass only, with the same time bytes: the passes differ only
// in B, so they don't count, and the result is decoded with the B of the two equal passes (BCD).
static void b_hook(int reg)
{
    if (reg == CMOS_B)
    {
        cmos.reg[CMOS_B] = cmos.b_reads == 2 ? 0x06 : 0x02;
    }
}

static void c_mode_change(void)
{
    // The same bytes mean 11:34:12 on 2026-06-15 in BCD and 17:52:18 on 2038-06-21 in binary
    static const struct when bcd = {2026, 6, 15, 11, 34, 12};
    make_pages();
    set_clock(&noon, 0x02);
    cmos.reg[CMOS_SECOND] = 0x12;
    cmos.reg[CMOS_MINUTE] = 0x34;
    cmos.reg[CMOS_HOUR] = 0x11;
    cmos.reg[CMOS_DAY] = 0x15;
    cmos.reg[CMOS_MONTH] = 0x06;
    cmos.reg[CMOS_YEAR] = 0x26;
    cmos.hook = b_hook;
    read_ok("status B shows binary in one pass only", &bcd);
}

// What the reader touches: only ports 0x70 and 0x71, the data port is never written, NMI stays enabled
static void c_ports(void)
{
    make_pages();
    for (unsigned m = 0; m < 4; m++)
    {
        set_clock(&noon, modes[m]);
        read_ok("a read", &noon);
        expect(cmos.reads <= 100, "a read of a steady clock takes few port reads");
        expect(cmos.sec_reads >= 2, "a read compares two passes");
        expect(cmos.a_reads >= 2, "the update flag was read before each pass");
    }
}

struct test_case
{
    const char *name;
    void (*run)(void);
};

int main(int argc, char **argv)
{
    static const struct test_case cases[] = {
        {"modes", c_modes},
        {"hours", c_hours},
        {"invalid", c_invalid},
        {"vrt", c_vrt},
        {"uip", c_uip},
        {"changing", c_changing},
        {"torn", c_torn},
        {"mode-change", c_mode_change},
        {"ports", c_ports},
    };
    int total_failed = 0;
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        int wanted = argc < 2;
        for (int a = 1; a < argc; a++)
        {
            wanted |= strcmp(argv[a], cases[i].name) == 0;
        }
        if (!wanted)
        {
            continue;
        }
        fflush(0);
        pid_t pid = fork();
        if (pid == 0)
        {
            alarm(120);
            cases[i].run();
            printf("  %s: %d checks, %d failed\n", cases[i].name, checks, failed);
            fflush(0);
            _exit(failed ? 1 : 0);
        }
        int status = 0;
        if (pid < 0 || waitpid(pid, &status, 0) != pid)
        {
            printf("  FAIL %s: could not run the case\n", cases[i].name);
            total_failed++;
        }
        else if (WIFSIGNALED(status))
        {
            printf("  FAIL %s: stopped by signal %d (%s)\n", cases[i].name, WTERMSIG(status),
                   WTERMSIG(status) == 14 ? "time limit" : WTERMSIG(status) == 11 ? "a store or read outside the result"
                                                                                  : "other");
            total_failed++;
        }
        else if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
        {
            printf("  FAIL %s (status %d)\n", cases[i].name, status);
            total_failed++;
        }
    }
    printf("rtc-read host check: %d cases failed\n", total_failed);
    return total_failed ? 1 : 0;
}
