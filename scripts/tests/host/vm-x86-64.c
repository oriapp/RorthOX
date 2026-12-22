/*
 * Host check for scripts/tests/vm-x86-64.sh: the x86-64 user address spaces (kernel/arch/x86_64/vm.c). The
 * direct map is a host buffer at ARCH_TEST_DIRECT_MAP_OFFSET, so every table pointer goes through
 * phys_to_virt as in the kernel, and the tables are walked here by hand.
 * Cases: share (entries 256-511 copied, the lower half empty, the kernel's tables untouched, a
 * kernel half with U or without its entries is a panic), map (the
 * leaf for every flag with NX on and off, upper entries P|W|U, tables added), enomem (each allocation of
 * a six-table mapping failing in turn leaves nothing linked), refuse (bad arguments and walks change
 * nothing, a space is refused while CR3 holds it), translate (each missing bit at each level, the kernel half,
 * non-canonical addresses, a remap replaces the leaf), free (the heap back to its start, a loaded or the kernel's
 * space is a panic).
 */
#include <stdint.h>
#include <stddef.h>
#include <setjmp.h>
#include "host.h"
#include "kalloc.h"
#include "status.h"
#include <asm/page.h>

#define P 0x1ULL
#define W 0x2ULL
#define U 0x4ULL
#define PS 0x80ULL
#define NX (1ULL << 63)
#define ADDR 0x000FFFFFFFFFF000ULL
#define IDX(va, level) ((unsigned)(((va) >> (12 + 9 * (level))) & 511))
#define FRAME 0x2000000ULL // a physical address to map: never dereferenced
#define VA 0x401000ULL

static jmp_buf escape;
static int panics, checks, failed, nx_on = 1;
static uint64_t loaded, kernel_pml4[512], copy[512];
static arch_vm_t kernel = {kernel_pml4, NULL};
static void *ktable;

void PANIC(const char *msg, const char *file, int line)
{
    panics++;
    longjmp(escape, 1);
}

void paging_load_directory(uint64_t *pml4)
{
    loaded = (uint64_t)virt_to_phys(pml4);
}

uint64_t paging_loaded_directory(void)
{
    return loaded;
}

int paging_nx_in_use(void)
{
    return nx_on;
}

static void check(int ok, const char *what, long n)
{
    checks++;
    if (!ok)
    {
        failed++;
        printf("  FAIL %s (%ld)\n", what, n);
    }
}

static void free_vm(arch_vm_t *vm)
{
    arch_vm_free(vm);
}

static int panics_on(void (*f)(arch_vm_t *), arch_vm_t *vm)
{
    int before = panics;
    if (!setjmp(escape))
    {
        f(vm);
    }
    return panics == before + 1;
}

static arch_vm_t *new_vm(void)
{
    arch_vm_t *vm = arch_vm_new(&kernel);
    check(vm != NULL, "arch_vm_new", 0);
    return vm;
}

// The entry of va at a level of vm's tables (3 = PML4 ... 0 = PT), NULL when a level above is absent.
static uint64_t *entry(arch_vm_t *vm, uint64_t va, int level)
{
    uint64_t *table = vm->pml4;
    for (int l = 3; l > level; l--)
    {
        if (!(table[IDX(va, l)] & P))
        {
            return NULL;
        }
        table = phys_to_virt(table[IDX(va, l)] & ADDR);
    }
    return &table[IDX(va, level)];
}

static void save(arch_vm_t *vm)
{
    for (int i = 0; i < 512; i++)
    {
        copy[i] = vm->pml4[i];
    }
}

static int unchanged(arch_vm_t *vm)
{
    for (int i = 0; i < 512; i++)
    {
        if (copy[i] != vm->pml4[i])
        {
            return 0;
        }
    }
    return 1;
}

// 0 when the walk gives FRAME + the page offset, -1 for a refusal that left *phys alone, else -2.
static int translate(arch_vm_t *vm, uint64_t va, int write)
{
    uintptr_t out = 0x1234;
    int res = arch_vm_user_translate(vm, va, write, &out);
    if (res == 0)
    {
        return out == FRAME + (va & 0xFFF) ? 0 : -2;
    }
    return out == 0x1234 ? -1 : -2;
}

