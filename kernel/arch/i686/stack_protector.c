#include <stdint.h>
#include "include/kernel/stack_protector.h"
#include "include/kernel/fpu.h"
#include "include/kernel/sys.h"

// A terminator canary: bytes 00 0D FF 0A in memory (NUL, CR, 0xFF, LF), so a string copy that
// runs over a buffer stops at the first byte and can't write the canary back. It stays when the
// CPU has no TSC.
#define STACK_GUARD_DEFAULT 0x0aff0d00u

// Not static and not const: protected functions load these 4 bytes by symbol. Initialised data,
// so both boot paths load it from kernel.bin and the .bss clear in kernel.asm doesn't touch it.
uintptr_t __stack_chk_guard = STACK_GUARD_DEFAULT;

static uint32_t rotate_left(uint32_t value, unsigned int count)
{
    return (value << count) | (value >> (32 - count));
}

// no_stack_protector: the locals passed to fpu_cpuid by address would get a canary, and the check
// on return would compare it with the guard this function just changed. noinline: an inlined copy
// gets the caller's protection, not this attribute.
// CPUID goes through fpu.asm's helpers, which check EFLAGS.ID first: this runs before the IDT exists,
// so a #UD here would be a silent triple fault (Intel SDM Vol. 2A, CPUID).
__attribute__((no_stack_protector, noinline)) void stack_guard_init(void)
{
    uint32_t max_leaf = 0;
    uint32_t eax = 0;
    uint32_t edx = 0;

    // A second call does nothing: a changed guard would fail the check of every protected frame that
    // is live. The guard itself is the flag: a separate one would sit in .bss (a store there breaks
    // "all of .bss is zero at kernel_main") or in .data (it changes the loaded image).
    if (__stack_chk_guard != STACK_GUARD_DEFAULT)
    {
        return;
    }
    if (!fpu_has_cpuid())
    {
        return;
    }
    fpu_cpuid(0, &max_leaf, &edx);
    if (max_leaf < 1)
    {
        return;
    }
    fpu_cpuid(1, &eax, &edx);
    if (!(edx & CPUID_EDX_TSC))
    {
        return;
    }

    // RDTSC: the counter in EDX:EAX; #GP only with CR4.TSD set at CPL > 0, and this is CPL 0
    // (Intel SDM Vol. 2B, RDTSC). The low bits change fastest, so they move up past the low byte,
    // which the guard keeps at 0.
    uint32_t low;
    uint32_t high;
    asm volatile("rdtsc" : "=a"(low), "=d"(high));
    uint32_t guard = (STACK_GUARD_DEFAULT ^ rotate_left(low, 8) ^ rotate_left(high, 16)) & ~0xffu;
    if (guard)
    {
        __stack_chk_guard = guard;
    }
}

void __stack_chk_fail(void)
{
    PANIC(STACK_SMASH_MESSAGE, __FILE__, __LINE__);
}
