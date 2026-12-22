#ifndef ARCH_I686_IDT_H
#define ARCH_I686_IDT_H

#include <stdint.h>

struct idt_desc
{
    uint16_t offset_1; // Offset bits 0 - 15
    uint16_t selector; // Selector that is in our GDT
    uint8_t zero;      // Does nothing, unused set to zero
    uint8_t type_attr; // Descriptor type and attributes
    uint16_t offset_2; // Offset bits 16-31
} __attribute__((packed));

_Static_assert(sizeof(struct idt_desc) == 8, "an IDT gate is 8 bytes");

struct idtr_desc
{
    uint16_t limit; // Size of descriptor table -1
    uint32_t base;  // Base address of the start of the interrupt descriptor table
} __attribute__((packed));

_Static_assert(sizeof(struct idtr_desc) == 6, "the IDTR operand is a 16-bit limit and a 32-bit base");

// Fills every gate with its stub in idt.asm and loads the IDTR (arch_cpu_init, after gdt_init:
// the gates use selector 0x08).
void idt_init(void);

#endif // !ARCH_I686_IDT_H
