/*
 * Host check for scripts/tests/fat-directory-grow.sh: the loaders that read a whole subdirectory
 * into the kernel heap (syscall 13, fopen(), and syscalls 6 and 7, which load a program through
 * process_load_with_arguments() and so through the same fopen()) give all of it back, on a grown
 * directory too. A directory of 2 MiB (65,536 slots) can need 2 MiB of heap for each level the
 * path walks; a failure on the way must free what was taken, and so must the end of the process.
 *
 * Builds the real file.c, pparser.c, fat16.c, vfat.c, streamer.c, process.c, task.c, elfloader.c on
 * the disk model of fat-image.c, the heap of kalloc.c (freed memory is poisoned, a double free or a
 * write after free is counted) and the process stand-ins of process-host.c with its file layer
 * renamed away (its fopen() and friends are compiled as stub_*): the files are the real ones, read
 * from leak.img of scripts/tests/lib/dir-grow-fixtures.py.
 *   DIR      three clusters, grown by mtools when it added BLANK.ELF
 *   BIG      2 MiB, 65,536 slots, the last of them BLANK.ELF (mtools)
 *   OVER     2 MiB and one cluster, BLANK.ELF in the first slot of the last cluster
 *   root     BLANK.ELF and SHELL.ELF (the caller process), copies of the same program
 * Every case runs in a child process on a fresh image and heap. After each one: the heap
 * has exactly the allocations it had before, no descriptor is left open, no bad kfree, no write
 * to freed memory; a failed call changed no process slot or task.
 *
 *   open        fopen() "r" of 0:/DIR/BLANK.ELF and 0:/BIG/BLANK.ELF, read back and closed
 *   missing     a name that is not there, in DIR and in BIG (the whole directory is read)
 *   oversize    0:/OVER/BLANK.ELF: whatever the answer, nothing is left allocated
 *   fail-open   every allocation of fopen() of 0:/BIG/BLANK.ELF failing in turn
 *   load        process_load_with_arguments() of the program in DIR and in BIG, then the
 *               process ends (process_terminate): the heap is what it was before the load
 *   load-miss   the same for a name that is not there
 *   fail-load   every allocation of the load of 0:/BIG/BLANK.ELF failing in turn
 *
 * Usage: fat-directory-leak <leak.img> <program.elf>
 * Prints "fat-directory-leak host check: <failed> of <cases> cases failed".
 */
#include "host.h"
#include "kalloc.h"
#include "fat-image.h"
#include "process-host.h"
#include "config.h"
#include "kernel.h"
#include "status.h"
#include "string/string.h"
#include "fs/file.h"
#include "task/task.h"
#include "task/process.h"

int fstat(int fd, struct file_stat *stat);
int fclose(int fd);
int fread(void *ptr, uint32_t size, uint32_t nmemb, int fd);
extern struct file_descriptor *file_descriptors[RORTHOX_MAX_FILE_DESCRIPTORS];

#define NOT_REACHED 10
#define MAX_FILE PROGRAM_FILE_ROOM

static unsigned char program[MAX_FILE];
static int program_size;
static char message[200];
static const char *image_path;

static int open_descriptors(void)
{
    int n = 0;
    for (int i = 0; i < RORTHOX_MAX_FILE_DESCRIPTORS; i++)
    {
        n += file_descriptors[i] != 0;
    }
    return n;
}

// A fresh heap and the image on disk 0, the caller (SHELL.ELF) in slot 0.
static struct process *setup(struct host_snapshot *before)
{
    fimg_open(image_path);
    if (fimg_mount() != 0)
    {
        printf("setup: the image did not mount\n");
        exit(2);
    }
    host_reset();
    struct process *caller = host_load_caller();
    host_reset();
    if (!host_snapshot_take(before, message, sizeof(message)))
    {
        printf("setup: %s\n", message);
        exit(2);
    }
    return caller;
}

// What every case ends with.
static int finished(const char *what, const struct host_snapshot *before)
{
    struct host_snapshot after;
    if (!host_snapshot_take(&after, message, sizeof(message)))
    {
        printf("%s: %s\n", what, message);
        return 1;
    }
    if (host_snapshot_compare(before, &after, message, sizeof(message)))
    {
        printf("%s: %s\n", what, message);
        return 1;
    }
    if (open_descriptors())
    {
        printf("%s: %d descriptors left open\n", what, open_descriptors());
        return 1;
    }
    if (kalloc_bad_frees() || kalloc_poison_errors() || host_paging_problems)
    {
        printf("%s: bad kfree, write after kfree or paging problem\n", what);
        return 1;
    }
    return 0;
}

// fopen() of path: reads the whole file when it opens, closes it. Returns what fopen() did.
static int open_and_read(const char *path)
{
    int fd = fopen(path, "r");
    if (fd <= 0)
    {
        return 0;
    }
    struct file_stat stat;
    static unsigned char copy[MAX_FILE];
    int ok = fstat(fd, &stat) == 0 && (int)stat.filesize == program_size &&
             fread(copy, program_size, 1, fd) == 1 && !memcmp(copy, program, program_size);
    if (fclose(fd) != 0 || !ok)
    {
        return -1;
    }
    return 1;
}

static int open_case(const char *path)
{
    struct host_snapshot before;
    setup(&before);
    if (open_and_read(path) != 1)
    {
        printf("open %s: did not open and read back\n", path);
        return 1;
    }
    return finished(path, &before);
}

static int missing_case(const char *path)
{
    struct host_snapshot before;
    setup(&before);
    if (fopen(path, "r") != 0)
    {
        printf("open %s: opened a name that is not there\n", path);
        return 1;
    }
    return finished(path, &before);
}

