/*
 * Test program for scripts/tests/klog-read.sh (only copied into test images): syscall 28,
 * klog_read, from ring 3. Every check is a TAP line on the debug log; the status is 0 if all
 * checks passed.
 *
 * The log line format ("<L> [<ticks>] <subsys>: <text>\n") is the one thing it relies on, to
 * tell a whole line from a cut one. It never compares the text of a message.
 */
#include <stdbool.h>
#include "rorthox.h"
#include "stdlib.h"
#include "string.h"
#include "memory.h"
#include "tap.h"
#include "rorthox-config.h"

#define CHUNK 256
#define GUARD 0xA5
// The program loader refuses an empty file, and every refusal is a warning line in the log.
#define REFUSED "EMPTY.BIN"

struct chunk
{
    char text[CHUNK + 16];
    int ret;
    uint32_t cursor;
};

// One call on a guard-filled buffer; the cursor starts at the given value.
static void read_at(struct chunk *c, uint32_t cursor, unsigned int len)
{
    memset(c->text, GUARD, sizeof(c->text));
    c->cursor = cursor;
    c->ret = rorthox_klog_read(&c->cursor, c->text, len);
}

// "<L> [<digits>] " at the start of s.
static bool line_start(const char *s)
{
    if (!(s[0] == 'E' || s[0] == 'W' || s[0] == 'I' || s[0] == 'D') || s[1] != ' ' || s[2] != '[')
    {
        return false;
    }
    int i = 3;
    while (s[i] >= '0' && s[i] <= '9')
    {
        i++;
    }
    return i > 3 && s[i] == ']' && s[i + 1] == ' ';
}

// An info line of subsystem "kernel" (the boot line).
static bool kernel_info(const char *s)
{
    if (s[0] != 'I' || !line_start(s))
    {
        return false;
    }
    int i = 3;
    while (s[i] != ']')
    {
        i++;
    }
    return strncmp(s + i + 2, "kernel: ", 8) == 0;
}

// Every byte from index on is still a guard byte: nothing was written there.
static bool guard_from(const struct chunk *c, int from)
{
    for (int i = from; i < (int)sizeof(c->text); i++)
    {
        if ((unsigned char)c->text[i] != GUARD)
        {
            return false;
        }
    }
    return true;
}

// ret bytes, a NUL right after them, only whole lines, nothing written past the NUL.
static bool whole_lines(const struct chunk *c)
{
    if (c->ret <= 0 || c->ret >= CHUNK || c->text[c->ret] != 0 || (int)strlen(c->text) != c->ret ||
        c->text[c->ret - 1] != '\n')
    {
        return false;
    }
    bool start = true;
    for (int i = 0; i < c->ret; i++)
    {
        if (start && !line_start(c->text + i))
        {
            return false;
        }
        start = c->text[i] == '\n';
    }
    return guard_from(c, c->ret + 1);
}

// The length of the first line in the chunk, '\n' included.
static int first_line(const struct chunk *c)
{
    int i = 0;
    while (i < c->ret && c->text[i] != '\n')
    {
        i++;
    }
    return i + 1;
}

static bool same(const struct chunk *a, const struct chunk *b)
{
    return a->ret > 0 && a->ret == b->ret && a->cursor == b->cursor && memcmp((void *)a->text, (void *)b->text, a->ret) == 0;
}

struct walk
{
    bool ended;   // 0 came back with an empty string
    bool whole;   // every chunk was whole lines
    bool kernel;  // the kernel's boot info line came by
    int lines;
    uint32_t bytes;
    uint32_t end; // the cursor at the end
};

// Reads from cursor 0 with a 256-byte buffer until 0 comes back (or 2000 calls).
static void walk_log(struct walk *w)
{
    struct chunk c;
    memset(w, 0, sizeof(*w));
    w->whole = true;
    uint32_t cursor = 0;
    for (int i = 0; i < 2000 && !w->ended; i++)
    {
        read_at(&c, cursor, CHUNK);
        if (c.ret == 0)
        {
            w->ended = c.text[0] == 0;
            break;
        }
        w->whole = w->whole && whole_lines(&c);
        for (int j = 0; j < c.ret; j++)
        {
            w->kernel = w->kernel || ((j == 0 || c.text[j - 1] == '\n') && kernel_info(c.text + j));
            w->lines += c.text[j] == '\n';
        }
        w->bytes += c.ret;
        cursor = c.cursor;
    }
    w->end = cursor;
}

// The cursor at the end of the log now. Taken again right before a check that compares with
// it, so a line logged since (a refusal, an allocation) doesn't break that check.
static uint32_t log_end(void)
{
    struct walk w;
    walk_log(&w);
    return w.end;
}

