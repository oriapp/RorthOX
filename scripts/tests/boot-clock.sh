#!/usr/bin/env bash
#
# The boot clock shows the CMOS time as HH:MM:SS with leading zeros, on both boot paths.
#
# QEMU's clock starts at 01:02:00 (-rtc base=...,clock=vm: the CMOS clock runs with the guest, from
# that time), so the kernel must print one row that is the time 01:02:SS: the hour and minute
# exactly, with their leading zeros, and the seconds as two digits (the seconds the boot took).
# The row is read once the shell is ready ("# ready shell" on the debug log), so the boot's speed
# doesn't matter as long as it takes under a minute. The clock row is the feature, so it is the
# one fact read from the screen: a row that ends in the time and has no digit before it (the
# build date row has digits before it and text after).
#   disk  the default boot from bin/os.bin
#   grub  the real GRUB ISO with the disk's boot sector replaced by "jmp $" (as in grub-boot.sh), so
#         only GRUB can start the kernel; the shell still comes from the disk
#
# The grub case needs the ISO tools: without them it is skipped, or fails with RORTHOX_REQUIRE_ISO=1.
# It boots the ISO that make test (or make iso) built; the test never builds it.
# Env: BOOT_TIMEOUT=60  BOOT_CLOCK_CASES="disk grub"

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
CASES="${BOOT_CLOCK_CASES:-disk grub}"
RTC_BASE="2026-11-15T01:02:00"
CLOCK_ROW='[^0-9]*01:02:[0-5][0-9]'
. ./scripts/qemu-lib.sh
. ./scripts/tests/lib/iso-check.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/boot-clock
rm -rf "$OUT"
mkdir -p "$OUT"
fail() {
    echo "FAIL boot-clock: $*" >&2
    exit 1
}

# run_case <case> <image> [qemu flags]
run_case() {
    local c="$1" image="$2" ready=0
    local D="$OUT/$c"
    echo "boot-clock: $c"
    QEMU_FLAGS="-rtc base=$RTC_BASE,clock=vm ${3:-}" qemu_start "$image" "$D"
    # The clock row is printed before the shell starts, and nothing prints after the shell's prompt.
    wait_shell "$BOOT_TIMEOUT" || ready=1
    qemu_stop || true
    # The rows that look like the clock row (no digit before the time), as the screen showed them.
    grep -E "^$CLOCK_ROW\$" "$D/screen.txt" > "$D/clock.txt" || true
    echo "clock rows=$(wc -l < "$D/clock.txt")" > "$D/count.txt"
    check_that "$c: the shell became ready"             test "$ready" = 0
    check "$c: one row is the time 01:02:SS"          "$D/count.txt" "clock rows=1" line
    check "$c: no panic in debugcon"                  "$D/debugcon.log" "$Q_PANIC" absent
}

for c in $CASES; do
    case "$c" in
        disk)
            cp bin/os.bin "$OUT/disk.bin"
            run_case disk "$OUT/disk.bin"
            ;;
        grub)
            if iso_check "$OUT" "boot-clock grub"; then
                :
            else
                status=$?
                [ "$status" -eq 77 ] && continue
                fail "no up-to-date GRUB ISO (see above)"
            fi
            # "jmp $" in place of the boot sector's first bytes: only GRUB can start the kernel.
            python3 -B - "$OUT/trap.img" << 'PY' || fail "could not write the trap disk image"
import pathlib
import sys
original = pathlib.Path("bin/os.bin").read_bytes()
pathlib.Path(sys.argv[1]).write_bytes(b"\xeb\xfe" + original[2:])
PY
            run_case grub "$OUT/trap.img" "-boot d -cdrom bin/rorthox.iso"
            ;;
        *) fail "unknown case $c" ;;
    esac
done
finish boot-clock
