#ifndef PAGING_H
#define PAGING_H

#include <stdbool.h>
#include <stdint.h>

// The calls kernel_main and process.c make by their i686 names. kernel/arch/x86_64/vm.c has the
// user address spaces; paging_new_4gb and enable_paging are placeholders in stub.c that halt
// until the kernel runs tasks.
#define PAGING_IS_PRESENT 0x1
#define PAGING_IS_WRITEABLE 0x2
#define PAGING_ACCESS_FROM_ALL 0x4
#define PAGING_PAGE_SIZE 4096

// An address space: its PML4 (a direct-map pointer), and for a process's the kernel PML4 whose
// entries 256-511 it copied (vm.c). kernel is NULL in the kernel's own, which nothing maps into.
struct paging_4gb_chunk
{
    uint64_t *pml4;
    const uint64_t *kernel;
};

struct paging_4gb_chunk *paging_new_4gb(uint8_t flags);
void paging_switch(struct paging_4gb_chunk *chunk);
void enable_paging(void);
// True when a mapping of [virt, end) in chunk allocates no table: every table on the way exists.
bool paging_range_is_private(struct paging_4gb_chunk *chunk, void *virt, void *end);

#endif // !PAGING_H
