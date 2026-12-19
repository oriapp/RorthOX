/*
 * Syscall 22 (mkdir) host check: the real handler (isr80h/fs.c), handle table (task/process.c),
 * VFS (file.c, pparser.c), fat16.c and vfat.c on the image disk model. Only the copy of the path
 * (must be asked for exactly 260 bytes) is a stand-in.
 * argv[1] = before.img from mkdir-image.py make (free clusters filled with 0xA5); argv[2] = export.
 * argv[3] = small.img (512-byte clusters), argv[4] = its export.
 * Records, clusters and dot entries are checked with raw reads of the image here, not the kernel.
 */
#include "host.h"
#include "kalloc.h"
#include "fat-image.h"
#include "task/task.h"
#include "task/process.h"
#include "isr80h/syscall.h"
#include "fs/file.h"
#include "disk/disk.h"
#include "kernel.h"
#include "status.h"
#include "memory/memory.h"
#include "string/string.h"
#include "rorthox/file.h"

static struct task current;
static struct process process;
static const char *input;
static int fail_copy, copies, checks, failures;

#define CHECK(x) do { checks++; if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); failures++; } } while (0)

struct task *task_current(void) { return &current; }
int task_copy_path_from_user(struct task *task, struct user_ptr address, char *out, uint32_t max)
{
    copies++;
    CHECK(task == &current && address.addr == 0x1234 && max == 260);
    if (fail_copy) return -EINVARG;
    if (strlen(input) >= max) return -EINVARG;
    strncpy(out, input, max);
    return 0;
}
static int call(const char *path)
{
    input = path;
    copies = 0;
    return (int)HOST_SYSCALL(mkdir, 0x1234);
}

static int ss, spc, res_, spf, roots, root_off, data_off, total_clusters;
static void geometry(void)
{
    const unsigned char *b = fimg_durable();
    ss = b[11] | b[12] << 8;
    spc = b[13];
    res_ = b[14] | b[15] << 8;
    roots = b[17] | b[18] << 8;
    spf = b[22] | b[23] << 8;
    root_off = (res_ + 2 * spf) * ss;
    data_off = root_off + roots * 32;
    long total = b[19] | b[20] << 8;
    total_clusters = (total - data_off / ss) / spc;
}
static const unsigned char **view;
static int byte_at(long off) { return view[off / 512][off % 512]; }
static int fat(int copy, int c)
{
    long off = (long)(res_ + copy * spf) * ss + c * 2;
    return byte_at(off) | byte_at(off + 1) << 8;
}
static long cluster_off(int c) { return data_off + (long)(c - 2) * spc * ss; }
static long slot_of(int first, int i)
{
    if (!first) return root_off + i * 32L;
    int per = spc * ss / 32, c = first;
    while (i >= per) { c = fat(0, c); if (c < 2 || c >= 0xFFF8) return -1; i -= per; }
    return cluster_off(c) + i * 32L;
}
struct target { long pos; long lfn[20]; int lfns; int first; };
// Find a live short record by its 11 alias bytes in directory <first> (0 = root).
static int find(int first, const char *alias, struct target *t)
{
    int run = 0, max = first ? 65536 : roots;
    long lfn[20];
    for (int i = 0; i < max; i++)
    {
        long o = slot_of(first, i);
        if (o < 0) return 0;
        int b0 = byte_at(o), attr = byte_at(o + 11);
        if (!b0) return 0;
        if (b0 == 0xE5) { run = 0; continue; }
        if ((attr & 0x3F) == 0x0F) { if (run < 20) lfn[run] = o; run++; continue; }
        int match = 1;
        for (int k = 0; k < 11; k++) if (byte_at(o + k) != (unsigned char)alias[k]) match = 0;
        if (match && !(attr & 0x08))
        {
            t->pos = o;
            t->lfns = run;
            memcpy(t->lfn, lfn, sizeof(lfn));
            t->first = byte_at(o + 26) | byte_at(o + 27) << 8;
            return 1;
        }
        run = 0;
    }
    return 0;
}
static int dir_cluster(int parent, const char *alias)
{
    struct target t;
    return find(parent, alias, &t) ? t.first : -1;
}

// The order of writes: D = data or directory sector, 1/2 = FAT copy, | = flush, repeats folded.
static void pattern(char *out, int max)
{
    int n = 0;
    for (int i = 0; i < fimg_ledger_count() && n < max - 1; i++)
    {
        const struct fimg_record *r = fimg_ledger(i);
        char c;
        if (r->kind == FIMG_READ) continue;
        if (r->kind == FIMG_FLUSH) c = '|';
        else if (r->lba < res_) c = '?';
        else if (r->lba < res_ + spf) c = '1';
        else if (r->lba < res_ + 2 * spf) c = '2';
        else c = 'D';
        if (r->status < 0) c = 'x';
        if (n && out[n - 1] == c && c != '|') continue;
        out[n++] = c;
    }
    out[n] = 0;
}

