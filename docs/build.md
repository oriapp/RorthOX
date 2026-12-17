# Build sources and programs

The root Makefile reads `kernel/**/Kbuild` and `programs/*/Kbuild`. Run
`make all` for the test profile, or `make PROFILE=debug all` and
`make PROFILE=release all` for the other profiles. `make -j all` builds
independent objects and programs in parallel. `make clean` removes all profiles.
`make help` lists the available targets and overrides. `ARCH=i686` is the
supported target. `KCFLAGS=-DNAME` adds one-off kernel flags, `V=1` shows
commands instead of short build messages, and `TEST_JOBS=1` runs tests
sequentially.

## Kernel

Each kernel directory lists its objects in a `Kbuild` file. `kernel/Kbuild`
puts `kernel.asm.o` in `head-y`, ahead of other objects, and names directories
with `obj-y += disk/`. The Makefile links each directory's objects in listed
order, followed by its subdirectories in listed order. To add
`kernel/disk/probe.c`, add `obj-y += probe.o` to `kernel/disk/Kbuild`; use
`obj-$(CONFIG_TEST_HOOKS) += probe.o` for profile-specific objects. No
top-level object list needs editing.

Directory-local compiler options use `ccflags-y += -I ./kernel/disk`.
Per-file options use `CFLAGS_probe.o := -DPROBE` in that object's directory
`Kbuild`; the Makefile assigns fat16's `-Os` by its object path. The common
flags are `KBUILD_CFLAGS`, and architecture options live in
`kernel/arch/i686/Makefile`. The assembler config includes are explicit
Makefile prerequisites because NASM `-MD` does not list `%include` files.

`scripts/Kbuild.include` remembers each expanded build command beside the
output in a hidden `.cmd` file. An object rebuilds when an input is newer or
its command changes, so changing `KCFLAGS` and changing it back both rebuild
the relevant objects. A no-op make leaves the image and objects untouched.
`make clean` removes saved commands and dependency files. `make all` also
writes `build/compile_commands.json` from saved C compilation commands for
editor tools.

## Programs

To add a program, create `programs/name/` with its sources and a `Kbuild`:

```make
prog-y := name
name-y := name.o helper.asm.o
image := test
```

`image := main` installs the ELF in the FAT16 image, marks it read-only and
builds it in every profile. `image := test` builds it only in the test profile;
tests can copy it into their own image. Program ELF files are in
`programs/name/build/` for the test profile and
`out/<profile>/programs/name/build/` otherwise. The library is built once in
`programs/stdlib/stdlib.elf` (or its profile directory) and linked into each
ELF. Every program uses `programs/linker.ld`.

Object names in `<name>-y` set link order. A source from another directory may
be named by `<object>-src := ../other/source.c`; a path beginning with
`$(srctree)/` is used as-is (for example `$(srctree)/kernel/memory/heap/heap.c`).
Other paths are relative to the program directory. A program with sources
under `src/` names them explicitly, for example `shell.o-src := src/shell.c`.
Its object stays inside the program's build directory. Use `ccflags-y := -I$(srctree)/kernel` when a
program includes kernel headers. A conditional `prog-$(CONFIG_X) := name`
builds that program only when the configuration enables it; in that case
`name-y` and `image` retain the same meanings. `programs/stdlib/Kbuild` uses
`lib-y` for the ordered library objects, including the generated syscall
assembly stubs.

The build tracks full compiler and linker commands in adjacent `.cmd` files;
changing an option rebuilds its affected outputs. C headers are tracked with
`-MMD -MP`. `build/compile_commands.json` includes kernel and program C
sources for the test profile.
