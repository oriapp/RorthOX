/*
 * Host check for scripts/tests/environment-block.sh: the kernel's environment_validate and
 * environment_default (kernel/task/environment.c) and the user library's own check and its getenv,
 * setenv and unsetenv (programs/stdlib/src/environment.c, built on its own with "user_" in front of
 * every symbol, like strtok.sh does), with the address and undefined-behaviour sanitizers. Every
 * block is passed in a heap buffer of exactly its length, so a read past it is a sanitizer report.
 *
 *   host-environment-block <default PATH> <seed> <count>
 *
 *  1. table:   fixed blocks with their verdict (docs/processes.md "Environment"): empty, one and two
 *              entries, exactly ENVIRONMENT_SIZE bytes and one more, 32 and 33 entries, bad names
 *              (empty, a digit first, '-', a space, 31 and 32 characters), control, DEL and high
 *              bytes in a value, a '=' in a value, duplicate names, a missing last NUL, bytes after
 *              it, an empty entry. Both checks must give the verdict.
 *  2. default: environment_default writes "PATH=<default PATH>" and its NUL (the argument is the
 *              DEFAULT_PATH make wrote to the header this was built with), fits exactly, refuses one
 *              byte less and NULL without writing, and both checks accept it.
 *  3. library: the start code takes a valid block from the kernel and refuses a bad one; then
 *              <count> random setenv and unsetenv calls from <seed> against a model of the rules:
 *              the same result, getenv agrees for every name, and the library's block passes both
 *              checks after every call.
 *  4. random:  <count> random blocks, mostly near the rules; both checks must agree, and some of
 *              them must be valid and some not.
 *
 * Prints "  <part>: <n> checks, <failed> failed" per part.
 */
#include "host.h"
#include "status.h"
#include "config.h"
#include "rorthox/environment.h"
#include "task/environment.h"

void *malloc(unsigned long size);
void free(void *ptr);
void *memcpy(void *dest, const void *src, unsigned long n);
void *memset(void *s, int c, unsigned long n);
int memcmp(const void *a, const void *b, unsigned long n);
unsigned long strlen(const char *s);
int strcmp(const char *a, const char *b);
long strtol(const char *s, char **end, int base);

int user_rorthox_environment_check(const char *block, unsigned int length);
void user_rorthox_environment_load(void);
const char *user_rorthox_environment(unsigned int *length);
char *user_getenv(const char *name);
int user_setenv(const char *name, const char *value);
int user_unsetenv(const char *name);

static int checks;
static int failed;

static void expect(int ok, const char *part, const char *what, long detail)
{
    checks++;
    if (!ok && ++failed <= 30)
    {
        printf("  FAIL %s: %s (%ld)\n", part, what, detail);
    }
}

static void part_done(const char *part, int checks_before, int failed_before)
{
    printf("  %s: %d checks, %d failed\n", part, checks - checks_before, failed - failed_before);
}

// Both checks on <length> bytes of <bytes> in a heap buffer of exactly that size.
static void both(const char *bytes, unsigned int length, int *kernel, int *user)
{
    char *block = length ? malloc(length) : 0;
    if (length)
    {
        memcpy(block, bytes, length);
    }
    *kernel = environment_validate(block, length);
    *user = user_rorthox_environment_check(block, length);
    free(block);
}

static void table_case(const char *what, const char *bytes, unsigned int length, int want)
{
    int kernel, user;
    both(bytes, length, &kernel, &user);
    expect(kernel == want, "table kernel", what, kernel);
    expect(user == want, "table library", what, user);
}

static char big[2 * RORTHOX_ENVIRONMENT_SIZE];

