# Development style

Use the root `.editorconfig` for line endings and indentation: LF, a final newline, four spaces in C and Kconfig files, and tabs in Makefiles and Kbuild. Keep existing code as it is unless the line needs to change.

C and header files use `.clang-format` with clang-format-18: four-space indentation, Allman braces, no one-line functions or `if` statements, no column limit, and no include reordering. Before committing, inspect changed lines with `git clang-format-18 --diff --extensions c,h HEAD`. To apply formatting to those lines, run `git clang-format-18 --extensions c,h HEAD`, then review the diff. The style check does not require reformatting untouched lines.

CI checks C and header lines changed since the selected base revision. Locally, after committing, run `./scripts/check-format.sh <base-revision>` to check the same revision range. A missing formatting tool causes the check to exit 77; CI treats that as a failure. The check is skipped with a notice if CI cannot determine a base revision.

## Fuzzing the parsers

Three parsers read data that a program or a disk controls: the FAT16/VFAT driver (`fat`), the ELF loader (`elf`) and the path parsers (`path`). The PS/2 keyboard driver (`ps2`) reads what a keyboard sends: its scancode decoder and LED updates run against a fake keyboard controller (`scripts/tests/host/ps2-model.h`) that answers, loses answers, sends RESEND or keeps its input buffer full as the input says. The CMOS clock reader (`rtc`) reads a clock that can lose power, stay in an update or change between two reads: it runs against a fake CMOS whose registers the input sets and changes while it reads. The current-directory resolver (`resolve`, `kernel/fs/path.c`) reads the paths programs give to `chdir`. The environment checks (`environment`, `kernel/task/environment.c` and the user library's own in `programs/stdlib/src/environment.c`) read the environment blocks programs pass on, and spawn's argument block parser (`argv`, `kernel/task/args.c`) reads the argument blocks they pass to `spawn`. Each has a libFuzzer harness in `scripts/fuzz/<target>.c` that runs the real kernel sources on the host, with the heap, disk and file stand-ins of `scripts/tests/host/`. A harness resets everything it touches between inputs, runs the sanitizers (AddressSanitizer, UndefinedBehaviorSanitizer) and checks invariants of its own: nothing stays allocated after a call, a refused input leaves the caller alone, a read stays inside the volume and off the other FAT copies, an accepted ELF file maps its segments inside the program window with the file's bytes and zeroes, a parsed path has valid parts, the keyboard driver never writes to a busy controller, never turns an ACK or RESEND into a key and ends with the keyboard showing its lock states, the clock reader reads a bounded number of registers, writes nothing on an error and returns only a time two agreeing reads of the registers say, a resolved path is absolute with no `.` or `..` left, fits its buffer exactly and resolves to itself, the kernel's and the library's environment checks agree and the library's `setenv` and `unsetenv` keep its block valid, the argument block parser accepts exactly the blocks the rules allow and each node holds its word. The heap stand-in poisons all memory but the live blocks, so an overflow of a kernel buffer or a read of a freed one is a sanitizer report; the FAT harness is read-only (writes are not fuzzed). The header of each harness lists them.

Run one target for a while (needs `make all` first, and clang-18 with libFuzzer: `apt install clang-18 libclang-rt-18-dev`, or use `./ci/run.sh`):

```sh
make fuzz FUZZ_TARGET=fat FUZZ_SECONDS=60      # fat, elf, path, ps2, rtc, resolve, environment or argv; the default is fat for 60 seconds
scripts/fuzz.sh run elf 600                    # the same without make
```

`scripts/fuzz.sh seeds` makes the starting inputs in `build/fuzz/seeds/<target>` (the first 256 KiB of `bin/os.bin` and of the test volumes, every program ELF file, the paths of the legacy path matrix; `ps2`, `rtc`, `resolve`, `environment` and `argv` start from their committed cases); the corpus grows in `build/fuzz/corpus/<target>` and is kept between runs. The exit status of `run` is that of libFuzzer: 0 when the time is up with nothing found, 77 for a crash or a sanitizer report, 70 for an input that took longer than 30 seconds, 71 for more than 2 GiB of memory. The input that did it is in `build/fuzz/artifacts/<target>/` (`crash-`, `timeout-` or `oom-` and a hash), with a minimized copy `.min` next to it. The nightly workflow runs every target for ten minutes and fails on any of these.

To turn a finding into a regression case: replay it, fix the kernel, and keep the (minimized) input.

```sh
cp build/fuzz/artifacts/fat/crash-<hash>.min scripts/fuzz/cases/fat/<what-it-does>
scripts/fuzz.sh replay fat       # fails on the case until the kernel is fixed
```

Name a case for what it does (`bpb-huge-fat`), not for the run that found it. `scripts/tests/fuzz-cases.sh` replays the seeds and every committed case with the host compiler and the sanitizers on each `make test`, so a case keeps the bug fixed. A case file that is a few hundred bytes of hand-made data is as good as a found one; keep them small. An ELF case is named `accept-...` or `refuse-...`: the replay checks that the loader takes the first and refuses the second. To shrink a corpus or an artifact by hand: `build/fuzz/<target> -merge=1 <new dir> <old dirs...>` and `build/fuzz/<target> -minimize_crash=1 -runs=10000 -max_len=262144 <input>`.
