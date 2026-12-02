#!/usr/bin/env bash
#
# Memory a program gets must be zero up to the end of its last page, not only up to the size it
# asked for, while syscalls still accept only the requested bytes.
#
# Host part: scripts/tests/host/user-pages.c runs the real process_malloc and raw program
# loading with every free heap block full of stale bytes, and checks that the backing came from
# those blocks, is cleared to the page end, and that ownership stays exact; sizes of 0, sizes that
# can't be rounded up and sizes too big for the heap are refused without a mapping, an entry or a
# kept block.
#
# QEMU part: programs/pagetest fills heap blocks with 0xA5, frees them and asks for less; first
# fit must give back the same blocks (checked), and they must read as zero; syscalls still accept
# only the requested bytes. Every check is a TAP result: the plan must match, none may be "not ok",
# and the program must end with status 0. The shell frees its command list when it gets the CPU
# back after the launch, below pagetest's blocks, so pagetest writes "# ready pagetest" and waits
# for a key first: the script sends it once the shell has printed its prompt (it has freed the list
# by then). The shell must start a program afterwards.
#
# Env: BOOT_TIMEOUT=60 (seconds to wait for the shell)   RUN_TIMEOUT=60 (for pagetest)
#      HOST_ONLY=1 (skip QEMU)

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-60}"
QEMU_TIMEOUT="${QEMU_TIMEOUT:-180}"
. ./scripts/qemu-lib.sh

PROGRAM=programs/pagetest/build/pagetest.elf
host_begin user-pages programs/blank/build/blank.elf
host_check user-pages -rdynamic -Wl,--wrap=kzalloc -- \
    scripts/tests/host/user-pages.c scripts/tests/host/process-host.c scripts/tests/host/kalloc.c \
    kernel/isr80h/process.c kernel/task/process.c kernel/task/task.c kernel/loader/formats/elfloader.c \
    kernel/string/string.c kernel/memory/memory.c -- programs/blank/build/blank.elf
[ "${HOST_ONLY:-0}" = 0 ] || { host_end; exit 0; }

[ -f "$PROGRAM" ] || { echo "user-pages: $PROGRAM not found, run 'make all' first" >&2; exit 1; }
cp bin/os.bin "$OUT/user-pages.bin"
mcopy -i "$OUT/user-pages.bin" "$PROGRAM" ::

echo "user-pages: boot a copy of bin/os.bin with pagetest.elf and run it"
qemu_start "$OUT/user-pages.bin" "$OUT"
if wait_shell "$BOOT_TIMEOUT"; then
    start_program "pagetest.elf"
    # The shell back at its key request with pagetest still there: its command list is freed, and
    # pagetest (waiting for its key) owns the keyboard.
    if wait_ready pagetest 1 "$RUN_TIMEOUT"; then
        qemu_cmd "sendkey k"
    fi
    if end_program "$RUN_TIMEOUT"; then
        tap_check "pagetest: freed blocks come back zero to their end, syscalls take only the asked bytes, odd sizes are refused"
        check_that "pagetest ended with status 0" test "${Q_STATUS:-}" = 0
        run_program "blank.elf" "$RUN_TIMEOUT" || true
        check_that "the shell still starts a program afterwards" test "${Q_STATUS:-}" = 0
    else
        check_failed "pagetest ran to its end"
    fi
fi
qemu_stop || true

check "no kernel panic (debug log)"                "$Q_LOG"            "$Q_PANIC" absent
check_image_unchanged
finish user-pages
