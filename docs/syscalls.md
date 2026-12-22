# Syscalls

A program calls `int 0x80` with the syscall number in `eax` and argument words 1-6 in `ebx`, `ecx`, `edx`, `esi`, `edi` and `ebp`, in declaration order.
Every argument is one 32-bit word, except `int64_t` and `uint64_t`, which take two: the low half, then the high half (the order of Linux i386). The user function takes them from the stack in the same order, so a call has at most six words, and three 64-bit arguments leave no room for another. On x86-64 a word will be 64 bits and such an argument one register.
A call that returns leaves the result in `eax`; every other general register comes back as it was.
Unless a row says otherwise, a negative result is an error (see [the error codes](errors.md)).
A pointer argument the process doesn't own, or can't write where the call writes, for the bytes the call would touch (NULL included) gives -EFAULT, and an `_In_z_` string longer than its limit gives -EINVARG, unless the row says otherwise.
A call with the profile `all` exists in every build. Any other profile names a Kconfig option: the call exists only in builds that turn it on (`TEST_HOOKS`: the debug and test builds). A build without the call, and every build for a retired row (`none`), answers it with `-ENOSYS`, like a number outside the table.

The annotations in front of an argument say what the kernel does with it. The names are the ones FreeBSD uses in `syscalls.master`, from Microsoft's SAL 2.0; `_In_z_(N)` and `_Addr_` are RorthOX's own. Every pointer has exactly one of these:

- `_In_z_(N)`: a NUL-terminated string the kernel reads; one that needs more than N bytes with its NUL is refused.
- `_In_reads_or_z_(N)`: a string the kernel reads up to its NUL or N bytes, whichever comes first; a longer one is cut there.
- `_In_reads_bytes_(n)`, `_Out_writes_bytes_(n)`: a buffer of `n` bytes the kernel reads or writes, `n` being another, unsigned, argument.
- `_Out_writes_z_(n)`: the same for a buffer the kernel writes, and what it writes ends with a NUL.
- `_In_`, `_Out_`, `_Inout_`: one object the kernel reads, writes, or both.
- `_Addr_`: an address the kernel checks but never reads or writes through (FreeBSD and SAL would write `_In_opt_` for `free`'s argument).

A scalar argument may have `_In_range_(lo, hi)` (SAL): the values the call accepts, both ends included; it refuses any other.
A length or a string limit is an upper bound on what the kernel touches, and a handler may clamp it: `klog_read` reads and writes at most 256 bytes of `buf`, whatever `len` says. `process_load_start` reads up to 107 bytes of `filename` before it refuses a name longer than 104 characters, and looks for a name without `/` or `:` that is longer than 100 characters only in `0:/` (with `0:/bin/` it no longer fits the 108-byte path).
`include/rorthox/abi.lock` locks the number, name, result and argument types of each call, not its annotations or profile: a new limit or range on a published call passes the lock check, so narrowing one is a change in behaviour that only review catches.
The annotations describe each call for the tools that read the table; the build also writes them to `rorthox-syscall-types.h`. The handlers stay the authority: each checks its arguments itself, and the string limits are checked against the handlers' buffers at compile time.
A category groups calls for the per-program promise mask. `-` is reserved for exit and pledge: those calls always remain available. Category bit numbers are locked in `include/rorthox/abi.lock`; changing a call's category is a behaviour change and requires review.

| Number | Name | Profile | Category | User function | Signature |
| ---: | --- | --- | --- | --- | --- |
| 0 | `sum` | `all` | `stdio` | `-` | `int (int a, int b)` |
| 1 | `print` | `all` | `stdio` | `print` | `void (_In_reads_or_z_(1023) const char *message)` |
| 2 | `getkey` | `all` | `stdio` | `rorthox_getkey` | `int (void)` |
| 3 | `putchar` | `all` | `stdio` | `rorthox_putchar` | `void (char c)` |
| 4 | `malloc` | `all` | `stdio` | `rorthox_malloc` | `void * (size_t size)` |
| 5 | `free` | `all` | `stdio` | `rorthox_free` | `void * (_Addr_ void *ptr)` |
| 6 | `process_load_start` | `all` | `proc` | `rorthox_process_load_start` | `void (_In_z_(105) const char *filename)` |
| 7 | `invoke_system_command` | `all` | `proc` | `rorthox_system` | `int (_In_ struct command_argument *arguments)` |
| 8 | `get_program_arguments` | `all` | `stdio` | `rorthox_process_get_arguments` | `void (_Out_ struct process_arguments *arguments)` |
| 9 | `exit` | `all` | `-` | `rorthox_exit` | `void (int status)` |
| 10 | `printc` | `all` | `stdio` | `printc` | `void (_In_reads_or_z_(1023) const char *str, _In_range_(0, 15) size_t color)` |
| 11 | `terminal_move_cursor` | `all` | `tty` | `rorthox_terminal_move_cursor` | `int (int delta)` |
| 12 | `sleep` | `all` | `stdio` | `sleep` | `int (_In_range_(0, INT32_MAX) int milliseconds)` |
| 13 | `file_open` | `all` | `rpath` | `rorthox_open` | `int (_In_z_(108) const char *path, _In_range_(0, 2) int mode)` |
| 14 | `file_read` | `all` | `stdio` | `rorthox_read` | `int (int fd, _Out_writes_bytes_(count) void *buffer, _In_range_(0, INT32_MAX) unsigned int count)` |
| 15 | `file_write` | `all` | `stdio` | `rorthox_write` | `int (int fd, _In_reads_bytes_(count) const void *buffer, _In_range_(0, INT32_MAX) unsigned int count)` |
| 16 | `file_seek` | `all` | `stdio` | `rorthox_seek` | `int (int fd, int offset, _In_range_(0, 2) int whence)` |
| 17 | `file_stat` | `all` | `stdio` | `rorthox_stat` | `int (int fd, _Out_ struct rorthox_file_stat *out)` |
| 18 | `file_close` | `all` | `stdio` | `rorthox_close` | `int (int fd)` |
| 19 | `get_ticks` | `all` | `stdio` | `rorthox_get_ticks` | `uint32_t (void)` |
| 20 | `unlink` | `all` | `cpath` | `rorthox_unlink` | `int (_In_z_(260) const char *path)` |
| 21 | `rename` | `all` | `cpath` | `rorthox_rename` | `int (_In_z_(260) const char *oldpath, _In_z_(260) const char *newpath)` |
| 22 | `mkdir` | `all` | `cpath` | `rorthox_mkdir` | `int (_In_z_(260) const char *path)` |
| 23 | `rmdir` | `all` | `cpath` | `rorthox_rmdir` | `int (_In_z_(260) const char *path)` |
| 24 | `readdir` | `all` | `rpath` | `rorthox_readdir` | `int (_In_z_(260) const char *path, uint32_t cursor, _Out_ struct rorthox_dirent *out)` |
| 25 | `open_long` | `all` | `rpath` | `rorthox_open_long` | `int (_In_z_(260) const char *path, _In_range_(0, 2) int mode)` |
| 26 | `debug_write` | `TEST_HOOKS` | `debug` | `rorthox_debug_write` | `int (_In_z_(256) const char *line)` |
| 27 | `debug_exit` | `TEST_HOOKS` | `debug` | `rorthox_debug_exit` | `int (_In_range_(0, 127) int code)` |
| 28 | `klog_read` | `all` | `klog` | `rorthox_klog_read` | `int (_Inout_ uint32_t *cursor, _Out_writes_z_(len) char *buf, _In_range_(2, UINT32_MAX) unsigned int len)` |
| 29 | `trace` | `SYSCALL_TRACE` | `debug` | `rorthox_trace` | `int (_In_z_(32) const char *program)` |
| 30 | `pledge` | `all` | `-` | `rorthox_pledge` | `int (uint32_t promises)` |
| 31 | `debug_fault` | `TEST_HOOKS` | `debug` | `rorthox_debug_fault` | `int (_In_range_(1, 1) int kind)` |
| 32 | `get_time` | `all` | `stdio` | `rorthox_get_time` | `int (_Out_ struct rorthox_time *time)` |
| 33 | `getkey_wait` | `all` | `stdio` | `rorthox_getkey_wait` | `int (void)` |
| 34 | `irq_counts` | `all` | `klog` | `rorthox_irq_counts` | `int (_Out_writes_bytes_(size) void *counts, unsigned int size)` |
| 35 | `chdir` | `all` | `rpath` | `rorthox_chdir` | `int (_In_z_(260) const char *path)` |
| 36 | `getcwd` | `all` | `rpath` | `rorthox_getcwd` | `int (_Out_writes_z_(size) char *buf, unsigned int size)` |
| 37 | `get_environment` | `all` | `stdio` | `rorthox_get_environment` | `int (_Out_writes_bytes_(size) void *buf, unsigned int size)` |
| 38 | `getpid` | `all` | `stdio` | `rorthox_getpid` | `int (void)` |
| 39 | `spawn` | `all` | `proc` | `rorthox_spawn` | `int (_In_z_(260) const char *path, _In_reads_bytes_(argv_len) const void *argv, unsigned int argv_len, _In_reads_bytes_(env_len) const void *env, unsigned int env_len, unsigned int flags)` |
| 40 | `wait` | `all` | `proc` | `rorthox_wait` | `int (int pid, _Out_ int *status, unsigned int flags)` |
| 41 | `process_list` | `all` | `proc` | `rorthox_process_list` | `int (_Out_writes_bytes_(size) void *out, unsigned int size)` |
| 42 | `kill` | `all` | `proc` | `rorthox_kill` | `int (int pid)` |

## Details

### 0 sum

returns the sum of two integers

### 1 print

prints a string (copied through a 1 KiB kernel buffer); a `message` the process can't read returns -EFAULT (was -EINVARG)

### 2 getkey

next key from the process's keyboard queue: a byte (1-255) or a special key code (0x100-0x109), 0 if none; keep the result in an int. rorthox_getkeyblock waits until one is available

### 3 putchar

prints one character

### 4 malloc

allocates zeroed kernel heap memory and maps it into the process; charges the size rounded up to 4 KiB against its 8 MiB budget, returning NULL on refusal

### 5 free

frees an allocation of the process; returns NULL

### 6 process_load_start

finds the program using [PROGRAM_SEARCH_PATHS](processes.md#program-lookup), loads it and switches to it; the new program gets the console's keyboard only if the caller has it and has no kill pending (else it starts in the background); a name cut by the 108-byte path returns -EINVARG, other failures return 0. On success the caller resumes with the value 6 (the function is void)

### 7 invoke_system_command

runs a command from a list of at most 32 arguments including the program name; the first word uses [PROGRAM_SEARCH_PATHS](processes.md#program-lookup). `arguments` is the first node: the kernel follows the `next` pointers itself, so `_In_` describes one node of the list. The new program gets the console's keyboard only if the caller has it and has no kill pending (else it starts in the background). On success the caller resumes and the call returns 7; on failure a negative error: -EFAULT for a NULL list or a node the process can't read (was -EINVARG), -EISDIR for a program name that names a directory (was -EINVARG), -EINFORMAT for an ELF file of another class or machine (was -EINVARG)

### 8 get_program_arguments

writes `argc`/`argv` into a writable struct the process owns; a struct the process can't write returns -EFAULT (was -EINVARG) and nothing is written

### 9 exit

ends the process with `status`, which the kernel writes to the kernel log and keeps for the parent's wait (40) if the parent started it with spawn; debug and test builds also log `# exit <status> <path>` before `# end <path>`

### 10 printc

prints a string in one of the 16 VGA colours; a colour above 15 returns -EINVARG, a `str` the process can't read -EFAULT (was -EINVARG)

### 11 terminal_move_cursor

moves the shared screen cursor by `delta` cells (negative = back, across rows) without changing text; returns 0 on success; a move off the 80x25 page returns an error and changes nothing, it never scrolls

### 12 sleep

blocks only this program for at least the requested milliseconds (rounded up to 100 Hz ticks, plus 2); other programs run and keys queue meanwhile. May wake later; 0 returns 0 at once, a negative value returns -EINVARG (-2) without sleeping

### 13 file_open

opens a short (8.3) path and returns a handle (1-16); READ opens existing files, WRITE truncates or creates, APPEND creates or writes at EOF. The path is absolute (`0:/A/B.TXT`), starts at the root (`/A`) or is relative to the current directory, with `.` and `..` resolved as for chdir; it has at most 107 characters before and after. -EFAULT for a `path` the process can't read (was -EINVARG); -ENOTDIR for a file used as a directory in the path (was -EIO) or a file with a trailing `/`; a trailing `/` never creates a file (-ENOENT); -EISDIR for a directory or the root `0:/` in any mode (was -EINVARG); -ERDONLY for a new file in a read-only directory (was created)

### 14 file_read

reads up to `count` bytes, at most 4096 per call; returns the number read (possibly short), 0 at end of file; loop to finish larger requests. -EFAULT for a `buffer` the process can't write (was -EINVARG)

### 15 file_write

writes up to `count` bytes, at most 4096 per call; returns the number written (possibly short); loop to finish larger requests. -EFAULT for a `buffer` the process can't read (was -EINVARG)

### 16 file_seek

moves the position (RORTHOX_SEEK_SET/CUR/END, signed offset) within 0..filesize and returns the new position

### 17 file_stat

writes the file's size and flags (bit 0: read-only) into a `struct rorthox_file_stat`; -EFAULT for an `out` the process can't write (was -EINVARG)

### 18 file_close

closes a handle

### 19 get_ticks

returns delivered timer ticks since boot (nominally 100 Hz) as a uint32_t, wrapping modulo 2^32; every value is valid, including high-bit values. Use unsigned subtraction for elapsed ticks

### 20 unlink

removes a file (not a directory) by its short or ASCII long name and frees its clusters; refuses open files; returns 0. `path` is resolved like chdir's; -EFAULT for a `path` the process can't read (was -EINVARG); -ENOTDIR for a file used as a directory in it (was -EIO) or a file with a trailing `/`; -EISDIR for a directory or the root (was -EINVARG)

### 21 rename

renames or moves a file or directory to the complete new name `newpath` (never onto an existing name); returns 0. Both paths are resolved like chdir's; a trailing `/` on either needs the old name to be a directory. -EFAULT for a path the process can't read (was -EINVARG); -ENOTDIR for a file used as a directory in either path (was -EIO), or a file with a trailing `/` on either side; -EEXIST when `newpath` already names another file or directory, or its 8.3 form is taken (the volume label, another name's alias; was -EISTKN). Not atomic: see [Writing files](filesystem.md#writing-files)

### 22 mkdir

creates one empty directory with a short or ASCII long name in an existing directory (no missing parents); returns 0. `path` is resolved like chdir's and may end in `/`; -EFAULT for a `path` the process can't read (was -EINVARG); -ENOTDIR for a file used as a directory in it (was -EIO) or a file with a trailing `/`; -EEXIST when the name already exists, also the root (was -EISTKN, the root -EINVARG), or its 8.3 form is taken (the volume label, another name's alias; was -EISTKN)

### 23 rmdir

removes an empty directory (only . and .. remain, never the root) by its short or ASCII long name and frees its clusters; returns 0. `path` is resolved like chdir's and may end in `/`; -EFAULT for a `path` the process can't read (was -EINVARG); -ENOTDIR for a file (was -EINVARG), a file used as a directory in it (was -EIO) or a file with a trailing `/`; -ENOTEMPTY for a directory that still has entries (was -EISTKN)

### 24 readdir

start at cursor 0; returns the next raw-slot cursor, 0 at end, or a negative error; writes one directory entry on success. Errors and EOF leave out unchanged; restart at 0 after changing the directory. `path` is resolved like chdir's and may end in `/`; -EFAULT for a `path` the process can't read or an `out` it can't write (was -EINVARG); -ENOTDIR for a file (was -EINVARG), a file used as a directory in it (was -EIO) or a file with a trailing `/`

### 25 open_long

opens an ASCII long name (path up to 259 characters before and after it is resolved like chdir's), returning a normal handle (1-16); creation may grow a subdirectory. Modes are the same as file_open. -EFAULT for a `path` the process can't read (was -EINVARG); -ENOTDIR for a file used as a directory in the path (was -EIO) or a file with a trailing `/`; a trailing `/` never creates a file (-ENOENT); -EISDIR for a directory or the root `0:/` in any mode (was -EINVARG); -EEXIST when WRITE or APPEND would create a name whose 8.3 form is taken (the volume label, another name's alias; was -EISTKN)

### 26 debug_write

writes one line of at most 255 printable ASCII characters without a newline to the debug log (port 0xE9); the kernel adds the newline. Returns 0, or a negative error and writes nothing (-EFAULT for a `line` the process can't read, was -EINVARG; otherwise too long, other bytes, or a line the test harness could take for a kernel line: after leading spaces, `#` and a kernel line's word (`end`, `fault`, `exit`, `debug-exit`, `profile`, `pledge`) as the first two words, `Bail out!` in any case, or a kernel log level letter (`E`, `W`, `I`, `D`) followed by a word starting with `[`). The kernel's panic line starts with ESC, so no program can write one

### 27 debug_exit

logs `# debug-exit <code> <path>`, then ends QEMU through its isa-debug-exit device with status `(code << 1) | 1`; code is 0-127, else -EINVARG. Returns -EIO without the device (`qemu.sh` does not add it; tests do)

### 28 klog_read

copies whole kernel log lines, starting at `*cursor` (a byte count since boot; 0 at first, until 4 GiB of log text have been written, and a cursor whose lines were dropped or that never was valid starts at the oldest kept line), into `buf` with a NUL after them, at most 256 bytes or `len` including the NUL; moves `*cursor` past them. Returns the bytes copied without the NUL, 0 at the end of the log; a line longer than the buffer is cut and its cursor moves past the whole line. Returns -EFAULT (was -EINVARG) for a cursor the process can't read and write or a buffer it can't write, -EINVARG for a `len` below 2, and then writes nothing. Any program can read the whole log

### 29 trace

from now on traces the programs this process starts, directly or through the programs they start, whose file name (the part after the last `/`, in any case) is `program`; `""` stops it. Their syscalls go to the kernel log with decoded arguments and results, where any program can read them. Returns 0; -EFAULT for a name the process can't read (was -EINVARG), -EINVARG for one longer than 31 characters

### 30 pledge

narrows the categories of calls this process may make to `promises` (RORTHOX_PLEDGE_* bits, the Category column); the programs it starts get its set when they load. Returns 0; -EINVARG for a bit that names no category and -EPERM for a category the process no longer has, and then nothing changes. A later call outside the set ends the process with status -EPERM; an open for WRITE or APPEND (13, 25) also needs wpath and cpath. exit and pledge always work

### 31 debug_fault

makes the kernel fault on purpose, to test how it reports one. Kind 1 overwrites a canary in a kernel stack frame, so the stack protector panics the kernel and the call never returns (-EIO if the frame isn't laid out as expected, then nothing was written); any other value returns -EINVARG

### 32 get_time

writes the date and time of the CMOS clock into a `struct rorthox_time` (year 2000-2099, month 1-12, day 1-31, hour 0-23, minute and second 0-59; the clock's own time, no time zone). Returns 0; -EFAULT for a buffer the process can't write (was -EINVARG), -EIO when the clock can't be read (it lost power, an update never ends or two reads never agree, or it holds an invalid value), and then nothing is written

### 33 getkey_wait

next key from the process's keyboard queue, like getkey, but waits for one instead of returning 0, using no CPU meanwhile. A program that doesn't have the keyboard (a program started later has it) waits until it has it again and a key comes. Never returns 0 and has no errors

### 34 irq_counts

writes how many interrupts each line of the two PICs has had since boot into `counts`: one uint32_t per line, IRQ 0 first, each wrapping modulo 2^32. Writes min(size / 4, 16) whole counters (`RORTHOX_IRQ_LINES` in `include/rorthox/irq.h`), never more than 64 bytes whatever `size` says, all from one instant. Returns 16, the number of counters there are; -EINVARG for a `size` below 4 (no query with size 0), -EFAULT for a buffer the process can't write (was -EINVARG), and then nothing is written. A spurious IRQ 7 or 15 counts in neither line. The counts are global: any program sees how often every device interrupted, the keyboard included

### 35 chdir

makes the directory `path` names the process's current directory. `path` is absolute (`0:/a`), starts at the root (`/a`) or is relative to the current directory (`a`, `../b`); `.` and `..` work in it (`..` at the root stays there), and it may end in `/` (`a/`). Programs the process starts (6, 7) begin in its current directory, the first program in `0:/`. Returns 0; -EFAULT for a path the process can't read (was -EINVARG), -EINVARG for one of more than 259 characters before or after `.` and `..` are resolved, or one the long-name rules refuse (an empty component, as in `a//b` or `a//`), -ENOENT when there is no such directory, -ENOTDIR for a file or a file in the middle of the path (was -EIO), -EIO when a doubled name is in the middle of the path or the disk fails; then nothing changes. Syscalls 13, 20-25 and spawn resolve their paths the same way; 6 and 7 don't

### 36 getcwd

copies the process's current directory (absolute, normal: `0:/` or `0:/a/b`, at most 260 bytes with the NUL) and its NUL into `buf`. Returns the bytes written including the NUL; -EFAULT for a buffer the process can't write (all `size` bytes are checked; was -EINVARG), -EINVARG for a `size` of 0, -ERANGE for a writable buffer below what it needs (was -EINVARG), and then nothing is written

### 37 get_environment

copies the process's environment into `buf`: its `NAME=VALUE` entries, each with its NUL, at most `ENVIRONMENT_SIZE` (config.mk, 1024) bytes ([Environment](processes.md#environment)). The first program gets `PATH=` and the `DEFAULT_PATH` of config.mk, a program started with 6 or 7 a copy of its starter's; it never changes while the process runs (the user library's `setenv` changes the program's own copy). Returns the length in bytes, 0 for an empty environment; -EFAULT for a buffer the process can't write (all `size` bytes are checked, also for an empty environment; was -EINVARG), -EINVARG for a `size` of 0, -ERANGE for a writable buffer below the length (was -EINVARG), and then nothing is written

### 38 getpid

returns the process id of the caller, 1 or more. Pids are unique among the processes alive and are not slot numbers: a new process gets the next unused one, counting up from 1 ([Process ids](processes.md#process-ids))

### 39 spawn

loads the ELF program `path` names, resolved like chdir's path against the current directory (no search: a caller that wants one goes through PATH itself), and starts it as the caller's child with the argument block `argv` and the environment `env` ([Starting programs](processes.md#starting-programs)): `argv_len` bytes (1-4096) of 1 to 32 words, each 1-511 bytes and its NUL, word 0 the program's name; `env_len` bytes (0 = empty, at most `ENVIRONMENT_SIZE`) of `NAME=VALUE` entries as get_environment returns them. The child begins in the caller's current directory with the caller's promises. Flag bit 0 (`RORTHOX_SPAWN_BACKGROUND`, `include/rorthox/process.h`) leaves the keyboard with the caller; without it the child gets the keys, as with 6 and 7, only from a caller that has them and has no kill pending: a caller in the background always starts a background child. The caller is not switched away. Returns the child's pid; -EFAULT for a path or block the process can't read (was -EINVARG), -EINVARG for a bad block, an unknown flag, a resolved path of 108 bytes or more or one the long-name rules refuse (an empty component, a trailing `/`, a non-printable or reserved character), -ENOENT for a missing file, -ENOTDIR for a file used as a directory in the path (was -EIO), -EISDIR for a directory or the root (was -EINVARG), -EINFORMAT for a file that is not ELF (spawn never runs raw binaries) or an ELF file of another class or machine (was -EINVARG), -EISTKN when every process slot is taken, the load errors of 6 and 7 otherwise; then nothing is started

### 40 wait

waits until the caller's child `pid`, one it started with spawn, has ended, writes its exit status to `*status` (unless `status` is NULL) and returns `pid` ([Waiting for a child](processes.md#waiting-for-a-child)). The status is what the child passed to exit, -EPERM if a pledge ended it or -EFAULT if a CPU exception did. The kernel keeps the status of a spawned child that ended until its parent waits for it, at most one per process slot for each parent (a full set drops the oldest); children of 6 and 7 leave none. Flag bit 0 (`RORTHOX_WAIT_NOHANG`, `include/rorthox/process.h`) returns 0 at once if the child still runs. The caller uses no CPU while it waits. Returns `pid`; -EINVARG for a `pid` below 1 or an unknown flag, -EFAULT for a `status` the process can't write (was -EINVARG; checked before it waits; the status stays for a later wait), -ECHILD when `pid` is not a child of the caller started with spawn that runs or whose status is still kept (a second wait for the same child, the caller itself, any other process)

### 41 process_list

writes one `struct rorthox_process_info` (`include/rorthox/process.h`, 44 bytes) for each process alive into `out`: its pid, its parent's pid (0 for none), its console (1-4), its task state (0 runnable, 1 sleeping, 2 waiting for a key, 3 blocked), flags (bit 0 it gets its console's keys, bit 1 it leads the console) and its file name, all from one instant, in slot order ([Listing processes](processes.md#listing-processes)). Writes min(size / 44, n) whole entries and returns n, the number of processes alive; -EINVARG for a `size` below 44, -EFAULT for a buffer the process can't write (only the bytes the call writes are checked), and then nothing is written

### 42 kill

asks the process `pid` to end with status -EINTR and returns 0 ([Ending a process](processes.md#ending-a-process)). A process that waits for a key, sleeps or waits for a child (wait) is woken for it; none of them goes on in its program, so no call there returns -EINTR. A process running its program ends at its next timer tick or syscall, and one inside another call ends when that call is done, before it gets the result. Killing yourself ends you at the end of this call. A process that is already ending: 0, nothing changes. Returns 0; -ESRCH for a `pid` no process has (also 0 and below), -EPERM for a console's shell (a console leader), and then nothing changes
