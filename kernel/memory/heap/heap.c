#include "heap.h"
#include "kernel.h"
#include "status.h"
#include "memory/memory.h"
#include <stdbool.h>

static int heap_validate_table(void *ptr, void *end, struct heap_table *table)
{
    int res = 0;

    // In integers: the heap starts at address 0, and end - ptr can pass PTRDIFF_MAX.
    size_t table_size = (size_t)((uintptr_t)end - (uintptr_t)ptr);
    size_t total_blocks = table_size / RORTHOX_HEAP_BLOCK_SIZE;
    if (table->total != total_blocks)
    {
        res = -EINVARG;
        goto out;
    }

out:
    return res;
}

static bool heap_validate_alignment(void *ptr)
{
    return ((uintptr_t)ptr % RORTHOX_HEAP_BLOCK_SIZE) == 0;
}

int heap_create(struct heap *heap, void *ptr, void *end, struct heap_table *table)
{
    int res = 0;

    if (!heap_validate_alignment(ptr) || !heap_validate_alignment(end))
    {
        res = -EINVARG;
        goto out;
    }

    memset(heap, 0, sizeof(struct heap));
    heap->saddr = ptr; // Set head addr to provided ptr
    heap->table = table;

    res = heap_validate_table(ptr, end, table);
    if (res < 0)
    {
        goto out;
    }

    size_t table_size = sizeof(HEAP_BLOCK_TABLE_ENTRY) * table->total;
    memset(table->entries, HEAP_BLOCK_TABLE_ENTRY_FREE, table_size);

out:
    return res;
}

static uint32_t heap_align_value_to_upper(uint32_t val)
{
    if ((val % RORTHOX_HEAP_BLOCK_SIZE) == 0)
    {
        return val;
    }

    val = (val - (val % RORTHOX_HEAP_BLOCK_SIZE));
    val += RORTHOX_HEAP_BLOCK_SIZE;
    return val;
}

static int heap_get_entry_type(HEAP_BLOCK_TABLE_ENTRY entry)
{
    return entry & HEAP_BLOCK_TABLE_ENTRY_TYPE_MASK;
}

int heap_get_start_block(struct heap *heap, uint32_t total_blocks)
{
    struct heap_table *table = heap->table;
    uint32_t bc = 0;
    int bs = -1;

    for (size_t i = 0; i < table->total; i++)
    {
        if (heap_get_entry_type(table->entries[i]) != HEAP_BLOCK_TABLE_ENTRY_FREE)
        {
            bc = 0;  // current block
            bs = -1; // stop block
            continue;
        }

        // If this is the first block
        if (bs == -1)
        {
            bs = i;
        }
        bc++;
        if (bc == total_blocks)
        {
            break; // we found the start block
        }
    }

    if (bs == -1 || bc != total_blocks)
    {
        return -ENOMEM; // No memory
    }

    return bs;
}

static void *heap_block_to_address(struct heap *heap, int block)
{
    // In integers: saddr is 0 for the kernel heap, and arithmetic on a null pointer is undefined.
    return (void *)((uintptr_t)heap->saddr + (uintptr_t)block * RORTHOX_HEAP_BLOCK_SIZE);
}

static void heap_mark_blocks_taken(struct heap *heap, int start_block, int total_blocks)
{
    int end_block = (start_block + total_blocks) - 1;

    HEAP_BLOCK_TABLE_ENTRY entry = HEAP_BLOCK_TABLE_ENTRY_TAKEN | HEAP_BLOCK_IS_FIRST;
    if (total_blocks > 1)
    {
        entry |= HEAP_BLOCK_HAS_NEXT;
    }

    for (int i = start_block; i <= end_block; i++)
    {
        heap->table->entries[i] = entry;
        entry = HEAP_BLOCK_TABLE_ENTRY_TAKEN;
        if (i != end_block - 1)
        {
            entry |= HEAP_BLOCK_HAS_NEXT;
        }
    }
}

void *heap_malloc_blocks(struct heap *heap, uint32_t total_blocks)
{
    void *address = 0;

    int start_block = heap_get_start_block(heap, total_blocks);
    if (start_block < 0)
    {
        goto out;
    }

    address = heap_block_to_address(heap, start_block);

    // Mark the blocks as taken
    heap_mark_blocks_taken(heap, start_block, total_blocks);

out:
    return address;
}

