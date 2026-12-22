/*
 * Host check for scripts/tests/heap-map.sh: kheap_init builds the kernel heap from a memory map, and
 * heap_reserve / heap_count. The kernel's heap reaches a frame through the direct map, so a frame at physical address p
 * is at phys_to_virt(p), and the host check puts the direct map at ARCH_TEST_DIRECT_MAP_OFFSET (set by heap-map.sh) where
 * it can map RAM: from LOW (the kernel's fixed area and its guard block, just over 6 MiB) for 128 MiB (a frame
 * handed out below that crashes it); ranges above are only described.
 * A model decides every frame: free when a usable region holds all of it, at or above LOW, below
 * ARCH_PHYS_LIMIT, and not one of the table's.
 * Cases: maps (holes, an island, a table that must skip a too-small range: frames as the model says,
 * allocating until NULL takes exactly the free frames, kfree of reserved frames changes nothing), clip
 * (memory past the limit adds nothing, a range across it is cut at the limit), early (where the table
 * may lie: only under ARCH_EARLY_PHYS_MAX, which an x86-64 build has below the limit), reserve (heap_reserve, heap_count).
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
#include <asm/page.h>

#ifndef ARCH_TEST_DIRECT_MAP_OFFSET
#error "build with -DARCH_TEST_DIRECT_MAP_OFFSET (heap-map.sh)"
#endif

#define BLOCK RORTHOX_HEAP_BLOCK_SIZE
#define MIB (1024ULL * 1024)
#define LOW (RORTHOX_KERNEL_TSS_STACK_TOP + BLOCK) // the kernel stacks' top and one guard block over it
#define RAM_BYTES (26 * MIB)
#define MAPPED_BYTES (128 * MIB) // the clip cases' table is 82 MiB on x86-64 (64 GiB of frames)
#define LIMIT ARCH_PHYS_LIMIT
#define EARLY_END ((uint64_t)ARCH_EARLY_PHYS_MAX + 1)
#define PHYS(p) ((uint64_t)virt_to_phys(p))

void *mmap(void *addr, unsigned long length, int prot, int flags, int fd, long offset);

extern struct heap kernel_heap;
extern struct heap_table kernel_heap_table;

static jmp_buf escape;
static int panics, checks, failed;
static const char *panic_msg;

int strcmp(const char *a, const char *b);

void PANIC(const char *msg, const char *file, int line)
{
    panics++;
    panic_msg = msg;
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
    uint64_t at = PHYS(kernel_heap_table.entries);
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

        uintptr_t table = PHYS(kernel_heap_table.entries) & ~(uintptr_t)(BLOCK - 1); // low memory, the guard, the table
        void *reserved[] = {phys_to_virt(0x1000), phys_to_virt(LOW - BLOCK), phys_to_virt(table)};
        for (unsigned i = 0; i < 3; i++)
            kfree(reserved[i]);
        counts_of(&d);
        expect(d.free == c.free && d.reserved == c.reserved && d.taken == 0, "kfree of reserved frames changes nothing");

        uint32_t got = 0, bad = 0;
        for (void *p; got < RAM_BYTES / BLOCK && (p = kmalloc(BLOCK)); got++)
        {
            ptr[got] = p;
            bad += !model_usable(map, PHYS(p) / BLOCK) || PHYS(p) / BLOCK == table / BLOCK;
        }
        counts_of(&d);
        expect(got == c.free && bad == 0, "allocating until NULL takes exactly the free frames, never a hole or the table");
        expect(d.free == 0 && d.taken == got && d.reserved == c.reserved, "all free frames are taken, none reserved");
        expect(got && kheap_holds(ptr[0], BLOCK) && !kheap_holds(phys_to_virt(table), 1) && !kheap_holds(phys_to_virt(LOW - BLOCK), 1),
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
    // The first range holds the table of the whole limit (82 MiB on x86-64); the table lies under the early cover.
    static const struct memmap base = {1, 0, {U(16 * MIB, 100 * MIB)}};
    static const struct memmap above = {2, 0, {U(16 * MIB, 100 * MIB), U(LIMIT, 64 * 1024)}};
    static const struct memmap across = {2, 0, {U(16 * MIB, 100 * MIB), U(LIMIT - 0xFF000, 2 * MIB)}};
    static const struct memmap cut = {2, 0, {U(16 * MIB, 100 * MIB), U(LIMIT - 0xFF000, 0xFF000)}};
    struct counts b, a, x, y;
    init_counts(&base, &b);
    init_counts(&above, &a);
    expect(a.total == b.total && a.free == b.free && a.reserved == b.reserved, "a range at the limit adds nothing");
    init_counts(&across, &x);
    check_frames(&across);
    init_counts(&cut, &y);
    expect(x.total == LIMIT / BLOCK && x.total == y.total && x.free == y.free && x.reserved == y.reserved && x.free > 250,
           "a range across the limit ends at the limit, as one that ends there does");
}

// kheap_init on a map with no place for its table panics with the no-memory message, and no other.
static int no_place(const struct memmap *map)
{
    panics = 0;
    panic_msg = "";
    if (setjmp(escape) == 0)
        kheap_init(map);
    return panics == 1 && strcmp(panic_msg, KHEAP_PANIC_NO_MEMORY) == 0;
}

// Where the table may lie: a candidate range is clipped at the early cover, so a range above it, or one that
// starts under it with too little room left there, is skipped, not used with a table that runs past the cover.
static void case_early(void)
{
#if ARCH_EARLY_PHYS_MAX + 1ULL < ARCH_PHYS_LIMIT
    static const struct memmap above = {2, 0, {U(LOW, 16 * 1024), U(EARLY_END + 16 * MIB, 64 * MIB)}};
    static const struct memmap tight = {2, 0, {U(LOW, 16 * 1024), U(EARLY_END - 64 * 1024, 64 * MIB)}};
    static const struct memmap roomy = {2, 0, {U(LOW, 16 * 1024), U(EARLY_END - 8 * MIB, 64 * MIB)}};
    struct counts c;
    expect(no_place(&above), "no room under the cover: a range above it is no place for the table");
    expect(no_place(&tight), "nor is a range that starts under it with too little room left there");
    init_counts(&roomy, &c);
    uint64_t at = PHYS(kernel_heap_table.entries);
    expect(at >= EARLY_END - 8 * MIB && at + kernel_heap_table.total <= EARLY_END, "a range with room holds the table under the cover");
#else
    expect(1, "the early cover is the physical limit on this build");
#endif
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
    } cases[] = {{"maps", case_maps}, {"clip", case_clip}, {"early", case_early}, {"reserve", case_reserve}};

    // RAM under the cover (lazily committed): from LOW, and 16 MiB around the cover (the early case's table may lie there).
    if (mmap(phys_to_virt(LOW), MAPPED_BYTES, 3, 0x2 | 0x20 | 0x4000 | 0x100000, -1, 0) != phys_to_virt(LOW) ||
        mmap(phys_to_virt(EARLY_END - 8 * MIB), 16 * MIB, 3, 0x2 | 0x20 | 0x4000 | 0x100000, -1, 0) != phys_to_virt(EARLY_END - 8 * MIB))
    {
        printf("can't map RAM at the direct map\n");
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
