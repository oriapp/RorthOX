/*
 * Host check for scripts/tests/klog.sh: the real kernel/klog/klog.c, with stubs for the four things
 * it takes from the rest of the kernel (console_write, the tick counter, irqs_disabled, PANIC) and
 * the real kernel/string/string.c for the formatter. Every case runs in its own process with a
 * time limit, because klog's state is static.
 *
 * The check reads the log only through klog_copy and the console stub, as the rest of the kernel
 * does. klog.c is included, not linked, so vsnprintf can go through a hook that makes a nested
 * klog call or returns what a formatter returns on an error.
 *
 * Cases:
 *   levels   at each console level exactly the lines at or above it reach the console; the ring
 *            gets every level
 *   format   one line is "<L> [<ticks>] <subsys>: <text>\n", the console and the ring get the same
 *            bytes, and the ticks come from the counter
 *   wrap     after the ring wraps it holds the newest lines, each whole and unchanged, no gaps,
 *            at every point of a long run
 *   cut      a long message is cut with "..." to one line of at most KLOG_LINE_MAX bytes and the next
 *            line is intact; short messages are not touched
 *   control  every byte outside 0x20..0x7E is "?" after formatting (a newline in the text, escape
 *            codes, a program path can't start a line of its own), in the ring and on the console
 *   copy     klog_copy: whole lines only, the cursor moves by the bytes returned, an empty read
 *            leaves it, a reader that fell behind jumps to the oldest line, a wild cursor reads
 *            nothing outside the ring
 *   nested   a klog call from inside klog (while formatting, from a console) ends, reaches the
 *            console, and leaves the ring whole
 *   formatter  a formatter that returns -1 or more than the buffer holds writes no half line
 *   irq      klog with interrupts on is a kernel assert
 *
 * Usage: klog [case...]   (no argument: every case)
 * Prints "  <case>: <n> checks, <failed> failed" per case, then "klog host check: <failed> of <n> cases failed".
 */
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include <limits.h>
#include <setjmp.h>
#include "host.h"

int hook_vsnprintf(char *str, size_t size, const char *format, va_list args);
int kernel_vsnprintf(char *str, size_t size, const char *format, va_list args);

#undef vsnprintf
#define vsnprintf hook_vsnprintf
#include "klog/klog.c"
#undef vsnprintf

/* ---- stubs ---- */

#define CONSOLE_CAP (1 << 20)
static char console_out[CONSOLE_CAP];
static size_t console_len;
static void (*console_hook)(void);

void console_write(const char *buf, size_t len)
{
    void (*hook)(void) = console_hook;
    if (console_len + len > CONSOLE_CAP)
    {
        printf("console capture full\n");
        _exit(2);
    }
    for (size_t i = 0; i < len; i++)
    {
        console_out[console_len++] = buf[i];
    }
    if (hook)
    {
        console_hook = 0;
        hook();
    }
}

volatile uint32_t jiffies;
uint32_t pit_get_ticks(void)
{
    return jiffies;
}

static int interrupts_off = 1;
int irqs_disabled(void)
{
    return interrupts_off;
}

static jmp_buf escape;
static int panics;
void PANIC(const char *msg, const char *file, int line)
{
    (void)msg;
    (void)file;
    (void)line;
    panics++;
    longjmp(escape, 1);
}

enum hook_mode { HOOK_NONE, HOOK_NEST, HOOK_FAIL, HOOK_HUGE };
static enum hook_mode hook_mode;

int hook_vsnprintf(char *str, size_t size, const char *format, va_list args)
{
    enum hook_mode mode = hook_mode;
    hook_mode = HOOK_NONE;
    if (mode == HOOK_NEST)
    {
        klog(KLOG_ERR, "nest", "inner");
    }
    int n = kernel_vsnprintf(str, size, format, args);
    if (mode == HOOK_FAIL)
    {
        return -1;
    }
    if (mode == HOOK_HUGE)
    {
        return INT_MAX;
    }
    return n;
}

/* ---- helpers (no C library string functions: the kernel's own are linked) ---- */

static int checks, failed;

static void expect(int ok, const char *what)
{
    checks++;
    if (!ok)
    {
        failed++;
        printf("  FAIL %s\n", what);
    }
}

