#ifndef _ASM_PAGE_H
#define _ASM_PAGE_H

// The x86-64 side of the memory part of kernel/arch/arch.h. The address space it describes:
// physical memory at the direct map (ARCH_DIRECT_MAP_OFFSET + phys), the kernel image and its
// stacks at the kernel window (RORTHOX_KERNEL_VIRTUAL_BASE + phys), programs in the lower half.
// The kernel's tables are built in paging.c, the user address spaces (arch_vm_*) in vm.c.

#include <stddef.h>
#include <stdint.h>
#include "config.h"
#include "include/kernel/user.h"
#include "memory/paging/paging.h"

#define ARCH_PAGE_INLINE static inline __attribute__((always_inline))

// The physical memory the heap's frame table covers: 64 GiB. The direct map of that much fits in one
// PML4 entry (512 GiB), and the table with the heap checks' side tables (about 5 bytes per frame,
// 82 MiB at the limit) still fits under ARCH_EARLY_PHYS_MAX, where kheap_init must write it.
#define ARCH_PHYS_LIMIT 0x1000000000ULL
// The last physical byte the boot code can read through phys_to_virt before the kernel builds its own tables.
// kheap_init puts the frame table under it too.
#define ARCH_EARLY_PHYS_MAX 0x3FFFFFFFU
// Host checks may set ARCH_TEST_DIRECT_MAP_OFFSET to put the direct map where they can map memory
// (as on i686, asm/page.h there).
#ifdef ARCH_TEST_DIRECT_MAP_OFFSET
#define ARCH_DIRECT_MAP_OFFSET ARCH_TEST_DIRECT_MAP_OFFSET
#else
#define ARCH_DIRECT_MAP_OFFSET 0xFFFF800000000000UL
#endif
// The first address above the lower (user) half of a 48-bit address space.
#define ARCH_USER_TOP 0x0000800000000000UL

ARCH_PAGE_INLINE uintptr_t virt_to_phys(const void *virt)
{
    uintptr_t address = (uintptr_t)virt;
    if (address >= RORTHOX_KERNEL_VIRTUAL_BASE)
    {
        return address - RORTHOX_KERNEL_VIRTUAL_BASE;
    }
    return address - ARCH_DIRECT_MAP_OFFSET;
}

ARCH_PAGE_INLINE void *phys_to_virt(uintptr_t phys)
{
    return (void *)(phys + ARCH_DIRECT_MAP_OFFSET);
}

ARCH_PAGE_INLINE int arch_is_user_addr(user_addr_t addr)
{
    return addr < ARCH_USER_TOP;
}

#define KERNEL_STACK_VA(phys) ((phys) + RORTHOX_KERNEL_VIRTUAL_BASE)

typedef struct paging_4gb_chunk arch_vm_t;

// Mapping flags (arch_vm_map_range): present is implied. VM_EXEC isn't a PTE bit (bit 3 is PWT):
// a page mapped without it gets NX when the CPU has NX on.
#define VM_WRITE PAGING_IS_WRITEABLE
#define VM_USER PAGING_ACCESS_FROM_ALL
#define VM_EXEC 0x8

arch_vm_t *arch_vm_new(const arch_vm_t *kernel);
void arch_vm_free(arch_vm_t *vm);
void arch_vm_switch(arch_vm_t *vm);
int arch_vm_map_range(arch_vm_t *vm, user_addr_t uaddr, uintptr_t phys, size_t count, int flags);
int arch_vm_user_translate(arch_vm_t *vm, user_addr_t uaddr, int write, uintptr_t *phys);

#endif // !_ASM_PAGE_H
