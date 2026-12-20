/*
 * Test program for scripts/tests/ps.sh (only copied into test images). The shell on console 1 runs it
 * right after boot, so the processes alive are the four console shells and this program. It checks
 * process_list (syscall 41) and reports TAP results on the debug log, ending with 0 if all passed:
 *   - the call returns 5 and writes 5 entries; every state is 0-3, reserved is 0 and every name is
 *     NUL-terminated with zero bytes after it;
 *   - each console 1-4 has one leader: shell.elf, parent 0; the leaders of consoles 2-4 get their
 *     console's keys, console 1's leader doesn't (this program has them);
 *   - this program: its pid, its parent is console 1's leader, console 1, runnable, the keys of its
 *     console and not a leader, name pstest.elf;
 *   - a size of 44 returns 5 and writes only the first entry; UINT32_MAX writes the 5 entries only (both
 *     the same processes as the first call); 43 and 0 return -EINVARG; a NULL,
 *     kernel or read-only buffer and one too short for the 5 entries return -EFAULT; a refused call
 *     writes nothing.
 */
#include <stdbool.h>
#include "rorthox.h"
#include "stdlib.h"
#include "string.h"
#include "memory.h"
#include "tap.h"

#define ENTRY ((int)sizeof(struct rorthox_process_info))
#define ROOM 16
#define ALIVE 5

static struct rorthox_process_info list[ROOM];
static struct rorthox_process_info again[ROOM];

static bool same(const char *a, const char *b)
{
    return strncmp(a, b, RORTHOX_PROCESS_NAME_SIZE) == 0;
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

// The count bytes at p are all <byte>.
static bool filled(const void *p, int count, unsigned char byte)
{
    const unsigned char *bytes = p;
    for (int i = 0; i < count; i++)
    {
        if (bytes[i] != byte)
        {
            return false;
        }
    }
    return true;
}

// The count entries at a and b are the same processes, byte for byte except the state: the shell
// on console 1 may go from runnable to blocked (its wait for this program) between two calls.
static bool same_entries(struct rorthox_process_info *a, struct rorthox_process_info *b, int count)
{
    for (int i = 0; i < count; i++)
    {
        struct rorthox_process_info x = a[i], y = b[i];
        x.state = y.state = 0;
        if (memcmp(&x, &y, ENTRY) != 0)
        {
            return false;
        }
    }
    return true;
}

// A name ends within its bytes and is followed by zero bytes only.
static bool clean_name(const struct rorthox_process_info *info)
{
    int length = strnlen(info->name, RORTHOX_PROCESS_NAME_SIZE);
    return length < RORTHOX_PROCESS_NAME_SIZE && filled(info->name + length, RORTHOX_PROCESS_NAME_SIZE - length, 0);
}

static void whole_list(int count)
{
    bool shaped = true;
    for (int i = 0; i < count && i < ROOM; i++)
    {
        shaped = shaped && list[i].pid > 0 && list[i].state <= 3 && list[i].reserved == 0 && clean_name(&list[i]);
    }
    tap_ok(shaped, "every entry has a pid, a state 0-3, reserved 0 and a clean name");

    int leaders[5] = {0};
    bool leaders_right = true;
    for (int i = 0; i < count && i < ROOM; i++)
    {
        const struct rorthox_process_info *info = &list[i];
        if (!(info->flags & RORTHOX_PROCESS_LEADER))
        {
            continue;
        }
        if (info->console < 1 || info->console > 4 || leaders[info->console])
        {
            leaders_right = false;
            continue;
        }
        leaders[info->console] = info->pid;
        // Console 1's keys are this program's; the other consoles' are their shells'
        bool keys = (info->flags & RORTHOX_PROCESS_KEYBOARD) != 0;
        leaders_right = leaders_right && info->parent_pid == 0 && same(info->name, "shell.elf") && keys == (info->console != 1);
    }
    for (int console = 1; console <= 4; console++)
    {
        leaders_right = leaders_right && leaders[console] > 0;
    }
    tap_ok(leaders_right, "one shell leads each console 1-4, parent 0, keys on consoles 2-4");

    int self = rorthox_getpid();
    const struct rorthox_process_info *me = 0;
    for (int i = 0; i < count && i < ROOM; i++)
    {
        if (list[i].pid == self)
        {
            me = &list[i];
        }
    }
    tap_ok(me && me->parent_pid == leaders[1] && me->console == 1 && me->state == 0 &&
               me->flags == RORTHOX_PROCESS_KEYBOARD && same(me->name, "pstest.elf"),
           "this program: parent console 1's shell, console 1, runnable, the keys, pstest.elf");
}

// The call with a buffer of 0x5a bytes is refused with want and writes nothing.
static void refused(const char *what, void *buffer, unsigned int size, int want, void *watch, int watch_size)
{
    memset(watch, 0x5a, watch_size);
    int res = rorthox_process_list(buffer, size);
    expect(what, res, want);
    if (!filled(watch, watch_size, 0x5a))
    {
        tap_fail(what, "bytes written");
    }
}

int main(int argc, char **argv)
{
    int count = rorthox_process_list(list, sizeof(list));
    expect("the four shells and this program", count, ALIVE);
    whole_list(count);

    // One entry's room: the count, the first entry, nothing after it
    memset(again, 0x5a, sizeof(again));
    expect("a size of 44 returns the count", rorthox_process_list(again, ENTRY), ALIVE);
    tap_ok(same_entries(&again[0], &list[0], 1) && filled(&again[1], sizeof(again) - ENTRY, 0x5a),
           "a size of 44 writes the first entry only");
    memset(again, 0x5a, sizeof(again));
    expect("a size of UINT32_MAX returns the count", rorthox_process_list(again, 0xffffffffu), ALIVE);
    tap_ok(same_entries(again, list, ALIVE) && filled(&again[ALIVE], sizeof(again) - ALIVE * ENTRY, 0x5a),
           "a size of UINT32_MAX writes the entries alive only");

    refused("a size of 43 is -EINVARG", again, ENTRY - 1, -EINVARG, again, sizeof(again));
    refused("a size of 0 is -EINVARG", again, 0, -EINVARG, again, sizeof(again));
    refused("a NULL buffer is -EFAULT", 0, sizeof(again), -EFAULT, again, sizeof(again));
    refused("a kernel buffer is -EFAULT", (void *)0x100000, sizeof(again), -EFAULT, again, sizeof(again));
    refused("a read-only buffer is -EFAULT", (void *)main, sizeof(again), -EFAULT, again, sizeof(again));
    // Room for two entries at the end of an allocation: the five run past it
    char *two = malloc(2 * ENTRY);
    if (two)
    {
        refused("a buffer too short for the entries is -EFAULT", two, sizeof(again), -EFAULT, two, 2 * ENTRY);
        free(two);
    }
    else
    {
        tap_fail("a buffer too short for the entries is -EFAULT", "no memory");
    }
    return tap_done();
}
