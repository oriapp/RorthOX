#include "syscall.h"
#include "idt/idt.h"
#include "task/task.h"
#include "task/process.h"
#include "kernel.h"
#include "status.h"
#include "string/string.h"
#include "include/kernel/tty.h"
#include "include/kernel/time/pit.h"

SYSCALL_DEFINE2(sum, int, a, int, b)
{
    // A 32-bit add that wraps, as it always did
    return (int32_t)((uint32_t)a + (uint32_t)b);
}

SYSCALL_DEFINE0(get_ticks)
{
    return pit_get_ticks();
}
