#include <stddef.h>
#include <stdint.h>
#include "arch/arch.h"
#include "include/kernel/panic.h"
#include "config.h"

/*
 * The i686 parts of the panic report (kernel/panic.c): the registers of the fatal exception or
 * of PANIC's caller, the control registers, and the backtrace along the EBP chain. Every read of
 * a stack is checked first, so a broken stack shortens the report instead of faulting in it.
 */

#define PANIC_FRAMES_MAX 16

// Linker script: the image ends at __bss_start, the boot stack's lowest byte is above __bss_end.
extern char __bss_start[];
extern char __bss_end[];

static uint32_t read_cr0(void)
{
    uint32_t value;
    asm volatile("mov %%cr0, %0" : "=r"(value));
    return value;
}

static uint32_t read_cr2(void)
{
    uint32_t value;
    asm volatile("mov %%cr2, %0" : "=r"(value));
    return value;
}

static uint32_t read_cr3(void)
{
    uint32_t value;
    asm volatile("mov %%cr3, %0" : "=r"(value));
    return value;
}

// Every CPU this kernel runs on has CR4: fpu_init sets CR4.OSFXSR.
static uint32_t read_cr4(void)
{
    uint32_t value;
    asm volatile("mov %%cr4, %0" : "=r"(value));
    return value;
}

// The upper half of a segment register read into a 32-bit register is zero only on P6 and
// later (Intel SDM Vol. 2B, MOV), so keep the selector bits.
static uint32_t read_cs(void)
{
    uint32_t value;
    asm volatile("mov %%cs, %0" : "=r"(value));
    return value & 0xffff;
}

static uint32_t read_ss(void)
{
    uint32_t value;
    asm volatile("mov %%ss, %0" : "=r"(value));
    return value & 0xffff;
}

// 1 for the boot stack, 2 for the task kernel stacks (the TSS stack region), 0 when [addr, addr + len) is in neither.
// Both are identity mapped and present in every page directory, so a checked read can't fault.
static int panic_stack(uint32_t addr, uint32_t len)
{
    if (addr >= (uintptr_t)__bss_end && addr <= RORTHOX_KERNEL_BOOT_STACK_TOP - len)
    {
        return 1;
    }
    if (addr >= RORTHOX_KERNEL_TSS_STACK_TOP - RORTHOX_KERNEL_TSS_STACK_SIZE &&
        addr <= RORTHOX_KERNEL_TSS_STACK_TOP - len)
    {
        return 2;
    }
    return 0;
}

static uint32_t read_code32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

// A fault at a function's first instruction comes before its push ebp, so the EBP chain skips
// the caller. The word at the interrupted ESP is then the return address, and the call just
// before it went to the faulting address: a call rel32 (E8 cd) or a call through a register
// (FF /2, mod 11: FF D0+r), whose value is still in the frame (Intel SDM Vol. 2A, CALL).
// Anything else (a fault further into a function) doesn't match, so the word isn't printed.
static int panic_called(uint32_t ret, const struct interrupt_frame *frame)
{
    if (ret < RORTHOX_KERNEL_LOAD_ADDRESS + 6 || ret > (uintptr_t)__bss_start)
    {
        return 0;
    }
    const uint8_t *after = (const uint8_t *)(uintptr_t)ret;
    if (after[-5] == 0xe8 && ret + read_code32(after - 4) == frame->ip)
    {
        return 1;
    }
    if (after[-2] == 0xff && (after[-1] & 0xf8) == 0xd0)
    {
        // ModRM r/m order: eax, ecx, edx, ebx, esp, ebp, esi, edi. A call through esp is
        // never right, so its slot holds 0.
        const uint32_t regs[8] = {frame->eax, frame->ecx, frame->edx, frame->ebx, 0, frame->ebp, frame->esi, frame->edi};
        return regs[after[-1] & 7] == frame->ip;
    }
    return 0;
}

static void panic_frame_line(int index, uint32_t address)
{
    struct panic_line line = {.len = 0};
    panic_line_str(&line, "#");
    panic_line_dec(&line, index);
    panic_line_hex(&line, 0, address);
    panic_line_end(&line);
}

