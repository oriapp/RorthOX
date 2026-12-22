#include "kheap.h"
#include "heap.h"
#include "config.h"
#include "kernel.h"
#include "memory/memory.h"
#include "include/kernel/kconfig.h"
#include "include/kernel/klog.h"
#include "include/kernel/sys.h"
#include "include/kernel/assert.h"
#include "memory/memmap.h"
#include <asm/page.h>
#include <stdbool.h>

#define KHEAP_BLOCK_MASK ((uint64_t)RORTHOX_HEAP_BLOCK_SIZE - 1)
// The lowest address the heap hands out: the kernel's fixed area ends at the top of stack slot 0, and one
// reserved guard block over it keeps a write past that top off the table.
#define KHEAP_FLOOR (RORTHOX_KERNEL_TSS_STACK_TOP + RORTHOX_HEAP_BLOCK_SIZE)

// heap.c indexes blocks with int.
_Static_assert(ARCH_PHYS_LIMIT / RORTHOX_HEAP_BLOCK_SIZE <= INT32_MAX, "the frame table must fit int block numbers");

// The heap's table describes every 4 KiB frame from physical address 0 up, and heap->saddr is
// phys_to_virt(0), so block i is the frame at physical i * 4 KiB, seen through the direct map.
struct heap kernel_heap;
struct heap_table kernel_heap_table;

// Side tables of the heap checks (CONFIG_HEAP_CHECKS): the size kmalloc was asked for, by the
// allocation's first block, and one bit per block that holds the free poison. kheap_init puts them
// next to the table; without the checks they cover no block.
static uint32_t *kheap_sizes;
static uint8_t *kheap_poisoned;
static uint32_t kheap_checked_blocks;

// The part of a usable region at or above floor and below ARCH_PHYS_LIMIT, cut inward to whole blocks.
// Clipped in 64 bits first, so a region past ARCH_PHYS_LIMIT can't wrap to low memory. 0 when nothing is left.
static int kheap_usable(const struct memmap_region *region, uint64_t floor, uint64_t *start, uint64_t *end)
{
    uint64_t s = region->base;
    uint64_t e = region->base + region->length; // never past 2^64 - 1 (memmap.h)
    if (region->type != MEMMAP_USABLE)
    {
        return 0;
    }

    s = s < floor ? floor : s;
    e = e > ARCH_PHYS_LIMIT ? ARCH_PHYS_LIMIT : e;
    if (s >= e)
    {
        return 0;
    }
    s = (s + KHEAP_BLOCK_MASK) & ~KHEAP_BLOCK_MASK;
    e &= ~KHEAP_BLOCK_MASK;
    if (s >= e)
    {
        return 0;
    }
    *start = s;
    *end = e;
    return 1;
}

// Reserves the blocks of [start, end), both block multiples. Panics if one of them is taken.
static void kheap_reserve(uint64_t start, uint64_t end)
{
    if (start >= end)
    {
        return;
    }
    int res = heap_reserve(&kernel_heap, (uint32_t)(start / RORTHOX_HEAP_BLOCK_SIZE),
                           (uint32_t)((end - start) / RORTHOX_HEAP_BLOCK_SIZE));
    KASSERT(res == 0);
}

