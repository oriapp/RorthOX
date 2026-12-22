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
// which defines sys_file_open(path, mode) and syscall_entry_file_open(args), the function in the
// dispatch table: it takes the arguments from args->arg[] (one word each, two for a 64-bit
// argument; see SYSCALL_ARG_FITS) and calls
// sys_file_open() with them. The argument count and types must match the table's row: the
// prototypes scripts/gen-syscalls.py writes from the table make a difference a compile error.
//
// Where the words come from is the architecture's business, in kernel/arch/<arch>/syscall.c
// (arch_syscall_args below). On i686 a program puts the number in eax and argument words 1-6 in ebx,
// ecx, edx, esi, edi, ebp, and gets the result in eax; every other general register comes back
// as it was. The kernel never reads the user stack for an argument, so a bad esp can't make an
// argument unreadable.
//
// Handlers run with IF=0, kernel CR3, on the calling task's kernel stack, after task_current_save_state().
// A handler may block inside the kernel (task_block): today on the filesystem lock and in a disk
// wait. Other tasks run meanwhile, and the handler goes on where it stopped, on its own kernel
// stack with its frame and locals as they were, but anything another task can change may have
// changed. A process's own mappings, handles and allocations change only through its own
// syscalls or its end, so a handler may rely on them across a block. A syscall that waits for
// an event (sleep, a key) ends in a continuation instead (see sys_sleep): it gives up its kernel
// stack and resumes in ring 3.
//
// Results: a handler that returns gives its value to the caller through arch_syscall_set_return()
// (isr80h_handler).
// A handler that leaves through task_next()/task_return() instead never returns here; if its caller
// resumes later, the handler must set its result first with arch_task_set_return() (sys_sleep sets
// 0; sys_getkey_wait sets 0 and keyboard_push the key). Today 6 and 7
// don't on success, so their caller resumes with eax = the syscall number (6 or 7).
// A handler that returns must return on the task that entered: frame belongs to that task.
//
// Arguments: a user pointer arrives as struct user_ptr (task.h). That covers top-level syscall
// arguments only; pointer fields inside copied ABI structs (command_argument.user_next,
// process_arguments.argv) are user_addr_t and are only zeroed, followed through the copy
// functions, or written. A range check on a signed argument casts it to unsigned first, as in
// (uint32_t)mode > RORTHOX_FILE_APPEND, so a negative value is refused by the same check.

// The number and the arguments of one syscall, as syscall_dispatch() hands them to an entry.
struct syscall_args
{
    uintptr_t nr;
    uintptr_t arg[SYSCALL_MAX_ARGS];
};
_Static_assert(SYSCALL_MAX_ARGS == 6, "struct syscall_args holds six argument words");

// A copy of the syscall the kernel is running, for the panic report: isr80h_dispatch (interrupt.c) fills
// it, and nr is -1 wherever current_syscall is cleared. The report prints the words only while nr
// equals current_syscall, so it never shows another call's words. They are the words the program
// passed; the report never reads user memory through them.
struct syscall_snapshot
{
    int nr;
    uintptr_t arg[SYSCALL_MAX_ARGS];
};
extern struct syscall_snapshot current_syscall_args;

// The panic report's record of the running syscall (current_syscall and its argument copy). A task
// that blocks inside a syscall keeps its own (task_block): the tasks that run meanwhile replace it.
struct syscall_record
{
    int nr;
    struct syscall_snapshot args;
};
void syscall_record_save(struct syscall_record *record);
void syscall_record_restore(const struct syscall_record *record);

// The per-arch interface (kernel/arch/<arch>/syscall.c). The first two read or write the interrupt
// frame only, never user memory or task->registers.
struct interrupt_frame;
// The number and all SYSCALL_MAX_ARGS argument words of the syscall that made frame.
void arch_syscall_args(const struct interrupt_frame *frame, struct syscall_args *args);
// Puts value where the caller finds the result when it resumes from frame.
void arch_syscall_set_return(struct interrupt_frame *frame, intptr_t value);
// Puts value where a task that waits finds its syscall's result when it resumes from its saved
// registers (task_return). Only for a task whose registers are saved and that resumes through
// task_return with no register save in between: a task in a wait state, or the current task
// inside its own syscall (frame saved, IF=0) right before it gives up the CPU. A task running in
// ring 3 gets its registers saved again at its next interrupt, which overwrites the value.
void arch_task_set_return(struct task *task, intptr_t value);

// Every argument fills whole words (scripts/gen-syscalls.py): one word, 4 bytes on i686, or two
// for int64_t and uint64_t, low word first, the order of Linux i386. SYSCALL_ARG_<name>_<i>(args)
// is argument i of the row as the entry passes it on. A one-word type may be narrower than its
// word (char), and the 64-bit host checks keep a word in an 8-byte uintptr_t; a wider argument's
// type must be exactly as big as its words, so a handler that takes it as a smaller type doesn't
// compile. A handler that narrows a 64-bit argument checks the whole value first: a range check
// on the low word alone lets the high word through.
#define SYSCALL_ARG_FITS(t, name, i) \
    (SYSCALL_ARG_BYTES_##name##_##i > SYSCALL_WORD_BYTES ? sizeof(t) == SYSCALL_ARG_BYTES_##name##_##i \
                                                         : sizeof(t) <= sizeof(uintptr_t))
