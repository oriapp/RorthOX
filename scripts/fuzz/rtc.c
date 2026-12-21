/*
 * Fuzz target for the CMOS clock reader (scripts/fuzz.sh, docs/development.md): the real
 * kernel/time/rtc/rtc.c behind a fake CMOS on ports 0x70/0x71 whose registers change while it reads.
 * The input:
 *   byte 0       register D (bit 7: the clock kept its power)
 *   bytes 1-7    seconds, minutes, hours, day, month, year and status B at the start, any values
 *   then events of four bytes: op, value, wait (two bytes, low first). An event takes place once
 *   wait more registers have been read after the one before it:
 *     op & 7 = 0-6  the register of bytes 1-7 with that number becomes value (a clock update, also
 *                   one that lands between two registers of one read)
 *              7    status A shows an update in progress for its next value * 512 reads; 255: for good
 *   After the last event the clock stands still.
 *
 * Checked on top of what the sanitizers report: every access goes to the index port with a register
 * the reader knows (NMI bit clear) or reads the data port after one; at most 1 + RTC_READ_TRIES * 2 *
 * (RTC_UIP_POLLS + 7) reads; the result is 0 or -EIO, and -EIO when register D says the clock lost
 * power. An error leaves the caller's buffer untouched. Success means: the last two reads of the
 * seven registers came one after the other and agreed, the fields are in range, and they are what
 * those register values say (decoded here on their own).
 */
#include <stdint.h>
#include <stddef.h>
#include "time/rtc/rtc.c"
#include "host.h"

void abort(void) __attribute__((noreturn));

// rtc.c asserts that interrupts are off, as they are in the kernel.
int irqs_disabled(void)
{
    return 1;
}
void PANIC(const char *msg, const char *file, int line)
{
    printf("fuzz rtc: PANIC: %s at %s:%d\n", msg, file, line);
    abort();
}

#define REGISTERS 7
#define MAX_READS (1UL + RTC_READ_TRIES * 2UL * (RTC_UIP_POLLS + REGISTERS))

static const uint8_t fuzz_registers[REGISTERS] = {0x00, 0x02, 0x04, 0x07, 0x08, 0x09, 0x0B};

static struct
{
    uint8_t regs[128];
    const unsigned char *events;
    unsigned long nevents, next;
    unsigned long countdown; // reads before the next event
    unsigned long uip_reads;
    int uip_forever;
    int index; // -1 until the index port is written
    unsigned long reads;
    // The latest reads of the seven registers, oldest first
    uint8_t seen_reg[2 * REGISTERS];
    uint8_t seen_val[2 * REGISTERS];
    int seen;
} cmos;

static void broken(const char *what)
{
    printf("fuzz rtc: %s (after %lu reads, event %lu of %lu)\n", what, cmos.reads, cmos.next, cmos.nevents);
    fflush(0);
    abort();
}

static unsigned long event_wait(unsigned long i)
{
    return cmos.events[4 * i + 2] | (unsigned long)cmos.events[4 * i + 3] << 8;
}

static void apply_events(void)
{
    while (cmos.next < cmos.nevents && cmos.countdown == 0)
    {
        uint8_t op = cmos.events[4 * cmos.next] & 7, value = cmos.events[4 * cmos.next + 1];
        if (op == 7)
        {
            cmos.uip_forever = value == 255;
            cmos.uip_reads = value == 255 ? 0 : value * 512UL;
        }
        else
        {
            cmos.regs[fuzz_registers[op]] = value;
        }
        cmos.next++;
        if (cmos.next < cmos.nevents)
        {
            cmos.countdown = event_wait(cmos.next);
        }
    }
}

void outb(unsigned short port, unsigned char val)
{
    int known = val == RTC_STATUS_A || val == RTC_STATUS_D;
    for (int i = 0; i < REGISTERS; i++)
    {
        known |= val == fuzz_registers[i];
    }
    if (port != RTC_INDEX_PORT || !known)
    {
        printf("fuzz rtc: write of %#x to port %#x\n", val, port);
        broken("a write that is not a known register number to the index port");
    }
    cmos.index = val;
}

unsigned char insb(unsigned short port)
{
    if (port != RTC_DATA_PORT || cmos.index < 0)
    {
        broken("a read of another port than the data port, or before an index");
    }
    if (++cmos.reads > MAX_READS)
    {
        broken("more register reads than the bound");
    }
    apply_events();
    if (cmos.next < cmos.nevents)
    {
        cmos.countdown--;
    }
    if (cmos.index == RTC_STATUS_A)
    {
        int update = cmos.uip_forever || cmos.uip_reads;
        if (cmos.uip_reads)
        {
            cmos.uip_reads--;
        }
        return 0x26 | (update ? RTC_STATUS_A_UPDATE : 0);
    }
    uint8_t value = cmos.regs[cmos.index];
    if (cmos.index != RTC_STATUS_D)
    {
        if (cmos.seen == 2 * REGISTERS)
        {
            for (int i = 1; i < 2 * REGISTERS; i++)
            {
                cmos.seen_reg[i - 1] = cmos.seen_reg[i];
                cmos.seen_val[i - 1] = cmos.seen_val[i];
            }
            cmos.seen--;
        }
        cmos.seen_reg[cmos.seen] = (uint8_t)cmos.index;
        cmos.seen_val[cmos.seen++] = value;
    }
    return value;
}

