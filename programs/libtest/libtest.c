/*
 * User library test program for scripts/tests/printc.sh, scripts/tests/keyboard-extended.sh,
 * scripts/tests/readline-edit.sh and the other tests named below. Only copied into those tests'
 * images. The console modes (printc, keys, cursor, readline) report on the debug log (tap.h)
 * and write "# ready libtest" before they wait for a key: a test reads the screen there.
 *
 * libtest.elf printc
 *     Prints "libtest printc: armed" (ready 1) and waits for a key. Then prints a newline (the
 *     shell's prompt can land after the armed line) and "lt-c:", calls printc with
 *     "#f" ... "#0" in colours 15 down to 0 (each text names its colour in hex; the last one is black,
 *     so a colour left set after a call shows in the text that follows), calls printc with
 *     "XX" and the invalid colours 16, 255, 256, 0x80000000 and 0xffffffff, and prints "|end"
 *     and a newline. On the screen that is one row: "lt-c:#f#e...#0|end", every "#n" in colour
 *     n on black, the rest white on black, and no "X". Every printc call runs with marker
 *     values in ebx, esi, edi and ebp, which the wrapper must keep (cdecl). One check per call
 *     (0 for the valid colours, -EINVARG for the invalid ones), one for the registers, the plan,
 *     then ready 2 and a wait for a key.
 *
 * libtest.elf keys
 *     Prints "libtest keys: armed" (ready 1) and reads raw key values with getkeyblock, one
 *     note "# key 0x<value>" for each (special keys are above 255). A 'q' ends it (one check).
 *
 * libtest.elf poll
 *     For scripts/tests/kvm-debugger.sh, which needs a program that stays in ring 3: writes
 *     "# ready libtest", then asks for keys with syscall 2 in a loop (never waiting in syscall 33)
 *     until a 'q' (one check).
 *
 * libtest.elf cursor
 *     Prints "libtest cursor: armed" (ready 1) and waits for a key. Then prints "\nlt-m:ABCDE", moves
 *     the cursor -3, prints "x", moves +1, prints "y", tries the moves INT_MIN, INT_MAX, +2000
 *     and -2000 (all off the page), prints "|", a newline, moves -1 (column 79 of the row
 *     above) and prints "RS". The rows read "lt-m:ABxDy|" with R in column 79, and "S".
 *     One check per move (0 for the four valid ones: -3, +1, -1 and 0; then -EINVARG for the four
 *     refused ones), one for the registers as for printc, the plan,
 *     then ready 2 and a wait for a key.
 *
 * libtest.elf readline
 *     Prints "libtest readline: armed" (ready 1) and waits for a key. Then prints 24 newlines (the
 *     screen scrolls, so the next row is the bottom one) and a 72-character prompt
 *     "lt-r....> " (ready 2), and reads an echoed line of at most 99 characters, which wraps
 *     onto the next row and scrolls the screen. Then prints "|" (where the cursor is after the
 *     read), the note "# line <length> <line>", ready 3 and waits for a key.
 *
 * libtest.elf sleep
 *     Sleep (syscall 12), for scripts/tests/sleep.sh. Times its sleeps with the tick syscall (19).
 *     Prints "libtest sleep: armed" and waits for a key.
 *     Then "lt-s: zero 0 negative -2 high -2" (sleep(0), sleep(-1), sleep(0x80000000)), two
 *     sleep(50) with their results and ticks, "lt-s: short sleeps ok" if both returned 0 after at
 *     least 7 ticks, starts "libtest.elf sleeppeer" and runs sleep(1000), then calls
 *     lt_sleeper_woke() (a debugger stop for sleep.sh): "lt-s: slept r <r>
 *     ticks <n> from <t0> to <t1>" and "lt-s: long sleep ok" for r 0 and n >= 102. Every sleep
 *     runs with the register and stack markers of printc; "lt-s: ebx esi edi ebp esp and stack
 *     kept". Ends with "libtest sleep: done" (or FAIL lines and "libtest sleep: FAIL").
 *     The same facts are on the debug log (tap.h): "# ready libtest" before the key, one result per
 *     sleep and one for the registers, the notes "# sleep window start/end <tick>" (the window the
 *     peer's samples must fall in), the plan.
 *
 * libtest.elf sleeppeer
 *     Started by sleep. Runs for PEER_TICKS ticks (by the tick syscall), which spans the sleeper's
 *     sleep(1000), and calls lt_peer_sample(n, tick) once for every new tick it sees (n = 1, 2,
 *     ...). It knows nothing about the sleeper: sleep.sh breaks at lt_peer_sample and looks at
 *     the sleeper's task from the host, then acknowledges the sample by writing n into
 *     lt_peer_ack. At the end it calls lt_peer_done(samples) and prints "lt-p: ran from <first>
 *     to <last> samples <n> acknowledged <a>".
 *     The notes "# peer samples <n>" and "# peer acknowledged <a>" say the same on the debug log.
 *
 * Started by the kernel as shell.elf (no arguments at all), for scripts/tests/sleep-idle.sh
 *     Prints "libtest idle: armed" and "lt-i: sleeping", sleeps 5000 ms as the only task (timed
 *     with the tick syscall, like every sleep here), reads one key and prints
 *     "lt-i: woke r <r> ticks <n> key <key>" and
 *     "lt-i: first sleep ok" (r 0, n >= 502, key 'k'). Then starts "libtest.elf idlechild",
 *     prints "lt-i: second sleeping", sleeps 3000 ms, "lt-i: second sleep ok" (n >= 302) and
 *     "libtest idle: done", and sleeps on forever (the last process must not exit).
 *     On the debug log: "# ready libtest" before the first sleep, "# idle sleeping 2" before the second,
 *     one result for each sleep, for the key and for the registers, and the plan.
 *
 * libtest.elf idlechild
 *     Prints "lt-ic: sleeping", sleeps 6000 ms, prints its result and ticks and
 *     "lt-ic: sleep ok" (r 0, n >= 602), and ends.
 *     Debug log: "# idlechild sleeping 1" before the sleep, then a result for it, one for the registers, the plan.
 *
 * libtest.elf clock
 *     The tick syscall (19), for scripts/tests/clock.sh. Reports on the debug log (tap.h): one result
 *     each for the three sleeps, the busy loop, the garbage esp loop and the registers, notes with
 *     the garbage esp loop's rounds and limit, then the plan. Every rorthox_get_ticks() call runs with
 *     the register and stack markers of printc. Prints "\nlt-t: start <ticks>", then:
 *     "lt-t: sleeps ok" if each of three sleep(50) took at least 7 and at most 100 ticks by
 *     rorthox_get_ticks(); "lt-t: advanced 5 times" if a busy loop saw the value go up 5 times,
 *     each time by 1..100, within 2000000 calls; "lt-t: garbage esp ok" if int 0x80 with eax 19
 *     and esp set to 0, 0xdeadbeef, 0xfffffffc or 0x3ff001 (none of them a stack the program owns),
 *     repeated until at least 30 ticks have passed (at most 10 rounds per busy loop call, at least
 *     100000; "lt-t: garbage esp rounds <n> limit <l> ticks <t> busy calls <c>"),
 *     always returned a value between the calls before and after it and gave the same esp back; and
 *     "lt-t: ebx esi edi ebp esp and stack kept". Ends with "libtest clock: done" (or FAIL lines
 *     and "libtest clock: FAIL").
 *
 * libtest.elf time <earliest> <latest>
 *     The time syscall (32), for scripts/tests/rtc-syscall.sh. The arguments are decimal seconds
 *     since 1970-01-01 (UTC) of the earliest and the latest time the clock may show. Reports on
 *     the debug log (tap.h), no keys needed: the call returns 0 with every field in range and
 *     reserved 0, guard bytes around the result stay, the time is in the given range, after
 *     sleep(1100) a second call shows a time 1 to 10 seconds later and not after the latest, and
 *     a pointer that is NULL, in the kernel at 0x100000, at the end of the address space, in a
 *     read-only string, in freed memory, across the end of the stack or across the end of a 16-byte
 *     allocation gives -EFAULT and writes nothing (the last 8 bytes of the allocation work).
 *     A call after the refused ones works, then the plan.
 *
 * libtest.elf irqs
 *     The interrupt counters (syscall 34), for scripts/tests/irq-counts.sh. Reports on the debug log
 *     (tap.h): a 64-byte read returns RORTHOX_IRQ_LINES (16); "# ready libtest" and a wait for a
 *     key, after which the keyboard's counter (IRQ 1) has grown; after sleep(100) the timer's (IRQ 0)
 *     has grown by at least 5 and no counter went back. Sizes 4, 7, 8, 63, 64, 65, 68 and 0xffffffff
 *     write as many whole counters as fit, at most 16, and nothing around them (the buffer sits in a
 *     guarded arena, also at odd addresses); sizes 0 to 3 give -EINVARG at any address. A NULL,
 *     kernel, end-of-address-space, read-only, freed, across-the-end-of-the-stack and
 *     across-the-end-of-an-allocation buffer gives -EFAULT and writes nothing; a call after them
 *     works. Then the plan.
 *
 * libtest.elf spin|noter|napper|keyloop|keyfile|hog|selfkill|parent|orphan|killer|killres
 *     The programs scripts/tests/kill.sh ends with Ctrl+C or kill. spin, napper, keyloop, keyfile, hog, selfkill
 *     and parent note "# <mode> <pid>" first (orphan: "# orphan-pid <pid>"; parent also notes "# child <pid>").
 *       spin      never calls the kernel again
 *       noter     makes a call with a note "# noter <n>" each, for ever
 *       napper    sleeps 60 s in a loop and fails if a sleep returns an error
 *       keyloop   waits for a key (it is in the background, so none comes)
 *       keyfile   the same with 0:/KILL.TXT open for writing, one byte written
 *       hog       reads a file in a loop: it holds the filesystem lock much of the time, in a wait for the disk
 *       selfkill  kills itself
 *       parent    starts "orphan" in the background and waits for it
 *       orphan    notes "# orphan <n>" every 200 ms
 *       killer    starts "noter" in the background, lets it run, kills it and then notes "# killed <pid>"; exit 0
 *       killres   kill (syscall 42) with pid 0, -1, an unknown pid and a console's shell: the errors, then the plan
 *     None of the others ever sees the error of a call a kill ended: where it could, it writes to address 0
 *     instead (the kernel logs "# fault").
 */
