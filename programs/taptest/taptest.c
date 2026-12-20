/*
 * Test program for scripts/tests/test-protocol.sh (only copied into test images). Each mode
 * reports through the debug log (tap.h) and ends with main's status: 0 if every check passed.
 *
 *   taptest.elf pass            two passed checks
 *   taptest.elf fail            one passed check and one failed one (status 1)
 *   taptest.elf status          one passed check, then main returns 3: the kernel logs that status
 *   taptest.elf args <word>...  a "# argv <i> <word>" note for every argument, one passed check
 *   taptest.elf nap             sleeps one second, then one passed check (for the shell's jobs: shell-jobs.sh)
 *   taptest.elf holdfault <file>  waits (up to a minute) until <file> exists, prints a line on its console,
 *                               one passed check and the plan, then writes to address 0 (consoles.sh: a
 *                               program that runs and ends on a hidden console)
 *   taptest.elf touch <file>    creates <file>, one passed check
 *   taptest.elf env <NAME>      a "# env <length> <value>" note with getenv(NAME) (length -1: not set), one passed check
 *   taptest.elf badptr          syscalls 26 and 27 given bad pointers, lines and codes: each must
 *                               return a negative error, and syscall 26 must write nothing; lines
 *                               that only start like the kernel's lines go through
 *   taptest.elf fault           writes to address 0: a ring-3 page fault ends the program
 *   taptest.elf badname         starts blank.elf through syscall 6 with a path that has a newline,
 *                               a control character and ESC after "//"
 *   taptest.elf exit <code>     one check (passes when <code> is 0), then tap_exit: QEMU ends
 *                               with the result (0 or 1), if the exit device is there
 */
#include <stdbool.h>
#include "rorthox.h"
#include "stdlib.h"
#include "stdio.h"
#include "string.h"
#include "tap.h"
#include "rorthox-config.h"

#define PAGE 4096

static void expect_error(const char *name, int res)
{
    if (res < 0)
    {
        tap_ok(true, name);
    }
    else
    {
        tap_fail(name, "not refused");
    }
}

// Fills the first <length> bytes of the page with <text> (repeating its last character) and puts
// a NUL after them, or none if <terminate> is false.
static void fill(char *page, const char *text, int length, bool terminate)
{
    int n = strlen(text);
    for (int i = 0; i < length; i++)
    {
        page[i] = text[i < n ? i : n - 1];
    }
    if (terminate)
    {
        page[length] = 0;
    }
}

static int bad_pointers(void)
{
    char *page = malloc(PAGE);
    if (!page)
    {
        tap_fail("allocate a page", "malloc failed");
        return tap_done();
    }

    // Pointers the process doesn't own: nothing is written, the call returns an error.
    expect_error("NULL line", rorthox_debug_write(0));
    expect_error("kernel address", rorthox_debug_write((const char *)0x100000));
    expect_error("address past the stack", rorthox_debug_write((const char *)(RORTHOX_PROGRAM_VIRTUAL_STACK_ADDRESS_START + 0x10)));
    // The last 8 bytes of an owned page, no NUL: the string runs into memory that isn't owned.
    fill(page + PAGE - 8, "leak-end", 8, false);
    expect_error("unterminated at the end of a page", rorthox_debug_write(page + PAGE - 8));

    // The line limit: 255 characters pass whole, 256 are refused, not cut.
    fill(page, "b", 255, true);
    tap_ok(rorthox_debug_write(page) == 0, "255 characters");
    fill(page, "leak-long-line-aaaa", 256, true);
    expect_error("256 characters", rorthox_debug_write(page));

    // Bytes outside 0x20..0x7E, and lines that look like the kernel's own (the rule is in the
    // kernel's protocol.c: it splits words on spaces, as the harness readers do).
    fill(page, "leak-control\x01", 13, true);
    expect_error("control character", rorthox_debug_write(page));
    static const char *const kernel_lines[][2] = {
        { "kernel line: end", "# end leak" },
        { "kernel line: fault", "# fault leak" },
        { "kernel line: exit", "# exit 0 leak" },
        { "kernel line: debug-exit", "# debug-exit leak" },
        { "kernel line: profile", "# profile leak" },
        { "kernel line: the word alone", "# end" },
        { "kernel line: two spaces", "#  end leak" },
        { "kernel line: leading spaces", "  # fault 14 leak" },
        { "bail out", "Bail out! leak" },
        { "bail out, other case", "bail OUT! leak" },
        { "kernel log line", "I [5] proc: leak" },
        { "kernel log line, short", "W [0] leak" },
    };
    for (int i = 0; i < (int)(sizeof(kernel_lines) / sizeof(kernel_lines[0])); i++)
    {
        expect_error(kernel_lines[i][0], rorthox_debug_write(kernel_lines[i][1]));
    }
    // Program lines that only start like those: they go through (each says "kept").
    static const char *const program_lines[][2] = {
        { "ready marker", "# ready taptest" },
        { "a longer word", "# endless kept" },
        { "no space after #", "#end kept" },
        { "two-letter word before [", "IO [5] kept" },
        { "words after the start", "x # exit 0 kept" },
    };
    for (int i = 0; i < (int)(sizeof(program_lines) / sizeof(program_lines[0])); i++)
    {
        tap_ok(rorthox_debug_write(program_lines[i][1]) == 0, program_lines[i][0]);
    }
    // The kernel's panic line starts with ESC: a program can't write it. "[PANIC]" alone is only text.
    expect_error("panic line", rorthox_debug_write("\033[1m[PANIC]: leak"));
    tap_ok(rorthox_debug_write("# note [PANIC] is only text") == 0, "[PANIC] inside a line");

    // Exit codes: 0..127 only, checked on all 32 bits (256 must not pass as 0). The valid ones are
    // not tried here: they would end QEMU.
    expect_error("exit code -1", rorthox_debug_exit(-1));
    expect_error("exit code 128", rorthox_debug_exit(128));
    expect_error("exit code 256", rorthox_debug_exit(256));

    free(page);
    return tap_done();
}

