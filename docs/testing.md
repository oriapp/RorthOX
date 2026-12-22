# Testing

```sh
make test
```

This builds everything (and the GRUB ISO, when its packages are installed) and runs 176 tests (`scripts/smoke.sh` plus
every `scripts/tests/*.sh`), as many at once as there are CPUs (about 2 minutes with 16); it keeps going after a
failure and prints a summary (`176 passed, 0 failed, 0 skipped`). `make smoke` runs only the smoke test.

Tests read results from the debug log, not from the screen. A program writes each line whole with syscall 26:
`# ready <who>` when it waits for keys (the shell prints `# ready shell` after its prompt), `ok <n> <name>` or
`not ok <n> <name> # <reason>` for a check, `1..<n>` as its last line, and `# <text> <value>` for notes. The kernel
adds `# exit <status> <path>` when a program ends through syscall 9 (the user library passes `main`'s return
value), and `# end <path>` when a process is gone (after `# fault <vector> <path>` if a CPU exception ended it).
Syscall 26 refuses any program line that the harness could take for one of these kernel lines (`#` and a kernel
line's word as its first two words, `Bail out!`, or what looks like a kernel log line), wherever its spaces are.
The path in the kernel's lines is the one the loader read: `blank.elf//x` runs blank.elf and is logged as `0:/blank.elf`.
Syscall 27 ends QEMU through the `isa-debug-exit` device that only the test harness adds. The shell waits for the program it starts, so it
prints no prompt (and no `# ready shell`) until a foreground program ends; a test that needs the shell while its program still
runs types `<command> &`, and `wait_ready <who> <n>` waits for the program's own marker. A test waits for these
lines (`wait_shell`, `run_program`, `wait_ready`,
`tap_check`, `qemu_wait_exit` in `scripts/qemu-lib.sh`), never for a number of screen rows or a fixed time, and prints
its own result as TAP too (`check`, `check_that`, `finish`). `programs/taptest` shows every line. The screen is read
only where it is the feature (console, panic screen, GRUB menu); the gdbstub and the QEMU monitor only for hardware
state that has no other interface (descriptor tables, registers at a fault, page permissions, the heap table).

Runner options: `make test TEST_JOBS=4` runs four tests at once (default: one per CPU); `./scripts/run-tests.sh
scripts/tests/panic.sh` runs single tests, with `-j N`, `--list`, `--timeout SECONDS` (default 900) and `--shard 2/4`
(the selection split by the run times in `scripts/test-timings.json`). Exit status 0 means every test passed or was
skipped, 1 that one failed, timed out or the run was interrupted, 2 a bad command line. Each test runs in a session
of its own and leaves nothing running. The reports of a run (`results.json`, `junit.xml`, `summary.md`, and `failed/`
with the output and logs of each failed test) are in `build/tests/runs/run.XXXXXX/`, or at `--results DIR`.
`RORTHOX_ACCEL` picks the accelerator for every QEMU the tests start: `tcg` (the default), `kvm`, or `auto` (KVM if
it works, else TCG, decided once before the first test). `QEMU_CPU` sets the CPU model (default `qemu32`).


## Nightly coverage and timings

`.github/workflows/nightly.yml` runs at 02:37 UTC each day after it reaches `main`; it can also be started with
**Actions → nightly → Run workflow** on a selected branch. A push to `features` triggers a rollout run when the nightly workflow, its helpers, or the build,
profile, kernel, and test files listed under its `push.paths` change. The workflow builds one verified production
artifact and runs the full suite in four forced-TCG shards and four forced-KVM shards, plus four
TCG shards built with `CC_OPTIMIZE_FOR_PERFORMANCE=y` in the test profile. The
aggregate checks O2 results separately, outside TCG/KVM parity. The O2 run skips
heap-snapshot code-shape tests (`heap-oom`, `print-oom` and their OOM variants):
they depend on unoptimized instruction shapes, not kernel behaviour. An unavailable KVM device fails
its axis instead of falling back to TCG. Separately, a flake hunt (weekly on Sundays and on manual runs; the daily and push runs skip it) runs the full suite three times in order (`-j 1`)
under TCG on one host CPU from the runner's allowed cpuset. Each iteration keeps its own report, including failures;
the aggregate compares the TCG/KVM results and counts passes per test out of three. It reports failed iterations and
missing results, and uploads reports and bounded failed-test evidence. A run without a hunt reports the flake job as
skipped, which counts as fine. A newer push to `features` cancels older axis and fuzz legs; the superseded run's
aggregate reports `axis=cancelled` and/or `fuzz=cancelled` for legs that were still running. A running hunt is
never cancelled by a newer run; at most one newer hunt waits behind it.

A `fuzz` job fuzzes the FAT driver, the ELF loader, the path parsers, the PS/2 keyboard driver and the CMOS clock reader for ten minutes each with libFuzzer
(`scripts/fuzz.sh`, see [development.md](development.md)); a crash, a sanitizer report, a harness invariant (such as a block left allocated) or a hang fails the job and
the aggregate, and the inputs are uploaded. `scripts/tests/fuzz-cases.sh` replays the seeds and the committed cases of every
fuzz target on each run.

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

## What the tests check

Every test boots its own copy of the disk and only reads `bin/`, `build/` and `programs/*/build/`, so tests can run side
by side; run directly (`bash scripts/tests/heap.sh` after `make all`) a test writes to `build/tests/<name>/`. Tests
that need extra programs (`programs/*test*`, `programs/syscheck`, `programs/sysfuzz`) add them to a copy of `bin/os.bin`. The out-of-memory
tests run on a pressure profile, a copy of the source built in the test's directory with a bigger per-process heap
budget (`scripts/tests/lib/budget-profile.sh`); the real image keeps the shipped value. Some tests compile the real
kernel source with the host compiler (with sanitizers) to check one function against many inputs (`host_check`).

| Area | Tests | What they check |
|---|---|---|
| Boot and CPU setup | `smoke`, `boot-segments`, `boot-area`, `kernel-bss`, `descriptor-tables`, `idt-load`, `interrupt-count`, `pic`, `pit`, `boot-clock`, `long-mode` | the shell starts and runs programs with exit status 0; the boot sector's segments, stack and A20, and its multi-read load of the whole kernel area (every sector in place, a drive error stops the boot); GDT, IDT, PIC and PIT state; the x86-64 kernel in long mode in the top 2 GiB, and its refusal on a CPU without long mode |
| GRUB boot | `multiboot-header`, `grub-boot` | the Multiboot header, and the ISO booting through GRUB into the same shell |
| Exceptions and privilege | `exception-frames`, `exceptions`, `kernel-exceptions`, `early-fault`, `kassert`, `stack-protector`, `panic`, `panic-screen`, `task-flags`, `tss-io` | one frame layout; a user fault ends only that program; kernel faults panic, also before the heap exists; the runtime asserts; the stack protector panics on a smashed canary; ring-3 access to ports and flags |
| Memory | `heap`, `heap-free`, `heap-checks`, `heap-map`, `memory-size`, `heap-oom`, `print-oom`, `user-pages`, `isolation`, `write-protect`, `null-page`, `process-limit` | heap rules and running out of memory without a crash or a leak; the heap built from the firmware map (holes, the first 6 MiB and the table reserved, memory above 4 GiB left out, on the host; a 64 MiB and a 1 GiB boot); the debug checks in `kmalloc` and `kfree` (a write past the end or into freed memory panics, bad frees change nothing, the release build leaves them out); user and kernel page permissions; the null page |
| Programs and processes | `elf-segments`, `elf-unwind`, `elf-limit`, `raw-program`, `load-unwind`, `process-release`, `process-exit`, `task-list`, `wait-queue`, `program-lookup`, `program-lookup-config`, `config-values`, `program-arguments`, `command-arguments`, `argument-oom`, `fpu-state`, `kernel-stacks`, `disk-concurrency`, `disk-slow-io`, `sleep`, `sleep-idle`, `clock`, `ls-format`, `coreutils`, `coreutils-files`, `edit-buffer`, `edit`, `worm-game`, `worm` | loading, refusing and releasing programs; arguments; task switching, sleeping and blocked tasks on wait queues; x87/SSE state per program; a kernel stack with a canary for each task; the programs in `0:/bin` (`ls` lines and colours against a model on the host; exit statuses and what `echo`, `ls`, `cat` and `clear` show, run by bare name; `rm`, `mv`, `mkdir` and `rmdir` leave exactly the expected tree on the disk and stop at their first error, and `date` and `uptime` print their line; `edit` saves what was typed as LF lines, refuses to save over a read-only file without changing the disk and quits on a second Ctrl+Q, and its text rules (the 32 KiB limit, CR bytes dropped, the cursor keys) are checked on the host against a model of lines); `worm` quits on `q` and ends by itself in the wall with no keys, and its rules (moves, turns, growing, the walls and its own body, food never on the worm) are checked on the host against a model of the worm; other tasks running while one waits for the disk, and the filesystem lock keeping concurrent file calls and program loads apart |
| Syscall boundary | `syscall-path`, `syscall-table`, `syscall-registers`, `user-pointers`, `syscall-fuzz`, `path-resolve`, `current-directory`, `environment-block`, `environment`, `spawn-blocks`, `spawn`, `spawn-start`, `wait`, `ps`, `file-relative` | return values and error codes, the current directory (`chdir`, `getcwd` through the real ABI, and what a started program inherits), the environment (the kernel's and the library's checks, `DEFAULT_PATH`, `get_environment`, `getenv`/`setenv`/`unsetenv`, what a started program gets), process ids and `spawn` (the argument block parser against a model, every refusal, what the child gets, the keyboard with and without `RORTHOX_SPAWN_BACKGROUND`, no slot or heap block kept), `wait` (exit, fault and pledge statuses, `RORTHOX_WAIT_NOHANG`, every refusal, a refused status pointer that keeps the record, blocking until the child ends, the keyboard back from a foreground child; the records ring, a wait another child's end wakes, a reused pid and the hand-back rule on the host in `process-exit`), `process_list` (the four console shells and the caller with every field, whole entries only, every refusal writing nothing; slot order, flags and name cuts on the host in `process-exit`) and `ps` listing itself, syscall table validation, arguments in registers (a bad `esp` or null data selectors are harmless, every register but `eax` comes back), bad user pointers; `programs/sysfuzz` makes seeded random calls from the syscall type table (the nightly runs 200,000 with a new seed), and the kernel must survive them and refuse every pointer at memory the program does not own |
| Console and keyboard | `serial-console`, `tty-scroll`, `tty-backspace`, `printc`, `formatting`, `klog`, `keyboard-burst`, `keyboard-queue`, `keyboard-scancode`, `keyboard-extended`, `keyboard-ctrl`, `keyboard-leds`, `readline`, `readline-edit`, `readline-history`, `completion`, `strtok`, `shell-command`, `rtc-helpers`, `rtc-read`, `rtc-syscall`, `key-wait`, `shell-idle`, `shell-jobs`, `consoles`, `kill` | screen, colours and cursor; the four consoles (Alt+F1 to Alt+F4, output and keys per console); the serial console carrying the same protocol lines as the debug port; the kernel log (levels, the ring, line cuts, control bytes); key handling (the Ctrl keys on the host: Ctrl+letters, a held Ctrl+C asks for one kill; `kill` ends programs with Ctrl+C and the shell's `kill`, with status -EINTR, and never a console's shell), the keyboard LEDs and waiting for a key with the CPU halted (syscall 33, also at the shell's prompt); the user library's string, line (editing, history, Tab completion) and time helpers; the CMOS clock reader (every register mode, the update flag, a tick-over under the reader, a dead battery) and the clock syscall; the shell's commands, jobs, PATH and variables |
| Disk and FAT16 reading | `disk-read`, `fat-chain`, `fat-directory`, `fat-entry`, `fat-lookup`, `fat-fixtures`, `fat-cache`, `fat-cursor`, `fat-vfat-read`, `fs-path`, `file-descriptors`, `file-read`, `path-release`, `open-oom` | ATA errors, chains, directories, lookups, long names, path rules, sector reads per operation, open files |
| Writing files | `fat-write`, `fat-write-cursor`, `fat-image-model`, `fat-vfat-name`, `fat-vfat-write`, `fat-directory-grow`, `fat-rename`, `fat-random`, `file-open-long`, `file-unlink`, `file-mkdir`, `file-rmdir`, `file-rename`, `file-readdir`, `file-syscalls`, `bin-readonly`, `fat-time`, `file-dates` | creating, growing, truncating, removing and renaming files and directories, on the host against a disk model and from ring 3 through syscalls 20 to 25, and `0:/bin` read-only in the built image (creating, renaming and removing in it, and writing a read-only program, give `-ERDONLY`, checked from outside with mtools); both FATs stay equal and `fsck.fat` agrees; file dates: the exact FAT time words for every operation (hand-computed, with the clock reads each one makes, on the host), the dates a guest run leaves in the image read back with an independent reader, renames keeping every time field, and the shipped files dated the image epoch in UTC |
| Disk image and build | `image-refresh`, `image-layout`, `old-image-read`, `fat-size`, `symbol-setup`, `release-profile`, `configure-check` | `configure.sh --check` and the default run list every missing tool on one `missing:` line and exit 1 before building, in a sandbox with a fake `PATH`; `make` rebuilds the image exactly when it should; the layout; old images still read; the kernel is exactly the size the boot sector loads; the release build has no test-only syscalls, writes nothing to the debug port and still sends its panic line to the serial port |
| Test protocol and helpers | `test-protocol`, `screen-waits`, `debugger-step`, `kvm-debugger`, `accelerator`, `test-isolation` | the debug-log protocol, the wait and TAP helpers, the gdbstub helper under TCG and KVM, `RORTHOX_ACCEL`, tests not disturbing each other |
| Runner, reports and CI | `runner`, `runner-startup`, `reports`, `select-tests`, `timing-refresh`, `ci-annotations`, `ci-artifact`, `ci-image`, `ci-image-job`, `ci-parity`, `ci-nightly`, `workflow`, `format-check` | the runner's exit statuses, limits and cleanup; its reports; the CI test selector; the build archive, image and workflow rules, without QEMU |
| Static analysis | `static-analysis` | cppcheck and clang-tidy find nothing new in the kernel and the programs (see below) |

`grub-boot` needs the GRUB packages. Without them it is reported as skipped (`1 skipped` and a `SKIPPED:` line)
instead of failing; `RORTHOX_REQUIRE_ISO=1 make test` turns that into a failure. With the packages, `grub-boot` and
the GRUB case of `write-protect` fail when `bin/rorthox.iso` is missing or holds another `kernel.bin` than
`bin/kernel.bin` (`make test` builds it first). `fsck.fat` (package `dosfstools`)
is required: without it `fat-fixtures`, `fat-image-model`, `fat-size`, `fat-write`, `file-syscalls`, `image-layout` and `isolation` fail (`image-layout`
also uses its `mkfs.fat`).

## Static analysis

```sh
make analyze
```

runs `scripts/tests/static-analysis.sh`, which `make test` runs too. It reads the compile commands of the build
(`build/compile_commands.json`, so it checks exactly what was compiled, with the same flags and Kconfig options) and
runs cppcheck on the kernel and every program, and clang-tidy (the Clang static analyzer and the bug-prone checks
listed in `.clang-tidy`) on the kernel, the stdlib and the programs of the user image. Any finding fails the test
and is printed with its file and line. It needs `cppcheck` and `clang-tidy-18` (`sudo apt-get install cppcheck
clang-tidy-18` on Ubuntu 24.04), or run it in the CI image: `./ci/run.sh make analyze`. Without the tools the test is
skipped; `RORTHOX_REQUIRE_ANALYSIS=1` (set in CI) makes that a failure.

A finding that can't happen is suppressed on its line with the reason next to it (`// NOLINTNEXTLINE(<check>)` for
clang-tidy, `// cppcheck-suppress <id>` for cppcheck). The deliberate bugs of the test programs (a double free, a
write to address 0) are listed with their reason in `scripts/analysis-suppressions.txt`.

## Running in the CI image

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
  ghcr.io/oriapp/rorthox-build@sha256:d69735e024dd1f73b6549da6a7b195f47ced0bc86b953ad7c3fc01893f7938e7 make test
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