static void heap_mark_blocks_free(struct heap *heap, int starting_block)
{
    struct heap_table *table = heap->table;
    for (int i = starting_block; i < (int)table->total; i++)
    {
        HEAP_BLOCK_TABLE_ENTRY entry = table->entries[i];
        table->entries[i] = HEAP_BLOCK_TABLE_ENTRY_FREE;
        if (!(entry & HEAP_BLOCK_HAS_NEXT))
        {
            break;
        }
    }
}

void *heap_malloc(struct heap *heap, size_t size)
{
    if (size > UINT32_MAX - (RORTHOX_HEAP_BLOCK_SIZE - 1U))
    {
        return NULL;
    }

    size_t aligned_size = heap_align_value_to_upper(size);
    uint32_t total_blocks = aligned_size / RORTHOX_HEAP_BLOCK_SIZE;
    if (total_blocks == 0)
    {
        return NULL;
    }

    return heap_malloc_blocks(heap, total_blocks);
}

// The first block of the allocation that starts at ptr, -1 if ptr doesn't start one.
static int heap_allocation_start(struct heap *heap, void *ptr)
{
    if (!ptr || !heap_validate_alignment(ptr))
    {
        return -1;
    }

    uintptr_t address = (uintptr_t)ptr;
    uintptr_t start = (uintptr_t)heap->saddr;
    if (address < start)
    {
        return -1;
    }

    uintptr_t block = (address - start) / RORTHOX_HEAP_BLOCK_SIZE;
    if (block >= heap->table->total)
    {
        return -1;
    }

    HEAP_BLOCK_TABLE_ENTRY entry = heap->table->entries[block];
    if (heap_get_entry_type(entry) != HEAP_BLOCK_TABLE_ENTRY_TAKEN || !(entry & HEAP_BLOCK_IS_FIRST))
    {
        return -1;
    }

    return (int)block;
}

uint32_t heap_allocation_blocks(struct heap *heap, void *ptr)
{
    int block = heap_allocation_start(heap, ptr);
    if (block < 0)
    {
        return 0;
    }

    uint32_t count = 0;
    for (size_t i = block; i < heap->table->total; i++)
    {
        count++;
        if (!(heap->table->entries[i] & HEAP_BLOCK_HAS_NEXT))
        {
            break;
        }
    }
    return count;
}

int heap_reserve(struct heap *heap, uint32_t start_block, uint32_t count)
{
    struct heap_table *table = heap->table;
    if (start_block > table->total || count > table->total - start_block)
    {
        return -EINVARG;
    }

    for (uint32_t i = start_block; i < start_block + count; i++)
    {
        if (heap_get_entry_type(table->entries[i]) == HEAP_BLOCK_TABLE_ENTRY_TAKEN)
        {
            return -EINVARG;
        }
    }

    for (uint32_t i = start_block; i < start_block + count; i++)
    {
        table->entries[i] = HEAP_BLOCK_TABLE_ENTRY_RESERVED;
    }
    return 0;
}

void heap_count(struct heap *heap, uint32_t *free, uint32_t *taken, uint32_t *reserved)
{
    uint32_t counts[3] = {0, 0, 0}; // free, taken, reserved: the entry types
    for (size_t i = 0; i < heap->table->total; i++)
    {
        int type = heap_get_entry_type(heap->table->entries[i]);
        if (type <= HEAP_BLOCK_TABLE_ENTRY_RESERVED)
        {
            counts[type]++;
        }
    }

    if (free)
    {
        *free = counts[HEAP_BLOCK_TABLE_ENTRY_FREE];
    }
    if (taken)
    {
        *taken = counts[HEAP_BLOCK_TABLE_ENTRY_TAKEN];
    }
    if (reserved)
    {
        *reserved = counts[HEAP_BLOCK_TABLE_ENTRY_RESERVED];
    }
}

void heap_free(struct heap *heap, void *ptr)
{
    int block = heap_allocation_start(heap, ptr);
    if (block < 0)
    {
        return;
    }

    heap_mark_blocks_free(heap, block);
}