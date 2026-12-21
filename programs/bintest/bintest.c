/*
 * Test program for scripts/tests/bin-readonly.sh (only copied into test images). 0:/bin is
 * read-only in the built image: every call that would add, rename into, rename out of, remove or
 * make an entry there returns -ERDONLY, and reading, listing and writing an existing writable
 * file in it still work. The script put W.TXT in the root and the writable W2.TXT and W3.TXT in 0:/bin.
 * One TAP line per call (programs/stdlib/src/tap.h); the last call renames 0:/bin itself, which
 * would move the directory if it succeeded, so it comes last.
 */
#include <stdbool.h>
#include "rorthox.h"
#include "tap.h"

static void expect(const char *what, int got, int want)
{
    if (got == want)
    {
        tap_ok(true, what);
        return;
    }
    tap_fail(what, "wrong result");
    tap_note("result", got);
}

static void expect_handle(const char *what, int fd)
{
    expect(what, fd > 0, 1);
    if (fd > 0)
        rorthox_close(fd);
}

int main(void)
{
    char buf[16];
    struct rorthox_dirent entry;
    expect("13 WRITE of a new name in 0:/bin", rorthox_open("0:/bin/NEW.TXT", RORTHOX_FILE_WRITE), -ERDONLY);
    expect("13 APPEND of a new name in 0:/bin", rorthox_open("0:/bin/NEW2.TXT", RORTHOX_FILE_APPEND), -ERDONLY);
    expect("35 chdir into 0:/bin", rorthox_chdir("0:/bin"), 0);
    expect("13 WRITE of a new relative name in the current directory 0:/bin", rorthox_open("NEW3.TXT", RORTHOX_FILE_WRITE), -ERDONLY);
    expect("chdir back to the root", rorthox_chdir("0:/"), 0);
    expect("25 WRITE of a new name in 0:/bin", rorthox_open_long("0:/bin/A new long name.txt", RORTHOX_FILE_WRITE), -ERDONLY);
    expect("25 APPEND of a new name in 0:/bin", rorthox_open_long("0:/bin/NEW4.TXT", RORTHOX_FILE_APPEND), -ERDONLY);
    expect("22 mkdir in 0:/bin", rorthox_mkdir("0:/bin/NEWDIR"), -ERDONLY);
    expect("21 rename a writable file into 0:/bin", rorthox_rename("0:/W.TXT", "0:/bin/MOVED.TXT"), -ERDONLY);
    expect("21 rename a writable file out of 0:/bin", rorthox_rename("0:/bin/W3.TXT", "0:/OUT.TXT"), -ERDONLY);
    expect("20 unlink a writable file in 0:/bin", rorthox_unlink("0:/bin/W2.TXT"), -ERDONLY);
    expect("23 rmdir 0:/bin", rorthox_rmdir("0:/bin"), -ERDONLY);

    int fd = rorthox_open("0:/bin/ls.elf", RORTHOX_FILE_READ);
    expect("13 READ of a program in 0:/bin", fd > 0 && rorthox_read(fd, buf, sizeof(buf)) == (int)sizeof(buf), 1);
    if (fd > 0)
        rorthox_close(fd);
    expect("24 readdir lists 0:/bin", rorthox_readdir("0:/bin", 0, &entry) > 0, 1);
    expect_handle("13 APPEND to an existing writable file in 0:/bin", rorthox_open("0:/bin/W2.TXT", RORTHOX_FILE_APPEND));
    expect_handle("25 WRITE to an existing writable file in 0:/bin", rorthox_open_long("0:/bin/W2.TXT", RORTHOX_FILE_WRITE));

    // Last: a different name (BIN to BIN is a same-record no-op that returns 0 before any check).
    expect("21 rename 0:/bin itself", rorthox_rename("0:/bin", "0:/BINX"), -ERDONLY);
    return tap_done();
}
