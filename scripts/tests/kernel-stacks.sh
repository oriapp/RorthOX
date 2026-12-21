#!/usr/bin/env bash
#
# Every task enters the kernel on a stack of its own (TSS esp0 is set at each switch), and a guard at the
# bottom of each stack slot catches an overflow.
#
# A copy of bin/os.bin gets programs/stktest as shell.elf and stktest.elf: the first process (console 1's
# shell) starts the second, which starts the third, and all three sleep(50) in a loop (so each enters the
# kernel from ring 3 again and again and sleeps most of the time); the copies on the other consoles only
# wait for a key. With QEMU's gdbstub on a Unix socket,
# scripts/tests/lib/kernel_stacks.py breaks at every syscall entry once "# ready stktest" is on the debug
# log, and checks, from the TSS and the CPU frame the entry left (hardware state, no other interface):
#   - esp0 is one distinct stack top per task: the first process keeps the old top, the others lie their
#     slot number of whole slots lower, all in the TSS stack region;
#   - each entry's frame sits right below that task's own top and the kernel stack pointer is in its
#     own slot;
#   - when another task enters, the frame at the first process's top is the one the kernel saved for
#     the first process at its own last entry (a syscall, or a tick that preempted it in ring 3); a
#     shared stack would hold the other task's frame;
#   - the lowest words of every slot are guard words;
#   - the last process reads its file again and again on a throttled drive, so it is often blocked in the
#     disk wait: while it is, the stack pointer saved for it lies inside its own slot.
# Then, while the second process's task sleeps, the debugger overwrites its guard: its next switch
# must panic before the task runs again, and the panic report (the one fact checked on the debug log)
# names a stack overflow.
# bin/os.bin itself must not change.
#
# Needs python3. Env: BOOT_TIMEOUT=60   STEP_TIMEOUT=60

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
STEP_TIMEOUT="${STEP_TIMEOUT:-60}"
. ./scripts/qemu-lib.sh
. ./scripts/tests/lib/kernel-symbols.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/kernel-stacks
PROGRAM=programs/stktest/build/stktest.elf
mkdir -p "$OUT"
rm -f "$OUT"/*.txt "$OUT"/*.bin "$OUT"/*.log
command -v python3 > /dev/null || { echo "kernel-stacks: python3 not found" >&2; exit 1; }
[ -f bin/os.bin ] && [ -f "$PROGRAM" ] && [ -f build/kernelfull.o ] || { echo "kernel-stacks: run 'make all' first" >&2; exit 1; }

echo "kernel-stacks: kernel symbols"
kernel_symbols_or_stop "$OUT" kernel-stacks || exit 1

hash_before=$(sha256sum bin/os.bin | cut -d' ' -f1)
cp bin/os.bin "$OUT/stacks.bin"
mattrib -i "$OUT/stacks.bin" -r ::shell.elf
mcopy -o -i "$OUT/stacks.bin" "$PROGRAM" ::shell.elf
mcopy -i "$OUT/stacks.bin" "$PROGRAM" ::stktest.elf

GDB_DIR=
cleanup() { [ -z "$GDB_DIR" ] || rm -rf "$GDB_DIR"; }
Q_CLEANUP=cleanup
trap qemu_exit EXIT
GDB_DIR=$(mktemp -d --tmpdir rorthox-gdb.XXXXXX)
SOCK="$GDB_DIR/gdb"

echo "kernel-stacks: boot (stktest.elf as shell.elf)"
debugger_status="not run"
R="$OUT/results.txt"
: > "$R"
Q_DRIVE_OPTS="throttling.bps-read=262144"
QEMU_FLAGS="-gdb unix:$SOCK,server=on,wait=off" qemu_start "$OUT/stacks.bin" "$OUT"
unset Q_DRIVE_OPTS
if wait_log '^# ready stktest$' "$BOOT_TIMEOUT"; then
    if timeout 300 python3 -B scripts/tests/lib/kernel_stacks.py "$SOCK" build/kernel.map "$R" \
        task_process="$TASK_PROCESS_OFFSET" process_id="$PROCESS_ID_OFFSET" task_state="$TASK_STATE_OFFSET" task_kernel_esp="$TASK_KERNEL_ESP_OFFSET" \
        task_registers="$TASK_REGISTERS_OFFSET" wait_queue_head="$WAIT_QUEUE_HEAD_OFFSET" \
        > "$OUT/debugger.log" 2>&1; then debugger_status=0; else debugger_status=$?; fi
    sed 's/^/  /' "$OUT/debugger.log"
    # With the guard broken the sleeping task's next switch panics.
    for ((i = 0; i < STEP_TIMEOUT * 5; i++)); do
        grep -q "^PASS guard_broken" "$R" || break
        grep -aqF "$Q_PANIC" "$Q_LOG" && break
        sleep 0.2
    done
fi
qemu_stop || true
echo "exit=$debugger_status" > "$OUT/debugger-status.txt"
grep -aF "$Q_PANIC" "$Q_LOG" > "$OUT/panic-lines.txt" || true
echo "panics=$(wc -l < "$OUT/panic-lines.txt")" > "$OUT/panic-count.txt"
[ "$hash_before" = "$(sha256sum bin/os.bin | cut -d' ' -f1)" ] && echo "unchanged" > "$OUT/image.txt" ||
    echo "changed" > "$OUT/image.txt"

check "kernel symbols and struct offsets found"            "$OUT/symbols.txt" "found" line
check "debugger session finished without errors"           "$OUT/debugger-status.txt" "exit=0" line
check "every task was seen entering the kernel"            "$R" "PASS all_tasks_seen" line
check "each task has exactly one esp0"                     "$R" "PASS one_top_each" line
check "the first process keeps the old stack top"          "$R" "PASS first_top_unchanged" line
check "the next tops lie a whole slot apart"               "$R" "PASS slots_apart" line
check "the slots lie inside the TSS stack region"          "$R" "PASS slots_in_region" line
check "each entry's CPU frame is right below its own top"  "$R" "PASS entry_frame_below_top" line
check "the kernel stack pointer is in the task's own slot" "$R" "PASS kernel_esp_in_own_slot" line
check "the three tasks enter with different frames"        "$R" "PASS frames_differ" line
check "other tasks' entries leave the first one's frame"   "$R" "PASS first_frame_kept" line
check "the bottom of every slot holds guard words"         "$R" "PASS guard_words" line
check "a task blocked on the disk has its saved esp in its own slot" "$R" "PASS blocked_esp_in_own_slot" line
check "the guard of a sleeping task was overwritten"       "$R" "PASS guard_broken" line
check "the panic comes before that task runs again"        "$R" "PASS panic_before_it_runs" line
check "the broken guard ends in exactly one kernel panic"  "$OUT/panic-count.txt" "panics=1" line
check_that "the panic names a stack overflow" grep -aqi 'stack overflow' "$OUT/panic-lines.txt"
check "bin/os.bin not changed by the test"                 "$OUT/image.txt" "unchanged" line
finish kernel-stacks
