/*
 * Rename/move backend host check: the real VFS entry file_rename (file.c, pparser.c), fat16.c and vfat.c
 * on the image disk model (fat-image.c), with the handle table (task/process.c) for open handles.
 * argv[1] = before.img from rename-image.py make; argv[2] = file for the final image export.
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
#include "../../../include/rorthox/file.h"

static struct task current;
static struct process process;
static int checks, failures;

#define CHECK(x) do { checks++; if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); failures++; } } while (0)

struct task *task_current(void) { return &current; }
int task_get_stack_item(struct task *task, int index, uint32_t *value) { return -EINVARG; }
int task_copy_path_from_user(struct task *task, struct user_ptr address, char *out, uint32_t max) { return -EINVARG; }

static int call(const char *from, const char *to) { return file_rename(from, to); }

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
static int word_at(long off) { return byte_at(off) | byte_at(off + 1) << 8; }
static int fat(int copy, int c) { return word_at((long)(res_ + copy * spf) * ss + c * 2); }
static long cluster_off(int c) { return data_off + (long)(c - 2) * spc * ss; }
static long slot_of(int first, int i)
{
    if (!first) return i < roots ? root_off + i * 32L : -1;
    int per = spc * ss / 32, c = first, n = 0;
    while (i >= per) { c = fat(0, c); if (c < 2 || c >= 0xFFF8 || ++n > 2048) return -1; i -= per; }
    return cluster_off(c) + i * 32L;
}

// A live short record by its 11 alias bytes in directory <first> (0 = root): its slot, the long-name
// slots right before it, its first cluster. 0 if there is none.
struct rec { long pos; long lfn[20]; int lfns; int first; };
static int find(int first, const char *alias, struct rec *r)
{
    int run = 0;
    long lfn[20];
    for (int i = 0; i < 65536; i++)
    {
        long o = slot_of(first, i);
        if (o < 0) return 0;
        int b0 = byte_at(o), attr = byte_at(o + 11);
        if (!b0) return 0;
        if (b0 == 0xE5) { run = 0; continue; }
        if ((attr & 0x3F) == 0x0F) { if (run < 20) lfn[run] = o; run++; continue; }
        int match = !(attr & 0x08);
        for (int k = 0; k < 11; k++) if (byte_at(o + k) != (unsigned char)alias[k]) match = 0;
        if (match)
        {
            r->pos = o;
            r->lfns = run;
            memcpy(r->lfn, lfn, sizeof(lfn));
            r->first = word_at(o + 26);
            return 1;
        }
        run = 0;
    }
    return 0;
}

// The order of writes: D = directory or data sector, 1/2 = FAT copy, | = flush, repeats folded.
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

// One move, as seen before it: the source record, its chain in both FATs, `.`/`..` for a directory,
// and the destination alias, directory and long-name count expected after it.
struct move
{
    struct rec src;
    int dir, old_parent, new_parent, chain[8], chain_n, fat_saved[2][8];
    unsigned char dots[64];
    char alias[12];
    int dst_dir, dst_lfns;
};
static void prepare(struct move *m, int src_dir, const char *src_alias, int dst_dir, const char *dst_alias, int dst_lfns)
{
    memset(m, 0, sizeof(*m));
    view = fimg_view_live();
    CHECK(find(src_dir, src_alias, &m->src));
    m->dir = byte_at(m->src.pos + 11) & 0x10;
    m->old_parent = src_dir;
    m->new_parent = dst_dir;
    m->dst_dir = dst_dir;
    m->dst_lfns = dst_lfns;
    memcpy(m->alias, dst_alias, 11);
    for (int c = m->src.first; c >= 2 && c < 0xFFF8 && m->chain_n < 8; c = fat(0, c)) m->chain[m->chain_n++] = c;
    for (int i = 0; i < m->chain_n; i++)
        for (int copy = 0; copy < 2; copy++) m->fat_saved[copy][i] = fat(copy, m->chain[i]);
    if (m->dir)
        for (int k = 0; k < 64; k++) m->dots[k] = byte_at(cluster_off(m->src.first) + k);
}

// The rename invariant on a view: never two live names for the chain; a dead source long-name record
// means a dead source short record; a live destination means the source is fully unpublished, its long
// names are all there and a moved directory's `..` names the new parent; a changed `..` means the source
// is fully unpublished; no slot becomes 0x00; the chain and the rest of `.`/`..` never change.
static const char *why;
static int invariant(const struct move *m, int *final)
{
    struct rec d;
    int src_live = byte_at(m->src.pos) != 0xE5, lfn_dead = 0, zero = byte_at(m->src.pos) == 0;
    for (int i = 0; i < m->src.lfns; i++)
    {
        if (byte_at(m->src.lfn[i]) == 0xE5) lfn_dead++;
        if (byte_at(m->src.lfn[i]) == 0) zero = 1;
    }
    int dst_live = find(m->dst_dir, m->alias, &d) && d.pos != m->src.pos;
    int moved = m->dir && m->old_parent != m->new_parent;
    long dd = m->dir ? cluster_off(m->src.first) + 32 : 0;
    int link = m->dir ? word_at(dd + 26) : 0;
    *final = dst_live && !src_live && lfn_dead == m->src.lfns && (!moved || link == m->new_parent);
    if (zero) { why = "0x00 in a source slot"; return 0; }
    if (dst_live && src_live) { why = "two live names"; return 0; }
    if (lfn_dead && src_live) { why = "long names dead before the short record"; return 0; }
    if (dst_live && (lfn_dead != m->src.lfns || d.lfns != m->dst_lfns || d.first != m->src.first))
    { why = "destination live too early or incomplete"; return 0; }
    if (dst_live && moved && link != m->new_parent) { why = "destination live with the old `..`"; return 0; }
    if (m->dir && link != m->old_parent && (link != m->new_parent || src_live || lfn_dead != m->src.lfns))
    { why = "`..` changed too early or wrongly"; return 0; }
    for (int i = 0; i < m->chain_n; i++)
        for (int copy = 0; copy < 2; copy++)
            if (fat(copy, m->chain[i]) != m->fat_saved[copy][i]) { why = "chain changed"; return 0; }
    if (m->dir)
        for (int k = 0; k < 64; k++)
            if (k != 58 && k != 59 && byte_at(cluster_off(m->src.first) + k) != m->dots[k]) { why = "dot bytes changed"; return 0; }
    return 1;
}

static void mount(void)
{
    CHECK(fimg_mount() == 0);
    memset(&process, 0, sizeof(process));
    current.process = &process;
}

// Crash cuts of the ledger since the reset: every position, every subset of the pending writes.
static void cuts(const struct move *m, const char *what, int need_final)
{
    int states = 0, bad = 0, finals = 0;
    const char *first_why = 0;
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
            if (!invariant(m, &final)) { bad++; if (!first_why) first_why = why; }
            finals += final;
        }
    }
    checks++;
    if (bad || (need_final && !finals))
    {
        printf("FAIL %s: %d of %d crash states break the rename order (%d final; %s)\n", what, bad, states, finals,
               first_why ? first_why : "no final state");
        failures++;
    }
    else printf("%s: %d crash states, all keep the order\n", what, states);
}

// Run a rename on an image changed by <craft> (in a child process, with an alarm): expect <want>,
// no write, no flush, no leak.
static void crafted(const char *what, void (*craft)(unsigned char *b), const char *from, const char *to, int want)
{
    fflush(0);
    pid_t pid = fork();
    if (pid == 0)
    {
        alarm(20);
        int before = failures;
        if (craft) craft(fimg_durable());
        mount();
        int live = kalloc_live();
        fimg_reset_counts();
        int r = call(from, to);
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

static int d_c, inner_c, deep_c, full_c, long_dir_c;
static struct rec long_file;
static void put(unsigned char *b, long o, const char *name, int attr, int cluster)
{
    memset(b + o, 0, 32);
    memcpy(b + o, name, 11);
    b[o + 11] = attr;
    b[o + 26] = cluster & 0xFF;
    b[o + 27] = cluster >> 8;
}
static long free_slot(unsigned char *b, int first, int skip)
{
    view = fimg_view_durable();
    for (int i = 0; i < 65536; i++)
    {
        long o = slot_of(first, i);
        if (o < 0) return -1;
        if ((b[o] == 0 || b[o] == 0xE5) && skip-- <= 0) return o;
    }
    return -1;
}
// Every free root slot gets a live empty file: the root has no room left.
static void root_full(unsigned char *b)
{
    for (int i = 0; i < roots; i++)
    {
        long o = root_off + i * 32L;
        if (b[o] == 0 || b[o] == 0xE5)
        {
            char name[12];
            snprintf(name, sizeof(name), "FILL%04dTXT", i);
            put(b, o, name, 0x20, 0);
        }
    }
}
// An active orphan long-name record right before d's 0x00 tail.
static void orphan_in_d(unsigned char *b)
{
    long o = free_slot(b, d_c, 0);
    memset(b + o, 0xFF, 32);
    b[o] = 0x41; b[o + 11] = 0x0F; b[o + 12] = 0; b[o + 13] = 0x5A; b[o + 26] = b[o + 27] = 0;
}
static void bad_checksum(unsigned char *b) { b[long_file.lfn[0] + 13] ^= 1; }
static void inner_dotdot_self(unsigned char *b) { b[cluster_off(inner_c) + 58] = inner_c & 0xFF; b[cluster_off(inner_c) + 59] = inner_c >> 8; }
static void inner_dotdot_deep(unsigned char *b) { b[cluster_off(inner_c) + 58] = deep_c & 0xFF; b[cluster_off(inner_c) + 59] = deep_c >> 8; }
static void inner_dot_wrong(unsigned char *b) { b[cluster_off(inner_c) + 26] ^= 1; }
static void inner_dotdot_file(unsigned char *b) { b[cluster_off(inner_c) + 32 + 11] = 0x20; }
// deep/UP is a directory record pointing back at d: a loop through subdirectory records.
static void up_loop(unsigned char *b) { put(b, free_slot(b, deep_c, 0), "UP         ", 0x10, d_c); }

static const char *LONG_FILE = "0:/A file with a long name.txt";
static const char *LONG_DIR = "0:/A directory with a long name";
static const char *export_path;

int main(int argc, char **argv)
{
    if (argc != 3) { printf("usage: host-rename <before.img> <export>\n"); return 2; }
    fimg_open(argv[1]);
    export_path = argv[2];
    geometry();
    mount();
    int live = kalloc_live();
    view = fimg_view_durable();
    struct rec r, keep, d, inner, deep, full, ldir, rodir, ro;
    CHECK(find(0, "KEEP    TXT", &keep) && find(0, "AFILEW~1TXT", &long_file) && long_file.lfns == 3);
    CHECK(find(0, "D          ", &d) && find(d.first, "INNER      ", &inner) && find(inner.first, "DEEP       ", &deep));
    CHECK(find(0, "FULL       ", &full) && find(0, "ADIREC~1   ", &ldir) && ldir.lfns == 3);
    CHECK(find(0, "RODIR      ", &rodir) && find(0, "RO      TXT", &ro));
    d_c = d.first; inner_c = inner.first; deep_c = deep.first; full_c = full.first; long_dir_c = ldir.first;

    // D10: both paths' syntax first, before any disk read; then the lookups.
    fimg_reset_counts();
    const char *syntax[] = { "0:/", "0://KEEP.TXT", "0:/d/.", "0:/d/..", "0:/.", "0:/KEEP.TXT/", "KEEP.TXT", "",
                             "0:/bad?", "1:/KEEP.TXT", "0:/a\x01" };
    for (unsigned i = 0; i < sizeof(syntax) / sizeof(syntax[0]); i++)
    {
        CHECK(call(syntax[i], "0:/NEW.TXT") == -EINVARG);
        CHECK(call("0:/KEEP.TXT", syntax[i]) == -EINVARG);
        CHECK(call("0:/missing", syntax[i]) == -EINVARG);
    }
    CHECK(fimg_counts.reads == 0 && fimg_counts.writes == 0 && kalloc_live() == live);
    char path[300];
    memcpy(path, "0:/nodir/", 9);
    memset(path + 9, 'a', 250);
    path[259] = 0;
    CHECK(call("0:/KEEP.TXT", path) == -ENOENT && call(path, "0:/NEW.TXT") == -ENOENT);   // 259: valid
    path[259] = 'a'; path[260] = 0;
    CHECK(call("0:/KEEP.TXT", path) == -EINVARG && call(path, "0:/KEEP.TXT") == -EINVARG); // 260: too long
    CHECK(fimg_counts.writes == 0);

    // Refusals: nothing written, nothing left allocated.
    fimg_reset_counts();
    CHECK(call("0:/missing", "0:/NEW.TXT") == -ENOENT && call("0:/nodir/x", "0:/NEW.TXT") == -ENOENT);
    CHECK(call("0:/RORTHOX", "0:/NEW.TXT") == -ENOENT && call("0:/rorthox", "0:/d/NEW") == -ENOENT);
    CHECK(call("0:/KEEP.TXT", "0:/nodir/NEW.TXT") == -ENOENT && call("0:/KEEP.TXT", "0:/SHORT.TXT/x") == -EIO);
    // Existing destinations, by short name, long name, alias and any case; file onto directory and back.
    CHECK(call("0:/KEEP.TXT", "0:/SHORT.TXT") == -EISTKN && call("0:/KEEP.TXT", "0:/short.txt") == -EISTKN);
    CHECK(call("0:/KEEP.TXT", "0:/a FILE with a long NAME.TXT") == -EISTKN && call("0:/KEEP.TXT", "0:/afilew~1.txt") == -EISTKN);
    CHECK(call("0:/KEEP.TXT", "0:/d") == -EISTKN && call("0:/d", "0:/KEEP.TXT") == -EISTKN);
    CHECK(call("0:/d/inner", "0:/D") == -EISTKN && call("0:/d/NESTED.TXT", "0:/d/INNER") == -EISTKN);
    // D5: the label's name as a destination exists; as a source it is not found.
    CHECK(call("0:/KEEP.TXT", "0:/RORTHOX") == -EISTKN && call("0:/d", "0:/rorthox") == -EISTKN);
    // Ancestry by cluster identity: the directory itself, case and alias variants, deeper levels.
    CHECK(call("0:/d", "0:/d/x") == -EINVARG && call("0:/d", "0:/D/INNER/x") == -EINVARG);
    CHECK(call("0:/d", "0:/d/inner/deep/x") == -EINVARG && call("0:/d/inner", "0:/D/Inner/DEEP/x") == -EINVARG);
    CHECK(call(LONG_DIR, "0:/ADIREC~1/x") == -EINVARG && call(LONG_DIR, "0:/a directory WITH a long name/x") == -EINVARG);
    CHECK(call("0:/ADIREC~1", "0:/A directory with a long name/x") == -EINVARG);
    // Read-only: the object, its parent, the destination parent.
    CHECK(call("0:/RO.TXT", "0:/NEW.TXT") == -ERDONLY && call("0:/rodir", "0:/NEW") == -ERDONLY);
    CHECK(call("0:/rodir/R.TXT", "0:/NEW.TXT") == -ERDONLY && call("0:/KEEP.TXT", "0:/rodir/NEW.TXT") == -ERDONLY);
    CHECK(call("0:/KEEP.TXT", "0:/RODIR/A long name in rodir.txt") == -ERDONLY);
    // Busy: a process handle on the file, a kernel handle on a directory.
    int h = process_open_file(&process, "0:/KEEP.TXT", RORTHOX_FILE_READ);
    CHECK(h == 1 && call("0:/KEEP.TXT", "0:/NEW.TXT") == -EISTKN && call("0:/keep.txt", "0:/d/NEW.TXT") == -EISTKN);
    CHECK(process_close_file(&process, h) == 0);
    int kfd = fopen_status("0:/d", "r");
    CHECK(kfd > 0 && call("0:/d", "0:/NEW") == -EISTKN && call("0:/D", "0:/full/NEW") == -EISTKN && fclose(kfd) == 0);
    CHECK(fimg_counts.writes == 0 && fimg_counts.flushes == 0 && kalloc_live() == live);

    // Both names on one record: 0, nothing written, spelling unchanged.
    view = fimg_view_live();
    unsigned char saved[32];
    for (int k = 0; k < 32; k++) saved[k] = byte_at(long_file.pos + k);
    CHECK(call("0:/KEEP.TXT", "0:/keep.txt") == 0 && call("0:/d", "0:/D") == 0 && call("0:/d/inner", "0:/D/INNER") == 0);
    CHECK(call(LONG_FILE, "0:/AFILEW~1.TXT") == 0 && call("0:/afilew~1.txt", "0:/A FILE WITH A LONG NAME.TXT") == 0);
    CHECK(call("0:/RO.TXT", "0:/ro.txt") == 0);
    view = fimg_view_live();
    for (int k = 0; k < 32; k++) CHECK(byte_at(long_file.pos + k) == saved[k]);
    CHECK(fimg_counts.writes == 0 && fimg_counts.flushes == 0 && kalloc_live() == live);

    // Crafted images: never written; loops end with an error.
    crafted("the root has no free slot", root_full, "0:/d/NESTED.TXT", "0:/NEW.TXT", -ENOSPC);
    crafted("the root has no free slot (same parent)", root_full, "0:/KEEP.TXT", "0:/NEW.TXT", -ENOSPC);
    crafted("an orphan long-name record before d's free slots", orphan_in_d, "0:/KEEP.TXT", "0:/d/NEW.TXT", -EIO);
    crafted("a bad checksum in the source's long names", bad_checksum, LONG_FILE, "0:/AFILEW~1.TXT", -ENOENT);
    crafted("a bad checksum in the source's long names (move)", bad_checksum, "0:/AFILEW~1.TXT", "0:/NEW.TXT", -EIO);
    crafted("`..` of the source points at itself", inner_dotdot_self, "0:/d/inner", "0:/NEW", -EIO);
    crafted("`..` of the source points at its child", inner_dotdot_deep, "0:/d/inner", "0:/NEW", -EIO);
    crafted("`.` of the source points elsewhere", inner_dot_wrong, "0:/d/inner", "0:/NEW", -EIO);
    crafted("`..` of the source is not a directory", inner_dotdot_file, "0:/d/inner", "0:/d/NEW", -EIO);
    crafted("a record loop: d into itself through deep/UP", up_loop, "0:/d", "0:/d/inner/deep/up/x", -EINVARG);
    crafted("a record loop: moving the loop record", up_loop, "0:/d/inner/deep/up", "0:/NEW", -EIO);
    crafted("a record loop: inner below itself", up_loop, "0:/d/inner", "0:/d/inner/deep/up/inner/x", -EINVARG);
    {
        // Through the loop as deep as a 259-byte path goes: ends at an existing name.
        char lp[300];
        int n = snprintf(lp, sizeof(lp), "0:/d");
        while (n + 22 < 250) n += snprintf(lp + n, sizeof(lp) - n, "/inner/deep/up");
        snprintf(lp + n, sizeof(lp) - n, "/NESTED.TXT");
        crafted("a record loop as deep as a path goes", up_loop, "0:/KEEP.TXT", lp, -EISTKN);
        crafted("a record loop as deep as a path goes (directory)", up_loop, "0:/full", lp, -EISTKN);
    }

    // Every allocation on the way fails in turn: -ENOMEM, nothing written, nothing left; then it works.
    int status;
    pid_t pid;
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
                int r = call(LONG_DIR, "0:/full/Moved with a long name");
                int hit = kalloc_failed();
                kalloc_fail_at(0);
                if (!hit) { CHECK(r == 0); fflush(0); _exit(failures != before ? 1 : 100); }
                CHECK(r == -ENOMEM && fimg_counts.writes == 0 && kalloc_live() == live);
                CHECK(call(LONG_DIR, "0:/full/Moved with a long name") == 0);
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
        CHECK(last >= 3 && n <= 40);
        printf("allocations on the rename path: %d\n", last);
    }

    // Write and flush failures, each in turn: a long-named directory moved into full/ (growth, `..`)
    // and a long name renamed to a short one in the root. -EIO, mutation disabled, and the durable
    // media and every crash cut keep the order.
    for (int which = 0; which < 2; which++)
    {
        const char *from = which ? LONG_FILE : LONG_DIR;
        const char *to = which ? "0:/SHORTER.TXT" : "0:/full/Moved with a long name";
        struct move m;
        if (which) prepare(&m, 0, "AFILEW~1TXT", 0, "SHORTER TXT", 0);
        else prepare(&m, 0, "ADIREC~1   ", full_c, "MOVEDW~1   ", 2);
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
                    int r = call(from, to);
                    if (r == 0) { fflush(0); _exit(100); }
                    int final;
                    view = fimg_view_durable();
                    CHECK(r == -EIO && invariant(&m, &final) && !final);
                    cuts(&m, kind ? "flush failure" : "write failure", 0);
                    // Two stop states for fsck.fat: the new long names written with the old name still live
                    // (7th flush fails), and the old name gone with the new short entry not written (10th).
                    if (!which && kind && (n == 7 || n == 10))
                    {
                        char out[512];
                        snprintf(out, sizeof(out), "%s.%s", export_path, n == 7 ? "staged" : "lost");
                        CHECK(fimg_export(fimg_view_durable(), out) == 0);
                    }
                    CHECK(call("0:/d/NESTED.TXT", "0:/d/N2.TXT") == -EIO && call("0:/SHORT.TXT", "0:/S2.TXT") == -EIO);
                    CHECK(kalloc_live() == live);
                    fflush(0); _exit(failures != before ? 1 : 0);
                }
                waitpid(pid, &status, 0);
                checks++;
                if (WIFEXITED(status) && WEXITSTATUS(status) == 100) break;
                if (!WIFEXITED(status) || WEXITSTATUS(status))
                {
                    printf("FAIL %s %s %d: status %d\n", from, kind ? "flush" : "write", n, status);
                    failures++;
                }
            }
            printf("%s: %s failures injected: %d\n", from, kind ? "flush" : "write", n - 1);
            CHECK(n == (which ? (kind ? 5 : 7) : (kind ? 11 : 18)));
        }
    }

    // The successful moves, in the order rename-image.py check expects; orders and crash cuts.
    char order[64];
    int final;
    struct move m;

    prepare(&m, 0, "AFILEW~1TXT", 0, "SHORTER TXT", 0);
    fimg_ledger_reset();
    CHECK(call(LONG_FILE, "0:/SHORTER.TXT") == 0);
    pattern(order, sizeof(order));
    printf("long to short in the root: writes %s\n", order);
    CHECK(strncmp(order, "D|D|D|D|", 64) == 0);
    cuts(&m, "long to short in the root", 1);
    view = fimg_view_live();
    CHECK(invariant(&m, &final) && final);

    prepare(&m, 0, "SHORT   TXT", d_c, "ASHORT~1TXT", 3);
    fimg_ledger_reset();
    CHECK(call("0:/SHORT.TXT", "0:/d/A short file that got a long name.txt") == 0);
    pattern(order, sizeof(order));
    printf("short to long into d: writes %s\n", order);
    CHECK(strncmp(order, "D|D|D|", 64) == 0);
    cuts(&m, "short to long into d", 1);

    prepare(&m, 0, "ADIREC~1   ", inner_c, "MOVEDD~1   ", 1);
    fimg_ledger_reset();
    CHECK(call(LONG_DIR, "0:/d/inner/Moved dir") == 0);
    pattern(order, sizeof(order));
    printf("long-named directory into d/inner: writes %s\n", order);
    CHECK(strncmp(order, "D|D|D|D|D|", 64) == 0);
    cuts(&m, "long-named directory into d/inner", 1);
    view = fimg_view_live();
    CHECK(invariant(&m, &final) && final);

    prepare(&m, inner_c, "DEEP       ", 0, "DEEP       ", 1);
    fimg_ledger_reset();
    CHECK(call("0:/d/inner/deep", "0:/deep") == 0);
    pattern(order, sizeof(order));
    printf("d/inner/deep to the root: writes %s\n", order);
    CHECK(strncmp(order, "D|D|D|D|", 64) == 0);
    cuts(&m, "directory to the root", 1);

    prepare(&m, 0, "KEEP    TXT", full_c, "KEPTWI~1TXT", 2);
    fimg_ledger_reset();
    CHECK(call("0:/KEEP.TXT", "0:/full/Kept with a long name.txt") == 0);
    pattern(order, sizeof(order));
    printf("file into full/ (growth): writes %s\n", order);
    CHECK(strncmp(order, "D|1|2|1|2|D|D|D|", 64) == 0);
    cuts(&m, "file into full/ (growth)", 1);

    // A directory with an open file inside moves; the handle keeps writing to the right record.
    h = process_open_file(&process, "0:/open/OPEN.TXT", RORTHOX_FILE_APPEND);
    CHECK(h == 1);
    prepare(&m, 0, "OPEN       ", d_c, "MOVED      ", 1);
    CHECK(call("0:/open", "0:/d/moved") == 0);
    CHECK(file_write(process_file_descriptor(&process, h), "+more", 5) == 5 && process_close_file(&process, h) == 0);
    view = fimg_view_live();
    CHECK(invariant(&m, &final) && final);
    h = process_open_file(&process, "0:/d/moved/OPEN.TXT", RORTHOX_FILE_READ);
    char buf[16] = {0};
    CHECK(h == 1 && file_read(process_file_descriptor(&process, h), buf, sizeof(buf)) == 9 && memcmp(buf, "open+more", 9) == 0);
    CHECK(process_close_file(&process, h) == 0);
    CHECK(call("0:/open/OPEN.TXT", "0:/x") == -ENOENT);

    // Same parent, a directory gets a long name: `..` stays, the moved child inside keeps its `..`.
    view = fimg_view_live();
    CHECK(find(d_c, "INNER      ", &r));
    prepare(&m, d_c, "INNER      ", d_c, "INNERR~1   ", 1);
    CHECK(call("0:/d/inner", "0:/d/Inner renamed") == 0);
    view = fimg_view_live();
    CHECK(invariant(&m, &final) && final && word_at(cluster_off(inner_c) + 58) == d_c);
    CHECK(word_at(cluster_off(long_dir_c) + 58) == inner_c);
    CHECK(call("0:/SHORTER.TXT", "0:/shorter.txt") == 0);
    CHECK(call("0:/d/inner", "0:/x") == -ENOENT && call("0:/D/INNERR~1/MOVEDD~1/IN.TXT", "0:/d/Inner renamed/Moved dir/in.txt") == 0);

    CHECK(kalloc_live() == live && kalloc_bad_frees() == 0);
    view = fimg_view_live();
    CHECK(fimg_export(view, argv[2]) == 0);
    for (int c = 2; c < total_clusters + 2; c++) if (fat(0, c) != fat(1, c)) { CHECK(!"FAT copies differ"); break; }

    printf("rename host check: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
