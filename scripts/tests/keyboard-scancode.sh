#!/usr/bin/env bash
# Check the real keyboard IRQ handler against an independent set-1 map under ASan.
# All 256 byte values run with Num Lock off/on, caps off/on and neither/left/right/both shifts held.
# Caps Lock toggles once over typematic makes and Scroll Lock gives no key. With Num Lock off the
# keypad gives the navigation keys (11 makes, 5 gives nothing).
# Whole sequences only a real keyboard sends (fake shifts, Shift/Alt Print Screen, Ctrl+Pause, a
# cut-off Pause) give exactly their keys. ACK and RESEND (0xFA, 0xFE) give no key in any state,
# and init writes the port enable command first, then only LED commands (keyboard-leds checks those).
# Alt (left 38, right E0 38) with F1-F4 shows console 1-4 and gives no key, for QEMU's sendkey
# bytes and real-keyboard orders (typematic F-key, either key let go first, Ctrl held too).
# Env: HOST_CC=cc. No QEMU boot in this host bounds/mapping check.
set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh

host_begin keyboard-scancode
host_check keyboard-scancode -fsanitize=address -fno-omit-frame-pointer -I kernel/keyboard -- \
    scripts/tests/host/keyboard-scancode.c
h="$HOST_LOG"
check "no AddressSanitizer report" "$h" "AddressSanitizer" absent
check "complete byte/modifier sweep ran" "$h" \
    "interrupt: all 256 values, Num Lock off/on, caps off/on, neither/left/right/both shifts" line
check "modifier transitions ran" "$h" "interrupt: modifier transitions checked" line
check "Num Lock press cycles ran" "$h" "interrupt: Num Lock press cycles checked" line
check "Pause ran" "$h" "interrupt: Pause checked" line
check "Caps/Scroll Lock repeat ran" "$h" \
    "interrupt: Caps Lock and Scroll Lock toggle once over typematic makes" line
check "keypad navigation ran" "$h" \
    "interrupt: keypad keys give the navigation keys with Num Lock off, digits with it on" line
check "extended byte/modifier sweep ran" "$h" \
    "interrupt: E0 plus all 256 values in every Num Lock/Caps/Shift state checked" line
check "navigation keys ran" "$h" \
    "interrupt: E0 navigation keys give their key values, breaks give nothing" line
check "real-keyboard sequences ran" "$h" \
    "interrupt: fake shifts, Print Screen, Ctrl+Pause and cut-off Pause sequences checked" line
check "Alt+F1 to Alt+F4 ran" "$h" \
    "interrupt: Alt+F1 to Alt+F4 show consoles 1 to 4 with either Alt, Ctrl too, and give no key" line
check "port enable first, then only LED commands" "$h" \
    "ports: init wrote 0xAE to 0x64 first, then only LED commands and LED bytes to 0x60" line
check "every mapping and state check passed" "$h" "keyboard-scancode host check: passed" line
host_end