void kheap_init(const struct memmap *map)
{
    uint64_t start, end, top = 0, place = 0;
    for (uint32_t i = 0; i < map->count; i++)
    {
        if (kheap_usable(&map->region[i], 0, &start, &end) && end > top)
        {
            top = end;
        }
    }

    // The table, with the side tables of the heap checks before it (the sizes need 4-byte alignment).
    uint32_t blocks = (uint32_t)(top / RORTHOX_HEAP_BLOCK_SIZE);
    uint32_t checked = IS_ENABLED(CONFIG_HEAP_CHECKS) ? blocks : 0;
    uint64_t table_bytes = (uint64_t)checked * sizeof(uint32_t) + blocks + (checked + 7) / 8;
    table_bytes = (table_bytes + KHEAP_BLOCK_MASK) & ~KHEAP_BLOCK_MASK;
    // Only under the boot-time map (ARCH_EARLY_PHYS_MAX) can the table be written now.
    uint64_t early_end = (uint64_t)ARCH_EARLY_PHYS_MAX + 1;
    for (uint32_t i = 0; i < map->count && !place; i++)
    {
        if (!kheap_usable(&map->region[i], KHEAP_FLOOR, &start, &end) || start >= early_end)
        {
            continue;
        }
        end = end > early_end ? early_end : end;
        if (end - start >= table_bytes)
        {
            place = start;
        }
    }
    if (!place)
    {
        klog_err("heap", "no usable region from 0x%x to 0x%x holds the %u KiB table for %u frames",
                 (unsigned int)KHEAP_FLOOR, (unsigned int)ARCH_EARLY_PHYS_MAX, (unsigned int)(table_bytes / 1024),
                 (unsigned int)blocks);
        panic(KHEAP_PANIC_NO_MEMORY);
    }
    KASSERT(place + table_bytes <= early_end);

    uint8_t *tables = phys_to_virt((uintptr_t)place);
    kheap_sizes = (uint32_t *)tables;
    kernel_heap_table.entries = tables + checked * sizeof(uint32_t);
    kernel_heap_table.total = blocks;
    kheap_poisoned = kernel_heap_table.entries + blocks;
    kheap_checked_blocks = checked;
    memset(kheap_sizes, 0, checked * sizeof(uint32_t));
    memset(kheap_poisoned, 0, (checked + 7) / 8);

    int res = heap_create(&kernel_heap, phys_to_virt(0), phys_to_virt((uintptr_t)top), &kernel_heap_table);
    KASSERT(res == 0);

    // Every block starts free: reserve the gaps between the usable regions (the map is sorted and
    // disjoint), then the kernel's fixed area with its guard block and the tables.
    uint64_t next = 0;
    for (uint32_t i = 0; i < map->count; i++)
    {
        if (kheap_usable(&map->region[i], 0, &start, &end))
        {
            kheap_reserve(next, start);
            next = end > next ? end : next;
        }
    }
    kheap_reserve(0, KHEAP_FLOOR);
    kheap_reserve(place, place + table_bytes);

    uint32_t free_blocks;
    heap_count(&kernel_heap, &free_blocks, 0, 0);
    klog_info("mem", "%u frames, %u used, %u free", (unsigned int)blocks, (unsigned int)(blocks - free_blocks),
              (unsigned int)free_blocks);
    klog_debug("heap", "table at 0x%x, %u KiB", (unsigned int)place, (unsigned int)(table_bytes / 1024));
    if (free_blocks < KHEAP_MIN_BYTES / RORTHOX_HEAP_BLOCK_SIZE)
    {
        klog_err("heap", "%u KiB free, the kernel needs %u KiB", (unsigned int)(free_blocks * (RORTHOX_HEAP_BLOCK_SIZE / 1024)),
                 (unsigned int)(KHEAP_MIN_BYTES / 1024));
        panic(KHEAP_PANIC_NO_MEMORY);
    }
}

int kheap_holds(const void *ptr, size_t size)
{
    // Checked as the offset from the heap's start (the frame's physical address), so a direct-map
    // pointer is measured against the floor and the top.
    uintptr_t address = (uintptr_t)ptr;
    uintptr_t start = (uintptr_t)kernel_heap.saddr;
    uintptr_t top = (uintptr_t)kernel_heap_table.total * RORTHOX_HEAP_BLOCK_SIZE;
    if (address < start)
    {
        return 0;
    }
    uintptr_t offset = address - start;
    if (offset < KHEAP_FLOOR || !size || size > top || offset > top - size)
    {
        return 0;
    }

    uintptr_t last = (offset + size - 1) / RORTHOX_HEAP_BLOCK_SIZE;
    for (uintptr_t block = offset / RORTHOX_HEAP_BLOCK_SIZE; block <= last; block++)
    {
        if ((kernel_heap_table.entries[block] & HEAP_BLOCK_TABLE_ENTRY_TYPE_MASK) != HEAP_BLOCK_TABLE_ENTRY_TAKEN)
        {
            return 0;
        }
    }
    return 1;
}

// The block that ptr points to the start of, -1 if ptr isn't a block start in the heap.
static inline int kheap_block(void *ptr)
{
    uintptr_t address = (uintptr_t)ptr;
    uintptr_t start = (uintptr_t)kernel_heap.saddr;
    if (address < start || (address - start) % RORTHOX_HEAP_BLOCK_SIZE)
    {
        return -1;
    }

    uintptr_t block = (address - start) / RORTHOX_HEAP_BLOCK_SIZE;
    if (block >= kernel_heap.table->total || block >= kheap_checked_blocks)
    {
        return -1;
    }
    return (int)block;
}

static inline bool kheap_is_poisoned(int block)
{
    return kheap_poisoned[block / 8] & (1 << (block % 8));
}

static inline void kheap_set_poisoned(int block, bool poisoned)
{
    if (poisoned)
    {
        kheap_poisoned[block / 8] |= (1 << (block % 8));
    }
    else
    {
        kheap_poisoned[block / 8] &= ~(1 << (block % 8));
    }
}

