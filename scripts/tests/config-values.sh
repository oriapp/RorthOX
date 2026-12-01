#!/usr/bin/env bash
#
# KEY_*, SYSCALL_* and user-stack boundaries in config.mk. Build checks only, no QEMU.
#
# A copy of Makefile and config.mk in build/tests gets the values below.
#   accepted  make (with /bin/sh and with SHELL=/bin/bash) parses them, and the rorthox-config.h it
#             writes has the expected #define lines.
#   rejected  make stops with the error of the check that owns the value (not a later build error):
#             key codes in the byte range (0, 0xFF, 255), above 0xFFFF, too long to fit 32 bits
#             (so they can't wrap back into range), two keys with the same code (also when spelled
#             differently), two syscalls with the same number (also 11 and 0xb). A non-numeric or
#             zero-padded key code stops at the numeric spelling check.
#   sleep     SYSCALL_SLEEP (12): emitted to the C header and the NASM include, can be moved (0), and
#             is refused as a duplicate (11, 0xa), zero-padded or a word, too long to fit 32 bits,
#             or on the make command line. 1023 compiles with the kernel's isr80h.h, 1024 stops at
#             its command table range check.
#   files     SYSCALL_FILE_OPEN..SYSCALL_FILE_CLOSE (13-18): each one in the C header and the NASM
#             include, each one in the duplicate check (set to another syscall's number), and
#             refused on the make command line.
#   ticks     SYSCALL_GET_TICKS (19): emitted to the C header and the NASM include, can be moved
#             (0), refused as a duplicate (18, 0x12), zero-padded, too long to fit 32 bits, or on
#             the make command line; 1024 stops at the kernel's command table range check.
#   fs calls  SYSCALL_UNLINK (20), SYSCALL_RENAME (21), SYSCALL_MKDIR (22), SYSCALL_RMDIR (23),
#             SYSCALL_READDIR (24), SYSCALL_OPEN_LONG (25):
#             each one in the C header and the NASM include, in the duplicate check (set to another
#             syscall's number), and refused on the make command line.

set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh   # only for check()

OUT=${RORTHOX_TEST_ROOT:-build/tests}/config-values
rm -rf "$OUT"
mkdir -p "$OUT"
FIX="$OUT/config"
RESULTS="$OUT/results.txt"
: > "$RESULTS"

KEY_ERROR='*** key values must be distinct and between 0x100 and 0xFFFF'
SYSCALL_ERROR='*** syscall numbers must be distinct and at most 10 digits long'
NUMERIC_ERROR='*** numeric config.mk values must be hexadecimal (0x...) or decimal without leading zeros'

# set_values <NAME=value>...: the fixture's config.mk with those lines replaced.
set_values() {
    local pair
    rm -rf "$FIX"
    mkdir -p "$FIX"
    cp Makefile "$FIX/Makefile"
    cp config.mk "$FIX/config.mk"
    for pair in "$@"; do
        NAME="${pair%%=*}" VALUE="${pair#*=}" awk \
            '$0 ~ "^" ENVIRON["NAME"] " = " { print ENVIRON["NAME"] " = " ENVIRON["VALUE"]; next } { print }' \
            "$FIX/config.mk" > "$FIX/config.mk.tmp"
        mv "$FIX/config.mk.tmp" "$FIX/config.mk"
        grep -qxF "${pair%%=*} = ${pair#*=}" "$FIX/config.mk" || return 1
    done
}

# accept <tag> <header line> <NAME=value>...: parsed by both shells, the header has the line.
accept() {
    local tag="$1" want="$2" sh
    shift 2
    set_values "$@" || { echo "FAIL $tag: could not set the values" >> "$RESULTS"; return; }
    for sh in /bin/sh /bin/bash; do
        if make -s -C "$FIX" -n SHELL="$sh" build/config/rorthox-config.h > "$FIX/$tag-$(basename "$sh").log" 2>&1; then
            echo "PASS $tag parsed $sh" >> "$RESULTS"
        else
            echo "  $tag: make $sh refused it: $(grep -m1 -F '***' "$FIX/$tag-$(basename "$sh").log" || true)"
        fi
    done
    if make -s -C "$FIX" build/config/rorthox-config.h > "$FIX/$tag-emit.log" 2>&1 &&
            grep -qxF -- "$want" "$FIX/build/config/rorthox-config.h"; then
        echo "PASS $tag emitted" >> "$RESULTS"
    else
        echo "  $tag: expected '$want' in rorthox-config.h"
    fi
    echo "  accept $tag: $*"
}

