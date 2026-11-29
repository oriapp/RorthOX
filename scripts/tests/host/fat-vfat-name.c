/*
 * Host check for scripts/tests/fat-vfat-name.sh: how the kernel turns a new name into a short
 * alias and long-name entries, and how it picks an alias nobody else has. The code under test
 * is vfat.c (the codec) and, in fat16.c (included here to reach its static functions),
 * fat16_choose_alias and fat16_alias_slots. Built with AddressSanitizer and
 * UndefinedBehaviorSanitizer. Every expected value comes from the fixture script
 * (scripts/tests/lib/vfat-name-fixtures.py: names the way mtools stores them, long-name
 * entries packed there, images packed there), never from the code under test.
 *
 *   codec      for every name of names.txt: the alias (direct for uppercase 8.3, last-dot rules,
 *              forbidden characters mapped, extension cut at three, ~1 otherwise); whether a long
 *              name is needed; the long-name entries (13, 26 and 255 characters) equal the packed
 *              ones byte for byte, incl. the checksum and the NUL/0xFFFF padding, an output too
 *              small is refused and left untouched, the decoder gives the name back; checksum
 *              known answers; the tail numbers 1 to 999999 and what is not a candidate; bad names
 *   choose     on collision.img: the first free tail when aliases of both kinds of record are
 *              taken (a live short entry, a long name with another alias, a volume label with a
 *              long name before it); an untailed name whose alias is taken is -EISTKN; direct
 *              names allocate nothing, the others one bitmap; an allocation failure gives
 *              -ENOMEM and leaves the outputs alone; a tail far above the bitmap (L~999999.TXT, a
 *              long name lon~5000.txt) sets no bit outside it (the bitmap has guard pages)
 *   readfail   every disk read of a choice failing in turn gives -EIO, outputs untouched and
 *              nothing left allocated
 *   rewalk     a directory of 128 slots with no end mark is scanned whole; if the media changes
 *              after it was sized (a chain that loops) the scan stops after those slots with -EIO
 *   capacity   a directory of 65,536 slots: the bitmap is exactly 16,385 bytes (guard pages
 *              before and after it), freed again; a directory already bigger than that gives -EIO
 *              before any allocation, even with an allocation failure waiting
 *
 * Usage: fat-vfat-name <fixture dir>. Prints one line per failed check, per part a count,
 * then "fat-vfat-name host check: <failed> of <parts> parts failed".
 */
#include "host.h"
#include "kalloc.h"
#include "fat-image.h"

// The first allocation of a choice (the bitmap) runs <on_alloc> once first: a test can change the media
// between the sizing walk and the scan.
static void (*on_alloc)(void);
static void *hooked_kzalloc(size_t size)
{
    void (*hook)(void) = on_alloc;
    on_alloc = 0;
    if (hook)
    {
        hook();
    }
    return kzalloc(size);
}
#define kzalloc hooked_kzalloc
#include "fs/fat/fat16.c"

// kernel/string/string.c has its own snprintf, so format with the C library's.
int __snprintf_chk(char *str, unsigned long size, int flag, unsigned long slen, const char *format, ...);
#define host_snprintf(str, size, ...) __snprintf_chk((str), (size), 0, (size), __VA_ARGS__)
unsigned int alarm(unsigned int seconds);

static int checks, bad;
static const char *dir;

#define CHECK(cond, ...) do { checks++; if (!(cond)) { printf("    line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); bad++; } } while (0)

static long read_host_file(const char *path, void *buf, long max)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
    {
        return -1;
    }
    long n = 0, r;
    while (n < max && (r = read(fd, (char *)buf + n, max - n)) > 0)
    {
        n += r;
    }
    close(fd);
    return n;
}

static void open_image(const char *image)
{
    char path[512];
    host_snprintf(path, sizeof(path), "%s/%s", dir, image);
    fimg_open(path);
    CHECK(fimg_mount() == 0, "%s does not mount", image);
}

#define MAX_CASES 32
static struct { char name[300]; char alias[16]; int lfn; } cases[MAX_CASES];
static int case_count;

