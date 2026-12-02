# Debugging

## Build profiles

`make all` builds the test image in `bin/` and `build/`; `make test` also builds
the debug and release images. `make PROFILE=debug all` and `make PROFILE=release all`
keep their images and objects separate in `out/debug/` and `out/release/`.
`./qemu.sh` starts the debug image; `PROFILE=release ./qemu.sh` runs the release image.

Debug and test images expose test-only syscalls 26 and 27 and diagnostic I/O ports
0xE9 and 0xF4. Only release images are intended for real hardware. Release has no
test-only syscall handlers, and unknown syscall numbers currently return zero.
