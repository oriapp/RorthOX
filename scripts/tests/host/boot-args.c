/*
 * Host check for scripts/tests/boot-args.sh: the real kernel/boot/cmdline.c (copy and parse the boot
 * command line) and kernel/boot/args.c (read it from the Multiboot information), with stand-ins for
 * the two klog calls args.c makes. Every case runs in its own process with a time limit, so a stray
 * read of unmapped memory fails that case instead of the whole check.
 *
 * Cases:
 *   parse   fixed command lines: loglevel=<name or 0..3> sets the level, the last valid one wins, the
 *           first word counts (GRUB 2 passes only the arguments), a leading kernel path word (QEMU)
 *           is ignored, quotes are ordinary characters, any other value counts as bad; the word
 *           initcall_debug, exactly, turns on initcall debugging; strace=<program> names the program
 *           the tracer follows: the last name of at most 31 characters wins, a longer one is counted;
 *           ata_slow=<n> (a test-build word, thousands of TSC cycles per ATA pause): n is decimal and
 *           at least 1, the last valid one wins, an empty, non-numeric, zero or huge value is counted;
 *           fault=ud, fault=df or fault=text (a test-build word): the last valid one wins, any other value is counted
 *   copy    fixed lines: a whole line is copied as it is, a long line is cut to 127 bytes and the word
 *           the cut went through is dropped (loglevel=3x can't become loglevel=3), a byte that isn't
 *           printable ASCII ends the copy the same way
 *   init    boot_args_init: no Multiboot information, flags bit 2 clear, no cmdline pointer, pointers
 *           whose bytes would pass 4 GiB: nothing is read and the level stays; a line right before an
 *           unmapped page is read no further than 128 bytes; a valid line sets the level, a bad value
 *           warns once; initcall_debug sets the flag do_initcalls reads, or warns once in a build
 *           without CONFIG_INITCALL_DEBUG
 *   random  10,000 random lines (seed n for line n): the copy never reads or writes past its buffers
 *           (ASan), keeps printable ASCII only, cuts exactly where the rules say, and the parser's
 *           level matches an independent strtok model: it changes only for valid loglevel= words,
 *           and initcall debugging only for an initcall_debug word
 *
 * Usage: boot-args [case...]   (no argument: every case)
 * Prints "  <case>: <n> checks, <failed> failed" per case, then "boot-args host check: <failed> of <n> cases failed".
 */
#define _GNU_SOURCE
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include "boot/args.h"
#include "include/kernel/klog.h"

/* ---- stand-ins for what args.c takes from the kernel ---- */

static int level_now = -1, level_sets, warns;

/* kernel/init.c's flag */
int initcall_debug;

void klog_set_console_level(int level)
{
    level_now = level;
    level_sets++;
}

void klog(int level, const char *subsys, const char *fmt, ...)
{
    if (level == KLOG_WARN)
    {
        warns++;
    }
}

static int checks, failed;

static void expect(int ok, const char *what)
{
    checks++;
    if (!ok)
    {
        failed++;
        printf("  not ok: %s\n", what);
    }
}

/* ---- parse ---- */

static void parse_is(const char *line, int level, int bad)
{
    struct boot_args args = { 99, 99, 99 };
    char what[300];
    boot_args_parse(line, &args);
    snprintf(what, sizeof(what), "\"%s\" gives level %d, %d bad (got %d, %d)", line, level, bad, args.loglevel,
             args.bad_loglevel);
    expect(args.loglevel == level && args.bad_loglevel == bad && args.initcall_debug == 0, what);
}

static void initcall_is(const char *line, int want, int level)
{
    struct boot_args args = { 99, 99, 99 };
    char what[300];
    boot_args_parse(line, &args);
    snprintf(what, sizeof(what), "\"%s\" gives initcall_debug %d, level %d (got %d, %d)", line, want, level,
             args.initcall_debug, args.loglevel);
    expect(args.initcall_debug == want && args.loglevel == level && args.bad_loglevel == 0, what);
}

