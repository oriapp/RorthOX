/*
 * Probe for scripts/tests/disk-concurrency.sh (only copied into that test's image): several tasks
 * use the disk and the file system at the same time. The programs the test starts itself ("main"
 * modes) write the TAP results (tap.h); the programs they start write only notes and end with
 * status 0 when their own work was right, because two programs can't share one numbered plan.
 * A note is "# <words> <number>", read by the script. No large globals: the loader doesn't map
 * .bss, the buffers come from malloc.
 *
 * diskconc.elf load <file> <mode>
 *     Starts "<file> <mode>" (<file> is this program padded to megabytes, which the kernel reads
 *     whole inside the call) and times that call with the tick syscall: "# load ticks <n>". Ends
 *     with status 0 if it started.
 * diskconc.elf ticker <span> <file>
 *     main. Sleeps 20 ms in a loop for <span> ticks; after its first wake-up it starts "load <file> quit".
 *     "# ticker gap <n>": the longest time between two of its wake-ups in ticks, "# ticker wakes
 *     <n>": how often it woke.
 * diskconc.elf spin <limit> <file>
 *     main. Starts "load <file> quit" with spawn and then runs without ever sleeping (a task that is
 *     always ready to run) until that program has ended, or <limit> ticks have passed. The load
 *     takes as long as the host lets QEMU's disk threads run, so the spinner follows it, not a clock.
 *     "# spin begin 1" comes once the loader is started: from there on every disk wait is the loader's.
 *
 * diskconc.elf writers <file a> <file b> <kib>
 *     main. Starts "writer <a> 1 <kib>", then does what that does with <b> and seed 2.
 * diskconc.elf writer <file> <seed> <kib>
 *     Writes <kib> KiB of the pattern of <seed> to <file> in 4 KiB calls, then reads it back and
 *     compares. Notes "# writer <seed> ticks <n>" (open, the calls and close), "... slowest <n>" (the
 *     longest single call), "... wrote <n>" (0 or the first error) and "... wrong <n>" (the bytes
 *     that differ when read back).
 *
 * diskconc.elf loaders <file> <n>
 *     main. Starts "load <file> hold" (the kernel reads the big file inside that call, a long time in
 *     which it waits for the drive, and the program then lives for a while), then starts "quit" <n>
 *     times itself.
 * diskconc.elf quit                  ends at once with status 0.
 * diskconc.elf holders <k>
 *     main. Starts "hold" <k> times, so <k> programs live at once: every start must succeed, and
 *     one more is refused.
 * diskconc.elf hold                  sleeps for 3 s and ends with status 0.
 *
 * diskconc.elf crashers <kib>
 *     main. Starts "writer w.bin 3 <kib>" and then three pairs of "short exit" and "short fault"
 *     programs (files x0.bin, f0.bin, x1.bin ...). Each start loads this program from the disk
 *     while the writer writes, so the short ones end while it holds the lock or waits for it in
 *     all likelihood; nothing makes that certain.
 * diskconc.elf short exit|fault <file> <seed>
 *     Opens <file> for writing, writes 8 KiB of the pattern of <seed>, then ends, or fails with a
 *     page fault, with the file still open.
 */
#include "rorthox.h"
#include "stdlib.h"
#include "string.h"
#include "status.h"
#include "config.h"
#include "tap.h"

#define CALL_BYTES 4096
// The buffer for the calls, then the path for open: the kernel reads RORTHOX_MAX_PATH bytes from the
// path pointer, which must all be user memory (a path near the end of the stack would not be).
#define IO_BYTES (CALL_BYTES + RORTHOX_MAX_PATH)
#define ARG_NONE ((const char *)0)

static uint8_t pattern(uint32_t seed, uint32_t i)
{
    return (uint8_t)(i * 131u + (i >> 8) * 7u + 3u + seed * 17u);
}

static uint32_t number(const char *s)
{
    uint32_t n = 0;
    while (*s >= '0' && *s <= '9')
    {
        n = n * 10 + (uint32_t)(*s++ - '0');
    }
    return n;
}

static bool is(const char *word, const char *expected)
{
    return strncmp(word, expected, (int)strlen(expected) + 1) == 0;
}

static void append(char *to, const char *text)
{
    strcpy(to + strlen(to), text);
}

// Starts "diskconc.elf <mode> [<a> [<b> [<c>]]]". Negative: the kernel refused the start.
static int start(const char *mode, const char *a, const char *b, const char *c)
{
    char command[160];
    const char *words[3] = {a, b, c};
    strcpy(command, "diskconc.elf ");
    append(command, mode);
    for (int i = 0; i < 3 && words[i]; i++)
    {
        append(command, " ");
        append(command, words[i]);
    }
    return rorthox_system_run(command);
}

