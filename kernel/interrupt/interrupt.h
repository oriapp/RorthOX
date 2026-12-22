#ifndef INTERRUPT_H
#define INTERRUPT_H
#include <stdint.h>
#include "rorthox/irq.h"

struct interrupt_frame;
// IRQ callbacks run with IF=0 and kernel addressing. arch_frame_from_user(frame) tells where the
// IRQ came from: 1 = a user task, 0 = the idle loop in task_next or, with no task, a disk wait.
// From ring 0 a callback must return: it never frees a task or process and never switches
// tasks (no task_next), or the idle loop keeps a stale task list and its stack never unwinds.
// No callback does disk I/O (the disk wait panics inside one).
typedef void (*INTERRUPT_CALLBACK_FUNCTION)(struct interrupt_frame *frame);

// The 8259A PICs (pic.c). pic_send_eoi: the EOI for an IRQ vector, slave then master; none for
// any other vector.
void pic_send_eoi(int interrupt);
// Called by interrupt_handler for every vector from 0x20 up, after kernel_page() and before the
// callback. For an IRQ vector it reads the ISR of IRQ7 and IRQ15 (OCW3) before any EOI: with
// the IR7 bit clear the IRQ is spurious, it is counted apart (spurious_irq7/15), the master
// gets the EOI a spurious IRQ15 needs (its IR2 was acknowledged) and 0 is returned: no callback
// and no other EOI. Otherwise the line's irq_count is bumped and 1 returned, also for vectors no
// PIC sends (nothing counted).
int pic_irq_enter(int interrupt);
// Copies all RORTHOX_IRQ_LINES counters, IRQ 0 first (call with IF=0 for one instant).
void pic_irq_counts(uint32_t counts[RORTHOX_IRQ_LINES]);
// Opens IRQ line irq (0-15) in its PIC's mask. Call with IF=0, after its callback is registered.
void pic_unmask(int irq);
// 1 when IRQ irq (0-15) is requested in its PIC (IRR bit set: raised, not yet acknowledged),
// else 0. Call with IF=0. QEMU keeps an edge request until the INTA; a real 8259A needs the line
// still high then (the PIT's square wave keeps IRQ 0 high for half a tick), else the request
// turns into a spurious IRQ 7 or 15 and is lost either way.
int pic_irq_requested(int irq);
extern uint32_t irq_count[RORTHOX_IRQ_LINES];
extern uint32_t spurious_irq7;
extern uint32_t spurious_irq15;
void enable_interrupts(void);
void disable_interrupts(void);
int idt_register_interrupt_callback(int interrupt, INTERRUPT_CALLBACK_FUNCTION interrupt_callback);
// 1 while an IRQ callback runs. A callback from ring 3 that switches tasks (the timer, IRQ 14) never
// comes back to clear it: it calls irq_callback_abandon before it drops that stack, and the next
// entry from ring 3 clears it too, since no callback can be running then.
int irq_callback_running(void);
// For the timer's task switch (pit.c) and the IRQ 14 switch to a waiting task (disk.c) only: the
// stack it drops holds the frames of any callback still counted.
void irq_callback_abandon(void);
// Called from the stubs in idt.asm only.
void interrupt_handler(int interrupt, struct interrupt_frame *frame, uintptr_t cr2);
void *isr80h_handler(int command, struct interrupt_frame *frame);

#endif // !INTERRUPT_H