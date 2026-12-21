// The physical memory map the firmware reports, turned into sorted, disjoint regions.
// Portable: the boot code of each architecture feeds it (kernel/boot/bootmem.c on i686).
#include <stdint.h>
#include "memmap.h"
#include "status.h"
#include "include/kernel/klog.h"

// memmap_sanitize's copy of the map it rebuilds. Boot code only (one caller, IF=0); too big for
// the stack frame limit.
static struct memmap memmap_input;

// Firmware tables have no alignment promise (a Multiboot entry starts size + 4 bytes after the one
// before it), so every field is read a byte at a time, little-endian.
static uint32_t memmap_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t memmap_le64(const uint8_t *p)
{
    return (uint64_t)memmap_le32(p) | (uint64_t)memmap_le32(p + 4) << 32;
}

static uint64_t memmap_end(const struct memmap_region *region)
{
    return region->base + region->length;
}

int memmap_add(struct memmap *map, uint64_t base, uint64_t length, uint32_t type)
{
    struct memmap_region region;
    uint32_t i;

    if (length > UINT64_MAX - base)
    {
        length = UINT64_MAX - base;
    }
    if (length == 0)
    {
        return 0;
    }
    if (type < MEMMAP_USABLE || type > MEMMAP_BAD)
    {
        type = MEMMAP_RESERVED;
    }
    region.base = base;
    region.length = length;
    region.type = type;
    if (map->count < MEMMAP_MAX)
    {
        map->region[map->count++] = region;
        return 0;
    }
    if (type != MEMMAP_USABLE)
    {
        for (i = map->count; i > 0; i--)
        {
            if (map->region[i - 1].type == MEMMAP_USABLE)
            {
                map->region[i - 1] = region;
                break;
            }
        }
    }
    map->lost++;
    return -ENOMEM;
}

uint32_t memmap_from_e820(struct memmap *map, const void *raw, uint32_t count)
{
    const uint8_t *entry = raw;
    uint32_t skipped = 0;
    uint32_t any_valid = 0;
    uint32_t i;

    // base at 0, length at 8, type at 16, extended attributes at 20
    for (i = 0; i < count; i++)
    {
        any_valid |= memmap_le32(entry + i * MEMMAP_E820_ENTRY_SIZE + 20) & MEMMAP_E820_ATTR_VALID;
    }
    for (i = 0; i < count; i++, entry += MEMMAP_E820_ENTRY_SIZE)
    {
        if (any_valid && !(memmap_le32(entry + 20) & MEMMAP_E820_ATTR_VALID))
        {
            skipped++;
            continue;
        }
        memmap_add(map, memmap_le64(entry), memmap_le64(entry + 8), memmap_le32(entry + 16));
    }
    return skipped;
}

int memmap_from_multiboot1(struct memmap *map, const void *mmap, uint32_t length)
{
    const uint8_t *bytes = mmap;
    uint32_t offset = 0;
    uint32_t size;
    int res = 0;

    if (length > MEMMAP_MULTIBOOT1_MAX_LENGTH)
    {
        length = MEMMAP_MULTIBOOT1_MAX_LENGTH;
        res = -EINVARG;
    }
    // Each entry moves offset on by at least 24 bytes, and offset never passes length.
    while (length - offset >= 4 + 20)
    {
        size = memmap_le32(bytes + offset);
        if (size < 20 || size > length - offset - 4)
        {
            return -EINVARG;
        }
        memmap_add(map, memmap_le64(bytes + offset + 4), memmap_le64(bytes + offset + 12),
                   memmap_le32(bytes + offset + 20));
        offset += size + 4;
    }
    return offset == length ? res : -EINVARG;
}

// Appends [start, end) of that type to the map memmap_sanitize rebuilds, merged into the region
// before it when that one has the same type and ends at start. Counts it in *dropped when full.
static void memmap_emit(struct memmap *map, uint64_t start, uint64_t end, uint32_t type, uint32_t *dropped)
{
    struct memmap_region *last = map->count ? &map->region[map->count - 1] : 0;

    if (last && last->type == type && memmap_end(last) == start)
    {
        last->length += end - start;
    }
    else if (map->count < MEMMAP_MAX)
    {
        map->region[map->count].base = start;
        map->region[map->count].length = end - start;
        map->region[map->count].type = type;
        map->count++;
    }
    else
    {
        (*dropped)++;
    }
}

