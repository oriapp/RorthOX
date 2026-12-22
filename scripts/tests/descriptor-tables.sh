#!/usr/bin/env bash
#
# The TSS and the GDT the kernel loads (K27): struct tss has the 104-byte layout of a 32-bit TSS
# (ss1 after esp1, then esp2, ss2, cr3 ..., ldtr at 96, the trap halfword at 100 and the I/O map
# base at 102), and the TSS and GDTR limits are inclusive (size - 1).
#
# 1. Compile checks (host C compiler): the size of struct tss and the offset of every field, each
#    checked on its own, and the size of the two halfwords at the end.
# 2. Host check (scripts/tests/host/descriptor-tables.c): the real encodeGdtEntry. Code, data and
#    null descriptors encode to the same bytes as before; a TSS descriptor (limit 0x67) has its
#    base, limit, byte granularity, access byte and bit 54 clear.
# 3. QEMU, started stopped with its gdbstub on a Unix socket (scripts/tests/lib/descriptor_tables.py):
#    after gdt_load the GDTR is gdt_real with limit 0x2f and the six descriptors in memory are right;
#    at tss_load (before LTR) the TSS holds esp0, ss0 and an I/O map base of 104; after LTR, TR has
#    the TSS selector, base and limit 0x67, and the descriptor is busy. Then the debugger leaves, the
#    shell must start and run blank.elf, and LDTR holds a null selector (ldtr_null).
# Ring 3 port I/O must still fault with the new limit: scripts/tests/tss-io.sh.
# bin/os.bin must not change.
#
# Needs python3. Env: HOST_CC=cc  BOOT_TIMEOUT=60 (seconds to wait for the shell)  STEP_TIMEOUT=20

set -euo pipefail
cd "$(dirname "$0")/../.."
HOST_CC="${HOST_CC:-cc}"
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
STEP_TIMEOUT="${STEP_TIMEOUT:-20}"
. ./scripts/qemu-lib.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/descriptor-tables
rm -rf "$OUT"
mkdir -p "$OUT"
command -v python3 > /dev/null || { echo "descriptor-tables: python3 not found" >&2; exit 1; }
[ -f build/kernel.map ] || { echo "descriptor-tables: run 'make all' first" >&2; exit 1; }

