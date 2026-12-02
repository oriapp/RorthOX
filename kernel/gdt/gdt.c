#include "gdt.h"
// #include "kernel.h"
#include "include/kernel/sys.h"
#include "config.h"
#include "memory/memory.h"
#include "task/tss.h"

// The GDT the CPU uses after gdt_init. It stays writable and non-static: ltr sets the busy bit of the TSS
// descriptor and segment loads set accessed bits in it, and the debug tests find it by name.
struct gdt gdt_real[RORTHOX_TOTAL_GDT_SEGMENTS];
struct gdt_structured gdt_structured[RORTHOX_TOTAL_GDT_SEGMENTS] = {
    {.base = 0x00, .limit = 0x00, .type = 0x00},                    // NULL Segment
    {.base = 0x00, .limit = 0xffffffff, .type = 0x9A},              // Kernel Code Segment
    {.base = 0x00, .limit = 0xffffffff, .type = 0x92},              // Kernel Data Segment
    {.base = 0x00, .limit = 0xffffffff, .type = 0xF8},              // User Code Segment
    {.base = 0x00, .limit = 0xffffffff, .type = 0xF2},              // User Data Segment
    {.base = 0x00, .limit = sizeof(tss) - 1, .type = 0x89},         // TSS Segment (DPL 0: only the CPU uses it), base set by gdt_init
};

_Static_assert(KERNEL_CODE_SELECTOR == 1 * 8, "kernel code selector must match GDT slot 1");
_Static_assert(KERNEL_DATA_SELECTOR == 2 * 8, "kernel data selector must match GDT slot 2");
_Static_assert(USER_CODE_SEGMENT == (3 * 8 | 3), "user code selector must match GDT slot 3");
_Static_assert(USER_DATA_SEGMENT == (4 * 8 | 3), "user data selector must match GDT slot 4");
_Static_assert(RORTHOX_TSS_SELECTOR == 5 * 8, "TSS selector must match GDT slot 5");

void encodeGdtEntry(uint8_t *targer, struct gdt_structured source)
{
    if ((source.limit > 65536) && (source.limit & 0xFFF) != 0xFFF)
    {
        PANIC("encodeGdtEntry: Invalid argument\n", __FILE__, __LINE__);
    }

    targer[6] = 0x40;
    if (source.limit > 65536)
    {
        source.limit = source.limit >> 12;
        targer[6] = 0xC0;
    }
    
    // Encodes the limit
    targer[0] = source.limit & 0xFF;
    targer[1] = (source.limit >> 8) & 0xFF;
    targer[6] |= (source.limit >> 16) & 0x0F;

    // Encode the base
    targer[2] = source.base & 0xFF;
    targer[3] = (source.base >> 8) & 0xFF;
    targer[4] = (source.base >> 16) & 0xFF;
    targer[7] = (source.base >> 24) & 0xFF;

    // Set the type
    targer[5] = source.type;

    // A 32-bit TSS (system descriptor, type 9) has no D/B flag: bit 54 is reserved and must be 0
    if ((source.type & 0x1F) == 0x09)
    {
        targer[6] &= ~0x40;
    }

}

// Converts gdt structured into gdt real
void gdt_structured_to_gdt(struct gdt *gdt, struct gdt_structured *structured_gdt, int total_entires)
{
    for (int i = 0; i < total_entires; i++)
    {
        encodeGdtEntry((uint8_t*) &gdt[i], structured_gdt[i]);
    }
}

// Encodes the kernel GDT (with the TSS slot) and loads it. lgdt only changes GDTR: CS, DS and SS keep the
// selectors the boot code loaded, which is why boot.asm and kernel.asm assert the same slot layout.
// Once, from kernel_main: encoding it again after tss_init would clear the busy bit of the loaded TSS.
void gdt_init(void)
{
    memset(gdt_real, 0x00, sizeof(gdt_real));
    // The TSS address is filled in here, not in the table: it is a link-time constant only on a 32-bit target
    gdt_structured[RORTHOX_TSS_SELECTOR / 8].base = (uint32_t)&tss;
    gdt_structured_to_gdt(gdt_real, gdt_structured, RORTHOX_TOTAL_GDT_SEGMENTS);
    gdt_load(gdt_real, sizeof(gdt_real) - 1);
}
