# Syscalls

A program calls `int 0x80` with the syscall number in `eax` and arguments 1-6 in `ebx`, `ecx`, `edx`, `esi`, `edi` and `ebp`, in declaration order.
A call that returns leaves the result in `eax`; every other general register comes back as it was.
Unless a row says otherwise, a negative result is an error (see [the error codes](errors.md)).
Calls with the `test` profile exist in debug and test builds; the release build answers them with `-ENOSYS`, like a number outside the table.

| Number | Name | Profile | User function | Signature |
| ---: | --- | --- | --- | --- |
| 0 | `sum` | `all` | `-` | `int (int a, int b)` |
| 1 | `print` | `all` | `print` | `void (const char *message)` |
| 2 | `getkey` | `all` | `rorthox_getkey` | `int (void)` |
| 3 | `putchar` | `all` | `rorthox_putchar` | `void (char c)` |
| 4 | `malloc` | `all` | `rorthox_malloc` | `void * (size_t size)` |
| 5 | `free` | `all` | `rorthox_free` | `void * (void *ptr)` |
| 6 | `process_load_start` | `all` | `rorthox_process_load_start` | `void (const char *filename)` |
| 7 | `invoke_system_command` | `all` | `rorthox_system` | `int (struct command_argument *arguments)` |
| 8 | `get_program_arguments` | `all` | `rorthox_process_get_arguments` | `void (struct process_arguments *arguments)` |
| 9 | `exit` | `all` | `rorthox_exit` | `void (int status)` |
| 10 | `printc` | `all` | `printc` | `void (const char *str, size_t color)` |
| 11 | `terminal_move_cursor` | `all` | `rorthox_terminal_move_cursor` | `int (int delta)` |
| 12 | `sleep` | `all` | `sleep` | `int (int milliseconds)` |
| 13 | `file_open` | `all` | `rorthox_open` | `int (const char *path, int mode)` |
| 14 | `file_read` | `all` | `rorthox_read` | `int (int fd, void *buffer, unsigned int count)` |
| 15 | `file_write` | `all` | `rorthox_write` | `int (int fd, const void *buffer, unsigned int count)` |
| 16 | `file_seek` | `all` | `rorthox_seek` | `int (int fd, int offset, int whence)` |
| 17 | `file_stat` | `all` | `rorthox_stat` | `int (int fd, struct rorthox_file_stat *out)` |
| 18 | `file_close` | `all` | `rorthox_close` | `int (int fd)` |
| 19 | `get_ticks` | `all` | `rorthox_get_ticks` | `uint32_t (void)` |
| 20 | `unlink` | `all` | `rorthox_unlink` | `int (const char *path)` |
| 21 | `rename` | `all` | `rorthox_rename` | `int (const char *oldpath, const char *newpath)` |
| 22 | `mkdir` | `all` | `rorthox_mkdir` | `int (const char *path)` |
| 23 | `rmdir` | `all` | `rorthox_rmdir` | `int (const char *path)` |
| 24 | `readdir` | `all` | `rorthox_readdir` | `int (const char *path, uint32_t cursor, struct rorthox_dirent *out)` |
| 25 | `open_long` | `all` | `rorthox_open_long` | `int (const char *path, int mode)` |
| 26 | `debug_write` | `test` | `rorthox_debug_write` | `int (const char *line)` |
| 27 | `debug_exit` | `test` | `rorthox_debug_exit` | `int (int code)` |
| 28 | `klog_read` | `all` | `rorthox_klog_read` | `int (uint32_t *cursor, char *buf, unsigned int len)` |

## Details

### 0 sum

returns the sum of two integers

### 1 print

prints a string (copied through a 1 KiB kernel buffer)

### 2 getkey

next key from the process's keyboard queue: a byte (1-255) or a special key code (0x100-0x109), 0 if none; keep the result in an int. rorthox_getkeyblock waits until one is available

### 3 putchar

prints one character

### 4 malloc

allocates zeroed kernel heap memory and maps it into the process; charges the size rounded up to 4 KiB against its 8 MiB budget, returning NULL on refusal

### 5 free

frees an allocation of the process; returns NULL

### 6 process_load_start

finds the program using [PROGRAM_SEARCH_PATHS](../README.md), loads it and switches to it; a name cut by the 108-byte path returns -EINVARG, other failures return 0. On success the caller resumes with the value 6 (the function is void)

