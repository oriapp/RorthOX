#!/usr/bin/env bash
# The per-process key queue drops keys when it is full instead of overwriting unread ones.
# Entries are whole key values: bytes 0x01-0xff and the special keys keep their value through
# partial drains, refills and wrap-around, zero is never queued, and the fields around the
# buffer keep their values.
# A key wakes a task waiting in syscall 33 (into its saved eax); a task in any other state keeps
# its registers, its state and the key.
# Host check of the real kernel/keyboard/keyboard.c under ASan. Env: HOST_CC=cc. No QEMU boot.

set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh

host_begin keyboard-queue
host_check keyboard-queue -fsanitize=address -fno-omit-frame-pointer -I kernel/keyboard -- scripts/tests/host/keyboard-queue.c
check "no AddressSanitizer report" "$HOST_LOG" "AddressSanitizer" absent
check "mixed keys, partial drains and refills ran" "$HOST_LOG" "keyboard-queue: mixed keys, partial drains and refills checked" line
check "a key wakes only a task waiting in syscall 33" "$HOST_LOG" "keyboard-queue: key wake checked" line
check "full queue keeps unread keys, wraps correctly" "$HOST_LOG" "keyboard-queue: PASS" line
host_end
