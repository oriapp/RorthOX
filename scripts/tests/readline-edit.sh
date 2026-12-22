#!/usr/bin/env bash
#
# Line editing: the cursor syscall (11) and the user library's readline with the arrow keys,
# Home, End, Delete and Backspace in the middle of a line.
#
# 1. Host check (scripts/tests/host/tty-screen.c, group "cursor"): the real kernel tty's
#    terminal_move_cursor() on a VGA page at 0xB8000. A move changes no cell, sets the row,
#    the column and the CRT cursor; a move off the page (also INT_MIN/INT_MAX) gives -EINVARG
#    and changes nothing; the next output lands at the new place, also after a scroll.
# 2. QEMU, one boot of a copy of bin/os.bin with programs/taptest and programs/libtest added to
#    the copy only. The screen is the feature here: it is read (characters and colours) when the
#    program says "# ready ..." on the debug log (and the shell has its prompt), or, while keys
#    are being typed, until the row that shows them reads what it must.
#    a. At the shell's prompt: type "aptest.elf args ac"; Home, t; End, Left, b; Left, Delete;
#       Right, Backspace; Home, Left, Backspace (nothing at the start of the line); End, Right,
#       b, c; then Up, Down, Insert, Page Up, Page Down (ignored). After each step the prompt row
#       must show exactly the line behind the prompt ("taptest.elf args abc" at the end), the
#       prompt's cells and everything above must be unchanged. Enter then runs taptest.elf, which
#       must get the arguments "args" and "abc".
#    b. "libtest.elf cursor": prints "lt-m:ABCDE", moves -3, "x", +1, "y", four refused moves,
#       "|", a newline, moves -1 to column 79 of the row above, "RS". The rows must read
#       "lt-m:ABxDy|" with R in column 79, then "S"; every result right (0 for the four moves,
#       -EINVARG for the refused ones), ebx/esi/edi/ebp kept by the wrapper (TAP results).
#    c. "libtest.elf readline": a 72-character prompt on the bottom row, then 85 letters typed
#       across the row edge (the screen scrolls), so Home moves back over more than one row,
#       and edits at both ends and in the middle of the second row.
#       Before Enter the two bottom rows must show exactly the prompt and the edited line with
#       nothing left behind it; after Enter the program prints "|" where the cursor is (right
#       after the line) and the line it read as a note: the edited line.
#    The programs end with status 0.
# bin/os.bin must not change.
#
# Env: HOST_CC=cc   BOOT_TIMEOUT=60 (seconds to wait for the shell)   RUN_TIMEOUT=30 (for each
#      step)   STEP_TIMEOUT=10 (for each editing step to show its text)