// What is expected of one mkdir: the parent's cluster, the alias, the number of long-name records.
struct expect { int parent; const char *alias; int lfns; };

// The creation invariant on a view: a published record (live short entry with the alias) is a
// directory of size 0 whose cluster ends its chain in both FATs and holds `.` (itself), `..` (the
// parent, 0 for the root) with the record's stamps, and zeroes after them, with all its long-name
// records in front; no slot of the parent's chain holds the 0xA5 fill of a free cluster.
static int invariant(const struct expect *e, int *final)
{
    struct target t;
    *final = 0;
    for (int i = 0; i < 65536; i++)
    {
        long o = slot_of(e->parent, i);
        if (o < 0 || (!e->parent && i >= roots)) break;
        if (byte_at(o) == 0xA5 && byte_at(o + 11) == 0xA5) return 0;
    }
    if (!find(e->parent, e->alias, &t)) return 1;
    long r = t.pos;
    int c = t.first;
    if (byte_at(r + 11) != 0x10 || byte_at(r + 28) || byte_at(r + 29) || byte_at(r + 30) || byte_at(r + 31) ||
        byte_at(r + 20) || byte_at(r + 21) || t.lfns != e->lfns || c < 2 || c > total_clusters + 1)
        return 0;
    if (fat(0, c) < 0xFFF8 || fat(1, c) < 0xFFF8) return 0;
    long d = cluster_off(c);
    for (int k = 0; k < 11; k++)
        if (byte_at(d + k) != ".          "[k] || byte_at(d + 32 + k) != "..         "[k]) return 0;
    for (int s = 0; s < 2; s++)
    {
        long x = d + 32 * s;
        int cl = byte_at(x + 26) | byte_at(x + 27) << 8;
        if (byte_at(x + 11) != 0x10 || cl != (s ? e->parent : c)) return 0;
        for (int k = 12; k < 32; k++)
            if (k != 26 && k != 27 && byte_at(x + k) != byte_at(r + k)) return 0;
    }
    for (long k = 64; k < (long)spc * ss; k++) if (byte_at(d + k)) return 0;
    *final = 1;
    return 1;
}

static void mount(void)
{
    CHECK(fimg_mount() == 0);
    memset(&process, 0, sizeof(process));
    current.process = &process;
    strcpy(process.cwd, "0:/");
}

// Crash cuts of the ledger since the reset: every position, every subset of the pending writes
// (up to 12 pending; more, like the 21 long-name records of a 512-byte-cluster directory, give none,
// all, every prefix, every suffix, every single write kept and every single write lost: 2^21 media
// are too many to rebuild).
static void cuts(const struct expect *e, const char *what, int need_final)
{
    static long masks[4096];
    int states = 0, bad = 0, finals = 0, max = 0;
    for (int at = 0; at <= fimg_ledger_count(); at++)
    {
        int k = fimg_cut_pending(at);
        if (k > max) max = k;
        if (k > 24)
        {
            printf("FAIL %s: %d pending at %d\n", what, k, at); failures++; return;
        }
        unsigned char keep[24];
        long all = (1L << k) - 1;
        int n = 0;
        if (k <= 12)
        {
            for (long m = 0; m <= all; m++) masks[n++] = m;
        }
        else
        {
            masks[n++] = 0;
            masks[n++] = all;
            for (int i = 0; i < k; i++)
            {
                masks[n++] = (1L << i) - 1;           // the first i writes
                masks[n++] = all & ~((1L << i) - 1);  // all but the first i
                masks[n++] = 1L << i;                 // only write i
                masks[n++] = all & ~(1L << i);        // all but write i
            }
        }
        for (int j = 0; j < n; j++)
        {
            for (int i = 0; i < k; i++) keep[i] = (masks[j] >> i) & 1;
            view = fimg_cut(at, keep);
            int final;
            states++;
            if (!invariant(e, &final)) bad++;
            finals += final;
        }
    }
    checks++;
    if (bad || (need_final && !finals))
    {
        printf("FAIL %s: %d of %d crash states break the creation order (%d final)\n", what, bad, states, finals);
        failures++;
    }
    else printf("%s: %d crash states (at most %d pending), all keep the order, %d published\n", what, states, max, finals);
}

