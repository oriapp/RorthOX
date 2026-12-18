/*
 * Test program for scripts/tests/kernel-stacks.sh (only copied into that test's image).
 *
 * The test copies it to shell.elf, so the kernel starts it with no arguments as the first process.
 * Each level starts the next one ("stktest.elf 1", then "stktest.elf 2") and then all three tasks do
 * the same forever: sleep 50 ms, so every one of them enters the kernel again and again from ring 3
 * and spends most of its time asleep. The program writes "# ready stktest" once the third task runs.
 * Each level calls sleep from a different stack depth, so the CPU frame its entry leaves on the
 * kernel stack (eip cs eflags esp ss) is different for each of the three.
 *
 * The last task must not exit (that is a kernel panic): nothing here ever returns.
 */
#include "rorthox.h"
#include "stdlib.h"
#include "tap.h"

#define LAST_LEVEL 2
#define NAP_MS 50

static volatile int napping = 1; // never cleared: the compiler must not see the loop as endless

// Calls sleep from a user stack that is <depth> frames deeper. The volatile pad and the use of the
// result after the call keep the compiler from turning the recursion into a loop.
static int nap(int depth)
{
    volatile int pad[4];

    pad[0] = depth;
    if (depth > 0)
    {
        return nap(depth - 1) + pad[0];
    }
    while (napping)
    {
        sleep(NAP_MS);
    }
    return 0;
}

int main(int argc, char **argv)
{
    int level = argc == 2 ? argv[1][0] - '0' : 0;

    if (level < LAST_LEVEL)
    {
        char command[] = "stktest.elf 0";
        command[sizeof(command) - 2] = (char)('1' + level);
        rorthox_system_run(command);
    }
    else
    {
        tap_ready("stktest");
    }
    return nap(level * 2);
}
