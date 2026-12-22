# RorthOX

RorthOX is my hobby operating system for 32-bit x86, written in C (gnu99, freestanding) and NASM. It boots from its
own boot sector or through GRUB and runs a small shell and user programs in ring 3, with paging, a FAT16 disk that
programs can read and write, ELF loading, preemptive task switching and `int 0x80` syscalls. It's a learning project: small and
readable comes first, and it runs in QEMU (it has never been tried on real hardware).

![The shell after boot, running blank.elf with two arguments](docs/images/blank-run.png)

| Boot | Kernel panic (here: no `shell.elf` on the disk) |
|---|---|
| ![RorthOX after boot](docs/images/boot.png) | ![The panic screen](docs/images/panic.png) |

![The GRUB menu when booting the ISO with ./qemu.sh --iso](docs/images/grub-menu.png)
## What works

Everything in this list is checked by `make test` or was run in QEMU. Each point links to the file that describes it.

- **Boot:** my own boot sector or a BIOS GRUB ISO, into the same kernel ([boot](docs/boot.md)).
- **CPU setup:** GDT, TSS, IDT, remapped PICs, a 100 Hz PIT and the FPU/SSE state ([boot](docs/boot.md#what-works)).
- **Exceptions:** a fault in a user program ends only that program; a kernel fault stops the machine with a panic screen and report ([processes](docs/processes.md#what-works)).
- **Memory:** a kernel heap built from the firmware's memory map (all usable RAM above 6 MiB, up to 4 GiB), one page directory per process, an 8 MiB allocation budget per process, and user pages that can reach only their own memory ([memory](docs/memory.md)).
- **Disk and FAT16:** ATA PIO reads and writes, long names, subdirectories, and creating, writing, removing and renaming files and directories in a fixed, flushed order ([filesystem](docs/filesystem.md)).
- **Programs and tasks:** ELF32 and flat programs in ring 3, 16 process slots, round-robin switching, per-task x87/SSE state and `sleep` ([processes](docs/processes.md)).
- **Syscalls:** 43 calls, numbered 0 to 42 (39 in the release profile) through `int 0x80` with checked user copies, and a pledge-style filter ([processes](docs/processes.md#syscalls), [syscall reference](docs/syscalls.md)).
- **Console and keyboard:** VGA text on four consoles (Alt+F1 to Alt+F4, a shell on each), a kernel `printf`, a PS/2 keyboard with lock keys and a keypad that works with Num Lock on or off, and a shell with line editing, history and Tab completion ([processes](docs/processes.md#consoles), [devices](docs/devices.md#keyboard)).
- **Shell and programs:** a current directory with relative paths, an environment with `PATH`, `spawn`/`wait` with exit statuses, background jobs (`&`), `ps`, Ctrl+C and `kill`, and the programs in the read-only `0:/bin` (`ls`, `cat`, `echo`, `clear`, `rm`, `mv`, `mkdir`, `rmdir`, `date`, `uptime`, `ps`, `edit`, `worm`) ([processes](docs/processes.md)).
- **Program lookup:** the shell searches the directories in `PATH` (and tries `.elf`); syscalls 6 and 7 search `PROGRAM_SEARCH_PATHS` ([processes](docs/processes.md#program-lookup)).

## Documentation

| File | What's in it |
|---|---|
| [docs/boot.md](docs/boot.md) | boot flow, disk image, booting through GRUB |
| [docs/memory.md](docs/memory.md) | memory map, heap, paging, process memory limits |
| [docs/processes.md](docs/processes.md) | subsystems, syscalls and pledge, sleeping, program lookup, keyboard, console |
| [docs/devices.md](docs/devices.md) | what the keyboard driver gives programs: lock keys, the keypad, key codes |
| [docs/filesystem.md](docs/filesystem.md) | file syscalls, directory listing, the write order and its limits |
| [docs/testing.md](docs/testing.md) | the test protocol, the tests, the nightly run, the CI image |
| [docs/build.md](docs/build.md) | build sources, warnings, Kconfig, the syscall table, initcalls, programs |
| [docs/development.md](docs/development.md) | formatting changed C lines and editor settings |
| [docs/debugging.md](docs/debugging.md) | build profiles, kernel log, tracer, gdb, replay |
| [CHANGELOG.md](CHANGELOG.md) | what changed, batch by batch |
| [docs/syscalls.md](docs/syscalls.md), [docs/errors.md](docs/errors.md), [docs/design.md](docs/design.md) | the syscall reference, error codes, design notes |

## Build profiles

The test, debug and release profiles are Kconfig selections: see [build configuration](docs/build.md#kconfig-profiles) and [debugging](docs/debugging.md#build-profiles).

## Building

You need Linux (or WSL on Windows), kconfiglib 14.x, and an i686-elf cross compiler
that `configure.sh` builds for you. The apt line below installs kconfiglib;
[build configuration](docs/build.md) also explains how to unpack it without sudo.

### Linux (Ubuntu 24.04)

```sh
sudo apt-get install -y build-essential bison flex libgmp3-dev libmpc-dev libmpfr-dev texinfo curl xz-utils nasm qemu-system-x86 mtools dosfstools python3 python3-kconfiglib
git clone https://github.com/oriapp/RorthOX.git
cd RorthOX
./configure.sh                            # builds binutils 2.42 + GCC 13.2 into ~/opt/cross
export PATH="$HOME/opt/cross/bin:$PATH"
make all
```

`./configure.sh` stops with one list of every missing tool before it builds anything. `./configure.sh --check` only reports, builds nothing, and also looks for the cross compiler: run it after adding that compiler to `PATH`.
`configure.sh` takes a while the first time. Run again, it sees the installed toolchain and stops (`FORCE=1` rebuilds
it). `CROSS_TARGET=x86_64-elf ./configure.sh` builds a separate 64-bit cross compiler in the same prefix; the kernel still
builds for i686. `make all` gives:

| File | What |
|---|---|
| `bin/boot.bin` | the boot sector (512 bytes) |
| `bin/kernel.bin` | the kernel (138,060 bytes in the test profile, 113,452 in release; the disk reserves 261,632) |
| `bin/os.bin` | the disk image with `shell.elf`, `blank.elf`, `dmesg.elf` and `strace.elf` in the root (the release image has no `strace.elf`) and `ls`, `cat`, `echo`, `clear`, `rm`, `mv`, `mkdir`, `rmdir`, `date`, `uptime`, `ps`, `edit` and `worm` in `bin/` (16,879,616 bytes) |
| `bin/rorthox.iso` | the GRUB ISO, only with `make iso` (5,261,312 bytes) |

Only the FAT16 driver (`kernel/fs/fat/fat16.c`) is compiled with `-Os` to keep the kernel inside the bootloader's reserved area. It still has debug symbols, but optimized code can inline or reorder instructions and variables, so stepping through that driver in GDB may not follow source lines exactly.

`./build.sh` does the same as `make all` and adds `~/opt/cross/bin` to the PATH itself. `./clean.sh` (or
`make clean`) removes the build output, and `./uninstall-config.sh` removes the toolchain again (it asks first and
leaves the apt packages alone).

### GRUB ISO (optional)

The ISO needs a few more packages. Don't install `grub-pc`: the ISO is BIOS-only and doesn't need it.

```sh
sudo apt-get install -y grub-common grub-pc-bin xorriso mtools
make iso                                  # bin/rorthox.iso, and bin/os.bin next to it
```

`./iso.sh` does the same and adds the cross compiler to the PATH. `make all` never needs GRUB. Without the
packages, `make iso` stops with a message that lists the missing tools and the line above.

### Windows

Use WSL 2 with Ubuntu 24.04 and follow the Linux steps inside it:

```sh
wsl -d Ubuntu
```

Clone into the Linux home directory (`~`). QEMU's window needs WSLg (Windows 11); without it, run headless with
`./qemu.sh -display none`.
## Running

```sh
./qemu.sh
```

This builds what changed and boots `bin/os.bin` in QEMU with 128 MiB of RAM. Kernel debug output goes to COM1 and
appears in the terminal, and to port 0xE9 in `out/<profile>/debugcon.log`, with the lines the tests read (see [Testing](#testing)). At the `>` prompt, type a program name with arguments:

```
> blank.elf hello world
```

QEMU uses `bin/os.bin` itself as the disk, so files a program writes stay in it until the image is built again
(`make clean all` gives a fresh one). A plain `make` after a change to the shell, the stdlib, the kernel or the
boot sector builds the image again too, and the written files are gone; a `make` with nothing to do, or one that
only rebuilds a test program, keeps it. Don't run mtools on the image while QEMU has it open. The shell and
`blank.elf` never write; only programs that call the file syscalls do.

Extra QEMU flags go after the script or in `QEMU_FLAGS`, for example without a window:

```sh
./qemu.sh -display none
QEMU_FLAGS="-display none" ./qemu.sh
```

Without the script:

```sh
qemu-system-i386 -m 128 -drive file=bin/os.bin,format=raw,index=0,media=disk -debugcon stdio
```

To boot through GRUB instead, see [Through GRUB](docs/boot.md#through-grub).

### Debugging

```sh
sudo apt-get install -y gdb-multiarch qemu-utils
make debug                                # QEMU stops at the first instruction and waits for gdb
gdb-multiarch -x scripts/gdb/rorthox.gdb  # in a second terminal: symbols, connection, rx-* commands
```

`make debug` boots the debug image under TCG with the gdbstub on `127.0.0.1:1234`. The gdb script adds
`rx-tasks`, `rx-current`, `rx-pagewalk <address>`, `rx-log [n]`, `rx-syscalls`, `rx-kbd`, `rx-irqs`, `rx-ata`, `rx-locks`, `rx-procs` and `rx-consoles`, and
`.vscode/launch.json` is meant to do the same from VS Code (not tried there yet). `make run` boots the debug image without gdb.
`make debug-faults` logs every interrupt, exception and CPU reset to `build/qemu.log`.
`make replay-record` records a whole run (keys included) and `make replay` runs it again, instruction for
instruction, where gdb can also step backwards (`reverse-stepi`). See [debugging](docs/debugging.md).

## Testing

```sh
make test
```

This builds everything and runs every test (`scripts/smoke.sh` plus every `scripts/tests/*.sh`) in parallel; `make smoke` runs only the smoke test. Tests read results from the debug log, not from the screen. The count, the protocol, the runner options, the table of what each test checks, the nightly run and the CI image are in [docs/testing.md](docs/testing.md).

## Project layout

```
kernel/            the kernel (drivers, memory, filesystems, loader, tasks, syscalls)
kernel/arch/arch.h what the portable kernel needs from the CPU
kernel/arch/i686/  i686 entry, GDT, interrupt stubs, TSS and paging
kernel/arch/x86/   PC boot sector, GRUB menu, PIC, PIT, I/O and text consoles
kernel/**/Kbuild   ordered kernel objects and local compiler flags; see docs/build.md
include/rorthox/   shared headers (file types, the time struct, error codes) and the syscall table (syscalls.tbl)
programs/stdlib/   user-space runtime and syscall wrappers
programs/shell/    the shell
programs/blank/    a small program that prints its arguments
programs/dmesg/    prints the kernel log (syscall 28)
programs/ls/, cat/, echo/, clear/, rm/, mv/, mkdir/, rmdir/, date/, uptime/, ps/   small commands in 0:/bin/ (ls colours directories, programs and read-only files)
programs/edit/     a full-screen text editor in 0:/bin/ (edit file)
programs/worm/     a small game in 0:/bin/: steer a worm to its food
programs/*/        test-only programs, used by scripts/tests/ on a copy of the disk image
scripts/           smoke test, test runner, QEMU helpers (qemu-lib.sh), ISO tool check (check-iso-tools.sh)
scripts/gdb/       gdb commands for the kernel (rorthox.gdb); scripts/debug-qemu.sh starts QEMU for gdb
scripts/tests/     the tests; host/ has the host C checks, lib/ the Python and gdbstub helpers
config.mk          shared values: disk layout, addresses, selectors, key codes, program search list, RAM size
Makefile           builds bin/boot.bin, bin/kernel.bin and bin/os.bin; make iso, make test, make smoke
configure.sh       builds the i686-elf or x86_64-elf cross toolchain
build.sh, qemu.sh, clean.sh, uninstall-config.sh   small wrappers
iso.sh             make iso with the cross compiler on the PATH
.vscode/           VS Code debugging through make debug
docs/              subsystem write-ups, build and debugging notes, the syscall reference
```

## Known limitations

RorthOX is not a secure system. Process page permissions and checked syscalls limit memory access, but they do not
isolate every resource or protect against every kernel bug.

- **Tested only in QEMU** (8.2, TCG and hosted KVM). It has never run on real hardware.

The rest of the limits are with the subsystem they belong to:

- [Boot and GRUB](docs/boot.md#known-limitations)
- [Memory and protection](docs/memory.md#known-limitations)
- [Programs, syscalls, keyboard, console, sleeping and the FPU](docs/processes.md#known-limitations), and [program lookup](docs/processes.md#program-lookup)
- [Devices](docs/devices.md#known-limitations)
- [Filesystem and disk writes](docs/filesystem.md#known-limitations)

## Roadmap

Parts that are started but not finished:

- **Real hardware:** never tried.

## Licence

RorthOX is licensed under the GNU General Public License v2.0, see [LICENSE](LICENSE).
Copyright (C) R C N.
