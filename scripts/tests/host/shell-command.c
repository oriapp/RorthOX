/*
 * Host check for scripts/tests/shell-command.sh: the real rorthox_parse_command() and
 * rorthox_system_run() (programs/stdlib/src/rorthox.c), built with the host C compiler. The
 * script builds rorthox.c and string.c on their own and puts "user_" in front of every symbol
 * (objcopy --prefix-symbols), so nothing clashes with the host C library.
 *
 * The allocation syscalls are stand-ins: user_rorthox_malloc hands out slots of a fixed arena and
 * can fail at a chosen call, user_rorthox_free marks a slot free and fills it with a pattern (a
 * free of anything else, or of a slot twice, is a bad free). user_rorthox_system records the
 * words of the list it gets, checks that every node is still allocated and returns a chosen
 * result.
 *
 * Words are separated by ASCII spaces only, and a command has 1 to RORTHOX_MAX_COMMAND_ARGUMENTS
 * words (the program name included):
 *  - parse: no words, 1 word, MAX-1, MAX, MAX+1 and many more words, repeated, leading and
 *    trailing spaces, a tab inside a word (also in a MAX and a MAX+1 word command): the list
 *    holds exactly the words, or there is no list and nothing stays allocated; a command above
 *    the limit makes at most MAX nodes on the way.
 *  - parse with allocation failure at each node of a 1, 2, 3 and MAX word command: no list,
 *    nothing stays allocated, no bad free (no prefix of the command survives).
 *  - repeated parses, also after a refused command: the same list each time.
 *  - system_run: the syscall gets the whole list once, the list is freed after it returns and
 *    its result is returned; no words, too many words or an allocation failure at any node
 *    never reach the syscall, leave nothing allocated and return a negative value. Many runs in
 *    a row leave nothing allocated.
 *  - argument block: no word, 1 and 3 words, an empty word, exactly the room and one byte less,
 *    words of 511 and 512 bytes, 8 words of 511 (4096 bytes) and 9, MAX and MAX+1 words: the
 *    block's bytes and length or -EINVARG, nothing written past it.
 *  - PATH search (spawn stand-in answering from a table): the paths tried in order (entry, '/'
 *    added when missing, name, then name.elf for a name without '.'), only -ENOENT moving on, a
 *    name with '/' or ':' tried once as it is, empty entries skipped, no PATH, the longest path
 *    (259 characters) and one more; the arguments, flags and environment spawn gets.
 *  - spawn_line: the words as one block, the background flag, *pid only on success.
 * Each case runs in its own process, so a crash fails only that case.
 *
 * Prints "shell-command host check: <failed> of <cases> cases failed".
 */
#include "host.h"
#include "rorthox-config.h"
#include "../../../include/rorthox/status.h"
#include "../../../include/rorthox/process.h"

struct command_argument
{
    char argument[RORTHOX_COMMAND_ARGUMENT_SIZE];
    struct command_argument *next;
};

struct command_argument *user_rorthox_parse_command(const char *command, int max);
int user_rorthox_system_run(const char *command);
int user_rorthox_argument_block(const char *const *words, char *out, unsigned int size);
int user_rorthox_find_and_spawn(const char *name, const void *argv, unsigned int argv_len, unsigned int flags);
int user_rorthox_spawn_line(const char *const *words, _Bool background, int *pid);

int strcmp(const char *a, const char *b);
void *memset(void *s, int c, unsigned long n);
void *memcpy(void *dest, const void *src, unsigned long n);
int memcmp(const void *a, const void *b, unsigned long n);
unsigned long strlen(const char *s);
char *strcpy(char *dest, const char *src);

#define MAX RORTHOX_MAX_COMMAND_ARGUMENTS
#define SLOTS 1024
#define SLOT 1024
#define POISON 0xDD
#define NOT_REACHED 10

enum
{
    UNUSED,
    LIVE,
    FREED,
};

