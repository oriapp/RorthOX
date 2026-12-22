#!/usr/bin/env bash
#
# A CPU exception in the first part of the kernel's boot, before the heap exists, must reach the
# kernel's own handler: one "exception:" line and the panic on the debug log, then a halt with
# interrupts off. With the BIOS's real-mode vector table still in IDTR (the IDT was loaded only
# after kheap_init) the #UD went through a garbage gate into #DF and a triple fault, and the machine
# reset without a word.
#
# QEMU waits at reset with the gdbstub (scripts/tests/lib/early_fault.py): the debugger runs the
# kernel to kheap_init, checks that the IDT is loaded by then, writes a ud2 there and lets it run.
# The checks read the debug log, the CPU's halt state, and whether QEMU is still running:
# qemu-lib starts QEMU with -no-reboot, which ends it at a reset: a triple fault shows as QEMU gone.
#
# Needs python3. Env: STEP_TIMEOUT=20

set -euo pipefail
cd "$(dirname "$0")/../.."
STEP_TIMEOUT="${STEP_TIMEOUT:-20}"
. ./scripts/qemu-lib.sh
. ./scripts/tests/lib/halt-state.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/early-fault
rm -rf "$OUT"
mkdir -p "$OUT"
command -v python3 > /dev/null || { echo "early-fault: python3 not found" >&2; exit 1; }
[ -f build/kernel.map ] && [ -f build/config/rorthox-config.h ] || { echo "early-fault: run 'make all' first" >&2; exit 1; }
cp bin/os.bin "$OUT/os.bin"

