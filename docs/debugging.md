# Debugging

## Build profiles

`make all` builds the test image in `bin/` and `build/`; `make test` also builds
the debug and release images. `make PROFILE=debug all` and `make PROFILE=release all`
keep their images and objects separate in `out/debug/` and `out/release/`.
`./qemu.sh` starts the debug image; `PROFILE=release ./qemu.sh` runs the release image.

Debug and test images expose test-only syscalls 26 and 27 and diagnostic I/O ports
0xE9 and 0xF4. Only release images are intended for real hardware. Release has no
test-only syscall handlers, and unknown syscall numbers currently return zero.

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
