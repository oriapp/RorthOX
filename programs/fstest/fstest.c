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

int bad_stack(int command, unsigned int sp);

static int open_long_test(void)
{
    int fd = 0, failed = 1;
    int handles[RORTHOX_FILE_MAX_OPEN] = {0};
    char path[260], unterminated[260], text[9] = {0};
    char *span = 0;
    unsigned int *operands = 0;
    struct rorthox_file_stat stat;
#define EXPECT(test, label) do { if (!(test)) { printf("fstest: open-long FAIL %s\n", label); goto out; } } while (0)
    fd = rorthox_open_long("0:/Mixed.txt", RORTHOX_FILE_WRITE);
    if (fd < 1 || fd > RORTHOX_FILE_MAX_OPEN)
    {
        printf("fstest: open-long FAIL initial handle %i\n", fd);
        goto out;
    }
    EXPECT(fd == 1, "first handle");
    EXPECT(rorthox_write(fd, "mixed", 5) == 5 && rorthox_close(fd) == 0, "mixed write");
    fd = 0;
    EXPECT(rorthox_open("0:/Long created name.txt", RORTHOX_FILE_WRITE) == -EINVARG, "legacy long name");
    EXPECT(rorthox_open("0:/full/NEW.TXT", RORTHOX_FILE_WRITE) == -ENOSPC, "legacy full directory");
    fd = rorthox_open_long("0:/Long created name.txt", RORTHOX_FILE_WRITE);
    EXPECT(fd == 1 && rorthox_write(fd, "data", 4) == 4 && rorthox_close(fd) == 0, "long create");
    fd = rorthox_open_long("0:/Long created name.txt", RORTHOX_FILE_APPEND);
    EXPECT(fd == 1 && rorthox_seek(fd, 0, RORTHOX_SEEK_SET) == 0, "append seek");
    EXPECT(rorthox_write(fd, "more", 4) == 4 && rorthox_stat(fd, &stat) == 0 && stat.filesize == 8, "append EOF/stat");
    EXPECT(rorthox_close(fd) == 0, "append close");
    fd = rorthox_open_long("0:/Long created name.txt", RORTHOX_FILE_READ);
    EXPECT(fd == 1 && rorthox_read(fd, text, 8) == 8 && strncmp(text, "datamore", 8) == 0, "long read");
    EXPECT(rorthox_seek(fd, -4, RORTHOX_SEEK_END) == 4 && rorthox_read(fd, text, 4) == 4 && strncmp(text, "more", 4) == 0, "long seek");
    EXPECT(rorthox_close(fd) == 0, "read close");
    fd = rorthox_open_long("0:/Long created name.txt", RORTHOX_FILE_WRITE);
    EXPECT(fd == 1 && rorthox_stat(fd, &stat) == 0 && stat.filesize == 0, "truncate");
    EXPECT(rorthox_write(fd, "final", 5) == 5 && rorthox_close(fd) == 0, "final write");
    fd = rorthox_open_long("0:/full/Grown mixed.txt", RORTHOX_FILE_WRITE);
    EXPECT(fd == 1 && rorthox_write(fd, "grown", 5) == 5 && rorthox_close(fd) == 0, "directory growth");
    fd = 0;
    for (int i = 0; i < 5; i++) path[i] = "0:/d/"[i];
    for (int i = 5; i < 255; i++) path[i] = 'a';
    for (int i = 0; i < 5; i++) path[255 + i] = ".txt"[i];
    fd = rorthox_open_long(path, RORTHOX_FILE_WRITE);
    EXPECT(fd == 1 && rorthox_write(fd, "edge", 4) == 4 && rorthox_close(fd) == 0, "259-character path");
    fd = 0;
    for (int i = 0; i < (int)sizeof(unterminated); i++) unterminated[i] = 'a';
    EXPECT(rorthox_open_long(unterminated, 0) == -EINVARG, "unterminated path");
    EXPECT(rorthox_open_long(0, 0) == -EINVARG && rorthox_open_long((char *)0x100000, 0) == -EINVARG, "bad path pointers");
    EXPECT(rorthox_open_long("0:/Mixed.txt", 3) == -EINVARG && rorthox_open_long("0:/Mixed.txt", -1) == -EINVARG, "bad modes");
    EXPECT(rorthox_open_long("0://bad", 0) == -EINVARG && rorthox_open_long("0:/missing.txt", 0) == -ENOENT, "failed opens");
    for (int mode = 0; mode <= 2; mode++) EXPECT(rorthox_open_long("0:/full", mode) == -EINVARG, "directory refused");
    for (int mode = 0; mode <= 2; mode++) EXPECT(rorthox_open_long("0:/d", mode) == -EINVARG && rorthox_open_long("0:/", mode) == -EINVARG, "directory or root refused");
    // The volume label is not a file: nothing opens or creates a file under its name.
    EXPECT(rorthox_open_long("0:/RORTHOX", RORTHOX_FILE_READ) == -ENOENT && rorthox_open_long("0:/rorthox", RORTHOX_FILE_READ) == -ENOENT, "label read");
    EXPECT(rorthox_open_long("0:/RORTHOX", RORTHOX_FILE_WRITE) == -EISTKN && rorthox_open_long("0:/rorthox", RORTHOX_FILE_APPEND) == -EISTKN, "label create");
    EXPECT(rorthox_open_long("0:/RO.TXT", RORTHOX_FILE_WRITE) == -ERDONLY &&
        rorthox_open_long("0:/RO.TXT", RORTHOX_FILE_APPEND) == -ERDONLY, "read-only target");
    operands = malloc(sizeof(*operands));
    span = malloc(4097);
    EXPECT(operands && span, "allocations");
    *operands = (unsigned int)"0:/Mixed.txt";
    EXPECT(bad_stack(SYSCALL_OPEN_LONG, 0x100000) == -EINVARG, "bad first operand");
    EXPECT(bad_stack(SYSCALL_OPEN_LONG, (unsigned int)operands) == -EINVARG, "unowned second operand");
    // Mapped padding is writable, but not owned for syscall copying.
    for (int i = 0; i < 13; i++) span[4096 + i] = "0:/Mixed.txt"[i];
    EXPECT(rorthox_open_long(span + 4096, 0) == -EINVARG, "partial path ownership");
    free(span); span = 0;
    free(operands); operands = 0;
    for (int i = 0; i < RORTHOX_FILE_MAX_OPEN; i++)
    {
        handles[i] = rorthox_open_long("0:/Mixed.txt", RORTHOX_FILE_READ);
        EXPECT(handles[i] == i + 1, "handle slot leaked");
    }
    EXPECT(rorthox_open_long("0:/Long created name.txt", RORTHOX_FILE_WRITE) == -EMFILE, "17th truncate");
    EXPECT(rorthox_open_long("0:/Should not exist.txt", RORTHOX_FILE_WRITE) == -EMFILE, "17th create");
    EXPECT(rorthox_open_long("0://bad", RORTHOX_FILE_WRITE) == -EMFILE, "17th malformed path");
    EXPECT(rorthox_open_long(0, 0) == -EINVARG && rorthox_open_long(unterminated, 0) == -EINVARG, "copy precedes handle limit");
    for (int i = 0; i < RORTHOX_FILE_MAX_OPEN; i++)
    {
        EXPECT(rorthox_stat(handles[i], &stat) == 0 && stat.filesize == 5, "handle table changed");
        EXPECT(rorthox_close(handles[i]) == 0, "handle close");
        handles[i] = 0;
    }
    EXPECT(rorthox_open_long("0://bad", 0) == -EINVARG, "syntax after reservation");
    fd = rorthox_open_long("0:/Long created name.txt", RORTHOX_FILE_READ);
    EXPECT(fd == 1 && rorthox_read(fd, text, 5) == 5 && strncmp(text, "final", 5) == 0, "17th left content intact");
    EXPECT(rorthox_close(fd) == 0, "final close");
    fd = 0;
    failed = 0;
out:
    if (fd > 0) rorthox_close(fd);
    for (int i = 0; i < RORTHOX_FILE_MAX_OPEN; i++) if (handles[i] > 0) rorthox_close(handles[i]);
    if (span) free(span);
    if (operands) free(operands);
    printf("fstest: open-long %s\n", failed ? "FAIL" : "PASS");
#undef EXPECT
    return failed;
}

int main(int argc, char **argv)
{
    if (argc == 2 && strncmp(argv[1], "open-long", 10) == 0) return open_long_test();
    if (argc == 3 && strncmp(argv[1], "bad", 4) == 0)
    {
        return bad_mode(argv[2]);
    }
    if (argc != 4 || strncmp(argv[1], "list", 5) != 0)
    {
        printf("fstest: use list path expected-count, bad path or open-long\n");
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
