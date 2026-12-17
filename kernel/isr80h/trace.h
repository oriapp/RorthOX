#ifndef ISR80H_TRACE_H
#define ISR80H_TRACE_H

#include <stdint.h>
#include "include/kernel/kconfig.h"
#include "task/task.h"
#include "task/process.h"

struct syscall_args;

#if IS_ENABLED(CONFIG_SYSCALL_TRACE)

// Is the current process traced? The one test an untraced syscall pays.
static inline int trace_current(void)
{
    struct task *task = task_current();
    return task && task->process && task->process->traced;
}

// One kernel log line (info, subsystem "trace") before the call: its name and decoded arguments,
// for any number, also one without a handler. User memory is read only through the checked copy
// helpers; nothing here changes what the call sees.
void trace_enter(const struct syscall_args *args);
// One line after a call that returns: the result and the out arguments it wrote.
void trace_exit(const struct syscall_args *args, intptr_t result);
// Decides whether process, just loaded, is traced: its file name (after the last '/', any case)
// is the boot word's strace= name (boot_args_strace) or the name parent asked for with syscall
// 29. The new process inherits parent's request. parent is NULL for the first program.
void trace_process_start(struct process *process, const struct process *parent);

#else

// Without the tracer: nothing, also at -O0 (always_inline), so the build has no trace code.
static inline __attribute__((always_inline)) int trace_current(void)
{
    return 0;
}
static inline __attribute__((always_inline)) void trace_enter(const struct syscall_args *args)
{
}
static inline __attribute__((always_inline)) void trace_exit(const struct syscall_args *args, intptr_t result)
{
}
static inline __attribute__((always_inline)) void trace_process_start(struct process *process, const struct process *parent)
{
}

#endif

#endif // !ISR80H_TRACE_H