#define SYSCALL_ARG(t, name, i) (t){ SYSCALL_ARG_##name##_##i(args) }
#define SYSCALL_CHECK_NARGS(name, n) \
    _Static_assert(SYSCALL_NARGS_##name == (n), #name ": argument count differs from syscalls.tbl")
#define SYSCALL_WORDS_MESSAGE(name) #name ": every argument must fill its words"

// args is not used.
#define SYSCALL_DEFINE0(name) \
    SYSCALL_CHECK_NARGS(name, 0); \
    intptr_t syscall_entry_##name(const struct syscall_args *args) \
    { \
        return sys_##name(); \
    } \
    intptr_t sys_##name(void)

#define SYSCALL_DEFINE1(name, t1, a1) \
    SYSCALL_CHECK_NARGS(name, 1); \
    _Static_assert(SYSCALL_ARG_FITS(t1, name, 0), SYSCALL_WORDS_MESSAGE(name)); \
    intptr_t syscall_entry_##name(const struct syscall_args *args) \
    { \
        return sys_##name(SYSCALL_ARG(t1, name, 0)); \
    } \
    intptr_t sys_##name(t1 a1)

#define SYSCALL_DEFINE2(name, t1, a1, t2, a2) \
    SYSCALL_CHECK_NARGS(name, 2); \
    _Static_assert(SYSCALL_ARG_FITS(t1, name, 0) && SYSCALL_ARG_FITS(t2, name, 1), SYSCALL_WORDS_MESSAGE(name)); \
    intptr_t syscall_entry_##name(const struct syscall_args *args) \
    { \
        return sys_##name(SYSCALL_ARG(t1, name, 0), SYSCALL_ARG(t2, name, 1)); \
    } \
    intptr_t sys_##name(t1 a1, t2 a2)

#define SYSCALL_DEFINE3(name, t1, a1, t2, a2, t3, a3) \
    SYSCALL_CHECK_NARGS(name, 3); \
    _Static_assert(SYSCALL_ARG_FITS(t1, name, 0) && SYSCALL_ARG_FITS(t2, name, 1) && \
                   SYSCALL_ARG_FITS(t3, name, 2), SYSCALL_WORDS_MESSAGE(name)); \
    intptr_t syscall_entry_##name(const struct syscall_args *args) \
    { \
        return sys_##name(SYSCALL_ARG(t1, name, 0), SYSCALL_ARG(t2, name, 1), SYSCALL_ARG(t3, name, 2)); \
    } \
    intptr_t sys_##name(t1 a1, t2 a2, t3 a3)

#define SYSCALL_DEFINE4(name, t1, a1, t2, a2, t3, a3, t4, a4) \
    SYSCALL_CHECK_NARGS(name, 4); \
    _Static_assert(SYSCALL_ARG_FITS(t1, name, 0) && SYSCALL_ARG_FITS(t2, name, 1) && \
                   SYSCALL_ARG_FITS(t3, name, 2) && SYSCALL_ARG_FITS(t4, name, 3), SYSCALL_WORDS_MESSAGE(name)); \
    intptr_t syscall_entry_##name(const struct syscall_args *args) \
    { \
        return sys_##name(SYSCALL_ARG(t1, name, 0), SYSCALL_ARG(t2, name, 1), SYSCALL_ARG(t3, name, 2), \
                          SYSCALL_ARG(t4, name, 3)); \
    } \
    intptr_t sys_##name(t1 a1, t2 a2, t3 a3, t4 a4)

#define SYSCALL_DEFINE5(name, t1, a1, t2, a2, t3, a3, t4, a4, t5, a5) \
    SYSCALL_CHECK_NARGS(name, 5); \
    _Static_assert(SYSCALL_ARG_FITS(t1, name, 0) && SYSCALL_ARG_FITS(t2, name, 1) && \
                   SYSCALL_ARG_FITS(t3, name, 2) && SYSCALL_ARG_FITS(t4, name, 3) && \
                   SYSCALL_ARG_FITS(t5, name, 4), SYSCALL_WORDS_MESSAGE(name)); \
    intptr_t syscall_entry_##name(const struct syscall_args *args) \
    { \
        return sys_##name(SYSCALL_ARG(t1, name, 0), SYSCALL_ARG(t2, name, 1), SYSCALL_ARG(t3, name, 2), \
                          SYSCALL_ARG(t4, name, 3), SYSCALL_ARG(t5, name, 4)); \
    } \
    intptr_t sys_##name(t1 a1, t2 a2, t3 a3, t4 a4, t5 a5)

#define SYSCALL_DEFINE6(name, t1, a1, t2, a2, t3, a3, t4, a4, t5, a5, t6, a6) \
    SYSCALL_CHECK_NARGS(name, 6); \
    _Static_assert(SYSCALL_ARG_FITS(t1, name, 0) && SYSCALL_ARG_FITS(t2, name, 1) && \
                   SYSCALL_ARG_FITS(t3, name, 2) && SYSCALL_ARG_FITS(t4, name, 3) && \
                   SYSCALL_ARG_FITS(t5, name, 4) && SYSCALL_ARG_FITS(t6, name, 5), SYSCALL_WORDS_MESSAGE(name)); \
    intptr_t syscall_entry_##name(const struct syscall_args *args) \
    { \
        return sys_##name(SYSCALL_ARG(t1, name, 0), SYSCALL_ARG(t2, name, 1), SYSCALL_ARG(t3, name, 2), \
                          SYSCALL_ARG(t4, name, 3), SYSCALL_ARG(t5, name, 4), SYSCALL_ARG(t6, name, 5)); \
    } \
    intptr_t sys_##name(t1 a1, t2 a2, t3 a3, t4 a4, t5 a5, t6 a6)

#endif // !ISR80H_SYSCALL_H
