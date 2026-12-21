#!/usr/bin/env bash
#
# The kernel heap covers the RAM it is given: boot bin/os.bin with 64 MiB and with 1 GiB. Each boot: the shell
# runs a program, the kernel logs its "mem:" frame count, and the heap table (kernel_heap_table, read through
# the monitor) has one entry per frame of the RAM, all but a little of it, and more than half of them free.
# At 1 GiB the heap is bigger than the 100 MiB it had when it was fixed.
#
# Env: BOOT_TIMEOUT=60 (seconds to wait for the shell)

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
. ./scripts/qemu-lib.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/memory-size
mkdir -p "$OUT"
cp bin/os.bin "$OUT/disk.bin"

# boot <MiB> <fewest free blocks>
boot() {
    local mib="$1" dir="$OUT/m$1" frames= free=
    QEMU_RAM_MIB=$mib
    qemu_start "$OUT/disk.bin" "$dir"
    if wait_shell "$BOOT_TIMEOUT"; then
        free=$(heap_free_blocks) || free=
        frames=$(wc -c < "$dir/heap-entries.dump") || frames=
        run_program "blank.elf" 60 || true
        check_that "-m $mib: the shell starts a program" test "${Q_STATUS:-}" = 0
    fi
    qemu_stop || true
    echo "  -m $mib: heap table frames ${frames:-none}, free ${free:-none}"
    check_that "-m $mib: the kernel logs its frames" grep -q '\] mem: ' <(klog_lines "$dir/debugcon.log")
    check_that "-m $mib: the frames fit the RAM and cover all but a little of it" \
        test "${frames:-0}" -le $((mib * 256)) -a "${frames:-0}" -ge $(((mib - 2) * 256))
    check_that "-m $mib: the heap table has at least $2 free blocks, more than half of the frames" \
        test "${free:-0}" -ge "$2" -a "${free:-0}" -gt $((${frames:-0} / 2))
    check "-m $mib: no kernel panic" "$dir/debugcon.log" "$Q_PANIC" absent
}

boot 64 1
boot 1024 25601
finish memory-size
