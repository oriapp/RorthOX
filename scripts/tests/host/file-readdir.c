/*
 * Host check for scripts/tests/file-readdir.sh: syscall 24 (readdir) through its real handler
 * (kernel/isr80h/fs.c) and the real file.c, pparser.c, fat16.c, vfat.c and streamer.c, on the
 * image disk model (fat-image.c). Built with AddressSanitizer and UndefinedBehaviorSanitizer.
 *
 * The program's memory is a model, so every way a pointer can be bad is easy to set up:
 *
 *   0x00400000  page 0  writable    paths are put here
 *   0x00401000  page 1  writable    the default output buffer (280 bytes at its start)
 *   0x00402000  page 2  writable    (made read-only for one case)
 *   0x00403000  page 3  not the program's; nothing else is the program's either
 *
 * The stand-ins for task.c follow its rules: task_validate_user_span() and task_copy_to_user()
 * need every byte in a writable page of the program (else -EFAULT), task_copy_path_from_user() copies
 * up to the NUL from readable pages (else -EFAULT) and refuses a path with no NUL in its 260 bytes
 * (-EINVARG). The three operands go
 * to the handler as its arguments, as syscall_dispatch() passes them. Every call records:
 *   - whether the whole 280-byte output was checked as writable, before any directory walk
 *     (filesystem->readdir is wrapped to count walks);
 *   - whether any byte of the program's memory changed.
 * A refused call or the end of a listing must leave the program's memory exactly as it was.
 *
 * Parts (each prints "<part>: N checks, 0 failed"):
 *   listing  root and ldir of readdir.img, written to <dir>/host-root.txt and host-ldir.txt in the
 *            fstest.elf format (the script compares them with mdir); every byte of each entry is
 *            set (zero after the names' NUL, reserved zero), directories have size 0
 *   cursor   the end (cursor == slots) gives 0, one past it and 0xFFFFFFFF -EINVARG; a cursor in
 *            the middle of a long-name run gives the short name, never part of a long name (also
 *            when that record has a second LAST flag); a deleted record is skipped; a directory
 *            whose record has a size is listed with size 0
 *   paths    a file, missing names, bad syntax: their errors, no copy-out
 *   pointers bad output and path pointers: -EFAULT, no walk, nothing
 *            written; good pointers at the very edge of the program's memory work
 *   failures every allocation and every disk read failing in turn: an error, nothing written,
 *            nothing left allocated
 *   reads    a full listing of perf.img's DIR (80 clusters, 1,278 entries): each call reads at
 *            most 3 directory sectors and at most 81 FAT sectors, and the whole listing reads
 *            at most the directory's 80 sectors plus 2 per call (a rescan from slot 0 would read
 *            ~50,000)
 *
 * Usage: file-readdir <dir with readdir.img and perf.img>
 * Last line: "file-readdir host check: <failed> of 6 parts failed".
 */
#include "host.h"
#include "kalloc.h"
#include "config.h"
#include "kernel.h"
#include "status.h"
#include "fs/file.h"
#include "string/string.h"
#include "task/task.h"
#include "isr80h/syscall.h"
#include "disk/disk.h"
#include "fat-image.h"
#include "rorthox/file.h"

int __snprintf_chk(char *str, unsigned long size, int flag, unsigned long slen, const char *format, ...);
#define host_snprintf(str, size, ...) __snprintf_chk((str), (size), 0, (size), __VA_ARGS__)
long write(int fd, const void *buf, unsigned long count);
int strcmp(const char *a, const char *b);
#define O_WRITE_NEW (01 | 0100 | 01000)   // O_WRONLY | O_CREAT | O_TRUNC

#define UBASE 0x00400000u
#define PAGE 4096u
#define UPAGES 4
#define PATHS UBASE
#define OUT (UBASE + PAGE)
#define DIRENT 280u

static unsigned char umem[UPAGES * PAGE];
static int page_access[UPAGES];   // 0 = not the program's, 1 = read-only, 2 = writable
static uint32_t operands[3];
static int copy_out_fails;
// Per call: walks of the directory, output checks (and whether one was for the whole output,
// writable, before any walk), copy-outs.
static int walks, validations, validated_whole_first, copies;

static const char *dir;
static int checks, failed;

#define CHECK(cond, ...) do { checks++; if (!(cond)) { failed++; printf("  FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// The user-memory model.
static void user_reset(void)
{
    memset(umem, 0xA5, sizeof(umem));
    for (int i = 0; i < UPAGES; i++) page_access[i] = i < 3 ? 2 : 0;
}

