#include <stddef.h>
#include <stdint.h>
#include "config.h"
#include "cpu.h"

// One long mode gate (Intel SDM Vol. 3A 6.14.1, Figure 6-8): the handler's address in three
// parts, its code selector, the IST slot (bits 2:0 of byte 4, the rest 0), and type and
// attributes (P, DPL, type 0xE = 64-bit interrupt gate, which clears IF on entry).
struct idt_gate
{
    uint16_t offset_low;
    uint16_t selector;
    uint8_t ist;
    uint8_t type_attr;
    uint16_t offset_mid;
    uint32_t offset_high;
    uint32_t reserved;
} __attribute__((packed));

_Static_assert(sizeof(struct idt_gate) == 16, "a long mode IDT gate is 16 bytes");
_Static_assert(RORTHOX_TOTAL_INTERRUPTS == 256, "x86 has 256 interrupt vectors");

#define GATE_INTERRUPT_DPL0 0x8E
#define GATE_INTERRUPT_DPL3 0xEE

// Writable .bss in the kernel window (the CPU only reads it), non-static: the debug tests find it
// by name.
struct idt_gate idt[RORTHOX_TOTAL_INTERRUPTS] __attribute__((aligned(16)));

// idt.asm: the entry stub of each vector.
extern const uintptr_t interrupt_pointer_table[RORTHOX_TOTAL_INTERRUPTS];

// The IST slot of a vector: #DF, NMI and #MC get stacks of their own (cpu.h), the rest stay on
// the kernel stack they interrupt (or rsp0 from ring 3).
static uint8_t idt_ist(int vector)
{
    switch (vector)
    {
    case 2:
        return IST_NMI;
    case 8:
        return IST_DOUBLE_FAULT;
    case 18:
        return IST_MACHINE_CHECK;
    default:
        return 0;
    }
}

void idt_init(void)
{
    for (int i = 0; i < RORTHOX_TOTAL_INTERRUPTS; i++)
    {
        uintptr_t handler = interrupt_pointer_table[i];
        struct idt_gate *gate = &idt[i];
        gate->offset_low = handler & 0xffff;
        gate->selector = KERNEL_CODE_SELECTOR;
        gate->ist = idt_ist(i);
        // As on i686, only the debugging traps #BP (int3) and #OF are DPL 3 (into is invalid in
        // 64-bit mode, so ring 3 reaches #OF only with int 4). There is no int 0x80 gate
        // (programs use syscall), so a software int n from ring 3 to any other vector, 0x80
        // included, gets #GP.
        gate->type_attr = i == 3 || i == 4 ? GATE_INTERRUPT_DPL3 : GATE_INTERRUPT_DPL0;
        gate->offset_mid = (handler >> 16) & 0xffff;
        gate->offset_high = (uint64_t)handler >> 32;
        gate->reserved = 0;
    }

    struct descriptor_pointer idtr = {.limit = sizeof(idt) - 1, .base = (uintptr_t)idt};
    asm volatile("lidt %0" : : "m"(idtr) : "memory");
}
