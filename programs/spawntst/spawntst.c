/*
 * Test program for scripts/tests/spawn-start.sh (only copied into test images, also as spchild.elf). The
 * parent modes report TAP results on the debug log (tap.h) and end with 0 if every check passed;
 * the child modes write notes only, so their lines never mix with the parent's results.
 *
 *   spawntst.elf             spawn's successes: two children with argv "report a b" and env X=1
 *                            get different pids, a relative path after chdir, then the keyboard:
 *                            a BACKGROUND child leaves it with the caller (a key sent after
 *                            "# ready spawntst" must reach it), a foreground spawn by a BACKGROUND
 *                            child leaves it with the caller too, a foreground child takes it
 *   spawntst.elf refuse      every refusal (flags, blocks, environments, pointers, paths, a missing
 *                            file, a text file), aimed at taptest.elf; then BACKGROUND children
 *                            until -EISTKN ("# slots <n>"), which end when 0:/GO.TXT exists
 *   spchild.elf report ...   "# report <pid> cwd=<dir> argv=<w0>,<w1>,... env=<e0>|<e1>|..."
 *   spchild.elf keys <file>  "# ready spchild", then polls for a key until it gets one or <file>
 *                            exists: "# report-key <pid> <key>" (0 for none)
 *   spchild.elf hold <file>  waits until <file> exists, then ends with 0
 *   spchild.elf nest <file>  spawns "spchild.elf keys <file>" without the flag (a foreground spawn
 *                            by a caller in the background): "# nested <pid>"
 */
#include <stdbool.h>
#include "rorthox.h"
#include "stdlib.h"
#include "string.h"
#include "memory.h"
#include "tap.h"

#define PAGE 4096
// The longest a child polls (in 10 ms steps) before it gives up.
#define POLLS 6000

static char line[256];
static int length;

static void put(const char *text)
{
    while (*text && length < (int)sizeof(line) - 1)
    {
        line[length++] = *text++;
    }
    line[length] = 0;
}

static bool same(const char *a, const char *b)
{
    return strncmp(a, b, 300) == 0;
}

static bool exists(const char *path)
{
    int fd = rorthox_open(path, RORTHOX_FILE_READ);
    if (fd > 0)
    {
        rorthox_close(fd);
        return true;
    }
    return false;
}

static void create(const char *path)
{
    int fd = rorthox_open(path, RORTHOX_FILE_WRITE);
    if (fd > 0)
    {
        rorthox_close(fd);
    }
}

// Waits up to POLLS x 10 ms for a key, returning early (with 0) once <stop> exists.
static int poll_key(const char *stop)
{
    for (int i = 0; i < POLLS; i++)
    {
        int key = rorthox_getkey();
        if (key)
        {
            return key;
        }
        if (stop && exists(stop))
        {
            return 0;
        }
        sleep(10);
    }
    return 0;
}

static int report(int argc, char **argv)
{
    char cwd[300];
    memset(cwd, 0, sizeof(cwd));
    rorthox_getcwd(cwd, sizeof(cwd));
    length = 0;
    put("# report ");
    put(itoa(rorthox_getpid()));
    put(" cwd=");
    put(cwd);
    put(" argv=");
    for (int i = 0; i < argc; i++)
    {
        put(i ? "," : "");
        put(argv[i]);
    }
    put(" env=");
    unsigned int size = 0;
    const char *environment = rorthox_environment(&size);
    for (unsigned int at = 0; at < size; at += strlen(environment + at) + 1)
    {
        put(at ? "|" : "");
        put(environment + at);
    }
    rorthox_debug_write(line);
    return 0;
}

static int keys(const char *stop)
{
    tap_ready("spchild");
    int key = poll_key(stop);
    length = 0;
    put("# report-key ");
    put(itoa(rorthox_getpid()));
    put(" ");
    put(itoa(key));
    rorthox_debug_write(line);
    return 0;
}

static int hold(const char *go)
{
    for (int i = 0; i < POLLS; i++)
    {
        if (exists(go))
        {
            return 0;
        }
        sleep(10);
    }
    return 1;
}

// An argument block: the words of <words> (separated by spaces) each with its NUL. Returns its length.
static unsigned int block(char *out, const char *words)
{
    unsigned int n = 0;
    for (; *words; words++)
    {
        out[n++] = *words == ' ' ? 0 : *words;
    }
    out[n++] = 0;
    return n;
}