static void new_and_free(arch_vm_t *source)
{
    arch_vm_free(arch_vm_new(source));
}

static void share(void)
{
    int live = kalloc_live();
    arch_vm_t *vm = new_vm();
    int low = 1, high = 1;
    for (int i = 0; i < 256; i++)
    {
        low &= vm->pml4[i] == 0;
        high &= vm->pml4[256 + i] == kernel_pml4[256 + i];
    }
    check(low && high, "lower half empty, 256-511 equal to the kernel's", 0);
    check(vm->pml4 != kernel_pml4 && kalloc_live() > live, "a new space has its own PML4", kalloc_live() - live);
    check(arch_vm_map_range(vm, VA, FRAME, 1, VM_USER) == 0, "map", 0);
    check(vm->pml4[256] == kernel_pml4[256] && kernel_pml4[0] == 0, "the kernel's PML4 is unchanged", 0);
    free_vm(vm);
    check(kalloc_is_live(ktable) && kalloc_live() == live, "free keeps the kernel's tables", 0);
    check(panics_on(free_vm, &kernel), "freeing the kernel's own space panics", 0);
    vm = new_vm();
    vm->pml4[300] ^= 8;
    check(panics_on(free_vm, vm), "freeing a space whose kernel half changed panics", 0);
    vm->pml4[300] = kernel_pml4[300];
    free_vm(vm);
    // A kernel half reachable from ring 3, or not built yet, is no source.
    kernel_pml4[300] |= U;
    check(panics_on(new_and_free, &kernel) && kalloc_live() == live, "a U bit in the kernel half panics", 0);
    kernel_pml4[300] &= ~U;
    kernel_pml4[511] &= ~P;
    check(panics_on(new_and_free, &kernel) && kalloc_live() == live, "an absent window entry panics", 0);
    kernel_pml4[511] |= P;
}

static void map(void)
{
    static const struct
    {
        int flags;
        uint64_t leaf;
    } rows[] = {
        {VM_USER | VM_WRITE, P | W | U | NX},
        {VM_USER, P | U | NX},
        {VM_USER | VM_EXEC, P | U},
        {VM_WRITE, P | W | NX},
        {VM_USER | VM_WRITE | VM_EXEC, P | W | U},
        {0, P | NX},
    };
    for (int nx = 1; nx >= 0; nx--)
    {
        nx_on = nx;
        arch_vm_t *vm = new_vm();
        for (unsigned i = 0; i < sizeof(rows) / sizeof(rows[0]); i++)
        {
            uint64_t va = 0x400000 + i * 0x1000, frame = FRAME + i * 0x1000;
            int live = kalloc_live();
            check(arch_vm_map_range(vm, va, frame, 1, rows[i].flags) == 0, "map", i);
            check(kalloc_live() == live + (i == 0 ? 3 : 0), "three tables for the first page, none for the next", i);
            check(*entry(vm, va, 0) == (frame | (rows[i].leaf & ~(nx ? 0 : NX))), "leaf = frame | flags, NX without VM_EXEC when NX is on", i);
        }
        for (int l = 3; l >= 1; l--)
        {
            check((*entry(vm, 0x400000, l) & ~ADDR) == (P | W | U), "upper entries are exactly P|W|U", l);
        }
        int live = kalloc_live();
        check(arch_vm_map_range(vm, 0x5FF000, FRAME, 2, VM_USER) == 0 && kalloc_live() == live + 1, "two pages over a 2 MiB edge add one table", 0);
        check(arch_vm_map_range(vm, 0x7FFFFFFFF000, FRAME, 1, VM_USER) == 0, "the last user page", 0);
        check(arch_vm_map_range(vm, 0x400000, FRAME, 0, VM_USER) == 0, "no pages", 0);
        check(paging_range_is_private(vm, (void *)0x400000, (void *)0x600000) && !paging_range_is_private(vm, (void *)0x400000, (void *)0xA00000), "paging_range_is_private: tables exist or not", 0);
        free_vm(vm);
    }
    nx_on = 1;
}

