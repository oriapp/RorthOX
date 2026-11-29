/*
 * Host check for scripts/tests/fat-directory-grow.sh: how the kernel finds room for new directory
 * records and grows a subdirectory (fat16_reserve_slots and fat16_extend_directory in fat16.c,
 * included here to reach them). Built with AddressSanitizer and UndefinedBehaviorSanitizer, on the
 * disk model of scripts/tests/host/fat-image.c. The expected values come from the fixture script
 * (scripts/tests/lib/dir-grow-fixtures.py) and from the layout rules, never from the code under
 * test: where each record must go, which clusters an extension takes, how many writes it makes.
 *
 * Usage:
 *   fat-directory-grow grow <base image> <output prefix>
 *       <base image> has a full two-cluster directory DIR (clusters 2, 6), free poisoned clusters
 *       4 and 7, KEEP1 and KEEP2 (clusters 3, 5). Every case runs in a child process on a fresh
 *       image. The images the cases leave are saved as <output prefix>-<name>.img.
 *   fat-directory-grow lookup <lookup512.img>
 *       two directories of 512-byte clusters at the 65,536-slot limit, read through the extended open.
 *
 * grow cases:
 *   grown        21 slots (the longest name set) in the full directory: all in new clusters (two with
 *                512-byte clusters), the end mark after them; the reservation allocates and writes
 *                nothing; the extension keeps the root, the old clusters and unrelated files
 *                byte-identical and makes exactly the zero writes, the FAT1/FAT2 link and the
 *                FAT1/FAT2 old tail, with five flushes; no crash cut of those writes exposes an
 *                uninitialized cluster.
 *   crossing     the last 7 slots of the old cluster are free: a run of 21 uses them and then the
 *                new cluster, locators not adjacent
 *   reuse        deleted LFN slots across the two old clusters are reused, nothing is written
 *   root-full / root-short   the root never grows: -ENOSPC for a full root, and for a root with k
 *                free slots a request for k works and k + 1 is refused; output untouched on the error
 *   orphan-end / orphan-zero / orphan-deleted   an active orphan LFN set at the end of the
 *                directory with no safe place around it: -EIO and the directory stays as it is; an
 *                earlier deleted run after it is used
 *   hidden       a live record behind a 0x00 end mark: -EIO
 *   end-boundary / end-mid / end-cross   room in the 0x00 end of the directory: the end mark goes to the
 *                slot after the run, in the next cluster of the chain when the run ends a cluster
 *   short-disk   a drive that ends inside the directory chain: -EIO; one cluster more and it works
 *   cap-full / cap-short / cap-over / cap-last   the 65,536-slot, 2 MiB limit
 *   full-disk    no free cluster: -ENOSPC
 * then, one child per position, the failures: every disk read of the preflight failing in turn, every
 * write, flush and read of the extension, and an allocation refused while reserving (there is none):
 * nothing changes before the extension; afterwards the chain stays readable and initialized and
 * later mutation is refused.
 *
 * For the 64 KiB-cluster image (270 MiB, every case takes about a second) the root, orphan and
 * hidden cases are left out and only some sweep positions run: the first two, the last four and
 * one in 48.
 */
#include "host.h"
#include "kalloc.h"
#include "fat-image.h"
#include "fs/fat/fat16.c"

void *malloc(unsigned long);
void free(void *);
int pipe(int fds[2]);
long write(int fd, const void *buf, unsigned long count);
int fclose(int fd);
int __snprintf_chk(char *, unsigned long, int, unsigned long, const char *, ...);
#define fmt(s, ...) __snprintf_chk(s, sizeof(s), 0, sizeof(s), __VA_ARGS__)

static int failures, cb, rs, spf, root, data;
static long states;
static const char *prefix;
#define CHECK(c) do { if (!(c)) { printf("FAIL %d: %s\n", __LINE__, #c); failures++; } } while (0)

static unsigned get16(const unsigned char *p) { return p[0] | p[1] << 8; }
static int cpos(int c) { return (data + (c - 2) * (cb / 512)) * 512; }
static void setfat(int c, int value)
{
    for (int f = 0; f < 2; f++)
    {
        unsigned char *p = fimg_durable() + (rs + f * spf) * 512 + c * 2;
        p[0] = value;
        p[1] = value >> 8;
    }
}
static void mount(void)
{
    CHECK(fimg_mount() == 0);
    fimg_ledger_reset();
    fimg_reset_counts();
}
static void save(const char *tag)
{
    char path[512];
    fmt(path, "%s-%s.img", prefix, tag);
    CHECK(fimg_export(fimg_view_durable(), path) == 0);
}

