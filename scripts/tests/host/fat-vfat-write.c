/*
 * Host check for scripts/tests/fat-vfat-write.sh: creating, truncating and appending to files through
 * the extended open (file_open_policy(..., FILE_OPEN_EXTENDED), the internal entry a new-name syscall
 * will use), with the real kernel/fs/fat/fat16.c included to reach its reservation functions. Built with
 * AddressSanitizer and UndefinedBehaviorSanitizer, on the disk model of scripts/tests/host/fat-image.c.
 * Every expected record, position and answer comes from the fixture script
 * (scripts/tests/lib/vfat-write-fixtures.py: long-name records equal to mtools') and from the layout
 * rules, never from the code under test.
 *
 * Usage:
 *   fat-vfat-write create <image> <out dir> <mode> <expected records> [export]
 *       creates 'nnn...n.txt' (255 characters, 251 in a subdirectory: 20 long-name records and the alias
 *       NNNNNN~1.TXT, 21 slots) in one of four layouts (0 empty root, 1 the full directory DIR of
 *       dir-grow-fixtures.py, 2 a root with exactly 21 free slots at its end, 3 a root with 21 deleted
 *       long-name slots, 4 an empty root with a deleted record behind the 21 slots), then checks:
 *         - a successful create is durable: the records are the expected bytes in the expected slots,
 *           the replacement end mark is behind them, the file reads back, appends, truncates, remounts;
 *         - the ledger: every long-name record is durable before the short entry is first written, and
 *           in every crash cut of every write and flush (every subset of the pending sectors, the latest
 *           version of each sector) a live short entry has all its records, and a directory chain
 *           never reaches a cluster that is not in both FAT copies (growth);
 *         - every allocation, write and flush, and a sample of the disk reads (the first four, the last
 *           eight, every third other one), failing in turn: nothing written before the first write, the
 *           heap as it was, later changes refused after a failed write, no live short entry without
 *           its records.
 *       'export' writes every distinct durable state (each crash cut) as an image for fsck.fat, and
 *       cuts.txt (image name, live or dead).
 *   fat-vfat-write cases <fixtures dir> <out dir>
 *       the remaining cases, each in a child process on a fresh image: names of every kind, refusals
 *       (hidden live record, orphan long name, full and short root), a long name the kernel can't use
 *       (damaged, non-ASCII, reserved attribute bits), a read-only parent, a creation parent record
 *       without a cluster, a reservation that went stale before the extension, a drive that ends inside
 *       the directory, and the legacy open (which must go on doing exactly what it did).
 */
#include "host.h"
#include "kalloc.h"
#include "fat-image.h"
#include "fs/fat/fat16.c"

void *malloc(unsigned long);
void free(void *);
long write(int fd, const void *buf, unsigned long count);
long lseek(int fd, long offset, int whence);
int ftruncate(int fd, long length);
int __snprintf_chk(char *, unsigned long, int, unsigned long, const char *, ...);
#define fmt(s, ...) __snprintf_chk(s, sizeof(s), 0, sizeof(s), __VA_ARGS__)
#define CHECK(c) do { if (!(c)) { printf("FAIL %d: %s\n", __LINE__, #c); failures++; } } while (0)

static int failures;
static int root, data, spc, first, growth, endpos, export_cuts, positions[21];
static char name[256], path[300], outdir[512], fixtures[512];
static uint8_t expected[640];

