#!/usr/bin/env bash
# Syscalls 0, 1, 3, 4, 5, 6, 10, 11, 12, the file syscalls 13-18 and the debug syscalls 26 and 27 read
# their stack arguments through a checked copy, and 1 (print), 6 (load), 10 (printc) and 26 (debug
# write) their string too: a stack pointer into a freed page, or a freed, unowned or
# unterminated-at-the-end string pointer gives an error to the program instead of a kernel page fault
# (a halt) or a read past the program's memory. Numbers past the syscall table (SYSCALL_COUNT, 0x3ff,
# and the negative 0x80000000 and 0xffffffff) return 0. syscheck.elf ptr reports every call as a TAP result.
# A longer string than print's 1024-byte buffer is cut after 1023 bytes, also when it crosses a page
# edge: that is on the screen only, so the screen is read at the program's "# ready syscheck" marker,
# once, for the one fact.
set -euo pipefail
cd "$(dirname "$0")/../.."
. scripts/qemu-lib.sh
. scripts/tests/lib/syscheck.sh
OUT=${RORTHOX_TEST_ROOT:-build/tests}/user-pointers
mkdir -p "$OUT"
hash_before=$(sha256sum bin/os.bin | cut -d" " -f1)
IMAGE="$OUT/os.bin"
cp bin/os.bin "$IMAGE"
mcopy -o -i "$IMAGE" programs/syscheck/build/syscheck.elf ::syscheck.elf

# read_screen: the screen at the program's ready marker (its output and the shell's prompt are there), then a key.
read_screen() {
    : > "$OUT/ptr-screen.txt"
    wait_ready syscheck 1 "${RUN_TIMEOUT:-60}" || return 1
    screen_snapshot
    cp "$Q_OUT/screen.txt" "$OUT/ptr-screen.txt"
    qemu_cmd "sendkey a"
}

syscheck_boot
SYSCHECK_DURING=read_screen syscheck_run ptr ptr || true
check_that "ptr: status 0" test "${Q_STATUS:-}" = 0
check "long string cut after 1023 bytes" "$OUT/ptr-screen.txt" 'TRUN|'
check "nothing past the cut printed" "$OUT/ptr-screen.txt" 'TRUNX' absent
syscheck_finish
check_image_unchanged
finish user-pointers