static void strace_is(const char *line, const char *want, int bad)
{
    struct boot_args args = { 99, 99, 99 };
    char what[300];
    boot_args_parse(line, &args);
    snprintf(what, sizeof(what), "\"%s\" names \"%s\", %d bad (got \"%s\", %d)", line, want, bad, args.strace,
             args.bad_strace);
    expect(strcmp(args.strace, want) == 0 && args.bad_strace == bad, what);
}

static void ata_slow_is(const char *line, uint32_t want, int bad)
{
    struct boot_args args = {99, 99, 99};
    char what[300];
    boot_args_parse(line, &args);
    snprintf(what, sizeof(what), "\"%s\" gives ata_slow %u, %d bad (got %u, %d)", line, want, bad, args.ata_slow,
             args.bad_ata_slow);
    expect(args.ata_slow == want && args.bad_ata_slow == bad && args.initcall_debug == 0, what);
}

static void fault_is(const char *line, int want, int bad)
{
    struct boot_args args = {99, 99, 99};
    char what[300];
    boot_args_parse(line, &args);
    snprintf(what, sizeof(what), "\"%s\" gives fault %d, %d bad (got %d, %d)", line, want, bad, args.fault,
             args.bad_fault);
    expect(args.fault == want && args.bad_fault == bad && args.ata_slow == 0, what);
}