static void enomem(void)
{
    arch_vm_t *vm = new_vm();
    int live = kalloc_live();
    // Two pages either side of 512 GiB: a PDPT, a PD and a PT for each.
    for (int fail = 1; fail <= 6; fail++)
    {
        save(vm);
        kalloc_fail_at(kalloc_calls() + fail);
        check(arch_vm_map_range(vm, 0x7FFFFFF000, FRAME, 2, VM_USER) == -ENOMEM, "ENOMEM", fail);
        kalloc_fail_at(0);
        check(unchanged(vm) && kalloc_live() == live, "nothing linked, nothing left allocated", fail);
    }
    check(arch_vm_map_range(vm, 0x7FFFFFF000, FRAME, 2, VM_USER) == 0 && kalloc_live() == live + 6, "it maps with six tables", 0);
    check(entry(vm, 0x7FFFFFF000, 0) && entry(vm, 0x8000000000, 0) && *entry(vm, 0x8000000000, 0) == ((FRAME + 0x1000) | P | U | NX), "both pages are there", 0);
    free_vm(vm);
}

static void refuse(void)
{
    arch_vm_t *vm = new_vm(), *other = new_vm();
    static const struct
    {
        uint64_t va, phys;
        size_t count;
        int flags;
    } rows[] = {
        {0, FRAME, 1, VM_USER},
        {0x400800, FRAME, 1, VM_USER},
        {0x400000, FRAME + 8, 1, VM_USER},
        {0x400000, FRAME, 1, VM_USER | 1},
        {0x400000, FRAME, 1, VM_USER | 0x10},
        {0x7FFFFFFFF000, FRAME, 2, VM_USER},
        {0x800000000000, FRAME, 1, VM_USER},
        {0xFFFF800000000000, FRAME, 1, VM_USER},
        {0x400000, ARCH_PHYS_LIMIT - 0x1000, 2, VM_USER},
        {0x400000, FRAME, (size_t)-1, VM_USER},
    };
    int live = kalloc_live();
    save(vm);
    for (unsigned i = 0; i < sizeof(rows) / sizeof(rows[0]); i++)
    {
        check(arch_vm_map_range(vm, rows[i].va, rows[i].phys, rows[i].count, rows[i].flags) == -EINVARG, "bad argument", i);
    }
    check(arch_vm_map_range(&kernel, 0x400000, FRAME, 1, VM_USER) == -EINVARG, "the kernel's space", 0);
    check(arch_vm_map_range(NULL, 0x400000, FRAME, 1, VM_USER) == -EINVARG, "NULL", 0);
    check(unchanged(vm) && kalloc_live() == live, "a refusal changes nothing", 0);
    arch_vm_switch(vm);
    check(loaded == (uint64_t)virt_to_phys(vm->pml4), "arch_vm_switch loads the PML4", 0);
    check(arch_vm_map_range(vm, 0x400000, FRAME, 1, VM_USER) == -EINVARG && unchanged(vm), "the loaded space", 0);
    check(panics_on(free_vm, vm), "freeing the loaded space panics", 0);
    check(arch_vm_map_range(other, 0x400000, FRAME, 1, VM_USER) == 0, "another space maps while vm is loaded", 0);
    arch_vm_switch(other);
    check(arch_vm_map_range(vm, 0x400000, FRAME, 1, VM_USER) == 0, "vm maps once another is loaded", 0);
    // The refusal follows CR3 itself, not the last arch_vm_switch.
    paging_load_directory(vm->pml4);
    check(arch_vm_map_range(vm, 0x400000, FRAME, 1, VM_USER) == -EINVARG, "a space loaded around arch_vm_switch", 0);
    arch_vm_switch(&kernel);
    // A 1 GiB or 2 MiB page in the way of a mapping (the kernel never writes one in the lower half).
    for (int level = 2; level <= 3; level++)
    {
        *entry(vm, 0x400000, level) |= PS;
        save(vm);
        live = kalloc_live();
        check(arch_vm_map_range(vm, 0x401000, FRAME, 1, VM_USER) == -EINVARG && unchanged(vm), "PS in the way", level);
        check(arch_vm_map_range(vm, 0x401000, FRAME, 600, VM_USER) == -EINVARG && kalloc_live() == live, "PS under a longer range", level);
        *entry(vm, 0x400000, level) &= ~PS;
    }
    free_vm(vm);
    free_vm(other);
}

