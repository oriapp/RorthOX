#!/usr/bin/env bash
#
# The CMOS clock through syscall 32 (rorthox_get_time): the date and time the guest shows are the ones
# QEMU's clock gives, on either side of a year change, and a result buffer that isn't the program's
# is refused.
#
# libtest.elf time <earliest> <latest> reports every check as a TAP result on the debug log (programs/libtest):
# the call returns 0 with every field in range, nothing is written around the result, the time is
# between the two arguments (seconds since 1970, UTC), a second call after a 1.1 s sleep is 1 to 10 seconds
# later, and a NULL, kernel, read-only, freed, end-of-stack or end-of-allocation buffer gives -EINVARG and
# writes nothing. Two boots, each with a clock of its own (-rtc base=...,clock=vm: the CMOS clock runs with the
# guest from the base):
#   mid-year   2026-11-15T01:02:00: the range is the base and the next 15 minutes
#   year-end   2026-12-31T23:59:58: the same range; the boot and the program take longer than 2 s, so
#              the answers are on the other side of the new year
# The test passes the range, so the guest's real speed doesn't matter as long as the program ends in
# time. The program must end with status 0 and the kernel must not panic. bin/os.bin itself must not change.
#
# Env: BOOT_TIMEOUT=60 (seconds to wait for the shell)   STEP_TIMEOUT=90 (for the program)

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
STEP_TIMEOUT="${STEP_TIMEOUT:-90}"
. ./scripts/qemu-lib.sh

PROGRAM=programs/libtest/build/libtest.elf
host_begin rtc-syscall "$PROGRAM"

# boot <name> <base time>
boot() {
    local name="$1" base="$2" first latest status=
    first=$(date -u -d "$base" +%s)
    latest=$((first + 900))
    cp bin/os.bin "$OUT/$name.bin"
    mcopy -o -i "$OUT/$name.bin" "$PROGRAM" ::libtest.elf
    echo "rtc-syscall: $name (clock from $base)"
    QEMU_FLAGS="${QEMU_FLAGS:-} -rtc base=$base,clock=vm" qemu_start "$OUT/$name.bin" "$OUT/$name"
    if wait_shell "$BOOT_TIMEOUT"; then
        run_program "libtest.elf time $first $latest" "$STEP_TIMEOUT" || true
        status="${Q_STATUS:-}"
        tap_check "$name: get_time results, as the program reports them" "${Q_RUN_LOG:-/dev/null}"
    else
        check_failed "$name: the shell became ready"
    fi
    qemu_stop || true
    check "$name: no kernel panic (debug log)" "$Q_LOG" "$Q_PANIC" absent
    check_that "$name: the program ended with status 0" test "$status" = 0
}

boot mid-year 2026-11-15T01:02:00
boot year-end 2026-12-31T23:59:58
host_end
