/*
 * Test program for scripts/tests/syscall-trace.sh (only copied into test images; the name keeps to
 * 8.3, which program lookup needs): a few syscalls
 * whose trace lines the test reads from the kernel log. In order:
 *   1. file_open of a missing file           (fails with -ENOENT)
 *   2. file_open, file_write, file_close     (creates TRACE.TXT holding DATA)
 *   3. file_open, file_read of 64 bytes      (reads DATA back: the out buffer after the call)
 *   4. file_open of the bad pointer BAD      (fails with -EFAULT: the pointer shows as bad)
 *   5. trace of the bad pointer BAD          (fails with -EFAULT)
 *   6. trace of a 32-character name          (fails with -EINVARG: one too long for the call)
 *   7. get_ticks
 * The exit status is 0 when every call gave what it should, else the number of the first step
 * that didn't.
 */
#include "rorthox.h"
#include "string.h"

#define MISSING "0:/MISSING.TXT"
#define TRACE_FILE "0:/TRACE.TXT"
// A quote and a newline, which the trace escapes.
#define DATA "hello \"trace\"\n"
// Below the program and its stack: no process owns it.
#define BAD ((const char *)0x10)

int main(int argc, char const **argv)
{
    if (rorthox_open(MISSING, RORTHOX_FILE_READ) != -ENOENT)
    {
        return 1;
    }

    int fd = rorthox_open(TRACE_FILE, RORTHOX_FILE_WRITE);
    if (fd < 0 || rorthox_write(fd, DATA, sizeof(DATA) - 1) != sizeof(DATA) - 1 || rorthox_close(fd) < 0)
    {
        return 2;
    }

    char buffer[64];
    fd = rorthox_open(TRACE_FILE, RORTHOX_FILE_READ);
    if (fd < 0 || rorthox_read(fd, buffer, sizeof(buffer)) != sizeof(DATA) - 1 ||
        strncmp(buffer, DATA, sizeof(DATA) - 1) != 0 || rorthox_close(fd) < 0)
    {
        return 3;
    }

    if (rorthox_open(BAD, RORTHOX_FILE_READ) != -EFAULT)
    {
        return 4;
    }

    if (rorthox_trace(BAD) != -EFAULT)
    {
        return 5;
    }

    if (rorthox_trace("abcdefghijklmnopqrstuvwxyz012345") != -EINVARG)
    {
        return 6;
    }

    rorthox_get_ticks();
    return 0;
}