static void case_parse(void)
{
    parse_is("loglevel=debug", KLOG_DEBUG, 0);
    parse_is("loglevel=err", KLOG_ERR, 0);
    parse_is("loglevel=warn", KLOG_WARN, 0);
    parse_is("loglevel=info", KLOG_INFO, 0);
    parse_is("loglevel=0", KLOG_ERR, 0);
    parse_is("loglevel=1", KLOG_WARN, 0);
    parse_is("loglevel=2", KLOG_INFO, 0);
    parse_is("loglevel=3", KLOG_DEBUG, 0);
    parse_is("bin/kernel.bin loglevel=err", KLOG_ERR, 0);  /* QEMU: the -kernel path comes first */
    parse_is("bin/kernel.bin ", -1, 0);                     /* QEMU without -append */
    parse_is("", -1, 0);                                    /* GRUB without arguments */
    parse_is("   loglevel=3   ", KLOG_DEBUG, 0);
    parse_is("x loglevel=bogus loglevel=err", KLOG_ERR, 1);
    parse_is("loglevel=info loglevel=2x loglevel=1", KLOG_WARN, 1);
    parse_is("loglevel=debug loglevel=bogus", KLOG_DEBUG, 1);
    parse_is("loglevel=bogus", -1, 1);
    parse_is("loglevel=", -1, 1);
    parse_is("loglevel=4", -1, 1);
    parse_is("loglevel=03", -1, 1);
    parse_is("loglevel=DEBUG", -1, 1);
    parse_is("loglevel=debugx", -1, 1);
    parse_is("loglevel=deb", -1, 1);
    parse_is("loglevel", -1, 0);
    parse_is("LOGLEVEL=debug", -1, 0);
    parse_is("xloglevel=debug", -1, 0);
    parse_is("log=debug level=3", -1, 0);
    parse_is("\"loglevel=debug\"", -1, 0);                  /* GRUB quotes an argument with a space */
    parse_is("\"loglevel=debug x\"", -1, 0);
    parse_is("note=\"a b\" loglevel=debug", KLOG_DEBUG, 0);
    parse_is("loglevel=\"debug\"", -1, 1);
    parse_is("loglevel==debug", -1, 1);

    initcall_is("initcall_debug", 1, -1);
    initcall_is("bin/kernel.bin initcall_debug", 1, -1);
    initcall_is("initcall_debug loglevel=err initcall_debug", 1, KLOG_ERR);
    initcall_is("loglevel=debug  initcall_debug ", 1, KLOG_DEBUG);
    initcall_is("initcall_debugx", 0, -1);
    initcall_is("initcall_debug=1", 0, -1);
    initcall_is("xinitcall_debug", 0, -1);
    initcall_is("initcall", 0, -1);
    initcall_is("INITCALL_DEBUG", 0, -1);
    initcall_is("\"initcall_debug\"", 0, -1);

    /* strace=<program>: the last name that fits (31 characters) wins; a longer one counts as bad */
    strace_is("strace=trctest.elf", "trctest.elf", 0);
    strace_is("bin/kernel.bin strace=blank.elf loglevel=err", "blank.elf", 0);
    strace_is("strace=a.elf strace=b.elf", "b.elf", 0);
    strace_is("strace=a.elf strace=", "", 0);
    strace_is("strace=", "", 0);
    strace_is("strace", "", 0);
    strace_is("xstrace=a.elf", "", 0);
    strace_is("STRACE=a.elf", "", 0);
    strace_is("\"strace=a.elf\"", "", 0);
    strace_is("strace=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", 0);
    strace_is("strace=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "", 1);
    strace_is("strace=a.elf strace=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "a.elf", 1);
    parse_is("strace=a.elf loglevel=warn strace=b.elf", KLOG_WARN, 0);

    /* ata_slow=<n>: the last valid decimal value wins; nothing else counts as one */
    ata_slow_is("ata_slow=1500", 1500, 0);
    ata_slow_is("ata_slow=1", 1, 0);
    ata_slow_is("bin/kernel.bin ata_slow=1500 loglevel=err", 1500, 0);
    ata_slow_is("ata_slow=3 ata_slow=1500", 1500, 0);
    ata_slow_is("ata_slow=1500 ata_slow=x", 1500, 1);
    ata_slow_is("ata_slow=1500 ata_slow=0", 1500, 1);
    ata_slow_is("ata_slow=1500 ata_slow=99999999", 1500, 1);
    ata_slow_is("ata_slow=", 0, 1);
    ata_slow_is("ata_slow=x", 0, 1);
    ata_slow_is("ata_slow=0", 0, 1);
    ata_slow_is("ata_slow=15x", 0, 1);
    ata_slow_is("ata_slow=-5", 0, 1);
    ata_slow_is("ata_slow=0x10", 0, 1);
    ata_slow_is("ata_slow=99999999", 0, 1);
    ata_slow_is("ata_slow=99999999999999999999", 0, 1);
    ata_slow_is("ata_slow=1500 ata_slow= ata_slow=x", 1500, 2);
    {
        /* the largest value that is accepted, and the one after it */
        char line[64];
        snprintf(line, sizeof(line), "ata_slow=%u", BOOT_ARGS_ATA_SLOW_MAX);
        ata_slow_is(line, BOOT_ARGS_ATA_SLOW_MAX, 0);
        snprintf(line, sizeof(line), "ata_slow=%u", BOOT_ARGS_ATA_SLOW_MAX + 1);
        ata_slow_is(line, 0, 1);
    }
    ata_slow_is("ata_slow", 0, 0);
    ata_slow_is("xata_slow=1500", 0, 0);
    ata_slow_is("ATA_SLOW=1500", 0, 0);
    ata_slow_is("\"ata_slow=1500\"", 0, 0);
    parse_is("ata_slow=1500 loglevel=warn ata_slow=x", KLOG_WARN, 0);

    /* fault=<ud|df|text>: the last valid one wins; any other value counts as bad */
    fault_is("fault=ud", BOOT_FAULT_UD, 0);
    fault_is("bin/kernel.bin fault=df loglevel=err", BOOT_FAULT_DF, 0);
    fault_is("fault=ud fault=df", BOOT_FAULT_DF, 0);
    fault_is("fault=text", BOOT_FAULT_TEXT, 0);
    fault_is("fault=df fault=text fault=texts fault=TEXT", BOOT_FAULT_TEXT, 2);
    fault_is("fault=df fault=x", BOOT_FAULT_DF, 1);
    fault_is("fault= fault=UD fault=udx fault=u", 0, 4);
    fault_is("fault xfault=ud FAULT=ud \"fault=ud\"", 0, 0);
    parse_is("fault=ud loglevel=warn fault=x", KLOG_WARN, 0);
}

/* ---- copy ---- */

/* Copies line (len bytes, no terminator added) with a dst of size bytes; both buffers are exactly
   their size, so ASan sees any byte past them. */
static void copy_is(const char *line, size_t len, size_t size, const char *want, int want_cut, const char *what)
{
    char *src = malloc(len), *dst = malloc(size);
    memcpy(src, line, len);
    memset(dst, 'Z', size);
    int cut = boot_args_copy(dst, size, src);
    expect(cut == want_cut && memchr(dst, 0, size) && strcmp(dst, want) == 0, what);
    free(src);
    free(dst);
}

static void case_copy(void)
{
    char line[400], want[200];
    copy_is("loglevel=debug", 15, BOOT_ARGS_SIZE, "loglevel=debug", 0, "a short line is copied whole");
    copy_is("", 1, BOOT_ARGS_SIZE, "", 0, "an empty line stays empty");
    copy_is("", 1, 1, "", 0, "a one-byte buffer takes an empty line");
    copy_is("abc", 3, 1, "", 1, "a one-byte buffer cuts any other line");
    char none = 'Z';
    expect(boot_args_copy(&none, 0, "abc") == 1 && none == 'Z', "a zero-byte buffer is cut and left alone");

    /* exactly 127 bytes and the NUL: fits */
    memset(line, 'a', 127);
    line[127] = 0;
    copy_is(line, 128, BOOT_ARGS_SIZE, line, 0, "127 bytes and the NUL fit");

    /* 128 bytes without a NUL in reach: the last word goes */
    memset(line, 'a', 128);
    memcpy(line, "loglevel=2 ", 11);
    strcpy(want, "loglevel=2 ");
    copy_is(line, 128, BOOT_ARGS_SIZE, want, 1, "a long line is cut and the cut word dropped");

    /* "loglevel=3x" cut right after the 3 must not become "loglevel=3" */
    memset(line, 'a', 200);
    memcpy(line + 116, " loglevel=3x", 12);
    line[200] = 0;
    memcpy(want, line, 117);
    want[117] = 0;
    copy_is(line, 201, BOOT_ARGS_SIZE, want, 1, "a word cut at byte 127 is dropped, not shortened");
    struct boot_args args;
    boot_args_parse(want, &args);
    expect(args.loglevel == -1, "so loglevel=3x cut after the 3 sets nothing");

    /* the cut falls on a space: every word before it stays */
    memset(line, 'a', 200);
    memcpy(line + 116, " loglevel=1 b", 13);
    line[200] = 0;
    memcpy(want, line, 127);
    want[127] = 0;
    copy_is(line, 201, BOOT_ARGS_SIZE, want, 1, "a cut on a space keeps the words before it");
    boot_args_parse(want, &args);
    expect(args.loglevel == KLOG_WARN, "so the loglevel=1 right before the cut counts");

    /* one long word: nothing stays */
    memset(line, 'a', 300);
    line[300] = 0;
    copy_is(line, 301, BOOT_ARGS_SIZE, "", 1, "a single word longer than the buffer is dropped");

    copy_is("loglevel=debug\001x", 17, BOOT_ARGS_SIZE, "", 1, "a control byte ends the line and drops its word");
    copy_is("a loglevel=1\tb", 15, BOOT_ARGS_SIZE, "a ", 1, "a tab is not a separator");
    copy_is("a b\377", 5, BOOT_ARGS_SIZE, "a ", 1, "a byte above 0x7E ends the line");
    copy_is("a \nloglevel=3", 14, BOOT_ARGS_SIZE, "a ", 1, "a newline ends the line before the next word");
}

/* ---- init ---- */

#define LOW_BASE 0x10000u
#define LOW_SIZE 0x3000u   /* two pages to use, the third one unmapped */

static uint32_t *put_mbi(uint32_t at, uint32_t flags, uint32_t cmdline)
{
    uint32_t *mbi = (uint32_t *)(uintptr_t)at;
    mbi[MULTIBOOT_INFO_FLAGS] = flags;
    mbi[MULTIBOOT_INFO_CMDLINE_FIELD] = cmdline;
    return mbi;
}

static void init_run(uint32_t info)
{
    level_now = -1;
    level_sets = warns = 0;
    initcall_debug = 0;
    multiboot_info_addr = info;
    boot_args_init();
}

static void case_init(void)
{
    char *low = mmap((void *)(uintptr_t)LOW_BASE, LOW_SIZE, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    expect(low == (char *)(uintptr_t)LOW_BASE, "low memory for a Multiboot information is mapped");
    if (low != (char *)(uintptr_t)LOW_BASE)
    {
        return;
    }
    char *guard = low + 0x2000;
    expect(mprotect(guard, 0x1000, PROT_NONE) == 0, "the page after it is unmapped");
    const uint32_t line_at = LOW_BASE + 0x100;
    const uint32_t all_flags = 0x24F;   /* what QEMU gives: mem, boot device, cmdline, mods, mmap, name */

    init_run(0);
    expect(level_sets == 0 && warns == 0, "no Multiboot information (boot sector): the level stays");

    strcpy(low + 0x100, "bin/kernel.bin loglevel=debug");
    put_mbi(LOW_BASE, all_flags & ~MULTIBOOT_INFO_CMDLINE, line_at);
    init_run(LOW_BASE);
    expect(level_sets == 0 && warns == 0, "flags bit 2 clear: the cmdline field is not used");

    put_mbi(LOW_BASE, all_flags, 0);
    init_run(LOW_BASE);
    expect(level_sets == 0 && warns == 0, "cmdline 0: nothing is read");

    put_mbi(LOW_BASE, all_flags, line_at);
    init_run(LOW_BASE);
    expect(level_sets == 1 && level_now == KLOG_DEBUG && warns == 0, "QEMU's line sets the level");

    strcpy(low + 0x100, "loglevel=warn");
    init_run(LOW_BASE);
    expect(level_sets == 1 && level_now == KLOG_WARN && warns == 0, "GRUB's line (no path word) sets the level");

    strcpy(low + 0x100, "loglevel=bogus");
    init_run(LOW_BASE);
    expect(level_sets == 0 && warns == 1, "a bad value keeps the level and warns once");

    strcpy(low + 0x100, "bin/kernel.bin ");
    init_run(LOW_BASE);
    expect(level_sets == 0 && warns == 0 && initcall_debug == 0, "no arguments: no change, no warning");

    strcpy(low + 0x100, "bin/kernel.bin initcall_debug");
    init_run(LOW_BASE);
    if (IS_ENABLED(CONFIG_INITCALL_DEBUG))
    {
        expect(initcall_debug == 1 && warns == 0 && level_sets == 0, "initcall_debug turns on initcall debugging");
    }
    else
    {
        expect(initcall_debug == 0 && warns == 1 && level_sets == 0, "initcall_debug warns once in a build without it");
    }

    strcpy(low + 0x100, "bin/kernel.bin strace=trctest.elf");
#if IS_ENABLED(CONFIG_SYSCALL_TRACE)
    memset(boot_args_strace, 0, sizeof(boot_args_strace));
    init_run(LOW_BASE);
    expect(strcmp(boot_args_strace, "trctest.elf") == 0 && warns == 0, "strace= names the program the tracer follows");
    strcpy(low + 0x100, "strace=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
    memset(boot_args_strace, 0, sizeof(boot_args_strace));
    init_run(LOW_BASE);
    expect(boot_args_strace[0] == 0 && warns == 1, "a name that is too long names nothing and warns once");
#else
    // a build without the tracer has no boot_args_strace
    init_run(LOW_BASE);
    expect(warns == 1, "strace= warns once in a build without the tracer");
    strcpy(low + 0x100, "strace=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
    init_run(LOW_BASE);
    expect(warns == 1, "a name that is too long warns once");
#endif

    // ata_slow= sets the test hook in a test build, and warns once (a bad value too) in a build without it
    strcpy(low + 0x100, "bin/kernel.bin ata_slow=1500");
#if IS_ENABLED(CONFIG_TEST_HOOKS)
    ata_slow_kcycles = 0;
    init_run(LOW_BASE);
    expect(ata_slow_kcycles == 1500 && warns == 0, "ata_slow= sets the hook that slows every ATA pause");
    strcpy(low + 0x100, "ata_slow=1500 ata_slow=x");
    init_run(LOW_BASE);
    expect(ata_slow_kcycles == 1500 && warns == 1, "a bad ata_slow= keeps the last good value and warns once");
    strcpy(low + 0x100, "ata_slow=0");
    ata_slow_kcycles = 0;
    init_run(LOW_BASE);
    expect(ata_slow_kcycles == 0 && warns == 1, "ata_slow=0 changes nothing and warns once");
#else
    init_run(LOW_BASE);
    expect(warns == 1, "ata_slow= warns once in a build without the hook");
#endif

    /* 128 bytes, no NUL, right before the unmapped page: a read of byte 129 would fault */
    char *edge = guard - BOOT_ARGS_SIZE;
    memset(edge, 'a', BOOT_ARGS_SIZE);
    memcpy(edge, "loglevel=2 ", 11);
    put_mbi(LOW_BASE, all_flags, (uint32_t)(uintptr_t)edge);
    init_run(LOW_BASE);
    expect(level_sets == 1 && level_now == KLOG_INFO && warns == 1, "a long line is read no further than 128 bytes");

    /* the information itself right before the unmapped page: 20 bytes are read, no more */
    strcpy(low + 0x100, "loglevel=1");
    uint32_t info_edge = (uint32_t)(uintptr_t)(guard - 20);
    put_mbi(info_edge, all_flags, line_at);
    init_run(info_edge);
    expect(level_sets == 1 && level_now == KLOG_WARN, "the information is read no further than its cmdline field");

    /* addresses whose bytes would pass 4 GiB: unmapped on the host, so a read would end the case */
    put_mbi(LOW_BASE, all_flags, 0xFFFFFFF0u);
    init_run(LOW_BASE);
    expect(level_sets == 0 && warns == 0, "a cmdline whose 128 bytes pass 4 GiB is not read");
    put_mbi(LOW_BASE, all_flags, UINT32_MAX - (BOOT_ARGS_SIZE - 1) + 1);
    init_run(LOW_BASE);
    expect(level_sets == 0, "nor one that ends one byte past 4 GiB");
    init_run(0xFFFFFFF0u);
    expect(level_sets == 0 && warns == 0, "an information pointer whose 20 bytes pass 4 GiB is not read");
}

/* ---- random ---- */

static uint64_t rng;

static uint32_t next(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return (uint32_t)(rng >> 16);
}

/* The model: split on spaces with strtok, the last valid loglevel= word wins, any initcall_debug word
   turns on initcall debugging. */
static void model(const char *line, int *level, int *bad, int *initcalls)
{
    static const char *const values[] = { "err", "warn", "info", "debug", "0", "1", "2", "3" };
    char *copy = strdup(line), *save = 0, *tok;
    *level = -1;
    *bad = 0;
    *initcalls = 0;
    for (tok = strtok_r(copy, " ", &save); tok; tok = strtok_r(0, " ", &save))
    {
        if (strcmp(tok, "initcall_debug") == 0)
        {
            *initcalls = 1;
        }
        if (strncmp(tok, "loglevel=", 9) != 0)
        {
            continue;
        }
        int found = -1;
        for (int v = 0; v < 8; v++)
        {
            if (strcmp(tok + 9, values[v]) == 0)
            {
                found = v % 4;
            }
        }
        if (found < 0)
        {
            (*bad)++;
        }
        else
        {
            *level = found;
        }
    }
    free(copy);
}

static void random_line(char *buf, size_t size)
{
    static const char *const pieces[] = {
        "loglevel=", "loglevel=", "err", "warn", "info", "debug", "0", "1", "2", "3", "4", "bogus",
        " ", " ", " ", "  ", "bin/kernel.bin", "\"", "x=", "LOGLEVEL=", "=", "loglevel", " initcall_debug",
        "initcall_debug ",
    };
    size_t at = 0;
    int raw = next() % 8 == 0;   /* now and then any byte at all */
    while (at < size)
    {
        uint32_t r = next() % 32;
        if (r < sizeof(pieces) / sizeof(pieces[0]))
        {
            size_t n = strlen(pieces[r]);
            if (n > size - at)
            {
                n = size - at;
            }
            memcpy(buf + at, pieces[r], n);
            at += n;
        }
        else if (raw && r == 31)
        {
            buf[at++] = (char)(next() & 0xFF);
        }
        else
        {
            buf[at++] = (char)(0x20 + next() % 95);
        }
    }
    if (next() % 2)
    {
        buf[next() % size] = 0;   /* a NUL somewhere; else none in reach */
    }
}

static int printable(unsigned char c)
{
    return c >= 0x20 && c <= 0x7E;
}

static void case_random(void)
{
    int bad_lines = 0;
    for (uint32_t n = 1; n <= 10000; n++)
    {
        rng = 0x9E3779B97F4A7C15ull * n + 1;
        size_t size = next() % 4 ? BOOT_ARGS_SIZE : 1 + next() % BOOT_ARGS_SIZE;
        char *src = malloc(size), *dst = malloc(size);
        random_line(src, size);
        memset(dst, 'Z', size);
        int cut = boot_args_copy(dst, size, src);

        int ok = 1;
        char *end = memchr(dst, 0, size);
        size_t m = end ? (size_t)(end - dst) : size;
        ok &= end != 0;
        for (size_t i = 0; ok && i < m; i++)
        {
            ok &= printable((unsigned char)dst[i]) && dst[i] == src[i];
        }
        /* where the copy must stop: the first byte that isn't printable, at most size - 1 */
        size_t k = 0;
        while (k < size - 1 && printable((unsigned char)src[k]))
        {
            k++;
        }
        if (ok && src[k] == 0)
        {
            ok &= cut == 0 && m == k;
        }
        else if (ok)
        {
            size_t want = k;
            if (src[k] != ' ')
            {
                char *space = memrchr(src, ' ', k);
                want = space ? (size_t)(space - src) + 1 : 0;
            }
            ok &= cut == 1 && m == want;
        }
        if (ok)
        {
            struct boot_args args;
            int level, bad, initcalls;
            boot_args_parse(dst, &args);
            model(dst, &level, &bad, &initcalls);
            ok &= args.loglevel == level && args.bad_loglevel == bad && args.initcall_debug == initcalls;
        }
        if (!ok && bad_lines++ < 5)
        {
            printf("  seed %u: size %zu, copy cut %d, kept \"%.*s\"\n", n, size, cut, (int)m, dst);
        }
        checks++;
        failed += !ok;
        free(src);
        free(dst);
    }
}

int main(int argc, char **argv)
{
    static const struct
    {
        const char *name;
        void (*run)(void);
    } cases[] = {
        { "parse", case_parse }, { "copy", case_copy }, { "init", case_init }, { "random", case_random },
    };
    int total_failed = 0, total = 0;
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        int wanted = argc < 2;
        for (int a = 1; a < argc; a++)
        {
            wanted |= strcmp(argv[a], cases[i].name) == 0;
        }
        if (!wanted)
        {
            continue;
        }
        total++;
        fflush(0);
        pid_t pid = fork();
        if (pid == 0)
        {
            alarm(60);
            cases[i].run();
            printf("  %s: %d checks, %d failed\n", cases[i].name, checks, failed);
            fflush(0);
            _exit(failed ? 1 : 0);
        }
        int status = 0;
        if (pid < 0 || waitpid(pid, &status, 0) != pid)
        {
            printf("  FAIL %s: could not run the case\n", cases[i].name);
            total_failed++;
        }
        else if (WIFSIGNALED(status))
        {
            printf("  FAIL %s: stopped by signal %d\n", cases[i].name, WTERMSIG(status));
            total_failed++;
        }
        else if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
        {
            printf("  FAIL %s: exit status %d\n", cases[i].name, WEXITSTATUS(status));
            total_failed++;
        }
    }
    printf("boot-args host check: %d of %d cases failed\n", total_failed, total);
    return total_failed ? 1 : 0;
}