// A reservation is write-free and allocation-free, whatever it returns.
static int reserve(int n, struct fat_slot_reservation *slots)
{
    int live = kalloc_live(), calls = kalloc_calls();
    int res = fat16_reserve_slots(disk_get(0), 2, n, slots);
    CHECK(kalloc_live() == live && kalloc_calls() == calls && !kalloc_bad_frees());
    CHECK(fimg_counts.writes == 0 && fimg_counts.flushes == 0);
    return res;
}
// The output of a refused reservation is the 0xCC fill the caller started with.
static void untouched(const struct fat_slot_reservation *s)
{
    for (unsigned i = 0; i < sizeof(*s); i++)
    {
        CHECK(((const unsigned char *)s)[i] == 0xCC);
    }
}
static void zeros(const unsigned char **v, int c)
{
    for (int s = 0; s < cb / 512; s++)
    {
        for (int i = 0; i < 512; i++)
        {
            CHECK(v[cpos(c) / 512 + s][i] == 0);
        }
    }
}

// The chain of DIR, in both FAT copies, only ever reaches the old clusters 2 and 6 and the
// clusters of the extension (4 and 7), and every one of the latter is all zero.
static void reachable(const unsigned char **v)
{
    for (int copy = 0; copy < 2; copy++)
    {
        int c = 2, n = 0;
        while (c < 0xFFF8)
        {
            CHECK(c >= 2 && c <= 7 && n++ < 5);
            if (c < 2 || c > 7 || n > 5)
            {
                return;
            }
            if (c != 2 && c != 6)
            {
                zeros(v, c);
            }
            long pos = (rs + copy * spf) * 512 + c * 2;
            c = get16(v[pos / 512] + pos % 512);
        }
    }
}

// Every crash cut of the extension's ledger: the media after each write and flush with none, all
// and (up to four pending sectors) every subset of the pending writes reaching it.
static void cuts(void)
{
    int total = fimg_ledger_count(), stage = 0, first_fat = 0;
    for (int at = 1; at <= total; at++)
    {
        const struct fimg_record *record = fimg_ledger(at - 1);
        if (record->status || record->kind == FIMG_READ)
        {
            continue;
        }
        if (record->kind == FIMG_FLUSH)
        {
            stage++;
        }
        else if (record->lba >= rs && record->lba < rs + 2 * spf && !first_fat)
        {
            // The first FAT write comes after the zero data is durable (one flush): every subset of
            // the zero writes before it is harmless, because none of those sectors is linked yet.
            first_fat = 1;
            CHECK(stage == 1);
            const unsigned char **before = fimg_cut(at - 1, 0);
            zeros(before, 4);
            if (cb == 512)
            {
                zeros(before, 7);
            }
        }
        int pending = fimg_cut_pending(at);
        reachable(fimg_cut(at, 0));
        states++;
        reachable(fimg_cut_prefix(at, pending));
        states++;
        if (pending <= 4)
        {
            unsigned char keep[4];
            for (int mask = 1; mask < (1 << pending) - 1; mask++)
            {
                for (int i = 0; i < pending; i++)
                {
                    keep[i] = (mask >> i) & 1;
                }
                reachable(fimg_cut(at, keep));
                states++;
            }
        }
    }
    CHECK(stage == 5 && first_fat);
}

