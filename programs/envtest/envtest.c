/*
 * Test program for scripts/tests/environment.sh (only copied into test images). It reports
 * through the debug log (tap.h) and ends with 0 if every check passed.
 *
 *   envtest.elf        the block syscall get_environment gives must be exactly the bytes of
 *                      0:/EXPECT.TXT and a NUL; every refusal of a bad size or buffer writes
 *                      nothing; getenv, setenv and unsetenv on the library's copy, which leave the
 *                      kernel's alone. After its plan it starts "envtest.elf child" with syscall 7.
 *   envtest.elf child  the block of a program started with syscall 7 is the same
 */
#include <stdbool.h>
#include "rorthox.h"
#include "stdlib.h"
#include "string.h"
#include "memory.h"
#include "tap.h"

#define MARK 0xA5
#define BIG 2048

static char expect[BIG];
static int expect_length;
static char got[BIG];

static bool same(const char *a, const char *b)
{
    return a && b && strncmp(a, b, BIG) == 0;
}

static bool marked(const char *buf, unsigned int from, unsigned int to)
{
    for (unsigned int i = from; i < to; i++)
        if ((unsigned char)buf[i] != MARK)
            return false;
    return true;
}

// The expected block: the bytes of 0:/EXPECT.TXT and a NUL. Returns false if it can't be read.
static bool read_expect(void)
{
    int fd = rorthox_open("0:/EXPECT.TXT", RORTHOX_FILE_READ);
    if (fd < 0)
        return false;
    int n = rorthox_read(fd, expect, BIG - 1);
    rorthox_close(fd);
    if (n <= 0)
        return false;
    expect[n] = 0;
    expect_length = n + 1;
    return true;
}

// get_environment into a marked buffer of BIG bytes: the block must be the expected one, the rest untouched.
static void kernel_block(const char *what)
{
    memset(got, MARK, BIG);
    int res = rorthox_get_environment(got, BIG);
    bool ok = res == expect_length && memcmp(got, expect, expect_length) == 0 && marked(got, expect_length, BIG);
    tap_ok(ok, what);
    if (!ok)
        tap_note("get_environment", res);
}

// get_environment(buf, size) must return want and write nothing into the first <watch> bytes of buf.
static void refused(const char *what, char *buf, unsigned int size, unsigned int watch, int want)
{
    if (watch)
        memset(buf, MARK, watch);
    int res = rorthox_get_environment(buf, size);
    bool ok = res == want && marked(buf, 0, watch);
    tap_ok(ok, what);
    if (!ok)
        tap_note("get_environment", res);
}

static void set(const char *what, const char *name, const char *value, int want)
{
    int res = setenv(name, value);
    tap_ok(res == want, what);
    if (res != want)
        tap_note("setenv", res);
}

static bool library_is(const char *block, unsigned int length)
{
    unsigned int n = 0;
    const char *env = rorthox_environment(&n);
    return n == length && memcmp((void *)env, (void *)block, length) == 0;
}

static int child(void)
{
    kernel_block("child: the block of a program started with syscall 7 is its starter's");
    tap_ok(same(getenv("PATH"), expect + 5), "child: getenv PATH");
    return tap_done();
}

