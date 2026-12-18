/*
 * Disk I/O probe for scripts/tests/disk-irq.sh (only copied into test images). Reports on the debug
 * log (tap.h); every mode ends with the plan and returns 0 when every check passed. No large
 * globals: the loader doesn't map .bss, the buffers come from malloc.
 *
 * diskirq.elf load <command> <min ticks> <min interrupts>
 *     Starts <command> (a program file, big enough that the kernel needs a while to read it) with
 *     syscall 7 and times the call with the tick syscall: "# load starts 1" right before it, then
 *     "# load ticks <n>" and "# load irq14 <n>" (the growth of IRQ 14's counter, syscall 34) after
 *     it, and the results: at least <min ticks> ticks passed during it (the timer ran while the
 *     kernel waited for the drive) and IRQ 14's counter grew by at least <min interrupts>.
 *
 * diskirq.elf write <file> <kib>
 *     Writes <kib> KiB of a fixed byte pattern (pattern() below) to <file> in 4 KiB calls, closes it,
 *     reads it back in 4 KiB calls and compares; one result for the write, one for the read back.
 *     The script compares the file on the image with the same pattern.
 *
 * diskirq.elf readerr <file> <other>
 *     <file> has a sector that the drive fails to read (the test sets that up with QEMU's blkdebug,
 *     once). Reads it in 4 KiB calls: some call must return -EIO. Then reads <other> completely and
 *     correctly (the system and the file system still work).
 *
 * diskirq.elf writeerr <file> <other>
 *     The drive fails one write sector (blkdebug, once). Writes <file> in 4 KiB calls: some call
 *     (or the open) must return -EIO. Then reads <other> completely and correctly.
 */
#include "rorthox.h"
#include "stdlib.h"
#include "string.h"
#include "status.h"
#include "config.h"
#include "tap.h"

#define CALL_BYTES 4096
// A failing sector must come back as -EIO as soon as the drive reports it. A drive that doesn't answer
// takes at least 10 s (1,000 ticks at 100 Hz) to be given up on, so a failure that takes longer than
// this was not seen when the drive showed it.
#define PROMPT_TICKS 500
// The buffer for the calls, then the path for open: the kernel reads RORTHOX_MAX_PATH bytes from the
// path pointer, which must all be user memory (a path near the end of the stack would not be).
#define IO_BYTES (CALL_BYTES + RORTHOX_MAX_PATH)

static uint8_t pattern(uint32_t i)
{
    return (uint8_t)(i * 131u + (i >> 8) * 7u + 3u);
}

