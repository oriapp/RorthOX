#ifndef RORTHOX_RORTHOX_H
#define RORTHOX_RORTHOX_H
#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>
#include "rorthox-config.h"
#include "../../../include/rorthox/file.h"
#include "../../../include/rorthox/time.h"
#include "../../../include/rorthox/irq.h"

// A linked list of arguments
struct command_argument
{
    char argument[RORTHOX_COMMAND_ARGUMENT_SIZE];
    struct command_argument *next;
};

struct process_arguments
{
    int argc;
    char **argv;
};

#include "rorthox-syscalls-user.h"

/* Other user-library functions are implemented in C. */
// Blocks until a byte or special key is available, using no CPU meanwhile (syscall 33); keep the
// result in an int.
int rorthox_getkeyblock(void);
// Counts ASCII-space-separated words, stopping at RORTHOX_MAX_COMMAND_ARGUMENTS + 1.
int rorthox_command_word_count(const char *command);
// The caller owns the returned list; failure returns NULL, never a partial list.
struct command_argument *rorthox_parse_command(const char *command, int max);
void rorthox_free_command(struct command_argument *command);

// Keeps the whole echoed line visible, including after the screen scrolls.
#define RORTHOX_READLINE_ECHO_LIMIT 1023
// Reads at most max-1 bytes, capped at RORTHOX_READLINE_ECHO_LIMIT when echoing. Returns on
// CR or a full buffer, terminated and without a newline, with the cursor at the line's end.
// Left/Right/Home/End move; Delete/Backspace erase; other special keys and LF are ignored.
// No echo means no terminal calls and no extra cap. NULL/max<=0 do nothing; max==1 writes NUL.
// Editing assumes no other program writes to the shared screen during the read.
void rorthox_terminal_readline(char *out, int max, bool output_while_typing);


int rorthox_system_run(const char *command);

#endif // !RORTHOX_RORTHOX_H