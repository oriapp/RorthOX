#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <asm/page.h>
#include "arch/arch.h"
#include "cpu.h"
#include "pgtable.h"
#include "include/kernel/assert.h"
#include "memory/heap/kheap.h"
#include "status.h"

/*
 * User address spaces (arch_vm_t, arch.h). A process PML4 holds a copy of the kernel's entries
 * 256-511, made once in arch_vm_new: the kernel half is frozen once paging_init has loaded it
 * (paging.c), so the copy never goes stale, and every table under it stays the kernel's. Entries
 * 0-255, the lower half, are the process's own: every table there comes from arch_vm_map_range
 * and arch_vm_free gives it back. Allocations are mapped at their physical address
 * (process_user_address), below ARCH_PHYS_LIMIT; program segments and the stack at their fixed
 * user addresses. All of them lie in the lower half.
 *
 * Tables that point to tables in the lower half are P|W|U and never NX; the leaf alone restricts
 * (Intel SDM Vol. 3A 4.6: U/S and R/W must allow an access at every level, NX at any level
 * forbids a fetch). Every lower-half table is a 4 KiB table: no PS=1 entry is ever written there,
 * and a walk that finds one refuses it.
 *
 * The TLB rule: a lower-half entry is written only in an address space that is not loaded in
 * CR3. arch_vm_map_range refuses the one CR3 holds (read back, not remembered, so a CR3 write
 * that bypasses arch_vm_switch can't make the check stale), so the kernel must load its
 * own PML4 (or another task's) before it changes a task's mappings, as kernel_page does on every
 * entry from ring 3. Every return to ring 3 loads the task's PML4 through arch_vm_switch
 * (task_switch, task_page_task), and with CR4.PCIDE=0 a CR3 write drops every TLB entry and
 * paging-structure cache entry that isn't global (Vol. 3A 4.10.4.1). No user leaf has G, so no
 * translation a program used before a change survives into ring 3: no invlpg is needed. The
 * kernel never reaches a user address itself (it copies through the direct map), so a stale
 * entry under kernel CR3 is never used either.
 *
 * Everything here runs with IF=0 on one CPU: nothing else changes a PML4 between the checks
 * and the writes of one call.
 */

// The PML4 entries of the lower half: user addresses 0 to ARCH_USER_TOP - 1.
#define PML4_USER_ENTRIES 256

_Static_assert(ARCH_USER_TOP == (uint64_t)PML4_USER_ENTRIES << 39, "the lower half is PML4 entries 0-255");
_Static_assert(ARCH_PHYS_LIMIT <= ARCH_USER_TOP, "a program page's physical address is a user address");
_Static_assert(VM_WRITE == PTE_W && VM_USER == PTE_U, "VM_WRITE and VM_USER are their PTE bits");

// Whether CR3 holds vm's PML4 now (with CR4.PCIDE=0, CR3 bits 11:0 are flags, Vol. 3A 4.5).
static bool vm_loaded(const arch_vm_t *vm)
{
    return virt_to_phys(vm->pml4) == paging_loaded_directory();
}

void arch_vm_switch(arch_vm_t *vm)
{
    paging_load_directory(vm->pml4);
}

// kernel_page's name for it.
void paging_switch(struct paging_4gb_chunk *chunk)
{
    arch_vm_switch(chunk);
}

arch_vm_t *arch_vm_new(const arch_vm_t *kernel)
{
    // Only the kernel's own tables (kernel_paging_chunk) are a source: a process's lower half
    // isn't copied.
    KASSERT(kernel && kernel->pml4 && !kernel->kernel);
    // paging_init has built the kernel half (the direct map in entry 256, the window in 511), and
    // none of it is reachable from ring 3. Checked before allocating: a panic leaks nothing.
    KASSERT((kernel->pml4[PML4_USER_ENTRIES] & PTE_P) && (kernel->pml4[PTE_ENTRIES - 1] & PTE_P));
    for (int i = PML4_USER_ENTRIES; i < PTE_ENTRIES; i++)
    {
        KASSERT(!(kernel->pml4[i] & PTE_U));
    }
    uint64_t *pml4 = kzalloc(PAGE_4K);
    if (!pml4)
    {
        return NULL;
    }
    KASSERT(((uintptr_t)pml4 & (PAGE_4K - 1)) == 0); // CR3 holds bits 51:12 only

    arch_vm_t *vm = kzalloc(sizeof(*vm));
    if (!vm)
    {
        kfree(pml4);
        return NULL;
    }
    for (int i = PML4_USER_ENTRIES; i < PTE_ENTRIES; i++)
    {
        pml4[i] = kernel->pml4[i];
    }
    vm->pml4 = pml4;
    vm->kernel = kernel->pml4;
    return vm;
}

