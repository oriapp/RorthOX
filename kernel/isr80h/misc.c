#include "syscall.h"
#include "interrupt/interrupt.h"
#include "task/task.h"
#include "task/process.h"
#include "kernel.h"
#include "status.h"
#include "string/string.h"
#include "include/kernel/tty.h"
#include "include/kernel/time/pit.h"
#include "include/kernel/time/rtc.h"
#include "rorthox/irq.h"

SYSCALL_DEFINE2(sum, int, a, int, b)
{
    // A 32-bit add that wraps, as it always did
    return (int32_t)((uint32_t)a + (uint32_t)b);
}

SYSCALL_DEFINE0(get_ticks)
{
    return pit_get_ticks();
}

SYSCALL_DEFINE1(get_time, struct user_ptr, address)
{
    struct task *task = task_current();
    struct rorthox_time time;
    // The whole buffer is checked before the clock is read: on any error nothing is written
    int res = task_validate_user_span(task, address, sizeof(time), 1);
    if (res < 0)
    {
        return res;
    }
    res = rtc_read(&time);
    if (res < 0)
    {
        return res;
    }
    return task_copy_to_user(task, address, &time, sizeof(time));
}

// Whole counters only, at most RORTHOX_IRQ_LINES of them: the bytes checked are the bytes
// written, so a size larger than the buffer is fine and a buffer the process can't write gets
// nothing. The copy comes from a full snapshot taken with IF=0, one instant for all lines.
SYSCALL_DEFINE2(irq_counts, struct user_ptr, counts, unsigned int, size)
{
    struct task *task = task_current();
    uint32_t lines = size / sizeof(uint32_t);
    if (lines > RORTHOX_IRQ_LINES)
    {
        lines = RORTHOX_IRQ_LINES;
    }
    if (lines == 0)
    {
        return -EINVARG;
    }
    int res = task_validate_user_span(task, counts, lines * sizeof(uint32_t), 1);
    if (res < 0)
    {
        return res;
    }
    uint32_t snapshot[RORTHOX_IRQ_LINES];
    pic_irq_counts(snapshot);
    res = task_copy_to_user(task, counts, snapshot, lines * sizeof(uint32_t));
    if (res < 0)
    {
        return res;
    }
    return RORTHOX_IRQ_LINES;
}
