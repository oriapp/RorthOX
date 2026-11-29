#include "rorthox.h"
#include "stdio.h"
#include "string.h"
#include "stdlib.h"
#include "memory.h"

static int zero_tail(const char *s, int size)
{
    int i = 0;
    while (i < size && s[i]) i++;
    if (i == size) return 0;
    while (i < size) if (s[i++]) return 0;
    return 1;
}

static int bad_cases, bad_failed;

// One call that must give -EINVARG and leave the size bytes at watch as they were.
static void bad(const char *what, const char *path, uint32_t cursor, void *out, unsigned char *watch, int size)
{
    for (int i = 0; i < size; i++) watch[i] = 0xA5;
    int res = rorthox_readdir(path, cursor, out);
    int written = 0;
    for (int i = 0; i < size; i++) if (watch[i] != 0xA5) written = 1;
    bad_cases++;
    if (res != -EINVARG || written)
    {
        printf("fstest: bad FAIL %s cursor %i result %i%s\n", what, cursor, res, written ? " wrote" : "");
        bad_failed++;
    }
}

// bad dir: bad output and path pointers, at cursor 0 and at the end of dir. At the end a good
// call returns 0 and writes nothing, so there only the pointer checks can refuse the call.
static int bad_mode(const char *dir)
{
    struct rorthox_dirent out;
    unsigned char *mine = (unsigned char *)&out;
    uint32_t end = 0;
    int next, calls = 0;
    while ((next = rorthox_readdir(dir, end, &out)) > 0 && ++calls < 65536) end = next;
    char *p = malloc(4096), *q = malloc(4096), *path = malloc(300), *small = malloc(279);
    int n = strlen(dir);
    if (next != 0 || !end || !p || !q || !path || !small || n > 64)
    {
        printf("fstest: bad FAIL setup %i\n", next);
        return 1;
    }
    free(q);   // the page after p is no longer the program's
    memcpy(path, "0:/", 3);
    memset(path + 3, 'a', 297);   // no NUL in 300 owned bytes
    for (int c = 0; c < 2; c++)
    {
        uint32_t k = c ? end : 0;
        bad("NULL output", dir, k, 0, 0, 0);
        bad("kernel output", dir, k, (void *)0x100000, 0, 0);
        bad("read-only output", dir, k, (void *)"read-only", 0, 0);
        bad("output 1 byte past an allocation", dir, k, small, (unsigned char *)small, 279);
        bad("output across a freed page", dir, k, p + 4096 - 140, (unsigned char *)p + 4096 - 140, 140);
        bad("NULL path", 0, k, &out, mine, sizeof(out));
        bad("kernel path", (const char *)0x100000, k, &out, mine, sizeof(out));
        bad("path without NUL in 260 bytes", path, k, &out, mine, sizeof(out));
        memcpy(p + 4096 - n, (void *)dir, n);
        bad("path unterminated at a freed page", p + 4096 - n, k, &out, mine, sizeof(out));
    }
    if (bad_failed) return 1;
    printf("fstest: bad %i cases PASS\n", bad_cases);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 3 && strncmp(argv[1], "bad", 4) == 0)
    {
        return bad_mode(argv[2]);
    }
    if (argc != 4 || strncmp(argv[1], "list", 5) != 0)
    {
        printf("fstest: use list path expected-count, or bad path\n");
        return 1;
    }
    int expected = 0;
    uint32_t cursor = 0;
    int count = 0;
    if (!argv[3][0]) goto fail;
    for (const char *p = argv[3]; *p; p++)
    {
        if (!isdigit(*p) || expected > 6553) goto fail;
        expected = expected * 10 + (*p - '0');
        if (expected > 65536) goto fail;
    }
    for (;;)
    {
        struct rorthox_dirent out;
        unsigned char *bytes = (unsigned char *)&out;
        for (unsigned int i = 0; i < sizeof(out); i++) bytes[i] = 0xA5;
        int next = rorthox_readdir(argv[2], cursor, &out);
        if (next <= 0)
        {
            for (unsigned int i = 0; i < sizeof(out); i++)
            {
                if (bytes[i] != 0xA5) goto fail;
            }
            if (next < 0 || count != expected) goto fail;
            printf("fstest: list %i PASS\n", count);
            return 0;
        }
        if ((uint32_t)next <= cursor || next > 65536 || out.attributes > 255 ||
            ((out.attributes & 0x10) && out.filesize) ||
            !zero_tail(out.name, sizeof(out.name)) || !zero_tail(out.short_name, sizeof(out.short_name)) ||
            out.reserved[0] || out.reserved[1] || out.reserved[2]) goto fail;
        printf("entry %i %i %i %s | %s\n", next, out.filesize, out.attributes, out.name, out.short_name);
        cursor = next;
        count++;
    }
fail:
    printf("fstest: list FAIL count %i expected %i\n", count, expected);
    return 1;
}
