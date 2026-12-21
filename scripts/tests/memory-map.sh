#!/usr/bin/env bash
#
# The kernel reads the firmware's memory map at boot (kernel/memory/memmap.c, kernel/boot/bootmem.c).
# Host check first (scripts/tests/host/memmap.c: the E820 and Multiboot 1 readers and the sanitize
# on fixed and random maps against an independent model, under ASan and UBSan). Then one boot per
# path, each until the kernel logs its usable total ("mem: usable <n> KiB"), which must lie within
# 1 MiB under the RAM QEMU was given (the BIOS keeps the hole under 1 MiB and a little at the top):
#   boot sector   the E820 entries kernel/arch/x86/boot/boot.asm read, -m QEMU_RAM_MIB (rorthox-config.env)
#   -kernel       the mmap of QEMU's Multiboot loader, with -m 1024
#
# Env: BOOT_TIMEOUT=60 (seconds to wait for the line)   HOST_CC=cc

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
. ./scripts/qemu-lib.sh

host_begin memory-map bin/kernel.bin
host_check memmap $HOST_UBSAN -- scripts/tests/host/memmap.c kernel/memory/memmap.c
host_cases "memmap" checks table random

cp bin/os.bin "$OUT/disk.bin"
USABLE_ERE='^I \[[0-9]+\] mem: usable [0-9]+ KiB$'

# boot <name> <MiB>: boot with that much RAM until the usable total is logged, and check it.
boot() {
    local name="$1" mib="$2" kib
    echo "memory-map: $name, -m $mib"
    QEMU_RAM_MIB=$mib
    qemu_start "$OUT/disk.bin" "$OUT/$name"
    wait_log "$USABLE_ERE" "$BOOT_TIMEOUT" || true
    qemu_stop || true
    kib=$(klog_lines "$OUT/$name/debugcon.log" | sed -nE 's/^I \[[0-9]+\] mem: usable ([0-9]+) KiB$/\1/p' | head -n 1)
    echo "  usable ${kib:-none} KiB of $((mib * 1024))"
    check_that "$name: the usable total lies within 1 MiB under -m $mib" \
        test -n "$kib" -a "${kib:-0}" -le $((mib * 1024)) -a "${kib:-0}" -gt $(((mib - 1) * 1024))
    check "$name: no kernel panic" "$OUT/$name/debugcon.log" "$Q_PANIC" absent
}

boot boot-sector "$QEMU_RAM_MIB"
Q_KERNEL=bin/kernel.bin
boot multiboot 1024
unset Q_KERNEL

host_end