// A note "<what> <seed> <rest>" for one of several programs that run the same code.
static void seed_note(uint32_t seed, const char *rest, int value)
{
    char text[48];
    strcpy(text, "writer ");
    append(text, itoa((int)seed));
    append(text, " ");
    append(text, rest);
    tap_note(text, value);
}

// Opens 0:/<name>, building the path behind the call buffer.
static int open_named(uint8_t *buf, const char *name, int mode)
{
    char *path = (char *)buf + CALL_BYTES;
    strcpy(path, "0:/");
    strncpy(path + 3, name, RORTHOX_MAX_PATH - 3);
    return rorthox_open(path, mode);
}

// Writes <calls> 4 KiB calls of the pattern. Returns the first error or 0.
static int write_calls(uint8_t *buf, int fd, uint32_t seed, uint32_t calls, uint32_t *slowest)
{
    for (uint32_t call = 0; call < calls; call++)
    {
        for (uint32_t i = 0; i < CALL_BYTES; i++)
        {
            buf[i] = pattern(seed, call * CALL_BYTES + i);
        }
        uint32_t t0 = rorthox_get_ticks();
        int n = rorthox_write(fd, buf, CALL_BYTES);
        uint32_t took = rorthox_get_ticks() - t0;
        if (slowest && took > *slowest)
        {
            *slowest = took;
        }
        if (n != CALL_BYTES)
        {
            return n < 0 ? n : -EIO;
        }
    }
    return 0;
}

static int writer(const char *name, uint32_t seed, uint32_t kib)
{
    uint8_t *buf = malloc(IO_BYTES);
    if (!buf)
    {
        return 1;
    }
    uint32_t slowest = 0;
    uint32_t t0 = rorthox_get_ticks();
    int fd = open_named(buf, name, RORTHOX_FILE_WRITE);
    int res = fd < 0 ? fd : write_calls(buf, fd, seed, kib / 4, &slowest);
    if (fd >= 0 && rorthox_close(fd) < 0 && res == 0)
    {
        res = -EIO;
    }
    seed_note(seed, "ticks", (int)(rorthox_get_ticks() - t0));
    seed_note(seed, "slowest", (int)slowest);
    seed_note(seed, "wrote", res);

    uint32_t wrong = 0xFFFFFFFFu;
    fd = open_named(buf, name, RORTHOX_FILE_READ);
    if (fd >= 0)
    {
        uint32_t total = 0;
        int n;
        wrong = 0;
        while ((n = rorthox_read(fd, buf, CALL_BYTES)) > 0)
        {
            for (int i = 0; i < n; i++)
            {
                wrong += buf[i] != pattern(seed, total + (uint32_t)i);
            }
            total += (uint32_t)n;
        }
        wrong += total != kib * 1024 || n < 0;
        rorthox_close(fd);
    }
    seed_note(seed, "wrong", (int)wrong);
    free(buf);
    return res == 0 && wrong == 0 ? 0 : 1;
}

static int writers(const char *a, const char *b, const char *kib)
{
    int started = start("writer", a, "1", kib);
    int status = writer(b, 2, number(kib));
    tap_ok(started >= 0, "the first writer started");
    tap_ok(status == 0, "the second writer wrote its file and read it back");
    return tap_done();
}

// The loader: starts <file> and times the call. The kernel reads the whole file inside the call.
static int load(const char *file, const char *mode)
{
    char command[RORTHOX_MAX_PATH + 16];
    strcpy(command, file);
    append(command, " ");
    append(command, mode);
    uint32_t t0 = rorthox_get_ticks();
    int res = rorthox_system_run(command);
    tap_note("load ticks", (int)(rorthox_get_ticks() - t0));
    return res >= 0 ? 0 : 1;
}

// A task that sleeps in a loop; after its first sleep it starts the loader. A gap between two
// wake-ups is the time it could not run (the start counts: it returns once this task runs again).
static int ticker(uint32_t span, const char *file)
{
    uint32_t first = rorthox_get_ticks();
    uint32_t last = first;
    uint32_t gap = 0;
    uint32_t wakes = 0;
    int started = 0;
    while (last - first < span)
    {
        sleep(20);
        uint32_t now = rorthox_get_ticks();
        gap = now - last > gap ? now - last : gap;
        last = now;
        if (++wakes == 1)
        {
            started = start("load", file, "quit", ARG_NONE);
        }
    }
    tap_note("ticker gap", (int)gap);
    tap_note("ticker wakes", (int)wakes);
    tap_ok(started >= 0, "the loader started");
    tap_ok(wakes > 1, "the ticker woke up again and again");
    return tap_done();
}