# reject <tag> <error> <NAME=value>...: both shells stop with that error.
reject() {
    local tag="$1" error="$2" sh log
    shift 2
    set_values "$@" || { echo "FAIL $tag: could not set the values" >> "$RESULTS"; return; }
    for sh in /bin/sh /bin/bash; do
        log="$FIX/$tag-$(basename "$sh").log"
        if make -s -C "$FIX" -n SHELL="$sh" build/config/rorthox-config.h > "$log" 2>&1; then
            echo "  $tag: make $sh accepted it"
        elif grep -qF -- "$error" "$log"; then
            echo "PASS $tag rejected $sh" >> "$RESULTS"
        else
            echo "  $tag: make $sh failed, but not at the check: $(grep -m1 -F '***' "$log" || head -n1 "$log")"
        fi
    done
    echo "  reject $tag: $*"
}

ACCEPTED="defaults key-low key-high key-padded-hex syscalls-reordered sleep-default sleep-reordered ticks-default \
ticks-reordered stack-at-boot elf-default elf-hex elf-heap-max budget-default budget-hex budget-heap-max"
echo "config-values: accepted values"
accept defaults           "#define RORTHOX_KEY_PAGE_DOWN 0x109"
accept key-low            "#define RORTHOX_KEY_UP 0x100"            KEY_UP=0x100
accept key-high           "#define RORTHOX_KEY_DOWN 65535"          KEY_DOWN=65535
accept key-padded-hex     "#define RORTHOX_KEY_HOME 0x0200"         KEY_HOME=0x0200
accept syscalls-reordered "#define SYSCALL_TERMINAL_MOVE_CURSOR 0"  SYSCALL_TERMINAL_MOVE_CURSOR=0 SYSCALL_SUM=11
accept sleep-default      "#define SYSCALL_SLEEP 12"
accept sleep-reordered    "#define SYSCALL_SLEEP 0"                 SYSCALL_SLEEP=0 SYSCALL_SUM=12
accept ticks-default      "#define SYSCALL_GET_TICKS 19"
accept ticks-reordered    "#define SYSCALL_GET_TICKS 0"             SYSCALL_GET_TICKS=0 SYSCALL_SUM=19
accept stack-at-boot      "#define USER_PROGRAM_STACK_SIZE 0x1FF000" USER_STACK_SIZE=0x1FF000
accept elf-default        "#define ELF_FILE_LIMIT_BYTES 8388608"
accept elf-hex            "#define ELF_FILE_LIMIT_BYTES 0x800000" ELF_FILE_LIMIT_BYTES=0x800000
accept elf-heap-max       "#define ELF_FILE_LIMIT_BYTES 104857600" ELF_FILE_LIMIT_BYTES=104857600
accept budget-default     "#define PROCESS_HEAP_LIMIT_BYTES 8388608"
accept budget-hex         "#define PROCESS_HEAP_LIMIT_BYTES 0x800000" PROCESS_HEAP_LIMIT_BYTES=0x800000
accept budget-heap-max    "#define PROCESS_HEAP_LIMIT_BYTES 104857600" PROCESS_HEAP_LIMIT_BYTES=104857600