static int get16(const uint8_t *p) { return p[0] | p[1] << 8; }
static void mount(void)
{
    CHECK(fimg_mount() == 0);
    fimg_ledger_reset();
    fimg_reset_counts();
}
static int open_long(const char *p, int mode) { return file_open_policy(p, mode, FILE_OPEN_EXTENDED); }
// fimg_export() with the all-zero sectors left as holes: images of 16 MiB that are mostly empty cost little.
static int export_sparse(const uint8_t **view, const char *file)
{
    static const uint8_t zero[512];
    int fd = open(file, 0x241, 0644);   // O_WRONLY | O_CREAT | O_TRUNC
    int ok = fd >= 0;
    for (long s = 0; ok && s < fimg_sectors(); s++)
    {
        if (memcmp((void *)view[s], (void *)zero, 512))
        {
            ok = lseek(fd, s * 512, 0) == s * 512 && write(fd, view[s], 512) == 512;
        }
    }
    ok = ok && ftruncate(fd, fimg_file_bytes()) == 0;
    if (fd >= 0)
    {
        close(fd);
    }
    return ok ? 0 : -1;
}
static void save(const char *tag)
{
    char file[600];
    fmt(file, "%s/%s.img", outdir, tag);
    CHECK(export_sparse(fimg_view_durable(), file) == 0);
}
// Sector numbers of the root and of the data area of the image in memory.
static void geometry(void)
{
    uint8_t *b = fimg_durable();
    spc = b[13];
    root = get16(b + 14) + 2 * get16(b + 22);
    data = root + get16(b + 17) * 32 / 512;
}
static void load(const char *image)
{
    char file[600];
    fmt(file, "%s/%s", fixtures, image);
    fimg_open(file);
    geometry();
}
static const uint8_t *at(const uint8_t **v, int pos) { return v[pos / 512] + pos % 512; }
static int live_slot(const uint8_t *e) { return e[0] && e[0] != 0xE5; }
static void write_file(const char *file, const void *bytes, int n)
{
    int fd = open(file, 0x241, 0644);   // O_WRONLY | O_CREAT | O_TRUNC
    CHECK(fd >= 0 && write(fd, bytes, n) == n);
    close(fd);
}
// A copy of the durable media, and a comparison with it.
static uint8_t *snapshot(void)
{
    uint8_t *s = malloc(fimg_sectors() * 512);
    memcpy(s, fimg_durable(), fimg_sectors() * 512);
    return s;
}
static int unchanged_since(const uint8_t *s)
{
    const uint8_t **v = fimg_view_durable();
    for (long i = 0; i < fimg_sectors(); i++)
    {
        if (memcmp((void *)v[i], (void *)(s + i * 512), 512))
        {
            return 0;
        }
    }
    return 1;
}

/* ---- create: the 21-slot name in one of four layouts ---- */

static int states, nhashes, manifest_length;
static unsigned long hashes[1024];
static char manifest[1024 * 24];

