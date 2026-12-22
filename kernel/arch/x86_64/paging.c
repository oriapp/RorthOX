#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <asm/page.h>
#include "arch/arch.h"
#include "config.h"
#include "cpu.h"
#include "pgtable.h"
#include "kernel.h"
#include "include/kernel/assert.h"
#include "include/kernel/klog.h"
#include "include/kernel/vga.h"
#include "memory/memory.h"
#include "memory/heap/heap.h"
#include "memory/heap/kheap.h"
#include "memory/memmap.h"
#include "task/task.h"

/*
 * The kernel's page tables. boot32.asm's bootstrap tables map the first 1 GiB three times, all
 * writable and executable; these replace them, once, with IF=0 on the boot stack:
 *   kernel window (KERNEL_VIRTUAL_BASE + phys), 4 KiB pages: .text and .asm read and execute,
 *     .rodata read only, .data and .bss writable except the IST guard pages, the boot stack
 *     without the page under it, and each task kernel stack slot without its bottom page;
 *   direct map (ARCH_DIRECT_MAP_OFFSET + phys): [4 KiB, 1 MiB) in 4 KiB pages (VGA, the boot
 *     sector's memory map), and the usable RAM from KERNEL_TSS_STACK_TOP to ARCH_PHYS_LIMIT,
 *     in 2 MiB pages where it can.
 * Nothing else: no lower half (VA 0 faults), no second mapping of the kernel's physical
 * [1 MiB, 6 MiB), whose guard pages could otherwise be reached around. Everything but code is NX
 * when EFER.NXE is on. The tables pointing to tables are present and writable, never user and
 * never NX, so the leaves alone give a page's permission.
 */

_Static_assert(TASK_KERNEL_STACK_BAND == PAGE_4K, "the bottom page of each kernel stack slot is its guard");
_Static_assert(TASK_KERNEL_STACK_SIZE % PAGE_4K == 0, "kernel stack slots are whole pages");
_Static_assert(RORTHOX_KERNEL_BOOT_STACK_TOP % PAGE_4K == 0 && RORTHOX_KERNEL_BOOT_STACK_SIZE % PAGE_4K == 0,
               "the boot stack is whole pages");
_Static_assert(ARCH_PHYS_LIMIT <= 512 * PAGE_1G, "the direct map fits one PML4 entry");
_Static_assert(ARCH_DIRECT_MAP_OFFSET % (512 * PAGE_1G) == 0, "the direct map starts a PML4 entry");

// Linker script: where the permissions change.
extern char __text_start[];
extern char __text_end[];
extern char __rodata_start[];
extern char __data_start[];
extern char __bss_end[];

// Pages the checks below must find.
extern uint64_t gdt[];
extern struct heap_table kernel_heap_table;
extern char idt[];

#define LOW_MEMORY_END 0x100000

static uint64_t *kernel_pml4;
static uint64_t pte_nx; // PTE_NX when EFER.NXE is set, else 0
static uint32_t paging_tables;
// Set once CR3 holds kernel_pml4. The kernel half is then frozen: every process's tables copy
// its PML4 entries once, so a new entry there or a new window page would be missing in them.
static bool paging_final;

static uint64_t read_efer(void)
{
    uint32_t low;
    uint32_t high;
    asm volatile("rdmsr" : "=a"(low), "=d"(high) : "c"(IA32_EFER));
    return (uint64_t)high << 32 | low;
}

int paging_nx_in_use(void)
{
    return pte_nx != 0;
}

// A zeroed table from the frame table. Its frame must lie under the bootstrap map, which is
// still in CR3 while these tables are filled; first-fit hands out low frames first. kmalloc
// writes nothing into a whole block, so the frame is checked before the first write to it.
static uint64_t *table_alloc(void)
{
    KASSERT(!paging_final);
    uint64_t *table = kmalloc(PAGE_4K);
    if (!table)
    {
        panic("paging: no memory for the kernel's page tables");
    }
    KASSERT(((uintptr_t)table & (PAGE_4K - 1)) == 0);
    KASSERT(virt_to_phys(table) <= ARCH_EARLY_PHYS_MAX - (PAGE_4K - 1));
    memset(table, 0, PAGE_4K);
    paging_tables++;
    return table;
}

// The table entry index of table points to, made when it isn't there yet.
static uint64_t *table_next(uint64_t *table, unsigned int index)
{
    uint64_t entry = table[index];
    if (entry & PTE_P)
    {
        KASSERT(!(entry & PTE_PS));
        return phys_to_virt(entry & PTE_ADDR);
    }
    uint64_t *next = table_alloc();
    table[index] = virt_to_phys(next) | PTE_P | PTE_W;
    return next;
}