static int parent(void)
{
    char *rest = malloc(64);
    char *name = malloc(64);
    char *value = malloc(1100);
    if (!rest || !name || !value)
    {
        tap_fail("allocate", "malloc failed");
        return tap_done();
    }

    kernel_block("the block is the expected one, nothing written after it");
    memset(got, MARK, BIG);
    int res = rorthox_get_environment(got, expect_length);
    tap_ok(res == expect_length && memcmp(got, expect, expect_length) == 0, "exact fit");
    refused("size one short", got, expect_length - 1, BIG, -ERANGE);
    refused("size 1", got, 1, BIG, -ERANGE);
    refused("size 0", got, 0, BIG, -EINVARG);
    refused("NULL buffer", 0, 64, 0, -EFAULT);
    refused("kernel buffer", (char *)0x100000, 64, 0, -EFAULT);
    // an unowned buffer is -EFAULT even when the size is too small for the block: the pointer is checked first
    refused("NULL buffer, size below the block", 0, expect_length - 1, 0, -EFAULT);
    refused("kernel buffer, size 1", (char *)0x100000, 1, 0, -EFAULT);
    refused("read-only buffer", (char *)"read-only 0123456789 0123456789 0123456789", 40, 0, -EFAULT);
    // all size bytes must be writable, also the ones the block doesn't use: 64 owned bytes, size 65
    refused("buffer 1 byte too short for its size", rest, 65, 64, -EFAULT);

    // The library's copy.
    tap_ok(library_is(expect, expect_length), "the library holds the same block");
    tap_ok(same(getenv("PATH"), expect + 5), "getenv PATH");
    tap_ok(!getenv("PAT") && !getenv("PATHS") && !getenv("path") && !getenv(""), "getenv of names that aren't there");
    set("setenv a new name", "FOO", "bar", 0);
    tap_ok(same(getenv("FOO"), "bar"), "getenv the new name");
    set("setenv replaces", "FOO", "baz qux", 0);
    tap_ok(same(getenv("FOO"), "baz qux") && same(getenv("PATH"), expect + 5), "getenv the new value, PATH kept");
    set("setenv an empty value", "EMPTY", "", 0);
    tap_ok(same(getenv("EMPTY"), ""), "getenv an empty value");
    set("setenv from a value in the environment", "COPY", getenv("PATH"), 0);
    tap_ok(same(getenv("COPY"), expect + 5), "getenv the copied value");

    set("empty name", "", "x", -EINVARG);
    set("name starting with a digit", "1A", "x", -EINVARG);
    set("name with a '-'", "A-B", "x", -EINVARG);
    set("name with a '='", "A=B", "x", -EINVARG);
    set("NULL name", 0, "x", -EINVARG);
    set("NULL value", "A", 0, -EINVARG);
    set("value with a control byte", "A", "x\001", -EINVARG);
    set("value with a high byte", "A", "x\xe9", -EINVARG);
    memset(name, 'N', 64);
    name[32] = 0;
    set("name of 32 characters", name, "x", -EINVARG);
    name[31] = 0;
    set("name of 31 characters", name, "x", 0);
    tap_ok(unsetenv(name) == 0 && !getenv(name), "unsetenv it");
    memset(value, 'v', 1100);
    value[1024] = 0;
    set("value of 1024 characters", "A", value, -EINVARG);

    // Full: 32 entries, or 1024 bytes. A refusal changes nothing.
    unsigned int before = 0;
    rorthox_environment(&before);
    // The entries the block came with (each ends in its NUL), then FOO, EMPTY and COPY
    int first = 3;
    for (int i = 0; i < expect_length; i++)
        first += expect[i] == 0;
    char entry[8] = "V00";
    int count = first;
    bool filled = true;
    for (; count < 32; count++)
    {
        entry[1] = (char)('0' + count / 10);
        entry[2] = (char)('0' + count % 10);
        filled = filled && setenv(entry, "1") == 0;
    }
    tap_ok(filled, "setenv up to 32 entries");
    set("a 33rd entry", "ONEMORE", "1", -ENOMEM);
    tap_ok(!getenv("ONEMORE"), "the 33rd entry isn't there");
    set("replace in a full environment", "V10", "2", 0);
    bool emptied = true;
    for (count = first; count < 32; count++)
    {
        entry[1] = (char)('0' + count / 10);
        entry[2] = (char)('0' + count % 10);
        emptied = emptied && unsetenv(entry) == 0 && !getenv(entry);
    }
    unsigned int after = 0;
    rorthox_environment(&after);
    tap_ok(emptied && after == before, "unsetenv them all");
    // Long values: fillers "Fn=" with 1023 characters (1027 bytes) until at most 2056 bytes are left,
    // then BIG with a value that fits ("BIG=", v and a NUL) but not twice ("BIG2=" needs one more).
    unsigned int room = RORTHOX_ENVIRONMENT_SIZE - before;
    char filler[4] = "F0";
    bool fillers = true;
    for (; room > 2056; room -= 1027)
    {
        value[1023] = 0;
        fillers = fillers && setenv(filler, value) == 0;
        filler[1]++;
    }
    unsigned int v = room - 5 < 1023 ? room - 5 : 1023;
    value[1023] = 'v';
    value[v] = 0;
    tap_ok(fillers, "setenv values of 1023 characters");
    set("a long value that fits", "BIG", value, 0);
    set("one more that doesn't fit ENVIRONMENT_SIZE bytes", "BIG2", value, -ENOMEM);
    tap_ok(!getenv("BIG2") && getenv("BIG") && strlen(getenv("BIG")) == (int)v, "nothing changed");
    while (filler[1] > '0')
    {
        filler[1]--;
        fillers = fillers && unsetenv(filler) == 0;
    }
    tap_ok(fillers && unsetenv("BIG") == 0 && unsetenv("FOO") == 0 && !getenv("FOO"), "unsetenv");
    tap_ok(unsetenv("NOPE") == 0, "unsetenv a name that isn't there");
    tap_ok(unsetenv("1") == -EINVARG && unsetenv("") == -EINVARG && unsetenv(0) == -EINVARG, "unsetenv a bad name");

    unsigned int length = 0;
    const char *env = rorthox_environment(&length);
    tap_ok(rorthox_environment_check(env, length) == 0, "the library's block is still valid");
    kernel_block("the kernel's block didn't change");

    int status = tap_done();
    // The child runs after this plan, so its results follow it.
    if (rorthox_system_run("envtest.elf child") < 0)
        status = 1;
    return status;
}

int main(int argc, char **argv)
{
    if (!read_expect())
    {
        tap_fail("read 0:/EXPECT.TXT", "can't read it");
        return tap_done();
    }
    if (argc == 2 && same(argv[1], "child"))
        return child();
    return parent();
}
