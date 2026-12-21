#!/usr/bin/env bash
# Full-range, caller-owned, writable syscall-8 output; no partial stores on refusal.
set -euo pipefail
cd "$(dirname "$0")/../.."
. scripts/qemu-lib.sh
. scripts/tests/lib/syscheck.sh
host_begin program-arguments programs/blank/build/blank.elf
host_check program-arguments -rdynamic -- \
    scripts/tests/host/program-arguments.c scripts/tests/host/kalloc.c scripts/tests/host/process-host.c \
    kernel/isr80h/process.c kernel/task/process.c kernel/task/task.c kernel/loader/formats/elfloader.c \
    kernel/string/string.c kernel/memory/memory.c -- programs/blank/build/blank.elf
host_check user-paging -rdynamic -- \
    scripts/tests/host/user-paging.c scripts/tests/host/kalloc.c kernel/arch/i686/memory/paging/paging.c -- \
    programs/blank/build/blank.elf
[ "${HOST_ONLY:-0}" = 0 ] || { host_end; exit 0; }
IMAGE="$OUT/os.bin"
cp bin/os.bin "$IMAGE"
mcopy -o -i "$IMAGE" programs/syscheck/build/syscheck.elf ::syscheck.elf
# Memory no program owns and the kernel never uses (below 6 MiB, outside its image and stacks), at 0x300000: QEMU's
# loader device puts known bytes there at reset. A program can't read
# it (a page fault), so its physical bytes are read through the monitor at the two "# ready syscheck" markers
# of "get", before and after syscall 8 is given that address. The monitor round trip of screen_snapshot is
# done once the bytes are in the log.
outside_bytes() {
    local lines
    lines=$(wc -l < "$Q_OUT/monitor.log")
    qemu_cmd 'xp /16xb 0x300000'
    screen_snapshot
    { tail -n +"$((lines + 1))" "$Q_OUT/monitor.log" | tr -d '\r' | grep -aE '^0*30000[08]: ' | cut -d: -f2- || true; } > "$1"
    [ "$(wc -w < "$1")" = 16 ] || echo "missing" >> "$1"
}
read_outside() {
    # wait_ready counts every "# ready syscheck" line of the boot, so this holds only while "get" is the one
    # mode that writes it and runs once per boot (the loader pattern check on "before" catches a slip).
    wait_ready syscheck 1 "${RUN_TIMEOUT:-60}" || return 1
    outside_bytes "$OUT/outside-before.txt"
    qemu_cmd 'sendkey a'
    wait_ready syscheck 2 "${RUN_TIMEOUT:-60}" || return 1
    outside_bytes "$OUT/outside-after.txt"
    qemu_cmd 'sendkey a'
}

QEMU_FLAGS="${QEMU_FLAGS:-} -device loader,addr=0x300000,data=0x8877665544332211,data-len=8"
syscheck_boot
for mode in ${PROGRAM_CASES:-get freeget}; do
    if [ "$mode" = get ]; then
        rm -f "$OUT"/outside-*.txt
        SYSCHECK_DURING=read_outside syscheck_run "$mode" "$mode" || true
        check "get: the bytes at 0x300000 were read before" "$OUT/outside-before.txt" missing absent
        check "get: the bytes at 0x300000 were read after" "$OUT/outside-after.txt" missing absent
        check "get: the bytes at 0x300000 are the loader's" "$OUT/outside-before.txt" '0x11 0x22 0x33 0x44 0x55 0x66 0x77 0x88'
        check_that "get: syscall 8 left the bytes at 0x300000 as they were" cmp -s "$OUT/outside-before.txt" "$OUT/outside-after.txt"
    else
        syscheck_run "$mode" "$mode" || true
    fi
    check_that "$mode: status 0" test "${Q_STATUS:-}" = 0
done
syscheck_finish
check_image_unchanged
finish program-arguments
