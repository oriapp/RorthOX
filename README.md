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
  in kernel code stops the machine with a panic screen showing the reason and `file:line`, and one line on the debug
  port. An unmasked x87 error in a program (a division by zero after the program unmasked it in its control word,
  say) is a #MF (vector 16) at the program's next waiting x87 instruction and ends the program the same way.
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
- **Syscalls:** 26 calls through `int 0x80` (table below). Every argument and every string or list a syscall reads
  from user memory goes through a checked copy: only memory the program owns and has mapped, so a bad pointer can't
  crash the kernel. The call fails instead and the program carries on. A file read or write checks the whole buffer
  before it touches the disk.
- **Console:** 80x25 VGA text with colours, scrolling and backspace across rows, and a kernel `printf`. Programs can
  move the cursor back and forth across rows without changing the text (syscall 11); a move off the visible page is
  refused. Kernel debug output also goes to port 0xE9 (QEMU's `debugcon`). Buffer formatting uses `snprintf` and
  `vsnprintf` with explicit capacities; the boot clock prints `System Time: HH:MM:SS` with leading zeros.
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
  the build makes has no `bin/` directory: `shell.elf` and `blank.elf` are in the root.
- **User library:** `programs/stdlib` with the syscall wrappers, `malloc`/`free`, `printf`, `strtok`, `itoa`
  and a line reader with the editing keys above (`rorthox_terminal_readline`).

## Architecture

### Boot flow

The default path is my own boot sector:

1. The BIOS loads the boot sector (`kernel/boot/boot.asm`) to 0x7C00.
2. It loads a flat GDT, sets CR0.PE and far-jumps to 32-bit code.
3. It reads the kernel area (sectors 1-199, `RESERVED_SECTORS - 1`) from the primary ATA disk with PIO to 0x100000
   and jumps there.
4. `_start` (`kernel/kernel.asm`) loads the data segments, sets the stack to 0x200000, turns on A20 (port 0x92),
   clears `.bss`, remaps and masks both PICs and calls `kernel_main`.
5. `kernel_main` (`kernel/kernel.c`) sets up the terminal, GDT, kernel heap, filesystems, disk, IDT, PIT, TSS and
   paging, checks the CPU and sets up the FPU (`fpu_init`), registers the syscalls and the keyboard, loads
   `0:/shell.elf` and drops into ring 3 with `iret`.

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
has to be attached as the primary ATA disk. The Multiboot information GRUB passes in EBX isn't used yet.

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
| 0x100000-0x113B8F | kernel image (`kernel.bin`, 80,784 bytes; the disk reserves 101,888) |
| 0x114000-0x11666B | kernel `.bss` |
| below 0x200000 | kernel boot stack (top 0x200000) |
| 0x3FB000-0x3FEFFF | user stack (virtual, 16 KiB, top 0x3FF000) |
| 0x400000-0x4FFFFF | user program load window (virtual) |
| 0x500000-0x5FFFFF | kernel stack for interrupts from ring 3 (TSS `esp0` = 0x600000); the idle loop runs on it too, there is no separate idle stack |
| 0x01000000-0x073FFFFF | kernel heap (100 MiB), so the machine needs 128 MiB of RAM |

The values shared between C, NASM, the linker scripts and the shell scripts live in one place, `config.mk`: among
others the syscall numbers and the codes of the special keys (`KEY_UP` = 0x100 to `KEY_PAGE_DOWN` = 0x109). It also
holds the program search list, `PROGRAM_SEARCH_PATHS`: 1 to 4 directory prefixes such as `0:/` or `0:/bin/`
(`0:/`, then simple directory names, each ending in `/`; disk 0 is the only disk). The build stops on anything else.

| Config key | Default | Constraint |
|---|---:|---|
| `PROCESS_HEAP_LIMIT_BYTES` | 8 MiB | Positive 4 KiB multiple no larger than the 100 MiB kernel heap; limits page-rounded process allocations, including copied arguments (not total process memory). |
| `ELF_FILE_LIMIT_BYTES` | 8 MiB | Positive 4 KiB multiple no larger than the 100 MiB kernel heap; limits the ELF file buffer (not aggregate process memory). |

### Disk image

`bin/os.bin` has a boot sector, a kernel area padded to 200 sectors, then FAT16 metadata and data. Its exact
length is 16,879,616 bytes (32,968 sectors); the geometry comes from `config.mk`:

| Sectors | What |
|---|---|
| 0 | boot sector with the BPB |
| 1-199 | kernel area (`kernel.bin`; the build fails if it doesn't fit) |
| 200–231 / 232–263 | FAT 1 and FAT 2 (32 sectors each) |
| 264–295 | root directory (512 entries, including the volume label) |
| 296–32967 | data (8,168 clusters of 2 KiB) |

The build copies `shell.elf` and `blank.elf` into the root directory with mtools, so no root access is needed,
and marks them read-only: opening them for writing or appending returns `-ERDONLY`. To replace one in an image,
clear the flag first (`mattrib -i bin/os.bin -r ::shell.elf`).

The root has 511 file slots after its volume-label entry; unlike subdirectories it cannot grow. Each file
uses whole 2 KiB clusters (numbers 2–8,169). The BPB and image length agree; the kernel still checks the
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

A program puts the number in `eax`, pushes the arguments and runs `int 0x80`; the result comes back in `eax`. A
syscall leaves the program's x87, MMX and SSE registers as they were. The
numbers are in `config.mk`, the handlers in `kernel/isr80h/`, the wrappers in `programs/stdlib/src/rorthox.asm`.

| # | User function | What it does |
|---|---|---|
| 0 | (no wrapper) | returns the sum of two integers |
| 1 | `print(str)` | prints a string (copied through a 1 KiB kernel buffer) |
| 2 | `rorthox_getkey()` | next key from the process's keyboard queue: a byte (1-255) or a special key code (0x100-0x109), 0 if there is none |
| 3 | `rorthox_putchar(c)` | prints one character |
| 4 | `rorthox_malloc(size)` | allocates zeroed kernel heap memory and maps it into the process; charges the size rounded up to 4 KiB against its 8 MiB budget, returning NULL on refusal |
| 5 | `rorthox_free(ptr)` | frees an allocation of the process |
| 6 | `rorthox_process_load_start(name)` | finds the program (see program lookup above), loads it and switches to it |
| 7 | `rorthox_system(args)` | runs a command from a list of arguments; the first word is looked up the same way (at most 32 words, program name included) |
| 8 | `rorthox_process_get_arguments(out)` | writes `argc`/`argv` into a writable struct the process owns |
| 9 | `rorthox_exit()` | ends the process |
| 10 | `printc(str, colour)` | prints a string in one of the 16 VGA colours |
| 11 | `rorthox_terminal_move_cursor(delta)` | moves the screen cursor by `delta` cells (negative = back, across rows) without changing the text; a move off the 80x25 page returns an error and changes nothing, it never scrolls |
| 12 | `sleep(milliseconds)` | blocks the calling program for at least that many milliseconds while other tasks run, then returns 0; 0 returns 0 at once, a negative value returns `-EINVARG` (-2) without sleeping |
| 13 | `rorthox_open(path, mode)` | opens a file and returns a handle (1-16) |
| 14 | `rorthox_read(fd, buffer, count)` | reads up to `count` bytes, at most 4096 per call; returns the number read, 0 at the end of the file |
| 15 | `rorthox_write(fd, buffer, count)` | writes up to `count` bytes, at most 4096 per call; returns the number written |
| 16 | `rorthox_seek(fd, offset, whence)` | moves the position (`RORTHOX_SEEK_SET`/`CUR`/`END`, signed offset) and returns it |
| 17 | `rorthox_stat(fd, out)` | writes the file's size and flags (bit 0: read-only) into a `struct rorthox_file_stat` |
| 18 | `rorthox_close(fd)` | closes a handle |
| 19 | `rorthox_get_ticks()` | returns delivered timer ticks since boot as a `uint32_t`, with no arguments |
| 20 | `rorthox_unlink(path)` | removes a file by its short or ASCII long name and frees its clusters; returns 0 |
| 21 | `rorthox_rename(oldpath, newpath)` | renames or moves a file or directory to the complete new name `newpath` (never onto an existing name); returns 0. Not atomic: see [Writing files](#writing-files) |
| 22 | `rorthox_mkdir(path)` | creates one empty directory with a short or ASCII long name in an existing directory; returns 0 |
| 23 | `rorthox_rmdir(path)` | removes an empty directory by its short or ASCII long name and frees its clusters; returns 0 |
| 24 | `rorthox_readdir(path, cursor, out)` | returns the next raw-slot cursor, 0 at end, or a negative error; writes one directory entry on success |
| 25 | `rorthox_open_long(path, mode)` | opens an ASCII long name, returning a normal handle (1-16); creation may grow a subdirectory |
| 26 | `rorthox_debug_write(line)` | writes one line of at most 255 printable ASCII characters to the debug log (port 0xE9), the kernel adds the newline; returns 0, or a negative error and writes nothing (bad pointer, too long, other bytes, or a line that starts like the kernel's own `# end `, `# fault ` or `# debug-exit `). The kernel's panic line starts with ESC, so no program can write one |
| 27 | `rorthox_debug_exit(code)` | logs `# debug-exit <code> <path>`, then ends QEMU through its `isa-debug-exit` device with status `(code << 1) \| 1`; `code` is 0-127, else `-EINVARG`. Returns `-EIO` when there is no such device: `qemu.sh` doesn't add it, the tests do |

`sleep` takes milliseconds, not seconds like POSIX `sleep`. The kernel turns them into timer ticks:
`ceil(ms / 10) + 2` at 100 Hz. The two extra ticks cover a tick that may already be pending when the sleep starts
and the partial tick that is running, so the whole ticks that follow add up to at least the time asked for, counted
in ticks as they arrive. `sleep(1)` therefore waits 3 ticks and `sleep(1000)` 102.

`rorthox_get_ticks()` counts delivered PIT ticks since boot, nominally 100 Hz, not wall-clock time. It wraps
modulo 2^32; use unsigned subtraction (`uint32_t elapsed = now - start`) for bounded intervals. Every value is
valid, including values with the high bit set: this call does not return errors.

### Files

The file syscalls are declared in `include/rorthox/file.h` (programs get it through `rorthox.h`), the error codes
in `include/rorthox/status.h`. Errors come back as negative numbers.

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
- **Open-25 error order:** checked stack operands, mode and the bounded user-path copy come first. Bad pointers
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

## Building

You need Linux (or WSL on Windows), and an i686-elf cross compiler that `configure.sh` builds for you.

### Linux (Ubuntu 24.04)

```sh
sudo apt-get install -y build-essential bison flex libgmp3-dev libmpc-dev \
     libmpfr-dev texinfo curl xz-utils nasm qemu-system-x86 mtools dosfstools python3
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
| `bin/kernel.bin` | the kernel (80,784 bytes right now) |
| `bin/os.bin` | the disk image with `shell.elf` and `blank.elf` on it (16,879,616 bytes) |
| `bin/rorthox.iso` | the GRUB ISO, only with `make iso` (5,195,776 bytes) |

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

This builds what changed and boots `bin/os.bin` in QEMU with 128 MiB of RAM. Kernel debug output (port 0xE9)
appears in the terminal, with the lines the tests read (see [Testing](#testing)). At the `>` prompt, type a program name with arguments:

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

## Testing

```sh
make test
```

This builds everything (and the GRUB ISO, when its packages are installed) and runs 112 tests (`scripts/smoke.sh` plus
every `scripts/tests/*.sh`), as many at once as there are CPUs (about 2 minutes with 16); it keeps going after a
failure and prints a summary (`112 passed, 0 failed, 0 skipped`) and where the output went. `make test TEST_JOBS=1`
runs them one after the other (about 14 minutes; as at any `-j`, a test's output shows when it ends);
`TEST_JOBS=4` runs four at once. `make smoke` runs
only the smoke test, and `./scripts/run-tests.sh scripts/tests/panic.sh` runs single tests (a test named twice runs
twice). `./scripts/run-tests.sh -j 4` runs four at a time, `--list` prints the tests it would run, and `--timeout 300`
stops a test that takes longer than 300 seconds and counts it as failed (default 900, or `RORTHOX_TEST_TIMEOUT`;
QEMU_TIMEOUT still limits each boot inside a test). Exit status 0 means every test passed or was skipped, 1 that a
test failed, crashed, timed out or the run was interrupted, 2 a bad command line.

Tests read results from the debug log, not from the screen. A program writes each line whole with syscall 26:
`# ready <who>` when it waits for keys (the shell prints `# ready shell` after its prompt, also while a program it
started still runs), `ok <n> <name>` or `not ok <n> <name> # <reason>` for a check, `1..<n>` as its last line, and
`# <text> <value>` for notes. The user library adds `# exit <status> <program>` when `main` returns, and the kernel
`# end <path>` when a process is gone (after `# fault <vector> <path>` if a CPU exception ended it; bytes of the path outside printable ASCII show as `?`). Syscall 27 ends
QEMU through the `isa-debug-exit` device that the test harness adds, and QEMU's status is `(code << 1) | 1`.
`scripts/qemu-lib.sh` reads all of it (`wait_shell`, `run_program`, `wait_ready`, `tap_check`, `qemu_wait_exit`), and
`programs/taptest` shows every line.

`./scripts/run-tests.sh --shard 2/4` runs the second of four shards: the selected tests are split into four parts
of about the same run time, by the seconds per test in `scripts/test-timings.json` (from a serial run). The
longest tests go first, each to the shard with the least work so far (the lower number on a tie); a test that
isn't in the file counts as the median. Shards are numbered from 1, every selected test is in exactly one of them
(a test named twice twice), and the split depends only on the selection and the file, so
`--list --shard 2/4` prints exactly what shard 2 runs, in the order it starts them (longest first). A shard can
be empty: it runs nothing and passes. A bad shard or timings file (`--timings` names another) exits with 2 before
any test starts. Relative paths on the command line are from the top of the repository.

When a run ends, the runner writes its reports into the run's directory: `results.json` (each test's name,
number, result, exit status, run time and output directory), `junit.xml`, and `summary.md`, a table of the tests
(failures first) with the totals, how many ran at once, the shard and the accelerator (with why it was chosen,
the QEMU version and the CPU model).
In CI, `summary.md` also goes into the job summary, only from the top-level runner (never from a runner inside a
test) and below 1 MiB. `failed/` keeps a copy of what each failed test printed and of its logs: debugcon, the
monitor log, the screen text and image, the debugger logs, but no disk images. A log over 1 MiB keeps its start
and end, a test keeps at most 8 MiB and a run 64 MiB, and `index.txt` next to the copy says what was cut or left
out. `--results DIR` puts the run's directory at DIR (new or empty) instead of `build/tests/runs/`.

`RORTHOX_ACCEL` picks the accelerator for every QEMU the tests start: `tcg` (the default), `kvm`, or `auto`
(KVM if a QEMU started with it reports `kvm support: enabled` and has QEMU's own PIC and PIT, else TCG). The
runner decides once, before the first test, and never runs a failed test again under TCG; with `kvm` and no
working KVM it exits 2 and runs nothing. KVM runs use `-accel kvm,kernel-irqchip=split`: only the local APIC is
in the kernel, so the PIC and PIT are the same QEMU models as under TCG (`isa-i8259` and `isa-pit` in
`info qtree`, which the KVM check looks for; QEMU 8.0 and later refuse `kernel-irqchip=off` with KVM), and a
test fails if one of its QEMUs didn't report KVM. `QEMU_CPU` sets the CPU model (default `qemu32`), and
`QEMU_FLAGS` may not choose the accelerator or the CPU. The KVM path is checked with a stand-in for QEMU
(`accelerator`) and has run on a hosted KVM machine.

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

Every test runs in a session of its own. The runner keeps what it prints in `output.log` in the test's directory
and shows it when the test ends, each line behind the test's name (`[heap] ok 2 heaptest ended with status 0`), so the
output of tests running at the same time doesn't mix and nothing a test prints is read as a CI command. When a test
ends, runs out of time or the runner gets TERM or INT (or its output is closed, as by `| head`), whatever is left
of it (QEMU, a debugger) is stopped, also when the signal goes to the runner's whole process group; a test that
leaves something running fails. Any other signal the runner can catch also stops its tests before it exits; KILL
can't be caught, and leaves the running tests behind.

The tests boot RorthOX headless in QEMU and drive it through the QEMU monitor: they type with `sendkey` and
wait for a marker on the debug log instead of sleeping. A test script prints its own results as TAP too: `check`,
`check_that` and `tap_check` in `scripts/qemu-lib.sh` each write `ok <n> <what>` or `not ok <n> <what>` (numbered from 1
in that script), `finish` the plan `1..<n>` and the verdict, and the runner's annotations show the `not ok` lines. A
program's own TAP lines stay on the debug log and are never printed with these numbers. The screen is read
straight from video memory only where it is the feature (the console, the panic screen, the GRUB menu), and then at
the program's `# ready` marker: a substring can be the typed command's own echo, a count of rows proves nothing new,
since older rows stay on the screen, and while the screen scrolls one row is briefly on it twice. Where a test
needs to know which task is the shell, or which process gets the keys, `scripts/tests/lib/guest-state.sh` stops
the guest through QEMU's gdbstub when the right task asks for a key and reads the task list there. The out-of-memory
tests fill the heap only once the shell has printed its prompt after the launch (it has freed its command nodes and
waits for keys) and the program has written `# ready` and waits for a key, so nothing but the program under test
allocates. The release tests (and `elf-segments` and `shell-command`) count free heap blocks once the program's `# end` (if one ran) is on the log and the shell has printed
its prompt. The exception tests wait for `# ready faulttest`, check the kernel's `# fault <vector>` line (the frame at the stub comes from the
gdbstub) and run `blank.elf` from the same shell afterwards; `task-list`, `sleep`, `elf-segments`, `shell-command` and `program-lookup` read the programs' results
and notes from the log (`program-lookup` takes the file a program ran from out of the kernel's `# end <path>` lines), and `sleep-idle` takes its looks at `# ready libtest` and the programs' `# ... sleeping` notes. The syscall tests (`user-pointers`, `command-arguments`, `program-arguments`, `raw-program`, `elf-limit`) run their `syscheck.elf` modes one after the other in one boot and count the program's `# end` lines (a refused list or file starts nothing, so there is none more); `syscall-path` and `clock` read their programs' results from the log too, and so do `fat-chain`, `fat-directory`, `fat-lookup` and `disk-read` (a launch that can't read its file gives `-EIO`, starts nothing, and the shell and the program that asked get the keyboard afterwards: a key reaches the program, `blank.elf` runs after it). The file tests (`file-open-long`, `file-unlink`, `file-mkdir`, `file-rmdir`, `file-rename`, `file-readdir`, `file-syscalls`, `old-image-read` and the kernel half of `image-layout`) read what `fstest.elf` and `filetest.elf` report from the log (one result per mode, an `# entry` line for each directory entry, the byte and file counts as notes), take the end of each run from its `# end` line and check the image the guest wrote with mtools and `fsck.fat`; `file-syscalls` still reads the kernel's table of open files through the monitor, since nothing else shows it. The console tests
read the screen with its colours (and the video memory after it) when the program has written `# ready` and waits
for a key and the shell has printed its prompt and waits too (`wait_ready`), so no print or scroll is halfway done;
while they type a line they wait until the row that shows it reads what it must. Some tests stop
the CPU through the gdbstub to check registers and memory (the out-of-memory test programs get their copies of the
kernel's heap table that way: no
test program reads kernel memory itself), and some compile the real kernel source with the host C compiler (with AddressSanitizer
where it matters) to check one function against every input (`host_check` in `scripts/qemu-lib.sh` builds and runs one such check). Tests that need extra programs (`programs/*test*`,
`programs/syscheck` and so on) add them to a copy of `bin/os.bin`, never to the real image.

The real out-of-memory tests (`heap`, `heap-oom` and the tests that run its cases, `open-oom`, `argument-oom` and
`elf-unwind`, and `print-oom`) fill the kernel heap from one program, and a per-process allocation budget
(`PROCESS_HEAP_LIMIT_BYTES`) stops that program long before the heap is full. So their QEMU part runs on a
pressure profile: the same source, copied and built in the test's own output directory
(`scripts/tests/lib/budget-profile.sh`), with only the copied `config.mk` setting the budget to 100 MiB, the whole
heap. Their host checks still run on the checkout. Each of them checks that it ran on the profile, that the
profile's kernel was built with that value, that the profile's `config.mk` differs from the checkout's only there,
and that the checkout keeps the shipped 8 MiB; the real image is never built with the bigger value. For most cases
the heap debugger also records which kernel allocation ran out (a breakpoint on the heap's one "no free run" return,
then the callers read from the stack): the page table, the ELF object or file buffer, the process, the step of
opening the file or argv that the case is about, so a refusal made before the heap is asked can't pass for the heap
running out. `print-oom` checks that no allocation failed at all. Under TCG that breakpoint slows down the heap
code, so the cases that fail only after the whole page directory is set up record it for argv alone.

Tests can run side by side. Every test boots its own copy of the disk (QEMU locks a disk image it writes) and only
reads `bin/`, `build/` and `programs/*/build/` (fixtures it compiles go to its own output directory); no test builds
the ISO. The runner gives every test it starts its own output directory and temporary directory: a run's output goes
to `build/tests/runs/run.XXXXXX/`, one numbered directory per test (`001-smoke/smoke/`), with each test's run time in
`durations.txt`; a new run removes the finished runs before it. A test reads its output directory from
`RORTHOX_TEST_ROOT` and its temporary directory (gdb and QMP sockets, the monitor pipe) from `TMPDIR`. Run
directly, as `bash scripts/tests/heap.sh` after `make all` (and `make iso` for `grub-boot` and `write-protect`), a
test writes to `build/tests/<name>/` (the smoke test to `build/smoke/`) and uses `$TMPDIR` or `/tmp`, so two direct
runs of the same test share a directory. A test stops its own QEMU, debugger and temporary files when it ends, also
on TERM. `test-isolation` checks all of that: two runners at once with the same tests, a TERM during start-up and
while the debugger is attached, and no change to the build.

| Area | Tests | What they prove |
|---|---|---|
| Boot and CPU setup | `smoke`, `boot-segments`, `kernel-bss`, `descriptor-tables`, `idt-load`, `interrupt-count`, `pic`, `pit` | the shell announces it is ready, runs `blank.elf` with arguments and it exits with status 0, and then a second program (status 0 again); the boot sector reads the kernel with flat data segments in DS, ES, FS, GS and SS, a 32-bit stack, DF clear and A20 on, also when the BIOS leaves DF set, A20 off and garbage in ESP (TCG only: TCG doesn't check segment limits); `.bss` is zero before C; GDT/TSS layout and limits; 256 IDT vectors; PIC remap and masks; the PIT divisor (11932), the milliseconds-to-ticks conversion, and what a tick does from ring 3 (acknowledge, count, wake, switch) and from the idle loop (count, wake, return) |
| Test protocol | `test-protocol` | `taptest.elf` run through the shell: two passed checks end with a plan that matches them and status 0; a failed check shows as one `not ok` with its reason, status 1, and the harness reports it; arguments arrive in order; every bad pointer, over-long (256 characters), non-printable or kernel-looking line given to syscall 26 and every exit code outside 0-127 given to 27 (-1, 128, 256) is refused and nothing of it reaches the log, while a 255-character line arrives whole; a ring-3 page fault gives one `# fault 14` and one `# end` and no exit status, and the shell still starts a program afterwards; a program started through syscall 6 as `blank.elf//` with a newline, 0x01 and ESC after it ends with one printable `# end` line (the kernel logs paths with `?` for such bytes) and no line of its own; two more boots end QEMU through the exit device and QEMU's status is the guest's (0 and 1) |
| GRUB boot | `multiboot-header`, `grub-boot` | the Multiboot header fields and their bounds in `kernel.bin` (no QEMU needed); the ISO boots through the GRUB menu and runs `blank.elf`, and a second boot from a disk whose boot sector only loops checks through QEMU's gdbstub that the Multiboot entry, not the boot sector, sets up the GDT, segments and stack |
| Kernel size | `fat-size` | the kernel objects linked in a copy of the Makefile with a padding object give a `kernel.bin` of exactly the 101,888 bytes the boot sector loads, which is accepted, and one byte more is refused with no `kernel.bin` left; and the host checks of the FAT code (`fat-write`, `fat-cache`, `fat-cursor`, `fat-write-cursor`, `fs-path`, `fat-chain`, `fat-entry`, `fat-lookup`, `fat-directory`, `file-read`) pass again built with `-Os` (`HOST_OPT=-Os`, host parts only) |
| Disk image build | `image-refresh`, `image-layout`, `old-image-read` | in a copy of the tree: one `make` after a change to `shell.c` or the user library puts the new `shell.elf` and `blank.elf` into `bin/os.bin` (the bytes `mcopy` reads back are the built files); a `make` with nothing to do, a rebuilt test program or a relinked shell with the same bytes leaves `os.bin` as it was, so a file written into the image stays (no QEMU needed); `bin/os.bin` has every BPB field of the layout above (the sizes come from the build's copy of `config.mk`), is exactly as long as its volume, has the kernel padded up to the first FAT, two equal FATs with an entry for every cluster, the root label entry and a FAT16 cluster count, `mkfs.fat` with the same values gives the same geometry, a one-byte file takes one cluster, every root slot but the label's can be used and the next file is refused (by mtools and by the kernel), and `fsck.fat -n` finds nothing on any of these; the kernel boots from an image with the old layout (64 KiB clusters, 64 root entries) and reads its files, one split around another file's cluster, byte for byte through syscalls 13, 14, 16, 17 and 18 without changing the image |
| Exceptions and privilege | `exception-frames`, `exceptions`, `kernel-exceptions`, `panic`, `panic-screen`, `task-flags`, `tss-io` | one frame layout for every vector; only the syscall and debugging gates are open to ring 3; a user fault ends only that program (one `# fault <vector>` and one `# end` on the log and no exit status, the heap back where it was, the same shell starts a program afterwards, also when the faulting program's child owns the keyboard and gets its next key); kernel faults panic and stay halted; each task keeps its EFLAGS; ring 3 can't touch I/O ports |
| Memory | `heap`, `heap-free`, `heap-oom`, `print-oom`, `user-pages`, `isolation`, `write-protect`, `null-page`, `process-limit` | oversized requests fail; bad frees are ignored; running out of heap while starting a program is an error, not a crash, and starts nothing; print and printc still work with the heap full; memory from `malloc` and a raw program's memory and stack are zero to the end of the page, even when the block held other data before, and syscalls still accept only the bytes that were asked for; a program gets a page fault on every page it does not own (kernel code and data, the heap table, the screen, the stacks, page tables, another running program's memory, a page it freed that the kernel now uses) and can still use its own data, stack, allocations and code (a write refused that way leaves the file it opened empty, and `fsck.fat` finds nothing on the disk afterwards); a mapping the kernel can't make in full (a missing page table, a range past 4 GiB) changes no page table entry at all, and a page whose unmapping fails stays allocated; on both the disk and the GRUB boot, CR0.WP is set and a store the kernel itself makes to a program's read-only code page is a page fault (error 0x3) that stops the kernel, with the page unchanged; on both boots, a kernel read or write at address 0 is a page fault (CR2 0, error 0x0 for the read, 0x2 for the write) that stops the kernel, with a process's page directory loaded and with the kernel's, and the pages after page zero stay mapped; a program's own write to address 0 is a page fault (`# fault 14`) that ends only that program; a program's `malloc` memory and copied arguments, each rounded up to whole pages, can't go past `PROCESS_HEAP_LIMIT_BYTES` (one byte over is refused while the heap still has room, a freed allocation gives its whole charge back, bad frees give nothing back, a corrupted count never lets more in, and a free that would take the count below zero stops the kernel), and a child started by a program that holds its whole budget still gets a budget of its own |
| Disk and FAT16 | `disk-read`, `fat-chain`, `fat-directory`, `fat-entry`, `fat-fixtures`, `fat-lookup`, `file-descriptors`, `file-read`, `path-release`, `open-oom` | ATA status checks; ATA writes, flushes and IDENTIFY against a model of the drive's ports (every error at every phase, nothing sent after a failure); the byte streamer only reads a sector first when it writes part of it and leaves the bytes around a write alone; cluster chains; reserved and bad FAT values; lookups and seeks stay in bounds; a directory that can't be read makes a launch fail with `-EIO`, with nothing started and the keyboard left with the program that asked; a missing file is told apart from other open errors; every descriptor slot works; failed opens give their memory back. The tests that depend on the disk layout (`disk-read`, `fat-directory`, `fat-entry`, `fat-lookup`, `file-read`, `fat-write`, `file-syscalls`, `isolation`) build the old layout themselves (64 KiB clusters, 64 root entries, a 16 MiB file under a 61,029-cluster volume), whatever layout `bin/os.bin` has; `fat-fixtures` checks those images against the build (boot code, kernel and programs) and checks the `fsck.fat` check they share: an image is clean only when `fsck.fat -n` exits 0 and prints nothing but its version and summary lines with the expected cluster count, and an image damaged on purpose must give exactly its expected exit status and findings |
| Writing files | `fat-write`, `fat-image-model`, `file-syscalls` | `fat-write` runs the real FAT16, VFS and streamer code on the host against a disk model that tracks what was flushed: create, append, truncate and overwrite give the right bytes and leave both FATs equal, every chain exactly as long as its file and no lost clusters; 1807 crash points (cut at each flush, keeping none, all, one or all but one of the sectors written since the last flush) all leave every file with a valid chain in both FATs that covers its size, no cluster shared and the old data intact (lost clusters are allowed); with each disk write, flush and read of an append failing in turn, the call fails and the position stays put, and after a failed write or flush every later write is refused while reads still work; bad names, full directories, a full disk, broken chains and different FAT copies are refused before anything is written; nothing is allocated past the disk's real end. `file-syscalls` boots a copy of the image with `filetest.elf` and uses syscalls 13-18 from ring 3: write and read back more than 4 KiB in short pieces, append after a seek, truncate, copy `blank.elf` and run the copy, bad handles, paths, buffers and stack operands, 16 handles and the 17th refused, handles private to a process, a full disk and a full root directory, and all handles closed after an exit or a fault (read from the kernel's table). Then mtools and the FAT on the host check every file, and a second boot reads everything back. Both use the old layout with a root label entry, and `fsck.fat -n` must find nothing at all before and after the writes. `fat-image-model` checks the image disk that host checks of the FAT code can share (`scripts/tests/host/fat-image.h`): written sectors stay pending until a flush, a failed write or flush changes nothing, the n-th read, write, flush or allocation fails on request, writes past the reported capacity are refused, and the crash cuts it takes (the flushed sectors plus none, a prefix or a chosen subset of the pending writes, also with one sector written more times than the image has sectors) give the images worked out by hand; on the old layout with a root label, mtools reads back a file the real FAT code wrote on it, `fsck.fat -n` finds nothing on that image, and a copy with one byte of the second FAT changed gives exactly the "FATs differ" finding |
| FAT sector cache | `fat-cache` | the real FAT16, VFS and streamer code on the host image disk, counting every sector read: 1024 lookups in one FAT sector read it once; a 520-cluster file read with one call reads each FAT sector at most once per run of its links and never the second FAT; a lookup in another sector reads that one, and a chain whose every link changes FAT sector reads back in its order; after a failed sector read, a write of the first FAT, a failed write or flush, or a write preparation, the next lookup reads its sector again and sees the disk's value; files rewritten after a warm read, and a file written with two calls on one handle, read back and leave both FATs equal; a warm cache never hides FATs that differ on the disk (`-EIO`, nothing written) |
| Read cursors | `fat-cursor` | the real FAT16, VFS and streamer code on the host image disk, with a 16-cluster file whose links alternate between two FAT sectors, so that each link followed costs one FAT sector read: reading it whole with `file_read` or `fread`, 1 or 4096 bytes per call, follows at most 15 links (one per cluster boundary); reads that end exactly at a cluster boundary, start at one or cross one give the right bytes; forward seeks walk on from the last cluster read, backward seeks read the right bytes, and two open files keep their own place; a refused seek leaves the position and the place in the chain alone; when any one disk read of a read fails, `file_read` keeps its position and `fread` the items read before it, and the retry reads the right bytes; a reader whose file another handle truncates and writes again elsewhere sees end of file, then the new bytes, never the old clusters (filled with poison); a chain looped back to its start under a size past the longest chain the volume can have gives `-EIO` for a read past that chain, also with the cursor right before it; both images pass `fsck.fat -n` |
| Write cursors | `fat-write-cursor` | the real FAT16, VFS and streamer code on the host image disk, with files whose every cluster is in another FAT sector, so that each link followed costs one FAT sector read: 64-byte writes over an 8-cluster file follow at most one link per cluster and take no heap memory; growing a file by 64-byte writes or appends follows no link and takes at most 16 bytes of heap per new cluster; a handle whose file another handle truncated and wrote again on other clusters, or grew, writes to the file's current clusters; two appenders taking turns each append at the current end; a peer's write that keeps the size doesn't make an appender walk the chain again; a write one cluster bigger than the free space gives `-ENOSPC` and changes no sector, no heap memory and no position; a FAT read that fails before any data is written leaves the position and the bytes as they were, one that fails in the middle of an overwrite gives `-EIO`, keeps the position, leaves the bytes already written and turns writes off; an append whose FAT or directory write fails leaves the position, the size and the bytes a reader sees as they were; the disk sees the data, the new clusters in FAT 1 and in FAT 2, the old last cluster's link in each, then the directory entry, each followed by a flush; every image passes `fsck.fat -n` |
| Paths | `fs-path` | the old path rules stay as they were: what `file_validate_path`, the path parser, `fopen_status` and `file_open` give for 1113 paths (every byte at four places in a name, 8.3 lengths, 104-112 characters around the 108-byte limit, drives, separators, dots and spaces) equals the recorded matrix byte for byte; the second path parser (for longer names, used by syscalls 20, 21, 22, 23, 24 and 25) takes paths of at most 259 bytes that start with `0:/`, 1-128 components of 1-255 printable ASCII characters without `"`, `*`, `:`, `<`, `>`, `?`, `\` or a vertical bar, and no empty, `.` or `..` component and none that starts or ends with a space or ends with a dot; it never reads past 260 bytes of its input, allocates once per path and nothing for a refused one, leaves nothing allocated when an allocation fails, and an open with it of a read-only program for writing or appending is `-ERDONLY` and writes nothing |
| Long names, reading | `fat-vfat-read` | the real FAT16, VFS and streamer code on the host image disk, with long names written by mtools on the old layout and on a volume with 512-byte clusters: the extended open (syscall 25 calls it) finds a file by its long name in any letter case or by its short alias, also through long-named directories and when the name crosses a sector or a gap in its directory's cluster chain, and reads the bytes mtools wrote; a damaged long name (checksum, ordinals, the LAST flag, type byte, first-cluster word, padding, more than 255 characters, characters outside printable ASCII or not allowed in names, `.` and `..`) is unknown, and so is every shorter piece of it, while the short alias still opens the file; the volume label is never a file, a directory with a bad first cluster gives `-EIO`, and so does a name that two records answer to; every failed allocation or disk read gives an error and leaves nothing allocated; the old entry points give what they gave before; a short name's bytes outside printable ASCII show as `?` and match no path; checksums agree with mtools, and listing a directory allocates nothing; `fsck.fat -n` finds the valid images clean and gives each damaged one exactly its recorded findings |
| Long names, writing | `fat-vfat-name` | the extended open writes long names (see the creating row); the pieces under it are checked on the host with the real `vfat.c` and `fat16.c` on the image disk, against names mtools stores and records packed by the fixture script: the short alias (uppercase 8.3 stays as it is, lower and mixed case get a long name and no tail, the last dot starts the extension, spaces and other dots drop out, `+ , ; = [ ]` become `_`, extensions are cut at three characters, `~1` otherwise), long-name entries of 13, 26 and 255 characters equal to the packed ones byte for byte (ordinals, last-piece flag, checksum, padding), an output that is too small refused and left alone, checksum known answers, tails `~1` to `~999999` and what is not a candidate; the choice of a free alias sees live aliases, long names (but not one in front of a deleted record) and a volume label (a name whose own alias is taken is `-EISTKN`), sets no bit outside its bitmap for a tail far above it (`L~999999.TXT`), allocates one bitmap of at most 16,385 bytes (checked with guard pages around it in a 65,536-slot directory) and none for an alias that needs no tail, answers `-EIO` before allocating for a directory that is already bigger, stops with `-EIO` when the chain loops after the directory was sized, and gives an error with nothing left allocated when any allocation or any disk read fails; `fsck.fat -n` finds the largest-directory image clean |
| Directory growth | `fat-directory-grow` | the extended open grows subdirectories (see the creating row); the pieces under it are checked on the host with the real `fat16.c` on the image disk, with 512-byte, 2 KiB and 64 KiB clusters (the 64 KiB one runs every case but only some of the failure positions): room for 1 to 21 record slots is found in a full subdirectory by taking free clusters (in their order, never assuming they sit next to each other or the old tail; two clusters with 512-byte clusters), across the end of the old cluster, or in deleted slots across fragmented clusters; the root never grows (`-ENOSPC`, also one slot short); a long-name set left without its short entry at the end of a directory is not built around and neither is a live record behind an end mark (`-EIO`), while a deleted slot after the orphan set is used; the 65,536-slot limit (full `-ENOSPC`, one cluster short takes one more, a cluster over `-EIO`, a free last slot takes one record and not two) and the extended lookup reading a 65,536-slot directory whole and refusing one whose slot 65,537 is an end mark; room in the 0x00 end of a directory puts the new end mark in the slot after the run, in the next cluster of a fragmented chain when the run ends a cluster; a drive that ends inside the directory chain gives `-EIO`; reserving writes and allocates nothing and leaves its output alone on an error, with every disk read of it failing in turn; extending zeroes the new clusters, flushes, links them in both FAT copies and only then the old tail (five flushes), no crash cut or subset of pending writes exposes an uninitialized cluster, and a failing write, flush or read at every position leaves a readable chain and stops later changes; `fsck.fat -n` finds the grown directories clean, `mdir` lists no record that was not there, and the orphan images are the ones it reports as orphaned; opening files and loading programs the way syscalls 13, 6 and 7 do from a directory that mtools grew, from one of 2 MiB and from one over 2 MiB leaves nothing allocated, also with every allocation failing in turn |
| Long names, creating | `fat-vfat-write` | the extended open (syscall 25 calls it; the `file-open-long` row checks that call) creates, truncates and appends files with long names, checked on the host with the real `fat16.c` on the image disk: a 251-character name (20 long-name records and the alias, 21 slots; 247 characters in a subdirectory) in an empty root, in a full directory that has to grow (512-byte and 2 KiB clusters), in a root with exactly 21 free slots, in 21 deleted long-name slots and in front of a deleted record (the end mark replaces it) gets the records mtools writes, in the expected slots, and reads back, appends, truncates and remounts; every long-name record is durable before the short entry is first written, and in every crash cut of every write and flush (every subset of the pending sectors) a live short entry has all its records; every allocation, every write and flush and a sample of the disk reads failing in turn leaves nothing allocated, writes nothing before the first write and stops later changes after a failed write; names of 8.3 in three letter cases, of 13 and 26 characters and in a subdirectory are made, a name whose alias is the volume label's is `-EISTKN`, a missing parent is not made and a directory is not a file; a live record behind an end mark, an orphan long name and a full or one-slot-short root are refused with nothing written; an existing file whose long name is damaged, non-ASCII or marked with the attribute bits 6 or 7 over 0x0F reads through its alias and gives `-EIO` to write (an attribute of 0x28 is a volume label, not a long-name record); a read-only parent blocks a new name, not writing a file in it; a subdirectory record without a data cluster is `-EIO` and nothing is written; a directory reservation that went stale before the extension (clusters taken by another file, FAT entries changed, a damaged reservation) gives `-EIO` with nothing written, and a drive that ends inside the needed clusters gives `-EIO` or `-ENOSPC`; the old entry point keeps its results, its 17 writes and 15 flushes and every byte it changes; `fsck.fat -n` finds every image the kernel left clean, `mdir` and `mtype` show the names and the bytes, and every crash state has only orphaned long-name parts or lost clusters to report, nothing once the file is live |
| Opening by long name | `file-open-long` | syscall 25 from ring 3 and the real handler, handle table and file system code on the host image disk. On an image made with mtools (a directory with every slot used, a read-only file, the volume label), `fstest.elf open-long` creates `Mixed.txt`, a long name and a 259-character path, grows the full directory, reads, appends, seeks, truncates and stats with calls 14-18 on the handles it gets, and gets the refusals: an unterminated 260-byte path, NULL, kernel and half-owned pointers, a bad mode, bad stack operands, a missing or malformed path, a directory or the root in every mode, the volume label (`-ENOENT` to read, `-EISTKN` to create), a read-only file and a 17th open (`-EMFILE` before the path syntax, nothing truncated or created, the 16 handles intact; a bad pointer is still `-EINVARG`), while 13 still refuses long names and a full directory. The host check runs the order of refusals (operands and path copy, then the handle, then the syntax, then the file system), the extended policy reaching the file system, every error from below leaving the slot free and nothing allocated, and every allocation failing in turn, also on the way to growing the directory, with a retry that works. Afterwards mtools reads every file created and finds none that was refused, the read-only file, the label and the other files as they were, the full directory grown from one cluster to two with its old records unchanged, and `fsck.fat -n` clean |
| Removing files | `file-unlink` | syscall 20 from ring 3 and the real handler, handle table and file system code on the host image disk. On an image made with mtools (files in the root and in a subdirectory, three long names whose records cross a directory sector, an empty file, a read-only file and directory, the volume label), `fstest.elf unlink` removes files by their 8.3 and long names (in the root and in a subdirectory, by the alias, an empty one), makes the name free again, and gets the refusals: a directory, the root, `.`, `..`, a bad path, NULL, kernel and half-owned pointers and an unterminated 260-byte path (`-EINVARG`), a missing file and the volume label (`-ENOENT`), a read-only file and a file in a read-only directory (`-ERDONLY`), and a file open through 13 or 25, by either name (`-EISTKN`; removable once closed). The host check runs the order of refusals (operand and path copy, then the path syntax with no disk access, then the file system), every refusal writing nothing and leaking nothing, a long name that doesn't decode (`-EIO`), every allocation, write and flush failing in turn (`-ENOMEM` or `-EIO`, later changes stopped), the order of the writes (short record, long-name records, FAT 1, FAT 2, each flushed; an empty file needs the record only) with every crash state of every cut keeping the rule that a freed cluster means the name is gone, and a directory handle of the kernel's own that neither blocks the files in it nor lets the directory be removed. Afterwards mtools finds none of the removed names, every record of them marked `0xE5` with its other 31 bytes unchanged, all 9 clusters free in both FATs, the other files, their attributes and the label as they were, and `fsck.fat -n` clean |
| Creating directories | `file-mkdir` | syscall 22 from ring 3 and the real handler, handle table and file system code on the host image disk. On an image made with mtools (a file, a subdirectory with a file in it, a read-only directory, a directory whose one cluster is full, the volume label, root entries placed so that a long name's records cross a root sector, every free cluster filled with `0xA5`), `fstest.elf mkdir` makes 70 directories (a long name in the root, a short one, nested ones, one inside an old directory, one in a directory that must grow, and the 63rd entry of a directory that grows past its first cluster), sees each one empty and listed, and gets the refusals: an existing file or directory by its long name, its alias or in another letter case, and the volume label (`-EISTKN`), a missing parent (`-ENOENT`), a file as a parent (`-EIO`), a read-only parent (`-ERDONLY`), the root, `.`, `..`, a bad path, NULL, kernel and half-owned pointers and an unterminated 260-byte path (`-EINVARG`). The host check runs the order of refusals (operand and path copy, then the path syntax with no disk access, then the file system), every refusal writing nothing and leaking nothing, no room for the new cluster or for the parent's growth (`-ENOSPC`, nothing written), every allocation, write and flush failing in turn (`-ENOMEM` or `-EIO`, later changes stopped), the order of the writes (the zeroed cluster with `.` and `..`, its end in FAT 1 and FAT 2, the parent's growth, the long-name records, the short record last, each flushed) with every crash state of every cut keeping the rule that a live name is a directory whose cluster is zeroed and ended in both FATs, and the name taken afterwards. Afterwards mtools and raw reads find each directory with attribute `0x10`, size 0, its chain ended in both FATs, `.` pointing at itself and `..` at the parent's first cluster (0 for the root), the rest of its cluster zero and the long-name records right; a file made through 25 inside a new directory reads back; the refused names, the other files, the label and the read-only directory are as they were, the free clusters are down by exactly the clusters used, and `fsck.fat -n` finds the image clean; on a 512-byte-cluster volume (a parent with 2 free slots) a 254-character name that needs two growth clusters is created with a child cluster that is neither of them, and the crash cuts (a sample, as 21 writes are pending) keeping the order |
| Removing directories | `file-rmdir` | syscall 23 from ring 3 and the real handler, handle table and file system code on the host image disk. On an image made with mtools (empty directories with a short and a long name, a nested one and a nested one with a long name, a directory grown to 3 clusters of deleted records, one whose only entry was deleted, directories holding a file, a hidden file with a dot-prefixed name and a child directory, a read-only empty directory and a read-only parent, the volume label, and a directory with an orphan long-name record planted in it), `fstest.elf rmdir` removes empty directories by their 8.3 and long names (in the root, nested, by the alias, grown, and after `mkdir` made them, one of them grown past a cluster), makes the name free again, and gets the refusals: a directory with a file, a hidden file or a subdirectory in it (`-EISTKN`; removable once emptied), the orphan record (`-EIO`), a read-only directory and a directory in a read-only parent (`-ERDONLY`), a file (`-EINVARG`), a missing name (`-ENOENT`), a file as parent (`-EIO`), the volume label (`-ENOENT`), the root, `.`, `..`, a bad path, NULL, kernel and half-owned pointers and an unterminated 260-byte path (`-EINVARG`). The host check runs the order of refusals (operand and path copy, then the path syntax with no disk access, then the file system), every refusal writing nothing and leaking nothing, 19 damaged directories (wrong `.` or `..` records, a live record after the end of the records, an orphan long-name record, a label or a dot-prefixed record inside, a loop or a bad cluster in the chain: `-EIO` with no hang), a directory held open by the kernel's own handle, every allocation, write and flush failing in turn (`-ENOMEM` or `-EIO`, later changes stopped), the order of the writes (short record, long-name records, FAT 1, FAT 2, each flushed) with every crash state of every cut keeping the rule that a freed cluster means the name is gone and the directory's clusters are never written, and 63 children made and removed again giving every cluster back. Afterwards mtools and raw reads find every record of the removed directories marked `0xE5`, all 10 clusters of their chains free in both FATs and nothing else freed, FAT 2 equal to FAT 1, the refused directories, the files, the label and the boot area as they were, and `fsck.fat -n` reports only the planted orphan (exit 1, and clean on a copy without it) |
| Renaming and moving | `fat-rename` | the file system code's rename and move (a host check of the real file system and handle table code on the image disk model, with AddressSanitizer and UndefinedBehaviorSanitizer). On an image made with mtools (a short and a long named file, a read-only file, nested directories, a directory with a long name, a full directory of 62 files, a read-only directory, a directory with a file held open for appending): the path syntax with no disk access, every refusal (missing and label sources, existing targets by short, long, alias and case, read-only objects and parents, open files and directories) writing nothing and leaking nothing, a rename to itself being a no-op, a directory refused into itself or anything below it by its clusters (not by the text of the paths: aliases and other letter cases too), 14 damaged images (a full root, an orphan long name, a wrong checksum, wrong `.` and `..` records, loops: `-ENOSPC`, `-EIO` or `-EINVARG`, no hang), every allocation, write and flush failing in turn and every crash cut of the write order (new long names, old short entry, old long names, `..`, new short entry) keeping the rule of never two live names, and an open handle writing on after its directory moved. Afterwards mtools and raw reads find the old slots marked `0xE5`, the record bytes and chains kept, every moved directory's `..` right, FAT 2 equal to FAT 1 and no other cluster changed, `fsck.fat -n` finds the result clean, and exactly reports the two stop states the check exports (new names written with the old one live; old name gone with the new entry not written, 2 clusters lost) |
| Renaming through syscall 21 | `file-rename` | syscall 21 from ring 3 and the real handler, handle table and file system code on the host image disk. On an image made with mtools (a short and a long named file, a read-only file and directory, nested directories, a directory with a long name, a directory with a file for an open handle, empty files until exactly two root slots are free, the volume label, every free cluster filled with `0xA5`), `fstest.elf rename` renames and moves files and directories by their 8.3 and long names (a short name to another, a long name into a nested directory, a nested file to a long name, a directory with a long name into another directory and a file moved into it afterwards, a nested directory to the root, a directory with an open file inside, the same record in another letter case) and gets the refusals: a name that exists by its short name, long name, alias or other case, file or directory, and the volume label (`-EISTKN`), a file open through 13 or 25 by either name (`-EISTKN`), a missing source or parent and the label as a source (`-ENOENT`), a file as a parent (`-EIO`), a read-only object or directory, or a move into one (`-ERDONLY`), no room in the root (`-ENOSPC`, the source untouched), a directory into itself or below it (`-EINVARG`), the root, `.`, `..`, a bad path, NULL, kernel and half-owned pointers and an unterminated 260-byte path as either operand (`-EINVARG`; a refused rename with a valid name goes right before the bad second pointers other than the unterminated path, so a second path that was not checked would be used). The host check runs the old path copied first from operand 0 and the new path second from operand 1, a failing copy of either path before any lookup (with a valid name left in the new path's buffer), the path syntax of both paths with no disk access, every refusal writing nothing and leaking nothing (the image byte for byte as it was after `-ENOSPC`), every allocation failing in turn, and moves with the old slots gone and the new alias live; the order of the writes and the crash cuts are `fat-rename`'s. Afterwards mtools and raw reads find the old slots marked `0xE5` with their other bytes kept, the new names and aliases, the record bytes, stamps and chains kept, `..` right in every moved directory, FAT 2 equal to FAT 1, the refused objects unchanged in place and no other cluster changed, and `fsck.fat -n` clean |
| Random file operations | `fat-random` | seeded random operations on the real file system and handle table code on the host image disk (AddressSanitizer and UndefinedBehaviorSanitizer), checked against a model of the directory tree that shares no file-system code with the kernel (it only uses the kernel's string and memory helpers), on three volumes with three fixed seeds each: `bin/os.bin` (2 KiB clusters), a 16 MiB volume with 512-byte clusters that starts with a long name written by another implementation (`Quarte~1.txt`, alias `ZZZZZZ~7.TXT`) and the untouched old layout (64 KiB clusters, 64 root entries). A run is about 1,500 operations (700 on the old layout): create, truncate, append and read back files, handles that read, write and seek, unlink, mkdir, rmdir, rename and move of files and directories (short and long names, alias spellings, other letter cases, onto an existing name, into itself, below a missing directory), listings and remounts, each through the old open call (13) or the extended one (25), with fixed scenarios in between: a directory filled to its last slot (the old call refuses, the extended one grows it, the root never grows), directories of long names grown over several clusters and drained from the front before `rmdir`, a reader that outlives a truncation and the reuse of its clusters, a file that is open and so can be neither unlinked nor renamed, long names that need `~N` tails beside a long name that spells the first alias. The model says what every call returns and what every listing and read shows (short aliases included), and every 64 operations and at the end all of it is compared; a difference stops the run, and the ledger is cut down to a short failing sequence that is printed. Every run must reach each operation class often enough (refusals because a file is open and refusals because the target name exists are counted apart) and every fixed scenario, or the check fails. A replay of a failing sequence that hangs is cut off after 20 seconds. The old create next to a long name with another alias leaves two records for one name (the extended open gives `-EIO`: a known limit of the old call). Afterwards `mtools` lists the final image as the model says (names, aliases, sizes, bytes by hash, read-only flags) and `fsck.fat -n` finds it clean |
| Listing directories | `file-readdir` | `fstest.elf` lists the root and a subdirectory through syscall 24 from ring 3 and the real file system code lists them on the host: both must equal what mdir and mattrib say (long names, short names, sizes, hidden and system bits, the cursor after each entry), with no `.`, `..`, volume label or deleted entry; the end of a directory gives 0 and leaves the output alone, a cursor past it `-EINVARG`, a cursor inside a long name its short name; every byte of an entry is set; a NULL, kernel, read-only or too short output buffer, a NULL, kernel or unterminated path and an unreadable operand give `-EINVARG` before the directory is read, with nothing written (also at the end of a directory, where a good call writes nothing); every failed allocation or disk read gives an error and leaves nothing allocated; a full listing of a 1,278-entry directory in 80 scattered clusters reads each directory sector about once (no rescan from the start), at most 81 FAT sectors per call; `fsck.fat -n` finds both images clean |
| Programs and processes | `elf-segments`, `elf-unwind`, `elf-limit`, `raw-program`, `load-unwind`, `process-release`, `process-exit`, `task-list`, `syscall-path`, `program-arguments`, `command-arguments`, `argument-oom`, `user-pointers`, `program-lookup`, `program-lookup-config`, `config-values` | ELF segments get their own memory; bad ELF files are refused; an ELF file over `ELF_FILE_LIMIT_BYTES` is refused right after its magic, before its buffer is allocated or the rest of it is read, and is never run as a flat binary; raw programs must fit the load window; failed loads give everything back; finished programs free their memory; ending a process whose program type the kernel doesn't know is refused before anything is freed (the exit syscall then stops the kernel), and allocations that couldn't be unmapped are freed once the page tables are gone; the task list stays linked, and a parent can end while its child lives on and owns the keyboard; every syscall checks the user memory it reads or writes; a program name too long for the kernel's path buffer is refused and starts nothing; bare names are looked up in the search list in order, the first match wins, only a missing file moves on, and `argv[0]` stays as typed; bad `PROGRAM_SEARCH_PATHS` values stop the build, and so do key codes outside 0x100-0xFFFF and duplicate key codes or syscall numbers in `config.mk` |
| Sleeping | `sleep`, `sleep-idle`, `task-list`, `pit`, `clock` | `sleep(0)` returns 0, negative and too-big values return -2; a sleep lasts at least `ceil(ms / 10) + 2` ticks while another program keeps running, then returns 0 with registers and stack unchanged; sleeping tasks are never picked, every due sleeper wakes on its tick (also across the 2^32 wrap of the tick counter), and a freed sleeper leaves nothing behind; with every task asleep the CPU sits in `hlt` in ring 0 with interrupts on and the kernel's page directory, a key or an NMI doesn't wake the sleeper (the key is read after it wakes), and the idle stack doesn't grow; `rorthox_get_ticks()` goes up as ticks arrive, returns every value unchanged (also with the high bit set) and reads nothing from the user stack, not even with a garbage `esp` |
| x87 and SSE | `fpu-state` | two programs' x87 and SSE registers (values, control word, `XMM0-7`, `MXCSR`) survive timer switches with no syscall in between, sleeps and syscalls while the other program uses its own: each checks its arithmetic, and QEMU monitor samples taken while they run show each program's own registers; a new program starts clean while its parent's state is in the CPU, and after a program ended by exit or a fault, in that program's task block, which the kernel never writes that program's last state into; a sleeping program's registers stay in the CPU while the kernel idles; an unmasked x87 divide by zero ends the program at its `fwait` (a #MF from ring 3, seen at the exception stub), also when the error was left pending while the program was switched away by the timer or a sleep, or made syscalls, and the other program running meanwhile keeps its registers and never sees the error; a program that exits or faults with the error pending leaves it to no one (the host model checks that the task the kernel loads next doesn't get it), and the next program in its task block starts clean; on both boots and on a Pentium III CPU model (SSE without SSE2), and on CPU models without FXSAVE or without SSE the kernel stops with its unsupported-CPU message before it changes CR0 or CR4; a host model of `task.c` checks every save and restore, also when the owner is freed and its block reused |
| Console, keyboard, user library | `tty-scroll`, `tty-backspace`, `printc`, `formatting`, `keyboard-burst`, `keyboard-queue`, `keyboard-scancode`, `keyboard-extended`, `readline`, `readline-edit`, `strtok`, `shell-command`, `rtc-helpers`, `boot-clock` | scrolling and backspace; colours, and the key and cursor syscalls pass their values whole; bounded formatting, and no `sprintf` or `vsprintf` in the kernel; the time strings fit their allocation, with any number of time letters in the format and clock values up to 255, and are NULL when an allocation fails; the boot clock shows HH:MM:SS with leading zeros on both boots; no lost keys; a full key queue keeps unread keys and every key value comes back unchanged; the decoder for every key with Shift, Caps and Num Lock, plus the E0/E1 sequences (fake shifts, Print Screen, Pause); the special keys, Shift symbols, Caps Lock and Num Lock as QEMU sends them; cursor moves stay on the page and change no text; line editing in the middle of a line, across a row edge and while the screen scrolls; `strtok` (host check of the user library's C file); the shell's command list is freed after every command, a command is never run from a list cut short by a failed allocation, and a command of more than 32 words runs nothing |

`ci-annotations` checks that CI names failing tests in error annotations, including escaped failure output, without QEMU.
`runner` checks the runner itself with small scripts instead of QEMU: exit statuses (pass, skip, fail, a crash, a
test that hangs past `--timeout`) are kept, no more than `-j` tests run at once, `-j 1` keeps the order, nothing a
test started outlives it (also after TERM or INT to the runner), and no output line of a test can pass for a CI
command (`::error`, also after a carriage return); `--shard` splits a selection exactly, by the timings, and a bad
shard or timings file runs nothing.
`runner-startup` holds a test the runner has just started before it has a session of its own (a `setsid`
stand-in): TERM, INT, `--timeout` and USR1 (a signal the runner doesn't trap, handled by its exit cleanup) still stop
it there, by its own process and not the runner's session, it
ends up interrupted or timed out, not passed, the next test doesn't start after TERM or INT, and nothing of it is left.
`ci-artifact` checks the build archive manifest, checksums and member safety before extraction, including unsafe tar
headers and missing files. `ci-image` checks the minimal build context, digest and container launch boundary;
`ci-image-job` checks archive integrity and publication order. `workflow` checks the security rules of both workflows (empty top-level permissions, read-only job permissions, pinned first-party actions, no persisted checkout credentials, no `${{ }}` in a command, secrets only in the publication job, no masked required job, timeouts) with `scripts/workflow-lint.py`, plus the final job's handling of failed, missing and malformed shard reports, without QEMU (it needs PyYAML).
`select-tests` runs the CI test selector on throwaway git repositories, one row per rule: documentation only,
tests (with the tests that run them), shared helpers, sources, deleted and renamed tests, type changes,
symlinks, submodules, `.gitattributes`, odd file names, empty diffs, missing or rewritten history, pull request
merge bases, `main` pushes and scheduled runs, each with the exact test list and output it must give. It also
fails when a test in `scripts/tests/` runs another one that a change to that one wouldn't select.
`reports` checks the reports with small scripts: they agree with the run, `junit.xml` parses back, test names with
Markdown, XML and control characters are escaped, the summary keeps to its size limit, `failed/` holds only the
failed tests' output and logs within its limits, and a failing test fails only its own shard and shows up in that
shard's reports and annotations.
`debugger-step` checks the tests' own gdbstub helper against a fake stub, without QEMU: QEMU can report a single
step as finished without having run the instruction, so stepping off a breakpoint is retried a few times and then
fails instead of hitting the same breakpoint twice. A second fake follows what QEMU 8.2's source does under KVM
(read from the source; on a KVM host only the breakpoint limit is checked so far, see `kvm-debugger`):
registers and memory come from a copy that only a full register read refreshes, there are at most 4 hardware
breakpoints, and a single step after the debugger moved `eip` runs on freely. The helper reads all registers once
after every stop, refuses a fifth breakpoint, a second one at the same address and such a step, and steps off a
breakpoint with interrupts masked for that one step.
`kvm-debugger` checks the same on QEMU's real gdbstub, under the accelerator the run uses: a full register read
before any other access after each stop, a register written at a stop reaching the CPU, no fifth breakpoint (under
KVM the stub must refuse one too), no step after `eip` was moved, 200 or more kernel steps of one instruction each,
120 step-offs from a ring-3 breakpoint with a key waiting that land on the next instruction with the key still
waiting (under KVM an interrupt taken inside the step would run its whole handler and the step would still end
there) and raise no exception in the guest, and a step over a faulting instruction that stops the helper instead of
letting it continue. Of the stub's own KVM behaviour, only the refused fifth breakpoint is checked: the stale
register copy is printed to `steps.txt` (the `eip` read right after a stop, before the full read), not checked,
and a step after a moved `eip` is never sent, because the helper refuses it.
`accelerator` checks `RORTHOX_ACCEL` with a stand-in for QEMU: the flags each setting gives QEMU, refused
`QEMU_FLAGS`, the probe and the TCG choice before the first test, the KVM check of every monitor log, the reports,
and that only the QEMU helpers start a guest and no test relies on `-d int` output unless it skips under KVM.
`screen-waits` checks the test helpers without QEMU: `wait_screen` on scripted screens, `wait_log` and `log_count` on
log files (a match, a count, a kernel panic, QEMU gone, a line that arrives later, the limit), what `tap_check` accepts
and refuses in a TAP log, the TAP lines `check`, `check_that`, `tap_check` and `finish` print, `qemu_wait_exit` with a
stand-in QEMU (the guest's status counts only next to a matching `# debug-exit` line), and that a test that ends
normally, by an error or by TERM right after starting QEMU leaves no QEMU and runs its own cleanup.
`symbol-setup` checks the debugger tests' kernel symbol setup without QEMU: with the cross toolchain missing from
`PATH`, or a linker that fails, it says which tool or step failed, writes `missing` to `symbols.txt` and returns
an error, and a test that uses it stops before it starts QEMU instead of running its debugger with blank addresses.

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
  ghcr.io/oriapp/rorthox-build@sha256:c956d725f44367c312ee6af1be58445ecab556d66eae2504b4c2569235a39934 make test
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
kernel/boot/grub.cfg.in   the GRUB menu for the ISO
include/rorthox/   headers shared by the kernel and programs (file syscalls, error codes)
programs/stdlib/   user-space runtime and syscall wrappers
programs/shell/    the shell
programs/blank/    a small program that prints its arguments
programs/*/        test-only programs, used by scripts/tests/ on a copy of the disk image
scripts/           smoke test, test runner, QEMU helpers (qemu-lib.sh), ISO tool check (check-iso-tools.sh)
scripts/tests/     the tests; host/ has the host C checks, lib/ the Python and gdbstub helpers
config.mk          shared values: disk layout, addresses, selectors, syscall numbers, key codes, program search list, RAM size
Makefile           builds bin/boot.bin, bin/kernel.bin and bin/os.bin; make iso, make test, make smoke
configure.sh       builds the i686-elf or x86_64-elf cross toolchain
build.sh, qemu.sh, clean.sh, uninstall-config.sh   small wrappers
iso.sh             make iso with the cross compiler on the PATH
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
