#ifndef RORTHOX_PROCESS_H
#define RORTHOX_PROCESS_H

#include <stdint.h>
#include <stddef.h>

// Starting a program with spawn (docs/processes.md "Starting programs"). The argument block is
// 1 to RORTHOX_ARGUMENT_BLOCK_SIZE bytes holding 1 to MAX_COMMAND_ARGUMENTS (config.mk) words,
// each 1 to COMMAND_ARGUMENT_SIZE - 1 bytes (any byte but NUL) and its NUL, with no bytes after
// the last NUL. Word 0 is the program's name as the user typed it.
#define RORTHOX_ARGUMENT_BLOCK_SIZE 4096

// spawn's flags: the child doesn't take the keyboard of its console.
#define RORTHOX_SPAWN_BACKGROUND 1

// wait's flags: return 0 at once if the child still runs.
#define RORTHOX_WAIT_NOHANG 1

// process_list's flags: the process gets the keys of its console, and it leads that console (the
// shell started there at boot).
#define RORTHOX_PROCESS_KEYBOARD 1
#define RORTHOX_PROCESS_LEADER 2

// The size of a name in process_list, with its NUL.
#define RORTHOX_PROCESS_NAME_SIZE 32

// One process as process_list (syscall 41) writes it.
struct rorthox_process_info
{
    int32_t pid;
    int32_t parent_pid; // 0 for none: the console shells, and a process whose parent ended
    uint8_t console;    // 1-4
    uint8_t state;      // 0 runnable, 1 sleeping, 2 waiting for a key, 3 blocked
    uint8_t flags;      // RORTHOX_PROCESS_KEYBOARD, RORTHOX_PROCESS_LEADER
    uint8_t reserved;   // 0
    // The file name (after the last '/'), cut to fit, NUL-terminated, the rest zero
    char name[RORTHOX_PROCESS_NAME_SIZE];
};

_Static_assert(sizeof(struct rorthox_process_info) == 44, "process info must be 44 bytes");
_Static_assert(offsetof(struct rorthox_process_info, parent_pid) == 4, "process info parent_pid must be at 4");
_Static_assert(offsetof(struct rorthox_process_info, console) == 8, "process info console must be at 8");
_Static_assert(offsetof(struct rorthox_process_info, state) == 9, "process info state must be at 9");
_Static_assert(offsetof(struct rorthox_process_info, flags) == 10, "process info flags must be at 10");
_Static_assert(offsetof(struct rorthox_process_info, name) == 12, "process info name must be at 12");

#endif