static unsigned char arena[SLOTS][SLOT] __attribute__((aligned(16)));
static int slot_state[SLOTS];
static int next_slot;
static int malloc_calls;
static int fail_at;
static int failed_once;
static int bad_frees;
static int bad_sizes;

static int system_calls;
static int system_result;
static int system_dead_nodes;
static int system_count;
static char system_words[MAX + 8][64];

void *user_rorthox_malloc(unsigned long size)
{
    malloc_calls++;
    if (fail_at && malloc_calls == fail_at)
    {
        failed_once = 1;
        return 0;
    }
    if (size != sizeof(struct command_argument))
    {
        bad_sizes++;
    }
    if (size > SLOT || next_slot >= SLOTS)
    {
        return 0;
    }
    slot_state[next_slot] = LIVE;
    memset(arena[next_slot], 0xAA, SLOT);
    return arena[next_slot++];
}

void *user_rorthox_free(void *ptr)
{
    if (!ptr)
    {
        return 0;
    }
    unsigned long offset = (unsigned char *)ptr - &arena[0][0];
    if ((unsigned char *)ptr < &arena[0][0] || offset >= sizeof(arena) || offset % SLOT ||
        slot_state[offset / SLOT] != LIVE)
    {
        bad_frees++;
        return 0;
    }
    slot_state[offset / SLOT] = FREED;
    memset(ptr, POISON, SLOT);
    return 0;
}

static int is_live(const void *ptr)
{
    unsigned long offset = (const unsigned char *)ptr - &arena[0][0];
    return (const unsigned char *)ptr >= &arena[0][0] && offset < sizeof(arena) && offset % SLOT == 0 &&
           slot_state[offset / SLOT] == LIVE;
}

static int live_count(void)
{
    int n = 0;
    for (int i = 0; i < next_slot; i++)
    {
        n += slot_state[i] == LIVE;
    }
    return n;
}

int user_rorthox_system(struct command_argument *arguments)
{
    system_calls++;
    system_count = 0;
    for (struct command_argument *node = arguments; node && system_count < MAX + 8; node = node->next)
    {
        if (!is_live(node))
        {
            system_dead_nodes++;
            break;
        }
        int k = 0;
        for (; node->argument[k] && k < (int)sizeof(system_words[0]) - 1; k++)
        {
            system_words[system_count][k] = node->argument[k];
        }
        system_words[system_count][k] = 0;
        system_count++;
    }
    return system_result;
}

// Not used by the parser; rorthox.c needs them to link.
int user_rorthox_getkey_wait()
{
    return 13;
}

void user_rorthox_putchar(char c)
{
}

int user_rorthox_terminal_move_cursor(int delta)
{
    return 0;
}

static void reset(void)
{
    memset(slot_state, 0, sizeof(slot_state));
    next_slot = 0;
    malloc_calls = 0;
    fail_at = 0;
    failed_once = 0;
    bad_frees = 0;
    bad_sizes = 0;
    system_calls = 0;
    system_result = 0;
    system_dead_nodes = 0;
    system_count = 0;
}

// The model: the words of <command>, split at ASCII spaces only.
static int model_words(const char *command, char words[][64], int room)
{
    int n = 0;
    const char *p = command;
    while (*p)
    {
        while (*p == ' ')
            p++;
        if (!*p)
            break;
        int k = 0;
        while (*p && *p != ' ')
        {
            if (n < room && k < 63)
                words[n][k++] = *p;
            p++;
        }
        if (n < room)
            words[n][k] = 0;
        n++;
    }
    return n;
}

// "blank.elf" and then <n>-1 more words "wK", joined by <gap> spaces, with <edge> spaces before and after.
static void make_command(char *out, int n, int gap, int edge)
{
    char *p = out;
    for (int i = 0; i < edge; i++)
        *p++ = ' ';
    strcpy(p, "blank.elf");
    p += strlen(p);
    for (int i = 2; i <= n; i++)
    {
        for (int g = 0; g < gap; g++)
            *p++ = ' ';
        *p++ = 'w';
        if (i >= 100)
            *p++ = '0' + i / 100;
        if (i >= 10)
            *p++ = '0' + i / 10 % 10;
        *p++ = '0' + i % 10;
    }
    for (int i = 0; i < edge; i++)
        *p++ = ' ';
    *p = 0;
}

