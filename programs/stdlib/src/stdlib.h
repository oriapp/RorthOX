#ifndef STDLIB_H
#define STDLIB_H
#include <stddef.h>

char *itoa(int i);
void *malloc(size_t size);
void free(void *ptr);

// The program's environment (programs/stdlib/src/environment.c): its own copy of the block the
// kernel gave it at start. getenv returns the value of NAME or NULL; the pointer stays good until
// the next setenv or unsetenv. setenv adds NAME=VALUE or replaces NAME's value: 0, -EINVARG for a
// name that isn't [A-Za-z_][A-Za-z0-9_]* of 1-31 characters or a value that isn't 0-1023 printable
// ASCII characters, -ENOMEM when the environment would get more than 32 entries or 1024 bytes
// (ENVIRONMENT_SIZE); then nothing changes. unsetenv removes NAME: 0 (also when it isn't there),
// -EINVARG for a bad name. Programs the process starts with syscall 6 or 7 get the kernel's copy, not this one.
char *getenv(const char *name);
int setenv(const char *name, const char *value);
int unsetenv(const char *name);

#endif // !STDLIB_H