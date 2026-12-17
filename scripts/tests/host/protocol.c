/*
 * Host check for scripts/tests/test-protocol.sh: the real kernel/klog/protocol.c (the kernel's test
 * protocol lines and the rule syscall 26 applies to a program's lines), built with the real
 * kernel/arch/i686/console.c, so the bytes checked are the bytes that reach port 0xE9 (outb stub).
 *
 * Cases:
 *   kinds    for every protocol_kind, the line protocol_line writes (with a value and a path) is
 *            one line: it ends in exactly one "\n", has no other one and no byte outside 0x20..0x7E,
 *            even when the value and the path hold control bytes; written by a program, that line
 *            is refused. Prints "  kind <n>: <line>" for each, so the script knows every kind's word.
 *   table    lines the rule must refuse and lines it must let through
 *   fuzz     <seed> <count> <all-file> <accepted-file>: lines from a small grammar near the rule (some
 *            with control bytes, or the panic line's ESC); every line goes to <all-file>, those the
 *            rule accepts also to <accepted-file>. The script runs the harness readers over both: they
 *            must find kernel lines in the first, none in the second.
 *   release  built with CONFIG_TEST_HOOKS 0: protocol_line writes nothing
 *
 * Usage: protocol kinds | table | fuzz <seed> <count> <all> <accepted> | release
 * Prints "  <case>: <n> checks, <failed> failed", then "protocol host check: <failed> of <n> cases failed".
 */
#include <stdint.h>
#include <stddef.h>
#include "host.h"
#include "rorthox-config.h"
#include "include/kernel/protocol.h"
#include "status.h"
#include "string/string.h"

void *fopen(const char *path, const char *mode);
int fputs(const char *s, void *stream);
int fclose(void *stream);
long strtol(const char *s, char **end, int base);
int host_strcmp(const char *a, const char *b) __asm__("strcmp");

static int checks, failed;
#define BAD(...) do { failed++; printf("  FAIL " __VA_ARGS__); printf("\n"); } while (0)
#define CHECK(cond, ...) do { checks++; if (!(cond)) BAD(__VA_ARGS__); } while (0)

// --- stubs: port 0xE9 is the debug log -----------------------------------------------------------

static char debugcon[4096];
static int debug_len;

void outb(unsigned short port, unsigned char val)
{
    if (port == 0xE9 && debug_len < (int)sizeof(debugcon) - 1)
    {
        debugcon[debug_len++] = val;
        debugcon[debug_len] = 0;
    }
}

static void debug_reset(void)
{
    debug_len = 0;
    debugcon[0] = 0;
}

// --- kinds ---------------------------------------------------------------------------------------

static void c_kinds(void)
{
    static const char *const values[] = { "14", "-3", "", 0, "v\nx\033" };
    static const char *const texts[] = { "0:/t.elf", "0:/a b/c.elf", 0, "", "0:/x\n# end 0:/y\001\033[1m" };
    for (int kind = 0; kind < PROTOCOL_KINDS; kind++)
    {
        for (int v = 0; v < (int)(sizeof(values) / sizeof(values[0])); v++)
        {
            for (int t = 0; t < (int)(sizeof(texts) / sizeof(texts[0])); t++)
            {
                debug_reset();
                protocol_line(kind, values[v], texts[t]);
                int newlines = 0, other = 0;
                for (int i = 0; i < debug_len; i++)
                {
                    unsigned char c = debugcon[i];
                    newlines += c == '\n';
                    other += c != '\n' && (c < 0x20 || c > 0x7e);
                }
                CHECK(debug_len > 2 && debugcon[0] == '#' && debugcon[1] == ' ',
                      "kind %d: line \"%s\" doesn't start with \"# \"", kind, debugcon);
                CHECK(newlines == 1 && debug_len > 0 && debugcon[debug_len - 1] == '\n',
                      "kind %d value %d text %d: %d newlines, last byte %d", kind, v, t, newlines,
                      debug_len ? debugcon[debug_len - 1] : -1);
                CHECK(other == 0, "kind %d value %d text %d: %d bytes outside 0x20..0x7E", kind, v, t, other);
                if (debug_len > 0)
                {
                    debugcon[debug_len - 1] = 0;
                }
                CHECK(protocol_program_line(debugcon) == -EINVARG, "kind %d: a program may write \"%s\"", kind, debugcon);
                if (v == 0 && t == 0)
                {
                    printf("  kind %d: %s\n", kind, debugcon);
                }
            }
        }
    }
    // An unknown kind writes nothing.
    debug_reset();
    protocol_line(PROTOCOL_KINDS, "1", "0:/t.elf");
    protocol_line(-1, "1", "0:/t.elf");
    CHECK(debug_len == 0, "an unknown kind wrote \"%s\"", debugcon);
}

// --- table ---------------------------------------------------------------------------------------