static int oversize_case(void)
{
    struct host_snapshot before;
    setup(&before);
    int res = open_and_read("0:/OVER/BLANK.ELF");
    printf("  0:/OVER/BLANK.ELF: %s\n", res == 1 ? "opens" : "refused");
    return finished("0:/OVER/BLANK.ELF", &before);
}

static int fail_open_case(int n)
{
    struct host_snapshot before;
    setup(&before);
    kalloc_fail_at(kalloc_calls() + n);
    int res = open_and_read("0:/BIG/BLANK.ELF");
    if (!kalloc_failed())
    {
        return res == 1 && !finished("fail-open", &before) ? NOT_REACHED : 1;
    }
    if (res == -1)
    {
        printf("fail-open %d: the file that opened did not read back\n", n);
        return 1;
    }
    return finished("fail-open", &before);
}

// The load that syscalls 6 and 7 make, ended at once the way a fault ends it.
static int load_case(const char *path, int expect_load, int fail_at)
{
    struct host_snapshot before;
    setup(&before);
    struct process *child = (struct process *)0x1234;
    if (fail_at)
    {
        kalloc_fail_at(kalloc_calls() + fail_at);
    }
    int res = process_load_with_arguments(path, &child, 0, RORTHOX_PLEDGE_ALL, 0);
    if (fail_at && !kalloc_failed() && res == 0)
    {
        if (process_terminate(child) != 0 || finished(path, &before))
        {
            return 1;
        }
        return NOT_REACHED;
    }
    if (res == 0)
    {
        if (!expect_load && !fail_at)
        {
            printf("load %s: loaded a name that is not there\n", path);
            return 1;
        }
        if (process_terminate(child) != 0)
        {
            printf("load %s: process_terminate failed\n", path);
            return 1;
        }
    }
    else
    {
        if (expect_load && !fail_at)
        {
            printf("load %s: failed with %d\n", path, res);
            return 1;
        }
        if (child != (struct process *)0x1234)
        {
            printf("load %s: *process changed on an error\n", path);
            return 1;
        }
    }
    return finished(path, &before);
}

enum kind
{
    OPEN_DIR, OPEN_BIG, MISSING_DIR, MISSING_BIG, OVERSIZE, FAIL_OPEN, LOAD_DIR, LOAD_BIG, LOAD_MISS, FAIL_LOAD,
};

static int run(enum kind kind, int n)
{
    switch (kind)
    {
    case OPEN_DIR: return open_case("0:/DIR/BLANK.ELF");
    case OPEN_BIG: return open_case("0:/BIG/BLANK.ELF");
    case MISSING_DIR: return missing_case("0:/DIR/NOSUCH.ELF");
    case MISSING_BIG: return missing_case("0:/BIG/NOSUCH.ELF");
    case OVERSIZE: return oversize_case();
    case FAIL_OPEN: return fail_open_case(n);
    case LOAD_DIR: return load_case("0:/DIR/BLANK.ELF", 1, 0);
    case LOAD_BIG: return load_case("0:/BIG/BLANK.ELF", 1, 0);
    case LOAD_MISS: return load_case("0:/BIG/NOSUCH.ELF", 0, 0);
    case FAIL_LOAD: return load_case("0:/BIG/BLANK.ELF", 1, n);
    }
    return 1;
}

static int child(enum kind kind, int n)
{
    int status, pid;
    fflush(0);
    pid = fork();
    if (!pid)
    {
        fflush(0);
        int r = run(kind, n);
        fflush(0);
        _exit(r);
    }
    waitpid(pid, &status, 0);
    if (!WIFEXITED(status))
    {
        printf("case %d/%d died, status 0x%x\n", kind, n, status);
        return 1;
    }
    return WEXITSTATUS(status);
}

static int sweep(const char *name, enum kind kind, int *failed)
{
    int ran = 0;
    for (int n = 1; n <= 40; n++)
    {
        int r = child(kind, n);
        if (r == NOT_REACHED)
        {
            printf("  %s: %d allocations, each failing in turn\n", name, ran);
            return ran;
        }
        ran++;
        *failed += r != 0;
    }
    printf("  %s: more than 40 allocations, stopped\n", name);
    (*failed)++;
    return ran;
}

int main(int argc, char **argv)
{
    if (argc != 3)
    {
        printf("usage: fat-directory-leak <leak.img> <program.elf>\n");
        return 2;
    }
    image_path = argv[1];
    int fd = open(argv[2], O_RDONLY);
    long n = fd < 0 ? -1 : read(fd, program, MAX_FILE);
    if (n <= 0)
    {
        printf("cannot read %s\n", argv[2]);
        return 2;
    }
    program_size = n;
    static const struct { const char *name; enum kind kind; } plain[] = {
        { "open DIR", OPEN_DIR }, { "open BIG", OPEN_BIG }, { "missing in DIR", MISSING_DIR },
        { "missing in BIG", MISSING_BIG }, { "oversize", OVERSIZE }, { "load DIR", LOAD_DIR },
        { "load BIG", LOAD_BIG }, { "load missing", LOAD_MISS },
    };
    int failed = 0, cases = 0;
    for (unsigned i = 0; i < sizeof(plain) / sizeof(plain[0]); i++)
    {
        int r = child(plain[i].kind, 0);
        printf("  %s: %s\n", plain[i].name, r ? "FAILED" : "ok");
        failed += r != 0;
        cases++;
    }
    cases += sweep("fail-open", FAIL_OPEN, &failed);
    cases += sweep("fail-load", FAIL_LOAD, &failed);
    printf("fat-directory-leak host check: %d of %d cases failed\n", failed, cases);
    return failed ? 1 : 0;
}
