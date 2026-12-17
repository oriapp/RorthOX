#!/usr/bin/env bash
# Syscalls 1 (print), 6 (load), 10 (printc) and 26 (debug write) read their string through a checked
# copy: a freed, unowned or unterminated-at-the-end string pointer gives an error to the program instead
# of a kernel page fault (a halt) or a read past the program's memory. syscheck.elf ptr reports every
# call as a TAP result. (A bad esp can't make an argument unreadable: arguments come in registers, and
# syscall-registers.sh checks that, and the unknown numbers.)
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
# The string is 1023 bytes of output across several rows. The shell prints its prompt at its next tick, which can
# land inside the output and move the text by two columns, so the rows are joined and the prompts cut out first.
tr -d '\n' < "$OUT/ptr-screen.txt" | sed 's/> \{0,1\}//g' > "$OUT/ptr-joined.txt"
check "long string cut after 1023 bytes" "$OUT/ptr-joined.txt" 'TRUN|'
check "nothing past the cut printed" "$OUT/ptr-joined.txt" 'TRUNX' absent
syscheck_finish
check_image_unchanged
finish user-pointers
