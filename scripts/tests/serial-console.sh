#!/usr/bin/env bash
#
# The serial console (COM1) carries what the debug port carries. Boots a copy of bin/os.bin with
# programs/taptest added, with the serial port written to a file next to the debug log, and runs
# taptest.elf: the test protocol lines (notes, results, plans) must be the same on both, in the
# same order, and the serial lines end in CR LF. A second boot has no serial port at all
# (-serial none: the port reads as 0xFF): the kernel must not wait for a UART that isn't there.
#
# Env: BOOT_TIMEOUT=60 (seconds to wait for the shell)   RUN_TIMEOUT=30 (for one program)

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-30}"
. ./scripts/qemu-lib.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/serial-console
PROGRAM=programs/taptest/build/taptest.elf
[ -f "$PROGRAM" ] || { echo "serial-console: $PROGRAM not found, run 'make all' first" >&2; exit 1; }
rm -rf "$OUT"
mkdir -p "$OUT"
cp bin/os.bin "$OUT/disk.bin"
mcopy -i "$OUT/disk.bin" "$PROGRAM" ::

echo "serial-console: taptest.elf with COM1 in a file"
Q_SERIAL="file:$OUT/serial.log"
qemu_start "$OUT/disk.bin" "$OUT"
if wait_shell "$BOOT_TIMEOUT"; then
    run_program "taptest.elf pass" "$RUN_TIMEOUT" || true
    tap_check "pass: results and plan agree (debug port)"
    check_that "pass: status 0" test "${Q_STATUS:-}" = 0
fi
qemu_stop || true
protocol_lines "$OUT/debugcon.log" > "$OUT/debugcon.protocol"
protocol_lines "$OUT/serial.log" > "$OUT/serial.protocol"
check "the shell's ready marker is on serial" "$OUT/serial.protocol" "# ready shell" line
check "the program's end is on serial" "$OUT/serial.protocol" "# end 0:/taptest.elf" line
check_that "serial and the debug port carry the same protocol lines, in the same order" \
    cmp -s "$OUT/debugcon.protocol" "$OUT/serial.protocol"
check_that "every serial line ends in CR LF" test -s "$OUT/serial.log" -a \
    "$(LC_ALL=C grep -acv $'\r$' "$OUT/serial.log" || true)" = 0
check "no kernel panic (debug log)" "$OUT/debugcon.log" "$Q_PANIC" absent
klog_lines "$OUT/debugcon.log" > "$OUT/debugcon.klog"
check_that "the kernel's boot line (info level, subsystem kernel) is on the debug port" grep -qE '^I \[[0-9]+\] kernel: ' "$OUT/debugcon.klog"

echo "serial-console: no serial port (the default path: a missing UART must not hang the boot)"
Q_SERIAL=none
qemu_start "$OUT/disk.bin" "$OUT/none"
if wait_shell "$BOOT_TIMEOUT"; then
    run_program "taptest.elf pass" "$RUN_TIMEOUT" || true
    tap_check "no serial port: the shell starts and a program runs"
    check_that "no serial port: status 0" test "${Q_STATUS:-}" = 0
else
    check_failed "no serial port: the shell never became ready"
fi
qemu_stop || true
tap_end serial-console
