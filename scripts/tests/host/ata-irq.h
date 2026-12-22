/*
 * The part of the IDE port model that only IRQ mode needs, for disk-ata.c and disk-write.c
 * (include it after config.h and the model's own state). It stands in for what disk.c uses of the
 * rest of the kernel once disk_enable_interrupts() has run:
 *
 *   - pit_get_ticks() is a counter that only the halts advance.
 *   - IRQ_ON_AND_PAUSE() is one halt. The including file's drive_halt() says what the drive does
 *     meanwhile: with the IRQ arriving (HALT_IRQ) a busy drive finishes its current step; with only
 *     the timer (HALT_TICK: the drive's INTRQ never comes, as for the waits that have none on real
 *     drives) one tick of drive time passes. A halt that finds no step to finish costs a tick.
 *     A stale request (stale > 0) ends a halt at once, and the handler's Status read is all that
 *     happens: the kernel must read the status again and not take the wake for "ready".
 *   - wait_queue_block() (a disk wait blocking its task until IRQ 14 or the next tick) is one halt,
 *     for the one task there is (task_current()), which holds the filesystem lock.
 *   - The drive's INTRQ (ATA-6 6.3): the including file's drive model calls irq_intrq_raise() where the
 *     drive enters "interrupt pending" (a read block's DRQ, a write block after the first, a write's end,
 *     a flush's end, any error) and irq_status_read() for each 0x1F7 read. A 0x1F7 read with BSY=0 ends
 *     the pending state, a command write does too, a 0x3F6 read never does (CLEAR_QEMU: every 0x1F7 read
 *     does, as QEMU's ide_ioport_read). The PIC flavour says what a request does whose line dropped before
 *     the CPU took it: PIC_8259A loses it (the real chip answers with a spurious IRQ 15, so the waiter
 *     sleeps until the tick), PIC_QEMU keeps it latched (an immediate wake with nothing to read).
 *   - Every IRQ 14 that wakes the waiter runs ata_interrupt's 0x1F7 read first.
 *   - The master PIC's IRR bit 0, which the driver reads through pic_irq_requested(0), is "a tick is
 *     pending": tick_every makes one pend after every Kth block transferred (the tick that came while
 *     the CPU copied it). It is taken, and counted, when the wait opens IF, before IRQ 14 (IR0 outranks
 *     IR2), and it wakes the waiter (the wait's deadline is that tick).
 *   - task_yield() counts its calls (one task: it returns).
 *   - idt_register_interrupt_callback() and pic_unmask() record what the enable step opens: IRQ 14
 *     (slave input 6) after its callback was registered, at the vector of IRQ 14, and nothing else.
 *   - irq_callback_running() says whether the test pretends an IRQ callback is in service; PANIC()
 *     ends the case as passed when the test expects it (a disk wait inside a callback), else as failed.
 *
 * Until a case has started IRQ mode (irq.active) none of these may be called: the polling driver
 * doesn't use the timer, the halt or the interrupt controller.
 */
#ifndef HOST_ATA_IRQ_H
#define HOST_ATA_IRQ_H

#include <stdint.h>
#include "interrupt/interrupt.h"
#include "include/kernel/sys.h"
#include "include/kernel/time/pit.h"
#include "task/task.h"

// Status reads that fit in one timer tick of drive time (10 ms at about 1 us per read).
#define IRQ_TICK_READS 10000L
// A drive that never answers must be given up on after at least this long (the shortest wait is
// 10 s; some take 30 s) and at most this long.
#define IRQ_MIN_GIVE_UP_TICKS (10u * PIT_FREQUENCY_HZ)
#define IRQ_MAX_GIVE_UP_TICKS (120u * PIT_FREQUENCY_HZ)
// A failure that the drive shows must be taken at once: well inside one second.
#define IRQ_PROMPT_TICKS (1u * PIT_FREQUENCY_HZ)

enum
{
    HALT_IRQ,
    HALT_TICK
};

enum
{
    PIC_8259A, // a request whose line drops before the CPU takes it is lost
    PIC_QEMU   // it stays latched
};

enum
{
    CLEAR_SPEC, // a 0x1F7 read ends the pending INTRQ only with BSY=0
    CLEAR_QEMU  // every 0x1F7 read does
};