REJECTED="key-zero key-0xff key-255 key-0x10000 key-65536 key-wrap-hex key-wrap-dec key-dup key-dup-spelling \
key-word key-zero-padded syscall-dup syscall-dup-spelling sleep-dup sleep-dup-spelling sleep-zero-padded sleep-word \
sleep-wrap-hex sleep-wrap-dec file-open-dup file-read-dup file-write-dup file-seek-dup file-stat-dup file-close-dup \
file-read-zero-padded ticks-dup ticks-dup-spelling ticks-zero-padded ticks-wrap-hex ticks-wrap-dec \
unlink-dup rename-dup mkdir-dup rmdir-dup readdir-dup open-long-dup \
stack-over-boot stack-wrap stack-part-page elf-zero elf-part-page elf-wrap-hex elf-wrap-dec elf-zero-padded budget-zero budget-part-page budget-wrap-hex budget-wrap-dec budget-zero-padded"
echo "config-values: rejected values"
reject key-zero             "$KEY_ERROR"     KEY_UP=0
reject key-0xff             "$KEY_ERROR"     KEY_LEFT=0xFF
reject key-255              "$KEY_ERROR"     KEY_PAGE_DOWN=255
reject key-0x10000          "$KEY_ERROR"     KEY_RIGHT=0x10000
reject key-65536            "$KEY_ERROR"     KEY_END=65536
# 2^64 + 0x200: bash arithmetic wraps it to 0x200, a free key code (dash saturates it).
reject key-wrap-hex         "$KEY_ERROR"     KEY_INSERT=0x10000000000000200
reject key-wrap-dec         "$KEY_ERROR"     KEY_INSERT=18446744073709552128
reject key-dup              "$KEY_ERROR"     KEY_DELETE=0x101
reject key-dup-spelling     "$KEY_ERROR"     KEY_PAGE_UP=257
reject key-word             "$NUMERIC_ERROR" KEY_UP=abc
reject key-zero-padded      "$NUMERIC_ERROR" KEY_UP=0400
reject syscall-dup          "$SYSCALL_ERROR" SYSCALL_PRINTC=9
reject syscall-dup-spelling "$SYSCALL_ERROR" SYSCALL_PRINTC=0xb
reject sleep-dup            "$SYSCALL_ERROR" SYSCALL_SLEEP=11
reject sleep-dup-spelling   "$SYSCALL_ERROR" SYSCALL_SLEEP=0xa
reject sleep-zero-padded    "$NUMERIC_ERROR" SYSCALL_SLEEP=012
reject sleep-word           "$NUMERIC_ERROR" SYSCALL_SLEEP=twelve
# 2^64 + 0x20: bash arithmetic wraps it to 32, a free number (dash saturates it).
reject sleep-wrap-hex       "$SYSCALL_ERROR" SYSCALL_SLEEP=0x10000000000000020
reject sleep-wrap-dec       "$SYSCALL_ERROR" SYSCALL_SLEEP=18446744073709551648
# Each file syscall (13-18) is in the duplicate check: set to a number another syscall has.
reject file-open-dup        "$SYSCALL_ERROR" SYSCALL_FILE_OPEN=12
reject file-read-dup        "$SYSCALL_ERROR" SYSCALL_FILE_READ=0xd
reject file-write-dup       "$SYSCALL_ERROR" SYSCALL_FILE_WRITE=0
reject file-seek-dup        "$SYSCALL_ERROR" SYSCALL_FILE_SEEK=15
reject file-stat-dup        "$SYSCALL_ERROR" SYSCALL_FILE_STAT=18
reject file-close-dup       "$SYSCALL_ERROR" SYSCALL_FILE_CLOSE=0x11
reject file-read-zero-padded "$NUMERIC_ERROR" SYSCALL_FILE_READ=014
reject ticks-dup            "$SYSCALL_ERROR" SYSCALL_GET_TICKS=18
reject ticks-dup-spelling   "$SYSCALL_ERROR" SYSCALL_GET_TICKS=0x12
reject ticks-zero-padded    "$NUMERIC_ERROR" SYSCALL_GET_TICKS=019
# 2^64 + 0x30: bash arithmetic wraps it to 48, a free number (dash saturates it).
reject ticks-wrap-hex       "$SYSCALL_ERROR" SYSCALL_GET_TICKS=0x10000000000000030
reject ticks-wrap-dec       "$SYSCALL_ERROR" SYSCALL_GET_TICKS=18446744073709551664
reject unlink-dup           "$SYSCALL_ERROR" SYSCALL_UNLINK=19
reject rename-dup           "$SYSCALL_ERROR" SYSCALL_RENAME=20
reject mkdir-dup            "$SYSCALL_ERROR" SYSCALL_MKDIR=20
reject rmdir-dup            "$SYSCALL_ERROR" SYSCALL_RMDIR=22
reject readdir-dup          "$SYSCALL_ERROR" SYSCALL_READDIR=20
reject open-long-dup        "$SYSCALL_ERROR" SYSCALL_OPEN_LONG=24
reject stack-over-boot      '*** user stack must not overlap the kernel boot stack' USER_STACK_SIZE=0x200000
reject stack-wrap           '*** ELF window and stack boundaries must be page-aligned 32-bit values' USER_STACK_SIZE=0x10000000000004000
reject stack-part-page      '*** ELF window and stack boundaries must be page-aligned 32-bit values' USER_STACK_SIZE=0x4001
ELF_ERROR='*** ELF_FILE_LIMIT_BYTES must be a positive page multiple within 32-bit size range'
reject elf-zero           "$ELF_ERROR"     ELF_FILE_LIMIT_BYTES=0
reject elf-part-page      "$ELF_ERROR"     ELF_FILE_LIMIT_BYTES=8193
reject elf-wrap-hex       "$ELF_ERROR"     ELF_FILE_LIMIT_BYTES=0x10000000000800000
reject elf-wrap-dec       "$ELF_ERROR"     ELF_FILE_LIMIT_BYTES=18446744073717940224
reject elf-zero-padded    "$NUMERIC_ERROR" ELF_FILE_LIMIT_BYTES=010000
BUDGET_ERROR='*** PROCESS_HEAP_LIMIT_BYTES must be a positive page multiple within 32-bit size range'
reject budget-zero        "$BUDGET_ERROR"  PROCESS_HEAP_LIMIT_BYTES=0
reject budget-part-page   "$BUDGET_ERROR"  PROCESS_HEAP_LIMIT_BYTES=8193
reject budget-wrap-hex    "$BUDGET_ERROR"  PROCESS_HEAP_LIMIT_BYTES=0x10000000000800000
reject budget-wrap-dec    "$BUDGET_ERROR"  PROCESS_HEAP_LIMIT_BYTES=18446744073717940224
reject budget-zero-padded "$NUMERIC_ERROR" PROCESS_HEAP_LIMIT_BYTES=010000

