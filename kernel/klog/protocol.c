#include "include/kernel/protocol.h"
#include "include/kernel/kconfig.h"
#include "include/kernel/tty.h"
#include "kernel.h"
#include "status.h"
#include "string/string.h"

/*
 * The kernel's test protocol lines, and the rule that keeps a program's syscall 26 lines from
 * passing for them. Every kernel protocol line is written here, with its word from the table
 * the rule checks, so a new kind of line is refused from programs without a new check.
 */

static const char *const protocol_words[] = {
    [PROTOCOL_END] = "end",
    [PROTOCOL_FAULT] = "fault",
    [PROTOCOL_EXIT] = "exit",
    [PROTOCOL_DEBUG_EXIT] = "debug-exit",
    [PROTOCOL_PROFILE] = "profile",
    [PROTOCOL_PLEDGE] = "pledge",
    [PROTOCOL_HALT] = "halt",
};
_Static_assert(ARRAY_SIZE(protocol_words) == PROTOCOL_KINDS, "one word for every protocol line kind");

void protocol_line(enum protocol_kind kind, const char *value, const char *text)
{
    // The one switch: release builds write no protocol line.
    if (!IS_ENABLED(CONFIG_TEST_HOOKS) || (unsigned int)kind >= PROTOCOL_KINDS)
    {
        return;
    }

    dbg_puts("# ");
    dbg_puts(protocol_words[kind]);
    if (value && *value)
    {
        dbg_puts(" ");
        dbg_puts_printable(value);
    }
    if (text && *text)
    {
        dbg_puts(" ");
        dbg_puts_printable(text);
    }
    dbg_puts("\n");
}

// The next word of *line (split on spaces, as awk and the harness readers split it): its start,
// and its length in *length (0 at the end of the line). *line moves past it.
static const char *protocol_next_word(const char **line, int *length)
{
    const char *p = *line;
    while (*p == ' ')
    {
        p++;
    }
    const char *word = p;
    while (*p && *p != ' ')
    {
        p++;
    }
    *length = p - word;
    *line = p;
    return word;
}

static int protocol_word_is(const char *word, int length, const char *want)
{
    int i = 0;
    while (i < length && want[i] && word[i] == want[i])
    {
        i++;
    }
    return i == length && !want[i];
}

int protocol_program_line(const char *line)
{
    // 0. Printable ASCII only: one line, and never the panic line, which starts with ESC.
    for (int i = 0; line[i]; i++)
    {
        unsigned char c = line[i];
        if (c < 0x20 || c > 0x7e)
        {
            return -EINVARG;
        }
    }

    const char *p = line;
    int first_length;
    int second_length;
    const char *first = protocol_next_word(&p, &first_length);
    const char *second = protocol_next_word(&p, &second_length);

    // 1. "#" and a kernel line's word, whatever follows (" # exit 0 x" and "#  end x" too).
    if (protocol_word_is(first, first_length, "#"))
    {
        for (int i = 0; i < PROTOCOL_KINDS; i++)
        {
            if (protocol_word_is(second, second_length, protocol_words[i]))
            {
                return -EINVARG;
            }
        }
    }

    // 2. TAP's "Bail out!", kept for the kernel. Without regard to case, as TAP readers take it.
    if (istrncmp(first, "Bail out!", 9) == 0)
    {
        return -EINVARG;
    }

    // 3. A kernel log line, "<E|W|I|D> [<ticks>] <subsys>: <text>": a level letter, then "[".
    if (first_length == 1 && (*first == 'E' || *first == 'W' || *first == 'I' || *first == 'D') &&
        second_length > 0 && *second == '[')
    {
        return -EINVARG;
    }

    return 0;
}
