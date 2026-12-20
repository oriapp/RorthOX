/*
 * Host check for scripts/tests/readline-history.sh: the real rorthox_history_add() and
 * rorthox_terminal_readline_history() (programs/stdlib/src/rorthox.c), built with the host C
 * compiler. The script builds rorthox.c and string.c on their own and puts "user_" in front of
 * every symbol (objcopy --prefix-symbols), so nothing clashes with the host C library. The key
 * syscall (user_rorthox_getkey_wait, which never returns 0) plays a script of integer keys; the
 * echo and cursor syscalls are recorded and drive an 80 x 25 screen model that writes, wraps and
 * scrolls like the kernel terminal (the same model as readline.c).
 *
 * The rules (docs: shell and keyboard behaviour, history), kept here as a plain model:
 *  - the history keeps the last RORTHOX_HISTORY_ENTRIES (16) non-empty lines, the oldest goes; a
 *    line equal to the newest entry isn't stored again; a line is cut to 1023 bytes;
 *  - Up shows the previous entry (and stays at the oldest), Down the next one; Down past the
 *    newest brings back the line that was typed before the first Up; with no history, or with
 *    NULL, both keys are ignored;
 *  - a shown line is edited like a typed one (cursor at its end), is cut to what the buffer takes
 *    (and 1023 echoed characters); a shown line that fills the buffer ignores text keys and waits
 *    for Enter, but once an edit makes room, the old rule applies again: the read returns as soon
 *    as a typed character fills the line (the keys after it stay for the next read);
 *  - an edit to a shown line is lost when Up or Down moves to another entry (the entry is read
 *    from the history again);
 *  - the screen shows exactly the line behind the prompt after every replacement: no character
 *    left from a longer line, the prompt and the rows above unchanged, the cursor at the end of
 *    the line when the read returns. Echo off makes no terminal call.
 *
 * Prints "readline-history host check: <failed> of <cases> cases failed".
 */
#include "host.h"
#include "rorthox.h"

void user_rorthox_history_add(struct rorthox_history *history, const char *line);
void user_rorthox_terminal_readline_history(char *out, int max, _Bool output_while_typing,
                                            const struct rorthox_readline *options);

int strcmp(const char *a, const char *b);
void *memset(void *s, int c, unsigned long n);
void *memcpy(void *d, const void *s, unsigned long n);
int memcmp(const void *a, const void *b, unsigned long n);
unsigned long strlen(const char *s);
int snprintf(char *buf, unsigned long size, const char *format, ...);
#define snprintf_name(buf, ...) snprintf(buf, sizeof(buf), __VA_ARGS__)

#define BS 0x08
#define ENTER 0x0d
#define GUARD 0xA5
#define BEFORE 16
#define AREA (2048 + 64)
#define UP RORTHOX_KEY_UP
#define DOWN RORTHOX_KEY_DOWN
#define LEFT RORTHOX_KEY_LEFT
#define RIGHT RORTHOX_KEY_RIGHT
#define HOME RORTHOX_KEY_HOME
#define END RORTHOX_KEY_END
#define DEL RORTHOX_KEY_DELETE

#define COLS 80
#define CELLS (COLS * 25)
#define SLOTS 16
#define LIMIT 1023

static const int *keys;
static int next_key;
static int key_count;
static int overrun;
static int echo_count;
static int move_count;

static unsigned char screen[CELLS];
static unsigned char above[CELLS];
static int cursor;
static int origin;
static int scrolls;
static int screen_bad;
static char screen_why[120];

static void screen_fail(const char *why)
{
    if (!screen_bad++)
    {
        int k = 0;
        for (; why[k] && k < (int)sizeof(screen_why) - 1; k++)
            screen_why[k] = why[k];
        screen_why[k] = 0;
    }
}

