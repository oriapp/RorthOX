#include "rorthox.h"
#include "stdio.h"
#include "string.h"
#include "stdlib.h"
#include "memory.h"
#include "tap.h"

// The program's results go to the debug log as TAP lines (tap.h): one result per mode, a failed call
// names itself. The screen lines stay.
static int finish(int failed)
{
    int status = tap_done();
    return failed ? 1 : status;
}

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
        tap_fail("bad", what);
        tap_note("bad result", res);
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
        tap_fail("bad", "setup");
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
    tap_ok(bad_cases > 0, "bad: every bad pointer refused with -EINVARG and nothing written");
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
#define EXPECT(test, label) do { if (!(test)) { printf("fstest: open-long FAIL %s\n", label); tap_fail("open-long", label); goto out; } } while (0)
    fd = rorthox_open_long("0:/Mixed.txt", RORTHOX_FILE_WRITE);
    if (fd < 1 || fd > RORTHOX_FILE_MAX_OPEN)
    {
        printf("fstest: open-long FAIL initial handle %i\n", fd);
        tap_fail("open-long", "initial handle");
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
    if (!failed) tap_ok(true, "open-long: every call gave what the contract says");
#undef EXPECT
    return failed;
}

// A file that must be gone: no open by either name finds it.
static int absent(const char *path)
{
    return rorthox_open_long(path, RORTHOX_FILE_READ) == -ENOENT;
}

