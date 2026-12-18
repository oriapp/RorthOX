#!/usr/bin/env bash
#
# The keyboard LEDs follow Caps, Num and Scroll Lock (PS/2 command 0xED and the LED byte, each
# answered by ACK or RESEND).
#
# Host check first (scripts/tests/host/keyboard-leds.c): the real driver against a fake 8042 and
# keyboard (scripts/tests/host/ps2-model.h) that behaves like QEMU's or like an IBM keyboard, with
# RESENDs, lost answers, keys between a byte and its answer, a controller that won't take a byte,
# and a restart while the keyboard still waits for the LED byte. Oracle: the bytes written to the
# ports and the LEDs the keyboard ends up with.
#
# Then a boot in QEMU with its PS/2 trace events (ps2_write_keyboard: every byte to the keyboard,
# ps2_set_ledstate: the LED state the keyboard took) logged to a file. libtest.elf keys reports
# every key it reads as a "# key 0x<value>" note; the test presses caps_lock, num_lock and
# scroll_lock, each followed by an 'a' it waits for, then caps_lock and 'q':
#   - the keyboard's last LED states are 2 (Num Lock at boot), 6, 4, 5, 1;
#   - the last bytes to the keyboard are 0xED and the LED byte, once per update (237 2 237 6 237 4 237 5 237 1);
#   - the program got 'A' three times (Caps Lock on), then 'q', and no ACK (0xFA) or RESEND (0xFE).
# bin/os.bin must not change.
#
# Env: BOOT_TIMEOUT=60 (seconds to wait for the shell)   RUN_TIMEOUT=30 (for each step)   HOST_CC=cc

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-30}"
. ./scripts/qemu-lib.sh

PROGRAM=programs/libtest/build/libtest.elf
host_begin keyboard-leds "$PROGRAM"
host_check keyboard-leds $HOST_UBSAN -fno-omit-frame-pointer -I kernel/keyboard -- scripts/tests/host/keyboard-leds.c
host_cases "keyboard-leds" checks boot locks resend toggle keys-between late-answers input-full stale restart-waiting

IMG="$OUT/keyboard-leds.bin"
TRACE="$OUT/ps2-trace.log"
rm -f "$IMG" "$TRACE" "$OUT"/debugcon.log "$OUT"/monitor.log
cp bin/os.bin "$IMG"
mcopy -i "$IMG" "$PROGRAM" ::

# press <key>...: QEMU key names, one after the other
press() {
    local key
    for key in "$@"; do
        qemu_cmd "sendkey $key"
        sleep 0.1
    done
}

QEMU_FLAGS="${QEMU_FLAGS:-} -d trace:ps2_set_ledstate,trace:ps2_write_keyboard -D $TRACE"
qemu_start "$IMG" "$OUT"
ok=0
if wait_shell "$BOOT_TIMEOUT"; then
    start_program "libtest.elf keys"
    if wait_ready libtest 1 "$RUN_TIMEOUT"; then
        n=0
        for lock in caps_lock num_lock scroll_lock; do
            press "$lock" a
            n=$((n + 1))
            wait_log '^# key 0x41$' "$RUN_TIMEOUT" "$n" || break
        done
        press caps_lock q
        end_program "$RUN_TIMEOUT" && ok=1
    fi
fi
qemu_stop || true
check "no kernel panic (debug log)" "$Q_LOG" "$Q_PANIC" absent
check_that "the program read every key up to the q" test "$ok" = 1
tap_check "keys: the program ran to its plan" "${Q_RUN_LOG:-/dev/null}"

# The LED states the keyboard took, repeats collapsed, and the bytes written to it (decimal)
grep -aoE 'ps2_set_ledstate .*ledstate [0-9]+' "$TRACE" 2> /dev/null | awk '{ print $NF }' | uniq | tr '\n' ' ' > "$OUT/leds.txt" || :
grep -aoE 'ps2_write_keyboard .*val [0-9]+' "$TRACE" 2> /dev/null | awk '{ print $NF }' | tr '\n' ' ' > "$OUT/writes.txt" || :
echo "  LED states: $(cat "$OUT/leds.txt")"
echo "  bytes to the keyboard: $(cat "$OUT/writes.txt")"
check_that "LED states end with Num Lock at boot, then Caps, Num off, Scroll, Caps off: 2 6 4 5 1" \
    bash -c '[[ " $(cat "$1")" == *" 2 6 4 5 1 " ]]' _ "$OUT/leds.txt"
check_that "one 0xED and one LED byte per update" \
    bash -c '[[ " $(cat "$1")" == *" 237 2 237 6 237 4 237 5 237 1 " ]]' _ "$OUT/writes.txt"

awk '$1 == "#" && $2 == "key" { printf "%s ", $3 }' "${Q_RUN_LOG:-/dev/null}" > "$OUT/keys.txt"
check_that "the program got A three times (Caps Lock on), then q" test "$(cat "$OUT/keys.txt")" = "0x41 0x41 0x41 0x71 "
check_that "no ACK or RESEND reached the program as a key" \
    bash -c '! grep -qiE "0xfa|0xfe" "$1"' _ "$OUT/keys.txt"

host_end