// names.txt: name, alias and "long name needed", tab-separated.
static void load_cases(void)
{
    static char text[8192];
    char path[512];
    host_snprintf(path, sizeof(path), "%s/names.txt", dir);
    long len = read_host_file(path, text, sizeof(text) - 1);
    CHECK(len > 0, "cannot read %s", path);
    text[len > 0 ? len : 0] = 0;
    for (char *line = text; *line && case_count < MAX_CASES;)
    {
        char *end = line;
        while (*end && *end != '\n')
        {
            end++;
        }
        char *tab1 = line, *tab2;
        while (*tab1 != '\t')
        {
            tab1++;
        }
        tab2 = tab1 + 1;
        while (*tab2 != '\t')
        {
            tab2++;
        }
        host_snprintf(cases[case_count].name, sizeof(cases[0].name), "%.*s", (int)(tab1 - line), line);
        host_snprintf(cases[case_count].alias, sizeof(cases[0].alias), "%.*s", (int)(tab2 - tab1 - 1), tab1 + 1);
        cases[case_count].lfn = tab2[1] - '0';
        case_count++;
        line = *end ? end + 1 : end;
    }
}

static int has_tilde(const char *alias)
{
    for (int i = 0; i < 11; i++)
    {
        if (alias[i] == '~')
        {
            return 1;
        }
    }
    return 0;
}

