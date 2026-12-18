#ifndef _KERNEL_SYS_H
#define _KERNEL_SYS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void IRQ_OFF(void);
void PAUSE(void) __attribute__((noreturn));
// sti; hlt; cli; ret. Call with IF=0 after the last check for work: sti lets maskable interrupts
// in only after the next instruction, so hlt starts and an IRQ already pending ends it at once.
// An NMI is not held back that way: if one comes between sti and hlt, a pending IRQ can run
// before hlt and the halt then waits for the next interrupt (at most one PIT tick).
// Returns with IF=0 once the halt has ended; more than one interrupt may run before the cli.
// The idle loop in task_next and, when no task can block, the disk waits in disk.c are the callers.
void IRQ_ON_AND_PAUSE(void);
void PANIC(const char *msg, const char *file, int line) __attribute__((noreturn));
// 1 when EFLAGS.IF is clear. Every kernel path runs with IF=0 except the halt in
// IRQ_ON_AND_PAUSE; the asserts on that rule use this.
int irqs_disabled(void);
// Puts the CPU's cycle counter (the TSC) in *cycles and returns 1; returns 0 and leaves *cycles
// alone when the CPU has none. Not serializing, and under QEMU TCG it follows the host clock:
// good for rough boot timing only.
int arch_cycles(uint64_t *cycles);

#ifdef __cplusplus
}
#endif

#endif // !_KERNEL_SYS_H