# ldtr_null <monitor.log>: the last "info registers" shows no LDT. LDTR starts with the reset
# cache (selector 0, base 0, limit 0xffff, present: Intel SDM Vol. 3A 9.1.1, Table 9-1), which
# makes linear 0..0xffff a table ring 3 can index with a TI=1 selector; lldt with a null selector
# leaves every LDT reference #GP. QEMU then shows limit 0 under TCG, not present under KVM.
ldtr_null() {
    local sel base limit flags rest
    read -r sel base limit flags rest < <(grep -a '^LDT=' "$1" | tail -n 1 | tr -d '\r' | cut -c 5-) || return 1
    [ -n "$flags" ] && (((16#$sel & 0xfffc) == 0 && (16#$limit == 0 || (16#$flags & 0x8000) == 0)))
}

# x86-64: the GDT, TSS and IDT the kernel loads (kernel/arch/x86_64/gdt.c, tss.c, idt.c), read from
# the monitor once the kernel has stopped at its early halt (scripts/tests/lib/descriptors64.py):
# GDTR, IDTR and TR hold the kernel-window addresses of gdt, idt and tss (not the bootstrap GDT's
# low one) with limits 0x3f, 0xfff and 0x67; CS 0x08 and the data segments 0x10 were reloaded;
# 64-bit kernel and user code (L=1, D=0), DPL 3 user segments, null slots 0 and 0x18; the TSS
# descriptor busy with the tss's base; IST1-3 set and IST4-7 empty, no I/O bitmap; all 256 gates
# present 64-bit interrupt gates into the kernel's code, DPL 3 only for #BP and #OF, IST 1 for #DF,
# 2 for NMI, 3 for #MC and 0 for the rest; LDTR null (ldtr_null) and both 8259s masked until they
# are remapped (the BIOS's master base 0x08 is the exception vectors).
if [ "$RORTHOX_ARCH" = x86_64 ]; then
    symbol() { awk -v s="$1" '$2 == s && $1 ~ /^0x/ { print $1; exit }' build/kernel.map; }
    cp bin/os.bin "$OUT/disk.bin"
    trap qemu_exit EXIT
    echo "descriptor-tables: boot"
    qemu_start "$OUT/disk.bin" "$OUT"
    wait_log '^# halt early$' "$BOOT_TIMEOUT" || true
    qemu_cmd "stop"
    qemu_cmd "info registers"
    qemu_cmd "info pic"
    qemu_cmd "x /8gx $(symbol gdt)"
    qemu_cmd "x /13gx $(symbol tss)"
    qemu_cmd "x /512gx $(symbol idt)"
    qemu_stop || true
    python3 -B scripts/tests/lib/descriptors64.py "$OUT/monitor.log" build/kernel.map > "$OUT/result.txt" 2>&1 || true
    sed 's/^/  /' "$OUT/result.txt"
    r="$OUT/result.txt"
    check "GDTR: gdt in the kernel window, limit 0x3f"            "$r" "PASS gdtr" line
    check "IDTR: idt in the kernel window, limit 0xfff"           "$r" "PASS idtr" line
    check "TR: selector 0x30, tss, limit 0x67, a 64-bit TSS"     "$r" "PASS tr" line
    check "CS 0x08, SS, DS and ES 0x10 reloaded"                 "$r" "PASS segments" line
    check "kernel code L=1 D=0 and data, DPL 0"                  "$r" "PASS gdt_kernel" line
    check "slots 0 and 0x18 null"                                "$r" "PASS gdt_null_0x18" line
    check "user code L=1 D=0 and data, DPL 3"                    "$r" "PASS gdt_user" line
    check "TSS descriptor: tss's base, limit 0x67, busy"         "$r" "PASS tss_descriptor" line
    check "TSS: IST1-3 set and 16-byte aligned, IST4-7 empty"    "$r" "PASS tss_ist" line
    check "TSS: I/O map base 104 (no bitmap)"                    "$r" "PASS tss_iomap_base" line
    check "IDT: 256 present interrupt gates into kernel code"    "$r" "PASS idt_gates" line
    check "IDT: DPL 3 only for #BP and #OF"                      "$r" "PASS idt_dpl" line
    check "IDT: IST 1 #DF, 2 NMI, 3 #MC, 0 for the rest"         "$r" "PASS idt_ist" line
    check "no kernel panic (debugcon)"                           "$OUT/debugcon.log" "$Q_PANIC" absent
    check_that "LDTR: no LDT (null selector) $(grep -a '^LDT=' "$OUT/monitor.log" | tail -n 1)" ldtr_null "$OUT/monitor.log"
    check_that "both 8259s mask every line" test "$(grep -aEc '^pic[01]: .* imr=ff ' "$OUT/monitor.log")" = 2
    finish descriptor-tables
    exit 0
fi

echo "descriptor-tables: struct tss layout"
# field:offset:size of the 32-bit TSS
FIELDS="link:0:4 esp0:4:4 ss0:8:4 esp1:12:4 ss1:16:4 esp2:20:4 ss2:24:4 cr3:28:4 eip:32:4 eflags:36:4
        eax:40:4 ecx:44:4 edx:48:4 ebx:52:4 esp:56:4 ebp:60:4 esi:64:4 edi:68:4 es:72:4 cs:76:4 ss:80:4
        ds:84:4 fs:88:4 gs:92:4 ldtr:96:4 trap:100:2 iomap_base:102:2"
: > "$OUT/layout.txt"
layout_check() {   # layout_check <name> <C condition>
    printf '#include <stddef.h>\n#include "task/tss.h"\n_Static_assert(%s, "%s");\n' "$2" "$1" > "$OUT/layout.c"
    if "$HOST_CC" -std=gnu99 -fsyntax-only -I kernel -I kernel/arch/i686 -I kernel/arch/i686/task -I kernel/arch/x86 -I kernel/arch/i686/include "$OUT/layout.c" > "$OUT/layout-$1.log" 2>&1; then
        echo "PASS $1" >> "$OUT/layout.txt"
    else
        echo "FAIL $1" >> "$OUT/layout.txt"
        echo "  $1: $(grep -m1 -E 'error' "$OUT/layout-$1.log" | sed 's/^.*error: //')"
    fi
}
layout_check size "sizeof(struct tss) == 104"
for f in $FIELDS; do
    IFS=: read -r name offset size <<< "$f"
    layout_check "$name" "offsetof(struct tss, $name) == $offset && sizeof(((struct tss *)0)->$name) == $size"
done

echo "descriptor-tables: host check of encodeGdtEntry"
host_status="not built"
if "$HOST_CC" -std=gnu99 -g -O0 -fno-builtin -w -I kernel -I kernel/arch/i686 -I kernel/arch/i686/task -I kernel/arch/x86 -I kernel/arch/i686/include -I build/config -I scripts/tests/host \
        scripts/tests/host/descriptor-tables.c kernel/arch/i686/gdt/gdt.c -o "$OUT/host-check" > "$OUT/host-build.log" 2>&1; then
    if "$OUT/host-check" > "$OUT/host-check.log" 2>&1; then host_status=0; else host_status=$?; fi
    sed 's/^/  /' "$OUT/host-check.log"
else
    echo "  host build failed, see $OUT/host-build.log"
    head -n 10 "$OUT/host-build.log" | sed 's/^/  /' || true
fi
echo "exit=$host_status" > "$OUT/host-status.txt"

image_hash() { sha256sum bin/os.bin | cut -d' ' -f1; }
hash_before=$(image_hash)
cp bin/os.bin "$OUT/descriptor-tables.bin"
# On every exit (an error, TERM) stop QEMU, then remove the gdb socket directory.
GDB_DIR=
cleanup() { [ -z "$GDB_DIR" ] || rm -rf "$GDB_DIR"; }
Q_CLEANUP=cleanup
trap qemu_exit EXIT
GDB_DIR=$(mktemp -d --tmpdir rorthox-gdb.XXXXXX)

echo "descriptor-tables: boot"
QEMU_FLAGS="-S -gdb unix:$GDB_DIR/gdb,server=on,wait=off" qemu_start "$OUT/descriptor-tables.bin" "$OUT"
if python3 -B scripts/tests/lib/descriptor_tables.py "$GDB_DIR/gdb" build/kernel.map "$OUT/rsp-result.txt" \
    > "$OUT/rsp.log" 2>&1; then status=0; else status=$?; fi
sed 's/^/  /' "$OUT/rsp.log"
echo "exit=$status" > "$OUT/rsp-status.txt"
ready=1 blank=none
if wait_shell "$BOOT_TIMEOUT"; then
    ready=0
    run_program "blank.elf tables" "$STEP_TIMEOUT" || true
    blank="${Q_STATUS:-none}"
fi
qemu_cmd "info registers"
qemu_stop || true
rm -rf "$GDB_DIR"

hash_after=$(image_hash)
[ "$hash_before" = "$hash_after" ] && echo "unchanged" > "$OUT/image.txt" || echo "changed" > "$OUT/image.txt"

L="$OUT/layout.txt"
check "struct tss is 104 bytes"                         "$L" "PASS size" line
for f in $FIELDS; do
    IFS=: read -r name offset size <<< "$f"
    check "struct tss: $name at offset $offset, $size bytes" "$L" "PASS $name" line
done
H="$OUT/host-check.log"
check "host check built and exited with status 0"       "$OUT/host-status.txt" "exit=0" line
check "code, data and null descriptors unchanged"       "$H" "PASS flat" line
check "TSS descriptor: limit 0x67, bit 54 clear (DPL 3)" "$H" "PASS tss" line
check "TSS descriptor: limit 0x67, bit 54 clear (DPL 0)" "$H" "PASS tss_dpl0" line
check "struct gdt 8 bytes, struct tss 104 bytes"        "$H" "PASS sizes" line
r="$OUT/rsp-result.txt"
check "debugger session finished without errors"        "$OUT/rsp-status.txt" "exit=0" line
check "gdt_load returned"                               "$r" "PASS gdt_load_returned" line
check "GDTR base is gdt_real"                           "$r" "PASS gdtr_base" line
check "GDTR limit is 6 * 8 - 1 = 0x2f"                  "$r" "PASS gdtr_limit" line
check "null, code and data descriptors are the flat ones" "$r" "PASS flat_descriptors" line
check "TSS descriptor base is the tss object"           "$r" "PASS tss_descriptor_base" line
check "TSS descriptor limit 0x67, byte granularity"     "$r" "PASS tss_descriptor_limit" line
check "TSS descriptor access 0x89 before LTR"           "$r" "PASS tss_descriptor_access" line
check "TSS descriptor bit 54 clear"                     "$r" "PASS tss_descriptor_bit54_clear" line
check "tss_load gets the TSS selector"                  "$r" "PASS tss_load_selector" line
check "TSS esp0 is the TSS stack top before LTR"        "$r" "PASS tss_esp0" line
check "TSS ss0 is the kernel data selector before LTR"  "$r" "PASS tss_ss0" line
check "TSS I/O map base is 104 before LTR"              "$r" "PASS tss_iomap_base_before_ltr" line
check "every other TSS byte is 0"                       "$r" "PASS tss_rest_zero" line
check "tss_load returned"                               "$r" "PASS tss_load_returned" line
check "TR selector is the TSS selector"                 "$r" "PASS tr_selector" line
check "TR base is the tss object"                       "$r" "PASS tr_base" line
check "TR limit is 104 - 1 = 0x67"                      "$r" "PASS tr_limit" line
check "TSS descriptor busy in memory after LTR"         "$r" "PASS tss_descriptor_busy" line
check_that "LDTR: no LDT (null selector) $(grep -a '^LDT=' "$OUT/monitor.log" | tail -n 1)" ldtr_null "$OUT/monitor.log"
check "no kernel panic (debugcon)"                      "$OUT/debugcon.log" "$Q_PANIC" absent
check_that "shell ready after the debugger left"        test "$ready" = 0
check_that "blank.elf ran from the shell and exited with status 0" test "$blank" = 0
check "bin/os.bin not changed by the test"              "$OUT/image.txt" "unchanged" line
finish descriptor-tables
