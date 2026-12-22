/*
 * Host check for scripts/tests/heap-checks.sh: the heap checks of kmalloc/kfree (kernel/memory/heap/kheap.c
 * on top of the block allocator heap.c). kheap_init builds the kernel's heap from a memory map with one
 * usable region at 16 MiB, mapped there, so its table and side tables land at the region's start and the
 * blocks after them are handed out; PANIC is a stub that records
 * its message and jumps back, as the real one never returns, and klog counts the warnings.
 * kheap.c keeps static side tables, so every scenario runs in its own process over a fresh heap.
 *
 * The only wording the check compares is the two panic messages, as kheap.h defines them
 * (KHEAP_PANIC_WRITE_PAST_END, KHEAP_PANIC_WRITE_AFTER_FREE), and the poison byte it defines.
 *
 * Cases (with CONFIG_HEAP_CHECKS on):
 *   overflow  a write one past the requested size, or into the last byte of the slack, panics at kfree
 *             with the end message (sizes with slack, kmalloc and kzalloc); the last byte inside the
 *             size, and no write at all, don't
 *   freed     a write anywhere into a freed block (also into the slack, also into the second block of
 *             three) panics when an allocation next takes that block, and only then; freed memory
 *             doesn't keep what it held; blocks of a partly reused allocation still check
 *   clean     use, free and reuse in every shape never panics, and kzalloc memory is zero
 *   pages     an allocation of whole pages has no slack: its neighbour's bytes are never looked at,
 *             and it frees and is reused cleanly
 *   badfree   frees of pointers that aren't an allocation start (NULL, inside a live allocation, free
 *             blocks, a block freed before, outside the heap) change no table entry and no byte of any
 *             block, warn, and leave the checks of the live allocations working
 *   refused   an allocation the heap can't give (size 0, too big) is NULL and changes nothing
 *   size      kheap_allocation_size reports the size kmalloc was asked for, for a live allocation's first byte only
 * With the checks off (a build with CONFIG_HEAP_CHECKS 0):
 *   off       the heap is as before: nothing panics, freed memory is not touched
 *
 * Usage: heap-checks [case...]   (no argument: every case this build has)
 * Prints "  <case>: <n> checks, <failed> failed" per case, then a summary.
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
#include <asm/page.h>

#ifndef ARCH_TEST_DIRECT_MAP_OFFSET
#error "build with -DARCH_TEST_DIRECT_MAP_OFFSET (heap-checks.sh)"
#endif

#define BLOCK RORTHOX_HEAP_BLOCK_SIZE
#define REGION_START 0x01000000
#define REGION_BYTES (101 * 1024 * 1024) // a 100 MiB heap and its tables
#define TABLE_BLOCKS ((REGION_START + REGION_BYTES) / BLOCK)
#define FAR_BLOCK 5000 // a block no scenario allocates

void *mmap(void *addr, unsigned long length, int prot, int flags, int fd, long offset);
int strcmp(const char *a, const char *b);

extern struct heap kernel_heap;

// The first block kheap_init left free, and the end of the heap.
static unsigned char *heap_start;
static unsigned char *heap_end;

static jmp_buf escape;
static int panics;
static char message[256];
static int warnings;

void PANIC(const char *msg, const char *file, int line)
{
    panics++;
    message[0] = 0;
    for (int i = 0; msg && msg[i] && i < 255; i++)
    {
        message[i] = msg[i];
        message[i + 1] = 0;
    }
    longjmp(escape, 1);
}

void panic(const char *msg)
{
    PANIC(msg, 0, 0);
}

void print(const char *str) {}

void klog(int level, const char *subsys, const char *fmt, ...)
{
    if (level == KLOG_WARN)
    {
        warnings++;
    }
}

static struct
{
    int checks, failed;
} *tally; // shared with the scenario processes

static void expect(int ok, const char *what)
{
    tally->checks++;
    if (!ok)
    {
        tally->failed++;
        printf("  FAIL %s\n", what);
    }
}

// Runs the statements; a PANIC inside them comes back here with panics set.
#define RUN(...)                 \
    do                           \
    {                            \
        panics = 0;              \
        message[0] = 0;          \
        if (setjmp(escape) == 0) \
        {                        \
            __VA_ARGS__          \
        }                        \
    } while (0)

static int panicked_with(const char *text)
{
    return panics == 1 && strcmp(message, text) == 0;
}

// One scenario: a process of its own, the kernel's heap over the mapped region with every block free.
static void scenario(void (*body)(long), long arg)
{
    fflush(0);
    pid_t pid = fork();
    if (pid == 0)
    {
        alarm(30);
        static struct memmap map = {.count = 1, .region = {{REGION_START, REGION_BYTES, MEMMAP_USABLE}}};
        kheap_init(&map);
        if (kernel_heap.table->total != TABLE_BLOCKS)
        {
            _exit(2);
        }
        for (size_t i = 0; i < TABLE_BLOCKS && !heap_start; i++)
        {
            if (kernel_heap.table->entries[i] == HEAP_BLOCK_TABLE_ENTRY_FREE)
            {
                heap_start = phys_to_virt(i * BLOCK);
            }
        }
        heap_end = phys_to_virt(REGION_START + REGION_BYTES);
        if (heap_start < (unsigned char *)phys_to_virt(REGION_START))
        {
            _exit(2);
        }
        body(arg);
        _exit(0);
    }
    int status = 0;
    if (pid < 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0)
    {
        expect(0, "a scenario ran to its end");
    }
}

static void fill(void *p, int byte, size_t n)
{
    for (size_t i = 0; i < n; i++)
    {
        ((volatile unsigned char *)p)[i] = (unsigned char)byte;
    }
}

static int all_equal(const void *p, int byte, size_t n)
{
    for (size_t i = 0; i < n; i++)
    {
        if (((const unsigned char *)p)[i] != (unsigned char)byte)
        {
            return 0;
        }
    }
    return 1;
}

static void *alloc(size_t size, int zero)
{
    return zero ? kzalloc(size) : kmalloc(size);
}

static const size_t sizes[] = { 1, 2, 100, 4095, 4096, 4097, 5000, 8191, 8192, 12289 };
#define NSIZES (sizeof(sizes) / sizeof(sizes[0]))

static size_t blocks_of(size_t size)
{
    return (size + BLOCK - 1) / BLOCK;
}

// arg: size index, kzalloc or kmalloc, and what is written: 0 nothing but the bytes asked for,
// 1 a NUL one past the size, 2 the last byte of the slack.
static void overflow_one(long arg)
{
    size_t size = sizes[arg % NSIZES], total = blocks_of(size) * BLOCK;
    int zero = arg / NSIZES % 2, write = arg / NSIZES / 2;
    unsigned char *p = alloc(size, zero);
    expect(p != 0, "allocation works");
    fill(p, 0xA5, size);
    if (write == 1)
    {
        p[size] = 0x00;
    }
    if (write == 2)
    {
        p[total - 1] = 0x41;
    }
    RUN(kfree(p););
    if (write == 0)
    {
        expect(panics == 0, "using exactly the requested bytes is fine");
    }
    else
    {
        expect(panicked_with(KHEAP_PANIC_WRITE_PAST_END), "a write past the size panics at kfree with the end message");
    }
}

static void case_overflow(void)
{
    for (long arg = 0; arg < 3 * 2 * (long)NSIZES; arg++)
    {
        if (sizes[arg % NSIZES] % BLOCK != 0 || arg / NSIZES / 2 == 0) // whole pages have no slack: case pages
        {
            scenario(overflow_one, arg);
        }
    }
}

// arg: where in three freed blocks the write goes (offsets[arg / 2]), and kzalloc or kmalloc to take them.
static const size_t offsets[] = { 0, 1, 4095, 4096, 5000, 3 * BLOCK - 1 };

static void freed_offset(long arg)
{
    unsigned char *p = kmalloc(3 * BLOCK), *q;
    fill(p, 0xA5, 3 * BLOCK);
    RUN(kfree(p););
    expect(panics == 0, "freeing used memory is fine");
    p[offsets[arg / 2]] = 0x41;
    RUN(q = alloc(3 * BLOCK, arg % 2););
    expect(panicked_with(KHEAP_PANIC_WRITE_AFTER_FREE), "a write after free panics at the next allocation of that block");
}

// The whole block is checked, not only the requested bytes.
static void freed_slack(long arg)
{
    unsigned char *p = kmalloc(100), *q;
    fill(p, 0xA5, 100);
    RUN(kfree(p););
    p[2000] = 0x41;
    RUN(q = kmalloc(100););
    expect(panicked_with(KHEAP_PANIC_WRITE_AFTER_FREE), "a write after free into the old slack panics too");
}

// Only the blocks an allocation takes are checked: a write into the second of three blocks doesn't
// stop an allocation of the first, and stops the next one.
static void freed_other_block(long arg)
{
    unsigned char *p = kmalloc(3 * BLOCK), *q;
    RUN(kfree(p););
    p[BLOCK + 7] = 0x41;
    RUN(q = kmalloc(BLOCK););
    expect(panics == 0 && q == p, "an allocation of the first block, which is intact, is fine");
    RUN(q = kmalloc(BLOCK););
    expect(panicked_with(KHEAP_PANIC_WRITE_AFTER_FREE), "the next allocation takes the written block and panics");
}

// Freed memory doesn't keep what it held, so a read after free doesn't see old data.
static void freed_content(long arg)
{
    unsigned char *p = kmalloc(2 * BLOCK);
    fill(p, 0xA5, 2 * BLOCK);
    kfree(p);
    expect(all_equal(p, KHEAP_POISON, 2 * BLOCK), "freed memory is filled with the poison byte");
}

// A partly reused allocation: the reused block is free to use and checked again at its next free,
// the blocks nobody took still hold what they held.
static void freed_reuse(long arg)
{
    unsigned char *p = kmalloc(3 * BLOCK), *q;
    kfree(p);
    q = kmalloc(BLOCK);
    expect(q == p, "the first block is reused");
    fill(q, 0x77, BLOCK);
    RUN(kfree(q););
    RUN(q = kmalloc(3 * BLOCK););
    expect(panics == 0 && q == p, "a reused block and two untouched ones are intact");
    q[10] = 0x41;
    RUN(kfree(q););
    expect(panics == 0, "a block written while allocated is fine at free");
    RUN(q = kmalloc(3 * BLOCK););
    expect(panics == 0, "and checked clean at its next allocation");
}

static void case_freed(void)
{
    for (long arg = 0; arg < 2 * (long)(sizeof(offsets) / sizeof(offsets[0])); arg++)
    {
        scenario(freed_offset, arg);
    }
    scenario(freed_slack, 0);
    scenario(freed_other_block, 0);
    scenario(freed_content, 0);
    scenario(freed_reuse, 0);
}

static void clean_rounds(long arg)
{
    unsigned char *p[3];
    for (int round = 0; round < 4; round++)
    {
        for (size_t s = 0; s < NSIZES; s++)
        {
            size_t size = sizes[s];
            int zero = (round + (int)s) & 1;
            RUN(p[0] = alloc(size, zero); fill(p[0], round + 1, size);
                p[1] = alloc(size + 1, zero); fill(p[1], 0x33, size + 1);
                kfree(p[0]);
                p[2] = alloc(size, zero); fill(p[2], 0x44, size);
                kfree(p[1]); kfree(p[2]););
            if (panics)
            {
                expect(0, "a clean use panicked");
                return;
            }
        }
    }
    expect(1, "alloc, use and free in every shape, four rounds, never panics");
}

static void clean_zero(long arg)
{
    size_t size = sizes[arg];
    unsigned char *a = kmalloc(blocks_of(size) * BLOCK);
    fill(a, 0xA5, blocks_of(size) * BLOCK);
    kfree(a);
    RUN(a = kzalloc(size););
    expect(panics == 0 && a && all_equal(a, 0, size), "kzalloc of a freed block gives zeroes");
}

static void case_clean(void)
{
    scenario(clean_rounds, 0);
    for (long s = 0; s < (long)NSIZES; s++)
    {
        scenario(clean_zero, s);
    }
}

// arg: the size of the first and third allocation in blocks, with a one-block neighbour between them.
static void pages_one(long arg)
{
    size_t size = arg * BLOCK;
    unsigned char *a = kmalloc(size), *b = kmalloc(BLOCK), *c = kmalloc(size), *old = a;
    expect(b == a + size && c == b + BLOCK, "the three allocations are next to each other");
    fill(a, 0xA5, size);
    fill(b, 0x42, BLOCK);
    fill(c, 0x43, size);
    RUN(kfree(a););
    expect(panics == 0, "a page multiple frees cleanly");
    expect(all_equal(b, 0x42, BLOCK), "the byte after it, the neighbour's, is untouched");
    b[0] = 0x00; // the neighbour's own write: what a canary one past the end would call an overflow
    RUN(kfree(c););
    expect(panics == 0, "the next page multiple frees cleanly");
    RUN(a = kmalloc(size););
    expect(panics == 0 && a == old, "its blocks are taken again cleanly");
    RUN(kfree(b););
    expect(panics == 0, "a neighbour that wrote its first byte frees cleanly");
}

static void pages_last_byte(long arg)
{
    unsigned char *a = kmalloc(2 * BLOCK);
    a[2 * BLOCK - 1] = 0x00;
    RUN(kfree(a););
    expect(panics == 0, "the last byte of a page multiple is data");
}

static void case_pages(void)
{
    for (long blocks = 1; blocks <= 3; blocks++)
    {
        scenario(pages_one, blocks);
    }
    scenario(pages_last_byte, 0);
}

// The table and the first blocks (and one far block) of the heap, to see that nothing moved.
static struct snapshot
{
    HEAP_BLOCK_TABLE_ENTRY entries[TABLE_BLOCKS];
    unsigned char first_blocks[16 * BLOCK];
    unsigned char far_block[BLOCK];
} before, after;

static void take(struct snapshot *s)
{
    for (size_t i = 0; i < TABLE_BLOCKS; i++)
    {
        s->entries[i] = kernel_heap.table->entries[i];
    }
    for (size_t i = 0; i < sizeof(s->first_blocks); i++)
    {
        s->first_blocks[i] = heap_start[i];
    }
    for (size_t i = 0; i < BLOCK; i++)
    {
        s->far_block[i] = heap_start[FAR_BLOCK * BLOCK + i];
    }
}

static int same(void)
{
    for (size_t i = 0; i < sizeof(before); i++)
    {
        if (((unsigned char *)&before)[i] != ((unsigned char *)&after)[i])
        {
            return 0;
        }
    }
    return 1;
}

static void badfree_all(long arg)
{
    unsigned char *a = kmalloc(3 * BLOCK); // live, three blocks
    unsigned char *b = kmalloc(100);       // live, one block, with an overflow already written
    unsigned char *c = kmalloc(BLOCK);     // freed below
    unsigned char *d = kmalloc(2 * BLOCK); // freed below, never written
    fill(a, 0xA5, 3 * BLOCK);
    fill(b, 0x42, 100);
    b[100] = 0x00;
    fill(c, 0x43, BLOCK);
    RUN(kfree(c););
    RUN(kfree(d););
    expect(panics == 0 && warnings == 0, "valid frees: no panic, no warning");

    struct
    {
        const char *what;
        void *ptr;
    } bad[] = {
        {"NULL", 0},
        {"inside a live block", a + 1},
        {"the second block of a live allocation", a + BLOCK},
        {"an allocation that was freed (double free)", c},
        {"a block never allocated", heap_start + FAR_BLOCK * BLOCK},
        {"below the heap", heap_start - BLOCK},
        {"the first address after the heap", heap_end},
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
    {
        take(&before);
        int w = warnings;
        RUN(kfree(bad[i].ptr););
        take(&after);
        expect(panics == 0, bad[i].what);
        expect(same(), "no table entry and no block byte changed");
        expect(warnings > w || bad[i].ptr == 0, "a bad free warns (NULL may be silent)");
    }

    // The live allocations are as they were: their frees still do their checks.
    RUN(kfree(a););
    expect(panics == 0, "the allocation that bad frees pointed into frees cleanly");
    RUN(kfree(b););
    expect(panicked_with(KHEAP_PANIC_WRITE_PAST_END), "the overflow of a live allocation is still found after the bad frees");
    // And the freed blocks are as they were: taking them is clean.
    RUN(c = kmalloc(BLOCK); d = kmalloc(2 * BLOCK););
    expect(panics == 0 && c && d, "a block freed once and freed again is taken cleanly");
}

static void case_badfree(void)
{
    scenario(badfree_all, 0);
}

static void refused_all(long arg)
{
    unsigned char *p;
    take(&before);
    RUN(p = kmalloc(0););
    expect(panics == 0 && p == 0, "kmalloc(0) is NULL");
    RUN(p = kzalloc(0););
    expect(panics == 0 && p == 0, "kzalloc(0) is NULL");
    RUN(p = kmalloc((size_t)-1););
    expect(panics == 0 && p == 0, "an impossible size is NULL");
    RUN(p = kmalloc(heap_end - heap_start + BLOCK););
    expect(panics == 0 && p == 0, "more than the heap is NULL");
    RUN(kfree(p););
    take(&after);
    expect(panics == 0 && same(), "nothing in the heap changed");
    RUN(p = kmalloc(100););
    expect(panics == 0 && p != 0, "the heap still works");
}

static void case_refused(void)
{
    scenario(refused_all, 0);
}

// The size an allocation was asked for is known while it lives, from its first byte only.
static void size_one(long arg)
{
    size_t size = sizes[arg];
    unsigned char *p = kmalloc(size), *q = kzalloc(size);
    expect(kheap_allocation_size(p) == size && kheap_allocation_size(q) == size, "a live allocation reports the size it was asked for");
    expect(kheap_allocation_size(p + 1) == 0, "an address inside it reports no size");
    expect(blocks_of(size) < 2 || kheap_allocation_size(p + BLOCK) == 0, "the second block of a large one reports none");
    kfree(p + 1);
    expect(kheap_allocation_size(p) == size, "a bad free doesn't change it");
    RUN(kfree(p););
    expect(kheap_allocation_size(p) == 0, "a freed allocation has none");
    expect(kheap_allocation_size(0) == 0 && kheap_allocation_size(heap_start - BLOCK) == 0, "nor do addresses outside the heap");
}

static void case_size(void)
{
    for (long s = 0; s < (long)NSIZES; s++)
    {
        scenario(size_one, s);
    }
}

static void off_all(long arg)
{
    unsigned char *p, *q;
    fill(heap_start, 0x5A, 2 * BLOCK);
    p = kmalloc(100);
    expect(all_equal(p, 0x5A, BLOCK), "an allocation doesn't touch the memory it takes");
    fill(p, 0xA5, 100);
    p[100] = 0x00;
    RUN(kfree(p););
    expect(panics == 0, "a write past the end is not looked for");
    expect(all_equal(p, 0xA5, 100), "freed memory is left as it was");
    p[50] = 0x41;
    RUN(q = kmalloc(100););
    expect(panics == 0 && q == p, "a write after free is not looked for");
    RUN(kfree((void *)1); kfree(q); kfree(q););
    expect(panics == 0, "bad frees are ignored as before");
    expect(kheap_allocation_size(q) == 0, "no sizes are recorded");
}

static void case_off(void)
{
    expect(!IS_ENABLED(CONFIG_HEAP_CHECKS), "this build has the checks off");
    scenario(off_all, 0);
}

int main(int argc, char **argv)
{
    static const struct
    {
        const char *name;
        int checked; // 1: needs the checks on, 0: needs them off
        void (*run)(void);
    } cases[] = {
        { "overflow", 1, case_overflow }, { "freed", 1, case_freed },     { "clean", 1, case_clean },
        { "pages", 1, case_pages },       { "badfree", 1, case_badfree }, { "refused", 1, case_refused }, { "size", 1, case_size },
        { "off", 0, case_off },
    };

    // The region the kernel's heap is built in, and the counters the scenario processes add to.
    void *region = mmap(phys_to_virt(REGION_START), REGION_BYTES, 3, 0x2 | 0x20 | 0x4000 | 0x100000, -1, 0);
    tally = mmap(0, 4096, 3, 0x1 | 0x20, -1, 0);
    if (region != phys_to_virt(REGION_START) || tally == (void *)-1)
    {
        printf("can't map the heap at 0x%x\n", REGION_START);
        return 2;
    }

    int ran = 0, bad_cases = 0;
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        int wanted = argc < 2 && cases[i].checked == IS_ENABLED(CONFIG_HEAP_CHECKS);
        for (int a = 1; a < argc; a++)
        {
            int k = 0;
            while (argv[a][k] && argv[a][k] == cases[i].name[k])
            {
                k++;
            }
            wanted |= argv[a][k] == 0 && cases[i].name[k] == 0;
        }
        if (!wanted)
        {
            continue;
        }
        ran++;
        tally->checks = tally->failed = 0;
        if (cases[i].checked == IS_ENABLED(CONFIG_HEAP_CHECKS))
        {
            alarm(300);
            cases[i].run();
        }
        else
        {
            expect(0, "the build has the switch this case needs");
        }
        printf("  %s: %d checks, %d failed\n", cases[i].name, tally->checks, tally->failed);
        bad_cases += tally->failed != 0;
    }
    printf("heap-checks host check: %d of %d cases failed\n", bad_cases, ran);
    fflush(0);
    return bad_cases || !ran ? 1 : 0;
}
