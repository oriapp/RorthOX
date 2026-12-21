# Processes, tasks and syscalls

Programs, task switching, sleeping, the keyboard, the console and the syscall interface.

## Subsystems

| Directory | What's in it |
|---|---|
| `kernel/boot` | boot sector, GRUB menu template |
| `kernel/kernel.asm`, `kernel/kernel.c` | entry points (`_start` and `multiboot_entry`), PIC setup, `kernel_main`, panic |
| `kernel/gdt`, `kernel/idt`, `kernel/task/tss.*` | descriptor tables, 256 interrupt stubs, TSS |
| `kernel/arch/i686` | VGA terminal and `printf`, debug port, panic screen, PIT driver (tick counter, milliseconds to ticks), FPU setup and the FXSAVE/FXRSTOR routines (`fpu.c`, `fpu.asm`, the only kernel code with x87 or SSE instructions) |
| `kernel/memory` | heap allocator (`heap/`), paging (`paging/`) |
| `kernel/disk` | ATA PIO driver (read, write, flush, IDENTIFY) and byte streamer |
| `kernel/fs` | path parser, VFS, FAT16 (reading and writing) |
| `kernel/loader/formats` | ELF32 loader |
| `kernel/task` | tasks, processes, switching to ring 3, sleeping and key-waiting tasks and the idle loop |
| `kernel/isr80h` | the syscalls (file syscalls in `file.c`) |
| `kernel/keyboard` | keyboard queue and the PS/2 driver |
| `kernel/time/rtc` | CMOS clock reader (boot "System Time" line, syscall 32, [devices](devices.md#cmos-clock)); bounded time-string helpers return allocated strings, or NULL on failure |
| `include/rorthox` | headers shared by the kernel and programs: file modes, the stat struct, the time struct, error codes, the environment limits, spawn's block size and flags, process_list's entry |

## Syscalls

The syscall numbers, user functions and results are in [the syscall reference](syscalls.md).
The user library wraps `int 0x80`; calls preserve the program's x87, MMX and SSE registers.
To add a syscall, append one row to `include/rorthox/syscalls.tbl`, implement its
`SYSCALL_DEFINEn` handler and add a behavioural test. Run `make syscall-docs` to
refresh the reference. [docs/design.md](design.md) explains the idioms behind it.

### Pledge

A program can give up whole groups of calls with `rorthox_pledge(promises)` (syscall 30). It follows
OpenBSD's [pledge(2)](https://man.openbsd.org/pledge.2): the set only ever shrinks. Every call in
[the syscall reference](syscalls.md) has one category, the Category column of
`include/rorthox/syscalls.tbl`:

| Category | Calls |
| --- | --- |
| `stdio` | sum, print, getkey, putchar, malloc, free, get_program_arguments, printc, sleep, read, write, seek, stat, close, get_ticks, get_time, getkey_wait |
| `rpath` | open (READ), open_long (READ), readdir |
| `wpath` | no call of its own: opening a file for WRITE or APPEND |
| `cpath` | unlink, rename, mkdir, rmdir |
| `proc` | process_load_start, invoke_system_command, spawn, wait, process_list |
| `tty` | terminal_move_cursor |
| `klog` | klog_read, irq_counts |
| `debug` | debug_write, debug_exit, trace |

- `exit` (9) and `pledge` (30) belong to no category and always work, so a program can always end itself.
- A call outside the set kills the program: `-EPERM` is recorded as its exit status and a warning
  (`pledge: pid N name: call needs category`) goes to the kernel log. Nothing is returned to the caller.
  `-EPERM` is returned only by `pledge` itself, when the new set asks for a category the program no longer has
  (a bit that names no category gives `-EINVARG`); the set then stays as it was.
- Opening a file for WRITE or APPEND (syscalls 13 and 25) needs `wpath` and `cpath`, because both modes can create
  the file. OpenBSD asks for `cpath` only when the open creates. Opening for READ needs `rpath`.
- A program started with syscall 6 or 7 gets its starter's set. That is stricter than OpenBSD, where an exec'd
  program starts without promises unless `execpromises` were set; RorthOX has no separate set for that.
- The first program (`shell.elf`) starts with every category and never calls pledge, so the programs it starts
  are unpledged too.
- The start code every program shares (`programs/stdlib/src/start.c`) calls `get_program_arguments` and `exit`, so a
  program needs `stdio`. `rorthox_readline` moves the cursor with `terminal_move_cursor`, so a program that reads
  lines needs `tty` as well.

### Sleep and ticks

`sleep` takes milliseconds, not seconds like POSIX `sleep`. The kernel turns them into timer ticks:
`ceil(ms / 10) + 2` at 100 Hz. The two extra ticks cover a tick that may already be pending when the sleep starts
and the partial tick that is running, so the whole ticks that follow add up to at least the time asked for, counted
in ticks as they arrive. `sleep(1)` therefore waits 3 ticks and `sleep(1000)` 102.

`rorthox_get_ticks()` counts delivered PIT ticks since boot, nominally 100 Hz (`RORTHOX_TICKS_PER_SECOND` in
`include/rorthox/time.h`; the PIT driver asserts its rate against it), not wall-clock time. It wraps
modulo 2^32; use unsigned subtraction (`uint32_t elapsed = now - start`) for bounded intervals. Every value is
valid, including values with the high bit set: this call does not return errors.

## Program lookup

- **Program lookup:** syscalls 6 and 7 look a bare program name (no `/` or `:`) up in the
  directories of `PROGRAM_SEARCH_PATHS` in `config.mk`, in order: by default `0:/` and then `0:/bin/`. The first
  directory that has the file wins. Only "not found" moves on to the next directory; a name that is there but can't
  be loaded (a directory, a broken ELF file, an empty or too big raw program) stops the lookup with an error. A name with a `/`
  or `:` is tried once, relative to `0:/` (`bin/x.elf` means `0:/bin/x.elf`; a drive prefix like `0:/x.elf` isn't
  understood). Names can be up to 104 characters, and `argv[0]` is the name as typed, not the full path.
  `shell.elf`, `blank.elf` and `dmesg.elf` are in the root; programs marked `image := bin` are in `0:/bin/`.
- **Program lookup.** The search list of 6 and 7 is fixed when the kernel is built, and neither the current
  directory nor the environment's `PATH` changes it. The shell doesn't use it: it searches `PATH` itself and
  starts programs with `spawn` (see "Shell" under [What works](#what-works)).

## Current directory

Each process has a current directory, always absolute and in its plain form (`0:/` or `0:/a/b`: no `.`, `..`,
empty part or trailing `/`). The first program starts in `0:/`, and a program started with syscall 6, 7 or `spawn`
starts in the directory of the program that started it. `chdir` (syscall 35) changes it and `getcwd` (36) returns it; the
shell's `cd` and `pwd` use them.

`chdir` takes an absolute path (`0:/a`), a path from the root of the drive (`/a`) or one relative to the current
directory (`a`, `../b`). `kernel/fs/path.c` resolves it first: from left to right a `.` part goes and `..` removes
the part before it (`..` at the root stays there). Nothing else changes, so the long-name rules then refuse an
empty part (`a//b`) with `-EINVARG`; one trailing `/` (`a/`) is allowed. The result must be an existing directory: a missing
name gives `-ENOENT`, and a file, or a file in the middle of the path (`a.txt/b`), `-ENOTDIR`. The file calls (13, 20-25)
and `spawn` resolve their paths the same way ([Files](filesystem.md#files)); the program lookup of 6 and 7 doesn't use
the current directory.

## Environment

Each process has an environment: up to `ENVIRONMENT_SIZE` (`config.mk`, 1024) bytes of `NAME=VALUE` entries, each
with its NUL, at most 32 of them and nothing after the last NUL. A `NAME` is 1-31 characters of
`[A-Za-z_][A-Za-z0-9_]*` and appears once; a `VALUE` is 0-1023 printable ASCII characters (0x20-0x7E, so `=` and
spaces are fine). The limits are in `include/rorthox/environment.h`.

The first program gets `PATH=` and the `DEFAULT_PATH` of `config.mk` (`0:/bin/;0:/`: directories separated by `;`,
because paths contain `:`; the read-only shipped programs come first). The shells the kernel starts at boot, one per
console, get that and `CONSOLE=<n>`, the console they run on (1 to 4). A program started with syscall 6 or 7 gets a
copy of its starter's environment. The kernel checks an environment once, when it stores it
(`kernel/task/environment.c`), and never changes it after: `get_environment` (syscall 37) copies the whole block
and returns its length, or refuses a buffer the program can't write (`-EFAULT`; all `size` bytes are checked), a
`size` of 0 (`-EINVARG`) or a writable buffer that is too small (`-ERANGE`), and then writes nothing.

The user library (`programs/stdlib/src/environment.c`) reads the block into a buffer of the program's own before
`main`. `getenv(name)` reads that copy; `setenv(name, value)` adds or replaces an entry and `unsetenv(name)` removes
one, and both change only the program's copy. `setenv` returns `-EINVARG` for a bad name or value and `-ENOMEM`
when the environment would get a 33rd entry or more than `ENVIRONMENT_SIZE` bytes, and then changes nothing.
`rorthox_environment(&length)` gives the whole copy. Programs started with 6 or 7 get the kernel's copy, not the
one `setenv` changed. Nothing uses `PATH` yet: syscalls 6 and 7 keep `PROGRAM_SEARCH_PATHS`. A program started with
`spawn` gets exactly the block its caller passes (see below).

## Process ids

Every process has a process id (pid), 1 or more, that no other live process has; `getpid` (syscall 38) returns it.
The kernel counts pids up from 1 and gives each new process the next one no live process uses (after 2^31 - 1 it
starts at 1 again), so the first program is pid 1 and a pid is not the process's slot: a slot freed by one
process and taken by the next gets a new pid. Each process also records its parent, the pid of the process that
started it with 6, 7 or `spawn` (0 for the first program). The kernel log's process lines (`pid <n> start <path>
parent <n>`, `pid <n> exit`, ...), the panic report's task lines and the debugger's `rx-tasks` and `rx-procs` show
pids.

## Starting programs

`spawn` (syscall 39) starts a program and returns its pid, without switching to it: the child runs at the next
timer tick or when the caller waits. It takes:

- **path:** resolved like `chdir`'s against the caller's current directory (absolute, from the root, or relative,
  with `.` and `..`). There is no search: the caller looks through `PATH` itself if it wants one. The result must
  fit 107 characters (programs load by 8.3 paths, like 6 and 7) and pass the long-name rules (no empty part, no
  trailing `/`, only printable characters, none of `"*:<>?\|`), else `-EINVARG`. A directory or the root is
  `-EISDIR`. It must be an ELF file: `spawn`
  never runs a raw binary (`-EINFORMAT`), so a data file a program wrote can't be started as code.
- **argv, argv_len:** the argument block: 1-4096 bytes (`RORTHOX_ARGUMENT_BLOCK_SIZE` in
  `include/rorthox/process.h`) of 1 to 32 words, each 1-511 bytes (any byte but NUL) and its NUL, nothing after
  the last NUL. Word 0 is the program's name as the user typed it. The child's `main(argc, argv)` gets the words,
  the same as from syscall 7.
- **env, env_len:** the child's environment, a block as `get_environment` returns it (0 bytes = empty; `env` is
  then not read).
- **flags:** bit 0, `RORTHOX_SPAWN_BACKGROUND`, leaves the keyboard with the caller. Without it the child gets the
  keys, as with 6 and 7, but only from a caller that has them: a program in the background can't take the keys
  from the one in front, so its children always start in the background. Any other bit is `-EINVARG`.

The child begins in the caller's current directory, with the caller's promises (pledge) and trace request, and
its parent is the caller. The kernel copies the path and both blocks once and checks all of them before it loads
anything; on any error (`-EFAULT` for a path or block it can't read, `-EINVARG`, `-ENOENT`, `-EISDIR`, `-EINFORMAT`, `-ENOMEM`, `-EISTKN` when all 16 slots are taken)
nothing starts and nothing stays allocated. The argument block's parser is `kernel/task/args.c`.

Limits for now: a background child keeps its slot until it ends or is killed ([Ending a
process](#ending-a-process)), so a program that fills the slots with children that never end leaves none for the
shell's next command until they are killed (6 and 7 allow the same). When a parent ends, its children's `parent_pid` goes to 0 (see "Process ids wrap" under Known limitations).

## Waiting for a child

`wait(pid, &status, flags)` (syscall 40) waits until the caller's child `pid` has ended and returns `pid`, with the
child's exit status in `status` (a NULL `status` just reaps it). Only children started with `spawn` can be waited
for; one started with 6 or 7 leaves nothing. The status is:

- what the child passed to `exit` (syscall 9), or `main`'s return value;
- `-EPERM` when a pledge ended it;
- `-EFAULT` when a CPU exception ended it.

When a spawned child ends while its parent is alive, the kernel keeps `{pid, status}` in the parent until the
parent waits for it; a parent keeps at most one record per process slot (16) and a full set drops the oldest (with a
warning in the kernel log). A child whose parent ended first leaves no record, even for a later process that gets
the parent's pid. A record is read once: a second `wait` for the same pid gets `-ECHILD`, and so does a
wait for a pid that is not a living or unreaped spawned child of the caller (the caller itself, the shell, a
stranger). The caller uses no CPU while it waits; any child that ends wakes it and it looks again. Flag bit 0,
`RORTHOX_WAIT_NOHANG` (`include/rorthox/process.h`), returns 0 at once while the child still runs. `-EINVARG`
for a pid below 1 or an unknown flag, `-EFAULT` for a `status` the caller can't write; that is checked before it waits, and the
record stays for a later `wait`.

The keyboard goes back too: a process that ends while it has its console's keyboard hands it to the process it took
it from (usually its parent, but a foreground child of a background program took it from the program in front), if
that one is still alive; otherwise to the console's shell (the one the kernel started there at boot), and if that
has ended too, to nobody: keys typed on that console are dropped.

## Listing processes

`process_list(out, size)` (syscall 41) writes one `struct rorthox_process_info` (`include/rorthox/process.h`,
44 bytes) for each process alive, in slot order, and returns how many processes there are. Each entry has:

- `pid` and `parent_pid` (0 for the console shells and for a process whose parent has ended);
- `console`, 1-4;
- `state`: 0 runnable (or running), 1 sleeping, 2 waiting for a key, 3 blocked (waiting for a child, the disk
  or the filesystem lock);
- `flags`: bit 0 (`RORTHOX_PROCESS_KEYBOARD`) it gets its console's keys, bit 1 (`RORTHOX_PROCESS_LEADER`) it is
  the shell the kernel started on that console;
- `name`: the file name after the last `/` (`shell.elf`), cut at 31 characters, then zero bytes.

The kernel takes all entries in one pass with interrupts off, so they are from one instant, and then copies the
whole entries that fit `size`, never more than there are processes. A `size` below 44 is `-EINVARG`; a buffer the
caller can't write for the entries it gets is `-EFAULT`; then nothing is written. A buffer for 16 entries (the
number of slots) always holds them all. Any program can list every process.

`ps` (`0:/bin/ps.elf`) prints one line per process: `PID`, `PPID`, `TTY` (the console), `STATE` and `NAME`. The
state is a letter, `R` runnable, `S` sleeping, `K` waiting for a key, `B` blocked, then `+` when the process gets
its console's keys and `s` for a console's shell.

## Ending a process

`kill(pid)` (syscall 42) asks the process `pid` to end, and Ctrl+C asks the same of the program that has the keys
of the console on the screen ([keyboard](devices.md#keyboard)). The process ends with status `-EINTR`, which
`wait` and the shell report; its files are closed, its memory is freed and the keyboard goes back as for any other
end, and its children go on. It never goes on in its program: a process that waits for a key, sleeps or waits for
a child (`wait`) is woken to end, and no call in it returns `-EINTR`.

A kill doesn't take effect at once. A process running its program ends at its next timer tick or syscall (one
tick is 10 ms), and one inside another call (a disk transfer, a wait for the filesystem lock) ends when that call
is done, before it gets the result. A process that kills itself ends at the end of the `kill` call.

`kill` returns 0, also for a process that is already ending or already killed (nothing changes then);
`-ESRCH` for a pid no process has (0 and below too) and `-EPERM` for a console's shell, which can't be ended. The
kernel logs each kill once, with the pid and who killed it (`keyboard` or the killer's pid).

The shell's `kill pid...` kills each pid in order. When any of them failed it prints one `kill: status <n>`
line with the error of the first that failed (`-EINVARG` for a word that isn't a number); the pids after it are
still killed. Ctrl+C at the shell's own prompt drops the half-typed line.

## Consoles

There are four consoles (`RORTHOX_CONSOLES` in `kernel/config.h`), each with its own 80 x 25 screen, cursor and
keyboard owner. The kernel starts `0:/shell.elf` on each at boot, console 1's first (it is pid 1, in slot 0), each
with `CONSOLE=<n>` in its environment; console 1's shell writes `# ready shell` to the debug log before each prompt,
the others `# ready shell2` to `# ready shell4`. Alt+F1 to Alt+F4 put a console on the screen
([keyboard](devices.md#keyboard)), and the kernel logs `console <n> shown`.

- A program runs on the console of the program that started it, and everything it prints goes to that console's
  screen, on the screen or not. A console that isn't shown keeps its text and cursor and gets them back when it
  is shown again. The kernel's boot lines go to console 1.
- Keys go to the keyboard owner of the console on the screen. A program that starts another with 6, 7 or `spawn`
  (in the foreground) hands it its console's keys; the keys of other consoles don't move.
- When a CPU exception or a pledge ends a program, `Process was terminated` goes to that program's console.
- A kernel panic takes the console on the screen, and Alt+F1 to Alt+F4 no longer switch.

## What works

- **Exceptions:** a CPU exception in a user program ends only that program and the shell keeps working. An exception
  in kernel code stops the machine with a panic screen showing the reason, `file:line`, the vector and the error
  code (and CR2 for a page fault), and writes a panic report (registers, backtrace, the last kernel log lines) to the
  debug port and COM1. An unmasked x87 error in a program (a division by zero after the program unmasked it in its
  control word, say) is a #MF (vector 16) at the program's next waiting x87 instruction and ends the program the same
  way.
- **Programs:** ELF32 executables up to 8 MiB per file by default (each load segment gets its own zeroed memory, mapped
  writable only when the segment is) and flat binaries up to 1 MiB, loaded at 0x400000 and run in ring 3 with their own
  16 KiB stack. Program page padding is zeroed before the program runs. Checked syscall copies still accept only the requested allocation bytes,
  raw file bytes, ELF segment bytes and the stack, not page padding.
- **Tasks:** 16 process slots (four of them taken by the console shells), a round-robin task switch on every timer tick, command-line arguments passed to
  `main(argc, argv)`. Programs can use x87, MMX and SSE instructions, and each task has its own copy of those
  registers (`ST0-7`, `XMM0-7`, the control words and `MXCSR`: 512 bytes in the FXSAVE format). A new task starts
  clean (x87 control word 0x037F, `MXCSR` 0x1F80, every register empty and zero). The kernel saves and loads the
  state only when a different task gets the CPU, not on every syscall or interrupt.
- **Sleeping:** a program can call `sleep(milliseconds)` (syscall 12). Only that program blocks: the scheduler skips
  it and the other tasks keep running, and the timer tick wakes it once its deadline has passed. It comes back with
  its registers and stack as they were and gets 0. When every task is asleep, the kernel halts the CPU (`hlt` with
  interrupts on) until a tick makes one due; keys and other interrupts that come in meanwhile go back to the halt.
- **Waiting for a key:** `rorthox_getkey_wait` (syscall 33) returns the next key like `getkey`, but when the queue
  is empty the program waits for one instead of getting 0, and uses no CPU meanwhile: the scheduler skips it until
  a key for it arrives, and the keyboard interrupt hands the key over and makes it runnable again. Only the program
  that gets the keyboard is woken; one that lost it to a program started after it waits until it has it again. When every
  task sleeps or waits for a key, the kernel halts the CPU until a tick or a key wakes one. `rorthox_getkeyblock` (and
  so readline and the shell's prompt) waits this way.
- **Two kinds of wait.** A sleep and a key wait give up the task's kernel stack: the syscall is over, the result is
  already in the program's saved registers, and the task comes back straight in ring 3 (a continuation). A wait
  inside a syscall keeps it: a task that waits for the disk (until IRQ 14 or the next tick) or for the filesystem
  lock another program holds is *blocked* inside the kernel, and comes back in the middle of its syscall, on its
  own kernel stack, when it is woken. Either way the other tasks run meanwhile, and the kernel halts the CPU only
  when no task can run. File calls from different programs take turns: one at a time, in the order they asked.
- **Kernel stacks:** each process has its own 64 KiB kernel stack, slot `id` of the region 0x500000-0x5FFFFF (top
  0x600000 - id x 0x10000), so a syscall or interrupt from one program never lands on another's kernel stack. The
  lowest 4 KiB of each stack hold a canary (the build keeps every kernel function's frame under 3 KiB, so none can
  step over it) that is checked at every task switch and every return to ring 3, and for the stack the kernel leaves
  when it picks the next task; a stack that overflowed stops the machine with a `Kernel stack overflow` panic naming
  the slot. There's no guard page, so an overflow is found afterwards, not prevented.
- **Syscalls:** 43 calls, numbered 0 to 42 (39 in the release profile) through `int 0x80`, with the number in `eax` and the arguments in `ebx`, `ecx`,
  `edx`, `esi`, `edi` and `ebp`; the result comes back in `eax` and every other register as it was. A number with no
  syscall behind it returns `-ENOSYS` (-15). Every string or
  list a syscall reads from user memory goes through a checked copy: only memory the program owns and has mapped, so
  a bad pointer can't crash the kernel. The call fails instead (`-EFAULT`, unless its row in
  [the syscall reference](syscalls.md) says otherwise) and the program carries on. A file read or write
  checks the whole buffer before it touches the disk.
- **Console:** 80x25 VGA text with colours, scrolling and backspace across rows, and a kernel `printf`. Programs can
  move the cursor back and forth across rows without changing the text (syscall 11); a move off the visible page is
  refused. Kernel debug output also goes to COM1 (16550) and, in the debug and test profiles, to port 0xE9 (QEMU's `debugcon`). Buffer formatting uses `snprintf` and
  `vsnprintf` with explicit capacities; the boot clock prints `System Time: HH:MM:SS` with leading zeros.
- **Kernel log from programs:** syscall 28 copies whole lines of the kernel log ring to a program, from a cursor it
  keeps, and `dmesg.elf` prints the whole log with it.
- **Keyboard:** PS/2 scancode set 1 with Shift symbols, Caps Lock, Num Lock, Scroll Lock and the keypad. Num Lock
  starts on, so the keypad types digits right away; with it off, the keypad keys act as arrows, Home, End and so on.
  The arrows, Home, End, Insert, Delete, Page Up and Page Down arrive as their own key codes, 0x100-0x109 (`KEY_*` in
  `config.mk`). Ctrl with a letter gives its control code (1-26), and Ctrl+C ends the program in front
  ([Ending a process](#ending-a-process)). The details are in [devices](devices.md#keyboard).
- **Shell:** reads a line, splits it at spaces and runs the first word as a program (`blank.elf hello world`)
  with `spawn`, then waits until it ends; a status other than 0 prints `<name>: status <n>`. A name with `/` or
  `:` is started as it is (relative to the current directory). Otherwise each `;`-separated entry of `PATH` is
  tried in order, the name and then, for a name without a `.`, the name with `.elf` (so `blank` runs
  `0:/blank.elf`); only a missing file moves on to the next try, and when no entry has it the shell prints
  `<name>: not found`. The first shell starts with `PATH=0:/bin/;0:/` (`DEFAULT_PATH` in `config.mk`). A
  separate `&` at the end starts the program in the background: it doesn't get the keyboard and the shell
  doesn't wait; before each prompt the shell collects the background programs that have ended and prints
  the status of those that didn't end with 0. A word that is exactly `$NAME` becomes the value of NAME in the
  shell's environment, or goes away when NAME is unset or empty.
  Commands may have up to 32 words, including the program name; longer commands print the limit and run nothing.
  While typing, Left/Right, Home/End, Backspace and Delete work anywhere in the line. Up and Down recall the last 16
  lines (a line equal to the newest isn't stored twice; Down past the newest brings back what you had typed);
  Insert and the page keys are ignored. Tab completes the word that ends at the cursor: the first word from the
  builtins and the files in the `PATH` directories (a trailing `.elf` left off when the rest has no `.`), any other
  word (or a first word with a `/`) from the entries of the directory it names up to its last `/` (else the current
  directory), with a `/` after a directory. Names match in any case, the builtins only in their own. One candidate
  goes in with a space after it (none after a `/`); several put in the rest of their longest common prefix, and when
  that adds nothing a second Tab lists them (at most 64) under the line and shows the prompt and the line again.
  Ctrl+C drops the line being typed: `^C` after it and a new prompt, and nothing runs. Other control codes
  (Ctrl+letter) are ignored, except Ctrl+H, Ctrl+I and Ctrl+M, which are the codes of Backspace, Tab and Enter.
  Built in: `cd [dir]` changes the shell's current directory (to `0:/`
  without a `dir`), `pwd` prints it, `set` lists the shell's environment and `set NAME=value` sets NAME (an
  empty value removes it), and `kill pid...` ends the processes it names ([Ending a
  process](#ending-a-process)). Programs the shell starts begin in its directory with its environment.
- **Editor:** `edit file` (`0:/bin/edit.elf`) edits a text file on the whole screen: 24 rows of text and a status
  row with the name, the cursor's `line:column` and `modified` while there are unsaved changes. A missing file
  starts empty; a file it can't read (a directory, more than 32 KiB of text) ends it with that error before the
  screen changes. The arrows, Home/End, Page Up/Page Down, Backspace, Delete and Enter work as usual, Tab puts in
  four spaces, and lines longer than the screen scroll it sideways. Ctrl+S saves: the file is written again as
  the lines joined with LF and a LF after the last line unless it is empty; CR bytes are dropped when the file is
  read. A save that fails shows the error on the status row and keeps the text in the editor; a read-only file is
  left as it was, but a disk that fills up during the save leaves the file cut short.
  Ctrl+Q quits, with exit status 0; with unsaved changes it takes a second Ctrl+Q right after the first. The text
  is limited to 32 KiB; keys that would go past that are refused. Bytes outside printable ASCII (a tab in the file
  too) show as `?`. Like the line editor, it assumes no other program writes to its console while it runs.
- **Game:** `worm` (`0:/bin/worm.elf`) is a worm on a 78 x 22 field in a border, with the score on the row
  below. It moves one cell every 100 ms; the arrows or W, A, S, D steer it (a turn straight back is ignored), and
  each `*` it eats makes it one cell longer and moves the food to a free cell picked at random. Running into the
  border or its own body ends the game, and so does `q`; with no keys the worm goes straight into the right wall.
  It exits with status 0 and prints the score. Like the editor, it assumes no other program writes to its
  console while it runs.
- **User library:** `programs/stdlib` with the syscall wrappers, `malloc`/`free`, `printf`, `strtok`, `itoa`,
  `getenv`/`setenv`/`unsetenv` and a line reader with the editing keys above (`rorthox_terminal_readline`;
  `rorthox_terminal_readline_history` takes a `struct rorthox_readline` with a history and a Tab completer).

## Known limitations

- **The kernel log is shared.** Any program can read the whole kernel log with syscall 28 (`dmesg.elf`), so it
  sees the names and process ids of every program that starts or ends and the names other programs failed to load.
  For any refused load it holds the path the program passed to load or run, so a program can put text of its own in
  it and push older lines out; never the other words of its command, file data or the contents of user buffers.
- **Command length.** A command with more than 32 words (program name included) is refused. The shell prints the
  maximum and returns to the prompt.
- **A program in front holds the console** until it ends or is killed: the shell waits for a program it started
  without `&`, and Ctrl+C (or `kill <pid>` from another console) ends it. A program that a CPU exception or a
  pledge ends still prints `Process was terminated`; a normal exit or a kill prints nothing, the shell reports the
  status.
- **Any program can kill, list and watch.** `kill` has no ownership rule: any program with the `proc` promise (which
  starting a program needs too) can end any process but a console's shell, on any console, its own parent included.
  `process_list` has none either: the same program sees every process on every console, with its parent, state and
  name. And it can take its console's keyboard (next item).
- **Syscalls 6 and 7 take the keyboard without asking.** A program started with 6 or 7 gets its console's keys
  whoever had them, so a background job (`prog &`) that runs another program this way takes the keys from the
  program in front, which then waits until that child ends. `spawn` checks that the caller has the keys and doesn't
  do this. Adding the check would change what 6 and 7 do, so it isn't there yet.
- **A console without a shell stays dead.** A console's shell is never ended by `kill` or Ctrl+C, but a CPU
  exception can still end it. Nothing hands that console's keys to anyone after that: they are dropped until reboot.
  Shift and Alt state, and the "key queue full" log line, are shared by all consoles, not kept per console.
- **Orphans keep running.** Ending a process (Ctrl+C or `kill`) doesn't end its children. They go on, with a parent
  that is gone (`parent_pid` 0 in `ps`) and, if they were in the background, nobody waiting for them. They keep their
  slot until they end or are killed.
- **The current directory is a string.** A process keeps its `cwd` as text, not as a reference to the directory.
  After `rmdir` or `mv` of that directory (or of one of its parents) by anyone, relative paths that go through it
  fail with `-ENOENT` until the process changes directory. `..` is resolved as text, so `cd ..` still works.
- **Process ids wrap.** After 2^31 - 1 process starts the counter begins at 1 again and skips pids that are alive.
  When a process ends the kernel clears the `parent_pid` of its children and the keyboard hand-back that names it, so
  a new process with the same pid doesn't become their parent. A finished child's status that its parent never read
  stays in the parent's records, though, and `wait` for a new child that got the same pid would return that old
  status instead of waiting. Reaching it takes about two billion process starts, so I haven't seen it happen.
- **A writable `PATH` directory can hold a planted command.** The shell takes the first match in `PATH`
  order, `0:/bin/;0:/`. `0:/bin/` and its programs are read-only, so nothing can shadow or replace them there. A
  writable directory later in `PATH` (`0:/`, or one you add with `set PATH=...`) can still hold a command for a name
  `0:/bin/` doesn't have. Syscalls 6 and 7 search `0:/` first (`PROGRAM_SEARCH_PATHS`), so for them a file in the
  root still shadows a program in `0:/bin/`.
- **Keyboard.** See [devices](devices.md#known-limitations): the LEDs were only tried in QEMU, a 1024-key queue,
  Pause swallows two bytes. Shift doesn't flip the keypad between digits and the navigation keys.
- **Line editing.** The line reader returns on its own, as if Enter was pressed, once the caller's buffer is full.
  With echo on it also stops at 1023 characters; without echo only the buffer size limits it. Only the shell keeps a
  history; other programs get none. Edits to a recalled line are lost when you move to another entry with Up or
  Down. There's no overwrite mode and no scrolling inside a line: the whole line has to
  stay on the visible page. Completion doesn't quote: a name with a space in it goes in as two words, and the
  text that goes in keeps the case typed for the part already there. The screen is
  shared, so if another program prints while a line is being edited, the echo and the cursor get out of step with
  the line.
- **One shared screen per console.** There's no per-program screen: any program can move the cursor anywhere on
  its console's page (syscall 11) and overwrite text that the kernel or another program on that console printed.
- **FPU and SSE.** Only the legacy FXSAVE state is switched (x87, MMX, `XMM0-7`, `MXCSR`). There's no XSAVE:
  CR4.OSXSAVE stays off, so AVX instructions are invalid opcodes. A CPU without SSE can't boot RorthOX at all.
  An unmasked SSE error should be a #XM (vector 19) that ends the program, but QEMU's TCG never raises #XM (it
  only sets the flag in `MXCSR`), so that path hasn't been run. On AMD CPUs before Zen 2, FXSAVE and FXRSTOR leave
  out the last x87 instruction and data pointers (FIP, FDP, FOP) unless an x87 exception is pending
  (CVE-2006-1056), and QEMU's TCG never saves or loads them. The kernel clears them (FNINIT) before it loads a
  task's state, so a program never sees another program's pointers; on those CPUs and under TCG it can read zero
  instead of its own once another task has run.
- **Shared clock.** Every process can read the same delivered tick counter; timing is not isolated between processes.
- **Sleep timing.** A sleep is counted in 10 ms timer ticks as they arrive, not in calibrated time: it is at least
  `ceil(ms / 10) + 2` ticks, so even `sleep(1)` waits 3 ticks. Under QEMU's TCG a late tick can make a sleep
  up to one tick shorter than QEMU's virtual clock says, and the tick catch-up of KVM's in-kernel PIT isn't taken
  into account. There's no upper bound on when a sleeper runs again: once it is due it waits for its turn in the
  round robin like any other task.
- **Only a kill ends a sleep early.** Keys typed meanwhile go into the program's key queue
  (if it's the one that gets the keyboard) and wait there; they don't wake it. A program started from the shell keeps
  the keyboard while it sleeps, and the longest sleep is 2,147,483,647 ms (about 24.9 days), so a program that
  sleeps that long holds the keyboard until Ctrl+C or a kill ends it.
- **Idle only when no task can run.** The shell and every program that reads keys through
  `rorthox_getkeyblock` or readline wait in `getkey_wait`, so the CPU halts at the prompt. A program that polls
  `getkey` in a loop keeps it busy, even while the shell waits. Sleeping doesn't change which program gets
  the keys either.
- **A key wait can last for good.** A program waiting in `getkey_wait` (syscall 33) that lost the keyboard to a
  program started after it gets it back when that program ends while it still has the keyboard (see
  [Waiting for a child](#waiting-for-a-child)); otherwise only if it is its console's shell when the
  keyboard has nowhere else to go. Otherwise it waits until a kill ends it, and keeps its slot, its memory and its
  open files meanwhile.
- **A wait can last for good.** `wait` without `RORTHOX_WAIT_NOHANG` has no timeout: a parent that waits for a
  child that never ends (one waiting for a key it never gets, or sleeping for days) waits as long, until a kill
  ends one of them. A parent that has the keyboard keeps it meanwhile, so the console hangs too until Ctrl+C.
- **A status doesn't say how the child ended.** `-EFAULT` (a CPU exception) and `-EPERM` (a pledge) are plain
  statuses: a child that calls `exit(-EFAULT)` or `exit(-EPERM)` looks the same to `wait`.
