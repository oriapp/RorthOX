/*
 * Host check for scripts/tests/syscall-trace.sh: the real kernel/isr80h/trace.c (the decoder behind the
 * syscall tracer) over a fake process whose user memory is one array, with stand-ins for the checked
 * copies (task_copy_from_user and the string copy refuse what the array doesn't hold), for klog() (it
 * keeps the text of the line) and for the rest of the kernel. The numbers are the build's table
 * (SYSCALL_<NAME>), so the check follows the table.
 *
 * Cases:
 *   string  a path is shown whole up to 48 bytes and cut with "..." past them, 49 and 200 bytes too
 *   escape  the quote, the backslash, \n \t \r and every byte outside 0x20..0x7E are escaped, so no
 *           byte of a string can end its quote; a char argument is escaped too
 *   out     buffers and objects show after the call and only what the call wrote: the bytes the result
 *           counts (a NUL too for a string result), at most 32 shown; nothing when the call failed
 *           or (readdir) returned 0; irq_counts the whole counters that fit its size, whatever it
 *           returns, and process_list the entries its result counts, not that many bytes; an input
 *           buffer shows the first min(count, 32) bytes, and a short
 *           one at the very end of the process's memory isn't "bad"
 *   bad     a pointer the process doesn't own is shown as an address with <bad>, for strings, input
 *           buffers and out buffers; the result still shows
 *   unknown a number past the table (0xFFFFFFFF too) and a slot with no name show every raw word, enter and
 *           exit, and read no memory
 *   width   all-0x01 and all-quote strings (two of 48 bytes for rename, and as long as the table allows)
 *           and out buffers: the line never reaches KLOG_LINE_MAX, holds only printable ASCII, and no
 *           quote of the data is unescaped
 *   start   which processes are traced: the boot word's name, a parent's request (any case, basename
 *           only, inherited by its children), never a request of an unrelated process
 *   budget  a process's lines are limited: after the limit (and one line that says so) its calls log
 *           nothing and it isn't traced any more; another process has its own lines
 *
 * Usage: syscall-trace [case...]   (no argument: every case)
 * Prints "  <case>: <n> checks, <failed> failed" per case (each in its own process), then a summary; exit 1
 * if a case failed.
 */
#include <stdarg.h>
#include <stdint.h>
#include <stddef.h>
#include "host.h"
#include "boot/args.h"
#include "task/process.h"
#include "task/task.h"
#include "isr80h/syscall.h"
#include "isr80h/trace.h"
#include "rorthox-syscalls.h"
#include "include/kernel/klog.h"

/* ---- the fake process and its memory: user addresses USER_BASE .. USER_BASE + USER_SIZE ---- */

#define USER_BASE 0x10000u
#define USER_SIZE 0x2000u
static unsigned char user[USER_SIZE];
static struct process process;
static struct task task;
static int reads; // bytes the decoder asked for

struct task *task_current(void)
{
    return &task;
}

static int mapped(uint32_t address, uint32_t size)
{
    return address >= USER_BASE && (uint64_t)address + size <= (uint64_t)USER_BASE + USER_SIZE;
}

int task_copy_from_user(struct task *t, void *destination, struct user_ptr source, uint32_t size)
{
    reads += size;
    if (!mapped(source.addr, size))
    {
        return -EINVARG;
    }
    __builtin_memcpy(destination, user + (source.addr - USER_BASE), size);
    return 0;
}

// The real one copies up to max - 1 bytes and refuses only memory that isn't the process's.
int task_copy_string_from_user(struct task *t, struct user_ptr address, char *out, int max)
{
    for (int i = 0; i < max - 1; i++)
    {
        reads++;
        if (!mapped(address.addr + i, 1))
        {
            out[0] = 0;
            return -EINVARG;
        }
        out[i] = (char)user[address.addr + i - USER_BASE];
        if (!out[i])
        {
            return 0;
        }
    }
    out[max - 1] = 0;
    return 0;
}

int task_copy_path_from_user(struct task *t, struct user_ptr address, char *out, uint32_t size)
{
    return -EINVARG;
}

char boot_args_strace[BOOT_ARGS_STRACE_SIZE];

