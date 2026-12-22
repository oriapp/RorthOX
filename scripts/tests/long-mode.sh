#!/usr/bin/env bash
#
# The x86-64 kernel enters long mode from the 32-bit entry the boot sector jumps to
# (kernel/arch/x86_64/boot32.asm) and runs its C code in the top 2 GiB. Two boots of bin/os.bin:
#   long mode     the build's CPU model: wait for the kernel's "# halt early" line, then read the
#                 CPU from the monitor's "info registers" (no other interface shows it): EFER.LMA
#                 set, CS a 64-bit code segment (L=1, D=0), RIP in the top 2 GiB, CR4.PAE set.
#   no long mode  -cpu qemu32: the refusal is on the screen (the only output a PC without a debug
#                 port has), and the CPU halts outside long mode instead of resetting.
#
# Env: BOOT_TIMEOUT=60 (seconds to wait for each boot)

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
. ./scripts/qemu-lib.sh
if [ "$RORTHOX_ARCH" != x86_64 ]; then
    echo "skipped: long mode is the x86-64 kernel's"
    exit 77
fi

OUT=${RORTHOX_TEST_ROOT:-build/tests}/long-mode
rm -rf "$OUT"
mkdir -p "$OUT"
cp bin/os.bin "$OUT/disk.bin"

# stop_with_registers: stop the CPU, ask for its registers and quit QEMU (qemu_stop's screen dump
# comes after the answer, so the answer is in monitor.log), then keep the answer in registers.txt.
stop_with_registers() {
    qemu_cmd "stop"
    qemu_cmd "info registers"
    qemu_stop || true
    tr -d '\r' < "$Q_OUT/monitor.log" > "$Q_OUT/registers.txt"
}
# reg <name> <dir>: the hex value of "<name>=" in <dir>/registers.txt (empty if there is none).
reg() { grep -oE "(^| )$1=[0-9a-f]+" "$2/registers.txt" | head -n 1 | sed 's/.*=//' || true; }
# bit_set <hex> <bit>: the bit is 1 in the value.
bit_set() { [ -n "$1" ] && (((0x$1 >> $2) & 1)); }

echo "long-mode: boot on -cpu ${QEMU_CPU:-$QEMU_CPU_DEFAULT}"
qemu_start "$OUT/disk.bin" "$OUT/long"
wait_log '^# halt early$' "$BOOT_TIMEOUT" || true
stop_with_registers
L="$OUT/long"
efer=$(reg EFER "$L") cr4=$(reg CR4 "$L") rip=$(reg RIP "$L")
# CS =<selector> <base> <limit> <flags>: the flags word holds the descriptor's bits 32-63.
cs=$(sed -nE 's/^CS =[0-9a-f]{4} [0-9a-f]+ [0-9a-f]+ ([0-9a-f]{8}) .*/\1/p' "$L/registers.txt" | head -n 1)
echo "  EFER=${efer:-?} CR4=${cr4:-?} RIP=${rip:-?} CS flags=${cs:-?}"
check_that "long mode: the kernel's C code ran to its early halt" test -n "$(kernel_lines 'halt early' "$L/debugcon.log")"
check_that "long mode: EFER.LMA (bit 10) is set" bit_set "$efer" 10
check_that "long mode: CS is a 64-bit code segment (L=1, D=0)" bash -c '[ -n "$1" ] && (((0x$1 >> 21 & 3) == 1))' _ "$cs"
check_that "long mode: RIP is in the top 2 GiB" grep -qE '^ffffffff[89a-f][0-9a-f]{7}$' <<< "$rip"
check_that "long mode: CR4.PAE (bit 5) is set" bit_set "$cr4" 5
check "long mode: no kernel panic" "$L/debugcon.log" "$Q_PANIC" absent

echo "long-mode: boot on -cpu qemu32 (no long mode)"
QEMU_CPU=qemu32 qemu_start "$OUT/disk.bin" "$OUT/qemu32"
wait_screen "needs a 64-bit CPU" "$BOOT_TIMEOUT" || true
stop_with_registers
N="$OUT/qemu32"
efer=$(reg EFER "$N") hlt=$(reg HLT "$N")
echo "  EFER=${efer:-?} HLT=${hlt:-?}"
check "no long mode: the refusal is on the screen" "$N/screen.txt" "needs a 64-bit CPU"
check_that "no long mode: the CPU is halted (HLT=1)" test "$hlt" = 1
check_that "no long mode: EFER.LMA is clear" bash -c '! (((0x${1:-0} >> 10) & 1))' _ "$efer"

finish long-mode
