#!/usr/bin/env bash
#
# Fuzzing of the three parsers that read data a program or a disk controls: the FAT16/VFAT driver
# (fat), the ELF loader (elf) and the path parsers (path), of the PS/2 keyboard driver (ps2), which
# reads what a keyboard sends, of the CMOS clock reader (rtc), of the current-directory resolver (resolve), which
# reads the paths programs give, of the environment checks (environment), which read the blocks programs give, and of spawn's
# argument block parser (argv), which reads the argument blocks programs give, and of the memory map readers (memmap), which
# read what the firmware reports. The harnesses are scripts/fuzz/<target>.c;
# they run the real kernel sources on the host (scripts/tests/host stand-ins for the heap, the disk,
# the file layer and the keyboard controller; the clock's is in its harness). docs/development.md says how to run one and how to turn a crash into a case.
#
#   scripts/fuzz.sh build [target...]        libFuzzer binaries (clang) in build/fuzz/<target>
#   scripts/fuzz.sh seeds                    seed inputs in build/fuzz/seeds/<target>
#   scripts/fuzz.sh run <target> <seconds>   fuzz for that long (the corpus grows in build/fuzz/corpus/<target>)
#   scripts/fuzz.sh replay [target...]       feed every seed and committed case (scripts/fuzz/cases/<target>)
#                                            through the harness once, built with the host compiler (gcc)
#                                            and the sanitizers, no libFuzzer; scripts/tests/fuzz-cases.sh runs this
#
# LeakSanitizer is off: the kernel heap is the kalloc stand-in, which counts live blocks, and every harness checks that count after
# each input. (LeakSanitizer also needs ptrace, which the CI container does not promise.)
# Needs a configured tree (make all: build/config, bin/os.bin and the program ELF files).
# Exit status of run (checked on planted bugs): 0 time up with no finding, 77 a crash or a sanitizer report, 70 an input that took
# longer than 30 s, 71 out of memory (more than 2 GiB); the input that did it is
# build/fuzz/artifacts/<target>/, with a minimized copy (.min) next to it.
# Env: FUZZ_CLANG=clang-18   HOST_CC=cc   FUZZ_OUT=build/fuzz (where binaries, seeds, corpus and findings go)

set -euo pipefail
cd "$(dirname "$0")/.."

TARGETS="fat elf elf64 path ps2 rtc resolve environment argv memmap"
FUZZ_CLANG="${FUZZ_CLANG:-clang-18}"
HOST_CC="${HOST_CC:-cc}"
OUT="${FUZZ_OUT:-build/fuzz}"
COMMON=(-std=gnu99 -g -include scripts/fuzz/rename.h -fno-builtin -no-pie -fno-pie -w -ffunction-sections -fdata-sections -Wl,--gc-sections -I kernel -I kernel/arch/i686 -I kernel/arch/i686/task -I kernel/arch/x86 -I kernel/arch/i686/include -I include -I build/config -I scripts/tests/host)
KERNEL_BASE="scripts/tests/host/kalloc.c kernel/string/string.c kernel/memory/memory.c"

sources() {
    case "$1" in
        fat) echo "scripts/fuzz/fat.c scripts/tests/host/fat-image.c $KERNEL_BASE kernel/fs/pparser.c kernel/fs/file.c kernel/disk/streamer.c kernel/fs/fat/fat16.c kernel/fs/fat/vfat.c" ;;
        elf | elf64) echo "scripts/fuzz/elf.c $KERNEL_BASE kernel/loader/formats/elfloader.c" ;;
        path) echo "scripts/fuzz/path.c $KERNEL_BASE kernel/fs/pparser.c" ;;
        ps2) echo "scripts/fuzz/ps2.c" ;;
        rtc) echo "scripts/fuzz/rtc.c" ;;
        resolve) echo "scripts/fuzz/resolve.c kernel/fs/path.c" ;;
        environment) echo "scripts/fuzz/environment.c kernel/task/environment.c programs/stdlib/src/environment.c" ;;
        argv) echo "scripts/fuzz/argv.c kernel/task/args.c" ;;
        memmap) echo "scripts/fuzz/memmap.c kernel/memory/memmap.c" ;;
    esac
}