static size_t len_of(const char *s)
{
    size_t n = 0;
    while (s[n])
    {
        n++;
    }
    return n;
}

static int same(const char *a, size_t alen, const char *b)
{
    size_t blen = len_of(b);
    if (alen != blen)
    {
        return 0;
    }
    for (size_t i = 0; i < alen; i++)
    {
        if (a[i] != b[i])
        {
            return 0;
        }
    }
    return 1;
}

static int ends_with(const char *a, size_t alen, const char *suffix)
{
    size_t n = len_of(suffix);
    return alen >= n && same(a + alen - n, n, suffix);
}

#define MAX_LINES 4096
struct line
{
    const char *s;
    size_t len; /* without the newline */
    char level;
    uint32_t ticks;
    const char *sub;
    size_t sublen;
    const char *text;
    size_t textlen;
};
static struct line lines[MAX_LINES];

/* Splits buf into lines and checks each is "<L> [<ticks>] <subsys>: <text>" of printable ASCII.
 * Returns the line count, or -1 if anything is malformed. */
static int parse(const char *buf, size_t n, struct line *out, int max)
{
    int count = 0;
    size_t i = 0;
    while (i < n)
    {
        size_t start = i;
        while (i < n && buf[i] != '\n')
        {
            if ((unsigned char)buf[i] < 0x20 || (unsigned char)buf[i] > 0x7e)
            {
                return -1;
            }
            i++;
        }
        if (i >= n || count >= max)
        {
            return -1; /* no final newline, or too many lines */
        }
        struct line *l = &out[count++];
        l->s = buf + start;
        l->len = i - start;
        i++;
        const char *p = l->s, *end = l->s + l->len;
        if (l->len < 8 || (p[0] != 'E' && p[0] != 'W' && p[0] != 'I' && p[0] != 'D') || p[1] != ' ' || p[2] != '[')
        {
            return -1;
        }
        l->level = p[0];
        p += 3;
        uint64_t ticks = 0;
        int digits = 0;
        while (p < end && *p >= '0' && *p <= '9')
        {
            ticks = ticks * 10 + (uint64_t)(*p - '0');
            p++;
            digits++;
        }
        if (!digits || ticks > 0xFFFFFFFFu || end - p < 3 || p[0] != ']' || p[1] != ' ')
        {
            return -1;
        }
        l->ticks = (uint32_t)ticks;
        p += 2;
        l->sub = p;
        while (p < end && *p != ':')
        {
            p++;
        }
        if (end - p < 2 || p[1] != ' ')
        {
            return -1;
        }
        l->sublen = (size_t)(p - l->sub);
        l->text = p + 2;
        l->textlen = (size_t)(end - l->text);
    }
    return count;
}

static int console_lines(void)
{
    return console_len ? parse(console_out, console_len, lines, MAX_LINES) : 0;
}

#define RING_COPY_MAX (1 << 17)
static char ring_buf[RING_COPY_MAX];

/* Reads the whole ring through klog_copy from a fresh cursor (0), in chunks that hold several lines. */
static size_t ring_read(void)
{
    uint32_t cursor = 0;
    size_t total = 0;
    for (;;)
    {
        size_t room = RING_COPY_MAX - total;
        if (room > 4096)
        {
            room = 4096;
        }
        uint32_t n = klog_copy(&cursor, ring_buf + total, room);
        if (n == 0 || n > room)
        {
            break;
        }
        total += n;
    }
    return total;
}

static int ring_lines(void)
{
    size_t n = ring_read();
    return n ? parse(ring_buf, n, lines, MAX_LINES) : 0;
}

static void reset_capture(void)
{
    console_len = 0;
}

static int number_after(const struct line *l, const char *key)
{
    size_t k = len_of(key);
    if (l->textlen < k || !same(l->text, k, key))
    {
        return -1;
    }
    int v = 0, digits = 0;
    for (size_t i = k; i < l->textlen && l->text[i] >= '0' && l->text[i] <= '9'; i++)
    {
        v = v * 10 + (l->text[i] - '0');
        digits++;
    }
    return digits ? v : -1;
}

