#ifndef RORTHOX_RORTHOX_H
#define RORTHOX_RORTHOX_H
#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>
#include "rorthox-config.h"
#include "../../../include/rorthox/file.h"
#include "../../../include/rorthox/time.h"
#include "../../../include/rorthox/irq.h"
#include "../../../include/rorthox/process.h"
#include "../../../include/rorthox/console.h"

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
// Ctrl+C as a key: what a console's shell gets for it (other programs are ended by it).
#define RORTHOX_READLINE_CTRL_C 3
// Reads at most max-1 bytes, capped at RORTHOX_READLINE_ECHO_LIMIT when echoing. Returns on
// CR or a full buffer, terminated and without a newline, with the cursor at the line's end.
// Ctrl+C (byte 3) drops the line: it returns an empty line, after ^C at the line's end when echoing.
// Left/Right/Home/End move; Delete/Backspace erase; other special keys, LF and the other bytes
// below 0x20 except Tab are ignored.
// No echo means no terminal calls and no extra cap. NULL/max<=0 do nothing; max==1 writes NUL.
// Editing assumes no other program writes to the shared screen during the read.
void rorthox_terminal_readline(char *out, int max, bool output_while_typing);

#define RORTHOX_HISTORY_ENTRIES 16
#define RORTHOX_HISTORY_LINE_SIZE 1024
// Submitted lines, kept in the caller's memory; all zeroes is an empty history.
struct rorthox_history
{
    char entries[RORTHOX_HISTORY_ENTRIES][RORTHOX_HISTORY_LINE_SIZE];
    // The slot the next line goes to, and how many slots hold a line.
    int head;
    int count;
};
// Stores a non-empty line (cut to RORTHOX_HISTORY_LINE_SIZE - 1 bytes) unless it equals the
// newest entry; the oldest entry goes when all slots are taken. NULL arguments do nothing.
void rorthox_history_add(struct rorthox_history *history, const char *line);
// A Tab handler for readline. <line> is the line so far (terminated), <position> the cursor in it.
// With <list> false it writes the text to put in at the cursor and its NUL to <insert> (<size>
// bytes) and returns the text's length, 0 for nothing. With <list> true (echo on, a Tab right after
// one that added nothing) it may print its candidates, starting with a newline and ending at the
// start of a line; it returns 1 if it printed, else 0, and <insert> is NULL.
typedef int (*rorthox_completer)(const char *line, int position, bool list, char *insert, int size);

// Options of rorthox_terminal_readline_history; a NULL field is left out.
struct rorthox_readline
{
    struct rorthox_history *history;
    // Called on Tab; without one, Tab is a typed character.
    rorthox_completer complete;
    // Printed again with the line after the completer printed its candidates.
    const char *prompt;
};

// rorthox_terminal_readline with options. History: Up shows the previous entry (it stays at the
// oldest), Down the next one, and Down past the newest brings back the line typed before the first
// Up. A shown entry is edited like a typed line and is cut to the line's limit. With a history the
// line is also capped at RORTHOX_HISTORY_LINE_SIZE - 1 bytes, echo or not. A recalled line that
// fills the buffer ignores text and waits for Enter; once edited, the read returns as soon as a
// typed character fills it again. Edits to a recalled line are lost when Up or Down moves to
// another entry. Completer: Tab puts its text in at the cursor if all of it fits (a full line
// waits for Enter, like a recalled one); with echo, a Tab right after one that added nothing lets
// it list its candidates, then the prompt and the line are shown again with the cursor where it was.
// NULL options is plain rorthox_terminal_readline.
void rorthox_terminal_readline_history(char *out, int max, bool output_while_typing,
                                       const struct rorthox_readline *options);

int rorthox_system_run(const char *command);

// Scrolls the whole page blank with RORTHOX_CONSOLE_ROWS newlines and puts the cursor at the top
// left. Returns 0, or the error of the cursor move (syscall 11).
int rorthox_clear_screen(void);

// Builds spawn's argument block (include/rorthox/process.h) from the NULL-terminated <words> in
// <out>: returns its length in bytes, or -EINVARG for no word, more than
// RORTHOX_MAX_COMMAND_ARGUMENTS words, an empty word, one of RORTHOX_COMMAND_ARGUMENT_SIZE bytes
// or more, or a block longer than <size> (or RORTHOX_ARGUMENT_BLOCK_SIZE); <out> is then undefined.
int rorthox_argument_block(const char *const *words, char *out, unsigned int size);
// Starts <name> with spawn and the program's environment (docs/processes.md "Starting programs").
// A name with '/' or ':' is spawned as it is. Otherwise each ';'-separated entry of PATH is tried
// in order (empty entries are skipped) as entry + '/' (unless it ends in one) + name and, for a
// name without '.', name + ".elf" right after it. Only -ENOENT moves on; a joined path that spawn
// refuses (108 bytes or more once resolved) is -EINVARG and stops the search. Returns the child's
// pid, -ENOENT when no try found a file (no PATH: no tries), else the error of the try that
// stopped the search.
int rorthox_find_and_spawn(const char *name, const void *argv, unsigned int argv_len, unsigned int flags);
// Starts the NULL-terminated <words> as a command: words[0] through rorthox_find_and_spawn, all of
// them as its arguments, with RORTHOX_SPAWN_BACKGROUND when <background>. Returns 0 and the
// child's pid in *pid, or an error and leaves *pid alone.
int rorthox_spawn_line(const char *const *words, bool background, int *pid);

// The program's environment as one block for a program it starts: *length (when not NULL) gets its
// length in bytes, NAME=VALUE entries each with its NUL (stdlib.h: getenv, setenv, unsetenv).
const char *rorthox_environment(unsigned int *length);
// 0 if block[0..length) is a valid environment (docs/processes.md "Environment"), else -EINVARG.
int rorthox_environment_check(const char *block, unsigned int length);
// The start code reads the kernel's block for the process once, before main.
void rorthox_environment_load(void);

#endif // !RORTHOX_RORTHOX_H