# The longest input worth trying: the FAT image part that matters, an ELF file, a path.
max_len() {
    case "$1" in
        fat | elf | elf64) echo 262144 ;;
        path) echo 300 ;;
        ps2 | rtc) echo 4096 ;;
        resolve) echo 1202 ;;
        environment) echo 4096 ;;
        argv) echo 4098 ;;
        memmap) echo 65537 ;;
    esac
}

die() {
    echo "fuzz: $*" >&2
    exit 2
}

valid_target() {
    case " $TARGETS " in *" $1 "*) return 0 ;; esac
    die "unknown target '$1' (fat, elf, elf64, path, ps2, rtc, resolve, environment, argv or memmap)"
}

need_tree() {
    [ -f build/config/rorthox-config.h ] && [ -f bin/os.bin ] || die "run 'make all' first (build/config and bin/os.bin are missing)"
}

targets_of() {
    local t
    if [ $# -eq 0 ]; then echo "$TARGETS"; return; fi
    for t in "$@"; do valid_target "$t"; done
    echo "$*"
}

# elf64 fuzzes the loader for the x86-64 class rule: its <asm/elf.h> goes in front of every source.
target_flags() {
    case "$1" in elf64) echo "-D_GNU_SOURCE -include kernel/arch/x86_64/include/asm/elf.h" ;; esac
}

cmd_build() {
    local t
    need_tree
    command -v "$FUZZ_CLANG" > /dev/null || die "$FUZZ_CLANG not found (libFuzzer needs clang and libclang-rt-18-dev)"
    mkdir -p "$OUT"
    for t in $(targets_of "$@"); do
        # shellcheck disable=SC2046
        "$FUZZ_CLANG" "${COMMON[@]}" $(target_flags "$t") -O1 -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all \
            $(sources "$t") -o "$OUT/$t" 2> "$OUT/$t-build.log" || { cat "$OUT/$t-build.log" >&2; die "building $t failed"; }
        echo "fuzz: built $OUT/$t"
    done
}

