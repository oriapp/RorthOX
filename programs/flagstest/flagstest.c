/*
 * EFLAGS test for scripts/tests/task-flags.sh (only copied into the test image).
 *
 * After "flagstest: armed" it waits for a key and then for the test's debugger (wait_for_debugger),
 * then sets the arithmetic flags, DF, AC and ID to a few patterns (all set, all clear, two halves)
 * and waits for a real timer interrupt (ring 3 can't "int" the timer vector): it spins with GS set
 * to the null selector until the kernel's return to ring 3 loads GS again. The timer saves this
 * task, runs the next one and comes back through task_return. The flags must come back as they
 * were, with IF on and IOPL 0.
 * The same patterns go through a syscall too. Results go to the debug log (tap.h): "# ready flagstest"
 * before the key, then one result per pattern for the timer and one for the syscall, and the plan.
 * "flagstest: PASS" or "flagstest: FAIL" is still printed.
 */
#include <stdint.h>
#include "rorthox.h"
#include "string.h"
#include "stdlib.h"
#include "tap.h"

#define TESTED_FLAGS 0x00240cd5
#define FLAG_IF 0x00000200
#define FLAG_IOPL_NT 0x00007000

uint32_t flags_after_timer(uint32_t flags, uint32_t *before);
uint32_t flags_after_syscall(uint32_t flags, uint32_t *before);
void wait_for_debugger(void);

static int flags_ok(uint32_t want, uint32_t before, uint32_t after)
{
    return (before & TESTED_FLAGS) == want && (after & TESTED_FLAGS) == want &&
           (after & FLAG_IF) && !(after & FLAG_IOPL_NT);
}

// One result: "<what>, pattern <i>".
static void result(int good, const char *what, int i)
{
    char name[64];
    strcpy(name, what);
    strcpy(name + strlen(name), ", pattern ");
    strcpy(name + strlen(name), itoa(i));
    tap_ok(good, name);
}

int main(int argc, char **argv)
{
    uint32_t patterns[4] = { TESTED_FLAGS, 0, 0x00040491, 0x00200844 };
    uint32_t before = 0;
    uint32_t after = 0;
    int timer[4], call[4];

    print("flagstest: armed\n");
    tap_ready("flagstest");
    rorthox_getkeyblock();
    wait_for_debugger();

    // The results are reported after the loops: nothing in them may run with the flags under test.
    for (int i = 0; i < 4; i++)
    {
        after = flags_after_timer(patterns[i], &before);
        timer[i] = flags_ok(patterns[i], before, after);
    }

    for (int i = 0; i < 4; i++)
    {
        after = flags_after_syscall(patterns[i], &before);
        call[i] = flags_ok(patterns[i], before, after);
    }

    int ok = 1;
    for (int i = 0; i < 4; i++)
    {
        result(timer[i], "EFLAGS kept over a timer tick", i);
        ok &= timer[i];
    }
    for (int i = 0; i < 4; i++)
    {
        result(call[i], "EFLAGS kept over a syscall", i);
        ok &= call[i];
    }
    print(ok ? "flagstest: PASS\n" : "flagstest: FAIL\n");
    return tap_done();
}
