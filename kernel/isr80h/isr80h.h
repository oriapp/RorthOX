#ifndef ISR80H_H
#define ISR80H_H
#include <stdint.h>
#include "config.h"

#ifdef __cplusplus
extern "C" {
#endif

// Runs syscall <number> for the current task and returns its result (isr80h_handler).
intptr_t syscall_dispatch(int number);

#ifdef __cplusplus
}
#endif

#endif // !ISR80H_H
