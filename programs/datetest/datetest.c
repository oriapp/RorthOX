/*
 * File dates through the system calls, for scripts/tests/file-dates.sh (only copied into the test
 * image). "datetest.elf make" changes files in the directory 0:/T of the fixture: it creates a
 * file with open (13) and one with open_long (25), makes a directory (22), appends to a file,
 * truncates one, renames one (21) and reads it. Every call's result is a TAP line on the debug log
 * (tap.h); the test script reads the dates off the image afterwards.
 */
#include "rorthox.h"
#include "string.h"
#include "tap.h"

// One call that must give want.
static void expect(const char *what, int got, int want)
{
    if (got == want)
    {
        tap_ok(true, what);
    }
    else
    {
        tap_fail(what, "wrong result");
        tap_note("result", got);
    }
}

// Opens <path> (open_long if <extended>), writes <bytes> bytes and closes it.
static void write_file(const char *what, const char *path, int extended, int mode, int bytes)
{
    int fd = extended ? rorthox_open_long(path, mode) : rorthox_open(path, mode);
    expect(what, fd > 0, 1);
    if (fd <= 0)
    {
        return;
    }
    if (bytes)
    {
        expect("write", rorthox_write(fd, "0123456789", bytes), bytes);
    }
    expect("close", rorthox_close(fd), 0);
}

int main(int argc, char const **argv)
{
    if (argc != 2 || strncmp(argv[1], "make", 5))
    {
        tap_fail("usage", "datetest.elf make");
        return tap_done();
    }
    write_file("create NEW.TXT", "0:/T/NEW.TXT", 0, RORTHOX_FILE_WRITE, 10);
    write_file("create a long name", "0:/T/Long name.txt", 1, RORTHOX_FILE_WRITE, 0);
    expect("mkdir SUB", rorthox_mkdir("0:/T/SUB"), 0);
    write_file("append to APP.TXT", "0:/T/APP.TXT", 0, RORTHOX_FILE_APPEND, 5);
    write_file("truncate TRUNC.TXT", "0:/T/TRUNC.TXT", 0, RORTHOX_FILE_WRITE, 0);
    expect("rename OLD.TXT", rorthox_rename("0:/T/OLD.TXT", "0:/T/MOVED.TXT"), 0);
    int fd = rorthox_open("0:/T/MOVED.TXT", RORTHOX_FILE_READ);
    char buf[4];
    expect("open MOVED.TXT to read", fd > 0, 1);
    expect("read MOVED.TXT", rorthox_read(fd, buf, 4), 4);
    expect("close", rorthox_close(fd), 0);
    return tap_done();
}
