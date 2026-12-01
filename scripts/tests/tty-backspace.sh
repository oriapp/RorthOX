#!/usr/bin/env bash
#
# Backspace at column 0 must go back to the last column of the row above, erase that cell and
# leave the cursor there, so the next character lands on it (K24: the column used to underflow to
# 65535 and the next character went far past the screen).
#
# 1. Host check (scripts/tests/host/tty-screen.c, group "backspace"): the real
#    kernel/arch/i686/tty.c built with the host C compiler, writing to a VGA page mapped at
#    0xB8000 with unmapped pages around it: backspace at (0,0), in a row, at column 0 of a later
#    row, many times across rows, on the last row, and the character after it. Every cell, the
#    row, the column and the VGA cursor are compared with a model.
# 2. QEMU: copy bin/os.bin, add programs/ttytest to the copy only, boot, run "ttytest.elf bs".
#    The screen is the feature here, so it is read (characters and colours) at the program's
#    "# ready ttytest" markers, once the shell has printed its prompt too, when nothing is being
#    printed. A key makes the program print, in one print: a newline, a full row of 80 characters
#    ending in 'Z', a backspace, 'R' and 'N'. 'R' must be in column 79 of the full row, 'N' in
#    column 0 of the row below, everything white on black, and no other cell may have changed.
#    The program must end with status 0 and the shell must still start a program afterwards.
# bin/os.bin must not change.
#
# Env: HOST_CC=cc   BOOT_TIMEOUT=60 (seconds to wait for the shell)
#      RUN_TIMEOUT=30 (for each step)

set -euo pipefail
cd "$(dirname "$0")/../.."
HOST_CC="${HOST_CC:-cc}"
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-30}"
. ./scripts/qemu-lib.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/tty-backspace
PROGRAM=programs/ttytest/build/ttytest.elf
mkdir -p "$OUT"
# Remove the last run's results, so the checks below only see this run.
rm -f "$OUT"/host-* "$OUT"/*.txt "$OUT"/*.bin "$OUT"/screen.ppm "$OUT"/debugcon.log "$OUT"/monitor.log
[ -f bin/os.bin ] && [ -f "$PROGRAM" ] || { echo "tty-backspace: run 'make all' first" >&2; exit 1; }
hash_before=$(sha256sum bin/os.bin | cut -d' ' -f1)

echo "tty-backspace: host check of the terminal backspace"
host_status="not built"
if "$HOST_CC" -std=gnu99 -g -O0 -fno-builtin -no-pie -fno-pie -w \
        -I kernel -I build/config -I scripts/tests/host \
        scripts/tests/host/tty-screen.c kernel/string/string.c kernel/memory/memory.c \
        -o "$OUT/host-check" > "$OUT/host-build.log" 2>&1; then
    if "$OUT/host-check" backspace > "$OUT/host-check.log" 2>&1; then host_status=0; else host_status=$?; fi
    sed 's/^/  /' "$OUT/host-check.log"
else
    echo "  host build failed, see $OUT/host-build.log"
    head -n 10 "$OUT/host-build.log" | sed 's/^/  /' || true
fi
echo "exit=$host_status" > "$OUT/host-status.txt"
check "host check built and exited with status 0"   "$OUT/host-status.txt" "exit=0" line
check "host check: every backspace case passed"     "$OUT/host-check.log"  "tty-screen backspace host check: 0 of 9 cases failed" line

# The helper the screen checks below rely on reports a change in the very first cell, and one report per cell.
head -c 4000 /dev/zero > "$OUT/zero.bin"
{ printf 'A'; head -c 3999 /dev/zero; } > "$OUT/first.bin"
{ printf 'AB'; head -c 2 /dev/zero; printf 'C'; head -c 3995 /dev/zero; } > "$OUT/more.bin"
check_that "vga_changed reports a change in cell 0, one line per cell" test \
    "$(vga_changed "$OUT/zero.bin" "$OUT/first.bin")" = 0 -a \
    "$(vga_changed "$OUT/zero.bin" "$OUT/more.bin" | tr '\n' ' ')" = "0 2 "

# The row ttytest prints: "ttytest-bs-", digits (column i shows i % 10), and 'Z' in column 79 ('R' after the backspace).
row_start="ttytest-bs-"
row=$row_start
for ((i = ${#row_start}; i < 79; i++)); do row+=$((i % 10)); done

IMG="$OUT/tty-backspace.bin"
cp bin/os.bin "$IMG"
mcopy -i "$IMG" "$PROGRAM" ::

echo "tty-backspace: run ttytest.elf bs"
qemu_start "$IMG" "$OUT"
ok=0
if wait_shell "$BOOT_TIMEOUT"; then
    start_program "ttytest.elf bs"
    if wait_ready ttytest 1 "$RUN_TIMEOUT" && screen_dump "$OUT/before.bin"; then
        qemu_cmd "sendkey a"
        wait_ready ttytest 2 "$RUN_TIMEOUT" && screen_dump "$OUT/after.bin" && ok=1
        qemu_cmd "sendkey a"
    fi
    end_program "$RUN_TIMEOUT" || true
    status="${Q_STATUS:-}"
    run_program "blank.elf" "$RUN_TIMEOUT" || true
fi
qemu_stop || true
check "no kernel panic (debug log)" "$Q_LOG" "$Q_PANIC" absent
check_that "the screen was read before and after the row" test "$ok" = 1

# The row where the full row is: the one row of the page that reads it ("ttytest-bs-..." up to column 78).
r=-1 rows=0
if [ "$ok" = 1 ]; then
    for ((i = 0; i < 25; i++)); do
        [ "$(vga_row "$OUT/after.bin" $i | cut -c1-79)" = "$row" ] && { r=$i; rows=$((rows + 1)); }
        [ "$(vga_row "$OUT/before.bin" $i | cut -c1-79)" = "$row" ] && rows=$((rows + 10))
    done
fi
check_that "the full row is on the screen once, and was not there before" test "$rows" = 1 -a "$r" -lt 24
if [ "$rows" = 1 ] && [ "$r" -lt 24 ]; then
    check_that "backspace + R: R replaced Z in column 79, the row is white on black" test \
        "$(vga_cells "$OUT/after.bin" "$r" 0 80)" = "$(vga_expect 0f "${row}R")"
    check_that "the next character starts the row below, in column 0" test \
        "$(vga_cells "$OUT/after.bin" $((r + 1)) 0 1)" = "$(vga_expect 0f N)"
    other=$(vga_changed "$OUT/before.bin" "$OUT/after.bin" |
        awk -v r="$r" '$1 >= r * 80 && $1 < (r + 1) * 80 { next } $1 == (r + 1) * 80 { next } { print }')
    check_that "no other cell changed" test -z "$other"
fi
check_that "ttytest ended with status 0" test "${status:-}" = 0
check_that "the shell still starts a program afterwards" test "${Q_STATUS:-}" = 0

[ "$(sha256sum bin/os.bin | cut -d' ' -f1)" = "$hash_before" ] && echo unchanged > "$OUT/image.txt" || echo changed > "$OUT/image.txt"
check "bin/os.bin not changed by the test"  "$OUT/image.txt"  "unchanged" line
finish tty-backspace
