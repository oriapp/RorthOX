#ifndef LHEAP_H
#define LHEAP_H
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

struct memmap;

// The physical memory the heap can describe: the top of the 32-bit address space, minus the last page so
// that the end still fits in 32 bits. Usable memory above it is left out.
#define ARCH_PHYS_LIMIT 0xFFFFF000ULL
// The fewest free bytes the heap must have after boot, or the kernel panics: the kernel's page tables, which
// kernel_main allocates next (paging_new_4gb: 1024 tables, the directory and the chunk, a 4 KiB block each),
// and 1 MiB for the rest of the boot and the console shells.
#define KHEAP_MIN_BYTES ((1024 + 2) * 4096 + 1024 * 1024)

// Builds the heap from the firmware's memory map: one table entry per 4 KiB frame from address 0 to the end
// of the highest usable region, with everything but the usable regions above the kernel's fixed area
// (RORTHOX_KERNEL_TSS_STACK_TOP) and one guard block over it reserved. Panics when the map has too little
// memory for that.
void kheap_init(const struct memmap *map);
void *kmalloc(size_t size);
void *kzalloc(size_t size);
void kfree(void *ptr);
// The size kmalloc was asked for, for the allocation that starts at ptr. 0 if ptr doesn't
// start one, and always 0 without CONFIG_HEAP_CHECKS (only the checks record sizes).
size_t kheap_allocation_size(void *ptr);
// 1 when [ptr, ptr + size) lies in blocks the heap has handed out (taken): never the kernel's fixed area, a
// hole in the map or the table, so a bad pointer in the panic report never reaches device memory. Reads only
// the table entries of those blocks, after a bounds check. 0 for size 0.
int kheap_holds(const void *ptr, size_t size);

// With CONFIG_HEAP_CHECKS, kfree fills freed blocks with KHEAP_POISON and kmalloc fills the
// bytes after the requested size, up to the end of the last block, with KHEAP_CANARY (the
// values of Linux's POISON_FREE and SLUB_RED_ACTIVE). A changed byte panics with one of these.
#define KHEAP_POISON 0x6B
#define KHEAP_CANARY 0xCC
#define KHEAP_PANIC_WRITE_AFTER_FREE "heap: write after free"
#define KHEAP_PANIC_WRITE_PAST_END "heap: write past the end"
// kheap_init: the map has no room for the table, or less than KHEAP_MIN_BYTES free.
#define KHEAP_PANIC_NO_MEMORY "heap: not enough memory"

#ifdef __cplusplus
}
#endif

#endif // !LHEAP_H