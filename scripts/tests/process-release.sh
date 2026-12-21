#!/usr/bin/env bash
#
# A program that ends must give back the kernel heap it used, its process object included.
# Boot a copy of bin/os.bin, count the free kernel heap blocks while the shell is idle, run
# "blank.elf tag1", count again, run "blank.elf tag2" and count once more. No launch may keep a
# block (KEPT_PER_LAUNCH), the shell's command nodes included. The free blocks are counted in the
# kernel's heap table, read through the QEMU monitor while the guest is stopped (the table is kernel
# memory and no syscall shows it). The shell is idle when the program has written its "# end" line
# (it is gone) and the shell has printed its prompt after the launch (it has freed its command
# nodes and waits for keys). bin/os.bin itself must not change.
#
# Env: BOOT_TIMEOUT=60 (seconds to wait for the shell)   RUN_TIMEOUT=30 (for each launch)

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-30}"
QEMU_TIMEOUT="${QEMU_TIMEOUT:-180}"
. ./scripts/qemu-lib.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/process-release
mkdir -p "$OUT"

# Blocks each launch keeps for good: none. The user library frees the shell's two command nodes for
# "blank.elf tagN" when the launch syscall returns.
KEPT_PER_LAUNCH=0

# free_blocks: print the number of free heap blocks, from the kernel's own heap table (qemu-lib.sh): read with the
# guest stopped until two reads agree, so a block that print borrows for a moment is not counted.
free_blocks() { heap_free_blocks; }

image_hash() { sha256sum bin/os.bin | cut -d' ' -f1; }
hash_before=$(image_hash)
cp bin/os.bin "$OUT/process-release.bin"
: > "$OUT/counts.txt"

echo "process-release: count free heap blocks around two launches of blank.elf"
qemu_start "$OUT/process-release.bin" "$OUT"
counts=()
statuses=()
if wait_shell "$BOOT_TIMEOUT" && n=$(free_blocks); then
    counts+=("$n")
    for k in 1 2; do
        run_program "blank.elf tag$k" "$RUN_TIMEOUT" || break
        statuses+=("$Q_STATUS")
        # The shell has freed its command nodes once it prints its prompt after the launch.
        wait_shell "$RUN_TIMEOUT" && n=$(free_blocks) || break
        counts+=("$n")
    done
fi
qemu_stop || true

echo "  free blocks: ${counts[*]:-none} (each launch may keep $KEPT_PER_LAUNCH)"
for k in 1 2; do
    if [ "${#counts[@]}" -gt "$k" ]; then
        echo "launch $k kept=$((counts[k - 1] - counts[k]))" >> "$OUT/counts.txt"
    fi
done
echo "ended=${#statuses[@]} statuses=${statuses[*]:-}" > "$OUT/ended.txt"

check "no kernel panic (debug log)"                 "$Q_LOG"            "$Q_PANIC" absent
check "both launches ended with status 0"           "$OUT/ended.txt"    "ended=2 statuses=0 0" line
check "launch 1 kept $KEPT_PER_LAUNCH blocks"       "$OUT/counts.txt"   "launch 1 kept=$KEPT_PER_LAUNCH" line
check "launch 2 kept $KEPT_PER_LAUNCH blocks"       "$OUT/counts.txt"   "launch 2 kept=$KEPT_PER_LAUNCH" line

hash_after=$(image_hash)
[ "$hash_before" = "$hash_after" ] && echo "unchanged" > "$OUT/image.txt" || echo "changed" > "$OUT/image.txt"
check "bin/os.bin not changed by the test"  "$OUT/image.txt"  "unchanged" line
finish process-release
