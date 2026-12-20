/*
 * The few C library calls the host checks need, declared by hand: the checks include kernel
 * headers (fs/file.h, string/string.h) whose names clash with <stdio.h>, <stdlib.h> and
 * <unistd.h> (SEEK_SET, atoi, ...). Linux x86-64 only.
 */
#ifndef HOST_HOST_H
#define HOST_HOST_H

typedef int pid_t;

int printf(const char *format, ...);
int fflush(void *stream);
void perror(const char *s);
void exit(int status) __attribute__((noreturn));
void _exit(int status) __attribute__((noreturn));
pid_t fork(void);
pid_t waitpid(pid_t pid, int *status, int options);
unsigned alarm(unsigned seconds);
int open(const char *path, int flags, ...);
long read(int fd, void *buf, unsigned long count);
long pread(int fd, void *buf, unsigned long count, long offset);
int close(int fd);

#define O_RDONLY 0

// Room for a shipped program read from the image: the program load window (RORTHOX_PROGRAM_VIRTUAL_ADDRESS
// to _LIMIT from config.h, which the including check has to include before using this).
#define PROGRAM_FILE_ROOM (RORTHOX_PROGRAM_VIRTUAL_ADDRESS_LIMIT - RORTHOX_PROGRAM_VIRTUAL_ADDRESS)

// The wait status encoding of Linux.
#define WIFEXITED(s) (((s) & 0x7f) == 0)
#define WEXITSTATUS(s) (((s) >> 8) & 0xff)
#define WIFSIGNALED(s) ((((s) & 0x7f) + 1) >> 1 > 0 && ((s) & 0x7f) != 0x7f && ((s) & 0x7f) != 0)
#define WTERMSIG(s) ((s) & 0x7f)

// Calls syscall_entry_<name>() the way syscall_dispatch() does, with up to six arguments in
// struct syscall_args (isr80h/syscall.h). Each argument goes into the words its row gives it
// (SYSCALL_ARG_WORD_/SYSCALL_ARG_BYTES_<name>_<i>), every word stored as 32 bits, the width of an
// i686 register, so -1 arrives as 0xffffffff here too and a 64-bit value as its low word, then its
// high word. Missing arguments are 0. The (uint32_t) store and the shift by a whole word assume
// 4-byte words.
#define HOST_PUT(a, name, i, x) \
    do \
    { \
        _Static_assert(SYSCALL_WORD_BYTES == 4, "host.h: HOST_PUT knows 4-byte words only"); \
        uint64_t host_value_ = (uint64_t)(x); \
        for (int host_word_ = 0; host_word_ < SYSCALL_ARG_BYTES_##name##_##i / SYSCALL_WORD_BYTES; host_word_++) \
        { \
            (a).arg[SYSCALL_ARG_WORD_##name##_##i + host_word_] = (uint32_t)host_value_; \
            host_value_ >>= 8 * SYSCALL_WORD_BYTES; \
        } \
    } while (0);
#define HOST_PUTS_0(a, name)
#define HOST_PUTS_1(a, name, x0) HOST_PUT(a, name, 0, x0)
#define HOST_PUTS_2(a, name, x0, x1) HOST_PUTS_1(a, name, x0) HOST_PUT(a, name, 1, x1)
#define HOST_PUTS_3(a, name, x0, x1, x2) HOST_PUTS_2(a, name, x0, x1) HOST_PUT(a, name, 2, x2)
#define HOST_PUTS_4(a, name, x0, x1, x2, x3) HOST_PUTS_3(a, name, x0, x1, x2) HOST_PUT(a, name, 3, x3)
#define HOST_PUTS_5(a, name, x0, x1, x2, x3, x4) HOST_PUTS_4(a, name, x0, x1, x2, x3) HOST_PUT(a, name, 4, x4)
#define HOST_PUTS_6(a, name, x0, x1, x2, x3, x4, x5) \
    HOST_PUTS_5(a, name, x0, x1, x2, x3, x4) HOST_PUT(a, name, 5, x5)
#define HOST_PUTS_PICK(_0, _1, _2, _3, _4, _5, _6, n, ...) HOST_PUTS_##n
#define HOST_SYSCALL(name, ...) \
    ({ \
        struct syscall_args host_args_ = { 0 }; \
        HOST_PUTS_PICK(_, ##__VA_ARGS__, 6, 5, 4, 3, 2, 1, 0)(host_args_, name, ##__VA_ARGS__) \
        syscall_entry_##name(&host_args_); \
    })

#endif