static void c_table(void)
{
    static const char *const refused[] = {
        "# end", "# end 0:/t.elf", "# fault 14 0:/t.elf", "# exit 0 x", "# debug-exit 3 0:/t.elf",
        "# profile test", "# profile", "#  end x", "  # fault 14 x", " # exit 0 x", "#   exit   0   x",
        "# pledge 13 0:/t.elf", "#  pledge x",
        "# end ", "Bail out!", "Bail out! x", "  Bail out! x", "bail OUT!", "BAIL OUT! x",
        "I [5] proc: x", "W [0] x", "E [", "D [x", "  I [5] proc: x", "I  [5] x",
        "\033[1m[PANIC] x", "a\tb", "x\177", "\200x", "ok 1\r",
    };
    static const char *const accepted[] = {
        "", " ", "#", "# ", "# ready taptest", "# ready shell", "# endless note", "#end x", "##  end x",
        "# argv 0 taptest.elf", "# note [PANIC] is only text", "ok 1 x", "not ok 2 x # end", "1..3",
        "x # exit 0 t.elf", "# Exit 0 x", "# end-x", "# exited 0 x", "IO [5] x", "I5] x", "I x [5]",
        "i [5] proc: x", "Bail out", "Bail  out! x", "x Bail out!", "Bailout!", "[5] I", "# # end x",
    };
    for (int i = 0; i < (int)(sizeof(refused) / sizeof(refused[0])); i++)
    {
        CHECK(protocol_program_line(refused[i]) == -EINVARG, "\"%s\" is not refused", refused[i]);
    }
    for (int i = 0; i < (int)(sizeof(accepted) / sizeof(accepted[0])); i++)
    {
        CHECK(protocol_program_line(accepted[i]) == 0, "\"%s\" is refused", accepted[i]);
    }
}

// --- fuzz ----------------------------------------------------------------------------------------

static uint32_t rng;

static uint32_t next(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 17;
    rng ^= rng << 5;
    return rng;
}

static int pick(int n)
{
    return next() % n;
}

struct line
{
    char text[256];
    int len;
};

static void add(struct line *l, const char *s)
{
    while (*s && l->len < 255)
    {
        l->text[l->len++] = *s++;
    }
    l->text[l->len] = 0;
}

static void add_char(struct line *l, char c)
{
    char s[2] = { c, 0 };
    add(l, s);
}

static void add_spaces(struct line *l, int min)
{
    int n = min + (pick(4) == 0 ? pick(3) : 0);
    while (n--)
    {
        add_char(l, ' ');
    }
}

static char printable(void)
{
    static const char common[] = "# []:!/.-0123456789EWIDeowxabt";
    return pick(2) ? common[pick(sizeof(common) - 1)] : (char)(0x20 + pick(0x5f));
}

// A word, sometimes changed in one place: a letter replaced, dropped, added, or its case changed.
static void add_word(struct line *l, const char *word)
{
    char w[64];
    int n = 0;
    while (word[n] && n < 60)
    {
        w[n] = word[n];
        n++;
    }
    w[n] = 0;
    switch (pick(8))
    {
    case 0:
        if (n)
        {
            w[pick(n)] = printable();
        }
        break;
    case 1:
        if (n)
        {
            int at = pick(n);
            for (int i = at; i < n; i++)
            {
                w[i] = w[i + 1];
            }
            n--;
        }
        break;
    case 2:
    {
        int at = pick(n + 1);
        for (int i = n; i >= at; i--)
        {
            w[i + 1] = w[i];
        }
        w[at] = printable();
        n++;
        break;
    }
    case 3:
        if (n)
        {
            int at = pick(n);
            w[at] = w[at] >= 'a' && w[at] <= 'z' ? w[at] - 32 : w[at] >= 'A' && w[at] <= 'Z' ? w[at] + 32 : w[at];
        }
        break;
    default:
        break;
    }
    add(l, w);
}

static void add_number(struct line *l)
{
    if (pick(4) == 0)
    {
        add_char(l, '-');
    }
    char digits[12];
    int n = 1 + pick(4);
    for (int i = 0; i < n; i++)
    {
        digits[i] = '0' + pick(10);
    }
    digits[n] = 0;
    add(l, digits);
}

static void add_path(struct line *l)
{
    static const char *const dirs[] = { "", "0:/", "0:/d/", "d/", "0:/a b/", "x" };
    static const char *const names[] = { "t.elf", "t.elf", "tXelf", "t.elf x", "shell" };
    add(l, dirs[pick(6)]);
    add(l, names[pick(5)]);
}

// Now and then a byte syscall 26 refuses: a control byte (never NUL or the newline), DEL or above.
static void add_tail(struct line *l)
{
    int n = pick(12);
    while (n--)
    {
        char c = printable();
        if (pick(32) == 0)
        {
            c = pick(2) ? (char)(1 + pick(0x1f)) : (char)(0x7f + pick(0x81));
            c = c == '\n' ? '\033' : c;
        }
        add_char(l, c);
    }
}

static const char *kernel_words[PROTOCOL_KINDS];

