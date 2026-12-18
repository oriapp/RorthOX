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
 *     A stale request (stale > 0) ends a halt at once with nothing changed: the kernel must read the
 *     status again and not take the wake for "ready".
 *   - wait_queue_block() (a disk wait blocking its task until IRQ 14 or the next tick) is one halt,
 *     for the one task there is (task_current()), which holds the filesystem lock.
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
#include "idt/idt.h"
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

static struct
{
    int active;
    int mode;
    int stale;
    long halts;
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

void IRQ_ON_AND_PAUSE(void)
{
    if (!irq.active)
    {
        irq_mode_misused("IRQ_ON_AND_PAUSE");
    }
    irq.halts++;
    if (irq.stale > 0)
    {
        irq.stale--;
        return;
    }
    if (!drive_halt(irq.mode == HALT_IRQ))
    {
        irq.ticks++;
    }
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
    IRQ_ON_AND_PAUSE();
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

#endif
