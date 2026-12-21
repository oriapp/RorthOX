/*
 * Host check for scripts/tests/memory-map.sh: kernel/memory/memmap.c (the E820 and Multiboot 1
 * readers and memmap_sanitize) against the independent model of memmap-model.h (model_compare),
 * under ASan and UBSan.
 *
 * Cases:
 *   table   fixed maps, each read as E820 entries and as a Multiboot 1 mmap (size 20): unsorted
 *           input, reserved inside usable, usable inside reserved, three types over one range,
 *           touching ranges, unaligned usable bounds, zero lengths, attribute bit 0 clear (on some
 *           entries: left out; on all: ignored), unknown
 *           types, a range above 4 GiB, ranges that pass 2^64; most with a hand-written result too.
 *           Multiboot entries of size 24 and 21 (unaligned fields), a cut last entry, a length that
 *           isn't a multiple, size < 20, size 0xFFFFFFFC (size + 4 wraps), a length past 64 KiB
 *           (only 64 KiB are read); a full map keeps every hole and counts what it lost; more
 *           pieces than MEMMAP_MAX
 *   random  10,000 random E820 maps (seed n for map n) of 0..40 entries on a few shared edges,
 *           then 200 of 129..400 entries (the rules only: the model holds at most MEMMAP_MAX)
 *
 * Usage: memmap [case...]   (no argument: every case)
 * Prints "  <case>: <n> checks, <failed> failed" per case, then "memmap host check: <failed> of <n> cases failed".
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "memmap-model.h"

void klog(int level, const char *subsys, const char *fmt, ...)
{
}

static int checks, failures;

static void expect(int ok, const char *name, const char *what)
{
    checks++;
    if (!ok)
    {
        failures++;
        printf("  not ok %s: %s\n", name, what);
    }
}

struct entry
{
    uint64_t base, length;
    uint32_t type, attr;
};

// Reads raw (E820 entries when mb1_length is 0, else a Multiboot 1 mmap) side by side with the
// model; the Multiboot read must return want_res, and the map equal want when it isn't NULL.
static void run(const char *name, const uint8_t *raw, uint32_t e820_count, uint32_t mb1_length, int want_res,
                const struct memmap *want)
{
    static struct memmap map;
    const char *broken;
    int res;

    broken = model_compare(raw, e820_count, mb1_length, &map, &res);
    expect(!broken, name, broken ? broken : "");
    expect(res == want_res, name, "read result");
    if (want)
        expect(!model_differ(&map, want), name, "sanitized map equals the hand-written one");
}

static uint8_t raw[MODEL_MAX * 24 + 8];

static uint32_t put_e820(const struct entry *e, int n)
{
    for (int i = 0; i < n; i++)
        memcpy(raw + i * 24, &e[i], 24);
    return n;
}

// Multiboot 1 entries of that size field (>= 20); returns the mmap length.
static uint32_t put_mb1(const struct entry *e, int n, uint32_t size)
{
    uint32_t off = 0;
    memset(raw, 0xa5, sizeof(raw));
    for (int i = 0; i < n; i++, off += size + 4)
    {
        memcpy(raw + off, &size, 4);
        memcpy(raw + off + 4, &e[i], 20);
    }
    return off;
}

#define U(b, l)                \
    {                          \
        b, l, MEMMAP_USABLE, 1 \
    }
#define RS(b, l)                 \
    {                            \
        b, l, MEMMAP_RESERVED, 1 \
    }

struct table_case
{
    const char *name;
    int n;
    struct entry in[6];
    int out_n; // -1: no hand-written result
    struct memmap_region out[6];
};

static const struct table_case table[] = {
    {"unsorted", 3, {U(0x100000, 0x7ee0000), U(0, 0x9fc00), RS(0xf0000, 0x10000)}, 3, {{0, 0x9f000, 1}, {0xf0000, 0x10000, 2}, {0x100000, 0x7ee0000, 1}}},
    {"reserved inside usable", 2, {U(0, 0x100000), RS(0x40000, 0x1000)}, 3, {{0, 0x40000, 1}, {0x40000, 0x1000, 2}, {0x41000, 0xbf000, 1}}},
    {"usable inside reserved", 2, {RS(0, 0x10000), U(0x4000, 0x4000)}, 1, {{0, 0x10000, 2}}},
    {"three types", 3, {U(0, 0x10000), {0x8000, 0x10000, MEMMAP_ACPI, 1}, RS(0xc000, 0x14000)}, 3, {{0, 0x8000, 1}, {0x8000, 0x10000, 3}, {0x18000, 0x8000, 2}}},
    {"touching", 4, {U(0, 0x1000), U(0x1000, 0x2000), RS(0x3000, 0x1000), RS(0x4000, 0x1000)}, 2, {{0, 0x3000, 1}, {0x3000, 0x2000, 2}}},
    {"unaligned", 2, {U(0x123, 0x4ddd), RS(0x5001, 0x10)}, 2, {{0x1000, 0x3000, 1}, {0x5001, 0x10, 2}}},
    {"zero length", 2, {U(0x1000, 0), RS(0x2000, 0)}, 0, {{0}}},
    {"attribute bit 0", 3, {U(0, 0x10000), {0x2000, 0x1000, MEMMAP_RESERVED, 0}, {0x20000, 0x1000, 1, 2}}, 1, {{0, 0x10000, 1}}},
    {"attribute bit 0 clear on all", 2, {{0, 0x10000, 1, 0}, {0x2000, 0x1000, MEMMAP_RESERVED, 2}}, 3, {{0, 0x2000, 1}, {0x2000, 0x1000, 2}, {0x3000, 0xd000, 1}}},
    {"unknown types", 4, {{0, 0x1000, 0, 1}, {0x1000, 0x1000, 6, 1}, {0x2000, 0x1000, 12, 1}, {0x3000, 0x1000, 0xffffffff, 1}}, 1, {{0, 0x4000, 2}}},
    {"above 4 GiB", 2, {U(0x100000000ull, 0x40000000), U(0xfffff000, 0x1000)}, 1, {{0xfffff000, 0x40001000, 1}}},
    {"past 2^64", 3, {U(0xfffffffffffff000ull, 0x2000), RS(0xfffffffffffffff0ull, 0x100), U(0xffffffffffffe000ull, 0x1000)}, 2, {{0xffffffffffffe000ull, 0x1000, 1}, {0xfffffffffffffff0ull, 0xf, 2}}},
};

static void case_table(void)
{
    static struct memmap want, map;
    static struct entry many[MEMMAP_MAX + 1];
    struct entry e[2] = {U(0, 0x100000), RS(0x40000, 0x1000)};
    uint32_t length, wrap = 0xfffffffc;

    for (size_t c = 0; c < sizeof(table) / sizeof(table[0]); c++)
    {
        const struct table_case *t = &table[c];
        int attribute_clear = 0;
        for (int i = 0; i < t->n; i++)
            attribute_clear |= !(t->in[i].attr & 1);
        want.count = t->out_n < 0 ? 0 : t->out_n;
        memcpy(want.region, t->out, sizeof(t->out));
        run(t->name, raw, put_e820(t->in, t->n), 0, 0, t->out_n < 0 ? NULL : &want);
        // Multiboot has no attribute: only the maps without a clear bit 0 read the same.
        run(t->name, raw, 0, put_mb1(t->in, t->n, 20), 0, t->out_n < 0 || attribute_clear ? NULL : &want);
    }
    run("mb1 size 24", raw, 0, put_mb1(e, 2, 24), 0, NULL);
    run("mb1 size 21", raw, 0, put_mb1(e, 2, 21), 0, NULL);
    run("mb1 cut last entry", raw, 0, put_mb1(e, 2, 20) - 1, -EINVARG, NULL);
    run("mb1 trailing bytes", raw, 0, put_mb1(e, 2, 20) + 5, -EINVARG, NULL);
    run("mb1 size 19", raw, 0, put_mb1(e, 2, 19), -EINVARG, NULL);
    length = put_mb1(e, 2, 20);
    memcpy(raw + 24, &wrap, 4);
    run("mb1 size + 4 wraps", raw, 0, length, -EINVARG, NULL);

    // A length past the cap: only MEMMAP_MULTIBOOT1_MAX_LENGTH bytes exist (ASan sees any more).
    uint8_t *big = malloc(MEMMAP_MULTIBOOT1_MAX_LENGTH);
    for (uint32_t off = 0; off + 24 <= MEMMAP_MULTIBOOT1_MAX_LENGTH; off += 24)
        memcpy(big + off, raw, 24); // the first entry of the last put_mb1: size 20, usable
    run("mb1 length past 64 KiB", big, 0, 0xffffffff, -EINVARG, NULL);
    free(big);

    // A full map: each hole still wins over the usable memory it lies in.
    for (int i = 0; i < MEMMAP_MAX; i++)
        many[i] = (struct entry)U((uint64_t)i << 20, 1 << 20);
    many[MEMMAP_MAX] = (struct entry)RS(0, 0x1000);
    run("full map keeps a hole", raw, put_e820(many, MEMMAP_MAX + 1), 0, 0, NULL);
    map.count = MEMMAP_MAX;
    expect(memmap_add(&map, 0, 1, MEMMAP_USABLE) == -ENOMEM && map.lost == 1, "full map", "memmap_add says it left one out");
    // 255 pieces from 128 entries: the first MEMMAP_MAX stay.
    many[0] = (struct entry)U(0, 128 << 20);
    for (int i = 1; i < MEMMAP_MAX; i++)
        many[i] = (struct entry)RS((uint64_t)i << 20, 0x1000);
    run("more pieces than MEMMAP_MAX", raw, put_e820(many, MEMMAP_MAX), 0, 0, NULL);
}

static uint32_t seed;
static uint32_t rnd(uint32_t n)
{
    seed = seed * 1103515245 + 12345;
    return (seed >> 8) % n;
}

static void case_random(void)
{
    static struct entry e[400];
    static const uint64_t edges[] = {0, 0x123, 0x1000, 0x9fc00, 0xa0000, 0x100000, 0x7fe0000, 0xffffffff, 0x100000000ull,
                                     0xfffffffffffff000ull};
    for (uint32_t c = 0; c < 10200; c++)
    {
        seed = c;
        int n = c < 10000 ? (int)rnd(41) : 129 + (int)rnd(272);
        for (int i = 0; i < n; i++)
        {
            uint64_t base = edges[rnd(10)] + rnd(4) * 0x800;
            uint64_t end = edges[rnd(10)] + rnd(4) * 0x800 + rnd(2);
            e[i] = (struct entry){base, rnd(8) ? end - base : rnd(3) * 0x1000, rnd(7), rnd(10) ? 1 : 0};
        }
        char name[32];
        snprintf(name, sizeof(name), "random %u", c);
        run(name, raw, put_e820(e, n), 0, 0, NULL);
    }
}

int main(int argc, char **argv)
{
    static const struct
    {
        const char *name;
        void (*run)(void);
    } cases[] = {{"table", case_table}, {"random", case_random}};
    int failed_cases = 0, ran = 0;

    for (size_t c = 0; c < sizeof(cases) / sizeof(cases[0]); c++)
    {
        int wanted = argc < 2;
        for (int a = 1; a < argc; a++)
            wanted |= strcmp(argv[a], cases[c].name) == 0;
        if (!wanted)
            continue;
        checks = failures = 0;
        cases[c].run();
        printf("  %s: %d checks, %d failed\n", cases[c].name, checks, failures);
        failed_cases += failures != 0;
        ran++;
    }
    printf("memmap host check: %d of %d cases failed\n", failed_cases, ran);
    return failed_cases != 0;
}
