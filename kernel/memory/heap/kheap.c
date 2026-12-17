#include "kheap.h"
#include "heap.h"
#include "config.h"
#include "include/kernel/tty.h"
#include "memory/memory.h"
#include "include/kernel/kconfig.h"
#include "include/kernel/klog.h"
#include "include/kernel/errname.h"
#include "include/kernel/sys.h"
#include "include/kernel/assert.h"
#include <stdbool.h>

// Blocks the side tables of the heap checks cover: the whole kernel heap, one without the checks.
#define KHEAP_CHECKED_BLOCKS (IS_ENABLED(CONFIG_HEAP_CHECKS) ? RORTHOX_HEAP_SIZE_BYTES / RORTHOX_HEAP_BLOCK_SIZE : 1)

struct heap kernel_heap;
struct heap_table kernel_heap_table;

// Side tables of the heap checks (CONFIG_HEAP_CHECKS): the size kmalloc was asked for, by the
// allocation's first block, and one bit per block that holds the free poison.
static uint32_t kheap_sizes[KHEAP_CHECKED_BLOCKS];
static uint8_t kheap_poisoned[(KHEAP_CHECKED_BLOCKS + 7) / 8];

void kheap_init(void)
{
    // 104857600 (heap size in byte) / 4096 (block size) = 25600
    int total_table_entries = RORTHOX_HEAP_SIZE_BYTES / RORTHOX_HEAP_BLOCK_SIZE;
    kernel_heap_table.entries = (HEAP_BLOCK_TABLE_ENTRY*)(RORTHOX_HEAP_TABLE_ADDRESS) ;
    kernel_heap_table.total = total_table_entries;

    void *end = (void*) (RORTHOX_HEAP_ADDRESS + RORTHOX_HEAP_SIZE_BYTES); // End of table
    int res = heap_create(&kernel_heap, (void*)(RORTHOX_HEAP_ADDRESS), end, &kernel_heap_table);
    if (res < 0)
    {
        print("Falied to create heap\n");
        klog_err("heap", "can't create the heap: %s (%d)", errname(res), res);
        return;
    }
    klog_debug("heap", "%d KiB at 0x%x", RORTHOX_HEAP_SIZE_BYTES / 1024, RORTHOX_HEAP_ADDRESS);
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
    if (block >= kernel_heap.table->total || block >= KHEAP_CHECKED_BLOCKS)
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
    KASSERT(first >= 0 && blocks && first + blocks <= KHEAP_CHECKED_BLOCKS);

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
    if (!blocks || first < 0 || first + blocks > KHEAP_CHECKED_BLOCKS)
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