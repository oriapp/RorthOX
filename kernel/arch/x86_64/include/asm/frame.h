#ifndef _ASM_FRAME_H
#define _ASM_FRAME_H

#include <stddef.h>
#include <stdint.h>

// What an interrupt entry hands the C code in long mode: the general registers, the vector, the
// error code (the CPU's, or 0), then the CPU's frame. In long mode the CPU always pushes ss and
// rsp, also from ring 0 (Intel SDM Vol. 3A 6.14.2). The entry stubs are in idt.asm.
struct interrupt_frame
{
    uint64_t r15;
    uint64_t r14;
    uint64_t r13;
    uint64_t r12;
    uint64_t r11;
    uint64_t r10;
    uint64_t r9;
    uint64_t r8;
    uint64_t rdi;
    uint64_t rsi;
    uint64_t rbp;
    uint64_t rbx;
    uint64_t rdx;
    uint64_t rcx;
    uint64_t rax;
    uint64_t vector;
    uint64_t error_code;
    uint64_t ip;
    uint64_t cs;
    uint64_t flags;
    uint64_t rsp;
    uint64_t ss;
};

_Static_assert(offsetof(struct interrupt_frame, vector) == 120, "the vector comes after the 15 registers");
_Static_assert(offsetof(struct interrupt_frame, error_code) == 128, "the error code comes after 16 words");
_Static_assert(offsetof(struct interrupt_frame, ip) == 136, "the CPU frame starts after the error code");
_Static_assert(offsetof(struct interrupt_frame, rsp) == 160, "the interrupted RSP is the CPU frame's fourth word");
_Static_assert(sizeof(struct interrupt_frame) == 176, "struct interrupt_frame must stay 176 bytes");
_Static_assert(sizeof(struct interrupt_frame) % 16 == 0, "idt.asm calls C with the frame at a 16-byte aligned RSP");

// A task's ring 3 registers while it isn't running (struct task's registers).
struct registers
{
    uint64_t r15;
    uint64_t r14;
    uint64_t r13;
    uint64_t r12;
    uint64_t r11;
    uint64_t r10;
    uint64_t r9;
    uint64_t r8;
    uint64_t rdi;
    uint64_t rsi;
    uint64_t rbp;
    uint64_t rbx;
    uint64_t rdx;
    uint64_t rcx;
    uint64_t rax;
    uint64_t ip;
    uint64_t cs;
    uint64_t flags;
    uint64_t rsp;
    uint64_t ss;
};

_Static_assert(sizeof(struct registers) == 160, "struct registers must stay 160 bytes");

#endif // !_ASM_FRAME_H
