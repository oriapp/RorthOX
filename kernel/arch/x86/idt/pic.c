#include <stdint.h>
#include "interrupt/interrupt.h"
#include "config.h"
#include "io/io.h"
#include "rorthox/irq.h"

// 8259A command ports and the non-specific end-of-interrupt command (OCW2).
#define PIC_MASTER_COMMAND 0x20
#define PIC_SLAVE_COMMAND 0xA0
// Reads and writes of the data ports are the interrupt mask register (OCW1) once ICW1-4 are done.
#define PIC_MASTER_DATA 0x21
#define PIC_SLAVE_DATA 0xA1
#define PIC_EOI 0x20
// OCW3 (D4=0, D3=1). RR=1 with RIS=1 makes the next read of the command port return the ISR;
// RIS=0 the IRR, which ICW1 selects and the rest of the kernel expects.
#define PIC_OCW3_READ_ISR 0x0B
#define PIC_OCW3_READ_IRR 0x0A
// A PIC that raised INT but has no request left at INTA answers with its IR7 vector.
#define PIC_IR7 0x80

_Static_assert(RORTHOX_IRQ_LINES == 16, "two 8259As have 16 lines");

// Interrupts per line since boot, wrapping. A spurious IRQ7 or IRQ15 counts only in its own
// counter below, never in irq_count[7] or irq_count[15].
uint32_t irq_count[RORTHOX_IRQ_LINES];
uint32_t spurious_irq7;
uint32_t spurious_irq15;

// The line of vector interrupt (0-7 master, 8-15 slave), or -1 for a vector no PIC sends.
static int pic_line(int interrupt)
{
    if (interrupt >= RORTHOX_PIC_MASTER_VECTOR_BASE && interrupt < RORTHOX_PIC_MASTER_VECTOR_BASE + 8)
    {
        return interrupt - RORTHOX_PIC_MASTER_VECTOR_BASE;
    }
    if (interrupt >= RORTHOX_PIC_SLAVE_VECTOR_BASE && interrupt < RORTHOX_PIC_SLAVE_VECTOR_BASE + 8)
    {
        return 8 + interrupt - RORTHOX_PIC_SLAVE_VECTOR_BASE;
    }
    return -1;
}

// EOI the slave first, then the master. Exceptions and syscalls outside both ranges get no EOI.
void pic_send_eoi(int interrupt)
{
    int line = pic_line(interrupt);
    if (line >= 8)
    {
        outb(PIC_SLAVE_COMMAND, PIC_EOI);
    }
    if (line >= 0)
    {
        outb(PIC_MASTER_COMMAND, PIC_EOI);
    }
}

// 1 when IR7 of the PIC at command is in service. OCW3 selects the ISR for one read, then the
// IRR again.
static int pic_ir7_in_service(uint16_t command)
{
    outb(command, PIC_OCW3_READ_ISR);
    uint8_t isr = insb(command);
    outb(command, PIC_OCW3_READ_IRR);
    return (isr & PIC_IR7) != 0;
}

int pic_irq_enter(int interrupt)
{
    int line = pic_line(interrupt);
    if (line < 0)
    {
        return 1;
    }
    if (line == 7 && !pic_ir7_in_service(PIC_MASTER_COMMAND))
    {
        // The master acknowledged nothing: no EOI at all.
        spurious_irq7++;
        return 0;
    }
    if (line == 15 && !pic_ir7_in_service(PIC_SLAVE_COMMAND))
    {
        // The slave acknowledged nothing, but the master acknowledged its IR2 (the cascade).
        spurious_irq15++;
        outb(PIC_MASTER_COMMAND, PIC_EOI);
        return 0;
    }
    irq_count[line]++;
    return 1;
}

void pic_irq_counts(uint32_t counts[RORTHOX_IRQ_LINES])
{
    for (int i = 0; i < RORTHOX_IRQ_LINES; i++)
    {
        counts[i] = irq_count[i];
    }
}

void pic_unmask(int irq)
{
    uint16_t port = irq < 8 ? PIC_MASTER_DATA : PIC_SLAVE_DATA;
    outb(port, insb(port) & ~(1 << (irq & 7)));
}

int pic_irq_requested(int irq)
{
    // A read of the command port returns the IRR: ICW1 selects it, and pic_ir7_in_service
    // selects it again after its one ISR read (8259A OCW3, RR=1 RIS=0).
    uint16_t port = irq < 8 ? PIC_MASTER_COMMAND : PIC_SLAVE_COMMAND;
    return (insb(port) >> (irq & 7)) & 1;
}
