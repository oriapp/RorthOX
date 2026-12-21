/*
 * Seeded random file operations on the real VFS and FAT code (file.c, pparser.c, fat16.c, vfat.c,
 * streamer.c) on the image disk model (fat-image.c), checked against a model of the namespace that
 * shares no file-system code with the kernel (it uses the kernel's string and memory helpers for byte
 * comparisons and copies): a table of nodes with names, short aliases and contents.
 *
 *   fat-random <image> <initial.txt> <seed> <ops> <final.txt> <export.img> <geometry>
 *
 * geometry: "grow" (a volume with 512-byte or 2 KiB clusters: directories grow, the root never does)
 * or "legacy" (the untouched old layout: 64 root entries, 64 KiB clusters, no growth).
 * <initial.txt> lists what the image holds before the run, made with mtools by the script: one
 * line per object, tab separated, parents first: "D<TAB>/path<TAB>ALIAS<TAB>ro|rw" and
 * "F<TAB>/path<TAB>size<TAB>fnv64<TAB>ALIAS<TAB>ro|rw". <final.txt> gets the same listing of the model
 * after the run, which the script compares with what mtools sees in <export.img>.
 *
 * Every operation is a record in a ledger (kind, policy, paths, sizes, seeds): create or truncate,
 * append, read back, open a handle and write/read/seek/close it, unlink, mkdir, rmdir, rename and
 * move (files and directories, long and short names, alias spellings, case-only changes, into
 * itself), directory listing, and the same file operations through the old open policy (syscall 13)
 * and the extended one (syscall 25). The model says what each call returns, byte for byte; a
 * listing of every directory and a read of every file are compared with the model every 64
 * operations and at the end. The first difference stops the run: the ledger up to it is reduced
 * (delta debugging, each candidate replayed in a child process on a fresh image and a fresh model)
 * to a short sequence that still differs, and printed.
 *
 * The model is deliberately small and separate from the kernel's file-system code (only the string and
 * memory helpers are shared; mtools, which shares nothing, confirms its names, aliases and bytes at the
 * end of every run): names match case-insensitively by long name or
 * by short alias; an alias is the uppercase 8.3 name when the name is one, else six or fewer characters,
 * "~N" with the smallest N that no sibling alias or name spells, and the first three characters of the
 * extension; a rename that changes nothing but the spelling of the same record is 0; a read-only
 * directory takes no new, removed or renamed entries; a directory never
 * moves into its own subtree; open files can't be unlinked or renamed; a directory with children isn't
 * removed; the old open policy refuses names it doesn't know (not 8.3, 108 characters or more) and can't
 * grow a full directory. What the model can't know (the slot a record sits in) it never predicts: such
 * a call is not made (the old create is only made where a free slot is certain or the directory is
 * known to be full). Between the random operations the file has fixed scenarios: a directory filled to
 * its last slot, directories of long names grown over several clusters and drained from the front, a
 * reader that outlives a truncation and the reuse of its clusters, long names that need tails.
 */
#include "host.h"
#include "kalloc.h"
#include "fat-image.h"
#include "fs/file.h"
#include "fs/pparser.h"
#include "disk/disk.h"
#include "kernel.h"
#include "include/kernel/err.h"
#include "status.h"
#include "memory/memory.h"
#include "string/string.h"
#include "rorthox/file.h"

long write(int fd, const void *buf, unsigned long count);
long time(long *t);
int __snprintf_chk(char *, unsigned long, int, unsigned long, const char *, ...);
#define SP(buf, ...) __snprintf_chk(buf, sizeof(buf), 1, sizeof(buf), __VA_ARGS__)
#define FLAGS_WRITE_CREATE_TRUNC 0x241

#define MAXN 640          // nodes in the model
#define MAXDATA 12288     // bytes per file
#define MAXOPS 6000
#define NAMEMAX 256
#define PATHMAX 280
#define HANDLES 4
#define E_FD 1000         // expected: a handle number
#define E_NEG -1000       // expected: any error (the kernel's code is not pinned)
#define E_SKIP -1001      // the operation is not applicable to this state: nothing runs

// ---------------------------------------------------------------- random numbers and bytes
static unsigned long long rng_state = 88172645463325252ULL;
static unsigned rnd(unsigned n)
{
    rng_state ^= rng_state << 13; rng_state ^= rng_state >> 7; rng_state ^= rng_state << 17;
    return (unsigned)((rng_state >> 11) % n);
}
static int chance(int percent) { return rnd(100) < (unsigned)percent; }
static void fill(unsigned char *out, unsigned n, unsigned seed)
{
    unsigned x = seed * 2654435761u + 12345u;
    for (unsigned i = 0; i < n; i++) { x = x * 1103515245u + 12345u; out[i] = (unsigned char)(x >> 16); }
}
static unsigned long long fnv(const unsigned char *p, unsigned n, unsigned long long h)
{
    for (unsigned i = 0; i < n; i++) { h ^= p[i]; h *= 1099511628211ULL; }
    return h;
}
#define FNV0 14695981039346656037ULL

