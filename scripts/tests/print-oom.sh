#!/usr/bin/env bash
#
# The print and printc syscalls copy the user's text through a checked copy that needs no kernel
# heap, so with the heap full they must still print it and return 0, and never print what was
# left in a kernel buffer. Copy bin/os.bin, add programs/printoom to the
# copy only, and boot it. printoom.elf leaves one free block, prints a line, takes the last block,
# calls print and printc, and reports TAP results: both returned 0 and no block was free while they
# ran. Their text must show on the screen, and no second copy of the line before may reach it.
# Then blank.elf must start from the shell.
# printoom.elf counts free blocks in copies of the kernel's heap table that a debugger writes into
# it through QEMU's gdbstub (scripts/tests/lib/heap-snapshot.sh); when print and printc are called,
# the debugger checks that the heap table is still the copy taken just before (no block free).
# The debugger also records any kernel heap allocation that fails while print and printc run: there
# must be none.
# printoom writes "# ready printoom" before each key it waits for. The first comes once the shell is
# back at its own key request (its prompt printed, nothing more to allocate) and printoom owns the
# keyboard: the heap gets full only then, with the debugger attached. The second comes after the
# results, with the heap given back: the screen holds all the syscalls printed and nothing is
# printing or scrolling, so it is read there (the printed text is the feature).
# The QEMU part runs on a separately built copy where only the per-process allocation budget is
# raised to the whole heap (lib/pressure-profile.sh), so one program can fill the heap.
# bin/os.bin itself must not change.
#
# Needs python3. Env: BOOT_TIMEOUT=60 (seconds to wait for the shell)   RUN_TIMEOUT=60 (for each step)

set -euo pipefail
cd "$(dirname "$0")/../.."
. ./build/config/rorthox-config.env
. ./scripts/tests/lib/heap-snapshot.sh
require_unoptimized
# The QEMU part runs on the 100 MiB process-budget profile (lib/pressure-profile.sh).
. ./scripts/tests/lib/pressure-profile.sh
pressure_profile print-oom.sh "$@"
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-60}"
QEMU_TIMEOUT="${QEMU_TIMEOUT:-180}"
. ./scripts/qemu-lib.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/print-oom
PROGRAM=programs/printoom/build/printoom.elf
mkdir -p "$OUT"
[ -f "$PROGRAM" ] || { echo "print-oom: $PROGRAM not found, run 'make all' first" >&2; exit 1; }
[ "$QEMU_RAM_MIB" -ge 128 ] || { echo "print-oom: needs QEMU_RAM_MIB >= 128 (is $QEMU_RAM_MIB)" >&2; exit 1; }

heap_snapshot_setup "$OUT" || { echo "print-oom: setup failed (kernel symbols or heap settings)" >&2; exit 1; }

image_hash() { sha256sum bin/os.bin | cut -d' ' -f1; }
hash_before=$(image_hash)
cp bin/os.bin "$OUT/print-oom.bin"
mcopy -i "$OUT/print-oom.bin" "$PROGRAM" ::

screen_read=0
printoom_status=
QEMU_FLAGS="$HEAP_QEMU_FLAGS" qemu_start "$OUT/print-oom.bin" "$OUT"
heap_snapshot_trap
if wait_shell "$BOOT_TIMEOUT"; then
    start_program "printoom.elf"
    # The heap gets full only after a key, once the shell is back at its own key request with
    # printoom owning the keyboard, and the heap debugger is attached. Two syscalls (print, printc)
    # are checked against their copies.
    if wait_ready printoom 1 "$RUN_TIMEOUT" && heap_snapshot_attach "$PROGRAM" "$OUT" 2 sites; then
        qemu_cmd "sendkey g"
        # The results are in, the heap is back, and printoom waits for a second key.
        if wait_log '^# ready printoom$' "$RUN_TIMEOUT" 2 && heap_snapshot_detached "$RUN_TIMEOUT" &&
            screen_dump "$OUT/after.bin"; then
            screen_read=1
        fi
        qemu_cmd "sendkey k"
    fi
    if end_program "$RUN_TIMEOUT"; then
        printoom_status="$Q_STATUS"
        tap_check "print and printc returned 0 with the heap full, no block was free"
        run_program "blank.elf" "$RUN_TIMEOUT" || true
    fi
fi
qemu_stop || true
heap_snapshot_wait "$OUT"

# What the two syscalls printed with no heap left, and that the line before them is there once.
if [ "$screen_read" = 1 ]; then
    vga_to_text "$OUT/after.bin" > "$OUT/after.txt"
else
    : > "$OUT/after.txt"
fi
echo "good=$(grep -cF "printoom: last good line" "$OUT/after.txt" || true)" > "$OUT/good.txt"

check_that "the screen was read after the results" test "$screen_read" = 1
check "print text shown"                              "$OUT/after.txt"  "printoom: print got through"
check "printc text shown"                             "$OUT/after.txt"  "printoom: printc got through"
check "old buffer contents not printed again"         "$OUT/good.txt"   "good=1" line
check_that "printoom ended with status 0"             test "$printoom_status" = 0
check_that "blank.elf started from the shell afterwards (status 0)" test "${Q_STATUS:-}" = 0
check "no kernel panic (debug log)"                   "$Q_LOG"          "$Q_PANIC" absent
heap_snapshot_checks "" "$OUT"
heap_snapshot_site "" "$OUT" none

hash_after=$(image_hash)
[ "$hash_before" = "$hash_after" ] && echo "unchanged" > "$OUT/image.txt" || echo "changed" > "$OUT/image.txt"
check "bin/os.bin not changed by the test"  "$OUT/image.txt"  "unchanged" line
pressure_profile_checks "$OUT"
finish print-oom