static void screen_put(unsigned char c)
{
    if (cursor < origin)
        screen_fail("wrote before the line's start");
    if (c == '\n')
        cursor = cursor - cursor % COLS + COLS;
    else if (c == BS)
    {
        screen_fail("echoed a backspace");
        if (cursor > 0)
            screen[--cursor] = ' ';
        return;
    }
    else
        screen[cursor++] = c;
    if (cursor >= CELLS)
    {
        for (int i = 0; i < CELLS - COLS; i++)
            screen[i] = screen[i + COLS];
        for (int i = CELLS - COLS; i < CELLS; i++)
            screen[i] = ' ';
        cursor -= COLS;
        origin -= COLS;
        scrolls++;
    }
}

int user_rorthox_getkey_wait()
{
    if (next_key >= key_count)
    {
        overrun = 1;
        return 13;
    }
    return keys[next_key++];
}

void user_rorthox_putchar(char c)
{
    echo_count++;
    screen_put((unsigned char)c);
}

int user_rorthox_terminal_move_cursor(int delta)
{
    move_count++;
    // The kernel refuses moves off the page; readline must never need one.
    if (delta < -cursor || delta > CELLS - 1 - cursor)
    {
        screen_fail("cursor move off the page");
        return -1;
    }
    cursor += delta;
    if (cursor < origin)
        screen_fail("cursor moved before the line's start");
    return 0;
}

// Not used by readline; rorthox.c needs them to link.
void *user_rorthox_malloc(unsigned long size)
{
    return 0;
}

void *user_rorthox_free(void *ptr)
{
    return 0;
}

int user_rorthox_system(void *arguments)
{
    return -1;
}

// The shell's program search (not used by readline) needs these to link.
const char *user_rorthox_environment(unsigned int *length)
{
    *length = 0;
    return 0;
}

int user_rorthox_spawn(const char *path, const void *argv, unsigned int argv_len, const void *env,
                       unsigned int env_len, unsigned int flags)
{
    return -1;
}

char *user_getenv(const char *name)
{
    return 0;
}

// A fresh screen: rows of known text above, "> " right before (col,row), blanks from there on.
static void screen_setup(int col, int row)
{
    for (int i = 0; i < CELLS; i++)
        screen[i] = 'A' + (i * 7 + i / COLS) % 26;
    origin = cursor = row * COLS + col;
    if (origin >= 1)
        screen[origin - 1] = ' ';
    if (origin >= 2)
        screen[origin - 2] = '>';
    for (int i = origin; i < CELLS; i++)
        screen[i] = ' ';
    for (int i = 0; i < CELLS; i++)
        above[i] = screen[i];
    scrolls = 0;
    screen_bad = 0;
    screen_why[0] = 0;
}

// The screen after the read: everything before the line as it was (moved up by the scrolls), the
// line's text, then blanks; the cursor right after the line.
static void screen_check(const char *line, int len)
{
    int start = origin + scrolls * COLS;
    if (origin < 0)
    {
        screen_fail("the line's start scrolled off the screen");
        return;
    }
    for (int i = 0; i < origin; i++)
    {
        if (screen[i] != above[i + scrolls * COLS] && i + scrolls * COLS < start)
        {
            screen_fail("the prompt or a row above the line changed");
            break;
        }
    }
    for (int i = 0; i < len; i++)
    {
        if (origin + i >= CELLS || screen[origin + i] != (unsigned char)line[i])
        {
            screen_fail("the line on the screen differs");
            break;
        }
    }
    for (int i = origin + len; i < CELLS; i++)
    {
        if (screen[i] != ' ')
        {
            screen_fail("a character is left after the line's end");
            break;
        }
    }
    if (cursor != origin + len)
        screen_fail("the cursor is not at the line's end");
}

// The history as the rules say it: the entries, oldest first.
static char entry[SLOTS + 1][LIMIT + 1];
static int entries;

