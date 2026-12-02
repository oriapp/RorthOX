#!/usr/bin/env bash
#
# The kernel builds "0:/" + program name in a RORTHOX_MAX_PATH byte buffer when it starts a program.
# A name that doesn't fit must be refused before anything is written, and must not start a program.
# Copy bin/os.bin, add programs/pathtest to the copy only, and boot it. pathtest.elf asks
# syscall 7 and syscall 6 to start "blank.elf" followed by slashes (the path parser stops at the
# first empty part, so such a name opens blank.elf if the kernel takes it), 1, 2, 3, 4 characters
# too long and much longer, and reports every result on the debug log (it builds the lengths from
# RORTHOX_MAX_PATH at build time and writes the longest fitting one as "# fits <n>"). Syscalls 7 and
# 6 must return -EINVARG, a name that just fits must still reach the loader. Last, pathtest.elf starts
# blank.elf by a name that just fits: the kernel's "# end" line for exactly that name must be the only
# one of a "blank.elf/..." path, so no longer name started anything. Then the shell starts blank.elf by
# its plain name, and blank.elf has ended exactly twice. bin/os.bin itself must not change.
#
# Env: BOOT_TIMEOUT=60 (seconds to wait for the shell)   RUN_TIMEOUT=60 (for each program)

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-60}"
. ./scripts/qemu-lib.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/syscall-path
PROGRAM=programs/pathtest/build/pathtest.elf
mkdir -p "$OUT"
[ -f "$PROGRAM" ] || { echo "syscall-path: $PROGRAM not found, run 'make all' first" >&2; exit 1; }
hash_before=$(sha256sum bin/os.bin | cut -d' ' -f1)
cp bin/os.bin "$OUT/syscall-path.bin"
mcopy -i "$OUT/syscall-path.bin" "$PROGRAM" ::

qemu_start "$OUT/syscall-path.bin" "$OUT"
fits=
if wait_shell "$BOOT_TIMEOUT"; then
    start_program "pathtest.elf"
    end_program "$RUN_TIMEOUT" || true
    pathtest_status="${Q_STATUS:-}"
    tap_check "pathtest: every name length gave its result"
    fits=$(awk '$1 == "#" && $2 == "fits" { print $3 }' "$Q_RUN_LOG")
    # The program's last act is blank.elf by the longest fitting name.
    wait_log '^# end 0:/blank[.]elf/+$' "$RUN_TIMEOUT" || true
    run_program "blank.elf" "$RUN_TIMEOUT" || true
    plain_status="${Q_STATUS:-}"
fi
qemu_stop || true
check "no kernel panic (debug log)" "$Q_LOG" "$Q_PANIC" absent
check_that "pathtest reported the longest fitting name" test -n "$fits"
check_that "pathtest ended with status 0" test "${pathtest_status:-}" = 0
# The paths of every blank.elf that started with slashes after its name: one, of the longest fitting name
# (the line is "# end 0:/" and then the name).
lengths=$(awk -v fits="${fits:-0}" '/^# end 0:\/blank[.]elf\/+$/ { print length($0) - 9 }' "$Q_LOG" | tr '\n' ' ')
check_that "blank.elf started once by a name of ${fits:-?} characters, by no longer one" test "$lengths" = "${fits:-0} "
check_that "blank.elf started by its plain name afterwards" test "${plain_status:-}" = 0
# Wherever the search path finds the plain name, blank.elf ended exactly twice: the long name and the plain name.
check_that "blank.elf ran exactly twice" test "$(log_count '^# end ([^ ]*/)?blank[.]elf/*$')" = 2
[ "$hash_before" = "$(sha256sum bin/os.bin | cut -d' ' -f1)" ] && echo "unchanged" > "$OUT/image.txt" || echo "changed" > "$OUT/image.txt"
check "bin/os.bin not changed by the test"  "$OUT/image.txt"  "unchanged" line
finish syscall-path
