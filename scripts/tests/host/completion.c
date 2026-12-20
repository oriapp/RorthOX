/*
 * Host check for scripts/tests/completion.sh: the shell's Tab completion (programs/shell/src/complete.c)
 * and the completer hook of the user library's readline (programs/stdlib/src/rorthox.c). The script builds
 * complete.c, rorthox.c and string.c on their own and puts "user_" in front of every symbol (objcopy
 * --prefix-symbols), so nothing clashes with the host C library.
 *
 * A fake readdir (syscall 24) serves directories from a table and records the paths it was asked for;
 * getenv gives the PATH a case sets; print collects what a listing writes. The key syscall plays a script
 * of keys, and the echo and cursor calls drive a plain 80-column screen that never scrolls.
 *
 * Parts (each prints "  <part>: <n> checks, <failed> failed"):
 *  command  the first word: builtins (in their own case only) and the files of each PATH directory, ".elf"
 *           (any case) left off when the rest has no '.', no directories, a name in two directories counts
 *           once, empty and too long PATH entries skipped
 *  path     other words (and a first word with a '/'): the entries of the word's directory part, read
 *           as typed ("." without one), a '/' after a directory and no space after it, "." and ".." never
 *  prefix   matching in any case, the entry's spelling inserted, the longest common prefix of several
 *           (over all of them, also past the 64 kept), nothing when it adds nothing, the word that ends
 *           at the cursor, an insert buffer too small gives nothing
 *  list     a listing prints a newline and each candidate on its own line, at most 64 and something after
 *           them, and nothing for fewer than two
 *  readline Tab puts the completer's text in at the cursor (only all of it), a Tab right after one that
 *           added nothing lists at the line's end, then prompt and line come back with the cursor where it
 *           was; any other key in between, or no echo, means no listing; no completer: Tab is a character
 */
#include "host.h"
#include "rorthox.h"
#include "complete.h"

int user_shell_complete(const char *line, int position, _Bool list, char *insert, int size);
void user_rorthox_terminal_readline_history(char *out, int max, _Bool output_while_typing,
                                            const struct rorthox_readline *options);

int strcmp(const char *a, const char *b);
int strncmp(const char *a, const char *b, unsigned long n);
void *memset(void *s, int c, unsigned long n);
unsigned long strlen(const char *s);
char *strcpy(char *d, const char *s);
char *strcat(char *d, const char *s);
int snprintf(char *buf, unsigned long size, const char *format, ...);

#define TAB 0x09
#define ENTER 0x0d
#define LEFT RORTHOX_KEY_LEFT
#define DIR 0x10

static int checks, failed;

static void expect(int ok, const char *what, const char *got)
{
    checks++;
    if (!ok && ++failed <= 30)
        printf("  FAIL %s (got \"%.200s\")\n", what, got ? got : "");
}

// The fake disk: directories by the path readdir gets, each with its entries.
struct fake_entry
{
    char name[256];
    unsigned int attributes;
};
struct fake_dir
{
    const char *path;
    int count;
    struct fake_entry entries[128];
};
static struct fake_dir dirs[6];
static int dir_count;
static char asked[512];
static const char *path_value;

static void disk_reset(void)
{
    dir_count = 0;
    asked[0] = 0;
    path_value = 0;
}

static struct fake_dir *dir_add(const char *path)
{
    struct fake_dir *d = &dirs[dir_count++];
    d->path = path;
    d->count = 0;
    return d;
}

static void entry_add(struct fake_dir *d, const char *name, unsigned int attributes)
{
    strcpy(d->entries[d->count].name, name);
    d->entries[d->count++].attributes = attributes;
}

