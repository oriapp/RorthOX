#ifndef _KERNEL_PANIC_H
#define _KERNEL_PANIC_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct interrupt_frame;

// The exception path calls this right before PANIC: it writes the line
// "exception: vector=0x........ error=0x........[ cr2=0x........]" to the consoles and keeps the
// frame, so the report PANIC writes shows the faulting code, not the exception path.
void panic_set_exception(int vector, const struct interrupt_frame *frame, uint32_t cr2);

// The rest of the panic report, after PANIC's first line and screen: the exception line on the
// screen, then on the consoles the exception name (and the decoded #PF error code), the
// registers, the control registers, the task, the syscall, a backtrace of at most 16 frames and
// the last lines of the kernel log. panic_ebp is PANIC's own frame pointer: without an exception
// the backtrace starts at PANIC's caller. Call with IF=0, from PANIC only.
void panic_report(uintptr_t panic_ebp);

// An exception while a fatal exception's panic is being reported: writes one line,
// "exception during the panic report: vector=0x........ error=0x........ eip=0x........", to the
// consoles. The caller halts after it.
void panic_nested_exception(int vector, const struct interrupt_frame *frame);

// Set by PANIC (sys.c) right before it halts: the report is complete.
extern volatile int panic_halted;

#ifdef __cplusplus
}
#endif

#endif // !_KERNEL_PANIC_H