// ---------------------------------------------------------------- strings
static int up(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
static int low(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int seq(const char *a, const char *b) { return !strncmp(a, b, 4096) && strlen(a) == strlen(b); }
static int seqi(const char *a, const char *b)
{
    for (; *a && *b; a++, b++) if (up(*a) != up(*b)) return 0;
    return *a == *b;
}
static void scopy(char *d, const char *s, int max) { int i = 0; for (; s[i] && i < max - 1; i++) d[i] = s[i]; d[i] = 0; }
static void scat(char *d, const char *s, int max) { int n = strlen(d); scopy(d + n, s, max - n); }
static void uppercase(char *s) { for (; *s; s++) *s = up(*s); }

// ---------------------------------------------------------------- the model
struct node
{
    int used, parent, isdir, ro, opaque, nolfn, noholes, lfns, grown;   // directories: never had a long-name child, never had a record removed
    char name[NAMEMAX], alias[13];
    unsigned size;
    unsigned long long hash;        // opaque nodes only (contents unknown to the model)
    unsigned char data[MAXDATA];
};
static struct node nodes[MAXN];
struct handle { int fd, node, mode; unsigned pos; };
static struct handle handles[HANDLES];
static int root_entries, cluster_slots, root_cap, legacy_geometry;
static char initial[1 << 16];   // the initial listing, kept for every replay

struct counters
{
    int create, truncate, append, read, hwrite, hread, hseek, two_handles, unlink, mkdir, rmdir,
        rename_file, move_file, rename_dir, move_dir, long_names, alias_tails, grown,
        refusals, ro_dir, busy, existing, same_record, legacy_ok, legacy_refused, legacy_full, checks, lists, long_paths, remounts, foreign_checks,
        scn_full, scn_cursor, scn_busy, scn_drained, scn_skipped; // fixed scenarios that ran to their end, and those that could not start
};
static struct counters cov;
static int counting = 1;
#define COUNT(f) do { if (counting) cov.f++; } while (0)

// A read-only directory refuses new entries and takes entries out or renames them only with -ERDONLY (the root has no bit).
static int parent_ro(int dir)
{
    return dir > 0 && nodes[dir].ro;
}

// short alias basis, written from the VFAT rules
struct basis { int direct, lfn, length, ext_length; char base[8], ext[3]; };
static int basis_of(const char *name, struct basis *b)
{
    memset(b, 0, sizeof(*b));
    int len = strlen(name), dot = len, seen = 0, dots = 0;
    for (int i = 0; i < len; i++)
    {
        if (name[i] == '.') { dots++; if (seen) dot = i; }
        else if (name[i] != ' ') seen = 1;
    }
    b->direct = dot >= 1 && dot <= 8 && (dot == len || len - dot - 1 <= 3) && dots == (dot != len);
    for (int i = 0; i < len; i++)
    {
        int c = (unsigned char)name[i], u = up(c);
        if (c != u) b->lfn = 1;
        int mapped = c == '+' || c == ',' || c == ';' || c == '=' || c == '[' || c == ']';
        if (c == ' ' || mapped) b->direct = 0;
        if (c == ' ' || c == '.') continue;
        if (mapped) u = '_';
        if (i < dot && b->length < 8) b->base[b->length++] = u;
        else if (i > dot && b->ext_length < 3) b->ext[b->ext_length++] = u;
    }
    if (!b->length) return -EINVARG;
    b->lfn |= !b->direct;
    return 0;
}
static void spell(const struct basis *b, int tail, char *out)
{
    char digits[8];
    int n = 0, count = b->length, k = 0;
    for (int v = tail; v; v /= 10) digits[n++] = '0' + v % 10;
    if (tail && count > 7 - n) count = 7 - n;
    for (int i = 0; i < count; i++) out[k++] = b->base[i];
    if (tail) { out[k++] = '~'; while (n) out[k++] = digits[--n]; }
    if (b->ext_length) { out[k++] = '.'; for (int i = 0; i < b->ext_length; i++) out[k++] = b->ext[i]; }
    out[k] = 0;
}

static int m_find(int dir, const char *name)
{
    for (int i = 1; i < MAXN; i++)
        if (nodes[i].used && nodes[i].parent == dir && (seqi(nodes[i].name, name) || seqi(nodes[i].alias, name)))
            return i;
    return -1;
}
static int m_slots(int dir)   // directory slots in use: '.' and '..' then one record plus its long-name records per child
{
    int n = dir ? 2 : 1;      // the root holds the volume label instead
    for (int i = 1; i < MAXN; i++)
        if (nodes[i].used && nodes[i].parent == dir) n += 1 + nodes[i].lfns;
    return n;
}
static int m_children(int dir)
{
    int n = 0;
    for (int i = 1; i < MAXN; i++) if (nodes[i].used && nodes[i].parent == dir) n++;
    return n;
}

// The alias a new <name> would get in <dir>: -EEXIST for a direct name that is taken, else 0.
static int m_alias(int dir, const char *name, char *alias, int *lfn_slots)
{
    struct basis b;
    if (basis_of(name, &b) < 0) return -EINVARG;
    *lfn_slots = b.lfn ? (strlen(name) + 12) / 13 : 0;
    if (b.direct)
    {
        spell(&b, 0, alias);
        for (int i = 1; i < MAXN; i++)
            if (nodes[i].used && nodes[i].parent == dir && (seqi(nodes[i].alias, alias) || seqi(nodes[i].name, alias)))
                return -EEXIST;
        return 0;
    }
    for (int tail = 1; tail < 1000000; tail++)
    {
        spell(&b, tail, alias);
        int taken = 0;
        for (int i = 1; i < MAXN && !taken; i++)
            taken = nodes[i].used && nodes[i].parent == dir && (seqi(nodes[i].alias, alias) || seqi(nodes[i].name, alias));
        if (!taken) return 0;
    }
    return -ENOSPC;
}

static void m_reset(void)
{
    memset(nodes, 0, sizeof(nodes));
    memset(handles, 0, sizeof(handles));
    nodes[0].used = 1; nodes[0].isdir = 1; nodes[0].parent = -1; nodes[0].nolfn = nodes[0].noholes = 1;
}
static int m_new(int parent, const char *name, int isdir)
{
    int slot = -1;
    for (int i = 1; i < MAXN; i++) if (!nodes[i].used) { slot = i; break; }
    if (slot < 0) return -1;
    char alias[13];
    int lfns;
    if (m_alias(parent, name, alias, &lfns) < 0) return -1;
    memset(&nodes[slot], 0, sizeof(struct node));
    nodes[slot].used = 1; nodes[slot].parent = parent; nodes[slot].isdir = isdir;
    nodes[slot].lfns = lfns; nodes[slot].nolfn = nodes[slot].noholes = 1;
    scopy(nodes[slot].name, name, NAMEMAX); scopy(nodes[slot].alias, alias, 13);
    if (lfns) nodes[parent].nolfn = 0;
    if (lfns > 1) COUNT(long_names);
    if (strlen(alias) > 4 && strchr(alias, '~')) { const char *t = strchr(alias, '~'); if (t[1] != '1') COUNT(alias_tails); }
    int per = parent ? cluster_slots : 1 << 30;
    if (parent && !nodes[parent].grown && m_slots(parent) > per) { nodes[parent].grown = 1; COUNT(grown); }
    return slot;
}
static void m_drop(int n)
{
    nodes[nodes[n].parent].noholes = 0;
    nodes[n].used = 0;
}
static int m_busy(int node)
{
    for (int h = 0; h < HANDLES; h++) if (handles[h].fd && handles[h].node == node) return 1;
    return 0;
}

// Splits <path> ("0:/a/b/c") into the directory of its last name and that name. The components before the
// last one must exist and be directories (-ENOENT, -EIO for a file); entering <avoid> is -EINVARG.
static int m_parent(const char *path, int *dir, const char **last, int avoid)
{
    static char comp[PATHMAX];
    const char *p = path + 3;
    int cur = 0;
    for (;;)
    {
        const char *slash = strchr(p, '/');
        if (!slash) { *dir = cur; *last = p; return 0; }
        int n = slash - p;
        scopy(comp, p, n + 1 > PATHMAX ? PATHMAX : n + 1);
        int f = m_find(cur, comp);
        if (f < 0) return -ENOENT;
        if (!nodes[f].isdir) return -EIO;
        if (avoid > 0 && f == avoid) return -EINVARG;
        cur = f;
        p = slash + 1;
    }
}
static int m_lookup(const char *path, int *node, int *dir, const char **last)
{
    int res = m_parent(path, dir, last, 0);
    if (res < 0) return res;
    *node = m_find(*dir, *last);
    return *node < 0 ? -ENOENT : 0;
}

// The legacy syntax: every component an 8.3 name of characters the old checks allow.
static int legacy_valid(const char *path)
{
    if (strncmp(path, "0:/", 3) || strlen(path) >= 108) return 0;
    const char *p = path + 3;
    do {
        int base = 0, ext = 0, dot = 0;
        while (*p && *p != '/')
        {
            unsigned char c = *p++;
            if (c == '.') { if (dot || !base) return 0; dot = 1; continue; }
            if (c <= 0x20 || c >= 0x7F || strchr("\"*+,:;<=>?[\\]|", c)) return 0;
            if ((!dot && ++base > 8) || (dot && ++ext > 3)) return 0;
        }
        if (!base || (dot && !ext)) return 0;
        if (!*p) return 1;
        p++;
    } while (*p);
    return 0;
}

// ---------------------------------------------------------------- the ledger
enum { OP_CREATE, OP_APPEND, OP_READ, OP_HOPEN, OP_HWRITE, OP_HREAD, OP_HSEEK, OP_HCLOSE, OP_UNLINK,
       OP_MKDIR, OP_RMDIR, OP_RENAME, OP_LIST, OP_CHECK, OP_REMOUNT };
static const char *const op_names[] = { "create", "append", "read", "hopen", "hwrite", "hread", "hseek", "hclose",
    "unlink", "mkdir", "rmdir", "rename", "list", "check", "remount" };
struct op { int kind, policy, mode, slot, whence, off; unsigned size, seed; char a[PATHMAX], b[PATHMAX]; };
static struct op ledger[MAXOPS];
static int ledger_n;
static char why[1024];
static int why_expected, why_got;

static void describe(const struct op *o, char *out, int max)
{
    char t[PATHMAX * 2 + 200];
    SP(t, "%s policy=%d mode=%d slot=%d whence=%d off=%d size=%u seed=%u a=\"%s\" b=\"%s\"", op_names[o->kind],
       o->policy, o->mode, o->slot, o->whence, o->off, o->size, o->seed, o->a, o->b);
    scopy(out, t, max);
}

static unsigned char iobuf[MAXDATA + 64];
static unsigned char want[MAXDATA + 64];

#define FAIL(...) do { SP(why, __VA_ARGS__); return 1; } while (0)

static int status_matches(int expected, int got)
{
    if (expected == E_FD) return got > 0;
    if (expected == E_NEG) return got < 0;
    return expected == got;
}

// What opening <path> must give, without changing the model: a status, E_FD, E_NEG or E_SKIP. Sets *node to the
// existing file, or -1 and *dir/*last to a file that would be created.
static int m_open(const char *path, int mode, int policy, int *node, int *dir, const char **last)
{
    *node = -1;
    if (policy == FILE_OPEN_LEGACY && mode != FILE_MODE_READ && !legacy_valid(path)) return -EINVARG;
    int res = m_parent(path, dir, last, 0);
    if (res < 0) return res;
    int f = m_find(*dir, *last);
    if (f >= 0)
    {
        if (nodes[f].isdir)
            return -EISDIR;
        if (mode != FILE_MODE_READ && nodes[f].ro) return -ERDONLY;
        *node = f;
        return E_FD;
    }
    if (mode == FILE_MODE_READ) return -ENOENT;
    if (parent_ro(*dir))
        return -ERDONLY; // before the name is looked at, in both policies
    static char upper_name[NAMEMAX];
    if (policy == FILE_OPEN_LEGACY)   // the old create stores its name in capitals
    {
        scopy(upper_name, *last, NAMEMAX);
        uppercase(upper_name);
        *last = upper_name;
    }
    char alias[13];
    int lfns;
    res = m_alias(*dir, *last, alias, &lfns);
    if (res < 0) return res;
    int used = m_slots(*dir);
    if (*dir == 0 && used + 1 + lfns > root_entries) return policy == FILE_OPEN_LEGACY ? E_NEG : -ENOSPC;   // no room, and the root never grows
    if (*dir == 0 && used + 1 + lfns > root_cap) return E_SKIP;
    if (policy == FILE_OPEN_LEGACY)
    {   // the old create takes a deleted short slot or the end of the directory, but not a slot after long-name records
        int cap = *dir ? cluster_slots : root_entries;
        if (!nodes[*dir].nolfn) return E_SKIP;
        if (used < cap) return E_FD;
        if (*dir && nodes[*dir].noholes && used % cluster_slots == 0) return E_NEG;   // full: the old code cannot grow it
        return E_SKIP;
    }
    return E_FD;
}


// Writes <n> bytes of seed data at the handle's position with chunks of the seed's choosing.
static int do_write(int fd, int mode, unsigned *pos, struct node *nd, unsigned n, unsigned seed)
{
    fill(want, n, seed);
    unsigned done = 0, k = seed;
    while (done < n)
    {
        k = k * 1664525u + 1013904223u;
        unsigned chunk = 1 + (k >> 16) % 700;
        if (chunk > n - done) chunk = n - done;
        unsigned start = mode == FILE_MODE_APPEND ? nd->size : *pos;
        int got = file_write(fd, want + done, chunk);
        if (start > nd->size) { if (got != -EINVARG) FAIL("write past the end: expected -EINVARG, got %d", got); return 0; }
        if (got != (int)chunk) FAIL("write of %u bytes at %u returned %d", chunk, start, got);
        memcpy(nd->data + start, want + done, chunk);
        if (start + chunk > nd->size) nd->size = start + chunk;
        *pos = start + chunk;
        done += chunk;
    }
    return 0;
}

static int do_read(int fd, unsigned *pos, struct node *nd, unsigned n, int exact_all)
{
    unsigned done = 0;
    do {
        unsigned chunk = n - done > 509 ? 509 : n - done;
        int got = file_read(fd, iobuf, chunk);
        unsigned expect = *pos >= nd->size ? 0 : nd->size - *pos;
        if (expect > chunk) expect = chunk;
        if (got != (int)expect) FAIL("read of %u bytes at %u returned %d, expected %u (size %u)", chunk, *pos, got, expect, nd->size);
        if (!nd->opaque && memcmp(iobuf, nd->data + *pos, got)) FAIL("read at %u returned other bytes", *pos);
        *pos += got;
        done += got;
        if (!got) break;
    } while (exact_all && done < n);
    return 0;
}

static int count_handles_on(int node)
{
    int n = 0;
    for (int h = 0; h < HANDLES; h++) if (handles[h].fd && handles[h].node == node) n++;
    return n;
}

static int slot_free(int s) { return !handles[s].fd; }

// Compare one directory's listing with the model.
static int list_dir(int dir)
{
    char path[PATHMAX] = "0:/";
    int chain[64], depth = 0;
    for (int n = dir; n > 0 && depth < 64; n = nodes[n].parent) chain[depth++] = n;
    for (int i = depth - 1; i >= 0; i--)
    {
        scat(path, nodes[chain[i]].name, PATHMAX);
        if (i) scat(path, "/", PATHMAX);
    }
    if (strlen(path) >= 260) return 0;   // too long for any path the file calls accept: out of reach
    struct path_root *root = pathparser_parse_extended(path, 1);
    if (IS_ERR(root)) FAIL("listing %s: path refused %d", path, PTR_ERR(root));
    static struct rorthox_dirent ent;
    static char seen[MAXN];
    memset(seen, 0, sizeof(seen));
    uint32_t cursor = 0;
    int entries = 0;
    for (;;)
    {
        int next = file_readdir(root, cursor, &ent);
        if (next < 0) { pathparser_free_extended(root); FAIL("listing %s: readdir returned %d", path, next); }
        if (!next) break;
        cursor = next;
        entries++;
        if (ent.attributes & 0x08) continue;                       // the volume label
        if (seq(ent.name, ".") || seq(ent.name, "..")) continue;
        int f = -1;
        for (int i = 1; i < MAXN; i++)
            if (nodes[i].used && nodes[i].parent == dir && seq(nodes[i].name, ent.name)) f = i;
        if (f < 0) { pathparser_free_extended(root); FAIL("listing %s: unexpected entry \"%s\" (alias %s)", path, ent.name, ent.short_name); }
        if (seen[f]) { pathparser_free_extended(root); FAIL("listing %s: \"%s\" listed twice", path, ent.name); }
        seen[f] = 1;
        if (!seq(nodes[f].alias, ent.short_name)) { pathparser_free_extended(root); FAIL("listing %s: \"%s\" has alias %s, expected %s", path, ent.name, ent.short_name, nodes[f].alias); }
        if (!!(ent.attributes & 0x10) != nodes[f].isdir || (!nodes[f].isdir && ent.filesize != nodes[f].size) ||
            !!(ent.attributes & 0x01) != nodes[f].ro)
        { pathparser_free_extended(root); FAIL("listing %s: \"%s\" has attributes %x size %u, expected dir %d ro %d size %u", path, ent.name, ent.attributes, ent.filesize, nodes[f].isdir, nodes[f].ro, nodes[f].size); }
    }
    pathparser_free_extended(root);
    for (int i = 1; i < MAXN; i++)
        if (nodes[i].used && nodes[i].parent == dir && !seen[i]) FAIL("listing %s: \"%s\" is missing", path, nodes[i].name);
    COUNT(lists);
    return 0;
}

static void node_path(int n, char *out, int style)
{
    int chain[64], depth = 0;
    for (; n > 0 && depth < 64; n = nodes[n].parent) chain[depth++] = n;
    scopy(out, "0:/", PATHMAX);
    for (int i = depth - 1; i >= 0; i--)
    {
        int c = chain[i];
        const char *name = nodes[c].name;
        int how = style == 2 ? (int)rnd(4) : style;       // 0 name, 1 alias, 3 alias in lower case
        char t[NAMEMAX];
        if (how == 1 || how == 3) { scopy(t, nodes[c].alias, NAMEMAX); if (how == 3) for (char *s = t; *s; s++) *s = low(*s); name = t; }
        else if (how == 2) { scopy(t, nodes[c].name, NAMEMAX); for (char *s = t; *s; s++) *s = up(*s); name = t; }
        scat(out, name, PATHMAX);
        if (i) scat(out, "/", PATHMAX);
    }
}

// Read every file and list every directory.
static int verify_all(int allow_legacy)
{
    COUNT(checks);
    for (int d = 0; d < MAXN; d++) if (nodes[d].used && nodes[d].isdir) { if (list_dir(d)) return 1; }
    for (int f = 1; f < MAXN; f++)
    {
        if (!nodes[f].used || nodes[f].isdir) continue;
        char path[PATHMAX];
        int legacy = allow_legacy && (f % 3 == 0);
        node_path(f, path, legacy ? 1 : 0);
        if (legacy && !legacy_valid(path)) { legacy = 0; node_path(f, path, 0); }
        if (strlen(path) >= 260) continue;
        int fd = file_open_policy(path, FILE_MODE_READ, legacy ? FILE_OPEN_LEGACY : FILE_OPEN_EXTENDED);
        if (fd <= 0) FAIL("verify: opening %s (policy %d) returned %d", path, legacy, fd);
        unsigned pos = 0;
        unsigned long long h = FNV0;
        while (pos < nodes[f].size)
        {
            int got = file_read(fd, iobuf, 1000);
            if (got <= 0) { fclose(fd); FAIL("verify: reading %s at %u returned %d (size %u)", path, pos, got, nodes[f].size); }
            if (!nodes[f].opaque && memcmp(iobuf, nodes[f].data + pos, got)) { fclose(fd); FAIL("verify: %s differs at %u", path, pos); }
            h = fnv(iobuf, got, h);
            pos += got;
        }
        int end = file_read(fd, iobuf, 10);
        fclose(fd);
        if (end != 0) FAIL("verify: %s reads %d bytes past its size %u", path, end, nodes[f].size);
        if (nodes[f].opaque && h != nodes[f].hash) FAIL("verify: %s has other bytes than the image had", path);
    }
    return 0;
}

// ---------------------------------------------------------------- executing one operation
static int exec_op(const struct op *o)
{
    int node, dir, res;
    const char *last;
    if (o->kind <= OP_RENAME && o->kind != OP_HWRITE && o->kind != OP_HREAD && o->kind != OP_HSEEK &&
        o->kind != OP_HCLOSE && (strlen(o->a) >= 260 || (o->kind == OP_RENAME && strlen(o->b) >= 260)))
    {   // a path of 260 characters or more is refused before anything is looked up
        int got;
        if (o->kind == OP_HOPEN && !slot_free(o->slot)) return 0;
        if (o->kind == OP_UNLINK) got = file_unlink(o->a);
        else if (o->kind == OP_MKDIR) got = file_mkdir(o->a);
        else if (o->kind == OP_RMDIR) got = file_rmdir(o->a);
        else if (o->kind == OP_RENAME) got = file_rename(o->a, o->b);
        else got = file_open_policy(o->a, o->kind == OP_CREATE ? FILE_MODE_WRITE : o->kind == OP_APPEND ? FILE_MODE_APPEND :
                                    o->kind == OP_READ ? FILE_MODE_READ : o->mode, o->policy);
        if (got != -EINVARG) FAIL("a path of %d characters returned %d, expected %d", (int)strlen(o->a), got, -EINVARG);
        COUNT(long_paths);
        return 0;
    }
    switch (o->kind)
    {
    case OP_CREATE: case OP_APPEND: case OP_READ: case OP_HOPEN:
    {
        int mode = o->kind == OP_CREATE ? FILE_MODE_WRITE : o->kind == OP_APPEND ? FILE_MODE_APPEND :
                   o->kind == OP_READ ? FILE_MODE_READ : o->mode;
        if (o->kind == OP_HOPEN && !slot_free(o->slot)) return 0;
        int expected = m_open(o->a, mode, o->policy, &node, &dir, &last);
        if (expected == E_SKIP) return 0;
        if (expected == E_FD && node < 0 && (mode == FILE_MODE_WRITE || mode == FILE_MODE_APPEND) && o->size > MAXDATA) return 0;
        if (expected == E_FD && node >= 0 && mode == FILE_MODE_APPEND && nodes[node].size + o->size > MAXDATA) return 0;
        int fd = file_open_policy(o->a, mode, o->policy);
        if (!status_matches(expected, fd)) { why_expected = expected; why_got = fd; FAIL("open %s mode %d policy %d returned %d, expected %d", o->a, mode, o->policy, fd, expected); }
        if (expected != E_FD)
        {
            if (expected < 0 && expected != E_NEG) COUNT(refusals);
            if (expected == -ERDONLY && parent_ro(dir) && m_find(dir, last) < 0)
                COUNT(ro_dir); // a new name in a read-only directory
            if (o->policy == FILE_OPEN_LEGACY) { if (expected == -EINVARG) COUNT(legacy_refused); else if (expected == E_NEG) COUNT(legacy_full); }
            return 0;
        }
        if (o->policy == FILE_OPEN_LEGACY) COUNT(legacy_ok);
        if (node < 0)
        {
            node = m_new(dir, last, 0);
            if (node < 0) { fclose(fd); FAIL("model: no room for a new node"); }
            COUNT(create);
        }
        else if (mode == FILE_MODE_WRITE) { nodes[node].size = 0; COUNT(truncate); }
        if (mode == FILE_MODE_APPEND) COUNT(append);
        unsigned pos = mode == FILE_MODE_APPEND ? nodes[node].size : 0;
        if (count_handles_on(node)) COUNT(two_handles);
        if (o->kind == OP_READ)
        {
            COUNT(read);
            if (nodes[node].opaque) { fclose(fd); return 0; }
            int bad = do_read(fd, &pos, &nodes[node], nodes[node].size + 3, 1);
            fclose(fd);
            return bad;
        }
        if (o->kind == OP_HOPEN)
        {
            handles[o->slot].fd = fd; handles[o->slot].node = node; handles[o->slot].mode = mode; handles[o->slot].pos = pos;
            return 0;
        }
        if (o->size && do_write(fd, mode, &pos, &nodes[node], o->size, o->seed)) { fclose(fd); return 1; }
        res = fclose(fd);
        if (res) FAIL("fclose returned %d", res);
        return 0;
    }
    case OP_HWRITE: case OP_HREAD: case OP_HSEEK: case OP_HCLOSE:
    {
        struct handle *h = &handles[o->slot];
        if (!h->fd) return 0;
        struct node *nd = &nodes[h->node];
        if (o->kind == OP_HCLOSE)
        {
            res = fclose(h->fd);
            if (res) FAIL("fclose of handle %d returned %d", o->slot, res);
            h->fd = 0;
            return 0;
        }
        if (o->kind == OP_HSEEK)
        {
            long long base = o->whence == SEEK_SET ? 0 : o->whence == SEEK_CUR ? (long long)h->pos : (long long)nd->size;
            long long target = base + o->off;
            int expected = target < 0 || target > (long long)nd->size ? -EINVARG : (int)target;
            int got = file_seek(h->fd, o->off, o->whence);
            if (got != expected) FAIL("seek(%d, %d) returned %d, expected %d", o->whence, o->off, got, expected);
            if (expected >= 0) { h->pos = expected; COUNT(hseek); }
            return 0;
        }
        if (o->kind == OP_HREAD)
        {
            if (h->mode != FILE_MODE_READ)
            {
                int got = file_read(h->fd, iobuf, 10);
                if (got != -EBADF) FAIL("read through a write handle returned %d, expected %d", got, -EBADF);
                return 0;
            }
            if (nd->opaque) return 0;
            COUNT(hread);
            if (count_handles_on(h->node) > 1) COUNT(two_handles);
            return do_read(h->fd, &h->pos, nd, o->size, 0);
        }
        if (h->mode == FILE_MODE_READ)
        {
            int got = file_write(h->fd, iobuf, 10);
            if (got != -EBADF) FAIL("write through a read handle returned %d, expected %d", got, -EBADF);
            return 0;
        }
        unsigned start = h->mode == FILE_MODE_APPEND ? nd->size : h->pos;
        if (start + o->size > MAXDATA) return 0;
        COUNT(hwrite);
        if (count_handles_on(h->node) > 1) COUNT(two_handles);
        return do_write(h->fd, h->mode, &h->pos, nd, o->size, o->seed);
    }
    case OP_UNLINK:
    {
        int expected;
        res = m_lookup(o->a, &node, &dir, &last);
        if (res < 0) expected = res;
        else if (nodes[node].isdir)
            expected = -EISDIR;
        else if (nodes[node].ro || parent_ro(dir))
            expected = -ERDONLY;
        else if (m_busy(node)) expected = -EISTKN;
        else expected = 0;
        int got = file_unlink(o->a);
        if (got != expected) { why_expected = expected; why_got = got; FAIL("unlink %s returned %d, expected %d", o->a, got, expected); }
        if (expected == 0) { m_drop(node); COUNT(unlink); }
        else
        {
            COUNT(refusals);
            if (expected == -EISTKN)
                COUNT(busy); // an unlink has no target: -EISTKN is an open file
            if (expected == -ERDONLY && !nodes[node].ro)
                COUNT(ro_dir); // only the directory's bit refuses it
        }
        return 0;
    }
    case OP_MKDIR:
    {
        int expected;
        res = m_lookup(o->a, &node, &dir, &last);
        if (res == 0)
            expected = -EEXIST;
        else if (res != -ENOENT) expected = res;
        else
        {
            res = m_parent(o->a, &dir, &last, 0);
            expected = res;
            if (res == 0)
            {
                char alias[13];
                int lfns;
                expected = parent_ro(dir) ? -ERDONLY : m_alias(dir, last, alias, &lfns);
                if (expected == 0 && dir == 0 && (m_slots(0) + 1 + lfns > root_cap)) return 0;
            }
        }
        int got = file_mkdir(o->a);
        if (got != expected) { why_expected = expected; why_got = got; FAIL("mkdir %s returned %d, expected %d", o->a, got, expected); }
        if (expected == 0)
        {
            if (m_new(dir, last, 1) < 0) FAIL("model: no room for a new node");
            COUNT(mkdir);
        }
        else
        {
            COUNT(refusals);
            if (expected == -ERDONLY)
                COUNT(ro_dir);
        }
        return 0;
    }
    case OP_RMDIR:
    {
        int expected;
        res = m_lookup(o->a, &node, &dir, &last);
        if (res < 0) expected = res;
        else if (!nodes[node].isdir)
            expected = -ENOTDIR;
        else if (nodes[node].ro || parent_ro(dir))
            expected = -ERDONLY;
        else if (m_children(node))
            expected = -ENOTEMPTY;
        else expected = 0;
        int got = file_rmdir(o->a);
        if (got != expected) { why_expected = expected; why_got = got; FAIL("rmdir %s returned %d, expected %d", o->a, got, expected); }
        if (expected == 0) { m_drop(node); COUNT(rmdir); }
        else
        {
            COUNT(refusals);
            if (expected == -ERDONLY && !nodes[node].ro)
                COUNT(ro_dir);
        }
        return 0;
    }
    case OP_RENAME:
    {
        int expected, src, sdir, ddir, found = -1, open_file = 0, by_parent = 0;
        const char *slast, *dlast;
        res = m_lookup(o->a, &src, &sdir, &slast);
        if (res < 0) expected = res;
        else
        {
            res = m_parent(o->b, &ddir, &dlast, nodes[src].isdir ? src : 0);
            if (res < 0) expected = res;
            else
            {
                found = m_find(ddir, dlast);
                if (found >= 0)
                    expected = found == src ? 0 : -EEXIST;
                else if (nodes[src].ro || parent_ro(sdir))
                {
                    by_parent = !nodes[src].ro;
                    expected = -ERDONLY;
                }
                else if (m_busy(src))
                {
                    open_file = 1;
                    expected = -EISTKN;
                }
                else if (parent_ro(ddir))
                {
                    by_parent = 1;
                    expected = -ERDONLY;
                }
                else
                {
                    char alias[13];
                    int lfns;
                    expected = m_alias(ddir, dlast, alias, &lfns);
                    if (expected == 0 && ddir == 0 && ddir != sdir && m_slots(0) + 1 + lfns > root_cap) return 0;
                    if (expected == 0 && ddir && m_slots(ddir) > 20000) return 0;
                }
            }
        }
        int got = file_rename(o->a, o->b);
        if (got != expected) { why_expected = expected; why_got = got; FAIL("rename %s -> %s returned %d, expected %d", o->a, o->b, got, expected); }
        if (expected == 0 && found == src) { COUNT(same_record); return 0; }
        if (expected != 0)
        {
            COUNT(refusals);
            if (by_parent)
                COUNT(ro_dir);
            if (open_file) COUNT(busy);                          // refused because the source is open
            else if (expected == -EEXIST)
                COUNT(existing); // refused because the target name is taken
            return 0;
        }
        char alias[13];
        int lfns;
        m_alias(ddir, dlast, alias, &lfns);    // the old record is still live: its alias counts
        if (nodes[src].isdir) { if (ddir != sdir) COUNT(move_dir); else COUNT(rename_dir); }
        else { if (ddir != sdir) COUNT(move_file); else COUNT(rename_file); }
        nodes[sdir].noholes = 0;
        nodes[src].parent = ddir;
        scopy(nodes[src].name, dlast, NAMEMAX);
        scopy(nodes[src].alias, alias, 13);
        nodes[src].lfns = lfns;
        if (lfns) nodes[ddir].nolfn = 0;
        if (lfns > 1) COUNT(long_names);
        if (ddir && !nodes[ddir].grown && m_slots(ddir) > cluster_slots) { nodes[ddir].grown = 1; COUNT(grown); }
        return 0;
    }
    case OP_LIST:
    {
        res = m_lookup(o->a, &node, &dir, &last);
        if (o->a[3] == 0) node = 0;
        else if (res < 0 || !nodes[node].isdir) return 0;
        return list_dir(node);
    }
    case OP_CHECK:
        return verify_all(1);
    case OP_REMOUNT:
        for (int s = 0; s < HANDLES; s++)
            if (handles[s].fd)
            {
                res = fclose(handles[s].fd);
                if (res) FAIL("fclose of handle %d returned %d", s, res);
                handles[s].fd = 0;
            }
        if (fimg_mount() != 0) FAIL("the volume doesn't mount again");
        COUNT(remounts);
        return 0;
    }
    return 0;
}

// ---------------------------------------------------------------- running a ledger on a fresh image
static const char *image_path;

static void load_initial(void)
{
    m_reset();
    char *p = initial;
    while (*p)
    {
        char *eol = strchr(p, '\n');
        if (!eol) break;
        *eol = 0;
        char *f[8];
        int n = 0;
        f[n++] = p;
        for (char *q = p; *q && n < 8; q++) if (*q == '\t') { *q = 0; f[n++] = q + 1; }
        char path[PATHMAX];
        scopy(path, f[1], PATHMAX);
        int dir = 0;
        char *s = path + 1, *slash;
        while ((slash = strchr(s, '/'))) { *slash = 0; dir = m_find(dir, s); s = slash + 1; }
        int was = nodes[dir].nolfn;
        int nd = m_new(dir, s, f[0][0] == 'D');
        int foreign = !seqi(s, f[f[0][0] == 'D' ? 2 : 4]);   // a long name that is not its alias: someone else wrote it
        nodes[nd].lfns = foreign ? (strlen(s) + 12) / 13 : 0;       // mtools uses case bits for the rest: no long-name records
        nodes[dir].nolfn = was && !foreign;
        scopy(nodes[nd].alias, f[f[0][0] == 'D' ? 2 : 4], 13);
        if (f[0][0] == 'F')
        {
            nodes[nd].size = 0;
            for (char *d = f[2]; *d; d++) nodes[nd].size = nodes[nd].size * 10 + (*d - '0');
            nodes[nd].opaque = nodes[nd].size > 0;   // contents unknown to the model (the shipped programs); an empty file is known
            nodes[nd].hash = 0;
            for (char *d = f[3]; *d; d++) nodes[nd].hash = nodes[nd].hash * 16 + (*d <= '9' ? *d - '0' : *d - 'a' + 10);
            nodes[nd].ro = n > 5 && f[5][1] == 'o';
        }
        else
            nodes[nd].ro = n > 3 && f[3][1] == 'o';
        // *eol restored not needed: the initial text is parsed once per run on a copy
        p = eol + 1;
    }
}
static char initial_copy[1 << 16];
static void start_run(void)
{
    fimg_open(image_path);
    if (fimg_mount() != 0) { printf("fat-random: mount failed\n"); exit(2); }
    memcpy(initial, initial_copy, sizeof(initial));
    load_initial();
}

static int run_ledger(const struct op *ops, const unsigned char *keep, int n, int *failed_at)
{
    start_run();
    int saved = counting;
    counting = 0;
    int bad = 0;
    for (int i = 0; i < n && !bad; i++)
    {
        if (keep && !keep[i]) continue;
        bad = exec_op(&ops[i]);
        if (bad) *failed_at = i;
    }
    if (!bad) bad = verify_all(1);
    counting = saved;
    return bad;
}

// Does the ledger subset <keep> still fail? Run in a child process: a crash or a sanitizer report counts.
static int fails_in_child(const unsigned char *keep, int n, int show)
{
    fflush(0);
    pid_t pid = fork();
    if (pid == 0)
    {
        alarm(20);   // a replay that hangs (a loop in a chain) ends by SIGALRM, which counts as failing
        int at = -1;
        int bad = run_ledger(ledger, keep, n, &at);
        if (bad && show) printf("  the sequence ends with this difference: %s\n", why);
        fflush(0);
        _exit(bad ? 1 : 0);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    if (show) printf("  (child status %d)\n", status);
    return !(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

static void minimize_and_print(int n)
{
    static unsigned char keep[MAXOPS];
    memset(keep, 1, sizeof(keep));
    long started = time(0);   // the reduction stops after 25 seconds: a longer sequence is still a valid, shorter one
    int trials = 0, chunk = n / 2 > 0 ? n / 2 : 1;
    while (chunk >= 1 && trials < 250 && time(0) - started < 25)
    {
        int progress = 0;
        for (int start = 0; start < n && trials < 250 && time(0) - started < 25; start += chunk)
        {
            int any = 0;
            for (int i = start; i < start + chunk && i < n; i++) any |= keep[i];
            if (!any) continue;
            static unsigned char trial[MAXOPS];
            memcpy(trial, keep, sizeof(keep));
            for (int i = start; i < start + chunk && i < n; i++) trial[i] = 0;
            trials++;
            if (fails_in_child(trial, n, 0)) { memcpy(keep, trial, sizeof(keep)); progress = 1; }
        }
        if (!progress || chunk == 1) { if (chunk == 1) break; chunk /= 2; }
    }
    int kept = 0;
    for (int i = 0; i < n; i++) kept += keep[i];
    printf("fat-random: minimized failing sequence: %d of %d operations (%d trials)\n", kept, n, trials);
    for (int i = 0, k = 0; i < n; i++)
    {
        if (!keep[i]) continue;
        char text[PATHMAX * 2 + 200];
        describe(&ledger[i], text, sizeof(text));
        printf("  op %d (ledger %d): %s\n", ++k, i, text);
    }
    fails_in_child(keep, n, 1);
}

// ---------------------------------------------------------------- generating operations
static const char *const short_bases[] = { "A", "B", "FILE", "DATA", "LOG", "TMP", "NOTES", "README", "REPORT", "X1", "QUARTER", "ALPHA" };
static const char *const short_exts[] = { ".TXT", ".DAT", ".C", "", ".MD", ".BIN" };
static const char *const mixed[] = { "readme.txt", "Notes.md", "Data1.dat", "Report.Txt", "alpha", "Beta.c", "log2.dat", "Make.file" };
static const char *const long_stems[] = { "Quarterly report", "Annual summary", "meeting notes", "Photo album 2020", "Long file name", "Quarterly review" };
static const char *const long_tails[] = { " draft", " final", " v2", " copy", " one", " two", " 2021" };
static const char *const long_exts[] = { ".txt", ".data", ".text.bak", ".md", "" };
static const char *const special[] = { "a+b;c=d[1].txt", "x,y.dat", "my file.v1.2.txt", "tilde~1.txt", "dots..in.name.txt", "UPPER and lower.TXT" };
static const char *const padding = " with a much longer description that needs several long name records in a row";

static void gen_name(char *out, int dir, int legacy)
{
    char t[NAMEMAX];
    unsigned k = rnd(100);
    if (legacy || k < 30)
    {
        SP(t, "%s%u%s", short_bases[rnd(12)], rnd(40), short_exts[rnd(6)]);
        if (strlen(t) > 8 && !strchr(t, '.')) t[8] = 0;
        char *dot = strchr(t, '.');
        if (dot && dot - t > 8) { scopy(dot - (dot - t - 8), dot, 5); }
        uppercase(t);
        struct basis b;
        if (basis_of(t, &b) < 0 || !b.direct) scopy(t, "F1.TXT", NAMEMAX);
    }
    else if (k < 45) scopy(t, mixed[rnd(8)], NAMEMAX);
    else if (k < 78)
    {
        scopy(t, long_stems[rnd(6)], NAMEMAX);
        if (chance(60)) scat(t, long_tails[rnd(7)], NAMEMAX);
        if (chance(50)) { char d[8]; SP(d, " %u", rnd(5)); scat(t, d, NAMEMAX); }
        scat(t, long_exts[rnd(5)], NAMEMAX);
        int sib = -1, seen = 0;   // often the same first characters as a sibling: the aliases need tails
        for (int i = 1; i < MAXN && chance(60); i++)
            if (nodes[i].used && nodes[i].parent == dir && strlen(nodes[i].name) > 9 && !rnd(++seen)) sib = i;
        if (sib > 0)
        {
            scopy(t, nodes[sib].name, NAMEMAX);
            int len = strlen(t);
            if (len > 12) t[len - 5 - (int)rnd(3)] = 'a' + rnd(26);
        }
    }
    else if (k < 86) scopy(t, special[rnd(6)], NAMEMAX);
    else if (k < 92)
    {
        scopy(t, long_stems[rnd(6)], NAMEMAX);
        for (int i = rnd(3) + 1; i > 0; i--) scat(t, padding, NAMEMAX);
        char d[8]; SP(d, " %u.txt", rnd(4)); scat(t, d, NAMEMAX);
    }
    else
    {   // the spelling of an alias a sibling has, or the next one a long name would take
        int pick = -1, seen = 0;
        for (int i = 1; i < MAXN; i++)
            if (nodes[i].used && nodes[i].parent == dir && !nodes[i].opaque && !rnd(++seen)) pick = i;
        if (pick < 0) scopy(t, "SPOOF.TXT", NAMEMAX);
        else
        {
            scopy(t, nodes[pick].alias, NAMEMAX);
            char *tilde = strchr(t, '~');
            if (tilde && chance(60) && tilde[1] >= '1' && tilde[1] < '9' && (tilde[2] == '.' || !tilde[2])) tilde[1]++;
            if (chance(30)) for (char *s = t; *s; s++) *s = low(*s);
        }
    }
    scopy(out, t, NAMEMAX);
}

static int pick_node(int want_dir, int need_writable)   // a random live node: files (0), directories (1) or any (2)
{
    int pick = -1, seen = 0;
    for (int i = 1; i < MAXN; i++)
    {
        if (!nodes[i].used) continue;
        if (want_dir == 0 && nodes[i].isdir) continue;
        if (want_dir == 1 && !nodes[i].isdir) continue;
        if (need_writable && (nodes[i].ro || nodes[i].opaque)) continue;
        if (!rnd(++seen)) pick = i;
    }
    return pick;
}
static int pick_dir_for_new(void)   // directories that are filling up are chosen more often
{
    static int slots[MAXN];
    for (int i = 0; i < MAXN; i++) slots[i] = nodes[i].isdir ? (i ? 2 : 1) : 0;
    for (int i = 1; i < MAXN; i++) if (nodes[i].used) slots[nodes[i].parent] += 1 + nodes[i].lfns;
    int best = -1, most = -1;
    for (int i = 0; i < MAXN; i++)
        if (nodes[i].used && nodes[i].isdir && (i ? rnd(100) < 45 : slots[0] + 6 <= root_cap) && slots[i] > most) { best = i; most = slots[i]; }
    if (best < 0) best = 0;
    if (chance(40)) return best;
    int d = pick_node(1, 0);
    if (d < 0 || chance(15)) d = 0;
    if (d == 0 && slots[0] + 6 > root_cap) d = best;
    return d;
}

static void new_path(char *out, int dir, const char *name)
{
    if (dir) node_path(dir, out, chance(25) ? 1 : 0); else scopy(out, "0:", PATHMAX);
    if (dir) scat(out, "/", PATHMAX); else scat(out, "/", PATHMAX);
    scat(out, name, PATHMAX);
}
static void existing_path(char *out, int n)
{
    int style = rnd(10);
    node_path(n, out, style < 6 ? 0 : style < 8 ? 1 : style < 9 ? 2 : 3);
}

static struct op *add_op(int kind)
{
    struct op *o = &ledger[ledger_n++];
    memset(o, 0, sizeof(*o));
    o->kind = kind;
    o->policy = FILE_OPEN_EXTENDED;
    return o;
}

static void gen_one(void)
{
    static int since_remount;
    if (++since_remount >= 30) { since_remount = 0; add_op(OP_REMOUNT); return; }
    unsigned k = rnd(1000);
    int dir, n;
    char name[NAMEMAX];
    struct op *o;
    if (k < 170)           // create or truncate and write
    {
        int policy_legacy = chance(18);
        if (chance(25) && (n = pick_node(0, 0)) > 0)
        {
            o = add_op(OP_CREATE);
            existing_path(o->a, n);
        }
        else
        {
            dir = pick_dir_for_new();
            gen_name(name, dir, policy_legacy);
            o = add_op(OP_CREATE);
            new_path(o->a, dir, name);
        }
        o->size = chance(60) ? rnd(300) : chance(70) ? rnd(2500) : rnd(6000);
        o->seed = rnd(1 << 30);
        if (policy_legacy && legacy_valid(o->a)) o->policy = FILE_OPEN_LEGACY;
        if (chance(6)) o->policy = FILE_OPEN_LEGACY;   // a name the old syntax may refuse
    }
    else if (k < 270)      // append
    {
        n = pick_node(0, 1);
        if (n < 0) { gen_one(); return; }
        o = add_op(OP_APPEND);
        existing_path(o->a, n);
        o->size = rnd(1200);
        o->seed = rnd(1 << 30);
        if (nodes[n].size + o->size > MAXDATA - 100) o->size = 0;
        if (chance(15)) { node_path(n, o->a, 1); if (legacy_valid(o->a)) o->policy = FILE_OPEN_LEGACY; }
    }
    else if (k < 340)      // read back
    {
        n = pick_node(0, 0);
        if (n < 0) { gen_one(); return; }
        o = add_op(OP_READ);
        existing_path(o->a, n);
        if (chance(25)) { node_path(n, o->a, 1); if (legacy_valid(o->a)) o->policy = FILE_OPEN_LEGACY; }
    }
    else if (k < 420)      // open a handle
    {
        int s = rnd(HANDLES);
        n = pick_node(0, 0);
        if (n < 0 || chance(15))
        {
            dir = pick_dir_for_new();
            gen_name(name, dir, 0);
            o = add_op(OP_HOPEN);
            new_path(o->a, dir, name);
        }
        else
        {
            o = add_op(OP_HOPEN);
            existing_path(o->a, n);
        }
        o->slot = s;
        o->mode = rnd(3);
        if (chance(20) && n > 0) { node_path(n, o->a, 1); if (legacy_valid(o->a)) o->policy = FILE_OPEN_LEGACY; }
    }
    else if (k < 560)      // handle traffic
    {
        int s = rnd(HANDLES);
        for (int i = 0; i < HANDLES && !handles[s].fd; i++) s = (s + 1) % HANDLES;
        unsigned c = rnd(100);
        o = add_op(c < 30 ? OP_HREAD : c < 55 ? OP_HWRITE : c < 80 ? OP_HSEEK : OP_HCLOSE);
        o->slot = s;
        if (o->kind == OP_HREAD) o->size = 1 + rnd(1500);
        if (o->kind == OP_HWRITE) { o->size = 1 + rnd(900); o->seed = rnd(1 << 30); }
        if (o->kind == OP_HSEEK)
        {
            o->whence = rnd(3);
            unsigned size = handles[s].fd ? nodes[handles[s].node].size : 100;
            o->off = o->whence == SEEK_SET ? (int)rnd(size + 2) : o->whence == SEEK_CUR ? (int)rnd(2 * size + 3) - (int)size - 1 : -(int)rnd(size + 2);
            if (chance(10)) o->off = -5;
        }
    }
    else if (k < 625)      // unlink
    {
        n = pick_node(chance(8) ? 1 : 2, 0);
        if (n < 0) { gen_one(); return; }
        o = add_op(OP_UNLINK);
        existing_path(o->a, n);
    }
    else if (k < 685)      // mkdir
    {
        dir = pick_dir_for_new();
        if (chance(85) && m_children(0) > 0)
        {
            int depth = 0;
            for (int d = dir; d > 0; d = nodes[d].parent) depth++;
            if (depth >= 3) dir = 0;
        }
        gen_name(name, dir, 0);
        o = add_op(OP_MKDIR);
        if (chance(7)) { int e = pick_node(2, 0); if (e > 0) { existing_path(o->a, e); return; } }
        new_path(o->a, dir, name);
    }
    else if (k < 735)      // rmdir
    {
        n = pick_node(1, 0);
        if (n < 0) { gen_one(); return; }
        if (chance(12)) n = pick_node(2, 0);
        o = add_op(OP_RMDIR);
        existing_path(o->a, n);
    }
    else if (k < 960)      // rename and move
    {
        n = pick_node(chance(30) ? 1 : 2, 0);
        if (n < 0) { gen_one(); return; }
        o = add_op(OP_RENAME);
        existing_path(o->a, n);
        unsigned c = rnd(100);
        if (c < 30)        // same directory, new name
        {
            gen_name(name, nodes[n].parent, 0);
            new_path(o->b, nodes[n].parent, name);
        }
        else if (c < 70)   // into another directory (maybe itself or a descendant)
        {
            dir = nodes[n].isdir && chance(25) ? pick_node(1, 0) : pick_dir_for_new();
            if (dir < 0) dir = 0;
            if (chance(60)) scopy(name, nodes[n].name, NAMEMAX); else gen_name(name, dir, 0);
            new_path(o->b, dir, name);
        }
        else if (c < 80)   // only the spelling changes
        {
            scopy(name, nodes[n].name, NAMEMAX);
            if (chance(50)) { for (char *s = name; *s; s++) *s = chance(50) ? low(*s) : up(*s); }
            else scopy(name, nodes[n].alias, NAMEMAX);
            new_path(o->b, nodes[n].parent, name);
        }
        else if (c < 90)   // onto an existing name
        {
            int t = pick_node(2, 0);
            if (t > 0) existing_path(o->b, t); else new_path(o->b, 0, "NOWHERE.TXT");
        }
        else               // below a file or a missing directory
        {
            gen_name(name, 0, 0);
            new_path(o->b, 0, "NODIR");
            scat(o->b, "/", PATHMAX); scat(o->b, name, PATHMAX);
        }
    }
    else if (k < 985)      // list a directory
    {
        o = add_op(OP_LIST);
        n = pick_node(1, 0);
        if (n < 0 || chance(20)) scopy(o->a, "0:/", PATHMAX); else existing_path(o->a, n);
    }
    else
    {
        o = add_op(OP_CHECK);
    }
}

// ---------------------------------------------------------------- running the new ledger entries
static int run_from;          // the first ledger entry not run yet
static int failed_at = -1;

// Runs ledger[run_from..ledger_n) on the kernel and the model. 1 at the first difference.
static int run_pending(void)
{
    while (run_from < ledger_n)
    {
        int j = run_from++;
        if (exec_op(&ledger[j]) || (ledger[j].kind != OP_CHECK && j % 64 == 63 && verify_all(1)))
        {
            failed_at = j;
            return 1;
        }
    }
    return 0;
}

// A directory filled with 1-slot names until it is exactly full: the old open policy can't grow it,
// the extended one does. On the legacy layout the root plays this part (it never grows): the extended
// policy refuses to grow it as well.
static int scenario;
static int full_directory(void)
{
    struct op *o;
    char name[NAMEMAX], base[PATHMAX];
    int dir = 0;
    scenario++;
    if (!legacy_geometry)
    {
        SP(base, "0:/FULL%d", scenario);
        o = add_op(OP_MKDIR);
        scopy(o->a, base, PATHMAX);
        if (run_pending()) return 1;
        dir = m_find(0, base + 3);
        if (dir < 0) { COUNT(scn_skipped); return 0; }   // the root had no room for it
    }
    int room = (dir ? cluster_slots : root_entries) - m_slots(dir);
    if (room > 400) room = 400;
    for (int i = 0; i < room && ledger_n < MAXOPS - 8; i++)
    {
        SP(name, "S%d_%d.DAT", scenario, i);
        o = add_op(OP_CREATE);
        if (dir) { node_path(dir, o->a, 1); scat(o->a, "/", PATHMAX); } else scopy(o->a, "0:/", PATHMAX);
        scat(o->a, name, PATHMAX);
        o->size = i % 7 ? 0 : 20;
        o->seed = i;
        o->policy = i % 2 ? FILE_OPEN_LEGACY : FILE_OPEN_EXTENDED;
        if (i % 40 == 39) add_op(OP_REMOUNT);
    }
    if (run_pending()) return 1;
    for (int pass = 0; pass < 2; pass++)   // full: legacy refuses, extended grows (or refuses in the root)
    {
        o = add_op(OP_CREATE);
        if (dir) { node_path(dir, o->a, 1); scat(o->a, "/", PATHMAX); } else scopy(o->a, "0:/", PATHMAX);
        SP(name, "EXTRA%d.TXT", pass);
        scat(o->a, name, PATHMAX);
        o->size = 30;
        o->seed = 99 + pass;
        o->policy = pass ? FILE_OPEN_EXTENDED : FILE_OPEN_LEGACY;
    }
    if (dir)
    {   // the old policy still creates in it (the grown directory has room again)
        o = add_op(OP_CREATE);
        node_path(dir, o->a, 1);
        scat(o->a, "/AFTER.DAT", PATHMAX);
        o->size = 10;
        o->seed = 5;
        o->policy = FILE_OPEN_LEGACY;
    }
    else        // the root is the same size as before: remove the names again so the run can go on
    {
        for (int i = 0; i < room; i++)
        {
            o = add_op(OP_UNLINK);
            SP(name, "0:/S%d_%d.DAT", scenario, i);
            scopy(o->a, name, PATHMAX);
        }
    }
    int bad = run_pending();
    if (!bad) COUNT(scn_full);
    return bad;
}

// A directory of long names grown over more than two clusters, drained from its first cluster so that only
// children in the later clusters are left: rmdir must still see them (a second directory stays as it is).
static int long_directory(int drain)
{
    char name[NAMEMAX], base[PATHMAX];
    struct op *o;
    scenario++;
    SP(base, "0:/LONG%d", scenario);
    o = add_op(OP_MKDIR);
    scopy(o->a, base, PATHMAX);
    if (run_pending()) return 1;
    int dir = m_find(0, base + 3);
    if (dir < 0) { COUNT(scn_skipped); return 0; }
    int count = cluster_slots * 5 / 2 / 5 + 2;
    if (count > 40) count = 40;
    for (int i = 0; i < count; i++)
    {
        SP(name, "/Long file name for the growth test number %d.txt", i);
        o = add_op(OP_CREATE);
        node_path(dir, o->a, i % 3 ? 0 : 1);
        scat(o->a, name, PATHMAX);
        o->size = 10 + i * 37;
        o->seed = 1000 + i;
        if (i % 12 == 11) add_op(OP_REMOUNT);
    }
    if (run_pending()) return 1;
    if (!drain) return 0;
    o = add_op(OP_RMDIR); scopy(o->a, base, PATHMAX);   // not empty
    for (int i = 0; i < count - 3; i++)
    {
        SP(name, "/Long file name for the growth test number %d.txt", i);
        o = add_op(OP_UNLINK);
        node_path(dir, o->a, i % 3 == 0 ? 3 : i % 3 == 1 ? 1 : 0);
        scat(o->a, name, PATHMAX);
    }
    o = add_op(OP_RMDIR); scopy(o->a, base, PATHMAX);   // only the children of the later clusters are left
    for (int i = count - 3; i < count; i++)
    {
        SP(name, "/Long file name for the growth test number %d.txt", i);
        o = add_op(OP_UNLINK);
        scopy(o->a, base, PATHMAX);
        scat(o->a, name, PATHMAX);
    }
    o = add_op(OP_RMDIR); scopy(o->a, base, PATHMAX);
    int bad = run_pending();
    if (!bad) COUNT(scn_drained);
    return bad;
}

// A reader that has read into the middle of a file keeps a position in its cluster chain. Another handle
// truncates the file, a second file takes the freed clusters, and the first file is written again, now in
// other clusters: the reader's next bytes are the new ones, not what the old chain says.
static int cursor_scenario(void)
{
    char name[PATHMAX];
    struct op *o;
    scenario++;
    add_op(OP_REMOUNT);
    for (int step = 0; step < 6; step++)
    {
        if (step == 1) { o = add_op(OP_HOPEN); o->mode = FILE_MODE_READ; o->slot = 0; }
        else if (step == 2) { o = add_op(OP_HREAD); o->slot = 0; o->size = 3000; }
        else if (step == 5)
        {
            for (int k = 0; k < 2; k++) { o = add_op(OP_HREAD); o->slot = 0; o->size = 2500; }
            o = add_op(OP_HCLOSE); o->slot = 0;
            continue;
        }
        else { o = add_op(OP_CREATE); o->size = step == 0 ? 6000 : 0; o->seed = 7 + step; }
        if (o->kind == OP_CREATE || o->kind == OP_HOPEN) { SP(name, "0:/CURF%d.DAT", scenario); scopy(o->a, name, PATHMAX); }
        if (step == 2) continue;
        if (step == 3 || step == 4)
        {
            // step 3: truncate (size 0 above); then another file takes the clusters, then the file is written again
            if (step == 4)
            {
                SP(name, "0:/CURG%d.DAT", scenario);
                scopy(o->a, name, PATHMAX);
                o->size = 6000;
                o->seed = 99;
                o = add_op(OP_CREATE);
                SP(name, "0:/CURF%d.DAT", scenario);
                scopy(o->a, name, PATHMAX);
                o->size = 6000;
                o->seed = 123;
            }
        }
    }
    int bad = run_pending();
    if (!bad) COUNT(scn_cursor);
    return bad;
}

// A file that is open can be neither unlinked nor renamed, then both work once it is closed. The refusals
// are counted where the model decided them (the busy counter), so this scenario also fixes a floor for it.
static int busy_scenario(void)
{
    char name[PATHMAX];
    struct op *o;
    int before = cov.busy;
    scenario++;
    o = add_op(OP_HCLOSE); o->slot = 0;   // a slot a random operation left open is closed first
    o = add_op(OP_CREATE);
    SP(name, "0:/BUSY%d.DAT", scenario);
    scopy(o->a, name, PATHMAX);
    o->size = 50; o->seed = 31;
    o = add_op(OP_HOPEN); o->mode = FILE_MODE_READ; o->slot = 0; scopy(o->a, name, PATHMAX);
    o = add_op(OP_UNLINK); scopy(o->a, name, PATHMAX);
    o = add_op(OP_RENAME); scopy(o->a, name, PATHMAX);
    SP(name, "0:/BUSY%dR.DAT", scenario);
    scopy(o->b, name, PATHMAX);
    o = add_op(OP_HCLOSE); o->slot = 0;
    o = add_op(OP_RENAME);
    SP(name, "0:/BUSY%d.DAT", scenario);
    scopy(o->a, name, PATHMAX);
    SP(name, "0:/BUSY%dR.DAT", scenario);
    scopy(o->b, name, PATHMAX);
    o = add_op(OP_UNLINK); scopy(o->a, name, PATHMAX);
    int bad = run_pending();
    if (!bad && cov.busy - before >= 2) COUNT(scn_busy);
    else if (!bad) COUNT(scn_skipped);   // the root had no room for the file
    return bad;
}

// The old create doesn't look at long names. On a volume that holds a long name whose alias is another one
// (the 512-byte volume's "Quarte~1.txt", alias ZZZZZZ~7.TXT), creating its spelling as a short name with the
// old call succeeds and leaves two records answering to one name: the extended lookup refuses it with -EIO
// (a known limit of the old call). Checked in a child process, on a copy of the volume nobody else sees.
static int legacy_foreign_check(void)
{
    int foreign = -1;
    for (int i = 1; i < MAXN; i++)
        if (nodes[i].used && !nodes[i].isdir && nodes[i].parent == 0 && !seqi(nodes[i].name, nodes[i].alias) && strlen(nodes[i].name) <= 12)
            foreign = i;
    if (foreign < 0) return 0;
    fflush(0);
    pid_t pid = fork();
    if (pid == 0)
    {
        alarm(20);
        char path[PATHMAX] = "0:/", spelled[PATHMAX] = "0:/", alias[PATHMAX] = "0:/";
        scat(path, nodes[foreign].name, PATHMAX);
        scat(spelled, nodes[foreign].name, PATHMAX);
        uppercase(path + 3);
        scat(alias, nodes[foreign].alias, PATHMAX);
        int fd = file_open_policy(path, FILE_MODE_WRITE, FILE_OPEN_LEGACY);
        if (fd <= 0) { printf("  the old create of %s returned %d\n", path, fd); _exit(1); }
        fclose(fd);
        int by_name = file_open_policy(path, FILE_MODE_READ, FILE_OPEN_EXTENDED);
        int by_long = file_open_policy(spelled, FILE_MODE_READ, FILE_OPEN_EXTENDED);
        int by_alias = file_open_policy(alias, FILE_MODE_READ, FILE_OPEN_EXTENDED);
        if (by_name != -EIO || by_long != -EIO) { printf("  two records answer to %s: the extended open returned %d and %d, expected %d\n", path, by_name, by_long, -EIO); _exit(1); }
        if (by_alias <= 0) { printf("  the alias %s opens with %d\n", alias, by_alias); _exit(1); }
        _exit(0);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    if (!(WIFEXITED(status) && WEXITSTATUS(status) == 0)) { SP(why, "the old create beside a long name with another alias"); return 1; }
    COUNT(foreign_checks);
    return 0;
}

// Long names that start like a name the volume already has get the next free tail, also when the first one
// is taken by a long name only (the volume of the 512-byte geometry starts with such a name written by
// another implementation).
static int claim_scenario(void)
{
    static const char *const names[] = { "Quarterly report alpha.txt", "Quarterly report beta.txt", "Quarterly report gamma.txt" };
    for (int i = 0; i < 3; i++)
    {
        struct op *o = add_op(OP_CREATE);
        scopy(o->a, "0:/", PATHMAX);
        scat(o->a, names[i], PATHMAX);
        o->size = 40 + i;
        o->seed = 500 + i;
    }
    return run_pending();
}

static int gen_scenarios(int round)
{
    int saved = root_cap;
    root_cap = root_entries;   // the scenarios may use the whole root
    int bad = full_directory();
    if (!bad) bad = busy_scenario();
    if (!bad && !legacy_geometry) bad = long_directory(round == 0);   // needs a free root slot, which the random operations may have used up
    root_cap = saved;
    if (!bad) bad = cursor_scenario();
    return bad;
}

// ---------------------------------------------------------------- reports
static void write_manifest(const char *path)
{
    static char text[1 << 20];
    int n = 0;
    for (int i = 1; i < MAXN; i++)
    {
        if (!nodes[i].used) continue;
        static char full[8192];
        int chain[64], depth = 0;
        for (int c = i; c > 0 && depth < 64; c = nodes[c].parent) chain[depth++] = c;
        full[0] = 0;
        for (int d = depth - 1; d >= 0; d--) { scat(full, "/", 8192); scat(full, nodes[chain[d]].name, 8192); }
        static char line[8192 + 128];
        if (nodes[i].isdir)
            SP(line, "D\t%s\t%s\t%s\n", full, nodes[i].alias, nodes[i].ro ? "ro" : "rw");
        else
        {
            unsigned long long h = nodes[i].opaque ? nodes[i].hash : fnv(nodes[i].data, nodes[i].size, FNV0);
            SP(line, "F\t%s\t%u\t%llx\t%s\t%s\n", full, nodes[i].size, h, nodes[i].alias, nodes[i].ro ? "ro" : "rw");
        }
        int len = strlen(line);
        if (n + len < (int)sizeof(text)) { memcpy(text + n, line, len); n += len; }
    }
    int fd = open(path, FLAGS_WRITE_CREATE_TRUNC, 0644);
    if (fd < 0 || write(fd, text, n) != n) { printf("fat-random: can't write %s\n", path); exit(2); }
    close(fd);
}

int main(int argc, char **argv)
{
    if (argc != 8) { printf("usage: fat-random <image> <initial.txt> <seed> <ops> <final.txt> <export.img> <grow|legacy>\n"); return 2; }
    image_path = argv[1];
    unsigned seed = 0, nops = 0;
    for (char *s = argv[3]; *s; s++) seed = seed * 10 + (*s - '0');
    for (char *s = argv[4]; *s; s++) nops = nops * 10 + (*s - '0');
    legacy_geometry = !strncmp(argv[7], "legacy", 6);
    int fd = open(argv[2], O_RDONLY);
    long got = fd < 0 ? -1 : read(fd, initial_copy, sizeof(initial_copy) - 1);
    if (got < 0) { printf("fat-random: can't read %s\n", argv[2]); return 2; }
    initial_copy[got] = 0;
    close(fd);
    rng_state ^= (unsigned long long)seed * 0x9E3779B97F4A7C15ULL;
    for (int i = 0; i < 8; i++) rnd(2);

    fimg_open(image_path);
    const unsigned char *b = fimg_durable();
    cluster_slots = b[13] * (b[11] | b[12] << 8) / 32;
    root_entries = b[17] | b[18] << 8;
    root_cap = legacy_geometry ? 36 : 60;
    start_run();
    if (nops > MAXOPS - 600) nops = MAXOPS - 600;

    if (legacy_foreign_check()) { printf("fat-random: FAIL seed %u geometry %s: %s\n", seed, argv[7], why); return 1; }
    int failed = 0;
    for (unsigned i = 0; i < nops && !failed; i++)
    {
        if (legacy_geometry && i == 0) failed = gen_scenarios(0);   /* the root is still unfragmented and without long names */
        if (!failed && i == 0) failed = claim_scenario();
        if (!failed && !legacy_geometry && (i == nops / 3 || i == nops * 2 / 3)) failed = gen_scenarios(i == nops / 3 ? 0 : 1);
        if (failed) break;
        gen_one();
        failed = run_pending();
    }
    if (!failed && verify_all(1)) { failed = 1; failed_at = ledger_n - 1; }
    for (int s = 0; s < HANDLES && !failed; s++)
        if (handles[s].fd && fclose(handles[s].fd)) { SP(why, "closing handle %d failed", s); failed = 1; failed_at = ledger_n - 1; }
    if (failed)
    {
        int at = failed_at < 0 ? 0 : failed_at;
        char text[PATHMAX * 2 + 200];
        describe(&ledger[at], text, sizeof(text));
        printf("fat-random: FAIL seed %u geometry %s at ledger operation %d of %d\n  %s\n  operation: %s\n", seed, argv[7], at, ledger_n, why, text);
        minimize_and_print(at + 1);
        return 1;
    }
    write_manifest(argv[5]);
    if (fimg_export(fimg_view_live(), argv[6])) { printf("fat-random: export failed\n"); return 2; }
    printf("fat-random: seed %u geometry %s: %d operations, %d full verifications, 0 differences\n", seed, argv[7], ledger_n, cov.checks);
    if (cov.foreign_checks) printf("fat-random: the old create beside a long name with another alias: two records answer, the extended open gives -EIO\n");
    printf("coverage: create=%d truncate=%d append=%d read=%d hwrite=%d hread=%d hseek=%d two_handles=%d unlink=%d mkdir=%d rmdir=%d "
           "rename_file=%d move_file=%d rename_dir=%d move_dir=%d long_names=%d alias_tails=%d grown=%d refusals=%d ro_dir=%d busy=%d "
           "existing=%d same_record=%d legacy_ok=%d legacy_refused=%d legacy_full=%d lists=%d "
           "scn_full=%d scn_cursor=%d scn_busy=%d scn_drained=%d scn_skipped=%d\n",
           cov.create, cov.truncate, cov.append, cov.read, cov.hwrite, cov.hread, cov.hseek, cov.two_handles, cov.unlink,
           cov.mkdir, cov.rmdir, cov.rename_file, cov.move_file, cov.rename_dir, cov.move_dir, cov.long_names,
           cov.alias_tails, cov.grown, cov.refusals, cov.ro_dir, cov.busy, cov.existing, cov.same_record, cov.legacy_ok, cov.legacy_refused,
           cov.legacy_full, cov.lists, cov.scn_full, cov.scn_cursor, cov.scn_busy, cov.scn_drained, cov.scn_skipped);
    return 0;
}
