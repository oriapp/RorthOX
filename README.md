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

Everything in this list is checked by `make test` or was run in QEMU.

- **Boot:** a 512-byte boot sector with a FAT16 BPB sets up a flat GDT, enters protected mode and loads the kernel
  with ATA PIO to 1 MiB. The kernel clears its own `.bss` before any C code runs.
- **GRUB boot:** the same `kernel.bin` carries a Multiboot 1 header, and `make iso` builds a BIOS GRUB ISO with a
  one-entry menu. Programs still come from the FAT16 disk image.
- **CPU setup:** GDT with kernel/user code and data segments plus a 104-byte TSS, a 256-vector IDT, both 8259 PICs
  remapped (IRQs at 0x20-0x2F, only timer, keyboard and cascade unmasked), PIT at 100 Hz (divisor 11932, rounded
  up so a tick is never shorter than 10 ms of the nominal clock). The FPU is set up for x87 and SSE: CR0.MP and NE
  on, EM and TS off, CR4.OSFXSR and OSXMMEXCPT on. The kernel needs a CPU with CPUID, an x87 FPU, FXSAVE/FXRSTOR
  and SSE (a Pentium III, an Athlon XP or newer); on an older one it stops at boot with a panic that names the
  missing feature.
- **Exceptions:** a CPU exception in a user program ends only that program and the shell keeps working. An exception
  in kernel code stops the machine with a panic screen showing the reason, `file:line`, the vector and the error
  code (and CR2 for a page fault), and writes a panic report (registers, backtrace, the last kernel log lines) to the
  debug port and COM1. An unmasked x87 error in a program (a division by zero after the program unmasked it in its
  control word, say) is a #MF (vector 16) at the program's next waiting x87 instruction and ends the program the same
  way.
- **Memory:** a block allocator for the kernel heap (100 MiB, 4 KiB blocks) that refuses requests it can't satisfy, and
  one paging directory per process. Each process has an 8 MiB allocation budget, counting every `malloc` and copied
  argument allocation rounded up to 4 KiB. User `malloc` clears every byte of its backing pages, including trailing
  padding. A successful `free` returns its charge to the budget; programs that exit give their memory back.
- **Disk:** ATA PIO (LBA28) with polling and status checks: reads, writes (WRITE SECTORS), FLUSH CACHE, and IDENTIFY
  DEVICE to find out whether and how far the disk can be written.
