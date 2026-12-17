#ifndef RORTHOX_STDIO_H
#define RORTHOX_STDIO_H

int putchar(int c);
int printf(const char *format, ...) __attribute__((format(printf, 1, 2)));

#endif // !RORTHOX_STDIO_H