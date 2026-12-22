#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <asm/page.h>
#include "arch/arch.h"
#include "config.h"
#include "cpu.h"
#include "pgtable.h"
#include "kernel.h"
#include "include/kernel/klog.h"
#include "task/task.h"

/*
 * CONFIG_DEBUG_WX: after paging_init, walks the tables in CR3 and checks the rules paging.c
 * builds them by, so a later change that breaks one panics at boot instead of leaving a hole:
 * nothing in the lower half, no user bit in any entry (one would give ring 3 kernel memory and
 * void SMEP and SMAP there), no page both writable and executable, code only in .text and .asm,
 * nothing writable from .text to the end of .rodata, the kernel's physical [1 MiB, 6 MiB) only
 * through the kernel window, every guard page absent, CR0.WP set, and the GDT and IDT in the
 * kernel half.
 */

extern char __text_start[];
extern char __rodata_start[];
extern char __data_start[];

static uint64_t wx_leaves;

static uint64_t read_cr0(void)
{
    uint64_t value;
    asm volatile("mov %%cr0, %0" : "=r"(value));
    return value;
}

static uint64_t read_cr3(void)
{
    uint64_t value;
    asm volatile("mov %%cr3, %0" : "=r"(value));
    return value;
}

// The kernel's printf has no 64-bit conversion: the address as its four table indexes.
static __attribute__((noreturn)) void wx_fail(const char *what, uintptr_t va)
{
    klog_err("wx", "%s at pml4 %u pdpt %u pd %u pt %u", what, PTE_INDEX(va, 3), PTE_INDEX(va, 2),
             PTE_INDEX(va, 1), PTE_INDEX(va, 0));
    panic("paging: W^X check failed");
}

static void wx_leaf(uintptr_t va, int level, uint64_t entry, bool writable, bool executable)
{
    uint64_t size = 1ULL << (12 + 9 * level);
    uintptr_t text = (uintptr_t)__text_start;
    uintptr_t rodata = (uintptr_t)__rodata_start;
    uintptr_t data = (uintptr_t)__data_start;
    uint64_t phys = PTE_PAGE_ADDR(entry, level);
    bool nx = paging_nx_in_use();
    wx_leaves++;
    if (nx && writable && executable)
    {
        wx_fail("writable and executable", va);
    }
    if (nx && executable && (va < text || va + size > rodata))
    {
        wx_fail("executable outside .text", va);
    }
    if (writable && va < data && va + size > text)
    {
        wx_fail("writable code or read-only data", va);
    }
    if (phys < RORTHOX_KERNEL_TSS_STACK_TOP && phys + size > RORTHOX_KERNEL_LOAD_ADDRESS &&
        va != KERNEL_STACK_VA(phys))
    {
        wx_fail("kernel memory outside the kernel window", va);
    }
}

static void wx_absent(const uint64_t *pml4, uintptr_t va, const char *what)
{
    uint64_t leaf;
    if (paging_lookup(pml4, va, &leaf))
    {
        wx_fail(what, va);
    }
}

// Calls wx_leaf for each page the table at level maps; va is the table's first address. The
// permission bits are those of the walk so far.
static void wx_walk(const uint64_t *table, int level, uintptr_t va, bool writable, bool executable)
{
    for (unsigned int i = 0; i < PTE_ENTRIES; i++)
    {
        uint64_t entry = table[i];
        uintptr_t at = va + ((uintptr_t)i << (12 + 9 * level));
        if (level == 3)
        {
            // Sign-extend bit 47 into a canonical address.
            at = i >= PTE_ENTRIES / 2 ? at | 0xFFFF000000000000UL : at;
        }
        if (!(entry & PTE_P))
        {
            continue;
        }
        if (level == 3 && i < PTE_ENTRIES / 2)
        {
            wx_fail("lower half mapped", at);
        }
        if (entry & PTE_U)
        {
            wx_fail("user bit in the kernel half", at);
        }
        bool w = writable && (entry & PTE_W);
        bool x = executable && !(entry & PTE_NX);
        if (level == 0 || ((level == 1 || level == 2) && (entry & PTE_PS)))
        {
            wx_leaf(at, level, entry, w, x);
            continue;
        }
        wx_walk(phys_to_virt(entry & PTE_ADDR), level - 1, at, w, x);
    }
}

void wx_check(void)
{
    const uint64_t *pml4 = phys_to_virt(read_cr3() & PTE_ADDR);
    wx_leaves = 0;
    wx_walk(pml4, 3, 0, true, true);

    wx_absent(pml4, KERNEL_STACK_VA(RORTHOX_KERNEL_BOOT_STACK_TOP - RORTHOX_KERNEL_BOOT_STACK_SIZE - PAGE_4K),
              "boot stack guard mapped");
    for (int i = 0; i < IST_STACKS; i++)
    {
        wx_absent(pml4, ist_guard(i), "IST guard mapped");
    }
    for (uint64_t slot = 0; slot < RORTHOX_MAX_PROCESSES; slot++)
    {
        uint64_t top = RORTHOX_KERNEL_TSS_STACK_TOP - slot * TASK_KERNEL_STACK_SIZE;
        wx_absent(pml4, KERNEL_STACK_VA(top - TASK_KERNEL_STACK_SIZE), "kernel stack guard mapped");
    }

    struct descriptor_pointer gdtr;
    struct descriptor_pointer idtr;
    asm volatile("sgdt %0" : "=m"(gdtr));
    asm volatile("sidt %0" : "=m"(idtr));
    if (!(read_cr0() & CR0_WP))
    {
        wx_fail("CR0.WP clear", 0);
    }
    if (gdtr.base < RORTHOX_KERNEL_VIRTUAL_BASE || idtr.base < RORTHOX_KERNEL_VIRTUAL_BASE)
    {
        wx_fail("GDT or IDT outside the kernel window", gdtr.base < RORTHOX_KERNEL_VIRTUAL_BASE ? gdtr.base : idtr.base);
    }
    klog_debug("wx", "%u leaves checked", (unsigned int)wx_leaves);
}
