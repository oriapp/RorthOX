#ifndef _ASM_PAGE_H
#define _ASM_PAGE_H

// The i686 side of the memory part of kernel/arch/arch.h: the kernel's view of physical memory
// and the user address spaces, as thin wrappers around memory/paging/paging.c. Inlined even at
// -O0, so each call site is the call to the paging function it wraps.

#include <stddef.h>
#include <stdint.h>
#include "include/kernel/user.h"
#include "memory/paging/paging.h"
#include "status.h"

#define ARCH_PAGE_INLINE static inline __attribute__((always_inline))

// The physical memory the heap can describe: the top of the 32-bit address space, minus the last
// page so that the end still fits in 32 bits. Usable memory above it is left out.
#define ARCH_PHYS_LIMIT 0xFFFFF000ULL
// The last physical byte the boot code can read through phys_to_virt before the kernel builds its own tables.
#define ARCH_EARLY_PHYS_MAX 0xFFFFFFFFU

// The kernel maps all of memory at its own address, so a kernel pointer is the physical address.
// Host checks may set ARCH_TEST_DIRECT_MAP_OFFSET to see physical address p at p + offset, the
// shape of the x86-64 direct map: a user address used as a kernel pointer, or the other way
// round, then points at the wrong bytes.
#ifdef ARCH_TEST_DIRECT_MAP_OFFSET
#define ARCH_DIRECT_MAP_OFFSET ARCH_TEST_DIRECT_MAP_OFFSET
#else
#define ARCH_DIRECT_MAP_OFFSET 0
#endif

ARCH_PAGE_INLINE uintptr_t virt_to_phys(const void *virt)
{
    return (uintptr_t)virt - ARCH_DIRECT_MAP_OFFSET;
}

ARCH_PAGE_INLINE void *phys_to_virt(uintptr_t phys)
{
    return (void *)(phys + ARCH_DIRECT_MAP_OFFSET);
}

// 1 when addr is below the top of the user part of the address space. On i686 a program's pages
// can be wherever a heap frame is (up to ARCH_PHYS_LIMIT), so every address is; with the host
// checks' direct map, only addresses below it are.
ARCH_PAGE_INLINE int arch_is_user_addr(user_addr_t addr)
{
#ifdef ARCH_TEST_DIRECT_MAP_OFFSET
    return addr < ARCH_DIRECT_MAP_OFFSET;
#else
    (void)addr;
    return 1;
#endif
}

// The address the kernel uses for a kernel stack slot at physical address phys: the same one.
#define KERNEL_STACK_VA(phys) (phys)

// A user address space: a page directory (paging.h).
typedef struct paging_4gb_chunk arch_vm_t;

// Mapping flags: present is implied. i686 without PAE has no no-execute bit, so every page a
// program can read it can also run.
#define VM_WRITE PAGING_IS_WRITEABLE
#define VM_USER PAGING_ACCESS_FROM_ALL
#define VM_EXEC 0

ARCH_PAGE_INLINE arch_vm_t *arch_vm_new(const arch_vm_t *kernel)
{
    return paging_new_directory(kernel);
}

ARCH_PAGE_INLINE void arch_vm_free(arch_vm_t *vm)
{
    paging_free_4gb(vm);
}

ARCH_PAGE_INLINE void arch_vm_switch(arch_vm_t *vm)
{
    paging_switch(vm);
}

ARCH_PAGE_INLINE int arch_vm_map_range(arch_vm_t *vm, user_addr_t uaddr, uintptr_t phys, size_t count, int flags)
{
    if (count > INT32_MAX)
    {
        return -EINVARG;
    }
    return paging_map_range(vm, (void *)uaddr, (void *)phys, (int)count, flags | PAGING_IS_PRESENT);
}

ARCH_PAGE_INLINE int arch_vm_user_translate(arch_vm_t *vm, user_addr_t uaddr, int write, uintptr_t *phys)
{
    void *physical = 0;
    int res = paging_user_translate(vm->directory_entry, uaddr, write, &physical);
    if (res == 0)
    {
        *phys = (uintptr_t)physical;
    }
    return res;
}

#endif // !_ASM_PAGE_H