const char *const syscall_names[SYSCALL_COUNT] = {
#define NAME(nr, name) [nr] = name
    NAME(SYSCALL_PRINT, "print"), NAME(SYSCALL_PUTCHAR, "putchar"), NAME(SYSCALL_FILE_OPEN, "file_open"),
    NAME(SYSCALL_FILE_READ, "file_read"), NAME(SYSCALL_FILE_WRITE, "file_write"),
    NAME(SYSCALL_FILE_STAT, "file_stat"), NAME(SYSCALL_GET_TICKS, "get_ticks"), NAME(SYSCALL_RENAME, "rename"),
    NAME(SYSCALL_READDIR, "readdir"), NAME(SYSCALL_KLOG_READ, "klog_read"), NAME(SYSCALL_SUM, "sum"),
    NAME(SYSCALL_EXIT, "exit"), NAME(SYSCALL_IRQ_COUNTS, "irq_counts"), NAME(SYSCALL_PROCESS_LIST, "process_list"),
    // the others have no name here: slots a build left empty
};
#define EMPTY_SLOT SYSCALL_FREE

/* ---- the log: the text of the last line, and how many there were ---- */

static char line[512];
static int lines;

void klog(int level, const char *subsys, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    const char *text = va_arg(ap, const char *); // the tracer's lines are klog_info("trace", "%s", text)
    va_end(ap);
    int i = 0;
    while (text[i] && i < (int)sizeof(line) - 1)
    {
        line[i] = text[i];
        i++;
    }
    line[i] = 0;
    lines++;
}

/* ---- checks ---- */

static int current_case_failed, current_case_total;

static void expect(int ok, const char *what, const char *got)
{
    current_case_total++;
    if (!ok)
    {
        current_case_failed++;
        printf("  not ok: %s (got: %s)\n", what, got);
    }
}

static int same(const char *a, const char *b)
{
    while (*a && *a == *b)
    {
        a++;
        b++;
    }
    return *a == *b;
}

static int length(const char *s)
{
    int n = 0;
    while (s[n])
    {
        n++;
    }
    return n;
}

static int contains(const char *text, const char *part)
{
    for (; *text; text++)
    {
        const char *a = text, *b = part;
        while (*a && *a == *b)
        {
            a++;
            b++;
        }
        if (!*b)
        {
            return 1;
        }
    }
    return 0;
}

/* The line is "pid 7 > name(...)" or "pid 7 < name = ...": the text after "pid 7 ". */
static void expect_line(const char *what, const char *want)
{
    expect(same(line, want), what, line);
}

// What the quoted parts of the line need so that data can't end its quote or fake the rest of the
// line: only printable ASCII, and the unescaped quotes pair up. A line the klog would cut (length
// KLOG_LINE_MAX - 1) may end inside a quote.
static void expect_safe(const char *what)
{
    int in_quote = 0, quotes = 0, printable = 1, n = length(line);
    for (int i = 0; i < n; i++)
    {
        unsigned char c = (unsigned char)line[i];
        printable &= c >= 0x20 && c <= 0x7E;
        if (in_quote && c == '\\')
        {
            i++;
        }
        else if (c == '"')
        {
            in_quote = !in_quote;
            quotes++;
        }
    }
    expect(printable, what, line);
    expect(n < KLOG_LINE_MAX, what, line);
    expect(!in_quote || n >= KLOG_LINE_MAX - 1, what, line);
}

// The line with every quoted part cut out: what the tracer itself wrote.
static void outside_quotes(char *out)
{
    int in_quote = 0, n = 0;
    for (int i = 0; line[i]; i++)
    {
        if (in_quote && line[i] == '\\')
        {
            i++;
        }
        else if (line[i] == '"')
        {
            in_quote = !in_quote;
        }
        else if (!in_quote)
        {
            out[n++] = line[i];
        }
    }
    out[n] = 0;
}

static struct syscall_args call(uint32_t nr, uint32_t a0, uint32_t a1, uint32_t a2)
{
    struct syscall_args args = { .nr = nr, .arg = { a0, a1, a2, 0xAAAA0003, 0xAAAA0004, 0xAAAA0005 } };
    return args;
}

static void put(uint32_t offset, const char *text)
{
    for (int i = 0;; i++)
    {
        user[offset + i] = (unsigned char)text[i];
        if (!text[i])
        {
            return;
        }
    }
}

static void fill(uint32_t offset, unsigned char byte, uint32_t count)
{
    for (uint32_t i = 0; i < count; i++)
    {
        user[offset + i] = byte;
    }
}

#define A(offset) (USER_BASE + (offset))

