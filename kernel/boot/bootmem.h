#ifndef _KERNEL_BOOT_BOOTMEM_H
#define _KERNEL_BOOT_BOOTMEM_H

#include "memory/memmap.h"

#ifdef __cplusplus
extern "C"
{
#endif

// The firmware's memory map, sanitized (memmap_sanitize), set by boot_memmap_init.
extern struct memmap boot_memmap;

// Copies the firmware's memory map into boot_memmap, sanitizes and logs it: from the Multiboot
// information (flags bit 6) when the kernel came in through multiboot_entry, else from the block
// the boot sector filled at RORTHOX_BOOT_MEMORY_MAP_ADDRESS. Panics when there is no usable
// memory in it. Call once with IF=0 and paging off, after boot_args_init (the log level) and
// before kheap_init: QEMU's Multiboot mmap lies in the heap's block table.
void boot_memmap_init(void);

#ifdef __cplusplus
}
#endif

#endif // !_KERNEL_BOOT_BOOTMEM_H