static void model_add(const char *line)
{
    int n = 0;
    while (line[n] && n < LIMIT)
        n++;
    if (n == 0)
        return;
    if (entries > 0 && strlen(entry[entries - 1]) == (unsigned long)n && memcmp(entry[entries - 1], line, n) == 0)
        return;
    if (entries == SLOTS)
    {
        for (int i = 1; i < entries; i++)
            memcpy(entry[i - 1], entry[i], LIMIT + 1);
        entries--;
    }
    memcpy(entry[entries], line, n);
    entry[entries][n] = 0;
    entries++;
}

static int cases;
static int failed;
static char area[AREA];
static struct rorthox_history history;

// Both histories get the same lines: the real one and the model.
static void add(const char *line)
{
    user_rorthox_history_add(&history, line);
    if (line)
        model_add(line);
}

static void reset_history(void)
{
    memset(&history, 0, sizeof(history));
    entries = 0;
}

// What a read of <script> must leave: the line, how many keys it takes.
static int model(const int *script, int script_len, int max, int output, int with_history, char *line, int *used)
{
    static char stash[LIMIT + 1];
    int cap = max - 1, len = 0, pos = 0, k = 0, idx = entries;
    if ((output || with_history) && cap > LIMIT)
        cap = LIMIT;
    while (cap > 0 && k < script_len)
    {
        int key = script[k++];
        if (key == ENTER)
            break;
        if ((key == UP || key == DOWN) && with_history)
        {
            int target = idx;
            if (key == UP && idx > 0)
                target = idx - 1;
            if (key == DOWN && idx < entries)
                target = idx + 1;
            if (target == idx)
                continue;
            if (idx == entries)
            {
                memcpy(stash, line, len);
                stash[len] = 0;
            }
            const char *from = target == entries ? stash : entry[target];
            len = 0;
            while (from[len] && len < cap)
            {
                line[len] = from[len];
                len++;
            }
            line[len] = 0;
            pos = len;
            idx = target;
            continue;
        }
        if (key == LEFT && pos > 0)
            pos--;
        else if (key == RIGHT && pos < len)
            pos++;
        else if (key == HOME)
            pos = 0;
        else if (key == END)
            pos = len;
        else if ((key == BS && pos > 0) || (key == DEL && pos < len))
        {
            if (key == BS)
                pos--;
            for (int i = pos; i < len - 1; i++)
                line[i] = line[i + 1];
            len--;
        }
        else if (key >= 1 && key <= 255 && key != BS && key != '\n' && len < cap)
        {
            for (int i = len; i > pos; i--)
                line[i] = line[i - 1];
            line[pos++] = (char)key;
            len++;
            if (len == cap)
                break;
        }
    }
    line[len] = 0;
    *used = k;
    return len;
}

// One read of <script> into a buffer of <max> that starts at (col,row), compared with the model, the
// guard bytes around the buffer and (echo on) the screen. <with_history> 0 passes NULL.
static void read_case(const char *what, const int *script, int script_len, int max, int output, int col, int row,
                      int with_history)
{
    static char want[LIMIT + 8];
    int want_used;
    int len = model(script, script_len, max, output, with_history, want, &want_used);
    char *out = area + BEFORE;
    keys = script;
    key_count = script_len;
    next_key = 0;
    overrun = 0;
    echo_count = 0;
    move_count = 0;
    memset(area, GUARD, sizeof(area));
    screen_setup(col, row);
    const struct rorthox_readline options = {&history, 0, 0};
    user_rorthox_terminal_readline_history(out, max, output, with_history ? &options : 0);

    int ok = !overrun && next_key == want_used;
    for (int i = 0; i < AREA; i++)
        if ((i < BEFORE || i >= BEFORE + max) && (unsigned char)area[i] != GUARD)
            ok = 0;
    for (int i = 0; i < len + 1; i++)
        ok = ok && out[i] == want[i];
    if (output)
        screen_check(want, len);
    else
        ok = ok && echo_count == 0 && move_count == 0;
    ok = ok && !screen_bad;
    cases++;
    if (!ok)
    {
        failed++;
        printf("  FAIL %s: read \"%.60s\"%s, expected %d chars \"%.60s\", %d keys taken (expected %d)%s%s%s\n", what, out,
               strlen(out) > 60 ? "..." : "", len, want, next_key, want_used, overrun ? ", ran out of keys" : "",
               screen_bad ? ", screen: " : "", screen_why);
    }
}

