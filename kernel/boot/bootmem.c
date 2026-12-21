// The firmware's memory map on the i686 boot paths: the Multiboot 1 mmap (GRUB, QEMU -kernel) or
// the E820 entries the boot sector read (kernel/arch/x86/boot/boot.asm).
#include <stdint.h>
#include "boot/args.h"
#include "boot/bootmem.h"
#include "config.h"
#include "kernel.h"
#include "include/kernel/klog.h"

// Multiboot 1 information (spec 0.6.96, 3.3): flags bit 6 says mmap_length (offset 44) and
// mmap_addr (offset 48) are valid. The spec gives a map only "if one exists".
#define MULTIBOOT_INFO_MMAP (1u << 6)
#define MULTIBOOT_INFO_MMAP_LENGTH_FIELD 11
#define MULTIBOOT_INFO_MMAP_ADDR_FIELD 12
#define MULTIBOOT_INFO_MMAP_BYTES ((MULTIBOOT_INFO_MMAP_ADDR_FIELD + 1) * 4)

// The boot sector's block: dword signature, dword count, then the 24-byte E820 entries.
#define BOOT_MEMORY_MAP_SIGNATURE 0x30323845u // the bytes "E820", as boot.asm stores them
#define BOOT_MEMORY_MAP_HEADER_WORDS 2

_Static_assert(RORTHOX_BOOT_MEMORY_MAP_ENTRIES <= MEMMAP_MAX, "the boot sector reads more E820 entries than a map holds");

struct memmap boot_memmap;

// 1 when [addr, addr + length) meets the kernel or its boot stack. The loader keeps its data clear
// of the image and .bss only (Multiboot 1, 3.3), and the boot stack above them is in use since
// multiboot_entry, so data there may already be overwritten.
static int boot_memmap_under_kernel(uint32_t addr, uint32_t length)
{
    return addr < RORTHOX_KERNEL_BOOT_STACK_TOP && (uint64_t)addr + length > RORTHOX_KERNEL_LOAD_ADDRESS;
}

// The Multiboot loader's map. The boot sector's block is never read on this path: the boot
// sector didn't run, so whatever lies there is stale.
static void boot_memmap_multiboot(uint32_t info)
{
    const uint32_t *mbi = (const uint32_t *)(uintptr_t)info;
    uint32_t length, addr;

    if (info > UINT32_MAX - (MULTIBOOT_INFO_MMAP_BYTES - 1) || boot_memmap_under_kernel(info, MULTIBOOT_INFO_MMAP_BYTES))
    {
        klog_err("mem", "the Multiboot information at 0x%x passes 4 GiB or lies under the kernel", (unsigned int)info);
        return;
    }
    if (!(mbi[MULTIBOOT_INFO_FLAGS] & MULTIBOOT_INFO_MMAP))
    {
        klog_err("mem", "the Multiboot loader gave no memory map (flags bit 6 clear)");
        return;
    }
    length = mbi[MULTIBOOT_INFO_MMAP_LENGTH_FIELD];
    addr = mbi[MULTIBOOT_INFO_MMAP_ADDR_FIELD];
    if (length > MEMMAP_MULTIBOOT1_MAX_LENGTH)
    {
        klog_warn("mem", "the Multiboot memory map is %u bytes: only the first %u are read", (unsigned int)length,
                  (unsigned int)MEMMAP_MULTIBOOT1_MAX_LENGTH);
        length = MEMMAP_MULTIBOOT1_MAX_LENGTH;
    }
    if (addr == 0 || addr > UINT32_MAX - length || boot_memmap_under_kernel(addr, length))
    {
        klog_err("mem", "the Multiboot memory map at 0x%x (%u bytes) is at 0, passes 4 GiB or lies under the kernel",
                 (unsigned int)addr, (unsigned int)length);
        return;
    }
    if (memmap_from_multiboot1(&boot_memmap, (const void *)(uintptr_t)addr, length) < 0)
    {
        klog_warn("mem", "the Multiboot memory map is malformed: read up to the first bad entry");
    }
}

static void boot_memmap_e820(void)
{
    const uint32_t *block = (const uint32_t *)(uintptr_t)RORTHOX_BOOT_MEMORY_MAP_ADDRESS;
    uint32_t count, skipped;

    if (block[0] != BOOT_MEMORY_MAP_SIGNATURE)
    {
        klog_err("mem", "no E820 block from the boot sector");
        return;
    }
    count = block[1];
    if (count > RORTHOX_BOOT_MEMORY_MAP_ENTRIES)
    {
        klog_warn("mem", "E820 count %u cut to %u", (unsigned int)count, (unsigned int)RORTHOX_BOOT_MEMORY_MAP_ENTRIES);
        count = RORTHOX_BOOT_MEMORY_MAP_ENTRIES;
    }
    else if (count == RORTHOX_BOOT_MEMORY_MAP_ENTRIES)
    {
        // The boot sector stops at a full block, so a longer map looks like a whole one.
        klog_warn("mem", "the E820 map fills all %u slots: it may be cut", (unsigned int)count);
    }
    skipped = memmap_from_e820(&boot_memmap, block + BOOT_MEMORY_MAP_HEADER_WORDS, count);
    if (skipped)
    {
        klog_warn("mem", "%u E820 entries left out: ACPI attribute bit 0 clear", (unsigned int)skipped);
    }
}

void boot_memmap_init(void)
{
    uint32_t dropped;

    boot_memmap.count = 0;
    boot_memmap.lost = 0;
    if (multiboot_info_addr != 0)
    {
        boot_memmap_multiboot(multiboot_info_addr);
    }
    else
    {
        boot_memmap_e820();
    }
    if (boot_memmap.lost)
    {
        klog_warn("mem", "%u entries past the first %u left out or replaced", (unsigned int)boot_memmap.lost,
                  (unsigned int)MEMMAP_MAX);
    }
    dropped = memmap_sanitize(&boot_memmap);
    if (dropped)
    {
        klog_warn("mem", "%u regions past the first %u left out", (unsigned int)dropped, (unsigned int)MEMMAP_MAX);
    }
    memmap_log(&boot_memmap);
    if (memmap_usable_bytes(&boot_memmap) == 0)
    {
        panic("no usable memory in the firmware's map");
    }
}
