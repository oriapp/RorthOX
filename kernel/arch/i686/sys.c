#include "include/kernel/sys.h"
#include "include/kernel/fpu.h"
#include "config.h"

int irqs_disabled(void)
{
    unsigned long flags;
    // "=r", not "=rm": a pop to an ESP-relative memory operand computes the address with the ESP
    // after the pop (Intel SDM Vol. 2B, POP).
    asm volatile("pushf; pop %0" : "=r"(flags));
    return !(flags & 0x200); // EFLAGS.IF, bit 9
}

int arch_cycles(uint64_t *cycles)
{
    // 0 not asked yet, 1 there is a TSC, 2 there isn't
    static int tsc_state;
    uint32_t max_leaf;
    uint32_t eax;
    uint32_t edx;

    if (tsc_state == 0)
    {
        tsc_state = 2;
        if (fpu_has_cpuid())
        {
            fpu_cpuid(0, &max_leaf, &edx);
            if (max_leaf >= 1)
            {
                fpu_cpuid(1, &eax, &edx);
                if (edx & CPUID_EDX_TSC)
                {
                    tsc_state = 1;
                }
            }
        }
    }
    if (tsc_state != 1)
    {
        return 0;
    }
    // RDTSC never faults at CPL 0 (CR4.TSD only limits CPL > 0); "=A" is EDX:EAX on i686.
    asm volatile("rdtsc" : "=A"(*cycles));
    return 1;
}
