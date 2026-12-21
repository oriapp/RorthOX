/*
 * Fuzz target for the memory map readers (scripts/fuzz.sh, docs/development.md): the real
 * kernel/memory/memmap.c. An input is one byte, then the map: E820 entries of 24 bytes (a cut last
 * one is not read) when bit 0 of the byte is set, else a Multiboot 1 mmap of all the remaining
 * bytes. The map is the input buffer itself, so a read past it is a sanitizer report.
 *
 * Checked on top of what the sanitizers report (model_compare, scripts/tests/host/memmap-model.h):
 * the readers return and keep what an independent model reads, the sanitized map is sorted,
 * disjoint and merged, its usable regions are whole pages covered by usable input and clear of
 * every other input, and it equals the model's whenever the model holds the input.
 */
#include <stdint.h>
#include "host.h"
#include "memmap-model.h"

void abort(void) __attribute__((noreturn));

void klog(int level, const char *subsys, const char *fmt, ...)
{
}

int LLVMFuzzerTestOneInput(const unsigned char *data, unsigned long size)
{
    static struct memmap map;
    const char *broken;
    int res;

    if (size < 1 || size - 1 > MEMMAP_MULTIBOOT1_MAX_LENGTH)
    {
        return 0;
    }
    if (data[0] & 1)
    {
        broken = model_compare(data + 1, (uint32_t)((size - 1) / MEMMAP_E820_ENTRY_SIZE), 0, &map, &res);
    }
    else
    {
        broken = model_compare(data + 1, 0, (uint32_t)(size - 1), &map, &res);
    }
    if (broken)
    {
        printf("fuzz memmap: %s\n", broken);
        fflush(0);
        abort();
    }
    return 0;
}
