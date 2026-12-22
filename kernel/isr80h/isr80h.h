#ifndef ISR80H_H
#define ISR80H_H
#include <stdint.h>
#include "config.h"

#ifdef __cplusplus
extern "C" {
#endif

struct syscall_args;

// Runs syscall args->nr for the current task with the arguments in args and returns its result
// (isr80h_handler).
intptr_t syscall_dispatch(const struct syscall_args *args);

// How many argument words each syscall takes, by number (0 for an empty slot).
extern const uint8_t syscall_nargs[SYSCALL_COUNT];

// The syscall the kernel is running, for the panic report: a number below SYSCALL_COUNT, or -1.
// isr80h_handler sets and clears it; a syscall that leaves through task_return leaves it set
// until the next syscall or interrupt from ring 3 replaces or clears it (interrupt.c).
extern int current_syscall;

// Clears current_syscall and its argument copy, for a syscall that ends its process (exit, a pledge
// kill) right before task_next: a panic in the idle loop then doesn't show the ended call as running.
void syscall_record_end(void);

#ifdef __cplusplus
}
#endif

#endif // !ISR80H_H
