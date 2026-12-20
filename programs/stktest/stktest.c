/*
 * Test program for scripts/tests/kernel-stacks.sh (only copied into that test's image).
 *
 * The test copies it to shell.elf, so the kernel starts it with no arguments as the first process
 * (and as the shell of every other console, where it only waits).
 * Each level starts the next one ("stktest.elf 1", then "stktest.elf 2") and then all three tasks do
 * the same forever: sleep 50 ms, so every one of them enters the kernel again and again from ring 3
 * and spends most of its time asleep. The program writes "# ready stktest" once the third task runs.
 * Each level calls sleep from a different stack depth, so the CPU frame its entry leaves on the
 * kernel stack (eip cs eflags esp ss) is different for each of the three.
 *
 * The last task also reads stktest.elf again and again between its sleeps (the test throttles the
 * drive, so that its disk waits last: the task blocks inside the kernel while the others run).
 *
 * The last task must not exit (that is a kernel panic): nothing here ever returns.
 */
#include "rorthox.h"
#include "stdlib.h"
#include "string.h"
#include "config.h"
#include "tap.h"

#define LAST_LEVEL 2
#define NAP_MS 50

#define READ_BYTES 4096

static volatile int napping = 1; // never cleared: the compiler must not see the loop as endless

// Reads the program's own file to its end in 4 KiB calls.
static void read_self(void)
{
    // The path goes behind the buffer: the kernel reads RORTHOX_MAX_PATH bytes from the pointer.
    char *buf = malloc(READ_BYTES + RORTHOX_MAX_PATH);
    int fd = -1;
    if (buf)
    {
        strcpy(buf + READ_BYTES, "0:/stktest.elf");
        fd = rorthox_open(buf + READ_BYTES, RORTHOX_FILE_READ);
    }
    while (fd >= 0 && rorthox_read(fd, buf, READ_BYTES) > 0)
    {
    }
    if (fd >= 0)
    {
        rorthox_close(fd);
    }
    free(buf);
}

// Calls sleep from a user stack that is <depth> frames deeper, and reads the program file after each
// sleep if <reader>. The volatile pad and the use of the result after the call keep the compiler from
// turning the recursion into a loop.
static int nap(int depth, bool reader)
{
    volatile int pad[4];

    pad[0] = depth;
    if (depth > 0)
    {
        return nap(depth - 1, reader) + pad[0];
    }
    while (napping)
    {
        sleep(NAP_MS);
        if (reader)
        {
            read_self();
        }
    }
    return 0;
}

int main(int argc, char **argv)
{
    int level = argc == 2 ? argv[1][0] - '0' : 0;

    // The kernel starts shell.elf on every console. Only console 1's copy starts the three tasks;
    // the others wait for a key that never comes (their console is never shown), so after their
    // start they never enter the kernel again.
    const char *console = getenv("CONSOLE");
    if (level == 0 && console && strncmp(console, "1", 2) != 0)
    {
        while (napping)
        {
            rorthox_getkeyblock();
        }
        return 0;
    }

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
    return nap(level * 2, level == LAST_LEVEL);
}
