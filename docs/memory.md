# Memory

The kernel heap, paging and what a program can reach. Limits that come from the heap are here too.

## Memory map

Addresses below are physical unless marked virtual. The kernel directory has a supervisor-writable identity map of
all 4 GiB except page zero, which is not mapped in any directory. Each process owns a separate directory whose entries
start as copies of the kernel's, so it shares the kernel's page tables; the first user mapping in a 4 MiB region gives
the process its own copy of that one table (marked with the directory entry's bit 9), overlaid with user mappings only
for its program, stack and live allocations. The kernel's tables are never written after boot. User access requires
permission in both the directory entry and the individual page entry. Freeing an allocation restores
supervisor-writable identity pages before reuse; it does not leave holes in the kernel mappings needed during entry
and return.

| Address | What |
|---|---|
| 0x0-0xFFF | not mapped (virtual), so a NULL access is a page fault |
| 0x1000-0x1C07 | the BIOS memory map the boot sector leaves for the kernel (read once at boot, [boot.md](boot.md#the-memory-map)) |
| 0x7C00 | boot sector |
| 0xB8000 | VGA text screen |
| 0x100000-0x121B4B | kernel image (`kernel.bin`, test and debug profiles, 138,060 bytes; release 113,452; the disk reserves 261,632) |
| 0x122000-0x145403 | kernel `.bss` (test and debug profiles) |
| below 0x200000 | kernel boot stack (top 0x200000) |
| 0x3FB000-0x3FEFFF | user stack (virtual, 16 KiB, top 0x3FF000) |
| 0x400000-0x4FFFFF | user program load window (virtual) |
| 0x500000-0x5FFFFF | kernel stacks for interrupts and syscalls from ring 3: 64 KiB per process id, slot `id` ends at 0x600000 - id x 0x10000 (TSS `esp0` is set to the running task's slot top; 16 slots use all of it), each with a 4 KiB canary at its bottom. The idle loop runs on the stack of the task that went idle; there is no separate idle stack |
| 0x600000-0x600FFF | reserved guard block over the kernel stacks: a write past the top of slot 0 can't reach the heap's table |
| 0x601000 and up | the kernel heap: every usable 4 KiB frame of the firmware's memory map up to 4 GiB. Its frame table (one byte per frame from address 0) sits at the start of the first usable region above 0x601000 that holds it |

The values shared between C, NASM, the linker scripts and the shell scripts live in one place, `config.mk`: among
others the codes of the special keys (`KEY_UP` = 0x100 to `KEY_PAGE_DOWN` = 0x109). It also
holds the program search list, `PROGRAM_SEARCH_PATHS`: 1 to 4 directory prefixes such as `0:/` or `0:/bin/`
(`0:/`, then simple directory names, each ending in `/`; disk 0 is the only disk). The build stops on anything else.

| Config key | Default | Constraint |
|---|---:|---|
| `PROCESS_HEAP_LIMIT_BYTES` | 8 MiB | Positive 4 KiB multiple within 32 bits; limits page-rounded process allocations, including copied arguments (not total process memory). |
| `ELF_FILE_LIMIT_BYTES` | 8 MiB | Positive 4 KiB multiple within 32 bits; limits the ELF file buffer (not aggregate process memory). |

## What works

- **Memory:** a block allocator for the kernel heap (all usable RAM above 6 MiB, 4 KiB blocks) that refuses requests it can't satisfy, and
  one paging directory per process. Each process has an 8 MiB allocation budget, counting every `malloc` and copied
  argument allocation rounded up to 4 KiB. User `malloc` clears every byte of its backing pages, including trailing
  padding. A successful `free` returns its charge to the budget; programs that exit give their memory back.
- **Process memory isolation:** ring 3 can access only its own program pages, stack pages and live allocation pages.
  Kernel memory and other processes' backing pages are supervisor-only. Permissions work in 4 KiB pages, so a program
  can access its own zeroed page padding directly, though syscalls reject that padding. CR0.WP is on, so the kernel
  also faults when it writes to a read-only mapping, such as a program's read-only ELF pages. (Syscalls don't write
  through program mappings at all: their copies check the target's permissions first and refuse read-only memory.)
  Page zero (0x0-0xFFF) is not mapped in any page directory. A program that touches it is ended as before; once
  paging is on, a kernel access through a NULL pointer (to an offset below 4 KiB) is a page fault that halts the kernel.

## Known limitations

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
- **The stack protector catches accidents, not attacks.** The canary is mixed from the TSC at boot, which is
  roughly predictable, and programs can read the TSC themselves (CR4.TSD is clear). Under QEMU's plain `-icount`
  boots still differ (measured); only a recorded run replays with the same canary, and without a TSC
  it stays the constant 0x0AFF0D00; there's no entropy source such as
  RDRAND. It covers kernel C functions with local arrays or address-taken locals only: not an overflow of a
  stack itself (the kernel stacks and the boot stack have no guard page), not the heap, not the
  assembly stubs and not the programs, which build without it.
- **Resources.** `PROCESS_HEAP_LIMIT_BYTES` limits each process's live `malloc` allocations and copied argv pointer
  array and strings to 8 MiB by default. Each allocation is charged rounded up to 4 KiB, while checked user copies
  still accept only the requested bytes, not the padding. Freeing an allocation returns its rounded charge. Raw
  programs must be 1 byte to 1 MiB. ELF file buffers are limited by `ELF_FILE_LIMIT_BYTES` (8 MiB by default) and
  freed once the segments are copied; a larger ELF is refused with `-ENOMEM` after checking its magic, before
  allocating or reading the rest of the file. This is not a total-resident-memory or aggregate-process limit: segment
  backing, the 16 KiB stack, a 4 KiB directory plus a 4 KiB page table per 4 MiB region the process maps, metadata
  and filesystem work are separate. One program can still exhaust the shared heap by
  starting children through syscalls 6 or 7: each child has an independent budget, and only a kill (syscall 42 or
  Ctrl+C, see [Ending a process](processes.md#ending-a-process)) frees what a child that never ends holds.
- **Memory layout.** The kernel heap is built from the firmware's memory map (E820 through the boot sector, or the
  Multiboot map): its table has one byte per 4 KiB frame from address 0 to the end of the highest usable region, and
  everything the map doesn't call usable, the first 6 MiB (kernel, boot stack, program window, kernel stacks) with a
  4 KiB guard block over them and the table itself are reserved, never handed out. Memory above 4 GiB is left out. The kernel logs
  `mem: <n> frames, <u> used, <f> free` at boot, and panics when no usable region above the guard block holds the table
  or less than 5 MiB stays free (the kernel's 4 MiB of page tables and 1 MiB for the rest of the boot; about 12 MiB of
  RAM). A failing allocation scans the whole table with interrupts off (262,112 entries with 1 GiB of
  RAM). The boot sector turns A20 on itself before it loads the kernel to
  1 MiB, with the fast A20 port (0x92) only; on a machine where that port doesn't work it stops instead of booting.