static void grown(void)
{
    mount();
    struct fat_slot_reservation slots;
    CHECK(reserve(21, &slots) == 0);
    // 21 slots take one 2 KiB or 64 KiB cluster, two 512-byte ones: the free clusters in order, 4 then 7.
    CHECK(slots.extra == (cb == 512 ? 2 : 1) && slots.old_tail == 6 && slots.chain[0] == 4);
    if (cb == 512)
    {
        CHECK(slots.chain[1] == 7);
    }
    for (int i = 0; i < 21; i++)
    {
        CHECK(slots.pos[i] == cpos(i * 32 < cb ? 4 : 7) + (i * 32) % cb);
    }
    CHECK(slots.count == 21 && slots.consumed_end && slots.end_pos == cpos(cb == 512 ? 7 : 4) + (21 * 32) % cb);
    unsigned char *old = malloc(4 * cb + 512 * 32);
    CHECK(old != 0);
    if (!old)
    {
        exit(2);
    }
    memcpy(old, fimg_durable() + root * 512, 512 * 32);
    const int kept[4] = { 2, 6, 3, 5 };
    for (int i = 0; i < 4; i++)
    {
        memcpy(old + 512 * 32 + i * cb, fimg_durable() + cpos(kept[i]), cb);
    }
    CHECK(fat16_extend_directory(disk_get(0), &slots) == 0);
    CHECK(!memcmp(old, fimg_durable() + root * 512, 512 * 32));
    for (int i = 0; i < 4; i++)
    {
        CHECK(!memcmp(old + 512 * 32 + i * cb, fimg_durable() + cpos(kept[i]), cb));
    }
    free(old);
    // Zero every sector of each new cluster, link both FAT copies, then the old tail in both; five
    // flushes (the zeros, the link in each FAT copy, the old tail in each).
    CHECK(fimg_counts.flushes == 5 && fimg_counts.writes == slots.extra * (cb / 512) + 2 * slots.extra + 2);
    reachable(fimg_view_durable());
    cuts();
    save("grown");
    printf("  grown: %d writes, %d flushes, %ld cut states\n", fimg_counts.writes, fimg_counts.flushes, states);
}

static void crossing(void)
{
    unsigned char *b = fimg_durable();
    for (int i = cb / 32 - 7; i < cb / 32; i++)
    {
        b[cpos(6) + i * 32] = 0xE5;
    }
    mount();
    struct fat_slot_reservation s;
    CHECK(reserve(21, &s) == 0);
    CHECK(s.extra == 1 && s.old_tail == 6);
    for (int i = 0; i < 7; i++)
    {
        CHECK(s.pos[i] == cpos(6) + cb - 7 * 32 + i * 32);
    }
    for (int i = 7; i < 21; i++)
    {
        CHECK(s.pos[i] == cpos(4) + (i - 7) * 32);
    }
    CHECK(fat16_extend_directory(disk_get(0), &s) == 0);
    save("cross");
}

static void reuse(void)
{
    unsigned char *b = fimg_durable();
    // A deleted LFN slot is reusable, and physical adjacency across the fragmented old clusters is not assumed.
    for (int i = 0; i < 21; i++)
    {
        int pos = i < 7 ? cpos(2) + cb - 7 * 32 + i * 32 : cpos(6) + (i - 7) * 32;
        b[pos] = 0xE5;
        b[pos + 11] = 0x0F;
    }
    mount();
    struct fat_slot_reservation s;
    CHECK(reserve(21, &s) == 0 && !s.extra && !s.consumed_end);
    for (int i = 0; i < 21; i++)
    {
        CHECK(s.pos[i] == (i < 7 ? cpos(2) + cb - 7 * 32 + i * 32 : cpos(6) + (i - 7) * 32));
    }
    CHECK(fat16_extend_directory(disk_get(0), &s) == 0 && !fimg_counts.writes);
}

// The root never grows. Slot 0 is the label; DIR, KEEP1, KEEP2 are slots 1 to 3.
static void root_room(int free_slots)
{
    unsigned char *b = fimg_durable();
    for (int i = 4; i < 512 - free_slots; i++)
    {
        unsigned char *p = b + root * 512 + i * 32;
        memset(p, 'A', 11);
        p[11] = 32;
    }
    mount();
    struct fat_slot_reservation s;
    memset(&s, 0xCC, sizeof(s));
    if (free_slots)
    {
        CHECK(fat16_reserve_slots(disk_get(0), 0, free_slots, &s) == 0);
        CHECK(s.extra == 0 && s.count == free_slots && s.end_pos == -1);
        for (int i = 0; i < free_slots; i++)
        {
            CHECK(s.pos[i] == root * 512 + (512 - free_slots + i) * 32);
        }
        memset(&s, 0xCC, sizeof(s));
    }
    CHECK(fat16_reserve_slots(disk_get(0), 0, free_slots + 1, &s) == -ENOSPC);
    CHECK(!fimg_counts.writes && !fimg_counts.flushes);
    untouched(&s);
}
static void root_full(void) { root_room(0); }
static void root_short(void) { root_room(3); }

