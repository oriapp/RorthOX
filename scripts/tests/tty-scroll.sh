#!/usr/bin/env bash
#
# The terminal uses all 25 rows of the VGA text screen and scrolls: when output reaches the end
# of the last row, every row moves up one (character and colour), the last row is cleared to
# spaces, and output goes on there. Nothing is written past the 80 x 25 page (K7: rows grew
# without limit and output went on below the screen, through the rest of video memory).
#
# 1. Host check (scripts/tests/host/tty-screen.c, group "scroll"): the real kernel/arch/i686/tty.c
#    built with the host C compiler on a VGA page mapped at 0xB8000 with unmapped pages around it:
#    print, printc, terminal_writechar and kernel printf (literal text, newlines, %i, an unknown
#    format character) through many scrolls, colours moving with the text, terminal_putchar off
#    the screen, and 4000 mixed calls, compared cell by cell with a model.
# 2. QEMU: copy bin/os.bin, add programs/ttytest to the copy only, boot, run "ttytest.elf scroll".
#    The program writes "# ready ttytest" to the debug log when it has printed a phase and waits
#    for a key; the screen is read there (once the shell has printed its prompt too), so nothing is
#    being printed. Each key starts one phase: 64 numbered lines and an end marker without a
#    newline, then 40 blocks of exactly 80 characters (no newlines) and an end marker. After each
#    phase the 4000-byte VGA page (raw characters and colours) must be exactly the last 24 lines
#    (or blocks), the end marker on row 24, every other cell a white-on-black space, and the video
#    memory right after the page (0xB8FA0-0xBBFFF) must not have changed.
#    The program must end with status 0 and the shell must still start a program afterwards.
# bin/os.bin must not change.
#
# Needs python3. Env: HOST_CC=cc   BOOT_TIMEOUT=60 (seconds to wait for the shell)
#      RUN_TIMEOUT=30 (for each step)