static void translate_cases(void)
{
    static const uint64_t bits[] = {P, U, W, PS};
    arch_vm_t *vm = new_vm();
    check(arch_vm_map_range(vm, VA, FRAME + VA - 0x401000, 1, VM_USER | VM_WRITE) == 0, "map", 0);
    check(translate(vm, VA + 0x234, 1) == 0 && translate(vm, VA, 0) == 0, "a user page reads and writes", 0);
    // Each bit cleared (or PS set) at each level: a read needs P and U everywhere, a write W too, and a PS entry above
    // the PT is no table (at the PT bit 7 is the PAT bit and changes nothing).
    for (int level = 3; level >= 0; level--)
    {
        uint64_t *e = entry(vm, VA, level), was = *e;
        for (int bit = 0; bit < 4; bit++)
        {
            *e = bit == 3 ? was | PS : was & ~bits[bit];
            int read_ok = bit == 2 || (bit == 3 && level == 0);
            int write_ok = bit == 3 && level == 0;
            check((translate(vm, VA, 0) == 0) == read_ok, "read with a bit changed", level * 4 + bit);
            check((translate(vm, VA, 1) == 0) == write_ok, "write with a bit changed", level * 4 + bit);
            *e = was;
        }
    }
    check(translate(vm, VA, 1) == 0, "restored", 0);
    // The same tables answer for these addresses too (the PML4 index repeats): only the address says no.
    vm->pml4[256] = vm->pml4[0];
    check(translate(vm, 0xFFFF800000000000 + VA, 0) == -1, "a kernel-half address", 0);
    check(translate(vm, 0x800000000000 + VA, 0) == -1, "the first address above the lower half", 0);
    check(translate(vm, 0x1000000000000ULL + VA, 0) == -1, "non-canonical, bit 48", 0);
    check(translate(vm, 0xFFFFFFFFFFFFFFFFULL, 1) == -1, "the top address", 0);
    vm->pml4[256] = kernel_pml4[256];
    check(translate(vm, 0x300000, 0) == -1 && translate(vm, 0, 0) == -1, "unmapped", 0);
    // A remap replaces the leaf: process_free revokes a freed block by mapping it again without VM_USER.
    check(arch_vm_map_range(vm, VA, FRAME, 1, VM_WRITE) == 0 && translate(vm, VA, 0) == -1 && translate(vm, VA, 1) == -1, "a supervisor remap revokes the page", 0);
    uintptr_t out;
    check(arch_vm_map_range(vm, VA, FRAME + 0x5000, 1, VM_USER) == 0 && arch_vm_user_translate(vm, VA, 0, &out) == 0 && out == FRAME + 0x5000 && translate(vm, VA, 1) == -1, "a user remap gives the new frame, read only", 0);
    check(arch_vm_user_translate(NULL, VA, 0, &out) < 0 && arch_vm_user_translate(vm, VA, 0, NULL) < 0, "NULL arguments", 0);
    free_vm(vm);
}

int main(void)
{
    kalloc_init();
    kalloc_set_alignment(4096);
    ktable = kzalloc(4096);
    for (int i = 256; i < 512; i++)
    {
        kernel_pml4[i] = (i == 256 ? virt_to_phys(ktable) : 0x7000 + 0x1000 * (unsigned)i) | P | W;
    }
    static const struct
    {
        const char *name;
        void (*run)(void);
    } cases[] = {{"share", share}, {"map", map}, {"enomem", enomem}, {"refuse", refuse}, {"translate", translate_cases}};
    int live = kalloc_live(), status = 0;
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        checks = failed = 0;
        cases[i].run();
        printf("  %s: %d checks, %d failed\n", cases[i].name, checks, failed);
        status |= failed != 0;
    }
    checks = failed = 0;
    check(kalloc_live() == live && kalloc_bad_frees() == 0 && kalloc_poison_errors() == 0, "every space freed: the heap is back to its start", kalloc_live() - live);
    printf("  free: %d checks, %d failed\n", checks, failed);
    return status | (failed != 0);
}
