#!/usr/bin/env bash
#
# A kernel panic must stop the machine: boot an image without shell.elf, so the kernel
# panics with "Failed to load shell.elf", and check that the panic is reported on the debug log
# once, that the screen (read from video memory) shows the reason, and that the CPU stays halted
# with interrupts off, also after an NMI. Where the screen puts the file and line is the host check
# panic-screen.sh's business.

set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh
. ./scripts/tests/lib/halt-state.sh
. ./scripts/tests/lib/backtrace.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/panic
mkdir -p "$OUT"
rm -f "$OUT/state.txt" "$OUT/halt.txt" "$OUT/halt-after-nmi.txt"
cp bin/os.bin "$OUT/no-shell.bin"
mattrib -i "$OUT/no-shell.bin" -r ::shell.elf
mdel -i "$OUT/no-shell.bin" ::shell.elf

echo "panic: boot an image without shell.elf"
qemu_start "$OUT/no-shell.bin" "$OUT"
# The panic line comes first, the screen after it: wait for the reason on the screen, which is
# what is checked, and for the CPU to stop (HLT).
wait_log '\[PANIC\]: Failed to load shell.elf' 60 || true
wait_screen "Failed to load shell.elf" 20 || true
wait_halted "$OUT/halt.txt"
# An NMI wakes the CPU from hlt even with interrupts off; the kernel handles it and PAUSE must
# halt again with interrupts off. There is no event to wait for after the NMI (the check is that
# nothing else happens), so a broken halt loop gets a second to run on before the registers are read.
qemu_cmd "nmi"
sleep 1
wait_halted "$OUT/halt-after-nmi.txt"
qemu_stop || true

pause=$(awk '$2 == "PAUSE" { print $1 }' build/kernel.map | head -1)
nmi_eip=$(sed -n 's/^eip=//p' "$OUT/halt-after-nmi.txt")
{
    echo "panics=$(log_count '\[PANIC\]')"
    echo "located=$(log_count ' at [^ ]+\.c:[0-9]+')"   # PANIC got a file and a line (none pinned)
    echo "irqs lines=$(log_count '^irqs:')"   # the report has its interrupt counters (none yet: interrupts are off until the first task)
    echo "tasks lines=$(log_count '^tasks: fs_lock=')"   # the task list, the filesystem lock first
    [ -n "$nmi_eip" ] && [ -n "$pause" ] && (( 16#$nmi_eip >= pause && 16#$nmi_eip < pause + 8 )) && echo "in PAUSE after nmi"
    # The report's backtrace, named by symbolize.sh: PANIC was called from kernel_main, so it is a frame.
    symbolized "$OUT/debugcon.log" "$OUT/frames.txt" && awk '$2 == "kernel_main" { found = 1 } END { exit !found }' "$OUT/frames.txt" && echo "kernel_main in the backtrace"
} > "$OUT/state.txt" || true

check "panic reported on debugcon"         "$OUT/debugcon.log" "[PANIC]: Failed to load shell.elf"
check "panic reported only once"           "$OUT/state.txt"    "panics=1" line
check "panic names a source file and line" "$OUT/state.txt"    "located=1" line
check "report has the interrupt counters line"  "$OUT/state.txt"    "irqs lines=1" line
check "report has the tasks line, the filesystem lock first" "$OUT/state.txt" "tasks lines=1" line
check "screen: reason shown"               "$OUT/screen.txt"   "Reason: Failed to load shell.elf" line
check "CPU halted"                         "$OUT/halt.txt"     "halted" line
check "interrupts off"                     "$OUT/halt.txt"     "interrupts off" line
check "NMI: CPU halted again"              "$OUT/halt-after-nmi.txt" "halted" line
check "NMI: interrupts still off"          "$OUT/halt-after-nmi.txt" "interrupts off" line
check "NMI: back in PAUSE"                 "$OUT/state.txt"    "in PAUSE after nmi" line
check "backtrace names kernel_main"        "$OUT/state.txt"    "kernel_main in the backtrace" line
finish panic
