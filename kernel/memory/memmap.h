#ifndef _KERNEL_MEMORY_MEMMAP_H
#define _KERNEL_MEMORY_MEMMAP_H

#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

// The physical memory map the firmware reports (BIOS INT 15h E820 through the boot sector, or the
// Multiboot 1 mmap), read once at boot. Portable: no allocation, no I/O, no logging but memmap_log.

// Regions a map holds, before and after memmap_sanitize.
#define MEMMAP_MAX 128

// Region types: the E820 address range types (ACPI 6.5 chapter 15), which Multiboot 1 uses too. Any other
// value is kept as MEMMAP_RESERVED. Where regions overlap, the higher type wins, so usable
// memory never wins over anything else.
#define MEMMAP_USABLE 1
#define MEMMAP_RESERVED 2
#define MEMMAP_ACPI 3 // ACPI tables, usable once read
#define MEMMAP_NVS 4  // ACPI non-volatile storage
#define MEMMAP_BAD 5  // memory that failed a test
#define MEMMAP_PAGE_SIZE 4096

// One E820 entry as the BIOS writes it (24 bytes with the ACPI 3.0 extended attributes).
#define MEMMAP_E820_ENTRY_SIZE 24
// Bit 0 of the extended attributes: clear means "ignore this entry" (ACPI 3.0; ACPI 4.0 and later
// make it reserved, must be 1).
#define MEMMAP_E820_ATTR_VALID 1u
// The most bytes of a Multiboot 1 mmap read: a bad length can't make the parser walk off far.
#define MEMMAP_MULTIBOOT1_MAX_LENGTH 65536

// [base, base + length), never empty and never past 2^64 - 1.
struct memmap_region
{
    uint64_t base;
    uint64_t length;
    uint32_t type;
};

struct memmap
{
    uint32_t count;
    uint32_t lost; // regions memmap_add left out or replaced because the map was full
    struct memmap_region region[MEMMAP_MAX];
};

// Adds [base, base + length) of that type. Length 0 is ignored; a range past 2^64 - 1 ends there.
// When the map is full, a type other than usable takes the place of the last usable region
// (losing usable memory is safe, losing a hole is not). Returns 0, or -ENOMEM when a region was
// left out or replaced; it then counts one in map->lost.
int memmap_add(struct memmap *map, uint64_t base, uint64_t length, uint32_t type);

// Adds count E820 entries of MEMMAP_E820_ENTRY_SIZE bytes from raw, any alignment. Entries
// with attribute bit 0 clear are left out, unless every entry has it clear: some BIOSes report 0
// there for all ranges, and then the bit is ignored. Returns how many entries were left out for it.
uint32_t memmap_from_e820(struct memmap *map, const void *raw, uint32_t count);

// Adds the entries of a Multiboot 1 mmap (spec 0.6.96, 3.3: dword size, qword base, qword length,
// dword type; the next entry starts size + 4 bytes on). Reads at most length bytes, never more
// than MEMMAP_MULTIBOOT1_MAX_LENGTH; stops at an entry with size < 20 or one that doesn't fit.
// Returns 0, or -EINVARG when the mmap ended early (bad size, last entry cut, length too large).
int memmap_from_multiboot1(struct memmap *map, const void *mmap, uint32_t length);

// Makes the map sorted by base and disjoint: where regions overlap the higher type wins, touching
// regions of one type merge, usable regions are cut inward to whole pages and empty ones go.
// Regions past MEMMAP_MAX after the merge are dropped. Returns how many were dropped.
uint32_t memmap_sanitize(struct memmap *map);

// The bytes in usable regions.
uint64_t memmap_usable_bytes(const struct memmap *map);

// One kernel log line per region, then "mem: usable <n> KiB".
void memmap_log(const struct memmap *map);

#ifdef __cplusplus
}
#endif

#endif // !_KERNEL_MEMORY_MEMMAP_H