// Like make_command(<n>, 1, 0), with a tab inside the second word: "blank.elf w2\tt w3 ...". The
// Tab key types '\t', and it is not a word separator.
static void make_tab_command(char *out, int n)
{
    char plain[1100];
    make_command(plain, n, 1, 0);
    const char *p = plain;
    char *q = out;
    while (*p && *p != ' ')
        *q++ = *p++;
    *q++ = *p++;
    while (*p && *p != ' ')
        *q++ = *p++;
    *q++ = '\t';
    *q++ = 't';
    while (*p)
        *q++ = *p++;
    *q = 0;
}

static char why[200];

static int fail(const char *what)
{
    int k = 0;
    for (; what[k] && k < (int)sizeof(why) - 1; k++)
        why[k] = what[k];
    why[k] = 0;
    return 1;
}

// Checks a parsed list against the model and frees it as its caller would.
static int check_list(const char *command, struct command_argument *list)
{
    char words[MAX + 8][64];
    int n = model_words(command, words, MAX + 8);
    if (n == 0 || n > MAX)
    {
        if (list)
            return fail(n ? "a list for a command above the word limit" : "a list for a command without words");
        if (live_count())
            return fail("nodes stay allocated after the command was refused");
        return 0;
    }
    if (!list)
        return fail("no list for a command within the word limit");
    int count = 0;
    struct command_argument *node = list;
    for (; node && count < MAX + 8; node = node->next, count++)
    {
        if (!is_live(node))
            return fail("a list node is not an allocated node");
        if (count < n && strcmp(node->argument, words[count]) != 0)
            return fail("a word differs from the command's word");
    }
    if (count != n)
        return fail("the list does not have one node per word");
    if (live_count() != n)
        return fail("more nodes allocated than the list holds");
    for (node = list; node;)
    {
        struct command_argument *next = node->next;
        user_rorthox_free(node);
        node = next;
    }
    return 0;
}

static int checks_after(void)
{
    if (bad_frees)
        return fail("a bad free (not an allocated node, or freed twice)");
    if (bad_sizes)
        return fail("an allocation of another size than one node");
    return 0;
}

static int parse_case(const char *command)
{
    reset();
    char copy[1100];
    strcpy(copy, command);
    struct command_argument *list = user_rorthox_parse_command(copy, 1024);
    char words[MAX + 8][64];
    int n = model_words(command, words, MAX + 8);
    if (n > MAX && malloc_calls > MAX)
        return fail("more than MAX nodes allocated for a command above the limit");
    return check_list(command, list) || checks_after();
}

// Allocation <at> fails while parsing <command>: no list and nothing left, or NOT_REACHED.
static int parse_fail_case(const char *command, int at)
{
    reset();
    fail_at = at;
    char copy[1100];
    strcpy(copy, command);
    struct command_argument *list = user_rorthox_parse_command(copy, 1024);
    if (!failed_once)
        return NOT_REACHED;
    if (list)
        return fail("a list after an allocation failed (a prefix of the command)");
    if (live_count())
        return fail("nodes stay allocated after an allocation failed");
    return checks_after();
}

static int parse_repeat_case(void)
{
    char big[1100];
    char ok[1100];
    reset();
    make_command(big, MAX + 1, 1, 0);
    make_command(ok, 3, 2, 1);
    for (int i = 0; i < 40; i++)
    {
        const char *command = i % 4 == 1 ? big : i % 4 == 3 ? "   " : ok;
        char copy[1100];
        strcpy(copy, command);
        int before = live_count();
        struct command_argument *list = user_rorthox_parse_command(copy, 1024);
        if (before != 0)
            return fail("nodes left from an earlier parse");
        if (check_list(command, list))
            return 1;
    }
    return checks_after();
}

