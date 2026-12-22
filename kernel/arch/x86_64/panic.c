#include <stddef.h>
#include <stdint.h>
#include "arch/arch.h"
#include "include/kernel/panic.h"
#include "config.h"
#include "cpu.h"
#include "pgtable.h"
#include "task/task.h"

/*
 * The x86-64 parts of the panic report (kernel/panic.c): the registers of the fatal exception or
 * of PANIC's caller, the stack the CPU put the exception frame on, the control registers and
 * EFER, and the backtrace along the RBP chain. Every read of a stack is checked first, so a broken
 * stack shortens the report instead of faulting in it.
 */

#define PANIC_FRAMES_MAX 16

// Linker script: the kernel's code, .text and .asm.
extern char __text_start[];
extern char __text_end[];

static uint64_t read_cr0(void)
{
    uint64_t value;
    asm volatile("mov %%cr0, %0" : "=r"(value));
    return value;
}

static uint64_t read_cr2(void)
{
    uint64_t value;
    asm volatile("mov %%cr2, %0" : "=r"(value));
    return value;
}

static uint64_t read_cr3(void)
{
    uint64_t value;
    asm volatile("mov %%cr3, %0" : "=r"(value));
    return value;
}

static uint64_t read_cr4(void)
{
    uint64_t value;
    asm volatile("mov %%cr4, %0" : "=r"(value));
    return value;
}

// Every CPU with long mode has EFER (Intel SDM Vol. 4, IA32_EFER).
static uint64_t read_efer(void)
{
    uint32_t low;
    uint32_t high;
    asm volatile("rdmsr" : "=a"(low), "=d"(high) : "c"(IA32_EFER));
    return (uint64_t)high << 32 | low;
}

// A move from a segment register to a 64-bit register zero-extends the selector (Intel SDM Vol.
// 2B, MOV).
static uint64_t read_cs(void)
{
    uint64_t value;
    asm volatile("mov %%cs, %0" : "=r"(value));
    return value;
}

static uint64_t read_ss(void)
{
    uint64_t value;
    asm volatile("mov %%ss, %0" : "=r"(value));
    return value;
}

enum panic_stack_id
{
    STACK_NONE,
    STACK_BOOT,
    STACK_TASKS,
    STACK_IST1, // then IST2 and IST3
};

// The stack that holds [addr, addr + len): the boot stack, one task kernel stack slot above its
// guard page or an IST stack, all in the kernel window, which maps them in every address space.
// STACK_NONE when it is in none of them, or runs into a guard page (paging.c doesn't map them).
static int panic_stack(uintptr_t addr, size_t len)
{
    uintptr_t boot_top = KERNEL_STACK_VA(RORTHOX_KERNEL_BOOT_STACK_TOP);
    uintptr_t tasks_top = KERNEL_STACK_VA(RORTHOX_KERNEL_TSS_STACK_TOP);
    if (addr >= boot_top - RORTHOX_KERNEL_BOOT_STACK_SIZE && addr <= boot_top - len)
    {
        return STACK_BOOT;
    }
    if (addr < tasks_top && addr >= tasks_top - (uintptr_t)RORTHOX_MAX_PROCESSES * TASK_KERNEL_STACK_SIZE)
    {
        uintptr_t slot = (tasks_top - 1 - addr) / TASK_KERNEL_STACK_SIZE;
        uintptr_t slot_top = tasks_top - slot * TASK_KERNEL_STACK_SIZE;
        uintptr_t lowest = slot_top - TASK_KERNEL_STACK_SIZE + TASK_KERNEL_STACK_BAND;
        return addr >= lowest && len <= slot_top - addr ? STACK_TASKS : STACK_NONE;
    }
    int ist = ist_stack_of(addr, len);
    return ist ? STACK_IST1 + ist - 1 : STACK_NONE;
}

static const char *panic_stack_name(int stack)
{
    static const char *const names[] = {"?", "boot", "tasks", "ist1", "ist2", "ist3"};
    _Static_assert(sizeof(names) / sizeof(names[0]) == STACK_IST1 + IST_STACKS, "a name per stack");
    return names[stack];
}

static int32_t read_rel32(const uint8_t *p)
{
    return (int32_t)(p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24);
}

// A fault at a function's first instruction comes before its push rbp, so the RBP chain skips
// the caller. The word at the interrupted RSP is then the return address, and the call just
// before it went to the faulting address: a call rel32 (E8 cd, the target is the return address
// plus the sign-extended offset) or a call through a register (FF /2, mod 11: FF D0+r, with a
// REX.B prefix 41 for r8 to r15), whose value is still in the frame (Intel SDM Vol. 2A, CALL).
// A 41 that only ends the instruction before reads as REX.B, so that check fails: the word is
// left out, as is anything else (a fault further into a function).
static int panic_called(uintptr_t ret, const struct interrupt_frame *frame)
{
    if (ret < (uintptr_t)__text_start + 6 || ret > (uintptr_t)__text_end)
    {
        return 0;
    }
    const uint8_t *after = (const uint8_t *)ret;
    if (after[-5] == 0xe8 && ret + (int64_t)read_rel32(after - 4) == frame->ip)
    {
        return 1;
    }
    if (after[-2] == 0xff && (after[-1] & 0xf8) == 0xd0)
    {
        // ModRM r/m order; a call through rsp is never right, so its slot holds 0.
        const uint64_t low[8] = {frame->rax, frame->rcx, frame->rdx, frame->rbx, 0, frame->rbp, frame->rsi, frame->rdi};
        const uint64_t high[8] = {frame->r8, frame->r9, frame->r10, frame->r11, frame->r12, frame->r13, frame->r14, frame->r15};
        const uint64_t *regs = after[-3] == 0x41 ? high : low;
        return regs[after[-1] & 7] == frame->ip;
    }
    return 0;
}

