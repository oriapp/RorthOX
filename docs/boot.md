# Booting and the disk image

How RorthOX starts and what the disk image holds. The memory it sets up is in [memory.md](memory.md).

## Boot flow

The default path is my own boot sector:

1. The BIOS loads the boot sector (`kernel/arch/x86/boot/boot.asm`) to 0x7C00.
2. It asks the BIOS for the memory map (INT 15h, EAX = E820h), one entry per call, and leaves it at 0x1000
   (`BOOT_MEMORY_MAP_ADDRESS`): the signature `E820`, a count and at most 128 entries of 24 bytes. It stops on a
   carry, on an answer other than `SMAP`, after the last entry (EBX = 0) or when the room is full.
3. It loads a flat GDT, sets CR0.PE and far-jumps to 32-bit code.
4. It reads the kernel area (sectors 1-511, `RESERVED_SECTORS - 1`) from the primary ATA disk with PIO to 0x100000
   and jumps there. It reads in chunks of at most 255 sectors, one READ SECTORS command each (the sector count
   register is 8 bits, and 0 would mean 256), so 511 sectors take three commands (255, 255 and 1). Before each
   command it waits until the drive shows BSY and DRQ clear; before each sector it reads the Alternate Status
   register 4 times and drops the value (the 400 ns a drive may need before its status is valid), waits for BSY
   to clear and then needs DRQ set with ERR and DF clear. Every wait gives up after about 2^25 status reads
   (roughly 30 seconds on real hardware). A drive error, a wrong status or a wait that gives up shows `BE`
   (boot error, white on red) in the top left corner of the screen and halts.
5. `_start` (`kernel/arch/i686/kernel.asm`) loads the data segments, sets the stack to 0x200000, turns on A20 (port 0x92),
   clears `.bss`, remaps and masks both PICs and calls `kernel_main`.