static int user_ok(uint32_t address, uint32_t size, int write)
{
    if (!address || !size || size - 1 > 0xFFFFFFFFu - address || address < UBASE)
    {
        return 0;
    }
    for (uint32_t i = 0; i < size; i++)
    {
        uint32_t page = (address + i - UBASE) / PAGE;
        if (page >= UPAGES || page_access[page] < (write ? 2 : 1))
        {
            return 0;
        }
    }
    return 1;
}

static unsigned char *user(uint32_t address) { return umem + (address - UBASE); }

// Puts a NUL-terminated string at a user address; returns the address.
static uint32_t put(uint32_t address, const char *s)
{
    memcpy(user(address), (void *)s, strlen(s) + 1);
    return address;
}

// Stand-ins for kernel/task/task.c.
static struct task the_task;
struct task *task_current() { return &the_task; }

// fs.c also holds the open-25 handler; listing never calls it.
struct process;
void abort(void);
int process_open_file_policy(struct process *process, const char *path, int mode, FILE_OPEN_POLICY policy)
{
    abort();
    return -1;
}

// Stand-in for kernel/task/process.c: the path relative to a current directory of 0:/.
int path_resolve(const char *cwd, const char *in, char *out, size_t out_size);
int task_copy_path_from_user(struct task *task, struct user_ptr from, char *out, uint32_t size);
int process_path_from_user(struct task *task, struct user_ptr user, char *out, uint32_t size)
{
    char path[RORTHOX_FS_PATH_MAX];
    out[0] = 0;
    int res = task_copy_path_from_user(task, user, path, size);
    return res < 0 ? res : path_resolve("0:/", path, out, size);
}

int task_copy_path_from_user(struct task *task, struct user_ptr from, char *out, uint32_t size)
{
    uint32_t address = from.addr;
    for (uint32_t i = 0; i < size; i++)
    {
        if (!user_ok(address + i, 1, 0))
            return -EFAULT;
        out[i] = *user(address + i);
        if (!out[i]) return 0;
    }
    return -EINVARG;
}

int task_validate_user_span(struct task *task, struct user_ptr span, uint32_t size, int write)
{
    uint32_t address = span.addr;
    validations++;
    if (validations == 1 && walks == 0 && address == operands[2] && size == DIRENT && write)
    {
        validated_whole_first = 1;
    }
    return user_ok(address, size, write) ? 0 : -EFAULT;
}

int task_copy_to_user(struct task *task, struct user_ptr to, const void *source, uint32_t size)
{
    uint32_t destination = to.addr;
    copies++;
    if (copy_out_fails || !user_ok(destination, size, 1))
        return -EFAULT;
    memcpy(user(destination), (void *)source, size);
    return 0;
}

static int (*real_readdir)(struct disk *, struct path_part *, uint32_t, struct rorthox_dirent *);
static int counting_readdir(struct disk *disk, struct path_part *path, uint32_t cursor, struct rorthox_dirent *out)
{
    walks++;
    return real_readdir(disk, path, cursor, out);
}

static void mount(const char *image)
{
    static const char *opened;
    char path[512];
    host_snprintf(path, sizeof(path), "%s/%s", dir, image);
    if (opened != image)   // nothing here writes: a fresh mount of the same bytes is enough
    {
        fimg_open(path);
        opened = image;
    }
    if (fimg_mount() < 0)
    {
        printf("file-readdir: %s does not mount\n", image);
        exit(2);
    }
    // The filesystem's table is const: count through a copy the disk points at.
    static struct filesystem counting_fs;
    const struct filesystem *fs = disk_get(0)->filesystem;
    if (!real_readdir) real_readdir = fs->readdir;
    counting_fs = *fs;
    counting_fs.readdir = counting_readdir;
    disk_get(0)->filesystem = &counting_fs;
}

// Fills the stack below this point, so a byte of the handler's entry it doesn't set shows as 0x5A.
static void __attribute__((noinline)) dirty_stack(void)
{
    volatile unsigned char junk[16384];
    for (unsigned i = 0; i < sizeof(junk); i++) junk[i] = 0x5A;
}

static unsigned char before[sizeof(umem)];
static int changed;