// Entries "Ann=" with values of 'x' characters (at most 1023) filling exactly <length> bytes of big,
// <length> at least 5; returns the length.
static unsigned int filled(unsigned int length)
{
    unsigned int at = 0;
    for (int i = 0; at < length; i++)
    {
        unsigned int left = length - at;
        // the longest entry is 1028 bytes; leave at least 5 for the next one
        unsigned int size = left;
        if (left > 1028)
        {
            size = left - 5 < 1028 ? left - 5 : 1028;
        }
        memcpy(big + at, "A00=", 4);
        big[at + 1] = (char)('0' + i / 10);
        big[at + 2] = (char)('0' + i % 10);
        memset(big + at + 4, 'x', size - 5);
        big[at + size - 1] = 0;
        at += size;
    }
    return at;
}

// <count> entries "Vnn=1" into big; returns the length.
static unsigned int entries(int count)
{
    unsigned int at = 0;
    for (int i = 0; i < count; i++)
    {
        memcpy(big + at, "V00=1", 6);
        big[at + 1] = (char)('0' + i / 10);
        big[at + 2] = (char)('0' + i % 10);
        at += 6;
    }
    return at;
}

#define CASE(what, text, want) table_case(what, text, sizeof(text) - 1, want)

static void table(void)
{
    int c = checks, f = failed;
    int kernel, user;
    kernel = environment_validate(0, 0);
    user = user_rorthox_environment_check(0, 0);
    expect(kernel == 0 && user == 0, "table", "NULL, length 0 is empty", kernel * 100 + user);
    kernel = environment_validate(0, 4);
    user = user_rorthox_environment_check(0, 4);
    expect(kernel == -EINVARG && user == -EINVARG, "table", "NULL, length 4", kernel * 100 + user);
    CASE("empty", "", 0);
    CASE("one entry", "A=b\0", 0);
    CASE("empty value", "A=\0", 0);
    CASE("two entries", "PATH=0:/bin/;0:/\0HOME=0:/\0", 0);
    CASE("all name characters", "abc_XYZ_09=1\0_=2\0", 0);
    CASE("printable value", "A= !~\"#$%&'()*+,-./09:;<=>?@AZ[\\]^_`az{|}\0", 0);
    CASE("'=' in a value", "A=b=c\0", 0);
    CASE("names that share a start", "A=1\0AB=2\0", 0);
    CASE("names that share a start, other order", "AB=1\0A=2\0", 0);
    CASE("names differing in case", "a=1\0A=2\0", 0);
    CASE("name of 31 characters", "ABCDEFGHIJKLMNOPQRSTUVWXYZABCDE=1\0", 0);
    CASE("name of 32 characters", "ABCDEFGHIJKLMNOPQRSTUVWXYZABCDEF=1\0", -EINVARG);
    CASE("empty name", "=b\0", -EINVARG);
    CASE("name starting with a digit", "1A=b\0", -EINVARG);
    CASE("'-' in a name", "A-B=c\0", -EINVARG);
    CASE("space in a name", "A B=c\0", -EINVARG);
    CASE("no '='", "AB\0", -EINVARG);
    CASE("control byte in a value", "A=b\001\0", -EINVARG);
    CASE("tab in a value", "A=\tb\0", -EINVARG);
    CASE("DEL in a value", "A=b\177\0", -EINVARG);
    CASE("high byte in a value", "A=b\351\0", -EINVARG);
    CASE("high byte in a name", "A\351=b\0", -EINVARG);
    CASE("duplicate name", "A=1\0A=2\0", -EINVARG);
    CASE("duplicate name, not next to it", "A=1\0B=2\0C=3\0B=4\0", -EINVARG);
    CASE("missing last NUL", "A=b", -EINVARG);
    CASE("missing last NUL after an entry", "A=b\0C=d", -EINVARG);
    CASE("bytes after the last NUL", "A=b\0x", -EINVARG);
    CASE("empty entry at the end", "A=b\0\0", -EINVARG);
    CASE("empty entry first", "\0A=b\0", -EINVARG);
    CASE("only a NUL", "\0", -EINVARG);
    table_case("exactly ENVIRONMENT_SIZE bytes", big, filled(RORTHOX_ENVIRONMENT_SIZE), 0);
    table_case("ENVIRONMENT_SIZE + 1 bytes", big, filled(RORTHOX_ENVIRONMENT_SIZE + 1), -EINVARG);
    table_case("32 entries", big, entries(32), 0);
    table_case("33 entries", big, entries(33), -EINVARG);
    part_done("table", c, f);
}

