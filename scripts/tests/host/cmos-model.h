/*
 * A fake CMOS clock (MC146818 on ports 0x70/0x71) for host checks and the rtc fuzz target that
 * include the real kernel/time/rtc/rtc.c first. It answers the reader's port accesses from a
 * register file the case fills, and checks the rules every access must keep.
 *
 * Registers: 0x00 second, 0x02 minute, 0x04 hour, 0x07 day, 0x08 month, 0x09 year, 0x0A status A
 * (bit 7 UIP), 0x0B status B (bit 1: 24 hours, bit 2: binary), 0x0D status D (bit 7 VRT). A read
 * of 0x0A shows UIP while cmos.uip_left counts down (or cmos.uip_stuck is set); at that time the
 * time bytes are not valid and read as 0xFF. cmos.rise_at makes UIP rise (for rise_polls reads of
 * 0x0A, -1 = for good) at the first read of 0x0A after that many time bytes were read, which is
 * the end of a pass (a rise in the middle of a pass can't be seen by the reader).
 * cmos.hook is called on every read of a time byte or of register B (before it is answered) with the register,
 * so a case can change the registers between two reads, like a clock that ticks over.
 *
 * Rules checked on every access (counters in cmos, 0 when kept):
 *   bad_access   a write to port 0x71 (the data port is never written: that would set the clock)
 *                or to any other port than 0x70, a read of any other port than 0x71, an index
 *                with bit 7 set (NMI disable) or above 0x7F
 *   update_read  a time byte (0x00 .. 0x09 as listed, or 0x0B) read while UIP was set: after the
 *                last read of 0x0A showed it, or while the update was really running
 *   run_unchecked a run of reads of the time bytes and register B that does not follow a read of
 *                0x0A that showed UIP clear (the reader must wait for UIP before every pass)
 * cmos.limit is the most reads of port 0x71 a case allows; one more ends the process with status 1
 * (a reader that never gives up).
 */
#ifndef HOST_CMOS_MODEL_H
#define HOST_CMOS_MODEL_H

#include <stdint.h>

#define CMOS_SECOND 0x00
#define CMOS_MINUTE 0x02
#define CMOS_HOUR 0x04
#define CMOS_DAY 0x07
#define CMOS_MONTH 0x08
#define CMOS_YEAR 0x09
#define CMOS_A 0x0A
#define CMOS_B 0x0B
#define CMOS_D 0x0D

static struct
{
    uint8_t reg[128];
    uint8_t index;
    long reads; // every read of port 0x71
    long a_reads;
    long time_reads; // reads of the six time bytes
    long b_reads;
    long sec_reads; // reads of the second: one per pass
    long limit;
    int uip_left; // the next reads of 0x0A show UIP
    int uip_stuck;
    long rise_at; // UIP rises when time_reads reaches this (0 = never)
    int rise_polls;
    int rise_pending;
    int last_uip; // what the last read of 0x0A showed
    int a_clear;  // the last access of the run rule was a read of 0x0A with UIP clear
    int in_run;
    void (*hook)(int reg);
    int bad_access, update_read, run_unchecked;
} cmos;

void outb(unsigned short port, unsigned char val);
unsigned char insb(unsigned short port);

static int cmos_is_time(unsigned reg)
{
    return reg == CMOS_SECOND || reg == CMOS_MINUTE || reg == CMOS_HOUR || reg == CMOS_DAY || reg == CMOS_MONTH ||
           reg == CMOS_YEAR;
}

static int cmos_uip_now(void)
{
    return cmos.uip_stuck || cmos.uip_left > 0;
}

static int cmos_rules_kept(void)
{
    return !cmos.bad_access && !cmos.update_read && !cmos.run_unchecked;
}

// A new run of the model: registers as given in <regs> (NULL: all zero), counters and rules cleared
static void cmos_reset(const uint8_t *regs)
{
    for (unsigned i = 0; i < sizeof(cmos.reg); i++)
    {
        cmos.reg[i] = regs ? regs[i] : 0;
    }
    cmos.index = 0;
    cmos.reads = cmos.a_reads = cmos.time_reads = cmos.b_reads = cmos.sec_reads = 0;
    cmos.limit = 1000;
    cmos.uip_left = cmos.uip_stuck = cmos.rise_polls = 0;
    cmos.rise_at = cmos.rise_pending = 0;
    cmos.last_uip = cmos.a_clear = cmos.in_run = 0;
    cmos.hook = 0;
    cmos.bad_access = cmos.update_read = cmos.run_unchecked = 0;
}

void outb(unsigned short port, unsigned char val)
{
    if (port != 0x70 || (val & 0x80) || val > 0x7F)
    {
        cmos.bad_access++;
        return;
    }
    cmos.index = val;
}

unsigned char insb(unsigned short port)
{
    unsigned reg = cmos.index;
    if (port != 0x71)
    {
        cmos.bad_access++;
        return 0xFF;
    }
    if (++cmos.reads > cmos.limit)
    {
        printf("  not ok: more than %ld reads of the CMOS data port, the reader does not stop\n", cmos.limit);
        fflush(0);
        _exit(1);
    }
    if (reg == CMOS_A)
    {
        cmos.a_reads++;
        if (cmos.rise_pending)
        {
            cmos.rise_pending = 0;
            cmos.uip_stuck = cmos.rise_polls < 0;
            cmos.uip_left = cmos.rise_polls > 0 ? cmos.rise_polls : 0;
        }
        int uip = cmos_uip_now();
        if (!cmos.uip_stuck && cmos.uip_left > 0)
        {
            cmos.uip_left--;
        }
        cmos.last_uip = uip;
        cmos.a_clear = !uip;
        cmos.in_run = 0;
        return (cmos.reg[CMOS_A] & 0x7F) | (uip ? 0x80 : 0);
    }
    if (cmos_is_time(reg) || reg == CMOS_B)
    {
        if (!cmos.in_run)
        {
            if (!cmos.a_clear)
            {
                cmos.run_unchecked++;
            }
            cmos.in_run = 1;
            cmos.a_clear = 0;
        }
        if (cmos_is_time(reg))
        {
            cmos.time_reads++;
            if (reg == CMOS_SECOND)
            {
                cmos.sec_reads++;
            }
            if (cmos.hook)
            {
                cmos.hook(reg);
            }
        }
        else
        {
            cmos.b_reads++;
            if (cmos.hook)
            {
                cmos.hook(reg);
            }
        }
        int updating = cmos_uip_now();
        if (cmos.last_uip || updating)
        {
            cmos.update_read++;
        }
        unsigned char value = updating ? 0xFF : cmos.reg[reg];
        if (cmos.rise_at && cmos.time_reads >= cmos.rise_at)
        {
            cmos.rise_at = 0;
            cmos.rise_pending = 1;
        }
        return value;
    }
    return cmos.reg[reg];
}

#endif