// An active orphan long-name set (no short entry after it) as the last record of DIR (kind 0), or
// before the end mark (kind 1): no safe place is left around it.
static void orphan(int kind)
{
    unsigned char *b = fimg_durable();
    int last = cpos(6) + cb - 32;
    CHECK(vfat_lfn_encode("orphan name", (uint8_t *)"ORPHAN~1   ", b + last - (kind ? 32 : 0), 32) == 1);
    if (kind)
    {
        b[last] = 0;
    }
    mount();
    struct fat_slot_reservation s;
    CHECK(reserve(1, &s) == -EIO);
    save(kind ? "orphan-zero" : "orphan-end");
}
static void orphan_end(void) { orphan(0); }
static void orphan_zero(void) { orphan(1); }

// A deleted slot right after the orphan set is skipped, the one after it is used.
static void orphan_deleted(void)
{
    unsigned char *b = fimg_durable();
    int pos = cpos(6);
    CHECK(vfat_lfn_encode("orphan name", (uint8_t *)"ORPHAN~1   ", b + pos, 32) == 1);
    b[pos + 32] = b[pos + 64] = 0xE5;
    mount();
    struct fat_slot_reservation s;
    CHECK(reserve(1, &s) == 0);
    CHECK(s.pos[0] == pos + 64 && !s.extra);
}

static void hidden(void)
{
    fimg_durable()[cpos(2) + 64] = 0;
    mount();
    struct fat_slot_reservation s;
    CHECK(reserve(1, &s) == -EIO && !fimg_counts.writes);
}

// The 0x00 end of DIR is free space too, and the caller publishes its new end mark at end_pos, the
// slot after the run (not the next slot in memory: the chain is 2 -> 6 and cluster 6 is not next to 2).
// The last k slots of cluster 2 and the slots of cluster 6 from `from` on are all zero; `needed` slots
// are taken from the first of them.
static void tail(int k, int from, int needed, int end_cluster, int end_slot)
{
    unsigned char *b = fimg_durable();
    int per = cb / 32;
    memset(b + cpos(2) + cb - k * 32, 0, k * 32);
    memset(b + cpos(6) + from * 32, 0, cb - from * 32);
    mount();
    struct fat_slot_reservation s;
    CHECK(reserve(needed, &s) == 0 && s.count == needed && !s.extra && s.consumed_end);
    for (int i = 0; i < needed; i++)
    {
        CHECK(s.pos[i] == (i < k ? cpos(2) + (per - k + i) * 32 : cpos(6) + (from + i - k) * 32));
    }
    CHECK(s.end_pos == cpos(end_cluster) + end_slot * 32);
    CHECK(fat16_extend_directory(disk_get(0), &s) == 0 && !fimg_counts.writes);
}
// The run ends at the last slot of cluster 2: the end mark goes to the first slot of cluster 6.
static void end_boundary(void) { tail(5, 0, 5, 6, 0); }
// The run starts in cluster 6 and ends in the middle of it.
static void end_mid(void) { tail(0, 4, 3, 6, 7); }
// The run crosses from cluster 2 into 6: the slot after it is the third of cluster 6.
static void end_cross(void) { tail(5, 0, 7, 6, 2); }

// A drive that ends inside the directory: cluster 6 is past the writable end and DIR is refused with
// -EIO (growing would have found cluster 4 free). One cluster more of capacity and it is fine.
static void short_disk(void)
{
    struct fat_slot_reservation s;
    fimg_set_capacity(data + 4 * (cb / 512));
    mount();
    memset(&s, 0xCC, sizeof(s));
    CHECK(reserve(1, &s) == -EIO);
    untouched(&s);
    fimg_set_capacity(data + 5 * (cb / 512));
    mount();
    CHECK(reserve(1, &s) == 0 && s.extra == 1 && s.old_tail == 6 && s.chain[0] == 4);
}