static int unlink_test(void)
{
    int fd = 0, failed = 1, res;
    char unterminated[260], text[8] = {0};
    char *span = 0;
#define EXPECT(test, label) do { if (!(test)) { printf("fstest: unlink FAIL %s\n", label); tap_fail("unlink", label); goto out; } } while (0)
    res = rorthox_unlink("0:/ROOT.TXT");
    EXPECT(res == 0, "root file result");
    EXPECT(absent("0:/ROOT.TXT") && rorthox_open("0:/ROOT.TXT", RORTHOX_FILE_READ) < 0, "root file gone");
    EXPECT(rorthox_unlink("0:/ROOT.TXT") == -ENOENT, "second unlink");
    EXPECT(rorthox_unlink("0:/d/NESTED.TXT") == 0 && absent("0:/d/NESTED.TXT"), "nested file");
    EXPECT(rorthox_unlink("0:/d/Nested long name in d.txt") == 0 && absent("0:/d/Nested long name in d.txt") &&
        absent("0:/d/NESTED~1.TXT"), "nested long name");
    EXPECT(rorthox_unlink("0:/A long file name for unlink test.txt") == 0, "long name");
    EXPECT(absent("0:/A long file name for unlink test.txt") && absent("0:/ALONGF~1.TXT"), "long name gone");
    EXPECT(rorthox_unlink("0:/SECOND~1.TXT") == 0 && absent("0:/Second long name.txt"), "unlink by alias");
    EXPECT(rorthox_unlink("0:/empty.txt") == 0 && absent("0:/EMPTY.TXT"), "empty file");
    // The freed name can be used again.
    fd = rorthox_open_long("0:/A long file name for unlink test.txt", RORTHOX_FILE_WRITE);
    EXPECT(fd == 1 && rorthox_write(fd, "again", 5) == 5 && rorthox_close(fd) == 0, "name reused");
    fd = 0;
    EXPECT(rorthox_unlink("0:/RO.TXT") == -ERDONLY, "read-only file");
    EXPECT(rorthox_unlink("0:/rodir/IN.TXT") == -ERDONLY, "read-only parent");
    // Open through 13 (8.3) or 25 (long name), under either name: refused while open.
    fd = rorthox_open("0:/BUSY.TXT", RORTHOX_FILE_READ);
    EXPECT(fd == 1 && rorthox_unlink("0:/BUSY.TXT") == -EISTKN, "busy through 13");
    EXPECT(rorthox_close(fd) == 0, "busy close");
    fd = rorthox_open_long("0:/Busy long name.txt", RORTHOX_FILE_APPEND);
    EXPECT(fd == 1 && rorthox_unlink("0:/BUSYLO~1.TXT") == -EISTKN &&
        rorthox_unlink("0:/Busy long name.txt") == -EISTKN, "busy through 25, both names");
    EXPECT(rorthox_close(fd) == 0, "busy long close");
    fd = 0;
    EXPECT(rorthox_unlink("0:/BUSY.TXT") == 0 && absent("0:/BUSY.TXT"), "busy file after close");
    EXPECT(rorthox_unlink("0:/d") == -EINVARG && rorthox_unlink("0:/rodir") == -EINVARG, "directory refused");
    EXPECT(rorthox_unlink("0:/missing.txt") == -ENOENT && rorthox_unlink("0:/nodir/x.txt") == -ENOENT, "missing");
    EXPECT(rorthox_unlink("0:/RORTHOX") == -ENOENT && rorthox_unlink("0:/rorthox") == -ENOENT, "volume label");
    EXPECT(rorthox_unlink("0:/") == -EINVARG && rorthox_unlink("0:/d/.") == -EINVARG &&
        rorthox_unlink("0:/d/..") == -EINVARG && rorthox_unlink("0://x") == -EINVARG, "path syntax");
    for (int i = 0; i < (int)sizeof(unterminated); i++) unterminated[i] = 'a';
    EXPECT(rorthox_unlink(unterminated) == -EINVARG, "unterminated path");
    EXPECT(rorthox_unlink(0) == -EINVARG && rorthox_unlink((char *)0x100000) == -EINVARG, "bad path pointers");
    EXPECT(bad_stack(SYSCALL_UNLINK, 0x100000) == -EINVARG, "bad operand");
    span = malloc(4097);
    EXPECT(span, "allocation");
    // Mapped padding is writable, but not owned for syscall copying.
    for (int i = 0; i < 11; i++) span[4096 + i] = "0:/KEEP.TXT"[i];
    EXPECT(rorthox_unlink(span + 4096) == -EINVARG, "partial path ownership");
    fd = rorthox_open("0:/KEEP.TXT", RORTHOX_FILE_READ);
    EXPECT(fd == 1 && rorthox_read(fd, text, 4) == 4 && strncmp(text, "keep", 4) == 0, "refused calls left KEEP.TXT");
    EXPECT(rorthox_close(fd) == 0, "keep close");
    fd = 0;
    failed = 0;
out:
    if (fd > 0) rorthox_close(fd);
    if (span) free(span);
    printf("fstest: unlink %s\n", failed ? "FAIL" : "PASS");
    if (!failed) tap_ok(true, "unlink: every call gave what the contract says");
#undef EXPECT
    return failed;
}

// A directory that exists and lists empty (no `.`, `..` or anything else).
static int empty_dir(const char *path)
{
    struct rorthox_dirent out;
    return rorthox_readdir(path, 0, &out) == 0;
}

// Find name in the listing of dir; its attributes and size must be those of a directory.
static int listed_dir(const char *dir, const char *name)
{
    struct rorthox_dirent out;
    uint32_t cursor = 0;
    int next;
    while ((next = rorthox_readdir(dir, cursor, &out)) > 0)
    {
        if (istrncmp(out.name, name, sizeof(out.name)) == 0) return out.attributes == 0x10 && out.filesize == 0;
        cursor = next;
    }
    return 0;
}

