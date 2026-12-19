/*
 * Test program for scripts/tests/file-relative.sh (only copied into test images). Syscalls 13 and 25
 * (open), 20 (unlink), 21 (rename), 22 (mkdir), 23 (rmdir) and 24 (readdir) with paths relative to
 * the current directory, rooted at "/", with ".." and with a trailing "/" (or "/.", the same), in
 * the tree the script made under 0:/TREE (the script lists it afterwards). It reports through the
 * debug log (tap.h) and ends with 0 if every call gave the documented result.
 */
#include <stdbool.h>
#include "rorthox.h"
#include "stdlib.h"
#include "string.h"
#include "memory.h"
#include "tap.h"

typedef int (*open_fn)(const char *path, int mode);

static int call13(const char *path, int mode)
{
    return rorthox_open(path, mode);
}

static int call25(const char *path, int mode)
{
    return rorthox_open_long(path, mode);
}

static void verdict(const char *what, bool ok, int value)
{
    if (ok)
    {
        tap_ok(true, what);
        return;
    }
    tap_fail(what, "wrong result");
    tap_note("result", value);
}

static void expect(const char *what, int got, int want)
{
    verdict(what, got == want, got);
}

// The file <path> opens and holds exactly <content>.
static void reads(const char *what, open_fn call, const char *path, const char *content)
{
    char buf[32];
    memset(buf, 0, sizeof(buf));
    int fd = call(path, RORTHOX_FILE_READ);
    int n = fd > 0 ? rorthox_read(fd, buf, sizeof(buf) - 1) : fd;
    if (fd > 0)
        rorthox_close(fd);
    verdict(what, n == (int)strlen(content) && strncmp(buf, content, n) == 0, n);
}

// <path> is created by an open for writing and gets <content>.
static void writes(const char *what, open_fn call, const char *path, const char *content)
{
    int fd = call(path, RORTHOX_FILE_WRITE);
    int n = fd > 0 ? rorthox_write(fd, content, strlen(content)) : fd;
    if (fd > 0)
        rorthox_close(fd);
    expect(what, n, (int)strlen(content));
}

// readdir of <path>: the number of entries (*found = one of them is <name>), or the error code.
static int list(const char *path, const char *name, bool *found)
{
    struct rorthox_dirent *e = malloc(sizeof(*e));
    int n = 0, next = 0, res;
    *found = false;
    while ((res = rorthox_readdir(path, next, e)) > 0 && n < 64)
    {
        n++;
        next = res;
        if (strncmp(e->name, name, sizeof(e->name)) == 0)
            *found = true;
    }
    free(e);
    return res < 0 ? res : n;
}

static void lists(const char *what, const char *path, const char *name, int count)
{
    bool found;
    int n = list(path, name, &found);
    verdict(what, found && n == count, n);
}

struct named_path
{
    const char *what;
    const char *path;
};

struct path_case
{
    const char *what;
    const char *path;
    int want;
};

static void opens(void)
{
    // The same file by every kind of path. 25 takes the long name, 13 only the 8.3 name.
    static const struct named_path reading[] = {
        {"13 open: relative", "A.TXT"},
        {"13 open: rooted", "/TREE/A.TXT"},
        {"13 open: with ..", "SUB/../A.TXT"},
        {"13 open: up and down", "../TREE/A.TXT"},
        {"13 open: with .", "./A.TXT"},
        {"13 open: absolute", "0:/TREE/A.TXT"},
        {"13 open: no extension", "NOEXT"},
    };
    static const char *const contents[] = {"alpha\n", "alpha\n", "alpha\n", "alpha\n", "alpha\n", "alpha\n", "noext\n"};
    for (int i = 0; i < 7; i++)
        reads(reading[i].what, call13, reading[i].path, contents[i]);
    static const struct named_path reading_long[] = {
        {"25 open: relative", "Long name file.txt"},
        {"25 open: rooted", "/TREE/Long name file.txt"},
        {"25 open: with ..", "SUB/../Long name file.txt"},
        {"25 open: up and down", "../TREE/Long name file.txt"},
        {"25 open: absolute", "0:/TREE/Long name file.txt"},
    };
    for (int i = 0; i < 5; i++)
        reads(reading_long[i].what, call25, reading_long[i].path, "long\n");
    expect("13 open: a long name is still refused", rorthox_open("Long name file.txt", RORTHOX_FILE_READ), -EINVARG);

    // Creating: by a relative, a rooted and a ".." path.
    writes("13 open: create, relative", call13, "NEW13.TXT", "n13\n");
    writes("13 open: create, rooted", call13, "/TREE/SUB/NEW13B.TXT", "n13b\n");
    writes("13 open: create with ..", call13, "SUB/../NEW13C.TXT", "n13c\n");
    writes("25 open: create, relative", call25, "Created long.txt", "c25\n");
    writes("25 open: create, rooted", call25, "/TREE/SUB/Created long b.txt", "c25b\n");
    writes("25 open: create with ..", call25, "SUB/../Created long c.txt", "c25c\n");

    // A trailing "/": a file is no directory, a directory is no file, and a missing name is never created.
    static const struct path_case slash13[] = {
        {"13 open: a file with a slash", "A.TXT/", -ENOTDIR},
        {"13 open: no extension and a slash", "NOEXT/", -ENOTDIR},
        {"13 open: a file in the middle", "A.TXT/x", -ENOTDIR},
        {"13 open: a directory", "SUB/", -EISDIR},
        {"13 open: a directory named like a file", "DIR.TXT/", -EISDIR},
        {"13 open: a missing name with a slash", "MISSING/", -ENOENT},
    };
    for (int i = 0; i < 6; i++)
        expect(slash13[i].what, call13(slash13[i].path, RORTHOX_FILE_READ), slash13[i].want);
    expect("13 open: a file with /.", call13("A.TXT/.", RORTHOX_FILE_READ), -ENOTDIR);
    expect("13 open: a missing name with a slash, for writing", call13("NEWF.TXT/", RORTHOX_FILE_WRITE), -ENOENT);
    static const struct path_case slash25[] = {
        {"25 open: a file with a slash", "Long name file.txt/", -ENOTDIR},
        {"25 open: no extension and a slash", "NOEXT/", -ENOTDIR},
        {"25 open: a file in the middle", "Long name file.txt/x", -ENOTDIR},
        {"25 open: a directory", "SUB/", -EISDIR},
        {"25 open: a directory named like a file", "DIR.TXT/", -EISDIR},
        {"25 open: a missing name with a slash", "Missing long/", -ENOENT},
    };
    for (int i = 0; i < 6; i++)
        expect(slash25[i].what, call25(slash25[i].path, RORTHOX_FILE_READ), slash25[i].want);
    expect("25 open: a file with /.", call25("Long name file.txt/.", RORTHOX_FILE_READ), -ENOTDIR);
    expect("25 open: a missing name with a slash, for writing", call25("New long.txt/", RORTHOX_FILE_WRITE), -ENOENT);
}