echo "config-values: ELF file limit in the shell environment, heap geometry and command-line override"
set_values
if make -s -C "$FIX" build/config/rorthox-config.env > "$FIX/elf-env.log" 2>&1 &&
        grep -qxF 'ELF_FILE_LIMIT_BYTES=8388608' "$FIX/build/config/rorthox-config.env"; then
    echo "PASS elf-env" >> "$RESULTS"
fi
for sh in /bin/sh /bin/bash; do
    log="$FIX/elf-override-$(basename "$sh").log"
    make -s -C "$FIX" -n SHELL="$sh" ELF_FILE_LIMIT_BYTES=4096 build/config/rorthox-config.h > "$log" 2>&1 || true
    grep -qF '*** ELF_FILE_LIMIT_BYTES must be set in config.mk, not on the command line' "$log" &&
        echo "PASS elf-override $sh" >> "$RESULTS"
done
# This geometry is defined in kernel/config.h, not copied into the makefile.
for pair in ELF_FILE_LIMIT_BYTES=104857600 ELF_FILE_LIMIT_BYTES=104861696; do
    set_values "$pair"
    make -s -C "$FIX" build/config/rorthox-config.h > "$FIX/elf-heap.log" 2>&1 || true
    if printf '#include "config.h"\n' | i686-elf-gcc -std=gnu99 -ffreestanding -I "$FIX/build/config" -I kernel -x c -c - -o "$FIX/elf-heap.o" >> "$FIX/elf-heap.log" 2>&1; then
        [ "$pair" = ELF_FILE_LIMIT_BYTES=104857600 ] && echo "PASS elf-heap-max" >> "$RESULTS"
    else
        if [ "$pair" = ELF_FILE_LIMIT_BYTES=104861696 ] &&
                grep -qF 'ELF file limit must be a positive page multiple within the kernel heap' "$FIX/elf-heap.log"; then
            echo "PASS elf-heap-over" >> "$RESULTS"
        fi
    fi
done

echo "config-values: process budget in the shell environment, heap geometry and command-line override"
set_values
if make -s -C "$FIX" build/config/rorthox-config.env > "$FIX/budget-env.log" 2>&1 &&
        grep -qxF 'PROCESS_HEAP_LIMIT_BYTES=8388608' "$FIX/build/config/rorthox-config.env"; then
    echo "PASS budget-env" >> "$RESULTS"
