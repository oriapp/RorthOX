#include "heap_snapshot.h"
#include "memory.h"
#include "stdlib.h"

// Page-aligned in .bss: the program's own memory, so taking a copy changes nothing in the heap.
static unsigned char heap_copy[HEAP_SNAPSHOT_BLOCKS] __attribute__((aligned(4096)));
static volatile unsigned int heap_ack;
static unsigned int heap_sequence;

// The debugger breaks here. It must stay a real call with these arguments on the stack.
__attribute__((noinline, noipa)) void heap_snapshot_wait(unsigned char *buffer, volatile unsigned int *ack,
    unsigned int sequence, unsigned int size, void *wrapper)
{
    __asm__ volatile("" ::: "memory");
}

__attribute__((noinline, noipa)) void heap_snapshot_end(unsigned int requests)
{
    __asm__ volatile("" ::: "memory");
}

int heap_snapshot_before(void *wrapper)
{
    // Not a valid table entry pattern for "free": a copy the debugger didn't write shows no free block.
    memset(heap_copy, 0xee, sizeof(heap_copy));
    heap_ack = 0;
    heap_sequence++;
    heap_snapshot_wait(heap_copy, &heap_ack, heap_sequence, sizeof(heap_copy), wrapper);
    return heap_ack == heap_sequence ? 0 : -1;
}

int heap_snapshot(void)
{
    return heap_snapshot_before(0);
}

void heap_snapshot_done(void)
{
    heap_snapshot_end(heap_sequence);
}

int heap_snapshot_free(void)
{
    int n = 0;
    for (int i = 0; i < HEAP_SNAPSHOT_BLOCKS; i++)
    {
        if (heap_copy[i] == 0)
        {
            n++;
        }
    }
    return n;
}

int heap_snapshot_next_run(int *start)
{
    int i = *start;
    while (i < HEAP_SNAPSHOT_BLOCKS && heap_copy[i] != 0)
    {
        i++;
    }
    int j = i;
    while (j < HEAP_SNAPSHOT_BLOCKS && heap_copy[j] == 0)
    {
        j++;
    }
    *start = i;
    return j - i;
}

// The kernel copies a 4 KiB page table for a program the first time the program maps memory in
// that 4 MiB region, and keeps the copy until the program ends. Plug every free run once, then free
// the plugs up to the biggest one: afterwards a malloc in the free runs takes exactly its own blocks,
// so a setup can count them. The tables land after the biggest plug, and the bits of runs past them
// stay plugged, so the biggest run is the last one.
int heap_snapshot_own_tables(void)
{
    void *plugs[64];
    int sizes[64];
    int count = 0;
    int biggest = 0;
    int res = 0;
    int from = 0;
    while (count < (int)(sizeof(plugs) / sizeof(plugs[0])))
    {
        int start = from;
        if (heap_snapshot() < 0)
        {
            res = -1;
            break;
        }
        int length = heap_snapshot_next_run(&start);
        if (!length)
        {
            break;
        }
        // Leave room for the tables the plug may need, one per 4 MiB region it spans.
        int spare = length / (4 * 1024 * 1024 / RORTHOX_HEAP_BLOCK_SIZE) + 2;
        int size = length > spare ? length - spare : length;
        void *plug = malloc(size * RORTHOX_HEAP_BLOCK_SIZE);
        if (!plug)
        {
            // Too small for its own table: leave this run and look at the next.
            from = start + length;
            continue;
        }
        if (!count || size > sizes[biggest])
        {
            biggest = count;
        }
        sizes[count] = size;
        plugs[count++] = plug;
        from = 0;
    }
    for (int i = 0; i < count; i++)
    {
        if ((char *)plugs[i] <= (char *)plugs[biggest])
        {
            free(plugs[i]);
        }
    }
    return res;
}
