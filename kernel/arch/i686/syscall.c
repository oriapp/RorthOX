#include "isr80h/syscall.h"
#include <asm/frame.h>

// gen-syscalls.py --arch sets the word size of the table's layout; here it must be an i686 register,
// 4 bytes (not sizeof(uintptr_t): the host checks build this file on a 64-bit host).
_Static_assert(SYSCALL_WORD_BYTES == 4, "syscall: the table was laid out for another architecture");

// The i686 syscall registers, the Linux i386 int 0x80 convention: the number in eax, arguments
// 1-6 in ebx, ecx, edx, esi, edi, ebp, the result in eax. From ring 3, int n changes no general
// register but esp: the CPU loads esp from the TSS and saves the user's ss:esp in the frame
// (Intel SDM Vol. 3A 6.12.1). The other seven are untouched, and isr80h_wrapper's pushad put
// them in the frame.
// The first two functions touch only the pushad words: a ring 0 frame (exceptions.py enters the
// wrapper from ring 0) ends after flags, and the user's esp is never an argument.

void arch_syscall_args(const struct interrupt_frame *frame, struct syscall_args *args)
{
    args->nr = frame->eax;
    args->arg[0] = frame->ebx;
    args->arg[1] = frame->ecx;
    args->arg[2] = frame->edx;
    args->arg[3] = frame->esi;
    args->arg[4] = frame->edi;
    args->arg[5] = frame->ebp;
}

void arch_syscall_set_return(struct interrupt_frame *frame, intptr_t value)
{
    frame->eax = (uint32_t)value;
}

// A waiting task resumes through task_return, which loads eax from its saved registers.
void arch_task_set_return(struct task *task, intptr_t value)
{
    task->registers.eax = (uint32_t)value;
}
