#!/usr/bin/env bash
#
# heap_free() must ignore pointers that don't start a taken run of blocks (NULL, outside the heap,
# unaligned, the middle of a run, a second free). Copy bin/os.bin, add programs/heapfree to the
# copy only, boot it and run heapfree.elf twice from the shell. heapfree.elf runs the kernel's
# own heap.c on a private table with guard bytes around it, and also calls the real free(NULL)
# syscall; each case is a TAP result (the whole array, guards and table, must be as expected
# after it). Each run must end with a matching plan and status 0, and the shell must start a
# program after the second run. bin/os.bin itself must not change.
#
# Env: BOOT_TIMEOUT=60 (seconds to wait for the shell)   RUN_TIMEOUT=60 (for each run)

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-60}"
QEMU_TIMEOUT="${QEMU_TIMEOUT:-180}"
. ./scripts/qemu-lib.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/heap-free
PROGRAM=programs/heapfree/build/heapfree.elf
mkdir -p "$OUT"
[ -f "$PROGRAM" ] || { echo "heap-free: $PROGRAM not found, run 'make all' first" >&2; exit 1; }

image_hash() { sha256sum bin/os.bin | cut -d' ' -f1; }
hash_before=$(image_hash)
cp bin/os.bin "$OUT/heap-free.bin"
mcopy -i "$OUT/heap-free.bin" "$PROGRAM" ::

echo "heap-free: boot a copy of bin/os.bin with heapfree.elf and run it twice"
qemu_start "$OUT/heap-free.bin" "$OUT"
if wait_shell "$BOOT_TIMEOUT"; then
    # A second run only after a clean first one: it shows the first run left the kernel's heap alone.
    for run in one two; do
        run_program "heapfree.elf $run" "$RUN_TIMEOUT" || true
        tap_check "$run run: free(NULL) syscall and every heap case"
        check_that "$run run ended with status 0" test "${Q_STATUS:-}" = 0
        [ "${Q_STATUS:-}" = 0 ] || break
    done
    run_program "blank.elf" "$RUN_TIMEOUT" || true
    check_that "the shell still starts a program afterwards" test "${Q_STATUS:-}" = 0
fi
qemu_stop || true

hash_after=$(image_hash)
[ "$hash_before" = "$hash_after" ] && echo "unchanged" > "$OUT/image.txt" || echo "changed" > "$OUT/image.txt"
check "no kernel panic (debug log)"          "$Q_LOG"          "$Q_PANIC" absent
check "bin/os.bin not changed by the test"   "$OUT/image.txt"  "unchanged" line
finish heap-free
