#include "arch/arch.h"
#include "include/kernel/klog.h"
#include "boot/args.h"
#include "io/io.h"
#include "cpu.h"

// The 8259A data ports: once ICW1-4 are done, a write there is OCW1, the interrupt mask.
#define PIC_MASTER_DATA 0x21
#define PIC_SLAVE_DATA 0xA1

void arch_cpu_init(void)
{
    // The bootstrap GDT (boot32.asm) is at its physical address, which the kernel's own page
    // tables won't map: the kernel's GDT, TSS and IDT are in .data and .bss in the kernel window.
    gdt_init();
    tss_init();
    idt_init(); // a fault from here on reaches the panic report
    // The BIOS leaves the master PIC on vectors 0x08-0x0f, the exception vectors (#DF, #GP, ...).
    // Until the PICs are remapped, mask every line (OCW1, all bits set), so no IRQ can arrive on
    // an exception stub even if IF gets set.
    outb(PIC_MASTER_DATA, 0xff);
    outb(PIC_SLAVE_DATA, 0xff);
}

int arch_boot_continue(void)
{
    // boot32.asm only gets here in long mode. Paging and tasks come later.
    klog_info("cpu", "long mode");
    return 0;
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
        // Pushes until RSP reaches the page under the boot stack, which boot32.asm leaves out of
        // the map. The #PF can't push its frame there either, so the CPU raises #DF (Intel SDM
        // Vol. 3A 6.15, Table 6-5), which runs on IST1.
        asm volatile("1: pushq %%rax\n\t"
                     "jmp 1b"
                     :
                     :
                     : "memory");
        __builtin_unreachable();
    }
}
#endif
