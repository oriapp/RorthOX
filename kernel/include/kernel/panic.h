#ifndef _KERNEL_PANIC_H
#define _KERNEL_PANIC_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct interrupt_frame;

// The exception path calls this right before PANIC: it writes the line
// "exception: vector=0x........ error=0x........[ cr2=0x<address>]" to the consoles and keeps the
// frame, so the report PANIC writes shows the faulting code, not the exception path.
void panic_set_exception(int vector, const struct interrupt_frame *frame, uintptr_t cr2);

// The rest of the panic report, after PANIC's first line and screen: the exception line on the
// screen, then on the consoles the exception name (and the decoded #PF error code), the
// registers, the control registers, the task, the syscall, a backtrace of at most 16 frames and
// the last lines of the kernel log. panic_ebp is PANIC's own frame pointer: without an exception
// the backtrace starts at PANIC's caller. Call with IF=0, from PANIC only.
void panic_report(uintptr_t panic_ebp);

// An exception while a fatal exception's panic is being reported: writes one line,
// "exception during the panic report: vector=0x........ error=0x........ ip=0x<address>", to the
// consoles. The caller halts after it.
void panic_nested_exception(int vector, const struct interrupt_frame *frame);

// One line of the report, built before it goes to the consoles in one write. text[len] is always
// 0. kernel/panic.c writes the lines; the architecture's part of the report uses these too.
struct panic_line
{
    char text[128];
    size_t len;
};
// Appends str, cut to fit the line.
void panic_line_str(struct panic_line *line, const char *str);
// Appends value in decimal.
void panic_line_dec(struct panic_line *line, uint32_t value);
// Appends " name=0x........", or " 0x........" with name NULL (no space at the start of a line
// or after one).
void panic_line_hex(struct panic_line *line, const char *name, uint32_t value);
// The same for an address or a register: as many digits as a pointer has (8 or 16).
void panic_line_addr(struct panic_line *line, const char *name, uintptr_t value);
// Writes the line and a newline to the consoles and empties it.
void panic_line_end(struct panic_line *line);

// Set by PANIC (arch/x86/panic_screen.c) right before it halts: the report is complete.
extern volatile int panic_halted;

#ifdef __cplusplus
}
#endif

#endif // !_KERNEL_PANIC_H
