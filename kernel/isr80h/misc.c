#include "syscall.h"
#include "idt/idt.h"
#include "task/task.h"
#include "task/process.h"
#include "kernel.h"
#include "status.h"
#include "string/string.h"
#include "include/kernel/tty.h"
#include "include/kernel/time/pit.h"
#include "include/kernel/time/rtc.h"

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