// One state of the media: the invariants of the write order. Returns 1 if it holds a live, reachable short entry.
static int check_view(const uint8_t **v)
{
    if (growth)
    {
        int reached = 0, rs = get16(fimg_durable() + 14), spf = get16(fimg_durable() + 22);
        int wanted = spc == 1 ? 7 : 4;
        for (int copy = 0; copy < 2; copy++)
        {
            int cluster = 2;
            for (int n = 0; n < 5 && cluster < 0xFFF8; n++)
            {
                CHECK(cluster >= 2 && cluster <= 7);
                if (cluster < 2 || cluster > 7)
                {
                    return 0;
                }
                if (cluster == wanted)
                {
                    reached = 1;
                }
                cluster = get16(at(v, (rs + copy * spf) * 512 + cluster * 2));
            }
            CHECK(cluster >= 0xFFF8);
        }
        if (!reached)
        {
            return 0;
        }
    }
    const uint8_t *entry = at(v, positions[20]);
    if (!live_slot(entry))
    {
        return 0;
    }
    CHECK(!memcmp((void *)entry, "NNNNNN~1TXT", 11));
    CHECK(entry[11] == 32 && entry[12] == 0 && get16(entry + 16) == 33 && get16(entry + 24) == 33);
    for (int i = 0; i < 20; i++)
    {
        CHECK(!memcmp((void *)at(v, positions[i]), expected + i * 32, 32));
    }
    if (endpos >= 0)
    {
        CHECK(!at(v, endpos)[0]);
    }
    return 1;
}
static unsigned long state_hash(const uint8_t **v)
{
    unsigned long h = 1469598103934665603UL;
    // The namespace slots and both FATs tell the relevant metadata states apart, whatever the free data holds.
    for (int s = get16(fimg_durable() + 14); s < root + 32; s++)
    {
        for (int j = 0; j < 512; j++)
        {
            h = (h ^ v[s][j]) * 1099511628211UL;
        }
    }
    if (growth)
    {
        for (int i = 0; i < 21; i++)
        {
            for (int j = 0; j < 32; j++)
            {
                h = (h ^ at(v, positions[i])[j]) * 1099511628211UL;
            }
        }
    }
    return h;
}
static void inspect_view(const uint8_t **v)
{
    int live = check_view(v);
    states++;
    if (!export_cuts)
    {
        return;
    }
    unsigned long hash = state_hash(v);
    for (int i = 0; i < nhashes; i++)
    {
        if (hashes[i] == hash)
        {
            return;
        }
    }
    CHECK(nhashes < 1024);
    if (nhashes >= 1024)
    {
        return;
    }
    hashes[nhashes++] = hash;
    char file[600];
    fmt(file, "%s/cut-%03d.img", outdir, nhashes);
    CHECK(export_sparse(v, file) == 0);
    unsigned long room = sizeof(manifest) - manifest_length;
    manifest_length += __snprintf_chk(manifest + manifest_length, room, 0, room, "cut-%03d.img\t%s\n", nhashes, live ? "live" : "dead");
}
// Every write and flush boundary of the ledger, with every subset of the sectors still pending there.
static void ledger(void)
{
    int start = 0;
    for (int n = 1; n <= fimg_ledger_count(); n++)
    {
        const struct fimg_record *r = fimg_ledger(n - 1);
        if (r->status || r->kind == FIMG_READ)
        {
            continue;
        }
        if (r->kind == FIMG_WRITE && r->lba == positions[20] / 512 && r->data[positions[20] % 512] == 'N')
        {
            // The short entry's first write: every long-name record is already durable.
            const uint8_t **before = fimg_cut(n - 1, 0);
            for (int i = 0; i < 20; i++)
            {
                CHECK(!memcmp((void *)at(before, positions[i]), expected + i * 32, 32));
            }
        }
        if (r->kind == FIMG_FLUSH)
        {
            start = n;
        }
        int pending = fimg_cut_pending(n);
        CHECK(pending <= 32);
        if (pending > 32)
        {
            return;
        }
        int groups = 0, used = 0, counts[32] = {0}, versions[32][32];
        long sectors[32];
        for (int i = start; i < n; i++)
        {
            const struct fimg_record *w = fimg_ledger(i);
            if (w->kind != FIMG_WRITE || w->status)
            {
                continue;
            }
            int g = 0;
            while (g < groups && sectors[g] != w->lba)
            {
                g++;
            }
            if (g == groups)
            {
                sectors[groups++] = w->lba;
            }
            versions[g][counts[g]++] = used++;
        }
        CHECK(used == pending);
        int combinations = 1;
        for (int g = 0; g < groups; g++)
        {
            combinations *= counts[g] + 1;
        }
        // Every subset of the pending writes collapses to the latest retained version of each sector.
        for (int combination = 0; combination < combinations; combination++)
        {
            uint8_t keep[32] = {0};
            int value = combination;
            for (int g = 0; g < groups; g++)
            {
                int version = value % (counts[g] + 1);
                value /= counts[g] + 1;
                if (version)
                {
                    keep[versions[g][version - 1]] = 1;
                }
            }
            inspect_view(fimg_cut(n, keep));
        }
    }
    printf("ledger: %d crash states, %d distinct metadata states\n", states, nhashes);
}
static void locate(int mode)
{
    uint8_t *b = fimg_durable();
    growth = mode == 1;
    geometry();
    first = 0;
    while (b[root * 512 + first * 32])
    {
        first++;
    }
    if (mode == 2)
    {
        // Fill the root up to exactly 21 free slots at its end.
        for (int i = first; i < 491; i++)
        {
            uint8_t *r = b + root * 512 + i * 32;
            char s[12];
            fmt(s, "B%07d", i);
            memcpy(r, s, 8);
            memset(r + 8, ' ', 3);
            r[11] = 32;
        }
        first = 491;
    }
    if (mode == 3)
    {
        // 21 deleted long-name slots (0xE5 over the first byte, attribute 0x0F) at the end.
        for (int i = 0; i < 21; i++)
        {
            b[root * 512 + (first + i) * 32] = 0xE5;
            b[root * 512 + (first + i) * 32 + 11] = 15;
        }
    }
    if (mode == 4)
    {
        // A deleted record right behind the free run: the new end mark must replace its first byte.
        uint8_t *r = b + root * 512 + (first + 21) * 32;
        memcpy(r, "?LDFILE TXT", 11);
        r[0] = 0xE5;
        r[11] = 32;
    }
    int cb = spc * 512;
    for (int i = 0; i < 21; i++)
    {
        // Growth: DIR's two clusters are full, so the 21 slots are the first of the new clusters (4, then 7 with 512-byte clusters).
        positions[i] = growth ? (data + (i * 32 < cb ? 2 : 5) * spc) * 512 + (i * 32) % cb : root * 512 + (first + i) * 32;
    }
    endpos = mode == 2 ? -1 : growth ? (data + (21 * 32 < cb ? 2 : 5) * spc) * 512 + (21 * 32) % cb : root * 512 + (first + 21) * 32;
    fmt(path, growth ? "0:/DIR/%s" : "0:/%s", name);
}
static void action(int failure_kind, int nth)
{
    mount();
    int live = kalloc_live();
    if (failure_kind == 1)
    {
        fimg_fail_alloc(nth);
    }
    if (failure_kind == 2)
    {
        fimg_fail_read(nth, -EIO);
    }
    if (failure_kind == 3)
    {
        fimg_fail_write(nth, -EIO);
    }
    if (failure_kind == 4)
    {
        fimg_fail_flush(nth, -EIO);
    }
    int fd = open_long(path, FILE_MODE_WRITE);
    if (failure_kind)
    {
        CHECK(fd == (failure_kind == 1 ? -ENOMEM : -EIO));
        CHECK(kalloc_live() == live && !kalloc_bad_frees());
        if (failure_kind == 1)
        {
            CHECK(!fimg_counts.writes && !fimg_counts.flushes);
        }
        if (fimg_counts.writes || fimg_counts.flushes)
        {
            // Something may be half written: every later change is refused, and nothing more is written.
            CHECK(((struct fat_private *)disk_get(0)->fs_private)->mutation_disabled);
            int writes = fimg_counts.writes;
            CHECK(open_long("0:/Another new file.txt", FILE_MODE_WRITE) == -EIO);
            CHECK(fimg_counts.writes == writes);
        }
        check_view(fimg_view_durable());
        check_view(fimg_view_live());
        return;
    }
    CHECK(fd > 0);
    if (fd > 0)
    {
        CHECK(fclose(fd) == 0);
    }
    CHECK(kalloc_live() == live && !kalloc_bad_frees());
    CHECK(check_view(fimg_view_durable()));
    ledger();
    save("created");
    // The root cache changes only with the flushed bytes: at the end it equals the durable root.
    struct fat_private *p = disk_get(0)->fs_private;
    CHECK(!memcmp(p->root_directory.item, fimg_durable() + root * 512, get16(fimg_durable() + 17) * 32));
    if (!growth)
    {
        // The legacy open finds the file by its alias.
        int legacy = file_open("0:/NNNNNN~1.TXT", FILE_MODE_READ);
        CHECK(legacy > 0);
        if (legacy > 0)
        {
            CHECK(fclose(legacy) == 0);
        }
    }
    mount();
    fd = open_long(path, FILE_MODE_APPEND);
    CHECK(fd > 0);
    if (fd > 0)
    {
        CHECK(file_write(fd, "abc", 3) == 3);
        CHECK(fclose(fd) == 0);
    }
    save("appended");
    mount();
    fd = open_long(path, FILE_MODE_READ);
    CHECK(fd > 0);
    if (fd > 0)
    {
        char b[4] = {0};
        CHECK(file_read(fd, b, 4) == 3 && !memcmp(b, "abc", 3));
        CHECK(fclose(fd) == 0);
    }
    fd = open_long(path, FILE_MODE_WRITE);
    CHECK(fd > 0);
    if (fd > 0)
    {
        CHECK(fclose(fd) == 0);
    }
    mount();
    fd = open_long(path, FILE_MODE_READ);
    CHECK(fd > 0);
    if (fd > 0)
    {
        char b;
        CHECK(file_read(fd, &b, 1) == 0);
        CHECK(fclose(fd) == 0);
    }
    save("truncated");
}
// One case, one child process on the image as it is now (the parent's image and counters stay as they were).
static int child(const char *what, void (*fn)(int, int), int a, int b)
{
    fflush(0);
    int pid = fork(), s;
    if (!pid)
    {
        failures = 0;
        fn(a, b);
        if (export_cuts && manifest_length)
        {
            char file[600];
            fmt(file, "%s/cuts.txt", outdir);
            write_file(file, manifest, manifest_length);
        }
        fflush(0);
        _exit(failures ? 1 : 0);
    }
    CHECK(pid > 0);
    waitpid(pid, &s, 0);
    if (!WIFEXITED(s) || WEXITSTATUS(s))
    {
        printf("case %s %d/%d status=%x\n", what, a, b, s);
        return 1;
    }
    return 0;
}
static int create_main(int argc, char **argv)
{
    int mode = argv[4][0] - '0', length = mode == 1 ? 247 : 251;
    for (int i = 0; i < length; i++)
    {
        name[i] = 'n';
    }
    memcpy(name + length, ".txt", 5);
    int f = open(argv[5], O_RDONLY);
    CHECK(f >= 0 && read(f, expected, 640) == 640);
    close(f);
    fimg_open(argv[2]);
    strncpy(outdir, argv[3], sizeof(outdir) - 1);
    locate(mode);
    export_cuts = argc > 6;
    mount();
    int calls = kalloc_calls(), fd = open_long(path, FILE_MODE_WRITE);
    CHECK(fd > 0);
    if (fd > 0)
    {
        CHECK(fclose(fd) == 0);
    }
    int allocs = kalloc_calls() - calls, reads = fimg_counts.reads, writes = fimg_counts.writes, flushes = fimg_counts.flushes;
    // Reload the pristine fixture, with the chosen layout, for the swept cases.
    fimg_open(argv[2]);
    locate(mode);
    failures += child("create", action, 0, 0);
    export_cuts = 0;
    for (int i = 1; i <= allocs; i++)
    {
        failures += child("allocation", action, 1, i);
    }
    // The reads are almost all directory and FAT scanning before the first write: the first four, the
    // last eight and every third other one (the whole sweep takes five times as long).
    for (int i = 1; i <= reads; i++)
    {
        if (i <= 4 || i > reads - 8 || i % 3 == 0)
        {
            failures += child("read", action, 2, i);
        }
    }
    for (int i = 1; i <= writes; i++)
    {
        failures += child("write", action, 3, i);
    }
    for (int i = 1; i <= flushes; i++)
    {
        failures += child("flush", action, 4, i);
    }
    printf("swept: %d allocations, %d reads, %d writes, %d flushes\n", allocs, reads, writes, flushes);
    printf("fat-vfat-write create mode %d (%d-byte clusters): %d failed\n", mode, spc * 512, failures);
    return failures ? 1 : 0;
}