#include "rorthox.h"
#include "stdlib.h"
#include "string.h"
#include "status.h"
#include "tap.h"

// Registers that a checked call changed so far: 1 ebx, 2 esi, 4 edi, 8 ebp, 16 esp not back
// where it was, 32 the stack word above the arguments overwritten.
static unsigned int registers_changed;
// esp right before a checked call pushes its arguments.
unsigned int lt_call_esp;

// fn(a, b), called with marker values in ebx, esi, edi and ebp, which a cdecl function must
// give back unchanged, and a marker word on the stack above its arguments. Returns the int the
// syscall leaves in eax.
static int call_checked(void *fn, const void *a, unsigned int b)
{
    int result = (int)fn;
    unsigned int changed = b;
    const void *str = a;
    __asm__ volatile("push %%ebp\n\t"
                     "push %%ebx\n\t"
                     "push %%esi\n\t"
                     "push %%edi\n\t"
                     "push $0x5c0ffee5\n\t"
                     "mov %%esp, lt_call_esp\n\t"
                     "push %%ecx\n\t"
                     "push %%edx\n\t"
                     "mov $0x5eb15eb1, %%ebx\n\t"
                     "mov $0x5e515e51, %%esi\n\t"
                     "mov $0x5ed15ed1, %%edi\n\t"
                     "mov $0x5eb05eb0, %%ebp\n\t"
                     "call *%%eax\n\t"
                     "add $8, %%esp\n\t"
                     "xor %%ecx, %%ecx\n\t"
                     "cmp $0x5eb15eb1, %%ebx\n\t"
                     "je 1f\n\t"
                     "or $1, %%ecx\n"
                     "1:\n\t"
                     "cmp $0x5e515e51, %%esi\n\t"
                     "je 2f\n\t"
                     "or $2, %%ecx\n"
                     "2:\n\t"
                     "cmp $0x5ed15ed1, %%edi\n\t"
                     "je 3f\n\t"
                     "or $4, %%ecx\n"
                     "3:\n\t"
                     "cmp $0x5eb05eb0, %%ebp\n\t"
                     "je 4f\n\t"
                     "or $8, %%ecx\n"
                     "4:\n\t"
                     "cmp lt_call_esp, %%esp\n\t"
                     "je 5f\n\t"
                     "or $16, %%ecx\n"
                     "5:\n\t"
                     "cmpl $0x5c0ffee5, (%%esp)\n\t"
                     "je 6f\n\t"
                     "or $32, %%ecx\n"
                     "6:\n\t"
                     "add $4, %%esp\n\t"
                     "pop %%edi\n\t"
                     "pop %%esi\n\t"
                     "pop %%ebx\n\t"
                     "pop %%ebp"
                     : "+a"(result), "+c"(changed), "+d"(str)
                     :
                     : "memory", "cc");
    registers_changed |= changed;
    return result;
}

static int printc_checked(const char *str, unsigned int color)
{
    return call_checked(printc, str, color);
}

// One argument: cdecl ignores the second one pushed.
static int move_checked(int delta)
{
    return call_checked(rorthox_terminal_move_cursor, (const void *)delta, 0);
}

static void fail(const char *mode, const char *what, unsigned int value, int got, int expected)
{
    char line[120];
    strcpy(line, "libtest ");
    strcpy(line + strlen(line), mode);
    strcpy(line + strlen(line), ": FAIL ");
    strcpy(line + strlen(line), what);
    strcpy(line + strlen(line), " ");
    strcpy(line + strlen(line), itoa((int)value));
    strcpy(line + strlen(line), " got ");
    strcpy(line + strlen(line), itoa(got));
    strcpy(line + strlen(line), " expected ");
    strcpy(line + strlen(line), itoa(expected));
    strcpy(line + strlen(line), "\n");
    print(line);
}