// A directory of <clusters> full clusters (cluster 2, then 10 onwards: 6 is freed), optionally
// with its last slot free.
static void make_dir(int clusters, int last_free)
{
    unsigned char *b = fimg_durable();
    setfat(2, 10);
    setfat(6, 0);
    for (int i = 1; i < clusters; i++)
    {
        int c = 9 + i;
        setfat(c, i + 1 < clusters ? c + 1 : 0xFFFF);
        for (int p = 0; p < cb; p += 32)
        {
            b[cpos(c) + p] = 'F';
            b[cpos(c) + p + 11] = 32;
        }
    }
    if (last_free)
    {
        b[cpos(9 + clusters - 1) + cb - 32] = 0;
    }
}
static int cap_clusters(void) { return 65536 / (cb / 32); }

static void cap_full(void)
{
    make_dir(cap_clusters(), 0);
    mount();
    struct fat_slot_reservation s;
    memset(&s, 0xCC, sizeof(s));
    CHECK(reserve(1, &s) == -ENOSPC);
    untouched(&s);
}
// One cluster short of the limit: one more cluster fits. With 512-byte clusters a record set
// that needs two does not (17 to 21 slots).
static void cap_short(void)
{
    make_dir(cap_clusters() - 1, 0);
    mount();
    struct fat_slot_reservation s;
    int per = cb / 32;
    CHECK(reserve(per < 21 ? per : 21, &s) == 0 && s.extra == 1 && s.consumed_end && s.chain[0]);
    if (cb == 512)
    {
        memset(&s, 0xCC, sizeof(s));
        CHECK(reserve(per + 1, &s) == -ENOSPC);
        untouched(&s);
    }
}
static void cap_over(void)
{
    make_dir(cap_clusters() + 1, 0);
    mount();
    struct fat_slot_reservation s;
    memset(&s, 0xCC, sizeof(s));
    CHECK(reserve(1, &s) == -EIO);
    untouched(&s);
}
// The last slot of a directory of the largest size is free: one record goes there and nothing grows.
static void cap_last(void)
{
    make_dir(cap_clusters(), 1);
    mount();
    struct fat_slot_reservation s;
    CHECK(reserve(1, &s) == 0 && s.extra == 0 && s.count == 1);
    CHECK(s.pos[0] == cpos(9 + cap_clusters() - 1) + cb - 32 && s.consumed_end && s.end_pos == -1);
    memset(&s, 0xCC, sizeof(s));
    CHECK(reserve(2, &s) == -ENOSPC);
    untouched(&s);
}

static void full_disk(void)
{
    unsigned char *b = fimg_durable();
    int limit = (fimg_sectors() - data) / (cb / 512) + 1;
    for (int c = 2; c <= limit; c++)
    {
        if (!get16(b + rs * 512 + c * 2))
        {
            setfat(c, 0xFFFF);
        }
    }
    mount();
    struct fat_slot_reservation s;
    CHECK(reserve(21, &s) == -ENOSPC);
}

// kind: 0 a preflight read, 1 an extension write, 2 an extension flush, 3 the allocation of the
// reservation (there is none), 4 an extension read (the partial-sector FAT writes read first).
static void failure(int kind, int nth)
{
    mount();
    struct fat_slot_reservation s;
    memset(&s, 0xCC, sizeof(s));
    if (kind == 0)
    {
        fimg_fail_read(nth, -EIO);
    }
    if (kind == 3)
    {
        fimg_fail_alloc(1);
    }
    int res = reserve(21, &s);
    if (kind == 0)
    {
        CHECK(res == -EIO && fimg_counts.failed == 1);
        untouched(&s);
        return;
    }
    CHECK(res == 0);
    if (kind == 3)
    {
        CHECK(!kalloc_failed());
        return;
    }
    if (kind == 1)
    {
        fimg_fail_write(nth, -EIO);
    }
    else if (kind == 2)
    {
        fimg_fail_flush(nth, -EIO);
    }
    else
    {
        fimg_fail_read(nth, -EIO);
    }
    CHECK(fat16_extend_directory(disk_get(0), &s) == -EIO && fimg_counts.failed == 1);
    CHECK(((struct fat_private *)disk_get(0)->fs_private)->mutation_disabled);
    int writes = fimg_counts.writes;
    CHECK(fat16_extend_directory(disk_get(0), &s) == -EIO && fimg_counts.writes == writes);
    reachable(fimg_view_durable());
    reachable(fimg_view_live());
}

