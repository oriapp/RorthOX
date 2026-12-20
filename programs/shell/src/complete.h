#ifndef SHELL_COMPLETE_H
#define SHELL_COMPLETE_H

#include <stdbool.h>

// How many candidates a second Tab lists at most.
#define SHELL_COMPLETE_LIST_MAX 64

// The shell's Tab (a rorthox_completer, rorthox.h). It completes the word that ends at <position>:
// the first word from the builtins and the files in the PATH directories (a trailing ".elf", in
// any case, left off), unless it has a '/'; any other word from the entries of its directory part
// (up to its last '/', else the current directory), directories with a '/' after the name; "."
// and ".." never. Names match the typed part in any case. One candidate: the rest of it and a
// space (none after a '/'). Several: the rest of their longest common prefix (compared in any case,
// spelled like the first found), or nothing. With <list> it prints a newline, then each candidate
// on its own line (at most SHELL_COMPLETE_LIST_MAX, then "..." if there are more) and returns 1,
// when there are two or more; else prints nothing and returns 0.
int shell_complete(const char *line, int position, bool list, char *insert, int size);

#endif