// Cursors are spaced like raw directory slots: entry i is at 3 * i, the next cursor after it 3 * (i + 1).
int user_rorthox_readdir(const char *path, uint32_t cursor, struct rorthox_dirent *out)
{
    if (cursor == 0 && strlen(asked) + strlen(path) + 2 < sizeof(asked))
    {
        strcat(asked, path);
        strcat(asked, "|");
    }
    for (int i = 0; i < dir_count; i++)
    {
        if (strcmp(dirs[i].path, path) != 0)
            continue;
        int index = cursor / 3;
        if (index >= dirs[i].count)
            return 0;
        memset(out, 0, sizeof(*out));
        strcpy(out->name, dirs[i].entries[index].name);
        out->attributes = dirs[i].entries[index].attributes;
        return 3 * (index + 1);
    }
    return -ENOENT;
}

char *user_getenv(const char *name)
{
    return strcmp(name, "PATH") == 0 ? (char *)path_value : 0;
}

static char printed[32768];

void user_print(const char *text)
{
    if (strlen(printed) + strlen(text) < sizeof(printed))
        strcat(printed, text);
}

// complete(line, position): the text a Tab inserts, "" for nothing (the return value must match).
static const char *complete_at(const char *line, int position)
{
    static char insert[300];
    memset(insert, 'Z', sizeof(insert));
    int n = user_shell_complete(line, position, 0, insert, sizeof(insert));
    if (n < 0 || n >= (int)sizeof(insert) || (int)strlen(insert) != n)
        return "<bad result>";
    return insert;
}

static const char *complete(const char *line)
{
    return complete_at(line, strlen(line));
}

static void expect_insert(const char *line, const char *want, const char *what)
{
    const char *got = complete(line);
    char label[200];
    snprintf(label, sizeof(label), "%s: \"%s\" Tab inserts \"%s\"", what, line, want);
    expect(strcmp(got, want) == 0, label, got);
}

// The shipped layout: programs in 0:/bin/, a few in 0:/, PATH bin first.
static void disk_shipped(void)
{
    disk_reset();
    struct fake_dir *bin = dir_add("0:/bin/");
    entry_add(bin, ".", DIR);
    entry_add(bin, "..", DIR);
    entry_add(bin, "echo.elf", 0);
    entry_add(bin, "cat.elf", 0);
    entry_add(bin, "CLEAR.ELF", 0);
    entry_add(bin, "ls.elf", 0);
    entry_add(bin, "foo.bar.elf", 0);
    struct fake_dir *root = dir_add("0:/");
    entry_add(root, "bin", DIR);
    entry_add(root, "shell.elf", 0);
    entry_add(root, "taptest.elf", 0);
    entry_add(root, "ls.elf", 0);
    entry_add(root, "notes.txt", 0);
    entry_add(root, "setup", 0);
    path_value = "0:/bin/;0:/";
}

static void part_command(void)
{
    disk_shipped();
    expect_insert("tapt", "est ", "a program in the second PATH directory, .elf left off");
    expect(strcmp(asked, "0:/bin/|0:/|") == 0, "PATH directories read as written, in order", asked);
    expect_insert("ech", "o ", "a program in 0:/bin/");
    expect_insert("cle", "AR ", ".ELF left off in any case, the name's spelling kept");
    expect_insert("pw", "d ", "the builtin pwd");
    expect_insert("pwd", " ", "a whole unique name gets its space");
    expect_insert("se", "t", "the builtin set and the file setup share \"set\"");
    expect_insert("l", "s ", "ls in two PATH directories counts once");
    expect_insert("bi", "", "a directory is no command");
    expect_insert("not", "es.txt ", "any file in a PATH directory, .txt kept");
    expect_insert("foo", ".bar.elf ", ".elf kept when the rest has a '.' (the shell adds .elf only without one)");
    expect_insert("PW", "", "a builtin matches only in its own case");
    expect_insert("SE", "tup ", "a file still matches in any case, the builtin set doesn't");
    expect_insert("  tapt", "est ", "spaces before the first word");
    expect_insert("x", "", "no match");

    path_value = 0;
    asked[0] = 0;
    expect_insert("ech", "", "no PATH: no directory");
    expect_insert("c", "d ", "no PATH: still the builtins");
    expect(asked[0] == 0, "no PATH: no readdir", asked);

    static char long_path[400];
    memset(long_path, 'a', 300);
    strcpy(long_path + 300, ";;0:/bin/;");
    long_path[0] = '0';
    path_value = long_path;
    asked[0] = 0;
    expect_insert("ech", "o ", "empty and too long PATH entries are skipped");
    expect(strcmp(asked, "0:/bin/|") == 0, "only the usable PATH entry is read", asked);

    path_value = "0:/nowhere/;0:/";
    expect_insert("tapt", "est ", "a missing PATH directory is skipped");
}