set -euo pipefail
cd "$(dirname "$0")/../.."
HOST_CC="${HOST_CC:-cc}"
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-30}"
. ./scripts/qemu-lib.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/tty-scroll
PROGRAM=programs/ttytest/build/ttytest.elf
mkdir -p "$OUT"
# Remove the last run's results, so the checks below only see this run.
rm -f "$OUT"/host-* "$OUT"/*.txt "$OUT"/*.bin "$OUT"/screen.ppm "$OUT"/debugcon.log "$OUT"/monitor.log
[ -f bin/os.bin ] && [ -f "$PROGRAM" ] || { echo "tty-scroll: run 'make all' first" >&2; exit 1; }
hash_before=$(sha256sum bin/os.bin | cut -d' ' -f1)

echo "tty-scroll: host check of terminal scrolling"
host_status="not built"
if "$HOST_CC" -std=gnu99 -g -O0 -fno-builtin -no-pie -fno-pie -w \
        -I kernel -I build/config -I scripts/tests/host \
        scripts/tests/host/tty-screen.c kernel/string/string.c kernel/memory/memory.c \
        -o "$OUT/host-check" > "$OUT/host-build.log" 2>&1; then
    if "$OUT/host-check" scroll > "$OUT/host-check.log" 2>&1; then host_status=0; else host_status=$?; fi
    sed 's/^/  /' "$OUT/host-check.log"
else
    echo "  host build failed, see $OUT/host-build.log"
    head -n 10 "$OUT/host-build.log" | sed 's/^/  /' || true
fi
echo "exit=$host_status" > "$OUT/host-status.txt"
check "host check built and exited with status 0"   "$OUT/host-status.txt" "exit=0" line
check "host check: every scroll case passed"        "$OUT/host-check.log"  "tty-screen scroll host check: 0 of 9 cases failed" line

# The video memory after the visible page (0xB8FA0) up to 0xBC000: nothing may be written there.
ABOVE_BYTES=$((0xbc000 - 0xb8fa0))

# video <n>: the page as page<n>.bin and the memory after it as above<n>.bin, as they are now.
video() {
    rm -f "$OUT/video$1.bin"
    qemu_cmd "pmemsave 0xb8000 $((4000 + ABOVE_BYTES)) \"$OUT/video$1.bin\""
    wait_file "$OUT/video$1.bin" $((4000 + ABOVE_BYTES)) &&
        head -c 4000 "$OUT/video$1.bin" > "$OUT/page$1.bin" && tail -c +4001 "$OUT/video$1.bin" > "$OUT/above$1.bin"
}

# expected_page <phase>: the page after phase 1 (lines 41-64 and their end marker) or 2 (blocks 17-40 and theirs),
# built the way ttytest builds them: raw bytes, white on black.
expected_page() {
    python3 -B - "$1" << 'PY'
import sys


def scroll_line(n):
    s = "scroll line %02d " % n
    return s + "".join(chr(ord("a") + (n + i) % 26) for i in range(len(s), 20 + (7 * n) % 50))


def wrap_block(n):
    s = "wrap block %02d " % n
    return s + "".join(chr(ord("A") + (n + i) % 26) for i in range(len(s), 80))


if sys.argv[1] == "1":
    rows = [scroll_line(n) for n in range(41, 65)] + ["ttytest scroll: lines end"]
else:
    rows = [wrap_block(n) for n in range(17, 41)] + ["ttytest scroll: wrap end"]
sys.stdout.buffer.write(b"".join(bytes([ord(c), 0x0F]) for t in rows for c in t.ljust(80)))
PY
}

# page_is <phase>: page<phase>.bin is exactly the expected page; says which cells are not.
page_is() {
    expected_page "$1" > "$OUT/expected$1.bin"
    cmp -s "$OUT/page$1.bin" "$OUT/expected$1.bin" && return 0
    echo "    cells that differ (row * 80 + column): $(vga_changed "$OUT/page$1.bin" "$OUT/expected$1.bin" | head -n 6 | tr '\n' ' ')"
    return 1
}

IMG="$OUT/tty-scroll.bin"
cp bin/os.bin "$IMG"
mcopy -i "$IMG" "$PROGRAM" ::

echo "tty-scroll: run ttytest.elf scroll"
qemu_start "$IMG" "$OUT"
phases=0
if wait_shell "$BOOT_TIMEOUT"; then
    start_program "ttytest.elf scroll"
    if wait_ready ttytest 1 "$RUN_TIMEOUT" && video 0; then
        for phase in 1 2; do
            qemu_cmd "sendkey a"
            wait_ready ttytest $((phase + 1)) "$RUN_TIMEOUT" && video "$phase" || break
            phases=$phase
        done
        qemu_cmd "sendkey a"
    fi
    end_program "$RUN_TIMEOUT" || true
    status="${Q_STATUS:-}"
    run_program "blank.elf" "$RUN_TIMEOUT" || true
fi
qemu_stop || true
check "no kernel panic (debug log)" "$Q_LOG" "$Q_PANIC" absent
check_that "both phases were read" test "$phases" = 2
if [ "$phases" = 2 ]; then
    check_that "lines: rows 0-23 are lines 41-64, row 24 the end marker, the rest cleared" page_is 1
    check_that "lines: nothing written after the page" cmp -s "$OUT/above0.bin" "$OUT/above1.bin"
    check_that "blocks: rows 0-23 are blocks 17-40, row 24 the end marker, the rest cleared" page_is 2
    check_that "blocks: nothing written after the page" cmp -s "$OUT/above0.bin" "$OUT/above2.bin"
fi
check_that "ttytest ended with status 0" test "${status:-}" = 0
check_that "the shell still starts a program afterwards" test "${Q_STATUS:-}" = 0

[ "$(sha256sum bin/os.bin | cut -d' ' -f1)" = "$hash_before" ] && echo unchanged > "$OUT/image.txt" || echo changed > "$OUT/image.txt"
check "bin/os.bin not changed by the test"  "$OUT/image.txt"  "unchanged" line
finish tty-scroll