// Frees a lower-half table of the given level (2 a PDPT, 1 a page directory, 0 a page table)
// and the tables under it. The pages a page table maps belong to the process, not to this.
static void vm_free_table(uint64_t *table, int level)
{
    for (int i = 0; level > 0 && i < PTE_ENTRIES; i++)
    {
        uint64_t entry = table[i];
        if (entry & PTE_P)
        {
            KASSERT(!(entry & PTE_PS));
            vm_free_table(phys_to_virt(entry & PTE_ADDR), level - 1);
        }
    }
    kfree(table);
}

void arch_vm_free(arch_vm_t *vm)
{
    KASSERT(vm->kernel && !vm_loaded(vm)); // never the kernel's, never the one in CR3
    // The kernel half must still be the kernel's: its tables are shared and never freed here. The
    // CPU sets Accessed in either copy as it walks it.
    for (int i = PML4_USER_ENTRIES; i < PTE_ENTRIES; i++)
    {
        KASSERT((vm->pml4[i] & ~PTE_A) == (vm->kernel[i] & ~PTE_A));
    }
    for (int i = 0; i < PML4_USER_ENTRIES; i++)
    {
        uint64_t entry = vm->pml4[i];
        if (entry & PTE_P)
        {
            KASSERT(!(entry & PTE_PS));
            vm_free_table(phys_to_virt(entry & PTE_ADDR), 2);
        }
    }
    kfree(vm->pml4);
    kfree(vm);
}

// Counts in *needed the tables a mapping of the user range [start, end) must add, or returns
// -EINVARG when a walk through it meets a PS=1 entry (reserved in a PML4 entry, a 1 GiB or 2 MiB
// page below; never written in the lower half). The entries at level (3, 2, 1) each cover span
// bytes and point to one table of the level below: one is needed for each span the range
// touches whose walk stops before that entry.
static int vm_count_tables(const uint64_t *pml4, uintptr_t start, uintptr_t end, size_t *needed)
{
    *needed = 0;
    for (int level = 3; level >= 1; level--)
    {
        uintptr_t span = (uintptr_t)1 << (12 + 9 * level);
        // end <= ARCH_USER_TOP, so the next span's start never wraps.
        for (uintptr_t va = start; va < end; va = (va & ~(span - 1)) + span)
        {
            const uint64_t *table = pml4;
            int l = 3;
            for (; l >= level; l--)
            {
                uint64_t entry = table[PTE_INDEX(va, l)];
                if (!(entry & PTE_P))
                {
                    break;
                }
                if (entry & PTE_PS)
                {
                    return -EINVARG;
                }
                table = phys_to_virt(entry & PTE_ADDR);
            }
            if (l >= level)
            {
                (*needed)++;
            }
        }
    }
    return 0;
}

bool paging_range_is_private(struct paging_4gb_chunk *chunk, void *virt, void *end)
{
    size_t needed = 0;
    uintptr_t start = (uintptr_t)virt;
    uintptr_t stop = (uintptr_t)end;
    return stop <= ARCH_USER_TOP && vm_count_tables(chunk->pml4, start, stop, &needed) == 0 && needed == 0;
}

// The tables arch_vm_map_range allocated before its first write, chained through their first
// entry.
static uint64_t *vm_table_pop(uint64_t **list)
{
    uint64_t *table = *list;
    KASSERT(table);
    *list = (uint64_t *)(uintptr_t)table[0];
    table[0] = 0;
    return table;
}

