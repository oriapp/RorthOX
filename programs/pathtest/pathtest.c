/*
 * Program name length test for scripts/tests/syscall-path.sh (only copied into the test image).
 *
 * The kernel builds "0:/" + name in a RORTHOX_MAX_PATH byte buffer. A name that doesn't fit
 * (more than RORTHOX_MAX_PATH - 4 characters) must be refused before anything is written, and
 * must never start a program. The names here are "blank.elf" followed by slashes: the path
 * parser stops at the first empty part, so such a name opens blank.elf when the kernel accepts it.
 *
 * Syscall 7 (start a program with arguments) must return -EINVARG for every name that is too
 * long. A name that fits but names no file must still reach the loader and fail there (some other
 * error). Syscall 6 (start a program) must return -EINVARG for them too. Results go to the debug
 * log (tap.h), then "# fits <n>" (the longest name that fits) and the plan. Last, the program
 * starts blank.elf by a name of exactly that length through a chain of directories (see
 * make_deep_name; the test script makes the same chain in the image). That name opens a file only
 * when it reaches the loader whole: the test script looks for the kernel's "# end" line for that
 * path, and counts that blank.elf ran no more often than that.
 */
#include "rorthox.h"
#include "stdlib.h"
#include "string.h"
#include "config.h"
#include "status.h"
#include "tap.h"

// Syscall 6 leaves its result in eax; the stdlib wrapper is declared void.
int load_start_result(const char *filename) __asm__("rorthox_process_load_start");

// Longest name that fits after "0:/" with its terminator.
#define FITS (RORTHOX_MAX_PATH - 4)

_Static_assert(FITS >= 11 && FITS < 9 * 26 + 9, "make_deep_name takes 11..242 characters");
_Static_assert(RORTHOX_COMMAND_ARGUMENT_SIZE > 300, "pathtest uses names of up to 511 characters");

// One result: passed if <got> is <want>.
static void expect(const char *what, int length, int got, int want)
{
    char name[100];
    char reason[48];
    strcpy(name, what);
    strcpy(name + strlen(name), " length ");
    strcpy(name + strlen(name), itoa(length));
    if (got == want)
    {
        tap_ok(true, name);
        return;
    }
    strcpy(reason, "got ");
    strcpy(reason + strlen(reason), itoa(got));
    strcpy(reason + strlen(reason), " want ");
    strcpy(reason + strlen(reason), itoa(want));
    tap_fail(name, reason);
}

// Fill out with <length> characters: <start> and then <pad> up to the length.
static void make_name(char *out, int length, const char *start, char pad)
{
    int i = 0;
    for (; i < length && start[i]; i++)
    {
        out[i] = start[i];
    }
    for (; i < length; i++)
    {
        out[i] = pad;
    }
    out[i] = 0;
}

// A name of <length> characters that ends in blank.elf after a chain of directories: "aaaaaaaa/",
// "bbbbbbbb/" and so on, each name at most 8 characters, the last ones shorter so the length comes
// out exact. scripts/tests/syscall-path.sh makes the same chain (deep_name there).
static void make_deep_name(char *out, int length)
{
    int rest = length - 9;
    int at = 0;
    for (int depth = 0; rest > 0; depth++)
    {
        int n = rest - 1 > 8 ? 8 : rest - 1;
        if (rest - (n + 1) == 1)
        {
            n--;
        }
        for (int i = 0; i < n; i++)
        {
            out[at++] = 'a' + depth;
        }
        out[at++] = '/';
        rest -= n + 1;
    }
    strcpy(out + at, "blank.elf");
}

int main(int argc, char **argv)
{
    // Too long by 1, 2, 3 characters (what used to land past the buffer), then much longer.
    const int too_long[] = { FITS + 1, FITS + 2, FITS + 3, FITS + 4, 300, RORTHOX_COMMAND_ARGUMENT_SIZE - 1 };
    const int count = sizeof(too_long) / sizeof(too_long[0]);

    struct command_argument *command = malloc(sizeof(struct command_argument));
    if (!command)
    {
        tap_fail("allocate a command", "malloc failed");
        return tap_done();
    }

    // Syscall 7, names that don't fit: refused.
    for (int i = 0; i < count; i++)
    {
        make_name(command->argument, too_long[i], "blank.elf", '/');
        command->next = 0;
        expect("syscall 7 blank.elf+slashes", too_long[i], rorthox_system(command), -EINVARG);
    }

    // Syscall 7, a name that just fits but names no file: the loader fails, not the length check.
    make_name(command->argument, FITS, "nofile", 'x');
    command->next = 0;
    int res = rorthox_system(command);
    tap_note("nofile result", res);
    expect("syscall 7 nofile reaches the loader and fails there", FITS, res < 0 && res != -EINVARG, 1);

    // Syscall 6, names that don't fit (it truncates to RORTHOX_MAX_PATH - 1 characters first).
    for (int i = 0; i < count; i++)
    {
        make_name(command->argument, too_long[i], "blank.elf", '/');
        expect("syscall 6 blank.elf+slashes", too_long[i], load_start_result(command->argument), -EINVARG);
    }

    tap_note("fits", FITS);
    int failed = tap_done();

    // blank.elf by a name of FITS characters: it must run, and only the whole name names it.
    make_deep_name(command->argument, FITS);
    command->next = 0;
    rorthox_system(command);
    free(command);
    return failed;
}
