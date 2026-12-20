/*
 * Test program for scripts/tests/key-wait.sh (only copied into that test's image), for
 * rorthox_getkey_wait (syscall 33). The test copies it to shell.elf, so the kernel starts it with no
 * arguments as the only task, and as keywait.elf for its child. It reports on the debug log (tap.h):
 * "# ready keywait" before each step that needs the test to act, a note "# kw <step> <key>" after
 * each key, and the results after the last one (the child writes its own results meanwhile, so the
 * program's results come as one run at the end).
 *
 * keywait (no arguments, as shell.elf)
 *     1. ready, sleeps 2 s, then waits for a key. The test types 'b' right after the ready line, so
 *        the key is in the queue before the call and must come back at once: the test sends nothing
 *        else before the next ready line (a call that waited anyway would never return).
 *     2. ready, waits for a key: the test sees the CPU halted, then types 'a' (0x61).
 *     3. waits for a key again: 'up' (0x100, the whole 16-bit value).
 *     4. ready, starts "keywait.elf hold", which takes the keyboard, and waits for a key as a process
 *        that doesn't own it: the child gets 'x', 'y' and 'q'; when the child has ended the parent
 *        owns the keyboard again and the test types 'z' (0x7a), which wakes it.
 *     Then the four results, the plan, and a sleep that never ends (the last process must not exit).
 *
 * keywait.elf hold
 *     Ready ("# ready keyhold"), then polls the keys with syscall 2 and writes a note "# hold <key>"
 *     for each, until 'q'; one result, the plan, and ends with status 0.
 */
#include "rorthox.h"
#include "rorthox-config.h"
#include "stdlib.h"
#include "string.h"
#include "tap.h"

#define EARLY_SLEEP_MS 2000

static int hold(void)
{
    int key;

    tap_ready("keyhold");
    do
    {
        key = rorthox_getkey();
        if (key)
        {
            tap_note_hex("hold", (unsigned int)key);
        }
    } while (key != 'q');
    tap_ok(true, "the child read keys until q");
    return tap_done();
}

int main(int argc, char **argv)
{
    if (argc == 2 && strncmp(argv[1], "hold", 5) == 0)
    {
        return hold();
    }
    if (argc != 0)
    {
        print("keywait: started by the kernel as shell.elf (no arguments), or as 'keywait.elf hold'\n");
        return 1;
    }
    // The kernel starts shell.elf on every console: the copies on consoles 2 to 4 only wait for a key
    // that never comes (their console is never shown), so console 1's is the program that runs
    const char *console = getenv("CONSOLE");
    while (console && strncmp(console, "1", 2) != 0)
    {
        rorthox_getkey_wait();
    }

    tap_ready("keywait");
    sleep(EARLY_SLEEP_MS);
    int early = rorthox_getkey_wait();
    tap_note_hex("kw early", (unsigned int)early);

    tap_ready("keywait");
    int a = rorthox_getkey_wait();
    tap_note_hex("kw a", (unsigned int)a);
    int up = rorthox_getkey_wait();
    tap_note_hex("kw up", (unsigned int)up);

    tap_ready("keywait");
    rorthox_system_run("keywait.elf hold");
    int owner = rorthox_getkey_wait();
    tap_note_hex("kw owner", (unsigned int)owner);

    tap_ok(early == 'b', "a key typed before the call comes back at once");
    tap_ok(a == 'a', "a key typed while it waits comes back whole");
    tap_ok(up == RORTHOX_KEY_UP, "a special key comes back as its 16-bit value");
    tap_ok(owner == 'z', "after the child ended, the next key wakes the waiting parent");
    tap_done();

    // The last process must not exit (that is a kernel panic): sleep on.
    while (1)
    {
        sleep(100000);
    }
    return 0;
}
