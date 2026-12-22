#!/usr/bin/env bash
#
# The x86-64 kernel replaces the bootstrap page tables with its own before it halts early: W^X, no
# user page, one mapping of the kernel's image, no lower half, guard pages not present, the CPU's
# protections on where it has them. Two boots of bin/os.bin, each read from the monitor at "# halt early":
#   -m 5120      the build's CPU model: every check below, and RAM above 4 GiB in the direct map
#   no features  -cpu max,-nx,-smep,-smap,-umip: the paths for absent features (a PTE with bit 63 set
#                or a CR4 bit the CPU lacks faults there): no panic, no feature on, no NX anywhere
# The monitor is the only view of page tables and control registers. `info tlb` lists every present leaf as
# "<va>: <pa> <XGPDACTUW>" (X = NX set, P = a 2 MiB page); the kernel's upper levels are P|W without NX, so a leaf's
# own bits are its effective permissions. The CPU's features come from QEMU (qom-get), so under KVM the
# expectation is what the host gives.
#
# Env: BOOT_TIMEOUT=60

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
. ./scripts/qemu-lib.sh
if [ "$RORTHOX_ARCH" != x86_64 ]; then
    echo "skipped: the kernel's page tables are the x86-64 kernel's"
    exit 77
fi
OUT=${RORTHOX_TEST_ROOT:-build/tests}/kernel-pages
rm -rf "$OUT"
mkdir -p "$OUT"
cp bin/os.bin "$OUT/disk.bin"
cfg() { sed -nE "s/^$1 *= *//p" "${2:-config.mk}"; }
KVB=$(cfg KERNEL_VIRTUAL_BASE kernel/arch/x86_64/config.mk)
KVBH=${KVB#0x}
sym() { x86_64-elf-nm build/kernel.elf | awk -v s="$1" '$3 == s { print "0x" $1 }'; }
hex() { printf '%016x' $(($1)); }   # 16 hex digits, so that addresses compare as strings
declare -A leaf

# snapshot <name>: boot, stop at "# halt early" and read the monitor's answers into <dir>/{tlb,mem,qom}.txt (CRs removed),
# the tlb into $leaf ("pa flags" by va) and the qom answers into nx, smep, smap, umip.
snapshot() {
    D="$OUT/$1"
    qemu_start "$OUT/disk.bin" "$D"
    wait_log '^# halt early$' "$BOOT_TIMEOUT" || true
    qemu_cmd stop
    qemu_cmd "info registers"
    qemu_cmd "info mem"
    qemu_cmd "info tlb"
    for f in nx smep smap umip; do qemu_cmd "qom-get /machine/unattached/device[0] $f"; done
    qemu_stop || true
    tr -d '\r' < "$D/monitor.log" > "$D/monitor.txt"
    sed -nE 's/.*([0-9a-f]{16}): ([0-9a-f]{16}) ([-XGPDACTUW]{9})$/\1 \2 \3/p' "$D/monitor.txt" > "$D/tlb.txt"
    sed -nE 's/.*([0-9a-f]{16})-[0-9a-f]{16} [0-9a-f]{16} [-u]r[-w]$/\1/p' "$D/monitor.txt" > "$D/mem.txt"
    grep -xE 'true|false' "$D/monitor.txt" > "$D/qom.txt" || true
    check_that "$1: the kernel reached its early halt" test -n "$(kernel_lines 'halt early' "$D/debugcon.log")"
    check "$1: no kernel panic" "$D/debugcon.log" "$Q_PANIC" absent
    check_that "$1: the monitor listed page tables and the 4 CPU features" \
        bash -c '[ -s "$1/tlb.txt" ] && [ -s "$1/mem.txt" ] && [ "$(wc -l < "$1/qom.txt")" = 4 ]' _ "$D"
    leaf=()
    local va pa fl
    while read -r va pa fl; do leaf[$va]="$pa $fl"; done < "$D/tlb.txt"
    read -r nx smep smap umip <<< "$(tr '\n' ' ' < "$D/qom.txt")"
}
reg() { grep -oE "(^| )$1=[0-9a-f]+" "$D/monitor.txt" | head -n 1 | sed 's/.*=//' || true; }
base() { sed -nE "s/^$1 ?=[0-9a-f ]{4,5} ?([0-9a-f]{16}) .*/\1/p" "$D/monitor.txt" | head -n 1; }
bit() { echo $(((16#${1:-0} >> $2) & 1)); }
tf() { [ "$1" = true ] && echo 1 || echo 0; }
# leaf_of <va>: "pa flags" of the 4 KiB, 2 MiB or 1 GiB leaf that maps <va>, nothing if unmapped.
leaf_of() {
    local size page
    for size in 0xfff 0x1fffff 0x3fffffff; do
        page=$(hex "$1 & ~$size")
        [ -n "${leaf[$page]:-}" ] && { echo "${leaf[$page]}"; return 0; }
    done
    return 0
}
# perms <va>: x (executable), w (writable), both, - (neither) or ? (unmapped).
perms() {
    local l out=
    l=$(leaf_of "$1")
    [ -n "$l" ] || { echo "?"; return; }
    [ "${l:17:1}" = - ] && out+=x
    [ "${l:25:1}" = W ] && out+=w
    echo "${out:--}"
}
# in_window_rw <base>: <base> is in the kernel window and mapped writable.
in_window_rw() { [[ ! "$1" < "$KVBH" && "$(perms "0x$1")" == *w* ]]; }
# image_aliases: the number of leaves that map physical 1-6 MiB (the kernel's image and stacks) at other than its window address.
image_aliases() {
    local va pa fl size n=0
    while read -r va pa fl; do
        size=4096; [ "${fl:2:1}" = P ] && size=$((2 << 20))
        if (( 16#$pa < 6 << 20 && 16#$pa + size > 1 << 20 )) && [ "$va" != "$(hex "16#$pa + $KVB")" ]; then n=$((n + 1)); fi
    done < "$D/tlb.txt"
    echo "$n"
}

echo "kernel-pages: boot with the build's CPU model and 5 GiB"
QEMU_RAM_MIB=5120 snapshot protected
check_that "no mapping below the kernel half (tlb)" test "$(awk '$1 < "ffff800000000000"' "$D/tlb.txt" | wc -l)" = 0
check_that "no mapping below the kernel half (mem)" test "$(awk '$1 < "ffff800000000000"' "$D/mem.txt" | wc -l)" = 0
check_that "NX is in use and no leaf is writable and executable" \
    test "$nx" = true -a "$(awk '$3 ~ /^-.*W$/' "$D/tlb.txt" | wc -l)" = 0
check_that "no leaf has the user bit" test "$(awk '$3 ~ /U.$/' "$D/tlb.txt" | wc -l)" = 0
check_that "kernel_main's page: executable, not writable" test "$(perms "$(sym kernel_main)")" = x
check_that ".rodata's first page: neither executable nor writable" test "$(perms "$(sym __rodata_start)")" = -
check_that "physical 1-6 MiB has no alias outside the kernel window" test "$(image_aliases)" = 0
boot_low=$((KVB + $(cfg KERNEL_BOOT_STACK_TOP) - $(cfg KERNEL_BOOT_STACK_SIZE) - 0x1000))
check_that "the boot stack's lowest page is mapped, writable" test "$(perms $((boot_low + 0x1000)))" = w
check_that "the page under the boot stack is not present" test "$(perms $boot_low)" = '?'
check_that "IST1's guard page (the first page of ist_stacks) is not present" test "$(perms "$(sym ist_stacks)")" = '?'
# Slot 0 holds the top of the task stack area. Each slot's mapped pages end at its guard, so walking down
# from the top, slot 0's guard is the first page not present, and it lies as far under the top as slot
# 1's guard lies under it (slot 1's guard would be first if slot 0 had none).
tss_top=$((KVB + $(cfg KERNEL_TSS_STACK_TOP)))
tss_bottom=$((tss_top - $(cfg KERNEL_TSS_STACK_SIZE)))
# below_mapped <va>: the first page at or under <va> that isn't mapped writable, at most down to tss_bottom.
below_mapped() {
    local va=$1
    while [ "$(perms "$va")" = w ] && ((va > tss_bottom)); do va=$((va - 0x1000)); done
    echo "$va"
}
guard0=$(below_mapped $((tss_top - 0x1000)))
guard1=$(below_mapped $((guard0 - 0x1000)))
check_that "task kernel stack slot 0: the page under its mapped pages is not present" \
    test "$guard0" -lt $((tss_top - 0x1000)) -a "$(perms "$guard0")" = '?'
check_that "task kernel stack slot 1 is mapped under it, as long as slot 0, and has its own guard" \
    test $((tss_top - guard0)) = $((guard0 - guard1)) -a "$(perms "$guard1")" = '?'
for r in GDT IDT TR; do
    check_that "$r's base is in the kernel window, mapped writable" in_window_rw "$(base $r)"
done
cr4=$(reg CR4)
check_that "CR4's SMEP, SMAP, UMIP bits match the CPU's features ($smep $smap $umip)" \
    test "$(bit "$cr4" 20)$(bit "$cr4" 21)$(bit "$cr4" 11)" = "$(tf "$smep")$(tf "$smap")$(tf "$umip")"
check_that "EFER.NXE matches the CPU's NX ($nx)" test "$(bit "$(reg EFER)" 11)" = "$(tf "$nx")"
check_that "CR0.WP is set" test "$(bit "$(reg CR0)" 16)" = 1
check_that "the direct map has physical 4 GiB (RAM above 4 GiB)" \
    test "$(leaf_of 0xffff800100000000 | cut -d' ' -f1)" = 0000000100000000

echo "kernel-pages: boot with no NX, SMEP, SMAP, UMIP"
QEMU_CPU=max,-nx,-smep,-smap,-umip snapshot plain
cr4=$(reg CR4)
check_that "QEMU's CPU has none of the four features" test "$nx $smep $smap $umip" = "false false false false"
check_that "CR4's SMEP, SMAP, UMIP bits and EFER.NXE are clear" \
    test "$(bit "$cr4" 20)$(bit "$cr4" 21)$(bit "$cr4" 11)$(bit "$(reg EFER)" 11)" = 0000
check_that "no leaf has the NX bit" test "$(awk '$3 ~ /^X/' "$D/tlb.txt" | wc -l)" = 0
finish kernel-pages
