#ifndef IDT_H
#define IDT_H
#include <stddef.h>
#include <stdint.h>
#include "rorthox/irq.h"

struct interrupt_frame;
// IRQ callbacks run with IF=0 and kernel addressing. frame->cs & 3 tells where the IRQ came
// from: 3 = a user task, 0 = the idle loop in task_next or, with no task, a disk wait (frame ends
// after flags).
// From ring 0 a callback must return: it never frees a task or process and never switches
// tasks (no task_next), or the idle loop keeps a stale task list and its stack never unwinds.
// No callback does disk I/O (the disk wait panics inside one).
typedef void(*INTERRUPT_CALLBACK_FUNCTION)(struct interrupt_frame *frame);


struct idt_desc
{
    uint16_t offset_1;  // Offset bits 0 - 15
    uint16_t selector;  // Selector thats in our GDT
    uint8_t zero;       // Does nothing, unused set to zero
    uint8_t type_attr;  // Descriptor tyep and attributes
    uint16_t offset_2;  // Offset bits 16-31
} __attribute__((packed));

_Static_assert(sizeof(struct idt_desc) == 8, "an IDT gate is 8 bytes");

struct idtr_desc
{
    uint16_t limit;     // Size of descriptor table -1
    uint32_t base;      // Base address of the start of the interrupt descriptor table
} __attribute__((packed));

_Static_assert(sizeof(struct idtr_desc) == 6, "the IDTR operand is a 16-bit limit and a 32-bit base");

// What the stubs in idt.asm leave on the stack: pushad, the error code (the CPU's, or 0 from the
// stub), then the CPU's frame. esp and ss are only there when the interrupt came from ring 3; a
// ring 0 frame ends after flags, so don't read them for one.
struct interrupt_frame
{
    uint32_t edi;
    uint32_t esi;
    uint32_t ebp;
    uint32_t reserved;  // esp saved by pushad, not the user's esp
    uint32_t ebx;
    uint32_t edx;
    uint32_t ecx;
    uint32_t eax;
    uint32_t error_code;
    uint32_t ip;
    uint32_t cs;
    uint32_t flags;
    uint32_t esp;
    uint32_t ss;
} __attribute__((packed));

// idt.asm builds the frame in this order
_Static_assert(offsetof(struct interrupt_frame, edi) == 0, "pushad puts edi at 0");
_Static_assert(offsetof(struct interrupt_frame, eax) == 28, "pushad puts eax at 28");
_Static_assert(offsetof(struct interrupt_frame, error_code) == 32, "the stubs put the error code at 32");
_Static_assert(offsetof(struct interrupt_frame, ip) == 36, "the CPU frame starts at 36");
_Static_assert(offsetof(struct interrupt_frame, cs) == 40, "the CPU puts cs at 40");
_Static_assert(offsetof(struct interrupt_frame, flags) == 44, "the CPU puts flags at 44");
_Static_assert(offsetof(struct interrupt_frame, esp) == 48, "the CPU puts the ring 3 esp at 48");
_Static_assert(offsetof(struct interrupt_frame, ss) == 52, "the CPU puts the ring 3 ss at 52");
_Static_assert(sizeof(struct interrupt_frame) == 56, "struct interrupt_frame must stay 56 bytes");

void idt_init(void);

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
void interrupt_handler(int interrupt, struct interrupt_frame *frame, uint32_t cr2);
void *isr80h_handler(int command, struct interrupt_frame *frame);

#endif // !IDT_H