static void defaults(const char *path)
{
    int c = checks, f = failed;
    char want[RORTHOX_ENVIRONMENT_SIZE + 8];
    unsigned int n = (unsigned int)strlen(path);
    memcpy(want, "PATH=", 5);
    memcpy(want + 5, path, n + 1);
    int length = (int)n + 6;
    char *out = malloc((unsigned long)length);
    memset(out, 0x5A, (unsigned long)length);
    int res = environment_default(out, (unsigned long)length);
    expect(res == length && memcmp(out, want, (unsigned long)length) == 0, "default", "PATH=<DEFAULT_PATH> and a NUL, exact fit", res);
    int kernel, user;
    both(out, (unsigned int)length, &kernel, &user);
    expect(kernel == 0 && user == 0, "default", "both checks accept it", kernel * 100 + user);
    memset(out, 0x5A, (unsigned long)length);
    res = environment_default(out, (unsigned long)length - 1);
    int untouched = 1;
    for (int i = 0; i < length; i++)
    {
        untouched = untouched && (unsigned char)out[i] == 0x5A;
    }
    expect(res == -EINVARG && untouched, "default", "one byte short: refused, nothing written", res);
    expect(environment_default(0, RORTHOX_ENVIRONMENT_SIZE) == -EINVARG, "default", "NULL", 0);
    char *full = malloc(RORTHOX_ENVIRONMENT_SIZE);
    res = environment_default(full, RORTHOX_ENVIRONMENT_SIZE);
    expect(res == length && memcmp(full, want, (unsigned long)length) == 0, "default", "into a process's whole buffer", res);
    free(full);
    free(out);
    part_done("default", c, f);
}

static unsigned int rng;

static unsigned int next(void)
{
    rng = rng * 1103515245u + 12345u;
    return (rng >> 8) & 0xFFFFFF;
}

static unsigned int below(unsigned int n)
{
    return next() % n;
}

// The kernel's block as the library's start code reads it (syscall get_environment).
static const char *kernel_block;
static int kernel_length;

int user_rorthox_get_environment(void *buf, unsigned int size)
{
    if (size == 0 || size < (unsigned int)kernel_length || kernel_length < 0)
    {
        return kernel_length < 0 ? kernel_length : -EINVARG;
    }
    memcpy(buf, kernel_block, (unsigned long)kernel_length);
    return kernel_length;
}

#define NAMES 44
static char names[NAMES][40];
static char model_values[NAMES][RORTHOX_ENVIRONMENT_VALUE_MAX + 2];
static int model_set[NAMES];

static int name_valid(const char *name)
{
    unsigned int n = (unsigned int)strlen(name);
    if (n < 1 || n > RORTHOX_ENVIRONMENT_NAME_MAX)
    {
        return 0;
    }
    for (unsigned int i = 0; i < n; i++)
    {
        char ch = name[i];
        int ok = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || ch == '_' || (i > 0 && ch >= '0' && ch <= '9');
        if (!ok)
        {
            return 0;
        }
    }
    return 1;
}

static int value_valid(const char *value)
{
    unsigned int n = (unsigned int)strlen(value);
    for (unsigned int i = 0; i < n; i++)
    {
        if ((unsigned char)value[i] < 0x20 || (unsigned char)value[i] > 0x7E)
        {
            return 0;
        }
    }
    return n <= RORTHOX_ENVIRONMENT_VALUE_MAX;
}

static unsigned int model_bytes(int except)
{
    unsigned int total = 0;
    for (int i = 0; i < NAMES; i++)
    {
        if (model_set[i] && i != except)
        {
            total += (unsigned int)(strlen(names[i]) + strlen(model_values[i]) + 2);
        }
    }
    return total;
}

static int model_count(void)
{
    int count = 0;
    for (int i = 0; i < NAMES; i++)
    {
        count += model_set[i];
    }
    return count;
}

