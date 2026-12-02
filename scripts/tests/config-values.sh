#!/usr/bin/env bash
#
# The values in config.mk: key codes, syscall numbers, user stack, ELF file limit and process heap
# limit. Build checks only, no QEMU. A copy of Makefile and config.mk gets each value:
#   accepted   make parses it with /bin/sh and with bash, and the rorthox-config.h it writes has the
#              define (the header make writes is the interface; config.mk's own text is not read)
#   rejected   make stops with both shells at an error of the Makefile that names the key, or the
#              kind of value (key, syscall, numeric, stack): key codes outside 0x100-0xFFFF, two keys
#              or two syscalls with one number (however spelled), zero-padded or non-numeric values,
#              values that wrap at 64 bits into a free number, a stack over the boot stack, limits that
#              aren't a positive page multiple
#   emitted    every syscall number is in the C header and the NASM include, in the duplicate check, and
#              is refused on the make command line; the kernel's C refuses a number past its command
#              table, and a limit above the kernel heap
# Needs the cross compiler and the outputs of 'make all'.

set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh   # check_that
OUT=${RORTHOX_TEST_ROOT:-build/tests}/config-values
rm -rf "$OUT"
mkdir -p "$OUT"
. ./scripts/tests/lib/config-fixture.sh

echo "config-values: accepted values"
accept key-low            "#define RORTHOX_KEY_UP 0x100"            KEY_UP=0x100
accept key-high           "#define RORTHOX_KEY_DOWN 65535"          KEY_DOWN=65535
accept key-padded-hex     "#define RORTHOX_KEY_HOME 0x0200"         KEY_HOME=0x0200
accept syscalls-reordered "#define SYSCALL_TERMINAL_MOVE_CURSOR 0"  SYSCALL_TERMINAL_MOVE_CURSOR=0 SYSCALL_SUM=11
accept sleep-reordered    "#define SYSCALL_SLEEP 0"                 SYSCALL_SLEEP=0 SYSCALL_SUM=12
accept ticks-reordered    "#define SYSCALL_GET_TICKS 0"             SYSCALL_GET_TICKS=0 SYSCALL_SUM=19
accept stack-at-boot      "#define USER_PROGRAM_STACK_SIZE 0x1FF000" USER_STACK_SIZE=0x1FF000
accept elf-hex            "#define ELF_FILE_LIMIT_BYTES 0x800000"   ELF_FILE_LIMIT_BYTES=0x800000
accept budget-hex         "#define PROCESS_HEAP_LIMIT_BYTES 0x800000" PROCESS_HEAP_LIMIT_BYTES=0x800000
same_as_build() {   # an unmodified copy writes the files the build wrote
    config_set || return 1
    make -s -C "$CFG" build/config/rorthox-config.h build/config/rorthox-config.inc build/config/rorthox-config.env \
        > "$CFG/emit.log" 2>&1 || return 1
    local f
    for f in h inc env; do cmp -s "$CFG/build/config/rorthox-config.$f" "build/config/rorthox-config.$f" || return 1; done
}
check_that "an unmodified copy writes the header, include and environment the build wrote" same_as_build

echo "config-values: rejected values"
# 2^64 + 0x200 and 2^64 + 0x20: bash arithmetic wraps them into a free key code or syscall number (dash saturates).
reject key-zero             key     KEY_UP=0
reject key-0xff             key     KEY_LEFT=0xFF
reject key-255              key     KEY_PAGE_DOWN=255
reject key-0x10000          key     KEY_RIGHT=0x10000
reject key-65536            key     KEY_END=65536
reject key-wrap-hex         key     KEY_INSERT=0x10000000000000200
reject key-wrap-dec         key     KEY_INSERT=18446744073709552128
reject key-dup              key     KEY_DELETE=0x101
reject key-dup-spelling     key     KEY_PAGE_UP=257
reject key-word             numeric KEY_UP=abc
reject key-zero-padded      numeric KEY_UP=0400
reject syscall-dup          syscall SYSCALL_PRINTC=9
reject syscall-dup-spelling syscall SYSCALL_PRINTC=0xb
reject sleep-dup            syscall SYSCALL_SLEEP=11
reject sleep-dup-spelling   syscall SYSCALL_SLEEP=0xa
reject sleep-zero-padded    numeric SYSCALL_SLEEP=012
reject sleep-word           numeric SYSCALL_SLEEP=twelve
reject sleep-wrap-hex       syscall SYSCALL_SLEEP=0x10000000000000020
reject sleep-wrap-dec       syscall SYSCALL_SLEEP=18446744073709551648
reject ticks-zero-padded    numeric SYSCALL_GET_TICKS=019
reject ticks-wrap-hex       syscall SYSCALL_GET_TICKS=0x10000000000000030
reject ticks-wrap-dec       syscall SYSCALL_GET_TICKS=18446744073709551664
reject file-read-zero-padded numeric SYSCALL_FILE_READ=014
# Every syscall after 12 is in the duplicate check: set to a number another syscall has (also spelled in hex).
for pair in SYSCALL_FILE_OPEN=12 SYSCALL_FILE_READ=0xd SYSCALL_FILE_WRITE=0 SYSCALL_FILE_SEEK=15 SYSCALL_FILE_STAT=18 \
            SYSCALL_FILE_CLOSE=0x11 SYSCALL_GET_TICKS=18 SYSCALL_GET_TICKS=0x12 SYSCALL_UNLINK=19 SYSCALL_RENAME=20 \
            SYSCALL_MKDIR=20 SYSCALL_RMDIR=22 SYSCALL_READDIR=20 SYSCALL_OPEN_LONG=24 SYSCALL_DEBUG_WRITE=25 \
            SYSCALL_DEBUG_EXIT=26; do
    reject "duplicate $pair" syscall "$pair"
