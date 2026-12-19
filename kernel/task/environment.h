#ifndef ENVIRONMENT_H
#define ENVIRONMENT_H

#include <stddef.h>

#ifdef __cplusplus
extern "C"
{
#endif

// 0 if the <length> bytes at <block> are a valid environment (include/rorthox/environment.h: at most
// RORTHOX_ENVIRONMENT_SIZE bytes of 0 to 32 "NAME=VALUE" entries, each with its NUL, a NAME once,
// nothing after the last NUL), else -EINVARG. Length 0 is the empty environment (block may be NULL).
// Pure: reads only block[0..length), no heap, no globals.
int environment_validate(const char *block, size_t length);

// Writes the first programs' environment, "PATH=<DEFAULT_PATH>" (config.mk) and its NUL, into <out>.
// Returns its length in bytes, or -EINVARG when it doesn't fit <size> (then nothing is written).
int environment_default(char *out, size_t size);

#ifdef __cplusplus
}
#endif

#endif // !ENVIRONMENT_H
