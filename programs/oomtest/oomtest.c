/*
 * Out-of-memory test for scripts/tests/heap-oom.sh and the tests that run their cases through it
 * (open-oom.sh, elf-unwind.sh, argument-oom.sh). Only copied into the test images.
 *
 * Leaves an exact number of free kernel heap blocks (one free run), then asks the kernel to start
 * blank.elf (syscall 7). Loading blank.elf allocates, in this order (in 4 KiB blocks, E = blocks
 * of the whole blank.elf file, D = blocks of its segment memory):
 *
 *   command node 1 (user malloc before the syscall), bounded snapshot SNAPSHOT_BLOCKS,
 *   process 3, ELF object 1, parsed path 3
 *   (root 1, name 1, path part 1; freed when fopen returns), file descriptors 4 (FAT descriptor 1,
 *   FAT item 1, copy of the directory entry 1, file descriptor 1; freed again by fclose),
 *   ELF file E, segment memory D (the pointer array, then one zeroed allocation per loaded
 *   segment, in program header order), stack 4, task 1, page directory 1, 1024 page tables,
 *   paging chunk 1.
 *
 * The ELF file doesn't fit in the 3-block hole the parsed path leaves (E >= 4), so it goes after
 * the file descriptors. Of the segment memory, H blocks fit in that hole and D - H go after the
 * ELF file. fclose then joins what is left of the hole with the descriptors' 4 blocks (7 - H
 * blocks): the stack and the task fill them, then the page directory and the first page table
 * while there is room. The other page tables and the paging chunk come after. With H <= 2 (for
 * blank.elf the array and its 1-block data segment go into the hole, the 3-block code segment
 * after the file) no block of the run stays free, so the second page table is the first
 * allocation past 12 + E + D blocks. The test script works out E, D and H from the program
 * headers of blank.elf (scripts/tests/lib/elfblocks.py) and stops if H > 2.
 *
 * The bounded command snapshot stays allocated throughout loading; add its derived block
 * cost to every budget, including the open/ELF/paging cases. It is freed before return.
 *
 * So the number of free blocks picks which allocation is the first to fail. The kernel must
 * return an error instead of crashing, and must give back everything the failed load allocated:
 * the test counts the free blocks again right after the syscall. Only the command node (the
 * caller's) is expected to stay taken. The "open..." cases (5 to 11 free blocks) make one
 * allocation of the file open fail, so the syscall returns -EIO. The task, page directory and
 * first page table can't be picked this way any more (they fit in the hole); the host check in
 * scripts/tests/load-unwind.sh covers them.
 *
 * The "arg..." cases (scripts/tests/argument-oom.sh) run "blank.elf arg-one arg-two" from a command
 * list built before the heap gets full, so the syscall makes no user allocation. They leave
 * room for the whole new process but not for its arguments (argv 1, then 1 per argument
 * string), so copying the arguments fails. The new process must never start, nothing may stay
 * taken, and the keyboard must stay with oomtest: after the results it prints "press a key" and
 * waits for one more key.
 *
 * The heap table is kernel memory, so the free blocks are counted in copies of it that the test
 * script's debugger writes into this program (../heapsnapshot/heap_snapshot.h): a fresh copy for
 * every step of the setup, one before the syscall and one after it. The copy before the syscall is
 * taken after the command node is allocated (the run cases make it the way rorthox_system_run()
 * does, then call rorthox_system()); the debugger stops at rorthox_system and requires the heap
 * table to be that copy, so nothing allocates between the last count and the syscall.
 *
 * Usage: oomtest.elf <case> <size of blank.elf in bytes> <D>. The program prints
 * "oomtest <case>: ready" and waits for a key, so the test script can make sure the shell is idle
 * and the debugger runs first. While the heap is nearly full nothing else must allocate, so the
 * only line printed then is "armed" (print copies its text on the kernel stack). After "armed" it
 * waits for a second key before the syscall. Every run ends with "oomtest <case>: done"; the
 * result is "oomtest <case>: PASS" or "oomtest <case>: FAIL ..." lines.
 *
 * The results are also on the debug log (tap.h), which the script reads: "# ready oomtest" before
 * each wait for a key (the script counts them: ready, armed, and for the "arg..." cases the
 * press), notes with the free blocks, and TAP results for the syscall's result and the blocks kept.
 * None of those take kernel heap, so they are safe while the heap is nearly full.
 */