// Walks with a tiny buffer: one cut line per call. Returns the calls, -1 if one was not len-1 bytes.
static int walk_cut(unsigned int len, uint32_t *end)
{
    struct chunk c;
    uint32_t cursor = 0;
    int calls = 0;
    for (; calls < 2000; calls++)
    {
        read_at(&c, cursor, len);
        if (c.ret == 0)
        {
            break;
        }
        if (c.ret != (int)len - 1 || c.text[c.ret] != 0 || c.cursor == cursor)
        {
            return -1;
        }
        cursor = c.cursor;
    }
    *end = cursor;
    return calls;
}

// Bad pointers: -EFAULT; lengths below 2: -EINVARG; and the cursor and the buffer as they were.
static void refusals(uint32_t end)
{
    struct chunk c;
    uint32_t cursor = end, zero = 0;
    // Memory that is not writable for the program: kernel memory (not even readable) and its own code.
    char *kernel = (char *)RORTHOX_KERNEL_LOAD_ADDRESS;
    char *code = (char *)refusals;
    char keep[16], probe[16];
    memcpy(keep, code, sizeof(keep));

    // A buffer like that: with data waiting (cursor 0) and at the end of the log.
    int a = rorthox_klog_read(&zero, kernel, CHUNK);
    int b = rorthox_klog_read(&cursor, code, CHUNK);
    int n = rorthox_klog_read(&cursor, 0, CHUNK);
    memcpy(probe, code, sizeof(probe));
    tap_ok(a == -EFAULT && b == -EFAULT && n == -EFAULT && zero == 0 && cursor == end && memcmp(probe, keep, sizeof(probe)) == 0,
           "a buffer the program can't write is refused, also with nothing left to read");

    // A cursor like that: the buffer is not written either.
    memset(c.text, GUARD, sizeof(c.text));
    a = rorthox_klog_read((uint32_t *)kernel, c.text, CHUNK);
    b = rorthox_klog_read((uint32_t *)code, c.text, CHUNK);
    n = rorthox_klog_read(0, c.text, CHUNK);
    memcpy(probe, code, sizeof(probe));
    tap_ok(a == -EFAULT && b == -EFAULT && n == -EFAULT && guard_from(&c, 0) && memcmp(probe, keep, sizeof(probe)) == 0,
           "a cursor the program can't write is refused, the buffer is not written");

    // The buffer, then the cursor, run over the end of a 64-byte allocation: with data waiting
    // and with nothing left to read, where only the check of the whole span can refuse it.
    char *block = malloc(64);
    memset(block, GUARD, 64);
    bool straddle = true;
    for (int i = 0; i < 2; i++)
    {
        uint32_t at = i ? end : 0;
        straddle = straddle && rorthox_klog_read(&at, block + 32, 64) == -EFAULT && at == (i ? end : 0);
        uint32_t *cursor_at_edge = (uint32_t *)(block + 62);
        straddle = straddle && rorthox_klog_read(cursor_at_edge, c.text, CHUNK) == -EFAULT;
    }
    for (int i = 0; i < 64; i++)
    {
        straddle = straddle && (unsigned char)block[i] == GUARD;
    }
    tap_ok(straddle && guard_from(&c, 0), "a buffer or cursor that runs past what the program owns is refused, nothing written");
    free(block);

    // len 0 and 1, with a cursor that would give data.
    bool refused = true;
    for (unsigned int len = 0; len < 2; len++)
    {
        memset(c.text, GUARD, sizeof(c.text));
        refused = refused && rorthox_klog_read(&zero, c.text, len) == -EINVARG && zero == 0 && guard_from(&c, 0);
    }
    tap_ok(refused, "len 0 and len 1 are refused, nothing written");
}

static void named(const char *when, const char *what, bool ok)
{
    char name[160];
    strcpy(name, when);
    strcpy(name + strlen(name), what);
    tap_ok(ok, name);
}

// Cursors the program made up. oldest is a read from the oldest line kept (any cursor that is
// behind it), end the cursor at the end of the log.
static void odd_cursors(const struct chunk *oldest, uint32_t end, const char *when)
{
    struct chunk c, next;
    int first = first_line(oldest);
    uint32_t head = oldest->cursor - oldest->ret; // the oldest line starts here
    read_at(&next, head + first, CHUNK);

    // Behind the oldest line (overwritten) or ahead of the newest: the oldest line.
    uint32_t outside[] = { head - 1, end + 1, end + 100000, 0xFFFFFFFF, 0 };
    bool ok = true;
    for (int i = 0; i < 5; i++)
    {
        read_at(&c, outside[i], CHUNK);
        ok = ok && same(&c, oldest);
    }
    named(when, ": a cursor behind the log, ahead of it or 0xFFFFFFFF gives the oldest line", ok);

    // In the middle of the first line: the next whole line.
    uint32_t inside[] = { head + 1, head + first / 2, head + first - 1 };
    ok = next.ret > 0;
    for (int i = 0; i < 3; i++)
    {
        read_at(&c, inside[i], CHUNK);
        ok = ok && same(&c, &next);
    }
    named(when, ": a cursor in the middle of a line gives the next whole line", ok);
}