static void vm_tables_free(uint64_t *list)
{
    while (list)
    {
        kfree(vm_table_pop(&list));
    }
}

// All or nothing, in three steps: check the arguments and every table entry on the way, allocate
// every table the range lacks, then write. A failure in the first two returns before the first
// write: the allocated tables were never linked, so freeing them changes no translation.
int arch_vm_map_range(arch_vm_t *vm, user_addr_t uaddr, uintptr_t phys, size_t count, int flags)
{
    if (!vm || !vm->pml4 || !vm->kernel || vm_loaded(vm))
    {
        return -EINVARG;
    }
    if ((flags & ~(VM_WRITE | VM_USER | VM_EXEC)) || ((uaddr | phys) & (PAGE_4K - 1)))
    {
        return -EINVARG;
    }
    // Page 0 stays unmapped (a NULL access faults), and the range stays in the canonical lower
    // half. The frames all lie below ARCH_PHYS_LIMIT, which keeps every address bit a PTE holds
    // below any CPU's MAXPHYADDR (at least 36, Vol. 3A 4.1.4): a higher one is a reserved bit.
    if (uaddr == 0 || uaddr >= ARCH_USER_TOP || count > (ARCH_USER_TOP - uaddr) / PAGE_4K)
    {
        return -EINVARG;
    }
    if (phys > ARCH_PHYS_LIMIT || count > (ARCH_PHYS_LIMIT - phys) / PAGE_4K)
    {
        return -EINVARG;
    }
    if (count == 0)
    {
        return 0;
    }

    uintptr_t end = uaddr + count * PAGE_4K;
    size_t needed = 0;
    int res = vm_count_tables(vm->pml4, uaddr, end, &needed);
    if (res < 0)
    {
        return res;
    }

    uint64_t *tables = NULL;
    for (size_t i = 0; i < needed; i++)
    {
        uint64_t *table = kzalloc(PAGE_4K);
        if (!table)
        {
            vm_tables_free(tables);
            return -ENOMEM;
        }
        KASSERT(((uintptr_t)table & (PAGE_4K - 1)) == 0);
        table[0] = (uint64_t)(uintptr_t)tables;
        tables = table;
    }

    // No G: a CR3 write must drop every user translation (the TLB rule above).
    uint64_t leaf = PTE_P | ((uint64_t)flags & (VM_WRITE | VM_USER));
    if (!(flags & VM_EXEC) && paging_nx_in_use())
    {
        leaf |= PTE_NX;
    }
    for (uintptr_t va = uaddr; va < end; va += PAGE_4K, phys += PAGE_4K)
    {
        uint64_t *table = vm->pml4;
        for (int level = 3; level >= 1; level--)
        {
            uint64_t *entry = &table[PTE_INDEX(va, level)];
            if (!(*entry & PTE_P))
            {
                *entry = virt_to_phys(vm_table_pop(&tables)) | PTE_P | PTE_W | PTE_U;
            }
            table = phys_to_virt(*entry & PTE_ADDR);
        }
        table[PTE_INDEX(va, 0)] = phys | leaf;
    }
    KASSERT(!tables); // the count and the writes walked the same entries
    return 0;
}

int arch_vm_user_translate(arch_vm_t *vm, user_addr_t uaddr, int write, uintptr_t *phys)
{
    // Only the lower half: a kernel-half or non-canonical address is never a program's.
    if (!vm || !vm->pml4 || !phys || uaddr >= ARCH_USER_TOP)
    {
        return -EINVARG;
    }
    uint64_t required = PTE_P | PTE_U | (write ? PTE_W : 0);
    const uint64_t *table = vm->pml4;
    for (int level = 3; level >= 1; level--)
    {
        uint64_t entry = table[PTE_INDEX(uaddr, level)];
        if ((entry & required) != required || (entry & PTE_PS))
        {
            return -EINVARG;
        }
        table = phys_to_virt(entry & PTE_ADDR);
    }
    uint64_t entry = table[PTE_INDEX(uaddr, 0)];
    if ((entry & required) != required)
    {
        return -EINVARG;
    }
    *phys = (entry & PTE_ADDR) | (uaddr & (PAGE_4K - 1));
    return 0;
}
