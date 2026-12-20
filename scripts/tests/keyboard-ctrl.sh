#!/usr/bin/env bash
# The Ctrl keys in the real keyboard IRQ handler (kernel/keyboard/classic.c), against tables that share nothing with it:
# Ctrl+A to Ctrl+Z give 1 to 26 with the left or the right Ctrl (Shift and Caps Lock make no difference), every other
# byte with Ctrl down gives no key, Ctrl+C asks for the keyboard owner to be killed once per press (a held key repeats
# its make), gives a console's shell the key 3 and does nothing with no owner, the two Ctrl keys are separate, and Pause
# and QEMU's Ctrl+Pause leave Ctrl up. The QEMU side (the process really ends) is kill.sh.
# Host check under ASan. Env: HOST_CC=cc. No QEMU boot.

set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh

host_begin keyboard-ctrl
host_check keyboard-ctrl -fsanitize=address -fno-omit-frame-pointer -I kernel/keyboard -- \
    scripts/tests/host/keyboard-ctrl.c
h="$HOST_LOG"
check "no AddressSanitizer report" "$h" "AddressSanitizer" absent
check "Ctrl+letters ran" "$h" "keyboard-ctrl: Ctrl+letters give 1-26, with either Ctrl, Shift and Caps Lock" line
check "every other byte ran" "$h" "keyboard-ctrl: every other byte with Ctrl down gives no key" line
check "Ctrl+C ran" "$h" "keyboard-ctrl: Ctrl+C kills the owner once per press, gives a shell 3, a held key repeats" line
check "left and right Ctrl ran" "$h" "keyboard-ctrl: left and right Ctrl are two keys" line
check "Pause ran" "$h" "keyboard-ctrl: Pause and Ctrl+Pause leave Ctrl up" line
check "every check passed" "$h" "keyboard-ctrl host check: 0 of"
host_end
