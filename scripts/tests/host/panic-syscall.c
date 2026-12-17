/*
 * Host check for scripts/tests/panic-syscall.sh: the "syscall:" line of the panic report
 * (panic_report in kernel/arch/i686/panic.c). The real panic.c is included, so the check calls only
 * its public panic_report(); what it takes from the rest of the kernel is stubbed: the consoles
 * (the check reads what the report writes), the task, the kernel log, the screen, and the three
 * things idt.c and isr80h.c own (current_syscall, current_syscall_args and the name and argument
 * count tables). The tables are the check's own, so the cases don't follow the syscall table.
 *
 * The report reads control registers, which a host program can't: the inline asm is compiled to
 * nothing (the registers it "reads" are uninitialised words, and no case looks at them).
 *
 * The line is "syscall: <nr> <name>(<one 0x%08x word per argument>)" while the copy the
 * dispatcher keeps (current_syscall_args) belongs to the call that is running, "syscall: <nr>
 * <name>" without it, "syscall: <nr>" for a number without a name (a call this build leaves out)
 * and "syscall: none". A pointer argument is printed as the number it is: a wild one must not make
 * the report fault.
 *
 * Cases (each prints "  <case>: <n> checks, <failed> failed"):
 *   words     two arguments of a call with two: the line has exactly those two words, and not the
 *             other words the copy holds
 *   pointers  wild words (0, 0xffffffff, a kernel address) print as numbers
 *   none      a call with no arguments prints "()"
 *   six       six arguments with the longest name still fit one line, closing bracket and all
 *   cleared   the copy is marked "no call" (-1) or belongs to another call: no words, never the
 *             stale ones
 *   unnamed   a number without a name prints the number only
 *   idle      no syscall running: "syscall: none", whatever the copy holds
 *
 * Usage: panic-syscall   Prints a line per case, then "panic-syscall host check: <failed> of <n> cases failed".
 */
#include <stdint.h>
#include <stddef.h>
#include "host.h"

#include "include/kernel/panic.h"
#include "include/kernel/console.h"
#include "include/kernel/klog.h"
#include "include/kernel/tty.h"
#include "config.h"
#include "idt/idt.h"
#include "isr80h/isr80h.h"
#include "isr80h/syscall.h"
#include "task/process.h"
#include "task/task.h"

/* The report reads control registers: leave those instructions out. */
#define asm
#define volatile(...) (void)0
#define __bss_start host_bss_start
#define __bss_end host_bss_end
char host_bss_start[1], host_bss_end[1];
#include "arch/i686/panic.c"
#undef asm
#undef volatile

/* ---- stubs ---- */

static char out[8192];
static size_t out_len;

void console_write(const char *buf, size_t len)
{
    for (size_t i = 0; i < len && out_len < sizeof(out) - 1; i++)
    {
        out[out_len++] = buf[i];
    }
    out[out_len] = 0;
}

void print(const char *str) {}
struct task *task_current() { return 0; }
uint32_t klog_copy(uint32_t *cursor, char *buf, size_t len) { return 0; }

int current_syscall = -1;
struct syscall_snapshot current_syscall_args = {.nr = -1};

#define LONG_NAME "a_syscall_with_a_very_long_name"
#define NO_ARGS 2
#define TWO_ARGS 13
#define SIX_ARGS 14
#define UNNAMED 27
const char *const syscall_names[SYSCALL_COUNT] = {
    [NO_ARGS] = "getkey", [TWO_ARGS] = "file_open", [SIX_ARGS] = LONG_NAME, [1] = "print",
};
const uint8_t syscall_nargs[SYSCALL_COUNT] = {[NO_ARGS] = 0, [TWO_ARGS] = 2, [SIX_ARGS] = 6, [1] = 1};

/* ---- the cases ---- */

static int checks, failed;

static int same(const char *a, const char *b)
{
    while (*a && *a == *b)
    {
        a++;
        b++;
    }
    return *a == *b;
}

static int starts(const char *text, const char *prefix)
{
    while (*prefix && *text == *prefix)
    {
        text++;
        prefix++;
    }
    return *prefix == 0;
}

