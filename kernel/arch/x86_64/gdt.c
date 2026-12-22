#include <stddef.h>
#include <stdint.h>
#include "config.h"
#include "cpu.h"

// The kernel's long mode GDT (Intel SDM Vol. 3A 3.4.5 and 8.2.3), in the slot order of config.mk.
// boot32.asm loads a copy of the first six slots at its physical address; this one lives in .data
// in the kernel window, writable (ltr sets the TSS busy bit; the accessed bits are preset, so the
// CPU writes nothing else), and stays reachable once the identity map is gone. Non-static: the
// debug tests find it by name.
#define GDT_ENTRIES 8

uint64_t gdt[GDT_ENTRIES] __attribute__((aligned(16))) = {
    0,                  // 0x00 null
    0x00af9b000000ffff, // 0x08 P, DPL 0, execute/read, accessed, L=1 D=0 (L=1 with D=1 is reserved)
    0x00cf93000000ffff, // 0x10 P, DPL 0, read/write, accessed
    0,                  // 0x18 null: no 32-bit user code segment, so ring 3 can't enter compatibility mode
    0x00cff3000000ffff, // 0x20 P, DPL 3, read/write, accessed
    0x00affb000000ffff, // 0x28 P, DPL 3, execute/read, accessed, L=1 D=0
    0,                  // 0x30, 0x38: the 16-byte TSS descriptor, gdt_init fills it
    0,
};

_Static_assert(KERNEL_CODE_SELECTOR == 1 * 8, "kernel code selector must match GDT slot 1");
_Static_assert(KERNEL_DATA_SELECTOR == 2 * 8, "kernel data selector must match GDT slot 2");
_Static_assert(USER_DATA_SEGMENT == (4 * 8 | 3), "user data selector must match GDT slot 4");
_Static_assert(USER_CODE_SEGMENT == (5 * 8 | 3), "user code selector must match GDT slot 5");
_Static_assert(RORTHOX_TSS_SELECTOR == 6 * 8 && RORTHOX_TSS_SELECTOR / 8 + 2 == GDT_ENTRIES,
               "the TSS descriptor must take the last two GDT slots");

// A 64-bit TSS descriptor (Intel SDM Vol. 3A 8.2.3, Figure 8-4): the low quadword holds limit 15:0,
// base 23:0, type 9 (available 64-bit TSS) with S=0, DPL 0 and P, limit 19:16 (G=0: bytes) and
// base 31:24; the high quadword holds base 63:32, and its type bits 12:8 must be 0.
static void gdt_set_tss(uintptr_t base, uint32_t limit)
{
    uint64_t low = (limit & 0xffffULL) | (base & 0xffffffULL) << 16 | 0x89ULL << 40 |
                   (uint64_t)((limit >> 16) & 0xf) << 48 | (uint64_t)((base >> 24) & 0xff) << 56;
    gdt[RORTHOX_TSS_SELECTOR / 8] = low;
    gdt[RORTHOX_TSS_SELECTOR / 8 + 1] = (uint64_t)base >> 32;
}

void gdt_init(void)
{
    gdt_set_tss((uintptr_t)&tss, sizeof(tss) - 1);
    struct descriptor_pointer gdtr = {.limit = sizeof(gdt) - 1, .base = (uintptr_t)gdt};
    // lgdt changes only GDTR: the segment registers keep their hidden copies of the bootstrap
    // descriptors until they are loaded again. CS can only be loaded by a far transfer: lretq
    // pops RIP, then CS. Long mode ignores the data segments' bases and limits, but SS must hold a
    // valid selector for iretq to a ring 0 frame. LDTR still holds its reset cache (base 0, limit
    // 0xffff), which would let a TI=1 selector read descriptors from linear 0..0xffff: lldt with
    // a null selector leaves no LDT, so every later LDT reference is #GP (Intel SDM Vol. 2A LLDT).
    asm volatile("lgdt %[gdtr]\n\t"
                 "pushq %[code]\n\t"
                 "leaq 1f(%%rip), %%rax\n\t"
                 "pushq %%rax\n\t"
                 "lretq\n"
                 "1:\n\t"
                 "movl %[data], %%eax\n\t"
                 "movw %%ax, %%ds\n\t"
                 "movw %%ax, %%es\n\t"
                 "movw %%ax, %%fs\n\t"
                 "movw %%ax, %%gs\n\t"
                 "movw %%ax, %%ss\n\t"
                 "xorl %%eax, %%eax\n\t"
                 "lldt %%ax"
                 :
                 : [gdtr] "m"(gdtr), [code] "i"(KERNEL_CODE_SELECTOR), [data] "i"(KERNEL_DATA_SELECTOR)
                 : "rax", "memory");
}
