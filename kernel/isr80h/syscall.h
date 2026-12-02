#ifndef ISR80H_SYSCALL_H
#define ISR80H_SYSCALL_H

#include <stddef.h>
#include <stdint.h>
#include "config.h"
#include "status.h"
#include "task/task.h"
#include "rorthox-syscall-kernel.h"

// A syscall handler is written as
//     SYSCALL_DEFINE2(file_open, struct user_ptr, path, int, mode) { ... }
// which defines sys_file_open(path, mode) and syscall_entry_file_open(), the function in the
// dispatch table: it reads the arguments from the caller's stack and returns the row's bad-args
// value from include/rorthox/syscalls.tbl when it can't. The argument count and types must match
// the table's row: the prototypes scripts/gen-syscalls.py writes from the table make a difference
// a compile error.
//
// Handlers run with IF=0, kernel CR3, on the TSS entry stack, after task_current_save_state().
// They may not block; a syscall that waits ends in a continuation (see sys_sleep).
//
// Results: a handler that returns gives its value to the caller through frame->eax (isr80h_handler).
// A handler that leaves through task_next()/task_return() instead never returns here; if its caller
// resumes later, the handler must set task->registers.eax first (sys_sleep sets 0). Today 6 and 7
// don't on success, so their caller resumes with eax = the syscall number (6 or 7).
// A handler that returns must return on the task that entered: frame belongs to that task.
//
// Arguments: a user pointer arrives as struct user_ptr (task.h). That covers top-level syscall
// arguments only; pointer fields inside copied ABI structs (command_argument.next,
// process_arguments.argv) stay raw and are only zeroed, followed through the copy functions, or
// written. A range check on a signed argument casts it to unsigned first, as in
// (uint32_t)mode > RORTHOX_FILE_APPEND, so a negative value is refused by the same check.

// Reads the first count words above the caller's saved esp (word i is argument i) and stops at
// the first one it can't read. The one place that knows how arguments are passed.
static inline int syscall_get_args(struct task *task, int count, uint32_t *words)
{
    for (int i = 0; i < count; i++)
    {
        int res = task_get_stack_item(task, i, &words[i]);
        if (res < 0)
        {
            return res;
        }
    }
    return 0;
}

// Every argument travels as one 32-bit stack word (4 bytes on i686; the host checks build 64-bit,
// where size_t is 8 bytes but still gets its value from one word).
#define SYSCALL_ARG_FITS(t) (sizeof(t) <= sizeof(uintptr_t))
#define SYSCALL_CHECK_NARGS(name, n) \
    _Static_assert(SYSCALL_NARGS_##name == (n), #name ": argument count differs from syscalls.tbl")
#define SYSCALL_WORDS_MESSAGE(name) #name ": every argument must be one 32-bit word"

// Reads n words or returns the row's bad-args value; w is the array the call reads from.
#define SYSCALL_FETCH(name, n) \
    uint32_t w[n]; \
    if (syscall_get_args(task_current(), n, w) < 0) \
    { \
        return SYSCALL_BAD_ARGS_##name; \
    }

// No stack read and no task lookup.
#define SYSCALL_DEFINE0(name) \
    SYSCALL_CHECK_NARGS(name, 0); \
    intptr_t syscall_entry_##name(void) \
    { \
        return sys_##name(); \
    } \
    intptr_t sys_##name(void)

#define SYSCALL_DEFINE1(name, t1, a1) \
    SYSCALL_CHECK_NARGS(name, 1); \
    _Static_assert(SYSCALL_ARG_FITS(t1), SYSCALL_WORDS_MESSAGE(name)); \
    intptr_t syscall_entry_##name(void) \
    { \
        SYSCALL_FETCH(name, 1) \
        return sys_##name((t1){ w[0] }); \
    } \
    intptr_t sys_##name(t1 a1)

#define SYSCALL_DEFINE2(name, t1, a1, t2, a2) \
    SYSCALL_CHECK_NARGS(name, 2); \
    _Static_assert(SYSCALL_ARG_FITS(t1) && SYSCALL_ARG_FITS(t2), SYSCALL_WORDS_MESSAGE(name)); \
    intptr_t syscall_entry_##name(void) \
    { \
        SYSCALL_FETCH(name, 2) \
        return sys_##name((t1){ w[0] }, (t2){ w[1] }); \
    } \
    intptr_t sys_##name(t1 a1, t2 a2)

#define SYSCALL_DEFINE3(name, t1, a1, t2, a2, t3, a3) \
    SYSCALL_CHECK_NARGS(name, 3); \
    _Static_assert(SYSCALL_ARG_FITS(t1) && SYSCALL_ARG_FITS(t2) && SYSCALL_ARG_FITS(t3), \
                   SYSCALL_WORDS_MESSAGE(name)); \
    intptr_t syscall_entry_##name(void) \
    { \
        SYSCALL_FETCH(name, 3) \
        return sys_##name((t1){ w[0] }, (t2){ w[1] }, (t3){ w[2] }); \
    } \
    intptr_t sys_##name(t1 a1, t2 a2, t3 a3)

#define SYSCALL_DEFINE4(name, t1, a1, t2, a2, t3, a3, t4, a4) \
    SYSCALL_CHECK_NARGS(name, 4); \
    _Static_assert(SYSCALL_ARG_FITS(t1) && SYSCALL_ARG_FITS(t2) && SYSCALL_ARG_FITS(t3) && \
                   SYSCALL_ARG_FITS(t4), SYSCALL_WORDS_MESSAGE(name)); \
    intptr_t syscall_entry_##name(void) \
    { \
        SYSCALL_FETCH(name, 4) \
        return sys_##name((t1){ w[0] }, (t2){ w[1] }, (t3){ w[2] }, (t4){ w[3] }); \
    } \
    intptr_t sys_##name(t1 a1, t2 a2, t3 a3, t4 a4)

#define SYSCALL_DEFINE5(name, t1, a1, t2, a2, t3, a3, t4, a4, t5, a5) \
    SYSCALL_CHECK_NARGS(name, 5); \
    _Static_assert(SYSCALL_ARG_FITS(t1) && SYSCALL_ARG_FITS(t2) && SYSCALL_ARG_FITS(t3) && \
                   SYSCALL_ARG_FITS(t4) && SYSCALL_ARG_FITS(t5), SYSCALL_WORDS_MESSAGE(name)); \
    intptr_t syscall_entry_##name(void) \
    { \
        SYSCALL_FETCH(name, 5) \
        return sys_##name((t1){ w[0] }, (t2){ w[1] }, (t3){ w[2] }, (t4){ w[3] }, (t5){ w[4] }); \
    } \
    intptr_t sys_##name(t1 a1, t2 a2, t3 a3, t4 a4, t5 a5)

#endif // !ISR80H_SYSCALL_H