static int spawn_words(const char *path, const char *words, const char *env, unsigned int flags)
{
    char argv[256];
    unsigned int n = block(argv, words);
    return rorthox_spawn(path, argv, n, env, env ? strlen(env) + 1 : 0, flags);
}

static int nest(const char *stop)
{
    char words[128] = "spchild.elf keys ";
    strncpy(words + strlen(words), stop, sizeof(words) - strlen(words) - 1);
    int pid = spawn_words("0:/spchild.elf", words, 0, 0);
    length = 0;
    put("# nested ");
    put(itoa(pid));
    rorthox_debug_write(line);
    return pid > 0 ? 0 : 1;
}

static void expect(const char *what, int res, int want)
{
    if (res == want)
    {
        tap_ok(true, what);
        return;
    }
    tap_fail(what, "wrong result");
    tap_note(what, res);
}

static int successes(void)
{
    int self = rorthox_getpid();
    tap_ok(self > 0, "getpid gives 1 or more");
    tap_note("self", self);

    int first = spawn_words("0:/spchild.elf", "spchild.elf report a b", "X=1", RORTHOX_SPAWN_BACKGROUND);
    tap_ok(first > 0 && first != self, "spawn returns a new pid");
    tap_note("child1", first);
    int second = spawn_words("spchild.elf", "spchild.elf report a b", "X=1", RORTHOX_SPAWN_BACKGROUND);
    tap_ok(second > 0 && second != first && second != self, "a second spawn returns another pid");
    tap_note("child2", second);

    tap_ok(rorthox_chdir("SUB") == 0, "chdir SUB");
    int relative = rorthox_spawn("../spchild.elf", "spchild.elf\0report\0rel", 23, 0, 0, RORTHOX_SPAWN_BACKGROUND);
    tap_ok(relative > 0, "a path relative to the current directory");
    tap_note("child3", relative);
    tap_ok(rorthox_chdir("/") == 0, "chdir back to the root");

    // The keyboard stays with the caller: the test sends a key after both ready markers.
    int background = spawn_words("0:/spchild.elf", "spchild.elf keys 0:/STOP1.TXT", 0, RORTHOX_SPAWN_BACKGROUND);
    tap_ok(background > 0, "spawn a BACKGROUND child");
    tap_note("child4", background);
    tap_ready("spawntst");
    int key = poll_key(0);
    tap_ok(key == 'b', "a BACKGROUND child leaves the keyboard with the caller");
    tap_note("key", key);
    create("0:/STOP1.TXT");

    // A BACKGROUND child that spawns without the flag doesn't have the keys to give: they stay here.
    int nested = spawn_words("0:/spchild.elf", "spchild.elf nest 0:/STOP3.TXT", 0, RORTHOX_SPAWN_BACKGROUND);
    tap_ok(nested > 0, "spawn a BACKGROUND child that spawns a foreground one");
    tap_ready("spawntst");
    key = poll_key(0);
    tap_ok(key == 'n', "a foreground spawn by a BACKGROUND child leaves the keyboard with the caller");
    tap_note("key", key);
    create("0:/STOP3.TXT");

    // Without the flag the child takes the keyboard: the next key is its.
    int foreground = spawn_words("0:/spchild.elf", "spchild.elf keys 0:/STOP2.TXT", 0, 0);
    tap_ok(foreground > 0, "spawn a foreground child");
    tap_note("child5", foreground);
    tap_ready("spawntst");
    return tap_done();
}