fi
for sh in /bin/sh /bin/bash; do
    log="$FIX/budget-override-$(basename "$sh").log"
    make -s -C "$FIX" -n SHELL="$sh" PROCESS_HEAP_LIMIT_BYTES=4096 build/config/rorthox-config.h > "$log" 2>&1 || true
    grep -qF '*** PROCESS_HEAP_LIMIT_BYTES must be set in config.mk, not on the command line' "$log" &&
        echo "PASS budget-override $sh" >> "$RESULTS"
done
for pair in PROCESS_HEAP_LIMIT_BYTES=104857600 PROCESS_HEAP_LIMIT_BYTES=104861696; do
    set_values "$pair"
    make -s -C "$FIX" build/config/rorthox-config.h > "$FIX/budget-heap.log" 2>&1 || true
    if printf '#include "config.h"\n' | i686-elf-gcc -std=gnu99 -ffreestanding -I "$FIX/build/config" -I kernel -x c -c - -o "$FIX/budget-heap.o" >> "$FIX/budget-heap.log" 2>&1; then
        [ "$pair" = PROCESS_HEAP_LIMIT_BYTES=104857600 ] && echo "PASS budget-heap-max" >> "$RESULTS"
    else
        if [ "$pair" = PROCESS_HEAP_LIMIT_BYTES=104861696 ] &&
                grep -qF 'process heap limit must be a positive page multiple within the kernel heap' "$FIX/budget-heap.log"; then
            echo "PASS budget-heap-over" >> "$RESULTS"
        fi
    fi
done

echo "config-values: syscall 12 (sleep) in the NASM include, on the command line and past the command table"
# The stdlib's sleep wrapper takes its number from the NASM include.
set_values
if make -s -C "$FIX" build/config/rorthox-config.inc > "$FIX/sleep-nasm.log" 2>&1 &&
        grep -qxF '%define SYSCALL_SLEEP 12' "$FIX/build/config/rorthox-config.inc"; then
    echo "PASS sleep-nasm" >> "$RESULTS"
fi
for sh in /bin/sh /bin/bash; do
    log="$FIX/sleep-override-$(basename "$sh").log"
    make -s -C "$FIX" -n SHELL="$sh" SYSCALL_SLEEP=12 build/config/rorthox-config.h > "$log" 2>&1 || true
    grep -qF '*** SYSCALL_SLEEP must be set in config.mk, not on the command line' "$log" &&
        echo "PASS sleep-override $sh" >> "$RESULTS"
done
# make accepts any distinct number; the kernel's range check refuses one past its command table.
# range_case <tag> <value> ok|error [key]: the kernel's isr80h.h compiled against that header
# (key SYSCALL_SLEEP unless given).
range_case() {
    local tag="$1" got key="${4:-SYSCALL_SLEEP}"
    set_values "$key=$2" && make -s -C "$FIX" build/config/rorthox-config.h > "$FIX/$tag.log" 2>&1 || {
        echo "  $tag: no header"; return; }
    printf '#include "isr80h/isr80h.h"\nint range_fixture;\n' > "$FIX/$tag.c"
    if i686-elf-gcc -std=gnu99 -ffreestanding -I "$FIX/build/config" -I kernel -c "$FIX/$tag.c" -o "$FIX/$tag.o" \
            >> "$FIX/$tag.log" 2>&1; then got=ok; else got=error; fi
    echo "  $key = $2: isr80h.h $got"
    if [ "$got" = "$3" ] && { [ "$got" = ok ] || grep -qF 'syscall outside command table' "$FIX/$tag.log"; }; then
        echo "PASS $tag" >> "$RESULTS"
    fi
}
range_case sleep-range-last 1023 ok
range_case sleep-range-past 1024 error
range_case ticks-range-past 1024 error SYSCALL_GET_TICKS