static int mkdir_test(void)
{
    int fd = 0, failed = 1;
    char unterminated[260], text[8] = {0}, path[16];
    char *span = 0;
#define EXPECT(test, label) do { if (!(test)) { printf("fstest: mkdir FAIL %s\n", label); tap_fail("mkdir", label); goto out; } } while (0)
    EXPECT(rorthox_mkdir("0:/A long directory name for mkdir") == 0, "long name result");
    EXPECT(empty_dir("0:/A long directory name for mkdir") && listed_dir("0:/", "A long directory name for mkdir"),
        "long name listed");
    EXPECT(rorthox_mkdir("0:/NEWDIR") == 0 && empty_dir("0:/NEWDIR") && listed_dir("0:/", "NEWDIR"), "short name");
    EXPECT(rorthox_mkdir("0:/NEWDIR/Sub dir") == 0 && empty_dir("0:/NEWDIR/Sub dir") &&
        listed_dir("0:/NEWDIR", "Sub dir"), "nested");
    EXPECT(rorthox_mkdir("0:/A long directory name for mkdir/INNER") == 0 &&
        empty_dir("0:/ALONGD~1/inner"), "nested in a long name");
    EXPECT(rorthox_mkdir("0:/d/Nested in d") == 0 && empty_dir("0:/d/Nested in d"), "nested in an old directory");
    // A file made through 25 inside the new directory.
    fd = rorthox_open_long("0:/NEWDIR/Sub dir/File in a new directory.txt", RORTHOX_FILE_WRITE);
    EXPECT(fd == 1 && rorthox_write(fd, "inside", 6) == 6 && rorthox_close(fd) == 0, "file in it");
    fd = rorthox_open_long("0:/newdir/SUB DIR/file in a new directory.txt", RORTHOX_FILE_READ);
    EXPECT(fd == 1 && rorthox_read(fd, text, 7) == 6 && strncmp(text, "inside", 6) == 0 && rorthox_close(fd) == 0,
        "file read back");
    fd = 0;
    // The full directory has to grow for a long name.
    EXPECT(rorthox_mkdir("0:/full/Grown directory") == 0 && empty_dir("0:/full/Grown directory"), "growth");
    // A new directory holds 62 entries in its first cluster; the 63rd grows it.
    EXPECT(rorthox_mkdir("0:/grow") == 0, "grow");
    memcpy(path, "0:/grow/D00", 12);
    for (int i = 0; i < 62; i++)
    {
        path[9] = '0' + i / 10;
        path[10] = '0' + i % 10;
        EXPECT(rorthox_mkdir(path) == 0, "grow entry");
    }
    EXPECT(rorthox_mkdir("0:/grow/The 63rd entry") == 0 && empty_dir("0:/grow/The 63rd entry") &&
        empty_dir("0:/grow/D61"), "grow past one cluster");
    // Existing names, in either namespace and any case: files, directories, aliases and the label.
    EXPECT(rorthox_mkdir("0:/NEWDIR") == -EISTKN && rorthox_mkdir("0:/newdir") == -EISTKN, "existing directory");
    EXPECT(rorthox_mkdir("0:/a LONG directory name for MKDIR") == -EISTKN &&
        rorthox_mkdir("0:/ALONGD~1") == -EISTKN, "existing long name and alias");
    EXPECT(rorthox_mkdir("0:/KEEP.TXT") == -EISTKN && rorthox_mkdir("0:/d") == -EISTKN, "existing file");
    EXPECT(rorthox_mkdir("0:/RORTHOX") == -EISTKN && rorthox_mkdir("0:/rorthox") == -EISTKN, "volume label");
    EXPECT(rorthox_mkdir("0:/nodir/x") == -ENOENT && rorthox_mkdir("0:/nodir/y/z") == -ENOENT, "missing parent");
    EXPECT(rorthox_mkdir("0:/KEEP.TXT/x") == -EIO, "file as parent");
    EXPECT(rorthox_mkdir("0:/rodir/x") == -ERDONLY, "read-only parent");
    EXPECT(rorthox_mkdir("0:/") == -EINVARG && rorthox_mkdir("0:/NEWDIR/.") == -EINVARG &&
        rorthox_mkdir("0:/NEWDIR/..") == -EINVARG && rorthox_mkdir("0://x") == -EINVARG &&
        rorthox_mkdir("0:/x/") == -EINVARG && rorthox_mkdir("0:/bad?") == -EINVARG, "path syntax");
    for (int i = 0; i < (int)sizeof(unterminated); i++) unterminated[i] = 'a';
    EXPECT(rorthox_mkdir(unterminated) == -EINVARG, "unterminated path");
    EXPECT(rorthox_mkdir(0) == -EINVARG && rorthox_mkdir((char *)0x100000) == -EINVARG, "bad path pointers");
    EXPECT(bad_stack(SYSCALL_MKDIR, 0x100000) == -EINVARG, "bad operand");
    span = malloc(4097);
    EXPECT(span, "allocation");
    // Mapped padding is writable, but not owned for syscall copying.
    for (int i = 0; i < 11; i++) span[4096 + i] = "0:/SPANDIR"[i];
    EXPECT(rorthox_mkdir(span + 4096) == -EINVARG, "partial path ownership");
    EXPECT(rorthox_open_long("0:/SPANDIR", RORTHOX_FILE_READ) == -ENOENT &&
        rorthox_open_long("0:/rodir/x", RORTHOX_FILE_READ) == -ENOENT, "refused calls made nothing");
    failed = 0;
out:
    if (fd > 0) rorthox_close(fd);
    if (span) free(span);
    printf("fstest: mkdir %s\n", failed ? "FAIL" : "PASS");
    if (!failed) tap_ok(true, "mkdir: every call gave what the contract says");
#undef EXPECT
    return failed;
}

