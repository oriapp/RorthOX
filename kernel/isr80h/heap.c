#include "syscall.h"
#include "task/task.h"
#include "task/process.h"
#include "kernel.h"
#include <stddef.h>

SYSCALL_DEFINE1(malloc, size_t, size)
{
    void *ptr = process_malloc(task_current()->process, size);
    return ptr ? (intptr_t)process_user_address(ptr) : 0;
}

SYSCALL_DEFINE1(free, struct user_ptr, address)
{
    // process_free only acts on an address equal to the user address of one of the process's
    // allocations; it never reads through the user's word.
    process_free(task_current()->process, address.addr);
    return 0;
}