static const char *GROWN = "0:/full/Grown directory";
static const char *LONG = "0:/A long directory name for mkdir";

int main(int argc, char **argv)
{
    if (argc != 5) { printf("usage: host-mkdir <before.img> <export> <small.img> <small export>\n"); return 2; }
    fimg_open(argv[1]);
    geometry();
    mount();
    int live = kalloc_live();
    view = fimg_view_durable();
    int full = dir_cluster(0, "FULL       ");
    int d = dir_cluster(0, "D          ");
    CHECK(full > 0 && d > 0 && fat(0, full) >= 0xFFF8);
    struct expect grown = { full, "GROWND~1   ", 2 };
    struct expect longe = { 0, "ALONGD~1   ", 3 };
    int status;
    pid_t pid;

    // D10: copy first, then path syntax, before any lookup. Nothing read or written.
    fimg_reset_counts();
    fail_copy = 1;
    CHECK(call("0:/NEW") == -EINVARG && copies == 1);
    fail_copy = 0;
    const char *syntax[] = {"0://NEW", "0:/nodir//x", "1:/NEW", "0:/NEW//", "0:/a\x01", "",
                            "0:/bad?", "0:/trailing.", "0:/ lead", "d//"};
    for (unsigned i = 0; i < sizeof(syntax) / sizeof(syntax[0]); i++) CHECK(call(syntax[i]) == -EINVARG);
    // The root exists, however it is written: refused by name alone, before any lookup.
    const char *root[] = {"0:/", "0:/d/..", "0:/d/../..", "..", "."};
    for (unsigned i = 0; i < sizeof(root) / sizeof(root[0]); i++)
        CHECK(call(root[i]) == -EEXIST);
    CHECK(fimg_counts.reads == 0 && fimg_counts.writes == 0 && fimg_counts.flushes == 0);
    char path[300];
    memcpy(path, "0:/nodir/", 9);
    memset(path + 9, 'a', 250);
    path[259] = 0;
    CHECK(call(path) == -ENOENT);                   // 259 characters: valid syntax, missing parent
    path[259] = 'a'; path[260] = 0;
    CHECK(call(path) == -EINVARG && copies == 1);   // 260: refused by the copy
    CHECK(fimg_counts.writes == 0 && fimg_counts.flushes == 0);

    // Refusals: nothing written, nothing left allocated.
    fimg_reset_counts();
    CHECK(call("0:/d") == -EEXIST && call("0:/D") == -EEXIST && call("0:/rodir") == -EEXIST);
    CHECK(call("0:/KEEP.TXT") == -EEXIST && call("0:/keep.txt") == -EEXIST && call("0:/full/F00.TXT") == -EEXIST);
    CHECK(call("0:/RORTHOX") == -EEXIST && call("0:/rorthox") == -EEXIST);
    CHECK(call("0:/nodir/x") == -ENOENT && call("0:/nodir/y/z") == -ENOENT && call("0:/KEEP.TXT/x") == -ENOTDIR);
    // Dots and one trailing slash resolve first: they name an existing directory, or a file as a parent.
    CHECK(call("0:/d/.") == -EEXIST && call("0:/d/") == -EEXIST && call("d") == -EEXIST && call("./d/") == -EEXIST);
    CHECK(call("0:/KEEP.TXT/") == -ENOTDIR && call("KEEP.TXT/") == -ENOTDIR && call("0:/KEEP.TXT/.") == -ENOTDIR);
    CHECK(call("0:/nodir/./x") == -ENOENT && call("nodir/x") == -ENOENT && call("0:/d/../nodir/x") == -ENOENT);
    CHECK(call("0:/rodir/x") == -ERDONLY && call("0:/rodir/A long name") == -ERDONLY);
    CHECK(fimg_counts.writes == 0 && fimg_counts.flushes == 0 && kalloc_live() == live);

    // No room: the child cluster (and the growth cluster) must all be free before anything is written.
    {
        int high = 0, gaps = 0;
        for (int c = 2; c <= total_clusters + 1; c++) if (fat(0, c)) high = c;
        for (int c = 2; c <= high; c++) if (!fat(0, c)) gaps++;
        CHECK(gaps == 0);
        for (int room = 0; room < 2; room++)
        {
            fflush(0);
            pid = fork();
            if (pid == 0)
            {
                int before = failures;
                fimg_set_capacity(data_off / ss + (high - 1 + room) * spc);
                mount();
                fimg_reset_counts();
                CHECK(call(GROWN) == -ENOSPC && fimg_counts.writes == 0 && kalloc_live() == live);
                if (room) CHECK(call("0:/ONE") == 0 && call("0:/TWO") == -ENOSPC);
                else CHECK(call("0:/ONE") == -ENOSPC && fimg_counts.writes == 0);
                fflush(0); _exit(failures != before ? 1 : 0);
            }
            waitpid(pid, &status, 0);
            CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
        }
    }

    // Every allocation on the way fails in turn: -ENOMEM, nothing written, nothing left; then it works.
    {
        int n, last = 0;
        for (n = 1; n <= 40; n++)
        {
            fflush(0);
            pid = fork();
            if (pid == 0)
            {
                int before = failures;
                fimg_reset_counts();
                kalloc_fail_at(kalloc_calls() + n);
                int r = call(GROWN);
                int hit = kalloc_failed();
                kalloc_fail_at(0);
                if (!hit) { CHECK(r == 0); fflush(0); _exit(failures != before ? 1 : 100); }
                CHECK(r == -ENOMEM && fimg_counts.writes == 0 && kalloc_live() == live);
                CHECK(call(GROWN) == 0);
                fflush(0); _exit(failures != before ? 1 : 0);
            }
            waitpid(pid, &status, 0);
            checks++;
            if (!WIFEXITED(status) || (WEXITSTATUS(status) != 0 && WEXITSTATUS(status) != 100))
            {
                printf("FAIL allocation %d: status %d\n", n, status);
                failures++;
            }
            if (WIFEXITED(status) && WEXITSTATUS(status) == 100) break;
            last = n;
        }
        CHECK(last >= 2 && n <= 40);
        printf("allocations on the mkdir path: %d\n", last);
    }

    // Write and flush failures, each in turn, on a creation that grows its parent: -EIO, later
    // changes stopped, and the durable media and every crash cut keep the order.
    for (int kind = 0; kind < 2; kind++)
    {
        int n;
        for (n = 1; n <= 40; n++)
        {
            fflush(0);
            pid = fork();
            if (pid == 0)
            {
                int before = failures;
                fimg_ledger_reset();
                if (kind) fimg_fail_flush(n, -EIO); else fimg_fail_write(n, -EIO);
                int r = call(GROWN);
                if (r == 0) { fflush(0); _exit(100); }
                int final;
                view = fimg_view_durable();
                CHECK(r == -EIO && invariant(&grown, &final));
                cuts(&grown, kind ? "flush failure" : "write failure", 0);
                CHECK(call("0:/AFTER") == -EIO);
                CHECK(process_open_file_policy(&process, "0:/New after failure.txt", RORTHOX_FILE_WRITE, FILE_OPEN_EXTENDED) == -EIO);
                CHECK(kalloc_live() == live);
                fflush(0); _exit(failures != before ? 1 : 0);
            }
            waitpid(pid, &status, 0);
            checks++;
            if (WIFEXITED(status) && WEXITSTATUS(status) == 100) break;
            if (!WIFEXITED(status) || WEXITSTATUS(status))
            {
                printf("FAIL %s %d: status %d\n", kind ? "flush" : "write", n, status);
                failures++;
            }
        }
        printf("%s failures injected: %d\n", kind ? "flush" : "write", n - 1);
        CHECK(n >= (kind ? 8 : 8) && n <= 40);
    }

    // Growth of the full directory: order, cuts, final state.
    char order[64];
    fimg_ledger_reset();
    CHECK(call(GROWN) == 0);
    pattern(order, sizeof(order));
    printf("growing parent: writes %s\n", order);
    CHECK(strncmp(order, "D|1|2|D|1|2|1|2|D|D|", 64) == 0);
    cuts(&grown, "growing parent", 1);
    view = fimg_view_live();
    int final;
    CHECK(invariant(&grown, &final) && final);
    CHECK(fat(0, full) >= 2 && fat(0, full) < 0xFFF8 && fat(0, fat(0, full)) >= 0xFFF8);
    CHECK(call(GROWN) == -EEXIST && call("0:/full/GROWND~1") == -EEXIST && call("0:/FULL/grown DIRECTORY") == -EEXIST);

    // A long name in the root, its set crossing a root sector.
    fimg_ledger_reset();
    CHECK(call(LONG) == 0);
    pattern(order, sizeof(order));
    printf("long name in the root: writes %s\n", order);
    CHECK(strncmp(order, "D|1|2|D|D|", 64) == 0);
    cuts(&longe, "long name in the root", 1);
    view = fimg_view_live();
    struct target lt;
    CHECK(find(0, longe.alias, &lt) && lt.lfn[0] / 512 == lt.lfn[1] / 512 && lt.lfn[2] / 512 == lt.pos / 512 &&
          lt.lfn[1] / 512 != lt.pos / 512);

    // Nested: `..` is the new parent's cluster; a short name needs one slot.
    int lc = dir_cluster(0, longe.alias);
    struct expect inner = { lc, "INNER      ", 0 };
    fimg_ledger_reset();
    CHECK(call("0:/ALONGD~1/INNER") == 0);
    pattern(order, sizeof(order));
    printf("short name in a new directory: writes %s\n", order);
    CHECK(strncmp(order, "D|1|2|D|D|", 64) == 0);
    cuts(&inner, "short name in a new directory", 1);
    struct expect nd = { d, "NESTED~1   ", 1 };
    CHECK(call("0:/d/Nested in d") == 0);
    view = fimg_view_live();
    CHECK(invariant(&nd, &final) && final);

    // A file made through 25 inside a new directory reads back.
    int fd = process_open_file_policy(&process, "0:/A long directory name for mkdir/INNER/File in a new directory.txt",
                                      RORTHOX_FILE_WRITE, FILE_OPEN_EXTENDED);
    CHECK(fd == 1 && file_write(process_file_descriptor(&process, fd), "inside", 6) == 6 && process_close_file(&process, fd) == 0);
    fd = process_open_file(&process, "0:/ALONGD~1/INNER/FILEIN~1.TXT", RORTHOX_FILE_READ);
    char text[8] = {0};
    CHECK(fd == 1 && file_read(process_file_descriptor(&process, fd), text, 7) == 6 && strncmp(text, "inside", 7) == 0);
    CHECK(process_close_file(&process, fd) == 0);
    CHECK(call("0:/ALONGD~1/INNER") == -EEXIST && call("0:/ALONGD~1/inner") == -EEXIST);

    CHECK(kalloc_live() == live && kalloc_bad_frees() == 0);
    view = fimg_view_live();
    CHECK(fimg_export(view, argv[2]) == 0);
    for (int c = 2; c < total_clusters + 2; c++) if (fat(0, c) != fat(1, c)) { CHECK(!"FAT copies differ"); break; }

    // A 512-byte-cluster volume, a parent with 2 free slots: the longest name the path copy allows
    // (254 characters, 20 long-name records + the short one = 21 slots) needs two growth clusters.
    // The child directory takes the first free cluster that is neither of them.
    fimg_open(argv[3]);
    geometry();
    mount();
    live = kalloc_live();
    view = fimg_view_durable();
    int small = dir_cluster(0, "P          ");
    int free3[3] = { 0, 0, 0 }, nfree = 0;
    for (int c = 2; c < total_clusters + 2 && nfree < 3; c++) if (!fat(0, c) && !fat(1, c)) free3[nfree++] = c;
    CHECK(spc == 1 && small > 0 && fat(0, small) >= 0xFFF8 && nfree == 3);
    char name[300];
    memcpy(name, "0:/P/", 5);
    memset(name + 5, 'n', 254);
    name[259] = 0;
    struct expect wide = { small, "NNNNNN~1   ", 20 };
    fimg_ledger_reset();
    CHECK(call(name) == 0);
    pattern(order, sizeof(order));
    printf("two growth clusters (512-byte clusters): writes %s\n", order);
    CHECK(strncmp(order, "D|1|2|D|1|2|1|2|D|D|", 64) == 0);
    cuts(&wide, "two growth clusters", 1);
    view = fimg_view_live();
    struct target wt;
    CHECK(invariant(&wide, &final) && final && find(small, wide.alias, &wt) && wt.lfns == 20);
    // The parent is the old cluster and the two growth clusters, in the order of the free clusters;
    // the child is the next free cluster, in no chain but its own.
    CHECK(fat(0, small) == free3[0] && fat(0, free3[0]) == free3[1] && fat(0, free3[1]) >= 0xFFF8);
    CHECK(fat(1, small) == free3[0] && fat(1, free3[0]) == free3[1] && fat(1, free3[1]) >= 0xFFF8);
    CHECK(wt.first == free3[2] && fat(0, wt.first) >= 0xFFF8 && fat(1, wt.first) >= 0xFFF8);
    CHECK(slot_of(small, 47) >= 0 && slot_of(small, 48) < 0);
    CHECK(call(name) == -EEXIST && kalloc_live() == live && kalloc_bad_frees() == 0);
    CHECK(fimg_export(view, argv[4]) == 0);
    for (int c = 2; c < total_clusters + 2; c++) if (fat(0, c) != fat(1, c)) { CHECK(!"FAT copies differ (512)"); break; }

    printf("mkdir host check: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