// The first count addresses, then the EBP chain: [ebp] is the caller's EBP, [ebp + 4] the
// return address. Each EBP must be 4-aligned, inside the stack the chain started on, and above
// the one before it, so the walk ends on a broken or user chain and after 16 frames.
static void panic_backtrace(const uint32_t *first, int count, uint32_t ebp)
{
    struct panic_line line = {.len = 0};
    panic_line_str(&line, "backtrace:");
    panic_line_end(&line);
    int index = 0;
    for (; index < count; index++)
    {
        panic_frame_line(index, first[index]);
    }
    int stack = panic_stack(ebp, 8);
    while (index < PANIC_FRAMES_MAX && stack && !(ebp & 3))
    {
        const uint32_t *words = (const uint32_t *)(uintptr_t)ebp;
        panic_frame_line(index++, words[1]);
        uint32_t next = words[0];
        if (next <= ebp || panic_stack(next, 8) != stack)
        {
            break;
        }
        ebp = next;
    }
}

void arch_panic_registers(const struct interrupt_frame *frame, uintptr_t cr2, uintptr_t panic_ebp)
{
    struct panic_line line = {.len = 0};
    if (frame)
    {
        // A fault in ring 0 pushes no ESP or SS (Intel SDM Vol. 3A §6.12.1): the interrupted
        // stack starts right above the frame's flags, on the current SS. For a #DF the saved
        // CS:EIP is undefined (SDM Vol. 3A §6.15, Interrupt 8), so the ring, the registers and
        // the backtrace below may be wrong; every read is still checked first.
        int from_user = arch_frame_from_user(frame);
        uint32_t esp = from_user ? frame->esp : (uintptr_t)&frame->esp;
        uint32_t ss = from_user ? frame->ss & 0xffff : read_ss();
        panic_line_hex(&line, "eax", frame->eax);
        panic_line_hex(&line, "ebx", frame->ebx);
        panic_line_hex(&line, "ecx", frame->ecx);
        panic_line_hex(&line, "edx", frame->edx);
        panic_line_hex(&line, "esi", frame->esi);
        panic_line_hex(&line, "edi", frame->edi);
        panic_line_end(&line);
        panic_line_hex(&line, "ebp", frame->ebp);
        panic_line_hex(&line, "esp", esp);
        panic_line_hex(&line, "eip", frame->ip);
        panic_line_hex(&line, "eflags", frame->flags);
        panic_line_hex(&line, "cs", frame->cs & 0xffff);
        panic_line_hex(&line, "ss", ss);
        panic_line_end(&line);
    }
    else
    {
        // PANIC saves no registers: show where it was called from, with the caller's ESP and
        // EBP as they are after the call returns.
        uint32_t ebp = panic_ebp;
        if (panic_stack(ebp, 8))
        {
            const uint32_t *words = (const uint32_t *)(uintptr_t)ebp;
            panic_line_hex(&line, "eip", words[1]);
            panic_line_hex(&line, "esp", ebp + 8);
            panic_line_hex(&line, "ebp", words[0]);
        }
        panic_line_hex(&line, "cs", read_cs());
        panic_line_hex(&line, "ss", read_ss());
        panic_line_str(&line, " (PANIC's caller; other registers not saved)");
        panic_line_end(&line);
    }

    panic_line_hex(&line, "cr0", read_cr0());
    panic_line_hex(&line, "cr2", frame ? cr2 : read_cr2());
    panic_line_hex(&line, "cr3", read_cr3());
    panic_line_hex(&line, "cr4", read_cr4());
    panic_line_end(&line);
}

void arch_backtrace(const struct interrupt_frame *frame, uintptr_t panic_ebp, uintptr_t panic_return)
{
    uint32_t first[2];
    int count = 0;
    uint32_t ebp = panic_ebp;
    if (frame)
    {
        first[count++] = frame->ip;
        ebp = 0;
        if (!arch_frame_from_user(frame))
        {
            // The interrupted ring 0 stack starts right above the frame's flags.
            uint32_t esp = (uintptr_t)&frame->esp;
            if (panic_stack(esp, 4) && panic_called(*(const uint32_t *)(uintptr_t)esp, frame))
            {
                first[count++] = *(const uint32_t *)(uintptr_t)esp;
            }
            ebp = frame->ebp;
        }
    }
    else
    {
        // #0 is in PANIC, like an exception's #0 is the faulting instruction; from #1 on every
        // frame is a return address.
        first[count++] = panic_return;
    }
    panic_backtrace(first, count, ebp);
}