/* "seq <i> " then i % SEQ_PAD letters p: lines from short to longer than the limit before the cut */
#define SEQ_PAD (KLOG_LINE_MAX - 9)
static void log_seq(int i)
{
    char pad[SEQ_PAD];
    int n = i % SEQ_PAD;
    for (int k = 0; k < n; k++)
    {
        pad[k] = 'p';
    }
    pad[n] = 0;
    klog(KLOG_INFO, "wrap", "seq %d %s", i, pad);
}

/* ---- cases ---- */

static void case_levels(void)
{
    const char letters[] = "EWID";
    uint32_t cursor = 0;
    char buf[2048];
    for (int level = 0; level <= 3; level++)
    {
        reset_capture();
        klog_set_console_level(level);
        expect(klog_get_console_level() == level, "the console level reads back");
        klog(KLOG_ERR, "lv", "e");
        klog(KLOG_WARN, "lv", "w");
        klog(KLOG_INFO, "lv", "i");
        klog(KLOG_DEBUG, "lv", "d");
        int n = console_lines();
        expect(n == level + 1, "the console gets the lines at or above its level");
        for (int k = 0; k < n && n == level + 1; k++)
        {
            expect(lines[k].level == letters[k], "the console lines are the most severe ones, in order");
        }
        uint32_t got = klog_copy(&cursor, buf, sizeof(buf));
        int r = parse(buf, got, lines, MAX_LINES);
        expect(r == 4, "the ring got all four levels");
        for (int k = 0; k < r && r == 4; k++)
        {
            expect(lines[k].level == letters[k], "the ring lines are in call order with their levels");
        }
    }

    /* a level outside 0..3 (a bug in a caller) must not index past the letters or break the line */
    klog_set_console_level(100);
    int high = klog_get_console_level();
    klog_set_console_level(-5);
    int low = klog_get_console_level();
    expect(high >= KLOG_ERR && high <= KLOG_DEBUG && low >= KLOG_ERR && low <= KLOG_DEBUG, "the console level stays within the levels");
    klog_set_console_level(KLOG_DEBUG);
    reset_capture();
    klog(99, "lv", "high");
    klog(-3, "lv", "low");
    int n = console_lines();
    expect(n == 2 && same(lines[0].text, lines[0].textlen, "high") && same(lines[1].text, lines[1].textlen, "low"), "a level outside the table still gives whole lines");
}

static void case_format(void)
{
    klog_set_console_level(KLOG_DEBUG);
    jiffies = 12345;
    reset_capture();
    klog(KLOG_INFO, "disk", "found %d sectors, %s", 64, "ok");
    const char *want = "I [12345] disk: found 64 sectors, ok\n";
    expect(same(console_out, console_len, want), "the console line is <L> [<ticks>] <subsys>: <text>");
    size_t n = ring_read();
    expect(same(ring_buf, n, want), "the ring holds the same bytes as the console");
    expect(want[0] != '#', "a log line never starts with #");
    static const uint32_t ticks[] = { 0, 1, 99999, 0xFFFFFFFFu };
    for (unsigned i = 0; i < sizeof(ticks) / sizeof(ticks[0]); i++)
    {
        jiffies = ticks[i];
        reset_capture();
        klog(KLOG_WARN, "t", "x");
        int c = console_lines();
        expect(c == 1 && lines[0].ticks == ticks[i] && lines[0].level == 'W', "the stamp is the counter at the call");
    }
    reset_capture();
    klog(KLOG_ERR, "memory", "%d %s %c%%", -7, "ok", 'z');
    expect(console_lines() == 1 && same(lines[0].text, lines[0].textlen, "-7 ok z%"), "the text is formatted by the kernel's formatter");
}