static void unlinks(void)
{
    expect("20 unlink: relative", rorthox_unlink("DEL1.TXT"), 0);
    expect("20 unlink: rooted", rorthox_unlink("/TREE/DEL2.TXT"), 0);
    expect("20 unlink: with ..", rorthox_unlink("SUB/../DEL3.TXT"), 0);
    expect("20 unlink: absolute", rorthox_unlink("0:/TREE/DEL4.TXT"), 0);
    expect("20 unlink: no extension", rorthox_unlink("DELNE"), 0);
    expect("20 unlink: long name", rorthox_unlink("Del long.txt"), 0);
    expect("20 unlink: a file with a slash", rorthox_unlink("A.TXT/"), -ENOTDIR);
    expect("20 unlink: a file with /.", rorthox_unlink("A.TXT/."), -ENOTDIR);
    expect("20 unlink: no extension and a slash", rorthox_unlink("NOEXT/"), -ENOTDIR);
    expect("20 unlink: a file in the middle", rorthox_unlink("A.TXT/x"), -ENOTDIR);
    expect("20 unlink: a directory with a slash", rorthox_unlink("SUB/"), -EISDIR);
    expect("20 unlink: a directory named like a file", rorthox_unlink("DIR.TXT/"), -EISDIR);
    expect("20 unlink: a missing name with a slash", rorthox_unlink("MISSING/"), -ENOENT);
    expect("20 unlink: a removed file is gone", rorthox_unlink("DEL1.TXT"), -ENOENT);
}

static void renames(void)
{
    expect("21 rename: relative", rorthox_rename("R1.TXT", "R1B.TXT"), 0);
    expect("21 rename: rooted", rorthox_rename("/TREE/R2.TXT", "/TREE/R2B.TXT"), 0);
    expect("21 rename: into a directory", rorthox_rename("R3.TXT", "SUB/R3B.TXT"), 0);
    expect("21 rename: up with ..", rorthox_rename("SUB/IN2.TXT", "SUB/../IN2UP.TXT"), 0);
    expect("21 rename: no extension", rorthox_rename("RNE", "RNE2"), 0);
    expect("21 rename: a directory, both names with a slash", rorthox_rename("MV/", "MV2/"), 0);
    expect("21 rename: a directory, the new name with a slash", rorthox_rename("MVB", "MVC/"), 0);
    expect("21 rename: a file with a slash", rorthox_rename("A.TXT/", "X.TXT"), -ENOTDIR);
    expect("21 rename: a file with /.", rorthox_rename("A.TXT/.", "X.TXT"), -ENOTDIR);
    expect("21 rename: a file to a name with a slash", rorthox_rename("A.TXT", "X.TXT/"), -ENOTDIR);
    expect("21 rename: no extension and a slash", rorthox_rename("NOEXT/", "Y"), -ENOTDIR);
    expect("21 rename: a file in the middle of the old name", rorthox_rename("A.TXT/x", "Y"), -ENOTDIR);
    expect("21 rename: a file in the middle of the new name", rorthox_rename("A.TXT", "NOEXT/y"), -ENOTDIR);
    expect("21 rename: a missing name with slashes", rorthox_rename("MISSING/", "X/"), -ENOENT);
    expect("21 rename: onto an existing name", rorthox_rename("A.TXT", "NOEXT"), -EEXIST);
}