static struct
{
    int active;
    int mode;
    int stale;
    long halts;
    int pic, clear;   // PIC_*, CLEAR_*
    int intrq;        // the drive is in "interrupt pending"
    int latched;      // the slave PIC holds a request for IRQ 14
    int tick_pending; // master IRR bit 0
    int tick_every;   // a tick pends after every Kth block transferred (0: never)
    long blocks;      // blocks transferred since the case began counting
    long waits;       // waits that blocked (wait_queue_block calls)
    long yields;      // task_yield calls
    long spurious;    // requests the 8259A lost and answered with IRQ 15
    uint32_t ticks, start;
    int in_callback;
    int panic_expected;
    int registered_vector; // -1: none yet
    int unmasked_line;     // -1: none yet
    int unmasked_calls;
    int registered_first; // the callback was registered before the line was opened
    unsigned char devctl;
    int devctl_writes;
} irq = {.registered_vector = -1, .unmasked_line = -1};

// Defined by the including file. arrives: the drive's INTRQ comes with this halt. Returns 1 if
// the drive moved on because of it (no tick passes then).
static int drive_halt(int arrives);

static void __attribute__((noreturn)) irq_mode_misused(const char *what)
{
    printf("    %s called while the disk polls\n", what);
    fflush(0);
    _exit(4);
}

uint32_t pit_get_ticks(void)
{
    if (!irq.active)
    {
        irq_mode_misused("pit_get_ticks");
    }
    return irq.ticks;
}

// The drive enters or leaves "interrupt pending". The line is raised only with nIEN clear.
static void irq_intrq_raise(void)
{
    if (!(irq.devctl & 0x02))
    {
        irq.intrq = 1;
        irq.latched = 1;
    }
}

static void irq_intrq_clear(void)
{
    irq.intrq = 0;
    if (irq.pic == PIC_8259A && irq.latched)
    {
        irq.latched = 0;
        irq.spurious++;
    }
}

// The model's insb for 0x1F7 calls this with the status it returns; a command write calls
// irq_intrq_clear() directly.
static void irq_status_read(unsigned char status)
{
    if (irq.clear == CLEAR_QEMU || !(status & 0x80))
    {
        irq_intrq_clear();
    }
}

// One block was transferred (a sector read or written).
static void irq_block_done(void)
{
    irq.blocks++;
    if (irq.tick_every && irq.blocks % irq.tick_every == 0)
    {
        irq.tick_pending = 1;
    }
}

unsigned char insb(unsigned short port);

// Interrupts open with the task waiting: the pending tick comes first and wakes it; IRQ 14 follows
// when its request is there (ata_interrupt reads Status first); with neither, the CPU halts until
// the drive finishes its step (HALT_IRQ) or the next tick.
static void irq_halt(void)
{
    int woken = 0;
    irq.halts++;
    if (irq.tick_pending)
    {
        irq.tick_pending = 0;
        irq.ticks++;
        woken = 1;
    }
    if (irq.stale > 0)
    {
        irq.stale--;
        (void)insb(0x1F7);
        return;
    }
    if (!irq.latched && !woken && irq.mode == HALT_IRQ && drive_halt(1))
    {
        // The drive finished its step: drive_halt raised INTRQ.
        woken = 1;
    }
    if (irq.latched)
    {
        irq.latched = 0;
        (void)insb(0x1F7);
        woken = 1;
    }
    if (!woken)
    {
        irq.ticks++;
        drive_halt(0);
    }
}

void IRQ_ON_AND_PAUSE(void)
{
    if (!irq.active)
    {
        irq_mode_misused("IRQ_ON_AND_PAUSE");
    }
    irq_halt();
}

// pic.c's reader of the IRR bit of one line. Only two requests exist here: the tick (IRQ 0) and IRQ 14.
int pic_irq_requested(int line)
{
    if (!irq.active)
    {
        irq_mode_misused("pic_irq_requested");
    }
    return line == 0 ? irq.tick_pending : line == 14 ? irq.latched
                                                     : 0;
}

// There is no cycle counter here: the test hook that slows ata_pause (ata_slow_kcycles, off) does nothing.
uint32_t ata_slow_kcycles;

int arch_cycles(uint64_t *cycles)
{
    return 0;
}