static void check_ring(int newest, int check_full)
{
    size_t n = ring_read();
    int count = n ? parse(ring_buf, n, lines, MAX_LINES) : 0;
    int ok = count > 0;
    int expected = -1;
    for (int k = 0; ok && k < count; k++)
    {
        int seq = number_after(&lines[k], "seq ");
        if (seq < 0 || (expected >= 0 && seq != expected))
        {
            ok = 0;
            break;
        }
        /* the text is "seq <n> " and n % SEQ_PAD letters p, cut only when the line is longer than the limit */
        size_t digits = 0;
        for (int v = seq; v > 0 || digits == 0; v /= 10)
        {
            digits++;
        }
        size_t pad = (size_t)(seq % SEQ_PAD);
        size_t whole = 4 + digits + 1 + pad;
        size_t prefix = (size_t)(lines[k].text - lines[k].s);
        if (prefix + whole < KLOG_LINE_MAX)
        {
            ok = lines[k].textlen == whole;
        }
        else
        {
            ok = lines[k].textlen < whole && ends_with(lines[k].text, lines[k].textlen, "...");
        }
        expected = seq + 1;
    }
    if (ok)
    {
        ok = expected == newest + 1;
    }
    expect(ok, "the ring is whole lines, in order without gaps, ending at the newest");
    if (check_full)
    {
        expect(n <= KLOG_RING_SIZE, "the ring holds at most its size");
        expect(n > KLOG_RING_SIZE - 2 * KLOG_LINE_MAX, "the ring keeps the newest lines, it does not drop more than it must");
    }
}

static void case_wrap(void)
{
    klog_set_console_level(KLOG_ERR);
    jiffies = 5;
    int total = 3000, first_wrapped = 0;
    for (int i = 0; i < total; i++)
    {
        log_seq(i);
        if (i % 37 == 0 || i > total - 20)
        {
            size_t n = ring_read();
            if (!first_wrapped && n > KLOG_RING_SIZE - 2 * KLOG_LINE_MAX)
            {
                first_wrapped = 1;
            }
            if (i >= 200)
            {
                check_ring(i, 1);
            }
            else
            {
                check_ring(i, 0);
            }
        }
    }
    expect(first_wrapped, "the run did wrap the ring");
    int n = ring_lines();
    expect(n > 0 && number_after(&lines[0], "seq ") > 0, "the oldest lines were dropped");
    expect(n > 0 && number_after(&lines[n - 1], "seq ") == total - 1, "the newest line is there");
    expect(console_len == 0, "lines below the console level stay off the console");
}

/* The last console_len bytes of the ring are what the console got. */
static int ring_ends_with_console(void)
{
    size_t rn = ring_read();
    if (rn < console_len)
    {
        return 0;
    }
    for (size_t i = 0; i < console_len; i++)
    {
        if (ring_buf[rn - console_len + i] != console_out[i])
        {
            return 0;
        }
    }
    return 1;
}

static void case_cut(void)
{
    klog_set_console_level(KLOG_DEBUG);
    jiffies = 0;
    static char big[6000];
    int bad_ring = 0, bad_lines = 0;
    for (int len = 0; len < 5999; len += (len < KLOG_LINE_MAX + 60 ? 1 : 700))
    {
        for (int i = 0; i < len; i++)
        {
            big[i] = 'a' + i % 26;
        }
        big[len] = 0;
        reset_capture();
        klog(KLOG_INFO, "c", "%s", big);
        klog(KLOG_INFO, "c", "after %d", len);
        char want[32];
        snprintf(want, sizeof(want), "after %d", len);
        int n = console_lines();
        /* a line that fits with its newline must be whole, a longer one cut */
        int ok = n == 2 && lines[0].len < KLOG_LINE_MAX && same(lines[1].text, lines[1].textlen, want);
        if (ok && (size_t)(lines[1].text - lines[1].s) + len < KLOG_LINE_MAX)
        {
            ok = same(lines[0].text, lines[0].textlen, big);
        }
        else if (ok)
        {
            ok = ends_with(lines[0].s, lines[0].len, "...") && lines[0].textlen > KLOG_LINE_MAX / 2;
        }
        if (!ok)
        {
            bad_lines++;
            printf("  message length %d: %d lines, the first has %d characters\n", len, n, n > 0 ? (int)lines[0].len : -1);
        }
        bad_ring += !ring_ends_with_console();
    }
    expect(bad_lines == 0, "a message is kept whole when it fits, else cut with ... to one line within the limit, the next line intact");
    expect(bad_ring == 0, "the ring got the same bytes as the console");
}

