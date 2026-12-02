#include "syscall.h"
#include "task/task.h"
#include "task/process.h"
#include "kernel.h"
#include <stddef.h>

SYSCALL_DEFINE1(malloc, size_t, size)
{
    return (intptr_t)process_malloc(task_current()->process, size);
}

SYSCALL_DEFINE1(free, struct user_ptr, address)
{
    // process_free only acts on an address equal to one of the process's allocations; it never
    // reads through the user's word.
    process_free(task_current()->process, (void*)address.addr);
    return 0;
}