static int rmdir_test(void)
{
    int fd = 0, failed = 1;
    char unterminated[260], text[8] = {0}, path[16];
    char *span = 0;
#define EXPECT(test, label) do { if (!(test)) { printf("fstest: rmdir FAIL %s\n", label); tap_fail("rmdir", label); goto out; } } while (0)
    EXPECT(rorthox_rmdir("0:/EMPTY") == 0 && absent("0:/EMPTY") && !listed_dir("0:/", "EMPTY"), "short name");
    EXPECT(rorthox_rmdir("0:/EMPTY") == -ENOENT, "second rmdir");
    EXPECT(rorthox_rmdir("0:/An empty directory with a long name") == 0 &&
        absent("0:/An empty directory with a long name") && absent("0:/ANEMPT~1"), "long name");
    EXPECT(rorthox_rmdir("0:/d/INNER") == 0 && absent("0:/d/inner"), "nested");
    EXPECT(rorthox_rmdir("0:/D/ANESTE~1") == 0 && absent("0:/d/A nested empty directory"), "nested by alias");
    EXPECT(rorthox_rmdir("0:/grown") == 0 && absent("0:/grown"), "grown, deleted slots only");
    EXPECT(rorthox_rmdir("0:/deleted") == 0 && absent("0:/deleted"), "deleted long-name slots");
    // Not empty: a file, a hidden file with a dot-prefixed long name, a subdirectory.
    EXPECT(rorthox_rmdir("0:/live") == -EISTKN, "live file");
    EXPECT(rorthox_rmdir("0:/hidden") == -EISTKN, "hidden file");
    EXPECT(rorthox_rmdir("0:/sub") == -EISTKN, "subdirectory");
    EXPECT(rorthox_rmdir("0:/sub/child") == 0 && rorthox_rmdir("0:/sub") == 0 && absent("0:/sub"), "emptied");
    EXPECT(rorthox_rmdir("0:/orphan") == -EIO, "orphan long-name record");
    EXPECT(rorthox_rmdir("0:/rodir") == -ERDONLY && rorthox_rmdir("0:/rop/child") == -ERDONLY, "read-only");
    EXPECT(rorthox_rmdir("0:/KEEP.TXT") == -EINVARG && rorthox_rmdir("0:/d/NESTED.TXT") == -EINVARG, "file refused");
    EXPECT(rorthox_rmdir("0:/missing") == -ENOENT && rorthox_rmdir("0:/nodir/x") == -ENOENT, "missing");
    EXPECT(rorthox_rmdir("0:/KEEP.TXT/x") == -EIO, "file as parent");
    EXPECT(rorthox_rmdir("0:/RORTHOX") == -ENOENT && rorthox_rmdir("0:/rorthox") == -ENOENT, "volume label");
    EXPECT(rorthox_rmdir("0:/") == -EINVARG && rorthox_rmdir("0:/live/.") == -EINVARG &&
        rorthox_rmdir("0:/live/..") == -EINVARG && rorthox_rmdir("0://x") == -EINVARG &&
        rorthox_rmdir("0:/live/") == -EINVARG, "path syntax");
    // Made through 22 and removed again, also after it grew past one cluster.
    EXPECT(rorthox_mkdir("0:/Made and removed") == 0 && rorthox_rmdir("0:/made and REMOVED") == 0 &&
        absent("0:/Made and removed"), "made by mkdir");
    EXPECT(rorthox_mkdir("0:/made") == 0, "made");
    memcpy(path, "0:/made/D00", 12);
    for (int i = 0; i < 63; i++)
    {
        path[9] = '0' + i / 10;
        path[10] = '0' + i % 10;
        EXPECT(rorthox_mkdir(path) == 0, "made entry");
    }
    EXPECT(rorthox_rmdir("0:/made") == -EISTKN, "made, not empty");
    for (int i = 0; i < 63; i++)
    {
        path[9] = '0' + i / 10;
        path[10] = '0' + i % 10;
        EXPECT(rorthox_rmdir(path) == 0, "made entry removed");
    }
    EXPECT(rorthox_rmdir("0:/made") == 0 && absent("0:/made"), "made, grown and emptied");
    EXPECT(rorthox_mkdir("0:/EMPTY") == 0 && rorthox_rmdir("0:/EMPTY") == 0, "name reused");
    for (int i = 0; i < (int)sizeof(unterminated); i++) unterminated[i] = 'a';
    EXPECT(rorthox_rmdir(unterminated) == -EINVARG, "unterminated path");
    EXPECT(rorthox_rmdir(0) == -EINVARG && rorthox_rmdir((char *)0x100000) == -EINVARG, "bad path pointers");
    EXPECT(bad_stack(SYSCALL_RMDIR, 0x100000) == -EINVARG, "bad operand");
    span = malloc(4097);
    EXPECT(span, "allocation");
    // Mapped padding is writable, but not owned for syscall copying.
    for (int i = 0; i < 7; i++) span[4096 + i] = "0:/sub"[i];
    EXPECT(rorthox_mkdir("0:/sub") == 0 && rorthox_rmdir(span + 4096) == -EINVARG && !absent("0:/sub"),
        "partial path ownership");
    EXPECT(rorthox_rmdir("0:/sub") == 0, "partial path cleanup");
    EXPECT(!absent("0:/live") && !absent("0:/hidden") && !absent("0:/orphan") && !absent("0:/rodir") &&
        !absent("0:/rop/child"), "refused directories stay");
    fd = rorthox_open("0:/live/F.TXT", RORTHOX_FILE_READ);
    EXPECT(fd == 1 && rorthox_read(fd, text, 4) == 4 && strncmp(text, "live", 4) == 0 && rorthox_close(fd) == 0,
        "file in a refused directory");
    fd = 0;
    failed = 0;
out:
    if (fd > 0) rorthox_close(fd);
    if (span) free(span);
    printf("fstest: rmdir %s\n", failed ? "FAIL" : "PASS");
    if (!failed) tap_ok(true, "rmdir: every call gave what the contract says");
#undef EXPECT
    return failed;
}

