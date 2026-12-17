#!/usr/bin/env bash
#
# Initcalls (kernel/init.c, include/kernel/init.h): the subsystems that register a start function
# with core_initcall() .. late_initcall() are started by do_initcalls(), level by level and, inside a
# level, in link order. Boots of the Multiboot kernel through QEMU's loader (-kernel, -append) with
# bin/os.bin as the disk. With the boot word initcall_debug the kernel logs each call (subsystem
# init, level info) with the function's name and its result; only that subsystem, the function-name
# word, the word "returned" and the result are read, never the rest of the line:
#   initcall_debug        these four calls in order (other initcalls may run between them): level 4
#                         pit_init, level 5 fs_init, then level 6 in link order, keyboard_init before
#                         disk_search_and_init (kernel/Kbuild lists keyboard/ before disk/); each of the
#                         four returned 0 once, and the boot reached the shell
#   no word               no init lines at all
#   release kernel + word the release build has no names and no initcall_debug: no init lines, and one
#                         initcall_debug boot warning (no debug port in release: read from the serial log, until the
#                         disk probe, the last initcall, has logged its fs line)
#
# Env: BOOT_TIMEOUT=60 (seconds to wait for the shell)

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
. ./scripts/qemu-lib.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/initcalls
RELEASE=out/release
for f in bin/kernel.bin bin/os.bin "$RELEASE/bin/kernel.bin" "$RELEASE/bin/os.bin"; do
    [ -f "$f" ] || { echo "initcalls: $f not found, run 'make all' and 'make PROFILE=release all' first" >&2; exit 1; }
done
rm -rf "$OUT"
mkdir -p "$OUT"

# boot_test <name> [<append>]: the test kernel until the shell is ready; the log's init lines, one per
# line as "<subsystem> <word 4> <word 5> <word 6>", in $OUT/<name>/init.
boot_test() {
    local name="$1"
    if [ $# -ge 2 ]; then Q_APPEND="$2"; else unset Q_APPEND; fi
    echo "initcalls: $name"
    Q_KERNEL=bin/kernel.bin qemu_start bin/os.bin "$OUT/$name"
    wait_shell "$BOOT_TIMEOUT" || check_failed "$name: the shell became ready"
    qemu_stop || true
    klog_lines "$OUT/$name/debugcon.log" | awk '$3 == "init:" { print "init", $4, $5, $6 }' > "$OUT/$name/init"
    check "$name: no kernel panic" "$OUT/$name/debugcon.log" "$Q_PANIC" absent
}

FOUR='pit_init|fs_init|keyboard_init|disk_search_and_init'
boot_test word "initcall_debug"
awk '$2 == "calling" { print $3 }' "$OUT/word/init" | { grep -xE "$FOUR" || true; } > "$OUT/word/order"
check_that "initcall_debug: pit_init, fs_init, keyboard_init, disk_search_and_init, in level then link order" \
    test "$(tr '\n' ' ' < "$OUT/word/order")" = "pit_init fs_init keyboard_init disk_search_and_init "
awk '$3 == "returned" { print $2, $4 }' "$OUT/word/init" | { grep -E "^($FOUR) " || true; } | sort > "$OUT/word/results"
printf '%s\n' "disk_search_and_init 0" "fs_init 0" "keyboard_init 0" "pit_init 0" > "$OUT/word/expected"
check_that "initcall_debug: each of the four returned 0, once" cmp -s "$OUT/word/results" "$OUT/word/expected"

boot_test none
check_that "no boot word: no init lines" test ! -s "$OUT/none/init"

# The release build: no debug port, so the serial port carries the log.
echo "initcalls: release kernel with initcall_debug"
Q_SERIAL="file:$OUT/release/serial.log"
Q_APPEND="initcall_debug"
mkdir -p "$OUT/release"
cp "$RELEASE/bin/os.bin" "$OUT/release/disk.bin"
Q_KERNEL="$RELEASE/bin/kernel.bin" qemu_start "$OUT/release/disk.bin" "$OUT/release"
Q_LOG="$OUT/release/serial.log"   # wait_log reads the serial log instead of the (empty) debug port
wait_log '^I \[[0-9]+\] fs: ' "$BOOT_TIMEOUT" || check_failed "release: the disk probe, the last initcall, logged"
qemu_stop || true
klog_lines "$OUT/release/serial.log" > "$OUT/release/klog"
check_that "release: no init lines" test "$(awk '$3 == "init:"' "$OUT/release/klog" | wc -l)" = 0
check_that "release: one initcall_debug boot warning" \
    test "$(awk '$1 == "W" && $3 == "boot:" && $4 == "initcall_debug:"' "$OUT/release/klog" | wc -l)" = 1
check "release: no kernel panic" "$OUT/release/serial.log" "$Q_PANIC" absent

tap_end initcalls