set -euo pipefail
cd "$(dirname "$0")/../.."
HOST_CC="${HOST_CC:-cc}"
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-30}"
STEP_TIMEOUT="${STEP_TIMEOUT:-10}"
. ./scripts/qemu-lib.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/readline-edit
mkdir -p "$OUT"
# Remove the last run's results, so the checks below only see this run.
rm -f "$OUT"/host-* "$OUT"/*.txt "$OUT"/*.bin "$OUT"/screen.ppm "$OUT"/debugcon.log "$OUT"/monitor.log
for program in taptest libtest; do
    [ -f "programs/$program/build/$program.elf" ] || { echo "readline-edit: run 'make all' first" >&2; exit 1; }
done
[ -f bin/os.bin ] || { echo "readline-edit: run 'make all' first" >&2; exit 1; }
hash_before=$(sha256sum bin/os.bin | cut -d' ' -f1)

echo "readline-edit: host check of terminal_move_cursor"
host_status="not built"
# Signed overflow stops the check: a range check that adds the delta first must not pass by
# wrapping around.
if "$HOST_CC" -std=gnu99 -g -O0 -fno-builtin -no-pie -fno-pie -w \
        -fsanitize=signed-integer-overflow -fno-sanitize-recover=all \
        -I kernel -I kernel/arch/i686 -I kernel/arch/i686/task -I kernel/arch/x86 -I kernel/arch/i686/include -I build/config -I scripts/tests/host \
        scripts/tests/host/tty-screen.c kernel/string/string.c kernel/memory/memory.c \
        -o "$OUT/host-check" > "$OUT/host-build.log" 2>&1; then
    if "$OUT/host-check" cursor > "$OUT/host-check.log" 2>&1; then host_status=0; else host_status=$?; fi
    sed 's/^/  /' "$OUT/host-check.log"
else
    echo "  host build failed, see $OUT/host-build.log"
    head -n 10 "$OUT/host-build.log" | sed 's/^/  /' || true
fi
echo "exit=$host_status" > "$OUT/host-status.txt"
check "host check built and exited with status 0"   "$OUT/host-status.txt" "exit=0" line
check "host check: every cursor case passed"        "$OUT/host-check.log"  "tty-screen cursor host check: 0 of 5 cases failed" line

# press <key>...: QEMU key names, one after the other. The sleep only spaces the presses; the
# screen (or the program's notes) say when they arrived.
press() {
    local key
    for key in "$@"; do
        qemu_cmd "sendkey $key"
        sleep 0.1
    done
}

# wait_echo <line>: until the prompt row (row $p) shows <line> right behind the prompt: its text ends with <line>,
# the cells in front of it are the prompt's, as before the keys, and nothing above the row changed. Keeps the
# page as step.bin. The prompt is whatever the shell printed; its text isn't checked.
wait_echo() {
    local deadline=$((SECONDS + STEP_TIMEOUT)) text= k
    while ((SECONDS < deadline)); do
        qemu_running && screen_dump "$OUT/step.bin" || return 1
        text=$(vga_row "$OUT/step.bin" "$p")
        k=$((${#text} - ${#1}))
        if [ "$k" -ge 1 ] && [ "${text:k}" = "$1" ] &&
            [ "$(vga_cells "$OUT/step.bin" "$p" 0 "$k")" = "$(vga_cells "$OUT/prompt.bin" "$p" 0 "$k")" ] &&
            [ -z "$(vga_changed "$OUT/prompt.bin" "$OUT/step.bin" | awk -v p="$p" '$1 < p * 80' | head -n 1)" ]; then
            return 0
        fi
        sleep 0.3
    done
    echo "  the prompt row never showed \"$1\" behind the prompt; it reads \"$text\""
    return 1
}

# step <line> <key>...: press the keys, wait for the prompt row to show <line>. After a wrong step the later ones
# are skipped (they build on it).
steps_ok=0 steps_run=0
step() {
    local line="$1"
    shift
    ((steps_ok)) || return 0
    steps_run=$((steps_run + 1))
    press "$@"
    wait_echo "$line" || steps_ok=0
}

IMG="$OUT/readline-edit.bin"
cp bin/os.bin "$IMG"
mcopy -i "$IMG" programs/taptest/build/taptest.elf programs/libtest/build/libtest.elf ::
PROMPT="lt-r$(printf '%.0s.' $(seq 66))>"
LETTERS=abcdefghijklmnopqrstuvwxyz
# The line after those 85 letters and Home x, End, 9x Left, y, 2x Left, Delete, Backspace,
# End z, Home Delete (85 characters, the longest on the way is 87: no extra scroll).
EDITED=abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvyyzabcdefgz

qemu_start "$IMG" "$OUT"
p=-1 shell_args= line_note=
if wait_shell "$BOOT_TIMEOUT" && screen_dump "$OUT/prompt.bin"; then
    # The shell's prompt is on the last row with text.
    p=$(vga_to_text "$OUT/prompt.bin" | awk 'NF { r = NR - 1 } END { print r + 0 }')
    echo "readline-edit: a. editing the shell's line"
    steps_ok=1
    track_program taptest.elf
    step "aptest.elf args ac" a p t e s t dot e l f spc a r g s spc a c
    step "taptest.elf args ac" home t
    step "taptest.elf args abc" end left b
    step "taptest.elf args ac" left delete
    step "taptest.elf args a" right backspace
    step "taptest.elf args a" home left backspace
    step "taptest.elf args abc" end right b c
    step "taptest.elf args abc" up down insert pgup pgdn
    if ((steps_ok)); then
        press ret
        end_program "$RUN_TIMEOUT" || true
        shell_args=$(grep -a '^# argv ' "$Q_RUN_LOG" | tr '\n' '|')
    fi

    echo "readline-edit: b. cursor moves"
    start_program "libtest.elf cursor"
    if wait_ready libtest 1 "$RUN_TIMEOUT"; then
        press a
        wait_ready libtest 2 "$RUN_TIMEOUT" && screen_dump "$OUT/cursor.bin" || true
        press a
    fi
    end_program "$RUN_TIMEOUT" || true
    tap_check "cursor: every move result, and the registers, as expected"
    check_that "cursor: libtest ended with status 0" test "${Q_STATUS:-}" = 0

    echo "readline-edit: c. readline across rows"
    start_program "libtest.elf readline"
    if wait_ready libtest 1 "$RUN_TIMEOUT"; then
        press a
        if wait_ready libtest 2 "$RUN_TIMEOUT"; then
            # 85 letters: the line wraps after 8 of them and Home moves back over more than a row.
            for ((i = 0; i < 85; i++)); do
                press "${LETTERS:i % 26:1}"
            done
            press home x
            press end left left left left left left left left left y
            press left left delete
            press backspace
            press end z
            press home delete
            deadline=$((SECONDS + STEP_TIMEOUT))
            while ((SECONDS < deadline)) && qemu_running; do
                screen_dump "$OUT/readline-typed.bin" && [ "$(vga_row "$OUT/readline-typed.bin" 24)" = "${EDITED:8}" ] && break
                sleep 0.3
            done
            press ret
            wait_ready libtest 3 "$RUN_TIMEOUT" && screen_dump "$OUT/readline-done.bin" || true
            press a
        fi
    fi
    end_program "$RUN_TIMEOUT" || true
    line_note=$(grep -a '^# line ' "$Q_RUN_LOG" || true)
    check_that "readline: libtest ended with status 0" test "${Q_STATUS:-}" = 0
fi
qemu_stop || true
check "no kernel panic (debug log)" "$Q_LOG" "$Q_PANIC" absent

check_that "shell: every editing step showed the right line behind the unchanged prompt" test "$steps_ok" = 1 -a "$steps_run" -gt 0
check_that "shell: the edited command ran with the arguments args and abc" test \
    "$shell_args" = "# argv 0 taptest.elf|# argv 1 args|# argv 2 abc|"
# b. "lt-m:ABxDy|" with R in column 79, then "S": the one row that starts with lt-m.
cursor_row=
for ((i = 0; i < 24; i++)); do
    case "$(vga_row "$OUT/cursor.bin" "$i" 2> /dev/null)" in "lt-m:"*) cursor_row=$i ;; esac
done
check_that "cursor: the moves placed every character" test -n "$cursor_row" -a \
    "$(vga_row "$OUT/cursor.bin" "${cursor_row:-0}" 2> /dev/null)" = "$(printf '%-79sR' 'lt-m:ABxDy|')" -a \
    "$(vga_row "$OUT/cursor.bin" $((${cursor_row:-0} + 1)) 2> /dev/null)" = "S"
# c. the two bottom rows: the prompt and 8 letters, then the other 77 (and the "|" after the read).
check_that "readline: bottom rows before Enter show the prompt and the edited line" test \
    "$(vga_row "$OUT/readline-typed.bin" 23 2> /dev/null)" = "$PROMPT ${EDITED:0:8}" -a \
    "$(vga_row "$OUT/readline-typed.bin" 24 2> /dev/null)" = "${EDITED:8}"
check_that "readline: the program read the edited line" test "$line_note" = "# line ${#EDITED} $EDITED"
check_that "readline: the cursor was right behind the line when readline returned" test \
    "$(vga_row "$OUT/readline-done.bin" 23 2> /dev/null)" = "$PROMPT ${EDITED:0:8}" -a \
    "$(vga_row "$OUT/readline-done.bin" 24 2> /dev/null)" = "${EDITED:8}|"

[ "$(sha256sum bin/os.bin | cut -d' ' -f1)" = "$hash_before" ] && echo unchanged > "$OUT/image.txt" || echo changed > "$OUT/image.txt"
check "bin/os.bin not changed by the test"  "$OUT/image.txt"  "unchanged" line
finish readline-edit
