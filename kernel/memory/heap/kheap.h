#ifndef LHEAP_H
#define LHEAP_H
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

void kheap_init(void);
void *kmalloc(size_t size);
void *kzalloc(size_t size);
void kfree(void *ptr);
// The size kmalloc was asked for, for the allocation that starts at ptr. 0 if ptr doesn't
// start one, and always 0 without CONFIG_HEAP_CHECKS (only the checks record sizes).
size_t kheap_allocation_size(void *ptr);

// With CONFIG_HEAP_CHECKS, kfree fills freed blocks with KHEAP_POISON and kmalloc fills the
// bytes after the requested size, up to the end of the last block, with KHEAP_CANARY (the
// values of Linux's POISON_FREE and SLUB_RED_ACTIVE). A changed byte panics with one of these.
#define KHEAP_POISON 0x6B
#define KHEAP_CANARY 0xCC
#define KHEAP_PANIC_WRITE_AFTER_FREE "heap: write after free"
#define KHEAP_PANIC_WRITE_PAST_END "heap: write past the end"

#ifdef __cplusplus
}
#endif

#endif // !LHEAP_H