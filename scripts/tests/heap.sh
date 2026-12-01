#!/usr/bin/env bash
#
# The kernel heap must refuse a request bigger than any free run of blocks. Copy bin/os.bin,
# add programs/heaptest to the copy only, boot it and run heaptest.elf: it asks for 96 MiB of
# the 100 MiB heap (more than is free after boot) and expects NULL, then checks that a small
# allocation still works. It reports both as TAP results; the plan must match and the program
# must end with status 0. bin/os.bin itself must not change. The QEMU part runs on a separately
# built copy where only the per-process allocation budget is raised to the whole heap
# (lib/pressure-profile.sh), so the heap itself refuses the request, not the budget.
#
# Env: BOOT_TIMEOUT=60 (seconds to wait for the shell)   RUN_TIMEOUT=60 (for heaptest)

set -euo pipefail
cd "$(dirname "$0")/../.."
# The QEMU part runs on the 100 MiB process-budget profile (lib/pressure-profile.sh).
. ./scripts/tests/lib/pressure-profile.sh
pressure_profile heap.sh "$@"
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-60}"
QEMU_TIMEOUT="${QEMU_TIMEOUT:-180}"
. ./scripts/qemu-lib.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/heap
PROGRAM=programs/heaptest/build/heaptest.elf
mkdir -p "$OUT"

# The 96 MiB request is sized for 128 MiB of RAM.
[ -f "$PROGRAM" ] || { echo "heap: $PROGRAM not found, run 'make all' first" >&2; exit 1; }
[ "$QEMU_RAM_MIB" -ge 128 ] || { echo "heap: needs QEMU_RAM_MIB >= 128 (is $QEMU_RAM_MIB)" >&2; exit 1; }

image_hash() { sha256sum bin/os.bin | cut -d' ' -f1; }
hash_before=$(image_hash)
cp bin/os.bin "$OUT/heap.bin"
mcopy -i "$OUT/heap.bin" "$PROGRAM" ::

echo "heap: boot a copy of bin/os.bin with heaptest.elf and run it"
qemu_start "$OUT/heap.bin" "$OUT"
if wait_shell "$BOOT_TIMEOUT"; then
    run_program "heaptest.elf" "$RUN_TIMEOUT" || true
    tap_check "heaptest: the oversized request is refused, a small allocation still works"
    check_that "heaptest ended with status 0" test "${Q_STATUS:-}" = 0
    run_program "blank.elf" "$RUN_TIMEOUT" || true
    check_that "the shell still starts a program afterwards" test "${Q_STATUS:-}" = 0
fi
qemu_stop || true

hash_after=$(image_hash)
[ "$hash_before" = "$hash_after" ] && echo "unchanged" > "$OUT/image.txt" || echo "changed" > "$OUT/image.txt"
check "no kernel panic (debug log)"          "$Q_LOG"          "$Q_PANIC" absent
check "bin/os.bin not changed by the test"   "$OUT/image.txt"  "unchanged" line
pressure_profile_checks "$OUT"
finish heap
