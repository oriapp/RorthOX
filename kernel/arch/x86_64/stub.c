#include <stdint.h>
#include "arch/arch.h"
#include "isr80h/syscall.h"

// The x86-64 kernel links the whole portable kernel, but paging and tasks come in later steps.
// Until then every arch call that needs them ends here, in a halt. kernel_main stops before the
// first of them (arch_boot_continue, cpu.c).

void arch_unimplemented(const char *what)
{
    (void)what;
    for (;;)
    {
        asm volatile("cli; hlt");
    }
}

void IRQ_OFF(void)
{
    asm volatile("cli");
}

void PAUSE(void)
{
    for (;;)
    {
        asm volatile("cli; hlt");
    }
}

void IRQ_ON_AND_PAUSE(void)
{
    asm volatile("sti; hlt; cli");
}

int irqs_disabled(void)
{
    unsigned long flags;
    asm volatile("pushf; pop %0" : "=r"(flags));
    return !(flags & 0x200); // RFLAGS.IF, bit 9
}

int arch_cycles(uint64_t *cycles)
{
    return 0;
}

void arch_syscall_args(const struct interrupt_frame *frame, struct syscall_args *args)
{
    arch_unimplemented("arch_syscall_args");
}

void arch_syscall_set_return(struct interrupt_frame *frame, intptr_t value)
{
    arch_unimplemented("arch_syscall_set_return");
}

void arch_task_set_return(struct task *task, intptr_t value)
{
    arch_unimplemented("arch_task_set_return");
}

struct paging_4gb_chunk *paging_new_4gb(uint8_t flags)
{
    arch_unimplemented("paging_new_4gb");
}

void enable_paging(void)
{
    arch_unimplemented("enable_paging");
}