// The file at path holds exactly the n bytes want (read through 25, any name).
static int holds(const char *path, const char *want, int n)
{
    char text[32];
    int fd = rorthox_open_long(path, RORTHOX_FILE_READ);
    if (fd < 1) return 0;
    int got = rorthox_read(fd, text, sizeof(text));
    rorthox_close(fd);
    return got == n && strncmp(text, want, n) == 0;
}

// The listing of dir has an entry spelled exactly name.
static int listed_as(const char *dir, const char *name)
{
    struct rorthox_dirent out;
    uint32_t cursor = 0;
    int next;
    while ((next = rorthox_readdir(dir, cursor, &out)) > 0)
    {
        if (strncmp(out.name, name, sizeof(out.name)) == 0) return 1;
        cursor = next;
    }
    return 0;
}

static int rename_test(void)
{
    int fd = 0, failed = 1;
    char unterminated[260];
    char *span = 0;
    unsigned int *operands = 0;
#define EXPECT(test, label) do { if (!(test)) { printf("fstest: rename FAIL %s\n", label); tap_fail("rename", label); goto out; } } while (0)
    // The root has two free slots: a name of four slots doesn't fit, one of one slot does.
    EXPECT(rorthox_rename("0:/SHORT.TXT", "0:/A short file with a long name.txt") == -ENOSPC &&
        holds("0:/SHORT.TXT", "short\n", 6) && absent("0:/A short file with a long name.txt"), "full root");
    EXPECT(rorthox_rename("0:/SHORT.TXT", "0:/SHORT2.TXT") == 0 && absent("0:/SHORT.TXT") &&
        holds("0:/SHORT2.TXT", "short\n", 6), "short to short in the root");
    EXPECT(rorthox_rename("0:/A file with a long name.txt", "0:/d/inner/SHORTER.TXT") == 0, "file to nested");
    EXPECT(absent("0:/A file with a long name.txt") && absent("0:/AFILEW~1.TXT") &&
        holds("0:/d/inner/SHORTER.TXT", "long file\n", 10) && listed_as("0:/d/inner", "SHORTER.TXT"), "file moved");
    EXPECT(rorthox_rename("0:/d/NESTED.TXT", "0:/d/A nested file with a long name.txt") == 0 &&
        absent("0:/d/NESTED.TXT") && holds("0:/d/A nested file with a long name.txt", "nested\n", 7) &&
        holds("0:/d/ANESTE~1.TXT", "nested\n", 7), "short to long");
    EXPECT(rorthox_rename("0:/A directory with a long name", "0:/d/Moved dir") == 0 &&
        absent("0:/A directory with a long name") && holds("0:/d/Moved dir/IN.TXT", "in\n", 3) &&
        listed_dir("0:/d", "Moved dir"), "directory to nested");
    EXPECT(rorthox_rename("0:/SHORT2.TXT", "0:/d/Moved dir/Short file, long name now.txt") == 0 &&
        holds("0:/D/MOVED DIR/short file, long name now.TXT", "short\n", 6), "into the moved directory");
    EXPECT(rorthox_rename("0:/d/inner/deep", "0:/deep") == 0 && absent("0:/d/inner/deep") &&
        holds("0:/deep/F.TXT", "deep\n", 5), "directory to the root");
    // Both names on one record: 0, nothing changes, not even the spelling.
    EXPECT(rorthox_rename("0:/KEEP.TXT", "0:/keep.txt") == 0 && rorthox_rename("0:/KEEP.TXT", "0:/KEEP.TXT") == 0 &&
        listed_as("0:/", "KEEP.TXT") && !listed_as("0:/", "keep.txt"), "same record");
    EXPECT(rorthox_rename("0:/d/Moved dir", "0:/D/moved DIR") == 0 && listed_as("0:/d", "Moved dir"), "same record, other case");
    // A file inside a moved directory stays open and writable.
    fd = rorthox_open_long("0:/open/OPEN.TXT", RORTHOX_FILE_APPEND);
    EXPECT(fd == 1 && rorthox_rename("0:/open", "0:/d/moved") == 0 && absent("0:/open"), "directory with an open file");
    EXPECT(rorthox_write(fd, "+more", 5) == 5 && rorthox_close(fd) == 0, "write after the move");
    fd = 0;
    EXPECT(holds("0:/d/moved/OPEN.TXT", "open+more", 9), "written after the move");
    // An open object can't be renamed.
    fd = rorthox_open("0:/KEEP.TXT", RORTHOX_FILE_READ);
    EXPECT(fd == 1 && rorthox_rename("0:/KEEP.TXT", "0:/K2.TXT") == -EISTKN &&
        rorthox_rename("0:/keep.txt", "0:/K2.TXT") == -EISTKN && rorthox_close(fd) == 0, "open file");
    fd = 0;
    // Refusals; KEEP.TXT must stay where it is after every one of them.
    EXPECT(rorthox_rename("0:/KEEP.TXT", "0:/RO.TXT") == -EISTKN && rorthox_rename("0:/KEEP.TXT", "0:/deep") == -EISTKN &&
        rorthox_rename("0:/d", "0:/DEEP") == -EISTKN && rorthox_rename("0:/KEEP.TXT", "0:/d/ANESTE~1.TXT") == -EISTKN,
        "existing target");
    EXPECT(rorthox_rename("0:/missing.txt", "0:/x.txt") == -ENOENT && rorthox_rename("0:/nodir/x", "0:/x.txt") == -ENOENT &&
        rorthox_rename("0:/KEEP.TXT", "0:/nodir/x.txt") == -ENOENT && absent("0:/x.txt"), "missing source or parent");
    EXPECT(rorthox_rename("0:/KEEP.TXT", "0:/RO.TXT/x") == -EIO, "file as parent");
    EXPECT(rorthox_rename("0:/d", "0:/d/x") == -EINVARG && rorthox_rename("0:/d", "0:/D/INNER/x") == -EINVARG &&
        rorthox_rename("0:/d/moved", "0:/D/MOVED/y") == -EINVARG && rorthox_rename("0:/d", "0:/d") == 0,
        "own subtree");
    EXPECT(rorthox_rename("0:/", "0:/x") == -EINVARG && rorthox_rename("0:/KEEP.TXT", "0:/") == -EINVARG &&
        rorthox_rename("0:/d/.", "0:/x") == -EINVARG && rorthox_rename("0:/KEEP.TXT", "0:/d/..") == -EINVARG &&
        rorthox_rename("0:/KEEP.TXT", "0://x") == -EINVARG && rorthox_rename("0:/KEEP.TXT", "0:/x/") == -EINVARG &&
        rorthox_rename("0:/KEEP.TXT", "1:/x") == -EINVARG, "root, dot and bad paths");
    EXPECT(rorthox_rename("0:/RORTHOX", "0:/x") == -ENOENT && rorthox_rename("0:/KEEP.TXT", "0:/RORTHOX") == -EISTKN &&
        rorthox_rename("0:/KEEP.TXT", "0:/rorthox") == -EISTKN, "volume label");
    EXPECT(rorthox_rename("0:/RO.TXT", "0:/RO2.TXT") == -ERDONLY && rorthox_rename("0:/rodir/R.TXT", "0:/R.TXT") == -ERDONLY &&
        rorthox_rename("0:/KEEP.TXT", "0:/rodir/K.TXT") == -ERDONLY && rorthox_rename("0:/rodir", "0:/d/rodir") == -ERDONLY,
        "read-only");
    EXPECT(rorthox_rename(0, "0:/x.txt") == -EINVARG && rorthox_rename((char *)0x100000, "0:/x.txt") == -EINVARG,
        "bad first pointer");
    // A refused source leaves a valid new name in the kernel's copy: the second path must still be checked.
    EXPECT(rorthox_rename("0:/missing.txt", "0:/Fresh name.txt") == -ENOENT, "stale second copy");
    EXPECT(rorthox_rename("0:/KEEP.TXT", 0) == -EINVARG && rorthox_rename("0:/KEEP.TXT", (char *)0x100000) == -EINVARG,
        "bad second pointer");
    for (int i = 0; i < (int)sizeof(unterminated); i++) unterminated[i] = 'a';
    memcpy(unterminated, "0:/", 3);
    EXPECT(rorthox_rename(unterminated, "0:/x.txt") == -EINVARG, "unterminated first path");
    EXPECT(rorthox_rename("0:/missing.txt", "0:/Fresh name.txt") == -ENOENT &&
        rorthox_rename("0:/KEEP.TXT", unterminated) == -EINVARG, "unterminated second path");
    span = malloc(4097);
    operands = malloc(sizeof(*operands));
    EXPECT(span && operands, "allocations");
    // Mapped padding is writable, but not owned for syscall copying.
    for (int i = 0; i < 10; i++) span[4096 + i] = "0:/K3.TXT"[i];
    EXPECT(rorthox_rename("0:/missing.txt", "0:/Fresh name.txt") == -ENOENT &&
        rorthox_rename("0:/KEEP.TXT", span + 4096) == -EINVARG && rorthox_rename(span + 4096, "0:/K4.TXT") == -EINVARG,
        "partial path ownership");
    *operands = (unsigned int)"0:/KEEP.TXT";
    EXPECT(bad_stack(SYSCALL_RENAME, 0x100000) == -EINVARG, "bad first operand");
    EXPECT(rorthox_rename("0:/missing.txt", "0:/Fresh name.txt") == -ENOENT &&
        bad_stack(SYSCALL_RENAME, (unsigned int)operands) == -EINVARG, "unowned second operand");
    EXPECT(holds("0:/KEEP.TXT", "keep", 4) && listed_as("0:/", "KEEP.TXT") && absent("0:/Fresh name.txt") &&
        absent("0:/K2.TXT") && absent("0:/K3.TXT") && absent("0:/K4.TXT") && absent("0:/rodir/K.TXT") &&
        holds("0:/RO.TXT", "ro", 2) && holds("0:/rodir/R.TXT", "r", 1), "refused calls changed nothing");
    failed = 0;
out:
    if (fd > 0) rorthox_close(fd);
    if (span) free(span);
    if (operands) free(operands);
    printf("fstest: rename %s\n", failed ? "FAIL" : "PASS");
    if (!failed) tap_ok(true, "rename: every call gave what the contract says");
#undef EXPECT
    return failed;
}