static int run_case(const char *command, int result)
{
    reset();
    system_result = result;
    char words[MAX + 8][64];
    int n = model_words(command, words, MAX + 8);
    int ret = user_rorthox_system_run(command);
    if (n == 0 || n > MAX)
    {
        if (system_calls)
            return fail(n ? "the syscall ran a command above the word limit" : "the syscall ran a command without words");
        if (ret >= 0)
            return fail("no negative result for a refused command");
    }
    else
    {
        if (system_calls != 1)
            return fail("the syscall did not run exactly once");
        if (system_dead_nodes)
            return fail("the syscall got a freed node");
        if (system_count != n)
            return fail("the syscall did not get one node per word");
        for (int i = 0; i < n; i++)
        {
            if (strcmp(system_words[i], words[i]) != 0)
                return fail("the syscall got another word");
        }
        if (ret != result)
            return fail("the syscall's result is not returned");
    }
    if (live_count())
        return fail("nodes stay allocated after system_run");
    return checks_after();
}

static int run_fail_case(const char *command, int at)
{
    reset();
    fail_at = at;
    int ret = user_rorthox_system_run(command);
    if (!failed_once)
        return NOT_REACHED;
    if (system_calls)
        return fail("the syscall ran after an allocation failed (a prefix of the command)");
    if (ret >= 0)
        return fail("no negative result after an allocation failed");
    if (live_count())
        return fail("nodes stay allocated after an allocation failed");
    return checks_after();
}

static int run_repeat_case(void)
{
    char big[1100];
    char ok[1100];
    char full[1100];
    reset();
    make_command(big, MAX + 1, 1, 0);
    make_command(ok, 2, 1, 0);
    make_command(full, MAX, 3, 2);
    int expected_calls = 0;
    for (int i = 0; i < 60; i++)
    {
        const char *command = i % 4 == 0 ? ok : i % 4 == 1 ? big : i % 4 == 2 ? "" : full;
        char unused[1][64];
        int n = model_words(command, unused, 0);
        system_result = i;
        int ret = user_rorthox_system_run(command);
        if (n >= 1 && n <= MAX)
        {
            expected_calls++;
            if (ret != i)
                return fail("a repeated run did not return the syscall's result");
        }
        else if (ret >= 0)
            return fail("a repeated refused run did not return a negative value");
        if (system_calls != expected_calls)
            return fail("repeated runs reached the syscall a wrong number of times");
        if (live_count())
            return fail("nodes stay allocated after a repeated run");
    }
    return checks_after();
}

// The argument block and the PATH search (rorthox_argument_block, rorthox_find_and_spawn,
// rorthox_spawn_line). user_rorthox_spawn records each path it is asked for and answers from a
// table (-ENOENT for any other path); getenv knows only PATH.

#define TRIES 16

struct answer
{
    const char *path;
    int result;
};

static const char *path_value;
static const struct answer *answers;
static int tries;
static char tried[TRIES][300];
static char spawn_argv[RORTHOX_ARGUMENT_BLOCK_SIZE + 8];
static unsigned int spawn_argv_len;
static const void *spawn_env;
static unsigned int spawn_env_len;
static unsigned int spawn_flags;
static const char environment_block[] = "PATH=x\0A=1";

char *user_getenv(const char *name)
{
    return strcmp(name, "PATH") == 0 ? (char *)path_value : 0;
}

const char *user_rorthox_environment(unsigned int *length)
{
    if (length)
        *length = sizeof(environment_block);
    return environment_block;
}

