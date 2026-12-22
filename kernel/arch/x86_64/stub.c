#include <stdint.h>
#include "arch/arch.h"
#include "include/kernel/panic.h"
#include "include/kernel/stack_protector.h"
#include "isr80h/syscall.h"

// The x86-64 kernel links the whole portable kernel, but long mode, the descriptor tables, paging,
// tasks and the panic report come in later steps. Until then every arch call that needs them ends
// here, in a halt. Nothing runs yet: _start (kernel.asm) halts before any C code.

uintptr_t __stack_chk_guard = STACK_GUARD_DEFAULT;
volatile int panic_halted;

void arch_unimplemented(const char *what)
{
    (void)what;
    for (;;)
    {
        asm volatile("cli; hlt");
    }
}

void __stack_chk_fail(void)
{
    arch_unimplemented(STACK_SMASH_MESSAGE);
}

void PANIC(const char *msg, const char *file, int line)
{
    panic_halted = 1;
    arch_unimplemented(msg);
}

void PAUSE(void)
{
    arch_unimplemented("PAUSE");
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

void arch_cpu_init(void)
{
    arch_unimplemented("arch_cpu_init");
}

void arch_panic_registers(const struct interrupt_frame *frame, uint32_t cr2, uintptr_t panic_ebp)
{
}

void arch_backtrace(const struct interrupt_frame *frame, uintptr_t panic_ebp, uintptr_t panic_return)
{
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

void paging_switch(struct paging_4gb_chunk *chunk)
{
    arch_unimplemented("paging_switch");
}

void enable_paging(void)
{
    arch_unimplemented("enable_paging");
}

bool paging_range_is_private(struct paging_4gb_chunk *chunk, void *virt, void *end)
{
    arch_unimplemented("paging_range_is_private");
}

arch_vm_t *arch_vm_new(const arch_vm_t *kernel)
{
    arch_unimplemented("arch_vm_new");
}

void arch_vm_free(arch_vm_t *vm)
{
    arch_unimplemented("arch_vm_free");
}

void arch_vm_switch(arch_vm_t *vm)
{
    arch_unimplemented("arch_vm_switch");
}

int arch_vm_map_range(arch_vm_t *vm, user_addr_t uaddr, uintptr_t phys, size_t count, int flags)
{
    arch_unimplemented("arch_vm_map_range");
}

int arch_vm_user_translate(arch_vm_t *vm, user_addr_t uaddr, int write, uintptr_t *phys)
{
    arch_unimplemented("arch_vm_user_translate");
}