// The reads of a clean extension, for the sweep of kind 4 (the child reports through a pipe).
static void count_extension_reads(int fd)
{
    mount();
    struct fat_slot_reservation s;
    CHECK(reserve(21, &s) == 0);
    fimg_reset_counts();
    CHECK(fat16_extend_directory(disk_get(0), &s) == 0);
    int reads = fimg_counts.reads;
    CHECK(write(fd, &reads, sizeof(reads)) == sizeof(reads));
}

struct named_case
{
    const char *name;
    void (*run)(void);
    int small_only;     // not run on the 64 KiB-cluster image: the same code at another size
};
static const struct named_case cases[] = {
    { "grown", grown, 0 },
    { "crossing", crossing, 0 },
    { "reuse", reuse, 0 },
    { "root-full", root_full, 1 },
    { "root-short", root_short, 1 },
    { "orphan-end", orphan_end, 1 },
    { "orphan-zero", orphan_zero, 1 },
    { "orphan-deleted", orphan_deleted, 1 },
    { "hidden", hidden, 1 },
    { "end-boundary", end_boundary, 0 },
    { "end-mid", end_mid, 0 },
    { "end-cross", end_cross, 0 },
    { "short-disk", short_disk, 0 },
    { "cap-full", cap_full, 0 },
    { "cap-short", cap_short, 0 },
    { "cap-over", cap_over, 0 },
    { "cap-last", cap_last, 0 },
    { "full-disk", full_disk, 0 },
};
#define CASES (int)(sizeof(cases) / sizeof(cases[0]))

// Run cases in child processes (the image and the ledger are per process), two at a time: the
// 270 MiB image costs up to 0.8 GiB in the largest case. A job is a kind and a position: kind < 100 is
// that case, kind - 100 the kind of failure for failure(), nth its position. result[i] is 0 when
// job i passed.
#define JOBS 2
struct job
{
    int kind, nth;
};
static void job_main(const struct job *job)
{
    failures = 0;
    if (job->kind >= 100)
    {
        failure(job->kind - 100, job->nth);
    }
    else
    {
        cases[job->kind].run();
    }
    fflush(0);
    _exit(failures ? 1 : 0);
}

static int run_jobs(const struct job *jobs, int count, int *result)
{
    int pids[count ? count : 1], started = 0, running = 0, bad = 0;
    for (int i = 0; i < count; i++)
    {
        result[i] = 1;
    }
    while (started < count || running)
    {
        if (started < count && running < JOBS)
        {
            fflush(0);
            int pid = fork();
            if (pid == 0)
            {
                job_main(&jobs[started]);
            }
            if (pid > 0)
            {
                pids[started] = pid;
                running++;
            }
            else
            {
                pids[started] = -1;
                printf("fork failed\n");
            }
            started++;
            continue;
        }
        int status, pid = waitpid(-1, &status, 0);
        for (int i = 0; i < started; i++)
        {
            if (pids[i] == pid)
            {
                result[i] = !WIFEXITED(status) || WEXITSTATUS(status);
                if (result[i])
                {
                    printf("  case %d/%d failed, status 0x%x\n", jobs[i].kind, jobs[i].nth, status);
                }
            }
        }
        running--;
    }
    for (int i = 0; i < count; i++)
    {
        bad += result[i];
    }
    return bad;
}

// Sweep positions 1..n; on the large image only the first two, the last four and one in 48.
static int wanted(int i, int n)
{
    return cb != 65536 || i <= 2 || i > n - 4 || i % 48 == 0;
}

static int sweep(const char *name, int kind, int n)
{
    struct job jobs[n];
    int result[n], ran = 0;
    for (int i = 1; i <= n; i++)
    {
        if (wanted(i, n))
        {
            jobs[ran].kind = kind;
            jobs[ran++].nth = i;
        }
    }
    int bad = run_jobs(jobs, ran, result);
    printf("  %s: %d of %d positions, %d failed\n", name, ran, n, bad);
    fflush(0);
    return bad;
}