int user_rorthox_spawn(const char *path, const void *argv, unsigned int argv_len, const void *env,
                       unsigned int env_len, unsigned int flags)
{
    if (tries < TRIES && strlen(path) < sizeof(tried[0]))
        strcpy(tried[tries], path);
    tries++;
    spawn_argv_len = argv_len;
    if (argv_len <= sizeof(spawn_argv))
        memcpy(spawn_argv, argv, argv_len);
    spawn_env = env;
    spawn_env_len = env_len;
    spawn_flags = flags;
    for (const struct answer *a = answers; a && a->path; a++)
    {
        if (strcmp(a->path, path) == 0)
            return a->result;
    }
    return -ENOENT;
}

// rorthox_argument_block: <expected> is the block's length (its bytes are the words, each with its
// NUL) or the error; nothing past the block is written.
static int block_case(const char *const *words, unsigned int size, int expected)
{
    static char out[2 * RORTHOX_ARGUMENT_BLOCK_SIZE];
    memset(out, 0x5A, sizeof(out));
    int res = user_rorthox_argument_block(words, out, size);
    if (res != expected)
        return fail(expected < 0 ? "the block was not refused" : "the block has another length");
    if (res < 0)
        return 0;
    int at = 0;
    for (int i = 0; words[i]; i++)
    {
        if (strcmp(out + at, words[i]) != 0)
            return fail("a word in the block differs");
        at += strlen(words[i]) + 1;
    }
    if (at != res)
        return fail("the block holds more than the words");
    for (unsigned int i = res; i < sizeof(out); i++)
    {
        if ((unsigned char)out[i] != 0x5A)
            return fail("a byte past the block was written");
    }
    return 0;
}

static int block_body(void *a)
{
    static char long_words[10][RORTHOX_COMMAND_ARGUMENT_SIZE + 1];
    static const char *many[MAX + 2];
    int k = 0;
    // 1..9: words of 511 bytes, 10: one of 512.
    for (int i = 0; i < 10; i++)
    {
        memset(long_words[i], 'a' + i, sizeof(long_words[i]));
        long_words[i][i < 9 ? RORTHOX_COMMAND_ARGUMENT_SIZE - 1 : RORTHOX_COMMAND_ARGUMENT_SIZE] = 0;
    }
    switch (*(int *)a)
    {
    case 0:
        return block_case((const char *[]){0}, 100, -EINVARG);
    case 1:
        return block_case((const char *[]){"x", 0}, 100, 2);
    case 2:
        return block_case((const char *[]){"blank.elf", "a", "two words?", 0}, 100, 10 + 2 + 11);
    case 3:
        return block_case((const char *[]){"blank.elf", "", "b", 0}, 100, -EINVARG);
    case 4: // exactly the room, and one byte less
        return block_case((const char *[]){"ab", "cd", 0}, 6, 6);
    case 5:
        return block_case((const char *[]){"ab", "cd", 0}, 5, -EINVARG);
    case 6:
        return block_case((const char *[]){long_words[0], "x", 0}, 4096, RORTHOX_COMMAND_ARGUMENT_SIZE + 2);
    case 7:
        return block_case((const char *[]){"x", long_words[9], 0}, 4096, -EINVARG);
    case 8: // 8 words of 511 fill 4096 bytes; a 9th is too many even with more room
        for (k = 0; k < 8; k++)
            many[k] = long_words[k];
        many[k] = 0;
        return block_case(many, 8192, RORTHOX_ARGUMENT_BLOCK_SIZE);
    case 9:
        for (k = 0; k < 9; k++)
            many[k] = long_words[k];
        many[k] = 0;
        return block_case(many, 8192, -EINVARG);
    case 10: // MAX words, then MAX + 1
    case 11:
        for (k = 0; k < MAX + (*(int *)a == 11); k++)
            many[k] = "w";
        many[k] = 0;
        return block_case(many, 4096, *(int *)a == 11 ? -EINVARG : 2 * MAX);
    }
    return NOT_REACHED;
}

struct search
{
    const char *path; // PATH, or NULL for none
    const char *name;
    struct answer answers[4];
    int result;
    const char *tries[8]; // the paths spawn must get, in order
};