// What setenv(names[i], value) must return, by the rules.
static int setenv_want(int i, const char *value)
{
    if (!name_valid(names[i]) || !value_valid(value))
    {
        return -EINVARG;
    }
    if (!model_set[i] && model_count() >= RORTHOX_ENVIRONMENT_ENTRIES)
    {
        return -ENOMEM;
    }
    if (model_bytes(i) + strlen(names[i]) + strlen(value) + 2 > RORTHOX_ENVIRONMENT_SIZE)
    {
        return -ENOMEM;
    }
    return 0;
}

// After every call: getenv agrees with the model for every name, and the block passes both checks.
static void library_agrees(long step)
{
    for (int i = 0; i < NAMES; i++)
    {
        const char *got = user_getenv(names[i]);
        int ok = model_set[i] ? got && strcmp(got, model_values[i]) == 0 : !got;
        expect(ok, "library", names[i], step);
    }
    unsigned int length = 0;
    const char *block = user_rorthox_environment(&length);
    int kernel, user;
    both(block, length, &kernel, &user);
    expect(kernel == 0 && user == 0 && length == model_bytes(-1), "library", "block valid, length as the model", (long)length);
}

static void library(unsigned int seed, int count)
{
    int c = checks, f = failed;
    unsigned int length = 0;
    // A bad block from the kernel is dropped whole, a valid one taken.
    kernel_block = "A=b";
    kernel_length = 3;
    user_rorthox_environment_load();
    user_rorthox_environment(&length);
    expect(length == 0 && !user_getenv("A"), "library", "a block without its last NUL is dropped", (long)length);
    kernel_length = -EINVARG;
    user_rorthox_environment_load();
    user_rorthox_environment(&length);
    expect(length == 0, "library", "an error from the kernel leaves it empty", (long)length);
    static const char start[] = "PATH=0:/bin/;0:/\0N1=one\0";
    kernel_block = start;
    kernel_length = sizeof(start) - 1;
    user_rorthox_environment_load();
    const char *block = user_rorthox_environment(&length);
    expect(length == sizeof(start) - 1 && memcmp(block, start, sizeof(start) - 1) == 0, "library", "the kernel's block is taken", (long)length);

    for (int i = 0; i < NAMES; i++)
    {
        int n = 1 + i % 9;
        for (int j = 0; j < n; j++)
        {
            names[i][j] = (char)('A' + (i * 7 + j) % 26);
        }
        names[i][n] = 0;
        model_set[i] = 0;
    }
    memcpy(names[0], "PATH", 5);
    memcpy(names[1], "N1", 3);
    memcpy(names[NAMES - 1], "", 1);
    memcpy(names[NAMES - 2], "9X", 3);
    memcpy(names[NAMES - 3], "A-B", 4);
    memcpy(names[NAMES - 4], "ABCDEFGHIJKLMNOPQRSTUVWXYZABCDEF", 33);
    memcpy(names[NAMES - 5], "ABCDEFGHIJKLMNOPQRSTUVWXYZ_BCDE", 32);
    model_set[0] = 1;
    memcpy(model_values[0], "0:/bin/;0:/", 12);
    model_set[1] = 1;
    memcpy(model_values[1], "one", 4);
    library_agrees(0);

    int outcomes[3] = {0, 0, 0};
    rng = seed;
    static char value[RORTHOX_ENVIRONMENT_VALUE_MAX + 2];
    for (int step = 1; step <= count; step++)
    {
        int i = (int)below(NAMES);
        int unset = below(4) == 0;
        int want, res;
        if (unset)
        {
            want = name_valid(names[i]) ? 0 : -EINVARG;
            res = user_unsetenv(names[i]);
            if (want == 0)
            {
                model_set[i] = 0;
            }
        }
        else
        {
            unsigned int n = below(8) == 0 ? below(RORTHOX_ENVIRONMENT_VALUE_MAX + 2) : below(60);
            for (unsigned int j = 0; j < n; j++)
            {
                value[j] = (char)(0x20 + below(0x5F));
            }
            if (n && below(30) == 0)
            {
                value[below(n)] = (char)(below(2) ? 0x7F : 0x01);
            }
            value[n] = 0;
            want = setenv_want(i, value);
            // Half the time the value comes from inside the library's own block.
            const char *from = value;
            if (want == 0 && below(2) == 0)
            {
                int k = (int)below(NAMES);
                if (model_set[k])
                {
                    from = user_getenv(names[k]);
                    memcpy(value, model_values[k], strlen(model_values[k]) + 1);
                    want = setenv_want(i, value);
                }
            }
            res = user_setenv(names[i], from);
            if (want == 0)
            {
                model_set[i] = 1;
                memcpy(model_values[i], value, strlen(value) + 1);
            }
        }
        expect(res == want, "library", unset ? "unsetenv result" : "setenv result", (long)step);
        outcomes[want == 0 ? 0 : (want == -EINVARG ? 1 : 2)]++;
        library_agrees(step);
    }
    printf("  library results: %d done, %d -EINVARG, %d -ENOMEM\n", outcomes[0], outcomes[1], outcomes[2]);
    expect(outcomes[0] > 0 && outcomes[1] > 0 && outcomes[2] > 0, "library", "every result came up", (long)outcomes[2]);
    expect(user_setenv(0, "x") == -EINVARG && user_setenv("A", 0) == -EINVARG && user_unsetenv(0) == -EINVARG && !user_getenv(0),
           "library", "NULL arguments", 0);
    part_done("library", c, f);
}

