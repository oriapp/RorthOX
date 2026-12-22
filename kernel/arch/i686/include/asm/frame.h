#ifndef _ASM_FRAME_H
#define _ASM_FRAME_H

#include <stddef.h>
#include <stdint.h>

// What the stubs in idt.asm leave on the stack: pushad, the error code (the CPU's, or 0 from the
// stub), then the CPU's frame. esp and ss are only there when the interrupt came from ring 3; a
// ring 0 frame ends after flags, so don't read them for one.
struct interrupt_frame
{
    uint32_t edi;
    uint32_t esi;
    uint32_t ebp;
    uint32_t reserved; // esp saved by pushad, not the user's esp
    uint32_t ebx;
    uint32_t edx;
    uint32_t ecx;
    uint32_t eax;
    uint32_t error_code;
    uint32_t ip;
    uint32_t cs;
    uint32_t flags;
    uint32_t esp;
    uint32_t ss;
} __attribute__((packed));

// idt.asm builds the frame in this order
_Static_assert(offsetof(struct interrupt_frame, edi) == 0, "pushad puts edi at 0");
_Static_assert(offsetof(struct interrupt_frame, eax) == 28, "pushad puts eax at 28");
_Static_assert(offsetof(struct interrupt_frame, error_code) == 32, "the stubs put the error code at 32");
_Static_assert(offsetof(struct interrupt_frame, ip) == 36, "the CPU frame starts at 36");
_Static_assert(offsetof(struct interrupt_frame, cs) == 40, "the CPU puts cs at 40");
_Static_assert(offsetof(struct interrupt_frame, flags) == 44, "the CPU puts flags at 44");
_Static_assert(offsetof(struct interrupt_frame, esp) == 48, "the CPU puts the ring 3 esp at 48");
_Static_assert(offsetof(struct interrupt_frame, ss) == 52, "the CPU puts the ring 3 ss at 52");
_Static_assert(sizeof(struct interrupt_frame) == 56, "struct interrupt_frame must stay 56 bytes");

// A task's ring 3 registers while it isn't running (struct task's registers): saved from its
// last interrupt frame, loaded by task_return.
struct registers
{
    uint32_t edi;
    uint32_t esi;
    uint32_t ebp;
    uint32_t ebx;
    uint32_t edx;
    uint32_t ecx;
    uint32_t eax;

    uint32_t ip; // command that was last executed
    uint32_t cs;
    uint32_t flags;
    uint32_t esp;
    uint32_t ss;
};

// task.asm (task_return, restore_general_purpose_registers) reads these by offset
_Static_assert(offsetof(struct registers, ip) == 28, "task.asm reads ip at 28");
_Static_assert(offsetof(struct registers, cs) == 32, "task.asm reads cs at 32");
_Static_assert(offsetof(struct registers, flags) == 36, "task.asm reads flags at 36");
_Static_assert(offsetof(struct registers, esp) == 40, "task.asm reads esp at 40");
_Static_assert(offsetof(struct registers, ss) == 44, "task.asm reads ss at 44");
_Static_assert(sizeof(struct registers) == 48, "struct registers must stay 48 bytes");

#endif // !_ASM_FRAME_H
