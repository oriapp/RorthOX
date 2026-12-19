#ifndef RORTHOX_PROCESS_H
#define RORTHOX_PROCESS_H

// Starting a program with spawn (docs/processes.md "Starting programs"). The argument block is
// 1 to RORTHOX_ARGUMENT_BLOCK_SIZE bytes holding 1 to MAX_COMMAND_ARGUMENTS (config.mk) words,
// each 1 to COMMAND_ARGUMENT_SIZE - 1 bytes (any byte but NUL) and its NUL, with no bytes after
// the last NUL. Word 0 is the program's name as the user typed it.
#define RORTHOX_ARGUMENT_BLOCK_SIZE 4096

// spawn's flags: the child doesn't take the keyboard of its console.
#define RORTHOX_SPAWN_BACKGROUND 1

// wait's flags: return 0 at once if the child still runs.
#define RORTHOX_WAIT_NOHANG 1

#endif
