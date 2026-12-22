#include "arch/arch.h"
#include "include/kernel/klog.h"
#include "boot/args.h"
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

#if IS_ENABLED(CONFIG_TEST_HOOKS)
void arch_test_fault(int kind)
{
    if (kind == BOOT_FAULT_UD)
    {
        asm volatile("ud2");
    }
    if (kind == BOOT_FAULT_DF)
    {
        // No page under the boot stack faults here, and the #DF gate has no stack of its own:
        // the pushes would run over .bss and the kernel image.
        klog_warn("boot", "fault=df: not on i686");
    }
}
#endif
