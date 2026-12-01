#!/usr/bin/env bash
#
# Headless smoke test for RorthOX.
#
# Boots bin/os.bin in QEMU without a display, waits for the shell's ready marker on the debug log
# (port 0xE9), runs blank.elf with two arguments through the shell and checks how it ended:
# no kernel panic, exit status 0, and the shell starts the next program (blank.elf again, status 0).
# The QEMU helpers and the log protocol are in scripts/qemu-lib.sh (README "Testing").
#
# Usage:  ./scripts/smoke.sh            (or: make smoke)
# Env:    IMAGE=bin/os.bin   OUT=build/smoke ($RORTHOX_TEST_ROOT/smoke when that is set)
#         QEMU=qemu-system-i386   QEMU_FLAGS="extra flags"
#         BOOT_TIMEOUT=60 (seconds to wait for the shell)   RUN_TIMEOUT=30 (for each program)
#
# Results land in $OUT: debugcon.log, screen.txt (80x25 text), screen.ppm, monitor.log.

set -euo pipefail
cd "$(dirname "$0")/.."

IMAGE="${IMAGE:-bin/os.bin}"
OUT="${OUT:-${RORTHOX_TEST_ROOT:-build}/smoke}"
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-30}"
QEMU_TIMEOUT=$((BOOT_TIMEOUT + 2 * RUN_TIMEOUT + 30))
. ./scripts/qemu-lib.sh

echo "smoke: boot $IMAGE"
[ -f "$IMAGE" ] || { echo "$IMAGE not found, run 'make all' first" >&2; exit 2; }
# Boot a copy: QEMU locks the disk it writes, and another test may have $IMAGE open.
mkdir -p "$OUT"
cp "$IMAGE" "$OUT/disk.bin"
qemu_start "$OUT/disk.bin" "$OUT"
# If a wait times out, carry on: the checks below report what is missing.
first= second=
if wait_shell "$BOOT_TIMEOUT"; then
    run_program "blank.elf one two" "$RUN_TIMEOUT" || true
    first="${Q_STATUS:-}"
    if wait_shell "$RUN_TIMEOUT"; then
        run_program "blank.elf" "$RUN_TIMEOUT" || true
        second="${Q_STATUS:-}"
    fi
fi
qemu_stop || true

echo "smoke: checks"
check "no kernel panic (debug log)"             "$Q_LOG" "$Q_PANIC" absent
check_that "blank.elf ran and exited with status 0" test "$first" = 0
check_that "the shell starts the next program (status 0)" test "$second" = 0
finish smoke
