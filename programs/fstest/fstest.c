#include "rorthox.h"
#include "stdio.h"
#include "string.h"

static int zero_tail(const char *s, int size)
{
    int i = 0;
    while (i < size && s[i]) i++;
    if (i == size) return 0;
    while (i < size) if (s[i++]) return 0;
    return 1;
}

int main(int argc, char **argv)
{
    if (argc != 4 || strncmp(argv[1], "list", 5) != 0)
    {
        printf("fstest: use list path expected-count\n");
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
