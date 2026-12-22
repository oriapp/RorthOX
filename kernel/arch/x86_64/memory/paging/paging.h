#ifndef PAGING_H
#define PAGING_H

#include <stdbool.h>
#include <stdint.h>

// The calls kernel_main and process.c still make by their i686 names. Long mode paging comes
// later; until then kernel/arch/x86_64/stub.c has placeholders that halt.
#define PAGING_IS_PRESENT 0x1
#define PAGING_IS_WRITEABLE 0x2
#define PAGING_ACCESS_FROM_ALL 0x4
#define PAGING_PAGE_SIZE 4096

// A user address space: its top-level table.
struct paging_4gb_chunk
{
    uint64_t *pml4;
};

struct paging_4gb_chunk *paging_new_4gb(uint8_t flags);
void paging_switch(struct paging_4gb_chunk *chunk);
void enable_paging(void);
bool paging_range_is_private(struct paging_4gb_chunk *chunk, void *virt, void *end);

#endif // !PAGING_H