static void mkdirs(void)
{
    expect("22 mkdir: relative", rorthox_mkdir("M1"), 0);
    expect("22 mkdir: rooted", rorthox_mkdir("/TREE/M2"), 0);
    expect("22 mkdir: with ..", rorthox_mkdir("SUB/../M3"), 0);
    expect("22 mkdir: with a slash", rorthox_mkdir("M4/"), 0);
    expect("22 mkdir: a directory with an extension", rorthox_mkdir("M5.TXT/"), 0);
    expect("22 mkdir: a long name", rorthox_mkdir("Long dir name/"), 0);
    expect("22 mkdir: existing, relative", rorthox_mkdir("M1"), -EEXIST);
    expect("22 mkdir: existing, named like a file", rorthox_mkdir("DIR.TXT/"), -EEXIST);
    expect("22 mkdir: a file with a slash", rorthox_mkdir("A.TXT/"), -ENOTDIR);
    expect("22 mkdir: a file with /.", rorthox_mkdir("A.TXT/."), -ENOTDIR);
    expect("22 mkdir: no extension and a slash", rorthox_mkdir("NOEXT/"), -ENOTDIR);
    expect("22 mkdir: a file in the middle", rorthox_mkdir("A.TXT/x"), -ENOTDIR);
    expect("22 mkdir: a missing parent", rorthox_mkdir("MISSING/Y"), -ENOENT);
}

static void rmdirs(void)
{
    expect("23 rmdir: relative", rorthox_rmdir("RD1"), 0);
    expect("23 rmdir: rooted", rorthox_rmdir("/TREE/RD2"), 0);
    expect("23 rmdir: with ..", rorthox_rmdir("SUB/../RD3"), 0);
    expect("23 rmdir: with a slash", rorthox_rmdir("RD4/"), 0);
    expect("23 rmdir: a directory with an extension", rorthox_rmdir("RD5.TXT/"), 0);
    expect("23 rmdir: a file with a slash", rorthox_rmdir("A.TXT/"), -ENOTDIR);
    expect("23 rmdir: a file with /.", rorthox_rmdir("A.TXT/."), -ENOTDIR);
    expect("23 rmdir: no extension and a slash", rorthox_rmdir("NOEXT/"), -ENOTDIR);
    expect("23 rmdir: a file in the middle", rorthox_rmdir("A.TXT/x"), -ENOTDIR);
    expect("23 rmdir: a file", rorthox_rmdir("A.TXT"), -ENOTDIR);
    expect("23 rmdir: not empty, with a slash", rorthox_rmdir("SUB/"), -ENOTEMPTY);
    expect("23 rmdir: not empty, named like a file", rorthox_rmdir("DIR.TXT/"), -ENOTEMPTY);
    expect("23 rmdir: a missing name with a slash", rorthox_rmdir("MISSING/"), -ENOENT);
}

static void readdirs(void)
{
    // The same directory by every way to name it: the same entries as the absolute path.
    static const struct named_path same[] = {
        {"24 readdir: relative", "SUB"},
        {"24 readdir: with a slash", "SUB/"},
        {"24 readdir: rooted", "/TREE/SUB"},
        {"24 readdir: with . and ..", "./SUB/../SUB/"},
        {"24 readdir: up and down", "../TREE/SUB"},
    };
    bool found;
    int count = list("0:/TREE/SUB", "IN.TXT", &found);
    verdict("24 readdir: the absolute listing has IN.TXT", found && count > 0, count);
    for (int i = 0; i < 5; i++)
        lists(same[i].what, same[i].path, "IN.TXT", count);
    count = list("0:/TREE/DIR.TXT", "D.TXT", &found);
    verdict("24 readdir: the absolute listing of DIR.TXT has D.TXT", found && count > 0, count);
    lists("24 readdir: a directory named like a file", "DIR.TXT/", "D.TXT", count);
    expect("24 readdir: a file with a slash", list("A.TXT/", "", &found), -ENOTDIR);
    expect("24 readdir: a file with /.", list("A.TXT/.", "", &found), -ENOTDIR);
    expect("24 readdir: no extension and a slash", list("NOEXT/", "", &found), -ENOTDIR);
    expect("24 readdir: a file in the middle", list("A.TXT/x", "", &found), -ENOTDIR);
    expect("24 readdir: a file", list("A.TXT", "", &found), -ENOTDIR);
    expect("24 readdir: a missing name with a slash", list("MISSING/", "", &found), -ENOENT);
}

int main(void)
{
    expect("chdir into the tree", rorthox_chdir("0:/TREE"), 0);
    opens();
    unlinks();
    renames();
    mkdirs();
    rmdirs();
    readdirs();
    return tap_done();
}