// One syscall 24 with these operands, as the int 0x80 handler sees it.
static int call(uint32_t path, uint32_t cursor, uint32_t out)
{
    operands[0] = path;
    operands[1] = cursor;
    operands[2] = out;
    walks = validations = validated_whole_first = copies = 0;
    memcpy(before, umem, sizeof(umem));
    dirty_stack();
    int res = (int)HOST_SYSCALL(readdir, operands[0], operands[1], operands[2]);
    changed = memcmp(before, umem, sizeof(umem)) != 0;
    return res;
}

static struct rorthox_dirent *entry(uint32_t out) { return (struct rorthox_dirent *)user(out); }

// Every byte of a written entry is set: names NUL-terminated and zero after the NUL, reserved
// zero, attributes one byte, directories size 0.
static int whole(const struct rorthox_dirent *e)
{
    struct rorthox_dirent expect;
    memset(&expect, 0, sizeof(expect));
    expect.filesize = e->filesize;
    expect.attributes = e->attributes;
    if (strnlen(e->name, sizeof(e->name)) == sizeof(e->name) ||
        strnlen(e->short_name, sizeof(e->short_name)) == sizeof(e->short_name))
    {
        return 0;
    }
    strncpy(expect.name, e->name, sizeof(expect.name));
    strncpy(expect.short_name, e->short_name, sizeof(expect.short_name));
    return memcmp(&expect, (void *)e, sizeof(expect)) == 0 && e->attributes <= 0xFF &&
           (!(e->attributes & 0x10) || e->filesize == 0);
}

// A refused call: this status, no walk, nothing written. A call that needs a walk to know its
// answer (a missing name) is checked with refused_after_walk.
#define REFUSED(res, status, what) \
    CHECK((res) == (status) && !walks && !changed, "%s: got %d (want %d), walks %d, memory %s", what, res, status, walks, changed ? "changed" : "same")
#define REFUSED_AFTER_WALK(res, status, what) \
    CHECK((res) == (status) && validated_whole_first && !changed, "%s: got %d (want %d), output %schecked first, memory %s", what, res, status, validated_whole_first ? "" : "not ", changed ? "changed" : "same")

static void part(const char *name, int before_failed, int before_checks)
{
    printf("  %s: %d checks, %d failed\n", name, checks - before_checks, failed - before_failed);
}

// Lists path from cursor 0 into <dir>/<file>; returns the entry count (-1 on a failed call).
static int list(const char *path, const char *file, uint32_t *end)
{
    char name[512], line[400];
    host_snprintf(name, sizeof(name), "%s/%s", dir, file);
    int f = open(name, O_WRITE_NEW, 0644);
    uint32_t cursor = 0;
    int count = 0;
    for (;;)
    {
        user_reset();
        int next = call(put(PATHS, path), cursor, OUT);
        CHECK(validated_whole_first, "%s cursor %u: the output was not checked whole before the walk", path, cursor);
        if (next <= 0)
        {
            CHECK(next == 0 && !changed, "%s cursor %u: the end gave %d, memory %s", path, cursor, next, changed ? "changed" : "same");
            break;
        }
        struct rorthox_dirent *e = entry(OUT);
        CHECK((uint32_t)next > cursor && whole(e), "%s cursor %u: next %d, entry not fully set", path, cursor, next);
        host_snprintf(line, sizeof(line), "entry %d %u %u %s | %s\n", next, e->filesize, e->attributes, e->name, e->short_name);
        write(f, line, strlen(line));
        cursor = next;
        if (++count > 2000) break;
    }
    close(f);
    *end = cursor;
    return count;
}

static int root_slots(void) { return fimg_durable()[17] | fimg_durable()[18] << 8; }

// Image offsets, from the BPB: the root record with this 11-byte name, and the first data byte
// of the directory a root record points at.
static long bpb(int at, int size) { const unsigned char *b = fimg_durable(); return size == 1 ? b[at] : b[at] | b[at + 1] << 8; }
static long root_start(void) { return (bpb(14, 2) + bpb(16, 1) * bpb(22, 2)) * bpb(11, 2); }
static long root_record(const char *name11)
{
    const unsigned char *b = fimg_durable();
    for (long at = root_start(); at < root_start() + root_slots() * 32; at += 32)
    {
        if (memcmp((void *)(b + at), (void *)name11, 11) == 0 && b[at + 11] != 0x0F) return at;
    }
    return -1;
}
static long ldir_data(long record)
{
    long cluster = bpb(record + 26, 2);
    return root_start() + root_slots() * 32 + (cluster - 2) * bpb(13, 1) * bpb(11, 2);
}