static void case_control(void)
{
    klog_set_console_level(KLOG_DEBUG);
    jiffies = 7;
    reset_capture();
    klog(KLOG_INFO, "proc", "path=%s", "a\x01\x1b[31m\n# end 0:/x\r\x7f\xff z");
    const char *want = "I [7] proc: path=a??[31m?# end 0:/x??? z\n";
    expect(same(console_out, console_len, want), "control bytes in an argument become ? one for one, on the console");
    size_t n = ring_read();
    expect(same(ring_buf, n, want), "and in the ring");

    reset_capture();
    klog(KLOG_WARN, "a\x1b[2J", "two\nlines\x07");
    expect(console_lines() == 1 && console_out[console_len - 1] == '\n', "a newline, an escape or a bell in the subsystem or the format stays inside one line");
    expect(same(console_out, console_len, "W [7] a?[2J: two?lines?\n"), "they are ? too");

    int bad = 0, printed = 0;
    for (int b = 1; b < 256; b++)
    {
        reset_capture();
        klog(KLOG_INFO, "byte", "%c", b);
        int n2 = console_lines();
        int printable = b >= 0x20 && b <= 0x7e;
        char expected = (char)(printable ? b : '?');
        if (n2 != 1 || lines[0].textlen != 1 || lines[0].text[0] != expected)
        {
            bad++;
        }
        printed++;
    }
    expect(bad == 0 && printed == 255, "every byte value 1..255 gives one line and is itself or ?");
    reset_capture();
    klog(KLOG_INFO, "byte", "%c|", 0);
    int zero_ok = 1;
    for (size_t i = 0; i < console_len; i++)
    {
        if (console_out[i] == 0)
        {
            zero_ok = 0;
        }
    }
    expect(zero_ok && console_out[console_len - 1] == '\n', "a zero byte from the formatter never ends up in the line");
    size_t rn = ring_read();
    int ring_zero = 0;
    for (size_t i = 0; i < rn; i++)
    {
        ring_zero |= ring_buf[i] == 0;
    }
    expect(!ring_zero, "or in the ring");
    expect(ring_lines() > 0, "the ring is still whole lines");
}

static uint32_t copy_all(uint32_t *cursor, char *out, size_t cap)
{
    size_t total = 0;
    for (;;)
    {
        size_t room = cap - total > 4096 ? 4096 : cap - total;
        uint32_t n = klog_copy(cursor, out + total, room);
        if (n == 0 || n > room)
        {
            return (uint32_t)total;
        }
        total += n;
    }
}

