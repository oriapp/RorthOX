# Changelog

What changed in RorthOX, newest first. Each section is one batch of work; the short hash is the last code commit of it.
There are no tagged releases. `git log` has the rest.

## v0.11.0: File dates (2026-12-21)

- Files and directories the kernel makes get their FAT creation, modified and access dates and times from the CMOS
  clock, and writing to a file updates its modified and access times. Reads, renames and moves leave the times alone.
  If the clock can't be read, the date stays 1980-01-01 00:00. The image build keeps its fixed dates, so it stays
  reproducible. `fat-time` and `file-dates` test it.
- The shell's prompt shows the current directory (`0:/bin> `); a long one is shortened from the left.
- The `Codename Spectrum` line is gone and the banner shows `RorthOX v0.11.0`.
- 176 tests now. Sizes are unchanged: `kernel.bin` 138,060 bytes (test), `os.bin` 16,879,616, ISO 5,261,312.

## Follow-ups to the shell batch (2026-12-21)

- Syscalls 6 (`process_load_start`) and 7 (`invoke_system_command`) give the keyboard to the new program only when the
  caller has it, like `spawn`, and none of the three hands it on from a caller that has a kill pending.
- `0:/bin` is read-only in the image the build makes (old images still read). Syscall 13 now refuses to create a file
  in a read-only directory with `-ERDONLY`, like 20 to 23 and 25 already did. `bin-readonly` checks it.
- The nightly `flake` job is no longer cancelled by a newer push on `features`.
- `./configure.sh` checks the tools the OS build and the tests need (`make`, `gcc`, `python3` with kconfiglib 14, `nasm`,
  mtools, `fsck.fat`, QEMU) before it downloads anything, and prints one `missing:` line and the `apt-get` command.
  `--check` only checks; `--toolchain-only` builds the cross compiler without the OS tool check (the CI image uses it);
  an unknown argument exits 2. `configure-check` tests it.
- 174 tests now. Sizes are unchanged: `kernel.bin` 138,060 bytes (test) and 113,452 (release), `os.bin` 16,879,616,
  ISO 5,261,312.

## Shell and nice things (2026-12-20, 235b62b)

- The boot area grew to 511 sectors (261,632 bytes) and the boot sector reads the kernel in several ATA commands. A drive
  error stops the boot with `BE` on the screen. Images with the earlier layouts still read (`old-image-read` checks the 256-reserved-sector one).