// A task that is always ready to run in ring 3 for as long as the loader it started takes (at most
// <limit> ticks). The loader is a child it can poll without sleeping.
static int spinner(uint32_t limit, const char *file)
{
    const char *const words[] = {"diskconc.elf", "load", file, "quit", ARG_NONE};
    int pid = 0;
    int started = rorthox_spawn_line(words, true, &pid);
    if (started == 0)
    {
        tap_note("spin begin", 1); // the test reads the kernel's counters from here on
    }
    uint32_t from = rorthox_get_ticks();
    int status = 0;
    while (started == 0 && rorthox_get_ticks() - from < limit && rorthox_wait(pid, &status, RORTHOX_WAIT_NOHANG) == 0)
    {
    }
    tap_ok(started == 0, "the loader started");
    tap_ok(started == 0 && rorthox_get_ticks() - from < limit, "the spinner ran until the loader ended");
    return tap_done();
}

static int starts(uint32_t n)
{
    int failed = 0;
    for (uint32_t i = 0; i < n; i++)
    {
        failed += start("quit", ARG_NONE, ARG_NONE, ARG_NONE) < 0;
        sleep(10); // the new program runs and ends meanwhile: starts come faster than that otherwise
    }
    return failed;
}

// Starts "load <file>" (which keeps the file system busy for a while) and starts "quit" <n> times meanwhile.
static int loaders(const char *file, const char *n)
{
    int child = start("load", file, "hold", ARG_NONE);
    int failed = starts(number(n));
    tap_note("loaders failed", failed);
    tap_ok(child >= 0, "the big load started");
    tap_ok(failed == 0, "every start of quit succeeded");
    return tap_done();
}

static int holders(uint32_t k)
{
    int failed = 0;
    for (uint32_t i = 0; i < k; i++)
    {
        failed += start("hold", ARG_NONE, ARG_NONE, ARG_NONE) < 0;
    }
    int extra = start("hold", ARG_NONE, ARG_NONE, ARG_NONE);
    tap_note("holders failed", failed);
    tap_ok(failed == 0, "every holder started");
    tap_ok(extra < 0, "one more start was refused (the table is full)");
    return tap_done();
}

static int crashers(const char *kib)
{
    int failed = start("writer", "w.bin", "3", kib) < 0;
    for (int i = 0; i < 3; i++)
    {
        char x[] = "x0.bin";
        char f[] = "f0.bin";
        x[1] = f[1] = (char)('0' + i);
        failed += start("short", "exit", x, "4") < 0;
        failed += start("short", "fault", f, "5") < 0;
    }
    tap_ok(failed == 0, "every program started");
    return tap_done();
}

static int shortlived(bool crash, const char *name, uint32_t seed)
{
    uint8_t *buf = malloc(IO_BYTES);
    if (!buf)
    {
        return 1;
    }
    int fd = open_named(buf, name, RORTHOX_FILE_WRITE);
    if (fd < 0 || write_calls(buf, fd, seed, 2, 0) < 0)
    {
        return 1;
    }
    if (crash)
    {
        *(volatile int *)0 = 1;
    }
    return 0; // the handle stays open
}

int main(int argc, char **argv)
{
    if (argc == 4 && is(argv[1], "load"))
    {
        return load(argv[2], argv[3]);
    }
    if (argc == 4 && is(argv[1], "ticker"))
    {
        return ticker(number(argv[2]), argv[3]);
    }
    if (argc == 4 && is(argv[1], "spin"))
    {
        return spinner(number(argv[2]), argv[3]);
    }
    if (argc == 5 && is(argv[1], "writers"))
    {
        return writers(argv[2], argv[3], argv[4]);
    }
    if (argc == 5 && is(argv[1], "writer"))
    {
        return writer(argv[2], number(argv[3]), number(argv[4]));
    }
    if (argc == 4 && is(argv[1], "loaders"))
    {
        return loaders(argv[2], argv[3]);
    }
    if (argc == 2 && is(argv[1], "quit"))
    {
        return 0;
    }
    if (argc == 3 && is(argv[1], "holders"))
    {
        return holders(number(argv[2]));
    }
    if (argc == 2 && is(argv[1], "hold"))
    {
        sleep(3000);
        return 0;
    }
    if (argc == 3 && is(argv[1], "crashers"))
    {
        return crashers(argv[2]);
    }
    if (argc == 5 && is(argv[1], "short"))
    {
        return shortlived(is(argv[2], "fault"), argv[3], number(argv[4]));
    }
    print("diskconc: usage diskconc.elf load|ticker|spin|writers|writer|loaders|quit|holders|hold|crashers|short ...\n");
    return 1;
}