#define KEYS(...) (int[]){__VA_ARGS__}, (int)(sizeof((int[]){__VA_ARGS__}) / sizeof(int))
// An array of <n> keys: <ups> times Up and then Enter.
static int upkeys[64];
static int ups(int n)
{
    for (int i = 0; i < n; i++)
        upkeys[i] = UP;
    upkeys[n] = ENTER;
    return n + 1;
}

static void fill(char *s, int n, char first)
{
    for (int i = 0; i < n; i++)
        s[i] = 'a' + (first - 'a' + i) % 26;
    s[n] = 0;
}

int main(void)
{
    static int many[2200];
    static char text[1600];
    char name[80];

    // No history at all: Up and Down do nothing, with NULL as well.
    reset_history();
    read_case("empty history: Up and Down are ignored", KEYS('a', UP, DOWN, 'b', UP, ENTER), 64, 1, 2, 3, 1);
    add("one");
    read_case("NULL history: Up and Down are ignored", KEYS('a', UP, 'b', DOWN, ENTER), 64, 1, 2, 3, 0);

    // One entry.
    reset_history();
    add("one");
    read_case("Up shows the entry", KEYS(UP, ENTER), 64, 1, 2, 3, 1);
    read_case("Up twice stays on the only entry", KEYS(UP, UP, UP, ENTER), 64, 1, 2, 3, 1);
    read_case("Down without Up does nothing", KEYS('a', DOWN, 'b', ENTER), 64, 1, 2, 3, 1);
    read_case("Up, Down on a typed line brings it back", KEYS('a', 'b', UP, DOWN, ENTER), 64, 1, 2, 3, 1);
    read_case("the typed line comes back with the cursor at its end",
              KEYS('a', 'b', 'c', LEFT, LEFT, UP, DOWN, 'x', ENTER), 64, 1, 2, 3, 1);
    read_case("Down past the newest keeps the typed line (empty)", KEYS(UP, DOWN, DOWN, 'k', ENTER), 64, 1, 2, 3, 1);
    read_case("Up, Down, Up shows the entry again", KEYS('t', UP, DOWN, UP, ENTER), 64, 1, 2, 3, 1);

    // Three entries: walking.
    reset_history();
    add("first one");
    add("second");
    add("third entry here");
    read_case("Up shows the newest", KEYS(UP, ENTER), 64, 1, 2, 3, 1);
    read_case("Up, Up shows the one before", KEYS(UP, UP, ENTER), 64, 1, 2, 3, 1);
    read_case("Up x5 stays at the oldest", KEYS(UP, UP, UP, UP, UP, ENTER), 64, 1, 2, 3, 1);
    read_case("Up x3, Down x1", KEYS(UP, UP, UP, DOWN, ENTER), 64, 1, 2, 3, 1);
    read_case("Up x5, Down x1 (the stay doesn't count)", KEYS(UP, UP, UP, UP, UP, DOWN, ENTER), 64, 1, 2, 3, 1);
    read_case("Up x2, Down x2, Down: back to the typed line",
              KEYS('p', 'q', UP, UP, DOWN, DOWN, DOWN, 'r', ENTER), 64, 1, 2, 3, 1);
    read_case("a second walk starts again from the line typed now",
              KEYS('p', UP, UP, DOWN, DOWN, 'q', UP, DOWN, 'r', ENTER), 64, 1, 2, 3, 1);
    read_case("a typed line cut in the middle is restored whole",
              KEYS('a', 'b', 'c', 'd', HOME, RIGHT, UP, UP, DOWN, DOWN, 'e', ENTER), 64, 1, 2, 3, 1);
    read_case("Down on the newest entry gives the typed line (empty)", KEYS(UP, DOWN, 'z', ENTER), 64, 1, 2, 3, 1);

    // Editing a shown line.
    read_case("Backspace x3, then text, on the newest", KEYS(UP, BS, BS, BS, 'n', 'e', 'w', ENTER), 64, 1, 2, 3, 1);
    read_case("Home, Delete, insert at the start", KEYS(UP, UP, HOME, DEL, 'S', ENTER), 64, 1, 2, 3, 1);
    read_case("Left, Left, insert in the middle", KEYS(UP, LEFT, LEFT, 'X', ENTER), 64, 1, 2, 3, 1);
    read_case("Home, End, Right, append", KEYS(UP, HOME, END, RIGHT, '!', ENTER), 64, 1, 2, 3, 1);
    read_case("erase a shown line, then Down to the typed one", KEYS('k', UP, BS, BS, BS, BS, BS, BS, BS, BS, BS, DOWN, ENTER),
              64, 1, 2, 3, 1);
    read_case("edit the shown newest, then Down: the typed line", KEYS('t', UP, BS, 'Q', DOWN, 'u', ENTER), 64, 1, 2, 3, 1);
    read_case("an edit is lost when moving to another entry and back", KEYS(UP, BS, 'Q', UP, DOWN, ENTER), 64, 1, 2,
              3, 1);
    read_case("a shown line edited with echo off", KEYS(UP, LEFT, BS, 'Z', ENTER), 64, 0, 2, 3, 1);
    read_case("Up and Down with echo off make no terminal call", KEYS('a', UP, UP, DOWN, DOWN, ENTER), 64, 0, 2, 3, 1);

    // A longer line replaced by a shorter one and the other way round, from many places.
    reset_history();
    fill(text, 150, 'a');
    add(text);
    add("x");
    add("ab");
    static const int starts[][2] = {{0, 5}, {77, 5}, {79, 5}, {40, 24}, {77, 24}, {79, 24}};
    for (unsigned s = 0; s < sizeof(starts) / sizeof(starts[0]); s++)
    {
        snprintf_name(name, "start (%d,%d): a long entry, then a short one", starts[s][0], starts[s][1]);
        read_case(name, KEYS('m', 'n', 'o', 'p', 'q', UP, UP, UP, UP, ENTER), 512, 1, starts[s][0], starts[s][1], 1);
        snprintf_name(name, "start (%d,%d): long, short, back to the typed line", starts[s][0], starts[s][1]);
        read_case(name, KEYS('m', 'n', 'o', 'p', 'q', HOME, UP, UP, UP, DOWN, DOWN, DOWN, ENTER), 512, 1,
                  starts[s][0], starts[s][1], 1);
        snprintf_name(name, "start (%d,%d): edit the long entry at both ends", starts[s][0], starts[s][1]);
        read_case(name, KEYS(UP, UP, UP, HOME, 'X', DEL, END, BS, LEFT, 'Y', ENTER), 512, 1, starts[s][0], starts[s][1], 1);
    }

    // The 16 entries: 20 lines in, the last 16 stay; every depth, and one more than there are.
    reset_history();
    for (int i = 0; i < 20; i++)
    {
        char line[24];
        snprintf_name(line, "line %d", i);
        add(line);
    }
    for (int depth = 1; depth <= 18; depth++)
    {
        snprintf_name(name, "20 lines added: Up x%d", depth);
        int n = ups(depth);
        read_case(name, upkeys, n, 64, 1, 2, 3, 1);
    }
    read_case("20 lines added: many Up, many Down: the typed line",
              KEYS('t', UP, UP, UP, UP, UP, UP, UP, UP, UP, UP, UP, UP, UP, UP, UP, UP, UP, UP, DOWN, DOWN, DOWN, DOWN,
                   DOWN, DOWN, DOWN, DOWN, DOWN, DOWN, DOWN, DOWN, DOWN, DOWN, DOWN, DOWN, 'u', ENTER),
              64, 1, 2, 3, 1);

    // Which lines are stored: empty lines are not, the newest again is not, an older one again is.
    reset_history();
    add("");
    add("a");
    add("");
    add("a");
    add("b");
    add("a");
    add("a");
    read_case("empty and repeated lines: a, b, a (Up x3 stops at the first a)", KEYS(UP, UP, UP, UP, ENTER), 64, 1, 2, 3, 1);
    read_case("empty and repeated lines: Up x2 shows b", KEYS(UP, UP, ENTER), 64, 1, 2, 3, 1);
    reset_history();
    add("");
    read_case("an empty line is not stored", KEYS(UP, 'x', ENTER), 64, 1, 2, 3, 1);
    add(0);
    read_case("a NULL line is not stored", KEYS(UP, 'x', ENTER), 64, 1, 2, 3, 1);

    // With a history even a line typed without echo is cut to what an entry takes (the saved line has the same size).
    for (int i = 0; i < 1100; i++)
        many[i] = '0' + i % 10;
    many[1100] = ENTER;
    reset_history();
    add("old");
    read_case("1100 typed chars, echo off, with a history: 1023", many, 1101, 2048, 0, 0, 0, 1);
    read_case("1100 typed chars, echo off, no history: all of them", many, 1101, 2048, 0, 0, 0, 0);

    // Long entries: stored cut to 1023, shown cut to the buffer and 1023 echoed characters.
    reset_history();
    fill(text, 1500, 'c');
    add(text);
    read_case("an entry of 1500 chars: 1023 shown, bottom row", KEYS(UP, ENTER), 2048, 1, 79, 24, 1);
    read_case("an entry of 1500 chars: 1023 shown, echo off", KEYS(UP, ENTER), 2048, 0, 0, 0, 1);
    read_case("an entry of 1500 chars into a buffer of 64: 63 chars", KEYS(UP, ENTER), 64, 1, 5, 24, 1);
    read_case("a shown line that fills the buffer ignores text", KEYS(UP, 'x', ENTER), 64, 1, 5, 24, 1);
    read_case("a full shown line, Backspace, then text fills it and returns", KEYS(UP, BS, 'y', 'z', ENTER), 64, 1,
              5, 24, 1);
    fill(text, 1000, 'a');
    reset_history();
    add(text);
    read_case("an entry of 1000 chars, then Home, Right, Delete", KEYS(UP, HOME, RIGHT, DEL, ENTER), 2048, 1, 79, 24, 1);
    // A long line added to a full history must leave the next slot (the oldest entry) whole.
    reset_history();
    for (int i = 0; i < 16; i++)
    {
        char line[24];
        snprintf_name(line, "short %d", i);
        add(line);
    }
    fill(text, 1500, 'e');
    add(text);
    read_case("16 lines, then one of 1500 chars: Up x16 shows the oldest whole", upkeys, ups(16), 64, 1, 2, 3, 1);

    // The real keys of the shell test: a typed command, repeated, one with an edit.
    reset_history();
    add("taptest.elf args one");
    read_case("Up, Enter repeats the command", KEYS(UP, ENTER), 1024, 1, 2, 3, 1);
    read_case("Up, Backspace x3, text", KEYS(UP, BS, BS, BS, 't', 'w', 'o', ENTER), 1024, 1, 2, 3, 1);
    add("taptest.elf args two");
    read_case("Up, Up, Down, Down: the typed line, then more text",
              KEYS('t', 'a', 'p', 't', UP, UP, DOWN, DOWN, 'x', ENTER), 1024, 1, 2, 3, 1);

    printf("readline-history host check: %d of %d cases failed\n", failed, cases);
    fflush(0);
    return failed ? 1 : 0;
}
