/*
 * Syscall 20 (unlink) host check: the real handler (isr80h/fs.c), handle table (task/process.c),
 * VFS (file.c, pparser.c), fat16.c and vfat.c on the image disk model. Only the copy of the path
 * (must be asked for exactly 260 bytes) is a stand-in.
 * argv[1] = before.img from scripts/tests/lib/unlink-image.py make; argv[2] = file for the final image export.
 * Slot positions and chains come from raw reads of the image here, not from the kernel.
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
    return (int)HOST_SYSCALL(unlink, 0x1234);
}

// Geometry and raw lookups on a view (an array of sector pointers).
static int ss, spc, res_, spf, roots, root_off, data_off;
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
}
static const unsigned char **view;
static int byte_at(long off) { return view[off / 512][off % 512]; }
static int fat(int copy, int c)
{
    long off = (long)(res_ + copy * spf) * ss + c * 2;
    return byte_at(off) | byte_at(off + 1) << 8;
}
static long slot_of(int first, int i)
{
    if (!first) return root_off + i * 32L;
    int per = spc * ss / 32, c = first;
    while (i >= per) { c = fat(0, c); i -= per; }
    return data_off + (long)(c - 2) * spc * ss + i * 32L;
}
struct target { long pos; long lfn[20]; int lfns; int chain[16]; int clusters; int first; };
// Find a live short record by its 11 alias bytes in directory <first> (0 = root).
static int find(int first, const char *alias, struct target *t)
{
    int run = 0, max = first ? 65536 : roots;
    long lfn[20];
    for (int i = 0; i < max; i++)
    {
        long o = slot_of(first, i);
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
            return 1;
        }
        run = 0;
    }
    return 0;
}
static int dir_cluster(const char *alias)
{
    struct target t;
    return find(0, alias, &t) ? t.first : -1;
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
// long-name slot means the short record is deleted, and no slot is ever 0x00.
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


static const char LONG_ALIAS[] = "ALONGF~1TXT";
static const char *LONG_PATH = "0:/A long file name for unlink test.txt";

int main(int argc, char **argv)
{
    if (argc != 3) { printf("usage: host-unlink <before.img> <export>\n"); return 2; }
    fimg_open(argv[1]);
    geometry();
    mount();
    int live = kalloc_live();
    view = fimg_view_durable();
    struct target lt, nt, et, bt;
    CHECK(find(0, LONG_ALIAS, &lt) && lt.lfns == 3 && lt.clusters == 3);
    int d = dir_cluster("D          ");
    CHECK(d > 0 && find(d, "NESTED~1TXT", &nt) && nt.lfns == 2 && nt.clusters == 2);
    CHECK(find(0, "EMPTY   TXT", &et) && et.clusters == 0 && et.lfns == 0);
    CHECK(find(0, "BUSYLO~1TXT", &bt) && bt.lfns == 2);
    // The set crosses a root sector: two long-name slots in one sector, the third and the short record in the next.
    CHECK(lt.lfn[0] / 512 == lt.lfn[1] / 512 && lt.lfn[2] / 512 == lt.pos / 512 && lt.lfn[1] / 512 != lt.pos / 512);
    CHECK(nt.lfn[0] / 512 != nt.pos / 512);

    // D10: copy first, then path syntax, before any lookup. Nothing written.
    fimg_reset_counts();
    fail_copy = 1;
    CHECK(call("0:/ROOT.TXT") == -EINVARG && copies == 1);
    fail_copy = 0;
    const char *syntax[] = {"0://ROOT.TXT", "0:/nodir//x", "1:/ROOT.TXT", "0:/ROOT.TXT//", "0:/a\x01", "",
                            "d//"};
    for (unsigned i = 0; i < sizeof(syntax) / sizeof(syntax[0]); i++) CHECK(call(syntax[i]) == -EINVARG);
    // The root is a directory, however it is written: refused by name alone, before any lookup.
    const char *root[] = {"0:/", "0:/d/..", "/", ".."};
    for (unsigned i = 0; i < sizeof(root) / sizeof(root[0]); i++)
        CHECK(call(root[i]) == -EISDIR);
    CHECK(fimg_counts.reads == 0 && fimg_counts.writes == 0 && fimg_counts.flushes == 0);
    char path[300];
    memcpy(path, "0:/d/", 5);
    memset(path + 5, 'a', 254);
    memcpy(path + 259, "", 1);
    CHECK(call(path) == -ENOENT);           // 259 characters (component 254): valid syntax, no such file
    path[259] = 'a'; path[260] = 0;
    CHECK(call(path) == -EINVARG && copies == 1);   // 260: refused by the copy
    CHECK(fimg_counts.writes == 0 && fimg_counts.flushes == 0);

    // Refusals: nothing written, nothing left allocated.
    fimg_reset_counts();
    CHECK(call("0:/d") == -EISDIR && call("0:/RODIR") == -EISDIR);
    CHECK(call("0:/RORTHOX") == -ENOENT && call("0:/rorthox") == -ENOENT && call("0:/d/RORTHOX") == -ENOENT);
    // A directory named by a dot, a trailing slash or a relative name is still a directory; a file with a slash is not one.
    CHECK(call("0:/d/.") == -EISDIR && call("0:/d/") == -EISDIR && call("d") == -EISDIR && call("./d/") == -EISDIR);
    CHECK(call("0:/nodir/.") == -ENOENT && call("nodir/") == -ENOENT && call("nodir/x.txt") == -ENOENT);
    CHECK(call("0:/ROOT.TXT/") == -ENOTDIR && call("ROOT.TXT/") == -ENOTDIR);
    CHECK(call("0:/missing.txt") == -ENOENT && call("0:/nodir/x.txt") == -ENOENT && call("0:/ROOT.TXT/x") == -ENOTDIR);
    CHECK(call("0:/RO.TXT") == -ERDONLY && call("0:/ro.txt") == -ERDONLY && call("0:/rodir/IN.TXT") == -ERDONLY);
    int fd = process_open_file(&process, "0:/BUSY.TXT", RORTHOX_FILE_READ);
    CHECK(fd == 1 && call("0:/BUSY.TXT") == -EISTKN && call("0:/busy.txt") == -EISTKN);
    CHECK(process_close_file(&process, fd) == 0);
    fd = process_open_file_policy(&process, "0:/Busy long name.txt", RORTHOX_FILE_APPEND, FILE_OPEN_EXTENDED);
    CHECK(fd == 1 && call("0:/BUSYLO~1.TXT") == -EISTKN && call("0:/busy LONG name.txt") == -EISTKN);
    CHECK(process_close_file(&process, fd) == 0);
    // A kernel-side READ handle on a directory (fopen_status, legacy) also pins its record; the
    // directory itself is refused first anyway, so check its file under an 8.3 path instead.
    int kfd = fopen_status("0:/d/NESTED.TXT", "r");
    CHECK(kfd > 0 && call("0:/d/NESTED.TXT") == -EISTKN && fclose(kfd) == 0);
    CHECK(fimg_counts.writes == 0 && fimg_counts.flushes == 0 && kalloc_live() == live);
    view = fimg_view_live();
    CHECK(find(0, "BUSY    TXT", &bt) && find(0, "RO      TXT", &bt));

    // A directory can't be opened through 13 by a process, but the kernel's own fopen can hold a
    // READ handle on one: a handle of another type. Its record is the directory's own, so unlink
    // still refuses the directory by its type (nothing written), and the files inside are not busy.
    CHECK(process_open_file(&process, "0:/d", RORTHOX_FILE_READ) == -EISDIR);
    fimg_reset_counts();
    fflush(0);
    pid_t dpid = fork();
    if (dpid == 0)
    {
        int before = failures;
        int dfd = fopen_status("0:/d", "r");
        CHECK(dfd > 0);
        CHECK(call("0:/d") == -EISDIR && fimg_counts.writes == 0 && fimg_counts.flushes == 0);
        CHECK(call("0:/d/NESTED.TXT") == 0);
        CHECK(call("0:/d") == -EISDIR && fclose(dfd) == 0);
        fflush(0); _exit(failures != before ? 1 : 0);
    }
    int dstatus;
    waitpid(dpid, &dstatus, 0);
    CHECK(WIFEXITED(dstatus) && WEXITSTATUS(dstatus) == 0);
    CHECK(call("0:/d") == -EISDIR && call("0:/RODIR") == -EISDIR);
    CHECK(fimg_counts.writes == 0 && fimg_counts.flushes == 0 && kalloc_live() == live);

    // A long-name set that doesn't decode (bad checksum): -EIO, nothing written.
    fflush(0);
    pid_t pid = fork();
    if (pid == 0)
    {
        int before = failures;
        struct target b2;
        view = fimg_view_durable();
        find(0, "BUSYLO~1TXT", &b2);
        fimg_durable()[b2.lfn[0] + 13] ^= 0x5A;
        mount();
        fimg_reset_counts();
        CHECK(call("0:/BUSYLO~1.TXT") == -EIO && fimg_counts.writes == 0);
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
                int r = call(LONG_PATH);
                int hit = kalloc_failed();
                kalloc_fail_at(0);
                if (!hit) { CHECK(r == 0); fflush(0); _exit(failures != before ? 1 : 100); }
                CHECK(r == -ENOMEM && fimg_counts.writes == 0 && kalloc_live() == live);
                CHECK(call(LONG_PATH) == 0);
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
        printf("allocations on the unlink path: %d\n", last);
    }

    // Write and flush failures, each in turn: -EIO, mutation disabled after the first write, and the
    // durable media keeps the order.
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
                int r = call(LONG_PATH);
                if (r == 0) { fflush(0); _exit(100); }
                int final;
                view = fimg_view_durable();
                CHECK(r == -EIO && invariant(&lt, &final) && !final);
                cuts(&lt, kind ? "flush failure" : "write failure", 0);
                CHECK(call("0:/KEEP.TXT") == -EIO);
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
        CHECK(n >= (kind ? 5 : 4) && n <= 30);
    }

    // The long name, crossing a root sector: order, cuts, final state.
    fimg_ledger_reset();
    CHECK(call(LONG_PATH) == 0);
    char order[64];
    pattern(order, sizeof(order));
    printf("long name: writes %s\n", order);
    CHECK(strncmp(order, "D|D|1|2|", 64) == 0);
    cuts(&lt, "long name in the root", 1);
    view = fimg_view_live();
    int final;
    CHECK(invariant(&lt, &final) && final);
    struct target gone;
    CHECK(!find(0, LONG_ALIAS, &gone));
    CHECK(process_open_file_policy(&process, LONG_PATH, RORTHOX_FILE_READ, FILE_OPEN_EXTENDED) == -ENOENT);
    CHECK(call(LONG_PATH) == -ENOENT && call("0:/ALONGF~1.TXT") == -ENOENT);

    // Nested long name (set crossing a sector of d).
    fimg_ledger_reset();
    CHECK(call("0:/d/Nested long name in d.txt") == 0);
    pattern(order, sizeof(order));
    CHECK(strncmp(order, "D|D|1|2|", 64) == 0);
    cuts(&nt, "long name in d", 1);

    // An empty file: one directory write, no FAT write.
    fimg_ledger_reset();
    CHECK(call("0:/empty.txt") == 0);
    pattern(order, sizeof(order));
    printf("empty file: writes %s\n", order);
    CHECK(strncmp(order, "D|", 64) == 0);

    // Through the root cache (legacy 13 lookup) and by alias.
    CHECK(call("0:/ROOT.TXT") == 0 && process_open_file(&process, "0:/ROOT.TXT", RORTHOX_FILE_READ) < 0);
    CHECK(call("0:/SECOND~1.TXT") == 0);
    CHECK(process_open_file_policy(&process, "0:/Second long name.txt", RORTHOX_FILE_READ, FILE_OPEN_EXTENDED) == -ENOENT);
    CHECK(call("d/NESTED.TXT") == 0 && call("/BUSY.TXT") == 0);

    // The name is free again.
    fd = process_open_file_policy(&process, LONG_PATH, RORTHOX_FILE_WRITE, FILE_OPEN_EXTENDED);
    CHECK(fd == 1 && file_write(process_file_descriptor(&process, fd), "again", 5) == 5 && process_close_file(&process, fd) == 0);
    CHECK(kalloc_live() == live && kalloc_bad_frees() == 0);
    view = fimg_view_live();
    CHECK(fimg_export(view, argv[2]) == 0);
    for (int c = 2; c < 8000; c++) if (fat(0, c) != fat(1, c)) { CHECK(!"FAT copies differ"); break; }

    printf("unlink host check: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
