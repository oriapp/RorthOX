/*
 * Host check for scripts/tests/fat-time.sh: the dates fat16.c writes, through the real file.c,
 * pparser.c, fat16.c, vfat.c and streamer.c on the image disk model (fat-image.c).
 * argv[1] = fixture image (bin/os.bin plus the directories T, M and E and the files in them, dated by
 * mtools at 2023-11-14 22:13:20 UTC, SOURCE_DATE_EPOCH 1700000000: FIX_DATE and FIX_TIME below).
 * The clock is the weak rtc_read of kalloc.c (host-rtc.h): the check sets the time it returns and
 * counts the reads. Directory entries are read from the image bytes here, not through the kernel.
 * Each case runs in its own process on a fresh mount and prints "  <case>: <n> checks, <f> failed".
 */
#include "host.h"
#include "kalloc.h"
#include "fat-image.h"
#include "host-rtc.h"
#include "fs/file.h"
#include "status.h"
#include "rorthox/file.h"
#include "string/string.h"
#include "include/kernel/klog.h"

static int checks, failures;

// The FAT words of the fixture's time, 2023-11-14 22:13:20 (hand-computed, fatgen103 p.25).
#define FIX_DATE 0x576E // (2023 - 1980) << 9 | 11 << 5 | 14
#define FIX_TIME 0xB1AA // 22 << 11 | 13 << 5 | 20 / 2