- The shell recalls earlier lines with Up and Down, and completes commands and paths with Tab.
- Each process has a current directory (`chdir` 35, `getcwd` 36; the shell's `cd` and `pwd`) and the file syscalls take
  relative paths, `.` and `..` and a trailing `/`. A file used as a directory gives `-ENOTDIR`.
- Each process has an environment (`get_environment` 37, `getenv`/`setenv` in the library). The shell searches `PATH`
  (`0:/bin/;0:/`), expands `$NAME` and has `set`.
- Processes have pids. `getpid` (38) and `spawn` (39) start a program and return its pid, `wait` (40) collects its
  exit status (what it passed to `exit`, `-EPERM` after a pledge kill, `-EFAULT` after a CPU exception). The shell runs
  programs with `spawn` and `wait`, prints a status other than 0, and starts a command ending in `&` in the background.
- Errors say what went wrong: a user pointer the process doesn't own gives `-EFAULT` instead of `-EINVARG`, and nine
  codes are new (17 to 25): `-ENOTDIR`, `-ECHILD`, `-EFAULT`, `-ERANGE`, `-EEXIST`, `-EISDIR`, `-ENOTEMPTY`, `-ESRCH`
  and `-EINTR`.
- `0:/bin` holds `ls`, `cat`, `echo`, `clear`, `rm`, `mv`, `mkdir`, `rmdir`, `date`, `uptime`, `ps`, `edit` and `worm`, all read-only.
- Four virtual consoles, Alt+F1 to Alt+F4, each with its own screen, cursor and keyboard owner and a shell of its own.
- `process_list` (41) and `ps` list the processes with their parent, console and state.
- Ctrl+letter gives a control code, Ctrl+C ends the program in front, and `kill` (42, also a shell built-in) ends any
  process except a console's shell, with status `-EINTR`.
- Two programs for fun: `edit`, a small text editor, and `worm`.
- The ATA driver moves sector data with `rep insw` and `rep outsw`, and waits for IRQ 14 before each data block so other
  tasks keep running during a long transfer.
- Nightly fixes: a test walked 200+ instructions through code that `-O2` inlines (the test was wrong, the kernel was
  fine), and a PS/2 fuzz crash in the LED code is fixed and kept as a corpus case. Host tests that sized their program
  buffers at 64 KiB now use the program window.
- 172 tests. The kernel is 138,060 bytes in the test profile and 113,452 in release (of 261,632 reserved). 43 syscalls
  (39 in release).

## Devices: keyboard, clock, interrupt-driven disk, blocking kernel (2026-12-18, dcc79fc)

- The keypad works with Num Lock off (arrows, Home, End and the rest) and with it on (digits). Lock keys toggle once per
  press instead of once per make code.
- Caps, Num and Scroll Lock drive the keyboard LEDs (command 0xED, with the ACK and RESEND handling).
- New syscalls: 32 `get_time` reads the CMOS clock (with a bounded read that copes with an update in progress),
  33 `getkey_wait` sleeps until a key arrives, and 34 `irq_counts` returns the per-IRQ counters (the kernel also counts
  and ignores spurious IRQ 7 and 15). The shell now sleeps in `getkey_wait`, so the CPU halts at the prompt.
- The disk uses IRQ 14. A wait that finds the drive busy blocks its task with a deadline, other tasks run, and a timeout
  is logged.
- Every task has its own kernel stack, with a canary band at the bottom. A smashed guard ends in a panic that names the
  stack overflow.
- A task can block inside the kernel and resume later, on a FIFO wait queue. `fs_lock` serialises filesystem access, so one
  task's disk wait no longer stops the others.
- `rx-irqs` in the gdb script and an `irqs:` line in the panic report; fuzz targets for the PS/2 and RTC code.
- 148 tests. The kernel is 121,672 bytes in the test profile and 101,160 in release (of 130,560 reserved).

## Syscall fuzzing, static analysis and the stack protector (2026-12-18, d6b3be8)

- The kernel builds with `-fstack-protector-strong` in every profile. A smashed canary ends in the panic report.
  `stack_guard_init` runs before `kernel_main`; the test and debug profiles get a syscall (31, `debug_fault`) that
  smashes a canary on purpose.
- The release profile builds at `-O2`; test and debug stay at `-O0`. The level is a Kconfig choice.
- `-Wextra` and a stricter warning list apply to the kernel and the programs, with every finding fixed. One flag list
  serves both.
- `make analyze` runs cppcheck and clang-tidy over the compile commands. A test runs the same check.
- `make fuzz` runs a libFuzzer harness (one per call, chosen with `FUZZ_TARGET`) for the FAT16 driver, the ELF loader and the path parsers. Every crash they
  found stays as a regression case that `make test` replays.
- A guest program (`sysfuzz`) calls every syscall with arguments taken from the syscall table's types; a test checks
  that the kernel survives.
- The style of changed C lines is checked (`.clang-format`, `.editorconfig`, `scripts/check-format.sh`).
- The README is now an overview. Details moved to `docs/` (boot, memory, processes, filesystem, testing, development).
- 137 tests.

## Build system (2026-12-17, f283caf)

- The kernel area grew to 255 sectors (130,560 bytes). Old images still read.
- Kbuild files list the kernel objects and programs; Kconfig selects the test, debug and release profiles
  (`make PROFILE=release all`, output in `out/release/`). Device and filesystem setup runs through initcalls.
- The syscall table carries argument types and a category per call. `include/rorthox/abi.lock` locks numbers, names and
  types, and `status.h` and the error names are written from one table.
- New syscalls: 29 `trace` (with `strace.elf`, debug and test profiles) and 30 `pledge`, which narrows the categories a
  program may call. 64-bit arguments are passed as two words.
- Tests no longer depend on the clock for screen waits, and a failed test runner says why.

## Syscall ABI (2026-12-17, c62d44f)

- Syscall arguments travel in registers (`ebx`, `ecx`, `edx`, `esi`, `edi`, `ebp`); handlers take a `struct syscall_args`.
- An unknown or removed syscall number returns `-ENOSYS`.
- `exit` takes a status that the kernel keeps.
- A program's output through the debug syscall can no longer pass for a kernel protocol line.
- Dead code removed (`cas`, unused IDT helpers, commented-out blocks).

## Debugging and observability (2026-12-16, 1b69f26)

- Three build profiles: debug, test and release. Runtime asserts, and the IDT is set up before the heap.
- COM1 serial console, a kernel log with levels and a 16 KiB ring, and a `loglevel=` boot argument.
- A panic report with registers, the decoded fault, the task and a backtrace; `symbolize` turns it into function names.
- Freed heap blocks are poisoned and block canaries are checked.
- `make debug` starts gdb with `rx-*` commands; `make replay-record` and `make replay` record and replay a run.
- Syscall 28 (`klog_read`) and `dmesg.elf` read the log from a program.

## Design cleanup (2026-12-02, 841a573)

- One table for the syscall numbers; handlers are typed and dispatch from one table. The stdlib stubs, the prototypes and
  `docs/syscalls.md` are built from it.
- User pointers travel as a struct. A syscall's result goes back through the saved frame.
- `ERR_PTR`, `PTR_ERR` and `IS_ERR` replace the older error macros. `gdt_init` and `tss_init` are called from
  `kernel_main`; filesystem tables are `const`.
- `docs/design.md` describes the choices.

## Test quality (2026-12-02, a83cf47)

- Tests report through a debug-port protocol (`# ready shell`, `# end <path>`, TAP lines) instead of reading the
  screen. Test programs have a `tap.h`; `scripts/qemu-lib.sh` has the shared helpers.
- Checks of wording, README text, line numbers and exact sizes are gone from the tests.
- Syscalls 26 (debug write) and 27 (debug exit) exist for the tests.

## Filesystem (2026-12-01, e303cf8)

- New image layout: 2 KiB clusters and 512 root entries. Old images still read.
- A FAT sector cache, read and write cursors, VFAT long names (ASCII), alias generation, directory growth.
- Syscalls 20 `unlink`, 21 `rename`, 22 `mkdir`, 23 `rmdir`, 24 `readdir`, 25 `open_long`.
- The FAT16 driver builds with `-Os` to keep the kernel inside the boot area.
- Tests: a host model of the image, `fsck.fat` on results, and a seeded random file-operation test.

## Robustness (2026-11-15, 6cf5d85)

- The shell frees its command lists and refuses more than 32 words.
- `paging_set` maps a whole range or nothing; page 0 is unmapped in every page directory, so a kernel NULL access faults.
- A program file above 8 MiB is refused; each program gets an 8 MiB allocation budget.
- Each task has its own x87 and SSE state; the kernel C is built without floating-point instructions.
- Bounded RTC formatting. The test runner's cancellation and timeout work while a test is still starting.

## CI (2026-11-14, a4e03e9)

- CI builds once and runs the tests in four shards inside one pinned build image, with KVM where the runner has it and
  TCG otherwise.
- Test selection from the changed paths, JUnit and job summaries, and failing tests named in the annotations.
- A nightly workflow: full runs on TCG and KVM, a flake hunt, and KVM/TCG parity.
- `make test` runs as many tests at once as there are CPUs.

## Process memory isolation (2026-11-06, 753caa8)

- Pages handed to a program are fully cleared first.
- Kernel and task page directories map everything supervisor-only; a program gets user pages only for its own image,
  stack and live allocations.
- Supervisor write protection (CR0.WP) is on, on both boot paths.
- Syscall 19 returns the delivered timer ticks.

## Writing files (2026-11-03, c18dc21)

- ATA sector writes with cache flush, and FAT16 file creation, truncation and writing in a fixed, flushed order.
- File syscalls 13 to 18: open, read, write, seek, stat, close, with per-process handles.
- `shell.elf` and `blank.elf` are read-only in the image.

## Sleeping (2026-10-17, 470785d)

- Syscall 12 puts only the calling program to sleep. When every task sleeps, the kernel halts the CPU until the next tick.

## Keyboard (2026-10-17, 2c44761)

- Num Lock, the arrow, Home, End, Delete and similar keys, and line editing in the shell.
- Syscall 11 moves the cursor.

## Program lookup (2026-10-17, 0868106)

- A bare program name is searched in `0:/` then `0:/bin/` (`PROGRAM_SEARCH_PATHS` in `config.mk`).

## Review fixes (2026-10-17, c27dce9)

- Every syscall argument is read through a checked copy.
- The IRQ and exception gates and the TSS descriptor are DPL 0, so ring 3 can't enter them with `int`.
- The keyboard queue drops new keys when it is full. The panic screen lost its placeholders.
- New tests: the panic report for a kernel page fault, a long string cut at a page edge, a freed stack pointer in
  every syscall.

## README (2026-10-16, fa08be4)

- The README, with screenshots.

## GRUB boot (2026-10-16, 504234f)

- A second boot path: a separate Multiboot entry and `make iso` build a GRUB ISO. A test boots it; CI builds and tests it.

## Small fixes and the GPL banner (2026-10-16, 3c8b78b)

- Each scancode is read once (a lost-key bug). The timer lives in the PIT driver.
- Shift gives its symbols and the keypad works. The boot banner shows the GPL copyright.
- The unused `libc/` tree and the old prototypes were removed.

## Checked arguments (2026-10-16, fe91a8f)

- Raw programs outside the load window are refused, the argument destination of syscall 8 is validated, and command
  argument lists are bounded and copied.

## Formatting, TSS and panic fixes (2026-10-15, ce2a7c4)

- Bounded formatting and hex output, the TSS layout and limits, 256 interrupt vectors, and a panic screen that shows
  the reason and source location.

## Terminal, ELF and stdlib fixes (2026-10-15, 1632153)

- ELF segments are backed by owned memory; backspace works across rows; the full 25-row screen scrolls.
- Bad scancodes are rejected; `printc` takes colours as integers; `strtok` restarts for a new string; `readline`
  ignores backspace at the start of a line.

## FAT16 and disk fixes (2026-10-11, 37fe267)

- ATA status is checked and stream reads loop; invalid FAT chain entries are refused; reads advance and stop at the end
  of the file; lookup and seek bounds are fixed; failed subdirectory loads are unwound.

## Fault handling (2026-10-11, 8873497)

- `.bss` is cleared before C runs; the IDT load keeps `ebx`; saved task flags are restored.
- A fault in a user program ends only that program.

## Leaks and unwinding (2026-10-11, 1c76a9b)

- Failed program loads, ELF loads and file opens release what they took; terminated processes are freed; the task list
  removal works.

## Boundary checks (2026-10-10, 79a5b8a)

- Program names that don't fit the load path are refused, `print` stops when its string copy fails, and boot stops
  when the paging allocation fails.

## First cleanup (2026-10-10, a0e30be)

- A pinned i686-elf toolchain from `configure.sh`; the disk image is built with mtools; LF line endings.
- GPL-2.0 added. The project is named RorthOX throughout; build values moved into `config.mk`.
- Both PICs are remapped with the right end-of-interrupt, `PANIC` halts for good, and heap requests and frees are checked.
- The kernel loads up to 199 sectors. A headless QEMU smoke test and `make test` were added, and CI builds and tests.

## Before 2026-10

First version, 2022-2023.