- **FAT16:** a path parser (`0:/dir/file`), a small VFS and a FAT16 driver with ASCII VFAT long names,
  8.3 aliases, subdirectories and cluster chains. It can create files in existing directories, truncate them, overwrite them in place, append to them and remove them, create and remove directories, and rename and move files and directories.
  Every change goes to the disk in a fixed order with a flush after each step (see
  [Writing files](#writing-files)), and both FAT copies are kept the same.
- **Files from programs:** syscalls 13-18 open, read, write, seek, stat and close files. Each process has its own
  16 handles, which are closed when it exits or faults. Syscall 24 lists directories; 25 opens ASCII long names
  and can grow subdirectories when creating files; 20 removes a file, 21 renames or moves a file or directory, 22 creates a directory and 23 removes an empty one. A file written this way stays on the disk image and can be
  read back after a reboot, and a program copied this way can be run from the shell.
- **Programs:** ELF32 executables up to 8 MiB per file by default (each load segment gets its own zeroed memory, mapped
  writable only when the segment is) and flat binaries up to 1 MiB, loaded at 0x400000 and run in ring 3 with their own
  16 KiB stack. Program page padding is zeroed before the program runs. Checked syscall copies still accept only the requested allocation bytes,
  raw file bytes, ELF segment bytes and the stack, not page padding.
- **Process memory isolation:** ring 3 can access only its own program pages, stack pages and live allocation pages.
  Kernel memory and other processes' backing pages are supervisor-only. Permissions work in 4 KiB pages, so a program
  can access its own zeroed page padding directly, though syscalls reject that padding. CR0.WP is on, so the kernel
  also faults when it writes to a read-only mapping, such as a program's read-only ELF pages. (Syscalls don't write
  through program mappings at all: their copies check the target's permissions first and refuse read-only memory.)
  Page zero (0x0-0xFFF) is not mapped in any page directory. A program that touches it is ended as before; once
  paging is on, a kernel access through a NULL pointer (to an offset below 4 KiB) is a page fault that halts the kernel.
- **Tasks:** 12 process slots, a round-robin task switch on every timer tick, command-line arguments passed to
  `main(argc, argv)`. Programs can use x87, MMX and SSE instructions, and each task has its own copy of those
  registers (`ST0-7`, `XMM0-7`, the control words and `MXCSR`: 512 bytes in the FXSAVE format). A new task starts
  clean (x87 control word 0x037F, `MXCSR` 0x1F80, every register empty and zero). The kernel saves and loads the
  state only when a different task gets the CPU, not on every syscall or interrupt.
- **Sleeping:** a program can call `sleep(milliseconds)` (syscall 12). Only that program blocks: the scheduler skips
  it and the other tasks keep running, and the timer tick wakes it once its deadline has passed. It comes back with
  its registers and stack as they were and gets 0. When every task is asleep, the kernel halts the CPU (`hlt` with
  interrupts on) until a tick makes one due; keys and other interrupts that come in meanwhile go back to the halt.
- **Syscalls:** 29 calls through `int 0x80` (table below), with the number in `eax` and the arguments in `ebx`, `ecx`,
  `edx`, `esi`, `edi` and `ebp`; the result comes back in `eax` and every other register as it was. A number with no
  syscall behind it returns `-ENOSYS` (-15). Every string or
  list a syscall reads from user memory goes through a checked copy: only memory the program owns and has mapped, so
  a bad pointer can't crash the kernel. The call fails instead and the program carries on. A file read or write
  checks the whole buffer before it touches the disk.
- **Console:** 80x25 VGA text with colours, scrolling and backspace across rows, and a kernel `printf`. Programs can
  move the cursor back and forth across rows without changing the text (syscall 11); a move off the visible page is
  refused. Kernel debug output also goes to COM1 (16550) and, in the debug and test profiles, to port 0xE9 (QEMU's `debugcon`). Buffer formatting uses `snprintf` and
  `vsnprintf` with explicit capacities; the boot clock prints `System Time: HH:MM:SS` with leading zeros.
- **Kernel log from programs:** syscall 28 copies whole lines of the kernel log ring to a program, from a cursor it
  keeps, and `dmesg.elf` prints the whole log with it.
- **Keyboard:** PS/2 scancode set 1 with Shift symbols, Caps Lock and the keypad. Num Lock starts on, so the keypad
  types digits right away as before, whatever state the BIOS or GRUB left the keyboard in. The driver keeps track of
  it: with it off, the keypad digits and the decimal point type nothing, while keypad `+ - * /` and Enter still work. The arrows, Home, End, Insert, Delete, Page Up and Page Down arrive as their own key codes,
  0x100-0x109 (`KEY_*` in `config.mk`), whatever the Num Lock state. Print Screen and Pause type nothing.
- **Shell:** reads a line, splits it at spaces and runs the first word as a program (`blank.elf hello world`).
  Commands may have up to 32 words, including the program name; longer commands print the limit and run nothing.
  Command lists are freed after use; running out of memory while parsing runs nothing, not a partial command.
  While typing, Left/Right, Home/End, Backspace and Delete work anywhere in the line; Up, Down, Insert and the page
  keys are ignored. There are no built-in commands.
- **Program lookup:** syscalls 6 and 7 (and so the shell) look a bare program name (no `/` or `:`) up in the
  directories of `PROGRAM_SEARCH_PATHS` in `config.mk`, in order: by default `0:/` and then `0:/bin/`. The first
  directory that has the file wins. Only "not found" moves on to the next directory; a name that is there but can't
  be loaded (a directory, a broken ELF file, an empty or too big raw program) stops the lookup with an error. A name with a `/`
  or `:` is tried once, relative to `0:/` (`bin/x.elf` means `0:/bin/x.elf`; a drive prefix like `0:/x.elf` isn't
  understood). Names can be up to 104 characters, and `argv[0]` is the name as typed, not the full path. The image
  the build makes has no `bin/` directory: `shell.elf`, `blank.elf` and `dmesg.elf` are in the root.
- **User library:** `programs/stdlib` with the syscall wrappers, `malloc`/`free`, `printf`, `strtok`, `itoa`
  and a line reader with the editing keys above (`rorthox_terminal_readline`).

## Architecture

### Boot flow

The default path is my own boot sector:

1. The BIOS loads the boot sector (`kernel/boot/boot.asm`) to 0x7C00.
2. It loads a flat GDT, sets CR0.PE and far-jumps to 32-bit code.
3. It reads the kernel area (sectors 1-255, `RESERVED_SECTORS - 1`) from the primary ATA disk with PIO to 0x100000
   with one READ SECTORS command (its sector count register is 8 bits, and 0 would mean 256, so the loader asks for at most 255), and jumps there.
4. `_start` (`kernel/kernel.asm`) loads the data segments, sets the stack to 0x200000, turns on A20 (port 0x92),
   clears `.bss`, remaps and masks both PICs and calls `kernel_main`.
5. `kernel_main` (`kernel/kernel.c`) sets up the terminal, GDT, IDT and kernel heap,
   runs the initcalls (PIT, filesystems, keyboard, disk, see [docs/build.md](docs/build.md#initcalls)), sets up the
   TSS and paging, checks the CPU and sets up the FPU (`fpu_init`), loads `0:/shell.elf` and drops into ring 3 with
   `iret`.

Interrupts stay off while the kernel runs. They are on only in user mode (`task_return` sets EFLAGS.IF), so every
timer tick, key press and syscall enters the kernel from ring 3. The one exception is the idle loop in `task_next`:
when every task sleeps, it runs `sti; hlt; cli` (`IRQ_ON_AND_PAUSE`) in ring 0 and looks for a runnable task again
after each return. An interrupt that arrives there comes from ring 0, so the kernel saves no task state for it and
keeps its own page directory: the timer tick only counts and wakes sleepers, and the loop picks the next task itself.

The second path is GRUB (`make iso`, `./qemu.sh --iso`):

1. BIOS GRUB 2 boots from the CD and shows a menu with one entry and a 5-second timeout
   (`kernel/boot/grub.cfg.in`). The entry runs `multiboot /boot/kernel.bin`.
2. `kernel.bin` is still a flat binary. Its Multiboot 1 header (in `kernel/kernel.asm`, inside the first 8 KiB,
   checked by the linker script) uses the address fields, so GRUB loads the whole file at 0x100000, zeroes up to
   the end of `.bss` and jumps to `multiboot_entry`.
3. `multiboot_entry` checks the magic value in EAX, loads its own copy of the flat GDT, far-jumps to the kernel
   code segment, loads the data segments and sets the stack to 0x200000.
4. It then jumps to `kernel_boot_init`, the point in `_start` right after the A20 write (GRUB already turned A20
   on). From there both paths run the same code: clear `.bss`, set up the PICs, `kernel_main`.

The ISO holds only GRUB, `kernel.bin` and `grub.cfg`. Programs still come from the FAT16 disk `bin/os.bin`, which
has to be attached as the primary ATA disk. Of the Multiboot information GRUB passes in EBX the kernel reads only
the command line, for `loglevel=` (see `docs/debugging.md`).

### Memory map

Addresses below are physical unless marked virtual. The kernel directory has a supervisor-writable identity map of
all 4 GiB except page zero, which is not mapped in any directory. Each process owns a separate directory and page
tables with the same supervisor defaults, overlaid with
user mappings only for its program, stack and live allocations. User access requires permission in both the directory
entry and the individual page entry. Freeing an allocation restores supervisor-writable identity pages before reuse;
it does not leave holes in the kernel mappings needed during entry and return.

| Address | What |
|---|---|
| 0x0-0xFFF | not mapped (virtual), so a NULL access is a page fault |
| 0x7C00 | boot sector |
| 0x7E00-0xE1FF | kernel heap block table (one byte per 4 KiB block) |
| 0xB8000 | VGA text screen |
| 0x100000-0x119B67 | kernel image (`kernel.bin`, test and debug profiles, 105,320 bytes; release 93,000; the disk reserves 130,560) |
| 0x11A000-0x13943F | kernel `.bss` (test and debug profiles) |
| below 0x200000 | kernel boot stack (top 0x200000) |
| 0x3FB000-0x3FEFFF | user stack (virtual, 16 KiB, top 0x3FF000) |
| 0x400000-0x4FFFFF | user program load window (virtual) |
| 0x500000-0x5FFFFF | kernel stack for interrupts from ring 3 (TSS `esp0` = 0x600000); the idle loop runs on it too, there is no separate idle stack |
| 0x01000000-0x073FFFFF | kernel heap (100 MiB), so the machine needs 128 MiB of RAM |

The values shared between C, NASM, the linker scripts and the shell scripts live in one place, `config.mk`: among
others the codes of the special keys (`KEY_UP` = 0x100 to `KEY_PAGE_DOWN` = 0x109). It also
holds the program search list, `PROGRAM_SEARCH_PATHS`: 1 to 4 directory prefixes such as `0:/` or `0:/bin/`
(`0:/`, then simple directory names, each ending in `/`; disk 0 is the only disk). The build stops on anything else.

| Config key | Default | Constraint |
|---|---:|---|
| `PROCESS_HEAP_LIMIT_BYTES` | 8 MiB | Positive 4 KiB multiple no larger than the 100 MiB kernel heap; limits page-rounded process allocations, including copied arguments (not total process memory). |
| `ELF_FILE_LIMIT_BYTES` | 8 MiB | Positive 4 KiB multiple no larger than the 100 MiB kernel heap; limits the ELF file buffer (not aggregate process memory). |

### Disk image

`bin/os.bin` has a boot sector, a kernel area of 255 sectors (130,560 bytes), then FAT16 metadata and data. Its exact
length is 16,879,616 bytes (32,968 sectors); the geometry comes from `config.mk`:

| Sectors | What |
|---|---|
| 0 | boot sector with the BPB |
| 1-255 | kernel area (`kernel.bin`; the build fails if it doesn't fit) |
| 256–287 / 288–319 | FAT 1 and FAT 2 (32 sectors each) |
| 320–351 | root directory (512 entries, including the volume label) |
| 352–32967 | data (8,154 clusters of 2 KiB) |

The build copies `shell.elf`, `blank.elf` and `dmesg.elf` into the root directory with mtools, so no root access is needed,
and marks them read-only: opening them for writing or appending returns `-ERDONLY`. To replace one in an image,
clear the flag first (`mattrib -i bin/os.bin -r ::shell.elf`).

The root has 511 file slots after its volume-label entry; unlike subdirectories it cannot grow. Each file
uses whole 2 KiB clusters (numbers 2–8,155). The BPB and image length agree; the kernel still checks the
actual drive capacity through IDENTIFY before allocating clusters. On this default image, writing past the
remaining 2 KiB clusters returns `-ENOSPC` (earlier images reached this limit in 64 KiB steps); the
2 GiB - 1 `-EFBIG` limit is unchanged. Existing FAT16 images with the earlier
64 KiB-cluster, 64-root-entry layout can still be read. An old image holds its own old kernel in sectors 1-199,
so don't boot from it: boot this kernel from the GRUB ISO with the old image as drive 0, e.g.
`qemu-system-i386 -m 128 -drive file=old.img,format=raw,index=0 -cdrom bin/rorthox.iso -boot d`.
Building a new image does not convert an old image or alter the kernel's BPB-based reader.

### Subsystems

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
| `kernel/task` | tasks, processes, switching to ring 3, sleeping tasks and the idle loop |
| `kernel/isr80h` | the syscalls (file syscalls in `file.c`) |
| `kernel/keyboard` | keyboard queue and the PS/2 driver |
| `kernel/time/rtc` | CMOS clock read at boot ("System Time"); bounded time-string helpers return allocated strings, or NULL on failure |
| `include/rorthox` | headers shared by the kernel and programs: file modes, the stat struct, error codes |

### Syscalls

The syscall numbers, user functions and results are in [the syscall reference](docs/syscalls.md).
The user library wraps `int 0x80`; calls preserve the program's x87, MMX and SSE registers.
To add a syscall, append one row to `include/rorthox/syscalls.tbl`, implement its
`SYSCALL_DEFINEn` handler and add a behavioural test. Run `make syscall-docs` to
refresh the reference. [docs/design.md](docs/design.md) explains the idioms behind it.

#### Pledge

A program can give up whole groups of calls with `rorthox_pledge(promises)` (syscall 30). It follows
OpenBSD's [pledge(2)](https://man.openbsd.org/pledge.2): the set only ever shrinks. Every call in
[the syscall reference](docs/syscalls.md) has one category, the Category column of
`include/rorthox/syscalls.tbl`:

| Category | Calls |
| --- | --- |
| `stdio` | sum, print, getkey, putchar, malloc, free, get_program_arguments, printc, sleep, read, write, seek, stat, close, get_ticks |
| `rpath` | open (READ), open_long (READ), readdir |
| `wpath` | no call of its own: opening a file for WRITE or APPEND |
| `cpath` | unlink, rename, mkdir, rmdir |
| `proc` | process_load_start, invoke_system_command |
| `tty` | terminal_move_cursor |
| `klog` | klog_read |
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

`sleep` takes milliseconds, not seconds like POSIX `sleep`. The kernel turns them into timer ticks:
`ceil(ms / 10) + 2` at 100 Hz. The two extra ticks cover a tick that may already be pending when the sleep starts
and the partial tick that is running, so the whole ticks that follow add up to at least the time asked for, counted
in ticks as they arrive. `sleep(1)` therefore waits 3 ticks and `sleep(1000)` 102.

`rorthox_get_ticks()` counts delivered PIT ticks since boot, nominally 100 Hz, not wall-clock time. It wraps
modulo 2^32; use unsigned subtraction (`uint32_t elapsed = now - start`) for bounded intervals. Every value is
valid, including values with the high bit set: this call does not return errors.

### Files

The file types and constants are declared in `include/rorthox/file.h` (programs get it through `rorthox.h`), the error codes
in `include/rorthox/status.h` ([the list](docs/errors.md)). Errors come back as negative numbers.

- **Open paths (syscall 13)** are absolute and start with `0:/` (`0:/NOTES.TXT`, `0:/DIR/A.TXT`), up to 107 characters. Every part is
  an ASCII 8.3 name: 1-8 characters, optionally a dot and 1-3 more, printable ASCII without spaces or
  `" * + , : ; < = > ? [ \ ] |`. Lower case is fine: names are matched without regard to case, and new files are
  stored in upper case. Anything else is `-EINVARG` before the disk is touched.
- **Extended open (syscall 25)** takes the same modes, but accepts absolute `0:/` paths of up to 259 characters
  (260 bytes including NUL), with components of 1-255 characters. It uses the ASCII name rules described under
  [Listing directories](#listing-directories), except that root and all other directories are refused in every mode.
  Matching ignores ASCII case. Creation preserves spelling in an LFN where needed and assigns a unique 8.3 alias;
  syscall 13 can reopen the file through that alias. Handles work with the same calls 14-18.
- **Modes (13 and 25):** `RORTHOX_FILE_READ` (0) opens an existing file for reading. `RORTHOX_FILE_WRITE` (1) creates the file
  or truncates it to 0 bytes. `RORTHOX_FILE_APPEND` (2) creates the file or keeps it, and every write goes to the
  current end of the file, wherever the position is. A handle either reads or writes: reading from a write handle,
  or writing to a read handle, gives `-EBADF`.
- **Handles** are 1 to 16, per process. 0 is never a handle; there's no stdin or stdout. The lowest free number is
  used, a 17th open gives `-EMFILE` (and truncates nothing), and a child process doesn't inherit its parent's
  handles. When a process exits or is ended by a fault, the kernel closes everything it left open.
- **Open-25 error order:** the mode and the bounded user-path copy come first. Bad pointers
  or an unterminated 260-byte path give `-EINVARG` even with all handles in use. Then a handle is reserved: the 17th
  open gives `-EMFILE` for either a valid or a malformed copied path. With a free handle, complete path syntax is
  checked before filesystem lookup. A failed open releases its reserved slot and never truncates on `-EMFILE`.
- **Unlink (syscall 20)** takes the same paths as 25 and removes one file, by its long name or its 8.3 alias, with
  its long-name records, and frees its clusters in both FATs. It refuses a directory or the root (`-EINVARG`), a
  read-only file or a file in a read-only directory (`-ERDONLY`), and a file that is open through any handle of any
  process, by either name (`-EISTKN`); the volume label is not a file (`-ENOENT`). A file whose long-name records
  are damaged or not ASCII is `-EIO`. Error order: a bad pointer or an unterminated 260-byte path is `-EINVARG`, then
  the path syntax (`.` and `..` are never names), then the lookup and the checks above, then the disk.
- **Mkdir (syscall 22)** takes the same paths as 25 and creates one directory (never missing parents), with a long
  name and an 8.3 alias chosen like 25 does for files, attribute 0x10, size 0, and one zeroed cluster that holds
  its `.` and `..` entries. Its parent can grow like with 25 (not the root). A name that exists as a file or a
  directory, by its long name or its alias in any letter case, or whose alias is the volume label's, is `-EISTKN`;
  a missing parent is `-ENOENT`, a file used as a parent `-EIO`, a read-only parent `-ERDONLY`, the root, `.`,
  `..` and other bad paths `-EINVARG`, and no free cluster (or no room for the parent to grow) `-ENOSPC`. Error
  order as for 20: pointer and copy, then path syntax, then the lookup and the checks above, then the disk.
- **Rmdir (syscall 23)** takes the same paths as 25 and removes one empty directory, by its long name or its 8.3
  alias, with its long-name records, and frees all of its clusters in both FATs. Empty means: `.` (the directory
  itself) and `..` (its parent, 0 for the root) in the first two slots and only deleted or free slots after them,
  checked over every slot of the whole chain, also past the end mark. A directory with any other entry (a file, a
  hidden or system file, a subdirectory, a long name with its entry) is `-EISTKN`, and so is one that is open through
  any handle; damaged `.` or `..` entries, long-name records without their entry, a live entry behind the end mark,
  or a broken chain are `-EIO`. A file is `-EINVARG`, and so are the root, `.`, `..` and other bad paths; a missing
  directory or the volume label is `-ENOENT`; a read-only directory or one in a read-only directory is `-ERDONLY`.
  Error order as for 20: pointer and copy, then path syntax, then the lookup and the checks above, then the disk.
- **Rename (syscall 21)** takes two paths like 25, the old name and the complete new name (not a directory to move
  into), and renames or moves one file or directory, by its long name or its 8.3 alias, within the volume. Both
  paths are copied into the kernel before anything is looked up, so a bad second pointer changes nothing. The file's
  or directory's clusters stay where they are; a moved directory's `..` points at its new parent. A new name that
  exists (file or directory, by long name or alias in any letter case) is `-EISTKN`, except when both names lead to
  the same entry: then the call returns 0 and changes nothing, not even the spelling. There is no replacing, no move
  between volumes and no renaming of the root. A directory moved into itself or below itself is `-EINVARG`, and so
  are the root, `.`, `..` and other bad paths on either side; a missing old name or new parent, or the volume label
  as the old name, is `-ENOENT`, and a new name whose alias is the label's is `-EISTKN`; a file used as a parent is
  `-EIO`; a read-only file or directory, one in a read-only directory, or a read-only new parent is `-ERDONLY`; a
  file or directory that is open through any handle is `-EISTKN` (files inside a moved directory may stay open and
  keep working); no room in the new parent (a full root, or growth past 2 MiB) is `-ENOSPC`. Error order: both
  pointers and copies, then the syntax of both paths (with a full kernel heap, `-ENOMEM` can come first), then the lookups and the checks above, then the disk.
  **Rename is not atomic:** if the machine stops or a disk write fails in the middle, the file or directory can be
  left with no name at all (see [Writing files](#writing-files)).
- **Reads and writes** move at most 4096 bytes per call and can return less than asked for, so programs loop.
  The whole buffer the program passes is checked first: if any part of it isn't the program's own memory (or, for a
  read, isn't writable), the call fails with nothing transferred and the position unchanged. A count of 0 does
  nothing and returns 0 (or `-EBADF` for the wrong kind of handle). A successful write has been flushed to the disk
  when the call returns.
- **Seek** only goes to positions from 0 to the file size; anything outside is `-EINVARG`. A write handle can seek
  back and overwrite bytes in place.
- **Stat** works on an open handle, not on a path.
- **Timestamps:** there's no clock behind the filesystem. A new file gets 1980-01-01 00:00 as its creation date, and
  every write or truncate sets the modification and access dates to 1980-01-01 (and sets the archive bit). The
  creation date of an existing file isn't touched.

| Error | Value | When |
|---|---|---|
| `EIO` | -1 | disk error, broken or inconsistent FAT data, a path that goes through a file (`0:/OLD.BIN/X`, also as the parent of a new directory), unlink of a file with a damaged long name, rmdir of a directory with damaged entries, or writing after an earlier write error |
| `EINVARG` | -2 | bad path, mode, origin, pointer or count; a directory (a file for rmdir); a seek outside the file; a rename of a directory into itself or below itself |
| `ENOMEM` | -3 | the kernel heap is full |
| `ERDONLY` | -6 | write or append on a read-only file, creation in a read-only parent through 25 or 22, unlink of a read-only file or rmdir of a read-only directory (or in a read-only directory), rename of a read-only file or directory (or in or into a read-only directory), or the disk can't be written |
| `EISTKN` | -8 | the requested short alias is occupied by a volume label, unlink of a file that is open, mkdir of a name that exists, rmdir of a directory that isn't empty, or rename to a name that exists or of an open file or directory |
| `ENOENT` | -10 | the file (for reading), the old name of a rename or a parent directory doesn't exist |
| `EBADF` | -11 | not an open handle of this process, or the wrong kind of handle |
| `ENOSPC` | -12 | no free 2 KiB cluster left on the default image, a full directory through 13, a full fixed root, or directory growth past 2 MiB through 25, 22 or 21 |
| `EMFILE` | -13 | the process already has 16 open files |
| `EFBIG` | -14 | the file would pass 2 GiB - 1 |

### Listing directories

`rorthox_readdir(path, cursor, out)` accepts `0:/` or an absolute directory path of at most 259 characters
including the prefix (260 bytes with NUL). Components have 1-255 printable ASCII characters, excluding
`" * / : < > ? \ |`; no empty, `.` or `..` components, leading/trailing spaces, trailing dots or trailing slash
except root. Internal spaces, multiple dots and `+ , ; = [ ]` are allowed. Matching ignores ASCII case.

Start at cursor 0 and pass each positive result to the next call. Cursor equal to allocated slots is EOF;
a larger cursor is `-EINVARG`. A cursor inside an LFN run returns its short alias, not a partial name.
Only cursors returned by the previous call are meaningful: a made-up cursor past a directory's end marker (a slot
whose first byte is 0) can list old leftover slots on a foreign or damaged image.
There is no snapshot: restart at 0 after a namespace change. Output is unchanged on errors or EOF, but all
280 output bytes must be owned, writable user memory even at EOF. Missing paths give `-ENOENT`, a file
instead of a directory gives `-EINVARG`, inconsistent metadata or ambiguous lookup gives `-EIO`.

`struct rorthox_dirent` is 280 bytes: 32-bit filesize and FAT attributes at offsets 0 and 4, name[256] at 8,
short_name[13] at 264, and three zero reserved bytes at 277. Every byte is initialized; names are NUL-terminated
and directories have size 0. Hidden/system entries are included; labels, dot entries, deleted slots and orphan
LFNs are not. Malformed or unsupported LFNs fall back to the alias. Nonprintable/OEM alias bytes display as `?`
(including stored first-byte 0x05); NTRes lowercase bits affect ASCII letters only. Such substitutions are not
lookup names. Syscall 13 and program loading still use their existing short-name rules.

Listing scans target data from the cursor, with at most one preceding slot for LFN context. Over a full listing,
target data reads are bounded by the scanned sectors plus a constant per call. Each call still resolves the
ancestors and walks the target FAT chain to count slots and locate its cluster: up to 1,024 clusters at 2 KiB
(or 4,096 at 512 bytes), with no persistent directory cache. With interrupts off, one call can scan about 16 MiB
of directory storage on the supported image, or 128 x 2 MiB along a crafted path, plus FAT-chain work; listing
large/deep directories can delay scheduling and keyboard input.

### Writing files

The disk is driven by polling: IRQ14 stays masked, and every disk write runs inside the syscall with interrupts off.
Before a write changes anything, the kernel checks that both FAT copies are the same (once per boot), that the
file's cluster chain is intact and exactly as long as its size needs, and that there are enough free clusters. If
any check fails, the call returns an error and nothing has been written. A handle checks the chain once and keeps
what it found until another handle changes the file's size or first cluster; the order below is the same either way.

Then a write that grows the file goes to the disk in this order, with a FLUSH CACHE after each step:

| Step | Written | If the machine stops right after it |
|---|---|---|
| 1 | new clusters zero-filled, then the data | the file is unchanged, except bytes overwritten in place (those can be partly written); the new data sits in clusters the FAT still calls free |
| 2 | the new clusters, chained and ended, in FAT 1 | the FAT copies differ; RorthOX refuses every write on the disk until it's repaired |
| 3 | the same in FAT 2 | the file is unchanged; the new chain is lost space that nothing points to |
| 4 | (only if the file already had clusters) its last cluster linked to the new chain, FAT 1 then FAT 2 | between the two the FAT copies differ (as above); after both the file has more clusters than its size needs: it reads fine, but append and write on it return `-EIO`, and opening it with `RORTHOX_FILE_WRITE` frees the whole chain |
| 5 | the directory entry: first cluster, size, date | done; only now does the call return and the position move |

A write that stays inside the file's clusters is steps 1 and 5. A new file is a directory entry with size 0 and no
cluster, written and flushed before any data. Truncating (opening an existing file with `RORTHOX_FILE_WRITE`) first
writes and flushes the entry with size 0 and no cluster, then frees the old clusters in FAT 1 (flush) and FAT 2
(flush). A stop after the entry leaves an empty file and lost clusters; a stop between the two FATs leaves them
different.

`rorthox_open_long` uses the extended backend to create ASCII long names and grow subdirectories.
It reserves the descriptors, alias and directory slots before writing. After any directory
extension is durable in both FATs, it writes and flushes the long records and any replacement end marker, then
writes and flushes the short entry that makes the file live. A stop before that last step may leave orphan long
records, but never a live short entry whose long records have not been flushed. Successful creation leaves the
complete name set on disk; the root still cannot grow. Syscall 13 keeps its existing short-name, no-growth policy.
If a stop leaves orphan long records at the end of a directory, every later create in that directory fails with
`-EIO` (syscall 13 included) until `fsck.fat` repairs the image.

`rorthox_unlink` checks everything (name, attributes, open handles, both FATs, the whole chain) before it writes.
Then it marks the short entry deleted (first byte 0xE5, flush), its long-name records (flush), and frees the chain
in FAT 1 (flush) and FAT 2 (flush). Deleted slots are never set to 0, so entries behind them stay visible. A stop
after the short entry leaves orphan long-name records and lost clusters; a stop after the long-name records, lost
clusters; a stop between the two FATs, FAT copies that differ. In no case is the name still live with its clusters
freed.

`rorthox_rmdir` makes the same checks, and reads every slot of the directory to see that it is empty, before it
writes. Then it removes the directory's entry in the same order as unlink (short entry, long-name records, FAT 1,
FAT 2, each flushed) and frees every cluster of its chain; the directory's own clusters are not written. A stop
leaves the same states as for unlink: orphan long-name records, lost clusters or FAT copies that differ, never a
live directory whose clusters are free.

`rorthox_mkdir` checks the name, the parent and its attributes, chooses the alias, reserves the parent's slots (and
the clusters it may grow by) and a free cluster for the new directory before it writes. Then it zero-fills that
cluster with `.` (the new directory) and `..` (the parent's first cluster, 0 for the root) in its first two slots
(flush), ends its chain in FAT 1 (flush) and FAT 2 (flush), grows the parent if it has to (as 25 does), and only
then writes the long-name records (flush) and the short entry (flush) that make the directory live. A stop before
the short entry leaves a lost cluster, maybe a grown parent and orphan long-name records; a stop between the two
FATs, FAT copies that differ. In no case is a directory live whose cluster isn't zeroed or ended in both FATs.

`rorthox_rename` settles everything before it writes:
both names, the new parent's attributes, the open handles, a moved directory's `.` and `..`, the new alias and the
new parent's slots (and the clusters it may grow by). A directory can't move into itself or below itself; that is
judged by the directory clusters the new path leads through, so an alias or another letter case of a name in it
changes nothing. Then it grows the new parent if it has to, writes the new long-name records (flush), marks the old
short entry deleted (flush) and then its long-name records (flush), points a directory that changes parent at its
new parent in `..` (flush), and only then writes the new short entry (flush). The file's or directory's clusters
are never written or freed. A stop leaves orphan long-name records, or, between the old entry going and the new one
coming, no name at all for the file or directory (its clusters are then lost, and `fsck.fat` reports them); never two
names for one chain.

**Rename is not atomic, and an interrupted rename can lose what it moves.** Between marking the old entry deleted
and writing the new one, the file or directory has no name. If the machine stops there, or a disk write or flush
fails there, the file's data or the whole directory tree under the moved directory is no longer reachable by any
name; `fsck.fat -n` reports its clusters as unused, and a repair frees them unless it is told to save them into
files (`-f`). Earlier stops leave the old name working, with orphan long-name records (and maybe a grown new
parent) beside it. Keep a copy of anything you can't lose before renaming it on an image that may be cut off
mid-write.

There's no rollback and no journal. If a disk write or flush fails, or a FAT read fails after the call has already
written data (an overwrite that goes on into its next cluster looks that cluster up in the FAT) or while it checks
the clusters of a directory extension, the call returns
`-EIO`, whatever was already written stays, and every later write, create or truncate on that disk returns `-EIO`
until the next boot; reads keep working. The "clean shutdown" bits in FAT entry 1 aren't used, so nothing marks the
volume as dirty. After a crash or an I/O error, check a copy of the image with `fsck.fat -n` (package `dosfstools`):

```sh
cp bin/os.bin /tmp/check.img
LC_ALL=C fsck.fat -n /tmp/check.img
```

A clean new image needs no extension or repair. An old short-backed image with a 4 GB BPB must be
extended on a **copy** to its BPB length before checking it; that historical image may also lack a
matching volume-label record.

A fresh image prints only the version and filesystem-summary lines and exits with 0. Check the output as well
as the exit status: some FAT errors are reported even when `fsck.fat -n` exits with 0. `-n` does not repair the copy.

The FAT lookup is one scanner for reading and writing. It skips long-filename (LFN) entries and the volume label,
follows a directory's cluster chain past its first cluster, and checks every cluster number against the volume.
Programs started through syscalls 6 and 7 are found with the same scanner, so on an odd or hand-made image a
program name can resolve differently than with the older lookup, which could match LFN and label entries and
counted a directory's entries without following its cluster chain.

## Build profiles

`make all` builds the test profile in `bin/` and `build/` (also the default for `make test`).
`make PROFILE=debug all` and `make PROFILE=release all` put their outputs under
`out/debug/` and `out/release/` respectively. `./qemu.sh` boots the debug image by default;
`PROFILE=release ./qemu.sh` boots the release image. The profiles are Kconfig
selections in `configs/{test,debug,release}_defconfig`; local edits are kept in
each profile's `.config`. See [build configuration](docs/build.md) and
[debugging](docs/debugging.md).

## Building

You need Linux (or WSL on Windows), kconfiglib 14.x, and an i686-elf cross compiler
that `configure.sh` builds for you. The apt line below installs kconfiglib;
[build configuration](docs/build.md) also explains how to unpack it without sudo.

### Linux (Ubuntu 24.04)

```sh
sudo apt-get install -y build-essential bison flex libgmp3-dev libmpc-dev \
     libmpfr-dev texinfo curl xz-utils nasm qemu-system-x86 mtools dosfstools python3 python3-kconfiglib
git clone https://github.com/oriapp/RorthOX.git
cd RorthOX
./configure.sh                            # builds binutils 2.42 + GCC 13.2 into ~/opt/cross
export PATH="$HOME/opt/cross/bin:$PATH"
make all
```

`configure.sh` takes a while the first time. Run again, it sees the installed toolchain and stops (`FORCE=1` rebuilds
it). `CROSS_TARGET=x86_64-elf ./configure.sh` builds a separate 64-bit cross compiler in the same prefix; the kernel still
builds for i686. `make all` gives:

| File | What |
|---|---|
| `bin/boot.bin` | the boot sector (512 bytes) |
| `bin/kernel.bin` | the kernel (105,320 bytes in the test profile) |
| `bin/os.bin` | the disk image with `shell.elf`, `blank.elf`, `dmesg.elf` and `strace.elf` on it (the release image has no `strace.elf`) (16,879,616 bytes) |
| `bin/rorthox.iso` | the GRUB ISO, only with `make iso` (5,228,544 bytes) |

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

### Through GRUB

```sh
./qemu.sh --iso
```

This builds the ISO and boots it from the CD drive, with `bin/os.bin` still attached as the primary disk for the
programs. The GRUB menu boots RorthOX after 5 seconds, or straight away with Enter. `--iso` has to be the first
argument; QEMU flags go after it (`./qemu.sh --iso -display none`). Without the script:

```sh
qemu-system-i386 -m 128 -drive file=bin/os.bin,format=raw,index=0,media=disk \
    -cdrom bin/rorthox.iso -boot d -debugcon stdio
```

### Debugging

```sh
sudo apt-get install -y gdb-multiarch qemu-utils
make debug                                # QEMU stops at the first instruction and waits for gdb
gdb-multiarch -x scripts/gdb/rorthox.gdb  # in a second terminal: symbols, connection, rx-* commands
```

`make debug` boots the debug image under TCG with the gdbstub on `127.0.0.1:1234`. The gdb script adds
`rx-tasks`, `rx-current`, `rx-pagewalk <address>`, `rx-log [n]` and `rx-syscalls`, and
`.vscode/launch.json` is meant to do the same from VS Code (not tried there yet). `make run` boots the debug image without gdb.
`make debug-faults` logs every interrupt, exception and CPU reset to `build/qemu.log`.
`make replay-record` records a whole run (keys included) and `make replay` runs it again, instruction for
instruction, where gdb can also step backwards (`reverse-stepi`). See [debugging](docs/debugging.md).

## Testing

```sh
make test
```

This builds everything (and the GRUB ISO, when its packages are installed) and runs 132 tests (`scripts/smoke.sh` plus
every `scripts/tests/*.sh`), as many at once as there are CPUs (about 2 minutes with 16); it keeps going after a
failure and prints a summary (`132 passed, 0 failed, 0 skipped`). `make smoke` runs only the smoke test.

Tests read results from the debug log, not from the screen. A program writes each line whole with syscall 26:
`# ready <who>` when it waits for keys (the shell prints `# ready shell` after its prompt), `ok <n> <name>` or
`not ok <n> <name> # <reason>` for a check, `1..<n>` as its last line, and `# <text> <value>` for notes. The kernel
adds `# exit <status> <path>` when a program ends through syscall 9 (the user library passes `main`'s return
value), and `# end <path>` when a process is gone (after `# fault <vector> <path>` if a CPU exception ended it).
Syscall 26 refuses any program line that the harness could take for one of these kernel lines (`#` and a kernel
line's word as its first two words, `Bail out!`, or what looks like a kernel log line), wherever its spaces are.
The path in the kernel's lines is the one the loader read: `blank.elf//x` runs blank.elf and is logged as `0:/blank.elf`.
Syscall 27 ends QEMU through the `isa-debug-exit` device that only the test harness adds. A test waits for these
lines (`wait_shell`, `run_program`, `wait_ready`,
`tap_check`, `qemu_wait_exit` in `scripts/qemu-lib.sh`), never for a number of screen rows or a fixed time, and prints
its own result as TAP too (`check`, `check_that`, `finish`). `programs/taptest` shows every line. The screen is read
only where it is the feature (console, panic screen, GRUB menu); the gdbstub and the QEMU monitor only for hardware
state that has no other interface (descriptor tables, registers at a fault, page permissions, the heap table).

Runner options: `make test TEST_JOBS=4` runs four tests at once (default: one per CPU); `./scripts/run-tests.sh
scripts/tests/panic.sh` runs single tests, with `-j N`, `--list`, `--timeout SECONDS` (default 900) and `--shard 2/4`
(the selection split by the run times in `scripts/test-timings.json`). Exit status 0 means every test passed or was
skipped, 1 that one failed, timed out or the run was interrupted, 2 a bad command line. Each test runs in a session
of its own and leaves nothing running. The reports of a run (`results.json`, `junit.xml`, `summary.md`, and `failed/`
with the output and logs of each failed test) are in `build/tests/runs/run.XXXXXX/`, or at `--results DIR`.
`RORTHOX_ACCEL` picks the accelerator for every QEMU the tests start: `tcg` (the default), `kvm`, or `auto` (KVM if
it works, else TCG, decided once before the first test). `QEMU_CPU` sets the CPU model (default `qemu32`).

### Nightly coverage and timings

`.github/workflows/nightly.yml` runs at 02:37 UTC each day after it reaches `main`; it can also be started with
**Actions → nightly → Run workflow** on a selected branch. A push to `features` triggers a rollout run only when the
nightly workflow or one of its timing, parity or aggregate helpers changes. The workflow builds one verified production
artifact and runs the full suite in four forced-TCG shards and four forced-KVM shards. An unavailable KVM device fails
its axis instead of falling back to TCG. Separately, a flake hunt runs the full suite three times in order (`-j 1`)
under TCG on one host CPU from the runner's allowed cpuset. Each iteration keeps its own report, including failures;
the aggregate compares the TCG/KVM results and counts passes per test out of three. It reports failed iterations and
missing results, and uploads reports and bounded failed-test evidence.

The flake hunt also publishes a **candidate** `test-timings.json` artifact. The refresh tool takes the median of
successful durations from the three serial TCG reports; failed, skipped, timed-out and missing measurements do not
become timing weights. With no successful duration, an existing test retains its old weight and a new test retains the
runner's default. To review a downloaded candidate, compare it with `scripts/test-timings.json`, inspect the three
iteration reports and the candidate's largest moves, then copy and commit the file manually if the measurements make
sense. For a local candidate from three result files:

```sh
python3 -B scripts/timing-refresh.py --current scripts/test-timings.json --out /tmp/test-timings.json \
    build/tests/runs/flake-{1,2,3}/results.json
```

The nightly has read-only repository permissions and never commits or publishes a build image.

Every test boots its own copy of the disk and only reads `bin/`, `build/` and `programs/*/build/`, so tests can run side
by side; run directly (`bash scripts/tests/heap.sh` after `make all`) a test writes to `build/tests/<name>/`. Tests
that need extra programs (`programs/*test*`, `programs/syscheck`) add them to a copy of `bin/os.bin`. The out-of-memory
tests run on a pressure profile, a copy of the source built in the test's directory with a bigger per-process heap
budget (`scripts/tests/lib/budget-profile.sh`); the real image keeps the shipped value. Some tests compile the real
kernel source with the host compiler (with sanitizers) to check one function against many inputs (`host_check`).

| Area | Tests | What they check |
|---|---|---|
| Boot and CPU setup | `smoke`, `boot-segments`, `kernel-bss`, `descriptor-tables`, `idt-load`, `interrupt-count`, `pic`, `pit`, `boot-clock` | the shell starts and runs programs with exit status 0; the boot sector's segments, stack and A20; GDT, IDT, PIC and PIT state |
| GRUB boot | `multiboot-header`, `grub-boot` | the Multiboot header, and the ISO booting through GRUB into the same shell |
| Exceptions and privilege | `exception-frames`, `exceptions`, `kernel-exceptions`, `early-fault`, `kassert`, `panic`, `panic-screen`, `task-flags`, `tss-io` | one frame layout; a user fault ends only that program; kernel faults panic, also before the heap exists; the runtime asserts; ring-3 access to ports and flags |
| Memory | `heap`, `heap-free`, `heap-checks`, `heap-oom`, `print-oom`, `user-pages`, `isolation`, `write-protect`, `null-page`, `process-limit` | heap rules and running out of memory without a crash or a leak; the debug checks in `kmalloc` and `kfree` (a write past the end or into freed memory panics, bad frees change nothing, the release build leaves them out); user and kernel page permissions; the null page |
| Programs and processes | `elf-segments`, `elf-unwind`, `elf-limit`, `raw-program`, `load-unwind`, `process-release`, `process-exit`, `task-list`, `program-lookup`, `program-lookup-config`, `config-values`, `program-arguments`, `command-arguments`, `argument-oom`, `fpu-state`, `sleep`, `sleep-idle`, `clock` | loading, refusing and releasing programs; arguments; task switching and sleeping; x87/SSE state per program |
| Syscall boundary | `syscall-path`, `syscall-table`, `syscall-registers`, `user-pointers` | return values and error codes, syscall table validation, arguments in registers (a bad `esp` or null data selectors are harmless, every register but `eax` comes back), bad user pointers |
| Console and keyboard | `serial-console`, `tty-scroll`, `tty-backspace`, `printc`, `formatting`, `klog`, `keyboard-burst`, `keyboard-queue`, `keyboard-scancode`, `keyboard-extended`, `readline`, `readline-edit`, `strtok`, `shell-command`, `rtc-helpers` | screen, colours and cursor; the serial console carrying the same protocol lines as the debug port; the kernel log (levels, the ring, line cuts, control bytes); key handling; the user library's string, line and time helpers; the shell's commands |
| Disk and FAT16 reading | `disk-read`, `fat-chain`, `fat-directory`, `fat-entry`, `fat-lookup`, `fat-fixtures`, `fat-cache`, `fat-cursor`, `fat-vfat-read`, `fs-path`, `file-descriptors`, `file-read`, `path-release`, `open-oom` | ATA errors, chains, directories, lookups, long names, path rules, sector reads per operation, open files |
| Writing files | `fat-write`, `fat-write-cursor`, `fat-image-model`, `fat-vfat-name`, `fat-vfat-write`, `fat-directory-grow`, `fat-rename`, `fat-random`, `file-open-long`, `file-unlink`, `file-mkdir`, `file-rmdir`, `file-rename`, `file-readdir`, `file-syscalls` | creating, growing, truncating, removing and renaming files and directories, on the host against a disk model and from ring 3 through syscalls 20 to 25; both FATs stay equal and `fsck.fat` agrees |
| Disk image and build | `image-refresh`, `image-layout`, `old-image-read`, `fat-size`, `symbol-setup`, `release-profile` | `make` rebuilds the image exactly when it should; the layout; old images still read; the kernel is exactly the size the boot sector loads; the release build has no test-only syscalls, writes nothing to the debug port and still sends its panic line to the serial port |
| Test protocol and helpers | `test-protocol`, `screen-waits`, `debugger-step`, `kvm-debugger`, `accelerator`, `test-isolation` | the debug-log protocol, the wait and TAP helpers, the gdbstub helper under TCG and KVM, `RORTHOX_ACCEL`, tests not disturbing each other |
| Runner, reports and CI | `runner`, `runner-startup`, `reports`, `select-tests`, `timing-refresh`, `ci-annotations`, `ci-artifact`, `ci-image`, `ci-image-job`, `ci-parity`, `ci-nightly`, `workflow` | the runner's exit statuses, limits and cleanup; its reports; the CI test selector; the build archive, image and workflow rules, without QEMU |

`grub-boot` needs the GRUB packages. Without them it is reported as skipped (`1 skipped` and a `SKIPPED:` line)
instead of failing; `RORTHOX_REQUIRE_ISO=1 make test` turns that into a failure. With the packages, `grub-boot` and
the GRUB case of `write-protect` fail when `bin/rorthox.iso` is missing or holds another `kernel.bin` than
`bin/kernel.bin` (`make test` builds it first). `fsck.fat` (package `dosfstools`)
is required: without it `fat-fixtures`, `fat-image-model`, `fat-size`, `fat-write`, `file-syscalls`, `image-layout` and `isolation` fail (`image-layout`
also uses its `mkfs.fat`).

The build image is published at `ghcr.io/oriapp/rorthox-build`. Its content tag
hashes `ci/Dockerfile` and `configure.sh`; `ci/image.ref` records the public digest.
Docker is required for the image quick start. The checkout must reside on a Linux filesystem (under WSL, not `/mnt/c`): the tests use FIFOs. From the repository root, build and
run all tests with one command:

```sh
./ci/run.sh make test
```

This is equivalent to running Docker directly with the recorded digest (the
explicit network and privilege limits also match `ci/run.sh`):

```sh
docker run --rm --init --user "$(id -u):$(id -g)" --network none \
  --cap-drop ALL --security-opt no-new-privileges --pids-limit 512 --memory 4g \
  -v "$PWD:/work" -w /work \
  ghcr.io/oriapp/rorthox-build@sha256:d69735e024dd1f73b6549da6a7b195f47ced0bc86b953ad7c3fc01893f7938e7 make test
```

Open the repository in a devcontainer to get the same image and `/work` checkout.
The default is `RORTHOX_ACCEL=tcg`. Set `RORTHOX_ACCEL=kvm` to require KVM, or
`RORTHOX_ACCEL=auto` to use KVM if it works and otherwise use TCG (before tests start, never
as a retry after a test fails). The container receives `/dev/kvm` only when the host user can
access it; the KVM probe checks whether QEMU really enabled it. The four required CI shards use `RORTHOX_ACCEL=auto` on pushes and pull requests: each
runner enables access to `/dev/kvm`, probes KVM once, and records the chosen accelerator and reason
in its report and a public shard notice. If device setup fails (including a timed-out udev settle),
the shard warns and uses TCG even if KVM is otherwise accessible; if KVM is unavailable or unusable,
it also runs TCG. Shard 1 additionally runs all tests that require TCG, under forced TCG;
a failed test is never retried. The required result reports the accelerator of every shard. PR
code already runs on the same hosted runners with device setup, so its accelerator policy is the
same as a push, though either run can fall back independently. A later nightly workflow will
exercise forced KVM and forced TCG separately. Self-hosted runners must never serve
`pull_request` workflows. The trusted push run is the authoritative result.
Local KVM has not been verified. The hosted KVM path passed three forced full-suite runs. See the run metadata for the chosen accelerator and reason.
Local builds without Docker remain available with the documented toolchain.

`ci-parity` checks equal and divergent report fixtures without QEMU. `ci-image` tests KVM's read and write
access checks independently and refuses a fixture whose device substitutions missed.

CI (`.github/workflows/build.yml`) runs on Ubuntu 24.04 for pushes to `main` or
`features` and for pull requests. A read-only preparation job pulls the image
for the current input hash or builds it from its pinned minimal context. The
required build and four test shards use that image: when inputs change they
verify and load the candidate archive by SHA-256 and image ID, rather than
running the old published digest. The build job runs `make all iso` once and
uploads a production archive with file checksums. A read-only selector compares
the head of the most recent successful push run on the same non-main branch with the new head, or the pull request's merge base and head. If that successful run cannot be found or is not an ancestor, the full suite runs. The selection notice shows the base commit and how it was chosen.
A change limited to README.md or docs/ still builds the disk and ISO, but runs
no tests. Changes limited to top-level scripts/tests/*.sh (plus documentation)
run the touched tests and smoke; heap-oom also runs argument-oom, elf-unwind and
open-oom; exceptions also runs tss-io; kernel-exceptions, screen-waits and task-flags also run test-isolation. Every subset also runs select-tests, ci-parity, ci-nightly and workflow, which check the other tests. A deleted test, change to a shared
host/ or lib/ helper, unknown path, missing history or non-ancestor push runs
the full suite. Every push to main, manual run and scheduled run also runs the
full suite. The selector publishes its mode, reason and chosen test list; an
invalid or failed selection makes the aggregate fail rather than skip tests.
Four fresh jobs verify that same-run archive and run one shard each without rebuilding production files;
`results-1` through `results-4` carry JUnit, JSON, summaries and bounded failed
logs. The extra TCG-only results are in `results-1/tcg-only`; the aggregate runs
even if a required job fails. It requires all four shards when tests are selected; the TCG-only run is required only for a full run or when a selected test needs TCG. Only trusted branch pushes may publish a tag; publication waits for the required
build and all four test shards to pass, then checks tool versions before publishing.
The digest recorded in `ci/image.ref` is a local quick-start/devcontainer pin;
CI chooses by the input hash instead. A changed image that fails the suite is
not published. Update `ci/image.ref` after a successful publication. A third same-input trusted push
while publication is queued may replace an older pending publication job.

## Project layout

```
kernel/            the kernel (boot sector, entry, drivers, memory, filesystems, loader, tasks, syscalls)
kernel/**/Kbuild   ordered kernel objects and local compiler flags; see docs/build.md
kernel/boot/grub.cfg.in   the GRUB menu for the ISO
include/rorthox/   shared headers (file types, error codes) and the syscall table (syscalls.tbl)
programs/stdlib/   user-space runtime and syscall wrappers
programs/shell/    the shell
programs/blank/    a small program that prints its arguments
programs/dmesg/    prints the kernel log (syscall 28)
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
```

## Known limitations

RorthOX is not a secure system. Process page permissions and checked syscalls limit memory access, but they do not
isolate every resource or protect against every kernel bug.

- **Kernel memory protection is incomplete.** CR0.WP is on, but it only covers the mapping the kernel writes
  through: kernel identity aliases remain writable, even for physical backing of read-only ELF pages. There is no
  SMEP to stop kernel execution from user pages, no SMAP to stop kernel reads of them, and no NX. Kernel code is
  writable too. Page zero is unmapped, so a kernel NULL access stops the kernel with a page fault when it lands in the
  first 4 KiB (a NULL struct pointer with a larger field offset, or any other stray kernel pointer, is not caught).
  `malloc` returns physical heap addresses; the layout is not hidden.
  Kernel memory and other processes' memory stay mapped (supervisor-only) in every process, so nothing guards
  against speculative-execution reads like Meltdown.
  The IDT gates and the TSS descriptor are DPL 0, except the syscall and the `int3`/`into` debugging traps, so a program
  can't raise an IRQ or another exception vector with `int`: it gets a #GP instead.
- **The kernel log is shared.** Any program can read the whole kernel log with syscall 28 (`dmesg.elf`), so it
  sees the names and process ids of every program that starts or ends and the names other programs failed to load.
  For any refused load it holds the path the program passed to load or run, so a program can put text of its own in
  it and push older lines out; never the other words of its command, file data or the contents of user buffers.
- **Command length.** A command with more than 32 words (program name included) is refused. The shell prints the
  maximum and returns to the prompt. Other command errors still produce no diagnostic.
- **Resources.** `PROCESS_HEAP_LIMIT_BYTES` limits each process's live `malloc` allocations and copied argv pointer
  array and strings to 8 MiB by default. Each allocation is charged rounded up to 4 KiB, while checked user copies
  still accept only the requested bytes, not the padding. Freeing an allocation returns its rounded charge. Raw
  programs must be 1 byte to 1 MiB. ELF file buffers are limited by `ELF_FILE_LIMIT_BYTES` (8 MiB by default); a larger
  ELF is refused with `-ENOMEM` after checking its magic, before allocating or reading the rest of the file. This is not a
  total-resident-memory or aggregate-process limit: segment backing, the 16 KiB stack, roughly 4 MiB of page tables
  per process, metadata and filesystem work are separate. One program can still exhaust the shared heap by
  starting children through syscalls 6 or 7: each child has an independent budget, and there is no kill syscall.
- **Keyboard.** The per-process key queue holds 1024 unread keys; more are dropped. The keyboard LEDs aren't set,
  so the Num Lock light can disagree with the state the driver keeps. With Num Lock off the keypad keys don't act as
  arrows, Home and so on (they type nothing), and Shift doesn't flip the keypad between digits and those keys.
  The driver drops the two bytes after each E1 (Pause), so a cut-off Pause sequence swallows up to two real key bytes.
- **Line editing.** The line reader returns on its own, as if Enter was pressed, once the caller's buffer is full.
  With echo on it also stops at 1023 characters; without echo only the buffer size limits it. There's no history,
  no overwrite mode and no scrolling inside a line: the whole line has to stay on the visible page. The screen is
  shared, so if another program prints while a line is being edited, the echo and the cursor get out of step with
  the line.
- **One shared screen.** There's no per-program console: any program can move the cursor anywhere on the page
  (syscall 11) and overwrite text that the kernel or another program printed.
- **Program lookup.** The search list is fixed when the kernel is built. There's no current directory and no
  environment, so there's no `PATH` to change at run time.
- **Filesystem.** Long names are ASCII only; there is no Unicode/OEM conversion. Syscall 23
  removes only empty directories (a tree is emptied from the bottom up). Syscall 21 never replaces an existing name
  and is not atomic (see [Writing files](#writing-files)). Syscalls 25 and 22 can grow subdirectories, but the root (511 file entries) is fixed-size and syscall 13 never
  grows a directory: a full one gives `-ENOSPC` there. A directory never shrinks: removing entries leaves deleted
  slots, and its clusters come back only when it is removed.
  Only the clusters that fit inside the real disk can be written (see [Disk image](#disk-image)), and every file,
  even a 1-byte one, takes a whole 2 KiB cluster on the default image. There are no permissions: any program can write, rename or remove any file that
  isn't marked read-only (unless it is in a read-only directory or open).
  Syscall 13 never reuses the slots of removed long-name records, so after many long-named files are removed, 25 can use that space and 13 cannot.
  Removing a file or a directory frees its whole cluster chain without checking whether another entry shares those clusters (a crafted image can have that; truncating does the same). Reads walk cluster chains with a cap at the volume's cluster count rather than detecting
  loops, so a crafted image can still make them slow; file writes refuse looped or broken file chains.
  A rename judges a move into the directory's own subtree by the directory clusters the new path passes through. On
  a hand-made image where a directory has two parent entries (`fsck.fat` reports such an image), a move can still
  put a directory below itself; the tree is then cut off in a loop (lookups stop at 128 levels, so nothing hangs).
- **Filesystem speed.** The FAT code keeps one sector of the first FAT (256 entries) in memory and looks chain links
  up there, so following a chain reads a FAT sector from the disk once per run of links in that sector instead of once
  per link: reading a contiguous 520-cluster file in one call takes 3 FAT sector reads instead of 519 (4 when its
  first cluster sits in the last 6 entries of a FAT sector). What's left: a chain
  that jumps between FAT sectors (a fragmented file) still costs one disk read per jump. Each open file remembers the
  cluster its last read ended in, so reading a file from start to end follows each link once, however small the reads
  are (a 16-cluster file whose every link changes FAT sector, read 1 byte at a time: 15 FAT sector reads instead of
  about 220,000), and a forward seek walks on from there; a backward seek, and a change of the file's size or first
  cluster through any handle (a write that grows it, a truncation), make the next read start at the first cluster
  again. A write handle checks its file's chain when it's opened to append, or at its first write after another handle
  changed the file's size or first cluster, and keeps its length, its last cluster and the cluster it wrote last:
  writes from start to end follow each link once, appends follow none (64-byte writes over an 8-cluster file whose
  every link changes FAT sector: 6 FAT sector reads instead of 2,048), and a write takes no heap memory but a list of
  the clusters it adds, 2 bytes each; finding free clusters reads both FATs sector by sector from the start; changing
  a FAT entry reads and rewrites its sector in each copy and empties the cache, as do write preparation and any failed
  write or flush. The first write after boot still reads and compares both FATs whole (64 sectors on the default
  image).
- **Directory storage.** `rorthox_open_long` can append clusters up to 2 MiB (65,536 raw slots).
  The root never grows, and syscall 13 still refuses a full directory
  with `-ENOSPC`. A 2 KiB directory cluster containing `.` and `..` has room for 62 short entries through 13.
  Legacy opens and program loading (13, 6 and 7) materialize subdirectories: a grown 2 MiB directory can need
  2 MiB of temporary heap per level, with two levels held at once during traversal. Failure releases that memory.
  Directory walking keeps interrupts off: an extended path can scan about 16 MiB on the default image,
  or 128 x 2 MiB on a crafted one, plus FAT-chain work (see [Listing directories](#listing-directories)).
  The loader of whole directories that 13, 6 and 7 still use has no 65,536-slot limit: on a crafted image it
  can allocate up to all the free heap per path level and scan with interrupts off.
- **Extended-name writes.** `rorthox_open_long` refuses WRITE/APPEND with `-EIO` when an existing file
  has an unsupported associated long-name set (malformed or non-ASCII), even through its alias; READ still falls
  back to that alias. A read-only parent blocks adding entries, not writes to existing writable files within it.
- **What changed for syscalls 13-18.** The calls themselves are as before, but the image and the new call shift
  some of their results: the root of the default image holds 511 files (it held 64), a file takes a 2 KiB cluster
  (it took 64 KiB), so `-ENOSPC` comes in 2 KiB steps; syscall 13 never grows a directory, so a subdirectory holds
  62 short entries through 13 while 25 grows it (a directory made by 22 too); and 13 can open a file that 25 made through its 8.3 alias, but
  it can't see or create long names. A file open through 13 (or 25) can't be removed or renamed: unlink and rename give `-EISTKN`
  until the handle is closed. Images made with the earlier layout read as before.
- **Crash safety.** Writes follow a fixed order (see [Writing files](#writing-files)), but there is no journal and
  no rollback: a crash or a device error can leave lost clusters, FAT copies that differ (then RorthOX refuses to
  write until the image is repaired), a file with more clusters than its size (it reads, but append and write
  return `-EIO`), or bytes overwritten in place only partly. Nothing marks the volume dirty, so run `fsck.fat -n`
  after a crash. The order has been checked against a disk model and in QEMU, not with power cuts on a real drive.
- **Disk writes stop everything else.** The driver polls with IRQ14 masked and interrupts off, so a long write
  (zero-filling a new 2 KiB cluster on the default image, several flushes) delays timer ticks, which makes the clock and sleeps run
  late, and keys typed meanwhile can be lost. After a timeout or a drive error the driver returns `-EIO` and doesn't
  reset the drive; if it happened during a file write or flush, file writes stay off until the next boot.
- **Directory work with interrupts off.** Syscall 24 looks its path up with interrupts off, scanning each directory
  on the path whole (the long-name lookup checks that no second record answers to the name). A directory holds at
  most 65,536 slots (2 MiB); more is `-EIO`. The call then scans from its cursor to the next entry, so a directory
  full of deleted slots is scanned in one call, and it walks the target's cluster chain (up to 1,024 clusters at
  2 KiB, 4,096 at 512 bytes). On a valid image the directories on one path are distinct, so a call reads at most
  the image's directory storage (about 16 MiB on the default image). A crafted image can point every level of a path at
  one 2 MiB directory: a path of 128 components, the most 259 bytes hold, then makes a call scan 128 x 2 MiB
  (256 MiB; the 512-slot root is one small part of it). Timer ticks and keys are delayed meanwhile, as during disk writes.
- **Creating and growing with interrupts off.** A syscall 25 call also runs with interrupts off from start to end.
  The lookup scans every directory on the path whole, and in the target directory the alias choice and the slot
  reservation each walk it again (the same bounds as a listing: about 16 MiB on a valid image, 128 x 2 MiB on a
  crafted one, plus FAT-chain work). A creation then writes and flushes up to 21 long-name records and the short
  entry, and growing a directory adds at most two zero-filled clusters, each with its FAT entries written to both
  copies and flushed: one call can delay timer ticks and keys for as long as dozens of synchronous disk writes.
  Truncating an existing file frees its old chain in the same call. Syscall 20 makes the same lookup, then writes
  up to 21 directory slots and every FAT entry of the file's chain in both copies, with four flushes. Syscall 22
  makes the same lookups and scans as a 25 creation, then zero-fills one cluster and writes its FAT entry in both
  copies (three flushes) before the parent's growth and records. Syscall 23 makes the same lookup as 20, then reads
  every slot of the directory it removes (up to 2 MiB) and writes like 20. Syscall 21 walks the old path once and
  the new path twice (to its parent, then whole), then chooses the alias and reserves slots like a 25 creation:
  about three times the work of a lookup (3 x 128 x 2 MiB on a crafted image), then up to 21 new slots, the old
  entry's slots, a moved directory's `..` and the new parent's growth, each step flushed.
- **One bad directory record.** The long-name lookup fails closed: a subdirectory record whose first cluster is
  outside the data area (a label, `.` and `..` are skipped) makes every lookup in that directory, by long name or by
  short alias, fail with `-EIO` until the image is repaired, and a listing fails when it reaches that record.
  This is deliberate: skipping the bad record could hide a second record with the same name.
- **Handles and truncation.** If one handle truncates a file that another handle has open past the new end, that
  other handle keeps its position: reads there return 0, and a write or a `RORTHOX_SEEK_CUR` by 0 from there gives
  `-EINVARG` until the file is long enough again.
- **FPU and SSE.** Only the legacy FXSAVE state is switched (x87, MMX, `XMM0-7`, `MXCSR`). There's no XSAVE:
  CR4.OSXSAVE stays off, so AVX instructions are invalid opcodes. A CPU without SSE can't boot RorthOX at all.
  An unmasked SSE error should be a #XM (vector 19) that ends the program, but QEMU's TCG never raises #XM (it
  only sets the flag in `MXCSR`), so that path hasn't been run. On AMD CPUs before Zen 2, FXSAVE and FXRSTOR leave
  out the last x87 instruction and data pointers (FIP, FDP, FOP) unless an x87 exception is pending
  (CVE-2006-1056), and QEMU's TCG never saves or loads them. The kernel clears them (FNINIT) before it loads a
  task's state, so a program never sees another program's pointers; on those CPUs and under TCG it can read zero
  instead of its own once another task has run.
- **Fixed memory layout.** The kernel heap is at 16 MiB and the machine needs 128 MiB of RAM; there's no BIOS
  memory map, and the one GRUB passes is ignored. The boot sector turns A20 on itself before it loads the kernel to
  1 MiB, with the fast A20 port (0x92) only; on a machine where that port doesn't work it stops instead of booting.
- **Shared clock.** Every process can read the same delivered tick counter; timing is not isolated between processes.
- **Sleep timing.** A sleep is counted in 10 ms timer ticks as they arrive, not in calibrated time: it is at least
  `ceil(ms / 10) + 2` ticks, so even `sleep(1)` waits 3 ticks. Under QEMU's TCG a late tick can make a sleep
  up to one tick shorter than QEMU's virtual clock says, and the tick catch-up of KVM's in-kernel PIT isn't taken
  into account. There's no upper bound on when a sleeper runs again: once it is due it waits for its turn in the
  round robin like any other task.
- **No way to end a sleep early.** Nothing cancels a sleep. Keys typed meanwhile go into the program's key queue
  (if it's the one that gets the keyboard) and wait there; they don't wake it. A program started from the shell keeps
  the keyboard while it sleeps, and the longest sleep is 2,147,483,647 ms (about 24.9 days), so a program that
  sleeps that long holds the keyboard until a reboot.
- **Idle only when every task sleeps.** The shell waits for keys by polling `getkey`, so while it runs the CPU never
  halts, even when the program it started is asleep. Sleeping doesn't change which program gets the keys either.
- **GRUB path is BIOS only.** No UEFI, and the ISO has only been booted in QEMU (not VirtualBox, not from USB).
- **Tested only in QEMU** (8.2, TCG and hosted KVM). It has never run on real hardware.

## Roadmap

Parts that are started but not finished:

- **Real hardware:** never tried.

## Licence

RorthOX is licensed under the GNU General Public License v2.0, see [LICENSE](LICENSE).
Copyright (C) R C N.
