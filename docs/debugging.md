# Debugging

## Build profiles

`make all` builds the test image in `bin/` and `build/`; `make test` also builds
the debug and release images. `make PROFILE=debug all` and `make PROFILE=release all`
keep their images and objects separate in `out/debug/` and `out/release/`.
`./qemu.sh` starts the debug image; `PROFILE=release ./qemu.sh` runs the release image.
Debug and test use `-O0`; release uses `-O2`. For source-level debugging, use
the debug profile: at `-O2`, inlining, tail calls and shrink-wrapped prologues
can hide frames or move instructions away from their source lines.

Debug and test images expose test-only syscalls 26, 27 and 31 and diagnostic I/O ports
0xE9 and 0xF4. Only release images are intended for real hardware. Release has no
test-only syscall handlers: they, like any unknown syscall number, return `-ENOSYS`.

Debug and test images also check the kernel heap. `kfree` fills freed memory with 0x6B
and `kmalloc` fills the rest of an allocation's last block, after the size it was asked
for, with 0xCC. A free that finds the 0xCC bytes changed panics with "heap: write past
the end", and an allocation that finds the 0x6B bytes of a freed block changed panics with
"heap: write after free". A free of a pointer that doesn't start an allocation logs a
warning and frees nothing. The checks cost time: each program load checks and
fills the file's buffer, all with interrupts off, so timer ticks and keys come late (most of all under
TCG). Release images leave the checks out.

## Kernel log

The kernel logs boot steps, each program start and exit, refused program loads and disk
errors as `<E|W|I|D> [<ticks>] <subsys>: <text>` lines (see "Kernel log" in
`docs/design.md`). In the debug build every level reaches debugcon and the serial port;
test and release builds show info and above, and release builds leave debug lines out.
The 16 KiB ring keeps the newest lines of every level that is compiled in.

Programs decide how much gets logged: each start, exit and refused load is a line. Any
refused load except a missing file (a directory, a bad path, a broken file, no memory) is a
warn line. A program that starts many programs, or keeps asking for such a load, pushes
older lines out of the ring, the boot lines first. The serial port is written by polling with interrupts
off, about 87 us per byte at 115200 baud on real hardware: a burst of lines holds back
timer ticks, ticks that pile up are lost, and the clock and sleeps run late for every
program. QEMU doesn't model the baud rate. In debug and
test builds, debugcon and serial also carry the lines programs write through syscall 26,
so only the ring holds kernel lines alone.

### Log level from the boot command line

A kernel started by a Multiboot loader reads `loglevel=` from its command line and uses it for
the consoles instead of the build's level: `err`, `warn`, `info`, `debug` or `0` to `3` (most
severe first). With GRUB, add it to the `multiboot` line (press `e` on the menu entry, or edit
`kernel/arch/x86/boot/grub.cfg.in`):

```
multiboot /boot/kernel.bin loglevel=debug
```

QEMU's own Multiboot loader passes `-append` (the disk still holds the programs):

```sh
qemu-system-i386 -m 128 -drive file=bin/os.bin,format=raw,index=0 -kernel bin/kernel.bin -append loglevel=debug
```

Every word of the command line is read; words other than `loglevel=`, `initcall_debug`, `strace=`, `ata_slow=` and `fault=` are ignored. A `loglevel=`
with any other value is ignored and logs a warning; the last valid `loglevel=` wins, and without
one the build's level stays. The kernel keeps the first 127 bytes, and a byte that isn't printable
ASCII (a tab, a newline, UTF-8) ends the line there too; the word such a cut goes through is
dropped, along with everything after it, and the cut is logged. The ring still keeps every
level, and debug lines exist only in builds that compile them in (not release). The boot sector
path has no command line.

`ata_slow=<n>` (debug and test builds, `CONFIG_TEST_HOOKS`) makes every pause between ATA register
accesses also spin n thousand TSC cycles, n from 1 to 10000, the boot's reads too: the CPU becomes
the slow side of a disk transfer, as on a host where port I/O is slow. The last valid word wins; any
other value is ignored with a warning, and a release kernel warns `ata_slow: not in this build`.

`fault=ud`, `fault=df` or `fault=text` (debug and test builds, `CONFIG_TEST_HOOKS`) makes the kernel
raise a CPU fault in ring 0 right after the frame table and, on x86-64, the kernel's own page
tables are built: `ud` an invalid opcode, `df` (x86-64 only) a kernel stack overflow into the page
under the boot stack, which the CPU turns into a double fault on the #DF stack of its own (IST1),
`text` (x86-64 only) a write to the kernel's read-only code, a page fault. All end in the panic report
(`scripts/tests/early-fault.sh`). The last valid word wins; any other value is ignored with a
warning, and a release kernel warns `fault: not in this build`.

### Initcall debugging

