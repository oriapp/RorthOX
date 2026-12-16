#!/usr/bin/env bash
#
# The test protocol (README "Testing"): what a test program, the shell and the kernel write to the debug
# log, and the harness that reads it. Boots a copy of bin/os.bin with programs/taptest added and runs
# taptest.elf in modes: two passed checks (plan complete, status 0), a failed check (status 1, the harness
# says so), main returning 3 (the kernel logs status 3 once, before "# end"), arguments, bad pointers to
# syscalls 26 and 27 (every one refused, nothing written), a ring-3
# page fault (exactly one "# fault", then one "# end", and the shell still starts programs), and a child started
# through syscall 6 with control bytes in its path (its "# end" line stays one printable line). Two more boots
# end QEMU through the exit device: the guest's status 0 and 1 must come back as the QEMU status.
#
# Env: BOOT_TIMEOUT=60 (seconds to wait for the shell)   RUN_TIMEOUT=30 (for one program)

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-30}"
QEMU_TIMEOUT="${QEMU_TIMEOUT:-180}"
. ./scripts/qemu-lib.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/test-protocol
PROGRAM=programs/taptest/build/taptest.elf
[ -f "$PROGRAM" ] || { echo "test-protocol: $PROGRAM not found, run 'make all' first" >&2; exit 1; }
mkdir -p "$OUT"
cp bin/os.bin "$OUT/disk.bin"
mcopy -i "$OUT/disk.bin" "$PROGRAM" ::

# lines <file> <ere>: the lines of <file> that match.
lines() { grep -aE -- "$2" "$1" || true; }

echo "test-protocol: run taptest.elf in modes"
qemu_start "$OUT/disk.bin" "$OUT"
if wait_shell "$BOOT_TIMEOUT"; then
    run_program "taptest.elf pass" "$RUN_TIMEOUT" || true
    tap_check "pass: results and plan agree"
    check_that "pass: status 0" test "${Q_STATUS:-}" = 0

    run_program "taptest.elf fail" "$RUN_TIMEOUT" || true
    tap_verdict "$Q_RUN_LOG" > /dev/null && verdict=0 || verdict=$?
    check_that "fail: the harness reports the failed check" test "$verdict" = 1
    check_that "fail: one not ok, with its reason" test "$(lines "$Q_RUN_LOG" '^not ok [0-9]+ .* # .')" != ""
    check "fail: the plan still counts both checks" "$Q_RUN_LOG" "1..2" line
    check_that "fail: status 1" test "${Q_STATUS:-}" = 1

    run_program "taptest.elf status" "$RUN_TIMEOUT" || true
    tap_check "status: results and plan agree"
    check_that "status: main's return value 3 is the exit status" test "${Q_STATUS:-}" = 3
    check_that "status: one \"# exit\" line for the run, before its \"# end\"" test \
        "$(lines "$Q_RUN_LOG" '^# (exit|end) ' | sed -E 's/ [^ ]*taptest[.]elf$//' | tr '\n' '|')" = "# exit 3|# end|"

    run_program "taptest.elf args a b" "$RUN_TIMEOUT" || true
    check_that "args: every argument, in order" test \
        "$(lines "$Q_RUN_LOG" '^# argv ' | tr '\n' '|')" = "# argv 0 taptest.elf|# argv 1 args|# argv 2 a|# argv 3 b|"
    tap_check "args: results and plan agree"

    run_program "taptest.elf badptr" "$RUN_TIMEOUT" || true
    tap_check "badptr: every bad pointer, line and code refused"
    check_that "badptr: refused lines never reach the log" test "$(log_count leak)" = 0
    check_that "badptr: a 255-character line arrives whole" test "$(log_count '^b{255}$')" = 1
    check_that "badptr: status 0" test "${Q_STATUS:-}" = 0

    run_program "taptest.elf fault" "$RUN_TIMEOUT" || true
    check_that "fault: one \"# fault 14\" line, then one \"# end\" line" test \
        "$(lines "$Q_RUN_LOG" '^# (fault|end) ' | sed -E 's/ [^ ]*taptest[.]elf$//' | tr '\n' '|')" = "# fault 14|# end|"
    check_that "fault: no exit status" test -z "${Q_STATUS:-}"
    run_program "blank.elf" "$RUN_TIMEOUT" || true
    check_that "fault: the shell still starts a program afterwards" test "${Q_STATUS:-}" = 0

    # The child's path holds a newline, 0x01 and ESC after "//": the kernel logs them as '?'.
    run_program "taptest.elf badname" "$RUN_TIMEOUT" || true
    tap_check "badname: results and plan agree"
    wait_log '^# end 0:/blank[.]elf//' "$RUN_TIMEOUT" || true
    check_that "badname: the path stays inside one printable \"# end\" line" test \
        "$(log_count '^# end .*forged')/$(lines "$Q_LOG" forged | LC_ALL=C grep -acE '^# end 0:/blank[.]elf//[[:print:]]*$')" = 1/1
    # The kernel log and the kernel's "# exit" line name the path too: each of those is one printable line.
    check_that "badname: every other line with the path is one printable kernel line" test \
        "$(lines "$Q_LOG" forged | LC_ALL=C grep -acvE '^(# (end|exit 0) 0:/blank[.]elf//[[:print:]]*|[EWID] \[[0-9]+\] [^ :]+: [[:print:]]*)$')" = 0
fi
qemu_stop || true
check_that "the shell wrote its ready marker" test "$(log_count '^# ready shell$')" -ge 1
check "no kernel panic (debug log)" "$Q_LOG" "$Q_PANIC" absent

# The guest ends QEMU with its own result: the status comes back as QEMU's exit status.
for code in 0 1; do
    echo "test-protocol: taptest.elf exit $code ends QEMU"
    qemu_start "$OUT/disk.bin" "$OUT/exit$code"
    if wait_shell "$BOOT_TIMEOUT"; then
        type_line "taptest.elf exit $code"
        qemu_wait_exit "$RUN_TIMEOUT" || true
    fi
    check_that "exit $code: QEMU ends with guest status $code" test "${Q_GUEST_STATUS:-}" = "$code"
    qemu_kill   # a start that failed must not keep the disk locked
done
finish test-protocol