echo "config-values: file syscalls 13-18, ticks (19), unlink (20), rename (21), mkdir (22), rmdir (23), readdir (24) and open-long (25) in the C header and the NASM include, and on the command line"
FILE_SYSCALLS="SYSCALL_FILE_OPEN=13 SYSCALL_FILE_READ=14 SYSCALL_FILE_WRITE=15 SYSCALL_FILE_SEEK=16 SYSCALL_FILE_STAT=17 SYSCALL_FILE_CLOSE=18"
TICKS_SYSCALL="SYSCALL_GET_TICKS=19"
FS_SYSCALLS="SYSCALL_UNLINK=20 SYSCALL_RENAME=21 SYSCALL_MKDIR=22 SYSCALL_RMDIR=23 SYSCALL_READDIR=24 SYSCALL_OPEN_LONG=25"
set_values
make -s -C "$FIX" build/config/rorthox-config.h build/config/rorthox-config.inc > "$FIX/file-emit.log" 2>&1 || true
for pair in $FILE_SYSCALLS $TICKS_SYSCALL $FS_SYSCALLS; do
    key="${pair%%=*}" value="${pair#*=}"
    grep -qxF "#define $key $value" "$FIX/build/config/rorthox-config.h" && echo "PASS $key header" >> "$RESULTS"
    grep -qxF "%define $key $value" "$FIX/build/config/rorthox-config.inc" && echo "PASS $key nasm" >> "$RESULTS"
    log="$FIX/$key-override.log"
    make -s -C "$FIX" -n "$pair" build/config/rorthox-config.h > "$log" 2>&1 || true
    grep -qF "*** $key must be set in config.mk, not on the command line" "$log" && echo "PASS $key override" >> "$RESULTS"
done

for t in $ACCEPTED; do
    check "$t: parsed with /bin/sh"     "$RESULTS" "PASS $t parsed /bin/sh" line
    check "$t: parsed with /bin/bash"   "$RESULTS" "PASS $t parsed /bin/bash" line
    check "$t: header line written"     "$RESULTS" "PASS $t emitted" line
done
for t in $REJECTED; do
    check "$t: rejected with /bin/sh"   "$RESULTS" "PASS $t rejected /bin/sh" line
    check "$t: rejected with /bin/bash" "$RESULTS" "PASS $t rejected /bin/bash" line
done
check "process budget: shell value" "$RESULTS" "PASS budget-env" line
check "process budget: override rejected by sh" "$RESULTS" "PASS budget-override /bin/sh" line
check "process budget: override rejected by bash" "$RESULTS" "PASS budget-override /bin/bash" line
check "process budget: heap maximum compiles" "$RESULTS" "PASS budget-heap-max" line
check "process budget: above heap rejected by C" "$RESULTS" "PASS budget-heap-over" line
check "ELF limit: shell value" "$RESULTS" "PASS elf-env" line
check "ELF limit: override rejected by sh" "$RESULTS" "PASS elf-override /bin/sh" line
check "ELF limit: override rejected by bash" "$RESULTS" "PASS elf-override /bin/bash" line
check "ELF limit: heap maximum compiles" "$RESULTS" "PASS elf-heap-max" line
check "ELF limit: above heap rejected by C" "$RESULTS" "PASS elf-heap-over" line
check "sleep: %define SYSCALL_SLEEP 12 in the NASM include" "$RESULTS" "PASS sleep-nasm" line
check "sleep: command-line value refused (/bin/sh)"         "$RESULTS" "PASS sleep-override /bin/sh" line
check "sleep: command-line value refused (/bin/bash)"       "$RESULTS" "PASS sleep-override /bin/bash" line
check "sleep: 1023, the last command slot, compiles"        "$RESULTS" "PASS sleep-range-last" line
check "sleep: 1024 stops at the command table range check"  "$RESULTS" "PASS sleep-range-past" line
check "ticks: 1024 stops at the command table range check"  "$RESULTS" "PASS ticks-range-past" line
for pair in $FILE_SYSCALLS $TICKS_SYSCALL $FS_SYSCALLS; do
    key="${pair%%=*}"
    check "$key: ${pair#*=} in the C header"         "$RESULTS" "PASS $key header" line
    check "$key: ${pair#*=} in the NASM include"      "$RESULTS" "PASS $key nasm" line
    check "$key: command-line value refused"          "$RESULTS" "PASS $key override" line
done
if [ "$failures" -ne 0 ]; then
    echo "config-values: $failures check(s) failed" >&2
    exit 1
fi
echo "config-values: all checks passed"
