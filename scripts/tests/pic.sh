#!/usr/bin/env bash
#
# Both 8259 PICs must be remapped, with only the lines the kernel uses open: boot, run blank.elf
# (loading it does ATA PIO reads, which raise IRQ14 on the slave), then ask QEMU for the PIC state
# with "info pic".
# Master: only IRQ0-2 open, nothing in service.
# Slave: only IRQ14 (input 6, the disk) open, nothing in service, and no request pending on it: the
# request that the polled boot reads leave latched in the slave (QEMU behaviour: a real 8259A drops an
# edge that the drive withdrew before the CPU took it) was taken right after the first program started
# and its interrupt handler found no wait; a later disk wait must not meet it.
#
# "info pic" is read with the guest stopped while the shell waits for a key in syscall 33 (the
# guest-state rendezvous, scripts/tests/lib/guest-state.sh, its quiescent stop), once after boot and
# once after blank.elf ended: the kernel is about to halt in IRQ_ON_AND_PAUSE (or switches tasks) with
# interrupts off, so every interrupt handler before it has returned or sent its EOI, and no handler
# is halfway through. Read while the guest runs, a timer tick the CPU has taken but not
# acknowledged yet shows as isr=01 (with KVM the CPU runs on while the monitor reads).
#
# Env: BOOT_TIMEOUT=60 (seconds to wait for the shell)   RUN_TIMEOUT=30 (for blank.elf)

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-30}"
. ./scripts/qemu-lib.sh
. ./scripts/tests/lib/guest-state.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/pic
mkdir -p "$OUT"
rm -f "$OUT"/*.txt "$OUT"/*.txt.log
[ -f bin/os.bin ] || { echo "pic: run 'make all' first" >&2; exit 1; }

guest_state_setup "$OUT"
GDB_DIR=
cleanup() { [ -z "$GDB_DIR" ] || rm -rf "$GDB_DIR"; }
Q_CLEANUP=cleanup
trap qemu_exit EXIT
GDB_DIR=$(mktemp -d --tmpdir rorthox-gdb.XXXXXX)
SOCK="$GDB_DIR/gdb"

# pic_at <tag>: the rendezvous; "info pic" there goes to $OUT/pic-<tag>.txt, the checks to
# $OUT/state-<tag>.txt.
pic_at() {
    guest_state "$SOCK" "$OUT/state-$1.txt" "$1" timeout="$RUN_TIMEOUT" monitor="$OUT/pic-$1.txt,info pic"
}

echo "pic: boot a copy of bin/os.bin and run blank.elf"
cp bin/os.bin "$OUT/pic.bin"
QEMU_FLAGS="-gdb unix:$SOCK,server=on,wait=off" qemu_start "$OUT/pic.bin" "$OUT"
blank=none
if wait_shell "$BOOT_TIMEOUT"; then
    pic_at boot || true
    if run_program "blank.elf" "$RUN_TIMEOUT"; then
        blank="${Q_STATUS:-none}"
        pic_at blank || true
    fi
fi
qemu_stop || true

# "info pic" prints e.g. "pic0: irr=00 imr=f8 isr=00 hprio=0 irq_base=20 rr_sel=0 elcr=00 fnm=0".
# fields-<tag>.txt gets "<chip> <field>=<value>" lines.
for tag in boot blank; do
    [ -f "$OUT/pic-$tag.txt" ] || : > "$OUT/pic-$tag.txt"
    [ -f "$OUT/state-$tag.txt" ] || : > "$OUT/state-$tag.txt"
    : > "$OUT/fields-$tag.txt"
    for chip in pic0 pic1; do
        line=$(tr -d '\r' < "$OUT/pic-$tag.txt" | grep -a -o "^$chip: irr=.*" | tail -1 || true)
        echo "  $tag: ${line:-$chip: none}"
        for field in irq_base imr isr irr; do
            value=$(echo "$line" | sed -n "s/.* $field=\([0-9a-f]*\).*/\1/p")
            echo "$chip $field=$value" >> "$OUT/fields-$tag.txt"
        done
    done
done

irr_bit6_clear() { local v; v=$(sed -n 's/^pic1 irr=//p' "$1"); [ -n "$v" ] && (( (16#$v & 0x40) == 0 )); }
B="$OUT/fields-boot.txt"
S="$OUT/fields-blank.txt"
check "kernel symbols for the rendezvous found"      "$OUT/symbols.txt" "found" line
check "boot: PIC read while the shell waits for a key" "$OUT/state-boot.txt" "PASS boot_rendezvous" line
check "boot: master PIC has nothing in service"     "$B" "pic0 isr=00" line
check "boot: slave PIC has nothing in service"      "$B" "pic1 isr=00" line
check "boot: slave PIC has only IRQ14 open"         "$B" "pic1 imr=bf" line
check_that "boot: no request pending on IRQ14"        irr_bit6_clear "$B"
check_that "blank.elf ran (the kernel reached user mode) and exited with status 0" test "$blank" = 0
check "PIC read while the shell waits for a key"     "$OUT/state-blank.txt" "PASS blank_rendezvous" line
check "blank.elf had ended: the shell alone"         "$OUT/state-blank.txt" "PASS blank_task_count" line
printf -v master_base '%x' "$PIC_MASTER_VECTOR_BASE"
printf -v slave_base '%x' "$PIC_SLAVE_VECTOR_BASE"
check "master PIC at configured vector"       "$S" "pic0 irq_base=$master_base" line
check "master PIC masks all but IRQ0-2"      "$S" "pic0 imr=f8" line
check "master PIC has nothing in service"    "$S" "pic0 isr=00" line
check "slave PIC at configured vector"        "$S" "pic1 irq_base=$slave_base" line
check "slave PIC has only IRQ14 (input 6) open"  "$S" "pic1 imr=bf" line
check "slave PIC has nothing in service"     "$S" "pic1 isr=00" line
check_that "no request pending on IRQ14 after blank.elf" irr_bit6_clear "$S"
finish pic