// One check on a result: "ok <n> <what> <value>", or "not ok" with what the call gave and what it should.
static void result_is(const char *what, unsigned int value, int got, int expected)
{
    char name[48];
    char reason[48];
    // strncpy stops one byte short of the count and always ends the string: a long name is cut, not overrun
    strncpy(name, what, sizeof(name));
    strncpy(name + strlen(name), " ", sizeof(name) - strlen(name));
    strncpy(name + strlen(name), itoa((int)value), sizeof(name) - strlen(name));
    if (got == expected)
    {
        tap_ok(true, name);
        return;
    }
    strcpy(reason, "got ");
    strcpy(reason + strlen(reason), itoa(got));
    strcpy(reason + strlen(reason), " expected ");
    strcpy(reason + strlen(reason), itoa(expected));
    tap_fail(name, reason);
}

// The registers a checked call changed, as one check.
static void registers_kept(void)
{
    if (registers_changed)
    {
        tap_fail("ebx esi edi ebp kept", itoa((int)registers_changed));
    }
    else
    {
        tap_ok(true, "ebx esi edi ebp kept");
    }
}

static int colours(void)
{
    static const unsigned int bad[] = {16, 255, 256, 0x80000000u, 0xffffffffu};
    int valid[16];
    int invalid[5];

    print("libtest printc: armed\n");
    tap_ready("libtest");
    rorthox_getkeyblock();

    // Start the colour row on a line of its own, even if the shell's prompt came after "armed".
    print("\nlt-c:");
    for (int c = 15; c >= 0; c--)
    {
        char text[3];
        text[0] = '#';
        text[1] = c < 10 ? '0' + c : 'a' + c - 10;
        text[2] = 0;
        valid[c] = printc_checked(text, c);
    }
    for (int i = 0; i < 5; i++)
    {
        invalid[i] = printc_checked("XX", bad[i]);
    }
    print("|end\n");

    for (int c = 0; c < 16; c++)
    {
        result_is("printc colour", c, valid[c], 0);
    }
    for (int i = 0; i < 5; i++)
    {
        result_is("printc colour", bad[i], invalid[i], -EINVARG);
    }
    registers_kept();
    int failed = tap_done();
    tap_ready("libtest");
    rorthox_getkeyblock();
    return failed;
}

static int raw_keys(void)
{
    int key;

    print("libtest keys: armed\n");
    tap_ready("libtest");
    // Every value, whole (special keys are above 255), as a note; a 'q' ends the program.
    do
    {
        key = rorthox_getkeyblock();
        tap_note_hex("key", (unsigned int)key);
    } while (key != 'q');
    tap_ok(true, "keys read");
    return tap_done();
}

// Polls with syscall 2 and never waits in syscall 33, so it keeps running in ring 3.
static int poll_keys(void)
{
    tap_ready("libtest");
    while (rorthox_getkey() != 'q')
    {
    }
    tap_ok(true, "polled until q");
    return tap_done();
}

static int cursor(void)
{
    static const int expected[8] = {0, 0, 0, 0, -EINVARG, -EINVARG, -EINVARG, -EINVARG};
    int result[8];

    print("libtest cursor: armed\n");
    tap_ready("libtest");
    rorthox_getkeyblock();

    print("\nlt-m:ABCDE");
    result[0] = move_checked(-3);
    print("x");
    result[1] = move_checked(1);
    print("y");
    result[4] = move_checked(-2147483647 - 1);
    result[5] = move_checked(2147483647);
    result[6] = move_checked(2000);
    result[7] = move_checked(-2000);
    print("|");
    print("\n");
    result[2] = move_checked(-1);
    print("RS");
    result[3] = move_checked(0);
    print("\n");

    for (int i = 0; i < 8; i++)
    {
        result_is("cursor move", i, result[i], expected[i]);
    }
    registers_kept();
    int failed = tap_done();
    tap_ready("libtest");
    rorthox_getkeyblock();
    return failed;
}

static int edit_line(void)
{
    char prompt[80];
    char buf[100];

    print("libtest readline: armed\n");
    tap_ready("libtest");
    rorthox_getkeyblock();

    for (int i = 0; i < 24; i++)
    {
        print("\n");
    }
    strcpy(prompt, "lt-r");
    int k = strlen(prompt);
    while (k < 70)
    {
        prompt[k++] = '.';
    }
    prompt[k++] = '>';
    prompt[k++] = ' ';
    prompt[k] = 0;
    print(prompt);
    tap_ready("libtest");
    rorthox_terminal_readline(buf, sizeof(buf), true);
    // Where the cursor is after the read: right behind the line.
    print("|");
    tap_note_string("line", strlen(buf), buf);
    tap_ready("libtest");
    rorthox_getkeyblock();
    return 0;
}

// ---- sleep (syscall 12) ----

static void add(char *line, const char *s)
{
    strcpy(line + strlen(line), s);
}

static void add_int(char *line, int v)
{
    add(line, " ");
    add(line, itoa(v));
}

static void add_hex(char *line, unsigned int v)
{
    char text[10];
    int n = 0;
    for (int shift = 28; shift >= 0; shift -= 4)
    {
        text[n++] = "0123456789abcdef"[(v >> shift) & 0xf];
    }
    text[n] = 0;
    add(line, " ");
    add(line, text);
}

static int sleep_checked(int milliseconds)
{
    return call_checked(sleep, (const void *)milliseconds, 0);
}

// One sleep, timed in ticks: its result in *result, the ticks it took as the return value.
static unsigned int timed_sleep(int milliseconds, int *result)
{
    unsigned int start = rorthox_get_ticks();
    *result = sleep_checked(milliseconds);
    return rorthox_get_ticks() - start;
}

// Ticks a sleep must take at least: ceil(ms / 10) + 2 at 100 Hz.
static unsigned int least_ticks(int milliseconds)
{
    return (milliseconds + 9) / 10 + 2;
}

// sleep.sh and lib/sleep_peer.py break on these three by symbol.
void lt_sleeper_woke(void);
void lt_peer_sample(unsigned int number, unsigned int tick);
void lt_peer_done(unsigned int samples);

// sleep.sh breaks here (by symbol) once the sleeper's sleep(1000) has returned and checks from
// the host that the sleeper runs again: runnable, past its deadline, in its own page directory.
__attribute__((noinline, noipa)) void lt_sleeper_woke(void)
{
    __asm__ volatile("" : : : "memory");
}