// Maps one page of level 0 (4 KiB) or 1 (2 MiB) at va. Nothing is mapped twice.
static void map_page(uintptr_t va, uint64_t phys, uint64_t flags, int level)
{
    KASSERT(!paging_final);
    uint64_t *table = kernel_pml4;
    for (int l = 3; l > level; l--)
    {
        table = table_next(table, PTE_INDEX(va, l));
    }
    uint64_t *entry = &table[PTE_INDEX(va, level)];
    KASSERT(!(*entry & PTE_P));
    *entry = phys | flags | PTE_P | (level ? PTE_PS : 0);
}

// Maps [va, va + size) to [phys, phys + size), all page multiples; 2 MiB pages where large_ok
// and both addresses are 2 MiB-aligned with 2 MiB left.
static void map_range(uintptr_t va, uint64_t phys, uint64_t size, uint64_t flags, bool large_ok)
{
    KASSERT(((va | phys | size) & (PAGE_4K - 1)) == 0);
    while (size)
    {
        if (large_ok && !((va | phys) & (PAGE_2M - 1)) && size >= PAGE_2M)
        {
            map_page(va, phys, flags, 1);
            va += PAGE_2M;
            phys += PAGE_2M;
            size -= PAGE_2M;
            continue;
        }
        map_page(va, phys, flags, 0);
        va += PAGE_4K;
        phys += PAGE_4K;
        size -= PAGE_4K;
    }
}

// Maps the window pages of the kernel's physical [start, end).
static void map_window(uint64_t start, uint64_t end, uint64_t flags)
{
    map_range(KERNEL_STACK_VA(start), start, end - start, flags, false);
}

uint64_t paging_lookup(const uint64_t *pml4, uintptr_t va, uint64_t *leaf)
{
    const uint64_t *table = pml4;
    uint64_t allow = PTE_W | PTE_U;
    uint64_t deny = 0;
    // A non-canonical address (bits 63:47 not all equal) is never translated: it faults with #GP
    // (Intel SDM Vol. 3A 4.5), though its PML4 index would find an entry.
    int64_t high = (int64_t)va >> 47;
    if (high != 0 && high != -1)
    {
        return 0;
    }
    for (int level = 3; level >= 0; level--)
    {
        uint64_t entry = table[PTE_INDEX(va, level)];
        if (!(entry & PTE_P))
        {
            return 0;
        }
        allow &= entry;
        deny |= entry & PTE_NX;
        if (level == 0 || ((level == 1 || level == 2) && (entry & PTE_PS)))
        {
            *leaf = (entry & ~(PTE_W | PTE_U)) | allow | deny;
            return 1ULL << (12 + 9 * level);
        }
        table = phys_to_virt(entry & PTE_ADDR);
    }
    return 0;
}

void paging_load_directory(uint64_t *pml4)
{
    asm volatile("mov %0, %%cr3" : : "r"((uint64_t)virt_to_phys(pml4)) : "memory");
}

uint64_t paging_loaded_directory(void)
{
    uint64_t cr3;
    asm volatile("mov %%cr3, %0" : "=r"(cr3));
    return cr3 & PTE_ADDR;
}

