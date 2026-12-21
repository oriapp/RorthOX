/*
 * Heap test for scripts/tests/heap.sh (only copied into the test image).
 *
 * Asks for more memory than the kernel heap has free. The kernel must refuse, and a small
 * allocation must still work afterwards. The size comes from the script: argv[1] is the number
 * of blocks the heap had free while the shell was idle (read from the kernel's own heap table),
 * and the program, now running, has taken some of them. That many blocks is more than any free
 * run now, so the heap's search ends without a fit and the budget check is not what refuses it.
 *
 * Before the big request it leaves one free block between the used blocks and a "fence"
 * block, so the kernel's print syscall still finds a scratch block even if the big request
 * wrongly takes every block up to the end of the heap table.
 *
 * Every run ends with "heaptest: done"; the result is "heaptest: PASS" or "heaptest: FAIL ...".
 * The checks are also on the debug log as TAP lines (tap.h), which the script reads. Those take
 * no heap, so they don't change the layout this test needs.
 */
#include "rorthox.h"
#include "stdlib.h"
#include "string.h"
#include "stdio.h"
#include "tap.h"
#include "config.h"

#define BLOCK RORTHOX_HEAP_BLOCK_SIZE

// One print call per line: the shell runs alongside and may print between two calls.
static int fail(const char *line, const char *name)
{
    print(line);
    print("heaptest: done\n");
    tap_fail(name, "see the screen");
    tap_done();
    return 1;
}

// The block count in the argument, 0 if it isn't a number of 1 to 8 digits.
static unsigned int blocks_arg(int argc, char **argv)
{
    unsigned int n = 0;
    if (argc < 2 || !argv[1][0] || strlen(argv[1]) > 8)
    {
        return 0;
    }
    for (const char *s = argv[1]; *s; s++)
    {
        if (*s < '0' || *s > '9')
        {
            return 0;
        }
        n = n * 10 + (*s - '0');
    }
    return n;
}

int main(int argc, char **argv)
{
    unsigned int free_blocks = blocks_arg(argc, argv);
    if (!free_blocks)
    {
        print("heaptest: FAIL needs the free block count as its argument\n");
        print("heaptest: done\n");
        tap_fail("free block count argument", "usage: heaptest.elf <free heap blocks>");
        tap_done();
        return 1;
    }
    char *hole = malloc(BLOCK);
    char *fence = malloc(BLOCK);
    if (!hole || !fence || fence != hole + BLOCK)
    {
        // The heap layout is not what the test needs, so print without the kernel's
        // print syscall (it allocates): printf with a plain string writes one char at a time.
        printf("heaptest: FAIL setup allocations\nheaptest: done\n");
        tap_fail("setup allocations", "the heap layout is not what the test needs");
        tap_done();
        return 1;
    }
    free(hole);

    print("heaptest: requesting more than is free\n");
    void *big = malloc(free_blocks * BLOCK);
    if (big)
    {
        // Don't touch or free it: the kernel gave out blocks past the end of its heap table.
        return fail("heaptest: FAIL oversized request accepted\n", "oversized request refused");
    }
    print("heaptest: refused\n");
    tap_ok(true, "oversized request refused");

    // Two blocks don't fit in the hole, so this comes from the free run after the fence.
    volatile unsigned char *small = malloc(2 * BLOCK);
    if (!small)
    {
        return fail("heaptest: FAIL small allocation after refusal\n", "small allocation after the refusal");
    }
    // First fit: the first free run of two blocks starts right after the fence.
    if (small != (volatile unsigned char *)fence + BLOCK)
    {
        return fail("heaptest: FAIL small allocation not right after the fence\n", "small allocation right after the fence");
    }

    small[0] = 0x11;
    small[BLOCK - 1] = 0x22;
    small[BLOCK] = 0x33;
    small[2 * BLOCK - 1] = 0x44;
    if (small[0] != 0x11 || small[BLOCK - 1] != 0x22 || small[BLOCK] != 0x33 || small[2 * BLOCK - 1] != 0x44)
    {
        return fail("heaptest: FAIL small allocation readback\n", "small allocation readback");
    }

    free((void *)small);
    free(fence);
    print("heaptest: small allocation usable\n");
    tap_ok(true, "small allocation usable after the refusal");
    print("heaptest: PASS\n");
    print("heaptest: done\n");
    return tap_done();
}
