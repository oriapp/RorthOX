/*
 * Test program for scripts/tests/current-directory.sh (only copied into test images). It reports
 * through the debug log (tap.h) and ends with 0 if every check passed.
 *
 *   cwdtest.elf               chdir and getcwd on the tree the test made (SUB, SUB/DEEP,
 *                             SUB/DEEP/LEAF, FILE.TXT in the root, SUB/NOTE.TXT): paths of every
 *                             kind, every refusal, and the short or unowned buffers of getcwd
 *   cwdtest.elf inherit <dir> one check: the current directory this program started in is <dir>
 */
#include <stdbool.h>
#include "rorthox.h"
#include "stdlib.h"
#include "string.h"
#include "memory.h"
#include "tap.h"

#define MARK 0xA5

static char cwd[300];

static bool same(const char *a, const char *b)
{
    return strncmp(a, b, 300) == 0;
}

// getcwd into cwd; returns its result.
static int where(void)
{
    memset(cwd, 0, sizeof(cwd));
    return rorthox_getcwd(cwd, sizeof(cwd));
}

// chdir(path) must return want; the current directory is then expect (it is not read when expect is NULL).
static void go(const char *what, const char *path, int want, const char *expect)
{
    int res = rorthox_chdir(path);
    int n = where();
    bool ok = res == want && (!expect || (n == (int)strlen(expect) + 1 && same(cwd, expect)));
    if (ok)
    {
        tap_ok(true, what);
        return;
    }
    tap_fail(what, "wrong result or directory");
    tap_note("chdir", res);
    tap_note_string("cwd", n, cwd);
}

// getcwd(buf, size) must return want and write nothing into the first <watch> bytes of buf.
static void bad_getcwd(const char *what, char *buf, unsigned int size, int want, unsigned int watch)
{
    if (watch)
        memset(buf, MARK, watch);
    int res = rorthox_getcwd(buf, size);
    bool clean = true;
    for (unsigned int i = 0; i < watch; i++)
        if ((unsigned char)buf[i] != MARK)
            clean = false;
    if (res == want && clean)
    {
        tap_ok(true, what);
        return;
    }
    tap_fail(what, "wrong result or buffer written");
    tap_note("getcwd", res);
}

static int tree(void)
{
    char *buf = malloc(4096), *far = malloc(300);
    char *rest = malloc(64);
    if (!buf || !far || !rest)
    {
        tap_fail("allocate", "malloc failed");
        return tap_done();
    }
    int n = where();
    tap_ok(n == 4 && same(cwd, "0:/"), "the first program starts in the root");

    go("absolute", "0:/SUB", 0, "0:/SUB");
    go("relative", "DEEP", 0, "0:/SUB/DEEP");
    go("dot-dot", "..", 0, "0:/SUB");
    go("dot", ".", 0, "0:/SUB");
    go("relative with a dot and a dot-dot", "./DEEP/LEAF/../LEAF", 0, "0:/SUB/DEEP/LEAF");
    go("two levels up", "../..", 0, "0:/SUB");
    go("from the root of the drive", "/SUB/DEEP", 0, "0:/SUB/DEEP");
    go("absolute with a dot-dot", "0:/SUB/DEEP/../..", 0, "0:/");
    go("dot-dot above the root stays", "../../..", 0, "0:/");
    go("the root itself", "0:/", 0, "0:/");
    go("long way round", "SUB/DEEP/../DEEP/LEAF", 0, "0:/SUB/DEEP/LEAF");

    go("a file", "0:/FILE.TXT", -ENOTDIR, "0:/SUB/DEEP/LEAF");
    go("a file, relative", "../../NOTE.TXT", -ENOTDIR, "0:/SUB/DEEP/LEAF");
    go("missing in the root", "0:/NOPE", -ENOENT, "0:/SUB/DEEP/LEAF");
    go("missing, relative", "NOPE", -ENOENT, "0:/SUB/DEEP/LEAF");
    go("missing below a directory", "../NOPE/X", -ENOENT, "0:/SUB/DEEP/LEAF");
    go("empty path", "", -EINVARG, "0:/SUB/DEEP/LEAF");
    go("trailing slash", "..//", -EINVARG, "0:/SUB/DEEP/LEAF");
    go("empty component", "0:/SUB//DEEP", -EINVARG, "0:/SUB/DEEP/LEAF");
    go("NULL", 0, -EFAULT, "0:/SUB/DEEP/LEAF");
    go("kernel address", (const char *)0x100000, -EFAULT, "0:/SUB/DEEP/LEAF");
    memset(far, 'a', 300);
    go("no NUL in 300 bytes", far, -EINVARG, "0:/SUB/DEEP/LEAF");
    go("back to the root", "0:/", 0, "0:/");

    // getcwd, from 0:/SUB/DEEP
    go("below the root", "SUB/DEEP", 0, "0:/SUB/DEEP");
    unsigned int len = strlen("0:/SUB/DEEP");
    bad_getcwd("size 0", buf, 0, -EINVARG, 16);
    bad_getcwd("size one short of the NUL", buf, len, -ERANGE, 16);
    bad_getcwd("size 1", buf, 1, -ERANGE, 16);
    bad_getcwd("NULL buffer", 0, 64, -EFAULT, 0);
    bad_getcwd("kernel buffer", (char *)0x100000, 64, -EFAULT, 0);
    // an unowned buffer is -EFAULT even when the size is too small for the answer: the pointer is checked first
    bad_getcwd("NULL buffer, size below the length", 0, len, -EFAULT, 0);
    bad_getcwd("kernel buffer, size 1", (char *)0x100000, 1, -EFAULT, 0);
    bad_getcwd("read-only buffer", (char *)"read-only 0123456789 0123456789 0123456789", 40, -EFAULT, 0);
    // all size bytes must be writable, also the ones the answer does not use: 64 owned bytes, size 65
    bad_getcwd("buffer 1 byte too short for its size", rest, 65, -EFAULT, 64);
    memset(buf, MARK, 32);
    int res = rorthox_getcwd(buf, len + 1);
    tap_ok(res == (int)len + 1 && same(buf, "0:/SUB/DEEP"), "exact fit: length with the NUL, text right");
    memset(buf, MARK, 32);
    res = rorthox_getcwd(buf, 32);
    bool tail = true;
    for (unsigned int i = len + 1; i < 32; i++)
        if ((unsigned char)buf[i] != MARK)
            tail = false;
    tap_ok(res == (int)len + 1 && same(buf, "0:/SUB/DEEP") && tail, "bigger buffer: same result, the rest untouched");
    n = where();
    tap_ok(n == (int)len + 1 && same(cwd, "0:/SUB/DEEP"), "no refusal changed the directory");
    return tap_done();
}

int main(int argc, char **argv)
{
    if (argc == 3 && same(argv[1], "inherit"))
    {
        int n = where();
        tap_ok(n == (int)strlen(argv[2]) + 1 && same(cwd, argv[2]), "a program started from the shell begins in its current directory");
        tap_note_string("cwd", n, cwd);
        return tap_done();
    }
    return tree();
}
