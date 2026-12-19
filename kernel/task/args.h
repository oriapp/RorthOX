#ifndef ARGS_H
#define ARGS_H

#include <stddef.h>
#include "process.h"

#ifdef __cplusplus
extern "C"
{
#endif

// Parses a spawn argument block (include/rorthox/process.h): the <length> bytes at <block> must be
// 1 to RORTHOX_ARGUMENT_BLOCK_SIZE bytes of 1 to <max> words, each 1 to
// RORTHOX_COMMAND_ARGUMENT_SIZE - 1 bytes and its NUL, with nothing after the last NUL. Word i
// goes into nodes[i] (zeroed first, then the word and its NUL), linked in order through next, the
// last one's next NULL: the list syscall 7 builds, for process_inject_arguments. Returns the
// number of words, or -EINVARG (bad arguments or block; nodes may then hold part of it).
// Pure: reads only block[0..length), writes only nodes[0..max), no heap, no globals.
int argument_block_parse(const char *block, size_t length, struct command_argument *nodes, int max);

#ifdef __cplusplus
}
#endif

#endif // !ARGS_H