// libtest.elf sleep: see the top of the file.
static int sleeper(int argc, char **argv)
{
    char line[160];
    int failed = 0;
    if (argc != 2)
    {
        print("libtest sleep: usage libtest.elf sleep\n");
        return 1;
    }
    print("libtest sleep: armed\n");
    tap_ready("libtest");
    rorthox_getkeyblock();

    int zero = sleep_checked(0);
    int negative = sleep_checked(-1);
    int high = sleep_checked((int)0x80000000u);
    strcpy(line, "lt-s: zero");
    add_int(line, zero);
    add(line, " negative");
    add_int(line, negative);
    add(line, " high");
    add_int(line, high);
    add(line, "\n");
    print(line);
    failed |= zero != 0 || negative != -EINVARG || high != -EINVARG;
    result_is("sleep", 0, zero, 0);
    result_is("sleep", (unsigned int)-1, negative, -EINVARG);
    result_is("sleep", 0x80000000u, high, -EINVARG);

    int r1, r2;
    unsigned int t1 = timed_sleep(50, &r1);
    unsigned int t2 = timed_sleep(50, &r2);
    strcpy(line, "lt-s: short sleeps r");
    add_int(line, r1);
    add_int(line, r2);
    add(line, " ticks");
    add_int(line, t1);
    add_int(line, t2);
    add(line, "\n");
    print(line);
    int ok = r1 == 0 && r2 == 0 && t1 >= least_ticks(50) && t2 >= least_ticks(50);
    print(ok ? "lt-s: short sleeps ok\n" : "lt-s: FAIL short sleeps\n");
    failed |= !ok;
    tap_ok(r1 == 0 && t1 >= least_ticks(50), "sleep(50) returned 0 after the least ticks, first time");
    tap_ok(r2 == 0 && t2 >= least_ticks(50), "sleep(50) returned 0 after the least ticks, second time");

    // The peer runs while this task sleeps; sleep.sh watches both from the host.
    rorthox_system_run("libtest.elf sleeppeer");

    int r;
    unsigned int start = rorthox_get_ticks();
    r = sleep_checked(1000);
    lt_sleeper_woke();
    unsigned int end = rorthox_get_ticks();
    strcpy(line, "lt-s: slept r");
    add_int(line, r);
    add(line, " ticks");
    add_int(line, end - start);
    add(line, " from");
    add_int(line, start);
    add(line, " to");
    add_int(line, end);
    add(line, "\n");
    print(line);
    ok = r == 0 && end - start >= least_ticks(1000);
    print(ok ? "lt-s: long sleep ok\n" : "lt-s: FAIL long sleep\n");
    failed |= !ok;
    tap_ok(ok, "sleep(1000) returned 0 after the least ticks");
    // sleep.sh counts the peer's samples that fall inside this window.
    tap_note("sleep window start", (int)start);
    tap_note("sleep window end", (int)end);

    if (registers_changed)
    {
        fail("sleep", "registers changed, mask", registers_changed, registers_changed, 0);
        failed = 1;
    }
    else
    {
        print("lt-s: ebx esi edi ebp esp and stack kept\n");
    }
    print(failed ? "libtest sleep: FAIL\n" : "libtest sleep: done\n");
    registers_kept();
    return tap_done() | failed;
}

// libtest.elf sleeppeer: started by the sleeper, see the top of the file. Long enough to span
// the sleeper's sleep(1000), which starts within a few ticks of this program.
#define PEER_TICKS 250

// The number of the last sample sleep.sh's debugger has looked at, written by the debugger.
volatile unsigned int lt_peer_ack;

// sleep.sh breaks here (by symbol) once per new tick the peer sees and reads the sleeper's task
// while the VM is stopped. Kept out of line and out of interprocedural optimisation, so it has
// one address and its arguments are on the stack at the breakpoint.
__attribute__((noinline, noipa)) void lt_peer_sample(unsigned int number, unsigned int tick)
{
    __asm__ volatile("" : : "r"(number), "r"(tick) : "memory");
}

// sleep.sh breaks here once at the end: no samples follow.
__attribute__((noinline, noipa)) void lt_peer_done(unsigned int samples)
{
    __asm__ volatile("" : : "r"(samples) : "memory");
}

static int sleep_peer(int argc, char **argv)
{
    char line[160];
    if (argc != 2)
    {
        return 1;
    }
    unsigned int first = rorthox_get_ticks();
    unsigned int last = first;
    unsigned int samples = 0, acknowledged = 0;
    while (last - first < PEER_TICKS)
    {
        unsigned int now = rorthox_get_ticks();
        if (now == last)
        {
            continue;
        }
        last = now;
        samples++;
        lt_peer_sample(samples, now);
        acknowledged += lt_peer_ack == samples;
    }
    lt_peer_done(samples);
    // Notes, not results: the sleeper writes its results while this program runs on.
    tap_note("peer samples", (int)samples);
    tap_note("peer acknowledged", (int)acknowledged);
    strcpy(line, "lt-p: ran from");
    add_int(line, first);
    add(line, " to");
    add_int(line, last);
    add(line, " samples");
    add_int(line, samples);
    add(line, " acknowledged");
    add_int(line, acknowledged);
    add(line, "\n");
    print(line);
    return 0;
}

// Started by the kernel as shell.elf (no arguments): see the top of the file.
static int idle_boot(void)
{
    char line[160];
    int failed = 0;
    print("libtest idle: armed\n");

    // Alone: the kernel halts until the deadline. A key typed meanwhile waits in the queue.
    print("lt-i: sleeping\n");
    tap_ready("libtest");
    int r;
    unsigned int t = timed_sleep(5000, &r);
    int key = rorthox_getkey();
    strcpy(line, "lt-i: woke r");
    add_int(line, r);
    add(line, " ticks");
    add_int(line, t);
    add(line, " key");
    add_int(line, key);
    add(line, "\n");
    print(line);
    int ok = r == 0 && t >= least_ticks(5000) && key == 'k';
    print(ok ? "lt-i: first sleep ok\n" : "lt-i: FAIL first sleep\n");
    failed |= !ok;
    tap_ok(r == 0 && t >= least_ticks(5000), "the first sleep, alone, returned 0 after the least ticks");
    tap_ok(key == 'k', "the key typed during the sleep was read after it");

    // With a child that sleeps longer: both asleep, this one wakes first.
    rorthox_system_run("libtest.elf idlechild");
    print("lt-i: second sleeping\n");
    tap_note("idle sleeping", 2);
    t = timed_sleep(3000, &r);
    strcpy(line, "lt-i: second woke r");
    add_int(line, r);
    add(line, " ticks");
    add_int(line, t);
    add(line, "\n");
    print(line);
    ok = r == 0 && t >= least_ticks(3000);
    print(ok ? "lt-i: second sleep ok\n" : "lt-i: FAIL second sleep\n");
    failed |= !ok;
    tap_ok(r == 0 && t >= least_ticks(3000), "the second sleep, with the child asleep too, returned 0 after the least ticks");
    if (registers_changed)
    {
        fail("idle", "registers changed, mask", registers_changed, registers_changed, 0);
        failed = 1;
    }
    registers_kept();
    print(failed ? "libtest idle: FAIL\n" : "libtest idle: done\n");
    tap_done();

    // The last process must not exit (that is a kernel panic): sleep on.
    while (1)
    {
        sleep(100000);
    }
    return 0;
}

// libtest.elf idlechild: started by idle_boot.
static int idle_child(int argc, char **argv)
{
    char line[160];
    if (argc != 2)
    {
        return 1;
    }
    print("lt-ic: sleeping\n");
    tap_note("idlechild sleeping", 1);
    int r;
    unsigned int t = timed_sleep(6000, &r);
    strcpy(line, "lt-ic: woke r");
    add_int(line, r);
    add(line, " ticks");
    add_int(line, t);
    add(line, "\n");
    print(line);
    int ok = r == 0 && t >= least_ticks(6000) && !registers_changed;
    print(ok ? "lt-ic: sleep ok\n" : "lt-ic: FAIL sleep\n");
    tap_ok(r == 0 && t >= least_ticks(6000), "the child's sleep returned 0 after the least ticks");
    registers_kept();
    return tap_done() | !ok;
}

// ---- ticks (syscall 19) ----