static void part_path(void)
{
    disk_reset();
    struct fake_dir *cwd = dir_add(".");
    entry_add(cwd, ".", DIR);
    entry_add(cwd, "..", DIR);
    entry_add(cwd, "SUB", DIR);
    entry_add(cwd, "readme.txt", 0);
    entry_add(cwd, "prog.elf", 0);
    struct fake_dir *sub = dir_add("SUB/");
    entry_add(sub, "FILE.TXT", 0);
    entry_add(sub, "INNER", DIR);
    struct fake_dir *root = dir_add("/");
    entry_add(root, "SUB", DIR);
    path_value = "0:/bin/";

    expect_insert("cat SU", "B/", "a directory gets a '/' and no space");
    expect(strcmp(asked, ".|") == 0, "a word without '/' reads the current directory \".\"", asked);
    asked[0] = 0;
    expect_insert("cat SUB/FI", "LE.TXT ", "a file inside the word's directory");
    expect_insert("cat SUB/IN", "NER/", "a directory inside the word's directory");
    expect(strcmp(asked, "SUB/|SUB/|") == 0, "the directory part is read as typed", asked);
    expect_insert("cat pr", "og.elf ", ".elf stays on a word that isn't the command");
    expect_insert("cat /S", "UB/", "a word from the root");
    expect_insert("cat .", "", "\".\" and \"..\" are never offered");
    expect_insert("cat SUB/", "", "a directory with two entries: nothing in common");
    expect_insert("cat NONE/x", "", "a missing directory gives nothing");
    expect_insert("SUB/FI", "LE.TXT ", "a first word with a '/' completes as a path");
    expect_insert("cat SUB/FILE.TXT", " ", "a whole file name gets its space");

    static char line[600];
    strcpy(line, "cat ");
    memset(line + 4, 'd', 300);
    strcpy(line + 304, "/x");
    asked[0] = 0;
    expect_insert(line, "", "a directory part longer than a path gives nothing");
    expect(asked[0] == 0, "and reads no directory", asked);
}

static void part_prefix(void)
{
    disk_reset();
    struct fake_dir *cwd = dir_add(".");
    entry_add(cwd, "ALPHA1.TXT", 0);
    entry_add(cwd, "alpha2.txt", 0);
    entry_add(cwd, "Beta", 0);
    expect_insert("x al", "PHA", "several: the common prefix in the first entry's spelling");
    expect_insert("x ALPHA", "", "several, nothing in common past the word: nothing");
    expect_insert("x be", "ta ", "the rest in the entry's spelling");
    expect_insert("x BE", "ta ", "upper case typed");
    const char *got = complete_at("x al rest", 4);
    expect(strcmp(got, "PHA") == 0, "the word that ends at the cursor", got);
    got = complete_at("x be", 3);
    expect(strcmp(got, "eta ") == 0, "the word ends at the cursor, not at the line's end", got);

    char small[3];
    memset(small, 'Z', sizeof(small));
    int n = user_shell_complete("x be", 4, 0, small, sizeof(small));
    expect(n == 0 && small[0] == 0, "an insert buffer too small gives nothing", small);
    n = user_shell_complete("x be", 9, 0, small, sizeof(small));
    expect(n == 0, "a cursor past the line gives nothing", 0);

    // 100 names: 0-63 start with "AB", one past the kept 64 with "AC".
    disk_reset();
    cwd = dir_add(".");
    char name[16];
    for (int i = 0; i < 100; i++)
    {
        snprintf(name, sizeof(name), "%s%03d", i == 70 ? "AC" : "AB", i);
        entry_add(cwd, name, 0);
    }
    expect_insert("x a", "", "the common prefix counts candidates past the 64 kept");
    expect_insert("x ab", "0", "and the 99 that share \"AB0\"");
}

