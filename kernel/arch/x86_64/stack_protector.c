#include <stdint.h>
#include "include/kernel/stack_protector.h"
#include "include/kernel/fpu.h"
#include "include/kernel/sys.h"

// Not static and not const: protected functions load this word by symbol. Initialised data, so
// both boot paths load it from kernel.bin and the .bss clear in kernel.asm doesn't touch it.
uintptr_t __stack_chk_guard = STACK_GUARD_DEFAULT;

// no_stack_protector and noinline as on i686 (kernel/arch/i686/stack_protector.c): the guard
// changes here. Every CPU with long mode has CPUID.
__attribute__((no_stack_protector, noinline)) void stack_guard_init(void)
{
    uint32_t eax, ebx, ecx, edx;

    // A second call does nothing: a changed guard would fail every live protected frame.
    if (__stack_chk_guard != STACK_GUARD_DEFAULT)
    {
        return;
    }
    asm volatile("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(1), "c"(0));
    if (!(edx & CPUID_EDX_TSC))
    {
        return;
    }

    // RDTSC at CPL 0 never faults (Intel SDM Vol. 2B, RDTSC). The low bits change fastest, so they
    // move up past the low byte, which the guard keeps at 0.
    uint32_t low;
    uint32_t high;
    asm volatile("rdtsc" : "=a"(low), "=d"(high));
    uint64_t tsc = ((uint64_t)high << 32) | low;
    uint64_t guard = (STACK_GUARD_DEFAULT ^ (tsc << 8) ^ (tsc >> 56)) & ~0xffull;
    if (guard)
    {
        __stack_chk_guard = guard;
    }
}

void __stack_chk_fail(void)
{
    PANIC(STACK_SMASH_MESSAGE, __FILE__, __LINE__);
}