static int refusals(void)
{
    char *page = malloc(2 * PAGE);
    char *env = malloc(PAGE);
    if (!page || !env)
    {
        tap_fail("allocate", "malloc failed");
        return tap_done();
    }
    const char *target = "0:/taptest.elf";
    char args[64];
    unsigned int n = block(args, "taptest.elf pass");

    expect("unknown flag 2", rorthox_spawn(target, args, n, 0, 0, 2), -EINVARG);
    expect("unknown flag 0x80000000", rorthox_spawn(target, args, n, 0, 0, 0x80000000u), -EINVARG);
    expect("argv_len 0", rorthox_spawn(target, args, 0, 0, 0, 0), -EINVARG);
    memset(page, 'a', 2 * PAGE);
    page[PAGE] = 0;
    expect("argv_len 4097", rorthox_spawn(target, page, PAGE + 1, 0, 0, 0), -EINVARG);
    expect("no NUL at the end of the block", rorthox_spawn(target, args, n - 1, 0, 0, 0), -EINVARG);
    expect("an empty word", rorthox_spawn(target, "taptest.elf\0\0pass", 18, 0, 0, 0), -EINVARG);
    page[511] = 0;
    page[1024] = 0;
    expect("a word of 511 bytes and one of 512", rorthox_spawn(target, page, 512 + 513, 0, 0, 0), -EINVARG);
    memset(page, 0, 2 * PAGE);
    for (int i = 0; i < 33; i++)
    {
        page[2 * i] = 'w';
    }
    expect("33 words", rorthox_spawn(target, page, 66, 0, 0, 0), -EINVARG);

    expect("an entry without '='", rorthox_spawn(target, args, n, "X", 2, 0), -EINVARG);
    expect("an environment without its last NUL", rorthox_spawn(target, args, n, "X=1", 3, 0), -EINVARG);
    expect("a duplicate name", rorthox_spawn(target, args, n, "X=1\0X=2", 8, 0), -EINVARG);
    memset(env, 'v', PAGE);
    memcpy(env, (void *)"X=", 2);
    env[1024] = 0;
    expect("an environment of 1025 bytes", rorthox_spawn(target, args, n, env, 1025, 0), -EINVARG);

    expect("NULL path", rorthox_spawn(0, args, n, 0, 0, 0), -EINVARG);
    expect("kernel path", rorthox_spawn((const char *)0x100000, args, n, 0, 0, 0), -EINVARG);
    expect("NULL argv", rorthox_spawn(target, 0, n, 0, 0, 0), -EINVARG);
    expect("kernel argv", rorthox_spawn(target, (const void *)0x100000, n, 0, 0, 0), -EINVARG);
    expect("kernel environment", rorthox_spawn(target, args, n, (const void *)0x100000, 4, 0), -EINVARG);
    char *end = env + PAGE - 4;
    memcpy(end, (void *)"x\0y\0", 4);
    expect("argv past the end of owned memory", rorthox_spawn(target, end, 8, 0, 0, 0), -EINVARG);
    memcpy(end, (void *)"X=1\0", 4);
    expect("an environment past the end of owned memory", rorthox_spawn(target, args, n, end, 8, 0), -EINVARG);

    expect("an empty path", rorthox_spawn("", args, n, 0, 0, 0), -EINVARG);
    expect("an empty component", rorthox_spawn("0:/taptest.elf//x", args, n, 0, 0, 0), -EINVARG);
    expect("a trailing slash", rorthox_spawn("0:/taptest.elf/", args, n, 0, 0, 0), -EINVARG);
    expect("a control character", rorthox_spawn("0:/tap\001test.elf", args, n, 0, 0, 0), -EINVARG);
    memset(page, 'a', 200);
    memcpy(page, (void *)"0:/", 3);
    page[108] = 0;
    expect("a path of 108 bytes", rorthox_spawn(page, args, n, 0, 0, 0), -EINVARG);
    expect("a missing file", rorthox_spawn("0:/NOFILE.ELF", args, n, 0, 0, 0), -ENOENT);
    expect("a text file", rorthox_spawn("0:/NOTE.TXT", args, n, 0, 0, 0), -EINFORMAT);

    // Nothing above took a slot: children until every slot is taken.
    int slots = 0;
    int res;
    while ((res = spawn_words("0:/spchild.elf", "spchild.elf hold 0:/GO.TXT", 0, RORTHOX_SPAWN_BACKGROUND)) > 0)
    {
        slots++;
    }
    expect("spawn when every slot is taken", res, -EISTKN);
    tap_note("slots", slots);
    create("0:/GO.TXT");
    return tap_done();
}

int main(int argc, char **argv)
{
    const char *mode = argc > 1 ? argv[1] : "";
    if (same(mode, "report"))
    {
        return report(argc, argv);
    }
    if (same(mode, "keys") && argc > 2)
    {
        return keys(argv[2]);
    }
    if (same(mode, "hold") && argc > 2)
    {
        return hold(argv[2]);
    }
    if (same(mode, "nest") && argc > 2)
    {
        return nest(argv[2]);
    }
    if (same(mode, "refuse"))
    {
        return refusals();
    }
    return successes();
}
