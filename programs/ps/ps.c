#include "rorthox.h"
#include "stdlib.h"

// Room for more processes than the kernel has slots (16): ps never misses one.
#define PS_MAX 32

// Appends <text> to line at *at, padded with spaces to <width> characters (on the left when
// <right> is set); longer text is kept whole.
static void ps_field(char *line, int *at, const char *text, int width, int right)
{
    int length = 0;
    while (text[length])
    {
        length++;
    }
    for (int i = length; right && i < width; i++)
    {
        line[(*at)++] = ' ';
    }
    for (int i = 0; i < length; i++)
    {
        line[(*at)++] = text[i];
    }
    for (int i = length; !right && i < width; i++)
    {
        line[(*at)++] = ' ';
    }
}

// The state as one letter (R runnable, S sleeping, K waiting for a key, B blocked), then + when
// the process gets its console's keys and s when it leads the console.
static void ps_state(char *out, const struct rorthox_process_info *info)
{
    static const char letters[] = "RSKB";
    int at = 0;
    out[at++] = info->state < sizeof(letters) - 1 ? letters[info->state] : '?';
    if (info->flags & RORTHOX_PROCESS_KEYBOARD)
    {
        out[at++] = '+';
    }
    if (info->flags & RORTHOX_PROCESS_LEADER)
    {
        out[at++] = 's';
    }
    out[at] = 0;
}

// ps: one line per process alive (syscall 41), in slot order: its pid, its parent's pid (0 for
// none), its console, its state and its file name. Returns 0, or the error of process_list.
int main(int argc, char **argv)
{
    struct rorthox_process_info list[PS_MAX];
    int count = rorthox_process_list(list, sizeof(list));
    if (count < 0)
    {
        return count;
    }
    print("  PID  PPID TTY STATE NAME\n");
    for (int i = 0; i < count && i < PS_MAX; i++)
    {
        struct rorthox_process_info *info = &list[i];
        // Every field at its widest (a pid of 11 characters), the name, the newline and the NUL
        char line[11 + 1 + 11 + 1 + 3 + 1 + 5 + 1 + RORTHOX_PROCESS_NAME_SIZE + 1];
        char state[4];
        char console[2] = {(char)('0' + info->console % 10), 0};
        int at = 0;
        ps_field(line, &at, itoa(info->pid), 5, 1);
        ps_field(line, &at, " ", 1, 0);
        ps_field(line, &at, itoa(info->parent_pid), 5, 1);
        ps_field(line, &at, " ", 1, 0);
        ps_field(line, &at, console, 3, 1);
        ps_field(line, &at, " ", 1, 0);
        ps_state(state, info);
        ps_field(line, &at, state, 5, 0);
        ps_field(line, &at, " ", 1, 0);
        // The kernel ends the name within its 32 bytes; make sure of it
        info->name[RORTHOX_PROCESS_NAME_SIZE - 1] = 0;
        ps_field(line, &at, info->name, 0, 0);
        line[at++] = '\n';
        line[at] = 0;
        print(line);
    }
    return 0;
}
