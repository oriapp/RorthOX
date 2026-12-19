/*
 * Syscall 21 (rename) host check: the real handler (isr80h/fs.c), handle table (task/process.c),
 * VFS (file.c, pparser.c), fat16.c and vfat.c on the image disk model. Only the copy of the paths
 * is a stand-in: each copy must ask for exactly 260 bytes, the old path comes from argument 0 and is
 * copied first, the new path from argument 1 and is copied second. A failing
 * copy leaves a valid name in the buffer, like a copy that stopped half way: a handler that ignored
 * its result would rename to that name.
 * argv[1] = before.img from scripts/tests/lib/rename-call-image.py make; argv[2] = file for the final image export.
 * Slot positions come from raw reads of the image here, not from the kernel.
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

#define OLD_ADDRESS 0x1000
#define NEW_ADDRESS 0x2000

static struct task current;
static struct process process;
static const char *input[2];
static int fail_copy = -1, copies, copy_order[4], checks, failures;

#define CHECK(x) do { checks++; if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); failures++; } } while (0)

struct task *task_current(void) { return &current; }
int task_copy_path_from_user(struct task *task, struct user_ptr user, char *out, uint32_t max)
{
    uint32_t address = user.addr;
    CHECK(task == &current && (address == OLD_ADDRESS || address == NEW_ADDRESS) && max == 260);
    int which = address == NEW_ADDRESS;
    if (copies < 4) copy_order[copies] = which;
    copies++;
    if (strlen(input[which]) >= max) return -EINVARG;
    strncpy(out, input[which], max);
    if (which == fail_copy) { strncpy(out, "0:/Fresh name.txt", max); return -EINVARG; }
    return 0;
}
static int call(const char *from, const char *to)
{
    input[0] = from;
    input[1] = to;
    copies = 0;
    return (int)HOST_SYSCALL(rename, OLD_ADDRESS, NEW_ADDRESS);
}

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
    if (!first) return i < roots ? root_off + i * 32L : -1;
    int per = spc * ss / 32, c = first, n = 0;
    while (i >= per) { c = fat(0, c); if (c < 2 || c >= 0xFFF8 || ++n > 2048) return -1; i -= per; }
    return data_off + (long)(c - 2) * spc * ss + i * 32L;
}
// A live short record by its 11 alias bytes in directory <first> (0 = root): its slot, the number
// of long-name records right before it and its first cluster; 0 if there is none.
struct rec { long pos; int lfns; int first; };
static int find(int first, const char *alias, struct rec *r)
{
    int run = 0;
    for (int i = 0; i < 65536; i++)
    {
        long o = slot_of(first, i);
        if (o < 0) return 0;
        int b0 = byte_at(o), attr = byte_at(o + 11);
        if (!b0) return 0;
        if (b0 == 0xE5) { run = 0; continue; }
        if ((attr & 0x3F) == 0x0F) { run++; continue; }
        int match = !(attr & 0x08);
        for (int k = 0; k < 11; k++) if (byte_at(o + k) != (unsigned char)alias[k]) match = 0;
        if (match)
        {
            r->pos = o;
            r->lfns = run;
            r->first = byte_at(o + 26) | byte_at(o + 27) << 8;
            return 1;
        }
        run = 0;
    }
    return 0;
}
static int live(int first, const char *alias)
{
    struct rec r;
    return find(first, alias, &r);
}

static unsigned char snap[24 << 20];   // the image as it was (the check refuses a larger one)
static int unchanged(void)
{
    view = fimg_view_live();
    for (long s = 0; s < fimg_sectors(); s++)
        if (memcmp(view[s], snap + s * 512, 512)) return 0;
    return 1;
}
static void remember(void)
{
    view = fimg_view_live();
    for (long s = 0; s < fimg_sectors(); s++) memcpy(snap + s * 512, view[s], 512);
}

int main(int argc, char **argv)
{
    if (argc != 3) { printf("usage: host-rename <before.img> <export>\n"); return 2; }
    fimg_open(argv[1]);
    geometry();
    CHECK(fimg_mount() == 0);
    memset(&process, 0, sizeof(process));
    current.process = &process;
    strcpy(process.cwd, "0:/");
    int heap = kalloc_live();
    if (fimg_sectors() * 512L > (long)sizeof(snap)) { printf("image too large\n"); return 2; }
    remember();
    struct rec r;
    view = fimg_view_live();
    CHECK(live(0, "KEEP    TXT") && live(0, "SHORT   TXT") && find(0, "AFILEW~1TXT", &r) && r.lfns >= 2);
    int d = find(0, "D          ", &r) ? r.first : 0;
    int inner = d && find(d, "INNER      ", &r) ? r.first : 0;
    CHECK(d > 0 && inner > 0 && live(d, "NESTED  TXT") && live(0, "OPEN       "));
    // Exactly two root slots are free: a name with a short record and two long-name records doesn't fit.
    int free_root = 0;
    for (int i = 0; i < roots; i++) if (byte_at(root_off + i * 32) == 0) free_root++;
    CHECK(free_root == 2);

    // The new path is copied only after the old one was, and a failing copy of either stops before
    // anything is looked up. The stale name left in the new path's buffer must not be used.
    fimg_reset_counts();
    fail_copy = 0;
    CHECK(call("0:/KEEP.TXT", "0:/K2.TXT") == -EINVARG && copies == 1 && copy_order[0] == 0);
    fail_copy = 1;
    CHECK(call("0:/KEEP.TXT", "0:/K2.TXT") == -EINVARG && copies == 2 && copy_order[0] == 0 && copy_order[1] == 1);
    CHECK(call("0:/missing.txt", "0:/K2.TXT") == -EINVARG && copies == 2);
    CHECK(call("0:/SHORT.TXT", "0:/KEEP.TXT") == -EINVARG && copies == 2);   // not -EISTKN: the copy failed first
    fail_copy = -1;
    CHECK(fimg_counts.reads == 0 && fimg_counts.writes == 0 && fimg_counts.flushes == 0);
    CHECK(unchanged() && kalloc_live() == heap && !live(0, "FRESHN~1TXT"));

    // The path syntax of either path, before any disk access.
    fimg_reset_counts();
    const char *syntax[] = {"0:/", "0://x", "0:/d/..", "1:/x", "0:/x//", "0:/a\x01", "", "..", "0:/d/../.."};
    for (unsigned i = 0; i < sizeof(syntax) / sizeof(syntax[0]); i++)
    {
        CHECK(call(syntax[i], "0:/x.txt") == -EINVARG);
        CHECK(call("0:/KEEP.TXT", syntax[i]) == -EINVARG);
    }
    CHECK(fimg_counts.reads == 0 && fimg_counts.writes == 0 && fimg_counts.flushes == 0);
    char path[300];
    memcpy(path, "0:/d/", 5);
    memset(path + 5, 'a', 254);
    path[259] = 0;
    CHECK(call(path, "0:/x.txt") == -ENOENT);                       // 259 characters: valid syntax, no such file
    memcpy(path, "0:/nodir/", 9);
    memset(path + 9, 'b', 250);
    path[259] = 0;
    CHECK(call("0:/KEEP.TXT", path) == -ENOENT);                    // the same for the new path
    path[259] = 'b'; path[260] = 0;
    CHECK(call(path, "0:/x.txt") == -EINVARG && copies == 1);       // 260: refused by the copy
    CHECK(call("0:/KEEP.TXT", path) == -EINVARG && copies == 2);

    // Refusals write nothing and leave nothing allocated.
    fimg_reset_counts();
    CHECK(call("0:/missing.txt", "0:/x.txt") == -ENOENT && call("0:/nodir/x.txt", "0:/x.txt") == -ENOENT);
    CHECK(call("0:/KEEP.TXT", "0:/nodir/x.txt") == -ENOENT && call("0:/ROOT.TXT/x", "0:/x.txt") == -ENOENT);
    CHECK(call("0:/KEEP.TXT", "0:/RO.TXT/x") == -ENOTDIR);
    // Dots, a trailing slash and relative names resolve first. A slash on either name needs the old name to be a directory.
    CHECK(call("0:/nodir/.", "0:/x.txt") == -ENOENT && call("nodir/x", "x.txt") == -ENOENT && call("0:/nodir/", "0:/x/") == -ENOENT);
    CHECK(call("0:/KEEP.TXT/", "0:/x.txt") == -ENOTDIR && call("KEEP.TXT/", "x") == -ENOTDIR);
    CHECK(call("0:/KEEP.TXT", "0:/x/") == -ENOTDIR && call("KEEP.TXT", "x/") == -ENOTDIR && call("0:/KEEP.TXT/", "0:/x/") == -ENOTDIR);
    CHECK(call("0:/KEEP.TXT", "0:/KEEP.TXT/y") == -ENOTDIR);
    CHECK(call("0:/d/.", "0:/KEEP.TXT") == -EISTKN);
    // The volume label is no source and no destination (-EISTKN: its alias is taken).
    CHECK(call("0:/RORTHOX", "0:/x.txt") == -ENOENT && call("0:/rorthox", "0:/x.txt") == -ENOENT);
    CHECK(call("0:/KEEP.TXT", "0:/RORTHOX") == -EISTKN && call("0:/KEEP.TXT", "0:/rorthox") == -EISTKN);
    // An existing name is never replaced: short, other case, long, alias; file and directory.
    CHECK(call("0:/KEEP.TXT", "0:/SHORT.TXT") == -EISTKN && call("0:/KEEP.TXT", "0:/short.txt") == -EISTKN);
    CHECK(call("0:/KEEP.TXT", "0:/a FILE with a long NAME.txt") == -EISTKN && call("0:/KEEP.TXT", "0:/AFILEW~1.TXT") == -EISTKN);
    CHECK(call("0:/KEEP.TXT", "0:/d") == -EISTKN && call("0:/SHORT.TXT", "0:/d/NESTED.TXT") == -EISTKN);
    CHECK(call("0:/d/NESTED.TXT", "0:/KEEP.TXT") == -EISTKN && call("0:/open", "0:/d") == -EISTKN);
    // Read-only objects, as source, in a read-only directory and into one.
    CHECK(call("0:/RO.TXT", "0:/RO2.TXT") == -ERDONLY && call("0:/rodir/R.TXT", "0:/R.TXT") == -ERDONLY);
    CHECK(call("0:/KEEP.TXT", "0:/rodir/K.TXT") == -ERDONLY && call("0:/rodir", "0:/d/rodir") == -ERDONLY);
    // A directory into itself or below, by clusters (case and alias don't matter).
    CHECK(call("0:/d", "0:/d/x") == -EINVARG && call("0:/d", "0:/D/INNER/x") == -EINVARG);
    CHECK(call("0:/d/inner", "0:/d/inner/deep/x") == -EINVARG);
    // Open files and directories holding one: rename is refused by either name.
    int fd = process_open_file(&process, "0:/KEEP.TXT", RORTHOX_FILE_READ);
    CHECK(fd == 1 && call("0:/KEEP.TXT", "0:/K2.TXT") == -EISTKN && call("0:/keep.txt", "0:/K2.TXT") == -EISTKN);
    CHECK(process_close_file(&process, fd) == 0);
    fd = process_open_file(&process, "0:/open/OPEN.TXT", RORTHOX_FILE_READ);
    CHECK(fd == 1 && call("0:/open/OPEN.TXT", "0:/open/O2.TXT") == -EISTKN);
    CHECK(process_close_file(&process, fd) == 0);
    // No room: the source stays exactly as it was (nothing is written before the destination is settled).
    CHECK(call("0:/SHORT.TXT", "0:/A short file with a long name.txt") == -ENOSPC);
    CHECK(call("0:/d", "0:/A directory moved to the root.txt") == -ENOSPC);
    CHECK(fimg_counts.writes == 0 && fimg_counts.flushes == 0 && kalloc_live() == heap);
    CHECK(unchanged());
    // The same record is 0 and writes nothing.
    CHECK(call("0:/KEEP.TXT", "0:/KEEP.TXT") == 0 && call("0:/d", "0:/d") == 0);
    CHECK(fimg_counts.writes == 0 && fimg_counts.flushes == 0 && unchanged());

    // Every allocation on the way fails in turn: the error comes back, nothing stays allocated, and
    // the call works afterwards (on the same image: each case is a fork).
    {
        int n, last = 0, status;
        for (n = 1; n <= 60; n++)
        {
            fflush(0);
            pid_t pid = fork();
            if (pid == 0)
            {
                int before = failures;
                fimg_reset_counts();
                kalloc_fail_at(kalloc_calls() + n);
                int r2 = call("0:/SHORT.TXT", "0:/d/Moved by allocation test.txt");
                int hit = kalloc_failed();
                kalloc_fail_at(0);
                if (!hit) { CHECK(r2 == 0); fflush(0); _exit(failures != before ? 1 : 100); }
                CHECK(r2 == -ENOMEM && kalloc_live() == heap);
                CHECK(call("0:/SHORT.TXT", "0:/d/Moved by allocation test.txt") == 0 && kalloc_live() == heap);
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
        CHECK(last >= 2 && n <= 60);
        printf("allocations on the rename path: %d\n", last);
    }

    // Moves through the handler: old path first, new path second, the old slots gone, the new alias
    // live, the names free again afterwards. Each lookup is on the live view.
    fimg_reset_counts();
    CHECK(call("0:/KEEP.TXT", "0:/K2.TXT") == 0 && copies == 2 && copy_order[0] == 0 && copy_order[1] == 1);
    view = fimg_view_live();
    CHECK(live(0, "K2      TXT") && !live(0, "KEEP    TXT"));
    CHECK(call("0:/K2.TXT", "0:/KEEP.TXT") == 0);
    view = fimg_view_live();
    CHECK(live(0, "KEEP    TXT") && !live(0, "K2      TXT"));
    CHECK(call("0:/A file with a long name.txt", "d/inner/SHORTER.TXT") == 0);
    view = fimg_view_live();
    CHECK(!live(0, "AFILEW~1TXT") && live(inner, "SHORTER TXT"));
    CHECK(call("0:/SHORT.TXT", "0:/d/A short file with a long name.txt") == 0);
    view = fimg_view_live();
    CHECK(!live(0, "SHORT   TXT") && find(d, "ASHORT~1TXT", &r) && r.lfns == 3);
    CHECK(call("open/", "d/moved/") == 0);
    view = fimg_view_live();
    CHECK(!live(0, "OPEN       ") && live(d, "MOVED      "));
    CHECK(call("0:/KEEP.TXT", "0:/short.txt") == 0 && call("0:/SHORT.TXT", "0:/keep.txt") == 0);   // a name freed by a move is free
    CHECK(call("0:/A file with a long name.txt", "0:/x.txt") == -ENOENT && call("0:/open", "0:/x.txt") == -ENOENT);
    CHECK(kalloc_live() == heap && kalloc_bad_frees() == 0 && kalloc_poison_errors() == 0);
    view = fimg_view_live();
    CHECK(fimg_export(view, argv[2]) == 0);
    for (int c = 2; c < 8000; c++) if (fat(0, c) != fat(1, c)) { CHECK(!"FAT copies differ"); break; }

    printf("rename host check: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
