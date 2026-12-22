#!/usr/bin/env bash
#
# Replay of the fuzz harnesses' inputs. scripts/fuzz/{fat,elf,path,ps2,rtc,resolve,environment,argv,memmap}.c run the FAT driver, the ELF loader,
# the path parsers, the PS/2 keyboard driver, the CMOS clock reader, the current-directory resolver, the environment checks, spawn's argument block parser and the memory map readers on the host (docs/development.md says how to fuzz them). Here every seed (the disk image
# and the test volumes, the program ELF files, the paths of the legacy path matrix; none for ps2, rtc, resolve, environment, argv and memmap) and every committed case
# (scripts/fuzz/cases/<target>: an input that once crashed a parser, and hand-made edge inputs) goes once
# through its harness, built with the host compiler, AddressSanitizer and UndefinedBehaviorSanitizer, all in one
# process per target, so an input that depends on what the one before it left behind fails as well.
# An input fails on a sanitizer report or on an invariant of the harness (nothing allocated after the call, a
# refused input leaves the caller alone, an accepted ELF file maps inside the program window, ...; each
# harness's header lists them). The replay is deterministic and needs no libFuzzer.
#
# Needs python3, mtools and mkfs.fat (the seeds include the foreign-made test volumes). Env: HOST_CC=cc

set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh
host_begin fuzz-cases scripts/fuzz.sh
export FUZZ_OUT="$OUT/fuzz"

echo "fuzz-cases: seeds"
if bash scripts/fuzz.sh seeds > "$OUT/seeds.log" 2>&1; then echo built > "$OUT/seeds.txt"; else sed 's/^/  /' "$OUT/seeds.log"; fi
check "seeds built" "$OUT/seeds.txt" "built" line

# Every input of a target: its seeds and its committed cases.
count_inputs() {
    find "$FUZZ_OUT/seeds/$1" "scripts/fuzz/cases/$1" -type f ! -name '.*' | wc -l
}

for target in fat elf elf64 path ps2 rtc resolve environment argv memmap; do
    echo "fuzz-cases: $target"
    inputs=$(count_inputs "$target")
    if bash scripts/fuzz.sh replay "$target" > "$OUT/replay-$target.log" 2>&1; then status=0; else status=$?; fi
    sed 's/^/  /' "$OUT/replay-$target.log" | head -n 30
    echo "exit=$status" > "$OUT/replay-$target-status.txt"
    check "$target: replay exited with status 0" "$OUT/replay-$target-status.txt" "exit=0" line
    check "$target: all $inputs inputs (seeds and cases) went through the harness" "$OUT/replay-$target.log" \
        "fuzz replay $target: $inputs inputs, 0 failed" line
    check_that "$target: there are committed cases" test -n "$(find "scripts/fuzz/cases/$target" -type f ! -name '.*' | head -n 1)"
done

# Every ELF case says what the loader has to do with it (the replay checks it: scripts/fuzz/elf.c).
check_that "elf: every case is named accept-... or refuse-..." test -z "$(find scripts/fuzz/cases/elf scripts/fuzz/cases/elf64 -type f ! -name '.*' ! -name 'accept-*' ! -name 'refuse-*')"

host_end
