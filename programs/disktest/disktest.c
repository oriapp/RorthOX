/*
 * Disk read failure probe for scripts/tests/disk-read.sh and fat-directory.sh (only copied into test images).
 *
 * disktest.elf <file>: writes "# ready disktest" and waits for a key, then starts <file> with
 * syscall 7 and reports whether it returned -EIO (the file or a directory on its way can't be read).
 * Then it writes "# ready disktest" again and waits for one more key, so the test can tell that the
 * kernel came back and the keyboard still reaches this program. Results on the debug log (tap.h): the
 * syscall's result, and that the second key arrived; the status is 0 if both passed. It also prints
 * "disktest: armed", "disktest: result <n>", "disktest: waiting for a key", "disktest: key" and
 * "disktest: done" on the screen. No globals: the loader doesn't map .bss.
 */
#include "rorthox.h"
#include "stdlib.h"
#include "string.h"
#include "status.h"
#include "tap.h"

// One line per print call: the shell runs alongside and may print between two calls.
static void print_result(int result)
{
    char line[64];
    strcpy(line, "disktest: result ");
    strcpy(line + strlen(line), itoa(result));
    strcpy(line + strlen(line), "\n");
    print(line);
}

int main(int argc, char **argv)
{
    if (argc != 2)
    {
        print("disktest: usage disktest.elf <file>\n");
        return 1;
    }

    struct command_argument *command = malloc(sizeof(struct command_argument));
    if (!command)
    {
        print("disktest: no memory\n");
        return 1;
    }
    strncpy(command->argument, argv[1], sizeof(command->argument));
    command->next = 0;

    print("disktest: armed\n");
    tap_ready("disktest");
    rorthox_getkeyblock();
    int result = rorthox_system(command);
    print_result(result);
    tap_note("syscall 7 returned", result);
    tap_ok(result == -EIO, "starting a file that can't be read gives -EIO");

    print("disktest: waiting for a key\n");
    tap_ready("disktest");
    rorthox_getkeyblock();
    print("disktest: key\n");
    tap_ok(true, "a key still reaches the program after the failed start");

    free(command);
    print("disktest: done\n");
    return tap_done();
}