int main(int argc, char const **argv)
{
    struct chunk c, oldest, kept;
    struct walk w;

    // Reading from the start of the log.
    read_at(&oldest, 0, CHUNK);
    int first = first_line(&oldest);
    uint32_t head = oldest.cursor - oldest.ret; // where the oldest line kept starts
    tap_ok(whole_lines(&oldest) && oldest.cursor == (uint32_t)oldest.ret,
           "from 0: whole lines, a NUL after them, the cursor moved by what was copied");

    walk_log(&w);
    uint32_t end = w.end;
    tap_ok(w.ended && w.whole && w.lines > 1 && w.bytes == end - head, "reading on gives whole lines only until 0, the cursor counts every byte");
    tap_ok(w.kernel, "the kernel's boot info line is in the log");

    read_at(&c, end, CHUNK);
    bool at_end = c.ret == 0 && c.text[0] == 0 && c.cursor == end;
    read_at(&c, end, CHUNK);
    tap_ok(at_end && c.ret == 0 && c.text[0] == 0 && c.cursor == end, "at the end it returns 0 with an empty string and keeps the cursor");

    refusals(end);

    // A tiny buffer gets the cut start of a line, and the cursor skips the whole line.
    read_at(&c, 0, 2);
    bool small = c.ret == 1 && c.text[1] == 0 && c.text[0] == oldest.text[0] && c.cursor == head + first && guard_from(&c, 2);
    read_at(&c, 0, 8);
    small = small && c.ret == 7 && c.text[7] == 0 && memcmp(c.text, oldest.text, 7) == 0 && c.cursor == head + first && guard_from(&c, 8);
    tap_ok(small, "a tiny buffer gets the cut start of the line and the cursor moves past the whole line");
    walk_log(&w);
    end = w.end;
    uint32_t cut_end = 0;
    int calls = walk_cut(8, &cut_end);
    tap_ok(calls == w.lines && cut_end == end, "walking with len 8 reaches every line once and ends at the same cursor");
    read_at(&c, 0, 100000);
    tap_ok(c.ret > 0 && c.ret < CHUNK && c.text[c.ret] == 0 && c.cursor == (uint32_t)c.ret, "a len above 256 gives at most 255 bytes");

    end = log_end();
    odd_cursors(&oldest, end, "before the ring wraps");

    // A refused program start adds a line after the cursor a reader kept.
    int fd = rorthox_open("0:/" REFUSED, RORTHOX_FILE_WRITE);
    tap_note("created the empty program file, fd", fd);
    rorthox_close(fd);
    rorthox_process_load_start(REFUSED);
    read_at(&c, end, CHUNK);
    tap_ok(whole_lines(&c) && c.cursor > end, "a reader that kept its cursor gets the lines logged after it");

    // Fill the ring until every line that was in the log before is gone.
    bool moved = false;
    int loads = 0;
    while (loads < 1500 && !moved)
    {
        rorthox_process_load_start(REFUSED);
        loads++;
        read_at(&kept, 0, CHUNK);
        // The oldest line kept starts (cursor - ret) past everything the log held before the loop.
        moved = whole_lines(&kept) && kept.cursor - kept.ret > end;
    }
    tap_note("loads until the oldest line was dropped", loads);
    tap_ok(moved, "the old lines are dropped and the new oldest one is a whole line");

    // Cursors from before the drop now point at overwritten bytes.
    uint32_t old_cursors[] = { 1, 3, (uint32_t)first, oldest.cursor - 1, oldest.cursor, end };
    bool same_oldest = moved;
    for (int i = 0; i < 6; i++)
    {
        read_at(&c, old_cursors[i], CHUNK);
        same_oldest = same_oldest && same(&c, &kept);
    }
    tap_ok(same_oldest, "a cursor from before the drop reads from the oldest line kept");

    walk_log(&w);
    tap_ok(w.ended && w.whole && w.lines > 1 && w.end > end, "after the drop reading on still gives whole lines until 0");
    end = w.end;
    calls = walk_cut(8, &cut_end);
    tap_ok(calls == w.lines && cut_end == end, "after the drop walking with len 8 reaches every line once");
    odd_cursors(&kept, log_end(), "after the drop");
    return tap_done();
}