static unsigned int ticks_checked(void)
{
    return (unsigned int)call_checked(rorthox_get_ticks, 0, 0);
}

// int 0x80 with eax = 19 and esp = bad. The value in eax, and the esp the kernel gave back in
// *esp_back. esi keeps the real esp: the syscall must give it back unchanged.
static unsigned int ticks_with_esp(unsigned int bad, unsigned int *esp_back)
{
    unsigned int result, back;
    __asm__ volatile("mov %%esp, %%esi\n\t"
                     "mov %%edx, %%esp\n\t"
                     "mov %[number], %%eax\n\t"
                     "int %[vector]\n\t"
                     "mov %%esp, %%edx\n\t"
                     "mov %%esi, %%esp"
                     : "=&a"(result), "=d"(back)
                     : "d"(bad), [number] "i"(SYSCALL_GET_TICKS), [vector] "i"(RORTHOX_SYSCALL_VECTOR)
                     : "esi", "memory", "cc");
    *esp_back = back;
    return result;
}

// libtest.elf clock: see the top of the file.
static int clock_ticks(void)
{
    char line[160];
    int failed = 0;
    unsigned int start = ticks_checked();
    strcpy(line, "\nlt-t: start");
    add_hex(line, start);
    add(line, "\n");
    print(line);

    // Each sleep(50) waits for at least 7 delivered ticks.
    int ok = 1;
    for (int i = 0; i < 3; i++)
    {
        unsigned int before = ticks_checked();
        int r = sleep(50);
        unsigned int took = ticks_checked() - before;
        if (r != 0 || took < least_ticks(50) || took > 100)
        {
            fail("clock", "sleep(50) ticks", 50, (int)took, (int)least_ticks(50));
            ok = 0;
        }
    }
    print(ok ? "lt-t: sleeps ok\n" : "lt-t: FAIL sleeps\n");
    tap_ok(ok, "three sleep(50) took the least ticks, and at most 100");
    failed |= !ok;

    // Busy loop: the value goes up as ticks are delivered, never down, never by much.
    unsigned int last = ticks_checked(), calls = 0;
    int changes = 0;
    ok = 1;
    while (changes < 5 && calls < 2000000)
    {
        unsigned int now = ticks_checked();
        calls++;
        if (now != last)
        {
            if (now - last > 100)
            {
                fail("clock", "jump from", last, (int)now, (int)(last + 1u));
                ok = 0;
            }
            last = now;
            changes++;
        }
    }
    strcpy(line, ok && changes == 5 ? "lt-t: advanced 5 times\n" : "lt-t: FAIL advanced");
    if (!(ok && changes == 5))
    {
        add_int(line, changes);
        add(line, " times in");
        add_int(line, (int)calls);
        add(line, " calls\n");
        ok = 0;
    }
    print(line);
    tap_ok(ok, "the value went up 5 times, by 1..100 each");
    failed |= !ok;

    // A garbage esp: the handler reads nothing from the user stack. Repeated until at least 30
    // ticks have passed, so timer IRQs also come in while esp is garbage (right after the iret,
    // or between the mov and the int). Stops at the first wrong value.
    // The round limit only ends the loop if the ticks stop. A fixed count would be a speed
    // bound (a faster CPU does more rounds in 30 ticks), so it scales with the calls the busy
    // loop made in its 4 to 5 ticks: a round is 13 calls, so 30 ticks take about half that many
    // rounds on any accelerator, and the limit is 10 times as many. Never below 100000.
    unsigned int limit = 10 * calls;
    if (changes != 5 || limit < 100000)
        limit = 100000;
    static const unsigned int bad[] = { 0, 0xdeadbeef, 0xfffffffc, 0x3ff001 };
    ok = 1;
    unsigned int first = ticks_checked(), rounds = 0, passed = 0;
    while (ok && passed < 30 && rounds < limit)
    {
        for (unsigned i = 0; ok && i < sizeof(bad) / sizeof(bad[0]); i++)
        {
            unsigned int esp_back;
            unsigned int before = ticks_checked();
            unsigned int got = ticks_with_esp(bad[i], &esp_back);
            unsigned int after = ticks_checked();
            if (before == 0 || got - before > after - before || esp_back != bad[i])
            {
                strcpy(line, "libtest clock: FAIL garbage esp");
                add_hex(line, bad[i]);
                add(line, " got");
                add_hex(line, got);
                add(line, " between");
                add_hex(line, before);
                add_hex(line, after);
                add(line, " esp back");
                add_hex(line, esp_back);
                add(line, "\n");
                print(line);
                ok = 0;
            }
        }
        rounds++;
        passed = ticks_checked() - first;
    }
    strcpy(line, "lt-t: garbage esp rounds");
    add_int(line, (int)rounds);
    add(line, " limit");
    add_int(line, (int)limit);
    add(line, " ticks");
    add_int(line, (int)passed);
    add(line, " busy calls");
    add_int(line, (int)calls);
    add(line, "\n");
    print(line);
    ok &= passed >= 30;
    print(ok ? "lt-t: garbage esp ok\n" : "lt-t: FAIL garbage esp\n");
    tap_note("garbage esp rounds", (int)rounds);
    tap_note("garbage esp round limit", (int)limit);
    tap_note("busy loop calls", (int)calls);
    tap_ok(ok, "a garbage esp: a value between the calls around it, esp given back");
    failed |= !ok;

    if (registers_changed)
    {
        fail("clock", "registers changed, mask", registers_changed, registers_changed, 0);
        failed = 1;
    }
    else
    {
        print("lt-t: ebx esi edi ebp esp and stack kept\n");
    }
    tap_ok(!registers_changed, "ebx esi edi ebp esp and the stack word kept");
    print(failed ? "libtest clock: FAIL\n" : "libtest clock: done\n");
    return tap_done() | failed;
}

// ---- get_time (syscall 32) ----

// Seconds since 1970-01-01 of a date (year >= 1970) and time of day, all in UTC (days from civil
// date, Howard Hinnant's algorithm).
static unsigned int unix_seconds(unsigned int year, unsigned int month, unsigned int day, unsigned int hour,
                                 unsigned int minute, unsigned int second)
{
    year -= month <= 2;
    unsigned int era = year / 400;
    unsigned int year_of_era = year - era * 400;
    unsigned int day_of_year = (153 * (month > 2 ? month - 3 : month + 9) + 2) / 5 + day - 1;
    unsigned int day_of_era = year_of_era * 365 + year_of_era / 4 - year_of_era / 100 + day_of_year;
    unsigned int days = era * 146097 + day_of_era - 719468;
    return days * 86400 + hour * 3600 + minute * 60 + second;
}

static unsigned int parse_number(const char *text)
{
    unsigned int value = 0;
    for (; text && *text >= '0' && *text <= '9'; text++)
    {
        value = value * 10 + (unsigned int)(*text - '0');
    }
    return value;
}

// A result buffer with 8 guard bytes of 0xA5 on each side and 0xA5 in the result itself
struct time_slot
{
    uint8_t before[8];
    struct rorthox_time time;
    uint8_t after[8];
};

static void time_slot_fill(struct time_slot *slot)
{
    uint8_t *bytes = (uint8_t *)slot;
    for (unsigned int i = 0; i < sizeof(*slot); i++)
    {
        bytes[i] = 0xA5;
    }
}

