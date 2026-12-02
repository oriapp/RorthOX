/*
 * Host check for scripts/tests/kassert.sh: the kernel's runtime asserts (kernel/include/kernel/assert.h).
 * PANIC is a stub that records its arguments and jumps back to the case, as the real one never
 * returns. What the asserts must do, whatever their wording:
 *   true      KASSERT(true) and BUG_ON(false) don't call PANIC and evaluate their condition once
 *   false     KASSERT(false) calls PANIC once, with a message that holds the expression, the file it
 *             was written in and the line it was written on, and the code after it doesn't run
 *   bug       BUG_ON(true) and BUG() call PANIC once with a file and a nonzero line
 *   once      a false condition is evaluated once too (the message is built from its text)
 *   statement each is one statement: "if (c) KASSERT(x); else ..." keeps its else
 * Prints "  <case>: <n> checks, <failed> failed" per case and exits 1 if any check failed.
 */
#include <setjmp.h>
#include "include/kernel/assert.h"
#include "host.h"

int strcmp(const char *a, const char *b);
char *strstr(const char *haystack, const char *needle);

static jmp_buf escape;
static int panics;
static char last_message[256];
static char last_file[256];
static int last_line;

void PANIC(const char *msg, const char *file, int line)
{
    panics++;
    last_message[0] = last_file[0] = 0;
    for (int i = 0; msg && msg[i] && i < 255; i++)
    {
        last_message[i] = msg[i];
        last_message[i + 1] = 0;
    }
    for (int i = 0; file && file[i] && i < 255; i++)
    {
        last_file[i] = file[i];
        last_file[i + 1] = 0;
    }
    last_line = line;
    longjmp(escape, 1);
}

static int checks, failed, case_failed;

static void expect(int ok, const char *what)
{
    checks++;
    if (!ok)
    {
        failed++;
        case_failed++;
        printf("  FAIL %s\n", what);
    }
}

static void end_case(const char *name, int before)
{
    printf("  %s: %d checks, %d failed\n", name, checks - before, case_failed);
    case_failed = 0;
}

static void reset(void)
{
    panics = 0;
    last_message[0] = last_file[0] = 0;
    last_line = 0;
}

// The code under test sits on the same line as the __LINE__ that records where it is.
#define RUN(body)                    \
    do                               \
    {                                \
        reset();                     \
        if (setjmp(escape) == 0)     \
        {                            \
            body                     \
        }                            \
    } while (0)

static void case_true(void)
{
    int before = checks, x = 3;
    volatile int calls = 0;
    RUN(KASSERT(x == 3); BUG_ON(x != 3); KASSERT(calls++ == 0); BUG_ON(calls++ > 5););
    expect(panics == 0, "true conditions don't call PANIC");
    expect(calls == 2, "each true condition is evaluated once");
    end_case("true", before);
}

static void case_false(void)
{
    int before = checks, x = 4;
    volatile int after = 0, line = 0;
    RUN(line = __LINE__; KASSERT(x % 2 == 3); after = 1;);
    expect(panics == 1, "a false KASSERT calls PANIC once");
    expect(after == 0, "the code after a false KASSERT doesn't run");
    expect(strstr(last_message, "x % 2 == 3") != 0, "the message holds the expression");
    expect(strcmp(last_file, __FILE__) == 0, "the file is the one the assert is written in");
    expect(last_line == line, "the line is the one the assert is written on");
    end_case("false", before);
}

static void case_bug(void)
{
    int before = checks, x = 1;
    volatile int after = 0, line = 0;
    RUN(line = __LINE__; BUG_ON(x == 1); after = 1;);
    expect(panics == 1 && after == 0, "BUG_ON of a true condition calls PANIC once and stops");
    expect(last_line == line && strcmp(last_file, __FILE__) == 0, "BUG_ON names its file and line");
    after = 0;
    RUN(line = __LINE__; BUG(); after = 1;);
    expect(panics == 1 && after == 0, "BUG() calls PANIC once and stops");
    expect(last_line == line && last_line != 0 && strcmp(last_file, __FILE__) == 0, "BUG() names its file and line");
    end_case("bug", before);
}

static void case_once(void)
{
    int before = checks;
    volatile int calls = 0;
    RUN(KASSERT(calls++ > 5););
    expect(panics == 1 && calls == 1, "a false condition is evaluated once");
    calls = 0;
    RUN(BUG_ON(calls++ == 0););
    expect(panics == 1 && calls == 1, "a true BUG_ON condition is evaluated once");
    end_case("once", before);
}

static void case_statement(void)
{
    int before = checks, x = 1;
    volatile int taken = 0;
    RUN(if (x) KASSERT(x == 1); else taken = 1;);
    expect(panics == 0 && taken == 0, "KASSERT in an if keeps the else out of the macro");
    RUN(if (!x) BUG_ON(x == 1); else taken = 2;);
    expect(panics == 0 && taken == 2, "BUG_ON in an if keeps the else out of the macro");
    RUN(if (!x) BUG(); else taken = 3;);
    expect(panics == 0 && taken == 3, "BUG() in an if keeps the else out of the macro");
    end_case("statement", before);
}

int main(void)
{
    alarm(60);
    case_true();
    case_false();
    case_bug();
    case_once();
    case_statement();
    printf("kassert host check: %d of %d checks failed\n", failed, checks);
    fflush(0);
    return failed ? 1 : 0;
}