#include "rorthox.h"
#include "stdlib.h"
#include "string.h"
#include "memory.h"
#include "config.h"
#include "status.h"
#include "tap.h"
#include "../heapsnapshot/heap_snapshot.h"

#define BLOCK RORTHOX_HEAP_BLOCK_SIZE
#define MAX_PLUGS 64
#define SNAPSHOT_BLOCKS ((RORTHOX_MAX_COMMAND_ARGUMENTS * sizeof(struct command_argument) + BLOCK - 1) / BLOCK)

// say() leaves out a number that is NONE
#define NONE -1000000

// The block counts at the top only hold for this geometry.
_Static_assert(RORTHOX_HEAP_BLOCK_SIZE == 4096, "oomtest counts 4 KiB heap blocks");
_Static_assert(USER_PROGRAM_STACK_SIZE == 4 * RORTHOX_HEAP_BLOCK_SIZE, "oomtest expects a four-block user stack");
_Static_assert(sizeof(struct command_argument) <= RORTHOX_HEAP_BLOCK_SIZE, "oomtest expects one-block command nodes");

struct oom_case
{
    const char *name;
    // Free blocks before the syscall: free_base + free_per_e * E + free_per_d * D
    int free_base;
    int free_per_e;
    int free_per_d;
    int result;
    // Blocks still taken after the syscall returns: kept_base + kept_per_e * E
    int kept_base;
    int kept_per_e;
    // 1: run "blank.elf arg-one arg-two" from a command list made before the setup
    int arguments;
};

// The command list for the "arg..." cases. NULL if malloc fails.
static struct command_argument *make_command(void)
{
    const char *words[] = { "blank.elf", "arg-one", "arg-two" };
    struct command_argument *next = 0;
    for (int i = 2; i >= 0; i--)
    {
        struct command_argument *node = malloc(sizeof(struct command_argument));
        if (!node)
        {
            return 0;
        }
        memset(node, 0, sizeof(*node));
        strncpy(node->argument, words[i], sizeof(node->argument));
        node->next = next;
        next = node;
    }
    return next;
}

// One line per print call: the shell runs alongside and may print between two calls.
static void say(const char *name, const char *text, int a, int b)
{
    char line[100];
    strcpy(line, "oomtest ");
    strncpy(line + strlen(line), name, 16);
    strcpy(line + strlen(line), ": ");
    strncpy(line + strlen(line), text, 40);
    if (a != NONE)
    {
        strcpy(line + strlen(line), itoa(a));
    }
    if (b != NONE)
    {
        strcpy(line + strlen(line), " expected ");
        strcpy(line + strlen(line), itoa(b));
    }
    strcpy(line + strlen(line), "\n");
    print(line);
}

static int number(const char *s)
{
    int n = 0;
    if (!*s)
    {
        return -1;
    }
    for (; *s; s++)
    {
        if (*s < '0' || *s > '9' || n > 10000000)
        {
            return -1;
        }
        n = n * 10 + (*s - '0');
    }
    return n;
}

