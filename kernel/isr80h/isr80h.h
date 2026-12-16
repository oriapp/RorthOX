#ifndef ISR80H_H
#define ISR80H_H
#include <stdint.h>
#include "config.h"

#ifdef __cplusplus
extern "C" {
#endif

struct syscall_args;

// Runs syscall args->nr for the current task and returns its result (isr80h_handler). Fills
// args->arg with the syscall's arguments first.
intptr_t syscall_dispatch(struct syscall_args *args);

// How many argument words each syscall takes, by number (0 for an empty slot).
extern const uint8_t syscall_nargs[SYSCALL_COUNT];

// The syscall the kernel is running, for the panic report: a number below SYSCALL_COUNT, or -1.
// isr80h_handler sets and clears it; a syscall that leaves through task_return leaves it set
// until the next syscall or interrupt from ring 3 replaces or clears it (idt.c).
extern int current_syscall;

#ifdef __cplusplus
}
#endif

#endif // !ISR80H_H