static bool time_slot_guarded(const struct time_slot *slot)
{
    for (int i = 0; i < 8; i++)
    {
        if (slot->before[i] != 0xA5 || slot->after[i] != 0xA5)
        {
            return false;
        }
    }
    return true;
}

static bool time_fields_valid(const struct rorthox_time *t)
{
    return t->year >= 2000 && t->year <= 2099 && t->month >= 1 && t->month <= 12 && t->day >= 1 && t->day <= 31 &&
           t->hour <= 23 && t->minute <= 59 && t->second <= 59 && t->reserved == 0;
}

static unsigned int time_seconds(const struct rorthox_time *t)
{
    return unix_seconds(t->year, t->month, t->day, t->hour, t->minute, t->second);
}

// libtest.elf time <earliest> <latest>: see the top of the file.
static int get_time_checks(int argc, char **argv)
{
    unsigned int earliest = argc > 2 ? parse_number(argv[2]) : 0;
    unsigned int latest = argc > 3 ? parse_number(argv[3]) : 0;
    struct time_slot slot;

    time_slot_fill(&slot);
    int res = rorthox_get_time(&slot.time);
    tap_note("get_time result", res);
    tap_ok(res == 0, "get_time returns 0");
    tap_ok(time_fields_valid(&slot.time), "every field in range, reserved 0");
    tap_ok(time_slot_guarded(&slot), "nothing written around the result");
    unsigned int first = time_seconds(&slot.time);
    tap_note("seconds since 1970", (int)first);
    tap_ok(first >= earliest && first <= latest, "the time is in the range the test gave");

    // The clock moves on with the guest's time: a second call after a sleep is later, by about the sleep.
    sleep(1100);
    time_slot_fill(&slot);
    res = rorthox_get_time(&slot.time);
    unsigned int second = time_seconds(&slot.time);
    tap_ok(res == 0 && time_fields_valid(&slot.time) && time_slot_guarded(&slot), "a second call works");
    tap_ok(second >= first + 1 && second <= first + 10, "after a 1.1 s sleep the clock is 1 to 10 seconds later");
    tap_ok(second <= latest, "the second time is not later than the latest");

    // Pointers the program does not own for 8 bytes: -EFAULT and nothing written
    char *freed = malloc(4096);
    char *block = malloc(16);
    tap_ok(freed != 0 && block != 0, "malloc");
    free(freed);
    for (int i = 0; block && i < 16; i++)
    {
        block[i] = (char)0xA5;
    }
    // The top of the stack: its last 4 bytes are the program's, the 4 after them are not
    volatile uint8_t *stack_top = (volatile uint8_t *)(RORTHOX_PROGRAM_VIRTUAL_STACK_ADDRESS_START - 4);
    uint8_t stack_before[4];
    for (int i = 0; i < 4; i++)
    {
        stack_before[i] = stack_top[i];
    }
    result_is("get_time at NULL", 0, rorthox_get_time(0), -EFAULT);
    result_is("get_time in the kernel", 0x100000, rorthox_get_time((void *)0x100000), -EFAULT);
    result_is("get_time at the end of the address space", 0xfffffffc, rorthox_get_time((void *)0xfffffffc), -EFAULT);
    result_is("get_time in read-only memory", 0, rorthox_get_time((void *)"constant string"), -EFAULT);
    result_is("get_time in freed memory", 0, rorthox_get_time((void *)freed), -EFAULT);
    result_is("get_time across the end of the stack", 4, rorthox_get_time((void *)stack_top), -EFAULT);
    bool stack_same = true;
    for (int i = 0; i < 4; i++)
    {
        stack_same &= stack_top[i] == stack_before[i];
    }
    tap_ok(stack_same, "nothing written at the end of the stack");
    if (block)
    {
        // 16 bytes: the last 8 are the result's, one byte further is across the end
        result_is("get_time across the end of an allocation", 9, rorthox_get_time((void *)(block + 9)), -EFAULT);
        bool block_same = true;
        for (int i = 0; i < 16; i++)
        {
            block_same &= block[i] == (char)0xA5;
        }
        tap_ok(block_same, "nothing written into the allocation by the refused calls");
        result_is("get_time in an allocation's last 8 bytes", 8, rorthox_get_time((void *)(block + 8)), 0);
        free(block);
    }
    time_slot_fill(&slot);
    res = rorthox_get_time(&slot.time);
    tap_ok(res == 0 && time_fields_valid(&slot.time) && time_slot_guarded(&slot), "a call after the refused ones works");
    return tap_done();
}

// ---- irq_counts (syscall 34) ----

_Static_assert(RORTHOX_IRQ_LINES == 16, "two 8259A PICs have 16 lines");

#define IRQ_GUARD 0xA5
#define IRQ_ARENA_BYTES 128
#define IRQ_ARENA_START 16 // the buffer starts here, 16 guard bytes before it

static uint8_t irq_arena[IRQ_ARENA_BYTES];

static void irq_arena_fill(void)
{
    for (unsigned int i = 0; i < sizeof(irq_arena); i++)
    {
        irq_arena[i] = IRQ_GUARD;
    }
}

// Every arena byte outside [from, to) still holds the guard value.
static bool irq_arena_untouched_outside(unsigned int from, unsigned int to)
{
    for (unsigned int i = 0; i < sizeof(irq_arena); i++)
    {
        if ((i < from || i >= to) && irq_arena[i] != IRQ_GUARD)
        {
            return false;
        }
    }
    return true;
}

static uint32_t irq_arena_word(unsigned int offset)
{
    return (uint32_t)irq_arena[offset] | (uint32_t)irq_arena[offset + 1] << 8 | (uint32_t)irq_arena[offset + 2] << 16 |
           (uint32_t)irq_arena[offset + 3] << 24;
}

// A counter that was read before: not behind it, and not absurdly far ahead (a guard word is both).
static bool irq_counter_plausible(uint32_t now, uint32_t before)
{
    return now - before < 0x10000000u;
}

// The counters are written to irq_arena + start, size bytes asked for, `words` of them expected.
static void irq_size_case(const char *what, unsigned int start, unsigned int size, unsigned int words,
                          const uint32_t *before)
{
    irq_arena_fill();
    int res = rorthox_irq_counts(irq_arena + start, size);
    result_is(what, size, res, RORTHOX_IRQ_LINES);
    bool plausible = true;
    for (unsigned int i = 0; i < words; i++)
    {
        plausible &= irq_counter_plausible(irq_arena_word(start + 4 * i), before[i]);
    }
    tap_ok(plausible, "the counters written are counters");
    tap_ok(irq_arena_untouched_outside(start, start + 4 * words), "nothing written beyond the whole counters");
}

