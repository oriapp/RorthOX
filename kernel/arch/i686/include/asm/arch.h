#ifndef _ASM_ARCH_H
#define _ASM_ARCH_H

// The i686 side of kernel/arch/arch.h (which includes this file): the functions it declares
// ARCH_INLINE, as thin wrappers around the assembly in kernel.asm and task/task.asm, the FXSAVE
// code in fpu.asm and the TSS. Inlined even at -O0, so each call site is the call to the routine
// it wraps.

#include <stdint.h>
#include <asm/frame.h>
#include "config.h"
#include "include/kernel/fpu.h"
#include "task/task.h"
#include "task/tss.h"

// kernel.asm: loads the kernel data selector into ds, es, fs and gs.
void kernel_registers(void);
// task.asm: loads the user data selector into ds, es, fs and gs (the iret loads cs and ss).
void user_registers(void);
// task.asm: drops into ring 3 with regs (iret). Never returns.
void task_return(struct registers *regs) __attribute__((noreturn));
void restore_general_purpose_registers(struct registers *regs);
// task.asm: saves ebp, ebx, esi, edi and the ESP at *save, then calls task_schedule.
void task_block_switch(uint32_t *save);
// task.asm: loads esp, pops what task_block_switch pushed and returns from it.
void task_kernel_resume(uint32_t esp) __attribute__((noreturn));
// task.asm: loads ESP with stack_top and calls function there, which must not return. Whatever ran
// on the old stack is dropped. IF=0, kernel CR3 and segments.
void task_call_on_own_stack(uint32_t stack_top, void (*function)(void)) __attribute__((noreturn));

ARCH_INLINE void arch_kernel_segments(void)
{
    kernel_registers();
}

ARCH_INLINE void arch_user_segments(void)
{
    user_registers();
}

ARCH_INLINE int arch_frame_from_user(const struct interrupt_frame *frame)
{
    // The RPL of the interrupted CS is the CPL it ran at.
    return (frame->cs & 3) == 3;
}

ARCH_INLINE uintptr_t arch_frame_ip(const struct interrupt_frame *frame)
{
    return frame->ip;
}

ARCH_INLINE uint32_t arch_frame_error(const struct interrupt_frame *frame)
{
    return frame->error_code;
}

ARCH_INLINE void arch_task_init_user(struct task *task, uintptr_t entry, uintptr_t stack)
{
    task->registers.ip = entry;
    task->registers.ss = USER_DATA_SEGMENT;
    task->registers.cs = USER_CODE_SEGMENT;
    task->registers.esp = stack;
}

ARCH_INLINE void arch_task_save(struct task *task, const struct interrupt_frame *frame)
{
    task->registers.ip = frame->ip;
    task->registers.cs = frame->cs;
    task->registers.flags = frame->flags;
    task->registers.esp = frame->esp;
    task->registers.ss = frame->ss;
    task->registers.eax = frame->eax;
    task->registers.ebp = frame->ebp;
    task->registers.ebx = frame->ebx;
    task->registers.ecx = frame->ecx;
    task->registers.edi = frame->edi;
    task->registers.edx = frame->edx;
    task->registers.esi = frame->esi;
}

ARCH_INLINE __attribute__((noreturn)) void arch_task_return(struct task *task)
{
    task_return(&task->registers);
}

ARCH_INLINE void arch_task_block_switch(uint32_t *save)
{
    task_block_switch(save);
}

ARCH_INLINE __attribute__((noreturn)) void arch_task_kernel_resume(uint32_t esp)
{
    task_kernel_resume(esp);
}

ARCH_INLINE __attribute__((noreturn)) void arch_call_on_stack(uint32_t stack_top, void (*function)(void))
{
    task_call_on_own_stack(stack_top, function);
}

ARCH_INLINE void arch_set_kernel_stack(uint32_t top)
{
    // An interrupt or syscall from ring 3 loads SS0:ESP0 from the TSS (Intel SDM Vol. 3A 6.12.1).
    tss.esp0 = top;
}

ARCH_INLINE void arch_fpu_init(void)
{
    fpu_init();
}

ARCH_INLINE void arch_fpu_save(struct task *task)
{
    fpu_save(task->fpu);
}

ARCH_INLINE void arch_fpu_restore(struct task *task)
{
    fpu_restore(task->fpu);
}

ARCH_INLINE void arch_fpu_task_init(struct task *task)
{
    fpu_task_init(task->fpu);
}

#endif // !_ASM_ARCH_H
