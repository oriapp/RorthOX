#!/usr/bin/env bash
#
# The panic screen shows the reason (K32): PANIC(msg, file, line) prints "Reason: <msg>" and
# "at <file>:<line>" where the screen had the placeholder "Reason: Reason!", draws all of the
# screen white on red with nothing below those two rows. It turns interrupts off
# first, uses no heap, writes the debugcon line "[PANIC]: <msg> at <file>:<line>" without building it
# in a fixed buffer, and halts.
#
# Host check only (scripts/tests/host/panic-screen.c): the real panic_screen.c, tty.c, console.c and string.c, built
# with the host C compiler and AddressSanitizer, on a VGA page at 0xB8000 with unmapped pages
# around it. Cases:
#   basic           message, file and line: the reason and location rows, and the
#                   debugcon line
#   newline         the boot panic "Failed to load shell.elf\n" (the newline shows as a space)
#   empty           empty message and file
#   format          a message and file with % sequences show as they are
#   control         newline, return, backspace, tab, ESC in the message and file show as spaces and
#                   don't move the text to other rows
#   lines           INT_MAX, INT_MIN and -1 as the line
#   fit             the longest message (71) and file (64, with an 11-character line) that fit
#   long            longer messages and files are cut to one row each, and nothing follows them;
#                   debugcon has both fields, at most 1023 characters of each
#   null            NULL message or file: fixed text
#   debug_overflow  a 999-character message with a 1000-character file (overflowed the old
#                   1024-byte debug buffer)
# Every case: IRQ_OFF before any output, PAUSE reached once, PANIC never returns, no kmalloc/
# kzalloc/kfree, no itoa or strcat, nothing written after the screen.
# The QEMU side is in panic.sh and kernel-exceptions.sh.
#
# Env: HOST_CC=cc

set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh

host_begin panic-screen
CFLAGS=(-std=gnu99 -g -O0 -fno-builtin -no-pie -fno-pie -w -fsanitize=address -fno-omit-frame-pointer
        -Dsnprintf=kernel_snprintf -Dsprintf=kernel_sprintf -Dvsnprintf=kernel_vsnprintf
        -Dvsprintf=kernel_vsprintf -Ditoa_hex=kernel_itoa_hex
        -I kernel -I kernel/arch/i686 -I kernel/arch/i686/task -I kernel/arch/x86 -I kernel/arch/i686/include -I build/config -I scripts/tests/host)

# Several objects with their own defines, so it can't go through host_check.
build() {
    "$HOST_CC" "${CFLAGS[@]}" -Ditoa=panic_itoa -Dstrcat=panic_strcat -c kernel/arch/x86/panic_screen.c -o "$OUT/panic_screen.o" &&
    # tty.c has its own printf and vprintf: renamed, so the check keeps the C library's printf.
    "$HOST_CC" "${CFLAGS[@]}" -Dprintf=kernel_printf -Dvprintf=kernel_vprintf -c kernel/arch/x86/tty.c -o "$OUT/tty.o" &&
    "$HOST_CC" "${CFLAGS[@]}" -c kernel/arch/x86/console.c -o "$OUT/console.o" &&
    "$HOST_CC" "${CFLAGS[@]}" -c kernel/string/string.c -o "$OUT/string.o" &&
    "$HOST_CC" "${CFLAGS[@]}" -c kernel/memory/memory.c -o "$OUT/memory.o" &&
    "$HOST_CC" "${CFLAGS[@]}" -c scripts/tests/host/panic-screen.c -o "$OUT/panic-screen.o" &&
    "$HOST_CC" "${CFLAGS[@]}" "$OUT/panic-screen.o" "$OUT/panic_screen.o" "$OUT/tty.o" "$OUT/console.o" "$OUT/string.o" "$OUT/memory.o" \
        -o "$OUT/host-panic-screen"
}
build > "$OUT/host-panic-screen-build.log" 2>&1 || { echo "  host build failed, see $OUT/host-panic-screen-build.log"; head -n 20 "$OUT/host-panic-screen-build.log"; }
host_run panic-screen
check "host panic-screen built and exited with status 0" "$OUT/host-panic-screen-status.txt" "exit=0" line
check "no AddressSanitizer report" "$HOST_LOG" "AddressSanitizer" absent
for c in basic newline empty format control lines fit long null debug_overflow; do
    check "$c" "$HOST_LOG" "PASS $c" line
done
check "every case ran and passed" "$HOST_LOG" "panic-screen host check: 0 of 10 cases failed" line
host_end
