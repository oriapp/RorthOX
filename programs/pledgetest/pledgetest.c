/*
 * Test program for scripts/tests/pledge.sh (only copied into test images, as pledge.elf: program
 * lookup needs an 8.3 name). The first argument picks a mode:
 *   <category>  stdio rpath wpath cpath proc tty klog debug: give up that one category (syscall 30),
 *               keeping debug for the result lines (debug writes "ok 1" before), ask for the
 *               whole set back (-EPERM, which must leave the set as it was), write "ok 1", then
 *               make one call of the category. The kernel ends the program at that call, so
 *               "ok 2" never comes. wpath opens a new file for WRITE while it still holds rpath
 *               and cpath; cpath creates a directory; proc runs blank.elf.
 *   cpathopen   gives up only cpath and opens a new file for APPEND (syscall 13): a writing open
 *   cpathlong   needs cpath as well as wpath. cpathlong does the same with a WRITE open of a new
 *               long name (syscall 25). Both end there like the categories above.
 *   allowed     what syscall 30 answers: the same set 0, narrowing 0, widening -EPERM, an
 *               unknown bit -EINVARG (before -EPERM), calls in the set still work; then it gives up
 *               everything (pledge(0)) and returns 3: exit always works.
 *   inherit     gives up rpath and starts "<argv[0]> open" (syscall 7): the child doesn't pledge.
 *   open        opens a file for READ, then writes "ok 1 child opened".
 */
#include "rorthox.h"
#include "string.h"
#include "tap.h"

#define EXISTING "0:/blank.elf"
// Neither may exist after the run: the call that would create it ends the program first.
#define NEW_FILE "0:/PLW.TXT"
#define NEW_DIR "0:/PLDIR"
#define NEW_LONG "0:/pledge-long-name.txt"
#define UNKNOWN_BIT (1u << 31)

static const struct
{
    const char *name;
    uint32_t category;
} categories[] = {
    { "stdio", RORTHOX_PLEDGE_STDIO }, { "rpath", RORTHOX_PLEDGE_RPATH },
    { "wpath", RORTHOX_PLEDGE_WPATH }, { "cpath", RORTHOX_PLEDGE_CPATH },
    { "proc", RORTHOX_PLEDGE_PROC },   { "tty", RORTHOX_PLEDGE_TTY },
    { "klog", RORTHOX_PLEDGE_KLOG },   { "debug", RORTHOX_PLEDGE_DEBUG },
};

static int is(const char *text, const char *word)
{
    return strncmp(text, word, strlen(word) + 1) == 0;
}

// One call of the category, which the kernel refuses by ending the program.
static void forbidden_call(uint32_t category)
{
    uint32_t cursor = 0;
    char line[64];
    switch (category)
    {
    case RORTHOX_PLEDGE_STDIO:
        rorthox_get_ticks();
        break;
    case RORTHOX_PLEDGE_RPATH:
        rorthox_open(EXISTING, RORTHOX_FILE_READ);
        break;
    case RORTHOX_PLEDGE_WPATH:
        rorthox_open(NEW_FILE, RORTHOX_FILE_WRITE);
        break;
    case RORTHOX_PLEDGE_CPATH:
        rorthox_mkdir(NEW_DIR);
        break;
    case RORTHOX_PLEDGE_PROC:
        rorthox_system_run("blank.elf");
        break;
    case RORTHOX_PLEDGE_TTY:
        rorthox_terminal_move_cursor(0);
        break;
    case RORTHOX_PLEDGE_KLOG:
        rorthox_klog_read(&cursor, line, sizeof(line));
        break;
    }
    // debug: this line is the call
    tap_ok(true, "kept running after the call");
}

static int allowed(void)
{
    uint32_t set = RORTHOX_PLEDGE_STDIO | RORTHOX_PLEDGE_RPATH | RORTHOX_PLEDGE_DEBUG;
    tap_ok(rorthox_pledge(RORTHOX_PLEDGE_ALL) == 0, "the whole set again gives 0");
    tap_ok(rorthox_pledge(set) == 0, "narrowing gives 0");
    int fd = rorthox_open(EXISTING, RORTHOX_FILE_READ);
    tap_ok(fd > 0 && rorthox_close(fd) == 0, "a call in the set works");
    tap_ok(rorthox_pledge(set | RORTHOX_PLEDGE_CPATH) == -EPERM, "widening gives -EPERM");
    tap_ok(rorthox_pledge(set | UNKNOWN_BIT) == -EINVARG, "an unknown bit gives -EINVARG");
    tap_ok(rorthox_pledge(set | RORTHOX_PLEDGE_CPATH | UNKNOWN_BIT) == -EINVARG,
           "an unknown bit is refused before a widening");
    fd = rorthox_open(EXISTING, RORTHOX_FILE_READ);
    tap_ok(fd > 0 && rorthox_close(fd) == 0, "the refusals left the set as it was");
    tap_ok(rorthox_pledge(set) == 0, "the same set gives 0");
    tap_done();
    // Nothing left but exit: main's return value reaches syscall 9.
    rorthox_pledge(0);
    return 3;
}

int main(int argc, char **argv)
{
    const char *mode = argc > 1 ? argv[1] : "";
    if (is(mode, "allowed"))
    {
        return allowed();
    }
    if (is(mode, "open"))
    {
        int fd = rorthox_open(EXISTING, RORTHOX_FILE_READ);
        tap_ok(fd > 0, "child opened");
        return 0;
    }
    if (is(mode, "inherit"))
    {
        char command[RORTHOX_COMMAND_ARGUMENT_SIZE + 8];
        strncpy(command, argv[0], RORTHOX_COMMAND_ARGUMENT_SIZE);
        strcpy(command + strlen(command), " open");
        tap_ok(rorthox_pledge(RORTHOX_PLEDGE_ALL & ~RORTHOX_PLEDGE_RPATH) == 0, "gave up rpath");
        rorthox_system_run(command);
        tap_done();
        return 0;
    }
    if (is(mode, "cpathopen") || is(mode, "cpathlong"))
    {
        tap_ok(rorthox_pledge(RORTHOX_PLEDGE_ALL & ~RORTHOX_PLEDGE_CPATH) == 0, "gave up cpath only");
        if (is(mode, "cpathlong"))
        {
            rorthox_open_long(NEW_LONG, RORTHOX_FILE_WRITE);
        }
        else
        {
            rorthox_open(NEW_FILE, RORTHOX_FILE_APPEND);
        }
        tap_ok(true, "kept running after the call");
        return 0;
    }

    for (size_t i = 0; i < sizeof(categories) / sizeof(categories[0]); i++)
    {
        if (!is(mode, categories[i].name))
        {
            continue;
        }
        if (categories[i].category == RORTHOX_PLEDGE_DEBUG)
        {
            tap_ok(true, "about to give up debug");
        }
        int res = rorthox_pledge(RORTHOX_PLEDGE_ALL & ~categories[i].category);
        // A refused widening must not be stored: the forbidden call below still ends the program.
        int back = rorthox_pledge(RORTHOX_PLEDGE_ALL);
        if (categories[i].category != RORTHOX_PLEDGE_DEBUG)
        {
            tap_ok(res == 0 && back == -EPERM, "gave up the category, and asking for it back gives -EPERM");
        }
        forbidden_call(categories[i].category);
        return 0;
    }
    return 1;
}