cmd_seeds() {
    local seeds="$OUT/seeds" fx="$OUT/fixtures" f
    need_tree
    rm -rf "$seeds" "$fx"
    mkdir -p "$seeds/fat" "$seeds/elf" "$seeds/elf64" "$seeds/path" "$seeds/ps2" "$seeds/rtc" "$seeds/resolve" "$seeds/environment" "$seeds/argv" "$seeds/memmap" "$fx"
    # FAT: the first 256 KiB of the disk image, and of the legacy and foreign-made (mtools, mkfs.fat) test volumes.
    # (PS/2, the clock, the resolver, the environment, argv and memmap have no seeds of their own: their committed cases start the corpus.)
    head -c 262144 bin/os.bin > "$seeds/fat/os-bin"
    python3 -B scripts/tests/lib/legacy-fat-image.py history "$fx/legacy-history.img" > /dev/null
    python3 -B scripts/tests/lib/legacy-fat-image.py labelled "$fx/legacy-labelled.img" > /dev/null
    python3 -B scripts/tests/lib/vfat-fixtures.py "$fx/vfat" > "$fx/vfat.log" 2>&1 || { cat "$fx/vfat.log" >&2; die "vfat-fixtures.py failed"; }
    for f in "$fx"/*.img "$fx"/vfat/*.img; do
        head -c 262144 "$f" > "$seeds/fat/$(basename "$f" .img)"
    done
    # ELF: every program the build made (the replay has to accept them: accept-).
    for f in programs/*/build/*.elf; do
        [ -f "$f" ] && cp "$f" "$seeds/elf/accept-$(basename "$f")"
    done
    # Paths: the paths of the legacy path matrix.
    python3 -B - scripts/tests/host/fs-path-legacy.txt "$seeds/path" << 'PY'
import re, sys
for number, line in enumerate(open(sys.argv[1], encoding='latin-1')):
    path = line.rstrip('\n').split(' v=')[0]
    path = '' if path == '(empty)' else re.sub(r'\\x([0-9A-Fa-f]{2})', lambda m: chr(int(m[1], 16)), path)
    with open(f'{sys.argv[2]}/matrix-{number:04d}', 'wb') as out:
        out.write(path.encode('latin-1'))
PY
    rm -rf "$fx"
}

# Shrinks every input libFuzzer saved for a target (not the .min files) to a .min file beside it.
minimize() {
    local t="$1" f
    for f in "$OUT/artifacts/$t"/*; do
        case "$f" in *.min | *.log) continue ;; esac
        [ -f "$f" ] || continue
        sanitizer_env timeout 300 "$OUT/$t" -minimize_crash=1 -runs=5000 -max_len="$(max_len "$t")" -timeout=30 \
            -exact_artifact_path="$f.min" "$f" > "$f.min.log" 2>&1 || true
    done
}

# Runs a command with the sanitizers' exit status set to libFuzzer's, so every kind of finding gives 77.
sanitizer_env() {
    ASAN_OPTIONS="detect_leaks=0:exitcode=77${ASAN_OPTIONS:+:$ASAN_OPTIONS}" UBSAN_OPTIONS="exitcode=77:print_stacktrace=1${UBSAN_OPTIONS:+:$UBSAN_OPTIONS}" "$@"
}

cmd_run() {
    local t="${1:-}" seconds="${2:-}" status=0
    [ -n "$t" ] && [ -n "$seconds" ] || die "usage: fuzz.sh run <fat|elf|elf64|path|ps2|rtc|resolve|environment|argv|memmap> <seconds>"
    valid_target "$t"
    case "$seconds" in '' | *[!0-9]*) die "seconds must be a number" ;; esac
    cmd_build "$t"
    cmd_seeds
    mkdir -p "$OUT/corpus/$t" "$OUT/artifacts/$t"
    sanitizer_env "$OUT/$t" -max_total_time="$seconds" -max_len="$(max_len "$t")" -len_control=0 -timeout=30 -rss_limit_mb=2048 \
        -error_exitcode=77 -detect_leaks=0 -print_final_stats=1 -artifact_prefix="$OUT/artifacts/$t/" \
        "$OUT/corpus/$t" "$OUT/seeds/$t" "scripts/fuzz/cases/$t" || status=$?
    case "$status" in
        0) echo "fuzz $t: no finding in $seconds s" ;;
        77) echo "fuzz $t: crash or sanitizer report, input in $OUT/artifacts/$t/" ;;
        70) echo "fuzz $t: an input took more than 30 s, in $OUT/artifacts/$t/" ;;
        71) echo "fuzz $t: out of memory, input in $OUT/artifacts/$t/" ;;
        *) echo "fuzz $t: libFuzzer exited with status $status" ;;
    esac
    [ "$status" = 0 ] || minimize "$t"
    return "$status"
}

# Builds scripts/fuzz/replay.c and the target with the host compiler and runs every seed and case through it.
cmd_replay() {
    local t inputs failed=0 bin
    need_tree
    [ -d "$OUT/seeds" ] || cmd_seeds
    for t in $(targets_of "$@"); do
        bin="$OUT/replay-$t"
        # shellcheck disable=SC2046
        "$HOST_CC" "${COMMON[@]}" $(target_flags "$t") -O0 -fsanitize=address,undefined -fno-sanitize-recover=all \
            scripts/fuzz/replay.c $(sources "$t") -o "$bin" 2> "$bin-build.log" || { cat "$bin-build.log" >&2; die "building the $t replay failed"; }
        shopt -s nullglob
        inputs=("$OUT/seeds/$t"/*)
        inputs+=("scripts/fuzz/cases/$t"/*)
        if { ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=print_stacktrace=1 timeout 600 "$bin" "${inputs[@]}" > "$bin.log" 2>&1; } 2> /dev/null; then
            echo "fuzz replay $t: $(tail -n 1 "$bin.log" | sed 's/^replay: //'), 0 failed"
        else
            failed=1
            # Name the input that did it: run again, each file named on stderr before it runs.
            { ASAN_OPTIONS=detect_leaks=0 timeout 600 "$bin" -v "${inputs[@]}" 2>&1 | grep -a "^at " | tail -n 1 > "$bin.at"; } 2> /dev/null || true
            echo "fuzz replay $t: FAILED on $(sed 's/^at //' "$bin.at"), see $bin.log"
            head -n 30 "$bin.log" | cut -c1-300
        fi
    done
    return "$failed"
}

case "${1:-}" in
    build) shift; cmd_build "$@" ;;
    seeds) cmd_seeds ;;
    run) shift; cmd_run "$@" ;;
    replay) shift; cmd_replay "$@" ;;
    *) die "usage: fuzz.sh build [target...] | seeds | run <target> <seconds> | replay [target...]" ;;
esac