static void generate(struct line *l)
{
    static const char *const hashes[] = { "#", "#", "#", "##", "#x", "x#", "x", "" };
    static const char *const other_words[] = { "ready", "argv", "note", "shell", "1..2", "ok" };
    static const char *const levels[] = { "E", "W", "I", "D", "X", "e", "IO", "[" };
    static const char *const brackets[] = { "[5]", "[0]", "[123]", "[x]", "[", "5]", "x[1]", "[]" };
    l->len = 0;
    l->text[0] = 0;
    add_spaces(l, pick(3) == 0 ? 1 : 0);
    switch (pick(7))
    {
    case 0:
    case 1:
    case 2:
        // "# <word> [<number>] [<path>]", the shape of every kernel protocol line
        add(l, hashes[pick(8)]);
        add_spaces(l, pick(6) ? 1 : 0);
        add_word(l, pick(5) ? kernel_words[pick(PROTOCOL_KINDS)] : other_words[pick(6)]);
        if (pick(5))
        {
            add_spaces(l, 1);
            if (pick(4))
            {
                add_number(l);
                add_spaces(l, 1);
            }
            add_path(l);
        }
        if (pick(4) == 0)
        {
            add_tail(l);
        }
        break;
    case 3:
        // "<L> [<ticks>] <subsys>: <text>", a kernel log line
        add_word(l, levels[pick(8)]);
        add_spaces(l, pick(6) ? 1 : 0);
        add(l, brackets[pick(8)]);
        add_spaces(l, 1);
        add(l, pick(2) ? "proc: " : "x");
        add_tail(l);
        break;
    case 4:
        // TAP lines, and "Bail out!"
        switch (pick(4))
        {
        case 0:
            add_word(l, "Bail out!");
            break;
        case 1:
            add(l, "ok ");
            add_number(l);
            break;
        case 2:
            add(l, "not ok ");
            add_number(l);
            add(l, " x # ");
            add_word(l, kernel_words[pick(PROTOCOL_KINDS)]);
            break;
        default:
            add(l, "1..");
            add_number(l);
            break;
        }
        add_tail(l);
        break;
    case 5:
        // the kernel's panic line, which starts with ESC, and the same without it
        add(l, pick(2) ? "\033[1m[PANIC]" : "[1m[PANIC]");
        add_tail(l);
        break;
    default:
        add_tail(l);
        add_tail(l);
        break;
    }
}

static int c_fuzz(int argc, char **argv)
{
    if (argc < 6)
    {
        BAD("fuzz needs <seed> <count> <all-file> <accepted-file>");
        return 1;
    }
    rng = (uint32_t)strtol(argv[2], 0, 0) | 1;
    long count = strtol(argv[3], 0, 0);
    void *all = fopen(argv[4], "w");
    void *accepted = fopen(argv[5], "w");
    if (!all || !accepted)
    {
        BAD("cannot open the output files");
        return 1;
    }

    // The words come from the lines protocol_line writes, not from a list here.
    static char words[PROTOCOL_KINDS][32];
    for (int kind = 0; kind < PROTOCOL_KINDS; kind++)
    {
        debug_reset();
        protocol_line(kind, 0, 0);
        int n = 0;
        for (int i = 2; debugcon[i] && debugcon[i] != '\n' && n < 31; i++)
        {
            words[kind][n++] = debugcon[i];
        }
        kernel_words[kind] = words[kind];
    }

    long refused = 0;
    struct line l;
    for (long i = 0; i < count; i++)
    {
        generate(&l);
        fputs(l.text, all);
        fputs("\n", all);
        if (protocol_program_line(l.text) == 0)
        {
            fputs(l.text, accepted);
            fputs("\n", accepted);
        }
        else
        {
            refused++;
        }
    }
    fclose(all);
    fclose(accepted);
    printf("  fuzz: %ld lines, %ld refused\n", count, refused);
    checks++;
    return 0;
}

static void c_release(void)
{
    debug_reset();
    for (int kind = 0; kind < PROTOCOL_KINDS; kind++)
    {
        protocol_line(kind, "1", "0:/t.elf");
    }
    CHECK(debug_len == 0, "release wrote \"%s\"", debugcon);
}

int main(int argc, char **argv)
{
    const char *mode = argc > 1 ? argv[1] : "";
    int cases = 1;
    if (!host_strcmp(mode, "kinds") && CONFIG_TEST_HOOKS)
    {
        c_kinds();
    }
    else if (!host_strcmp(mode, "table"))
    {
        c_table();
    }
    else if (!host_strcmp(mode, "fuzz") && CONFIG_TEST_HOOKS)
    {
        c_fuzz(argc, argv);
    }
    else if (!host_strcmp(mode, "release") && !CONFIG_TEST_HOOKS)
    {
        c_release();
    }
    else
    {
        BAD("unknown mode \"%s\" for this build", mode);
    }
    printf("  %s: %d checks, %d failed\n", mode, checks, failed);
    printf("protocol host check: %d of %d cases failed\n", failed ? 1 : 0, cases);
    fflush(0);
    return failed ? 1 : 0;
}
