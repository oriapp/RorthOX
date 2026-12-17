#include "rorthox.h"
#include "stdio.h"
#include "string.h"

// strace <program> [arguments]: runs the program with its syscalls traced to the kernel log
// (dmesg shows them). The kernel traces only the programs of that name this one starts (and the
// ones they start), so the same program run later from the shell isn't traced.
int main(int argc, char const **argv)
{
    if (argc < 2)
    {
        print("usage: strace <program> [arguments]\n");
        return 1;
    }

    // The kernel matches the program's file name: the part after its last '/'.
    const char *name = argv[1];
    for (const char *p = argv[1]; *p; p++)
    {
        if (*p == '/')
        {
            name = p + 1;
        }
    }
    if (rorthox_trace(name) < 0)
    {
        printf("strace: cannot trace %s\n", argv[1]);
        return 1;
    }

    // The command for syscall 7: the program and its arguments, one node each, in one allocation.
    struct command_argument *command = rorthox_malloc((argc - 1) * sizeof(struct command_argument));
    if (!command)
    {
        rorthox_trace("");
        print("strace: out of memory\n");
        return 1;
    }
    for (int i = 1; i < argc; i++)
    {
        struct command_argument *argument = &command[i - 1];
        strncpy(argument->argument, argv[i], sizeof(argument->argument));
        argument->next = i + 1 < argc ? &command[i] : 0;
    }

    int res = rorthox_system(command);
    // The started program keeps its trace; later programs of the same name don't get one.
    rorthox_trace("");
    rorthox_free(command);
    if (res < 0)
    {
        printf("strace: cannot run %s\n", argv[1]);
        return 1;
    }
    return 0;
}