static void listing_part(void)
{
    int f0 = failed, c0 = checks;
    uint32_t end;
    mount("readdir.img");
    int base = kalloc_live();
    CHECK(list("0:/", "host-root.txt", &end) > 0, "root listing");
    CHECK(list("0:/ldir", "host-ldir.txt", &end) > 0, "ldir listing");
    CHECK(list("0:/LDIR", "host-ldir-upper.txt", &end) > 0, "LDIR listing");
    CHECK(kalloc_live() == base && !kalloc_bad_frees(), "listings left %d allocations", kalloc_live() - base);
    part("listing", f0, c0);
}

// Finds the short record of name in ldir (by listing) and returns its next cursor.
static int next_of(const char *name)
{
    uint32_t cursor = 0;
    for (int i = 0; i < 100; i++)
    {
        user_reset();
        int next = call(put(PATHS, "0:/ldir"), cursor, OUT);
        if (next <= 0) return -1;
        if (strcmp(entry(OUT)->name, (char *)name) == 0) return next;
        cursor = next;
    }
    return -1;
}

static void cursor_part(void)
{
    int f0 = failed, c0 = checks, res;
    mount("readdir.img");
    uint32_t slots = root_slots(), ldir_slots = 2048 / 32;   // ldir: one 2 KiB cluster
    struct { const char *path; uint32_t cursor; int status; } bounds[] = {
        {"0:/", slots, 0}, {"0:/", slots - 1, 0}, {"0:/", slots + 1, -EINVARG}, {"0:/", 0xFFFFFFFFu, -EINVARG},
        {"0:/ldir", ldir_slots, 0}, {"0:/ldir", ldir_slots - 1, 0}, {"0:/ldir", ldir_slots + 1, -EINVARG},
        {"0:/ldir", 0x80000000u, -EINVARG},
    };
    for (unsigned i = 0; i < sizeof(bounds) / sizeof(bounds[0]); i++)
    {
        user_reset();
        res = call(put(PATHS, bounds[i].path), bounds[i].cursor, OUT);
        REFUSED_AFTER_WALK(res, bounds[i].status, bounds[i].path);
        CHECK(walks == 1 && !copies, "%s cursor %u: %d walks, %d copy-outs", bounds[i].path, bounds[i].cursor, walks, copies);
    }
    // 'Long child.txt' has two long-name records before its short record (next - 1).
    const char *names[] = {"Long child.txt", "Hidden long name.txt"};
    const char *aliases[] = {"LONGCH~1.TXT", "HIDDEN~1.TXT"};
    for (int i = 0; i < 2; i++)
    {
        int next = next_of(names[i]);
        CHECK(next > 3, "%s not listed", names[i]);
        user_reset();
        res = call(put(PATHS, "0:/ldir"), next - 3, OUT);
        CHECK(res == next && strcmp(entry(OUT)->name, (char *)names[i]) == 0, "cursor at the first record of %s: %d '%s'", names[i], res, entry(OUT)->name);
        for (int k = 2; k >= 1; k--)
        {
            user_reset();
            res = call(put(PATHS, "0:/ldir"), next - k, OUT);
            CHECK(res == next && strcmp(entry(OUT)->name, (char *)aliases[i]) == 0 &&
                  strcmp(entry(OUT)->short_name, (char *)aliases[i]) == 0 && whole(entry(OUT)),
                  "cursor %d records into %s: %d '%s' (want its short name)", 3 - k, names[i], res, entry(OUT)->name);
        }
    }
    // The deleted record right after short.txt (gone.txt, slot 3) is skipped.
    int after_short = next_of("short.txt");
    user_reset();
    res = call(put(PATHS, "0:/ldir"), after_short, OUT);
    CHECK(res == next_of("Hidden long name.txt") && strcmp(entry(OUT)->name, "Hidden long name.txt") == 0,
          "the deleted record after short.txt is not skipped: %d '%s'", res, entry(OUT)->name);

    // Crafted copies (changed in memory, then changed back). 'Long child.txt' is two long-name
    // records, 0x42 ("t") and 0x01 ("Long child.tx"), then LONGCH~1. With the LAST flag also on
    // the second one, a cursor there must still give the short name, not "Long child.tx".
    unsigned char *img = fimg_durable();
    long ldir_record = root_record("LDIR       "), child = next_of("Long child.txt");
    long second = ldir_record < 0 ? -1 : ldir_data(ldir_record) + (child - 2) * 32;
    CHECK(second > 0 && img[second] == 0x01 && img[second + 11] == 0x0F, "no long-name record 0x01 before LONGCH~1");
    if (second > 0)
    {
        img[second] = 0x41;
        mount("readdir.img");
        user_reset();
        res = call(put(PATHS, "0:/ldir"), child - 2, OUT);
        CHECK(res == child && strcmp(entry(OUT)->name, "LONGCH~1.TXT") == 0,
              "cursor at a second LAST record: %d '%s' (want LONGCH~1.TXT)", res, entry(OUT)->name);
        img[second] = 0x01;
    }
    // ldir's own record says 1234 bytes: a directory is still listed with size 0.
    if (ldir_record > 0)
    {
        img[ldir_record + 28] = 0xD2;
        img[ldir_record + 29] = 0x04;
        mount("readdir.img");
        uint32_t cursor = 0;
        int found = 0;
        while ((res = (user_reset(), call(put(PATHS, "0:/"), cursor, OUT))) > 0)
        {
            if (strcmp(entry(OUT)->name, "ldir") == 0)
            {
                found = 1;
                CHECK(entry(OUT)->filesize == 0 && entry(OUT)->attributes == 0x10, "ldir with a size in its record: size %u", entry(OUT)->filesize);
            }
            cursor = res;
        }
        CHECK(found, "ldir not listed");
        img[ldir_record + 28] = img[ldir_record + 29] = 0;
        mount("readdir.img");
    }
    part("cursor", f0, c0);
}