#define CHECK(x)                                        \
    do                                                  \
    {                                                   \
        checks++;                                       \
        if (!(x))                                       \
        {                                               \
            printf("FAIL line %d: %s\n", __LINE__, #x); \
            failures++;                                 \
        }                                               \
    } while (0)

// The warnings fat16.c logs (the weak klog of kalloc.c ignores them).
static int warnings;
void klog(int level, const char *subsys, const char *fmt, ...)
{
    if (level == KLOG_WARN && !strcmp(subsys, "fat16"))
        warnings++;
}

static int ss, spc, res_, spf, roots, root_off, data_off;
static const unsigned char **view;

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
static int byte_at(long off)
{
    return view[off / 512][off % 512];
}
static unsigned le16(const unsigned char *p)
{
    return p[0] | p[1] << 8;
}
static unsigned le32(const unsigned char *p)
{
    return le16(p) | le16(p + 2) << 16;
}
static long cluster_off(int c)
{
    return data_off + (long)(c - 2) * spc * ss;
}
// Slot i of directory <first> (0 = the root); directories here fit one cluster.
static long slot_of(int first, int i)
{
    return first ? cluster_off(first) + i * 32L : root_off + i * 32L;
}
static int slots(int first)
{
    return first ? spc * ss / 32 : roots;
}

struct ent
{
    unsigned char b[32];
};
static unsigned cluster_of(const struct ent *e)
{
    return le16(e->b + 26);
}

// Calls f(slot bytes) for every live short entry of directory <first> (not long-name records, the
// label, deleted slots, or `.` and `..`); stops at the first nonzero answer and returns the entry.
static int scan(int first, int (*match)(const unsigned char *, const void *), const void *arg, struct ent *out)
{
    view = fimg_view_live();
    for (int i = 0; i < slots(first); i++)
    {
        long o = slot_of(first, i);
        int b0 = byte_at(o), attr = byte_at(o + 11);
        if (!b0)
            return 0;
        if (b0 == 0xE5 || (attr & 0x3F) == 0x0F || (attr & 0x08) || b0 == '.')
            continue;
        for (int k = 0; k < 32; k++)
            out->b[k] = byte_at(o + k);
        if (match(out->b, arg))
            return 1;
    }
    return 0;
}
static int by_alias(const unsigned char *e, const void *alias)
{
    return !memcmp(e, alias, 11);
}
static int by_cluster(const unsigned char *e, const void *c)
{
    return le16(e + 26) == *(const unsigned *)c;
}
static int any(const unsigned char *e, const void *x)
{
    return 1;
}

static int find_alias(int first, const char *alias, struct ent *e)
{
    int found = scan(first, by_alias, alias, e);
    CHECK(found);
    return found;
}
static int find_cluster(int first, unsigned cluster, struct ent *e)
{
    int found = scan(first, by_cluster, &cluster, e);
    CHECK(found);
    return found;
}
static int dir_of(int parent, const char *alias)
{
    struct ent e;
    return find_alias(parent, alias, &e) ? cluster_of(&e) : 0;
}
// The `.` (n = 0) or `..` (n = 1) record of directory <first>.
static void dot_entry(int first, int n, struct ent *e)
{
    view = fimg_view_live();
    for (int k = 0; k < 32; k++)
        e->b[k] = byte_at(cluster_off(first) + 32 * n + k);
}

// The six time fields of a record, bytes 13-25 but not the high cluster word at 20-21.
static int same_times(const struct ent *a, const struct ent *b)
{
    return !memcmp(a->b + 13, b->b + 13, 7) && !memcmp(a->b + 22, b->b + 22, 4);
}
static int stamp_is(const char *what, const struct ent *e, unsigned c_date, unsigned c_time, unsigned tenths,
                    unsigned m_date, unsigned m_time, unsigned a_date)
{
    int ok = e->b[13] == tenths && le16(e->b + 14) == c_time && le16(e->b + 16) == c_date &&
             le16(e->b + 18) == a_date && le16(e->b + 22) == m_time && le16(e->b + 24) == m_date;
    checks++;
    if (!ok)
    {
        printf("FAIL %s: created %04x %04x tenths %u, accessed %04x, modified %04x %04x\n", what, le16(e->b + 16),
               le16(e->b + 14), e->b[13], le16(e->b + 18), le16(e->b + 24), le16(e->b + 22));
        failures++;
    }
    return ok;
}

// The clock the check sets, and the FAT words of each time (hand-computed, fatgen103 p.25):
// date = (year - 1980) << 9 | month << 5 | day, time = hour << 11 | minute << 5 | second / 2,
// tenths 100 for an odd second.
static void clock_is(int y, int mo, int d, int h, int mi, int s)
{
    host_rtc_result = 0;
    host_rtc_time = (struct rorthox_time){y, mo, d, h, mi, s, 0};
}
static void T1(void)
{
    clock_is(2031, 7, 15, 10, 20, 33);
} // 0x66EF 0x5290 tenths 100
static void T2(void)
{
    clock_is(2031, 7, 15, 10, 21, 40);
} // 0x66EF 0x52B4 tenths 0
static void T3(void)
{
    clock_is(2031, 7, 16, 23, 59, 59);
} // 0x66F0 0xBF7D tenths 100
static void T4(void)
{
    clock_is(2032, 1, 2, 3, 4, 5);
} // 0x6822 0x1882 tenths 100
// The reads since the last call.
static int reads(void)
{
    int n = host_rtc_reads;
    host_rtc_reads = 0;
    return n;
}

static int T_dir, M_dir, E_dir;
static struct ent dir_entries[3]; // the root entries of T, M and E as mounted
static const char *const dir_aliases[3] = {"T          ", "M          ", "E          "};
static void mount(void)
{
    CHECK(fimg_mount() == 0);
    geometry();
    host_rtc_reads = 0;
    T_dir = dir_of(0, "T          ");
    M_dir = dir_of(0, "M          ");
    E_dir = dir_of(0, "E          ");
    CHECK(T_dir >= 2 && M_dir >= 2 && E_dir >= 2);
    for (int i = 0; i < 3; i++)
        find_alias(0, dir_aliases[i], &dir_entries[i]);
}
// A change inside a directory leaves the directory's own entry (and so its times) alone.
static void dirs_unchanged(const char *what)
{
    for (int i = 0; i < 3; i++)
    {
        struct ent now;
        find_alias(0, dir_aliases[i], &now);
        checks++;
        if (memcmp(now.b, dir_entries[i].b, 32))
        {
            printf("FAIL %s: the entry of %.11s changed\n", what, dir_aliases[i]);
            failures++;
        }
    }
}
// The fixture's files carry what mtools wrote: the fixture's time in every field.
static void fixture_dated(const char *alias, struct ent *e)
{
    if (find_alias(T_dir, alias, e))
        stamp_is(alias, e, FIX_DATE, FIX_TIME, 0, FIX_DATE, FIX_TIME, FIX_DATE);
}

// open WRITE of a new name (syscall 13): created and modified now, one clock read, then the first
// write that carries bytes stamps the modified time again, a write of 0 bytes does not.
static void c_create_legacy(void)
{
    struct ent e, before;
    T1();
    int fd = file_open("0:/T/NEW.TXT", FILE_MODE_WRITE);
    CHECK(fd > 0);
    CHECK(reads() == 1);
    if (find_alias(T_dir, "NEW     TXT", &e))
    {
        CHECK(e.b[11] == 0x20);
        stamp_is("created", &e, 0x66EF, 0x5290, 100, 0x66EF, 0x5290, 0x66EF);
    }
    T3();
    find_alias(T_dir, "NEW     TXT", &before);
    CHECK(file_write(fd, "", 0) == 0);
    CHECK(reads() == 0);
    find_alias(T_dir, "NEW     TXT", &e);
    CHECK(!memcmp(e.b, before.b, 32));
    CHECK(file_write(fd, "0123456789", 10) == 10);
    CHECK(reads() == 1);
    if (find_alias(T_dir, "NEW     TXT", &e))
    {
        CHECK(le32(e.b + 28) == 10);
        stamp_is("written", &e, 0x66EF, 0x5290, 100, 0x66F0, 0xBF7D, 0x66F0);
    }
    fclose(fd);
    // An even second: tenths 0 and the time word is exact.
    T2();
    fd = file_open("0:/T/EVEN.TXT", FILE_MODE_WRITE);
    CHECK(fd > 0 && reads() == 1);
    if (find_alias(T_dir, "EVEN    TXT", &e))
        stamp_is("even second", &e, 0x66EF, 0x52B4, 0, 0x66EF, 0x52B4, 0x66EF);
    fclose(fd);
    dirs_unchanged("create");
}

// open_long (syscall 25) creates a short name and a long name the same way (the long name's short
// record is the one after its long-name records).
static void c_create_extended(void)
{
    struct ent e;
    T1();
    int fd = file_open_policy("0:/E/A long name.txt", FILE_MODE_WRITE, FILE_OPEN_EXTENDED);
    CHECK(fd > 0 && reads() == 1);
    int found = scan(E_dir, any, 0, &e);
    CHECK(found);
    if (found)
    {
        CHECK(e.b[11] == 0x20);
        stamp_is("long name", &e, 0x66EF, 0x5290, 100, 0x66EF, 0x5290, 0x66EF);
    }
    fclose(fd);
    T2();
    fd = file_open_policy("0:/E/SHORT.TXT", FILE_MODE_APPEND, FILE_OPEN_EXTENDED);
    CHECK(fd > 0 && reads() == 1);
    if (find_alias(E_dir, "SHORT   TXT", &e))
        stamp_is("short name", &e, 0x66EF, 0x52B4, 0, 0x66EF, 0x52B4, 0x66EF);
    fclose(fd);
    dirs_unchanged("create-long");
}

// mkdir (syscall 22): the entry, `.` and `..` all carry the one stamp.
static void c_mkdir(void)
{
    struct ent e, dot, dotdot;
    T1();
    CHECK(file_mkdir("0:/T/SUB") == 0);
    CHECK(reads() == 1);
    if (find_alias(T_dir, "SUB        ", &e))
    {
        CHECK(e.b[11] == 0x10);
        stamp_is("SUB", &e, 0x66EF, 0x5290, 100, 0x66EF, 0x5290, 0x66EF);
        dot_entry(cluster_of(&e), 0, &dot);
        dot_entry(cluster_of(&e), 1, &dotdot);
        CHECK(!memcmp(dot.b, ".          ", 11) && !memcmp(dotdot.b, "..         ", 11));
        stamp_is(".", &dot, 0x66EF, 0x5290, 100, 0x66EF, 0x5290, 0x66EF);
        stamp_is("..", &dotdot, 0x66EF, 0x5290, 100, 0x66EF, 0x5290, 0x66EF);
    }
    dirs_unchanged("mkdir");
}

// open WRITE of an existing file truncates it: modified and access now, created kept, one read
// per open (an empty file too).
static void c_truncate(void)
{
    struct ent e, before;
    fixture_dated("OLD     TXT", &before);
    T1();
    int fd = file_open("0:/T/OLD.TXT", FILE_MODE_WRITE);
    CHECK(fd > 0 && reads() == 1);
    if (find_alias(T_dir, "OLD     TXT", &e))
    {
        CHECK(le32(e.b + 28) == 0 && (e.b[11] & 0x20));
        stamp_is("truncated", &e, FIX_DATE, FIX_TIME, 0, 0x66EF, 0x5290, 0x66EF);
    }
    fclose(fd);
    T3();
    fd = file_open("0:/T/OLD.TXT", FILE_MODE_WRITE);
    CHECK(fd > 0 && reads() == 1);
    if (find_alias(T_dir, "OLD     TXT", &e))
        stamp_is("empty file truncated", &e, FIX_DATE, FIX_TIME, 0, 0x66F0, 0xBF7D, 0x66F0);
    fclose(fd);
}

// A write of 1 byte or more stamps, once per call whatever its length; open APPEND and a write of
// 0 bytes do not.
static void c_write(void)
{
    struct ent e, before;
    static char big[5000];
    fixture_dated("APP     TXT", &before);
    T4();
    int fd = file_open("0:/T/APP.TXT", FILE_MODE_APPEND);
    CHECK(fd > 0 && reads() == 0);
    find_alias(T_dir, "APP     TXT", &e);
    CHECK(!memcmp(e.b, before.b, 32));
    CHECK(file_write(fd, "", 0) == 0 && reads() == 0);
    find_alias(T_dir, "APP     TXT", &e);
    CHECK(!memcmp(e.b, before.b, 32));
    T3();
    CHECK(file_write(fd, "tail\n", 5) == 5 && reads() == 1);
    if (find_alias(T_dir, "APP     TXT", &e))
    {
        CHECK(le32(e.b + 28) == le32(before.b + 28) + 5);
        stamp_is("appended", &e, FIX_DATE, FIX_TIME, 0, 0x66F0, 0xBF7D, 0x66F0);
    }
    T1();
    memset(big, 'x', sizeof(big));
    CHECK(file_write(fd, big, sizeof(big)) == (int)sizeof(big) && reads() == 1);
    if (find_alias(T_dir, "APP     TXT", &e))
        stamp_is("5000 bytes", &e, FIX_DATE, FIX_TIME, 0, 0x66EF, 0x5290, 0x66EF);
    fclose(fd);
}

// Reading, seeking, listing, opening to read or append, closing and removing write no time field
// and don't read the clock.
static void c_untouched(void)
{
    struct ent old, app, e;
    char buf[8];
    fixture_dated("OLD     TXT", &old);
    fixture_dated("APP     TXT", &app);
    T4();
    fimg_reset_counts();
    int fd = file_open("0:/T/OLD.TXT", FILE_MODE_READ);
    CHECK(fd > 0 && file_read(fd, buf, 4) == 4 && file_seek(fd, 1, SEEK_SET) >= 0 && file_read(fd, buf, 2) == 2);
    fclose(fd);
    fd = file_open("0:/T/APP.TXT", FILE_MODE_APPEND);
    CHECK(fd > 0);
    fclose(fd);
    struct path_root *root = pathparser_parse_extended("0:/T", 1);
    CHECK(root && (long)root > 0);
    uint32_t cursor = 0;
    struct rorthox_dirent d;
    for (int n = 0, next; n < 64 && (next = file_readdir(root, cursor, &d)) > 0; n++)
        cursor = next;
    pathparser_free_extended(root);
    CHECK(cursor > 0);
    CHECK(file_directory_exists("0:/T") == 0);
    CHECK(reads() == 0 && fimg_counts.writes == 0);
    // Removing a file changes the directory, not the other entries' times.
    CHECK(file_unlink("0:/T/APP.TXT") == 0 && reads() == 0);
    CHECK(find_alias(T_dir, "OLD     TXT", &e) && !memcmp(e.b, old.b, 32));
    dirs_unchanged("unlink");
    (void)app;
}

// Rename and move (syscall 21) keep all six time fields of a file and of a directory (and its
// `.` and `..`), read no clock, and set ARCHIVE on files as before.
static void c_rename(void)
{
    struct ent old, app, dir, e, dot0, dot1, dot0_after, dot1_after;
    fixture_dated("OLD     TXT", &old);
    fixture_dated("APP     TXT", &app);
    CHECK(!(old.b[11] & 0x20));
    find_alias(T_dir, "DIRX       ", &dir);
    dot_entry(cluster_of(&dir), 0, &dot0);
    dot_entry(cluster_of(&dir), 1, &dot1);
    T4();
    // Into another directory, and to a long name in the same one.
    CHECK(file_rename("0:/T/OLD.TXT", "0:/M/MOVED.TXT") == 0);
    CHECK(file_rename("0:/T/APP.TXT", "0:/T/A long new name.txt") == 0);
    CHECK(file_rename("0:/T/DIRX", "0:/M/DIRX2") == 0);
    CHECK(reads() == 0);
    if (find_cluster(M_dir, cluster_of(&old), &e))
    {
        CHECK(same_times(&e, &old) && e.b[11] == (old.b[11] | 0x20));
        stamp_is("moved file", &e, FIX_DATE, FIX_TIME, 0, FIX_DATE, FIX_TIME, FIX_DATE);
    }
    if (find_cluster(T_dir, cluster_of(&app), &e))
    {
        CHECK(same_times(&e, &app));
        stamp_is("renamed file", &e, FIX_DATE, FIX_TIME, 0, FIX_DATE, FIX_TIME, FIX_DATE);
    }
    if (find_cluster(M_dir, cluster_of(&dir), &e))
    {
        CHECK(same_times(&e, &dir) && e.b[11] == dir.b[11]);
        dot_entry(cluster_of(&dir), 0, &dot0_after);
        dot_entry(cluster_of(&dir), 1, &dot1_after);
        CHECK(same_times(&dot0, &dot0_after) && same_times(&dot1, &dot1_after));
    }
    dirs_unchanged("rename");
}

// A clock that can't be read or gives a time FAT can't hold: 1980-01-01 00:00 in every field the
// operation stamps, one clock read per operation, and one warning in all.
static void c_clock_fails(void)
{
    struct ent e;
    // A value the clock gave but no FAT date can hold (a day the month doesn't have).
    clock_is(2026, 2, 29, 1, 2, 3);
    int fd = file_open("0:/T/BAD.TXT", FILE_MODE_WRITE);
    CHECK(fd > 0 && reads() == 1 && warnings == 1);
    if (find_alias(T_dir, "BAD     TXT", &e))
        stamp_is("unencodable clock", &e, 0x21, 0, 0, 0x21, 0, 0x21);
    // The clock that fails: create, write and mkdir; a good time first, so a stale value would show.
    T1();
    file_write(fd, "a", 1);
    CHECK(reads() == 1);
    if (find_alias(T_dir, "BAD     TXT", &e))
        stamp_is("good clock", &e, 0x21, 0, 0, 0x66EF, 0x5290, 0x66EF);
    host_rtc_result = -EIO;
    CHECK(file_write(fd, "b", 1) == 1 && reads() == 1);
    if (find_alias(T_dir, "BAD     TXT", &e))
        stamp_is("write, no clock", &e, 0x21, 0, 0, 0x21, 0, 0x21);
    fclose(fd);
    fd = file_open("0:/T/EIO.TXT", FILE_MODE_WRITE);
    CHECK(fd > 0 && reads() == 1);
    if (find_alias(T_dir, "EIO     TXT", &e))
        stamp_is("create, no clock", &e, 0x21, 0, 0, 0x21, 0, 0x21);
    fclose(fd);
    CHECK(file_mkdir("0:/T/NOCLOCK") == 0 && reads() == 1);
    if (find_alias(T_dir, "NOCLOCK    ", &e))
        stamp_is("mkdir, no clock", &e, 0x21, 0, 0, 0x21, 0, 0x21);
    CHECK(warnings == 1);
}

static void run_case(const char *name, void (*fn)(void))
{
    fflush(0);
    pid_t pid = fork();
    if (pid == 0)
    {
        alarm(60);
        mount();
        fn();
        printf("  %s: %d checks, %d failed\n", name, checks, failures);
        fflush(0);
        _exit(failures != 0);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
        printf("FAIL case %s ended with status %d\n", name, status);
}

int main(int argc, char **argv)
{
    if (argc != 2)
        return 2;
    fimg_open(argv[1]);
    run_case("create", c_create_legacy);
    run_case("create-long", c_create_extended);
    run_case("mkdir", c_mkdir);
    run_case("truncate", c_truncate);
    run_case("write", c_write);
    run_case("untouched", c_untouched);
    run_case("rename", c_rename);
    run_case("clock-fails", c_clock_fails);
    return 0;
}
