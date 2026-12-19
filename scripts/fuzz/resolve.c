/*
 * Fuzz target for the current-directory resolver (scripts/fuzz.sh, docs/development.md): the real
 * kernel/fs/path.c. An input is two bytes of output size (little endian, 0 to 1023), then the current
 * directory, a NUL and the path to resolve (cut at its next NUL); without a NUL the directory is
 * "0:/" and the rest is the path. Every string and the output have exactly their own size on the C
 * heap, so a read past a NUL or a write past the size is a sanitizer report.
 *
 * Checked on top of what the sanitizers report, from the rules in path.h: an error leaves an empty
 * string; a result is terminated inside the size, starts with "<digit>:/", has no "." or ".."
 * component, resolves to itself again (from "0:/" too) and needs exactly its length + 1 bytes;
 * with a normal directory and a path without "." or "..", it is the plain join; a path that
 * path_is_normal accepts resolves to itself.
 */
#include "host.h"
#include "status.h"
#include "fs/path.h"

void abort(void) __attribute__((noreturn));
void *malloc(unsigned long size);
void free(void *ptr);

#define MAX_INPUT 1200
#define BIG 2400

static void broken(const char *what)
{
    printf("fuzz resolve: %s\n", what);
    fflush(0);
    abort();
}

static unsigned long length(const char *s)
{
    unsigned long n = 0;
    while (s[n])
    {
        n++;
    }
    return n;
}

static int same(const char *a, const char *b)
{
    unsigned long i = 0;
    for (; a[i] && a[i] == b[i]; i++)
    {
    }
    return a[i] == b[i];
}

static char *copy(const unsigned char *data, unsigned long size)
{
    char *s = malloc(size + 1);
    for (unsigned long i = 0; i < size; i++)
    {
        s[i] = (char)data[i];
    }
    s[size] = 0;
    return s;
}

static int dot_component(const char *s)
{
    unsigned long start = 0;
    for (unsigned long i = 0;; i++)
    {
        if (s[i] && s[i] != '/')
        {
            continue;
        }
        unsigned long n = i - start;
        if ((n == 1 && s[start] == '.') || (n == 2 && s[start] == '.' && s[start + 1] == '.'))
        {
            return 1;
        }
        if (!s[i])
        {
            return 0;
        }
        start = i + 1;
    }
}

static int absolute(const char *s)
{
    return s[0] >= '0' && s[0] <= '9' && s[1] == ':' && s[2] == '/';
}

// path_resolve into a heap block of exactly <size> bytes; the result in *res, the block returned
// (NULL for size 0).
static char *resolve(const char *cwd, const char *path, unsigned long size, int *res)
{
    char *out = malloc(size ? size : 1);
    out[0] = 0x5A;
    *res = path_resolve(cwd, path, out, size);
    if (!size)
    {
        if (*res != -EINVARG || (unsigned char)out[0] != 0x5A)
        {
            broken("size 0 is not refused untouched");
        }
        free(out);
        return 0;
    }
    if (*res != 0 && (*res != -EINVARG || out[0]))
    {
        broken("an error is not -EINVARG with an empty string");
    }
    unsigned long n = 0;
    while (n < size && out[n])
    {
        n++;
    }
    if (n == size)
    {
        broken("the output is not terminated inside its size");
    }
    return out;
}

int LLVMFuzzerTestOneInput(const unsigned char *data, unsigned long size);

int LLVMFuzzerTestOneInput(const unsigned char *data, unsigned long size)
{
    if (size < 2)
    {
        return 0;
    }
    unsigned long out_size = (data[0] | (unsigned long)data[1] << 8) & 0x3FF;
    data += 2;
    size -= 2;
    if (size > MAX_INPUT)
    {
        size = MAX_INPUT;
    }
    unsigned long nul = 0;
    while (nul < size && data[nul])
    {
        nul++;
    }
    char *cwd;
    char *path;
    if (nul == size)
    {
        cwd = copy((const unsigned char *)"0:/", 3);
        path = copy(data, size);
    }
    else
    {
        cwd = copy(data, nul);
        unsigned long end = nul + 1;
        while (end < size && data[end])
        {
            end++;
        }
        path = copy(data + nul + 1, end - nul - 1);
    }

    int res;
    char *out = resolve(cwd, path, out_size, &res);
    int full_res;
    char *full = resolve(cwd, path, BIG, &full_res);
    if (full_res == 0)
    {
        unsigned long n = length(full);
        if (!absolute(full) || dot_component(full + 3))
        {
            broken("a result is not absolute or keeps a . or .. component");
        }
        if (out_size && (res == 0) != (n + 1 <= out_size))
        {
            broken("a result does not need exactly its length + 1 bytes");
        }
        if (res == 0 && !same(out, full))
        {
            broken("two sizes that fit give different results");
        }
        const char *dirs[] = {cwd, "0:/"};
        for (int d = 0; d < 2; d++)
        {
            int again_res;
            char *again = resolve(dirs[d], full, n + 1, &again_res);
            if (again_res != 0 || !same(again, full))
            {
                broken("a result does not resolve to itself");
            }
            free(again);
        }
        if (path_is_normal(cwd) && !dot_component(absolute(path) ? path + 3 : path))
        {
            // the plain join: the path, "<drive>:" and the path, or the directory, '/' and the path
            char *join = malloc(length(cwd) + length(path) + 3);
            unsigned long j = 0;
            const char *parts[3] = {path, 0, 0};
            if (!absolute(path) && path[0] == '/')
            {
                join[j++] = cwd[0];
                join[j++] = ':';
            }
            else if (!absolute(path))
            {
                parts[0] = cwd;
                parts[1] = cwd[3] ? "/" : "";
                parts[2] = path;
            }
            for (int p = 0; p < 3 && parts[p]; p++)
            {
                for (const char *c = parts[p]; *c; c++)
                {
                    join[j++] = *c;
                }
            }
            join[j] = 0;
            if (!same(join, full))
            {
                broken("a path without . or .. is not the plain join");
            }
            free(join);
        }
    }
    else if (path[0] && absolute(cwd))
    {
        broken("a path that should fit 2,400 bytes is refused");
    }
    if (path_is_normal(path))
    {
        int normal_res;
        char *normal = resolve("0:/", path, BIG, &normal_res);
        if (normal_res != 0 || !same(normal, path))
        {
            broken("a normal path does not resolve to itself");
        }
        free(normal);
    }
    free(out);
    free(full);
    free(cwd);
    free(path);
    return 0;
}