static void paths_part(void)
{
    int f0 = failed, c0 = checks, res;
    mount("readdir.img");
    struct
    {
        const char *path;
        int status;
        int walked;
    } cases[] = {
        {"0:/fstest.elf", -ENOTDIR, 1},
        {"0:/ldir/short.txt", -ENOTDIR, 1},
        {"0:/missing", -ENOENT, 1},
        {"0:/ldir/missing", -ENOENT, 1},
        {"0:/missing/ldir", -ENOENT, 1},
        {"0:/RORTHOX", -ENOENT, 1}, // the volume label is not a directory
        {"0:/ldir/short.txt/", -ENOTDIR, 1},
        {"0:/fstest.elf/x", -ENOTDIR, 1},
        {"fstest.elf/", -ENOTDIR, 1},
        {"ldir/missing/", -ENOENT, 1},
        {"missing/", -ENOENT, 1},
        {"1:/", -EINVARG, 0},
        {"", -EINVARG, 0},
        {"0:/a*b", -EINVARG, 0},
        {"0://", -EINVARG, 0},
        {"ldir//", -EINVARG, 0},
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        user_reset();
        res = call(put(PATHS, cases[i].path), 0, OUT);
        if (cases[i].walked) { REFUSED_AFTER_WALK(res, cases[i].status, cases[i].path); }
        else { REFUSED(res, cases[i].status, cases[i].path); }
        CHECK(!copies, "%s: copied out", cases[i].path);
    }
    // Dots, one trailing slash and relative names resolve first: the same first entry and cursor as the absolute path.
    const char *same[][2] = {{"0:/ldir/", "0:/ldir"}, {"0:/ldir/.", "0:/ldir"}, {"ldir", "0:/ldir"}, {"./ldir/", "0:/ldir"}, {"/ldir", "0:/ldir"}, {"ldir/../ldir", "0:/ldir"}, {"0:/../", "0:/"}, {"/", "0:/"}, {".", "0:/"}, {"ldir/..", "0:/"}};
    for (unsigned i = 0; i < sizeof(same) / sizeof(same[0]); i++)
    {
        user_reset();
        res = call(put(PATHS, same[i][1]), 0, OUT);
        struct rorthox_dirent want = *entry(OUT);
        user_reset();
        int got = call(put(PATHS, same[i][0]), 0, OUT);
        CHECK(res > 0 && got == res && memcmp(&want, entry(OUT), sizeof(want)) == 0 && whole(entry(OUT)), "%s lists like %s: %d (want %d)",
              same[i][0], same[i][1], got, res);
    }
    part("paths", f0, c0);
}

