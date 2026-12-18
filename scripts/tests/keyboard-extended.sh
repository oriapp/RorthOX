#!/usr/bin/env bash
#
# Special keys, Shift symbols, Caps Lock and Num Lock on the real input path: PS/2 IRQ, decoder,
# key queue, syscall 2 and the user library's getkeyblock, with the keys QEMU sends.
#
# Copy bin/os.bin, add programs/libtest to the copy only, boot, run "libtest.elf keys". The
# program reads raw key values and writes each one to the debug log as "# key 0x<value>". The
# test sends groups of keys, each ended by a 'z' (and the last by 'q'), and compares the values
# of every group:
#  1. up down left right home end insert delete pgup pgdn: the ten special values 0x100-0x109,
#     each once (a key release adds nothing).
#  2. the keypad with Num Lock on (the boot default): digits, '.', + - * /, Enter (CR).
#  3. num_lock, then the keypad again: with Num Lock off 7 8 9 4 6 1 2 3 0 . give Home, Up, Page
#     Up, Left, Right, End, Down, Page Down, Insert and Delete (0x104 0x100 ...) and 5 gives
#     nothing; + - * / and Enter are unchanged; Shift doesn't change it (Shift+keypad 1 is still
#     End); the dedicated up/end/delete keys still give their values.
#  4. num_lock again: Shift+keypad gives the digits (Shift doesn't reverse Num Lock).
#  5. print, a, pause, keypad 6, ctrl-pause, b: Print Screen and Pause give nothing and change
#     nothing, the next letter and keypad digit come out as usual.
#  6. Shift with every key that has a symbol: 1-0, minus, equal, brackets, semicolon, apostrophe,
#     grave, backslash, comma, dot, slash.
#  7. Caps Lock on: a is A, Shift+a and Shift+b (right shift) are lowercase; Caps Lock off again.
#  8. A held lock key repeats its make code (QMP: 4 makes then one break): Caps Lock toggles once
#     (a is A), 3 makes then a break toggle it back off (a is a), a held Scroll Lock gives no key
#     and leaves Caps Lock alone. The even and odd counts keep a toggle per make from passing.
# The mapping for every scancode and shift state is checked by keyboard-scancode (host).
# bin/os.bin must not change.
#
# Env: BOOT_TIMEOUT=60 (seconds to wait for the shell)   RUN_TIMEOUT=30 (for each step)

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-30}"
. ./scripts/qemu-lib.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/keyboard-extended
PROGRAM=programs/libtest/build/libtest.elf
mkdir -p "$OUT"
# Remove the last run's results, so the checks below only see this run.
rm -f "$OUT"/*.txt "$OUT"/*.bin "$OUT"/screen.ppm "$OUT"/debugcon.log "$OUT"/monitor.log
[ -f bin/os.bin ] && [ -f "$PROGRAM" ] || { echo "keyboard-extended: run 'make all' first" >&2; exit 1; }
hash_before=$(sha256sum bin/os.bin | cut -d' ' -f1)

# press <key>...: QEMU key names, one after the other. The sleep only spaces the presses; the
# program's notes on the debug log say what arrived.
press() {
    local key
    for key in "$@"; do
        qemu_cmd "sendkey $key"
        sleep 0.1
    done
}

IMG="$OUT/keyboard-extended.bin"
cp bin/os.bin "$IMG"
mcopy -i "$IMG" "$PROGRAM" ::

# A held key needs one QMP request (a monitor sendkey is make and break). Short socket path.
SOCKET_DIR=$(mktemp -d --tmpdir keyboard-extended.XXXXXX)
Q_CLEANUP=remove_socket_dir; remove_socket_dir() { rm -rf "$SOCKET_DIR"; }
SOCK="$SOCKET_DIR/qmp"
QEMU_FLAGS="${QEMU_FLAGS:-} -qmp unix:$SOCK,server=on,wait=off"
# hold <key> <makes>: <makes> makes of the key, then its break.
hold() { python3 -B scripts/tests/lib/keyboard-qmp.py "$SOCK" hold "$1" "$2" >> "$OUT/qmp.log"; }
: > "$OUT/qmp.log"

qemu_start "$IMG" "$OUT"
ok=0
if wait_shell "$BOOT_TIMEOUT"; then
    start_program "libtest.elf keys"
    if wait_ready libtest 1 "$RUN_TIMEOUT"; then
        press up down left right home end insert delete pgup pgdn z
        press kp_0 kp_1 kp_2 kp_3 kp_4 kp_5 kp_6 kp_7 kp_8 kp_9 kp_decimal
        press kp_add kp_subtract kp_multiply kp_divide kp_enter z
        press num_lock kp_7 kp_8 kp_9 kp_4 kp_5 kp_6 kp_1 kp_2 kp_3 kp_0 kp_decimal
        press kp_add kp_subtract kp_multiply kp_divide kp_enter shift-kp_1 shift_r-kp_decimal up end delete z
        press num_lock shift-kp_7 shift_r-kp_decimal kp_4 z
        press print a pause kp_6 ctrl-pause b z
        press shift-1 shift-2 shift-3 shift-4 shift-5 shift-6 shift-7 shift-8 shift-9 shift-0 shift-minus shift-equal
        press shift-bracket_left shift-bracket_right shift-semicolon shift-apostrophe shift-grave_accent
        press shift-backslash shift-comma shift-dot shift-slash z
        press caps_lock a shift-a shift_r-b caps_lock c spc x y z
        hold caps_lock 4; press a
        hold caps_lock 3; press a
        hold scroll_lock 3; press a z q
        end_program "$RUN_TIMEOUT" && ok=1
    fi
fi
qemu_stop || true
check "no kernel panic (debug log)" "$Q_LOG" "$Q_PANIC" absent
check_that "the program read every key up to the q" test "$ok" = 1
tap_check "keys: the program ran to its plan" "$Q_RUN_LOG"

# The values of each group, one line per group: the notes up to each 'z' (0x7a), in hex without 0x.
awk '$1 == "#" && $2 == "key" {
         v = substr($3, 3)
         if (v == "7a" || v == "71") { print g; g = ""; next }
         g = g (g == "" ? "" : " ") v
     }' "${Q_RUN_LOG:-/dev/null}" > "$OUT/groups.txt"
# group <n> <description> <values>
group() {
    check_that "$2" test "$(sed -n "${1}p" "$OUT/groups.txt")" = "$3"
}
group 1 "the ten special keys, once each" "100 101 102 103 104 105 106 107 108 109"
group 2 "keypad with Num Lock on at boot" "30 31 32 33 34 35 36 37 38 39 2e 2b 2d 2a 2f d"
group 3 "Num Lock off: keypad gives the navigation keys, operators, Enter and shifted keypad as before" \
    "104 100 108 102 103 105 101 109 106 107 2b 2d 2a 2f d 105 107 100 105 107"
group 4 "Num Lock on again: Shift+keypad gives digits" "37 2e 34"
group 5 "Print Screen and Pause give nothing" "61 36 62"
group 6 "Shift symbols" "21 40 23 24 25 5e 26 2a 28 29 5f 2b 7b 7d 3a 22 7e 7c 3c 3e 3f"
group 7 "Caps Lock on: unshifted uppercase, both shifts lowercase; off again" "41 61 62 63 20 78 79"
group 8 "held Caps Lock toggles once, held Scroll Lock gives no key" "41 61 61"
check_that "keys: eight groups, then the q" test "$(wc -l < "$OUT/groups.txt")" = 9

[ "$(sha256sum bin/os.bin | cut -d' ' -f1)" = "$hash_before" ] && echo unchanged > "$OUT/image.txt" || echo changed > "$OUT/image.txt"
check "bin/os.bin not changed by the test"  "$OUT/image.txt"  "unchanged" line
finish keyboard-extended
