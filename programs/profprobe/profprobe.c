/*
 * Test program for scripts/tests/release-profile.sh (only copied into test images). The release
 * build has no stubs for the test-only syscalls 26 and 27, so it calls them with a raw int 0x80,
 * with arguments that a real handler refuses: an unowned pointer for 26, the code 200 for 27. It
 * also calls a number nothing implements, and 29 (trace, a debug-profile call) with a valid name,
 * 31 (debug_fault, a test-profile call) with a kind it refuses, and 30 (pledge, in every build) with
 * a bit that names no category.
 * It writes the results to 0:/RESULT.TXT (one line, then "end"), then calls 27 with a valid
 * code (3) and exits. The debug log may be off, so
 * the file is the only report. A test image ends QEMU at that 27; the release build must not.
 */
#include <stdint.h>
#include "rorthox.h"
#include "stdlib.h"
#include "string.h"

#define UNUSED_SYSCALL 250

static int raw_syscall(int number, uint32_t argument)
{
    int result;
    // The argument goes in ebx; the kernel gives back every register but eax.
    __asm__ volatile("int $0x80"
                     : "=a"(result)
                     : "0"(number), "b"(argument)
                     : "memory", "cc");
    return result;
}

static char report[128];
static int length;

static void add(const char *text)
{
    while (*text && length < (int)sizeof(report) - 1)
    {
        report[length++] = *text++;
    }
}

static void add_result(const char *name, int value)
{
    add(name);
    add("=");
    add(itoa(value));
    add(" ");
}

int main(int argc, char **argv)
{
    // The kernel starts shell.elf on every console: only console 1's copy probes, the others end at
    // once (so in release no task is left when the probe ends)
    const char *console = getenv("CONSOLE");
    if (console && strncmp(console, "1", 2) != 0)
    {
        return 0;
    }
    add_result("unused", raw_syscall(UNUSED_SYSCALL, 0));
    add_result("write_bad", raw_syscall(26, 0x10));
    add_result("write_ok", raw_syscall(26, (uint32_t)"profprobe line"));
    add_result("exit_bad", raw_syscall(27, 200));
    // Syscall 29 (trace) is in the test image only; "profprobe" names no program that runs.
    add_result("trace", raw_syscall(29, (uint32_t)"profprobe"));
    // Syscall 31 (debug_fault) is in the test image only; kind 2 is a kind it refuses (-EINVARG), never one
    // that would panic the kernel.
    add_result("fault", raw_syscall(31, 2));
    // Syscall 30 (pledge) is in every build: a bit that names no category is -EINVARG and changes nothing.
    add_result("pledge", raw_syscall(30, 1u << 31));
    add("end\n");

    int fd = rorthox_open("0:/RESULT.TXT", RORTHOX_FILE_WRITE);
    if (fd < 0)
    {
        return 1;
    }
    rorthox_write(fd, report, length);
    rorthox_close(fd);
    raw_syscall(27, 3);
    return 0;
}