The word `initcall_debug` on the command line makes the kernel log each initcall (see
[docs/build.md](build.md#initcalls)) as it runs, at info level under `init`:

```
I [0] init: calling pit_init
I [0] init: pit_init returned 0 after 51234 cycles
```

The time is the low 32 bits of the CPU's time-stamp counter difference; a CPU without one gets
no time. Under QEMU TCG the counter follows the host clock, so the number is rough. The names are
in the kernel only with `CONFIG_INITCALL_DEBUG` (debug and test profiles); a release kernel logs
one `boot` warning for the word instead. An initcall that returns non-zero is logged as a warning
in every profile, and the boot goes on.

## Syscall tracer

Debug and test builds (`CONFIG_SYSCALL_TRACE`) can log every syscall of chosen programs, with
the arguments and results decoded from the syscall table. Release builds have no tracer: no
code, no `strace.elf`, and syscall 29 returns `-ENOSYS`.

A program is traced when its file name (the part after the last `/`, in any case) matches a name
you gave in one of two ways:

- the boot word `strace=<program>`, for example `strace=blank.elf`, traces every program of that
  name. The name is at most 31 characters; the last `strace=` that fits wins, and a longer one is
  counted and logged as a warning. A build without the tracer warns `strace: not in this build`.
- `strace.elf <program> [arguments]` in the shell starts the program traced. It sets the name
  through syscall 29 (`trace`), runs the program through syscall 7 and clears the name again, so
  the same program started later from the shell isn't traced. Any program can call syscall 29 itself;
  `""` stops the tracing. A traced program passes the request on to the programs it starts.

The lines are info-level kernel log lines under `trace`:

```
I [250] trace: pid 3 > file_open("0:/MISSING.TXT", 0)
I [250] trace: pid 3 < file_open = -10 ENOENT
I [251] trace: pid 3 > file_read(1, 0x003fef6c, 64)
I [251] trace: pid 3 < file_read = 14 arg2="hello \"trace\"\n"
I [252] trace: pid 3 > file_open(0x00000010 <bad>, 0)
```

`>` is the call as it enters, `<` its result. An error result is followed by its name. A call
that doesn't return (exit, a successful program start) has only the `>` line. A syscall number
the kernel doesn't have is shown as `syscall_<nr>(` with the six raw words. Strings the call reads
are printed in quotes; buffers it reads are shown from the start, up to 32 bytes. After the call,
the data it wrote is added as ` arg<n>=` (counting from 1), only when the call succeeded and
only what it wrote, again at most 32 bytes. `"` and `\` and bytes that aren't printable are escaped
(`\n`, `\t`, `\r`, `\xNN`). The `klog_read` cursor is shown as a number in brackets, `[300]`.
A pointer the kernel can't read is marked `<bad>`; the tracer copies user
memory only through the checked copy routines, so it can't fault. It doesn't follow pointers inside
a structure. A line longer than one log line is cut with `...`.

Three things to know:

- Traced data lands in the kernel log, and every program can read the log through syscall 28
  (`klog_read`, `dmesg.elf`). Debug and test builds only; don't trace a program that handles
  secrets.
- The log ring is 16 KiB. A traced program that polls (asking for keys with `getkey` in a loop,
  `get_ticks` in a wait) writes two lines per call and pushes everything older out of the ring in
  a moment. Trace short programs, and read the log soon.
- Each traced process gets at most 512 lines. After that the tracer logs one line saying the limit
  was reached and stops tracing that process (a traced program it starts later gets its own 512).
  A traced log reader such as `dmesg.elf` reads its own trace lines, so it only reaches the end of
  the log once the limit stops them.

## gdb

```sh
make debug                                # terminal 1: QEMU stopped at the first instruction
gdb-multiarch -x scripts/gdb/rorthox.gdb  # terminal 2, from the top of the checkout
```

`make debug` builds the debug profile and starts `scripts/debug-qemu.sh`: QEMU waits at the reset
vector with its gdbstub on `127.0.0.1:1234`. `GDB_PORT=<port>` picks another port; run gdb with the
same `GDB_PORT` and the script connects there (`RORTHOX_GDB_TARGET=<host:port>` names any target;
`.vscode/launch.json` always uses 1234). A triple fault pauses QEMU instead of ending it, so gdb
still shows the CPU state at the fault. COM1 goes to the terminal and debugcon to
`out/debug/debugcon.log`. `scripts/gdb/rorthox.gdb` loads the symbols
from `out/debug/bin/kernel.debug` and connects, so `break kernel_main` and `continue` work straight
away. QEMU runs under TCG here, never KVM: under KVM a breakpoint set this early is a byte in guest
memory, the boot sector loads the kernel over it, and it is never hit (`hbreak` works there).
`make run` builds the debug profile and boots it with `./qemu.sh`, without gdb.

The script adds these commands (it needs a gdb with Python; Ubuntu's `gdb-multiarch` has it):

| Command | What it shows |
|---|---|
| `rx-tasks` | every task: id, process id and its parent's, saved `eip`, runnable, sleeping, waiting for a key or blocked in the kernel (the wait queue, the deadline tick if it has one, and the saved kernel `esp`), program path; `*` marks the current one |
| `rx-current` | the current task, the process that has the keyboard, the CPU's ring and `eip` |
| `rx-pagewalk <address>` | the page directory and page table entries for a virtual address under the current CR3, with their flags |
| `rx-log [n]` | the newest `n` lines (default 10) of the kernel log ring |
| `rx-syscalls [<number>\|off]` | each syscall as it is called, with its name, its argument registers in hex and the calling program; `rx-syscalls 13` only syscall 13, `off` stops it |
| `rx-kbd` | Caps, Num and Scroll Lock, the keyboard LED update in flight (what it waits for, the LED byte, resends, ticks since the last byte) and the process that gets the keys |
| `rx-irqs` | interrupts per PIC line since boot (the counters syscall 34 returns), then the spurious IRQ 7 and IRQ 15 counts |
| `rx-ata` | the disk driver: whether its waits poll (boot) or block until IRQ 14, the command in flight, the last status it read (bits named), IRQ 14's count, and how many commands timed out or failed |
| `rx-locks` | the filesystem lock: the task holding it and its depth (or free, or the booting kernel), the tasks waiting for it in the order they get it, and the task waiting for the disk |
| `rx-procs` | the process table: slot (also the kernel stack slot), process id, parent's process id, console, how many ended children's statuses wait hasn't read yet, `k` when a kill is pending and `x` when the process is ending, the task's state, program path and current directory; `*` marks the process that gets the keys |
| `rx-consoles` | each console: `*` on the one on the screen, the process its keys go to, its shell (leader) and its cursor |

The shell waits for a key in syscall 33 (one call per key), so a trace of every syscall stays quiet
while it waits; a program that polls with syscall 2 fills it.
`.vscode/launch.json` is meant to do the same from VS Code (C/C++ extension): it runs `make debug`
first and sources the script after connecting. It hasn't been tried in VS Code yet.

## Faults

`make debug-faults` boots the current profile's image (`PROFILE=debug` for the debug one) under TCG
with `-d int,cpu_reset -no-reboot` and writes QEMU's log to `build/qemu.log`
(`out/<profile>/build/qemu.log`). Every exception and interrupt is there with the registers, and a
triple fault ends QEMU instead of rebooting, so the last `check_exception` lines are the ones that
killed it. Every interrupt and syscall adds a register dump: while a program polls for keys (syscall 2
in a loop) the log grows by about 100 MB a second, so stop QEMU soon after the fault.

### Stack protector panics

When a kernel function's canary changed (see [Stack protector](build.md#stack-protector)),
the kernel panics in every profile, with interrupts off, like this (on the debug port; the
serial port and the screen show the same report):

```
[PANIC]: stack smashing detected at ./kernel/arch/i686/stack_protector.c:68
...
tasks: fs_lock=free 0:1:wait-key 1:2:runnable
syscall: 31 debug_fault(0x00000001)
irqs: 0:153 1:9
backtrace:
#0 0x00100fea
#1 0x0010390a
#2 0x001079af
...
```

`scripts/symbolize.sh` names the frames: #0 is `PANIC`, #1 `__stack_chk_fail` and #2 the
function whose canary changed. That function wrote past one of its local arrays or through a
pointer to one of its locals, or something else wrote into its frame while it ran. The
`tasks:` line shows who holds the filesystem lock (`fs_lock=<task id>/<depth>`, or `free`) and every
task as `<task id>:<pid>:<state>`, with `[fs]` or `[ata]` after a task blocked on the filesystem lock or
the disk. The
`syscall:` line names the call the kernel was in, if any, and `irqs:` the interrupts each PIC line
has had since boot (only lines with any, spurious IRQ 7 and 15 as `spurious7:` and `spurious15:`; a
line that would be too long ends with ` ...`). `programs/ssptest`, which tests copy
into their images, causes this panic on purpose through syscall 31.

## Record and replay

```sh
make replay-record    # boot the debug image and record everything until QEMU ends
make replay           # replay it, stopped at the start, waiting for gdb
```

`make replay-record` runs the debug image like `make run` and records the run, keys included, in
`out/debug/replay/` until you close QEMU. It keeps its own copy of the disk image, so a later build
doesn't change the replay. `make replay` runs exactly the same instructions again: same timer ticks,
same disk data, same output (debugcon goes to `out/debug/replay/debugcon-replay.log`). Keys typed
during a replay do nothing; the recorded ones come back. With gdb attached
(`gdb-multiarch -x scripts/gdb/rorthox.gdb`) you can also go backwards:

```
(gdb) break kernel_main
(gdb) continue
(gdb) stepi
(gdb) reverse-stepi        # back one instruction
(gdb) reverse-continue     # back to the last breakpoint hit
```

Both run under TCG with `-icount shift=7`, without a network card, and the disk goes through
QEMU's `blkreplay` driver, so that disk reads complete at the same instruction in both runs. Extra
QEMU flags (`QEMU_FLAGS` or after the script) must be the same for both.