# x86-64 (no debugger port of this test yet): the fault comes from the test-build boot argument
# fault=, which kernel_main raises right after the memory map, the frame table and the kernel's own page tables
# (arch_test_fault), through QEMU's Multiboot loader. Each boot waits for the panic and reads the halted CPU from the monitor:
#   ud  ud2: the exception line for #UD, the panic line, the reason on the panic screen, a halt
#       with interrupts off and no reset, and backtrace frame #0 named arch_test_fault by both
#       symbolize.sh and nm, and the RBP chain walked down to kernel_start64, where it starts
#       (at -O2 the frameless hook leaves kernel_main out, as an RBP chain does for any leaf).
#   df  pushes until the page under the boot stack, which the final tables leave out: the #PF
#       can't push its frame there either, so the CPU raises #DF. Its gate's IST1 stack takes it:
#       the panic halts with RSP under the TSS's IST1 top (within 64 KiB of it, far from the boot
#       stack) instead of a triple fault and a reset.
#   text  writes to .text: the final tables map it read-only and CR0.WP is set, so the write is a
#       #PF with error code P|W (3) at the address of arch_test_fault, reported on the debug log.
if [ "$RORTHOX_ARCH" = x86_64 ]; then
    . ./scripts/tests/lib/backtrace.sh
    trap qemu_exit EXIT
    for kind in ud df text; do
        echo "early-fault: fault=$kind"
        D="$OUT/$kind"
        Q_KERNEL=bin/kernel.bin Q_APPEND="fault=$kind" qemu_start "$OUT/os.bin" "$D"
        wait_log "$(printf '%s' "$Q_PANIC" | sed 's/\[/\\[/g')" "$STEP_TIMEOUT" || true
        wait_halted "$D/halt.txt"
        if qemu_running; then echo "running" > "$D/qemu.txt"; else echo "gone" > "$D/qemu.txt"; fi
        # The TSS's IST1 pointer, at offset 0x24 from the task register's base.
        tr=$(grep -a -o 'TR =0030 [0-9a-f]*' "$D/monitor.log" | tail -n 1 | cut -d' ' -f3) || true
        ist1_at=$(printf '%x' $((16#${tr:-0} + 0x24)))
        qemu_running && qemu_cmd "x /1gx 0x$ist1_at" && screen_snapshot
        qemu_stop || true
        rsp=$(grep -a -o 'RSP=[0-9a-f]*' "$D/monitor.log" | tail -n 1 | cut -d= -f2) || true
        ist1=$(grep -a -o "$ist1_at: 0x[0-9a-f]*" "$D/monitor.log" | tail -n 1 | sed 's/.*0x//') || true
        echo "  RSP=${rsp:-?} IST1=${ist1:-?}"
        echo "${rsp:-0} ${ist1:-0}" > "$D/stack.txt"
        check "$kind: kernel panic on debugcon"                   "$D/debugcon.log" "$Q_PANIC"
        check "$kind: CPU halted"                                 "$D/halt.txt" "halted" line
        check "$kind: interrupts off"                             "$D/halt.txt" "interrupts off" line
        check "$kind: QEMU still running (no triple fault reset)" "$D/qemu.txt" "running" line
    done
    check "ud: exception line for vector 6 on debugcon"            "$OUT/ud/debugcon.log" "exception: vector=0x00000006"
    check "ud: the reason on the panic screen"                     "$OUT/ud/screen.txt" "Reason: Kernel exception"
    symbolized "$OUT/ud/debugcon.log" "$OUT/ud/frames.txt" || true
    f0=$(frame_function "$OUT/ud/frames.txt" 0)
    check_that "ud: backtrace frame 0 is arch_test_fault (symbolize.sh and nm)" \
        test "$f0" = arch_test_fault -a "$(function_at build/kernel.elf "$(frame_address "$OUT/ud/debugcon.log" 0)")" = arch_test_fault
    check_that "ud: the backtrace walks down to kernel_start64" grep -q '^#[1-9][0-9]* kernel_start64 ' "$OUT/ud/frames.txt"
    check "df: exception line for vector 8 on debugcon"            "$OUT/df/debugcon.log" "exception: vector=0x00000008"
    # P|W (3): a write to a present page. cr2 is the address of arch_test_fault, which holds the write.
    target=$(x86_64-elf-nm build/kernel.elf | awk '$3 == "arch_test_fault" { print $1 }')
    check_that "text: nm finds arch_test_fault" test -n "$target"
    check "text: exception line: page fault, error code P|W, cr2 = the write's target" "$OUT/text/debugcon.log" \
        "exception: vector=0x0000000e error=0x00000003 cr2=0x$target"
    read -r rsp ist1 < "$OUT/df/stack.txt"
    check_that "df: the panic ran on the IST1 stack" \
        bash -c '(( 0x$2 - 0x$1 > 0 && 0x$2 - 0x$1 <= 0x10000 ))' _ "$rsp" "$ist1"
    finish early-fault
    exit 0
fi

GDB_DIR=
cleanup() { [ -z "$GDB_DIR" ] || rm -rf "$GDB_DIR"; }
Q_CLEANUP=cleanup
trap qemu_exit EXIT
GDB_DIR=$(mktemp -d --tmpdir rorthox-gdb.XXXXXX)

echo "early-fault: #UD at kheap_init"
QEMU_FLAGS="-S -gdb unix:$GDB_DIR/gdb,server=on,wait=off" qemu_start "$OUT/os.bin" "$OUT"
if python3 -B scripts/tests/lib/early_fault.py "$GDB_DIR/gdb" build/kernel.map build/config/rorthox-config.h \
    "$OUT/rsp-result.txt" > "$OUT/rsp.log" 2>&1; then status=0; else status=$?; fi
sed 's/^/  /' "$OUT/rsp.log"
echo "exit=$status" > "$OUT/rsp-status.txt"
wait_log "$(printf '%s' "$Q_PANIC" | sed 's/\[/\\[/g')" "$STEP_TIMEOUT" || true
wait_halted "$OUT/halt.txt"
if qemu_running; then echo "running" > "$OUT/qemu.txt"; else echo "gone" > "$OUT/qemu.txt"; fi
qemu_stop || true

check "debugger session finished without errors"   "$OUT/rsp-status.txt" "exit=0" line
check "stopped at kheap_init: paging off, IF=0"    "$OUT/rsp-result.txt" "PASS stopped_before_heap" line
check "the IDT is loaded before the heap"          "$OUT/rsp-result.txt" "PASS idt_loaded" line
check "exception line for vector 6 on debugcon"    "$OUT/debugcon.log" "exception: vector=0x00000006"
check "kernel panic on debugcon"                   "$OUT/debugcon.log" "$Q_PANIC"
check "CPU halted"                                 "$OUT/halt.txt" "halted" line
check "interrupts off"                             "$OUT/halt.txt" "interrupts off" line
check "QEMU still running (no triple fault reset)" "$OUT/qemu.txt" "running" line
finish early-fault