done
reject stack-over-boot      stack   USER_STACK_SIZE=0x200000
reject stack-wrap           stack   USER_STACK_SIZE=0x10000000000004000
reject stack-part-page      stack   USER_STACK_SIZE=0x4001
for key in ELF_FILE_LIMIT_BYTES PROCESS_HEAP_LIMIT_BYTES; do
    reject "$key zero"            $key $key=0
    reject "$key part of a page"  $key $key=8193
    reject "$key wraps (hex)"     $key $key=0x10000000000800000
    reject "$key wraps (decimal)" $key $key=18446744073717940224
    reject "$key zero-padded"     numeric $key=010000
done

echo "config-values: command line, written files and the kernel's own range checks"
for key in ELF_FILE_LIMIT_BYTES PROCESS_HEAP_LIMIT_BYTES SYSCALL_SLEEP; do
    check_that "$key on the make command line is refused" config_refuse_override $key 4096
done
# The syscalls are in the C header and the NASM include (the stdlib's wrappers take their number from it).
numbers="SYSCALL_SLEEP=12 SYSCALL_FILE_OPEN=13 SYSCALL_FILE_READ=14 SYSCALL_FILE_WRITE=15 SYSCALL_FILE_SEEK=16
         SYSCALL_FILE_STAT=17 SYSCALL_FILE_CLOSE=18 SYSCALL_GET_TICKS=19 SYSCALL_UNLINK=20 SYSCALL_RENAME=21
         SYSCALL_MKDIR=22 SYSCALL_RMDIR=23 SYSCALL_READDIR=24 SYSCALL_OPEN_LONG=25 SYSCALL_DEBUG_WRITE=26
         SYSCALL_DEBUG_EXIT=27"
written_has() {   # <file> <line>
    config_set && make -s -C "$CFG" "build/config/$1" > "$CFG/emit.log" 2>&1 && grep -qxF -- "$2" "$CFG/build/config/$1"
}
for pair in $numbers; do
    key="${pair%%=*}" value="${pair#*=}"
    check_that "$key = $value in the C header"   written_has rorthox-config.h "#define $key $value"
    check_that "$key = $value in the NASM include" written_has rorthox-config.inc "%define $key $value"
    [ "$key" = SYSCALL_SLEEP ] || check_that "$key on the make command line is refused" config_refuse_override "$key" "$value"
done

# c_build <source> <NAME=value>...: the kernel's C built against the header make writes from those values (99 = no header).
c_build() {
    local src="$1"
    shift
    config_set "$@" && make -s -C "$CFG" build/config/rorthox-config.h > "$CFG/emit.log" 2>&1 || return 99
    printf '%s\n' "$src" | i686-elf-gcc -std=gnu99 -ffreestanding -I "$CFG/build/config" -I kernel -x c -c - \
        -o "$CFG/c.o" > "$CFG/c.log" 2>&1
}
compiles() { c_build "$@"; }
refused_by_c() {
    local rc=0
    c_build "$@" || rc=$?
    [ "$rc" -ne 0 ] && [ "$rc" -ne 99 ]
}
# The limits come from the kernel's own headers, read through the preprocessor.
define() { printf '#include "isr80h/isr80h.h"\n' | i686-elf-gcc -E -dM -std=gnu99 -ffreestanding -I build/config -I kernel -x c - |
    awk -v n="$1" '$2 == n { $1 = $2 = ""; print }'; }
heap=$(( $(define RORTHOX_HEAP_SIZE_BYTES) ))
block=$(( $(define RORTHOX_HEAP_BLOCK_SIZE) ))
commands=$(( $(define RORTHOX_MAX_ISR80H_COMMANDS) ))
for key in ELF_FILE_LIMIT_BYTES PROCESS_HEAP_LIMIT_BYTES; do
    check_that "$key up to the kernel heap size compiles" compiles '#include "config.h"' "$key=$heap"
    check_that "$key one block above the kernel heap is refused by the kernel's C" refused_by_c '#include "config.h"' "$key=$((heap + block))"
done
for key in SYSCALL_SLEEP SYSCALL_GET_TICKS; do
    check_that "$key = last command slot compiles with isr80h.h" compiles $'#include "isr80h/isr80h.h"\nint range_fixture;' "$key=$((commands - 1))"
    check_that "$key = one past the command table is refused by the kernel's C" refused_by_c $'#include "isr80h/isr80h.h"\nint range_fixture;' "$key=$commands"
done

if [ "$failures" -ne 0 ]; then
    echo "config-values: $failures check(s) failed" >&2
    exit 1
fi
echo "config-values: all checks passed"