static void enter(struct syscall_args args)
{
    lines = 0;
    line[0] = 0;
    trace_enter(&args);
    expect(lines == 1, "one line per enter", line);
}

static void leave(struct syscall_args args, intptr_t result)
{
    lines = 0;
    line[0] = 0;
    trace_exit(&args, result);
    expect(lines == 1, "one line per exit", line);
}

static void reset(void)
{
    __builtin_memset(user, 0, sizeof(user));
    reads = 0;
}

static void case_string(void)
{
    reset();
    put(0, "0:/A.TXT");
    enter(call(SYSCALL_FILE_OPEN, A(0), 1, 0));
    expect_line("a short path is shown whole, then the mode", "pid 7 > file_open(\"0:/A.TXT\", 1)");

    fill(0x100, 'a', 48);
    enter(call(SYSCALL_PRINT, A(0x100), 0, 0));
    expect(contains(line, "(\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\")"), "48 bytes are shown whole", line);
    fill(0x100, 'a', 49);
    enter(call(SYSCALL_PRINT, A(0x100), 0, 0));
    expect(contains(line, "aaaaaaaa\"...)") && !contains(line, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"),
           "49 bytes: the first 48 and ...", line);
    fill(0x100, 'a', 200);
    enter(call(SYSCALL_PRINT, A(0x100), 0, 0));
    expect(contains(line, "aaaaaaaa\"...)") && !contains(line, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"),
           "200 bytes: the first 48 and ...", line);
    expect(reads < 200, "the decoder doesn't read the whole string", line);

    put(0x300, "");
    enter(call(SYSCALL_PRINT, A(0x300), 0, 0));
    expect_line("an empty string", "pid 7 > print(\"\")");
}

static void case_escape(void)
{
    reset();
    put(0, "q\"b\\n\nt\tr\r\x01\x7f\xff.");
    enter(call(SYSCALL_PRINT, A(0), 0, 0));
    expect_line("quote, backslash, controls and high bytes are escaped",
                "pid 7 > print(\"q\\\"b\\\\n\\nt\\tr\\r\\x01\\x7f\\xff.\")");
    expect_safe("an escaped string");
    enter(call(SYSCALL_PUTCHAR, '\n', 0, 0));
    expect_line("a char is quoted and escaped", "pid 7 > putchar('\\n')");
    enter(call(SYSCALL_PUTCHAR, '\'', 0, 0));
    expect_line("the single quote is escaped in a char", "pid 7 > putchar('\\'')");
    enter(call(SYSCALL_PUTCHAR, 'x', 0, 0));
    expect_line("a plain char", "pid 7 > putchar('x')");
}

static void case_out(void)
{
    reset();
    put(0, "hello");
    // read(fd 4, buffer, 64) returning 5: the five bytes it wrote, nothing of what is after them
    put(0x10, "hello world and some bytes");
    struct syscall_args read_call = call(SYSCALL_FILE_READ, 4, A(0x10), 64);
    enter(read_call);
    expect_line("read: the enter line shows the address, not the data", "pid 7 > file_read(4, 0x00010010, 64)");
    leave(read_call, 5);
    expect_line("read: the 5 bytes it wrote", "pid 7 < file_read = 5 arg2=\"hello\"");
    leave(read_call, 0);
    expect(contains(line, "= 0") && !contains(line, "hello"), "read of 0 bytes shows no data", line);
    leave(read_call, -10);
    expect_line("a failed read shows the error and no data", "pid 7 < file_read = -10 ENOENT");
    fill(0x10, 'b', 64);
    leave(read_call, 64);
    expect(contains(line, "\"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\"...") &&
               !contains(line, "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\""),
           "64 bytes read: the first 32 and ...", line);

    // klog_read: a string result counts the bytes before the NUL, which is written too
    put(0x400, "ab");
    fill(0x500, 0, 4);
    user[0x500] = 0x2C; // the cursor 300
    user[0x501] = 0x01;
    struct syscall_args klog_call = call(SYSCALL_KLOG_READ, A(0x500), A(0x400), 256);
    leave(klog_call, 2);
    expect(contains(line, "arg2=\"ab\\x00\""), "a string result shows its NUL", line);
    // the cursor is an object the call wrote: it shows as a number
    expect(contains(line, "arg1=[300]"), "the cursor shows after the call, as a number", line);
    enter(klog_call);
    expect(contains(line, "([300], "), "and before it", line);
    leave(klog_call, 0);
    expect(contains(line, "arg2=\"a"), "an empty log: just the NUL is written", line);

    // an input buffer: min(count, 32) bytes of the buffer, and a short one at the end of memory
    put(0x600, "payload");
    enter(call(SYSCALL_FILE_WRITE, 4, A(0x600), 7));
    expect_line("write: the bytes it was given", "pid 7 > file_write(4, \"payload\", 7)");
    enter(call(SYSCALL_FILE_WRITE, 4, A(USER_SIZE - 3), 3));
    expect(!contains(line, "<bad>"), "a buffer at the very end of memory isn't bad", line);
    enter(call(SYSCALL_FILE_WRITE, 4, A(USER_SIZE - 3), 4));
    expect(contains(line, "<bad>"), "one byte more than the process owns is bad", line);
    reads = 0;
    enter(call(SYSCALL_FILE_WRITE, 4, A(0x600), 0x7fffffff));
    expect(reads <= 32 && contains(line, "\"..."), "a huge count reads at most 32 bytes", line);

    // objects: written only when the call says so
    struct syscall_args stat_call = call(SYSCALL_FILE_STAT, 4, A(0x700), 0);
    leave(stat_call, 0);
    expect(contains(line, "arg2=\""), "stat shows its object after success", line);
    leave(stat_call, -2);
    expect(!contains(line, "arg2"), "stat shows nothing after an error", line);
    struct syscall_args dir_call = call(SYSCALL_READDIR, A(0), 0, A(0x800));
    leave(dir_call, 32);
    expect(contains(line, "arg3=\""), "readdir shows its entry when it returns a cursor", line);
    leave(dir_call, 0);
    expect(!contains(line, "arg3"), "readdir at the end of the directory wrote no entry", line);
    leave(dir_call, -10);
    expect_line("readdir error", "pid 7 < readdir = -10 ENOENT");

    // irq_counts: the result is the number of counters, the call wrote the whole counters that fit
    fill(0x900, 'c', 64);
    struct syscall_args irq_call = call(SYSCALL_IRQ_COUNTS, A(0x900), 64, 0);
    leave(irq_call, 16);
    expect(contains(line, "\"cccccccccccccccccccccccccccccccc\"..."),
           "irq_counts with room for 16 counters: their 64 bytes, the first 32 and ...", line);
    irq_call.arg[1] = 7;
    leave(irq_call, 16);
    expect(contains(line, "arg1=\"cccc\""), "irq_counts with 7 bytes: the one counter that fits", line);

    // process_list: the result is the number of processes, the call wrote that many 44-byte entries
    // (at most what fits), not that many bytes
    fill(0xa00, 'p', 5 * 44);
    leave(call(SYSCALL_PROCESS_LIST, A(0xa00), 5 * 44, 0), 5);
    expect(contains(line, "arg1=\"pppppppppppppppppppppppppppppppp\"..."),
           "process_list with 5 processes: their entries, the first 32 bytes and ...", line);
}

static void case_bad(void)
{
    reset();
    enter(call(SYSCALL_FILE_OPEN, 0x10, 0, 0));
    expect_line("an address outside the memory is bad", "pid 7 > file_open(0x00000010 <bad>, 0)");
    enter(call(SYSCALL_FILE_OPEN, 0, 0, 0));
    expect_line("so is the null pointer", "pid 7 > file_open(0x00000000 <bad>, 0)");
    enter(call(SYSCALL_FILE_OPEN, 0xFFFFFFF0u, 0, 0));
    expect_line("and an address that would wrap", "pid 7 > file_open(0xfffffff0 <bad>, 0)");
    enter(call(SYSCALL_FILE_WRITE, 4, 0x10, 5));
    expect_line("an input buffer outside the memory", "pid 7 > file_write(4, 0x00000010 <bad>, 5)");
    struct syscall_args read_call = call(SYSCALL_FILE_READ, 4, 0x10, 5);
    leave(read_call, 5);
    expect_line("an out buffer outside the memory shows the result", "pid 7 < file_read = 5 arg2=0x00000010 <bad>");
    enter(call(SYSCALL_FILE_STAT, 4, 0xFFFFFFFCu, 0));
    expect(!contains(line, "<bad>"), "an object isn't read at the call", line);
    leave(call(SYSCALL_FILE_STAT, 4, 0xFFFFFFFCu, 0), 0);
    expect(contains(line, "arg2=0xfffffffc <bad>"), "an object outside the memory is bad after the call", line);
    // the string runs off the end of the memory: its bytes are the process's, the end isn't
    fill(USER_SIZE - 4, 'z', 4);
    enter(call(SYSCALL_FILE_OPEN, A(USER_SIZE - 4), 0, 0));
    expect(contains(line, "<bad>"), "a string with no end inside the memory is bad", line);
}

static void case_unknown(void)
{
    reset();
    reads = 0;
    struct syscall_args past = { .nr = 0xFFFFFFFFu, .arg = { 1, 2, 3, 4, 5, 0xFFFFFFFFu } };
    enter(past);
    expect_line("a number past the table: the raw words",
                "pid 7 > syscall_4294967295(0x00000001, 0x00000002, 0x00000003, 0x00000004, 0x00000005, 0xffffffff)");
    leave(past, -15);
    expect_line("and its result", "pid 7 < syscall_4294967295 = -15 ENOSYS");
    struct syscall_args first_past = { .nr = SYSCALL_COUNT, .arg = { A(0), A(0), A(0), 0, 0, 0 } };
    enter(first_past);
    expect(contains(line, "syscall_") && contains(line, "0x00010000"), "the first number past the table", line);
    struct syscall_args empty = { .nr = EMPTY_SLOT, .arg = { A(0), 0, 0, 0, 0, 0 } };
    enter(empty);
    expect_line("a slot without a name: the raw words", "pid 7 > syscall_5(0x00010000, 0x00000000, 0x00000000, "
                                                          "0x00000000, 0x00000000, 0x00000000)");
    leave(empty, -15);
    expect_line("and its result", "pid 7 < syscall_5 = -15 ENOSYS");
    expect(reads == 0, "an unknown call reads no user memory", line);
    struct syscall_args tick = call(SYSCALL_GET_TICKS, 0, 0, 0);
    leave(tick, 12345);
    expect_line("a result of kind uint", "pid 7 < get_ticks = 12345");
    leave(tick, -1);
    expect_line("get_ticks's -1 is an unsigned value, not an error", "pid 7 < get_ticks = 4294967295");
}

static void case_width(void)
{
    reset();
    // two strings of 48 bytes that need 4 characters each, through rename
    fill(0x000, 1, 400);
    user[400] = 0;
    fill(0x200, 1, 400);
    user[0x200 + 400] = 0;
    struct syscall_args rename_call = call(SYSCALL_RENAME, A(0), A(0x200), 0);
    enter(rename_call);
    expect_safe("rename of two all-0x01 strings");
    expect(contains(line, "\\x01\\x01"), "the bytes are shown", line);
    fill(0x000, '"', 400);
    fill(0x200, '"', 400);
    enter(rename_call);
    expect_safe("rename of two all-quote strings");
    expect(contains(line, "\\\"\\\""), "the quotes are escaped", line);
    fill(0x000, '\\', 400);
    enter(rename_call);
    expect_safe("rename of an all-backslash string");

    // after a call: the result part can't be faked by the data
    fill(0x10, '"', 64);
    put(0x10, "\" = 999 arg2=\"");
    struct syscall_args read_call = call(SYSCALL_FILE_READ, 4, A(0x10), 64);
    leave(read_call, 64);
    expect_safe("an out buffer of quotes");
    leave(call(SYSCALL_FILE_READ, 4, A(0x10), 64), 14);
    expect_safe("an out buffer that tries to end its quote");
    char outside[512];
    outside_quotes(outside);
    expect(!contains(outside, "999"), "its text can't become a result", line);
    fill(0x10, 1, 64);
    leave(read_call, 64);
    expect_safe("an out buffer of 0x01");
    struct syscall_args klog_call = call(SYSCALL_KLOG_READ, A(0x500), A(0x10), 256);
    leave(klog_call, 256);
    expect_safe("klog_read with an all-0x01 buffer and a cursor");
    put(0x10, "A");
    fill(0x600, 0xff, 300);
    leave(call(SYSCALL_READDIR, A(0x600), 0, A(0x600)), 32);
    expect_safe("readdir with an entry of 0xff bytes");

    for (int n = 0; n < 160; n++)
    {
        fill(0x1000, 1, n);
        user[0x1000 + n] = 0;
        enter(call(SYSCALL_FILE_OPEN, A(0x1000), 0x7fffffff, 0));
        expect_safe("a string of each length");
    }
}

static void case_start(void)
{
    struct process parent = { .id = 1 }, child = { .id = 2 }, grandchild = { .id = 3 };
    boot_args_strace[0] = 0;
    __builtin_strcpy(child.filename, "0:/BLANK.ELF");
    trace_process_start(&child, 0);
    expect(!child.traced, "no request and no boot word: not traced", "");
    __builtin_strcpy(parent.trace_program, "Blank.elf");
    trace_process_start(&child, &parent);
    expect(child.traced, "the parent's request, any case, matches the file name", "");
    expect(__builtin_strcmp(child.trace_program, "Blank.elf") == 0, "the child inherits the request", "");
    __builtin_strcpy(grandchild.filename, "0:/BIN/BLANK.ELF");
    trace_process_start(&grandchild, &child);
    expect(grandchild.traced, "so does its child, whatever the directory", "");
    __builtin_strcpy(grandchild.filename, "0:/NOTBLANK.ELF");
    trace_process_start(&grandchild, &child);
    expect(!grandchild.traced, "a longer name that ends the same isn't the program", "");
    __builtin_strcpy(grandchild.filename, "0:/BLANK.ELFX");
    trace_process_start(&grandchild, &child);
    expect(!grandchild.traced, "a longer name that starts the same isn't the program", "");
    parent.trace_program[0] = 0;
    trace_process_start(&child, &parent);
    expect(!child.traced, "an empty request names nothing", "");
    __builtin_strcpy(child.filename, "0:/OTHER.ELF");
    __builtin_strcpy(boot_args_strace, "other.elf");
    trace_process_start(&child, 0);
    expect(child.traced, "the boot word names a program for every process", "");
    boot_args_strace[0] = 0;
    struct process stranger = { .id = 9 }, shell = { .id = 4 };
    __builtin_strcpy(stranger.filename, "0:/BLANK.ELF");
    trace_process_start(&stranger, &shell);
    expect(!stranger.traced, "a process whose parent never asked isn't traced", "");
}

struct test_case
{
    const char *name;
    void (*run)(void);
};

static void case_budget(void)
{
    struct syscall_args ticks = call(SYSCALL_GET_TICKS, 0, 0, 0);
    reset();
    process.traced = true;
    lines = 0;
    for (int i = 0; i < 2000; i++)
    {
        trace_enter(&ticks);
        trace_exit(&ticks, 5);
    }
    int spent = lines;
    expect(spent > 2 && spent < 4000, "a process gets a limited number of lines", line);
    expect(!process.traced, "and isn't traced after them", line);
    trace_enter(&ticks);
    trace_exit(&ticks, 5);
    expect(lines == spent, "a call after the limit logs nothing", line);
    struct process other = { .id = 8 };
    task.process = &other;
    trace_enter(&ticks);
    task.process = &process;
    expect(lines == spent + 1, "another process has its own lines", line);
}

int main(int argc, char **argv)
{
    static const struct test_case cases[] = {
        { "string", case_string }, { "escape", case_escape }, { "out", case_out },       { "bad", case_bad },
        { "unknown", case_unknown }, { "width", case_width }, { "start", case_start }, { "budget", case_budget },
    };
    int ran = 0, failed_cases = 0;
    // The lines name the pid, never the slot.
    process.id = 3;
    process.pid = 7;
    task.process = &process;
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        int wanted = argc <= 1;
        for (int a = 1; a < argc; a++)
        {
            wanted |= same(argv[a], cases[i].name);
        }
        if (!wanted)
        {
            continue;
        }
        // One process per case, so a stray read or write ends that case only.
        ran++;
        fflush(0);
        pid_t pid = fork();
        if (pid == 0)
        {
            alarm(60);
            cases[i].run();
            printf("  %s: %d checks, %d failed\n", cases[i].name, current_case_total, current_case_failed);
            fflush(0);
            _exit(current_case_failed != 0);
        }
        int status = 0;
        if (pid < 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0)
        {
            printf("  FAIL %s: failed or stopped (status %d)\n", cases[i].name, status);
            failed_cases++;
        }
    }
    printf("syscall-trace host check: %d of %d cases failed\n", failed_cases, ran);
    return failed_cases != 0;
}
