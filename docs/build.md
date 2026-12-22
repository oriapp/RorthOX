# Build sources and programs

The root Makefile reads `kernel/**/Kbuild` and `programs/*/Kbuild`. Run
`make all` for the test profile, or `make PROFILE=debug all` and
`make PROFILE=release all` for the other profiles. `make -j all` builds
independent objects and programs in parallel. `make clean` removes all profiles.
`make help` lists the available targets and overrides. `KCFLAGS=-DNAME` adds
one-off kernel flags, `V=1` shows
commands instead of short build messages, and `TEST_JOBS=1` runs tests
sequentially.

## Architectures

`ARCH=i686` (the default) and `ARCH=x86_64` pick the CPU. The x86-64 kernel
builds (ELF64, a 32-bit entry at 0x100000 and the rest linked in the top 2 GiB)
but doesn't boot yet: its `_start` halts. A tree's own build (`bin/`, `build/`,
`programs/*/build` and `out/<profile>/`) is for one architecture, the one the
first `make` after `make clean` used (kept in `build/config/arch`). `make
ARCH=<other>` builds that architecture's kernel, programs and image into
`out/<other>/<profile>/`; `make test`, `smoke`, `debug`, `run` and `replay`
use only the tree's own. Each
architecture has a `kernel/arch/<arch>/Makefile` (compiler and flags) and
`config.mk` (GDT selectors, the kernel's virtual base). Programs with
assembly for one CPU say `arch := i686` in their `Kbuild`.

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
`kernel/arch/<arch>/Makefile`. The assembler config includes are explicit
Makefile prerequisites because NASM `-MD` does not list `%include` files.

`scripts/Kbuild.include` remembers each expanded build command beside the
output in a hidden `.cmd` file. An object rebuilds when an input is newer or
its command changes, so changing `KCFLAGS` and changing it back both rebuild
the relevant objects. A no-op make leaves the image and objects untouched.
`make clean` removes saved commands and dependency files. `make all` also
writes `build/compile_commands.json` from saved C compilation commands for
editor tools.

## Warnings

The kernel and the programs compile with the same two flag lists from the top
Makefile: `KBUILD_COMMON_CFLAGS` and `KBUILD_WARN_CFLAGS`. The rest is per
side: the kernel keeps the frame pointer for backtraces and builds with
`-mgeneral-regs-only`, the programs leave the frame pointer out.

Every warning is an error (`-Werror`). On top of `-Wall` the build turns on `-Wextra`,
`-Wshadow`, `-Wstrict-prototypes`, `-Wold-style-definition`,
`-Wmissing-prototypes`, `-Wpointer-arith`, `-Wundef`, `-Wredundant-decls` and
`-Wformat=2`. In practice that means:

- A function without parameters is declared `f(void)`, never `f()`.
- A function used in one file only is `static`. A function another file calls
  has its prototype in the module header. Some functions stay global because
  a test or a gdb script finds them by name, or assembly calls them: look for
  the name in `scripts/` before making one `static`.
- Byte offsets on a `void *` go through `(uint8_t *)` or `uintptr_t`.
- The kernel `printf`, `snprintf` and `vsnprintf`, `klog` and the programs'
  `printf` carry `format(printf)`, so the compiler checks their arguments. The
  programs' `printf` only knows `%i` and `%s`, so a `%u` compiles but prints a
  bare `u`.

`-Wno-unused-parameter` stays. Callbacks share one signature (filesystem
operations, interrupt callbacks, syscall handlers), and many of them don't need
every argument. Marking each one unused would add noise without finding bugs.

## Stack protector

The kernel builds with `-fstack-protector-strong` in every profile (Kconfig
`STACKPROTECTOR_STRONG`, on by default). The programs and the host checks build
without it. A function with a local array or a local whose address is taken
puts a canary between its locals and its saved registers and checks it before it
returns. If the canary changed, it calls `__stack_chk_fail`, which panics with
"stack smashing detected".

The canary is one global word, `__stack_chk_guard` in
`kernel/arch/i686/stack_protector.c`; `kernel/arch/i686/Makefile` pins
`-mstack-protector-guard=global`, so a compiler that defaults to a guard at
`%gs:0x14` doesn't silently read low memory instead. The word starts as
0x0AFF0D00, whose bytes NUL, CR, 0xFF and LF stop a string copy. `kernel.asm`
calls `stack_guard_init` right before `kernel_main`: with CPUID and a TSC it
mixes the TSC into the guard, keeping the low byte 0 and the guard not 0.

Rules for kernel code:

- Nothing built with the protector runs before `stack_guard_init`, and nothing
  calls it from C: a protected frame that is live while the guard changes fails
  its check on return. `stack_guard_init` itself is `no_stack_protector` and
  `noinline`.
- Everything that runs before `kernel_page()` or `kernel_registers()` on an
  entry path (`isr80h_handler`, `interrupt_handler`, `idt_handle_exception`,
  `irqs_disabled` and what they call there) keeps no local array and takes no
  local's address. These start with the program's data segments, and a canary
  load before the segment reload would go through them.
- Never log the guard, and never copy stack memory to a program without filling
  it first: stale stack holds copies of the canary.
- Each task enters the kernel on its own stack, so another task's entry never
  overwrites a frame a task leaves there, or its canary.

Test and debug builds have syscall 31 (`debug_fault`): kind 1 overwrites a
canary on purpose (`programs/ssptest`).

## Syscall ABI

`include/rorthox/syscalls.tbl` defines the syscall number, name, profile, user
function and signature. Add a new row at the next number, write its kernel
handler, then run `make abi-lock` to append the signature to
`include/rorthox/abi.lock`. Review and commit the table and lock together.
The ordinary build checks the lock before writing syscall headers; it never
updates the tracked lock. `make syscall-docs` refreshes the syscall reference.

A locked number cannot be reused or have its name, result type or argument
types changed, even when its row is retired with profile `none`. Parameter
names are not locked. Retiring a syscall with profile `none`, or narrowing its
profile from `all` to an option such as `TEST_HOOKS`, removes it from builds and needs Ori's approval.
Keep a retired number and its signature reserved. New rows must be appended;
an unlocked row stops the build until `make abi-lock` is run. This follows the
append-only table idiom of FreeBSD's `syscalls.master` and Linux's `syscall.tbl`
while keeping the published types in a separate lock.

The profile column is `all`, `none` or the name of a Kconfig bool option
(`TEST_HOOKS`, `SYSCALL_TRACE`): the row is built only when that option is on. The Makefile
passes the generator every bool option of `auto.conf` (`--options`) and the
ones the profile turns on (`--enabled`); a profile that names no option stops
the build.

`SYSCALL_TRACE` (`kernel/Kconfig.debug`, on in the debug and test profiles) builds the syscall
tracer: `kernel/isr80h/trace.c`, syscall 29 and the `strace` program (`programs/strace`, in the
main image). Without it `trace.h` supplies empty inline functions, so the release kernel has no
tracer symbol, no `strace.elf`, and syscall 29 returns `-ENOSYS`. See
[the tracer](debugging.md#syscall-tracer).

The signature carries type facts as annotations in front of each argument
([the syscall reference](syscalls.md) lists them): which way a user pointer's
bytes go, how long a string or buffer may be and which values a scalar takes.
The generator refuses a user pointer without exactly one direction, a buffer
length that names no unsigned parameter, a range on a pointer or a range with
lo > hi. It writes `SYSCALL_STRMAX_<call>_<param>` for every string limit,
which the handlers check against their buffers with `_Static_assert`, and
`rorthox-syscall-types.h`, a table of every call's argument kinds and limits
for the tools that read or make calls; the file that wants the table defines
`SYSCALL_TYPES_TABLE` before including it. Annotations are not locked: the
lock keeps types only. The handlers check their arguments themselves; the
annotations describe them. The table parser is `scripts/syscall_table.py`.

An argument is one word, 32 bits on i686, except `int64_t` and `uint64_t`.
The Makefile passes `--arch $(ARCH)` to the generator, which needs it; its
word-size table says how many words each type takes, an architecture it doesn't
know stops the build, and the kernel checks that the word size matches its own. On i686 a 64-bit argument takes two words, low then high, as on Linux
i386: the user stub loads both stack words into the next two registers, and a
call has at most six words, so three 64-bit arguments are the most. The kernel
header gives each argument `SYSCALL_ARG_<call>_<i>(args)`, the value
`SYSCALL_DEFINEn` passes to the handler (two words put together), and
`SYSCALL_ARG_BYTES_<call>_<i>`; a handler that takes a 64-bit argument as a
smaller type doesn't compile. A handler that narrows a 64-bit argument checks
the whole value first: a check on the low word alone lets the high word
through. `SYSCALL_NWORDS_<call>` counts words, so the panic line prints both
halves. The tracer still shows argument `i` as word `i`, which is only right
while no row has a 64-bit argument, so `trace.c` doesn't build while
`SYSCALL_WIDE_ARGS` (such rows) isn't 0; the first such row must teach it the
word offsets. On x86-64, once it is built, a word is 64 bits, so the same
argument takes one register there and the six-word limit becomes six
arguments.

The lock does not cover struct layouts, constants, the calling
convention or type widths on another architecture (including pointers and
`size_t` on 64-bit). Keep `__user` in locked pointer types if annotations are
normalised later. Lock lines must never be edited by hand or cut: CI and review
must check that the base lock is a prefix of the new lock. This history check
is not enforced yet; the build only checks against the current lock file.

### Giving a new syscall its category

Every row of `syscalls.tbl` has a category, the fourth column. Pick the group the call needs:
`stdio` (works on what the program already has), `rpath` (reads paths), `cpath` (creates, removes or
renames), `proc` (starts programs), `tty` (the shared screen), `klog` (the kernel log) or `debug` (test and tracing
hooks). `wpath` has no row; `open` asks for it with a writing mode. `-` is only for `exit` and `pledge`; the
generator refuses an unknown category, or `-` on any other call. The category numbers are locked in `abi.lock`
(`category 0 stdio` to `category 7 debug`) and `kernel/isr80h/pledge.c` holds the per-call table the kernel checks.
Changing a call's category later changes behaviour: a program that pledged without it is killed. Run `make abi-lock`
for the new row and `make syscall-docs` to refresh the reference.

## Error codes

`include/rorthox/errors.tbl` lists the status codes: number, name and a short
message. `make error-docs` writes `include/rorthox/status.h` and
[the error reference](errors.md) from it; never edit `status.h` by hand. The
build writes the kernel's list of names and messages (`errname()`,
`errmsg()`) and checks each number against `status.h`. A new code takes the
next number and `make abi-lock` locks it to its name, like a syscall: a locked
number never changes its name. Messages are not locked.

## Initcalls

A subsystem that only needs the heap to start registers its start function
in its own file instead of being called from `kernel_main`:

```c
#include "include/kernel/init.h"

int probe_init(void)
{
    ...
    return 0;
}
device_initcall(probe_init);
```

The function takes nothing and returns 0, or a negative status that is
logged as a warning (the boot goes on). `kernel_main` runs every initcall
once through `do_initcalls()`, right after `kheap_init()`, with interrupts
off and before the TSS, paging and the first task. The levels run in this
order, and inside a level the link order of the `Kbuild` files decides:

| Macro | Level | Used by |
|---|---|---|
| `core_initcall` | 1 | |
| `subsys_initcall` | 4 | `pit_init` |
| `fs_initcall` | 5 | `fs_init` |
| `device_initcall` | 6 | `keyboard_init`, `disk_search_and_init` |
| `late_initcall` | 7 | |

The entries go into `.initcall<level>.init` sections, which
`kernel/arch/i686/linker.ld` collects at the end of `.rodata` between
`__initcall_start` and `__initcall_end`. The terminal, GDT, IDT, serial
port, boot arguments and heap come before the initcalls, and the TSS,
paging and FPU after them; they stay explicit in `kernel_main`. Boot with
`initcall_debug` to see each call ([docs/debugging.md](debugging.md)).

## Programs

To add a program, create `programs/name/` with its sources and a `Kbuild`:

```make
prog-y := name
name-y := name.o helper.asm.o
image := test
```

`image := main` installs the ELF in the FAT16 image root; `image := bin` installs
it in `0:/bin/`. Both build in every profile and are marked read-only.
`image := test` builds it only in the test profile; tests can copy it into
their own image. Program ELF files are in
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
`lib-y` for the ordered library objects, including the produced syscall
assembly stubs.

The build tracks full compiler and linker commands in adjacent `.cmd` files;
changing an option rebuilds its affected outputs. C headers are tracked with
`-MMD -MP`. `build/compile_commands.json` includes kernel and program C
sources for the test profile. The kernel is linked once to `kernel.elf`; `objcopy`
makes the flat `kernel.bin` from that ELF. The build rejects allocated ELF
sections outside the mapped text, asm, rodata, data and bss sections and
refuses an image larger than the boot sector can load. The linker also refuses
`.bss` that overlaps the reserved boot stack.

## Kconfig profiles

`config.mk` holds fixed shared values such as disk geometry, load addresses and the
image's identity. Kconfig holds choices that vary by build profile: console
outputs, kernel log level, heap checks, optimization and guest test hooks. The Kconfig files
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
updating their source defconfigs. Test and debug default to `-O0`; release
uses `-O2` for both kernel and programs. Set
`CC_OPTIMIZE_FOR_PERFORMANCE=y` or `CC_OPTIMIZE_FOR_SIZE=y` in menuconfig,
or run `python3 scripts/kconfig.py setconfig CC_OPTIMIZE_FOR_PERFORMANCE=y --build build`
for a local test build. Switching back to `CC_OPTIMIZE_NONE=y` rebuilds affected
objects. `RORTHOX_OPT_LEVEL` in the build config and boot log records the
selection. FAT16 remains compiled with its per-object `-Os` override.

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
./configure.sh --check
```

`./configure.sh --check` checks the OS build and test tools, kconfiglib 14.x through
`PYTHONPATH`, and the cross compiler without downloading or building anything.
Run it again after building the cross compiler with `./configure.sh`.

The build writes `autoconf.h` for C, `auto.conf` for make, and explicit 0/1
values in NASM and shell outputs. An unset C option is not defined; use
`IS_ENABLED(CONFIG_X)` in kernel C and `#ifdef CONFIG_X` in program C. Do not
supply Kconfig option values on the make command line or in the environment.
Only bool and int options are currently emitted into make and shell outputs;
future string or hex options need quoting in those outputs.
