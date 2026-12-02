#!/usr/bin/env bash
# Full-range, caller-owned, writable syscall-8 output; no partial stores on refusal.
set -euo pipefail
cd "$(dirname "$0")/../.."
. scripts/qemu-lib.sh
. scripts/tests/lib/syscheck.sh
OUT=${RORTHOX_TEST_ROOT:-build/tests}/program-arguments
mkdir -p "$OUT"
host_failed=0
for oracle in program-arguments user-paging; do
    rm -f "$OUT/$oracle" "$OUT/$oracle-build.log" "$OUT/$oracle.log"
    if [ "$oracle" = user-paging ]; then
        sources='kernel/memory/paging/paging.c'
    else
        sources='scripts/tests/host/process-host.c kernel/isr80h/process.c kernel/task/process.c kernel/task/task.c kernel/loader/formats/elfloader.c kernel/string/string.c kernel/memory/memory.c'
    fi
    if "${HOST_CC:-cc}" -std=gnu99 -g -O0 -fno-builtin -no-pie -fno-pie -rdynamic -w \
        -I kernel -I build/config -I scripts/tests/host "scripts/tests/host/$oracle.c" \
        scripts/tests/host/kalloc.c $sources -o "$OUT/$oracle" > "$OUT/$oracle-build.log" 2>&1; then
        "$OUT/$oracle" programs/blank/build/blank.elf > "$OUT/$oracle.log" 2>&1 || host_failed=1
        cat "$OUT/$oracle.log"
    else
        cat "$OUT/$oracle-build.log"
        host_failed=1
    fi
done
[ "${HOST_ONLY:-0}" = 0 ] || exit "$host_failed"
base_sum=$(sha256sum bin/os.bin)
IMAGE="$OUT/os.bin"
cp bin/os.bin "$IMAGE"
mcopy -o -i "$IMAGE" programs/syscheck/build/syscheck.elf ::syscheck.elf
# Memory no program owns, at 0x800000: QEMU's loader device puts known bytes there at reset. A program can't read
# it (a page fault), so its physical bytes are read through the monitor at the two "# ready syscheck" markers
# of "get", before and after syscall 8 is given that address. The monitor round trip of screen_snapshot is
# done once the bytes are in the log.
outside_bytes() {
    local lines
    lines=$(wc -l < "$Q_OUT/monitor.log")
    qemu_cmd 'xp /16xb 0x800000'
    screen_snapshot
    { tail -n +"$((lines + 1))" "$Q_OUT/monitor.log" | tr -d '\r' | grep -aE '^0*80000[08]: ' | cut -d: -f2- || true; } > "$1"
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

QEMU_FLAGS="${QEMU_FLAGS:-} -device loader,addr=0x800000,data=0x8877665544332211,data-len=8"
syscheck_boot
for mode in ${PROGRAM_CASES:-get badsp freeget freesp}; do
    if [ "$mode" = get ]; then
        rm -f "$OUT"/outside-*.txt
        SYSCHECK_DURING=read_outside syscheck_run "$mode" "$mode" || true
        check "get: the bytes at 0x800000 were read before" "$OUT/outside-before.txt" missing absent
        check "get: the bytes at 0x800000 were read after" "$OUT/outside-after.txt" missing absent
        check "get: the bytes at 0x800000 are the loader's" "$OUT/outside-before.txt" '0x11 0x22 0x33 0x44 0x55 0x66 0x77 0x88'
        check_that "get: syscall 8 left the bytes at 0x800000 as they were" cmp -s "$OUT/outside-before.txt" "$OUT/outside-after.txt"
    else
        syscheck_run "$mode" "$mode" || true
    fi
    check_that "$mode: status 0" test "${Q_STATUS:-}" = 0
done
syscheck_finish
[ "$base_sum" = "$(sha256sum bin/os.bin)" ] || { echo 'FAIL shipped image changed'; failures=$((failures+1)); }
failures=$((failures+host_failed))
finish program-arguments
