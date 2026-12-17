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

## Kconfig profiles

`config.mk` holds fixed shared values such as disk geometry, load addresses and the
image's identity. Kconfig holds choices that vary by build profile: console
outputs, kernel log level, heap checks and guest test hooks. The Kconfig files
are next to the code that owns each option. Each option has a type, prompt and
`help` text. Use `depends on` to make an option unavailable when its prerequisite
is off; use `select` only when enabling one option must enable another without
asking. The build rejects unknown options, invalid values and options without
help text.

The `test`, `debug` and `release` profiles load the minimal files in `configs/`.
The default is `test`; `make PROFILE=release all` places its files under
`out/release/`. Each build has its own `.config`. If a defconfig is newer than
that profile's `.config`, the next build reloads the defconfig; otherwise the
`test` and `debug` profiles retain local changes and fill in new defaults. The
`release` profile always loads its committed defconfig: local edits cannot
turn on guest test hooks in a release image. Save test and debug changes before
updating their source defconfigs.

Run `make menuconfig` to edit the test or debug profile's `.config`, or edit
the file directly and run `make olddefconfig`. `make defconfig` resets the profile to its
committed defaults. `make savedefconfig` writes the minimal selection to
`build/defconfig` (or `out/<profile>/build/defconfig`); review it before copying
it to `configs/`. `scripts/kconfig.py check-defconfig configs/test_defconfig`
checks the canonical form. These commands require kconfiglib 14.x. Ubuntu's
`python3-kconfiglib` package can be installed with `sudo apt-get install
python3-kconfiglib` or unpacked without root:

```sh
apt-get download python3-kconfiglib
dpkg -x python3-kconfiglib_*.deb "$HOME/opt/kconfiglib-root"
export PYTHONPATH="$HOME/opt/kconfiglib-root/usr/lib/python3/dist-packages"
```

The build writes `autoconf.h` for C, `auto.conf` for make, and explicit 0/1
values in NASM and shell outputs. An unset C option is not defined; use
`IS_ENABLED(CONFIG_X)` in kernel C and `#ifdef CONFIG_X` in program C. Do not
supply Kconfig option values on the make command line or in the environment.
Only bool and int options are currently emitted into make and shell outputs;
future string or hex options need quoting in those outputs.
