#include "arch/arch.h"
#include "gdt/gdt.h"
#include "idt/idt.h"
#include "task/tss.h"

void arch_cpu_init(void)
{
    gdt_init(); // kernel GDT with the TSS slot; tss_init's ltr needs it (#GP past the GDT limit)
    idt_init(); // needs only selector 0x08 and static tables; a fault from here on reaches the panic report
    // Ring-3 interrupts load SS0:ESP0 from it, so before the first task; esp0 = slot 0's top
    // until task_switch sets each task's. Nothing reads it before then.
    tss_init();
}

int arch_boot_continue(void)
{
    return 1;
}
