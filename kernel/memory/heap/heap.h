#ifndef HEAP_H
#define HEAP_H
#include "config.h"
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HEAP_BLOCK_TABLE_ENTRY_TAKEN 0x01
#define HEAP_BLOCK_TABLE_ENTRY_FREE 0x00
// Never handed out and never freed: memory the firmware's map doesn't call usable, the kernel's own area
// and the table itself.
#define HEAP_BLOCK_TABLE_ENTRY_RESERVED 0x02
// The low 4 bits of an entry hold its type, the high bits the flags below.
#define HEAP_BLOCK_TABLE_ENTRY_TYPE_MASK 0x0f

#define HEAP_BLOCK_HAS_NEXT 0b10000000
#define HEAP_BLOCK_IS_FIRST 0b01000000

typedef unsigned char HEAP_BLOCK_TABLE_ENTRY;

struct heap_table
{
    HEAP_BLOCK_TABLE_ENTRY *entries;
    size_t total; // Number of entries we have
};

struct heap
{
    struct heap_table *table;

    // Start address of the heap data pool
    void *saddr; // start address
};

int heap_create(struct heap *heap, void *ptr, void *end, struct heap_table *table);
void *heap_malloc(struct heap *heap, size_t size);
void heap_free(struct heap *heap, void *ptr);
// Number of blocks in the allocation that starts at ptr, 0 if ptr doesn't start one.
// Reads the table only.
uint32_t heap_allocation_blocks(struct heap *heap, void *ptr);
// First block of a free run of total_blocks blocks, -ENOMEM if there is none.
int heap_get_start_block(struct heap *heap, uint32_t total_blocks);
void *heap_malloc_blocks(struct heap *heap, uint32_t total_blocks);
// Marks count blocks from start_block reserved; blocks already reserved stay so. -EINVARG, with
// nothing changed, if the range passes the end of the table or holds a taken block.
int heap_reserve(struct heap *heap, uint32_t start_block, uint32_t count);
// Counts the free, taken and reserved blocks of the table. Any of the pointers may be NULL.
void heap_count(struct heap *heap, uint32_t *free, uint32_t *taken, uint32_t *reserved);

#ifdef __cplusplus
}
#endif

#endif // !HEAP_H