static int grow_main(const char *image, const char *out_prefix)
{
    fimg_open(image);
    prefix = out_prefix;
    unsigned char *b = fimg_durable();
    cb = b[13] * 512;
    rs = get16(b + 14);
    spf = get16(b + 22);
    root = rs + 2 * spf;
    data = root + get16(b + 17) * 32 / 512;
    struct job jobs[CASES];
    int result[CASES], index[CASES], count = 0, bad = 0;
    for (int i = 0; i < CASES; i++)
    {
        if (!cases[i].small_only || cb != 65536)
        {
            jobs[count].kind = i;
            jobs[count].nth = 0;
            index[count++] = i;
        }
    }
    bad += run_jobs(jobs, count, result);
    for (int i = 0; i < count; i++)
    {
        printf("  %s: %s\n", cases[index[i]].name, result[i] ? "FAILED" : "ok");
    }
    fflush(0);
    mount();
    struct fat_slot_reservation s;
    CHECK(reserve(21, &s) == 0);
    int reads = fimg_counts.reads;
    int writes = s.extra * (cb / 512) + s.extra * 2 + 2;
    int fds[2], ext_reads = 0;
    CHECK(pipe(fds) == 0);
    if (!fork())
    {
        failures = 0;
        count_extension_reads(fds[1]);
        fflush(0);
        _exit(failures ? 1 : 0);
    }
    int status = 1;
    waitpid(-1, &status, 0);
    CHECK(WIFEXITED(status) && !WEXITSTATUS(status));
    CHECK(read(fds[0], &ext_reads, sizeof(ext_reads)) == sizeof(ext_reads));
    bad += failures;
    bad += sweep("preflight read fails", 100, reads);
    bad += sweep("extension write fails", 101, writes);
    bad += sweep("extension flush fails", 102, 5);
    bad += sweep("extension read fails", 104, ext_reads);
    struct job last = { 103, 1 };
    int r103;
    run_jobs(&last, 1, &r103);
    bad += r103;
    printf("  allocation refused while reserving: %s\n", r103 ? "FAILED" : "ok");
    printf("fat-directory-grow cb=%d: %d failed; %d preflight reads, %d writes, 5 flushes, %d extension reads\n", cb, bad, reads,
           writes, ext_reads);
    return bad ? 1 : 0;
}

// The directory scan counts slots against the 65,536-slot limit as it goes, and a lookup scans to the end
// (to find a second record with the same name). TOP, with exactly 65,536 slots, reads whole: the last slot
// opens. OVER has one cluster more, whose first slot is the end mark: slot 65,537, so every name in it, the
// early ones too, is -EIO.
static int lookup_main(const char *image)
{
    fimg_open(image);
    mount();
    static char text[32];
    int fd = file_open_policy("0:/TOP/TARGET.TXT", FILE_MODE_READ, FILE_OPEN_EXTENDED);
    CHECK(fd > 0);
    if (fd > 0)
    {
        CHECK(file_read(fd, text, 12) == 12 && !memcmp(text, "target line\n", 12));
        CHECK(fclose(fd) == 0);
    }
    printf("  TOP (65,536 slots), TARGET.TXT in the last: %s\n", fd > 0 ? "opens and reads back" : "does not open");
    CHECK(file_open_policy("0:/TOP/F0000002", FILE_MODE_READ, FILE_OPEN_EXTENDED) > 0);
    CHECK(file_open_policy("0:/TOP/NOSUCH.TXT", FILE_MODE_READ, FILE_OPEN_EXTENDED) == -ENOENT);
    int over = file_open_policy("0:/OVER/TARGET.TXT", FILE_MODE_READ, FILE_OPEN_EXTENDED);
    CHECK(over == -EIO);
    CHECK(file_open_policy("0:/OVER/F0000002", FILE_MODE_READ, FILE_OPEN_EXTENDED) == -EIO);
    printf("  OVER (65,537th slot reached): TARGET.TXT gives %d\n", over);
    CHECK(!kalloc_bad_frees() && !kalloc_poison_errors());
    printf("fat-directory-grow lookup: %d failed\n", failures);
    return failures ? 1 : 0;
}

int main(int argc, char **argv)
{
    if (argc == 4 && !strcmp(argv[1], "grow"))
    {
        return grow_main(argv[2], argv[3]);
    }
    if (argc == 3 && !strcmp(argv[1], "lookup"))
    {
        return lookup_main(argv[2]);
    }
    printf("usage: fat-directory-grow grow <base image> <prefix> | lookup <image>\n");
    return 2;
}