static void random_blocks(unsigned int seed, int count)
{
    int c = checks, f = failed;
    static const char name_chars[] = "AZaz_09=-. \351";
    int valid = 0, invalid = 0;
    rng = seed ^ 0x5EED;
    for (int step = 0; step < count; step++)
    {
        unsigned int at = 0;
        unsigned int n = below(36);
        if (below(4) == 0)
        {
            n = 31 + below(4);
        }
        for (unsigned int e = 0; e < n && at < RORTHOX_ENVIRONMENT_SIZE + 40; e++)
        {
            unsigned int name = below(10) == 0 ? below(34) : 1 + below(3);
            for (unsigned int j = 0; j < name; j++)
            {
                // Mostly letters, from a few, so that names repeat.
                big[at++] = below(12) ? (char)('A' + below(4)) : name_chars[below(sizeof(name_chars) - 1)];
            }
            if (below(30))
            {
                big[at++] = '=';
            }
            unsigned int value = below(12) == 0 ? below(RORTHOX_ENVIRONMENT_SIZE + 4) : below(20);
            for (unsigned int j = 0; j < value && at < sizeof(big) - 2; j++)
            {
                big[at++] = below(200) ? (char)(0x20 + below(0x5F)) : (char)below(256);
            }
            big[at++] = 0;
        }
        if (at && below(20) == 0)
        {
            at--;
        }
        if (below(20) == 0)
        {
            big[at++] = (char)below(256);
        }
        int kernel, user;
        both(big, at, &kernel, &user);
        expect(kernel == user && (kernel == 0 || kernel == -EINVARG), "random", "both checks agree", (long)step);
        if (kernel == 0)
        {
            valid++;
        }
        else
        {
            invalid++;
        }
    }
    expect(valid > count / 20 && invalid > count / 20, "random", "some valid, some not", (long)valid);
    printf("  random blocks: %d valid, %d refused\n", valid, invalid);
    part_done("random", c, f);
}

int main(int argc, char **argv)
{
    if (argc != 4)
    {
        printf("usage: host-environment-block <default PATH> <seed> <count>\n");
        return 2;
    }
    unsigned int seed = (unsigned int)strtol(argv[2], 0, 10);
    int count = (int)strtol(argv[3], 0, 10);
    table();
    defaults(argv[1]);
    library(seed, count);
    random_blocks(seed, count);
    printf("environment-block host check: %d of %d checks failed\n", failed, checks);
    return failed ? 1 : 0;
}
