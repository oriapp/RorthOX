#!/usr/bin/env bash
#
# printc(str, colour) must print str in the given foreground colour (K19: the user wrapper
# passed the string twice, and the kernel copied the second argument as a string and ran atoi()
# on it, so the colour came from the text).
#
# 1. Host check (scripts/tests/host/printc.c): the real syscall handler in kernel/isr80h/io.c with
#    stubbed task stack, string copy and terminal. Colours 0-15 copy the message once (never the
#    colour) and print it in that colour; colours 16, 255, 256, 0x7fffffff, 0x80000000 and
#    0xffffffff give -EINVARG and copy and print nothing; a failing copy gives its error back
#    and prints nothing. The same file's getkey handler returns every key value whole (bytes and
#    the special keys above 255, zero-extended), and the cursor-move handler passes stack item 0
#    once as a signed int and returns the terminal's result, or the read error without calling
#    the terminal.
# 2. QEMU: copy bin/os.bin, add programs/libtest to the copy only, boot, run "libtest.elf printc".
#    The program calls the real printc wrapper with colours 0-15 and with invalid ones, and reports
#    one TAP result per call (0, or -EINVARG for the invalid colours) and one for the registers it
#    gave back (ebx, esi, edi and ebp, cdecl): the plan must match and no result may be "not ok".
#    The colours are the feature, so the screen is read (characters and colours) at the program's
#    "# ready libtest" marker, once the shell has printed its prompt too: one row "lt-c:", "#f" ...
#    "#0" with every "#n" in colour n on black, "|end", the print() text white on black, nothing
#    else on the row (no "X": the refused calls didn't print or move the cursor).
#    The program must end with status 0 and the shell must still start a program afterwards.
# bin/os.bin must not change.
#
# Env: HOST_CC=cc   BOOT_TIMEOUT=60 (seconds to wait for the shell)   RUN_TIMEOUT=30 (for each step)

set -euo pipefail
cd "$(dirname "$0")/../.."
HOST_CC="${HOST_CC:-cc}"
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-30}"
. ./scripts/qemu-lib.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/printc
PROGRAM=programs/libtest/build/libtest.elf
mkdir -p "$OUT"
# Remove the last run's results, so the checks below only see this run.
rm -f "$OUT"/host-* "$OUT"/*.txt "$OUT"/*.bin "$OUT"/screen.ppm "$OUT"/debugcon.log "$OUT"/monitor.log
[ -f bin/os.bin ] && [ -f "$PROGRAM" ] || { echo "printc: run 'make all' first" >&2; exit 1; }
hash_before=$(sha256sum bin/os.bin | cut -d' ' -f1)

echo "printc: host check of the printc syscall handler"
host_status="not built"
if "$HOST_CC" -std=gnu99 -g -O0 -fno-builtin -no-pie -fno-pie -w \
        -I kernel -I build/config -I scripts/tests/host \
        scripts/tests/host/printc.c kernel/string/string.c kernel/memory/memory.c \
        -o "$OUT/host-check" > "$OUT/host-build.log" 2>&1; then
    if "$OUT/host-check" > "$OUT/host-check.log" 2>&1; then host_status=0; else host_status=$?; fi
    sed 's/^/  /' "$OUT/host-check.log" | head -n 40
else
    echo "  host build failed, see $OUT/host-build.log"
    head -n 10 "$OUT/host-build.log" | sed 's/^/  /' || true
fi
echo "exit=$host_status" > "$OUT/host-status.txt"
check "host check built and exited with status 0"  "$OUT/host-status.txt" "exit=0" line
check "host check: getkey cases ran"               "$OUT/host-check.log"  "getkey: every key value comes back whole" line
check "host check: cursor move cases ran"          "$OUT/host-check.log"  "cursor move: item 0 passed once as a signed int, an unreadable item calls nothing" line
check "host check: every handler case passed"      "$OUT/host-check.log"  "printc host check: 0 of 50 cases failed" line

IMG="$OUT/printc.bin"
cp bin/os.bin "$IMG"
mcopy -i "$IMG" "$PROGRAM" ::

echo "printc: run libtest.elf printc"
qemu_start "$IMG" "$OUT"
ok=0
if wait_shell "$BOOT_TIMEOUT"; then
    start_program "libtest.elf printc"
    if wait_ready libtest 1 "$RUN_TIMEOUT"; then
        qemu_cmd "sendkey a"
        wait_ready libtest 2 "$RUN_TIMEOUT" && screen_dump "$OUT/after.bin" && ok=1
        qemu_cmd "sendkey a"
    fi
    end_program "$RUN_TIMEOUT" || true
    status="${Q_STATUS:-}"
    tap_check "printc: every colour result, and the registers, as expected"
    run_program "blank.elf" "$RUN_TIMEOUT" || true
fi
qemu_stop || true
check "no kernel panic (debug log)" "$Q_LOG" "$Q_PANIC" absent
check_that "the screen was read after the colour row" test "$ok" = 1

# The colour row: "lt-c:" (print, white), "#n" in colour n for n = f down to 0, "|end" (print, white).
want=$(vga_expect 0f "lt-c:")
for c in f e d c b a 9 8 7 6 5 4 3 2 1 0; do want+=" $(vga_expect "0$c" "#$c")"; done
want+=" $(vga_expect 0f "|end")"
r=-1 rows=0
if [ "$ok" = 1 ]; then
    for ((i = 0; i < 25; i++)); do
        case "$(vga_row "$OUT/after.bin" $i)" in "lt-c:"*) r=$i; rows=$((rows + 1)) ;; esac
    done
fi
check_that "the colour row is on the screen once" test "$rows" = 1
if [ "$rows" = 1 ]; then
    check_that "#0-#f in colours 0-15, print() text white, nothing else on the row (no X)" test \
        "$(vga_row "$OUT/after.bin" "$r")" = "lt-c:#f#e#d#c#b#a#9#8#7#6#5#4#3#2#1#0|end" -a \
        "$(vga_cells "$OUT/after.bin" "$r" 0 41)" = "$want"
fi
check_that "libtest ended with status 0" test "${status:-}" = 0
check_that "the shell still starts a program afterwards" test "${Q_STATUS:-}" = 0

[ "$(sha256sum bin/os.bin | cut -d' ' -f1)" = "$hash_before" ] && echo unchanged > "$OUT/image.txt" || echo changed > "$OUT/image.txt"
check "bin/os.bin not changed by the test"  "$OUT/image.txt"  "unchanged" line
finish printc
