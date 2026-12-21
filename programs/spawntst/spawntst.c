/*
 * Test program for scripts/tests/spawn-start.sh (only copied into test images, also as spchild.elf). The
 * parent modes report TAP results on the debug log (tap.h) and end with 0 if every check passed;
 * the child modes write notes only, so their lines never mix with the parent's results.
 *
 *   spawntst.elf             spawn's successes: two children with argv "report a b" and env X=1
 *                            get different pids, a relative path after chdir, then the keyboard:
 *                            a BACKGROUND child leaves it with the caller (a key sent after
 *                            "# ready spawntst" must reach it), a foreground spawn by a BACKGROUND
 *                            child leaves it with the caller too, and so do syscalls 7 and 6 called
 *                            by a BACKGROUND child (nest7, nest6); syscall 6 called by the caller
 *                            itself, which has the keys, hands them to the new program (a key sent
 *                            after its "# ready spchild" reaches it; the next, sent once the caller
 *                            has its keys back, reaches the caller); a foreground child takes it
 *   spawntst.elf refuse      every refusal (flags, blocks, environments, pointers, paths, a missing
 *                            file, a text file), aimed at taptest.elf; then BACKGROUND children
 *                            until -EISTKN ("# slots <n>"), which end when 0:/GO.TXT exists
 *   spchild.elf report ...   "# report <pid> cwd=<dir> argv=<w0>,<w1>,... env=<e0>|<e1>|..."
 *   spchild.elf keys <file>  "# keys <pid> <file>", "# ready spchild", then polls for a key until it gets
 *                            one or <file> exists: "# report-key <pid> <key>" (0 for none). A program
 *                            started by syscall 6 has no arguments (argc 0) and runs "keys 0:/STOP6.TXT"
 *   spchild.elf nest7 <file> runs "spchild.elf keys <file>" through syscall 7: "# nested7 <result>"
 *   spchild.elf hold <file>  waits until <file> exists, then ends with 0
 *   spchild.elf nest <file>  spawns "spchild.elf keys <file>" without the flag (a foreground spawn
 *                            by a caller in the background): "# nested <pid>"
 *   spchild.elf nest6        starts "spchild.elf" through syscall 6 (argc 0, see keys)
 *   spawntst.elf wait        wait (scripts/tests/wait.sh): children that end with 0, 3, -1, by a
 *                            page fault and by breaking a pledge give exactly those statuses
 *                            (-EFAULT for the fault, -EPERM for the pledge); NOHANG
 *                            gives 0 while a child runs and its pid once it ended; a second wait,
 *                            the caller itself, the shell (pid 1, the first program) and a pid
 *                            nobody has give -ECHILD; a NULL status reaps; a status the caller
 *                            can't write is -EFAULT and the status stays; the caller blocks while
 *                            a child sleeps 300 ms; then a foreground child ends and the keyboard
 *                            comes back: a key sent after "# ready spawntst" must reach it
 *   spchild.elf code <n>     ends with status n
 *   spchild.elf fault        writes to the kernel image (a page fault ends it)
 *   spchild.elf pledge       gives up rpath, then opens a file to read (the pledge ends it)
 *   spchild.elf nap <ms>     sleeps ms milliseconds, then ends with 0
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
    tap_note_string("keys", rorthox_getpid(), stop);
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

// Syscall 7, as rorthox_system_run (the library's way to start a program) calls it.
static int nest7(const char *stop)
{
    char command[128] = "spchild.elf keys ";
    strncpy(command + strlen(command), stop, sizeof(command) - strlen(command) - 1);
    int res = rorthox_system_run(command);
    tap_note("nested7", res);
    return res == 7 ? 0 : 1;
}

// Syscall 6 returns nothing, and the program it starts has argc 0.
static int nest6(void)
{
    rorthox_process_load_start("spchild.elf");
    return 0;
}

// True while this process has its console's keys (process_list's keyboard flag).
static bool has_keyboard(void)
{
    struct rorthox_process_info list[32];
    int self = rorthox_getpid();
    int count = rorthox_process_list(list, sizeof(list));
    for (int i = 0; i < count && i < 32; i++)
    {
        if (list[i].pid == self)
        {
            return list[i].flags & RORTHOX_PROCESS_KEYBOARD;
        }
    }
    return false;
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

    // Syscall 7 by a BACKGROUND child: the keys stay here as well.
    int nested7 = spawn_words("0:/spchild.elf", "spchild.elf nest7 0:/STOP5.TXT", 0, RORTHOX_SPAWN_BACKGROUND);
    tap_ok(nested7 > 0, "spawn a BACKGROUND child that starts a program through syscall 7");
    tap_ready("spawntst");
    key = poll_key(0);
    tap_ok(key == 'q', "syscall 7 by a BACKGROUND child leaves the keyboard with the caller");
    tap_note("key", key);
    create("0:/STOP5.TXT");

    // Syscall 6 by this process, which has the keys: the new program takes them and the first key is
    // its. We wait until the keys are back here (its end hands them back); then the second key, sent
    // after our marker, is ours. If 6 kept the keys, the first key reaches us at once and the check
    // fails; STOP6.TXT then lets the program end.
    rorthox_process_load_start("spchild.elf");
    for (int i = 0; i < POLLS && !has_keyboard(); i++)
    {
        sleep(10);
    }
    tap_ready("spawntst");
    key = poll_key(0);
    tap_ok(key == 'h', "syscall 6 by the keyboard's owner hands the keys on, and they come back");
    tap_note("key", key);
    if (key != 'h')
    {
        create("0:/STOP6.TXT");
    }

    // Syscall 6 by a BACKGROUND child: the keys stay here. Its program ends when STOP6.TXT exists.
    int nested6 = spawn_words("0:/spchild.elf", "spchild.elf nest6", 0, RORTHOX_SPAWN_BACKGROUND);
    tap_ok(nested6 > 0, "spawn a BACKGROUND child that starts a program through syscall 6");
    tap_ready("spawntst");
    key = poll_key(0);
    tap_ok(key == 'p', "syscall 6 by a BACKGROUND child leaves the keyboard with the caller");
    tap_note("key", key);
    create("0:/STOP6.TXT");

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

    expect("NULL path", rorthox_spawn(0, args, n, 0, 0, 0), -EFAULT);
    expect("kernel path", rorthox_spawn((const char *)0x100000, args, n, 0, 0, 0), -EFAULT);
    expect("NULL argv", rorthox_spawn(target, 0, n, 0, 0, 0), -EFAULT);
    expect("kernel argv", rorthox_spawn(target, (const void *)0x100000, n, 0, 0, 0), -EFAULT);
    expect("kernel environment", rorthox_spawn(target, args, n, (const void *)0x100000, 4, 0), -EFAULT);
    char *end = env + PAGE - 4;
    memcpy(end, (void *)"x\0y\0", 4);
    expect("argv past the end of owned memory", rorthox_spawn(target, end, 8, 0, 0, 0), -EFAULT);
    memcpy(end, (void *)"X=1\0", 4);
    expect("an environment past the end of owned memory", rorthox_spawn(target, args, n, end, 8, 0), -EFAULT);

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
    expect("a directory", rorthox_spawn("0:/SUB", args, n, 0, 0, 0), -EISDIR);
    expect("the root", rorthox_spawn("0:/", args, n, 0, 0, 0), -EISDIR);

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

// A decimal number with an optional '-'.
static int number(const char *text)
{
    int sign = 1, n = 0;
    if (*text == '-')
    {
        sign = -1;
        text++;
    }
    for (; *text >= '0' && *text <= '9'; text++)
    {
        n = n * 10 + (*text - '0');
    }
    return sign * n;
}

// Spawns "spchild.elf <words>" in the background and waits for it: its status, or the wait's error
// as a status no check expects ("# <what> wait <error>").
static int run_child(const char *what, const char *words)
{
    int pid = spawn_words("0:/spchild.elf", words, 0, RORTHOX_SPAWN_BACKGROUND);
    int status = 0x7fff;
    int res = rorthox_wait(pid, &status, 0);
    if (pid <= 0 || res != pid)
    {
        tap_note(what, res);
        return 0x7ffe;
    }
    return status;
}

static int waits(void)
{
    int self = rorthox_getpid();
    int status = 0;
    expect("a child that ends with 0", run_child("code 0", "spchild.elf code 0"), 0);
    expect("a child that ends with 3", run_child("code 3", "spchild.elf code 3"), 3);
    expect("a child that ends with -1", run_child("code -1", "spchild.elf code -1"), -1);
    expect("a child a page fault ends: -EFAULT", run_child("fault", "spchild.elf fault"), -EFAULT);
    expect("a child a pledge ends: -EPERM", run_child("pledge", "spchild.elf pledge"), -EPERM);

    // NOHANG: 0 while the child runs, its pid once it ended.
    int pid = spawn_words("0:/spchild.elf", "spchild.elf hold 0:/WAIT1.TXT", 0, RORTHOX_SPAWN_BACKGROUND);
    status = 0x55;
    expect("NOHANG while the child runs", rorthox_wait(pid, &status, RORTHOX_WAIT_NOHANG), 0);
    expect("NOHANG writes no status", status, 0x55);
    create("0:/WAIT1.TXT");
    int res = 0;
    for (int i = 0; i < POLLS && res == 0; i++)
    {
        sleep(10);
        res = rorthox_wait(pid, &status, RORTHOX_WAIT_NOHANG);
    }
    expect("NOHANG once the child ended: its pid", res, pid);
    expect("and its status", status, 0);
    expect("a second wait for it", rorthox_wait(pid, &status, 0), -ECHILD);
    expect("wait for the caller itself", rorthox_wait(self, &status, 0), -ECHILD);
    tap_ok(self != 1, "the caller is not the first program");
    expect("wait for the shell", rorthox_wait(1, &status, 0), -ECHILD);
    expect("wait for a pid nobody has", rorthox_wait(self + 1000, &status, 0), -ECHILD);
    expect("pid 0", rorthox_wait(0, &status, 0), -EINVARG);
    expect("an unknown flag", rorthox_wait(self, &status, 2), -EINVARG);

    pid = spawn_words("0:/spchild.elf", "spchild.elf code 0", 0, RORTHOX_SPAWN_BACKGROUND);
    expect("a NULL status", rorthox_wait(pid, 0, 0), pid);

    // A status the caller can't write is refused before anything else: the record stays. The nap
    // lets the child end first, so the refused call meets its record; the wait after it must still
    // find it (a consumed record would give -ECHILD).
    pid = spawn_words("0:/spchild.elf", "spchild.elf code 5", 0, RORTHOX_SPAWN_BACKGROUND);
    sleep(500);
    expect("a status in kernel memory", rorthox_wait(pid, (int *)0x100000, 0), -EFAULT);
    status = 0;
    expect("the status stayed for a later wait", rorthox_wait(pid, &status, 0), pid);
    expect("with the status 5", status, 5);

    // The caller blocks until the child ends: a child that sleeps 300 ms (at least 30 ticks).
    uint32_t before = rorthox_get_ticks();
    expect("a child that sleeps 300 ms", run_child("nap", "spchild.elf nap 300"), 0);
    uint32_t ticks = rorthox_get_ticks() - before;
    tap_ok(ticks >= 30, "wait returned after the child's sleep");
    tap_note("ticks", (int)ticks);

    // A foreground child takes the keyboard; when it ends, it comes back here.
    pid = spawn_words("0:/spchild.elf", "spchild.elf code 0", 0, 0);
    expect("a foreground child", rorthox_wait(pid, &status, 0), pid);
    tap_ready("spawntst");
    int key = poll_key(0);
    tap_ok(key == 'k', "the keyboard came back when the foreground child ended");
    tap_note("key", key);
    return tap_done();
}

int main(int argc, char **argv)
{
    if (argc < 1)
    {
        // Started by syscall 6, which passes no arguments.
        return keys("0:/STOP6.TXT");
    }
    const char *mode = argc > 1 ? argv[1] : "";
    if (same(mode, "code") && argc > 2)
    {
        return number(argv[2]);
    }
    if (same(mode, "fault"))
    {
        // The kernel image is read-only to a program: the write is a page fault.
        *(volatile int *)0x100000 = 1;
        return 1;
    }
    if (same(mode, "pledge"))
    {
        rorthox_pledge(RORTHOX_PLEDGE_ALL & ~RORTHOX_PLEDGE_RPATH);
        rorthox_open("0:/spchild.elf", RORTHOX_FILE_READ);
        return 1;
    }
    if (same(mode, "nap") && argc > 2)
    {
        sleep(number(argv[2]));
        return 0;
    }
    if (same(mode, "wait"))
    {
        return waits();
    }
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
    if (same(mode, "nest7") && argc > 2)
    {
        return nest7(argv[2]);
    }
    if (same(mode, "nest6"))
    {
        return nest6();
    }
    if (same(mode, "refuse"))
    {
        return refusals();
    }
    return successes();
}
