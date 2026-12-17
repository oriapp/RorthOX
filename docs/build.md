# Building the kernel

Run `make help` for targets and build options. The default profile is `test`; use `PROFILE=debug` or `PROFILE=release` for the other images. `ARCH=i686` is the supported target, and `KCFLAGS=-DNAME` adds one-off kernel flags. `V=1` shows commands instead of the short `CC`, `AS` and `LD` lines. `TEST_JOBS=1` runs tests sequentially.

Each kernel directory lists its objects in a `Kbuild` file. `kernel/Kbuild` puts `kernel.asm.o` in `head-y`, ahead of the other objects, and names directories with `obj-y += disk/`. The top Makefile links each directory's objects in listed order, followed by its subdirectories in listed order. To add `kernel/disk/probe.c`, add `obj-y += probe.o` to `kernel/disk/Kbuild`; use `obj-$(CONFIG_TEST_HOOKS) += probe.o` for profile-specific objects until Kconfig supplies the switches. No top-level object list needs editing.

Directory-local compiler options use `ccflags-y += -I ./kernel/disk`. Per-file options use `CFLAGS_probe.o := -DPROBE` in the object's directory `Kbuild`; the Makefile assigns fat16's `-Os` by its object path. The common flags are `KBUILD_CFLAGS`; architecture options live in `kernel/arch/i686/Makefile`. Compiler header dependencies are recorded with `-MMD -MP`; NASM writes `.d` files for source dependencies; the assembler config includes are explicit Makefile prerequisites because NASM `-MD` does not list `%include` files.

`scripts/Kbuild.include` remembers each expanded build command beside the output in a hidden `.cmd` file. An object rebuilds when an input is newer **or** its command changes, so changing `KCFLAGS` and changing it back both rebuild the relevant objects. A no-op make leaves the image and objects untouched. `make clean` removes saved commands and dependency files. `make all` also writes `build/compile_commands.json` from the saved C compilation commands, for clangd and other editor tools.

User programs still use their own Makefiles; their Kbuild conversion is separate from the kernel build.