// How often <name> is a whole line of text that starts after a newline and ends with one (a listing
// starts on the line the cursor was on, so its first line is never a candidate's own).
static int own_lines(const char *text, const char *name)
{
    int found = 0;
    unsigned long length = strlen(name);
    for (const char *p = text; *p; p++)
        if (*p == '\n' && strncmp(p + 1, name, length) == 0 && p[1 + length] == '\n')
            found++;
    return found;
}

static void part_list(void)
{
    disk_reset();
    struct fake_dir *cwd = dir_add(".");
    entry_add(cwd, "ALPHA1.TXT", 0);
    entry_add(cwd, "ALPHA2", DIR);
    entry_add(cwd, "Beta", 0);
    printed[0] = 0;
    int n = user_shell_complete("x AL", 4, 1, 0, 0);
    expect(n == 1 && own_lines(printed, "ALPHA1.TXT") == 1 && own_lines(printed, "ALPHA2/") == 1 &&
               own_lines(printed, "Beta") == 0,
           "two candidates listed, each on its own line, a directory with '/'", printed);
    printed[0] = 0;
    n = user_shell_complete("x b", 3, 1, 0, 0);
    expect(n == 0 && printed[0] == 0, "one candidate: no listing", printed);
    n = user_shell_complete("x q", 3, 1, 0, 0);
    expect(n == 0 && printed[0] == 0, "no candidate: no listing", printed);

    disk_reset();
    cwd = dir_add(".");
    char name[16];
    for (int i = 0; i < 100; i++)
    {
        snprintf(name, sizeof(name), "N%03d", i);
        entry_add(cwd, name, 0);
    }
    printed[0] = 0;
    n = user_shell_complete("x n", 3, 1, 0, 0);
    // The lines after the first newline: candidate names ("N" and three digits, each once), then the rest.
    int listed = 0, seen[100] = {0};
    const char *line = printed[0] == '\n' ? printed + 1 : "";
    while (line[0] == 'N' && line[1] >= '0' && line[1] <= '9' && line[2] >= '0' && line[2] <= '9' &&
           line[3] >= '0' && line[3] <= '9' && line[4] == '\n')
    {
        int index = (line[1] - '0') * 100 + (line[2] - '0') * 10 + (line[3] - '0');
        if (index < 100 && !seen[index]++)
            listed++;
        line += 5;
    }
    expect(n == 1 && listed == 64 && line == printed + 1 + 5 * 64, "100 candidates: 64 different names listed",
           printed);
    expect(line[0] != 0 && line[0] != '\n', "and something after them says there are more", line);
}

// readline side: a screen of 80 columns that never scrolls, a key script and a scripted completer.
#define COLS 80
#define ROWS 200
static char screen[COLS * ROWS];
static int cursor, echo_count;
static const int *keys;
static int key_count, next_key;
// Where the cursor was when each key was read.
static int key_cursor[128];

int user_rorthox_getkey_wait()
{
    if (next_key < 128)
        key_cursor[next_key] = cursor;
    return next_key < key_count ? keys[next_key++] : ENTER;
}

void user_rorthox_putchar(char c)
{
    echo_count++;
    if (c == '\n')
        cursor = (cursor / COLS + 1) * COLS;
    else if (cursor < COLS * ROWS)
        screen[cursor++] = c;
}

int user_rorthox_terminal_move_cursor(int delta)
{
    echo_count++;
    cursor += delta;
    return 0;
}

// Not used here; rorthox.c needs them to link.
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

// The scripted completer: each call takes the next answer; it records "<L|T>:<line>@<position>;" per call.
static const char *answers[8];
static int answer_next;
static char calls[512];

