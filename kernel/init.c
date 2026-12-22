// Initcalls: subsystems register their start function with core_initcall() .. late_initcall()
// (include/kernel/init.h), and kernel_main runs them all through do_initcalls().
#include <stdint.h>
#include "include/kernel/init.h"
#include "include/kernel/assert.h"
#include "include/kernel/klog.h"
#include "include/kernel/errname.h"
#include "include/kernel/sys.h"

// The linker script (kernel/arch/<arch>/linker.ld) checks the table holds whole entries of this size.
_Static_assert(sizeof(struct initcall) == 2 * sizeof(void *), "an initcall entry must be two pointers, as the linker script says");

// The linker script: the table, level 1 first
extern const struct initcall __initcall_start[];
extern const struct initcall __initcall_end[];

int initcall_debug;
static int initcalls_done;

static void do_one_initcall(const struct initcall *call)
{
    int debug = IS_ENABLED(CONFIG_INITCALL_DEBUG) && initcall_debug && call->name;
    uint64_t start = 0;
    uint64_t end = 0;
    int timed = 0;
    int res;

    if (debug)
    {
        klog_info("init", "calling %s", call->name);
        timed = arch_cycles(&start);
    }
    res = call->fn();
    if (debug)
    {
        // No 64-bit division or %ll in the kernel: the low 32 bits of the difference are enough.
        if (timed && arch_cycles(&end))
        {
            klog_info("init", "%s returned %d after %u cycles", call->name, res, (unsigned int)(end - start));
        }
        else
        {
            klog_info("init", "%s returned %d", call->name, res);
        }
    }
    if (res != 0)
    {
        if (call->name)
        {
            klog_warn("init", "%s failed: %s (%d)", call->name, errname(res), res);
        }
        else
        {
            klog_warn("init", "initcall at 0x%x failed: %s (%d)", (unsigned int)(uintptr_t)call->fn, errname(res),
                      res);
        }
    }
}

void do_initcalls(void)
{
    const struct initcall *call;

    KASSERT(irqs_disabled());
    KASSERT(!initcalls_done);
    initcalls_done = 1;
    // __initcall_start and __initcall_end bound one table that kernel/arch/i686/linker.ld lays out.
    // cppcheck-suppress comparePointers
    for (call = __initcall_start; call < __initcall_end; call++)
    {
        do_one_initcall(call);
    }
}