static const struct search searches[] = {
    // The default PATH: each entry, the name and then name.elf; nothing found.
    {"0:/bin/;0:/", "ls", {{0}}, -ENOENT, {"0:/bin/ls", "0:/bin/ls.elf", "0:/ls", "0:/ls.elf"}},
    // A '/' is added to an entry without one; found at name.elf in the second entry.
    {"0:/T;0:/", "x", {{"0:/x.elf", 7}}, 7, {"0:/T/x", "0:/T/x.elf", "0:/x", "0:/x.elf"}},
    // A name with a '.' gets no .elf try.
    {"0:/bin/;0:/", "a.elf", {{0}}, -ENOENT, {"0:/bin/a.elf", "0:/a.elf"}},
    {"0:/bin/;0:/", "a.b", {{"0:/a.b", 3}}, 3, {"0:/bin/a.b", "0:/a.b"}},
    // The first find wins, and a name without .elf is tried first.
    {"0:/;0:/bin/", "x", {{"0:/x", 4}, {"0:/x.elf", 5}}, 4, {"0:/x"}},
    // Any error but -ENOENT stops the search (a non-ELF file, a full process table).
    {"0:/bin/;0:/", "x", {{"0:/bin/x", -EINFORMAT}, {"0:/x", 9}}, -EINFORMAT, {"0:/bin/x"}},
    {"0:/bin/;0:/", "x", {{"0:/bin/x.elf", -EISTKN}}, -EISTKN, {"0:/bin/x", "0:/bin/x.elf"}},
    // A name with '/' or ':' is spawned once, as it is.
    {"0:/bin/;0:/", "sub/x", {{0}}, -ENOENT, {"sub/x"}},
    {"0:/bin/;0:/", "0:/x", {{"0:/x", 6}}, 6, {"0:/x"}},
    {"0:/bin/;0:/", "./x", {{0}}, -ENOENT, {"./x"}},
    // Empty entries are skipped; no PATH or an empty one tries nothing.
    {";;0:/;", "x", {{0}}, -ENOENT, {"0:/x", "0:/x.elf"}},
    {0, "x", {{0}}, -ENOENT, {0}},
    {"", "x", {{0}}, -ENOENT, {0}},
    // A relative entry is joined the same way.
    {"sub", "x", {{0}}, -ENOENT, {"sub/x", "sub/x.elf"}},
};

// Long paths: the entry "0:/" + 251 'p' (254 characters, no '/') + '/' + the name. 259
// characters ("xxxx") is the longest spawn takes: it is tried, and its .elf try is -EINVARG, which
// stops the search; one more ("xxxxx") is -EINVARG before any try.
static char long_entry[300];
static char long_try[300];

static int search_body(void *a)
{
    int i = *(int *)a;
    int nsearches = sizeof(searches) / sizeof(searches[0]);
    const struct search *s;
    struct search built = {0};
    if (i < nsearches)
        s = &searches[i];
    else if (i <= nsearches + 1)
    {
        strcpy(long_entry, "0:/");
        memset(long_entry + 3, 'p', 251);
        long_entry[254] = 0;
        strcpy(long_try, long_entry);
        strcpy(long_try + 254, "/xxxx");
        built.path = long_entry;
        built.name = i == nsearches ? "xxxx" : "xxxxx";
        built.result = -EINVARG;
        built.tries[0] = i == nsearches ? long_try : 0;
        if (i == nsearches && strlen(long_try) != 259)
            return fail("the long path is not 259 characters");
        s = &built;
    }
    else
        return NOT_REACHED;
    path_value = s->path;
    answers = s->answers;
    tries = 0;
    const char argv[] = "prog\0arg";
    int res = user_rorthox_find_and_spawn(s->name, argv, sizeof(argv), 0x40);
    if (res != s->result)
        return fail("another result than the search should give");
    int n = 0;
    while (n < 8 && s->tries[n])
        n++;
    if (tries != n)
        return fail("another number of tries");
    for (int k = 0; k < n; k++)
    {
        if (strcmp(tried[k], s->tries[k]) != 0)
            return fail("another path tried");
    }
    if (n && (spawn_argv_len != sizeof(argv) || memcmp(spawn_argv, argv, sizeof(argv)) != 0 ||
              spawn_flags != 0x40))
        return fail("spawn did not get the arguments and flags");
    if (n && (spawn_env != environment_block || spawn_env_len != sizeof(environment_block)))
        return fail("spawn did not get the program's environment");
    return 0;
}