static int fake_complete(const char *line, int position, _Bool list, char *insert, int size)
{
    char note[128];
    snprintf(note, sizeof(note), "%c:%s@%d;", list ? 'L' : 'T', line, position);
    strcat(calls, note);
    const char *answer = answers[answer_next++];
    if (list)
    {
        if (!answer)
            return 0;
        for (const char *p = answer; *p; p++)
            user_rorthox_putchar(*p);
        return 1;
    }
    if (!answer || (int)strlen(answer) >= size)
        return 0;
    strcpy(insert, answer);
    return strlen(answer);
}

// How many times text is on the screen.
static int occurrences(const char *text)
{
    int found = 0, length = strlen(text);
    for (int i = 0; i + length <= COLS * ROWS; i++)
        found += strncmp(&screen[i], text, length) == 0;
    return found;
}

// One read: the prompt "> " on the screen, then <script>. Checks the line, the completer calls and, with
// echo, one fact about the redraw: the line is on the screen right before the cursor, so the cursor ends
// at its end, and, after a listing, the key read after it (<list_key>) found the cursor at <list_position>
// in the line. Each name of <list> (NULL-terminated) is on the screen once. Where the rows fall is not
// checked.
static void read_case(const char *what, const int *script, int count, int max, int echo,
                      const struct rorthox_readline *options, const char *want_line, const char *want_calls,
                      const char *const *list, int list_key, int list_position)
{
    char out[1024];
    memset(screen, ' ', sizeof(screen));
    screen[0] = '>';
    cursor = 2;
    echo_count = 0;
    keys = script;
    key_count = count;
    next_key = 0;
    answer_next = 0;
    calls[0] = 0;
    user_rorthox_terminal_readline_history(out, max, echo, options);
    char label[200];
    snprintf(label, sizeof(label), "%s: the line", what);
    expect(strcmp(out, want_line) == 0, label, out);
    snprintf(label, sizeof(label), "%s: the completer calls", what);
    expect(strcmp(calls, want_calls) == 0, label, calls);
    if (!echo)
    {
        snprintf(label, sizeof(label), "%s: no terminal call without echo", what);
        expect(echo_count == 0, label, 0);
        return;
    }

    int length = strlen(out), line_start = cursor - length;
    snprintf(label, sizeof(label), "%s: the line on the screen, the cursor at its end", what);
    expect(line_start >= 0 && strncmp(&screen[line_start], out, length) == 0, label, 0);
    int blank_tail = 1;
    for (int i = cursor; i % COLS != 0; i++)
        blank_tail = blank_tail && screen[i] == ' ';
    snprintf(label, sizeof(label), "%s: nothing left on the row after the line", what);
    expect(blank_tail, label, 0);
    for (int i = 0; list && list[i]; i++)
    {
        snprintf(label, sizeof(label), "%s: \"%s\" listed once", what, list[i]);
        expect(occurrences(list[i]) == 1, label, 0);
    }
    if (list)
    {
        snprintf(label, sizeof(label), "%s: the cursor back in the line after the listing", what);
        expect(list_key < 128 && key_cursor[list_key] == line_start + list_position, label, 0);
    }
}

#define KEYS(...) (const int[]){__VA_ARGS__}, (int)(sizeof((const int[]){__VA_ARGS__}) / sizeof(int))
#define NO_LIST 0, -1, 0

