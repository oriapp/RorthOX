#ifndef LS_FORMAT_H
#define LS_FORMAT_H

#include <stdint.h>

// FAT attribute bits as readdir (syscall 24) reports them
#define LS_ATTRIBUTE_READ_ONLY 0x01
#define LS_ATTRIBUTE_DIRECTORY 0x10

// printc colours (VGA palette); LS_COLOUR_DEFAULT means plain print
#define LS_COLOUR_DEFAULT -1
#define LS_COLOUR_DIRECTORY 9 // light blue
#define LS_COLOUR_PROGRAM 10  // light green
#define LS_COLOUR_READ_ONLY 7 // light grey

// Writes the line ls prints for one entry to <out> (<size> bytes with the NUL): the name, a '/'
// after a directory's, and a newline. *colour gets its colour: a directory LS_COLOUR_DIRECTORY,
// else a name ending in ".elf" (any case) LS_COLOUR_PROGRAM, else a read-only file
// LS_COLOUR_READ_ONLY, else LS_COLOUR_DEFAULT. Returns the line's length; 0 for "." and ".."
// (hidden); -EINVARG for a NULL argument or an empty name; -ERANGE when the line and its NUL
// don't fit. Out and *colour are left alone unless the result is positive.
// Uses no library code, so a host check can compile it as it is.
int ls_format_entry(const char *name, uint32_t attributes, char *out, unsigned int size, int *colour);

#endif
