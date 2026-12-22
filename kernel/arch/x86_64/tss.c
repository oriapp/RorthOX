#include <stddef.h>
#include <stdint.h>
#include <asm/page.h>
#include "config.h"
#include "cpu.h"
#include "memory/memory.h"

// Writable and non-static: the CPU reads rsp0 and the IST pointers from it on every entry that
// uses them, and the debug tests find it by name.
struct tss64 tss;

// One IST stack and the page under it. The page is never used and paging.c never maps it: an
// overflow of the stack then faults there instead of running into the stack below. Page-aligned,
// so the gap is a whole page and nothing else shares it.
struct ist_stack
{
    uint8_t guard[4096];
    uint8_t stack[IST_STACK_SIZE];
} __attribute__((aligned(4096)));

_Static_assert(IST_STACK_SIZE % 4096 == 0, "an IST stack is whole pages");

// ist_stacks[n - 1] is the stack of IST n.
static struct ist_stack ist_stacks[IST_STACKS];

void tss_init(void)
{
    memset(&tss, 0, sizeof(tss));
    // The top of kernel stack slot 0 (task.h), as on i686. task_switch sets each task's own.
    tss.rsp[0] = KERNEL_STACK_VA(RORTHOX_KERNEL_TSS_STACK_TOP);
    // The CPU aligns RSP down to 16 bytes after loading it (Intel SDM Vol. 3A 6.14.2); the tops
    // are page-aligned already.
    for (int i = 0; i < IST_STACKS; i++)
    {
        tss.ist[i] = (uintptr_t)(ist_stacks[i].stack + IST_STACK_SIZE);
    }
    // No I/O permission bitmap: the map base is past the TSS limit, so ring 3 port I/O faults.
    tss.iomap_base = sizeof(tss);
    // ltr needs the available TSS descriptor in the loaded GDT (gdt_init) and marks it busy, so a
    // second ltr would be a #GP. Once, from arch_cpu_init.
    asm volatile("ltr %w0" : : "r"(RORTHOX_TSS_SELECTOR) : "memory");
}

int ist_stack_of(uintptr_t addr, size_t len)
{
    for (int i = 0; i < IST_STACKS; i++)
    {
        uintptr_t bottom = (uintptr_t)ist_stacks[i].stack;
        if (addr >= bottom && len <= IST_STACK_SIZE && addr <= bottom + IST_STACK_SIZE - len)
        {
            return i + 1;
        }
    }
    return 0;
}

uintptr_t ist_guard(int i)
{
    return (uintptr_t)ist_stacks[i].guard;
}