/* ---- the other cases ---- */

static int heap_live;
static void begin(const char *image)
{
    load(image);
    mount();
    heap_live = kalloc_live();
}
static void expect_unchanged(void)
{
    CHECK(fimg_counts.writes == 0 && fimg_counts.flushes == 0);
    CHECK(kalloc_live() == heap_live && !kalloc_bad_frees());
}
static int first_free_root(void)
{
    int i = 0;
    while (fimg_durable()[root * 512 + i * 32])
    {
        i++;
    }
    return i;
}
static void read_back(const char *file, const char *want)
{
    int fd = open_long(file, FILE_MODE_READ);
    CHECK(fd > 0);
    if (fd > 0)
    {
        char b[16] = {0};
        int n = strlen(want);
        CHECK(file_read(fd, b, 16) == n && !memcmp(b, want, n));
        CHECK(fclose(fd) == 0);
    }
}

// Names of every kind: 8.3 in three cases, 13 and 26 units, in a subdirectory; each written, appended
// to and read back after a remount, without leaving heap behind.
static void case_names(int a, int b)
{
    begin("empty.img");
    const char *names[] = {"FOO.TXT", "Mixed.txt", "lower.txt", "nnnnnnnnn.txt", "nnnnnnnnnnnnnnnnnnnnnn.txt", "Parent/New child.txt"};
    for (int i = 0; i < 6; i++)
    {
        char p[300];
        fmt(p, "0:/%s", names[i]);
        int live = kalloc_live(), fd = open_long(p, FILE_MODE_WRITE);
        CHECK(fd > 0);
        if (fd > 0)
        {
            CHECK(file_write(fd, "hello", 5) == 5);
            CHECK(fclose(fd) == 0);
        }
        CHECK(kalloc_live() == live);
        fd = open_long(p, FILE_MODE_APPEND);
        CHECK(fd > 0);
        if (fd > 0)
        {
            CHECK(file_write(fd, "!", 1) == 1);
            CHECK(fclose(fd) == 0);
        }
        mount();
        read_back(p, "hello!");
    }
    // A name whose alias is the label's is refused; a missing parent is not created; a directory isn't a file.
    CHECK(open_long("0:/RORTHOX", FILE_MODE_WRITE) == -EISTKN);
    CHECK(open_long("0:/missing/child.txt", FILE_MODE_WRITE) == -ENOENT);
    CHECK(open_long("0:/Parent", FILE_MODE_APPEND) == -EINVARG);
    CHECK(open_long("0:/Parent", FILE_MODE_WRITE) == -EINVARG);
    CHECK(kalloc_bad_frees() == 0);
    save("names");
}
// Refusals that write nothing: a live record behind the end mark, an orphan long name where the set
// would go, a full root, a root one slot too short.
static void case_refusal(int kind, int b)
{
    load("empty.img");
    uint8_t *img = fimg_durable();
    int f = first_free_root();
    int want = -EIO;
    if (kind == 1)
    {
        memcpy(img + root * 512 + (f + 1) * 32, "HIDDEN  TXT", 11);
        img[root * 512 + (f + 1) * 32 + 11] = 32;
    }
    if (kind == 2)
    {
        CHECK(vfat_lfn_encode("orphan name", (uint8_t *)"ORPHAN~1   ", img + root * 512 + f * 32, 32) == 1);
    }
    if (kind == 3 || kind == 4)
    {
        want = -ENOSPC;
        for (int i = f; i < (kind == 3 ? 512 : 492); i++)
        {
            memcpy(img + root * 512 + i * 32, "FULL    TXT", 11);
            img[root * 512 + i * 32 + 11] = 32;
        }
    }
    mount();
    heap_live = kalloc_live();
    char long_name[300];
    for (int i = 0; i < 251; i++)
    {
        long_name[i] = 'n';
    }
    memcpy(long_name + 251, ".txt", 5);
    fmt(path, "0:/%s", long_name);
    CHECK(open_long(path, FILE_MODE_WRITE) == want);
    expect_unchanged();
    CHECK(open_long(path, FILE_MODE_APPEND) == want);
    expect_unchanged();
}
// D7: the alias of a file whose long name can't be used opens for reading, never for writing.
static void case_unsupported(int a, int b)
{
    begin("damaged.img");
    const char *files[] = {"0:/BROKEN~1.TXT", "0:/FOREIG~1.TXT"};
    for (int i = 0; i < 2; i++)
    {
        read_back(files[i], "old content");
        CHECK(open_long(files[i], FILE_MODE_WRITE) == -EIO);
        CHECK(open_long(files[i], FILE_MODE_APPEND) == -EIO);
    }
    expect_unchanged();
}
// D9: records with attribute bits 6 or 7 over 0x0F are long-name records (never volume labels), so the
// file behind them isn't writable; a label attribute (0x28) is a label, and the file behind it is.
static void case_reserved(int attribute, int b)
{
    load("empty.img");
    uint8_t *img = fimg_durable();
    int slot = -1;
    for (int p = root * 512; p < root * 512 + get16(img + 17) * 32; p += 32)
    {
        if (!memcmp(img + p, "BROKEN~1TXT", 11))
        {
            slot = p;
        }
    }
    CHECK(slot > root * 512);
    int fragments = 0;
    for (int p = slot - 32; p >= root * 512 && img[p + 11] == 0x0F; p -= 32)
    {
        img[p + 11] = attribute;
        fragments++;
    }
    CHECK(fragments == 2);
    mount();
    heap_live = kalloc_live();
    read_back("0:/BROKEN~1.TXT", "old content");
    if (attribute == 0x28)
    {
        int fd = open_long("0:/BROKEN~1.TXT", FILE_MODE_APPEND);
        CHECK(fd > 0);
        if (fd > 0)
        {
            CHECK(file_write(fd, "!", 1) == 1);
            CHECK(fclose(fd) == 0);
        }
        return;
    }
    CHECK(open_long("0:/BROKEN~1.TXT", FILE_MODE_WRITE) == -EIO);
    CHECK(open_long("0:/BROKEN~1.TXT", FILE_MODE_APPEND) == -EIO);
    expect_unchanged();
    // The legacy open doesn't look at long names at all.
    int fd = file_open("0:/BROKEN~1.TXT", FILE_MODE_APPEND);
    CHECK(fd > 0);
    if (fd > 0)
    {
        CHECK(fclose(fd) == 0);
    }
}
// A read-only parent blocks adding a name, not changing a file that is not read-only.
static void case_readonly(int a, int b)
{
    begin("readonly.img");
    int fd = open_long("0:/Parent/EXIST.TXT", FILE_MODE_WRITE);
    CHECK(fd > 0);
    if (fd > 0)
    {
        CHECK(fclose(fd) == 0);
    }
    fd = open_long("0:/Parent/EXIST.TXT", FILE_MODE_APPEND);
    CHECK(fd > 0);
    if (fd > 0)
    {
        CHECK(file_write(fd, "new", 3) == 3);
        CHECK(fclose(fd) == 0);
    }
    fimg_reset_counts();
    CHECK(open_long("0:/Parent/new.txt", FILE_MODE_WRITE) == -ERDONLY);
    expect_unchanged();
    save("readonly");
}
// A subdirectory record whose first cluster isn't a data cluster must not be taken for the root.
static void case_parent_cluster(int cluster, int b)
{
    load("empty.img");
    uint8_t *r = fimg_durable() + root * 512 + first_free_root() * 32;
    memset(r, 0, 32);
    memcpy(r, "BADDIR     ", 11);
    r[11] = 0x10;
    r[26] = cluster;
    r[27] = cluster >> 8;
    mount();
    heap_live = kalloc_live();
    uint8_t *before = snapshot();
    CHECK(open_long("0:/BADDIR/new child.txt", FILE_MODE_WRITE) == -EIO);
    CHECK(open_long("0:/BADDIR/NEWCHILD.TXT", FILE_MODE_APPEND) == -EIO);
    expect_unchanged();
    CHECK(unchanged_since(before));
    // The root scan itself refuses the record (every extended lookup in that directory is -EIO).
    CHECK(open_long("0:/after.txt", FILE_MODE_WRITE) == -EIO);
    expect_unchanged();
    CHECK(unchanged_since(before));
}
// The legacy open allocates the first free clusters: 4 (and 7 with more than 512 bytes).
static void other_file(int bytes)
{
    static char payload[1024];
    memset(payload, 'x', sizeof(payload));
    int fd = file_open("0:/OTHER.TXT", FILE_MODE_WRITE);
    CHECK(fd > 0);
    if (fd > 0)
    {
        CHECK(file_write(fd, payload, bytes) == bytes);
        CHECK(fclose(fd) == 0);
    }
}
// The reservation is checked against the FAT again before the extension writes anything.
static void case_stale(int kind, int b)
{
    load("grow1.img");
    int rs = get16(fimg_durable() + 14), spf = get16(fimg_durable() + 22);
    mount();
    struct fat_slot_reservation r;
    memset(&r, 0xCC, sizeof(r));
    CHECK(fat16_reserve_slots(disk_get(0), 2, 21, &r) == 0);
    CHECK(r.extra == 2 && r.chain[0] == 4 && r.chain[1] == 7 && r.old_tail == 6);
    // What happens between the reservation and the extension: another file takes the clusters, one FAT
    // entry changes in both copies, or the reservation itself is damaged.
    int fat_cluster = 0, fat_value = 0;
    switch (kind)
    {
    case 1: other_file(10); break;                    // cluster 4 taken
    case 2: other_file(600); break;                   // clusters 4 and 7 taken
    case 3: fat_cluster = 7, fat_value = 0xFFFF; break;   // the second new cluster is in use
    case 4: fat_cluster = 6, fat_value = 7; break;    // the old tail now continues
    case 5: fat_cluster = 6, fat_value = 0; break;    // the old tail is free
    case 6: r.extra = 3; break;
    case 7: r.chain[0] = 0; break;
    case 8: r.old_tail = 0; break;
    case 9: fat_cluster = 4, fat_value = 5; break;    // the first new cluster belongs to a chain
    }
    if (fat_cluster)
    {
        for (int copy = 0; copy < 2; copy++)
        {
            uint8_t *e = fimg_durable() + (rs + copy * spf) * 512 + fat_cluster * 2;
            e[0] = fat_value;
            e[1] = fat_value >> 8;
        }
    }
    fimg_reset_counts();
    int live = kalloc_live();
    uint8_t *before = snapshot();
    int res = fat16_extend_directory(disk_get(0), &r);
    if (kind == 0)
    {
        // Control: the reservation as made. Zeros, FAT1+FAT2 for the new chain, FAT1+FAT2 for the old tail.
        CHECK(res == 0 && fimg_counts.writes > 0 && fimg_counts.flushes == 5);
        return;
    }
    CHECK(res == -EIO);
    CHECK(fimg_counts.writes == 0 && fimg_counts.flushes == 0);
    CHECK(kalloc_live() == live);
    CHECK(unchanged_since(before));
    CHECK(!((struct fat_private *)disk_get(0)->fs_private)->mutation_disabled);
}
// A drive that ends inside the clusters the creation needs: 512-byte clusters need 4 and 7 (the
// directory's chain ends in 6), 2 KiB clusters need 4 only.
static void case_capacity(int kind, int b)
{
    int small = kind < 10;
    load(small ? "grow1.img" : "grow4.img");
    int cluster = kind % 10;
    // The drive holds data + (cluster - 1) * spc sectors: the clusters up to <cluster> are writable.
    fimg_set_capacity(data + (cluster - 1) * spc);
    mount();
    heap_live = kalloc_live();
    // A 251-character name takes 21 slots.
    char p[300] = "0:/DIR/";
    memset(p + 7, 'n', 247);
    memcpy(p + 7 + 247, ".txt", 5);
    int want = small ? (cluster >= 7 ? 0 : cluster == 6 ? -ENOSPC : -EIO) : (cluster >= 6 ? 0 : -EIO);
    int fd = open_long(p, FILE_MODE_WRITE);
    if (!want)
    {
        CHECK(fd > 0);
        if (fd > 0)
        {
            CHECK(fclose(fd) == 0);
        }
        return;
    }
    CHECK(fd == want);
    expect_unchanged();
}
// The legacy open keeps its results, its write and flush counts and every byte it changes.
static void case_legacy(int a, int b)
{
    begin("empty.img");
    uint8_t *before = snapshot();
    const char *files[] = {"0:/legacy.txt", "0:/Parent/CHILD.TXT", "0:/long file.txt", "0:/missing/new.txt"};
    int results[4];
    for (int i = 0; i < 4; i++)
    {
        int fd = file_open(files[i], FILE_MODE_WRITE);
        results[i] = fd;
        if (fd > 0)
        {
            results[i] = file_write(fd, "legacy payload", 14);
            if (fclose(fd) < 0)
            {
                results[i] = -EIO;
            }
        }
    }
    int fd = file_open("0:/legacy.txt", FILE_MODE_APPEND);
    CHECK(fd > 0 && file_write(fd, "!", 1) == 1 && fclose(fd) == 0);
    fd = file_open("0:/Parent/CHILD.TXT", FILE_MODE_WRITE);
    CHECK(fd > 0 && fclose(fd) == 0);
    printf("legacy results %d %d %d %d\n", results[0], results[1], results[2], results[3]);
    printf("legacy disk writes %d flushes %d\n", fimg_counts.writes, fimg_counts.flushes);
    // Which bytes of the media changed, and to what: a hash of (offset, value).
    const uint8_t **view = fimg_view_durable();
    unsigned long h = 1469598103934665603UL;
    int changed = 0;
    for (long s = 0; s < fimg_sectors(); s++)
    {
        for (int j = 0; j < 512; j++)
        {
            if (view[s][j] != before[s * 512 + j])
            {
                changed++;
                h = ((h ^ (unsigned long)(s * 512 + j)) * 1099511628211UL ^ view[s][j]) * 1099511628211UL;
            }
        }
    }
    printf("legacy changed %d bytes hash %016lx\n", changed, h);
    save("legacy");
    free(before);
}
static int cases_main(void)
{
    struct { const char *what; void (*fn)(int, int); int a; } list[64];
    int n = 0;
#define ADD(w, f, x) do { list[n].what = w; list[n].fn = f; list[n++].a = x; } while (0)
    ADD("names", case_names, 0);
    for (int kind = 1; kind <= 4; kind++)
    {
        ADD("refusal", case_refusal, kind);
    }
    ADD("unsupported long name", case_unsupported, 0);
    const int attributes[] = {0x4F, 0x8F, 0xCF, 0x28};
    for (int i = 0; i < 4; i++)
    {
        ADD("reserved attribute", case_reserved, attributes[i]);
    }
    ADD("read-only parent", case_readonly, 0);
    const int clusters[] = {0, 1, 0xFFF0, 0xFFF7, 0xFFF8};
    for (int i = 0; i < 5; i++)
    {
        ADD("parent cluster", case_parent_cluster, clusters[i]);
    }
    for (int kind = 0; kind <= 9; kind++)
    {
        ADD("stale reservation", case_stale, kind);
    }
    for (int cluster = 5; cluster <= 7; cluster++)
    {
        ADD("short drive, 512-byte clusters", case_capacity, cluster);
    }
    for (int cluster = 5; cluster <= 6; cluster++)
    {
        ADD("short drive, 2 KiB clusters", case_capacity, 10 + cluster);
    }
    ADD("legacy open", case_legacy, 0);
    for (int i = 0; i < n; i++)
    {
        failures += child(list[i].what, list[i].fn, list[i].a, 0);
    }
    printf("fat-vfat-write cases: %d cases, %d failed\n", n, failures);
    return failures ? 1 : 0;
}

int main(int argc, char **argv)
{
    if (argc >= 6 && !strcmp(argv[1], "create"))
    {
        return create_main(argc, argv);
    }
    if (argc == 4 && !strcmp(argv[1], "cases"))
    {
        strncpy(fixtures, argv[2], sizeof(fixtures) - 1);
        strncpy(outdir, argv[3], sizeof(outdir) - 1);
        return cases_main();
    }
    printf("usage: fat-vfat-write create <image> <out dir> <mode> <expected> [export] | cases <fixtures> <out dir>\n");
    return 2;
}
