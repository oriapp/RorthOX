/*
 * Syscall 23 (rmdir) host check: the real handler (isr80h/fs.c), handle table (task/process.c),
 * VFS (file.c, pparser.c), fat16.c and vfat.c on the image disk model. Only the copy of the path
 * (must be asked for exactly 260 bytes) is a stand-in.
 * argv[1] = before.img from rmdir-image.py make; argv[2] = file for the final image export.
 * Slot positions, chains and dot records come from raw reads of the image here, not from the kernel.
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
    return (int)HOST_SYSCALL(rmdir, 0x1234);
}
static int call_mkdir(const char *path)
{
    input = path;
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
struct target { long pos; long lfn[20]; int lfns; int chain[16]; int clusters; int first; unsigned char saved[4][4096]; };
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
            t->clusters = 0;
            for (int c = t->first; c >= 2 && c < 0xFFF8 && t->clusters < 16; c = fat(0, c)) t->chain[t->clusters++] = c;
            // The directory's own clusters as they are now: rmdir never writes them.
            for (int i = 0; i < t->clusters && i < 4; i++)
                for (long k = 0; k < (long)spc * ss && k < 4096; k++) t->saved[i][k] = byte_at(cluster_off(t->chain[i]) + k);
            return 1;
        }
        run = 0;
    }
    return 0;
}

// The order of writes: D = directory sector, 1/2 = FAT copy, | = flush, consecutive repeats folded.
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

// The removal invariant on a view: a freed cluster means the name is fully unpublished, a deleted
// long-name slot means the short record is deleted, no slot is ever 0x00, and the directory's own
// clusters (its `.` and `..`) are never written.
static int invariant(const struct target *t, int *final)
{
    int short_live = byte_at(t->pos) != 0xE5, lfn_dead = 0, freed = 0, zero = byte_at(t->pos) == 0;
    for (int i = 0; i < t->lfns; i++)
    {
        if (byte_at(t->lfn[i]) == 0xE5) lfn_dead++;
        if (byte_at(t->lfn[i]) == 0) zero = 1;
    }
    for (int i = 0; i < t->clusters; i++)
        for (int copy = 0; copy < 2; copy++) if (!fat(copy, t->chain[i])) freed++;
    *final = !short_live && lfn_dead == t->lfns && freed == 2 * t->clusters;
    if (zero) return 0;
    if (freed && (short_live || lfn_dead != t->lfns)) return 0;
    if (lfn_dead && short_live) return 0;
    for (int i = 0; i < t->clusters; i++)
        for (long k = 0; k < (long)spc * ss; k++)
            if (k < 4096 && i < 4 && byte_at(cluster_off(t->chain[i]) + k) != t->saved[i][k]) return 0;
    return 1;
}

static void mount(void)
{
    CHECK(fimg_mount() == 0);
    memset(&process, 0, sizeof(process));
    current.process = &process;
    strcpy(process.cwd, "0:/");
}

// Crash cuts of the ledger since the reset: every position, every subset of the pending writes.
static void cuts(const struct target *t, const char *what, int need_final)
{
    int states = 0, bad = 0, finals = 0;
    for (int at = 0; at <= fimg_ledger_count(); at++)
    {
        int k = fimg_cut_pending(at);
        if (k > 12) { printf("FAIL %s: %d pending at %d\n", what, k, at); failures++; return; }
        unsigned char keep[12];
        for (int mask = 0; mask < (1 << k); mask++)
        {
            for (int i = 0; i < k; i++) keep[i] = (mask >> i) & 1;
            view = fimg_cut(at, keep);
            int final;
            states++;
            if (!invariant(t, &final)) bad++;
            finals += final;
        }
    }
    checks++;
    if (bad || (need_final && !finals))
    {
        printf("FAIL %s: %d of %d crash states break the removal order (%d final)\n", what, bad, states, finals);
        failures++;
    }
    else printf("%s: %d crash states, all keep the order\n", what, states);
}

// Run <path> on an image changed by <craft> (in a child process): expect <want> and no write.
static void crafted(const char *what, void (*craft)(unsigned char *b), const char *path, int want)
{
    fflush(0);
    pid_t pid = fork();
    if (pid == 0)
    {
        int before = failures;
        craft(fimg_durable());
        mount();
        int live = kalloc_live();
        fimg_reset_counts();
        int r = call(path);
        checks++;
        if (r != want || fimg_counts.writes || fimg_counts.flushes || kalloc_live() != live)
        {
            printf("FAIL crafted %s: %d (want %d), %d writes\n", what, r, want, fimg_counts.writes);
            failures++;
        }
        fflush(0); _exit(failures != before ? 1 : 0);
    }
    int status;
    waitpid(pid, &status, 0);
    checks++;
    if (!WIFEXITED(status) || WEXITSTATUS(status)) { printf("FAIL crafted %s: status %d\n", what, status); failures++; }
    else printf("crafted %s: %d\n", what, want);
}

static int empty_c, grown_c, grown_last;
static void put(unsigned char *b, long o, const char *name, int attr, int cluster)
{
    memset(b + o, 0, 32);
    memcpy(b + o, name, 11);
    b[o + 11] = attr;
    b[o + 26] = cluster & 0xFF;
    b[o + 27] = cluster >> 8;
}
static void dot_cluster(unsigned char *b) { b[cluster_off(empty_c) + 26] ^= 1; }
static void dotdot_cluster(unsigned char *b) { b[cluster_off(empty_c) + 32 + 26] = 5; }
static void dot_deleted(unsigned char *b) { b[cluster_off(empty_c)] = 0xE5; }
static void dot_name(unsigned char *b) { b[cluster_off(empty_c) + 1] = 'X'; }
static void dotdot_file(unsigned char *b) { b[cluster_off(empty_c) + 32 + 11] = 0x20; }
static void dot_high(unsigned char *b) { b[cluster_off(empty_c) + 20] = 1; }
static void dots_swapped(unsigned char *b)
{
    put(b, cluster_off(empty_c), "..         ", 0x10, 0);
    put(b, cluster_off(empty_c) + 32, ".          ", 0x10, empty_c);
}
static void extra_dot(unsigned char *b) { put(b, cluster_off(empty_c) + 64, "..         ", 0x10, 0); }
static void dot_prefixed(unsigned char *b) { put(b, cluster_off(empty_c) + 64, ".HIDDEN    ", 0x12, 0); }
static void label_inside(unsigned char *b) { put(b, cluster_off(empty_c) + 64, "LABEL      ", 0x08, 0); }
static void live_file(unsigned char *b) { put(b, cluster_off(empty_c) + 64, "FILE    TXT", 0x20, 0); }
static void hidden_system(unsigned char *b) { put(b, cluster_off(empty_c) + 64, "HIDDEN  SYS", 0x06, 0); }
static void after_end(unsigned char *b) { put(b, cluster_off(empty_c) + 96, "GHOST   TXT", 0x20, 0); }
static void deleted_after_end(unsigned char *b)
{
    put(b, cluster_off(empty_c) + 96, "GHOST   TXT", 0x20, 0);
    b[cluster_off(empty_c) + 96] = 0xE5;
}
// A live record in the last slot of the third cluster, behind the deleted slots and the 0x00 tail.
static void after_end_far(unsigned char *b)
{
    put(b, cluster_off(grown_last) + (long)spc * ss - 32, "GHOST   TXT", 0x20, 0);
}
static void orphan_then_deleted(unsigned char *b)
{
    long o = cluster_off(empty_c) + 64;
    memset(b + o, 0xFF, 32);
    b[o] = 0x41; b[o + 11] = 0x0F; b[o + 12] = 0; b[o + 13] = 0; b[o + 26] = b[o + 27] = 0;
    put(b, o + 32, "OLD     TXT", 0x20, 0);
    b[o + 32] = 0xE5;
}
static void lfn_with_child(unsigned char *b)
{
    long o = cluster_off(empty_c) + 64;
    memset(b + o, 0xFF, 32);
    b[o] = 0x41; b[o + 11] = 0x0F; b[o + 12] = 0; b[o + 13] = 0; b[o + 26] = b[o + 27] = 0;
    put(b, o + 32, "CHILD   TXT", 0x20, 0);
}
static void chain_loop(unsigned char *b)
{
    for (int copy = 0; copy < 2; copy++)
    {
        long off = (long)(res_ + copy * spf) * ss + grown_last * 2;
        b[off] = grown_c & 0xFF;
        b[off + 1] = grown_c >> 8;
    }
}
static void chain_bad(unsigned char *b)
{
    for (int copy = 0; copy < 2; copy++)
    {
        long off = (long)(res_ + copy * spf) * ss + grown_last * 2;
        b[off] = 0xF7;
        b[off + 1] = 0xFF;
    }
}
static int child_c;
static void child_dotdot_root(unsigned char *b) { b[cluster_off(child_c) + 32 + 26] = 0; b[cluster_off(child_c) + 32 + 27] = 0; }

static const char *LONG_PATH = "0:/An empty directory with a long name";

int main(int argc, char **argv)
{
    if (argc != 3) { printf("usage: host-rmdir <before.img> <export>\n"); return 2; }
    fimg_open(argv[1]);
    geometry();
    mount();
    int live = kalloc_live();
    view = fimg_view_durable();
    struct target et, lt, gt, nt, it, st, ct, dt;
    CHECK(find(0, "EMPTY      ", &et) && et.lfns == 0 && et.clusters == 1);
    CHECK(find(0, "ANEMPT~1   ", &lt) && lt.lfns == 3 && lt.clusters == 1);
    CHECK(find(0, "GROWN      ", &gt) && gt.lfns == 0 && gt.clusters == 3);
    CHECK(find(0, "DELETED    ", &dt) && dt.clusters == 1);
    CHECK(find(0, "SUB        ", &st) && find(st.first, "CHILD      ", &ct));
    struct target d;
    CHECK(find(0, "D          ", &d) && find(d.first, "ANESTE~1   ", &nt) && nt.lfns == 2 && find(d.first, "INNER      ", &it));
    empty_c = et.first;
    grown_c = gt.first;
    grown_last = gt.chain[2];
    child_c = ct.first;

    // Copy first, then path syntax, before any lookup. Nothing read or written.
    fimg_reset_counts();
    fail_copy = 1;
    CHECK(call("0:/EMPTY") == -EINVARG && copies == 1);
    fail_copy = 0;
    const char *syntax[] = {"0:/", "0://EMPTY", "0:/EMPTY/..", "0:/d/..", "0:/nodir//x", "1:/EMPTY", "0:/EMPTY//", "0:/a\x01",
                            "", "0:/bad?", "0:/.", "..", ".", "/"};
    for (unsigned i = 0; i < sizeof(syntax) / sizeof(syntax[0]); i++) CHECK(call(syntax[i]) == -EINVARG);
    CHECK(fimg_counts.reads == 0 && fimg_counts.writes == 0 && fimg_counts.flushes == 0);
    char path[300];
    memcpy(path, "0:/d/", 5);
    memset(path + 5, 'a', 254);
    path[259] = 0;
    CHECK(call(path) == -ENOENT);                   // 259 characters: valid syntax, no such directory
    path[259] = 'a'; path[260] = 0;
    CHECK(call(path) == -EINVARG && copies == 1);   // 260: refused by the copy
    CHECK(fimg_counts.writes == 0 && fimg_counts.flushes == 0);

    // Refusals: nothing written, nothing left allocated.
    fimg_reset_counts();
    CHECK(call("0:/KEEP.TXT") == -ENOTDIR && call("0:/d/NESTED.TXT") == -ENOTDIR && call("0:/fstest.elf") == -ENOTDIR);
    CHECK(call("0:/RORTHOX") == -ENOENT && call("0:/rorthox") == -ENOENT && call("0:/d/RORTHOX") == -ENOENT);
    CHECK(call("0:/missing") == -ENOENT && call("0:/nodir/x") == -ENOENT && call("0:/KEEP.TXT/x") == -ENOTDIR);
    // Dots, a trailing slash and relative names resolve first; a file with a slash is not a directory.
    CHECK(call("0:/d/.") == -ENOTEMPTY && call("0:/d/") == -ENOTEMPTY && call("d") == -ENOTEMPTY && call("./d/") == -ENOTEMPTY);
    CHECK(call("0:/nodir/.") == -ENOENT && call("nodir/") == -ENOENT && call("nodir/x") == -ENOENT);
    CHECK(call("0:/KEEP.TXT/") == -ENOTDIR && call("KEEP.TXT/") == -ENOTDIR && call("0:/d/NESTED.TXT/") == -ENOTDIR);
    CHECK(call("0:/live") == -ENOTEMPTY && call("0:/LIVE") == -ENOTEMPTY && call("0:/hidden") == -ENOTEMPTY);
    CHECK(call("0:/sub") == -ENOTEMPTY && call("0:/d") == -ENOTEMPTY);
    CHECK(call("0:/orphan") == -EIO);
    CHECK(call("0:/rodir") == -ERDONLY && call("0:/rop/child") == -ERDONLY && call("0:/ROP/CHILD") == -ERDONLY);
    // A handle on the directory itself (a kernel READ open through the legacy path) pins its record.
    int kfd = fopen_status("0:/EMPTY", "r");
    CHECK(kfd > 0 && call("0:/EMPTY") == -EISTKN && call("0:/empty") == -EISTKN && fclose(kfd) == 0);
    // A file open inside a directory: it isn't empty anyway.
    int fd = process_open_file(&process, "0:/live/F.TXT", RORTHOX_FILE_READ);
    CHECK(fd == 1 && call("0:/live") == -ENOTEMPTY && process_close_file(&process, fd) == 0);
    CHECK(fimg_counts.writes == 0 && fimg_counts.flushes == 0 && kalloc_live() == live);

    // Crafted metadata: never removed, never written.
    crafted("`.` with a wrong cluster", dot_cluster, "0:/EMPTY", -EIO);
    crafted("`..` with a wrong cluster", dotdot_cluster, "0:/EMPTY", -EIO);
    crafted("`.` deleted", dot_deleted, "0:/EMPTY", -EIO);
    crafted("`.` misnamed", dot_name, "0:/EMPTY", -EIO);
    crafted("`..` not a directory", dotdot_file, "0:/EMPTY", -EIO);
    crafted("`.` with high cluster bits", dot_high, "0:/EMPTY", -EIO);
    crafted("`.` and `..` swapped", dots_swapped, "0:/EMPTY", -EIO);
    crafted("a third dot record", extra_dot, "0:/EMPTY", -EIO);
    crafted("a dot-prefixed short record", dot_prefixed, "0:/EMPTY", -EIO);
    crafted("a volume label inside", label_inside, "0:/EMPTY", -EIO);
    crafted("a live file", live_file, "0:/EMPTY", -ENOTEMPTY);
    crafted("a hidden system file", hidden_system, "0:/EMPTY", -ENOTEMPTY);
    crafted("a live record after the 0x00 end mark", after_end, "0:/EMPTY", -EIO);
    crafted("a live record in the last slot of the third cluster", after_end_far, "0:/grown", -EIO);
    crafted("an orphan long-name record before a deleted slot", orphan_then_deleted, "0:/EMPTY", -EIO);
    crafted("a long-name record with its short record", lfn_with_child, "0:/EMPTY", -ENOTEMPTY);
    crafted("a chain loop", chain_loop, "0:/grown", -EIO);
    crafted("a chain into a bad cluster", chain_bad, "0:/grown", -EIO);
    crafted("a nested `..` pointing at the root", child_dotdot_root, "0:/sub/child", -EIO);

    // A deleted record behind the 0x00 end mark is fine: the directory is empty.
    fflush(0);
    pid_t pid = fork();
    if (pid == 0)
    {
        int before = failures;
        deleted_after_end(fimg_durable());
        mount();
        CHECK(call("0:/EMPTY") == 0);
        fflush(0); _exit(failures != before ? 1 : 0);
    }
    int status;
    waitpid(pid, &status, 0);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);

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
                int r = call("0:/grown");
                int hit = kalloc_failed();
                kalloc_fail_at(0);
                if (!hit) { CHECK(r == 0); fflush(0); _exit(failures != before ? 1 : 100); }
                CHECK(r == -ENOMEM && fimg_counts.writes == 0 && kalloc_live() == live);
                CHECK(call("0:/grown") == 0);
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
        printf("allocations on the rmdir path: %d\n", last);
    }

    // Write and flush failures, each in turn, on a long name and on a grown directory: -EIO,
    // mutation disabled, and the durable media and every crash cut keep the order.
    for (int which = 0; which < 2; which++)
    {
        const struct target *t = which ? &gt : &lt;
        const char *p = which ? "0:/grown" : LONG_PATH;
        for (int kind = 0; kind < 2; kind++)
        {
            int n;
            for (n = 1; n <= 30; n++)
            {
                fflush(0);
                pid = fork();
                if (pid == 0)
                {
                    int before = failures;
                    fimg_ledger_reset();
                    if (kind) fimg_fail_flush(n, -EIO); else fimg_fail_write(n, -EIO);
                    int r = call(p);
                    if (r == 0) { fflush(0); _exit(100); }
                    int final;
                    view = fimg_view_durable();
                    CHECK(r == -EIO && invariant(t, &final) && !final);
                    cuts(t, kind ? "flush failure" : "write failure", 0);
                    CHECK(call("0:/EMPTY") == -EIO && call_mkdir("0:/AFTER") == -EIO);
                    CHECK(kalloc_live() == live);
                    fflush(0); _exit(failures != before ? 1 : 0);
                }
                waitpid(pid, &status, 0);
                checks++;
                if (WIFEXITED(status) && WEXITSTATUS(status) == 100) break;
                if (!WIFEXITED(status) || WEXITSTATUS(status))
                {
                    printf("FAIL %s %s %d: status %d\n", p, kind ? "flush" : "write", n, status);
                    failures++;
                }
            }
            printf("%s: %s failures injected: %d\n", p, kind ? "flush" : "write", n - 1);
            CHECK(n >= (which ? (kind ? 4 : 7) : (kind ? 5 : 6)) && n <= 30);
        }
    }

    // Orders, crash cuts and final states.
    char order[64];
    int final;
    fimg_ledger_reset();
    CHECK(call(LONG_PATH) == 0);
    pattern(order, sizeof(order));
    printf("long name in the root: writes %s\n", order);
    CHECK(strncmp(order, "D|D|1|2|", 64) == 0);
    cuts(&lt, "long name in the root", 1);
    view = fimg_view_live();
    CHECK(invariant(&lt, &final) && final);

    fimg_ledger_reset();
    CHECK(call("0:/grown") == 0);
    pattern(order, sizeof(order));
    printf("grown directory (3 clusters): writes %s\n", order);
    CHECK(strncmp(order, "D|1|2|", 64) == 0);
    cuts(&gt, "grown directory", 1);
    view = fimg_view_live();
    CHECK(invariant(&gt, &final) && final);

    fimg_ledger_reset();
    CHECK(call("0:/D/A NESTED EMPTY DIRECTORY") == 0);
    pattern(order, sizeof(order));
    CHECK(strncmp(order, "D|D|1|2|", 64) == 0);
    cuts(&nt, "long name in d", 1);

    fimg_ledger_reset();
    CHECK(call("d/INNER") == 0 && call("EMPTY/") == 0 && call("0:/deleted") == 0);
    CHECK(call("0:/sub") == -ENOTEMPTY && call("/sub/child") == 0 && call("sub/.") == 0);
    view = fimg_view_live();
    CHECK(invariant(&et, &final) && final && invariant(&it, &final) && final);
    CHECK(byte_at(st.pos) == 0xE5 && !fat(0, st.first) && !fat(1, st.first) && !fat(0, ct.first) && !fat(1, ct.first));
    CHECK(call("0:/EMPTY") == -ENOENT && call("0:/ANEMPT~1") == -ENOENT && call(LONG_PATH) == -ENOENT);
    CHECK(process_open_file(&process, "0:/EMPTY", RORTHOX_FILE_READ) < 0);

    // Made through 22, grown past one cluster, emptied and removed through 23: no cluster lost.
    int free_before = 0, free_after = 0;
    for (int c = 2; c < total_clusters + 2; c++) if (!fat(0, c)) free_before++;
    CHECK(call_mkdir("0:/made") == 0);
    char child[16];
    memcpy(child, "0:/made/D00", 12);
    for (int i = 0; i < 63; i++)
    {
        child[9] = '0' + i / 10;
        child[10] = '0' + i % 10;
        CHECK(call_mkdir(child) == 0);
    }
    view = fimg_view_live();
    struct target mt;
    CHECK(find(0, "MADE       ", &mt) && mt.clusters == 2);
    CHECK(call("0:/made") == -ENOTEMPTY);
    for (int i = 0; i < 63; i++)
    {
        child[9] = '0' + i / 10;
        child[10] = '0' + i % 10;
        CHECK(call(child) == 0);
    }
    CHECK(call("0:/made") == 0);
    view = fimg_view_live();
    for (int c = 2; c < total_clusters + 2; c++) if (!fat(0, c)) free_after++;
    CHECK(free_after == free_before);
    CHECK(call_mkdir("0:/EMPTY") == 0 && call("0:/empty") == 0);

    CHECK(kalloc_live() == live && kalloc_bad_frees() == 0);
    view = fimg_view_live();
    CHECK(fimg_export(view, argv[2]) == 0);
    for (int c = 2; c < total_clusters + 2; c++) if (fat(0, c) != fat(1, c)) { CHECK(!"FAT copies differ"); break; }

    printf("rmdir host check: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
