#ifndef ARCH_X86_64_CPU_H
#define ARCH_X86_64_CPU_H

#include <stddef.h>
#include <stdint.h>

// The long mode descriptor tables: gdt.c, tss.c and idt.c, loaded once by arch_cpu_init.

// Interrupt stack table slots (Intel SDM Vol. 3A 6.14.5): a gate with IST n makes the CPU load
// RSP from the TSS's ist[n - 1] on every entry, whatever was running. #DF must, because it often
// comes from a stack that is gone (an overflow into the page under it); NMI and #MC can come
// between any two instructions. A gate with IST 0 keeps the old stack in ring 0.
#define IST_DOUBLE_FAULT 1
#define IST_NMI 2
#define IST_MACHINE_CHECK 3
#define IST_STACKS 3
#define IST_STACK_SIZE 16384

// The 64-bit TSS (Intel SDM Vol. 3A 8.7, Figure 8-11). Only the stacks are used: rsp[0] for an
// entry from ring 3, ist[0..6] for IST 1 to 7. Packed: rsp[0] sits at offset 4.
struct tss64
{
    uint32_t reserved0;
    uint64_t rsp[3];
    uint64_t reserved1;
    uint64_t ist[7];
    uint64_t reserved2;
    uint16_t reserved3;
    uint16_t iomap_base; // offset of the I/O permission bitmap from the start of the TSS
} __attribute__((packed));

_Static_assert(sizeof(struct tss64) == 104, "the 64-bit TSS is 104 bytes");
_Static_assert(offsetof(struct tss64, rsp) == 4, "TSS rsp0 at offset 4");
_Static_assert(offsetof(struct tss64, ist) == 36, "TSS ist1 at offset 0x24");
_Static_assert(offsetof(struct tss64, iomap_base) == 102, "TSS I/O map base at offset 0x66");

extern struct tss64 tss;

// The operand of lgdt and lidt in long mode: a 16-bit limit and a 64-bit base.
struct descriptor_pointer
{
    uint16_t limit;
    uint64_t base;
} __attribute__((packed));

_Static_assert(sizeof(struct descriptor_pointer) == 10, "the GDTR/IDTR operand is 10 bytes in long mode");

// Loads the kernel's GDT (with the TSS descriptor), reloads CS, DS-GS and SS and loads a null LDT.
void gdt_init(void);
// Fills the TSS (rsp0, the IST stacks, no I/O bitmap) and loads TR. After gdt_init.
void tss_init(void);
// Fills the 256 gates and loads IDTR. After tss_init: the IST gates need its stacks.
void idt_init(void);
// The IST slot (1 to IST_STACKS) whose stack holds [addr, addr + len), or 0.
int ist_stack_of(uintptr_t addr, size_t len);
// The page under IST stack i + 1 (i = 0 .. IST_STACKS - 1), which paging.c never maps.
uintptr_t ist_guard(int i);

struct memmap;

// The kernel's own page tables (paging.c), built once from arch_mm_init and loaded into CR3 in
// place of the bootstrap tables of boot32.asm. Panics when a page the kernel runs on would be
// missing from them.
void paging_init(const struct memmap *map);
// 1 when page table entries use the NX bit (EFER.NXE is set), else 0.
int paging_nx_in_use(void);
// Turns on SMEP, SMAP and UMIP where CPUID reports them. After paging_init.
void cpu_protections_init(void);

// cpu_features_in_use: the protections the kernel turned on.
#define CPU_FEATURE_NX 0x1
#define CPU_FEATURE_SMEP 0x2
#define CPU_FEATURE_SMAP 0x4
#define CPU_FEATURE_UMIP 0x8
uint32_t cpu_features_in_use(void);

// Walks the live page tables and panics when a kernel page breaks W^X or another rule of
// paging.c (CONFIG_DEBUG_WX, wx_check.c). After cpu_protections_init.
void wx_check(void);

#endif // !ARCH_X86_64_CPU_H