// A register byte as a number, or -1: BCD needs two decimal digits
static int number(int value, int binary)
{
    if (binary)
    {
        return value;
    }
    int tens = value / 16, ones = value % 16;
    return tens < 10 && ones < 10 ? tens * 10 + ones : -1;
}

static void check_success(const struct rorthox_time *t)
{
    if (!(cmos.regs[RTC_STATUS_D] & RTC_STATUS_D_VALID))
    {
        broken("a time from a clock that lost power");
    }
    if (cmos.seen != 2 * REGISTERS)
    {
        broken("success with fewer than two reads");
    }
    for (int i = 0; i < 2 * REGISTERS; i++)
    {
        if (cmos.seen_reg[i] != fuzz_registers[i % REGISTERS] ||
            cmos.seen_val[i] != cmos.seen_val[i % REGISTERS])
        {
            broken("the last two reads did not follow each other or did not agree");
        }
    }
    const uint8_t *v = cmos.seen_val + REGISTERS;
    int binary = v[6] & RTC_STATUS_B_BINARY;
    int hour = number(v[2] & 0x7F, binary), pm = v[2] & 0x80;
    if (v[6] & RTC_STATUS_B_24_HOUR)
    {
        hour = pm ? -1 : hour;
    }
    else if (hour >= 1 && hour <= 12)
    {
        hour = (hour == 12 ? 0 : hour) + (pm ? 12 : 0);
    }
    else
    {
        hour = -1;
    }
    if (t->year < 2000 || t->year > 2099 || t->month < 1 || t->month > 12 || t->day < 1 || t->day > 31 ||
        t->hour > 23 || t->minute > 59 || t->second > 59 || t->reserved)
    {
        broken("a field out of range");
    }
    if (t->second != number(v[0], binary) || t->minute != number(v[1], binary) || t->hour != hour ||
        t->day != number(v[3], binary) || t->month != number(v[4], binary) ||
        t->year != 2000 + number(v[5], binary))
    {
        printf("fuzz rtc: got %d-%d-%d %d:%d:%d from %02x %02x %02x %02x %02x %02x B=%02x\n", t->year, t->month,
               t->day, t->hour, t->minute, t->second, v[5], v[4], v[3], v[2], v[1], v[0], v[6]);
        broken("a time the registers don't say");
    }
}

int LLVMFuzzerTestOneInput(const unsigned char *data, unsigned long size);

int LLVMFuzzerTestOneInput(const unsigned char *data, unsigned long size)
{
    unsigned char start[1 + REGISTERS] = {0x80, 0x00, 0x02, 0x01, 0x15, 0x11, 0x26, 0x02};
    for (unsigned long i = 0; i < size && i < sizeof(start); i++)
    {
        start[i] = data[i];
    }
    for (unsigned i = 0; i < sizeof(cmos.regs); i++)
    {
        cmos.regs[i] = 0;
    }
    cmos.regs[RTC_STATUS_D] = start[0];
    for (int i = 0; i < REGISTERS; i++)
    {
        cmos.regs[fuzz_registers[i]] = start[1 + i];
    }
    cmos.events = size > sizeof(start) ? data + sizeof(start) : data;
    cmos.nevents = size > sizeof(start) ? (size - sizeof(start)) / 4 : 0;
    cmos.next = 0;
    cmos.countdown = cmos.nevents ? event_wait(0) : 0;
    cmos.uip_reads = 0;
    cmos.uip_forever = 0;
    cmos.index = -1;
    cmos.reads = 0;
    cmos.seen = 0;

    struct rorthox_time out, before;
    unsigned char *bytes = (unsigned char *)&out;
    for (unsigned i = 0; i < sizeof(out); i++)
    {
        bytes[i] = 0xA5;
    }
    before = out;
    int res = rtc_read(&out);
    if (res == 0)
    {
        check_success(&out);
    }
    else if (res == -EIO)
    {
        const unsigned char *a = (const unsigned char *)&out, *b = (const unsigned char *)&before;
        for (unsigned i = 0; i < sizeof(out); i++)
        {
            if (a[i] != b[i])
            {
                broken("an error that wrote to the caller's buffer");
            }
        }
    }
    else
    {
        broken("a result other than 0 and -EIO");
    }
    return 0;
}