static void case_codec(void)
{
    load_cases();
    CHECK(case_count >= 18, "only %d cases", case_count);
    for (int i = 0; i < case_count; i++)
    {
        const char *name = cases[i].name;
        struct vfat_alias basis;
        uint8_t alias[11];
        CHECK(vfat_alias_basis(name, &basis) == 0, "case %d: basis refused", i);
        // An alias with no '~' is the name itself (uppercase 8.3, or lowercase/mixed with a long name).
        CHECK(basis.direct == !has_tilde(cases[i].alias), "case %d: direct = %d for alias '%s'", i, basis.direct, cases[i].alias);
        CHECK(vfat_alias_candidate(&basis, basis.direct ? 0 : 1, alias) == 0, "case %d: no candidate", i);
        CHECK(!memcmp(alias, cases[i].alias, 11), "case %d (%s): alias '%.11s', expected '%s'", i, name, alias, cases[i].alias);
        CHECK(basis.lfn == cases[i].lfn, "case %d (%s): long name needed = %d, expected %d", i, name, basis.lfn, cases[i].lfn);

        // The long-name entries, against the ones packed by the fixture script.
        uint8_t actual[644], expected[640];
        char path[512];
        memset(actual, 0xCC, sizeof(actual));
        host_snprintf(path, sizeof(path), "%s/expected-%d.bin", dir, i);
        long bytes = read_host_file(path, expected, sizeof(expected));
        int pieces = (strlen(name) + 12) / 13;
        CHECK(bytes == pieces * 32, "case %d: expected file has %ld bytes, %d pieces", i, bytes, pieces);
        CHECK(vfat_lfn_encode(name, alias, actual + 2, pieces * 32 - 1) == -EINVARG, "case %d: output one byte short accepted", i);
        int untouched = 1;
        for (int j = 0; j < (int)sizeof(actual); j++)
        {
            untouched &= actual[j] == 0xCC;
        }
        CHECK(untouched, "case %d: refused encode wrote to its output", i);
        CHECK(vfat_lfn_encode(name, alias, actual + 2, pieces * 32) == pieces, "case %d: encode count", i);
        CHECK(actual[0] == 0xCC && actual[1] == 0xCC && actual[pieces * 32 + 2] == 0xCC, "case %d: encode wrote outside its output", i);
        CHECK(!memcmp(actual + 2, expected, pieces * 32), "case %d (%s): long-name entries differ from the packed ones", i, name);
        CHECK(vfat_checksum(alias) == expected[13], "case %d: checksum %02x, packed %02x", i, vfat_checksum(alias), expected[13]);

        // And back through the decoder (the reading side already proven against mtools).
        struct vfat_lfn state;
        vfat_lfn_reset(&state);
        for (int j = 0; j < pieces; j++)
        {
            vfat_lfn_feed(&state, actual + 2 + j * 32);
        }
        CHECK(vfat_lfn_finish(&state, alias) && !strcmp(state.name, name), "case %d: decoded name '%s'", i, state.name);
    }
    CHECK(vfat_checksum((const uint8_t *)"FOO     TXT") == 0x65, "checksum of FOO     TXT");
    CHECK(vfat_checksum((const uint8_t *)"FOO     TXU") == 0x66, "checksum of FOO     TXU");

    // Tail numbers: the candidate for each, its number back, and near misses that are none.
    struct vfat_alias basis;
    CHECK(vfat_alias_basis("longfilename.txt", &basis) == 0, "basis of longfilename.txt");
    static const unsigned numbers[] = {1, 9, 10, 99, 100, 999, 1000, 9999, 10000, 99999, 100000, 999999};
    static const char *const raws[] = {"LONGFI~1TXT", "LONGFI~9TXT", "LONGF~10TXT", "LONGF~99TXT", "LONG~100TXT", "LONG~999TXT",
                                       "LON~1000TXT", "LON~9999TXT", "LO~10000TXT", "LO~99999TXT", "L~100000TXT", "L~999999TXT"};
    for (int i = 0; i < 12; i++)
    {
        uint8_t raw[32] = {0};
        char shown[13];
        CHECK(vfat_alias_candidate(&basis, numbers[i], raw) == 0, "candidate %u", numbers[i]);
        CHECK(!memcmp(raw, raws[i], 11), "candidate %u is '%.11s', expected '%s'", numbers[i], raw, raws[i]);
        vfat_short_name(raw, shown);
        CHECK(vfat_alias_number(&basis, shown) == numbers[i], "number of '%s'", shown);
    }
    static const char *const lookalikes[] = {"LONGFI~01.TXT", "LONGFI~2.BAD", "LONGFI~+2.TXT", "LONGFI~0.TXT", "LONGFI~.TXT",
                                             "L~1000000.TXT", "WRONG~1.TXT", "LONGF~04.TXT"};
    for (int i = 0; i < 8; i++)
    {
        CHECK(vfat_alias_number(&basis, lookalikes[i]) == 0, "'%s' taken for a candidate", lookalikes[i]);
    }
    CHECK(vfat_alias_number(&basis, "longfi~2.txt") == 2, "candidates match in any letter case");
    uint8_t raw[11];
    CHECK(vfat_alias_candidate(&basis, 0, raw) == -EINVARG, "tail 0 on a tailed name");
    CHECK(vfat_alias_candidate(&basis, 1000000, raw) == -EINVARG, "tail 1000000");

    // Names that have no alias or no long-name form.
    static const char *const refused[] = {"", ".", "..", "...", " a", "a ", "a.", "a/b", "a:b", "a?b", "a\x7f", "a\x80"};
    for (int i = 0; i < 12; i++)
    {
        CHECK(vfat_alias_basis(refused[i], &basis) == -EINVARG, "name %d accepted", i);
    }
    CHECK(vfat_alias_basis(0, &basis) == -EINVARG, "NULL name accepted");
    char too_long[300];
    memset(too_long, 'n', 256);
    too_long[256] = 0;
    uint8_t output[20 * 32 + 32];
    memset(output, 0xCC, sizeof(output));
    CHECK(vfat_lfn_encode(too_long, (const uint8_t *)"NNNNNN~1TXT", output, sizeof(output)) == -EINVARG, "256 characters accepted");
    CHECK(output[0] == 0xCC && output[sizeof(output) - 1] == 0xCC, "256 characters: output written");
}

