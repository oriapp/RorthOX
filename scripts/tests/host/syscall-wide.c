/*
 * Host check of 64-bit syscall arguments (scripts/tests/syscall-table.sh), against the kernel
 * header gen-syscalls.py writes for a fixture table with two rows of its own:
 *   seek64  int (int64_t off, int fd)                   words: off low, off high, fd
 *   span64  int (int fd, uint64_t from, uint64_t to)    words: fd, from low, from high, to low, to high
 *   words   the entry builds each 64-bit argument from its two words, low word first, and passes
 *           the one-word arguments on from the words after them
 *   high    on a 64-bit host, bits above 32 in a word are not part of the argument
 *   host    HOST_SYSCALL (host.h) splits a 64-bit value into the same words
 *   counts  the row's argument count and word count (the panic line prints that many words)
 * The file also compiles with i686-elf-gcc, where uintptr_t is one 32-bit word.
 * Prints "syscall-wide host check: <failed> of <cases> cases failed".
 */
#include <stddef.h>
#include <stdint.h>
#include "host.h"
#include "isr80h/syscall.h"

_Static_assert(SYSCALL_NARGS_seek64 == 2 && SYSCALL_NWORDS_seek64 == 3, "seek64: two arguments in three words");
_Static_assert(SYSCALL_NARGS_span64 == 3 && SYSCALL_NWORDS_span64 == 5, "span64: three arguments in five words");

static int cases, failed;
static int64_t got_off;
static int got_fd;
static uint64_t got_from, got_to;

static void check(int ok, const char *what)
{
    cases++;
    if (!ok)
    {
        failed++;
        printf("  not ok %s\n", what);
    }
}

SYSCALL_DEFINE2(seek64, int64_t, off, int, fd)
{
    got_off = off;
    got_fd = fd;
    return 0;
}

SYSCALL_DEFINE3(span64, int, fd, uint64_t, from, uint64_t, to)
{
    got_fd = fd;
    got_from = from;
    got_to = to;
    return 0;
}

static void seek64(uintptr_t w0, uintptr_t w1, uintptr_t w2)
{
    got_off = 0;
    got_fd = 0;
    syscall_entry_seek64(&(const struct syscall_args){ .arg = { w0, w1, w2 } });
}

int main(void)
{
    seek64(0x55667788U, 0x11223344U, 7);
    check(got_off == 0x1122334455667788LL && got_fd == 7, "words: seek64 gets 0x1122334455667788 and 7");
    seek64(0xffffffffU, 0xffffffffU, (uintptr_t)-1);
    check(got_off == -1 && got_fd == -1, "words: all ones is -1 for both arguments");
    seek64(0, 0x80000000U, 0);
    check(got_off == INT64_MIN && got_fd == 0, "words: the high word carries the sign");
    seek64(0xffffffffU, 0, 1);
    check(got_off == 0xffffffffLL && got_fd == 1, "words: a low word with its top bit set stays positive");

    syscall_entry_span64(&(const struct syscall_args){ .arg = { 3, 0x9abcdef0U, 0x12345678U, 2, 0xfedcba98U } });
    check(got_fd == 3 && got_from == 0x123456789abcdef0ULL && got_to == 0xfedcba9800000002ULL,
          "words: span64 takes from from words 1-2 and to from words 3-4");

#if UINTPTR_MAX > 0xffffffffU
    // A word on this host is 8 bytes; only its low 32 bits travel in an i686 register.
    seek64((uintptr_t)0xaaaaaaaa55667788ULL, (uintptr_t)0xbbbbbbbb11223344ULL, 7);
    check(got_off == 0x1122334455667788LL, "high: bits above a word are not part of the argument");
#endif

    got_off = 0;
    HOST_SYSCALL(seek64, 0x1122334455667788LL, 7);
    check(got_off == 0x1122334455667788LL && got_fd == 7, "host: HOST_SYSCALL splits a 64-bit value");
    HOST_SYSCALL(span64, 5, 0x0102030405060708ULL, -2);
    check(got_fd == 5 && got_from == 0x0102030405060708ULL && got_to == (uint64_t)-2,
          "host: HOST_SYSCALL puts each argument in its words");

    check(SYSCALL_ARG_BYTES_seek64_0 == 8 && SYSCALL_ARG_BYTES_seek64_1 == SYSCALL_WORD_BYTES,
          "counts: a 64-bit argument takes 8 bytes, an int one word");

    printf("syscall-wide host check: %d of %d cases failed\n", failed, cases);
    return failed != 0;
}