// Opens 0:/<name>, building the path behind the call buffer.
static int open_named(uint8_t *buf, const char *name, int mode)
{
    char *path = (char *)buf + CALL_BYTES;
    strcpy(path, "0:/");
    strncpy(path + 3, name, RORTHOX_MAX_PATH - 3);
    return rorthox_open(path, mode);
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

static int load(const char *command, uint32_t min_ticks, uint32_t min_irqs)
{
    uint32_t before[RORTHOX_IRQ_LINES];
    uint32_t after[RORTHOX_IRQ_LINES];
    rorthox_irq_counts(before, sizeof(before));
    tap_note("load starts", 1);
    uint32_t t0 = rorthox_get_ticks();
    // The call returns to this program only once the new program has been loaded and this task is
    // scheduled again (the kernel switches to the new program inside the call).
    rorthox_system_run(command);
    uint32_t t1 = rorthox_get_ticks();
    rorthox_irq_counts(after, sizeof(after));
    tap_note("load ticks", (int)(t1 - t0));
    tap_note("load irq14", (int)(after[14] - before[14]));
    tap_ok(t1 - t0 >= min_ticks, "the timer kept running while the program was read from the disk");
    tap_ok(after[14] - before[14] >= min_irqs, "the disk interrupt (IRQ 14) was counted");
    return tap_done();
}

// Writes bytes [0, total) of the pattern to <path> in CALL_BYTES calls. Returns the first error or 0.
static int write_file(const char *name, uint8_t *buf, uint32_t total)
{
    int fd = open_named(buf, name, RORTHOX_FILE_WRITE);
    if (fd < 0)
    {
        return fd;
    }
    int first_error = 0;
    for (uint32_t at = 0; at < total && !first_error; at += CALL_BYTES)
    {
        for (uint32_t i = 0; i < CALL_BYTES; i++)
        {
            buf[i] = pattern(at + i);
        }
        int n = rorthox_write(fd, buf, CALL_BYTES);
        if (n != CALL_BYTES)
        {
            first_error = n < 0 ? n : -EIO;
        }
    }
    int closed = rorthox_close(fd);
    return first_error ? first_error : closed;
}

// Reads <path> in CALL_BYTES calls. Returns the bytes read, or the first error; *wrong is the
// number of bytes that differ from the pattern.
static int read_file(const char *name, uint8_t *buf, uint32_t *wrong)
{
    int fd = open_named(buf, name, RORTHOX_FILE_READ);
    if (fd < 0)
    {
        return fd;
    }
    int total = 0;
    *wrong = 0;
    for (;;)
    {
        int n = rorthox_read(fd, buf, CALL_BYTES);
        if (n < 0)
        {
            total = n;
            break;
        }
        if (n == 0)
        {
            break;
        }
        for (int i = 0; i < n; i++)
        {
            *wrong += buf[i] != pattern((uint32_t)total + (uint32_t)i);
        }
        total += n;
    }
    rorthox_close(fd);
    return total;
}

static int write_mode(const char *path, uint32_t kib)
{
    uint8_t *buf = malloc(IO_BYTES);
    if (!buf)
    {
        return 1;
    }
    uint32_t wrong = 0;
    int res = write_file(path, buf, kib * 1024);
    tap_note("write result", res);
    tap_ok(res == 0, "the file was written in 4 KiB calls");
    int got = read_file(path, buf, &wrong);
    tap_note("read back", got);
    tap_ok(got == (int)(kib * 1024) && wrong == 0, "the file reads back as written");
    free(buf);
    return tap_done();
}

static int readerr_mode(const char *path, const char *other)
{
    uint8_t *buf = malloc(IO_BYTES);
    if (!buf)
    {
        return 1;
    }
    uint32_t wrong = 0;
    uint32_t t0 = rorthox_get_ticks();
    int res = read_file(path, buf, &wrong);
    uint32_t took = rorthox_get_ticks() - t0;
    tap_note("read result", res);
    tap_note("read ticks", (int)took);
    tap_ok(res == -EIO, "reading the file with a failing sector returns -EIO");
    tap_ok(took < PROMPT_TICKS, "the failure was taken when the drive showed it, not at a deadline");
    int got = read_file(other, buf, &wrong);
    tap_note("other read", got);
    tap_ok(got > 0 && wrong == 0, "another file reads correctly afterwards");
    free(buf);
    return tap_done();
}

static int writeerr_mode(const char *path, const char *other)
{
    uint8_t *buf = malloc(IO_BYTES);
    if (!buf)
    {
        return 1;
    }
    uint32_t wrong = 0;
    uint32_t t0 = rorthox_get_ticks();
    int res = write_file(path, buf, 64 * 1024);
    uint32_t took = rorthox_get_ticks() - t0;
    tap_note("write result", res);
    tap_note("write ticks", (int)took);
    tap_ok(res == -EIO, "writing with a failing sector returns -EIO");
    tap_ok(took < PROMPT_TICKS, "the failure was taken when the drive showed it, not at a deadline");
    int got = read_file(other, buf, &wrong);
    tap_note("other read", got);
    tap_ok(got > 0 && wrong == 0, "another file reads correctly afterwards");
    free(buf);
    return tap_done();
}

int main(int argc, char **argv)
{
    if (argc == 5 && strncmp(argv[1], "load", 5) == 0)
    {
        return load(argv[2], number(argv[3]), number(argv[4]));
    }
    if (argc == 4 && strncmp(argv[1], "write", 6) == 0)
    {
        return write_mode(argv[2], number(argv[3]));
    }
    if (argc == 4 && strncmp(argv[1], "readerr", 8) == 0)
    {
        return readerr_mode(argv[2], argv[3]);
    }
    if (argc == 4 && strncmp(argv[1], "writeerr", 9) == 0)
    {
        return writeerr_mode(argv[2], argv[3]);
    }
    print("diskirq: usage diskirq.elf load <command> <ticks> <irqs> | write|readerr|writeerr <a> <b>\n");
    return 1;
}
