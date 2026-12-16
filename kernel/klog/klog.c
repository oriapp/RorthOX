#include <stdarg.h>
#include <stdint.h>
#include "include/kernel/klog.h"
#include "include/kernel/console.h"
#include "include/kernel/assert.h"
#include "include/kernel/sys.h"
#include "include/kernel/time/pit.h"
#include "string/string.h"

/*
 * The kernel log: one line per call, a ring of the newest whole lines, and the consoles.
 * Modelled on Linux printk: a level per line, a console level, a ring a reader walks with a
 * cursor. Everything here runs with IF=0 (I5), so the ring needs no lock.
 */

// Text bytes in a line; the '\n' takes the last of KLOG_LINE_MAX.
#define KLOG_TEXT_MAX (KLOG_LINE_MAX - 1)

static char klog_ring[KLOG_RING_SIZE];
// Byte counters since boot: head is the first byte of the oldest line, tail one past the newest
// line. index = counter % KLOG_RING_SIZE, which stays right across the 2^32 wrap because the
// size divides 2^32.
static uint32_t klog_head;
static uint32_t klog_tail;
static int klog_console_level = KLOG_CONSOLE_LEVEL;
// Set while a line is being formatted and stored. A klog from inside (a console that logs)
// goes to the consoles only, so the ring is never half-written.
static int klog_busy;

_Static_assert((KLOG_RING_SIZE & (KLOG_RING_SIZE - 1)) == 0, "the ring size must divide 2^32");
_Static_assert(KLOG_LINE_MAX < KLOG_RING_SIZE, "a line must fit in the ring");

static int klog_clamp_level(int level)
{
    if (level < KLOG_ERR)
    {
        return KLOG_ERR;
    }
    if (level > KLOG_DEBUG)
    {
        return KLOG_DEBUG;
    }
    return level;
}

void klog_set_console_level(int level)
{
    klog_console_level = klog_clamp_level(level);
}

int klog_get_console_level(void)
{
    return klog_console_level;
}

// Formats a whole line into line[KLOG_LINE_MAX] and returns its length, '\n' included.
static size_t klog_format(char *line, int level, const char *subsys, const char *fmt, va_list args)
{
    static const char letters[] = "EWID";
    // snprintf and vsnprintf keep a terminated prefix and return the length they wanted, or
    // -1 for an unknown conversion; either way the text in line is good up to its NUL.
    int prefix = snprintf(line, KLOG_LINE_MAX, "%c [%u] %s: ", letters[level],
                          (unsigned int)pit_get_ticks(), subsys ? subsys : "?");
    int cut = prefix < 0 || prefix > KLOG_TEXT_MAX;
    if (!cut)
    {
        int text = vsnprintf(line + prefix, KLOG_LINE_MAX - prefix, fmt, args);
        cut = text < 0 || text > KLOG_TEXT_MAX - prefix;
    }

    size_t len = 0;
    while (len < KLOG_TEXT_MAX && line[len])
    {
        len++;
    }
    if (cut)
    {
        if (len > KLOG_TEXT_MAX - 3)
        {
            len = KLOG_TEXT_MAX - 3;
        }
        line[len++] = '.';
        line[len++] = '.';
        line[len++] = '.';
    }
    // After formatting, so neither the subsystem, the format nor an argument can add a
    // control byte, a second line or an escape sequence.
    for (size_t i = 0; i < len; i++)
    {
        unsigned char c = line[i];
        if (c < 0x20 || c > 0x7e)
        {
            line[i] = '?';
        }
    }
    line[len++] = '\n';
    return len;
}

// Drops the oldest whole line.
static void klog_drop_oldest(void)
{
    while (klog_head != klog_tail)
    {
        char c = klog_ring[klog_head % KLOG_RING_SIZE];
        klog_head++;
        if (c == '\n')
        {
            break;
        }
    }
}

static void klog_store(const char *line, size_t len)
{
    while (klog_tail - klog_head + len > KLOG_RING_SIZE)
    {
        klog_drop_oldest();
    }
    for (size_t i = 0; i < len; i++)
    {
        klog_ring[(klog_tail + i) % KLOG_RING_SIZE] = line[i];
    }
    klog_tail += len;
}

void klog(int level, const char *subsys, const char *fmt, ...)
{
    KASSERT(irqs_disabled());
    level = klog_clamp_level(level);

    int nested = klog_busy;
    klog_busy = 1;

    char line[KLOG_LINE_MAX];
    va_list args;
    va_start(args, fmt);
    size_t len = klog_format(line, level, subsys, fmt, args);
    va_end(args);

    if (level <= klog_console_level)
    {
        console_write(line, len);
    }
    if (!nested)
    {
        klog_store(line, len);
        klog_busy = 0;
    }
}

uint32_t klog_copy(uint32_t *cursor, char *out, size_t len)
{
    KASSERT(irqs_disabled());
    if (!cursor || !out)
    {
        return 0;
    }
    // A damaged ring (the panic report reads it after a fault) could make the searches below
    // run for up to 2^32 bytes. A valid one never holds more than KLOG_RING_SIZE.
    if (klog_tail - klog_head > KLOG_RING_SIZE)
    {
        return 0;
    }

    uint32_t pos = *cursor;
    if (pos - klog_head > klog_tail - klog_head)
    {
        // Behind the oldest line (dropped) or past the newest (never valid).
        pos = klog_head;
    }
    else if (pos != klog_head && klog_ring[(pos - 1) % KLOG_RING_SIZE] != '\n')
    {
        // Inside a line: start at the next whole one.
        while (pos != klog_tail && klog_ring[pos % KLOG_RING_SIZE] != '\n')
        {
            pos++;
        }
        if (pos != klog_tail)
        {
            pos++;
        }
    }

    size_t copied = 0;
    while (pos != klog_tail)
    {
        // The ring holds whole lines only, so every line ends in '\n' before the tail. The
        // search still stops at the tail: the panic report reads the ring after a fault, when
        // the kernel's memory may be damaged.
        uint32_t end = pos;
        while (end != klog_tail && klog_ring[end % KLOG_RING_SIZE] != '\n')
        {
            end++;
        }
        if (end == klog_tail)
        {
            break;
        }
        size_t line_len = end - pos + 1;
        if (line_len > len - copied)
        {
            break;
        }
        for (size_t i = 0; i < line_len; i++)
        {
            out[copied + i] = klog_ring[(pos + i) % KLOG_RING_SIZE];
        }
        copied += line_len;
        pos += line_len;
    }
    *cursor = pos;
    return copied;
}

uint32_t klog_copy_cut(uint32_t *cursor, char *out, size_t len)
{
    uint32_t copied = klog_copy(cursor, out, len);
    if (copied || !cursor || !out || !len || klog_tail - klog_head > KLOG_RING_SIZE)
    {
        return copied;
    }

    // klog_copy left *cursor at the start of the next line, or at the tail at the end of the
    // log. A line is there that doesn't fit: copy its first len bytes and skip all of it.
    uint32_t pos = *cursor;
    if (pos - klog_head >= klog_tail - klog_head)
    {
        return 0;
    }
    uint32_t end = pos;
    while (end != klog_tail && klog_ring[end % KLOG_RING_SIZE] != '\n')
    {
        end++;
    }
    if (end == klog_tail)
    {
        return 0;
    }
    for (size_t i = 0; i < len; i++)
    {
        out[i] = klog_ring[(pos + i) % KLOG_RING_SIZE];
    }
    *cursor = end + 1;
    return len;
}