int main(int argc, char **argv)
{
    if (argc == 2 && strncmp(argv[1], "open-long", 10) == 0) return finish(open_long_test());
    if (argc == 2 && strncmp(argv[1], "unlink", 7) == 0) return finish(unlink_test());
    if (argc == 2 && strncmp(argv[1], "mkdir", 6) == 0) return finish(mkdir_test());
    if (argc == 2 && strncmp(argv[1], "rmdir", 6) == 0) return finish(rmdir_test());
    if (argc == 2 && strncmp(argv[1], "rename", 7) == 0) return finish(rename_test());
    if (argc == 3 && strncmp(argv[1], "bad", 4) == 0)
    {
        return finish(bad_mode(argv[2]));
    }
    if (argc != 4 || strncmp(argv[1], "list", 5) != 0)
    {
        printf("fstest: use list path expected-count, bad path, open-long, unlink, mkdir, rmdir or rename\n");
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
            tap_ok(true, "list: every entry well formed, the count as expected, nothing written at the end");
            return finish(0);
        }
        if ((uint32_t)next <= cursor || next > 65536 || out.attributes > 255 ||
            ((out.attributes & 0x10) && out.filesize) ||
            !zero_tail(out.name, sizeof(out.name)) || !zero_tail(out.short_name, sizeof(out.short_name)) ||
            out.reserved[0] || out.reserved[1] || out.reserved[2]) goto fail;
        printf("entry %i %i %i %s | %s\n", next, out.filesize, out.attributes, out.name, out.short_name);
        // The same entry on the debug log: "# entry <cursor> <size> <attributes> <name> | <short name>".
        char fields[320];
        strcpy(fields, itoa(out.filesize));
        strcpy(fields + strlen(fields), " ");
        strcpy(fields + strlen(fields), itoa(out.attributes));
        strcpy(fields + strlen(fields), " ");
        strcpy(fields + strlen(fields), out.name);
        strcpy(fields + strlen(fields), " | ");
        strcpy(fields + strlen(fields), out.short_name);
        tap_note_string("entry", next, fields);
        cursor = next;
        count++;
    }
fail:
    printf("fstest: list FAIL count %i expected %i\n", count, expected);
    tap_fail("list", "an entry, the count or the end of the listing is wrong");
    tap_note("list count", count);
    return finish(1);
}