// The kernel's yield: other tasks run, this one comes back. There is no other task here.
void task_yield(void)
{
    if (!irq.active)
    {
        irq_mode_misused("task_yield");
    }
    irq.yields++;
}

// Forget what the enable step left pending, as the case starts.
static void irq_reset_pending(void)
{
    irq.intrq = irq.latched = irq.tick_pending = 0;
    irq.blocks = irq.waits = irq.yields = irq.spurious = 0;
}

// A disk wait in IRQ mode blocks its task until IRQ 14 or the next tick (a deadline of now + 1)
// while other tasks run; here that is one halt. The driver blocks only as the current task, holding
// the filesystem lock, with nobody else waiting for the drive.
static struct task *irq_task(void)
{
    static char task[1];
    return (struct task *)task;
}

struct task *task_current(void)
{
    if (!irq.active)
    {
        irq_mode_misused("task_current");
    }
    return irq_task();
}

int fs_lock_held_by(const struct task *task)
{
    return task == irq_task();
}

// Only the wait with no task asks for the lock's owner, and here there is always a task.
struct task *fs_lock_owner(int *depth)
{
    printf("    the disk wait looked for a lock held with no task\n");
    fflush(0);
    _exit(4);
}

int wait_queue_block(struct wait_queue *queue, const uint32_t *deadline)
{
    if (!irq.active)
    {
        irq_mode_misused("wait_queue_block");
    }
    if (!deadline || *deadline != irq.ticks + 1 || queue->head)
    {
        printf("    the disk wait blocked without a deadline of the next tick, or behind another waiter\n");
        fflush(0);
        _exit(4);
    }
    irq.waits++;
    irq_halt();
    return WAIT_WOKEN;
}

// IRQ 14's callback (ata_interrupt) is registered but never called here: nobody is woken.
struct task *wake_up_one(struct wait_queue *queue)
{
    return 0;
}

void pic_send_eoi(int interrupt)
{
    irq_mode_misused("pic_send_eoi");
}

void irq_callback_abandon(void)
{
    irq_mode_misused("irq_callback_abandon");
}

void task_resume(struct task *next)
{
    irq_mode_misused("task_resume");
}

int irqs_disabled(void)
{
    if (!irq.active)
    {
        irq_mode_misused("irqs_disabled");
    }
    return 1;
}

int irq_callback_running(void)
{
    if (!irq.active)
    {
        irq_mode_misused("irq_callback_running");
    }
    return irq.in_callback;
}

void PANIC(const char *msg, const char *file, int line)
{
    if (!irq.active)
    {
        irq_mode_misused(msg);
    }
    fflush(0);
    if (irq.panic_expected)
    {
        _exit(0);
    }
    printf("    PANIC in the driver: %s\n", msg);
    fflush(0);
    _exit(4);
}

int idt_register_interrupt_callback(int interrupt, INTERRUPT_CALLBACK_FUNCTION interrupt_callback)
{
    if (!irq.active)
    {
        irq_mode_misused("idt_register_interrupt_callback");
    }
    irq.registered_vector = interrupt;
    return 0;
}

void pic_unmask(int line)
{
    if (!irq.active)
    {
        irq_mode_misused("pic_unmask");
    }
    irq.unmasked_calls++;
    irq.unmasked_line = line;
    irq.registered_first = irq.registered_vector >= 0;
}

// Device Control (0x3F6) writes, for the model's outb.
static int irq_port_out(unsigned short port, unsigned char value)
{
    if (port == 0x3F6)
    {
        irq.devctl = value;
        irq.devctl_writes++;
        return 1;
    }
    return 0;
}

// The elapsed time of a wait that ended in -EIO on a dead drive, in ticks, wrapping like the counter.
static int gave_up_in_time(const char *what)
{
    uint32_t elapsed = irq.ticks - irq.start;
    if (elapsed < IRQ_MIN_GIVE_UP_TICKS || elapsed > IRQ_MAX_GIVE_UP_TICKS)
    {
        printf("    %s: gave up after %u ticks, expected between %u and %u\n", what, elapsed,
               IRQ_MIN_GIVE_UP_TICKS, IRQ_MAX_GIVE_UP_TICKS);
        return 0;
    }
    return 1;
}

