/*
 * Host check for scripts/tests/heap-map.sh: kheap_init builds the kernel heap from a memory map, and
 * heap_reserve / heap_count. The kernel's heap works on physical addresses, so RAM is mapped from LOW (the kernel's
 * fixed area and its guard block, just over 6 MiB) to 32 MiB of the process (a frame handed out below that crashes
 * it); ranges above 4 GiB are only described.
 * A model decides every frame: free when a usable region holds all of it, at or above LOW, below the
 * 32-bit limit 0xFFFFF000, and not one of the table's.
 * Cases: maps (holes, an island, a table that must skip a too-small range: frames as the model says,
 * allocating until NULL takes exactly the free frames, kfree of reserved frames changes nothing), clip
 * (memory above 4 GiB adds nothing, a range across it is cut at the limit), reserve (heap_reserve, heap_count).
 */
#include <stdint.h>
#include <stddef.h>
#include <setjmp.h>
#include "host.h"
#include "include/kernel/kconfig.h"
#include "include/kernel/klog.h"
#include "memory/heap/heap.h"
#include "memory/heap/kheap.h"
#include "memory/memmap.h"
#include "status.h"

#define BLOCK RORTHOX_HEAP_BLOCK_SIZE
#define MIB (1024ULL * 1024)
#define LOW (RORTHOX_KERNEL_TSS_STACK_TOP + BLOCK) // the kernel stacks' top and one guard block over it
#define RAM_BYTES (26 * MIB)
#define LIMIT 0xFFFFF000ULL

void *mmap(void *addr, unsigned long length, int prot, int flags, int fd, long offset);

extern struct heap kernel_heap;
extern struct heap_table kernel_heap_table;

static jmp_buf escape;
static int panics, checks, failed;

void PANIC(const char *msg, const char *file, int line)
{
    panics++;
    longjmp(escape, 1);
}
void panic(const char *msg)
{
    PANIC(msg, 0, 0);
}
void klog(int level, const char *subsys, const char *fmt, ...)
{
}

static void expect(int ok, const char *what)
{
    checks++;
    if (!ok)
    {
        failed++;
        printf("  FAIL %s\n", what);
    }
}

#define R(base, length, type)    \
    {                            \
        (base), (length), (type) \
    }
#define U(base, length) R(base, length, MEMMAP_USABLE)
static const struct memmap maps[] = {
    {1, 0, {U(16 * MIB, 8 * MIB)}},
    {7, 0, {U(0, 0x9F000), R(0x9F000, 0x61000, MEMMAP_RESERVED), U(MIB, 11 * MIB), R(12 * MIB, MIB, MEMMAP_RESERVED), U(13 * MIB, MIB), R(14 * MIB, MIB / 2, MEMMAP_ACPI), U(14 * MIB + MIB / 2, 5 * MIB + MIB / 2)}},
    {3, 0, {U(MIB, 4 * MIB), U(LOW, 16 * 1024), U(8 * MIB, 20 * MIB)}}, // the first range is too small for the table
};

static int model_usable(const struct memmap *map, uint64_t frame)
{
    uint64_t a = frame * BLOCK;
    for (uint32_t i = 0; a >= LOW && a + BLOCK <= LIMIT && i < map->count; i++)
        if (map->region[i].type == MEMMAP_USABLE && map->region[i].base <= a &&
            a + BLOCK <= map->region[i].base + map->region[i].length)
            return 1;
    return 0;
}

struct counts
{
    uint32_t total, free, taken, reserved;
};

static void counts_of(struct counts *c)
{
    c->total = kernel_heap_table.total;
    heap_count(&kernel_heap, &c->free, &c->taken, &c->reserved);
}

static void init_counts(const struct memmap *map, struct counts *c)
{
    panics = 0;
    if (setjmp(escape) == 0)
        kheap_init(map);
    expect(panics == 0, "kheap_init takes the map");
    counts_of(c);
}

// Every frame as the model says; the usable frames that are reserved are the table's and must be one run.
static void check_frames(const struct memmap *map)
{
    uint32_t n = 0, first = 0, last = 0, bad = 0, total = kernel_heap_table.total;
    expect(model_usable(map, total - 1) && !model_usable(map, total), "the table ends with the last usable frame");
    for (uint32_t f = 0; f < total; f++)
    {
        int type = kernel_heap_table.entries[f];
        if (model_usable(map, f) && type == HEAP_BLOCK_TABLE_ENTRY_RESERVED)
        {
            first = n++ ? first : f;
            last = f;
        }
        else
            bad += type != (model_usable(map, f) ? HEAP_BLOCK_TABLE_ENTRY_FREE : HEAP_BLOCK_TABLE_ENTRY_RESERVED);
    }
    uint64_t at = (uint64_t)(uintptr_t)kernel_heap_table.entries;
    expect(bad == 0, "frames outside usable memory or below LOW are reserved, the others free");
    expect(n && last - first + 1 == n && first * (uint64_t)BLOCK <= at && at + total <= (uint64_t)(last + 1) * BLOCK,
           "the table's frames are one run that holds the table");
}

