# Debugging

## Build profiles

`make all` builds the test image in `bin/` and `build/`; `make test` also builds
the debug and release images. `make PROFILE=debug all` and `make PROFILE=release all`
keep their images and objects separate in `out/debug/` and `out/release/`.
`./qemu.sh` starts the debug image; `PROFILE=release ./qemu.sh` runs the release image.

Debug and test images expose test-only syscalls 26 and 27 and diagnostic I/O ports
0xE9 and 0xF4. Only release images are intended for real hardware. Release has no
test-only syscall handlers: they, like any unknown syscall number, return `-ENOSYS`.

Debug and test images also check the kernel heap. `kfree` fills freed memory with 0x6B
and `kmalloc` fills the rest of an allocation's last block, after the size it was asked
for, with 0xCC. A free that finds the 0xCC bytes changed panics with "heap: write past
the end", and an allocation that finds the 0x6B bytes of a freed block changed panics with
"heap: write after free". A free of a pointer that doesn't start an allocation logs a
warning and frees nothing. The checks cost time: each program start and exit checks and
fills about 4 MiB of page tables, and each program load does the same for the file's
buffer, all with interrupts off, so timer ticks and keys come late (most of all under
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
`kernel/boot/grub.cfg.in`):

```
multiboot /boot/kernel.bin loglevel=debug
```

QEMU's own Multiboot loader passes `-append` (the disk still holds the programs):

```sh
qemu-system-i386 -m 128 -drive file=bin/os.bin,format=raw,index=0 -kernel bin/kernel.bin -append loglevel=debug
```

Every word of the command line is read; words other than `loglevel=` and `initcall_debug` are ignored. A `loglevel=`
with any other value is ignored and logs a warning; the last valid `loglevel=` wins, and without
one the build's level stays. The kernel keeps the first 127 bytes, and a byte that isn't printable
ASCII (a tab, a newline, UTF-8) ends the line there too; the word such a cut goes through is
dropped, along with everything after it, and the cut is logged. The ring still keeps every
level, and debug lines exist only in builds that compile them in (not release). The boot sector
path has no command line.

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
| `rx-tasks` | every task: id, process id, saved `eip`, runnable or sleeping, program path; `*` marks the current one |
| `rx-current` | the current task, the process that has the keyboard, the CPU's ring and `eip` |
| `rx-pagewalk <address>` | the page directory and page table entries for a virtual address under the current CR3, with their flags |
| `rx-log [n]` | the newest `n` lines (default 10) of the kernel log ring |
| `rx-syscalls [<number>\|off]` | each syscall as it is called, with its name, its argument registers in hex and the calling program; `rx-syscalls 13` only syscall 13, `off` stops it |

The shell asks for a key in a loop (syscall 2), so a trace of every syscall is busy while it waits.
`.vscode/launch.json` is meant to do the same from VS Code (C/C++ extension): it runs `make debug`
first and sources the script after connecting. It hasn't been tried in VS Code yet.

## Faults

`make debug-faults` boots the current profile's image (`PROFILE=debug` for the debug one) under TCG
with `-d int,cpu_reset -no-reboot` and writes QEMU's log to `build/qemu.log`
(`out/<profile>/build/qemu.log`). Every exception and interrupt is there with the registers, and a
triple fault ends QEMU instead of rebooting, so the last `check_exception` lines are the ones that
killed it. Every interrupt and syscall adds a register dump: while the shell waits for keys the log
grows by about 100 MB a second, so stop QEMU soon after the fault.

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
