#include "arch/arch.h"
#include "include/kernel/klog.h"

void arch_cpu_init(void)
{
    // Nothing yet: the descriptor tables of the bootstrap (boot32.asm) stay loaded, and there is no IDT.
}

int arch_boot_continue(void)
{
    // boot32.asm only gets here in long mode. Interrupts, paging and tasks come later.
    klog_info("cpu", "long mode");
    return 0;
}