static int irq_checks(void)
{
    uint32_t before[RORTHOX_IRQ_LINES];
    uint32_t now[RORTHOX_IRQ_LINES];

    result_is("irq_counts", sizeof(before), rorthox_irq_counts(before, sizeof(before)), RORTHOX_IRQ_LINES);

    // Waiting for a key: the sendkey of the test comes after the ready line.
    tap_ready("libtest");
    rorthox_getkeyblock();
    rorthox_irq_counts(now, sizeof(now));
    tap_ok(now[1] - before[1] >= 1 && now[1] - before[1] < 0x10000000u, "IRQ 1 counted the key");
    tap_note("irq 1 grew by", (int)(now[1] - before[1]));

    // The timer: a 100 ms sleep is at least 10 ticks, and every counter only goes forward.
    sleep(100);
    uint32_t later[RORTHOX_IRQ_LINES];
    rorthox_irq_counts(later, sizeof(later));
    tap_ok(later[0] - now[0] >= 5 && later[0] - now[0] < 0x10000000u, "IRQ 0 grew by at least 5 over a 100 ms sleep");
    tap_note("irq 0 grew by", (int)(later[0] - now[0]));
    bool forward = true;
    for (int i = 0; i < RORTHOX_IRQ_LINES; i++)
    {
        forward &= irq_counter_plausible(later[i], before[i]);
    }
    tap_ok(forward, "no counter went back");

    // Whole counters only, at most 16 of them, nothing around them, at any address
    static const unsigned int sizes[][2] = {{4, 1}, {7, 1}, {8, 2}, {63, 15}, {64, 16}, {65, 16}, {68, 16}, {0xffffffffu, 16}};
    for (unsigned int i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++)
    {
        // 0xffffffff is legal when the buffer holds the 64 bytes that are written
        irq_size_case("irq_counts size", IRQ_ARENA_START, sizes[i][0], sizes[i][1], before);
    }
    for (unsigned int odd = 1; odd < 4; odd++)
    {
        irq_size_case("irq_counts unaligned", IRQ_ARENA_START + odd, 64, 16, before);
    }

    // A size below 4 is refused for every address, and nothing is written
    static const unsigned int small[] = {0, 1, 2, 3};
    for (unsigned int i = 0; i < sizeof(small) / sizeof(small[0]); i++)
    {
        irq_arena_fill();
        result_is("irq_counts small size", small[i], rorthox_irq_counts(irq_arena + IRQ_ARENA_START, small[i]), -EINVARG);
        tap_ok(irq_arena_untouched_outside(0, 0), "nothing written for a size below 4");
        result_is("irq_counts small size at NULL", small[i], rorthox_irq_counts(0, small[i]), -EINVARG);
    }

    // Buffers the program can't write for the bytes that would be written: -EFAULT, nothing written
    char *freed = malloc(4096);
    char *block = malloc(64);
    tap_ok(freed != 0 && block != 0, "malloc");
    free(freed);
    for (int i = 0; block && i < 64; i++)
    {
        block[i] = (char)IRQ_GUARD;
    }
    // The top of the stack: the first 60 of the 64 bytes are the program's, the last 4 are not
    volatile uint8_t *stack_top = (volatile uint8_t *)(RORTHOX_PROGRAM_VIRTUAL_STACK_ADDRESS_START - 60);
    uint8_t stack_before[60];
    for (int i = 0; i < 60; i++)
    {
        stack_before[i] = stack_top[i];
    }
    result_is("irq_counts at NULL", 0, rorthox_irq_counts(0, 64), -EFAULT);
    result_is("irq_counts in the kernel", 0x100000, rorthox_irq_counts((void *)0x100000, 64), -EFAULT);
    result_is("irq_counts at the end of the address space", 0xfffffffc, rorthox_irq_counts((void *)0xfffffffc, 64), -EFAULT);
    // Read back through volatile: the compiler may not assume a const array still holds its bytes
    static const uint8_t irq_rodata[64] = {1, 2, 3, 4, 5, 6, 7, 8};
    const volatile uint8_t *rodata = irq_rodata;
    uint8_t rodata_before[64];
    for (int i = 0; i < 64; i++)
    {
        rodata_before[i] = rodata[i];
    }
    result_is("irq_counts in read-only memory", 0, rorthox_irq_counts((void *)irq_rodata, 64), -EFAULT);
    bool rodata_same = true;
    for (int i = 0; i < 64; i++)
    {
        rodata_same &= rodata[i] == rodata_before[i];
    }
    tap_ok(rodata_same, "nothing written into the read-only memory");
    result_is("irq_counts in freed memory", 0, rorthox_irq_counts((void *)freed, 64), -EFAULT);
    // 60 bytes are the stack's, the last 4 of the 64 are not: nothing may be written, not even the 60
    result_is("irq_counts across the end of the stack", 60, rorthox_irq_counts((void *)stack_top, 64), -EFAULT);
    bool stack_same = true;
    for (int i = 0; i < 60; i++)
    {
        stack_same &= stack_top[i] == stack_before[i];
    }
    tap_ok(stack_same, "nothing written at the end of the stack");
    if (block)
    {
        result_is("irq_counts across the end of an allocation", 4, rorthox_irq_counts((void *)(block + 4), 64), -EFAULT);
        bool block_same = true;
        for (int i = 0; i < 64; i++)
        {
            block_same &= block[i] == (char)IRQ_GUARD;
        }
        tap_ok(block_same, "nothing written into the allocation by the refused call");
        // Two counters fit the last 8 bytes, and the size of 8 asks for no more
        result_is("irq_counts 8 bytes at an allocation end", 56, rorthox_irq_counts((void *)(block + 56), 8),
                  RORTHOX_IRQ_LINES);
        result_is("irq_counts the whole allocation", 0, rorthox_irq_counts((void *)block, 64), RORTHOX_IRQ_LINES);
        free(block);
    }
    rorthox_irq_counts(now, sizeof(now));
    result_is("irq_counts after the refused ones", sizeof(now), rorthox_irq_counts(now, sizeof(now)), RORTHOX_IRQ_LINES);
    return tap_done();
}

// libtest.elf spin|noter|napper|keyloop|selfkill|parent|orphan|killer|killres: the programs scripts/tests/kill.sh ends. A
// program a kill ended never sees the error of the call it was in. Where such a call would return it writes to
// address 0 instead of reporting: a page fault is no syscall, so the kill's end at the next call can't hide it, and
// the kernel logs "# fault" in place of "# exit <-EINTR>".
static void __attribute__((noinline)) kill_returned(void)
{
    // cppcheck-suppress nullPointer ; the fault is the point: it is the witness that a call returned
    *(volatile int *)0 = 1;
}

// "# <what> <pid>", so the test knows which process to kill.
static void kill_note_pid(const char *what)
{
    tap_note(what, rorthox_getpid());
}

// Never calls the kernel after its note: a kill reaches it in ring 3, by the timer tick or the key.
static void __attribute__((noreturn)) kill_spin(void)
{
    kill_note_pid("spin");
    for (;;)
    {
        __asm__ volatile("" : : : "memory");
    }
}

// A call to the kernel as soon as ring 3 runs again, with a line on the debug log each: after the kill
// no line may follow, because the call that comes next ends the process.
static void __attribute__((noreturn)) kill_noter(void)
{
    for (int i = 1;; i++)
    {
        tap_note("noter", i);
    }
}

static void __attribute__((noreturn)) kill_napper(void)
{
    kill_note_pid("napper");
    for (;;)
    {
        if (sleep(60000) != 0)
        {
            tap_fail("sleep", "returned an error");
        }
    }
}