static void panic_frame_line(int index, uintptr_t address)
{
    struct panic_line line = {.len = 0};
    panic_line_str(&line, "#");
    panic_line_dec(&line, index);
    panic_line_addr(&line, 0, address);
    panic_line_end(&line);
}

// The first count addresses, then the RBP chain: [rbp] is the caller's RBP, [rbp + 8] the
// return address. Each RBP must be 8-aligned, inside the stack the chain started on, and above
// the one before it, so the walk ends on a broken or user chain and after 16 frames.
static void panic_backtrace(const uintptr_t *first, int count, uintptr_t rbp)
{
    struct panic_line line = {.len = 0};
    panic_line_str(&line, "backtrace:");
    panic_line_end(&line);
    int index = 0;
    for (; index < count; index++)
    {
        panic_frame_line(index, first[index]);
    }
    // rbp 0 ends the chain at once: kernel_start64 starts it with 0, and a frame from ring 3 has none.
    int stack = rbp ? panic_stack(rbp, 16) : STACK_NONE;
    while (index < PANIC_FRAMES_MAX && stack && !(rbp & 7))
    {
        const uintptr_t *words = (const uintptr_t *)rbp;
        panic_frame_line(index++, words[1]);
        uintptr_t next = words[0];
        if (next <= rbp || panic_stack(next, 16) != stack)
        {
            break;
        }
        rbp = next;
    }
}

void arch_panic_registers(const struct interrupt_frame *frame, uintptr_t cr2, uintptr_t panic_ebp)
{
    struct panic_line line = {.len = 0};
    if (frame)
    {
        // The CPU pushes RSP and SS from ring 0 too, so the frame has the interrupted stack. For a
        // #DF the saved CS:RIP is undefined (SDM Vol. 3A 6.15, Interrupt 8), so the registers and
        // the backtrace below may be wrong; every read is still checked first. stack= is where
        // the CPU put this frame: an IST stack for the vectors that have one.
        panic_line_addr(&line, "rax", frame->rax);
        panic_line_addr(&line, "rbx", frame->rbx);
        panic_line_addr(&line, "rcx", frame->rcx);
        panic_line_addr(&line, "rdx", frame->rdx);
        panic_line_end(&line);
        panic_line_addr(&line, "rsi", frame->rsi);
        panic_line_addr(&line, "rdi", frame->rdi);
        panic_line_addr(&line, "rbp", frame->rbp);
        panic_line_addr(&line, "rsp", frame->rsp);
        panic_line_end(&line);
        panic_line_addr(&line, "r8", frame->r8);
        panic_line_addr(&line, "r9", frame->r9);
        panic_line_addr(&line, "r10", frame->r10);
        panic_line_addr(&line, "r11", frame->r11);
        panic_line_end(&line);
        panic_line_addr(&line, "r12", frame->r12);
        panic_line_addr(&line, "r13", frame->r13);
        panic_line_addr(&line, "r14", frame->r14);
        panic_line_addr(&line, "r15", frame->r15);
        panic_line_end(&line);
        panic_line_addr(&line, "rip", frame->ip);
        panic_line_hex(&line, "rflags", frame->flags);
        panic_line_hex(&line, "cs", frame->cs & 0xffff);
        panic_line_hex(&line, "ss", frame->ss & 0xffff);
        panic_line_str(&line, " stack=");
        panic_line_str(&line, panic_stack_name(panic_stack((uintptr_t)frame, sizeof(*frame))));
        panic_line_end(&line);
    }
    else
    {
        // PANIC saves no registers: show where it was called from, with the caller's RSP and
        // RBP as they are after the call returns.
        uintptr_t rbp = panic_ebp;
        if (panic_stack(rbp, 16))
        {
            const uintptr_t *words = (const uintptr_t *)rbp;
            panic_line_addr(&line, "rip", words[1]);
            panic_line_addr(&line, "rsp", rbp + 16);
            panic_line_addr(&line, "rbp", words[0]);
        }
        panic_line_hex(&line, "cs", read_cs());
        panic_line_hex(&line, "ss", read_ss());
        panic_line_end(&line);
        // On its own line: with 16-digit fields the register line has no room left for it.
        panic_line_str(&line, "(PANIC's caller; other registers not saved)");
        panic_line_end(&line);
    }

    // CR0, CR4 and EFER have nothing above bit 31 (their upper halves are reserved).
    panic_line_hex(&line, "cr0", read_cr0());
    panic_line_addr(&line, "cr2", frame ? cr2 : read_cr2());
    panic_line_addr(&line, "cr3", read_cr3());
    panic_line_hex(&line, "cr4", read_cr4());
    panic_line_hex(&line, "efer", read_efer());
    panic_line_end(&line);
}

void arch_backtrace(const struct interrupt_frame *frame, uintptr_t panic_ebp, uintptr_t panic_return)
{
    uintptr_t first[2];
    int count = 0;
    uintptr_t rbp = panic_ebp;
    if (frame)
    {
        first[count++] = frame->ip;
        rbp = 0;
        if (!arch_frame_from_user(frame))
        {
            uintptr_t rsp = frame->rsp;
            if (panic_stack(rsp, 8) && panic_called(*(const uintptr_t *)rsp, frame))
            {
                first[count++] = *(const uintptr_t *)rsp;
            }
            rbp = frame->rbp;
        }
    }
    else
    {
        // #0 is in PANIC, like an exception's #0 is the faulting instruction; from #1 on every
        // frame is a return address.
        first[count++] = panic_return;
    }
    panic_backtrace(first, count, rbp);
}