static void part_readline(void)
{
    const struct rorthox_readline options = {0, fake_complete, "> "};
    const struct rorthox_readline no_prompt = {0, fake_complete, 0};
    const struct rorthox_readline plain = {0, 0, 0};

    answers[0] = "XY";
    read_case("text in at the cursor", KEYS('a', 'b', LEFT, TAB, ENTER), 64, 1, &options, "aXYb", "T:ab@1;",
              NO_LIST);
    answers[0] = "XY";
    answers[1] = "XY";
    read_case("text that doesn't fit is left out, no listing next", KEYS('a', 'b', 'c', TAB, TAB, ENTER), 5, 1,
              &options, "abc", "T:abc@3;T:abc@3;", NO_LIST);
    answers[0] = "X";
    read_case("text that just fits", KEYS('a', 'b', 'c', TAB, ENTER), 5, 1, &options, "abcX", "T:abc@3;", NO_LIST);
    answers[0] = 0;
    answers[1] = "\nC1\nC2\n";
    read_case("a second Tab lists, then prompt and line again", KEYS('a', 'b', 'c', LEFT, TAB, TAB, 'Z', ENTER), 64, 1,
              &options, "abZc", "T:abc@2;L:abc@2;", (const char *const[]){"C1", "C2", 0}, 6, 2);
    answers[0] = 0;
    answers[1] = "\nC1\n";
    read_case("no prompt to show again", KEYS('a', 'b', TAB, TAB, ENTER), 64, 1, &no_prompt, "ab", "T:ab@2;L:ab@2;",
              (const char *const[]){"C1", 0}, 4, 2);
    answers[0] = 0;
    answers[1] = 0;
    answers[2] = 0;
    read_case("a third Tab completes again", KEYS('a', TAB, TAB, TAB, ENTER), 64, 1, &options, "a",
              "T:a@1;L:a@1;T:a@1;", NO_LIST);
    answers[0] = 0;
    answers[1] = 0;
    read_case("a key between the Tabs: no listing", KEYS('a', TAB, 'b', TAB, ENTER), 64, 1, &options, "ab",
              "T:a@1;T:ab@2;", NO_LIST);
    answers[0] = "Q";
    answers[1] = 0;
    read_case("a Tab that added text: the next one completes", KEYS('a', TAB, TAB, ENTER), 64, 1, &options, "aQ",
              "T:a@1;T:aQ@2;", NO_LIST);
    answers[0] = 0;
    answers[1] = "R";
    read_case("no echo: no listing, text still goes in", KEYS('a', TAB, TAB, ENTER), 64, 0, &options, "aR",
              "T:a@1;T:a@1;", NO_LIST);
    read_case("no completer: Tab is a character", KEYS('a', TAB, 'b', ENTER), 64, 1, &plain, "a\tb", "", NO_LIST);

    // A line over two rows with the cursor on the first: the cursor still comes back to its place in it.
    static int long_keys[120];
    char long_line[91], long_calls[256];
    int n = 0;
    for (int i = 0; i < 90; i++)
        long_line[i] = long_keys[n++] = 'a' + i % 26;
    long_line[90] = 0;
    for (int i = 0; i < 20; i++)
        long_keys[n++] = LEFT;
    long_keys[n++] = TAB;
    long_keys[n++] = TAB;
    long_keys[n++] = ENTER;
    snprintf(long_calls, sizeof(long_calls), "T:%s@70;L:%s@70;", long_line, long_line);
    answers[0] = 0;
    answers[1] = "\nC1\n";
    read_case("a line longer than a row", long_keys, n, 1024, 1, &options, long_line, long_calls,
              (const char *const[]){"C1", 0}, n - 1, 70);

    // The shell's completer behind readline.
    disk_shipped();
    const struct rorthox_readline shell = {0, user_shell_complete, "> "};
    read_case("the shell's completer", KEYS('t', 'a', 'p', 't', TAB, 'x', ENTER), 64, 1, &shell, "taptest x", "",
              NO_LIST);
}

int main(void)
{
    static const struct
    {
        const char *name;
        void (*run)(void);
    } parts[] = {{"command", part_command}, {"path", part_path}, {"prefix", part_prefix}, {"list", part_list}, {"readline", part_readline}};
    int total_failed = 0;
    for (unsigned int p = 0; p < sizeof(parts) / sizeof(parts[0]); p++)
    {
        checks = failed = 0;
        parts[p].run();
        printf("  %s: %d checks, %d failed\n", parts[p].name, checks, failed);
        total_failed += failed;
    }
    return total_failed ? 1 : 0;
}