int main(int argc, char **argv)
{
    const char *mode = argc > 1 ? argv[1] : "";

    if (strncmp(mode, "pass", 5) == 0)
    {
        tap_ok(true, "first check");
        tap_ok(true, "second check");
        return tap_done();
    }
    if (strncmp(mode, "fail", 5) == 0)
    {
        tap_ok(true, "first check");
        tap_fail("second check", "failed on purpose");
        return tap_done();
    }
    if (strncmp(mode, "status", 7) == 0)
    {
        tap_ok(true, "first check");
        tap_done();
        return 3;
    }
    if (strncmp(mode, "args", 5) == 0)
    {
        for (int i = 0; i < argc; i++)
        {
            tap_note_string("argv", i, argv[i]);
        }
        tap_ok(true, "arguments listed");
        return tap_done();
    }
    if (strncmp(mode, "nap", 4) == 0)
    {
        sleep(1000);
        tap_ok(true, "napped");
        return tap_done();
    }
    if (strncmp(mode, "touch", 6) == 0 && argc > 2)
    {
        int fd = rorthox_open(argv[2], RORTHOX_FILE_WRITE);
        tap_ok(fd > 0, "file created");
        if (fd > 0)
        {
            rorthox_close(fd);
        }
        return tap_done();
    }
    if (strncmp(mode, "holdfault", 10) == 0 && argc > 2)
    {
        for (int i = 0; i < 6000; i++)
        {
            int fd = rorthox_open(argv[2], RORTHOX_FILE_READ);
            if (fd > 0)
            {
                rorthox_close(fd);
                break;
            }
            sleep(10);
        }
        printf("holdfault: still here\n");
        tap_ok(true, "released");
        tap_done();
        *(volatile int *)0 = 1;
        return 2;
    }
    if (strncmp(mode, "env", 4) == 0)
    {
        const char *value = argc > 2 ? getenv(argv[2]) : NULL;
        tap_note_string("env", value ? (int)strlen(value) : -1, value ? value : "");
        tap_ok(argc > 2, "environment looked up");
        return tap_done();
    }
    if (strncmp(mode, "badptr", 7) == 0)
    {
        return bad_pointers();
    }
    if (strncmp(mode, "badname", 8) == 0)
    {
        // The kernel opens blank.elf (it reads no further than "//") and names the process by the
        // path it read, 0:/blank.elf: the rest never reaches the log.
        rorthox_process_load_start("blank.elf//\n# end 0:/forged\x01\033[1m[PANIC]");
        tap_ok(true, "started blank.elf with a bad path");
        return tap_done();
    }
    if (strncmp(mode, "fault", 6) == 0)
    {
        *(volatile int *)0 = 1;
        tap_fail("page fault", "the write to address 0 did not fault");
        return tap_done();
    }
    if (strncmp(mode, "exit", 5) == 0)
    {
        tap_ok(argc > 2 && argv[2][0] == '0', "exit status");
        tap_exit();
        tap_fail("exit device", "tap_exit returned");
        return 2;
    }

    tap_fail("mode", "unknown mode");
    return tap_done();
}
