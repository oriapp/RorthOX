#ifndef _ASM_ARCH_H
#define _ASM_ARCH_H

// The x86-64 side of kernel/arch/arch.h (which includes this file). Long mode, its tasks and its
// FPU code come later: until then each call that needs them stops in arch_unimplemented.

#include <stdint.h>
#include <asm/frame.h>
#include "config.h"
#include "task/task.h"

// stub.c: halts for good; what names the missing call.
void arch_unimplemented(const char *what) __attribute__((noreturn));

ARCH_INLINE void arch_kernel_segments(void)
{
    // Long mode ignores the data segment bases; nothing to load.
}

ARCH_INLINE void arch_user_segments(void)
{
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
    return (uint32_t)frame->error_code;
}

ARCH_INLINE void arch_task_init_user(struct task *task, uintptr_t entry, uintptr_t stack)
{
    task->registers.ip = entry;
    task->registers.ss = USER_DATA_SEGMENT;
    task->registers.cs = USER_CODE_SEGMENT;
    task->registers.rsp = stack;
}

ARCH_INLINE void arch_task_save(struct task *task, const struct interrupt_frame *frame)
{
    arch_unimplemented("arch_task_save");
}

ARCH_INLINE __attribute__((noreturn)) void arch_task_return(struct task *task)
{
    arch_unimplemented("arch_task_return");
}

ARCH_INLINE void arch_task_block_switch(uint32_t *save)
{
    arch_unimplemented("arch_task_block_switch");
}

ARCH_INLINE __attribute__((noreturn)) void arch_task_kernel_resume(uint32_t esp)
{
    arch_unimplemented("arch_task_kernel_resume");
}

ARCH_INLINE __attribute__((noreturn)) void arch_call_on_stack(uint32_t stack_top, void (*function)(void))
{
    arch_unimplemented("arch_call_on_stack");
}

ARCH_INLINE void arch_set_kernel_stack(uint32_t top)
{
    arch_unimplemented("arch_set_kernel_stack");
}

ARCH_INLINE void arch_fpu_init(void)
{
    arch_unimplemented("arch_fpu_init");
}

ARCH_INLINE void arch_fpu_save(struct task *task)
{
    arch_unimplemented("arch_fpu_save");
}

ARCH_INLINE void arch_fpu_restore(struct task *task)
{
    arch_unimplemented("arch_fpu_restore");
}

ARCH_INLINE void arch_fpu_task_init(struct task *task)
{
    arch_unimplemented("arch_fpu_task_init");
}

#endif // !_ASM_ARCH_H
