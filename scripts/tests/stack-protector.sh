#!/usr/bin/env bash
#
# The kernel's stack protector: a function with a local array gets a canary between the array and the
# saved registers, and a canary that no longer matches __stack_chk_guard ends in __stack_chk_fail, which
# panics (kernel/arch/i686/stack_protector.c). The kernel's own protected function cannot be made to
# overflow from outside, so the test syscall 31 (debug_fault, kind 1) overwrites the canary of one
# on purpose: debug_fault_stack_smash in kernel/isr80h/debug.c, which exists in the test and debug
# profiles only.
#
# programs/ssptest goes into a copy of bin/os.bin and reports on the debug log: "# ready ssptest", then
# "ok 1" to "ok 3" for the kinds 2, 0x101 and -1, which the call refuses (-EINVARG: only kind 1 is
# valid), then the call for kind 1. It never returns: the kernel panics. The test checks that the
# program got its three results, that the debug log has exactly one panic line, that the backtrace
# names __stack_chk_fail (the compiler's name for a failed check, so the panic came from the
# protector) and debug_fault_stack_smash (by scripts/symbolize.sh and by the symbol table), and that the CPU
# stopped (HLT) with interrupts off (the QEMU monitor: hardware state with no other interface).
#
# Env: BOOT_TIMEOUT=120 (seconds to wait for the shell and for the panic)

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-120}"
. ./scripts/qemu-lib.sh
. ./scripts/tests/lib/halt-state.sh
. ./scripts/tests/lib/backtrace.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/stack-protector
PROGRAM=programs/ssptest/build/ssptest.elf
for f in bin/os.bin build/kernel.elf "$PROGRAM"; do
    [ -f "$f" ] || { echo "stack-protector: $f not found, run 'make all' first" >&2; exit 1; }
done
rm -rf "$OUT"
mkdir -p "$OUT"
cp bin/os.bin "$OUT/disk.bin"
mcopy -i "$OUT/disk.bin" "$PROGRAM" ::ssptest.elf

echo "stack-protector: boot, run ssptest.elf"
qemu_start "$OUT/disk.bin" "$OUT"
wait_shell "$BOOT_TIMEOUT" || true
start_program "ssptest.elf"
wait_log "\[PANIC\]|$Q_END_ERE" "$BOOT_TIMEOUT" || true
wait_halted "$OUT/halt.txt"
qemu_stop || true

run_log
{
    echo "ready=$(log_count '^# ready ssptest$')"
    for n in 1 2 3; do echo "ok $n=$(log_count "^ok $n( |\$)")"; done
    echo "panics=$(log_count '\[PANIC\]')"
    echo "not ok=$(tr -d '\r' < "$Q_RUN_LOG" | grep -ac '^not ok')"
    echo "ended=$(log_count "$Q_END_ERE")"
    # the report shows the timer's interrupts (the shell and ssptest ran on ticks): an item 0:<count> above 0
    echo "timer counted=$(log_count '^irqs:.* 0:[1-9][0-9]*( |$)')"
    # the report's task line names the program, its pid and its parent's (the shell's), both 1 or more, and its console (1)
    echo "task line=$(log_count '^task: pid=[1-9][0-9]* parent=[1-9][0-9]* console=1 .*ssptest\.elf$')"
} > "$OUT/state.txt"

# The backtrace, named by symbolize.sh, and by nm (which shares no code with it) from the frames' addresses.
# A return address after a call that ends its function (__stack_chk_fail never returns) is one byte
# past the caller, so the lookup uses address - 1. Both functions must be in the backtrace.
frame_named() {
    local name="$1" n addr
    for ((n = 0; n < 8; n++)); do
        addr=$(frame_address "$OUT/debugcon.log" "$n")
        [ -n "$addr" ] || break
        if [ "$(frame_function "$OUT/frames.txt" "$n")" = "$name" ] \
            && [ "$(function_at build/kernel.elf $((addr - 1)))" = "$name" ]; then
            echo 1
            return
        fi
    done
    echo 0
}
fail_frame=0
smash_frame=0
if symbolized "$OUT/debugcon.log" "$OUT/frames.txt"; then
    fail_frame=$(frame_named __stack_chk_fail)
    smash_frame=$(frame_named debug_fault_stack_smash)
fi
echo "fail frame=$fail_frame" >> "$OUT/state.txt"
echo "smash frame=$smash_frame" >> "$OUT/state.txt"

check "ssptest started"                         "$OUT/state.txt" "ready=1" line
check "kind 2 is refused (result 1)"            "$OUT/state.txt" "ok 1=1" line
check "kind 0x101 is refused (result 2)"        "$OUT/state.txt" "ok 2=1" line
check "kind -1 is refused (result 3)"           "$OUT/state.txt" "ok 3=1" line
check "no failed result"                        "$OUT/state.txt" "not ok=0" line
check "kind 1 panicked the kernel: one panic"   "$OUT/state.txt" "panics=1" line
check "the report counts the timer's interrupts"  "$OUT/state.txt" "timer counted=1" line
check "the task line names ssptest, its pid, its parent and its console" "$OUT/state.txt" "task line=1" line
check "backtrace names __stack_chk_fail"        "$OUT/state.txt" "fail frame=1" line
check "the program never came back from kind 1" "$OUT/state.txt" "ended=0" line
check "backtrace names debug_fault_stack_smash" "$OUT/state.txt" "smash frame=1" line
check "CPU halted"                              "$OUT/halt.txt"  "halted" line
check "interrupts off"                          "$OUT/halt.txt"  "interrupts off" line
finish stack-protector