// rorthox_spawn_line: the words go as a block to the program words[0] names, with the background
// flag when asked; *pid is set only on success.
static int spawn_line_body(void *a)
{
    int i = *(int *)a;
    static const struct answer found[] = {{"0:/blank.elf", 12}, {"0:/bad", -EINFORMAT}, {0}};
    path_value = "0:/bin/;0:/";
    answers = found;
    tries = 0;
    int pid = -77;
    const char *const words[] = {i == 2 ? "bad" : "blank", "one", "two", 0};
    const char *const empty[] = {"blank", "", 0};
    int res = user_rorthox_spawn_line(i == 3 ? empty : words, i == 1, &pid);
    if (i == 2)
        return res != -EINFORMAT || pid != -77 ? fail("the spawn error was not returned, or *pid changed") : 0;
    if (i == 3)
        return res != -EINVARG || pid != -77 || tries ? fail("an empty word reached spawn") : 0;
    if (i > 3)
        return NOT_REACHED;
    if (res != 0 || pid != 12)
        return fail("no success with the child's pid");
    if (spawn_argv_len != 14 || memcmp(spawn_argv, "blank\0one\0two", 14) != 0)
        return fail("spawn did not get the words as a block");
    if (spawn_flags != (i == 1 ? RORTHOX_SPAWN_BACKGROUND : 0u))
        return fail("spawn did not get the background flag as asked");
    return 0;
}

static int cases;
static int failed;
static char current[120];

// Runs one case in its own process; returns its result (0, 1 or NOT_REACHED).
static int run(int (*body)(void *), void *arg, const char *name)
{
    fflush(0);
    pid_t pid = fork();
    if (pid < 0)
    {
        perror("fork");
        exit(2);
    }
    if (pid == 0)
    {
        int rc = body(arg);
        if (rc == 1)
            printf("  FAIL %s: %s\n", name, why);
        fflush(0);
        _exit(rc);
    }
    int status;
    waitpid(pid, &status, 0);
    int rc;
    if (WIFEXITED(status))
        rc = WEXITSTATUS(status);
    else
    {
        printf("  FAIL %s: crashed (signal %d)\n", name, WTERMSIG(status));
        rc = 1;
    }
    if (rc != NOT_REACHED)
    {
        cases++;
        failed += rc != 0;
    }
    return rc;
}

struct job
{
    const char *command;
    int n;
    int result;
};

static int parse_body(void *a)
{
    return parse_case(((struct job *)a)->command);
}
static int parse_fail_body(void *a)
{
    return parse_fail_case(((struct job *)a)->command, ((struct job *)a)->n);
}
static int run_body(void *a)
{
    return run_case(((struct job *)a)->command, ((struct job *)a)->result);
}
static int run_fail_body(void *a)
{
    return run_fail_case(((struct job *)a)->command, ((struct job *)a)->n);
}
static int parse_repeat_body(void *a)
{
    return parse_repeat_case();
}
static int run_repeat_body(void *a)
{
    return run_repeat_case();
}

