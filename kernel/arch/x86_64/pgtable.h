#ifndef ARCH_X86_64_PGTABLE_H
#define ARCH_X86_64_PGTABLE_H

#include <stdint.h>

// 4-level paging (Intel SDM Vol. 3A 4.5): four tables of 512 8-byte entries. Level 3 is the
// PML4, 2 the PDPT, 1 the page directory, 0 the page table; each takes 9 bits of the address.
#define PTE_P 0x1ULL                   // present
#define PTE_W 0x2ULL                   // writable
#define PTE_U 0x4ULL                   // reachable from ring 3
#define PTE_A 0x20ULL                  // accessed: the CPU sets it on a walk through the entry
#define PTE_PS 0x80ULL                 // in a PDPT or PD entry: a 1 GiB or 2 MiB page, not a table
#define PTE_NX (1ULL << 63)            // no instruction fetch; a reserved bit unless EFER.NXE is set
#define PTE_ADDR 0x000FFFFFFFFFF000ULL // bits 51:12: the next table's or the 4 KiB page's address
#define PTE_ENTRIES 512
#define PAGE_4K 0x1000ULL
#define PAGE_2M 0x200000ULL
#define PAGE_1G 0x40000000ULL
#define PTE_INDEX(va, level) ((unsigned int)(((va) >> (12 + 9 * (level))) & (PTE_ENTRIES - 1)))
// The address of a page the entry at level maps (bits 51:12, 51:21 or 51:30; for a large page
// bit 12 is PAT, Table 4-17).
#define PTE_PAGE_ADDR(entry, level) ((entry) & PTE_ADDR & ~(((1ULL << (12 + 9 * (level))) - 1)))

#define IA32_EFER 0xc0000080
#define EFER_NXE (1ULL << 11)
#define CR0_WP (1ULL << 16)

// Walks the tables at pml4 (through the direct map) for va. Returns the size of the page that
// maps it (PAGE_4K, PAGE_2M or PAGE_1G), or 0 when it isn't mapped or va isn't canonical. *leaf
// gets the leaf entry with the permission of the whole walk: PTE_W and PTE_U only when every
// level has them, PTE_NX when any level has it.
uint64_t paging_lookup(const uint64_t *pml4, uintptr_t va, uint64_t *leaf);
// Loads CR3 with the physical address of pml4 (a direct-map or window pointer).
void paging_load_directory(uint64_t *pml4);
// The physical address of the PML4 CR3 holds now (bits 51:12).
uint64_t paging_loaded_directory(void);

#endif // !ARCH_X86_64_PGTABLE_H