// fat16_choose_alias on the mounted image: <want> as the result; on success <alias> and <lfn> as the
// outputs, else both outputs unchanged; <allocs> allocation calls (-1: any number), none left alive.
static void choose(int parent, const char *name, const char *alias, int want, int lfn, int allocs)
{
    uint8_t got[11];
    memset(got, 0xCC, sizeof(got));
    int count = -1, live = kalloc_live(), calls = kalloc_calls();
    int res = fat16_choose_alias(disk_get(0), parent, name, got, &count);
    CHECK(res == want, "%s: result %d, expected %d", name, res, want);
    if (!res && alias)
    {
        CHECK(!memcmp(got, alias, 11), "%s: alias '%.11s', expected '%s'", name, got, alias);
        CHECK(count == lfn, "%s: %d long-name entries, expected %d", name, count, lfn);
    }
    else
    {
        int untouched = count == -1;
        for (int i = 0; i < 11; i++)
        {
            untouched &= got[i] == 0xCC;
        }
        CHECK(untouched, "%s: outputs changed on failure", name);
    }
    CHECK(allocs < 0 || kalloc_calls() - calls == allocs, "%s: %d allocation calls, expected %d", name, kalloc_calls() - calls, allocs);
    CHECK(kalloc_live() == live && !kalloc_bad_frees() && !kalloc_poison_errors(), "%s: allocations not balanced", name);
}

static void case_choose(void)
{
    open_image("collision.img");
    // ~1 is a live alias, ~2 a long name (its alias is another), ~3 a volume label whose long name
    // doesn't count, ~4 is free: only a long name in front of a deleted record and a lookalike (~04)
    // carry it. The root has 512 slots, so the bitmap is 129 bytes: the entries named L~999999 and
    // lon~5000 offer tails far above it.
    kalloc_guard_next(129, KALLOC_GUARD_ABOVE);
    choose(0, "longfilename.txt", "LONGFI~4TXT", 0, 2, 1);
    CHECK(kalloc_guard_call(), "the root bitmap was not the 129 bytes with guard pages");
    choose(0, "LongFilename.txt", "LONGFI~4TXT", 0, 2, 1);
    choose(0, "Longfi~2.txt", 0, -EISTKN, 0, 0);       // its alias is the long name's lookalike: the name exists
    choose(0, "LONGFI~1.TXT", 0, -EISTKN, 0, 0);
    choose(0, "LONGFI~3.TXT", 0, -EISTKN, 0, 0);       // the label's 11 bytes
    choose(0, "RORTHOX", 0, -EISTKN, 0, 0);            // mkfs's label
    choose(0, "NEW.TXT", "NEW     TXT", 0, 0, 0);
    choose(0, "New.txt", "NEW     TXT", 0, 1, 0);
    choose(0, "new.txt", "NEW     TXT", 0, 1, 0);
    choose(0, "a/b", 0, -EINVARG, 0, 0);

    fimg_fail_alloc(1);
    choose(0, "longfilename.txt", 0, -ENOMEM, 0, 1);
    CHECK(kalloc_failed(), "the allocation failure was not reached");
}

static void case_readfail(void)
{
    open_image("onedir.img");
    fimg_reset_counts();
    choose(2, "longfilename.txt", "LONGFI~1TXT", 0, 2, 1);
    int reads = fimg_counts.reads;
    CHECK(reads >= 2, "only %d disk reads in a choice", reads);
    for (int n = 1; n <= reads + 1; n++)
    {
        open_image("onedir.img");
        fimg_fail_read(n, -EIO);
        fimg_reset_counts();
        if (n <= reads)
        {
            choose(2, "longfilename.txt", 0, -EIO, 0, -1);
            CHECK(fimg_counts.failed == 1, "read %d: %d reads failed", n, fimg_counts.failed);
        }
        else
        {
            // One read past the last: the failure never fires and the choice succeeds.
            choose(2, "longfilename.txt", "LONGFI~1TXT", 0, 2, 1);
            CHECK(fimg_counts.failed == 0, "read %d: failed with nothing to fail", n);
        }
    }
}

static void loop_chain(void)
{
    // Cluster 300 lives in another FAT sector than cluster 2: make it point back to cluster 2.
    struct fat_private *p = disk_get(0)->fs_private;
    unsigned char *entry = fimg_durable() + fat16_get_first_fat_sector(p) * 512 + 300 * 2;
    CHECK(entry[0] == 0xFF && entry[1] == 0xFF, "FAT entry of cluster 300");
    entry[0] = 2;
    entry[1] = 0;
}