int main(int argc, char **argv)
{
    // The order the test script runs them in: the later page table first.
    const struct oom_case cases[] = {
        { "table",     100,  0, 0, -EIO,     1, 0, 0 },
        { "second",     12,  1, 1, -EIO,     1, 0, 0 },  // the second page table
        { "wrapper",  1035,  1, 1, -EIO,     1, 0, 0 },
        { "elfobject",   4,  0, 0, -ENOMEM,  1, 0, 0 },
        { "elfdata",    11,  1, 0, -ENOMEM,  1, 0, 0 },
        { "process",     3,  0, 0, -ENOMEM,  1, 0, 0 },
        // Opening blank.elf (scripts/tests/open-oom.sh): the first allocation to fail is
        { "openroot",    5,  0, 0, -EIO,     1, 0, 0 },  // the parsed path's root
        { "openpart",    6,  0, 0, -EIO,     1, 0, 0 },  // the first name
        { "opennode",    7,  0, 0, -EIO,     1, 0, 0 },  // the first path part
        { "openfat",     8,  0, 0, -EIO,     1, 0, 0 },  // the FAT descriptor
        { "openitem",    9,  0, 0, -EIO,     1, 0, 0 },  // the FAT item
        { "openclone",  10,  0, 0, -EIO,     1, 0, 0 },  // the copy of the directory entry
        { "openvfs",    11,  0, 0, -EIO,     1, 0, 0 },  // the file descriptor
        // "blank.elf arg-one arg-two" (scripts/tests/argument-oom.sh): the whole process fits
        // (1035 + E + D blocks), then the first allocation to fail is
        { "argv",     1035,  1, 1, -ENOMEM,  0, 0, 1 },  // argv
        { "arg1",     1036,  1, 1, -ENOMEM,  0, 0, 1 },  // the copy of "blank.elf"
        { "arg2",     1037,  1, 1, -ENOMEM,  0, 0, 1 },  // the copy of "arg-one"
        { "arg3",     1038,  1, 1, -ENOMEM,  0, 0, 1 },  // the copy of "arg-two"
    };
    const struct oom_case *c = 0;
    void *plugs[MAX_PLUGS];
    int plug_count = 0;
    void *filler = 0;
    int failed = 0;

    if (argc != 4)
    {
        print("oomtest: FAIL usage: oomtest.elf <case> <blank.elf size> <segment blocks>\n");
        tap_fail("arguments", "usage");
        tap_done();
        return 1;
    }
    for (int i = 0; i < (int)(sizeof(cases) / sizeof(cases[0])); i++)
    {
        if (strlen(argv[1]) == strlen(cases[i].name) && strncmp(argv[1], cases[i].name, strlen(argv[1])) == 0)
        {
            c = &cases[i];
        }
    }
    int size = number(argv[2]);
    int e = (size + BLOCK - 1) / BLOCK;
    int d = number(argv[3]);
    if (!c || size <= 0 || d <= 0)
    {
        print("oomtest: FAIL unknown case, bad size or bad segment blocks\n");
        tap_fail("arguments", "unknown case, bad size or bad segment blocks");
        tap_done();
        return 1;
    }
    // The block counts above need the ELF file to be bigger than the 3-block hole the parsed path
    // leaves, and to fit in one FAT cluster (64 KiB = 16 blocks).
    if (e < 4 || e > 16)
    {
        say(c->name, "FAIL blank.elf blocks out of range: ", e, NONE);
        say(c->name, "done", NONE, NONE);
        tap_fail("blank.elf size", "blocks out of range");
        tap_done();
        return 1;
    }
    // Leave the "table" case (100 free blocks) room to fail in the page tables.
    if (d > 32)
    {
        say(c->name, "FAIL segment blocks out of range: ", d, NONE);
        say(c->name, "done", NONE, NONE);
        tap_fail("segment blocks", "out of range");
        tap_done();
        return 1;
    }
    int want_free = c->free_base + c->free_per_e * e + c->free_per_d * d + SNAPSHOT_BLOCKS;
    int want_kept = c->kept_base + c->kept_per_e * e;

    struct command_argument *command = 0;
    if (c->arguments)
    {
        command = make_command();
        if (!command)
        {
            say(c->name, "FAIL setup: no memory for the command list", NONE, NONE);
            say(c->name, "done", NONE, NONE);
            tap_fail("setup", "no memory for the command list");
            tap_done();
            return 1;
        }
    }

    say(c->name, "ready", NONE, NONE);
    tap_ready("oomtest");
    rorthox_getkeyblock();

    // Fill every free run but the last one exactly (first fit takes the lowest run that is big
    // enough, which is the lowest run), then fill the last run up to want_free blocks. Every step
    // looks at a fresh copy of the heap table.
    int setup = 0;
    int start = 0;
    int length = 0;
    if (heap_snapshot() < 0)
    {
        setup = 7;
    }
    else
    {
        length = heap_snapshot_next_run(&start);
    }
    while (!setup && length > 0)
    {
        int after = start + length;
        int next_length = heap_snapshot_next_run(&after);
        if (next_length == 0)
        {
            break;
        }
        if (plug_count == MAX_PLUGS)
        {
            setup = 1;
            break;
        }
        plugs[plug_count] = malloc(length * BLOCK);
        if (plugs[plug_count] != (void *)(RORTHOX_HEAP_ADDRESS + start * BLOCK))
        {
            plug_count++;
            setup = 2;
            break;
        }
        plug_count++;
        if (heap_snapshot() < 0)
        {
            setup = 7;
            break;
        }
        start = after;
        length = next_length;
    }
    if (!setup && length < want_free)
    {
        setup = 3;
    }
    if (!setup && length > want_free)
    {
        filler = malloc((length - want_free) * BLOCK);
        if (filler != (void *)(RORTHOX_HEAP_ADDRESS + start * BLOCK))
        {
            setup = 4;
        }
    }
    // Now exactly one free run of want_free blocks must be left.
    int run_start = 0;
    int free_before = -1;
    if (!setup && heap_snapshot() < 0)
    {
        setup = 7;
    }
    if (!setup)
    {
        free_before = heap_snapshot_free();
        if (free_before != want_free || heap_snapshot_next_run(&run_start) != want_free)
        {
            setup = 5;
        }
    }

    // The run cases start "blank.elf" as rorthox_system_run() does: its command node takes the
    // first block of the run, then rorthox_system(). The last copy comes after that node, and the
    // debugger checks that the heap table is still that copy when rorthox_system is called.
    int node = c->arguments ? 0 : 1;
    if (!setup && !c->arguments)
    {
        char buf[1024];
        strncpy(buf, "blank.elf", sizeof(buf));
        command = rorthox_parse_command(buf, sizeof(buf));
        if (!command)
        {
            setup = 6;
        }
    }
    if (!setup && heap_snapshot_before((void *)rorthox_system) < 0)
    {
        setup = 7;
    }
    run_start = 0;
    if (!setup && (heap_snapshot_free() != want_free - node || heap_snapshot_next_run(&run_start) != want_free - node))
    {
        setup = 6;
    }

    // Say the setup is right before the syscall, so a crash still shows which case was armed.
    // Second key: the script has seen "armed", so it is on screen even if the kernel dies next.
    if (!setup)
    {
        say(c->name, "armed with free blocks ", free_before, NONE);
        tap_ready("oomtest");
        rorthox_getkeyblock();
    }

    int result = 0;
    int free_after = free_before;
    int after_copy = 0;
    if (!setup)
    {
        result = rorthox_system(command);
        after_copy = heap_snapshot();
        if (!after_copy)
        {
            free_after = heap_snapshot_free();
        }
    }
    heap_snapshot_done();

    // Give the memory back before printing the results.
    if (filler)
    {
        free(filler);
    }
    for (int i = 0; i < plug_count; i++)
    {
        free(plugs[i]);
    }

    if (setup)
    {
        say(c->name, "FAIL setup step ", setup, NONE);
        say(c->name, "FAIL setup free blocks ", free_before, want_free);
        say(c->name, "done", NONE, NONE);
        tap_note("setup step", setup);
        tap_note("free blocks", free_before);
        tap_note("free blocks wanted", want_free);
        tap_fail("setup", "the free blocks could not be set up");
        tap_done();
        return 1;
    }
    say(c->name, "free blocks after the syscall ", free_after, NONE);
    tap_note("free blocks before", free_before);
    tap_note("free blocks after", free_after);
    tap_note("syscall result", result);
    tap_ok(after_copy >= 0, "heap copy after the syscall");
    tap_ok(result == c->result, "the syscall returned the expected error");
    tap_ok(free_before - free_after == want_kept, "the failed step gave its blocks back");
    if (after_copy < 0)
    {
        say(c->name, "FAIL no heap copy after the syscall", NONE, NONE);
        failed = 1;
    }
    if (result != c->result)
    {
        say(c->name, "FAIL result ", result, c->result);
        failed = 1;
    }
    if (free_before - free_after != want_kept)
    {
        say(c->name, "FAIL blocks kept ", free_before - free_after, want_kept);
        failed = 1;
    }
    if (!failed)
    {
        say(c->name, "PASS", NONE, NONE);
    }
    if (c->arguments)
    {
        // A failed launch must leave the keyboard with this program.
        say(c->name, "press a key", NONE, NONE);
        tap_ready("oomtest");
        rorthox_getkeyblock();
        say(c->name, "got the key", NONE, NONE);
        tap_ok(true, "the next key reached oomtest after the failed launch");
    }
    say(c->name, "done", NONE, NONE);
    return tap_done() | failed;
}
