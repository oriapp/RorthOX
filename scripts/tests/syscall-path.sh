#!/usr/bin/env bash
#
# The kernel builds "0:/" + program name in a RORTHOX_MAX_PATH byte buffer when it starts a program.
# A name that doesn't fit must be refused before anything is written, and must not start a program.
# Copy bin/os.bin, add programs/pathtest and a chain of directories with a copy of blank.elf at the end
# to the copy only, and boot it. pathtest.elf asks
# syscall 7 and syscall 6 to start "blank.elf" followed by slashes (the path parser stops at the
# first empty part, so such a name opens blank.elf if the kernel takes it), 1, 2, 3, 4 characters
# too long and much longer, and reports every result on the debug log (it builds the lengths from
# RORTHOX_MAX_PATH at build time and writes the longest fitting one as "# fits <n>"). Syscalls 7 and
# 6 must return -EINVARG, a name that just fits must still reach the loader. Last, pathtest.elf starts
# the blank.elf copy by a name that just fits, through the directory chain: it opens a file only if the
# kernel kept every character, and the kernel names it by that whole path in its "# end" line.
# Then the shell starts blank.elf by its plain name, and blank.elf has ended exactly twice, so no longer
# name started anything. bin/os.bin itself must not change.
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

# deep_name <length>: the name pathtest's make_deep_name builds, "aaaaaaaa/bbbbbbbb/.../blank.elf".
deep_name() {
    local rest=$(($1 - 9)) depth=0 n name= letters=abcdefghijklmnopqrstuvwxyz
    while [ "$rest" -gt 0 ]; do
        n=$((rest - 1 > 8 ? 8 : rest - 1))
        [ $((rest - n - 1)) -eq 1 ] && n=$((n - 1))
        name+=$(printf "%${n}s" "" | tr ' ' "${letters:depth:1}")/
        rest=$((rest - n - 1))
        depth=$((depth + 1))
    done
    echo "${name}blank.elf"
}
max_path=$(printf '#include "config.h"\nRORTHOX_MAX_PATH\n' |
    i686-elf-gcc -E -P -std=gnu99 -ffreestanding -I build/config -I kernel -I kernel/arch/i686 -I kernel/arch/i686/task -I kernel/arch/x86 -I kernel/arch/i686/include -x c - | tail -n 1)
fits_expected=$((max_path - 4))
deep=$(deep_name "$fits_expected")

hash_before=$(sha256sum bin/os.bin | cut -d' ' -f1)
cp bin/os.bin "$OUT/syscall-path.bin"
mcopy -i "$OUT/syscall-path.bin" "$PROGRAM" ::
dir=
for part in $(dirname "$deep" | tr '/' ' '); do
    dir+=/$part
    mmd -i "$OUT/syscall-path.bin" "::$dir"
done
mcopy -n -i "$OUT/syscall-path.bin" ::blank.elf "$OUT/blank.elf"
mcopy -i "$OUT/syscall-path.bin" "$OUT/blank.elf" "::$deep"
deep_ere="^# end 0:/${deep//./[.]}\$"

qemu_start "$OUT/syscall-path.bin" "$OUT"
fits=
if wait_shell "$BOOT_TIMEOUT"; then
    start_program "pathtest.elf"
    end_program "$RUN_TIMEOUT" || true
    pathtest_status="${Q_STATUS:-}"
    tap_check "pathtest: every name length gave its result"
    fits=$(awk '$1 == "#" && $2 == "fits" { print $3 }' "$Q_RUN_LOG")
    # The program's last act is the blank.elf copy by the longest fitting name.
    wait_log "$deep_ere" "$RUN_TIMEOUT" || true
    long_runs=$(log_count "$deep_ere")
    run_program "blank.elf" "$RUN_TIMEOUT" || true
    plain_status="${Q_STATUS:-}"
fi
qemu_stop || true
check "no kernel panic (debug log)" "$Q_LOG" "$Q_PANIC" absent
check_that "pathtest's longest fitting name is RORTHOX_MAX_PATH - 4 characters" test "${fits:-}" = "$fits_expected"
check_that "pathtest ended with status 0" test "${pathtest_status:-}" = 0
check_that "blank.elf started by a name of ${#deep} characters, kept whole" test "${long_runs:-0}" = 1
check_that "blank.elf started by its plain name afterwards" test "${plain_status:-}" = 0
# Wherever the search path finds the plain name, blank.elf ended exactly twice: the long name and the plain name.
check_that "blank.elf ran exactly twice" test "$(log_count '^# end ([^ ]*/)?blank[.]elf/*$')" = 2
[ "$hash_before" = "$(sha256sum bin/os.bin | cut -d' ' -f1)" ] && echo "unchanged" > "$OUT/image.txt" || echo "changed" > "$OUT/image.txt"
check "bin/os.bin not changed by the test"  "$OUT/image.txt"  "unchanged" line
finish syscall-path