static void case_rewalk(void)
{
    open_image("loop.img");
    struct disk *disk = disk_get(0);
    CHECK(fat16_alias_slots(disk, 2) == 128, "slot count %d", fat16_alias_slots(disk, 2));
    // All 128 slots are records, none an end mark: the scan reads them all and is done.
    choose(2, "longfilename.txt", "LONGFI~1TXT", 0, 2, 1);

    open_image("loop.img");
    fimg_reset_counts();
    on_alloc = loop_chain;
    choose(2, "longfilename.txt", 0, -EIO, 0, 1);
    CHECK(!on_alloc, "the media was not changed");
    // Without a bound of its own the scan would walk the loop until the cluster limit, thousands of reads.
    CHECK(fimg_counts.reads < 40, "%d disk reads of a looping directory", fimg_counts.reads);
}

static void case_capacity(void)
{
    for (int guard = KALLOC_GUARD_BELOW; guard <= KALLOC_GUARD_ABOVE; guard++)
    {
        open_image("cap.img");
        struct disk *disk = disk_get(0);
        struct fat_private *p = disk->fs_private;
        CHECK(p->header.primary_header.sectors_per_cluster == 4, "cluster size");
        int calls = kalloc_calls(), live = kalloc_live();
        CHECK(fat16_alias_slots(disk, 2) == 65536 && kalloc_calls() == calls, "slot count %d, or an allocation", fat16_alias_slots(disk, 2));
        kalloc_guard_next(16385, guard);
        uint8_t alias[11];
        int count = -1;
        CHECK(fat16_choose_alias(disk, 2, "longfilename.txt", alias, &count) == 0, "choice in the largest directory");
        CHECK(kalloc_guard_call() == calls + 1 && kalloc_calls() == calls + 1, "bitmap is not one 16,385-byte allocation");
        CHECK(kalloc_live() == live && !kalloc_bad_frees() && !kalloc_poison_errors(), "bitmap not freed once");
        CHECK(!memcmp(alias, "LONGFI~1TXT", 11) && count == 2, "alias '%.11s'", alias);
    }
    // One cluster more than the limit: -EIO before any allocation, though one is set to fail.
    open_image("oversize.img");
    struct disk *disk = disk_get(0);
    int calls = kalloc_calls(), live = kalloc_live();
    fimg_fail_alloc(1);
    uint8_t alias[11];
    int count = -1;
    CHECK(fat16_choose_alias(disk, 2, "longfilename.txt", alias, &count) == -EIO, "oversized directory accepted");
    CHECK(kalloc_calls() == calls && !kalloc_failed() && kalloc_live() == live, "oversized directory allocated");
}

int main(int argc, char **argv)
{
    if (argc != 2)
    {
        printf("usage: fat-vfat-name <fixture dir>\n");
        return 2;
    }
    dir = argv[1];
    static const struct { const char *name; void (*run)(void); } parts[] = {
        {"codec", case_codec}, {"choose", case_choose}, {"readfail", case_readfail}, {"rewalk", case_rewalk}, {"capacity", case_capacity},
    };
    int failed = 0, count = sizeof(parts) / sizeof(parts[0]);
    for (int i = 0; i < count; i++)
    {
        fflush(0);
        pid_t pid = fork();
        if (pid == 0)
        {
            alarm(60);
            parts[i].run();
            printf("  %s: %d checks, %d failed\n", parts[i].name, checks, bad);
            fflush(0);
            _exit(bad || kalloc_bad_frees() || kalloc_poison_errors() ? 1 : 0);
        }
        int status = 0;
        waitpid(pid, &status, 0);
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
        {
            printf("  FAIL %s%s\n", parts[i].name, WIFEXITED(status) ? "" : " (killed)");
            failed++;
        }
    }
    printf("fat-vfat-name host check: %d of %d parts failed\n", failed, count);
    fflush(0);
    return failed ? 1 : 0;
}