### 7 invoke_system_command

runs a command from a list of at most 32 arguments including the program name; the first word uses [PROGRAM_SEARCH_PATHS](../README.md). On success the caller resumes and the call returns 7; on failure a negative error

### 8 get_program_arguments

writes `argc`/`argv` into a writable struct the process owns

### 9 exit

ends the process with `status`, which the kernel records in the process and writes to the kernel log (no call reads it back); debug and test builds also log `# exit <status> <path>` before `# end <path>`

### 10 printc

prints a string in one of the 16 VGA colours

### 11 terminal_move_cursor

moves the shared screen cursor by `delta` cells (negative = back, across rows) without changing text; returns 0 on success; a move off the 80x25 page returns an error and changes nothing, it never scrolls

### 12 sleep

blocks only this program for at least the requested milliseconds (rounded up to 100 Hz ticks, plus 2); other programs run and keys queue meanwhile. May wake later; 0 returns 0 at once, a negative value returns -EINVARG (-2) without sleeping

### 13 file_open

opens an absolute 0:/ short (8.3) path and returns a handle (1-16); READ opens existing files, WRITE truncates or creates, APPEND creates or writes at EOF

### 14 file_read

reads up to `count` bytes, at most 4096 per call; returns the number read (possibly short), 0 at end of file; loop to finish larger requests

### 15 file_write

writes up to `count` bytes, at most 4096 per call; returns the number written (possibly short); loop to finish larger requests

### 16 file_seek

moves the position (RORTHOX_SEEK_SET/CUR/END, signed offset) within 0..filesize and returns the new position

### 17 file_stat

writes the file's size and flags (bit 0: read-only) into a `struct rorthox_file_stat`

### 18 file_close

closes a handle

### 19 get_ticks

returns delivered timer ticks since boot (nominally 100 Hz) as a uint32_t, wrapping modulo 2^32; every value is valid, including high-bit values. Use unsigned subtraction for elapsed ticks

### 20 unlink

removes a file (not a directory) by its short or ASCII long name and frees its clusters; refuses open files; returns 0

### 21 rename

renames or moves a file or directory to the complete new name `newpath` (never onto an existing name); returns 0. Not atomic: see [Writing files](../README.md#writing-files)

### 22 mkdir

creates one empty directory with a short or ASCII long name in an existing directory (no missing parents); returns 0

### 23 rmdir

removes an empty directory (only . and .. remain, never the root) by its short or ASCII long name and frees its clusters; returns 0

### 24 readdir

start at cursor 0; returns the next raw-slot cursor, 0 at end, or a negative error; writes one directory entry on success. Errors and EOF leave out unchanged; restart at 0 after changing the directory

### 25 open_long

opens an absolute 0:/ ASCII long name (path up to 259 characters), returning a normal handle (1-16); creation may grow a subdirectory. Modes are the same as file_open

### 26 debug_write

writes one line of at most 255 printable ASCII characters without a newline to the debug log (port 0xE9); the kernel adds the newline. Returns 0, or a negative error and writes nothing (bad pointer, too long, other bytes, or a line the test harness could take for a kernel line: after leading spaces, `#` and a kernel line's word (`end`, `fault`, `exit`, `debug-exit`, `profile`) as the first two words, `Bail out!` in any case, or a kernel log level letter (`E`, `W`, `I`, `D`) followed by a word starting with `[`). The kernel's panic line starts with ESC, so no program can write one

### 27 debug_exit

logs `# debug-exit <code> <path>`, then ends QEMU through its isa-debug-exit device with status `(code << 1) | 1`; code is 0-127, else -EINVARG. Returns -EIO without the device (`qemu.sh` does not add it; tests do)

### 28 klog_read

copies whole kernel log lines, starting at `*cursor` (a byte count since boot; 0 at first, until 4 GiB of log text have been written, and a cursor whose lines were dropped or that never was valid starts at the oldest kept line), into `buf` with a NUL after them, at most 256 bytes or `len` including the NUL; moves `*cursor` past them. Returns the bytes copied without the NUL, 0 at the end of the log; a line longer than the buffer is cut and its cursor moves past the whole line. Returns -EINVARG and writes nothing for an unreadable or unwritable cursor, an unwritable buffer or `len` below 2. Any program can read the whole log
