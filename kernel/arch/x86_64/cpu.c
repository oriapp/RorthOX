#include "arch/arch.h"
#include "include/kernel/klog.h"
#include "include/kernel/kconfig.h"
#include "boot/args.h"
#include "io/io.h"
#include "cpu.h"

// The 8259A data ports: once ICW1-4 are done, a write there is OCW1, the interrupt mask.
#define PIC_MASTER_DATA 0x21
#define PIC_SLAVE_DATA 0xA1

// CPUID leaf 7, subleaf 0 (Intel SDM Vol. 2A, CPUID, Table 3-8) and the CR4 bits they allow
// (Vol. 3A 2.5). Setting a CR4 bit the CPU lacks is a #GP.
#define CPUID_7_EBX_SMEP (1u << 7)
#define CPUID_7_EBX_SMAP (1u << 20)
#define CPUID_7_ECX_UMIP (1u << 2)
#define CR4_UMIP (1UL << 11)
#define CR4_SMEP (1UL << 20)
#define CR4_SMAP (1UL << 21)

static uint32_t features_in_use;

void arch_cpu_init(void)
{
    // The bootstrap GDT (boot32.asm) is at its physical address, which the kernel's own page
    // tables won't map: the kernel's GDT, TSS and IDT are in .data and .bss in the kernel window.
    gdt_init();
    tss_init();
    idt_init(); // a fault from here on reaches the panic report
    // The BIOS leaves the master PIC on vectors 0x08-0x0f, the exception vectors (#DF, #GP, ...).
    // Until the PICs are remapped, mask every line (OCW1, all bits set), so no IRQ can arrive on
    // an exception stub even if IF gets set.
    outb(PIC_MASTER_DATA, 0xff);
    outb(PIC_SLAVE_DATA, 0xff);
}

int arch_boot_continue(void)
{
    // boot32.asm only gets here in long mode. Tasks come later.
    klog_info("cpu", "long mode");
    return 0;
}

static void cpuid(uint32_t leaf, uint32_t subleaf, uint32_t *eax, uint32_t *ebx, uint32_t *ecx, uint32_t *edx)
{
    asm volatile("cpuid" : "=a"(*eax), "=b"(*ebx), "=c"(*ecx), "=d"(*edx) : "a"(leaf), "c"(subleaf));
}

// SMEP: no ring-0 fetch from a user page. SMAP: no ring-0 data access to a user page (the kernel
// reaches program memory through the direct map, so it never needs stac). UMIP: no sgdt, sidt,
// sldt, smsw or str in ring 3. Each only where CPUID has it; leaf 7 only when leaf 0 says it
// exists. Every interrupt stub clears RFLAGS.AC (idt.asm), so SMAP can't be turned off from ring 3.
void cpu_protections_init(void)
{
    uint32_t eax, ebx, ecx, edx;
    uint64_t cr4;
    features_in_use = paging_nx_in_use() ? CPU_FEATURE_NX : 0;
    cpuid(0, 0, &eax, &ebx, &ecx, &edx);
    if (eax >= 7)
    {
        cpuid(7, 0, &eax, &ebx, &ecx, &edx);
        features_in_use |= (ebx & CPUID_7_EBX_SMEP) ? CPU_FEATURE_SMEP : 0;
        features_in_use |= (ebx & CPUID_7_EBX_SMAP) ? CPU_FEATURE_SMAP : 0;
        features_in_use |= (ecx & CPUID_7_ECX_UMIP) ? CPU_FEATURE_UMIP : 0;
    }
    asm volatile("mov %%cr4, %0" : "=r"(cr4));
    cr4 |= (features_in_use & CPU_FEATURE_SMEP) ? CR4_SMEP : 0;
    cr4 |= (features_in_use & CPU_FEATURE_SMAP) ? CR4_SMAP : 0;
    cr4 |= (features_in_use & CPU_FEATURE_UMIP) ? CR4_UMIP : 0;
    asm volatile("mov %0, %%cr4" : : "r"(cr4) : "memory");
    klog_info("cpu", "protections:%s%s%s%s%s", features_in_use ? "" : " none",
              (features_in_use & CPU_FEATURE_NX) ? " nx" : "", (features_in_use & CPU_FEATURE_SMEP) ? " smep" : "",
              (features_in_use & CPU_FEATURE_SMAP) ? " smap" : "", (features_in_use & CPU_FEATURE_UMIP) ? " umip" : "");
}

uint32_t cpu_features_in_use(void)
{
    return features_in_use;
}

void arch_mm_init(const struct memmap *map)
{
    paging_init(map);
    cpu_protections_init();
#if IS_ENABLED(CONFIG_DEBUG_WX)
    wx_check();
#endif
}

#if IS_ENABLED(CONFIG_TEST_HOOKS)
void arch_test_fault(int kind)
{
    if (kind == BOOT_FAULT_UD)
    {
        asm volatile("ud2");
    }
    if (kind == BOOT_FAULT_DF)
    {
        // Pushes until RSP reaches the page under the boot stack, which the kernel's page tables
        // leave out (paging.c). The #PF can't push its frame there either, so the CPU raises #DF
        // (Intel SDM Vol. 3A 6.15, Table 6-5), which runs on IST1.
        asm volatile("1: pushq %%rax\n\t"
                     "jmp 1b"
                     :
                     :
                     : "memory");
        __builtin_unreachable();
    }
    if (kind == BOOT_FAULT_TEXT)
    {
        // A ring-0 write to the kernel's code, which paging.c maps read-only: with CR0.WP set
        // (boot32.asm) that is a #PF with error code 0x3, present and write (Intel SDM Vol. 3A
        // 4.6.1, 4.7).
        *(volatile uint8_t *)(uintptr_t)arch_test_fault = 0xcc;
    }
}
#endif