// Offset of the first of len bytes that isn't value, len if they all are.
static inline size_t kheap_first_other(const uint8_t *bytes, uint8_t value, size_t len)
{
    size_t i = 0;
    while (i < len && bytes[i] == value)
    {
        i++;
    }
    return i;
}

// A new allocation: its poisoned blocks must still hold the poison, then the bytes after size
// get the canary. The blocks keep the poison otherwise (kzalloc zeroes them).
static inline void kheap_check_new(void *ptr, size_t size)
{
    int first = kheap_block(ptr);
    uint32_t blocks = heap_allocation_blocks(&kernel_heap, ptr);
    KASSERT(first >= 0 && blocks && first + blocks <= kheap_checked_blocks);

    for (uint32_t i = 0; i < blocks; i++)
    {
        int block = first + i;
        if (!kheap_is_poisoned(block))
        {
            continue;
        }

        uint8_t *bytes = (uint8_t *)ptr + i * RORTHOX_HEAP_BLOCK_SIZE;
        size_t offset = kheap_first_other(bytes, KHEAP_POISON, RORTHOX_HEAP_BLOCK_SIZE);
        if (offset != RORTHOX_HEAP_BLOCK_SIZE)
        {
            klog_err("heap", "freed block 0x%x changed at 0x%x", (unsigned int)(uintptr_t)bytes,
                (unsigned int)(uintptr_t)(bytes + offset));
            PANIC(KHEAP_PANIC_WRITE_AFTER_FREE, __FILE__, __LINE__);
        }
        kheap_set_poisoned(block, false);
    }

    kheap_sizes[first] = size;
    memset((uint8_t *)ptr + size, KHEAP_CANARY, blocks * RORTHOX_HEAP_BLOCK_SIZE - size);
}

// Before a free: the canary after the allocation's size must be intact, then every block gets
// the poison. Returns false (and frees nothing) if ptr doesn't start an allocation.
static inline bool kheap_check_free(void *ptr)
{
    uint32_t blocks = heap_allocation_blocks(&kernel_heap, ptr);
    int first = kheap_block(ptr);
    if (!blocks || first < 0 || first + blocks > kheap_checked_blocks)
    {
        klog_warn("heap", "free of 0x%x, which doesn't start an allocation", (unsigned int)(uintptr_t)ptr);
        return false;
    }

    size_t size = kheap_sizes[first];
    size_t end = blocks * RORTHOX_HEAP_BLOCK_SIZE;
    uint8_t *slack = (uint8_t *)ptr + size;
    size_t offset = kheap_first_other(slack, KHEAP_CANARY, end - size);
    if (offset != end - size)
    {
        klog_err("heap", "allocation 0x%x of %u bytes changed at 0x%x", (unsigned int)(uintptr_t)ptr,
            (unsigned int)size, (unsigned int)(uintptr_t)(slack + offset));
        PANIC(KHEAP_PANIC_WRITE_PAST_END, __FILE__, __LINE__);
    }

    memset(ptr, KHEAP_POISON, end);
    for (uint32_t i = 0; i < blocks; i++)
    {
        kheap_set_poisoned(first + i, true);
    }
    kheap_sizes[first] = 0;
    return true;
}

void *kmalloc(size_t size)
{
    void *ptr = heap_malloc(&kernel_heap, size);
    if (ptr && IS_ENABLED(CONFIG_HEAP_CHECKS))
    {
        kheap_check_new(ptr, size);
    }
    return ptr;
}

void *kzalloc(size_t size)
{
    void *ptr = kmalloc(size);
    if (!ptr)
    {
        return 0;
    }
    
    memset(ptr, 0x00, size);
    return ptr;
}

void kfree(void *ptr)
{
    if (ptr && IS_ENABLED(CONFIG_HEAP_CHECKS) && !kheap_check_free(ptr))
    {
        return;
    }
    heap_free(&kernel_heap, ptr);
}

size_t kheap_allocation_size(void *ptr)
{
    if (!IS_ENABLED(CONFIG_HEAP_CHECKS) || !heap_allocation_blocks(&kernel_heap, ptr))
    {
        return 0;
    }

    int block = kheap_block(ptr);
    return block < 0 ? 0 : kheap_sizes[block];
}


/*
Resources:
    https://wiki.osdev.org/Memory_Map_(x86)


Tets:
    1. Build
    2. "gdb"
    2.2. "add-symbol-file ./bin/kernelfull.o 0x100000"
    3. "target remote |  qemu-system-i386 -hda ./build/os.bin -S -gdb stdio"
        The reason we use i386 this time is because we use
        32-bit symbols cause a few problems (sometimes).
    3.3. "add-symbol-file ../build/kernelfull.o 0x100000"
    4. "break kernel.c:line"
        Press "C" to continue
    5. type "print ptr"
*/