// Before CR3 changes: everything the kernel touches from the CR3 write on, and everything an
// NMI or #DF entry touches, must be in the new tables. Run on the bootstrap tables, so a miss
// still gives a whole panic report instead of a triple fault.
static void paging_check(void)
{
    uintptr_t rsp;
    asm volatile("mov %%rsp, %0" : "=r"(rsp));
    const struct
    {
        const char *panic;
        uintptr_t va;
        int access; // 'x' code (present, not writable, executable), 'w' writable
    } rows[] = {
        {"paging: .text not mapped", (uintptr_t)__text_start, 'x'},
        {"paging: paging_init not mapped", (uintptr_t)paging_init, 'x'},
        {"paging: arch_mm_init not mapped", (uintptr_t)arch_mm_init, 'x'},
        {"paging: kernel_main not mapped", (uintptr_t)kernel_main, 'x'},
        {"paging: interrupt stubs not mapped", (uintptr_t)__text_end - 1, 'x'},
        {"paging: stack not mapped", rsp, 'w'},
        {"paging: boot stack top not mapped", KERNEL_STACK_VA(RORTHOX_KERNEL_BOOT_STACK_TOP) - 8, 'w'},
        {"paging: gdt not mapped", (uintptr_t)gdt, 'w'},
        {"paging: idt not mapped", (uintptr_t)idt, 'w'},
        {"paging: tss not mapped", (uintptr_t)&tss, 'w'},
        {"paging: ist1 not mapped", tss.ist[0] - 8, 'w'},
        {"paging: ist2 not mapped", tss.ist[1] - 8, 'w'},
        {"paging: ist3 not mapped", tss.ist[2] - 8, 'w'},
        {"paging: VGA not mapped", (uintptr_t)phys_to_virt(VGA_TEXT_PHYS), 'w'},
        {"paging: frame table not mapped", (uintptr_t)kernel_heap_table.entries, 'w'},
        {"paging: page tables not mapped", (uintptr_t)kernel_pml4, 'w'},
    };
    _Static_assert(IST_STACKS == 3, "a row per IST stack");
    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++)
    {
        uint64_t leaf = 0;
        bool ok = paging_lookup(kernel_pml4, rows[i].va, &leaf) != 0;
        if (rows[i].access == 'x')
        {
            ok = ok && !(leaf & PTE_W) && !(leaf & PTE_NX);
        }
        else
        {
            ok = ok && (leaf & PTE_W);
        }
        if (!ok)
        {
            panic(rows[i].panic);
        }
    }
}

void paging_init(const struct memmap *map)
{
    pte_nx = (read_efer() & EFER_NXE) ? PTE_NX : 0; // boot32.asm set it when CPUID has NX
    kernel_pml4 = table_alloc();

    // The kernel window, in the order of the image.
    uint64_t text = virt_to_phys(__text_start);
    uint64_t rodata = virt_to_phys(__rodata_start);
    uint64_t data = virt_to_phys(__data_start);
    uint64_t data_end = (virt_to_phys(__bss_end) + PAGE_4K - 1) & ~(PAGE_4K - 1);
    map_window(text, rodata, 0);
    map_window(rodata, data, pte_nx);
    for (uint64_t page = data; page < data_end; page += PAGE_4K)
    {
        bool guard = false;
        for (int i = 0; i < IST_STACKS; i++)
        {
            guard = guard || KERNEL_STACK_VA(page) == ist_guard(i);
        }
        if (!guard)
        {
            map_window(page, page + PAGE_4K, PTE_W | pte_nx);
        }
    }
    map_window(RORTHOX_KERNEL_BOOT_STACK_TOP - RORTHOX_KERNEL_BOOT_STACK_SIZE, RORTHOX_KERNEL_BOOT_STACK_TOP,
               PTE_W | pte_nx);
    for (uint64_t slot = 0; slot < RORTHOX_MAX_PROCESSES; slot++)
    {
        uint64_t top = RORTHOX_KERNEL_TSS_STACK_TOP - slot * TASK_KERNEL_STACK_SIZE;
        map_window(top - TASK_KERNEL_STACK_SIZE + TASK_KERNEL_STACK_BAND, top, PTE_W | pte_nx);
    }

    // The direct map: low memory without page 0, then the usable RAM above the kernel's fixed
    // area (the heap's frames, the frame table and these tables).
    map_range((uintptr_t)phys_to_virt(PAGE_4K), PAGE_4K, LOW_MEMORY_END - PAGE_4K, PTE_W | pte_nx, false);
    for (uint32_t i = 0; i < map->count; i++)
    {
        const struct memmap_region *region = &map->region[i];
        uint64_t start = region->base;
        uint64_t end = region->base + region->length; // never past 2^64 - 1 (memmap.h)
        if (region->type != MEMMAP_USABLE)
        {
            continue;
        }
        start = start < RORTHOX_KERNEL_TSS_STACK_TOP ? RORTHOX_KERNEL_TSS_STACK_TOP : start;
        end = end > ARCH_PHYS_LIMIT ? ARCH_PHYS_LIMIT : end;
        start = (start + PAGE_4K - 1) & ~(PAGE_4K - 1);
        end &= ~(PAGE_4K - 1);
        if (start < end)
        {
            map_range((uintptr_t)phys_to_virt(start), start, end - start, PTE_W | pte_nx, true);
        }
    }

    paging_check();
    // CR4.PGE is off, so this drops every translation of the bootstrap tables (Intel SDM Vol.
    // 3A 4.10.4.1). They are never used again.
    paging_load_directory(kernel_pml4);
    paging_final = true;
    klog_info("paging", "kernel page tables on, %u KiB, nx %s", (unsigned int)(paging_tables * (PAGE_4K / 1024)),
              pte_nx ? "on" : "off");
}
