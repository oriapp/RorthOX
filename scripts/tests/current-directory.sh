#!/usr/bin/env bash
#
# The current directory (syscalls 35 chdir and 36 getcwd) and what starts in it. The pure resolver
# is checked on the host by path-resolve.sh; this runs the real kernel.
#
# bin/os.bin is copied and given cwdtest.elf (programs/cwdtest) and a small tree made with mtools:
# SUB, SUB/DEEP, SUB/DEEP/LEAF, FILE.TXT in the root and SUB/NOTE.TXT. The shell runs
# "cwdtest.elf": every chdir (absolute, relative, "..", ".", from the root of the drive, above the
# root, a file, a missing name, bad paths and pointers) is followed by getcwd, and getcwd refuses a
# short or unowned buffer without writing to it. Its results are TAP lines on the debug log
# (programs/stdlib/src/tap.h). Then the shell's own "cd sub" and a run of "cwdtest.elf inherit
# 0:/sub": a program starts in the shell's current directory. Before 35 and 36 every call
# returns -ENOSYS and the first result line is "not ok".
#
# Needs mtools. Env: BOOT_TIMEOUT=60   RUN_TIMEOUT=120

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-120}"
. ./scripts/qemu-lib.sh

PROGRAM=programs/cwdtest/build/cwdtest.elf
host_begin current-directory "$PROGRAM"
IMAGE="$OUT/cwd.img"
cp bin/os.bin "$IMAGE"
printf 'file\n' > "$OUT/file.txt"
mcopy -i "$IMAGE" "$PROGRAM" ::cwdtest.elf
mmd -i "$IMAGE" ::SUB ::SUB/DEEP ::SUB/DEEP/LEAF
mcopy -i "$IMAGE" "$OUT/file.txt" ::FILE.TXT
mcopy -i "$IMAGE" "$OUT/file.txt" ::SUB/NOTE.TXT

echo "current-directory: run cwdtest.elf"
qemu_start "$IMAGE" "$OUT"
status=none inherited=none after=none
: > "$OUT/tree.log"
: > "$OUT/inherit.log"
if wait_shell "$BOOT_TIMEOUT"; then
    run_program "cwdtest.elf" "$RUN_TIMEOUT" || true
    status="${Q_STATUS:-none}"
    cp "$Q_RUN_LOG" "$OUT/tree.log"
    # The shell's own current directory: cd, then a program that must start in it.
    if wait_shell "$RUN_TIMEOUT"; then
        start_program "cd sub"
        if wait_shell "$RUN_TIMEOUT"; then
            run_program "cwdtest.elf inherit 0:/sub" "$RUN_TIMEOUT" || true
            inherited="${Q_STATUS:-none}"
            cp "$Q_RUN_LOG" "$OUT/inherit.log"
            if wait_shell "$RUN_TIMEOUT" && run_program "blank.elf" "$RUN_TIMEOUT"; then after="$Q_STATUS"; fi
        fi
    fi
fi
qemu_stop || true

check "no kernel panic (debug log)" "$Q_LOG" "$Q_PANIC" absent
tap_check "chdir and getcwd: every call gave what the contract says" "$OUT/tree.log"
check_that "cwdtest.elf exited with status 0" test "$status" = 0
tap_check "a program starts in the shell's current directory" "$OUT/inherit.log"
check_that "cwdtest.elf inherit exited with status 0" test "$inherited" = 0
check_that "blank.elf runs afterwards (the shell still starts programs)" test "$after" = 0
check_image_unchanged
finish current-directory