static void case_maps(void)
{
    static void *ptr[RAM_BYTES / BLOCK];
    for (unsigned m = 0; m < sizeof(maps) / sizeof(maps[0]); m++)
    {
        const struct memmap *map = &maps[m];
        struct counts c, d;
        init_counts(map, &c);
        check_frames(map);
        expect(c.free + c.reserved == c.total && c.taken == 0, "the counts add up");

        uintptr_t table = (uintptr_t)kernel_heap_table.entries & ~(uintptr_t)(BLOCK - 1); // low memory, the guard, the table
        void *reserved[] = {(void *)0x1000, (void *)(uintptr_t)(LOW - BLOCK), (void *)table};
        for (unsigned i = 0; i < 3; i++)
            kfree(reserved[i]);
        counts_of(&d);
        expect(d.free == c.free && d.reserved == c.reserved && d.taken == 0, "kfree of reserved frames changes nothing");

        uint32_t got = 0, bad = 0;
        for (void *p; got < RAM_BYTES / BLOCK && (p = kmalloc(BLOCK)); got++)
        {
            ptr[got] = p;
            bad += !model_usable(map, (uintptr_t)p / BLOCK) || (uintptr_t)p / BLOCK == table / BLOCK;
        }
        counts_of(&d);
        expect(got == c.free && bad == 0, "allocating until NULL takes exactly the free frames, never a hole or the table");
        expect(d.free == 0 && d.taken == got && d.reserved == c.reserved, "all free frames are taken, none reserved");
        expect(got && kheap_holds(ptr[0], BLOCK) && !kheap_holds((void *)table, 1) && !kheap_holds((void *)(uintptr_t)(LOW - BLOCK), 1),
               "kheap_holds takes a taken frame, not the table or the guard");
        for (uint32_t i = 0; i < got; i++)
            kfree(ptr[i]);
        counts_of(&d);
        expect(d.free == c.free && d.reserved == c.reserved, "freeing them all gives the same counts back");
        expect(!kheap_holds(ptr[0], BLOCK), "nor a freed one");
    }
}

static void case_clip(void)
{
    static const struct memmap base = {1, 0, {U(16 * MIB, 10 * MIB)}};
    static const struct memmap above = {2, 0, {U(16 * MIB, 10 * MIB), U(1ULL << 32, 64 * 1024)}};
    static const struct memmap across = {2, 0, {U(16 * MIB, 10 * MIB), U(0xFFF00000ULL, 2 * MIB)}};
    static const struct memmap cut = {2, 0, {U(16 * MIB, 10 * MIB), U(0xFFF00000ULL, 0xFF000)}};
    struct counts b, a, x, y;
    init_counts(&base, &b);
    init_counts(&above, &a);
    expect(a.total == b.total && a.free == b.free && a.reserved == b.reserved, "a range above 4 GiB adds nothing");
    init_counts(&across, &x);
    check_frames(&across);
    init_counts(&cut, &y);
    expect(x.total == 0xFFFFF && x.total == y.total && x.free == y.free && x.reserved == y.reserved && x.free > 250,
           "a range across 4 GiB ends at the limit, as one that ends there does");
}

static void case_reserve(void)
{
    static unsigned char entries[16], before[16];
    struct heap_table table = {entries, 16};
    struct heap heap;
    uint32_t free, taken, reserved;
    expect(heap_create(&heap, (void *)0x100000, (void *)(0x100000 + 16 * BLOCK), &table) == 0, "heap_create");
    expect(heap_reserve(&heap, 8, 2) == 0 && heap_reserve(&heap, 8, 4) == 0, "reserving, also over reserved blocks, works");
    void *p = heap_malloc(&heap, 2 * BLOCK), *q = heap_malloc(&heap, 2 * BLOCK); // blocks 0, 1 and 2, 3
    heap_free(&heap, p);
    for (int i = 0; i < 16; i++)
        before[i] = entries[i];
    expect(heap_reserve(&heap, 0, 4) == -EINVARG, "reserving over a taken block is refused");
    int same = 1;
    for (int i = 0; i < 16; i++)
        same &= before[i] == entries[i];
    expect(same, "and changes nothing, not even the free blocks before the taken one");
    expect(heap_reserve(&heap, 15, 2) == -EINVARG && heap_reserve(&heap, 0, 0xFFFFFFFFu) == -EINVARG,
           "ranges past the end of the table are refused");
    heap_count(&heap, &free, &taken, &reserved);
    expect(free == 10 && taken == 2 && reserved == 4, "the counts follow the table");
    heap_free(&heap, q);
    heap_count(&heap, &free, &taken, 0);
    expect(free == 12 && taken == 0, "a freed allocation is free again, reserved blocks stay");
}

int main(void)
{
    static const struct
    {
        const char *name;
        void (*run)(void);
    } cases[] = {{"maps", case_maps}, {"clip", case_clip}, {"reserve", case_reserve}};

    if (mmap((void *)LOW, RAM_BYTES, 3, 0x2 | 0x20 | 0x4000 | 0x100000, -1, 0) != (void *)LOW)
    {
        printf("can't map RAM at 0x%x\n", (unsigned)LOW);
        return 2;
    }
    alarm(300);
    int bad_cases = 0;
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        checks = failed = 0;
        cases[i].run();
        printf("  %s: %d checks, %d failed\n", cases[i].name, checks, failed);
        bad_cases += failed != 0;
    }
    printf("heap-map host check: %d cases failed\n", bad_cases);
    fflush(0);
    return bad_cases ? 1 : 0;
}
