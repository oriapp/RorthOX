#!/usr/bin/env bash
#
# Taking a task out of the task list must keep the list linked both ways, so the tasks left
# keep running and new ones can still be added.
#
# 1. Host check (scripts/tests/host/task-list.c): builds kernel/task/task.c with the host C
#    compiler against stubbed paging and heap code and frees tasks in every order from lists
#    of 1 to 4 tasks, checking head, tail, every next/prev pair and the current task after each
#    step. It also checks the first two task ids and their scheduling fields, and the sleeping
#    tasks of syscall 12: runnable-only selection, wake at the deadline (also across the 2^32
#    wrap), the idle halt when every task sleeps, and freeing sleeping tasks.
# 2. QEMU: copy bin/os.bin, add programs/tasktest to the copy only, and boot it. The shell starts
#    tasktest.elf (the parent), which starts "tasktest.elf child" and exits while the child still
#    waits for a key, so the parent leaves the middle of the task list (shell, parent, child). When
#    the parent's "# end" and the child's "# ready child" are on the debug log, the child has
#    reported nothing yet; a key then reaches the child (it owns the keyboard, not the shell), which
#    reports its result and exits. The shell must then still start blank.elf twice, each run gone
#    before the next, and be the same shell (one "# ready shell" per command). The list itself
#    (links, head, tail, ids) is checked by the host part and by process-exit.
# bin/os.bin itself must not change.
#
# Env: HOST_CC=cc   BOOT_TIMEOUT=60 (seconds to wait for the shell)
#      STEP_TIMEOUT=20 (for each step after that)

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
STEP_TIMEOUT="${STEP_TIMEOUT:-20}"
HOST_CC="${HOST_CC:-cc}"
. ./scripts/qemu-lib.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/task-list
PROGRAM=programs/tasktest/build/tasktest.elf
mkdir -p "$OUT"

echo "task-list: host check of kernel/task/task.c"
# Remove the last run's results, so the checks below only see this run.
rm -f "$OUT/host-check" "$OUT/host-build.log" "$OUT/host-check.log" "$OUT/host-status.txt"
host_status="not built"
if "$HOST_CC" -std=gnu99 -g -O0 -fno-builtin -no-pie -fno-pie -w -fsanitize=undefined -fno-sanitize-recover=all \
    -I kernel -I kernel/arch/i686 -I kernel/arch/i686/task -I kernel/arch/x86 -I kernel/arch/i686/include -I include -I build/config -I scripts/tests/host \
    scripts/tests/host/task-list.c scripts/tests/host/kalloc.c kernel/task/task.c kernel/memory/memory.c \
    -o "$OUT/host-check" > "$OUT/host-build.log" 2>&1; then
    if "$OUT/host-check" > "$OUT/host-check.log" 2>&1; then host_status=0; else host_status=$?; fi
    sed 's/^/  /' "$OUT/host-check.log"
else
    echo "  host build failed, see $OUT/host-build.log"
    sed 's/^/  /' "$OUT/host-build.log" | head -n 10 || true
fi
echo "exit=$host_status" > "$OUT/host-status.txt"
check "host check built and exited with status 0" "$OUT/host-status.txt" "exit=0" line
check "host check: every task list case passed" "$OUT/host-check.log" "task-list host check: 0 of"
check "host check: every sleeping-task case passed" "$OUT/host-check.log" "task-list host check: sleep: 0 of 118 cases failed" line
check "no undefined behaviour" "$OUT/host-check.log" "runtime error" absent

[ -f "$PROGRAM" ] || { echo "task-list: $PROGRAM not found, run 'make all' first" >&2; exit 1; }

image_hash() { sha256sum bin/os.bin | cut -d' ' -f1; }
hash_before=$(image_hash)
cp bin/os.bin "$OUT/task-list.bin"
mcopy -i "$OUT/task-list.bin" "$PROGRAM" ::

echo "task-list: boot"
qemu_start "$OUT/task-list.bin" "$OUT"
parent_status= child_status= blank_status=
if wait_shell "$BOOT_TIMEOUT"; then
    start_program "tasktest.elf"
    # The parent ends while the child still waits for its key.
    if end_program "$STEP_TIMEOUT" && wait_log '^# ready child$' "$STEP_TIMEOUT"; then
        parent_status=$Q_STATUS
        run_log
        echo "ends=$(grep -c '^# end ' "$Q_RUN_LOG" || true) results=$(grep -c '^ok ' "$Q_RUN_LOG" || true)" > "$OUT/parent-gone.txt"
        qemu_cmd "sendkey g"
        end_program "$STEP_TIMEOUT" 2 && child_status=$Q_STATUS
        cp "$Q_RUN_LOG" "$OUT/tasktest.log"
        # The shell got the keyboard back and still starts programs, one after the other.
        run_program "blank.elf first" "$STEP_TIMEOUT" && blank_status=$Q_STATUS
        run_program "blank.elf second" "$STEP_TIMEOUT" && blank_status="$blank_status $Q_STATUS"
        wait_shell "$STEP_TIMEOUT" || true
    fi
fi
shells=$(log_count '^# ready shell$')
qemu_stop || true
hash_after=$(image_hash)
[ "$hash_before" = "$hash_after" ] && echo "unchanged" > "$OUT/image.txt" || echo "changed" > "$OUT/image.txt"

check "no kernel panic (debug log)" "$Q_LOG" "$Q_PANIC" absent
# One "# ready shell" for the boot and one per command typed: a shell the fault or exit started again would add one.
check_that "the parent ended (status 0) while the child waited: one end, no result yet" \
    grep -qx "ends=1 results=0" "$OUT/parent-gone.txt"
check_that "the parent exited with status 0" test "$parent_status" = 0
check_that "the child, which owned the keyboard, got its key and finished with status 0" test "$child_status" = 0
tap_check "the child's results" "$OUT/tasktest.log"
check_that "the shell started blank.elf twice afterwards (status 0 each)" test "$blank_status" = "0 0"
check_that "no second shell (one ready line for the boot and each of three commands)" test "$shells" = 4
check "bin/os.bin not changed by the test" "$OUT/image.txt" "unchanged" line
finish task-list