// Waits for a key that never comes: it is in the background and the shell has the keys.
static int kill_keyloop(void)
{
    kill_note_pid("keyloop");
    rorthox_getkey_wait();
    kill_returned();
    return 1;
}

// An open file, written to, and then a wait for a key (as keyloop): the kill's end closes the file, which may have to
// wait for the disk, so it must run on the process's own kernel stack.
static int kill_keyfile(void)
{
    int fd = rorthox_open("0:/KILL.TXT", RORTHOX_FILE_WRITE);
    if (fd < 0 || rorthox_write(fd, "k", 1) != 1)
    {
        tap_fail("file", "no file to write");
        return 1;
    }
    kill_note_pid("keyfile");
    rorthox_getkey_wait();
    kill_returned();
    return 1;
}

// Reads a shipped program over and over: the filesystem lock is held by it much of the time, in a wait for the
// disk. Nothing a kill does may touch that wait.
static void __attribute__((noreturn)) kill_hog(void)
{
    char buffer[512];
    kill_note_pid("hog");
    for (;;)
    {
        int fd = rorthox_open("0:/SHELL.ELF", RORTHOX_FILE_READ);
        while (fd > 0 && rorthox_read(fd, buffer, sizeof(buffer)) > 0)
        {
        }
        rorthox_close(fd);
    }
}

static int kill_selfkill(void)
{
    kill_note_pid("selfkill");
    rorthox_kill(rorthox_getpid());
    kill_returned();
    return 1;
}

// Starts "libtest.elf orphan" and waits for it, for ever as far as it knows.
static int kill_parent(void)
{
    const char *words[] = {"libtest.elf", "orphan", 0};
    int child = 0;
    int status = 0;
    if (rorthox_spawn_line(words, true, &child) < 0)
    {
        tap_fail("spawn", "no child");
        return 1;
    }
    kill_note_pid("parent");
    tap_note("child", child);
    rorthox_wait(child, &status, 0);
    kill_returned();
    return 1;
}

// A child that outlives its parent: a note every 200 ms, and a kill ends it like any other process.
static void __attribute__((noreturn)) kill_orphan(void)
{
    kill_note_pid("orphan-pid");
    for (int i = 1;; i++)
    {
        tap_note("orphan", i);
        sleep(200);
    }
}

// Room for more processes than the kernel has slots.
#define KILL_LIST 32

// Starts "libtest.elf noter" in the background, lets it note for a while, kills it and notes "# killed <pid>" right
// after the kill returns: the noter can't run in between on one CPU, so no note of it may follow that line.
static int kill_killer(void)
{
    const char *words[] = {"libtest.elf", "noter", 0};
    int child = 0;
    if (rorthox_spawn_line(words, true, &child) < 0)
    {
        tap_fail("spawn", "no child");
        return 1;
    }
    sleep(50);
    int res = rorthox_kill(child);
    tap_note("killed", child);
    return res == 0 ? 0 : 1;
}

// kill (syscall 42) with pids that name no process, then with a console's shell: each is refused with its
// error and the shells live on.
static int kill_results(void)
{
    struct rorthox_process_info list[KILL_LIST];
    int count = rorthox_process_list(list, sizeof(list));
    int leader = 0;
    for (int i = 0; i < count && i < KILL_LIST; i++)
    {
        if (list[i].flags & RORTHOX_PROCESS_LEADER)
        {
            leader = list[i].pid;
        }
    }
    tap_ok(leader > 0, "a console's shell is in the process list");
    int self = rorthox_getpid();
    tap_ok(rorthox_kill(0) == -ESRCH, "kill 0 is -ESRCH");
    tap_ok(rorthox_kill(-1) == -ESRCH, "kill -1 is -ESRCH");
    tap_ok(rorthox_kill(self + 1000) == -ESRCH, "kill of a pid nobody has is -ESRCH");
    tap_ok(rorthox_kill(leader) == -EPERM, "kill of a console's shell is -EPERM");
    // Still alive and still the shell's console: it is on the list, with its leader flag.
    count = rorthox_process_list(list, sizeof(list));
    bool alive = false;
    for (int i = 0; i < count && i < KILL_LIST; i++)
    {
        alive |= list[i].pid == leader && (list[i].flags & RORTHOX_PROCESS_LEADER);
    }
    tap_ok(alive, "the shell is still there after the refused kill");
    return tap_done();
}

int main(int argc, char **argv)
{
    if (argc == 0)
    {
        // The kernel starts shell.elf on every console: the copies on consoles 2 to 4 only wait for a
        // key that never comes (their console is never shown), so console 1's is the program that runs
        const char *console = getenv("CONSOLE");
        while (console && strncmp(console, "1", 2) != 0)
        {
            rorthox_getkeyblock();
        }
        // They run now and wait; after this only this program (and its child) goes idle, always
        // from a sleep
        sleep(500);
        return idle_boot();
    }
    const char *mode = argc > 1 ? argv[1] : "";
    if (strncmp(mode, "sleep", 6) == 0)
    {
        return sleeper(argc, argv);
    }
    if (strncmp(mode, "sleeppeer", 10) == 0)
    {
        return sleep_peer(argc, argv);
    }
    if (strncmp(mode, "idlechild", 10) == 0)
    {
        return idle_child(argc, argv);
    }
    if (strncmp(mode, "printc", 7) == 0)
    {
        return colours();
    }
    if (strncmp(mode, "keys", 5) == 0)
    {
        return raw_keys();
    }
    if (strncmp(mode, "poll", 5) == 0)
    {
        return poll_keys();
    }
    if (strncmp(mode, "cursor", 7) == 0)
    {
        return cursor();
    }
    if (strncmp(mode, "readline", 9) == 0)
    {
        return edit_line();
    }
    if (strncmp(mode, "clock", 6) == 0)
    {
        return clock_ticks();
    }
    if (strncmp(mode, "time", 5) == 0)
    {
        return get_time_checks(argc, argv);
    }
    if (strncmp(mode, "irqs", 5) == 0)
    {
        return irq_checks();
    }
    if (strncmp(mode, "spin", 5) == 0)
    {
        kill_spin();
    }
    if (strncmp(mode, "noter", 6) == 0)
    {
        kill_noter();
    }
    if (strncmp(mode, "napper", 7) == 0)
    {
        kill_napper();
    }
    if (strncmp(mode, "keyloop", 8) == 0)
    {
        return kill_keyloop();
    }
    if (strncmp(mode, "keyfile", 8) == 0)
    {
        return kill_keyfile();
    }
    if (strncmp(mode, "hog", 4) == 0)
    {
        kill_hog();
    }
    if (strncmp(mode, "selfkill", 9) == 0)
    {
        return kill_selfkill();
    }
    if (strncmp(mode, "parent", 7) == 0)
    {
        return kill_parent();
    }
    if (strncmp(mode, "orphan", 7) == 0)
    {
        kill_orphan();
    }
    if (strncmp(mode, "killres", 8) == 0)
    {
        return kill_results();
    }
    if (strncmp(mode, "killer", 7) == 0)
    {
        return kill_killer();
    }
    print("libtest: usage libtest.elf printc|keys|poll|cursor|readline|sleep|clock|time|irqs|spin|noter|napper|keyloop|keyfile|selfkill|parent|orphan|killer|killres\n");
    return 1;
}