static void case_copy(void)
{
    klog_set_console_level(KLOG_ERR);
    jiffies = 1;
    char buf[1024];
    uint32_t cursor = 0;
    expect(klog_copy(&cursor, buf, sizeof(buf)) == 0 && cursor == 0, "an empty ring gives nothing and leaves the cursor");

    klog(KLOG_INFO, "c", "first");
    klog(KLOG_INFO, "c", "second line");
    klog(KLOG_INFO, "c", "third");
    const char *l1 = "I [1] c: first\n", *l2 = "I [1] c: second line\n", *l3 = "I [1] c: third\n";
    size_t n1 = len_of(l1), n2 = len_of(l2), n3 = len_of(l3);

    /* whole lines that fit, never more than len */
    for (size_t i = 0; i < sizeof(buf); i++)
    {
        buf[i] = 'Z';
    }
    uint32_t got = klog_copy(&cursor, buf, n1 + n2 / 2);
    expect(got == n1 && cursor == n1 && same(buf, n1, l1), "len cuts at a line end: only the first line, cursor moved by the bytes");
    int untouched = 1;
    for (size_t i = n1; i < sizeof(buf); i++)
    {
        untouched &= buf[i] == 'Z';
    }
    expect(untouched, "nothing is written past what was returned");
    uint32_t before = cursor;
    expect(klog_copy(&cursor, buf, n2 - 1) == 0 && cursor == before, "a line that doesn't fit is not split, the cursor stays");
    expect(klog_copy(&cursor, buf, 0) == 0 && cursor == before, "len 0 reads nothing");
    got = klog_copy(&cursor, buf, sizeof(buf));
    expect(got == n2 + n3 && cursor == before + n2 + n3 && same(buf, n2, l2) && same(buf + n2, n3, l3), "the rest follows");
    before = cursor;
    expect(klog_copy(&cursor, buf, sizeof(buf)) == 0 && cursor == before, "caught up: nothing, cursor unchanged");
    klog(KLOG_ERR, "c", "fourth");
    got = klog_copy(&cursor, buf, sizeof(buf));
    expect(got == len_of("E [1] c: fourth\n") && same(buf, got, "E [1] c: fourth\n"), "a new line is the next read");
    klog(KLOG_ERR, "c", "fifth");
    got = klog_copy(&cursor, buf, len_of("E [1] c: fifth\n"));
    expect(got == len_of("E [1] c: fifth\n"), "a line that fits exactly is copied");

    /* a reader that fell behind: the ring wrapped past its cursor */
    uint32_t slow = cursor;
    for (int i = 0; i < 1500; i++)
    {
        log_seq(i);
    }
    static char big[RING_COPY_MAX];
    uint32_t start = slow;
    uint32_t total = copy_all(&slow, big, sizeof(big));
    int count = total ? parse(big, total, lines, MAX_LINES) : -1;
    expect(count > 0, "the reader that fell behind gets whole lines from a line start");
    expect(slow - start >= total, "its cursor moved at least by what it got");
    int first = count > 0 ? number_after(&lines[0], "seq ") : -1;
    int last = count > 0 ? number_after(&lines[count - 1], "seq ") : -1;
    expect(first > 0 && last == 1499, "it jumped to the oldest line still in the ring and reads up to the newest");
    int gap = 0;
    for (int k = 1; k < count; k++)
    {
        gap |= number_after(&lines[k], "seq ") != number_after(&lines[k - 1], "seq ") + 1;
    }
    expect(!gap, "without a gap");
    uint32_t fresh = 0, total2 = copy_all(&fresh, big, sizeof(big));
    expect(total2 == total, "a reader that never read gets the same as the one that fell behind");
    before = slow;
    expect(klog_copy(&slow, buf, sizeof(buf)) == 0 && slow == before, "and is then caught up");

    /* wild cursors: ahead of the ring, inside a line, near the counter limit; any answer is whole lines inside the ring */
    uint32_t c0 = 0, all = copy_all(&c0, big, sizeof(big)), oldest = c0 - all;
    uint32_t wild[] = { slow + 1, slow + 20000, oldest + 3, oldest + 1, oldest + all / 2, 0x7FFFFFFFu, 0x80000000u, 0xFFFFFFFFu, 0xFFFFFFF0u };
    int wild_ok = 1;
    for (unsigned i = 0; i < sizeof(wild) / sizeof(wild[0]); i++)
    {
        uint32_t c = wild[i];
        uint32_t n = klog_copy(&c, big, sizeof(big) < 4096 ? sizeof(big) : 4096);
        if (n > 4096 || (n && parse(big, n, lines, MAX_LINES) < 1))
        {
            wild_ok = 0;
        }
    }
    expect(wild_ok, "a cursor outside the ring gives nothing or whole lines, no bytes from outside");
}

static void log_more(void)
{
    klog(KLOG_INFO, "after", "next");
}

static void nest_from_console(void)
{
    klog(KLOG_ERR, "nest", "from console");
}

static void case_nested(void)
{
    klog_set_console_level(KLOG_DEBUG);
    jiffies = 3;
    reset_capture();
    hook_mode = HOOK_NEST;
    klog(KLOG_INFO, "outer", "text");
    int n = console_lines();
    int inner = 0, outer = 0;
    for (int k = 0; k < n; k++)
    {
        inner += same(lines[k].text, lines[k].textlen, "inner");
        outer += same(lines[k].text, lines[k].textlen, "text");
    }
    expect(n == 2 && inner == 1 && outer == 1, "a call made while formatting reaches the console, both lines whole");
    int rn = ring_lines();
    expect(rn == 1 && same(lines[0].text, lines[0].textlen, "text"), "the ring holds only the outer line");
    reset_capture();
    log_more();
    rn = ring_lines();
    expect(rn == 2 && same(lines[1].text, lines[1].textlen, "next"), "klog works as before afterwards, the ring takes lines again");

    reset_capture();
    console_hook = nest_from_console;
    klog(KLOG_INFO, "outer", "again");
    console_hook = 0;
    int from_console = 0;
    n = console_lines();
    for (int k = 0; k < n; k++)
    {
        from_console += same(lines[k].text, lines[k].textlen, "from console");
    }
    expect(n >= 2 && from_console == 1, "a call made by a console reaches the console and ends");
    rn = ring_lines();
    expect(rn >= 3, "the ring is still whole lines");
    log_more();
    int rn2 = ring_lines();
    expect(rn2 == rn + 1 && same(lines[rn2 - 1].text, lines[rn2 - 1].textlen, "next"), "and takes the next line");
}

