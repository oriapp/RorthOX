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
