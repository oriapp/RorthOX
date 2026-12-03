#ifndef ISR80H_H
#define ISR80H_H
#include <stdint.h>
#include "config.h"

#ifdef __cplusplus
extern "C" {
#endif

// Runs syscall <number> for the current task and returns its result (isr80h_handler).
intptr_t syscall_dispatch(int number);

// The syscall the kernel is running, for the panic report: a number below SYSCALL_COUNT, or -1.
// isr80h_handler sets and clears it; a syscall that leaves through task_return leaves it set
// until the next syscall or interrupt from ring 3 replaces or clears it (idt.c).
extern int current_syscall;

#ifdef __cplusplus
}
#endif

#endif // !ISR80H_H