static void label(const char *kind, const char *command, int n)
{
    int k = 0;
    for (const char *p = kind; *p && k < 40; p++)
        current[k++] = *p;
    current[k++] = ' ';
    current[k++] = '"';
    for (const char *p = command; *p && k < 100; p++)
        current[k++] = *p == '\t' ? '~' : *p;
    if (strlen(command) > 100 - 43)
    {
        current[k++] = '.';
        current[k++] = '.';
    }
    current[k++] = '"';
    if (n)
    {
        current[k++] = ' ';
        current[k++] = '@';
        if (n >= 10)
            current[k++] = '0' + n / 10 % 10;
        current[k++] = '0' + n % 10;
    }
    current[k] = 0;
}

int main(void)
{
    static char commands[16][1100];
    const char *fixed[] = {
        "", " ", "     ", "blank.elf", "  blank.elf  ", "blank.elf a b", "blank.elf   a  b   ", "a\tb c",
    };
    int nfixed = sizeof(fixed) / sizeof(fixed[0]);
    int c = 0;
    make_command(commands[c++], MAX - 1, 1, 0);
    make_command(commands[c++], MAX, 1, 0);
    make_command(commands[c++], MAX + 1, 1, 0);
    make_command(commands[c++], MAX + 2, 1, 0);
    make_command(commands[c++], MAX, 3, 4);
    make_command(commands[c++], MAX + 1, 3, 4);
    make_command(commands[c++], 200, 1, 0);
    make_tab_command(commands[c++], MAX);
    make_tab_command(commands[c++], MAX + 1);
    int ncommands = c;

    struct job job;
    for (int pass = 0; pass < 2; pass++)
    {
        int (*body)(void *) = pass ? run_body : parse_body;
        for (int i = 0; i < nfixed + ncommands; i++)
        {
            job.command = i < nfixed ? fixed[i] : commands[i - nfixed];
            job.result = pass ? 7 - i : 0;
            label(pass ? "system_run" : "parse", job.command, 0);
            run(body, &job, current);
        }
    }

    // Allocation failure at each node: 1, 2, 3 and MAX words.
    char fail_commands[4][1100];
    make_command(fail_commands[0], 1, 1, 0);
    make_command(fail_commands[1], 2, 1, 0);
    make_command(fail_commands[2], 3, 2, 1);
    make_command(fail_commands[3], MAX, 1, 0);
    int reached = 0;
    for (int pass = 0; pass < 2; pass++)
    {
        for (int i = 0; i < 4; i++)
        {
            job.command = fail_commands[i];
            for (int at = 1; at <= MAX + 2; at++)
            {
                job.n = at;
                label(pass ? "system_run, allocation fails" : "parse, allocation fails", job.command, at);
                if (run(pass ? run_fail_body : parse_fail_body, &job, current) == NOT_REACHED)
                    break;
                reached++;
            }
        }
    }
    // Every node's allocation must have been reached: (1 + 2 + 3 + MAX) for parse and for system_run.
    cases++;
    if (reached < 2 * (1 + 2 + 3 + MAX))
    {
        printf("  FAIL allocation failures: only %d of %d node allocations reached\n", reached, 2 * (6 + MAX));
        failed++;
    }

    run(parse_repeat_body, 0, "parse, 40 calls in a row");
    run(run_repeat_body, 0, "system_run, 60 runs in a row");

    // The argument block, the PATH search and spawn_line: each table runs until NOT_REACHED.
    struct
    {
        int (*body)(void *);
        const char *what;
        int expected;
    } tables[] = {
        {block_body, "argument block", 12},
        {search_body, "PATH search", sizeof(searches) / sizeof(searches[0]) + 2},
        {spawn_line_body, "spawn_line", 4},
    };
    for (int t = 0; t < 3; t++)
    {
        int i = 0;
        for (;; i++)
        {
            label(tables[t].what, "", i + 1);
            if (run(tables[t].body, &i, current) == NOT_REACHED)
                break;
        }
        cases++;
        if (i != tables[t].expected)
        {
            printf("  FAIL %s: %d of %d cases ran\n", tables[t].what, i, tables[t].expected);
            failed++;
        }
    }

    printf("shell-command host check: %d of %d cases failed\n", failed, cases);
    return failed ? 1 : 0;
}