static void case_formatter(void)
{
    klog_set_console_level(KLOG_DEBUG);
    jiffies = 9;
    for (int mode = HOOK_FAIL; mode <= HOOK_HUGE; mode++)
    {
        reset_capture();
        size_t ring_before = ring_read();
        hook_mode = (enum hook_mode)mode;
        klog(KLOG_INFO, "bad", "value %d", 5);
        klog(KLOG_INFO, "good", "after");
        int n = console_lines();
        expect(n >= 1 && same(lines[n - 1].text, lines[n - 1].textlen, "after"), "the next line is intact");
        int rn = ring_lines();
        expect(rn >= 1 && same(lines[rn - 1].text, lines[rn - 1].textlen, "after"), "and in the ring");
        expect(ring_read() >= ring_before + len_of("I [9] good: after\n"), "the ring grew by whole lines");
        int bad_lines = 0;
        for (int k = 0; k < n; k++)
        {
            bad_lines += lines[k].len >= KLOG_LINE_MAX;
        }
        expect(bad_lines == 0, "no line is longer than the limit");
        expect(n >= 2 && ends_with(lines[n - 2].s, lines[n - 2].len, "..."), "the bad line is marked cut");
    }
    reset_capture();
    klog(KLOG_INFO, "bad", "unsupported %q here");
    klog(KLOG_INFO, "good", "after");
    int n = console_lines();
    expect(n >= 1 && same(lines[n - 1].text, lines[n - 1].textlen, "after"), "an unsupported conversion in the real formatter leaves the next line intact");
    expect(n >= 2 && ends_with(lines[n - 2].s, lines[n - 2].len, "..."), "and the bad line is marked cut");
    expect(ring_lines() >= 1, "and the ring whole");
}

static void case_irq(void)
{
    klog_set_console_level(KLOG_DEBUG);
    panics = 0;
    interrupts_off = 0;
    volatile int after = 0;
    if (setjmp(escape) == 0)
    {
        klog(KLOG_INFO, "irq", "with interrupts on");
        after = 1;
    }
    interrupts_off = 1;
    expect(panics == 1 && after == 0, "klog with interrupts on is an assert failure");
}

int main(int argc, char **argv)
{
    static const struct
    {
        const char *name;
        void (*run)(void);
    } cases[] = {
        { "levels", case_levels }, { "format", case_format },   { "wrap", case_wrap },
        { "cut", case_cut },       { "control", case_control }, { "copy", case_copy },
        { "nested", case_nested }, { "formatter", case_formatter }, { "irq", case_irq },
    };
    int total_failed = 0, total_checks = 0;
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        int wanted = argc < 2;
        for (int a = 1; a < argc; a++)
        {
            int k = 0;
            while (argv[a][k] && argv[a][k] == cases[i].name[k])
            {
                k++;
            }
            wanted |= argv[a][k] == 0 && cases[i].name[k] == 0;
        }
        if (!wanted)
        {
            continue;
        }

        fflush(0);
        pid_t pid = fork();
        if (pid == 0)
        {

            alarm(30);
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
            continue;
        }
        if (WIFSIGNALED(status))
        {
            printf("  FAIL %s: stopped by signal %d\n", cases[i].name, WTERMSIG(status));
            total_failed++;
            total_checks++;
        }
        else if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
        {
            printf("  FAIL %s: exit status %d\n", cases[i].name, WEXITSTATUS(status));
            total_failed++;
            total_checks++;
        }
        else
        {
            total_checks++;
        }
    }
    printf("klog host check: %d of %d cases failed\n", total_failed, total_checks);
    fflush(0);
    return total_failed ? 1 : 0;
}