uint32_t memmap_sanitize(struct memmap *map)
{
    struct memmap *in = &memmap_input;
    uint32_t dropped = 0;
    uint32_t i, kept;
    uint64_t at = UINT64_MAX;
    uint64_t next, start, end;
    uint32_t type;
    int more = 0;

    in->count = map->count < MEMMAP_MAX ? map->count : MEMMAP_MAX;
    for (i = 0; i < in->count; i++)
    {
        in->region[i] = map->region[i];
        if (in->region[i].base <= at)
        {
            at = in->region[i].base;
            more = 1;
        }
    }
    map->count = 0;

    // Walk the edges (bases and ends) upwards; between two edges every byte has the same regions
    // over it, and the highest type among them is the type of the piece.
    while (more)
    {
        more = 0;
        next = UINT64_MAX;
        type = 0;
        for (i = 0; i < in->count; i++)
        {
            start = in->region[i].base;
            end = memmap_end(&in->region[i]);
            if (start > at && start <= next)
            {
                next = start;
                more = 1;
            }
            if (end > at && end <= next)
            {
                next = end;
                more = 1;
            }
            if (start <= at && at < end && in->region[i].type > type)
            {
                type = in->region[i].type;
            }
        }
        if (more && type)
        {
            memmap_emit(map, at, next, type, &dropped);
        }
        at = next;
    }

    // Usable memory only in whole pages; then close the gaps the empty ones leave.
    kept = 0;
    for (i = 0; i < map->count; i++)
    {
        struct memmap_region region = map->region[i];
        if (region.type == MEMMAP_USABLE)
        {
            end = memmap_end(&region) & ~(uint64_t)(MEMMAP_PAGE_SIZE - 1);
            if (region.base > UINT64_MAX - (MEMMAP_PAGE_SIZE - 1))
            {
                continue;
            }
            start = (region.base + MEMMAP_PAGE_SIZE - 1) & ~(uint64_t)(MEMMAP_PAGE_SIZE - 1);
            if (end <= start)
            {
                continue;
            }
            region.base = start;
            region.length = end - start;
        }
        map->region[kept++] = region;
    }
    map->count = kept;
    return dropped;
}

uint64_t memmap_usable_bytes(const struct memmap *map)
{
    uint64_t total = 0;
    uint32_t i;

    for (i = 0; i < map->count && i < MEMMAP_MAX; i++)
    {
        if (map->region[i].type == MEMMAP_USABLE)
        {
            total += map->region[i].length;
        }
    }
    return total;
}

// 16 hex digits and a NUL: the log's vsnprintf has no 64-bit or zero-padded %x.
static void memmap_hex(char *out, uint64_t value)
{
    int i;

    for (i = 15; i >= 0; i--)
    {
        out[i] = "0123456789abcdef"[value & 0xf];
        value >>= 4;
    }
    out[16] = 0;
}

static const char *memmap_type_name(uint32_t type)
{
    switch (type)
    {
    case MEMMAP_USABLE:
        return "usable";
    case MEMMAP_ACPI:
        return "ACPI data";
    case MEMMAP_NVS:
        return "ACPI NVS";
    case MEMMAP_BAD:
        return "bad";
    default:
        return "reserved";
    }
}

void memmap_log(const struct memmap *map)
{
    char first[17];
    char last[17];
    uint64_t kib = memmap_usable_bytes(map) >> 10;
    uint32_t i;

    for (i = 0; i < map->count && i < MEMMAP_MAX; i++)
    {
        memmap_hex(first, map->region[i].base);
        memmap_hex(last, memmap_end(&map->region[i]) - 1);
        klog_info("mem", "[0x%s-0x%s] %s", first, last, memmap_type_name(map->region[i].type));
    }
    // Tests read this line (scripts/tests/memory-map.sh).
    klog_info("mem", "usable %u KiB", kib > UINT32_MAX ? (unsigned int)UINT32_MAX : (unsigned int)kib);
}