// After disk_enable_interrupts(): IRQ 14 (slave input 6) opened once, after its callback was
// registered at its vector, the drive's interrupt enabled (nIEN clear) and no reset (SRST clear).
static int enable_step_ok(const char *what)
{
    if (irq.unmasked_calls != 1 || irq.unmasked_line != 14)
    {
        printf("    %s: the enable step opened %d line(s), the last one IRQ %d, expected IRQ 14 only\n", what,
               irq.unmasked_calls, irq.unmasked_line);
        return 0;
    }
    if (!irq.registered_first || irq.registered_vector != RORTHOX_PIC_SLAVE_VECTOR_BASE + 6)
    {
        printf("    %s: callback registered at vector %d (before the unmask: %d), expected %d first\n", what,
               irq.registered_vector, irq.registered_first, RORTHOX_PIC_SLAVE_VECTOR_BASE + 6);
        return 0;
    }
    if (!irq.devctl_writes || (irq.devctl & 0x06))
    {
        printf("    %s: Device Control %02x (%d writes): nIEN or SRST set, or never written\n", what,
               irq.devctl, irq.devctl_writes);
        return 0;
    }
    return 1;
}

// ---- Checks for the INTRQ rules, with the same scenarios for reads and writes ----

// The four ways the hardware can differ (PIC flavour x which Status reads end INTRQ): a case runs in
// each. Set before irq_begin().
static void irq_flavour(int which)
{
    irq.pic = (which & 1) ? PIC_QEMU : PIC_8259A;
    irq.clear = (which & 2) ? CLEAR_QEMU : CLEAR_SPEC;
}

// FLAVOURS(fn) makes fn_0 .. fn_3 from int fn(int which); FLAVOUR_CASES lists them.
#define FLAVOURS(fn)        \
    static int fn##_0(void) \
    {                       \
        return fn(0);       \
    }                       \
    static int fn##_1(void) \
    {                       \
        return fn(1);       \
    }                       \
    static int fn##_2(void) \
    {                       \
        return fn(2);       \
    }                       \
    static int fn##_3(void) \
    {                       \
        return fn(3);       \
    }
#define FLAVOUR_CASES(name, fn)                                                                                             \
    {name " (8259A, spec clear)", fn##_0}, {name " (QEMU PIC, spec clear)", fn##_1}, {name " (8259A, QEMU clear)", fn##_2}, \
    {                                                                                                                       \
        name " (QEMU PIC, QEMU clear)", fn##_3                                                                              \
    }

// Every INTRQ wait of a transfer whose blocks are ready at once blocked until its INTRQ: at least
// min_waits waits, and (8259A) no tick: a Status read before the wait would have ended the pending
// INTRQ, the request would have been lost and only the tick woken the waiter.
static int irq_waits_ok(const char *what, long min_waits)
{
    if (irq.waits < min_waits)
    {
        printf("    %s: %ld waits blocked, expected at least %ld\n", what, irq.waits, min_waits);
        return 0;
    }
    if (irq.pic == PIC_8259A && (irq.ticks != irq.start || irq.spurious != 0))
    {
        printf("    %s: %u ticks passed (%ld lost requests): a wait was woken by the tick, not by its INTRQ\n", what,
               irq.ticks - irq.start, irq.spurious);
        return 0;
    }
    return 1;
}

// A tick pended after every few blocks. The waiter that had the tick pending when it blocked yields
// once for it, wherever the drive was: yields == the ticks the waits counted, and there were some.
static int irq_yield_ok(const char *what, long min_ticks)
{
    long ticks = (long)(irq.ticks - irq.start);
    if (ticks < min_ticks || irq.yields != ticks)
    {
        printf("    %s: %ld yields for %ld ticks counted in the waits (expected one each, at least %ld)\n", what,
               irq.yields, ticks, min_ticks);
        return 0;
    }
    return 1;
}

// Ticks that came while the task slept (the drive was busy, nothing pended) are other tasks' time.
static int irq_no_yield_ok(const char *what, long min_ticks)
{
    long ticks = (long)(irq.ticks - irq.start);
    if (ticks < min_ticks || irq.yields)
    {
        printf("    %s: %ld yields, %ld ticks (expected none, and at least %ld ticks)\n", what, irq.yields, ticks,
               min_ticks);
        return 0;
    }
    return 1;
}

#endif