static void pointers_part(void)
{
    int f0 = failed, c0 = checks, res;
    char text[400];
    mount("readdir.img");
    uint32_t end_cursor = root_slots();   // the end: a good call returns 0 and writes nothing
    uint32_t edge = UBASE + 3 * PAGE;     // the first byte that isn't the program's
    for (int pass = 0; pass < 2; pass++)
    {
        uint32_t k = pass ? end_cursor : 0;
        // Output pointers.
        user_reset();
        res = call(put(PATHS, "0:/"), k, 0);
        REFUSED(res, -EFAULT, "output NULL");
        user_reset();
        res = call(put(PATHS, "0:/"), k, 0x00100000);
        REFUSED(res, -EFAULT, "output in the kernel");
        user_reset();
        res = call(put(PATHS, "0:/"), k, UBASE - 140);
        REFUSED(res, -EFAULT, "output starting before the program's memory");
        user_reset();
        res = call(put(PATHS, "0:/"), k, edge - DIRENT + 1);
        REFUSED(res, -EFAULT, "output with its last byte on a page that isn't the program's");
        user_reset();
        res = call(put(PATHS, "0:/"), k, edge - 140);
        REFUSED(res, -EFAULT, "output across into a page that isn't the program's");
        user_reset();
        page_access[2] = 1;
        res = call(put(PATHS, "0:/"), k, UBASE + 2 * PAGE);
        REFUSED(res, -EFAULT, "output in a read-only page");
        user_reset();
        page_access[2] = 1;
        res = call(put(PATHS, "0:/"), k, UBASE + 2 * PAGE - 8);
        REFUSED(res, -EFAULT, "output with all but 8 bytes in a read-only page");
        user_reset();
        res = call(put(PATHS, "0:/"), k, 0xFFFFFF00u);
        REFUSED(res, -EFAULT, "output wrapping past 4 GiB");
        user_reset();
        res = call(put(PATHS, "0:/"), k, edge - DIRENT);
        CHECK(res == (pass ? 0 : 2) && validated_whole_first && (pass ? !changed : whole(entry(edge - DIRENT))),
              "output ending at the edge of the program's memory: %d", res);
        // Path pointers.
        user_reset();
        res = call(0, k, OUT);
        REFUSED(res, -EFAULT, "path NULL");
        user_reset();
        res = call(0x00100000, k, OUT);
        REFUSED(res, -EFAULT, "path in the kernel");
        user_reset();
        memcpy(user(edge - 7), "0:/ldir", 7);
        res = call(edge - 7, k, OUT);
        REFUSED(res, -EFAULT, "path unterminated at a page that isn't the program's");
        user_reset();
        res = call(put(edge - 8, "0:/ldir"), pass ? 64 : 0, OUT);
        CHECK(res == (pass ? 0 : 3), "path ending at the edge of the program's memory: %d", res);
        user_reset();
        memcpy(user(PATHS), "0:/", 3);
        memset(user(PATHS + 3), 'a', 400);
        res = call(PATHS, k, OUT);
        REFUSED(res, -EINVARG, "path with no NUL in 260 bytes");
        user_reset();
        memcpy(text, "0:/ldir/", 8);
        memset(text + 8, 'a', 251);
        text[259] = 0;   // 259 characters: the longest path; ldir has no such name
        res = call(put(PATHS, text), k, OUT);
        REFUSED_AFTER_WALK(res, -ENOENT, "259-character path");
        user_reset();
        page_access[0] = 0;
        res = call(PATHS, k, OUT);
        REFUSED(res, -EFAULT, "path in a page that isn't the program's");
    }
    // A copy-out that fails after a good walk: an error, nothing written.
    user_reset();
    copy_out_fails = 1;
    res = call(put(PATHS, "0:/"), 0, OUT);
    copy_out_fails = 0;
    CHECK(res == -EFAULT && copies == 1 && !changed, "failed copy-out: %d, memory %s", res, changed ? "changed" : "same");
    part("pointers", f0, c0);
}

