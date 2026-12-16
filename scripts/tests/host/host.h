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

// The wait status encoding of Linux.
#define WIFEXITED(s) (((s) & 0x7f) == 0)
#define WEXITSTATUS(s) (((s) >> 8) & 0xff)
#define WIFSIGNALED(s) ((((s) & 0x7f) + 1) >> 1 > 0 && ((s) & 0x7f) != 0x7f && ((s) & 0x7f) != 0)
#define WTERMSIG(s) ((s) & 0x7f)

// Calls syscall_entry_<name>() the way syscall_dispatch() does, with up to six arguments in
// struct syscall_args (isr80h/syscall.h). Every argument is stored as one 32-bit word, the width
// of an i686 register, so -1 arrives as 0xffffffff here too.
#define HOST_ARG(x) ((uintptr_t)(uint32_t)(x))
#define HOST_ARGS_0() 0
#define HOST_ARGS_1(a) HOST_ARG(a)
#define HOST_ARGS_2(a, b) HOST_ARG(a), HOST_ARG(b)
#define HOST_ARGS_3(a, b, c) HOST_ARGS_2(a, b), HOST_ARG(c)
#define HOST_ARGS_4(a, b, c, d) HOST_ARGS_3(a, b, c), HOST_ARG(d)
#define HOST_ARGS_5(a, b, c, d, e) HOST_ARGS_4(a, b, c, d), HOST_ARG(e)
#define HOST_ARGS_6(a, b, c, d, e, f) HOST_ARGS_5(a, b, c, d, e), HOST_ARG(f)
#define HOST_ARGS_PICK(_0, _1, _2, _3, _4, _5, _6, n, ...) HOST_ARGS_##n
#define HOST_ARGS(...) HOST_ARGS_PICK(_, ##__VA_ARGS__, 6, 5, 4, 3, 2, 1, 0)(__VA_ARGS__)
#define HOST_SYSCALL(name, ...) \
    syscall_entry_##name(&(const struct syscall_args){ .arg = { HOST_ARGS(__VA_ARGS__) } })

#endif
