#!/usr/bin/env bash
#
# Syscall 28, klog_read: a program reads the kernel log with a cursor it keeps. Boots a copy of
# bin/os.bin with programs/klogtest added and runs klogtest.elf, whose TAP lines on the debug
# log are the result: whole lines from cursor 0 up to the end (0 returned), refusals of buffers,
# cursors (-EFAULT) and lengths (-EINVARG), nothing written, a tiny buffer, cursors a program made up
# (past the end, 0xFFFFFFFF, mid-line) and the ring after it wrapped, when the log is full of
# a program's refused loads. The shell also runs dmesg.elf before and after: each run must end
# with status 0 (it reads to the end of the log), and the shell still starts a program.
#
# Env: BOOT_TIMEOUT=60 (seconds to wait for the shell)   RUN_TIMEOUT=60 (for each program)

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-60}"
QEMU_TIMEOUT="${QEMU_TIMEOUT:-180}"
. ./scripts/qemu-lib.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/klog-read
PROGRAM=programs/klogtest/build/klogtest.elf
mkdir -p "$OUT"
[ -f "$PROGRAM" ] || { echo "klog-read: $PROGRAM not found, run 'make all' first" >&2; exit 1; }

cp bin/os.bin "$OUT/disk.bin"
mcopy -i "$OUT/disk.bin" "$PROGRAM" ::

echo "klog-read: run dmesg.elf, klogtest.elf, dmesg.elf again"
qemu_start "$OUT/disk.bin" "$OUT"
if wait_shell "$BOOT_TIMEOUT"; then
    run_program "dmesg.elf" "$RUN_TIMEOUT" || true
    check_that "dmesg reads the log to its end and exits with status 0" test "${Q_STATUS:-}" = 0

    run_program "klogtest.elf" "$RUN_TIMEOUT" || true
    tap_check "klogtest: every klog_read check passed, plan complete"
    check_that "klogtest exited with status 0" test "${Q_STATUS:-}" = 0

    run_program "dmesg.elf" "$RUN_TIMEOUT" || true
    check_that "dmesg after the ring wrapped still exits with status 0" test "${Q_STATUS:-}" = 0
    run_program "blank.elf" "$RUN_TIMEOUT" || true
    check_that "the shell still starts a program afterwards" test "${Q_STATUS:-}" = 0
fi
qemu_stop || true

check "no kernel panic (debug log)" "$Q_LOG" "$Q_PANIC" absent
finish klog-read