static void failures_part(void)
{
    int f0 = failed, c0 = checks;
    const char *paths[] = {"0:/", "0:/ldir"};
    for (int p = 0; p < 2; p++)
    {
        for (int cursor = 0; cursor <= 9; cursor += 3)
        {
            int n, res = -1;
            for (n = 1; n < 64; n++)
            {
                mount("readdir.img");
                int base = kalloc_live();
                fimg_fail_alloc(n);
                user_reset();
                res = call(put(PATHS, paths[p]), cursor, OUT);
                int hit = kalloc_failed();
                fimg_fail_alloc(0);
                CHECK(kalloc_live() == base && !kalloc_bad_frees(), "%s allocation %d fails: %d left", paths[p], n, kalloc_live() - base);
                if (!hit) break;
                CHECK(res == -ENOMEM && !changed, "%s cursor %d allocation %d fails: got %d, memory %s", paths[p], cursor, n, res, changed ? "changed" : "same");
            }
            CHECK(n > 1 && res >= 0, "%s cursor %d: no allocation reached or no result (%d)", paths[p], cursor, res);
            for (n = 1; n < 64; n++)
            {
                mount("readdir.img");
                int base = kalloc_live();
                fimg_fail_read(n, -EIO);
                user_reset();
                int before_failed = fimg_counts.failed;
                res = call(put(PATHS, paths[p]), cursor, OUT);
                int hit = fimg_counts.failed != before_failed;
                fimg_fail_read(0, 0);
                CHECK(kalloc_live() == base, "%s read %d fails: %d left", paths[p], n, kalloc_live() - base);
                if (!hit) break;
                CHECK(res < 0 && !changed, "%s cursor %d read %d fails: got %d, memory %s", paths[p], cursor, n, res, changed ? "changed" : "same");
            }
            CHECK(p == 0 || n > 1, "%s cursor %d: no disk read reached", paths[p], cursor);
        }
    }
    part("failures", f0, c0);
}

static void reads_part(void)
{
    int f0 = failed, c0 = checks;
    mount("perf.img");
    const unsigned char *b = fimg_durable();
    long res_sectors = b[14] | b[15] << 8, spf = b[22] | b[23] << 8;
    long fat_end = res_sectors + 2 * spf, data = fat_end + (root_slots() * 32) / 512;
    uint32_t cursor = 0;
    long total_data = 0, total_fat = 0, max_data = 0, max_fat = 0, calls = 0;
    int count = 0;
    char want[16];
    for (;;)
    {
        user_reset();
        uint32_t path = put(PATHS, "0:/DIR");
        fimg_reset_counts();
        int next = call(path, cursor, OUT);
        long d = 0, f = 0;
        for (long s = res_sectors; s < fimg_sectors(); s++)
        {
            if (s >= data) d += fimg_read_count(s);
            else if (s < fat_end) f += fimg_read_count(s);
        }
        calls++;
        total_data += d;
        total_fat += f;
        if (d > max_data) max_data = d;
        if (f > max_fat) max_fat = f;
        if (next <= 0)
        {
            CHECK(next == 0 && !changed, "DIR end at cursor %u: %d", cursor, next);
            break;
        }
        host_snprintf(want, sizeof(want), "F%07d", count + 2);
        CHECK(strcmp(entry(OUT)->name, want) == 0 && (uint32_t)next == (count == 0 ? 3 : cursor + 1),
              "DIR entry %d: '%s' next %d", count, entry(OUT)->name, next);
        cursor = next;
        if (++count > 1300) break;
    }
    CHECK(count == 1278 && cursor == 1280, "DIR: %d entries, end cursor %u", count, cursor);
    CHECK(max_data <= 3, "a call read %ld directory sectors (at most 3)", max_data);
    CHECK(max_fat <= 81, "a call read %ld FAT sectors (at most 81: the chain's 80 clusters each in its own FAT sector, plus one)", max_fat);
    CHECK(total_data <= 80 + 2 * calls, "the listing read %ld directory sectors in %ld calls (at most 80 + 2 per call)", total_data, calls);
    printf("  reads: %ld calls read %ld directory sectors (at most %ld in one call) and %ld FAT sectors (at most %ld in one call)\n",
           calls, total_data, max_data, total_fat, max_fat);
    part("reads", f0, c0);
}

int main(int argc, char **argv)
{
    if (argc != 2)
    {
        printf("usage: file-readdir <fixtures dir>\n");
        return 2;
    }
    dir = argv[1];
    int parts_failed = 0, f;
    void (*parts[])(void) = {listing_part, cursor_part, paths_part, pointers_part, failures_part, reads_part};
    for (unsigned i = 0; i < sizeof(parts) / sizeof(parts[0]); i++)
    {
        f = failed;
        parts[i]();
        parts_failed += failed != f;
    }
    printf("file-readdir host check: %d of 6 parts failed\n", parts_failed);
    return parts_failed != 0;
}