/* The report's "syscall:" line (without its newline), or "" when there isn't exactly one. */
static const char *report_line(void)
{
    static char line[256];
    int found = 0;
    out_len = 0;
    out[0] = 0;
    panic_report(0);
    for (size_t i = 0; i < out_len; i++)
    {
        size_t start = i;
        while (i < out_len && out[i] != '\n')
        {
            i++;
        }
        if (i - start >= 9 && starts(out + start, "syscall: "))
        {
            size_t n = i - start < sizeof(line) - 1 ? i - start : sizeof(line) - 1;
            for (size_t k = 0; k < n; k++)
            {
                line[k] = out[start + k];
            }
            line[n] = 0;
            found++;
        }
    }
    return found == 1 ? line : "";
}

static void expect(const char *line, const char *want)
{
    checks++;
    if (!same(line, want))
    {
        failed++;
        printf("  FAIL expected \"%s\", got \"%s\"\n", want, line);
    }
}

/* Runs the report with call <running> in progress and the dispatcher's copy of call <nr>. */
static const char *run(int running, int nr, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3, uint32_t a4,
                       uint32_t a5)
{
    current_syscall = running;
    current_syscall_args.nr = nr;
    uint32_t words[SYSCALL_MAX_ARGS] = {a0, a1, a2, a3, a4, a5};
    for (int i = 0; i < SYSCALL_MAX_ARGS; i++)
    {
        current_syscall_args.arg[i] = words[i];
    }
    return report_line();
}

static void finish_case(const char *name)
{
    printf("  %s: %d checks, %d failed\n", name, checks, failed);
}

int main(void)
{
    int total = 0, bad = 0;

    /* words */
    checks = failed = 0;
    expect(run(TWO_ARGS, TWO_ARGS, 0x00401000, 1, 0xdeadbeef, 0xdeadbeef, 0xdeadbeef, 0xdeadbeef),
           "syscall: 13 file_open(0x00401000, 0x00000001)");
    expect(run(TWO_ARGS, TWO_ARGS, 0x12345678, 0x9abcdef0, 0, 0, 0, 0), "syscall: 13 file_open(0x12345678, 0x9abcdef0)");
    finish_case("words");
    total++, bad += failed != 0;

    /* pointers */
    checks = failed = 0;
    expect(run(TWO_ARGS, TWO_ARGS, 0, 0xffffffff, 1, 1, 1, 1), "syscall: 13 file_open(0x00000000, 0xffffffff)");
    expect(run(TWO_ARGS, TWO_ARGS, 0xc0de0000, 0x80000000, 1, 1, 1, 1),
           "syscall: 13 file_open(0xc0de0000, 0x80000000)");
    finish_case("pointers");
    total++, bad += failed != 0;

    /* none */
    checks = failed = 0;
    expect(run(NO_ARGS, NO_ARGS, 0xaaaaaaaa, 0xbbbbbbbb, 0xcccccccc, 0, 0, 0), "syscall: 2 getkey()");
    finish_case("none");
    total++, bad += failed != 0;

    /* six */
    checks = failed = 0;
    expect(run(SIX_ARGS, SIX_ARGS, 0x00000001, 0x00000002, 0x00000003, 0x00000004, 0x00000005, 0x00000006),
           "syscall: 14 " LONG_NAME "(0x00000001, 0x00000002, 0x00000003, 0x00000004, 0x00000005, 0x00000006)");
    finish_case("six");
    total++, bad += failed != 0;

    /* cleared */
    checks = failed = 0;
    expect(run(TWO_ARGS, -1, 0x00401000, 1, 0, 0, 0, 0), "syscall: 13 file_open");
    expect(run(TWO_ARGS, 1, 0x00401000, 1, 0, 0, 0, 0), "syscall: 13 file_open");
    expect(run(TWO_ARGS, SIX_ARGS, 0x00401000, 1, 0, 0, 0, 0), "syscall: 13 file_open");
    finish_case("cleared");
    total++, bad += failed != 0;

    /* unnamed */
    checks = failed = 0;
    expect(run(UNNAMED, UNNAMED, 1, 2, 3, 4, 5, 6), "syscall: 27");
    expect(run(UNNAMED, -1, 1, 2, 3, 4, 5, 6), "syscall: 27");
    finish_case("unnamed");
    total++, bad += failed != 0;

    /* idle */
    checks = failed = 0;
    expect(run(-1, TWO_ARGS, 0x00401000, 1, 0, 0, 0, 0), "syscall: none");
    expect(run(-1, -1, 0, 0, 0, 0, 0, 0), "syscall: none");
    finish_case("idle");
    total++, bad += failed != 0;

    printf("panic-syscall host check: %d of %d cases failed\n", bad, total);
    return bad != 0;
}
