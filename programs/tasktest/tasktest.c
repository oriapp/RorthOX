/*
 * Task list test for scripts/tests/task-list.sh (only copied into the test image).
 *
 * "tasktest.elf" (the parent) starts "tasktest.elf child" with syscall 7 and then exits while
 * the child is still running, so the parent's task is taken out of the middle of the task list
 * (shell, parent, child). The child waits for a key before it exits, so the script can check
 * that the parent is gone first. Afterwards the shell must still start programs.
 *
 * The child reports on the debug log (tap.h): "# ready child", and once it has its key one result and
 * its plan. The parent only exits (its "# end" and exit status show it). The screen lines stay as they were.
 *
 * One line per print call: the shell runs alongside and may print between two calls.
 */
#include "rorthox.h"
#include "string.h"
#include "tap.h"

int main(int argc, char **argv)
{
    if (argc == 2 && strncmp(argv[1], "child", 6) == 0)
    {
        print("tasktest child: ready\n");
        tap_ready("child");
        rorthox_getkeyblock();
        print("tasktest child: done\n");
        tap_ok(true, "the child got its key after the parent had ended");
        return tap_done();
    }

    print("tasktest parent: start\n");
    rorthox_system_run("tasktest.elf child");
    print("tasktest parent: exiting\n");
    return 0;
}