6. `kernel_main` (`kernel/kernel.c`) sets up the terminal, GDT and IDT, reads the memory map (below), sets up the kernel heap,
   runs the initcalls (PIT, filesystems, keyboard, disk, see [docs/build.md](build.md#initcalls)), sets up the
   TSS and paging, checks the CPU and sets up the FPU (`fpu_init`), loads `0:/shell.elf` once for each of the four
   consoles (console 1 first) and drops into ring 3 with `iret` into console 1's shell.

Interrupts stay off while the kernel runs. They are on only in user mode (`task_return` sets EFLAGS.IF), so every
timer tick, key press and syscall enters the kernel from ring 3. The one exception is the idle loop in `task_next`:
when every task sleeps, it runs `sti; hlt; cli` (`IRQ_ON_AND_PAUSE`) in ring 0 and looks for a runnable task again
after each return. An interrupt that arrives there comes from ring 0, so the kernel saves no task state for it and
keeps its own page directory: the timer tick only counts and wakes sleepers, and the loop picks the next task itself.

The second path is GRUB (`make iso`, `./qemu.sh --iso`):

1. BIOS GRUB 2 boots from the CD and shows a menu with one entry and a 5-second timeout
   (`kernel/arch/x86/boot/grub.cfg.in`). The entry runs `multiboot /boot/kernel.bin`.
2. `kernel.bin` is still a flat binary. Its Multiboot 1 header (in `kernel/arch/i686/kernel.asm`, inside the first 8 KiB,
   checked by the linker script) uses the address fields, so GRUB loads the whole file at 0x100000, zeroes up to
   the end of `.bss` and jumps to `multiboot_entry`.
3. `multiboot_entry` checks the magic value in EAX, loads its own copy of the flat GDT, far-jumps to the kernel
   code segment, loads the data segments and sets the stack to 0x200000.
4. It then jumps to `kernel_boot_init`, the point in `_start` right after the A20 write (GRUB already turned A20
   on). From there both paths run the same code: clear `.bss`, set up the PICs, `kernel_main`.

The ISO holds only GRUB, `kernel.bin` and `grub.cfg`. Programs still come from the FAT16 disk `bin/os.bin`, which
has to be attached as the primary ATA disk. Of the Multiboot information GRUB passes in EBX the kernel reads only
the command line, for `loglevel=` (see `docs/debugging.md`), and the memory map (flags bit 6).

### The memory map

`boot_memmap_init` (`kernel/boot/bootmem.c`) copies the firmware's map before anything allocates: the loader's
mmap on the Multiboot path (never the block at 0x1000, which only the boot
sector writes), the boot sector's E820 block otherwise. `kernel/memory/memmap.c` sorts it and makes the regions
disjoint: where regions overlap the higher type wins, so usable memory never wins over a reserved one; touching
regions of one type merge, usable ones are cut inward to whole 4 KiB pages, empty ones and E820 entries whose ACPI 3.0
attribute bit 0 is clear are left out (unless it is clear on every entry, as some BIOSes report it; then it is
ignored). A Multiboot map at address 0, under the kernel or its boot stack, is refused. The kernel logs one `mem:`
line per region and then the usable total
(`mem: usable <n> KiB`). With no usable memory in the map it panics. `kheap_init` then builds the kernel heap from
the map (see [memory.md](memory.md)).

## Disk image

`bin/os.bin` has a boot sector, a kernel area of 511 sectors (261,632 bytes), then FAT16 metadata and data. Its exact
length is 16,879,616 bytes (32,968 sectors); the geometry comes from `config.mk`:

| Sectors | What |
|---|---|
| 0 | boot sector with the BPB |
| 1-511 | kernel area (`kernel.bin`; the build fails if it doesn't fit) |
| 512–543 / 544–575 | FAT 1 and FAT 2 (32 sectors each) |
| 576–607 | root directory (512 entries, including the volume label) |
| 608–32967 | data (8,090 clusters of 2 KiB) |

The build copies `shell.elf`, `blank.elf` and `dmesg.elf` into the root directory with mtools, so no root access is needed,
and marks them read-only: opening them for writing or appending returns `-ERDONLY`. To replace one in an image,
clear the flag first (`mattrib -i bin/os.bin -r ::shell.elf`). Programs marked `image := bin` (`ls`, `cat`, `echo`,
`clear`, `rm`, `mv`, `mkdir`, `rmdir`, `date`, `uptime`, `ps`, `edit`, `worm`) go into `0:/bin/` the same way, also read-only.
The `bin` directory itself is read-only too, so nothing can be added to it, renamed in or out of it, or removed from it.
Every file and directory the build puts in the image is dated 2000-01-01 00:00 (`IMAGE_DATE_EPOCH` in `config.mk`,
or `SOURCE_DATE_EPOCH` when it is set), taken as UTC, so the image is the same on any machine and in any time zone.

The root has 511 file slots after its volume-label entry; unlike subdirectories it cannot grow. Each file
uses whole 2 KiB clusters (numbers 2–8,091). The BPB and image length agree; the kernel still checks the
actual drive capacity through IDENTIFY before allocating clusters. On this default image, writing past the
remaining 2 KiB clusters returns `-ENOSPC` (earlier images reached this limit in 64 KiB steps); the
2 GiB - 1 `-EFBIG` limit is unchanged. Existing FAT16 images with an earlier layout can still be read: the
64 KiB-cluster, 64-root-entry layout, and the 2 KiB-cluster layout with a 255-sector kernel area. An old image
holds its own old kernel in its kernel area, so don't boot from it: boot this kernel from the GRUB ISO with the
old image as drive 0, e.g.
`qemu-system-i386 -m 128 -drive file=old.img,format=raw,index=0 -cdrom bin/rorthox.iso -boot d`.
Building a new image does not convert an old image or alter the kernel's BPB-based reader.

## Through GRUB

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

## What works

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

## Known limitations

- **GRUB path is BIOS only.** No UEFI, and the ISO has only been booted in QEMU (not VirtualBox, not from USB).
- **The boot sector always reads the primary master.** It selects that drive (0xE0) and ignores the BIOS boot
  drive number in DL, so it can't boot the kernel from any other disk. It also writes the drive select before it
  checks BSY and DRQ, which is fine after the BIOS's own reads but not guaranteed on every controller.
