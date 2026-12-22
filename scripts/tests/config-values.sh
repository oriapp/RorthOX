#!/usr/bin/env bash
#
# Fixed values in config.mk: key codes, user stack, ELF file limit and process heap
# limit. Build checks only, no QEMU. A copy of Makefile and config.mk gets each value:
#   accepted   make parses it with /bin/sh and with bash, and the rorthox-config.h it writes has the
#              define (the header make writes is the interface; config.mk's own text is not read)
#   rejected   make stops with both shells at an error of the Makefile that names the key, or the
#              kind of value (key, numeric, stack): key codes outside 0x100-0xFFFF, duplicate keys
#              (however spelled), zero-padded or non-numeric values, a value that wraps at 64 bits,
#              a stack over the boot stack, limits that
#              aren't a positive page multiple
#   emitted    the kernel's C builds with a limit at the largest 32-bit page multiple (the heap
#              itself is sized from the memory map at boot)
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
accept stack-at-boot      "#define USER_PROGRAM_STACK_SIZE 0x1FF000" USER_STACK_SIZE=0x1FF000
accept elf-hex            "#define ELF_FILE_LIMIT_BYTES 0x800000"   ELF_FILE_LIMIT_BYTES=0x800000
accept budget-hex         "#define PROCESS_HEAP_LIMIT_BYTES 0x800000" PROCESS_HEAP_LIMIT_BYTES=0x800000
same_as_build() {   # an unmodified copy writes the files the build wrote
    config_set || return 1
    mkdir -p "$CFG/build"
    if [ -f build/.config ]; then cp build/.config "$CFG/build/.config"; fi
    make -s -C "$CFG" build/config/rorthox-config.h build/config/rorthox-config.inc build/config/rorthox-config.env \
        > "$CFG/emit.log" 2>&1 || return 1
    local f
    for f in h inc env; do cmp -s "$CFG/build/config/rorthox-config.$f" "build/config/rorthox-config.$f" || return 1; done
}
check_that "an unmodified copy writes the header, include and environment the build wrote" same_as_build

echo "config-values: rejected values"
# 2^64 + 0x200: bash arithmetic wraps it into a free key code (dash saturates).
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
reject stack-over-boot      stack   USER_STACK_SIZE=0x200000
reject stack-wrap           stack   USER_STACK_SIZE=0x10000000000004000
reject stack-part-page      stack   USER_STACK_SIZE=0x4001
reject boot-stack-zero      stack   KERNEL_BOOT_STACK_SIZE=0
reject boot-stack-part-page stack   KERNEL_BOOT_STACK_SIZE=4097
reject boot-stack-over-top  stack   KERNEL_BOOT_STACK_SIZE=0x201000
for key in ELF_FILE_LIMIT_BYTES PROCESS_HEAP_LIMIT_BYTES; do
    reject "$key zero"            $key $key=0
    reject "$key part of a page"  $key $key=8193
    reject "$key wraps (hex)"     $key $key=0x10000000000800000
    reject "$key wraps (decimal)" $key $key=18446744073717940224
    reject "$key zero-padded"     numeric $key=010000
done

echo "config-values: command line, written files and the kernel's own range checks"
for key in ELF_FILE_LIMIT_BYTES PROCESS_HEAP_LIMIT_BYTES; do
    check_that "$key on the make command line is refused" config_refuse_override $key 4096
done
for key in CONFIG_DEBUGCON CONFIG_TEST_HOOKS CONFIG_SERIAL CONFIG_KLOG_DEBUG CONFIG_HEAP_CHECKS; do
    check_that "$key cannot be overridden" config_refuse_override "$key" 0
done
check_that "SYSCALL_OPTIONS cannot be overridden" config_refuse_override SYSCALL_OPTIONS --enabled=TEST_HOOKS
check_that "PROFILES cannot be overridden" config_refuse_override PROFILES release
check_that "a known PROFILE is accepted in the same fixture" bash -c "cd \"$CFG\" && make -s PROFILE=debug -n out/debug/build/config/rorthox-config.h > profile.log 2>&1"
check_that "make test refuses a release PROFILE in the environment" bash -c "cd \"$CFG\" && ! PROFILE=release make -s -n test > profile.log 2>&1 && grep -q 'require PROFILE=test' profile.log"
check_that "an unknown PROFILE is refused" bash -c "cd \"$CFG\" && ! make -s PROFILE=unknown -n all > profile.log 2>&1 && grep -q 'unknown PROFILE' profile.log"
# c_build <source> <NAME=value>...: the kernel's C built against the header make writes from those values (99 = no header).
c_build() {
    local src="$1"
    shift
    config_set "$@" && make -s -C "$CFG" build/config/rorthox-config.h > "$CFG/emit.log" 2>&1 || return 99
    printf '%s\n' "$src" | i686-elf-gcc -std=gnu99 -ffreestanding -I "$CFG/build/config" -I kernel -I kernel/arch/i686 -I kernel/arch/i686/task -I kernel/arch/x86 -I kernel/arch/i686/include -x c -c - \
        -o "$CFG/c.o" > "$CFG/c.log" 2>&1
}
compiles() { c_build "$@"; }
# The limits come from the kernel's own headers, read through the preprocessor.
define() { printf '#include "isr80h/isr80h.h"\n' | i686-elf-gcc -E -dM -std=gnu99 -ffreestanding -I build/config -I kernel -I kernel/arch/i686 -I kernel/arch/i686/task -I kernel/arch/x86 -I kernel/arch/i686/include -x c - |
    awk -v n="$1" '$2 == n { $1 = $2 = ""; print }'; }
block=$(( $(define RORTHOX_HEAP_BLOCK_SIZE) ))
for key in ELF_FILE_LIMIT_BYTES PROCESS_HEAP_LIMIT_BYTES; do
    check_that "$key at the largest 32-bit page multiple compiles" compiles '#include "config.h"' "$key=$((0x100000000 - block))"
done

tap_end config-values
