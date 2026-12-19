/*
 * Fuzz target for the environment block (scripts/fuzz.sh, docs/development.md): the kernel's check
 * (kernel/task/environment.c) and the user library's (programs/stdlib/src/environment.c), which
 * are written apart. An input is two bytes of block length (little endian, cut to the input), the
 * block, then calls made of the NUL-separated strings of the rest: unsetenv(name) for a string that
 * starts with '-' (the '-' dropped), else setenv(name, value) with the next string as the value.
 * The block has exactly its own size on the C heap, so a read past it is a sanitizer report.
 *
 * Checked on top of what the sanitizers report: both checks give the same verdict (0 or -EINVARG)
 * on the block. A valid block is what the library's start code takes; after every call the
 * library's block passes both checks again, a setenv that returned 0 left getenv(name) = value,
 * an unsetenv that returned 0 left no name, and a refused call changed nothing.
 */
#include "host.h"
#include "status.h"
#include "config.h"
#include "task/environment.h"

void abort(void) __attribute__((noreturn));
void *malloc(unsigned long size);
void free(void *ptr);

int rorthox_environment_check(const char *block, unsigned int length);
void rorthox_environment_load(void);
const char *rorthox_environment(unsigned int *length);
char *getenv(const char *name);
int setenv(const char *name, const char *value);
int unsetenv(const char *name);

static const unsigned char *kernel_block;
static unsigned int kernel_length;

static void broken(const char *what)
{
    printf("fuzz environment: %s\n", what);
    fflush(0);
    abort();
}

// The library's start code reads the block through syscall get_environment.
int rorthox_get_environment(void *buf, unsigned int size)
{
    if (size == 0 || size < kernel_length)
    {
        return -EINVARG;
    }
    for (unsigned int i = 0; i < kernel_length; i++)
    {
        ((unsigned char *)buf)[i] = kernel_block[i];
    }
    return (int)kernel_length;
}

static int same(const char *a, const char *b)
{
    unsigned long i = 0;
    for (; a[i] && a[i] == b[i]; i++)
    {
    }
    return a[i] == b[i];
}

static int same_bytes(const char *a, const char *b, unsigned int n)
{
    for (unsigned int i = 0; i < n; i++)
    {
        if (a[i] != b[i])
        {
            return 0;
        }
    }
    return 1;
}

// Both checks on the library's block, in a heap copy of exactly its size.
static void library_valid(void)
{
    unsigned int length = 0;
    const char *block = rorthox_environment(&length);
    char *copy = length ? malloc(length) : 0;
    for (unsigned int i = 0; i < length; i++)
    {
        copy[i] = block[i];
    }
    if (environment_validate(copy, length) != 0 || rorthox_environment_check(copy, length) != 0)
    {
        broken("the library's block is no longer valid");
    }
    free(copy);
}

static char before[RORTHOX_ENVIRONMENT_SIZE];

int LLVMFuzzerTestOneInput(const unsigned char *data, unsigned long size)
{
    if (size < 2)
    {
        return 0;
    }
    unsigned long length = data[0] | (unsigned long)data[1] << 8;
    if (length > size - 2)
    {
        length = size - 2;
    }
    char *block = length ? malloc(length) : 0;
    for (unsigned long i = 0; i < length; i++)
    {
        block[i] = (char)data[2 + i];
    }
    int kernel = environment_validate(block, length);
    int user = rorthox_environment_check(block, (unsigned int)length);
    if (kernel != user || (kernel != 0 && kernel != -EINVARG))
    {
        broken("the kernel's and the library's checks differ");
    }
    if (kernel != 0)
    {
        free(block);
        return 0;
    }
    kernel_block = (const unsigned char *)block;
    kernel_length = (unsigned int)length;
    rorthox_environment_load();
    unsigned int taken = 0;
    const char *env = rorthox_environment(&taken);
    if (taken != length || !same_bytes(env, block, taken))
    {
        broken("the start code didn't take the valid block");
    }
    free(block);

    // The calls: strings from the rest of the input, each cut at a NUL (the last one ends at the input's end).
    unsigned long at = 2 + length;
    char *strings = malloc(size - at + 1);
    for (unsigned long i = at; i < size; i++)
    {
        strings[i - at] = (char)data[i];
    }
    strings[size - at] = 0;
    char *p = strings;
    char *end = strings + (size - at);
    while (p < end)
    {
        char *name = p;
        while (*p)
        {
            p++;
        }
        p++;
        char *value = p < end ? p : (char *)"";
        unsigned int old = 0;
        const char *now = rorthox_environment(&old);
        for (unsigned int i = 0; i < old; i++)
        {
            before[i] = now[i];
        }
        int res;
        if (name[0] == '-')
        {
            res = unsetenv(name + 1);
            if (res == 0 && getenv(name + 1))
            {
                broken("unsetenv left the name");
            }
        }
        else
        {
            while (p < end && *p)
            {
                p++;
            }
            p++;
            res = setenv(name, value);
            if (res == 0 && (!getenv(name) || !same(getenv(name), value)))
            {
                broken("setenv didn't leave the value");
            }
        }
        if (res != 0)
        {
            unsigned int after = 0;
            now = rorthox_environment(&after);
            if (after != old || !same_bytes(now, before, old))
            {
                broken("a refused call changed the block");
            }
        }
        library_valid();
    }
    free(strings);
    return 0;
}
