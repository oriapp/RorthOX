#include "idt.h"
#include "config.h"
#include "memory/memory.h"

struct idt_desc idt_descriptors[RORTHOX_TOTAL_INTERRUPTS];
struct idtr_desc idtr_descriptor;

_Static_assert(RORTHOX_TOTAL_INTERRUPTS == 256, "x86 has 256 interrupt vectors");

extern void *interrupt_pointer_table[RORTHOX_TOTAL_INTERRUPTS];

extern void idt_load(struct idtr_desc *ptr);
extern void isr80h_wrapper(void);

static void idt_set(int interrupt_no, void *address)
{
    struct idt_desc *desc = &idt_descriptors[interrupt_no];
    desc->offset_1 = (uint32_t)address & 0x0000ffff;
    desc->selector = KERNEL_CODE_SELECTOR;
    desc->zero = 0x00;
    // 32-bit interrupt gates. Only the syscall and the debugging traps #BP (int3) and #OF (into)
    // are DPL 3 (0xEE); every other gate is DPL 0 (0x8E), so a software "int n" from ring 3
    // gets #GP instead of faking an IRQ or an exception. The interrupts-off asserts in the
    // handlers rely on every gate, 0x80 included, being an interrupt gate (IF cleared on entry).
    int user_gate = interrupt_no == RORTHOX_SYSCALL_VECTOR || interrupt_no == 3 || interrupt_no == 4;
    desc->type_attr = user_gate ? 0xEE : 0x8E;
    desc->offset_2 = (uint32_t)address >> 16;
}

void idt_init(void)
{
    memset(idt_descriptors, 0, sizeof(idt_descriptors));
    idtr_descriptor.limit = sizeof(idt_descriptors) - 1;
    idtr_descriptor.base = (uint32_t)idt_descriptors;

    for (int i = 0; i < RORTHOX_TOTAL_INTERRUPTS; i++)
    {
        idt_set(i, interrupt_pointer_table[i]);
    }

    idt_set(RORTHOX_SYSCALL_VECTOR, isr80h_wrapper);

    // Load the interrupt descriptor table
    idt_load(&idtr_descriptor);
}
